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
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "cpu.h"
#include "acnh_perf_hooks.h"

typedef struct CallLog {
    uint64_t addr;
    uint64_t x0;
    uint64_t x1;
    uint64_t x8;
    uint64_t lr;
} CallLog;

static uint64_t g_mock_time_ns        = 1000000000ull;
static uint32_t g_orig_shadow_calls   = 0;
static uint32_t g_orig_shdcalc_calls  = 0;
static uint32_t g_orig_envmap_calls   = 0;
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
static uint32_t g_sub_vfn188_calls    = 0;
static uint32_t g_calc_mtx_calls      = 0;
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

void mock_reset(void) {
    g_mock_time_ns        = 1000000000ull;
    g_orig_shadow_calls   = 0;
    g_orig_shdcalc_calls  = 0;
    g_orig_envmap_calls   = 0;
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
    g_sub_vfn188_calls    = 0;
    g_calc_mtx_calls      = 0;
    g_pcloth_last_dt      = 0.0f;
    g_pcloth_nested_setup = 0ull;
    g_pcloth_nested_sim_x1 = 0ull;
    g_mock_mcull_ret      = 1ull;
    g_mock_wao_snap       = false;
    g_override_count      = 0;
    g_guest_call_count    = 0;
    g_frame_sim_step_ns   = 33333333ull;
}

