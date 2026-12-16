#!/usr/bin/env python3
"""Unit & safety test suite for runtime/hle/acnh_perf_hooks.c.

Compiles acnh_perf_hooks.c standalone on the host (with a C test harness providing mock
dispatch_lookup / guest_call / hle_override / wiiu_time_ns) and verifies:
  1. Registration: registers all 15 verified guest addresses and does NOT register disabled
     0x02b23970 / 0x02aee9e0 delegates (prevents double-counted shadow_runs).
  2. DepthShadow (0x02aa1200 + lockstep 0x02aa1380): 10f warmup, real [casc+0x320] matrix,
     10 Hz (cadence 3) normal, 6 Hz (cadence 5) static, instant 1f camera-cut refresh,
     lockstep calc+draw sync, spot-light pass-through, and intra-frame atomicity.
  3. EnvMap/CubeMap (0x02b205a0): 1-face/4f normal & 1-face/12f heavy CPU time-slicing,
     camera-pos preservation on skipped frames, full 6-face -> mipmap completion.
  4. Havok Cloth (0x0311eda0) gating + zero-return ABI + Reflection OFF-by-default.
  5. Real-Time Speed Preservation (0x02c70310, opt-in enabled in test): exact 30 Hz catch-up
     calc ticks at 25 FPS, stall clamping, and exact sead sequence.
  6. Quality-preserving small-prop & tiny-shadow culling: shadow_prop_max_radius=7.5,
     nz>=75.0 at pres>=0.35; NEVER culls trees/buildings/villagers (spr>=8.0); culls flowers/
     weeds (spr 5.0..7.4); verifies acnh_perf_note_shadow_prop_culled().
  7. WorldAoMap Lockstep CPU Gate (0x017a0d00 + 0x0179fb50): 10f warmup, static 1.25 Hz
     (cadence 24), moving 3.75 Hz (cadence 8) with frozen center, camera-cut instant refresh,
     and scene-change reset.
  8. Phase 2 Environment, Spawner & Water Hooks: EnvPalette::calc (0x0174d230) 2-instance 10f
     cache, SkyAtmo (0x0178e580) RGB+1.0 10f cache, Spawn Scanners (0x0159bc70/0x015b98b0/
     0x015ba4c0) 6 Hz with exact 0xfffe out-write, WeatherWind (0x01204b70) 5 Hz clear-weather
     decimation, WaterModelMgr wave mesh (0x01715bf0) 15 Hz with w0=1 return.
  9. Phase 3 Dense-Island Checkerboard 15 Hz Staggering: foliage wind (0x0171abb0), distant
     stationary SkeletonObj (0x02960c30, first-seen frame 0 protected), and Actor phase stagger
     (conservative OFF by default; when opt-in enabled, shields Phase 1 & Phase 3 & frame 0).
"""
import ctypes
import math
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC_C = ROOT / "runtime" / "hle" / "acnh_perf_hooks.c"
INC_DIR = ROOT / "runtime" / "include"

HARNESS_C = r"""
#define ACNH_PERF_HOOKS_TEST 1
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <pthread.h>
#include "cpu.h"
#include "acnh_perf_hooks.h"

typedef struct CallLog {
    uint64_t addr;
    uint64_t x0;
    uint64_t x1;
    uint64_t x8;
    uint64_t lr;
} CallLog;

bool g_gx2_is_real_wiiu = true;
bool g_hle_real_wiiu_policy = false;
volatile uint32_t g_heap_destroy_epoch  = 1u;
volatile uint32_t g_scene_destroy_epoch = 1u;
volatile float g_gx2_last_rep_ms = 0.0f;
static uint64_t g_mock_time_ns        = 1000000000ull;
static uint32_t g_orig_shadow_calls   = 0;
static uint32_t g_orig_shdcalc_calls  = 0;
static uint32_t g_orig_shdcrop_calls  = 0;
static uint32_t g_orig_shdrel_calls   = 0;
static float    g_shdcrop_last_diag   = 0.0f;
static uint32_t g_shd_c0_bind_calls   = 0;
static uint32_t g_shd_c0_deleg_calls  = 0;
static uint32_t g_shd_c0_unbind_calls = 0;
static uint32_t g_shd_c0_last_slice   = 0xFFFFFFFFu;
static uint32_t g_shd_c0_cnum_seen    = 0;
static uint64_t g_shd_c0_deleg_ds     = 0;
static uint64_t g_shd_c0_deleg_cmd    = 0;
static uint32_t g_orig_envmap_calls   = 0;
static uint32_t g_envmap_last_faces   = 0;
static uint32_t g_envmap_max_faces    = 0;
static uint32_t g_orig_cloth_calls    = 0;
static uint32_t g_orig_refl_calls     = 0;
static uint32_t g_orig_frame_calls    = 0;
static uint32_t g_orig_wao_set_calls  = 0;
static uint32_t g_orig_wao_draw_calls = 0;
static uint32_t g_orig_envpal_calls   = 0;
static uint32_t g_orig_sky_calls      = 0;
static uint32_t g_orig_spawn0_calls   = 0;
static uint32_t g_orig_spawn1_calls   = 0;
static uint32_t g_orig_spawn2_calls   = 0;
static uint32_t g_orig_weather_calls  = 0;
static uint32_t g_orig_water_calls    = 0;
static uint32_t g_orig_putitem_calls  = 0;
static uint32_t g_orig_grass_calls    = 0;
static uint32_t g_orig_outside_calls  = 0;
static uint32_t g_orig_wthr_bb_calls  = 0;
static uint32_t g_orig_mcull_calls    = 0;
static uint32_t g_orig_skydome_calls  = 0;
static uint32_t g_orig_skyenv_calls   = 0;
static uint32_t g_orig_sound_calls    = 0;
static uint32_t g_orig_cloth_inst_calls = 0;
static uint32_t g_orig_pan_env_calls  = 0;
static uint32_t g_orig_sound_mgr_calls = 0;
static uint32_t g_sound_mgr_skip_flags_seen = 0;
static uint32_t g_orig_msync_calls    = 0;
static uint32_t g_orig_pcloth_calls   = 0;
static uint32_t g_orig_ssao_draw_calls = 0;
static uint32_t g_orig_ssao_rel_calls  = 0;
static uint32_t g_orig_prefl_draw_calls = 0;
static uint32_t g_orig_prefl_rel_calls  = 0;
static float    g_prefl_last_sx         = -1.0f;
static float    g_prefl_last_sy         = -1.0f;
static uint32_t g_orig_dof_calls        = 0;
static uint32_t g_orig_dl_sort_calls    = 0;
static int32_t  g_dl_sort_last_n        = -1;
static uint32_t g_pcloth_last_lod       = 0;
static uint32_t g_test_harness_core     = 0;
static uint32_t g_sub_vfn188_calls      = 0;
static uint32_t g_calc_mtx_calls      = 0;
static uint64_t g_calc_mtx_last_x0    = 0;
static uint64_t g_calc_mtx_last_x1    = 0;
static float    g_pcloth_last_dt      = 0.0f;
static uint64_t g_pcloth_nested_setup = 0ull;
static uint64_t g_pcloth_nested_sim_x1 = 0ull;
static uint64_t g_mock_mcull_ret      = 1ull;
static bool     g_mock_wao_snap       = false;
static uint32_t g_override_count      = 0;
static uint64_t g_override_addrs[64];
static uint32_t g_guest_call_count    = 0;
static CallLog  g_guest_calls[64];
static uint64_t g_frame_sim_step_ns   = 33333333ull;
static bool     g_mock_shdcrop_empty_aabb = false;
static uint32_t g_doubutsugo_sync_calls = 0;
static uint64_t g_sound_mgr_last_x0 = 0, g_sound_mgr_last_x1 = 0, g_sound_mgr_last_x2 = 0;
static bool     g_mock_enable_fa00 = false;
static uint32_t g_fa00_calls = 0;
static uint64_t g_fa00_last_flag = 0;

// Strong override of weak fallback in acnh_perf_hooks.c: proves weak linkage AND clobbers x[0..2]
// so Test 30b proves hle_perf_sound_mgr_calc() preserves argument registers across the drain call!
void game_hot_hle_t14_sync_deferred_doubutsugo(Cpu *c) {
    g_doubutsugo_sync_calls++;
    if (c) {
        c->x[0] = 0xdead0000ull;
        c->x[1] = 0xdead0001ull;
        c->x[2] = 0xdead0002ull;
    }
}

void mock_reset(void) {
    g_gx2_is_real_wiiu    = true;
    g_hle_real_wiiu_policy = false;
    g_heap_destroy_epoch  = 1u;
    g_scene_destroy_epoch = 1u;
    g_gx2_last_rep_ms     = 0.0f;
    g_mock_time_ns        = 1000000000ull;
    g_orig_shadow_calls   = 0;
    g_orig_shdcalc_calls  = 0;
    g_orig_shdcrop_calls  = 0;
    g_orig_shdrel_calls   = 0;
    g_shdcrop_last_diag   = 0.0f;
    g_shd_c0_bind_calls   = 0;
    g_shd_c0_deleg_calls  = 0;
    g_shd_c0_unbind_calls = 0;
    g_shd_c0_last_slice   = 0xFFFFFFFFu;
    g_shd_c0_cnum_seen    = 0;
    g_shd_c0_deleg_ds     = 0;
    g_shd_c0_deleg_cmd    = 0;
    g_orig_envmap_calls   = 0;
    g_envmap_last_faces   = 0;
    g_envmap_max_faces    = 0;
    g_orig_cloth_calls    = 0;
    g_orig_refl_calls     = 0;
    g_orig_frame_calls    = 0;
    g_orig_wao_set_calls  = 0;
    g_orig_wao_draw_calls = 0;
    g_orig_envpal_calls   = 0;
    g_orig_sky_calls      = 0;
    g_orig_spawn0_calls   = 0;
    g_orig_spawn1_calls   = 0;
    g_orig_spawn2_calls   = 0;
    g_orig_weather_calls  = 0;
    g_orig_water_calls    = 0;
    g_orig_putitem_calls  = 0;
    g_orig_grass_calls    = 0;
    g_orig_outside_calls  = 0;
    g_orig_wthr_bb_calls  = 0;
    g_orig_mcull_calls    = 0;
    g_orig_skydome_calls  = 0;
    g_orig_skyenv_calls   = 0;
    g_orig_sound_calls    = 0;
    g_orig_cloth_inst_calls = 0;
    g_orig_pan_env_calls  = 0;
    g_orig_sound_mgr_calls = 0;
    g_sound_mgr_skip_flags_seen = 0;
    g_orig_msync_calls    = 0;
    g_orig_pcloth_calls   = 0;
    g_orig_ssao_draw_calls = 0;
    g_orig_ssao_rel_calls  = 0;
    g_orig_prefl_draw_calls = 0;
    g_orig_prefl_rel_calls  = 0;
    g_prefl_last_sx         = -1.0f;
    g_prefl_last_sy         = -1.0f;
    g_orig_dof_calls        = 0;
    g_orig_dl_sort_calls    = 0;
    g_dl_sort_last_n        = -1;
    g_pcloth_last_lod       = 0;
    g_test_harness_core     = 0;
    g_sub_vfn188_calls      = 0;
    g_calc_mtx_calls      = 0;
    g_calc_mtx_last_x0    = 0;
    g_calc_mtx_last_x1    = 0;
    g_pcloth_last_dt      = 0.0f;
    g_pcloth_nested_setup = 0ull;
    g_pcloth_nested_sim_x1 = 0ull;
    g_mock_mcull_ret      = 1ull;
    g_mock_wao_snap       = false;
    g_override_count      = 0;
    g_guest_call_count    = 0;
    g_frame_sim_step_ns   = 33333333ull;
    g_mock_shdcrop_empty_aabb = false;
    g_doubutsugo_sync_calls = 0;
    g_sound_mgr_last_x0 = 0; g_sound_mgr_last_x1 = 0; g_sound_mgr_last_x2 = 0;
    g_mock_enable_fa00 = false;
    g_fa00_calls = 0;
    g_fa00_last_flag = 0;
}

void     mock_set_real_wiiu(bool en)        { g_gx2_is_real_wiiu = en; }
bool     mock_get_real_wiiu_policy(void)    { return g_hle_real_wiiu_policy; }
void     mock_set_real_wiiu_policy(bool en) { g_hle_real_wiiu_policy = en; }
void     mock_bump_heap_destroy_epoch(void) { g_heap_destroy_epoch++; }
void     mock_bump_scene_destroy_epoch(void){ g_scene_destroy_epoch++; }
void     mock_set_rep_ms(float ms)          { g_gx2_last_rep_ms = ms; }
void     mock_set_shdcrop_empty_aabb(bool en) { g_mock_shdcrop_empty_aabb = en; }

void     mock_set_time_ns(uint64_t t)      { g_mock_time_ns = t; }
void     mock_advance_time_ns(uint64_t dt) { g_mock_time_ns += dt; }
void     mock_set_frame_step_ns(uint64_t dt) { g_frame_sim_step_ns = dt; }
void     mock_set_wao_snap(bool en)        { g_mock_wao_snap = en; }
void     mock_set_mcull_ret(uint64_t v)    { g_mock_mcull_ret = v; }
uint32_t mock_get_shadow_calls(void)       { return g_orig_shadow_calls; }
uint32_t mock_get_shdcalc_calls(void)      { return g_orig_shdcalc_calls; }
uint32_t mock_get_shdcrop_calls(void)      { return g_orig_shdcrop_calls; }
uint32_t mock_get_shdrel_calls(void)       { return g_orig_shdrel_calls; }
float    mock_get_shdcrop_last_diag(void)  { return g_shdcrop_last_diag; }
uint32_t mock_get_shd_c0_bind_calls(void)  { return g_shd_c0_bind_calls; }
uint32_t mock_get_shd_c0_deleg_calls(void) { return g_shd_c0_deleg_calls; }
uint32_t mock_get_shd_c0_unbind_calls(void){ return g_shd_c0_unbind_calls; }
uint32_t mock_get_shd_c0_last_slice(void)  { return g_shd_c0_last_slice; }
uint32_t mock_get_shd_c0_cnum_seen(void)   { return g_shd_c0_cnum_seen; }
uint64_t mock_get_shd_c0_deleg_ds(void)    { return g_shd_c0_deleg_ds; }
uint64_t mock_get_shd_c0_deleg_cmd(void)   { return g_shd_c0_deleg_cmd; }
uint32_t mock_get_envmap_calls(void)       { return g_orig_envmap_calls; }
uint32_t mock_get_envmap_last_faces(void)  { return g_envmap_last_faces; }
uint32_t mock_get_envmap_max_faces(void)   { return g_envmap_max_faces; }
uint32_t mock_get_cloth_calls(void)        { return g_orig_cloth_calls; }
uint32_t mock_get_refl_calls(void)         { return g_orig_refl_calls; }
uint32_t mock_get_frame_calls(void)        { return g_orig_frame_calls; }
uint32_t mock_get_wao_set_calls(void)      { return g_orig_wao_set_calls; }
uint32_t mock_get_wao_draw_calls(void)     { return g_orig_wao_draw_calls; }
uint32_t mock_get_envpal_calls(void)       { return g_orig_envpal_calls; }
uint32_t mock_get_sky_calls(void)          { return g_orig_sky_calls; }
uint32_t mock_get_spawn0_calls(void)       { return g_orig_spawn0_calls; }
uint32_t mock_get_spawn1_calls(void)       { return g_orig_spawn1_calls; }
uint32_t mock_get_spawn2_calls(void)       { return g_orig_spawn2_calls; }
uint32_t mock_get_weather_calls(void)      { return g_orig_weather_calls; }
uint32_t mock_get_water_calls(void)        { return g_orig_water_calls; }
uint32_t mock_get_putitem_calls(void)      { return g_orig_putitem_calls; }
uint32_t mock_get_grass_calls(void)        { return g_orig_grass_calls; }
uint32_t mock_get_outside_calls(void)      { return g_orig_outside_calls; }
uint32_t mock_get_wthr_bb_calls(void)      { return g_orig_wthr_bb_calls; }
uint32_t mock_get_mcull_calls(void)        { return g_orig_mcull_calls; }
uint32_t mock_get_skydome_calls(void)      { return g_orig_skydome_calls; }
uint32_t mock_get_skyenv_calls(void)       { return g_orig_skyenv_calls; }
uint32_t mock_get_sound_calls(void)        { return g_orig_sound_calls; }
uint32_t mock_get_cloth_inst_calls(void)   { return g_orig_cloth_inst_calls; }
uint32_t mock_get_pan_env_calls(void)      { return g_orig_pan_env_calls; }
uint32_t mock_get_sound_mgr_calls(void)    { return g_orig_sound_mgr_calls; }
uint32_t mock_get_sound_mgr_flags(void)    { return g_sound_mgr_skip_flags_seen; }
uint32_t mock_get_doubutsugo_sync_calls(void) { return g_doubutsugo_sync_calls; }
uint64_t mock_get_sound_mgr_last_x0(void)  { return g_sound_mgr_last_x0; }
uint64_t mock_get_sound_mgr_last_x1(void)  { return g_sound_mgr_last_x1; }
uint64_t mock_get_sound_mgr_last_x2(void)  { return g_sound_mgr_last_x2; }
uint32_t mock_get_msync_calls(void)        { return g_orig_msync_calls; }
uint32_t mock_get_pcloth_calls(void)       { return g_orig_pcloth_calls; }
uint32_t mock_get_ssao_draw_calls(void)    { return g_orig_ssao_draw_calls; }
uint32_t mock_get_ssao_rel_calls(void)     { return g_orig_ssao_rel_calls; }
uint32_t mock_get_prefl_draw_calls(void)   { return g_orig_prefl_draw_calls; }
uint32_t mock_get_prefl_rel_calls(void)    { return g_orig_prefl_rel_calls; }
float    mock_get_prefl_last_sx(void)      { return g_prefl_last_sx; }
float    mock_get_prefl_last_sy(void)      { return g_prefl_last_sy; }
bool     mock_get_gate_planar_refl(void)   {
    AcnhPerfConfig cfg;
    acnh_perf_get_config(&cfg);
    return cfg.gate_planar_refl;
}
uint32_t mock_get_strict_invariant_mask(void) {
    AcnhPerfConfig cfg;
    acnh_perf_get_config(&cfg);
    return ((uint32_t)cfg.gate_depth_shadow                                        << 0) |
           ((uint32_t)(!(g_gx2_is_real_wiiu || g_hle_real_wiiu_policy) && cfg.gate_planar_refl) << 1) |
           ((uint32_t)cfg.gate_skydome                                << 2) |
           ((uint32_t)cfg.gate_proc_grass                             << 3) |
           ((uint32_t)cfg.enable_shadow_zoff_comp                     << 4) |
           ((uint32_t)cfg.enable_shadow_static_cache                  << 5) |
           ((uint32_t)cfg.enable_realtime_catchup                     << 6);
}
bool     mock_get_q16_rigid_cloth(void)      { AcnhPerfConfig c; acnh_perf_get_config(&c); return c.q16_rigid_cloth; }
bool     mock_get_gate_sound_update(void)    { AcnhPerfConfig c; acnh_perf_get_config(&c); return c.gate_sound_update; }
bool     mock_get_gate_sound_atten(void)     { AcnhPerfConfig c; acnh_perf_get_config(&c); return c.gate_sound_atten; }
bool     mock_get_gate_depth_shadow_off(void){ AcnhPerfConfig c; acnh_perf_get_config(&c); return c.gate_depth_shadow_off; }
bool     mock_get_b1_midrange_decim(void)    { AcnhPerfConfig c; acnh_perf_get_config(&c); return c.b1_midrange_decim; }
bool     mock_get_fg_npc_30hz(void)          { AcnhPerfConfig c; acnh_perf_get_config(&c); return c.fg_npc_30hz; }
bool     mock_get_outdoor_ev_cull(void)      { AcnhPerfConfig c; acnh_perf_get_config(&c); return c.outdoor_ev_cull; }
bool     mock_get_mcull_path_c_promote(void) { AcnhPerfConfig c; acnh_perf_get_config(&c); return c.mcull_path_c_promote; }
bool     mock_get_mcull_horizon_cull(void)   { AcnhPerfConfig c; acnh_perf_get_config(&c); return c.mcull_horizon_cull; }
bool     mock_get_msync_far_trim(void)       { AcnhPerfConfig c; acnh_perf_get_config(&c); return c.msync_far_trim; }
void     mock_set_perf_enabled(bool en)      { AcnhPerfConfig c; acnh_perf_get_config(&c); c.enabled = en; acnh_perf_set_config(&c); }
uint32_t mock_get_envmap_heavy_interval(void){ AcnhPerfConfig c; acnh_perf_get_config(&c); return c.envmap_heavy_interval; }
uint32_t mock_get_wao_cadence_moving(void)   { AcnhPerfConfig c; acnh_perf_get_config(&c); return c.worldao_cadence_moving; }
uint32_t mock_get_wao_cadence_static(void)   { AcnhPerfConfig c; acnh_perf_get_config(&c); return c.worldao_cadence_static; }
float    mock_get_wao_cut_dist(void)         { AcnhPerfConfig c; acnh_perf_get_config(&c); return c.worldao_cut_dist; }
uint32_t mock_get_dof_calls(void)          { return g_orig_dof_calls; }
uint32_t mock_get_dl_sort_calls(void)      { return g_orig_dl_sort_calls; }
int32_t  mock_get_dl_sort_last_n(void)     { return g_dl_sort_last_n; }
uint32_t mock_get_pcloth_last_lod(void)    { return g_pcloth_last_lod; }
void     mock_set_harness_core(uint32_t c) { g_test_harness_core = c; }
uint32_t mock_get_sub_vfn188_calls(void)   { return g_sub_vfn188_calls; }
uint32_t mock_get_calc_mtx_calls(void)     { return g_calc_mtx_calls; }
uint64_t mock_get_calc_mtx_last_x0(void)   { return g_calc_mtx_last_x0; }
uint64_t mock_get_calc_mtx_last_x1(void)   { return g_calc_mtx_last_x1; }
float    mock_get_pcloth_last_dt(void)     { return g_pcloth_last_dt; }
void     mock_set_pcloth_nested(uint64_t setup_va, uint64_t sim_x1) {
    g_pcloth_nested_setup  = setup_va;
    g_pcloth_nested_sim_x1 = sim_x1;
}
void     mock_enable_fa00(bool en)          { g_mock_enable_fa00 = en; }
uint32_t mock_get_fa00_calls(void)          { return g_fa00_calls; }
uint64_t mock_get_fa00_last_flag(void)      { return g_fa00_last_flag; }
uint32_t mock_get_override_count(void)     { return g_override_count; }
uint64_t mock_get_override_addr(uint32_t i){ return i < 64 ? g_override_addrs[i] : 0; }
uint32_t mock_get_guest_call_count(void)   { return g_guest_call_count; }
void     mock_clear_guest_calls(void)      { g_guest_call_count = 0; }
uint64_t mock_get_guest_call_addr(uint32_t i) { return i < 64 ? g_guest_calls[i].addr : 0; }
uint64_t mock_get_guest_call_x0(uint32_t i)   { return i < 64 ? g_guest_calls[i].x0 : 0; }
uint64_t mock_get_guest_call_x1(uint32_t i)   { return i < 64 ? g_guest_calls[i].x1 : 0; }

uint64_t wiiu_time_ns(void) {
    return g_mock_time_ns;
}

static void orig_shadow(Cpu *c) { (void)c; g_orig_shadow_calls++; }
static void orig_shdcalc(Cpu *c) {
    g_orig_shdcalc_calls++;
    // Mirror 0x02aa337c..0x02aa3398: copy x1(48B) + x2(16B) -> [casc_ptr + 0x320..0x35f]
    uint32_t ds = (uint32_t)c->x[0];
    uint64_t casc = 0;
    memcpy(&casc, c->mem + ds + 0x378u, 8u);
    if (casc) {
        memcpy(c->mem + (uint32_t)casc + 0x320u, c->mem + (uint32_t)c->x[1], 48u);
        memcpy(c->mem + (uint32_t)casc + 0x350u, c->mem + (uint32_t)c->x[2], 16u);
    }
}
static void orig_shdcrop(Cpu *c) {
    g_orig_shdcrop_calls++;
    uint32_t casc = (uint32_t)c->x[0];
    uint32_t w2   = (uint32_t)c->x[2];
    float diag = 100.0f;
    memcpy(&diag, c->mem + casc + 0x124u, 4u);
    g_shdcrop_last_diag = diag;
    if (g_mock_shdcrop_empty_aabb) {
        return; // Mirror 0x02aa3570 empty-AABB early return (leaves [casc+0x5c0..0x5cf] & P_light untouched!)
    }
    if (!(diag > 1.0f)) diag = 100.0f;
    // Copy V_light [casc+0x150..0x17f] -> [casc+0x270..0x29f]
    memcpy(c->mem + casc + 0x270u, c->mem + casc + 0x150u, 48u);
    // Build deterministic P_light from diag and camera view tx at [casc+0x32c]
    float cam_tx = 0.0f;
    memcpy(&cam_tx, c->mem + casc + 0x32cu, 4u);
    float p[16];
    memset(p, 0, sizeof p);
    p[0]  = 2.0f / diag;
    p[3]  = -(cam_tx * 0.005f);
    p[5]  = 2.0f / diag;
    p[7]  = 0.0f;
    p[10] = -0.01f;
    p[11] = 0.1f;
    p[14] = (w2 == 0u) ? 0.004f : 0.0f; // Non-zero projective LiSPSM w_c term when w2 == 0!
    p[15] = 1.0f;
    memcpy(c->mem + casc + 0x2a0u, p, 64u);
    // Mode 2 writes cropped scissor; Mode 0/1 writes full {0,0,1,1} (exact 0x02aa3570:866-867).
    float sc[4] = { (w2 == 2u) ? 0.1f : 0.0f, (w2 == 2u) ? 0.1f : 0.0f,
                    (w2 == 2u) ? 0.8f : 1.0f, (w2 == 2u) ? 0.8f : 1.0f };
    memcpy(c->mem + casc + 0x5c0u, sc, 16u);
}
static void orig_shdrel(Cpu *c) {
    g_orig_shdrel_calls++;
    uint32_t ds = (uint32_t)c->x[0];
    uint64_t zero = 0ull;
    memcpy(c->mem + ds + 0x558u, &zero, 8u);
}
static void orig_envmap(Cpu *c) {
    g_orig_envmap_calls++;
    uint32_t mgr = (uint32_t)c->x[0];
    uint32_t cam = (uint32_t)c->x[3];
    if (cam) {
        memcpy(c->mem + mgr + 0x8c0u, c->mem + cam + 0x44u, 12u);
    }
    uint32_t n   = *(uint32_t *)(c->mem + mgr + 0xd80u);
    uint64_t arr = *(uint64_t *)(c->mem + mgr + 0xd88u);
    uint32_t faces_this_frame = 0u;
    for (uint32_t i = 0; i < n && i < 8u; i++) {
        uint32_t p = (uint32_t)arr + i * 0x1b8u;
        if (*(uint64_t *)(c->mem + p + 0x160u) != 0ull) {
            uint8_t start_f = c->mem[p + 0x1b0u];
            uint8_t end_f   = c->mem[p + 0x1b1u];
            if (start_f < 6u && end_f > start_f) {
                uint8_t capped_end = (end_f > 6u) ? 6u : end_f;
                faces_this_frame += (uint32_t)(capped_end - start_f);
            }
            c->mem[p + 0x1b0u] = end_f;
        }
    }
    g_envmap_last_faces = faces_this_frame;
    if (faces_this_frame > g_envmap_max_faces) g_envmap_max_faces = faces_this_frame;
}
static void orig_cloth(Cpu *c)  { c->x[0] = 0ull; g_orig_cloth_calls++; }
static void orig_refl(Cpu *c)   { (void)c; g_orig_refl_calls++; }
static void orig_frame(Cpu *c)  {
    (void)c;
    g_orig_frame_calls++;
    g_mock_time_ns += g_frame_sim_step_ns;
}
static void orig_worldao_set_center(Cpu *c) {
    g_orig_wao_set_calls++;
    uint32_t obj = (uint32_t)c->x[0];
    uint32_t pos = (uint32_t)c->x[1];
    float x, y, z;
    memcpy(&x, c->mem + pos + 0u, 4u);
    memcpy(&y, c->mem + pos + 4u, 4u);
    memcpy(&z, c->mem + pos + 8u, 4u);
    if (g_mock_wao_snap) {
        x = (float)((int)(x * 2.0f)) * 0.5f;
        z = (float)((int)(z * 2.0f)) * 0.5f;
    }
    memcpy(c->mem + obj + 0x734u, &x, 4u);
    memcpy(c->mem + obj + 0x738u, &y, 4u);
    memcpy(c->mem + obj + 0x73cu, &z, 4u);
}
static void orig_worldao_draw_impl(Cpu *c) { (void)c; g_orig_wao_draw_calls++; }
static void orig_envpal(Cpu *c) { (void)c; g_orig_envpal_calls++; }
static void orig_sky(Cpu *c) {
    g_orig_sky_calls++;
    float x = v_getf32(&c->v[0], 0);
    float y = v_getf32(&c->v[1], 0);
    float z = v_getf32(&c->v[2], 0);
    float r = x * 0.25f + 0.5f;
    float g = y * 0.25f + 0.6f;
    float b = z * 0.25f + 0.7f;
    float a = 1.0f;
    uint32_t ur, ug, ub, ua;
    memcpy(&ur, &r, 4); memcpy(&ug, &g, 4); memcpy(&ub, &b, 4); memcpy(&ua, &a, 4);
    v_set32(&c->v[0], ur);
    v_set32(&c->v[1], ug);
    v_set32(&c->v[2], ub);
    v_set32(&c->v[3], ua);
}
static void orig_spawn0(Cpu *c) { g_orig_spawn0_calls++; c->x[0] = 1ull; }
static void orig_spawn1(Cpu *c) {
    g_orig_spawn1_calls++;
    uint32_t out_id = 0x1234u;
    memcpy(c->mem + (uint32_t)c->x[1], &out_id, 4u);
    c->x[0] = 1ull;
}
static void orig_spawn2(Cpu *c) {
    g_orig_spawn2_calls++;
    uint32_t out_id = 0x5678u;
    memcpy(c->mem + (uint32_t)c->x[1], &out_id, 4u);
    c->x[0] = 1ull;
}
static void orig_weather(Cpu *c) { (void)c; g_orig_weather_calls++; }
static void orig_water(Cpu *c)   { g_orig_water_calls++; c->x[0] = 1ull; }
static void orig_putitem(Cpu *c) { (void)c; g_orig_putitem_calls++; }
static void orig_grass(Cpu *c)   { (void)c; g_orig_grass_calls++; }
static void orig_outside(Cpu *c) { (void)c; g_orig_outside_calls++; }
static void orig_wthr_bb(Cpu *c) { (void)c; g_orig_wthr_bb_calls++; }
static void orig_mcull(Cpu *c)   { g_orig_mcull_calls++; c->x[0] = g_mock_mcull_ret; }
static void orig_skydome(Cpu *c) { (void)c; g_orig_skydome_calls++; }
static void orig_skyenv(Cpu *c)  { (void)c; g_orig_skyenv_calls++; }
static void orig_sound(Cpu *c)   { (void)c; g_orig_sound_calls++; }
static void orig_cloth_inst(Cpu *c) { (void)c; g_orig_cloth_inst_calls++; }
static void orig_pan_env(Cpu *c) { (void)c; g_orig_pan_env_calls++; }
static void orig_sound_mgr(Cpu *c) {
    g_orig_sound_mgr_calls++;
    g_sound_mgr_last_x0 = c->x[0];
    g_sound_mgr_last_x1 = c->x[1];
    g_sound_mgr_last_x2 = c->x[2];
    uint32_t s32 = (uint32_t)c->x[0];
    uint32_t flg = 0;
    memcpy(&flg, c->mem + s32 + 0x1a96d8u, 4u);
    if (flg != 0u) g_sound_mgr_skip_flags_seen++;
    uint32_t zero = 0u;
    memcpy(c->mem + s32 + 0x1a96d8u, &zero, 4u); // Mirror 0x0205653c reset
}
static void orig_model_sync(Cpu *c) {
    g_orig_msync_calls++;
    uint32_t mc32 = (uint32_t)c->x[0];
    uint32_t xf32 = (uint32_t)c->x[1];
    uint64_t model = 0ull;
    memcpy(&model, c->mem + mc32 + 0x8a8u, 8u);
    if (!model || !xf32) return;
    uint32_t m32 = (uint32_t)model;
    // Mirror 0x01044d00: set dirty bit 0, write 3x4 matrix + scale (AttachTransform 0x0105a5c0 unattached -> identity)
    c->mem[m32 + 0x280u] |= 1u;
    uint64_t vt = 0ull, v188 = 0ull, att = 0ull;
    memcpy(&vt, c->mem + xf32, 8u);
    if (vt) memcpy(&v188, c->mem + (uint32_t)vt + 0x188u, 8u);
    memcpy(&att, c->mem + xf32 + 0x2e8u, 8u);
    if (v188 == 0x0105a5c0ull && att == 0ull) {
        static const float k_id[12] = { 1,0,0,0, 0,1,0,0, 0,0,1,0 };
        memcpy(c->mem + m32 + 0x238u, k_id, 48u);
    } else {
        float rot_x = 0.0f;
        memcpy(&rot_x, c->mem + xf32 + 0x2b0u, 4u);
        float one = 1.0f + rot_x * 0.001f, zero = 0.0f;
        memcpy(c->mem + m32 + 0x238u, &one, 4u);
        memcpy(c->mem + m32 + 0x23cu, &zero, 4u);
        memcpy(c->mem + m32 + 0x240u, &zero, 4u);
        memcpy(c->mem + m32 + 0x244u, c->mem + xf32 + 0x278u, 4u);
        memcpy(c->mem + m32 + 0x248u, &zero, 4u);
        memcpy(c->mem + m32 + 0x24cu, &one, 4u);
        memcpy(c->mem + m32 + 0x250u, &zero, 4u);
        memcpy(c->mem + m32 + 0x254u, c->mem + xf32 + 0x27cu, 4u);
        memcpy(c->mem + m32 + 0x258u, &zero, 4u);
        memcpy(c->mem + m32 + 0x25cu, &zero, 4u);
        memcpy(c->mem + m32 + 0x260u, &one, 4u);
        memcpy(c->mem + m32 + 0x264u, c->mem + xf32 + 0x280u, 4u);
    }
    memcpy(c->mem + m32 + 0x268u, c->mem + xf32 + 0x2a0u, 12u);
    // Mirror 0x02ab7c60: clears bit 0 ONLY when animMgr == 0 || cb != 0 (Path 3 leaves bit 0 set!)
    uint64_t anim = 0ull, cb = 0ull;
    memcpy(&anim, c->mem + m32 + 0x50u, 8u);
    memcpy(&cb,   c->mem + m32 + 0x58u, 8u);
    if (anim == 0ull || cb != 0ull) {
        c->mem[m32 + 0x280u] &= 0xfeu;
    }
}
static void orig_phive_cloth(Cpu *c) {
    g_orig_pcloth_calls++;
    g_pcloth_last_dt  = v_getf32(&c->v[0], 0);
    g_pcloth_last_lod = acnh_perf_get_cloth_lod(g_test_harness_core);
    if (g_pcloth_nested_setup != 0ull) {
        uint64_t saved_x0 = c->x[0];
        uint64_t saved_x1 = c->x[1];
        c->x[0] = g_pcloth_nested_setup;
        acnh_perf_gate_cloth_instance(c);
        c->x[1] = g_pcloth_nested_sim_x1;
        acnh_perf_gate_havok_cloth(c);
        c->x[0] = saved_x0;
        c->x[1] = saved_x1;
    }
}

static void orig_ssao_draw(Cpu *c) { (void)c; g_orig_ssao_draw_calls++; }
static void orig_ssao_rel(Cpu *c)  { (void)c; g_orig_ssao_rel_calls++; }
static void orig_prefl_draw(Cpu *c){
    g_orig_prefl_draw_calls++;
    g_prefl_last_sx = -1.0f;
    g_prefl_last_sy = -1.0f;
    if (c && c->mem && c->x[0] >= 0x10000ull && c->x[0] + 0x428ull <= 0x200000ull) {
        uint64_t p420 = 0ull;
        memcpy(&p420, c->mem + (uint32_t)c->x[0] + 0x420u, 8u);
        if (p420 >= 0x10000ull && p420 + 0x328ull <= 0x200000ull) {
            memcpy(&g_prefl_last_sx, c->mem + (uint32_t)p420 + 0x320u, 4u);
            memcpy(&g_prefl_last_sy, c->mem + (uint32_t)p420 + 0x324u, 4u);
        }
        // Mirror AArch64 caller-saved x0 clobber inside f_2b1eb10 (x0 = p420)!
        c->x[0] = p420;
    }
}
static void orig_prefl_rel(Cpu *c) { (void)c; g_orig_prefl_rel_calls++; }
static void orig_dof_draw(Cpu *c)  { (void)c; g_orig_dof_calls++; }
static void orig_dl_sort(Cpu *c)   {
    g_orig_dl_sort_calls++;
    if (c && c->mem && c->x[0]) {
        int32_t n = 0;
        memcpy(&n, c->mem + (uint32_t)c->x[0] + 0x3cu, 4u);
        g_dl_sort_last_n = n;
    }
}

static void orig_fa00(Cpu *c) {
    g_fa00_calls++;
    g_fa00_last_flag = c->x[2];
}

static void orig_calc_mtx(Cpu *c) {
    g_calc_mtx_calls++;
    g_calc_mtx_last_x0 = c->x[0];
    g_calc_mtx_last_x1 = c->x[1];
    uint32_t m32 = (uint32_t)c->x[0];
    uint64_t anim = 0ull, cb = 0ull;
    memcpy(&anim, c->mem + m32 + 0x50u, 8u);
    memcpy(&cb,   c->mem + m32 + 0x58u, 8u);
    if (anim == 0ull || cb != 0ull) {
        c->mem[m32 + 0x280u] &= 0xfeu;
    }
}

GuestFn dispatch_lookup(uint64_t addr) {
    switch (addr) {
        case ACNH_PERF_VA_DEPTH_SHADOW_DRAW:    return orig_shadow;
        case ACNH_PERF_VA_DEPTH_SHADOW_CALC:    return orig_shdcalc;
        case ACNH_PERF_VA_DEPTH_SHADOW_CROP:    return orig_shdcrop;
        case ACNH_PERF_VA_DEPTH_SHADOW_RELEASE: return orig_shdrel;
        case ACNH_PERF_VA_DEPTH_SHADOW_CB:      return orig_shadow;
        case ACNH_PERF_VA_ENVMAP_DRAW:        return orig_envmap;
        case ACNH_PERF_VA_REFLECTION_CB:      return orig_refl;
        case ACNH_PERF_VA_HAVOK_CLOTH_SIM:    return orig_cloth;
        case ACNH_PERF_VA_APP_GF_PROC_FRAME:  return orig_frame;
        case ACNH_PERF_VA_WORLDAO_SET_CENTER: return orig_worldao_set_center;
        case ACNH_PERF_VA_WORLDAO_DRAW_IMPL:  return orig_worldao_draw_impl;
        case ACNH_PERF_VA_ENV_PALETTE_CALC:   return orig_envpal;
        case ACNH_PERF_VA_SKY_ATMO_CALC:      return orig_sky;
        case ACNH_PERF_VA_SPAWN_CHECK_0:      return orig_spawn0;
        case ACNH_PERF_VA_SPAWN_SCAN_1:       return orig_spawn1;
        case ACNH_PERF_VA_SPAWN_SCAN_2:       return orig_spawn2;
        case ACNH_PERF_VA_WEATHER_WIND_CALC:  return orig_weather;
        case ACNH_PERF_VA_WATER_WAVE_CALC:    return orig_water;
        case ACNH_PERF_VA_PUTITEM_PRIORITY:   return orig_putitem;
        case ACNH_PERF_VA_PROC_GRASS:         return orig_grass;
        case ACNH_PERF_VA_FIELD_OUTSIDE_OBJ:  return orig_outside;
        case ACNH_PERF_VA_WEATHER_BB_SYNC:    return orig_wthr_bb;
        case ACNH_PERF_VA_MODEL_COMP_CALC_CULL: return orig_mcull;
        case ACNH_PERF_VA_SKYDOME_CALC:       return orig_skydome;
        case ACNH_PERF_VA_SKY_ENV_CTRL:       return orig_skyenv;
        case ACNH_PERF_VA_SOUND_EMITTER_ATTEN: return orig_sound;
        case ACNH_PERF_VA_HAVOK_CLOTH_EVAL:   return orig_cloth_inst;
        case ACNH_PERF_VA_PANORAMA_ENV_LERP:  return orig_pan_env;
        case ACNH_PERF_VA_SOUND_MGR_CALC:     return orig_sound_mgr;
        case ACNH_PERF_VA_MODEL_SYNC_TRANSFORM: return orig_model_sync;
        case ACNH_PERF_VA_PHIVE_CLOTH_CALC:   return orig_phive_cloth;
        case ACNH_PERF_VA_SSAO_DRAW:          return orig_ssao_draw;
        case ACNH_PERF_VA_SSAO_RELEASE:       return orig_ssao_rel;
        case ACNH_PERF_VA_PLANAR_REFL_DRAW:   return orig_prefl_draw;
        case ACNH_PERF_VA_PLANAR_REFL_RELEASE: return orig_prefl_rel;
        case ACNH_PERF_VA_DOF_DRAW:           return orig_dof_draw;
        case ACNH_PERF_VA_DRAWLIST_SORT:      return orig_dl_sort;
        case 0x02f5fa00ull:                 return g_mock_enable_fa00 ? orig_fa00 : NULL;
        case 0x02ab7c60ull:
        case ACNH_PERF_VA_MODEL_CALC_MTX:     return orig_calc_mtx;
        default: return NULL;
    }
}

void guest_call(Cpu *c, uint64_t addr) {
    if (g_guest_call_count < 64u) {
        g_guest_calls[g_guest_call_count].addr = addr;
        g_guest_calls[g_guest_call_count].x0   = c->x[0];
        g_guest_calls[g_guest_call_count].x1   = c->x[1];
        g_guest_calls[g_guest_call_count].x8   = c->x[8];
        g_guest_calls[g_guest_call_count].lr   = c->x[30];
        g_guest_call_count++;
    }
    if (addr == 0x01555550ull || addr == 0x01059d80ull || addr == 0x01604e80ull || addr == 0x0105a5c0ull) {
        // Mock TransformComponent subclass vfn_188: write 48B Matrix34f into AAPCS64 indirect buffer x8!
        g_sub_vfn188_calls++;
        uint32_t xf32 = (uint32_t)c->x[0];
        uint32_t dst  = (uint32_t)c->x[8];
        uint64_t attach_ptr = 0ull;
        memcpy(&attach_ptr, c->mem + xf32 + 0x2e8u, 8u);
        if (addr == 0x0105a5c0ull && attach_ptr == 0ull) {
            // Unattached AttachTransform writes constant 48B identity matrix
            static const float k_id[12] = { 1,0,0,0, 0,1,0,0, 0,0,1,0 };
            memcpy(c->mem + dst, k_id, 48u);
        } else {
            float rot_x = 0.0f;
            memcpy(&rot_x, c->mem + xf32 + 0x2b0u, 4u);
            float one = 1.0f + rot_x * 0.001f, zero = 0.0f;
            memcpy(c->mem + dst + 0x00u, &one, 4u);
            memcpy(c->mem + dst + 0x04u, &zero, 4u);
            memcpy(c->mem + dst + 0x08u, &zero, 4u);
            memcpy(c->mem + dst + 0x0cu, c->mem + xf32 + 0x278u, 4u);
            memcpy(c->mem + dst + 0x10u, &zero, 4u);
            memcpy(c->mem + dst + 0x14u, &one, 4u);
            memcpy(c->mem + dst + 0x18u, &zero, 4u);
            memcpy(c->mem + dst + 0x1cu, c->mem + xf32 + 0x27cu, 4u);
            memcpy(c->mem + dst + 0x20u, &zero, 4u);
            memcpy(c->mem + dst + 0x24u, &zero, 4u);
            memcpy(c->mem + dst + 0x28u, &one, 4u);
            memcpy(c->mem + dst + 0x2cu, c->mem + xf32 + 0x280u, 4u);
        }
    } else if (addr == ACNH_PERF_VA_MODEL_CALC_MTX) {
        // Mock gsys::Model::calcMtx(model, 7)
        g_calc_mtx_calls++;
        uint32_t m32 = (uint32_t)c->x[0];
        uint64_t anim = 0ull, cb = 0ull;
        memcpy(&anim, c->mem + m32 + 0x50u, 8u);
        memcpy(&cb,   c->mem + m32 + 0x58u, 8u);
        if (anim == 0ull || cb != 0ull) {
            c->mem[m32 + 0x280u] &= 0xfeu;
        }
    } else if (addr == ACNH_PERF_VA_VIEW_SET_FALLBACK_TEX) {
        // Mock 0x02ade7a0(view, slot): store sentinel fallback ptr at [view + 0x20 + slot*8]
        uint32_t view = (uint32_t)c->x[0];
        uint32_t slot = (uint32_t)c->x[1];
        uint64_t fb   = 0xFACE0000ull + (uint64_t)slot;
        memcpy(c->mem + view + 0x20u + (slot << 3), &fb, 8u);
    } else if (addr == ACNH_PERF_VA_DEPTH_SHADOW_BIND) {
        g_shd_c0_bind_calls++;
        g_shd_c0_last_slice = (uint32_t)c->x[2];
        uint32_t ds = (uint32_t)(c->x[0] - 0x380ull);
        memcpy(&g_shd_c0_cnum_seen, c->mem + ds + 0x238u, 4u);
    } else if (addr == ACNH_PERF_VA_DEPTH_SHADOW_CB) {
        g_shd_c0_deleg_calls++;
        uint32_t arg = (uint32_t)c->x[1];
        memcpy(&g_shd_c0_last_slice, c->mem + arg + 0x00u, 4u);
        memcpy(&g_shd_c0_deleg_ds,   c->mem + arg + 0x08u, 8u);
        memcpy(&g_shd_c0_deleg_cmd,  c->mem + arg + 0x10u, 8u);
    } else if (addr == ACNH_PERF_VA_DEPTH_SHADOW_UNBIND) {
        g_shd_c0_unbind_calls++;
        g_shd_c0_last_slice = (uint32_t)c->x[2];
    }
}

void hle_override(uint64_t guest_addr, void (*fn)(Cpu *c), const char *name) {
    (void)fn; (void)name;
    if (g_override_count < 64u) {
        g_override_addrs[g_override_count++] = guest_addr;
    }
}

void mock_enable_catchup(bool en) {
    AcnhPerfConfig cfg;
    acnh_perf_get_config(&cfg);
    cfg.enable_realtime_catchup = en;
    acnh_perf_set_config(&cfg);
}

void mock_enable_actor_stagger(bool en) {
    AcnhPerfConfig cfg;
    acnh_perf_get_config(&cfg);
    cfg.enable_actor_phase_stagger = en;
    acnh_perf_set_config(&cfg);
}

void mock_enable_foliage_stagger(void) {
    AcnhPerfConfig cfg;
    acnh_perf_get_config(&cfg);
    cfg.enable_foliage_stagger = true;
    acnh_perf_set_config(&cfg);
}

void mock_enable_small_prop_cull(bool en) {
    AcnhPerfConfig cfg;
    acnh_perf_get_config(&cfg);
    cfg.enable_small_prop_cull = en;
    acnh_perf_set_config(&cfg);
}

void mock_enable_comp_vtable(bool en) {
    AcnhPerfConfig cfg;
    acnh_perf_get_config(&cfg);
    cfg.gate_comp_vtable = en;
    acnh_perf_set_config(&cfg);
}

void mock_enable_model_cull(bool en) {
    AcnhPerfConfig cfg;
    acnh_perf_get_config(&cfg);
    cfg.gate_model_cull = en;
    acnh_perf_set_config(&cfg);
}

void mock_enable_skel_stagger(bool en) {
    AcnhPerfConfig cfg;
    acnh_perf_get_config(&cfg);
    cfg.enable_skel_stagger = en;
    acnh_perf_set_config(&cfg);
}

void mock_enable_sound_update(bool en) {
    AcnhPerfConfig cfg;
    acnh_perf_get_config(&cfg);
    cfg.gate_sound_update = en;
    acnh_perf_set_config(&cfg);
}

void mock_enable_phive_cloth(bool en) {
    AcnhPerfConfig cfg;
    acnh_perf_get_config(&cfg);
    cfg.gate_phive_cloth = en;
    acnh_perf_set_config(&cfg);
}

extern void acnh_perf_set_model_sync_t2(bool en);
void mock_enable_model_sync_t2(bool en) {
    acnh_perf_set_model_sync_t2(en);
}

// The legacy temporal gates remain explicitly opt-in for their regression tests.
void mock_enable_legacy_shadow_gate(void) {
    AcnhPerfConfig cfg;
    acnh_perf_get_config(&cfg);
    cfg.gate_depth_shadow = cfg.gate_depth_shadow_calc = true;
    cfg.shadow_cadence_normal = 3u;
    cfg.shadow_cadence_static = 5u;
    acnh_perf_set_config(&cfg);
}

void mock_enable_shadow_gate_15hz(void) {
    AcnhPerfConfig cfg;
    acnh_perf_get_config(&cfg);
    cfg.gate_depth_shadow = cfg.gate_depth_shadow_calc = true;
    cfg.shadow_cadence_normal = 2u;
    cfg.shadow_cadence_static = 2u;
    acnh_perf_set_config(&cfg);
}

void mock_enable_legacy_sky_gate(void) {
    AcnhPerfConfig cfg;
    acnh_perf_get_config(&cfg);
    cfg.gate_sky_atmo = cfg.gate_water_wave = cfg.gate_weather_bb = true;
    cfg.gate_skydome = cfg.gate_sky_env_ctrl = cfg.gate_panorama_env = true;
    acnh_perf_set_config(&cfg);
}

void mock_set_scene_3d_draw_threshold(uint32_t thr) {
    AcnhPerfConfig cfg;
    acnh_perf_get_config(&cfg);
    cfg.scene_3d_draw_threshold = thr;
    acnh_perf_set_config(&cfg);
}

uint32_t mock_get_fast_flags(void) {
    return acnh_perf_fast_flags();
}

_Static_assert(ACNH_DIAG_PROFILERS == 0, "PROD_PROF_OFF requires ACNH_DIAG_PROFILERS == 0");
_Static_assert(ACNH_PHASE_TIMERS == 0, "PROD_PROF_OFF requires ACNH_PHASE_TIMERS == 0");
_Static_assert(_Alignof(AcnhC1Tel) == 32u, "AcnhC1Tel must be 32-byte cache-line aligned");
_Static_assert(_Alignof(AcnhC0Tel) == 32u, "AcnhC0Tel must be 32-byte cache-line aligned");
_Static_assert(_Alignof(AcnhC2Tel) == 32u, "AcnhC2Tel must be 32-byte cache-line aligned");

void mock_c1_tel_record_phase(uint32_t idx, uint64_t dt_ns) {
    ACNH_C1_BEGIN();
    g_mock_time_ns += dt_ns;
    ACNH_C1_END(idx);
}

void mock_c1_tel_record_nested_rdr_shd(uint64_t rdr_before_ns, uint64_t shd_ns, uint64_t rdr_after_ns) {
    ACNH_C1_BEGIN();
    g_mock_time_ns += rdr_before_ns;
    {
        ACNH_C1_BEGIN();
        g_mock_time_ns += shd_ns;
        ACNH_C1_END(ACNH_C1_SHD);
    }
    g_mock_time_ns += rdr_after_ns;
    ACNH_C1_END(ACNH_C1_RDR);
}

void mock_c1_tel_set_main_cpu(const void *cp) {
    ACNH_C1_SET_MAIN_CPU(cp);
}

bool mock_c1_tel_is_main_cpu(const void *cp) {
    return ACNH_C1_IS_MAIN_CPU(cp);
}

void mock_c0_tel_add(uint32_t which, uint64_t dt_ns) {
    uint32_t t0 = wiiu_tb32();
    g_mock_time_ns += dt_ns;
    if (which == 0u) {
        ACNH_C0_ADD(amc, t0);
    } else {
        ACNH_C0_ADD(rnd, t0);
    }
}

void mock_c2_tel_add(uint32_t which, uint64_t dt_ns) {
    uint32_t t0 = wiiu_tb32();
    g_mock_time_ns += dt_ns;
    if (which == 0u) {
        ACNH_C2_ADD(amc, t0);
    } else if (which == 1u) {
        ACNH_C2_ADD(rnd, t0);
    } else {
        ACNH_C2_ADD(shd, t0);
    }
}

void mock_c1_tel_set_raw(uint32_t idx, uint32_t val) {
    if (idx < (uint32_t)ACNH_C1_COUNT) {
        g_acnh_c1_tel.tb[idx] = val;
    }
}

void mock_c0_tel_set_raw(uint32_t amc_tb, uint32_t amc_cnt, uint32_t rnd_tb, uint32_t rnd_cnt) {
    g_acnh_c0_tel.amc_tb  = amc_tb;
    g_acnh_c0_tel.amc_cnt = amc_cnt;
    g_acnh_c0_tel.rnd_tb  = rnd_tb;
    g_acnh_c0_tel.rnd_cnt = rnd_cnt;
}

void mock_c2_tel_set_raw(uint32_t amc_tb, uint32_t amc_cnt, uint32_t rnd_tb, uint32_t rnd_cnt,
                         uint32_t shd_tb, uint32_t shd_cnt) {
    g_acnh_c2_tel.amc_tb  = amc_tb;
    g_acnh_c2_tel.amc_cnt = amc_cnt;
    g_acnh_c2_tel.rnd_tb  = rnd_tb;
    g_acnh_c2_tel.rnd_cnt = rnd_cnt;
    g_acnh_c2_tel.shd_tb  = shd_tb;
    g_acnh_c2_tel.shd_cnt = shd_cnt;
}

extern void acnh_perf_test_set_core_id(uint32_t cid);

typedef struct SmpWorkerArg {
    uint8_t *mem;
    uint32_t core_id;
    uint32_t iters;
    volatile uint32_t *stop_flag;
} SmpWorkerArg;

static void *smp_writer_thread(void *p) {
    SmpWorkerArg *a = (SmpWorkerArg *)p;
    acnh_perf_test_set_core_id(0u);
    for (uint32_t i = 0u; i < a->iters; i++) {
        uint64_t fc = 100ull + (uint64_t)i;
        acnh_perf_on_frame_end(fc, 1100u, 38000000ull);
        float shift = (float)(i & 15u) * 0.2f;
        acnh_perf_update_live_camera(shift, 20.0f, 50.0f, shift, 0.0f, 0.0f,
                                     1.0f, 0.0f, 0.0f, -shift,
                                     0.0f, 1.0f, 0.0f, 0.0f,
                                     0.0f, 0.0f, 1.0f, -50.0f);
        if ((i & 63u) == 63u) {
            // Trigger camera-cut epoch bump + scene-reset epoch bump under live worker load!
            acnh_perf_update_live_camera(shift + 20.0f, 20.0f, 50.0f, shift + 20.0f, 0.0f, 0.0f,
                                         1.0f, 0.0f, 0.0f, -(shift + 20.0f),
                                         0.0f, 1.0f, 0.0f, 0.0f,
                                         0.0f, 0.0f, 1.0f, -50.0f);
        }
        if ((i & 255u) == 255u) {
            acnh_perf_notify_scene_change();
        }
    }
    __atomic_store_n(a->stop_flag, 1u, __ATOMIC_RELEASE);
    return NULL;
}

static void *smp_worker_thread(void *p) {
    SmpWorkerArg *a = (SmpWorkerArg *)p;
    acnh_perf_test_set_core_id(a->core_id);
    Cpu c;
    memset(&c, 0, sizeof c);
    c.mem = a->mem;
    c.sp  = 0x180000ull - (uint64_t)a->core_id * 0x1000ull;
    uint32_t act_va = 0x33040u + a->core_id * 0x100u;
    uint32_t mc_va  = 0x82000u + a->core_id * 0x1000u;
    uint32_t xf_va  = 0x82900u + a->core_id * 0x1000u;
    uint32_t cl_va  = 0x92000u + a->core_id * 0x40u;
    uint32_t md_va  = 0x92400u;
    uint32_t dt_bits;
    float dt = 1.0f / 30.0f;
    memcpy(&dt_bits, &dt, 4u);
    while (__atomic_load_n(a->stop_flag, __ATOMIC_ACQUIRE) == 0u) {
        (void)acnh_perf_should_skip_actor_phase(a->mem, (uint64_t)act_va, 0u);
        (void)acnh_perf_should_stagger_skel_distant_rig(0x40080ull + a->core_id * 0x40ull,
                                                        0.0f, 0.0f, 65.0f, true);
        c.x[0] = (uint64_t)mc_va;
        c.x[1] = (uint64_t)xf_va;
        hle_perf_model_sync_transform(&c);
        c.x[0] = (uint64_t)cl_va;
        c.x[1] = (uint64_t)md_va;
        v_set32(&c.v[0], dt_bits);
        hle_perf_phive_cloth_calc(&c);
    }
    return NULL;
}

uint32_t mock_run_smp_stress(uint8_t *mem, uint32_t iters) {
    volatile uint32_t stop_flag = 0u;
    pthread_t tw, workers[3];
    SmpWorkerArg wa = { mem, 0u, iters, &stop_flag };
    SmpWorkerArg args[3] = {
        { mem, 0u, iters, &stop_flag },
        { mem, 1u, iters, &stop_flag },
        { mem, 2u, iters, &stop_flag },
    };
    for (int i = 0; i < 3; i++) {
        pthread_create(&workers[i], NULL, smp_worker_thread, &args[i]);
    }
    pthread_create(&tw, NULL, smp_writer_thread, &wa);
    pthread_join(tw, NULL);
    for (int i = 0; i < 3; i++) {
        pthread_join(workers[i], NULL);
    }
    acnh_perf_test_set_core_id(0u);
    return 1u;
}
"""


class V128(ctypes.Structure):
    _fields_ = [("b", ctypes.c_uint8 * 16)]


class Cpu(ctypes.Structure):
    _fields_ = [
        ("x", ctypes.c_uint64 * 32),
        ("sp", ctypes.c_uint64),
        ("pc", ctypes.c_uint64),
        ("nzcv", ctypes.c_uint64),
        ("tpidr", ctypes.c_uint64),
        ("tpidrro", ctypes.c_uint64),
        ("excl_addr", ctypes.c_uint64),
        ("excl_val", ctypes.c_uint64),
        ("mem", ctypes.c_void_p),
        ("thread", ctypes.c_void_p),
        ("fpcr", ctypes.c_uint64),
        ("fpsr", ctypes.c_uint64),
        ("_pad_v", ctypes.c_uint64),  # 16-byte alignment padding before V128 v[32] on 64-bit host
        ("v", V128 * 32),
    ]


class AcnhPerfStats(ctypes.Structure):
    _fields_ = [
        ("frames_observed", ctypes.c_uint64),
        ("warmup_remaining", ctypes.c_uint32),
        ("last_frame_draws", ctypes.c_uint32),
        ("cpu_ema_ms", ctypes.c_float),
        ("pressure", ctypes.c_float),
        ("shadow_runs", ctypes.c_uint64),
        ("shadow_skips", ctypes.c_uint64),
        ("shadow_camera_cuts", ctypes.c_uint64),
        ("shadow_calc_runs", ctypes.c_uint64),
        ("shadow_calc_skips", ctypes.c_uint64),
        ("envmap_runs", ctypes.c_uint64),
        ("envmap_skips", ctypes.c_uint64),
        ("envmap_faces_clamped", ctypes.c_uint64),
        ("reflection_runs", ctypes.c_uint64),
        ("reflection_skips", ctypes.c_uint64),
        ("cloth_runs", ctypes.c_uint64),
        ("cloth_skips", ctypes.c_uint64),
        ("catchup_ticks", ctypes.c_uint64),
        ("catchup_frames_measured", ctypes.c_uint64),
        ("catchup_debt_ns", ctypes.c_uint64),
        ("prop_cull_tested", ctypes.c_uint64),
        ("prop_cull_culled", ctypes.c_uint64),
        ("shadow_prop_culled", ctypes.c_uint64),
        ("worldao_runs", ctypes.c_uint64),
        ("worldao_skips", ctypes.c_uint64),
        ("worldao_cuts", ctypes.c_uint64),
        ("env_palette_runs", ctypes.c_uint64),
        ("env_palette_skips", ctypes.c_uint64),
        ("sky_atmo_runs", ctypes.c_uint64),
        ("sky_atmo_skips", ctypes.c_uint64),
        ("spawner_runs", ctypes.c_uint64),
        ("spawner_skips", ctypes.c_uint64),
        ("weather_runs", ctypes.c_uint64),
        ("weather_skips", ctypes.c_uint64),
        ("water_wave_runs", ctypes.c_uint64),
        ("water_wave_skips", ctypes.c_uint64),
        ("actor_phase_skips", ctypes.c_uint64),
        ("foliage_skips", ctypes.c_uint64),
        ("skel_skips", ctypes.c_uint64),
        ("putitem_runs", ctypes.c_uint64),
        ("putitem_skips", ctypes.c_uint64),
        ("procgrass_runs", ctypes.c_uint64),
        ("procgrass_skips", ctypes.c_uint64),
        ("outside_runs", ctypes.c_uint64),
        ("outside_skips", ctypes.c_uint64),
        ("wthr_bb_runs", ctypes.c_uint64),
        ("wthr_bb_skips", ctypes.c_uint64),
        ("model_cull_runs", ctypes.c_uint64),
        ("model_cull_skips", ctypes.c_uint64),
        ("skydome_runs", ctypes.c_uint64),
        ("skydome_skips", ctypes.c_uint64),
        ("sky_env_runs", ctypes.c_uint64),
        ("sky_env_skips", ctypes.c_uint64),
        ("sound_atten_runs", ctypes.c_uint64),
        ("sound_atten_skips", ctypes.c_uint64),
        ("comp_skips", ctypes.c_uint64),
        ("panorama_env_runs", ctypes.c_uint64),
        ("panorama_env_skips", ctypes.c_uint64),
        ("sound_update_runs", ctypes.c_uint64),
        ("sound_update_skips", ctypes.c_uint64),
        ("msync_runs", ctypes.c_uint64),
        ("msync_skips", ctypes.c_uint64),
        ("msync_t2_skips", ctypes.c_uint64),
        ("phive_cloth_runs", ctypes.c_uint64),
        ("phive_cloth_skips", ctypes.c_uint64),
        ("ssao_runs", ctypes.c_uint64),
        ("ssao_skips", ctypes.c_uint64),
        ("refl_runs", ctypes.c_uint64),
        ("refl_skips", ctypes.c_uint64),
        ("shadow_l1_texel_culled", ctypes.c_uint64),
        ("shadow_c1_runs", ctypes.c_uint64),
        ("shadow_c1_skips", ctypes.c_uint64),
        ("shadow_c1_invalidations", ctypes.c_uint64),
        ("shadow_c0_skips", ctypes.c_uint64),
        ("shadow_retains", ctypes.c_uint64),
        ("shadow_static_skips", ctypes.c_uint64),
        ("phase_stagger_defers", ctypes.c_uint64),
        ("zprepass_skips", ctypes.c_uint64),
        ("shadow_offscreen_culled", ctypes.c_uint64),
        ("dof_runs", ctypes.c_uint64),
        ("dof_skips", ctypes.c_uint64),
        ("bloom_runs", ctypes.c_uint64),
        ("bloom_skips", ctypes.c_uint64),
        ("worldao_clutter_culled", ctypes.c_uint64),
    ]


def build_shared_lib(tmpdir: Path) -> ctypes.CDLL:
    harness_path = tmpdir / "harness.c"
    harness_path.write_text(HARNESS_C)
    so_path = tmpdir / "libacnh_perf_test.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-Wall", "-Wextra", "-Werror",
        "-DACNH_PERF_HOOKS_STANDALONE",
        f"-I{INC_DIR}",
        str(SRC_C), str(harness_path),
        "-lm", "-lpthread", "-o", str(so_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("HOST COMPILE FAILED:\n", res.stdout, res.stderr, file=sys.stderr)
        sys.exit(1)
    lib = ctypes.CDLL(str(so_path))
    lib.acnh_perf_on_frame_end.argtypes = [ctypes.c_uint64, ctypes.c_uint32, ctypes.c_uint64]
    for fn_name in (
        "acnh_perf_gate_depth_shadow",
        "acnh_perf_gate_depth_shadow_calc",
        "acnh_perf_gate_shadow_crop",
        "acnh_perf_gate_depth_shadow_release",
        "acnh_perf_gate_envmap",
        "acnh_perf_gate_reflection_cb",
        "acnh_perf_gate_havok_cloth",
        "acnh_perf_realtime_proc_frame",
        "hle_perf_worldao_set_center",
        "hle_perf_worldao_draw_impl",
        "acnh_perf_gate_env_palette",
        "acnh_perf_gate_sky_atmo",
        "acnh_perf_gate_spawn_check",
        "acnh_perf_gate_spawn_scan1",
        "acnh_perf_gate_spawn_scan2",
        "acnh_perf_gate_weather_clear",
        "acnh_perf_gate_water_wave",
        "acnh_perf_gate_putitem_priority",
        "acnh_perf_gate_proc_grass",
        "acnh_perf_gate_field_outside",
        "acnh_perf_gate_weather_bb",
        "acnh_perf_gate_model_cull",
        "acnh_perf_gate_skydome",
        "acnh_perf_gate_sky_env_ctrl",
        "acnh_perf_gate_sound_atten",
        "acnh_perf_gate_cloth_instance",
        "acnh_perf_gate_panorama_env",
        "hle_perf_sound_mgr_calc",
        "hle_perf_model_sync_transform",
        "hle_perf_phive_cloth_calc",
        "hle_perf_ssao_draw",
        "hle_perf_ssao_release",
        "hle_perf_planar_refl_draw",
        "hle_perf_planar_refl_release",
        "hle_perf_dof_draw",
        "hle_perf_drawlist_sort_worldao_filter",
    ):
        getattr(lib, fn_name).argtypes = [ctypes.POINTER(Cpu)]
    lib.acnh_perf_is_shadow_skipped.restype = ctypes.c_bool
    lib.acnh_perf_is_worldao_skipped.restype = ctypes.c_bool
    lib.acnh_perf_is_ssao_cut.restype = ctypes.c_bool
    lib.acnh_perf_is_refl_cut.restype = ctypes.c_bool
    lib.acnh_perf_last_msync_was_t1_static.argtypes = [ctypes.c_uint32]
    lib.acnh_perf_last_msync_was_t1_static.restype = ctypes.c_bool
    lib.acnh_perf_try_t1_static_mc_fast.argtypes = [ctypes.POINTER(Cpu), ctypes.c_uint64]
    lib.acnh_perf_try_t1_static_mc_fast.restype = ctypes.c_bool
    lib.acnh_perf_was_mc_skipped_this_frame.argtypes = [ctypes.c_uint32]
    lib.acnh_perf_was_mc_skipped_this_frame.restype = ctypes.c_int
    lib.acnh_perf_should_throttle_attach_model.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32]
    lib.acnh_perf_should_throttle_attach_model.restype = ctypes.c_bool
    lib.acnh_perf_should_throttle_offscreen_npc_xlink.argtypes = [ctypes.c_void_p, ctypes.c_uint64, ctypes.c_uint32]
    lib.acnh_perf_should_throttle_offscreen_npc_xlink.restype = ctypes.c_bool
    lib.acnh_perf_villager_as_conserved_dt.argtypes = [
        ctypes.c_void_p, ctypes.c_uint64, ctypes.c_uint32,
        ctypes.c_float, ctypes.POINTER(ctypes.c_float)
    ]
    lib.acnh_perf_villager_as_conserved_dt.restype = ctypes.c_bool
    lib.acnh_perf_should_skip_zprepass.restype = ctypes.c_bool
    lib.mock_get_shdrel_calls.restype = ctypes.c_uint32
    lib.acnh_perf_update_live_camera.argtypes = [ctypes.c_float] * 18
    lib.acnh_perf_get_stats.argtypes = [ctypes.POINTER(AcnhPerfStats)]
    lib.acnh_perf_should_cull_small_prop.argtypes = [
        ctypes.c_void_p, ctypes.c_uint32, ctypes.c_float, ctypes.c_float, ctypes.c_float, ctypes.c_float
    ]
    lib.acnh_perf_should_cull_small_prop.restype = ctypes.c_bool
    lib.acnh_perf_should_cull_small_prop_wf.argtypes = [
        ctypes.c_void_p, ctypes.c_uint32, ctypes.c_float, ctypes.c_float, ctypes.c_float, ctypes.c_float
    ]
    lib.acnh_perf_should_cull_small_prop_wf.restype = ctypes.c_bool
    lib.acnh_perf_should_cull_small_prop_precomp.argtypes = [
        ctypes.c_float, ctypes.c_float, ctypes.c_float, ctypes.c_float
    ]
    lib.acnh_perf_should_cull_small_prop_precomp.restype = ctypes.c_bool
    lib.acnh_perf_outdoor_dialogue_ev_active.restype = ctypes.c_bool
    lib.acnh_perf_indoor_pressure_active.restype = ctypes.c_bool
    lib.acnh_perf_opaque_2d_overlay_active.restype = ctypes.c_bool
    lib.acnh_perf_note_view0_3d_draw.argtypes = []
    lib.acnh_perf_shadow_stage1_preeval.argtypes = [ctypes.c_void_p]
    lib.acnh_perf_shadow_preeval_will_skip.restype = ctypes.c_bool
    lib.mock_get_fast_flags.restype = ctypes.c_uint32
    lib.acnh_perf_shadow_async_prepare.argtypes = [ctypes.c_void_p, ctypes.c_uint64]
    lib.acnh_perf_shadow_async_prepare.restype = ctypes.c_bool
    lib.acnh_perf_set_bind_light_models.argtypes = [ctypes.POINTER(ctypes.c_uint32), ctypes.c_uint32]
    lib.acnh_perf_model_has_bind_light.argtypes = [ctypes.c_uint32]
    lib.acnh_perf_model_has_bind_light.restype = ctypes.c_bool
    lib.acnh_perf_should_skip_static_offscreen_cull.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
    lib.acnh_perf_should_skip_static_offscreen_cull.restype = ctypes.c_bool
    lib.acnh_perf_get_cam_at_xz.argtypes = [ctypes.POINTER(ctypes.c_float), ctypes.POINTER(ctypes.c_float)]
    lib.acnh_perf_get_cam_at_xz.restype = ctypes.c_bool
    lib.acnh_perf_test_sync_eventflow.argtypes = [ctypes.c_void_p]
    lib.mock_get_outdoor_ev_cull.restype = ctypes.c_bool
    lib.mock_get_mcull_path_c_promote.restype = ctypes.c_bool
    lib.mock_get_mcull_horizon_cull.restype = ctypes.c_bool
    lib.mock_get_msync_far_trim.restype = ctypes.c_bool
    lib.acnh_perf_get_cam_dist.restype = ctypes.c_float
    lib.mock_enable_fa00.argtypes = [ctypes.c_bool]
    lib.mock_get_fa00_calls.restype = ctypes.c_uint32
    lib.mock_get_fa00_last_flag.restype = ctypes.c_uint64
    lib.acnh_perf_should_cull_small_shadow.argtypes = [
        ctypes.c_void_p, ctypes.c_uint32, ctypes.c_float, ctypes.c_float, ctypes.c_float, ctypes.c_float
    ]
    lib.acnh_perf_should_cull_small_shadow.restype = ctypes.c_bool
    lib.acnh_perf_should_cull_offscreen_shadow.argtypes = [
        ctypes.c_void_p, ctypes.c_uint32, ctypes.c_float, ctypes.c_float, ctypes.c_float, ctypes.c_float
    ]
    lib.acnh_perf_should_cull_offscreen_shadow.restype = ctypes.c_bool
    lib.acnh_perf_offscreen_shadow_blk_params.argtypes = [
        ctypes.POINTER(ctypes.c_bool), ctypes.POINTER(ctypes.c_float),
        ctypes.POINTER(ctypes.c_float), ctypes.POINTER(ctypes.c_float)
    ]
    lib.acnh_perf_offscreen_shadow_blk_params.restype = ctypes.c_bool
    lib.acnh_perf_is_offscreen_main_cosmetic_skip.argtypes = [
        ctypes.c_void_p, ctypes.c_uint64, ctypes.c_uint32
    ]
    lib.acnh_perf_is_offscreen_main_cosmetic_skip.restype = ctypes.c_bool
    lib.acnh_perf_should_cull_far_horizon_shadow.argtypes = [
        ctypes.c_void_p, ctypes.c_uint32, ctypes.c_float, ctypes.c_float, ctypes.c_float, ctypes.c_float
    ]
    lib.acnh_perf_should_cull_far_horizon_shadow.restype = ctypes.c_bool
    lib.acnh_perf_should_skip_flat_terrain_shadow.argtypes = [
        ctypes.c_float, ctypes.c_float, ctypes.c_float, ctypes.c_bool, ctypes.c_float
    ]
    lib.acnh_perf_should_skip_flat_terrain_shadow.restype = ctypes.c_bool
    lib.mock_get_prefl_last_sx.restype = ctypes.c_float
    lib.mock_get_prefl_last_sy.restype = ctypes.c_float
    lib.mock_get_gate_planar_refl.restype = ctypes.c_bool
    lib.mock_bump_heap_destroy_epoch.argtypes = []
    lib.mock_bump_scene_destroy_epoch.argtypes = []
    lib.mock_get_strict_invariant_mask.restype = ctypes.c_uint32
    lib.mock_get_q16_rigid_cloth.restype = ctypes.c_bool
    lib.mock_get_gate_sound_update.restype = ctypes.c_bool
    lib.mock_get_gate_sound_atten.restype = ctypes.c_bool
    lib.mock_get_gate_depth_shadow_off.restype = ctypes.c_bool
    lib.mock_get_b1_midrange_decim.restype = ctypes.c_bool
    lib.mock_get_fg_npc_30hz.restype = ctypes.c_bool
    lib.acnh_perf_get_scene_epoch.restype = ctypes.c_uint32
    lib.acnh_perf_test_was_in_3d.restype = ctypes.c_bool
    lib.acnh_perf_test_non_3d_streak.restype = ctypes.c_uint32
    lib.mock_set_scene_3d_draw_threshold.argtypes = [ctypes.c_uint32]
    lib.acnh_perf_set_cloth_lod.argtypes = [ctypes.c_uint32, ctypes.c_uint32]
    lib.acnh_perf_b1_midrange_decim_enabled.restype = ctypes.c_bool
    lib.acnh_perf_b1_should_skip_midrange_actor.argtypes = [
        ctypes.c_void_p, ctypes.c_uint64, ctypes.c_uint32, ctypes.c_float, ctypes.c_float
    ]
    lib.acnh_perf_b1_should_skip_midrange_actor.restype = ctypes.c_bool
    lib.mock_set_perf_enabled.argtypes = [ctypes.c_bool]
    lib.mock_get_envmap_heavy_interval.restype = ctypes.c_uint32
    lib.mock_get_wao_cadence_moving.restype = ctypes.c_uint32
    lib.mock_get_wao_cadence_static.restype = ctypes.c_uint32
    lib.mock_get_wao_cut_dist.restype = ctypes.c_float
    lib.acnh_perf_q16_sound_15hz_active.restype = ctypes.c_bool
    lib.acnh_perf_q16_actor_trim_active.restype = ctypes.c_bool
    lib.acnh_perf_depth_shadow_clean_off_active.restype = ctypes.c_bool
    lib.acnh_perf_shadow_small_caster_enabled.restype = ctypes.c_bool
    lib.acnh_c1_tel_test_reset.argtypes = []
    lib.acnh_c1_tel_test_last_log.argtypes = []
    lib.acnh_c1_tel_test_last_log.restype = ctypes.c_char_p
    lib.acnh_c1w_tel_test_last_log.argtypes = []
    lib.acnh_c1w_tel_test_last_log.restype = ctypes.c_char_p
    lib.acnh_c1_record_wait_ns.argtypes = [ctypes.c_uint64]
    lib.acnh_c1_tel_log_5s.argtypes = [
        ctypes.c_uint32, ctypes.c_uint32, ctypes.c_float, ctypes.c_float, ctypes.c_float
    ]
    lib.mock_c1_tel_record_phase.argtypes = [ctypes.c_uint32, ctypes.c_uint64]
    lib.mock_c1_tel_record_nested_rdr_shd.argtypes = [ctypes.c_uint64, ctypes.c_uint64, ctypes.c_uint64]
    lib.mock_c1_tel_set_main_cpu.argtypes = [ctypes.c_void_p]
    lib.mock_c1_tel_is_main_cpu.argtypes = [ctypes.c_void_p]
    lib.mock_c1_tel_is_main_cpu.restype = ctypes.c_bool
    lib.mock_c0_tel_add.argtypes = [ctypes.c_uint32, ctypes.c_uint64]
    lib.mock_c2_tel_add.argtypes = [ctypes.c_uint32, ctypes.c_uint64]
    lib.mock_c1_tel_set_raw.argtypes = [ctypes.c_uint32, ctypes.c_uint32]
    lib.mock_c0_tel_set_raw.argtypes = [ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32]
    lib.mock_c2_tel_set_raw.argtypes = [
        ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32,
        ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32,
    ]
    lib.acnh_perf_should_cull_shadow_texel.argtypes = [
        ctypes.c_float, ctypes.c_float, ctypes.c_float, ctypes.c_uint32
    ]
    lib.acnh_perf_should_cull_shadow_texel.restype = ctypes.c_bool
    lib.acnh_perf_apply_cfg_buf.argtypes = [ctypes.c_char_p]
    lib.acnh_perf_get_cpu_gov_level.restype = ctypes.c_uint32
    lib.acnh_perf_get_cpu_governor_enabled.restype = ctypes.c_bool
    lib.acnh_perf_get_worldao_skips_u32.restype = ctypes.c_uint32
    # Wave J strong hook providers
    lib.acnh_perf_cpu_gov_level.restype = ctypes.c_uint32
    lib.acnh_perf_dense_island_active.restype = ctypes.c_bool
    lib.acnh_perf_is_cam_cut_cooldown.restype = ctypes.c_bool
    lib.acnh_perf_get_frame_count32.restype = ctypes.c_uint32
    lib.acnh_perf_should_throttle_distant_fish.argtypes = [
        ctypes.c_void_p, ctypes.c_uint32, ctypes.c_float, ctypes.c_float
    ]
    lib.acnh_perf_should_throttle_distant_fish.restype = ctypes.c_bool
    lib.acnh_perf_should_throttle_onscreen_npc_secondary.argtypes = [ctypes.c_uint64, ctypes.c_uint32]
    lib.acnh_perf_should_throttle_onscreen_npc_secondary.restype = ctypes.c_bool
    lib.acnh_perf_mark_attach_model_static.argtypes = [ctypes.c_uint32]
    # Wave L strong hook providers
    lib.acnh_perf_will_skip_phive_cloth.argtypes = [ctypes.c_void_p, ctypes.c_uint64, ctypes.c_uint64]
    lib.acnh_perf_will_skip_phive_cloth.restype = ctypes.c_bool
    lib.acnh_perf_set_phive_cloth_mc_hint.argtypes = [ctypes.c_uint32]
    lib.acnh_perf_is_distant_onscreen_villager.argtypes = [ctypes.c_void_p, ctypes.c_uint64, ctypes.c_float]
    lib.acnh_perf_is_distant_onscreen_villager.restype = ctypes.c_bool
    # Wave N/Q5 strong hook providers
    lib.acnh_perf_villager_bg_15hz_skip.argtypes = [ctypes.c_void_p, ctypes.c_uint64, ctypes.c_uint32, ctypes.c_bool]
    lib.acnh_perf_villager_bg_15hz_skip.restype = ctypes.c_bool
    lib.acnh_perf_villager_mode_a_skipped.argtypes = [ctypes.c_uint64]
    lib.acnh_perf_villager_mode_a_skipped.restype = ctypes.c_bool
    lib.acnh_perf_should_throttle_distant_fish_p1.argtypes = [
        ctypes.c_void_p, ctypes.c_uint32, ctypes.c_float, ctypes.c_float
    ]
    lib.acnh_perf_should_throttle_distant_fish_p1.restype = ctypes.c_bool
    lib.acnh_perf_should_throttle_insect_p2.argtypes = [
        ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_bool
    ]
    lib.acnh_perf_should_throttle_insect_p2.restype = ctypes.c_bool
    lib.acnh_perf_get_cloth_lod.argtypes = [ctypes.c_uint32]
    lib.acnh_perf_get_cloth_lod.restype = ctypes.c_uint32
    lib.acnh_perf_try_skip_phive_cloth_fast.argtypes = [
        ctypes.c_void_p, ctypes.c_uint64, ctypes.c_uint64, ctypes.c_float
    ]
    lib.acnh_perf_try_skip_phive_cloth_fast.restype = ctypes.c_bool
    lib.acnh_perf_try_skip_phive_cloth_fast_cpu.argtypes = [
        ctypes.POINTER(Cpu), ctypes.c_uint64, ctypes.c_uint64, ctypes.c_float,
        ctypes.c_uint64, ctypes.c_bool
    ]
    lib.acnh_perf_try_skip_phive_cloth_fast_cpu.restype = ctypes.c_bool
    lib.acnh_perf_should_skip_culled_static_cull_15hz.argtypes = [
        ctypes.c_void_p, ctypes.c_uint32
    ]
    lib.acnh_perf_should_skip_culled_static_cull_15hz.restype = ctypes.c_bool
    lib.acnh_perf_should_skip_gameplay_dof.argtypes = [ctypes.c_void_p]
    lib.acnh_perf_should_skip_gameplay_dof.restype = ctypes.c_bool
    lib.acnh_perf_should_skip_bloom.restype = ctypes.c_bool
    lib.acnh_perf_should_trim_bloom_tail.restype = ctypes.c_bool
    lib.mock_get_dof_calls.restype = ctypes.c_uint32
    lib.mock_get_dl_sort_calls.restype = ctypes.c_uint32
    lib.mock_get_dl_sort_last_n.restype = ctypes.c_int32
    lib.mock_get_pcloth_last_lod.restype = ctypes.c_uint32
    lib.mock_set_harness_core.argtypes = [ctypes.c_uint32]
    lib.mock_get_doubutsugo_sync_calls.restype = ctypes.c_uint32
    lib.mock_get_sound_mgr_last_x0.restype = ctypes.c_uint64
    lib.mock_get_sound_mgr_last_x1.restype = ctypes.c_uint64
    lib.mock_get_sound_mgr_last_x2.restype = ctypes.c_uint64
    lib.acnh_perf_is_offscreen_cosmetic_skip.argtypes = [ctypes.c_void_p, ctypes.c_uint64, ctypes.c_uint32]
    lib.acnh_perf_is_offscreen_cosmetic_skip.restype = ctypes.c_bool
    lib.mock_set_real_wiiu.argtypes = [ctypes.c_bool]
    lib.mock_get_real_wiiu_policy.restype = ctypes.c_bool
    lib.mock_set_real_wiiu_policy.argtypes = [ctypes.c_bool]
    lib.mock_get_shdcrop_last_diag.restype = ctypes.c_float
    lib.mock_get_shd_c0_deleg_ds.restype = ctypes.c_uint64
    lib.mock_get_shd_c0_deleg_cmd.restype = ctypes.c_uint64
    lib.acnh_perf_should_skip_actor_phase.argtypes = [ctypes.c_void_p, ctypes.c_uint64, ctypes.c_uint32]
    lib.acnh_perf_should_skip_actor_phase.restype = ctypes.c_bool
    lib.acnh_perf_should_skip_component.argtypes = [ctypes.POINTER(Cpu), ctypes.c_uint64, ctypes.c_uint64, ctypes.c_uint32]
    lib.acnh_perf_should_skip_component.restype = ctypes.c_bool
    lib.acnh_perf_should_stagger_foliage.argtypes = [ctypes.c_uint64]
    lib.acnh_perf_should_stagger_foliage.restype = ctypes.c_bool
    lib.acnh_perf_should_stagger_distant_skel.argtypes = [ctypes.c_uint64]
    lib.acnh_perf_should_stagger_distant_skel.restype = ctypes.c_bool
    lib.acnh_perf_should_stagger_skel_distant_rig.argtypes = [
        ctypes.c_uint64, ctypes.c_float, ctypes.c_float, ctypes.c_float, ctypes.c_bool
    ]
    lib.acnh_perf_should_stagger_skel_distant_rig.restype = ctypes.c_bool
    lib.acnh_perf_model_forbids_skel_stagger.argtypes = [
        ctypes.c_void_p, ctypes.c_uint64, ctypes.c_uint64
    ]
    lib.acnh_perf_model_forbids_skel_stagger.restype = ctypes.c_bool
    lib.acnh_perf_skel_stagger_inhibit_push.argtypes = []
    lib.acnh_perf_skel_stagger_inhibit_pop.argtypes = []
    lib.mock_get_pcloth_last_dt.restype = ctypes.c_float
    lib.mock_set_pcloth_nested.argtypes = [ctypes.c_uint64, ctypes.c_uint64]
    lib.mock_set_time_ns.argtypes = [ctypes.c_uint64]
    lib.mock_advance_time_ns.argtypes = [ctypes.c_uint64]
    lib.mock_set_frame_step_ns.argtypes = [ctypes.c_uint64]
    lib.mock_set_wao_snap.argtypes = [ctypes.c_bool]
    lib.mock_set_mcull_ret.argtypes = [ctypes.c_uint64]
    lib.mock_enable_catchup.argtypes = [ctypes.c_bool]
    lib.mock_enable_actor_stagger.argtypes = [ctypes.c_bool]
    lib.mock_enable_skel_stagger.argtypes = [ctypes.c_bool]
    lib.mock_enable_phive_cloth.argtypes = [ctypes.c_bool]
    lib.mock_enable_model_sync_t2.argtypes = [ctypes.c_bool]
    lib.mock_get_override_addr.restype = ctypes.c_uint64
    lib.mock_get_guest_call_addr.restype = ctypes.c_uint64
    lib.mock_get_guest_call_x0.restype = ctypes.c_uint64
    lib.mock_get_guest_call_x1.restype = ctypes.c_uint64
    lib.mock_get_calc_mtx_last_x0.restype = ctypes.c_uint64
    lib.mock_get_calc_mtx_last_x1.restype = ctypes.c_uint64
    lib.acnh_perf_test_set_core_id.argtypes = [ctypes.c_uint32]
    lib.mock_run_smp_stress.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
    lib.mock_run_smp_stress.restype = ctypes.c_uint32
    return lib


def wr32(buf, off, val):
    struct.pack_into("<I", buf, off, val & 0xFFFFFFFF)


def wr64(buf, off, val):
    struct.pack_into("<Q", buf, off, val & 0xFFFFFFFFFFFFFFFF)


def wrf32(buf, off, val):
    struct.pack_into("<f", buf, off, val)


def rd32(buf, off):
    return struct.unpack_from("<I", buf, off)[0]


def rd64(buf, off):
    return struct.unpack_from("<Q", buf, off)[0]


def set_vf32(cpu, idx, val):
    raw = struct.pack("<f", val)
    for k in range(4):
        cpu.v[idx].b[k] = raw[k]


def get_vf32(cpu, idx):
    return struct.unpack("<f", bytes(cpu.v[idx].b[:4]))[0]


def run_tests():
    with tempfile.TemporaryDirectory() as td:
        lib = build_shared_lib(Path(td))
        mem = (ctypes.c_uint8 * 0x200000)()
        mem_ptr = ctypes.addressof(mem)

        def make_cpu():
            c = Cpu()
            c.mem = mem_ptr
            return c

        # ---- Test 1: Registration (no disabled 0x020410c0 / 0x02b23970 / 0x02aee9e0 overrides!)
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.acnh_perf_register()
        n_ov = lib.mock_get_override_count()
        addrs = {lib.mock_get_override_addr(i) for i in range(n_ov)}
        expected = {
            0x02aa1200, 0x02aa1380, 0x02aa3570, 0x02aa0d90, 0x02b205a0, 0x0311eda0, 0x0311ed90,
            0x02c70310, 0x017a0d00, 0x0179fb50,
            0x0174d230, 0x0178e580, 0x0159bc70, 0x015b98b0, 0x015ba4c0,
            0x01204b70, 0x01715bf0,
            0x01619560, 0x0166b970, 0x01573380, 0x0109be90,
            0x01044e20, 0x017371c0, 0x01777d40,
            0x01768dc0, 0x0311d710,
            0x02055e70, 0x01044d00, 0x02f5fb80,
            0x02b26ad0, 0x02b26ca0, 0x02b1eb10, 0x02b1eb80,
            0x029f9720, 0x02ae3d90,
        }
        assert addrs == expected, f"Unexpected registered addresses: {sorted(hex(a) for a in addrs)}"
        assert 0x020410c0 not in addrs and 0x02b23970 not in addrs and 0x02aee9e0 not in addrs
        # Opt-in gate_sound_atten=1 MUST register 0x020410c0!
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.acnh_perf_apply_cfg_buf(b"gate_sound_atten=1\n")
        lib.acnh_perf_register()
        addrs_opt = {lib.mock_get_override_addr(i) for i in range(lib.mock_get_override_count())}
        assert addrs_opt == (expected | {0x020410c0}), "gate_sound_atten=1 must opt-in register 0x020410c0!"
        print("[PASS] Test 1: acnh_perf_register() registers 35 verified addresses (0x020410c0/shd_cb/refl_cb strictly opt-in)")

        # ---- Test 2: DepthShadow ([casc+0x320], cadence 3/5, lockstep 0x02aa1380 calc, camera cut)
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.mock_enable_legacy_shadow_gate()  # explicit opt-in; defaults stay full-rate
        c = make_cpu()
        ds_obj = 0x10000
        casc0 = 0x12000
        view_mtx = 0x13000
        proj_mtx = 0x13100
        wr64(mem, ds_obj + 0x378, casc0)
        # Put static dummy vtable at [casc0 + 0x00] and real matrix at [casc0 + 0x320]
        wr64(mem, casc0 + 0x00, 0x04123456)
        for i in range(12):
            wrf32(mem, view_mtx + i * 4, float(i))
            wrf32(mem, casc0 + 0x320 + i * 4, float(i))
        for i in range(4):
            wrf32(mem, proj_mtx + i * 4, float(i + 12))
            wrf32(mem, casc0 + 0x350 + i * 4, float(i + 12))

        def run_shadow_frame(f, draws=900, cpu_ns=35_000_000, use_calc=True, dup_draw=False):
            lib.acnh_perf_on_frame_end(f, draws, cpu_ns)
            if use_calc:
                c.x[0] = ds_obj
                c.x[1] = view_mtx
                c.x[2] = proj_mtx
                lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
            c.x[0] = ds_obj
            c.x[30] = 0x02b264e8
            lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
            if dup_draw:
                lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))

        # First 11 frames (warmup=10: f=1 sets warm=10, f=11 decrements to 0 -> 10 warmup frames 1..10)
        for f in range(1, 11):
            run_shadow_frame(f)
        st = AcnhPerfStats()
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.shadow_runs == 10 and st.shadow_skips == 0, f"Warmup violated: {st.shadow_runs}/{st.shadow_skips}"
        assert st.shadow_calc_runs == 10 and st.shadow_calc_skips == 0

        # Next 12 frames moving smoothly (diff=0.25/f < 2.5): cadence 3 (10 Hz) -> 4 runs, 8 skips
        # Lockstep calc & draw MUST skip/run on the exact same frames!
        prev_runs = st.shadow_runs
        prev_calc_runs = st.shadow_calc_runs
        for f in range(11, 23):
            wrf32(mem, view_mtx, float(f - 10) * 0.25)
            run_shadow_frame(f, dup_draw=True)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        # f=10 drew; f=11,12 skip, f=13 run, f=14,15 skip, f=16 run, f=17,18 skip, f=19 run, f=20,21 skip, f=22 run -> 4 runs, 8 skips (x2 for dup_draw = 8 runs, 16 skips)
        assert st.shadow_runs - prev_runs == 8 and st.shadow_skips == 16 and st.shadow_camera_cuts == 0, (
            f"Expected 10 Hz atomic shadow gating: runs={st.shadow_runs - prev_runs}, skips={st.shadow_skips}, cuts={st.shadow_camera_cuts}"
        )
        assert st.shadow_calc_runs - prev_calc_runs == 4 and st.shadow_calc_skips == 8, (
            f"Lockstep calc mismatch: calc_runs={st.shadow_calc_runs - prev_calc_runs}, calc_skips={st.shadow_calc_skips}"
        )

        # Sharp camera cut (diff = 100.0 > 2.5) on would-be-skipped frame 23 MUST immediately refresh BOTH calc & draw!
        wrf32(mem, view_mtx, 100.0)
        runs_before = st.shadow_runs
        calc_before = st.shadow_calc_runs
        run_shadow_frame(23)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.shadow_runs == runs_before + 1 and st.shadow_calc_runs == calc_before + 1 and st.shadow_camera_cuts == 1, (
            f"Camera cut failed: runs={st.shadow_runs}/{runs_before}, calc={st.shadow_calc_runs}/{calc_before}, cuts={st.shadow_camera_cuts}"
        )

        # Non-pinned spot-light shadow (different obj & LR) must NEVER be skipped!
        spot_obj = 0x14000
        c.x[0] = spot_obj
        c.x[30] = 0x02b26330
        runs_before = st.shadow_runs
        lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.shadow_runs == runs_before + 1

        # Static camera for 25 frames at CPU=36ms -> cadence 5 (6 Hz) kicks in after 6 static frames!
        runs_before = st.shadow_runs
        skips_before = st.shadow_skips
        for f in range(24, 49):
            run_shadow_frame(f, cpu_ns=36_000_000)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert (st.shadow_skips - skips_before) >= 18, f"Static 6 Hz cadence not engaged: skips={st.shadow_skips - skips_before}"

        # Opt-in 15 Hz lockstep DepthShadow (explicitly enabled via mock_enable_shadow_gate_15hz):
        #   - Interior without live camera (<600 draws) stays 100% 30 Hz even at pressure=1.0
        #   - High-pressure static-camera interior (draws>=55, pres>=0.65, move<0.05) runs 15 Hz (5/10 skips)
        #   - Any interior camera motion (move>=0.05) immediately resumes 30 Hz (0 skips)
        #   - Light interior (pres<0.65) stays 100% 30 Hz even when static
        #   - Dense Island (>=600 draws, pres>=0.55) runs 15 Hz ONLY while camera is truly stationary (move < 0.05);
        #     any moving camera (walking/panning/cut, cam_move_dist >= 0.05) forces instant 30 Hz!
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.mock_enable_shadow_gate_15hz()
        wrf32(mem, view_mtx, 0.0)
        for f in range(1, 16):
            run_shadow_frame(f, draws=156, cpu_ns=45_000_000)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.shadow_skips == 0 and st.shadow_calc_skips == 0, (
            f"Interior without live camera must NEVER skip DepthShadow! got {st.shadow_skips}/{st.shadow_calc_skips}"
        )
        # High-pressure stationary-camera interior (85-draw Airport Counter, pres>=0.65, move=0.0 < 0.05): 15 Hz!
        lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        sk_int = st.shadow_skips
        csk_int = st.shadow_calc_skips
        for f in range(16, 26):
            lib.acnh_perf_on_frame_end(f, 85, 45_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            c.x[0] = ds_obj; c.x[1] = view_mtx; c.x[2] = proj_mtx
            lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
            c.x[0] = ds_obj; c.x[30] = 0x02b264e8
            lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
            assert not lib.acnh_perf_is_shadow_skipped(), "Shadow skip window leaked past DepthShadow::draw!"
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.shadow_skips - sk_int == 5 and st.shadow_calc_skips - csk_int == 5, (
            f"Static-cam high-pressure interior expected 15 Hz (5/10 skips), got {st.shadow_skips - sk_int}/{st.shadow_calc_skips - csk_int}"
        )
        # Interior camera motion (move=0.08 >= 0.05) -> instant 30 Hz (0 skips)!
        sk_int_mov = st.shadow_skips
        for f in range(26, 32):
            lib.acnh_perf_on_frame_end(f, 85, 45_000_000)
            cx_m = float(f - 25) * 0.08
            lib.acnh_perf_update_live_camera(cx_m, 20.0, 50.0, cx_m, 0.0, 0.0, 1,0,0,-cx_m, 0,1,0,0, 0,0,1,-50.0)
            c.x[0] = ds_obj; c.x[1] = view_mtx; c.x[2] = proj_mtx
            lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
            c.x[0] = ds_obj; c.x[30] = 0x02b264e8
            lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.shadow_skips == sk_int_mov, f"Moving interior camera (>=0.05u/f) must force 30 Hz, got {st.shadow_skips - sk_int_mov} skips"
        # Dense Island (draws=900, pres>=0.55) while walking/flying (move=0.08u/f & 1.8u/f >= 0.05):
        # Wave 71: ANY moving camera MUST stay 30 Hz (0 skips) to prevent WorldCurve z_off shadow twitching!
        sk_before = st.shadow_skips
        csk_before = st.shadow_calc_skips
        wx = 6.0 * 0.08
        for f in range(32, 42):
            lib.acnh_perf_on_frame_end(f, 900, 45_000_000)
            wx += 0.08 if f < 36 else 1.8
            lib.acnh_perf_update_live_camera(wx, 20.0, 50.0, wx, 0.0, 0.0, 1,0,0,-wx, 0,1,0,0, 0,0,1,-50.0)
            c.x[0] = ds_obj; c.x[1] = view_mtx; c.x[2] = proj_mtx
            lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
            c.x[0] = ds_obj; c.x[30] = 0x02b264e8
            lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
            assert not lib.acnh_perf_is_shadow_skipped(), "Shadow skip window leaked past DepthShadow::draw!"
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.shadow_skips - sk_before == 0 and st.shadow_calc_skips - csk_before == 0, (
            f"Moving dense-Island DepthShadow (>=0.05u/f) must force 30 Hz (0 skips), got {st.shadow_skips - sk_before}/{st.shadow_calc_skips - csk_before}"
        )
        # Truly stationary dense Island (move=0.0u/f < 0.05) under opt-in gate_depth_shadow=true -> 15 Hz (5/10 skips)!
        sk_stat = st.shadow_skips
        csk_stat = st.shadow_calc_skips
        stat_x = wx
        lib.acnh_perf_update_live_camera(stat_x, 20.0, 50.0, stat_x, 0.0, 0.0, 1,0,0,-stat_x, 0,1,0,0, 0,0,1,-50.0)
        for f in range(42, 52):
            lib.acnh_perf_on_frame_end(f, 900, 45_000_000)
            lib.acnh_perf_update_live_camera(stat_x, 20.0, 50.0, stat_x, 0.0, 0.0, 1,0,0,-stat_x, 0,1,0,0, 0,0,1,-50.0)
            c.x[0] = ds_obj; c.x[1] = view_mtx; c.x[2] = proj_mtx
            lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
            c.x[0] = ds_obj; c.x[30] = 0x02b264e8
            lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.shadow_skips - sk_stat == 5 and st.shadow_calc_skips - csk_stat == 5, (
            f"Stationary opt-in dense-Island DepthShadow expected 15 Hz (5/10 skips), got {st.shadow_skips - sk_stat}/{st.shadow_calc_skips - csk_stat}"
        )
        # Fast camera pan / cut (move=3.8 >= 0.05) forces instant 30 Hz (0 skips)!
        sk_fast = st.shadow_skips
        fx = stat_x
        for f in range(52, 58):
            lib.acnh_perf_on_frame_end(f, 900, 45_000_000)
            fx += 3.8
            lib.acnh_perf_update_live_camera(fx, 20.0, 50.0, fx, 0.0, 0.0, 1,0,0,-fx, 0,1,0,0, 0,0,1,-50.0)
            c.x[0] = ds_obj; c.x[1] = view_mtx; c.x[2] = proj_mtx
            lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
            c.x[0] = ds_obj; c.x[30] = 0x02b264e8
            lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.shadow_skips == sk_fast, f"Fast camera motion (>=0.05u/f) must force 30 Hz DepthShadow, got {st.shadow_skips - sk_fast} skips"
        print("[PASS] Test 2: Opt-in DepthShadow [casc+0x320], lockstep calc 0x02aa1380, static-only 15Hz (fast_cam=0.05u/f)")

        # ---- Test 3: EnvMap/CubeMap (4f normal, 12f heavy CPU, camera-pos sync, mipmap completion)
        lib.mock_reset()
        lib.acnh_perf_init()
        c = make_cpu()
        mgr = 0x18000
        probes = 0x19000
        cam = 0x1a000
        mem[mgr + 8] = 0x04
        mem[mgr + 0xb] = 1
        wr32(mem, mgr + 0xd80, 1)
        wr64(mem, mgr + 0xd88, probes)
        wr64(mem, probes + 0x160, 0x20000)
        c.x[0] = mgr
        c.x[3] = cam

        for f in range(1, 11):
            mem[probes + 0x1b0] = 0
            mem[probes + 0x1b1] = 7
            lib.acnh_perf_on_frame_end(f, 900, 36_000_000)
            lib.acnh_perf_gate_envmap(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.envmap_runs == 10 and st.envmap_skips == 0

        # Heavy CPU (36 ms >= lo+7=32 ms) -> Wave Q16 A#5 interval = 180 frames aligned to L4 slot 0 (f%3==0):
        # 192, 372, 552, 732, 912, 1092, 1272 -> 7 steps completes 6 faces + mips cleanly!
        mem[probes + 0x1b0] = 0
        mem[probes + 0x1b1] = 7
        for f in range(11, 1276):
            wrf32(mem, cam + 0x44, float(f))
            wrf32(mem, cam + 0x48, float(f) + 1.0)
            wrf32(mem, cam + 0x4c, float(f) + 2.0)
            if mem[probes + 0x1b0] < 7:
                mem[probes + 0x1b1] = 7
            lib.acnh_perf_on_frame_end(f, 900, 36_000_000)
            lib.acnh_perf_gate_envmap(ctypes.byref(c))
            got_x = struct.unpack_from("<f", mem, mgr + 0x8c0)[0]
            assert math.isclose(got_x, float(f)), f"Camera pos stale on frame {f}: {got_x}"
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.envmap_faces_clamped == 6, f"Expected 6 clamped faces, got {st.envmap_faces_clamped}"
        assert mem[probes + 0x1b0] == 7, f"Probe did not finish mipmaps: {mem[probes + 0x1b0]}"
        assert st.envmap_skips >= 1200, f"Expected heavy interval=180 skips >=1200, got {st.envmap_skips}"

        # Pressure-driven <400-draw 3D interior EnvMap gating (Nook Desk 95 draws):
        #   - At pres=0.0 (24ms Airport idle): 0 skips (100% full-rate)
        #   - At pres>=0.50 (52ms Nook Desk): throttles at 1/12 cadence with camera-pos sync!
        lib.mock_reset()
        lib.acnh_perf_init()
        mem[probes + 0x1b0] = 0; mem[probes + 0x1b1] = 7
        for f in range(1, 25):
            lib.acnh_perf_on_frame_end(f, 85, 24_000_000)
            lib.acnh_perf_gate_envmap(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.envmap_skips == 0, f"Light 30 FPS Airport must not throttle EnvMap: skips={st.envmap_skips}"
        for f in range(25, 65):
            lib.acnh_perf_on_frame_end(f, 95, 52_000_000)
            lib.acnh_perf_gate_envmap(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.envmap_skips >= 25, f"High-pressure interior (95 draws) must throttle EnvMap: skips={st.envmap_skips}"
        print("[PASS] Test 3: EnvMap heavy interval=12, interior pressure-driven gating, mipmap completion, camera-pos sync")

        # ---- Test 4: Havok Cloth + ABI return 0 + Reflection OFF by default
        lib.mock_reset()
        lib.acnh_perf_init()
        c = make_cpu()
        for f in range(1, 11):
            lib.acnh_perf_on_frame_end(f, 900, 26_000_000)
            c.x[0] = 0x12345678
            lib.acnh_perf_gate_havok_cloth(ctypes.byref(c))
            assert c.x[0] == 0
        for f in range(11, 31):
            lib.acnh_perf_on_frame_end(f, 900, 26_000_000)
            c.x[0] = 0xDEADBEEF
            lib.acnh_perf_gate_havok_cloth(ctypes.byref(c))
            assert c.x[0] == 0
            lib.acnh_perf_gate_reflection_cb(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.cloth_runs == 30 and st.cloth_skips == 0, f"Leaf cloth lost simulation calls: {st.cloth_runs}/{st.cloth_skips}"
        assert st.reflection_runs == 20 and st.reflection_skips == 0
        print("[PASS] Test 4: Havok leaf full-rate + x0=0 ABI + Reflection OFF-by-default")

        # ---- Test 5: Real-Time 30 Hz Catch-Up (explicitly enabled via config)
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.mock_enable_catchup(True)
        c = make_cpu()
        gf = 0x20000
        vtbl = 0x21000
        task_mgr = 0x22000
        wr64(mem, gf, vtbl)
        wr64(mem, gf + 0x38, task_mgr)
        wr64(mem, vtbl + 0x70, 0x02979420)
        wr64(mem, vtbl + 0xf0, 0x02c703a0)
        c.x[0] = gf
        c.x[30] = 0x02977830

        lib.mock_set_frame_step_ns(33_333_333)
        for f in range(1, 13):
            lib.acnh_perf_on_frame_end(f, 900, 33_000_000)
            lib.acnh_perf_realtime_proc_frame(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.catchup_ticks == 0

        lib.mock_clear_guest_calls()
        lib.mock_set_frame_step_ns(40_000_000)
        for f in range(13, 38):
            lib.acnh_perf_on_frame_end(f, 900, 36_000_000)
            lib.acnh_perf_realtime_proc_frame(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.catchup_ticks == 5, f"Expected 5 catch-up ticks, got {st.catchup_ticks}"
        assert lib.mock_get_guest_call_count() == 15
        for k in range(5):
            assert lib.mock_get_guest_call_addr(k * 3 + 0) == 0x0297ce80
            assert lib.mock_get_guest_call_addr(k * 3 + 1) == 0x02c703a0
            assert lib.mock_get_guest_call_addr(k * 3 + 2) == 0x02979420
        lib.mock_set_frame_step_ns(150_000_000)
        lib.acnh_perf_on_frame_end(38, 900, 40_000_000)
        lib.acnh_perf_realtime_proc_frame(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.catchup_ticks == 5 and st.catchup_debt_ns == 0
        print("[PASS] Test 5: Real-Time 30 Hz catch-up (opt-in enabled, stall-safe)")

        # ---- Test 6: Wave 71 Hysteresis-Latched 10u/tile Small-Prop & Shadow Culling
        # base_island_latched (draws_ema >= 550 && pres >= 0.50 for >= 4f, exit < 420 || pres < 0.35):
        #   nz > 95 main / nz >= 80 shadow (spr <= 5.5)
        # dense_island_latched (draws_ema >= 750 && pres >= 0.45 for >= 4f, exit < 580 || pres < 0.30):
        #   - Tiny clutter       (0.01 < spr <= 3.8): shadow nz>=28, main nz>=54 (+ grazing frustum-edge at nz>=38)
        #   - Medium small props (3.8  < spr <= 5.5): shadow nz>=44, main nz>=74
        #   - Behind-cam shadow  (nz < -28.0):        ONLY tiny clutter spr <= 3.0 (never pops behind-cam trees/props!)
        #   - Stage-transition reset: < 200 draws for 15 consecutive frames clears BOTH latches cleanly!
        #   - Protected (PlayerBody 5.827, FldUnit 7.071, trees/buildings/villagers >= 8.0): NEVER culled!
        lib.mock_reset()
        lib.acnh_perf_init()
        fr = 0x24000
        # Identity 3x4 view matrix at fr+0x00..0x2c
        for off in range(0, 0x144, 4):
            wrf32(mem, fr + off, 0.0)
        wrf32(mem, fr + 0x00, 1.0)
        wrf32(mem, fr + 0x14, 1.0)
        wrf32(mem, fr + 0x28, 1.0)
        wrf32(mem, fr + 0xe4, 300.0)
        # Side plane 0: right plane (+x + 0.5*vz - 0.0 >= 0.25*spr => vx - 0.5*nz >= 0.25*spr)
        wrf32(mem, fr + 0x104, 1.0)
        wrf32(mem, fr + 0x108, 0.0)
        wrf32(mem, fr + 0x10c, 0.5)
        wrf32(mem, fr + 0x134, 0.0)

        # Low pressure (< 0.45) at moderate draws (< 450, Wave Q10 Zoomed floor = 480) must NOT cull props or shadows!
        for f in range(1, 20):
            lib.acnh_perf_on_frame_end(f, 350, 26_000_000)
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -120.0, 4.0)
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -90.0, 4.0)

        # Ramp CPU pressure > 0.9 at draws=350 (< 480 Wave Q10 Island floor, after scene reset) -> MUST NOT cull!
        lib.acnh_perf_notify_scene_change()
        for f in range(20, 60):
            lib.acnh_perf_on_frame_end(f, 350, 40_000_000)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.pressure > 0.9
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -120.0, 4.0)
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -90.0, 4.0)

        # Visual Fix #3 + Wave R1 B2: prop_dense_latched enters at draws_ema >= 480 (exit < 180 or < 160 x 15f)!
        # Main-pass small-prop culling is strictly cam.at-relative (dist_at > 45u && dz > 25u) and returns False
        # whenever live camera is unavailable (NEVER culls blindly with raw eye-space nz!).
        for f in range(60, 85):
            lib.acnh_perf_on_frame_end(f, 560, 40_000_000)
        # Without live camera: main-pass small-prop cull MUST return False even at nz=120!
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -120.0, 2.0)
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -5.0, 3.0)
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -6.0, 3.0)

        # Dense Island tier (ramp draws=1100 at 31ms -> Wave Q9 Cut R1-D1/D6: eff_gov=3 locked on prop_dense!):
        for f in range(85, 105):
            lib.acnh_perf_on_frame_end(f, 1100, 31_000_000)
        # NEVER cull PlayerBody FSHPs (spr=5.827), FldUnit grass tiles (spr=7.071), trees/buildings/villagers (>=8.0),
        # or degenerate zero spheres (spr<=0.01) in shadow-pass (front OR behind camera)!
        for r in (0.0, 0.005, 0.01, 5.51, 5.827, 6.5, 7.071, 8.0, 12.0, 30.0, 100.0):
            assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -120.0, r), f"Culled protected front shadow spr={r}"
            assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, 40.0, r), f"Culled protected behind shadow spr={r}"
        # Shadow tiny & medium clutter + behind-camera shadow (Wave I D3a, no live camera -> nz < -18.0 fallback!):
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -0.5, 2.2)   # <=2.2f @ 0u -> cull!
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -5.0, 3.0)
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -6.0, 3.0)
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -6.0, 3.8)
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -11.0, 4.5)
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -12.0, 4.5)
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -12.0, 5.5)
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, 17.0, 3.0)   # nz=-17 >= -18 -> keep!
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, 35.0, 4.0)   # spr=4.0 > 3.8 -> keep!
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, 35.0, 5.5)   # spr=5.5 > 3.8 -> keep!
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, 19.0, 3.8)       # spr<=3.8 & nz=-19 < -18 -> cull!
        lib.acnh_perf_note_shadow_prop_culled()
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.shadow_prop_culled == 8

        # Provide live camera eye=(0,0,50), at=(0,0,0) -> cam_dist=50.0, dz = nz - 50.0 (fr has r23=0 -> nz=-cz)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        for r in (0.0, 0.005, 0.01, 5.51, 5.827, 6.5, 7.071, 8.0, 12.0, 30.0, 100.0):
            assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -250.0, r), f"Culled protected spr={r}"
        # Foreground shield around cam.at (dist_at <= 45u || dz <= 25u): NEVER cull grass/weeds at player's feet!
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -50.0, 1.5)   # dz=0, dist_at=0 (at shoes!)
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -75.0, 2.0)   # dz=25, dist_at=25
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -95.0, 2.4)   # dz=45, dist_at=45 (<=45 shield)
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 30.0, 0.0, -85.0, 2.4)      # dz=35, dist_at=46.1 > 45 -> cull!
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 30.0, 0.0, -85.0, 3.0)  # spr=3.0 > 2.4, dz=35 < 45 -> keep!
        # Tiny clutter (0.01 < spr <= 3.8): main cam.at-relative dz>=35 (<=2.4f), dz>=45 (<=3.8f) beyond dist_at>45u!
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -95.0, 3.5)   # dist_at=45 <= 45 -> keep!
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -95.5, 3.5)       # dz=45.5, dist_at=45.5 -> cull!
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 15.0, 0.0, -94.5, 3.7)  # dz=44.5 < 45 -> keep!
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 15.0, 0.0, -95.0, 3.7)      # dz=45, dist_at=47.4 -> cull!
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -95.5, 3.8)
        # Grazing frustum-edge trim for tiny clutter <=3.8f at dz=32 (nz=82, vx=43 -> dist_at=53.6>45, d0=43-41=2.0>=0.75):
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -82.0, 3.0)
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 43.0, 0.0, -82.0, 3.0)
        # Below edge threshold dz=31 (nz=81): even edge-grazing stays visible!
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 43.0, 0.0, -81.0, 3.0)
        # Medium small props (3.8 < spr <= 5.5): main dz>=55 (eff_prop_gov=3)!
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -104.5, 4.5)  # dz=54.5 < 55 -> keep!
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -105.0, 4.5)      # dz=55 -> cull!
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -105.0, 5.5)
        # Hysteresis exit & stage-transition (<160 draws x 15f) latch reset (Wave R1 B2: prop_dense exit < 180):
        #   - Dropping to draws=210 (>= 180) keeps prop_dense_latched active (prevents zoomed dialogue gov=3->0 cliff!).
        for f in range(105, 145):
            lib.acnh_perf_on_frame_end(f, 210, 40_000_000)
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -35.0, 3.0), "prop_dense latch exited prematurely above 180!"
        #   - Dropping to draws=165 (< 180, >= 160 so no low_draws_streak reset; c1_active_ema_ms==0) cleanly exits BOTH prop_dense and base latches!
        for f in range(145, 200):
            lib.acnh_perf_on_frame_end(f, 165, 40_000_000)
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -35.0, 3.0), "prop_dense latch failed to exit below 180!"
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -85.0, 4.0), "Base latch failed to exit below 180!"
        #   - Re-latch dense (draws=1100), then 15 consecutive frames of < 160 draws (e.g. 150-draw interior/stage cut)
        #     MUST clear BOTH dense_island_latched and base_island_latched cleanly even before draws_ema decays below 180!
        for f in range(200, 225):
            lib.acnh_perf_on_frame_end(f, 1100, 40_000_000)
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -35.0, 3.0)
        for f in range(225, 240):  # 15 consecutive frames at draws=150 (< 160, >= 55 so no 2D reset!)
            lib.acnh_perf_on_frame_end(f, 150, 40_000_000)
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -85.0, 4.0), "<160 draws x 15f failed to clear base/dense latches!"
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -160.0, 4.0), "<160 draws x 15f failed to clear prop cull latches!"
        # Explicit disable switch still turns it off cleanly
        lib.mock_enable_small_prop_cull(False)
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -160.0, 4.0)
        print("[PASS] Test 6: Visual Fix #3 cam.at-relative prop cull (dist_at<=45u||dz<=25u shield, no-cam shield, dz>=35/45/55u far cull) + Wave R1 B2 <180 exit & <160x15f reset")

        # ---- Test 7: WorldAoMap Lockstep Gate (P3 cadence 12 moving / 24 static)
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.mock_enable_shadow_gate_15hz()
        lib.mock_set_wao_snap(True)
        c = make_cpu()
        wao_obj = 0x28000
        pos_va = 0x29000

        def wao_step(frame, draws, px, py, pz):
            lib.acnh_perf_on_frame_end(frame, draws, 35_000_000)
            wrf32(mem, pos_va + 0, px)
            wrf32(mem, pos_va + 4, py)
            wrf32(mem, pos_va + 8, pz)
            c.x[0] = wao_obj
            c.x[1] = pos_va
            lib.hle_perf_worldao_set_center(ctypes.byref(c))
            c.x[0] = wao_obj
            lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
            cx = struct.unpack_from("<f", mem, wao_obj + 0x734)[0]
            cz = struct.unpack_from("<f", mem, wao_obj + 0x73c)[0]
            return cx, cz

        # Wave Q8 Cut B1: WorldAoMap warmup bypass lowered 10 -> 2 frames (f=1..2 run, f=3+ engage cadence gating!)
        for f in range(1, 3):
            wao_step(f, 900, 10.25, 100.0, 20.25)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.worldao_runs == 2 and st.worldao_skips == 0

        # Static cadence = 480 (Wave Q16 A#5) -> f=3..481 skip (479 skips), f=482 (slot 2) defers (480 skips, sets deferred),
        # f=483 (elapsed=481 >= moving+4=244 non-starvation guard) runs!
        for f in range(3, 483):
            cx, cz = wao_step(f, 900, 10.25, 100.0, 20.25)
            assert math.isclose(cx, 10.0) and math.isclose(cz, 20.0)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.worldao_runs == 2 and st.worldao_skips == 480
        wao_step(483, 900, 10.25, 100.0, 20.25)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.worldao_runs == 3 and st.worldao_skips == 480

        # Moving cadence = 240 (Wave Q16 A#5) -> f=484..722 skip (239 skips), f=723 (slot 0) phase-staggers (240 skips),
        # f=724 (724%3==1, slot 1) runs!
        for f in range(484, 724):
            cx, cz = wao_step(f, 900, 10.25 + float(f - 483) * 0.1, 100.0, 20.25)
            assert math.isclose(cx, 10.0) and math.isclose(cz, 20.0)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.worldao_runs == 3 and st.worldao_skips == 720
        cx, cz = wao_step(724, 900, 34.75, 100.0, 20.25)
        assert math.isclose(cx, 34.5) and math.isclose(cz, 20.0)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.worldao_runs == 4

        # Wave Q8 Cut B1 + Q16 A#5: Outdoor worldao_cut_dist raised (40.0 base, 48.0 when prop_dense || dense_draws || draws_ema >= 550)!
        # Move 30u (34.75 -> 64.75, < 48u) MUST NOT cut; move 51.25u (34.75 -> 86.0, >= 48u) refreshes immediately!
        cx, cz = wao_step(725, 900, 64.75, 100.0, 20.25)
        assert math.isclose(cx, 34.5) and math.isclose(cz, 20.0)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.worldao_runs == 4 and st.worldao_cuts == 0
        cx, cz = wao_step(726, 900, 86.0, 100.0, 20.25)
        assert math.isclose(cx, 86.0) and math.isclose(cz, 20.0)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.worldao_runs == 5 and st.worldao_cuts == 1

        # P0 Regression Test (Wave 18): WorldAoMap x SkyEnv Lockstep Leak!
        # Right after drawImpl ran on f=726, simulate SkyEnv skipping setCenter for 4 frames (727..730)
        # followed by normal static frames 731..1205 (total 479 static frames after f=726), then f=1206..1207 runs on slot 1 (1207%3==1)!
        runs_before_p0 = st.worldao_runs
        skips_before_p0 = st.worldao_skips
        for f in range(727, 731):
            lib.acnh_perf_on_frame_end(f, 900, 35_000_000)
            c.x[0] = wao_obj
            lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.worldao_runs == runs_before_p0, (
            f"P0 Lockstep Leak! drawImpl ran {st.worldao_runs - runs_before_p0} times while SkyEnv skipped setCenter!"
        )
        assert st.worldao_skips == skips_before_p0 + 4, (
            f"Expected 4 skips while SkyEnv skipped setCenter, got {st.worldao_skips - skips_before_p0}"
        )
        for f in range(731, 1206):
            wao_step(f, 900, 86.0, 100.0, 20.25)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.worldao_runs == runs_before_p0 and st.worldao_skips == skips_before_p0 + 479
        # Wave B2 L4: f=1206 (1206%3==0) phase-staggers to WAO slot 1 (f=1207, 1207%3==1)!
        wao_step(1206, 900, 86.0, 100.0, 20.25)
        wao_step(1207, 900, 86.0, 100.0, 20.25)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.worldao_runs == runs_before_p0 + 1

        # Pressure-driven <250-draw 3D interior WorldAoMap gating (draws >= 60 && pres >= 0.50):
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.mock_enable_shadow_gate_15hz()
        lib.mock_set_wao_snap(True)
        for f in range(1, 20):
            lib.acnh_perf_on_frame_end(f, 85, 24_000_000)
            wrf32(mem, pos_va + 0, 5.0); wrf32(mem, pos_va + 4, 0.0); wrf32(mem, pos_va + 8, 5.0)
            c.x[0] = wao_obj; c.x[1] = pos_va; lib.hle_perf_worldao_set_center(ctypes.byref(c))
            c.x[0] = wao_obj; lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.worldao_skips == 0, f"Light 30 FPS interior must not skip WorldAoMap: {st.worldao_skips}"
        for f in range(20, 50):
            lib.acnh_perf_on_frame_end(f, 95, 52_000_000)
            c.x[0] = wao_obj; c.x[1] = pos_va; lib.hle_perf_worldao_set_center(ctypes.byref(c))
            c.x[0] = wao_obj; lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.worldao_skips >= 20, f"High-pressure interior (95 draws) must gate WorldAoMap: {st.worldao_skips}"
        print("[PASS] Test 7: WorldAoMap P3 12/24 lockstep gate + interior pressure gating + Wave 18 P0 SkyEnv lockstep leak fix")

        # ---- Test 8: Phase 2 Environment, Spawner & Water Hooks
        lib.mock_reset()
        lib.acnh_perf_init()  # Deliberately test DEFAULT config for sky, wbb, senv, skydome, pal, spw, wthr, put, out (and grs OFF)!
        c = make_cpu()
        # Ramp past warmup + pressure >= 0.5
        for f in range(1, 25):
            lib.acnh_perf_on_frame_end(f, 700, 35_000_000)

        # 8a. EnvPalette::calc (0x0174d230): 2 distinct instances cached independently for 10f
        ep1, ep2 = 0x30000, 0x32000
        wrf32(mem, ep1 + 8, 12.0)
        wrf32(mem, ep2 + 8, 12.0)
        for h in range(24):
            wr64(mem, ep1 + 0x10 + h * 8, 0x50000 + h * 0x10)
            wr64(mem, ep2 + 0x10 + h * 8, 0x60000 + h * 0x10)
        for f in range(25, 36):  # 11 frames: f=25 runs both, f=26..34 skip (9x2=18), f=35 runs both
            lib.acnh_perf_on_frame_end(f, 700, 35_000_000)
            c.x[0] = ep1
            lib.acnh_perf_gate_env_palette(ctypes.byref(c))
            c.x[0] = ep2
            lib.acnh_perf_gate_env_palette(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.env_palette_runs == 4 and st.env_palette_skips == 18, (
            f"EnvPalette 10f cache mismatch: runs={st.env_palette_runs}, skips={st.env_palette_skips}"
        )
        # Instant refresh on palette pointer change or tod jump!
        wr64(mem, ep1 + 0x10 + 12 * 8, 0x77777)
        wrf32(mem, ep2 + 8, 12.05)
        lib.acnh_perf_on_frame_end(36, 700, 35_000_000)
        c.x[0] = ep1
        lib.acnh_perf_gate_env_palette(ctypes.byref(c))
        c.x[0] = ep2
        lib.acnh_perf_gate_env_palette(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.env_palette_runs == 6

        # 8b. SkyAtmo (0x0178e580, default ON): exact-bit / 1e-4 unchanged input cache, max 2 consecutive skips,
        #     instant refresh on direction jump or camera cut!
        sky_obj = 0x34000
        for f in range(37, 46):  # 9 frames: f=37,40,43 run (3); f=38,39,41,42,44,45 skip (6)
            lib.acnh_perf_on_frame_end(f, 700, 35_000_000)
            c.x[0] = sky_obj
            set_vf32(c, 0, 0.2)
            set_vf32(c, 1, 0.8)
            set_vf32(c, 2, 0.5)
            lib.acnh_perf_gate_sky_atmo(ctypes.byref(c))
            assert math.isclose(get_vf32(c, 0), 0.2 * 0.25 + 0.5, rel_tol=1e-5)
            assert math.isclose(get_vf32(c, 1), 0.8 * 0.25 + 0.6, rel_tol=1e-5)
            assert math.isclose(get_vf32(c, 2), 0.5 * 0.25 + 0.7, rel_tol=1e-5)
            assert math.isclose(get_vf32(c, 3), 1.0, rel_tol=1e-5)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.sky_atmo_runs == 3 and st.sky_atmo_skips == 6, (
            f"SkyAtmo max-2-skip cache mismatch: {st.sky_atmo_runs}/{st.sky_atmo_skips}"
        )
        # Direction jump triggers instant refresh!
        lib.acnh_perf_on_frame_end(46, 700, 35_000_000)
        c.x[0] = sky_obj
        set_vf32(c, 0, 0.9)
        set_vf32(c, 1, 0.1)
        set_vf32(c, 2, 0.2)
        lib.acnh_perf_gate_sky_atmo(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.sky_atmo_runs == 4 and math.isclose(get_vf32(c, 0), 0.9 * 0.25 + 0.5, rel_tol=1e-5)
        # Camera cut triggers instant refresh even with identical inputs!
        lib.acnh_perf_on_frame_end(47, 700, 35_000_000)
        lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        lib.acnh_perf_update_live_camera(20.0, 20.0, 50.0, 20.0, 0.0, 0.0, 1,0,0,-20.0, 0,1,0,0, 0,0,1,-50.0)
        c.x[0] = sky_obj
        set_vf32(c, 0, 0.9); set_vf32(c, 1, 0.1); set_vf32(c, 2, 0.2)
        lib.acnh_perf_gate_sky_atmo(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.sky_atmo_runs == 5 and st.sky_atmo_skips == 6, "Camera cut must immediately refresh SkyAtmo!"
        # Let cam_cut_cooldown expire (f=48, 49) before 8c spawner test
        lib.acnh_perf_on_frame_end(48, 700, 35_000_000)
        lib.acnh_perf_on_frame_end(49, 700, 35_000_000)

        # 8c. Fish/Insect Spawn Scanners (0x0159bc70, 0x015b98b0, 0x015ba4c0):
        #     Wave Q14.2 + E10: gov >= 3 -> 1 Hz (1/30); draws >= 400 || gov >= 2 -> 3 Hz (1/10); 300..399 -> 6 Hz (1/5)!
        out_id_va = 0x35000
        for f in range(50, 65):  # 15 frames at draws=700, gov==3: f=60 runs (1*3=3 runs); 14 frames skip (42 skips)
            lib.acnh_perf_on_frame_end(f, 700, 35_000_000)
            c.x[0] = 0x36000
            lib.acnh_perf_gate_spawn_check(ctypes.byref(c))
            expected_ret = 1 if (f % 30 == 0) else 0
            assert c.x[0] == expected_ret
            wr32(mem, out_id_va, 0x9999)
            c.x[0] = 0x36000
            c.x[1] = out_id_va
            lib.acnh_perf_gate_spawn_scan1(ctypes.byref(c))
            assert c.x[0] == expected_ret
            assert rd32(mem, out_id_va) == (0x1234 if expected_ret else 0xFFFE)
            wr32(mem, out_id_va, 0x9999)
            c.x[0] = 0x36000
            c.x[1] = out_id_va
            lib.acnh_perf_gate_spawn_scan2(ctypes.byref(c))
            assert c.x[0] == expected_ret
            assert rd32(mem, out_id_va) == (0x5678 if expected_ret else 0xFFFE)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.spawner_runs == 3 and st.spawner_skips == 42
        # f=75 skips under gov==3 (fc%30 != 0), f=90 (divisible by 30) runs!
        lib.acnh_perf_on_frame_end(75, 450, 35_000_000)
        c.x[0] = 0x36000; lib.acnh_perf_gate_spawn_check(ctypes.byref(c))
        assert c.x[0] == 0
        lib.acnh_perf_on_frame_end(90, 450, 35_000_000)
        c.x[0] = 0x36000; lib.acnh_perf_gate_spawn_check(ctypes.byref(c))
        assert c.x[0] == 1

        # 8d. WeatherMgr::calcWind (0x01204b70): 3 Hz (skip 9 of 10) under gov>=3 when |wind-last_wind|<0.15,
        #     6 Hz (skip 4 of 5) otherwise, instant refresh when |wind - last_wind| >= 0.25 or hour/date changes!
        wthr_obj = 0x40000
        wr32(mem, wthr_obj + 0x651d8, 0x20260501)
        mem[wthr_obj + 0x651dc] = 14
        wrf32(mem, wthr_obj + 0x653cc, 3.5)   # non-zero wind strength (NOT rain!)
        wrf32(mem, wthr_obj + 0x653d0, 2.0)
        for f in range(60, 71):  # gov==3 & delta==0: f=60 runs, 61..69 skip (9), 70 runs -> 2 runs, 9 skips
            lib.acnh_perf_on_frame_end(f, 700, 35_000_000)
            c.x[0] = wthr_obj
            lib.acnh_perf_gate_weather_clear(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.weather_runs == 2 and st.weather_skips == 9, f"Weather 3 Hz (gov>=3) mismatch: {st.weather_runs}/{st.weather_skips}"
        # Small wind drift (3.5 -> 3.65, delta=0.15 < 0.25, elapsed=1 < 5) on f=71 STILL skips!
        wrf32(mem, wthr_obj + 0x653cc, 3.65)
        lib.acnh_perf_on_frame_end(71, 700, 35_000_000)
        c.x[0] = wthr_obj
        lib.acnh_perf_gate_weather_clear(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.weather_runs == 2 and st.weather_skips == 10
        # Gust (3.5 -> 3.80, delta=0.30 >= 0.25) triggers instant refresh on f=72!
        wrf32(mem, wthr_obj + 0x653cc, 3.80)
        lib.acnh_perf_on_frame_end(72, 700, 35_000_000)
        c.x[0] = wthr_obj
        lib.acnh_perf_gate_weather_clear(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.weather_runs == 3 and st.weather_skips == 10
        # Hour change triggers instant refresh on f=73!
        mem[wthr_obj + 0x651dc] = 15
        lib.acnh_perf_on_frame_end(73, 700, 35_000_000)
        c.x[0] = wthr_obj
        lib.acnh_perf_gate_weather_clear(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.weather_runs == 4 and st.weather_skips == 10

        # 8e. Wave 16 + P2 Phase-2 Gates:
        #     - 0x01619560 PutItemMgr::updatePriorityInfoListParralel_ (15 Hz)
        #     - 0x0166b970 mProcGrass / FieldUnitModelMgr::calc (OFF by default — UBO parity!)
        #     - 0x01573380 FieldOutsideObject (hoisted [x0+0x90]==0||[[x0+0x90]+8]==0 early-out;
        #       heavy Island >=400 && pres>=0.75: 3.75 Hz mask=7; Island pres>=0.35: 7.5 Hz mask=3;
        #       high-pressure interior <250 && pres>=0.45: 1.875 Hz mask=15)
        #     - 0x0109be90 Weather/Wind blackboard sync (default ON, strictly lockstepped with wthr 0x01204b70!)
        put_obj = 0x39000
        grs_obj = 0x3a000
        out_a   = 0x3b000  # (>>6) & 7 == 0
        out_b   = 0x3b040  # (>>6) & 7 == 1
        out_sub_a = 0x3b200
        out_sub_b = 0x3b240
        wr64(mem, out_a + 0x90, out_sub_a); mem[out_sub_a + 8] = 1
        wr64(mem, out_b + 0x90, out_sub_b); mem[out_sub_b + 8] = 1
        # Verify hoisted no-op early-out ([x0+0x90]==0 or [[x0+0x90]+8]==0) never invokes orig!
        out_dead0 = 0x3b400  # [x0+0x90] == 0
        out_dead1 = 0x3b440; out_dead_sub = 0x3b500
        wr64(mem, out_dead0 + 0x90, 0)
        wr64(mem, out_dead1 + 0x90, out_dead_sub); mem[out_dead_sub + 8] = 0
        out_calls_pre_dead = lib.mock_get_outside_calls()
        c.x[0] = out_dead0; lib.acnh_perf_gate_field_outside(ctypes.byref(c))
        c.x[0] = out_dead1; lib.acnh_perf_gate_field_outside(ctypes.byref(c))
        assert lib.mock_get_outside_calls() == out_calls_pre_dead, "FieldOutside hoisted early-out failed!"
        # Reset wthr steady state before lockstep loop: f=86 runs both wthr & wbb; 87..90 skip both; 91 runs both; 92..95 skip both; 96 runs both; 97 skips both -> 3 wbb runs, 9 wbb skips!
        wthr_runs_pre = st.weather_runs
        wthr_skips_pre = st.weather_skips
        for f in range(86, 98):  # 12 frames at draws=700, pres=1.0 >= 0.75 (heavy Island mask=7u -> 3.75 Hz)
            lib.acnh_perf_on_frame_end(f, 700, 35_000_000)
            c.x[0] = put_obj
            lib.acnh_perf_gate_putitem_priority(ctypes.byref(c))
            c.x[0] = grs_obj
            lib.acnh_perf_gate_proc_grass(ctypes.byref(c))
            c.x[0] = out_a
            lib.acnh_perf_gate_field_outside(ctypes.byref(c))
            c.x[0] = out_b
            lib.acnh_perf_gate_field_outside(ctypes.byref(c))
            c.x[0] = wthr_obj
            lib.acnh_perf_gate_weather_clear(ctypes.byref(c))
            c.x[0] = 0
            lib.acnh_perf_gate_weather_bb(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.putitem_runs == 2 and st.putitem_skips == 10, f"PutItem E10 gov>=3 static 3 Hz mismatch: {st.putitem_runs}/{st.putitem_skips}"
        assert st.procgrass_runs == 12 and st.procgrass_skips == 0, f"W22: FieldUnitModelMgr::calc (0x0166b970) must NEVER be gated: {st.procgrass_runs}/{st.procgrass_skips}"
        assert st.outside_runs == 4 and st.outside_skips == 20, f"FieldOutside heavy Island 3.75 Hz mismatch: {st.outside_runs}/{st.outside_skips}"
        assert (st.weather_runs - wthr_runs_pre) == 2 and (st.weather_skips - wthr_skips_pre) == 10
        assert st.wthr_bb_runs == 2 and st.wthr_bb_skips == 10, f"WeatherBB wthr-lockstep mismatch: {st.wthr_bb_runs}/{st.wthr_bb_skips}"
        assert lib.mock_get_putitem_calls() == 2 and lib.mock_get_grass_calls() == 12
        assert lib.mock_get_outside_calls() == 4 and lib.mock_get_wthr_bb_calls() == 2
        # Gust on f=98 forces wthr to run -> wbb MUST run in lockstep on f=98!
        wrf32(mem, wthr_obj + 0x653cc, 4.50)
        lib.acnh_perf_on_frame_end(98, 700, 35_000_000)
        c.x[0] = wthr_obj; lib.acnh_perf_gate_weather_clear(ctypes.byref(c))
        c.x[0] = 0;        lib.acnh_perf_gate_weather_bb(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.wthr_bb_runs == 3 and st.wthr_bb_skips == 10, "WeatherBB must refresh in lockstep when wthr refreshes!"
        # Frame f=99 without wthr skipping -> wbb MUST run!
        lib.acnh_perf_on_frame_end(99, 700, 35_000_000)
        c.x[0] = 0; lib.acnh_perf_gate_weather_bb(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.wthr_bb_runs == 4 and st.wthr_bb_skips == 10, "WeatherBB must NEVER skip when wthr did not skip on this frame!"
        # Heavy Island draws=450 (>=400, pres>=0.75): 3.75 Hz (mask=7u -> 2 runs / 16 calls across 8 frames)!
        out_r_pre = st.outside_runs
        out_s_pre = st.outside_skips
        for f in range(100, 108):
            lib.acnh_perf_on_frame_end(f, 450, 35_000_000)
            c.x[0] = out_a; lib.acnh_perf_gate_field_outside(ctypes.byref(c))
            c.x[0] = out_b; lib.acnh_perf_gate_field_outside(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert (st.outside_runs - out_r_pre == 2 and st.outside_skips - out_s_pre == 14), (
            f"FieldOutside 3.75 Hz (draws=450, pres>=0.75) mismatch: {st.outside_runs - out_r_pre}/{st.outside_skips - out_s_pre}"
        )
        # High-pressure 3D interior (draws=85 < 250, pres>=0.45): decimates off-island FieldOutside to 1.875 Hz (mask=15u -> 2 runs / 32 calls across 16 frames)!
        out_r_int = st.outside_runs
        out_s_int = st.outside_skips
        for f in range(108, 124):
            lib.acnh_perf_on_frame_end(f, 85, 35_000_000)
            c.x[0] = out_a; lib.acnh_perf_gate_field_outside(ctypes.byref(c))
            c.x[0] = out_b; lib.acnh_perf_gate_field_outside(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert (st.outside_runs - out_r_int == 2 and st.outside_skips - out_s_int == 30), (
            f"FieldOutside high-pressure interior 1.875 Hz mismatch: {st.outside_runs - out_r_int}/{st.outside_skips - out_s_int}"
        )
        # Below draws=300 threshold: PutItem/ProcGrass/WeatherBB(when wthr didn't skip) run unthrottled!
        lib.acnh_perf_on_frame_end(124, 200, 35_000_000)
        c.x[0] = put_obj; lib.acnh_perf_gate_putitem_priority(ctypes.byref(c))
        c.x[0] = grs_obj; lib.acnh_perf_gate_proc_grass(ctypes.byref(c))
        c.x[0] = 0;       lib.acnh_perf_gate_weather_bb(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.putitem_runs == 3 and st.procgrass_runs == 13 and st.wthr_bb_runs == 5
        # 8g. Wave 17 Env/Audio Decimation Gates (0x017371c0 CloudDrawer/SkyDome, 0x01777d40 SkyEnv, 0x020410c0 SoundAtten):
        #     - 0x017371c0: w1 != 0 && w1 != 0xd fast-returns (pure no-op!); w1 == 0xd ALWAYS runs;
        #       w1 == 0 defaults to 30 Hz (gate_skydome=false) so visual sky clouds never strobe 1-ON/4-OFF!
        #       Opt-in gate_skydome=1 preserves 6 Hz (cur_frame % 5 == 0) + camera-cut refresh.
        skyd_obj = 0x3c000
        for f in range(125, 135):  # 10 frames with default gate_skydome=false -> 20 runs (10 w1==0 + 10 w1==0xd), 0 skips!
            lib.acnh_perf_on_frame_end(f, 350, 35_000_000)
            c.x[0] = skyd_obj; c.x[1] = 0
            lib.acnh_perf_gate_skydome(ctypes.byref(c))
            c.x[0] = skyd_obj; c.x[1] = 0xd  # w1 == 0xd (UBO writes) ALWAYS runs!
            lib.acnh_perf_gate_skydome(ctypes.byref(c))
            c.x[0] = skyd_obj; c.x[1] = 1    # w1 != 0 && w1 != 0xd pure no-op fast-return!
            lib.acnh_perf_gate_skydome(ctypes.byref(c))
            c.x[0] = skyd_obj; c.x[1] = 2    # pure no-op fast-return!
            lib.acnh_perf_gate_skydome(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.skydome_runs == 20 and st.skydome_skips == 0 and lib.mock_get_skydome_calls() == 20, (
            f"SkyDome default 30 Hz mismatch: runs={st.skydome_runs}, skips={st.skydome_skips}, orig={lib.mock_get_skydome_calls()}"
        )
        # Opt-in gate_skydome=1: decimates w1==0 to 6 Hz (f=125..134 -> f=125 & 130 run; 8 skips) while w1==0xd stays 30 Hz!
        lib.acnh_perf_apply_cfg_buf(b"gate_skydome=1\n")
        skyd_opt_runs_pre = st.skydome_runs
        skyd_opt_orig_pre = lib.mock_get_skydome_calls()
        for f in range(125, 135):  # skyd_obj already seen -> f=125 & 130 run (2 runs, 8 skips for w1==0) + 10 runs for w1==0xd
            lib.acnh_perf_on_frame_end(f, 350, 35_000_000)
            c.x[0] = skyd_obj; c.x[1] = 0
            lib.acnh_perf_gate_skydome(ctypes.byref(c))
            c.x[0] = skyd_obj; c.x[1] = 0xd
            lib.acnh_perf_gate_skydome(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert (st.skydome_runs - skyd_opt_runs_pre == 12 and st.skydome_skips == 8 and
                lib.mock_get_skydome_calls() - skyd_opt_orig_pre == 12), (
            f"SkyDome opt-in mismatch: runs={st.skydome_runs - skyd_opt_runs_pre}, skips={st.skydome_skips}"
        )

        #     - 0x01777d40 (default ON): 15 Hz (cadence 2) outdoor (draws >= 300 && pres >= 0.45),
        #       6 Hz (cadence 5) high-pressure interior (draws in [55, 300) && pres >= 0.50),
        #       instant refresh on clock minute, WorldAoMap refresh, & cam cut!
        clock_got_va = 0x0f000
        clock_ptr_va = 0x0f100
        clock_mgr_va = 0x50000
        wr64(mem, clock_got_va, clock_ptr_va)
        wr64(mem, clock_ptr_va, clock_mgr_va)
        # Packed DateTime: hour=14, min=30, sec=10
        wr64(mem, clock_mgr_va + 0x4060, (10 << 48) | (30 << 40) | (14 << 32) | 0x20260501)
        senv_obj = 0x3d000
        # High-pressure interior (draws=85 < 300, pres>=0.50): 6 Hz (cadence 5) -> f=135 runs, f=136..139 skip (4), f=140 runs!
        for f in range(135, 141):
            lib.acnh_perf_on_frame_end(f, 85, 35_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,0)
            c.x[0] = senv_obj
            lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.sky_env_runs == 2 and st.sky_env_skips == 4, f"SkyEnv interior 6Hz mismatch: {st.sky_env_runs}/{st.sky_env_skips}"
        # Outdoor (draws=350 >= 300, pres>=0.45): Wave Q10 2 Hz (cadence 15) -> last_run was f=140 -> 141..154 skip (14), f=155 runs (1)!
        senv_r0 = st.sky_env_runs
        senv_s0 = st.sky_env_skips
        for f in range(141, 156):
            lib.acnh_perf_on_frame_end(f, 350, 35_000_000)
            lib.acnh_perf_update_live_camera(float(f - 140) * 0.5, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,0)
            c.x[0] = senv_obj
            lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.sky_env_runs - senv_r0 == 1 and st.sky_env_skips - senv_s0 == 14, (
            f"SkyEnv outdoor 2Hz mismatch: {st.sky_env_runs - senv_r0}/{st.sky_env_skips - senv_s0}"
        )
        # Clock-minute change on would-be-skipped f=156 forces immediate run!
        wr64(mem, clock_mgr_va + 0x4060, (0 << 48) | (31 << 40) | (14 << 32) | 0x20260501)
        lib.acnh_perf_on_frame_end(156, 850, 35_000_000)
        lib.acnh_perf_update_live_camera(3.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,0)
        c.x[0] = senv_obj
        lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.sky_env_runs - senv_r0 == 2 and st.sky_env_skips - senv_s0 == 14
        # WorldAoMap refresh frame on would-be-skipped f=157 forces immediate run!
        wao_obj2 = 0x28000
        pos_va2  = 0x29000
        wrf32(mem, pos_va2 + 0, 50.0); wrf32(mem, pos_va2 + 4, 0.0); wrf32(mem, pos_va2 + 8, 50.0)
        lib.acnh_perf_on_frame_end(157, 850, 35_000_000)
        lib.acnh_perf_update_live_camera(3.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,0)
        c.x[0] = wao_obj2; c.x[1] = pos_va2
        lib.hle_perf_worldao_set_center(ctypes.byref(c))
        c.x[0] = wao_obj2
        lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        c.x[0] = senv_obj
        lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.sky_env_runs - senv_r0 == 3 and st.sky_env_skips - senv_s0 == 14
        # Camera cut on would-be-skipped f=158 forces immediate run!
        lib.acnh_perf_on_frame_end(158, 850, 35_000_000)
        lib.acnh_perf_update_live_camera(30.0, 20.0, 50.0, 30.0, 0.0, 0.0, 1,0,0,-30.0, 0,1,0,0, 0,0,1,-50.0)
        c.x[0] = senv_obj
        lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.sky_env_runs - senv_r0 == 4 and st.sky_env_skips - senv_s0 == 14
        # Restore camera & expire cam_cut_cooldown before 8h SoundAtten test
        lib.acnh_perf_on_frame_end(150, 700, 35_000_000)
        lib.acnh_perf_on_frame_end(151, 700, 35_000_000)
        lib.acnh_perf_update_live_camera(3.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,0)
        lib.acnh_perf_on_frame_end(152, 700, 35_000_000)
        lib.acnh_perf_on_frame_end(153, 700, 35_000_000)
        # Clean up clock GOT pointer so subsequent tests don't depend on it
        wr64(mem, clock_got_va, 0)

        #     - 0x020410c0: P2 3D Sound Emitter attenuation:
        #       * Wave T Fix #1: gate_sound_atten defaults to FALSE (opt-in via gate_sound_atten=1)!
        #       * When opt-in enabled:
        #         - First-seen ALWAYS runs!
        #         - Close active emitter (<=30u): 15 Hz (1/2)
        #         - Standard Island emitter (draws>=400, pres>=0.45): 10 Hz (1/3)
        #         - Distant active emitter (>80u): 5 Hz (1/6)
        #         - Silent emitter ([x0+0x18] < 1): skipped immediately!
        assert not lib.mock_get_gate_sound_atten(), "Wave T Fix #1: gate_sound_atten MUST default to False!"
        lib.acnh_perf_apply_cfg_buf(b"gate_sound_atten=1\n")
        snd_close  = 0x3e000; pos_close  = 0x3e400  # dist=10 <= 30 -> 15 Hz
        snd_mid    = 0x3e040; pos_mid    = 0x3e410  # dist=50 in (30,80] -> 10 Hz
        snd_far    = 0x3e080; pos_far    = 0x3e420  # dist=100 > 80 -> 5 Hz
        snd_silent = 0x3e0c0; pos_silent = 0x3e430  # [x0+0x18]==0 -> skip!
        wr32(mem, snd_close + 0x18, 1);  wrf32(mem, pos_close + 0, 10.0);  wrf32(mem, pos_close + 4, 0.0); wrf32(mem, pos_close + 8, 0.0)
        wr32(mem, snd_mid + 0x18, 1);    wrf32(mem, pos_mid + 0, 50.0);    wrf32(mem, pos_mid + 4, 0.0);   wrf32(mem, pos_mid + 8, 0.0)
        wr32(mem, snd_far + 0x18, 1);    wrf32(mem, pos_far + 0, 100.0);   wrf32(mem, pos_far + 4, 0.0);   wrf32(mem, pos_far + 8, 0.0)
        wr32(mem, snd_silent + 0x18, 0); wrf32(mem, pos_silent + 0, 10.0); wrf32(mem, pos_silent + 4, 0.0); wrf32(mem, pos_silent + 8, 0.0)
        # First-seen f=160: ALL 4 run!
        lib.acnh_perf_on_frame_end(160, 700, 35_000_000)
        for s_va, p_va in ((snd_close, pos_close), (snd_mid, pos_mid), (snd_far, pos_far), (snd_silent, pos_silent)):
            c.x[0] = s_va; c.x[1] = p_va; lib.acnh_perf_gate_sound_atten(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.sound_atten_runs == 4 and st.sound_atten_skips == 0
        # Next 12 frames (161..172, LCM of 2,3,6 = 6 -> x2):
        #   close: 6 runs, mid: 4 runs, far: 2 runs, silent: 0 runs -> total +12 runs, +36 skips!
        r_close = r_mid = r_far = r_sil = 0
        for f in range(161, 173):
            lib.acnh_perf_on_frame_end(f, 700, 35_000_000)
            b = lib.mock_get_sound_calls(); c.x[0] = snd_close; c.x[1] = pos_close; lib.acnh_perf_gate_sound_atten(ctypes.byref(c)); r_close += lib.mock_get_sound_calls() - b
            b = lib.mock_get_sound_calls(); c.x[0] = snd_mid; c.x[1] = pos_mid; lib.acnh_perf_gate_sound_atten(ctypes.byref(c)); r_mid += lib.mock_get_sound_calls() - b
            b = lib.mock_get_sound_calls(); c.x[0] = snd_far; c.x[1] = pos_far; lib.acnh_perf_gate_sound_atten(ctypes.byref(c)); r_far += lib.mock_get_sound_calls() - b
            b = lib.mock_get_sound_calls(); c.x[0] = snd_silent; c.x[1] = pos_silent; lib.acnh_perf_gate_sound_atten(ctypes.byref(c)); r_sil += lib.mock_get_sound_calls() - b
        assert r_close == 6, f"Close emitter expected 15Hz (6/12), got {r_close}"
        assert r_mid   == 4, f"Island emitter expected 10Hz (4/12), got {r_mid}"
        assert r_far   == 2, f"Distant emitter expected 5Hz (2/12), got {r_far}"
        assert r_sil   == 0, f"Silent emitter ([x0+0x18]==0) must skip (0/12), got {r_sil}"
        # Camera-cut instant refresh forces SkyDome, FieldOutside, Spawner, and SoundAtten to run immediately!
        lib.acnh_perf_on_frame_end(173, 700, 35_000_000)
        lib.acnh_perf_update_live_camera(30.0, 20.0, 50.0, 30.0, 0.0, 0.0, 1,0,0,-30.0, 0,1,0,0, 0,0,1,-50.0)
        b_out = lib.mock_get_outside_calls()
        b_skd = lib.mock_get_skydome_calls()
        b_spw = lib.mock_get_spawn0_calls()
        b_snd = lib.mock_get_sound_calls()
        c.x[0] = out_a; lib.acnh_perf_gate_field_outside(ctypes.byref(c))
        c.x[0] = out_b; lib.acnh_perf_gate_field_outside(ctypes.byref(c))
        c.x[0] = skyd_obj; c.x[1] = 0; lib.acnh_perf_gate_skydome(ctypes.byref(c))
        c.x[0] = 0x36000; lib.acnh_perf_gate_spawn_check(ctypes.byref(c))
        c.x[0] = snd_far; c.x[1] = pos_far; lib.acnh_perf_gate_sound_atten(ctypes.byref(c))
        assert lib.mock_get_outside_calls() == b_out + 2, "Camera cut must refresh FieldOutside!"
        assert lib.mock_get_skydome_calls() == b_skd + 1, "Camera cut must refresh SkyDome!"
        assert lib.mock_get_spawn0_calls()  == b_spw + 1, "Camera cut must refresh Spawner!"
        assert lib.mock_get_sound_calls()   == b_snd + 1, "Camera cut must refresh SoundAtten!"
        # 8h. WaterModelMgr Wave Mesh (0x01715bf0): opt-in gate_water_wave + stationary camera -> 10 Hz (cadence 3) under gov>=3 dense Island, returns w0=1!
        lib.mock_enable_legacy_sky_gate()
        lib.acnh_perf_on_frame_end(174, 700, 35_000_000)
        lib.acnh_perf_update_live_camera(30.0, 20.0, 50.0, 30.0, 0.0, 0.0, 1,0,0,-30.0, 0,1,0,0, 0,0,1,-50.0)
        lib.acnh_perf_on_frame_end(175, 700, 35_000_000)
        lib.acnh_perf_update_live_camera(30.0, 20.0, 50.0, 30.0, 0.0, 0.0, 1,0,0,-30.0, 0,1,0,0, 0,0,1,-50.0)
        water_obj = 0x38000
        for f in range(176, 186):  # 10 frames: f=176,179,182,185 run (4); f=177,178,180,181,183,184 skip (6)
            lib.acnh_perf_on_frame_end(f, 700, 35_000_000)
            lib.acnh_perf_update_live_camera(30.0, 20.0, 50.0, 30.0, 0.0, 0.0, 1,0,0,-30.0, 0,1,0,0, 0,0,1,-50.0)
            c.x[0] = water_obj
            lib.acnh_perf_gate_water_wave(ctypes.byref(c))
            assert c.x[0] == 1, "WaterModelMgr wave mesh must return w0=1!"
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.water_wave_runs == 4 and st.water_wave_skips == 6, (
            f"WaterWave Q14.2 10 Hz mismatch: {st.water_wave_runs}/{st.water_wave_skips}"
        )
        print("[PASS] Test 8: Phase 2 defaults (sky 2-skip, wbb wthr-lockstep, senv 6Hz int/15Hz out, skyd fast-ret, out 1.875/3.75Hz, grs OFF)")

        # ---- Test 9: Phase 3 Dense-Island Checkerboard Staggering + Bulletproof ActorProfileId Whitelist
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.mock_enable_foliage_stagger()     # legacy opt-in; default preserves UV/yaw time and first height snap
        lib.mock_enable_actor_stagger(True)   # legacy opt-in; W24 default keeps ambient actors full-rate 30 Hz
        lib.mock_enable_skel_stagger(True)    # legacy opt-in; W24 default keeps skeletons full-rate 30 Hz
        c = make_cpu()

        # Helper to construct a valid Actor + TransformComponent + optional ModelComponent in guest mem
        def setup_actor(actor_va, xf_va, mc_va, pid, px, pz, state=1, flags=0, post1=0, vel=0.0, dirty=0, mc_flags=0x102):
            wr32(mem, actor_va + 0x150, state)
            wr32(mem, actor_va + 0x15c, pid)
            wr32(mem, actor_va + 0x248, flags)
            mem[actor_va + 0x260] = post1
            wr64(mem, actor_va + 0x68, xf_va)
            wr64(mem, actor_va + 0x60, mc_va)
            if xf_va:
                wrf32(mem, xf_va + 0x278, px)
                wrf32(mem, xf_va + 0x280, pz)
                wrf32(mem, xf_va + 0x290, vel)
                mem[xf_va + 0x2c8] = dirty
            if mc_va:
                wr32(mem, mc_va + 0x8f8, mc_flags)

        wao_obj = 0x28000
        pos_va  = 0x29000
        def set_live_center(cx, cy, cz):
            wrf32(mem, pos_va + 0, cx)
            wrf32(mem, pos_va + 4, cy)
            wrf32(mem, pos_va + 8, cz)
            c.x[0] = wao_obj
            c.x[1] = pos_va
            lib.hle_perf_worldao_set_center(ctypes.byref(c))

        # Below dense threshold with moderate pressure (draws=350 < 400, pres < 0.65): ALL Phase 3 staggers MUST be OFF!
        for f in range(1, 25):
            lib.acnh_perf_on_frame_end(f, 350, 28_000_000)  # target pres = 0.30 (< 0.65 interior pressure floor!)
        set_live_center(0.0, 0.0, 0.0)
        setup_actor(0x30040, 0x31000, 0x32000, pid=9, px=200.0, pz=0.0)
        assert not lib.acnh_perf_should_stagger_foliage(0x10040)
        assert not lib.acnh_perf_should_stagger_distant_skel(0x20040)
        assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, 0x30040, 0)

        # Moderate Dense Island (draws=500 < 520 Cut B2 prop_dense entry, >= 380 && cpu=38ms >= 28ms -> dense_island_latched=True, prop_dense=False)
        for f in range(25, 35):
            lib.acnh_perf_on_frame_end(f, 500, 38_000_000)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.pressure >= 0.45

        # 9a. Foliage wind stagger: exact 50/50 checkerboard across even/odd frames & instances
        fol_a = 0x10000  # (>>6) & 1 == 0
        fol_b = 0x10040  # (>>6) & 1 == 1
        skips_a = sum(1 for f in range(36, 46) if (lib.acnh_perf_on_frame_end(f, 500, 38_000_000) or True) and lib.acnh_perf_should_stagger_foliage(fol_a))
        skips_b = sum(1 for f in range(46, 56) if (lib.acnh_perf_on_frame_end(f, 500, 38_000_000) or True) and lib.acnh_perf_should_stagger_foliage(fol_b))
        assert skips_a == 5 and skips_b == 5, f"Foliage 50/50 checkerboard mismatch: {skips_a}/{skips_b}"

        # 9b. Legacy position-less SkeletonObj helper: MUST ALWAYS stay 30 Hz (returns False)
        #     because any actor/rig without a known valid world position is NEVER staggered!
        skel_obj = 0x20040
        lib.acnh_perf_on_frame_end(56, 500, 38_000_000)
        assert not lib.acnh_perf_should_stagger_distant_skel(skel_obj), "Position-less skel MUST NEVER stagger!"
        assert not lib.acnh_perf_should_stagger_distant_skel(skel_obj), "Position-less skel MUST NEVER stagger!"
        lib.acnh_perf_on_frame_end(57, 500, 38_000_000)
        assert not lib.acnh_perf_should_stagger_distant_skel(skel_obj)

        # 9c. P1 Strictly Distance- & Frustum-Gated Actor Phase Stagger (ENABLED BY DEFAULT!):
        # Reset scene -> has_live_cam cleared -> MUST NOT skip without live 3D camera!
        lib.acnh_perf_notify_scene_change()
        for f in range(100, 125):
            lib.acnh_perf_on_frame_end(f, 450, 38_000_000)
        actor_mid = 0x30040  # (>>6) = 0xC01 (odd)
        xf_mid    = 0x31000
        mc_ok     = 0x32000
        setup_actor(actor_mid, xf_mid, mc_ok, pid=9, px=0.0, pz=-80.0)
        assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 0), "Must NOT skip without live 3D camera!"

        # Establish live 3D camera: eye=(0, 0, 50), at=(0, 0, 0), vx = x, nz = 50 - z.
        # Side-frustum: |vx| > 0.85*nz + 18. Behind-cam: nz < -10.
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)

        # 8-Frame First-Seen Warmup: frames 125..132 (age 0..7) MUST NEVER skip!
        for f in range(125, 133):
            lib.acnh_perf_on_frame_end(f, 450, 38_000_000)
            assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 0), f"Warmup violated on f={f}"

        # Exhaustive ActorProfileId (0..157 + 158 + 255) Whitelist & Shield Verification!
        # Find guaranteed skip frame for actor_mid (>>6 == 0xC01, odd): even frame 134!
        lib.acnh_perf_on_frame_end(134, 450, 38_000_000)
        assert lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 0)
        tier_a = {
            9, 14, 18, 37, 43, 48, 49, 64, 65, 66, 67, 68, 69, 70, 73, 74, 75, 76,
            92, 93, 94, 95, 131, 132, 144, 145, 146, 147, 148, 149, 150, 151, 152,
        }
        tier_b = {24, 33, 84, 134, 135, 136, 137, 139, 140}
        assert len(tier_a) == 33 and len(tier_b) == 9 and (tier_a & tier_b) == set()
        for pid in list(range(158)) + [158, 255]:
            wr32(mem, actor_mid + 0x15c, pid)
            s0 = lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 0)
            s1 = lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 1)
            s2 = lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 2)
            s3 = lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 3)
            assert not s1, f"Phase 1 skipped for pid={pid}!"
            assert not s3, f"Phase 3 MUST NEVER skip (pid={pid})!"
            if (pid in tier_a) or (pid in tier_b):
                assert s0 and s2, f"Whitelisted far on-screen pid={pid} should skip P0/P2 (got {s0}/{s2})"
            else:
                assert (not s0) and (not s2), f"Protected/non-whitelist on-screen pid={pid} MUST NEVER skip! (got {s0}/{s2})"

        # Lifecycle, Death, Unknown-Pos & Foreground (<=35u) Shield Verification (with Tier-A pid=9)
        wr32(mem, actor_mid + 0x15c, 9)
        assert lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 0)
        wr32(mem, actor_mid + 0x150, 0); assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 0)
        wr32(mem, actor_mid + 0x150, 2); assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 0)
        wr32(mem, actor_mid + 0x150, 1)
        for bit in (0x0002, 0x0080, 0x0800, 0x1000, 0x2000):
            wr32(mem, actor_mid + 0x248, bit)
            assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 0), f"Flag 0x{bit:x} not shielded!"
        wr32(mem, actor_mid + 0x248, 0)
        mem[actor_mid + 0x260] = 1; assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 0)
        mem[actor_mid + 0x260] = 0
        # <= 35.0f inside frustum -> NEVER skip!
        wrf32(mem, xf_mid + 0x280, -35.0); assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 0)
        wrf32(mem, xf_mid + 0x280, -80.0)
        # Missing TransformComponent (xf == 0) or NaN pos -> NEVER skip!
        wr64(mem, actor_mid + 0x68, 0); assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 0)
        wr64(mem, actor_mid + 0x68, xf_mid)
        wrf32(mem, xf_mid + 0x278, float("nan")); assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 0)
        wrf32(mem, xf_mid + 0x278, 0.0)

        # 9d. P1 Distance- & Frustum-Gated Cadence Matrix (P0/P2 ONLY, NEVER P3!)
        #   - <=35u on-screen (Tier-A flag, Tier-B butterfly, moving/stationary): 100% 30 Hz (0/24 skips)
        #   - Shielded Player(1), Villager(6), Camera(4), EventFlow(44) even far behind-cam: 100% 30 Hz (0/24 skips)
        #   - Far background on-screen (>35u, e.g. 40u & 60u, Tier-A/B): 15 Hz (12/24 skips)
        #   - Off-camera <=65u (behind-cam nz=-12 dist=62, side-frustum dist=62): 15 Hz (12/24 skips)
        #   - Very far off-camera >65u (behind-cam nz=-20 dist=70, side-frustum dist=75): 7.5 Hz (18/24 skips)
        lib.acnh_perf_on_frame_end(160, 450, 38_000_000)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        a_fg35   = 0x33040; xf_fg35   = 0x34000  # Tier-A at 35u on-screen -> 30 Hz
        a_bfly   = 0x33080; xf_bfly   = 0x34400  # Tier-B butterfly (pid=24) at 30u on-screen -> 30 Hz
        a_back62 = 0x330c0; xf_back62 = 0x34800  # Unshielded pid=14 behind-cam dist=62 <=65 -> 15 Hz
        a_back70 = 0x33100; xf_back70 = 0x34c00  # Unshielded pid=14 very far behind-cam dist=70 >65 -> 7.5 Hz
        a_side62 = 0x33140; xf_side62 = 0x35000  # Unshielded pid=14 side-frustum dist=62 <=65 (vx=62 > 0.85*50+18=60.5) -> 15 Hz
        a_side75 = 0x33180; xf_side75 = 0x35400  # Unshielded pid=14 very far side-frustum dist=75 >65 -> 7.5 Hz
        a_far_on = 0x331c0; xf_far_on = 0x35800  # Tier-A on-screen dist=40 >35 -> 15 Hz
        a_unon   = 0x33200; xf_unon   = 0x35c00  # Unshielded non-whitelist pid=14 on-screen dist=80 -> 30 Hz
        a_player = 0x33240; xf_player = 0x36000  # Shielded Player (pid=1) far behind-cam -> 30 Hz
        a_npc    = 0x33280; xf_npc    = 0x36400  # Shielded Villager (pid=6) far behind-cam -> 30 Hz
        a_col1   = 0x45400; xf_col1   = 0x45800  # 2-way actor_age collision test
        a_col2   = 0x55440; xf_col2   = 0x55800
        assert (((a_col1 >> 6) ^ (a_col1 >> 16)) & 1023) == (((a_col2 >> 6) ^ (a_col2 >> 16)) & 1023)
        setup_actor(a_fg35,   xf_fg35,   mc_ok, pid=9,  px=35.0,  pz=0.0)
        setup_actor(a_bfly,   xf_bfly,   mc_ok, pid=24, px=30.0,  pz=0.0)
        setup_actor(a_back62, xf_back62, mc_ok, pid=14, px=0.0,   pz=62.0)
        setup_actor(a_back70, xf_back70, mc_ok, pid=14, px=0.0,   pz=70.0)
        setup_actor(a_side62, xf_side62, mc_ok, pid=14, px=62.0,  pz=0.0)
        setup_actor(a_side75, xf_side75, mc_ok, pid=14, px=75.0,  pz=0.0)
        setup_actor(a_far_on, xf_far_on, mc_ok, pid=9,  px=0.0,   pz=-40.0)
        setup_actor(a_unon,   xf_unon,   mc_ok, pid=15, px=0.0,   pz=-80.0)
        setup_actor(a_player, xf_player, mc_ok, pid=1,  px=0.0,   pz=100.0)
        setup_actor(a_npc,    xf_npc,    mc_ok, pid=6,  px=0.0,   pz=100.0)
        setup_actor(a_col1,   xf_col1,   mc_ok, pid=9,  px=0.0,   pz=-80.0)
        setup_actor(a_col2,   xf_col2,   mc_ok, pid=9,  px=0.0,   pz=-80.0)
        all_9d = (a_fg35, a_bfly, a_back62, a_back70, a_side62, a_side75,
                  a_far_on, a_unon, a_player, a_npc, a_col1, a_col2)
        for f in range(161, 169):
            lib.acnh_perf_on_frame_end(f, 450, 38_000_000)
            for a in all_9d:
                assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, a, 0)
        sk = {a: 0 for a in all_9d}
        for f in range(169, 193):  # 24 frames (multiple of 2 & 4)
            lib.acnh_perf_on_frame_end(f, 450, 38_000_000)
            for a in all_9d:
                if lib.acnh_perf_should_skip_actor_phase(mem_ptr, a, 0):
                    sk[a] += 1
            assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, a_back70, 3), "Phase 3 MUST NEVER skip!"
            assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, a_side75, 3), "Phase 3 MUST NEVER skip!"
        assert sk[a_fg35]   == 0,  f"<=35u on-screen Tier-A must be 30 Hz (0/24), got {sk[a_fg35]}"
        assert sk[a_bfly]   == 0,  f"<=35u on-screen butterfly must be 30 Hz (0/24), got {sk[a_bfly]}"
        assert sk[a_unon]   == 0,  f"Unshielded non-whitelist on-screen must be 30 Hz, got {sk[a_unon]}"
        assert sk[a_player] == 0,  f"Player must NEVER skip, got {sk[a_player]}"
        assert sk[a_npc]    == 0,  f"Villager/NPC must NEVER skip, got {sk[a_npc]}"
        assert sk[a_far_on] == 12, f"Far on-screen >35u must be 15 Hz (12/24), got {sk[a_far_on]}"
        assert sk[a_back62] == 12, f"Off-cam <=65u behind must be 15 Hz (12/24), got {sk[a_back62]}"
        assert sk[a_side62] == 12, f"Off-cam <=65u side must be 15 Hz (12/24), got {sk[a_side62]}"
        assert sk[a_back70] == 18, f"Very far off-cam >65u behind must be 7.5 Hz (18/24), got {sk[a_back70]}"
        assert sk[a_side75] == 18, f"Very far off-cam >65u side must be 7.5 Hz (18/24), got {sk[a_side75]}"
        assert sk[a_col1] == 12 and sk[a_col2] == 12, f"2-way actor_age collision thrashing! got {sk[a_col1]}/{sk[a_col2]}"

        # Camera cut (move > 5.0u) sets cam_cut_cooldown=2 -> 2 unthrottled frames, then resumes!
        lib.acnh_perf_on_frame_end(200, 450, 38_000_000)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 58.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-58.0)  # move=8 > 5
        assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, a_back70, 0)  # cooldown=2
        lib.acnh_perf_on_frame_end(201, 450, 38_000_000)
        assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, a_back70, 0)  # cooldown=1
        resumed = sum(
            1 for f in (202, 203, 204, 205)
            if (lib.acnh_perf_on_frame_end(f, 450, 38_000_000) or True)
            and lib.acnh_perf_should_skip_actor_phase(mem_ptr, a_back70, 0)
        )
        assert resumed == 3, f"Expected 7.5 Hz (3/4 skips) after cam_cut_cooldown expires, got {resumed}"

        print("[PASS] Test 9: P1 distance/frustum-gated actor stagger (<=35u on-screen 30Hz, far/off-cam 15Hz, >65u off-cam 7.5Hz)")

        # ---- Test 10: Zero-Glitch Phase-3 Sub-Hook 0x01044e20 (ModelComponent::calcCullingAndVisibility)
        # Wave Q8 Cut B2: draws=700 (>= 520 prop_dense_latched) + 38ms -> dense_heavy=True, gov=3:
        #   - Walking: close <=14u (mc_near) 10 Hz (16/24), far >14u (mc_vis) 3.75 Hz (21/24), max_cam_mv=2.2u!
        #   - Static: close <=14u (mc_near) 5 Hz (10/12), far >14u (mc_vis) 3.75 Hz (cad 8)!
        lib.mock_reset()
        lib.acnh_perf_init()
        c = make_cpu()
        for f in range(1, 41):
            lib.acnh_perf_on_frame_end(f, 700, 38_000_000)
        # Camera at eye=(0,0,50), at=(0,0,0), nz = 50 - z
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)

        def setup_mc(mc_va, actor_va, xf_va, px, py, pz, prev_vis=1, main_vis=1, view_idx=0, flag8f9=0, custom_cb=0, vel=0.0, dirty=0):
            wr32(mem, mc_va + 0x8b0, view_idx)
            f8f9 = (flag8f9 & 0xff) | ((main_vis & 1) << 1)
            wr32(mem, mc_va + 0x8f8, ((prev_vis & 1) << 1) | (f8f9 << 8))
            wr64(mem, mc_va + 0x938, custom_cb)
            wr64(mem, mc_va + 0x48, actor_va)  # Disassembly-verified ComponentBase::mOwnerActor at +0x48!
            wr64(mem, actor_va + 0x68, xf_va)
            wrf32(mem, xf_va + 0x278, px)
            wrf32(mem, xf_va + 0x27c, py)
            wrf32(mem, xf_va + 0x280, pz)
            wrf32(mem, xf_va + 0x290, vel)
            mem[xf_va + 0x2c8] = dirty

        mc_vis  = 0x60000; act_v = 0x62000; xf_v = 0x62400
        mc_cul  = 0x61000; act_c = 0x62800; xf_c = 0x62c00
        mc_near = 0x63000; act_n = 0x64000; xf_n = 0x64400
        mc_shdo = 0x65000; act_s = 0x65800; xf_s = 0x65c00
        setup_mc(mc_vis,  act_v, xf_v, 70.0, 0.0, 0.0,  prev_vis=1, main_vis=1)
        setup_mc(mc_cul,  act_c, xf_c, 0.0,  0.0, 80.0, prev_vis=0, main_vis=0)
        setup_mc(mc_near, act_n, xf_n, 10.0, 0.0, 0.0,  prev_vis=1, main_vis=1)
        setup_mc(mc_shdo, act_s, xf_s, 10.0, 0.0, 0.0,  prev_vis=1, main_vis=0)

        # 8-frame warmup (f=41..48): MUST NEVER skip!
        lib.mock_set_mcull_ret(1)
        for f in range(41, 49):
            lib.acnh_perf_on_frame_end(f, 700, 38_000_000)
            for m_va in (mc_vis, mc_cul, mc_near, mc_shdo):
                c.x[0] = m_va
                lib.acnh_perf_gate_model_cull(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.model_cull_runs == 32 and st.model_cull_skips == 0, f"mc_age warmup violated: {st.model_cull_runs}/{st.model_cull_skips}"

        # Moving camera smoothly (0.5u/f < 2.2) under dense_heavy + gov=3 (draws=700 >= 520, pres>=0.80):
        #   - mc_vis (>14u, prev_vis=1, main_vis=1): 3.75 Hz (21 skips / 24 frames), ALWAYS returns x0=1!
        #   - mc_near (<=14u, prev_vis=1, main_vis=1): 10 Hz (16 skips / 24 frames), ALWAYS returns x0=1!
        #   - mc_cul (prev_vis=0, no frustum GOT): 30 Hz (0 skips)
        #   - mc_shdo (main_vis=0): 30 Hz (0 skips)
        vis_skips = cul_skips = near_skips = shdo_skips = 0
        for f in range(49, 73):
            lib.acnh_perf_on_frame_end(f, 700, 38_000_000)
            lib.acnh_perf_update_live_camera(float(f - 48) * 0.5, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            lib.mock_set_mcull_ret(0x55)
            c.x[0] = mc_vis; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
            if c.x[0] == 1: vis_skips += 1
            else: assert c.x[0] == 0x55
            c.x[0] = mc_cul; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
            if c.x[0] != 0x55: cul_skips += 1
            c.x[0] = mc_near; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
            if c.x[0] == 1: near_skips += 1
            else: assert c.x[0] == 0x55
            c.x[0] = mc_shdo; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
            if c.x[0] != 0x55: shdo_skips += 1
        assert vis_skips == 21,  f"mc_vis dense_heavy gov=3 walking 3.75Hz mismatch: {vis_skips}"
        assert near_skips == 16, f"mc_near dense_heavy walking 10Hz mismatch: {near_skips}"
        assert cul_skips == 0,   f"prev_vis=0 without frustum GOT MUST NOT skip, got {cul_skips}"
        assert shdo_skips == 0,  f"shadow-only (main_vis=0) MUST NEVER skip, got {shdo_skips}"

        # Static camera (move=0.0 < 0.05) under dense_heavy: mc_near (<=14u) runs 5 Hz (10 skips / 12 frames), returning x0=1!
        static_near_skips = 0
        for f in range(73, 85):
            lib.acnh_perf_on_frame_end(f, 700, 38_000_000)
            lib.acnh_perf_update_live_camera(12.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            lib.mock_set_mcull_ret(0x55)
            c.x[0] = mc_near
            lib.acnh_perf_gate_model_cull(ctypes.byref(c))
            if c.x[0] == 1: static_near_skips += 1
            else: assert c.x[0] == 0x55
        assert static_near_skips == 10, f"mc_near dense_heavy static 5Hz mismatch: {static_near_skips}"

        # Eligibility shields on guaranteed skip frame f=85 (static camera: mc_vis >> 6 = 0x1800 = 6144, (6144 + 85) % 8 == 5 != 0 -> skips!):
        lib.acnh_perf_on_frame_end(85, 700, 38_000_000)
        lib.acnh_perf_update_live_camera(12.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        lib.mock_set_mcull_ret(0x55)
        c.x[0] = mc_vis; lib.acnh_perf_gate_model_cull(ctypes.byref(c)); assert c.x[0] == 1
        wr32(mem, mc_vis + 0x8b0, 1)
        c.x[0] = mc_vis; lib.acnh_perf_gate_model_cull(ctypes.byref(c)); assert c.x[0] == 0x55
        wr32(mem, mc_vis + 0x8b0, 0)
        mem[mc_vis + 0x8f9] = 0x12
        c.x[0] = mc_vis; lib.acnh_perf_gate_model_cull(ctypes.byref(c)); assert c.x[0] == 0x55
        mem[mc_vis + 0x8f9] = 0x02
        wr64(mem, mc_vis + 0x938, 0x70000)
        c.x[0] = mc_vis; lib.acnh_perf_gate_model_cull(ctypes.byref(c)); assert c.x[0] == 0x55
        wr64(mem, mc_vis + 0x938, 0)
        wrf32(mem, xf_v + 0x290, 0.1)
        c.x[0] = mc_vis; lib.acnh_perf_gate_model_cull(ctypes.byref(c)); assert c.x[0] == 0x55
        wrf32(mem, xf_v + 0x290, 0.0)
        mem[xf_v + 0x2c8] = 1
        c.x[0] = mc_vis; lib.acnh_perf_gate_model_cull(ctypes.byref(c)); assert c.x[0] == 0x55
        mem[xf_v + 0x2c8] = 0
        wrf32(mem, xf_v + 0x280, 60.0)
        c.x[0] = mc_vis; lib.acnh_perf_gate_model_cull(ctypes.byref(c)); assert c.x[0] == 0x55
        wrf32(mem, xf_v + 0x280, 0.0)
        lib.acnh_perf_on_frame_end(87, 700, 38_000_000)
        lib.acnh_perf_update_live_camera(14.5, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)  # move=2.5 >= max_cam_mv=2.2
        c.x[0] = mc_vis; lib.acnh_perf_gate_model_cull(ctypes.byref(c)); assert c.x[0] == 0x55
        lib.acnh_perf_update_live_camera(26.5, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)  # cam_cut
        c.x[0] = mc_vis; lib.acnh_perf_gate_model_cull(ctypes.byref(c)); assert c.x[0] == 0x55
        print("[PASS] Test 10: P2/dense_heavy ModelComponent::calcCull (near 10Hz walk/5Hz static, far 3.75Hz gov=3, all shields + cam-cut)")

        # ---- Test 11: Wave 25 Strict Non-Visual Component-Vtable Gating
        lib.mock_reset()
        lib.acnh_perf_init()
        # Test standalone component-vtable gating (draws=500 < 520 Cut B2 prop_dense -> prop_gov=0 baseline; gov=2/3 tested in Test 27):
        lib.mock_enable_actor_stagger(False)
        c = make_cpu()
        for f in range(1, 25):
            lib.acnh_perf_on_frame_end(f, 500, 38_000_000)
        # Camera eye=(0,0,50), at=(0,0,0), nz = 50 - z
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)

        def setup_comp(comp_va, actor_va, xf_va, pid, px, py, pz, state=1, flags=0, post1=0, vel=0.0, dirty=0):
            wr64(mem, comp_va + 0x48, actor_va)
            wr32(mem, actor_va + 0x150, state)
            wr32(mem, actor_va + 0x15c, pid)
            wr32(mem, actor_va + 0x248, flags)
            mem[actor_va + 0x260] = post1
            wr64(mem, actor_va + 0x68, xf_va)
            wrf32(mem, xf_va + 0x278, px)
            wrf32(mem, xf_va + 0x27c, py)
            wrf32(mem, xf_va + 0x280, pz)
            wrf32(mem, xf_va + 0x290, vel)
            mem[xf_va + 0x2c8] = dirty

        comp_fg   = 0x70000; act_cfg = 0x71000; xf_cfg = 0x71400
        comp_dist = 0x70040; act_cdi = 0x71800; xf_cdi = 0x71c00
        comp_back = 0x70080; act_cbk = 0x72000; xf_cbk = 0x72400
        comp_ftr  = 0x700c0; act_ftr = 0x72800; xf_ftr = 0x72c00
        comp_side = 0x70100; act_csd = 0x73000; xf_csd = 0x73400
        # pid=9 (StructureActor), pid=132 (FtrActor)
        setup_comp(comp_fg,   act_cfg, xf_cfg, pid=9,   px=10.0, py=0.0, pz=0.0)   # foreground dist=10, nz=50
        setup_comp(comp_dist, act_cdi, xf_cdi, pid=9,   px=30.0, py=0.0, pz=0.0)   # dist=30 >= 28 (on-screen vx=30 <= 58.5)
        setup_comp(comp_back, act_cbk, xf_cbk, pid=9,   px=0.0,  py=0.0, pz=70.0)  # behind-cam nz=-20 < -12
        setup_comp(comp_ftr,  act_ftr, xf_ftr, pid=132, px=42.0, py=0.0, pz=0.0)   # FtrActor dist=42 >= 40, nz=50
        setup_comp(comp_side, act_csd, xf_csd, pid=9,   px=70.0, py=0.0, pz=0.0)   # side-frustum |vx|=70 > 0.85*50+16=58.5 -> 6 Hz!
        mem[comp_fg + 0xb22] = 0
        mem[comp_dist + 0xb22] = 0

        # 8-frame warmup (f=25..32): MUST NEVER skip!
        for f in range(25, 33):
            lib.acnh_perf_on_frame_end(f, 500, 38_000_000)
            for cv, pc, ph in (
                (comp_fg,   0x01071570, 2),
                (comp_dist, 0x010716b0, 3),
                (comp_back, 0x010716b0, 3),
                (comp_ftr,  0x0102f5f0, 2),
                (comp_side, 0x010716b0, 3),
            ):
                assert not lib.acnh_perf_should_skip_component(ctypes.byref(c), cv, pc, ph), f"Warmup violated f={f}"

        # Measure over 30 frames (LCM of 2, 3, 5 = 30)
        cnt = {k: 0 for k in (
            "xlink_p2_fg", "xlink_p3_fg", "xlink_p3_dist", "xlink_p3_back", "xlink_p3_side",
            "bind_p3_dist", "bind_p3_back", "bind_p3_side",
            "body_p0_fg_idle", "body_p2_dist",
            "ftr_p0_dist", "ftr_p2_back", "wind_p0", "wind_p2", "clock_p2", "clock_p2_b",
            "fld_p0_dist", "fld_p2_a_side", "fld_p2_b_back", "fld_p3_on", "fld_p3_back",
        )}
        for f in range(33, 63):
            lib.acnh_perf_on_frame_end(f, 500, 38_000_000)
            # HARD INVARIANT: ModelComponent, StateMachine, and unknown PCs MUST NEVER skip!
            for never_pc in (0x01044020, 0x01043e50, 0x01055e20, 0x01049990, 0x01234560):
                for ph in range(4):
                    assert not lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_back, never_pc, ph), (
                        f"HARD INVARIANT VIOLATED: skipped {hex(never_pc)} phase {ph}!"
                    )
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_fg,   0x01071570, 2): cnt["xlink_p2_fg"] += 1
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_fg,   0x010716b0, 3): cnt["xlink_p3_fg"] += 1
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_dist, 0x010716b0, 3): cnt["xlink_p3_dist"] += 1
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_back, 0x010716b0, 3): cnt["xlink_p3_back"] += 1
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_side, 0x010716b0, 3): cnt["xlink_p3_side"] += 1
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_dist, 0x0104b9d0, 3): cnt["bind_p3_dist"] += 1
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_back, 0x0104b9d0, 3): cnt["bind_p3_back"] += 1
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_side, 0x0104b9d0, 3): cnt["bind_p3_side"] += 1
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_fg,   0x0102e370, 0): cnt["body_p0_fg_idle"] += 1
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_dist, 0x0102e380, 2): cnt["body_p2_dist"] += 1
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_ftr,  0x015e6010, 0): cnt["ftr_p0_dist"] += 1
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_back, 0x015e6060, 2): cnt["ftr_p2_back"] += 1
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_fg,   0x01032e60, 0): cnt["wind_p0"] += 1
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_fg,   0x01033300, 2): cnt["wind_p2"] += 1
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_fg,   0x0102f5f0, 2): cnt["clock_p2"] += 1
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_ftr,  0x0102fb80, 2): cnt["clock_p2_b"] += 1
            # W25: Field/Critter PCs MUST NEVER skip!
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_dist, 0x01885940, 0): cnt["fld_p0_dist"] += 1
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_side, 0x01885a70, 2): cnt["fld_p2_a_side"] += 1
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_back, 0x018bc180, 2): cnt["fld_p2_b_back"] += 1
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_side, 0x01885b50, 3): cnt["fld_p3_on"] += 1
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_back, 0x01885b50, 3): cnt["fld_p3_back"] += 1
        # Strictly non-visual components: XLink, LocalWind, Clock
        assert cnt["xlink_p2_fg"]     == 24, f"XLink P2 stationary should be 6Hz (24/30): {cnt}"
        assert cnt["xlink_p3_fg"]     == 0,  f"XLink P3 foreground (<28u) must be 30Hz (0/30): {cnt}"
        assert cnt["xlink_p3_dist"]   == 15, f"XLink P3 >=28u should be 15Hz (15/30): {cnt}"
        assert cnt["xlink_p3_back"]   == 27, f"XLink P3 behind-cam should be 3Hz (27/30): {cnt}"
        assert cnt["xlink_p3_side"]   == 27, f"XLink P3 side-frustum should be 3Hz (27/30): {cnt}"
        assert cnt["wind_p0"]         == 20, f"LocalWind P0 should be 10Hz (20/30): {cnt}"
        assert cnt["wind_p2"]         == 20, f"LocalWind P2 should be 10Hz (20/30): {cnt}"
        assert cnt["clock_p2"]        == 24, f"Clock P2 (0x0102f5f0) should be 6Hz (24/30): {cnt}"
        assert cnt["clock_p2_b"]      == 24, f"Clock P2 (0x0102fb80) should be 6Hz (24/30): {cnt}"
        # W24/W25 removed visual/transform/animation PCs: MUST NEVER skip (0/30)!
        for removed_k in (
            "bind_p3_dist", "bind_p3_back", "bind_p3_side",
            "body_p0_fg_idle", "body_p2_dist",
            "ftr_p0_dist", "ftr_p2_back",
            "fld_p0_dist", "fld_p2_a_side", "fld_p2_b_back", "fld_p3_on", "fld_p3_back",
        ):
            assert cnt[removed_k] == 0, f"W25 removed visual/transform PC {removed_k} must be 30Hz (0 skips): {cnt}"
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.comp_skips == sum(cnt.values()) and st.comp_skips > 0

        # Shield checks on guaranteed skip frame f=63 (comp_back >> 6 = 0x1C02; 0x1C02 + 63 % 5 != 0):
        lib.acnh_perf_on_frame_end(63, 500, 38_000_000)
        assert lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_back, 0x01071570, 2)
        # Moving actor (vel != 0) MUST NOT skip XLink P2!
        wrf32(mem, xf_cbk + 0x290, 0.5)
        assert not lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_back, 0x01071570, 2)
        wrf32(mem, xf_cbk + 0x290, 0.0)
        # Protected Player(1), Camera(4, 100), Villager/NPC(6, 126), UI/SCREEN(7), EventFlow(44, 142) MUST NEVER skip!
        for prot_pid in (0, 1, 4, 5, 6, 7, 44, 57, 100, 101, 115, 126, 142, 143, 157, 158):
            wr32(mem, act_cbk + 0x15c, prot_pid)
            assert not lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_back, 0x01071570, 2), (
                f"Protected pid={prot_pid} was not shielded!"
            )
        wr32(mem, act_cbk + 0x15c, 9)
        print("[PASS] Test 11: Wave 25 strict non-visual component-vtable gating (default ON w/ actor_stagger=OFF, 8 safe PCs, all shields)")

        # ---- Test 12: Wave 18 PanoramaEnv (0x01768dc0) & Far/Behind-Camera Cloth (acnh_perf_gate_cloth_instance)
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.mock_enable_legacy_sky_gate()  # explicit opt-in; defaults stay full-rate
        c = make_cpu()
        for f in range(1, 25):
            lib.acnh_perf_on_frame_end(f, 700, 26_000_000)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)

        # 12a. PanoramaEnv (0x01768dc0): recursive (LR=0x01769b00) ALWAYS passes through;
        #      Wave Q5 B3: Flyover/Island caller (LR=0x0174d384) & PanoramaEnv (LR=0x016840b0) BOTH cache!
        pan_dst = 0x74000
        c.x[0] = pan_dst; c.x[1] = 0x75000; c.x[2] = 0x75100; c.x[30] = 0x01769b00
        set_vf32(c, 0, 0.5)
        lib.acnh_perf_gate_panorama_env(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.panorama_env_runs == 0 and st.panorama_env_skips == 0 and lib.mock_get_pan_env_calls() == 1

        # Top-level PanoramaEnv (LR=0x016840b0): 2 distinct dst objects cached independently for 10 frames (3 Hz)
        pan_a, pan_b = 0x74000, 0x74200
        for f in range(25, 36):  # f=25 runs both, f=26..34 skip (9x2=18), f=35 runs both -> 4 runs, 18 skips
            lib.acnh_perf_on_frame_end(f, 700, 26_000_000)
            for d in (pan_a, pan_b):
                c.x[0] = d; c.x[1] = 0x75000; c.x[2] = 0x75100; c.x[30] = 0x016840b0
                set_vf32(c, 0, 0.5)
                lib.acnh_perf_gate_panorama_env(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.panorama_env_runs == 4 and st.panorama_env_skips == 18, (
            f"PanoramaEnv 10f cache mismatch: {st.panorama_env_runs}/{st.panorama_env_skips}"
        )
        # Instant refresh when srcA changes or |t - last_t| >= 0.002!
        lib.acnh_perf_on_frame_end(36, 700, 26_000_000)
        c.x[0] = pan_a; c.x[1] = 0x75200; c.x[2] = 0x75100; c.x[30] = 0x016840b0; set_vf32(c, 0, 0.5)
        lib.acnh_perf_gate_panorama_env(ctypes.byref(c))
        c.x[0] = pan_b; c.x[1] = 0x75000; c.x[2] = 0x75100; c.x[30] = 0x016840b0; set_vf32(c, 0, 0.51)
        lib.acnh_perf_gate_panorama_env(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.panorama_env_runs == 6

        # 12b. Far/Behind-Camera Cloth (acnh_perf_gate_cloth_instance):
        def setup_cloth(setup_va, inst_ptr_va, inst_va, err_va, tsets_va, tset0_va, mats_va, cx, cy, cz):
            wr64(mem, setup_va + 0x18, inst_ptr_va)
            wr64(mem, setup_va + 0x20, err_va)
            wr64(mem, inst_ptr_va, inst_va)
            wr64(mem, inst_va + 0x30, tsets_va)
            wr32(mem, inst_va + 0x38, 1)
            wr64(mem, tsets_va, tset0_va)
            wr64(mem, tset0_va + 0x18, mats_va)
            wr32(mem, tset0_va + 0x20, 1)
            wrf32(mem, mats_va + 0x30, cx)
            wrf32(mem, mats_va + 0x34, cy)
            wrf32(mem, mats_va + 0x38, cz)

        setup_cloth(0x76000, 0x76100, 0x76200, 0x76300, 0x76400, 0x76500, 0x76600, 10.0, 0.0, 0.0)   # foreground (dist=10, nz=50) -> normal 15Hz (cadence 2)
        setup_cloth(0x77000, 0x77100, 0x77200, 0x77300, 0x77400, 0x77500, 0x77600, 95.0, 0.0, 0.0)   # far (dist=95 > 85) -> 5Hz (cadence 6)
        setup_cloth(0x78000, 0x78100, 0x78200, 0x78300, 0x78400, 0x78500, 0x78600, 0.0,  0.0, 65.0)  # behind-cam (nz=-15 < -10) -> 5Hz (cadence 6)

        # Frame 37: first-seen ALWAYS runs for all 3 instances!
        lib.acnh_perf_on_frame_end(37, 700, 26_000_000)
        for s_va in (0x76000, 0x77000, 0x78000):
            c.x[0] = s_va
            lib.acnh_perf_gate_cloth_instance(ctypes.byref(c))
        assert lib.mock_get_cloth_inst_calls() == 3

        # Next 12 frames (38..49): fg runs 6 (cadence 2), far runs 2 (cadence 6), back runs 2 (cadence 6) -> +10 runs total!
        runs_fg = runs_far = runs_back = 0
        for f in range(38, 50):
            lib.acnh_perf_on_frame_end(f, 700, 26_000_000)
            wr32(mem, 0x77300, 0xBEEF)
            b0 = lib.mock_get_cloth_inst_calls()
            c.x[0] = 0x76000; lib.acnh_perf_gate_cloth_instance(ctypes.byref(c))
            runs_fg += lib.mock_get_cloth_inst_calls() - b0
            b1 = lib.mock_get_cloth_inst_calls()
            c.x[0] = 0x77000; lib.acnh_perf_gate_cloth_instance(ctypes.byref(c))
            ran_far = lib.mock_get_cloth_inst_calls() - b1
            runs_far += ran_far
            if ran_far == 0:
                assert rd32(mem, 0x77300) == 0, "Skipped cloth must clear *err_va to 0!"
            b2 = lib.mock_get_cloth_inst_calls()
            c.x[0] = 0x78000; lib.acnh_perf_gate_cloth_instance(ctypes.byref(c))
            runs_back += lib.mock_get_cloth_inst_calls() - b2
        assert runs_fg == 12 and runs_far == 12 and runs_back == 12, (
            f"Leaf eval must never discard unscaled simulation steps: {runs_fg}/{runs_far}/{runs_back}"
        )
        print("[PASS] Test 12: PanoramaEnv cache & unscaled cloth leaf conservation")

        # ---- Test 13: Wave 19 Async Core-0 cur_frame Bump (WAO/SkyEnv Deadlock Regression)
        # Simulates Core 0 bumping s_st.cur_frame from N -> N+1 between Core 1's WorldAoMap::setCenter
        # (fc=N) and WorldAoMap::drawImpl (fc=N+1), followed by SkyEnv-skipped frames (default-ON 15 Hz):
        #   - drawImpl MUST run ONCE on fc=N+1 (updating last_worldao_draw_frame and disarming one-shot),
        #   - drawImpl MUST skip all subsequent SkyEnv-skipped frames (zero leak),
        #   - SkyEnv MUST immediately resume 15 Hz decimation (1 skip of every 2 frames)!
        lib.mock_reset()
        lib.acnh_perf_init()  # Deliberately test DEFAULT config (gate_sky_env_ctrl=true at 15Hz!)
        lib.mock_set_wao_snap(True)
        c = make_cpu()
        wao_obj = 0x28000
        pos_va  = 0x29000
        senv_obj = 0x3d000
        wrf32(mem, pos_va + 0, 10.25)
        wrf32(mem, pos_va + 4, 100.0)
        wrf32(mem, pos_va + 8, 20.25)

        # Warmup (frames 1..10): establish WAO drawn state and static camera + SkyEnv state
        for f in range(1, 11):
            lib.acnh_perf_on_frame_end(f, 900, 38_000_000)
            lib.acnh_perf_update_live_camera(3.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,0)
            c.x[0] = senv_obj
            lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c))
            c.x[0] = wao_obj; c.x[1] = pos_va
            lib.hle_perf_worldao_set_center(ctypes.byref(c))
            c.x[0] = wao_obj
            lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        # Advance through static WAO cooldown (frames 11..483, Wave Q16 A#5 static cadence = 480 -> due at N=484, 484%3==1)
        for f in range(11, 484):
            lib.acnh_perf_on_frame_end(f, 900, 38_000_000)
            lib.acnh_perf_update_live_camera(3.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,0)
        # Cut B1: WorldAoMap warmup bypass lowered 10 -> 2 frames (f=1..2 run, f=3..10 skip -> 2 runs, 8 skips!)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.pressure >= 0.45 and st.worldao_runs == 2 and st.worldao_skips == 8

        # Frame N=484: SkyEnv runs (WAO due: 484 >= 2+480, 484%3==1), then Core 1 calls setCenter at fc=484
        lib.acnh_perf_on_frame_end(484, 900, 38_000_000)
        lib.acnh_perf_update_live_camera(3.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,0)
        senv_runs_before = st.sky_env_runs
        c.x[0] = senv_obj
        lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c))
        c.x[0] = wao_obj; c.x[1] = pos_va
        lib.hle_perf_worldao_set_center(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.sky_env_runs == senv_runs_before + 1

        # ASYNC CORE 0 BUMP: cur_frame advances 484 -> 485 BEFORE Core 1 runs drawImpl!
        lib.acnh_perf_on_frame_end(485, 900, 38_000_000)
        lib.acnh_perf_update_live_camera(3.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,0)
        wao_runs_before  = st.worldao_runs
        wao_skips_before = st.worldao_skips
        c.x[0] = wao_obj
        lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.worldao_runs == wao_runs_before + 1 and st.worldao_skips == wao_skips_before, (
            f"WAO deadlock! drawImpl failed to run once on async fc=N+1: runs={st.worldao_runs}/{wao_runs_before}"
        )

        # Next 15 frames for SkyEnv (485..499): Wave Q10 2 Hz outdoor cadence (485..498 skip, 499 run -> 1 run, 14 skips)!
        # And drawImpl MUST skip every frame (zero leak on SkyEnv-skipped frames)!
        senv_runs_pre  = st.sky_env_runs
        senv_skips_pre = st.sky_env_skips
        wao_runs_post_draw  = st.worldao_runs
        wao_skips_post_draw = st.worldao_skips
        # Frame 485 SkyEnv (already on fc=485): skips (485 - 484 = 1 < 15, worldao_due == false since last_draw=485)
        c.x[0] = senv_obj
        lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c))
        for f in range(486, 500):
            lib.acnh_perf_on_frame_end(f, 900, 38_000_000)
            lib.acnh_perf_update_live_camera(3.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,0)
            r0 = lib.mock_get_skyenv_calls()
            c.x[0] = senv_obj
            lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c))
            if lib.mock_get_skyenv_calls() > r0:
                c.x[0] = wao_obj; c.x[1] = pos_va
                lib.hle_perf_worldao_set_center(ctypes.byref(c))
            c.x[0] = wao_obj
            lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.sky_env_runs - senv_runs_pre == 1 and st.sky_env_skips - senv_skips_pre == 14, (
            f"SkyEnv stuck after async WAO bump! Expected 1 run / 14 skips (2Hz), got {st.sky_env_runs - senv_runs_pre}/{st.sky_env_skips - senv_skips_pre}"
        )
        assert st.worldao_runs == wao_runs_post_draw and st.worldao_skips == wao_skips_post_draw + 14, (
            f"WAO leaked on post-bump frames! runs={st.worldao_runs - wao_runs_post_draw}, skips={st.worldao_skips - wao_skips_post_draw}"
        )

        # Verify tightened same-frame guard (last_worldao_draw_frame == fc && last_sky_env_frame != fc):
        # On next WAO refresh frame f=967 (485 + 480 = 965 -> slot 1: 967%3==1), setCenter + drawImpl run; first SkyEnv runs,
        # second SkyEnv on the SAME frame f=967 MUST skip!
        lib.acnh_perf_on_frame_end(967, 900, 38_000_000)
        lib.acnh_perf_update_live_camera(3.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,0)
        c.x[0] = wao_obj; c.x[1] = pos_va
        lib.hle_perf_worldao_set_center(ctypes.byref(c))
        c.x[0] = wao_obj
        lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        senv_r59 = st.sky_env_runs
        senv_s59 = st.sky_env_skips
        c.x[0] = senv_obj
        lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c))  # 1st call on f=103: runs (last_sky_env_frame != 103)
        lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c))  # 2nd call on f=103: skips (last_sky_env_frame == 103)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.sky_env_runs == senv_r59 + 1 and st.sky_env_skips == senv_s59 + 1, (
            f"Same-frame SkyEnv guard failed: runs={st.sky_env_runs - senv_r59}, skips={st.sky_env_skips - senv_s59}"
        )
        print("[PASS] Test 13: Wave 19/I Async Core-0 cur_frame bump WAO/SkyEnv deadlock fix (1 run on N+1, 0 leaks, default-ON 6Hz SkyEnv)")

        # ---- Test 14: Wave 20 ModelComponent::syncTransform (0x01044d00)
        # Verifies: 8-frame per-mc warmup, Tier 1 static skip (both animMgr==0 and idle animMgr!=0
        # with Path-3 dirty-bit clear), animated/callback/dirty-bit/moved-transform/custom-vtable
        # pass-throughs, Tier 2 behind-camera animated 6 Hz decimation, and camera-cut cache reset!
        lib.mock_reset()
        lib.acnh_perf_init()
        c = make_cpu()
        ctypes.memset(mem_ptr + 0x80000, 0, 0x20000)

        # Standard TransformComponent vtable at 0x80000; custom subclass vtable at 0x80400
        xf_vtbl_std = 0x80000
        wr64(mem, xf_vtbl_std + 0x188, 0x0102e580)
        wr64(mem, xf_vtbl_std + 0x190, 0x010262f0)
        xf_vtbl_custom = 0x80400
        wr64(mem, xf_vtbl_custom + 0x188, 0x0102e580)
        wr64(mem, xf_vtbl_custom + 0x190, 0x01029999)

        def setup_msync(mc, xf, model, anim_mgr, px, py, pz, vtbl=xf_vtbl_std, skl=0, mat=0, vis=0, pnd=0, cb=0):
            wr64(mem, mc + 0x8a8, model)
            wr64(mem, xf + 0x00, vtbl)
            wrf32(mem, xf + 0x278, px); wrf32(mem, xf + 0x27c, py); wrf32(mem, xf + 0x280, pz)
            wrf32(mem, xf + 0x2a0, 1.0); wrf32(mem, xf + 0x2a4, 1.0); wrf32(mem, xf + 0x2a8, 1.0)
            for off in range(0x2b0, 0x2c8, 4):
                wr32(mem, xf + off, 0)
            wr64(mem, model + 0x50, anim_mgr)
            wr64(mem, model + 0x58, cb)
            wrf32(mem, model + 0x274, 1.0); wrf32(mem, model + 0x278, 1.0); wrf32(mem, model + 0x27c, 1.0)
            mem[model + 0x280] = 0
            if anim_mgr:
                wr32(mem, anim_mgr + 0x80, skl)
                wr32(mem, anim_mgr + 0x48, mat)
                wr32(mem, anim_mgr + 0xb0, vis)
                mem[anim_mgr + 0xed] = pnd

        mc_stat0 = 0x81000; xf_stat0 = 0x82000; mdl_stat0 = 0x83000  # static, animMgr == NULL (foreground!)
        mc_stat1 = 0x84000; xf_stat1 = 0x85000; mdl_stat1 = 0x86000; anim_idle = 0x86800  # static, idle animMgr != NULL
        mc_anim_fg = 0x87000; xf_anim_fg = 0x88000; mdl_anim_fg = 0x89000; anim_fg = 0x89800  # foreground animated
        mc_anim_bk = 0x8a000; xf_anim_bk = 0x8b000; mdl_anim_bk = 0x8c000; anim_bk = 0x8c800  # behind-cam animated
        mc_cust = 0x8d000; xf_cust = 0x8e000; mdl_cust = 0x8f000  # custom TransformComponent vtable

        setup_msync(mc_stat0,   xf_stat0,   mdl_stat0,   0,         5.0,  0.0,   0.0)
        setup_msync(mc_stat1,   xf_stat1,   mdl_stat1,   anim_idle, 10.0, 0.0,   0.0, skl=0, mat=0, vis=0, pnd=0)
        setup_msync(mc_anim_fg, xf_anim_fg, mdl_anim_fg, anim_fg,   5.0,  0.0,   0.0, skl=1)
        setup_msync(mc_anim_bk, xf_anim_bk, mdl_anim_bk, anim_bk,   0.0,  0.0,  65.0, skl=1)  # nz = -15, dist_at = 65
        setup_msync(mc_cust,    xf_cust,    mdl_cust,    0,         5.0,  0.0,   0.0, vtbl=xf_vtbl_custom)

        # Warm up scene (frames 1..11 -> warmup_remaining == 0 on f=11)
        # Camera at eye=(0,20,50) looking at (0,0,0), view_r2=(0,0,1,-50) -> nz = -(z - 50) = 50 - z
        for f in range(1, 12):
            lib.acnh_perf_on_frame_end(f, 500, 32_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0,
                                             1,0,0,0, 0,1,0,0, 0,0,1,-50.0)

        # Per-mc 8-frame warmup (frames 12..19): EVERY call MUST run orig!
        for f in range(12, 20):
            lib.acnh_perf_on_frame_end(f, 500, 32_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0,
                                             1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            for mc, xf in ((mc_stat0, xf_stat0), (mc_stat1, xf_stat1),
                           (mc_anim_fg, xf_anim_fg), (mc_anim_bk, xf_anim_bk), (mc_cust, xf_cust)):
                c.x[0] = mc; c.x[1] = xf
                lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_msync_calls() == 8 * 5, f"8-frame warmup violated: {lib.mock_get_msync_calls()}"
        assert (mem[mdl_stat1 + 0x280] & 1) == 0, "Post-orig Path-3 dirty bit clear failed for idle animMgr!"

        # Frame 20 (age == 8):
        #   - mc_stat0 & mc_stat1: Tier 1 SKIP (even in foreground!)
        #   - mc_anim_fg: animated foreground -> MUST run!
        #   - mc_cust: custom vtable -> MUST run!
        lib.acnh_perf_on_frame_end(20, 500, 32_000_000)
        b = lib.mock_get_msync_calls()
        c.x[0] = mc_stat0; c.x[1] = xf_stat0; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_msync_calls() == b, "Tier 1 failed to skip static model (animMgr==0)!"
        c.x[0] = mc_stat1; c.x[1] = xf_stat1; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_msync_calls() == b, "Tier 1 failed to skip static model (idle animMgr!=0)!"
        c.x[0] = mc_anim_fg; c.x[1] = xf_anim_fg; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_msync_calls() == b + 1, "Animated foreground model (skl>0) MUST pass through!"
        c.x[0] = mc_cust; c.x[1] = xf_cust; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_msync_calls() == b + 2, "Custom TransformComponent subclass MUST pass through!"

        # Test all animated/callback/dirty-bit/moved-transform pass-through triggers on mc_stat1:
        # 1) External dirty bit set on model+0x280 -> MUST run, then clear -> next call skips!
        mem[mdl_stat1 + 0x280] |= 1
        b = lib.mock_get_msync_calls()
        c.x[0] = mc_stat1; c.x[1] = xf_stat1; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_msync_calls() == b + 1, "Dirty bit 0 MUST pass through!"
        c.x[0] = mc_stat1; c.x[1] = xf_stat1; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_msync_calls() == b + 1, "After dirty run cleared bit 0, static model should skip again!"

        # 2) Moved position -> MUST run!
        wrf32(mem, xf_stat1 + 0x278, 10.5)
        b = lib.mock_get_msync_calls()
        c.x[0] = mc_stat1; c.x[1] = xf_stat1; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_msync_calls() == b + 1, "Moved position MUST pass through!"
        # Next call at rest -> skips!
        c.x[0] = mc_stat1; c.x[1] = xf_stat1; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_msync_calls() == b + 1

        # 3) Changed rotation -> MUST run!
        wrf32(mem, xf_stat1 + 0x2b0, 1.25)
        b = lib.mock_get_msync_calls()
        c.x[0] = mc_stat1; c.x[1] = xf_stat1; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_msync_calls() == b + 1, "Changed rotation MUST pass through!"

        # 4) Changed scale -> MUST run!
        wrf32(mem, xf_stat1 + 0x2a0, 1.5)
        b = lib.mock_get_msync_calls()
        c.x[0] = mc_stat1; c.x[1] = xf_stat1; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_msync_calls() == b + 1, "Changed scale MUST pass through!"

        # 5) Material / vis / pending anims & callback -> MUST run!
        wr32(mem, anim_idle + 0x48, 1)
        b = lib.mock_get_msync_calls()
        c.x[0] = mc_stat1; c.x[1] = xf_stat1; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_msync_calls() == b + 1, "Active mat anim MUST pass through!"
        wr32(mem, anim_idle + 0x48, 0); wr32(mem, anim_idle + 0xb0, 1)
        c.x[0] = mc_stat1; c.x[1] = xf_stat1; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_msync_calls() == b + 2, "Active vis anim MUST pass through!"
        wr32(mem, anim_idle + 0xb0, 0); mem[anim_idle + 0xed] = 1
        c.x[0] = mc_stat1; c.x[1] = xf_stat1; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_msync_calls() == b + 3, "Pending anim MUST pass through!"
        mem[anim_idle + 0xed] = 0; wr64(mem, mdl_stat1 + 0x58, 0x01234560)
        c.x[0] = mc_stat1; c.x[1] = xf_stat1; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_msync_calls() == b + 4, "Non-null callback MUST pass through!"
        wr64(mem, mdl_stat1 + 0x58, 0)

        # 6a) Safe default Tier 2: shields ANY model with shadow_vis==1 (0x400) or main_vis==1 (0x200) -> 0 shadow flicker!
        wr32(mem, mc_anim_bk + 0x8f8, 0x400)  # shadow_vis == 1 (casts shadow into cascade)
        bk_shd_runs = 0
        for f in range(21, 26):
            lib.acnh_perf_on_frame_end(f, 500, 32_000_000)
            b = lib.mock_get_msync_calls()
            c.x[0] = mc_anim_bk; c.x[1] = xf_anim_bk
            lib.hle_perf_model_sync_transform(ctypes.byref(c))
            bk_shd_runs += lib.mock_get_msync_calls() - b
        assert bk_shd_runs == 5, f"Tier 2 must NEVER skip shadow-casting behind-cam models (5/5), got {bk_shd_runs}"
        wr32(mem, mc_anim_bk + 0x8f8, 0x200)  # main_vis == 1 (visible)
        b = lib.mock_get_msync_calls()
        c.x[0] = mc_anim_bk; c.x[1] = xf_anim_bk
        lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_msync_calls() == b + 1, "Tier 2 must NEVER skip main-visible models!"
        wr32(mem, mc_anim_bk + 0x8f8, 0)      # neither main-visible nor shadow-visible -> Tier 2 active BY DEFAULT!
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.msync_t2_skips == 0, f"Expected 0 Tier-2 skips while vis/shadow bits were set, got {st.msync_t2_skips}"

        # 6b) Default-ON Tier 2 off-camera invisible animated model (nz=-15 < -12, dist_at=65 >= 35, vis==0) over 10 frames -> 2 runs (6 Hz = 1/5)!
        bk_runs = 0
        for f in range(26, 36):
            lib.acnh_perf_on_frame_end(f, 500, 32_000_000)
            b = lib.mock_get_msync_calls()
            c.x[0] = mc_anim_bk; c.x[1] = xf_anim_bk
            lib.hle_perf_model_sync_transform(ctypes.byref(c))
            bk_runs += lib.mock_get_msync_calls() - b
        assert bk_runs == 1, f"Tier 2 behind-camera invisible animated model on dense Island must run 3Hz (1/10), got {bk_runs}"
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.msync_t2_skips == 9
        # Explicit disable still forces 5/5 full-rate:
        lib.mock_enable_model_sync_t2(False)
        bk_off_runs = 0
        for f in range(36, 41):
            lib.acnh_perf_on_frame_end(f, 500, 32_000_000)
            b = lib.mock_get_msync_calls()
            c.x[0] = mc_anim_bk; c.x[1] = xf_anim_bk
            lib.hle_perf_model_sync_transform(ctypes.byref(c))
            bk_off_runs += lib.mock_get_msync_calls() - b
        assert bk_off_runs == 5
        lib.mock_enable_model_sync_t2(True), f"Expected 8 Tier-2 skips, got {st.msync_t2_skips}"

        # 7) Wave 21 Bug 1A: asys::ModelCalcCallback (cb != 0!) static idle (0x0415a640) + Tier-2 animated (0x0415a4a0 / 0x040225f0)
        cb_static = 0x95000
        ctypes.memset(mem_ptr + cb_static, 0, 0x200)
        wr64(mem, cb_static + 0x00,  0x0415a640)  # static ModelCalcCallback vtbl
        wr64(mem, cb_static + 0x18,  0x0415a510)  # idle base handler
        mem[cb_static + 0x171] = 0
        mem[cb_static + 0x172] = 0
        wr32(mem, cb_static + 0x174, 1)           # nonzero counter -> MUST be cleared to 0 on Tier-1 skip!
        for k in range(5):
            mem[cb_static + 0x178 + k] = 0
        wr64(mem, mdl_stat1 + 0x58, cb_static)
        # First ensure clean dirty bit & matching state (already clean from prior test)
        mem[mdl_stat1 + 0x280] = 0
        b = lib.mock_get_msync_calls()
        c.x[0] = mc_stat1; c.x[1] = xf_stat1
        lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_msync_calls() == b, "Wave 21 Bug 1A: idle ModelCalcCallback (0x0415a640) MUST Tier-1 skip!"
        assert rd32(mem, cb_static + 0x174) == 0, "Tier-1 skip MUST clear [cb+0x174] to 0!"
        # Active callback slot (m[cb+0x178+2]=1, handler != 0x0415a510) MUST NOT Tier-1 skip!
        mem[cb_static + 0x178 + 2] = 1
        wr64(mem, cb_static + 0xb8 + 2 * 0x20, 0x04999990)
        c.x[0] = mc_stat1; c.x[1] = xf_stat1
        lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_msync_calls() == b + 1, "Active callback slot MUST NOT Tier-1 skip!"
        # Idle callback slot with default handler 0x0415a510 DOES Tier-1 skip!
        wr64(mem, cb_static + 0xb8 + 2 * 0x20, 0x0415a510)
        c.x[0] = mc_stat1; c.x[1] = xf_stat1
        lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_msync_calls() == b + 1, "Default handler slot (0x0415a510) MUST Tier-1 skip!"
        # Animated callback vtable (0x0415a4a0 / 0x040225f0): NOT Tier-1 skipped in foreground, YES Tier-2 behind-cam!
        cb_anim = 0x95400
        wr64(mem, cb_anim + 0x00, 0x0415a4a0)
        wr64(mem, mdl_stat1 + 0x58, cb_anim)
        c.x[0] = mc_stat1; c.x[1] = xf_stat1
        lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_msync_calls() == b + 2, "Animated callback vtbl (0x0415a4a0) MUST NOT Tier-1 skip in foreground!"
        wr64(mem, mdl_anim_bk + 0x58, cb_anim)
        bk_cb_runs = 0
        for f in range(31, 41):
            lib.acnh_perf_on_frame_end(f, 500, 32_000_000)
            b2 = lib.mock_get_msync_calls()
            c.x[0] = mc_anim_bk; c.x[1] = xf_anim_bk
            lib.hle_perf_model_sync_transform(ctypes.byref(c))
            bk_cb_runs += lib.mock_get_msync_calls() - b2
        assert bk_cb_runs == 1, f"Behind-cam model with animated cb (0x0415a4a0) on dense Island must Tier-2 skip 3Hz (1/10), got {bk_cb_runs}"
        wr64(mem, mdl_stat1 + 0x58, 0)
        wr64(mem, mdl_anim_bk + 0x58, 0)

        # 8) Wave 21 Bug 1B: vfn_188 == 0x01025a10 (Euler thunk) + Universal Subclass (vfn_188 == 0x01555550)!
        xf_vtbl_thunk = 0x80500
        wr64(mem, xf_vtbl_thunk + 0x188, 0x01025a10)
        wr64(mem, xf_vtbl_thunk + 0x190, 0x010262f0)
        xf_vtbl_sub = 0x80600
        wr64(mem, xf_vtbl_sub + 0x188, 0x01555550)
        wr64(mem, xf_vtbl_sub + 0x190, 0x010262f0)

        mc_thk = 0x96000; xf_thk = 0x96900; mdl_thk = 0x97000
        mc_sub = 0x98000; xf_sub = 0x98900; mdl_sub = 0x99000
        setup_msync(mc_thk, xf_thk, mdl_thk, 0, 5.0, 0.0, 0.0, vtbl=xf_vtbl_thunk, cb=cb_static)
        setup_msync(mc_sub, xf_sub, mdl_sub, 0, 8.0, 0.0, 0.0, vtbl=xf_vtbl_sub,   cb=cb_static)
        c.sp = 0x180000
        # 8-frame warmup (f=41..48)
        for f in range(41, 49):
            lib.acnh_perf_on_frame_end(f, 500, 32_000_000)
            c.x[0] = mc_thk; c.x[1] = xf_thk; lib.hle_perf_model_sync_transform(ctypes.byref(c))
            c.x[0] = mc_sub; c.x[1] = xf_sub; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        # Frame 49 (warmed up):
        lib.acnh_perf_on_frame_end(49, 500, 32_000_000)
        # 8a) 0x01025a10 Euler thunk -> zero-call Tier-1 skip!
        b_orig = lib.mock_get_msync_calls()
        wr32(mem, cb_static + 0x174, 3)
        c.x[0] = mc_thk; c.x[1] = xf_thk; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_msync_calls() == b_orig, "vfn_188 == 0x01025a10 must hit zero-call Euler Tier-1 skip!"
        assert rd32(mem, cb_static + 0x174) == 0
        # 8b) Universal subclass (0x01555550) UNCHANGED -> calls vfn_188 once, skips 0x02ab7c50, restores sp!
        vfn_before = lib.mock_get_sub_vfn188_calls()
        mtx_before = lib.mock_get_calc_mtx_calls()
        wr32(mem, cb_static + 0x174, 5)
        c.x[0] = mc_sub; c.x[1] = xf_sub; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert c.sp == 0x180000, f"Subclass skip corrupted guest SP: {hex(c.sp)}"
        assert lib.mock_get_sub_vfn188_calls() == vfn_before + 1, "Subclass path must call vfn_188 once!"
        assert lib.mock_get_calc_mtx_calls() == mtx_before, "Unchanged subclass MUST skip 0x02ab7c50!"
        assert lib.mock_get_msync_calls() == b_orig, "Unchanged subclass MUST NOT call orig!"
        assert rd32(mem, cb_static + 0x174) == 0, "Subclass Tier-1 skip MUST clear [cb+0x174]!"
        # 8c) Universal subclass CHANGED pos -> calls vfn_188 ONCE, copies 48B+12B, calls 0x02ab7c50(model, 7) directly!
        wrf32(mem, xf_sub + 0x278, 12.5)
        vfn_before = lib.mock_get_sub_vfn188_calls()
        mtx_before = lib.mock_get_calc_mtx_calls()
        lib.mock_clear_guest_calls()
        c.x[0] = mc_sub; c.x[1] = xf_sub; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert c.sp == 0x180000, f"Subclass miss corrupted guest SP: {hex(c.sp)}"
        assert lib.mock_get_sub_vfn188_calls() == vfn_before + 1, "Subclass miss must call vfn_188 EXACTLY ONCE!"
        assert lib.mock_get_calc_mtx_calls() == mtx_before + 1, "Subclass miss must call hle_game_02ab7c60 directly!"
        assert lib.mock_get_msync_calls() == b_orig, "Subclass miss must NOT call orig (would call vfn_188 twice)!"
        assert lib.mock_get_guest_call_count() == 1, "Wave H: subclass miss must NOT use guest_call for 0x02ab7c50/60!"
        assert lib.mock_get_calc_mtx_last_x0() == mdl_sub and lib.mock_get_calc_mtx_last_x1() == 7
        assert math.isclose(struct.unpack_from("<f", mem, mdl_sub + 0x244)[0], 12.5), "Updated pos not copied to model+0x244!"
        # Subsequent call at rest -> skips again!
        mtx_before = lib.mock_get_calc_mtx_calls()
        c.x[0] = mc_sub; c.x[1] = xf_sub; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_calc_mtx_calls() == mtx_before, "Subclass at rest after update must skip again!"

        # 9) Camera cut (> 5u jump) resets msync_cache & forces pass-through during cooldown + fresh 8f warmup!
        lib.acnh_perf_on_frame_end(50, 500, 32_000_000)
        lib.acnh_perf_update_live_camera(30.0, 20.0, 50.0, 30.0, 0.0, 0.0,
                                         1,0,0,-30.0, 0,1,0,0, 0,0,1,-50.0)
        b = lib.mock_get_msync_calls()
        c.x[0] = mc_stat0; c.x[1] = xf_stat0
        lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_msync_calls() == b + 1, "Camera cut MUST run full orig!"

        # 10) Widened Tier-2 invisible off-camera radius (>= 18u instead of >= 35u; < 18u stays 30 Hz!)
        # Camera at eye=(0, 0, 5), at=(0, 0, 0), nz = 5 - z:
        #   - z=20 (nz=-15 < -12, dist=20 >= 18): Tier-2 6 Hz (2/10 runs) when main_vis==0 && shadow_vis==0!
        #   - z=17.5 (nz=-12.5 < -12, dist=17.5 < 18): stays 30 Hz (5/5 runs)!
        lib.acnh_perf_notify_scene_change()
        mc_t2_20 = 0x9a000; xf_t2_20 = 0x9a900; mdl_t2_20 = 0x9b000; anim_t2_20 = 0x9b800
        mc_t2_17 = 0x9c000; xf_t2_17 = 0x9c900; mdl_t2_17 = 0x9d000; anim_t2_17 = 0x9d800
        setup_msync(mc_t2_20, xf_t2_20, mdl_t2_20, anim_t2_20, 0.0, 0.0, 20.0, skl=1)
        setup_msync(mc_t2_17, xf_t2_17, mdl_t2_17, anim_t2_17, 0.0, 0.0, 17.5, skl=1)
        wr32(mem, mc_t2_20 + 0x8f8, 0)
        wr32(mem, mc_t2_17 + 0x8f8, 0)
        for f in range(1, 20):
            lib.acnh_perf_on_frame_end(f, 450, 35_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 5.0, 0.0, 0.0, 0.0,
                                             1,0,0,0, 0,1,0,0, 0,0,1,-5.0)
        for f in range(20, 28):
            lib.acnh_perf_on_frame_end(f, 450, 35_000_000)
            c.x[0] = mc_t2_20; c.x[1] = xf_t2_20; lib.hle_perf_model_sync_transform(ctypes.byref(c))
            c.x[0] = mc_t2_17; c.x[1] = xf_t2_17; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        r_20 = r_17 = 0
        for f in range(28, 38):
            lib.acnh_perf_on_frame_end(f, 450, 35_000_000)
            b = lib.mock_get_msync_calls()
            c.x[0] = mc_t2_20; c.x[1] = xf_t2_20; lib.hle_perf_model_sync_transform(ctypes.byref(c))
            r_20 += lib.mock_get_msync_calls() - b
            b = lib.mock_get_msync_calls()
            c.x[0] = mc_t2_17; c.x[1] = xf_t2_17; lib.hle_perf_model_sync_transform(ctypes.byref(c))
            r_17 += lib.mock_get_msync_calls() - b
        assert r_20 == 2, f"Tier-2 invisible off-cam at dist=20u (>=18u) must run 6Hz (2/10), got {r_20}"
        assert r_17 == 10, f"Tier-2 off-cam at dist=17.5u (<18u) must stay 30Hz (10/10), got {r_17}"
        print("[PASS] Test 14: Wave 21 fixed ModelComponent::syncTransform (cb vtbls, Euler thunk, universal subclass, Tier 1/2 >=18u)")

        # ---- Test 15: Safe Default-ON Phive Cloth Manager (0x02f5fb80):
        # Foreground Player (dist=5u) & close talking NPC (dist=16u <= 16u) stay 100% 30 Hz;
        # distant on-screen (>16u) runs 15 Hz (<= 1/15s);
        # off-camera (<=55u) runs 10 Hz (<= 1/10s);
        # very far off-camera (>55u) runs 6 Hz (<= 1/6s) with 100% conserved pending_dt!
        lib.mock_reset()
        lib.acnh_perf_init()  # Deliberately test DEFAULT config (gate_phive_cloth=true)!
        c = make_cpu()
        ctypes.memset(mem_ptr + 0x90000, 0, 0x10000)

        # Nested leaf cloth setup to verify ZERO double-skip when 0x02f5fb80 runs!
        setup_cloth(0x90000, 0x90100, 0x90200, 0x90300, 0x90400, 0x90500, 0x90600, 0.0, 0.0, 65.0)
        lib.mock_set_pcloth_nested(0x90000, 0x90800)

        pcloth_fg   = 0x91000; pmdl_fg   = 0x91400  # foreground player: (5,0,0), dist=5 <= 16 -> 100% 30 Hz!
        pcloth_npc  = 0x91800; pmdl_npc  = 0x91c00  # close talking NPC: (16,0,0), dist=16 <= 16 -> 100% 30 Hz!
        pcloth_back = 0x92000; pmdl_back = 0x92400  # very far behind-cam: (0,0,65), nz=-15, dist=65 > 55 -> 6 Hz conserved dt!
        pcloth_far  = 0x93000; pmdl_far  = 0x93400  # distant on-screen NPC: (20,0,0), dist=20 > 16 -> 15 Hz conserved dt!
        pcloth_side = 0x93800; pmdl_side = 0x93c00  # off-cam <=55u: (45,0,20), nz=30, vx=45>41.5, dist=49.2 <= 55 -> 10 Hz!
        wrf32(mem, pmdl_fg   + 0x244, 5.0);  wrf32(mem, pmdl_fg   + 0x254, 0.0); wrf32(mem, pmdl_fg   + 0x264, 0.0)
        wrf32(mem, pmdl_npc  + 0x244, 16.0); wrf32(mem, pmdl_npc  + 0x254, 0.0); wrf32(mem, pmdl_npc  + 0x264, 0.0)
        wrf32(mem, pmdl_back + 0x244, 0.0);  wrf32(mem, pmdl_back + 0x254, 0.0); wrf32(mem, pmdl_back + 0x264, 65.0)
        wrf32(mem, pmdl_far  + 0x244, 20.0); wrf32(mem, pmdl_far  + 0x254, 0.0); wrf32(mem, pmdl_far  + 0x264, 0.0)
        wrf32(mem, pmdl_side + 0x244, 45.0); wrf32(mem, pmdl_side + 0x254, 0.0); wrf32(mem, pmdl_side + 0x264, 20.0)

        # Scene warmup (frames 1..11) + build pressure >= 0.45
        for f in range(1, 12):
            lib.acnh_perf_on_frame_end(f, 450, 35_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0,
                                             1,0,0,0, 0,1,0,0, 0,0,1,-50.0)

        # Per-cloth 4-frame first-seen warmup (frames 12..15): ALL 5 MUST run unthrottled with original dt!
        dt_base = 1.0 / 30.0
        for f in range(12, 16):
            lib.acnh_perf_on_frame_end(f, 450, 35_000_000)
            for cl, md in ((pcloth_fg, pmdl_fg), (pcloth_npc, pmdl_npc),
                           (pcloth_back, pmdl_back), (pcloth_far, pmdl_far), (pcloth_side, pmdl_side)):
                c.x[0] = cl; c.x[1] = md; set_vf32(c, 0, dt_base)
                lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
                assert abs(lib.mock_get_pcloth_last_dt() - dt_base) < 1e-6, "Warmup dt must not be scaled!"
        assert lib.mock_get_pcloth_calls() == 20
        # Verify nested leaf cloth_instance and havok_cloth ran on EVERY single phive_cloth run (zero double-skip)!
        assert lib.mock_get_cloth_inst_calls() == 20
        assert lib.mock_get_cloth_calls() == 20

        # Measure over 30 frames (LCM of 2, 3, 5 = 30):
        #   - fg, npc, AND far (all on-screen!): 30 Hz (30/30, dt == 1/30 s) — NEVER throttle visible Verlet cloth!
        #   - side (off-cam <=55u): 10 Hz (10/30, dt <= 1/10 s)
        #   - back (very far off-cam >55u): 6 Hz (6/30, dt <= 1/6 s)
        fg_r = npc_r = bk_r = far_r = side_r = 0
        bk_time = far_time = side_time = 0.0
        leaf_inst_pre = lib.mock_get_cloth_inst_calls()
        leaf_sim_pre = lib.mock_get_cloth_calls()
        for f in range(16, 46):
            lib.acnh_perf_on_frame_end(f, 450, 35_000_000)
            for cl, md, kind in ((pcloth_fg, pmdl_fg, "fg"),
                                 (pcloth_npc, pmdl_npc, "npc"),
                                 (pcloth_back, pmdl_back, "back"),
                                 (pcloth_far, pmdl_far, "far"),
                                 (pcloth_side, pmdl_side, "side")):
                b = lib.mock_get_pcloth_calls()
                c.x[0] = cl; c.x[1] = md; set_vf32(c, 0, dt_base)
                lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
                if lib.mock_get_pcloth_calls() > b:
                    got = lib.mock_get_pcloth_last_dt()
                    if kind == "fg":
                        fg_r += 1
                        assert abs(got - dt_base) < 1e-6
                    elif kind == "npc":
                        npc_r += 1
                        assert abs(got - dt_base) < 1e-6
                    elif kind == "far":
                        far_r += 1
                        far_time += got
                        assert abs(got - dt_base) < 1e-6
                    elif kind == "side":
                        side_r += 1
                        side_time += got
                        assert got <= 1.0 / 10.0 + 1e-5
                    else:
                        bk_r += 1
                        bk_time += got
                        assert got <= 1.0 / 6.0 + 1e-5
        assert fg_r == 30 and npc_r == 30, f"Foreground Player / close talking NPC decimated: {fg_r}/{npc_r}"
        assert far_r == 30, f"On-screen cloth (>16u) MUST stay 30 Hz (30/30) to avoid Verlet detachment, got {far_r}"
        assert side_r == 10, f"Off-cam (<=55u) cloth expected 10 Hz (10/30), got {side_r}"
        assert bk_r == 6, f"Very far off-cam (>55u) cloth expected 6 Hz (6/30), got {bk_r}"
        assert lib.mock_get_cloth_inst_calls() - leaf_inst_pre == 106, "Leaf eval double-skipped!"
        assert lib.mock_get_cloth_calls() - leaf_sim_pre == 106, "Leaf simulate double-skipped!"
        # Camera/visibility transition into view MUST wake with single-frame dt_base (1/30s)
        # so Havok Verlet cloth never takes a multi-frame dt^2 collapse impulse on frustum entry!
        wrf32(mem, pmdl_back + 0x264, 0.0)
        wrf32(mem, pmdl_far + 0x244, 10.0)
        wrf32(mem, pmdl_side + 0x244, 10.0); wrf32(mem, pmdl_side + 0x264, 0.0)
        lib.acnh_perf_on_frame_end(46, 450, 35_000_000)
        for cl_w, md_w, lbl_w in ((pcloth_back, pmdl_back, "back"), (pcloth_far, pmdl_far, "far"), (pcloth_side, pmdl_side, "side")):
            b_w = lib.mock_get_pcloth_calls()
            c.x[0] = cl_w; c.x[1] = md_w; set_vf32(c, 0, dt_base)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
            assert lib.mock_get_pcloth_calls() == b_w + 1, f"{lbl_w} failed to wake on frustum entry!"
            assert abs(lib.mock_get_pcloth_last_dt() - dt_base) < 1e-6, (
                f"{lbl_w} wake dt must stay single-frame 1/30s (no Verlet dt^2 spike), got {lib.mock_get_pcloth_last_dt()}"
            )

        # Teleport settle calls in one frame must all execute at original dt once visible.
        b = lib.mock_get_pcloth_calls()
        for step in range(10):
            c.x[0] = pcloth_back; c.x[1] = pmdl_back; set_vf32(c, 0, dt_base)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
            assert abs(lib.mock_get_pcloth_last_dt() - dt_base) < 1e-6
        assert lib.mock_get_pcloth_calls() - b == 10
        print("[PASS] Test 15: default-ON Phive cloth (all on-screen 30Hz, 10Hz off-cam <=55u, 6Hz >55u off-cam, clean 1/30s wake dt)")

        # ---- Test 16: Wave 20 SoundMgr::calc (0x02055e70) + Distant Rig Skeleton Stagger
        lib.mock_reset()
        lib.acnh_perf_init()
        c = make_cpu()
        snd_mgr = 0x10000
        snd_ctx = 0x05000
        wr32(mem, snd_mgr + 0x1a96d4, 0)
        wr32(mem, snd_mgr + 0x1a96d8, 0)
        mem[snd_mgr + 0x215eb] = 0
        mem[snd_ctx + 0] = 1
        mem[snd_ctx + 1] = 1

        # Warm up + build pressure >= 0.45 (38 ms frames); at f=19 gov is still < 3 so SoundUpdate stays 30 Hz!
        for f in range(1, 20):
            lib.acnh_perf_on_frame_end(f, 500, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0,
                                             1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.warmup_remaining == 0 and st.pressure >= 0.45
        assert lib.acnh_perf_cpu_gov_level() < 3

        # Below gov == 3: even with Wave Q16 default gate_sound_update=true, SoundUpdate MUST stay 100% 30 Hz!
        for f in range(20, 24):
            lib.acnh_perf_on_frame_end(f, 500, 38_000_000)
            c.x[0] = snd_mgr; c.x[1] = snd_ctx
            lib.hle_perf_sound_mgr_calc(ctypes.byref(c))
            assert rd32(mem, snd_mgr + 0x1a96d8) == 0
        assert lib.mock_get_sound_mgr_flags() == 0, "Below gov==3 SoundUpdate must stay 30 Hz!"

        # Ramp dense outdoor Island to gov == 3 (frames 24..43)
        for f in range(24, 44):
            lib.acnh_perf_on_frame_end(f, 500, 38_000_000)
        assert lib.acnh_perf_cpu_gov_level() == 3

        # Wave Q16 B#10 default ON at gov==3 dense outdoor Island: Frames 44..53 (5 even, 5 odd): 5/10 odd-frame skips!
        prev_calls = lib.mock_get_sound_mgr_calls()
        for f in range(44, 54):
            lib.acnh_perf_on_frame_end(f, 500, 38_000_000)
            c.x[0] = snd_mgr; c.x[1] = snd_ctx
            lib.hle_perf_sound_mgr_calc(ctypes.byref(c))
            assert rd32(mem, snd_mgr + 0x1a96d8) == 0, "orig_sound_mgr must clear +0x1a96d8!"
        assert lib.mock_get_sound_mgr_calls() - prev_calls == 10, "SoundMgr::calc must ALWAYS call orig!"
        assert lib.mock_get_sound_mgr_flags() == 5,  f"Expected 5 odd-frame skip flags, got {lib.mock_get_sound_mgr_flags()}"
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.sound_update_skips == 5

        # Rollback gate_sound_update=0 disables skips immediately!
        lib.acnh_perf_apply_cfg_buf(b"gate_sound_update=0\n")
        lib.acnh_perf_on_frame_end(55, 500, 38_000_000)
        c.x[0] = snd_mgr; c.x[1] = snd_ctx; lib.hle_perf_sound_mgr_calc(ctypes.byref(c))
        assert lib.mock_get_sound_mgr_flags() == 5, "gate_sound_update=0 rollback failed!"
        lib.acnh_perf_apply_cfg_buf(b"gate_sound_update=1\n")

        # Verify every single guest safety guard blocks setting +0x1a96d8 on odd frame 55:
        prev_fl = lib.mock_get_sound_mgr_flags()
        # Guard 1: [+0x1a96d4] != 0
        wr32(mem, snd_mgr + 0x1a96d4, 1)
        c.x[0] = snd_mgr; c.x[1] = snd_ctx; lib.hle_perf_sound_mgr_calc(ctypes.byref(c))
        assert lib.mock_get_sound_mgr_flags() == prev_fl
        wr32(mem, snd_mgr + 0x1a96d4, 0)
        # Guard 2: [+0x215eb] != 0
        mem[snd_mgr + 0x215eb] = 1
        c.x[0] = snd_mgr; c.x[1] = snd_ctx; lib.hle_perf_sound_mgr_calc(ctypes.byref(c))
        assert lib.mock_get_sound_mgr_flags() == prev_fl
        mem[snd_mgr + 0x215eb] = 0
        # Guard 3: ctx[0] == 0
        mem[snd_ctx + 0] = 0
        c.x[0] = snd_mgr; c.x[1] = snd_ctx; lib.hle_perf_sound_mgr_calc(ctypes.byref(c))
        assert lib.mock_get_sound_mgr_flags() == prev_fl
        mem[snd_ctx + 0] = 1
        # Guard 4: ctx[1] == 0
        mem[snd_ctx + 1] = 0
        c.x[0] = snd_mgr; c.x[1] = snd_ctx; lib.hle_perf_sound_mgr_calc(ctypes.byref(c))
        assert lib.mock_get_sound_mgr_flags() == prev_fl
        mem[snd_ctx + 1] = 1
        # Guard 5a: Wave Q16 blocks SoundMgr skip in Airport/interiors (draws=85 < 240)!
        lib.acnh_perf_on_frame_end(57, 85, 38_000_000)
        c.x[0] = snd_mgr; c.x[1] = snd_ctx; lib.hle_perf_sound_mgr_calc(ctypes.byref(c))
        assert lib.mock_get_sound_mgr_flags() == prev_fl, "Interior/Airport must block SoundMgr skip!"
        # Guard 5b: Wave N/Q16 dense Island >=42ms MUST keep SoundUpdate 15 Hz active!
        for f in range(58, 70):
            lib.acnh_perf_on_frame_end(f, 500, 60_000_000)
        c.x[0] = snd_mgr; c.x[1] = snd_ctx; lib.hle_perf_sound_mgr_calc(ctypes.byref(c))
        assert lib.mock_get_sound_mgr_flags() == prev_fl + 1, "Wave N dense Island >=42ms MUST keep SoundUpdate 15 Hz active!"
        prev_fl = lib.mock_get_sound_mgr_flags()
        # Guard 5c: 2D / loading screen (draws=40 < 55) MUST block +0x1a96d8 even on odd frame!
        lib.acnh_perf_on_frame_end(71, 40, 38_000_000)
        c.x[0] = snd_mgr; c.x[1] = snd_ctx; lib.hle_perf_sound_mgr_calc(ctypes.byref(c))
        assert lib.mock_get_sound_mgr_flags() == prev_fl
        lib.mock_enable_sound_update(False)
        # Complete loading-screen reset (Wave W1.3: 1f draws=40 is debounced; blank draws=0 resets scene cleanly)
        lib.acnh_perf_on_frame_end(71, 0, 38_000_000)
        # Re-warmup 3D scene before Skeleton Stagger checks (since draws=0 reset warmup_remaining=10 & latches)
        for f in range(72, 92):
            lib.acnh_perf_on_frame_end(f, 450, 38_000_000)

        # P1 Distance- & Frustum-Gated Skeleton Stagger (ENABLED BY DEFAULT!):
        # Camera at eye=(0, 0, 15), at=(0, 0, 0), nz = 15 - z -> lets us test off-cam <=35u and >35u cleanly!
        lib.acnh_perf_on_frame_end(93, 450, 38_000_000)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 15.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-15.0)
        # Expire cam_cut_cooldown (2 frames)
        lib.acnh_perf_on_frame_end(94, 450, 38_000_000)
        lib.acnh_perf_on_frame_end(95, 450, 38_000_000)
        # Foreground on-screen rigs (<= 26u: dist=10, dist=26 on-axis) MUST NEVER stagger!
        for f in range(96, 106):
            lib.acnh_perf_on_frame_end(f, 450, 38_000_000)
            assert not lib.acnh_perf_should_stagger_skel_distant_rig(0x40040, 10.0, 0.0, 0.0, True)
            assert not lib.acnh_perf_should_stagger_skel_distant_rig(0x40060, 0.0, 0.0, -26.0, True)
        # Wave W.6 Rank #7: Tightened lateral pad (0.68*nz + 8.0): at nz=15 -> cutoff=18.2u;
        # vx=17.0 stays 30Hz (on-screen), vx=26.0 (60 deg off-axis!) now staggers at 15Hz (5/10)!
        assert not lib.acnh_perf_should_stagger_skel_distant_rig(0x40070, 26.0, 0.0, 0.0, True)
        lat_skips = 0
        for f in range(106, 116):
            lib.acnh_perf_on_frame_end(f, 450, 38_000_000)
            assert not lib.acnh_perf_should_stagger_skel_distant_rig(0x40068, 17.0, 0.0, 0.0, True)
            if lib.acnh_perf_should_stagger_skel_distant_rig(0x40070, 26.0, 0.0, 0.0, True):
                lat_skips += 1
        assert lat_skips == 5, f"W.6 tightened skel pad vx=26 @ nz=15 expected 5/10 skips, got {lat_skips}"
        # Far background on-screen rig (0, 0, -30 -> dist=30 > 26u): HARD INVARIANT — on-screen rigs NEVER stagger (0/10)!
        assert not lib.acnh_perf_should_stagger_skel_distant_rig(0x400c0, 0.0, 0.0, -30.0, True)
        far_on_skips = 0
        for f in range(69, 79):
            lib.acnh_perf_on_frame_end(f, 450, 38_000_000)
            if lib.acnh_perf_should_stagger_skel_distant_rig(0x400c0, 0.0, 0.0, -30.0, True):
                far_on_skips += 1
        assert far_on_skips == 0, f"On-screen rig >26u MUST NEVER stagger (0/10), got {far_on_skips}"
        # Behind-camera rig <=35u (0, 0, 30 -> nz=-15 < -10, dist=30 <= 35): first-seen runs, then 15 Hz (5/10)!
        assert not lib.acnh_perf_should_stagger_skel_distant_rig(0x40080, 0.0, 0.0, 30.0, True)
        sk_skips = 0
        for f in range(79, 89):
            lib.acnh_perf_on_frame_end(f, 450, 38_000_000)
            if lib.acnh_perf_should_stagger_skel_distant_rig(0x40080, 0.0, 0.0, 30.0, True):
                sk_skips += 1
        assert sk_skips == 5, f"Behind-cam <=35u rig must stagger 15Hz (5/10), got {sk_skips}"
        # Very far behind-camera rig >35u (0, 0, 40 -> nz=-25 < -10, dist=40 > 35): first-seen runs, then 7.5 Hz (9/12)!
        assert not lib.acnh_perf_should_stagger_skel_distant_rig(0x40100, 0.0, 0.0, 40.0, True)
        vfar_skips = 0
        for f in range(89, 101):
            lib.acnh_perf_on_frame_end(f, 450, 38_000_000)
            if lib.acnh_perf_should_stagger_skel_distant_rig(0x40100, 0.0, 0.0, 40.0, True):
                vfar_skips += 1
        assert vfar_skips == 9, f"Very far behind-cam >35u rig must stagger 7.5Hz (9/12), got {vfar_skips}"
        print("[PASS] Test 16: Wave 20 SoundMgr::calc + P1 Off-Cam-Only Skel Stagger (all on-screen 30Hz, off-cam<=35u 15Hz, >35u off-cam 7.5Hz)")

        # ---- Test 17: Wave 21/Q6/R2-C1 Layer3D SSAO (0x02b26ad0/ca0) + Planar Reflection (0x02b1eb10/b80) + Predicates
        # Wave R2 C1: On Cemu (!rt_is_real_wiiu()), gate_planar_refl defaults to FALSE (quarter-res 0.25f clamp on dense
        # Island/Flyover); on Real Wii U (rt_is_real_wiiu()), gate_planar_refl defaults to TRUE and cuts strictly on
        # latched dense outdoor Island at gov >= 3 (keeping 0.25f clamp at gov < 3 / Flyover, rollback via gate_planar_refl=0).
        lib.mock_reset()
        lib.mock_set_real_wiiu(False)
        lib.acnh_perf_init()
        assert not lib.mock_get_gate_planar_refl(), "Cemu (!rt_is_real_wiiu): gate_planar_refl MUST default to false!"
        c = make_cpu()
        view_va = 0xa0000
        pfx_va  = 0xa4000
        p420_va = 0xa5000
        ctypes.memset(mem_ptr + 0xa0000, 0, 0x6000)
        wr64(mem, pfx_va + 0x420, p420_va)
        wrf32(mem, p420_va + 0x320, 0.5)
        wrf32(mem, p420_va + 0x324, 0.5)
        # Warmup (frames 1..10): PlanarRefl runs at unmutated 0.50f scale!
        for f in range(1, 11):
            lib.acnh_perf_on_frame_end(f, 950, 38_000_000)
            c.x[0] = pfx_va; c.x[1] = 0xa2000; c.x[2] = view_va
            lib.hle_perf_planar_refl_draw(ctypes.byref(c))
            c.x[0] = pfx_va; c.x[1] = view_va
            lib.hle_perf_planar_refl_release(ctypes.byref(c))
            assert math.isclose(lib.mock_get_prefl_last_sx(), 0.5, rel_tol=1e-5)
            assert math.isclose(lib.mock_get_prefl_last_sy(), 0.5, rel_tol=1e-5)
        # Post-warmup dense Island (frames 11..25): gate_planar_refl=false keeps PlanarRefl 100% RUNNING
        # (never substitutes BLACK slot 13!) AND clamps [p420+0x320/324] to 0.25f during draw, restoring 0.5f after!
        for f in range(11, 26):
            lib.acnh_perf_on_frame_end(f, 950, 38_000_000)
            c.x[0] = pfx_va; c.x[1] = 0xa2000; c.x[2] = view_va
            lib.hle_perf_planar_refl_draw(ctypes.byref(c))
            c.x[0] = pfx_va; c.x[1] = view_va
            lib.hle_perf_planar_refl_release(ctypes.byref(c))
        assert lib.mock_get_prefl_draw_calls() == 25 and lib.mock_get_prefl_rel_calls() == 25
        assert not lib.acnh_perf_is_refl_cut(), "Default gate_planar_refl=false must NEVER cut PlanarRefl!"
        assert rd64(mem, view_va + 0x88) == 0, "Default gate_planar_refl=false must NEVER bind BLACK slot 13!"
        assert math.isclose(lib.mock_get_prefl_last_sx(), 0.25, rel_tol=1e-5), f"Expected 0.25f clamp sx, got {lib.mock_get_prefl_last_sx()}"
        assert math.isclose(lib.mock_get_prefl_last_sy(), 0.25, rel_tol=1e-5), f"Expected 0.25f clamp sy, got {lib.mock_get_prefl_last_sy()}"
        assert math.isclose(struct.unpack_from("<f", mem, p420_va + 0x320)[0], 0.5, rel_tol=1e-5), "orig sx not restored after draw!"
        assert math.isclose(struct.unpack_from("<f", mem, p420_va + 0x324)[0], 0.5, rel_tol=1e-5), "orig sy not restored after draw!"
        # Also verify scales <= 0.1f or > 1.0f are never corrupted by clamp, and <= 0.25f is preserved as-is
        wrf32(mem, p420_va + 0x320, 0.20); wrf32(mem, p420_va + 0x324, 0.20)
        c.x[0] = pfx_va; c.x[1] = 0xa2000; c.x[2] = view_va; lib.hle_perf_planar_refl_draw(ctypes.byref(c))
        assert math.isclose(lib.mock_get_prefl_last_sx(), 0.20, rel_tol=1e-5)
        wrf32(mem, p420_va + 0x320, 0.05); wrf32(mem, p420_va + 0x324, 0.05)
        c.x[0] = pfx_va; c.x[1] = 0xa2000; c.x[2] = view_va; lib.hle_perf_planar_refl_draw(ctypes.byref(c))
        assert math.isclose(lib.mock_get_prefl_last_sx(), 0.05, rel_tol=1e-5)

        # Now verify explicit opt-in gate_planar_refl=1 via acnh_mem.cfg works identically to Wave 21/24!
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.acnh_perf_apply_cfg_buf(b"gate_planar_refl=1\n")
        assert lib.mock_get_gate_planar_refl(), "gate_planar_refl=1 cfg override failed!"
        lib.mock_enable_legacy_shadow_gate()  # explicit opt-in; defaults stay full-rate
        c = make_cpu()
        view_va = 0xa0000
        wr64(mem, view_va + 0x98, 0)
        wr64(mem, view_va + 0x88, 0)

        # Warmup (frames 1..10): SSAO & Planar Reflection MUST run orig (both draw and release)!
        for f in range(1, 11):
            lib.acnh_perf_on_frame_end(f, 500, 38_000_000)
            c.x[0] = 0xa1000; c.x[1] = 0xa2000; c.x[2] = view_va; c.x[3] = 0xa3000
            lib.hle_perf_ssao_draw(ctypes.byref(c))
            c.x[0] = 0xa1000; c.x[1] = view_va
            lib.hle_perf_ssao_release(ctypes.byref(c))
            c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view_va
            lib.hle_perf_planar_refl_draw(ctypes.byref(c))
            c.x[0] = 0xa4000; c.x[1] = view_va
            lib.hle_perf_planar_refl_release(ctypes.byref(c))
        assert lib.mock_get_ssao_draw_calls() == 10 and lib.mock_get_ssao_rel_calls() == 10
        assert lib.mock_get_prefl_draw_calls() == 10 and lib.mock_get_prefl_rel_calls() == 10

        # Ramp pressure >= 0.50 with draws >= 420 (frames 11..25)
        for f in range(11, 26):
            lib.acnh_perf_on_frame_end(f, 500, 38_000_000)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.warmup_remaining == 0 and st.pressure >= 0.50

        # Wave Q4 G1: SSAO is cut unconditionally post-warmup on ALL 3D scenes (draws >= 55) with
        # zero flapping; Planar Reflection retains the 8-frame consecutive debounce!
        # Frames 26..32 (7 consecutive frames): SSAO already cut (10 runs during warmup only);
        # Planar Reflection MUST NOT latch OFF yet!
        for f in range(26, 33):
            lib.acnh_perf_on_frame_end(f, 500, 38_000_000)
            c.x[0] = 0xa1000; c.x[1] = 0xa2000; c.x[2] = view_va; c.x[3] = 0xa3000
            lib.hle_perf_ssao_draw(ctypes.byref(c))
            c.x[0] = 0xa1000; c.x[1] = view_va
            lib.hle_perf_ssao_release(ctypes.byref(c))
            c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view_va
            lib.hle_perf_planar_refl_draw(ctypes.byref(c))
            c.x[0] = 0xa4000; c.x[1] = view_va
            lib.hle_perf_planar_refl_release(ctypes.byref(c))
        assert lib.mock_get_ssao_draw_calls() == 10 and lib.mock_get_ssao_rel_calls() == 10
        assert lib.mock_get_prefl_draw_calls() == 17 and lib.mock_get_prefl_rel_calls() == 17

        # 8th consecutive dense Island frame (f=33): Planar Reflection latches OFF too,
        # skipping draw AND release and binding gsys fallback textures via 0x02ade7a0
        # (slot 15 -> +0x98 WHITE, slot 13 -> +0x88 BLACK)!
        lib.acnh_perf_on_frame_end(33, 500, 38_000_000)
        lib.mock_clear_guest_calls()
        c.x[0] = 0xa1000; c.x[1] = 0xa2000; c.x[2] = view_va; c.x[3] = 0xa3000
        lib.hle_perf_ssao_draw(ctypes.byref(c))
        c.x[0] = 0xa1000; c.x[1] = view_va
        lib.hle_perf_ssao_release(ctypes.byref(c))
        c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view_va
        lib.hle_perf_planar_refl_draw(ctypes.byref(c))
        c.x[0] = 0xa4000; c.x[1] = view_va
        lib.hle_perf_planar_refl_release(ctypes.byref(c))
        assert lib.mock_get_ssao_draw_calls() == 10 and lib.mock_get_ssao_rel_calls() == 10
        assert lib.mock_get_prefl_draw_calls() == 17 and lib.mock_get_prefl_rel_calls() == 17
        assert lib.mock_get_guest_call_count() == 2
        assert lib.mock_get_guest_call_addr(0) == 0x02ade7a0 and lib.mock_get_guest_call_x0(0) == view_va and lib.mock_get_guest_call_x1(0) == 15
        assert lib.mock_get_guest_call_addr(1) == 0x02ade7a0 and lib.mock_get_guest_call_x0(1) == view_va and lib.mock_get_guest_call_x1(1) == 13
        assert rd64(mem, view_va + 0x98) == 0xFACE000F, "SSAO fallback slot 15 not written!"
        assert rd64(mem, view_va + 0x88) == 0xFACE000D, "Planar Reflection fallback slot 13 not written!"
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.ssao_runs == 10 and st.ssao_skips == 8
        assert st.refl_runs == 17 and st.refl_skips == 1

        # Wave 24 + Wave Q4 G1 Hysteresis check:
        # 1) Dropping draws to 410 keeps BOTH SSAO & Planar Reflection latched OFF!
        lib.acnh_perf_on_frame_end(34, 410, 38_000_000)
        c.x[0] = 0xa1000; c.x[1] = 0xa2000; c.x[2] = view_va; c.x[3] = 0xa3000
        lib.hle_perf_ssao_draw(ctypes.byref(c))
        c.x[0] = 0xa1000; c.x[1] = view_va
        lib.hle_perf_ssao_release(ctypes.byref(c))
        c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view_va
        lib.hle_perf_planar_refl_draw(ctypes.byref(c))
        c.x[0] = 0xa4000; c.x[1] = view_va
        lib.hle_perf_planar_refl_release(ctypes.byref(c))
        assert lib.mock_get_ssao_draw_calls() == 10 and lib.mock_get_ssao_rel_calls() == 10
        assert lib.mock_get_prefl_draw_calls() == 17 and lib.mock_get_prefl_rel_calls() == 17

        # 2) Drop CPU to 29.0 ms at draws=500 -> BOTH stay latched OFF (ZERO flicker)!
        for f in range(35, 45):
            lib.acnh_perf_on_frame_end(f, 500, 29_000_000)
            c.x[0] = 0xa1000; c.x[1] = 0xa2000; c.x[2] = view_va; c.x[3] = 0xa3000
            lib.hle_perf_ssao_draw(ctypes.byref(c))
            c.x[0] = 0xa1000; c.x[1] = view_va; lib.hle_perf_ssao_release(ctypes.byref(c))
            c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view_va
            lib.hle_perf_planar_refl_draw(ctypes.byref(c))
            c.x[0] = 0xa4000; c.x[1] = view_va; lib.hle_perf_planar_refl_release(ctypes.byref(c))
        assert lib.mock_get_ssao_draw_calls() == 10 and lib.mock_get_prefl_draw_calls() == 17, (
            "SSAO/PlanarRefl chattered ON inside pressure hysteresis band!"
        )

        # 3) Dropping draws to 330 (still >= 55 3D scene): Wave Q4 G1 keeps SSAO permanently cut
        #    (zero AO flapping!); PlanarRefl stays latched OFF (pressure > 0.30)!
        for f in range(45, 55):
            lib.acnh_perf_on_frame_end(f, 330, 31_000_000)  # target pressure = 0.60 (> 0.30)
            c.x[0] = 0xa1000; c.x[1] = 0xa2000; c.x[2] = view_va; c.x[3] = 0xa3000
            lib.hle_perf_ssao_draw(ctypes.byref(c))
            c.x[0] = 0xa1000; c.x[1] = view_va; lib.hle_perf_ssao_release(ctypes.byref(c))
            c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view_va
            lib.hle_perf_planar_refl_draw(ctypes.byref(c))
            c.x[0] = 0xa4000; c.x[1] = view_va; lib.hle_perf_planar_refl_release(ctypes.byref(c))
        assert lib.mock_get_ssao_draw_calls() == 10, "Wave Q4 G1 SSAO must stay permanently cut on draws>=55!"
        assert lib.mock_get_prefl_draw_calls() == 17, "PlanarRefl exited prematurely while pressure > 0.30!"

        # 4) Interior 3D Gating (draws=85..95 Airport / Nook Desk / Char Creator):
        #    - Wave Q4 G1: SSAO runs ONLY during 10-frame scene warmup, then stays permanently cut (unless gate_ssao=0)!
        #    - PlanarRefl: 8-frame debounce at draws>=60 && pres>=0.65; exits after 8f at pres<=0.30; Airport ATM ON!
        lib.acnh_perf_notify_scene_change()
        ssao_pre_int = lib.mock_get_ssao_draw_calls()
        refl_pre_int = lib.mock_get_prefl_draw_calls()
        for f in range(100, 125):
            lib.acnh_perf_on_frame_end(f, 85, 24_000_000)
            c.x[0] = 0xa1000; c.x[1] = 0xa2000; c.x[2] = view_va; c.x[3] = 0xa3000
            lib.hle_perf_ssao_draw(ctypes.byref(c))
            c.x[0] = 0xa1000; c.x[1] = view_va; lib.hle_perf_ssao_release(ctypes.byref(c))
            c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view_va
            lib.hle_perf_planar_refl_draw(ctypes.byref(c))
            c.x[0] = 0xa4000; c.x[1] = view_va; lib.hle_perf_planar_refl_release(ctypes.byref(c))
        assert lib.mock_get_ssao_draw_calls() - ssao_pre_int == 10, (
            f"Wave Q4 G1 Airport SSAO must run only during 10-frame warmup (10 calls), got {lib.mock_get_ssao_draw_calls() - ssao_pre_int}"
        )
        assert lib.mock_get_prefl_draw_calls() - refl_pre_int == 25, "Airport ATM PlanarRefl must stay 100% ON!"

        # Ramp Nook Desk pressure to 1.00 (draws=95, 52ms) before evaluating debounce:
        for f in range(125, 145):
            lib.acnh_perf_on_frame_end(f, 95, 52_000_000)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.pressure >= 0.95
        ssao_b = lib.mock_get_ssao_draw_calls()
        refl_b = lib.mock_get_prefl_draw_calls()
        # Frames 145..151 (7 consecutive frames): PlanarRefl MUST NOT latch OFF yet; SSAO stays cut (G1)!
        for f in range(145, 152):
            lib.acnh_perf_on_frame_end(f, 95, 52_000_000)
            c.x[0] = 0xa1000; c.x[1] = 0xa2000; c.x[2] = view_va; c.x[3] = 0xa3000
            lib.hle_perf_ssao_draw(ctypes.byref(c))
            c.x[0] = 0xa1000; c.x[1] = view_va; lib.hle_perf_ssao_release(ctypes.byref(c))
            c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view_va
            lib.hle_perf_planar_refl_draw(ctypes.byref(c))
            c.x[0] = 0xa4000; c.x[1] = view_va; lib.hle_perf_planar_refl_release(ctypes.byref(c))
        assert lib.mock_get_ssao_draw_calls() - ssao_b == 0
        assert lib.mock_get_prefl_draw_calls() - refl_b == 7
        # Frame 152 (8th frame): PlanarRefl latches OFF!
        lib.acnh_perf_on_frame_end(152, 95, 52_000_000)
        c.x[0] = 0xa1000; c.x[1] = 0xa2000; c.x[2] = view_va; c.x[3] = 0xa3000
        lib.hle_perf_ssao_draw(ctypes.byref(c))
        c.x[0] = 0xa1000; c.x[1] = view_va; lib.hle_perf_ssao_release(ctypes.byref(c))
        c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view_va
        lib.hle_perf_planar_refl_draw(ctypes.byref(c))
        c.x[0] = 0xa4000; c.x[1] = view_va; lib.hle_perf_planar_refl_release(ctypes.byref(c))
        assert lib.mock_get_prefl_draw_calls() - refl_b == 7, "Interior PlanarRefl failed to latch OFF on 8th frame!"
        assert lib.mock_get_ssao_draw_calls() - ssao_b == 0, "Wave Q4 G1 SSAO leaked call post-warmup!"
        # Verify gate_ssao=0 cfg rollback immediately restores SSAO ON, and gate_ssao=1 re-cuts it!
        lib.acnh_perf_apply_cfg_buf(b"gate_ssao=0\n")
        lib.acnh_perf_on_frame_end(153, 95, 52_000_000)
        c.x[0] = 0xa1000; c.x[1] = 0xa2000; c.x[2] = view_va; c.x[3] = 0xa3000
        lib.hle_perf_ssao_draw(ctypes.byref(c))
        c.x[0] = 0xa1000; c.x[1] = view_va; lib.hle_perf_ssao_release(ctypes.byref(c))
        assert lib.mock_get_ssao_draw_calls() - ssao_b == 1, "gate_ssao=0 rollback failed to restore SSAO!"
        lib.acnh_perf_apply_cfg_buf(b"gate_ssao=1\n")
        # Drop pressure cleanly below 0.30 (24 ms) for 45 frames -> PlanarRefl cleanly resumes; G1 SSAO stays cut!
        ssao_latched = lib.mock_get_ssao_draw_calls()
        refl_latched = lib.mock_get_prefl_draw_calls()
        for f in range(157, 205):
            lib.acnh_perf_on_frame_end(f, 95, 24_000_000)
            c.x[0] = 0xa1000; c.x[1] = 0xa2000; c.x[2] = view_va; c.x[3] = 0xa3000
            lib.hle_perf_ssao_draw(ctypes.byref(c))
            c.x[0] = 0xa1000; c.x[1] = view_va; lib.hle_perf_ssao_release(ctypes.byref(c))
            c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view_va
            lib.hle_perf_planar_refl_draw(ctypes.byref(c))
            c.x[0] = 0xa4000; c.x[1] = view_va; lib.hle_perf_planar_refl_release(ctypes.byref(c))
        assert lib.mock_get_ssao_draw_calls() == ssao_latched, "Wave Q4 G1 SSAO must stay permanently cut on draws>=55!"
        assert lib.mock_get_prefl_draw_calls() > refl_latched, "Interior PlanarRefl failed to resume when pressure <= 0.30!"

        # Upstream Core-1 predicates: acnh_perf_is_shadow_skipped() & acnh_perf_is_worldao_skipped()
        assert not lib.acnh_perf_is_shadow_skipped(), "Shadow has not drawn yet -> must be False!"
        assert not lib.acnh_perf_is_worldao_skipped(), "WorldAO has not drawn yet -> must be False!"
        ds_obj = 0x10000; casc0 = 0x12000; view_mtx = 0x13000; proj_mtx = 0x13100
        wr64(mem, ds_obj + 0x378, casc0)
        # Ramp pressure >= 0.55 on dense Island (draws=650 >= 600)
        for f in range(205, 225):
            lib.acnh_perf_on_frame_end(f, 650, 38_000_000)
        # First draw on f=225 -> has_shadow_drawn=True, shadow_skip_active=False
        lib.acnh_perf_on_frame_end(225, 650, 38_000_000)
        c.x[0] = ds_obj; c.x[30] = 0x02b264e8
        lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
        assert not lib.acnh_perf_is_shadow_skipped(), "On active shadow draw frame -> must be False!"
        # Next frame f=226: DepthShadow::calc skips -> acnh_perf_is_shadow_skipped() == True!
        lib.acnh_perf_on_frame_end(226, 650, 38_000_000)
        c.x[0] = ds_obj; c.x[1] = view_mtx; c.x[2] = proj_mtx
        lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
        assert lib.acnh_perf_is_shadow_skipped(), "On skipped shadow frame (between calc & draw) -> must be True!"
        # Once DepthShadow::draw skips on f=226, window closes -> False (never leaks to f=227 draw frame)!
        c.x[0] = ds_obj; c.x[30] = 0x02b264e8
        lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
        assert not lib.acnh_perf_is_shadow_skipped(), "After DepthShadow::draw skips -> window must close (False)!"
        # WorldAO draw on f=226 -> arms one-shot worldao_skip_this_frame=True, has_worldao_drawn=True!
        wao_obj = 0x28000; pos_va = 0x29000
        wrf32(mem, pos_va + 0, 10.0); wrf32(mem, pos_va + 4, 0.0); wrf32(mem, pos_va + 8, 20.0)
        c.x[0] = wao_obj; c.x[1] = pos_va; lib.hle_perf_worldao_set_center(ctypes.byref(c))
        c.x[0] = wao_obj; lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        assert lib.acnh_perf_is_worldao_skipped(), "After WorldAO draw -> one-shot skip armed -> True!"
        # Scene change clears both predicates immediately!
        lib.acnh_perf_notify_scene_change()
        assert not lib.acnh_perf_is_shadow_skipped()
        assert not lib.acnh_perf_is_worldao_skipped()
        print("[PASS] Test 17: Layer3D SSAO/PlanarRefl dense + interior pressure gating, 8/12f debounce & shadow/worldao predicates")

        # ---- Test 18: Default visible temporal callbacks retain the caller's cadence.
        # Exercise warmup, sustained pressure, static camera and changing inputs,
        # at both 30 and 60 callbacks/sec. Visible foreground cloth & interior shadows stay 100% full-rate!
        for hz in (30, 60):
            lib.mock_reset()
            lib.acnh_perf_init()  # Deliberately no legacy-gate opt-in.
            c = make_cpu()
            ds_obj, casc0, view_mtx, proj_mtx = 0x10000, 0x12000, 0x13000, 0x13100
            wr64(mem, ds_obj + 0x378, casc0)
            # Foreground visible player cloth (5, 0, 0) <= 20u on-screen: MUST remain 100% full-rate!
            pcloth_va, pmdl_fg = 0x92000, 0x92400
            wrf32(mem, pmdl_fg + 0x244, 5.0); wrf32(mem, pmdl_fg + 0x254, 0.0); wrf32(mem, pmdl_fg + 0x264, 0.0)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            for f in range(1, 121):
                lib.mock_advance_time_ns(1_000_000_000 // hz)
                # Use draws=500 (< 520 Cut B2 prop_dense entry so prop_gov=0 keeps water_wave 30Hz, >= 380 so dense_island_latched=True)
                # with gentle camera motion (0.5u/f >= 0.25) to verify all visible callbacks stay 100% full-rate!
                lib.acnh_perf_on_frame_end(f, 500, 45_000_000)
                cam_x = float(f) * 0.5
                lib.acnh_perf_update_live_camera(cam_x, 20.0, 50.0, cam_x, 0.0, 0.0,
                                                 1,0,0,-cam_x, 0,1,0,0, 0,0,1,-50.0)
                wrf32(mem, pmdl_fg + 0x244, cam_x + 5.0)
                wrf32(mem, view_mtx, 1.0 if f < 60 else 1.0 + f * 0.001)
                for sub in range(2):
                    assert not lib.acnh_perf_should_stagger_foliage(0x10000 + f * 0x40)
                    assert not lib.acnh_perf_should_stagger_distant_skel(0x20040)
                    # Foreground on-screen rig (dist=25 <= 26u, nz=50) MUST stay 100% 30 Hz!
                    assert not lib.acnh_perf_should_stagger_skel_distant_rig(0x40080, cam_x + 25.0, 0.0, 0.0, True)
                    c.x[0] = pcloth_va; c.x[1] = pmdl_fg; set_vf32(c, 0, 1.0 / 30.0)
                    lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
                    c.x[0] = ds_obj; c.x[1] = view_mtx; c.x[2] = proj_mtx
                    lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
                    c.x[0] = ds_obj; c.x[30] = 0x02b264e8
                    lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
                    c.x[0] = 0x34000
                    # Changing direction (> 1e-4 per call) MUST refresh SkyAtmo immediately (0 skips)!
                    for v, val in enumerate((0.2 + (f * 2 + sub) * 1e-3, 0.8, 0.5)):
                        set_vf32(c, v, val)
                    lib.acnh_perf_gate_sky_atmo(ctypes.byref(c))
                    c.x[0] = 0x35000
                    lib.acnh_perf_gate_water_wave(ctypes.byref(c))
                    lib.acnh_perf_gate_weather_bb(ctypes.byref(c))
                    c.x[0] = 0x36000; c.x[1] = 0xd  # UBO-write mode MUST remain 100% full-rate!
                    lib.acnh_perf_gate_skydome(ctypes.byref(c))
                    c.x[0] = 0x74000; c.x[1] = 0x75000; c.x[2] = 0x75100
                    # Changing t (>= 1e-4 per call) MUST refresh PanoramaEnv immediately (0 skips)!
                    c.x[30] = 0x016840b0; set_vf32(c, 0, 0.5 + (f * 2 + sub) * 1e-3)
                    lib.acnh_perf_gate_panorama_env(ctypes.byref(c))
                assert not lib.acnh_perf_is_shadow_skipped()
            lib.acnh_perf_get_stats(ctypes.byref(st))
            assert st.warmup_remaining == 0 and st.pressure > 0.9
            assert st.foliage_skips == 0 and st.actor_phase_skips == 0 and st.skel_skips == 0
            assert st.phive_cloth_skips == 0 and st.msync_t2_skips == 0
            for getter in ("shadow", "sky", "wthr_bb", "skydome", "pan_env", "pcloth"):
                calls = getattr(lib, f"mock_get_{getter}_calls")()
                assert calls == 240, f"Default {getter} lost cadence at {hz}Hz: {calls}/240"
            # Wave W5.6: gate_depth_shadow_off defaults to False so BOTH DepthShadow::draw &
            # DepthShadow::calc run 240/240 (100% permanent crisp 30 Hz outdoor shadows!).
            shdcalc_calls = lib.mock_get_shdcalc_calls()
            assert shdcalc_calls == 240 and st.shadow_calc_skips == 0, (
                f"Wave W5.6 permanent shadows shdcalc expected 240 runs / 0 skips at {hz}Hz, got {shdcalc_calls}/{st.shadow_calc_skips}"
            )
            for field in ("shadow", "sky_atmo", "wthr_bb", "skydome", "panorama_env", "phive_cloth"):
                assert getattr(st, f"{field}_skips") == 0, f"Default {field} still skips visible updates"
            assert lib.mock_get_water_calls() >= 60, f"Default water lost minimum 15Hz cadence at {hz}Hz: {lib.mock_get_water_calls()}/240"
        print("[PASS] Test 18: default visible foreground callbacks & cloth full-rate under pressure at 30/60Hz")

        # ---- Test 19: Audit #4 Multi-Core Thread Safety
        #   19a. ssao_skipped_this_frame preserved across Core-0 scene reset so [ssao_saved_obj+0x6c8] ALWAYS restores!
        #   19b. phive_cloth pending_dt conserved across Core 1 -> Core 2 actor migration & cleared on scene epoch bump!
        #   19c. Per-core shard isolation & epoch invalidation for actor_age / mc_age / mc_pos_cache!
        #   19d. Live 4-thread POSIX pthread SMP stress (Core 0 writer hammering cam seqlock + epoch resets vs Cores 0/1/2 workers)!
        lib.mock_reset()
        lib.acnh_perf_init()
        c = make_cpu()
        # 19a. SSAO draw -> Core 0 2D transition (perf_reset_scene_caches) -> SSAO release MUST restore [ssao_obj+0x6c8]!
        ssao_mgr = 0xa1000
        ssao_obj = 0xa5000
        view_va  = 0xa0000
        wr64(mem, ssao_mgr + 0x420, ssao_obj)
        mem[ssao_obj + 0x6c8] = 1  # Original enabled flag
        for f in range(1, 35):
            lib.acnh_perf_on_frame_end(f, 500, 38_000_000)
            c.x[0] = ssao_mgr; c.x[1] = 0xa2000; c.x[2] = view_va; c.x[3] = 0xa3000
            lib.hle_perf_ssao_draw(ctypes.byref(c))
            c.x[0] = ssao_mgr; c.x[1] = view_va
            lib.hle_perf_ssao_release(ctypes.byref(c))
        assert mem[ssao_obj + 0x6c8] == 1
        # Now SSAO is latched OFF: run hle_perf_ssao_draw on f=35 (clears [ssao_obj+0x6c8] -> 0)
        lib.acnh_perf_on_frame_end(35, 500, 38_000_000)
        rel_before = lib.mock_get_ssao_rel_calls()
        c.x[0] = ssao_mgr; c.x[1] = 0xa2000; c.x[2] = view_va; c.x[3] = 0xa3000
        lib.hle_perf_ssao_draw(ctypes.byref(c))
        assert mem[ssao_obj + 0x6c8] == 0, "SSAO draw skip must clear [ssao_obj+0x6c8] to 0!"
        # Simulate Core 0 transitioning to 2D loading screen (blank frame draws=0 triggers perf_reset_scene_caches()) MID-FRAME!
        ep_19a_pre = lib.acnh_perf_get_scene_epoch()
        lib.acnh_perf_on_frame_end(36, 0, 16_000_000)
        assert lib.acnh_perf_get_scene_epoch() != ep_19a_pre, "Audit #4 setup: draws=0 must trigger perf_reset_scene_caches()!"
        # Core 1 now finishes the frame with hle_perf_ssao_release(): MUST restore [ssao_obj+0x6c8] == 1 and skip orig!
        c.x[0] = ssao_mgr; c.x[1] = view_va
        lib.hle_perf_ssao_release(ctypes.byref(c))
        assert mem[ssao_obj + 0x6c8] == 1, "Audit #4 FAIL: Core-0 scene reset clobbered ssao_skipped_this_frame and leaked [ssao_obj+0x6c8]=0!"
        assert lib.mock_get_ssao_rel_calls() == rel_before, "Audit #4 FAIL: orig_ssao_rel ran on skipped SSAO frame after scene reset!"

        # 19b. phive_cloth cross-core actor migration (off-cam cadence 3: Core 1 skip x2 -> Core 2 run preserves pending_dt == 3/30!)
        lib.mock_reset()
        lib.acnh_perf_init()
        pcloth_mig = 0x92080  # (>>6) = 9346 (%3 == 1) -> skips on f=24,25, runs on f=26!
        pmdl_mig   = 0x92400
        # Off-cam to side <=55u: (35, 0, 35) -> nz=15, vx=35 > 0.85*15+16=28.75 (off-cam!), dist=49.5 <= 55u -> cadence=3!
        wrf32(mem, pmdl_mig + 0x244, 35.0); wrf32(mem, pmdl_mig + 0x254, 0.0); wrf32(mem, pmdl_mig + 0x264, 35.0)
        for f in range(1, 20):
            lib.acnh_perf_on_frame_end(f, 450, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        dt_base = 1.0 / 30.0
        lib.acnh_perf_test_set_core_id(1)
        for f in range(20, 24):  # 4-frame warmup on Core 1
            lib.acnh_perf_on_frame_end(f, 450, 38_000_000)
            c.x[0] = pcloth_mig; c.x[1] = pmdl_mig; set_vf32(c, 0, dt_base)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
        # Frames 24 & 25: (9346+24)%3=1, (9346+25)%3=2 -> SKIP on Core 1, accumulates pending_dt = 2/30!
        b_pc = lib.mock_get_pcloth_calls()
        for f in (24, 25):
            lib.acnh_perf_on_frame_end(f, 450, 38_000_000)
            c.x[0] = pcloth_mig; c.x[1] = pmdl_mig; set_vf32(c, 0, dt_base)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
            assert lib.mock_get_pcloth_calls() == b_pc, f"Expected skip on Core 1 f={f}!"
        # Actor migrates to Core 2 on Frame 26 ((9346+26)%3==0): MUST run AND consume pending_dt -> dt == 3/30!
        lib.acnh_perf_test_set_core_id(2)
        lib.acnh_perf_on_frame_end(26, 450, 38_000_000)
        c.x[0] = pcloth_mig; c.x[1] = pmdl_mig; set_vf32(c, 0, dt_base)
        lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
        assert lib.mock_get_pcloth_calls() == b_pc + 1
        assert abs(lib.mock_get_pcloth_last_dt() - 3.0 * dt_base) < 1e-6, (
            f"Audit #4 FAIL: lost pending_dt on Core 1->2 migration! got {lib.mock_get_pcloth_last_dt()}"
        )
        # Scene change bumps scene_epoch -> stale pending_dt is invalidated without memset!
        lib.acnh_perf_on_frame_end(27, 450, 38_000_000)
        c.x[0] = pcloth_mig; c.x[1] = pmdl_mig; set_vf32(c, 0, dt_base)
        lib.hle_perf_phive_cloth_calc(ctypes.byref(c))  # skips -> pending_dt = 1/30
        lib.acnh_perf_notify_scene_change()
        lib.acnh_perf_on_frame_end(28, 450, 38_000_000)
        c.x[0] = pcloth_mig; c.x[1] = pmdl_mig; set_vf32(c, 0, dt_base)
        lib.hle_perf_phive_cloth_calc(ctypes.byref(c))  # epoch changed -> runs with fresh 1/30!
        assert abs(lib.mock_get_pcloth_last_dt() - dt_base) < 1e-6, "Epoch bump failed to invalidate stale pending_dt!"
        lib.acnh_perf_test_set_core_id(0)

        # 19c & 19d. Real 4-thread POSIX pthread SMP stress (seqlock + epoch bumps + locked msync/phive_cloth + sharded age)!
        lib.mock_reset()
        lib.acnh_perf_init()
        # Populate valid guest structs for 3 worker threads (Cores 0/1/2)
        xf_vtbl_smp = 0x80500
        wr64(mem, xf_vtbl_smp + 0x188, 0x0102e580)
        wr64(mem, xf_vtbl_smp + 0x190, 0x010262f0)
        wrf32(mem, 0x92400 + 0x244, 40.0); wrf32(mem, 0x92400 + 0x254, 0.0); wrf32(mem, 0x92400 + 0x264, 0.0)
        for cid in range(3):
            act_v = 0x33040 + cid * 0x100
            xf_a  = 0x34000 + cid * 0x100
            setup_actor(act_v, xf_a, 0x32000, pid=9, px=0.0, pz=-80.0)
            mc_v  = 0x82000 + cid * 0x1000
            xf_m  = 0x82900 + cid * 0x1000
            md_m  = 0x82c00 + cid * 0x1000
            wr64(mem, mc_v + 0x8a8, md_m)
            wr64(mem, xf_m + 0x00, xf_vtbl_smp)
            wrf32(mem, xf_m + 0x278, 10.0 + cid)
            wr64(mem, md_m + 0x50, 0)
            wr64(mem, md_m + 0x58, 0)
        assert lib.mock_run_smp_stress(mem_ptr, 2000) == 1
        print("[PASS] Test 19: Audit #4 thread safety (SSAO lifecycle across reset, cross-core phive_cloth pending_dt, 4-thread SMP stress)")

        # ---- Test 20: Strict Phase-Lock: Never Run WorldAoMap or EnvMap on a Shadow-ON Frame
        #   - WorldAoMap (+1,334 draws) & EnvMap (+600..900 draws) strictly defer by 1 frame on Shadow-ON frames
        #     when draws >= 400 and !cam_cut, firing cleanly on the very next Shadow-OFF frame!
        #   - Non-starvation guard: if Shadow runs for >= 4 consecutive frames (e.g. moving camera >= 0.05u/f),
        #     both WorldAoMap and EnvMap are allowed to run so they never starve!
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.mock_enable_shadow_gate_15hz()
        lib.mock_set_wao_snap(True)
        c = make_cpu()
        ds_obj   = 0x10000; casc0 = 0x12000; view_mtx = 0x13000; proj_mtx = 0x13100
        wao_obj  = 0x28000; pos_va = 0x29000
        env_mgr  = 0x18000; env_probes = 0x19000; env_cam = 0x1a000
        wr64(mem, ds_obj + 0x378, casc0)
        for i in range(12):
            wrf32(mem, view_mtx + i * 4, float(i))
            wrf32(mem, casc0 + 0x320 + i * 4, float(i))
        for i in range(4):
            wrf32(mem, proj_mtx + i * 4, float(i + 12))
            wrf32(mem, casc0 + 0x350 + i * 4, float(i + 12))
        ctypes.memset(mem_ptr + env_mgr, 0, 0x1000)
        ctypes.memset(mem_ptr + env_probes, 0, 0x400)
        mem[env_mgr + 8] = 0x04
        mem[env_mgr + 0xb] = 1
        wr32(mem, env_mgr + 0xd80, 1)
        wr64(mem, env_mgr + 0xd88, env_probes)
        wr64(mem, env_probes + 0x160, 0x20000)
        wr64(mem, env_probes + 0x170, 0)
        # Warmup (frames 1..10): DepthShadow, WorldAoMap, and EnvMap all run every frame
        for f in range(1, 11):
            lib.acnh_perf_on_frame_end(f, 1100, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            c.x[0] = ds_obj; c.x[1] = view_mtx; c.x[2] = proj_mtx; lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
            c.x[0] = ds_obj; c.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
            wrf32(mem, pos_va + 0, 10.0); wrf32(mem, pos_va + 4, 0.0); wrf32(mem, pos_va + 8, 20.0)
            c.x[0] = wao_obj; c.x[1] = pos_va; lib.hle_perf_worldao_set_center(ctypes.byref(c))
            c.x[0] = wao_obj; lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
            mem[env_probes + 0x1b0] = 0; mem[env_probes + 0x1b1] = 7
            c.x[0] = env_mgr; c.x[3] = env_cam; lib.acnh_perf_gate_envmap(ctypes.byref(c))
        # Next 250 frames (f=11..260, stationary camera < 0.05u/f so opt-in 15Hz DepthShadow alternates
        # on even frames 12, 14, ..., 260; player/WAO center moves smoothly so WAO uses Wave Q16 A#5 moving cadence 240):
        # NEITHER WorldAoMap NOR EnvMap may collide with DepthShadow!
        wao_overlap = env_overlap = wao_env_overlap = 0
        wao_active_frames = []
        env_active_frames = []
        for f in range(11, 261):
            lib.acnh_perf_on_frame_end(f, 1100, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            shd_pre = lib.mock_get_shadow_calls()
            wao_pre = lib.mock_get_wao_draw_calls()
            env_pre = lib.mock_get_envmap_calls()
            c.x[0] = ds_obj; c.x[1] = view_mtx; c.x[2] = proj_mtx; lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
            c.x[0] = ds_obj; c.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
            wao_x = float(f - 10) * 0.1
            wrf32(mem, pos_va + 0, 10.0 + wao_x); wrf32(mem, pos_va + 4, 0.0); wrf32(mem, pos_va + 8, 20.0)
            c.x[0] = wao_obj; c.x[1] = pos_va; lib.hle_perf_worldao_set_center(ctypes.byref(c))
            c.x[0] = wao_obj; lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
            mem[env_probes + 0x1b0] = 0; mem[env_probes + 0x1b1] = 7
            c.x[0] = env_mgr; c.x[3] = env_cam; lib.acnh_perf_gate_envmap(ctypes.byref(c))
            shd_ran = (lib.mock_get_shadow_calls() > shd_pre)
            wao_ran = (lib.mock_get_wao_draw_calls() > wao_pre)
            env_ran = (lib.mock_get_envmap_calls() > env_pre)
            if wao_ran:
                wao_active_frames.append(f)
            if env_ran:
                env_active_frames.append(f)
            if shd_ran and wao_ran:
                wao_overlap += 1
            if shd_ran and env_ran:
                env_overlap += 1
            if wao_ran and env_ran:
                wao_env_overlap += 1
        assert wao_overlap == 0, f"Phase-Lock FAIL: WorldAoMap stacked on DepthShadow {wao_overlap} times! wao={wao_active_frames}"
        assert env_overlap == 0, f"Phase-Lock FAIL: EnvMap stacked on DepthShadow {env_overlap} times! env={env_active_frames}"
        assert wao_env_overlap == 0, f"L4 Phase-Stagger FAIL: WorldAoMap & EnvMap stacked {wao_env_overlap} times! wao={wao_active_frames} env={env_active_frames}"
        assert wao_active_frames == [247], (
            f"Expected WorldAoMap moving cadence 240 (Cut B1 2f warmup -> last=2) phase-locked to odd slot-1 frame [247], got {wao_active_frames}"
        )
        assert env_active_frames == [195], (
            f"Expected EnvMap heavy interval 180 phase-locked to odd slot-0 frame [195], got {env_active_frames}"
        )

        # Non-starvation test: moving camera (move=0.5u/f >= 0.05 -> Shadow runs EVERY frame):
        # WAO (last 247 -> due 487, 487%3==1, streak>=4) runs on f=487; EnvMap (last 195 -> due 375, 375%3==0) runs on f=[375]!
        wao_fast_frames = []
        env_fast_frames = []
        cam_x = 0.0
        for f in range(261, 496):
            lib.acnh_perf_on_frame_end(f, 1100, 38_000_000)
            cam_x += 0.5  # moving camera (0.5 >= 0.05, < 5.0 cam_cut!) -> Shadow runs every frame!
            lib.acnh_perf_update_live_camera(cam_x, 20.0, 50.0, cam_x, 0.0, 0.0, 1,0,0,-cam_x, 0,1,0,0, 0,0,1,-50.0)
            shd_pre = lib.mock_get_shadow_calls()
            wao_pre = lib.mock_get_wao_draw_calls()
            env_pre = lib.mock_get_envmap_calls()
            c.x[0] = ds_obj; c.x[1] = view_mtx; c.x[2] = proj_mtx; lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
            c.x[0] = ds_obj; c.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
            assert lib.mock_get_shadow_calls() == shd_pre + 1, f"Fast cam must run Shadow on f={f}!"
            # Keep WAO pos within < 48u of last center so pos_cut doesn't mask non-starvation guard
            wrf32(mem, pos_va + 0, 35.0 + float(f - 260) * 0.05); wrf32(mem, pos_va + 4, 0.0); wrf32(mem, pos_va + 8, 20.0)
            c.x[0] = wao_obj; c.x[1] = pos_va; lib.hle_perf_worldao_set_center(ctypes.byref(c))
            c.x[0] = wao_obj; lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
            mem[env_probes + 0x1b0] = 0; mem[env_probes + 0x1b1] = 7
            c.x[0] = env_mgr; c.x[3] = env_cam; lib.acnh_perf_gate_envmap(ctypes.byref(c))
            if lib.mock_get_wao_draw_calls() > wao_pre:
                wao_fast_frames.append(f)
            if lib.mock_get_envmap_calls() > env_pre:
                env_fast_frames.append(f)
        assert wao_fast_frames == [487], f"WorldAoMap starved or ran too early under fast cam: {wao_fast_frames}"
        assert env_fast_frames == [375], f"EnvMap starved or ran too early under fast cam: {env_fast_frames}"

        # Reverse-order test (setCenter BEFORE DepthShadow::calc) + player stops moving next frame:
        # On f=727 (487 + 240 = 727, Shadow-ON, odd, 727%3==1): setCenter BEFORE DepthShadow::calc -> drawImpl defers!
        # Player stops completely (static cadence 480), yet deferred WAO flushes cleanly on next Shadow-OFF slot-1 frame (f=730)!
        for f in range(496, 727):
            lib.acnh_perf_on_frame_end(f, 1100, 38_000_000)
            lib.acnh_perf_update_live_camera(cam_x, 20.0, 50.0, cam_x, 0.0, 0.0, 1,0,0,-cam_x, 0,1,0,0, 0,0,1,-50.0)
            c.x[0] = ds_obj; c.x[1] = view_mtx; c.x[2] = proj_mtx; lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
            c.x[0] = ds_obj; c.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
        # f=727: Shadow runs (odd, streak=1), WAO elapsed = 727 - 487 = 240 (moving pos)!
        lib.acnh_perf_on_frame_end(727, 1100, 38_000_000)
        lib.acnh_perf_update_live_camera(cam_x, 20.0, 50.0, cam_x, 0.0, 0.0, 1,0,0,-cam_x, 0,1,0,0, 0,0,1,-50.0)
        wao_pre85 = lib.mock_get_wao_draw_calls()
        # Call setCenter BEFORE DepthShadow::calc!
        wrf32(mem, pos_va + 0, 55.0); wrf32(mem, pos_va + 4, 0.0); wrf32(mem, pos_va + 8, 20.0)
        c.x[0] = wao_obj; c.x[1] = pos_va; lib.hle_perf_worldao_set_center(ctypes.byref(c))
        c.x[0] = ds_obj; c.x[1] = view_mtx; c.x[2] = proj_mtx; lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
        c.x[0] = ds_obj; c.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
        c.x[0] = wao_obj; lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        assert lib.mock_get_wao_draw_calls() == wao_pre85, "WorldAoMap drawImpl must defer on Shadow-ON f=727!"
        # f=728..730: player completely static (same pos 55.0); f=728 (Shadow-OFF, slot 2) defers, f=729 (Shadow-ON, slot 0) defers,
        # f=730 (Shadow-OFF, slot 1) flushes deferred WAO cleanly!
        for f in (728, 729, 730):
            lib.acnh_perf_on_frame_end(f, 1100, 38_000_000)
            lib.acnh_perf_update_live_camera(cam_x, 20.0, 50.0, cam_x, 0.0, 0.0, 1,0,0,-cam_x, 0,1,0,0, 0,0,1,-50.0)
            c.x[0] = ds_obj; c.x[1] = view_mtx; c.x[2] = proj_mtx; lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
            c.x[0] = ds_obj; c.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
            c.x[0] = wao_obj; c.x[1] = pos_va; lib.hle_perf_worldao_set_center(ctypes.byref(c))
            c.x[0] = wao_obj; lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        assert lib.mock_get_wao_draw_calls() == wao_pre85 + 1, "Deferred WorldAoMap must flush on next Shadow-OFF WAO slot (f=730)!"

        # Camera-cut bypass: on a Shadow-ON frame (f=731) with camera cut (> 5u jump), BOTH WAO & EnvMap run immediately!
        lib.acnh_perf_on_frame_end(731, 1100, 38_000_000)
        cam_x += 10.0  # > 5.0u camera cut!
        lib.acnh_perf_update_live_camera(cam_x, 20.0, 50.0, cam_x, 0.0, 0.0, 1,0,0,-cam_x, 0,1,0,0, 0,0,1,-50.0)
        shd_c = lib.mock_get_shadow_calls()
        wao_c = lib.mock_get_wao_draw_calls()
        env_c = lib.mock_get_envmap_calls()
        c.x[0] = ds_obj; c.x[1] = view_mtx; c.x[2] = proj_mtx; lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
        c.x[0] = ds_obj; c.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
        c.x[0] = wao_obj; c.x[1] = pos_va; lib.hle_perf_worldao_set_center(ctypes.byref(c))
        c.x[0] = wao_obj; lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        mem[env_probes + 0x1b0] = 0; mem[env_probes + 0x1b1] = 7
        c.x[0] = env_mgr; c.x[3] = env_cam; lib.acnh_perf_gate_envmap(ctypes.byref(c))
        assert lib.mock_get_shadow_calls() == shd_c + 1
        assert lib.mock_get_wao_draw_calls() == wao_c + 1, "Camera cut must bypass phase-lock for WorldAoMap!"
        assert lib.mock_get_envmap_calls() == env_c + 1, "Camera cut must bypass phase-lock for EnvMap!"
        print("[PASS] Test 20: Strict Phase-Lock + L4 frame%3 Stagger (0 Shadow/WAO/EnvMap collisions, non-starvation, reverse-order flush, cam-cut bypass)")

        # ---- Test 21: High-Pressure Interior (perf_interior_pressure) vs Light Interior (pres < 0.45)
        #               + scene_3d_draw_threshold=55 alignment + no-op fast-returns
        #   Part A: Light interior (draws=85, 24ms -> pres=0.00 < 0.45):
        #     ALL 11 pressure-gated interior hooks (wthr, wbb, senv, skyd(0), out, mcull, msync, pcloth,
        #     sndupd, comp, skel, act) + existing 6 (shd, env, wao, ssao, refl) MUST have 0 skips!
        #     Meanwhile pure exact-input sky cache (draws>=55) & no-op fast-returns (skyd mode!=0/0xd,
        #     out [x0+0x90]==0/[[x0+0x90]+8]==0) work cleanly, and gate_proc_grass stays OFF!
        #   Part B: High-pressure interior (draws=85, 55ms -> pres>=0.65; plus draws=55 threshold check):
        #     ALL 12 previously-starved CPU hooks + 6 aligned interior hooks actively skip while keeping
        #     foreground cloth <=16u, foreground actors <=35u, foreground skel <=26u, and proc_grass 100% full-rate!
        lib.mock_reset()
        lib.acnh_perf_init()
        c = make_cpu()
        ctypes.memset(mem_ptr, 0, 0x1c0000)

        # Shared guest structs for Test 21
        wthr_va  = 0x40000
        wr32(mem, wthr_va + 0x651d8, 0x20261204); mem[wthr_va + 0x651dc] = 15; wrf32(mem, wthr_va + 0x653cc, 1.5)
        sky_va   = 0x34000
        senv_va  = 0x3d000
        skyd_va  = 0x3c000
        out_va   = 0x3b000; out_sub = 0x3b200
        wr64(mem, out_va + 0x90, out_sub); mem[out_sub + 8] = 1
        out_null = 0x3b400; out_zero = 0x3b440; out_zsub = 0x3b500
        wr64(mem, out_null + 0x90, 0)
        wr64(mem, out_zero + 0x90, out_zsub); mem[out_zsub + 8] = 0

        # msync static model + mcull visible model
        xf_vtbl21 = 0x80500
        wr64(mem, xf_vtbl21 + 0x188, 0x0102e580); wr64(mem, xf_vtbl21 + 0x190, 0x010262f0)
        mc21_ms = 0x81000; xf21_ms = 0x82000; mdl21_ms = 0x83000
        wr64(mem, mc21_ms + 0x8a8, mdl21_ms)
        wr64(mem, xf21_ms + 0x00, xf_vtbl21)
        wrf32(mem, xf21_ms + 0x278, 5.0); wrf32(mem, xf21_ms + 0x2a0, 1.0); wrf32(mem, xf21_ms + 0x2a4, 1.0); wrf32(mem, xf21_ms + 0x2a8, 1.0)
        mc21_cul = 0x60000; act21_cul = 0x62000; xf21_cul = 0x62400
        wr32(mem, mc21_cul + 0x8f8, 0x202)  # prev_vis=1 | main_vis=1
        wr64(mem, mc21_cul + 0x48, act21_cul); wr64(mem, act21_cul + 0x68, xf21_cul)
        wrf32(mem, xf21_cul + 0x278, 10.0); wrf32(mem, xf21_cul + 0x280, 0.0)

        # Phive cloth: foreground on-screen (5u -> 30Hz) & off-camera behind-cam (z=70, nz=-20 -> throttled!)
        pcl_fg = 0x91000; pmd_fg = 0x91400
        pcl_bg = 0x92000; pmd_bg = 0x92400
        wrf32(mem, pmd_fg + 0x244, 5.0);  wrf32(mem, pmd_fg + 0x254, 0.0); wrf32(mem, pmd_fg + 0x264, 0.0)
        wrf32(mem, pmd_bg + 0x244, 0.0);  wrf32(mem, pmd_bg + 0x254, 0.0); wrf32(mem, pmd_bg + 0x264, 70.0)

        # SoundMgr
        snd21_mgr = 0x10000; snd21_ctx = 0x05000
        wr32(mem, snd21_mgr + 0x1a96d4, 0); wr32(mem, snd21_mgr + 0x1a96d8, 0)
        mem[snd21_mgr + 0x215eb] = 0; mem[snd21_ctx + 0] = 1; mem[snd21_ctx + 1] = 1

        # Component (Clock P2 on foreground non-staggered actor), Actor (far Tier-A), Skeleton (far off-cam)
        comp21 = 0x70040; act21 = 0x71000; xf21_a = 0x71400
        wr32(mem, act21 + 0x150, 1); wr32(mem, act21 + 0x15c, 9)  # Tier-A StructureActor
        wr64(mem, act21 + 0x68, xf21_a)
        wrf32(mem, xf21_a + 0x278, 0.0); wrf32(mem, xf21_a + 0x280, 70.0)  # behind-cam nz=-20
        act21_fg = 0x71800; xf21_fg = 0x71c00
        wr32(mem, act21_fg + 0x150, 1); wr32(mem, act21_fg + 0x15c, 9)
        wr64(mem, act21_fg + 0x68, xf21_fg)
        wrf32(mem, xf21_fg + 0x278, 10.0); wrf32(mem, xf21_fg + 0x280, 0.0)  # foreground 10u <= 35u
        wr64(mem, comp21 + 0x48, act21_fg)  # actor phase stays 30Hz -> Clock P2 component gate owns 6Hz cadence!

        # Shadow, EnvMap, WorldAO, SSAO, Refl (for draws=55 alignment check)
        ds21 = 0x10800; casc21 = 0x12000; vm21 = 0x13000; pm21 = 0x13100
        wr64(mem, ds21 + 0x378, casc21)
        env21_mgr = 0x18000; env21_pr = 0x19000; env21_cam = 0x1a000
        mem[env21_mgr + 8] = 0x04; mem[env21_mgr + 0xb] = 1
        wr32(mem, env21_mgr + 0xd80, 1); wr64(mem, env21_mgr + 0xd88, env21_pr); wr64(mem, env21_pr + 0x160, 0x20000)
        wao21 = 0x28000; pos21 = 0x29000
        wrf32(mem, pos21 + 0, 5.0); wrf32(mem, pos21 + 4, 0.0); wrf32(mem, pos21 + 8, 5.0)
        view21 = 0xa0000
        dt30 = 1.0 / 30.0

        # ---- Part A: Light Interior (draws=85, 24ms -> pres=0.00 < 0.45) over 40 frames (1..40) ----
        for f in range(1, 41):
            lib.acnh_perf_on_frame_end(f, 85, 24_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            c.x[0] = sky_va; set_vf32(c, 0, 0.3); set_vf32(c, 1, 0.6); set_vf32(c, 2, 0.2)
            lib.acnh_perf_gate_sky_atmo(ctypes.byref(c))
            c.x[0] = wthr_va; lib.acnh_perf_gate_weather_clear(ctypes.byref(c))
            c.x[0] = 0;       lib.acnh_perf_gate_weather_bb(ctypes.byref(c))
            c.x[0] = senv_va; lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c))
            c.x[0] = skyd_va; c.x[1] = 0;   lib.acnh_perf_gate_skydome(ctypes.byref(c))
            c.x[0] = skyd_va; c.x[1] = 0xd; lib.acnh_perf_gate_skydome(ctypes.byref(c))
            c.x[0] = skyd_va; c.x[1] = 3;   lib.acnh_perf_gate_skydome(ctypes.byref(c))  # no-op fast-return
            c.x[0] = out_va;   lib.acnh_perf_gate_field_outside(ctypes.byref(c))
            c.x[0] = out_null; lib.acnh_perf_gate_field_outside(ctypes.byref(c))        # no-op fast-return
            c.x[0] = out_zero; lib.acnh_perf_gate_field_outside(ctypes.byref(c))        # no-op fast-return
            c.x[0] = mc21_ms; c.x[1] = xf21_ms; lib.hle_perf_model_sync_transform(ctypes.byref(c))
            c.x[0] = mc21_cul; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
            c.x[0] = pcl_fg; c.x[1] = pmd_fg; set_vf32(c, 0, dt30); lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
            c.x[0] = pcl_bg; c.x[1] = pmd_bg; set_vf32(c, 0, dt30); lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
            c.x[0] = snd21_mgr; c.x[1] = snd21_ctx; lib.hle_perf_sound_mgr_calc(ctypes.byref(c))
            c.x[0] = 0x3a000; lib.acnh_perf_gate_proc_grass(ctypes.byref(c))
            assert not lib.acnh_perf_should_skip_component(ctypes.byref(c), comp21, 0x0102f5f0, 2)
            assert not lib.acnh_perf_should_stagger_skel_distant_rig(0x40080, 0.0, 0.0, 70.0, True)
            assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, act21, 0)
            c.x[0] = ds21; c.x[1] = vm21; c.x[2] = pm21; lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
            c.x[0] = ds21; c.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
            mem[env21_pr + 0x1b0] = 0; mem[env21_pr + 0x1b1] = 7
            c.x[0] = env21_mgr; c.x[3] = env21_cam; lib.acnh_perf_gate_envmap(ctypes.byref(c))
            c.x[0] = wao21; c.x[1] = pos21; lib.hle_perf_worldao_set_center(ctypes.byref(c))
            c.x[0] = wao21; lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
            c.x[0] = 0xa1000; c.x[1] = 0xa2000; c.x[2] = view21; c.x[3] = 0xa3000; lib.hle_perf_ssao_draw(ctypes.byref(c))
            c.x[0] = 0xa1000; c.x[1] = view21; lib.hle_perf_ssao_release(ctypes.byref(c))
            c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view21; lib.hle_perf_planar_refl_draw(ctypes.byref(c))
            c.x[0] = 0xa4000; c.x[1] = view21; lib.hle_perf_planar_refl_release(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.pressure == 0.0, f"Expected pres=0.0 on 24ms light interior, got {st.pressure}"
        assert st.sky_atmo_skips >= 18, f"Pure exact-input sky cache must activate in draws>=55 interior: {st.sky_atmo_skips}"
        assert lib.mock_get_skydome_calls() == 80, f"skyd(mode=3) must fast-return without calling orig: {lib.mock_get_skydome_calls()}"
        assert lib.mock_get_outside_calls() == 40, f"out(dead) must fast-return without calling orig: {lib.mock_get_outside_calls()}"
        # Wave Q4 G1 + Arch 1 Rank 1: 3D interior (draws=85, pres=0.0) intentionally runs 6Hz Weather/SkyEnv
        # (24 skips / 30 post-warmup frames) and permanent G1 SSAO cut (30 skips), while all 14 other gates stay 0!
        assert st.weather_skips == 24 and st.wthr_bb_skips == 24 and st.sky_env_skips == 24 and st.ssao_skips == 30, (
            f"Wave Q4 3D interior gates unexpected: w={st.weather_skips} wb={st.wthr_bb_skips} "
            f"sky={st.sky_env_skips} ssao={st.ssao_skips}"
        )
        for zero_field in (
            "skydome_skips", "outside_skips",
            "msync_skips", "model_cull_skips", "phive_cloth_skips", "sound_update_skips",
            "comp_skips", "skel_skips", "actor_phase_skips", "procgrass_skips",
            "shadow_skips", "envmap_skips", "worldao_skips", "refl_skips",
        ):
            assert getattr(st, zero_field) == 0, f"Light interior (pres=0.0) leaked skips in {zero_field}: {getattr(st, zero_field)}"

        # ---- Part B: High-Pressure Interior (draws=57 in [55..59] & draws=85, 55ms -> pres=1.00 >= 0.65) ----
        # Ramp pressure to 1.00 over frames 41..56, then measure over frames 57..106 (50 frames)!
        for f in range(41, 57):
            lib.acnh_perf_on_frame_end(f, 57, 55_000_000)  # draws=57 tests scene_3d_draw_threshold=55 alignment!
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.pressure >= 0.95, f"Failed to ramp interior pressure: {st.pressure}"
        pcl_fg_runs = 0
        skyd_orig_pre = lib.mock_get_skydome_calls()
        for f in range(57, 107):  # 50 frames alternating draws=57 and draws=85 at 55 ms (pres=1.00)
            dr = 57 if (f & 1) else 85
            lib.acnh_perf_on_frame_end(f, dr, 55_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            c.x[0] = sky_va; set_vf32(c, 0, 0.3); set_vf32(c, 1, 0.6); set_vf32(c, 2, 0.2)
            lib.acnh_perf_gate_sky_atmo(ctypes.byref(c))
            c.x[0] = wthr_va; lib.acnh_perf_gate_weather_clear(ctypes.byref(c))
            c.x[0] = 0;       lib.acnh_perf_gate_weather_bb(ctypes.byref(c))
            c.x[0] = senv_va; lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c))
            c.x[0] = skyd_va; c.x[1] = 0;   lib.acnh_perf_gate_skydome(ctypes.byref(c))
            c.x[0] = skyd_va; c.x[1] = 0xd; lib.acnh_perf_gate_skydome(ctypes.byref(c))
            c.x[0] = skyd_va; c.x[1] = 5;   lib.acnh_perf_gate_skydome(ctypes.byref(c))
            c.x[0] = out_va;   lib.acnh_perf_gate_field_outside(ctypes.byref(c))
            c.x[0] = mc21_ms; c.x[1] = xf21_ms; lib.hle_perf_model_sync_transform(ctypes.byref(c))
            c.x[0] = mc21_cul; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
            b_pcl = lib.mock_get_pcloth_calls()
            c.x[0] = pcl_fg; c.x[1] = pmd_fg; set_vf32(c, 0, dt30); lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
            pcl_fg_runs += lib.mock_get_pcloth_calls() - b_pcl
            c.x[0] = pcl_bg; c.x[1] = pmd_bg; set_vf32(c, 0, dt30); lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
            c.x[0] = snd21_mgr; c.x[1] = snd21_ctx; lib.hle_perf_sound_mgr_calc(ctypes.byref(c))
            c.x[0] = 0x3a000; lib.acnh_perf_gate_proc_grass(ctypes.byref(c))
            lib.acnh_perf_should_skip_component(ctypes.byref(c), comp21, 0x0102f5f0, 2)
            lib.acnh_perf_should_stagger_skel_distant_rig(0x40080, 0.0, 0.0, 70.0, True)
            assert not lib.acnh_perf_should_stagger_skel_distant_rig(0x40040, 10.0, 0.0, 0.0, True), "FG skel <=26u staggered!"
            lib.acnh_perf_should_skip_actor_phase(mem_ptr, act21, 0)
            assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, act21_fg, 0), "FG actor <=35u staggered!"
            c.x[0] = ds21; c.x[1] = vm21; c.x[2] = pm21; lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
            c.x[0] = ds21; c.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
            mem[env21_pr + 0x1b0] = 0; mem[env21_pr + 0x1b1] = 7
            c.x[0] = env21_mgr; c.x[3] = env21_cam; lib.acnh_perf_gate_envmap(ctypes.byref(c))
            c.x[0] = wao21; c.x[1] = pos21; lib.hle_perf_worldao_set_center(ctypes.byref(c))
            c.x[0] = wao21; lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
            c.x[0] = 0xa1000; c.x[1] = 0xa2000; c.x[2] = view21; c.x[3] = 0xa3000; lib.hle_perf_ssao_draw(ctypes.byref(c))
            c.x[0] = 0xa1000; c.x[1] = view21; lib.hle_perf_ssao_release(ctypes.byref(c))
            c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view21; lib.hle_perf_planar_refl_draw(ctypes.byref(c))
            c.x[0] = 0xa4000; c.x[1] = view21; lib.hle_perf_planar_refl_release(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert pcl_fg_runs == 50, f"Foreground Phive cloth <=16u must stay 100% 30Hz in interior, got {pcl_fg_runs}/50"
        assert st.procgrass_skips == 0, f"gate_proc_grass must stay OFF (0 skips), got {st.procgrass_skips}"
        assert st.weather_skips == st.wthr_bb_skips and st.weather_skips >= 35, (
            f"wthr & wbb must stay 1:1 lockstepped at 6Hz in high-pressure interior: wthr={st.weather_skips}, wbb={st.wthr_bb_skips}"
        )
        assert st.sky_env_skips >= 35, f"senv interior 6Hz not active: {st.sky_env_skips}"
        assert st.skydome_skips == 0, f"skyd(0) default gate_skydome=false must never skip (prevents sky cloud 6Hz flicker!), got {st.skydome_skips}"
        assert lib.mock_get_skydome_calls() - skyd_orig_pre == 100, f"skyd(0xd)=50 + skyd(0)=50 expected 100 orig calls (w1==5 fast-returned), got {lib.mock_get_skydome_calls() - skyd_orig_pre}"
        assert st.outside_skips >= 45, f"out interior 1.875Hz (mask=15) expected >=45/50 skips, got {st.outside_skips}"
        assert st.msync_skips >= 40, f"msync Tier-1 static skip not active in high-pressure interior: {st.msync_skips}"
        assert st.model_cull_skips >= 20, f"mcull not active in high-pressure interior: {st.model_cull_skips}"
        assert st.phive_cloth_skips >= 20, f"pcloth distant >16u not active in high-pressure interior: {st.phive_cloth_skips}"
        assert st.sound_update_skips == 0, f"Wave A default gate_sound_update=false must never skip in interior, got {st.sound_update_skips}"
        assert st.comp_skips >= 30, f"comp not active in high-pressure interior: {st.comp_skips}"
        assert st.skel_skips >= 30, f"skel distant/off-cam not active in high-pressure interior: {st.skel_skips}"
        assert st.actor_phase_skips >= 30, f"act off-cam not active in high-pressure interior: {st.actor_phase_skips}"
        # Verify draws=55..59 alignment on interior hooks (env, wao, out, ssao, refl) and every-frame default shadows (shd=0 skips)
        assert st.shadow_skips == 0 and st.shadow_calc_skips == 0, f"Default DepthShadow must run every frame (0 skips): {st.shadow_skips}/{st.shadow_calc_skips}"
        assert st.envmap_skips >= 40, f"env draws=57 alignment failed: {st.envmap_skips}"
        assert st.worldao_skips >= 40, f"wao draws=57 alignment failed: {st.worldao_skips}"
        assert st.ssao_skips >= 30, f"ssao draws=57 alignment failed: {st.ssao_skips}"
        assert st.refl_skips == 0, f"Wave Q6 default gate_planar_refl=false must not cut PlanarRefl (got {st.refl_skips} skips)"
        print("[PASS] Test 21: High-pressure interior (perf_interior_pressure, draws=55..85) vs light interior (pres=0.0 -> 0 skips) + no-op fast-returns")

        # ---- Test 22: Wave 71 Regression Suite
        #   22a. Default config runs DepthShadow every frame (0 skips) on dense Island & static interior,
        #        and perf_shadow_phase_lock_defer() short-circuits immediately.
        #   22b. Opt-in gate_depth_shadow uses Core-1 local shadow_local_frame so async Core-0 cur_frame
        #        advances between calc and draw NEVER desync calc/draw!
        #   22c. Single-frame draw burst (600 -> 1400 -> 600) does NOT flip acnh_perf_should_cull_small_shadow()
        #        or acnh_perf_should_cull_small_prop()!
        #   22d. High Island pressure (dense_island_latched && pres>=0.75 pcloth / >=0.80 skel/mcull/msync):
        #        tightened PhiveCloth (30Hz rapid player <=4u / 15Hz close / 10Hz <=22u NPC / 5Hz >22u or off-cam
        #        with conserved dt), skel (14u fg / 20u off-cam 7.5 Hz), mcull (stationary dirty visible
        #        distant >14u cached, <=14u shielded), msync Tier-2 (3.75 Hz off-cam >=14u invisible).
        #   22e. mcull Path B cam_drift_epoch / proved_drift_epoch O(1) cache hit (< 3u drift) & invalidation (>= 3u drift).
        lib.mock_reset()
        lib.acnh_perf_init()  # DEFAULT config!
        c = make_cpu()
        ds22 = 0x10000; casc22 = 0x12000; vm22 = 0x13000; pm22 = 0x13100
        wr64(mem, ds22 + 0x378, casc22)
        for i in range(12):
            wrf32(mem, vm22 + i * 4, float(i))
            wrf32(mem, casc22 + 0x320 + i * 4, float(i))
        for i in range(4):
            wrf32(mem, pm22 + i * 4, float(i + 12))
            wrf32(mem, casc22 + 0x350 + i * 4, float(i + 12))
        # 22a: Dense Island (draws=1100, 45ms) + high-pressure static interior (draws=85, 45ms): 0 shadow skips!
        for f in range(1, 51):
            dr = 1100 if f <= 30 else 85
            lib.acnh_perf_on_frame_end(f, dr, 45_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            c.x[0] = ds22; c.x[1] = vm22; c.x[2] = pm22
            lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
            assert not lib.acnh_perf_is_shadow_skipped(), "Default config must NEVER set shadow_skip_active!"
            c.x[0] = ds22; c.x[30] = 0x02b264e8
            lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.shadow_runs == 50 and st.shadow_skips == 0, f"22a FAIL: default shadow skipped {st.shadow_skips}x!"
        # Wave W5.6: Permanent crisp outdoor shadows (gate_depth_shadow_off defaults False):
        # BOTH DepthShadow::draw and DepthShadow::calc run 50/50 (0 skips)!
        assert st.shadow_calc_runs == 50 and st.shadow_calc_skips == 0, (
            f"22a FAIL: expected 50 runs / 0 calc skips under default permanent shadows, got {st.shadow_calc_runs}/{st.shadow_calc_skips}"
        )
        # Also verify under default config that perf_shadow_phase_lock_defer() short-circuits
        # while Wave B2 L4 separates EnvMap (f=24, %3==0) and WorldAoMap (Cut B1 2f warmup + Q6 G5 cadence 36 -> f=40, %3==1) with ZERO collision!
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.mock_set_wao_snap(True)
        wao22 = 0x28000; pos22 = 0x29000
        env22_m = 0x18000; env22_p = 0x19000; env22_c = 0x1a000
        ctypes.memset(mem_ptr + env22_m, 0, 0x1000); ctypes.memset(mem_ptr + env22_p, 0, 0x400)
        mem[env22_m + 8] = 0x04; mem[env22_m + 0xb] = 1
        wr32(mem, env22_m + 0xd80, 1); wr64(mem, env22_m + 0xd88, env22_p)
        wr64(mem, env22_p + 0x160, 0x20000); wr64(mem, env22_p + 0x170, 0)
        for f in range(1, 246):
            lib.acnh_perf_on_frame_end(f, 1100, 42_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            c.x[0] = ds22; c.x[1] = vm22; c.x[2] = pm22; lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
            c.x[0] = ds22; c.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
            wrf32(mem, pos22 + 0, 10.0 + float(f) * 0.1); wrf32(mem, pos22 + 4, 0.0); wrf32(mem, pos22 + 8, 20.0)
            wao_b22 = lib.mock_get_wao_draw_calls()
            env_b22 = lib.mock_get_envmap_calls()
            c.x[0] = wao22; c.x[1] = pos22; lib.hle_perf_worldao_set_center(ctypes.byref(c))
            c.x[0] = wao22; lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
            mem[env22_p + 0x1b0] = 0; mem[env22_p + 0x1b1] = 7
            c.x[0] = env22_m; c.x[3] = env22_c; lib.acnh_perf_gate_envmap(ctypes.byref(c))
            if f == 192:
                assert lib.mock_get_envmap_calls() == env_b22 + 1, "22a FAIL: EnvMap missed slot-0 f=192!"
                assert lib.mock_get_wao_draw_calls() == wao_b22, "22a FAIL: WorldAoMap collided with EnvMap on f=192!"
            if f == 244:
                assert lib.mock_get_wao_draw_calls() == wao_b22 + 1, "22a FAIL: WorldAoMap missed slot-1 f=244!"
                assert lib.mock_get_envmap_calls() == env_b22, "22a FAIL: EnvMap collided with WorldAoMap on f=244!"

        # 22b: Opt-in gate_depth_shadow Core-1 shadow_local_frame anti-desync under Core-0 cur_frame skew!
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.mock_enable_shadow_gate_15hz()
        for f in range(1, 11):
            lib.acnh_perf_on_frame_end(f, 1100, 45_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            c.x[0] = ds22; c.x[1] = vm22; c.x[2] = pm22; lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
            c.x[0] = ds22; c.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
        # Post-warmup: bump cur_frame BETWEEN calc and draw on EVERY frame!
        cur_f = 11
        for step in range(20):
            lib.acnh_perf_on_frame_end(cur_f, 1100, 45_000_000)
            cur_f += 1
            sc_pre = lib.mock_get_shdcalc_calls()
            sd_pre = lib.mock_get_shadow_calls()
            c.x[0] = ds22; c.x[1] = vm22; c.x[2] = pm22
            lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
            # Simulate Core 0 advancing cur_frame mid-frame before Core 1's DepthShadow::draw!
            lib.acnh_perf_on_frame_end(cur_f, 1100, 45_000_000)
            cur_f += 1
            c.x[0] = ds22; c.x[30] = 0x02b264e8
            lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
            calc_ran = lib.mock_get_shdcalc_calls() - sc_pre
            draw_ran = lib.mock_get_shadow_calls() - sd_pre
            assert calc_ran == draw_ran, f"22b FAIL: shadow calc/draw desynced under async cur_frame bump at step {step}: {calc_ran}/{draw_ran}"
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.shadow_calc_skips == 10 and st.shadow_skips == 10, f"22b expected 10/10 lockstep skips, got {st.shadow_calc_skips}/{st.shadow_skips}"

        # 22c: Single-frame draw burst (450 -> 1400 -> 450, crossing Cut B2 520 latch floor) MUST NOT flip prop/shadow cull!
        lib.mock_reset()
        lib.acnh_perf_init()
        fr22 = 0x24000
        for off in range(0, 0x144, 4):
            wrf32(mem, fr22 + off, 0.0)
        wrf32(mem, fr22 + 0x00, 1.0); wrf32(mem, fr22 + 0x14, 1.0); wrf32(mem, fr22 + 0x28, 1.0); wrf32(mem, fr22 + 0xe4, 300.0)
        # Steady 450 draws at high pressure (< 520 prop_dense_latched & < 550 base_island_latched -> 0 culls)
        for f in range(1, 31):
            lib.acnh_perf_on_frame_end(f, 450, 42_000_000)
        probes_22c = [(-30.0, 3.0), (-45.0, 4.5), (-60.0, 3.5), (-85.0, 4.0)]
        before_shd = [lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr22, 0.0, 0.0, z, r) for z, r in probes_22c]
        before_prp = [lib.acnh_perf_should_cull_small_prop(mem_ptr, fr22, 0.0, 0.0, z, r) for z, r in probes_22c]
        assert before_shd == [False, False, False, False], f"Unexpected baseline shadow cull vector: {before_shd}"
        # Single-frame WorldAoMap draw burst: 450 -> 1400 -> 450 (draws_ema=592.5 >= 520 for 1f < 4f streak!)
        lib.acnh_perf_on_frame_end(31, 1400, 42_000_000)
        burst_shd = [lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr22, 0.0, 0.0, z, r) for z, r in probes_22c]
        burst_prp = [lib.acnh_perf_should_cull_small_prop(mem_ptr, fr22, 0.0, 0.0, z, r) for z, r in probes_22c]
        assert burst_shd == before_shd, f"22c FAIL: 1-frame 1400 burst flipped small_shadow cull! {before_shd} -> {burst_shd}"
        assert burst_prp == before_prp, f"22c FAIL: 1-frame 1400 burst flipped small_prop cull! {before_prp} -> {burst_prp}"
        lib.acnh_perf_on_frame_end(32, 450, 42_000_000)
        after_shd = [lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr22, 0.0, 0.0, z, r) for z, r in probes_22c]
        after_prp = [lib.acnh_perf_should_cull_small_prop(mem_ptr, fr22, 0.0, 0.0, z, r) for z, r in probes_22c]
        assert after_shd == before_shd and after_prp == before_prp, "22c FAIL: post-burst cull flipped!"

        # 22d: High Island pressure (dense_island_latched && pres >= 0.75 pcloth / >= 0.80 skel/mcull/msync) CPU cuts
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.acnh_perf_apply_cfg_buf(b"cpu_governor=0\n")  # Isolate Wave 71 baseline cuts (gov 0..3 tested in Test 27)
        ctypes.memset(mem_ptr + 0x90000, 0, 0x10000)
        # Ramp draws=950, 45ms -> warmup=0, pres=1.0, dense_island_latched=True!
        for f in range(1, 30):
            lib.acnh_perf_on_frame_end(f, 950, 45_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        # PhiveCloth under high Island pressure (pres >= 0.75 && dense_island_latched):
        #   - ALL visible on-screen cloth (4u, 10u, 21u, 25u on-screen): 30 Hz (NEVER throttle visible Verlet cloth!)
        #   - Strictly off-camera cloth (behind camera z=75, nz=-25): 5 Hz (cadence 6, 5/30 runs)!
        cl_pl  = 0x91000; md_pl  = 0x91400; wrf32(mem, md_pl  + 0x244, 4.0)
        cl_np  = 0x91800; md_np  = 0x91c00; wrf32(mem, md_np  + 0x244, 10.0)
        cl_np2 = 0x92800; md_np2 = 0x92c00; wrf32(mem, md_np2 + 0x244, 21.0)
        cl_of  = 0x92000; md_of  = 0x92400; wrf32(mem, md_of  + 0x264, 75.0)
        dt_base = 1.0 / 30.0
        for f in range(30, 34):  # 4-frame per-cloth warmup
            lib.acnh_perf_on_frame_end(f, 950, 45_000_000)
            for cl, md in ((cl_pl, md_pl), (cl_np, md_np), (cl_np2, md_np2), (cl_of, md_of)):
                c.x[0] = cl; c.x[1] = md; set_vf32(c, 0, dt_base)
                lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
        r_pl = r_np = r_np2 = r_of = 0
        t_pl = t_np = t_of = 0.0
        for f in range(34, 64):  # 30 frames (LCM of 2, 3, 6 = 6 -> x5)
            lib.acnh_perf_on_frame_end(f, 950, 45_000_000)
            for cl, md, tag in ((cl_pl, md_pl, "pl"), (cl_np, md_np, "np"), (cl_np2, md_np2, "np2"), (cl_of, md_of, "of")):
                b = lib.mock_get_pcloth_calls()
                c.x[0] = cl; c.x[1] = md; set_vf32(c, 0, dt_base)
                lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
                if lib.mock_get_pcloth_calls() > b:
                    got = lib.mock_get_pcloth_last_dt()
                    if tag == "pl":
                        r_pl += 1; t_pl += got; assert abs(got - dt_base) < 1e-6
                    elif tag == "np":
                        r_np += 1; t_np += got; assert abs(got - dt_base) < 1e-6
                    elif tag == "np2":
                        r_np2 += 1; assert abs(got - dt_base) < 1e-6
                    else:
                        r_of += 1; t_of += got; assert got <= 1.0 / 5.0 + 1e-5
        assert r_pl  == 30, f"22d FAIL: on-screen Player cloth MUST stay 30Hz (30/30), got {r_pl}"
        assert r_np  == 30, f"22d FAIL: on-screen NPC cloth (10u) MUST stay 30Hz (30/30), got {r_np}"
        assert r_np2 == 30, f"22d FAIL: on-screen NPC cloth (21u) MUST stay 30Hz (30/30), got {r_np2}"
        assert r_of  == 5,  f"22d FAIL: high-pressure Island off-cam cloth expected 5Hz (5/30), got {r_of}"
        # Rapid-motion close Player cloth (dist=3.5 <= 4.0u, cam.move_dist = 1.2 >= 0.8) upgrades to 30 Hz!
        r_pl_fast = 0
        for step in range(6):
            ff = 100 + step
            cx_f = float(step + 1) * 1.2
            lib.acnh_perf_on_frame_end(ff, 950, 45_000_000)
            lib.acnh_perf_update_live_camera(cx_f, 0.0, 50.0, cx_f, 0.0, 0.0, 1,0,0,-cx_f, 0,1,0,0, 0,0,1,-50.0)
            wrf32(mem, md_pl + 0x244, cx_f + 3.5)
            b = lib.mock_get_pcloth_calls()
            c.x[0] = cl_pl; c.x[1] = md_pl; set_vf32(c, 0, dt_base)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
            if lib.mock_get_pcloth_calls() > b:
                r_pl_fast += 1
        assert r_pl_fast == 6, f"22d FAIL: rapid-motion Player cloth (<=4u, move>=0.8) expected 30Hz (6/6), got {r_pl_fast}"
        # Reset camera to origin for skel / mcull checks (call update_live_camera on 2nd frame to clear move_dist -> 0.0)
        lib.acnh_perf_on_frame_end(107, 950, 45_000_000)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        lib.acnh_perf_on_frame_end(108, 950, 45_000_000)  # expire cam_cut_cooldown (2 -> 1)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        lib.acnh_perf_on_frame_end(109, 950, 45_000_000)  # expire cam_cut_cooldown (1 -> 0)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        # Skel under high Island pressure: ALL on-screen rigs (14u, 18u) ALWAYS 30 Hz; off-cam 25u (>20u) 7.5 Hz!
        lib.acnh_perf_on_frame_end(110, 950, 45_000_000)
        # First-seen runs for mid-bg & off-cam rigs
        assert not lib.acnh_perf_should_stagger_skel_distant_rig(0x41040, 18.0, 0.0, 0.0, True)
        assert not lib.acnh_perf_should_stagger_skel_distant_rig(0x41080, 0.0, 0.0, 75.0, True)  # nz=-25, dist=75>20
        sk_mid = sk_off = 0
        for f in range(111, 123):  # 12 frames
            lib.acnh_perf_on_frame_end(f, 950, 45_000_000)
            assert not lib.acnh_perf_should_stagger_skel_distant_rig(0x41000, 14.0, 0.0, 0.0, True), "Player/talking NPC <=14u staggered!"
            if lib.acnh_perf_should_stagger_skel_distant_rig(0x41040, 18.0, 0.0, 0.0, True): sk_mid += 1
            if lib.acnh_perf_should_stagger_skel_distant_rig(0x41080, 0.0, 0.0, 75.0, True): sk_off += 1
        assert sk_mid == 0, f"22d FAIL: on-screen 18u skel MUST stay 30Hz (0/12), got {sk_mid}"
        assert sk_off == 9, f"22d FAIL: dense Island off-cam >20u skel expected 7.5Hz (9/12), got {sk_off}"
        # mcull under high Island pressure: visible stationary (vel==0, xf_dirty==1) distant >14u caches, <=14u shielded!
        mc_d = 0x66000; act_d = 0x66800; xf_d = 0x66c00
        mc_n = 0x67000; act_n = 0x67800; xf_n = 0x67c00
        setup_mc(mc_d, act_d, xf_d, 20.0, 0.0, 0.0, prev_vis=1, main_vis=1, vel=0.0, dirty=1)
        setup_mc(mc_n, act_n, xf_n, 10.0, 0.0, 0.0, prev_vis=1, main_vis=1, vel=0.0, dirty=1)
        for f in range(123, 132):  # 8f mc_age warmup + 1 pos-cache seed
            lib.acnh_perf_on_frame_end(f, 950, 45_000_000)
            lib.mock_set_mcull_ret(0x55)
            c.x[0] = mc_d; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
            c.x[0] = mc_n; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
        mc_d_skips = mc_n_skips = 0
        for f in range(132, 144):  # 12 frames at static cam -> distant dirty-idle prop caches at 5 Hz (10/12 skips), near stays 30 Hz (0 skips)!
            lib.acnh_perf_on_frame_end(f, 950, 45_000_000)
            lib.mock_set_mcull_ret(0x55)
            c.x[0] = mc_d; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
            if c.x[0] == 1: mc_d_skips += 1
            c.x[0] = mc_n; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
            if c.x[0] == 1: mc_n_skips += 1
        assert mc_d_skips == 10, f"22d FAIL: dense Island stationary dirty distant prop expected 5Hz (10/12 skips), got {mc_d_skips}"
        assert mc_n_skips == 0,  f"22d FAIL: dense Island foreground <=14u dirty prop must stay 30Hz (0 skips), got {mc_n_skips}"

        # 22e: mcull Path B cam_drift_epoch / proved_drift_epoch O(1) fast-return cache (< 3u hit, >= 3u invalidate)!
        fr_slot  = 0x0f008  # ACNH_PERF_FRUSTUM_GOT_VA in standalone test harness
        fr_slotp = 0x100000
        fr_mgr   = 0x100100
        fr_sub   = 0x101000
        shd_hold = 0x103000
        shd_arr  = 0x106000
        shd_f    = 0x108000
        mc_pb    = 0x10a000; act_pb = 0x10ac00; xf_pb = 0x10b000; mdl_pb = 0x10b400
        ctypes.memset(mem_ptr + 0x100000, 0, 0x10000)
        wr64(mem, fr_slot, fr_slotp)
        wr64(mem, fr_slotp, fr_mgr)
        wr64(mem, fr_mgr + 0x58, fr_sub)
        wr64(mem, fr_mgr + 0x78, 0)  # no warp
        # Main frustum at fr_sub + 0x138: identity view shifted by z=-50 (nz = 50 - z), near=1, far=300
        f_main = fr_sub + 0x138
        wrf32(mem, f_main + 0x00, 1.0); wrf32(mem, f_main + 0x14, 1.0); wrf32(mem, f_main + 0x28, 1.0); wrf32(mem, f_main + 0x2c, -50.0)
        wrf32(mem, f_main + 0xe0, 1.0); wrf32(mem, f_main + 0xe4, 300.0)
        # Shadow holder at fr_sub + 0xe88 -> shd_cnt=1, shd_arr -> entry[0]+0x378 = shd_f -> 1 plane (+z - 60 > eff_r)
        wr64(mem, fr_sub + 0xe88, shd_hold)
        wr32(mem, shd_hold + 0x1a70, 1)
        wr64(mem, shd_hold + 0x1a78, shd_arr)
        wr64(mem, shd_arr + 0x378, shd_f)
        wr32(mem, shd_f + 0x438, 1)
        wrf32(mem, shd_f + 0x43c + 0x0, 0.0); wrf32(mem, shd_f + 0x43c + 0x4, 0.0)
        wrf32(mem, shd_f + 0x43c + 0x8, 1.0); wrf32(mem, shd_f + 0x43c + 0xc, 60.0)
        # Culled stationary model far behind camera: cz=150 (nz = -100 < 1 - 26; shadow d = 150 - 60 = 90 > 26)
        setup_mc(mc_pb, act_pb, xf_pb, 0.0, 0.0, 150.0, prev_vis=0, main_vis=0, vel=0.0, dirty=0)
        wr64(mem, mc_pb + 0x8a8, mdl_pb)
        wr64(mem, mdl_pb + 0x88, 0)
        wrf32(mem, mdl_pb + 0x290, 0.0); wrf32(mem, mdl_pb + 0x294, 0.0)
        wrf32(mem, mdl_pb + 0x298, 150.0); wrf32(mem, mdl_pb + 0x29c, 2.0)
        # Warmup 8f mc_age + 1f pos-cache seed (frames 144..152)
        for f in range(144, 153):
            lib.acnh_perf_on_frame_end(f, 950, 45_000_000)
            lib.mock_set_mcull_ret(0x55)
            c.x[0] = mc_pb; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
        # Pick guaranteed skip-phase frame (phase % 10 != 0) for mc_pb = 0x10a000 (>>6 = 0x4280 = 17024)
        # f=153: (17024 + 153) % 10 = 7 != 0 -> full dual-frustum proof runs & latches proved_drift_epoch!
        lib.acnh_perf_on_frame_end(153, 950, 45_000_000)
        lib.mock_set_mcull_ret(0x55)
        c.x[0] = mc_pb; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
        assert c.x[0] == 0, f"22e FAIL: Path B dual-frustum proof should skip (x0=0), got {c.x[0]}"
        # Break shadow array (shd_cnt=0) to prove O(1) cache bypasses frustum recompute while drift < 3.0u!
        wr32(mem, shd_hold + 0x1a70, 0)
        # f=155: drift camera by 1.0u (< 3.0u -> SAME cam_drift_epoch!): (17024 + 155) % 6 = 1 != 0 -> O(1) cache HIT!
        lib.acnh_perf_on_frame_end(155, 950, 45_000_000)
        lib.acnh_perf_update_live_camera(1.0, 0.0, 50.0, 1.0, 0.0, 0.0, 1,0,0,-1.0, 0,1,0,0, 0,0,1,-50.0)
        lib.mock_set_mcull_ret(0x55)
        c.x[0] = mc_pb; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
        assert c.x[0] == 0, f"22e FAIL: Path B O(1) proved_drift_epoch cache missed within <3u drift! got {c.x[0]}"
        # f=156: drift camera to x=3.1u (>= 3.0u from anchor 0.0 -> cam_drift_epoch BUMPS! move=2.1 < 2.2!):
        # (17024 + 156) % 6 = 2 != 0 -> cache invalidated -> falls back to full proof -> shd_cnt=0 fails -> calls orig (0x55)!
        lib.acnh_perf_on_frame_end(156, 950, 45_000_000)
        lib.acnh_perf_update_live_camera(3.1, 0.0, 50.0, 3.1, 0.0, 0.0, 1,0,0,-3.1, 0,1,0,0, 0,0,1,-50.0)
        lib.mock_set_mcull_ret(0x55)
        c.x[0] = mc_pb; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
        assert c.x[0] == 0x55, f"22e FAIL: Path B cache failed to invalidate on >=3u drift! got {c.x[0]}"
        # Restore shd_cnt=1 on f=157 (static, (17024+157)%10 = 1 != 0) -> re-proves cleanly & skips (x0=0)!
        wr32(mem, shd_hold + 0x1a70, 1)
        lib.acnh_perf_on_frame_end(157, 950, 45_000_000)
        lib.acnh_perf_update_live_camera(3.1, 0.0, 50.0, 3.1, 0.0, 0.0, 1,0,0,-3.1, 0,1,0,0, 0,0,1,-50.0)
        lib.mock_set_mcull_ret(0x55)
        c.x[0] = mc_pb; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
        assert c.x[0] == 0, f"22e FAIL: Path B failed to re-prove after epoch bump! got {c.x[0]}"
        wr64(mem, fr_slot, 0)  # clean up GOT slot
        print("[PASS] Test 22: Wave 71 regressions (default every-frame shadows, local shadow_local_frame lockstep, 600->1400->600 zero flicker, high-Island pcloth/skel/mcull + Path B cam_drift_epoch cache)")

        # ====================================================================
        # Wave B2 Test Suite (Tests 23-26): Zero-Twitch 4-Layer Shadow & L4 Stagger
        # ====================================================================

        # ---- Test 23: Wave B2 L1 Projected-Texel Small-Caster Culling + acnh_mem.cfg Rollback
        lib.mock_reset()
        lib.acnh_perf_init()
        # OFF during warmup and interiors (< 420 draws / unlatched)
        for f in range(1, 30):
            lib.acnh_perf_on_frame_end(f, 95, 45_000_000)
        assert not lib.acnh_perf_shadow_small_caster_enabled(), "L1 must stay OFF in interiors!"
        assert not lib.acnh_perf_should_cull_shadow_texel(0.5, 256.0, 512.0, 1)
        # Latch outdoor Island (draws=950, 31ms -> dense_island_latched=True at gov=1 baseline 1.3tx/1.8tx;
        # >=35.5ms triggers Wave I 2-step attack to gov=2 10.0tx!)
        for f in range(30, 55):
            lib.acnh_perf_on_frame_end(f, 950, 31_000_000)
        assert lib.acnh_perf_shadow_small_caster_enabled(), "L1 should be ON on latched outdoor Island!"
        # Hard radius shield: PlayerBody=5.827, FldUnit=7.071, Villagers/Trees/Houses >= 8.0 NEVER culled!
        for r in (0.0, 0.005, 0.01, 5.5, 5.827, 7.071, 8.0, 15.0):
            assert not lib.acnh_perf_should_cull_shadow_texel(r, 800.0, 512.0, 0), f"L1 culled protected spr={r} on C0!"
            assert not lib.acnh_perf_should_cull_shadow_texel(r, 2000.0, 512.0, 1), f"L1 culled protected spr={r} on C1!"
        # Micro-caster spr < 1.2f culled on both C0 and C1
        assert lib.acnh_perf_should_cull_shadow_texel(0.8, 80.0, 512.0, 0)
        assert lib.acnh_perf_should_cull_shadow_texel(1.19, 80.0, 512.0, 1)
        # Exact projected-texel math on 512x512 map with Wave Q4 G2/G4 (31ms>=30.5ms -> prop_gov=3 -> eff_gov=3):
        #   - C0: spr < 3.5 -> 15.0tx (casc_w=128 -> texel=0.25u -> spr=1.8 -> 14.4tx CULL; spr=1.9 -> 15.2tx KEEP);
        #         spr >= 3.5 -> 1.3tx (casc_w=1024 -> spr=3.6 -> 3.6tx KEEP).
        #   - C1+: spr < 4.8 -> >=8.0tx (casc_w=1024 -> spr=4.0 -> 4.0tx CULL; casc_w=512 -> spr=4.1 -> 8.2tx KEEP);
        #          spr >= 4.8 -> 1.8tx (casc_w=1024 -> spr=4.9 -> 4.9tx KEEP).
        assert lib.acnh_perf_should_cull_shadow_texel(1.8, 128.0, 512.0, 0)
        assert not lib.acnh_perf_should_cull_shadow_texel(1.9, 128.0, 512.0, 0)
        assert not lib.acnh_perf_should_cull_shadow_texel(3.6, 1024.0, 512.0, 0)
        assert lib.acnh_perf_should_cull_shadow_texel(4.0, 1024.0, 512.0, 1)
        assert not lib.acnh_perf_should_cull_shadow_texel(4.1, 512.0, 512.0, 1)
        assert not lib.acnh_perf_should_cull_shadow_texel(4.9, 1024.0, 512.0, 1)
        # Degenerate casc_w or map_res -> conservatively KEEP
        assert not lib.acnh_perf_should_cull_shadow_texel(1.5, 0.0, 512.0, 1)
        assert not lib.acnh_perf_should_cull_shadow_texel(1.5, 1024.0, 16.0, 1)
        # Counter tracking
        lib.acnh_perf_note_shadow_l1_texel_culled()
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.shadow_l1_texel_culled == 1 and st.shadow_prop_culled == 1
        # acnh_mem.cfg rollback flag: shadow_small_cull=0 disables L1 cleanly; =1 re-enables!
        lib.acnh_perf_apply_cfg_buf(b"# comment\nshadow_small_cull = 0\n")
        assert not lib.acnh_perf_shadow_small_caster_enabled(), "shadow_small_cull=0 rollback failed!"
        assert not lib.acnh_perf_should_cull_shadow_texel(0.5, 1024.0, 512.0, 1)
        lib.acnh_perf_apply_cfg_buf(b"shadow_small_cull=1\n")
        assert lib.acnh_perf_shadow_small_caster_enabled(), "shadow_small_cull=1 re-enable failed!"
        print("[PASS] Test 23: Wave B2 L1 projected-texel small-caster culling (C0<1.3tx, C1<1.8tx, <1.2u, Player/FldUnit shielded, cfg rollback)")

        # Helper to build a realistic 2-cascade resident DepthShadow + WorldCurve GOT + Bias*P*V receiver math
        def setup_b2_shadow_rig():
            ctypes.memset(mem_ptr, 0, 0x140000)
            ds_va    = 0x10000
            casc_arr = 0x14000  # casc0=0x14000, casc1=0x145d0
            deleg_va = 0x16000
            vtbl_va  = 0x16100
            vm_va    = 0x17000
            pm_va    = 0x17100
            cmd_va   = 0x18000
            # WorldCurve GOT: 0x0f008 -> 0x20000 -> 0x20100 -> h78=0x20200
            wc_got   = 0x0f008
            wc_slot  = 0x20000
            wc_mgr   = 0x20100
            wc_h78   = 0x20200
            wr64(mem, wc_got, wc_slot)
            wr64(mem, wc_slot, wc_mgr)
            wr64(mem, wc_mgr + 0x78, wc_h78)
            wrf32(mem, wc_h78 + 0x38, 0.0)   # z_off
            wrf32(mem, wc_h78 + 0x3c, 1.0)   # blend
            # DepthShadow resident fields
            wr32(mem, ds_va + 0x238, 2)             # c_num = 2
            wr32(mem, ds_va + 0x370, 2)             # c_cap = 2
            wr64(mem, ds_va + 0x378, casc_arr)
            mem[ds_va + 0x3c8] = 0                  # NOT immediate-free
            mem[ds_va + 0xf61] = 0                  # NOT reallocating
            wr64(mem, ds_va + 0x558, 0x90000)       # depth tex allocated
            wr64(mem, ds_va + 0x550, ds_va + 0x560) # depth tex published
            wr64(mem, ds_va + 0xfe0, deleg_va)
            wr64(mem, deleg_va + 0x00, vtbl_va)
            wr64(mem, vtbl_va + 0x00, 0x02b23970)   # ACNH_PERF_VA_DEPTH_SHADOW_CB
            # Light view V_light (non-trivial 3D tilted directional sun matrix so V[r][2] != 0!)
            v_sun = [
                0.8660254,  0.0,       0.5,       -10.0,
                0.25,       0.8660254, -0.4330127,  5.0,
               -0.4330127,  0.5,       0.75,      -20.0,
            ]
            for ci, diag in ((0, 80.0), (1, 200.0)):
                ca = casc_arr + ci * 0x5d0
                wr32(mem, ca + 0x68, 2)
                mem[ca + 0x5bc] = 1
                wrf32(mem, ca + 0x124, diag)
                for k, val in enumerate(v_sun):
                    wrf32(mem, ca + 0x150 + k * 4, val)
            return ds_va, casc_arr, vm_va, pm_va, cmd_va, wc_h78, v_sun

        def eval_receiver_mshd(casc_va, wx, wy, wz, zoff, blend):
            """Exact mirror of 0x02aa4928..0x02aa49f4 (M_shd = Bias * P_light * V_light) + p0054 z_shd."""
            v = [struct.unpack_from("<f", mem, casc_va + 0x150 + k * 4)[0] for k in range(12)]
            p = [struct.unpack_from("<f", mem, casc_va + 0x2a0 + k * 4)[0] for k in range(16)]
            zshd = wz + blend * zoff
            vx = v[0]*wx + v[1]*wy + v[2]*zshd + v[3]
            vy = v[4]*wx + v[5]*wy + v[6]*zshd + v[7]
            vz = v[8]*wx + v[9]*wy + v[10]*zshd + v[11]
            cx = p[0]*vx + p[1]*vy + p[2]*vz + p[3]
            cy = p[4]*vx + p[5]*vy + p[6]*vz + p[7]
            cz = p[8]*vx + p[9]*vy + p[10]*vz + p[11]
            cw = p[12]*vx + p[13]*vy + p[14]*vz + p[15]
            return (0.5*cx + 0.5*cw, -0.5*cy + 0.5*cw, 0.5*cz + 0.5*cw, cw)

        # ---- Test 24: Wave B2 L2 Zero-Twitch Split-Cascade + Exact 0-ULP WorldCurve->z_off Compensation
        # First verify default config has shadow_zoff_comp=0 & shadow_static_cache=0 (0 shadow skips -> zero flicker!)
        lib.mock_reset()
        lib.acnh_perf_init()
        ds_va, casc_arr, vm_va, pm_va, cmd_va, wc_h78, v_sun = setup_b2_shadow_rig()
        c = make_cpu()
        c.sp = 0x180000

        def b2_step_shadow(f, draws, cpu_ns, cam_x, cam_z, zoff, blend=1.0, rot_deg=0.0, sun_override=None):
            lib.acnh_perf_on_frame_end(f, draws, cpu_ns)
            rad = math.radians(rot_deg)
            cr, sr = math.cos(rad), math.sin(rad)
            lib.acnh_perf_update_live_camera(
                cam_x, 20.0, cam_z, cam_x, 0.0, cam_z - 50.0,
                cr, 0.0, sr, -cam_x,
                0.0, 1.0, 0.0, 0.0,
                -sr, 0.0, cr, -cam_z,
            )
            wrf32(mem, wc_h78 + 0x38, zoff)
            wrf32(mem, wc_h78 + 0x3c, blend)
            # Populate incoming camera view matrix at vm_va
            wrf32(mem, vm_va + 0x00, cr);  wrf32(mem, vm_va + 0x08, sr); wrf32(mem, vm_va + 0x0c, -cam_x)
            wrf32(mem, vm_va + 0x14, 1.0)
            wrf32(mem, vm_va + 0x20, -sr); wrf32(mem, vm_va + 0x28, cr); wrf32(mem, vm_va + 0x2c, -cam_z)
            wrf32(mem, pm_va + 0x00, 1.0); wrf32(mem, pm_va + 0x0c, 1.0)
            # 1. DepthShadow::calc (0x02aa1380)
            calc_pre = lib.mock_get_shdcalc_calls()
            c.x[0] = ds_va; c.x[1] = vm_va; c.x[2] = pm_va
            lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
            calc_ran = lib.mock_get_shdcalc_calls() > calc_pre
            # If calc ran, mirror 0x02aa32e0 writing fresh sun V_light & diag to both cascades
            if calc_ran:
                sv = sun_override if sun_override is not None else v_sun
                for ci, diag in ((0, 80.0), (1, 200.0)):
                    ca = casc_arr + ci * 0x5d0
                    wrf32(mem, ca + 0x124, diag)
                    for k, val in enumerate(sv):
                        wrf32(mem, ca + 0x150 + k * 4, val)
            # 2. 0x02aa44d0 -> 0x02aa3570 (LR == 0x02aa4928) for C0 and C1
            c1_crop_pre = lib.mock_get_shdcrop_calls()
            for ci in (0, 1):
                c.x[0] = casc_arr + ci * 0x5d0
                c.x[1] = casc_arr + ci * 0x5d0 + 0x320
                c.x[2] = 2
                c.x[30] = 0x02aa4928
                lib.acnh_perf_gate_shadow_crop(ctypes.byref(c))
            c1_cropped_fresh = (lib.mock_get_shdcrop_calls() - c1_crop_pre) == 2
            # 3. DepthShadow::draw (0x02aa1200)
            full_pre = lib.mock_get_shadow_calls()
            c0_pre   = lib.mock_get_shd_c0_deleg_calls()
            c.x[0] = ds_va; c.x[1] = cmd_va; c.x[30] = 0x02b264e8
            lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
            ran_full = (lib.mock_get_shadow_calls() > full_pre)
            ran_c0   = (lib.mock_get_shd_c0_deleg_calls() > c0_pre)
            return ran_full, ran_c0, c1_cropped_fresh

        # Default config regression check: 25 dense Island frames (static + walking) MUST render FULL every frame (0 skips!)
        for f in range(1, 26):
            cx_def = 0.0 if f < 18 else (f - 17) * 0.5
            rf, rc0, cf = b2_step_shadow(f, 950, 42_000_000, cx_def, 50.0, cx_def)
            assert rf and (not rc0) and cf, f"Default config MUST run full shadows every frame (f={f})!"
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.shadow_skips == 0 and st.shadow_c0_skips == 0 and st.shadow_c1_skips == 0, (
            f"Default config leaked shadow skips: shd={st.shadow_skips} c0={st.shadow_c0_skips} c1={st.shadow_c1_skips}"
        )

        # Now opt into shadow_zoff_comp=1 to test L2 split-cascade invariants cleanly!
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.acnh_perf_apply_cfg_buf(b"shadow_zoff_comp=1\n")
        ds_va, casc_arr, vm_va, pm_va, cmd_va, wc_h78, v_sun = setup_b2_shadow_rig()
        c = make_cpu()
        c.sp = 0x180000

        # Warmup (frames 1..10): full render every frame
        for f in range(1, 11):
            rf, rc0, _ = b2_step_shadow(f, 950, 42_000_000, 0.0, 50.0, 0.0)
            assert rf and not rc0
        # Frame 11 (first post-warmup frame): must render FULL with exact +15% C1 margin (200 * 1.15 = 230.0),
        # restore [casc1+0x124] back to 200.0, and set full scissor {0, 0, 1, 1}!
        rf, rc0, cf = b2_step_shadow(11, 950, 42_000_000, 0.0, 50.0, 10.0)
        assert rf and not rc0 and cf, "First post-warmup frame must render FULL C1 with +15% margin!"
        assert math.isclose(lib.mock_get_shdcrop_last_diag(), 230.0, rel_tol=1e-5), (
            f"Expected +15% expanded C1 diag=230.0, got {lib.mock_get_shdcrop_last_diag()}"
        )
        assert math.isclose(struct.unpack_from("<f", mem, casc_arr + 0x5d0 + 0x124)[0], 200.0, rel_tol=1e-5), (
            "[casc1+0x124] was not restored after +15% margin expansion!"
        )
        sc1 = struct.unpack_from("<4f", mem, casc_arr + 0x5d0 + 0x5c0)
        assert sc1 == (0.0, 0.0, 1.0, 1.0), f"C1 scissor must be full (0,0,1,1), got {sc1}"

        # Snapshot exact Cascade-1 shadow-map coordinates for 3 arbitrary world points at frame t_0 = 11 (zoff=10.0)
        test_pts = [(12.5, 3.0, -45.0), (-30.0, 8.5, -18.0), (5.0, 0.0, -92.0)]
        ref_coords = [eval_receiver_mshd(casc_arr + 0x5d0, *pt, zoff=10.0, blend=1.0) for pt in test_pts]

        # Frames 12 & 13: walking smoothly (+0.5u/f camera + +0.6u/f WorldCurve->z_off)!
        # Both MUST be L2 C0_ONLY: C0 runs 30 Hz, C1 is cached, [ds+0x238] stays 2 untouched,
        # AND M_shd(t) * (x, y, z + b*z_off(t), 1) == M_shd(t_0) * (x, y, z + b*z_off(t_0), 1) to < 1e-5 (0-ULP)!
        for f, cx, cz, zf in ((12, 0.5, 50.5, 10.6), (13, 1.0, 51.0, 11.2)):
            rf, rc0, cf = b2_step_shadow(f, 950, 42_000_000, cx, cz, zf)
            assert (not rf) and rc0 and (not cf), f"Frame {f} expected L2 C0_ONLY, got full={rf} c0={rc0} fresh={cf}"
            assert lib.mock_get_shd_c0_last_slice() == 0, "C0-only path bound wrong slice!"
            assert lib.mock_get_shd_c0_cnum_seen() == 2, "THREAD-SAFETY FAIL: [ds+0x238] was mutated!"
            assert lib.mock_get_shd_c0_deleg_ds() == ds_va and lib.mock_get_shd_c0_deleg_cmd() == cmd_va
            for pt, ref_u in zip(test_pts, ref_coords):
                got_u = eval_receiver_mshd(casc_arr + 0x5d0, *pt, zoff=zf, blend=1.0)
                for a, b in zip(got_u, ref_u):
                    assert abs(a - b) < 1e-5, f"0-ULP WorldCurve z_off comp mismatch on f={f}: {got_u} vs {ref_u}"

        # Frame 14 (14%3 == 2, elapsed == 3): scheduled C1 refresh -> FULL!
        rf, rc0, cf = b2_step_shadow(14, 950, 42_000_000, 1.5, 51.5, 11.8)
        assert rf and (not rc0) and cf, "Frame 14 (%3==2) must perform scheduled C1 refresh!"

        # Instant invalidation checks (each on a would-be-cached frame immediately after a FULL refresh):
        lib.acnh_perf_get_stats(ctypes.byref(st))
        inv0 = st.shadow_c1_invalidations
        # (a) Camera rotation (5 deg -> dot < 0.9999) on f=15 -> immediate FULL!
        rf, rc0, _ = b2_step_shadow(15, 950, 42_000_000, 1.5, 51.5, 11.8, rot_deg=5.0)
        assert rf and not rc0, "Camera rotation failed to invalidate L2 C1!"
        # (b) WorldCurve->blend change (1.0 -> 0.5) on f=16 -> immediate FULL!
        rf, rc0, _ = b2_step_shadow(16, 950, 42_000_000, 1.5, 51.5, 11.8, blend=0.5, rot_deg=5.0)
        assert rf and not rc0, "WorldCurve->blend change failed to invalidate L2 C1!"
        # (c) Large WorldCurve->z_off jump (+5.0 > 4.0) on f=17 -> immediate FULL!
        rf, rc0, _ = b2_step_shadow(17, 950, 42_000_000, 1.5, 51.5, 16.8, blend=0.5, rot_deg=5.0)
        assert rf and not rc0, "Large z_off jump (>4.0) failed to invalidate L2 C1!"
        # (d) Mid-frame sun rotation inside 0x02aa3570 on f=18 -> atomic demotion to FULL BEFORE draw!
        v_sun_rot = list(v_sun); v_sun_rot[0] += 0.01
        rf, rc0, _ = b2_step_shadow(18, 950, 42_000_000, 1.5, 51.5, 16.8, blend=0.5, rot_deg=5.0, sun_override=v_sun_rot)
        assert rf and not rc0, "Sun direction change failed to demote L2 C1 to FULL!"
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.shadow_c1_invalidations >= inv0 + 4, f"Expected >=4 C1 invalidations, got {st.shadow_c1_invalidations - inv0}"
        assert st.shadow_c1_skips == 2, f"Expected 2 L2 C1 skips, got {st.shadow_c1_skips}"
        # Rollback flag: shadow_zoff_comp=0 disables L2 completely (0 skips, no +15% expansion)!
        lib.acnh_perf_apply_cfg_buf(b"shadow_zoff_comp=0\n")
        c1_sk_pre = st.shadow_c1_skips
        for f in range(19, 25):
            rf, rc0, _ = b2_step_shadow(f, 950, 42_000_000, 1.5 + float(f - 18) * 0.2, 51.5, 16.8, blend=0.5, rot_deg=5.0)
            assert rf and not rc0, f"shadow_zoff_comp=0 rollback failed on f={f}!"
            assert math.isclose(lib.mock_get_shdcrop_last_diag(), 200.0, rel_tol=1e-5)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.shadow_c1_skips == c1_sk_pre
        print("[PASS] Test 24: Wave B2 L2 split-cascade C0=30Hz / C1=10Hz (+15% margin, 0-ULP z_off comp, thread-safe draw, all invalidations + cfg rollback)")

        # ---- Test 24b: Single-Cascade (n_casc == 1) L2-1C Moving 15 Hz Cache + 0x02aa0d90 Leak-Proof Retention
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.acnh_perf_apply_cfg_buf(b"shadow_zoff_comp=1\n")
        ds_va, casc_arr, vm_va, pm_va, cmd_va, wc_h78, v_sun = setup_b2_shadow_rig()
        # Reconfigure rig to REAL ACNH Island 1-cascade layout (c_num=1, c_cap=1, [ds+0x558]=0 at frame start!)
        wr32(mem, ds_va + 0x238, 1)
        wr32(mem, ds_va + 0x370, 1)
        wr64(mem, ds_va + 0x558, 0)
        wr64(mem, ds_va + 0x550, 0)
        c = make_cpu(); c.sp = 0x180000

        def b2_1c_step(f, draws, cpu_ns, cam_x, cam_z, zoff, blend=1.0, rot_deg=0.0,
                       sun_override=None, diag_override=None, rel_w1=1):
            lib.acnh_perf_on_frame_end(f, draws, cpu_ns)
            rad = math.radians(rot_deg)
            cr, sr = math.cos(rad), math.sin(rad)
            lib.acnh_perf_update_live_camera(
                cam_x, 20.0, cam_z, cam_x, 0.0, cam_z - 50.0,
                cr, 0.0, sr, -cam_x,
                0.0, 1.0, 0.0, 0.0,
                -sr, 0.0, cr, -cam_z,
            )
            wrf32(mem, wc_h78 + 0x38, zoff)
            wrf32(mem, wc_h78 + 0x3c, blend)
            wrf32(mem, vm_va + 0x00, cr);  wrf32(mem, vm_va + 0x08, sr); wrf32(mem, vm_va + 0x0c, -cam_x)
            wrf32(mem, vm_va + 0x14, 1.0)
            wrf32(mem, vm_va + 0x20, -sr); wrf32(mem, vm_va + 0x28, cr); wrf32(mem, vm_va + 0x2c, -cam_z)
            wrf32(mem, pm_va + 0x00, 1.0); wrf32(mem, pm_va + 0x0c, 1.0)
            # Pre-populate live sun & diag that 0x02aa1380 -> 0x02aa32e0 produces
            sv = sun_override if sun_override is not None else v_sun
            wrf32(mem, casc_arr + 0x124, diag_override if diag_override is not None else 80.0)
            for k, val in enumerate(sv):
                wrf32(mem, casc_arr + 0x150 + k * 4, val)
            # 1. DepthShadow::calc (0x02aa1380) — pre-worker sun/diag verification happens INSIDE here!
            calc_pre = lib.mock_get_shdcalc_calls()
            c.x[0] = ds_va; c.x[1] = vm_va; c.x[2] = pm_va
            lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
            calc_ran = lib.mock_get_shdcalc_calls() > calc_pre
            skip_win = lib.acnh_perf_is_shadow_skipped()
            # 2. 0x02aa44d0 -> 0x02aa3570 (LR == 0x02aa4928) for C0
            crop_pre = lib.mock_get_shdcrop_calls()
            c.x[0] = casc_arr; c.x[1] = casc_arr + 0x320; c.x[2] = 2; c.x[30] = 0x02aa4928
            lib.acnh_perf_gate_shadow_crop(ctypes.byref(c))
            crop_ran = lib.mock_get_shdcrop_calls() > crop_pre
            # 3. Mirror 0x02b26150: allocate [ds+0x558] via 0x02aa11d0 ONLY if freed (== 0), then draw!
            if rd64(mem, ds_va + 0x558) == 0:
                wr64(mem, ds_va + 0x558, 0x90000)
                wr64(mem, ds_va + 0x550, ds_va + 0x560)
            draw_pre = lib.mock_get_shadow_calls()
            c.x[0] = ds_va; c.x[1] = cmd_va; c.x[30] = 0x02b264e8
            lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
            draw_ran = lib.mock_get_shadow_calls() > draw_pre
            assert not lib.acnh_perf_is_shadow_skipped(), f"24b FAIL: shadow_skip_active leaked past draw on f={f}!"
            # 4. End-of-frame 0x02b26d20 -> 0x02aa0d90(ds_va, rel_w1) @ LR == 0x02b26dec
            rel_pre = lib.mock_get_shdrel_calls()
            c.x[0] = ds_va; c.x[1] = rel_w1; c.x[30] = 0x02b26dec
            lib.acnh_perf_gate_depth_shadow_release(ctypes.byref(c))
            rel_ran = lib.mock_get_shdrel_calls() > rel_pre
            retained = (rd64(mem, ds_va + 0x558) != 0)
            # Wave H: L2-1C shadow calc parity — calc_ran MUST match draw_ran in lockstep!
            assert calc_ran == draw_ran, f"24b Wave H lockstep mismatch on f={f}: calc_ran={calc_ran} draw_ran={draw_ran}"
            return draw_ran, crop_ran, skip_win, rel_ran, retained

        # (a) Warmup frames 1..10: ALWAYS draw FULL and ALWAYS free via 0x02aa0d90 (0 retains!)
        for f in range(1, 11):
            dr, cr, sw, rr, ret = b2_1c_step(f, 950, 42_000_000, 0.0, 50.0, 0.0)
            assert dr and cr and (not sw) and rr and (not ret), f"24b warmup failed on f={f}"
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.shadow_retains == 0

        # (b) Frame 11 (first post-warmup moving frame): FULL with +15% margin (80*1.15=92.0), restored to 80.0,
        #     scissor {0,0,1,1}, AND end-of-frame 0x02aa0d90(ds_va, w1=1) RETAINS [ds+0x558] != 0!
        dr, cr, sw, rr, ret = b2_1c_step(11, 950, 42_000_000, 0.5, 50.5, 10.0, rel_w1=1)
        assert dr and cr and (not sw) and (not rr) and ret, f"24b f=11 FULL+retain failed: {(dr,cr,sw,rr,ret)}"
        assert math.isclose(lib.mock_get_shdcrop_last_diag(), 92.0, rel_tol=1e-5), (
            f"24b expected +15% expanded C0 diag=92.0, got {lib.mock_get_shdcrop_last_diag()}"
        )
        assert math.isclose(struct.unpack_from("<f", mem, casc_arr + 0x124)[0], 80.0, rel_tol=1e-5)
        assert struct.unpack_from("<4f", mem, casc_arr + 0x5c0) == (0.0, 0.0, 1.0, 1.0)
        # Spot-light LR (0x02b26e64) & wrong ds_obj MUST NEVER be skipped by 0x02aa0d90!
        spot_ds = 0x1a000; wr64(mem, spot_ds + 0x558, 0x99999)
        rel_pre = lib.mock_get_shdrel_calls()
        c.x[0] = spot_ds; c.x[1] = 1; c.x[30] = 0x02b26e64
        lib.acnh_perf_gate_depth_shadow_release(ctypes.byref(c))
        assert lib.mock_get_shdrel_calls() == rel_pre + 1 and rd64(mem, spot_ds + 0x558) == 0, "Spot-light release skipped!"
        wr64(mem, spot_ds + 0x558, 0x99999)
        c.x[0] = spot_ds; c.x[1] = 0; c.x[30] = 0x02b26dec
        lib.acnh_perf_gate_depth_shadow_release(ctypes.byref(c))
        assert lib.mock_get_shdrel_calls() == rel_pre + 2 and rd64(mem, spot_ds + 0x558) == 0, "Wrong ds_obj release skipped!"

        # Snapshot exact C0 shadow coordinates at t_0 = f=11 (zoff=10.0)
        pts_1c = [(5.0, 1.5, -12.0), (-8.5, 4.0, -22.0), (14.0, 0.0, -3.5)]
        ref_1c = [eval_receiver_mshd(casc_arr, *pt, zoff=10.0, blend=1.0) for pt in pts_1c]

        # (c) Frame 12 (walking +0.5u, z_off +0.6u, gov<2 -> cadence=2 15 Hz): L2-1C C0_CACHED!
        #     Pre-worker shadow_skip_active == True, crop skips orig & writes exact 0-ULP V_comp,
        #     draw skips orig, AND end-of-frame 0x02aa0d90 ALWAYS frees [ds+0x558] == 0 (ZERO leak)!
        dr, cr, sw, rr, ret = b2_1c_step(12, 950, 42_000_000, 1.0, 51.0, 10.6, rel_w1=1)
        assert (not dr) and (not cr) and sw and rr and (not ret), f"24b f=12 C0_CACHED failed: {(dr,cr,sw,rr,ret)}"
        for pt, ref_u in zip(pts_1c, ref_1c):
            got_u = eval_receiver_mshd(casc_arr, *pt, zoff=10.6, blend=1.0)
            for a, b in zip(got_u, ref_u):
                assert abs(a - b) < 1e-5, f"24b 0-ULP WorldCurve z_off comp mismatch: {got_u} vs {ref_u}"

        # (d) Frame 13 (FULL + retain with w1=0 too!) -> Frame 14 (C0_CACHED + free) -> exact 15 Hz cycle at gov<2!
        dr, cr, sw, rr, ret = b2_1c_step(13, 950, 42_000_000, 1.5, 51.5, 11.2, rel_w1=0)
        assert dr and cr and (not sw) and (not rr) and ret, "24b f=13 FULL+retain(w1=0) failed!"
        dr, cr, sw, rr, ret = b2_1c_step(14, 950, 42_000_000, 2.0, 52.0, 11.8, rel_w1=0)
        assert (not dr) and (not cr) and sw and rr and (not ret), "24b f=14 C0_CACHED+free failed!"
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.shadow_c0_skips == 2 and st.shadow_retains == 2, f"Expected c0_skips=2, retains=2, got {st.shadow_c0_skips}/{st.shadow_retains}"

        # (e) Pre-worker sun rotation mismatch (> 2e-3) & diag mismatch (> 2%) MUST demote to FULL BEFORE workers!
        dr, cr, sw, rr, ret = b2_1c_step(15, 950, 42_000_000, 2.5, 52.5, 12.4)
        assert dr and ret
        lib.acnh_perf_get_stats(ctypes.byref(st))
        inv_1c = st.shadow_c1_invalidations
        v_sun_bad = list(v_sun); v_sun_bad[0] += 0.01  # > 2e-3
        dr, cr, sw, rr, ret = b2_1c_step(16, 950, 42_000_000, 3.0, 53.0, 13.0, sun_override=v_sun_bad)
        assert dr and cr and (not sw), f"24b sun mismatch failed pre-worker demote: {(dr,cr,sw)}"
        # Diag mismatch (> 2%: 80.0 -> 84.0) on f=17 (following retained f=16 FULL):
        dr, cr, sw, rr, ret = b2_1c_step(17, 950, 42_000_000, 3.5, 53.5, 13.6, sun_override=v_sun_bad, diag_override=84.0)
        assert dr and cr and (not sw), f"24b diag mismatch failed pre-worker demote: {(dr,cr,sw)}"
        # Camera rotation (5 deg), blend change (1.0 -> 0.5), large z_off (+5.0), and camera cut (+20u -> frees!)
        dr, cr, sw, rr, ret = b2_1c_step(18, 950, 42_000_000, 3.5, 53.5, 13.6, rot_deg=5.0)
        assert dr and cr and (not sw), "24b camera rotation failed to invalidate!"
        dr, cr, sw, rr, ret = b2_1c_step(19, 950, 42_000_000, 3.5, 53.5, 13.6, blend=0.5, rot_deg=5.0)
        assert dr and cr and (not sw), "24b blend change failed to invalidate!"
        dr, cr, sw, rr, ret = b2_1c_step(20, 950, 42_000_000, 3.5, 53.5, 18.6, blend=0.5, rot_deg=5.0)
        assert dr and cr and (not sw), "24b large z_off jump failed to invalidate!"
        dr, cr, sw, rr, ret = b2_1c_step(21, 950, 42_000_000, 25.0, 53.5, 18.6, blend=0.5, rot_deg=5.0)
        assert dr and cr and (not sw) and rr and (not ret), "24b camera cut MUST run FULL and free [ds+0x558]!"
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.shadow_c1_invalidations >= inv_1c + 5, f"24b expected >=5 invalidations, got {st.shadow_c1_invalidations - inv_1c}"

        # (f) Rollback: shadow_zoff_comp=0 disables L2-1C completely (0 c0_skips, no +10% expansion)
        lib.acnh_perf_apply_cfg_buf(b"shadow_zoff_comp=0\n")
        c0_pre_rb = st.shadow_c0_skips
        for f in range(22, 28):
            dr, cr, sw, rr, ret = b2_1c_step(f, 950, 42_000_000, 25.0 + float(f - 21) * 0.4, 53.5, 18.6, blend=0.5, rot_deg=5.0)
            assert dr and cr and (not sw), f"24b shadow_zoff_comp=0 rollback failed on f={f}!"
            assert math.isclose(lib.mock_get_shdcrop_last_diag(), 80.0, rel_tol=1e-5)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.shadow_c0_skips == c0_pre_rb
        print("[PASS] Test 24b: Single-cascade L2-1C 15Hz moving cache + 0x02aa0d90 leak-proof retention (w1=1/0, +10% margin, 0-ULP z_off, pre-worker sun/diag check, rollback)")

        # ---- Test 24c: Wave E Real Island w2==0 (LiSPSM projective) & w2==1 (UniformMtx) L2-1C c0=15Hz Fix
        lib.mock_set_shdcrop_empty_aabb.argtypes = [ctypes.c_bool]
        for island_w2, flag_5bc in ((0, 1), (0, 0), (1, 1)):
            lib.mock_reset()
            lib.acnh_perf_init()
            lib.acnh_perf_apply_cfg_buf(b"shadow_zoff_comp=1\n")
            ds_va, casc_arr, vm_va, pm_va, cmd_va, wc_h78, v_sun = setup_b2_shadow_rig()
            wr32(mem, ds_va + 0x238, 1)
            wr32(mem, ds_va + 0x370, 1)
            wr64(mem, ds_va + 0x558, 0)
            wr64(mem, ds_va + 0x550, 0)
            mem[casc_arr + 0x5bc] = flag_5bc
            c = make_cpu(); c.sp = 0x180000

            def b2_1c_island_step(f, cam_x, cam_z, zoff):
                lib.acnh_perf_on_frame_end(f, 950, 42_000_000)
                lib.acnh_perf_update_live_camera(
                    cam_x, 20.0, cam_z, cam_x, 0.0, cam_z - 50.0,
                    1.0, 0.0, 0.0, -cam_x,
                    0.0, 1.0, 0.0, 0.0,
                    0.0, 0.0, 1.0, -cam_z,
                )
                wrf32(mem, wc_h78 + 0x38, zoff)
                wrf32(mem, wc_h78 + 0x3c, 1.0)
                wrf32(mem, vm_va + 0x00, 1.0); wrf32(mem, vm_va + 0x0c, -cam_x)
                wrf32(mem, vm_va + 0x14, 1.0)
                wrf32(mem, vm_va + 0x28, 1.0); wrf32(mem, vm_va + 0x2c, -cam_z)
                wrf32(mem, pm_va + 0x00, 1.0); wrf32(mem, pm_va + 0x0c, 1.0)
                wrf32(mem, casc_arr + 0x124, 80.0)
                for k, val in enumerate(v_sun):
                    wrf32(mem, casc_arr + 0x150 + k * 4, val)
                c.x[0] = ds_va; c.x[1] = vm_va; c.x[2] = pm_va
                lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
                skip_win = lib.acnh_perf_is_shadow_skipped()
                crop_pre = lib.mock_get_shdcrop_calls()
                c.x[0] = casc_arr; c.x[1] = casc_arr + 0x320; c.x[2] = island_w2; c.x[30] = 0x02aa4928
                lib.acnh_perf_gate_shadow_crop(ctypes.byref(c))
                crop_ran = lib.mock_get_shdcrop_calls() > crop_pre
                if rd64(mem, ds_va + 0x558) == 0:
                    wr64(mem, ds_va + 0x558, 0x90000)
                    wr64(mem, ds_va + 0x550, ds_va + 0x560)
                draw_pre = lib.mock_get_shadow_calls()
                c.x[0] = ds_va; c.x[1] = cmd_va; c.x[30] = 0x02b264e8
                lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
                draw_ran = lib.mock_get_shadow_calls() > draw_pre
                c.x[0] = ds_va; c.x[1] = 1; c.x[30] = 0x02b26dec
                lib.acnh_perf_gate_depth_shadow_release(ctypes.byref(c))
                return draw_ran, crop_ran, skip_win

            for f in range(1, 11):
                dr, cr, sw = b2_1c_island_step(f, 0.0, 50.0, 0.0)
                assert dr and cr and (not sw)
            # Frame 11: walking FULL with post-crop 1/1.15 scaling on P_light rows 0 & 1 (rows 2 & 3 untouched!)
            dr, cr, sw = b2_1c_island_step(11, 0.5, 50.5, 10.0)
            assert dr and cr and (not sw)
            p_f11 = struct.unpack_from("<16f", mem, casc_arr + 0x2a0)
            assert math.isclose(p_f11[0], (2.0 / 80.0) / 1.15, rel_tol=1e-5), f"24c w2={island_w2} p[0]={p_f11[0]}"
            assert math.isclose(p_f11[5], (2.0 / 80.0) / 1.15, rel_tol=1e-5), f"24c w2={island_w2} p[5]={p_f11[5]}"
            assert math.isclose(p_f11[10], -0.01, rel_tol=1e-5) and math.isclose(p_f11[15], 1.0, rel_tol=1e-5)
            if island_w2 == 0:
                assert math.isclose(p_f11[14], 0.004, rel_tol=1e-5), "24c LiSPSM row3 projective term corrupted!"
            assert math.isclose(lib.mock_get_shdcrop_last_diag(), 80.0, rel_tol=1e-5)
            # Snapshot exact shadow clip/NDC coordinates at t_0 (including LiSPSM w_c divide!)
            pts_24c = [(5.0, 1.5, -12.0), (-8.5, 4.0, -22.0), (14.0, 0.0, -3.5)]
            ref_24c = [eval_receiver_mshd(casc_arr, *pt, zoff=10.0, blend=1.0) for pt in pts_24c]
            # Frame 12: walking +0.5u, z_off +0.6u -> MUST hit ACNH_SHD_MODE_C0_CACHED with 0-ULP z_off comp!
            dr, cr, sw = b2_1c_island_step(12, 1.0, 51.0, 10.6)
            assert (not dr) and (not cr) and sw, f"24c w2={island_w2} 5bc={flag_5bc} failed C0_CACHED: {(dr,cr,sw)}"
            for pt, ref_u in zip(pts_24c, ref_24c):
                got_u = eval_receiver_mshd(casc_arr, *pt, zoff=10.6, blend=1.0)
                for a, b in zip(got_u, ref_u):
                    assert abs(a - b) < 1e-5, f"24c w2={island_w2} 0-ULP z_off mismatch: {got_u} vs {ref_u}"
            # Empty-AABB early return on f=13 MUST restore [casc+0x5c8] and NOT set has_margin (so f=14 runs FULL)!
            wrf32(mem, casc_arr + 0x5c8, 0.75)
            lib.mock_set_shdcrop_empty_aabb(True)
            dr, cr, sw = b2_1c_island_step(13, 1.5, 51.5, 11.2)
            assert dr and cr and (not sw)
            assert math.isclose(struct.unpack_from("<f", mem, casc_arr + 0x5c8)[0], 0.75, rel_tol=1e-5), (
                "24c empty-AABB sentinel leaked into [casc+0x5c8]!"
            )
            lib.mock_set_shdcrop_empty_aabb(False)
            dr, cr, sw = b2_1c_island_step(14, 2.0, 52.0, 11.8)
            assert dr and cr and (not sw), "24c empty-AABB frame wrongly armed has_margin!"
            lib.acnh_perf_get_stats(ctypes.byref(st))
            assert st.shadow_c0_skips == 1 and st.shadow_c1_invalidations == 0
        print("[PASS] Test 24c: Wave E Real Island w2==0 (LiSPSM) & w2==1 (UniformMtx) L2-1C 15Hz walking cache, 0-ULP z_off comp & empty-AABB sentinel")

        # ---- Test 25: Wave B2 L3 Strict Stationary Shadow Cache (<1e-4 cam/z_off/sun/player)
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.acnh_perf_apply_cfg_buf(b"shadow_zoff_comp=0\nshadow_static_cache=1\n")  # Opt into L3 cleanly
        ds_va, casc_arr, vm_va, pm_va, cmd_va, wc_h78, v_sun = setup_b2_shadow_rig()
        wao_va = 0x28000; ctr_va = 0x29000
        c = make_cpu(); c.sp = 0x180000

        def b2_l3_step(f, cam_x=0.0, zoff=5.0, ctr_x=10.0, sun_delta=0.0):
            lib.acnh_perf_on_frame_end(f, 950, 45_000_000)
            lib.acnh_perf_update_live_camera(cam_x, 20.0, 50.0, cam_x, 0.0, 0.0, 1,0,0,-cam_x, 0,1,0,0, 0,0,1,-50.0)
            wrf32(mem, ctr_va + 0, ctr_x); wrf32(mem, ctr_va + 4, 0.0); wrf32(mem, ctr_va + 8, 20.0)
            c.x[0] = wao_va; c.x[1] = ctr_va; lib.hle_perf_worldao_set_center(ctypes.byref(c))
            wrf32(mem, wc_h78 + 0x38, zoff); wrf32(mem, wc_h78 + 0x3c, 1.0)
            wrf32(mem, vm_va + 0x00, 1.0); wrf32(mem, vm_va + 0x0c, -cam_x)
            wrf32(mem, vm_va + 0x14, 1.0); wrf32(mem, vm_va + 0x28, 1.0); wrf32(mem, vm_va + 0x2c, -50.0)
            wrf32(mem, pm_va + 0x00, 1.0)
            # Apply optional sun delta into live [casc0 + 0x150]
            sv = list(v_sun); sv[0] += sun_delta
            calc_pre = lib.mock_get_shdcalc_calls()
            c.x[0] = ds_va; c.x[1] = vm_va; c.x[2] = pm_va
            lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
            calc_ran = lib.mock_get_shdcalc_calls() > calc_pre
            skipped_win = lib.acnh_perf_is_shadow_skipped()
            if calc_ran:
                for ci, diag in ((0, 80.0), (1, 200.0)):
                    ca = casc_arr + ci * 0x5d0
                    wrf32(mem, ca + 0x124, diag)
                    for k, val in enumerate(sv):
                        wrf32(mem, ca + 0x150 + k * 4, val)
            elif sun_delta != 0.0:
                wrf32(mem, casc_arr + 0x150, sv[0])
            for ci in (0, 1):
                c.x[0] = casc_arr + ci * 0x5d0; c.x[1] = casc_arr + ci * 0x5d0 + 0x320
                c.x[2] = 2; c.x[30] = 0x02aa4928
                lib.acnh_perf_gate_shadow_crop(ctypes.byref(c))
            draw_pre = lib.mock_get_shadow_calls()
            c.x[0] = ds_va; c.x[1] = cmd_va; c.x[30] = 0x02b264e8
            lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
            assert not lib.acnh_perf_is_shadow_skipped(), "L3 shadow_skip_active leaked past draw!"
            return (lib.mock_get_shadow_calls() > draw_pre), calc_ran, skipped_win

        # Warmup (1..10) + dense latch + 6 strict-static frames (11..18): ramp streak >= 6
        for f in range(1, 20):
            b2_l3_step(f)
        # Frames 20..29 (10 strictly stationary frames): L3 runs 15 Hz (5 skips, 5 runs), M_shd bit-exact locked!
        ref_c0_pt = eval_receiver_mshd(casc_arr, 4.0, 2.0, -10.0, zoff=5.0, blend=1.0)
        l3_skips = 0
        for f in range(20, 30):
            dr, cr, sw = b2_l3_step(f)
            assert dr == cr and sw == (not dr), f"L3 calc/draw/window mismatch on f={f}: draw={dr} calc={cr} win={sw}"
            got_c0_pt = eval_receiver_mshd(casc_arr, 4.0, 2.0, -10.0, zoff=5.0, blend=1.0)
            assert got_c0_pt == ref_c0_pt, f"L3 M_shd drifted on f={f}: {got_c0_pt} vs {ref_c0_pt}"
            if not dr:
                l3_skips += 1
        assert l3_skips == 5, f"L3 strict stationary expected 15 Hz (5/10 skips), got {l3_skips}"
        # Tiny player motion (+0.001u in live_center while camera is 100% still!) -> IMMEDIATELY cancels L3!
        dr, cr, sw = b2_l3_step(30, ctr_x=10.001)
        assert dr and cr and not sw, "Tiny player motion (0.001u) MUST immediately disable L3!"
        # Tiny z_off delta (+0.001u) after re-settling -> IMMEDIATELY cancels L3!
        for f in range(31, 40):
            b2_l3_step(f, ctr_x=10.001)
        dr, cr, sw = b2_l3_step(40, zoff=5.001, ctr_x=10.001)
        assert dr and cr and not sw, "Tiny WorldCurve->z_off delta (0.001u) MUST immediately disable L3!"
        # Rollback flag: shadow_static_cache=0 disables L3 completely (with gate_depth_shadow_off=0 to isolate L3)!
        lib.acnh_perf_apply_cfg_buf(b"shadow_static_cache=0\ngate_depth_shadow_off=0\n")
        for f in range(41, 55):
            dr, cr, sw = b2_l3_step(f, zoff=5.001, ctr_x=10.001)
            assert dr and cr and not sw, f"shadow_static_cache=0 rollback failed on f={f}!"
        print("[PASS] Test 25: Wave B2 L3 strict stationary shadow cache (15 Hz locked M_shd, instant cancel on 1e-3 player/z_off delta, cfg rollback)")

        # ---- Test 25b: Single-Cascade (n_casc == 1) L3 Strict Stationary + 0x02aa0d90 Retention (15 Hz gov<3, 10 Hz gov==3)
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.acnh_perf_apply_cfg_buf(b"shadow_zoff_comp=0\nshadow_static_cache=1\ncpu_governor=0\n")  # Isolate 1-cascade L3 @ gov=0 first
        ds_va, casc_arr, vm_va, pm_va, cmd_va, wc_h78, v_sun = setup_b2_shadow_rig()
        wr32(mem, ds_va + 0x238, 1)
        wr32(mem, ds_va + 0x370, 1)
        wr64(mem, ds_va + 0x558, 0)
        wr64(mem, ds_va + 0x550, 0)
        wao_va = 0x28000; ctr_va = 0x29000
        c = make_cpu(); c.sp = 0x180000

        def b2_1c_l3_step(f, cam_x=0.0, zoff=5.0, ctr_x=10.0, cpu_ns=45_000_000):
            lib.acnh_perf_on_frame_end(f, 950, cpu_ns)
            lib.acnh_perf_update_live_camera(cam_x, 20.0, 50.0, cam_x, 0.0, 0.0, 1,0,0,-cam_x, 0,1,0,0, 0,0,1,-50.0)
            wrf32(mem, ctr_va + 0, ctr_x); wrf32(mem, ctr_va + 4, 0.0); wrf32(mem, ctr_va + 8, 20.0)
            c.x[0] = wao_va; c.x[1] = ctr_va; lib.hle_perf_worldao_set_center(ctypes.byref(c))
            wrf32(mem, wc_h78 + 0x38, zoff); wrf32(mem, wc_h78 + 0x3c, 1.0)
            wrf32(mem, vm_va + 0x00, 1.0); wrf32(mem, vm_va + 0x0c, -cam_x)
            wrf32(mem, vm_va + 0x14, 1.0); wrf32(mem, vm_va + 0x28, 1.0); wrf32(mem, vm_va + 0x2c, -50.0)
            wrf32(mem, pm_va + 0x00, 1.0)
            calc_pre = lib.mock_get_shdcalc_calls()
            c.x[0] = ds_va; c.x[1] = vm_va; c.x[2] = pm_va
            lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
            calc_ran = lib.mock_get_shdcalc_calls() > calc_pre
            skip_win = lib.acnh_perf_is_shadow_skipped()
            if calc_ran:
                wrf32(mem, casc_arr + 0x124, 80.0)
                for k, val in enumerate(v_sun):
                    wrf32(mem, casc_arr + 0x150 + k * 4, val)
            c.x[0] = casc_arr; c.x[1] = casc_arr + 0x320; c.x[2] = 2; c.x[30] = 0x02aa4928
            lib.acnh_perf_gate_shadow_crop(ctypes.byref(c))
            if rd64(mem, ds_va + 0x558) == 0:
                wr64(mem, ds_va + 0x558, 0x90000)
                wr64(mem, ds_va + 0x550, ds_va + 0x560)
            draw_pre = lib.mock_get_shadow_calls()
            c.x[0] = ds_va; c.x[1] = cmd_va; c.x[30] = 0x02b264e8
            lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
            draw_ran = lib.mock_get_shadow_calls() > draw_pre
            assert not lib.acnh_perf_is_shadow_skipped()
            rel_pre = lib.mock_get_shdrel_calls()
            c.x[0] = ds_va; c.x[1] = 1; c.x[30] = 0x02b26dec
            lib.acnh_perf_gate_depth_shadow_release(ctypes.byref(c))
            rel_ran = lib.mock_get_shdrel_calls() > rel_pre
            retained = (rd64(mem, ds_va + 0x558) != 0)
            return draw_ran, calc_ran, skip_win, rel_ran, retained

        # Warmup (1..10) + dense latch + strict-static ramp (11..19)
        for f in range(1, 20):
            b2_1c_l3_step(f)
        # (a) gov < 3: 10 strictly stationary frames -> 15 Hz (5 runs + retain, 5 skips + free, 0% margin!)
        ref_l3_1c = eval_receiver_mshd(casc_arr, 4.0, 2.0, -10.0, zoff=5.0, blend=1.0)
        l3_1c_skips = 0
        for f in range(20, 30):
            dr, cr, sw, rr, ret = b2_1c_l3_step(f)
            assert dr == cr and sw == (not dr), f"25b gov=0 mismatch on f={f}"
            assert eval_receiver_mshd(casc_arr, 4.0, 2.0, -10.0, zoff=5.0, blend=1.0) == ref_l3_1c
            if dr:
                assert math.isclose(lib.mock_get_shdcrop_last_diag(), 80.0, rel_tol=1e-5), "25b L3 expanded diag!"
                assert (not rr) and ret, f"25b FULL frame f={f} failed to retain!"
            else:
                assert rr and (not ret), f"25b SKIP frame f={f} LEAKED [ds+0x558]!"
                l3_1c_skips += 1
        assert l3_1c_skips == 5, f"25b gov=0 expected 5/10 skips (15Hz), got {l3_1c_skips}"

        # (b) Wave N gov == 3: ramp governor to level 3 -> 5 Hz (cadence 6: FULL[ret] -> SKIP1..4[ret] -> SKIP5[free]!)
        lib.acnh_perf_apply_cfg_buf(b"cpu_governor=1\n")
        f_cur = 30
        while lib.acnh_perf_get_cpu_gov_level() < 3 and f_cur < 100:
            b2_1c_l3_step(f_cur, cpu_ns=45_000_000)
            f_cur += 1
        assert lib.acnh_perf_get_cpu_gov_level() == 3, "25b failed to reach gov==3!"
        # Align to a FULL render frame first (at most 6 frames for cadence=6)
        for _ in range(7):
            dr, cr, sw, rr, ret = b2_1c_l3_step(f_cur, cpu_ns=45_000_000)
            f_cur += 1
            if dr:
                assert ret, "25b gov=3 FULL frame must retain!"
                break
        # Measure next 12 frames = 2 exact (SKIP1..4[ret], SKIP5[free], FULL[ret]) cycles -> 10 skips, 2 runs!
        g3_skips = g3_runs = 0
        for step in range(12):
            dr, cr, sw, rr, ret = b2_1c_l3_step(f_cur, cpu_ns=45_000_000)
            f_cur += 1
            phase = step % 6
            if phase < 4:
                assert (not dr) and (not cr) and sw and (not rr) and ret, f"25b gov=3 SKIP{phase+1} failed at step={step}"
                g3_skips += 1
            elif phase == 4:
                assert (not dr) and (not cr) and sw and rr and (not ret), f"25b gov=3 SKIP5 LEAKED at step={step}"
                g3_skips += 1
            else:
                assert dr and cr and (not sw) and (not rr) and ret, f"25b gov=3 FULL failed at step={step}"
                g3_runs += 1
        assert g3_skips == 10 and g3_runs == 2, f"25b gov=3 expected 10 skips / 2 runs (5Hz), got {g3_skips}/{g3_runs}"

        # (c) Instant cancel on player motion (+0.001u) and camera cut (+20u MUST free [ds+0x558] immediately!)
        dr, cr, sw, rr, ret = b2_1c_l3_step(f_cur, ctr_x=10.001)
        f_cur += 1
        assert dr and cr and (not sw), "25b tiny player motion failed to cancel L3!"
        dr, cr, sw, rr, ret = b2_1c_l3_step(f_cur, cam_x=20.0, ctr_x=10.001)
        assert dr and cr and (not sw) and rr and (not ret), "25b camera cut failed to cancel L3 & free [ds+0x558]!"
        print("[PASS] Test 25b: Single-cascade L3 strict stationary + 0x02aa0d90 retention (15Hz gov<3, 10Hz gov==3 w/ 0 leak, instant cancel)")

        # ---- Test 26: Wave B2 L4 Strict 1-Face/Frame Multi-Probe EnvMap + frame % 3 Phase-Stagger
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.acnh_perf_apply_cfg_buf(b"shadow_zoff_comp=1\n")
        ds_va, casc_arr, vm_va, pm_va, cmd_va, wc_h78, v_sun = setup_b2_shadow_rig()
        env_mgr = 0x30000; env_probes = 0x32000; env_cam = 0x34000
        wao_va  = 0x38000; wao_pos    = 0x39000
        mem[env_mgr + 8] = 0x04; mem[env_mgr + 0xb] = 1
        wr32(mem, env_mgr + 0xd80, 2)  # 2 active probes simultaneously!
        wr64(mem, env_mgr + 0xd88, env_probes)
        for pi in (0, 1):
            p = env_probes + pi * 0x1b8
            wr64(mem, p + 0x160, 0x40000 + pi * 0x100)
            wr64(mem, p + 0x170, 0)
            mem[p + 0x1b0] = 0; mem[p + 0x1b1] = 7
        c = make_cpu(); c.sp = 0x180000

        # Warmup (frames 1..10)
        for f in range(1, 11):
            b2_step_shadow(f, 950, 42_000_000, 0.0, 50.0, 0.0)
            wrf32(mem, wao_pos + 0, 10.0); wrf32(mem, wao_pos + 4, 0.0); wrf32(mem, wao_pos + 8, 20.0)
            c.x[0] = wao_va; c.x[1] = wao_pos; lib.hle_perf_worldao_set_center(ctypes.byref(c))
            c.x[0] = wao_va; lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
            for pi in (0, 1):
                mem[env_probes + pi * 0x1b8 + 0x1b0] = 0
                mem[env_probes + pi * 0x1b8 + 0x1b1] = 7
            c.x[0] = env_mgr; c.x[3] = env_cam; lib.acnh_perf_gate_envmap(ctypes.byref(c))

        # Prime L2 C1 +15% margin on f=11, then measure 60 frames (f=12..71) of steady walking!
        b2_step_shadow(11, 950, 42_000_000, 0.0, 50.0, 0.0)
        wrf32(mem, wao_pos + 0, 10.5); wrf32(mem, wao_pos + 4, 0.0); wrf32(mem, wao_pos + 8, 20.0)
        c.x[0] = wao_va; c.x[1] = wao_pos; lib.hle_perf_worldao_set_center(ctypes.byref(c))
        c.x[0] = wao_va; lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        c.x[0] = env_mgr; c.x[3] = env_cam; lib.acnh_perf_gate_envmap(ctypes.byref(c))

        env_frames, wao_frames, c1_frames = [], [], []
        max_faces_post = 0
        cx, cz, zf = 0.0, 50.0, 0.0
        for f in range(12, 600):
            cx += 0.05; cz += 0.05; zf += 0.05  # steady walking (<= 1.2u per 3f C1 cadence, <48u per 240f WAO cadence)
            rf, rc0, _ = b2_step_shadow(f, 950, 42_000_000, cx, cz, zf)
            wao_pre = lib.mock_get_wao_draw_calls()
            wrf32(mem, wao_pos + 0, 10.0 + cx); wrf32(mem, wao_pos + 4, 0.0); wrf32(mem, wao_pos + 8, 20.0 + (cz - 50.0))
            c.x[0] = wao_va; c.x[1] = wao_pos; lib.hle_perf_worldao_set_center(ctypes.byref(c))
            c.x[0] = wao_va; lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
            wao_ran = lib.mock_get_wao_draw_calls() > wao_pre
            # Reset both probes to full 6 faces + mips whenever they finish to stress multi-probe 1-face cap!
            for pi in (0, 1):
                p = env_probes + pi * 0x1b8
                if mem[p + 0x1b0] >= 7:
                    mem[p + 0x1b0] = 0
                mem[p + 0x1b1] = 7
            env_pre = lib.mock_get_envmap_calls()
            c.x[0] = env_mgr; c.x[3] = env_cam; lib.acnh_perf_gate_envmap(ctypes.byref(c))
            env_ran = lib.mock_get_envmap_calls() > env_pre
            if env_ran:
                env_frames.append(f)
                faces = lib.mock_get_envmap_last_faces()
                if faces > max_faces_post:
                    max_faces_post = faces
            if wao_ran:
                wao_frames.append(f)
            if rf:
                c1_frames.append(f)
        # Strict 1-face/frame cap across BOTH active probes!
        assert max_faces_post <= 1, f"L4 FAIL: multi-probe EnvMap emitted {max_faces_post} faces in one frame (max allowed 1)!"
        # Strict disjoint frame % 3 slots with ZERO collisions across all 588 frames!
        assert len(env_frames) >= 3 and all(f % 3 == 0 for f in env_frames), f"EnvMap not on slot 0 (f%3==0): {env_frames}"
        assert len(wao_frames) >= 2 and all(f % 3 == 1 for f in wao_frames), f"WorldAoMap not on slot 1 (f%3==1): {wao_frames}"
        assert len(c1_frames) >= 15 and all(f % 3 == 2 for f in c1_frames), f"Cascade 1 not on slot 2 (f%3==2): {c1_frames}"
        assert not (set(env_frames) & set(wao_frames)), f"EnvMap & WorldAoMap collided: {set(env_frames) & set(wao_frames)}"
        assert not (set(env_frames) & set(c1_frames)),  f"EnvMap & Cascade 1 collided: {set(env_frames) & set(c1_frames)}"
        assert not (set(wao_frames) & set(c1_frames)),  f"WorldAoMap & Cascade 1 collided: {set(wao_frames) & set(c1_frames)}"
        # Camera cut on heavy Island STILL enforces strict 1-face/frame cap across multi-probe EnvMap!
        lib.acnh_perf_on_frame_end(600, 950, 42_000_000)
        lib.acnh_perf_update_live_camera(cx + 20.0, 20.0, cz, cx + 20.0, 0.0, cz - 50.0, 1,0,0,-(cx+20.0), 0,1,0,0, 0,0,1,-cz)
        for pi in (0, 1):
            mem[env_probes + pi * 0x1b8 + 0x1b0] = 0
            mem[env_probes + pi * 0x1b8 + 0x1b1] = 7
        c.x[0] = env_mgr; c.x[3] = env_cam; lib.acnh_perf_gate_envmap(ctypes.byref(c))
        assert lib.mock_get_envmap_last_faces() == 1, f"Camera cut violated 1-face/frame cap: {lib.mock_get_envmap_last_faces()}"
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.phase_stagger_defers > 0, "Expected phase_stagger_defers > 0!"
        # Rollback flag: shadow_phase_stagger=0 disables mod-3 stagger cleanly
        lib.acnh_perf_apply_cfg_buf(b"shadow_phase_stagger=0\n")
        print("[PASS] Test 26: Wave B2 L4 strict 1-face/f multi-probe EnvMap (incl. cam-cut) + frame%3 EnvMap/WorldAoMap/C1 stagger (0 collisions over 60f)")

        # ---- Test 27: Wave C Adaptive 4-Level CPU Governor (hysteresis, 12f debounce,
        #               prop/shadow scaling, off-cam >45u component/cloth/skel tightening,
        #               spr<=5.5f + Player/villager 30Hz shields, cpu_governor=0 rollback)
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.mock_enable_actor_stagger(False)  # Isolate component-vtable gating cleanly
        assert lib.acnh_perf_get_cpu_governor_enabled(), "cpu_governor must default ON"
        assert lib.acnh_perf_get_cpu_gov_level() == 0

        # Frustum at fr=0x24000 (identity view matrix -> nz = -cz)
        fr = 0x24000
        for off in range(0, 0x144, 4):
            wrf32(mem, fr + off, 0.0)
        wrf32(mem, fr + 0x00, 1.0)
        wrf32(mem, fr + 0x14, 1.0)
        wrf32(mem, fr + 0x28, 1.0)
        wrf32(mem, fr + 0xe4, 300.0)

        # (a) 100% OFF in interiors (draws=95) and warmup even at 52 ms!
        f = 0
        for _ in range(35):
            f += 1
            lib.acnh_perf_on_frame_end(f, 95, 52_000_000)
            assert lib.acnh_perf_get_cpu_gov_level() == 0, f"Governor activated in interior on f={f}!"
            assert not lib.acnh_perf_should_skip_zprepass(), "ZPrePass skip must stay OFF in interiors!"

        # (b) Latch dense outdoor Island draws at 24.2 ms (< 25.0 ms Real Wii U gov-1 up -> stays gov=0)
        lib.acnh_perf_init()
        lib.mock_enable_actor_stagger(False)
        f = 0
        for _ in range(25):
            f += 1
            lib.acnh_perf_on_frame_end(f, 950, 24_200_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 0, "gov must stay 0 at 24.2ms on Real Wii U"

        # (c) Exact 12-frame debounce stepping UP on Real Wii U:
        #     0 -> 1 (26.2ms >= 25.0), 1 -> 2 (29.0ms >= 28.0), 2 -> 3 (32.0ms >= 30.5)
        above_250 = 0
        reached_1_at = None
        for _ in range(30):
            f += 1
            lib.acnh_perf_on_frame_end(f, 950, 26_200_000)
            lib.acnh_perf_get_stats(ctypes.byref(st))
            if st.cpu_ema_ms >= 25.0:
                above_250 += 1
            else:
                above_250 = 0
            lvl = lib.acnh_perf_get_cpu_gov_level()
            if above_250 < 12:
                assert lvl == 0, f"gov jumped to {lvl} early at above_250={above_250}"
            elif above_250 == 12:
                assert lvl == 1, f"gov failed to step 0->1 at exact 12th frame (lvl={lvl})"
                reached_1_at = f
            else:
                assert lvl == 1, f"gov overshot above 1 at 26.2ms (lvl={lvl})"
        assert reached_1_at is not None

        # Verify Wave Q4 G2 + Wave Q6 G4 + Wave Q8 Cut B2 + Visual Fix #3 decoupled thresholds at gov == 1, draws=950:
        #   - prop_dense_latched -> ZPrePass ON; draws_ema=950 >= 620 -> Cut B2 draw_gov=3 (shadow 6/12u, L1 15.0tx)
        #   - Visual Fix #3: main prop strictly cam.at-relative (dist_at > 45u && dz >= 35/45/55u); spr > 5.5f 100% shielded!
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        assert lib.acnh_perf_should_skip_zprepass(), "Wave Q4 G2 ZPrePass skip must be ON on dense outdoor!"
        assert lib.acnh_perf_should_cull_shadow_texel(1.8, 128.0, 512.0, 0), "Cut B2 draw_gov=3 (draws>=620) must hold 15.0tx!"
        assert not lib.acnh_perf_should_cull_shadow_texel(1.9, 128.0, 512.0, 0), "Cut B2 draw_gov=3 expected 15.2tx >= 15.0tx KEEP!"
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -95.0, 3.0)
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -95.5, 3.0)
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -104.5, 4.5)
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -105.0, 4.5)
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -5.0, 3.0)
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -6.0, 3.0)
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -11.0, 4.5)
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -12.0, 4.5)

        # Ramp 1 -> 2 at 29.0 ms (>= 28.0 ms, < 30.5 ms) with exact 12f debounce
        above_280 = 0
        for _ in range(30):
            f += 1
            lib.acnh_perf_on_frame_end(f, 950, 29_000_000)
            lib.acnh_perf_get_stats(ctypes.byref(st))
            if st.cpu_ema_ms >= 28.0:
                above_280 += 1
            else:
                above_280 = 0
            lvl = lib.acnh_perf_get_cpu_gov_level()
            if above_280 < 12:
                assert lvl == 1, f"gov jumped 1->2 early at above_280={above_280}"
            elif above_280 == 12:
                assert lvl == 2, f"gov failed to step 1->2 at 12th frame (lvl={lvl})"
            else:
                assert lvl == 2, f"gov overshot above 2 at 29.0ms (lvl={lvl})"

        # Verify gov == 2 thresholds (tiny 46/22, med 64/36) + ZPrePass skip + L1 10.0tx recal
        assert lib.acnh_perf_should_skip_zprepass(), "ZPrePass skip must be ON at gov==2 on dense Island!"
        lib.acnh_perf_note_zprepass_skipped()
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.zprepass_skips == 1
        lib.acnh_perf_apply_cfg_buf(b"gate_zprepass=0\n")
        assert not lib.acnh_perf_should_skip_zprepass(), "gate_zprepass=0 rollback failed!"
        lib.acnh_perf_apply_cfg_buf(b"gate_zprepass=1\n")
        assert lib.acnh_perf_should_skip_zprepass()
        # L1 texel recal @ gov==2, draws=950 (>= 620 Cut B2 draw_gov=3 -> 15.0tx for spr < 3.5;
        # casc_w=128, map=512 -> texel=0.25 -> spr=1.8 => 14.4tx < 15 -> CULL; spr=1.9 => 15.2tx >= 15 -> KEEP)
        # while spr >= 3.5 (e.g. 4.0) keeps baseline 1.3tx/1.8tx and spr >= 5.5 stays 100% shielded!
        assert lib.acnh_perf_should_cull_shadow_texel(1.8, 128.0, 512.0, 0), "L1 gov==2/draw_gov=3 expected 14.4tx < 15.0tx CULL!"
        assert not lib.acnh_perf_should_cull_shadow_texel(1.9, 128.0, 512.0, 0), "L1 gov==2/draw_gov=3 expected 15.2tx >= 15.0tx KEEP!"
        assert not lib.acnh_perf_should_cull_shadow_texel(4.0, 512.0, 512.0, 0), "L1 gov==2 must not raise threshold for spr>=3.5!"
        assert not lib.acnh_perf_should_cull_shadow_texel(5.5, 512.0, 512.0, 0), "L1 gov==2 violated spr>=5.5 shield!"
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -95.0, 3.0)
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -95.5, 3.0)
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -104.5, 4.5)
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -105.0, 4.5)
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -5.0, 3.0)
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -6.0, 3.0)
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -11.0, 4.5)
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -12.0, 4.5)

        # Verify off-camera > 45u non-visual components + PhiveCloth at gov == 2 AND Player/Villager 30 Hz shields!
        c = make_cpu()
        # Camera at eye=(0,0,50), at=(0,0,0), nz = 50 - z
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        comp_off  = 0x74000; act_off  = 0x74400; xf_off  = 0x74800
        comp_pl   = 0x74100; act_pl   = 0x74c00; xf_pl   = 0x75000
        comp_vil  = 0x74200; act_vil  = 0x75400; xf_vil  = 0x75800
        setup_comp(comp_off, act_off, xf_off, pid=9, px=0.0, py=0.0, pz=70.0)  # off-cam nz=-20, dist=70u > 45u
        setup_comp(comp_pl,  act_pl,  xf_pl,  pid=1, px=0.0, py=0.0, pz=70.0)  # Player (pid=1) ALWAYS 30 Hz!
        setup_comp(comp_vil, act_vil, xf_vil, pid=6, px=0.0, py=0.0, pz=70.0)  # Villager (pid=6) ALWAYS 30 Hz!
        # Warm up 8-frame actor_age for all 3 actors (hold 29.0ms so gov stays == 2!)
        for _ in range(9):
            f += 1
            lib.acnh_perf_on_frame_end(f, 950, 29_000_000)
            for cv in (comp_off, comp_pl, comp_vil):
                lib.acnh_perf_should_skip_component(ctypes.byref(c), cv, 0x010716b0, 3)
        # Measure 24 frames (LCM of 6, 8 = 24) at gov == 2:
        #   - comp_off XLink P3 (>45u off-cam): cadence 8 -> 21/24 skips!
        #   - comp_off LocalWind (>45u off-cam): cadence 6 -> 20/24 skips!
        #   - comp_pl (Player) & comp_vil (Villager): 0/24 skips (100% 30 Hz)!
        g2_xl = g2_lw = g2_pl = g2_vil = 0
        for _ in range(24):
            f += 1
            lib.acnh_perf_on_frame_end(f, 950, 29_000_000)
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_off, 0x010716b0, 3): g2_xl += 1
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_off, 0x01032e60, 0): g2_lw += 1
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_pl,  0x010716b0, 3): g2_pl += 1
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_vil, 0x010716b0, 3): g2_vil += 1
        assert g2_xl == 21, f"gov=2 off-cam >45u XLink P3 expected 21/24 skips (cadence 8), got {g2_xl}"
        assert g2_lw == 20, f"gov=2 off-cam >45u LocalWind expected 20/24 skips (cadence 6), got {g2_lw}"
        assert g2_pl == 0 and g2_vil == 0, f"Player/Villager shield violated at gov=2: pl={g2_pl}, vil={g2_vil}"

        # (d) Ramp 2 -> 3 at 32.5 ms (>= 30.5 ms Real Wii U) with exact 12f debounce
        above_305 = 0
        for _ in range(30):
            f += 1
            lib.acnh_perf_on_frame_end(f, 950, 32_500_000)
            lib.acnh_perf_get_stats(ctypes.byref(st))
            if st.cpu_ema_ms >= 30.5:
                above_305 += 1
            else:
                above_305 = 0
            lvl = lib.acnh_perf_get_cpu_gov_level()
            if above_305 < 12:
                assert lvl == 2, f"gov jumped 2->3 early at above_305={above_305}"
            else:
                assert lvl == 3, f"gov failed to reach 3 at above_305={above_305} (lvl={lvl})"

        # Verify gov == 3 thresholds (Wave Q6 G2/G4: main 24/28/36, shadow 0/10/16) + L1 15.0tx recal + hard spr <= 5.5f shield!
        assert lib.acnh_perf_should_skip_zprepass(), "ZPrePass skip must stay ON at gov==3!"
        # L1 texel recal @ gov==3: spr < 3.5 uses 15.0 texels (casc_w=128, map=512 -> texel=0.25 -> spr=1.8 => 14.4tx < 15 -> CULL; spr=1.9 => 15.2tx >= 15 -> KEEP)
        assert lib.acnh_perf_should_cull_shadow_texel(1.8, 128.0, 512.0, 0), "L1 gov==3 expected 14.4tx < 15.0tx CULL!"
        assert not lib.acnh_perf_should_cull_shadow_texel(1.9, 128.0, 512.0, 0), "L1 gov==3 expected 15.2tx >= 15.0tx KEEP!"
        assert not lib.acnh_perf_should_cull_shadow_texel(5.827, 2048.0, 512.0, 0), "L1 gov==3 violated PlayerBody shield!"
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 30.0, 0.0, -84.5, 2.4)
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 30.0, 0.0, -85.0, 2.4), "gov==3 small prop spr<=2.4 @ dz=35 (dist_at>45) not culled!"
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -95.0, 3.7)
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -95.5, 3.7)
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -104.5, 4.5)
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -105.0, 4.5)
        # Visual Fix #3 gov==3 medium edge-grazing (3.8 < spr <= 5.5 at dz >= 40.0, dist_at > 45u): side plane 0: +x - 20 >= 0.25*spr
        wrf32(mem, fr + 0x104, 1.0); wrf32(mem, fr + 0x134, 20.0)
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 22.0, 0.0, -89.5, 4.5), "gov==3 med edge culled before dz=40!"
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -90.0, 4.5), "gov==3 centered med prop culled at dz=40!"
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 22.0, 0.0, -90.0, 4.5), "gov==3 edge-grazing med prop at dz=40 (dist_at=45.65>45) not culled!"
        wrf32(mem, fr + 0x104, 0.0); wrf32(mem, fr + 0x134, 0.0)
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, 0.0, 2.2), "gov==3 micro-clutter spr<=2.2 not culled at nz=0!"
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -5.0, 2.3), "gov==3 spr=2.3 (>2.2) culled before nz=6!"
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -5.0, 3.0)
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -6.0, 3.0)
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -11.0, 4.5)
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -12.0, 4.5)
        for shield_spr in (5.827, 7.071, 8.0, 12.0, 20.0):
            assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -200.0, shield_spr), f"gov=3 culled protected prop spr={shield_spr}!"
        # Wave W.6 Rank #6: small_shadow keeps >7.5f shielded at all distances & 5.5..7.5 shielded <=36u of cam.at (at=(0,0,0), eye=(0,0,50) -> nz=50, dist_at=0)!
        for near_spr in (5.827, 7.071):
            assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -50.0, near_spr), f"gov=3 culled near shadow spr={near_spr} @ cam.at!"
            assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -200.0, near_spr), f"W.6 Rank #6 mid-far shadow spr={near_spr} @ nz=200/dist_at=150 not culled!"
        for big_shd_spr in (8.0, 12.0, 20.0):
            assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -200.0, big_shd_spr), f"gov=3 culled protected shadow spr={big_shd_spr}!"

        # Verify gov == 3 off-camera > 45u XLink (cadence 10), LocalWind (cadence 8), PhiveCloth (cadence 10), skel (mask 7)
        # while on-screen close rigs (<= 14u) and Player/Villager stay 100% 30 Hz!
        g3_xl = g3_lw = g3_sk_off = g3_sk_on = g3_pcl_off = g3_pcl_pl = 0
        pcl_off_va = 0x76000; mdl_off_va = 0x76400
        pcl_pl_va  = 0x76100; mdl_pl_va  = 0x76800
        wrf32(mem, mdl_off_va + 0x244, 0.0); wrf32(mem, mdl_off_va + 0x254, 0.0); wrf32(mem, mdl_off_va + 0x264, 70.0) # off-cam 70u
        wrf32(mem, mdl_pl_va  + 0x244, 2.0); wrf32(mem, mdl_pl_va  + 0x254, 0.0); wrf32(mem, mdl_pl_va  + 0x264, 0.0)  # Player 2u on-screen
        sk_off_va = 0x77000; sk_on_va = 0x77100
        # First-seen warmup for skel & 5-frame warmup for PhiveCloth
        for _ in range(6):
            f += 1
            lib.acnh_perf_on_frame_end(f, 950, 50_000_000)
            lib.acnh_perf_should_stagger_skel_distant_rig(sk_off_va, 0.0, 0.0, 70.0, True)
            lib.acnh_perf_should_stagger_skel_distant_rig(sk_on_va, 5.0, 0.0, 0.0, True)
            for pva, mva in ((pcl_off_va, mdl_off_va), (pcl_pl_va, mdl_pl_va)):
                c.x[0] = pva; c.x[1] = mva; set_vf32(c, 0, 1.0 / 30.0)
                lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
        # Measure 40 frames (LCM of 8, 10 = 40) at gov == 3
        cam_x_g3 = 0.0
        for _ in range(40):
            f += 1
            cam_x_g3 += 1.0  # rapid player walk (>= 0.8u/f -> close Player cloth stays 30 Hz!)
            lib.acnh_perf_on_frame_end(f, 950, 50_000_000)
            lib.acnh_perf_update_live_camera(cam_x_g3, 0.0, 50.0, cam_x_g3, 0.0, 0.0, 1,0,0,-cam_x_g3, 0,1,0,0, 0,0,1,-50.0)
            wrf32(mem, xf_off + 0x278, cam_x_g3); wrf32(mem, xf_off + 0x280, 70.0)
            wrf32(mem, mdl_off_va + 0x244, cam_x_g3); wrf32(mem, mdl_off_va + 0x264, 70.0)
            wrf32(mem, mdl_pl_va  + 0x244, cam_x_g3 + 2.0); wrf32(mem, mdl_pl_va + 0x264, 0.0)
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_off, 0x010716b0, 3): g3_xl += 1
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_off, 0x01032e60, 0): g3_lw += 1
            if lib.acnh_perf_should_stagger_skel_distant_rig(sk_off_va, cam_x_g3, 0.0, 70.0, True): g3_sk_off += 1
            if lib.acnh_perf_should_stagger_skel_distant_rig(sk_on_va, cam_x_g3 + 5.0, 0.0, 0.0, True): g3_sk_on += 1
            pre_pc = lib.mock_get_pcloth_calls()
            c.x[0] = pcl_off_va; c.x[1] = mdl_off_va; set_vf32(c, 0, 1.0 / 30.0)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
            if lib.mock_get_pcloth_calls() == pre_pc: g3_pcl_off += 1
            pre_pc = lib.mock_get_pcloth_calls()
            c.x[0] = pcl_pl_va; c.x[1] = mdl_pl_va; set_vf32(c, 0, 1.0 / 30.0)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
            if lib.mock_get_pcloth_calls() == pre_pc: g3_pcl_pl += 1
        assert g3_xl == 36, f"gov=3 off-cam >45u XLink P3 expected 36/40 skips (cadence 10), got {g3_xl}"
        assert g3_lw == 35, f"gov=3 off-cam >45u LocalWind expected 35/40 skips (cadence 8), got {g3_lw}"
        assert g3_sk_off == 35, f"gov=3 off-cam >45u skel expected 35/40 skips (mask 7 / 3.75Hz), got {g3_sk_off}"
        assert g3_sk_on == 0, f"gov=3 on-screen close rig <=14u MUST stay 30Hz (0 skips), got {g3_sk_on}"
        assert g3_pcl_off == 36, f"gov=3 off-cam >45u PhiveCloth expected 36/40 skips (cadence 10), got {g3_pcl_off}"
        assert g3_pcl_pl == 0, f"gov=3 rapid Player cloth <=4u MUST stay 30Hz (0 skips), got {g3_pcl_pl}"

        # Wave E gov>=2 stagger checks (opt-in gate_water_wave=1 + gate_sound_atten=1, stationary camera):
        # Water Wave 10 Hz at gov=3, distant SoundEmitter tightened while <=8u stays 100% 30 Hz,
        # and distant on-screen skel >30u NEVER staggers!
        lib.acnh_perf_apply_cfg_buf(b"gate_water_wave=1\ngate_sound_atten=1\n")
        wav_obj = 0x78000
        snd_close = 0x78100; snd_close_pos = 0x78140
        snd_far   = 0x78200; snd_far_pos   = 0x78240
        wr32(mem, snd_close + 0x18, 1)
        wr32(mem, snd_far + 0x18, 1)
        sk_far_on_va = 0x78300
        # First-seen warmup (settle camera stationary so !cam_moving!)
        for _ in range(2):
            f += 1
            lib.acnh_perf_on_frame_end(f, 950, 50_000_000)
            lib.acnh_perf_update_live_camera(cam_x_g3, 0.0, 50.0, cam_x_g3, 0.0, 0.0, 1,0,0,-cam_x_g3, 0,1,0,0, 0,0,1,-50.0)
        wrf32(mem, snd_close_pos + 0, cam_x_g3 + 5.0); wrf32(mem, snd_close_pos + 4, 0.0); wrf32(mem, snd_close_pos + 8, 0.0)
        wrf32(mem, snd_far_pos + 0, cam_x_g3 + 90.0);  wrf32(mem, snd_far_pos + 4, 0.0);   wrf32(mem, snd_far_pos + 8, 0.0)
        c.x[0] = wav_obj; lib.acnh_perf_gate_water_wave(ctypes.byref(c))
        c.x[0] = snd_close; c.x[1] = snd_close_pos; lib.acnh_perf_gate_sound_atten(ctypes.byref(c))
        c.x[0] = snd_far;   c.x[1] = snd_far_pos;   lib.acnh_perf_gate_sound_atten(ctypes.byref(c))
        lib.acnh_perf_should_stagger_skel_distant_rig(sk_far_on_va, cam_x_g3, 0.0, -35.0, True)
        g3_wav_sk = g3_snd_cl_sk = g3_snd_far_sk = g3_sk_far_on = 0
        for _ in range(24):
            f += 1
            lib.acnh_perf_on_frame_end(f, 950, 50_000_000)
            lib.acnh_perf_update_live_camera(cam_x_g3, 0.0, 50.0, cam_x_g3, 0.0, 0.0, 1,0,0,-cam_x_g3, 0,1,0,0, 0,0,1,-50.0)
            pre_w = lib.mock_get_water_calls()
            c.x[0] = wav_obj; lib.acnh_perf_gate_water_wave(ctypes.byref(c))
            if lib.mock_get_water_calls() == pre_w: g3_wav_sk += 1
            pre_s = lib.mock_get_sound_calls()
            c.x[0] = snd_close; c.x[1] = snd_close_pos; lib.acnh_perf_gate_sound_atten(ctypes.byref(c))
            if lib.mock_get_sound_calls() == pre_s: g3_snd_cl_sk += 1
            pre_s = lib.mock_get_sound_calls()
            c.x[0] = snd_far; c.x[1] = snd_far_pos; lib.acnh_perf_gate_sound_atten(ctypes.byref(c))
            if lib.mock_get_sound_calls() == pre_s: g3_snd_far_sk += 1
            if lib.acnh_perf_should_stagger_skel_distant_rig(sk_far_on_va, cam_x_g3, 0.0, -35.0, True):
                g3_sk_far_on += 1
        assert g3_wav_sk == 16, f"Wave Q14.2 gov=3 opt-in WaterWave expected 16/24 skips (10Hz), got {g3_wav_sk}"
        assert g3_snd_cl_sk == 0, f"Wave Q14.2 gov=3 close sound <=8u MUST stay 30Hz (0 skips), got {g3_snd_cl_sk}"
        assert g3_snd_far_sk == 23, f"Wave Q14 gov=3 opt-in dense far sound >80u expected 23/24 skips (cadence 24), got {g3_snd_far_sk}"
        assert g3_sk_far_on == 0, f"On-screen skel >30u MUST NEVER stagger even at gov=3 (0/24), got {g3_sk_far_on}"
        lib.acnh_perf_apply_cfg_buf(b"gate_water_wave=0\ngate_sound_atten=0\n")

        # (e) Exact Real Wii U hysteresis deadband + smooth step-down (3 -> 2 -> 1 -> 0):
        #     up = {25.0, 28.0, 30.5}, dn = {23.5, 26.5, 29.0}
        # Hold 29.5 ms (>= 29.0 ms deadband!) for 30 frames -> MUST HOLD gov == 3!
        for _ in range(30):
            f += 1
            lib.acnh_perf_on_frame_end(f, 950, 29_500_000)
            assert lib.acnh_perf_get_cpu_gov_level() == 3, "gov=3 dropped prematurely inside 29.0..30.5ms deadband!"
        # Drop to 27.5 ms (< 29.0 ms, >= 26.5 ms) -> steps down 3 -> 2 and holds 2!
        for _ in range(45):
            f += 1
            lib.acnh_perf_on_frame_end(f, 950, 27_500_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 2, f"Expected step down 3->2 at 27.5ms, got {lib.acnh_perf_get_cpu_gov_level()}"
        # Hold 27.0 ms (>= 26.5 ms deadband!) for 30 frames -> MUST HOLD gov == 2!
        for _ in range(30):
            f += 1
            lib.acnh_perf_on_frame_end(f, 950, 27_000_000)
            assert lib.acnh_perf_get_cpu_gov_level() == 2, "gov=2 dropped prematurely inside 26.5..28.0ms deadband!"
        # Drop to 24.5 ms (< 26.5 ms, >= 23.5 ms) -> steps down 2 -> 1 and holds 1!
        for _ in range(45):
            f += 1
            lib.acnh_perf_on_frame_end(f, 950, 24_500_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 1, f"Expected step down 2->1 at 24.5ms, got {lib.acnh_perf_get_cpu_gov_level()}"
        # Hold 24.0 ms (>= 23.5 ms deadband!) for 30 frames -> MUST HOLD gov == 1!
        for _ in range(30):
            f += 1
            lib.acnh_perf_on_frame_end(f, 950, 24_000_000)
            assert lib.acnh_perf_get_cpu_gov_level() == 1, "gov=1 dropped prematurely inside 23.5..25.0ms deadband!"
        # Drop to 22.0 ms (< 23.5 ms) -> steps down 1 -> 0!
        for _ in range(45):
            f += 1
            lib.acnh_perf_on_frame_end(f, 950, 22_000_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 0, f"Expected step down 1->0 at 22.0ms, got {lib.acnh_perf_get_cpu_gov_level()}"

        # (f) Scene-change reset & cpu_governor=0 acnh_mem.cfg rollback!
        for _ in range(55):
            f += 1
            lib.acnh_perf_on_frame_end(f, 950, 52_000_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 3
        lib.acnh_perf_notify_scene_change()
        assert lib.acnh_perf_get_cpu_gov_level() == 0, "Scene change must immediately reset gov to 0!"

        # Re-ramp to gov == 3, then apply cpu_governor=0 rollback
        for _ in range(65):
            f += 1
            lib.acnh_perf_on_frame_end(f, 950, 52_000_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 3
        lib.acnh_perf_apply_cfg_buf(b"cpu_governor=0\n")
        assert not lib.acnh_perf_get_cpu_governor_enabled()
        assert lib.acnh_perf_get_cpu_gov_level() == 0, "cpu_governor=0 must immediately reset gov to 0!"
        # Baseline main-prop (54u) & small_shadow (28u) thresholds restored immediately when cpu_governor=0 (spr>5.5 shielded)!
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -53.0, 3.0)
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -27.0, 3.0)
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -28.0, 3.0)
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -200.0, 5.827)
        for _ in range(40):
            f += 1
            lib.acnh_perf_on_frame_end(f, 950, 52_000_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 0, "cpu_governor=0 must stay 0 permanently!"
        print("[PASS] Test 27: Wave C/H Adaptive 4-level CPU governor (Real Wii U 25/28/30.5ms, 12f debounce, hysteresis, prop/shadow/off-cam>45u scaling, spr<=5.5f + Player/Villager 30Hz shields, scene reset & cpu_governor=0 rollback)")

        # ---- Test 28: Wave H Safe Workload & Platform-Split Governor Pack
        #   28a. Cemu governor thresholds (up={17.0, 19.5, 22.0}, dn={15.5, 18.0, 20.5}) keep gov active at 20..28ms
        #   28b. Atomic u32 acnh_perf_get_worldao_skips_u32() getter & reset parity
        #   28c. Tiny <2.5-texel ground clutter shadow cull (spr <= 1.8f on dense_island; Player/FldUnit/trees shielded)
        #   28d. acnh_perf_is_offscreen_cosmetic_skip() (dense, !warmup, mc_flags&0x600==0, dist>22, !eventflow, !cam_cut)
        #   28e. Deep-offscreen stationary Tier-A Phase 3 10 Hz throttle + instant 30 Hz wake on cam move / drift / frustum
        #   28f. Off-screen Bug/Fish visual skeletal anim 10 Hz throttle (pid=84/135, >25u, &0x600==0; P1 AI stays 30Hz)
        #   28g. Direct weak C call hle_game_02ab7c60 in hle_perf_model_sync_transform (0 guest_call to 0x02ab7c50!)
        lib.mock_reset()
        lib.mock_set_real_wiiu(False)
        lib.acnh_perf_init()
        f = 0
        # 28a: Cemu mode at 16.0ms (< 17.0ms) stays gov=0; 18.0ms -> gov=1; 20.5ms -> gov=2; 23.0ms -> gov=3!
        for _ in range(30):
            f += 1
            lib.acnh_perf_on_frame_end(f, 950, 16_000_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 0, "Cemu gov must stay 0 at 16.0ms!"
        for _ in range(25):
            f += 1
            lib.acnh_perf_on_frame_end(f, 950, 18_000_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 1, f"Cemu gov expected 1 at 18.0ms, got {lib.acnh_perf_get_cpu_gov_level()}"
        for _ in range(25):
            f += 1
            lib.acnh_perf_on_frame_end(f, 950, 20_500_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 2, f"Cemu gov expected 2 at 20.5ms, got {lib.acnh_perf_get_cpu_gov_level()}"
        assert lib.acnh_perf_should_skip_zprepass(), "Cemu at 20.5ms (gov=2) MUST keep dense-island protections active!"
        for _ in range(25):
            f += 1
            lib.acnh_perf_on_frame_end(f, 950, 23_000_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 3, f"Cemu gov expected 3 at 23.0ms, got {lib.acnh_perf_get_cpu_gov_level()}"
        # Cemu deadband: hold 21.0ms (>= 20.5) holds 3; drop 19.8ms -> 2; drop 17.0ms -> 1; drop 14.5ms -> 0!
        for _ in range(25):
            f += 1
            lib.acnh_perf_on_frame_end(f, 950, 21_000_000)
            assert lib.acnh_perf_get_cpu_gov_level() == 3, "Cemu gov=3 dropped inside 20.5..22.0ms deadband!"
        for _ in range(40):
            f += 1
            lib.acnh_perf_on_frame_end(f, 950, 19_800_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 2, f"Cemu expected 3->2 at 19.8ms, got {lib.acnh_perf_get_cpu_gov_level()}"
        for _ in range(40):
            f += 1
            lib.acnh_perf_on_frame_end(f, 950, 14_500_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 0, f"Cemu expected ->0 at 14.5ms, got {lib.acnh_perf_get_cpu_gov_level()}"
        lib.mock_set_real_wiiu(True)

        # 28b: Atomic u32 acnh_perf_get_worldao_skips_u32() getter & reset parity
        lib.mock_reset()
        lib.acnh_perf_init()
        assert lib.acnh_perf_get_worldao_skips_u32() == 0
        c = make_cpu()
        wao_obj = 0x80000; wao_pos = 0x80200
        wrf32(mem, wao_pos + 0, 10.0); wrf32(mem, wao_pos + 4, 0.0); wrf32(mem, wao_pos + 8, 10.0)
        for wf in range(1, 20):
            lib.acnh_perf_on_frame_end(wf, 950, 40_000_000)
            c.x[0] = wao_obj; c.x[1] = wao_pos
            lib.hle_perf_worldao_set_center(ctypes.byref(c))
            c.x[0] = wao_obj
            lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.worldao_skips > 0 and lib.acnh_perf_get_worldao_skips_u32() == st.worldao_skips
        lib.acnh_perf_reset_stats()
        assert lib.acnh_perf_get_worldao_skips_u32() == 0

        # 28c: Tiny ground clutter cull (Wave Q6 G2: spr <= 2.2f @ 0u at gov>=3; Player/FldUnit/trees shielded)
        for wf in range(20, 40):
            lib.acnh_perf_on_frame_end(wf, 950, 38_000_000)
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -5.0, 1.5), "spr<=2.2f clutter should cull at nz=5!"
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -2.0, 2.2), "spr==2.2f clutter should cull at nz=2!"
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -5.0, 2.3), "spr=2.3f (>2.2f) must NOT cull close!"
        for prot_r in (5.827, 7.071, 8.0, 12.0):
            assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -5.0, prot_r)

        # 28d: acnh_perf_is_offscreen_cosmetic_skip() — all guards incl. EventFlowMgr cutscene at GOT 0x0000f018
        efm_slot = 0x81000; efm_obj = 0x82000
        wr64(mem, 0x0000f018, efm_slot)
        wr64(mem, efm_slot, efm_obj)
        wr64(mem, efm_obj + 0x1da0, 0)  # no cutscene
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        act_vil = 0x85000; xf_vil = 0x85400; mc_vil = 0x85800
        setup_actor(act_vil, xf_vil, mc_vil, pid=6, px=0.0, pz=18.0)  # Wave I: dist_at = 18.0 > 15.0
        assert lib.acnh_perf_is_offscreen_cosmetic_skip(mem_ptr, act_vil, 0x0), "Offscreen villager >15u should skip cosmetics!"
        assert not lib.acnh_perf_is_offscreen_cosmetic_skip(mem_ptr, act_vil, 0x200), "main_vis=1 must NOT skip cosmetics!"
        assert not lib.acnh_perf_is_offscreen_cosmetic_skip(mem_ptr, act_vil, 0x400), "shadow_vis=1 must NOT skip cosmetics!"
        wrf32(mem, xf_vil + 0x280, 15.0)  # dist_at == 15.0 (not strictly > 15.0)
        assert not lib.acnh_perf_is_offscreen_cosmetic_skip(mem_ptr, act_vil, 0x0), "dist<=15u must NOT skip cosmetics!"
        wrf32(mem, xf_vil + 0x280, 18.0)
        wr64(mem, efm_obj + 0x1da0, 0xdeadbeef)  # cutscene active!
        assert not lib.acnh_perf_is_offscreen_cosmetic_skip(mem_ptr, act_vil, 0x0), "EventFlow cutscene must block cosmetic skip!"
        wr64(mem, efm_obj + 0x1da0, 0)
        wr32(mem, act_vil + 0x15c, 1)  # PlayerActor shield
        assert not lib.acnh_perf_is_offscreen_cosmetic_skip(mem_ptr, act_vil, 0x0), "PlayerActor must NEVER skip cosmetics!"
        wr32(mem, act_vil + 0x15c, 6)
        # Camera cut cooldown blocks cosmetic skip
        lib.acnh_perf_update_live_camera(0.0, 0.0, 60.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-60.0)  # move=10 > 5 -> cut!
        assert not lib.acnh_perf_is_offscreen_cosmetic_skip(mem_ptr, act_vil, 0x0), "cam_cut_cooldown must block cosmetic skip!"
        for wf in range(40, 44):
            lib.acnh_perf_on_frame_end(wf, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 60.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-60.0)
        assert lib.acnh_perf_is_offscreen_cosmetic_skip(mem_ptr, act_vil, 0x0)

        # 28e: Deep-offscreen stationary Tier-A Phase 3 10 Hz throttle + instant 30 Hz wake
        act_tree = 0x86000; xf_tree = 0x86400; mc_tree = 0x86800
        act_bug  = 0x87000; xf_bug  = 0x87400; mc_bug  = 0x87800
        setup_actor(act_tree, xf_tree, mc_tree, pid=9,  px=0.0, pz=35.0)  # Tier-A Tree, dist_at=35 > 28
        setup_actor(act_bug,  xf_bug,  mc_bug,  pid=84, px=0.0, pz=35.0)  # Tier-B InsectFieldActor (NEVER P3 throttled!)
        wr32(mem, mc_tree + 0x8b0, 0); wr32(mem, mc_tree + 0x8f8, 0)
        wr32(mem, mc_bug  + 0x8b0, 0); wr32(mem, mc_bug  + 0x8f8, 0)
        f_p3 = 44
        # 8-frame actor_age warmup + 1st drift_epoch frame MUST run 30 Hz
        for _ in range(9):
            f_p3 += 1
            lib.acnh_perf_on_frame_end(f_p3, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 60.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-60.0)
            assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, act_tree, 3)
            assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, act_bug, 3)
        # Steady stable camera: Tier-A P3 skips 16/24 frames (exact 10 Hz / 1-in-3), Tier-B skips 0/24!
        p3_tree_sk = p3_bug_sk = 0
        for _ in range(24):
            f_p3 += 1
            lib.acnh_perf_on_frame_end(f_p3, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 60.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-60.0)
            if lib.acnh_perf_should_skip_actor_phase(mem_ptr, act_tree, 3): p3_tree_sk += 1
            if lib.acnh_perf_should_skip_actor_phase(mem_ptr, act_bug,  3): p3_bug_sk  += 1
        assert p3_tree_sk == 16, f"Tier-A deep-offscreen P3 expected 16/24 skips (10 Hz), got {p3_tree_sk}"
        assert p3_bug_sk == 0, f"Tier-B critter MUST NEVER skip P3 (got {p3_bug_sk})"
        # Find a frame where act_tree would skip, then verify ALL instant-wake triggers!
        for _ in range(3):
            f_p3 += 1
            lib.acnh_perf_on_frame_end(f_p3, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 60.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-60.0)
            if lib.acnh_perf_should_skip_actor_phase(mem_ptr, act_tree, 3):
                break
        # Frustum entry (0x200 / 0x400 / 0x002 / 0x1000) -> instant 30 Hz wake!
        for flg in (0x200, 0x400, 0x002, 0x1000):
            wr32(mem, mc_tree + 0x8f8, flg)
            assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, act_tree, 3), f"P3 failed instant wake on mc_flags={hex(flg)}"
        wr32(mem, mc_tree + 0x8f8, 0)
        # Non-stationary transform -> instant 30 Hz wake!
        wrf32(mem, xf_tree + 0x290, 0.25)
        assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, act_tree, 3), "Non-stationary prop must wake to 30 Hz!"
        wrf32(mem, xf_tree + 0x290, 0.0)
        # Close dist <= 28u -> instant 30 Hz wake!
        wrf32(mem, xf_tree + 0x280, 28.0)
        assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, act_tree, 3), "Prop <=28u must wake to 30 Hz!"
        wrf32(mem, xf_tree + 0x280, 35.0)
        # Camera movement (>= 0.05u) -> instant 30 Hz wake!
        lib.acnh_perf_update_live_camera(0.2, 0.0, 60.0, 0.2, 0.0, 0.0, 1,0,0,-0.2, 0,1,0,0, 0,0,1,-60.0)
        assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, act_tree, 3), "Camera move must wake P3 to 30 Hz!"

        # 28f & 28g: Off-screen Bug/Fish visual skeletal 10 Hz throttle + direct weak hle_game_02ab7c60 call!
        # Build a moving FishFieldActor (pid=135) with ASModelCalcCallback (0x0415a4a0) and subclass vfn_188 (0x01555550)
        act_fish = 0x88000; xf_fish = 0x88400; mc_fish = 0x88800; mdl_fish = 0x89200; cb_fish = 0x89600; vtbl_sub = 0x89a00
        setup_actor(act_fish, xf_fish, mc_fish, pid=135, px=0.0, pz=30.0)  # dist_at=30 > 25
        wr64(mem, mc_fish + 0x48, act_fish)
        wr64(mem, mc_fish + 0x8a8, mdl_fish)
        wr32(mem, mc_fish + 0x8f8, 0)  # outside both main & shadow frustums
        wr64(mem, mdl_fish + 0x58, cb_fish)
        wr64(mem, cb_fish, 0x0415a4a0)  # asys::ASModelCalcCallback
        wr64(mem, xf_fish, vtbl_sub)
        wr64(mem, vtbl_sub + 0x188, 0x01555550)  # subclass vfn_188
        wr64(mem, vtbl_sub + 0x190, 0x010262f0)
        # Warm up 8 frames for msync
        f_bf = f_p3 + 5
        for _ in range(9):
            f_bf += 1
            lib.acnh_perf_on_frame_end(f_bf, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 60.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-60.0)
            wrf32(mem, xf_fish + 0x278, float(f_bf) * 0.1)  # fish swims every frame!
            c.sp = 0x180000; c.x[0] = mc_fish; c.x[1] = xf_fish
            lib.hle_perf_model_sync_transform(ctypes.byref(c))
        # Over 24 frames of continuous swimming: offscreen >25u Fish skips 16/24 (10 Hz) AND on the 8 run
        # frames calls hle_game_02ab7c60 directly (8 orig_calc_mtx calls, ZERO guest_call to 0x02ab7c50)!
        lib.mock_clear_guest_calls()
        cm_before = lib.mock_get_calc_mtx_calls()
        v188_before = lib.mock_get_sub_vfn188_calls()
        for i in range(24):
            f_bf += 1
            lib.acnh_perf_on_frame_end(f_bf, 950, 38_000_000)
            wrf32(mem, xf_fish + 0x278, float(i + 1) * 0.1)  # moving every frame
            wrf32(mem, xf_fish + 0x280, 30.0)
            c.sp = 0x180000; c.x[0] = mc_fish; c.x[1] = xf_fish
            lib.hle_perf_model_sync_transform(ctypes.byref(c))
        cm_ran = lib.mock_get_calc_mtx_calls() - cm_before
        v188_ran = lib.mock_get_sub_vfn188_calls() - v188_before
        assert cm_ran in (4, 5) and v188_ran == cm_ran, f"Wave N offscreen Fish expected 6 Hz (4-5/24 runs), got cm={cm_ran} v188={v188_ran}"
        # Verify ZERO guest_call to 0x02ab7c50 (all calls went via direct weak hle_game_02ab7c60!)
        for gi in range(lib.mock_get_guest_call_count()):
            assert lib.mock_get_guest_call_addr(gi) != 0x02ab7c50, "Subclass msync still used guest_call(0x02ab7c50)!"
        # Wave N: Distant visible Fish (> 20u) runs 15 Hz (3/6); close visible Fish (<= 20u) MUST run 6/6 (30 Hz)!
        wr32(mem, mc_fish + 0x8f8, 0x200)
        cm_vis_before = lib.mock_get_calc_mtx_calls()
        for i in range(6):
            f_bf += 1
            lib.acnh_perf_on_frame_end(f_bf, 950, 38_000_000)
            wrf32(mem, xf_fish + 0x278, float(i + 30) * 0.1)
            c.sp = 0x180000; c.x[0] = mc_fish; c.x[1] = xf_fish
            lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_calc_mtx_calls() - cm_vis_before == 3, "Wave N distant visible Fish (>20u) expected 15 Hz (3/6)!"
        wrf32(mem, xf_fish + 0x278, 0.0); wrf32(mem, xf_fish + 0x280, 15.0)  # close visible dist=15 <= 20
        cm_cvis_before = lib.mock_get_calc_mtx_calls()
        for i in range(6):
            f_bf += 1
            lib.acnh_perf_on_frame_end(f_bf, 950, 38_000_000)
            wrf32(mem, xf_fish + 0x278, float(i + 1) * 0.1)
            c.sp = 0x180000; c.x[0] = mc_fish; c.x[1] = xf_fish
            lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_calc_mtx_calls() - cm_cvis_before == 6, "Close visible Fish (<=20u) MUST stay 100% 30 Hz!"
        wr32(mem, mc_fish + 0x8f8, 0)
        wrf32(mem, xf_fish + 0x278, 0.0); wrf32(mem, xf_fish + 0x280, 15.0)  # close offscreen dist=15 <= 16
        cm_cls_before = lib.mock_get_calc_mtx_calls()
        for i in range(6):
            f_bf += 1
            lib.acnh_perf_on_frame_end(f_bf, 950, 38_000_000)
            wrf32(mem, xf_fish + 0x278, float(i + 1) * 0.1)
            c.sp = 0x180000; c.x[0] = mc_fish; c.x[1] = xf_fish
            lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_calc_mtx_calls() - cm_cls_before == 6, "Close offscreen Fish (<=16u) MUST stay 100% 30 Hz!"
        # Verify P1 AI (phase == 1) for Fish stays 100% 30 Hz!
        assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, act_fish, 1), "Fish P1 AI MUST stay 100% 30 Hz!"
        print("[PASS] Test 28: Wave H pack (Cemu 17/19.5/22ms gov, worldao_u32 getter, spr<=1.8f clutter cull, offscreen cosmetic skip, Tier-A P3 10Hz + instant wake, Bug/Fish 10Hz skel, weak hle_game_02ab7c60)")

        # ---- Test 29: Wave I Safe Draw Reductions (D1/D2/D3a) + All Wave I Hook Providers
        #   29a. D1 Flyover draw cuts via dense_draws_latched even at LOW CPU pressure (dt=24ms, draws=1100):
        #        L1 shadow small-caster ON, gov=0 prop/shadow cull ON (spr<=5.5f shielded), SSAO & PlanarRefl
        #        latch OFF + acnh_perf_is_ssao_cut() / acnh_perf_is_refl_cut() + EnvMap heavy interval=12!
        #   29b. 2-step governor attack when cpu_ema >= k_gov_up[2] + 5.0f (0->2 in 12f, 1->3 in 12f)!
        #   29c. Per-core zero-TLS acnh_perf_last_msync_was_t1_static(mc_va) + zero-call stationary msync
        #        pure-xf subclasses (0x01059d80, 0x01604e80 unattached vs attached, 0x0105a5c0 unattached vs attached,
        #        vs non-pure 0x01555550 calling vfn_188)!
        #   29d. acnh_perf_should_throttle_attach_model() (6 Hz off-screen >15u, frustum/close/Player/cutscene shields)
        #   29e. acnh_perf_should_throttle_offscreen_npc_xlink() (5 Hz NPC pid {5,6,25} >15u, Player/non-NPC/vis shields)
        #   29f. acnh_perf_villager_as_conserved_dt() (10 Hz 18..35u, 6 Hz >35u, conserved dt <=0.25f, instant wake/flush, Player shield)
        lib.mock_reset()
        lib.acnh_perf_init()
        c = make_cpu(); c.sp = 0x180000
        # 29a: Low-pressure Cemu/Flyover (draws=1100, dt=24ms -> pressure=0.0, gov=0, dense_draws_latched=True!)
        fr = 0x24000
        for off in range(0, 0x144, 4):
            wrf32(mem, fr + off, 0.0)
        wrf32(mem, fr + 0x00, 1.0); wrf32(mem, fr + 0x14, 1.0); wrf32(mem, fr + 0x28, 1.0); wrf32(mem, fr + 0xe4, 300.0)
        view_va = 0xa0000; wr64(mem, view_va + 0x98, 0); wr64(mem, view_va + 0x88, 0)
        env_m = 0x18000; env_p = 0x19000; env_c = 0x1a000
        ctypes.memset(mem_ptr + env_m, 0, 0x1000); ctypes.memset(mem_ptr + env_p, 0, 0x400)
        mem[env_m + 8] = 0x04; mem[env_m + 0xb] = 1
        wr32(mem, env_m + 0xd80, 1); wr64(mem, env_m + 0xd88, env_p)
        wr64(mem, env_p + 0x160, 0x20000); wr64(mem, env_p + 0x170, 0)
        assert not lib.acnh_perf_is_ssao_cut() and not lib.acnh_perf_is_refl_cut()
        for f in range(1, 26):
            lib.acnh_perf_on_frame_end(f, 1100, 24_000_000)
            c.x[0] = 0xa1000; c.x[1] = 0xa2000; c.x[2] = view_va; c.x[3] = 0xa3000
            lib.hle_perf_ssao_draw(ctypes.byref(c))
            c.x[0] = 0xa1000; c.x[1] = view_va; lib.hle_perf_ssao_release(ctypes.byref(c))
            c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view_va
            lib.hle_perf_planar_refl_draw(ctypes.byref(c))
            c.x[0] = 0xa4000; c.x[1] = view_va; lib.hle_perf_planar_refl_release(ctypes.byref(c))
            if f <= 10:
                mem[env_p + 0x1b0] = 0; mem[env_p + 0x1b1] = 7
                c.x[0] = env_m; c.x[3] = env_c; lib.acnh_perf_gate_envmap(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.pressure < 0.05, f"Expected low pressure Flyover, got {st.pressure}"
        assert lib.acnh_perf_shadow_small_caster_enabled(), "D1: L1 shadow small-caster must unlock on dense_draws_latched!"
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -5.0, 1.5), "D1: micro-clutter <=1.8f must cull!"
        # Wave Q9 D6: eff_gov=3 (tiny <=3.8f @ 6u, med <=5.5f @ 12u; spr>5.5f 100% shielded!)
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -6.0, 3.8), "D1/D6: eff_gov=3 shadow <=3.8f @ 6u must cull!"
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -5.0, 3.8), "D1/D6: eff_gov=3 shadow @ 5u must keep!"
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -104.0, 3.8), "D1/VF3: prop <=3.8f @ dz=54u must cull!"
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -124.0, 5.5), "D1/VF3: prop <=5.5f @ dz=74u must cull!"
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -200.0, 5.827), "D1 violated spr<=5.5f PlayerBody shield!"
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, 19.0, 3.8), "D3a: behind-cam <=3.8f @ nz=-19 must cull on dense_draws!"
        assert lib.acnh_perf_is_ssao_cut(), "D1: SSAO must cut & report acnh_perf_is_ssao_cut()==True on Flyover dense_draws!"
        assert not lib.acnh_perf_is_refl_cut(), "Wave R2 C1: Real Wii U default PlanarRefl MUST stay ON in Flyover (gov==0)!"
        # Opt-in gate_planar_refl=1 via cfg still cuts & reports acnh_perf_is_refl_cut()==True on Flyover after 8f debounce!
        lib.acnh_perf_apply_cfg_buf(b"gate_planar_refl=1\n")
        for f_r in range(26, 35):
            lib.acnh_perf_on_frame_end(f_r, 1100, 24_000_000)
            c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view_va
            lib.hle_perf_planar_refl_draw(ctypes.byref(c))
            c.x[0] = 0xa4000; c.x[1] = view_va; lib.hle_perf_planar_refl_release(ctypes.byref(c))
        assert lib.acnh_perf_is_refl_cut(), "Opt-in gate_planar_refl=1 must cut & report acnh_perf_is_refl_cut()==True on Flyover!"
        lib.acnh_perf_apply_cfg_buf(b"gate_planar_refl=0\n")
        # EnvMap heavy interval=180 (Wave Q16 A#5) on dense_draws_latched even at low CPU pressure!
        # Run once on slot-0 frame f=192 (192%3==0, 192-10=182 >= 180), then next 179 frames (193..371, elapsed < 180) MUST skip!
        lib.acnh_perf_on_frame_end(192, 1100, 24_000_000)
        mem[env_p + 0x1b0] = 0; mem[env_p + 0x1b1] = 7
        c.x[0] = env_m; c.x[3] = env_c; lib.acnh_perf_gate_envmap(ctypes.byref(c))
        env_before = lib.mock_get_envmap_calls()
        assert env_before == 11, f"Expected EnvMap run on f=192, got {env_before}"
        for f in range(193, 372):  # 179 frames (< 180 heavy interval): MUST skip all 179!
            lib.acnh_perf_on_frame_end(f, 1100, 24_000_000)
            mem[env_p + 0x1b0] = 0; mem[env_p + 0x1b1] = 7
            c.x[0] = env_m; c.x[3] = env_c; lib.acnh_perf_gate_envmap(ctypes.byref(c))
        assert lib.mock_get_envmap_calls() == env_before, f"D2/Q16: EnvMap did not use heavy interval=180 on dense_draws_latched!"
        # Frame 372 (192 + 180 = 372, 372%3==0) runs cleanly!
        lib.acnh_perf_on_frame_end(372, 1100, 24_000_000)
        mem[env_p + 0x1b0] = 0; mem[env_p + 0x1b1] = 7
        c.x[0] = env_m; c.x[3] = env_c; lib.acnh_perf_gate_envmap(ctypes.byref(c))
        assert lib.mock_get_envmap_calls() == env_before + 1, "D2/Q16: EnvMap did not run on f=372 (interval=180)!"
        # Scene change clears ssao_cut & refl_cut immediately!
        lib.acnh_perf_notify_scene_change()
        assert not lib.acnh_perf_is_ssao_cut() and not lib.acnh_perf_is_refl_cut()

        # 29b: 2-step governor attack when cpu_ema >= k_gov_up[2] + 5.0f!
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        f = 0
        # Latch dense_draws_latched at calm 24ms (gov=0)
        for _ in range(20):
            f += 1; lib.acnh_perf_on_frame_end(f, 950, 24_000_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 0
        # Spike to 42ms (cpu_ema >= 30.5 + 5.0 = 35.5ms): on 12th frame above 25ms, MUST jump 0 -> 2 in ONE step!
        jumped_0_to_2 = False
        for _ in range(25):
            f += 1; lib.acnh_perf_on_frame_end(f, 950, 42_000_000)
            lvl = lib.acnh_perf_get_cpu_gov_level()
            if lvl == 2:
                jumped_0_to_2 = True
                break
            assert lvl == 0, f"Expected direct 0->2 jump at 42ms, saw intermediate lvl={lvl}!"
        assert jumped_0_to_2, "2-step governor attack 0->2 failed!"
        # Also test 1->3 2-step attack (start at gov=1 via 26.5ms, then spike to 42ms -> jumps 1->3!)
        lib.mock_reset(); lib.mock_set_real_wiiu(True); lib.acnh_perf_init()
        f = 0
        for _ in range(35):
            f += 1; lib.acnh_perf_on_frame_end(f, 950, 26_500_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 1
        jumped_1_to_3 = False
        for _ in range(25):
            f += 1; lib.acnh_perf_on_frame_end(f, 950, 42_000_000)
            lvl = lib.acnh_perf_get_cpu_gov_level()
            if lvl == 3:
                jumped_1_to_3 = True
                break
            assert lvl == 1, f"Expected direct 1->3 jump at 42ms, saw intermediate lvl={lvl}!"
        assert jumped_1_to_3, "2-step governor attack 1->3 failed!"

        # 29c: Per-core zero-TLS acnh_perf_last_msync_was_t1_static() + zero-call pure-xf msync subclasses!
        lib.mock_reset(); lib.acnh_perf_init()
        for f in range(1, 20):
            lib.acnh_perf_on_frame_end(f, 950, 36_000_000)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        def setup_msync_sub(idx, vfn188_addr):
            base = 0x90000 + idx * 0x2000
            mc_v = base; xf_v = base + 0x900; mdl_v = base + 0xd00; vt_v = base + 0x1100
            ctypes.memset(mem_ptr + base, 0, 0x1400)
            wr64(mem, mc_v + 0x8a8, mdl_v)
            wr64(mem, xf_v, vt_v)
            wr64(mem, vt_v + 0x188, vfn188_addr)
            wr64(mem, vt_v + 0x190, 0x010262f0)
            wrf32(mem, xf_v + 0x278, float(idx) * 10.0)
            wrf32(mem, xf_v + 0x27c, 0.0)
            wrf32(mem, xf_v + 0x280, 10.0)
            wrf32(mem, xf_v + 0x2a0, 1.0); wrf32(mem, xf_v + 0x2a4, 1.0); wrf32(mem, xf_v + 0x2a8, 1.0)
            # Pre-seed model matrix matching what vfn_188 writes (identity for 0x0105a5c0 unattached, else identity+pos)
            wrf32(mem, mdl_v + 0x238, 1.0); wrf32(mem, mdl_v + 0x24c, 1.0); wrf32(mem, mdl_v + 0x260, 1.0)
            if vfn188_addr != 0x0105a5c0:
                wrf32(mem, mdl_v + 0x244, float(idx) * 10.0)
                wrf32(mem, mdl_v + 0x254, 0.0)
                wrf32(mem, mdl_v + 0x264, 10.0)
            wrf32(mem, mdl_v + 0x268, 1.0); wrf32(mem, mdl_v + 0x26c, 1.0); wrf32(mem, mdl_v + 0x270, 1.0)
            wrf32(mem, mdl_v + 0x274, 1.0); wrf32(mem, mdl_v + 0x278, 1.0); wrf32(mem, mdl_v + 0x27c, 1.0)
            mem[mdl_v + 0x280] = 0  # clean dirty bit
            # For 0x01604e80: unattached requires [xf+0x2e8]==0 && [xf+0x2f0]==-1
            wr64(mem, xf_v + 0x2e8, 0)
            wr32(mem, xf_v + 0x2f0, 0xFFFFFFFF)
            return mc_v, xf_v, mdl_v
        mc_pure,  xf_pure,  _ = setup_msync_sub(0, 0x01059d80)  # pure Euler*scale
        mc_ftr,   xf_ftr,   _ = setup_msync_sub(1, 0x01604e80)  # FtrTransform (unattached)
        mc_att,   xf_att,   _ = setup_msync_sub(2, 0x0105a5c0)  # AttachTransform (unattached identity)
        mc_unk,   xf_unk,   _ = setup_msync_sub(3, 0x01555550)  # unknown/billboard (MUST call vfn_188!)
        # 8-frame warmup for all 4 subclasses
        f_ms = 20
        lib.acnh_perf_test_set_core_id(0)
        for _ in range(9):
            f_ms += 1; lib.acnh_perf_on_frame_end(f_ms, 950, 36_000_000)
            for mcv, xfv in ((mc_pure, xf_pure), (mc_ftr, xf_ftr), (mc_att, xf_att), (mc_unk, xf_unk)):
                c.x[0] = mcv; c.x[1] = xfv; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        # Post-warmup stationary frame: pure 0x01059d80, unattached 0x01604e80, unattached 0x0105a5c0 -> ZERO vfn_188 calls!
        f_ms += 1; lib.acnh_perf_on_frame_end(f_ms, 950, 36_000_000)
        for mcv, xfv, lbl in ((mc_pure, xf_pure, "0x01059d80"), (mc_ftr, xf_ftr, "0x01604e80"), (mc_att, xf_att, "0x0105a5c0")):
            v_pre = lib.mock_get_sub_vfn188_calls(); cm_pre = lib.mock_get_calc_mtx_calls(); ms_pre = lib.mock_get_msync_calls()
            c.x[0] = mcv; c.x[1] = xfv; lib.hle_perf_model_sync_transform(ctypes.byref(c))
            assert lib.mock_get_sub_vfn188_calls() == v_pre, f"Wave I pure-xf {lbl} still called vfn_188!"
            assert lib.mock_get_calc_mtx_calls() == cm_pre, f"Wave I pure-xf {lbl} still called calcMtx!"
            assert lib.mock_get_msync_calls() == ms_pre, f"Wave I pure-xf {lbl} fell back to orig_model_sync!"
            assert lib.acnh_perf_last_msync_was_t1_static(mcv), f"acnh_perf_last_msync_was_t1_static False after T1 skip for {lbl}!"
        # Per-core isolation: Core 0 has mc_att latched; Core 1 MUST report False for mc_att!
        assert lib.acnh_perf_last_msync_was_t1_static(mc_att)
        assert not lib.acnh_perf_last_msync_was_t1_static(mc_pure)  # overwritten by latest call on Core 0
        lib.acnh_perf_test_set_core_id(1)
        assert not lib.acnh_perf_last_msync_was_t1_static(mc_att), "Per-core isolation broken: Core 1 saw Core 0's T1 mc!"
        lib.acnh_perf_test_set_core_id(0)
        # Non-pure unknown/billboard 0x01555550 MUST still call vfn_188 (and T1 static skip after matrix compare!)
        v_pre = lib.mock_get_sub_vfn188_calls()
        c.x[0] = mc_unk; c.x[1] = xf_unk; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_sub_vfn188_calls() == v_pre + 1, "Non-pure subclass 0x01555550 skipped vfn_188!"
        # Attached 0x01604e80 ([xf+0x2e8] != 0) & attached 0x0105a5c0 MUST fall back to calling vfn_188!
        wr64(mem, xf_ftr + 0x2e8, 0x12340000)
        v_pre = lib.mock_get_sub_vfn188_calls()
        c.x[0] = mc_ftr; c.x[1] = xf_ftr; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_sub_vfn188_calls() == v_pre + 1, "Attached 0x01604e80 must call vfn_188!"
        wr64(mem, xf_att + 0x2e8, 0x12340000)
        v_pre = lib.mock_get_sub_vfn188_calls()
        c.x[0] = mc_att; c.x[1] = xf_att; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_sub_vfn188_calls() == v_pre + 1, "Attached 0x0105a5c0 must call vfn_188!"

        # 29d & 29e: acnh_perf_should_throttle_attach_model (6 Hz, child/parent mc_va, >20u) &
        #            acnh_perf_should_throttle_offscreen_npc_xlink (5 Hz, NPC pid {5,6,25}, >20u)
        efm_slot = 0x81000; efm_obj = 0x82000
        wr64(mem, 0x0000f018, efm_slot); wr64(mem, efm_slot, efm_obj); wr64(mem, efm_obj + 0x1da0, 0)
        act_npc = 0x98000; xf_npc = 0x98400; mc_npc = 0x98800; mc_child = 0x9c000
        act_plr = 0x99000; xf_plr = 0x99400; mc_plr = 0x99800; mc_pchild = 0x9d000
        act_obj = 0x9a000; xf_obj = 0x9a400; mc_obj = 0x9a800
        setup_actor(act_npc, xf_npc, mc_npc, pid=6, px=0.0, pz=25.0)  # Villager dist=25 > 20
        setup_actor(act_plr, xf_plr, mc_plr, pid=1, px=0.0, pz=25.0)  # Player (SHIELDED!)
        setup_actor(act_obj, xf_obj, mc_obj, pid=9, px=0.0, pz=25.0)  # Tree (non-NPC for npc_xlink)
        wr64(mem, mc_npc + 0x48, act_npc); wr32(mem, mc_npc + 0x8f8, 0)
        wr64(mem, mc_child + 0x48, act_npc); wr32(mem, mc_child + 0x8f8, 0)
        wr64(mem, mc_plr + 0x48, act_plr); wr32(mem, mc_plr + 0x8f8, 0)
        wr64(mem, mc_pchild + 0x48, act_plr); wr32(mem, mc_pchild + 0x8f8, 0)
        am_npc_sk = am_plr_sk = xl_npc_sk = xl_plr_sk = xl_obj_sk = 0
        f_th = f_ms + 5
        for _ in range(30):  # 30 frames: attach_model (1/5 -> 24 skips), npc_xlink (1/6 -> 25 skips)
            f_th += 1
            lib.acnh_perf_on_frame_end(f_th, 950, 36_000_000)
            if lib.acnh_perf_should_throttle_attach_model(mem_ptr, mc_child, mc_npc): am_npc_sk += 1
            if lib.acnh_perf_should_throttle_attach_model(mem_ptr, mc_pchild, mc_plr): am_plr_sk += 1
            if lib.acnh_perf_should_throttle_offscreen_npc_xlink(mem_ptr, act_npc, 0x0): xl_npc_sk += 1
            if lib.acnh_perf_should_throttle_offscreen_npc_xlink(mem_ptr, act_plr, 0x0): xl_plr_sk += 1
            if lib.acnh_perf_should_throttle_offscreen_npc_xlink(mem_ptr, act_obj, 0x0): xl_obj_sk += 1
        assert am_npc_sk == 24, f"attach_model expected 24/30 skips (6 Hz), got {am_npc_sk}"
        assert am_plr_sk == 0,  f"attach_model must shield Player (got {am_plr_sk})"
        assert xl_npc_sk == 27, f"offscreen_npc_xlink expected 27/30 skips (3 Hz), got {xl_npc_sk}"
        assert xl_plr_sk == 0,  f"offscreen_npc_xlink must shield Player (got {xl_plr_sk})"
        assert xl_obj_sk == 0,  f"offscreen_npc_xlink must only throttle NPC pids 5/6/25 (got {xl_obj_sk})"
        # Verify visible (0x200/0x400), close (<=20u attach / <=15u xlink), and EventFlow cutscene block BOTH throttles!
        for _ in range(10):
            f_th += 1; lib.acnh_perf_on_frame_end(f_th, 950, 36_000_000)
            if lib.acnh_perf_should_throttle_attach_model(mem_ptr, mc_child, mc_npc) and lib.acnh_perf_should_throttle_offscreen_npc_xlink(mem_ptr, act_npc, 0x0):
                break
        wr32(mem, mc_npc + 0x8f8, 0x200)
        assert not lib.acnh_perf_should_throttle_attach_model(mem_ptr, mc_child, mc_npc), "Visible parent mc must wake attach_model!"
        wr32(mem, mc_npc + 0x8f8, 0); wr32(mem, mc_child + 0x8f8, 0x400)
        assert not lib.acnh_perf_should_throttle_attach_model(mem_ptr, mc_child, mc_npc), "Shadow-vis child mc must wake attach_model!"
        wr32(mem, mc_child + 0x8f8, 0)
        assert not lib.acnh_perf_should_throttle_offscreen_npc_xlink(mem_ptr, act_npc, 0x400)
        wrf32(mem, xf_npc + 0x280, 20.0)
        assert not lib.acnh_perf_should_throttle_attach_model(mem_ptr, mc_child, mc_npc), "dist<=20u must NOT throttle attach_model!"
        wrf32(mem, xf_npc + 0x280, 15.0)
        assert not lib.acnh_perf_should_throttle_offscreen_npc_xlink(mem_ptr, act_npc, 0x0), "dist<=15u must NOT throttle npc_xlink!"
        wrf32(mem, xf_npc + 0x280, 25.0)
        wr64(mem, efm_obj + 0x1da0, 0xdeadbeef)
        assert not lib.acnh_perf_should_throttle_attach_model(mem_ptr, mc_child, mc_npc), "Cutscene must block attach_model!"
        assert not lib.acnh_perf_should_throttle_offscreen_npc_xlink(mem_ptr, act_npc, 0x0), "Cutscene must block npc_xlink!"
        wr64(mem, efm_obj + 0x1da0, 0)

        # 29f: acnh_perf_villager_as_conserved_dt() — 10 Hz (16..28u), 6 Hz (>28u), conserved dt <=0.25f, instant wake/flush, Player shield!
        dt_out = ctypes.c_float(0.0)
        # Mid-range off-screen Villager (dist=25u in (16, 28]): exact 10 Hz (skips 2 of 3) with exact 3*dt conservation!
        wrf32(mem, xf_npc + 0x280, 25.0)
        mid_skips = 0; mid_dt_sum = 0.0; plr_skips = 0
        for _ in range(15):
            f_th += 1; lib.acnh_perf_on_frame_end(f_th, 950, 36_000_000)
            if lib.acnh_perf_villager_as_conserved_dt(mem_ptr, act_npc, 0x0, 1.0/30.0, ctypes.byref(dt_out)):
                mid_skips += 1
            else:
                mid_dt_sum += dt_out.value
            if lib.acnh_perf_villager_as_conserved_dt(mem_ptr, act_plr, 0x0, 1.0/30.0, ctypes.byref(dt_out)):
                plr_skips += 1
            else:
                assert math.isclose(dt_out.value, 1.0/30.0, rel_tol=1e-5)
        assert mid_skips == 10, f"Villager AS mid-range expected 10/15 skips (10 Hz), got {mid_skips}"
        assert math.isclose(mid_dt_sum, 15.0/30.0, rel_tol=1e-4), f"Villager AS mid-range dt conservation drifted: {mid_dt_sum}"
        assert plr_skips == 0, "Villager AS MUST NEVER skip Player (pid==1)!"
        # Far off-screen Villager (dist=45u > 28u): exact 6 Hz (skips 4 of 5) with exact 5*dt conservation!
        wrf32(mem, xf_npc + 0x280, 45.0)
        # Align start right after a run frame so 15 frames span exact 3 cycles of 5!
        for _ in range(6):
            f_th += 1; lib.acnh_perf_on_frame_end(f_th, 950, 36_000_000)
            if not lib.acnh_perf_villager_as_conserved_dt(mem_ptr, act_npc, 0x0, 1.0/30.0, ctypes.byref(dt_out)):
                break
        far_skips = 0; far_dt_sum = 0.0
        for _ in range(15):
            f_th += 1; lib.acnh_perf_on_frame_end(f_th, 950, 36_000_000)
            if lib.acnh_perf_villager_as_conserved_dt(mem_ptr, act_npc, 0x0, 1.0/30.0, ctypes.byref(dt_out)):
                far_skips += 1
            else:
                far_dt_sum += dt_out.value
        assert far_skips == 12, f"Villager AS far expected 12/15 skips (6 Hz), got {far_skips}"
        assert math.isclose(far_dt_sum, 15.0/30.0, rel_tol=1e-4), f"Villager AS far dt conservation drifted: {far_dt_sum}"
        # Instant wake & flush on frustum entry (0x200) + cap <= 0.25f!
        # (a) Accumulate 2 skipped frames at normal 1/30s, then enter frustum -> wakes & flushes exact 3/30s!
        act_cap = 0x9e000; xf_cap = 0x9e400; mc_cap = 0x9e800
        setup_actor(act_cap, xf_cap, mc_cap, pid=6, px=0.0, pz=45.0)
        acc_sk = 0
        for _ in range(10):
            f_th += 1; lib.acnh_perf_on_frame_end(f_th, 950, 36_000_000)
            if lib.acnh_perf_villager_as_conserved_dt(mem_ptr, act_cap, 0x0, 1.0/30.0, ctypes.byref(dt_out)):
                acc_sk += 1
                if acc_sk == 2:
                    break
            else:
                acc_sk = 0
        assert acc_sk == 2
        f_th += 1; lib.acnh_perf_on_frame_end(f_th, 950, 36_000_000)
        assert not lib.acnh_perf_villager_as_conserved_dt(mem_ptr, act_cap, 0x200, 1.0/30.0, ctypes.byref(dt_out)), "Frustum entry must wake Villager AS!"
        assert math.isclose(dt_out.value, 3.0/30.0, rel_tol=1e-5), f"Villager AS frustum wake flush mismatch: expected 0.10, got {dt_out.value}"
        # (b) Accumulate 3 skipped frames (0.10s banked), then pass large dt_in=0.20s -> flushes & clamps to <= 0.25f!
        acc_sk = 0
        for _ in range(12):
            f_th += 1; lib.acnh_perf_on_frame_end(f_th, 950, 36_000_000)
            if lib.acnh_perf_villager_as_conserved_dt(mem_ptr, act_cap, 0x0, 1.0/30.0, ctypes.byref(dt_out)):
                acc_sk += 1
                if acc_sk == 3:
                    break
            else:
                acc_sk = 0
        assert acc_sk == 3
        f_th += 1; lib.acnh_perf_on_frame_end(f_th, 950, 36_000_000)
        assert not lib.acnh_perf_villager_as_conserved_dt(mem_ptr, act_cap, 0x0, 0.20, ctypes.byref(dt_out)), "Large dt_in>1/30 must wake & flush!"
        assert math.isclose(dt_out.value, 0.25, rel_tol=1e-5), f"Villager AS conserved dt cap failed: expected 0.25, got {dt_out.value}"
        # Next visible frame has pending_dt drained (outputs exact dt_in)!
        f_th += 1; lib.acnh_perf_on_frame_end(f_th, 950, 36_000_000)
        assert not lib.acnh_perf_villager_as_conserved_dt(mem_ptr, act_cap, 0x200, 1.0/30.0, ctypes.byref(dt_out))
        assert math.isclose(dt_out.value, 1.0/30.0, rel_tol=1e-5)
        print("[PASS] Test 29: Wave I pack (D1 Flyover cuts, D2 WorldAo/EnvMap, D3a behind-cam, 2-step gov, ssao/refl_cut, per-core msync T1 + zero-call pure-xf, attach_model 6Hz, npc_xlink 5Hz, villager AS conserved dt)")

        # ---- Test 30: Wave J pack
        #   30a. All 7 strong Wave J hook providers (cpu_gov_level, dense_island_active,
        #        is_cam_cut_cooldown, get_frame_count32, should_throttle_distant_fish,
        #        should_throttle_onscreen_npc_secondary, mark_attach_model_static)
        #   30b. J1-A drain hook: hle_perf_sound_mgr_calc calls game_hot_hle_t14_sync_deferred_doubutsugo
        #        and strictly preserves c->x[0..2]!
        #   30c. J2-D.2 native C 0x01044d00 pure_kind==1 3x4 TRS matrix build + direct hle_game_02ab7c60(model, 7)
        #        with 0-ULP bit-exact verification against REAL ARM64 Unicorn execution across all 9 overrides!
        #   30d. J2-E.2b hle_perf_phive_cloth_calc unlocks high-pressure tier at gov>=2 even when pressure<0.75/0.45
        #        while preserving Player close-moving 30 Hz shield and dt conservation!
        #   30e. P3.1 Flyover Core-0 draw-pressure shadow-clutter tier (draws_ema>=1150 -> draw_gov=2,
        #        >=1500 -> draw_gov=3, L2 eligible >=1350) strictly SHADOW PASS ONLY, main color pass untouched,
        #        and hard spr>=5.5f shield (Player/Villagers/Trees/Houses) 100% preserved!
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_apply_cfg_buf(b"depth_shadow_off=1\n")  # Wave W5.6: opt-in to test Wave R1 B1 hysteresis!
        c = make_cpu(); c.sp = 0x180000

        # 30a: Core Wave J getters + cam cut + fish/npc secondary throttles + attach_model_static
        assert lib.acnh_perf_cpu_gov_level() == 0
        assert not lib.acnh_perf_dense_island_active()
        assert not lib.acnh_perf_is_cam_cut_cooldown()
        assert lib.acnh_perf_get_frame_count32() == 0

        # Warm up into dense Island at gov=0 (draws=950, dt=20ms -> dense_draws_latched=True, gov=0)
        f_j = 0
        for _ in range(18):
            f_j += 1; lib.acnh_perf_on_frame_end(f_j, 950, 20_000_000)
        assert lib.acnh_perf_get_frame_count32() == f_j
        assert lib.acnh_perf_dense_island_active(), "dense_island_active must be True on dense_draws_latched!"
        assert lib.acnh_perf_cpu_gov_level() == 0

        # Set live camera eye=(0,20,50) looking at (0,0,0), nz = 50 - z
        lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0,
                                         1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        assert not lib.acnh_perf_is_cam_cut_cooldown()
        efm_slot = 0x81000; efm_obj = 0x82000
        wr64(mem, 0x0000f018, efm_slot); wr64(mem, efm_slot, efm_obj); wr64(mem, efm_obj + 0x1da0, 0)

        # At gov=0 (< 2), BOTH distant fish and onscreen NPC secondary MUST return False!
        for _ in range(6):
            f_j += 1; lib.acnh_perf_on_frame_end(f_j, 950, 20_000_000)
            assert not lib.acnh_perf_should_throttle_distant_fish(mem_ptr, 0x10000, 50.0, 0.0)
            assert not lib.acnh_perf_should_throttle_onscreen_npc_secondary(0x20000, 3)

        # Ramp governor to gov >= 2 (dt=38ms -> 2-step attack 0->2 in 12 frames!)
        for _ in range(16):
            f_j += 1; lib.acnh_perf_on_frame_end(f_j, 950, 38_000_000)
        assert lib.acnh_perf_cpu_gov_level() >= 2, f"Expected gov>=2, got {lib.acnh_perf_cpu_gov_level()}"
        assert lib.acnh_perf_dense_island_active()

        # Distant fish (dist_at=35 > 30) & behind-cam fish (z=65 -> nz=-15 < -12) -> exact 10 Hz (6 skips / 9 frames)!
        # Close on-screen fish (0, 0 -> dist=0, nz=50) -> 0 skips / 9 frames!
        fish_a = 0x40000; fish_b = 0x40040  # (va>>6) differs by 1 -> staggered!
        far_sk_a = far_sk_b = off_sk = close_sk = 0
        both_run_frames = 0
        for _ in range(9):
            f_j += 1; lib.acnh_perf_on_frame_end(f_j, 950, 38_000_000)
            sa = lib.acnh_perf_should_throttle_distant_fish(mem_ptr, fish_a, 35.0, 0.0)
            sb = lib.acnh_perf_should_throttle_distant_fish(mem_ptr, fish_b, 35.0, 0.0)
            so = lib.acnh_perf_should_throttle_distant_fish(mem_ptr, fish_a, 0.0, 65.0)  # nz=-15 behind-cam
            sc = lib.acnh_perf_should_throttle_distant_fish(mem_ptr, fish_a, 5.0, 0.0)   # close on-screen
            far_sk_a += int(sa); far_sk_b += int(sb); off_sk += int(so); close_sk += int(sc)
            if (not sa) and (not sb):
                both_run_frames += 1
        assert far_sk_a == 6 and far_sk_b == 6 and off_sk == 6, f"Expected 6/9 skips (10Hz), got {far_sk_a}/{far_sk_b}/{off_sk}"
        assert close_sk == 0, f"Close on-screen fish MUST NOT throttle, got {close_sk}"
        assert both_run_frames == 0, "Distinct fish actor_va phases must stagger across frames!"

        # Wave Q5 Arch A Rank 2: Distant fish unlocked in ev=1; camera-cut cooldown STILL shields!
        wr64(mem, efm_obj + 0x1da0, 1)
        ev_fish_sk = 0
        for _ in range(3):
            f_j += 1; lib.acnh_perf_on_frame_end(f_j, 950, 38_000_000)
            ev_fish_sk += int(lib.acnh_perf_should_throttle_distant_fish(mem_ptr, fish_a, 50.0, 0.0))
        assert ev_fish_sk == 2, f"Wave Q5 distant fish MUST unlock in ev=1 (expected 2/3 skips, got {ev_fish_sk})"
        wr64(mem, efm_obj + 0x1da0, 0)
        # Trigger >5u camera cut -> cam_cut_cooldown == 2!
        lib.acnh_perf_update_live_camera(30.0, 20.0, 50.0, 30.0, 0.0, 0.0,
                                         1,0,0,-30.0, 0,1,0,0, 0,0,1,-50.0)
        assert lib.acnh_perf_is_cam_cut_cooldown(), "is_cam_cut_cooldown must be True right after >5u camera cut!"
        assert not lib.acnh_perf_should_throttle_distant_fish(mem_ptr, fish_a, 100.0, 0.0), "cam_cut_cooldown must shield distant fish!"
        # Advance 2 frames -> cooldown decays 2 -> 1 -> 0!
        f_j += 1; lib.acnh_perf_on_frame_end(f_j, 950, 38_000_000)
        assert lib.acnh_perf_is_cam_cut_cooldown(), "cooldown should still be 1 after 1 frame"
        f_j += 1; lib.acnh_perf_on_frame_end(f_j, 950, 38_000_000)
        assert not lib.acnh_perf_is_cam_cut_cooldown(), "cooldown should clear after 2 frames!"

        # On-screen NPC secondary throttle: cadence < 2 never skips; cadence 2/3/5 stagger cleanly!
        npc_a = 0x50000; npc_b = 0x50040
        assert not lib.acnh_perf_should_throttle_onscreen_npc_secondary(npc_a, 0)
        assert not lib.acnh_perf_should_throttle_onscreen_npc_secondary(npc_a, 1)
        c2_sk = c3_sk_a = c3_sk_b = c5_sk = 0
        c3_both_run = 0
        for _ in range(30):
            f_j += 1; lib.acnh_perf_on_frame_end(f_j, 950, 38_000_000)
            c2_sk += int(lib.acnh_perf_should_throttle_onscreen_npc_secondary(npc_a, 2))
            sa = lib.acnh_perf_should_throttle_onscreen_npc_secondary(npc_a, 3)
            sb = lib.acnh_perf_should_throttle_onscreen_npc_secondary(npc_b, 3)
            c3_sk_a += int(sa); c3_sk_b += int(sb)
            if (not sa) and (not sb):
                c3_both_run += 1
            c5_sk += int(lib.acnh_perf_should_throttle_onscreen_npc_secondary(npc_a, 5))
        assert c2_sk == 15 and c3_sk_a == 20 and c3_sk_b == 20 and c5_sk == 24, f"NPC secondary cadences off: {c2_sk}/{c3_sk_a}/{c5_sk}"
        assert c3_both_run == 0, "NPC secondary cadence=3 must stagger across distinct actor_va!"

        # acnh_perf_mark_attach_model_static -> exact per-core slot shared with acnh_perf_last_msync_was_t1_static!
        lib.acnh_perf_test_set_core_id(0)
        lib.acnh_perf_mark_attach_model_static(0x77700)
        assert lib.acnh_perf_last_msync_was_t1_static(0x77700)
        assert not lib.acnh_perf_last_msync_was_t1_static(0x77740)
        lib.acnh_perf_test_set_core_id(1)
        assert not lib.acnh_perf_last_msync_was_t1_static(0x77700), "Per-core isolation broken on mark_attach_model_static!"
        lib.acnh_perf_mark_attach_model_static(0x88800)
        assert lib.acnh_perf_last_msync_was_t1_static(0x88800)
        lib.acnh_perf_test_set_core_id(0)
        assert lib.acnh_perf_last_msync_was_t1_static(0x77700)
        lib.acnh_perf_mark_attach_model_static(0)
        assert not lib.acnh_perf_last_msync_was_t1_static(0x77700)

        # 30b: J1-A Drain Hook in hle_perf_sound_mgr_calc (0x02055e70)
        sm_va = 0x10000; sm_arg1 = 0x1000
        db_before = lib.mock_get_doubutsugo_sync_calls()
        c.x[0] = sm_va; c.x[1] = sm_arg1; c.x[2] = 0x12345678
        lib.hle_perf_sound_mgr_calc(ctypes.byref(c))
        assert lib.mock_get_doubutsugo_sync_calls() == db_before + 1, "hle_perf_sound_mgr_calc did not call game_hot_hle_t14_sync_deferred_doubutsugo!"
        assert lib.mock_get_sound_mgr_last_x0() == sm_va, "hle_perf_sound_mgr_calc corrupted x0 across doubutsugo drain!"
        assert lib.mock_get_sound_mgr_last_x1() == sm_arg1, "hle_perf_sound_mgr_calc corrupted x1 across doubutsugo drain!"
        assert lib.mock_get_sound_mgr_last_x2() == 0x12345678, "hle_perf_sound_mgr_calc corrupted x2 across doubutsugo drain!"

        # 30c: J2-D.2 Native C 0x01044d00 pure_kind==1 3x4 TRS matrix build + 0-ULP ARM64 Unicorn parity!
        # Load real sead::Mathf::cSinCosTbl from main NSO (fallback to analytic LUT if NSO absent)
        sincos_va = 0x100000
        nso_path = ROOT / "build" / "title" / "content" / "exefs" / "main"
        real_nso_img = None
        if nso_path.exists():
            sys.path.insert(0, str(ROOT / "tools" / "recomp"))
            from nso import Nso
            nso_obj = Nso(str(nso_path))
            real_nso_img = bytearray(nso_obj.image)
            for off, rtype, sym, addend in nso_obj.relocs:
                if rtype == 1027:  # R_AARCH64_RELATIVE
                    struct.pack_into("<Q", real_nso_img, off, 0x01000000 + addend)
            tbl_nso_va = struct.unpack_from("<Q", real_nso_img, 0x042d1428 - 0x01000000)[0]
            tbl_bytes = bytes(real_nso_img[tbl_nso_va - 0x01000000 : tbl_nso_va - 0x01000000 + 4096])
            ctypes.memmove(mem_ptr + sincos_va, tbl_bytes, 4096)
        else:
            # Analytic sead::Mathf::cSinCosTbl fallback
            for idx_t in range(256):
                a0 = idx_t * (2.0 * math.pi / 256.0)
                a1 = (idx_t + 1) * (2.0 * math.pi / 256.0)
                s0, c0 = math.sin(a0), math.cos(a0)
                s1, c1 = math.sin(a1), math.cos(a1)
                struct.pack_into("<4f", mem, sincos_va + idx_t * 16, s0, s1 - s0, c0, c1 - c0)
        wr64(mem, 0x0000f020, sincos_va)  # ACNH_PERF_SINCOS_GOT_VA in standalone mode

        # Prepare Unicorn ARM64 oracle if main NSO & unicorn are available
        uc_oracle = None
        if real_nso_img is not None:
            try:
                from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_PROT_ALL
                from unicorn.arm64_const import (
                    UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X30,
                    UC_ARM64_REG_SP, UC_ARM64_REG_CPACR_EL1,
                )
                uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
                uc.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
                # Map NSO at 0x01000000 + stub/stack/scratch region at 0x06000000
                img_aligned = (len(real_nso_img) + 0xFFF) & ~0xFFF
                uc.mem_map(0x01000000, img_aligned, UC_PROT_ALL)
                uc.mem_write(0x01000000, bytes(real_nso_img))
                # Stub 0x02ab7c50 -> ret (we compare 48B matrix + 12B scale + dirty bit written by 0x01044d00!)
                uc.mem_write(0x02ab7c50, struct.pack("<I", 0xd65f03c0))
                uc.mem_map(0x06000000, 0x100000, UC_PROT_ALL)
                uc_oracle = (uc, UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X30, UC_ARM64_REG_SP)
            except ImportError:
                uc_oracle = None

        pure_vfns = [
            0x0102e580, 0x01025a10, 0x019f65f0, 0x01604e80,
            0x01059d80, 0x0187fce0, 0x01c5f400, 0x01c8a2f0, 0x018db430,
        ]
        test_vectors = [
            (0x00000000, 0x00000000, 0x00000000, -0.0,  0.0, -0.0, 1.0,  1.0,  1.0),
            (0x12345678, 0x9abcdef0, 0x456789ab, 12.5, -3.25, 44.75, 1.25, 0.75, 2.0),
            (0x80000000, 0x40000000, 0xc0000000, -100.5, 22.125, -8.5, 0.5, 1.5, 0.25),
            (0xffffffff, 0x00000001, 0x7fffffff, 0.0, -1.0, 3.1415926, 3.0, 2.5, 0.125),
        ]
        j_mc = 0x110000; j_xf = 0x111000; j_mdl = 0x112000; j_vt = 0x113000; j_act = 0x114000
        for vfn in pure_vfns:
            for (rx, ry, rz, px, py, pz, scx, scy, scz) in test_vectors:
                ctypes.memset(mem_ptr + j_mc, 0, 0x5000)
                wr64(mem, j_mc + 0x8a8, j_mdl)
                wr64(mem, j_xf + 0x00,  j_vt)
                wr64(mem, j_xf + 0x48,  j_act)
                wr32(mem, j_act + 0x248, 0)  # bit 4 == 0 (for 0x0187fce0 / 0x019f65f0)
                wr64(mem, j_vt + 0x188, vfn)
                wr64(mem, j_vt + 0x190, 0x010262f0)
                wrf32(mem, j_xf + 0x278, px); wrf32(mem, j_xf + 0x27c, py); wrf32(mem, j_xf + 0x280, pz)
                wrf32(mem, j_xf + 0x2a0, scx); wrf32(mem, j_xf + 0x2a4, scy); wrf32(mem, j_xf + 0x2a8, scz)
                wr32(mem, j_xf + 0x2b0, rx); wr32(mem, j_xf + 0x2b4, ry); wr32(mem, j_xf + 0x2b8, rz)
                wr32(mem, j_xf + 0x2bc, 0);  wr32(mem, j_xf + 0x2c0, 0);  wr32(mem, j_xf + 0x2c4, 0)
                wr32(mem, j_xf + 0x2e4, 0);  wr64(mem, j_xf + 0x2e8, 0);  wr32(mem, j_xf + 0x2f0, 0xFFFFFFFF)
                wr32(mem, j_xf + 0x300, 0)
                wr64(mem, j_mdl + 0x50, 0); wr64(mem, j_mdl + 0x58, 0)
                mem[j_mdl + 0x280] = 0

                orig_pre = lib.mock_get_msync_calls()
                cmtx_pre = lib.mock_get_calc_mtx_calls()
                lib.mock_clear_guest_calls()
                c.x[0] = j_mc; c.x[1] = j_xf
                lib.hle_perf_model_sync_transform(ctypes.byref(c))
                assert lib.mock_get_msync_calls() == orig_pre, f"J2-D.2 vfn={hex(vfn)} fell back to lifted orig(c)!"
                assert lib.mock_get_calc_mtx_calls() == cmtx_pre + 1, f"J2-D.2 vfn={hex(vfn)} did not call hle_game_02ab7c60!"
                assert lib.mock_get_guest_call_count() == 0, f"J2-D.2 vfn={hex(vfn)} made unexpected guest_call!"
                assert lib.mock_get_calc_mtx_last_x0() == j_mdl and lib.mock_get_calc_mtx_last_x1() == 7

                got_mtx_scale = bytes(mem[j_mdl + 0x238 : j_mdl + 0x274])
                if uc_oracle is not None:
                    uc, R_X0, R_X1, R_X30, R_SP = uc_oracle
                    # Mirror exact structs into Unicorn scratch space 0x06010000..0x06015000
                    u_mc = 0x06010000; u_xf = 0x06011000; u_mdl = 0x06012000; u_vt = 0x06013000; u_act = 0x06014000
                    uc.mem_write(u_mc, bytes(0x5000))
                    uc.mem_write(u_mc + 0x8a8, struct.pack("<Q", u_mdl))
                    uc.mem_write(u_xf + 0x00,  struct.pack("<Q", u_vt))
                    uc.mem_write(u_xf + 0x48,  struct.pack("<Q", u_act))
                    uc.mem_write(u_vt + 0x188, struct.pack("<Q", vfn))
                    uc.mem_write(u_vt + 0x190, struct.pack("<Q", 0x010262f0))
                    uc.mem_write(u_xf + 0x278, struct.pack("<3f", px, py, pz))
                    uc.mem_write(u_xf + 0x2a0, struct.pack("<3f", scx, scy, scz))
                    uc.mem_write(u_xf + 0x2b0, struct.pack("<6I", rx, ry, rz, 0, 0, 0))
                    uc.mem_write(u_xf + 0x2e4, struct.pack("<IQI", 0, 0, 0xFFFFFFFF))
                    uc.mem_write(u_xf + 0x300, struct.pack("<I", 0))
                    uc.reg_write(R_X0, u_mc)
                    uc.reg_write(R_X1, u_xf)
                    uc.reg_write(R_SP, 0x06080000)
                    uc.reg_write(R_X30, 0x06000000)
                    uc.emu_start(0x01044d00, 0x06000000, count=2000)
                    exp_mtx_scale = bytes(uc.mem_read(u_mdl + 0x238, 60))
                    assert got_mtx_scale == exp_mtx_scale, (
                        f"0-ULP mismatch for vfn={hex(vfn)} rot=({hex(rx)},{hex(ry)},{hex(rz)}):\n"
                        f"  got={got_mtx_scale.hex()}\n  exp={exp_mtx_scale.hex()}"
                    )

        # Secondary Euler [xf+0x2bc..0x2c4] != 0 MUST fall back cleanly to orig(c)!
        wr64(mem, j_vt + 0x188, 0x0102e580)
        wr32(mem, j_xf + 0x2bc, 0x10000000)
        orig_pre = lib.mock_get_msync_calls()
        c.x[0] = j_mc; c.x[1] = j_xf
        lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_msync_calls() == orig_pre + 1, "Nonzero secondary Euler must fall back to orig(c)!"
        # Clear test sincos GOT after 30c
        wr64(mem, 0x0000f020, 0)

        # 30d: J2-E.2b hle_perf_phive_cloth_calc at gov>=2 even when pressure < 0.45 / < 0.75 (e.g., Cemu 21ms!)
        lib.mock_reset()
        lib.mock_set_real_wiiu(False)  # Cemu gov thresholds: 17 / 19.5 / 22 ms; pressure still 0.0 at 21ms!
        lib.acnh_perf_init()
        f_pc = 0
        # 18 frames warmup/latch + 14 frames gov 0->1 + 14 frames gov 1->2 at 21.0ms (pressure == 0.0!)
        for _ in range(46):
            f_pc += 1; lib.acnh_perf_on_frame_end(f_pc, 950, 21_000_000)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.pressure < 0.05, f"Expected low pressure on Cemu 21ms, got {st.pressure}"
        assert lib.acnh_perf_cpu_gov_level() >= 2, f"Expected gov>=2 on Cemu 21ms, got {lib.acnh_perf_cpu_gov_level()}"
        lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0,
                                         1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        # Setup on-screen NPC cloth at dist=10u (MUST stay 30 Hz even at gov>=2!),
        # close moving Player cloth at dist=2u (30 Hz!), AND behind-camera off-cam cloth at z=75 (throttled at gov>=2!)
        cl_npc = 0x120000; mdl_npc = 0x121000
        cl_plr = 0x122000; mdl_plr = 0x123000
        cl_off = 0x124000; mdl_off = 0x125000
        ctypes.memset(mem_ptr + cl_npc, 0, 0x6000)
        wrf32(mem, mdl_npc + 0x244, 10.0); wrf32(mem, mdl_npc + 0x254, 0.0); wrf32(mem, mdl_npc + 0x264, 0.0)
        wrf32(mem, mdl_plr + 0x244, 2.0);  wrf32(mem, mdl_plr + 0x254, 0.0); wrf32(mem, mdl_plr + 0x264, 0.0)
        wrf32(mem, mdl_off + 0x244, 0.0);  wrf32(mem, mdl_off + 0x254, 0.0); wrf32(mem, mdl_off + 0x264, 75.0)
        # 4-frame cloth warmup
        for _ in range(5):
            f_pc += 1; lib.acnh_perf_on_frame_end(f_pc, 950, 21_000_000)
            for cl_v, md_v in ((cl_npc, mdl_npc), (cl_plr, mdl_plr), (cl_off, mdl_off)):
                c.x[0] = cl_v; c.x[1] = md_v; set_vf32(c, 0, 1.0/30.0)
                lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
        npc_runs = 0; npc_dt_sum = 0.0; plr_runs = 0; off_runs = 0
        for step_i in range(15):
            f_pc += 1; lib.acnh_perf_on_frame_end(f_pc, 950, 21_000_000)
            # Move camera by 1.2u/frame (0.8 <= 1.2 <= 5.0 -> rapid motion, no camera cut!)
            cx_cam = 1.2 * (step_i & 1)
            lib.acnh_perf_update_live_camera(cx_cam, 20.0, 50.0, cx_cam, 0.0, 0.0,
                                             1,0,0,-cx_cam, 0,1,0,0, 0,0,1,-50.0)
            wrf32(mem, mdl_plr + 0x244, cx_cam + 2.0)
            pre = lib.mock_get_pcloth_calls()
            c.x[0] = cl_npc; c.x[1] = mdl_npc; set_vf32(c, 0, 1.0/30.0)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
            if lib.mock_get_pcloth_calls() > pre:
                npc_runs += 1
                npc_dt_sum += lib.mock_get_pcloth_last_dt()
            pre = lib.mock_get_pcloth_calls()
            c.x[0] = cl_plr; c.x[1] = mdl_plr; set_vf32(c, 0, 1.0/30.0)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
            if lib.mock_get_pcloth_calls() > pre:
                plr_runs += 1
            pre = lib.mock_get_pcloth_calls()
            c.x[0] = cl_off; c.x[1] = mdl_off; set_vf32(c, 0, 1.0/30.0)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
            if lib.mock_get_pcloth_calls() > pre:
                off_runs += 1
        assert npc_runs == 15, f"On-screen NPC cloth MUST stay 30 Hz (15/15) even at gov>=2, got {npc_runs}"
        assert math.isclose(npc_dt_sum, 15.0/30.0, rel_tol=1e-4), f"J2-E.2b cloth dt conservation failed: {npc_dt_sum}"
        assert plr_runs == 15, f"J2-E.2b Player close-moving cloth MUST stay 30 Hz (15/15), got {plr_runs}"
        assert off_runs <= 3, f"Off-cam cloth (>45u) at gov>=2 must throttle cleanly (<=3/15), got {off_runs}"

        # 30e: P3.1 + Wave Q8 Cut B2 Flyover Core-0 draw-pressure shadow-clutter tier (draws_ema>=520 -> draw_gov=2, >=620 -> draw_gov=3)
        # Hard spr>=5.5f shield (Player/Villagers/Trees/Houses) 100% preserved, L2 eligible >=1350!
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        fr = 0x24000
        for off in range(0, 0x144, 4):
            wrf32(mem, fr + off, 0.0)
        wrf32(mem, fr + 0x00, 1.0); wrf32(mem, fr + 0x14, 1.0); wrf32(mem, fr + 0x28, 1.0); wrf32(mem, fr + 0xe4, 300.0)
        # 1) draws=560 (in [520, 620)), dt=20ms -> pressure=0.0, gov=0, prop_dense_latched=True, draws_ema=560 -> draw_gov=2!
        for f_p3 in range(1, 25):
            lib.acnh_perf_on_frame_end(f_p3, 560, 20_000_000)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.pressure < 0.05 and lib.acnh_perf_cpu_gov_level() == 0
        # Wave Q9 Cut R1-D1/D6: prop_dense_latched && cpu_governor locks eff_gov=3 (tiny shadow <=3.8f @ 6u, med <=5.5f @ 12u)!
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -6.0, 3.8), "D1/D6 eff_gov=3 must cull shadow <=3.8f @ 6u!"
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -5.0, 3.8), "D1/D6 eff_gov=3 must keep shadow <=3.8f @ 5u!"
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -12.0, 5.5), "D1/D6 eff_gov=3 must cull shadow <=5.5f @ 12u!"
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -11.0, 5.5), "D1/D6 eff_gov=3 must keep shadow <=5.5f @ 11u!"
        # Shadow texel cull uses eff_gov=2 (min_texels=10.0f for spr < 3.5f)!
        # casc_width=512, map_res=512 -> 1 texel = 1.0u; spr=2.0 -> proj_texels=4.0 < 10.0 -> CULLED!
        assert lib.acnh_perf_should_cull_shadow_texel(2.0, 512.0, 512.0, 0), "Cut B2 draw_gov=2 must raise texel cull to 10tx for spr<3.5!"
        # spr=4.0 (>= 3.5f, < 5.5f) -> proj_texels=8.0 >= 1.3 -> KEPT!
        assert not lib.acnh_perf_should_cull_shadow_texel(4.0, 512.0, 512.0, 0), "Cut B2 draw_gov=2 must NOT raise texel cull for spr>=3.5!"
        # Hard shield spr >= 5.5f (PlayerBody=5.827, FldUnit=7.071, Trees/Houses/Villagers=8.0) NEVER culled!
        for big_spr in (5.5, 5.827, 7.071, 8.0, 15.0):
            assert not lib.acnh_perf_should_cull_shadow_texel(big_spr, 2000.0, 512.0, 0), f"P3.1 violated texel >=5.5f shield for spr={big_spr}!"
        for big_spr in (5.6, 5.827, 7.071, 8.0, 15.0):
            assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -200.0, big_spr), f"P3.1 violated shadow >5.5f shield for spr={big_spr}!"
        # Visual Fix #3: prop_dense_latched uses eff_prop_gov=3 cam.at-relative (dist_at<=45 kept, dz>=45.5 culled) while >5.5f shielded!
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -95.0, 3.8)
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -95.5, 3.8)

        # 2) draws=680, dt=20ms -> eff_gov=3 & eff_prop_gov=3!
        for f_p3 in range(25, 65):
            lib.acnh_perf_on_frame_end(f_p3, 680, 20_000_000)
        assert lib.acnh_perf_cpu_gov_level() == 0
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, 0.0, 2.2), "D1/D6 eff_gov=3 must cull micro <=2.2f @ 0u!"
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -6.0, 3.8), "D1/D6 eff_gov=3 must cull tiny <=3.8f @ 6u!"
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -5.0, 3.8), "D1/D6 eff_gov=3 must keep tiny <=3.8f @ 5u!"
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -12.0, 5.5), "D1/D6 eff_gov=3 must cull med <=5.5f @ 12u!"
        # Texel cull at draw_gov=3: min_texels=15.0f for spr < 3.5f -> spr=3.4 @ 256/512 (0.5u/tx -> 13.6tx < 15.0) CULLED!
        assert lib.acnh_perf_should_cull_shadow_texel(3.4, 256.0, 512.0, 0), "Cut B2 draw_gov=3 must raise texel cull to 15tx for spr<3.5!"
        # Main color pass uses eff_prop_gov=3 cam.at-relative (dist_at<=45 kept, dz>=45.5 culled) AND >=5.5f hard shield STILL 100% intact!
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -95.0, 3.8)
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -95.5, 3.8)
        assert not lib.acnh_perf_should_cull_shadow_texel(5.5, 4096.0, 512.0, 0)
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -50.0, 5.827)  # Player @ cam.at shielded!
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -200.0, 8.0)   # Trees/Houses/Tents >7.5f shielded!

        # 3) perf_shadow_l2_island_eligible() unlocks opt-in L2 split-cascade shadow cache on Flyover (draws_ema>=1350, pressure=0, gov=0)!
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_apply_cfg_buf(b"shadow_zoff_comp=1\n")
        ds_va, casc_arr, vm_va, pm_va, cmd_va, wc_h78, v_sun = setup_b2_shadow_rig()
        c = make_cpu(); c.sp = 0x180000
        # 24 warmup+latch frames at draws=1600, dt=20ms (pressure=0.0, gov=0, dense_island=False, dense_draws=True, draws_ema=1600>=1350!)
        for f_sh in range(1, 25):
            b2_step_shadow(f_sh, 1600, 20_000_000, cam_x=0.3 * f_sh, cam_z=50.0, zoff=0.0)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.pressure < 0.05 and lib.acnh_perf_cpu_gov_level() == 0
        c1_sk_before = st.shadow_c1_skips
        # Walk slowly (0.3u/f <= 2.0u drift) for 6 frames -> L2 split-cascade MUST skip C1 cleanly!
        for f_sh in range(25, 31):
            b2_step_shadow(f_sh, 1600, 20_000_000, cam_x=0.3 * f_sh, cam_z=50.0, zoff=0.0)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.shadow_c1_skips > c1_sk_before, f"P3.1 L2 split-cascade must engage on Flyover (draws_ema>=1350, pres=0, gov=0)!"

        print("[PASS] Test 30: Wave J pack (7 strong hooks, J1-A doubutsugo drain, J2-D.2 0-ULP Unicorn-verified native 0x01044d00 across 9 vtables, J2-E.2b cloth gov>=2, P3.1 Flyover draw-pressure shadow tier + >=5.5f shield + L2 split-cascade)")

        # ---- Test 31: Wave K Plaza L3 vs L2-1C Catch-22 Deadlock Fix & Walking Drift Tuning (max_drift <= 3.0f) ----
        # 31a: Cemu Plaza scenario (draws=1400, dt=23ms -> pressure==0.0, gov==3):
        #      Previously line 2352 suppressed expand_c0 at streak>=6 while line 1915 required pressure>=0.55 -> DEADLOCK!
        #      With Wave K fix: L3 fires when gov>=2 even with pressure==0.0 (10 Hz cadence=3 at gov==3)!
        lib.mock_reset()
        lib.mock_set_real_wiiu(False)
        lib.acnh_perf_init()
        lib.acnh_perf_apply_cfg_buf(b"shadow_zoff_comp=1\nshadow_static_cache=1\n")
        ds_va, casc_arr, vm_va, pm_va, cmd_va, wc_h78, v_sun = setup_b2_shadow_rig()
        wr32(mem, ds_va + 0x238, 1)
        wr32(mem, ds_va + 0x370, 1)
        wr64(mem, ds_va + 0x558, 0)
        wr64(mem, ds_va + 0x550, 0)
        c = make_cpu(); c.sp = 0x180000

        def wk_1c_step(f, draws, cpu_ns, cam_x, cam_z, zoff, diag=100.0):
            lib.acnh_perf_on_frame_end(f, draws, cpu_ns)
            lib.acnh_perf_update_live_camera(
                cam_x, 20.0, cam_z, cam_x, 0.0, cam_z - 50.0,
                1.0, 0.0, 0.0, -cam_x,
                0.0, 1.0, 0.0, 0.0,
                0.0, 0.0, 1.0, -cam_z,
            )
            wrf32(mem, wc_h78 + 0x38, zoff)
            wrf32(mem, wc_h78 + 0x3c, 1.0)
            wrf32(mem, vm_va + 0x00, 1.0); wrf32(mem, vm_va + 0x0c, -cam_x)
            wrf32(mem, vm_va + 0x14, 1.0)
            wrf32(mem, vm_va + 0x28, 1.0); wrf32(mem, vm_va + 0x2c, -cam_z)
            wrf32(mem, pm_va + 0x00, 1.0); wrf32(mem, pm_va + 0x0c, 1.0)
            wrf32(mem, casc_arr + 0x124, diag)
            for k, val in enumerate(v_sun):
                wrf32(mem, casc_arr + 0x150 + k * 4, val)
            c.x[0] = ds_va; c.x[1] = vm_va; c.x[2] = pm_va
            lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
            skip_win = lib.acnh_perf_is_shadow_skipped()
            c.x[0] = casc_arr; c.x[1] = casc_arr + 0x320; c.x[2] = 2; c.x[30] = 0x02aa4928
            lib.acnh_perf_gate_shadow_crop(ctypes.byref(c))
            if rd64(mem, ds_va + 0x558) == 0:
                wr64(mem, ds_va + 0x558, 0x90000)
                wr64(mem, ds_va + 0x550, ds_va + 0x560)
            draw_pre = lib.mock_get_shadow_calls()
            c.x[0] = ds_va; c.x[1] = cmd_va; c.x[30] = 0x02b264e8
            lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
            draw_ran = lib.mock_get_shadow_calls() > draw_pre
            c.x[0] = ds_va; c.x[1] = 1; c.x[30] = 0x02b26dec
            lib.acnh_perf_gate_depth_shadow_release(ctypes.byref(c))
            return draw_ran, skip_win

        # Latch dense_island + push Cemu gov -> 3 at 23ms (pressure remains ~0.0!)
        for f_k in range(1, 70):
            wk_1c_step(f_k, 1400, 23_000_000, 0.0, 50.0, 0.0)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.pressure < 0.05, f"31a expected pressure~0 on Cemu 23ms, got {st.pressure}"
        assert lib.acnh_perf_cpu_gov_level() == 3, f"31a expected gov==3, got {lib.acnh_perf_cpu_gov_level()}"
        l3_skips_31a = 0
        for f_k in range(70, 82):
            dr, sw = wk_1c_step(f_k, 1400, 23_000_000, 0.0, 50.0, 0.0)
            if not dr:
                assert sw
                l3_skips_31a += 1
        assert l3_skips_31a >= 7, f"31a Plaza L3 MUST fire at gov==3 even with pressure==0.0! got skips={l3_skips_31a}/12"

        # 31b: When L3 is NOT eligible (e.g. shadow_static_cache=0 OR draws_ema>=1350 with gov=0/pres=0 on real Wii U),
        #      expand_c0 MUST NOT be suppressed even at shd_strict_static_streak >= 6 -> L2-1C still fires!
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_apply_cfg_buf(b"shadow_zoff_comp=1\nshadow_static_cache=0\n")
        ds_va, casc_arr, vm_va, pm_va, cmd_va, wc_h78, v_sun = setup_b2_shadow_rig()
        wr32(mem, ds_va + 0x238, 1); wr32(mem, ds_va + 0x370, 1)
        wr64(mem, ds_va + 0x558, 0); wr64(mem, ds_va + 0x550, 0)
        for f_k in range(1, 25):
            wk_1c_step(f_k, 1500, 20_000_000, 0.0, 50.0, 0.0)  # strictly static streak >= 6, L3 disabled!
        l2_skips_31b = 0
        for f_k in range(25, 35):
            dr, sw = wk_1c_step(f_k, 1500, 20_000_000, 0.0, 50.0, 0.0)
            if not dr:
                l2_skips_31b += 1
        assert l2_skips_31b >= 4, f"31b L2-1C MUST NOT deadlock when L3 ineligible at static streak>=6! skips={l2_skips_31b}/10"

        # 31c: L2-1C walking max_drift raised from min(0.03*diag, 2.0) -> min(0.04*diag, 3.0):
        #      (Keep single-frame step < shadow_cut_threshold=2.5u so camera_cut is NOT tripped!)
        #      1) diag=100.0 -> max_drift=3.0 (old cap was 2.0): drift=2.3u (>2.0, <=3.0) MUST stay cached!
        f_cur = 35
        dr_a, _ = wk_1c_step(f_cur, 1500, 20_000_000, 0.0, 50.0, 0.0, diag=100.0)
        if not dr_a:
            f_cur += 1
            dr_a, _ = wk_1c_step(f_cur, 1500, 20_000_000, 0.0, 50.0, 0.0, diag=100.0)
        assert dr_a, "31c expected FULL anchor frame"
        assert math.isclose(lib.mock_get_shdcrop_last_diag(), 115.0, rel_tol=1e-5), "31c expected +15% expand_c0!"
        f_cur += 1
        dr_b, sw_b = wk_1c_step(f_cur, 1500, 20_000_000, 2.3, 50.0, 0.0, diag=100.0)
        assert (not dr_b) and sw_b, f"31c diag=100 drift=2.3u (>2.0 old cap, <=3.0 new cap) must stay cached! got dr={dr_b} sw={sw_b}"
        #      2) diag=60.0 -> max_drift=2.4 (old 0.03*60=1.8): drift=2.2u stays cached, drift=2.45u (>2.4, <2.5 cut) invalidates!
        f_cur += 1
        dr_c, _ = wk_1c_step(f_cur, 1500, 20_000_000, 2.3, 50.0, 0.0, diag=60.0)
        assert dr_c
        f_cur += 1
        dr_d, sw_d = wk_1c_step(f_cur, 1500, 20_000_000, 4.5, 50.0, 0.0, diag=60.0)  # drift=2.2u <= 2.4u
        assert (not dr_d) and sw_d, f"31c diag=60 drift=2.2u (<=2.4u) must stay cached! got dr={dr_d} sw={sw_d}"
        f_cur += 1
        dr_e, _ = wk_1c_step(f_cur, 1500, 20_000_000, 4.5, 50.0, 0.0, diag=60.0)
        assert dr_e
        f_cur += 1
        dr_f, sw_f = wk_1c_step(f_cur, 1500, 20_000_000, 6.95, 50.0, 0.0, diag=60.0)  # drift=2.45u > 2.4u (<2.5 cut!)
        assert dr_f and (not sw_f), f"31c diag=60 drift=2.45u (>2.4u) must invalidate to FULL! got dr={dr_f} sw={sw_f}"
        print("[PASS] Test 31: Wave K Plaza L3 vs L2-1C Catch-22 deadlock fix (gov>=2 L3, !l3_eligible expand_c0, max_drift=min(0.04*diag,3.0))")

        # ---- Test 32: Wave L pack (L5 + WL-P23-2a + WL-P23-2b + WL-P23-2c/2d) ----
        # 32a (L5): Dialogue alternating-frame (816 <-> 252) Phase-2 draw-gate chatter fix
        #           via perf_effective_draws() + 15-frame <300 debounce streak, AND default-ON
        #           gate_panorama_env=true with tight 1e-4f exact-input tolerance + cfg rollback.
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_apply_cfg_buf(b"depth_shadow_off=1\n")  # Wave W5.6: opt-in to test Wave R1 B1 hysteresis!
        c = make_cpu(); c.sp = 0x180000
        # Warm up at draws=816 so draws_ema ~ 816 and warmup_remaining == 0
        f_l = 0
        for _ in range(35):
            f_l += 1; lib.acnh_perf_on_frame_end(f_l, 816, 36_000_000)

        # Prime PanoramaEnv (default-ON!) + EnvPalette + SoundAtten + SkyEnvCtrl + WeatherClear + PutItemPriority
        pan_dst = 0x60000; pan_a = 0x61000; pan_b = 0x62000
        pal_obj = 0x63000; snd_obj = 0x64000; sky_obj = 0x65000
        wth_obj = 0x66000; pit_obj = 0x67000
        # First call seeds PanoramaEnv cache (top-level LR=0x016840b0, t = 0.50000f)
        pre_pan = lib.mock_get_pan_env_calls()
        c.x[0] = pan_dst; c.x[1] = pan_a; c.x[2] = pan_b; c.x[30] = 0x016840b0; set_vf32(c, 0, 0.50000)
        lib.acnh_perf_gate_panorama_env(ctypes.byref(c))
        assert lib.mock_get_pan_env_calls() == pre_pan + 1, "L5 panorama_env first call must run"
        # Same frame / tiny delta 5e-5 < 1e-4 -> CACHED (0 calls)!
        c.x[0] = pan_dst; c.x[1] = pan_a; c.x[2] = pan_b; c.x[30] = 0x016840b0; set_vf32(c, 0, 0.50005)
        lib.acnh_perf_gate_panorama_env(ctypes.byref(c))
        assert lib.mock_get_pan_env_calls() == pre_pan + 1, "L5 panorama_env default-ON must cache |dt|<1e-4!"
        # Delta >= 1e-4 (0.50020) -> REFRESHES!
        c.x[0] = pan_dst; c.x[1] = pan_a; c.x[2] = pan_b; c.x[30] = 0x016840b0; set_vf32(c, 0, 0.50020)
        lib.acnh_perf_gate_panorama_env(ctypes.byref(c))
        assert lib.mock_get_pan_env_calls() == pre_pan + 2, "L5 panorama_env must refresh when |dt|>=1e-4!"
        # Src pointer change with identical t -> REFRESHES!
        c.x[0] = pan_dst; c.x[1] = pan_a + 0x10; c.x[2] = pan_b; c.x[30] = 0x016840b0; set_vf32(c, 0, 0.50020)
        lib.acnh_perf_gate_panorama_env(ctypes.byref(c))
        assert lib.mock_get_pan_env_calls() == pre_pan + 3, "L5 panorama_env must refresh on srcA change!"
        # Re-seed canonical (pan_dst, pan_a, pan_b, 0.5) + prime first-seen gates (opt-in sound_atten=1 to test L5 non-chatter)
        lib.acnh_perf_apply_cfg_buf(b"gate_sound_atten=1\n")
        c.x[0] = pan_dst; c.x[1] = pan_a; c.x[2] = pan_b; c.x[30] = 0x016840b0; set_vf32(c, 0, 0.5)
        lib.acnh_perf_gate_panorama_env(ctypes.byref(c))
        c.x[0] = snd_obj; c.x[1] = 0; lib.acnh_perf_gate_sound_atten(ctypes.byref(c))

        # Alternate 816 <-> 252 draws for 16 frames (Timmy/Tommy dialogue shadow-skip pattern!)
        # Phase-2 gates MUST stay ON during ALL 252-draw frames (0 chatter)!
        pan_runs_252 = pal_runs_252 = snd_runs_252 = sky_runs_252 = wth_runs_252 = pit_runs_252 = 0
        for step in range(16):
            draws_step = 816 if (step % 2 == 0) else 252
            f_l += 1; lib.acnh_perf_on_frame_end(f_l, draws_step, 36_000_000)
            p_pan = lib.mock_get_pan_env_calls()
            c.x[0] = pan_dst; c.x[1] = pan_a; c.x[2] = pan_b; c.x[30] = 0x016840b0; set_vf32(c, 0, 0.5)
            lib.acnh_perf_gate_panorama_env(ctypes.byref(c))
            p_pal = lib.mock_get_envpal_calls()
            c.x[0] = pal_obj; lib.acnh_perf_gate_env_palette(ctypes.byref(c))
            p_snd = lib.mock_get_sound_calls()
            c.x[0] = snd_obj; c.x[1] = 0; lib.acnh_perf_gate_sound_atten(ctypes.byref(c))
            p_sky = lib.mock_get_skyenv_calls()
            c.x[0] = sky_obj; lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c))
            p_wth = lib.mock_get_weather_calls()
            c.x[0] = wth_obj; lib.acnh_perf_gate_weather_clear(ctypes.byref(c))
            p_pit = lib.mock_get_putitem_calls()
            c.x[0] = pit_obj; lib.acnh_perf_gate_putitem_priority(ctypes.byref(c))
            if draws_step == 252:
                pan_runs_252 += lib.mock_get_pan_env_calls() - p_pan
                pal_runs_252 += lib.mock_get_envpal_calls() - p_pal
                snd_runs_252 += lib.mock_get_sound_calls() - p_snd
                sky_runs_252 += lib.mock_get_skyenv_calls() - p_sky
                wth_runs_252 += lib.mock_get_weather_calls() - p_wth
                pit_runs_252 += lib.mock_get_putitem_calls() - p_pit
        assert pan_runs_252 <= 1, f"L5 panorama_env chattered on 252-draw dialogue frames ({pan_runs_252}/8)!"
        assert pal_runs_252 < 8,  f"L5 env_palette chattered on 252-draw dialogue frames ({pal_runs_252}/8)!"
        assert snd_runs_252 < 8,  f"L5 sound_atten chattered on 252-draw dialogue frames ({snd_runs_252}/8)!"
        assert sky_runs_252 < 8,  f"L5 sky_env_ctrl chattered on 252-draw dialogue frames ({sky_runs_252}/8)!"
        assert wth_runs_252 < 8,  f"L5 weather_clear chattered on 252-draw dialogue frames ({wth_runs_252}/8)!"
        assert pit_runs_252 < 8,  f"L5 putitem_priority chattered on 252-draw dialogue frames ({pit_runs_252}/8)!"

        # True 2D menu exit: 15 consecutive draws=120 (< 300) frames MUST disable Phase-2 gates immediately!
        for _ in range(15):
            f_l += 1; lib.acnh_perf_on_frame_end(f_l, 120, 16_000_000)
        p_pan = lib.mock_get_pan_env_calls()
        p_pal = lib.mock_get_envpal_calls()
        p_snd = lib.mock_get_sound_calls()
        for _ in range(4):
            f_l += 1; lib.acnh_perf_on_frame_end(f_l, 120, 16_000_000)
            c.x[0] = pan_dst; c.x[1] = pan_a; c.x[2] = pan_b; c.x[30] = 0x016840b0; set_vf32(c, 0, 0.5)
            lib.acnh_perf_gate_panorama_env(ctypes.byref(c))
            c.x[0] = pal_obj; lib.acnh_perf_gate_env_palette(ctypes.byref(c))
            c.x[0] = snd_obj; c.x[1] = 0; lib.acnh_perf_gate_sound_atten(ctypes.byref(c))
        assert lib.mock_get_pan_env_calls() - p_pan == 4, "L5 2D menu exit (>=15 low frames) must disable panorama_env gate!"
        assert lib.mock_get_envpal_calls() - p_pal == 4,  "L5 2D menu exit (>=15 low frames) must disable env_palette gate!"
        assert lib.mock_get_sound_calls() - p_snd == 4,   "L5 2D menu exit (>=15 low frames) must disable sound_atten gate!"

        # Config rollback: gate_panorama_env=0 disables panorama_env caching even on dense 816-draw frames
        for _ in range(10):
            f_l += 1; lib.acnh_perf_on_frame_end(f_l, 816, 36_000_000)
        lib.acnh_perf_apply_cfg_buf(b"gate_panorama_env=0\n")
        p_pan = lib.mock_get_pan_env_calls()
        for _ in range(3):
            c.x[0] = pan_dst; c.x[1] = pan_a; c.x[2] = pan_b; c.x[30] = 0x016840b0; set_vf32(c, 0, 0.5)
            lib.acnh_perf_gate_panorama_env(ctypes.byref(c))
        assert lib.mock_get_pan_env_calls() - p_pan == 3, "L5 gate_panorama_env=0 rollback failed!"

        # 32b (WL-P23-2a): Moving off-screen Villager msync skip (lockstepped with villager_as_conserved_dt)
        #                  + s_last_msync_t1_static_mc set on ALL Tier-2 skips!
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        c = make_cpu(); c.sp = 0x180000
        f_l = 0
        for _ in range(25):
            f_l += 1; lib.acnh_perf_on_frame_end(f_l, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0,
                                         1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        efm_slot = 0x81000; efm_obj = 0x82000
        wr64(mem, 0x0000f018, efm_slot); wr64(mem, efm_slot, efm_obj); wr64(mem, efm_obj + 0x1da0, 0)

        def setup_villager_msync(base, pid, dist_x, mc_flags):
            mc   = base + 0x0000
            xf   = base + 0x1000
            mdl  = base + 0x2000
            act  = base + 0x3000
            vt   = base + 0x3800
            ctypes.memset(mem_ptr + base, 0, 0x4000)
            wr64(mem, mc + 0x48,  act)
            wr64(mem, mc + 0x8a8, mdl)
            wr32(mem, mc + 0x8f8, mc_flags)
            wr64(mem, xf + 0x00,  vt)
            wr64(mem, xf + 0x48,  act)
            wr64(mem, vt + 0x188, 0x0102e580)
            wr64(mem, vt + 0x190, 0x010262f0)
            wrf32(mem, xf + 0x278, dist_x); wrf32(mem, xf + 0x27c, 0.0); wrf32(mem, xf + 0x280, 0.0)
            wrf32(mem, xf + 0x2a0, 1.0); wrf32(mem, xf + 0x2a4, 1.0); wrf32(mem, xf + 0x2a8, 1.0)
            wr32(mem, xf + 0x2f0, 0xFFFFFFFF)
            wrf32(mem, mdl + 0x244, dist_x); wrf32(mem, mdl + 0x254, 0.0); wrf32(mem, mdl + 0x264, 0.0)
            wr64(mem, act + 0x00, 0x040d58a0 if pid != 1 else 0x040e3578)
            wr64(mem, act + 0x60, mc)
            wr64(mem, act + 0x68, xf)
            wr32(mem, act + 0x150, 1)
            wr32(mem, act + 0x15c, pid)
            return mc, xf, mdl, act

        # 1) Moving off-screen Villager (pid=6, mc_flags=0) at dist=22u (cadence 3) & dist=35u (cadence 5):
        #    MUST lockstep 100% with acnh_perf_villager_as_conserved_dt AND set last_msync_was_t1_static(mc)!
        for base_v, dist_v, exp_skips, label_v in (
            (0x130000, 22.0, 10, "mid_22u_cad3"),
            (0x134000, 35.0, 12, "far_35u_cad5"),
        ):
            mc_v, xf_v, mdl_v, act_v = setup_villager_msync(base_v, 6, dist_v, 0x0)
            # Warm up msync per-model entry (>= 8 frames since first_frame)
            f_l += 1; lib.acnh_perf_on_frame_end(f_l, 950, 38_000_000)
            c.x[0] = mc_v; c.x[1] = xf_v
            lib.hle_perf_model_sync_transform(ctypes.byref(c))
            for _ in range(8):
                f_l += 1; lib.acnh_perf_on_frame_end(f_l, 950, 38_000_000)
            msync_sk = 0
            dt_out = ctypes.c_float(0.0)
            for k in range(15):
                f_l += 1; lib.acnh_perf_on_frame_end(f_l, 950, 38_000_000)
                # Mutate xf position each frame (NOT mdl+0x244 — msync owns mdl!) so Tier-1 static cache misses!
                pos_x = dist_v + 0.01 * (k + 1)
                wrf32(mem, xf_v + 0x278, pos_x)
                as_skipped = lib.acnh_perf_villager_as_conserved_dt(mem_ptr, act_v, 0x0, 1.0/30.0, ctypes.byref(dt_out))
                pre_orig = lib.mock_get_msync_calls()
                pre_cmtx = lib.mock_get_calc_mtx_calls()
                c.x[0] = mc_v; c.x[1] = xf_v
                lib.hle_perf_model_sync_transform(ctypes.byref(c))
                m_skipped = (lib.mock_get_msync_calls() == pre_orig and lib.mock_get_calc_mtx_calls() == pre_cmtx)
                assert m_skipped == as_skipped, (
                    f"WL-P23-2a {label_v} frame {k}: msync skip ({m_skipped}) != villager AS skip ({as_skipped})!"
                )
                assert lib.acnh_perf_last_msync_was_t1_static(mc_v) == m_skipped, (
                    f"WL-P23-2a {label_v} frame {k}: last_msync_was_t1_static must match skip={m_skipped}!"
                )
                msync_sk += int(m_skipped)
            assert msync_sk == exp_skips, f"WL-P23-2a {label_v}: expected {exp_skips}/15 skips, got {msync_sk}"

        # 2) Shields on moving off-screen Villager msync skip:
        #    Player (pid=1), visible (0x200), shadow-visible (0x400), close (15u <= 16u), EventFlow cutscene -> 0 skips!
        for sh_pid, sh_dist, sh_flags, sh_cut, sh_name in [
            (1, 35.0, 0x0,   0, "player_pid1"),
            (6, 35.0, 0x200, 0, "main_visible"),
            (6, 35.0, 0x400, 0, "shadow_visible"),
            (6, 15.0, 0x0,   0, "close_15u"),
            (6, 35.0, 0x0,   1, "event_cutscene"),
        ]:
            mc_s, xf_s, mdl_s, act_s = setup_villager_msync(0x138000, sh_pid, sh_dist, sh_flags)
            wr64(mem, efm_obj + 0x1da0, sh_cut)
            # Warm up per-model entry (>= 8 frames) so shield is truly exercised!
            f_l += 1; lib.acnh_perf_on_frame_end(f_l, 950, 38_000_000)
            c.x[0] = mc_s; c.x[1] = xf_s
            lib.hle_perf_model_sync_transform(ctypes.byref(c))
            for _ in range(8):
                f_l += 1; lib.acnh_perf_on_frame_end(f_l, 950, 38_000_000)
            for k in range(6):
                f_l += 1; lib.acnh_perf_on_frame_end(f_l, 950, 38_000_000)
                wrf32(mem, xf_s + 0x278, sh_dist + 0.05 * (k + 1))
                pre_orig = lib.mock_get_msync_calls()
                pre_cmtx = lib.mock_get_calc_mtx_calls()
                c.x[0] = mc_s; c.x[1] = xf_s
                lib.hle_perf_model_sync_transform(ctypes.byref(c))
                ran = (lib.mock_get_msync_calls() > pre_orig or lib.mock_get_calc_mtx_calls() > pre_cmtx)
                assert ran, f"WL-P23-2a shield '{sh_name}' MUST NOT skip msync!"
        wr64(mem, efm_obj + 0x1da0, 0)

        # 3) Non-villager Tier-2 animated off-screen model skip MUST ALSO set last_msync_was_t1_static(mc)==True!
        lib.mock_enable_model_sync_t2(True)
        mc_t2, xf_t2, mdl_t2, act_t2 = setup_villager_msync(0x13C000, 99, 0.0, 0x0)
        # Put behind camera (z=70 -> nz = 50-70 = -20 < -12, dist_at=70 > 18) with active skeleton anim so Tier-1 won't skip!
        skl_a = 0x13F800
        wr64(mem, mdl_t2 + 0x50, skl_a)
        wr32(mem, skl_a + 0x10, 1)  # anim_idle == False -> skips Tier-1, hits Tier-2!
        wrf32(mem, xf_t2 + 0x280, 70.0); wrf32(mem, mdl_t2 + 0x264, 70.0)
        # Prime Tier-1 cache once & advance >= 8 frames so warmed == True!
        f_l += 1; lib.acnh_perf_on_frame_end(f_l, 950, 38_000_000)
        c.x[0] = mc_t2; c.x[1] = xf_t2
        lib.hle_perf_model_sync_transform(ctypes.byref(c))
        for _ in range(8):
            f_l += 1; lib.acnh_perf_on_frame_end(f_l, 950, 38_000_000)
        t2_skip_seen = False
        for k in range(8):
            f_l += 1; lib.acnh_perf_on_frame_end(f_l, 950, 38_000_000)
            pre_orig = lib.mock_get_msync_calls()
            pre_cmtx = lib.mock_get_calc_mtx_calls()
            c.x[0] = mc_t2; c.x[1] = xf_t2
            lib.hle_perf_model_sync_transform(ctypes.byref(c))
            if lib.mock_get_msync_calls() == pre_orig and lib.mock_get_calc_mtx_calls() == pre_cmtx:
                assert lib.acnh_perf_last_msync_was_t1_static(mc_t2), (
                    "WL-P23-2a Tier-2 msync skip MUST set s_last_msync_t1_static_mc so 0x02ab7f90 is skipped!"
                )
                t2_skip_seen = True
                break
        assert t2_skip_seen, "Expected at least one Tier-2 msync skip for behind-camera animated prop!"

        # 32c (WL-P23-2b): Strictly off-screen PhiveCloth pause + acnh_perf_will_skip_phive_cloth + frustum-entry flush!
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        c = make_cpu(); c.sp = 0x180000
        f_cl = 0
        for _ in range(25):
            f_cl += 1; lib.acnh_perf_on_frame_end(f_cl, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0,
                                         1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        wr64(mem, 0x0000f018, efm_slot); wr64(mem, efm_slot, efm_obj); wr64(mem, efm_obj + 0x1da0, 0)

        cl_off = 0x140000; mc_cl = 0x141000; mdl_cl = 0x142000; act_cl = 0x143000
        ctypes.memset(mem_ptr + cl_off, 0, 0x4000)
        wr64(mem, mc_cl + 0x48,  act_cl)
        wr64(mem, mc_cl + 0x8a8, mdl_cl)
        wr32(mem, mc_cl + 0x8f8, 0x200)  # start visible for 4-frame cloth warmup
        wr32(mem, act_cl + 0x15c, 6)     # Villager
        wrf32(mem, mdl_cl + 0x244, 25.0); wrf32(mem, mdl_cl + 0x254, 0.0); wrf32(mem, mdl_cl + 0x264, 0.0)

        # Warm up cloth slot (4 frames)
        for _ in range(5):
            f_cl += 1; lib.acnh_perf_on_frame_end(f_cl, 950, 38_000_000)
            lib.acnh_perf_set_phive_cloth_mc_hint(mc_cl)
            c.x[0] = cl_off; c.x[1] = mdl_cl; set_vf32(c, 0, 1.0/30.0)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
            lib.acnh_perf_set_phive_cloth_mc_hint(0)

        # Now move cloth strictly off-screen (mc_flags=0, dist=25u > 20u):
        # 1) acnh_perf_will_skip_phive_cloth returns True and is READ-ONLY (5 calls don't mutate skips!)
        wr32(mem, mc_cl + 0x8f8, 0x0)
        f_cl += 1; lib.acnh_perf_on_frame_end(f_cl, 950, 38_000_000)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        sk_before_ro = st.phive_cloth_skips
        for _ in range(5):
            assert lib.acnh_perf_will_skip_phive_cloth(mem_ptr, cl_off, mc_cl), (
                "WL-P23-2b will_skip_phive_cloth must predict True for strictly off-screen dist=25u cloth!"
            )
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.phive_cloth_skips == sk_before_ro, "will_skip_phive_cloth MUST be strictly read-only!"

        # 2) Across 12 consecutive off-screen frames: 100% paused (0 orig calls!)
        pre_cl = lib.mock_get_pcloth_calls()
        for _ in range(12):
            f_cl += 1; lib.acnh_perf_on_frame_end(f_cl, 950, 38_000_000)
            assert lib.acnh_perf_will_skip_phive_cloth(mem_ptr, cl_off, mc_cl)
            lib.acnh_perf_set_phive_cloth_mc_hint(mc_cl)
            c.x[0] = cl_off; c.x[1] = mdl_cl; set_vf32(c, 0, 1.0/30.0)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
            lib.acnh_perf_set_phive_cloth_mc_hint(0)
        assert lib.mock_get_pcloth_calls() == pre_cl, (
            f"WL-P23-2b off-screen dist=25u cloth must pause 100%, ran {lib.mock_get_pcloth_calls() - pre_cl}x!"
        )

        # 3) Instant frustum-entry wake (mc_flags=0x200) -> will_skip==False, runs IMMEDIATELY with single-frame dt == 1/30s (no 25x Verlet dt^2 collapse)!
        wr32(mem, mc_cl + 0x8f8, 0x200)
        f_cl += 1; lib.acnh_perf_on_frame_end(f_cl, 950, 38_000_000)
        assert not lib.acnh_perf_will_skip_phive_cloth(mem_ptr, cl_off, mc_cl), (
            "WL-P23-2b will_skip_phive_cloth must predict False immediately on frustum entry!"
        )
        lib.acnh_perf_set_phive_cloth_mc_hint(mc_cl)
        c.x[0] = cl_off; c.x[1] = mdl_cl; set_vf32(c, 0, 1.0/30.0)
        lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
        lib.acnh_perf_set_phive_cloth_mc_hint(0)
        assert lib.mock_get_pcloth_calls() == pre_cl + 1, "WL-P23-2b off-screen cloth MUST wake immediately on frustum entry!"
        assert math.isclose(lib.mock_get_pcloth_last_dt(), 1.0/30.0, rel_tol=1e-4), (
            f"WL-P23-2b frustum-entry wake dt must be single-frame 1/30s (no Verlet collapse), got {lib.mock_get_pcloth_last_dt()}"
        )

        # 4) Shields: Player (pid=1) cloth NEVER pauses off-screen; cutscene NEVER pauses; shadow-visible (0x400) NEVER pauses!
        wr32(mem, mc_cl + 0x8f8, 0x0)
        wr32(mem, act_cl + 0x15c, 1)  # Player
        pl_off_runs = 0
        for _ in range(12):
            f_cl += 1; lib.acnh_perf_on_frame_end(f_cl, 950, 38_000_000)
            pre_p = lib.mock_get_pcloth_calls()
            lib.acnh_perf_set_phive_cloth_mc_hint(mc_cl)
            c.x[0] = cl_off; c.x[1] = mdl_cl; set_vf32(c, 0, 1.0/30.0)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
            lib.acnh_perf_set_phive_cloth_mc_hint(0)
            pl_off_runs += lib.mock_get_pcloth_calls() - pre_p
        assert pl_off_runs >= 2, f"WL-P23-2b Player cloth must NEVER fully pause off-screen (runs={pl_off_runs}/12)!"
        wr32(mem, act_cl + 0x15c, 6)  # restore Villager
        # Cutscene shield
        wr64(mem, efm_obj + 0x1da0, 1)
        cut_runs = 0
        for _ in range(12):
            f_cl += 1; lib.acnh_perf_on_frame_end(f_cl, 950, 38_000_000)
            pre_p = lib.mock_get_pcloth_calls()
            lib.acnh_perf_set_phive_cloth_mc_hint(mc_cl)
            c.x[0] = cl_off; c.x[1] = mdl_cl; set_vf32(c, 0, 1.0/30.0)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
            lib.acnh_perf_set_phive_cloth_mc_hint(0)
            cut_runs += lib.mock_get_pcloth_calls() - pre_p
        assert cut_runs >= 2, f"WL-P23-2b EventFlow cutscene must shield cloth from full pause (runs={cut_runs}/12)!"
        wr64(mem, efm_obj + 0x1da0, 0)

        # 32d (WL-P23-2c/2d): acnh_perf_is_distant_onscreen_villager + 3 Hz off-screen NpcXLink
        mc_d, xf_d, mdl_d, act_d = setup_villager_msync(0x148000, 6, 18.0, 0x200)
        assert lib.acnh_perf_is_distant_onscreen_villager(mem_ptr, act_d, 14.0), (
            "WL-P23-2c/2d distant onscreen Villager (18u > 14u, gov>=2) must return True!"
        )
        # Close Villager (<= 14u) -> False!
        wrf32(mem, xf_d + 0x278, 13.5)
        assert not lib.acnh_perf_is_distant_onscreen_villager(mem_ptr, act_d, 14.0), (
            "WL-P23-2c/2d close Villager (13.5u <= 14u) MUST stay 30 Hz (False)!"
        )
        wrf32(mem, xf_d + 0x278, 18.0)
        # Player pid==1 shield -> False!
        wr32(mem, act_d + 0x15c, 1)
        assert not lib.acnh_perf_is_distant_onscreen_villager(mem_ptr, act_d, 14.0), "Player pid==1 must return False!"
        wr32(mem, act_d + 0x15c, 6)
        # Player vtable 0x040e3578 shield -> False!
        wr64(mem, act_d + 0x00, 0x040e3578)
        assert not lib.acnh_perf_is_distant_onscreen_villager(mem_ptr, act_d, 14.0), "Player vt must return False!"
        wr64(mem, act_d + 0x00, 0x040d58a0)
        # Wave Q5 Arch A Rank 2: Per-NPC dialogue shield replaces global ev=1!
        # Silent distant BG Villager in ev=1 -> True (unlocked!), speaking NPC (prio 3/4) in ev=1 -> False!
        wr64(mem, efm_obj + 0x1da0, 1)
        assert lib.acnh_perf_is_distant_onscreen_villager(mem_ptr, act_d, 14.0), (
            "Wave Q5 silent distant BG Villager in ev=1 MUST unlock (True)!"
        )
        nst_d = 0x14b900
        ctypes.memset(mem_ptr + nst_d, 0, 0x300)
        wr64(mem, act_d + 0x300, nst_d)
        wr32(mem, nst_d + 0x294, 3)  # Dialogue prio 3 -> speaking NPC!
        assert not lib.acnh_perf_is_distant_onscreen_villager(mem_ptr, act_d, 14.0), (
            "Speaking NPC (prio=3) in ev=1 MUST stay 30 Hz (False)!"
        )
        wr64(mem, act_d + 0x300, 0)
        wr64(mem, efm_obj + 0x1da0, 0)
        # Camera-cut cooldown shield -> False!
        lib.acnh_perf_update_live_camera(30.0, 20.0, 50.0, 30.0, 0.0, 0.0,
                                         1,0,0,-30.0, 0,1,0,0, 0,0,1,-50.0)
        assert not lib.acnh_perf_is_distant_onscreen_villager(mem_ptr, act_d, 14.0), "Cam cut cooldown must return False!"

        print("[PASS] Test 32: Wave L pack (L5 dialogue effective_draws + panorama_env 1e-4f, WL-P23-2a off-screen Villager msync lockstep + T2 static flag, WL-P23-2b off-screen cloth pause/will_skip/flush, WL-P23-2c/2d distant onscreen Villager gate)")

        # ---- Test 33: Wave O.5 Core-0-Aware Governor & Pressure (Real Wii U + Cemu + Interior Shield) ----
        lib.mock_set_rep_ms.argtypes = [ctypes.c_float]
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.acnh_perf_apply_cfg_buf(b"cpu_governor=1\n")
        # (a) Interior / Airport (draws=96 < 550): even with heavy Core 0 rep_ms, gov MUST stay 0 & pres == 0.0!
        lib.mock_set_real_wiiu(False)
        lib.mock_set_rep_ms(3.5)
        for f in range(1, 40):
            lib.acnh_perf_on_frame_end(f, 96, 2_000_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 0, "Interior/Airport must stay gov==0 even if rep_ms=3.5!"
        st33 = AcnhPerfStats()
        lib.acnh_perf_get_stats(ctypes.byref(st33))
        assert st33.pressure == 0.0, f"Interior/Airport pressure must stay 0.0, got {st33.pressure}"

        # (b) Wave Q8 Cut B2 Cemu 13.0x multiplier (cpu=12ms < 17ms, draws=650 >= 520, rep=1.95ms -> Wii U C0=25.35ms -> equiv_gov=22.85 >= 22.0):
        #     gov MUST escalate cleanly to 3 while cpu_ema stays honest (~12ms), and rep=1.10ms (14.3ms < 15.0) releases -> gov=0!
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.acnh_perf_apply_cfg_buf(b"cpu_governor=1\n")
        lib.mock_set_real_wiiu(False)
        lib.mock_set_rep_ms(1.95)
        for f in range(1, 60):
            lib.acnh_perf_on_frame_end(f, 650, 12_000_000)
        gov_cemu_c0 = lib.acnh_perf_get_cpu_gov_level()
        lib.acnh_perf_get_stats(ctypes.byref(st33))
        assert gov_cemu_c0 == 3, f"Cut B2 Cemu 13.0x rep=1.95ms (Wii U 25.35ms) expected gov=3, got {gov_cemu_c0}"
        assert 11.5 <= st33.cpu_ema_ms <= 12.5, f"cpu_ema_ms must stay pure Core-1 (~12ms), got {st33.cpu_ema_ms}"
        assert st33.pressure >= 0.55, f"C0 pressure expected >= 0.55 at rep=1.95ms (13.0x), got {st33.pressure}"
        lib.mock_set_rep_ms(1.10)
        for f in range(60, 110):
            lib.acnh_perf_on_frame_end(f, 650, 12_000_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 0, f"Cut B2 Cemu 13.0x rep=1.10ms (14.3ms < 15.0) expected gov=0, got {lib.acnh_perf_get_cpu_gov_level()}"

        # (c) Real Wii U Fast-Core1 Island (cpu=18ms < 25ms, draws=1100, rep=23.0ms -> gov=2; rep=26.0ms -> gov=3; rep=16.0ms -> gov=0)
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.acnh_perf_apply_cfg_buf(b"cpu_governor=1\n")
        lib.mock_set_real_wiiu(True)
        lib.mock_set_rep_ms(23.0)
        for f in range(1, 50):
            lib.acnh_perf_on_frame_end(f, 1100, 18_000_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 2, f"Real Wii U rep=23.0ms expected gov=2, got {lib.acnh_perf_get_cpu_gov_level()}"
        lib.mock_set_rep_ms(26.0)
        for f in range(50, 66):
            lib.acnh_perf_on_frame_end(f, 1100, 18_000_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 3, f"Real Wii U rep=26.0ms expected gov=3, got {lib.acnh_perf_get_cpu_gov_level()}"
        lib.mock_set_rep_ms(16.0)
        for f in range(66, 120):
            lib.acnh_perf_on_frame_end(f, 1100, 18_000_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 0, f"Real Wii U rep=16.0ms expected release -> gov=0, got {lib.acnh_perf_get_cpu_gov_level()}"
        lib.mock_set_rep_ms(0.0)
        print("[PASS] Test 33: Wave O.5 Core-0-aware governor & pressure (Real Wii U + Cemu + interior immunity + pure cpu_ema)")

        # ---- Test 34: Wave P Camera-Frustum-Aware Zero-Flicker Off-Screen Shadow Caster Culling ----
        lib.mock_reset()
        lib.acnh_perf_init()
        fr34 = 0x160000
        # Identity view matrix (row0=(1,0,0,0), row1=(0,1,0,0), row2=(0,0,1,0)) => vx=cx, vy=cy, vz=cz, nz=-cz
        for off in range(0, 0x144, 4):
            wr32(mem, fr34 + off, 0)
        wrf32(mem, fr34 + 0x00, 1.0)
        wrf32(mem, fr34 + 0x14, 1.0)
        wrf32(mem, fr34 + 0x28, 1.0)
        wrf32(mem, fr34 + 0xe0, 1.0)
        wrf32(mem, fr34 + 0xe4, 300.0)
        # 4 side frustum planes (45 deg half-FOV, unit outward normals):
        # k=0: right (+x + z)/sqrt2 > 0 ; k=1: left (-x + z)/sqrt2 > 0
        # k=2: top   (+y + z)/sqrt2 > 0 ; k=3: bot  (-y + z)/sqrt2 > 0
        inv_s2 = 0.70710678
        planes = [
            ( inv_s2,  0.0,    inv_s2, 0.0),
            (-inv_s2,  0.0,    inv_s2, 0.0),
            ( 0.0,     inv_s2, inv_s2, 0.0),
            ( 0.0,    -inv_s2, inv_s2, 0.0),
        ]
        for k, (nx, ny, nzp, pd) in enumerate(planes):
            wrf32(mem, fr34 + 0x104 + k * 12, nx)
            wrf32(mem, fr34 + 0x108 + k * 12, ny)
            wrf32(mem, fr34 + 0x10c + k * 12, nzp)
            wrf32(mem, fr34 + 0x134 + k * 4, pd)

        # (a) Inactive during Airport / low-draw interior (draws=95)
        for f in range(1, 25):
            lib.acnh_perf_on_frame_end(f, 95, 25_000_000)
        assert not lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr34, 0.0, 0.0, 100.0, 10.0), (
            "Wave P off-screen shadow cull MUST be inactive in Airport/interiors!"
        )

        # (b) Latch dense Island (draws=900, past warmup)
        for f in range(25, 55):
            lib.acnh_perf_on_frame_end(f, 900, 32_000_000)

        # Wave Q9 Cut R1-D6 behind-camera boundary (gov3: spr=10 => -(8 + 11) = -19): nz=-18 -> KEEP, nz=-21 -> CULL!
        assert not lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr34, 0.0, 0.0, 18.0, 10.0), (
            "Near behind-camera caster (nz=-18 >= -19) MUST keep shadow!"
        )
        assert lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr34, 0.0, 0.0, 21.0, 10.0), (
            "Far behind-camera caster (nz=-21 < -19) should cull!"
        )
        # Wave Q16 A#4 horizon boundary (gov3, spr=10 <= 12 => 24 + 10 = 34): nz=33 (cz=-33) -> KEEP; nz=35 -> CULL!
        assert not lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr34, 0.0, 0.0, -33.0, 10.0), (
            "In-horizon caster (nz=33 <= 34) MUST keep shadow!"
        )
        assert lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr34, 0.0, 0.0, -35.0, 10.0), (
            "Beyond-horizon caster (nz=35 > 34) should cull!"
        )
        # Wave Q16 A#4 side plane boundary (gov3, spr=10 <= 12 => margin 6.5 + 11 = 17.5): at cz=-20 (nz=20), right plane d=(x-20)/sqrt2.
        # x=44 => d=24/1.414=17.0 <= 17.5 -> KEEP! x=46 => d=26/1.414=18.4 > 17.5 -> CULL!
        assert not lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr34, 44.0, 0.0, -20.0, 10.0), (
            "Near-edge off-screen caster (d=17.0 <= 17.5) MUST keep shadow!"
        )
        assert lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr34, 46.0, 0.0, -20.0, 10.0), (
            "Far off-side caster (d=18.4 > 17.5) should cull!"
        )
        # Huge landmark shield (spr=25 > 24) & degenerate sphere shield (spr=0) -> NEVER cull!
        assert not lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr34, 0.0, 0.0, 200.0, 25.0), (
            "Huge landmark (spr=25 > 24) MUST be shielded!"
        )
        assert not lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr34, 0.0, 0.0, 200.0, 0.0), (
            "Degenerate sphere (spr=0) MUST be shielded!"
        )
        st34 = AcnhPerfStats()
        lib.acnh_perf_get_stats(ctypes.byref(st34))
        assert st34.shadow_offscreen_culled == 3, f"Expected 3 offscreen shadow culls, got {st34.shadow_offscreen_culled}"

        # (c) Rollback cfg toggle shadow_offscreen_cull=0 disables cleanly
        lib.acnh_perf_apply_cfg_buf(b"shadow_offscreen_cull=0\n")
        assert not lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr34, 0.0, 0.0, 100.0, 10.0), (
            "shadow_offscreen_cull=0 rollback failed!"
        )
        lib.acnh_perf_apply_cfg_buf(b"shadow_offscreen_cull=1\n")
        assert lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr34, 0.0, 0.0, 100.0, 10.0), (
            "shadow_offscreen_cull=1 re-enable failed!"
        )
        print("[PASS] Test 34: Wave P camera-frustum-aware zero-flicker off-screen shadow caster culling + landmark/edge/cfg shields")

        # ---- Test 35: Wave Q5 Pack (Arch A Ranks 2/4/5 + Arch B B3/C1/C3) ----
        #   35a. Arch A Rank 2: Break global ev=1 paralysis (strict off-cam non-Player attach_model/AS/msync,
        #        critters in ev=1) + per-NPC dialogue-shielded Mode-A (>4.5u 15Hz, >14u 10Hz 3*dt, hash query)
        #   35b. Arch A Rank 4: NpcParts ev=1 offscreen pause, per-core Cloth LOD (0/1/2), stationary settled
        #        (>=4f) NPC 15Hz skip WITHOUT pending_dt banking, Player/moving 100% 30Hz
        #   35c. Arch A Rank 5: Idle PutItem P3 & relaxed off-cam Tier-A P3 (dist>12u, cam_move<1.50f),
        #        tightened stationary Tier-A/idle PutItem P0 (6/3.75/2 Hz, no AS, dirty-bit wake)
        #   35d. Arch B B3/C1/C3: PanoramaEnv 0x0174d384 3Hz cache vs 0x01769b00 recursion, gameplay DoF cut
        #        (+ ev=1/interior/mode==1/cfg shields), Bloom tail trim (+ cfg rollback), Flyover worldao_cut_dist
        #        48u, WorldAoMap 0x02ae3d90 @ LR=0x0179fccc static mr<5.5f clutter filter (+ >=5.5f/skinned shields)
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        lib.mock_set_harness_core(1)
        c = make_cpu(); c.sp = 0x180000
        f_q5 = 0
        for _ in range(25):
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
        assert lib.acnh_perf_cpu_gov_level() >= 2
        lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0,
                                         1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        efm_slot = 0x81000; efm_obj = 0x82000
        wr64(mem, 0x0000f018, efm_slot); wr64(mem, efm_slot, efm_obj); wr64(mem, efm_obj + 0x1da0, 1)  # ev=1!

        # 35a.1: Strictly off-cam attach_model (>16u, nz=-20 < -12) unlocked in ev=1; Player & PlayerParts shielded!
        act_q5v = 0x150000; xf_q5v = 0x150400; mc_q5v = 0x150800; mc_q5c = 0x151200
        act_q5p = 0x152000; xf_q5p = 0x152400; mc_q5p = 0x152800; mc_q5pc = 0x153200
        ctypes.memset(mem_ptr + 0x150000, 0, 0x10000)
        setup_actor(act_q5v, xf_q5v, mc_q5v, pid=6, px=0.0, pz=70.0)  # behind camera: nz=-20, dist=70 > 16
        wr64(mem, act_q5v + 0x00, 0x040d58a0)
        wr64(mem, mc_q5v + 0x48, act_q5v); wr32(mem, mc_q5v + 0x8f8, 0)
        wr64(mem, mc_q5c + 0x48, act_q5v); wr32(mem, mc_q5c + 0x8f8, 0)
        setup_actor(act_q5p, xf_q5p, mc_q5p, pid=116, px=0.0, pz=70.0)  # PlayerPartsTops (pid=116, vt=0x040e6920)
        wr64(mem, act_q5p + 0x00, 0x040e6920)
        wr64(mem, mc_q5p + 0x48, act_q5p); wr32(mem, mc_q5p + 0x8f8, 0)
        wr64(mem, mc_q5pc + 0x48, act_q5p); wr32(mem, mc_q5pc + 0x8f8, 0)
        am_ev_sk = am_pp_sk = 0
        for _ in range(15):
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
            am_ev_sk += int(lib.acnh_perf_should_throttle_attach_model(mem_ptr, mc_q5c, mc_q5v))
            am_pp_sk += int(lib.acnh_perf_should_throttle_attach_model(mem_ptr, mc_q5pc, mc_q5p))
        assert am_ev_sk == 12, f"35a strict off-cam attach_model in ev=1 expected 12/15 skips (6Hz), got {am_ev_sk}"
        assert am_pp_sk == 0,  f"35a PlayerParts MUST be shielded from attach_model throttle (got {am_pp_sk})"

        # 35a.2: Strict off-cam Villager AS + msync lockstep unlocked in ev=1!
        mc_ev, xf_ev, mdl_ev, act_ev = setup_villager_msync(0x154000, 6, 0.0, 0x0)
        wrf32(mem, xf_ev + 0x280, 70.0); wrf32(mem, mdl_ev + 0x264, 70.0)  # behind camera: nz=-20, dist=70 > 28 (cad 5)
        f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
        c.x[0] = mc_ev; c.x[1] = xf_ev; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        for _ in range(8):
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
        dt_q5 = ctypes.c_float(0.0)
        ev_ms_sk = 0
        for k in range(15):
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
            wrf32(mem, xf_ev + 0x278, 0.02 * (k + 1))  # moving off-screen Villager in ev=1!
            as_sk = lib.acnh_perf_villager_as_conserved_dt(mem_ptr, act_ev, 0x0, 1.0/30.0, ctypes.byref(dt_q5))
            pre_o = lib.mock_get_msync_calls(); pre_c = lib.mock_get_calc_mtx_calls()
            c.x[0] = mc_ev; c.x[1] = xf_ev; lib.hle_perf_model_sync_transform(ctypes.byref(c))
            ms_sk = (lib.mock_get_msync_calls() == pre_o and lib.mock_get_calc_mtx_calls() == pre_c)
            assert ms_sk == as_sk, f"35a ev=1 off-cam Villager msync ({ms_sk}) != AS ({as_sk})"
            ev_ms_sk += int(ms_sk)
        assert ev_ms_sk == 12, f"35a ev=1 off-cam Villager >28u expected 12/15 skips (6Hz), got {ev_ms_sk}"

        # 35a.3: Critters in ev=1 (distant_fish_p1, perched insect_p2, onscreen fish msync)!
        fp1_sk = ins_sk = 0
        for _ in range(9):
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
            fp1_sk += int(lib.acnh_perf_should_throttle_distant_fish_p1(mem_ptr, 0x158000, 0.0, 85.0))
            ins_sk += int(lib.acnh_perf_should_throttle_insect_p2(mem_ptr, act_q5v, 0x200, True))
        assert fp1_sk == 6, f"35a distant_fish_p1 in ev=1 expected 6/9 skips (10Hz), got {fp1_sk}"
        assert ins_sk == 6, f"35a perched insect_p2 in ev=1 expected 6/9 skips (10Hz), got {ins_sk}"

        # 35a.4: Per-NPC dialogue-shielded Mode-A in ev=1 (Wave Q9-2B + Wave Q10-3B; tested under legacy fg_npc_30hz=0 rollback):
        #        Moving/speaking -> 30 Hz; settled stationary silent bystander (streak >= 2f) -> 15 Hz on-screen (<=10u),
        #        > 10u on-screen -> 10 Hz (conserved 3*dt!), > 20u strict off-screen -> 6 Hz (cad 5, conserved 5*dt!)!
        lib.acnh_perf_apply_cfg_buf(b"fg_npc_30hz=0\n")
        mc_ma, xf_ma, mdl_ma, act_ma = setup_villager_msync(0x160000, 6, 1.2, 0x200)
        wrf32(mem, xf_ma + 0x284, 1.2)  # prev pos == cur pos (stationary!)
        # First frame (streak == 1 < 2) MUST stay 30 Hz, then settled >= 2f runs 15 Hz!
        f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
        assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_ma, 0x200, False), "First stationary frame (streak=1) must stay 30Hz!"
        # Wave Q10.5: Also verify real ACNH frame-unit dt=1.0f (data[0x0415a580]) conserves exact 3.0f at 10 Hz (>10u)!
        wrf32(mem, xf_ma + 0x278, 11.0); wrf32(mem, xf_ma + 0x284, 11.0); wrf32(mem, mdl_ma + 0x244, 11.0)
        for _ in range(4):
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
            if not lib.acnh_perf_villager_as_conserved_dt(mem_ptr, act_ma, 0x200, 1.0, ctypes.byref(dt_q5)):
                break
        f10_sk = 0; f10_sum = 0.0
        for _ in range(12):
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
            if lib.acnh_perf_villager_as_conserved_dt(mem_ptr, act_ma, 0x200, 1.0, ctypes.byref(dt_q5)):
                f10_sk += 1
            else:
                f10_sum += dt_q5.value
        assert f10_sk == 8 and math.isclose(f10_sum, 12.0, rel_tol=1e-4), (
            f"Wave Q10.5 frame-unit dt=1.0f conserved-dt FAIL: sk={f10_sk}/12 sum={f10_sum}"
        )
        # 6.0u (> 4.5u, <= 10u) -> 15 Hz (6/12 skips) + populates acnh_perf_villager_mode_a_skipped(act_ma)!
        wrf32(mem, xf_ma + 0x278, 6.0); wrf32(mem, xf_ma + 0x284, 6.0); wrf32(mem, mdl_ma + 0x244, 6.0)
        ma_15_sk = 0
        for _ in range(12):
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
            sk_now = lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_ma, 0x200, False)
            assert lib.acnh_perf_villager_mode_a_skipped(act_ma) == sk_now, "mode_a_skipped hash must match!"
            ma_15_sk += int(sk_now)
        assert ma_15_sk == 6, f"35a Mode-A 6u stationary expected 6/12 skips (15Hz), got {ma_15_sk}"
        # 11.0u (Wave Q8 Rank 2.2: > 10u!) -> 10 Hz (8/12 skips) + AS conserves exact 3*dt!
        wrf32(mem, xf_ma + 0x278, 11.0); wrf32(mem, xf_ma + 0x284, 11.0); wrf32(mem, mdl_ma + 0x244, 11.0)
        # Align after a run frame
        for _ in range(4):
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
            if not lib.acnh_perf_villager_as_conserved_dt(mem_ptr, act_ma, 0x200, 1.0/30.0, ctypes.byref(dt_q5)):
                break
        ma_10_sk = 0; ma_dt_sum = 0.0
        for _ in range(12):
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
            if lib.acnh_perf_villager_as_conserved_dt(mem_ptr, act_ma, 0x200, 1.0/30.0, ctypes.byref(dt_q5)):
                ma_10_sk += 1
                assert lib.acnh_perf_villager_mode_a_skipped(act_ma)
            else:
                ma_dt_sum += dt_q5.value
        assert ma_10_sk == 8, f"35a Rank 2.2 Mode-A 11u (>10u) stationary expected 8/12 skips (10Hz), got {ma_10_sk}"
        assert math.isclose(ma_dt_sum, 12.0/30.0, rel_tol=1e-4), f"35a Mode-A 10Hz 3*dt drift: {ma_dt_sum}"
        # Strict off-screen >20u (pz=75 -> nz=-25, dist=75 > 20, mc_flags=0x0) -> 6 Hz (cad 5 -> 12/15 skips)!
        wrf32(mem, xf_ma + 0x278, 0.0); wrf32(mem, xf_ma + 0x284, 0.0); wrf32(mem, mdl_ma + 0x244, 0.0)
        wrf32(mem, xf_ma + 0x280, 75.0); wrf32(mem, xf_ma + 0x28c, 75.0); wrf32(mem, mdl_ma + 0x264, 75.0)
        ma_6_sk = 0
        for _ in range(15):
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
            ma_6_sk += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_ma, 0x0, False))
        assert ma_6_sk == 12, f"35a Rank 2.2 offscreen >20u stationary expected 12/15 skips (6Hz), got {ma_6_sk}"
        # Speaking NPC (active TalkMouth [mc+0xba0]!=0 or reaction queue [react+8]!=0) -> instant 30 Hz shield even at 18u!
        wrf32(mem, xf_ma + 0x278, 18.0); wrf32(mem, xf_ma + 0x284, 18.0); wrf32(mem, mdl_ma + 0x244, 18.0)
        wrf32(mem, xf_ma + 0x280, 0.0); wrf32(mem, xf_ma + 0x28c, 0.0); wrf32(mem, mdl_ma + 0x264, 0.0)
        wr32(mem, mc_ma + 0xba0, 1)
        f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
        assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_ma, 0x200, False), "Speaking NPC (TalkMouth) must stay 30Hz!"
        wr32(mem, mc_ma + 0xba0, 0)
        lib.acnh_perf_apply_cfg_buf(b"fg_npc_30hz=1\n")

        # 35b: Arch A Rank 4 — NpcParts ev=1 off-screen pause, Cloth LOD (0/1/2), stationary settled NPC 15 Hz zero pending_dt!
        def setup_cloth_actor(base, pid, vt, px, pz, mc_flags):
            cl = base; mc = base + 0x1000; mdl = base + 0x2000; act = base + 0x3000; xf = base + 0x3800
            ctypes.memset(mem_ptr + base, 0, 0x4000)
            wr64(mem, mc + 0x48, act); wr64(mem, mc + 0x8a8, mdl); wr32(mem, mc + 0x8f8, mc_flags)
            wr64(mem, act + 0x00, vt); wr32(mem, act + 0x15c, pid); wr64(mem, act + 0x68, xf)
            wrf32(mem, xf + 0x278, px); wrf32(mem, xf + 0x280, pz)
            wrf32(mem, xf + 0x284, px); wrf32(mem, xf + 0x28c, pz)
            wrf32(mem, mdl + 0x238, 1.0); wrf32(mem, mdl + 0x24c, 1.0); wrf32(mem, mdl + 0x260, 1.0)
            wrf32(mem, mdl + 0x244, px); wrf32(mem, mdl + 0x254, 0.0); wrf32(mem, mdl + 0x264, pz)
            return cl, mc, mdl, act, xf

        # 35b.1: NpcPartsTops (pid=128, vt=0x040dd428) strictly off-screen pauses in ev=1!
        cl_np, mc_np, mdl_np, act_np, xf_np = setup_cloth_actor(0x168000, 128, 0x040dd428, 0.0, 70.0, 0x200)
        for _ in range(5):  # 4-frame cloth warmup
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
            lib.acnh_perf_set_phive_cloth_mc_hint(mc_np)
            c.x[0] = cl_np; c.x[1] = mdl_np; set_vf32(c, 0, 1.0/30.0)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
            lib.acnh_perf_set_phive_cloth_mc_hint(0)
        wr32(mem, mc_np + 0x8f8, 0x0)  # off-screen while ev=1 STILL active!
        pre_np = lib.mock_get_pcloth_calls()
        for _ in range(8):
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
            assert lib.acnh_perf_will_skip_phive_cloth(mem_ptr, cl_np, mc_np)
            lib.acnh_perf_set_phive_cloth_mc_hint(mc_np)
            c.x[0] = cl_np; c.x[1] = mdl_np; set_vf32(c, 0, 1.0/30.0)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
            lib.acnh_perf_set_phive_cloth_mc_hint(0)
        assert lib.mock_get_pcloth_calls() == pre_np, "35b NpcPartsTops MUST pause strictly off-screen in ev=1!"

        # 35b.2: Wave Q8 Rank 2.3 Per-core Cloth LOD & Stationary Settled NPC Cloth:
        #   - Global LOD 1 on ALL 3D scenes (incl. walking Player, NPC <= 10u), LOD 2 for visible NPC > 10u, restores to 0!
        #   - Player body ALWAYS stays 100% 30 Hz (0 skips)!
        #   - Settled stationary visible NPC (0.002f matrix eps, ZERO pending_dt): <= 8u -> 15 Hz (6/12), > 8u -> 10 Hz (4/12)!
        cl_pl, mc_pl, mdl_pl, act_pl, xf_pl = setup_cloth_actor(0x16c000, 1, 0x040e3578, 5.0, 0.0, 0x200)
        cl_n1, mc_n1, mdl_n1, act_n1, xf_n1 = setup_cloth_actor(0x170000, 128, 0x040dd428, 6.0, 0.0, 0x200)   # <=8u & <=10u -> LOD 1, 15 Hz
        cl_n2, mc_n2, mdl_n2, act_n2, xf_n2 = setup_cloth_actor(0x174000, 6, 0x040d58a0, 12.0, 0.0, 0x200)    # >10u & >8u   -> LOD 2, 10 Hz
        # Walking Player -> global LOD 1, 100% 30 Hz!
        for k in range(3):
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
            wrf32(mem, mdl_pl + 0x244, 5.0 + 0.1 * k)
            lib.acnh_perf_set_phive_cloth_mc_hint(mc_pl)
            c.x[0] = cl_pl; c.x[1] = mdl_pl; set_vf32(c, 0, 1.0/30.0)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
            lib.acnh_perf_set_phive_cloth_mc_hint(0)
            assert lib.mock_get_pcloth_last_lod() == 1, "Rank 2.3 global 3D scene walking Player cloth LOD must be 1!"
            assert lib.acnh_perf_get_cloth_lod(1) == 0, "Cloth LOD must restore to 0 after solve!"
        # Stationary Player -> LOD 1, STILL 100% 30 Hz (0 skips)!
        pre_pl = lib.mock_get_pcloth_calls()
        for k in range(7):
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
            lib.acnh_perf_set_phive_cloth_mc_hint(mc_pl)
            c.x[0] = cl_pl; c.x[1] = mdl_pl; set_vf32(c, 0, 1.0/30.0)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
            lib.acnh_perf_set_phive_cloth_mc_hint(0)
            assert lib.mock_get_pcloth_last_lod() == 1, f"Stationary Player (k={k}) must be LOD 1!"
        assert lib.mock_get_pcloth_calls() == pre_pl + 7, "Player cloth MUST stay 100% 30 Hz!"
        # Visible NPC <=10u & >10u -> BOTH stay LOD 1 (Wave T Fix #3: no LOD 2 ear-edge jitter!);
        # Wave U Fix #1: When !can_reproject (no unity-scale R_N/fa00), stationary_cadence MUST NOT
        # pure-skip (0x02ab7c60 overwrites ear/tail bones with Pose_Anim(t) at 30 Hz!) -> runs Havok 12/12
        # cleanly at cloth_lod=1 with exact 1/30s dt (ZERO Pose_Anim<->Pose_Cloth snap-back!).
        for k in range(5):  # settle 5 frames (1 capture + 4 identical solves -> idle_solves == 4)
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
            for cl_t, mc_t, mdl_t, exp_lod in ((cl_n1, mc_n1, mdl_n1, 1), (cl_n2, mc_n2, mdl_n2, 1)):
                lib.acnh_perf_set_phive_cloth_mc_hint(mc_t)
                c.x[0] = cl_t; c.x[1] = mdl_t; set_vf32(c, 0, 1.0/30.0)
                lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
                lib.acnh_perf_set_phive_cloth_mc_hint(0)
                assert lib.mock_get_pcloth_last_lod() == exp_lod, f"Expected cloth LOD {exp_lod}, got {lib.mock_get_pcloth_last_lod()}"
        # E10 Hole A: Under gov==3 (q16_rigid_always && !can_reproject), settled stationary <=12u NPCs
        # fall back cleanly to conserved-dt 15 Hz (6/12 Havok each, cloth_lod != 2, exact will_skip parity)!
        n1_runs = n2_runs = 0
        for _ in range(12):
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
            for cl_t, mc_t, mdl_t, tag_t in ((cl_n1, mc_n1, mdl_n1, 1), (cl_n2, mc_n2, mdl_n2, 2)):
                pred_sk = lib.acnh_perf_will_skip_phive_cloth(mem_ptr, cl_t, mc_t)
                b_c = lib.mock_get_pcloth_calls()
                lib.acnh_perf_set_phive_cloth_mc_hint(mc_t)
                c.x[0] = cl_t; c.x[1] = mdl_t; set_vf32(c, 0, 1.0/30.0)
                lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
                lib.acnh_perf_set_phive_cloth_mc_hint(0)
                did_sim = (lib.mock_get_pcloth_calls() == b_c + 1)
                assert pred_sk == (not did_sim), f"35b/E10 !can_reproject NPC will_skip ({pred_sk}) != !did_sim ({not did_sim})"
                if did_sim:
                    assert lib.mock_get_pcloth_last_lod() != 2
                    if tag_t == 1: n1_runs += 1
                    else: n2_runs += 1
        assert n1_runs == 6 and n2_runs == 6, f"35b/E10 Hole A !can_reproject stationary NPCs expected 6/12 Havok each (15Hz), got {n1_runs}/{n2_runs}"

        # 35c: Arch A Rank 5 — Idle PutItem P3 & relaxed off-cam Tier-A P3 (dist>12u, cam_move<1.50f) + tightened P0 (6/3.75/2Hz)
        wr64(mem, efm_obj + 0x1da0, 0)
        act_pi = 0x178000; xf_pi = 0x179000; mc_pi = 0x17a000; mdl_pi = 0x17b000
        ctypes.memset(mem_ptr + 0x178000, 0, 0x4000)
        # PutItem (vt=0x04073948, EditState=0 at +0x8e8, behind-cam dist=15u > 12u: z=65 -> nz=-15, dist=65; or side vx=60)
        # Place at (0, 0, 65) with camera at (0, 0, 50) -> nz=-15 (off_cam!), dist_at=65; also test dist=15u off-cam!
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        for _ in range(3):
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        setup_actor(act_pi, xf_pi, mc_pi, pid=14, px=0.0, pz=65.0)  # off_cam!
        wr64(mem, act_pi + 0x00, 0x04073948)  # PutItem vtable!
        wr32(mem, act_pi + 0x8e8, 0)          # EditState::cNone
        wr64(mem, mc_pi + 0x8a8, mdl_pi); wr32(mem, mc_pi + 0x8b0, 0); wr32(mem, mc_pi + 0x8f8, 0)
        wrf32(mem, mdl_pi + 0x244, 0.0); wrf32(mem, mdl_pi + 0x264, 65.0); mem[mdl_pi + 0x280] = 0
        # Also create an off-cam Tier-A at dist=15u (camera at (0,0,50) looking at (0,0,0): place at (0,0,65) -> dist=65;
        # wait: move camera eye=(0,0,5), at=(0,0,0) so z=15 -> nz=5-15=-10? Use z=16 -> nz=-11 < -10, dist_at=16 > 12 & < 18!)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 5.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-5.0)
        for _ in range(3):
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 5.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-5.0)
        wrf32(mem, xf_pi + 0x280, 16.0); wrf32(mem, xf_pi + 0x28c, 16.0); wrf32(mem, mdl_pi + 0x264, 16.0)
        for _ in range(9):  # 8-frame warmup + drift_epoch
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
            lib.acnh_perf_should_skip_actor_phase(mem_ptr, act_pi, 3)
        # Test relaxed cam_move=1.20f (< 1.50f!) at dist=16u (> 12u, < 18u) -> idle PutItem skips P3 at 10 Hz (6/9)!
        pi_p3_sk = 0
        for k in range(9):
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
            cx = 1.20 * (k & 1)  # alternates 0 <-> 1.20 (move_dist == 1.20 < 1.50!)
            lib.acnh_perf_update_live_camera(cx, 0.0, 5.0, cx, 0.0, 0.0, 1,0,0,-cx, 0,1,0,0, 0,0,1,-5.0)
            pi_p3_sk += int(lib.acnh_perf_should_skip_actor_phase(mem_ptr, act_pi, 3))
        assert pi_p3_sk == 6, f"35c idle PutItem off-cam 16u @ cam_move=1.20 expected 6/9 P3 skips (10Hz), got {pi_p3_sk}"
        # PutItem P0 off-cam -> 2 Hz (14/15 skips), >15u on-screen -> 3.75 Hz (14/16 skips), <=15u -> 6 Hz (12/15 skips)!
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        for _ in range(3):
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
        # Off-cam P0 (z=65 -> nz=-15): 2 Hz (cadence 15 -> 14/15 skips)
        wrf32(mem, xf_pi + 0x280, 65.0); wrf32(mem, xf_pi + 0x28c, 65.0); wrf32(mem, mdl_pi + 0x264, 65.0)
        p0_off = 0
        for _ in range(15):
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
            p0_off += int(lib.acnh_perf_should_skip_actor_phase(mem_ptr, act_pi, 0))
        assert p0_off == 14, f"35c stationary idle PutItem P0 off-cam expected 14/15 skips (2Hz), got {p0_off}"
        # On-screen > 15u (z=-20 -> nz=70, dist=20 > 15): 3.75 Hz (cadence 8 -> 14/16 skips)
        wrf32(mem, xf_pi + 0x280, -20.0); wrf32(mem, xf_pi + 0x28c, -20.0); wrf32(mem, mdl_pi + 0x264, -20.0)
        p0_far = 0
        for _ in range(16):
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
            p0_far += int(lib.acnh_perf_should_skip_actor_phase(mem_ptr, act_pi, 0))
        assert p0_far == 14, f"35c stationary idle PutItem P0 >15u expected 14/16 skips (3.75Hz), got {p0_far}"
        # On-screen <= 15u (z=-10 -> nz=60, dist=10 <= 15): 6 Hz (cadence 5 -> 12/15 skips)
        wrf32(mem, xf_pi + 0x280, -10.0); wrf32(mem, xf_pi + 0x28c, -10.0); wrf32(mem, mdl_pi + 0x264, -10.0)
        p0_near = 0
        for _ in range(15):
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
            p0_near += int(lib.acnh_perf_should_skip_actor_phase(mem_ptr, act_pi, 0))
        assert p0_near == 12, f"35c stationary idle PutItem P0 <=15u expected 12/15 skips (6Hz), got {p0_near}"
        # Dirty model bit (model+0x280 & 1) wakes <=15u P0 to 30 Hz immediately!
        mem[mdl_pi + 0x280] = 1
        p0_dirty = 0
        for _ in range(5):
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
            p0_dirty += int(lib.acnh_perf_should_skip_actor_phase(mem_ptr, act_pi, 0))
        assert p0_dirty == 0, f"35c dirty model bit must wake <=15u P0 to 30 Hz (got {p0_dirty})"
        mem[mdl_pi + 0x280] = 0

        # 35d: Arch B B3 (PanoramaEnv 0x0174d384), C1 (DoF & Bloom tail), C3 (Flyover WAO 48u & 0x02ae3d90 clutter filter)
        # 35d.1: PanoramaEnv Flyover/Island caller LR=0x0174d384 hits 3 Hz cache!
        pan_q5 = 0x17c000
        pre_p = lib.mock_get_pan_env_calls()
        for _ in range(5):
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 950, 38_000_000)
            c.x[0] = pan_q5; c.x[1] = 0x17c100; c.x[2] = 0x17c200; c.x[30] = 0x0174d384
            set_vf32(c, 0, 0.25)
            lib.acnh_perf_gate_panorama_env(ctypes.byref(c))
        assert lib.mock_get_pan_env_calls() == pre_p + 1, (
            f"35d B3 PanoramaEnv LR=0x0174d384 MUST hit 3 Hz cache (1 run / 5 calls), got {lib.mock_get_pan_env_calls() - pre_p}"
        )

        # 35d.2: Gameplay DoF (0x029f9720) & Bloom bypass/tail (+ cfg rollbacks)
        dof_obj = 0x180000; ctypes.memset(mem_ptr + dof_obj, 0, 0x1300)
        mem[dof_obj + 0x12d0] = 1      # enable == 1
        wr32(mem, dof_obj + 0x08, 1)   # view 0 active
        wr32(mem, dof_obj + 0x7d0, 0)  # mode == 0 (gameplay DoF)
        assert lib.acnh_perf_should_skip_gameplay_dof(mem_ptr)
        assert lib.acnh_perf_should_skip_bloom()
        assert lib.acnh_perf_should_trim_bloom_tail()
        pre_dof = lib.mock_get_dof_calls()
        c.x[0] = dof_obj; c.x[2] = 0
        lib.hle_perf_dof_draw(ctypes.byref(c))
        assert lib.mock_get_dof_calls() == pre_dof, "35d gameplay DoF (mode=0, outdoor) MUST skip!"
        # Bokeh/photo mode (mode == 1) -> MUST RUN!
        wr32(mem, dof_obj + 0x7d0, 1)
        lib.hle_perf_dof_draw(ctypes.byref(c))
        assert lib.mock_get_dof_calls() == pre_dof + 1, "35d bokeh/photo DoF (mode=1) MUST run!"
        wr32(mem, dof_obj + 0x7d0, 0)
        # Wave Q10.5: Outdoor Island dialogue (ev=1) MUST ALSO skip gameplay DoF (stays ON in Airport/CharaMake/interiors/mode==1)!
        wr64(mem, efm_obj + 0x1da0, 1)
        assert lib.acnh_perf_should_skip_gameplay_dof(mem_ptr)
        lib.hle_perf_dof_draw(ctypes.byref(c))
        assert lib.mock_get_dof_calls() == pre_dof + 1, "35d Wave Q10.5 outdoor ev=1 DoF MUST skip!"
        wr64(mem, efm_obj + 0x1da0, 0)
        # Config rollback gate_dof=0, gate_bloom=0 & gate_bloom_tail=0
        lib.acnh_perf_apply_cfg_buf(b"gate_dof=0\ngate_bloom=0\ngate_bloom_tail=0\n")
        assert not lib.acnh_perf_should_skip_gameplay_dof(mem_ptr)
        assert not lib.acnh_perf_should_skip_bloom()
        assert not lib.acnh_perf_should_trim_bloom_tail()
        lib.hle_perf_dof_draw(ctypes.byref(c))
        assert lib.mock_get_dof_calls() == pre_dof + 2, "35d gate_dof=0 rollback failed!"
        lib.acnh_perf_apply_cfg_buf(b"gate_dof=1\ngate_bloom=1\ngate_bloom_tail=1\n")
        assert lib.acnh_perf_should_skip_gameplay_dof(mem_ptr) and lib.acnh_perf_should_skip_bloom() and lib.acnh_perf_should_trim_bloom_tail()

        # 35d.3: WorldAoMap 0x02ae3d90 @ LR=0x0179fccc static mr<5.5f clutter + Wave Q6 G5 flat Level-0 ground filter!
        dl_va = 0x182000; arr_va = 0x182100; vt_nw = 0x182200
        ctypes.memset(mem_ptr + dl_va, 0, 0x2000)
        wr64(mem, vt_nw + 0x218, 0x02adaa40)  # ModelUnitNW vfn218
        wr64(mem, dl_va + 0x28, arr_va); wr64(mem, dl_va + 0x30, arr_va); wr32(mem, dl_va + 0x3c, 8)
        # 8 DrawItems (rad, wy, skel_p):
        #   (0) static mr=2.0, wy=2.0 -> CULL (clutter < 5.5)
        #   (1) static mr=5.4, wy=2.0 -> CULL (clutter < 5.5)
        #   (2) static mr=5.5, wy=3.0 -> KEEP (above-ground prop >= 5.5)
        #   (3) static mr=10.0, wy=0.0 -> KEEP (cliff/tree >= 7.25)
        #   (4) skinned ([mu+0x10]!=0) mr=2.0, wy=0.0 -> KEEP (Player/Villager)
        #   (5) static mr=7.071, wy=0.0 -> CULL (G5 flat Level-0 ground/beach/road tile!)
        #   (6) static mr=7.071, wy=-12.0 -> CULL (G5 flat riverbed tile!)
        #   (7) static mr=7.071, wy=15.0 -> KEEP (elevated Level-1 plateau casts AO!)
        specs = [
            (2.0, 2.0, 0), (5.4, 2.0, 0), (5.5, 3.0, 0), (10.0, 0.0, 0),
            (2.0, 0.0, 0x190000), (7.071, 0.0, 0), (7.071, -12.0, 0), (7.071, 15.0, 0),
        ]
        items = []
        for idx, (rad, wy_v, skel_p) in enumerate(specs):
            it = 0x182400 + idx * 0x100; sh = it + 0x20; mu = it + 0x40; sph = it + 0x90
            wr64(mem, it + 0x00, sh); wr64(mem, sh + 0x08, mu)
            wr64(mem, mu + 0x00, vt_nw); wr64(mem, mu + 0x10, skel_p); wr64(mem, mu + 0x38, sph)
            wrf32(mem, sph + 0x04, wy_v)
            wrf32(mem, sph + 0x0c, rad)
            wr64(mem, arr_va + idx * 8, it)
            items.append(it)
        # Non-WorldAoMap LR -> untouched (n == 8)!
        c.x[0] = dl_va; c.x[30] = 0x02b20588
        lib.hle_perf_drawlist_sort_worldao_filter(ctypes.byref(c))
        assert lib.mock_get_dl_sort_last_n() == 8 and rd32(mem, dl_va + 0x3c) == 8
        # WorldAoMap LR == 0x0179fccc -> compacts 8 -> 4, preserving items[2], items[3], items[4], items[7]!
        c.x[0] = dl_va; c.x[30] = 0x0179fccc
        lib.hle_perf_drawlist_sort_worldao_filter(ctypes.byref(c))
        assert lib.mock_get_dl_sort_last_n() == 4 and rd32(mem, dl_va + 0x3c) == 4, (
            f"35d WorldAoMap filter expected 4 kept (4 culled), got {rd32(mem, dl_va + 0x3c)}"
        )
        assert [rd64(mem, arr_va + i * 8) for i in range(4)] == [items[2], items[3], items[4], items[7]]
        st35 = AcnhPerfStats()
        lib.acnh_perf_get_stats(ctypes.byref(st35))
        assert st35.worldao_clutter_culled == 4 and st35.dof_skips == 2 and st35.dof_runs == 2 and st35.bloom_skips >= 2 and st35.bloom_runs >= 1

        # 35d.4: Flyover worldao_cut_dist raised 24u -> 48u (dist=35u skips cut; dist=50u triggers cut!)
        wao_q5 = 0x186000; wpos_q5 = 0x186800
        ctypes.memset(mem_ptr + wao_q5, 0, 0x1000)
        for _ in range(12):  # Raise draws_ema >= 1150 (Flyover)
            f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 1400, 28_000_000)
        wrf32(mem, wpos_q5 + 0, 0.0); wrf32(mem, wpos_q5 + 8, 0.0)
        c.x[0] = wao_q5; c.x[1] = wpos_q5; lib.hle_perf_worldao_set_center(ctypes.byref(c))
        c.x[0] = wao_q5; lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st35)); cuts_pre = st35.worldao_cuts
        # Move 35u (>= 24u, < 48u) -> MUST NOT trigger cut in Flyover!
        f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 1400, 28_000_000)
        wrf32(mem, wpos_q5 + 0, 35.0)
        c.x[0] = wao_q5; c.x[1] = wpos_q5; lib.hle_perf_worldao_set_center(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st35))
        assert st35.worldao_cuts == cuts_pre, "35d Flyover worldao_cut_dist=48u should NOT cut at 35u!"
        # Move to 50u (>= 48u) -> triggers cut!
        f_q5 += 1; lib.acnh_perf_on_frame_end(f_q5, 1400, 28_000_000)
        wrf32(mem, wpos_q5 + 0, 50.0)
        c.x[0] = wao_q5; c.x[1] = wpos_q5; lib.hle_perf_worldao_set_center(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st35))
        assert st35.worldao_cuts == cuts_pre + 1, "35d Flyover worldao_cut_dist=48u MUST cut at 50u!"

        # 35d.5: Wave Q8 Rank 2.3 global 3D scene Cloth LOD 1 on low-draw CharaMake/Airport (draws=85, 20ms, origin 0,0,0)!
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        lib.mock_set_harness_core(1)
        for f_cm in range(1, 15):
            lib.acnh_perf_on_frame_end(f_cm, 85, 20_000_000)
        cl_cm, mc_cm, mdl_cm, _, _ = setup_cloth_actor(0x16c000, 1, 0x040e3578, 0.0, 0.0, 0x200)
        lib.acnh_perf_set_phive_cloth_mc_hint(mc_cm)
        c.x[0] = cl_cm; c.x[1] = mdl_cm; set_vf32(c, 0, 1.0/30.0)
        lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
        lib.acnh_perf_set_phive_cloth_mc_hint(0)
        assert lib.mock_get_pcloth_last_lod() == 1, "Rank 2.3 CharaMake/Airport (draws=85, origin) MUST get global Cloth LOD 1!"
        assert lib.acnh_perf_get_cloth_lod(1) == 0, "Cloth LOD must restore to 0 after solve!"

        print("[PASS] Test 35: Wave Q5/Q8 pack (ev=1 unlocks + Rank 2.2 Mode-A 15/10/6Hz, Rank 2.3 global Cloth LOD 1/2 + 0.002f eps 15/10Hz zero pending_dt, PutItem P0/P3, PanoramaEnv 0x0174d384, DoF/Bloom tail cuts, Flyover WAO 48u + 0x02ae3d90 clutter filter)")

        # ---- Test 36: Wave Q6 Pack (River PlanarRefl 0.25f clamp, Silent Plaza Bystander Mode A ev=1,
        #               Settled Stationary PlayerParts 15Hz Cloth zero-dt-banking, G1/G2/G4/G5!) ----
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        lib.mock_set_harness_core(1)
        c = make_cpu(); c.sp = 0x180000
        f_q6 = 0
        for _ in range(28):
            f_q6 += 1; lib.acnh_perf_on_frame_end(f_q6, 950, 38_000_000)
        assert lib.acnh_perf_dense_island_active()
        assert lib.acnh_perf_cpu_gov_level() >= 2
        lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0,
                                         1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        efm_slot = 0x81000; efm_obj = 0x82000
        wr64(mem, 0x0000f018, efm_slot); wr64(mem, efm_slot, efm_obj); wr64(mem, efm_obj + 0x1da0, 1)  # ev=1 Plaza!

        # 36a: Silent Cutscene Bystander Mode A in Plaza ev=1 (legacy fg_npc_30hz=0 rollback behavior):
        #      prio==3||4 + mc+0xdc0&2 stationary for >=3f at dist=2.5u (>1.5u) -> 15 Hz lockstep!
        #      dist<=1.5u, <3f settle, motion, or ANY active speaker signal -> 100% 30 Hz!
        lib.acnh_perf_apply_cfg_buf(b"fg_npc_30hz=0\n")
        mc_by, xf_by, mdl_by, act_by = setup_villager_msync(0x160000, 6, 2.5, 0x200)
        wrf32(mem, xf_by + 0x284, 2.5)
        nst_by   = 0x163900; react_by = 0x163d00; xl_by = 0x163e00; nact_by = 0x164000
        ctypes.memset(mem_ptr + nst_by, 0, 0x300)
        ctypes.memset(mem_ptr + react_by, 0, 0x40)
        ctypes.memset(mem_ptr + xl_by, 0, 0x380)
        ctypes.memset(mem_ptr + nact_by, 0, 0xac00)
        wr64(mem, act_by + 0x300, nst_by); wr32(mem, nst_by + 0x294, 4)     # EventFlow prio 4!
        wr32(mem, mc_by + 0xdc0, 2)                                          # EventFlow AS slot 1!
        wr64(mem, act_by + 0x310, react_by)
        wr64(mem, act_by + 0x80, xl_by)
        wr64(mem, act_by + 0x2f8, nact_by)
        wr32(mem, nact_by + 0x7768, 4); wr32(mem, nact_by + 0x7c10 + 0x18, 2)  # cTalkCast Mode::cDemoWaitHold (listener!)
        # Frames 1..2: settling (< 3 bit-identical frames) -> MUST stay 30 Hz!
        for _ in range(2):
            f_q6 += 1; lib.acnh_perf_on_frame_end(f_q6, 950, 38_000_000)
            assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_by, 0x200, False), "Bystander <3f settle must stay 30Hz!"
        # Frames 3..14 (12 frames): settled >= 3f -> Mode A 15 Hz lockstep (6/12 skips)!
        by_sk = 0
        for _ in range(12):
            f_q6 += 1; lib.acnh_perf_on_frame_end(f_q6, 950, 38_000_000)
            s_now = lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_by, 0x200, False)
            assert lib.acnh_perf_villager_mode_a_skipped(act_by) == s_now
            by_sk += int(s_now)
        assert by_sk == 6, f"36a silent Plaza bystander (prio=4, dc0&2, dist=2.5u) expected 6/12 skips, got {by_sk}"
        # Test prio == 3 as well -> still 15 Hz!
        wr32(mem, nst_by + 0x294, 3)
        by3_sk = 0
        for _ in range(6):
            f_q6 += 1; lib.acnh_perf_on_frame_end(f_q6, 950, 38_000_000)
            by3_sk += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_by, 0x200, False))
        assert by3_sk == 3, f"36a silent Plaza bystander prio=3 expected 3/6 skips, got {by3_sk}"
        # Active speaker shields (EACH forces instant 30 Hz!):
        speaker_cases = [
            ("react+8",      lambda: wr32(mem, react_by + 8, 1),          lambda: wr32(mem, react_by + 8, 0)),
            ("TalkMouth+24", lambda: wr32(mem, mc_by + 0xb9c, 1),         lambda: wr32(mem, mc_by + 0xb9c, 0)),
            ("TalkMouth+28", lambda: wr32(mem, mc_by + 0xba0, 1),         lambda: wr32(mem, mc_by + 0xba0, 0)),
            ("AS_slot7",     lambda: wr32(mem, mc_by + 0xdc0, 0x82),      lambda: wr32(mem, mc_by + 0xdc0, 2)),
            ("anim_evt46b9", lambda: mem.__setitem__(mc_by + 0x46b9, 1),  lambda: mem.__setitem__(mc_by + 0x46b9, 0)),
            ("xlink_2e0",    lambda: mem.__setitem__(xl_by + 0x2e0, 1),   lambda: mem.__setitem__(xl_by + 0x2e0, 0)),
            ("xlink_345",    lambda: mem.__setitem__(xl_by + 0x345, 1),   lambda: mem.__setitem__(xl_by + 0x345, 0)),
            ("cTalkTurn",    lambda: wr32(mem, nact_by + 0x7c10 + 0x18, 3), lambda: wr32(mem, nact_by + 0x7c10 + 0x18, 2)),
        ]
        for label, arm, disarm in speaker_cases:
            arm()
            for _ in range(2):
                f_q6 += 1; lib.acnh_perf_on_frame_end(f_q6, 950, 38_000_000)
                assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_by, 0x200, False), (
                    f"36a active speaker shield ({label}) MUST stay 30 Hz!"
                )
            disarm()
        # Any position move resets streak -> frames 1..2 stay 30 Hz!
        wrf32(mem, xf_by + 0x278, 2.6); wrf32(mem, xf_by + 0x284, 2.6); wrf32(mem, mdl_by + 0x244, 2.6)
        for _ in range(2):
            f_q6 += 1; lib.acnh_perf_on_frame_end(f_q6, 950, 38_000_000)
            assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_by, 0x200, False), "Move must reset bystander streak!"
        # In ev=0 (normal gameplay), prio==3 + mc+0xdc0&2 STILL blocked at 30 Hz!
        wr64(mem, efm_obj + 0x1da0, 0)
        for _ in range(4):
            f_q6 += 1; lib.acnh_perf_on_frame_end(f_q6, 950, 38_000_000)
            assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_by, 0x200, False), "ev=0 dialogue prio=3 MUST stay 30Hz!"
        wr64(mem, efm_obj + 0x1da0, 1)
        lib.acnh_perf_apply_cfg_buf(b"fg_npc_30hz=1\n")

        # 36b: Settled Stationary PlayerPartsHair (pid=124, vt=0x040e6488) & PlayerPartsTops (pid=116, vt=0x040e6920)
        #      15 Hz Cloth WITHOUT banking pending_dt + instant 30 Hz wake on move/turn/velocity!
        cl_ph, mc_ph, mdl_ph, act_ph, xf_ph = setup_cloth_actor(0x170000, 124, 0x040e6488, 3.0, 0.0, 0x200)
        cl_pt, mc_pt, mdl_pt, act_pt, xf_pt = setup_cloth_actor(0x174000, 116, 0x040e6920, 3.0, 0.0, 0x200)
        # Attach PlayerPartsHair to parent PlayerActor so parent velocity wake is also verified!
        p_mdl = 0x178000; p_amgr = 0x178400; p_cb = 0x178600; p_mc = 0x178800; p_act = 0x179200; p_xf = 0x179600
        ctypes.memset(mem_ptr + 0x178000, 0, 0x2000)
        mem[mc_ph + 0xdd0] = 1; wr64(mem, mc_ph + 0xdc0, p_mdl)
        wr64(mem, p_mdl + 0x50, p_amgr); wr64(mem, p_amgr + 0xc0, p_cb)
        wr64(mem, p_cb + 0x00, 0x04022558); wr64(mem, p_cb + 0x08, p_mc)
        wr64(mem, p_mc + 0x8a8, p_mdl); wr64(mem, p_mc + 0x48, p_act)
        wr64(mem, p_act + 0x00, 0x040e3578); wr32(mem, p_act + 0x15c, 1); wr64(mem, p_act + 0x68, p_xf)
        wrf32(mem, p_xf + 0x278, 3.0); wrf32(mem, p_xf + 0x284, 3.0); wrf32(mem, p_mdl + 0x244, 3.0)
        # Settle 5 frames (1 capture + 4 identical solves -> idle_solves == 4) -> all 5 MUST run 30 Hz!
        pre_pp = lib.mock_get_pcloth_calls()
        for _ in range(5):
            f_q6 += 1; lib.acnh_perf_on_frame_end(f_q6, 950, 38_000_000)
            for cl_t, mc_t, mdl_t in ((cl_ph, mc_ph, mdl_ph), (cl_pt, mc_pt, mdl_pt)):
                lib.acnh_perf_set_phive_cloth_mc_hint(mc_t)
                c.x[0] = cl_t; c.x[1] = mdl_t; set_vf32(c, 0, 1.0/30.0)
                lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
                lib.acnh_perf_set_phive_cloth_mc_hint(0)
        assert lib.mock_get_pcloth_calls() == pre_pp + 10, "PlayerParts must run all 5 settle frames at 30 Hz!"
        # Next 10 frames: Wave U Fix #1 — when !can_reproject, settled PlayerParts MUST NOT pure-skip
        # (both will_skip and try_skip_fast return False, and hle_perf_phive_cloth_calc runs Havok 10/10 at 1/30s)!
        ph_runs = pt_runs = 0
        for _ in range(10):
            f_q6 += 1; lib.acnh_perf_on_frame_end(f_q6, 950, 38_000_000)
            for cl_t, mc_t, mdl_t, is_hair in ((cl_ph, mc_ph, mdl_ph, True), (cl_pt, mc_pt, mdl_pt, False)):
                pred = lib.acnh_perf_will_skip_phive_cloth(mem_ptr, cl_t, mc_t)
                fast = lib.acnh_perf_try_skip_phive_cloth_fast(mem_ptr, cl_t, mc_t, 1.0/30.0)
                assert not pred and not fast, "36b/Wave U !can_reproject PlayerParts MUST NOT pure-skip!"
                b_c = lib.mock_get_pcloth_calls()
                lib.acnh_perf_set_phive_cloth_mc_hint(mc_t)
                c.x[0] = cl_t; c.x[1] = mdl_t; set_vf32(c, 0, 1.0/30.0)
                lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
                lib.acnh_perf_set_phive_cloth_mc_hint(0)
                assert lib.mock_get_pcloth_calls() == b_c + 1
                assert math.isclose(lib.mock_get_pcloth_last_dt(), 1.0/30.0, rel_tol=1e-5), (
                    f"PlayerParts MUST NOT bank pending_dt! got {lib.mock_get_pcloth_last_dt()}"
                )
                if is_hair: ph_runs += 1
                else: pt_runs += 1
        assert ph_runs == 10 and pt_runs == 10, f"36b/Wave U !can_reproject PlayerParts expected 10/10 Havok each, got {ph_runs}/{pt_runs}"
        # Instant 30 Hz wake on parent Player velocity (pact+0x2bc != 0) AND on 1-ULP root matrix turn!
        wrf32(mem, p_act + 0x2bc, 0.25)
        f_q6 += 1; lib.acnh_perf_on_frame_end(f_q6, 950, 38_000_000)
        assert not lib.acnh_perf_will_skip_phive_cloth(mem_ptr, cl_ph, mc_ph), "Player velocity MUST wake Hair cloth immediately!"
        wrf32(mem, p_act + 0x2bc, 0.0)
        # Rotate Tops root matrix by tiny amount -> instant wake on BOTH odd & even frames!
        for k in range(3):
            f_q6 += 1; lib.acnh_perf_on_frame_end(f_q6, 950, 38_000_000)
            wrf32(mem, mdl_pt + 0x238, 1.0 - 0.001 * (k + 1))
            assert not lib.acnh_perf_will_skip_phive_cloth(mem_ptr, cl_pt, mc_pt), "Player turn MUST wake Tops cloth immediately!"
            b_c = lib.mock_get_pcloth_calls()
            lib.acnh_perf_set_phive_cloth_mc_hint(mc_pt)
            c.x[0] = cl_pt; c.x[1] = mdl_pt; set_vf32(c, 0, 1.0/30.0)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
            lib.acnh_perf_set_phive_cloth_mc_hint(0)
            assert lib.mock_get_pcloth_calls() == b_c + 1
            assert math.isclose(lib.mock_get_pcloth_last_dt(), 1.0/30.0, rel_tol=1e-5)

        # 36c: G1 Extended acnh_perf_should_skip_flat_terrain_shadow (recessed FldUnitRiver banks + far/offscreen L1-3 plateaus!)
        assert lib.acnh_perf_should_skip_flat_terrain_shadow(0.0, 0.0, 7.071, True, 20.0), "L0 flat ground should skip shadow"
        assert lib.acnh_perf_should_skip_flat_terrain_shadow(0.0, -12.0, 7.071, True, 20.0), "L0 riverbed should skip shadow"
        assert lib.acnh_perf_should_skip_flat_terrain_shadow(0.0, -5.5, 9.2, True, 20.0), "G1.1 recessed FldUnitRiver bank slab should skip shadow"
        assert not lib.acnh_perf_should_skip_flat_terrain_shadow(0.0, -7.4, 10.4, True, 20.0), "Cliff-like radius/local_y must KEEP shadow!"
        assert not lib.acnh_perf_should_skip_flat_terrain_shadow(15.0, -7.4, 10.4, True, 60.0), "FldUnitCliff wall must KEEP shadow!"
        assert not lib.acnh_perf_should_skip_flat_terrain_shadow(15.0, -14.0, 15.0, True, 60.0), "FldUnitFall waterfall must KEEP shadow!"
        assert not lib.acnh_perf_should_skip_flat_terrain_shadow(15.0, 0.0, 7.071, True, 17.0), "Near on-screen L1 plateau (nz<=18) must KEEP shadow!"
        assert lib.acnh_perf_should_skip_flat_terrain_shadow(15.0, 0.0, 7.071, True, 19.0), "Wave Q9 D6 far on-screen L1 plateau (nz>18) should skip shadow!"
        assert lib.acnh_perf_should_skip_flat_terrain_shadow(30.0, 0.1, 7.071, False, 10.0), "G1.2 off-screen L2 plateau (!main_vis) should skip shadow!"

        print("[PASS] Test 36: Wave Q6 pack (River PlanarRefl default OFF + 0.25f clamp, Silent Plaza Bystander Mode A ev=1 + speaker shields, Settled PlayerParts 15Hz zero-dt-banking + instant wake, G1/G2/G4/G5)")

        # ---- Test 37: Wave Q12 Pack (512-Entry Per-Core T1-Static Bypass, max_cam_move=3.0, far_walk=40u, Shadow-Caster Cull Tightening) ----
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(0)
        ctypes.memset(mem_ptr, 0, 0x1c0000)
        c = make_cpu(); c.sp = 0x180000
        f_q12 = 0
        for _ in range(30):
            f_q12 += 1
            lib.acnh_perf_on_frame_end(f_q12, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        for _ in range(3):
            f_q12 += 1
            lib.acnh_perf_on_frame_end(f_q12, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)

        # 37a: 512-entry per-core T1-static mc_va cache + acnh_perf_try_t1_static_mc_fast()!
        mc_vt_q12 = 0x110000
        wr64(mem, mc_vt_q12 + 0x1b8, 0x01044c70)
        wr64(mem, mc_vt_q12 + 0x1c0, 0x01044d00)
        wr64(mem, mc_vt_q12 + 0x1d0, 0x010455a0)
        xf_vt_q12 = 0x110400
        wr64(mem, xf_vt_q12 + 0x188, 0x0102e580)
        wr64(mem, xf_vt_q12 + 0x190, 0x010262f0)

        def setup_t1_mc(slot_idx):
            base = 0x112000 + slot_idx * 0x4000
            mc_v  = base + 0x0000
            act_v = base + 0x0a00
            xf_v  = base + 0x0e00
            mdl_v = base + 0x1200
            cb_v  = base + 0x1600
            am_v  = base + 0x1a00
            p890  = base + 0x1c00
            ctypes.memset(mem_ptr + base, 0, 0x2000)
            wr64(mem, mc_v + 0x00, mc_vt_q12)
            wr64(mem, mc_v + 0x48, act_v)
            wr32(mem, mc_v + 0x170, 0xFFFFFFFF)
            wr64(mem, mc_v + 0x890, p890)
            wr64(mem, mc_v + 0x8a8, mdl_v)
            wr32(mem, mc_v + 0x8f8, 0x202)
            wr64(mem, p890 + 0x00, 0x0415a000)
            wr64(mem, act_v + 0x68, xf_v)
            wr64(mem, xf_v + 0x00, xf_vt_q12)
            px = float(slot_idx + 1) * 7.5
            wrf32(mem, xf_v + 0x278, px); wrf32(mem, xf_v + 0x27c, 0.0); wrf32(mem, xf_v + 0x280, 12.0)
            wrf32(mem, xf_v + 0x2a0, 1.0); wrf32(mem, xf_v + 0x2a4, 1.0); wrf32(mem, xf_v + 0x2a8, 1.0)
            wr64(mem, mdl_v + 0x50, am_v)
            wr64(mem, mdl_v + 0x58, cb_v)
            wrf32(mem, mdl_v + 0x238, 1.0); wrf32(mem, mdl_v + 0x24c, 1.0); wrf32(mem, mdl_v + 0x260, 1.0)
            wrf32(mem, mdl_v + 0x244, px); wrf32(mem, mdl_v + 0x254, 0.0); wrf32(mem, mdl_v + 0x264, 12.0)
            wrf32(mem, mdl_v + 0x268, 1.0); wrf32(mem, mdl_v + 0x26c, 1.0); wrf32(mem, mdl_v + 0x270, 1.0)
            wrf32(mem, mdl_v + 0x274, 1.0); wrf32(mem, mdl_v + 0x278, 1.0); wrf32(mem, mdl_v + 0x27c, 1.0)
            mem[mdl_v + 0x280] = 0
            # Idle standard ModelCalcCallback (0x0415a640)
            wr64(mem, cb_v + 0x00, 0x0415a640)
            wr64(mem, cb_v + 0x18, 0x0415a510)
            return mc_v, act_v, xf_v, mdl_v, cb_v, am_v, p890

        t1_objs = [setup_t1_mc(i) for i in range(3)]
        # Before warmup / populate: fast bypass must miss cleanly
        for mc_v, *_ in t1_objs:
            assert not lib.acnh_perf_try_t1_static_mc_fast(ctypes.byref(c), mc_v)
        # Warm up 8 frames + 1 T1-skip frame for ALL 3 models back-to-back on Core 0
        for _ in range(9):
            f_q12 += 1
            lib.acnh_perf_on_frame_end(f_q12, 950, 38_000_000)
            for mc_v, _, xf_v, *_ in t1_objs:
                c.x[0] = mc_v; c.x[1] = xf_v
                lib.hle_perf_model_sync_transform(ctypes.byref(c))
        f_q12 += 1
        lib.acnh_perf_on_frame_end(f_q12, 950, 38_000_000)
        for mc_v, _, xf_v, *_ in t1_objs:
            c.x[0] = mc_v; c.x[1] = xf_v
            lib.hle_perf_model_sync_transform(ctypes.byref(c))
        # Old 1-entry scalar ONLY remembers t1_objs[2], while new 512-entry cache hits ALL 3!
        assert not lib.acnh_perf_last_msync_was_t1_static(t1_objs[0][0])
        assert lib.acnh_perf_last_msync_was_t1_static(t1_objs[2][0])
        f_q12 += 1
        lib.acnh_perf_on_frame_end(f_q12, 950, 38_000_000)
        # Seed [cb+0x174] = 1 on first model to prove fast bypass clears it bit-exactly!
        wr32(mem, t1_objs[0][4] + 0x174, 1)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        ms_pre = st.msync_skips
        for mc_v, *_ in t1_objs:
            assert lib.acnh_perf_try_t1_static_mc_fast(ctypes.byref(c), mc_v), (
                f"37a 512-entry T1-static fast bypass missed for mc={hex(mc_v)}!"
            )
            assert lib.acnh_perf_was_mc_skipped_this_frame(mc_v) == 1
        assert rd32(mem, t1_objs[0][4] + 0x174) == 0, "37a fast bypass failed to clear [cb+0x174]!"
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.msync_skips == ms_pre + 3
        # Per-core isolation: Core 1 must NOT see Core 0's entries!
        lib.acnh_perf_test_set_core_id(1)
        assert not lib.acnh_perf_try_t1_static_mc_fast(ctypes.byref(c), t1_objs[0][0])
        lib.acnh_perf_test_set_core_id(0)
        # Every 0-ULP safety guard must reject cleanly!
        mc0, _, xf0, mdl0, cb0, am0, p890_0 = t1_objs[0]
        # (1) mc_flags missing 0x202 -> miss (without destroying cache slot)
        wr32(mem, mc0 + 0x8f8, 0x200)
        assert not lib.acnh_perf_try_t1_static_mc_fast(ctypes.byref(c), mc0)
        wr32(mem, mc0 + 0x8f8, 0x202)
        assert lib.acnh_perf_try_t1_static_mc_fast(ctypes.byref(c), mc0)
        # (2) dirty bit, pos, rot, scale, anim_mgr active, cb active, p890 change -> miss!
        def reprime_mc0():
            c.x[0] = mc0; c.x[1] = xf0
            lib.hle_perf_model_sync_transform(ctypes.byref(c))
            assert lib.acnh_perf_try_t1_static_mc_fast(ctypes.byref(c), mc0)
        for guard_name, mut, restore in (
            ("mdl_dirty",  lambda: mem.__setitem__(mdl0 + 0x280, 1),          lambda: mem.__setitem__(mdl0 + 0x280, 0)),
            ("xf_pos",     lambda: wrf32(mem, xf0 + 0x278, 99.0),             lambda: wrf32(mem, xf0 + 0x278, 7.5)),
            ("xf_rot",     lambda: wr32(mem, xf0 + 0x2b4, 0x10000000),        lambda: wr32(mem, xf0 + 0x2b4, 0)),
            ("xf_scale",   lambda: wrf32(mem, xf0 + 0x2a0, 2.0),              lambda: wrf32(mem, xf0 + 0x2a0, 1.0)),
            ("anim_pnd",   lambda: mem.__setitem__(am0 + 0xed, 1),            lambda: mem.__setitem__(am0 + 0xed, 0)),
            ("cb_active",  lambda: mem.__setitem__(cb0 + 0x171, 1),           lambda: mem.__setitem__(cb0 + 0x171, 0)),
            ("p890_hash",  lambda: wr32(mem, p890_0 + 0x00, 0x0415ffff),      lambda: wr32(mem, p890_0 + 0x00, 0x0415a000)),
        ):
            mut()
            assert not lib.acnh_perf_try_t1_static_mc_fast(ctypes.byref(c), mc0), (
                f"37a T1-static guard '{guard_name}' failed to reject!"
            )
            restore()
            reprime_mc0()
        # (3) Scene change invalidates via cam_cut_epoch O(1)!
        lib.acnh_perf_notify_scene_change()
        for _ in range(15):
            f_q12 += 1; lib.acnh_perf_on_frame_end(f_q12, 950, 38_000_000)
        assert not lib.acnh_perf_try_t1_static_mc_fast(ctypes.byref(c), mc0)

        # 37b: Off-cam max_cam_move raised 1.50f -> 3.00f for idle_putitem + Tier-A!
        act_p3 = 0x124000; xf_p3 = 0x124a00; mc_p3 = 0x125000; mdl_p3 = 0x125a00
        ctypes.memset(mem_ptr + 0x124000, 0, 0x3000)
        wr64(mem, act_p3 + 0x00, 0x04073948)  # idle PutItem
        wr64(mem, act_p3 + 0x60, mc_p3); wr64(mem, act_p3 + 0x68, xf_p3)
        wr32(mem, act_p3 + 0x150, 1); wr32(mem, act_p3 + 0x15c, 14)
        wr32(mem, act_p3 + 0x8e8, 0)
        wr64(mem, mc_p3 + 0x8a8, mdl_p3); wr32(mem, mc_p3 + 0x8b0, 0); wr32(mem, mc_p3 + 0x8f8, 0)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 5.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-5.0)
        for _ in range(3):
            f_q12 += 1; lib.acnh_perf_on_frame_end(f_q12, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 5.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-5.0)
        wrf32(mem, xf_p3 + 0x280, 16.0); wrf32(mem, xf_p3 + 0x28c, 16.0); wrf32(mem, mdl_p3 + 0x264, 16.0)
        for _ in range(9):
            f_q12 += 1; lib.acnh_perf_on_frame_end(f_q12, 950, 38_000_000)
            lib.acnh_perf_should_skip_actor_phase(mem_ptr, act_p3, 3)
        # cam_move = 2.50f (< 3.00f) -> skips P3 at 10 Hz (6/9)!
        p3_25_sk = 0
        for k in range(9):
            f_q12 += 1; lib.acnh_perf_on_frame_end(f_q12, 950, 38_000_000)
            cx = 2.50 * (k & 1)
            lib.acnh_perf_update_live_camera(cx, 0.0, 5.0, cx, 0.0, 0.0, 1,0,0,-cx, 0,1,0,0, 0,0,1,-5.0)
            p3_25_sk += int(lib.acnh_perf_should_skip_actor_phase(mem_ptr, act_p3, 3))
        assert p3_25_sk == 6, f"37b off_cam idle PutItem @ cam_move=2.50 expected 6/9 P3 skips, got {p3_25_sk}"
        # cam_move = 3.20f (>= 3.00f) -> wakes immediately to 30 Hz (0/6)!
        p3_32_sk = 0
        for k in range(6):
            f_q12 += 1; lib.acnh_perf_on_frame_end(f_q12, 950, 38_000_000)
            cx = 3.20 * ((k + 1) & 1)
            lib.acnh_perf_update_live_camera(cx, 0.0, 5.0, cx, 0.0, 0.0, 1,0,0,-cx, 0,1,0,0, 0,0,1,-5.0)
            p3_32_sk += int(lib.acnh_perf_should_skip_actor_phase(mem_ptr, act_p3, 3))
        assert p3_32_sk == 0, f"37b off_cam idle PutItem @ cam_move=3.20 expected 0/6 P3 skips, got {p3_32_sk}"

        # 37c: far_walk lowered 140u -> 40u (1600.0f) for walking Villagers + near (<40u) flat-ground cosmetic stagger!
        # Ramp cpu_gov >= 2
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        for _ in range(30):
            f_q12 += 1; lib.acnh_perf_on_frame_end(f_q12, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        assert lib.acnh_perf_cpu_gov_level() >= 2
        efm_slot_q12 = 0x128000; efm_q12 = 0x128400
        wr64(mem, 0x042d3d98 if 0x042d3d98 < 0x200000 else 0x128200, 0)
        # Walking Villager on flat ground: [act+0xa0]->[+0x178]=1, [+0x4fe4]=1.0f
        act_w = 0x129000; xf_w = 0x129a00; mc_w = 0x12a000; pa0_w = 0x130000
        ctypes.memset(mem_ptr + 0x129000, 0, 0xd000)
        wr64(mem, act_w + 0x00, 0x040d58a0)
        wr64(mem, act_w + 0x60, mc_w); wr64(mem, act_w + 0x68, xf_w); wr64(mem, act_w + 0xa0, pa0_w)
        wr32(mem, act_w + 0x150, 1); wr32(mem, act_w + 0x15c, 6)
        wrf32(mem, xf_w + 0x290, 0.25)  # Walking (non-stationary!)
        mem[pa0_w + 0x178] = 1; wrf32(mem, pa0_w + 0x4fe4, 1.0)
        # Place visible on-screen at z=-42 (dist_at=42u >= 40u, nz=92 > 0, vx=0 -> NOT off_cam!; legacy fg_npc_30hz=0):
        lib.acnh_perf_apply_cfg_buf(b"fg_npc_30hz=0\n")
        wrf32(mem, xf_w + 0x280, -42.0)
        fw_ma_sk = 0; fw_as_sk = 0; fw_dt_sum = 0.0
        dt_w = ctypes.c_float(0.0)
        for _ in range(10):
            f_q12 += 1; lib.acnh_perf_on_frame_end(f_q12, 950, 38_000_000)
            fw_ma_sk += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_w, 0x200, False))
            if lib.acnh_perf_villager_as_conserved_dt(mem_ptr, act_w, 0x200, 1.0/30.0, ctypes.byref(dt_w)):
                fw_as_sk += 1
            else:
                fw_dt_sum += dt_w.value
        assert fw_ma_sk == 5, f"37c far_walk=42u (>=40u) visible walking Villager expected 5/10 Mode-A skips, got {fw_ma_sk}"
        assert fw_as_sk == 5, f"37c far_walk=42u (>=40u) visible walking Villager expected 5/10 AS skips, got {fw_as_sk}"
        assert math.isclose(fw_dt_sum, 10.0/30.0, rel_tol=1e-4), f"37c conserved 2*dt drifted: {fw_dt_sum}"
        # Move closer to z=-7 (dist_at=7u < 8u Wave Q17 boundary, visible on-screen!):
        # Mode-A (allow_moving=False) & AS stay 100% 30 Hz (0/10 skips), while flat-ground cosmetics (allow_moving=True) stagger 15 Hz (5/10)!
        wrf32(mem, xf_w + 0x280, -7.0)
        # Flush any 1-frame banked AS dt first
        f_q12 += 1; lib.acnh_perf_on_frame_end(f_q12, 950, 38_000_000)
        lib.acnh_perf_villager_as_conserved_dt(mem_ptr, act_w, 0x200, 1.0/30.0, ctypes.byref(dt_w))
        nw_ma_sk = nw_as_sk = nw_cos_sk = 0
        for _ in range(10):
            f_q12 += 1; lib.acnh_perf_on_frame_end(f_q12, 950, 38_000_000)
            nw_ma_sk  += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_w, 0x200, False))
            nw_as_sk  += int(lib.acnh_perf_villager_as_conserved_dt(mem_ptr, act_w, 0x200, 1.0/30.0, ctypes.byref(dt_w)))
            nw_cos_sk += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_w, 0x200, True))
        assert nw_ma_sk == 0 and nw_as_sk == 0, f"37c near_walk=7u (<8u) must stay 30Hz Mode-A/AS, got {nw_ma_sk}/{nw_as_sk}"
        assert nw_cos_sk == 5, f"37c near_walk=7u (<8u) flat-ground cosmetic stagger expected 5/10, got {nw_cos_sk}"
        # Hard shields at dist=45u: Player (pid=1) & speaking Villager (TalkMouth) -> 0 skips!
        wrf32(mem, xf_w + 0x280, -45.0)
        wr32(mem, act_w + 0x15c, 1)
        for _ in range(4):
            f_q12 += 1; lib.acnh_perf_on_frame_end(f_q12, 950, 38_000_000)
            assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_w, 0x200, False)
            assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_w, 0x200, True)
        wr32(mem, act_w + 0x15c, 6); wr32(mem, mc_w + 0xba0, 1)
        for _ in range(4):
            f_q12 += 1; lib.acnh_perf_on_frame_end(f_q12, 950, 38_000_000)
            assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_w, 0x200, False)
            assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_w, 0x200, True)
        wr32(mem, mc_w + 0xba0, 0)
        lib.acnh_perf_apply_cfg_buf(b"fg_npc_30hz=1\n")

        # 37d: Safe Shadow-Caster Prop Cull Tightening (<5.0u @ >22u, <8.0u @ >45u @ gov3) + WorldCurve invariance + Shields!
        # Live camera at eye=(0,0,530), at=(0,0,500) -> cam_dist=30u (shifted by +500u WorldCurve z_off!),
        # while frustum fr_q12 is in curved-world space: eye'=(0,0,30), at'=(0,0,0) -> nz = 30 - z!
        lib.acnh_perf_update_live_camera(0.0, 0.0, 530.0, 0.0, 0.0, 500.0, 1,0,0,0, 0,1,0,0, 0,0,1,-530.0)
        fr_q12 = 0x140000
        ctypes.memset(mem_ptr + fr_q12, 0, 0x180)
        wrf32(mem, fr_q12 + 0x00, 1.0); wrf32(mem, fr_q12 + 0x14, 1.0)
        wrf32(mem, fr_q12 + 0x28, 1.0); wrf32(mem, fr_q12 + 0x2c, -30.0); wrf32(mem, fr_q12 + 0xe4, 300.0)
        # Object at curved-world (x, 0, 10): nz = 20u (<= 22u Q16 far-horizon!), dz_at = 20 - 30 = -10u!
        #   - x=32 -> dist_at = sqrt(32^2 + 10^2) = 33.53u (> 22u, <= 36u):
        #       spr=3.0 (< 5.0u) -> CULLED in far_horizon_shadow & offscreen_shadow!
        #       spr=6.5 & spr=8.0 (near/mid trees < 9.0u within <= 36u) -> KEPT!
        assert lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr_q12, 32.0, 0.0, 10.0, 3.0), "37d <3.5u @ 33.5u must cull!"
        assert lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr_q12, 32.0, 0.0, 10.0, 3.0), "37d offscreen <3.5u @ 33.5u must cull!"
        assert not lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr_q12, 32.0, 0.0, 10.0, 6.5), "37d <9.0u @ 33.5u (<=36u) must keep!"
        assert not lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr_q12, 32.0, 0.0, 10.0, 8.0), "37d/W5.6 near tree spr=8.0 @ 33.5u (<=36u) must keep!"
        assert not lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr_q12, 32.0, 0.0, 10.0, 8.0), "37d/W5.6 offscreen near tree spr=8.0 @ 33.5u (<=36u) must keep!"
        #   - x=18, z=10 -> dist_at = sqrt(18^2 + 10^2) = 20.59u (<= 22u at gov==3):
        #       spr=3.0 -> KEPT!
        #   - x=23, z=10 -> dist_at = 25.08u (> 22u at gov==3, <= 36u):
        #       spr=4.5 (< 5.0u) -> CULLED at gov==3!
        assert not lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr_q12, 18.0, 0.0, 10.0, 3.0), "37d <5.0u @ 20.6u (<=22u) must keep!"
        assert lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr_q12, 23.0, 0.0, 10.0, 4.5), "37d/Q13 <5.0u @ 25.1u (>22u @ gov3) must cull!"
        #   - x=36, z=10 -> nz=20 (<= 22u!), dist_at = sqrt(36^2 + 10^2) = 37.36u (> 36u at gov==3):
        #       spr=6.5 & spr=8.0 (5.0 <= spr < 9.0 distant static medium props/trees > 36u) -> CULLED!
        #       spr=9.0, 10.5, 15.0 (buildings/tents/bridges/cliffs >= 9.0u) -> 100% SHIELDED!
        assert lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr_q12, 36.0, 0.0, 10.0, 6.5), "37d/W5.6 <9.0u @ 37.4u (>36u @ gov3) must cull!"
        assert lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr_q12, 36.0, 0.0, 10.0, 6.5), "37d/W5.6 offscreen <9.0u @ 37.4u must cull!"
        assert lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr_q12, 36.0, 0.0, 10.0, 8.0), "37d/W5.6 distant tree spr=8.0 @ 37.4u (>36u) must cull!"
        assert lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr_q12, 36.0, 0.0, 10.0, 8.0), "37d/W5.6 offscreen distant tree spr=8.0 @ 37.4u (>36u) must cull!"
        for big_r in (9.0, 10.5, 15.0):
            assert not lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr_q12, 56.0, 0.0, 10.0, big_r), (
                f"37d/W5.6 protected >=9.0u caster (spr={big_r}) MUST NEVER be culled by cam-target rule!"
            )
            assert not lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr_q12, 56.0, 0.0, 10.0, big_r), (
                f"37d/W5.6 offscreen protected >=9.0u caster (spr={big_r}) MUST NEVER be culled by cam-target rule!"
            )
        # Wave W5.6: gov3 offscreen horizon_base for spr <= 9.0f tightened 24.0f -> 18.0f (18 + 8.5 = 26.5u)!
        # z = 4 -> nz = 26.0 (<= 26.5, dist_at = 4 <= 36) -> KEPT; z = 3 -> nz = 27.0 (> 26.5, dist_at = 3 <= 36) -> CULLED!
        assert not lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr_q12, 0.0, 0.0, 4.0, 8.5), "37d/W5.6 offscreen spr<=9 @ nz=26.0 (<=18+8.5) must keep!"
        assert lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr_q12, 0.0, 0.0, 3.0, 8.5), "37d/W5.6 offscreen spr<=9 @ nz=27.0 (>18+8.5) must cull!"
        # Behind camera eye (z=35 -> nz=-5 <= 0, dist_at=35u > 22u): small_shadow closes the nz in [-18, 0] gap for spr=3.0!
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr_q12, 0.0, 0.0, 35.0, 3.0), (
            "37d behind-cam small prop (<5.0u @ dist_at=35u, nz=-5) must cull!"
        )
        # Player at curved-world cam.at (0, 0, 0 -> nz=50, dist_at=0) -> NEVER culled!
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr_q12, 0.0, 0.0, 0.0, 5.827)
        # Safety invariants: gate_depth_shadow=false, gate_skydome=false; Real Wii U defaults gate_planar_refl=True (gov>=3 only)!
        assert lib.mock_get_gate_planar_refl(), "Wave R2 C1: Real Wii U gate_planar_refl defaults True!"
        assert not lib.acnh_perf_is_shadow_skipped(), "gate_depth_shadow MUST stay False (30 Hz shadows)!"

        print("[PASS] Test 37: Wave Q12 pack (512-entry per-core T1-static mc_va bypass + 0-ULP guards, off_cam max_cam_move=3.0, far_walk=40u + near flat cosmetic split, WorldCurve-invariant shadow-caster prop cull + >=8.0u/Player shields)")

        # ---- Test 38: Wave Q13 Pack (WeatherBB 1-frame ordering fix, Off-Screen T1 Bypass,
        #               Tier-2B Distant Wind-Prop Cadence, PhiveCloth bit-17 Unity-Scale + Steady-Walk 15 Hz,
        #               WorldField & ModelUnitNW Day-1 Clutter Curves + Foreground <=1.8f & >=7.0f Shields,
        #               DepthShadow gov>=3 Tighten & acnh_perf_get_cam_dist) ----
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_apply_cfg_buf(b"gate_weather_bb=1\n")
        c = make_cpu()
        # Ramp to dense Island gov == 3
        f_q13 = 0
        for _ in range(50):
            f_q13 += 1
            lib.acnh_perf_on_frame_end(f_q13, 950, 38_000_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 3

        # 38a: acnh_perf_gate_weather_bb 1-frame ordering fix (Step #4 wbb runs BEFORE Step #8 wthr!)
        w_obj = 0x10000
        wr32(mem, w_obj + 0x651d8, 20261211)
        mem[w_obj + 0x651dc] = 14
        wrf32(mem, w_obj + 0x653cc, 1.5)
        wbb_pre = lib.mock_get_wthr_bb_calls()
        wth_pre = lib.mock_get_weather_calls()
        # Frame 0: wbb runs (first run), then wthr runs (first run)
        f_q13 += 1; lib.acnh_perf_on_frame_end(f_q13, 950, 38_000_000)
        c.x[0] = 0x20000; lib.acnh_perf_gate_weather_bb(ctypes.byref(c))
        c.x[0] = w_obj;   lib.acnh_perf_gate_weather_clear(ctypes.byref(c))
        # Next 20 frames in real Wii U order (wbb BEFORE wthr): wthr skips 4/5 -> wbb skips ~15-16/20 (lockstep!)
        for _ in range(20):
            f_q13 += 1; lib.acnh_perf_on_frame_end(f_q13, 950, 38_000_000)
            c.x[0] = 0x20000; lib.acnh_perf_gate_weather_bb(ctypes.byref(c))
            c.x[0] = w_obj;   lib.acnh_perf_gate_weather_clear(ctypes.byref(c))
        wbb_runs = lib.mock_get_wthr_bb_calls() - wbb_pre
        wth_runs = lib.mock_get_weather_calls() - wth_pre
        assert wth_runs == 3, f"38a wthr gov>=3 (3Hz) expected 3 runs in 21 frames, got {wth_runs}"
        assert wbb_runs <= 4, f"38a wbb (before wthr) expected <=4 runs (lockstepped ~85% skip), got {wbb_runs}"
        # Wind gust triggers wthr run -> next frame's wbb MUST refresh immediately!
        wrf32(mem, w_obj + 0x653cc, 4.0)
        f_q13 += 1; lib.acnh_perf_on_frame_end(f_q13, 950, 38_000_000)
        c.x[0] = w_obj; lib.acnh_perf_gate_weather_clear(ctypes.byref(c))
        wbb_b = lib.mock_get_wthr_bb_calls()
        f_q13 += 1; lib.acnh_perf_on_frame_end(f_q13, 950, 38_000_000)
        c.x[0] = 0x20000; lib.acnh_perf_gate_weather_bb(ctypes.byref(c))
        lib.acnh_perf_test_set_core_id(1)
        lib.mock_set_harness_core(1)
        mc_o = 0x142000; vt_o = 0x143000; act_o = 0x143400; xf_o = 0x143800; xf_vt_o = 0x143e00; mdl_o = 0x144000; p890_o = 0x144400
        ctypes.memset(mem_ptr + mc_o, 0, 0x3000)
        wr64(mem, vt_o + 0x1b8, 0x01044c70); wr64(mem, vt_o + 0x1c0, 0x01044d00); wr64(mem, vt_o + 0x1d0, 0x010455a0)
        wr64(mem, xf_vt_o + 0x188, 0x0102e580); wr64(mem, xf_vt_o + 0x190, 0x010262f0)
        wr64(mem, mc_o + 0x00, vt_o); wr64(mem, mc_o + 0x48, act_o); wr64(mem, mc_o + 0x890, p890_o); wr64(mem, mc_o + 0x8a8, mdl_o)
        wr64(mem, p890_o + 0x00, 0x0415a000)
        wr32(mem, mc_o + 0x170, 0xffffffff); wr32(mem, mc_o + 0x8f8, 0x402)  # shadow-vis off-screen static!
        wr64(mem, act_o + 0x68, xf_o); wr64(mem, xf_o + 0x00, xf_vt_o)
        for o in (0x2a0, 0x2a4, 0x2a8): wrf32(mem, xf_o + o, 1.0)
        for o in (0x268, 0x26c, 0x270): wrf32(mem, mdl_o + o, 1.0)
        for o in (0x274, 0x278, 0x27c): wrf32(mem, mdl_o + o, 1.0)
        wrf32(mem, xf_o + 0x278, 12.0); wrf32(mem, xf_o + 0x27c, 0.0); wrf32(mem, xf_o + 0x280, -8.0)
        wrf32(mem, mdl_o + 0x238, 1.0); wrf32(mem, mdl_o + 0x24c, 1.0); wrf32(mem, mdl_o + 0x260, 1.0)
        wrf32(mem, mdl_o + 0x244, 12.0); wrf32(mem, mdl_o + 0x254, 0.0); wrf32(mem, mdl_o + 0x264, -8.0)
        for _ in range(10):
            f_q13 += 1; lib.acnh_perf_on_frame_end(f_q13, 950, 38_000_000)
            c.x[0] = mc_o; c.x[1] = xf_o
            lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.acnh_perf_try_t1_static_mc_fast(ctypes.byref(c), mc_o), "38b off-screen static mc_flags=0x402 MUST hit T1 fast bypass!"
        wr32(mem, mc_o + 0x8f8, 0x002)
        assert lib.acnh_perf_try_t1_static_mc_fast(ctypes.byref(c), mc_o), "38b off-screen static mc_flags=0x002 MUST hit T1 fast bypass!"
        wr32(mem, mc_o + 0x8f8, 0x104)
        assert not lib.acnh_perf_try_t1_static_mc_fast(ctypes.byref(c), mc_o), "38b culled mc_flags=0x104 (bit 1 clear) MUST reject!"
        wr32(mem, mc_o + 0x8f8, 0x200)
        assert not lib.acnh_perf_try_t1_static_mc_fast(ctypes.byref(c), mc_o), "38b mc_flags=0x200 (bit 1 clear) MUST reject!"

        # 38c: Tier-2B Distant Visible Static-Root Wind-Prop Cadence (Wave Q15: >14u 15 Hz, >24u 10 Hz + char/bug/fish shields!)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        assert math.isclose(lib.acnh_perf_get_cam_dist(), 50.0, rel_tol=1e-5), f"38c get_cam_dist expected 50.0, got {lib.acnh_perf_get_cam_dist()}"
        anim_busy = 0x145000
        ctypes.memset(mem_ptr + anim_busy, 0, 0x200)
        wr32(mem, anim_busy + 0x48, 1)  # active wind animation -> fails T1!
        def setup_t2b(base, vt_a, pid, px):
            mc = base; act = base + 0x900; xf = base + 0xc00; mdl = base + 0x1000
            ctypes.memset(mem_ptr + base, 0, 0x1400)
            wr64(mem, mc + 0x00, vt_o); wr64(mem, mc + 0x48, act); wr64(mem, mc + 0x8a8, mdl)
            wr32(mem, mc + 0x8f8, 0x202)  # ON-SCREEN visible!
            wr64(mem, act + 0x00, vt_a); wr32(mem, act + 0x150, 1); wr32(mem, act + 0x15c, pid); wr64(mem, act + 0x60, mc); wr64(mem, act + 0x68, xf)
            wr64(mem, xf + 0x00, xf_vt_o)
            for o in (0x2a0, 0x2a4, 0x2a8): wrf32(mem, xf + o, 1.0)
            for o in (0x268, 0x26c, 0x270): wrf32(mem, mdl + o, 1.0)
            wrf32(mem, xf + 0x278, px); wrf32(mem, mdl + 0x244, px)
            wrf32(mem, mdl + 0x238, 1.0); wrf32(mem, mdl + 0x24c, 1.0); wrf32(mem, mdl + 0x260, 1.0)
            wr64(mem, mdl + 0x50, anim_busy)
            return mc, xf
        mc_w12, xf_w12 = setup_t2b(0x152000, 0x04061de8, 10, 12.0)  # <=14u -> 30 Hz
        mc_w15, xf_w15 = setup_t2b(0x146000, 0x04061de8, 10, 15.0)  # 14..24u -> 15 Hz (Wave Q15!)
        mc_w25, xf_w25 = setup_t2b(0x148000, 0x04061de8, 10, 25.0)  # >24u -> 10 Hz (Wave Q15!)
        mc_w38, xf_w38 = setup_t2b(0x14a000, 0x040f4030, 10, 38.0)  # >24u -> 10 Hz
        mc_wpl, xf_wpl = setup_t2b(0x14c000, 0x040e3578,  1, 38.0)  # Player -> 30 Hz shield!
        mc_wvl, xf_wvl = setup_t2b(0x14e000, 0x040d58a0,  6, 38.0)  # Speaking Villager -> 30 Hz shield (Mode-A + Tier-2B)!
        wr32(mem, mc_wvl + 0xba0, 1)
        mc_win, xf_win = setup_t2b(0x150000, 0x04061de8, 84, 38.0)  # Insect -> 30 Hz shield!
        # Warm 9 frames so msync seen_frames >= 8
        for _ in range(9):
            f_q13 += 1; lib.acnh_perf_on_frame_end(f_q13, 950, 38_000_000)
            for mc_i, xf_i in ((mc_w12, xf_w12), (mc_w15, xf_w15), (mc_w25, xf_w25), (mc_w38, xf_w38),
                               (mc_wpl, xf_wpl), (mc_wvl, xf_wvl), (mc_win, xf_win)):
                c.x[0] = mc_i; c.x[1] = xf_i; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        sk_t2b = {"w12": 0, "w15": 0, "w25": 0, "w38": 0, "pl": 0, "vl": 0, "in": 0}
        t2b_last_flag_hit = False
        for _ in range(6):
            f_q13 += 1; lib.acnh_perf_on_frame_end(f_q13, 950, 38_000_000)
            for k, (mc_i, xf_i) in (("w12", (mc_w12, xf_w12)), ("w15", (mc_w15, xf_w15)),
                                    ("w25", (mc_w25, xf_w25)), ("w38", (mc_w38, xf_w38)),
                                    ("pl", (mc_wpl, xf_wpl)), ("vl", (mc_wvl, xf_wvl)),
                                    ("in", (mc_win, xf_win))):
                b_m = lib.mock_get_msync_calls() + lib.mock_get_calc_mtx_calls()
                c.x[0] = mc_i; c.x[1] = xf_i; lib.hle_perf_model_sync_transform(ctypes.byref(c))
                if (lib.mock_get_msync_calls() + lib.mock_get_calc_mtx_calls()) == b_m:
                    sk_t2b[k] += 1
                    if k == "w38" and lib.acnh_perf_last_msync_was_t1_static(mc_i):
                        t2b_last_flag_hit = True
        assert sk_t2b["w12"] == 0, f"38c near wind prop (12u <= 14u) must stay 30Hz, got {sk_t2b}"
        assert sk_t2b["w15"] == 3, f"38c mid wind prop (15u > 14u) expected 3/6 skips (15Hz), got {sk_t2b}"
        assert sk_t2b["w25"] == 4, f"38c far wind prop (25u > 24u) expected 4/6 skips (10Hz), got {sk_t2b}"
        assert sk_t2b["w38"] == 4, f"38c far wind prop (38u > 24u) expected 4/6 skips (10Hz), got {sk_t2b}"
        assert t2b_last_flag_hit, "38c Tier-2B skip MUST set s_last_msync_t1_static_mc so 0x02ab7f90 skips cleanly!"
        assert sk_t2b["pl"] == 0 and sk_t2b["vl"] == 0 and sk_t2b["in"] == 0, f"38c shields violated: {sk_t2b}"

        # 38d: pcloth (0x02f5fb80) bit-17 unity-scale reproject fix + steady-walk 15 Hz gate!
        import mmap
        big_mem = mmap.mmap(-1, 0x4300000)
        big_arr = None
        try:
            big_arr = (ctypes.c_uint8 * 0x4300000).from_buffer(big_mem)
            big_ptr = ctypes.addressof(big_arr)
            # Populate fixed NSO SafeString/Identity globals required by perf_phive_cloth_can_root_reproject
            wr64(big_arr, 0x042d0670, 0x00100000)
            wr64(big_arr, 0x042d0660, 0x00100100); big_arr[0x00100100] = 0
            wr64(big_arr, 0x042d1740, 0x00100200)
            wr64(big_arr, 0x042d17b0, 0x00100300)
            for off_id in (0, 20, 40): wrf32(big_arr, 0x00100300 + off_id, 1.0)

            def setup_reproj_cloth(base, pid, avt, bit17, scale_val, px):
                cl = base; x22 = base + 0x100; skel = base + 0x200; arr_e = base + 0x300
                r_arr = base + 0x400; l1 = base + 0x500; l2 = base + 0x540; l3 = base + 0x580
                mc = base + 0x700; mdl = base + 0x1000; act = base + 0x1400; pmdl = base + 0x1800
                if bit17: wr32(big_arr, cl + 0x48, 1 << 17)
                wr32(big_arr, cl + 0x10, 1); wr32(big_arr, cl + 0x18, arr_e); wr32(big_arr, cl + 0x50, x22)
                wr32(big_arr, arr_e + 24, 1); wr32(big_arr, arr_e + 28, 0x3f800000); wr32(big_arr, arr_e + 32, 6)
                wr32(big_arr, x22 + 8, 1); wr32(big_arr, x22 + 16, l1)
                wr32(big_arr, x22 + 24, 1); wr32(big_arr, x22 + 32, r_arr)
                wr32(big_arr, x22 + 40, skel); wr32(big_arr, skel + 56, base + 0x280)
                for off_r in (0, 20, 40): wrf32(big_arr, r_arr + off_r, 1.0)
                wr32(big_arr, r_arr + 48, 0); wr32(big_arr, r_arr + 52, 0)
                wr32(big_arr, l1 + 0, 1); wr32(big_arr, l1 + 8, l2)
                wr32(big_arr, l2 + 0, 1); wr32(big_arr, l2 + 8, l3)
                wr32(big_arr, l3 + 112, 0)
                wr64(big_arr, mc + 0x48, act); wr64(big_arr, mc + 0x8a8, mdl); wr32(big_arr, mc + 0x8f8, 0x202)
                wr64(big_arr, mc + 0xdc0, pmdl)
                wr64(big_arr, act + 0x00, avt); wr32(big_arr, act + 0x15c, pid)
                for m_va in (mdl, pmdl):
                    wrf32(big_arr, m_va + 0x238, scale_val); wrf32(big_arr, m_va + 0x24c, scale_val); wrf32(big_arr, m_va + 0x260, scale_val)
                    wrf32(big_arr, m_va + 0x244, px)
                    for o in (0x268, 0x26c, 0x270): wrf32(big_arr, m_va + o, scale_val)
                    for o in (0x274, 0x278, 0x27c): wrf32(big_arr, m_va + o, 1.0)
                return cl, mc, mdl

            cl_hair, mc_hair, mdl_hair = setup_reproj_cloth(0x160000, 124, 0x040e6488, True, 1.0, 2.0)  # PlayerPartsHair bit17 unity!
            cl_sc,   mc_sc,   mdl_sc   = setup_reproj_cloth(0x164000, 124, 0x040e6488, True, 1.5, 2.0)  # Non-unity scale -> MUST reject!
            cl_npc,  mc_npc,  mdl_npc  = setup_reproj_cloth(0x168000,   6, 0x040d58a0, True, 1.0, 5.0)  # Close NPC <=6u gov>=3 steady-walk!

            lib.mock_enable_fa00(True)
            c_big = Cpu()
            c_big.mem = big_ptr
            c_big.sp  = 0x180000
            dt30 = 1.0 / 30.0
            # Warm 5 frames (first_4f settle)
            for k in range(5):
                f_q13 += 1; lib.acnh_perf_on_frame_end(f_q13, 950, 38_000_000)
                lib.acnh_perf_update_live_camera(0.2 * k, 0.0, 50.0, 0.2 * k, 0.0, 0.0, 1,0,0,-0.2 * k, 0,1,0,0, 0,0,1,-50.0)
                for cl_i, mc_i, mdl_i in ((cl_hair, mc_hair, mdl_hair), (cl_sc, mc_sc, mdl_sc), (cl_npc, mc_npc, mdl_npc)):
                    wrf32(big_arr, mdl_i + 0x244, 2.0 + 0.2 * k)
                    c_big.x[0] = cl_i; c_big.x[1] = mdl_i; c_big.x[3] = 0x161800
                    set_vf32(c_big, 0, dt30)
                    lib.acnh_perf_set_phive_cloth_mc_hint(mc_i)
                    lib.hle_perf_phive_cloth_calc(ctypes.byref(c_big))
                    lib.acnh_perf_set_phive_cloth_mc_hint(0)
            # Measure 10 steady-walking frames (cam.move_dist = 0.20 < 0.80):
            hair_sim = hair_rep = sc_sim = npc_sim = npc_rep = 0
            for k in range(5, 15):
                f_q13 += 1; lib.acnh_perf_on_frame_end(f_q13, 950, 38_000_000)
                lib.acnh_perf_update_live_camera(0.2 * k, 0.0, 50.0, 0.2 * k, 0.0, 0.0, 1,0,0,-0.2 * k, 0,1,0,0, 0,0,1,-50.0)
                # Hair (bit17 unity): Wave Q15 gov>=3 -> 15 Hz non-banked 1/30s (LOD 1!) + 30 Hz 0x02f5fa00(flag=1)!
                wrf32(big_arr, mdl_hair + 0x244, 2.0 + 0.2 * k)
                bs, br = lib.mock_get_pcloth_calls(), lib.mock_get_fa00_calls()
                c_big.x[0] = cl_hair; c_big.x[1] = mdl_hair; c_big.x[3] = 0x161800; set_vf32(c_big, 0, dt30)
                lib.acnh_perf_set_phive_cloth_mc_hint(mc_hair)
                lib.hle_perf_phive_cloth_calc(ctypes.byref(c_big))
                lib.acnh_perf_set_phive_cloth_mc_hint(0)
                if lib.mock_get_pcloth_calls() > bs:
                    hair_sim += 1
                    if hair_rep > 0:
                        assert math.isclose(lib.mock_get_pcloth_last_dt(), dt30, rel_tol=1e-4)
                        assert lib.mock_get_pcloth_last_lod() == 1, "Q15 gov>=3 non-banked 1/30s sim MUST use LOD 1!"
                if lib.mock_get_fa00_calls() > br:
                    hair_rep += 1
                    assert lib.mock_get_fa00_last_flag() == 1, "Reproject MUST pass flag_w2=1!"
                # Non-unity scaled Hair (bit17, scale=1.5): MUST reject reprojection and stay 100% 30 Hz!
                wrf32(big_arr, mdl_sc + 0x244, 2.0 + 0.2 * k)
                bs = lib.mock_get_pcloth_calls()
                c_big.x[0] = cl_sc; c_big.x[1] = mdl_sc; c_big.x[3] = 0x165800; set_vf32(c_big, 0, dt30)
                lib.acnh_perf_set_phive_cloth_mc_hint(mc_sc)
                lib.hle_perf_phive_cloth_calc(ctypes.byref(c_big))
                lib.acnh_perf_set_phive_cloth_mc_hint(0)
                if lib.mock_get_pcloth_calls() > bs: sc_sim += 1
                # Close visible NPC (dist=5u <= 6u, gov>=3 steady-walk): 15 Hz Havok + 30 Hz rigid reproject!
                wrf32(big_arr, mdl_npc + 0x244, 5.0 + 0.2 * k)
                bs, br = lib.mock_get_pcloth_calls(), lib.mock_get_fa00_calls()
                c_big.x[0] = cl_npc; c_big.x[1] = mdl_npc; c_big.x[3] = 0; set_vf32(c_big, 0, dt30)
                lib.acnh_perf_set_phive_cloth_mc_hint(mc_npc)
                lib.hle_perf_phive_cloth_calc(ctypes.byref(c_big))
                lib.acnh_perf_set_phive_cloth_mc_hint(0)
                if lib.mock_get_pcloth_calls() > bs: npc_sim += 1
                if lib.mock_get_fa00_calls() > br: npc_rep += 1
            assert hair_sim == 0 and hair_rep == 10, f"38d/Q16 bit17 unity Hair expected 0 sim + 10 rigid reproject, got {hair_sim}/{hair_rep}"
            assert sc_sim == 10, f"38d non-unity scaled Hair MUST reject reprojection (10/10 sim), got {sc_sim}"
            assert npc_sim == 0 and npc_rep == 10, f"38d/Q16 close NPC gov>=3 expected 0 sim + 10 rigid reproject, got {npc_sim}/{npc_rep}"
            lib.mock_enable_fa00(False)
        finally:
            big_arr = None
            big_mem.close()

        # 38e: Visual Fix #3 Main-Pass cam.at-Relative Clutter Curves (_wf & ModelUnitNW) + Foreground & >5.5f Hard Shields!
        # Live cam at eye=(2.8,0,50), at=(2.8,0,0) -> cam_dist=50.0, dz = nz - 50.0 (fr_q13 has r23=0 -> nz=-cz)!
        fr_q13 = 0x154000
        ctypes.memset(mem_ptr + fr_q13, 0, 0x180)
        wrf32(mem, fr_q13 + 0x00, 1.0); wrf32(mem, fr_q13 + 0x14, 1.0)
        wrf32(mem, fr_q13 + 0x28, 1.0); wrf32(mem, fr_q13 + 0xe4, 300.0)
        wrf32(mem, fr_q13 + 0x104, 1.0); wrf32(mem, fr_q13 + 0x134, 20.0)  # edge-grazing plane at vx >= 20 + 0.25*spr
        # WorldField (_wf, eff_prop_gov >= 3): NO unconditional <=1.8f cull, NO <=6.8f cull, hard dist_at<=45u || dz<=25u shield!
        assert not lib.acnh_perf_should_cull_small_prop_wf(mem_ptr, fr_q13, 0.0, 0.0, -50.0, 1.5), "38e/VF3 _wf <=1.8f at player feet MUST stay visible!"
        assert not lib.acnh_perf_should_cull_small_prop_wf(mem_ptr, fr_q13, 0.0, 0.0, -95.0, 2.2), "38e/VF3 _wf dist_at=45u MUST stay shielded!"
        assert not lib.acnh_perf_should_cull_small_prop_wf(mem_ptr, fr_q13, 0.0, 30.0, -84.5, 2.2), "38e/VF3 _wf <=2.4f @ dz=34.5 keep!"
        assert lib.acnh_perf_should_cull_small_prop_wf(mem_ptr, fr_q13, 0.0, 30.0, -85.0, 2.2), "38e/VF3 _wf <=2.4f @ dz=35 (dist_at>45) cull!"
        assert lib.acnh_perf_should_cull_small_prop_wf(mem_ptr, fr_q13, 38.0, 0.0, -78.0, 2.2), "38e/VF3 _wf <=2.4f edge @ dz=28 (dist_at=47.2>45) cull!"
        assert not lib.acnh_perf_should_cull_small_prop_wf(mem_ptr, fr_q13, 0.0, 15.0, -94.5, 3.0), "38e/VF3 _wf <=3.8f @ dz=44.5 keep!"
        assert lib.acnh_perf_should_cull_small_prop_wf(mem_ptr, fr_q13, 0.0, 15.0, -95.0, 3.0), "38e/VF3 _wf <=3.8f @ dz=45 (dist_at>45) cull!"
        assert lib.acnh_perf_should_cull_small_prop_wf(mem_ptr, fr_q13, 35.0, 0.0, -82.0, 3.0), "38e/VF3 _wf <=3.8f edge @ dz=32 (dist_at>45) cull!"
        assert not lib.acnh_perf_should_cull_small_prop_wf(mem_ptr, fr_q13, 0.0, 0.0, -104.5, 5.0), "38e/VF3 _wf <=5.5f @ dz=54.5 keep!"
        assert lib.acnh_perf_should_cull_small_prop_wf(mem_ptr, fr_q13, 0.0, 0.0, -105.0, 5.0), "38e/VF3 _wf <=5.5f @ dz=55 cull!"
        assert lib.acnh_perf_should_cull_small_prop_wf(mem_ptr, fr_q13, 25.0, 0.0, -90.0, 5.0), "38e/VF3 _wf <=5.5f edge @ dz=40 (dist_at=47.2>45) cull!"
        for big_wf in (5.51, 5.827, 6.8, 7.0, 7.071, 8.0, 10.3, 15.0):
            assert not lib.acnh_perf_should_cull_small_prop_wf(mem_ptr, fr_q13, 0.0, 0.0, -200.0, big_wf), (
                f"38e/VF3 _wf HARD SHIELD (>5.5f) violated for spr={big_wf}!"
            )
        # ModelUnitNW (should_cull_small_prop): identical cam.at-relative foreground shield + PlayerBody 5.827 SHIELDED!
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr_q13, 0.0, 0.0, -95.0, 1.5), "38e/VF3 ModelUnitNW <=1.8f @ dist_at=45u MUST stay visible!"
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr_q13, 0.0, 30.0, -85.0, 1.5), "38e/VF3 ModelUnitNW <=2.4f @ dz=35 (dist_at>45) cull!"
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr_q13, 0.0, 0.0, -200.0, 5.827), "38e PlayerBody 5.827 MUST NEVER cull!"

        # 38f: DepthShadow gov >= 3 Far-Horizon Tighten (Wave Q16 A#4: <=8.5f @ >22u, <=16.5f @ >28u) + Strict 30 Hz Invariants!
        wrf32(mem, fr_q13 + 0x104, 0.0); wrf32(mem, fr_q13 + 0x134, 0.0)
        assert not lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr_q13, 0.0, 0.0, -21.0, 8.2), "38f/Q16 <=8.5f @ 21u keep!"
        assert lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr_q13, 0.0, 0.0, -23.0, 8.2), "38f/Q16 <=8.5f @ 23u (>22u @ gov3) cull!"
        assert not lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr_q13, 0.0, 0.0, -27.0, 15.0), "38f/Q16 <=16.5f @ 27u keep!"
        assert lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr_q13, 0.0, 0.0, -29.0, 15.0), "38f/Q16 <=16.5f @ 29u (>28u @ gov3) cull!"
        assert lib.mock_get_gate_planar_refl(), "38f/R2-C1 Real Wii U gate_planar_refl defaults True!"
        assert not lib.acnh_perf_is_shadow_skipped(), "38f gate_depth_shadow MUST stay False!"

        print("[PASS] Test 38: Wave Q13 pack (WeatherBB 1-frame ordering fix, off-screen T1 bypass, Tier-2B 15/10Hz wind-props + shields, PhiveCloth bit-17 unity-scale + steady-walk 15Hz reprojection, WorldField/ModelUnitNW clutter curves + foreground/terrain shields, DepthShadow gov>=3 tighten)")

        # ---- Test 39: Wave Q14 Pack (Ranks 1, 6, 7, 8 + All Strict Invariants) ----
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        lib.mock_set_harness_core(1)
        c = make_cpu()
        c.sp = 0x180000
        f_q14 = 0
        for _ in range(45):
            f_q14 += 1
            lib.acnh_perf_on_frame_end(f_q14, 950, 38_000_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 3, "Q14 requires gov == 3!"

        # 39a (Rank 1): PhiveCloth pre-skip fast_cpu direct 0x02f5fa00(flag_w2=1) reprojection +
        #               NPC rigid-reproject >6u on gov>=3 + sprint-invariant 15 Hz PlayerParts +
        #               Player body 100% 30 Hz shield!
        big_mem14 = mmap.mmap(-1, 0x4300000)
        big_arr14 = None
        try:
            big_arr14 = (ctypes.c_uint8 * 0x4300000).from_buffer(big_mem14)
            big_ptr14 = ctypes.addressof(big_arr14)
            wr64(big_arr14, 0x042d0670, 0x00100000)
            wr64(big_arr14, 0x042d0660, 0x00100100); big_arr14[0x00100100] = 0
            wr64(big_arr14, 0x042d1740, 0x00100200)
            wr64(big_arr14, 0x042d17b0, 0x00100300)
            for off_id in (0, 20, 40): wrf32(big_arr14, 0x00100300 + off_id, 1.0)

            def setup_q14_cloth(base, pid, avt, px, elem_f27=0):
                cl = base; x22 = base + 0x100; skel = base + 0x200; arr_e = base + 0x300
                r_arr = base + 0x400; l1 = base + 0x500; l2 = base + 0x540; l3 = base + 0x580
                mc = base + 0x700; mdl = base + 0x1000; act = base + 0x1400; pmdl = base + 0x1800
                wr32(big_arr14, cl + 0x48, 1 << 17)
                wr32(big_arr14, cl + 0x10, 1); wr32(big_arr14, cl + 0x18, arr_e); wr32(big_arr14, cl + 0x50, x22)
                wr32(big_arr14, arr_e + 24, 1 | (elem_f27 << 24))
                wr32(big_arr14, arr_e + 28, 0x3f800000); wr32(big_arr14, arr_e + 32, 6)
                wr32(big_arr14, x22 + 8, 1); wr32(big_arr14, x22 + 16, l1)
                wr32(big_arr14, x22 + 24, 1); wr32(big_arr14, x22 + 32, r_arr)
                wr32(big_arr14, x22 + 40, skel); wr32(big_arr14, skel + 56, base + 0x280)
                for off_r in (0, 20, 40): wrf32(big_arr14, r_arr + off_r, 1.0)
                wr32(big_arr14, r_arr + 48, 0); wr32(big_arr14, r_arr + 52, 0)
                wr32(big_arr14, l1 + 0, 1); wr32(big_arr14, l1 + 8, l2)
                wr32(big_arr14, l2 + 0, 1); wr32(big_arr14, l2 + 8, l3)
                wr32(big_arr14, l3 + 112, 0)
                wr64(big_arr14, mc + 0x48, act); wr64(big_arr14, mc + 0x8a8, mdl); wr32(big_arr14, mc + 0x8f8, 0x202)
                wr64(big_arr14, mc + 0xdc0, pmdl)
                wr64(big_arr14, act + 0x00, avt); wr32(big_arr14, act + 0x15c, pid)
                for m_va in (mdl, pmdl):
                    wrf32(big_arr14, m_va + 0x238, 1.0); wrf32(big_arr14, m_va + 0x24c, 1.0); wrf32(big_arr14, m_va + 0x260, 1.0)
                    wrf32(big_arr14, m_va + 0x244, px)
                    for o in (0x268, 0x26c, 0x270): wrf32(big_arr14, m_va + o, 1.0)
                    for o in (0x274, 0x278, 0x27c): wrf32(big_arr14, m_va + o, 1.0)
                return cl, mc, mdl

            cl_pp_h, mc_pp_h, mdl_pp_h = setup_q14_cloth(0x160000, 124, 0x040e6488, 2.0)         # PlayerPartsHair (sprint 15Hz!)
            cl_pl_b, mc_pl_b, mdl_pl_b = setup_q14_cloth(0x164000,   1, 0x040e3578, 2.0)         # Player body (100% 30Hz!)
            cl_npc7, mc_npc7, mdl_npc7 = setup_q14_cloth(0x168000,   6, 0x040d58a0, 7.0)         # Visible NPC @ 7u (>6u -> rigid 7.5Hz!)
            cl_wo,   mc_wo,   mdl_wo   = setup_q14_cloth(0x16c000, 116, 0x040e6920, 2.0, 0x10)   # elem+27&0x10 world-offset parent test!

            lib.mock_enable_fa00(True)
            c14 = Cpu(); c14.mem = big_ptr14; c14.sp = 0x180000
            dt30 = 1.0 / 30.0
            # Settle 5 frames (first_4f)
            for k in range(5):
                f_q14 += 1; lib.acnh_perf_on_frame_end(f_q14, 950, 38_000_000)
                lib.acnh_perf_update_live_camera(0.2 * k, 0.0, 50.0, 0.2 * k, 0.0, 0.0, 1,0,0,-0.2 * k, 0,1,0,0, 0,0,1,-50.0)
                for cl_i, mc_i, mdl_i, off_x in (
                    (cl_pp_h, mc_pp_h, mdl_pp_h, 2.0), (cl_pl_b, mc_pl_b, mdl_pl_b, 2.0),
                    (cl_npc7, mc_npc7, mdl_npc7, 7.0), (cl_wo, mc_wo, mdl_wo, 2.0)
                ):
                    wrf32(big_arr14, mdl_i + 0x244, off_x + 0.2 * k)
                    c14.x[0] = cl_i; c14.x[1] = mdl_i; c14.x[3] = 0; set_vf32(c14, 0, dt30)
                    lib.acnh_perf_set_phive_cloth_mc_hint(mc_i)
                    lib.hle_perf_phive_cloth_calc(ctypes.byref(c14))
                    lib.acnh_perf_set_phive_cloth_mc_hint(0)

            # Sprint 12 frames (cam.move_dist = 1.40u >= 0.80u!):
            #   - PlayerPartsHair: pre-skip fast_cpu hits 6/12 (invoking 0x02f5fa00 flag_w2=1!) + 6/12 2x-dt sim (LOD 0)!
            #   - Player body: 0 pre-skips, 12/12 full 30 Hz sim!
            #   - Visible NPC @ 7u (>6u on gov>=3): pre-skip fast_cpu hits 9/12 (0x02f5fa00 flag_w2=1!) + 3/12 1x-dt sim!
            pp_fast = pp_sim = pp_fa00 = 0
            pl_fast = pl_sim = 0
            n7_fast = n7_sim = n7_fa00 = 0
            cam_x = 1.0
            for k in range(12):
                f_q14 += 1; lib.acnh_perf_on_frame_end(f_q14, 950, 38_000_000)
                cam_x += 1.4  # sprint move_dist = 1.40 >= 0.80!
                lib.acnh_perf_update_live_camera(cam_x, 0.0, 50.0, cam_x, 0.0, 0.0, 1,0,0,-cam_x, 0,1,0,0, 0,0,1,-50.0)
                # PlayerPartsHair via 0x01030fe0 (will_skip) + 0x010317f0 (fast_cpu) path:
                wrf32(big_arr14, mdl_pp_h + 0x244, cam_x + 2.0)
                pred_pp = lib.acnh_perf_will_skip_phive_cloth(big_ptr14, cl_pp_h, mc_pp_h)
                bf = lib.mock_get_fa00_calls()
                did_fast = lib.acnh_perf_try_skip_phive_cloth_fast_cpu(ctypes.byref(c14), cl_pp_h, mc_pp_h, dt30, 0, True)
                assert did_fast == pred_pp, "39a fast_cpu MUST match will_skip on sprinting PlayerPartsHair!"
                if did_fast:
                    pp_fast += 1
                    assert lib.mock_get_fa00_calls() == bf + 1, "39a fast_cpu MUST invoke 0x02f5fa00 on PlayerParts skip!"
                    assert lib.mock_get_fa00_last_flag() == 1
                    pp_fa00 += 1
                else:
                    bs = lib.mock_get_pcloth_calls()
                    c14.x[0] = cl_pp_h; c14.x[1] = mdl_pp_h; c14.x[3] = 0; set_vf32(c14, 0, dt30)
                    lib.acnh_perf_set_phive_cloth_mc_hint(mc_pp_h)
                    lib.hle_perf_phive_cloth_calc(ctypes.byref(c14))
                    lib.acnh_perf_set_phive_cloth_mc_hint(0)
                    assert lib.mock_get_pcloth_calls() == bs + 1
                    if pp_fast > 0:
                        assert math.isclose(lib.mock_get_pcloth_last_dt(), dt30, rel_tol=1e-4)
                        assert lib.mock_get_pcloth_last_lod() == 1
                    pp_sim += 1
                # Wave R2 C3: On Real Wii U gov>=3, Player body runs 15 Hz cloth_lod=1 + 30 Hz rigid root-bone reprojection!
                wrf32(big_arr14, mdl_pl_b + 0x244, cam_x + 2.0)
                pred_pl = lib.acnh_perf_will_skip_phive_cloth(big_ptr14, cl_pl_b, mc_pl_b)
                did_pl = lib.acnh_perf_try_skip_phive_cloth_fast_cpu(ctypes.byref(c14), cl_pl_b, mc_pl_b, dt30, 0, True)
                assert did_pl == pred_pl, "39a/R2-C3 fast_cpu MUST match will_skip on Player body!"
                if did_pl:
                    pl_fast += 1
                else:
                    bs = lib.mock_get_pcloth_calls()
                    c14.x[0] = cl_pl_b; c14.x[1] = mdl_pl_b; c14.x[3] = 0; set_vf32(c14, 0, dt30)
                    lib.acnh_perf_set_phive_cloth_mc_hint(mc_pl_b)
                    lib.hle_perf_phive_cloth_calc(ctypes.byref(c14))
                    lib.acnh_perf_set_phive_cloth_mc_hint(0)
                    if lib.mock_get_pcloth_calls() > bs:
                        assert math.isclose(lib.mock_get_pcloth_last_dt(), dt30, rel_tol=1e-4)
                        assert lib.mock_get_pcloth_last_lod() == 1
                        pl_sim += 1
                # Visible NPC @ 7u (>6u on gov>=3): 9/12 fast_cpu reprojects + 3/12 1x-dt sim!
                wrf32(big_arr14, mdl_npc7 + 0x244, cam_x + 7.0)
                pred_n7 = lib.acnh_perf_will_skip_phive_cloth(big_ptr14, cl_npc7, mc_npc7)
                bf = lib.mock_get_fa00_calls()
                did_n7 = lib.acnh_perf_try_skip_phive_cloth_fast_cpu(ctypes.byref(c14), cl_npc7, mc_npc7, dt30, 0, True)
                assert did_n7 == pred_n7, "39a fast_cpu MUST match will_skip on >6u NPC!"
                if did_n7:
                    n7_fast += 1
                    assert lib.mock_get_fa00_calls() == bf + 1 and lib.mock_get_fa00_last_flag() == 1
                    n7_fa00 += 1
                else:
                    bs = lib.mock_get_pcloth_calls()
                    c14.x[0] = cl_npc7; c14.x[1] = mdl_npc7; c14.x[3] = 0; set_vf32(c14, 0, dt30)
                    lib.acnh_perf_set_phive_cloth_mc_hint(mc_npc7)
                    lib.hle_perf_phive_cloth_calc(ctypes.byref(c14))
                    lib.acnh_perf_set_phive_cloth_mc_hint(0)
                    assert lib.mock_get_pcloth_calls() == bs + 1
                    assert math.isclose(lib.mock_get_pcloth_last_dt(), dt30, rel_tol=1e-4)
                    n7_sim += 1
            assert pp_fast == 12 and pp_fa00 == 12 and pp_sim == 0, f"39a/Q16 sprinting PlayerPartsHair expected 12/12/0, got {pp_fast}/{pp_fa00}/{pp_sim}"
            assert pl_fast == 6 and pl_sim == 6, f"39a/R2-C3 Real Wii U gov>=3 Player body expected 6/6 (15Hz LOD 1 + 30Hz reproject), got {pl_fast}/{pl_sim}"
            assert n7_fast == 12 and n7_fa00 == 12 and n7_sim == 0, f"39a/Q16 NPC @ 7u (gov>=3) expected 12/12/0, got {n7_fast}/{n7_fa00}/{n7_sim}"

            # World-offset bit (elem+27 & 0x10): fast_cpu rejects when parent_known=False, succeeds when parent_known=True!
            # Advance to odd skip phase for cl_wo:
            for _ in range(2):
                f_q14 += 1; lib.acnh_perf_on_frame_end(f_q14, 950, 38_000_000)
                wrf32(big_arr14, mdl_wo + 0x244, cam_x + 2.0)
                if lib.acnh_perf_will_skip_phive_cloth(big_ptr14, cl_wo, mc_wo):
                    assert not lib.acnh_perf_try_skip_phive_cloth_fast_cpu(ctypes.byref(c14), cl_wo, mc_wo, dt30, 0, False), (
                        "39a elem+27&0x10 MUST reject fast_cpu when parent_known=False!"
                    )
                    bf = lib.mock_get_fa00_calls()
                    assert lib.acnh_perf_try_skip_phive_cloth_fast_cpu(ctypes.byref(c14), cl_wo, mc_wo, dt30, 0x161800, True), (
                        "39a elem+27&0x10 MUST succeed fast_cpu when parent_known=True!"
                    )
                    assert lib.mock_get_fa00_calls() == bf + 1 and lib.mock_get_fa00_last_flag() == 1
                    break
            lib.mock_enable_fa00(False)
        finally:
            big_arr14 = None
            big_mem14.close()

        # 39b (Rank 6): 30 Hz DepthShadow tightening (offscreen spr<=12: 30u/7u vs spr>12: 38u/9u;
        #               far-horizon spr<=8.5: 30u, spr<=16.5: 34u) + ALL 5 strict invariants!
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        fr14 = 0x156000
        ctypes.memset(mem_ptr + fr14, 0, 0x180)
        wrf32(mem, fr14 + 0x00, 1.0); wrf32(mem, fr14 + 0x14, 1.0)
        wrf32(mem, fr14 + 0x28, 1.0); wrf32(mem, fr14 + 0xe4, 300.0)
        inv_s2 = 0.70710678
        wrf32(mem, fr14 + 0x104, inv_s2); wrf32(mem, fr14 + 0x10c, inv_s2); wrf32(mem, fr14 + 0x134, 0.0)
        # spr=10 <= 12: Wave Q16 A#4 horizon_base=24 (34u), side_base=6.5 (margin 17.5u)
        assert not lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr14, 0.0, 0.0, -33.0, 10.0)
        assert lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr14, 0.0, 0.0, -35.0, 10.0)
        assert not lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr14, 44.0, 0.0, -20.0, 10.0)
        assert lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr14, 46.0, 0.0, -20.0, 10.0)
        # spr=14 > 12 (large trees/tents): preserves horizon_base=38 (52u) and side_base=9 (margin 24.4u)!
        assert not lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr14, 0.0, 0.0, -50.0, 14.0)
        assert lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr14, 0.0, 0.0, -54.0, 14.0)
        assert not lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr14, 52.0, 0.0, -20.0, 14.0)  # d=22.6 <= 24.4
        assert lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr14, 56.0, 0.0, -20.0, 14.0)      # d=25.5 > 24.4
        # Far-horizon shadow (Wave Q16 A#4): spr<=8.5 -> 22u, spr<=16.5 -> 28u
        wrf32(mem, fr14 + 0x104, 0.0); wrf32(mem, fr14 + 0x10c, 0.0)
        assert not lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr14, 0.0, 0.0, -21.0, 8.2)
        assert lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr14, 0.0, 0.0, -23.0, 8.2)
        assert not lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr14, 0.0, 0.0, -27.0, 15.0)
        assert lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr14, 0.0, 0.0, -29.0, 15.0)
        # STRICT INVARIANTS check via mock_get_strict_invariant_mask:
        #   bit 0=gate_depth_shadow, 1=gate_planar_refl, 2=gate_skydome, 3=gate_proc_grass,
        #   4=enable_shadow_zoff_comp, 5=enable_shadow_static_cache, 6=enable_realtime_catchup
        inv_mask = lib.mock_get_strict_invariant_mask()
        assert inv_mask == 0, f"39b STRICT INVARIANTS violated! mask=0x{inv_mask:x}"
        assert not lib.acnh_perf_is_shadow_skipped(), "39b STRICT INVARIANT: shadow must stay 30 Hz (shd=0%)!"

        # 39c (Rank 7): mcull previous-frame outside-both-frustums O(1) cache across cam_drift_epoch (<2.0u move)
        #               + 0x01044020 culled-static (0x04061de8/0x040f4030) T1 fast bypass & 15 Hz 0x010455a0 skip!
        fr_slot14 = 0x0f008; fr_sp14 = 0x100000; fr_mgr14 = 0x100100; fr_sub14 = 0x101000
        shd_h14 = 0x103000; shd_a14 = 0x106000; shd_f14 = 0x108000
        mc_q7 = 0x10a000; act_q7 = 0x10ac00; xf_q7 = 0x10b000; mdl_q7 = 0x10b400
        ctypes.memset(mem_ptr + 0x100000, 0, 0x10000)
        wr64(mem, fr_slot14, fr_sp14); wr64(mem, fr_sp14, fr_mgr14); wr64(mem, fr_mgr14 + 0x58, fr_sub14)
        f_m14 = fr_sub14 + 0x138
        wrf32(mem, f_m14 + 0x00, 1.0); wrf32(mem, f_m14 + 0x14, 1.0); wrf32(mem, f_m14 + 0x28, 1.0); wrf32(mem, f_m14 + 0x2c, -50.0)
        wrf32(mem, f_m14 + 0xe0, 1.0); wrf32(mem, f_m14 + 0xe4, 300.0)
        wr64(mem, fr_sub14 + 0xe88, shd_h14); wr32(mem, shd_h14 + 0x1a70, 1); wr64(mem, shd_h14 + 0x1a78, shd_a14)
        wr64(mem, shd_a14 + 0x378, shd_f14); wr32(mem, shd_f14 + 0x438, 1)
        wrf32(mem, shd_f14 + 0x43c + 0x8, 1.0); wrf32(mem, shd_f14 + 0x43c + 0xc, 60.0)
        # Culled static prop at z=150 (far outside both frustums)
        wr32(mem, mc_q7 + 0x8f8, 0x104); wr64(mem, mc_q7 + 0x48, act_q7); wr64(mem, mc_q7 + 0x8a8, mdl_q7)
        wr64(mem, act_q7 + 0x68, xf_q7); wrf32(mem, xf_q7 + 0x280, 150.0)
        wrf32(mem, mdl_q7 + 0x298, 150.0); wrf32(mem, mdl_q7 + 0x29c, 2.0)
        # Clear cam_cut_cooldown from camera jump back to x=0 before mc_age warmup!
        for _ in range(3):
            f_q14 += 1; lib.acnh_perf_on_frame_end(f_q14, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        # Warm 9f mc_age (8f age + 1f pos-cache seed)
        for _ in range(10):
            f_q14 += 1; lib.acnh_perf_on_frame_end(f_q14, 950, 38_000_000)
            lib.mock_set_mcull_ret(0x55)
            c.x[0] = mc_q7; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
        # Ensure skip phase (phase % 12 != 0 && phase % 8 != 0) & prove outside both frustums!
        while (((mc_q7 >> 6) + f_q14 + 1) % 12) == 0 or (((mc_q7 >> 6) + f_q14 + 1) % 8) == 0:
            f_q14 += 1; lib.acnh_perf_on_frame_end(f_q14, 950, 38_000_000)
            c.x[0] = mc_q7; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
        f_q14 += 1; lib.acnh_perf_on_frame_end(f_q14, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        lib.mock_set_mcull_ret(0x55)
        c.x[0] = mc_q7; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
        assert c.x[0] == 0, "39c Path B initial proof must return 0!"
        # Break shadow array (shd_cnt=0) and walk smoothly across 3.0u anchor in 1.6u (<2.0u) steps ->
        # cam_drift_epoch BUMPS on step 2 (x=3.2 >= 3.0), yet previous-frame cache STILL hits O(1)!
        wr32(mem, shd_h14 + 0x1a70, 0)
        for step_x in (1.6, 3.2):
            f_q14 += 1; lib.acnh_perf_on_frame_end(f_q14, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(step_x, 0.0, 50.0, step_x, 0.0, 0.0, 1,0,0,-step_x, 0,1,0,0, 0,0,1,-50.0)
            if (((mc_q7 >> 6) + f_q14) % 8) != 0:
                lib.mock_set_mcull_ret(0x55)
                c.x[0] = mc_q7; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
                assert c.x[0] == 0, f"39c previous-frame cache MUST hit at x={step_x} (move=1.6 < 2.0u) even after drift epoch bump!"
        # Fast jump move_dist=2.1u (>= 2.0u) MUST invalidate immediately (falls through to shd_cnt=0 -> 0x55)!
        f_q14 += 1; lib.acnh_perf_on_frame_end(f_q14, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(5.3, 0.0, 50.0, 5.3, 0.0, 0.0, 1,0,0,-5.3, 0,1,0,0, 0,0,1,-50.0)
        if (((mc_q7 >> 6) + f_q14) % 8) == 0:
            f_q14 += 1; lib.acnh_perf_on_frame_end(f_q14, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(7.4, 0.0, 50.0, 7.4, 0.0, 0.0, 1,0,0,-7.4, 0,1,0,0, 0,0,1,-50.0)
        lib.mock_set_mcull_ret(0x55)
        c.x[0] = mc_q7; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
        assert c.x[0] == 0x55, "39c move_dist >= 2.0u MUST invalidate previous-frame culled cache!"
        wr64(mem, fr_slot14, 0)

        # 39c.2: Culled-static 0x04061de8 / 0x040f4030 T1 fast bypass + 15 Hz 0x010455a0 skip!
        mc_s7 = 0x142000; vt_s7 = 0x143000; act_s7 = 0x143400; xf_s7 = 0x143800; xf_vt7 = 0x143e00; mdl_s7 = 0x144000; p890_7 = 0x144400
        ctypes.memset(mem_ptr + mc_s7, 0, 0x3000)
        wr64(mem, vt_s7 + 0x1b8, 0x01044c70); wr64(mem, vt_s7 + 0x1c0, 0x01044d00); wr64(mem, vt_s7 + 0x1d0, 0x010455a0)
        wr64(mem, xf_vt7 + 0x188, 0x0102e580); wr64(mem, xf_vt7 + 0x190, 0x010262f0)
        wr64(mem, mc_s7 + 0x00, vt_s7); wr64(mem, mc_s7 + 0x48, act_s7); wr64(mem, mc_s7 + 0x890, p890_7); wr64(mem, mc_s7 + 0x8a8, mdl_s7)
        wr64(mem, p890_7 + 0x00, 0x0415a000); wr32(mem, mc_s7 + 0x170, 0xffffffff); wr32(mem, mc_s7 + 0x8f8, 0x104)
        wr64(mem, act_s7 + 0x00, 0x04061de8); wr64(mem, act_s7 + 0x68, xf_s7); wr64(mem, xf_s7 + 0x00, xf_vt7)
        for o in (0x2a0, 0x2a4, 0x2a8): wrf32(mem, xf_s7 + o, 1.0)
        for o in (0x268, 0x26c, 0x270, 0x274, 0x278, 0x27c): wrf32(mem, mdl_s7 + o, 1.0)
        wrf32(mem, xf_s7 + 0x278, 12.0); wrf32(mem, mdl_s7 + 0x238, 1.0); wrf32(mem, mdl_s7 + 0x24c, 1.0); wrf32(mem, mdl_s7 + 0x260, 1.0); wrf32(mem, mdl_s7 + 0x244, 12.0)
        for _ in range(10):
            f_q14 += 1; lib.acnh_perf_on_frame_end(f_q14, 950, 38_000_000)
            c.x[0] = mc_s7; c.x[1] = xf_s7; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.acnh_perf_try_t1_static_mc_fast(ctypes.byref(c), mc_s7), "39c.2 culled 0x04061de8 (0x104) MUST hit T1 fast bypass!"
        sk_c15 = 0
        cam_cx = 7.4
        for _ in range(10):
            f_q14 += 1; lib.acnh_perf_on_frame_end(f_q14, 950, 38_000_000)
            cam_cx += 1.5  # move_dist = 1.5 < 4.0u
            lib.acnh_perf_update_live_camera(cam_cx, 0.0, 50.0, cam_cx, 0.0, 0.0, 1,0,0,-cam_cx, 0,1,0,0, 0,0,1,-50.0)
            if lib.acnh_perf_should_skip_culled_static_cull_15hz(mem_ptr, mc_s7): sk_c15 += 1
        assert sk_c15 == 5, f"39c.2 culled 0x04061de8 expected 5/10 (15Hz) skips, got {sk_c15}"
        # Also works for 0x040f4030, wakes immediately on visible (0x202), fast turn (>=4.0u), and shields other vtables!
        wr64(mem, act_s7 + 0x00, 0x040f4030)
        assert lib.acnh_perf_try_t1_static_mc_fast(ctypes.byref(c), mc_s7), "39c.2 culled 0x040f4030 MUST hit T1 fast bypass!"
        sk_4030 = 0
        for _ in range(4):
            f_q14 += 1; lib.acnh_perf_on_frame_end(f_q14, 950, 38_000_000)
            if lib.acnh_perf_should_skip_culled_static_cull_15hz(mem_ptr, mc_s7): sk_4030 += 1
        assert sk_4030 == 2, f"39c.2 culled 0x040f4030 expected 2/4 skips, got {sk_4030}"
        # Visible (0x202) -> 0 skips (instant 30 Hz wake!)
        wr32(mem, mc_s7 + 0x8f8, 0x202)
        for _ in range(2):
            f_q14 += 1; lib.acnh_perf_on_frame_end(f_q14, 950, 38_000_000)
            assert not lib.acnh_perf_should_skip_culled_static_cull_15hz(mem_ptr, mc_s7), "39c.2 visible prop MUST stay 30Hz!"
        wr32(mem, mc_s7 + 0x8f8, 0x104)
        # Fast turn move_dist = 4.2 >= 4.0 -> 0 skips (instant 30 Hz wake!)
        f_q14 += 1; lib.acnh_perf_on_frame_end(f_q14, 950, 38_000_000)
        cam_cx += 4.2
        lib.acnh_perf_update_live_camera(cam_cx, 0.0, 50.0, cam_cx, 0.0, 0.0, 1,0,0,-cam_cx, 0,1,0,0, 0,0,1,-50.0)
        assert not lib.acnh_perf_should_skip_culled_static_cull_15hz(mem_ptr, mc_s7), "39c.2 move_dist >= 4.0u MUST wake to 30Hz!"
        # Non-whitelisted actor (e.g. Villager 0x040d58a0) -> 0 skips!
        wr64(mem, act_s7 + 0x00, 0x040d58a0)
        for _ in range(2):
            f_q14 += 1; lib.acnh_perf_on_frame_end(f_q14, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(cam_cx, 0.0, 50.0, cam_cx, 0.0, 0.0, 1,0,0,-cam_cx, 0,1,0,0, 0,0,1,-50.0)
            assert not lib.acnh_perf_should_skip_culled_static_cull_15hz(mem_ptr, mc_s7), "39c.2 Villager MUST NEVER skip 0x010455a0!"

        # 39d (Rank 8 + Q14.2 Cut #4): Opt-in gate_sound_atten=1 ambient 3D sound emitter throttle on gov>=3 dense outdoor Island!
        #   <=8u: 30Hz (0/24), 8..20u: 15Hz (12/24), 20..50u: 3.75Hz (21/24), 50..80u: 2.5Hz (22/24), >80u: 1.25Hz (23/24)
        lib.acnh_perf_apply_cfg_buf(b"gate_sound_atten=1\n")
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        # Clear any cam_cut_cooldown from the jump back to 0.0
        for _ in range(4):
            f_q14 += 1; lib.acnh_perf_on_frame_end(f_q14, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        snd_specs = [
            ("footstep_6u",  0x3e000, 0x3e400,  6.0,  0),  # <=8u: 100% 30 Hz!
            ("near_14u",     0x3e040, 0x3e410, 14.0, 12),  # 8..20u: 15 Hz (cad 2)
            ("amb_24u",      0x3e080, 0x3e420, 24.0, 21),  # >20..50u: 3.75 Hz (cad 8)
            ("amb_65u",      0x3e0c0, 0x3e430, 65.0, 22),  # >50..80u: 2.5 Hz (cad 12)
            ("amb_95u",      0x3e100, 0x3e440, 95.0, 23),  # >80u: 1.25 Hz (cad 24)
        ]
        f_q14 += 1; lib.acnh_perf_on_frame_end(f_q14, 950, 38_000_000)
        for _, sva, pva, dist_x, _ in snd_specs:
            wr32(mem, sva + 0x18, 1)
            wrf32(mem, pva + 0, dist_x); wrf32(mem, pva + 4, 0.0); wrf32(mem, pva + 8, 0.0)
            c.x[0] = sva; c.x[1] = pva; lib.acnh_perf_gate_sound_atten(ctypes.byref(c))  # first-seen prime
        sk_snd = {name: 0 for name, *_ in snd_specs}
        for _ in range(24):
            f_q14 += 1; lib.acnh_perf_on_frame_end(f_q14, 950, 38_000_000)
            for name, sva, pva, _, _ in snd_specs:
                b = lib.mock_get_sound_calls()
                c.x[0] = sva; c.x[1] = pva; lib.acnh_perf_gate_sound_atten(ctypes.byref(c))
                if lib.mock_get_sound_calls() == b: sk_snd[name] += 1
        for name, _, _, _, exp_sk in snd_specs:
            assert sk_snd[name] == exp_sk, f"39d sound {name} expected {exp_sk}/24 skips, got {sk_snd[name]}"

        print("[PASS] Test 39: Wave Q14 pack (Rank 1 PhiveCloth fast_cpu 0x02f5fa00 reproject + >6u NPC + sprint-invariant PlayerParts + 30Hz Player shield, Rank 6 30Hz DepthShadow tighten + 5 strict invariants, Rank 7 mcull prev-frame cache + culled-static 15Hz 0x010455a0 skip, Rank 8 >28u distant ambient 3D sound throttle)")

        # ---- Test 40: Wave Q14.2 Pack (Cut #3 PhiveCloth prop sprint-invariant + >14u 3.75Hz rigid reproject,
        #               Cut #4 wav 10Hz/3.75Hz dry view0+0x401, put 7.5Hz + cam-cut, spw 10/15Hz, snd 8/20u,
        #               mcull Path-C 0x400/0x402 shadow-only 10Hz + proved_frame_margin invalidation!) ----
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        lib.mock_set_harness_core(1)
        c = make_cpu()
        c.sp = 0x180000
        f_q142 = 0
        for _ in range(45):
            f_q142 += 1
            lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 3, "Q14.2 requires gov == 3!"
        assert lib.mock_get_strict_invariant_mask() == 0, "Q14.2 STRICT INVARIANTS violated!"

        # 40a (Cut #3): PhiveCloth tightening — drop cam.move_dist < 0.80f for prop cloth (actor_kind == 0u),
        #               raise >14u NPC/prop npc_rigid_reproject to 3.75 Hz (&7), preserve close NPC move_dist < 0.80f,
        #               100% 30 Hz Player body, 15 Hz PlayerParts, and elem+27&0x10 !parent_known rejection!
        big_mem142 = mmap.mmap(-1, 0x4300000)
        big_arr142 = None
        try:
            big_arr142 = (ctypes.c_uint8 * 0x4300000).from_buffer(big_mem142)
            big_ptr142 = ctypes.addressof(big_arr142)
            wr64(big_arr142, 0x042d0670, 0x00100000)
            wr64(big_arr142, 0x042d0660, 0x00100100); big_arr142[0x00100100] = 0
            wr64(big_arr142, 0x042d1740, 0x00100200)
            wr64(big_arr142, 0x042d17b0, 0x00100300)
            for off_id in (0, 20, 40): wrf32(big_arr142, 0x00100300 + off_id, 1.0)

            def setup_q142_cloth(base, pid, avt, px, elem_f27=0):
                cl = base; x22 = base + 0x100; skel = base + 0x200; arr_e = base + 0x300
                r_arr = base + 0x400; l1 = base + 0x500; l2 = base + 0x540; l3 = base + 0x580
                mc = base + 0x700; mdl = base + 0x1000; act = base + 0x1400; pmdl = base + 0x1800
                wr32(big_arr142, cl + 0x48, 1 << 17)
                wr32(big_arr142, cl + 0x10, 1); wr32(big_arr142, cl + 0x18, arr_e); wr32(big_arr142, cl + 0x50, x22)
                wr32(big_arr142, arr_e + 24, 1 | (elem_f27 << 24))
                wr32(big_arr142, arr_e + 28, 0x3f800000); wr32(big_arr142, arr_e + 32, 6)
                wr32(big_arr142, x22 + 8, 1); wr32(big_arr142, x22 + 16, l1)
                wr32(big_arr142, x22 + 24, 1); wr32(big_arr142, x22 + 32, r_arr)
                wr32(big_arr142, x22 + 40, skel); wr32(big_arr142, skel + 56, base + 0x280)
                for off_r in (0, 20, 40): wrf32(big_arr142, r_arr + off_r, 1.0)
                wr32(big_arr142, r_arr + 48, 0); wr32(big_arr142, r_arr + 52, 0)
                wr32(big_arr142, l1 + 0, 1); wr32(big_arr142, l1 + 8, l2)
                wr32(big_arr142, l2 + 0, 1); wr32(big_arr142, l2 + 8, l3)
                wr32(big_arr142, l3 + 112, 0)
                wr64(big_arr142, mc + 0x48, act); wr64(big_arr142, mc + 0x8a8, mdl); wr32(big_arr142, mc + 0x8f8, 0x202)
                wr64(big_arr142, mc + 0xdc0, pmdl)
                wr64(big_arr142, act + 0x00, avt); wr32(big_arr142, act + 0x15c, pid)
                for m_va in (mdl, pmdl):
                    wrf32(big_arr142, m_va + 0x238, 1.0); wrf32(big_arr142, m_va + 0x24c, 1.0); wrf32(big_arr142, m_va + 0x260, 1.0)
                    wrf32(big_arr142, m_va + 0x244, px)
                    for o in (0x268, 0x26c, 0x270): wrf32(big_arr142, m_va + o, 1.0)
                    for o in (0x274, 0x278, 0x27c): wrf32(big_arr142, m_va + o, 1.0)
                return cl, mc, mdl

            cl_prop10, mc_prop10, mdl_prop10 = setup_q142_cloth(0x160000, 132, 0x040f4030, 10.0)  # Prop <=14u: sprint 15 Hz!
            cl_prop18, mc_prop18, mdl_prop18 = setup_q142_cloth(0x164000, 132, 0x040f4030, 18.0)  # Prop >14u:  3.75 Hz (&7)!
            cl_npc18,  mc_npc18,  mdl_npc18  = setup_q142_cloth(0x168000,   6, 0x040d58a0, 18.0)  # NPC  >14u:  3.75 Hz (&7)!
            cl_npc10,  mc_npc10,  mdl_npc10  = setup_q142_cloth(0x16c000,   6, 0x040d58a0, 10.0)  # NPC  6..14u: 7.5 Hz (&3)!
            cl_npc4,   mc_npc4,   mdl_npc4   = setup_q142_cloth(0x170000,   6, 0x040d58a0,  4.0)  # Close NPC <=6u: sprint 30 Hz!
            cl_plb,    mc_plb,    mdl_plb    = setup_q142_cloth(0x174000,   1, 0x040e3578,  2.0)  # Player body: 100% 30 Hz!
            cl_pph,    mc_pph,    mdl_pph    = setup_q142_cloth(0x178000, 124, 0x040e6488,  2.0)  # PlayerParts: 15 Hz!

            lib.mock_enable_fa00(True)
            c142 = Cpu(); c142.mem = big_ptr142; c142.sp = 0x190000
            dt30 = 1.0 / 30.0
            actors_40a = [
                ("prop10", cl_prop10, mc_prop10, mdl_prop10, 10.0),
                ("prop18", cl_prop18, mc_prop18, mdl_prop18, 18.0),
                ("npc18",  cl_npc18,  mc_npc18,  mdl_npc18,  18.0),
                ("npc10",  cl_npc10,  mc_npc10,  mdl_npc10,  10.0),
                ("npc4",   cl_npc4,   mc_npc4,   mdl_npc4,    4.0),
                ("plb",    cl_plb,    mc_plb,    mdl_plb,     2.0),
                ("pph",    cl_pph,    mc_pph,    mdl_pph,     2.0),
            ]
            # Warm 5 frames (first_4f)
            for k in range(5):
                f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
                lib.acnh_perf_update_live_camera(0.2 * k, 0.0, 50.0, 0.2 * k, 0.0, 0.0, 1,0,0,-0.2 * k, 0,1,0,0, 0,0,1,-50.0)
                for _, cl_i, mc_i, mdl_i, ox in actors_40a:
                    wrf32(big_arr142, mdl_i + 0x244, ox + 0.2 * k)
                    c142.x[0] = cl_i; c142.x[1] = mdl_i; c142.x[3] = 0; set_vf32(c142, 0, dt30)
                    lib.acnh_perf_set_phive_cloth_mc_hint(mc_i)
                    lib.hle_perf_phive_cloth_calc(ctypes.byref(c142))
                    lib.acnh_perf_set_phive_cloth_mc_hint(0)

            # Sprint 16 frames (cam.move_dist = 1.40u >= 0.80u!):
            cnt_fast = {n: 0 for n, *_ in actors_40a}
            cnt_sim  = {n: 0 for n, *_ in actors_40a}
            cam_x = 1.0
            for _ in range(16):
                f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
                cam_x += 1.4  # sprint move_dist = 1.40 >= 0.80!
                lib.acnh_perf_update_live_camera(cam_x, 0.0, 50.0, cam_x, 0.0, 0.0, 1,0,0,-cam_x, 0,1,0,0, 0,0,1,-50.0)
                for name, cl_i, mc_i, mdl_i, ox in actors_40a:
                    wrf32(big_arr142, mdl_i + 0x244, cam_x + ox)
                    pred = lib.acnh_perf_will_skip_phive_cloth(big_ptr142, cl_i, mc_i)
                    bf = lib.mock_get_fa00_calls()
                    did = lib.acnh_perf_try_skip_phive_cloth_fast_cpu(ctypes.byref(c142), cl_i, mc_i, dt30, 0, True)
                    assert did == pred, f"40a {name}: fast_cpu ({did}) MUST match will_skip ({pred})!"
                    if did:
                        cnt_fast[name] += 1
                        assert lib.mock_get_fa00_calls() == bf + 1 and lib.mock_get_fa00_last_flag() == 1
                    else:
                        bs = lib.mock_get_pcloth_calls()
                        c142.x[0] = cl_i; c142.x[1] = mdl_i; c142.x[3] = 0; set_vf32(c142, 0, dt30)
                        lib.acnh_perf_set_phive_cloth_mc_hint(mc_i)
                        lib.hle_perf_phive_cloth_calc(ctypes.byref(c142))
                        lib.acnh_perf_set_phive_cloth_mc_hint(0)
                        assert lib.mock_get_pcloth_calls() == bs + 1
                        if name in ("prop18", "npc18", "npc10", "prop10", "pph"):
                            assert math.isclose(lib.mock_get_pcloth_last_dt(), dt30, rel_tol=1e-4)
                        if name in ("prop10", "pph"):
                            assert lib.mock_get_pcloth_last_lod() == 1
                        cnt_sim[name] += 1
            assert cnt_fast["prop10"] == 16 and cnt_sim["prop10"] == 0,  f"40a/R2-C3 Real Wii U prop <=14u expected 16/0 rigid reproject, got {cnt_fast['prop10']}/{cnt_sim['prop10']}"
            assert cnt_fast["prop18"] == 16 and cnt_sim["prop18"] == 0,  f"40a/R2-C3 Real Wii U prop >14u expected 16/0 rigid reproject, got {cnt_fast['prop18']}/{cnt_sim['prop18']}"
            assert cnt_fast["npc18"]  == 16 and cnt_sim["npc18"]  == 0,  f"40a/Q16 NPC >14u expected 16/0 rigid reproject, got {cnt_fast['npc18']}/{cnt_sim['npc18']}"
            assert cnt_fast["npc10"]  == 16 and cnt_sim["npc10"]  == 0,  f"40a/Q16 NPC 6..14u expected 16/0 rigid reproject, got {cnt_fast['npc10']}/{cnt_sim['npc10']}"
            assert cnt_fast["npc4"]   == 16 and cnt_sim["npc4"]   == 0,  f"40a/Q16 close NPC <=6u expected 16/0 rigid reproject, got {cnt_fast['npc4']}/{cnt_sim['npc4']}"
            assert cnt_fast["plb"]    == 8  and cnt_sim["plb"]    == 8,  f"40a/R2-C3 Real Wii U Player body expected 8/8 (15Hz LOD 1 + 30Hz reproject), got {cnt_fast['plb']}/{cnt_sim['plb']}"
            assert cnt_fast["pph"]    == 16 and cnt_sim["pph"]    == 0,  f"40a/Q16 PlayerParts expected 16/0 rigid reproject, got {cnt_fast['pph']}/{cnt_sim['pph']}"
            lib.mock_enable_fa00(False)
        finally:
            big_arr142 = None
            big_mem142.close()

        # 40b (Cut #4 wav): WaterModelMgr::calcWave cadence 3 (10 Hz) on gov>=3 dense Island when water in view,
        #                   cadence 8 (3.75 Hz) when view0+0x401 & 0x20 == 0 (dry plaza + Broadcast 150-draw),
        #                   instant 0-frame refresh when water re-enters view or on cam cut, + invalid VA safety!
        view0_va = 0x110000
        ctypes.memset(mem_ptr + view0_va, 0, 0x500)
        mem[view0_va + 8] = 0       # view_idx == 0 (main camera)
        mem[view0_va + 0x401] = 0x20  # water visible!
        wav_q142 = 0x111000
        # Reset camera & clear cooldown
        for _ in range(4):
            f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        # Prime water wave run on wet frame (Wave T Fix #2: default gate_water_wave=false NEVER skips wet water!)
        f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view0_va; lib.hle_perf_planar_refl_draw(ctypes.byref(c))
        c.x[0] = wav_q142; lib.acnh_perf_gate_water_wave(ctypes.byref(c))
        # Default gate_water_wave=false: wet Island MUST run 100% 30 Hz even when stationary!
        wet_def_r = wet_def_s = 0
        for _ in range(6):
            f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view0_va; lib.hle_perf_planar_refl_draw(ctypes.byref(c))
            bw = lib.mock_get_water_calls()
            c.x[0] = wav_q142; lib.acnh_perf_gate_water_wave(ctypes.byref(c))
            if lib.mock_get_water_calls() > bw: wet_def_r += 1
            else: wet_def_s += 1
        assert wet_def_r == 6 and wet_def_s == 0, f"40b Wave T Fix #2: default gate_water_wave=false MUST NOT skip wet water, got {wet_def_r}/{wet_def_s}"
        # Opt-in gate_water_wave=1 + stationary wet Island gov==3: 12 frames -> 4 runs, 8 skips (10 Hz cadence 3)!
        lib.acnh_perf_apply_cfg_buf(b"gate_water_wave=1\n")
        wet_r = wet_s = 0
        for _ in range(12):
            f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view0_va; lib.hle_perf_planar_refl_draw(ctypes.byref(c))
            # Invalid VA call MUST NOT crash or poison water_vis_packed!
            c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = 0xdead0000; lib.hle_perf_planar_refl_draw(ctypes.byref(c))
            bw = lib.mock_get_water_calls()
            c.x[0] = wav_q142; lib.acnh_perf_gate_water_wave(ctypes.byref(c))
            assert c.x[0] == 1
            if lib.mock_get_water_calls() > bw: wet_r += 1
            else: wet_s += 1
        assert wet_r == 4 and wet_s == 8, f"40b opt-in wet gov>=3 WaterWave expected 4/8 (10Hz), got {wet_r}/{wet_s}"
        lib.acnh_perf_apply_cfg_buf(b"gate_water_wave=0\n")
        # Dry plaza (view0+0x401 & 0x20 == 0): 16 frames -> 2 runs, 14 skips (3.75 Hz cadence 8)!
        mem[view0_va + 0x401] = 0x00
        # Sync a fresh dry run first so elapsed starts at 0
        for _ in range(8):
            f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
            c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view0_va; lib.hle_perf_planar_refl_draw(ctypes.byref(c))
            bw = lib.mock_get_water_calls()
            c.x[0] = wav_q142; lib.acnh_perf_gate_water_wave(ctypes.byref(c))
            if lib.mock_get_water_calls() > bw: break
        dry_r = dry_s = 0
        for _ in range(16):
            f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
            c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view0_va; lib.hle_perf_planar_refl_draw(ctypes.byref(c))
            bw = lib.mock_get_water_calls()
            c.x[0] = wav_q142; lib.acnh_perf_gate_water_wave(ctypes.byref(c))
            assert c.x[0] == 1
            if lib.mock_get_water_calls() > bw: dry_r += 1
            else: dry_s += 1
        assert dry_r == 2 and dry_s == 14, f"40b dry plaza WaterWave expected 2/14 (3.75Hz), got {dry_r}/{dry_s}"
        # Skip 1 dry frame, then water enters view (0x00 -> 0x20): MUST refresh immediately on frame 0!
        f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
        c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view0_va; lib.hle_perf_planar_refl_draw(ctypes.byref(c))
        bw = lib.mock_get_water_calls()
        c.x[0] = wav_q142; lib.acnh_perf_gate_water_wave(ctypes.byref(c))
        assert lib.mock_get_water_calls() == bw, "40b dry frame #1 after run should skip"
        mem[view0_va + 0x401] = 0x20
        f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
        c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view0_va; lib.hle_perf_planar_refl_draw(ctypes.byref(c))
        bw = lib.mock_get_water_calls()
        c.x[0] = wav_q142; lib.acnh_perf_gate_water_wave(ctypes.byref(c))
        assert lib.mock_get_water_calls() == bw + 1, "40b WaterWave MUST refresh immediately when water enters view!"

        # 40c (Cut #4 + E10 put): PutItemMgr priority list cadence 10 (3 Hz) static / 4 (7.5 Hz) moving
        # under gov>=3 + instant move & cam-cut refresh!
        put_q142 = 0x112000
        f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
        c.x[0] = put_q142; lib.acnh_perf_gate_putitem_priority(ctypes.byref(c))  # prime
        put_st_r = put_st_s = 0
        for _ in range(20):
            f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
            bp = lib.mock_get_putitem_calls()
            c.x[0] = put_q142; lib.acnh_perf_gate_putitem_priority(ctypes.byref(c))
            if lib.mock_get_putitem_calls() > bp: put_st_r += 1
            else: put_st_s += 1
        assert put_st_r == 2 and put_st_s == 18, f"40c PutItem gov>=3 static expected 2/18 (3Hz), got {put_st_r}/{put_st_s}"
        # Skip 1 static frame, then smooth camera move (>=0.05u) MUST wake immediately!
        f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
        bp = lib.mock_get_putitem_calls()
        c.x[0] = put_q142; lib.acnh_perf_gate_putitem_priority(ctypes.byref(c))
        assert lib.mock_get_putitem_calls() == bp, "40c static frame #1 should skip"
        put_cx = 0.2
        f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(put_cx, 0.0, 50.0, put_cx, 0.0, 0.0, 1,0,0,-put_cx, 0,1,0,0, 0,0,1,-50.0)
        bp = lib.mock_get_putitem_calls()
        c.x[0] = put_q142; lib.acnh_perf_gate_putitem_priority(ctypes.byref(c))
        assert lib.mock_get_putitem_calls() == bp + 1, "40c PutItem MUST wake immediately on camera move!"
        # Continuous moving camera -> cadence 4 (7.5 Hz: 3/9 in 12 frames)!
        put_r = put_s = 0
        for _ in range(12):
            f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
            put_cx += 0.2
            lib.acnh_perf_update_live_camera(put_cx, 0.0, 50.0, put_cx, 0.0, 0.0, 1,0,0,-put_cx, 0,1,0,0, 0,0,1,-50.0)
            bp = lib.mock_get_putitem_calls()
            c.x[0] = put_q142; lib.acnh_perf_gate_putitem_priority(ctypes.byref(c))
            if lib.mock_get_putitem_calls() > bp: put_r += 1
            else: put_s += 1
        assert put_r == 3 and put_s == 9, f"40c PutItem gov>=3 moving expected 3/9 (7.5Hz), got {put_r}/{put_s}"
        # Camera cut forces immediate refresh even 1 frame after run!
        f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(30.0, 0.0, 50.0, 30.0, 0.0, 0.0, 1,0,0,-30.0, 0,1,0,0, 0,0,1,-50.0)
        bp = lib.mock_get_putitem_calls()
        c.x[0] = put_q142; lib.acnh_perf_gate_putitem_priority(ctypes.byref(c))
        assert lib.mock_get_putitem_calls() == bp + 1, "40c PutItem MUST refresh immediately on camera cut!"

        # 40d (Cut #4 + E10 spw) + Broadcast dry wav (cadence 8) + non-gov3 put (cadence 2):
        # First clear cam cut cooldown and verify gov==3 spw cadence 30 (1 run / 29 skips in 30 frames = 1 Hz)
        for _ in range(4):
            f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        spw30_r = 0
        for _ in range(30):
            f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
            bs = lib.mock_get_spawn0_calls()
            c.x[0] = 0x36000; lib.acnh_perf_gate_spawn_check(ctypes.byref(c))
            if lib.mock_get_spawn0_calls() > bs: spw30_r += 1
        assert spw30_r == 1, f"40d spw gov>=3 expected 1/30 (1Hz), got {spw30_r}"

        # 40e (Cut #4 snd): Opt-in gate_sound_atten=1 exact 8u / 20u / 50u / 80u boundaries under gov>=3 dense outdoor Island!
        lib.acnh_perf_apply_cfg_buf(b"gate_sound_atten=1\n")
        snd_40e = [
            ("at_8u",    0x3e000, 0x3e400,  8.0,  0),  # <=8u -> 30 Hz (cad 1)
            ("at_8_5u",  0x3e040, 0x3e410,  8.5, 12),  # 8..20u -> 15 Hz (cad 2)
            ("at_20u",   0x3e080, 0x3e420, 20.0, 12),  # <=20u -> 15 Hz (cad 2)
            ("at_20_5u", 0x3e0c0, 0x3e430, 20.5, 21),  # >20..50u -> 3.75 Hz (cad 8)
            ("at_55u",   0x3e100, 0x3e440, 55.0, 22),  # >50..80u -> 2.5 Hz (cad 12)
            ("at_90u",   0x3e140, 0x3e450, 90.0, 23),  # >80u -> 1.25 Hz (cad 24)
        ]
        f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
        for _, sva, pva, dx, _ in snd_40e:
            wr32(mem, sva + 0x18, 1)
            wrf32(mem, pva + 0, dx); wrf32(mem, pva + 4, 0.0); wrf32(mem, pva + 8, 0.0)
            c.x[0] = sva; c.x[1] = pva; lib.acnh_perf_gate_sound_atten(ctypes.byref(c))
        sk_40e = {n: 0 for n, *_ in snd_40e}
        for _ in range(24):
            f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
            for n, sva, pva, _, _ in snd_40e:
                b = lib.mock_get_sound_calls()
                c.x[0] = sva; c.x[1] = pva; lib.acnh_perf_gate_sound_atten(ctypes.byref(c))
                if lib.mock_get_sound_calls() == b: sk_40e[n] += 1
        for n, _, _, _, exp in snd_40e:
            assert sk_40e[n] == exp, f"40e snd {n} expected {exp}/24 skips, got {sk_40e[n]}"

        # 40f (Cut #4 mcull Path-C): Stationary shadow-only visible (0x400 & 0x402) 10 Hz cache + O(1)
        #                            proved_frame_margin reuse + exact invalidation on move/cut/near-frustum/vel/dirty!
        fr_slot40 = 0x0f008; fr_sp40 = 0x100000; fr_mgr40 = 0x100100; fr_sub40 = 0x101000
        shd_h40 = 0x103000; shd_a40 = 0x106000; shd_f40 = 0x108000
        mc_c0 = 0x10a000; act_c0 = 0x10ac00; xf_c0 = 0x10b000; mdl_c0 = 0x10b400  # 0x400 outside main (z=80)
        mc_c2 = 0x10c000; act_c2 = 0x10cc00; xf_c2 = 0x10d000; mdl_c2 = 0x10d400  # 0x402 outside main (z=80)
        mc_in = 0x10e000; act_in = 0x10ec00; xf_in = 0x10f000; mdl_in = 0x10f400  # 0x402 inside main (z=10) -> 0 skips!
        ctypes.memset(mem_ptr + 0x100000, 0, 0x10000)
        wr64(mem, fr_slot40, fr_sp40); wr64(mem, fr_sp40, fr_mgr40); wr64(mem, fr_mgr40 + 0x58, fr_sub40)
        f_m40 = fr_sub40 + 0x138
        # Main frustum: eye=(0,0,50), nz = 50 - z, near=1, far=300 (so z=80 has nz=-30 -> clr_near=31-r=29u > 0!)
        wrf32(mem, f_m40 + 0x00, 1.0); wrf32(mem, f_m40 + 0x14, 1.0); wrf32(mem, f_m40 + 0x28, 1.0); wrf32(mem, f_m40 + 0x2c, -50.0)
        wrf32(mem, f_m40 + 0xe0, 1.0); wrf32(mem, f_m40 + 0xe4, 300.0)
        # Shadow frustum INCLUDES z=80 (plane z <= 120): confirms shadow-only model is inside shadow frustum!
        wr64(mem, fr_sub40 + 0xe88, shd_h40); wr32(mem, shd_h40 + 0x1a70, 1); wr64(mem, shd_h40 + 0x1a78, shd_a40)
        wr64(mem, shd_a40 + 0x378, shd_f40); wr32(mem, shd_f40 + 0x438, 1)
        wrf32(mem, shd_f40 + 0x43c + 0x8, 1.0); wrf32(mem, shd_f40 + 0x43c + 0xc, 120.0)
        for mc_v, act_v, xf_v, mdl_v, flg, pz in (
            (mc_c0, act_c0, xf_c0, mdl_c0, 0x400, 80.0),
            (mc_c2, act_c2, xf_c2, mdl_c2, 0x402, 80.0),
            (mc_in, act_in, xf_in, mdl_in, 0x402, 10.0),
        ):
            wr32(mem, mc_v + 0x8f8, flg); wr64(mem, mc_v + 0x48, act_v); wr64(mem, mc_v + 0x8a8, mdl_v)
            wr64(mem, act_v + 0x68, xf_v); wrf32(mem, xf_v + 0x280, pz)
            wrf32(mem, mdl_v + 0x298, pz); wrf32(mem, mdl_v + 0x29c, 2.0)
        # Warm 8f mc_age + 1f pos-cache seed (MUST NOT skip during warmup!)
        for _ in range(9):
            f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            for mc_v in (mc_c0, mc_c2, mc_in):
                lib.mock_set_mcull_ret(0x55)
                c.x[0] = mc_v; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
                assert c.x[0] == 0x55, f"40f Path-C warmup violated for 0x{mc_v:x}!"
        # Smooth walking (move_dist = 0.5u < 1.5f) over 12 frames:
        #   - mc_c0 (0x400) & mc_c2 (0x402): 8/12 skips (10 Hz cadence 3), returning c.x[0] == 1!
        #   - mc_in (0x402 inside main frustum): 0/12 skips (zero pop-in!)!
        c0_sk = c2_sk = in_sk = 0
        for k in range(12):
            f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
            cx = 0.5 * (k + 1)
            lib.acnh_perf_update_live_camera(cx, 0.0, 50.0, cx, 0.0, 0.0, 1,0,0,-cx, 0,1,0,0, 0,0,1,-50.0)
            for mc_v, tag in ((mc_c0, "c0"), (mc_c2, "c2"), (mc_in, "in")):
                lib.mock_set_mcull_ret(0x55)
                c.x[0] = mc_v; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
                if c.x[0] == 1:
                    if tag == "c0": c0_sk += 1
                    elif tag == "c2": c2_sk += 1
                    else: in_sk += 1
                else:
                    assert c.x[0] == 0x55
        assert c0_sk == 8, f"40f Path-C (0x400) expected 8/12 skips (10Hz), got {c0_sk}"
        assert c2_sk == 8, f"40f Path-C (0x402) expected 8/12 skips (10Hz), got {c2_sk}"
        assert in_sk == 0, f"40f Path-C inside main frustum MUST NOT skip (0/12), got {in_sk}"

        # O(1) proved_frame_margin reuse test: align to phase%3 == 1 (prove), then break fr_slot40 on phase%3 == 2 -> STILL skips!
        cx = 6.0
        while (((mc_c0 >> 6) + f_q142 + 1) % 3) != 1:
            f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(cx, 0.0, 50.0, cx, 0.0, 0.0, 1,0,0,-cx, 0,1,0,0, 0,0,1,-50.0)
            c.x[0] = mc_c0; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
        # phase%3 == 1: proves main_clr & stores bit-15-tagged proved_frame_margin
        f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(cx, 0.0, 50.0, cx, 0.0, 0.0, 1,0,0,-cx, 0,1,0,0, 0,0,1,-50.0)
        lib.mock_set_mcull_ret(0x55)
        c.x[0] = mc_c0; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
        assert c.x[0] == 1, "40f Path-C skip #1 must prove & return 1!"
        # Break fr_slot40: phase%3 == 2 MUST hit O(1) proved_frame_margin cache (still returns 1!)
        wr64(mem, fr_slot40, 0)
        f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(cx + 0.4, 0.0, 50.0, cx + 0.4, 0.0, 0.0, 1,0,0,-(cx + 0.4), 0,1,0,0, 0,0,1,-50.0)
        lib.mock_set_mcull_ret(0x55)
        c.x[0] = mc_c0; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
        assert c.x[0] == 1, "40f Path-C skip #2 MUST hit O(1) proved_frame_margin cache!"
        # Bit-15 cross-path shield: flipping mc_c0 to 0x000 (Path-B) on next frame MUST NOT reuse Path-C's proof!
        wr32(mem, mc_c0 + 0x8f8, 0x000)
        f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(cx + 0.4, 0.0, 50.0, cx + 0.4, 0.0, 0.0, 1,0,0,-(cx + 0.4), 0,1,0,0, 0,0,1,-50.0)
        lib.mock_set_mcull_ret(0x55)
        c.x[0] = mc_c0; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
        assert c.x[0] == 0x55, "40f Path-B MUST NOT alias Path-C bit-15 proved_frame_margin!"
        # Restore frustum & test fast move (>=1.5f), vel!=0, xf_dirty!=0, and cam cut invalidations!
        wr64(mem, fr_slot40, fr_sp40); wr32(mem, mc_c0 + 0x8f8, 0x400)
        while (((mc_c0 >> 6) + f_q142 + 1) % 3) != 1:
            f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(cx + 0.4, 0.0, 50.0, cx + 0.4, 0.0, 0.0, 1,0,0,-(cx + 0.4), 0,1,0,0, 0,0,1,-50.0)
            c.x[0] = mc_c0; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
        # Fast move 1.6u >= 1.5f -> MUST run orig (0x55)!
        f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(cx + 2.0, 0.0, 50.0, cx + 2.0, 0.0, 0.0, 1,0,0,-(cx + 2.0), 0,1,0,0, 0,0,1,-50.0)
        lib.mock_set_mcull_ret(0x55); c.x[0] = mc_c0; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
        assert c.x[0] == 0x55, "40f Path-C move_dist >= 1.5f MUST run orig!"
        # Next frame static -> phase%3 == 2 -> check vel!=0 and xf_dirty!=0 reject!
        f_q142 += 1; lib.acnh_perf_on_frame_end(f_q142, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(cx + 2.0, 0.0, 50.0, cx + 2.0, 0.0, 0.0, 1,0,0,-(cx + 2.0), 0,1,0,0, 0,0,1,-50.0)
        wrf32(mem, xf_c0 + 0x290, 0.2); lib.mock_set_mcull_ret(0x55); c.x[0] = mc_c0; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
        assert c.x[0] == 0x55, "40f Path-C vel != 0 MUST reject!"
        wrf32(mem, xf_c0 + 0x290, 0.0); mem[xf_c0 + 0x2c8] = 1
        lib.mock_set_mcull_ret(0x55); c.x[0] = mc_c0; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
        assert c.x[0] == 0x55, "40f Path-C xf_dirty != 0 MUST reject!"
        mem[xf_c0 + 0x2c8] = 0
        # Camera cut -> MUST run orig!
        lib.acnh_perf_update_live_camera(cx + 22.0, 0.0, 50.0, cx + 22.0, 0.0, 0.0, 1,0,0,-(cx + 22.0), 0,1,0,0, 0,0,1,-50.0)
        lib.mock_set_mcull_ret(0x55); c.x[0] = mc_c0; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
        assert c.x[0] == 0x55, "40f Path-C cam cut MUST run orig!"
        wr64(mem, fr_slot40, 0)

        # 40g: Non-gov3 spw (draws>=400 -> cad 10, draws=350 -> cad 5), non-gov3 put (cad 2), & dry Broadcast wav (draws=150 -> cad 8)!
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_apply_cfg_buf(b"depth_shadow_off=1\n")  # Wave W5.6: opt-in to test Wave R1 B1 hysteresis!
        c = make_cpu()
        f_b = 0
        # Broadcast dry 3D scene (draws=150 < 300, stationary camera + view0+0x401 == 0 via hle_perf_ssao_draw -> wav cadence 8!)
        for _ in range(20):
            f_b += 1; lib.acnh_perf_on_frame_end(f_b, 150, 26_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        mem[view0_va + 8] = 0; mem[view0_va + 0x401] = 0x00
        f_b += 1; lib.acnh_perf_on_frame_end(f_b, 150, 26_000_000)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        c.x[0] = 0xa1000; c.x[1] = 0xa2000; c.x[2] = view0_va; c.x[3] = 0xa3000; lib.hle_perf_ssao_draw(ctypes.byref(c))
        c.x[0] = wav_q142; lib.acnh_perf_gate_water_wave(ctypes.byref(c))  # prime
        bc_r = bc_s = 0
        for _ in range(16):
            f_b += 1; lib.acnh_perf_on_frame_end(f_b, 150, 26_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            c.x[0] = 0xa1000; c.x[1] = 0xa2000; c.x[2] = view0_va; c.x[3] = 0xa3000; lib.hle_perf_ssao_draw(ctypes.byref(c))
            bw = lib.mock_get_water_calls()
            c.x[0] = wav_q142; lib.acnh_perf_gate_water_wave(ctypes.byref(c))
            if lib.mock_get_water_calls() > bw: bc_r += 1
            else: bc_s += 1
        assert bc_r == 2 and bc_s == 14, f"40g stationary dry Broadcast (150 draws) WaterWave expected 2/14 (3.75Hz), got {bc_r}/{bc_s}"
        # Moderate 350-draw non-gov3 under pressure: spw cadence 5 (2/10) and put cadence 2 (5/10)!
        for _ in range(10):
            f_b += 1; lib.acnh_perf_on_frame_end(f_b, 350, 35_000_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 0
        c.x[0] = put_q142; lib.acnh_perf_gate_putitem_priority(ctypes.byref(c))  # prime
        spw5_r = put2_r = 0
        for _ in range(10):
            f_b += 1; lib.acnh_perf_on_frame_end(f_b, 350, 35_000_000)
            bs = lib.mock_get_spawn0_calls(); c.x[0] = 0x36000; lib.acnh_perf_gate_spawn_check(ctypes.byref(c))
            if lib.mock_get_spawn0_calls() > bs: spw5_r += 1
            bp = lib.mock_get_putitem_calls(); c.x[0] = put_q142; lib.acnh_perf_gate_putitem_priority(ctypes.byref(c))
            if lib.mock_get_putitem_calls() > bp: put2_r += 1
        assert spw5_r == 2, f"40g spw draws=350 gov=0 expected 2/10 (6Hz), got {spw5_r}"
        assert put2_r == 5, f"40g put draws=350 gov=0 expected 5/10 (15Hz), got {put2_r}"
        # draws=420 (>=400, gov<3): spw cadence 10 (1/10)!
        spw10_r = 0
        for _ in range(10):
            f_b += 1; lib.acnh_perf_on_frame_end(f_b, 420, 35_000_000)
            bs = lib.mock_get_spawn0_calls(); c.x[0] = 0x36000; lib.acnh_perf_gate_spawn_check(ctypes.byref(c))
            if lib.mock_get_spawn0_calls() > bs: spw10_r += 1
        assert spw10_r == 1, f"40g spw draws=420 (>=400, gov<3) expected 1/10 (3Hz), got {spw10_r}"

        print("[PASS] Test 40: Wave Q14.2 pack (Cut #3 prop sprint-invariant 15Hz & >14u NPC/prop 3.75Hz rigid reproject + Player/close-NPC shields, Cut #4 wav 10Hz/3.75Hz dry view0+0x401 + re-entry refresh, put 7.5Hz + cam-cut, spw 5/10/15, snd 8/20u, mcull Path-C 0x400/0x402 10Hz + proved_frame_margin)")

        # ---- Test 41: Wave Q15 Pack (pcloth gov>=3 non-banked 1/30s cloth_lod=1 vs gov=2 2x-dt LOD 0,
        #               BoneCopyModelComponent pos fallback + ModelUnitNW bone0 unity scale + elem+28 blend==0 skip
        #               + strict (0,1) fade rejection, Tier-2B 14u/24u exact boundaries + cam-cut + fish/sea shields!) ----
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        lib.mock_set_harness_core(1)
        c = make_cpu()
        c.sp = 0x180000
        f_q15 = 0
        # Ramp dense outdoor Island to gov == 3 first, then drop cleanly to gov == 2 to test gov=2 vs gov=3!
        for _ in range(45):
            f_q15 += 1; lib.acnh_perf_on_frame_end(f_q15, 950, 38_000_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 3
        for _ in range(45):
            f_q15 += 1; lib.acnh_perf_on_frame_end(f_q15, 950, 27_500_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 2, f"Q15 expected gov==2, got {lib.acnh_perf_get_cpu_gov_level()}"

        big_mem15 = mmap.mmap(-1, 0x4300000)
        big_arr15 = None
        try:
            big_arr15 = (ctypes.c_uint8 * 0x4300000).from_buffer(big_mem15)
            big_ptr15 = ctypes.addressof(big_arr15)
            wr64(big_arr15, 0x042d0670, 0x00100000)
            wr64(big_arr15, 0x042d0660, 0x00100100); big_arr15[0x00100100] = 0
            wr64(big_arr15, 0x042d1740, 0x00100200)
            wr64(big_arr15, 0x042d17b0, 0x00100300)
            for off_id in (0, 20, 40): wrf32(big_arr15, 0x00100300 + off_id, 1.0)

            # Shared BoneCopyModelComponent vtable (vt+0x1c0 = 0x010345a0) & ModelUnitNW vtable (vt+0x70 = 0x02ad78f0)
            bc_vt15 = 0x158000
            wr64(big_arr15, bc_vt15 + 0x1c0, 0x010345a0)
            unit_vt15 = 0x158400
            wr64(big_arr15, unit_vt15 + 0x70, 0x02ad78f0)

            def setup_q15_cloth(base, pid, avt, bit17=False, bone0_scale=1.0,
                                model_at_origin=False, xf_pos_x=2.0,
                                use_bonecopy_vt=False, blends=(0x3f800000,),
                                elem25_flags=0):
                cl = base; x22 = base + 0x100; skel = base + 0x200; arr_e = base + 0x300
                r_arr = base + 0x400; l1 = base + 0x500; l2 = base + 0x580; l3 = base + 0x600
                mc = base + 0x700; mdl = base + 0x1200; act = base + 0x1600; xf = base + 0x1900
                u_arr = base + 0x1d00; u_ent = base + 0x1d20; unit = base + 0x1e00
                usk = base + 0x2000; bmtx = base + 0x2100
                if bit17: wr32(big_arr15, cl + 0x48, 1 << 17)
                cnt = len(blends)
                wr32(big_arr15, cl + 0x10, cnt); wr32(big_arr15, cl + 0x18, arr_e); wr32(big_arr15, cl + 0x50, x22)
                for i, bl in enumerate(blends):
                    ee = arr_e + i * 72
                    wr32(big_arr15, ee + 24, 1 | ((elem25_flags & 0xff) << 8))
                    wr32(big_arr15, ee + 28, bl)
                    wr32(big_arr15, ee + 32, 6)
                    rr = r_arr + i * 56
                    for off_r in (0, 20, 40): wrf32(big_arr15, rr + off_r, 1.0)
                    wr32(big_arr15, rr + 48, 0); wr32(big_arr15, rr + 52, 0)
                    ll1 = l1 + (i << 4); ll2 = l2 + (i << 4); ll3 = l3 + i * 168
                    wr32(big_arr15, ll1 + 0, 1); wr32(big_arr15, ll1 + 8, ll2)
                    wr32(big_arr15, ll2 + 0, 1); wr32(big_arr15, ll2 + 8, ll3)
                    wr32(big_arr15, ll3 + 112, 0)
                wr32(big_arr15, x22 + 8, cnt); wr32(big_arr15, x22 + 16, l1)
                wr32(big_arr15, x22 + 24, cnt); wr32(big_arr15, x22 + 32, r_arr)
                # Point x22+40 (skel / gsys::Model*) to mdl so perf_cloth_check_bone0_unity inspects mdl's bone 0!
                wr32(big_arr15, x22 + 40, mdl)
                wr64(big_arr15, mdl + 0x38, u_arr); wr64(big_arr15, u_arr, u_ent); wr64(big_arr15, u_ent, unit)
                wr64(big_arr15, unit + 0x00, unit_vt15); wr64(big_arr15, unit + 0x110, usk)
                wr64(big_arr15, usk + 0x20, bmtx)
                # Column-major 4x4 root bone 0 (0x02ad78f0 layout: col0 at +0,+4,+8; col1 at +16,+20,+24; col2 at +32,+36,+40)
                wrf32(big_arr15, bmtx + 0x00, bone0_scale)
                wrf32(big_arr15, bmtx + 0x14, bone0_scale)
                wrf32(big_arr15, bmtx + 0x28, bone0_scale)
                if use_bonecopy_vt:
                    wr64(big_arr15, mc + 0x00, bc_vt15)
                wr64(big_arr15, mc + 0x48, act); wr64(big_arr15, mc + 0x8a8, mdl); wr32(big_arr15, mc + 0x8f8, 0x202)
                wr64(big_arr15, act + 0x00, avt); wr32(big_arr15, act + 0x15c, pid); wr64(big_arr15, act + 0x68, xf)
                wrf32(big_arr15, xf + 0x278, xf_pos_x)
                if not model_at_origin:
                    wrf32(big_arr15, mdl + 0x238, 1.0); wrf32(big_arr15, mdl + 0x24c, 1.0); wrf32(big_arr15, mdl + 0x260, 1.0)
                    wrf32(big_arr15, mdl + 0x244, xf_pos_x)
                    for o in (0x268, 0x26c, 0x270, 0x274, 0x278, 0x27c): wrf32(big_arr15, mdl + o, 1.0)
                return cl, mc, mdl, xf, bmtx

            # Parent player cloth (unity bone 0) & non-unity parent cloth (scale 1.5 bone 0)
            cl_par_ok,  _, _, _, _           = setup_q15_cloth(0x160000,   1, 0x040e3578, False, 1.0, False, 2.0)
            cl_par_bad, _, _, _, _           = setup_q15_cloth(0x164000,   1, 0x040e3578, False, 1.5, False, 2.0)
            # 41a: PlayerPartsHair tested first under gov == 2 (conserved 2x dt + LOD 0), then gov == 3 (1/30s + LOD 1)!
            cl_g23, mc_g23, mdl_g23, _, _    = setup_q15_cloth(0x168000, 124, 0x040e6488, True,  1.0, False, 2.0)
            # 41b: BoneCopyModelComponent PlayerPartsTops with child mdl at (0,0,0), live xf pos, bit17, NO mc+0xdc0!
            cl_bc,  mc_bc,  mdl_bc,  xf_bc, bmtx_bc = setup_q15_cloth(0x16c000, 116, 0x040e6920, True, 1.0, True, 2.0, True)
            # 41b.2: CharaMake true origin (both model and xf at 0,0,0) -> LOD 1, 0 skips!
            cl_cm,  mc_cm,  mdl_cm,  _, _    = setup_q15_cloth(0x170000, 124, 0x040e6488, False, 1.0, True,  0.0, False)
            # 41c: elem+28 blend==0 pure skip (0 fa00 calls), elem+25&0x10 reject, mixed (1.0+0.0), partial fade (0.5)!
            cl_b0,  mc_b0,  mdl_b0,  _, _    = setup_q15_cloth(0x174000, 116, 0x040e6920, False, 1.0, False, 2.0, False, (0x00000000,))
            cl_b0s, mc_b0s, mdl_b0s, _, _    = setup_q15_cloth(0x178000, 116, 0x040e6920, False, 1.0, False, 2.0, False, (0x00000000,), 0x10)
            cl_bm,  mc_bm,  mdl_bm,  _, _    = setup_q15_cloth(0x17c000, 116, 0x040e6920, False, 1.0, False, 2.0, False, (0x3f800000, 0x00000000))
            cl_bf,  mc_bf,  mdl_bf,  _, _    = setup_q15_cloth(0x180000, 116, 0x040e6920, False, 1.0, False, 2.0, False, (0x3f000000,))
            # Player body shield (pid == 1): MUST remain 100% 30 Hz under gov == 3!
            cl_pl15, mc_pl15, mdl_pl15, _, _ = setup_q15_cloth(0x184000,   1, 0x040e3578, False, 1.0, False, 2.0)

            lib.mock_enable_fa00(True)
            c15 = Cpu(); c15.mem = big_ptr15; c15.sp = 0x1a0000
            dt30 = 1.0 / 30.0

            # Warm 5 frames at gov == 2 (hold 27.5ms)
            for k in range(5):
                f_q15 += 1; lib.acnh_perf_on_frame_end(f_q15, 950, 27_500_000)
                lib.acnh_perf_update_live_camera(0.2 * k, 0.0, 50.0, 0.2 * k, 0.0, 0.0, 1,0,0,-0.2 * k, 0,1,0,0, 0,0,1,-50.0)
                for cl_i, mc_i, mdl_i, par_i in (
                    (cl_g23, mc_g23, mdl_g23, cl_par_ok), (cl_bc, mc_bc, mdl_bc, cl_par_ok),
                    (cl_cm, mc_cm, mdl_cm, 0), (cl_b0, mc_b0, mdl_b0, 0),
                    (cl_b0s, mc_b0s, mdl_b0s, 0), (cl_bm, mc_bm, mdl_bm, 0),
                    (cl_bf, mc_bf, mdl_bf, 0), (cl_pl15, mc_pl15, mdl_pl15, 0),
                ):
                    if cl_i not in (cl_bc, cl_cm):
                        wrf32(big_arr15, mdl_i + 0x244, 2.0 + 0.2 * k)
                    elif cl_i == cl_bc:
                        wrf32(big_arr15, xf_bc + 0x278, 2.0 + 0.2 * k)
                    c15.x[0] = cl_i; c15.x[1] = mdl_i; c15.x[3] = par_i; set_vf32(c15, 0, dt30)
                    lib.acnh_perf_set_phive_cloth_mc_hint(mc_i)
                    lib.hle_perf_phive_cloth_calc(ctypes.byref(c15))
                    lib.acnh_perf_set_phive_cloth_mc_hint(0)

            # 41a.1: Under gov == 2, PlayerPartsHair keeps conserved 2x dt + cloth_lod == 0!
            assert lib.acnh_perf_get_cpu_gov_level() == 2
            g2_sim = g2_rep = 0
            for k in range(5, 11):
                f_q15 += 1; lib.acnh_perf_on_frame_end(f_q15, 950, 27_500_000)
                lib.acnh_perf_update_live_camera(0.2 * k, 0.0, 50.0, 0.2 * k, 0.0, 0.0, 1,0,0,-0.2 * k, 0,1,0,0, 0,0,1,-50.0)
                wrf32(big_arr15, mdl_g23 + 0x244, 2.0 + 0.2 * k)
                bs, br = lib.mock_get_pcloth_calls(), lib.mock_get_fa00_calls()
                c15.x[0] = cl_g23; c15.x[1] = mdl_g23; c15.x[3] = cl_par_ok; set_vf32(c15, 0, dt30)
                lib.acnh_perf_set_phive_cloth_mc_hint(mc_g23)
                lib.hle_perf_phive_cloth_calc(ctypes.byref(c15))
                lib.acnh_perf_set_phive_cloth_mc_hint(0)
                if lib.mock_get_pcloth_calls() > bs:
                    g2_sim += 1
                    if g2_rep > 0:
                        assert math.isclose(lib.mock_get_pcloth_last_dt(), 2.0 * dt30, rel_tol=1e-4), "41a gov==2 must conserve 2x dt!"
                        assert lib.mock_get_pcloth_last_lod() == 0, "41a gov==2 2x dt MUST force cloth_lod==0!"
                if lib.mock_get_fa00_calls() > br:
                    g2_rep += 1
            assert g2_sim == 3 and g2_rep == 3, f"41a gov==2 expected 3/3, got {g2_sim}/{g2_rep}"

            # Ramp back to gov == 3!
            for k in range(11, 40):
                f_q15 += 1; lib.acnh_perf_on_frame_end(f_q15, 950, 38_000_000)
                lib.acnh_perf_update_live_camera(0.2 * k, 0.0, 50.0, 0.2 * k, 0.0, 0.0, 1,0,0,-0.2 * k, 0,1,0,0, 0,0,1,-50.0)
            assert lib.acnh_perf_get_cpu_gov_level() == 3

            # Transition frame (gov 2 -> gov 3): any banked pending_dt from gov==2 MUST flush cleanly
            # via clamp_wake_dt at exact 1/30s dt + cloth_lod==1 (zero 2x-dt spike on mode switch)!
            cam_x = 8.0
            f_q15 += 1; lib.acnh_perf_on_frame_end(f_q15, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(cam_x, 0.0, 50.0, cam_x, 0.0, 0.0, 1,0,0,-cam_x, 0,1,0,0, 0,0,1,-50.0)
            for cl_i, mc_i, mdl_i, par_i in (
                (cl_g23, mc_g23, mdl_g23, cl_par_ok),
                (cl_bc,  mc_bc,  mdl_bc,  cl_par_ok),
                (cl_b0,  mc_b0,  mdl_b0,  0),
                (cl_bm,  mc_bm,  mdl_bm,  0),
            ):
                if cl_i == cl_bc:
                    wrf32(big_arr15, xf_bc + 0x278, cam_x + 2.0)
                else:
                    wrf32(big_arr15, mdl_i + 0x244, cam_x + 2.0)
                bs = lib.mock_get_pcloth_calls()
                c15.x[0] = cl_i; c15.x[1] = mdl_i; c15.x[3] = par_i; set_vf32(c15, 0, dt30)
                lib.acnh_perf_set_phive_cloth_mc_hint(mc_i)
                lib.hle_perf_phive_cloth_calc(ctypes.byref(c15))
                lib.acnh_perf_set_phive_cloth_mc_hint(0)
                if lib.mock_get_pcloth_calls() > bs:
                    assert math.isclose(lib.mock_get_pcloth_last_dt(), dt30, rel_tol=1e-4)
                    assert lib.mock_get_pcloth_last_lod() == 1

            # 41a.2 + 41b + 41c under gov == 3 over 10 walking frames:
            st15 = {n: [0, 0, 0] for n in ("g3", "bc", "cm", "b0", "b0s", "bm", "bf", "pl")}  # [sim, skip_fast, fa00]
            for k in range(10):
                f_q15 += 1; lib.acnh_perf_on_frame_end(f_q15, 950, 38_000_000)
                cam_x += 0.3
                lib.acnh_perf_update_live_camera(cam_x, 0.0, 50.0, cam_x, 0.0, 0.0, 1,0,0,-cam_x, 0,1,0,0, 0,0,1,-50.0)
                # g3 (PlayerPartsHair): 5 sim (exact dt30 + LOD 1!) + 5 reproject (fa00 flag=1)!
                wrf32(big_arr15, mdl_g23 + 0x244, cam_x + 2.0)
                bs, br = lib.mock_get_pcloth_calls(), lib.mock_get_fa00_calls()
                c15.x[0] = cl_g23; c15.x[1] = mdl_g23; c15.x[3] = cl_par_ok; set_vf32(c15, 0, dt30)
                lib.acnh_perf_set_phive_cloth_mc_hint(mc_g23)
                lib.hle_perf_phive_cloth_calc(ctypes.byref(c15))
                lib.acnh_perf_set_phive_cloth_mc_hint(0)
                if lib.mock_get_pcloth_calls() > bs:
                    st15["g3"][0] += 1
                    assert math.isclose(lib.mock_get_pcloth_last_dt(), dt30, rel_tol=1e-4)
                    assert lib.mock_get_pcloth_last_lod() == 1
                if lib.mock_get_fa00_calls() > br:
                    st15["g3"][2] += 1

                # bc (BoneCopyModelComponent Cloth #2: model=(0,0,0), xf=live, bit17, NO mc+0xdc0, bone0 unity!):
                # Must reject when parent_known=False (will_skip/fast_cpu safe), and hit 5/10 fast_cpu when parent_known=True!
                wrf32(big_arr15, xf_bc + 0x278, cam_x + 2.0)
                assert not lib.acnh_perf_will_skip_phive_cloth(big_ptr15, cl_bc, mc_bc), "41b BoneCopy+bit17 must not guess when !parent_known!"
                assert not lib.acnh_perf_try_skip_phive_cloth_fast_cpu(ctypes.byref(c15), cl_bc, mc_bc, dt30, 0, False)
                br = lib.mock_get_fa00_calls()
                if lib.acnh_perf_try_skip_phive_cloth_fast_cpu(ctypes.byref(c15), cl_bc, mc_bc, dt30, cl_par_ok, True):
                    st15["bc"][1] += 1
                    if lib.mock_get_fa00_calls() > br: st15["bc"][2] += 1
                else:
                    bs = lib.mock_get_pcloth_calls()
                    c15.x[0] = cl_bc; c15.x[1] = mdl_bc; c15.x[3] = cl_par_ok; set_vf32(c15, 0, dt30)
                    lib.acnh_perf_set_phive_cloth_mc_hint(mc_bc)
                    lib.hle_perf_phive_cloth_calc(ctypes.byref(c15))
                    lib.acnh_perf_set_phive_cloth_mc_hint(0)
                    if lib.mock_get_pcloth_calls() > bs:
                        st15["bc"][0] += 1
                        assert math.isclose(lib.mock_get_pcloth_last_dt(), dt30, rel_tol=1e-4)
                        assert lib.mock_get_pcloth_last_lod() == 1

                # cm (CharaMake true origin): 10/10 sim at LOD 1 (0 skips!)
                bs = lib.mock_get_pcloth_calls()
                c15.x[0] = cl_cm; c15.x[1] = mdl_cm; c15.x[3] = 0; set_vf32(c15, 0, dt30)
                lib.acnh_perf_set_phive_cloth_mc_hint(mc_cm)
                lib.hle_perf_phive_cloth_calc(ctypes.byref(c15))
                lib.acnh_perf_set_phive_cloth_mc_hint(0)
                if lib.mock_get_pcloth_calls() > bs:
                    st15["cm"][0] += 1
                    assert lib.mock_get_pcloth_last_lod() == 1

                # b0 (blend==0.0f pure skip -> 0 fa00 calls!), b0s (elem+25&0x10 -> reject!),
                # bm (mixed 1.0+0.0 -> 5 fa00 calls!), bf (fade 0.5 -> reject 10/10 sim!), pl (Player body -> 10/10 sim!)
                for tag, cl_i, mc_i, mdl_i in (
                    ("b0", cl_b0, mc_b0, mdl_b0), ("b0s", cl_b0s, mc_b0s, mdl_b0s),
                    ("bm", cl_bm, mc_bm, mdl_bm), ("bf", cl_bf, mc_bf, mdl_bf),
                    ("pl", cl_pl15, mc_pl15, mdl_pl15),
                ):
                    wrf32(big_arr15, mdl_i + 0x244, cam_x + 2.0)
                    br = lib.mock_get_fa00_calls()
                    if lib.acnh_perf_try_skip_phive_cloth_fast_cpu(ctypes.byref(c15), cl_i, mc_i, dt30, 0, True):
                        st15[tag][1] += 1
                        if lib.mock_get_fa00_calls() > br: st15[tag][2] += 1
                    else:
                        bs = lib.mock_get_pcloth_calls()
                        c15.x[0] = cl_i; c15.x[1] = mdl_i; c15.x[3] = 0; set_vf32(c15, 0, dt30)
                        lib.acnh_perf_set_phive_cloth_mc_hint(mc_i)
                        lib.hle_perf_phive_cloth_calc(ctypes.byref(c15))
                        lib.acnh_perf_set_phive_cloth_mc_hint(0)
                        if lib.mock_get_pcloth_calls() > bs: st15[tag][0] += 1

            assert st15["g3"]  == [0, 0, 10], f"41a/Q16 gov==3 PlayerParts expected [0 sim, 0 fast, 10 fa00], got {st15['g3']}"
            assert st15["bc"]  == [0, 10, 10],f"41b/Q16 BoneCopy Cloth#2 expected [0 sim, 10 fast, 10 fa00], got {st15['bc']}"
            assert st15["cm"]  == [10, 0, 0], f"41b CharaMake origin expected [10 sim, 0, 0], got {st15['cm']}"
            assert st15["b0"]  == [0, 10, 0], f"41c/Q16 blend==0.0f MUST skip 10/10 with 0 fa00 calls, got {st15['b0']}"
            assert st15["b0s"] == [10, 0, 0], f"41c blend==0.0f + elem+25&0x10 MUST reject (10/10 sim), got {st15['b0s']}"
            assert st15["bm"]  == [0, 10, 10],f"41c/Q16 mixed (1.0+0.0) expected [0 sim, 10 fast, 10 fa00], got {st15['bm']}"
            assert st15["bf"]  == [10, 0, 0], f"41c partial fade (0.5f) MUST strictly reject (10/10 sim), got {st15['bf']}"
            assert st15["pl"]  == [5, 5, 5], f"41a/R2-C3 Real Wii U gov==3 Player body expected [5 sim, 5 fast, 5 fa00], got {st15['pl']}"

            # Verify Wave Q15 non-banked 15 Hz LOD 1 fallback path stays 100% intact under q16_rigid_cloth=0 rollback!
            lib.acnh_perf_apply_cfg_buf(b"q16_rigid_cloth=0\n")
            rb_sim = rb_fa00 = 0
            for _ in range(10):
                f_q15 += 1; lib.acnh_perf_on_frame_end(f_q15, 950, 38_000_000)
                cam_x += 0.3
                lib.acnh_perf_update_live_camera(cam_x, 0.0, 50.0, cam_x, 0.0, 0.0, 1,0,0,-cam_x, 0,1,0,0, 0,0,1,-50.0)
                wrf32(big_arr15, mdl_g23 + 0x244, cam_x + 2.0)
                bs, br = lib.mock_get_pcloth_calls(), lib.mock_get_fa00_calls()
                c15.x[0] = cl_g23; c15.x[1] = mdl_g23; c15.x[3] = cl_par_ok; set_vf32(c15, 0, dt30)
                lib.acnh_perf_set_phive_cloth_mc_hint(mc_g23)
                lib.hle_perf_phive_cloth_calc(ctypes.byref(c15))
                lib.acnh_perf_set_phive_cloth_mc_hint(0)
                if lib.mock_get_pcloth_calls() > bs:
                    rb_sim += 1
                    assert math.isclose(lib.mock_get_pcloth_last_dt(), dt30, rel_tol=1e-4)
                    assert lib.mock_get_pcloth_last_lod() == 1
                if lib.mock_get_fa00_calls() > br:
                    rb_fa00 += 1
            assert rb_sim == 5 and rb_fa00 == 5, f"41a q16_rigid_cloth=0 rollback expected 5/5 (Q15 15Hz LOD 1), got {rb_sim}/{rb_fa00}"
            lib.acnh_perf_apply_cfg_buf(b"q16_rigid_cloth=1\n")

            # 41b.3: Non-unity parent bone0 (cl_par_bad, scale 1.5) OR non-unity self bone0 MUST strictly reject!
            for _ in range(4):
                f_q15 += 1; lib.acnh_perf_on_frame_end(f_q15, 950, 38_000_000)
                cam_x += 0.3
                lib.acnh_perf_update_live_camera(cam_x, 0.0, 50.0, cam_x, 0.0, 0.0, 1,0,0,-cam_x, 0,1,0,0, 0,0,1,-50.0)
                wrf32(big_arr15, xf_bc + 0x278, cam_x + 2.0)
                assert not lib.acnh_perf_try_skip_phive_cloth_fast_cpu(ctypes.byref(c15), cl_bc, mc_bc, dt30, cl_par_bad, True), (
                    "41b non-unity parent bone0 (scale 1.5) MUST strictly reject!"
                )
            wrf32(big_arr15, bmtx_bc + 0x00, 1.5)
            for _ in range(4):
                f_q15 += 1; lib.acnh_perf_on_frame_end(f_q15, 950, 38_000_000)
                cam_x += 0.3
                lib.acnh_perf_update_live_camera(cam_x, 0.0, 50.0, cam_x, 0.0, 0.0, 1,0,0,-cam_x, 0,1,0,0, 0,0,1,-50.0)
                wrf32(big_arr15, xf_bc + 0x278, cam_x + 2.0)
                assert not lib.acnh_perf_try_skip_phive_cloth_fast_cpu(ctypes.byref(c15), cl_bc, mc_bc, dt30, cl_par_ok, True), (
                    "41b non-unity self bone0 (scale 1.5) MUST strictly reject!"
                )
            lib.mock_enable_fa00(False)
        finally:
            big_arr15 = None
            big_mem15.close()

        # 41d: Tier-2B msync exact 14.0u / 24.0u boundaries + instant cam-cut refresh + Player/Parts/Villager/Insect/Fish/SeaCreature shields!
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        for _ in range(4):
            f_q15 += 1; lib.acnh_perf_on_frame_end(f_q15, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        vt_q15 = 0x138000; xf_vt15 = 0x138400; anim_q15 = 0x138800
        ctypes.memset(mem_ptr + vt_q15, 0, 0x1000)
        wr64(mem, vt_q15 + 0x1b8, 0x01044c70); wr64(mem, vt_q15 + 0x1c0, 0x01044d00)
        wr64(mem, xf_vt15 + 0x188, 0x0102e580); wr64(mem, xf_vt15 + 0x190, 0x010262f0)
        wr32(mem, anim_q15 + 0x48, 1)
        def setup_t2b_q15(base, vt_a, pid, px):
            mc = base; act = base + 0x900; xf = base + 0xc00; mdl = base + 0x1000
            ctypes.memset(mem_ptr + base, 0, 0x1400)
            wr64(mem, mc + 0x00, vt_q15); wr64(mem, mc + 0x48, act); wr64(mem, mc + 0x8a8, mdl)
            wr32(mem, mc + 0x8f8, 0x202)
            wr64(mem, act + 0x00, vt_a); wr32(mem, act + 0x150, 1); wr32(mem, act + 0x15c, pid)
            wr64(mem, act + 0x60, mc); wr64(mem, act + 0x68, xf); wr64(mem, xf + 0x00, xf_vt15)
            for o in (0x2a0, 0x2a4, 0x2a8): wrf32(mem, xf + o, 1.0)
            for o in (0x268, 0x26c, 0x270): wrf32(mem, mdl + o, 1.0)
            wrf32(mem, xf + 0x278, px); wrf32(mem, mdl + 0x244, px)
            wrf32(mem, mdl + 0x238, 1.0); wrf32(mem, mdl + 0x24c, 1.0); wrf32(mem, mdl + 0x260, 1.0)
            wr64(mem, mdl + 0x50, anim_q15)
            return mc, xf
        t2b_specs = [
            ("d14_0",  0x13a000, 0x04061de8,  10, 14.0, 0),  # <= 14.0u: 30 Hz
            ("d14_5",  0x13c000, 0x04061de8,  10, 14.5, 3),  # > 14.0u..24.0u: 15 Hz
            ("d24_0",  0x13e000, 0x04061de8,  10, 24.0, 3),  # <= 24.0u: 15 Hz
            ("d24_5",  0x140000, 0x040f4030,  10, 24.5, 4),  # > 24.0u: 10 Hz
            ("sh_pl",  0x142000, 0x040e3578,   1, 30.0, 0),  # Player shield
            ("sh_pp",  0x144000, 0x040e6488, 124, 30.0, 0),  # PlayerParts shield
            ("sh_vl",  0x146000, 0x040d58a0,   6, 30.0, 0),  # Villager shield
            ("sh_in",  0x148000, 0x04061de8,  84, 30.0, 0),  # Insect shield
            ("sh_fi",  0x14a000, 0x04061de8, 135, 18.0, 0),  # Fish shield @ 18u (inside 14..20u Tier-2B zone!)
            ("sh_sc",  0x14c000, 0x04061de8, 137, 30.0, 0),  # SeaCreature shield
        ]
        t2b_objs = [(n, *setup_t2b_q15(b, vt, pid, px), exp) for n, b, vt, pid, px, exp in t2b_specs]
        wr32(mem, t2b_objs[6][1] + 0xba0, 1)  # Speaking Villager -> bypasses Mode-A silent bystander, tests Tier-2B shield!
        for _ in range(9):
            f_q15 += 1; lib.acnh_perf_on_frame_end(f_q15, 950, 38_000_000)
            for _, mc_i, xf_i, _ in t2b_objs:
                c.x[0] = mc_i; c.x[1] = xf_i; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        sk_q15 = {n: 0 for n, *_ in t2b_objs}
        for _ in range(6):
            f_q15 += 1; lib.acnh_perf_on_frame_end(f_q15, 950, 38_000_000)
            for n, mc_i, xf_i, _ in t2b_objs:
                bm = lib.mock_get_msync_calls() + lib.mock_get_calc_mtx_calls()
                c.x[0] = mc_i; c.x[1] = xf_i; lib.hle_perf_model_sync_transform(ctypes.byref(c))
                if (lib.mock_get_msync_calls() + lib.mock_get_calc_mtx_calls()) == bm:
                    sk_q15[n] += 1
        for n, _, _, exp in t2b_objs:
            assert sk_q15[n] == exp, f"41d Tier-2B {n} expected {exp}/6 skips, got {sk_q15[n]}"
        # Instant camera-cut refresh: jump camera -> 0 skips even on far 24.5u prop!
        f_q15 += 1; lib.acnh_perf_on_frame_end(f_q15, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(30.0, 0.0, 50.0, 30.0, 0.0, 0.0, 1,0,0,-30.0, 0,1,0,0, 0,0,1,-50.0)
        mc_far, xf_far = t2b_objs[3][1], t2b_objs[3][2]
        bm = lib.mock_get_msync_calls() + lib.mock_get_calc_mtx_calls()
        c.x[0] = mc_far; c.x[1] = xf_far; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert (lib.mock_get_msync_calls() + lib.mock_get_calc_mtx_calls()) > bm, "41d Tier-2B MUST refresh immediately on camera cut!"
        assert lib.mock_get_strict_invariant_mask() == 0, "41d STRICT INVARIANTS violated!"

        print("[PASS] Test 41: Wave Q15 pack (pcloth gov>=3 non-banked 1/30s cloth_lod=1 vs gov=2 2x-dt LOD 0, BoneCopyModelComponent pos fallback + ModelUnitNW bone0 unity scale + blend==0.0f skip + strict (0,1) fade rejection, Tier-2B 14u/24u boundaries + cam-cut + Player/Parts/Villager/Insect/Fish/SeaCreature shields)")

        # ---- Test 42: Wave Q16 Pack (A#2 Rigid 30 Hz Cloth + shields/rollback, A#4 Tighter 30 Hz DepthShadow
        #               horizon/off-screen, A#5 Ultra-low WorldAoMap/EnvMap walk refresh, B#7 Clutter bounds,
        #               B#9 Villager 14u Mode-A/AS boundary, B#10 Built-In 15 Hz SoundUpdate + Strict Invariants) ----
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        lib.mock_set_harness_core(1)

        # Verify default Wave Q16 config knobs & strict visual/stability invariants
        assert lib.mock_get_q16_rigid_cloth(), "Q16 A#2 q16_rigid_cloth must default True!"
        assert lib.mock_get_gate_sound_update(), "Q16 B#10 gate_sound_update must default True!"
        assert lib.mock_get_envmap_heavy_interval() == 180, f"Q16 A#5 envmap_heavy_interval expected 180, got {lib.mock_get_envmap_heavy_interval()}"
        assert lib.mock_get_wao_cadence_moving() == 240, f"Q16 A#5 worldao_cadence_moving expected 240, got {lib.mock_get_wao_cadence_moving()}"
        assert lib.mock_get_wao_cadence_static() == 480, f"Q16 A#5 worldao_cadence_static expected 480, got {lib.mock_get_wao_cadence_static()}"
        assert math.isclose(lib.mock_get_wao_cut_dist(), 40.0, rel_tol=1e-5), f"Q16 A#5 worldao_cut_dist expected 40.0, got {lib.mock_get_wao_cut_dist()}"
        assert lib.mock_get_strict_invariant_mask() == 0, f"Q16 STRICT INVARIANTS violated: 0x{lib.mock_get_strict_invariant_mask():x}"
        assert not lib.acnh_perf_q16_sound_15hz_active(), "Q16 B#10 must be inactive at boot/warmup!"
        assert not lib.acnh_perf_q16_actor_trim_active(), "Q16 actor_trim must be inactive at boot/warmup!"

        # Ramp dense outdoor Island to gov == 3
        f_q16 = 0
        for _ in range(45):
            f_q16 += 1
            lib.acnh_perf_on_frame_end(f_q16, 950, 38_000_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 3
        assert lib.acnh_perf_dense_island_active()

        # 42a (A#2): Rigid 30 Hz Cloth on dense outdoor Island (gov>=3, prop_dense && dense_island, !in_ev, !cam_cut):
        #   - PlayerPartsHair/Tops & ALL NPCs (3u, 10u, 25u, plus off-cam shadow-visible 15u) -> 0 Havok solves, 100% fa00(flag_w2=1)!
        #   - Player body (pid==1 / vt==0x040e3578) -> 100% shielded (12/12 Havok solves)!
        #   - !can_reproject (non-unity scale / partial fade 0.5) -> safe fallback to normal solve (0 detachment)!
        #   - in_ev==1, cam_cut, gov==2, Interior/Airport/CharaMake, and q16_rigid_cloth=0 rollback all disable cleanly!
        big_mem16 = mmap.mmap(-1, 0x4300000)
        big_arr16 = None
        try:
            big_arr16 = (ctypes.c_uint8 * 0x4300000).from_buffer(big_mem16)
            big_ptr16 = ctypes.addressof(big_arr16)
            wr64(big_arr16, 0x042d0670, 0x00100000)
            wr64(big_arr16, 0x042d0660, 0x00100100); big_arr16[0x00100100] = 0
            wr64(big_arr16, 0x042d1740, 0x00100200)
            wr64(big_arr16, 0x042d17b0, 0x00100300)
            for off_id in (0, 20, 40): wrf32(big_arr16, 0x00100300 + off_id, 1.0)
            # Standalone EventFlow GOT at 0x0000f018 -> efm_slot -> efm_obj (+0x1da0 = active flag)
            efm_slot16 = 0x00102000; efm_obj16 = 0x00102400
            wr64(big_arr16, 0x0000f018, efm_slot16); wr64(big_arr16, efm_slot16, efm_obj16)
            wr64(big_arr16, efm_obj16 + 0x1da0, 0)

            def setup_q16_cloth(base, pid, avt, px, pz=0.0, mc_flags=0x202, scale_val=1.0, blend_u=0x3f800000):
                cl = base; x22 = base + 0x100; skel = base + 0x200; arr_e = base + 0x300
                r_arr = base + 0x400; l1 = base + 0x500; l2 = base + 0x540; l3 = base + 0x580
                mc = base + 0x700; mdl = base + 0x1000; act = base + 0x1400; pmdl = base + 0x1800
                wr32(big_arr16, cl + 0x48, 1 << 17)
                wr32(big_arr16, cl + 0x10, 1); wr32(big_arr16, cl + 0x18, arr_e); wr32(big_arr16, cl + 0x50, x22)
                wr32(big_arr16, arr_e + 24, 1); wr32(big_arr16, arr_e + 28, blend_u); wr32(big_arr16, arr_e + 32, 6)
                wr32(big_arr16, x22 + 8, 1); wr32(big_arr16, x22 + 16, l1)
                wr32(big_arr16, x22 + 24, 1); wr32(big_arr16, x22 + 32, r_arr)
                wr32(big_arr16, x22 + 40, skel); wr32(big_arr16, skel + 56, base + 0x280)
                for off_r in (0, 20, 40): wrf32(big_arr16, r_arr + off_r, 1.0)
                wr32(big_arr16, r_arr + 48, 0); wr32(big_arr16, r_arr + 52, 0)
                wr32(big_arr16, l1 + 0, 1); wr32(big_arr16, l1 + 8, l2)
                wr32(big_arr16, l2 + 0, 1); wr32(big_arr16, l2 + 8, l3)
                wr32(big_arr16, l3 + 112, 0)
                wr64(big_arr16, mc + 0x48, act); wr64(big_arr16, mc + 0x8a8, mdl); wr32(big_arr16, mc + 0x8f8, mc_flags)
                wr64(big_arr16, mc + 0xdc0, pmdl)
                wr64(big_arr16, act + 0x00, avt); wr32(big_arr16, act + 0x15c, pid)
                for m_va in (mdl, pmdl):
                    wrf32(big_arr16, m_va + 0x238, scale_val); wrf32(big_arr16, m_va + 0x24c, scale_val); wrf32(big_arr16, m_va + 0x260, scale_val)
                    wrf32(big_arr16, m_va + 0x244, px); wrf32(big_arr16, m_va + 0x264, pz)
                    for o in (0x268, 0x26c, 0x270): wrf32(big_arr16, m_va + o, scale_val)
                    for o in (0x274, 0x278, 0x27c): wrf32(big_arr16, m_va + o, 1.0)
                return cl, mc, mdl

            q16_cloth_cases = [
                ("hair",    *setup_q16_cloth(0x160000, 124, 0x040e6488,  2.0,   0.0)),           # PlayerPartsHair
                ("tops",    *setup_q16_cloth(0x164000, 116, 0x040e6920,  2.0,   0.0)),           # PlayerPartsTops
                ("npc3",    *setup_q16_cloth(0x168000,   6, 0x040d58a0,  3.0,   0.0)),           # Very close NPC (3u)
                ("npc10",   *setup_q16_cloth(0x16c000, 126, 0x040dd428, 10.0,   0.0)),           # Mid NpcPartsTops (10u)
                ("npc25",   *setup_q16_cloth(0x170000,   5, 0x040d58a0, 25.0,   0.0)),           # Far NPC (25u)
                ("npcedge", *setup_q16_cloth(0x174000,   6, 0x040d58a0, 60.0,   0.0, 0x202)),    # Off-cam main-vis NPC (vx=60 > 58.5) -> rigid!
                ("npcoff",  *setup_q16_cloth(0x184000,   6, 0x040d58a0,  0.0,  65.0, 0x400)),    # Strictly off-cam shadow-only (>20u) -> pure pause!
                ("plbody",  *setup_q16_cloth(0x178000,   1, 0x040e3578,  2.0,   0.0)),           # Player body (100% shielded!)
                ("badsc",   *setup_q16_cloth(0x17c000, 124, 0x040e6488,  2.0,   0.0, 0x202, 1.5)),      # Non-unity scale -> fallback!
                ("fade5",   *setup_q16_cloth(0x180000,   6, 0x040d58a0, 10.0,   0.0, 0x202, 1.0, 0x3f000000)), # Partial fade -> fallback!
            ]
            ox_map16 = {"hair": 2.0, "tops": 2.0, "npc3": 3.0, "npc10": 10.0, "npc25": 25.0,
                        "npcedge": 60.0, "npcoff": 0.0, "plbody": 2.0, "badsc": 2.0, "fade5": 10.0}
            lib.mock_enable_fa00(True)
            c16 = Cpu(); c16.mem = big_ptr16; c16.sp = 0x1b0000
            dt30 = 1.0 / 30.0
            # Warm 4f settle (first_4f)
            for k in range(4):
                f_q16 += 1; lib.acnh_perf_on_frame_end(f_q16, 950, 38_000_000)
                lib.acnh_perf_update_live_camera(0.2 * k, 0.0, 50.0, 0.2 * k, 0.0, 0.0, 1,0,0,-0.2 * k, 0,1,0,0, 0,0,1,-50.0)
                for tag, cl_i, mc_i, mdl_i in q16_cloth_cases:
                    wrf32(big_arr16, mdl_i + 0x244, ox_map16[tag] + 0.2 * k)
                    c16.x[0] = cl_i; c16.x[1] = mdl_i; c16.x[3] = 0; set_vf32(c16, 0, dt30)
                    lib.acnh_perf_set_phive_cloth_mc_hint(mc_i)
                    lib.hle_perf_phive_cloth_calc(ctypes.byref(c16))
                    lib.acnh_perf_set_phive_cloth_mc_hint(0)

            # Run 12 sprinting outdoor Island frames -> 0 Havok solves for PlayerParts & ALL NPCs!
            q16_res = {tag: [0, 0, 0] for tag, *_ in q16_cloth_cases}  # [sim, fast, fa00]
            cam_x = 0.8
            for _ in range(12):
                f_q16 += 1; lib.acnh_perf_on_frame_end(f_q16, 950, 38_000_000)
                cam_x += 1.4  # sprint
                lib.acnh_perf_update_live_camera(cam_x, 0.0, 50.0, cam_x, 0.0, 0.0, 1,0,0,-cam_x, 0,1,0,0, 0,0,1,-50.0)
                for tag, cl_i, mc_i, mdl_i in q16_cloth_cases:
                    wrf32(big_arr16, mdl_i + 0x244, cam_x + ox_map16[tag])
                    pred = lib.acnh_perf_will_skip_phive_cloth(big_ptr16, cl_i, mc_i)
                    bf = lib.mock_get_fa00_calls()
                    did = lib.acnh_perf_try_skip_phive_cloth_fast_cpu(ctypes.byref(c16), cl_i, mc_i, dt30, 0, True)
                    assert did == pred, f"42a {tag}: fast_cpu ({did}) != will_skip ({pred})"
                    if did:
                        q16_res[tag][1] += 1
                        if lib.mock_get_fa00_calls() > bf:
                            assert lib.mock_get_fa00_last_flag() == 1
                            q16_res[tag][2] += 1
                    else:
                        bs = lib.mock_get_pcloth_calls()
                        c16.x[0] = cl_i; c16.x[1] = mdl_i; c16.x[3] = 0; set_vf32(c16, 0, dt30)
                        lib.acnh_perf_set_phive_cloth_mc_hint(mc_i)
                        lib.hle_perf_phive_cloth_calc(ctypes.byref(c16))
                        lib.acnh_perf_set_phive_cloth_mc_hint(0)
                        assert lib.mock_get_pcloth_calls() == bs + 1
                        q16_res[tag][0] += 1
            for tag in ("hair", "tops", "npc3", "npc10", "npc25", "npcedge"):
                assert q16_res[tag] == [0, 12, 12], f"42a {tag} expected [0 sim, 12 fast, 12 fa00], got {q16_res[tag]}"
            assert q16_res["npcoff"] == [0, 12, 0], f"42a offscreen_pause npcoff expected [0 sim, 12 fast, 0 fa00], got {q16_res['npcoff']}"
            assert q16_res["plbody"] == [6, 6, 6], f"42a/R2-C3 Real Wii U plbody expected [6 sim, 6 fast, 6 fa00], got {q16_res['plbody']}"
            for tag in ("badsc", "fade5"):
                assert q16_res[tag] == [12, 0, 0], f"42a shielded/fallback {tag} expected [12 sim, 0, 0], got {q16_res[tag]}"

            # Wave R1 B1: Outdoor dense Island gov>=3 ev==1 dialogue KEEPS q16_rigid_always active (still guarded by unity-scale can_reproject)!
            wr64(big_arr16, efm_obj16 + 0x1da0, 1)
            ev_npc3_sim = ev_hair_sim = ev_badsc_sim = 0
            for _ in range(6):
                f_q16 += 1; lib.acnh_perf_on_frame_end(f_q16, 950, 38_000_000)
                cam_x += 1.4
                lib.acnh_perf_update_live_camera(cam_x, 0.0, 50.0, cam_x, 0.0, 0.0, 1,0,0,-cam_x, 0,1,0,0, 0,0,1,-50.0)
                for tag, cl_i, mc_i, mdl_i in (q16_cloth_cases[0], q16_cloth_cases[2], q16_cloth_cases[8]):
                    wrf32(big_arr16, mdl_i + 0x244, cam_x + (3.0 if tag == "npc3" else 2.0))
                    if not lib.acnh_perf_try_skip_phive_cloth_fast_cpu(ctypes.byref(c16), cl_i, mc_i, dt30, 0, True):
                        bs = lib.mock_get_pcloth_calls()
                        c16.x[0] = cl_i; c16.x[1] = mdl_i; c16.x[3] = 0; set_vf32(c16, 0, dt30)
                        lib.acnh_perf_set_phive_cloth_mc_hint(mc_i); lib.hle_perf_phive_cloth_calc(ctypes.byref(c16)); lib.acnh_perf_set_phive_cloth_mc_hint(0)
                        if lib.mock_get_pcloth_calls() > bs:
                            if tag == "npc3": ev_npc3_sim += 1
                            elif tag == "hair": ev_hair_sim += 1
                            else: ev_badsc_sim += 1
            assert ev_npc3_sim == 0, f"42a/R1-B1 outdoor dense gov>=3 ev=1 close NPC must keep q16_rigid_always (expected 0/6 sim, got {ev_npc3_sim})"
            assert ev_hair_sim == 0, f"42a/R1-B1 outdoor dense gov>=3 ev=1 PlayerParts must keep q16_rigid_always (expected 0/6 sim, got {ev_hair_sim})"
            assert ev_badsc_sim == 6, f"42a/R1-B1 non-unity scale MUST still reject reproject in ev=1 (expected 6/6 sim, got {ev_badsc_sim})"
            wr64(big_arr16, efm_obj16 + 0x1da0, 0)

            # Camera cut MUST force normal Havok solve on all cloth!
            f_q16 += 1; lib.acnh_perf_on_frame_end(f_q16, 950, 38_000_000)
            cam_x += 25.0  # > 5.0u cam cut
            lib.acnh_perf_update_live_camera(cam_x, 0.0, 50.0, cam_x, 0.0, 0.0, 1,0,0,-cam_x, 0,1,0,0, 0,0,1,-50.0)
            for tag, cl_i, mc_i, mdl_i in (q16_cloth_cases[0], q16_cloth_cases[2]):
                wrf32(big_arr16, mdl_i + 0x244, cam_x + 2.0)
                assert not lib.acnh_perf_try_skip_phive_cloth_fast_cpu(ctypes.byref(c16), cl_i, mc_i, dt30, 0, True), f"42a cam_cut MUST block {tag} rigid skip!"

            # Rollback q16_rigid_cloth=0 disables A#2 immediately!
            lib.acnh_perf_apply_cfg_buf(b"q16_rigid_cloth=0\n")
            assert not lib.mock_get_q16_rigid_cloth()
            for _ in range(3):
                f_q16 += 1; lib.acnh_perf_on_frame_end(f_q16, 950, 38_000_000)
                lib.acnh_perf_update_live_camera(cam_x, 0.0, 50.0, cam_x, 0.0, 0.0, 1,0,0,-cam_x, 0,1,0,0, 0,0,1,-50.0)
            rb_n3_sim = 0
            for _ in range(6):
                f_q16 += 1; lib.acnh_perf_on_frame_end(f_q16, 950, 38_000_000)
                cam_x += 1.4
                lib.acnh_perf_update_live_camera(cam_x, 0.0, 50.0, cam_x, 0.0, 0.0, 1,0,0,-cam_x, 0,1,0,0, 0,0,1,-50.0)
                _, cl_i, mc_i, mdl_i = q16_cloth_cases[2]
                wrf32(big_arr16, mdl_i + 0x244, cam_x + 3.0)
                if not lib.acnh_perf_try_skip_phive_cloth_fast_cpu(ctypes.byref(c16), cl_i, mc_i, dt30, 0, True):
                    rb_n3_sim += 1
            assert rb_n3_sim == 6, f"42a q16_rigid_cloth=0 rollback must restore 30Hz sprinting close NPC (got {rb_n3_sim}/6)"
            lib.acnh_perf_apply_cfg_buf(b"q16_rigid_cloth=1\n")

            # Interior / CharaMake / Airport (scene change + draws=120) MUST NOT use q16_rigid_always!
            lib.acnh_perf_notify_scene_change()
            for _ in range(25):
                f_q16 += 1; lib.acnh_perf_on_frame_end(f_q16, 120, 38_000_000)
                lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            assert not lib.acnh_perf_dense_island_active() and lib.acnh_perf_cpu_gov_level() == 0
            for k in range(8):
                f_q16 += 1; lib.acnh_perf_on_frame_end(f_q16, 120, 38_000_000)
                for tag, cl_i, mc_i, mdl_i in (q16_cloth_cases[0], q16_cloth_cases[2]):
                    wrf32(big_arr16, mdl_i + 0x244, 2.0 + 0.3 * k)
                    assert not lib.acnh_perf_try_skip_phive_cloth_fast_cpu(ctypes.byref(c16), cl_i, mc_i, dt30, 0, True), (
                        f"42a Interior/Airport/CharaMake MUST NEVER rigid-skip {tag}!"
                    )
            lib.mock_enable_fa00(False)
        finally:
            big_arr16 = None
            big_mem16.close()

        # Re-latch dense outdoor Island gov == 3 for 42b..42f
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        f_q16 = 0
        for _ in range(45):
            f_q16 += 1; lib.acnh_perf_on_frame_end(f_q16, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        for _ in range(3):
            f_q16 += 1; lib.acnh_perf_on_frame_end(f_q16, 950, 38_000_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 3

        # 42b (A#4): Tighter 30 Hz DepthShadow Horizon & Off-Screen Cull + 30 Hz shadow invariants!
        fr16 = 0x156000
        ctypes.memset(mem_ptr + fr16, 0, 0x180)
        wrf32(mem, fr16 + 0x00, 1.0); wrf32(mem, fr16 + 0x14, 1.0)
        wrf32(mem, fr16 + 0x28, 1.0); wrf32(mem, fr16 + 0xe4, 300.0)
        assert not lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr16, 0.0, 0.0, -22.0, 8.5), "42b <=8.5f @ 22u keep!"
        assert lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr16, 0.0, 0.0, -22.5, 8.5), "42b <=8.5f @ 22.5u cull!"
        assert not lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr16, 0.0, 0.0, -28.0, 16.5), "42b <=16.5f @ 28u keep!"
        assert lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr16, 0.0, 0.0, -28.5, 16.5), "42b <=16.5f @ 28.5u cull!"
        assert not lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr16, 0.0, 0.0, -100.0, 20.0), "42b >16.5f landmark keep!"
        inv_s2 = 0.70710678
        wrf32(mem, fr16 + 0x104, inv_s2); wrf32(mem, fr16 + 0x10c, inv_s2); wrf32(mem, fr16 + 0x134, 0.0)
        assert not lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr16, 0.0, 0.0, -34.0, 10.0), "42b offscreen <=12f @ 34u keep!"
        assert lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr16, 0.0, 0.0, -34.5, 10.0), "42b offscreen <=12f @ 34.5u cull!"
        assert not lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr16, 44.0, 0.0, -20.0, 10.0), "42b offscreen side <=17.5 keep!"
        assert lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr16, 45.5, 0.0, -20.0, 10.0), "42b offscreen side >17.5 cull!"
        assert not lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr16, 0.0, 0.0, -51.0, 14.0), "42b offscreen >12f keeps 38+14=52u!"
        assert not lib.acnh_perf_is_shadow_skipped() and lib.mock_get_strict_invariant_mask() == 0

        # 42d (Visual Fix #3): cam.at-relative clutter bounds (cam_dist=50u -> dz = nz - 50u) + hard dist_at<=45u || dz<=25u & spr>5.5f shields!
        ctypes.memset(mem_ptr + fr16 + 0x104, 0, 0x40)
        wrf32(mem, fr16 + 0x104, 1.0); wrf32(mem, fr16 + 0x134, 20.0)
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr16, 22.0, 0.0, -50.0, 1.8), "42d/VF3 <=1.8f at cam.at MUST stay shielded!"
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr16, 0.0, 0.0, -95.0, 1.8), "42d/VF3 <=1.8f @ dist_at=45u MUST stay shielded!"
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr16, 0.0, 30.0, -84.5, 1.8), "42d/VF3 <=2.4f @ dz=34.5u keep!"
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr16, 0.0, 30.0, -85.0, 1.8), "42d/VF3 <=2.4f @ dz=35u (dist_at=46.1u>45u) cull!"
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr16, 0.0, 15.0, -94.5, 3.5), "42d/VF3 <=3.8f @ dz=44.5u keep!"
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr16, 0.0, 15.0, -95.0, 3.5), "42d/VF3 <=3.8f @ dz=45u (dist_at>45u) cull!"
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr16, 35.0, 0.0, -81.5, 3.5), "42d/VF3 <=3.8f edge @ dz=31.5u keep!"
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr16, 35.0, 0.0, -82.0, 3.5), "42d/VF3 <=3.8f edge @ dz=32u (dist_at>45u) cull!"
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr16, 15.0, 0.0, -94.5, 3.8), "42d/VF3 <=3.8f @ dz=44.5u keep!"
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr16, 15.0, 0.0, -95.0, 3.8), "42d/VF3 <=3.8f @ dz=45u cull!"
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr16, 0.0, 0.0, -104.5, 5.5), "42d/VF3 <=5.5f @ dz=54.5u keep!"
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr16, 0.0, 0.0, -105.0, 5.5), "42d/VF3 <=5.5f @ dz=55u cull!"
        for shield_r in (5.51, 5.827, 7.071, 8.0, 12.0):
            assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr16, 0.0, 0.0, -250.0, shield_r), f"42d shield violated spr={shield_r}!"

        # 42e (B#9 + Wave Q17): Villager Mode-A + Conserved 2*dt AS exact 8.0u boundary (gov>=3) + 14.0u rollback + hero/speaking/ev=1/Player shields (legacy fg_npc_30hz=0)!
        lib.acnh_perf_apply_cfg_buf(b"fg_npc_30hz=0\n")
        efm_slot_16b = 0x81000; efm_obj_16b = 0x82000
        wr64(mem, 0x0000f018, efm_slot_16b); wr64(mem, efm_slot_16b, efm_obj_16b); wr64(mem, efm_obj_16b + 0x1da0, 0)
        act_v16 = 0x129000; xf_v16 = 0x129a00; mc_v16 = 0x12a000; pa0_v16 = 0x130000
        ctypes.memset(mem_ptr + act_v16, 0, 0xd000)
        wr64(mem, act_v16 + 0x00, 0x040d58a0); wr32(mem, act_v16 + 0x150, 1); wr32(mem, act_v16 + 0x15c, 6)
        wr64(mem, act_v16 + 0x60, mc_v16); wr64(mem, act_v16 + 0x68, xf_v16); wr64(mem, act_v16 + 0xa0, pa0_v16)
        wrf32(mem, xf_v16 + 0x290, 0.3)  # actively walking
        mem[pa0_v16 + 0x178] = 1; wrf32(mem, pa0_v16 + 0x4fe4, 1.0)
        dt_16 = ctypes.c_float(0.0)
        # dist = 7.5u (< 8.0u Wave Q17 gov>=3 boundary) -> 0/10 Mode-A, 0/10 AS, 5/10 flat-ground cosmetics!
        wrf32(mem, xf_v16 + 0x280, -7.5)
        s_ma = s_as = s_cos = 0
        for _ in range(10):
            f_q16 += 1; lib.acnh_perf_on_frame_end(f_q16, 950, 38_000_000)
            s_ma  += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_v16, 0x200, False))
            s_as  += int(lib.acnh_perf_villager_as_conserved_dt(mem_ptr, act_v16, 0x200, 1.0/30.0, ctypes.byref(dt_16)))
            s_cos += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_v16, 0x200, True))
        assert s_ma == 0 and s_as == 0 and s_cos == 5, f"42e <8u (7.5u) expected 0/0/5, got {s_ma}/{s_as}/{s_cos}"
        # dist = 8.0u (exact Wave Q17 boundary >= 8.0u) -> 5/10 Mode-A + 5/10 AS w/ conserved 2*dt!
        wrf32(mem, xf_v16 + 0x280, -8.0)
        # Align after run frame
        for _ in range(2):
            f_q16 += 1; lib.acnh_perf_on_frame_end(f_q16, 950, 38_000_000)
            if not lib.acnh_perf_villager_as_conserved_dt(mem_ptr, act_v16, 0x200, 1.0/30.0, ctypes.byref(dt_16)):
                break
        s_ma = s_as = 0; dt_sum16 = 0.0
        for _ in range(10):
            f_q16 += 1; lib.acnh_perf_on_frame_end(f_q16, 950, 38_000_000)
            s_ma += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_v16, 0x200, False))
            if lib.acnh_perf_villager_as_conserved_dt(mem_ptr, act_v16, 0x200, 1.0/30.0, ctypes.byref(dt_16)):
                s_as += 1
            else:
                dt_sum16 += dt_16.value
        assert s_ma == 5 and s_as == 5 and math.isclose(dt_sum16, 10.0/30.0, rel_tol=1e-4), (
            f"42e >=8u (8.0u) expected 5/5 conserved 2*dt, got ma={s_ma} as={s_as} sum={dt_sum16}"
        )
        # Speaking & ev=1 & Player shields at 15u
        wrf32(mem, xf_v16 + 0x280, -15.0)
        wr32(mem, mc_v16 + 0xba0, 1)
        f_q16 += 1; lib.acnh_perf_on_frame_end(f_q16, 950, 38_000_000)
        assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_v16, 0x200, False)
        wr32(mem, mc_v16 + 0xba0, 0); wr64(mem, efm_obj_16b + 0x1da0, 1)
        assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_v16, 0x200, False)
        wr64(mem, efm_obj_16b + 0x1da0, 0); wr32(mem, act_v16 + 0x15c, 1)
        assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_v16, 0x200, False)
        lib.acnh_perf_apply_cfg_buf(b"fg_npc_30hz=1\n")

        # 42f (B#10): Built-In 15 Hz SoundUpdate on dense outdoor gov>=3 !ev !cam_cut + helpers + rollbacks!
        c = make_cpu()
        snd_m16 = 0x10000; snd_c16 = 0x05000
        wr32(mem, snd_m16 + 0x1a96d4, 0); wr32(mem, snd_m16 + 0x1a96d8, 0)
        mem[snd_m16 + 0x215eb] = 0; mem[snd_c16 + 0] = 1; mem[snd_c16 + 1] = 1
        assert lib.acnh_perf_q16_sound_15hz_active(), "42f sound_15hz_active must be True on dense outdoor gov==3!"
        assert lib.acnh_perf_q16_actor_trim_active(), "42f actor_trim_active must be True on dense outdoor gov==3!"
        lib.acnh_perf_apply_cfg_buf(b"q16_actor_trim=0\n")
        assert not lib.acnh_perf_q16_actor_trim_active(), "42f q16_actor_trim=0 rollback failed!"
        lib.acnh_perf_apply_cfg_buf(b"q16_actor_trim=1\n")
        # Wave R1 B2: Even when zoomed outdoor dialogue draws dip to 200 (>= 180), SoundUpdate stays 15 Hz (5/10 odd frames)!
        fl_pre = lib.mock_get_sound_mgr_flags()
        for _ in range(10):
            f_q16 += 1; lib.acnh_perf_on_frame_end(f_q16, 200, 38_000_000)
            c.x[0] = snd_m16; c.x[1] = snd_c16; lib.hle_perf_sound_mgr_calc(ctypes.byref(c))
        assert lib.mock_get_sound_mgr_flags() - fl_pre == 5, f"42f/R1-B2 SoundUpdate expected 5/10 skips at draws=200 on dense outdoor gov==3, got {lib.mock_get_sound_mgr_flags() - fl_pre}"
        # Wave R1 B1: Outdoor dense Island gov>=3 EventFlow dialogue (in_ev == 1) KEEPS 15 Hz ambient SoundUpdate
        # (still guarded by [+0x1a96d4]==0 && [+0x215eb]==0; speech runs on DoubutsugoC2)!
        wr64(mem, efm_obj_16b + 0x1da0, 1)
        fl_ev = lib.mock_get_sound_mgr_flags()
        for _ in range(4):
            f_q16 += 1; lib.acnh_perf_on_frame_end(f_q16, 950, 38_000_000)
            c.x[0] = snd_m16; c.x[1] = snd_c16; lib.hle_perf_sound_mgr_calc(ctypes.byref(c))
        assert lib.mock_get_sound_mgr_flags() - fl_ev == 2, f"42f/R1-B1 outdoor dense gov>=3 ev=1 must allow 15 Hz SoundUpdate (expected 2/4, got {lib.mock_get_sound_mgr_flags() - fl_ev})"
        # Active sound-transition flag [+0x1a96d4]!=0 MUST still keep SoundUpdate 30 Hz even in outdoor ev=1!
        wr32(mem, snd_m16 + 0x1a96d4, 1)
        fl_ev2 = lib.mock_get_sound_mgr_flags()
        for _ in range(4):
            f_q16 += 1; lib.acnh_perf_on_frame_end(f_q16, 950, 38_000_000)
            c.x[0] = snd_m16; c.x[1] = snd_c16; lib.hle_perf_sound_mgr_calc(ctypes.byref(c))
        assert lib.mock_get_sound_mgr_flags() == fl_ev2, "42f [+0x1a96d4]!=0 MUST keep SoundUpdate 30 Hz!"
        wr32(mem, snd_m16 + 0x1a96d4, 0)
        wr64(mem, efm_obj_16b + 0x1da0, 0)
        fl_ev = lib.mock_get_sound_mgr_flags()
        # Camera cut MUST keep SoundUpdate 30 Hz!
        f_q16 += 1; lib.acnh_perf_on_frame_end(f_q16, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(30.0, 0.0, 50.0, 30.0, 0.0, 0.0, 1,0,0,-30.0, 0,1,0,0, 0,0,1,-50.0)
        assert not lib.acnh_perf_q16_sound_15hz_active(), "42f cam_cut MUST disable sound_15hz_active!"
        c.x[0] = snd_m16; c.x[1] = snd_c16; lib.hle_perf_sound_mgr_calc(ctypes.byref(c))
        assert lib.mock_get_sound_mgr_flags() == fl_ev, "42f cam_cut MUST keep SoundUpdate 30 Hz!"
        # Rollback gate_sound_update=0 disables immediately
        for _ in range(3):
            f_q16 += 1; lib.acnh_perf_on_frame_end(f_q16, 950, 38_000_000)
        lib.acnh_perf_apply_cfg_buf(b"gate_sound_update=0\n")
        assert not lib.acnh_perf_q16_sound_15hz_active(), "42f gate_sound_update=0 rollback failed!"
        lib.acnh_perf_apply_cfg_buf(b"gate_sound_update=1\n")
        assert lib.acnh_perf_q16_sound_15hz_active()
        # Boot/Title (draws=30), Airport (85), CharaMake (200), Interior (140, 38ms) -> 0 skips!
        for scene_name, scene_draws in (("Boot/Title", 30), ("Airport", 85), ("CharaMake", 200), ("Interior", 140)):
            lib.acnh_perf_notify_scene_change()
            for _ in range(25):
                f_q16 += 1; lib.acnh_perf_on_frame_end(f_q16, scene_draws, 38_000_000)
            assert not lib.acnh_perf_q16_sound_15hz_active(), f"42f {scene_name} must NOT enable 15 Hz SoundUpdate!"
            fl_sc = lib.mock_get_sound_mgr_flags()
            for _ in range(4):
                f_q16 += 1; lib.acnh_perf_on_frame_end(f_q16, scene_draws, 38_000_000)
                c.x[0] = snd_m16; c.x[1] = snd_c16; lib.hle_perf_sound_mgr_calc(ctypes.byref(c))
            assert lib.mock_get_sound_mgr_flags() == fl_sc, f"42f {scene_name} skipped SoundUpdate!"
        # 42c (A#5): Non-dense interior worldao_cut_dist == 40.0f (35u skips cut; 42u cuts immediately!)
        wao16 = 0x28000; pos16 = 0x29000
        lib.mock_set_wao_snap(True)
        for _ in range(2):
            f_q16 += 1; lib.acnh_perf_on_frame_end(f_q16, 140, 38_000_000)
            wrf32(mem, pos16 + 0, 10.0); wrf32(mem, pos16 + 4, 0.0); wrf32(mem, pos16 + 8, 10.0)
            c.x[0] = wao16; c.x[1] = pos16; lib.hle_perf_worldao_set_center(ctypes.byref(c))
            c.x[0] = wao16; lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        c16_pre = st.worldao_cuts
        f_q16 += 1; lib.acnh_perf_on_frame_end(f_q16, 140, 38_000_000)
        wrf32(mem, pos16 + 0, 45.0)  # +35u < 40u -> no cut
        c.x[0] = wao16; c.x[1] = pos16; lib.hle_perf_worldao_set_center(ctypes.byref(c))
        c.x[0] = wao16; lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.worldao_cuts == c16_pre, "42c worldao_cut_dist=40u must NOT cut at 35u!"
        f_q16 += 1; lib.acnh_perf_on_frame_end(f_q16, 140, 38_000_000)
        wrf32(mem, pos16 + 0, 52.0)  # +42u >= 40u -> immediate cut!
        c.x[0] = wao16; c.x[1] = pos16; lib.hle_perf_worldao_set_center(ctypes.byref(c))
        c.x[0] = wao16; lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.worldao_cuts == c16_pre + 1, "42c worldao_cut_dist=40u MUST cut at 42u!"
        assert lib.mock_get_strict_invariant_mask() == 0, "42f STRICT INVARIANTS violated!"

        print("[PASS] Test 42: Wave Q16 pack (A#2 30Hz rigid cloth + Player/ev=1/cam_cut/interior/fallback/rollback shields, A#4 30Hz DepthShadow 22/28u & 24/6.5u, A#5 EnvMap 180 / WAO 240/480/40u, B#7 clutter 14/19/22/28u + >5.5f shield, B#9 Villager 14u->8u Mode-A/AS, B#10 15Hz SoundUpdate + strict invariants)")

        # ---- Test 43: Wave Q17 Pack (Clean DepthShadow OFF Config/Predicate/0x02aa1380 Skip/0x02aa1200 White Clear,
        #               Villager far_walk 8u & Off-Screen >28u 6 Hz + Rollbacks, Culled Static 0x010455a0 >25u 10 Hz!) ----
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        assert not lib.mock_get_gate_depth_shadow_off(), "43a/W5.6 default gate_depth_shadow_off MUST be False (permanent crisp outdoor shadows)!"
        assert lib.mock_get_strict_invariant_mask() == 0, "43a strict invariant mask must remain 0!"
        assert not lib.acnh_perf_depth_shadow_clean_off_active(), "43a must be False at boot/warmup!"
        # Opt-in via depth_shadow_off=1 alias to exercise Wave Q17 clean-off mechanics:
        lib.acnh_perf_apply_cfg_buf(b"depth_shadow_off=1\n")
        assert lib.mock_get_gate_depth_shadow_off(), "43a/W5.6 opt-in depth_shadow_off=1 must enable gate_depth_shadow_off!"

        # Setup EventFlow (ev=0) and DepthShadow object
        c = make_cpu()
        efm_slot17 = 0x81000; efm_obj17 = 0x82000
        wr64(mem, 0x0000f018, efm_slot17); wr64(mem, efm_slot17, efm_obj17); wr64(mem, efm_obj17 + 0x1da0, 0)
        ds17 = 0x10000; casc17 = 0x12000; vm17 = 0x13000; pm17 = 0x13100
        ctypes.memset(mem_ptr + ds17, 0, 0x400)
        wr32(mem, ds17 + 0x238, 1); wr32(mem, ds17 + 0x370, 1); wr64(mem, ds17 + 0x378, casc17)
        mem[ds17 + 0x3c8] = 0
        for i in range(12):
            wrf32(mem, vm17 + i * 4, float(i)); wrf32(mem, casc17 + 0x320 + i * 4, float(i))
        for i in range(4):
            wrf32(mem, pm17 + i * 4, float(i + 12)); wrf32(mem, casc17 + 0x350 + i * 4, float(i + 12))

        f_q17 = 0
        # 43a.1: During warmup (f=1..10): clean-off MUST be False and both calc & draw run 100%!
        for _ in range(10):
            f_q17 += 1; lib.acnh_perf_on_frame_end(f_q17, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            assert not lib.acnh_perf_depth_shadow_clean_off_active(), "43a warmup must keep clean-off False!"
            c.x[0] = ds17; c.x[1] = vm17; c.x[2] = pm17; lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
            c.x[0] = ds17; c.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.shadow_calc_skips == 0 and st.shadow_skips == 0 and st.shadow_runs == 10

        # 43a.2: Ramp to gov == 2 (cpu=29.0ms on Real Wii U: >=28.0 up[1], <30.5 up[2]): MUST stay False!
        for _ in range(30):
            f_q17 += 1; lib.acnh_perf_on_frame_end(f_q17, 950, 29_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        assert lib.acnh_perf_get_cpu_gov_level() == 2, f"43a expected gov==2, got {lib.acnh_perf_get_cpu_gov_level()}"
        assert not lib.acnh_perf_depth_shadow_clean_off_active(), "43a gov==2 MUST NOT activate clean-off!"
        sc_g2 = lib.mock_get_shdcalc_calls(); sd_g2 = lib.mock_get_shadow_calls()
        f_q17 += 1; lib.acnh_perf_on_frame_end(f_q17, 950, 29_000_000)
        c.x[0] = ds17; c.x[1] = vm17; c.x[2] = pm17; lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
        c.x[0] = ds17; c.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
        assert lib.mock_get_shdcalc_calls() == sc_g2 + 1 and lib.mock_get_shadow_calls() == sd_g2 + 1

        # 43a.3: Ramp to gov == 3 (dense outdoor Island, !ev, !cam_cut, has_shadow_drawn):
        #   - acnh_perf_depth_shadow_clean_off_active() == True
        #   - 0x02aa1380 (DepthShadow::calc) SKIPS orig(c) & increments shadow_calc_skips
        #   - 0x02aa1200 (DepthShadow::draw) STILL RUNS orig(c) EVERY FRAME (1.0f white D16 clear!)
        #   - acnh_perf_is_shadow_skipped() & acnh_perf_shadow_frame_skipped_this_frame() BOTH stay False!
        for _ in range(25):
            f_q17 += 1; lib.acnh_perf_on_frame_end(f_q17, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        assert lib.acnh_perf_get_cpu_gov_level() == 3
        assert lib.acnh_perf_depth_shadow_clean_off_active(), "43a gov==3 dense outdoor MUST activate clean-off!"
        sc_g3 = lib.mock_get_shdcalc_calls(); sd_g3 = lib.mock_get_shadow_calls()
        lib.acnh_perf_get_stats(ctypes.byref(st))
        csk_g3 = st.shadow_calc_skips; ssk_g3 = st.shadow_skips
        for _ in range(10):
            f_q17 += 1; lib.acnh_perf_on_frame_end(f_q17, 950, 38_000_000)
            c.x[0] = ds17; c.x[1] = vm17; c.x[2] = pm17; lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
            assert not lib.acnh_perf_is_shadow_skipped(), "43a clean-off must NOT arm legacy shadow_skip_active!"
            assert not lib.acnh_perf_shadow_frame_skipped_this_frame(), "43a clean-off must keep shd_skipped_this_frame==0!"
            c.x[0] = ds17; c.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
            assert not lib.acnh_perf_shadow_frame_skipped_this_frame()
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert lib.mock_get_shdcalc_calls() == sc_g3 and st.shadow_calc_skips == csk_g3 + 10, (
            f"43a expected 10/10 calc skips, got runs={lib.mock_get_shdcalc_calls()-sc_g3} skips={st.shadow_calc_skips-csk_g3}"
        )
        assert lib.mock_get_shadow_calls() == sd_g3 + 10 and st.shadow_skips == ssk_g3, (
            f"43a CRITICAL: DepthShadow::draw (1.0f white clear) MUST run 10/10! runs={lib.mock_get_shadow_calls()-sd_g3} skips={st.shadow_skips-ssk_g3}"
        )

        # 43a.4: EventFlow cutscene (ev=1) MUST immediately disable clean-off & run DepthShadow::calc!
        wr64(mem, efm_obj17 + 0x1da0, 1)
        sc_ev = lib.mock_get_shdcalc_calls()
        f_q17 += 1; lib.acnh_perf_on_frame_end(f_q17, 950, 38_000_000)
        c.x[0] = ds17; c.x[1] = vm17; c.x[2] = pm17; lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
        assert not lib.acnh_perf_depth_shadow_clean_off_active(), "43a ev=1 cutscene MUST disable clean-off!"
        assert lib.mock_get_shdcalc_calls() == sc_ev + 1, "43a ev=1 cutscene MUST run DepthShadow::calc!"
        wr64(mem, efm_obj17 + 0x1da0, 0)
        f_q17 += 1; lib.acnh_perf_on_frame_end(f_q17, 950, 38_000_000)
        c.x[0] = ds17; c.x[1] = vm17; c.x[2] = pm17; lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
        assert lib.acnh_perf_depth_shadow_clean_off_active(), "43a leaving cutscene must re-arm clean-off!"

        # 43a.5: Camera cut MUST immediately disable clean-off & run DepthShadow::calc!
        f_q17 += 1; lib.acnh_perf_on_frame_end(f_q17, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(35.0, 0.0, 50.0, 35.0, 0.0, 0.0, 1,0,0,-35.0, 0,1,0,0, 0,0,1,-50.0)
        assert not lib.acnh_perf_depth_shadow_clean_off_active(), "43a cam_cut MUST disable clean-off!"
        sc_cc = lib.mock_get_shdcalc_calls()
        c.x[0] = ds17; c.x[1] = vm17; c.x[2] = pm17; lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
        assert lib.mock_get_shdcalc_calls() == sc_cc + 1, "43a cam_cut MUST run DepthShadow::calc!"
        for _ in range(4):
            f_q17 += 1; lib.acnh_perf_on_frame_end(f_q17, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        assert lib.acnh_perf_depth_shadow_clean_off_active()

        # 43a.6: Instant rollback gate_depth_shadow_off=0 -> False + calc runs 100%, gate_depth_shadow_off=1 re-enables!
        lib.acnh_perf_apply_cfg_buf(b"gate_depth_shadow_off=0\n")
        assert not lib.mock_get_gate_depth_shadow_off()
        assert not lib.acnh_perf_depth_shadow_clean_off_active(), "43a gate_depth_shadow_off=0 rollback failed!"
        sc_rb = lib.mock_get_shdcalc_calls()
        f_q17 += 1; lib.acnh_perf_on_frame_end(f_q17, 950, 38_000_000)
        c.x[0] = ds17; c.x[1] = vm17; c.x[2] = pm17; lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
        assert lib.mock_get_shdcalc_calls() == sc_rb + 1, "43a rollback must run DepthShadow::calc!"
        lib.acnh_perf_apply_cfg_buf(b"gate_depth_shadow_off=1\n")
        assert lib.mock_get_gate_depth_shadow_off() and lib.acnh_perf_depth_shadow_clean_off_active()

        # 43a.7: Non-dense scenes (Boot/Title 30, Menu 40, Airport 85, CharaMake 200, Interior 140) -> NEVER active!
        for sc_name, sc_draws in (("Boot/Title", 30), ("Menu", 40), ("Airport", 85), ("CharaMake", 200), ("Interior", 140)):
            lib.acnh_perf_notify_scene_change()
            for _ in range(25):
                f_q17 += 1; lib.acnh_perf_on_frame_end(f_q17, sc_draws, 38_000_000)
                c.x[0] = ds17; c.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
            assert not lib.acnh_perf_depth_shadow_clean_off_active(), f"43a {sc_name} MUST NEVER enable clean-off!"
            sc_s = lib.mock_get_shdcalc_calls()
            c.x[0] = ds17; c.x[1] = vm17; c.x[2] = pm17; lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
            assert lib.mock_get_shdcalc_calls() == sc_s + 1, f"43a {sc_name} must run DepthShadow::calc!"

        # 43a.8: Scene change clears has_shadow_drawn -> stays False even after gov==3 until >=1 real draw!
        lib.acnh_perf_notify_scene_change()
        for _ in range(45):
            f_q17 += 1; lib.acnh_perf_on_frame_end(f_q17, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        assert lib.acnh_perf_get_cpu_gov_level() == 3
        assert not lib.acnh_perf_depth_shadow_clean_off_active(), "43a !has_shadow_drawn MUST keep clean-off False!"
        c.x[0] = ds17; c.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
        assert lib.acnh_perf_depth_shadow_clean_off_active(), "43a after first real draw clean-off activates!"

        # 43b: Villager far_walk 8.0u (legacy fg_npc_30hz=0) & Off-Screen / off_cam > 28.0u -> 6 Hz (cad 5) + Rollbacks!
        lib.acnh_perf_apply_cfg_buf(b"fg_npc_30hz=0\n")
        act_v17 = 0x129000; xf_v17 = 0x129a00; mc_v17 = 0x12a000; pa0_v17 = 0x130000
        ctypes.memset(mem_ptr + act_v17, 0, 0xd000)
        wr64(mem, act_v17 + 0x00, 0x040d58a0); wr32(mem, act_v17 + 0x150, 1); wr32(mem, act_v17 + 0x15c, 6)
        wr64(mem, act_v17 + 0x60, mc_v17); wr64(mem, act_v17 + 0x68, xf_v17); wr64(mem, act_v17 + 0xa0, pa0_v17)
        wrf32(mem, xf_v17 + 0x290, 0.35)
        mem[pa0_v17 + 0x178] = 1; wrf32(mem, pa0_v17 + 0x4fe4, 1.0)
        dt_17 = ctypes.c_float(0.0)
        # On-screen walking at 35.0u (> 28u, mc_flags=0x200, in-frustum): MUST stay 15 Hz (6/12), NOT 6 Hz!
        wrf32(mem, xf_v17 + 0x280, -35.0)
        sk_on35 = 0
        for _ in range(12):
            f_q17 += 1; lib.acnh_perf_on_frame_end(f_q17, 950, 38_000_000)
            sk_on35 += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_v17, 0x200, False))
        assert sk_on35 == 6, f"43b on-screen 35u walking expected 15 Hz (6/12), got {sk_on35}"
        # Off-screen walking at exact 28.0u (<= 28.0u): MUST stay 15 Hz (6/12)!
        wrf32(mem, xf_v17 + 0x280, -28.0)
        sk_off28 = 0
        for _ in range(12):
            f_q17 += 1; lib.acnh_perf_on_frame_end(f_q17, 950, 38_000_000)
            sk_off28 += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_v17, 0x0, False))
        assert sk_off28 == 6, f"43b offscreen 28.0u walking expected 15 Hz (6/12), got {sk_off28}"
        # Off-screen walking at 28.5u (> 28.0u): MUST drop to 6 Hz (12/15 Mode-A + 12/15 conserved 5*dt AS)!
        wrf32(mem, xf_v17 + 0x280, -28.5)
        for _ in range(6):
            f_q17 += 1; lib.acnh_perf_on_frame_end(f_q17, 950, 38_000_000)
            if not lib.acnh_perf_villager_as_conserved_dt(mem_ptr, act_v17, 0x0, 1.0/30.0, ctypes.byref(dt_17)):
                break
        sk_off285_ma = sk_off285_as = 0; dt_sum17 = 0.0
        for _ in range(15):
            f_q17 += 1; lib.acnh_perf_on_frame_end(f_q17, 950, 38_000_000)
            sk_off285_ma += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_v17, 0x0, False))
            if lib.acnh_perf_villager_as_conserved_dt(mem_ptr, act_v17, 0x0, 1.0/30.0, ctypes.byref(dt_17)):
                sk_off285_as += 1
            else:
                dt_sum17 += dt_17.value
        assert sk_off285_ma == 12 and sk_off285_as == 12 and math.isclose(dt_sum17, 15.0/30.0, rel_tol=1e-4), (
            f"43b offscreen 28.5u expected 6 Hz (12/15) + conserved 5*dt, got ma={sk_off285_ma} as={sk_off285_as} sum={dt_sum17}"
        )
        # Behind-cam off_cam walking at z=+65.0 (nz=-15 < -10, dist=65u > 28u, even w/ mc_flags=0x200): 6 Hz (12/15)!
        wrf32(mem, xf_v17 + 0x280, 65.0)
        sk_offcam65 = 0
        for _ in range(15):
            f_q17 += 1; lib.acnh_perf_on_frame_end(f_q17, 950, 38_000_000)
            sk_offcam65 += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_v17, 0x200, False))
        assert sk_offcam65 == 12, f"43b off_cam 65u walking expected 6 Hz (12/15), got {sk_offcam65}"
        # Rollback q16_actor_trim=0: 10.0u on-screen reverts to 30 Hz (14u threshold) & 35u offscreen reverts to 15 Hz!
        lib.acnh_perf_apply_cfg_buf(b"q16_actor_trim=0\n")
        wrf32(mem, xf_v17 + 0x280, -10.0)
        sk_rb10 = 0
        for _ in range(10):
            f_q17 += 1; lib.acnh_perf_on_frame_end(f_q17, 950, 38_000_000)
            sk_rb10 += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_v17, 0x200, False))
        assert sk_rb10 == 0, f"43b q16_actor_trim=0 must restore 14u threshold (10u -> 0 skips), got {sk_rb10}"
        wrf32(mem, xf_v17 + 0x280, -35.0)
        sk_rb35 = 0
        for _ in range(10):
            f_q17 += 1; lib.acnh_perf_on_frame_end(f_q17, 950, 38_000_000)
            sk_rb35 += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_v17, 0x0, False))
        assert sk_rb35 == 5, f"43b q16_actor_trim=0 offscreen 35u must revert to 15 Hz (5/10), got {sk_rb35}"
        lib.acnh_perf_apply_cfg_buf(b"q16_actor_trim=1\nfg_npc_30hz=1\n")
        # Rollback enabled=0 -> 0 skips everywhere!
        lib.mock_set_perf_enabled(False)
        for _ in range(5):
            f_q17 += 1; lib.acnh_perf_on_frame_end(f_q17, 950, 38_000_000)
            assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_v17, 0x0, False)
            assert not lib.acnh_perf_depth_shadow_clean_off_active()
        lib.mock_set_perf_enabled(True)
        # Re-latch dense outdoor gov==3 for 43c (enabled=0 reset gov)
        for _ in range(45):
            f_q17 += 1; lib.acnh_perf_on_frame_end(f_q17, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        assert lib.acnh_perf_get_cpu_gov_level() == 3

        # 43c: Culled static ModelComp::calcP3 (0x010455a0) > 25.0u -> 10 Hz (%3 != 0) when move_dist < 2.0f!
        mc_s17 = 0x142000; act_s17 = 0x143400; mdl_s17 = 0x144000
        ctypes.memset(mem_ptr + mc_s17, 0, 0x3000)
        wr64(mem, mc_s17 + 0x48, act_s17); wr64(mem, mc_s17 + 0x8a8, mdl_s17)
        wr32(mem, mc_s17 + 0x8f8, 0x104)  # culled (0x600 == 0)
        wr64(mem, act_s17 + 0x00, 0x04061de8)
        # Exact 25.0u (<= 25.0u), move_dist=0.5 < 2.0 -> 15 Hz (6/12 skips)!
        wrf32(mem, mdl_s17 + 0x244, 0.0); wrf32(mem, mdl_s17 + 0x254, 0.0); wrf32(mem, mdl_s17 + 0x264, -25.0)
        sk_cs25 = 0
        cam_x17 = 0.0
        for _ in range(12):
            f_q17 += 1; lib.acnh_perf_on_frame_end(f_q17, 950, 38_000_000)
            cam_x17 += 0.5
            wrf32(mem, mdl_s17 + 0x244, cam_x17)  # keep exact dist_at == 25.0u
            lib.acnh_perf_update_live_camera(cam_x17, 0.0, 50.0, cam_x17, 0.0, 0.0, 1,0,0,-cam_x17, 0,1,0,0, 0,0,1,-50.0)
            sk_cs25 += int(lib.acnh_perf_should_skip_culled_static_cull_15hz(mem_ptr, mc_s17))
        assert sk_cs25 == 6, f"43c culled static <=25.0u expected 15 Hz (6/12), got {sk_cs25}"
        # 25.5u (> 25.0u), move_dist=0.5 < 2.0 -> 10 Hz (8/12 skips) for BOTH 0x04061de8 & 0x040f4030!
        wrf32(mem, mdl_s17 + 0x264, -25.5)
        for avt_test in (0x04061de8, 0x040f4030):
            wr64(mem, act_s17 + 0x00, avt_test)
            sk_cs10 = 0
            for _ in range(12):
                f_q17 += 1; lib.acnh_perf_on_frame_end(f_q17, 950, 38_000_000)
                cam_x17 += 0.5
                wrf32(mem, mdl_s17 + 0x244, cam_x17)  # keep exact dist_at == 25.5u > 25.0u
                lib.acnh_perf_update_live_camera(cam_x17, 0.0, 50.0, cam_x17, 0.0, 0.0, 1,0,0,-cam_x17, 0,1,0,0, 0,0,1,-50.0)
                sk_cs10 += int(lib.acnh_perf_should_skip_culled_static_cull_15hz(mem_ptr, mc_s17))
            assert sk_cs10 == 8, f"43c culled static 0x{avt_test:08x} >25u slow cam expected 10 Hz (8/12), got {sk_cs10}"
        # Faster camera move_dist=2.5 (>= 2.0 && < 4.0) at 30.0u -> stays 15 Hz (6/12 skips, zero pop-in)!
        wrf32(mem, mdl_s17 + 0x264, -30.0)
        sk_cs_med = 0
        for _ in range(12):
            f_q17 += 1; lib.acnh_perf_on_frame_end(f_q17, 950, 38_000_000)
            cam_x17 += 2.5
            wrf32(mem, mdl_s17 + 0x244, cam_x17)
            lib.acnh_perf_update_live_camera(cam_x17, 0.0, 50.0, cam_x17, 0.0, 0.0, 1,0,0,-cam_x17, 0,1,0,0, 0,0,1,-50.0)
            sk_cs_med += int(lib.acnh_perf_should_skip_culled_static_cull_15hz(mem_ptr, mc_s17))
        assert sk_cs_med == 6, f"43c move_dist=2.5 (>=2.0) must stay 15 Hz (6/12), got {sk_cs_med}"
        # Fast turn move_dist=4.2 (>= 4.0) or cam_cut -> 0 skips (30 Hz)!
        f_q17 += 1; lib.acnh_perf_on_frame_end(f_q17, 950, 38_000_000)
        cam_x17 += 4.2
        wrf32(mem, mdl_s17 + 0x244, cam_x17)
        lib.acnh_perf_update_live_camera(cam_x17, 0.0, 50.0, cam_x17, 0.0, 0.0, 1,0,0,-cam_x17, 0,1,0,0, 0,0,1,-50.0)
        assert not lib.acnh_perf_should_skip_culled_static_cull_15hz(mem_ptr, mc_s17), "43c move_dist>=4.0 must wake 30 Hz!"
        print("[PASS] Test 43: Wave Q17 pack (Clean DepthShadow OFF config/predicate/0x02aa1380 skip/0x02aa1200 white clear/all scene+ev+cam_cut+warmup+rollback guards, Villager far_walk 8u & >28u offscreen 6 Hz, Culled static 0x010455a0 >25u 10 Hz)")

        # ---- Test 44: Visual Fix #3 + Wave R0/R1/R2 Real Wii U Pack ----
        #   44a: Real Wii U cam_dist=130u grass/weed foreground shield (dist_at<=45u || dz<=25u, no-cam shield) + far-horizon cull
        #   44b: Wave R0 SSAO UAF epoch protection (rt_heap_destroy_epoch bump blocks stale byte restore!)
        #   44c: Wave R1 B2 draws_ema < 180 unlatch + c1_active_ema_ms >= 32ms hold down to 150 draws
        #   44d: Wave R1 B1 wide shadow clean-off hysteresis (>=35ms OFF, holds 28-34ms, <=27ms ON, ALWAYS ON in ev=1!)
        #        + bystander villager flat-ground cosmetic trim in ev=1 while speaker stays 30 Hz
        #   44e: Wave R2 C1 Real Wii U default PlanarRefl gov>=3 cut, C2 shadow-frustum bypass & ev=1 invalidation in mcull/msync,
        #        and C3 Real Wii U vs Cemu cloth (actor_kind==0u rigid + is_player 15 Hz LOD 1 + 30 Hz reproject)
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        lib.mock_set_harness_core(1)
        c = make_cpu()
        c.sp = 0x180000
        f_r = 0

        # 44a: Real Wii U cam_dist=130.0u (eye=(0,0,130), at=(0,0,0), fr has r23=-130 -> nz = 130 - cz, dz = -cz!)
        fr_r = 0x156000
        ctypes.memset(mem_ptr + fr_r, 0, 0x180)
        wrf32(mem, fr_r + 0x00, 1.0); wrf32(mem, fr_r + 0x14, 1.0)
        wrf32(mem, fr_r + 0x28, 1.0); wrf32(mem, fr_r + 0x2c, -130.0)
        wrf32(mem, fr_r + 0xe4, 350.0)
        for _ in range(45):
            f_r += 1; lib.acnh_perf_on_frame_end(f_r, 950, 38_000_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 3
        # No live camera -> NEVER cull!
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr_r, 0.0, 0.0, -80.0, 1.5)
        assert not lib.acnh_perf_should_cull_small_prop_wf(mem_ptr, fr_r, 0.0, 0.0, -80.0, 1.5)
        # Update live camera at Real Wii U cam_dist=130u:
        lib.acnh_perf_update_live_camera(0.0, 0.0, 130.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-130.0)
        assert math.isclose(lib.acnh_perf_get_cam_dist(), 130.0, rel_tol=1e-4)
        # Weeds/grass right at player's feet (cz=0 -> nz=130u, dz=0, dist_at=0) and anywhere within 4.5 tiles (dist_at<=45u)
        # or dz<=25u MUST NEVER be culled by EITHER small_prop or small_prop_wf!
        for r_w in (0.5, 1.0, 1.5, 1.8, 2.4, 3.0, 3.8, 5.5):
            for wx, wz in ((0.0, 0.0), (0.0, 20.0), (0.0, -25.0), (0.0, -45.0), (44.0, -5.0), (100.0, -25.0)):
                assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr_r, wx, 0.0, wz, r_w), (
                    f"44a VF3 culled foreground weed/prop spr={r_w} at ({wx},{wz})!"
                )
                assert not lib.acnh_perf_should_cull_small_prop_wf(mem_ptr, fr_r, wx, 0.0, wz, r_w), (
                    f"44a VF3 _wf culled foreground weed/prop spr={r_w} at ({wx},{wz})!"
                )
        # Far horizon beyond player (dist_at > 45u && dz >= 35/45/55u) culls cleanly; >5.5f stays 100% shielded!
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr_r, 30.0, 0.0, -35.0, 2.4)
        assert lib.acnh_perf_should_cull_small_prop_wf(mem_ptr, fr_r, 30.0, 0.0, -35.0, 2.4)
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr_r, 30.0, 0.0, -35.0, 3.0)
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr_r, 0.0, 0.0, -45.5, 3.8)
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr_r, 0.0, 0.0, -54.5, 5.5)
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr_r, 0.0, 0.0, -55.0, 5.5)
        assert not lib.acnh_perf_should_cull_small_prop_wf(mem_ptr, fr_r, 0.0, 0.0, -100.0, 6.0)

        # 44b: Wave R0 SSAO UAF epoch guard
        view_r = 0xa0000; sfx_r = 0xa1000; sobj_r = 0xa3000
        ctypes.memset(mem_ptr + 0xa0000, 0, 0x6000)
        wr64(mem, sfx_r + 0x420, sobj_r)
        mem[sobj_r + 0x6c8] = 1
        c.x[0] = sfx_r; c.x[1] = 0xa2000; c.x[2] = view_r; c.x[3] = 0xa2400
        lib.hle_perf_ssao_draw(ctypes.byref(c))
        assert mem[sobj_r + 0x6c8] == 0, "44b SSAO draw cut must clear [ssao_obj+0x6c8]=0!"
        # Normal same-epoch release restores byte to 1:
        c.x[0] = sfx_r; c.x[1] = view_r
        lib.hle_perf_ssao_release(ctypes.byref(c))
        assert mem[sobj_r + 0x6c8] == 1, "44b same-epoch SSAO release must restore [ssao_obj+0x6c8]=1!"
        # Freed/reused SSAO object across heap destroy epoch MUST NOT suffer UAF byte overwrite!
        c.x[0] = sfx_r; c.x[1] = 0xa2000; c.x[2] = view_r; c.x[3] = 0xa2400
        lib.hle_perf_ssao_draw(ctypes.byref(c))
        assert mem[sobj_r + 0x6c8] == 0
        mem[sobj_r + 0x6c8] = 0xA5  # Simulate new object occupying freed SSAO memory
        lib.mock_bump_heap_destroy_epoch()
        c.x[0] = sfx_r; c.x[1] = view_r
        lib.hle_perf_ssao_release(ctypes.byref(c))
        assert mem[sobj_r + 0x6c8] == 0xA5, f"44b Wave R0 UAF! SSAO release overwrote freed memory: 0x{mem[sobj_r+0x6c8]:02x}"

        # 44c: Wave R1 B2 c1_active_ema_ms >= 32ms hold down to draws=150 (prevents zoomed dialogue gov=3->0 cliff!)
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.mock_set_frame_step_ns(36_000_000)  # 36ms Core 1 active time per procFrame_
        c = make_cpu()
        f_r = 0
        for _ in range(45):
            f_r += 1
            c.x[0] = 0x30000
            lib.acnh_perf_realtime_proc_frame(ctypes.byref(c))
            lib.acnh_perf_on_frame_end(f_r, 950, 36_000_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 3 and lib.acnh_perf_dense_island_active()
        # Zoomed dialogue draws=165 (< 180, >= 150) while C1 active=36ms (>= 32ms): MUST HOLD gov=3 & latches!
        for _ in range(40):
            f_r += 1
            c.x[0] = 0x30000
            lib.acnh_perf_realtime_proc_frame(ctypes.byref(c))
            lib.acnh_perf_on_frame_end(f_r, 165, 36_000_000)
        assert lib.acnh_perf_dense_island_active(), "44c Wave R1 B2 c1_hold failed to hold dense_island at draws=165 / C1=36ms!"
        assert lib.acnh_perf_get_cpu_gov_level() == 3, "44c Wave R1 B2 gov dropped during zoomed dialogue with C1=36ms!"
        assert lib.acnh_perf_q16_sound_15hz_active(), "44c Wave R1 B2 sound_15hz dropped during zoomed dialogue with C1=36ms!"
        # Interior draws=135 (< 150 & < 160) for 25 frames MUST clear latches cleanly even if C1 stays busy!
        for _ in range(25):
            f_r += 1
            c.x[0] = 0x30000
            lib.acnh_perf_realtime_proc_frame(ctypes.byref(c))
            lib.acnh_perf_on_frame_end(f_r, 135, 36_000_000)
        assert not lib.acnh_perf_dense_island_active(), "44c Interior draws=135 failed to clear latches!"
        assert lib.acnh_perf_get_cpu_gov_level() == 0

        # 44d: Wave R1 B1 wide shadow clean-off hysteresis (>=35ms OFF, holds 28-34ms, <=27ms ON, ALWAYS ON in ev=1!)
        #      + bystander flat-ground cosmetic trim in ev=1 while speaker stays 30 Hz
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_apply_cfg_buf(b"depth_shadow_off=1\n")  # Wave W5.6: opt-in to test Wave R1 B1 hysteresis!
        c = make_cpu()
        efm_slot_r = 0x81000; efm_obj_r = 0x82000
        wr64(mem, 0x0000f018, efm_slot_r); wr64(mem, efm_slot_r, efm_obj_r); wr64(mem, efm_obj_r + 0x1da0, 0)
        ds_r = 0x10000; casc_r = 0x12000
        ctypes.memset(mem_ptr + ds_r, 0, 0x400)
        wr32(mem, ds_r + 0x238, 1); wr32(mem, ds_r + 0x370, 1); wr64(mem, ds_r + 0x378, casc_r)
        f_r = 0
        # Ramp to gov==3 at 32.5ms (>=30.5ms gov3, but <35.0ms shadow-off threshold!) + draw shadow once
        # (10f warmup + 4f latch + 3*12f single-step debounce = 50f -> run 55f)
        for _ in range(55):
            f_r += 1; lib.acnh_perf_on_frame_end(f_r, 950, 32_500_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            if f_r == 15:
                c.x[0] = ds_r; c.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
        assert lib.acnh_perf_get_cpu_gov_level() == 3
        assert not lib.acnh_perf_depth_shadow_clean_off_active(), "44d shadow clean-off must wait for >=35ms on Real Wii U!"
        # Cross >= 35.0ms -> latches OFF cleanly!
        for _ in range(25):
            f_r += 1; lib.acnh_perf_on_frame_end(f_r, 950, 36_500_000)
        assert lib.acnh_perf_depth_shadow_clean_off_active(), "44d shadow clean-off must activate at >=35ms!"
        # Drop to 28.5ms (gov steps 3->2, but 28.5ms > 27.0ms!) -> MUST HOLD shadow clean-off (zero strobing in 28-34ms!)
        for _ in range(40):
            f_r += 1; lib.acnh_perf_on_frame_end(f_r, 950, 28_500_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 2
        assert lib.acnh_perf_depth_shadow_clean_off_active(), "44d shadow clean-off strobed OFF at 28.5ms (>27ms hysteresis)!"
        # Drop to 26.0ms (<= 27.0ms) -> cleanly restores shadows!
        for _ in range(35):
            f_r += 1; lib.acnh_perf_on_frame_end(f_r, 950, 26_000_000)
        assert not lib.acnh_perf_depth_shadow_clean_off_active(), "44d shadow clean-off failed to restore at <=27ms!"
        # Re-arm at 38ms and verify ev=1 IMMEDIATELY restores crisp dialogue shadows while non-speaking bystander
        # flat-ground cosmetic trim stays active and speaking villager stays 30 Hz!
        for _ in range(45):
            f_r += 1; lib.acnh_perf_on_frame_end(f_r, 950, 38_000_000)
        assert lib.acnh_perf_depth_shadow_clean_off_active()
        act_b = 0x129000; xf_b = 0x129a00; mc_b = 0x12a000; pa0_b = 0x130000
        ctypes.memset(mem_ptr + act_b, 0, 0xd000)
        wr64(mem, act_b + 0x00, 0x040d58a0); wr32(mem, act_b + 0x150, 1); wr32(mem, act_b + 0x15c, 6)
        wr64(mem, act_b + 0x60, mc_b); wr64(mem, act_b + 0x68, xf_b); wr64(mem, act_b + 0xa0, pa0_b)
        wrf32(mem, xf_b + 0x280, -6.0); wrf32(mem, xf_b + 0x290, 0.3)
        mem[pa0_b + 0x178] = 1; wrf32(mem, pa0_b + 0x4fe4, 1.0)
        wr64(mem, efm_obj_r + 0x1da0, 1)
        f_r += 1; lib.acnh_perf_on_frame_end(f_r, 950, 38_000_000)
        sc_ev_r = lib.mock_get_shdcalc_calls()
        c.x[0] = ds_r; c.x[1] = 0x13000; c.x[2] = 0x13100; lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
        assert lib.mock_get_shdcalc_calls() == sc_ev_r + 1, "44d CRITICAL: ev=1 dialogue MUST run DepthShadow::calc!"
        assert not lib.acnh_perf_depth_shadow_clean_off_active(), "44d CRITICAL: ev=1 dialogue MUST preserve crisp shadows!"
        by_sk = sp_sk = 0
        for _ in range(10):
            f_r += 1; lib.acnh_perf_on_frame_end(f_r, 950, 38_000_000)
            wr32(mem, mc_b + 0xba0, 0)
            by_sk += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_b, 0x200, True))
            wr32(mem, mc_b + 0xba0, 1)
            sp_sk += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_b, 0x200, True))
        assert by_sk == 5, f"44d non-speaking bystander flat cosmetic in ev=1 expected 5/10, got {by_sk}"
        assert sp_sk == 0, f"44d speaking villager in ev=1 MUST stay 30 Hz (0/10), got {sp_sk}"
        wr64(mem, efm_obj_r + 0x1da0, 0)

        # 44e.1: Wave R2 C1 Real Wii U default gate_planar_refl=True cuts strictly at dense_island && gov>=3 (8f debounce)
        view_c1 = 0xa0000; pfx_c1 = 0xa4000; p420_c1 = 0xa5000
        ctypes.memset(mem_ptr + 0xa0000, 0, 0x6000)
        wr64(mem, pfx_c1 + 0x420, p420_c1); wrf32(mem, p420_c1 + 0x320, 0.5); wrf32(mem, p420_c1 + 0x324, 0.5)
        assert lib.mock_get_gate_planar_refl(), "44e.1 Real Wii U gate_planar_refl must default True!"
        for _ in range(9):
            f_r += 1; lib.acnh_perf_on_frame_end(f_r, 950, 38_000_000)
            c.x[0] = pfx_c1; c.x[1] = 0xa2000; c.x[2] = view_c1
            lib.hle_perf_planar_refl_draw(ctypes.byref(c))
            c.x[0] = pfx_c1; c.x[1] = view_c1
            lib.hle_perf_planar_refl_release(ctypes.byref(c))
        assert lib.acnh_perf_is_refl_cut(), "44e.1 Real Wii U default PlanarRefl MUST cut at dense_island && gov>=3!"
        assert rd64(mem, view_c1 + 0x88) == 0xFACE0000 + 13, "44e.1 PlanarRefl cut must bind slot 13 BLACK fallback!"
        lib.acnh_perf_apply_cfg_buf(b"gate_planar_refl=0\n")
        f_r += 1; lib.acnh_perf_on_frame_end(f_r, 950, 38_000_000)
        c.x[0] = pfx_c1; c.x[1] = 0xa2000; c.x[2] = view_c1
        lib.hle_perf_planar_refl_draw(ctypes.byref(c))
        assert not lib.acnh_perf_is_refl_cut(), "44e.1 gate_planar_refl=0 rollback failed!"

        # 44e.2: Wave R2 C2 shadow-frustum bypass in mcull + shadow-only 0x400 skip in msync/culled-static when clean-off active,
        #        with immediate invalidation when ev=1 turns shadows back ON!
        f_r += 1; lib.acnh_perf_on_frame_end(f_r, 950, 38_000_000)
        c.x[0] = ds_r; c.x[1] = 0x13000; c.x[2] = 0x13100; lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
        lib.acnh_perf_test_set_core_id(1); lib.mock_set_harness_core(1)
        fr_slot_r = 0x0f008; fr_sp_r = 0x100000; fr_mgr_r = 0x100100; fr_sub_r = 0x101000
        shd_h_r = 0x103000; shd_a_r = 0x106000; shd_f_r = 0x108000
        mc_c2 = 0x10a000; act_c2 = 0x10ac00; xf_c2 = 0x10b000; mdl_c2 = 0x10b400
        ctypes.memset(mem_ptr + 0x100000, 0, 0x10000)
        wr64(mem, fr_slot_r, fr_sp_r); wr64(mem, fr_sp_r, fr_mgr_r); wr64(mem, fr_mgr_r + 0x58, fr_sub_r)
        f_mc2 = fr_sub_r + 0x138
        wrf32(mem, f_mc2 + 0x00, 1.0); wrf32(mem, f_mc2 + 0x14, 1.0); wrf32(mem, f_mc2 + 0x28, 1.0); wrf32(mem, f_mc2 + 0x2c, -50.0)
        wrf32(mem, f_mc2 + 0xe0, 1.0); wrf32(mem, f_mc2 + 0xe4, 300.0)
        wr64(mem, fr_sub_r + 0xe88, shd_h_r); wr32(mem, shd_h_r + 0x1a70, 1); wr64(mem, shd_h_r + 0x1a78, shd_a_r)
        wr64(mem, shd_a_r + 0x378, shd_f_r); wr32(mem, shd_f_r + 0x438, 1)
        # Shadow plane puts z=150 STRICTLY INSIDE shadow frustum (plane +z - 300 <= 0 -> 150 - 300 = -150 < 0!),
        # while z=150 is STRICTLY OUTSIDE main frustum (nz = 50 - 150 = -100 < 0)!
        wrf32(mem, shd_f_r + 0x43c + 0x8, 1.0); wrf32(mem, shd_f_r + 0x43c + 0xc, 300.0)
        wr32(mem, mc_c2 + 0x8f8, 0x104); wr64(mem, mc_c2 + 0x48, act_c2); wr64(mem, mc_c2 + 0x8a8, mdl_c2)
        wr64(mem, act_c2 + 0x00, 0x04061de8); wr64(mem, act_c2 + 0x68, xf_c2); wrf32(mem, xf_c2 + 0x280, 150.0)
        wrf32(mem, mdl_c2 + 0x244, 0.0); wrf32(mem, mdl_c2 + 0x264, 150.0); wrf32(mem, mdl_c2 + 0x298, 150.0); wrf32(mem, mdl_c2 + 0x29c, 2.0)
        assert lib.acnh_perf_depth_shadow_clean_off_active()
        # Warm 10f mc_age
        for _ in range(10):
            f_r += 1; lib.acnh_perf_on_frame_end(f_r, 950, 38_000_000)
            lib.mock_set_mcull_ret(0x55); c.x[0] = mc_c2; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
        while (((mc_c2 >> 6) + f_r + 1) % 12) == 0 or (((mc_c2 >> 6) + f_r + 1) % 8) == 0:
            f_r += 1; lib.acnh_perf_on_frame_end(f_r, 950, 38_000_000)
            c.x[0] = mc_c2; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
        f_r += 1; lib.acnh_perf_on_frame_end(f_r, 950, 38_000_000)
        lib.mock_set_mcull_ret(0x55); c.x[0] = mc_c2; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
        assert c.x[0] == 0, "44e.2 Wave R2 C2 mcull MUST bypass sun shadow frustum when clean-off is active!"
        # Culled-static 0x010455a0 skip accepts shadow-only mc_flags=0x400 when clean-off is active:
        wr32(mem, mc_c2 + 0x8f8, 0x400)
        sk_c2_shd = 0
        for _ in range(6):
            f_r += 1; lib.acnh_perf_on_frame_end(f_r, 950, 38_000_000)
            sk_c2_shd += int(lib.acnh_perf_should_skip_culled_static_cull_15hz(mem_ptr, mc_c2))
        assert sk_c2_shd > 0, "44e.2 Wave R2 C2 culled_static_cull_15hz must skip shadow-only 0x400 when clean-off active!"
        # Turning shadows back ON via ev=1 MUST immediately invalidate C2 mcull proof & wake 0x400!
        wr64(mem, efm_obj_r + 0x1da0, 1)
        f_r += 1; lib.acnh_perf_on_frame_end(f_r, 950, 38_000_000)
        c.x[0] = ds_r; c.x[1] = 0x13000; c.x[2] = 0x13100; lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
        assert not lib.acnh_perf_depth_shadow_clean_off_active()
        assert not lib.acnh_perf_should_skip_culled_static_cull_15hz(mem_ptr, mc_c2), "44e.2 ev=1 must wake shadow-only 0x400!"
        wr32(mem, mc_c2 + 0x8f8, 0x104)
        lib.mock_set_mcull_ret(0x55); c.x[0] = mc_c2; lib.acnh_perf_gate_model_cull(ctypes.byref(c))
        assert c.x[0] == 0x55, "44e.2 Wave R2 C2 ev=1 MUST immediately invalidate shadow-bypassed mcull proof!"
        wr64(mem, efm_obj_r + 0x1da0, 0); wr64(mem, fr_slot_r, 0)

        # 44e.3: Wave R2 C3 Cemu (!rt_is_real_wiiu) keeps Player body 100% 30 Hz & prop <=14u 15 Hz!
        lib.mock_reset()
        lib.mock_set_real_wiiu(False)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1); lib.mock_set_harness_core(1)
        f_r = 0
        for _ in range(45):
            f_r += 1; lib.acnh_perf_on_frame_end(f_r, 950, 38_000_000)
        assert lib.acnh_perf_get_cpu_gov_level() == 3
        big_mem_r = mmap.mmap(-1, 0x4300000)
        big_arr_r = None
        try:
            big_arr_r = (ctypes.c_uint8 * 0x4300000).from_buffer(big_mem_r)
            big_ptr_r = ctypes.addressof(big_arr_r)
            wr64(big_arr_r, 0x042d0670, 0x00100000)
            wr64(big_arr_r, 0x042d0660, 0x00100100); big_arr_r[0x00100100] = 0
            wr64(big_arr_r, 0x042d1740, 0x00100200)
            wr64(big_arr_r, 0x042d17b0, 0x00100300)
            for off_id in (0, 20, 40): wrf32(big_arr_r, 0x00100300 + off_id, 1.0)
            def setup_c3(base, pid, avt, px):
                cl = base; x22 = base + 0x100; skel = base + 0x200; arr_e = base + 0x300
                r_arr = base + 0x400; l1 = base + 0x500; l2 = base + 0x540; l3 = base + 0x580
                mc = base + 0x700; mdl = base + 0x1000; act = base + 0x1400; pmdl = base + 0x1800
                wr32(big_arr_r, cl + 0x48, 1 << 17)
                wr32(big_arr_r, cl + 0x10, 1); wr32(big_arr_r, cl + 0x18, arr_e); wr32(big_arr_r, cl + 0x50, x22)
                wr32(big_arr_r, arr_e + 24, 1); wr32(big_arr_r, arr_e + 28, 0x3f800000); wr32(big_arr_r, arr_e + 32, 6)
                wr32(big_arr_r, x22 + 8, 1); wr32(big_arr_r, x22 + 16, l1)
                wr32(big_arr_r, x22 + 24, 1); wr32(big_arr_r, x22 + 32, r_arr)
                wr32(big_arr_r, x22 + 40, skel); wr32(big_arr_r, skel + 56, base + 0x280)
                for off_r in (0, 20, 40): wrf32(big_arr_r, r_arr + off_r, 1.0)
                wr32(big_arr_r, l1 + 0, 1); wr32(big_arr_r, l1 + 8, l2)
                wr32(big_arr_r, l2 + 0, 1); wr32(big_arr_r, l2 + 8, l3)
                wr64(big_arr_r, mc + 0x48, act); wr64(big_arr_r, mc + 0x8a8, mdl); wr32(big_arr_r, mc + 0x8f8, 0x202)
                wr64(big_arr_r, mc + 0xdc0, pmdl)
                wr64(big_arr_r, act + 0x00, avt); wr32(big_arr_r, act + 0x15c, pid)
                for m_va in (mdl, pmdl):
                    wrf32(big_arr_r, m_va + 0x238, 1.0); wrf32(big_arr_r, m_va + 0x24c, 1.0); wrf32(big_arr_r, m_va + 0x260, 1.0)
                    wrf32(big_arr_r, m_va + 0x244, px)
                    for o in (0x268, 0x26c, 0x270, 0x274, 0x278, 0x27c): wrf32(big_arr_r, m_va + o, 1.0)
                return cl, mc, mdl
            cl_p_c, mc_p_c, mdl_p_c = setup_c3(0x160000,   1, 0x040e3578,  2.0)  # Player body on Cemu
            cl_f_c, mc_f_c, mdl_f_c = setup_c3(0x164000, 132, 0x040f4030, 10.0)  # Tent flag prop on Cemu
            lib.mock_enable_fa00(True)
            c_r = Cpu(); c_r.mem = big_ptr_r; c_r.sp = 0x1b0000
            dt30 = 1.0 / 30.0
            for k in range(5):
                f_r += 1; lib.acnh_perf_on_frame_end(f_r, 950, 38_000_000)
                lib.acnh_perf_update_live_camera(0.2 * k, 0.0, 50.0, 0.2 * k, 0.0, 0.0, 1,0,0,-0.2*k, 0,1,0,0, 0,0,1,-50.0)
                for cl_i, mc_i, mdl_i, ox in ((cl_p_c, mc_p_c, mdl_p_c, 2.0), (cl_f_c, mc_f_c, mdl_f_c, 10.0)):
                    wrf32(big_arr_r, mdl_i + 0x244, ox + 0.2 * k)
                    c_r.x[0] = cl_i; c_r.x[1] = mdl_i; c_r.x[3] = 0; set_vf32(c_r, 0, dt30)
                    lib.acnh_perf_set_phive_cloth_mc_hint(mc_i); lib.hle_perf_phive_cloth_calc(ctypes.byref(c_r)); lib.acnh_perf_set_phive_cloth_mc_hint(0)
            cemu_pl_sk = cemu_pr_sk = 0
            cx_r = 1.0
            for _ in range(10):
                f_r += 1; lib.acnh_perf_on_frame_end(f_r, 950, 38_000_000)
                cx_r += 1.4
                lib.acnh_perf_update_live_camera(cx_r, 0.0, 50.0, cx_r, 0.0, 0.0, 1,0,0,-cx_r, 0,1,0,0, 0,0,1,-50.0)
                wrf32(big_arr_r, mdl_p_c + 0x244, cx_r + 2.0)
                wrf32(big_arr_r, mdl_f_c + 0x244, cx_r + 10.0)
                if lib.acnh_perf_try_skip_phive_cloth_fast_cpu(ctypes.byref(c_r), cl_p_c, mc_p_c, dt30, 0, True): cemu_pl_sk += 1
                if lib.acnh_perf_try_skip_phive_cloth_fast_cpu(ctypes.byref(c_r), cl_f_c, mc_f_c, dt30, 0, True): cemu_pr_sk += 1
            assert cemu_pl_sk == 0, f"44e.3 Cemu Player body must stay 100% 30Hz (0/10), got {cemu_pl_sk}"
            assert cemu_pr_sk == 5, f"44e.3 Cemu prop <=14u must stay 15Hz (5/10), got {cemu_pr_sk}"
            lib.mock_enable_fa00(False)
        finally:
            big_arr_r = None
            big_mem_r.close()
        assert lib.mock_get_strict_invariant_mask() == 0, "44e Cemu strict invariants violated!"
        print("[PASS] Test 44: Visual Fix #3 + Wave R0/R1/R2 pack (cam_dist=130u weed/grass shield, SSAO R0 UAF epoch guard, R1-B2 <180/c1_hold, R1-B1 wide shadow hysteresis 35/27ms + ev=1 dialogue shadow preservation + bystander trim, R2-C1/C2/C3)")

        # ---- Test 45: CharaMake / Wardrobe / Mirror UI Preview Shirt Hem Clipping & Flicker Regression Suite
        #   45a. High-pressure interior (draws=113, 55ms -> pres=1.00) with layer[0] Airport camera looking away:
        #        - PlayerPartsTops (pid=116 / vt=0x040e6920) placed behind layer[0] camera (z=70, nz=-20) gets
        #          0 phive_cloth_skips (even when mc+0x8b0 == 0)!
        #        - Non-main-view UI preview model (mc+0x8b0 != 0) placed behind layer[0] camera gets
        #          0 phive_cloth_skips AND cloth_lod == 0 (full stock solver)!
        #        - Main-view background unshielded cloth (pcl_bg, mc+0x8b0 == 0, act == 0) still skips normally!
        #   45b. Skeleton stagger shield (acnh_perf_model_forbids_skel_stagger + per-core inhibit push/pop):
        #        - Returns True for non-main-view (mc+0x8b0 != 0), main_vis==1 (mc+0x8f8 & 0x200), Player (pid=1),
        #          PlayerPartsTops (pid=116 / vt=0x040e6920), ActorPreview/ItemPreview/UI shielded pids (e.g. 2, 101, 142),
        #          and resolves mc from model -> anim_mgr(+0x50) -> mc_cb(+0xc0, vt=0x04022558) -> mc(+0x08) when mc_hint==0!
        #        - Returns False for off-cam invisible (mc+0x8b0==0, mc+0x8f8==0) Villagers (pid=5/6/25), NpcParts (126..130),
        #          and unshielded props (pid=9), keeping distant off-cam Island skeletons staggerable!
        #        - Balanced push/pop (incl. nesting depth 2->1->0, underflow safety, and per-core isolation) yields 0 skel_skips
        #          while inhibited and restores normal off-cam skel_skips once popped!
        #   45c. Defensive perf_msync_try_skip Tier-2 shield: non-main-view (mc+0x8b0 != 0) off-cam animated model gets
        #        0 msync_t2_skips, while main-view (mc+0x8b0 == 0) off-cam animated model still skips!
        lib.mock_reset()
        lib.mock_set_real_wiiu(False)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        lib.mock_set_harness_core(1)
        c45 = make_cpu()
        ctypes.memset(mem_ptr, 0, 0x1c0000)
        dt30 = 1.0 / 30.0

        # Helper to build (cloth, mc, mdl, act, anim_mgr, mc_cb) placed behind layer[0] camera (z=70 -> nz=-20)
        def setup_t45_actor(base, pid, avt, view_idx, mc_flags, z_pos=70.0):
            cl = base; mc = base + 0x100; mdl = base + 0xb00
            act = base + 0xf00; am = base + 0x1200; mccb = base + 0x1400
            wr64(mem, mc + 0x48, act)
            wr64(mem, mc + 0x8a8, mdl)
            wr32(mem, mc + 0x8b0, view_idx)
            wr32(mem, mc + 0x8f8, mc_flags)
            wr64(mem, act + 0x00, avt)
            wr32(mem, act + 0x15c, pid)
            wr64(mem, mdl + 0x50, am)
            wr64(mem, am + 0xc0, mccb)
            wr64(mem, mccb + 0x00, 0x04022558)
            wr64(mem, mccb + 0x08, mc)
            wrf32(mem, mdl + 0x238, 1.0); wrf32(mem, mdl + 0x24c, 1.0); wrf32(mem, mdl + 0x260, 1.0)
            wrf32(mem, mdl + 0x244, 0.0); wrf32(mem, mdl + 0x254, 0.0); wrf32(mem, mdl + 0x264, z_pos)
            return cl, mc, mdl, act

        # 45a actors (all placed behind layer[0] Airport camera at z=70 -> off_cam == true!)
        cl_tops_mv, mc_tops_mv, mdl_tops_mv, _   = setup_t45_actor(0x50000, 116, 0x040e6920, 0, 0x000)  # PlayerPartsTops main-view off-cam
        cl_tops_ui, mc_tops_ui, mdl_tops_ui, _   = setup_t45_actor(0x52000, 116, 0x040e6920, 1, 0x000)  # PlayerPartsTops CharaMake UI view
        cl_prev_ui, mc_prev_ui, mdl_prev_ui, _   = setup_t45_actor(0x54000,   9, 0x040f4030, 2, 0x000)  # Generic non-main-view preview cloth
        cl_bg_ok,   mc_bg_ok,   mdl_bg_ok,   _   = setup_t45_actor(0x56000,   9, 0x040f4030, 0, 0x000)  # Main-view unshielded off-cam cloth (must skip!)
        # 45b extra actors for acnh_perf_model_forbids_skel_stagger coverage
        _, mc_vis_prop, mdl_vis_prop, _          = setup_t45_actor(0x58000,   9, 0x040f4030, 0, 0x200)  # main_vis==1 unshielded prop
        _, mc_pl_body,  mdl_pl_body,  _          = setup_t45_actor(0x5a000,   1, 0x040e3578, 0, 0x000)  # Player body off-cam
        _, mc_act_prev, mdl_act_prev, _          = setup_t45_actor(0x5c000,   2, 0x04000000, 0, 0x000)  # Shielded UI/Preview pid=2
        _, mc_item_prv, mdl_item_prv, _          = setup_t45_actor(0x5e000, 142, 0x04000000, 0, 0x000)  # Shielded UI/Demo pid=142
        _, mc_vil_off,  mdl_vil_off,  _          = setup_t45_actor(0x60000,   5, 0x040d58a0, 0, 0x000)  # Off-cam Villager pid=5
        _, mc_npcp_off, mdl_npcp_off, _          = setup_t45_actor(0x62000, 128, 0x040dd428, 0, 0x000)  # Off-cam NpcParts pid=128

        # Ramp high-pressure interior (draws=113, 55ms -> pres=1.00, warmup==0)
        for f45 in range(1, 26):
            lib.acnh_perf_on_frame_end(f45, 113, 55_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        st45 = AcnhPerfStats()
        lib.acnh_perf_get_stats(ctypes.byref(st45))
        assert st45.pressure >= 0.99 and st45.warmup_remaining == 0, (
            f"45a failed to reach pres=1.00 interior: pres={st45.pressure}, wu={st45.warmup_remaining}"
        )

        # Warm first 5 frames + test 20 post-warmup frames under draws=113, pres=1.00
        tops_mv_runs = tops_ui_runs = prev_ui_runs = bg_ok_runs = 0
        for f45 in range(26, 51):
            lib.acnh_perf_on_frame_end(f45, 113, 55_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            # 1) PlayerPartsTops (main-view off-cam): MUST run every frame (0 skips!)
            b = lib.mock_get_pcloth_calls()
            c45.x[0] = cl_tops_mv; c45.x[1] = mdl_tops_mv; c45.x[3] = 0; set_vf32(c45, 0, dt30)
            lib.acnh_perf_set_phive_cloth_mc_hint(mc_tops_mv)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c45))
            lib.acnh_perf_set_phive_cloth_mc_hint(0)
            if f45 >= 31:
                tops_mv_runs += lib.mock_get_pcloth_calls() - b
            # 2) PlayerPartsTops (CharaMake non-main-view mc+0x8b0==1): MUST run every frame AND cloth_lod == 0!
            b = lib.mock_get_pcloth_calls()
            c45.x[0] = cl_tops_ui; c45.x[1] = mdl_tops_ui; c45.x[3] = 0; set_vf32(c45, 0, dt30)
            lib.acnh_perf_set_phive_cloth_mc_hint(mc_tops_ui)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c45))
            lib.acnh_perf_set_phive_cloth_mc_hint(0)
            assert lib.mock_get_pcloth_last_lod() == 0, (
                f"45a CharaMake non-main-view PlayerPartsTops MUST use cloth_lod==0, got {lib.mock_get_pcloth_last_lod()}"
            )
            if f45 >= 31:
                tops_ui_runs += lib.mock_get_pcloth_calls() - b
            # 3) Generic non-main-view (mc+0x8b0==2) UI preview cloth: MUST run every frame AND cloth_lod == 0!
            b = lib.mock_get_pcloth_calls()
            c45.x[0] = cl_prev_ui; c45.x[1] = mdl_prev_ui; c45.x[3] = 0; set_vf32(c45, 0, dt30)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c45))  # also tests mc_hint==0 anim_mgr->mc_cb->mc resolution!
            assert lib.mock_get_pcloth_last_lod() == 0, (
                f"45a non-main-view UI preview cloth MUST use cloth_lod==0, got {lib.mock_get_pcloth_last_lod()}"
            )
            if f45 >= 31:
                prev_ui_runs += lib.mock_get_pcloth_calls() - b
            # 4) Main-view unshielded off-cam cloth (mc+0x8b0==0, pid=9): MUST still skip (preserves Test 21)!
            b = lib.mock_get_pcloth_calls()
            c45.x[0] = cl_bg_ok; c45.x[1] = mdl_bg_ok; c45.x[3] = 0; set_vf32(c45, 0, dt30)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c45))
            if f45 >= 31:
                bg_ok_runs += lib.mock_get_pcloth_calls() - b

        assert tops_mv_runs == 20, f"45a PlayerPartsTops off-cam MUST have 0 skips (20/20 runs), got {tops_mv_runs}/20"
        assert tops_ui_runs == 20, f"45a CharaMake UI PlayerPartsTops MUST have 0 skips (20/20 runs), got {tops_ui_runs}/20"
        assert prev_ui_runs == 20, f"45a non-main-view UI preview cloth MUST have 0 skips (20/20 runs), got {prev_ui_runs}/20"
        assert bg_ok_runs <= 10, f"45a main-view unshielded off-cam cloth must still throttle, got {bg_ok_runs}/20 runs"
        # Also verify acnh_perf_will_skip_phive_cloth & acnh_perf_try_skip_phive_cloth_fast agree (never skip shielded!)
        for cl_s, mc_s, tag_s in ((cl_tops_mv, mc_tops_mv, "tops_mv"), (cl_tops_ui, mc_tops_ui, "tops_ui"), (cl_prev_ui, mc_prev_ui, "prev_ui")):
            assert not lib.acnh_perf_will_skip_phive_cloth(mem_ptr, cl_s, mc_s), f"45a will_skip MUST be False for {tag_s}"
            assert not lib.acnh_perf_try_skip_phive_cloth_fast(mem_ptr, cl_s, mc_s, dt30), f"45a try_skip_fast MUST be False for {tag_s}"

        # 45b: Verify acnh_perf_model_forbids_skel_stagger classification (both with mc_hint and mc_hint==0!)
        for mdl_v, mc_v, name_v in (
            (mdl_tops_ui, mc_tops_ui, "CharaMake PlayerPartsTops (8b0=1)"),
            (mdl_prev_ui, mc_prev_ui, "UI preview prop (8b0=2)"),
            (mdl_vis_prop, mc_vis_prop, "main_vis==1 prop"),
            (mdl_pl_body, mc_pl_body, "Player body (pid=1)"),
            (mdl_tops_mv, mc_tops_mv, "PlayerPartsTops (pid=116)"),
            (mdl_act_prev, mc_act_prev, "ActorPreview/UI (pid=2)"),
            (mdl_item_prv, mc_item_prv, "UI/Demo (pid=142)"),
        ):
            assert lib.acnh_perf_model_forbids_skel_stagger(mem_ptr, mdl_v, mc_v), f"45b MUST forbid stagger (hint) for {name_v}"
            assert lib.acnh_perf_model_forbids_skel_stagger(mem_ptr, mdl_v, 0), f"45b MUST forbid stagger (chain) for {name_v}"
        for mdl_v, mc_v, name_v in (
            (mdl_bg_ok, mc_bg_ok, "off-cam unshielded prop (pid=9)"),
            (mdl_vil_off, mc_vil_off, "off-cam Villager (pid=5)"),
            (mdl_npcp_off, mc_npcp_off, "off-cam NpcParts (pid=128)"),
        ):
            assert not lib.acnh_perf_model_forbids_skel_stagger(mem_ptr, mdl_v, mc_v), f"45b MUST allow stagger (hint) for {name_v}"
            assert not lib.acnh_perf_model_forbids_skel_stagger(mem_ptr, mdl_v, 0), f"45b MUST allow stagger (chain) for {name_v}"

        # 45b.2: Verify per-core nesting inhibit push/pop blocks 0x02960c30 stagger cleanly under draws=113, pres=1.00!
        lib.acnh_perf_reset_stats()
        sk_ui_va  = 0x45040
        sk_off_va = 0x45080
        # First-seen warm call for both rigs
        assert not lib.acnh_perf_should_stagger_skel_distant_rig(sk_ui_va, 0.0, 0.0, 70.0, True)
        assert not lib.acnh_perf_should_stagger_skel_distant_rig(sk_off_va, 0.0, 0.0, 70.0, True)
        inhibited_skips = 0
        c2_skips_during_c1_inhibit = 0
        for f45 in range(51, 71):
            lib.acnh_perf_on_frame_end(f45, 113, 55_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            # Nested depth 2 -> 1 -> 0 on Core 1
            lib.acnh_perf_skel_stagger_inhibit_push()
            lib.acnh_perf_skel_stagger_inhibit_push()
            if lib.acnh_perf_should_stagger_skel_distant_rig(sk_ui_va, 0.0, 0.0, 70.0, True):
                inhibited_skips += 1
            # Per-core isolation: Core 2 is NOT inhibited by Core 1's push!
            lib.acnh_perf_test_set_core_id(2)
            if lib.acnh_perf_should_stagger_skel_distant_rig(sk_off_va, 0.0, 0.0, 70.0, True):
                c2_skips_during_c1_inhibit += 1
            lib.acnh_perf_test_set_core_id(1)
            lib.acnh_perf_skel_stagger_inhibit_pop()  # depth 2 -> 1: MUST still inhibit!
            if lib.acnh_perf_should_stagger_skel_distant_rig(sk_ui_va, 0.0, 0.0, 70.0, True):
                inhibited_skips += 1
            lib.acnh_perf_skel_stagger_inhibit_pop()  # depth 1 -> 0
        # Extra pop at depth 0 MUST NOT underflow to 0xffffffff!
        lib.acnh_perf_skel_stagger_inhibit_pop()
        assert inhibited_skips == 0, f"45b inhibited UI/Player skeleton MUST get 0 skel_skips, got {inhibited_skips}"
        assert c2_skips_during_c1_inhibit >= 10, (
            f"45b per-core isolation failed: Core 2 got {c2_skips_during_c1_inhibit} skips during Core 1 inhibit"
        )
        # After returning to depth 0 on Core 1, distant off-cam skeleton MUST resume staggering!
        c1_uninh_skips = 0
        for f45 in range(71, 91):
            lib.acnh_perf_on_frame_end(f45, 113, 55_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            if lib.acnh_perf_should_stagger_skel_distant_rig(sk_ui_va, 0.0, 0.0, 70.0, True):
                c1_uninh_skips += 1
        assert c1_uninh_skips >= 10, f"45b after pop to 0 (plus extra pop guard), off-cam skel must resume staggering: {c1_uninh_skips}"

        # 45c: Defensive perf_msync_try_skip Tier-2 shield for non-main-view (mc+0x8b0 != 0) off-cam animated model
        lib.mock_reset()
        lib.acnh_perf_init()
        c45m = make_cpu()
        ctypes.memset(mem_ptr, 0, 0x1c0000)
        xf_vt45 = 0x80500
        wr64(mem, xf_vt45 + 0x188, 0x0102e580); wr64(mem, xf_vt45 + 0x190, 0x010262f0)
        def setup_t45_msync(base, view_idx):
            mc = base; xf = base + 0x1000; mdl = base + 0x2000; am = base + 0x2800
            wr64(mem, mc + 0x8a8, mdl); wr32(mem, mc + 0x8b0, view_idx); wr32(mem, mc + 0x8f8, 0)
            wr64(mem, xf + 0x00, xf_vt45)
            wrf32(mem, xf + 0x278, 0.0); wrf32(mem, xf + 0x27c, 0.0); wrf32(mem, xf + 0x280, 70.0)
            wrf32(mem, xf + 0x2a0, 1.0); wrf32(mem, xf + 0x2a4, 1.0); wrf32(mem, xf + 0x2a8, 1.0)
            wr64(mem, mdl + 0x50, am); wr32(mem, am + 0x80, 1)  # animated (skl > 0)
            return mc, xf
        mc45_ui, xf45_ui = setup_t45_msync(0x81000, 1)  # non-main-view UI preview
        mc45_mv, xf45_mv = setup_t45_msync(0x85000, 0)  # main-view off-cam animated
        for f45 in range(1, 25):
            lib.acnh_perf_on_frame_end(f45, 500, 42_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            if f45 >= 12:
                c45m.x[0] = mc45_ui; c45m.x[1] = xf45_ui; lib.hle_perf_model_sync_transform(ctypes.byref(c45m))
                c45m.x[0] = mc45_mv; c45m.x[1] = xf45_mv; lib.hle_perf_model_sync_transform(ctypes.byref(c45m))
        ui_ms_runs = mv_ms_runs = 0
        for f45 in range(25, 45):
            lib.acnh_perf_on_frame_end(f45, 500, 42_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            b = lib.mock_get_msync_calls()
            c45m.x[0] = mc45_ui; c45m.x[1] = xf45_ui; lib.hle_perf_model_sync_transform(ctypes.byref(c45m))
            ui_ms_runs += lib.mock_get_msync_calls() - b
            b = lib.mock_get_msync_calls()
            c45m.x[0] = mc45_mv; c45m.x[1] = xf45_mv; lib.hle_perf_model_sync_transform(ctypes.byref(c45m))
            mv_ms_runs += lib.mock_get_msync_calls() - b
        assert ui_ms_runs == 20, f"45c non-main-view (mc+0x8b0!=0) animated model MUST get 0 Tier-2 msync skips (20/20 runs), got {ui_ms_runs}/20"
        assert mv_ms_runs <= 6, f"45c main-view off-cam animated model must still Tier-2 skip, got {mv_ms_runs}/20 runs"
        print("[PASS] Test 45: CharaMake / Wardrobe / Mirror UI preview cloth + skeleton stagger shield (0 pcloth skips, cloth_lod=0, 0 skel skips, per-core nesting inhibit, 0 UI msync T2 skips)")

        # ---- Test 46: Wave T Pack (Fix 1 gate_sound_atten=false, Fix 2 water_wave cam_moving + gate_water_wave=false,
        #               Fix 3 cloth_lod=1 @ dist=15u + acnh_perf_set_cloth_lod, Fix 4 A1 g_scene_destroy_epoch vs
        #               g_heap_destroy_epoch, Fix 5 A2 DepthShadow::draw pass-through, Fix 6 B1 b1_midrange_decim!) ----
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        lib.mock_set_harness_core(1)
        c = make_cpu()
        c.sp = 0x180000
        ctypes.memset(mem_ptr, 0, 0x1c0000)
        f_t = 0

        # 46a (Fix 1): gate_sound_atten defaults to FALSE (0 skips on dense Island gov==3!) and parses via acnh_mem.cfg
        assert not lib.mock_get_gate_sound_atten(), "46a gate_sound_atten MUST default to False!"
        assert lib.mock_get_b1_midrange_decim(), "46f b1_midrange_decim MUST default to True!"
        for _ in range(45):
            f_t += 1
            lib.acnh_perf_on_frame_end(f_t, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        assert lib.acnh_perf_get_cpu_gov_level() == 3 and lib.acnh_perf_dense_island_active()
        snd_surf = 0x3e000; pos_surf = 0x3e400
        wr32(mem, snd_surf + 0x18, 1)
        wrf32(mem, pos_surf + 0, 60.0); wrf32(mem, pos_surf + 4, 0.0); wrf32(mem, pos_surf + 8, 0.0)
        pre_s = lib.mock_get_sound_calls()
        for _ in range(12):
            f_t += 1; lib.acnh_perf_on_frame_end(f_t, 950, 38_000_000)
            c.x[0] = snd_surf; c.x[1] = pos_surf; lib.acnh_perf_gate_sound_atten(ctypes.byref(c))
        assert lib.mock_get_sound_calls() - pre_s == 12, "46a default gate_sound_atten=false MUST run 100% 30 Hz (0 skips)!"
        # Opt-in gate_sound_atten=1 via cfg enables decimation, gate_sound_atten=0 disables cleanly:
        lib.acnh_perf_apply_cfg_buf(b"gate_sound_atten=1\n")
        assert lib.mock_get_gate_sound_atten()
        pre_s = lib.mock_get_sound_calls()
        for _ in range(12):
            f_t += 1; lib.acnh_perf_on_frame_end(f_t, 950, 38_000_000)
            c.x[0] = snd_surf; c.x[1] = pos_surf; lib.acnh_perf_gate_sound_atten(ctypes.byref(c))
        assert lib.mock_get_sound_calls() - pre_s < 12, "46a opt-in gate_sound_atten=1 must decimate!"
        lib.acnh_perf_apply_cfg_buf(b"gate_sound_atten=0\n")
        assert not lib.mock_get_gate_sound_atten()

        # 46b (Fix 2): acnh_perf_gate_water_wave NEVER skips when camera is moving (even on dry_no_water!)
        #              and NEVER bypasses gate_water_wave == false on visible water!
        view0_t = 0x110000; wav_t = 0x111000
        mem[view0_t + 8] = 0; mem[view0_t + 0x401] = 0x00  # dry_no_water!
        f_t += 1; lib.acnh_perf_on_frame_end(f_t, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view0_t; lib.hle_perf_planar_refl_draw(ctypes.byref(c))
        c.x[0] = wav_t; lib.acnh_perf_gate_water_wave(ctypes.byref(c))  # prime
        # Stationary dry_no_water skips at cadence 8:
        pre_w = lib.mock_get_water_calls()
        for _ in range(8):
            f_t += 1; lib.acnh_perf_on_frame_end(f_t, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view0_t; lib.hle_perf_planar_refl_draw(ctypes.byref(c))
            c.x[0] = wav_t; lib.acnh_perf_gate_water_wave(ctypes.byref(c))
        assert lib.mock_get_water_calls() - pre_w == 1, "46b stationary dry_no_water must run 1/8!"
        # Moving camera (move_dist = 0.25 >= 0.05) on dry_no_water: MUST run 100% 30 Hz (0 skips)!
        pre_w = lib.mock_get_water_calls()
        cx_w = 0.0
        for _ in range(10):
            cx_w += 0.25
            f_t += 1; lib.acnh_perf_on_frame_end(f_t, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(cx_w, 20.0, 50.0, cx_w, 0.0, 0.0, 1,0,0,-cx_w, 0,1,0,0, 0,0,1,-50.0)
            c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view0_t; lib.hle_perf_planar_refl_draw(ctypes.byref(c))
            c.x[0] = wav_t; lib.acnh_perf_gate_water_wave(ctypes.byref(c))
        assert lib.mock_get_water_calls() - pre_w == 10, (
            f"46b moving camera on dry_no_water MUST run 10/10 (0 skips), got {lib.mock_get_water_calls() - pre_w}/10!"
        )
        # Opt-in gate_water_wave=1 on visible water while moving MUST ALSO run 100% 30 Hz!
        mem[view0_t + 0x401] = 0x20
        lib.acnh_perf_apply_cfg_buf(b"gate_water_wave=1\n")
        pre_w = lib.mock_get_water_calls()
        for _ in range(6):
            cx_w += 0.10
            f_t += 1; lib.acnh_perf_on_frame_end(f_t, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(cx_w, 20.0, 50.0, cx_w, 0.0, 0.0, 1,0,0,-cx_w, 0,1,0,0, 0,0,1,-50.0)
            c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view0_t; lib.hle_perf_planar_refl_draw(ctypes.byref(c))
            c.x[0] = wav_t; lib.acnh_perf_gate_water_wave(ctypes.byref(c))
        assert lib.mock_get_water_calls() - pre_w == 6, "46b moving camera on opt-in wet water MUST run 6/6!"
        lib.acnh_perf_apply_cfg_buf(b"gate_water_wave=0\n")
        # Re-settle camera stationary at (0, 20, 50) -> (0, 0, 0)
        for _ in range(4):
            f_t += 1; lib.acnh_perf_on_frame_end(f_t, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)

        # 46c (Fix 3): cloth_lod stays 1 at dist = 15.0u (> 10u, NEVER 2!) + acnh_perf_set_cloth_lod round-trip
        cl_t = 0x168000; mc_t = 0x169000; mdl_t = 0x16a000; act_t = 0x16b000; xf_t = 0x16b800
        ctypes.memset(mem_ptr + cl_t, 0, 0x4000)
        wr64(mem, mc_t + 0x48, act_t); wr64(mem, mc_t + 0x8a8, mdl_t); wr32(mem, mc_t + 0x8f8, 0x200)
        wr64(mem, act_t + 0x00, 0x040d58a0); wr32(mem, act_t + 0x15c, 6); wr64(mem, act_t + 0x68, xf_t)
        wrf32(mem, xf_t + 0x278, 15.0); wrf32(mem, xf_t + 0x284, 15.0)
        wrf32(mem, mdl_t + 0x238, 1.0); wrf32(mem, mdl_t + 0x24c, 1.0); wrf32(mem, mdl_t + 0x260, 1.0)
        wrf32(mem, mdl_t + 0x244, 15.0); wrf32(mem, mdl_t + 0x254, 0.0); wrf32(mem, mdl_t + 0x264, 0.0)
        lib.acnh_perf_set_phive_cloth_mc_hint(mc_t)
        c.x[0] = cl_t; c.x[1] = mdl_t; set_vf32(c, 0, 1.0/30.0)
        lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
        lib.acnh_perf_set_phive_cloth_mc_hint(0)
        assert lib.mock_get_pcloth_last_lod() == 1, (
            f"46c NPC cloth at dist=15u MUST stay cloth_lod==1 (not 2!), got {lib.mock_get_pcloth_last_lod()}"
        )
        # Round-trip acnh_perf_set_cloth_lod across all 3 cores + out-of-range clamp to core 0:
        for cid_t, val_t in ((0, 1), (1, 2), (2, 1)):
            lib.acnh_perf_set_cloth_lod(cid_t, val_t)
            assert lib.acnh_perf_get_cloth_lod(cid_t) == val_t, f"46c set/get_cloth_lod mismatch core {cid_t}"
        lib.acnh_perf_set_cloth_lod(99, 0)  # clamps to core 0
        assert lib.acnh_perf_get_cloth_lod(0) == 0, "46c out-of-range core_idx must clamp to core 0!"
        lib.acnh_perf_set_cloth_lod(1, 0)
        lib.acnh_perf_set_cloth_lod(2, 0)

        # 46d (Fix 4 — Wave T A1): g_heap_destroy_epoch bump MUST NOT wipe perf_combined_scene_epoch() or
        #                          last_shadow_heap_epoch / WorldAoMap / msync_cache, while g_scene_destroy_epoch bump MUST!
        ep_before = lib.acnh_perf_get_scene_epoch()
        # Prime DepthShadow draw + opt-in clean_off skip check on 0x02aa1380 (last_shadow_heap_epoch!)
        lib.acnh_perf_apply_cfg_buf(b"depth_shadow_off=1\n")
        ds_t = 0x90000; casc_t = 0x92000; view_shd_t = 0x93000; proj_shd_t = 0x93100
        wr32(mem, ds_t + 0x238, 1); wr32(mem, ds_t + 0x370, 1); wr64(mem, ds_t + 0x378, casc_t)
        wrf32(mem, casc_t + 0x320, 1.0); wrf32(mem, view_shd_t + 0, 1.0); wrf32(mem, proj_shd_t + 0, 1.0)
        f_t += 1; lib.acnh_perf_on_frame_end(f_t, 950, 38_000_000)
        c.x[0] = ds_t; c.x[1] = 0x94000; c.x[30] = 0x02b264e8
        lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
        # Verify DepthShadow::calc skips under clean_off on same epoch:
        pre_sc = lib.mock_get_shdcalc_calls()
        f_t += 1; lib.acnh_perf_on_frame_end(f_t, 950, 38_000_000)
        c.x[0] = ds_t; c.x[1] = view_shd_t; c.x[2] = proj_shd_t
        lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
        assert lib.mock_get_shdcalc_calls() == pre_sc, "46d clean_off DepthShadow::calc should skip before epoch bump!"
        # Prime WorldAoMap (last_worldao_heap_epoch!)
        wao_t = 0x95000; wpos_t = 0x95800
        wrf32(mem, wpos_t + 0, 10.0); wrf32(mem, wpos_t + 8, 10.0)
        c.x[0] = wao_t; c.x[1] = wpos_t; lib.hle_perf_worldao_set_center(ctypes.byref(c))
        c.x[0] = wao_t; lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        # Bump g_heap_destroy_epoch (transient small actor ExpHeap destroy!) -> MUST NOT wipe scene epoch, shadow, or WorldAoMap!
        lib.mock_bump_heap_destroy_epoch()
        assert lib.acnh_perf_get_scene_epoch() == ep_before, (
            "46d Wave T A1: g_heap_destroy_epoch bump MUST NOT wipe perf_combined_scene_epoch()!"
        )
        f_t += 1; lib.acnh_perf_on_frame_end(f_t, 950, 38_000_000)
        pre_sc = lib.mock_get_shdcalc_calls()
        c.x[0] = ds_t; c.x[1] = view_shd_t; c.x[2] = proj_shd_t
        lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
        assert lib.mock_get_shdcalc_calls() == pre_sc, (
            "46d Wave T A1: g_heap_destroy_epoch bump MUST NOT invalidate last_shadow_heap_epoch!"
        )
        pre_wao = lib.mock_get_wao_draw_calls()
        c.x[0] = wao_t; c.x[1] = wpos_t; lib.hle_perf_worldao_set_center(ctypes.byref(c))
        c.x[0] = wao_t; lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        assert lib.mock_get_wao_draw_calls() == pre_wao, (
            "46d Wave T A1: g_heap_destroy_epoch bump MUST NOT invalidate WorldAoMap cache!"
        )
        # Now bump g_scene_destroy_epoch (true scene teardown!) -> MUST invalidate scene epoch, shadow, and WorldAoMap!
        lib.mock_bump_scene_destroy_epoch()
        assert lib.acnh_perf_get_scene_epoch() != ep_before, (
            "46d Wave T A1: g_scene_destroy_epoch bump MUST advance perf_combined_scene_epoch()!"
        )
        f_t += 1; lib.acnh_perf_on_frame_end(f_t, 950, 38_000_000)
        pre_sc = lib.mock_get_shdcalc_calls()
        c.x[0] = ds_t; c.x[1] = view_shd_t; c.x[2] = proj_shd_t
        lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
        assert lib.mock_get_shdcalc_calls() == pre_sc + 1, (
            "46d Wave T A1: g_scene_destroy_epoch bump MUST invalidate last_shadow_heap_epoch!"
        )
        pre_wao = lib.mock_get_wao_draw_calls()
        c.x[0] = wao_t; c.x[1] = wpos_t; lib.hle_perf_worldao_set_center(ctypes.byref(c))
        c.x[0] = wao_t; lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        assert lib.mock_get_wao_draw_calls() == pre_wao + 1, (
            "46d Wave T A1: g_scene_destroy_epoch bump MUST invalidate WorldAoMap cache!"
        )

        # Also verify msync_cache survives g_heap_destroy_epoch bump and invalidates on g_scene_destroy_epoch bump!
        xf_vt46 = 0x130000; mc46 = 0x131000; xf46 = 0x132000; mdl46 = 0x133000
        wr64(mem, xf_vt46 + 0x188, 0x0102e580); wr64(mem, xf_vt46 + 0x190, 0x010262f0)
        wr64(mem, mc46 + 0x8a8, mdl46); wr32(mem, mc46 + 0x8b0, 0); wr32(mem, mc46 + 0x8f8, 0x202)
        wr64(mem, xf46 + 0x00, xf_vt46)
        wrf32(mem, xf46 + 0x278, 10.0); wrf32(mem, xf46 + 0x2a0, 1.0); wrf32(mem, xf46 + 0x2a4, 1.0); wrf32(mem, xf46 + 0x2a8, 1.0)
        wrf32(mem, mdl46 + 0x244, 10.0); wrf32(mem, mdl46 + 0x268, 1.0); wrf32(mem, mdl46 + 0x26c, 1.0); wrf32(mem, mdl46 + 0x270, 1.0)
        # Warm msync_cache for 9 frames -> 10th frame takes Tier-1 static skip!
        for _ in range(9):
            f_t += 1; lib.acnh_perf_on_frame_end(f_t, 950, 38_000_000)
            c.x[0] = mc46; c.x[1] = xf46; lib.hle_perf_model_sync_transform(ctypes.byref(c))
            mem[mdl46 + 0x280] = 0
        f_t += 1; lib.acnh_perf_on_frame_end(f_t, 950, 38_000_000)
        pre_ms = lib.mock_get_msync_calls()
        c.x[0] = mc46; c.x[1] = xf46; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_msync_calls() == pre_ms, "46d msync_cache should Tier-1 skip after 9f warmup!"
        # Bump g_heap_destroy_epoch -> msync_cache MUST stay warm (0 miss)!
        lib.mock_bump_heap_destroy_epoch()
        f_t += 1; lib.acnh_perf_on_frame_end(f_t, 950, 38_000_000)
        pre_ms = lib.mock_get_msync_calls()
        c.x[0] = mc46; c.x[1] = xf46; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_msync_calls() == pre_ms, "46d g_heap_destroy_epoch bump MUST NOT wipe msync_cache!"
        # Bump g_scene_destroy_epoch -> msync_cache MUST invalidate (forces fresh run)!
        lib.mock_bump_scene_destroy_epoch()
        f_t += 1; lib.acnh_perf_on_frame_end(f_t, 950, 38_000_000)
        pre_ms = lib.mock_get_msync_calls()
        c.x[0] = mc46; c.x[1] = xf46; lib.hle_perf_model_sync_transform(ctypes.byref(c))
        assert lib.mock_get_msync_calls() == pre_ms + 1, "46d g_scene_destroy_epoch bump MUST invalidate msync_cache!"

        # 46f (Fix 6 — Wave T B1): b1_midrange_decim config/rollback, <=12u 30 Hz, >12u 15 Hz checkerboard,
        #                          off-screen >8u 15 Hz / <=8u 30 Hz, hard shields, and ev=1 / cam-cut / interior OFF!
        assert lib.acnh_perf_b1_midrange_decim_enabled(), "46f B1 must be enabled on dense outdoor Island gov>=3 !ev !cam_cut!"
        # Rollback via b1_midrange_decim=0 and re-enable via b1_midrange_decim=1:
        lib.acnh_perf_apply_cfg_buf(b"b1_midrange_decim=0\n")
        assert not lib.mock_get_b1_midrange_decim()
        assert not lib.acnh_perf_b1_midrange_decim_enabled(), "46f b1_midrange_decim=0 rollback failed!"
        lib.acnh_perf_apply_cfg_buf(b"b1_midrange_decim=1\n")
        assert lib.mock_get_b1_midrange_decim() and lib.acnh_perf_b1_midrange_decim_enabled()
        # Rollback via q16_actor_trim=0 also disables B1:
        lib.acnh_perf_apply_cfg_buf(b"q16_actor_trim=0\n")
        assert not lib.acnh_perf_b1_midrange_decim_enabled(), "46f q16_actor_trim=0 must disable B1!"
        lib.acnh_perf_apply_cfg_buf(b"q16_actor_trim=1\n")
        assert lib.acnh_perf_b1_midrange_decim_enabled()

        def mk_b1_actor(va, pid, vt=0, state=1, flags=0, post1=0, mc_va=0, view_idx=0, edit_st=0):
            ctypes.memset(mem_ptr + va, 0, 0x320)
            wr64(mem, va + 0x00, vt)
            wr32(mem, va + 0x150, state)
            wr32(mem, va + 0x15c, pid)
            wr32(mem, va + 0x248, flags)
            mem[va + 0x260] = post1
            wr64(mem, va + 0x60, mc_va)
            if mc_va:
                ctypes.memset(mem_ptr + mc_va, 0, 0x900)
                wr32(mem, mc_va + 0x8b0, view_idx)
            if vt == 0x04073948:
                wr32(mem, va + 0x8e8, edit_st)

        b1_prop   = 0x120000; mk_b1_actor(b1_prop,   pid=14)                          # FieldActor
        b1_npc    = 0x120400; mk_b1_actor(b1_npc,    pid=5,  vt=0x040d58a0)           # Silent Villager
        b1_player = 0x120800; mk_b1_actor(b1_player, pid=1,  vt=0x040e3578)           # Player
        b1_pparts = 0x120c00; mk_b1_actor(b1_pparts, pid=116, vt=0x040e6920)          # PlayerPartsTops
        b1_tool   = 0x121000; mk_b1_actor(b1_tool,   pid=157)                         # HumanTool
        b1_insect = 0x121400; mk_b1_actor(b1_insect, pid=84)                          # InsectFieldActor
        b1_fish   = 0x121800; mk_b1_actor(b1_fish,   pid=135)                         # FishFieldActor
        b1_ui     = 0x121c00; mk_b1_actor(b1_ui,     pid=44)                          # EventFlow/UI
        b1_uiview = 0x122000; mk_b1_actor(b1_uiview, pid=14, mc_va=0x124000, view_idx=1)  # UI preview view!=0
        b1_put_ok = 0x125000; mk_b1_actor(b1_put_ok, pid=10, vt=0x04073948, edit_st=0)    # Idle PutItem
        b1_put_ed = 0x126000; mk_b1_actor(b1_put_ed, pid=10, vt=0x04073948, edit_st=2)    # Active edited PutItem

        sk_close12 = sk_mid15 = sk_npc15 = sk_off9 = sk_off7 = sk_put_ok = 0
        mid_pattern = []
        for _ in range(10):
            f_t += 1; lib.acnh_perf_on_frame_end(f_t, 950, 38_000_000)
            # <= 12.0u on-screen (both real 0x200 and synthetic 0x10 flags) -> MUST ALWAYS run 30 Hz!
            if lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, b1_prop, 0x200, 12.0, 0.0): sk_close12 += 1
            if lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, b1_prop, 0x10,  11.9, 0.0): sk_close12 += 1
            # > 12.0u on-screen -> exact 15 Hz alternating checkerboard!
            s_mid = lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, b1_prop, 0x200, 15.0, 0.0)
            mid_pattern.append(bool(s_mid))
            if s_mid: sk_mid15 += 1
            if lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, b1_npc,    0x200, 15.0, 0.0): sk_npc15 += 1
            if lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, b1_put_ok, 0x200, 15.0, 0.0): sk_put_ok += 1
            # Off-screen (mc_flags=0): > 8.0u (9.0u) -> 15 Hz; <= 8.0u (7.5u) -> 30 Hz!
            if lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, b1_prop, 0x0,   9.0,  0.0): sk_off9 += 1
            if lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, b1_prop, 0x0,   7.5,  0.0): sk_off7 += 1
            # Hard shields MUST NEVER skip even at 25.0u off-screen!
            for sh_va in (b1_player, b1_pparts, b1_tool, b1_insect, b1_fish, b1_ui, b1_uiview, b1_put_ed, 0):
                assert not lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, sh_va, 0x0, 25.0, 0.0), (
                    f"46f B1 skipped shielded actor {hex(sh_va)}!"
                )
        assert sk_close12 == 0, f"46f B1 <=12u MUST stay 30 Hz (0 skips), got {sk_close12}"
        assert sk_mid15 == 5 and all(mid_pattern[i] != mid_pattern[i + 1] for i in range(9)), (
            f"46f B1 >12u MUST alternate 15 Hz (5/10), got {sk_mid15} pattern={mid_pattern}"
        )
        assert sk_npc15 == 5, f"46f B1 silent NPC >12u expected 5/10, got {sk_npc15}"
        assert sk_put_ok == 5, f"46f B1 idle PutItem >12u expected 5/10, got {sk_put_ok}"
        assert sk_off9 == 5, f"46f B1 off-screen >8u (9u) expected 5/10, got {sk_off9}"
        assert sk_off7 == 0, f"46f B1 off-screen <=8u (7.5u) MUST stay 30 Hz (0 skips), got {sk_off7}"
        # EventFlow cutscene (ev==1) -> MUST disable B1 immediately (0 skips)!
        efm_slot_t = 0x81000; efm_obj_t = 0x82000
        wr64(mem, 0x0000f018, efm_slot_t); wr64(mem, efm_slot_t, efm_obj_t); wr64(mem, efm_obj_t + 0x1da0, 1)
        for _ in range(4):
            f_t += 1; lib.acnh_perf_on_frame_end(f_t, 950, 38_000_000)
            assert not lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, b1_prop, 0x200, 20.0, 0.0), (
                "46f B1 MUST stay 30 Hz during EventFlow cutscene!"
            )
            assert not lib.acnh_perf_b1_midrange_decim_enabled(), "46f B1 enabled must be False in ev=1!"
        wr64(mem, efm_obj_t + 0x1da0, 0)
        # Refresh cached ev=0 via live check:
        lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, b1_prop, 0x200, 0.0, 0.0)
        assert lib.acnh_perf_b1_midrange_decim_enabled()
        # Camera cut cooldown -> MUST disable B1 immediately (0 skips)!
        f_t += 1; lib.acnh_perf_on_frame_end(f_t, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(30.0, 20.0, 50.0, 30.0, 0.0, 0.0, 1,0,0,-30.0, 0,1,0,0, 0,0,1,-50.0)
        assert not lib.acnh_perf_b1_midrange_decim_enabled(), "46f B1 MUST be OFF during camera cut cooldown!"
        assert not lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, b1_prop, 0x0, 55.0, 0.0), (
            "46f B1 MUST stay 30 Hz during camera cut!"
        )
        # Clear camera cut and verify B1 XLinkComponent::calcPhase3 mid-range 15u extension + rollback:
        for _ in range(3):
            f_t += 1; lib.acnh_perf_on_frame_end(f_t, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(30.0, 20.0, 50.0, 30.0, 0.0, 0.0, 1,0,0,-30.0, 0,1,0,0, 0,0,1,-50.0)
        comp_mid = 0x138000; act_cmid = 0x138400; xf_cmid = 0x138800
        wr64(mem, comp_mid + 0x48, act_cmid)
        wr32(mem, act_cmid + 0x150, 1); wr32(mem, act_cmid + 0x15c, 9); wr64(mem, act_cmid + 0x68, xf_cmid)
        wrf32(mem, xf_cmid + 0x278, 45.0)  # dist=15u from cam.at=(30,0,0) -> >12u, <28u!
        lib.mock_enable_actor_stagger(False)  # isolate comp_vtable
        for _ in range(9):  # 8-frame actor_age warmup
            f_t += 1; lib.acnh_perf_on_frame_end(f_t, 950, 38_000_000)
            lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_mid, 0x010716b0, 3)
        xl_b1_on = 0
        for _ in range(10):
            f_t += 1; lib.acnh_perf_on_frame_end(f_t, 950, 38_000_000)
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_mid, 0x010716b0, 3):
                xl_b1_on += 1
        assert xl_b1_on == 5, f"46f B1 XLink P3 at 15u expected 5/10 skips (15 Hz), got {xl_b1_on}"
        lib.acnh_perf_apply_cfg_buf(b"b1_midrange_decim=0\n")
        xl_b1_off = 0
        for _ in range(10):
            f_t += 1; lib.acnh_perf_on_frame_end(f_t, 950, 38_000_000)
            if lib.acnh_perf_should_skip_component(ctypes.byref(c), comp_mid, 0x010716b0, 3):
                xl_b1_off += 1
        assert xl_b1_off == 0, f"46f B1 rollback (b1_midrange_decim=0) XLink P3 at 15u MUST get 0 skips, got {xl_b1_off}"
        lib.acnh_perf_apply_cfg_buf(b"b1_midrange_decim=1\n")
        # Interior scene (draws=100 for 25f) -> MUST disable B1 completely (0 skips)!
        for _ in range(25):
            f_t += 1; lib.acnh_perf_on_frame_end(f_t, 100, 25_000_000)
        assert not lib.acnh_perf_b1_midrange_decim_enabled(), "46f B1 MUST be OFF in interiors!"
        for _ in range(4):
            f_t += 1; lib.acnh_perf_on_frame_end(f_t, 100, 25_000_000)
            assert not lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, b1_prop, 0x0, 25.0, 0.0), (
                "46f B1 MUST stay 30 Hz in interiors!"
            )
        print("[PASS] Test 46: Wave T pack (gate_sound_atten=false, water_wave cam_moving + gate_water_wave=false guard, cloth_lod=1 @ 15u + set_cloth_lod, A1 g_scene_destroy_epoch vs g_heap_destroy_epoch, B1 b1_midrange_decim 12u/8u/shields/ev/interior/rollback)")

        # ---- Test 47: Wave T2 Native 30 Hz Foreground NPC Animations (Option 2: 30 Hz Anim + 15 Hz Invisible Cosmetics) ----
        #   47a. Plaza 5-NPC dialogue (ev=1): all 5 visible <=55u at 30 Hz (Mode-A + AS), flat-ground cosmetics 15 Hz,
        #        speaker/turning/reacting/jumping/stairs/Player shields 30 Hz, offscreen >20u 6 Hz, distant 65u 15 Hz / 85u 10 Hz!
        #   47b. Free-roam <=6 visible NPCs (ev=0): all 6 <=55u (stationary & walking) at 30 Hz + cosmetics 15 Hz,
        #        >55u on-screen 15 Hz, >80u stationary 10 Hz, off-screen 6-15 Hz unchanged, DepthShadow clean-off 0x400 offscreen!
        #   47c. Crowd >=7 visible NPCs (ev=0): <=25u at 30 Hz, 25..55u at 15 Hz (with conserved 2*dt AS), >55u stationary 10 Hz;
        #        ev=1 overrides crowd to 30 Hz; moving 2 NPCs off-screen or 2-frame expiry drops vis_cnt<=6 -> instant 30 Hz recovery!
        #   47d. fg_npc_30hz=0 rollback restores exact Wave Q17 legacy cadence & fg_npc_30hz=1 restores Wave T2!
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        assert lib.mock_get_fg_npc_30hz(), "47 fg_npc_30hz must default True!"
        lib.acnh_perf_apply_cfg_buf(b"cpu_governor=1\n")
        f_t2 = 1
        for _ in range(45):
            f_t2 += 1
            lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0,
                                             1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        assert lib.acnh_perf_dense_island_active()
        assert lib.acnh_perf_get_cpu_gov_level() == 3

        efm_slot_t2 = 0x81000; efm_obj_t2 = 0x82000
        wr64(mem, 0x0000f018, efm_slot_t2); wr64(mem, efm_slot_t2, efm_obj_t2)

        def mk_t2_npc(idx, px, pz, walking=False, flat=True, ev_bystander=False):
            # Stride 0x16000 per NPC starting at 0x090000 (13 NPCs -> 0x1ae000 < 0x200000 test RAM)
            base  = 0x090000 + idx * 0x16000
            act   = base + 0x0000   # size >= 0x318
            xf    = base + 0x0400   # size >= 0x2d0
            nst   = base + 0x0800   # size >= 0x298
            react = base + 0x0b00   # size >= 0x00c
            xl    = base + 0x0c00   # size >= 0x348
            mdl   = base + 0x1000   # size >= 0x268
            mc    = base + 0x1400   # size >= 0x46c0
            pa0   = base + 0x5c00   # size >= 0x4fec
            nact  = base + 0xac00   # size >= 0xab50 (ends @ +0x15750 < 0x16000)
            ctypes.memset(mem_ptr + base, 0, 0x16000)
            wr64(mem, act + 0x00,  0x040d58a0)
            wr64(mem, act + 0x60,  mc)
            wr64(mem, act + 0x68,  xf)
            wr64(mem, act + 0x80,  xl)
            wr64(mem, act + 0xa0,  pa0)
            wr64(mem, act + 0x2f8, nact)
            wr64(mem, act + 0x300, nst)
            wr64(mem, act + 0x310, react)
            wr32(mem, act + 0x150, 1)
            wr32(mem, act + 0x15c, 6)
            wr64(mem, mc + 0x48,   act)
            wr64(mem, mc + 0x8a8,  mdl)
            wr32(mem, mc + 0x8f8,  0x200)
            wrf32(mem, xf + 0x278, px); wrf32(mem, xf + 0x27c, 0.0); wrf32(mem, xf + 0x280, pz)
            wrf32(mem, xf + 0x284, px); wrf32(mem, xf + 0x288, 0.0); wrf32(mem, xf + 0x28c, pz)
            wrf32(mem, xf + 0x290, 0.35 if walking else 0.0)
            wrf32(mem, mdl + 0x244, px); wrf32(mem, mdl + 0x254, 0.0); wrf32(mem, mdl + 0x264, pz)
            mem[pa0 + 0x178] = 1 if flat else 0
            wrf32(mem, pa0 + 0x4fe4, 1.0 if flat else 0.85)
            if ev_bystander:
                wr32(mem, nst + 0x294, 4)          # EventFlow prio 4
                wr32(mem, mc + 0xdc0,  2)          # EventFlow AS slot 1
                wr32(mem, nact + 0x7768, 4)
                wr32(mem, nact + 0x7c10 + 0x18, 4) # cTalkHold (silent listening bystander!)
                mem[nact + 0x7768 + 0x33da] = 0x20 # Active talk flag on bystander
            return {
                "act": act, "xf": xf, "mc": mc, "pa0": pa0,
                "nact": nact, "nst": nst, "react": react, "xl": xl, "mdl": mdl,
            }

        dt_t2 = ctypes.c_float(0.0)

        # --- 47a: Plaza 5-NPC dialogue (ev=1) ---
        wr64(mem, efm_obj_t2 + 0x1da0, 1)  # ev = 1 (Plaza dialogue!)
        plaza_npcs = [
            mk_t2_npc(0,  20.0,  0.0, walking=False, flat=True, ev_bystander=True),  # Tom Nook @ 20u
            mk_t2_npc(1, -25.0,  0.0, walking=False, flat=True, ev_bystander=True),  # Timmy    @ 25u
            mk_t2_npc(2,   0.0, -30.0, walking=False, flat=True, ev_bystander=True), # Tommy    @ 30u
            mk_t2_npc(3,  30.0, -26.0, walking=False, flat=True, ev_bystander=True), # Cherry   @ ~39.7u
            mk_t2_npc(4, -30.0, -40.0, walking=False, flat=True, ev_bystander=True), # Sprocket @ 50u
        ]
        # Off-screen NPC behind camera (z=+75 -> nz=-25, dist=75u > 20u) + distant on-screen NPCs at 65u and 85u
        npc_off_ev   = mk_t2_npc(5, 0.0,  75.0, walking=False, flat=True, ev_bystander=True)
        npc_far65_ev = mk_t2_npc(6, 0.0, -65.0, walking=False, flat=True, ev_bystander=True)
        npc_far85_ev = mk_t2_npc(7, 0.0, -85.0, walking=False, flat=True, ev_bystander=True)
        # Settle stationary streaks (>= 2f)
        for _ in range(3):
            f_t2 += 1; lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
            for n in plaza_npcs:
                lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, n["act"], 0x200, False)
            lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, npc_off_ev["act"],   0x0,   False)
            lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, npc_far65_ev["act"], 0x200, False)
            lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, npc_far85_ev["act"], 0x200, False)

        # Measure 12 frames for the 5 visible Plaza NPCs + distant 65u/85u NPCs
        ma_sk_plaza  = [0] * 5
        as_sk_plaza  = [0] * 5
        cos_sk_plaza = [0] * 5
        sk_far65_ev = sk_far85_ev = 0
        for _ in range(12):
            f_t2 += 1; lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
            for i, n in enumerate(plaza_npcs):
                ma_sk_plaza[i]  += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, n["act"], 0x200, False))
                as_sk_plaza[i]  += int(lib.acnh_perf_villager_as_conserved_dt(mem_ptr, n["act"], 0x200, 1.0/30.0, ctypes.byref(dt_t2)))
                assert math.isclose(dt_t2.value, 1.0/30.0, rel_tol=1e-5)
                cos_sk_plaza[i] += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, n["act"], 0x200, True))
            sk_far65_ev += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, npc_far65_ev["act"], 0x200, False))
            sk_far85_ev += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, npc_far85_ev["act"], 0x200, False))
        for i in range(5):
            assert ma_sk_plaza[i] == 0 and as_sk_plaza[i] == 0, (
                f"47a Plaza NPC #{i} MUST run native 30 Hz (got ma={ma_sk_plaza[i]} as={as_sk_plaza[i]})"
            )
            assert cos_sk_plaza[i] == 6, (
                f"47a Plaza NPC #{i} flat-ground invisible cosmetics expected 15 Hz (6/12), got {cos_sk_plaza[i]}"
            )
        assert sk_far65_ev == 6, f"47a ev=1 on-screen 65u expected 15 Hz (6/12), got {sk_far65_ev}"
        assert sk_far85_ev == 8, f"47a ev=1 on-screen 85u (>80u) expected 10 Hz (8/12), got {sk_far85_ev}"

        # Off-screen NPC behind camera (>20u) in same Plaza dialogue -> 6 Hz (12/15 Mode-A + 12/15 conserved 5*dt AS)!
        for _ in range(6):
            f_t2 += 1; lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
            if not lib.acnh_perf_villager_as_conserved_dt(mem_ptr, npc_off_ev["act"], 0x0, 1.0/30.0, ctypes.byref(dt_t2)):
                break
        sk_off_ev_ma = sk_off_ev_as = 0; dt_off_ev_sum = 0.0
        for _ in range(15):
            f_t2 += 1; lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
            sk_off_ev_ma += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, npc_off_ev["act"], 0x0, False))
            if lib.acnh_perf_villager_as_conserved_dt(mem_ptr, npc_off_ev["act"], 0x0, 1.0/30.0, ctypes.byref(dt_t2)):
                sk_off_ev_as += 1
            else:
                dt_off_ev_sum += dt_t2.value
        assert sk_off_ev_ma == 12 and sk_off_ev_as == 12 and math.isclose(dt_off_ev_sum, 15.0/30.0, rel_tol=1e-4), (
            f"47a Plaza offscreen >20u expected 6 Hz (12/15) + conserved 5*dt, got ma={sk_off_ev_ma} as={sk_off_ev_as} sum={dt_off_ev_sum}"
        )

        # Active speaker / turning / reacting / jumping / stair-climbing / Player shields -> 0 cosmetic skips (100% 30 Hz)!
        sh = plaza_npcs[0]
        t2_shields = [
            ("TalkMouth+24", lambda: wr32(mem, sh["mc"] + 0xb9c, 1),          lambda: wr32(mem, sh["mc"] + 0xb9c, 0)),
            ("TalkMouth+28", lambda: wr32(mem, sh["mc"] + 0xba0, 1),          lambda: wr32(mem, sh["mc"] + 0xba0, 0)),
            ("AS_slot7",     lambda: wr32(mem, sh["mc"] + 0xdc0, 0x82),       lambda: wr32(mem, sh["mc"] + 0xdc0, 2)),
            ("XLink_speech", lambda: mem.__setitem__(sh["xl"] + 0x2e0, 1),    lambda: mem.__setitem__(sh["xl"] + 0x2e0, 0)),
            ("cTalkTurn",    lambda: wr32(mem, sh["nact"] + 0x7c10 + 0x18, 3), lambda: wr32(mem, sh["nact"] + 0x7c10 + 0x18, 4)),
            ("SubMode_cTurn",
                lambda: (mem.__setitem__(sh["nact"] + 0x7c10 + 0xb5, 1), wr32(mem, sh["nact"] + 0x7c10 + 0x60, 2)),
                lambda: (mem.__setitem__(sh["nact"] + 0x7c10 + 0xb5, 0), wr32(mem, sh["nact"] + 0x7c10 + 0x60, 0))),
            ("react+8",      lambda: wr32(mem, sh["react"] + 8, 1),           lambda: wr32(mem, sh["react"] + 8, 0)),
            ("jumping",      lambda: mem.__setitem__(sh["pa0"] + 0x178, 0),   lambda: mem.__setitem__(sh["pa0"] + 0x178, 1)),
            ("stairs_slope", lambda: wrf32(mem, sh["pa0"] + 0x4fe4, 0.85),    lambda: wrf32(mem, sh["pa0"] + 0x4fe4, 1.0)),
            ("Player_pid1",  lambda: wr32(mem, sh["act"] + 0x15c, 1),         lambda: wr32(mem, sh["act"] + 0x15c, 6)),
        ]
        for label, arm, disarm in t2_shields:
            arm()
            for _ in range(4):
                f_t2 += 1; lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
                assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, sh["act"], 0x200, False), f"47a shield {label} failed (anim)!"
                assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, sh["act"], 0x200, True),  f"47a shield {label} failed (cosmetic)!"
            disarm()

        # --- 47b: Free-roam <= 6 visible NPCs (ev=0) ---
        wr64(mem, efm_obj_t2 + 0x1da0, 0)  # ev = 0 (free-roam)
        lib.acnh_perf_notify_scene_change()
        for _ in range(45):
            f_t2 += 1; lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0,
                                             1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        assert lib.acnh_perf_get_cpu_gov_level() == 3

        free_npcs = [
            mk_t2_npc(0,  10.0,  0.0, walking=False, flat=True),   # 10u stationary
            mk_t2_npc(1, -20.0,  0.0, walking=True,  flat=True),   # 20u walking
            mk_t2_npc(2,   0.0, -30.0, walking=False, flat=True),  # 30u stationary
            mk_t2_npc(3,  24.0, -32.0, walking=True,  flat=True),  # 40u walking
            mk_t2_npc(4, -30.0, -40.0, walking=False, flat=True),  # 50u stationary
            mk_t2_npc(5,   0.0, -55.0, walking=True,  flat=True),  # exact 55.0u walking
        ]
        npc_dist60_s = mk_t2_npc(6,  0.0, -60.0, walking=False, flat=True)  # 60u (>55, <=80) stationary
        npc_dist60_w = mk_t2_npc(7,  0.0, -60.0, walking=True,  flat=True)  # 60u (>55) walking
        npc_dist85_s = mk_t2_npc(8,  0.0, -85.0, walking=False, flat=True)  # 85u (>80) stationary
        npc_off25_s  = mk_t2_npc(9,  0.0, -25.0, walking=False, flat=True)  # offscreen 25u (>20u) stationary
        npc_off285_w = mk_t2_npc(10, 0.0, -28.5, walking=True,  flat=True)  # offscreen 28.5u (>28u) walking
        npc_off15_w  = mk_t2_npc(11, 0.0, -15.0, walking=True,  flat=True)  # closer offscreen 15u walking
        npc_bcam65_w = mk_t2_npc(12, 0.0,  65.0, walking=True,  flat=True)  # behind-cam z=+65 (nz=-15) walking

        for _ in range(3):
            f_t2 += 1; lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
            for n in free_npcs:
                lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, n["act"], 0x200, False)

        free_ma = [0] * 6; free_as = [0] * 6; free_cos = [0] * 6
        sk_60s = sk_60w = sk_85s = sk_15w = 0
        for _ in range(12):
            f_t2 += 1; lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
            for i, n in enumerate(free_npcs):
                free_ma[i]  += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, n["act"], 0x200, False))
                free_as[i]  += int(lib.acnh_perf_villager_as_conserved_dt(mem_ptr, n["act"], 0x200, 1.0/30.0, ctypes.byref(dt_t2)))
                free_cos[i] += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, n["act"], 0x200, True))
            sk_60s += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, npc_dist60_s["act"], 0x200, False))
            sk_60w += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, npc_dist60_w["act"], 0x200, False))
            sk_85s += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, npc_dist85_s["act"], 0x200, False))
            sk_15w += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, npc_off15_w["act"],  0x0,   False))
        for i in range(6):
            assert free_ma[i] == 0 and free_as[i] == 0, (
                f"47b Free-roam <=6 NPC #{i} (<=55u) MUST run 30 Hz (got ma={free_ma[i]} as={free_as[i]})"
            )
            assert free_cos[i] == 6, (
                f"47b Free-roam <=6 NPC #{i} flat-ground cosmetics expected 15 Hz (6/12), got {free_cos[i]}"
            )
        assert sk_60s == 6, f"47b on-screen 60u stationary expected 15 Hz (6/12), got {sk_60s}"
        assert sk_60w == 6, f"47b on-screen 60u walking expected 15 Hz (6/12), got {sk_60w}"
        assert sk_85s == 8, f"47b on-screen 85u (>80u) stationary expected 10 Hz (8/12), got {sk_85s}"
        assert sk_15w == 6, f"47b closer off-screen 15u walking expected 15 Hz (6/12), got {sk_15w}"

        # Off-screen 6 Hz checks (15 frames = 3x5)
        sk_o25s = sk_o285w = sk_bc65w = 0
        for _ in range(15):
            f_t2 += 1; lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
            sk_o25s  += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, npc_off25_s["act"],  0x0,   False))
            sk_o285w += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, npc_off285_w["act"], 0x0,   False))
            sk_bc65w += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, npc_bcam65_w["act"], 0x200, False))
        assert sk_o25s  == 12, f"47b off-screen 25u stationary expected 6 Hz (12/15), got {sk_o25s}"
        assert sk_o285w == 12, f"47b off-screen 28.5u walking expected 6 Hz (12/15), got {sk_o285w}"
        assert sk_bc65w == 12, f"47b behind-cam 65u walking expected 6 Hz (12/15), got {sk_bc65w}"

        # DepthShadow clean-off (opt-in via depth_shadow_off=1) -> shadow-only mc_flags=0x400 treated as off-screen!
        lib.acnh_perf_apply_cfg_buf(b"depth_shadow_off=1\n")
        ds_t2 = 0x12000
        ctypes.memset(mem_ptr + ds_t2, 0, 0x600)
        c_t2 = make_cpu(); c_t2.x[0] = ds_t2; c_t2.x[30] = 0x02b264e8
        lib.acnh_perf_gate_depth_shadow(ctypes.byref(c_t2))
        assert lib.acnh_perf_depth_shadow_clean_off_active()
        sk_shd400 = 0
        for _ in range(15):
            f_t2 += 1; lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
            sk_shd400 += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, npc_off25_s["act"], 0x400, False))
        assert sk_shd400 == 12, f"47b clean-off 0x400 shadow-only 25u expected off-screen 6 Hz (12/15), got {sk_shd400}"

        # --- 47c: Crowd >= 7 visible NPCs (ev=0) ---
        lib.acnh_perf_notify_scene_change()
        for _ in range(45):
            f_t2 += 1; lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0,
                                             1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        assert lib.acnh_perf_get_cpu_gov_level() == 3

        crowd_npcs = [
            mk_t2_npc(0,  15.0,  0.0, walking=False, flat=True),  # 15u <=25u stationary -> 30 Hz
            mk_t2_npc(1, -20.0,  0.0, walking=True,  flat=True),  # 20u <=25u walking    -> 30 Hz
            mk_t2_npc(2,   0.0, -25.0, walking=False, flat=True), # 25u <=25u stationary -> 30 Hz
            mk_t2_npc(3,  30.0,  0.0, walking=False, flat=True),  # 30u 25..55 stationary -> 15 Hz
            mk_t2_npc(4, -35.0,  0.0, walking=True,  flat=True),  # 35u 25..55 walking    -> 15 Hz
            mk_t2_npc(5,  30.0, -34.0, walking=False, flat=True), # ~45.3u 25..55 stat    -> 15 Hz
            mk_t2_npc(6,   0.0, -55.0, walking=True,  flat=True), # 55u 25..55 walking    -> 15 Hz
        ]
        crowd_far60_s = mk_t2_npc(7, 0.0, -60.0, walking=False, flat=True) # >55u stationary in crowd -> 10 Hz
        crowd_far60_w = mk_t2_npc(8, 0.0, -60.0, walking=True,  flat=True) # >55u walking in crowd    -> 15 Hz

        # Warm up 1 frame so all 7 visible NPCs are registered in villager_vis (vis_cnt == 7 > 6)
        f_t2 += 1; lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
        for n in crowd_npcs:
            lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, n["act"], 0x200, False)
        # Align AS run frame for crowd_npcs[3] (30u stationary) before measuring conserved 2*dt
        for _ in range(2):
            f_t2 += 1; lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
            for n in crowd_npcs:
                lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, n["act"], 0x200, False)
            if not lib.acnh_perf_villager_as_conserved_dt(mem_ptr, crowd_npcs[3]["act"], 0x200, 1.0/30.0, ctypes.byref(dt_t2)):
                break

        crowd_sk = [0] * 7
        crowd_as3 = 0; crowd_dt3_sum = 0.0
        sk_cfar60_s = sk_cfar60_w = 0
        for _ in range(12):
            f_t2 += 1; lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
            for i, n in enumerate(crowd_npcs):
                crowd_sk[i] += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, n["act"], 0x200, False))
            if lib.acnh_perf_villager_as_conserved_dt(mem_ptr, crowd_npcs[3]["act"], 0x200, 1.0/30.0, ctypes.byref(dt_t2)):
                crowd_as3 += 1
            else:
                crowd_dt3_sum += dt_t2.value
            sk_cfar60_s += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, crowd_far60_s["act"], 0x200, False))
            sk_cfar60_w += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, crowd_far60_w["act"], 0x200, False))
        for i in (0, 1, 2):
            assert crowd_sk[i] == 0, f"47c crowd <=25u NPC #{i} MUST stay 30 Hz (0/12), got {crowd_sk[i]}"
        for i in (3, 4, 5, 6):
            assert crowd_sk[i] == 6, f"47c crowd 25..55u NPC #{i} expected 15 Hz (6/12), got {crowd_sk[i]}"
        assert crowd_as3 == 6 and math.isclose(crowd_dt3_sum, 12.0/30.0, rel_tol=1e-4), (
            f"47c crowd 30u AS conserved 2*dt FAIL: as={crowd_as3}/12 sum={crowd_dt3_sum}"
        )
        assert sk_cfar60_s == 8, f"47c crowd >55u (60u) stationary expected 10 Hz (8/12), got {sk_cfar60_s}"
        assert sk_cfar60_w == 6, f"47c crowd >55u (60u) walking expected 15 Hz (6/12), got {sk_cfar60_w}"

        # Even with 7 visible NPCs, ev=1 dialogue keeps ALL 7 (<=55u) at native 30 Hz!
        wr64(mem, efm_obj_t2 + 0x1da0, 1)
        for _ in range(4):
            f_t2 += 1; lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
            for i, n in enumerate(crowd_npcs):
                assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, n["act"], 0x200, False), (
                    f"47c ev=1 dialogue with 7 NPCs MUST keep NPC #{i} at 30 Hz!"
                )
        wr64(mem, efm_obj_t2 + 0x1da0, 0)

        # Moving 2 crowd NPCs off-screen immediately clears them from villager_vis (7 -> 5 <= 6) -> remaining 5 recover 30 Hz!
        f_t2 += 1; lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
        lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, crowd_npcs[5]["act"], 0x0, False)
        lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, crowd_npcs[6]["act"], 0x0, False)
        for _ in range(4):
            f_t2 += 1; lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
            for i in range(5):
                assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, crowd_npcs[i]["act"], 0x200, False), (
                    f"47c after 2 NPCs leave frustum (vis_cnt=5<=6), NPC #{i} MUST recover 30 Hz!"
                )

        # 2-frame staleness expiry: re-register all 7 on frame F, then update only 5 on F+2 -> vis_cnt drops to 5 -> 30 Hz!
        f_t2 += 1; lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
        for n in crowd_npcs:
            lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, n["act"], 0x200, False)
        f_t2 += 2; lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
        for _ in range(4):
            f_t2 += 1; lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
            for i in range(5):
                assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, crowd_npcs[i]["act"], 0x200, False), (
                    f"47c after 2-frame stale expiry (vis_cnt=5<=6), NPC #{i} MUST recover 30 Hz!"
                )

        # --- 47d: fg_npc_30hz=0 rollback restores exact Wave Q17 legacy cadence ---
        lib.acnh_perf_apply_cfg_buf(b"fg_npc_30hz=0\n")
        assert not lib.mock_get_fg_npc_30hz(), "47d fg_npc_30hz=0 config parse failed!"
        rb_stat15 = mk_t2_npc(0, 15.0, 0.0, walking=False, flat=True)
        rb_walk10 = mk_t2_npc(1,  0.0, -10.0, walking=True, flat=True)
        rb_ev_by  = mk_t2_npc(2,  3.0, 0.0, walking=False, flat=True, ev_bystander=True)
        # Settle stationary streaks
        for _ in range(3):
            f_t2 += 1; lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
            lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, rb_stat15["act"], 0x200, False)
        sk_rb_s15 = sk_rb_w10 = 0
        for _ in range(12):
            f_t2 += 1; lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
            sk_rb_s15 += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, rb_stat15["act"], 0x200, False))
            sk_rb_w10 += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, rb_walk10["act"], 0x200, False))
        assert sk_rb_s15 == 8, f"47d fg_npc_30hz=0 rollback 15u stationary expected legacy 10 Hz (8/12), got {sk_rb_s15}"
        assert sk_rb_w10 == 6, f"47d fg_npc_30hz=0 rollback 10u walking expected legacy 15 Hz (6/12), got {sk_rb_w10}"
        wr64(mem, efm_obj_t2 + 0x1da0, 1)
        for _ in range(3):
            f_t2 += 1; lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
            lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, rb_ev_by["act"], 0x200, False)
        sk_rb_ev = 0
        for _ in range(12):
            f_t2 += 1; lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
            sk_rb_ev += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, rb_ev_by["act"], 0x200, False))
        assert sk_rb_ev == 6, f"47d fg_npc_30hz=0 rollback ev=1 bystander expected legacy 15 Hz (6/12), got {sk_rb_ev}"
        # Re-enable fg_npc_30hz=1 -> all 3 immediately restore to 30 Hz!
        lib.acnh_perf_apply_cfg_buf(b"fg_npc_30hz=1\n")
        assert lib.mock_get_fg_npc_30hz(), "47d fg_npc_30hz=1 config parse failed!"
        for _ in range(6):
            f_t2 += 1; lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
            assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, rb_ev_by["act"], 0x200, False)
        wr64(mem, efm_obj_t2 + 0x1da0, 0)
        for _ in range(6):
            f_t2 += 1; lib.acnh_perf_on_frame_end(f_t2, 950, 38_000_000)
            assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, rb_stat15["act"], 0x200, False)
            assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, rb_walk10["act"], 0x200, False)
        print("[PASS] Test 47: Wave T2 fg_npc_30hz (Plaza 5-NPC dialogue 30Hz + 15Hz flat cosmetics + 6Hz offscreen + shields, free-roam <=6 <=55u 30Hz, crowd >=7 25u/25..55u/60u + recovery, fg_npc_30hz=0 rollback)")

        # ---- Test 48: Wave U Pack (Defect 1: PhiveCloth stationary_cadence zero pure-skip / do_root_reproject +
        #               q16_rigid_always priority; Defect 2: mc+0x46c0 & ELink+0x14a8 shields + ev==0 fg_npc_30hz=1
        #               strict Slot-1/prio/talk shields; Defect 3: NpcParts pid 126..130 <=55u shielded in B1!) ----
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        lib.mock_set_harness_core(1)
        lib.acnh_perf_apply_cfg_buf(b"cpu_governor=1\n")
        f_u = 0

        # --- 48a: PhiveCloth stationary_cadence uses do_root_reproject when can_reproject and runs Havok when !can_reproject (NEVER pure skip!) ---
        # Ramp to dense outdoor Island at gov == 2 (29.0 ms -> between 28.0 and 30.5 ms) so stationary_cadence is isolated!
        for _ in range(40):
            f_u += 1
            lib.acnh_perf_on_frame_end(f_u, 950, 29_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0,
                                             1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        assert lib.acnh_perf_dense_island_active()
        assert lib.acnh_perf_get_cpu_gov_level() == 2, f"48a expected gov==2 at 29ms, got {lib.acnh_perf_get_cpu_gov_level()}"

        big_mem_u = mmap.mmap(-1, 0x4300000)
        big_arr_u = None
        try:
            big_arr_u = (ctypes.c_uint8 * 0x4300000).from_buffer(big_mem_u)
            big_ptr_u = ctypes.addressof(big_arr_u)
            wr64(big_arr_u, 0x042d0670, 0x00100000)
            wr64(big_arr_u, 0x042d0660, 0x00100100); big_arr_u[0x00100100] = 0
            wr64(big_arr_u, 0x042d1740, 0x00100200)
            wr64(big_arr_u, 0x042d17b0, 0x00100300)
            for off_id in (0, 20, 40): wrf32(big_arr_u, 0x00100300 + off_id, 1.0)
            efm_slot_u = 0x00102000; efm_obj_u = 0x00102400
            wr64(big_arr_u, 0x0000f018, efm_slot_u); wr64(big_arr_u, efm_slot_u, efm_obj_u)
            wr64(big_arr_u, efm_obj_u + 0x1da0, 0)

            def setup_u_cloth(base, pid, avt, px, scale_val=1.0, blend_u=0x3f800000):
                cl = base; x22 = base + 0x100; skel = base + 0x200; arr_e = base + 0x300
                r_arr = base + 0x400; l1 = base + 0x500; l2 = base + 0x540; l3 = base + 0x580
                mc = base + 0x700; mdl = base + 0x1000; act = base + 0x1400; xf = base + 0x1800
                pmdl = base + 0x1c00
                wr32(big_arr_u, cl + 0x48, 1 << 17)
                wr32(big_arr_u, cl + 0x10, 1); wr32(big_arr_u, cl + 0x18, arr_e); wr32(big_arr_u, cl + 0x50, x22)
                wr32(big_arr_u, arr_e + 24, 1); wr32(big_arr_u, arr_e + 28, blend_u); wr32(big_arr_u, arr_e + 32, 6)
                wr32(big_arr_u, x22 + 8, 1); wr32(big_arr_u, x22 + 16, l1)
                wr32(big_arr_u, x22 + 24, 1); wr32(big_arr_u, x22 + 32, r_arr)
                wr32(big_arr_u, x22 + 40, skel); wr32(big_arr_u, skel + 56, base + 0x280)
                for off_r in (0, 20, 40): wrf32(big_arr_u, r_arr + off_r, 1.0)
                wr32(big_arr_u, r_arr + 48, 0); wr32(big_arr_u, r_arr + 52, 0)
                wr32(big_arr_u, l1 + 0, 1); wr32(big_arr_u, l1 + 8, l2)
                wr32(big_arr_u, l2 + 0, 1); wr32(big_arr_u, l2 + 8, l3)
                wr32(big_arr_u, l3 + 112, 0)
                wr64(big_arr_u, mc + 0x48, act); wr64(big_arr_u, mc + 0x8a8, mdl); wr32(big_arr_u, mc + 0x8f8, 0x202)
                wr64(big_arr_u, mc + 0xdc0, pmdl)
                wr64(big_arr_u, act + 0x00, avt); wr32(big_arr_u, act + 0x15c, pid); wr64(big_arr_u, act + 0x68, xf)
                wrf32(big_arr_u, xf + 0x278, px); wrf32(big_arr_u, xf + 0x284, px)
                for m_va in (mdl, pmdl):
                    wrf32(big_arr_u, m_va + 0x238, scale_val); wrf32(big_arr_u, m_va + 0x24c, scale_val); wrf32(big_arr_u, m_va + 0x260, scale_val)
                    wrf32(big_arr_u, m_va + 0x244, px); wrf32(big_arr_u, m_va + 0x264, 0.0)
                    for o in (0x268, 0x26c, 0x270): wrf32(big_arr_u, m_va + o, scale_val)
                    for o in (0x274, 0x278, 0x27c): wrf32(big_arr_u, m_va + o, 1.0)
                return cl, mc, mdl

            u_ok6   = setup_u_cloth(0x160000,   6, 0x040d58a0,  6.0, 1.0)               # <=8u unity -> stationary_cadence=2
            u_ok10  = setup_u_cloth(0x164000,   6, 0x040d58a0, 10.0, 1.0)               # >8u <=12u unity -> stationary_cadence=3
            u_bad6  = setup_u_cloth(0x168000,   6, 0x040d58a0,  6.0, 1.5)               # non-unity scale (!can_reproject)
            u_fade10 = setup_u_cloth(0x16c000,  6, 0x040d58a0, 10.0, 1.0, 0x3f000000)   # partial fade 0.5 (!can_reproject)

            lib.mock_enable_fa00(True)
            cu = Cpu(); cu.mem = big_ptr_u; cu.sp = 0x1b0000
            dt30 = 1.0 / 30.0

            # Settle 5 frames (1 capture + 4 identical solves -> idle_solves == 4, past first_4f)
            for _ in range(5):
                f_u += 1; lib.acnh_perf_on_frame_end(f_u, 950, 29_000_000)
                for cl_i, mc_i, mdl_i in (u_ok6, u_ok10, u_bad6, u_fade10):
                    cu.x[0] = cl_i; cu.x[1] = mdl_i; cu.x[3] = 0; set_vf32(cu, 0, dt30)
                    lib.acnh_perf_set_phive_cloth_mc_hint(mc_i)
                    lib.hle_perf_phive_cloth_calc(ctypes.byref(cu))
                    lib.acnh_perf_set_phive_cloth_mc_hint(0)

            # 1) Direct hle_perf_phive_cloth_calc at gov == 2 (pure stationary_cadence):
            #    can_reproject=True -> do_root_reproject (fa00 flag=1), ZERO pure skips!
            #    can_reproject=False -> Havok 12/12 (cloth_lod=1), will_skip=False, ZERO pure skips!
            res_u_calc = {k: [0, 0, 0] for k in ("ok6", "ok10", "bad6", "fade10")}  # [sim, fa00, pure_skip]
            u_cases = (("ok6", u_ok6), ("ok10", u_ok10), ("bad6", u_bad6), ("fade10", u_fade10))
            for _ in range(12):
                f_u += 1; lib.acnh_perf_on_frame_end(f_u, 950, 29_000_000)
                for tag, (cl_i, mc_i, mdl_i) in u_cases:
                    pred = lib.acnh_perf_will_skip_phive_cloth(big_ptr_u, cl_i, mc_i)
                    bs = lib.mock_get_pcloth_calls(); bf = lib.mock_get_fa00_calls()
                    cu.x[0] = cl_i; cu.x[1] = mdl_i; cu.x[3] = 0; set_vf32(cu, 0, dt30)
                    lib.acnh_perf_set_phive_cloth_mc_hint(mc_i)
                    lib.hle_perf_phive_cloth_calc(ctypes.byref(cu))
                    lib.acnh_perf_set_phive_cloth_mc_hint(0)
                    did_sim  = (lib.mock_get_pcloth_calls() > bs)
                    did_fa00 = (lib.mock_get_fa00_calls() > bf)
                    assert pred == (not did_sim), f"48a calc {tag}: will_skip ({pred}) != !did_sim ({not did_sim})"
                    if did_sim:
                        assert lib.mock_get_pcloth_last_lod() == 1
                        assert math.isclose(lib.mock_get_pcloth_last_dt(), dt30, rel_tol=1e-5)
                        res_u_calc[tag][0] += 1
                    elif did_fa00:
                        assert lib.mock_get_fa00_last_flag() == 1
                        res_u_calc[tag][1] += 1
                    else:
                        res_u_calc[tag][2] += 1
            assert res_u_calc["ok6"]    == [6, 6, 0], f"48a ok6 calc expected [6 sim, 6 fa00, 0 pure], got {res_u_calc['ok6']}"
            assert res_u_calc["ok10"]   == [4, 8, 0], f"48a ok10 calc expected [4 sim, 8 fa00, 0 pure], got {res_u_calc['ok10']}"
            assert res_u_calc["bad6"]   == [12, 0, 0], f"48a bad6 calc expected [12 sim, 0 fa00, 0 pure], got {res_u_calc['bad6']}"
            assert res_u_calc["fade10"] == [12, 0, 0], f"48a fade10 calc expected [12 sim, 0 fa00, 0 pure], got {res_u_calc['fade10']}"

            # 2) acnh_perf_try_skip_phive_cloth_fast_cpu at gov == 2:
            #    can_reproject=True -> do_root_reproject (fa00 flag=1), ZERO pure skips!
            #    can_reproject=False -> returns False -> Havok 12/12!
            res_u_fast = {k: [0, 0, 0] for k in ("ok6", "ok10", "bad6", "fade10")}  # [sim, fa00, pure_skip]
            for _ in range(12):
                f_u += 1; lib.acnh_perf_on_frame_end(f_u, 950, 29_000_000)
                for tag, (cl_i, mc_i, mdl_i) in u_cases:
                    pred = lib.acnh_perf_will_skip_phive_cloth(big_ptr_u, cl_i, mc_i)
                    bf = lib.mock_get_fa00_calls()
                    did = lib.acnh_perf_try_skip_phive_cloth_fast_cpu(ctypes.byref(cu), cl_i, mc_i, dt30, 0, True)
                    assert did == pred, f"48a fast_cpu {tag}: did ({did}) != will_skip ({pred})"
                    if did:
                        if lib.mock_get_fa00_calls() > bf:
                            assert lib.mock_get_fa00_last_flag() == 1
                            res_u_fast[tag][1] += 1
                        else:
                            res_u_fast[tag][2] += 1
                    else:
                        bs = lib.mock_get_pcloth_calls()
                        cu.x[0] = cl_i; cu.x[1] = mdl_i; cu.x[3] = 0; set_vf32(cu, 0, dt30)
                        lib.acnh_perf_set_phive_cloth_mc_hint(mc_i)
                        lib.hle_perf_phive_cloth_calc(ctypes.byref(cu))
                        lib.acnh_perf_set_phive_cloth_mc_hint(0)
                        assert lib.mock_get_pcloth_calls() == bs + 1
                        res_u_fast[tag][0] += 1
            assert res_u_fast["ok6"]    == [6, 6, 0], f"48a ok6 fast_cpu expected [6 sim, 6 fa00, 0 pure], got {res_u_fast['ok6']}"
            assert res_u_fast["ok10"]   == [4, 8, 0], f"48a ok10 fast_cpu expected [4 sim, 8 fa00, 0 pure], got {res_u_fast['ok10']}"
            assert res_u_fast["bad6"]   == [12, 0, 0], f"48a bad6 fast_cpu expected [12 sim, 0 fa00, 0 pure], got {res_u_fast['bad6']}"
            assert res_u_fast["fade10"] == [12, 0, 0], f"48a fade10 fast_cpu expected [12 sim, 0 fa00, 0 pure], got {res_u_fast['fade10']}"

            # 3) 0.002f matrix epsilon still works for can_reproject=True stationary_cadence (0.001f keeps 15Hz, 0.005f wakes 30Hz):
            wrf32(big_arr_u, u_ok6[2] + 0x238, 1.001)
            eps_u_sk = 0
            for _ in range(4):
                f_u += 1; lib.acnh_perf_on_frame_end(f_u, 950, 29_000_000)
                eps_u_sk += int(lib.acnh_perf_will_skip_phive_cloth(big_ptr_u, u_ok6[0], u_ok6[1]))
            assert eps_u_sk == 2, f"48a 0.001f jitter expected 2/4 reproject frames, got {eps_u_sk}"
            wrf32(big_arr_u, u_ok6[2] + 0x238, 1.005)
            for _ in range(2):
                f_u += 1; lib.acnh_perf_on_frame_end(f_u, 950, 29_000_000)
                assert not lib.acnh_perf_will_skip_phive_cloth(big_ptr_u, u_ok6[0], u_ok6[1]), "48a 0.005f MUST wake to 30Hz!"
            wrf32(big_arr_u, u_ok6[2] + 0x238, 1.0)

            # 4) Pure skip stays ONLY in acnh_perf_try_skip_phive_cloth_fast (0x017cbe60 bone_exact path):
            bf = lib.mock_get_fa00_calls()
            fast_ok_sk = 0
            for _ in range(4):
                f_u += 1; lib.acnh_perf_on_frame_end(f_u, 950, 29_000_000)
                pred_ok = lib.acnh_perf_will_skip_phive_cloth(big_ptr_u, u_ok6[0], u_ok6[1])
                did_ok  = lib.acnh_perf_try_skip_phive_cloth_fast(big_ptr_u, u_ok6[0], u_ok6[1], dt30)
                assert did_ok == pred_ok
                if did_ok: fast_ok_sk += 1
                assert not lib.acnh_perf_try_skip_phive_cloth_fast(big_ptr_u, u_bad6[0], u_bad6[1], dt30), "48a !can_reproject must not fast-skip!"
            assert fast_ok_sk == 2 and lib.mock_get_fa00_calls() == bf, "48a try_skip_phive_cloth_fast must pure-skip (0 fa00) matching will_skip!"

            # 5) Ramp to gov == 3 (q16_rigid_always == True) with ALREADY-SETTLED standing villagers (idle_solves >= 4!):
            #    q16_rigid_always MUST win BEFORE stationary_cadence -> 12/12 do_root_reproject (0 Havok, 0 pure skips!),
            #    while !can_reproject bad6 runs 12/12 Havok (0 pure skips — zero 15 Hz ear/tail snap-back!).
            for _ in range(16):
                f_u += 1; lib.acnh_perf_on_frame_end(f_u, 950, 38_000_000)
            assert lib.acnh_perf_get_cpu_gov_level() == 3
            g3_ok6_calc = [0, 0, 0]; g3_ok6_fast = [0, 0, 0]; g3_bad6 = [0, 0, 0]
            for _ in range(12):
                f_u += 1; lib.acnh_perf_on_frame_end(f_u, 950, 38_000_000)
                # ok6 via hle_perf_phive_cloth_calc (settled idle_solves >= 4!)
                bs = lib.mock_get_pcloth_calls(); bf = lib.mock_get_fa00_calls()
                cu.x[0] = u_ok6[0]; cu.x[1] = u_ok6[2]; cu.x[3] = 0; set_vf32(cu, 0, dt30)
                lib.acnh_perf_set_phive_cloth_mc_hint(u_ok6[1])
                lib.hle_perf_phive_cloth_calc(ctypes.byref(cu))
                lib.acnh_perf_set_phive_cloth_mc_hint(0)
                if lib.mock_get_pcloth_calls() > bs: g3_ok6_calc[0] += 1
                elif lib.mock_get_fa00_calls() > bf: g3_ok6_calc[1] += 1
                else: g3_ok6_calc[2] += 1
                # ok10 via acnh_perf_try_skip_phive_cloth_fast_cpu (settled idle_solves >= 4!)
                bf = lib.mock_get_fa00_calls()
                did10 = lib.acnh_perf_try_skip_phive_cloth_fast_cpu(ctypes.byref(cu), u_ok10[0], u_ok10[1], dt30, 0, True)
                if did10 and lib.mock_get_fa00_calls() > bf: g3_ok6_fast[1] += 1
                elif did10: g3_ok6_fast[2] += 1
                else: g3_ok6_fast[0] += 1
                # bad6 (!can_reproject, settled idle_solves >= 4, stationary mtx_same @ gov==3):
                # E10 Hole A: falls back cleanly to conserved-dt 15 Hz (6 sim / 6 skip) instead of leaking 30 Hz Havok!
                pred_b6 = lib.acnh_perf_will_skip_phive_cloth(big_ptr_u, u_bad6[0], u_bad6[1])
                bs = lib.mock_get_pcloth_calls(); bf = lib.mock_get_fa00_calls()
                cu.x[0] = u_bad6[0]; cu.x[1] = u_bad6[2]; cu.x[3] = 0; set_vf32(cu, 0, dt30)
                lib.acnh_perf_set_phive_cloth_mc_hint(u_bad6[1])
                lib.hle_perf_phive_cloth_calc(ctypes.byref(cu))
                lib.acnh_perf_set_phive_cloth_mc_hint(0)
                did_sim_b6 = (lib.mock_get_pcloth_calls() > bs)
                assert pred_b6 == (not did_sim_b6), f"48a bad6 gov==3: will_skip ({pred_b6}) != !did_sim ({not did_sim_b6})"
                if did_sim_b6:
                    assert lib.mock_get_pcloth_last_lod() != 2
                    g3_bad6[0] += 1
                elif lib.mock_get_fa00_calls() > bf:
                    g3_bad6[1] += 1
                else:
                    g3_bad6[2] += 1
            assert g3_ok6_calc == [0, 12, 0], f"48a gov==3 settled ok6 calc MUST be [0 sim, 12 fa00, 0 pure], got {g3_ok6_calc}"
            assert g3_ok6_fast == [0, 12, 0], f"48a gov==3 settled ok10 fast_cpu MUST be [0 sim, 12 fa00, 0 pure], got {g3_ok6_fast}"
            assert g3_bad6     == [6, 0, 6],  f"48a gov==3 settled !can_reproject stationary bad6 expected [6 sim, 0 fa00, 6 conserved-dt skip], got {g3_bad6}"
            lib.mock_enable_fa00(False)
        finally:
            big_arr_u = None
            big_mem_u.close()

        # --- 48b & 48c: mc+0x46c0 & ELink+0x14a8 shields + ev==0 fg_npc_30hz=1 strict Slot-1/prio/talk shields ---
        ctypes.memset(mem_ptr, 0, 0x1c0000)
        efm_slot_u2 = 0x81000; efm_obj_u2 = 0x82000
        wr64(mem, 0x0000f018, efm_slot_u2); wr64(mem, efm_slot_u2, efm_obj_u2)
        wr64(mem, efm_obj_u2 + 0x1da0, 0)  # ev = 0

        # Non-overlapping layout for Wave U Villager test actor (mc has full >= 0x4900 bytes, elink >= 0x1500 bytes!)
        u_base  = 0x090000
        u_act   = u_base + 0x0000
        u_xf    = u_base + 0x0400
        u_nst   = u_base + 0x0800
        u_react = u_base + 0x0b00
        u_xl    = u_base + 0x0c00
        u_mdl   = u_base + 0x1000
        u_mc    = u_base + 0x1400   # [0x1400 .. 0x5d00) -> full 0x4900 bytes!
        u_elink = u_base + 0x6000   # [0x6000 .. 0x7600) -> full 0x1600 bytes (> 0x14b0)!
        u_pa0   = u_base + 0x8000   # [0x8000 .. 0xd000) -> full 0x5000 bytes!
        u_nact  = u_base + 0xd400   # [0xd400 .. 0x18000) -> full 0xac00 bytes!
        ctypes.memset(mem_ptr + u_base, 0, 0x18400)
        wr64(mem, u_act + 0x00,  0x040d58a0)
        wr64(mem, u_act + 0x60,  u_mc)
        wr64(mem, u_act + 0x68,  u_xf)
        wr64(mem, u_act + 0x80,  u_xl)
        wr64(mem, u_act + 0xa0,  u_pa0)
        wr64(mem, u_act + 0x2f8, u_nact)
        wr64(mem, u_act + 0x300, u_nst)
        wr64(mem, u_act + 0x310, u_react)
        wr32(mem, u_act + 0x150, 1)
        wr32(mem, u_act + 0x15c, 6)
        wr64(mem, u_mc + 0x48,   u_act)
        wr64(mem, u_mc + 0x8a8,  u_mdl)
        wr32(mem, u_mc + 0x8f8,  0x200)
        wrf32(mem, u_xf + 0x278, 15.0); wrf32(mem, u_xf + 0x284, 15.0)
        wrf32(mem, u_mdl + 0x244, 15.0)
        mem[u_pa0 + 0x178] = 1; wrf32(mem, u_pa0 + 0x4fe4, 1.0)
        wr64(mem, u_xl + 0x2b8, u_elink)

        assert lib.mock_get_fg_npc_30hz(), "48c fg_npc_30hz must be True!"
        # Baseline idle ev=0 foreground NPC at 15u gets 15 Hz flat-ground cosmetic skip (6/12):
        base_cos = 0
        for _ in range(12):
            f_u += 1; lib.acnh_perf_on_frame_end(f_u, 950, 38_000_000)
            base_cos += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, u_act, 0x200, True))
        assert base_cos == 6, f"48c baseline ev=0 idle NPC expected 6/12 cosmetic skips, got {base_cos}"

        # 48b.1: ALL 4 pending mc+0x46c0 AS->XLink emit slots (+0x78/+0xf8/+0x178/+0x1f8) block perf_villager_dialogue_emote_safe!
        for slot_off in (0x078, 0x0f8, 0x178, 0x1f8):
            mem[u_mc + 0x46c0 + slot_off] = 1
            for _ in range(6):
                f_u += 1; lib.acnh_perf_on_frame_end(f_u, 950, 38_000_000)
                assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, u_act, 0x200, True), (
                    f"48b mc+0x46c0+0x{slot_off:x} MUST block ev=0 cosmetic skip!"
                )
                assert not lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, u_act, 0x200, 15.0, 0.0), (
                    f"48b mc+0x46c0+0x{slot_off:x} MUST block B1 skip!"
                )
            mem[u_mc + 0x46c0 + slot_off] = 0

        # 48b.2: Active ELink (xl+0x2b0 & 1 && [xl+0x2b8]+0x14a8 != 0) blocks perf_villager_dialogue_emote_safe!
        mem[u_xl + 0x2b0] = 1
        wr32(mem, u_elink + 0x14a8, 1)
        for _ in range(6):
            f_u += 1; lib.acnh_perf_on_frame_end(f_u, 950, 38_000_000)
            assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, u_act, 0x200, True), "48b active ELink MUST block ev=0 cosmetic skip!"
            assert not lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, u_act, 0x200, 15.0, 0.0), "48b active ELink MUST block B1 skip!"
        # Clearing bit 0 at xl+0x2b0 (even while elink+0x14a8!=0) or clearing elink+0x14a8 restores 15 Hz cosmetics:
        mem[u_xl + 0x2b0] = 0
        el_off_cos = 0
        for _ in range(6):
            f_u += 1; lib.acnh_perf_on_frame_end(f_u, 950, 38_000_000)
            el_off_cos += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, u_act, 0x200, True))
        assert el_off_cos == 3, f"48b xl+0x2b0 bit0==0 should not block (expected 3/6), got {el_off_cos}"
        mem[u_xl + 0x2b0] = 1; wr32(mem, u_elink + 0x14a8, 0)
        el_zero_cos = 0
        for _ in range(6):
            f_u += 1; lib.acnh_perf_on_frame_end(f_u, 950, 38_000_000)
            el_zero_cos += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, u_act, 0x200, True))
        assert el_zero_cos == 3, f"48b elink+0x14a8==0 should not block (expected 3/6), got {el_zero_cos}"
        # Null/invalid x20 ptr at xl+0x2b8 stays bounds-safe and does not crash or falsely block:
        wr64(mem, u_xl + 0x2b8, 0)
        el_null_cos = 0
        for _ in range(6):
            f_u += 1; lib.acnh_perf_on_frame_end(f_u, 950, 38_000_000)
            el_null_cos += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, u_act, 0x200, True))
        assert el_null_cos == 3, f"48b null x20 ptr expected 3/6, got {el_null_cos}"
        wr64(mem, u_xl + 0x2b8, u_elink); mem[u_xl + 0x2b0] = 0

        # 48c: ev == 0 with fg_npc_30hz=1 MUST preserve ALL 4 strict emote/reaction shields in cosmetic skip!
        ev0_strict_shields = [
            ("Slot1_dc0_bit1", lambda: wr32(mem, u_mc + 0xdc0, 2),                       lambda: wr32(mem, u_mc + 0xdc0, 0)),
            ("npc_st_prio3",   lambda: wr32(mem, u_nst + 0x294, 3),                      lambda: wr32(mem, u_nst + 0x294, 0)),
            ("npc_st_prio4",   lambda: wr32(mem, u_nst + 0x294, 4),                      lambda: wr32(mem, u_nst + 0x294, 0)),
            ("talk_bit20",     lambda: mem.__setitem__(u_nact + 0x7768 + 0x33da, 0x20),  lambda: mem.__setitem__(u_nact + 0x7768 + 0x33da, 0)),
            ("cTalkTurn",      lambda: (wr32(mem, u_nact + 0x7768, 4), wr32(mem, u_nact + 0x7c10 + 0x18, 3)),
                               lambda: (wr32(mem, u_nact + 0x7768, 0), wr32(mem, u_nact + 0x7c10 + 0x18, 0))),
            ("cTalkHold",      lambda: (wr32(mem, u_nact + 0x7768, 4), wr32(mem, u_nact + 0x7c10 + 0x18, 4)),
                               lambda: (wr32(mem, u_nact + 0x7768, 0), wr32(mem, u_nact + 0x7c10 + 0x18, 0))),
        ]
        for label, arm, disarm in ev0_strict_shields:
            arm()
            for _ in range(6):
                f_u += 1; lib.acnh_perf_on_frame_end(f_u, 950, 38_000_000)
                assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, u_act, 0x200, True), (
                    f"48c ev==0 fg_npc_30hz=1 MUST preserve strict shield {label} (0 cosmetic skips)!"
                )
            disarm()

        # Switch to ev == 1 (Plaza dialogue) with silent bystander flags -> cosmetic skip allowed ONLY when 46c0==0 && ELink==0!
        wr64(mem, efm_obj_u2 + 0x1da0, 1)
        wr32(mem, u_mc + 0xdc0, 2); wr32(mem, u_nst + 0x294, 4)
        mem[u_nact + 0x7768 + 0x33da] = 0x20; wr32(mem, u_nact + 0x7768, 4); wr32(mem, u_nact + 0x7c10 + 0x18, 4)
        ev1_by_cos = 0
        for _ in range(12):
            f_u += 1; lib.acnh_perf_on_frame_end(f_u, 950, 38_000_000)
            ev1_by_cos += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, u_act, 0x200, True))
        assert ev1_by_cos == 6, f"48c ev==1 Plaza silent bystander expected 6/12 cosmetic skips, got {ev1_by_cos}"
        # Arming 46c0 OR ELink in ev==1 Plaza bystander immediately blocks to 0/6!
        mem[u_mc + 0x46c0 + 0x0f8] = 1
        for _ in range(6):
            f_u += 1; lib.acnh_perf_on_frame_end(f_u, 950, 38_000_000)
            assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, u_act, 0x200, True), "48b/c ev==1 bystander mc+0x46c0 MUST block!"
        mem[u_mc + 0x46c0 + 0x0f8] = 0
        mem[u_xl + 0x2b0] = 1; wr32(mem, u_elink + 0x14a8, 2)
        for _ in range(6):
            f_u += 1; lib.acnh_perf_on_frame_end(f_u, 950, 38_000_000)
            assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, u_act, 0x200, True), "48b/c ev==1 bystander active ELink MUST block!"
        mem[u_xl + 0x2b0] = 0; wr32(mem, u_elink + 0x14a8, 0)
        wr64(mem, efm_obj_u2 + 0x1da0, 0)  # back to ev == 0

        # --- 48d: NpcParts (pid 126..130) <= 55u shielded in acnh_perf_b1_should_skip_midrange_actor() ---
        # Refresh cached ev == 0 via live call:
        lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, u_act, 0x200, 0.0, 0.0)
        assert lib.acnh_perf_b1_midrange_decim_enabled()
        np_addrs = []
        for idx_p, pid_p in enumerate((126, 127, 128, 129, 130)):
            va_p = 0x120000 + idx_p * 0x400
            ctypes.memset(mem_ptr + va_p, 0, 0x320)
            wr64(mem, va_p + 0x00, 0x040dd428)
            wr32(mem, va_p + 0x150, 1)
            wr32(mem, va_p + 0x15c, pid_p)
            np_addrs.append((pid_p, va_p))
        sk_np_fg = 0; sk_np_56 = 0; sk_np_off15 = 0; sk_np_off7 = 0
        for _ in range(10):
            f_u += 1; lib.acnh_perf_on_frame_end(f_u, 950, 38_000_000)
            for pid_p, va_p in np_addrs:
                # On-screen <= 55.0u (15u, 35u, exact 55.0u, with both 0x200 and 0x10 flags) -> MUST stay 30 Hz!
                if lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, va_p, 0x200, 15.0, 0.0): sk_np_fg += 1
                if lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, va_p, 0x10,  35.0, 0.0): sk_np_fg += 1
                if lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, va_p, 0x200, 55.0, 0.0): sk_np_fg += 1
            # > 55.0u on-screen (56.0u) -> 15 Hz (5/10)
            if lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, np_addrs[2][1], 0x200, 56.0, 0.0): sk_np_56 += 1
            # Off-screen > 8.0u (15.0u) -> 15 Hz (5/10); <= 8.0u (7.5u) -> 30 Hz (0/10)
            if lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, np_addrs[2][1], 0x0,   15.0, 0.0): sk_np_off15 += 1
            if lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, np_addrs[2][1], 0x0,    7.5, 0.0): sk_np_off7  += 1
        assert sk_np_fg    == 0, f"48d NpcParts pid 126..130 on-screen <=55u MUST stay 30Hz (0 skips), got {sk_np_fg}"
        assert sk_np_56    == 5, f"48d NpcParts on-screen >55u (56u) expected 5/10 skips, got {sk_np_56}"
        assert sk_np_off15 == 5, f"48d NpcParts off-screen 15u expected 5/10 skips, got {sk_np_off15}"
        assert sk_np_off7  == 0, f"48d NpcParts off-screen 7.5u expected 0/10 skips, got {sk_np_off7}"
        # Rollback fg_npc_30hz=0 -> on-screen NpcParts at 15u returns to legacy 15 Hz (5/10); fg_npc_30hz=1 restores 0/10!
        lib.acnh_perf_apply_cfg_buf(b"fg_npc_30hz=0\n")
        sk_np_rb = 0
        for _ in range(10):
            f_u += 1; lib.acnh_perf_on_frame_end(f_u, 950, 38_000_000)
            if lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, np_addrs[2][1], 0x200, 15.0, 0.0): sk_np_rb += 1
        assert sk_np_rb == 5, f"48d fg_npc_30hz=0 rollback NpcParts 15u expected 5/10, got {sk_np_rb}"
        lib.acnh_perf_apply_cfg_buf(b"fg_npc_30hz=1\n")
        for _ in range(6):
            f_u += 1; lib.acnh_perf_on_frame_end(f_u, 950, 38_000_000)
            assert not lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, np_addrs[2][1], 0x200, 15.0, 0.0)
        print("[PASS] Test 48: Wave U pack (PhiveCloth stationary_cadence do_root_reproject vs Havok fallback + q16_rigid_always priority, mc+0x46c0 & ELink+0x14a8 shields, ev==0 fg_npc_30hz=1 strict emote shields, NpcParts pid 126..130 <=55u B1 shield)")

        # =====================================================================
        # Test 49: Active FgActor tree/bush interaction 30 Hz shield (vt=0x04060418, pid=18)
        # Verifies that an interacting tree (SwingShake/HitAxeShake/CollidShake/Fall:
        # [actor+0x294] != 0 or ([actor+0x29b] & 0x0b) != 0) runs at 100% 30 Hz across
        # actor phase P0/P2, XLink component P2/P3, and B1 mid-range decimation, while
        # an idle FgActor (+0x294 == 0 && +0x29b == 0) remains throttled (0.00 ms FPS cost).
        # =====================================================================
        fg_act = 0x124000; fg_xf = 0x124400; fg_mc = 0x124800; fg_comp = 0x125400
        ctypes.memset(mem_ptr + fg_act, 0, 0x1800)
        wr64(mem, fg_act + 0x00, 0x04060418)   # FgActor vtable
        wr32(mem, fg_act + 0x150, 1)           # ACTIVE
        wr32(mem, fg_act + 0x15c, 18)          # pid == 18 (FgActor in Tier-A mask)
        wr64(mem, fg_act + 0x60, fg_mc)
        wr64(mem, fg_act + 0x68, fg_xf)
        wrf32(mem, fg_xf + 0x278, 8.0); wrf32(mem, fg_xf + 0x280, 0.0)   # 8u from cam.at (within 10u!)
        wrf32(mem, fg_xf + 0x284, 8.0); wrf32(mem, fg_xf + 0x28c, 0.0)   # stationary root!
        wr32(mem, fg_mc + 0x8f8, 0x202)        # visible main_vis
        wr64(mem, fg_comp + 0x48, fg_act)      # XLinkComponent->mOwnerActor
        c_fg = make_cpu()
        # Warm actor_age >= 8 frames
        for _ in range(10):
            f_u += 1; lib.acnh_perf_on_frame_end(f_u, 950, 38_000_000)
            lib.acnh_perf_should_skip_actor_phase(mem_ptr, fg_act, 0)
            lib.acnh_perf_should_skip_component(ctypes.byref(c_fg), fg_comp, 0x01071570, 2)
        # 49a: Idle FgActor (+0x294==0, +0x29b==0) IS throttled on P0, XLink P2, and B1 (>12u)
        sk_idle_p0 = sk_idle_xl = sk_idle_b1 = 0
        for _ in range(12):
            f_u += 1; lib.acnh_perf_on_frame_end(f_u, 950, 38_000_000)
            sk_idle_p0 += int(lib.acnh_perf_should_skip_actor_phase(mem_ptr, fg_act, 0))
            sk_idle_xl += int(lib.acnh_perf_should_skip_component(ctypes.byref(c_fg), fg_comp, 0x01071570, 2))
            sk_idle_b1 += int(lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, fg_act, 0x200, 15.0, 0.0))
        assert sk_idle_p0 > 0 and sk_idle_xl > 0 and sk_idle_b1 == 6, (
            f"49a idle FgActor must remain throttled: p0={sk_idle_p0} xl={sk_idle_xl} b1={sk_idle_b1}"
        )
        # 49b: Active SwingShake ([+0x294]=5) or HitAxeShake ([+0x294]=7) or active bit ([+0x29b]=0x08) -> 0 skips!
        for st_val, flg_val in ((5, 0x02), (7, 0x02), (4, 0x02), (8, 0x02), (0, 0x08), (0, 0x01)):
            wr32(mem, fg_act + 0x294, st_val)
            mem[fg_act + 0x29b] = flg_val
            for _ in range(10):
                f_u += 1; lib.acnh_perf_on_frame_end(f_u, 950, 38_000_000)
                assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, fg_act, 0), f"49b P0 skip on st={st_val} flg={flg_val:#x}"
                assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, fg_act, 2), f"49b P2 skip on st={st_val} flg={flg_val:#x}"
                assert not lib.acnh_perf_should_skip_component(ctypes.byref(c_fg), fg_comp, 0x01071570, 2), f"49b XLink P2 skip"
                assert not lib.acnh_perf_should_skip_component(ctypes.byref(c_fg), fg_comp, 0x010716b0, 3), f"49b XLink P3 skip"
                assert not lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, fg_act, 0x200, 15.0, 0.0), f"49b B1 skip"
        wr32(mem, fg_act + 0x294, 0); mem[fg_act + 0x29b] = 0
        print("[PASS] Test 49: Active FgActor tree/bush 30 Hz shield (SwingShake/HitAxeShake/CollidShake/Fall 0 skips on P0/P2/XLink/B1; idle remains throttled)")

        # =====================================================================
        # Test 50: Wave W2 Close-Up Outdoor Dialogue Predicate, Shadow Culling,
        #          0x400 Domino Break, >35u Actor/Villager Throttling & Shields
        # =====================================================================
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        lib.mock_set_harness_core(1)
        ctypes.memset(mem_ptr, 0, 0x1c0000)
        assert lib.mock_get_outdoor_ev_cull(), "50 outdoor_ev_cull must default True!"
        assert lib.mock_get_mcull_path_c_promote(), "50 mcull_path_c_promote must default True!"
        assert lib.mock_get_mcull_horizon_cull(), "50 mcull_horizon_cull must default True!"
        assert lib.mock_get_msync_far_trim(), "50 msync_far_trim must default True!"
        assert not lib.acnh_perf_outdoor_dialogue_ev_active(), "50 must be False at boot/warmup!"

        # Ramp dense outdoor Island to gov == 3 with close-up dialogue camera:
        # eye=(10, 20, 40), at=(10, 0, 0) -> cam_dist=sqrt(400+1600)=44.72u <= 95u, eye_y-at_y=20u <= 55u!
        f_w50 = 0
        for _ in range(45):
            f_w50 += 1
            lib.acnh_perf_on_frame_end(f_w50, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(10.0, 20.0, 40.0, 10.0, 0.0, 0.0,
                                             1,0,0,-10.0, 0,1,0,0, 0,0,1,-40.0)
        assert lib.acnh_perf_dense_island_active() and lib.acnh_perf_get_cpu_gov_level() == 3

        # Verify acnh_perf_get_cam_at_xz exact readback!
        atx_c = ctypes.c_float(0.0); atz_c = ctypes.c_float(0.0)
        assert lib.acnh_perf_get_cam_at_xz(ctypes.byref(atx_c), ctypes.byref(atz_c))
        assert math.isclose(atx_c.value, 10.0, rel_tol=1e-5) and math.isclose(atz_c.value, 0.0, abs_tol=1e-5)

        # Prime DepthShadow draw: default gate_depth_shadow_off=False keeps clean_off False (permanent shadows!),
        # then opt in via depth_shadow_off=1 to verify 50a's clean_off & Layer-2/3 interactions!
        ds50 = 0x10000; casc50 = 0x10800
        wr32(mem, ds50 + 0x238, 1); wr32(mem, ds50 + 0x370, 1); wr64(mem, ds50 + 0x378, casc50)
        c50 = make_cpu()
        c50.x[0] = ds50; c50.x[30] = 0x02b264e8
        lib.acnh_perf_gate_depth_shadow(ctypes.byref(c50))
        assert not lib.acnh_perf_depth_shadow_clean_off_active(), "50/W5.6 default must keep clean_off False (permanent outdoor shadows)!"
        lib.acnh_perf_apply_cfg_buf(b"depth_shadow_off=1\n")
        assert lib.acnh_perf_depth_shadow_clean_off_active(), "50 ev==0 dense gov==3 opt-in depth_shadow_off=1 must have clean_off True"

        # 50a: EventFlow name classification (Layer 1 + Layer 2 + Layer 3)
        efm_slot50 = 0x11000; efm_obj50 = 0x12000
        wr64(mem, 0x0000f018, efm_slot50); wr64(mem, efm_slot50, efm_obj50)
        ev_objs = (0x20000, 0x24000)  # Alternate active_ev pointers so cache reclassifies cleanly each case
        ev_name_buf = 0x28000
        ev_toggle = 0

        def set_ev_name(name_bytes):
            nonlocal ev_toggle
            ev_va = ev_objs[ev_toggle & 1]
            ev_toggle += 1
            ctypes.memset(mem_ptr + ev_name_buf, 0, 128)
            for idx_b, b_val in enumerate(name_bytes):
                mem[ev_name_buf + idx_b] = b_val
            wr64(mem, ev_va + 0x2df8, ev_name_buf)
            wr64(mem, efm_obj50 + 0x1da0, ev_va)
            lib.acnh_perf_test_sync_eventflow(mem_ptr)

        # Allowed close-up outdoor dialogue EventFlow names (Wave W4.8 Opt 2: keep clean_shd_off ON to prevent +15.8ms stall & shadow pop-in!):
        for ok_name in (b"NNPC_Talk_Sequence", b"Ftr_MailBox", b"System_Door_Out", b"SNPC_Rco_Talk", b"SNPC_Tnk_Talk"):
            set_ev_name(ok_name)
            assert lib.acnh_perf_outdoor_dialogue_ev_active(), f"50a allowed EventFlow {ok_name!r} must be True!"
            assert lib.acnh_perf_depth_shadow_clean_off_active(), (
                f"50a Wave W4.8 Opt 2: depth_shadow_clean_off must stay True during close-up outdoor dialogue {ok_name!r}!"
            )

        # Denied wide-camera / ceremony / construction / interior / photo EventFlow names (ALL 28 deny substrings!):
        deny_names = (
            b"Demo_Opening", b"Prologue_01", b"System_Title", b"System_Boot", b"System_GrowUp",
            b"Campfire_Ceremony", b"Ceremony_Opening", b"Concert_Main", b"Live_Show", b"SNPC_Tkk_Talk",
            b"StaffRoll_End", b"Ending_Seq", b"Tourney_Fish", b"Fireworks_Show", b"Countdown_NY",
            b"Housing_Kit", b"Tent_Placement", b"Bridge_Build", b"Slope_Build", b"MoveHouse_01",
            b"Relocate_Shop", b"LandMake_Cliff", b"IslandDesigner_App", b"Museum_Donation",
            b"Airport_Depart", b"Dream_Suite", b"Photo_Studio", b"Camera_App", b"",
        )
        for bad_name in deny_names:
            set_ev_name(bad_name)
            assert not lib.acnh_perf_outdoor_dialogue_ev_active(), f"50a denied EventFlow {bad_name!r} MUST be False!"
            assert not lib.acnh_perf_depth_shadow_clean_off_active(), (
                f"50a CRITICAL: depth_shadow_clean_off MUST stay False during wide/denied cutscene {bad_name!r}!"
            )

        # Unreadable active_ev or ev_name_ptr -> conservatively wide=1 (False)!
        for bad_ev in (0, 1, 0xdeadbeef):
            wr64(mem, efm_obj50 + 0x1da0, bad_ev)
            lib.acnh_perf_test_sync_eventflow(mem_ptr)
            assert not lib.acnh_perf_outdoor_dialogue_ev_active(), f"50a unreadable active_ev={bad_ev:#x} MUST be False!"
        wr64(mem, ev_objs[0] + 0x2df8, 0)
        wr64(mem, efm_obj50 + 0x1da0, ev_objs[0])
        lib.acnh_perf_test_sync_eventflow(mem_ptr)
        assert not lib.acnh_perf_outdoor_dialogue_ev_active(), "50a null ev_name_ptr MUST conservatively be False!"

        # Switch back to valid NNPC_Talk_Sequence and test Layer 3 camera bounds + outdoor_ev_cull=0 rollback:
        set_ev_name(b"NNPC_Talk_Sequence")
        assert lib.acnh_perf_outdoor_dialogue_ev_active()
        # Rollback outdoor_ev_cull=0 -> immediately False; outdoor_ev_cull=1 -> True!
        lib.acnh_perf_apply_cfg_buf(b"outdoor_ev_cull=0\n")
        assert not lib.mock_get_outdoor_ev_cull() and not lib.acnh_perf_outdoor_dialogue_ev_active(), "50a outdoor_ev_cull=0 rollback failed!"
        lib.acnh_perf_apply_cfg_buf(b"outdoor_ev_cull=1\n")
        assert lib.mock_get_outdoor_ev_cull() and lib.acnh_perf_outdoor_dialogue_ev_active()

        # Layer 3 camera bounds (Wave W5.6): standard NNPC dialogue allows cd <= 155u, edy <= 95u!
        for _ in range(4):
            f_w50 += 1; lib.acnh_perf_on_frame_end(f_w50, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 155.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-155.0)
        assert lib.acnh_perf_outdoor_dialogue_ev_active(), "50a/W5.6 cam_dist=155u <= 155u must be True!"
        for _ in range(4):
            f_w50 += 1; lib.acnh_perf_on_frame_end(f_w50, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 156.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-156.0)
        assert not lib.acnh_perf_outdoor_dialogue_ev_active(), "50a/W5.6 cam_dist=156u > 155u MUST be False!"
        # Layer 3 high aerial camera (eye_y-at_y=96u > 95u for standard NNPC!) -> False!
        for _ in range(4):
            f_w50 += 1; lib.acnh_perf_on_frame_end(f_w50, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 96.0, 20.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-20.0)
        assert not lib.acnh_perf_outdoor_dialogue_ev_active(), "50a/W5.6 eye_y-at_y=96u > 95u MUST be False for NNPC!"
        # Overhead UI / SNPC_ flows allow widened cd <= 165u, edy <= 125u (and reject >165 / >125):
        set_ev_name(b"Ftr_MailBox")
        assert lib.acnh_perf_outdoor_dialogue_ev_active(), "50a/W5.6 Ftr_MailBox at edy=96u <= 125u must be True!"
        for _ in range(4):
            f_w50 += 1; lib.acnh_perf_on_frame_end(f_w50, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 126.0, 20.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-20.0)
        assert not lib.acnh_perf_outdoor_dialogue_ev_active(), "50a/W5.6 Ftr_MailBox at edy=126u > 125u MUST be False!"
        set_ev_name(b"NNPC_Talk_Sequence")
        # Layer 3 degenerate cam_dist=0.5u <= 1.0u -> False!
        for _ in range(4):
            f_w50 += 1; lib.acnh_perf_on_frame_end(f_w50, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 0.5, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-0.5)
        assert not lib.acnh_perf_outdoor_dialogue_ev_active(), "50a cam_dist=0.5u <= 1.0u MUST be False!"
        # Restore settled close-up dialogue camera: eye=(0, 20, 50), at=(0, 0, 0) -> cam_dist=53.85u, dy=20u!
        for _ in range(5):
            f_w50 += 1; lib.acnh_perf_on_frame_end(f_w50, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        assert lib.acnh_perf_outdoor_dialogue_ev_active()
        # Fast camera move (move_dist = 3.0 >= 2.5) -> False!
        f_w50 += 1; lib.acnh_perf_on_frame_end(f_w50, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(3.0, 20.0, 50.0, 3.0, 0.0, 0.0, 1,0,0,-3.0, 0,1,0,0, 0,0,1,-50.0)
        assert not lib.acnh_perf_outdoor_dialogue_ev_active(), "50a move_dist=3.0 >= 2.5 MUST be False!"
        # Re-settle stationary eye=(0, 0, 50), at=(0, 0, 0) -> exact cam_dist=50.0, nz = 50 - z, dz = -z!
        for _ in range(5):
            f_w50 += 1; lib.acnh_perf_on_frame_end(f_w50, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        assert lib.acnh_perf_outdoor_dialogue_ev_active()

        # 50b: Distance-bounded outdoor dialogue shadow culling (offscreen_shadow & far_horizon_shadow)
        # Frustum at 0x30000: identity view translated by z=-50 -> vx=x, vy=y, nz=50-z, dz=-z, dist_at=hypot(x,y,z)!
        fr50 = 0x30000
        wrf32(mem, fr50 + 0x00, 1.0); wrf32(mem, fr50 + 0x14, 1.0); wrf32(mem, fr50 + 0x28, 1.0); wrf32(mem, fr50 + 0x2c, -50.0)
        wrf32(mem, fr50 + 0xe0, 1.0); wrf32(mem, fr50 + 0xe4, 300.0)
        # offscreen_shadow:
        #   - spr=15.0 (<=16) @ (35,0,10) -> dist_at=36.4 <= 40, nz=40 <= 38+15=53 -> NOT culled
        #   - spr=15.0 (<=16) @ (41,0,0)  -> dist_at=41 > 40 -> CULLED!
        #   - spr=28.0 (24..32) @ (50,0,0)-> dist_at=50 <= 55 -> SHIELDED (False)!
        #   - spr=28.0 (24..32) @ (56,0,0)-> dist_at=56 > 55 -> CULLED!
        #   - spr=33.0 (>32)    @ (80,0,0)-> SHIELDED (False)!
        assert not lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr50, 35.0, 0.0, 10.0, 15.0)
        assert lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr50, 41.0, 0.0, 0.0, 15.0), "50b offscreen spr<=16 >40u must cull!"
        assert not lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr50, 50.0, 0.0, 0.0, 28.0), "50b offscreen spr=28 <=55u must stay shielded!"
        assert lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr50, 56.0, 0.0, 0.0, 28.0), "50b offscreen spr<=32 >55u must cull!"
        assert not lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr50, 80.0, 0.0, 0.0, 33.0), "50b offscreen spr>32 must stay shielded!"
        # Rollback outdoor_ev_cull=0 blocks spr=28 (>24u) immediately:
        lib.acnh_perf_apply_cfg_buf(b"outdoor_ev_cull=0\n")
        assert not lib.acnh_perf_should_cull_offscreen_shadow(mem_ptr, fr50, 56.0, 0.0, 0.0, 28.0)
        lib.acnh_perf_apply_cfg_buf(b"outdoor_ev_cull=1\n")

        # far_horizon_shadow:
        #   - <= 40u (dist=39u, even spr=5.0 or 12.0!) -> 100% SHIELDED (False)!
        #   - spr=16.5 @ dist=41u (>40u) -> CULLED!
        #   - spr=20.0 @ dist=50u (40..55u) -> NOT culled; @ dist=56u (>55u) -> CULLED!
        #   - spr=25.0 (>24u) @ dist=80u -> SHIELDED (False)!
        assert not lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr50, 0.0, 0.0, -39.0, 5.0), "50b far_horizon <=40u MUST be shielded!"
        assert not lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr50, 0.0, 0.0, -40.0, 12.0), "50b far_horizon ==40u MUST be shielded!"
        assert lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr50, 0.0, 0.0, -41.0, 16.5), "50b far_horizon spr<=16.5 >40u must cull!"
        assert not lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr50, 0.0, 0.0, -50.0, 20.0), "50b far_horizon spr=20 <=55u must stay shielded!"
        assert lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr50, 0.0, 0.0, -56.0, 24.0), "50b far_horizon spr<=24 >55u must cull!"
        assert not lib.acnh_perf_should_cull_far_horizon_shadow(mem_ptr, fr50, 0.0, 0.0, -80.0, 25.0), "50b far_horizon spr>24 must stay shielded!"

        # 50c: mcull Path-B shadow bypass (r<=16 && dist_at>48u) + frame-1 invalidation when leaving dialogue!
        # Disable gate_depth_shadow_off during 50c/50d to exercise the !clean_off && ev_closeup shadow-frustum regime!
        lib.acnh_perf_apply_cfg_buf(b"gate_depth_shadow_off=0\n")
        assert not lib.acnh_perf_depth_shadow_clean_off_active()
        fr_sp50 = 0x31000; fr_mgr50 = 0x31100; fr_sub50 = 0x32000; shd_h50 = 0x34000; shd_a50 = 0x36000; shd_f50 = 0x38000
        wr64(mem, 0x0000f008, fr_sp50); wr64(mem, fr_sp50, fr_mgr50); wr64(mem, fr_mgr50 + 0x58, fr_sub50)
        fm50 = fr_sub50 + 0x138
        wrf32(mem, fm50 + 0x00, 1.0); wrf32(mem, fm50 + 0x14, 1.0); wrf32(mem, fm50 + 0x28, 1.0); wrf32(mem, fm50 + 0x2c, -50.0)
        wrf32(mem, fm50 + 0xe0, 1.0); wrf32(mem, fm50 + 0xe4, 300.0)
        # Shadow frustum INCLUDES z <= 120 (so z=80 is INSIDE shadow frustum, OUTSIDE main frustum by 31-r!)
        wr64(mem, fr_sub50 + 0xe88, shd_h50); wr32(mem, shd_h50 + 0x1a70, 1); wr64(mem, shd_h50 + 0x1a78, shd_a50)
        wr64(mem, shd_a50 + 0x378, shd_f50); wr32(mem, shd_f50 + 0x438, 1)
        wrf32(mem, shd_f50 + 0x43c + 0x8, 1.0); wrf32(mem, shd_f50 + 0x43c + 0xc, 120.0)
        def mk_mcull50(base, pz, rad):
            mc = base; act = base + 0xa00; xf = base + 0xe00; mdl = base + 0x1200
            wr32(mem, mc + 0x8f8, 0x000); wr64(mem, mc + 0x48, act); wr64(mem, mc + 0x8a8, mdl)
            wr64(mem, act + 0x68, xf); wrf32(mem, xf + 0x280, pz)
            wrf32(mem, mdl + 0x298, pz); wrf32(mem, mdl + 0x29c, rad)
            return mc
        mc_ev_ok  = mk_mcull50(0x40000, 80.0, 10.0)  # r=10<=16, dist=80>48, outside main by 21u -> bypass shadow!
        mc_ev_big = mk_mcull50(0x42000, 80.0, 18.0)  # r=18>16 -> shadow frustum blocks!
        mc_ev_cls = mk_mcull50(0x44000, 48.0,  2.0)  # dist=48<=48 -> shadow frustum blocks!
        for _ in range(9):
            f_w50 += 1; lib.acnh_perf_on_frame_end(f_w50, 950, 38_000_000)
            for mcv in (mc_ev_ok, mc_ev_big, mc_ev_cls):
                lib.mock_set_mcull_ret(0x55); c50.x[0] = mcv; lib.acnh_perf_gate_model_cull(ctypes.byref(c50))
        sk_ok = sk_big = sk_cls = 0
        for _ in range(12):
            f_w50 += 1; lib.acnh_perf_on_frame_end(f_w50, 950, 38_000_000)
            for mcv, nm in ((mc_ev_ok, "ok"), (mc_ev_big, "big"), (mc_ev_cls, "cls")):
                lib.mock_set_mcull_ret(0x55); c50.x[0] = mcv; lib.acnh_perf_gate_model_cull(ctypes.byref(c50))
                if c50.x[0] == 0:
                    if nm == "ok": sk_ok += 1
                    elif nm == "big": sk_big += 1
                    else: sk_cls += 1
        assert sk_ok == 11, f"50c Path-B shadow-bypass >48u r<=16 expected 11/12 skips, got {sk_ok}"
        assert sk_big == 0 and sk_cls == 0, f"50c r>16 ({sk_big}) & <=48u ({sk_cls}) must NOT bypass shadow frustum!"
        # Leaving close-up dialogue (switch to wide cutscene Demo_Opening) MUST invalidate Path-B cache on FRAME 1!
        set_ev_name(b"Demo_Opening")
        assert not lib.acnh_perf_outdoor_dialogue_ev_active()
        f_w50 += 1; lib.acnh_perf_on_frame_end(f_w50, 950, 38_000_000)
        lib.mock_set_mcull_ret(0x55); c50.x[0] = mc_ev_ok; lib.acnh_perf_gate_model_cull(ctypes.byref(c50))
        assert c50.x[0] == 0x55, "50c leaving close-up dialogue MUST invalidate Path-B shadow-bypass cache on frame 1!"
        set_ev_name(b"NNPC_Talk_Sequence")

        # 50d: 0x400 Domino Break (> 45u ONLY; <= 45u & 0x200 shielded!)
        # 1) acnh_perf_should_skip_culled_static_cull_15hz
        cs_far = 0x50000; cs_cls = 0x52000
        for base_cs, px_cs in ((cs_far, 50.0), (cs_cls, 40.0)):
            mc = base_cs; act = base_cs + 0xa00; mdl = base_cs + 0xe00
            wr32(mem, mc + 0x8f8, 0x400); wr64(mem, mc + 0x48, act); wr64(mem, mc + 0x8a8, mdl)
            wr64(mem, act + 0x00, 0x04061de8); wrf32(mem, mdl + 0x244, px_cs)
        sk_cs_far = sk_cs_cls = 0
        for _ in range(12):
            f_w50 += 1; lib.acnh_perf_on_frame_end(f_w50, 950, 38_000_000)
            sk_cs_far += int(lib.acnh_perf_should_skip_culled_static_cull_15hz(mem_ptr, cs_far))
            sk_cs_cls += int(lib.acnh_perf_should_skip_culled_static_cull_15hz(mem_ptr, cs_cls))
        assert sk_cs_far == 8, f"50d culled_static_cull_15hz 0x400 @ 50u expected 8/12 (10Hz), got {sk_cs_far}"
        assert sk_cs_cls == 0, f"50d culled_static_cull_15hz 0x400 @ 40u (<=45u) MUST stay 30Hz (0/12), got {sk_cs_cls}"
        wr32(mem, cs_far + 0x8f8, 0x200)
        assert not lib.acnh_perf_should_skip_culled_static_cull_15hz(mem_ptr, cs_far), "50d main_vis 0x200 must stay 30Hz!"

        # 2) perf_actor_phase_cadence P3 (0x400 & 0x402 @ 50u skip; @ 40u stay 30Hz)
        p3_far = 0x54000; p3_cls = 0x56000
        for base_p3, pz_p3 in ((p3_far, 65.0), (p3_cls, 40.0)):
            act = base_p3; xf = base_p3 + 0x400; mc = base_p3 + 0x800
            wr64(mem, act + 0x00, 0x04061de8); wr32(mem, act + 0x150, 1); wr32(mem, act + 0x15c, 14)
            wr64(mem, act + 0x60, mc); wr64(mem, act + 0x68, xf)
            wrf32(mem, xf + 0x280, pz_p3)  # behind camera (nz=50-pz), dist=65>45 vs 40<=45
            wr32(mem, mc + 0x8f8, 0x402)
        for _ in range(10):
            f_w50 += 1; lib.acnh_perf_on_frame_end(f_w50, 950, 38_000_000)
            lib.acnh_perf_should_skip_actor_phase(mem_ptr, p3_far, 3)
            lib.acnh_perf_should_skip_actor_phase(mem_ptr, p3_cls, 3)
        sk_p3_far = sk_p3_cls = 0
        for _ in range(12):
            f_w50 += 1; lib.acnh_perf_on_frame_end(f_w50, 950, 38_000_000)
            sk_p3_far += int(lib.acnh_perf_should_skip_actor_phase(mem_ptr, p3_far, 3))
            sk_p3_cls += int(lib.acnh_perf_should_skip_actor_phase(mem_ptr, p3_cls, 3))
        assert sk_p3_far == 10, f"50d P3 0x402 @ 65u expected 10/12 (cad 6), got {sk_p3_far}"
        assert sk_p3_cls == 0,  f"50d P3 0x402 @ 40u (<=45u) MUST stay 30Hz (0/12), got {sk_p3_cls}"

        # 3) perf_msync_try_skip Tier 2 (0x400 @ 50u skips; @ 40u stays 30Hz)
        vt_ms50 = 0x58000; xf_vt50 = 0x58400; anim_b50 = 0x58800
        wr64(mem, vt_ms50 + 0x1b8, 0x01044c70); wr64(mem, vt_ms50 + 0x1c0, 0x01044d00)
        wr64(mem, xf_vt50 + 0x188, 0x0102e580); wr64(mem, xf_vt50 + 0x190, 0x010262f0)
        wr32(mem, anim_b50 + 0x48, 1)
        def mk_ms50(base, pz, flg):
            mc = base; xf = base + 0xa00; mdl = base + 0xe00
            wr64(mem, mc + 0x00, vt_ms50); wr64(mem, mc + 0x8a8, mdl); wr32(mem, mc + 0x8f8, flg)
            wr64(mem, xf + 0x00, xf_vt50)
            for o in (0x2a0, 0x2a4, 0x2a8): wrf32(mem, xf + o, 1.0)
            for o in (0x268, 0x26c, 0x270): wrf32(mem, mdl + o, 1.0)
            wrf32(mem, xf + 0x280, pz); wrf32(mem, mdl + 0x264, pz)
            wrf32(mem, mdl + 0x238, 1.0); wrf32(mem, mdl + 0x24c, 1.0); wrf32(mem, mdl + 0x260, 1.0)
            wr64(mem, mdl + 0x50, anim_b50)
            return mc, xf
        ms_far, xff_50 = mk_ms50(0x5a000, 65.0, 0x400)  # dist=65>45 behind cam
        ms_cls, xfc_50 = mk_ms50(0x5c000, 40.0, 0x400)  # dist=40<=45
        for _ in range(9):
            f_w50 += 1; lib.acnh_perf_on_frame_end(f_w50, 950, 38_000_000)
            c50.x[0] = ms_far; c50.x[1] = xff_50; lib.hle_perf_model_sync_transform(ctypes.byref(c50))
            c50.x[0] = ms_cls; c50.x[1] = xfc_50; lib.hle_perf_model_sync_transform(ctypes.byref(c50))
        sk_ms_far = sk_ms_cls = 0
        for _ in range(24):
            f_w50 += 1; lib.acnh_perf_on_frame_end(f_w50, 950, 38_000_000)
            bm = lib.mock_get_msync_calls() + lib.mock_get_calc_mtx_calls()
            c50.x[0] = ms_far; c50.x[1] = xff_50; lib.hle_perf_model_sync_transform(ctypes.byref(c50))
            if (lib.mock_get_msync_calls() + lib.mock_get_calc_mtx_calls()) == bm: sk_ms_far += 1
            bm = lib.mock_get_msync_calls() + lib.mock_get_calc_mtx_calls()
            c50.x[0] = ms_cls; c50.x[1] = xfc_50; lib.hle_perf_model_sync_transform(ctypes.byref(c50))
            if (lib.mock_get_msync_calls() + lib.mock_get_calc_mtx_calls()) == bm: sk_ms_cls += 1
        assert sk_ms_far == 23, f"50d msync T2 0x400 @ 65u expected 23/24 (Wave W4.8 Opt 2 cad 24), got {sk_ms_far}"
        assert sk_ms_cls == 0,  f"50d msync T2 0x400 @ 40u (<=45u) MUST stay 30Hz (0/24), got {sk_ms_cls}"
        lib.acnh_perf_apply_cfg_buf(b"gate_depth_shadow_off=1\n")

        # 50e: B1 >35u & <=35u Hard Shield + Walking Villager 6 Hz & XLink 3 Hz + Villager AS 0x400 >45u!
        assert lib.acnh_perf_b1_midrange_decim_enabled(), "50e B1 must be enabled in close-up outdoor dialogue!"
        b1_p50 = 0x60000; b1_fg50 = 0x61000
        wr64(mem, b1_p50 + 0x00, 0x04061de8); wr32(mem, b1_p50 + 0x150, 1); wr32(mem, b1_p50 + 0x15c, 14)
        wr64(mem, b1_fg50 + 0x00, 0x04060418); wr32(mem, b1_fg50 + 0x150, 1); wr32(mem, b1_fg50 + 0x15c, 18)
        wr32(mem, b1_fg50 + 0x294, 5)  # Active shaking FgActor tree!
        sk_b1_40 = sk_b1_35 = sk_b1_20_off = sk_b1_fg = 0
        for _ in range(10):
            f_w50 += 1; lib.acnh_perf_on_frame_end(f_w50, 950, 38_000_000)
            sk_b1_40     += int(lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, b1_p50,  0x200, 40.0, 0.0))
            sk_b1_35     += int(lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, b1_p50,  0x0,   35.0, 0.0))
            sk_b1_20_off += int(lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, b1_p50,  0x0,   20.0, 0.0))
            sk_b1_fg     += int(lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, b1_fg50, 0x0,   45.0, 0.0))
        assert sk_b1_40 == 5, f"50e B1 >35u (40u) expected 5/10 (15Hz), got {sk_b1_40}"
        assert sk_b1_35 == 0 and sk_b1_20_off == 0, f"50e B1 <=35u (even offscreen!) MUST stay 30Hz (0 skips), got {sk_b1_35}/{sk_b1_20_off}"
        assert sk_b1_fg == 0, f"50e active FgActor MUST stay 30Hz in dialogue B1, got {sk_b1_fg}"

        # Build two strict_safe off-cam walking Villagers (strict_off_cam: z=+65 -> nz=-15 < -12, dist=65>45;
        # and x=+45, z=+20 -> nz=30, vx=45 > 0.85*30+16=41.5, dist=49.2>45; plus close off-cam x=+30,z=0 dist=30<=35):
        def mk_vil50(base, px, pz, walking=True):
            act = base; xf = base + 0x400; nst = base + 0x800; react = base + 0xb00
            xl = base + 0xc00; mdl = base + 0x1000; mc = base + 0x1400; nact = base + 0x6000
            ctypes.memset(mem_ptr + base, 0, 0x11000)
            wr64(mem, act + 0x00, 0x040d58a0); wr64(mem, act + 0x60, mc); wr64(mem, act + 0x68, xf)
            wr64(mem, act + 0x80, xl); wr64(mem, act + 0x2f8, nact); wr64(mem, act + 0x300, nst); wr64(mem, act + 0x310, react)
            wr32(mem, act + 0x150, 1); wr32(mem, act + 0x15c, 6)
            wr64(mem, mc + 0x48, act); wr64(mem, mc + 0x8a8, mdl); wr32(mem, mc + 0x8f8, 0x400)
            wrf32(mem, xf + 0x278, px); wrf32(mem, xf + 0x280, pz)
            wrf32(mem, xf + 0x290, 0.35 if walking else 0.0)
            wrf32(mem, mdl + 0x244, px); wrf32(mem, mdl + 0x264, pz)
            return act, mc, xf, xl
        v_far, vmc_f, vxf_f, vxl_f = mk_vil50(0x70000, 0.0, 65.0, walking=True)   # dist=65>45, strict_off_cam (nz=-15), mc=0x400!
        v_cls, vmc_c, vxf_c, vxl_c = mk_vil50(0x88000, 30.0, 10.0, walking=True)  # dist=31.6<=35 -> 30 Hz shield!
        v_bug = 0xa0000; bxf50 = 0xa0400; bmc50 = 0xa0800; bmdl50 = 0xa1200       # Off-screen bug @ 50u with mc_flags=0x400!
        wr64(mem, bmc50 + 0x00, vt_ms50); wr64(mem, bmc50 + 0x48, v_bug); wr64(mem, bmc50 + 0x8a8, bmdl50)
        wr32(mem, bmc50 + 0x8f8, 0x400)
        wr64(mem, v_bug + 0x00, 0x04061de8); wr32(mem, v_bug + 0x150, 1); wr32(mem, v_bug + 0x15c, 84)
        wr64(mem, v_bug + 0x60, bmc50); wr64(mem, v_bug + 0x68, bxf50); wr64(mem, bxf50 + 0x00, xf_vt50)
        wrf32(mem, bxf50 + 0x280, 65.0); wrf32(mem, bxf50 + 0x290, 0.5); wrf32(mem, bmdl50 + 0x264, 65.0)
        wr64(mem, bmdl50 + 0x50, anim_b50)
        for o in (0x2a0, 0x2a4, 0x2a8): wrf32(mem, bxf50 + o, 1.0)
        for o in (0x268, 0x26c, 0x270): wrf32(mem, bmdl50 + o, 1.0)
        for _ in range(9):
            f_w50 += 1; lib.acnh_perf_on_frame_end(f_w50, 950, 38_000_000)
            c50.x[0] = bmc50; c50.x[1] = bxf50; lib.hle_perf_model_sync_transform(ctypes.byref(c50))
        dt50 = ctypes.c_float(0.0)
        # Align Villager AS on run frame first
        for _ in range(6):
            f_w50 += 1; lib.acnh_perf_on_frame_end(f_w50, 950, 38_000_000)
            if not lib.acnh_perf_villager_as_conserved_dt(mem_ptr, v_far, 0x400, 1.0/30.0, ctypes.byref(dt50)):
                break
        sk_v_bg = sk_v_as = sk_v_xl = sk_v_cls = sk_bug_ms = 0
        for step_50e in range(15):
            f_w50 += 1; lib.acnh_perf_on_frame_end(f_w50, 950, 38_000_000)
            wrf32(mem, bxf50 + 0x280, 65.0 + 0.05 * step_50e)  # actively moving bug -> tests perf_msync_bug_fish_offscreen_skip directly
            sk_v_bg  += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, v_far, 0x400, False))
            sk_v_as  += int(lib.acnh_perf_villager_as_conserved_dt(mem_ptr, v_far, 0x400, 1.0/30.0, ctypes.byref(dt50)))
            sk_v_cls += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, v_cls, 0x0, False))
            bm = lib.mock_get_msync_calls() + lib.mock_get_calc_mtx_calls()
            c50.x[0] = bmc50; c50.x[1] = bxf50; lib.hle_perf_model_sync_transform(ctypes.byref(c50))
            if (lib.mock_get_msync_calls() + lib.mock_get_calc_mtx_calls()) == bm: sk_bug_ms += 1
        for _ in range(10):
            f_w50 += 1; lib.acnh_perf_on_frame_end(f_w50, 950, 38_000_000)
            sk_v_xl += int(lib.acnh_perf_should_throttle_offscreen_npc_xlink(mem_ptr, v_far, 0x400))
        assert sk_v_bg == 12, f"50e walking off-cam Villager >35u expected 6Hz (12/15), got {sk_v_bg}"
        assert sk_v_as == 12, f"50e Villager AS 0x400 >45u expected 6Hz (12/15), got {sk_v_as}"
        assert sk_v_xl == 9,  f"50e off-cam Villager XLink >35u expected 3Hz (9/10), got {sk_v_xl}"
        assert sk_v_cls == 0, f"50e walking Villager <=35u MUST stay 30Hz (0/15), got {sk_v_cls}"
        assert sk_bug_ms == 12, f"50e Bug msync 0x400 >45u expected 6Hz (12/15), got {sk_bug_ms}"
        # Speaking/emoting shield (!strict_safe) -> immediately 0 skips even at 65u!
        wr32(mem, vmc_f + 0xb9c, 1)  # TalkMouth active!
        for _ in range(6):
            f_w50 += 1; lib.acnh_perf_on_frame_end(f_w50, 950, 38_000_000)
            assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, v_far, 0x400, False), "50e speaking Villager MUST stay 30Hz!"
            assert not lib.acnh_perf_should_throttle_offscreen_npc_xlink(mem_ptr, v_far, 0x400), "50e speaking XLink MUST stay 30Hz!"
        wr32(mem, vmc_f + 0xb9c, 0)
        print("[PASS] Test 50: Wave W2 Close-Up Outdoor Dialogue (3-layer predicate + 28 deny-list + wide-cam/rollback + shadow/0x400/>35u actor/villager + hard shields)")

        # =====================================================================
        # Test 51: Wave W2 mcull Path-C->B Promotion + WorldCurve Horizon Plane
        #          (0x0173ca00) + msync Off-Screen & >40u Wind Trim + Precomp
        #          Small-Prop Parity + 0x020410c0 Early-Out
        # =====================================================================
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        lib.mock_set_harness_core(1)
        ctypes.memset(mem_ptr, 0, 0x1c0000)
        c51 = make_cpu()
        f_w51 = 0
        for _ in range(45):
            f_w51 += 1
            lib.acnh_perf_on_frame_end(f_w51, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0,
                                             1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        assert lib.acnh_perf_dense_island_active() and lib.acnh_perf_get_cpu_gov_level() == 3

        # Prime DepthShadow draw (opt-in depth_shadow_off=1 -> clean_off=True) AND WorldAoMap draw (worldao_skipped=True)!
        lib.acnh_perf_apply_cfg_buf(b"depth_shadow_off=1\n")
        ds51 = 0x10000; casc51 = 0x10800; wao51 = 0x11000; wpos51 = 0x11800
        wr32(mem, ds51 + 0x238, 1); wr32(mem, ds51 + 0x370, 1); wr64(mem, ds51 + 0x378, casc51)
        c51.x[0] = ds51; c51.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c51))
        c51.x[0] = wao51; c51.x[1] = wpos51; lib.hle_perf_worldao_set_center(ctypes.byref(c51))
        c51.x[0] = wao51; lib.hle_perf_worldao_draw_impl(ctypes.byref(c51))
        assert lib.acnh_perf_depth_shadow_clean_off_active() and lib.acnh_perf_is_worldao_skipped()

        # Setup frustum manager + WorldCurve warp h78 at 0x21000
        fr_sp51 = 0x20000; fr_mgr51 = 0x20100; fr_sub51 = 0x22000; h78_51 = 0x21000
        wr64(mem, 0x0000f008, fr_sp51); wr64(mem, fr_sp51, fr_mgr51)
        wr64(mem, fr_mgr51 + 0x58, fr_sub51); wr64(mem, fr_mgr51 + 0x78, h78_51)
        fm51 = fr_sub51 + 0x138
        wrf32(mem, fm51 + 0x00, 1.0); wrf32(mem, fm51 + 0x14, 1.0); wrf32(mem, fm51 + 0x28, 1.0); wrf32(mem, fm51 + 0x2c, -50.0)
        wrf32(mem, fm51 + 0xe0, 1.0); wrf32(mem, fm51 + 0xe4, 500.0)

        # 51a: Path-C -> Path-B promotion when clean_off && worldao_skipped!
        mc_p51 = 0x30000; act_p51 = 0x30a00; xf_p51 = 0x30e00; mdl_p51 = 0x31200
        wr32(mem, mc_p51 + 0x8f8, 0x400); wr64(mem, mc_p51 + 0x48, act_p51); wr64(mem, mc_p51 + 0x8a8, mdl_p51)
        wr64(mem, act_p51 + 0x68, xf_p51); wrf32(mem, xf_p51 + 0x280, 80.0)  # z=80 -> outside main by 29u!
        wrf32(mem, mdl_p51 + 0x298, 80.0); wrf32(mem, mdl_p51 + 0x29c, 2.0)
        # First verify rollback mcull_path_c_promote=0 keeps legacy Path-C (10 Hz, returning x0 == 1) on stale 0x400:
        lib.acnh_perf_apply_cfg_buf(b"mcull_path_c_promote=0\n")
        for _ in range(9):
            f_w51 += 1; lib.acnh_perf_on_frame_end(f_w51, 950, 38_000_000)
            lib.mock_set_mcull_ret(0x55); c51.x[0] = mc_p51; lib.acnh_perf_gate_model_cull(ctypes.byref(c51))
        pc_rb51 = 0
        for _ in range(12):
            f_w51 += 1; lib.acnh_perf_on_frame_end(f_w51, 950, 38_000_000)
            lib.mock_set_mcull_ret(0x55); c51.x[0] = mc_p51; lib.acnh_perf_gate_model_cull(ctypes.byref(c51))
            if c51.x[0] == 1: pc_rb51 += 1
        assert pc_rb51 == 10, f"51a mcull_path_c_promote=0 static-cam Path-C rollback expected 10/12 (5Hz cad6) skips, got {pc_rb51}"
        # Now enable default mcull_path_c_promote=1 with clean_off && worldao_skipped:
        # Path C is DISABLED -> forces orig(c) (returns 0x55) so hle_game_01044e20 clears stale 0x400!
        lib.acnh_perf_apply_cfg_buf(b"mcull_path_c_promote=1\n")
        for _ in range(4):
            f_w51 += 1; lib.acnh_perf_on_frame_end(f_w51, 950, 38_000_000)
            lib.mock_set_mcull_ret(0x55); c51.x[0] = mc_p51; lib.acnh_perf_gate_model_cull(ctypes.byref(c51))
            assert c51.x[0] == 0x55, "51a Path-C->B promotion MUST disable Path-C and call orig(c) while 0x400 stale!"
        # Simulate hle_game_01044e20 clearing stale 0x400 -> 0x000: immediately promotes to Path-B O(1) cache (x0 == 0)!
        wr32(mem, mc_p51 + 0x8f8, 0x000)
        pb_sk51 = 0
        for _ in range(12):
            f_w51 += 1; lib.acnh_perf_on_frame_end(f_w51, 950, 38_000_000)
            lib.mock_set_mcull_ret(0x55); c51.x[0] = mc_p51; lib.acnh_perf_gate_model_cull(ctypes.byref(c51))
            if c51.x[0] == 0: pb_sk51 += 1
        assert pb_sk51 == 11, f"51a promoted Path-B expected 11/12 O(1) skips (cad 12), got {pb_sk51}"

        # 51b: Exact Conservative WorldCurve Horizon Plane (0x0173ca00) in perf_mcull_sphere_outside_main_frustum_ex
        # Sphere at (0, -40, -100), r=2.0 -> INSIDE all 6 main frustum planes (nz=150 in [1,500], vx=0, vy=-40)!
        # Set h78: blend=1.0, curve_deg=1.0 (R~=9167 -> slight curve: mz~=-100, my~=-40.55),
        #          z_gate=-60.0 (mz+r=-98 < -60 -> z_gate-mz=40), plane=(0, 1, 0, dist=0) -> d=my~=-40.55,
        #          h_clr = min(40, 40.55) - 2.0 = 38.0 >= 12.0 -> Path B proves outside & skips!
        wrf32(mem, h78_51 + 0x38, 0.0)     # z_off
        wrf32(mem, h78_51 + 0x3c, 1.0)     # blend > 0
        wrf32(mem, h78_51 + 0x40, 1.0)     # curve_deg
        wrf32(mem, h78_51 + 0x58, -60.0)   # z_gate
        wrf32(mem, h78_51 + 0x60, 0.0); wrf32(mem, h78_51 + 0x64, 1.0); wrf32(mem, h78_51 + 0x68, 0.0); wrf32(mem, h78_51 + 0x6c, 0.0)
        mc_h51 = 0x34000; act_h51 = 0x34a00; xf_h51 = 0x34e00; mdl_h51 = 0x35200
        wr32(mem, mc_h51 + 0x8f8, 0x000); wr64(mem, mc_h51 + 0x48, act_h51); wr64(mem, mc_h51 + 0x8a8, mdl_h51)
        wr64(mem, act_h51 + 0x68, xf_h51)
        wrf32(mem, xf_h51 + 0x27c, -40.0); wrf32(mem, xf_h51 + 0x280, -100.0)
        wrf32(mem, mdl_h51 + 0x294, -40.0); wrf32(mem, mdl_h51 + 0x298, -100.0); wrf32(mem, mdl_h51 + 0x29c, 2.0)
        for _ in range(9):
            f_w51 += 1; lib.acnh_perf_on_frame_end(f_w51, 950, 38_000_000)
            lib.mock_set_mcull_ret(0x55); c51.x[0] = mc_h51; lib.acnh_perf_gate_model_cull(ctypes.byref(c51))
        hz_sk51 = 0
        for _ in range(12):
            f_w51 += 1; lib.acnh_perf_on_frame_end(f_w51, 950, 38_000_000)
            lib.mock_set_mcull_ret(0x55); c51.x[0] = mc_h51; lib.acnh_perf_gate_model_cull(ctypes.byref(c51))
            if c51.x[0] == 0: hz_sk51 += 1
        assert hz_sk51 == 11, f"51b WorldCurve horizon plane culled sphere expected 11/12 skips, got {hz_sk51}"
        # Conservative guards (bump cam_cut_epoch by fresh scene or cam jump? Use distinct pos to clear pos_ent proof!):
        for guard_lbl, mut in (
            ("blend=0",      lambda: wrf32(mem, h78_51 + 0x3c, 0.0)),
            ("z_gate=-105",  lambda: wrf32(mem, h78_51 + 0x58, -105.0)),
            ("non_unit_n",   lambda: wrf32(mem, h78_51 + 0x64, 2.0)),
            ("d>=0_above",   lambda: wrf32(mem, h78_51 + 0x6c, -100.0)),
            ("rollback_0",   lambda: lib.acnh_perf_apply_cfg_buf(b"mcull_horizon_cull=0\n")),
        ):
            wrf32(mem, h78_51 + 0x3c, 1.0); wrf32(mem, h78_51 + 0x58, -60.0)
            wrf32(mem, h78_51 + 0x64, 1.0); wrf32(mem, h78_51 + 0x6c, 0.0)
            lib.acnh_perf_apply_cfg_buf(b"mcull_horizon_cull=1\n")
            # Clear proved cache via 1-frame pos nudge then re-seed:
            wrf32(mem, xf_h51 + 0x278, 1.0); f_w51 += 1; lib.acnh_perf_on_frame_end(f_w51, 950, 38_000_000)
            c51.x[0] = mc_h51; lib.acnh_perf_gate_model_cull(ctypes.byref(c51))
            wrf32(mem, xf_h51 + 0x278, 0.0); f_w51 += 1; lib.acnh_perf_on_frame_end(f_w51, 950, 38_000_000)
            c51.x[0] = mc_h51; lib.acnh_perf_gate_model_cull(ctypes.byref(c51))
            mut()
            g_sk = 0
            for _ in range(4):
                f_w51 += 1; lib.acnh_perf_on_frame_end(f_w51, 950, 38_000_000)
                lib.mock_set_mcull_ret(0x55); c51.x[0] = mc_h51; lib.acnh_perf_gate_model_cull(ctypes.byref(c51))
                if c51.x[0] == 0: g_sk += 1
            assert g_sk == 0, f"51b horizon guard {guard_lbl} MUST NOT skip (got {g_sk}/4)"
        lib.acnh_perf_apply_cfg_buf(b"mcull_horizon_cull=1\n")

        # 51c: msync Rank #6 Off-Screen (12->24 >45u, near <=14u cad 4) & Tier-2B Visible >40u (10Hz->6Hz) + Active FgActor Shield!
        vt_m51 = 0x40000; xf_vt51 = 0x40400; anim_51 = 0x40800
        wr64(mem, vt_m51 + 0x1b8, 0x01044c70); wr64(mem, vt_m51 + 0x1c0, 0x01044d00)
        wr64(mem, xf_vt51 + 0x188, 0x0102e580); wr64(mem, xf_vt51 + 0x190, 0x010262f0)
        wr32(mem, anim_51 + 0x48, 1)
        def mk_ms51(base, vt_a, pid, px, pz, flg, fg_active=False):
            mc = base; act = base + 0xa00; xf = base + 0xe00; mdl = base + 0x1200
            ctypes.memset(mem_ptr + base, 0, 0x1600)
            wr64(mem, mc + 0x00, vt_m51); wr64(mem, mc + 0x48, act); wr64(mem, mc + 0x8a8, mdl); wr32(mem, mc + 0x8f8, flg)
            wr64(mem, act + 0x00, vt_a); wr32(mem, act + 0x150, 1); wr32(mem, act + 0x15c, pid)
            wr64(mem, act + 0x60, mc); wr64(mem, act + 0x68, xf)
            if fg_active: wr32(mem, act + 0x294, 5)
            wr64(mem, xf + 0x00, xf_vt51)
            for o in (0x2a0, 0x2a4, 0x2a8): wrf32(mem, xf + o, 1.0)
            for o in (0x268, 0x26c, 0x270): wrf32(mem, mdl + o, 1.0)
            wrf32(mem, xf + 0x278, px); wrf32(mem, xf + 0x280, pz)
            wrf32(mem, mdl + 0x244, px); wrf32(mem, mdl + 0x264, pz)
            wrf32(mem, mdl + 0x238, 1.0); wrf32(mem, mdl + 0x24c, 1.0); wrf32(mem, mdl + 0x260, 1.0)
            wr64(mem, mdl + 0x50, anim_51)
            return mc, xf
        # Off-screen Tier-2 cases (main_vis==0):
        t2_far50  = mk_ms51(0x44000, 0x04061de8, 14,  0.0, 65.0, 0x000)        # >45u -> cad 24 (23/24 skips)
        t2_mid30  = mk_ms51(0x46000, 0x04061de8, 14, 30.0, 10.0, 0x000)        # 14..45u (31.6u) -> cad 12 (22/24) or cad 10 (off_cam=False -> 10)
        t2_near10 = mk_ms51(0x48000, 0x04061de8, 14,  0.0, 10.0, 0x000)        # <=14u off-screen -> cad 4 (18/24 skips)
        t2_fg_act = mk_ms51(0x4a000, 0x04060418, 18,  0.0, 65.0, 0x000, True)  # Active FgActor -> 0/24 skips (30Hz!)
        t2_tool   = mk_ms51(0x4c000, 0x04060000, 157, 0.0, 10.0, 0x000)        # Tool (pid=157) <=14u -> 0/24 skips!
        # Visible Tier-2B cases (main_vis==1):
        t2b_12  = mk_ms51(0x50000, 0x04061de8, 14, 12.0, 0.0, 0x202)           # <=14u -> 30 Hz (0/30 skips)
        t2b_20  = mk_ms51(0x52000, 0x04061de8, 14, 20.0, 0.0, 0x202)           # 14..24u -> 15 Hz (15/30 skips)
        t2b_35  = mk_ms51(0x54000, 0x04061de8, 14, 35.0, 0.0, 0x202)           # 24..40u -> 10 Hz (20/30 skips)
        t2b_45  = mk_ms51(0x56000, 0x04061de8, 14, 45.0, 0.0, 0x202)           # >40u -> 6 Hz (24/30 skips!)
        t2b_fg  = mk_ms51(0x58000, 0x04060418, 18, 45.0, 0.0, 0x202, True)     # Active FgActor @ 45u -> 30 Hz (0/30 skips!)
        all_ms51 = (
            ("t2_far50", t2_far50), ("t2_near10", t2_near10), ("t2_fg_act", t2_fg_act), ("t2_tool", t2_tool),
            ("t2b_12", t2b_12), ("t2b_20", t2b_20), ("t2b_35", t2b_35), ("t2b_45", t2b_45), ("t2b_fg", t2b_fg),
        )
        for _ in range(9):
            f_w51 += 1; lib.acnh_perf_on_frame_end(f_w51, 950, 38_000_000)
            for _, (mci, xfi) in all_ms51:
                c51.x[0] = mci; c51.x[1] = xfi; lib.hle_perf_model_sync_transform(ctypes.byref(c51))
        # Measure Tier-2 over 24 frames:
        sk_t2_51 = {k: 0 for k in ("t2_far50", "t2_near10", "t2_fg_act", "t2_tool")}
        for _ in range(24):
            f_w51 += 1; lib.acnh_perf_on_frame_end(f_w51, 950, 38_000_000)
            for k in sk_t2_51:
                mci, xfi = dict(all_ms51)[k]
                bm = lib.mock_get_msync_calls() + lib.mock_get_calc_mtx_calls()
                c51.x[0] = mci; c51.x[1] = xfi; lib.hle_perf_model_sync_transform(ctypes.byref(c51))
                if (lib.mock_get_msync_calls() + lib.mock_get_calc_mtx_calls()) == bm: sk_t2_51[k] += 1
        assert sk_t2_51["t2_far50"]  == 23, f"51c T2 >45u expected 23/24 (cad 24), got {sk_t2_51['t2_far50']}"
        assert sk_t2_51["t2_near10"] == 18, f"51c T2 <=14u off-screen expected 18/24 (cad 4), got {sk_t2_51['t2_near10']}"
        assert sk_t2_51["t2_fg_act"] == 0,  f"51c active FgActor MUST stay 30Hz (0/24), got {sk_t2_51['t2_fg_act']}"
        assert sk_t2_51["t2_tool"]   == 0,  f"51c Tool pid=157 <=14u MUST stay 30Hz (0/24), got {sk_t2_51['t2_tool']}"
        # Measure Tier-2B over 30 frames (LCM of 2, 3, 5 = 30):
        sk_t2b_51 = {k: 0 for k in ("t2b_12", "t2b_20", "t2b_35", "t2b_45", "t2b_fg")}
        for _ in range(30):
            f_w51 += 1; lib.acnh_perf_on_frame_end(f_w51, 950, 38_000_000)
            for k in sk_t2b_51:
                mci, xfi = dict(all_ms51)[k]
                bm = lib.mock_get_msync_calls() + lib.mock_get_calc_mtx_calls()
                c51.x[0] = mci; c51.x[1] = xfi; lib.hle_perf_model_sync_transform(ctypes.byref(c51))
                if (lib.mock_get_msync_calls() + lib.mock_get_calc_mtx_calls()) == bm: sk_t2b_51[k] += 1
        assert sk_t2b_51["t2b_12"] == 0,  f"51c T2B <=14u MUST stay 30Hz (0/30), got {sk_t2b_51['t2b_12']}"
        assert sk_t2b_51["t2b_20"] == 15, f"51c T2B 14..24u MUST stay 15Hz (15/30), got {sk_t2b_51['t2b_20']}"
        assert sk_t2b_51["t2b_35"] == 20, f"51c T2B 24..40u MUST stay 10Hz (20/30), got {sk_t2b_51['t2b_35']}"
        assert sk_t2b_51["t2b_45"] == 24, f"51c T2B >40u expected 6Hz (24/30), got {sk_t2b_51['t2b_45']}"
        assert sk_t2b_51["t2b_fg"] == 0,  f"51c T2B active FgActor @ 45u MUST stay 30Hz (0/30), got {sk_t2b_51['t2b_fg']}"
        # Rollback msync_far_trim=0 reverts far50 (23->22), near10 (18->0), and t2b_45 (24->20)!
        lib.acnh_perf_apply_cfg_buf(b"msync_far_trim=0\n")
        assert not lib.mock_get_msync_far_trim()
        rb_far = rb_near = rb_45 = 0
        for _ in range(24):
            f_w51 += 1; lib.acnh_perf_on_frame_end(f_w51, 950, 38_000_000)
            for tag_r, (mci, xfi) in (("f", t2_far50), ("n", t2_near10)):
                bm = lib.mock_get_msync_calls() + lib.mock_get_calc_mtx_calls()
                c51.x[0] = mci; c51.x[1] = xfi; lib.hle_perf_model_sync_transform(ctypes.byref(c51))
                if (lib.mock_get_msync_calls() + lib.mock_get_calc_mtx_calls()) == bm:
                    if tag_r == "f": rb_far += 1
                    else: rb_near += 1
        for _ in range(30):
            f_w51 += 1; lib.acnh_perf_on_frame_end(f_w51, 950, 38_000_000)
            bm = lib.mock_get_msync_calls() + lib.mock_get_calc_mtx_calls()
            c51.x[0] = t2b_45[0]; c51.x[1] = t2b_45[1]; lib.hle_perf_model_sync_transform(ctypes.byref(c51))
            if (lib.mock_get_msync_calls() + lib.mock_get_calc_mtx_calls()) == bm: rb_45 += 1
        assert rb_far == 22,  f"51c msync_far_trim=0 rollback far50 expected 22/24 (cad 12), got {rb_far}"
        assert rb_near == 0,  f"51c msync_far_trim=0 rollback near10 expected 0/24 (30Hz), got {rb_near}"
        assert rb_45 == 20,   f"51c msync_far_trim=0 rollback t2b_45 expected 20/30 (10Hz), got {rb_45}"
        lib.acnh_perf_apply_cfg_buf(b"msync_far_trim=1\n")

        # 51d: acnh_perf_should_cull_small_prop_precomp 100% parity with acnh_perf_should_cull_small_prop!
        # Frustum at fm51 has cam eye=(0,0,50), at=(0,0,0), cam_dist=50.0, side planes=0 (no edge grazing), far=500.0:
        # So for (cx, 0, cz): vx=cx, vy=0, nz=50-cz, dz=nz-50=-cz, dist_at_sq=cx*cx+cz*cz!
        for cpu_gov_mode in (b"cpu_governor=1\n", b"cpu_governor=0\n"):
            lib.acnh_perf_apply_cfg_buf(cpu_gov_mode)
            for cx_p in (0.0, 20.0, 46.0):
                for cz_p in (-10.0, -25.0, -34.0, -35.0, -44.0, -45.0, -46.0, -54.0, -55.0, -64.0, -65.0, -70.0, -80.0):
                    nz_p = 50.0 - cz_p
                    dz_p = -cz_p
                    d2_p = cx_p * cx_p + cz_p * cz_p
                    for spr_p in (0.0, 2.0, 2.4, 3.0, 3.8, 4.5, 5.5, 5.827, 7.071, 8.0):
                        ref_cull = lib.acnh_perf_should_cull_small_prop(mem_ptr, fm51, cx_p, 0.0, cz_p, spr_p)
                        pre_cull = lib.acnh_perf_should_cull_small_prop_precomp(spr_p, nz_p, dz_p, d2_p)
                        assert ref_cull == pre_cull, (
                            f"51d precomp parity MISMATCH ({cpu_gov_mode.strip()} cx={cx_p} cz={cz_p} spr={spr_p}): "
                            f"ref={ref_cull} vs precomp={pre_cull}"
                        )
        # NaN/Inf safety on precomp helper:
        assert not lib.acnh_perf_should_cull_small_prop_precomp(float("nan"), 100.0, 50.0, 3000.0)
        assert not lib.acnh_perf_should_cull_small_prop_precomp(2.0, float("inf"), 50.0, 3000.0)
        lib.acnh_perf_apply_cfg_buf(b"cpu_governor=1\n")

        # 51e: 0x020410c0 fast early-out when gate_sound_atten=false (0 skips, 100% passthrough!)
        assert not lib.mock_get_gate_sound_atten()
        s_pre51 = lib.mock_get_sound_calls()
        c51.x[0] = 0x60000; c51.x[1] = 0x60100
        for _ in range(6):
            lib.acnh_perf_gate_sound_atten(ctypes.byref(c51))
        assert lib.mock_get_sound_calls() == s_pre51 + 6, "51e 0x020410c0 early-out must run orig 6/6 when disabled!"
        print("[PASS] Test 51: Wave W2 mcull Path-C->B promotion + WorldCurve horizon plane (0x0173ca00) + msync Rank #6 (24/4/6Hz + active FgActor shield + rollback) + precomp small-prop 100% parity + 0x020410c0 early-out")

        # ---- Test 52: Wave W1.3 Non-3D Exit Hysteresis (enter>=55, exit<50) & 30-Frame Debounce ----
        # 52a: Full cDeparture oscillation trace (draws = 597 -> warmup drains -> 22x25f -> 224 -> 52x10f ->
        #      613 -> 19x25f -> 54x10f -> 72): warmup_remaining stays 0, was_in_3d stays True, scene_epoch
        #      stays unchanged, and cpu_ema_ms stays uncorrupted across transient low-draw frames!
        lib.mock_reset()
        lib.acnh_perf_init()
        f52 = 0
        for _ in range(15):
            f52 += 1
            lib.acnh_perf_on_frame_end(f52, 597, 36_000_000)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.warmup_remaining == 0, f"52a warmup failed to drain: {st.warmup_remaining}"
        assert lib.acnh_perf_test_was_in_3d(), "52a expected was_in_3d == True after draws=597!"
        assert lib.acnh_perf_test_non_3d_streak() == 0
        assert st.cpu_ema_ms > 35.0 and st.pressure > 0.9
        ep52_0 = lib.acnh_perf_get_scene_epoch()
        ema52_0 = st.cpu_ema_ms
        pres52_0 = st.pressure

        # 22 x 25f (map-gen wait at cheap 4ms): held in 3D, warmup=0, scene_epoch & cpu_ema_ms uncorrupted!
        for k in range(1, 26):
            f52 += 1
            lib.acnh_perf_on_frame_end(f52, 22, 4_000_000)
            lib.acnh_perf_get_stats(ctypes.byref(st))
            assert st.warmup_remaining == 0, f"52a draws=22 f#{k} falsely reset warmup={st.warmup_remaining}!"
            assert lib.acnh_perf_test_was_in_3d(), f"52a draws=22 f#{k} falsely exited 3D!"
            assert lib.acnh_perf_test_non_3d_streak() == k, f"52a streak mismatch on f#{k}: {lib.acnh_perf_test_non_3d_streak()}"
            assert lib.acnh_perf_get_scene_epoch() == ep52_0, f"52a draws=22 f#{k} bumped scene_epoch!"
            assert abs(st.cpu_ema_ms - ema52_0) < 1e-5, f"52a draws=22 f#{k} polluted cpu_ema_ms: {st.cpu_ema_ms} vs {ema52_0}"
            assert abs(st.pressure - pres52_0) < 1e-5, f"52a draws=22 f#{k} polluted pressure: {st.pressure} vs {pres52_0}"
            assert st.last_frame_draws == 22

        # 224 x 1f: clears non_3d_streak to 0 and continues normally
        f52 += 1
        lib.acnh_perf_on_frame_end(f52, 224, 36_000_000)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.warmup_remaining == 0 and lib.acnh_perf_test_was_in_3d()
        assert lib.acnh_perf_test_non_3d_streak() == 0
        assert lib.acnh_perf_get_scene_epoch() == ep52_0
        assert abs(st.cpu_ema_ms - ema52_0) < 1e-4

        # 52 x 10f (Airport/cDeparture steady hysteresis band 50..54): stays in 3D, streak=0, no reset!
        for k in range(10):
            f52 += 1
            lib.acnh_perf_on_frame_end(f52, 52, 36_000_000)
            lib.acnh_perf_get_stats(ctypes.byref(st))
            assert st.warmup_remaining == 0 and lib.acnh_perf_test_was_in_3d()
            assert lib.acnh_perf_test_non_3d_streak() == 0
            assert lib.acnh_perf_get_scene_epoch() == ep52_0
            assert abs(st.cpu_ema_ms - ema52_0) < 1e-4

        # 613 x 1f
        f52 += 1
        lib.acnh_perf_on_frame_end(f52, 613, 36_000_000)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.warmup_remaining == 0 and lib.acnh_perf_test_was_in_3d()
        assert lib.acnh_perf_test_non_3d_streak() == 0 and lib.acnh_perf_get_scene_epoch() == ep52_0

        # 19 x 25f (second transient dip at cheap 3ms): held in 3D, cpu_ema_ms uncorrupted!
        for k in range(1, 26):
            f52 += 1
            lib.acnh_perf_on_frame_end(f52, 19, 3_000_000)
            lib.acnh_perf_get_stats(ctypes.byref(st))
            assert st.warmup_remaining == 0 and lib.acnh_perf_test_was_in_3d()
            assert lib.acnh_perf_test_non_3d_streak() == k
            assert lib.acnh_perf_get_scene_epoch() == ep52_0
            assert abs(st.cpu_ema_ms - ema52_0) < 1e-4, f"52a draws=19 f#{k} polluted cpu_ema_ms: {st.cpu_ema_ms}"

        # 54 x 10f (hysteresis band 50..54): clears streak=0, stays in 3D, no reset!
        for k in range(10):
            f52 += 1
            lib.acnh_perf_on_frame_end(f52, 54, 36_000_000)
            lib.acnh_perf_get_stats(ctypes.byref(st))
            assert st.warmup_remaining == 0 and lib.acnh_perf_test_was_in_3d()
            assert lib.acnh_perf_test_non_3d_streak() == 0
            assert lib.acnh_perf_get_scene_epoch() == ep52_0
            assert abs(st.cpu_ema_ms - ema52_0) < 1e-4

        # 72 x 1f: steady Airport/3D frame
        f52 += 1
        lib.acnh_perf_on_frame_end(f52, 72, 36_000_000)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.warmup_remaining == 0 and lib.acnh_perf_test_was_in_3d()
        assert lib.acnh_perf_test_non_3d_streak() == 0
        assert lib.acnh_perf_get_scene_epoch() == ep52_0
        assert abs(st.cpu_ema_ms - ema52_0) < 1e-4

        # 52b: Genuine loading screen (draws=41 for 30 consecutive frames):
        #      Frames 1..29 stay held; frame 30 resets was_in_3d=False, warmup=10, cpu_ema=0, pressure=0, bumps epoch!
        for k in range(1, 30):
            f52 += 1
            lib.acnh_perf_on_frame_end(f52, 41, 6_000_000)
            lib.acnh_perf_get_stats(ctypes.byref(st))
            assert lib.acnh_perf_test_was_in_3d() and st.warmup_remaining == 0
            assert lib.acnh_perf_test_non_3d_streak() == k
            assert lib.acnh_perf_get_scene_epoch() == ep52_0
            assert abs(st.cpu_ema_ms - ema52_0) < 1e-4
        f52 += 1
        lib.acnh_perf_on_frame_end(f52, 41, 6_000_000)  # 30th consecutive low-draw frame -> RESET!
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert not lib.acnh_perf_test_was_in_3d(), "52b 30th draws=41 frame must clear was_in_3d!"
        assert lib.acnh_perf_test_non_3d_streak() == 0
        assert st.warmup_remaining == 10, f"52b expected warmup=10, got {st.warmup_remaining}"
        assert st.cpu_ema_ms == 0.0 and st.pressure == 0.0
        assert lib.acnh_perf_get_scene_epoch() != ep52_0, "52b 30th draws=41 frame must bump scene_epoch!"
        # Re-entry hysteresis while !was_in_3d: draws=52/54 stay non-3D (< enter_thr=55); draws=55 enters 3D!
        for d_lo in (52, 54):
            f52 += 1
            lib.acnh_perf_on_frame_end(f52, d_lo, 36_000_000)
            lib.acnh_perf_get_stats(ctypes.byref(st))
            assert not lib.acnh_perf_test_was_in_3d() and st.warmup_remaining == 10
        f52 += 1
        lib.acnh_perf_on_frame_end(f52, 55, 36_000_000)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert lib.acnh_perf_test_was_in_3d() and st.warmup_remaining == 10

        # 52c: Blank/black loading frame (draws=0 for 1 frame) -> immediate reset!
        for _ in range(15):
            f52 += 1
            lib.acnh_perf_on_frame_end(f52, 597, 36_000_000)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert lib.acnh_perf_test_was_in_3d() and st.warmup_remaining == 0 and st.cpu_ema_ms > 30.0
        ep52_c = lib.acnh_perf_get_scene_epoch()
        f52 += 1
        lib.acnh_perf_on_frame_end(f52, 0, 5_000_000)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert not lib.acnh_perf_test_was_in_3d(), "52c draws=0 must immediately reset was_in_3d!"
        assert lib.acnh_perf_test_non_3d_streak() == 0
        assert st.warmup_remaining == 10 and st.cpu_ema_ms == 0.0 and st.pressure == 0.0
        assert lib.acnh_perf_get_scene_epoch() != ep52_c, "52c draws=0 must bump scene_epoch!"

        # 52d: Explicit scene reset (acnh_perf_notify_scene_change) -> immediate reset even mid-debounce!
        for _ in range(15):
            f52 += 1
            lib.acnh_perf_on_frame_end(f52, 597, 36_000_000)
        for _ in range(10):
            f52 += 1
            lib.acnh_perf_on_frame_end(f52, 22, 4_000_000)
        assert lib.acnh_perf_test_was_in_3d() and lib.acnh_perf_test_non_3d_streak() == 10
        ep52_d = lib.acnh_perf_get_scene_epoch()
        lib.acnh_perf_notify_scene_change()
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert not lib.acnh_perf_test_was_in_3d(), "52d acnh_perf_notify_scene_change must clear was_in_3d!"
        assert lib.acnh_perf_test_non_3d_streak() == 0
        assert st.warmup_remaining == 10 and st.cpu_ema_ms == 0.0 and st.pressure == 0.0
        assert lib.acnh_perf_get_scene_epoch() != ep52_d, "52d acnh_perf_notify_scene_change must bump scene_epoch!"

        # 52e: Custom scene_3d_draw_threshold respected (both < 50 and > 55)
        lib.acnh_perf_init()
        lib.mock_set_scene_3d_draw_threshold(40)
        lib.acnh_perf_on_frame_end(1, 39, 36_000_000)
        assert not lib.acnh_perf_test_was_in_3d()
        lib.acnh_perf_on_frame_end(2, 40, 36_000_000)
        assert lib.acnh_perf_test_was_in_3d() and lib.acnh_perf_test_non_3d_streak() == 0
        lib.acnh_perf_on_frame_end(3, 39, 36_000_000)
        assert lib.acnh_perf_test_was_in_3d() and lib.acnh_perf_test_non_3d_streak() == 1
        lib.acnh_perf_on_frame_end(4, 40, 36_000_000)
        assert lib.acnh_perf_test_was_in_3d() and lib.acnh_perf_test_non_3d_streak() == 0

        lib.acnh_perf_init()
        lib.mock_set_scene_3d_draw_threshold(100)
        lib.acnh_perf_on_frame_end(1, 99, 36_000_000)
        assert not lib.acnh_perf_test_was_in_3d()
        lib.acnh_perf_on_frame_end(2, 100, 36_000_000)
        assert lib.acnh_perf_test_was_in_3d() and lib.acnh_perf_test_non_3d_streak() == 0
        lib.acnh_perf_on_frame_end(3, 95, 36_000_000)  # exit_thr = 100 - 5 = 95
        assert lib.acnh_perf_test_was_in_3d() and lib.acnh_perf_test_non_3d_streak() == 0
        lib.acnh_perf_on_frame_end(4, 94, 36_000_000)
        assert lib.acnh_perf_test_was_in_3d() and lib.acnh_perf_test_non_3d_streak() == 1
        print("[PASS] Test 52: Wave W1.3 non-3D exit hysteresis (enter>=55/exit<50) + 30-frame debounce (cDeparture oscillation uncorrupted, 41x30f / draws=0 / scene_change clean resets, custom threshold)")

        # ---- Test 53: Wave W.2 EventFlow In-Place FixedSafeString<64> Reuse + mcull shd_off->ev_closeup Non-Leak + Shadow Async Prepare ----
        lib.mock_reset()
        lib.acnh_perf_init()
        mem[:] = b"\x00" * len(mem)
        f53 = 0
        # Ramp dense outdoor Island gov == 3 with settled close-up camera eye=(0, 0, 20), at=(0, 0, 0)
        # (nz = 20 - z, near = 1.0 -> outside main frustum when z > 21 + r).
        for _ in range(45):
            f53 += 1
            lib.acnh_perf_on_frame_end(f53, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 20.0, 0.0, 0.0, 0.0,
                                             1,0,0,0, 0,1,0,0, 0,0,1,-20.0)
        assert lib.acnh_perf_get_cpu_gov_level() == 3

        # Prime DepthShadow draw: default depth_shadow_off=0 keeps clean_off==False -> shadow_async_prepare==True;
        # then opt in via depth_shadow_off=1 so clean_off == True when ev == 0!
        ds53 = 0x10000; casc53 = 0x10800
        wr32(mem, ds53 + 0x238, 1); wr32(mem, ds53 + 0x370, 1); wr64(mem, ds53 + 0x378, casc53)
        c53 = make_cpu()
        assert not lib.acnh_perf_shadow_async_prepare(ctypes.byref(c53), ds53), (
            "53c shadow_async_prepare must return False before first DepthShadow draw!"
        )
        c53.x[0] = ds53; c53.x[30] = 0x02b264e8
        lib.acnh_perf_gate_depth_shadow(ctypes.byref(c53))
        assert not lib.acnh_perf_depth_shadow_clean_off_active(), "53/W5.6 default must keep clean_off == False!"
        assert lib.acnh_perf_shadow_async_prepare(ctypes.byref(c53), ds53), (
            "53c/W5.6 shadow_async_prepare must return True by default on dense outdoor Island (permanent 30 Hz SMP shadows)!"
        )
        lib.acnh_perf_apply_cfg_buf(b"depth_shadow_off=1\n")
        assert lib.acnh_perf_depth_shadow_clean_off_active(), "53 setup expected clean_off == True when opt-in depth_shadow_off=1"
        assert not lib.acnh_perf_shadow_async_prepare(ctypes.byref(c53), ds53), (
            "53c shadow_async_prepare must return False while clean_off is active!"
        )

        # 53a: EventFlow in-place FixedSafeString<64> reuse at the EXACT SAME (ev32, name32)!
        efm_slot53 = 0x11000; efm_obj53 = 0x12000; ev_same = 0x20000; name_same = 0x28000
        wr64(mem, 0x0000f018, efm_slot53); wr64(mem, efm_slot53, efm_obj53)
        wr64(mem, ev_same + 0x2df8, name_same)
        wr64(mem, efm_obj53 + 0x1da0, ev_same)

        def write_inplace_ev_name(raw_bytes):
            ctypes.memset(mem_ptr + name_same, 0, 64)
            for idx_b, b_val in enumerate(raw_bytes):
                mem[name_same + idx_b] = b_val
            lib.acnh_perf_test_sync_eventflow(mem_ptr)

        write_inplace_ev_name(b"NNPC_Talk_Sequence")
        assert lib.acnh_perf_outdoor_dialogue_ev_active(), "53a initial NNPC_Talk_Sequence must be True!"
        # Overwrite in place at the EXACT SAME (ev_same, name_same) with wide cutscene -> MUST flip False immediately!
        write_inplace_ev_name(b"Demo_Opening")
        assert not lib.acnh_perf_outdoor_dialogue_ev_active(), (
            "53a CRITICAL: in-place FixedSafeString<64> reuse (dialogue -> Demo_Opening at same ev32/name32) MUST return False!"
        )
        # Overwrite in place back to close-up dialogue -> MUST flip True immediately!
        write_inplace_ev_name(b"SNPC_Tnk_Talk")
        assert lib.acnh_perf_outdoor_dialogue_ev_active(), (
            "53a in-place reuse (Demo_Opening -> SNPC_Tnk_Talk at same ev32/name32) MUST return True!"
        )
        # Overwrite in place with empty string -> MUST conservatively return False!
        write_inplace_ev_name(b"")
        assert not lib.acnh_perf_outdoor_dialogue_ev_active(), (
            "53a in-place reuse to empty string at same ev32/name32 MUST return False!"
        )

        # 53c (continued): Wave W4.8 Opt 2: NNPC_Talk_Sequence keeps clean_off==True -> shadow_async_prepare==False;
        # wide cutscene Demo_Opening keeps clean_off==False -> shadow_async_prepare==True (steady-state 30 Hz shadow)!
        write_inplace_ev_name(b"NNPC_Talk_Sequence")
        assert lib.acnh_perf_depth_shadow_clean_off_active(), "53c Opt 2: NNPC_Talk_Sequence keeps clean_off == True!"
        assert not lib.acnh_perf_shadow_async_prepare(ctypes.byref(c53), ds53), (
            "53c shadow_async_prepare must return False while clean_off is active in NNPC_Talk_Sequence!"
        )
        write_inplace_ev_name(b"Demo_Opening")
        assert not lib.acnh_perf_depth_shadow_clean_off_active(), "53c Demo_Opening must keep clean_off == False!"
        lib.acnh_perf_get_stats(ctypes.byref(st))
        runs_before = st.shadow_runs
        assert lib.acnh_perf_shadow_async_prepare(ctypes.byref(c53), ds53), (
            "53c shadow_async_prepare must return True on steady-state 30 Hz directional shadow!"
        )
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.shadow_runs == runs_before + 1, "53c shadow_async_prepare must increment shadow_runs by 1!"
        assert not lib.acnh_perf_shadow_async_prepare(ctypes.byref(c53), ds53 + 0x1010), (
            "53c shadow_async_prepare must return False when ds_obj != last_shadow_obj!"
        )
        lib.acnh_perf_apply_cfg_buf(b"shadow_zoff_comp=1\n")
        assert not lib.acnh_perf_shadow_async_prepare(ctypes.byref(c53), ds53), (
            "53c shadow_async_prepare must return False when enable_shadow_zoff_comp=1!"
        )
        lib.acnh_perf_apply_cfg_buf(b"shadow_zoff_comp=0\nshadow_static_cache=1\n")
        assert not lib.acnh_perf_shadow_async_prepare(ctypes.byref(c53), ds53), (
            "53c shadow_async_prepare must return False when enable_shadow_static_cache=1!"
        )
        lib.acnh_perf_apply_cfg_buf(b"shadow_static_cache=0\n")

        # 53b: mcull Path-B shd_off -> ev_closeup proof non-leak (BOTH clr < margin AND clr >= margin)
        #      + ev_closeup sqrtf(dist_at_sq) - 48.0f clearance clamp!
        fr_sp53 = 0x31000; fr_mgr53 = 0x31100; fr_sub53 = 0x32000
        shd_h53 = 0x34000; shd_a53 = 0x36000; shd_f53 = 0x38000
        wr64(mem, 0x0000f008, fr_sp53); wr64(mem, fr_sp53, fr_mgr53); wr64(mem, fr_mgr53 + 0x58, fr_sub53)
        fm53 = fr_sub53 + 0x138
        wrf32(mem, fm53 + 0x00, 1.0); wrf32(mem, fm53 + 0x14, 1.0)
        wrf32(mem, fm53 + 0x28, 1.0); wrf32(mem, fm53 + 0x2c, -20.0)  # nz = 20 - z
        wrf32(mem, fm53 + 0xe0, 1.0); wrf32(mem, fm53 + 0xe4, 300.0)
        # Shadow frustum INCLUDES z <= 120 (all test props below are INSIDE shadow frustum!)
        wr64(mem, fr_sub53 + 0xe88, shd_h53); wr32(mem, shd_h53 + 0x1a70, 1); wr64(mem, shd_h53 + 0x1a78, shd_a53)
        wr64(mem, shd_a53 + 0x378, shd_f53); wr32(mem, shd_f53 + 0x438, 1)
        wrf32(mem, shd_f53 + 0x43c + 0x8, 1.0); wrf32(mem, shd_f53 + 0x43c + 0xc, 120.0)

        def mk_mcull53(base, pz, rad):
            mc = base; act = base + 0xa00; xf = base + 0xe00; mdl = base + 0x1200
            wr32(mem, mc + 0x8f8, 0x000); wr64(mem, mc + 0x48, act); wr64(mem, mc + 0x8a8, mdl)
            wr64(mem, act + 0x68, xf); wrf32(mem, xf + 0x280, pz)
            wrf32(mem, mdl + 0x298, pz); wrf32(mem, mdl + 0x29c, rad)
            return mc

        # Enter shd_off == True (ev = 0)
        wr64(mem, efm_obj53 + 0x1da0, 0)
        lib.acnh_perf_test_sync_eventflow(mem_ptr)
        assert lib.acnh_perf_depth_shadow_clean_off_active()
        assert not lib.acnh_perf_outdoor_dialogue_ev_active()

        # Three models ineligible for ev_closeup (all INSIDE shadow frustum z<=120):
        #  1) mc_near_low: pz=30, r=2  -> dist_at=30<=48, main_clr=9.0 (< margin=12 -> previously proved_drift_epoch==0u!)
        #  2) mc_big_low:  pz=47, r=18 -> r=18>16, main_clr=10.0 (< margin=12 -> previously proved_drift_epoch==0u!)
        #  3) mc_big_ep:   pz=60, r=18 -> r=18>16, main_clr=23.0 (>= margin=12 -> drift_ep proof with 0x80000000u!)
        mc_near_low = mk_mcull53(0x40000, 30.0,  2.0)
        mc_big_low  = mk_mcull53(0x42000, 47.0, 18.0)
        mc_big_ep   = mk_mcull53(0x44000, 60.0, 18.0)
        # Stationary warmup (8 frames) so pos_ent age >= 8, then find a frame where ALL 3 skip under shd_off!
        for _ in range(9):
            f53 += 1; lib.acnh_perf_on_frame_end(f53, 950, 38_000_000)
            for mcv in (mc_near_low, mc_big_low, mc_big_ep):
                lib.mock_set_mcull_ret(0x55); c53.x[0] = mcv; lib.acnh_perf_gate_model_cull(ctypes.byref(c53))
        # Advance to a frame where (phase % 12) != 0 for all 3 AND (phase+1) % 12 != 0 for all 3!
        # Since 0x40000>>6 = 0x1000, 0x42000>>6 = 0x1080, 0x44000>>6 = 0x1100 (all mod 12 == 4, 8, 0):
        # choose f53 such that none of (4+f)%12, (8+f)%12, (0+f)%12 is 0 on f53 or f53+1 (e.g. f%4 == 1)!
        while (f53 % 4) != 1:
            f53 += 1; lib.acnh_perf_on_frame_end(f53, 950, 38_000_000)
        # Frame f53 (shd_off == True): ALL 3 MUST populate Path-B cache & skip (c53.x[0] == 0)!
        for mcv, nm in ((mc_near_low, "near_low"), (mc_big_low, "big_low"), (mc_big_ep, "big_ep")):
            lib.mock_set_mcull_ret(0x55); c53.x[0] = mcv; lib.acnh_perf_gate_model_cull(ctypes.byref(c53))
            assert c53.x[0] == 0, f"53b {nm} failed to cache-skip under shd_off on f={f53}"

        # Immediately transition shd_off -> ev_closeup (shadows ON via gate_depth_shadow_off=0) on frame f53 + 1!
        lib.acnh_perf_apply_cfg_buf(b"gate_depth_shadow_off=0\n")
        wr64(mem, efm_obj53 + 0x1da0, ev_same)
        write_inplace_ev_name(b"NNPC_Talk_Sequence")
        assert not lib.acnh_perf_depth_shadow_clean_off_active()
        assert lib.acnh_perf_outdoor_dialogue_ev_active()
        f53 += 1; lib.acnh_perf_on_frame_end(f53, 950, 38_000_000)
        for mcv, nm in ((mc_near_low, "near_low"), (mc_big_low, "big_low"), (mc_big_ep, "big_ep")):
            lib.mock_set_mcull_ret(0x55); c53.x[0] = mcv; lib.acnh_perf_gate_model_cull(ctypes.byref(c53))
            assert c53.x[0] == 0x55, (
                f"53b CRITICAL LEAK: shd_off Path-B proof for {nm} leaked into ev_closeup on frame 1!"
            )

        # Verify ev_closeup clearance clamp by sqrtf(dist_at_sq) - 48.0f:
        # mc_edge at pz=50.0, r=4.0: main_clr=(50-20)+1-4=27.0u (>>12u), but dist_at - 48 = 2.0u!
        # Moving camera +1.5u then +1.0u (total drift 2.5u < 3.0u -> SAME cam_drift_epoch!) brings
        # dist_at from 50.0 -> 48.5 -> 47.5 (<= 48.0u): MUST NOT falsely skip at dist_at = 47.5u!
        mc_edge = mk_mcull53(0x46000, 50.0, 4.0)  # (0x46000>>6) % 12 == 4
        for _ in range(9):
            f53 += 1; lib.acnh_perf_on_frame_end(f53, 950, 38_000_000)
            lib.mock_set_mcull_ret(0x55); c53.x[0] = mc_edge; lib.acnh_perf_gate_model_cull(ctypes.byref(c53))
        while ((0x46000 >> 6) + f53) % 12 in (0, 10, 11):
            f53 += 1; lib.acnh_perf_on_frame_end(f53, 950, 38_000_000)
        # Frame f53 (dist_at = 50.0 > 48.0): MUST skip under ev_closeup
        lib.mock_set_mcull_ret(0x55); c53.x[0] = mc_edge; lib.acnh_perf_gate_model_cull(ctypes.byref(c53))
        assert c53.x[0] == 0, "53b mc_edge @ dist_at=50.0u must skip under ev_closeup"
        # Frame f53+1: move camera +1.5u in Z (at_z=1.5, dist_at=48.5u, move_dist=1.5<2.0, drift<3.0)
        f53 += 1; lib.acnh_perf_on_frame_end(f53, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 21.5, 0.0, 0.0, 1.5, 1,0,0,0, 0,1,0,0, 0,0,1,-21.5)
        wrf32(mem, fm53 + 0x2c, -21.5)
        lib.mock_set_mcull_ret(0x55); c53.x[0] = mc_edge; lib.acnh_perf_gate_model_cull(ctypes.byref(c53))
        assert c53.x[0] == 0, "53b mc_edge @ dist_at=48.5u (>48u) still skips under ev_closeup"
        # Frame f53+2: move camera +1.0u in Z (at_z=2.5, dist_at=47.5u <= 48.0u, total drift=2.5<3.0!)
        f53 += 1; lib.acnh_perf_on_frame_end(f53, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 22.5, 0.0, 0.0, 2.5, 1,0,0,0, 0,1,0,0, 0,0,1,-22.5)
        wrf32(mem, fm53 + 0x2c, -22.5)
        lib.mock_set_mcull_ret(0x55); c53.x[0] = mc_edge; lib.acnh_perf_gate_model_cull(ctypes.byref(c53))
        assert c53.x[0] == 0x55, (
            "53b CRITICAL: ev_closeup clearance clamp failed — mc_edge falsely skipped at dist_at=47.5u <= 48u!"
        )
        print("[PASS] Test 53: Wave W.2 EventFlow in-place FixedSafeString<64> reuse + mcull shd_off->ev_closeup non-leak + ev_closeup dist-48 clamp + shadow_async_prepare")

        # =====================================================================
        # Test 54: Wave W.4 Tent Light Fix 2B — lock-free double-buffered
        #          ModelBindLight model VA table + all 3 acnh_perf_hooks shields:
        #            (1) acnh_perf_set_bind_light_models / acnh_perf_model_has_bind_light
        #            (2) acnh_perf_gate_model_cull (promote_shd_to_b + Path-B shd_off)
        #            (3) perf_actor_phase_cadence phase == 3 (pid=144 & idle PutItem)
        #            (4) acnh_perf_should_skip_static_offscreen_cull (stationary & walking)
        # =====================================================================
        lib.acnh_perf_init()
        lib.mock_set_real_wiiu(False)
        lib.mock_reset()
        mem[:] = b"\x00" * len(mem)

        # 54a: Lock-free double-buffered 64-entry table semantics
        assert not lib.acnh_perf_model_has_bind_light(0), "54a mdl_va=0 must always be False"
        assert not lib.acnh_perf_model_has_bind_light(0x50000), "54a empty table must return False"
        arr2 = (ctypes.c_uint32 * 3)(0x51000, 0x0, 0x52000)
        lib.acnh_perf_set_bind_light_models(arr2, 3)
        assert lib.acnh_perf_model_has_bind_light(0x51000)
        assert lib.acnh_perf_model_has_bind_light(0x52000)
        assert not lib.acnh_perf_model_has_bind_light(0x53000)
        assert not lib.acnh_perf_model_has_bind_light(0)
        # Double-buffer swap replaces previous entries cleanly
        arr1 = (ctypes.c_uint32 * 1)(0x53000)
        lib.acnh_perf_set_bind_light_models(arr1, 1)
        assert not lib.acnh_perf_model_has_bind_light(0x51000), "54a stale entry must be cleared on swap"
        assert lib.acnh_perf_model_has_bind_light(0x53000)
        # Cap at 64 entries
        arr80 = (ctypes.c_uint32 * 80)(*[0x60000 + i * 0x10 for i in range(80)])
        lib.acnh_perf_set_bind_light_models(arr80, 80)
        for i in range(64):
            assert lib.acnh_perf_model_has_bind_light(0x60000 + i * 0x10), f"54a entry {i} missing"
        for i in range(64, 80):
            assert not lib.acnh_perf_model_has_bind_light(0x60000 + i * 0x10), f"54a entry {i} exceeded 64 cap"
        # Scene change clears table cleanly
        lib.acnh_perf_notify_scene_change()
        assert not lib.acnh_perf_model_has_bind_light(0x60000), "54a scene change must clear MBL table"
        # NULL/0 clears cleanly
        lib.acnh_perf_set_bind_light_models(arr1, 1)
        assert lib.acnh_perf_model_has_bind_light(0x53000)
        lib.acnh_perf_set_bind_light_models(None, 0)
        assert not lib.acnh_perf_model_has_bind_light(0x53000)

        # Ramp dense outdoor Island gov == 3 with clean DepthShadow OFF + WorldAO skipped
        lib.acnh_perf_init()
        lib.mock_set_real_wiiu(False)
        lib.mock_reset()
        f54 = 0
        for _ in range(45):
            f54 += 1
            lib.acnh_perf_on_frame_end(f54, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 20.0, 0.0, 0.0, 0.0,
                                             1,0,0,0, 0,1,0,0, 0,0,1,-20.0)
        assert lib.acnh_perf_get_cpu_gov_level() == 3

        # Prime DepthShadow clean_off == True (opt-in depth_shadow_off=1) and WorldAO skipped == True
        lib.acnh_perf_apply_cfg_buf(b"depth_shadow_off=1\n")
        ds54 = 0x10000; casc54 = 0x10800
        wr32(mem, ds54 + 0x238, 1); wr32(mem, ds54 + 0x370, 1); wr64(mem, ds54 + 0x378, casc54)
        c54 = make_cpu()
        c54.x[0] = ds54; c54.x[30] = 0x02b264e8
        lib.acnh_perf_gate_depth_shadow(ctypes.byref(c54))
        assert lib.acnh_perf_depth_shadow_clean_off_active(), "54 setup requires clean_off == True"
        wao54 = 0x14000; wpos54 = 0x14800
        wrf32(mem, wpos54 + 0, 0.0); wrf32(mem, wpos54 + 4, 0.0); wrf32(mem, wpos54 + 8, 0.0)
        c54.x[0] = wao54; c54.x[1] = wpos54
        lib.hle_perf_worldao_set_center(ctypes.byref(c54))
        c54.x[0] = wao54
        lib.hle_perf_worldao_draw_impl(ctypes.byref(c54))
        assert lib.acnh_perf_is_worldao_skipped(), "54 setup requires worldao_skipped == True"

        # Frustum setup: eye=(0,0,20), at=(0,0,0) -> nz = 20 - z, near = 1.0 (outside main when z > 21 + r)
        # Shadow frustum INCLUDES z <= 120 (models at z=35 are OUTSIDE main frustum, INSIDE shadow frustum!)
        fr_sp54 = 0x31000; fr_mgr54 = 0x31100; fr_sub54 = 0x32000
        shd_h54 = 0x34000; shd_a54 = 0x36000; shd_f54 = 0x38000
        wr64(mem, 0x0000f008, fr_sp54); wr64(mem, fr_sp54, fr_mgr54); wr64(mem, fr_mgr54 + 0x58, fr_sub54)
        fm54 = fr_sub54 + 0x138
        wrf32(mem, fm54 + 0x00, 1.0); wrf32(mem, fm54 + 0x14, 1.0)
        wrf32(mem, fm54 + 0x28, 1.0); wrf32(mem, fm54 + 0x2c, -20.0)
        wrf32(mem, fm54 + 0xe0, 1.0); wrf32(mem, fm54 + 0xe4, 300.0)
        wr64(mem, fr_sub54 + 0xe88, shd_h54); wr32(mem, shd_h54 + 0x1a70, 1); wr64(mem, shd_h54 + 0x1a78, shd_a54)
        wr64(mem, shd_a54 + 0x378, shd_f54); wr32(mem, shd_f54 + 0x438, 1)
        wrf32(mem, shd_f54 + 0x43c + 0x8, 1.0); wrf32(mem, shd_f54 + 0x43c + 0xc, 120.0)

        def mk_mc54(base, mc_flags, pz, rad, pid=144, vtbl=0x04010000):
            mc = base; act = base + 0xa00; xf = base + 0x1400; mdl = base + 0x1800
            wr32(mem, mc + 0x8f8, mc_flags); wr64(mem, mc + 0x48, act); wr64(mem, mc + 0x8a8, mdl)
            wr64(mem, act + 0x00, vtbl); wr64(mem, act + 0x60, mc); wr64(mem, act + 0x68, xf)
            wr32(mem, act + 0x150, 1); wr32(mem, act + 0x15c, pid)
            wrf32(mem, xf + 0x280, pz)
            wrf32(mem, mdl + 0x244, 0.0); wrf32(mem, mdl + 0x254, 0.0); wrf32(mem, mdl + 0x264, pz)
            wrf32(mem, mdl + 0x298, pz); wrf32(mem, mdl + 0x29c, rad)
            return mc, act, mdl

        # 54b: Shield 1 — acnh_perf_gate_model_cull (promote_shd_to_b AND Path-B shd_off bypass)
        # Step 0x3000 (>>6 == 0xc0 == 0 mod 12) so all 5 share the exact same phase mod 3 & mod 12!
        mc_shd_lit,  _, mdl_shd_lit  = mk_mc54(0x40000, 0x400, 35.0, 2.0)  # Path C (shadow-only), lit
        mc_shd_un,   _, mdl_shd_un   = mk_mc54(0x43000, 0x400, 35.0, 2.0)  # Path C (shadow-only), unlit
        mc_b_lit,    _, mdl_b_lit    = mk_mc54(0x46000, 0x000, 35.0, 2.0)  # Path B (culled, in shadow), lit
        mc_b_un,     _, mdl_b_un     = mk_mc54(0x49000, 0x000, 35.0, 2.0)  # Path B (culled, in shadow), unlit
        mc_b_trans,  _, mdl_b_trans  = mk_mc54(0x4c000, 0x000, 35.0, 2.0)  # Path B cached unlit -> gains MBL!

        mbl_list = (ctypes.c_uint32 * 2)(mdl_shd_lit, mdl_b_lit)
        lib.acnh_perf_set_bind_light_models(mbl_list, 2)

        # 8-frame warmup for mc_age + pos_ent
        for _ in range(9):
            f54 += 1; lib.acnh_perf_on_frame_end(f54, 950, 38_000_000)
            for mcv in (mc_shd_lit, mc_shd_un, mc_b_lit, mc_b_un, mc_b_trans):
                lib.mock_set_mcull_ret(0x55); c54.x[0] = mcv; lib.acnh_perf_gate_model_cull(ctypes.byref(c54))

        # Pick a frame where ((mc>>6) + f54) % 3 != 0 and % 12 != 0 for all 5 models
        # (bases 0x40000..0x48000 step 0x2000 -> >>6 step 0x80 == 128; find non-cadence frame!)
        while any((((mcv >> 6) + f54) % 3 == 0 or ((mcv >> 6) + f54) % 12 == 0)
                  for mcv in (mc_shd_lit, mc_shd_un, mc_b_lit, mc_b_un, mc_b_trans)):
            f54 += 1; lib.acnh_perf_on_frame_end(f54, 950, 38_000_000)

        # Path-C promote_shd_to_b: unlit promotes (runs orig -> 0x55), lit keeps Path C (skips -> 1)!
        lib.mock_set_mcull_ret(0x55); c54.x[0] = mc_shd_un; lib.acnh_perf_gate_model_cull(ctypes.byref(c54))
        assert c54.x[0] == 0x55, "54b unlit Path-C model must promote to Path-B (call orig) under clean_off+wao_skip"
        lib.mock_set_mcull_ret(0x55); c54.x[0] = mc_shd_lit; lib.acnh_perf_gate_model_cull(ctypes.byref(c54))
        assert c54.x[0] == 1, "54b lit ModelBindLight Path-C model MUST disable promote_shd_to_b and return x0=1!"

        # Path-B shd_off bypass: unlit skips (x0=0), lit MUST NOT bypass shadow frustum (calls orig -> 0x55)!
        lib.mock_set_mcull_ret(0x55); c54.x[0] = mc_b_un; lib.acnh_perf_gate_model_cull(ctypes.byref(c54))
        assert c54.x[0] == 0, "54b unlit Path-B model should skip under shd_off"
        lib.mock_set_mcull_ret(0x55); c54.x[0] = mc_b_lit; lib.acnh_perf_gate_model_cull(ctypes.byref(c54))
        assert c54.x[0] == 0x55, "54b lit ModelBindLight Path-B model MUST disable shd_off bypass (call orig)!"

        # Path-B cached shd_off proof invalidation when a model gains a ModelBindLight:
        lib.mock_set_mcull_ret(0x55); c54.x[0] = mc_b_trans; lib.acnh_perf_gate_model_cull(ctypes.byref(c54))
        assert c54.x[0] == 0, "54b mc_b_trans must cache-skip while unlit"
        mbl_list3 = (ctypes.c_uint32 * 3)(mdl_shd_lit, mdl_b_lit, mdl_b_trans)
        lib.acnh_perf_set_bind_light_models(mbl_list3, 3)
        f54 += 1; lib.acnh_perf_on_frame_end(f54, 950, 38_000_000)
        while ((mc_b_trans >> 6) + f54) % 12 == 0:
            f54 += 1; lib.acnh_perf_on_frame_end(f54, 950, 38_000_000)
        lib.mock_set_mcull_ret(0x55); c54.x[0] = mc_b_trans; lib.acnh_perf_gate_model_cull(ctypes.byref(c54))
        assert c54.x[0] == 0x55, "54b cached shd_off Path-B proof MUST immediately invalidate when MBL activates!"

        # 54c: Shield 2 — perf_actor_phase_cadence (phase == 3u) on StructureHouseWallActor (pid=144) & idle PutItem
        # Place strictly off_cam (nz = 20 - 45 = -25 < -10) and dist_at = 45 > 12 (dist_at_sq = 2025 > 144)
        _, act_h_lit, mdl_h_lit = mk_mc54(0x50000, 0x000, 45.0, 2.0, pid=144, vtbl=0x04010000)
        _, act_h_un,  mdl_h_un  = mk_mc54(0x52000, 0x000, 45.0, 2.0, pid=144, vtbl=0x04010000)
        _, act_p_lit, mdl_p_lit = mk_mc54(0x54000, 0x000, 45.0, 2.0, pid=9,   vtbl=0x04073948)
        _, act_p_un,  mdl_p_un  = mk_mc54(0x56000, 0x000, 45.0, 2.0, pid=9,   vtbl=0x04073948)
        mbl_p3 = (ctypes.c_uint32 * 2)(mdl_h_lit, mdl_p_lit)
        lib.acnh_perf_set_bind_light_models(mbl_p3, 2)

        # Warm up 8-frame actor age table
        for _ in range(9):
            f54 += 1; lib.acnh_perf_on_frame_end(f54, 950, 38_000_000)
            for av in (act_h_lit, act_h_un, act_p_lit, act_p_un):
                lib.acnh_perf_should_skip_actor_phase(mem_ptr, av, 3)

        h_un_skips = p_un_skips = 0
        for _ in range(12):
            f54 += 1; lib.acnh_perf_on_frame_end(f54, 950, 38_000_000)
            assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, act_h_lit, 3), (
                "54c lit pid=144 StructureHouseWallActor MUST NEVER skip Phase 3!"
            )
            assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, act_p_lit, 3), (
                "54c lit idle PutItem MUST NEVER skip Phase 3!"
            )
            if lib.acnh_perf_should_skip_actor_phase(mem_ptr, act_h_un, 3):
                h_un_skips += 1
            if lib.acnh_perf_should_skip_actor_phase(mem_ptr, act_p_un, 3):
                p_un_skips += 1
        assert h_un_skips > 0, "54c unlit pid=144 control must skip Phase 3"
        assert p_un_skips > 0, "54c unlit PutItem control must skip Phase 3"

        # 54d: Shield 3 — acnh_perf_should_skip_static_offscreen_cull (stationary AND walking camera)
        mc_so_lit, _, mdl_so_lit = mk_mc54(0x58000, 0x104, 55.0, 2.0)  # off_cam, dist=55>30, flags=0x104
        mc_so_un,  _, mdl_so_un  = mk_mc54(0x5a000, 0x104, 55.0, 2.0)
        mbl_so = (ctypes.c_uint32 * 1)(mdl_so_lit)
        lib.acnh_perf_set_bind_light_models(mbl_so, 1)

        # Stationary camera (move_dist == 0.0)
        so_un_stat_skips = 0
        for _ in range(10):
            f54 += 1; lib.acnh_perf_on_frame_end(f54, 950, 38_000_000)
            assert not lib.acnh_perf_should_skip_static_offscreen_cull(mem_ptr, mc_so_lit), (
                "54d lit ModelBindLight MUST NEVER skip static_offscreen_cull (stationary cam)!"
            )
            if lib.acnh_perf_should_skip_static_offscreen_cull(mem_ptr, mc_so_un):
                so_un_stat_skips += 1
        assert so_un_stat_skips > 0, "54d unlit control must skip static_offscreen_cull (stationary cam)"

        # Walking camera (move_dist == 0.30 < 0.60)
        so_un_walk_skips = 0
        cam_z = 20.0
        for _ in range(10):
            f54 += 1; lib.acnh_perf_on_frame_end(f54, 950, 38_000_000)
            cam_z -= 0.30
            lib.acnh_perf_update_live_camera(0.0, 0.0, cam_z, 0.0, 0.0, cam_z - 20.0,
                                             1,0,0,0, 0,1,0,0, 0,0,1,-cam_z)
            assert not lib.acnh_perf_should_skip_static_offscreen_cull(mem_ptr, mc_so_lit), (
                "54d lit ModelBindLight MUST NEVER skip static_offscreen_cull (walking cam)!"
            )
            if lib.acnh_perf_should_skip_static_offscreen_cull(mem_ptr, mc_so_un):
                so_un_walk_skips += 1
        assert so_un_walk_skips > 0, "54d unlit control must skip static_offscreen_cull (walking cam)"

        print("[PASS] Test 54: Wave W.4 ModelBindLight double-buffered table + mcull/Phase-3/static-offscreen-cull shields")

        # =====================================================================
        # Test 55: Wave W4.8 Opt 1 — Single-Word Lock-Free g_acnh_perf_flags
        #          (all 15 ACNH_PF_* bits), Cached cam_dist (0 sqrtf), and
        #          Opt 2 Rank #8 Verified 0-ULP Native C 0x01044d00 HLE
        # =====================================================================
        PF_CLEAN_SHD_OFF     = 1 << 0
        PF_OUTDOOR_DLG_EV    = 1 << 1
        PF_B1_MIDRANGE_DECIM = 1 << 2
        PF_DENSE_ISLAND      = 1 << 3
        PF_PROP_DENSE        = 1 << 4
        PF_DENSE_DRAWS       = 1 << 5
        PF_SHD_PREEVAL_SKIP  = 1 << 6
        PF_CAM_CUT_CD        = 1 << 7
        PF_IN_EV             = 1 << 8
        PF_Q16_ACTOR_TRIM    = 1 << 9
        PF_INDOOR_PRESSURE   = 1 << 10
        PF_OPAQUE_2D_OVERLAY = 1 << 11
        PF_SHADOW_SKIPPED    = 1 << 12
        PF_WORLDAO_SKIPPED   = 1 << 13
        PF_SHD_SMALL_CASTER  = 1 << 14

        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        lib.mock_set_harness_core(1)
        mem[:] = b"\x00" * len(mem)

        # Boot/warmup: all runtime flags MUST be 0!
        assert lib.mock_get_fast_flags() == 0, f"55 boot fast_flags expected 0, got {lib.mock_get_fast_flags():#x}"

        # Ramp dense outdoor Island gov == 3 with settled camera eye=(3, 4, 12), at=(0, 0, 0) -> exact cam_dist = 13.0!
        f55 = 0
        for _ in range(45):
            f55 += 1
            lib.acnh_perf_on_frame_end(f55, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(3.0, 4.0, 12.0, 0.0, 0.0, 0.0,
                                             1,0,0,0, 0,1,0,0, 0,0,1,-12.0)
        assert math.isclose(lib.acnh_perf_get_cam_dist(), 13.0, rel_tol=1e-5), (
            f"55 cached cam_dist mismatch: {lib.acnh_perf_get_cam_dist()}"
        )
        pf55 = lib.mock_get_fast_flags()
        for bit_m, nm_m in (
            (PF_DENSE_ISLAND, "DENSE_ISLAND"),
            (PF_PROP_DENSE, "PROP_DENSE"),
            (PF_DENSE_DRAWS, "DENSE_DRAWS"),
            (PF_B1_MIDRANGE_DECIM, "B1_MIDRANGE_DECIM"),
            (PF_Q16_ACTOR_TRIM, "Q16_ACTOR_TRIM"),
            (PF_SHD_SMALL_CASTER, "SHD_SMALL_CASTER"),
        ):
            assert (pf55 & bit_m) != 0, f"55 expected {nm_m} set in g_acnh_perf_flags ({pf55:#x})"
        assert (pf55 & (PF_INDOOR_PRESSURE | PF_OPAQUE_2D_OVERLAY | PF_IN_EV | PF_CAM_CUT_CD)) == 0

        # Prime DepthShadow & WorldAO -> default CLEAN_SHD_OFF==0, opt-in depth_shadow_off=1 -> CLEAN_SHD_OFF & WORLDAO_SKIPPED!
        c55 = make_cpu()
        ds55 = 0x10000; casc55 = 0x10800; wao55 = 0x12000; wpos55 = 0x12800
        wr32(mem, ds55 + 0x238, 1); wr32(mem, ds55 + 0x370, 1); wr64(mem, ds55 + 0x378, casc55)
        c55.x[0] = ds55; c55.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c55))
        c55.x[0] = wao55; c55.x[1] = wpos55; lib.hle_perf_worldao_set_center(ctypes.byref(c55))
        c55.x[0] = wao55; lib.hle_perf_worldao_draw_impl(ctypes.byref(c55))
        pf55 = lib.mock_get_fast_flags()
        assert (pf55 & PF_CLEAN_SHD_OFF) == 0 and not lib.acnh_perf_depth_shadow_clean_off_active()
        lib.acnh_perf_apply_cfg_buf(b"depth_shadow_off=1\n")
        pf55 = lib.mock_get_fast_flags()
        assert (pf55 & PF_CLEAN_SHD_OFF) != 0 and lib.acnh_perf_depth_shadow_clean_off_active()
        assert (pf55 & PF_WORLDAO_SKIPPED) != 0 and lib.acnh_perf_is_worldao_skipped()

        # Verify PF_SHADOW_SKIPPED under legacy shadow gate (calc -> draw window):
        lib.acnh_perf_apply_cfg_buf(b"gate_depth_shadow_off=0\n")
        lib.mock_enable_shadow_gate_15hz()
        vm55 = 0x13000; pm55 = 0x13100
        wrf32(mem, vm55 + 0x00, 1.0); wrf32(mem, vm55 + 0x14, 1.0); wrf32(mem, vm55 + 0x28, 1.0)
        wrf32(mem, pm55 + 0x00, 1.0)
        saw_shd_skip_bit = False
        for _ in range(4):
            f55 += 1; lib.acnh_perf_on_frame_end(f55, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(3.0, 4.0, 12.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-12.0)
            c55.x[0] = ds55; c55.x[1] = vm55; c55.x[2] = pm55; lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c55))
            if lib.acnh_perf_is_shadow_skipped():
                assert (lib.mock_get_fast_flags() & PF_SHADOW_SKIPPED) != 0
                saw_shd_skip_bit = True
            else:
                assert (lib.mock_get_fast_flags() & PF_SHADOW_SKIPPED) == 0
            c55.x[0] = ds55; c55.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c55))
            assert (lib.mock_get_fast_flags() & PF_SHADOW_SKIPPED) == 0 and not lib.acnh_perf_is_shadow_skipped()
        assert saw_shd_skip_bit, "55 PF_SHADOW_SKIPPED never fired during legacy 15Hz shadow gate!"

        # Re-init and verify PF_IN_EV + PF_OUTDOOR_DLG_EV + PF_CAM_CUT_CD:
        lib.acnh_perf_init()
        f55 = 0
        for _ in range(45):
            f55 += 1
            lib.acnh_perf_on_frame_end(f55, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 40.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-40.0)
        efm_s55 = 0x14000; efm_o55 = 0x14400; ev_55 = 0x15000; nm_55 = 0x18000
        wr64(mem, 0x0000f018, efm_s55); wr64(mem, efm_s55, efm_o55)
        wr64(mem, efm_o55 + 0x1da0, ev_55); wr64(mem, ev_55 + 0x2df8, nm_55)
        for i_b, b_v in enumerate(b"NNPC_Talk_Sequence\x00"):
            mem[nm_55 + i_b] = b_v
        lib.acnh_perf_test_sync_eventflow(mem_ptr)
        pf55 = lib.mock_get_fast_flags()
        assert (pf55 & PF_IN_EV) != 0 and (pf55 & PF_OUTDOOR_DLG_EV) != 0
        # Camera cut (>5u jump) immediately sets PF_CAM_CUT_CD and clears PF_OUTDOOR_DLG_EV & PF_CLEAN_SHD_OFF!
        f55 += 1; lib.acnh_perf_on_frame_end(f55, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(30.0, 20.0, 40.0, 30.0, 0.0, 0.0, 1,0,0,-30.0, 0,1,0,0, 0,0,1,-40.0)
        pf55 = lib.mock_get_fast_flags()
        assert (pf55 & PF_CAM_CUT_CD) != 0 and (pf55 & PF_OUTDOOR_DLG_EV) == 0 and (pf55 & PF_CLEAN_SHD_OFF) == 0

        # 55b: Opt 2 Rank #8 Verified 0-ULP Native C 0x01044d00 HLE (even indoors / warmup / cam_cut!)
        lib.mock_reset()
        lib.acnh_perf_init()  # In warmup (warmup_remaining=10, draws=0)!
        mem[:] = b"\x00" * len(mem)
        # 1) xf == 0 identity copy from ACNH_PERF_MTX34_ID_GOT_VA (0x0000f030) + direct hle_game_02ab7c60!
        id_mtx_va = 0x20000; mc55 = 0x21000; mdl55 = 0x22000; xf55 = 0x23000; vt55 = 0x24000
        wr64(mem, 0x0000f030, id_mtx_va)
        id_vals = (1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0)
        for i_id, v_id in enumerate(id_vals):
            wrf32(mem, id_mtx_va + i_id * 4, v_id)
        wr64(mem, mc55 + 0x8a8, mdl55)
        wrf32(mem, mdl55 + 0x268, 2.5)  # Scale must stay UNTOUCHED when xf == 0 (exact f_1044d00 L_1044dcc!)
        wrf32(mem, mdl55 + 0x238, 99.0)
        c55 = make_cpu()
        orig_pre = lib.mock_get_msync_calls(); cm_pre = lib.mock_get_calc_mtx_calls()
        c55.x[0] = mc55; c55.x[1] = 0
        lib.hle_perf_model_sync_transform(ctypes.byref(c55))
        assert lib.mock_get_msync_calls() == orig_pre, "55b xf==0 fell back to lifted orig(c)!"
        assert lib.mock_get_calc_mtx_calls() == cm_pre + 1, "55b xf==0 did not direct-call hle_game_02ab7c60!"
        assert bytes(mem[mdl55 + 0x238 : mdl55 + 0x268]) == bytes(mem[id_mtx_va : id_mtx_va + 48])
        assert math.isclose(struct.unpack_from("<f", mem, mdl55 + 0x268)[0], 2.5), "55b xf==0 must not clobber scale!"
        # 2) xf != 0 && model == 0 -> pure native no-op!
        wr64(mem, mc55 + 0x8a8, 0)
        orig_pre = lib.mock_get_msync_calls(); cm_pre = lib.mock_get_calc_mtx_calls()
        c55.x[0] = mc55; c55.x[1] = xf55
        lib.hle_perf_model_sync_transform(ctypes.byref(c55))
        assert lib.mock_get_msync_calls() == orig_pre and lib.mock_get_calc_mtx_calls() == cm_pre
        # 3) pure_kind == 2 (unattached 0x0105a5c0) during warmup -> writes identity + scale + direct calcMtx (0 guest_call)!
        wr64(mem, mc55 + 0x8a8, mdl55)
        wr64(mem, xf55 + 0x00, vt55); wr64(mem, vt55 + 0x188, 0x0105a5c0); wr64(mem, vt55 + 0x190, 0x010262f0)
        wr64(mem, xf55 + 0x2e8, 0)
        wrf32(mem, xf55 + 0x2a0, 1.25); wrf32(mem, xf55 + 0x2a4, 1.5); wrf32(mem, xf55 + 0x2a8, 1.75)
        wrf32(mem, mdl55 + 0x238, 77.0)
        lib.mock_clear_guest_calls()
        orig_pre = lib.mock_get_msync_calls(); cm_pre = lib.mock_get_calc_mtx_calls()
        c55.x[0] = mc55; c55.x[1] = xf55
        lib.hle_perf_model_sync_transform(ctypes.byref(c55))
        assert lib.mock_get_msync_calls() == orig_pre and lib.mock_get_calc_mtx_calls() == cm_pre + 1
        assert lib.mock_get_guest_call_count() == 0, "55b pure_kind==2 must not use guest_call!"
        assert bytes(mem[mdl55 + 0x238 : mdl55 + 0x268]) == bytes(mem[id_mtx_va : id_mtx_va + 48])
        assert math.isclose(struct.unpack_from("<f", mem, mdl55 + 0x26c)[0], 1.5)
        # 4) pure_kind == 0 (!warmed, indoors/warmup) subclass 0x01555550 -> native vfn_188 + direct calcMtx!
        wr64(mem, vt55 + 0x188, 0x01555550)
        wrf32(mem, xf55 + 0x278, 42.0); wrf32(mem, xf55 + 0x27c, 3.0); wrf32(mem, xf55 + 0x280, -7.0)
        orig_pre = lib.mock_get_msync_calls(); cm_pre = lib.mock_get_calc_mtx_calls(); vfn_pre = lib.mock_get_sub_vfn188_calls()
        c55.sp = 0x180000; c55.x[0] = mc55; c55.x[1] = xf55
        lib.hle_perf_model_sync_transform(ctypes.byref(c55))
        assert lib.mock_get_msync_calls() == orig_pre, "55b !warmed 0x01555550 fell back to lifted orig(c)!"
        assert lib.mock_get_sub_vfn188_calls() == vfn_pre + 1 and lib.mock_get_calc_mtx_calls() == cm_pre + 1
        assert math.isclose(struct.unpack_from("<f", mem, mdl55 + 0x244)[0], 42.0) and c55.sp == 0x180000
        print("[PASS] Test 55: Wave W4.8 Opt 1 g_acnh_perf_flags (15/15 bits) + cached cam_dist + Rank #8 native C 0x01044d00 HLE")

        # =====================================================================
        # Test 56: Wave W4.8 Opt 3 — Indoor Tent Pressure Mode (4f enter / 15f exit,
        #          Title/Boot immunity, T1-1..T1-7) + WorkCraft Depth-4 SSAO Stack
        # =====================================================================
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        lib.mock_set_harness_core(1)
        mem[:] = b"\x00" * len(mem)
        c56 = make_cpu()

        # 56a: Boot/Title immunity (draws=120, c1_active=14ms < 28ms -> NEVER latches!)
        lib.mock_set_frame_step_ns(14_000_000)
        f56 = 0
        for _ in range(30):
            f56 += 1
            c56.x[0] = 0x30000
            lib.acnh_perf_realtime_proc_frame(ctypes.byref(c56))
            lib.acnh_perf_on_frame_end(f56, 120, 16_000_000)
        assert not lib.acnh_perf_indoor_pressure_active(), "56a light Title/Boot (14ms) MUST NOT trigger indoor pressure!"
        assert (lib.mock_get_fast_flags() & PF_INDOOR_PRESSURE) == 0

        # 56b: Heavy indoor tent (IdrTanukichi00 / RoomTentB00: draws=110, c1_active=48ms >= 28ms) -> 4f enter latch!
        lib.mock_set_frame_step_ns(48_000_000)
        latched_f = 0
        for step_i in range(1, 25):
            f56 += 1
            c56.x[0] = 0x30000
            lib.acnh_perf_realtime_proc_frame(ctypes.byref(c56))
            lib.acnh_perf_on_frame_end(f56, 110, 50_000_000)
            if lib.acnh_perf_indoor_pressure_active():
                latched_f = step_i
                break
        assert latched_f > 0, "56b indoor tent (draws=110, c1=48ms) MUST latch indoor_pressure_active!"
        assert (lib.mock_get_fast_flags() & PF_INDOOR_PRESSURE) != 0
        assert not lib.acnh_perf_dense_island_active(), "56b tent must NOT latch dense_island!"
        # Hold across >20 frames even though draws=110 < 160 (low_draws_reset MUST NOT kill indoor_pressure!)
        for _ in range(20):
            f56 += 1
            c56.x[0] = 0x30000
            lib.acnh_perf_realtime_proc_frame(ctypes.byref(c56))
            lib.acnh_perf_on_frame_end(f56, 110, 50_000_000)
        assert lib.acnh_perf_indoor_pressure_active(), "56b indoor_pressure MUST stay latched across >20 tent frames!"

        # T1-1: PlanarRefl skips immediately indoors (and honors gate_planar_refl=0 rollback)!
        view56 = 0x40000
        pr_pre = lib.mock_get_prefl_draw_calls(); prel_pre = lib.mock_get_prefl_rel_calls()
        c56.x[0] = 0x41000; c56.x[1] = 0x42000; c56.x[2] = view56; c56.x[3] = 0x43000
        lib.hle_perf_planar_refl_draw(ctypes.byref(c56))
        assert lib.mock_get_prefl_draw_calls() == pr_pre and lib.acnh_perf_is_refl_cut(), "56b T1-1 PlanarRefl must skip indoors!"
        c56.x[0] = 0x41000; c56.x[1] = view56
        lib.hle_perf_planar_refl_release(ctypes.byref(c56))
        assert lib.mock_get_prefl_rel_calls() == prel_pre, "56b T1-1 PlanarRefl release must skip paired orig!"
        lib.acnh_perf_apply_cfg_buf(b"gate_planar_refl=0\n")
        c56.x[0] = 0x41000; c56.x[1] = 0x42000; c56.x[2] = view56; c56.x[3] = 0x43000
        lib.hle_perf_planar_refl_draw(ctypes.byref(c56))
        assert lib.mock_get_prefl_draw_calls() == pr_pre + 1, "56b T1-1 gate_planar_refl=0 rollback failed!"
        lib.acnh_perf_apply_cfg_buf(b"gate_planar_refl=1\n")

        # T1-2 (Wave W5.6 Indoor Tent Fix #1): Z-Prepass MUST NEVER skip indoors!
        # (Restores ShadowMask, LightPrePass, pre-opaque RT bind, and fixes t12_p1_dense_outdoor_active() indoors!)
        assert not lib.acnh_perf_should_skip_zprepass(), "56b/W5.6 T1-2 Z-Prepass MUST NOT skip under indoor_pressure!"

        # T1-3 (Wave W5.6 Indoor Tent Fix #2): Gameplay DoF (mode==0) skips indoors while Photo/Camera DoF (mode==1)
        # AND warm lantern Bloom stay 100% ON indoors!
        dof56 = 0x44000
        mem[dof56 + 0x12d0] = 1; wr32(mem, dof56 + 8, 1); wr32(mem, dof56 + 0x7d0, 0)
        dof_pre = lib.mock_get_dof_calls()
        c56.x[0] = dof56; c56.x[2] = 0
        lib.hle_perf_dof_draw(ctypes.byref(c56))
        assert lib.mock_get_dof_calls() == dof_pre, "56b T1-3 DoF mode==0 must skip indoors!"
        wr32(mem, dof56 + 0x7d0, 1)  # Photo/Camera mode==1 MUST run!
        lib.hle_perf_dof_draw(ctypes.byref(c56))
        assert lib.mock_get_dof_calls() == dof_pre + 1, "56b T1-3 DoF mode==1 (Photo/Camera) MUST stay ON indoors!"
        assert not lib.acnh_perf_should_skip_bloom(), "56b/W5.6 T1-3 warm lantern Bloom MUST stay 100% ON indoors!"

        # T1-4B (Wave W5.6 Indoor Tent Fix #2): NO broken 15 Hz STATIC_SKIP indoors!
        # Shadows run 100% 30 Hz even when strictly stationary (0 strobing), preeval never skips,
        # and acnh_perf_shadow_async_prepare() returns True indoors for clean Core-2/Core-0 shadow SMP!
        ds56, casc56, vm56, pm56, cmd56, wc56_h78, vsun56 = setup_b2_shadow_rig()
        wr32(mem, ds56 + 0x238, 1); wr32(mem, ds56 + 0x370, 1)
        wr64(mem, ds56 + 0x558, 0); wr64(mem, ds56 + 0x550, 0)
        wao56 = 0x49000; wpos56 = 0x49800
        wrf32(mem, wpos56 + 0, 5.0); wrf32(mem, wpos56 + 4, 0.0); wrf32(mem, wpos56 + 8, 5.0)
        def t56_shd_step(cam_x=5.0, check_preeval=False):
            nonlocal f56
            f56 += 1
            c56.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c56))
            lib.acnh_perf_on_frame_end(f56, 110, 50_000_000)
            lib.acnh_perf_update_live_camera(cam_x, 15.0, 25.0, cam_x, 0.0, 5.0, 1,0,0,-cam_x, 0,1,0,0, 0,0,1,-25.0)
            c56.x[0] = wao56; c56.x[1] = wpos56; lib.hle_perf_worldao_set_center(ctypes.byref(c56))
            wrf32(mem, wc56_h78 + 0x38, 0.0); wrf32(mem, wc56_h78 + 0x3c, 1.0)
            wrf32(mem, vm56 + 0x00, 1.0); wrf32(mem, vm56 + 0x0c, -cam_x)
            wrf32(mem, vm56 + 0x14, 1.0); wrf32(mem, vm56 + 0x28, 1.0); wrf32(mem, vm56 + 0x2c, -25.0)
            wrf32(mem, pm56 + 0x00, 1.0)
            pre_skip = False
            if check_preeval:
                lib.acnh_perf_shadow_stage1_preeval(mem_ptr)
                pre_skip = ((lib.mock_get_fast_flags() & PF_SHD_PREEVAL_SKIP) != 0 and
                            lib.acnh_perf_shadow_preeval_will_skip())
            calc_pre = lib.mock_get_shdcalc_calls()
            c56.x[0] = ds56; c56.x[1] = vm56; c56.x[2] = pm56
            lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c56))
            if lib.mock_get_shdcalc_calls() > calc_pre:
                wrf32(mem, casc56 + 0x124, 60.0)
                for k_s, v_s in enumerate(vsun56):
                    wrf32(mem, casc56 + 0x150 + k_s * 4, v_s)
            c56.x[0] = casc56; c56.x[1] = casc56 + 0x320; c56.x[2] = 2; c56.x[30] = 0x02aa4928
            lib.acnh_perf_gate_shadow_crop(ctypes.byref(c56))
            if rd64(mem, ds56 + 0x558) == 0:
                wr64(mem, ds56 + 0x558, 0x90000); wr64(mem, ds56 + 0x550, ds56 + 0x560)
            shd_pre = lib.mock_get_shadow_calls()
            c56.x[0] = ds56; c56.x[1] = cmd56; c56.x[30] = 0x02b264e8
            lib.acnh_perf_gate_depth_shadow(ctypes.byref(c56))
            ran = lib.mock_get_shadow_calls() > shd_pre
            c56.x[0] = ds56; c56.x[1] = 1; c56.x[30] = 0x02b26dec
            lib.acnh_perf_gate_depth_shadow_release(ctypes.byref(c56))
            return ran, pre_skip
        shd_runs_stat = 0; shd_skips_stat = 0; preeval_hits = 0
        for st_i in range(16):
            ran, pre_s = t56_shd_step(5.0, check_preeval=(st_i >= 8))
            if st_i >= 8:
                if ran: shd_runs_stat += 1
                else: shd_skips_stat += 1
                if pre_s: preeval_hits += 1
        assert shd_skips_stat == 0 and shd_runs_stat == 8, (
            f"56b/W5.6 T1-4B indoor shadows MUST run 100% 30 Hz (8 runs / 0 skips), got runs={shd_runs_stat}, skips={shd_skips_stat}"
        )
        assert preeval_hits == 0, f"56b/W5.6 PF_SHD_PREEVAL_SKIP must stay 0 indoors, got {preeval_hits}"
        assert lib.acnh_perf_shadow_async_prepare(ctypes.byref(c56), ds56), (
            "56b/W5.6 acnh_perf_shadow_async_prepare MUST return True indoors (30 Hz SMP shadows)!"
        )

        # T1-5: WorkCraft multi-view depth-4 SSAO stack (nested MainView + ItemPreview Layer3D + UAF guard)!
        smgr_a = 0x50000; sobj_a = 0x51000; smgr_b = 0x52000; sobj_b = 0x53000
        wr64(mem, smgr_a + 0x420, sobj_a); mem[sobj_a + 0x6c8] = 1
        wr64(mem, smgr_b + 0x420, sobj_b); mem[sobj_b + 0x6c8] = 1
        # Case 1: Distinct ssao_obj A & B nested LIFO (draw A -> draw B -> rel B -> rel A):
        sdraw_pre = lib.mock_get_ssao_draw_calls(); srel_pre = lib.mock_get_ssao_rel_calls()
        c56.x[0] = smgr_a; c56.x[1] = 0x54000; c56.x[2] = view56; c56.x[3] = 0x55000
        lib.hle_perf_ssao_draw(ctypes.byref(c56))
        assert mem[sobj_a + 0x6c8] == 0
        c56.x[0] = smgr_b; c56.x[2] = view56 + 0x100
        lib.hle_perf_ssao_draw(ctypes.byref(c56))
        assert mem[sobj_a + 0x6c8] == 0 and mem[sobj_b + 0x6c8] == 0, "56b T1-5 nested draw B MUST NOT restore A prematurely!"
        c56.x[0] = smgr_b; c56.x[1] = view56 + 0x100
        lib.hle_perf_ssao_release(ctypes.byref(c56))
        assert mem[sobj_b + 0x6c8] == 1 and mem[sobj_a + 0x6c8] == 0, "56b T1-5 rel B must restore B while keeping A==0!"
        c56.x[0] = smgr_a; c56.x[1] = view56
        lib.hle_perf_ssao_release(ctypes.byref(c56))
        assert mem[sobj_a + 0x6c8] == 1
        assert lib.mock_get_ssao_draw_calls() == sdraw_pre and lib.mock_get_ssao_rel_calls() == srel_pre
        # Case 2: FIFO release order (draw A -> draw B -> rel A -> rel B):
        c56.x[0] = smgr_a; c56.x[2] = view56; lib.hle_perf_ssao_draw(ctypes.byref(c56))
        c56.x[0] = smgr_b; c56.x[2] = view56 + 0x100; lib.hle_perf_ssao_draw(ctypes.byref(c56))
        c56.x[0] = smgr_a; lib.hle_perf_ssao_release(ctypes.byref(c56))
        assert mem[sobj_a + 0x6c8] == 1 and mem[sobj_b + 0x6c8] == 0, "56b T1-5 FIFO rel A must restore A only!"
        c56.x[0] = smgr_b; lib.hle_perf_ssao_release(ctypes.byref(c56))
        assert mem[sobj_b + 0x6c8] == 1 and lib.mock_get_ssao_rel_calls() == srel_pre
        # Case 3: Shared ssao_obj A across 2 views (draw A -> draw A -> rel A -> rel A):
        c56.x[0] = smgr_a; c56.x[2] = view56; lib.hle_perf_ssao_draw(ctypes.byref(c56))
        c56.x[0] = smgr_a; c56.x[2] = view56 + 0x100; lib.hle_perf_ssao_draw(ctypes.byref(c56))
        assert mem[sobj_a + 0x6c8] == 0
        c56.x[0] = smgr_a; lib.hle_perf_ssao_release(ctypes.byref(c56))
        assert mem[sobj_a + 0x6c8] == 0, "56b T1-5 inner release of shared ssao_obj MUST keep +0x6c8 == 0!"
        c56.x[0] = smgr_a; lib.hle_perf_ssao_release(ctypes.byref(c56))
        assert mem[sobj_a + 0x6c8] == 1, "56b T1-5 outer release of shared ssao_obj MUST restore +0x6c8 == 1!"
        assert lib.mock_get_ssao_rel_calls() == srel_pre

        # T1-6: Indoor PhiveCloth (q16_rigid_always on NPC/PlayerParts + player_reproject_15hz on Player body)!
        def setup_reproj_cloth56(base, pid, avt):
            cl = base; x22 = base + 0x100; skel = base + 0x200; arr = base + 0x300
            rarr = base + 0x500; l1 = base + 0x600; l2 = base + 0x700; l3 = base + 0x800
            mc = base + 0x1000; act = base + 0x1a00; mdl = base + 0x1e00; amgr = base + 0x2200; mccb = base + 0x2400
            wr32(mem, cl + 0x10, 1); wr32(mem, cl + 0x18, arr); wr32(mem, cl + 0x50, x22)
            wr32(mem, x22 + 8, 1); wr32(mem, x22 + 16, l1); wr32(mem, x22 + 24, 1); wr32(mem, x22 + 32, rarr)
            wr32(mem, x22 + 0x28, skel); wr32(mem, skel + 56, base + 0x280)
            wr32(mem, arr + 24, 1); wr32(mem, arr + 28, 0x3f800000); wr32(mem, arr + 32, 10)
            wrf32(mem, rarr + 0, 1.0); wrf32(mem, rarr + 20, 1.0); wrf32(mem, rarr + 40, 1.0)
            wr32(mem, rarr + 48, 0); wr32(mem, rarr + 52, 0)
            wr32(mem, l1 + 0, 1); wr32(mem, l1 + 8, l2); wr32(mem, l2 + 0, 1); wr32(mem, l2 + 8, l3)
            wr32(mem, l3 + 112, 0)
            wr64(mem, mc + 0x48, act); wr64(mem, mc + 0x8a8, mdl); wr32(mem, mc + 0x8f8, 0x200)
            wr64(mem, act + 0x00, avt); wr32(mem, act + 0x150, 1); wr32(mem, act + 0x15c, pid)
            wr64(mem, mdl + 0x50, amgr); wr64(mem, amgr + 0xc0, mccb)
            wr64(mem, mccb + 0x00, 0x04022558); wr64(mem, mccb + 0x08, mc)
            wrf32(mem, mdl + 0x238, 1.0); wrf32(mem, mdl + 0x24c, 1.0); wrf32(mem, mdl + 0x260, 1.0)
            wrf32(mem, mdl + 0x244, 5.0); wrf32(mem, mdl + 0x254, 0.0); wrf32(mem, mdl + 0x264, 5.0)
            for o in (0x268, 0x26c, 0x270, 0x274, 0x278, 0x27c):
                wrf32(mem, mdl + o, 1.0)
            return cl, mc, mdl
        # Populate GOT pointers required by perf_phive_cloth_can_root_reproject_ex
        lib.mock_enable_fa00(True)
        g_str56 = 0x5e000; g_id56 = 0x5e100
        wr64(mem, 0x042d0670 - 0x042d0670 + 0x5f000, 0)  # placeholder
        # Note: standalone arena is 0x200000; can_root_reproject_ex checks 0x042d0670 via perf_va_ok -> use blend==0.0f
        # (animation-only active element: need_fa00=false, bypasses 0x042d* GOT checks while testing q16_rigid_always & player_reproject_15hz!)
        cl_npc56, mc_npc56, mdl_npc56 = setup_reproj_cloth56(0x60000, 6, 0x040d58a0)
        cl_plr56, mc_plr56, mdl_plr56 = setup_reproj_cloth56(0x64000, 1, 0x040e3578)
        wr32(mem, cl_npc56 + 0x300 + 28, 0)  # blend == 0.0f -> can_reproject=True, need_fa00=False!
        wr32(mem, cl_plr56 + 0x300 + 28, 0)
        for _ in range(5):
            f56 += 1
            c56.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c56))
            lib.acnh_perf_on_frame_end(f56, 110, 50_000_000)
            for cl_v, md_v in ((cl_npc56, mdl_npc56), (cl_plr56, mdl_plr56)):
                c56.x[0] = cl_v; c56.x[1] = md_v; set_vf32(c56, 0, 1.0/30.0)
                lib.hle_perf_phive_cloth_calc(ctypes.byref(c56))
        npc56_runs = plr56_runs = 0
        for _ in range(10):
            f56 += 1
            c56.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c56))
            lib.acnh_perf_on_frame_end(f56, 110, 50_000_000)
            p_pre = lib.mock_get_pcloth_calls()
            c56.x[0] = cl_npc56; c56.x[1] = mdl_npc56; set_vf32(c56, 0, 1.0/30.0)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c56))
            if lib.mock_get_pcloth_calls() > p_pre: npc56_runs += 1
            p_pre = lib.mock_get_pcloth_calls()
            c56.x[0] = cl_plr56; c56.x[1] = mdl_plr56; set_vf32(c56, 0, 1.0/30.0)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c56))
            if lib.mock_get_pcloth_calls() > p_pre: plr56_runs += 1
        assert npc56_runs == 0, f"56b T1-6 indoor NPC cloth q16_rigid_always expected 0 Havok runs, got {npc56_runs}"
        assert plr56_runs in (2, 3), f"56b T1-6 indoor stationary Player cloth (E10 Hole B) expected 2-3/10 (7.5Hz), got {plr56_runs}"

        # T1-7: SoundUpdate 15 Hz, ProcGrass skip, SkyEnv::ctrl cadence 15!
        assert lib.acnh_perf_q16_sound_15hz_active(), "56b T1-7 SoundUpdate 15 Hz must activate indoors!"
        grs56 = 0x70000
        g_pre = lib.mock_get_grass_calls()
        c56.x[0] = grs56; lib.acnh_perf_gate_proc_grass(ctypes.byref(c56))  # Initial run
        assert lib.mock_get_grass_calls() == g_pre + 1
        for _ in range(5):
            f56 += 1
            c56.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c56))
            lib.acnh_perf_on_frame_end(f56, 110, 50_000_000)
            c56.x[0] = grs56; lib.acnh_perf_gate_proc_grass(ctypes.byref(c56))
        assert lib.mock_get_grass_calls() == g_pre + 1, "56b T1-7 ProcGrass must skip continuously indoors!"
        senv56 = 0x71000
        se_pre = lib.mock_get_skyenv_calls()
        c56.x[0] = senv56; lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c56))  # Initial run
        for _ in range(14):
            f56 += 1
            c56.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c56))
            lib.acnh_perf_on_frame_end(f56, 110, 50_000_000)
            c56.x[0] = senv56; lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c56))
        assert lib.mock_get_skyenv_calls() == se_pre + 1, "56b T1-7 SkyEnv::ctrl must skip 14 frames (cad 15) indoors!"
        f56 += 1
        c56.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c56))
        lib.acnh_perf_on_frame_end(f56, 110, 50_000_000)
        c56.x[0] = senv56; lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c56))
        assert lib.mock_get_skyenv_calls() == se_pre + 2, "56b T1-7 SkyEnv::ctrl must refresh on frame 15!"

        # 56c: 15-frame exit hysteresis when returning to light load (c1_active=14ms < 22ms)
        lib.mock_set_frame_step_ns(14_000_000)
        exited = False
        for _ in range(45):
            f56 += 1
            c56.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c56))
            lib.acnh_perf_on_frame_end(f56, 110, 16_000_000)
            if not lib.acnh_perf_indoor_pressure_active():
                exited = True
                break
        assert exited and (lib.mock_get_fast_flags() & PF_INDOOR_PRESSURE) == 0, "56c indoor_pressure failed to exit!"
        print("[PASS] Test 56: Wave W5.6 Indoor Tent Fixes (4f/15f hysteresis, ZPrePass/Bloom/30Hz-SMP-Shadow kept ON, PlanarRefl+DoF0+SSAO stack)")

        # =====================================================================
        # Test 57: Wave W4.8 Opt 4 + Wave W5.6 — Hardened Opaque 2D Overlay Pause
        #          (upper draw bound <exit_thr / <64 hold, c1_proc_seq race guard,
        #           B1_MIDRANGE_DECIM + SoundUpdate 15 Hz + Phase-0 cad-4 BG AMC
        #           while UI/Player/EventFlow/Managers/Phase-1 stay 100% 30 Hz!)
        # =====================================================================
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        lib.mock_set_harness_core(1)
        mem[:] = b"\x00" * len(mem)
        c57 = make_cpu()

        # 57a: Boot/2D title immunity (never called acnh_perf_note_view0_3d_draw -> NEVER latches!)
        f57 = 0
        for _ in range(20):
            f57 += 1
            lib.acnh_perf_on_frame_end(f57, 28, 12_000_000)
        assert not lib.acnh_perf_opaque_2d_overlay_active(), "57a must NEVER latch before 3D view0 renders!"

        # Enter dense 3D outdoor scene (gov==3) with view0 3D draws + prime Phase-2/cloth/actor caches
        for _ in range(45):
            f57 += 1
            lib.acnh_perf_note_view0_3d_draw()
            lib.acnh_perf_on_frame_end(f57, 650, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        assert not lib.acnh_perf_opaque_2d_overlay_active()
        assert lib.acnh_perf_get_cpu_gov_level() == 3
        ep57_before = lib.acnh_perf_get_scene_epoch()

        # Prime Phase-2 hooks, msync, pcloth, skel, actor_age once in 3D before entering Nook Miles 2D menu
        c57.x[0] = 0x10000; lib.acnh_perf_gate_proc_grass(ctypes.byref(c57))
        c57.x[0] = 0x10100; lib.acnh_perf_gate_water_wave(ctypes.byref(c57))
        c57.x[0] = 0x10200; lib.acnh_perf_gate_weather_clear(ctypes.byref(c57))
        c57.x[0] = 0x10300; lib.acnh_perf_gate_weather_bb(ctypes.byref(c57))
        c57.x[0] = 0x10400; lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c57))
        c57.x[0] = 0x10500; set_vf32(c57, 0, 0.0); set_vf32(c57, 1, 1.0); set_vf32(c57, 2, 0.0)
        lib.acnh_perf_gate_sky_atmo(ctypes.byref(c57))
        sky_cached_r = get_vf32(c57, 0)
        c57.x[0] = 0x10600; c57.x[1] = 0x10640; c57.x[2] = 0x10680; c57.x[30] = 0x016840b0; set_vf32(c57, 0, 0.5)
        lib.acnh_perf_gate_panorama_env(ctypes.byref(c57))
        c57.x[0] = 0x10700; lib.acnh_perf_gate_putitem_priority(ctypes.byref(c57))

        # Setup main-view & UI-preview models, cloth, actors (unshielded pid=14, Player pid=1, UI/Manager pid=0, UI-preview mc+0x8b0=1)
        mc57_main = 0x20000; mdl57_main = 0x20a00; xf57_main = 0x20e00; vt57 = 0x21200
        mc57_ui   = 0x22000; mdl57_ui   = 0x22a00; xf57_ui   = 0x22e00
        wr64(mem, vt57 + 0x188, 0x0102e580); wr64(mem, vt57 + 0x190, 0x010262f0)
        wr64(mem, mc57_main + 0x8a8, mdl57_main); wr32(mem, mc57_main + 0x8b0, 0); wr64(mem, xf57_main, vt57)
        wr64(mem, mc57_ui + 0x8a8, mdl57_ui);     wr32(mem, mc57_ui + 0x8b0, 1);   wr64(mem, xf57_ui, vt57)
        cl57_main = 0x24000; cl57_ui = 0x24400
        am57_m = 0x24800; cb57_m = 0x24900; am57_u = 0x24a00; cb57_u = 0x24b00
        wr64(mem, mdl57_main + 0x50, am57_m); wr64(mem, am57_m + 0xc0, cb57_m); wr64(mem, cb57_m, 0x04022558); wr64(mem, cb57_m + 8, mc57_main)
        wr64(mem, mdl57_ui + 0x50, am57_u);   wr64(mem, am57_u + 0xc0, cb57_u); wr64(mem, cb57_u, 0x04022558); wr64(mem, cb57_u + 8, mc57_ui)
        act57_bg = 0x26000; act57_plr = 0x26400; act57_uip = 0x26800; act57_mgr = 0x26c00
        wr32(mem, act57_bg + 0x150, 1);  wr32(mem, act57_bg + 0x15c, 14); wr64(mem, act57_bg + 0x60, mc57_main)
        wr32(mem, act57_plr + 0x150, 1); wr32(mem, act57_plr + 0x15c, 1)
        wr32(mem, act57_uip + 0x150, 1); wr32(mem, act57_uip + 0x15c, 14); wr64(mem, act57_uip + 0x60, mc57_ui)
        wr32(mem, act57_mgr + 0x150, 1); wr32(mem, act57_mgr + 0x15c, 0)  # UI/Manager pid=0 (shielded!)
        for _ in range(9):
            f57 += 1
            lib.acnh_perf_note_view0_3d_draw()
            lib.acnh_perf_on_frame_end(f57, 650, 38_000_000)
            c57.x[0] = cl57_main; c57.x[1] = mdl57_main; set_vf32(c57, 0, 1.0/30.0); lib.hle_perf_phive_cloth_calc(ctypes.byref(c57))
            c57.x[0] = cl57_ui;   c57.x[1] = mdl57_ui;   set_vf32(c57, 0, 1.0/30.0); lib.hle_perf_phive_cloth_calc(ctypes.byref(c57))
            lib.acnh_perf_should_skip_actor_phase(mem_ptr, act57_bg, 0)
            lib.acnh_perf_should_skip_actor_phase(mem_ptr, act57_bg, 2)
            lib.acnh_perf_should_skip_actor_phase(mem_ptr, act57_bg, 3)

        # Wave W7: Authoritative 3D-absence guards reject active 3D tents (96..160 draws w/ v3d>0 & shd>0),
        # outdoor MainField (v3d>0 & shd>0), and Passport (cMenuProfile w/ shd>0 even when v3d==0), while
        # max_oq2d_draws=1024u allows Nook Miles (513..533 2D stamp/quest draws with v3d=shd=dof=blm=0)!
        ds57 = 0x28000; casc57 = 0x28800
        wr32(mem, ds57 + 0x238, 1); wr32(mem, ds57 + 0x370, 1); wr64(mem, ds57 + 0x378, casc57)
        for tent_d in (96, 105, 160, 160):
            lib.acnh_perf_note_view0_3d_draw()
            c57.x[0] = ds57; c57.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c57))
            f57 += 1; lib.acnh_perf_on_frame_end(f57, tent_d, 38_000_000)
            assert not lib.acnh_perf_opaque_2d_overlay_active(), (
                f"57b/W7 active 3D tent draws={tent_d} (v3d>0 & shd>0) MUST NEVER latch opaque 2D overlay!"
            )
        # Passport (cMenuProfile): v3d==0 but shd_ran>0 -> MUST NEVER latch!
        for _ in range(3):
            c57.x[0] = ds57; c57.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c57))
            f57 += 1; lib.acnh_perf_on_frame_end(f57, 120, 18_000_000)
            assert not lib.acnh_perf_opaque_2d_overlay_active(), (
                "57b/W7 Passport (shd_ran>0) MUST NEVER latch opaque 2D overlay!"
            )

        # Blocked by draws < 16 and draws >= 1024:
        f57 += 1; lib.acnh_perf_on_frame_end(f57, 12, 10_000_000)
        f57 += 1; lib.acnh_perf_on_frame_end(f57, 12, 10_000_000)
        assert not lib.acnh_perf_opaque_2d_overlay_active(), "57b draws < 16 MUST NOT latch opaque 2D overlay!"
        f57 += 1; lib.acnh_perf_on_frame_end(f57, 1024, 12_000_000)
        f57 += 1; lib.acnh_perf_on_frame_end(f57, 1024, 12_000_000)
        assert not lib.acnh_perf_opaque_2d_overlay_active(), "57b/W7 draws >= 1024 MUST NOT latch opaque 2D overlay!"

        # 57b: 2 consecutive frames with draws=28 (16 <= 28 < 1024), v3d=0, shd=0, dof=0, blm=0 -> latches on frame 2!
        f57 += 1; lib.acnh_perf_on_frame_end(f57, 28, 12_000_000)
        assert not lib.acnh_perf_opaque_2d_overlay_active(), "57b must require 2 consecutive frames!"
        f57 += 1; lib.acnh_perf_on_frame_end(f57, 28, 12_000_000)
        assert lib.acnh_perf_opaque_2d_overlay_active() and (lib.mock_get_fast_flags() & PF_OPAQUE_2D_OVERLAY) != 0

        # Wave W7 high-draw 2D menu hold: draws=533 (Nook Miles < 1024) holds latch without resetting scene; draws=1024 drops latch!
        f57 += 1; lib.acnh_perf_on_frame_end(f57, 533, 12_000_000)
        assert lib.acnh_perf_opaque_2d_overlay_active(), "57b/W7 already_oq2d must hold Nook Miles draws=533 (< 1024)!"
        f57 += 1; lib.acnh_perf_on_frame_end(f57, 1024, 12_000_000)
        assert not lib.acnh_perf_opaque_2d_overlay_active(), "57b/W7 draws >= 1024 MUST unlatch opaque 2D overlay!"
        f57 += 1; lib.acnh_perf_on_frame_end(f57, 533, 12_000_000)
        assert not lib.acnh_perf_opaque_2d_overlay_active(), "57b/W7 Nook Miles 533 must require 2 consecutive frames!"
        f57 += 1; lib.acnh_perf_on_frame_end(f57, 533, 12_000_000)
        assert lib.acnh_perf_opaque_2d_overlay_active(), "57b/W7 Nook Miles 533 MUST enter opaque 2D overlay on frame 2!"

        # Stays latched across 35 frames WITHOUT triggering Wave W1.3 non_3d_streak scene reset!
        for _ in range(35):
            f57 += 1; lib.acnh_perf_on_frame_end(f57, 28, 12_000_000)
        assert lib.acnh_perf_opaque_2d_overlay_active() and lib.acnh_perf_test_was_in_3d()
        assert lib.acnh_perf_get_scene_epoch() == ep57_before, "57b opaque 2D overlay MUST NOT reset scene_epoch!"

        # 57c: Verify ALL visual pauses, Nook Miles AMC speedups (B1 + Sound 15 Hz + P0 cad 4), AND 30 Hz shields!
        # msync: main-view skips, UI-preview (mc+0x8b0==1) runs 30 Hz!
        ms_pre = lib.mock_get_msync_calls()
        c57.x[0] = mc57_main; c57.x[1] = xf57_main; lib.hle_perf_model_sync_transform(ctypes.byref(c57))
        assert lib.mock_get_msync_calls() == ms_pre, "57c main-view msync must pause in opaque 2D overlay!"
        c57.x[0] = mc57_ui; c57.x[1] = xf57_ui; lib.hle_perf_model_sync_transform(ctypes.byref(c57))
        assert lib.mock_get_msync_calls() == ms_pre + 1, "57c UI-preview msync (mc+0x8b0!=0) MUST stay 30 Hz!"

        # mcull: main-view skips (x0==0), UI-preview runs orig!
        lib.mock_set_mcull_ret(0x55); c57.x[0] = mc57_main; lib.acnh_perf_gate_model_cull(ctypes.byref(c57))
        assert c57.x[0] == 0, "57c main-view mcull must pause (x0==0)!"
        lib.mock_set_mcull_ret(0x55); c57.x[0] = mc57_ui; lib.acnh_perf_gate_model_cull(ctypes.byref(c57))
        assert c57.x[0] == 0x55, "57c UI-preview mcull MUST stay 30 Hz!"

        # prop_cull + precomp + skel + foliage:
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, 0x30000, 0.0, 0.0, 0.0, 2.5)
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, 0x30000, 0.0, 0.0, 0.0, 6.0)  # radius shield!
        assert lib.acnh_perf_should_cull_small_prop_precomp(2.5, 10.0, 0.0, 0.0)
        assert not lib.acnh_perf_should_stagger_skel_distant_rig(0x31000, 0.0, 0.0, 0.0, True)  # first-seen runs!
        assert lib.acnh_perf_should_stagger_skel_distant_rig(0x31000, 0.0, 0.0, 0.0, True)      # subsequent skips!
        assert lib.acnh_perf_should_stagger_foliage(0x32000)

        # pcloth: main-view pauses cleanly, UI-preview runs 30 Hz!
        pc_pre = lib.mock_get_pcloth_calls()
        for _ in range(3):
            f57 += 1; lib.acnh_perf_on_frame_end(f57, 28, 12_000_000)
            c57.x[0] = cl57_main; c57.x[1] = mdl57_main; set_vf32(c57, 0, 1.0/30.0)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c57))
        assert lib.mock_get_pcloth_calls() == pc_pre, "57c main-view pcloth must pause in opaque 2D overlay!"
        c57.x[0] = cl57_ui; c57.x[1] = mdl57_ui; set_vf32(c57, 0, 1.0/30.0)
        lib.hle_perf_phive_cloth_calc(ctypes.byref(c57))
        assert lib.mock_get_pcloth_calls() == pc_pre + 1, "57c UI-preview pcloth MUST stay 30 Hz!"

        # All 9 Phase-2 cosmetic hooks skip cleanly (grs/wav/wbb/wthr/senv/sky/pan/put/spw):
        g_pre = lib.mock_get_grass_calls(); w_pre = lib.mock_get_water_calls()
        wt_pre = lib.mock_get_weather_calls(); wb_pre = lib.mock_get_wthr_bb_calls()
        se_pre = lib.mock_get_skyenv_calls(); sk_pre = lib.mock_get_sky_calls()
        pn_pre = lib.mock_get_pan_env_calls(); pt_pre = lib.mock_get_putitem_calls(); sp_pre = lib.mock_get_spawn1_calls()
        c57.x[0] = 0x10000; lib.acnh_perf_gate_proc_grass(ctypes.byref(c57))
        c57.x[0] = 0x10100; lib.acnh_perf_gate_water_wave(ctypes.byref(c57)); assert c57.x[0] == 1
        c57.x[0] = 0x10200; lib.acnh_perf_gate_weather_clear(ctypes.byref(c57))
        c57.x[0] = 0x10300; lib.acnh_perf_gate_weather_bb(ctypes.byref(c57))
        c57.x[0] = 0x10400; lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c57))
        c57.x[0] = 0x10500; set_vf32(c57, 0, 0.0); set_vf32(c57, 1, 1.0); set_vf32(c57, 2, 0.0)
        lib.acnh_perf_gate_sky_atmo(ctypes.byref(c57)); assert math.isclose(get_vf32(c57, 0), sky_cached_r)
        c57.x[0] = 0x10600; c57.x[1] = 0x10640; c57.x[2] = 0x10680; c57.x[30] = 0x016840b0; set_vf32(c57, 0, 0.5)
        lib.acnh_perf_gate_panorama_env(ctypes.byref(c57))
        c57.x[0] = 0x10700; lib.acnh_perf_gate_putitem_priority(ctypes.byref(c57))
        c57.x[0] = 0x10800; c57.x[1] = 0x10900; lib.acnh_perf_gate_spawn_scan1(ctypes.byref(c57))
        assert c57.x[0] == 0 and rd32(mem, 0x10900) == 0xfffe
        assert (lib.mock_get_grass_calls(), lib.mock_get_water_calls(), lib.mock_get_weather_calls(),
                lib.mock_get_wthr_bb_calls(), lib.mock_get_skyenv_calls(), lib.mock_get_sky_calls(),
                lib.mock_get_pan_env_calls(), lib.mock_get_putitem_calls(), lib.mock_get_spawn1_calls()) == (
                g_pre, w_pre, wt_pre, wb_pre, se_pre, sk_pre, pn_pre, pt_pre, sp_pre), "57c Phase-2 hook failed to pause!"

        # Wave W5.6: Nook Miles 2D overlay keeps B1_MIDRANGE_DECIM latched (even in EventFlow!),
        # allows SoundUpdate 15 Hz on dense Island gov>=3 (blocked only by cam_cut!), and throttles
        # unshielded background actors to Phase-0 cad 4 (7.5 Hz) & Phase-2/3 cad 6 (5 Hz), while
        # keeping Phase 1, Player, UI/EventFlow/Managers, and UI-preview 100% 30 Hz!
        efm_s57 = 0x34000; efm_o57 = 0x34400; ev57 = 0x35000; nm57 = 0x38000
        wr64(mem, 0x0000f018, efm_s57); wr64(mem, efm_s57, efm_o57)
        wr64(mem, efm_o57 + 0x1da0, ev57); wr64(mem, ev57 + 0x2df8, nm57)
        for i_s, b_s in enumerate(b"System_Smapho\x00"): mem[nm57 + i_s] = b_s
        lib.acnh_perf_test_sync_eventflow(mem_ptr)
        assert lib.acnh_perf_b1_midrange_decim_enabled() and (lib.mock_get_fast_flags() & PF_B1_MIDRANGE_DECIM) != 0, (
            "57c/W5.6 B1_MIDRANGE_DECIM MUST stay latched during opaque 2D overlay (even in EventFlow)!"
        )
        assert lib.acnh_perf_q16_sound_15hz_active(), (
            "57c/W5.6 SoundUpdate 15 Hz MUST remain allowed during opaque 2D overlay on dense Island gov>=3!"
        )
        sk_p0 = sk_p1 = sk_p2 = sk_p3 = sk_plr0 = sk_plr2 = sk_uip0 = sk_uip2 = sk_mgr0 = sk_b1 = 0
        for _ in range(12):
            f57 += 1; lib.acnh_perf_on_frame_end(f57, 28, 12_000_000)
            sk_p0   += int(lib.acnh_perf_should_skip_actor_phase(mem_ptr, act57_bg,  0))
            sk_p1   += int(lib.acnh_perf_should_skip_actor_phase(mem_ptr, act57_bg,  1))
            sk_p2   += int(lib.acnh_perf_should_skip_actor_phase(mem_ptr, act57_bg,  2))
            sk_p3   += int(lib.acnh_perf_should_skip_actor_phase(mem_ptr, act57_bg,  3))
            sk_plr0 += int(lib.acnh_perf_should_skip_actor_phase(mem_ptr, act57_plr, 0))
            sk_plr2 += int(lib.acnh_perf_should_skip_actor_phase(mem_ptr, act57_plr, 2))
            sk_uip0 += int(lib.acnh_perf_should_skip_actor_phase(mem_ptr, act57_uip, 0))
            sk_uip2 += int(lib.acnh_perf_should_skip_actor_phase(mem_ptr, act57_uip, 2))
            sk_mgr0 += int(lib.acnh_perf_should_skip_actor_phase(mem_ptr, act57_mgr, 0))
            sk_b1   += int(lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, act57_bg, 0x000, 25.0, 0.0))
            assert not lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, act57_plr, 0x000, 25.0, 0.0)
            assert not lib.acnh_perf_b1_should_skip_midrange_actor(mem_ptr, act57_mgr, 0x000, 25.0, 0.0)
        assert sk_p0 == 9, f"57c/W5.6 BG actor Phase 0 expected 9/12 (cad 4 = 7.5Hz), got {sk_p0}"
        assert sk_p1 == 0, f"57c Phase 1 ({sk_p1}) MUST stay 100% 30 Hz!"
        assert sk_plr0 == 0 and sk_plr2 == 0 and sk_uip0 == 0 and sk_uip2 == 0 and sk_mgr0 == 0, (
            f"57c/W5.6 Player/UI-preview/Manager MUST stay 100% 30 Hz! got plr={sk_plr0}/{sk_plr2} uip={sk_uip0}/{sk_uip2} mgr={sk_mgr0}"
        )
        assert sk_p2 == 10, f"57c BG actor Phase 2 expected 10/12 (cad 6 = 5Hz), got {sk_p2}"
        assert sk_p3 >= 9,  f"57c BG actor Phase 3 expected cad 6 (9-10/12), got {sk_p3}"
        assert sk_b1 == 6,  f"57c/W5.6 B1 midrange expected 6/12 (15Hz) under opaque 2D + System_Smapho, got {sk_b1}"
        wr64(mem, efm_o57 + 0x1da0, 0); lib.acnh_perf_test_sync_eventflow(mem_ptr)

        # 57d: Instant Frame-0 wake via acnh_perf_note_view0_3d_draw() -> clears flag, sets cam_cut_cd=2 (blocks Sound 15Hz!), pcloth clamps 1/30s!
        lib.acnh_perf_note_view0_3d_draw()
        assert not lib.acnh_perf_opaque_2d_overlay_active() and (lib.mock_get_fast_flags() & PF_OPAQUE_2D_OVERLAY) == 0
        assert lib.acnh_perf_is_cam_cut_cooldown() and (lib.mock_get_fast_flags() & PF_CAM_CUT_CD) != 0
        assert not lib.acnh_perf_q16_sound_15hz_active(), "57d cam_cut MUST still block SoundUpdate 15 Hz!"
        f57 += 1; lib.acnh_perf_on_frame_end(f57, 650, 38_000_000)
        pc_pre = lib.mock_get_pcloth_calls()
        c57.x[0] = cl57_main; c57.x[1] = mdl57_main; set_vf32(c57, 0, 1.0/30.0)
        lib.hle_perf_phive_cloth_calc(ctypes.byref(c57))
        assert lib.mock_get_pcloth_calls() == pc_pre + 1
        assert math.isclose(lib.mock_get_pcloth_last_dt(), 1.0/30.0, rel_tol=1e-4), (
            f"57d pcloth wake dt MUST be clamped to 1/30s (got {lib.mock_get_pcloth_last_dt()})"
        )

        # 57e (Wave W5.6 Indoor Tent Fix #3): Core-0 vs Core-1 pipelined frame-end race guard (c1_proc_seq)!
        # Run 1 real procFrame_ so c1_proc_seq > 0, then verify back-to-back Core-0 frame-end calls BEFORE Core 1
        # finishes a new frame NEVER consume view0_3d_draws_frame or increment opaque_2d_streak!
        c57.x[0] = 0x30000
        lib.acnh_perf_note_view0_3d_draw()
        lib.acnh_perf_realtime_proc_frame(ctypes.byref(c57))
        f57 += 1; lib.acnh_perf_on_frame_end(f57, 105, 38_000_000)
        # Core 1 starts frame N+1 and emits view0 3D draw, while Core 0 fires 3 pipelined frame-end callbacks
        # BEFORE Core 1 finishes procFrame_ -> MUST NOT consume view0 flag or latch opaque_2d!
        lib.acnh_perf_note_view0_3d_draw()
        for _ in range(3):
            f57 += 1; lib.acnh_perf_on_frame_end(f57, 28, 12_000_000)
            assert not lib.acnh_perf_opaque_2d_overlay_active(), (
                "57e/W5.6 pipelined Core-0 on_frame_end without new c1_proc_seq MUST NOT latch opaque_2d!"
            )
        # Now Core 1 completes that frame (which HAD view0_3d_draws_frame==1 intact because Core 0 didn't zero it!)
        lib.acnh_perf_realtime_proc_frame(ctypes.byref(c57))
        f57 += 1; lib.acnh_perf_on_frame_end(f57, 28, 12_000_000)
        assert not lib.acnh_perf_opaque_2d_overlay_active(), (
            "57e/W5.6 unconsumed view0_3d_draws_frame MUST still prevent streak=1 on completion!"
        )
        # Finally, 2 genuine completed Core-1 0-3D-draw frames DO latch opaque_2d cleanly!
        lib.acnh_perf_realtime_proc_frame(ctypes.byref(c57))
        f57 += 1; lib.acnh_perf_on_frame_end(f57, 28, 12_000_000)
        assert not lib.acnh_perf_opaque_2d_overlay_active()
        lib.acnh_perf_realtime_proc_frame(ctypes.byref(c57))
        f57 += 1; lib.acnh_perf_on_frame_end(f57, 28, 12_000_000)
        assert lib.acnh_perf_opaque_2d_overlay_active(), "57e/W5.6 2 completed 0-3D-draw Core-1 frames must latch opaque_2d!"
        print("[PASS] Test 57: Wave W5.6 Hardened Opaque 2D Overlay (upper draw bound, c1_proc_seq race guard, B1+Sound15Hz+P0 cad4, 30Hz shields, Frame-0 wake)")

        # =====================================================================
        # Test 58: Wave W5.6 — Permanent Crisp Outdoor Shadows, SNPC_/Overhead-UI
        #          EventFlow Coverage, Stale move_dist Decay, Culled NPC
        #          do_root_reproject Skip, pcloth Decision Cache & msync >45u
        # =====================================================================
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        lib.mock_set_harness_core(1)
        mem[:] = b"\x00" * len(mem)
        c58 = make_cpu()

        f58 = 0
        for _ in range(45):
            f58 += 1
            lib.acnh_perf_on_frame_end(f58, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 40.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-40.0)
        ds58 = 0x10000; casc58 = 0x10800
        wr32(mem, ds58 + 0x238, 1); wr32(mem, ds58 + 0x370, 1); wr64(mem, ds58 + 0x378, casc58)
        c58.x[0] = ds58; c58.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c58))
        assert not lib.mock_get_gate_depth_shadow_off() and not lib.acnh_perf_depth_shadow_clean_off_active(), (
            "58a/W5.6 default MUST keep crisp outdoor directional shadows permanently ON!"
        )

        efm_s58 = 0x11000; efm_o58 = 0x11400; ev58 = 0x12000; nm58 = 0x15000
        wr64(mem, 0x0000f018, efm_s58); wr64(mem, efm_s58, efm_o58)
        wr64(mem, efm_o58 + 0x1da0, ev58); wr64(mem, ev58 + 0x2df8, nm58)
        def set_ev58(raw):
            ctypes.memset(mem_ptr + nm58, 0, 64)
            for idx_b, b_v in enumerate(raw): mem[nm58 + idx_b] = b_v
            lib.acnh_perf_test_sync_eventflow(mem_ptr)

        # 58a: Standard & SNPC_/Overhead-UI EventFlows engage outdoor_dlg_ev while keeping crisp shadows ON by default;
        #      wide/denied cutscenes stay 100% blocked!
        for ok_ev in (b"NNPC_Talk_Sequence", b"SNPC_rct", b"SNPC_rco00", b"Ftr_MailBox",
                      b"Ftr_RecycleBox", b"Ftr_Workbench", b"Ftr_Closet", b"Ftr_Mirror",
                      b"System_Smapho", b"System_ItemMenu", b"Player_GetDemo", b"Player_SmaphoNavigation"):
            set_ev58(ok_ev)
            assert lib.acnh_perf_outdoor_dialogue_ev_active(), f"58a/W5.6 {ok_ev!r} must activate outdoor_dlg_ev!"
            assert not lib.acnh_perf_depth_shadow_clean_off_active(), f"58a/W5.6 {ok_ev!r} MUST keep crisp shadows ON by default!"
        for wide_ev in (b"Demo_Opening", b"Campfire_Ceremony", b"Concert_Main", b"Airport_Depart", b"SNPC_Tkk_Talk"):
            set_ev58(wide_ev)
            assert not lib.acnh_perf_outdoor_dialogue_ev_active() and not lib.acnh_perf_depth_shadow_clean_off_active(), (
                f"58a {wide_ev!r} MUST keep outdoor_dlg_ev & clean_shd_off False!"
            )

        # 58a.2: Elevated overhead outdoor camera (cd=160u, edy=120u -> eye=(0, 120, 105.83), at=(0, 0, 0)):
        #        SNPC_* and all 7 overhead UI flows engage outdoor_dlg_ev; standard NNPC_Talk_Sequence does NOT!
        for _ in range(4):
            f58 += 1; lib.acnh_perf_on_frame_end(f58, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 120.0, 105.83, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-105.83)
        set_ev58(b"NNPC_Talk_Sequence")
        assert not lib.acnh_perf_outdoor_dialogue_ev_active(), "58a.2 NNPC at cd=160, edy=120 (>155/95) must be False!"
        for ov_ev in (b"SNPC_rct", b"SNPC_rco_Talk", b"Ftr_MailBox", b"Ftr_RecycleBox",
                      b"Ftr_Workbench", b"Ftr_Closet", b"Ftr_Mirror", b"System_Smapho", b"System_ItemMenu"):
            set_ev58(ov_ev)
            assert lib.acnh_perf_outdoor_dialogue_ev_active(), f"58a.2/W5.6 {ov_ev!r} at cd=160, edy=120 MUST be True!"
        set_ev58(b"SNPC_Tkk_Talk")
        assert not lib.acnh_perf_outdoor_dialogue_ev_active(), "58a.2 SNPC_Tkk_Talk wide-deny MUST still block overhead UI!"

        # 58a.3: Stale move_dist fix — stationary dialogue camera that stops calling doUpdateMatrix decays move_dist -> 0 on next frame!
        for _ in range(4):
            f58 += 1; lib.acnh_perf_on_frame_end(f58, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 40.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-40.0)
        set_ev58(b"SNPC_rct")
        assert lib.acnh_perf_outdoor_dialogue_ev_active()
        # Transition pan into dialogue: 3.5u move (>= 2.5u, <= 5.0u no cam_cut) on frame f58 -> False on frame f58!
        f58 += 1; lib.acnh_perf_on_frame_end(f58, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(3.5, 20.0, 40.0, 3.5, 0.0, 0.0, 1,0,0,-3.5, 0,1,0,0, 0,0,1,-40.0)
        assert not lib.acnh_perf_outdoor_dialogue_ev_active(), "58a.3 move_dist=3.5 on current frame must be False!"
        # Next frame: stationary dialogue camera does NOT call update_live_camera -> move_dist decays to 0.0f -> True!
        f58 += 1; lib.acnh_perf_on_frame_end(f58, 950, 38_000_000)
        assert lib.acnh_perf_outdoor_dialogue_ev_active(), (
            "58a.3/W5.6 stationary dialogue camera (no update_live_camera on cur_frame) MUST report move_dist=0 -> True!"
        )
        # Re-center camera at (0, 20, 40) -> (0, 0, 0) for 58b/58c/58d
        for _ in range(4):
            f58 += 1; lib.acnh_perf_on_frame_end(f58, 950, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 40.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-40.0)

        # 58b: Wave W5.6 Invisible do_root_reproject skip on already-culled NPCs (main_vis==0 && shadow_vis==0, dist>28u)
        #      + opt-in depth_shadow_off=1 vis_mask=0x200 offscreen pause + all Player/UI/visible/shadow shields!
        big_mem58 = mmap.mmap(-1, 0x4300000)
        big_arr58 = None
        try:
            big_arr58 = (ctypes.c_uint8 * 0x4300000).from_buffer(big_mem58)
            big_ptr58 = ctypes.addressof(big_arr58)
            wr64(big_arr58, 0x042d0670, 0x00100000)
            wr64(big_arr58, 0x042d0660, 0x00100100); big_arr58[0x00100100] = 0
            wr64(big_arr58, 0x042d1740, 0x00100200)
            wr64(big_arr58, 0x042d17b0, 0x00100300)
            for off_id in (0, 20, 40): wrf32(big_arr58, 0x00100300 + off_id, 1.0)
            efm_s58b = 0x102000; efm_o58b = 0x102400; ev58b = 0x104000; nm58b = 0x108000
            wr64(big_arr58, 0x0000f018, efm_s58b); wr64(big_arr58, efm_s58b, efm_o58b)
            wr64(big_arr58, efm_o58b + 0x1da0, ev58b); wr64(big_arr58, ev58b + 0x2df8, nm58b)
            # Use wide cutscene Demo_Opening so ONLY the new W5.6 culled-both (>28u) rule can pause in-cone NPCs!
            for idx_b, b_v in enumerate(b"Demo_Opening\x00"): big_arr58[nm58b + idx_b] = b_v
            lib.acnh_perf_test_sync_eventflow(big_ptr58)

            def mk_reproj58(base, pid, avt, px, pz, mc_flg, view_idx=0):
                cl = base; x22 = base + 0x100; skel = base + 0x200; arr_e = base + 0x300
                r_arr = base + 0x400; l1 = base + 0x500; l2 = base + 0x540; l3 = base + 0x580
                mc = base + 0x700; mdl = base + 0x1000; act = base + 0x1400; pmdl = base + 0x1800
                wr32(big_arr58, cl + 0x10, 1); wr32(big_arr58, cl + 0x18, arr_e); wr32(big_arr58, cl + 0x50, x22)
                wr32(big_arr58, arr_e + 24, 1); wr32(big_arr58, arr_e + 28, 0x3f800000); wr32(big_arr58, arr_e + 32, 6)
                wr32(big_arr58, x22 + 8, 1); wr32(big_arr58, x22 + 16, l1)
                wr32(big_arr58, x22 + 24, 1); wr32(big_arr58, x22 + 32, r_arr)
                wr32(big_arr58, x22 + 40, skel); wr32(big_arr58, skel + 56, base + 0x280)
                for off_r in (0, 20, 40): wrf32(big_arr58, r_arr + off_r, 1.0)
                wr32(big_arr58, l1 + 0, 1); wr32(big_arr58, l1 + 8, l2)
                wr32(big_arr58, l2 + 0, 1); wr32(big_arr58, l2 + 8, l3)
                wr64(big_arr58, mc + 0x48, act); wr64(big_arr58, mc + 0x8a8, mdl)
                wr32(big_arr58, mc + 0x8b0, view_idx); wr32(big_arr58, mc + 0x8f8, mc_flg)
                wr64(big_arr58, act + 0x00, avt); wr32(big_arr58, act + 0x15c, pid)
                for m_va in (mdl, pmdl):
                    wrf32(big_arr58, m_va + 0x238, 1.0); wrf32(big_arr58, m_va + 0x24c, 1.0); wrf32(big_arr58, m_va + 0x260, 1.0)
                    wrf32(big_arr58, m_va + 0x244, px); wrf32(big_arr58, m_va + 0x264, pz)
                    for o in (0x268, 0x26c, 0x270, 0x274, 0x278, 0x27c): wrf32(big_arr58, m_va + o, 1.0)
                return cl, mc, mdl

            # All at pz = 0 -> nz = 40 (!strict_off_cam since |vx| <= 0.85*40+16 = 50):
            r58_cases = [
                ("culled32", *mk_reproj58(0x160000,   6, 0x040d58a0, 32.0, 0.0, 0x000, 0)),  # NPC >28u, main=0 & shd=0 -> SKIP fa00!
                ("culled25", *mk_reproj58(0x164000,   6, 0x040d58a0, 25.0, 0.0, 0x000, 0)),  # NPC <=28u -> KEEP 30Hz fa00!
                ("vis32",    *mk_reproj58(0x168000,   6, 0x040d58a0, 32.0, 0.0, 0x200, 0)),  # NPC visible -> KEEP 30Hz fa00!
                ("shd32",    *mk_reproj58(0x16c000,   6, 0x040d58a0, 32.0, 0.0, 0x400, 0)),  # NPC shadow-casting -> KEEP 30Hz fa00!
                ("pp32",     *mk_reproj58(0x170000, 124, 0x040e6488, 32.0, 0.0, 0x000, 0)),  # PlayerParts -> SHIELDED (30Hz fa00)!
                ("uip32",    *mk_reproj58(0x174000,   6, 0x040d58a0, 32.0, 0.0, 0x000, 1)),  # UI preview (mc+0x8b0==1) -> SHIELDED (Havok)!
            ]
            lib.mock_enable_fa00(True)
            c58b = Cpu(); c58b.mem = big_ptr58; c58b.sp = 0x1b0000
            for _ in range(5):
                f58 += 1; lib.acnh_perf_on_frame_end(f58, 950, 38_000_000)
                for _, cl_i, mc_i, mdl_i in r58_cases:
                    c58b.x[0] = cl_i; c58b.x[1] = mdl_i; c58b.x[3] = 0; set_vf32(c58b, 0, 1.0/30.0)
                    lib.acnh_perf_set_phive_cloth_mc_hint(mc_i)
                    lib.hle_perf_phive_cloth_calc(ctypes.byref(c58b))
                    lib.acnh_perf_set_phive_cloth_mc_hint(0)
            r58_res = {tag: [0, 0] for tag, *_ in r58_cases}  # [sim, fa00]
            for _ in range(6):
                f58 += 1; lib.acnh_perf_on_frame_end(f58, 950, 38_000_000)
                for tag, cl_i, mc_i, mdl_i in r58_cases:
                    bs = lib.mock_get_pcloth_calls(); bf = lib.mock_get_fa00_calls()
                    c58b.x[0] = cl_i; c58b.x[1] = mdl_i; c58b.x[3] = 0; set_vf32(c58b, 0, 1.0/30.0)
                    lib.acnh_perf_set_phive_cloth_mc_hint(mc_i)
                    lib.hle_perf_phive_cloth_calc(ctypes.byref(c58b))
                    lib.acnh_perf_set_phive_cloth_mc_hint(0)
                    r58_res[tag][0] += lib.mock_get_pcloth_calls() - bs
                    r58_res[tag][1] += lib.mock_get_fa00_calls() - bf
            assert r58_res["culled32"] == [0, 0], f"58b/W5.6 culled32 (>28u, main=0&shd=0) MUST skip do_root_reproject (0/0), got {r58_res['culled32']}"
            for keep_tag in ("culled25", "vis32", "shd32", "pp32"):
                assert r58_res[keep_tag] == [0, 6], f"58b/W5.6 {keep_tag} MUST keep 30Hz do_root_reproject [0, 6], got {r58_res[keep_tag]}"
            assert r58_res["uip32"] == [6, 0], f"58b/W5.6 UI preview uip32 MUST keep full stock Havok [6, 0], got {r58_res['uip32']}"
            lib.mock_enable_fa00(False)
        finally:
            big_arr58 = None
            big_mem58.close()

        # Opt-in depth_shadow_off=1: vis_mask=0x200 off-screen non-player (>20u, mc_flags=0x400) pauses under outdoor_dlg_ev!
        lib.acnh_perf_apply_cfg_buf(b"depth_shadow_off=1\n")
        set_ev58(b"NNPC_Talk_Sequence")
        assert lib.acnh_perf_outdoor_dialogue_ev_active() and lib.acnh_perf_depth_shadow_clean_off_active()
        def mk_cl58(base, pid, avt, px, pz, mc_flg, blend_u=0):
            cl = base; x22 = base + 0x100; skel = base + 0x200; arr = base + 0x300
            mc = base + 0x1000; act = base + 0x1a00; mdl = base + 0x1e00; amgr = base + 0x2200; mccb = base + 0x2400
            wr32(mem, cl + 0x10, 1); wr32(mem, cl + 0x18, arr); wr32(mem, cl + 0x50, x22)
            wr32(mem, x22 + 0x28, skel); wr32(mem, skel + 56, base + 0x280)
            wr32(mem, arr + 24, 1); wr32(mem, arr + 28, blend_u); wr32(mem, arr + 32, 10)
            wr64(mem, mc + 0x48, act); wr64(mem, mc + 0x8a8, mdl); wr32(mem, mc + 0x8f8, mc_flg)
            wr64(mem, act + 0x00, avt); wr32(mem, act + 0x150, 1); wr32(mem, act + 0x15c, pid)
            wr64(mem, mdl + 0x50, amgr); wr64(mem, amgr + 0xc0, mccb)
            wr64(mem, mccb + 0x00, 0x04022558); wr64(mem, mccb + 0x08, mc)
            wrf32(mem, mdl + 0x238, 1.0); wrf32(mem, mdl + 0x24c, 1.0); wrf32(mem, mdl + 0x260, 1.0)
            wrf32(mem, mdl + 0x244, px); wrf32(mem, mdl + 0x254, 0.0); wrf32(mem, mdl + 0x264, pz)
            for o in (0x268, 0x26c, 0x270, 0x274, 0x278, 0x27c): wrf32(mem, mdl + o, 1.0)
            return cl, mc, mdl
        # Non-player off-screen (>20u, shadow-only 0x400, non-reprojectable blend=0.5 so ONLY offscreen_pause skips!)
        cl_off58, mc_off58, mdl_off58 = mk_cl58(0x20000, 6,   0x040d58a0, 35.0, 0.0, 0x400, blend_u=0x3f000000)
        # Talking NPC <=20u (10u, mc_flags=0x400, blend=0.5 -> MUST NOT pause!)
        cl_tlk58, mc_tlk58, mdl_tlk58 = mk_cl58(0x24000, 6,   0x040d58a0, 10.0, 0.0, 0x400, blend_u=0x3f000000)
        # PlayerParts (>20u, mc_flags=0x000, blend=0.5 -> MUST NOT pause!)
        cl_pp58,  mc_pp58,  mdl_pp58  = mk_cl58(0x28000, 124, 0x040e6488, 35.0, 0.0, 0x000, blend_u=0x3f000000)
        # Reprojectable NPC (blend=0.0 -> q16_rigid_always action=3 for decision cache test!)
        cl_dc58,  mc_dc58,  mdl_dc58  = mk_cl58(0x2c000, 6,   0x040d58a0, 10.0, 0.0, 0x200, blend_u=0)
        for _ in range(5):
            f58 += 1; lib.acnh_perf_on_frame_end(f58, 950, 38_000_000)
            for cl_v, md_v in ((cl_off58, mdl_off58), (cl_tlk58, mdl_tlk58), (cl_pp58, mdl_pp58), (cl_dc58, mdl_dc58)):
                c58.x[0] = cl_v; c58.x[1] = md_v; set_vf32(c58, 0, 1.0/30.0)
                lib.hle_perf_phive_cloth_calc(ctypes.byref(c58))
        f58 += 1; lib.acnh_perf_on_frame_end(f58, 950, 38_000_000)
        p_pre = lib.mock_get_pcloth_calls()
        c58.x[0] = cl_off58; c58.x[1] = mdl_off58; set_vf32(c58, 0, 1.0/30.0); lib.hle_perf_phive_cloth_calc(ctypes.byref(c58))
        assert lib.mock_get_pcloth_calls() == p_pre, "58b off-screen >20u 0x400 cloth must pause under outdoor_dlg_ev + opt-in clean_shd_off!"
        c58.x[0] = cl_tlk58; c58.x[1] = mdl_tlk58; set_vf32(c58, 0, 1.0/30.0); lib.hle_perf_phive_cloth_calc(ctypes.byref(c58))
        assert lib.mock_get_pcloth_calls() == p_pre + 1, "58b <=20u talking NPC cloth MUST stay shielded!"
        c58.x[0] = cl_pp58; c58.x[1] = mdl_pp58; set_vf32(c58, 0, 1.0/30.0); lib.hle_perf_phive_cloth_calc(ctypes.byref(c58))
        assert lib.mock_get_pcloth_calls() == p_pre + 2, "58b PlayerParts cloth MUST stay shielded from pause!"

        # 58c: Single-frame pcloth decision cache (will_skip -> try_skip_fast_cpu + settle-loop consume + mutation miss)!
        f58 += 1; lib.acnh_perf_on_frame_end(f58, 950, 38_000_000)
        assert lib.acnh_perf_will_skip_phive_cloth(mem_ptr, cl_dc58, mc_dc58), "58c will_skip must predict True for cl_dc58"
        assert lib.acnh_perf_try_skip_phive_cloth_fast_cpu(ctypes.byref(c58), cl_dc58, mc_dc58, 1.0/30.0, 0, True), (
            "58c try_skip_fast_cpu cache hit must return True!"
        )
        # Same-frame 2nd call (settle loop): cache was consumed -> MUST return False!
        assert not lib.acnh_perf_try_skip_phive_cloth_fast_cpu(ctypes.byref(c58), cl_dc58, mc_dc58, 1.0/30.0, 0, True), (
            "58c same-frame settle loop MUST NOT double-skip!"
        )
        # Cache miss on mc_flags mutation (0x200 -> 0x400 off-screen pause) & action=0 (run) hit:
        f58 += 1; lib.acnh_perf_on_frame_end(f58, 950, 38_000_000)
        assert not lib.acnh_perf_will_skip_phive_cloth(mem_ptr, cl_tlk58, mc_tlk58)
        assert not lib.acnh_perf_try_skip_phive_cloth_fast_cpu(ctypes.byref(c58), cl_tlk58, mc_tlk58, 1.0/30.0, 0, True)

        # 58d: msync Tier-2B visible far static wind prop (>45u -> 6 Hz in NNPC_Talk_Sequence, <=45u -> 10 Hz)!
        vt_m58 = 0x40000; xf_vt58 = 0x40400; anim58 = 0x40800
        wr64(mem, vt_m58 + 0x1b8, 0x01044c70); wr64(mem, vt_m58 + 0x1c0, 0x01044d00)
        wr64(mem, xf_vt58 + 0x188, 0x0102e580); wr64(mem, xf_vt58 + 0x190, 0x010262f0)
        wr32(mem, anim58 + 0x48, 1)
        def mk_ms58(base, px):
            mc = base; act = base + 0xa00; xf = base + 0xe00; mdl = base + 0x1200
            wr64(mem, mc + 0x00, vt_m58); wr64(mem, mc + 0x48, act); wr64(mem, mc + 0x8a8, mdl); wr32(mem, mc + 0x8f8, 0x202)
            wr64(mem, act + 0x00, 0x04061de8); wr32(mem, act + 0x150, 1); wr32(mem, act + 0x15c, 14)
            wr64(mem, act + 0x60, mc); wr64(mem, act + 0x68, xf); wr64(mem, xf + 0x00, xf_vt58)
            for o in (0x2a0, 0x2a4, 0x2a8): wrf32(mem, xf + o, 1.0)
            for o in (0x268, 0x26c, 0x270): wrf32(mem, mdl + o, 1.0)
            wrf32(mem, xf + 0x278, px); wrf32(mem, mdl + 0x244, px)
            wrf32(mem, mdl + 0x238, 1.0); wrf32(mem, mdl + 0x24c, 1.0); wrf32(mem, mdl + 0x260, 1.0)
            wr64(mem, mdl + 0x50, anim58)
            return mc, xf
        ms58_50, xf58_50 = mk_ms58(0x44000, 50.0)  # >45u -> 6 Hz (24/30 skips)
        ms58_42, xf58_42 = mk_ms58(0x46000, 42.0)  # 24..45u -> 10 Hz (20/30 skips in outdoor_dlg_ev!)
        for _ in range(9):
            f58 += 1; lib.acnh_perf_on_frame_end(f58, 950, 38_000_000)
            c58.x[0] = ms58_50; c58.x[1] = xf58_50; lib.hle_perf_model_sync_transform(ctypes.byref(c58))
            c58.x[0] = ms58_42; c58.x[1] = xf58_42; lib.hle_perf_model_sync_transform(ctypes.byref(c58))
        sk58_50 = sk58_42 = 0
        for _ in range(30):
            f58 += 1; lib.acnh_perf_on_frame_end(f58, 950, 38_000_000)
            bm = lib.mock_get_msync_calls() + lib.mock_get_calc_mtx_calls()
            c58.x[0] = ms58_50; c58.x[1] = xf58_50; lib.hle_perf_model_sync_transform(ctypes.byref(c58))
            if (lib.mock_get_msync_calls() + lib.mock_get_calc_mtx_calls()) == bm: sk58_50 += 1
            bm = lib.mock_get_msync_calls() + lib.mock_get_calc_mtx_calls()
            c58.x[0] = ms58_42; c58.x[1] = xf58_42; lib.hle_perf_model_sync_transform(ctypes.byref(c58))
            if (lib.mock_get_msync_calls() + lib.mock_get_calc_mtx_calls()) == bm: sk58_42 += 1
        assert sk58_50 == 24, f"58d outdoor_dlg_ev T2B >45u expected 24/30 (6Hz), got {sk58_50}"
        assert sk58_42 == 20, f"58d outdoor_dlg_ev T2B 42u (<=45u) expected 20/30 (10Hz), got {sk58_42}"
        print("[PASS] Test 58: Wave W5.6 Permanent Outdoor Shadows + SNPC_/Overhead-UI + Stale move_dist + Culled NPC Reproject Skip + pcloth Cache + msync >45u")

        # =====================================================================
        # Test 59: Wave W5.6 — real_wiiu_policy=0|1 Config Parser & Cemu
        #          Hardware-ms Threshold Compatibility (!g_gx2_is_real_wiiu)
        # =====================================================================
        lib.mock_reset()
        lib.mock_set_real_wiiu(False)  # Cemu hardware timing (!g_gx2_is_real_wiiu)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        lib.mock_set_harness_core(1)
        mem[:] = b"\x00" * len(mem)
        c59 = make_cpu()

        # 59a: Config parser real_wiiu_policy=0|1 toggles g_hle_real_wiiu_policy & gate_planar_refl default
        #      (while respecting explicit gate_planar_refl=0 rollback)!
        assert not lib.mock_get_real_wiiu_policy() and not lib.mock_get_gate_planar_refl()
        lib.acnh_perf_apply_cfg_buf(b"real_wiiu_policy=1\n")
        assert lib.mock_get_real_wiiu_policy() and lib.mock_get_gate_planar_refl(), (
            "59a real_wiiu_policy=1 on Cemu must enable g_hle_real_wiiu_policy & default gate_planar_refl!"
        )
        assert lib.mock_get_strict_invariant_mask() == 0
        lib.acnh_perf_apply_cfg_buf(b"real_wiiu_policy=0\n")
        assert not lib.mock_get_real_wiiu_policy() and not lib.mock_get_gate_planar_refl()
        lib.acnh_perf_apply_cfg_buf(b"gate_planar_refl=0\nreal_wiiu_policy=1\n")
        assert lib.mock_get_real_wiiu_policy() and not lib.mock_get_gate_planar_refl(), (
            "59a explicit gate_planar_refl=0 rollback MUST be preserved across real_wiiu_policy=1!"
        )

        # 59b: Cemu (!g_gx2_is_real_wiiu && g_hle_real_wiiu_policy) keeps Cemu hardware ms thresholds:
        #   - Indoor tent pressure stays immune at 14ms Boot/Title, latches at 21ms (>=19.5ms Cemu tent), exits at 14ms (<15.5ms)!
        lib.mock_reset()
        lib.mock_set_real_wiiu(False)
        lib.acnh_perf_init()
        lib.acnh_perf_apply_cfg_buf(b"real_wiiu_policy=1\n")
        f59 = 0
        lib.mock_set_frame_step_ns(14_000_000)
        for _ in range(25):
            f59 += 1; c59.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c59))
            lib.acnh_perf_on_frame_end(f59, 110, 14_000_000)
        assert not lib.acnh_perf_indoor_pressure_active(), "59b Cemu+real_wiiu_policy 14ms Title MUST stay immune!"
        lib.mock_set_frame_step_ns(21_000_000)
        for _ in range(25):
            f59 += 1; c59.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c59))
            lib.acnh_perf_on_frame_end(f59, 110, 21_000_000)
        assert lib.acnh_perf_indoor_pressure_active(), "59b Cemu+real_wiiu_policy 21ms tent MUST latch indoor_pressure!"
        lib.mock_set_frame_step_ns(14_000_000)
        for _ in range(40):
            f59 += 1; c59.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c59))
            lib.acnh_perf_on_frame_end(f59, 110, 14_000_000)
        assert not lib.acnh_perf_indoor_pressure_active(), "59b Cemu+real_wiiu_policy 14ms MUST exit indoor_pressure!"

        #   - Cemu governor reaches gov==3 at 24ms (not Real Wii U's 30.5ms), c1_hold stays 18ms (holds at 165 draws + 20ms c1),
        #     and opt-in depth_shadow_off=1 activates at 24ms (not Real Wii U's 35ms)!
        lib.acnh_perf_notify_scene_change()
        lib.acnh_perf_apply_cfg_buf(b"depth_shadow_off=1\n")
        lib.mock_set_frame_step_ns(24_000_000)
        for _ in range(55):
            f59 += 1; c59.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c59))
            lib.acnh_perf_on_frame_end(f59, 650, 24_000_000)
        ds59 = 0x10000; casc59 = 0x10800
        wr32(mem, ds59 + 0x238, 1); wr32(mem, ds59 + 0x370, 1); wr64(mem, ds59 + 0x378, casc59)
        c59.x[0] = ds59; c59.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c59))
        assert lib.acnh_perf_get_cpu_gov_level() == 3, "59b Cemu+real_wiiu_policy MUST reach gov==3 at 24ms!"
        assert lib.acnh_perf_depth_shadow_clean_off_active(), "59b Cemu+real_wiiu_policy opt-in clean_off MUST activate at 24ms!"
        # Drop draws to 165 with c1=20ms (>=18ms Cemu c1_hold_ms, <32ms Real Wii U c1_hold_ms) -> MUST hold dense_island!
        lib.mock_set_frame_step_ns(20_000_000)
        for _ in range(20):
            f59 += 1; c59.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c59))
            lib.acnh_perf_on_frame_end(f59, 165, 24_000_000)
        assert lib.acnh_perf_dense_island_active(), "59b Cemu+real_wiiu_policy c1_hold MUST use 18ms (not 32ms)!"
        assert lib.acnh_perf_q16_sound_15hz_active(), "59b Cemu+real_wiiu_policy sound_15hz c1_hold MUST use 18ms (not 32ms)!"
        print("[PASS] Test 59: Wave W5.6 real_wiiu_policy=0|1 Config Parser & Cemu Hardware-ms Threshold Compatibility")

        # =====================================================================
        # Test 60: Wave W.6 — Offscreen-Main Micro-Cosmetics, PhiveCloth
        #          !can_reproject Offscreen Cadence, mcull Path-B offshd_ok
        #          (0xc0000000), blk_params, small_shadow 5.5..7.5, B2 L1 768,
        #          & Real Wii U Core-1-Local SoundUpdate Parity + 2D Menu 15Hz
        # =====================================================================
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        lib.mock_set_harness_core(1)
        mem[:] = b"\x00" * len(mem)
        c60 = make_cpu()
        f60 = 0

        # Ramp dense outdoor Island to gov==3 (draws=950, 48ms on Real Wii U; 12f debounce/step -> 55f!)
        lib.mock_set_frame_step_ns(48_000_000)
        for _ in range(55):
            f60 += 1
            c60.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c60))
            lib.acnh_perf_on_frame_end(f60, 950, 48_000_000)
        assert lib.acnh_perf_dense_island_active() and lib.acnh_perf_cpu_gov_level() == 3
        # Live camera: eye=(0, 0, 20), at=(0, 0, 0) -> cam_dist=20, nz = 20 - z
        lib.acnh_perf_update_live_camera(0.0, 0.0, 20.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-20.0)
        for _ in range(3):
            f60 += 1; lib.acnh_perf_on_frame_end(f60, 950, 48_000_000)

        # 60a: acnh_perf_is_offscreen_main_cosmetic_skip (0x200==0 decoupled from 0x400!)
        def mk_act60(base, avt, pid, px, pz, view_idx=0):
            act = base; xf = base + 0x400; mc = base + 0x800
            wr64(mem, act + 0x00, avt); wr64(mem, act + 0x60, mc); wr64(mem, act + 0x68, xf)
            wr32(mem, act + 0x150, 1); wr32(mem, act + 0x15c, pid); wr32(mem, act + 0x248, 0)
            wrf32(mem, xf + 0x278, px); wrf32(mem, xf + 0x27c, 0.0); wrf32(mem, xf + 0x280, pz)
            wr32(mem, mc + 0x8b0, view_idx)
            return act
        act_npc_far  = mk_act60(0x20000, 0x040d58a0, 5, 30.0, 0.0, 0)
        act_npc_near = mk_act60(0x22000, 0x040d58a0, 5, 10.0, 0.0, 0)
        act_plr_far  = mk_act60(0x24000, 0x040e3578, 1, 30.0, 0.0, 0)
        act_pp_far   = mk_act60(0x26000, 0x040e6488, 124, 30.0, 0.0, 0)
        act_uip_far  = mk_act60(0x28000, 0x040d58a0, 5, 30.0, 0.0, 1)
        # Shadow-only (mc_flags=0x400): old helper returns False, new main-only helper returns True!
        assert not lib.acnh_perf_is_offscreen_cosmetic_skip(mem_ptr, act_npc_far, 0x400)
        assert lib.acnh_perf_is_offscreen_main_cosmetic_skip(mem_ptr, act_npc_far, 0x400), (
            "60a offscreen_main_cosmetic_skip MUST decouple mc_flags=0x400 (main=0, shadow=1)!"
        )
        # On-screen (0x200), close (<=15u), Player, PlayerParts, and UI preview (mc+0x8b0!=0) MUST stay shielded!
        assert not lib.acnh_perf_is_offscreen_main_cosmetic_skip(mem_ptr, act_npc_far, 0x200)
        assert not lib.acnh_perf_is_offscreen_main_cosmetic_skip(mem_ptr, act_npc_near, 0x400)
        assert not lib.acnh_perf_is_offscreen_main_cosmetic_skip(mem_ptr, act_plr_far, 0x400)
        assert not lib.acnh_perf_is_offscreen_main_cosmetic_skip(mem_ptr, act_pp_far, 0x400)
        assert not lib.acnh_perf_is_offscreen_main_cosmetic_skip(mem_ptr, act_uip_far, 0x400)

        # 60b: PhiveCloth off-screen (mc_flags=0x400, dist>24u) when !can_reproject falls back to
        #      conserved-dt cadence (6 => 5 Hz, 1-2/12 runs) instead of 30 Hz Havok (12/12 runs!),
        #      while visible NPC (0x200) & PlayerParts (0x400) stay 100% shielded!
        def mk_nonreproj_cl60(base, pid, avt, px, pz, mc_flg):
            cl = base; mc = base + 0x400; mdl = base + 0x1000; act = base + 0x1400
            wr64(mem, mc + 0x48, act); wr64(mem, mc + 0x8a8, mdl)
            wr32(mem, mc + 0x8b0, 0); wr32(mem, mc + 0x8f8, mc_flg)
            wr64(mem, act + 0x00, avt); wr32(mem, act + 0x15c, pid)
            # Non-unity scale (2.0) -> can_reproject == false!
            wrf32(mem, mdl + 0x238, 1.0); wrf32(mem, mdl + 0x24c, 1.0); wrf32(mem, mdl + 0x260, 1.0)
            wrf32(mem, mdl + 0x244, px); wrf32(mem, mdl + 0x264, pz)
            for o in (0x268, 0x26c, 0x270, 0x274, 0x278, 0x27c): wrf32(mem, mdl + o, 2.0)
            return cl, mc, mdl
        # At (30, 0, 0): nz=20, |vx|=30 <= 0.85*20+16=33 (!off_cam), dist_at=30 > 24u!
        cl_off30, mc_off30, mdl_off30 = mk_nonreproj_cl60(0x30000, 5, 0x040d58a0, 30.0, 0.0, 0x400)
        cl_vis30, mc_vis30, mdl_vis30 = mk_nonreproj_cl60(0x32000, 5, 0x040d58a0, 30.0, 0.0, 0x200)
        cl_pp30,  mc_pp30,  mdl_pp30  = mk_nonreproj_cl60(0x34000, 124, 0x040e6488, 30.0, 0.0, 0x400)
        # Warmup 5 frames
        for _ in range(5):
            f60 += 1; lib.acnh_perf_on_frame_end(f60, 950, 48_000_000)
            for cl_i, mc_i, mdl_i in ((cl_off30, mc_off30, mdl_off30), (cl_vis30, mc_vis30, mdl_vis30), (cl_pp30, mc_pp30, mdl_pp30)):
                c60.x[0] = cl_i; c60.x[1] = mdl_i; c60.x[3] = 0; set_vf32(c60, 0, 1.0/30.0)
                lib.acnh_perf_set_phive_cloth_mc_hint(mc_i)
                lib.hle_perf_phive_cloth_calc(ctypes.byref(c60))
                lib.acnh_perf_set_phive_cloth_mc_hint(0)
        runs_off30 = runs_vis30 = runs_pp30 = 0
        for _ in range(12):
            f60 += 1; lib.acnh_perf_on_frame_end(f60, 950, 48_000_000)
            for tag, cl_i, mc_i, mdl_i in (("off", cl_off30, mc_off30, mdl_off30), ("vis", cl_vis30, mc_vis30, mdl_vis30), ("pp", cl_pp30, mc_pp30, mdl_pp30)):
                pre = lib.mock_get_pcloth_calls()
                c60.x[0] = cl_i; c60.x[1] = mdl_i; c60.x[3] = 0; set_vf32(c60, 0, 1.0/30.0)
                lib.acnh_perf_set_phive_cloth_mc_hint(mc_i)
                lib.hle_perf_phive_cloth_calc(ctypes.byref(c60))
                lib.acnh_perf_set_phive_cloth_mc_hint(0)
                d = lib.mock_get_pcloth_calls() - pre
                if tag == "off": runs_off30 += d
                elif tag == "vis": runs_vis30 += d
                else: runs_pp30 += d
        assert runs_off30 <= 3, f"60b off-screen !can_reproject cloth MUST throttle to cad=6 (<=3/12), got {runs_off30}/12!"
        assert runs_vis30 == 4, f"60b E10 Hole A on-screen >24u !can_reproject NPC expected 10Hz (4/12), got {runs_vis30}/12!"
        assert runs_pp30 == 12, f"60b PlayerParts !can_reproject cloth MUST stay 30Hz (12/12), got {runs_pp30}/12!"

        # 60c: mcull Path-B offshd_ok (tag 0xc0000000u) when DepthShadow is ON (gate_depth_shadow_off=false)
        #      and WorldAoMap is skipped!
        wao60 = 0x38000; wpos60 = 0x38400
        wrf32(mem, wpos60 + 0, 0.0); wrf32(mem, wpos60 + 4, 0.0); wrf32(mem, wpos60 + 8, 0.0)
        for _ in range(3):
            f60 += 1; lib.acnh_perf_on_frame_end(f60, 950, 48_000_000)
            c60.x[0] = wao60; c60.x[1] = wpos60; lib.hle_perf_worldao_set_center(ctypes.byref(c60))
            c60.x[0] = wao60; lib.hle_perf_worldao_draw_impl(ctypes.byref(c60))
        assert lib.acnh_perf_is_worldao_skipped() and not lib.acnh_perf_depth_shadow_clean_off_active()
        # Wire live view frustum + HUGE shadow frustum containing everything (so universal dual-frustum proof FAILS!)
        mgr_sl60 = 0x39000; mgr60 = 0x39100; sub60 = 0x3a000; shh60 = 0x3c000; sha60 = 0x3e000; shf60 = 0x3f100
        wr64(mem, 0x0000f008, mgr_sl60); wr64(mem, mgr_sl60, mgr60)
        wr64(mem, mgr60 + 0x58, sub60); wr64(mem, mgr60 + 0x78, 0)
        fm60 = sub60 + 0x138
        wrf32(mem, fm60 + 0x00, 1.0); wrf32(mem, fm60 + 0x14, 1.0); wrf32(mem, fm60 + 0x28, 1.0); wrf32(mem, fm60 + 0x2c, -20.0)
        wrf32(mem, fm60 + 0xe0, 1.0); wrf32(mem, fm60 + 0xe4, 500.0)
        wr64(mem, sub60 + 0xe88, shh60); wr32(mem, shh60 + 0x1a70, 1); wr64(mem, shh60 + 0x1a78, sha60)
        wr64(mem, sha60 + 0x378, shf60); wr32(mem, shf60 + 0x438, 1)
        wrf32(mem, shf60 + 0x43c, 1.0); wrf32(mem, shf60 + 0x448, 9999.0)  # d = x - 9999 << 0 -> ALWAYS inside shadow frustum!
        def mk_mc60(base, avt, pid, pz, rad):
            mc = base; act = base + 0x1000; xf = base + 0x1400; mdl = base + 0x1800
            wr32(mem, mc + 0x8f8, 0x000); wr32(mem, mc + 0x8b0, 0); wr64(mem, mc + 0x938, 0)
            wr64(mem, mc + 0x48, act); wr64(mem, mc + 0x8a8, mdl)
            wr64(mem, act + 0x00, avt); wr32(mem, act + 0x15c, pid); wr64(mem, act + 0x68, xf)
            wrf32(mem, xf + 0x278, 0.0); wrf32(mem, xf + 0x27c, 0.0); wrf32(mem, xf + 0x280, pz)
            wrf32(mem, xf + 0x290, 0.0); mem[xf + 0x2c8] = 0
            wr64(mem, mdl + 0x88, 0)
            wrf32(mem, mdl + 0x290, 0.0); wrf32(mem, mdl + 0x294, 0.0); wrf32(mem, mdl + 0x298, pz); wrf32(mem, mdl + 0x29c, rad)
            return mc, mdl
        # Prop far behind camera: pz=70 -> nz = 20 - 70 = -50; r=4 -> back_margin=12.4 -> off_clr=37.6 >> 12!
        mc_off60, mdl_off60 = mk_mc60(0x40000, 0x04061de8, 40, 70.0, 4.0)
        mc_plr60, mdl_plr60 = mk_mc60(0x42000, 0x040e3578,  1, 70.0, 4.0)
        for _ in range(9):
            f60 += 1; lib.acnh_perf_on_frame_end(f60, 950, 48_000_000)
            c60.x[0] = wao60; c60.x[1] = wpos60; lib.hle_perf_worldao_set_center(ctypes.byref(c60))
            c60.x[0] = wao60; lib.hle_perf_worldao_draw_impl(ctypes.byref(c60))
            for mcv in (mc_off60, mc_plr60):
                lib.mock_set_mcull_ret(0x55); c60.x[0] = mcv; lib.acnh_perf_gate_model_cull(ctypes.byref(c60))
        while (f60 % 4) != 1:
            f60 += 1; lib.acnh_perf_on_frame_end(f60, 950, 48_000_000)
            c60.x[0] = wao60; c60.x[1] = wpos60; lib.hle_perf_worldao_set_center(ctypes.byref(c60))
            c60.x[0] = wao60; lib.hle_perf_worldao_draw_impl(ctypes.byref(c60))
        # Static off-screen prop skips via 0xc0000000u; Player NEVER skips via offshd_ok!
        lib.mock_set_mcull_ret(0x55); c60.x[0] = mc_off60; lib.acnh_perf_gate_model_cull(ctypes.byref(c60))
        assert c60.x[0] == 0, "60c mcull Path-B offshd_ok MUST skip far behind-cam prop!"
        lib.mock_set_mcull_ret(0x55); c60.x[0] = mc_plr60; lib.acnh_perf_gate_model_cull(ctypes.byref(c60))
        assert c60.x[0] == 0x55, "60c Player MUST NEVER bypass shadow frustum via offshd_ok!"
        # ModelBindLight registration instantly invalidates cached 0xc0000000u proof on next frame!
        mbl60 = (ctypes.c_uint32 * 1)(mdl_off60)
        lib.acnh_perf_set_bind_light_models(mbl60, 1)
        f60 += 1; lib.acnh_perf_on_frame_end(f60, 950, 48_000_000)
        lib.mock_set_mcull_ret(0x55); c60.x[0] = mc_off60; lib.acnh_perf_gate_model_cull(ctypes.byref(c60))
        assert c60.x[0] == 0x55, "60c ModelBindLight MUST instantly invalidate cached 0xc0000000u proof!"
        lib.acnh_perf_set_bind_light_models(None, 0)

        # 60d: acnh_perf_offscreen_shadow_blk_params active on dense outdoor gov3, false on disable!
        b_sun = ctypes.c_bool(False); sx60 = ctypes.c_float(0.0); sy60 = ctypes.c_float(0.0); sz60 = ctypes.c_float(0.0)
        assert lib.acnh_perf_offscreen_shadow_blk_params(ctypes.byref(b_sun), ctypes.byref(sx60), ctypes.byref(sy60), ctypes.byref(sz60))
        lib.acnh_perf_apply_cfg_buf(b"shadow_offscreen_cull=0\n")
        assert not lib.acnh_perf_offscreen_shadow_blk_params(ctypes.byref(b_sun), ctypes.byref(sx60), ctypes.byref(sy60), ctypes.byref(sz60))
        lib.acnh_perf_apply_cfg_buf(b"shadow_offscreen_cull=1\n")

        # 60e: small_shadow mid-far 5.5 < spr <= 7.5 (nz > 34 && dist_at > 36) & B2 L1 768x768 scaling!
        # Camera eye=(0,0,20), at=(0,0,0), cam_dist=20 -> point (0,0,-40): nz=60 (>34), dist_at=40 (>36)!
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fm60, 0.0, 0.0, -40.0, 6.5), (
            "60e small_shadow MUST cull mid-far 5.5<spr<=7.5 @ nz=60, dist_at=40!"
        )
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fm60, 0.0, 0.0, -40.0, 8.0), (
            "60e small_shadow MUST shield trees/houses/tents spr > 7.5!"
        )
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fm60, 0.0, 0.0, 0.0, 5.827), (
            "60e small_shadow MUST shield Player (spr=5.827 @ cam.at)!"
        )
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fm60, 0.0, 0.0, -30.0, 6.5), (
            "60e small_shadow MUST shield dist_at <= 36u (dist_at=30)!"
        )
        # Wave B2 L1 768x768 recalibration: spr=3.0, casc_width=240 -> 512px gives 12.8tx (<15 -> cull),
        # 768px gives 19.2tx (would have escaped 15.0tx before W.6; now scaled to 22.5tx -> MUST cull!).
        assert lib.acnh_perf_should_cull_shadow_texel(3.0, 240.0, 512.0, 0)
        assert lib.acnh_perf_should_cull_shadow_texel(3.0, 240.0, 768.0, 0), (
            "60e B2 L1 768x768 recalibration MUST keep exact physical world-size clutter cutoff!"
        )
        assert not lib.acnh_perf_should_cull_shadow_texel(5.827, 240.0, 768.0, 0), (
            "60e B2 L1 768x768 MUST keep spr >= 5.5f hard shield!"
        )

        # 60g: Real Wii U Core-1-local SoundUpdate parity toggle!
        # Even if Core 0's g_frame_count stalls on the SAME even frame (f60) for 10 consecutive Core-1
        # SoundMgr::calc calls, Core-1-local alternation MUST produce exact 5/10 skips (stale=0)!
        lib.mock_enable_sound_update(True)
        snd_m60 = 0x50000; snd_c60 = 0x50000 + 0x1b0000
        # Ensure mem buffer is big enough or allocate a 2 MiB buffer for SoundMgr (+0x1a96dc)
        big_snd = mmap.mmap(-1, 0x200000)
        try:
            snd_arr = (ctypes.c_uint8 * 0x200000).from_buffer(big_snd)
            snd_ptr = ctypes.addressof(snd_arr)
            sm60 = 0x10000; sc60 = 0x1e0000
            wr32(snd_arr, sm60 + 0x1a96d4, 0); wr32(snd_arr, sm60 + 0x1a96d8, 0)
            snd_arr[sm60 + 0x215eb] = 0; snd_arr[sc60 + 0] = 1; snd_arr[sc60 + 1] = 1
            cs60 = Cpu(); cs60.mem = snd_ptr; cs60.sp = 0x1f0000
            # Keep Core-0 frame counter frozen at an EVEN frame number!
            if (f60 & 1) != 0:
                f60 += 1; lib.acnh_perf_on_frame_end(f60, 950, 48_000_000)
            fl_s0 = lib.mock_get_sound_mgr_flags()
            for _ in range(10):
                cs60.x[0] = sm60; cs60.x[1] = sc60
                lib.hle_perf_sound_mgr_calc(ctypes.byref(cs60))
            assert lib.mock_get_sound_mgr_flags() - fl_s0 == 5, (
                f"60g Core-1-local parity toggle MUST get exact 5/10 skips even with frozen even frame, got {lib.mock_get_sound_mgr_flags() - fl_s0}"
            )
            # Scene change -> frame 0 ALWAYS runs (never skips first call after scene transition!)
            lib.acnh_perf_notify_scene_change()
            for _ in range(55):
                f60 += 1; c60.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c60))
                lib.acnh_perf_on_frame_end(f60, 950, 48_000_000)
            fl_sc0 = lib.mock_get_sound_mgr_flags()
            cs60.x[0] = sm60; cs60.x[1] = sc60; lib.hle_perf_sound_mgr_calc(ctypes.byref(cs60))
            assert lib.mock_get_sound_mgr_flags() == fl_sc0, "60g frame 0 after scene change MUST run full SoundUpdate!"
            cs60.x[0] = sm60; cs60.x[1] = sc60; lib.hle_perf_sound_mgr_calc(ctypes.byref(cs60))
            assert lib.mock_get_sound_mgr_flags() == fl_sc0 + 1, "60g frame 1 after scene change MUST skip cleanly!"
            # Opaque 2D overlay allows SoundUpdate 15Hz even when gov < 3 (still blocked by cam_cut!)
            lib.acnh_perf_notify_scene_change()
            lib.mock_set_frame_step_ns(12_000_000)
            for _ in range(15):
                f60 += 1; lib.acnh_perf_note_view0_3d_draw()
                lib.acnh_perf_on_frame_end(f60, 120, 12_000_000)
            assert not lib.acnh_perf_q16_sound_15hz_active()  # Light interior: 30Hz!
            for _ in range(4):
                f60 += 1; c60.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c60))
                lib.acnh_perf_on_frame_end(f60, 28, 10_000_000)  # 0 view0 draws -> opaque 2D menu!
            assert lib.acnh_perf_opaque_2d_overlay_active()
            assert lib.acnh_perf_q16_sound_15hz_active(), (
                "60g opaque 2D menu overlay MUST allow SoundUpdate 15Hz even when gov < 3!"
            )
            lib.acnh_perf_note_view0_3d_draw()  # Wake sets cam_cut -> immediately blocks SoundUpdate 15Hz!
            assert not lib.acnh_perf_q16_sound_15hz_active()
        finally:
            snd_arr = None
            big_snd.close()
            lib.mock_enable_sound_update(False)

        print("[PASS] Test 60: Wave W.6 Offscreen-Main Micro-Cosmetics, PhiveCloth !reproj Offscreen Cadence, mcull offshd_ok, blk_params, small_shadow 7.5, B2 L1 768, & Core-1 SoundUpdate Parity")

        # =====================================================================
        # Test 61: Wave W7 — Nook Miles OPAQUE_2D_OVERLAY (513..533 draws +
        #          !c1_has_new_frame hold + Frame-0 wake + 3D/Tent/Passport/
        #          DoF/Bloom non-false-trigger) & Always-On 6-Phase [ACNH/C1]
        #          Hardware Telemetry (PROD_PROF_OFF + wrap + nested shd +
        #          GAME_HOT_HLE_STANDALONE no-op compile proof)
        # =====================================================================
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        lib.mock_set_harness_core(1)
        mem[:] = b"\x00" * len(mem)
        c61 = make_cpu()
        ds61 = 0x10000; casc61 = 0x10800; dof61 = 0x12000
        wr32(mem, ds61 + 0x238, 1); wr32(mem, ds61 + 0x370, 1); wr64(mem, ds61 + 0x378, casc61)
        mem[dof61 + 0x12d0] = 0  # DoF disabled/passthrough -> runs orig & sets dof_ran_this_frame=1

        # 61a: Prime 3D outdoor scene with live Core-1 procFrame_ (c1_proc_seq > 0)
        f61 = 0
        for _ in range(45):
            f61 += 1
            lib.acnh_perf_note_view0_3d_draw()
            c61.x[0] = ds61; c61.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c61))
            c61.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c61))
            lib.acnh_perf_on_frame_end(f61, 650, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        assert not lib.acnh_perf_opaque_2d_overlay_active()
        ep61_before = lib.acnh_perf_get_scene_epoch()

        # 3D tents (96..160 draws, v3d>0 & shd>0), outdoor MainField (650, v3d>0 & shd>0),
        # Passport (cMenuProfile, v3d=0 & shd>0), DoF (dof>0), Bloom (blm>0) NEVER false-trigger!
        for d_tent in (96, 130, 160):
            f61 += 1
            lib.acnh_perf_note_view0_3d_draw()
            c61.x[0] = ds61; c61.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c61))
            c61.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c61))
            lib.acnh_perf_on_frame_end(f61, d_tent, 24_000_000)
            assert not lib.acnh_perf_opaque_2d_overlay_active(), f"61a 3D tent draws={d_tent} MUST NOT false-trigger!"
        for _ in range(3):
            f61 += 1
            c61.x[0] = ds61; c61.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c61))
            c61.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c61))
            lib.acnh_perf_on_frame_end(f61, 533, 20_000_000)
            assert not lib.acnh_perf_opaque_2d_overlay_active(), "61a Passport (shd_ran>0) MUST NOT false-trigger!"
        for _ in range(3):
            f61 += 1
            c61.x[0] = dof61; c61.x[2] = 0; lib.hle_perf_dof_draw(ctypes.byref(c61))
            c61.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c61))
            lib.acnh_perf_on_frame_end(f61, 533, 20_000_000)
            assert not lib.acnh_perf_opaque_2d_overlay_active(), "61a dof_ran>0 MUST NOT false-trigger!"
        # Bloom guard (temporarily disable gate_bloom so acnh_perf_should_skip_bloom() runs bloom -> blm_ran=1)
        lib.acnh_perf_apply_cfg_buf(b"gate_bloom=0\n")
        for _ in range(3):
            f61 += 1
            assert not lib.acnh_perf_should_skip_bloom()
            c61.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c61))
            lib.acnh_perf_on_frame_end(f61, 533, 20_000_000)
            assert not lib.acnh_perf_opaque_2d_overlay_active(), "61a blm_ran>0 MUST NOT false-trigger!"
        lib.acnh_perf_apply_cfg_buf(b"gate_bloom=1\n")

        # Nook Miles (cSonkatsuResultMain / PageHolder_SonkatsuQuestTopSeq):
        # frame_draws=533, v3d=0, shd=0, dof=0, blm=0 -> enters OPAQUE_2D_OVERLAY on frame 2!
        f61 += 1
        c61.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c61))
        lib.acnh_perf_on_frame_end(f61, 533, 18_000_000)
        assert not lib.acnh_perf_opaque_2d_overlay_active(), "61a Nook Miles requires 2 consecutive 0-3D frames!"
        f61 += 1
        c61.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c61))
        lib.acnh_perf_on_frame_end(f61, 533, 18_000_000)
        assert lib.acnh_perf_opaque_2d_overlay_active() and (lib.mock_get_fast_flags() & PF_OPAQUE_2D_OVERLAY) != 0, (
            "61a Nook Miles (frame_draws=533, v3d=shd=dof=blm=0) MUST enter OPAQUE_2D_OVERLAY on frame 2!"
        )
        # Hold across !c1_has_new_frame (Core-0 fires multiple frame-ends at 533/513 before Core 1 completes next frame!)
        for hold_d in (533, 513, 525, 533):
            f61 += 1
            lib.acnh_perf_on_frame_end(f61, hold_d, 18_000_000)
            assert lib.acnh_perf_opaque_2d_overlay_active() and (lib.mock_get_fast_flags() & PF_OPAQUE_2D_OVERLAY) != 0, (
                f"61a Nook Miles MUST hold OPAQUE_2D_OVERLAY across !c1_has_new_frame at draws={hold_d}!"
            )
        assert lib.acnh_perf_get_scene_epoch() == ep61_before and lib.acnh_perf_test_was_in_3d()
        # Instant Frame-0 exit when Nook Miles closes and view-0 3D resumes!
        lib.acnh_perf_note_view0_3d_draw()
        assert not lib.acnh_perf_opaque_2d_overlay_active() and (lib.mock_get_fast_flags() & PF_OPAQUE_2D_OVERLAY) == 0, (
            "61a acnh_perf_note_view0_3d_draw() MUST immediately unlatch OPAQUE_2D_OVERLAY on Frame-0!"
        )
        assert lib.acnh_perf_is_cam_cut_cooldown()

        # 61b: Wave W7 Always-On 6-Phase Hardware Telemetry [ACNH/C1]
        lib.acnh_c1_tel_test_reset()
        lib.mock_set_time_ns(1_000_000_000)
        # Main CPU pointer tracking
        dummy_cpu1 = ctypes.c_void_p(0x12340000)
        dummy_cpu2 = ctypes.c_void_p(0x56780000)
        lib.mock_c1_tel_set_main_cpu(dummy_cpu1)
        assert lib.mock_c1_tel_is_main_cpu(dummy_cpu1)
        assert not lib.mock_c1_tel_is_main_cpu(dummy_cpu2)

        # Accumulate exact nanosecond spans over frames=10 (on host: 1 ms = 1,000,000 ns = 62,500 ticks):
        #   amc=5.0 ms/f (50ms), mdl=2.0 ms/f (20ms), rdr_total=10.0 ms/f (100ms) with nested shd=3.0 ms/f (30ms)
        #   -> exclusive rdr=7.0 ms/f, shd=3.0 ms/f, ui=1.5 ms/f (15ms), sub=0.5 ms/f (5ms)
        #   sum = 5.0 + 2.0 + 7.0 + 3.0 + 1.5 + 0.5 = 19.0 ms/f; cpu_work_ms=22.4 -> oth=3.4 ms/f
        #   SMP: amc_c0=1.2/4, amc_c2=2.5/7, rnd_c0=0.8/2, rnd_c2=3.1/9, shd_c2=4.0/10
        lib.mock_c1_tel_record_phase(0, 50_000_000)                       # AMC: 5.0 ms/f
        lib.mock_c1_tel_record_phase(1, 20_000_000)                       # MDL: 2.0 ms/f
        lib.mock_c1_tel_record_nested_rdr_shd(40_000_000, 30_000_000, 30_000_000)  # RDR excl=7.0, SHD=3.0 ms/f
        lib.mock_c1_tel_record_phase(4, 15_000_000)                       # UI:  1.5 ms/f
        lib.mock_c1_tel_record_phase(5,  5_000_000)                       # SUB: 0.5 ms/f
        for _ in range(4): lib.mock_c0_tel_add(0, 3_000_000)              # amc_c0: 12ms / 10f = 1.2/4
        for _ in range(7): lib.mock_c2_tel_add(0, 3_571_429)              # amc_c2: ~25ms / 10f = 2.5/7
        for _ in range(2): lib.mock_c0_tel_add(1, 4_000_000)              # rnd_c0: 8ms / 10f = 0.8/2
        for _ in range(9): lib.mock_c2_tel_add(1, 3_444_445)              # rnd_c2: ~31ms / 10f = 3.1/9
        for _ in range(10): lib.mock_c2_tel_add(2, 4_000_000)             # shd_c2: 40ms / 10f = 4.0/10

        # frames == 0 MUST return early safely without modifying log or advancing prev snapshots!
        lib.acnh_c1_tel_log_5s(999, 0, 22.4, 1.0, 12.0)
        assert lib.acnh_c1_tel_test_last_log() == b"", "61b frames==0 must return early without logging!"

        # Now log 10 frames -> exact format & numbers!
        lib.acnh_c1_tel_log_5s(1500, 10, 22.4, 1.5, 14.0)
        line1 = lib.acnh_c1_tel_test_last_log().decode("ascii")
        expected1 = (
            "[ACNH/C1] f=1500 amc=5.0 mdl=2.0 rdr=7.0 shd=3.0 ui=1.5 sub=0.5 oth=3.4 | "
            "smp amc_c0=1.2/4 amc_c2=2.5/7 rnd_c0=0.8/2 rnd_c2=3.1/9 shd_c2=4.0/10\n"
        )
        assert line1 == expected1, f"61b mismatch!\n  got:      {line1!r}\n  expected: {expected1!r}"

        # Consecutive 5s call with no new work reports all zeros (delta-only)!
        lib.acnh_c1_tel_log_5s(1650, 10, 0.0, 0.0, 0.0)
        line2 = lib.acnh_c1_tel_test_last_log().decode("ascii")
        expected2 = (
            "[ACNH/C1] f=1650 amc=0.0 mdl=0.0 rdr=0.0 shd=0.0 ui=0.0 sub=0.0 oth=0.0 | "
            "smp amc_c0=0.0/0 amc_c2=0.0/0 rnd_c0=0.0/0 rnd_c2=0.0/0 shd_c2=0.0/0\n"
        )
        assert line2 == expected2, f"61b zero-delta mismatch!\n  got:      {line2!r}\n  expected: {expected2!r}"

        # Unsigned 32-bit wraparound + d_shd > d_rdr clamp + oth < 0 clamp!
        lib.acnh_c1_tel_test_reset()
        # Prime prev snapshot near UINT32_MAX
        near_max = 0xFFFF_F000
        for i_p in range(6):
            lib.mock_c1_tel_set_raw(i_p, near_max)
        lib.mock_c0_tel_set_raw(near_max, near_max, near_max, near_max)
        lib.mock_c2_tel_set_raw(near_max, near_max, near_max, near_max, near_max, near_max)
        lib.acnh_c1_tel_log_5s(1, 1, 0.0, 0.0, 0.0)  # advance prev snapshots to near_max
        # Now wrap across 2^32 with small deltas: amc=+62500 (1.0ms), rdr=+62500 (1.0ms), shd=+125000 (2.0ms > rdr -> rdr clamps to 0.0!)
        # cpu_work_ms=1.0 (< 1.0+2.0 -> oth clamps to 0.0!), c0/c2 cnt wrap by +3/+5!
        lib.mock_c1_tel_set_raw(0, (near_max + 62500) & 0xFFFF_FFFF)
        lib.mock_c1_tel_set_raw(2, (near_max + 62500) & 0xFFFF_FFFF)
        lib.mock_c1_tel_set_raw(3, (near_max + 125000) & 0xFFFF_FFFF)
        lib.mock_c0_tel_set_raw((near_max + 62500) & 0xFFFF_FFFF, (near_max + 3) & 0xFFFF_FFFF,
                                (near_max + 0) & 0xFFFF_FFFF, (near_max + 0) & 0xFFFF_FFFF)
        lib.mock_c2_tel_set_raw((near_max + 0) & 0xFFFF_FFFF, (near_max + 0) & 0xFFFF_FFFF,
                                (near_max + 0) & 0xFFFF_FFFF, (near_max + 0) & 0xFFFF_FFFF,
                                (near_max + 125000) & 0xFFFF_FFFF, (near_max + 5) & 0xFFFF_FFFF)
        lib.acnh_c1_tel_log_5s(2000, 1, 1.0, 0.0, 0.0)
        line3 = lib.acnh_c1_tel_test_last_log().decode("ascii")
        expected3 = (
            "[ACNH/C1] f=2000 amc=1.0 mdl=0.0 rdr=0.0 shd=2.0 ui=0.0 sub=0.0 oth=0.0 | "
            "smp amc_c0=1.0/3 amc_c2=0.0/0 rnd_c0=0.0/0 rnd_c2=0.0/0 shd_c2=2.0/5\n"
        )
        assert line3 == expected3, f"61b wrap/clamp mismatch!\n  got:      {line3!r}\n  expected: {expected3!r}"

        # 61c: Verify GAME_HOT_HLE_STANDALONE compiles all 6 telemetry macros cleanly as zero-dependency no-ops!
        standalone_src = Path(td) / "test_c1_tel_standalone.c"
        standalone_obj = Path(td) / "test_c1_tel_standalone.o"
        standalone_src.write_text(
            '#define GAME_HOT_HLE_STANDALONE 1\n'
            '#include "acnh_perf_hooks.h"\n'
            'int check_standalone(const void *cp) {\n'
            '    ACNH_C1_SET_MAIN_CPU(cp);\n'
            '    ACNH_C1_BEGIN();\n'
            '    uint32_t t0 = 0u;\n'
            '    ACNH_C0_ADD(amc, t0);\n'
            '    ACNH_C0_ADD(rnd, t0);\n'
            '    ACNH_C2_ADD(amc, t0);\n'
            '    ACNH_C2_ADD(rnd, t0);\n'
            '    ACNH_C2_ADD(shd, t0);\n'
            '    ACNH_C1_END(ACNH_C1_AMC);\n'
            '    return ACNH_C1_IS_MAIN_CPU(cp) ? 1 : 0;\n'
            '}\n'
        )
        res_sa = subprocess.run(
            ["cc", "-c", "-O2", "-Wall", "-Wextra", "-Werror", f"-I{INC_DIR}",
             str(standalone_src), "-o", str(standalone_obj)],
            capture_output=True, text=True,
        )
        assert res_sa.returncode == 0, f"61c GAME_HOT_HLE_STANDALONE compile failed:\n{res_sa.stderr}"
        res_nm = subprocess.run(["nm", "-u", str(standalone_obj)], capture_output=True, text=True)
        assert res_nm.returncode == 0
        for forbidden_sym in ("g_acnh_c1_tel", "g_acnh_c0_tel", "g_acnh_c2_tel", "wiiu_time_ns"):
            assert forbidden_sym not in res_nm.stdout, (
                f"61c GAME_HOT_HLE_STANDALONE MUST NOT reference {forbidden_sym}! nm:\n{res_nm.stdout}"
            )
        print("[PASS] Test 61: Wave W7 Nook Miles OPAQUE_2D_OVERLAY (513..533 + !c1_has_new_frame + Frame-0 wake) & Always-On [ACNH/C1] Telemetry")

        # =====================================================================
        # Test 62: Wave W7F-5 — Airport / Emote Regression Fixes
        #          (62a indoor_pressure >=90 & !wide_ev; 62b Airport wide_ev
        #           draws<650 blocks base/dense_draws/prop_dense/dense_island
        #           while MainField Flyover >=700 stays untouched; 62c offshd_ok
        #           shields NpcActor/NpcParts & requires !in_ev && dense_heavy && gov>=3)
        # =====================================================================
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        lib.mock_set_harness_core(1)
        mem[:] = b"\x00" * len(mem)
        c62 = make_cpu()
        f62 = 0

        efm_s62 = 0x11000; efm_o62 = 0x11400; ev62_a = 0x12000; ev62_b = 0x16000; nm62 = 0x1a000
        wr64(mem, 0x0000f018, efm_s62); wr64(mem, efm_s62, efm_o62)
        ev62_tog = 0
        def set_ev62(raw):
            nonlocal ev62_tog
            if raw is None:
                wr64(mem, efm_o62 + 0x1da0, 0)
            else:
                ev_va = ev62_a if (ev62_tog & 1) == 0 else ev62_b
                ev62_tog += 1
                ctypes.memset(mem_ptr + nm62, 0, 64)
                for idx_b, b_v in enumerate(raw):
                    mem[nm62 + idx_b] = b_v
                wr64(mem, ev_va + 0x2df8, nm62)
                wr64(mem, efm_o62 + 0x1da0, ev_va)
            lib.acnh_perf_test_sync_eventflow(mem_ptr)

        # 62a: Airport cDeparture (draws=80 < 90, even at 48ms c1) MUST NOT latch indoor_pressure!
        lib.mock_set_frame_step_ns(48_000_000)
        for _ in range(30):
            f62 += 1
            c62.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c62))
            lib.acnh_perf_on_frame_end(f62, 80, 50_000_000)
        assert not lib.acnh_perf_indoor_pressure_active() and (lib.mock_get_fast_flags() & PF_INDOOR_PRESSURE) == 0, (
            "62a Airport cDeparture (draws=80 < 90) MUST NOT latch indoor_pressure!"
        )

        # Wide cutscene (Tutorials_Prologue1_Areacheck) blocks entering indoor_pressure even at draws=110!
        set_ev62(b"Tutorials_Prologue1_Areacheck")
        for _ in range(25):
            f62 += 1
            c62.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c62))
            lib.acnh_perf_on_frame_end(f62, 110, 50_000_000)
        assert not lib.acnh_perf_indoor_pressure_active(), (
            "62a Airport wide cutscene Tutorials_Prologue1_Areacheck MUST block entering indoor_pressure!"
        )

        # RoomTent preservation: non-wide dialogue (SNPC_Tnk_Talk) at RoomTent lower bound draws=96 latches cleanly!
        set_ev62(b"SNPC_Tnk_Talk")
        for _ in range(25):
            f62 += 1
            c62.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c62))
            lib.acnh_perf_on_frame_end(f62, 96, 50_000_000)
        assert lib.acnh_perf_indoor_pressure_active() and (lib.mock_get_fast_flags() & PF_INDOOR_PRESSURE) != 0, (
            "62a RoomTent (draws=96, non-wide SNPC_Tnk_Talk) MUST still latch indoor_pressure!"
        )
        set_ev62(None)

        # 62b: Airport entry wide cutscene spike (draws=550 < 650) MUST NOT latch base_island/dense_draws/prop_dense/dense_island!
        lib.acnh_perf_notify_scene_change()
        set_ev62(b"Tutorials_Prologue1_Areacheck")
        lib.mock_set_frame_step_ns(48_000_000)
        for _ in range(30):
            f62 += 1
            c62.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c62))
            lib.acnh_perf_on_frame_end(f62, 550, 48_000_000)
        pf62_air = lib.mock_get_fast_flags()
        assert (pf62_air & (PF_DENSE_DRAWS | PF_PROP_DENSE | PF_DENSE_ISLAND | PF_SHD_SMALL_CASTER)) == 0, (
            f"62b Airport wide ev draws=550 MUST NOT latch Island tiers! flags={pf62_air:#x}"
        )
        assert lib.acnh_perf_cpu_gov_level() == 0, "62b Airport wide ev draws=550 MUST keep cpu_gov_level==0!"

        # MainField Flyover/Island >=700 under wide cutscene MUST stay 100% untouched!
        for _ in range(30):
            f62 += 1
            c62.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c62))
            lib.acnh_perf_on_frame_end(f62, 720, 48_000_000)
        pf62_fly = lib.mock_get_fast_flags()
        assert (pf62_fly & (PF_DENSE_DRAWS | PF_PROP_DENSE | PF_DENSE_ISLAND | PF_SHD_SMALL_CASTER)) == (
            PF_DENSE_DRAWS | PF_PROP_DENSE | PF_DENSE_ISLAND | PF_SHD_SMALL_CASTER
        ), f"62b MainField Flyover draws=720 under wide ev MUST latch all Island tiers! flags={pf62_fly:#x}"

        # Close-up non-wide outdoor dialogue (NNPC_Talk_Sequence) at draws=550 still latches normally!
        lib.acnh_perf_notify_scene_change()
        set_ev62(b"NNPC_Talk_Sequence")
        for _ in range(25):
            f62 += 1
            c62.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c62))
            lib.acnh_perf_on_frame_end(f62, 550, 48_000_000)
        pf62_dlg = lib.mock_get_fast_flags()
        assert (pf62_dlg & (PF_DENSE_DRAWS | PF_PROP_DENSE | PF_DENSE_ISLAND)) == (
            PF_DENSE_DRAWS | PF_PROP_DENSE | PF_DENSE_ISLAND
        ), f"62b non-wide NNPC_Talk_Sequence draws=550 MUST still latch Island tiers! flags={pf62_dlg:#x}"
        set_ev62(None)

        # 62c: mcull Path-B offshd_ok shields NpcActor/NpcParts AND requires !in_ev && dense_island_heavy && gov>=3!
        lib.acnh_perf_notify_scene_change()
        lib.mock_set_frame_step_ns(48_000_000)
        for _ in range(55):
            f62 += 1
            c62.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c62))
            lib.acnh_perf_on_frame_end(f62, 950, 48_000_000)
        assert lib.acnh_perf_dense_island_active() and lib.acnh_perf_cpu_gov_level() == 3
        lib.acnh_perf_update_live_camera(0.0, 0.0, 20.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-20.0)
        wao62 = 0x38000; wpos62 = 0x38400
        wrf32(mem, wpos62 + 0, 0.0); wrf32(mem, wpos62 + 4, 0.0); wrf32(mem, wpos62 + 8, 0.0)
        for _ in range(4):
            f62 += 1
            c62.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c62))
            lib.acnh_perf_on_frame_end(f62, 950, 48_000_000)
            c62.x[0] = wao62; c62.x[1] = wpos62; lib.hle_perf_worldao_set_center(ctypes.byref(c62))
            c62.x[0] = wao62; lib.hle_perf_worldao_draw_impl(ctypes.byref(c62))
        assert lib.acnh_perf_is_worldao_skipped() and not lib.acnh_perf_depth_shadow_clean_off_active()
        mgr_sl62 = 0x39000; mgr62 = 0x39100; sub62 = 0x3a000; shh62 = 0x3c000; sha62 = 0x3e000; shf62 = 0x3f100
        wr64(mem, 0x0000f008, mgr_sl62); wr64(mem, mgr_sl62, mgr62)
        wr64(mem, mgr62 + 0x58, sub62); wr64(mem, mgr62 + 0x78, 0)
        fm62 = sub62 + 0x138
        wrf32(mem, fm62 + 0x00, 1.0); wrf32(mem, fm62 + 0x14, 1.0); wrf32(mem, fm62 + 0x28, 1.0); wrf32(mem, fm62 + 0x2c, -20.0)
        wrf32(mem, fm62 + 0xe0, 1.0); wrf32(mem, fm62 + 0xe4, 500.0)
        wr64(mem, sub62 + 0xe88, shh62); wr32(mem, shh62 + 0x1a70, 1); wr64(mem, shh62 + 0x1a78, sha62)
        wr64(mem, sha62 + 0x378, shf62); wr32(mem, shf62 + 0x438, 1)
        wrf32(mem, shf62 + 0x43c, 1.0); wrf32(mem, shf62 + 0x448, 9999.0)
        def mk_mc62(slot_idx, avt, pid, pz=70.0, rad=4.0):
            # Stride 0x1800 = 96*64 -> identical (mc >> 6) % 12 and % 6 across all test actors!
            base = 0x40000 + slot_idx * 0x1800
            mc = base; act = base + 0xa00; xf = base + 0xc00; mdl = base + 0x1000
            wr32(mem, mc + 0x8f8, 0x000); wr32(mem, mc + 0x8b0, 0); wr64(mem, mc + 0x938, 0)
            wr64(mem, mc + 0x48, act); wr64(mem, mc + 0x8a8, mdl)
            wr64(mem, act + 0x00, avt); wr32(mem, act + 0x15c, pid); wr64(mem, act + 0x68, xf)
            wrf32(mem, xf + 0x278, 0.0); wrf32(mem, xf + 0x27c, 0.0); wrf32(mem, xf + 0x280, pz)
            wrf32(mem, xf + 0x290, 0.0); mem[xf + 0x2c8] = 0
            wr64(mem, mdl + 0x88, 0)
            wrf32(mem, mdl + 0x290, 0.0); wrf32(mem, mdl + 0x294, 0.0); wrf32(mem, mdl + 0x298, pz); wrf32(mem, mdl + 0x29c, rad)
            return mc
        mc_prop62    = mk_mc62(0, 0x04061de8, 40)   # Normal static prop -> eligible for offshd_ok
        npc_cases62  = [
            ("NpcActor_vt",  mk_mc62(1, 0x040d58a0, 40)),
            ("NpcParts_vt",  mk_mc62(2, 0x040dd428, 40)),
            ("Npc_pid5",     mk_mc62(3, 0x04061de8, 5)),
            ("Npc_pid6",     mk_mc62(4, 0x04061de8, 6)),
            ("Npc_pid25",    mk_mc62(5, 0x04061de8, 25)),
            ("NpcParts_126", mk_mc62(6, 0x04061de8, 126)),
            ("NpcParts_128", mk_mc62(7, 0x04061de8, 128)),
            ("NpcParts_130", mk_mc62(8, 0x04061de8, 130)),
        ]
        all_mcs62 = [mc_prop62] + [m for _, m in npc_cases62]
        for _ in range(10):
            f62 += 1
            c62.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c62))
            lib.acnh_perf_on_frame_end(f62, 950, 48_000_000)
            c62.x[0] = wao62; c62.x[1] = wpos62; lib.hle_perf_worldao_set_center(ctypes.byref(c62))
            c62.x[0] = wao62; lib.hle_perf_worldao_draw_impl(ctypes.byref(c62))
            for mcv in all_mcs62:
                lib.mock_set_mcull_ret(0x55); c62.x[0] = mcv; lib.acnh_perf_gate_model_cull(ctypes.byref(c62))
        while (f62 % 12) != 1:
            f62 += 1
            c62.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c62))
            lib.acnh_perf_on_frame_end(f62, 950, 48_000_000)
            c62.x[0] = wao62; c62.x[1] = wpos62; lib.hle_perf_worldao_set_center(ctypes.byref(c62))
            c62.x[0] = wao62; lib.hle_perf_worldao_draw_impl(ctypes.byref(c62))
        assert lib.acnh_perf_is_worldao_skipped()
        # Baseline: normal prop skips via offshd_ok (0xc0000000u), while EVERY NpcActor/NpcParts variant is SHIELDED!
        lib.mock_set_mcull_ret(0x55); c62.x[0] = mc_prop62; lib.acnh_perf_gate_model_cull(ctypes.byref(c62))
        assert c62.x[0] == 0, "62c baseline static prop MUST skip via offshd_ok on dense gov==3 !in_ev!"
        for lbl_n, mcv_n in npc_cases62:
            lib.mock_set_mcull_ret(0x55); c62.x[0] = mcv_n; lib.acnh_perf_gate_model_cull(ctypes.byref(c62))
            assert c62.x[0] == 0x55, f"62c offshd_ok MUST shield {lbl_n} from 0xc0000000u shadow bypass!"

        # !perf_in_event_cutscene(mem) guard: active EventFlow (even with prop_dense && draws=950 && gov==3)
        # MUST block offshd_ok and invalidate cached 0xc0000000u proof immediately!
        set_ev62(b"Tutorials_Prologue1_Areacheck")
        lib.mock_set_mcull_ret(0x55); c62.x[0] = mc_prop62; lib.acnh_perf_gate_model_cull(ctypes.byref(c62))
        assert c62.x[0] == 0x55, "62c active wide EventFlow MUST block offshd_ok even at draws=950 gov==3!"
        lib.acnh_perf_apply_cfg_buf(b"outdoor_ev_cull=0\n")
        set_ev62(b"NNPC_Talk_Sequence")
        lib.mock_set_mcull_ret(0x55); c62.x[0] = mc_prop62; lib.acnh_perf_gate_model_cull(ctypes.byref(c62))
        assert c62.x[0] == 0x55, "62c active EventFlow (!ev_closeup) MUST block offshd_ok!"
        lib.acnh_perf_apply_cfg_buf(b"outdoor_ev_cull=1\n")
        set_ev62(None)
        # Re-prove under !in_ev -> skips again!
        lib.mock_set_mcull_ret(0x55); c62.x[0] = mc_prop62; lib.acnh_perf_gate_model_cull(ctypes.byref(c62))
        assert c62.x[0] == 0, "62c prop MUST resume offshd_ok skip after EventFlow ends!"

        # perf_cpu_gov_level() >= 3u guard: step cpu_gov down to 2 (27.5ms < 29.0 dn, >= 26.5 hold) while
        # keeping dense_island_heavy() True (draws=950) -> offshd_ok MUST become False!
        lib.mock_set_frame_step_ns(27_500_000)
        for _ in range(30):
            f62 += 1
            c62.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c62))
            lib.acnh_perf_on_frame_end(f62, 950, 27_500_000)
            c62.x[0] = wao62; c62.x[1] = wpos62; lib.hle_perf_worldao_set_center(ctypes.byref(c62))
            c62.x[0] = wao62; lib.hle_perf_worldao_draw_impl(ctypes.byref(c62))
        while (f62 % 12) != 1 or not lib.acnh_perf_is_worldao_skipped():
            f62 += 1
            c62.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c62))
            lib.acnh_perf_on_frame_end(f62, 950, 27_500_000)
            c62.x[0] = wao62; c62.x[1] = wpos62; lib.hle_perf_worldao_set_center(ctypes.byref(c62))
            c62.x[0] = wao62; lib.hle_perf_worldao_draw_impl(ctypes.byref(c62))
        assert lib.acnh_perf_cpu_gov_level() == 2 and (lib.mock_get_fast_flags() & PF_PROP_DENSE) != 0, (
            f"62c expected gov==2 with prop_dense latched, got gov={lib.acnh_perf_cpu_gov_level()}"
        )
        lib.mock_set_mcull_ret(0x55); c62.x[0] = mc_prop62; lib.acnh_perf_gate_model_cull(ctypes.byref(c62))
        assert c62.x[0] == 0x55, "62c offshd_ok MUST require perf_cpu_gov_level() >= 3u (gov==2 MUST NOT bypass shadow)!"

        # perf_dense_island_heavy() guard: zoomed outdoor draws=360 @ 48ms reaches gov==3 & dense_island_latched
        # WITHOUT prop_dense_latched (!perf_dense_island_heavy()) -> offshd_ok MUST stay False!
        lib.acnh_perf_notify_scene_change()
        lib.mock_set_frame_step_ns(48_000_000)
        for _ in range(60):
            f62 += 1
            c62.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c62))
            lib.acnh_perf_on_frame_end(f62, 360, 48_000_000)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 20.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-20.0)
        for _ in range(10):
            f62 += 1
            c62.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c62))
            lib.acnh_perf_on_frame_end(f62, 360, 48_000_000)
            c62.x[0] = wao62; c62.x[1] = wpos62; lib.hle_perf_worldao_set_center(ctypes.byref(c62))
            c62.x[0] = wao62; lib.hle_perf_worldao_draw_impl(ctypes.byref(c62))
            lib.mock_set_mcull_ret(0x55); c62.x[0] = mc_prop62; lib.acnh_perf_gate_model_cull(ctypes.byref(c62))
        while (f62 % 12) != 1 or not lib.acnh_perf_is_worldao_skipped():
            f62 += 1
            c62.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c62))
            lib.acnh_perf_on_frame_end(f62, 360, 48_000_000)
            c62.x[0] = wao62; c62.x[1] = wpos62; lib.hle_perf_worldao_set_center(ctypes.byref(c62))
            c62.x[0] = wao62; lib.hle_perf_worldao_draw_impl(ctypes.byref(c62))
        pf62_nh = lib.mock_get_fast_flags()
        assert lib.acnh_perf_cpu_gov_level() == 3 and (pf62_nh & PF_DENSE_ISLAND) != 0 and (pf62_nh & PF_PROP_DENSE) == 0, (
            f"62c expected gov==3 & dense_island & !prop_dense, got gov={lib.acnh_perf_cpu_gov_level()} pf={pf62_nh:#x}"
        )
        lib.mock_set_mcull_ret(0x55); c62.x[0] = mc_prop62; lib.acnh_perf_gate_model_cull(ctypes.byref(c62))
        assert c62.x[0] == 0x55, "62c offshd_ok MUST require perf_dense_island_heavy() (gov==3 w/o prop_dense MUST NOT bypass shadow)!"
        print("[PASS] Test 62: Wave W7F-5 Airport/Emote Regression Fixes (indoor>=90+!wide_ev, wide_ev<650 Island shield, offshd_ok NPC/!in_ev/dense_heavy/gov3)")
        # =====================================================================
        # Test 63: Engineer E10 Pack —
        #   63a: mcull Path-C active under 30 Hz shadows (gov==3, !clean_off)
        #        + moving cad=3 (10 Hz) vs static_cam rem_q8 cad=6 (5 Hz)
        #   63b: pcloth Hole A (non-unity NPC/prop 15 Hz >12u|stationary & 10 Hz >24u,
        #        cloth_lod==1 on 1/30s, NEVER cloth_lod==2, PlayerParts/fade shielded)
        #        + Hole B (Player stationary 7.5 Hz w/ 3/4 do_root_reproject + instant 15 Hz wake)
        #   63c: Widened 0-ULP acnh_perf_try_t1_static_mc_fast 0x104u whitelist
        #        (admits idle PutItem / fences / flowers / static FgActor;
        #         strictly rejects Player, NPC/NpcParts, Critters, active FgTree,
        #         edited PutItem, shielded actors, UI preview, has_mbl!)
        #   63d: Accurate [ACNH/C1] + [ACNH/C1W] kwait/c1_wall telemetry & ACNH_HOT acnh_read_tb32
        # =====================================================================
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        lib.mock_set_harness_core(1)
        mem[:] = b"\x00" * len(mem)
        c63 = make_cpu()
        f63 = 0

        # Ramp dense outdoor Island to gov == 3 with default 30 Hz shadows ON (gate_depth_shadow_off=false)
        lib.mock_set_frame_step_ns(48_000_000)
        for _ in range(55):
            f63 += 1
            c63.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c63))
            lib.acnh_perf_on_frame_end(f63, 950, 48_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0,
                                             1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        assert lib.acnh_perf_dense_island_active() and lib.acnh_perf_cpu_gov_level() == 3
        assert not lib.acnh_perf_depth_shadow_clean_off_active(), "63a requires 30 Hz shadows ON!"

        # Prime WorldAoMap so acnh_perf_is_worldao_skipped() == True!
        wao63 = 0x11000; wpos63 = 0x11400
        wrf32(mem, wpos63 + 0, 0.0); wrf32(mem, wpos63 + 4, 0.0); wrf32(mem, wpos63 + 8, 0.0)
        for _ in range(3):
            f63 += 1
            c63.x[0] = 0x30000; lib.acnh_perf_realtime_proc_frame(ctypes.byref(c63))
            lib.acnh_perf_on_frame_end(f63, 950, 48_000_000)
            c63.x[0] = wao63; c63.x[1] = wpos63; lib.hle_perf_worldao_set_center(ctypes.byref(c63))
            c63.x[0] = wao63; lib.hle_perf_worldao_draw_impl(ctypes.byref(c63))
        assert lib.acnh_perf_is_worldao_skipped(), "63a requires worldao_skipped == True!"

        # 63a: mcull Path-C MUST stay ACTIVE under 30 Hz shadows ON (gov==3 && worldao_skipped)!
        fr_sp63 = 0x20000; fr_mgr63 = 0x20100; fr_sub63 = 0x22000
        wr64(mem, 0x0000f008, fr_sp63); wr64(mem, fr_sp63, fr_mgr63)
        wr64(mem, fr_mgr63 + 0x58, fr_sub63); wr64(mem, fr_mgr63 + 0x78, 0)
        fm63 = fr_sub63 + 0x138
        wrf32(mem, fm63 + 0x00, 1.0); wrf32(mem, fm63 + 0x14, 1.0); wrf32(mem, fm63 + 0x28, 1.0); wrf32(mem, fm63 + 0x2c, -50.0)
        wrf32(mem, fm63 + 0xe0, 1.0); wrf32(mem, fm63 + 0xe4, 500.0)
        mc_c63 = 0x30000; act_c63 = 0x30a00; xf_c63 = 0x30e00; mdl_c63 = 0x31200
        wr32(mem, mc_c63 + 0x8f8, 0x400); wr64(mem, mc_c63 + 0x48, act_c63); wr64(mem, mc_c63 + 0x8a8, mdl_c63)
        wr64(mem, act_c63 + 0x68, xf_c63); wrf32(mem, xf_c63 + 0x280, 80.0)  # z=80 -> outside main by 29u!
        wrf32(mem, mdl_c63 + 0x298, 80.0); wrf32(mem, mdl_c63 + 0x29c, 2.0)
        # Warm 9 frames (8f mc_age + 1f pos cache)
        for _ in range(9):
            f63 += 1; lib.acnh_perf_on_frame_end(f63, 950, 48_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            lib.mock_set_mcull_ret(0x55); c63.x[0] = mc_c63; lib.acnh_perf_gate_model_cull(ctypes.byref(c63))
        # Align to phase % 6 == 0, then verify static_cam runs cadence 6 (10/12 skips = 5 Hz!) under 30 Hz shadows ON!
        while (((mc_c63 >> 6) + f63) % 6) != 0:
            f63 += 1; lib.acnh_perf_on_frame_end(f63, 950, 48_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            lib.mock_set_mcull_ret(0x55); c63.x[0] = mc_c63; lib.acnh_perf_gate_model_cull(ctypes.byref(c63))
        st_sk63 = 0
        for _ in range(12):
            f63 += 1; lib.acnh_perf_on_frame_end(f63, 950, 48_000_000)
            lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            lib.mock_set_mcull_ret(0x55); c63.x[0] = mc_c63; lib.acnh_perf_gate_model_cull(ctypes.byref(c63))
            if c63.x[0] == 1: st_sk63 += 1
        assert st_sk63 == 10, f"63a 30Hz-shadows-ON static Path-C expected 10/12 (5Hz cad6), got {st_sk63}"
        # Moving camera (move_dist = 0.5u < 1.5f) MUST stay cadence 3 (8/12 skips = 10 Hz!)
        mv_sk63 = 0
        mv_cx = 0.0
        for _ in range(12):
            f63 += 1; lib.acnh_perf_on_frame_end(f63, 950, 48_000_000)
            mv_cx += 0.5
            lib.acnh_perf_update_live_camera(mv_cx, 0.0, 50.0, mv_cx, 0.0, 0.0, 1,0,0,-mv_cx, 0,1,0,0, 0,0,1,-50.0)
            lib.mock_set_mcull_ret(0x55); c63.x[0] = mc_c63; lib.acnh_perf_gate_model_cull(ctypes.byref(c63))
            if c63.x[0] == 1: mv_sk63 += 1
        assert mv_sk63 == 8, f"63a 30Hz-shadows-ON moving Path-C expected 8/12 (10Hz cad3), got {mv_sk63}"
        # Opt-in depth_shadow_off=1 MUST re-enable promote_shd_to_b (calls orig -> 0x55)!
        lib.acnh_perf_apply_cfg_buf(b"depth_shadow_off=1\n")
        ds63 = 0x12000; casc63 = 0x12800
        wr32(mem, ds63 + 0x238, 1); wr32(mem, ds63 + 0x370, 1); wr64(mem, ds63 + 0x378, casc63)
        c63.x[0] = ds63; c63.x[30] = 0x02b264e8; lib.acnh_perf_gate_depth_shadow(ctypes.byref(c63))
        assert lib.acnh_perf_depth_shadow_clean_off_active()
        for _ in range(3):
            f63 += 1; lib.acnh_perf_on_frame_end(f63, 950, 48_000_000)
            lib.acnh_perf_update_live_camera(mv_cx, 0.0, 50.0, mv_cx, 0.0, 0.0, 1,0,0,-mv_cx, 0,1,0,0, 0,0,1,-50.0)
            lib.mock_set_mcull_ret(0x55); c63.x[0] = mc_c63; lib.acnh_perf_gate_model_cull(ctypes.byref(c63))
            assert c63.x[0] == 0x55, "63a opt-in depth_shadow_off=1 MUST still promote Path-C->B!"
        lib.acnh_perf_apply_cfg_buf(b"depth_shadow_off=0\n")

        # 63b: PhiveCloth Hole A (non-unity NPC 15/10 Hz fallback, NEVER cloth_lod==2, cloth_lod==1 on 1/30s)
        #      + Hole B (Player strictly stationary 7.5 Hz w/ 3/4 do_root_reproject + instant 15 Hz wake!)
        big_mem63 = mmap.mmap(-1, 0x4300000)
        big_arr63 = None
        try:
            big_arr63 = (ctypes.c_uint8 * 0x4300000).from_buffer(big_mem63)
            big_ptr63 = ctypes.addressof(big_arr63)
            wr64(big_arr63, 0x042d0670, 0x00100000)
            wr64(big_arr63, 0x042d0660, 0x00100100); big_arr63[0x00100100] = 0
            wr64(big_arr63, 0x042d1740, 0x00100200)
            wr64(big_arr63, 0x042d17b0, 0x00100300)
            for off_id in (0, 20, 40): wrf32(big_arr63, 0x00100300 + off_id, 1.0)
            efm_s63 = 0x00102000; efm_o63 = 0x00102400
            wr64(big_arr63, 0x0000f018, efm_s63); wr64(big_arr63, efm_s63, efm_o63)
            wr64(big_arr63, efm_o63 + 0x1da0, 0)

            def mk_cl63(base, pid, avt, px, scale_val=1.0, blend_u=0x3f800000):
                cl = base; x22 = base + 0x100; skel = base + 0x200; arr_e = base + 0x300
                r_arr = base + 0x400; l1 = base + 0x500; l2 = base + 0x540; l3 = base + 0x580
                mc = base + 0x700; mdl = base + 0x1000; act = base + 0x1400; xf = base + 0x1800
                pmdl = base + 0x1c00
                wr32(big_arr63, cl + 0x48, 1 << 17)
                wr32(big_arr63, cl + 0x10, 1); wr32(big_arr63, cl + 0x18, arr_e); wr32(big_arr63, cl + 0x50, x22)
                wr32(big_arr63, arr_e + 24, 1); wr32(big_arr63, arr_e + 28, blend_u); wr32(big_arr63, arr_e + 32, 6)
                wr32(big_arr63, x22 + 8, 1); wr32(big_arr63, x22 + 16, l1)
                wr32(big_arr63, x22 + 24, 1); wr32(big_arr63, x22 + 32, r_arr)
                wr32(big_arr63, x22 + 40, skel); wr32(big_arr63, skel + 56, base + 0x280)
                for off_r in (0, 20, 40): wrf32(big_arr63, r_arr + off_r, 1.0)
                wr32(big_arr63, l1 + 0, 1); wr32(big_arr63, l1 + 8, l2)
                wr32(big_arr63, l2 + 0, 1); wr32(big_arr63, l2 + 8, l3)
                wr64(big_arr63, mc + 0x48, act); wr64(big_arr63, mc + 0x8a8, mdl); wr32(big_arr63, mc + 0x8f8, 0x202)
                wr64(big_arr63, mc + 0xdc0, pmdl)
                wr64(big_arr63, act + 0x00, avt); wr32(big_arr63, act + 0x15c, pid); wr64(big_arr63, act + 0x68, xf)
                wrf32(big_arr63, xf + 0x278, px); wrf32(big_arr63, xf + 0x284, px)
                for m_va in (mdl, pmdl):
                    wrf32(big_arr63, m_va + 0x238, scale_val); wrf32(big_arr63, m_va + 0x24c, scale_val); wrf32(big_arr63, m_va + 0x260, scale_val)
                    wrf32(big_arr63, m_va + 0x244, px); wrf32(big_arr63, m_va + 0x264, 0.0)
                    for o in (0x268, 0x26c, 0x270): wrf32(big_arr63, m_va + o, scale_val)
                    for o in (0x274, 0x278, 0x27c): wrf32(big_arr63, m_va + o, 1.0)
                return cl, mc, mdl, xf

            # Reset camera to (0,0,50)->(0,0,0) and clear any cut cooldown
            for _ in range(4):
                f63 += 1; lib.acnh_perf_on_frame_end(f63, 950, 48_000_000)
                lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)

            n_close_mv = mk_cl63(0x160000,   6, 0x040d58a0,  8.0, 1.5)   # Non-unity NPC <=12u moving -> 30 Hz cloth_lod=1
            n_close_st = mk_cl63(0x164000,   6, 0x040d58a0,  8.0, 1.5)   # Non-unity NPC <=12u stationary -> 15 Hz conserved-dt
            n_mid16    = mk_cl63(0x168000,   6, 0x040d58a0, 16.0, 1.5)   # Non-unity NPC >12u (16u) -> 15 Hz conserved-dt
            n_far30    = mk_cl63(0x16c000,   5, 0x040d58a0, 30.0, 1.5)   # Non-unity NPC >24u (30u) -> 10 Hz conserved-dt
            p_prop16   = mk_cl63(0x170000, 132, 0x040f4030, 16.0, 1.5)   # Non-unity prop (actor_kind==0) >12u -> 15 Hz
            pp_badsc   = mk_cl63(0x174000, 124, 0x040e6488, 16.0, 1.5)   # Non-unity PlayerParts -> 30 Hz shielded!
            plr_stat   = mk_cl63(0x178000,   1, 0x040e3578,  2.0, 1.0)   # Unity Player body -> 7.5 Hz stationary / 15 Hz move!

            lib.mock_enable_fa00(True)
            c63b = Cpu(); c63b.mem = big_ptr63; c63b.sp = 0x1b0000
            dt30 = 1.0 / 30.0
            all_63b = [
                ("n_mv", n_close_mv), ("n_st", n_close_st), ("n_16", n_mid16),
                ("n_30", n_far30), ("pr16", p_prop16), ("pp16", pp_badsc), ("plr", plr_stat),
            ]
            # Warm 6 frames (first_4f + 4 idle solves for stationary actors)
            for k in range(6):
                f63 += 1; lib.acnh_perf_on_frame_end(f63, 950, 48_000_000)
                wrf32(big_arr63, n_close_mv[2] + 0x244, 8.0 + 0.1 * k)
                wrf32(big_arr63, n_close_mv[3] + 0x278, 8.0 + 0.1 * k)
                for _, (cl_i, mc_i, mdl_i, _) in all_63b:
                    c63b.x[0] = cl_i; c63b.x[1] = mdl_i; c63b.x[3] = 0; set_vf32(c63b, 0, dt30)
                    lib.acnh_perf_set_phive_cloth_mc_hint(mc_i)
                    lib.hle_perf_phive_cloth_calc(ctypes.byref(c63b))
                    lib.acnh_perf_set_phive_cloth_mc_hint(0)
                    assert lib.mock_get_pcloth_last_lod() != 2, "63b cloth_lod MUST NEVER be 2!"
            # Measure 12 frames (full will_skip + fast_cpu + calc parity!)
            r63b = {tag: [0, 0, 0] for tag, _ in all_63b}  # [sim, fa00, skip]
            dts63b = {tag: [] for tag, _ in all_63b}
            lods63b = {tag: [] for tag, _ in all_63b}
            for k in range(12):
                f63 += 1; lib.acnh_perf_on_frame_end(f63, 950, 48_000_000)
                wrf32(big_arr63, n_close_mv[2] + 0x244, 8.6 + 0.1 * k)
                wrf32(big_arr63, n_close_mv[3] + 0x278, 8.6 + 0.1 * k)
                for tag, (cl_i, mc_i, mdl_i, _) in all_63b:
                    pred = lib.acnh_perf_will_skip_phive_cloth(big_ptr63, cl_i, mc_i)
                    bf = lib.mock_get_fa00_calls()
                    did = lib.acnh_perf_try_skip_phive_cloth_fast_cpu(ctypes.byref(c63b), cl_i, mc_i, dt30, 0, True)
                    assert did == pred, f"63b {tag}: fast_cpu ({did}) != will_skip ({pred})"
                    if did:
                        if lib.mock_get_fa00_calls() > bf:
                            assert lib.mock_get_fa00_last_flag() == 1
                            r63b[tag][1] += 1
                        else:
                            r63b[tag][2] += 1
                    else:
                        bs = lib.mock_get_pcloth_calls()
                        c63b.x[0] = cl_i; c63b.x[1] = mdl_i; c63b.x[3] = 0; set_vf32(c63b, 0, dt30)
                        lib.acnh_perf_set_phive_cloth_mc_hint(mc_i)
                        lib.hle_perf_phive_cloth_calc(ctypes.byref(c63b))
                        lib.acnh_perf_set_phive_cloth_mc_hint(0)
                        assert lib.mock_get_pcloth_calls() == bs + 1
                        r63b[tag][0] += 1
                        dts63b[tag].append(lib.mock_get_pcloth_last_dt())
                        lods63b[tag].append(lib.mock_get_pcloth_last_lod())
            assert r63b["n_mv"] == [12, 0, 0], f"63b Hole A close moving NPC expected [12,0,0], got {r63b['n_mv']}"
            assert all(l == 1 for l in lods63b["n_mv"]), f"63b close moving NPC MUST stay cloth_lod==1, got {lods63b['n_mv']}"
            assert r63b["n_st"] == [6, 0, 6],  f"63b Hole A stationary <=12u NPC expected [6,0,6] (15Hz), got {r63b['n_st']}"
            assert r63b["n_16"] == [6, 0, 6],  f"63b Hole A >12u NPC expected [6,0,6] (15Hz), got {r63b['n_16']}"
            assert r63b["n_30"] == [4, 0, 8],  f"63b Hole A >24u NPC expected [4,0,8] (10Hz), got {r63b['n_30']}"
            assert r63b["pr16"] == [6, 0, 6],  f"63b Hole A >12u actor_kind==0 prop expected [6,0,6] (15Hz), got {r63b['pr16']}"
            assert r63b["pp16"] == [12, 0, 0], f"63b Hole A PlayerParts MUST stay shielded [12,0,0], got {r63b['pp16']}"
            assert any(math.isclose(d, 2.0 * dt30, rel_tol=1e-4) for d in dts63b["n_16"]), "63b n_16 must conserve 2x dt!"
            assert any(math.isclose(d, 3.0 * dt30, rel_tol=1e-4) for d in dts63b["n_30"]), "63b n_30 must conserve 3x dt!"
            for tag in ("n_mv", "n_st", "n_16", "n_30", "pr16", "pp16", "plr"):
                assert all(l != 2 for l in lods63b[tag]), f"63b {tag} MUST NEVER use cloth_lod==2! got {lods63b[tag]}"
            assert r63b["plr"]  == [3, 9, 0],  f"63b Hole B stationary Player expected [3 sim, 9 fa00, 0 pure] (7.5Hz), got {r63b['plr']}"
            assert all(l == 1 for l in lods63b["plr"]), f"63b Player MUST keep cloth_lod==1, got {lods63b['plr']}"
            # Hole B instant 15 Hz wake on ANY transform change on Player!
            plr_mv_sim = plr_mv_fa00 = 0
            for k in range(12):
                f63 += 1; lib.acnh_perf_on_frame_end(f63, 950, 48_000_000)
                wrf32(big_arr63, plr_stat[2] + 0x244, 2.0 + 0.15 * (k + 1))
                wrf32(big_arr63, plr_stat[3] + 0x278, 2.0 + 0.15 * (k + 1))
                bf = lib.mock_get_fa00_calls()
                if lib.acnh_perf_try_skip_phive_cloth_fast_cpu(ctypes.byref(c63b), plr_stat[0], plr_stat[1], dt30, 0, True):
                    assert lib.mock_get_fa00_calls() == bf + 1 and lib.mock_get_fa00_last_flag() == 1
                    plr_mv_fa00 += 1
                else:
                    bs = lib.mock_get_pcloth_calls()
                    c63b.x[0] = plr_stat[0]; c63b.x[1] = plr_stat[2]; c63b.x[3] = 0; set_vf32(c63b, 0, dt30)
                    lib.acnh_perf_set_phive_cloth_mc_hint(plr_stat[1])
                    lib.hle_perf_phive_cloth_calc(ctypes.byref(c63b))
                    lib.acnh_perf_set_phive_cloth_mc_hint(0)
                    assert lib.mock_get_pcloth_calls() == bs + 1
                    assert lib.mock_get_pcloth_last_lod() == 1
                    plr_mv_sim += 1
            assert plr_mv_sim == 6 and plr_mv_fa00 == 6, (
                f"63b Hole B moving Player MUST wake immediately to 15Hz [6 sim, 6 fa00], got [{plr_mv_sim}, {plr_mv_fa00}]"
            )
            lib.mock_enable_fa00(False)
        finally:
            big_arr63 = None
            big_mem63.close()

        # 63c: Widened 0-ULP acnh_perf_try_t1_static_mc_fast culled-static 0x104u whitelist!
        vt_t63 = 0x50000; xf_vt63 = 0x50400; p890_63 = 0x50800
        wr64(mem, vt_t63 + 0x1b8, 0x01044c70); wr64(mem, vt_t63 + 0x1c0, 0x01044d00); wr64(mem, vt_t63 + 0x1d0, 0x010455a0)
        wr64(mem, xf_vt63 + 0x188, 0x0102e580); wr64(mem, xf_vt63 + 0x190, 0x010262f0)
        wr64(mem, p890_63 + 0x00, 0x0415a000)
        def mk_t1_63(base, avt, pid, mstate=1, edit_st=0, fg_294=0, fg_29b=0, view_idx=0):
            mc = base; act = base + 0xa00; xf = base + 0x1400; mdl = base + 0x1800
            ctypes.memset(mem_ptr + base, 0, 0x2000)
            wr64(mem, mc + 0x00, vt_t63); wr64(mem, mc + 0x48, act); wr64(mem, mc + 0x890, p890_63); wr64(mem, mc + 0x8a8, mdl)
            wr32(mem, mc + 0x170, 0xffffffff); wr32(mem, mc + 0x8b0, view_idx); wr32(mem, mc + 0x8f8, 0x104)
            wr64(mem, act + 0x00, avt); wr32(mem, act + 0x150, mstate); wr32(mem, act + 0x15c, pid)
            wr64(mem, act + 0x68, xf)
            if avt == 0x04073948:
                wr32(mem, act + 0x8e8, edit_st)
            if avt == 0x04060418:
                wr32(mem, act + 0x294, fg_294)
                mem[act + 0x29b] = fg_29b
            wr64(mem, xf + 0x00, xf_vt63)
            for o in (0x2a0, 0x2a4, 0x2a8): wrf32(mem, xf + o, 1.0)
            for o in (0x268, 0x26c, 0x270, 0x274, 0x278, 0x27c): wrf32(mem, mdl + o, 1.0)
            wrf32(mem, xf + 0x278, 20.0); wrf32(mem, mdl + 0x238, 1.0); wrf32(mem, mdl + 0x24c, 1.0); wrf32(mem, mdl + 0x260, 1.0)
            wrf32(mem, mdl + 0x244, 20.0)
            # Prime T1 static cache via hle_perf_model_sync_transform (10 frames)
            for _ in range(10):
                nonlocal f63
                f63 += 1; lib.acnh_perf_on_frame_end(f63, 950, 48_000_000)
                c63.x[0] = mc; c63.x[1] = xf; lib.hle_perf_model_sync_transform(ctypes.byref(c63))
            return mc, mdl
        # Admitted stationary unshielded static actors:
        t1_admit = [
            ("idle_putitem_p10", *mk_t1_63(0x60000, 0x04073948, 10, edit_st=0)),
            ("idle_putitem_p9",  *mk_t1_63(0x62000, 0x04073948,  9, edit_st=0)),
            ("fence_flower",     *mk_t1_63(0x64000, 0x04065000, 64)),
            ("static_fg_tree",   *mk_t1_63(0x66000, 0x04060418, 18, fg_294=0, fg_29b=0)),
        ]
        for lbl_ok, mc_ok, _ in t1_admit:
            assert lib.acnh_perf_try_t1_static_mc_fast(ctypes.byref(c63), mc_ok), (
                f"63c culled-static 0x104u {lbl_ok} MUST be admitted by widened t1_static_mc_fast!"
            )
        # Active ModelBindLight owner MUST reject immediately!
        mbl63 = (ctypes.c_uint32 * 1)(t1_admit[0][2])
        lib.acnh_perf_set_bind_light_models(mbl63, 1)
        assert not lib.acnh_perf_try_t1_static_mc_fast(ctypes.byref(c63), t1_admit[0][1]), (
            "63c has_mbl PutItem MUST be rejected from 0x104u fast path!"
        )
        lib.acnh_perf_set_bind_light_models(None, 0)
        # Strictly rejected actors:
        t1_reject = [
            ("edited_putitem",  *mk_t1_63(0x68000, 0x04073948, 10, edit_st=2)),
            ("player_vt",       *mk_t1_63(0x6a000, 0x040e3578,  1)),
            ("player_parts",    *mk_t1_63(0x6c000, 0x040e6488, 124)),
            ("npc_actor",       *mk_t1_63(0x6e000, 0x040d58a0,  5)),
            ("npc_parts",       *mk_t1_63(0x70000, 0x040dd428, 126)),
            ("critter_insect",  *mk_t1_63(0x72000, 0x04080000, 84)),
            ("critter_fish",    *mk_t1_63(0x74000, 0x04080000, 135)),
            ("critter_seacr",   *mk_t1_63(0x76000, 0x04080000, 137)),
            ("critter_bird",    *mk_t1_63(0x78000, 0x04080000, 140)),
            ("active_fgtree_s", *mk_t1_63(0x7a000, 0x04060418, 18, fg_294=1, fg_29b=0)),
            ("active_fgtree_f", *mk_t1_63(0x7c000, 0x04060418, 18, fg_294=0, fg_29b=0x08)),
            ("ui_shielded",     *mk_t1_63(0x7e000, 0x04090000, 12)),
            ("non_main_view",   *mk_t1_63(0x80000, 0x04073948, 10, view_idx=1)),
        ]
        for lbl_no, mc_no, _ in t1_reject:
            assert not lib.acnh_perf_try_t1_static_mc_fast(ctypes.byref(c63), mc_no), (
                f"63c culled-static 0x104u {lbl_no} MUST be strictly rejected!"
            )

        # 63d: Accurate [ACNH/C1] + [ACNH/C1W] kwait / c1_wall telemetry (zero double-subtraction!) + ACNH_HOT acnh_read_tb32
        lib.acnh_c1_tel_test_reset()
        lib.mock_set_time_ns(2_000_000_000)
        # 10 frames: amc=5.0, mdl=6.0 (incl. 4.0ms kernel wait), rdr_excl=7.0, shd=3.0, ui=1.5, sub=0.5 -> sum=23.0 ms/f
        # Core-1 kernel wait recorded via acnh_c1_record_wait_ns: 40ms across 10f = 4.0 ms/f
        # c1_active_ms (passed as cpu_work_ms) = 22.4 ms/f -> c1_wall = 22.4 + 4.0 = 26.4 ms/f -> oth = 26.4 - 23.0 = 3.4 ms/f!
        lib.mock_c1_tel_record_phase(0, 50_000_000)
        lib.mock_c1_tel_record_phase(1, 60_000_000)
        lib.mock_c1_tel_record_nested_rdr_shd(40_000_000, 30_000_000, 30_000_000)
        lib.mock_c1_tel_record_phase(4, 15_000_000)
        lib.mock_c1_tel_record_phase(5,  5_000_000)
        lib.acnh_c1_record_wait_ns(40_000_000)
        lib.acnh_c1_tel_log_5s(1500, 10, 22.4, 1.5, 14.0)
        c1_63  = lib.acnh_c1_tel_test_last_log().decode("ascii")
        c1w_63 = lib.acnh_c1w_tel_test_last_log().decode("ascii")
        exp_c1_63 = (
            "[ACNH/C1] f=1500 amc=5.0 mdl=6.0 rdr=7.0 shd=3.0 ui=1.5 sub=0.5 oth=3.4 | "
            "smp amc_c0=0.0/0 amc_c2=0.0/0 rnd_c0=0.0/0 rnd_c2=0.0/0 shd_c2=0.0/0\n"
        )
        exp_c1w_63 = "[ACNH/C1W] f=1500 kwait=4.0 c1_wall=26.4 (act=22.4) | sum=23.0 oth=3.4 wait=1.5 rep=14.0\n"
        assert c1_63  == exp_c1_63,  f"63d [ACNH/C1] mismatch!\n  got:      {c1_63!r}\n  expected: {exp_c1_63!r}"
        assert c1w_63 == exp_c1w_63, f"63d [ACNH/C1W] mismatch!\n  got:      {c1w_63!r}\n  expected: {exp_c1w_63!r}"
        # Next 5s window with zero new kwait reports delta=0.0!
        lib.acnh_c1_tel_log_5s(1650, 10, 0.0, 0.0, 0.0)
        c1w_z = lib.acnh_c1w_tel_test_last_log().decode("ascii")
        assert c1w_z == "[ACNH/C1W] f=1650 kwait=0.0 c1_wall=0.0 (act=0.0) | sum=0.0 oth=0.0 wait=0.0 rep=0.0\n", f"63d zero-delta C1W mismatch: {c1w_z!r}"
        # Verify ACNH_HOT attribute is present on acnh_read_tb32() in acnh_perf_hooks.c!
        src_txt = SRC_C.read_text(encoding="utf-8")
        assert "ACNH_HOT __attribute__((noinline, noclone)) uint32_t acnh_read_tb32(void)" in src_txt, (
            "63d acnh_read_tb32() MUST be marked ACNH_HOT __attribute__((noinline, noclone))!"
        )
        print("[PASS] Test 63: Engineer E10 Pack (mcull Path-C active under 30Hz shadows + cad6 static, pcloth Hole A 15/10Hz non-unity w/o LOD2 + Hole B Player 7.5Hz stationary/15Hz wake, widened 0x104u t1_static_mc_fast, [ACNH/C1]+[ACNH/C1W] kwait telemetry + ACNH_HOT acnh_read_tb32)")

        print("\nALL 66 TEST SUITES PASSED 100%!")


if __name__ == "__main__":
    run_tests()