void     mock_set_time_ns(uint64_t t)      { g_mock_time_ns = t; }
void     mock_advance_time_ns(uint64_t dt) { g_mock_time_ns += dt; }
void     mock_set_frame_step_ns(uint64_t dt) { g_frame_sim_step_ns = dt; }
void     mock_set_wao_snap(bool en)        { g_mock_wao_snap = en; }
void     mock_set_mcull_ret(uint64_t v)    { g_mock_mcull_ret = v; }
uint32_t mock_get_shadow_calls(void)       { return g_orig_shadow_calls; }
uint32_t mock_get_shdcalc_calls(void)      { return g_orig_shdcalc_calls; }
uint32_t mock_get_envmap_calls(void)       { return g_orig_envmap_calls; }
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
uint32_t mock_get_msync_calls(void)        { return g_orig_msync_calls; }
uint32_t mock_get_pcloth_calls(void)       { return g_orig_pcloth_calls; }
uint32_t mock_get_ssao_draw_calls(void)    { return g_orig_ssao_draw_calls; }
uint32_t mock_get_ssao_rel_calls(void)     { return g_orig_ssao_rel_calls; }
uint32_t mock_get_prefl_draw_calls(void)   { return g_orig_prefl_draw_calls; }
uint32_t mock_get_prefl_rel_calls(void)    { return g_orig_prefl_rel_calls; }
uint32_t mock_get_sub_vfn188_calls(void)   { return g_sub_vfn188_calls; }
uint32_t mock_get_calc_mtx_calls(void)     { return g_calc_mtx_calls; }
float    mock_get_pcloth_last_dt(void)     { return g_pcloth_last_dt; }
void     mock_set_pcloth_nested(uint64_t setup_va, uint64_t sim_x1) {
    g_pcloth_nested_setup  = setup_va;
    g_pcloth_nested_sim_x1 = sim_x1;
}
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
static void orig_envmap(Cpu *c) {
    g_orig_envmap_calls++;
    uint32_t mgr = (uint32_t)c->x[0];
    uint32_t cam = (uint32_t)c->x[3];
    if (cam) {
        memcpy(c->mem + mgr + 0x8c0u, c->mem + cam + 0x44u, 12u);
    }
    uint32_t n   = *(uint32_t *)(c->mem + mgr + 0xd80u);
    uint64_t arr = *(uint64_t *)(c->mem + mgr + 0xd88u);
    for (uint32_t i = 0; i < n && i < 8u; i++) {
        uint32_t p = (uint32_t)arr + i * 0x1b8u;
        if (*(uint64_t *)(c->mem + p + 0x160u) != 0ull) {
            uint8_t end_f = c->mem[p + 0x1b1u];
            c->mem[p + 0x1b0u] = end_f;
        }
    }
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
    // Mirror 0x01044d00: set dirty bit 0, write 3x4 matrix + scale
    c->mem[m32 + 0x280u] |= 1u;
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
    g_pcloth_last_dt = v_getf32(&c->v[0], 0);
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
static void orig_prefl_draw(Cpu *c){ (void)c; g_orig_prefl_draw_calls++; }
static void orig_prefl_rel(Cpu *c) { (void)c; g_orig_prefl_rel_calls++; }

GuestFn dispatch_lookup(uint64_t addr) {
    switch (addr) {
        case ACNH_PERF_VA_DEPTH_SHADOW_DRAW:  return orig_shadow;
        case ACNH_PERF_VA_DEPTH_SHADOW_CALC:  return orig_shdcalc;
        case ACNH_PERF_VA_DEPTH_SHADOW_CB:    return orig_shadow;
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
    if (addr == 0x01555550ull) {
        // Mock TransformComponent subclass vfn_188: write 48B Matrix34f into AAPCS64 indirect buffer x8!
        g_sub_vfn188_calls++;
        uint32_t xf32 = (uint32_t)c->x[0];
        uint32_t dst  = (uint32_t)c->x[8];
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

void mock_enable_legacy_sky_gate(void) {
    AcnhPerfConfig cfg;
    acnh_perf_get_config(&cfg);
    cfg.gate_sky_atmo = cfg.gate_water_wave = cfg.gate_weather_bb = true;
    cfg.gate_skydome = cfg.gate_sky_env_ctrl = cfg.gate_panorama_env = true;
    acnh_perf_set_config(&cfg);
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
        "-lm", "-o", str(so_path),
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
    ):
        getattr(lib, fn_name).argtypes = [ctypes.POINTER(Cpu)]
    lib.acnh_perf_is_shadow_skipped.restype = ctypes.c_bool
    lib.acnh_perf_is_worldao_skipped.restype = ctypes.c_bool
    lib.acnh_perf_update_live_camera.argtypes = [ctypes.c_float] * 18
    lib.acnh_perf_get_stats.argtypes = [ctypes.POINTER(AcnhPerfStats)]
    lib.acnh_perf_should_cull_small_prop.argtypes = [
        ctypes.c_void_p, ctypes.c_uint32, ctypes.c_float, ctypes.c_float, ctypes.c_float, ctypes.c_float
    ]
    lib.acnh_perf_should_cull_small_prop.restype = ctypes.c_bool
    lib.acnh_perf_should_cull_small_shadow.argtypes = [
        ctypes.c_void_p, ctypes.c_uint32, ctypes.c_float, ctypes.c_float, ctypes.c_float, ctypes.c_float
    ]
    lib.acnh_perf_should_cull_small_shadow.restype = ctypes.c_bool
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

        # ---- Test 1: Registration (no disabled 0x02b23970 / 0x02aee9e0 overrides!)
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.acnh_perf_register()
        n_ov = lib.mock_get_override_count()
        addrs = {lib.mock_get_override_addr(i) for i in range(n_ov)}
        expected = {
            0x02aa1200, 0x02aa1380, 0x02b205a0, 0x0311eda0, 0x0311ed90,
            0x02c70310, 0x017a0d00, 0x0179fb50,
            0x0174d230, 0x0178e580, 0x0159bc70, 0x015b98b0, 0x015ba4c0,
            0x01204b70, 0x01715bf0,
            0x01619560, 0x0166b970, 0x01573380, 0x0109be90,
            0x01044e20, 0x017371c0, 0x01777d40, 0x020410c0,
            0x01768dc0, 0x0311d710,
            0x02055e70, 0x01044d00, 0x02f5fb80,
            0x02b26ad0, 0x02b26ca0, 0x02b1eb10, 0x02b1eb80,
        }
        assert addrs == expected, f"Unexpected registered addresses: {sorted(hex(a) for a in addrs)}"
        assert 0x02b23970 not in addrs and 0x02aee9e0 not in addrs
        print("[PASS] Test 1: acnh_perf_register() registers all 32 verified addresses (no disabled CBs)")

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
        print("[PASS] Test 2: DepthShadow [casc+0x320], lockstep calc 0x02aa1380, 10/6 Hz cadence, cut refresh")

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

        # Heavy CPU (36 ms >= lo+7=32 ms) -> interval = 12 frames! 7 steps * 12 = 84 frames completes 6 faces + mips.
        mem[probes + 0x1b0] = 0
        mem[probes + 0x1b1] = 7
        for f in range(11, 96):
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
        assert st.envmap_skips >= 75, f"Expected heavy interval=12 skips >=75, got {st.envmap_skips}"
        print("[PASS] Test 3: EnvMap heavy interval=12, mipmap completion, camera-pos sync")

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

        # ---- Test 6: Wave 17 Tightened Small-prop, Grazing Trim & Behind-Camera Shadow Culling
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

        # Low pressure (< 0.35) must NOT cull small shadows!
        for f in range(1, 20):
            lib.acnh_perf_on_frame_end(f, 1100, 26_000_000)
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -90.0, 5.5)

        # Ramp CPU pressure to > 0.9
        for f in range(20, 60):
            lib.acnh_perf_on_frame_end(f, 1100, 40_000_000)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.pressure > 0.9

        # W23 default: enable_small_prop_cull is OFF by default so FldUnit grass tiles (spr=7.071)
        # and PlayerBody FSHPs (spr=0.36..5.83) are NEVER culled!
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -180.0, 7.071)
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -180.0, 5.827)
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -90.0, 5.5)

        # Opt-in small-prop cull regression check:
        lib.mock_enable_small_prop_cull(True)
        # NEVER cull trees/buildings/villagers (spr >= 7.5) in main, shadow, or behind-camera shadow!
        for r in (7.5, 8.0, 12.0, 30.0, 100.0):
            assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -250.0, r)
            assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -120.0, r)
            assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, 30.0, r)
        # NEVER cull near shadows (0 <= nz < 60.0)
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -55.0, 5.5)
        # DO cull flower/weed shadows at nz >= 60.0 (spr 5.0..7.4)!
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -65.0, 5.5)
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, -65.0, 7.2)
        # Behind-camera shadow blind spot fix: nz < -12.0 (cz > +12.0 since nz=-z) && spr < 6.5 -> CULLED!
        assert lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, 15.0, 5.5)
        # Behind camera but nz = -10.0 (>= -12.0) -> NOT culled; spr = 7.0 (>= 6.5) -> NOT culled!
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, 10.0, 5.5)
        assert not lib.acnh_perf_should_cull_small_shadow(mem_ptr, fr, 0.0, 0.0, 15.0, 7.0)
        # Tightened main prop_cull: min_dist=80.0, max_ang=0.048, far_tighten=0.30 (for spr < 6.5)
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -70.0, 2.0)
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -85.0, 3.5)   # 3.5/85=0.041 < 0.048*1.0
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -215.0, 6.2)  # > eff_far (300*0.70=210)
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 0.0, 0.0, -100.0, 6.8)
        # Frustum-edge grazing trim: side plane 0 (+0x104=1.0, +0x134=10.0) -> d0 = vx - 10.0 >= 0.25 * spr
        wrf32(mem, fr + 0x104, 1.0)
        wrf32(mem, fr + 0x134, 10.0)
        assert lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 12.0, 0.0, -77.0, 4.0)     # d0=2.0 >= 1.0, nz=77>=75
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 10.5, 0.0, -77.0, 4.0) # d0=0.5 < 1.0 -> keep!
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 12.0, 0.0, -77.0, 7.0) # spr>=6.5 -> keep!
        assert not lib.acnh_perf_should_cull_small_prop(mem_ptr, fr, 12.0, 0.0, -70.0, 4.0) # nz<75 -> keep!
        lib.acnh_perf_note_shadow_prop_culled()
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.shadow_prop_culled == 4
        print("[PASS] Test 6: Tightened prop_cull (80u/0.048/0.30/grazing trim) & behind-cam shadow cull (trees/villagers safe)")

        # ---- Test 7: WorldAoMap Lockstep Gate (cadence 8 moving / 24 static)
        lib.mock_reset()
        lib.acnh_perf_init()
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

        # Warmup (10 frames)
        for f in range(1, 11):
            wao_step(f, 900, 10.25, 100.0, 20.25)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.worldao_runs == 10 and st.worldao_skips == 0

        # Static cadence = 24 -> frames 11..33 skip (23 skips), frame 34 runs!
        for f in range(11, 34):
            cx, cz = wao_step(f, 900, 10.25, 100.0, 20.25)
            assert math.isclose(cx, 10.0) and math.isclose(cz, 20.0)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.worldao_runs == 10 and st.worldao_skips == 23
        wao_step(34, 900, 10.25, 100.0, 20.25)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.worldao_runs == 11 and st.worldao_skips == 23

        # Moving cadence = 8 -> frames 35..41 skip (7 skips, center frozen), frame 42 runs!
        for f in range(35, 42):
            cx, cz = wao_step(f, 900, 10.25 + float(f - 34) * 0.5, 100.0, 20.25)
            assert math.isclose(cx, 10.0) and math.isclose(cz, 20.0)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.worldao_runs == 11 and st.worldao_skips == 30
        cx, cz = wao_step(42, 900, 14.25, 100.0, 20.25)
        assert math.isclose(cx, 14.0) and math.isclose(cz, 20.0)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.worldao_runs == 12

        # Teleport cut (dist >= 15.0) refreshes immediately!
        cx, cz = wao_step(43, 900, 40.0, 100.0, 20.25)
        assert math.isclose(cx, 40.0) and math.isclose(cz, 20.0)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.worldao_runs == 13 and st.worldao_cuts == 1

        # P0 Regression Test (Wave 18): WorldAoMap x SkyEnv Lockstep Leak!
        # Right after drawImpl ran on f=43, simulate SkyEnv skipping setCenter for 4 frames (44..47)
        # followed by normal static frames 48..66 (total 23 static frames after f=43), then f=67 runs!
        # drawImpl MUST skip ALL 4 frames where setCenter was not called (only 1 run per 24 static frames, NOT 5 in a row!).
        runs_before_p0 = st.worldao_runs
        skips_before_p0 = st.worldao_skips
        for f in range(44, 48):
            lib.acnh_perf_on_frame_end(f, 900, 35_000_000)
            # Note: SkyEnv skipped -> setCenter is NOT called this frame!
            c.x[0] = wao_obj
            lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.worldao_runs == runs_before_p0, (
            f"P0 Lockstep Leak! drawImpl ran {st.worldao_runs - runs_before_p0} times while SkyEnv skipped setCenter!"
        )
        assert st.worldao_skips == skips_before_p0 + 4, (
            f"Expected 4 skips while SkyEnv skipped setCenter, got {st.worldao_skips - skips_before_p0}"
        )
        # Remaining static frames 48..66 also skip (19 more skips), and frame 67 runs (1 run per 24 static frames)!
        for f in range(48, 67):
            wao_step(f, 900, 40.0, 100.0, 20.25)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.worldao_runs == runs_before_p0 and st.worldao_skips == skips_before_p0 + 23
        wao_step(67, 900, 40.0, 100.0, 20.25)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.worldao_runs == runs_before_p0 + 1
        print("[PASS] Test 7: WorldAoMap 8/24 lockstep gate + Wave 18 P0 SkyEnv lockstep leak fix (1 run / 24 static frames)")

        # ---- Test 8: Phase 2 Environment, Spawner & Water Hooks
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.mock_enable_legacy_sky_gate()  # explicit opt-in; defaults stay full-rate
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

        # 8b. SkyAtmo (0x0178e580): caches RGB + 1.0f for 10f when |ddir| < 1e-4, instant refresh on jump
        sky_obj = 0x34000
        for f in range(37, 48):  # f=37 runs, f=38..46 skip (9), f=47 runs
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
        assert st.sky_atmo_runs == 2 and st.sky_atmo_skips == 9
        # Direction jump triggers instant refresh!
        lib.acnh_perf_on_frame_end(48, 700, 35_000_000)
        c.x[0] = sky_obj
        set_vf32(c, 0, 0.9)
        set_vf32(c, 1, 0.1)
        set_vf32(c, 2, 0.2)
        lib.acnh_perf_gate_sky_atmo(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.sky_atmo_runs == 3 and math.isclose(get_vf32(c, 0), 0.9 * 0.25 + 0.5, rel_tol=1e-5)

        # 8c. Fish/Insect Spawn Scanners (0x0159bc70, 0x015b98b0, 0x015ba4c0) -> 6 Hz (1 of 5 frames)
        out_id_va = 0x35000
        for f in range(50, 60):  # 10 frames: f=50,55 run (2*3=6 runs); 8 frames skip (8*3=24 skips)
            lib.acnh_perf_on_frame_end(f, 700, 35_000_000)
            c.x[0] = 0x36000
            lib.acnh_perf_gate_spawn_check(ctypes.byref(c))
            expected_ret = 1 if (f % 5 == 0) else 0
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
        assert st.spawner_runs == 6 and st.spawner_skips == 24

        # 8d. WeatherMgr::calcWind (0x01204b70): 6 Hz (skip 4 of 5) even with non-zero wind (0.0..7.0),
        #     instant refresh when |wind - last_wind| >= 0.25 or hour/date changes!
        wthr_obj = 0x40000
        wr32(mem, wthr_obj + 0x651d8, 0x20260501)
        mem[wthr_obj + 0x651dc] = 14
        wrf32(mem, wthr_obj + 0x653cc, 3.5)   # non-zero wind strength (NOT rain!)
        wrf32(mem, wthr_obj + 0x653d0, 2.0)
        for f in range(60, 71):  # f=60 runs, 61..64 skip (4), 65 runs, 66..69 skip (4), 70 runs -> 3 runs, 8 skips
            lib.acnh_perf_on_frame_end(f, 700, 35_000_000)
            c.x[0] = wthr_obj
            lib.acnh_perf_gate_weather_clear(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.weather_runs == 3 and st.weather_skips == 8, f"Weather 6 Hz mismatch: {st.weather_runs}/{st.weather_skips}"
        # Small wind drift (3.5 -> 3.65, delta=0.15 < 0.25) on f=71 STILL skips!
        wrf32(mem, wthr_obj + 0x653cc, 3.65)
        lib.acnh_perf_on_frame_end(71, 700, 35_000_000)
        c.x[0] = wthr_obj
        lib.acnh_perf_gate_weather_clear(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.weather_runs == 3 and st.weather_skips == 9
        # Gust (3.5 -> 3.80, delta=0.30 >= 0.25) triggers instant refresh on f=72!
        wrf32(mem, wthr_obj + 0x653cc, 3.80)
        lib.acnh_perf_on_frame_end(72, 700, 35_000_000)
        c.x[0] = wthr_obj
        lib.acnh_perf_gate_weather_clear(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.weather_runs == 4 and st.weather_skips == 9
        # Hour change triggers instant refresh on f=73!
        mem[wthr_obj + 0x651dc] = 15
        lib.acnh_perf_on_frame_end(73, 700, 35_000_000)
        c.x[0] = wthr_obj
        lib.acnh_perf_gate_weather_clear(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.weather_runs == 5 and st.weather_skips == 9

        # 8e. WaterModelMgr Wave Mesh (0x01715bf0): 15 Hz alternating frames, returns w0=1!
        water_obj = 0x38000
        for f in range(75, 85):  # 10 frames: f=75,77,79,81,83 run (5); f=76,78,80,82,84 skip (5)
            lib.acnh_perf_on_frame_end(f, 700, 35_000_000)
            c.x[0] = water_obj
            lib.acnh_perf_gate_water_wave(ctypes.byref(c))
            assert c.x[0] == 1, "WaterModelMgr wave mesh must return w0=1!"
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.water_wave_runs == 5 and st.water_wave_skips == 5

        # 8f. Wave 16 Phase-2 Gates (under draws>=300 && warmup==0 && pres>=0.35):
        #     - 0x01619560 PutItemMgr::updatePriorityInfoListParralel_ (15 Hz)
        #     - 0x0166b970 mProcGrass / RiverFlow (15 Hz)
        #     - 0x01573380 FieldOutsideObject (15 Hz per-x0 checkerboard)
        #     - 0x0109be90 Weather/Wind blackboard sync (10 Hz = 1 of 3)
        put_obj = 0x39000
        grs_obj = 0x3a000
        out_a   = 0x3b000  # (>>6) & 1 == 0
        out_b   = 0x3b040  # (>>6) & 1 == 1
        for f in range(86, 98):  # 12 frames
            lib.acnh_perf_on_frame_end(f, 700, 35_000_000)
            c.x[0] = put_obj
            lib.acnh_perf_gate_putitem_priority(ctypes.byref(c))
            c.x[0] = grs_obj
            lib.acnh_perf_gate_proc_grass(ctypes.byref(c))
            c.x[0] = out_a
            lib.acnh_perf_gate_field_outside(ctypes.byref(c))
            c.x[0] = out_b
            lib.acnh_perf_gate_field_outside(ctypes.byref(c))
            c.x[0] = 0
            lib.acnh_perf_gate_weather_bb(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.putitem_runs == 6 and st.putitem_skips == 6, f"PutItem 15 Hz mismatch: {st.putitem_runs}/{st.putitem_skips}"
        assert st.procgrass_runs == 12 and st.procgrass_skips == 0, f"W22: FieldUnitModelMgr::calc (0x0166b970) must NEVER be gated: {st.procgrass_runs}/{st.procgrass_skips}"
        assert st.outside_runs == 12 and st.outside_skips == 12, f"FieldOutside 15 Hz mismatch: {st.outside_runs}/{st.outside_skips}"
        assert st.wthr_bb_runs == 4 and st.wthr_bb_skips == 8, f"WeatherBB 10 Hz mismatch: {st.wthr_bb_runs}/{st.wthr_bb_skips}"
        assert lib.mock_get_putitem_calls() == 6 and lib.mock_get_grass_calls() == 12
        assert lib.mock_get_outside_calls() == 12 and lib.mock_get_wthr_bb_calls() == 4
        # Below draws=300 threshold: all 4 Wave 16 Phase-2 gates MUST run unthrottled!
        lib.acnh_perf_on_frame_end(99, 200, 35_000_000)
        c.x[0] = put_obj; lib.acnh_perf_gate_putitem_priority(ctypes.byref(c))
        c.x[0] = grs_obj; lib.acnh_perf_gate_proc_grass(ctypes.byref(c))
        c.x[0] = out_a;   lib.acnh_perf_gate_field_outside(ctypes.byref(c))
        c.x[0] = 0;       lib.acnh_perf_gate_weather_bb(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.putitem_runs == 7 and st.procgrass_runs == 13 and st.outside_runs == 13 and st.wthr_bb_runs == 5
        # 8g. Wave 17 Env/Audio Decimation Gates (0x017371c0 SkyDome, 0x01777d40 SkyEnv, 0x020410c0 SoundAtten):
        #     - 0x017371c0: w1 != 0 ALWAYS runs; w1 == 0 first-seen runs, then 6 Hz (cur_frame % 5 == 0)
        skyd_obj = 0x3c000
        for f in range(101, 111):  # 10 frames: f=101 first-seen runs; f=105,110 run -> 3 runs, 7 skips for w1==0
            lib.acnh_perf_on_frame_end(f, 700, 35_000_000)
            c.x[0] = skyd_obj; c.x[1] = 0
            lib.acnh_perf_gate_skydome(ctypes.byref(c))
            c.x[0] = skyd_obj; c.x[1] = 1  # w1 != 0 ALWAYS runs!
            lib.acnh_perf_gate_skydome(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.skydome_runs == 13 and st.skydome_skips == 7, f"SkyDome mismatch: {st.skydome_runs}/{st.skydome_skips}"

        #     - 0x01777d40: 10 Hz moving (cadence 3) / 6 Hz static (cadence 5), instant refresh on clock minute & WorldAoMap due!
        clock_got_va = 0x0f000
        clock_ptr_va = 0x0f100
        clock_mgr_va = 0x50000
        wr64(mem, clock_got_va, clock_ptr_va)
        wr64(mem, clock_ptr_va, clock_mgr_va)
        # Packed DateTime: hour=14, min=30, sec=10
        wr64(mem, clock_mgr_va + 0x4060, (10 << 48) | (30 << 40) | (14 << 32) | 0x20260501)
        senv_obj = 0x3d000
        # Live camera moving (dx=0.5/frame -> 10 Hz cadence 3)
        lib.acnh_perf_on_frame_end(120, 700, 35_000_000)
        lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,0)
        c.x[0] = senv_obj
        lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c))  # first-seen run on f=120
        for f in range(121, 127):  # 6 frames moving: 121,122 skip, 123 run, 124,125 skip, 126 run -> +2 runs, +4 skips
            lib.acnh_perf_on_frame_end(f, 700, 35_000_000)
            lib.acnh_perf_update_live_camera(float(f - 120) * 0.5, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,0)
            c.x[0] = senv_obj
            lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.sky_env_runs == 3 and st.sky_env_skips == 4, f"SkyEnv moving 10Hz mismatch: {st.sky_env_runs}/{st.sky_env_skips}"
        # Static camera (move_dist = 0.0 < 0.05 -> 6 Hz cadence 5): f=127..130 skip (4), f=131 runs!
        for f in range(127, 132):
            lib.acnh_perf_on_frame_end(f, 700, 35_000_000)
            lib.acnh_perf_update_live_camera(3.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,0)
            c.x[0] = senv_obj
            lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.sky_env_runs == 4 and st.sky_env_skips == 8, f"SkyEnv static 6Hz mismatch: {st.sky_env_runs}/{st.sky_env_skips}"
        # Clock-minute change on would-be-skipped f=132 forces immediate run!
        wr64(mem, clock_mgr_va + 0x4060, (0 << 48) | (31 << 40) | (14 << 32) | 0x20260501)
        lib.acnh_perf_on_frame_end(132, 700, 35_000_000)
        lib.acnh_perf_update_live_camera(3.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,0)
        c.x[0] = senv_obj
        lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.sky_env_runs == 5 and st.sky_env_skips == 8
        # WorldAoMap refresh frame on would-be-skipped f=133 forces immediate run!
        wao_obj2 = 0x28000
        pos_va2  = 0x29000
        wrf32(mem, pos_va2 + 0, 50.0); wrf32(mem, pos_va2 + 4, 0.0); wrf32(mem, pos_va2 + 8, 50.0)
        lib.acnh_perf_on_frame_end(133, 700, 35_000_000)
        lib.acnh_perf_update_live_camera(3.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,0)
        c.x[0] = wao_obj2; c.x[1] = pos_va2
        lib.hle_perf_worldao_set_center(ctypes.byref(c))
        c.x[0] = wao_obj2
        lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        c.x[0] = senv_obj
        lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.sky_env_runs == 6 and st.sky_env_skips == 8
        # Clean up clock GOT pointer so subsequent tests don't depend on it
        wr64(mem, clock_got_va, 0)

        #     - 0x020410c0: 3D Sound Emitter attenuation (15 Hz checkerboard, first-seen runs!)
        snd_a = 0x3e000  # (>>6) & 1 == 0
        snd_b = 0x3e040  # (>>6) & 1 == 1
        # First-seen f=140 (even): snd_a runs (parity 0), snd_b ALSO runs because first-seen!
        lib.acnh_perf_on_frame_end(140, 700, 35_000_000)
        c.x[0] = snd_a; lib.acnh_perf_gate_sound_atten(ctypes.byref(c))
        c.x[0] = snd_b; lib.acnh_perf_gate_sound_atten(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.sound_atten_runs == 2 and st.sound_atten_skips == 0
        # Next 10 frames (141..150): each runs 5 and skips 5 -> +10 runs, +10 skips
        for f in range(141, 151):
            lib.acnh_perf_on_frame_end(f, 700, 35_000_000)
            c.x[0] = snd_a; lib.acnh_perf_gate_sound_atten(ctypes.byref(c))
            c.x[0] = snd_b; lib.acnh_perf_gate_sound_atten(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.sound_atten_runs == 12 and st.sound_atten_skips == 10
        assert lib.mock_get_sound_calls() == 12
        print("[PASS] Test 8: Phase 2 + Wave 17 SkyDome (6Hz w1==0), SkyEnv (10/6Hz + clock), SoundAtten (15Hz checkerboard)")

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

        # Below dense threshold (draws=350 < 400): ALL Phase 3 staggers MUST be OFF!
        for f in range(1, 25):
            lib.acnh_perf_on_frame_end(f, 350, 38_000_000)
        set_live_center(0.0, 0.0, 0.0)
        setup_actor(0x30040, 0x31000, 0x32000, pid=9, px=200.0, pz=0.0)
        assert not lib.acnh_perf_should_stagger_foliage(0x10040)
        assert not lib.acnh_perf_should_stagger_distant_skel(0x20040)
        assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, 0x30040, 0)

        # Dense Island (draws=600 >= 400, pres >= 0.45, warmup == 0)
        lib.acnh_perf_on_frame_end(25, 600, 38_000_000)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.pressure >= 0.45

        # 9a. Foliage wind stagger: exact 50/50 checkerboard across even/odd frames & instances
        fol_a = 0x10000  # (>>6) & 1 == 0
        fol_b = 0x10040  # (>>6) & 1 == 1
        skips_a = sum(1 for f in range(26, 36) if (lib.acnh_perf_on_frame_end(f, 600, 38_000_000) or True) and lib.acnh_perf_should_stagger_foliage(fol_a))
        skips_b = sum(1 for f in range(36, 46) if (lib.acnh_perf_on_frame_end(f, 600, 38_000_000) or True) and lib.acnh_perf_should_stagger_foliage(fol_b))
        assert skips_a == 5 and skips_b == 5, f"Foliage 50/50 checkerboard mismatch: {skips_a}/{skips_b}"

        # 9b. Distant stationary SkeletonObj stagger: first-seen frame 0 MUST run (return False)!
        skel_obj = 0x20040  # (>>6) & 1 == 1 -> on even frame 46, XOR = 1 (would skip if not first-seen!)
        lib.acnh_perf_on_frame_end(46, 600, 38_000_000)
        assert not lib.acnh_perf_should_stagger_distant_skel(skel_obj), "First-seen SkeletonObj MUST run frame 0!"
        assert lib.acnh_perf_should_stagger_distant_skel(skel_obj)
        lib.acnh_perf_on_frame_end(47, 600, 38_000_000)
        assert not lib.acnh_perf_should_stagger_distant_skel(skel_obj)

        # 9c. Bulletproof ActorProfileId Whitelist Stagger (ENABLED BY DEFAULT!):
        # Reset scene -> has_live_center cleared -> MUST NOT skip until live center is captured!
        lib.acnh_perf_notify_scene_change()
        for f in range(100, 125):
            lib.acnh_perf_on_frame_end(f, 600, 38_000_000)
        actor_mid = 0x30040  # (>>6) = 0xC01 (odd)
        actor_far = 0x30400  # (>>6) = 0xC10 (0xC10 % 3 == 0)
        xf_mid    = 0x31000
        xf_far    = 0x31400
        mc_ok     = 0x32000
        setup_actor(actor_mid, xf_mid, mc_ok, pid=9, px=90.0, pz=0.0)   # dist=90 (70..115 -> 15 Hz)
        setup_actor(actor_far, xf_far, mc_ok, pid=9, px=130.0, pz=0.0)  # dist=130 (>=115 -> 10 Hz)
        assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 0), "Must NOT skip without live center!"

        # Capture live center at (0,0,0) and establish WorldAoMap drawn state so next call skips WorldAoMap!
        set_live_center(0.0, 0.0, 0.0)
        c.x[0] = wao_obj
        lib.hle_perf_worldao_draw_impl(ctypes.byref(c))

        # 8-Frame First-Seen Warmup: frames 125..132 (age 0..7) MUST NEVER skip!
        for f in range(125, 133):
            lib.acnh_perf_on_frame_end(f, 600, 38_000_000)
            assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 0), f"Warmup violated on f={f}"
            assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_far, 0), f"Warmup violated on f={f}"

        # After 8 frames (f=133..144 = 12 frames):
        #   - actor_mid (dist=90 -> 15 Hz): skips exactly 6 of 12 frames
        #   - actor_far (dist=130 -> 10 Hz): skips exactly 8 of 12 frames
        mid_skips = 0
        far_skips = 0
        for f in range(133, 145):
            lib.acnh_perf_on_frame_end(f, 600, 38_000_000)
            if lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 0):
                mid_skips += 1
            if lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_far, 0):
                far_skips += 1
            # Phase 1 MUST NEVER be skipped!
            assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 1), "Phase 1 MUST NEVER skip!"
            assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_far, 1), "Phase 1 MUST NEVER skip!"
        assert mid_skips == 6, f"Expected 15 Hz (6/12 skips) for 70..115u, got {mid_skips}"
        assert far_skips == 8, f"Expected 10 Hz (8/12 skips) for >=115u, got {far_skips}"

        # Unconditional Live Center Update on Skipped WorldAoMap Frame:
        # Refresh WorldAoMap cleanly on f=148 (elapsed = 148-124 = 24 >= static cadence 24)
        lib.acnh_perf_on_frame_end(148, 600, 38_000_000)
        set_live_center(0.0, 0.0, 0.0)
        c.x[0] = wao_obj
        lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        # On f=149 (elapsed=1 < 8), WorldAoMap setCenter skips orig, yet live_center MUST update!
        lib.acnh_perf_on_frame_end(149, 600, 38_000_000)
        wao_calls_before = lib.mock_get_wao_set_calls()
        # Move within cut_dist (<15u): move player from 0 to 10, place actor at (75, 0) so old dist=75>=70, new dist=65<70!
        wrf32(mem, xf_mid + 0x278, 75.0)
        set_live_center(10.0, 0.0, 0.0)
        assert lib.mock_get_wao_set_calls() == wao_calls_before, "Expected WorldAoMap setCenter to skip on f=149"
        # Because live_center updated unconditionally to x=10.0, dist = |75 - 10| = 65.0 < 70.0 -> MUST NOT skip!
        for f in (149, 150):
            lib.acnh_perf_on_frame_end(f, 600, 38_000_000)
            assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 0), "Live center not updated on skipped WorldAoMap frame!"
        # Restore live center to (0,0,0) and actor_mid to (90,0) on a guaranteed skip frame!
        wrf32(mem, xf_mid + 0x278, 90.0)
        set_live_center(0.0, 0.0, 0.0)
        # Find a frame where actor_mid (>>6 == 0xC01, odd) skips: even frame 152!
        lib.acnh_perf_on_frame_end(152, 600, 38_000_000)
        assert lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 0)

        # Exhaustive ActorProfileId (0..157 + 158 + 255) Whitelist Verification!
        # Wave 17 CRITICAL FIX: Phase 3 MUST NEVER SKIP for ANY ActorProfileId (fixes Campfire/Bulletin Board)!
        tier_a = {
            9, 18, 37, 43, 48, 49, 64, 65, 66, 67, 68, 69, 70, 73, 74, 75, 76,
            92, 93, 94, 95, 131, 132, 144, 145, 146, 147, 148, 149, 150, 151, 152,
        }
        tier_b = {24, 33, 84, 134, 135, 136, 137, 139, 140}
        assert len(tier_a) == 32 and len(tier_b) == 9 and (tier_a & tier_b) == set()
        for pid in list(range(158)) + [158, 255]:
            wr32(mem, actor_mid + 0x15c, pid)
            s0 = lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 0)
            s1 = lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 1)
            s2 = lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 2)
            s3 = lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 3)
            assert not s1, f"Phase 1 skipped for pid={pid}!"
            assert not s3, f"Wave 17 violation: Phase 3 MUST NEVER skip (pid={pid})!"
            if (pid in tier_a) or (pid in tier_b):
                assert s0 and s2, f"Whitelisted pid={pid} should skip P0/P2 (got {s0}/{s2})"
            else:
                assert (not s0) and (not s2), f"Protected pid={pid} MUST NEVER skip! (got {s0}/{s2})"

        # Lifecycle & Death Shield Verification (with Tier-A pid=9)
        wr32(mem, actor_mid + 0x15c, 9)
        assert lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 0)
        # mState != 1
        wr32(mem, actor_mid + 0x150, 0)
        assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 0)
        wr32(mem, actor_mid + 0x150, 2)
        assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 0)
        wr32(mem, actor_mid + 0x150, 1)
        # Dying/init/pending-clear bits in 0x3882
        for bit in (0x0002, 0x0080, 0x0800, 0x1000, 0x2000):
            wr32(mem, actor_mid + 0x248, bit)
            assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 0), f"Flag 0x{bit:x} not shielded!"
        wr32(mem, actor_mid + 0x248, 0)
        # mNeedPostPhase1 != 0
        mem[actor_mid + 0x260] = 1
        assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 0)
        mem[actor_mid + 0x260] = 0

        # Fallback Distance Shield (< 70.0u -> NEVER skip; xf == 0 -> NEVER skip)
        wrf32(mem, xf_mid + 0x278, 69.9)
        assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 0)
        wrf32(mem, xf_mid + 0x278, 90.0)
        wr64(mem, actor_mid + 0x68, 0)
        assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, actor_mid, 0)
        wr64(mem, actor_mid + 0x68, xf_mid)

        # 9d. True Live 3D Camera Frustum + Distance Actor Phase Stagger (P0/P2 ONLY, NEVER P3!)
        # Camera at eye=(0, 0, 50), at=(0, 0, 0), view_row0=(1,0,0,0) -> vx = x, view_row2=(0,0,1,-50) -> nz = 50 - z.
        # On-screen forward actors sit along -Z (vx=0, nz=50-z). Side-frustum: |vx| > 0.85*nz + 18. Behind-cam: nz < -10.
        lib.acnh_perf_on_frame_end(160, 600, 38_000_000)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        a_fg    = 0x33040; xf_fg    = 0x34000
        a_back  = 0x33080; xf_back  = 0x34400
        a_z3a   = 0x330c0; xf_z3a   = 0x34800
        a_z3b   = 0x33100; xf_z3b   = 0x34c00
        a_gap   = 0x33140; xf_gap   = 0x35000
        a_side  = 0x33180; xf_side  = 0x35400  # Wave 21: unshielded non-whitelist pid=14 side-frustum -> 6 Hz!
        a_unon  = 0x331c0; xf_unon  = 0x35800  # Wave 21: unshielded non-whitelist pid=14 on-screen -> 30 Hz!
        a_shld  = 0x33200; xf_shld  = 0x35c00  # Shielded pid=1 (Player) behind-cam -> NEVER skip!
        a_mov45 = 0x33240; xf_mov45 = 0x36000  # Moving Tier-A at 45u (<50u) -> stays 30 Hz!
        # Two actors intentionally colliding on the exact same 2-way actor_age set!
        # set(a) = ((a >> 6) ^ (a >> 16)) & 1023 -> 0x45400 and 0x55440 hash to the exact same set!
        a_col1 = 0x45400; xf_col1 = 0x45800
        a_col2 = 0x55440; xf_col2 = 0x55800
        assert (((a_col1 >> 6) ^ (a_col1 >> 16)) & 1023) == (((a_col2 >> 6) ^ (a_col2 >> 16)) & 1023)
        setup_actor(a_fg,    xf_fg,    mc_ok, pid=9,  px=28.0,  pz=0.0)     # Zone 1: stationary Tier-A <32u -> 30 Hz
        setup_actor(a_back,  xf_back,  mc_ok, pid=14, px=0.0,   pz=70.0)    # Wave 21: unshielded pid=14 behind-cam nz=-20<-10 -> 6 Hz
        setup_actor(a_z3a,   xf_z3a,   mc_ok, pid=9,  px=0.0,   pz=-80.0)   # Zone 3a: on-screen dist=80 in [32,110), vx=0, nz=130 -> 15 Hz
        setup_actor(a_z3b,   xf_z3b,   mc_ok, pid=9,  px=0.0,   pz=-120.0)  # Zone 3b: on-screen dist=120 >= 110, vx=0, nz=170 -> 10 Hz
        setup_actor(a_gap,   xf_gap,   mc_ok, pid=9,  px=36.0,  pz=0.0)     # Wave 21: stationary Tier-A 36u >= 32u (on-screen vx=36<=60.5) -> 15 Hz!
        setup_actor(a_side,  xf_side,  mc_ok, pid=14, px=80.0,  pz=0.0)     # Wave 21: unshielded pid=14 side-frustum |vx|=80 > 0.85*50+18=60.5 -> 6 Hz!
        setup_actor(a_unon,  xf_unon,  mc_ok, pid=14, px=0.0,   pz=-80.0)   # Unshielded non-whitelist on-screen -> 30 Hz!
        setup_actor(a_shld,  xf_shld,  mc_ok, pid=1,  px=0.0,   pz=70.0)    # Shielded Player behind-cam -> NEVER skip!
        setup_actor(a_mov45, xf_mov45, mc_ok, pid=9,  px=45.0,  pz=0.0, vel=1.0) # Moving Tier-A 45u (<50u) -> 30 Hz!
        setup_actor(a_col1,  xf_col1,  mc_ok, pid=9,  px=0.0,   pz=-80.0)
        setup_actor(a_col2,  xf_col2,  mc_ok, pid=9,  px=0.0,   pz=-80.0)
        all_9d = (a_fg, a_back, a_z3a, a_z3b, a_gap, a_side, a_unon, a_shld, a_mov45, a_col1, a_col2)
        # 8-frame warmup for these actors (f=161..168)
        for f in range(161, 169):
            lib.acnh_perf_on_frame_end(f, 600, 38_000_000)
            for a in all_9d:
                assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, a, 0)
        # Measure over 30 frames (LCM of 2, 3, 5 = 30!)
        c_fg = c_back = c_z3a = c_z3b = c_gap = c_side = c_unon = c_shld = c_mov45 = c_col1 = c_col2 = 0
        for f in range(169, 199):
            lib.acnh_perf_on_frame_end(f, 600, 38_000_000)
            if lib.acnh_perf_should_skip_actor_phase(mem_ptr, a_fg, 0):    c_fg += 1
            if lib.acnh_perf_should_skip_actor_phase(mem_ptr, a_back, 0):  c_back += 1
            if lib.acnh_perf_should_skip_actor_phase(mem_ptr, a_z3a, 0):   c_z3a += 1
            if lib.acnh_perf_should_skip_actor_phase(mem_ptr, a_z3b, 0):   c_z3b += 1
            if lib.acnh_perf_should_skip_actor_phase(mem_ptr, a_gap, 0):   c_gap += 1
            if lib.acnh_perf_should_skip_actor_phase(mem_ptr, a_side, 0):  c_side += 1
            if lib.acnh_perf_should_skip_actor_phase(mem_ptr, a_unon, 0):  c_unon += 1
            if lib.acnh_perf_should_skip_actor_phase(mem_ptr, a_shld, 0):  c_shld += 1
            if lib.acnh_perf_should_skip_actor_phase(mem_ptr, a_mov45, 0): c_mov45 += 1
            if lib.acnh_perf_should_skip_actor_phase(mem_ptr, a_col1, 0):  c_col1 += 1
            if lib.acnh_perf_should_skip_actor_phase(mem_ptr, a_col2, 0):  c_col2 += 1
            assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, a_back, 3), "Phase 3 MUST NEVER skip!"
            assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, a_side, 3), "Phase 3 MUST NEVER skip!"
        assert c_fg == 0,    f"Zone 1 foreground (<32u) must be 30 Hz (0 skips), got {c_fg}"
        assert c_back == 24, f"Wave 21 unshielded behind-cam must be 6 Hz (24/30 skips), got {c_back}"
        assert c_side == 24, f"Wave 21 unshielded side-frustum must be 6 Hz (24/30 skips), got {c_side}"
        assert c_unon == 0,  f"Unshielded non-whitelist on-screen must be 30 Hz (0 skips), got {c_unon}"
        assert c_shld == 0,  f"Shielded Player behind-cam must NEVER skip, got {c_shld}"
        assert c_mov45 == 0, f"Moving Tier-A <50u must be 30 Hz (0 skips), got {c_mov45}"
        assert c_z3a == 15,  f"Zone 3a 32..110u on-screen must be 15 Hz (15/30 skips), got {c_z3a}"
        assert c_z3b == 20,  f"Zone 3b >=110u on-screen must be 10 Hz (20/30 skips), got {c_z3b}"
        assert c_gap == 15,  f"Wave 21 stationary Tier-A 36u (>=32u) must be 15 Hz (15/30 skips), got {c_gap}"
        assert c_col1 == 15 and c_col2 == 15, f"2-way actor_age collision thrashing! got {c_col1}/{c_col2}"

        # Camera cut (move > 5.0u) sets cam_cut_cooldown=2 -> 2 unthrottled frames, then resumes!
        lib.acnh_perf_on_frame_end(200, 600, 38_000_000)
        lib.acnh_perf_update_live_camera(0.0, 0.0, 58.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-58.0)  # move=8 > 5
        assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, a_z3b, 0)  # cooldown=2
        lib.acnh_perf_on_frame_end(201, 600, 38_000_000)
        assert not lib.acnh_perf_should_skip_actor_phase(mem_ptr, a_z3b, 0)  # cooldown=1
        # On f=202..204, cooldown==0 -> resumes skipping!
        resumed = sum(
            1 for f in (202, 203, 204)
            if (lib.acnh_perf_on_frame_end(f, 600, 38_000_000) or True)
            and lib.acnh_perf_should_skip_actor_phase(mem_ptr, a_z3b, 0)
        )
        assert resumed == 2, f"Expected 10 Hz (2/3 skips) after cam_cut_cooldown expires, got {resumed}"

        print("[PASS] Test 9: Phase 3 visual fix (NEVER skip P3!), Live 3D Camera 3-zone stagger, cam_cut_cooldown")

        # ---- Test 10: Zero-Glitch Phase-3 Sub-Hook 0x01044e20 (ModelComponent::calcCullingAndVisibility)
        # W25: Enabled BY DEFAULT for stationary ALREADY-ON-SCREEN (prev_vis==1 && main_vis==1 && nz>0 &&
        # cam_move_dist<1.5) models ONLY; prev_vis==0 and shadow-only (main_vis==0) NEVER skip!
        lib.mock_reset()
        lib.acnh_perf_init()
        c = make_cpu()
        for f in range(1, 25):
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
        setup_mc(mc_vis,  act_v, xf_v, 70.0, 0.0, 0.0,  prev_vis=1, main_vis=1)  # on-screen: 15 Hz walking / 10 Hz static, returns x0=1!
        setup_mc(mc_cul,  act_c, xf_c, 0.0,  0.0, 80.0, prev_vis=0, main_vis=0)  # off-screen prev_vis=0: NEVER skips (preserves shadow casters!)
        setup_mc(mc_near, act_n, xf_n, 10.0, 0.0, 0.0,  prev_vis=1, main_vis=1)  # foreground on-screen: 15 Hz walking / 10 Hz static, returns x0=1!
        setup_mc(mc_shdo, act_s, xf_s, 10.0, 0.0, 0.0,  prev_vis=1, main_vis=0)  # shadow-only (main_vis=0): NEVER skips (zero edge pop-in!)

        # 8-frame warmup (f=25..32): MUST NEVER skip (testing W25 default gate_model_cull=true)!
        lib.mock_set_mcull_ret(1)
        for f in range(25, 33):
            lib.acnh_perf_on_frame_end(f, 700, 38_000_000)
            for m_va in (mc_vis, mc_cul, mc_near, mc_shdo):
                c.x[0] = m_va
                lib.acnh_perf_gate_model_cull(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.model_cull_runs == 32 and st.model_cull_skips == 0, f"mc_age warmup violated: {st.model_cull_runs}/{st.model_cull_skips}"

        # Moving camera smoothly (0.5u/f < 1.5):
        #   - mc_vis  (prev_vis=1, main_vis=1): 15 Hz (6 skips / 12 frames), ALWAYS returns x0=1!
        #   - mc_near (prev_vis=1, main_vis=1): 15 Hz (6 skips / 12 frames), ALWAYS returns x0=1!
        #   - mc_cul  (prev_vis=0): 30 Hz (0 skips / 12 frames) — NEVER skips off-screen shadow casters!
        #   - mc_shdo (prev_vis=1, main_vis=0): 30 Hz (0 skips / 12 frames) — NEVER skips shadow-only casters!
        vis_skips = cul_skips = near_skips = shdo_skips = 0
        for f in range(33, 45):
            lib.acnh_perf_on_frame_end(f, 700, 38_000_000)
            lib.acnh_perf_update_live_camera(float(f - 32) * 0.5, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            lib.mock_set_mcull_ret(0x55)  # sentinel for orig() call
            c.x[0] = mc_vis
            lib.acnh_perf_gate_model_cull(ctypes.byref(c))
            if c.x[0] == 1:
                vis_skips += 1
            else:
                assert c.x[0] == 0x55
            c.x[0] = mc_cul
            lib.acnh_perf_gate_model_cull(ctypes.byref(c))
            if c.x[0] != 0x55:
                cul_skips += 1
            c.x[0] = mc_near
            lib.acnh_perf_gate_model_cull(ctypes.byref(c))
            if c.x[0] == 1:
                near_skips += 1
            else:
                assert c.x[0] == 0x55
            c.x[0] = mc_shdo
            lib.acnh_perf_gate_model_cull(ctypes.byref(c))
            if c.x[0] != 0x55:
                shdo_skips += 1
        assert vis_skips == 6,   f"mc_vis prev_vis=1/main_vis=1 walking 15Hz mismatch: {vis_skips}"
        assert near_skips == 6,  f"mc_near prev_vis=1/main_vis=1 walking 15Hz mismatch: {near_skips}"
        assert cul_skips == 0,   f"W25: prev_vis=0 MUST NEVER skip, got {cul_skips}"
        assert shdo_skips == 0,  f"W25: shadow-only (main_vis=0) MUST NEVER skip, got {shdo_skips}"

        # Static camera (move=0.0 < 0.05): stationary on-screen models skip at 10 Hz (4 skips / 6 frames), returning x0=1!
        static_near_skips = 0
        for f in range(45, 51):
            lib.acnh_perf_on_frame_end(f, 700, 38_000_000)
            lib.acnh_perf_update_live_camera(6.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            lib.mock_set_mcull_ret(0x55)
            c.x[0] = mc_near
            lib.acnh_perf_gate_model_cull(ctypes.byref(c))
            if c.x[0] == 1:
                static_near_skips += 1
            else:
                assert c.x[0] == 0x55
        assert static_near_skips == 4, f"mc_near static 10Hz mismatch: {static_near_skips}"

        # Eligibility shields on guaranteed skip frame f=52 (static camera: mc_vis >> 6 = 0x1800, 0x1800 % 3 == 0 -> f=52 % 3 == 1 -> skips!):
        lib.acnh_perf_on_frame_end(52, 700, 38_000_000)
        lib.acnh_perf_update_live_camera(6.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        lib.mock_set_mcull_ret(0x55)
        c.x[0] = mc_vis; lib.acnh_perf_gate_model_cull(ctypes.byref(c)); assert c.x[0] == 1  # baseline skips
        # Non-main view ([mc+0x8b0] != 0) -> MUST NOT skip!
        wr32(mem, mc_vis + 0x8b0, 1)
        c.x[0] = mc_vis; lib.acnh_perf_gate_model_cull(ctypes.byref(c)); assert c.x[0] == 0x55
        wr32(mem, mc_vis + 0x8b0, 0)
        # Parent-vis inheritance ([mc+0x8f9] & 0x10) -> MUST NOT skip!
        mem[mc_vis + 0x8f9] = 0x12
        c.x[0] = mc_vis; lib.acnh_perf_gate_model_cull(ctypes.byref(c)); assert c.x[0] == 0x55
        mem[mc_vis + 0x8f9] = 0x02
        # Custom cull callback ([mc+0x938] != 0) -> MUST NOT skip!
        wr64(mem, mc_vis + 0x938, 0x70000)
        c.x[0] = mc_vis; lib.acnh_perf_gate_model_cull(ctypes.byref(c)); assert c.x[0] == 0x55
        wr64(mem, mc_vis + 0x938, 0)
        # Non-stationary transform ([xf+0x290] != 0 or [xf+0x2c8] != 0) -> MUST NOT skip!
        wrf32(mem, xf_v + 0x290, 0.1)
        c.x[0] = mc_vis; lib.acnh_perf_gate_model_cull(ctypes.byref(c)); assert c.x[0] == 0x55
        wrf32(mem, xf_v + 0x290, 0.0)
        mem[xf_v + 0x2c8] = 1
        c.x[0] = mc_vis; lib.acnh_perf_gate_model_cull(ctypes.byref(c)); assert c.x[0] == 0x55
        mem[xf_v + 0x2c8] = 0
        # Behind camera (nz <= 0) -> MUST NOT skip!
        wrf32(mem, xf_v + 0x280, 60.0)
        c.x[0] = mc_vis; lib.acnh_perf_gate_model_cull(ctypes.byref(c)); assert c.x[0] == 0x55
        wrf32(mem, xf_v + 0x280, 0.0)
        # Fast camera movement (move = 2.0 >= 1.5) -> MUST NOT skip!
        lib.acnh_perf_on_frame_end(53, 700, 38_000_000)
        lib.acnh_perf_update_live_camera(8.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        c.x[0] = mc_vis; lib.acnh_perf_gate_model_cull(ctypes.byref(c)); assert c.x[0] == 0x55
        # Camera cut (move > 5.0u) -> MUST NOT skip!
        lib.acnh_perf_update_live_camera(20.0, 0.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        c.x[0] = mc_vis; lib.acnh_perf_gate_model_cull(ctypes.byref(c)); assert c.x[0] == 0x55
        print("[PASS] Test 10: W25 Zero-Diff ModelComponent::calcCull (prev_vis==1 && main_vis==1 ONLY, 0 off-screen skips)")

        # ---- Test 11: Wave 25 Strict Non-Visual Component-Vtable Gating (ENABLED BY DEFAULT with actor_stagger=False!)
        lib.mock_reset()
        lib.acnh_perf_init()
        # Deliberately keep W25 defaults: enable_actor_phase_stagger=False, gate_comp_vtable=True!
        c = make_cpu()
        for f in range(1, 25):
            lib.acnh_perf_on_frame_end(f, 700, 38_000_000)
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
            lib.acnh_perf_on_frame_end(f, 700, 38_000_000)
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
            lib.acnh_perf_on_frame_end(f, 700, 38_000_000)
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
        assert cnt["xlink_p3_back"]   == 24, f"XLink P3 behind-cam should be 6Hz (24/30): {cnt}"
        assert cnt["xlink_p3_side"]   == 24, f"XLink P3 side-frustum should be 6Hz (24/30): {cnt}"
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
        lib.acnh_perf_on_frame_end(63, 700, 38_000_000)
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

        # 12a. PanoramaEnv (0x01768dc0): recursive (LR=0x01769b00) and EnvPalette (LR=0x0174d384) ALWAYS pass through!
        pan_dst = 0x74000
        for lr in (0x01769b00, 0x0174d384):
            c.x[0] = pan_dst; c.x[1] = 0x75000; c.x[2] = 0x75100; c.x[30] = lr
            set_vf32(c, 0, 0.5)
            lib.acnh_perf_gate_panorama_env(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.panorama_env_runs == 0 and st.panorama_env_skips == 0 and lib.mock_get_pan_env_calls() == 2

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
        # (fc=N) and WorldAoMap::drawImpl (fc=N+1), followed by 4 SkyEnv-skipped frames:
        #   - drawImpl MUST run ONCE on fc=N+1 (updating last_worldao_draw_frame and disarming one-shot),
        #   - drawImpl MUST skip all 4 subsequent SkyEnv-skipped frames (zero 5x leak),
        #   - SkyEnv MUST immediately resume 6 Hz static decimation (4 skips of every 5 frames)!
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.mock_enable_legacy_sky_gate()  # explicit opt-in; defaults stay full-rate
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
        # Advance through static WAO cooldown (frames 11..33, static cadence = 24 -> due at N=34)
        for f in range(11, 34):
            lib.acnh_perf_on_frame_end(f, 900, 38_000_000)
            lib.acnh_perf_update_live_camera(3.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,0)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.pressure >= 0.35 and st.worldao_runs == 10

        # Frame N=34: SkyEnv runs (WAO due: 34 >= 10+24), then Core 1 calls setCenter at fc=34
        lib.acnh_perf_on_frame_end(34, 900, 38_000_000)
        lib.acnh_perf_update_live_camera(3.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,0)
        senv_runs_before = st.sky_env_runs
        c.x[0] = senv_obj
        lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c))
        c.x[0] = wao_obj; c.x[1] = pos_va
        lib.hle_perf_worldao_set_center(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.sky_env_runs == senv_runs_before + 1

        # ASYNC CORE 0 BUMP: cur_frame advances 34 -> 35 BEFORE Core 1 runs drawImpl!
        lib.acnh_perf_on_frame_end(35, 900, 38_000_000)
        lib.acnh_perf_update_live_camera(3.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,0)
        wao_runs_before  = st.worldao_runs
        wao_skips_before = st.worldao_skips
        c.x[0] = wao_obj
        lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.worldao_runs == wao_runs_before + 1 and st.worldao_skips == wao_skips_before, (
            f"WAO deadlock! drawImpl failed to run once on async fc=N+1: runs={st.worldao_runs}/{wao_runs_before}"
        )

        # Next 5 frames for SkyEnv (35..39): SkyEnv MUST skip 4 of 5 (35,36,37,38) and run on 39 (6 Hz)!
        # And on the 4 SkyEnv-skipped frames (36,37,38 plus 40..43), drawImpl MUST skip every frame (zero 5x leak)!
        senv_runs_pre  = st.sky_env_runs
        senv_skips_pre = st.sky_env_skips
        wao_runs_post_draw  = st.worldao_runs
        wao_skips_post_draw = st.worldao_skips
        # Frame 35 SkyEnv (already on fc=35): skips (35 - 34 = 1 < 5, worldao_due == false since last_draw=35)
        c.x[0] = senv_obj
        lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c))
        # Frames 36..39: SkyEnv skips 36,37,38 (no setCenter!) and runs 39 (1 run + 4 skips across 35..39)
        for f in range(36, 40):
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
        assert st.sky_env_runs - senv_runs_pre == 1 and st.sky_env_skips - senv_skips_pre == 4, (
            f"SkyEnv stuck after async WAO bump! Expected 1 run / 4 skips (6Hz), got {st.sky_env_runs - senv_runs_pre}/{st.sky_env_skips - senv_skips_pre}"
        )
        assert st.worldao_runs == wao_runs_post_draw and st.worldao_skips == wao_skips_post_draw + 4, (
            f"WAO leaked on post-bump frames! runs={st.worldao_runs - wao_runs_post_draw}, skips={st.worldao_skips - wao_skips_post_draw}"
        )

        # Follow with 4 consecutive SkyEnv-skipped frames (40..43) + 1 SkyEnv run (44):
        # drawImpl skips all 4 SkyEnv-skipped frames without setCenter, and SkyEnv stays locked at 6 Hz (4/5 skips)!
        senv_runs_pre2  = st.sky_env_runs
        senv_skips_pre2 = st.sky_env_skips
        wao_runs_pre2   = st.worldao_runs
        wao_skips_pre2  = st.worldao_skips
        for f in range(40, 45):
            lib.acnh_perf_on_frame_end(f, 900, 38_000_000)
            lib.acnh_perf_update_live_camera(3.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,0)
            r0 = lib.mock_get_skyenv_calls()
            c.x[0] = senv_obj
            lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c))
            if f < 44:
                assert lib.mock_get_skyenv_calls() == r0, f"Expected SkyEnv skip on f={f}"
            else:
                assert lib.mock_get_skyenv_calls() == r0 + 1, f"Expected SkyEnv run on f={f}"
                c.x[0] = wao_obj; c.x[1] = pos_va
                lib.hle_perf_worldao_set_center(ctypes.byref(c))
            c.x[0] = wao_obj
            lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.sky_env_runs - senv_runs_pre2 == 1 and st.sky_env_skips - senv_skips_pre2 == 4, (
            f"SkyEnv 6Hz cycle 2 mismatch: {st.sky_env_runs - senv_runs_pre2}/{st.sky_env_skips - senv_skips_pre2}"
        )
        assert st.worldao_runs == wao_runs_pre2 and st.worldao_skips == wao_skips_pre2 + 5, (
            f"WAO leaked during 4 SkyEnv-skipped frames! runs={st.worldao_runs - wao_runs_pre2}, skips={st.worldao_skips - wao_skips_pre2}"
        )

        # Verify tightened same-frame guard (last_worldao_draw_frame == fc && last_sky_env_frame != fc):
        # On next WAO refresh frame f=59 (35 + 24), setCenter + drawImpl run; first SkyEnv runs,
        # second SkyEnv on the SAME frame f=59 MUST skip!
        lib.acnh_perf_on_frame_end(59, 900, 38_000_000)
        lib.acnh_perf_update_live_camera(3.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,0)
        c.x[0] = wao_obj; c.x[1] = pos_va
        lib.hle_perf_worldao_set_center(ctypes.byref(c))
        c.x[0] = wao_obj
        lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        lib.acnh_perf_get_stats(ctypes.byref(st))
        senv_r59 = st.sky_env_runs
        senv_s59 = st.sky_env_skips
        c.x[0] = senv_obj
        lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c))  # 1st call on f=59: runs (last_sky_env_frame != 59)
        lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c))  # 2nd call on f=59: skips (last_sky_env_frame == 59)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.sky_env_runs == senv_r59 + 1 and st.sky_env_skips == senv_s59 + 1, (
            f"Same-frame SkyEnv guard failed: runs={st.sky_env_runs - senv_r59}, skips={st.sky_env_skips - senv_s59}"
        )
        print("[PASS] Test 13: Wave 19 Async Core-0 cur_frame bump WAO/SkyEnv deadlock fix (1 run on N+1, 0 leaks, 6Hz SkyEnv)")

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

        # 6a) W24 default: Tier 2 behind-camera animated model MUST NOT skip (0 shadow flicker)!
        bk_def_runs = 0
        for f in range(21, 26):
            lib.acnh_perf_on_frame_end(f, 500, 32_000_000)
            b = lib.mock_get_msync_calls()
            c.x[0] = mc_anim_bk; c.x[1] = xf_anim_bk
            lib.hle_perf_model_sync_transform(ctypes.byref(c))
            bk_def_runs += lib.mock_get_msync_calls() - b
        assert bk_def_runs == 5, f"W24 default must keep behind-cam animated models full-rate (5/5), got {bk_def_runs}"
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.msync_t2_skips == 0, f"W24 default must have 0 Tier-2 skips, got {st.msync_t2_skips}"

        # 6b) Opt-in Tier 2 behind-camera animated model (nz=-15 < -12, dist_at=65 >= 35) over 10 frames -> 2 runs (6 Hz = 1/5)!
        lib.mock_enable_model_sync_t2(True)
        bk_runs = 0
        for f in range(26, 36):
            lib.acnh_perf_on_frame_end(f, 500, 32_000_000)
            b = lib.mock_get_msync_calls()
            c.x[0] = mc_anim_bk; c.x[1] = xf_anim_bk
            lib.hle_perf_model_sync_transform(ctypes.byref(c))
            bk_runs += lib.mock_get_msync_calls() - b
        assert bk_runs == 2, f"Tier 2 behind-camera animated model must run 6Hz (2/10), got {bk_runs}"
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.msync_t2_skips == 8, f"Expected 8 Tier-2 skips, got {st.msync_t2_skips}"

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
        assert bk_cb_runs == 2, f"Behind-cam model with animated cb (0x0415a4a0) must Tier-2 skip 6Hz (2/10), got {bk_cb_runs}"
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
        assert lib.mock_get_calc_mtx_calls() == mtx_before + 1, "Subclass miss must call 0x02ab7c50 directly!"
        assert lib.mock_get_msync_calls() == b_orig, "Subclass miss must NOT call orig (would call vfn_188 twice)!"
        assert lib.mock_get_guest_call_addr(1) == 0x02ab7c50
        assert lib.mock_get_guest_call_x0(1) == mdl_sub and lib.mock_get_guest_call_x1(1) == 7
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
        print("[PASS] Test 14: Wave 21 fixed ModelComponent::syncTransform (cb vtbls, Euler thunk, universal subclass, Tier 1/2)")

        # ---- Test 15: Wave 20 Phive Cloth Manager (0x02f5fb80) (legacy opt-in; W24 default is OFF!)
        # Verifies: 4-frame first-seen warmup, 15 Hz foreground (dt*2), 5 Hz behind-cam/far (dt*6 clamped <= 1/15),
        # settle loop (calls_in_frame > 1) unthrottled pass-through with unscaled dt, and ZERO double-skip in leaf!
        lib.mock_reset()
        lib.acnh_perf_init()
        lib.mock_enable_phive_cloth(True)  # explicit opt-in; W24 default runs 100% full-rate 30 Hz cloth
        c = make_cpu()
        ctypes.memset(mem_ptr + 0x90000, 0, 0x10000)

        # Nested leaf cloth setup to verify ZERO double-skip when 0x02f5fb80 runs!
        setup_cloth(0x90000, 0x90100, 0x90200, 0x90300, 0x90400, 0x90500, 0x90600, 0.0, 0.0, 65.0)
        lib.mock_set_pcloth_nested(0x90000, 0x90800)

        pcloth_fg   = 0x91000; pmdl_fg   = 0x91400  # foreground: (5,0,0), nz=50, dist=5 -> 15 Hz (cadence 2)
        pcloth_back = 0x92000; pmdl_back = 0x92400  # behind-cam: (0,0,65), nz=-15 -> 5 Hz (cadence 6)
        pcloth_far  = 0x93000; pmdl_far  = 0x93400  # far on-screen: (70,0,0), dist=70 >= 65 -> 5 Hz (cadence 6)
        wrf32(mem, pmdl_fg   + 0x244, 5.0);  wrf32(mem, pmdl_fg   + 0x254, 0.0); wrf32(mem, pmdl_fg   + 0x264, 0.0)
        wrf32(mem, pmdl_back + 0x244, 0.0);  wrf32(mem, pmdl_back + 0x254, 0.0); wrf32(mem, pmdl_back + 0x264, 65.0)
        wrf32(mem, pmdl_far  + 0x244, 70.0); wrf32(mem, pmdl_far  + 0x254, 0.0); wrf32(mem, pmdl_far  + 0x264, 0.0)

        # Scene warmup (frames 1..11)
        for f in range(1, 12):
            lib.acnh_perf_on_frame_end(f, 500, 32_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0,
                                             1,0,0,0, 0,1,0,0, 0,0,1,-50.0)

        # Per-cloth 4-frame first-seen warmup (frames 12..15): ALL 3 MUST run unthrottled with original dt!
        dt_base = 1.0 / 30.0
        for f in range(12, 16):
            lib.acnh_perf_on_frame_end(f, 500, 32_000_000)
            for cl, md in ((pcloth_fg, pmdl_fg), (pcloth_back, pmdl_back), (pcloth_far, pmdl_far)):
                c.x[0] = cl; c.x[1] = md; set_vf32(c, 0, dt_base)
                lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
                assert abs(lib.mock_get_pcloth_last_dt() - dt_base) < 1e-6, "Warmup dt must not be scaled!"
        assert lib.mock_get_pcloth_calls() == 12
        # Verify nested leaf cloth_instance and havok_cloth ran on EVERY single phive_cloth run (zero double-skip)!
        assert lib.mock_get_cloth_inst_calls() == 12
        assert lib.mock_get_cloth_calls() == 12

        # Visible and far-visible cloth must retain every rendered pose. Only strictly
        # behind-camera cloth is decimated, and the sum of supplied dt must remain exact.
        fg_r = bk_r = far_r = 0
        bk_time = 0.0
        leaf_inst_pre = lib.mock_get_cloth_inst_calls()
        leaf_sim_pre = lib.mock_get_cloth_calls()
        for f in range(16, 28):
            lib.acnh_perf_on_frame_end(f, 500, 32_000_000)
            for cl, md, kind in ((pcloth_fg, pmdl_fg, "fg"),
                                 (pcloth_back, pmdl_back, "back"),
                                 (pcloth_far, pmdl_far, "far")):
                b = lib.mock_get_pcloth_calls()
                c.x[0] = cl; c.x[1] = md; set_vf32(c, 0, dt_base)
                lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
                if lib.mock_get_pcloth_calls() > b:
                    got = lib.mock_get_pcloth_last_dt()
                    if kind == "fg":
                        fg_r += 1
                        assert abs(got - dt_base) < 1e-6
                    elif kind == "far":
                        far_r += 1
                        assert abs(got - dt_base) < 1e-6
                    else:
                        bk_r += 1
                        bk_time += got
                        assert got <= 1.0 / 15.0 + 1e-6
        assert fg_r == 12 and far_r == 12, f"Visible cloth decimated: {fg_r}/{far_r}"
        assert bk_r == 6, f"Behind-camera optimization must retain 50% saving, got {bk_r}/12"
        assert lib.mock_get_cloth_inst_calls() - leaf_inst_pre == 30, "Leaf eval double-skipped!"
        assert lib.mock_get_cloth_calls() - leaf_sim_pre == 30, "Leaf simulate double-skipped!"
        # Camera/visibility transition must flush pending simulation time instead of losing it.
        wrf32(mem, pmdl_back + 0x264, 0.0)
        lib.acnh_perf_on_frame_end(28, 500, 32_000_000)
        c.x[0] = pcloth_back; c.x[1] = pmdl_back; set_vf32(c, 0, dt_base)
        lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
        bk_time += lib.mock_get_pcloth_last_dt()
        assert abs(bk_time - 13 * dt_base) < 1e-6, f"Lost or fabricated cloth time: {bk_time}"

        # Teleport settle calls in one frame must all execute at original dt once visible.
        b = lib.mock_get_pcloth_calls()
        for step in range(10):
            c.x[0] = pcloth_back; c.x[1] = pmdl_back; set_vf32(c, 0, dt_base)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
            assert abs(lib.mock_get_pcloth_last_dt() - dt_base) < 1e-6
        assert lib.mock_get_pcloth_calls() - b == 10
        print("[PASS] Test 15: full-rate visible Phive, off-screen 50% saving, conserved dt, exact nested calls")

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

        # Warm up + build pressure >= 0.45 (38 ms frames)
        for f in range(1, 20):
            lib.acnh_perf_on_frame_end(f, 500, 38_000_000)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0,
                                             1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.warmup_remaining == 0 and st.pressure >= 0.45

        # Frames 20..29 (5 even, 5 odd): orig ALWAYS called (10x), skip flag set on all 5 odd frames and cleared by orig!
        for f in range(20, 30):
            lib.acnh_perf_on_frame_end(f, 500, 38_000_000)
            c.x[0] = snd_mgr; c.x[1] = snd_ctx
            lib.hle_perf_sound_mgr_calc(ctypes.byref(c))
            assert rd32(mem, snd_mgr + 0x1a96d8) == 0, "orig_sound_mgr must clear +0x1a96d8!"
        assert lib.mock_get_sound_mgr_calls() == 10, "SoundMgr::calc must ALWAYS call orig!"
        assert lib.mock_get_sound_mgr_flags() == 5,  f"Expected 5 odd-frame skip flags, got {lib.mock_get_sound_mgr_flags()}"
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.sound_update_runs == 5 and st.sound_update_skips == 5

        # Verify every single guest safety guard blocks setting +0x1a96d8 on odd frame 31:
        lib.acnh_perf_on_frame_end(31, 500, 38_000_000)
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
        # Guard 5: draws < 400
        lib.acnh_perf_on_frame_end(33, 350, 38_000_000)
        c.x[0] = snd_mgr; c.x[1] = snd_ctx; lib.hle_perf_sound_mgr_calc(ctypes.byref(c))
        assert lib.mock_get_sound_mgr_flags() == prev_fl

        # Distant rig skeleton stagger helper (>24 bones, explicit legacy opt-in):
        lib.mock_enable_skel_stagger(True)
        lib.acnh_perf_on_frame_end(35, 500, 38_000_000)
        # Foreground rig (dist=10, nz=50) MUST NEVER stagger!
        assert not lib.acnh_perf_should_stagger_skel_distant_rig(0x40040, 10.0, 0.0, 0.0, True)
        assert not lib.acnh_perf_should_stagger_skel_distant_rig(0x40040, 10.0, 0.0, 0.0, True)
        # A static root with animated bones must remain full-rate even far away on screen.
        for f in range(35, 45):
            lib.acnh_perf_on_frame_end(f, 500, 38_000_000)
            assert not lib.acnh_perf_should_stagger_skel_distant_rig(0x400c0, 90.0, 0.0, 0.0, True)
        # Behind-camera rig (0,0,65 -> nz=-15, dist=65): first-seen runs, then checkerboard 15 Hz!
        assert not lib.acnh_perf_should_stagger_skel_distant_rig(0x40080, 0.0, 0.0, 65.0, True)
        sk_skips = 0
        for f in range(36, 46):
            lib.acnh_perf_on_frame_end(f, 500, 38_000_000)
            if lib.acnh_perf_should_stagger_skel_distant_rig(0x40080, 0.0, 0.0, 65.0, True):
                sk_skips += 1
        assert sk_skips == 5, f"Behind-cam >24-bone rig must stagger 15Hz (5/10), got {sk_skips}"
        print("[PASS] Test 16: Wave 20 SoundMgr::calc (0x02055e70 +0x1a96d8 flag & guards) + Distant Rig Skel Stagger")

        # ---- Test 17: Wave 21 Layer3D SSAO (0x02b26ad0/ca0) + Planar Reflection (0x02b1eb10/b80) + Predicates
        lib.mock_reset()
        lib.acnh_perf_init()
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

        # Under dense Island pressure: BOTH SSAO & Planar Reflection skip draw AND release,
        # binding gsys fallback textures via 0x02ade7a0 (slot 15 -> +0x98 WHITE, slot 13 -> +0x88 BLACK)!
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
        assert lib.mock_get_prefl_draw_calls() == 10 and lib.mock_get_prefl_rel_calls() == 10
        assert lib.mock_get_guest_call_count() == 2
        assert lib.mock_get_guest_call_addr(0) == 0x02ade7a0 and lib.mock_get_guest_call_x0(0) == view_va and lib.mock_get_guest_call_x1(0) == 15
        assert lib.mock_get_guest_call_addr(1) == 0x02ade7a0 and lib.mock_get_guest_call_x0(1) == view_va and lib.mock_get_guest_call_x1(1) == 13
        assert rd64(mem, view_va + 0x98) == 0xFACE000F, "SSAO fallback slot 15 not written!"
        assert rd64(mem, view_va + 0x88) == 0xFACE000D, "Planar Reflection fallback slot 13 not written!"
        lib.acnh_perf_get_stats(ctypes.byref(st))
        assert st.ssao_runs == 10 and st.ssao_skips == 1
        assert st.refl_runs == 10 and st.refl_skips == 1

        # Wave 24 Hysteresis check:
        # 1) Dropping draws to 410 (inside [360, 420) hysteresis band) MUST keep BOTH SSAO & Planar Reflection
        #    latched OFF (zero single-frame chatter when draws hover near 400..420)!
        lib.acnh_perf_on_frame_end(26, 410, 38_000_000)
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

        # 2) Dropping draws to 350 (< 360 exit band for PlanarRefl, still >= 340 for SSAO):
        #    SSAO stays latched OFF, Planar Reflection cleanly resumes!
        lib.acnh_perf_on_frame_end(27, 350, 38_000_000)
        c.x[0] = 0xa1000; c.x[1] = 0xa2000; c.x[2] = view_va; c.x[3] = 0xa3000
        lib.hle_perf_ssao_draw(ctypes.byref(c))
        c.x[0] = 0xa1000; c.x[1] = view_va
        lib.hle_perf_ssao_release(ctypes.byref(c))
        c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view_va
        lib.hle_perf_planar_refl_draw(ctypes.byref(c))
        c.x[0] = 0xa4000; c.x[1] = view_va
        lib.hle_perf_planar_refl_release(ctypes.byref(c))
        assert lib.mock_get_ssao_draw_calls() == 10 and lib.mock_get_ssao_rel_calls() == 10
        assert lib.mock_get_prefl_draw_calls() == 11 and lib.mock_get_prefl_rel_calls() == 11

        # 3) Re-entering with draws=410 (in [400, 420)): PlanarRefl does NOT re-engage (< 420);
        #    dropping draws to 330 (< 340) releases SSAO cleanly!
        lib.acnh_perf_on_frame_end(28, 410, 38_000_000)
        c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view_va
        lib.hle_perf_planar_refl_draw(ctypes.byref(c))
        c.x[0] = 0xa4000; c.x[1] = view_va
        lib.hle_perf_planar_refl_release(ctypes.byref(c))
        assert lib.mock_get_prefl_draw_calls() == 12 and lib.mock_get_prefl_rel_calls() == 12
        lib.acnh_perf_on_frame_end(29, 330, 38_000_000)
        c.x[0] = 0xa1000; c.x[1] = 0xa2000; c.x[2] = view_va; c.x[3] = 0xa3000
        lib.hle_perf_ssao_draw(ctypes.byref(c))
        c.x[0] = 0xa1000; c.x[1] = view_va
        lib.hle_perf_ssao_release(ctypes.byref(c))
        assert lib.mock_get_ssao_draw_calls() == 11 and lib.mock_get_ssao_rel_calls() == 11

        # 4) Pressure hysteresis: re-engage both at draws=500, then drop CPU to 28.5 ms (pressure ~0.35,
        #    inside [0.30, 0.50] band) for several frames -> BOTH stay latched OFF (ZERO flicker)!
        lib.acnh_perf_on_frame_end(30, 500, 38_000_000)
        c.x[0] = 0xa1000; c.x[1] = 0xa2000; c.x[2] = view_va; c.x[3] = 0xa3000
        lib.hle_perf_ssao_draw(ctypes.byref(c))
        c.x[0] = 0xa1000; c.x[1] = view_va; lib.hle_perf_ssao_release(ctypes.byref(c))
        c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view_va
        lib.hle_perf_planar_refl_draw(ctypes.byref(c))
        c.x[0] = 0xa4000; c.x[1] = view_va; lib.hle_perf_planar_refl_release(ctypes.byref(c))
        assert lib.mock_get_ssao_draw_calls() == 11 and lib.mock_get_prefl_draw_calls() == 12
        for f in range(31, 41):
            lib.acnh_perf_on_frame_end(f, 500, 29_000_000)  # target pressure = 0.40 (between 0.30 and 0.50!)
            c.x[0] = 0xa1000; c.x[1] = 0xa2000; c.x[2] = view_va; c.x[3] = 0xa3000
            lib.hle_perf_ssao_draw(ctypes.byref(c))
            c.x[0] = 0xa1000; c.x[1] = view_va; lib.hle_perf_ssao_release(ctypes.byref(c))
            c.x[0] = 0xa4000; c.x[1] = 0xa2000; c.x[2] = view_va
            lib.hle_perf_planar_refl_draw(ctypes.byref(c))
            c.x[0] = 0xa4000; c.x[1] = view_va; lib.hle_perf_planar_refl_release(ctypes.byref(c))
        assert lib.mock_get_ssao_draw_calls() == 11 and lib.mock_get_prefl_draw_calls() == 12, (
            "SSAO/PlanarRefl chattered ON inside pressure hysteresis band!"
        )

        # Upstream Core-1 predicates: acnh_perf_is_shadow_skipped() & acnh_perf_is_worldao_skipped()
        assert not lib.acnh_perf_is_shadow_skipped(), "Shadow has not drawn yet -> must be False!"
        assert not lib.acnh_perf_is_worldao_skipped(), "WorldAO has not drawn yet -> must be False!"
        ds_obj = 0x10000; casc0 = 0x12000; view_mtx = 0x13000; proj_mtx = 0x13100
        wr64(mem, ds_obj + 0x378, casc0)
        # First draw on f=42 -> has_shadow_drawn=True, shadow_skip_this_frame=False
        lib.acnh_perf_on_frame_end(42, 500, 38_000_000)
        c.x[0] = ds_obj; c.x[30] = 0x02b264e8
        lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
        assert not lib.acnh_perf_is_shadow_skipped(), "On active shadow draw frame -> must be False!"
        # Next frame f=43: DepthShadow::calc skips -> acnh_perf_is_shadow_skipped() == True!
        lib.acnh_perf_on_frame_end(43, 500, 38_000_000)
        c.x[0] = ds_obj; c.x[1] = view_mtx; c.x[2] = proj_mtx
        lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
        assert lib.acnh_perf_is_shadow_skipped(), "On skipped shadow frame -> must be True!"
        # WorldAO draw on f=43 -> arms one-shot worldao_skip_this_frame=True, has_worldao_drawn=True!
        wao_obj = 0x28000; pos_va = 0x29000
        wrf32(mem, pos_va + 0, 10.0); wrf32(mem, pos_va + 4, 0.0); wrf32(mem, pos_va + 8, 20.0)
        c.x[0] = wao_obj; c.x[1] = pos_va; lib.hle_perf_worldao_set_center(ctypes.byref(c))
        c.x[0] = wao_obj; lib.hle_perf_worldao_draw_impl(ctypes.byref(c))
        assert lib.acnh_perf_is_worldao_skipped(), "After WorldAO draw -> one-shot skip armed -> True!"
        # Scene change clears both predicates immediately!
        lib.acnh_perf_notify_scene_change()
        assert not lib.acnh_perf_is_shadow_skipped()
        assert not lib.acnh_perf_is_worldao_skipped()
        print("[PASS] Test 17: Wave 21/24 Layer3D SSAO/PlanarRefl pass cuts + hysteresis + shadow/worldao predicates")

        # ---- Test 18: Default visible temporal callbacks retain the caller's cadence.
        # Exercise warmup, sustained pressure, static camera and changing inputs,
        # at both 30 and 60 callbacks/sec. Even repeated same-frame calls run.
        for hz in (30, 60):
            lib.mock_reset()
            lib.acnh_perf_init()  # Deliberately no legacy-gate opt-in.
            c = make_cpu()
            ds_obj, casc0, view_mtx, proj_mtx = 0x10000, 0x12000, 0x13000, 0x13100
            wr64(mem, ds_obj + 0x378, casc0)
            pcloth_va, pmdl_bk = 0x92000, 0x92400
            wrf32(mem, pmdl_bk + 0x244, 0.0); wrf32(mem, pmdl_bk + 0x254, 0.0); wrf32(mem, pmdl_bk + 0x264, 65.0)
            lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
            for f in range(1, 121):
                lib.mock_advance_time_ns(1_000_000_000 // hz)
                lib.acnh_perf_on_frame_end(f, 900, 45_000_000)
                wrf32(mem, view_mtx, 1.0 if f < 60 else 1.0 + f * 0.001)
                for _ in range(2):
                    # Every particle (including first-seen instances) retains its fixed-step update.
                    assert not lib.acnh_perf_should_stagger_foliage(0x10000 + f * 0x40)
                    assert not lib.acnh_perf_should_stagger_distant_skel(0x20040)
                    assert not lib.acnh_perf_should_stagger_skel_distant_rig(0x40080, 0.0, 0.0, 65.0, True)
                    c.x[0] = pcloth_va; c.x[1] = pmdl_bk; set_vf32(c, 0, 1.0 / 30.0)
                    lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
                    c.x[0] = ds_obj; c.x[1] = view_mtx; c.x[2] = proj_mtx
                    lib.acnh_perf_gate_depth_shadow_calc(ctypes.byref(c))
                    c.x[0] = ds_obj; c.x[30] = 0x02b264e8
                    lib.acnh_perf_gate_depth_shadow(ctypes.byref(c))
                    c.x[0] = 0x34000
                    for v, val in enumerate((0.2 + f * 1e-6, 0.8, 0.5)):
                        set_vf32(c, v, val)
                    lib.acnh_perf_gate_sky_atmo(ctypes.byref(c))
                    c.x[0] = 0x35000
                    lib.acnh_perf_gate_water_wave(ctypes.byref(c))
                    lib.acnh_perf_gate_weather_bb(ctypes.byref(c))
                    c.x[0] = 0x36000; c.x[1] = 0
                    lib.acnh_perf_gate_skydome(ctypes.byref(c))
                    c.x[0] = 0x37000
                    lib.acnh_perf_gate_sky_env_ctrl(ctypes.byref(c))
                    c.x[0] = 0x74000; c.x[1] = 0x75000; c.x[2] = 0x75100
                    c.x[30] = 0x016840b0; set_vf32(c, 0, 0.5 + f * 1e-6)
                    lib.acnh_perf_gate_panorama_env(ctypes.byref(c))
                assert not lib.acnh_perf_is_shadow_skipped()
            lib.acnh_perf_get_stats(ctypes.byref(st))
            assert st.warmup_remaining == 0 and st.pressure > 0.9
            assert st.foliage_skips == 0 and st.actor_phase_skips == 0 and st.skel_skips == 0
            assert st.phive_cloth_skips == 0 and st.msync_t2_skips == 0
            for getter in ("shadow", "shdcalc", "sky", "water", "wthr_bb", "skydome", "skyenv", "pan_env", "pcloth"):
                calls = getattr(lib, f"mock_get_{getter}_calls")()
                assert calls == 240, f"Default {getter} lost cadence at {hz}Hz: {calls}/240"
            for field in ("shadow", "shadow_calc", "sky_atmo", "water_wave", "wthr_bb", "skydome", "sky_env", "panorama_env", "phive_cloth"):
                assert getattr(st, f"{field}_skips") == 0, f"Default {field} still skips visible updates"
        print("[PASS] Test 18: default visible temporal callbacks full-rate under pressure at 30/60Hz")

        print("\nALL 18 TEST SUITES PASSED 100%!")


if __name__ == "__main__":
    run_tests()
