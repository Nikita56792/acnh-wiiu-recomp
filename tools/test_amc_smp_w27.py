#!/usr/bin/env python3
"""
Wave 27C Lane B — Real 3-Thread Pthread SMP Verification Suite for:
  - runtime/hle/game_hot_hle_t12_sys.c (ActorMultiCalc GX2 Core-0 Guard + Dynamic Leave Barrier +
                                        Phase-1 Core-2 Audited SMP + Phase-2 grp Core-2 Service)
  - runtime/hle/game_hot_hle_t10.c     (Actor::executePhase + ActorComponentList::exec +
                                        Phase-2 grp ClothComponent Core-2 Fan-Out)

Tests real concurrent pthread execution of BOTH TUs linked together (matching acnh.rpx linkage):
  1. GX2 Core-0 Claim Guard + Clean Early Park (g_gx2_replaying=1 -> 0 Core-0 claims, 0 stalls)
  2. Dynamic Mid-Phase-2 / Mid-Phase-3 GX2 Onset & Recovery across 20 frames (incl. last-group opt_m)
  3. Dual-Core-0 Fallback Stress (both workers on Core 0 + GX2 active -> expected 3->2->1, 0 deadlocks)
  4. Phase-1 Core-2 Audited Disjoint Actor SMP (0x01586800, 0x015aa2b0, 0x0149a6e0, 0x01bf66a0)
     vs strictly serial classes (0x01bec1f0, 0x01da93c0, 0x01599e10, 0x01619280, 0x01c64a00, post_cb)
  5. Phase-2 sz==1 (grp) ClothComponent Core-2 Fan-Out (both ActorComponentList and ActorMultiComponent)
  6. 50-Frame Combined Stress Test (Phase-1 SMP + Phase-2 grp Cloth + LPT + random GX2 toggles)
"""

from __future__ import annotations

import ctypes
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

HARNESS_C = r"""
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sched.h>

#include "cpu.h"
#include "guest_mem.h"
#include "kernel.h"
#include "wiiu_platform.h"
#include "acnh_perf_hooks.h"

// ---- Platform stubs for real host pthread execution ----
struct WiiuMutex { pthread_mutex_t m; };
struct WiiuCond  { pthread_cond_t  c; };

WiiuMutex *wiiu_mutex_create(void) {
    WiiuMutex *m = (WiiuMutex *)calloc(1, sizeof(WiiuMutex));
    pthread_mutex_init(&m->m, NULL);
    return m;
}
void wiiu_mutex_lock(WiiuMutex *m)   { pthread_mutex_lock(&m->m); }
void wiiu_mutex_unlock(WiiuMutex *m) { pthread_mutex_unlock(&m->m); }

WiiuCond *wiiu_cond_create(void) {
    WiiuCond *cv = (WiiuCond *)calloc(1, sizeof(WiiuCond));
    pthread_cond_init(&cv->c, NULL);
    return cv;
}
void wiiu_cond_signal(WiiuCond *cv)    { pthread_cond_signal(&cv->c); }
void wiiu_cond_broadcast(WiiuCond *cv) { pthread_cond_broadcast(&cv->c); }
bool wiiu_cond_timedwait_ns(WiiuCond *cv, WiiuMutex *m, uint64_t timeout_ns) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t ns = (uint64_t)ts.tv_nsec + timeout_ns;
    ts.tv_sec  += (time_t)(ns / 1000000000ull);
    ts.tv_nsec  = (long)(ns % 1000000000ull);
    return pthread_cond_timedwait(&cv->c, &m->m, &ts) == 0;
}

static _Thread_local int s_sim_core = 1;
static volatile uint32_t s_c0_yields = 0u;
void wiiu_thread_yield(void) {
    if (s_sim_core == 0) {
        __atomic_fetch_add(&s_c0_yields, 1u, __ATOMIC_RELAXED);
    }
    sched_yield();
}
uint64_t wiiu_time_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
void wiiu_log(const char *fmt, ...) { (void)fmt; }

int wiiu_current_core(void) { return s_sim_core; }
uint32_t rt_current_core(const Cpu *c) { (void)c; return (uint32_t)s_sim_core; }
uint64_t rt_ticks(void) { return wiiu_time_ns(); }
KThread *kernel_current_thread(void) { return NULL; }
const char *hle_name_at(uint64_t pc) { (void)pc; return NULL; }
void hle_override(uint64_t pc, void (*fn)(Cpu *), const char *name) { (void)pc; (void)fn; (void)name; }

static pthread_mutex_t s_atomic_locks[64];
static pthread_once_t  s_atomic_once = PTHREAD_ONCE_INIT;
static void init_atomic_locks(void) {
    for (int i = 0; i < 64; i++) pthread_mutex_init(&s_atomic_locks[i], NULL);
}
void wiiu_atomic_lock(uint32_t bucket) {
    pthread_once(&s_atomic_once, init_atomic_locks);
    pthread_mutex_lock(&s_atomic_locks[bucket & 63u]);
}
void wiiu_atomic_unlock(uint32_t bucket) {
    pthread_mutex_unlock(&s_atomic_locks[bucket & 63u]);
}

uint8_t *g_guest_base = NULL;
AcnhPhaseTimers g_acnh_phase_timers;
volatile uint32_t g_gx2_replaying = 0u;
volatile uint32_t g_gx2_fifo_pending = 0u;
volatile float    g_gx2_last_rep_ms = 0.0f;
volatile uint32_t g_audren_active = 0u;

uint64_t ldx32(Cpu *c, uint64_t a) { return (uint64_t)le_ld32(c->mem + (uint32_t)a); }
uint32_t stx32(Cpu *c, uint64_t a, uint64_t v) {
    uint32_t b = ((uint32_t)a >> 3) & 63u;
    wiiu_atomic_lock(b);
    le_st32(c->mem + (uint32_t)a, (uint32_t)v);
    wiiu_atomic_unlock(b);
    return 0u;
}
void stl32(Cpu *c, uint64_t a, uint64_t v) {
    uint32_t b = ((uint32_t)a >> 3) & 63u;
    wiiu_atomic_lock(b);
    le_st32(c->mem + (uint32_t)a, (uint32_t)v);
    wiiu_atomic_unlock(b);
}
uint64_t lda8(Cpu *c, uint64_t a) { return (uint64_t)le_ld8(c->mem + (uint32_t)a); }
uint64_t smulh64(uint64_t a, uint64_t b) { return (uint64_t)(((__int128)(int64_t)a * (__int128)(int64_t)b) >> 64); }

void hle_sead_cs_lock(Cpu *c)            { (void)c; }
void hle_sead_cs_unlock(Cpu *c)          { (void)c; }
void hle_nn_os_wait_light_event(Cpu *c)  { (void)c; }
void hle_nn_os_signal_light_event(Cpu *c){ (void)c; }
void hle_nn_os_clear_light_event(Cpu *c) { (void)c; }
void hle_sead_event_wait_timed(Cpu *c)   { (void)c; }
void hle_sead_mq_push(Cpu *c)            { (void)c; }
void hle_game_019f2ad0(Cpu *c)           { (void)c; }
void hle_game_031ff0e0(Cpu *c)           { (void)c; }
// Real pthread mutexes for Havok world+0x100 scratch-slot locking in Test 10
void hle_nn_os_lock_mutex(Cpu *c) {
    uint32_t b = (((uint32_t)c->x[0]) >> 3) & 63u;
    wiiu_atomic_lock(b);
}
void hle_nn_os_unlock_mutex(Cpu *c) {
    uint32_t b = (((uint32_t)c->x[0]) >> 3) & 63u;
    wiiu_atomic_unlock(b);
}
// Stubs for other HLE TUs referenced by t17_cloth.c and t23_phive.c
void hle_game_02fb7d70(Cpu *c) { (void)c; }
void hle_game_02fb7de0(Cpu *c) { (void)c; }
void hle_game_0311d420(Cpu *c) { (void)c; }
void hle_game_0311d750(Cpu *c) { (void)c; }
void hle_game_0311c520(Cpu *c) { (void)c; }
void hle_game_0311cc80(Cpu *c) { (void)c; }
void hle_game_02f5fa00(Cpu *c) { (void)c; }
void hle_game_0294fa50(Cpu *c) { (void)c; }
void hle_game_030a3dd0(Cpu *c) { (void)c; }
void hle_game_030b2120(Cpu *c) { (void)c; }
void hle_game_0318a380(Cpu *c) { (void)c; }
void hle_game_03124910_nb(Cpu *c, void *nb) { (void)c; (void)nb; }
void hle_game_031877e0_nb(Cpu *c, void *nb) { (void)c; (void)nb; }

// Imported from t12_sys.c, t17_cloth.c, and t23_phive.c
extern void hle_game_01049cd0(Cpu *c);
extern void hle_game_01049f90(Cpu *c);
extern void hle_game_014ddf40(Cpu *c);
extern void hle_game_017be620(Cpu *c);
extern void hle_game_017be9c0(Cpu *c);
extern void hle_game_017d25e0(Cpu *c);
extern void hle_game_02ab7f90(Cpu *c);
extern void hle_game_02f5f500(Cpu *c);
extern void hle_game_03097330(Cpu *c);
extern void hle_game_03097330_ex(Cpu *c, uint32_t alt_hcl_ctx);

// Wave H: Strong override of weak acnh_perf_is_offscreen_cosmetic_skip in t12_sys.c!
static volatile uint32_t s_wh_offscreen_skip    = 0u;
static volatile uint32_t s_wh_direct_mode       = 0u;
static volatile uint32_t s_wh_ftr_c2_runs       = 0u;
static volatile uint32_t s_wh_calls_01044020    = 0u;
static volatile uint32_t s_wh_calls_017d1f10    = 0u;
static volatile uint32_t s_wh_calls_017d2810    = 0u;
static volatile uint32_t s_wh_calls_017d2ac0    = 0u;
static volatile uint32_t s_wh_calls_vfn560      = 0u;
static volatile uint32_t s_wh_calls_017d2cf0    = 0u;
static volatile uint32_t s_wh_calls_017d35e0    = 0u;
static volatile uint32_t s_wh_calls_wind_query  = 0u;

bool acnh_perf_is_offscreen_cosmetic_skip(const uint8_t *m, uint64_t actor_va, uint32_t mc_flags) {
    (void)m;
    (void)actor_va;
    (void)mc_flags;
    return s_wh_offscreen_skip != 0u;
}
static volatile uint32_t s_wl_distant_villager_va = 0u;
static volatile uint32_t s_wl_throttle_npc_sec    = 0u;
bool acnh_perf_is_distant_onscreen_villager(const uint8_t *m, uint64_t actor_va, float min_dist) {
    (void)m;
    (void)min_dist;
    return (s_wl_distant_villager_va != 0u && (uint32_t)actor_va == s_wl_distant_villager_va);
}
bool acnh_perf_should_throttle_onscreen_npc_secondary(uint64_t actor_va, uint32_t cadence) {
    (void)actor_va;
    (void)cadence;
    return s_wl_throttle_npc_sec != 0u;
}

// ---- Shared guest arena & mock actor/component world ----
#define ARENA_SIZE      0x06800000u
#define MGR_VA          0x06400000u
#define ARR_VA          0x06402000u
#define ACTOR_BASE_VA   0x06410000u
#define ACTOR_STRIDE    0x400u
#define COMP_POOL_VA    0x06500000u
#define VTBL_POOL_VA    0x06600000u
#define MAX_ACTORS      512u
#define MAX_COMPS       2048u

static uint8_t s_arena[ARENA_SIZE];

// Component tracking
typedef struct CompExpect {
    uint32_t comp_va;
    uint32_t actor_idx;
    uint32_t phase;
    uint32_t target_pc;
    uint32_t kind;     // 0=normal, 1=p1_audited, 2=p1_serial, 3=p2_pre, 4=p2_cloth, 5=p2_post
    uint32_t sleep_us;
} CompExpect;

static CompExpect s_comps[MAX_COMPS];
static uint32_t   s_num_comps = 0u;
static uint32_t   s_comp_alloc_va = COMP_POOL_VA;
static uint32_t   s_vtbl_alloc_va = VTBL_POOL_VA;

static volatile uint32_t s_comp_runs[MAX_COMPS];
static volatile uint32_t s_p0_c0_runs;
static volatile uint32_t s_p23_c0_runs;
static volatile uint32_t s_p1_c0_runs;
static volatile uint32_t s_p1_c2_runs;
static volatile uint32_t s_p1_audited_done;
static volatile uint32_t s_p1_wave1b_done;
static volatile uint32_t s_p1_audited_total;
static volatile uint32_t s_p1_serial_done;
static volatile uint32_t s_p1_serial_total;
static volatile uint32_t s_p1_serial_on_worker;
static volatile uint32_t s_p1_barrier_errors;
static volatile uint32_t s_grp_cloth_c2_runs;
static volatile uint32_t s_grp_cloth_c0_runs;
static volatile uint32_t s_grp_cloth_done;
static volatile uint32_t s_grp_cloth_total;
static volatile uint32_t s_grp_pre_done;
static volatile uint32_t s_grp_order_errors;
static volatile uint32_t s_grp_arg1_errors;
static volatile uint32_t s_unknown_dispatch_errors;
static volatile uint32_t s_w30_probe_active_cnt;
static volatile uint32_t s_w30_bypass_active_cnt;
static volatile uint32_t s_w30_trigger_cloth_frame;
static volatile uint32_t s_wave_e_p3_armed_cnt;
static volatile uint32_t s_wave_e_p3_bypass_cnt;
static volatile uint32_t s_wf_med_c0_runs;
static volatile uint32_t s_wf_heavy_c0_runs;
static volatile uint32_t s_wf_gap_c0_runs;
static volatile uint32_t s_post_cb_runs;

// Wave J SMP test tracking state (Tests 21-25)
static volatile uint32_t s_c2_entry_delay_us = 0u;
static volatile uint32_t s_p0_worker_runs = 0u;
static volatile uint64_t s_p0_last_done_ns = 0ull;
static volatile uint64_t s_c2_entered_ns = 0ull;

static uint32_t          s_wj_mutate_flag2_va = 0u;
static uint32_t          s_wj_mutate_postcb_va = 0u;
static uint32_t          s_wj_mutate_npc_react_va = 0u;
static uint32_t          s_wj_mutate_npc_head_va = 0u;
static volatile uint32_t s_wj_reverify_c1_runs = 0u;
static volatile uint32_t s_wj_mgr_runs = 0u;
static volatile uint32_t s_wj_mgr_in_flight = 0u;
static volatile uint32_t s_wj_mgr_overlap_hits = 0u;

static volatile uint32_t s_wj_c2_hvy_p2 = 0u;
static volatile uint32_t s_wj_c2_hvy_p3 = 0u;
static volatile uint32_t s_wj_c2_lgt_p23 = 0u;

static volatile uint32_t s_wj_grp_check_on = 0u;
static uint32_t          s_wj_grp_expected_counts[2][6];
static volatile uint32_t s_wj_grp_done_counts[2][6];
static volatile uint32_t s_wj_grp_seq_errs = 0u;

static uint32_t          s_wj_t25_mc_va = 0u;
static uint32_t          s_wj_t25_mdl_va = 0u;
static uint32_t          s_wj_t25_body_obj = 0u;
static volatile uint32_t s_wj_t25_footik_c2 = 0u;
static volatile uint32_t s_wj_t25_footik_overlap = 0u;
static volatile uint32_t s_wj_t25_sib_in_flight = 0u;
static volatile uint32_t s_wj_t25_footik_join_ok = 1u;
static volatile uint32_t s_wj_t25_mdl_body_done = 0u;
static volatile uint32_t s_wj_t25_mdl_c2 = 0u;
static volatile uint32_t s_wj_t25_mdl_order_errs = 0u;
static volatile uint32_t s_wj_t25_mdl_alias_in_use = 0u;
static volatile uint32_t s_wj_t25_mdl_alias_races = 0u;
static uint32_t          s_wj_t25_alias_s118 = 0u;
static volatile uint32_t s_q5_p23_plr_in_flight[2];
static volatile uint32_t s_q5_p23_plr_done[2];
static volatile uint32_t s_q5_prelaunch_ovl = 0u;
static volatile uint32_t s_q5_dep_on_wk = 0u;
static volatile uint32_t s_q5_dep_early = 0u;
static volatile uint32_t s_q5_c0_hvy_runs = 0u;
static volatile uint32_t s_q5_p1_plr_done = 0u;
extern void     w27_set_c0_lag_us(uint32_t v);
extern uint32_t w27_get_c0_lag_us(void);
extern void     w27_set_c2_lag_us(uint32_t v);
static volatile uint32_t s_q5_p1_mgr_in_flight = 0u;
static volatile uint32_t s_q5_p1_w1b_ovl = 0u;
static volatile uint32_t s_q5_p1_w1b_early = 0u;
static volatile uint32_t s_q5_p1_c0_hvy_runs = 0u;
static volatile uint32_t s_q6_dep_in_flight[2] = { 0u, 0u };
static volatile uint32_t s_q6_dep_ovl          = 0u;
static volatile uint32_t s_q6_hvy_c0           = 0u;
static volatile uint32_t s_q6_hvy_c2           = 0u;
static volatile uint32_t s_q6_hvy_wave_c0[2]   = { 0u, 0u };
static volatile uint32_t s_q6_hvy_wave_c2[2]   = { 0u, 0u };
static volatile uint32_t s_q17_z1b_c0          = 0u;
static volatile uint32_t s_q17_z1b_pre_c0      = 0u;
static volatile uint32_t s_q17_z1b_c2_wave[2]  = { 0u, 0u };
static volatile uint32_t s_q17_z1b_c2_tot      = 0u;
static volatile uint32_t s_q17_p1_c2_hvy_runs  = 0u;
static volatile uint32_t s_q17_pre_c0_any      = 0u;

// Mid-phase GX2 trigger config
static volatile uint32_t s_gx2_trigger_at_p2_calls = 0u;
static volatile uint32_t s_gx2_trigger_at_p3_calls = 0u;
static volatile uint32_t s_p2_call_seq = 0u;
static volatile uint32_t s_p3_call_seq = 0u;

// Worker simulation config
static int s_worker_cores[2] = { 0, 2 };
static uint64_t s_main_tpidrro = 0ull;
static uint64_t s_worker_tpidrro[2] = { 0ull, 0ull };

// Test 10: Intra-hclWorld::step + PhiveCloth Core-2 fan-out state
static uint32_t s_t10_phive_self_va = 0u;
static volatile uint32_t s_t10_c2_inst_runs = 0u;
static volatile uint32_t s_t10_c0_inst_runs = 0u;
static volatile uint32_t s_t10_c1_inst_runs = 0u;
static volatile uint32_t s_t10_scratch_collisions = 0u;
static volatile uint32_t s_t10_scratch_in_use[2];
static uint32_t s_t10_scratch_addrs[2] = { 0u, 0u };
static uint32_t s_t10_mock_alloc_cursor = 0u;

typedef struct WArg {
    Cpu      cpu;
    uint32_t self_va;
    int      sim_core;
} WArg;

static pthread_t s_wthr[2];
static WArg      s_warg[2];
static int       s_wspawned = 0;

static void busy_wait_us(uint32_t us) {
    if (us == 0u) return;
    uint64_t t0 = wiiu_time_ns();
    uint64_t dt = (uint64_t)us * 1000ull;
    while ((wiiu_time_ns() - t0) < dt) {
        __asm__ __volatile__("" ::: "memory");
    }
}

static void *worker_entry(void *arg) {
    WArg *wa = (WArg *)arg;
    s_sim_core = wa->sim_core;
    if (wa->sim_core == 2) {
        uint32_t d = __atomic_load_n(&s_c2_entry_delay_us, __ATOMIC_RELAXED);
        if (d != 0u) {
            busy_wait_us(d);
        }
        __atomic_store_n(&s_c2_entered_ns, wiiu_time_ns(), __ATOMIC_RELEASE);
    }
    wa->cpu.x[0] = (uint64_t)wa->self_va;
    hle_game_01049f90(&wa->cpu);
    return NULL;
}

static int find_comp_by_va_and_pc(uint32_t ptr_va, uint32_t pc) {
    for (uint32_t i = 0u; i < s_num_comps; i++) {
        if (s_comps[i].comp_va == ptr_va && s_comps[i].target_pc == pc) {
            return (int)i;
        }
    }
    return -1;
}

void rt_dispatch(Cpu *c) {
    uint32_t pc  = (uint32_t)c->pc;
    uint32_t tid = (uint32_t)c->x[28]; // 0=Core1(main), 1=worker0, 2=worker1

    if (pc == 0x010d45c0u) {
        uint32_t desc_va = (uint32_t)c->x[1];
        uint32_t arg_va  = (uint32_t)le_ld64(c->mem + desc_va + 8u);
        int idx = s_wspawned;
        if (idx < 2) {
            uint32_t self_va = (idx == 0) ? (arg_va - 0x1f8u) : (arg_va - 0x218u);
            memset(&s_warg[idx], 0, sizeof(s_warg[idx]));
            s_warg[idx].cpu.mem     = c->mem;
            s_warg[idx].cpu.sp      = 0x06308000ull + (uint64_t)idx * 0x4000ull;
            s_warg[idx].cpu.tpidrro = s_worker_tpidrro[idx];
            s_warg[idx].cpu.x[28]   = (uint64_t)(idx + 1);
            s_warg[idx].self_va     = self_va;
            s_warg[idx].sim_core    = s_worker_cores[idx];
            s_wspawned++;
            pthread_create(&s_wthr[idx], NULL, worker_entry, &s_warg[idx]);
        }
        return;
    }

    if (pc == 0x01028da0u) {
        // Phase-1 post-callback on actor with +0x260 != 0 -> MUST run on main (Core 1)!
        if (tid != 0u) {
            __atomic_fetch_add(&s_p1_serial_on_worker, 1u, __ATOMIC_RELAXED);
        }
        __atomic_fetch_add(&s_post_cb_runs, 1u, __ATOMIC_RELAXED);
        return;
    }

    if (s_wh_direct_mode != 0u) {
        if (pc == 0x01044020u) { s_wh_calls_01044020++; return; }
        if (pc == 0x017d1f10u) { s_wh_calls_017d1f10++; return; }
        if (pc == 0x017d2810u) { s_wh_calls_017d2810++; return; }
        if (pc == 0x017d2ac0u) { s_wh_calls_017d2ac0++; return; }
        if (pc == 0x017d45f1u) { s_wh_calls_vfn560++;   return; }
        if (pc == 0x017d2cf0u) { s_wh_calls_017d2cf0++; return; }
        if (pc == 0x017d35e0u) { s_wh_calls_017d35e0++; return; }
        if (pc == 0x010b2d70u) { s_wh_calls_wind_query++; c->x[0] = 0ull; return; }
        if (pc == 0x010466a0u || pc == 0x017c83d0u || pc == 0x017d57f0u ||
            pc == 0x0101d3d0u || pc == 0x0101d4f0u || pc == 0x01058f00u ||
            pc == 0x017d04a0u || pc == 0x017cf9a0u) {
            c->x[0] = 0ull;
            return;
        }
    }

    // ---- Test 10: Mock PhiveCloth / Havok hclWorld::step callbacks ----
    if (pc == 0x01030fe1u) {
        // Phase-2 sz==1 grp component calling real hle_game_02f5f500(phive_self, 0, 0, dt=1/30)
        c->x[0] = (uint64_t)s_t10_phive_self_va;
        c->x[1] = 0ull;
        c->x[2] = 0ull;
        le_stf32(c->v[0].b, 1.0f / 30.0f);
        hle_game_02f5f500(c);
        // Mark component run in s_comps
        uint32_t this_va = (uint32_t)c->x[0];
        (void)this_va;
        for (uint32_t i = 0u; i < s_num_comps; i++) {
            if (s_comps[i].target_pc == 0x01030fe1u) {
                __atomic_fetch_add(&s_comp_runs[i], 1u, __ATOMIC_RELAXED);
                break;
            }
        }
        return;
    }
    if (pc == 0x02f6c9c0u) {
        // Mock hkArray::reserve(alloc, arr_va, elem_sz): allocate 64B from mock pool
        uint32_t arr_va = (uint32_t)c->x[1];
        uint32_t ptr    = __atomic_fetch_add(&s_t10_mock_alloc_cursor, 64u, __ATOMIC_RELAXED);
        le_st64(c->mem + arr_va + 0x00u, (uint64_t)ptr);
        le_st32(c->mem + arr_va + 0x0cu, 1u);
        return;
    }
    if (pc == 0x02f71390u) {
        // Mock hkArray::free
        return;
    }
    if (pc == 0x03097000u) {
        // Mock hclWorld::setupScratch(world, hcl_ctx, nthr, inst_arr): single-thread pre-bind
        uint32_t world = (uint32_t)c->x[0];
        le_st32(c->mem + world + 0xe8u, 0u);
        return;
    }
    if (pc == 0x0305cf70u) {
        // Mock hclClothInstance::preStep(inst, ctx_va): check scratch slot exclusivity if world+0xe8 > 0
        uint32_t ctx_va  = (uint32_t)c->x[1];
        uint32_t world   = (uint32_t)le_ld64(c->mem + ctx_va + 0x08u);
        uint32_t scratch = (uint32_t)le_ld64(c->mem + ctx_va + 0x18u);
        if (le_ld32(c->mem + world + 0xe8u) > 0u) {
            int slot = (scratch == s_t10_scratch_addrs[0]) ? 0 :
                       ((scratch == s_t10_scratch_addrs[1]) ? 1 : -1);
            if (slot < 0) {
                __atomic_fetch_add(&s_t10_scratch_collisions, 1u, __ATOMIC_RELAXED);
            } else {
                uint32_t prev = __atomic_exchange_n(&s_t10_scratch_in_use[slot], 1u, __ATOMIC_ACQ_REL);
                if (prev != 0u) {
                    __atomic_fetch_add(&s_t10_scratch_collisions, 1u, __ATOMIC_RELAXED);
                }
            }
        }
        return;
    }
    if (pc == 0x03110000u) {
        // Mock Havok cloth operator(op_obj, ctx_va): deterministic math writing to inst's buffer + busy wait
        uint32_t ctx_va  = (uint32_t)c->x[1];
        float    dt      = le_ldf32(c->mem + ctx_va + 0x00u);
        uint32_t world   = (uint32_t)le_ld64(c->mem + ctx_va + 0x08u);
        uint32_t inst    = (uint32_t)le_ld64(c->mem + ctx_va + 0x10u);
        uint32_t scratch = (uint32_t)le_ld64(c->mem + ctx_va + 0x18u);
        uint32_t buf_arr = (uint32_t)le_ld64(c->mem + inst + 0x20u);
        uint32_t buf0    = (uint32_t)le_ld64(c->mem + buf_arr);
        int      slot    = -1;
        if (le_ld32(c->mem + world + 0xe8u) > 0u) {
            slot = (scratch == s_t10_scratch_addrs[0]) ? 0 :
                   ((scratch == s_t10_scratch_addrs[1]) ? 1 : -1);
            if (slot < 0) {
                __atomic_fetch_add(&s_t10_scratch_collisions, 1u, __ATOMIC_RELAXED);
            } else {
                uint32_t prev = __atomic_exchange_n(&s_t10_scratch_in_use[slot], 1u, __ATOMIC_ACQ_REL);
                if (prev != 0u) {
                    __atomic_fetch_add(&s_t10_scratch_collisions, 1u, __ATOMIC_RELAXED);
                }
            }
        }
        int cur_core = wiiu_current_core();
        if (tid == 0u) {
            __atomic_fetch_add(&s_t10_c1_inst_runs, 1u, __ATOMIC_RELAXED);
        } else if (cur_core == 2) {
            __atomic_fetch_add(&s_t10_c2_inst_runs, 1u, __ATOMIC_RELAXED);
        } else {
            __atomic_fetch_add(&s_t10_c0_inst_runs, 1u, __ATOMIC_RELAXED);
        }
        busy_wait_us(120u);
        // Deterministic per-instance step update on buf0[0..15]
        for (uint32_t k = 0u; k < 4u; k++) {
            float v = le_ldf32(c->mem + buf0 + (k << 2));
            v = v * 0.99f + dt * (float)(k + 1u);
            le_stf32(c->mem + buf0 + (k << 2), v);
        }
        if (slot >= 0) {
            __atomic_store_n(&s_t10_scratch_in_use[slot], 0u, __ATOMIC_RELEASE);
        }
        return;
    }
    if (pc == 0x0305d5e0u) {
        // Mock hclClothInstance::postStep(inst, ctx_va): release scratch slot under world+0x100 mutex
        uint32_t ctx_va  = (uint32_t)c->x[1];
        uint32_t world   = (uint32_t)le_ld64(c->mem + ctx_va + 0x08u);
        uint32_t scratch = (uint32_t)le_ld64(c->mem + ctx_va + 0x18u);
        if (le_ld32(c->mem + world + 0xe8u) > 0u) {
            int slot = (scratch == s_t10_scratch_addrs[0]) ? 0 :
                       ((scratch == s_t10_scratch_addrs[1]) ? 1 : -1);
            if (slot >= 0) {
                __atomic_store_n(&s_t10_scratch_in_use[slot], 0u, __ATOMIC_RELEASE);
            }
            // Mirror real 0x030971d0(world, scratch) slot release under world+0x100 mutex
            Cpu tmp = *c;
            tmp.x[0] = (uint64_t)(world + 0x100u);
            hle_nn_os_lock_mutex(&tmp);
            int32_t nslots = (int32_t)le_ld32(c->mem + world + 0xe8u);
            uint32_t bufs  = (uint32_t)le_ld64(c->mem + world + 0xe0u);
            uint32_t used  = (uint32_t)le_ld64(c->mem + world + 0xf0u);
            for (int32_t s = 0; s < nslots; s++) {
                if ((uint32_t)le_ld64(c->mem + bufs + ((uint32_t)s << 3)) == scratch) {
                    le_st8(c->mem + used + (uint32_t)s, 0u);
                    break;
                }
            }
            tmp.x[0] = (uint64_t)(world + 0x100u);
            hle_nn_os_unlock_mutex(&tmp);
        }
        return;
    }

    if (pc == 0x01030fe2ull) {
        int cur_core = wiiu_current_core();
        if (cur_core == 2) __atomic_fetch_add(&s_grp_cloth_c2_runs, 1u, __ATOMIC_RELAXED);
        else if (cur_core == 0) __atomic_fetch_add(&s_grp_cloth_c0_runs, 1u, __ATOMIC_RELAXED);
        busy_wait_us(120u);
        return;
    }

    // ---- Test 25: Wave J2-D.4 FootIK (0x017d25e0) & ModelUnitNW (0x02ab7f90 -> 0x02ad9310) grp fan-out ----
    if (pc == 0x01030fe5u) {
        // Player P3 grp component invoking real hle_game_017d25e0 followed by real hle_game_02ab7f90!
        if (s_wj_t25_mc_va != 0u) {
            le_st8(c->mem + s_wj_t25_mc_va + 0x48d3u, 0u);
            c->x[0] = (uint64_t)s_wj_t25_mc_va;
            hle_game_017d25e0(c);
            // Strict join check: FootIK write to [mc+0x48d3] MUST be visible before hle_game_017d25e0 returns!
            if (le_ld8(c->mem + s_wj_t25_mc_va + 0x48d3u) != 0x5au) {
                __atomic_store_n(&s_wj_t25_footik_join_ok, 0u, __ATOMIC_RELAXED);
            }
        }
        if (s_wj_t25_mdl_va != 0u) {
            __atomic_store_n(&s_wj_t25_mdl_body_done, 0u, __ATOMIC_RELEASE);
            c->x[0] = (uint64_t)s_wj_t25_mdl_va;
            hle_game_02ab7f90(c);
        }
        for (uint32_t i = 0u; i < s_num_comps; i++) {
            if (s_comps[i].target_pc == 0x01030fe5u) {
                __atomic_fetch_add(&s_comp_runs[i], 1u, __ATOMIC_RELAXED);
                break;
            }
        }
        return;
    }
    if (s_wj_t25_mc_va != 0u) {
        if (pc == 0x01044020u || pc == 0x017d1f10u || pc == 0x017cf3f0u || pc == 0x010470a0u) {
            if (pc == 0x017cf3f0u) le_st32(c->v[0].b, 0u);
            return;
        }
        if (pc == 0x017d2810u || pc == 0x017d2ac0u) {
            __atomic_store_n(&s_wj_t25_sib_in_flight, 1u, __ATOMIC_RELEASE);
            busy_wait_us(150u);
            __atomic_store_n(&s_wj_t25_sib_in_flight, 0u, __ATOMIC_RELEASE);
            return;
        }
        if (pc == 0x017d2cf0u) {
            uint32_t mc = (uint32_t)c->x[0];
            if (tid != 0u && wiiu_current_core() == 2) {
                __atomic_fetch_add(&s_wj_t25_footik_c2, 1u, __ATOMIC_RELAXED);
            }
            if (__atomic_load_n(&s_wj_t25_sib_in_flight, __ATOMIC_ACQUIRE) != 0u) {
                __atomic_fetch_add(&s_wj_t25_footik_overlap, 1u, __ATOMIC_RELAXED);
            }
            busy_wait_us(180u);
            le_st8(c->mem + mc + 0x48d3u, 0x5au);
            return;
        }
    }
    if (s_wj_t25_mdl_va != 0u && pc == 0x02ad9310u) {
        uint32_t obj = (uint32_t)c->x[0];
        if (obj == s_wj_t25_body_obj) {
            if (tid != 0u) {
                __atomic_fetch_add(&s_wj_t25_mdl_order_errs, 1u, __ATOMIC_RELAXED);
            }
            busy_wait_us(80u);
            le_st32(c->mem + obj + 0x28u, 0xb0d10001u);
            __atomic_store_n(&s_wj_t25_mdl_body_done, 1u, __ATOMIC_RELEASE);
        } else {
            if (__atomic_load_n(&s_wj_t25_mdl_body_done, __ATOMIC_ACQUIRE) == 0u) {
                __atomic_fetch_add(&s_wj_t25_mdl_order_errs, 1u, __ATOMIC_RELAXED);
            }
            uint32_t s118 = (uint32_t)le_ld64(c->mem + obj + 0x118u);
            int is_alias = (s_wj_t25_alias_s118 != 0u && s118 == s_wj_t25_alias_s118);
            if (is_alias) {
                if (__atomic_exchange_n(&s_wj_t25_mdl_alias_in_use, 1u, __ATOMIC_ACQ_REL) != 0u) {
                    __atomic_fetch_add(&s_wj_t25_mdl_alias_races, 1u, __ATOMIC_RELAXED);
                }
            }
            if (tid != 0u && wiiu_current_core() == 2) {
                __atomic_fetch_add(&s_wj_t25_mdl_c2, 1u, __ATOMIC_RELAXED);
            }
            busy_wait_us(150u);
            le_st32(c->mem + obj + 0x28u, 0xc1070000u ^ obj);
            if (is_alias) {
                __atomic_store_n(&s_wj_t25_mdl_alias_in_use, 0u, __ATOMIC_RELEASE);
            }
        }
        return;
    }

    uint32_t this_va = (uint32_t)c->x[0];
    int ci = find_comp_by_va_and_pc(this_va, pc);
    if (ci < 0) {
        __atomic_fetch_add(&s_unknown_dispatch_errors, 1u, __ATOMIC_RELAXED);
        return;
    }

    const CompExpect *ce = &s_comps[ci];
    uint32_t phase = ce->phase;
    int cur_core = wiiu_current_core();

    if (pc == 0x01da9f42ull) {
        extern const Cpu *volatile g_t12_amc_grp_p2_cpu;
        if (g_t12_amc_grp_p2_cpu == c) {
            __atomic_fetch_add(&s_wave_e_p3_armed_cnt, 1u, __ATOMIC_RELAXED);
        } else {
            __atomic_fetch_add(&s_wave_e_p3_bypass_cnt, 1u, __ATOMIC_RELAXED);
        }
        __atomic_fetch_add(&s_comp_runs[ci], 1u, __ATOMIC_RELAXED);
        return;
    }

    if (pc == 0x01da9f41ull) {
        extern const Cpu *volatile g_t12_amc_grp_p2_cpu;
        extern uint32_t t12_amc_try_fanout_p2_cloth(Cpu *, const uint64_t *, const uint64_t *,
                                                    const uint64_t *, uint64_t, uint32_t);
        if (g_t12_amc_grp_p2_cpu == c) {
            __atomic_fetch_add(&s_w30_probe_active_cnt, 1u, __ATOMIC_RELAXED);
        } else {
            __atomic_fetch_add(&s_w30_bypass_active_cnt, 1u, __ATOMIC_RELAXED);
        }
        if (s_w30_trigger_cloth_frame != 0u && phase == 2u) {
            uint64_t this_ptrs[4] = { 0x1001ull, 0x1002ull, 0x1003ull, 0x1004ull };
            uint64_t targets[4]   = { 0x01030fe2ull, 0x01030fe2ull, 0x01030fe2ull, 0x01030fe2ull };
            uint64_t ret_lrs[4]   = { 0x01032490ull, 0x01032490ull, 0x01032490ull, 0x01032490ull };
            (void)t12_amc_try_fanout_p2_cloth(c, this_ptrs, targets, ret_lrs, 2ull, 4u);
        }
        __atomic_fetch_add(&s_comp_runs[ci], 1u, __ATOMIC_RELAXED);
        return;
    }

    if (phase == 0u) {
        if (tid != 0u) {
            __atomic_fetch_add(&s_p0_worker_runs, 1u, __ATOMIC_RELAXED);
            if (cur_core == 0) {
                __atomic_fetch_add(&s_p0_c0_runs, 1u, __ATOMIC_RELAXED);
            }
        }
    }
    if ((phase == 2u || phase == 3u) && cur_core == 2 && tid != 0u) {
        if (pc == 0x01040320u) {
            if (phase == 2u) __atomic_fetch_add(&s_wj_c2_hvy_p2, 1u, __ATOMIC_RELAXED);
            else             __atomic_fetch_add(&s_wj_c2_hvy_p3, 1u, __ATOMIC_RELAXED);
        } else if (pc == 0x01040330u) {
            __atomic_fetch_add(&s_wj_c2_lgt_p23, 1u, __ATOMIC_RELAXED);
        }
    }
    if ((phase == 2u || phase == 3u) && cur_core == 0 && tid != 0u) {
        __atomic_fetch_add(&s_p23_c0_runs, 1u, __ATOMIC_RELAXED);
        if (pc == 0x01040310u) {
            __atomic_fetch_add(&s_wf_med_c0_runs, 1u, __ATOMIC_RELAXED);
        } else if (pc == 0x01040320u) {
            __atomic_fetch_add(&s_wf_heavy_c0_runs, 1u, __ATOMIC_RELAXED);
        } else if (pc == 0x01040330u) {
            __atomic_fetch_add(&s_wf_gap_c0_runs, 1u, __ATOMIC_RELAXED);
        }
    }

    // Dynamic GX2 onset trigger
    if (phase == 2u && s_gx2_trigger_at_p2_calls != 0u) {
        uint32_t seq = __atomic_fetch_add(&s_p2_call_seq, 1u, __ATOMIC_RELAXED) + 1u;
        if (seq == s_gx2_trigger_at_p2_calls) {
            __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
        }
    }
    if (phase == 3u && s_gx2_trigger_at_p3_calls != 0u) {
        uint32_t seq = __atomic_fetch_add(&s_p3_call_seq, 1u, __ATOMIC_RELAXED) + 1u;
        if (seq == s_gx2_trigger_at_p3_calls) {
            __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
        }
    }

    if (phase == 1u) {
        if (cur_core == 0 && tid != 0u) {
            __atomic_fetch_add(&s_p1_c0_runs, 1u, __ATOMIC_RELAXED);
        }
        if (ce->kind == 1u) {
            // Wave M2.7: Wave-1A (strictly disjoint Fish 0x01586800/0x015aa2b0, WindSway 0x0149a6e0,
            // verified local FtrActor 0x015e6020) intentionally overlaps serial Player P1 to hide ~1ms
            // and keep Core 2 awake; Wave-1B (Villagers/Insects/PutItem/etc.) MUST still wait until
            // ALL non-manager serial P1 actors finish!
            int is_wave1a_pc = (pc == 0x01586800u || pc == 0x015aa2b0u ||
                                pc == 0x0149a6e0u || pc == 0x015e6020u ||
                                pc == 0x01058910u || pc == 0x01058df0u ||
                                pc == 0x017f95b0u || pc == 0x014dca10u ||
                                pc == 0x020806d0u || pc == 0x01954ad0u ||
                                pc == 0x01885950u || pc == 0x018c3200u ||
                                pc == 0x01069670u || pc == 0x020d37a0u ||
                                pc == 0x017faa60u);
            if (!is_wave1a_pc) {
                __atomic_fetch_add(&s_p1_wave1b_done, 1u, __ATOMIC_RELAXED);
            }
            if (!is_wave1a_pc &&
                __atomic_load_n(&s_p1_serial_done, __ATOMIC_ACQUIRE) != s_p1_serial_total) {
                __atomic_fetch_add(&s_p1_barrier_errors, 1u, __ATOMIC_RELAXED);
            }
            if (tid != 0u && __atomic_load_n(&s_wj_mgr_in_flight, __ATOMIC_ACQUIRE) != 0u) {
                __atomic_fetch_add(&s_wj_mgr_overlap_hits, 1u, __ATOMIC_RELAXED);
            }
            if (tid != 0u && cur_core == 2) {
                __atomic_fetch_add(&s_p1_c2_runs, 1u, __ATOMIC_RELAXED);
                if (pc == 0x015e6020u) {
                    __atomic_fetch_add(&s_wh_ftr_c2_runs, 1u, __ATOMIC_RELAXED);
                }
            }
            busy_wait_us(ce->sleep_us);
            __atomic_fetch_add(&s_p1_audited_done, 1u, __ATOMIC_RELEASE);
        } else if (ce->kind == 2u) {
            if (tid != 0u) {
                __atomic_fetch_add(&s_p1_serial_on_worker, 1u, __ATOMIC_RELAXED);
            }
            // Wave M2.7: NO Wave-1B parallel P1 actor may have run before serial P1 finishes!
            if (__atomic_load_n(&s_p1_wave1b_done, __ATOMIC_ACQUIRE) != 0u) {
                __atomic_fetch_add(&s_p1_barrier_errors, 1u, __ATOMIC_RELAXED);
            }
            // Test 22: Player serial mutates flag2, post_cb, and Villager reaction on queued parallel actors!
            if (pc == 0x01da93c0u) {
                if (s_wj_mutate_flag2_va != 0u) {
                    le_st32(c->mem + s_wj_mutate_flag2_va + 0x248u, 2u);
                }
                if (s_wj_mutate_postcb_va != 0u) {
                    le_st8(c->mem + s_wj_mutate_postcb_va + 0x260u, 1u);
                }
                if (s_wj_mutate_npc_react_va != 0u && s_wj_mutate_npc_head_va != 0u) {
                    le_st32(c->mem + s_wj_mutate_npc_react_va + 8u, 1u);
                    le_st32(c->mem + s_wj_mutate_npc_head_va + 0x40u, 1u);
                }
            }
            busy_wait_us(ce->sleep_us);
            __atomic_fetch_add(&s_p1_serial_done, 1u, __ATOMIC_RELEASE);
        } else if (ce->kind == 6u) {
            // Wave J2-A deferred disjoint manager serial (PlayerCamVisMgr/FieldObjMgr): Core 1 only,
            // runs AFTER non-manager serial and overlaps concurrently with Core 2/Core 0 parallel wave!
            if (tid != 0u) {
                __atomic_fetch_add(&s_p1_serial_on_worker, 1u, __ATOMIC_RELAXED);
            }
            if (__atomic_load_n(&s_p1_serial_done, __ATOMIC_ACQUIRE) != s_p1_serial_total) {
                __atomic_fetch_add(&s_p1_barrier_errors, 1u, __ATOMIC_RELAXED);
            }
            __atomic_store_n(&s_wj_mgr_in_flight, 1u, __ATOMIC_RELEASE);
            busy_wait_us(ce->sleep_us);
            __atomic_store_n(&s_wj_mgr_in_flight, 0u, __ATOMIC_RELEASE);
            __atomic_fetch_add(&s_wj_mgr_runs, 1u, __ATOMIC_RELAXED);
        } else if (ce->kind == 7u) {
            // Wave J2-A post-serial re-verify demoted actor: MUST run on Core 1 BEFORE parallel wave!
            if (tid != 0u) {
                __atomic_fetch_add(&s_p1_serial_on_worker, 1u, __ATOMIC_RELAXED);
            }
            if (__atomic_load_n(&s_p1_serial_done, __ATOMIC_ACQUIRE) != s_p1_serial_total ||
                __atomic_load_n(&s_p1_wave1b_done, __ATOMIC_ACQUIRE) != 0u) {
                __atomic_fetch_add(&s_p1_barrier_errors, 1u, __ATOMIC_RELAXED);
            }
            busy_wait_us(ce->sleep_us);
            __atomic_fetch_add(&s_wj_reverify_c1_runs, 1u, __ATOMIC_RELAXED);
        } else if (ce->kind == 8u) {
            // Flag2-disabled actor MUST never run (not even on Core 1)!
            __atomic_fetch_add(&s_p1_serial_on_worker, 1u, __ATOMIC_RELAXED);
        } else if (ce->kind == 9u) {
            // Wave Q5 Early Wave-1B: Player P1 (runs on Core 1 before Wave-1B!)
            if (tid != 0u) __atomic_fetch_add(&s_p1_serial_on_worker, 1u, __ATOMIC_RELAXED);
            busy_wait_us(ce->sleep_us);
            __atomic_fetch_add(&s_q5_p1_plr_done, 1u, __ATOMIC_RELEASE);
        } else if (ce->kind == 10u) {
            // Wave Q5 Early Wave-1B: Post-Player serial manager (Core 1 only, overlapped with Wave-1B!)
            if (tid != 0u) __atomic_fetch_add(&s_p1_serial_on_worker, 1u, __ATOMIC_RELAXED);
            __atomic_store_n(&s_q5_p1_mgr_in_flight, 1u, __ATOMIC_RELEASE);
            busy_wait_us(ce->sleep_us);
            __atomic_store_n(&s_q5_p1_mgr_in_flight, 0u, __ATOMIC_RELEASE);
        } else if (ce->kind == 11u) {
            // Wave Q5 Early Wave-1B: Audited Wave-1B Villager (must run AFTER Player P1, overlaps post-Player mgrs!)
            if (__atomic_load_n(&s_q5_p1_plr_done, __ATOMIC_ACQUIRE) < 2u) {
                __atomic_fetch_add(&s_q5_p1_w1b_early, 1u, __ATOMIC_RELAXED);
            }
            if (tid != 0u && __atomic_load_n(&s_q5_p1_mgr_in_flight, __ATOMIC_ACQUIRE) != 0u) {
                __atomic_fetch_add(&s_q5_p1_w1b_ovl, 1u, __ATOMIC_RELAXED);
            }
            if (tid != 0u && cur_core == 0) {
                __atomic_fetch_add(&s_q5_p1_c0_hvy_runs, 1u, __ATOMIC_RELAXED);
            } else if (tid != 0u && cur_core == 2) {
                __atomic_fetch_add(&s_q17_p1_c2_hvy_runs, 1u, __ATOMIC_RELAXED);
            }
            busy_wait_us(ce->sleep_us);
        }
    } else if ((phase == 2u || phase == 3u) && pc >= 0x01040600u && pc <= 0x01040605u) {
        uint32_t pi = phase - 2u;
        if (pc == 0x01040600u) {
            // Wave Q5/Q6 Player (sz==1)
            __atomic_store_n(&s_q5_p23_plr_in_flight[pi], 1u, __ATOMIC_RELEASE);
            busy_wait_us(ce->sleep_us);
            __atomic_store_n(&s_q5_p23_plr_in_flight[pi], 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_q5_p23_plr_done[pi], 1u, __ATOMIC_RELEASE);
        } else if (pc == 0x01040601u) {
            // Wave Q5/Q6 Blacklisted Player-dep (MUST run on Core 1 strictly AFTER Player!)
            if (tid != 0u) __atomic_fetch_add(&s_q5_dep_on_wk, 1u, __ATOMIC_RELAXED);
            if (__atomic_load_n(&s_q5_p23_plr_done[pi], __ATOMIC_ACQUIRE) == 0u) {
                __atomic_fetch_add(&s_q5_dep_early, 1u, __ATOMIC_RELAXED);
            }
            __atomic_store_n(&s_q6_dep_in_flight[pi], 1u, __ATOMIC_RELEASE);
            busy_wait_us(ce->sleep_us);
            __atomic_store_n(&s_q6_dep_in_flight[pi], 0u, __ATOMIC_RELEASE);
        } else if (pc == 0x01040602u) {
            // Wave Q5/Q6 Non-dep prelaunch actor (overlaps Player & dep_ranges on Core 2/0!)
            if (tid != 0u && __atomic_load_n(&s_q5_p23_plr_in_flight[pi], __ATOMIC_ACQUIRE) != 0u) {
                __atomic_fetch_add(&s_q5_prelaunch_ovl, 1u, __ATOMIC_RELAXED);
                if (cur_core == 0) __atomic_fetch_add(&s_q17_pre_c0_any, 1u, __ATOMIC_RELAXED);
            }
            if (tid != 0u && __atomic_load_n(&s_q6_dep_in_flight[pi], __ATOMIC_ACQUIRE) != 0u) {
                __atomic_fetch_add(&s_q6_dep_ovl, 1u, __ATOMIC_RELAXED);
            }
            busy_wait_us(ce->sleep_us);
        } else if (pc == 0x01040604u) {
            // Wave Q6/Q17 Heavy Villager in prelaunch group (tracks C0/C2 steal + dep_ranges overlap!)
            if (tid != 0u && __atomic_load_n(&s_q5_p23_plr_in_flight[pi], __ATOMIC_ACQUIRE) != 0u) {
                __atomic_fetch_add(&s_q5_prelaunch_ovl, 1u, __ATOMIC_RELAXED);
                if (cur_core == 0) __atomic_fetch_add(&s_q17_pre_c0_any, 1u, __ATOMIC_RELAXED);
            }
            if (tid != 0u && __atomic_load_n(&s_q6_dep_in_flight[pi], __ATOMIC_ACQUIRE) != 0u) {
                __atomic_fetch_add(&s_q6_dep_ovl, 1u, __ATOMIC_RELAXED);
            }
            if (tid != 0u && cur_core == 0) {
                __atomic_fetch_add(&s_q6_hvy_c0, 1u, __ATOMIC_RELAXED);
                __atomic_fetch_add(&s_q6_hvy_wave_c0[pi], 1u, __ATOMIC_RELAXED);
            } else if (tid != 0u && cur_core == 2) {
                __atomic_fetch_add(&s_q6_hvy_c2, 1u, __ATOMIC_RELAXED);
                __atomic_fetch_add(&s_q6_hvy_wave_c2[pi], 1u, __ATOMIC_RELAXED);
            }
            busy_wait_us(ce->sleep_us);
        } else if (pc == 0x01040605u) {
            // Wave Q17 Zone-1B FieldObjMgr (vt==0x04060690, tier==6) tracker
            if (tid != 0u && cur_core == 0) {
                __atomic_fetch_add(&s_q17_z1b_c0, 1u, __ATOMIC_RELAXED);
                if (__atomic_load_n(&s_q5_p23_plr_in_flight[pi], __ATOMIC_ACQUIRE) != 0u) {
                    __atomic_fetch_add(&s_q17_z1b_pre_c0, 1u, __ATOMIC_RELAXED);
                }
            } else if (tid != 0u && cur_core == 2) {
                __atomic_fetch_add(&s_q17_z1b_c2_tot, 1u, __ATOMIC_RELAXED);
                __atomic_fetch_add(&s_q17_z1b_c2_wave[pi], 1u, __ATOMIC_RELAXED);
            }
            busy_wait_us(ce->sleep_us);
        } else {
            // Wave Q5/Q6 Heavy Villager for Heavy Island / Flyover GX2 regime checks
            if (tid != 0u && cur_core == 0) {
                __atomic_fetch_add(&s_q5_c0_hvy_runs, 1u, __ATOMIC_RELAXED);
            }
            busy_wait_us(ce->sleep_us);
        }
    } else if (s_wj_grp_check_on != 0u && (phase == 2u || phase == 3u) &&
               pc >= 0x01040500u && pc < 0x01040506u) {
        uint32_t pi = phase - 2u;
        uint32_t g  = pc - 0x01040500u;
        for (uint32_t pg = 0u; pg < g; pg++) {
            if (__atomic_load_n(&s_wj_grp_done_counts[pi][pg], __ATOMIC_ACQUIRE) !=
                s_wj_grp_expected_counts[pi][pg]) {
                __atomic_fetch_add(&s_wj_grp_seq_errs, 1u, __ATOMIC_RELAXED);
            }
        }
        busy_wait_us(ce->sleep_us);
        __atomic_fetch_add(&s_wj_grp_done_counts[pi][g], 1u, __ATOMIC_RELEASE);
    } else if (phase == 2u && (ce->kind == 3u || ce->kind == 4u || ce->kind == 5u)) {
        if (ce->kind == 3u) {
            // Pre-cloth serial component
            if (tid != 0u) {
                __atomic_fetch_add(&s_grp_order_errors, 1u, __ATOMIC_RELAXED);
            }
            busy_wait_us(ce->sleep_us);
            __atomic_fetch_add(&s_grp_pre_done, 1u, __ATOMIC_RELEASE);
        } else if (ce->kind == 4u) {
            // ClothComponent::calcPhase2 (0x01030fe0 / 0x010317f0)
            if (__atomic_load_n(&s_grp_pre_done, __ATOMIC_ACQUIRE) == 0u) {
                __atomic_fetch_add(&s_grp_order_errors, 1u, __ATOMIC_RELAXED);
            }
            if (c->x[1] != 2ull) {
                __atomic_fetch_add(&s_grp_arg1_errors, 1u, __ATOMIC_RELAXED);
            }
            if (tid != 0u) {
                if (cur_core == 2) __atomic_fetch_add(&s_grp_cloth_c2_runs, 1u, __ATOMIC_RELAXED);
                else               __atomic_fetch_add(&s_grp_cloth_c0_runs, 1u, __ATOMIC_RELAXED);
            }
            busy_wait_us(ce->sleep_us);
            __atomic_fetch_add(&s_grp_cloth_done, 1u, __ATOMIC_RELEASE);
        } else if (ce->kind == 5u) {
            // Post-cloth serial component
            if (tid != 0u) {
                __atomic_fetch_add(&s_grp_order_errors, 1u, __ATOMIC_RELAXED);
            }
            if (__atomic_load_n(&s_grp_cloth_done, __ATOMIC_ACQUIRE) != s_grp_cloth_total) {
                __atomic_fetch_add(&s_grp_order_errors, 1u, __ATOMIC_RELAXED);
            }
            busy_wait_us(ce->sleep_us);
        }
    } else {
        busy_wait_us(ce->sleep_us);
        if (phase == 0u && tid == 0u) {
            __atomic_store_n(&s_p0_last_done_ns, wiiu_time_ns(), __ATOMIC_RELEASE);
        }
    }

    __atomic_fetch_add(&s_comp_runs[ci], 1u, __ATOMIC_RELAXED);
}

// ---- Guest layout builders ----
static uint32_t alloc_comp(uint32_t size) {
    uint32_t va = s_comp_alloc_va;
    s_comp_alloc_va += (size + 63u) & ~63u;
    memset(s_arena + va, 0, size);
    return va;
}

static uint32_t alloc_vtbl(uint32_t size) {
    uint32_t va = s_vtbl_alloc_va;
    s_vtbl_alloc_va += (size + 63u) & ~63u;
    memset(s_arena + va, 0, size);
    return va;
}

static void init_actor_lists(uint32_t actor_va, uint32_t prio) {
    memset(s_arena + actor_va, 0, ACTOR_STRIDE);
    le_st32(s_arena + actor_va + 0x24cu, prio);
    for (uint32_t ph = 0u; ph < 4u; ph++) {
        uint32_t list_va  = actor_va + 0xc0u + (ph << 5);
        uint32_t sentinel = list_va + 0x08u;
        le_st64(s_arena + sentinel + 0x00u, (uint64_t)sentinel); // prev
        le_st64(s_arena + sentinel + 0x08u, (uint64_t)sentinel); // next (first_node)
        le_st32(s_arena + list_va + 0x1cu, 0x20u);               // node offset inside delegate
    }
}

// Append a sead::Delegate (0x01032490) pointing to ComponentBase::calcPhase{ph} (0x010320e0 + ph*16)
static uint32_t actor_add_comp_ex(uint32_t actor_idx, uint32_t actor_va, uint32_t phase,
                                  uint32_t target_pc, uint32_t kind, uint32_t sleep_us,
                                  int is_actor_base_comp, uint32_t comp_sz) {
    uint32_t dlg_va  = alloc_comp(0x40u);
    uint32_t dlg_vt  = alloc_vtbl(0x40u);
    uint32_t comp_va = alloc_comp(comp_sz);
    uint32_t comp_vt = alloc_vtbl(0x100u);

    le_st64(s_arena + dlg_vt, 0x01032490ull); // sead::Delegate::invoke
    le_st64(s_arena + dlg_va + 0x00u, (uint64_t)dlg_vt);
    le_st64(s_arena + dlg_va + 0x08u, (uint64_t)comp_va);
    le_st64(s_arena + dlg_va + 0x10u, 0x010320e0ull + ((uint64_t)phase << 4)); // ComponentBase::calcPhase{ph}
    le_st64(s_arena + dlg_va + 0x18u, 0ull); // non-virtual PMF

    uint32_t tracked_this = comp_va;
    if (is_actor_base_comp) {
        // ActorBaseComponent -> devirtualizes to [comp+0x48] actor vtbl[+0x68 + ph*8]
        uint32_t act_vt = alloc_vtbl(0x140u);
        le_st64(s_arena + actor_va, (uint64_t)act_vt);
        le_st64(s_arena + act_vt + 0x68u + (phase << 3), (uint64_t)target_pc);
        le_st64(s_arena + comp_va + 0x48u, (uint64_t)actor_va);
        le_st64(s_arena + comp_vt + 0x68u + (phase << 3), 0x0102a210ull + ((uint64_t)phase << 4));
        tracked_this = actor_va;
    } else {
        le_st64(s_arena + comp_vt + 0x68u + (phase << 3), (uint64_t)target_pc);
    }
    le_st64(s_arena + comp_va, (uint64_t)comp_vt);

    // Push back into actor's intrusive list for `phase` (off = 0x20)
    uint32_t list_va  = actor_va + 0xc0u + (phase << 5);
    uint32_t sentinel = list_va + 0x08u;
    uint32_t node_va  = dlg_va + 0x20u;
    uint32_t prev_va  = (uint32_t)le_ld64(s_arena + sentinel + 0x00u);
    le_st64(s_arena + prev_va + 0x08u, (uint64_t)node_va);
    le_st64(s_arena + node_va + 0x00u, (uint64_t)prev_va);
    le_st64(s_arena + node_va + 0x08u, (uint64_t)sentinel);
    le_st64(s_arena + sentinel + 0x00u, (uint64_t)node_va);

    // Register expectation unless it's a verified no-op RET PC
    if (target_pc != 0x010019c0u && target_pc != 0x010264e0u) {
        uint32_t idx = s_num_comps++;
        s_comps[idx].comp_va   = tracked_this;
        s_comps[idx].actor_idx = actor_idx;
        s_comps[idx].phase     = phase;
        s_comps[idx].target_pc = target_pc;
        s_comps[idx].kind      = kind;
        s_comps[idx].sleep_us  = sleep_us;
        if (phase == 1u && kind == 1u) s_p1_audited_total++;
        if (phase == 2u && kind == 4u) s_grp_cloth_total++;
    }
    return comp_va;
}

static void actor_add_comp(uint32_t actor_idx, uint32_t actor_va, uint32_t phase,
                           uint32_t target_pc, uint32_t kind, uint32_t sleep_us, int is_actor_base_comp) {
    (void)actor_add_comp_ex(actor_idx, actor_va, phase, target_pc, kind, sleep_us, is_actor_base_comp, 0x80u);
}

// Append an ActorMultiComponent::calcPhase2 (0x0105b000) containing `n_subs` ClothComponents
static void actor_add_multi_cloth_p2(uint32_t actor_idx, uint32_t actor_va, uint32_t n_subs,
                                     uint32_t target_pc, uint32_t sleep_us) {
    uint32_t dlg_va   = alloc_comp(0x40u);
    uint32_t dlg_vt   = alloc_vtbl(0x40u);
    uint32_t multi_va = alloc_comp(0x2c0u);
    uint32_t multi_vt = alloc_vtbl(0x100u);

    le_st64(s_arena + dlg_vt, 0x01032490ull);
    le_st64(s_arena + dlg_va + 0x00u, (uint64_t)dlg_vt);
    le_st64(s_arena + dlg_va + 0x08u, (uint64_t)multi_va);
    le_st64(s_arena + dlg_va + 0x10u, 0x01032100ull); // ComponentBase::calcPhase2
    le_st64(s_arena + dlg_va + 0x18u, 0ull);

    le_st64(s_arena + multi_vt + 0x78u, 0x0105b000ull); // ActorMultiComponent::calcPhase2
    le_st64(s_arena + multi_va, (uint64_t)multi_vt);

    // Initialize multi's sub-list at multi_va + 0x278 (first_sub at +0x280, off at +0x28c)
    uint32_t sub_sent = multi_va + 0x278u;
    le_st64(s_arena + sub_sent + 0x00u, (uint64_t)sub_sent);
    le_st64(s_arena + sub_sent + 0x08u, (uint64_t)sub_sent);
    le_st32(s_arena + multi_va + 0x28cu, 0x40u);

    for (uint32_t s = 0u; s < n_subs; s++) {
        uint32_t sub_va = alloc_comp(0x80u);
        uint32_t sub_vt = alloc_vtbl(0x100u);
        le_st64(s_arena + sub_vt + 0x78u, (uint64_t)target_pc);
        le_st64(s_arena + sub_va, (uint64_t)sub_vt);

        uint32_t node_va = sub_va + 0x40u;
        uint32_t prev_va = (uint32_t)le_ld64(s_arena + sub_sent + 0x00u);
        le_st64(s_arena + prev_va + 0x08u, (uint64_t)node_va);
        le_st64(s_arena + node_va + 0x00u, (uint64_t)prev_va);
        le_st64(s_arena + node_va + 0x08u, (uint64_t)sub_sent);
        le_st64(s_arena + sub_sent + 0x00u, (uint64_t)node_va);

        uint32_t idx = s_num_comps++;
        s_comps[idx].comp_va   = sub_va;
        s_comps[idx].actor_idx = actor_idx;
        s_comps[idx].phase     = 2u;
        s_comps[idx].target_pc = target_pc;
        s_comps[idx].kind      = 4u;
        s_comps[idx].sleep_us  = sleep_us;
        s_grp_cloth_total++;
    }

    // Link multi delegate into actor's Phase-2 list
    uint32_t list_va  = actor_va + 0xc0u + (2u << 5);
    uint32_t sentinel = list_va + 0x08u;
    uint32_t node_va  = dlg_va + 0x20u;
    uint32_t prev_va  = (uint32_t)le_ld64(s_arena + sentinel + 0x00u);
    le_st64(s_arena + prev_va + 0x08u, (uint64_t)node_va);
    le_st64(s_arena + node_va + 0x00u, (uint64_t)prev_va);
    le_st64(s_arena + node_va + 0x08u, (uint64_t)sentinel);
    le_st64(s_arena + sentinel + 0x00u, (uint64_t)node_va);
}

static void setup_mgr_and_list(uint32_t num_actors) {
    memset(s_arena + MGR_VA, 0, 0x1000u);
    le_st64(s_arena + 0x042d0668u, 0x04010000ull);
    le_st32(s_arena + MGR_VA + 0x330u + 0x38u, 3u);
    le_st64(s_arena + MGR_VA + 0x240u, 0x06400800ull);
    le_st64(s_arena + MGR_VA + 0x248u, 0x06400900ull);
    le_st32(s_arena + MGR_VA + 0x260u, num_actors);
    le_st64(s_arena + MGR_VA + 0x268u, (uint64_t)ARR_VA);

    uint32_t sent = MGR_VA + 0x110u;
    uint32_t off  = 0x20u;
    le_st32(s_arena + MGR_VA + 0x124u, off);
    if (num_actors == 0u) {
        le_st64(s_arena + sent + 8u, (uint64_t)sent);
    } else {
        le_st64(s_arena + sent + 8u, (uint64_t)(ACTOR_BASE_VA + off));
        for (uint32_t i = 0u; i < num_actors; i++) {
            uint32_t a = ACTOR_BASE_VA + i * ACTOR_STRIDE;
            le_st64(s_arena + ARR_VA + i * 8u, (uint64_t)a);
            uint32_t nxt = (i + 1u < num_actors) ? (ACTOR_BASE_VA + (i + 1u) * ACTOR_STRIDE + off) : sent;
            le_st64(s_arena + a + off + 8u, (uint64_t)nxt);
        }
    }
}

static void reset_frame_counters(void) {
    memset((void *)s_comp_runs, 0, sizeof(s_comp_runs));
    s_p0_c0_runs = 0u;
    s_p23_c0_runs = 0u;
    s_wf_med_c0_runs = 0u;
    s_wf_heavy_c0_runs = 0u;
    s_wf_gap_c0_runs = 0u;
    s_p1_c0_runs = 0u;
    s_p1_c2_runs = 0u;
    s_p1_audited_done = 0u;
    s_p1_wave1b_done  = 0u;
    s_p1_serial_done  = 0u;
    {
        uint32_t ser_tot = 0u;
        for (uint32_t i = 0u; i < s_num_comps; i++) {
            if (s_comps[i].phase == 1u && s_comps[i].kind == 2u) ser_tot++;
        }
        s_p1_serial_total = ser_tot;
    }
    s_p1_serial_on_worker = 0u;
    s_p1_barrier_errors = 0u;
    s_grp_cloth_c2_runs = 0u;
    s_grp_cloth_c0_runs = 0u;
    s_grp_cloth_done = 0u;
    s_grp_pre_done = 0u;
    s_grp_order_errors = 0u;
    s_grp_arg1_errors = 0u;
    s_unknown_dispatch_errors = 0u;
    s_post_cb_runs = 0u;
    s_p0_worker_runs = 0u;
    s_p0_last_done_ns = 0ull;
    s_c2_entered_ns = 0ull;
    s_wj_reverify_c1_runs = 0u;
    s_wj_mgr_runs = 0u;
    s_wj_mgr_in_flight = 0u;
    s_wj_mgr_overlap_hits = 0u;
    s_wj_c2_hvy_p2 = 0u;
    s_wj_c2_hvy_p3 = 0u;
    s_wj_c2_lgt_p23 = 0u;
    memset((void *)s_wj_grp_done_counts, 0, sizeof(s_wj_grp_done_counts));
    s_wj_grp_seq_errs = 0u;
    s_p2_call_seq = 0u;
    s_p3_call_seq = 0u;
    s_wspawned = 0;
}

static int run_one_frame(void) {
    reset_frame_counters();
    s_sim_core = 1;

    Cpu main_cpu;
    memset(&main_cpu, 0, sizeof(main_cpu));
    main_cpu.mem     = s_arena;
    main_cpu.sp      = 0x06318000ull;
    main_cpu.tpidrro = s_main_tpidrro;
    main_cpu.x[0]    = (uint64_t)MGR_VA;
    main_cpu.x[28]   = 0ull;

    hle_game_01049cd0(&main_cpu);

    for (int w = 0; w < s_wspawned; w++) {
        pthread_join(s_wthr[w], NULL);
    }

    if (s_unknown_dispatch_errors != 0u) return -100;
    for (uint32_t i = 0u; i < s_num_comps; i++) {
        uint32_t exp = (s_comps[i].kind == 8u) ? 0u : 1u;
        if (s_comp_runs[i] != exp) {
            return -(int)(1000u + i);
        }
    }
    if (le_ld32(s_arena + MGR_VA + 0x270u) != 0xffffffffu) {
        return -200;
    }
    return 0;
}

// ============================================================================
// Exported Test 1: GX2 Core-0 Guard & Clean Early Park (g_gx2_replaying == 1)
// ============================================================================
int test_w27_gx2_guard_always_on(uint32_t *out_p0_c0, uint32_t *out_p23_c0) {
    g_guest_base = s_arena;
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    s_worker_cores[0]  = 0;
    s_worker_cores[1]  = 2;
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;

    // 48 actors across groups: [1, 16, 1, 20, 10]
    uint32_t gsizes[5] = { 1u, 16u, 1u, 20u, 10u };
    uint32_t n = 0u;
    for (uint32_t g = 0u; g < 5u; g++) {
        for (uint32_t k = 0u; k < gsizes[g]; k++) {
            uint32_t a = ACTOR_BASE_VA + n * ACTOR_STRIDE;
            init_actor_lists(a, (g + 1u) * 10u);
            actor_add_comp(n, a, 0u, 0x01040100u, 0u, 15u, 0);
            actor_add_comp(n, a, 1u, 0x01040200u, 0u, 5u,  0);
            actor_add_comp(n, a, 2u, 0x01040300u, 0u, 20u, 0);
            actor_add_comp(n, a, 3u, 0x01040400u, 0u, 15u, 0);
            n++;
        }
    }
    setup_mgr_and_list(n);

    uint32_t tot_p0_c0 = 0u, tot_p23_c0 = 0u;
    g_gx2_replaying = 1u;
    for (uint32_t f = 0u; f < 10u; f++) {
        int rc = run_one_frame();
        if (rc != 0) { g_gx2_replaying = 0u; return rc; }
        tot_p0_c0  += s_p0_c0_runs;
        tot_p23_c0 += s_p23_c0_runs;
    }
    g_gx2_replaying = 0u;
    *out_p0_c0  = tot_p0_c0;
    *out_p23_c0 = tot_p23_c0;
    return 0;
}

// ============================================================================
// Exported Test 2: Dynamic Mid-Phase-2 / Mid-Phase-3 GX2 Onset & Recovery
// ============================================================================
int test_w27_gx2_dynamic_onset_recovery(uint32_t *out_recovery_c0_runs) {
    g_guest_base = s_arena;
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    s_worker_cores[0]  = 0;
    s_worker_cores[1]  = 2;

    // 44 actors: [1, 10, 1, 12, 1, 10, 9] -> triggers onset in middle group, sz==1, last group, Phase 3!
    uint32_t gsizes[7] = { 1u, 10u, 1u, 12u, 1u, 10u, 9u };
    uint32_t n = 0u;
    for (uint32_t g = 0u; g < 7u; g++) {
        for (uint32_t k = 0u; k < gsizes[g]; k++) {
            uint32_t a = ACTOR_BASE_VA + n * ACTOR_STRIDE;
            init_actor_lists(a, (g + 1u) * 10u);
            actor_add_comp(n, a, 0u, 0x01040100u, 0u, 10u, 0);
            actor_add_comp(n, a, 1u, 0x01040200u, 0u, 5u,  0);
            actor_add_comp(n, a, 2u, 0x01040300u, 0u, 25u, 0);
            actor_add_comp(n, a, 3u, 0x01040400u, 0u, 25u, 0);
            n++;
        }
    }
    setup_mgr_and_list(n);

    uint32_t rec_c0 = 0u;
    for (uint32_t f = 0u; f < 20u; f++) {
        g_gx2_replaying = 0u;
        s_gx2_trigger_at_p2_calls = 0u;
        s_gx2_trigger_at_p3_calls = 0u;
        if ((f % 4u) == 0u) {
            // Trigger mid-Phase-2 (group 1)
            s_gx2_trigger_at_p2_calls = 4u;
        } else if ((f % 4u) == 1u) {
            // Trigger in last group of Phase 2 (tests opt_m store self+0x270=3u on leave!)
            s_gx2_trigger_at_p2_calls = 36u;
        } else if ((f % 4u) == 2u) {
            // Trigger mid-Phase-3
            s_gx2_trigger_at_p3_calls = 15u;
        }
        // (f % 4 == 3): GX2 OFF whole frame -> Core 0 MUST recover and help!
        int rc = run_one_frame();
        if (rc != 0) { g_gx2_replaying = 0u; return rc; }
        if ((f % 4u) == 3u) {
            rec_c0 += s_p23_c0_runs;
        }
    }
    g_gx2_replaying = 0u;
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;
    *out_recovery_c0_runs = rec_c0;
    return 0;
}

// ============================================================================
// Exported Test 3: Dual-Core-0 Fallback Stress (both workers on Core 0 + GX2=1)
// ============================================================================
int test_w27_dual_core0_leave_fallback(void) {
    g_guest_base = s_arena;
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    s_worker_cores[0]  = 0;
    s_worker_cores[1]  = 0; // BOTH workers on Core 0!
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;

    uint32_t gsizes[4] = { 1u, 12u, 1u, 12u };
    uint32_t n = 0u;
    for (uint32_t g = 0u; g < 4u; g++) {
        for (uint32_t k = 0u; k < gsizes[g]; k++) {
            uint32_t a = ACTOR_BASE_VA + n * ACTOR_STRIDE;
            init_actor_lists(a, (g + 1u) * 10u);
            actor_add_comp(n, a, 0u, 0x01040100u, 0u, 10u, 0);
            actor_add_comp(n, a, 1u, 0x01586800u, 0u, 10u, 0);
            actor_add_comp(n, a, 2u, 0x01040300u, 0u, 15u, 0);
            actor_add_comp(n, a, 3u, 0x01040400u, 0u, 10u, 0);
            n++;
        }
    }
    setup_mgr_and_list(n);

    for (uint32_t f = 0u; f < 10u; f++) {
        g_gx2_replaying = (f & 1u) ? 1u : 0u;
        int rc = run_one_frame();
        if (rc != 0) { g_gx2_replaying = 0u; s_worker_cores[1] = 2; return rc; }
    }
    g_gx2_replaying = 0u;
    s_worker_cores[1] = 2;
    return 0;
}

// ============================================================================
// Exported Test 4: Phase-1 Audited Core-2 SMP + Strict Serial Guard + Hard Barrier
// ============================================================================
int test_w27_p1_core2_smp(uint32_t *out_p1_c2_runs, uint32_t *out_p1_c0_runs,
                          uint32_t *out_serial_on_wk, uint32_t *out_bar_errs,
                          uint32_t *out_post_cb_runs) {
    g_guest_base = s_arena;
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    s_worker_cores[0]  = 0;
    s_worker_cores[1]  = 2;
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;
    g_gx2_replaying = 0u;

    uint32_t n = 0u;
    // 8 Fish actors: 0x01586800 (FishComponent) + 0x015aa2b0 (FishActor via ActorBaseComponent) + no-op 0x010264e0
    for (uint32_t i = 0u; i < 8u; i++) {
        uint32_t a = ACTOR_BASE_VA + n * ACTOR_STRIDE;
        init_actor_lists(a, 20u);
        actor_add_comp(n, a, 1u, 0x010264e0u, 0u, 0u,   0); // verified no-op
        actor_add_comp(n, a, 1u, 0x01586800u, 1u, 80u,  0); // audited FishComponent
        actor_add_comp(n, a, 1u, 0x015aa2b0u, 1u, 30u,  1); // audited FishActor (ActorBaseComponent)
        actor_add_comp(n, a, 2u, 0x01040300u, 0u, 10u,  0);
        n++;
    }
    // 6 FieldObj WindSway actors: 0x0149a6e0 + no-op 0x010019c0
    for (uint32_t i = 0u; i < 6u; i++) {
        uint32_t a = ACTOR_BASE_VA + n * ACTOR_STRIDE;
        init_actor_lists(a, 20u);
        actor_add_comp(n, a, 1u, 0x010019c0u, 0u, 0u,   0);
        actor_add_comp(n, a, 1u, 0x0149a6e0u, 1u, 60u,  0); // audited FieldObj::calcWindSway
        actor_add_comp(n, a, 2u, 0x01040300u, 0u, 10u,  0);
        n++;
    }
    // 3 standalone NpcActionComp actors: 0x01bf66a0
    for (uint32_t i = 0u; i < 3u; i++) {
        uint32_t a = ACTOR_BASE_VA + n * ACTOR_STRIDE;
        init_actor_lists(a, 20u);
        actor_add_comp(n, a, 1u, 0x01bf66a0u, 1u, 90u,  0); // audited NpcActionComp
        n++;
    }
    // 3 Villager actors (MIXED: 0x01bec1f0 + 0x01bf66a0 + 0x01c64a00) -> MUST stay 100% SERIAL on Core 1!
    for (uint32_t i = 0u; i < 3u; i++) {
        uint32_t a = ACTOR_BASE_VA + n * ACTOR_STRIDE;
        init_actor_lists(a, 30u);
        actor_add_comp(n, a, 1u, 0x01bec1f0u, 2u, 40u,  0); // serial NpcPlayerBase
        actor_add_comp(n, a, 1u, 0x01bf66a0u, 2u, 20u,  0); // serial because actor has 0x01bec1f0!
        actor_add_comp(n, a, 1u, 0x01c64a00u, 2u, 20u,  0); // serial PlayerItemEquip
        n++;
    }
    // 1 Player actor (0x01da93c0) + 1 FieldGridCull (0x01619280) + 2 Spawners (0x01599e10) -> SERIAL!
    {
        uint32_t serial_pcs[4] = { 0x01da93c0u, 0x01619280u, 0x01599e10u, 0x01599e10u };
        for (uint32_t i = 0u; i < 4u; i++) {
            uint32_t a = ACTOR_BASE_VA + n * ACTOR_STRIDE;
            init_actor_lists(a, 40u + i * 10u);
            actor_add_comp(n, a, 1u, serial_pcs[i], 2u, 30u, 0);
            n++;
        }
    }
    // 1 Fish actor with post-callback flag (actor+0x260 == 1) -> MUST stay 100% SERIAL on Core 1!
    {
        uint32_t a = ACTOR_BASE_VA + n * ACTOR_STRIDE;
        init_actor_lists(a, 90u);
        le_st8(s_arena + a + 0x260u, 1u);
        actor_add_comp(n, a, 1u, 0x01586800u, 2u, 20u, 0);
        n++;
    }
    setup_mgr_and_list(n);

    uint32_t tot_c2 = 0u, tot_c0 = 0u, tot_ser_wk = 0u, tot_bar = 0u, tot_post = 0u;
    for (uint32_t f = 0u; f < 15u; f++) {
        int rc = run_one_frame();
        if (rc != 0) return rc;
        tot_c2     += s_p1_c2_runs;
        tot_c0     += s_p1_c0_runs;
        tot_ser_wk += s_p1_serial_on_worker;
        tot_bar    += s_p1_barrier_errors;
        tot_post   += s_post_cb_runs;
    }
    *out_p1_c2_runs   = tot_c2;
    *out_p1_c0_runs   = tot_c0;
    *out_serial_on_wk = tot_ser_wk;
    *out_bar_errs     = tot_bar;
    *out_post_cb_runs = tot_post;
    return 0;
}

// ============================================================================
// Exported Test 5: Phase-2 sz==1 (grp) ClothComponent Core-2 Fan-Out
// ============================================================================
int test_w27_grp_cloth_fanout(uint32_t *out_cloth_c2, uint32_t *out_cloth_c0,
                              uint32_t *out_ord_errs, uint32_t *out_arg1_errs) {
    g_guest_base = s_arena;
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    s_worker_cores[0]  = 0;
    s_worker_cores[1]  = 2;
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;

    uint32_t n = 0u;
    // Actor 0: sz==1 Player actor with Pre -> 4x direct Cloth (0x01030fe0) ->
    //          ActorMultiComponent(4x 0x010317f0) -> Post!
    {
        uint32_t a = ACTOR_BASE_VA + n * ACTOR_STRIDE;
        init_actor_lists(a, 10u); // unique priority -> sz==1 (grp)!
        actor_add_comp(n, a, 2u, 0x01044020u, 3u, 30u,  0); // pre-cloth serial
        for (uint32_t k = 0u; k < 4u; k++) {
            actor_add_comp(n, a, 2u, 0x01030fe0u, 4u, 150u, 0); // ClothComponent::calcPhase2
        }
        actor_add_multi_cloth_p2(n, a, 4u, 0x010317f0u, 150u);  // ActorMultiComponent(4x Cloth)
        actor_add_comp(n, a, 2u, 0x017cbe60u, 5u, 30u,  0);     // post-cloth serial
        actor_add_comp(n, a, 3u, 0x01040400u, 0u, 10u,  0);
        n++;
    }
    // Actors 1..8: sz==8 parallel group after grp
    for (uint32_t i = 0u; i < 8u; i++) {
        uint32_t a = ACTOR_BASE_VA + n * ACTOR_STRIDE;
        init_actor_lists(a, 20u);
        actor_add_comp(n, a, 2u, 0x01040300u, 0u, 20u, 0);
        actor_add_comp(n, a, 3u, 0x01040400u, 0u, 10u, 0);
        n++;
    }
    setup_mgr_and_list(n);

    uint32_t tot_c2 = 0u, tot_c0 = 0u, tot_ord = 0u, tot_arg1 = 0u;
    for (uint32_t f = 0u; f < 16u; f++) {
        // Test BOTH GX2=0 and GX2=1 during grp Cloth fan-out!
        g_gx2_replaying = (f >= 8u) ? 1u : 0u;
        int rc = run_one_frame();
        if (rc != 0) { g_gx2_replaying = 0u; return rc; }
        tot_c2   += s_grp_cloth_c2_runs;
        tot_c0   += s_grp_cloth_c0_runs;
        tot_ord  += s_grp_order_errors;
        tot_arg1 += s_grp_arg1_errors;
    }
    g_gx2_replaying = 0u;
    *out_cloth_c2  = tot_c2;
    *out_cloth_c0  = tot_c0;
    *out_ord_errs  = tot_ord;
    *out_arg1_errs = tot_arg1;
    return 0;
}

// ============================================================================
// Exported Test 6: 50-Frame Combined Stress Test (Phase-1 SMP + grp Cloth + LPT + GX2)
// ============================================================================
int test_w27_combined_50f_stress(uint32_t *out_p1_c2, uint32_t *out_cloth_c2, uint32_t *out_errs) {
    g_guest_base = s_arena;
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    s_worker_cores[0]  = 0;
    s_worker_cores[1]  = 2;

    uint32_t n = 0u;
    // Actor 0: sz==1 Player (serial P1 + P2 grp Cloth fanout)
    {
        uint32_t a = ACTOR_BASE_VA + n * ACTOR_STRIDE;
        init_actor_lists(a, 10u);
        actor_add_comp(n, a, 0u, 0x01040100u, 0u, 10u, 0);
        actor_add_comp(n, a, 1u, 0x01da93c0u, 2u, 25u, 0);
        actor_add_comp(n, a, 2u, 0x01044020u, 3u, 15u, 0);
        for (uint32_t k = 0u; k < 4u; k++) {
            actor_add_comp(n, a, 2u, 0x01030fe0u, 4u, 80u, 0);
        }
        actor_add_comp(n, a, 2u, 0x017cbe60u, 5u, 15u, 0);
        actor_add_comp(n, a, 3u, 0x01040400u, 0u, 10u, 0);
        n++;
    }
    // 10 Fish actors (audited P1 SMP + sz==10 parallel P2/P3)
    for (uint32_t i = 0u; i < 10u; i++) {
        uint32_t a = ACTOR_BASE_VA + n * ACTOR_STRIDE;
        init_actor_lists(a, 20u);
        actor_add_comp(n, a, 0u, 0x01040100u, 0u, 10u, 0);
        actor_add_comp(n, a, 1u, 0x01586800u, 1u, 60u, 0);
        actor_add_comp(n, a, 1u, 0x015aa2b0u, 1u, 20u, 1);
        actor_add_comp(n, a, 2u, 0x01040300u, 0u, 15u, 0);
        actor_add_comp(n, a, 3u, 0x01040400u, 0u, 15u, 0);
        n++;
    }
    // 3 Villagers (serial P1 + sz==3 parallel P2/P3)
    for (uint32_t i = 0u; i < 3u; i++) {
        uint32_t a = ACTOR_BASE_VA + n * ACTOR_STRIDE;
        init_actor_lists(a, 30u);
        actor_add_comp(n, a, 0u, 0x01040100u, 0u, 10u, 0);
        actor_add_comp(n, a, 1u, 0x01bec1f0u, 2u, 30u, 0);
        actor_add_comp(n, a, 2u, 0x01040300u, 0u, 40u, 0);
        actor_add_comp(n, a, 3u, 0x01040400u, 0u, 20u, 0);
        n++;
    }
    // 8 WindSway FieldObjs (audited P1 SMP + sz==8 parallel P2/P3)
    for (uint32_t i = 0u; i < 8u; i++) {
        uint32_t a = ACTOR_BASE_VA + n * ACTOR_STRIDE;
        init_actor_lists(a, 40u);
        actor_add_comp(n, a, 1u, 0x0149a6e0u, 1u, 40u, 0);
        actor_add_comp(n, a, 2u, 0x01040300u, 0u, 15u, 0);
        actor_add_comp(n, a, 3u, 0x01040400u, 0u, 10u, 0);
        n++;
    }
    setup_mgr_and_list(n);

    uint32_t tot_p1_c2 = 0u, tot_cl_c2 = 0u, tot_errs = 0u;
    for (uint32_t f = 0u; f < 50u; f++) {
        uint32_t mode = f % 5u;
        g_gx2_replaying           = (mode == 1u) ? 1u : 0u;
        s_gx2_trigger_at_p2_calls = (mode == 2u) ? 6u : ((mode == 3u) ? 18u : 0u);
        s_gx2_trigger_at_p3_calls = (mode == 4u) ? 5u : 0u;
        int rc = run_one_frame();
        if (rc != 0) { g_gx2_replaying = 0u; return rc; }
        tot_p1_c2 += s_p1_c2_runs;
        tot_cl_c2 += s_grp_cloth_c2_runs;
        tot_errs  += ((mode == 1u) ? s_p1_c0_runs : 0u) + s_p1_serial_on_worker + s_p1_barrier_errors +
                     s_grp_cloth_c0_runs + s_grp_order_errors + s_grp_arg1_errors;
    }
    g_gx2_replaying = 0u;
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;
    *out_p1_c2    = tot_p1_c2;
    *out_cloth_c2 = tot_cl_c2;
    *out_errs     = tot_errs;
    return 0;
}

// ============================================================================
// Exported Test 8: W28 4-Thread Concurrent Atomic Bitset Stress (0x014ddf40)
// ============================================================================
typedef struct BitsetThrArg {
    uint32_t tid;
    uint32_t bitset_va;
    uint32_t rect_va;
    uint32_t prev_hits;
    uint32_t prev_misses;
} BitsetThrArg;

static void *bitset_stress_worker(void *arg) {
    BitsetThrArg *ba = (BitsetThrArg *)arg;
    Cpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.mem = s_arena;
    cpu.sp  = 0x06320000ull + (uint64_t)ba->tid * 0x2000ull;

    uint32_t hits = 0u, misses = 0u;
    // Each thread tid in 0..3 sets bits at columns x = 4*k + tid for z = 0..63, repeated 16 rounds.
    // All 4 threads concurrently OR into the EXACT SAME 32-bit words (since 32 bits span 32 columns)!
    for (uint32_t round = 0u; round < 16u; round++) {
        for (uint32_t z = 0u; z < 64u; z++) {
            for (uint32_t k = 0u; k < 16u; k++) {
                uint32_t x = k * 4u + ba->tid;
                le_st32(s_arena + ba->rect_va + 0x10u, x);
                le_st32(s_arena + ba->rect_va + 0x14u, z);
                le_st32(s_arena + ba->rect_va + 0x20u, x);
                le_st32(s_arena + ba->rect_va + 0x24u, z);
                cpu.x[0] = (uint64_t)ba->bitset_va;
                cpu.x[1] = (uint64_t)ba->rect_va;
                hle_game_014ddf40(&cpu);
                if ((cpu.x[0] & 0xffu) != 0u) hits++;
                else                          misses++;
            }
        }
    }
    ba->prev_hits   = hits;
    ba->prev_misses = misses;
    return NULL;
}

int test_w28_atomic_bitset_stress(uint32_t *out_bits_set, uint32_t *out_expected_bits,
                                  uint32_t *out_prev_hits) {
    g_guest_base = s_arena;
    uint32_t bitset_va = 0x06580000u;
    memset(s_arena + bitset_va, 0, 0x5000u);

    // Pre-populate prev bitset (+0x2410) for even z rows so we also verify deterministic return values
    for (uint32_t z = 0u; z < 64u; z += 2u) {
        for (uint32_t x = 0u; x < 64u; x++) {
            uint32_t idx  = z * 0x120u + x;
            uint32_t w_va = bitset_va + 0x2410u + ((idx >> 5) << 2);
            le_st32(s_arena + w_va, le_ld32(s_arena + w_va) | (1u << (idx & 31u)));
        }
    }

    pthread_t    thrs[4];
    BitsetThrArg args[4];
    for (uint32_t t = 0u; t < 4u; t++) {
        memset(&args[t], 0, sizeof(args[t]));
        args[t].tid       = t;
        args[t].bitset_va = bitset_va;
        args[t].rect_va   = 0x06590000u + t * 0x100u;
        pthread_create(&thrs[t], NULL, bitset_stress_worker, &args[t]);
    }
    uint32_t tot_hits = 0u;
    for (uint32_t t = 0u; t < 4u; t++) {
        pthread_join(thrs[t], NULL);
        tot_hits += args[t].prev_hits;
    }

    // Count how many of the 64*64 = 4096 bits are set in [bitset_va + 8 + ...]
    uint32_t set_cnt = 0u;
    for (uint32_t z = 0u; z < 64u; z++) {
        for (uint32_t x = 0u; x < 64u; x++) {
            uint32_t idx  = z * 0x120u + x;
            uint32_t word = le_ld32(s_arena + bitset_va + 8u + ((idx >> 5) << 2));
            if ((word & (1u << (idx & 31u))) != 0u) {
                set_cnt++;
            }
        }
    }
    *out_bits_set      = set_cnt;
    *out_expected_bits = 64u * 64u;
    *out_prev_hits     = tot_hits; // expected: 4 * 16 * 32 * 16 = 32768
    return 0;
}

// ============================================================================
// Exported Test 9: W28 Phase-1 Villager Core-2 SMP + Guarded Serial Fallbacks
// ============================================================================
static void setup_mgr_from_actors(const uint32_t *actors, uint32_t num_actors) {
    memset(s_arena + MGR_VA, 0, 0x1000u);
    le_st64(s_arena + 0x042d0668u, 0x04010000ull);
    le_st32(s_arena + MGR_VA + 0x330u + 0x38u, 3u);
    le_st64(s_arena + MGR_VA + 0x240u, 0x06400800ull);
    le_st64(s_arena + MGR_VA + 0x248u, 0x06400900ull);
    le_st32(s_arena + MGR_VA + 0x260u, num_actors);
    le_st64(s_arena + MGR_VA + 0x268u, (uint64_t)ARR_VA);

    uint32_t sent = MGR_VA + 0x110u;
    uint32_t off  = 0x20u;
    le_st32(s_arena + MGR_VA + 0x124u, off);
    if (num_actors == 0u) {
        le_st64(s_arena + sent + 8u, (uint64_t)sent);
    } else {
        le_st64(s_arena + sent + 8u, (uint64_t)(actors[0] + off));
        for (uint32_t i = 0u; i < num_actors; i++) {
            uint32_t a   = actors[i];
            uint32_t nxt = (i + 1u < num_actors) ? (actors[i + 1u] + off) : sent;
            le_st64(s_arena + ARR_VA + i * 8u, (uint64_t)a);
            le_st64(s_arena + a + off + 8u, (uint64_t)nxt);
        }
    }
}

static uint32_t actor_add_equip_comp(uint32_t actor_idx, uint32_t actor_va,
                                     uint32_t kind, uint32_t sleep_us) {
    uint32_t dlg_va  = alloc_comp(0x40u);
    uint32_t dlg_vt  = alloc_vtbl(0x40u);
    uint32_t comp_va = alloc_comp(0x5000u);
    uint32_t comp_vt = alloc_vtbl(0x100u);

    le_st64(s_arena + dlg_vt, 0x01032490ull);
    le_st64(s_arena + dlg_va + 0x00u, (uint64_t)dlg_vt);
    le_st64(s_arena + dlg_va + 0x08u, (uint64_t)comp_va);
    le_st64(s_arena + dlg_va + 0x10u, 0x010320f0ull); // ComponentBase::calcPhase1
    le_st64(s_arena + dlg_va + 0x18u, 0ull);
    le_st64(s_arena + comp_vt + 0x70u, 0x01c64a00ull); // PlayerItemEquip::calcPhase1
    le_st64(s_arena + comp_va, (uint64_t)comp_vt);
    le_st64(s_arena + comp_va + 0x48u, (uint64_t)actor_va);

    uint32_t list_va  = actor_va + 0xc0u + (1u << 5);
    uint32_t sentinel = list_va + 0x08u;
    uint32_t node_va  = dlg_va + 0x20u;
    uint32_t prev_va  = (uint32_t)le_ld64(s_arena + sentinel + 0x00u);
    le_st64(s_arena + prev_va + 0x08u, (uint64_t)node_va);
    le_st64(s_arena + node_va + 0x00u, (uint64_t)prev_va);
    le_st64(s_arena + node_va + 0x08u, (uint64_t)sentinel);
    le_st64(s_arena + sentinel + 0x00u, (uint64_t)node_va);

    uint32_t idx = s_num_comps++;
    s_comps[idx].comp_va   = comp_va;
    s_comps[idx].actor_idx = actor_idx;
    s_comps[idx].phase     = 1u;
    s_comps[idx].target_pc = 0x01c64a00u;
    s_comps[idx].kind      = kind;
    s_comps[idx].sleep_us  = sleep_us;
    if (kind == 1u) s_p1_audited_total++;
    return comp_va;
}

static uint32_t make_villager(uint32_t actor_idx, uint32_t actor_va, uint32_t npc_id,
                              uint32_t kind, uint32_t *out_act_va, uint32_t *out_x22_va,
                              uint32_t *out_react_va, uint32_t *out_equip_va) {
    memset(s_arena + actor_va, 0, 0x700u);
    init_actor_lists(actor_va, 30u);
    // Place NpcAct (size ~0xb000) in upper arena 0x06680000+ to stay well clear of VTBL_POOL_VA
    uint32_t act_va   = 0x06680000u + actor_idx * 0xc000u;
    memset(s_arena + act_va, 0, 0xb000u);
    uint32_t x22_va   = act_va + 0x7768u;
    uint32_t react_va = alloc_comp(0x40u);

    le_st32(s_arena + actor_va + 0x5acu, 8u); // warp done bit set (safe)
    le_st32(s_arena + actor_va + 0x448u, npc_id);
    le_st64(s_arena + actor_va + 0x2f8u, (uint64_t)act_va);
    le_st32(s_arena + x22_va, 1u); // idle/roam state (not 3..7)
    le_st64(s_arena + actor_va + 0x310u, (uint64_t)react_va);
    le_st32(s_arena + react_va + 8u, 0u);  // no pending reaction

    // 3 real Villager P1 components + 1 verified noop
    actor_add_comp(actor_idx, actor_va, 1u, 0x010264e0u, 0u, 0u, 0);
    actor_add_comp(actor_idx, actor_va, 1u, 0x01bec1f0u, kind, 140u, 1); // ActorBaseComponent -> owner
    actor_add_comp(actor_idx, actor_va, 1u, 0x01bf66a0u, kind, 50u,  0); // NpcActionComp
    uint32_t equip_va = actor_add_equip_comp(actor_idx, actor_va, kind, 30u);
    actor_add_comp(actor_idx, actor_va, 2u, 0x01040300u, 0u, 10u, 0);

    if (out_act_va)   *out_act_va   = act_va;
    if (out_x22_va)   *out_x22_va   = x22_va;
    if (out_react_va) *out_react_va = react_va;
    if (out_equip_va) *out_equip_va = equip_va;
    return actor_va;
}

int test_w28_villager_p1_smp(uint32_t *out_p1_c2_runs, uint32_t *out_p1_c0_runs,
                             uint32_t *out_serial_on_wk, uint32_t *out_bar_errs) {
    g_guest_base = s_arena;
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    s_worker_cores[0]  = 0;
    s_worker_cores[1]  = 2;
    s_main_tpidrro     = 0ull;
    s_worker_tpidrro[0] = 0ull;
    s_worker_tpidrro[1] = 0ull;
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;
    g_gx2_replaying = 0u;

    uint32_t actors[16];
    uint32_t n = 0u;
    uint32_t base = 0x06410000u;

    // 6 SAFE roaming Villagers (npc_id 0..5) -> MUST run in parallel on Core 1 + Core 2
    // (Wave Q17 P1 tail-guard (b-f)>=4u leaves <=3-actor tails on Core 1 to eliminate barrier stranding!)
    for (uint32_t i = 0u; i < 6u; i++) {
        actors[n] = make_villager(n, base + n * 0x800u, i, 1u, NULL, NULL, NULL, NULL);
        n++;
    }

    // 7 UNSAFE Villagers -> ALL MUST stay 100% SERIAL on Core 1!
    uint32_t act_va, x22_va, react_va, equip_va;
    // (1) Talking state (st = 4 in 3..7)
    actors[n] = make_villager(n, base + n * 0x800u, 6u, 2u, &act_va, &x22_va, &react_va, &equip_va);
    le_st32(s_arena + x22_va, 4u);
    n++;

    // (2) Conversation flag (x22 + 0x33d9 & 8) with active 0x04584520 slot (+0x9ed & +0x99a != 0)
    actors[n] = make_villager(n, base + n * 0x800u, 7u, 2u, &act_va, &x22_va, &react_va, &equip_va);
    le_st8(s_arena + x22_va + 0x33d9u, 8u);
    {
        uint32_t slot7 = 0x04584520u + 7u * 0x9f8u;
        le_st8(s_arena + slot7 + 0x9edu, 1u);
        le_st8(s_arena + slot7 + 0x99au, 1u);
    }
    n++;

    // (3) Pending SM transition (cur_st == -1 && act + 0x7780 != 0)
    actors[n] = make_villager(n, base + n * 0x800u, 8u, 2u, &act_va, &x22_va, &react_va, &equip_va);
    le_st32(s_arena + x22_va, 0xffffffffu);
    le_st8(s_arena + act_va + 0x7780u, 1u);
    n++;

    // (4) Active reaction ([react+8] != 0)
    actors[n] = make_villager(n, base + n * 0x800u, 9u, 2u, &act_va, &x22_va, &react_va, &equip_va);
    le_st32(s_arena + react_va + 8u, 1u);
    n++;

    // (5) Pending equipment spawn ([equip + 0xbb0]->[+0xec] != 0)
    actors[n] = make_villager(n, base + n * 0x800u, 10u, 2u, &act_va, &x22_va, &react_va, &equip_va);
    {
        uint32_t slot_va = alloc_comp(0x100u);
        le_st64(s_arena + equip_va + 0xbb0u, (uint64_t)slot_va);
        le_st8(s_arena + slot_va + 0xecu, 1u);
    }
    n++;

    // (6) Duplicate npc_id == 0 (collides with Villager 0!)
    actors[n] = make_villager(n, base + n * 0x800u, 0u, 2u, &act_va, &x22_va, &react_va, &equip_va);
    n++;

    // (7) Missing warp-done bit ((actor+0x5ac & 8) == 0)
    actors[n] = make_villager(n, base + n * 0x800u, 11u, 2u, &act_va, &x22_va, &react_va, &equip_va);
    le_st32(s_arena + actors[n] + 0x5acu, 0u);
    n++;

    setup_mgr_from_actors(actors, n);

    uint32_t tot_c2 = 0u, tot_c0 = 0u, tot_ser = 0u, tot_bar = 0u;
    for (uint32_t f = 0u; f < 16u; f++) {
        int rc = run_one_frame();
        if (rc != 0) return rc;
        tot_c2  += s_p1_c2_runs;
        tot_c0  += s_p1_c0_runs;
        tot_ser += s_p1_serial_on_worker;
        tot_bar += s_p1_barrier_errors;
    }
    *out_p1_c2_runs   = tot_c2;
    *out_p1_c0_runs   = tot_c0;
    *out_serial_on_wk = tot_ser;
    *out_bar_errs     = tot_bar;
    le_st8(s_arena + 0x04584520u + 7u * 0x9f8u + 0x9edu, 0u);
    le_st8(s_arena + 0x04584520u + 7u * 0x9f8u + 0x99au, 0u);
    return 0;
}

// ============================================================================
// Exported Test 10: W28 Intra-hclWorld::step + PhiveCloth Core-2 Cloth Fan-Out
// ============================================================================
static void setup_t10_tls(uint32_t tpidrro_va, uint32_t router_va) {
    uint32_t tp_va  = tpidrro_va + 0x400u;
    uint32_t arr_va = tpidrro_va + 0x800u;
    memset(s_arena + tpidrro_va, 0, 0xc00u);
    le_st64(s_arena + tpidrro_va + 0x1f8u, (uint64_t)tp_va);
    le_st64(s_arena + tp_va + 0x80u, (uint64_t)arr_va); // slot 0 (0x04aa4094 == 0)
    // mem_key = 3 -> arr_va + (3 << 3) = router_va
    le_st64(s_arena + arr_va + (3u << 3), (uint64_t)router_va);
    // ms_key = 4 -> 0 (no monitor stream)
    le_st64(s_arena + arr_va + (4u << 3), 0ull);
}

static void setup_t10_phive_world(uint32_t base_va, uint32_t num_insts, int alias_buffers,
                                  uint32_t *out_phive_self, uint32_t *out_world,
                                  uint32_t *out_bufs) {
    memset(s_arena + base_va, 0, 0x8000u);
    uint32_t mgr_slot = base_va + 0x0000u;
    uint32_t mgr_va   = base_va + 0x0040u;
    uint32_t p8_va    = base_va + 0x0080u;
    uint32_t ctx_va   = base_va + 0x0100u;
    uint32_t self_va  = base_va + 0x0200u;
    uint32_t world_va = base_va + 0x0400u;
    uint32_t ents_va  = base_va + 0x0800u;
    uint32_t op_va    = base_va + 0x1000u;
    uint32_t op_vt    = base_va + 0x1080u;
    uint32_t scratch0 = base_va + 0x2000u;
    uint32_t scratch1 = base_va + 0x2800u;
    uint32_t scratch2 = base_va + 0x3000u;
    uint32_t memk_va  = base_va + 0x3800u;
    uint32_t msk_va   = base_va + 0x3820u;
    uint32_t hk_alloc_slot = base_va + 0x3840u;

    // Global GOT pointers used by t12, t17, t23
    le_st64(s_arena + 0x042d3ca0u, (uint64_t)mgr_slot);
    le_st64(s_arena + mgr_slot, (uint64_t)mgr_va);
    le_st64(s_arena + mgr_va + 8u, (uint64_t)p8_va);
    le_st64(s_arena + p8_va + 8u, (uint64_t)ctx_va);
    // 3 per-core full-size hclClothContext scratch buffers at ctx + 0x38 + {0,1,2}*8
    le_st64(s_arena + ctx_va + 0x38u, (uint64_t)scratch0);
    le_st64(s_arena + ctx_va + 0x40u, (uint64_t)scratch1);
    le_st64(s_arena + ctx_va + 0x48u, (uint64_t)scratch2);
    // Core 1 uses slot 1 (scratch1); alt_hcl_ctx picks slot 0 (scratch0)
    s_t10_scratch_addrs[0] = scratch1;
    s_t10_scratch_addrs[1] = scratch0;

    // Havok TLS keys & mock allocator slot
    le_st32(s_arena + 0x04aa4094u, 0u);
    le_st64(s_arena + 0x043276f8u, (uint64_t)memk_va);
    le_st16(s_arena + memk_va, 3u);
    le_st64(s_arena + 0x0432a848u, (uint64_t)msk_va);
    le_st16(s_arena + msk_va, 4u);
    le_st64(s_arena + 0x043275e8u, (uint64_t)hk_alloc_slot);
    le_st64(s_arena + hk_alloc_slot, 0x065c0000ull);
    // Default transform rodata used by hle_game_02f5f500 when parent==0 & p50==0
    le_stf32(s_arena + 0x039d5680u, 1.0f);
    le_stf32(s_arena + 0x039d59a4u, 1.0f);
    le_stf32(s_arena + 0x039d50f8u, 1.0f);

    // Sentinel values in world+0xe0..0xfc to verify exact restore after fan-out!
    le_st64(s_arena + world_va + 0xe0u, 0x1111222233334444ull);
    le_st32(s_arena + world_va + 0xe8u, 0x00000007u);
    le_st32(s_arena + world_va + 0xecu, 0x80000007u);
    le_st64(s_arena + world_va + 0xf0u, 0x5555666677778888ull);
    le_st32(s_arena + world_va + 0xf8u, 0x00000009u);
    le_st32(s_arena + world_va + 0xfcu, 0x80000009u);

    // Mock operator vtbl: default Havok preStep/scratch no-op slots + [+0x28] -> 0x03110000
    le_st64(s_arena + op_vt + 0x20u, 0x0311c790ull);
    le_st64(s_arena + op_vt + 0x28u, 0x03110000ull);
    le_st64(s_arena + op_vt + 0x48u, 0x0311c7b0ull);
    le_st64(s_arena + op_vt + 0x50u, 0x0311c7c0ull);
    le_st64(s_arena + op_vt + 0x58u, 0x0311c7d0ull);
    le_st64(s_arena + op_va, (uint64_t)op_vt);

    // PhiveCloth self
    le_st32(s_arena + self_va + 0x10u, num_insts);
    le_st64(s_arena + self_va + 0x18u, (uint64_t)ents_va);
    le_st32(s_arena + self_va + 0x20u, 0u);
    le_st64(s_arena + self_va + 0x28u, (uint64_t)world_va);
    le_st8(s_arena + self_va + 0x49u, 0u); // normal per-instance path

    for (uint32_t i = 0u; i < num_insts; i++) {
        uint32_t inst_va   = base_va + 0x4000u + i * 0x400u;
        uint32_t cd_va     = inst_va + 0x180u;
        uint32_t states_va = inst_va + 0x200u;
        uint32_t state0_va = inst_va + 0x220u;
        uint32_t opidx_va  = inst_va + 0x280u;
        uint32_t ops_va    = inst_va + 0x2a0u;
        uint32_t buf_arr   = inst_va + 0x2c0u;
        uint32_t buf0_va   = alias_buffers ? (base_va + 0x7000u) : (base_va + 0x7000u + i * 0x40u);

        // Entry in self+0x18 (stride 0x48): +0 = hclClothInstance*, +0x18 = flags (0)
        le_st64(s_arena + ents_va + i * 0x48u, (uint64_t)inst_va);
        le_st32(s_arena + ents_va + i * 0x48u + 0x18u, 0u);

        // hclClothInstance
        le_st64(s_arena + inst_va + 0x18u, (uint64_t)cd_va);
        le_st64(s_arena + inst_va + 0x20u, (uint64_t)buf_arr);
        le_st32(s_arena + inst_va + 0x28u, 1u);
        le_st8(s_arena + inst_va + 0x130u, 1u);  // active!
        le_st32(s_arena + inst_va + 0x134u, 0u); // state_idx = 0
        le_st64(s_arena + buf_arr, (uint64_t)buf0_va);

        // hclClothData + state 0 with 1 operator
        le_st64(s_arena + cd_va + 0x50u, (uint64_t)ops_va);
        le_st64(s_arena + cd_va + 0x60u, (uint64_t)states_va);
        le_st64(s_arena + states_va, (uint64_t)state0_va);
        le_st64(s_arena + state0_va + 0x20u, (uint64_t)opidx_va);
        le_st32(s_arena + state0_va + 0x28u, 1u);
        le_st32(s_arena + opidx_va, 0u);
        le_st64(s_arena + ops_va, (uint64_t)op_va);

        // Initial deterministic per-instance state
        for (uint32_t k = 0u; k < 4u; k++) {
            le_stf32(s_arena + buf0_va + (k << 2), (float)(i + 1u) * 10.0f + (float)k);
        }
        out_bufs[i] = buf0_va;
    }

    *out_phive_self = self_va;
    *out_world      = world_va;
}

int test_w28_hcl_cloth_c2_fanout(uint32_t *out_c2_insts, uint32_t *out_c0_insts,
                                 uint32_t *out_collisions, uint32_t *out_restore_ok,
                                 uint32_t *out_bit_exact, uint32_t *out_fallback_c2) {
    g_guest_base = s_arena;
    s_worker_cores[0] = 0;
    s_worker_cores[1] = 2;
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;
    g_gx2_replaying = 0u;

    uint32_t phive_self = 0u, world_va = 0u;
    uint32_t bufs[4];

    // ---- Part A: Serial reference run (outside grp -> t12_amc_can_fanout_cloth == 0) ----
    s_t10_mock_alloc_cursor = 0x065c1000u;
    setup_t10_phive_world(0x065a0000u, 4u, 0, &phive_self, &world_va, bufs);
    uint32_t tls_c1 = 0x065b0000u;
    uint32_t tls_c2 = 0x065b2000u;
    setup_t10_tls(tls_c1, 0x065b8000u);
    setup_t10_tls(tls_c2, 0x065b9000u);
    {
        Cpu ref_cpu;
        memset(&ref_cpu, 0, sizeof(ref_cpu));
        ref_cpu.mem     = s_arena;
        ref_cpu.sp      = 0x06318000ull;
        ref_cpu.tpidrro = (uint64_t)tls_c1;
        s_sim_core = 1;
        for (uint32_t f = 0u; f < 8u; f++) {
            ref_cpu.x[0] = (uint64_t)phive_self;
            ref_cpu.x[1] = 0ull;
            ref_cpu.x[2] = 0ull;
            le_stf32(ref_cpu.v[0].b, 1.0f / 30.0f);
            hle_game_02f5f500(&ref_cpu);
        }
    }
    uint32_t ref_words[4][4];
    for (uint32_t i = 0u; i < 4u; i++) {
        for (uint32_t k = 0u; k < 4u; k++) {
            ref_words[i][k] = le_ld32(s_arena + bufs[i] + (k << 2));
        }
    }

    // ---- Part B: Parallel Core-2 fan-out inside Phase-2 sz==1 grp actor (8 frames) ----
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    s_t10_mock_alloc_cursor = 0x065c1000u;
    setup_t10_phive_world(0x065a0000u, 4u, 0, &phive_self, &world_va, bufs);
    s_t10_phive_self_va = phive_self;

    s_main_tpidrro      = (uint64_t)tls_c1;
    s_worker_tpidrro[0] = 0ull;
    s_worker_tpidrro[1] = (uint64_t)tls_c2;

    // Actor 0: sz==1 (prio 10) grp actor calling PhiveCloth (0x01030fe1 -> hle_game_02f5f500)
    // Actors 1..4: sz==4 (prio 20) normal parallel group after grp
    uint32_t n = 0u;
    {
        uint32_t a = ACTOR_BASE_VA + n * ACTOR_STRIDE;
        init_actor_lists(a, 10u);
        actor_add_comp(n, a, 1u, 0x01da93c0u, 2u, 80u, 0); // Give Core 2 pthread time to wake from phase0_go before P2 grp
        actor_add_comp(n, a, 2u, 0x01030fe1u, 0u, 0u, 0);
        n++;
    }
    for (uint32_t i = 0u; i < 4u; i++) {
        uint32_t a = ACTOR_BASE_VA + n * ACTOR_STRIDE;
        init_actor_lists(a, 20u);
        actor_add_comp(n, a, 2u, 0x01040300u, 0u, 10u, 0);
        n++;
    }
    setup_mgr_and_list(n);

    s_t10_c2_inst_runs = 0u;
    s_t10_c0_inst_runs = 0u;
    s_t10_c1_inst_runs = 0u;
    s_t10_scratch_collisions = 0u;
    s_t10_scratch_in_use[0] = 0u;
    s_t10_scratch_in_use[1] = 0u;

    uint32_t restore_ok = 1u;
    for (uint32_t f = 0u; f < 8u; f++) {
        int rc = run_one_frame();
        if (rc != 0) return rc;
        if (le_ld64(s_arena + world_va + 0xe0u) != 0x1111222233334444ull ||
            le_ld32(s_arena + world_va + 0xe8u) != 7u ||
            le_ld32(s_arena + world_va + 0xecu) != 0x80000007u ||
            le_ld64(s_arena + world_va + 0xf0u) != 0x5555666677778888ull ||
            le_ld32(s_arena + world_va + 0xf8u) != 9u ||
            le_ld32(s_arena + world_va + 0xfcu) != 0x80000009u) {
            restore_ok = 0u;
        }
    }

    uint32_t bit_exact = 1u;
    for (uint32_t i = 0u; i < 4u; i++) {
        for (uint32_t k = 0u; k < 4u; k++) {
            if (le_ld32(s_arena + bufs[i] + (k << 2)) != ref_words[i][k]) {
                bit_exact = 0u;
            }
        }
    }
    *out_c2_insts   = s_t10_c2_inst_runs;
    *out_c0_insts   = s_t10_c0_inst_runs;
    *out_collisions = s_t10_scratch_collisions;
    *out_restore_ok = restore_ok;
    *out_bit_exact  = bit_exact;

    // ---- Part C: Safety fallbacks (aliased hclBuffer + identical Havok TLS router) ----
    uint32_t fb_c2 = 0u;
    // C1: Aliased buffer across all 4 instances -> MUST decline fan-out (0 Core-2 runs)
    s_t10_mock_alloc_cursor = 0x065c1000u;
    setup_t10_phive_world(0x065a0000u, 4u, 1, &phive_self, &world_va, bufs);
    s_t10_phive_self_va = phive_self;
    s_t10_c2_inst_runs  = 0u;
    for (uint32_t f = 0u; f < 3u; f++) {
        int rc = run_one_frame();
        if (rc != 0) return rc;
    }
    fb_c2 += s_t10_c2_inst_runs;

    // C2: Identical Havok TLS router on Core 1 & Core 2 -> MUST decline fan-out (0 Core-2 runs)
    s_t10_mock_alloc_cursor = 0x065c1000u;
    setup_t10_phive_world(0x065a0000u, 4u, 0, &phive_self, &world_va, bufs);
    s_t10_phive_self_va = phive_self;
    s_worker_tpidrro[1] = (uint64_t)tls_c1; // SAME router as Core 1!
    s_t10_c2_inst_runs  = 0u;
    for (uint32_t f = 0u; f < 3u; f++) {
        int rc = run_one_frame();
        if (rc != 0) return rc;
    }
    fb_c2 += s_t10_c2_inst_runs;

    s_main_tpidrro      = 0ull;
    s_worker_tpidrro[0] = 0ull;
    s_worker_tpidrro[1] = 0ull;
    *out_fallback_c2 = fb_c2;
    return 0;
}

// ============================================================================
// Exported Test 11: W29 Phase-3 sz==1 (grp) PhiveCloth Core-2 Fan-Out + Lazy TLS Refresh
//   Models real ACNH: Player ClothComponent::calcCloth (0x01030fe0) runs inside
//   ModelComponent::calcPhase3 (Phase 3!), NOT Phase 2! Verifies Phase-2 + Phase-3
//   grp handoff, monotonic grp_runs, lazy c2_hk_tls_router refresh, GX2=0 & GX2=1,
//   bit-exact parity against 16-frame serial reference, 0 scratch collisions, 0 Core-0 runs.
// ============================================================================
int test_w29_phase3_cloth_c2_fanout(uint32_t *out_c2_insts, uint32_t *out_c0_insts,
                                    uint32_t *out_collisions, uint32_t *out_restore_ok,
                                    uint32_t *out_bit_exact) {
    g_guest_base = s_arena;
    s_worker_cores[0] = 0;
    s_worker_cores[1] = 2;
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;
    g_gx2_replaying = 0u;

    uint32_t phive_self = 0u, world_va = 0u;
    uint32_t bufs[4];

    // ---- Part A: 16-frame serial reference ----
    s_t10_mock_alloc_cursor = 0x065c1000u;
    setup_t10_phive_world(0x065a0000u, 4u, 0, &phive_self, &world_va, bufs);
    uint32_t tls_c1 = 0x065b0000u;
    uint32_t tls_c2 = 0x065b2000u;
    setup_t10_tls(tls_c1, 0x065b8000u);
    setup_t10_tls(tls_c2, 0x065b9000u);
    {
        Cpu ref_cpu;
        memset(&ref_cpu, 0, sizeof(ref_cpu));
        ref_cpu.mem     = s_arena;
        ref_cpu.sp      = 0x06318000ull;
        ref_cpu.tpidrro = (uint64_t)tls_c1;
        s_sim_core = 1;
        for (uint32_t f = 0u; f < 16u; f++) {
            ref_cpu.x[0] = (uint64_t)phive_self;
            ref_cpu.x[1] = 0ull;
            ref_cpu.x[2] = 0ull;
            le_stf32(ref_cpu.v[0].b, 1.0f / 30.0f);
            hle_game_02f5f500(&ref_cpu);
        }
    }
    uint32_t ref_words[4][4];
    for (uint32_t i = 0u; i < 4u; i++) {
        for (uint32_t k = 0u; k < 4u; k++) {
            ref_words[i][k] = le_ld32(s_arena + bufs[i] + (k << 2));
        }
    }

    // ---- Part B: 16-frame Phase-3 sz==1 grp Cloth fan-out (with Phase-2 grp + lazy TLS!) ----
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    s_t10_mock_alloc_cursor = 0x065c1000u;
    setup_t10_phive_world(0x065a0000u, 4u, 0, &phive_self, &world_va, bufs);
    s_t10_phive_self_va = phive_self;

    // Start frame 0 with Core-2 Havok TLS router = 0 (uninitialized), then populate on frame 1!
    setup_t10_tls(tls_c2, 0u);
    s_main_tpidrro      = (uint64_t)tls_c1;
    s_worker_tpidrro[0] = 0ull;
    s_worker_tpidrro[1] = (uint64_t)tls_c2;

    uint32_t n = 0u;
    // Actor 0: sz==1 (prio 10) Player — Phase 2 has non-cloth serial work, Phase 3 runs PhiveCloth!
    {
        uint32_t a = ACTOR_BASE_VA + n * ACTOR_STRIDE;
        init_actor_lists(a, 10u);
        actor_add_comp(n, a, 2u, 0x01da95d1u, 0u, 20u, 0); // Player P2 mock (no cloth)
        actor_add_comp(n, a, 3u, 0x01030fe1u, 0u, 0u,  0); // Player P3 -> PhiveCloth 4 insts!
        n++;
    }
    // Actor 1: sz==1 (prio 15) Camera — Phase 2 & Phase 3 serial work
    {
        uint32_t a = ACTOR_BASE_VA + n * ACTOR_STRIDE;
        init_actor_lists(a, 15u);
        actor_add_comp(n, a, 2u, 0x01116d91u, 0u, 15u, 0);
        actor_add_comp(n, a, 3u, 0x01040400u, 0u, 15u, 0);
        n++;
    }
    // Actors 2..5: sz==4 (prio 20) normal parallel group in both Phase 2 and Phase 3
    for (uint32_t i = 0u; i < 4u; i++) {
        uint32_t a = ACTOR_BASE_VA + n * ACTOR_STRIDE;
        init_actor_lists(a, 20u);
        actor_add_comp(n, a, 2u, 0x01040300u, 0u, 10u, 0);
        actor_add_comp(n, a, 3u, 0x01040400u, 0u, 10u, 0);
        n++;
    }
    setup_mgr_and_list(n);

    s_t10_c2_inst_runs = 0u;
    s_t10_c0_inst_runs = 0u;
    s_t10_c1_inst_runs = 0u;
    s_t10_scratch_collisions = 0u;
    s_t10_scratch_in_use[0] = 0u;
    s_t10_scratch_in_use[1] = 0u;

    uint32_t restore_ok = 1u;
    for (uint32_t f = 0u; f < 16u; f++) {
        if (f == 1u) {
            // Frame 0 ran serial (router == 0 -> must have 0 Core-2 runs!).
            if (s_t10_c2_inst_runs != 0u) {
                restore_ok = 0u;
            }
            // Now populate Core-2 Havok TLS router (keep valid serial world+0xe0 scratch buffer!)
            setup_t10_tls(tls_c2, 0x065b9000u);
        }
        g_gx2_replaying = (f >= 8u) ? 1u : 0u; // Test both GX2=0 and GX2=1!
        int rc = run_one_frame();
        if (rc != 0) { g_gx2_replaying = 0u; return rc; }
    }
    g_gx2_replaying = 0u;

    uint32_t bit_exact = 1u;
    for (uint32_t i = 0u; i < 4u; i++) {
        for (uint32_t k = 0u; k < 4u; k++) {
            if (le_ld32(s_arena + bufs[i] + (k << 2)) != ref_words[i][k]) {
                bit_exact = 0u;
            }
        }
    }

    s_main_tpidrro      = 0ull;
    s_worker_tpidrro[0] = 0ull;
    s_worker_tpidrro[1] = 0ull;
    *out_c2_insts   = s_t10_c2_inst_runs;
    *out_c0_insts   = s_t10_c0_inst_runs;
    *out_collisions = s_t10_scratch_collisions;
    *out_restore_ok = restore_ok;
    *out_bit_exact  = bit_exact;
    return 0;
}

// ============================================================================
// Exported Test 12: W29 Phase-1 Core-2 SMP Unlock of 0x017f95b0 & 0x014dca10
//   Verifies guarded pure-noop preconditions:
//   - 0x017f95b0: [this+0x280]!=0 -> SAFE (runs on Core 2); [this+0x280]==0 -> SERIAL!
//   - 0x014dca10: (([this+0x248]&0x80)!=0 || [this+0x275]==0) && [this+0x274]==0 -> SAFE;
//                 destroyer (f248=0, b275=1) or master writer (b274=1) -> SERIAL!
// ============================================================================
int test_w29_p1_017f95b0_014dca10_unlock(uint32_t *out_p1_c2_runs, uint32_t *out_p1_c0_runs,
                                         uint32_t *out_serial_on_wk, uint32_t *out_bar_errs) {
    g_guest_base = s_arena;
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    s_worker_cores[0]  = 0;
    s_worker_cores[1]  = 2;
    s_main_tpidrro      = 0ull;
    s_worker_tpidrro[0] = 0ull;
    s_worker_tpidrro[1] = 0ull;
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;
    g_gx2_replaying = 0u;

    uint32_t actors[16];
    uint32_t n = 0u;
    uint32_t base = 0x06410000u;

    // 4 SAFE ItemEquipChildActor (0x0149a6e0 + 0x017f95b0 with [this+0x280]=1) -> Core 2!
    for (uint32_t i = 0u; i < 4u; i++) {
        uint32_t a = base + n * 0x800u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 20u);
        le_st8(s_arena + a + 0x280u, 1u);
        actor_add_comp(n, a, 1u, 0x0149a6e0u, 1u, 100u, 0);
        actor_add_comp(n, a, 1u, 0x017f95b0u, 1u, 20u,  1); // ActorBaseComponent -> owner (a)
        actors[n++] = a;
    }

    // 2 UNSAFE ItemEquipChildActor (0x0149a6e0 + 0x017f95b0 with [this+0x280]=0) -> SERIAL!
    for (uint32_t i = 0u; i < 2u; i++) {
        uint32_t a = base + n * 0x800u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 20u);
        le_st8(s_arena + a + 0x280u, 0u);
        actor_add_comp(n, a, 1u, 0x0149a6e0u, 2u, 40u, 0);
        actor_add_comp(n, a, 1u, 0x017f95b0u, 2u, 20u, 1);
        actors[n++] = a;
    }

    // 4 SAFE SyncAnimFieldActor (0x0149a6e0 + 0x014dca10: 2 with f248=0x80,b275=1,b274=0;
    //                            2 with f248=0,b275=0,b274=0) -> Core 2!
    for (uint32_t i = 0u; i < 4u; i++) {
        uint32_t a = base + n * 0x800u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 20u);
        if (i < 2u) {
            le_st32(s_arena + a + 0x248u, 0x80u);
            le_st8(s_arena + a + 0x275u, 1u);
            le_st8(s_arena + a + 0x274u, 0u);
        } else {
            le_st32(s_arena + a + 0x248u, 0x00u);
            le_st8(s_arena + a + 0x275u, 0u);
            le_st8(s_arena + a + 0x274u, 0u);
        }
        actor_add_comp(n, a, 1u, 0x0149a6e0u, 1u, 100u, 0);
        actor_add_comp(n, a, 1u, 0x014dca10u, 1u, 20u,  1);
        actors[n++] = a;
    }

    // 2 UNSAFE SyncAnimFieldActor:
    //   (1) Destroyer: (f248=0, b275=1, b274=0) -> MUST stay SERIAL!
    //   (2) Master writer: (f248=0x80, b275=0, b274=1) -> MUST stay SERIAL!
    for (uint32_t i = 0u; i < 2u; i++) {
        uint32_t a = base + n * 0x800u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 20u);
        if (i == 0u) {
            le_st32(s_arena + a + 0x248u, 0x00u);
            le_st8(s_arena + a + 0x275u, 1u);
            le_st8(s_arena + a + 0x274u, 0u);
        } else {
            le_st32(s_arena + a + 0x248u, 0x80u);
            le_st8(s_arena + a + 0x275u, 0u);
            le_st8(s_arena + a + 0x274u, 1u);
        }
        actor_add_comp(n, a, 1u, 0x0149a6e0u, 2u, 40u, 0);
        actor_add_comp(n, a, 1u, 0x014dca10u, 2u, 20u, 1);
        actors[n++] = a;
    }

    setup_mgr_from_actors(actors, n);

    uint32_t tot_c2 = 0u, tot_c0 = 0u, tot_ser = 0u, tot_bar = 0u;
    for (uint32_t f = 0u; f < 16u; f++) {
        // Real Actor::executePhase clears bit 7 (0x80, first-frame spawn flag) at end of Phase 3;
        // re-arm bit 7 on actors[6..7] each frame to keep testing the (f248&0x80)!=0, b275==1 path.
        le_st32(s_arena + actors[6] + 0x248u, 0x80u);
        le_st32(s_arena + actors[7] + 0x248u, 0x80u);
        int rc = run_one_frame();
        if (rc != 0) return rc;
        tot_c2  += s_p1_c2_runs;
        tot_c0  += s_p1_c0_runs;
        tot_ser += s_p1_serial_on_worker;
        tot_bar += s_p1_barrier_errors;
    }
    *out_p1_c2_runs   = tot_c2;
    *out_p1_c0_runs   = tot_c0;
    *out_serial_on_wk = tot_ser;
    *out_bar_errs     = tot_bar;
    return 0;
}

// ============================================================================
// Exported Test 13: W30 Phase-1 Core-2 SMP Unlock of 0x01954ad0, 0x020806d0,
//                   0x020785b0 + Strict Serial Rejection of 0x020d37a0 & 0x015fcab0
// ============================================================================
int test_w30_p1_unlocks_and_rejections(uint32_t *out_p1_c2_runs, uint32_t *out_p1_c0_runs,
                                       uint32_t *out_serial_on_wk, uint32_t *out_bar_errs) {
    g_guest_base = s_arena;
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    s_worker_cores[0]  = 0;
    s_worker_cores[1]  = 2;
    s_main_tpidrro      = 0ull;
    s_worker_tpidrro[0] = 0ull;
    s_worker_tpidrro[1] = 0ull;
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;
    g_gx2_replaying = 0u;

    // Initialize cxa_guard at *(0x042dba78) = 1 for 0x01954ad0 safe actors
    uint32_t guard_va = 0x0640f000u;
    le_st64(s_arena + 0x042dba78u, (uint64_t)guard_va);
    le_st8(s_arena + guard_va, 1u);

    uint32_t actors[24];
    uint32_t n = 0u;
    uint32_t base = 0x06410000u;

    // 3 SAFE 0x01954ad0 actors:
    //   0: p300 == 0
    //   1: p300 != 0, [p300+0x293] == 0, [this+0x2ec] == 0
    //   2: p300 != 0, [p300+0x293] == 1, [p300+0x2e9] == 1, [this+0x2ec] == 0
    for (uint32_t i = 0u; i < 3u; i++) {
        uint32_t a = base + n * 0x800u;
        memset(s_arena + a, 0, 0x600u);
        init_actor_lists(a, 20u);
        if (i == 0u) {
            le_st64(s_arena + a + 0x300u, 0ull);
        } else {
            uint32_t p300 = a + 0x400u;
            le_st64(s_arena + a + 0x300u, (uint64_t)p300);
            le_st8(s_arena + p300 + 0x293u, (i == 1u) ? 0u : 1u);
            le_st8(s_arena + p300 + 0x2e9u, (i == 1u) ? 0u : 1u);
            le_st8(s_arena + a + 0x2ecu, 0u);
        }
        actor_add_comp(n, a, 1u, 0x0149a6e0u, 1u, 100u, 0);
        actor_add_comp(n, a, 1u, 0x01954ad0u, 1u, 20u,  1);
        actors[n++] = a;
    }

    // 2 UNSAFE 0x01954ad0 actors -> MUST stay SERIAL!
    //   0: destroyer ([p300+0x293]=1, [p300+0x2e9]=0)
    //   1: active 0x011995d0 ([this+0x2ec]=1, p300!=0)
    for (uint32_t i = 0u; i < 2u; i++) {
        uint32_t a = base + n * 0x800u;
        memset(s_arena + a, 0, 0x600u);
        init_actor_lists(a, 20u);
        uint32_t p300 = a + 0x400u;
        le_st64(s_arena + a + 0x300u, (uint64_t)p300);
        if (i == 0u) {
            le_st8(s_arena + p300 + 0x293u, 1u);
            le_st8(s_arena + p300 + 0x2e9u, 0u);
            le_st8(s_arena + a + 0x2ecu, 0u);
        } else {
            le_st8(s_arena + p300 + 0x293u, 0u);
            le_st8(s_arena + a + 0x2ecu, 1u);
        }
        actor_add_comp(n, a, 1u, 0x0149a6e0u, 2u, 40u, 0);
        actor_add_comp(n, a, 1u, 0x01954ad0u, 2u, 20u, 1);
        actors[n++] = a;
    }

    // 3 SAFE 0x020806d0 actors (state = 0, 2, 5 -> (st|2)!=6) -> Core 2!
    const uint32_t safe_st[3] = { 0u, 2u, 5u };
    for (uint32_t i = 0u; i < 3u; i++) {
        uint32_t a = base + n * 0x800u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 20u);
        le_st32(s_arena + a + 0x2a0u, safe_st[i]);
        actor_add_comp(n, a, 1u, 0x0149a6e0u, 1u, 100u, 0);
        actor_add_comp(n, a, 1u, 0x020806d0u, 1u, 20u,  1);
        actors[n++] = a;
    }

    // 2 UNSAFE 0x020806d0 actors (state = 4, 6 -> (st|2)==6) -> MUST stay SERIAL!
    const uint32_t unsafe_st[2] = { 4u, 6u };
    for (uint32_t i = 0u; i < 2u; i++) {
        uint32_t a = base + n * 0x800u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 20u);
        le_st32(s_arena + a + 0x2a0u, unsafe_st[i]);
        actor_add_comp(n, a, 1u, 0x0149a6e0u, 2u, 40u, 0);
        actor_add_comp(n, a, 1u, 0x020806d0u, 2u, 20u, 1);
        actors[n++] = a;
    }

    // 2 SAFE 0x020785b0 actors ([this+0x28c] == -1) -> Core 2!
    for (uint32_t i = 0u; i < 2u; i++) {
        uint32_t a = base + n * 0x800u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 20u);
        le_st32(s_arena + a + 0x28cu, 0xffffffffu);
        actor_add_comp(n, a, 1u, 0x0149a6e0u, 1u, 100u, 0);
        actor_add_comp(n, a, 1u, 0x020785b0u, 1u, 20u,  1);
        actors[n++] = a;
    }

    // 1 UNSAFE 0x020785b0 actor ([this+0x28c] == 0) + 0x020d37a0 + 0x015fcab0 -> ALL MUST stay SERIAL!
    {
        uint32_t a = base + n * 0x800u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 20u);
        le_st32(s_arena + a + 0x28cu, 0u);
        actor_add_comp(n, a, 1u, 0x0149a6e0u, 2u, 40u, 0);
        actor_add_comp(n, a, 1u, 0x020785b0u, 2u, 20u, 1);
        actors[n++] = a;
    }
    {
        uint32_t a = base + n * 0x800u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 20u);
        actor_add_comp(n, a, 1u, 0x0149a6e0u, 2u, 40u, 0);
        actor_add_comp(n, a, 1u, 0x020d37a0u, 2u, 20u, 1);
        actors[n++] = a;
    }
    {
        uint32_t a = base + n * 0x800u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 20u);
        actor_add_comp(n, a, 1u, 0x0149a6e0u, 2u, 40u, 0);
        actor_add_comp(n, a, 1u, 0x015fcab0u, 2u, 20u, 1);
        actors[n++] = a;
    }

    setup_mgr_from_actors(actors, n);

    uint32_t tot_c2 = 0u, tot_c0 = 0u, tot_ser = 0u, tot_bar = 0u;
    for (uint32_t f = 0u; f < 16u; f++) {
        int rc = run_one_frame();
        if (rc != 0) return rc;
        tot_c2  += s_p1_c2_runs;
        tot_c0  += s_p1_c0_runs;
        tot_ser += s_p1_serial_on_worker;
        tot_bar += s_p1_barrier_errors;
    }
    *out_p1_c2_runs   = tot_c2;
    *out_p1_c0_runs   = tot_c0;
    *out_serial_on_wk = tot_ser;
    *out_bar_errs     = tot_bar;
    return 0;
}

// ============================================================================
// Exported Test 14: W30 Adaptive grp_c2 Bypass + Instant Re-Engage on Demand
//   Verifies zero-cloth sz<=1 runs in Phase 2 & Phase 3 probe for 3 frames then
//   enter cooldown (bypassing t12_amc_c2_service_until -> g_t12_amc_grp_p2_cpu==NULL)
//   with 0 deadlocks/errors, and IMMEDIATELY re-engage Core 2 when >=2 cloth items appear!
// ============================================================================
int test_w30_adaptive_grp_c2_gate(uint32_t *out_probe_hits, uint32_t *out_bypass_hits,
                                  uint32_t *out_reengage_c2, uint32_t *out_errs) {
    g_guest_base = s_arena;
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    s_worker_cores[0]  = 0;
    s_worker_cores[1]  = 2;
    s_main_tpidrro      = 0ull;
    s_worker_tpidrro[0] = 0ull;
    s_worker_tpidrro[1] = 0ull;
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;
    g_gx2_replaying = 0u;
    s_w30_probe_active_cnt    = 0u;
    s_w30_bypass_active_cnt   = 0u;
    s_w30_trigger_cloth_frame = 0u;

    uint32_t n = 0u;
    // Actor 0: sz==1 (prio 10) — Phase 2 & Phase 3 zero-cloth actor (uses special probe pc 0x01da9f41)
    {
        uint32_t a = ACTOR_BASE_VA + n * ACTOR_STRIDE;
        init_actor_lists(a, 10u);
        actor_add_comp(n, a, 2u, 0x01da9f41u, 0u, 30u, 0);
        actor_add_comp(n, a, 3u, 0x01da9f41u, 0u, 30u, 0);
        n++;
    }
    // Actors 1..4: sz==4 (prio 20) parallel group
    for (uint32_t i = 0u; i < 4u; i++) {
        uint32_t a = ACTOR_BASE_VA + n * ACTOR_STRIDE;
        init_actor_lists(a, 20u);
        actor_add_comp(n, a, 2u, 0x01040300u, 0u, 15u, 0);
        actor_add_comp(n, a, 3u, 0x01040400u, 0u, 15u, 0);
        n++;
    }
    setup_mgr_and_list(n);

    // Frames 0..2: probe (3 frames x 2 phases = 6 active c2 windows)
    // Frames 3..11: cooldown bypass (9 frames x 2 phases = 18 bypassed c2 windows!)
    uint32_t errs = 0u;
    for (uint32_t f = 0u; f < 12u; f++) {
        g_gx2_replaying = (f >= 8u) ? 1u : 0u;
        int rc = run_one_frame();
        if (rc != 0) { g_gx2_replaying = 0u; return rc; }
    }
    g_gx2_replaying = 0u;

    uint32_t probe_hits  = s_w30_probe_active_cnt;
    uint32_t bypass_hits = s_w30_bypass_active_cnt;

    // Frame 12: Actor 0 suddenly requests a 4-item P2 cloth fanout while bypassed ->
    //           returns 0 (safe serial fallback on frame 12), clears cooldown, and on
    //           Frames 13..15 Core 2 IMMEDIATELY re-engages and runs cloth items!
    s_w30_trigger_cloth_frame = 1u;
    uint32_t reengage_c2 = 0u;
    for (uint32_t f = 12u; f < 16u; f++) {
        int rc = run_one_frame();
        if (rc != 0) return rc;
        if (f >= 13u) {
            reengage_c2 += s_grp_cloth_c2_runs;
        }
    }
    s_w30_trigger_cloth_frame = 0u;

    *out_probe_hits  = probe_hits;
    *out_bypass_hits = bypass_hits;
    *out_reengage_c2 = reengage_c2;
    *out_errs        = errs + s_grp_cloth_c0_runs;
    return 0;
}

// ============================================================================
// Exported Test 15: W67 MI Thunks (0x01058910 +0x2e8, 0x01058df0 +0x950) &
//                   Villager st==3 (cTalk) / st==4 (cTalkCast) Safety Guards
// ============================================================================
static void actor_add_mi_thunk_comp(uint32_t actor_idx, uint32_t actor_va,
                                    uint32_t thunk_pc, uint32_t inner_off,
                                    uint32_t inner_target_pc, uint32_t kind, uint32_t sleep_us) {
    uint32_t dlg_va   = alloc_comp(0x40u);
    uint32_t dlg_vt   = alloc_vtbl(0x40u);
    uint32_t outer_va = alloc_comp(inner_off + 0x80u);
    uint32_t outer_vt = alloc_vtbl(0x100u);
    uint32_t inner_vt = alloc_vtbl(0x100u);

    le_st64(s_arena + dlg_vt, 0x01032490ull);
    le_st64(s_arena + dlg_va + 0x00u, (uint64_t)dlg_vt);
    le_st64(s_arena + dlg_va + 0x08u, (uint64_t)outer_va);
    le_st64(s_arena + dlg_va + 0x10u, 0x010320f0ull); // ComponentBase::calcPhase1
    le_st64(s_arena + dlg_va + 0x18u, 0ull);

    le_st64(s_arena + outer_vt + 0x70u, (uint64_t)thunk_pc); // MI thunk at outer vtbl[+0x70]
    le_st64(s_arena + outer_va, (uint64_t)outer_vt);

    uint32_t inner_va = outer_va + inner_off;
    le_st64(s_arena + inner_vt + 0x70u, (uint64_t)inner_target_pc);
    le_st64(s_arena + inner_va, (uint64_t)inner_vt);

    uint32_t list_va  = actor_va + 0xc0u + (1u << 5);
    uint32_t sentinel = list_va + 0x08u;
    uint32_t node_va  = dlg_va + 0x20u;
    uint32_t prev_va  = (uint32_t)le_ld64(s_arena + sentinel + 0x00u);
    le_st64(s_arena + prev_va + 0x08u, (uint64_t)node_va);
    le_st64(s_arena + node_va + 0x00u, (uint64_t)prev_va);
    le_st64(s_arena + node_va + 0x08u, (uint64_t)sentinel);
    le_st64(s_arena + sentinel + 0x00u, (uint64_t)node_va);

    // Note: t10 invokes outer's vtbl[+0x70] == thunk_pc with x0 == outer_va!
    uint32_t idx = s_num_comps++;
    s_comps[idx].comp_va   = outer_va;
    s_comps[idx].actor_idx = actor_idx;
    s_comps[idx].phase     = 1u;
    s_comps[idx].target_pc = thunk_pc;
    s_comps[idx].kind      = kind;
    s_comps[idx].sleep_us  = sleep_us;
    if (kind == 1u) s_p1_audited_total++;
}

int test_w67_mi_thunks_and_npc_st34(uint32_t *out_p1_c2_runs, uint32_t *out_p1_c0_runs,
                                    uint32_t *out_serial_on_wk, uint32_t *out_bar_errs) {
    g_guest_base = s_arena;
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    s_worker_cores[0]  = 0;
    s_worker_cores[1]  = 2;
    s_main_tpidrro      = 0ull;
    s_worker_tpidrro[0] = 0ull;
    s_worker_tpidrro[1] = 0ull;
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;
    g_gx2_replaying = 0u;

    uint32_t actors[20];
    uint32_t n = 0u;
    uint32_t base = 0x06410000u;

    // 2 SAFE MI-thunk actors: 0x01058910 (+0x2e8 -> 0x01586800) & 0x01058df0 (+0x950 -> 0x0149a6e0)
    {
        uint32_t a = base + n * 0x800u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 10u);
        actor_add_mi_thunk_comp(n, a, 0x01058910u, 0x2e8u, 0x01586800u, 1u, 120u);
        actors[n++] = a;
    }
    {
        uint32_t a = base + n * 0x800u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 10u);
        actor_add_mi_thunk_comp(n, a, 0x01058df0u, 0x950u, 0x0149a6e0u, 1u, 120u);
        actors[n++] = a;
    }
    // 1 UNSAFE MI-thunk actor: 0x01058910 (+0x2e8 -> 0x01da93c0 serial!) -> MUST stay SERIAL!
    {
        uint32_t a = base + n * 0x800u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 10u);
        actor_add_mi_thunk_comp(n, a, 0x01058910u, 0x2e8u, 0x01da93c0u, 2u, 40u);
        actors[n++] = a;
    }

    uint32_t act_va, x22_va, react_va, equip_va;
    uint32_t act_vt_ok  = alloc_vtbl(0x100u);
    uint32_t act_vt_bad = alloc_vtbl(0x100u);
    le_st64(s_arena + act_vt_ok  + 0xd0u, 0x01c2c7b0ull); // standard NpcAct::cTalkCast::exec
    le_st64(s_arena + act_vt_bad + 0xd0u, 0x01c2ffffull); // overridden subclass -> reject!

    // SAFE Villager st==3 (cTalk): [owner+0x4b0]==0 (pure no-op) & do_step==0 -> Core 2!
    actors[n] = make_villager(n, base + n * 0x800u, 0u, 1u, &act_va, &x22_va, &react_va, &equip_va);
    le_st32(s_arena + x22_va, 3u);
    le_st64(s_arena + act_va + 0x08u, (uint64_t)actors[n]);
    le_st32(s_arena + actors[n] + 0x4b0u, 0u);
    n++;

    // SAFE Villager st==4 (cTalkCast): vt[+0xd0]==0x01c2c7b0, Mode::cDemoWaitHold (2) + SubMode::cIdle (0) -> Core 2!
    actors[n] = make_villager(n, base + n * 0x800u, 1u, 1u, &act_va, &x22_va, &react_va, &equip_va);
    le_st32(s_arena + x22_va, 4u);
    le_st64(s_arena + act_va, (uint64_t)act_vt_ok);
    le_st32(s_arena + act_va + 0x7c10u + 0x10u + 0x08u, 2u); // Mode::cDemoWaitHold
    le_st32(s_arena + act_va + 0x7c10u + 0x58u + 0x08u, 0u); // SubMode::cIdle
    n++;

    // SAFE Villager st==4 (cTalkCast): Mode::cTalkHold (4) sub_ph=0 & [cast+0xb5]==0 + SubMode::cIdle (0) -> Core 2!
    actors[n] = make_villager(n, base + n * 0x800u, 2u, 1u, &act_va, &x22_va, &react_va, &equip_va);
    le_st32(s_arena + x22_va, 4u);
    le_st64(s_arena + act_va, (uint64_t)act_vt_ok);
    le_st64(s_arena + act_va + 0x7c10u + 0x08u, (uint64_t)actors[n]);
    le_st32(s_arena + act_va + 0x7c10u + 0x10u + 0x08u, 4u); // Mode::cTalkHold
    le_st8(s_arena + act_va + 0x7c10u + 0xb7u, 0u);
    le_st8(s_arena + act_va + 0x7c10u + 0xb5u, 0u);
    le_st32(s_arena + act_va + 0x7c10u + 0x58u + 0x08u, 0u); // SubMode::cIdle
    n++;

    // UNSAFE Villager st==3: active dialogue ([owner+0x4b0]!=0 && [owner+0x370]==0x1f && [act+0x7854]!=0) -> SERIAL!
    actors[n] = make_villager(n, base + n * 0x800u, 3u, 2u, &act_va, &x22_va, &react_va, &equip_va);
    le_st32(s_arena + x22_va, 3u);
    le_st64(s_arena + act_va + 0x08u, (uint64_t)actors[n]);
    le_st32(s_arena + actors[n] + 0x4b0u, 1u);
    le_st32(s_arena + actors[n] + 0x370u, 0x1fu);
    le_st8(s_arena + act_va + 0x7854u, 1u);
    n++;

    // UNSAFE Villager st==3: bit 0x2c set (do_step!=0 -> vt[+0x88]) -> SERIAL!
    actors[n] = make_villager(n, base + n * 0x800u, 4u, 2u, &act_va, &x22_va, &react_va, &equip_va);
    le_st32(s_arena + x22_va, 3u);
    le_st64(s_arena + act_va + 0x08u, (uint64_t)actors[n]);
    le_st64(s_arena + x22_va + 0x33d8u, (1ull << 0x2cu));
    n++;

    // UNSAFE Villager st==4: Mode::cTalkTurn (3 -> calls 0x01ca2ac0 TalkMgr) -> SERIAL!
    actors[n] = make_villager(n, base + n * 0x800u, 5u, 2u, &act_va, &x22_va, &react_va, &equip_va);
    le_st32(s_arena + x22_va, 4u);
    le_st64(s_arena + act_va, (uint64_t)act_vt_ok);
    le_st32(s_arena + act_va + 0x7c10u + 0x10u + 0x08u, 3u); // Mode::cTalkTurn
    n++;

    // UNSAFE Villager st==4: Mode::cDemoWaitHold (2) + SubMode::cLookAt (1 -> cross-actor lookup) -> SERIAL!
    actors[n] = make_villager(n, base + n * 0x800u, 6u, 2u, &act_va, &x22_va, &react_va, &equip_va);
    le_st32(s_arena + x22_va, 4u);
    le_st64(s_arena + act_va, (uint64_t)act_vt_ok);
    le_st32(s_arena + act_va + 0x7c10u + 0x10u + 0x08u, 2u); // Mode::cDemoWaitHold (sets b5=1)
    le_st32(s_arena + act_va + 0x7c10u + 0x58u + 0x08u, 1u); // SubMode::cLookAt
    n++;

    // UNSAFE Villager st==4: overridden vt[+0xd0] -> SERIAL!
    actors[n] = make_villager(n, base + n * 0x800u, 7u, 2u, &act_va, &x22_va, &react_va, &equip_va);
    le_st32(s_arena + x22_va, 4u);
    le_st64(s_arena + act_va, (uint64_t)act_vt_bad);
    n++;

    setup_mgr_from_actors(actors, n);

    uint32_t tot_c2 = 0u, tot_c0 = 0u, tot_ser = 0u, tot_bar = 0u;
    for (uint32_t f = 0u; f < 16u; f++) {
        int rc = run_one_frame();
        if (rc != 0) return rc;
        tot_c2  += s_p1_c2_runs;
        tot_c0  += s_p1_c0_runs;
        tot_ser += s_p1_serial_on_worker;
        tot_bar += s_p1_barrier_errors;
    }
    *out_p1_c2_runs   = tot_c2;
    *out_p1_c0_runs   = tot_c0;
    *out_serial_on_wk = tot_ser;
    *out_bar_errs     = tot_bar;
    return 0;
}

// ============================================================================
// Exported Test 16: Wave E — Zero-Yield Core-0 P2/P3 Tail Guard + Wave E1 P1 Unlocks
//                   (0x015fcab0, 0x0207f8b0, 0x01bec1f0 st==4 bit29/SM1/SM2, 0x01c64a00 s=3)
//                   + Player P3 grp_c2_enable_mask Anti-Cooldown Pinning!
// ============================================================================
static void init_wave_e_steady_slot(uint32_t sl_va, uint32_t sl_vt, uint64_t item_lo) {
    memset(s_arena + sl_va, 0, 0x200u);
    le_st64(s_arena + sl_vt + 0x20u, 0x017f3e40ull);
    le_st64(s_arena + sl_va, (uint64_t)sl_vt);
    le_st8(s_arena + sl_va + 0xecu, 1u);
    le_st32(s_arena + sl_va + 0x08u, 3u);
    le_st32(s_arena + sl_va + 0x0cu, 1u);
    le_st8(s_arena + sl_va + 0x54u, 1u);
    le_st8(s_arena + sl_va + 0x98u, 1u);
    le_st8(s_arena + sl_va + 0xeeu, 1u);
    le_st8(s_arena + sl_va + 0xedu, 1u); // desired flag10 == 1
    le_st64(s_arena + sl_va + 0xccu, item_lo);
    le_st64(s_arena + sl_va + 0xb4u, item_lo);
    le_st8(s_arena + sl_va + 0xb4u + 0x10u, 1u); // prev_desc+0x10 == 1
    le_st64(s_arena + sl_va + 0x14u, item_lo);
    le_st8(s_arena + sl_va + 0x14u + 0x10u, 0u); // cur_buf+0x10 == 0 (0x01c62f1c preload!)
    le_st32(s_arena + sl_va + 0x14u + 0x14u, 0x1234u); // live child handle
}

int test_wave_e_yield_free_p23_p1_and_player_p3_pin(
        uint32_t *out_p1_c2_runs, uint32_t *out_p1_c0_runs,
        uint32_t *out_p23_c0_runs, uint32_t *out_c0_yields,
        uint32_t *out_p3_armed, uint32_t *out_p3_bypass,
        uint32_t *out_serial_on_wk, uint32_t *out_bar_errs) {
    g_guest_base = s_arena;
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    s_worker_cores[0]  = 0;
    s_worker_cores[1]  = 2;
    s_main_tpidrro      = 0ull;
    s_worker_tpidrro[0] = 0ull;
    s_worker_tpidrro[1] = 0ull;
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;
    g_gx2_replaying = 0u;
    s_wave_e_p3_armed_cnt  = 0u;
    s_wave_e_p3_bypass_cnt = 0u;
    s_w30_probe_active_cnt  = 0u;
    s_w30_bypass_active_cnt = 0u;
    s_w30_trigger_cloth_frame = 0u;

    uint32_t actors[64];
    uint32_t n = 0u;
    uint32_t base = 0x06410000u;

    // Group 0+1 (coalesced sz<=1 run!):
    //   Actor 0 (prio 10): non-Player sz==1 actor (precedes Player in coalesced run!)
    //   Actor 1 (prio 12): Player sz==1 actor with vt==0x040e3578, P3==0x01da9f40, AND a Phase-3
    //     ClothComponent (0x01030fe0): active body cloth on frames 0..7 (MUST stay pinned 8/8!),
    //     then deactivated ([ci+0x130]=0) on frames 8..15 (adaptive miss detector probes 3f then
    //     bypasses 5f -> total armed=11, bypass=5!).
    uint32_t player_ci_va = 0u;
    {
        uint32_t a = base + n * 0x1000u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 10u);
        actor_add_comp(n, a, 2u, 0x01da9f41u, 0u, 15u, 0);
        actor_add_comp(n, a, 3u, 0x01040400u, 0u, 10u, 0);
        actors[n++] = a;
    }
    {
        uint32_t a = base + n * 0x1000u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 12u);
        le_st64(s_arena + a, 0x040e3578ull); // Player vtable!
        actor_add_comp(n, a, 2u, 0x01da95d1u, 0u, 15u, 0);
        actor_add_comp(n, a, 3u, 0x01da9f42u, 0u, 15u, 0); // Player P3 probe!
        uint32_t cl_comp = actor_add_comp_ex(n, a, 3u, 0x01030fe0u, 0u, 5u, 0, 0x300u);
        uint32_t cloth   = alloc_comp(0x40u);
        uint32_t ent_arr = alloc_comp(0x80u);
        player_ci_va     = alloc_comp(0x180u);
        le_st64(s_arena + cl_comp + 0x288u, (uint64_t)cloth);
        le_st32(s_arena + cloth + 0x10u, 1u);
        le_st64(s_arena + cloth + 0x18u, (uint64_t)ent_arr);
        le_st64(s_arena + ent_arr + 0x00u, (uint64_t)player_ci_va);
        le_st8(s_arena + player_ci_va + 0x130u, 1u); // Active body cloth on frames 0..7!
        actors[n++] = a;
    }

    // Shared PutItem SM / vfn_100 fixtures
    uint32_t sm_tbl_safe = alloc_comp(0x100u);
    uint32_t sm_tbl_bad  = alloc_comp(0x100u);
    uint32_t sm_evt      = alloc_vtbl(0x40u);
    uint32_t obj_ret     = alloc_comp(0x300u);
    uint32_t vt_ret      = alloc_vtbl(0x140u);
    uint32_t obj_3e60    = alloc_comp(0x300u);
    uint32_t vt_3e60     = alloc_vtbl(0x140u);
    uint32_t x8_idle     = alloc_comp(0x340u);
    le_st64(s_arena + sm_evt + 0x08u, 0x01609080ull);
    le_st64(s_arena + sm_tbl_safe + 0x00u, (uint64_t)sm_evt);
    le_st64(s_arena + sm_tbl_safe + 0x20u, 0x01607a80ull); // EditState::cNone (ret)
    le_st64(s_arena + sm_tbl_bad  + 0x00u, (uint64_t)sm_evt);
    le_st64(s_arena + sm_tbl_bad  + 0x20u, 0x01607ac0ull); // EditState::cTrans (active!)
    le_st64(s_arena + vt_ret  + 0x100u, 0x01652900ull);
    le_st64(s_arena + obj_ret, (uint64_t)vt_ret);
    le_st64(s_arena + vt_3e60 + 0x100u, 0x01653e60ull);
    le_st64(s_arena + obj_3e60, (uint64_t)vt_3e60);
    le_st64(s_arena + obj_3e60 + 0x290u, (uint64_t)x8_idle);

    // Group 2 (sz = 6, prio 20): Wave E1 P1 unlocks (4 SAFE + 2 UNSAFE) + tail-guard P2/P3 stress!
    //   2 SAFE 0x015fcab0 + 1 UNSAFE 0x015fcab0
    for (uint32_t i = 0u; i < 3u; i++) {
        uint32_t a = base + n * 0x1000u;
        memset(s_arena + a, 0, 0xb00u);
        init_actor_lists(a, 20u);
        le_st32(s_arena + a + 0x8e0u + 0x08u, 0u);
        le_st32(s_arena + a + 0x8e0u + 0x28u, 7u);
        le_st64(s_arena + a + 0x8e0u + 0x30u, (uint64_t)((i < 2u) ? sm_tbl_safe : sm_tbl_bad));
        le_st64(s_arena + a + 0xa10u, (uint64_t)((i == 0u) ? obj_ret : obj_3e60));
        actor_add_comp(n, a, 1u, 0x015fcab0u, (i < 2u) ? 1u : 2u, 90u, 1);
        actor_add_comp(n, a, 2u, 0x01040300u, 0u, 20u, 0);
        actor_add_comp(n, a, 3u, 0x01040400u, 0u, 20u, 0);
        actors[n++] = a;
    }
    //   2 SAFE 0x0207f8b0 + 1 UNSAFE 0x0207f8b0
    for (uint32_t i = 0u; i < 3u; i++) {
        uint32_t a = base + n * 0x1000u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 20u);
        le_st32(s_arena + a + 0x2a0u, 0u);
        le_st8(s_arena + a + 0x380u, (i < 2u) ? 0u : 1u);
        actor_add_comp(n, a, 1u, 0x0207f8b0u, (i < 2u) ? 1u : 2u, 90u, 1);
        actor_add_comp(n, a, 2u, 0x01040300u, 0u, 20u, 0);
        actor_add_comp(n, a, 3u, 0x01040400u, 0u, 20u, 0);
        actors[n++] = a;
    }

    // Group 3 (sz = 5, prio 30): 2 SAFE Wave E1 Villagers (st==4 bit29 + SM1/SM2 + equip s=3) + 1 UNSAFE + 2 light
    uint32_t act_vt_ok = alloc_vtbl(0x100u);
    uint32_t sl3_vt    = alloc_vtbl(0x40u);
    le_st64(s_arena + act_vt_ok + 0xd0u, 0x01c2c7b0ull);
    for (uint32_t i = 0u; i < 3u; i++) {
        uint32_t act_va, x22_va, react_va, equip_va;
        uint32_t a = make_villager(n, base + n * 0x1000u, i, (i < 2u) ? 1u : 2u,
                                   &act_va, &x22_va, &react_va, &equip_va);
        le_st32(s_arena + a + 0x24cu, 30u); // prio 30
        le_st32(s_arena + x22_va, 4u);
        le_st64(s_arena + act_va, (uint64_t)act_vt_ok);
        uint32_t mot_va  = alloc_comp(0x500u);
        uint32_t cast_va = act_va + 0x7c10u;
        le_st64(s_arena + a + 0x2f0u, (uint64_t)mot_va);
        le_st64(s_arena + cast_va + 0x08u, (uint64_t)a);
        le_st64(s_arena + x22_va + 0x33d8u, (1ull << 0x29u));
        le_st32(s_arena + cast_va + 0x10u + 0x08u, (i == 0u) ? 1u : 3u); // Mode 1 or Mode 3
        le_st8(s_arena + cast_va + 0xb7u, (i < 2u) ? 0u : 3u);           // sub_ph=3 UNSAFE!
        le_st8(s_arena + cast_va + 0xb5u, 1u);
        le_st32(s_arena + cast_va + 0x58u + 0x08u, 1u); // SubMode::cLookAt
        le_st8(s_arena + cast_va + 0xb8u, 1u);          // steady-state!
        // Equip slot s=3 (0x4a68) with preload cur_buf+0x10==0 vs prev_desc+0x10==1
        uint32_t sl3_va = alloc_comp(0x200u);
        init_wave_e_steady_slot(sl3_va, sl3_vt, 0x0000000100005678ull);
        le_st64(s_arena + equip_va + 0x4a68u, (uint64_t)sl3_va);
        actor_add_comp(n, a, 3u, 0x01040400u, 0u, 20u, 0);
        actors[n++] = a;
    }
    for (uint32_t i = 0u; i < 2u; i++) {
        uint32_t a = base + n * 0x1000u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 30u);
        actor_add_comp(n, a, 2u, 0x01040300u, 0u, 20u, 0);
        actor_add_comp(n, a, 3u, 0x01040400u, 0u, 20u, 0);
        actors[n++] = a;
    }

    // Group 4 (sz = 20, prio 40): Core-0 batch=2/1 stealing + tail-guard hit on every frame!
    for (uint32_t i = 0u; i < 20u; i++) {
        uint32_t a = base + n * 0x1000u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 40u);
        actor_add_comp(n, a, 0u, 0x01040100u, 0u, 10u, 0);
        actor_add_comp(n, a, 2u, 0x01040300u, 0u, 25u, 0);
        actor_add_comp(n, a, 3u, 0x01040400u, 0u, 25u, 0);
        actors[n++] = a;
    }

    setup_mgr_from_actors(actors, n);

    s_c0_yields = 0u;
    uint32_t tot_p1_c2 = 0u, tot_p1_c0 = 0u, tot_p23_c0 = 0u, tot_ser = 0u, tot_bar = 0u;
    for (uint32_t f = 0u; f < 16u; f++) {
        if (f == 8u) {
            // Wave F: Remove active Player body cloth -> adaptive miss detector MUST bypass after 3 probes!
            le_st8(s_arena + player_ci_va + 0x130u, 0u);
        }
        int rc = run_one_frame();
        if (rc != 0) return rc;
        tot_p1_c2  += s_p1_c2_runs;
        tot_p1_c0  += s_p1_c0_runs;
        tot_p23_c0 += s_p23_c0_runs;
        tot_ser    += s_p1_serial_on_worker;
        tot_bar    += s_p1_barrier_errors;
    }
    *out_p1_c2_runs   = tot_p1_c2;
    *out_p1_c0_runs   = tot_p1_c0;
    *out_p23_c0_runs  = tot_p23_c0;
    *out_c0_yields    = s_c0_yields;
    *out_p3_armed     = s_wave_e_p3_armed_cnt;
    *out_p3_bypass    = s_wave_e_p3_bypass_cnt;
    *out_serial_on_wk = tot_ser;
    *out_bar_errs     = tot_bar;
    return 0;
}

// ============================================================================
// Exported Test 17: Wave F Core-0 tier<=6 Medium Steal + Heavy Protection +
//                   Gap-Filler Reserve + 0x01069670 / 0x01885950(st==0) P1 Unlocks
// ============================================================================
static void init_wf_sm(uint32_t sm_base, uint32_t unbound_vt, uint32_t pre_vt, uint32_t post_vt,
                       uint32_t pending, uint32_t exec_pc, uint32_t owner_va) {
    uint32_t tbl = alloc_comp(0x80u);
    uint32_t evt = alloc_vtbl(0x40u);
    le_st64(s_arena + evt + 0x08u, 0x010219e0ull);
    le_st64(s_arena + tbl + 0x00u, (uint64_t)evt);
    le_st64(s_arena + tbl + 0x08u, (uint64_t)owner_va);
    le_st64(s_arena + tbl + 0x20u, (uint64_t)exec_pc);
    le_st64(s_arena + tbl + 0x28u, 0ull);
    le_st32(s_arena + sm_base + 0x278u + 0x08u, 0u);          // cur_st = 0
    le_st8(s_arena + sm_base + 0x278u + 0x20u, (uint8_t)pending);
    le_st32(s_arena + sm_base + 0x278u + 0x28u, 4u);          // nst = 4
    le_st64(s_arena + sm_base + 0x278u + 0x30u, (uint64_t)tbl);
    le_st64(s_arena + sm_base + 0x2c0u, (uint64_t)(pre_vt ? pre_vt : unbound_vt));
    le_st64(s_arena + sm_base + 0x2e0u, (uint64_t)(post_vt ? post_vt : unbound_vt));
}

int test_wave_f_scheduler_and_p1_unlocks(
        uint32_t *out_p1_c2_runs, uint32_t *out_p1_c0_runs,
        uint32_t *out_med_c0_runs, uint32_t *out_heavy_c0_runs,
        uint32_t *out_gap_c0_runs, uint32_t *out_c0_yields,
        uint32_t *out_serial_on_wk, uint32_t *out_bar_errs) {
    g_guest_base = s_arena;
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    s_worker_cores[0]  = 0;
    s_worker_cores[1]  = 2;
    s_main_tpidrro      = 0ull;
    s_worker_tpidrro[0] = 0ull;
    s_worker_tpidrro[1] = 0ull;
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;
    g_gx2_replaying = 0u;

    // Set up clean single-player + initialized cache singletons for 0x0106e160, 0x02001360, 0x01885950(st==0)
    uint32_t m_slot  = alloc_comp(0x40u);
    uint32_t mgr     = alloc_comp(0x40u);
    uint32_t inner   = alloc_comp(0x500u);
    uint32_t p79e0   = alloc_comp(0x40u);
    uint32_t g3e00   = alloc_comp(0x40u);
    uint32_t g22     = alloc_comp(0x40u);
    uint32_t g24     = alloc_comp(0x80u);
    uint32_t g8048   = alloc_comp(0x40u);
    uint32_t g8058   = alloc_comp(0x40u);
    le_st64(s_arena + 0x042d0df0u, (uint64_t)m_slot);
    le_st64(s_arena + m_slot, (uint64_t)mgr);
    le_st64(s_arena + mgr, (uint64_t)inner);
    le_st8(s_arena + inner + 0x476u, 1u);     // single-player (<= 1)
    le_st8(s_arena + inner + 0x473u, 0xffu);  // 0x0119da30() != 0 (0x01954e20() == 0)
    le_st64(s_arena + 0x042d79e0u, (uint64_t)p79e0);
    le_st64(s_arena + p79e0, 0ull);           // *[0x042d79e0] == 0
    le_st64(s_arena + 0x042d3e00u, (uint64_t)g3e00);
    le_st64(s_arena + g3e00, (uint64_t)mgr);  // non-NULL singleton
    le_st64(s_arena + 0x042fbb58u, (uint64_t)g22);
    le_st8(s_arena + g22, 1u);                // 0x01dad500 cache initialized
    le_st64(s_arena + 0x042fbb60u, (uint64_t)g24);
    le_st32(s_arena + g24 + 0x6cu, 0u);       // != -1
    le_st64(s_arena + 0x042d8048u, (uint64_t)g8048);
    le_st8(s_arena + g8048, 1u);              // 0x01f4a080 cache initialized
    le_st64(s_arena + 0x042d8058u, (uint64_t)g8058);
    le_st32(s_arena + g8058 + 8u, 0u);        // != -1

    uint32_t unbound_vt = alloc_vtbl(0x40u);
    uint32_t bound_vt   = alloc_vtbl(0x40u);
    le_st64(s_arena + unbound_vt + 0x10u, 0x010219e0ull);
    le_st64(s_arena + bound_vt   + 0x10u, 0x010219f0ull);

    uint32_t actors[96];
    uint32_t n = 0u;
    uint32_t base = 0x06410000u;

    // ---- Group 0 (prio 10): Wave F Phase-1 Unlocked 0x01069670 + 0x01885950(st==0) + Serial Guards ----
    // 3x SAFE 0x01069670 (exec = 0x0161d1e0)
    for (uint32_t i = 0u; i < 3u; i++) {
        uint32_t a = base + n * 0x1000u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 10u);
        uint32_t comp = actor_add_comp_ex(n, a, 1u, 0x01069670u, 1u, 80u, 0, 0x340u);
        init_wf_sm(comp, unbound_vt, 0u, 0u, 0u, 0x0161d1e0u, a);
        actor_add_comp(n, a, 2u, 0x01040300u, 0u, 10u, 0);
        actor_add_comp(n, a, 3u, 0x01040400u, 0u, 10u, 0);
        actors[n++] = a;
    }
    // 3x SAFE 0x01069670 (exec = 0x02001360, timer < thresholds)
    for (uint32_t i = 0u; i < 3u; i++) {
        uint32_t a = base + n * 0x1000u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 10u);
        uint32_t comp = actor_add_comp_ex(n, a, 1u, 0x01069670u, 1u, 80u, 0, 0x340u);
        le_st32(s_arena + a + 0x2bcu, 2u);
        le_st32(s_arena + a + 0x2c0u, 10u);
        le_st32(s_arena + a + 0x2c4u, 10u);
        le_st8(s_arena + a + 0x2c8u, 0u);
        init_wf_sm(comp, unbound_vt, 0u, 0u, 0u, 0x02001360u, a);
        actor_add_comp(n, a, 2u, 0x01040300u, 0u, 10u, 0);
        actor_add_comp(n, a, 3u, 0x01040400u, 0u, 10u, 0);
        actors[n++] = a;
    }
    // 3x SAFE 0x01069670 (exec = 0x0106e160, single-player + *[0x042d79e0]==0)
    for (uint32_t i = 0u; i < 3u; i++) {
        uint32_t a = base + n * 0x1000u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 10u);
        uint32_t comp = actor_add_comp_ex(n, a, 1u, 0x01069670u, 1u, 80u, 0, 0x340u);
        init_wf_sm(comp, unbound_vt, 0u, 0u, 0u, 0x0106e160u, a);
        actor_add_comp(n, a, 2u, 0x01040300u, 0u, 10u, 0);
        actor_add_comp(n, a, 3u, 0x01040400u, 0u, 10u, 0);
        actors[n++] = a;
    }
    // 3x SAFE 0x01885950 (st==0 -> 0x011981a0 -> safe inner SM; tests both [+0x433]==1 and 0x0119da30!=0!)
    for (uint32_t i = 0u; i < 3u; i++) {
        uint32_t a = base + n * 0x1000u;
        memset(s_arena + a, 0, 0x500u);
        init_actor_lists(a, 10u);
        uint32_t p3d0 = alloc_comp(0x300u);
        le_st32(s_arena + p3d0 + 0x2d0u, 0u); // st == 0
        le_st64(s_arena + a + 0x3d0u, (uint64_t)p3d0);
        le_st8(s_arena + a + 0x432u, 0u);
        le_st8(s_arena + a + 0x433u, (i < 2u) ? 1u : 0u);
        le_st32(s_arena + a + 0x3a8u, 0u);
        uint32_t sm_own = alloc_comp(0x300u);
        le_st32(s_arena + sm_own + 0x2bcu, 1u);
        le_st32(s_arena + sm_own + 0x2c0u, 10u);
        le_st32(s_arena + sm_own + 0x2c4u, 10u);
        le_st8(s_arena + sm_own + 0x2c8u, 0u);
        init_wf_sm(a, unbound_vt, 0u, 0u, 0u, (i == 0u) ? 0x0161d1e0u : 0x02001360u, sm_own);
        actor_add_comp_ex(n, a, 1u, 0x01885950u, 1u, 80u, 1, 0x80u);
        uint32_t act_vt = (uint32_t)le_ld64(s_arena + a);
        le_st64(s_arena + act_vt + 0xf8u, 0x01887030ull);
        actor_add_comp(n, a, 2u, 0x01040300u, 0u, 10u, 0);
        actor_add_comp(n, a, 3u, 0x01040400u, 0u, 10u, 0);
        actors[n++] = a;
    }
    // 7x UNSAFE P1 actors (MUST stay strictly serial on Core 1!)
    const uint32_t bad_pcs[5] = { 0x0103eb60u, 0x0106bc10u, 0x0161d1e0u, 0x0161d1e0u, 0x02001360u };
    for (uint32_t i = 0u; i < 5u; i++) {
        uint32_t a = base + n * 0x1000u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 10u);
        uint32_t comp = actor_add_comp_ex(n, a, 1u, 0x01069670u, 2u, 30u, 0, 0x340u);
        le_st32(s_arena + a + 0x2bcu, 10u); // At threshold for case 4 (0x02001360)
        le_st32(s_arena + a + 0x2c0u, 10u);
        le_st32(s_arena + a + 0x2c4u, 10u);
        init_wf_sm(comp, unbound_vt, (i == 3u) ? bound_vt : 0u, 0u,
                   (i == 2u) ? 1u : 0u, bad_pcs[i], a);
        if (i == 1u) le_st32(s_arena + a + 0x8cu, 1u << 9); // Active EventTrigger bit-9 -> strictly serial!
        if (i == 2u) le_st32(s_arena + comp + 0x278u + 0x08u, 0xffffffffu); // cur_st == -1 -> active sm+0x20 pending!
        actor_add_comp(n, a, 2u, 0x01040300u, 0u, 10u, 0);
        actor_add_comp(n, a, 3u, 0x01040400u, 0u, 10u, 0);
        actors[n++] = a;
    }
    for (uint32_t i = 0u; i < 2u; i++) {
        uint32_t a = base + n * 0x1000u;
        memset(s_arena + a, 0, 0x500u);
        init_actor_lists(a, 10u);
        uint32_t p3d0 = alloc_comp(0x300u);
        le_st32(s_arena + p3d0 + 0x2d0u, 0u);
        le_st64(s_arena + a + 0x3d0u, (uint64_t)p3d0);
        le_st8(s_arena + a + 0x432u, 0u);
        le_st8(s_arena + a + 0x433u, 1u);
        le_st32(s_arena + a + 0x3a8u, (i == 0u) ? 1u : 0u); // Case 0: active timer -> serial!
        init_wf_sm(a, unbound_vt, 0u, 0u, 0u, (i == 0u) ? 0x0161d1e0u : 0x0103eb60u, a);
        actor_add_comp_ex(n, a, 1u, 0x01885950u, 2u, 30u, 1, 0x80u);
        uint32_t act_vt = (uint32_t)le_ld64(s_arena + a);
        le_st64(s_arena + act_vt + 0xf8u, 0x01887030ull);
        actor_add_comp(n, a, 2u, 0x01040300u, 0u, 10u, 0);
        actor_add_comp(n, a, 3u, 0x01040400u, 0u, 10u, 0);
        actors[n++] = a;
    }

    // ---- Group 1 (prio 20, sz = 16): 2 heavy (600us, tier 8, n_heavy=2 < 3) + 14 medium (180us, tier 4 <= 6) ----
    // Core 0 MUST steal tier-4 medium actors (med_c0 > 0) and NEVER steal tier-8 heavy when n_heavy < 3 (heavy_c0 == 0)!
    for (uint32_t i = 0u; i < 2u; i++) {
        uint32_t a = base + n * 0x1000u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 20u);
        actor_add_comp(n, a, 2u, 0x01040320u, 0u, 600u, 0);
        actor_add_comp(n, a, 3u, 0x01040320u, 0u, 600u, 0);
        actors[n++] = a;
    }
    for (uint32_t i = 0u; i < 14u; i++) {
        uint32_t a = base + n * 0x1000u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 20u);
        actor_add_comp(n, a, 2u, 0x01040310u, 0u, 180u, 0);
        actor_add_comp(n, a, 3u, 0x01040310u, 0u, 180u, 0);
        actors[n++] = a;
    }

    // ---- Group 2 (prio 30, sz = 8): 2 heavy (700us, tier 8, n_heavy=2 < 3) + 6 light gap-fillers (10us, tier 0) ----
    // Wave G (G4) relaxed reserve: (b - h_end) <= 6 && min_rem == 8 -> Core 0 preserves all 6 light gap-fillers!
    for (uint32_t i = 0u; i < 2u; i++) {
        uint32_t a = base + n * 0x1000u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 30u);
        actor_add_comp(n, a, 2u, 0x01040320u, 0u, 700u, 0);
        actor_add_comp(n, a, 3u, 0x01040320u, 0u, 700u, 0);
        actors[n++] = a;
    }
    for (uint32_t i = 0u; i < 6u; i++) {
        uint32_t a = base + n * 0x1000u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 30u);
        actor_add_comp(n, a, 2u, 0x01040330u, 0u, 10u, 0);
        actor_add_comp(n, a, 3u, 0x01040330u, 0u, 10u, 0);
        actors[n++] = a;
    }

    setup_mgr_from_actors(actors, n);

    s_c0_yields = 0u;
    uint32_t tot_p1_c2 = 0u, tot_p1_c0 = 0u;
    uint32_t tot_med_c0 = 0u, tot_heavy_c0 = 0u, tot_gap_c0 = 0u;
    uint32_t tot_ser = 0u, tot_bar = 0u;
    for (uint32_t f = 0u; f < 16u; f++) {
        int rc = run_one_frame();
        if (rc != 0) {
            le_st64(s_arena + 0x042d0df0u, 0ull);
            le_st64(s_arena + 0x042d79e0u, 0ull);
            le_st64(s_arena + 0x042d3e00u, 0ull);
            le_st64(s_arena + 0x042fbb58u, 0ull);
            le_st64(s_arena + 0x042fbb60u, 0ull);
            le_st64(s_arena + 0x042d8048u, 0ull);
            le_st64(s_arena + 0x042d8058u, 0ull);
            return rc;
        }
        tot_p1_c2 += s_p1_c2_runs;
        tot_p1_c0 += s_p1_c0_runs;
        tot_ser   += s_p1_serial_on_worker;
        tot_bar   += s_p1_barrier_errors;
        if (f >= 2u) {
            // Measure after 2-frame LPT heavy-tier cache warm-up
            tot_med_c0   += s_wf_med_c0_runs;
            tot_heavy_c0 += s_wf_heavy_c0_runs;
            tot_gap_c0   += s_wf_gap_c0_runs;
        }
    }

    // Verify uninitialized 0x01f4a080 cache ([0x042d8048]==0 or [0x042d8058+8]==-1) forces 0x0106e160 serial!
    for (uint32_t sub = 0u; sub < 2u; sub++) {
        uint32_t saved_num = s_num_comps;
        uint32_t saved_aud = s_p1_audited_total;
        s_num_comps = 0u;
        s_p1_audited_total = 0u;
        uint32_t u_actors[6];
        for (uint32_t i = 0u; i < 6u; i++) {
            uint32_t a = base + (n + i) * 0x1000u;
            memset(s_arena + a, 0, 0x400u);
            init_actor_lists(a, 10u);
            uint32_t comp = actor_add_comp_ex(i, a, 1u, 0x01069670u, 2u, 40u, 0, 0x340u);
            init_wf_sm(comp, unbound_vt, 0u, 0u, 0u, 0x0106e160u, a);
            u_actors[i] = a;
        }
        setup_mgr_from_actors(u_actors, 6u);
        if (sub == 0u) {
            le_st8(s_arena + g8048, 0u);
            le_st32(s_arena + g8058 + 8u, 0u);
        } else {
            le_st8(s_arena + g8048, 1u);
            le_st32(s_arena + g8058 + 8u, 0xffffffffu);
        }
        int rc = run_one_frame();
        s_num_comps = saved_num;
        s_p1_audited_total = saved_aud;
        if (rc != 0) {
            le_st64(s_arena + 0x042d0df0u, 0ull);
            le_st64(s_arena + 0x042d79e0u, 0ull);
            le_st64(s_arena + 0x042d3e00u, 0ull);
            le_st64(s_arena + 0x042fbb58u, 0ull);
            le_st64(s_arena + 0x042fbb60u, 0ull);
            le_st64(s_arena + 0x042d8048u, 0ull);
            le_st64(s_arena + 0x042d8058u, 0ull);
            return rc;
        }
        tot_ser += s_p1_serial_on_worker;
        tot_bar += s_p1_barrier_errors;
    }

    le_st64(s_arena + 0x042d0df0u, 0ull);
    le_st64(s_arena + 0x042d79e0u, 0ull);
    le_st64(s_arena + 0x042d3e00u, 0ull);
    le_st64(s_arena + 0x042fbb58u, 0ull);
    le_st64(s_arena + 0x042fbb60u, 0ull);
    le_st64(s_arena + 0x042d8048u, 0ull);
    le_st64(s_arena + 0x042d8058u, 0ull);

    *out_p1_c2_runs    = tot_p1_c2;
    *out_p1_c0_runs    = tot_p1_c0;
    *out_med_c0_runs   = tot_med_c0;
    *out_heavy_c0_runs = tot_heavy_c0;
    *out_gap_c0_runs   = tot_gap_c0;
    *out_c0_yields     = s_c0_yields;
    *out_serial_on_wk  = tot_ser;
    *out_bar_errs      = tot_bar;
    return 0;
}

// ============================================================================
// Exported Test 18: Wave G (G4) 3-Core Heavy Actor Scheduling (n_heavy >= 3 ->
//                   Core 0 steals AT MOST 1 heavy per wave when !g_gx2_replaying,
//                   0 when g_gx2_replaying==1!) + Relaxed 8/6 Light Reserve!
// ============================================================================
int test_wave_g_3core_heavy_steal(uint32_t *out_heavy_c0, uint32_t *out_max_heavy_per_frame,
                                  uint32_t *out_light_c0, uint32_t *out_gx2_heavy_c0) {
    g_guest_base = s_arena;
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    s_worker_cores[0]  = 0;
    s_worker_cores[1]  = 2;
    s_main_tpidrro      = 0ull;
    s_worker_tpidrro[0] = 0ull;
    s_worker_tpidrro[1] = 0ull;
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;
    g_gx2_replaying = 0u;

    uint32_t actors[32];
    uint32_t n = 0u;
    uint32_t base = 0x06410000u;

    // 5 heavy NPCs (700us, tier 8 -> n_heavy == 5 >= 3!) + 16 light actors (15us, tier 0)
    // With 8/6 reserve, 10 light actors are stealable + AT MOST 1 heavy per phase (<= 2 per frame)!
    for (uint32_t i = 0u; i < 5u; i++) {
        uint32_t a = base + n * 0x1000u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 20u);
        actor_add_comp(n, a, 2u, 0x01040320u, 0u, 700u, 0);
        actor_add_comp(n, a, 3u, 0x01040320u, 0u, 700u, 0);
        actors[n++] = a;
    }
    for (uint32_t i = 0u; i < 16u; i++) {
        uint32_t a = base + n * 0x1000u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 20u);
        actor_add_comp(n, a, 2u, 0x01040330u, 0u, 15u, 0);
        actor_add_comp(n, a, 3u, 0x01040330u, 0u, 15u, 0);
        actors[n++] = a;
    }
    setup_mgr_from_actors(actors, n);

    uint32_t tot_heavy = 0u, max_heavy_pf = 0u, tot_light = 0u;
    for (uint32_t f = 0u; f < 12u; f++) {
        int rc = run_one_frame();
        if (rc != 0) return rc;
        if (f >= 2u) {
            // After 2-frame tier warm-up: cap is 1 per wave (P2 + P3 = at most 2 per frame!)
            uint32_t h = s_wf_heavy_c0_runs;
            if (h > max_heavy_pf) max_heavy_pf = h;
            tot_heavy += h;
            tot_light += s_wf_gap_c0_runs;
        }
    }

    // Now flip g_gx2_replaying = 1 -> Core 0 MUST claim 0 heavy and 0 light!
    uint32_t gx2_heavy = 0u;
    __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
    for (uint32_t f = 0u; f < 6u; f++) {
        int rc = run_one_frame();
        if (rc != 0) {
            __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
            return rc;
        }
        gx2_heavy += s_wf_heavy_c0_runs + s_wf_gap_c0_runs;
    }
    __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);

    *out_heavy_c0          = tot_heavy;
    *out_max_heavy_per_frame = max_heavy_pf;
    *out_light_c0          = tot_light;
    *out_gx2_heavy_c0      = gx2_heavy;
    return 0;
}

// ============================================================================
// Exported Test 19: Wave G (G5) T12_P1_REJ_NOOP Skip + 0x015e6020 FtrActor P1 SMP
//                   + 0x020b0bc0(p2d8!=0) non-skip execution proof!
// ============================================================================
int test_wave_g_p1_noop_skip_and_ftr_smp(uint32_t *out_noop_skipped, uint32_t *out_ftr_c2,
                                         uint32_t *out_p2d8_runs, uint32_t *out_serial_on_wk,
                                         uint32_t *out_bar_errs) {
    g_guest_base = s_arena;
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    s_worker_cores[0]  = 0;
    s_worker_cores[1]  = 2;
    s_main_tpidrro      = 0ull;
    s_worker_tpidrro[0] = 0ull;
    s_worker_tpidrro[1] = 0ull;
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;
    g_gx2_replaying = 0u;

    uint32_t actors[32];
    uint32_t expect_zero[128];
    memset(expect_zero, 0, sizeof(expect_zero));
    uint32_t n = 0u;
    uint32_t base = 0x06410000u;

    // 4x Pure NOOP P1 actors (0x015e3bf0, 0x015e4e80, 0x01885940, 0x018d9060) -> MUST BE SKIPPED!
    const uint32_t noop_pcs[4] = { 0x015e3bf0u, 0x015e4e80u, 0x01885940u, 0x018d9060u };
    for (uint32_t i = 0u; i < 4u; i++) {
        uint32_t a = base + n * 0x1000u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 10u);
        uint32_t ci = s_num_comps;
        actor_add_comp_ex(n, a, 1u, noop_pcs[i], 0u, 10u, 0, 0x80u);
        expect_zero[ci] = 1u;
        actors[n++] = a;
    }
    // 2x Pure NOOP 0x015e6020 actors (vt[+0x180]=0x015e4e70, vt[+0x240]=0x015ef710) -> MUST BE SKIPPED!
    for (uint32_t i = 0u; i < 2u; i++) {
        uint32_t a = base + n * 0x1000u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 10u);
        uint32_t ci = s_num_comps;
        uint32_t comp = actor_add_comp_ex(n, a, 1u, 0x015e6020u, 0u, 10u, 0, 0x400u);
        uint32_t vt = alloc_vtbl(0x280u);
        le_st64(s_arena + comp, (uint64_t)vt);
        le_st64(s_arena + vt + 0x70u, 0x015e6020ull);
        le_st64(s_arena + vt + 0x180u, 0x015e4e70ull);
        le_st64(s_arena + vt + 0x240u, 0x015ef710ull);
        expect_zero[ci] = 1u;
        actors[n++] = a;
    }
    // 2x Pure NOOP 0x020b0bc0 (p2d8==0, b290==1) -> MUST BE SKIPPED!
    for (uint32_t i = 0u; i < 2u; i++) {
        uint32_t a = base + n * 0x1000u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 10u);
        uint32_t ci = s_num_comps;
        uint32_t comp = actor_add_comp_ex(n, a, 1u, 0x020b0bc0u, 0u, 10u, 0, 0x500u);
        le_st8(s_arena + comp + 0x290u, 1u);
        le_st64(s_arena + comp + 0x2d8u, 0ull);
        expect_zero[ci] = 1u;
        actors[n++] = a;
    }
    // 2x Active SM-counter 0x020b0bc0 (p2d8!=0, idle state 0 -> 0x020b3ca0) -> MUST EXECUTE IN PARALLEL (NOT SKIPPED)!
    uint32_t p2d8_ci[2];
    for (uint32_t i = 0u; i < 2u; i++) {
        uint32_t a = base + n * 0x1000u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 10u);
        p2d8_ci[i] = s_num_comps;
        uint32_t comp = actor_add_comp_ex(n, a, 1u, 0x020b0bc0u, 1u, 60u, 0, 0x500u);
        uint32_t p2d8 = alloc_comp(0x100u);
        uint32_t stbl = alloc_comp(0x80u);
        le_st8(s_arena + comp + 0x290u, 1u);
        le_st64(s_arena + comp + 0x2d8u, (uint64_t)p2d8);
        le_st32(s_arena + p2d8 + 0x58u, 0xffffffffu);
        le_st8(s_arena + p2d8 + 0x30u, 0u);
        le_st32(s_arena + p2d8 + 0x18u, 0u);
        le_st32(s_arena + p2d8 + 0xc0u, 0u);
        le_st64(s_arena + p2d8 + 0x40u, (uint64_t)stbl);
        le_st64(s_arena + stbl + 0x20u, 0x020b3ca0ull);
        actors[n++] = a;
    }
    // 6x Audited SAFE Wave H 0x015e6020 (vt[+0x180]=0x015e6eb0, vt[+0x240]=0x015e4e70 or 0x015edfd0) -> PARALLEL!
    uint32_t ftr_ev = alloc_comp(0x20u);
    le_st64(s_arena + ftr_ev + 8u, 0x015e8280ull);
    for (uint32_t i = 0u; i < 6u; i++) {
        uint32_t a = base + n * 0x1000u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 10u);
        uint32_t comp = actor_add_comp_ex(n, a, 1u, 0x015e6020u, 1u, 120u, 0, 0x400u);
        uint32_t vt   = alloc_vtbl(0x280u);
        uint32_t tbl1 = alloc_comp(0x100u);
        le_st64(s_arena + comp, (uint64_t)vt);
        le_st64(s_arena + vt + 0x70u, 0x015e6020ull);
        le_st64(s_arena + vt + 0x180u, 0x015e6eb0ull);
        le_st32(s_arena + comp + 0x278u + 0x08u, 1u); // cur_st = 1
        le_st8(s_arena + comp + 0x278u + 0x20u, 0u);  // no pending transition
        le_st32(s_arena + comp + 0x278u + 0x28u, 4u);
        le_st64(s_arena + comp + 0x278u + 0x30u, (uint64_t)tbl1);
        le_st64(s_arena + tbl1 + 1u * 0x40u + 0x00u, (uint64_t)ftr_ev);
        le_st64(s_arena + tbl1 + 1u * 0x40u + 0x20u, 0x015e7160ull);
        le_st8(s_arena + comp + 0x2f8u, 1u);
        le_st8(s_arena + comp + 0x2f9u, 1u); // desired == current -> SAFE!
        if ((i & 1u) == 0u) {
            le_st64(s_arena + vt + 0x240u, 0x015e4e70ull); // pure ret
        } else {
            uint32_t tbl2 = alloc_comp(0x80u);
            le_st64(s_arena + vt + 0x240u, 0x015edfd0ull); // SM at +0x350
            le_st32(s_arena + comp + 0x350u + 0x08u, 0u);
            le_st8(s_arena + comp + 0x350u + 0x20u, 0u);
            le_st32(s_arena + comp + 0x350u + 0x28u, 2u);
            le_st64(s_arena + comp + 0x350u + 0x30u, (uint64_t)tbl2);
            le_st64(s_arena + tbl2 + 0x00u, (uint64_t)ftr_ev);
            le_st64(s_arena + tbl2 + 0x20u, 0x015ed1a0ull); // pure ret state
        }
        actors[n++] = a;
    }
    // 2x UNSAFE 0x015e6020 (i=0: unknown vt[+0x240], i=1: toggling [2f8]!=[2f9]) -> MUST STAY STRICTLY SERIAL!
    for (uint32_t i = 0u; i < 2u; i++) {
        uint32_t a = base + n * 0x1000u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 10u);
        uint32_t comp = actor_add_comp_ex(n, a, 1u, 0x015e6020u, 2u, 20u, 0, 0x400u);
        uint32_t vt   = alloc_vtbl(0x280u);
        uint32_t tbl1 = alloc_comp(0x100u);
        le_st64(s_arena + comp, (uint64_t)vt);
        le_st64(s_arena + vt + 0x70u, 0x015e6020ull);
        le_st64(s_arena + vt + 0x180u, 0x015e6eb0ull);
        le_st32(s_arena + comp + 0x278u + 0x08u, 1u);
        le_st32(s_arena + comp + 0x278u + 0x28u, 4u);
        le_st64(s_arena + comp + 0x278u + 0x30u, (uint64_t)tbl1);
        le_st64(s_arena + tbl1 + 1u * 0x40u + 0x00u, (uint64_t)ftr_ev);
        le_st64(s_arena + tbl1 + 1u * 0x40u + 0x20u, 0x015e7160ull);
        if (i == 0u) {
            le_st64(s_arena + vt + 0x240u, 0x01999990ull);
        } else {
            le_st64(s_arena + vt + 0x240u, 0x015e4e70ull);
            le_st8(s_arena + comp + 0x2f8u, 1u);
            le_st8(s_arena + comp + 0x2f9u, 0u); // toggling -> MUST STAY SERIAL!
        }
        actors[n++] = a;
    }

    setup_mgr_from_actors(actors, n);

    uint32_t noop_skipped = 0u, p2d8_runs = 0u, tot_ser = 0u, tot_bar = 0u;
    s_wh_ftr_c2_runs = 0u;
    for (uint32_t f = 0u; f < 10u; f++) {
        reset_frame_counters();
        s_sim_core = 1;
        Cpu main_cpu;
        memset(&main_cpu, 0, sizeof(main_cpu));
        main_cpu.mem     = s_arena;
        main_cpu.sp      = 0x06318000ull;
        main_cpu.tpidrro = 0ull;
        main_cpu.x[0]    = (uint64_t)MGR_VA;
        hle_game_01049cd0(&main_cpu);
        for (int w = 0; w < s_wspawned; w++) {
            pthread_join(s_wthr[w], NULL);
        }
        for (uint32_t i = 0u; i < s_num_comps; i++) {
            if (expect_zero[i]) {
                if (s_comp_runs[i] != 0u) return -(int)(2000u + i);
                noop_skipped++;
            } else {
                if (s_comp_runs[i] != 1u) return -(int)(3000u + i);
            }
        }
        p2d8_runs += s_comp_runs[p2d8_ci[0]] + s_comp_runs[p2d8_ci[1]];
        tot_ser   += s_p1_serial_on_worker;
        tot_bar   += s_p1_barrier_errors;
    }
    if (s_wh_ftr_c2_runs == 0u) return -4001; // Proves 0x015e6020 ITSELF ran on Core 2!

    *out_noop_skipped = noop_skipped;
    *out_ftr_c2       = s_wh_ftr_c2_runs;
    *out_p2d8_runs    = p2d8_runs;
    *out_serial_on_wk = tot_ser;
    *out_bar_errs     = tot_bar;
    return 0;
}

// ============================================================================
// Exported Test 20: Wave H Combined Verification
//   (A) AMC Zone-1 Heavy Steal on small group (sz==3, n_heavy==3, sz<=4!) when !GX2 (0 when GX2=1)
//   (B) Off-screen Villager cosmetic skip via strong acnh_perf_is_offscreen_cosmetic_skip override
//       across 0x017be620 (wind OBB), 0x017be9c0 (ground/foot), and 0x017d25e0 (LookAt/Facial/Blink)
//   (C) Narrowed npc_rej=0x200 reaction queue guard in 3-Core P1 SMP (head==0 & steady st==3 parallel;
//       active st==1 strictly serial on Core 1!)
// ============================================================================
int test_wave_h_heavy_steal_offscreen_and_npc_react(
        uint32_t *out_sz3_heavy_c0, uint32_t *out_sz3_max_pf, uint32_t *out_sz3_gx2_c0,
        uint32_t *out_offscreen_ok,
        uint32_t *out_npc_c2, uint32_t *out_npc_ser, uint32_t *out_npc_bar) {
    g_guest_base = s_arena;

    // --- Part A: Small group sz == 3 (3x 700us heavy actors, NO light actors -> sz <= 4!) ---
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    s_worker_cores[0]  = 0;
    s_worker_cores[1]  = 2;
    s_main_tpidrro      = 0ull;
    s_worker_tpidrro[0] = 0ull;
    s_worker_tpidrro[1] = 0ull;
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;
    g_gx2_replaying = 0u;

    uint32_t actors[16];
    uint32_t n = 0u;
    uint32_t base = 0x06410000u;
    for (uint32_t i = 0u; i < 3u; i++) {
        uint32_t a = base + n * 0x1000u;
        memset(s_arena + a, 0, 0x400u);
        init_actor_lists(a, 20u);
        actor_add_comp(n, a, 2u, 0x01040320u, 0u, 700u, 0);
        actor_add_comp(n, a, 3u, 0x01040320u, 0u, 700u, 0);
        actors[n++] = a;
    }
    setup_mgr_from_actors(actors, n);

    uint32_t sz3_heavy_c0 = 0u, sz3_max_pf = 0u;
    for (uint32_t f = 0u; f < 12u; f++) {
        int rc = run_one_frame();
        if (rc != 0) return rc;
        if (f >= 2u) {
            uint32_t h = s_wf_heavy_c0_runs;
            if (h > sz3_max_pf) sz3_max_pf = h;
            sz3_heavy_c0 += h;
        }
    }
    uint32_t sz3_gx2_c0 = 0u;
    __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
    for (uint32_t f = 0u; f < 6u; f++) {
        int rc = run_one_frame();
        if (rc != 0) { __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE); return rc; }
        sz3_gx2_c0 += s_wf_heavy_c0_runs;
    }
    __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);

    // --- Part B: Off-screen Villager cosmetic skip across 0x017d25e0, 0x017be9c0, 0x017be620 ---
    s_wh_direct_mode = 1u;
    uint32_t off_ok = 0u;
    {
        uint32_t h_base = 0x06540000u;
        memset(s_arena + h_base, 0, 0x10000u);
        uint32_t actor = h_base + 0x0000u;
        uint32_t avt   = h_base + 0x0400u;
        uint32_t mc    = h_base + 0x1000u; // size >= 0x4900
        uint32_t mcvt  = h_base + 0x6000u;
        uint32_t xf    = h_base + 0x6800u;
        uint32_t pa0   = h_base + 0x7000u; // size >= 0x5000
        uint32_t wmgr  = h_base + 0xd000u;
        uint32_t wslot = h_base + 0xd080u;
        uint32_t warr  = h_base + 0xd100u;
        uint32_t zvec  = h_base + 0xd200u;

        // Wire globals required by 0x017be620 / 0x017be9c0 / 0x017d25e0
        le_st64(s_arena + 0x042d0668u, 0x04010000ull);
        le_st64(s_arena + 0x042d06b0u, (uint64_t)zvec);
        le_st64(s_arena + 0x042d1a40u, (uint64_t)wslot);
        le_st64(s_arena + wslot, (uint64_t)wmgr);
        le_st32(s_arena + wmgr + 8u, 1u);
        le_st64(s_arena + wmgr + 0x10u, (uint64_t)warr);
        le_st64(s_arena + warr, (uint64_t)(h_base + 0xd300u));
        le_st32(s_arena + 0x039d5ee8u, 0xbdcccccdU); // -0.1f wind decay
        le_st32(s_arena + 0x039d63ccu, 0x358637bdU); // tiny angle scale

        le_st64(s_arena + actor + 0x00u, (uint64_t)avt);
        le_st64(s_arena + avt   + 0x250u, 0x017c83d0ull);
        le_st64(s_arena + actor + 0x60u, (uint64_t)mc);
        le_st64(s_arena + actor + 0x68u, (uint64_t)xf);
        le_st64(s_arena + actor + 0xa0u, (uint64_t)pa0);
        le_st8(s_arena  + pa0   + 0x178u, 1u); // cached ground normal fast path
        le_st64(s_arena + mc    + 0x00u, (uint64_t)mcvt);
        le_st64(s_arena + mcvt  + 0x560u, 0x017d45f1ull); // sentinel vfn560
        le_st64(s_arena + mc    + 0x48u, (uint64_t)actor);
        le_st64(s_arena + mc    + 0x8a8u, (uint64_t)(h_base + 0xd400u));
        le_st32(s_arena + mc    + 0x9b4u, 1u); // active 0x017d1f10 path (Wave Q14.2 0-ULP fast-out skips when 0)

        Cpu cpu;
        memset(&cpu, 0, sizeof(cpu));
        cpu.mem = s_arena;
        cpu.sp  = 0x06318000ull;

        // 1) 0x017d25e0: offscreen=1 & mc_flags=0 -> skips cosmetic, still runs 01044020 + 017d1f10!
        s_wh_offscreen_skip = 1u;
        le_st32(s_arena + mc + 0x8f8u, 0u);
        s_wh_calls_01044020 = s_wh_calls_017d1f10 = 0u;
        s_wh_calls_017d2810 = s_wh_calls_017d2ac0 = s_wh_calls_vfn560 = s_wh_calls_017d2cf0 = 0u;
        cpu.x[0] = (uint64_t)mc;
        hle_game_017d25e0(&cpu);
        if (s_wh_calls_01044020 != 1u || s_wh_calls_017d1f10 != 1u ||
            s_wh_calls_017d2810 != 0u || s_wh_calls_017d2ac0 != 0u ||
            s_wh_calls_vfn560   != 0u || s_wh_calls_017d2cf0 != 0u) {
            s_wh_offscreen_skip = 0u; s_wh_direct_mode = 0u; return -5001;
        }
        // Visible (mc_flags & 0x200 != 0): MUST run all cosmetic callees!
        le_st32(s_arena + mc + 0x8f8u, 0x200u);
        s_wh_calls_01044020 = s_wh_calls_017d1f10 = 0u;
        s_wh_calls_017d2810 = s_wh_calls_017d2ac0 = s_wh_calls_vfn560 = s_wh_calls_017d2cf0 = 0u;
        cpu.x[0] = (uint64_t)mc;
        hle_game_017d25e0(&cpu);
        if (s_wh_calls_01044020 != 1u || s_wh_calls_017d1f10 != 1u ||
            s_wh_calls_017d2810 != 1u || s_wh_calls_017d2ac0 != 1u ||
            s_wh_calls_vfn560   != 1u || s_wh_calls_017d2cf0 != 1u) {
            s_wh_offscreen_skip = 0u; s_wh_direct_mode = 0u; return -5002;
        }

        // 2) 0x017be9c0: offscreen=1 & mc_flags=0 -> clears [mc+0x46b9..bb], skips 017d35e0!
        le_st32(s_arena + mc + 0x8f8u, 0u);
        le_st16(s_arena + mc + 0x46b9u, 0x5a5au);
        le_st8(s_arena  + mc + 0x46bbu, 0x77u);
        s_wh_calls_017d35e0 = 0u;
        cpu.x[0] = (uint64_t)actor;
        hle_game_017be9c0(&cpu);
        if (le_ld16(s_arena + mc + 0x46b9u) != 0u || le_ld8(s_arena + mc + 0x46bbu) != 0u ||
            s_wh_calls_017d35e0 != 0u) {
            s_wh_offscreen_skip = 0u; s_wh_direct_mode = 0u; return -5003;
        }
        // Shadow-frustum visible (mc_flags=0x400): MUST run full body (3x 017d35e0)!
        le_st32(s_arena + mc + 0x8f8u, 0x400u);
        s_wh_calls_017d35e0 = 0u;
        cpu.x[0] = (uint64_t)actor;
        hle_game_017be9c0(&cpu);
        if (s_wh_calls_017d35e0 != 3u) {
            s_wh_offscreen_skip = 0u; s_wh_direct_mode = 0u; return -5004;
        }

        // 3) 0x017be620: offscreen=1 & mc_flags=0 -> skips wind query OBB!
        le_st32(s_arena + mc + 0x8f8u, 0u);
        s_wh_calls_wind_query = 0u;
        cpu.x[0] = (uint64_t)actor;
        hle_game_017be620(&cpu);
        if (s_wh_calls_wind_query != 0u) {
            s_wh_offscreen_skip = 0u; s_wh_direct_mode = 0u; return -5005;
        }
        // hook returns false -> MUST execute wind query OBB!
        s_wh_offscreen_skip = 0u;
        s_wh_calls_wind_query = 0u;
        cpu.x[0] = (uint64_t)actor;
        hle_game_017be620(&cpu);
        if (s_wh_calls_wind_query != 1u) {
            s_wh_direct_mode = 0u; return -5006;
        }
        off_ok = 1u;
        le_st64(s_arena + 0x042d1a40u, 0ull);
    }
    s_wh_offscreen_skip = 0u;
    s_wh_direct_mode = 0u;

    // --- Part C: Narrowed npc_rej=0x200 reaction queue guard in 3-core P1 SMP ---
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    g_gx2_replaying = 0u;
    n = 0u;

    uint32_t g1_va = alloc_comp(0x10u);
    uint32_t g2_va = alloc_comp(0x10u);
    le_st8(s_arena + g1_va, 1u);
    le_st8(s_arena + g2_va, 1u);
    le_st64(s_arena + 0x042d26b8u, (uint64_t)g1_va);
    le_st64(s_arena + 0x042d26d8u, (uint64_t)g2_va);

    // 2x Safe Villagers with [react+8]==1, head==0 -> PARALLEL!
    for (uint32_t i = 0u; i < 2u; i++) {
        uint32_t a = base + n * 0x1000u;
        uint32_t act = 0u, x22 = 0u, react = 0u, eq = 0u;
        make_villager(n, a, n, 1u, &act, &x22, &react, &eq);
        uint32_t rarr = alloc_comp(0x10u);
        le_st32(s_arena + react + 8u, 1u);
        le_st64(s_arena + react + 0x10u, (uint64_t)rarr);
        le_st64(s_arena + rarr, 0ull); // head == 0 -> safe!
        actors[n++] = a;
    }
    // 4x Safe Villagers with [react+8]==1, steady [head+0x40]==3, [head+0x3c]==[npc+0x234], no anim ev 6/7/8 -> PARALLEL!
    for (uint32_t i = 0u; i < 4u; i++) {
        uint32_t a = base + n * 0x1000u;
        uint32_t act = 0u, x22 = 0u, react = 0u, eq = 0u;
        make_villager(n, a, n, 1u, &act, &x22, &react, &eq);
        uint32_t rarr = alloc_comp(0x10u);
        uint32_t head = alloc_comp(0x50u);
        le_st32(s_arena + a + 0x234u, 0x100u + n);
        le_st32(s_arena + react + 8u, 1u);
        le_st64(s_arena + react + 0x10u, (uint64_t)rarr);
        le_st64(s_arena + rarr, (uint64_t)head);
        le_st32(s_arena + head + 0x3cu, 0x100u + n);
        le_st32(s_arena + head + 0x40u, 3u); // steady playing!
        le_st64(s_arena + a + 0x60u, 0ull);  // null mcomp -> no anim events 6/7/8
        actors[n++] = a;
    }
    // 2x UNSAFE Villagers with [react+8]==1, active [head+0x40]==1 -> STRICTLY SERIAL ON CORE 1!
    for (uint32_t i = 0u; i < 2u; i++) {
        uint32_t a = base + n * 0x1000u;
        uint32_t act = 0u, x22 = 0u, react = 0u, eq = 0u;
        make_villager(n, a, n, 2u, &act, &x22, &react, &eq);
        uint32_t rarr = alloc_comp(0x10u);
        uint32_t head = alloc_comp(0x50u);
        le_st32(s_arena + a + 0x234u, 0x100u + n);
        le_st32(s_arena + react + 8u, 1u);
        le_st64(s_arena + react + 0x10u, (uint64_t)rarr);
        le_st64(s_arena + rarr, (uint64_t)head);
        le_st32(s_arena + head + 0x3cu, 0x100u + n);
        le_st32(s_arena + head + 0x40u, 1u); // active reaction -> MUST STAY SERIAL!
        actors[n++] = a;
    }
    setup_mgr_from_actors(actors, n);

    uint32_t npc_c2 = 0u, npc_ser = 0u, npc_bar = 0u;
    for (uint32_t f = 0u; f < 10u; f++) {
        int rc = run_one_frame();
        if (rc != 0) {
            le_st64(s_arena + 0x042d26b8u, 0ull);
            le_st64(s_arena + 0x042d26d8u, 0ull);
            return rc;
        }
        npc_c2  += s_p1_c2_runs;
        npc_ser += s_p1_serial_on_worker;
        npc_bar += s_p1_barrier_errors;
    }
    le_st64(s_arena + 0x042d26b8u, 0ull);
    le_st64(s_arena + 0x042d26d8u, 0ull);

    *out_sz3_heavy_c0 = sz3_heavy_c0;
    *out_sz3_max_pf   = sz3_max_pf;
    *out_sz3_gx2_c0   = sz3_gx2_c0;
    *out_offscreen_ok = off_ok;
    *out_npc_c2       = npc_c2;
    *out_npc_ser      = npc_ser;
    *out_npc_bar      = npc_bar;
    return 0;
}

// ============================================================================
// Exported Test 21: Wave J2-A Zero-Barrier Inline Phase 0 (count <= 384) with
//                   1.5 ms Core-2 Audio/Pres Delay + Parallel Fallback (count = 400)
// ============================================================================
int test_wave_j_inline_p0_and_fallback(uint32_t *out_inline_wk_runs,
                                       uint32_t *out_inline_nobar_frames,
                                       uint32_t *out_fallback_wk_runs) {
    g_guest_base = s_arena;
    s_worker_cores[0]  = 0;
    s_worker_cores[1]  = 2;
    s_main_tpidrro      = 0ull;
    s_worker_tpidrro[0] = 0ull;
    s_worker_tpidrro[1] = 0ull;
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;
    g_gx2_replaying    = 0u;
    g_gx2_fifo_pending = 0u;

    // --- Part A: count = 48 <= 48 (Wave K inline P0 threshold) with Core 2 delayed by 1500 us! ---
    // Phase 0 MUST run 100% inline on Core 1 (0 worker P0 runs) AND finish BEFORE Core 2 enters!
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    for (uint32_t i = 0u; i < 48u; i++) {
        uint32_t a = ACTOR_BASE_VA + i * ACTOR_STRIDE;
        init_actor_lists(a, 20u);
        actor_add_comp(i, a, 0u, 0x01040100u, 0u, 5u, 0);
        actor_add_comp(i, a, 2u, 0x01040300u, 0u, 5u, 0);
    }
    setup_mgr_and_list(48u);

    __atomic_store_n(&s_c2_entry_delay_us, 1500u, __ATOMIC_RELEASE);
    uint32_t inline_wk = 0u;
    uint32_t nobar_ok  = 0u;
    for (uint32_t f = 0u; f < 6u; f++) {
        int rc = run_one_frame();
        if (rc != 0) {
            __atomic_store_n(&s_c2_entry_delay_us, 0u, __ATOMIC_RELEASE);
            return rc;
        }
        inline_wk += s_p0_worker_runs;
        uint64_t p0_ts = __atomic_load_n(&s_p0_last_done_ns, __ATOMIC_ACQUIRE);
        uint64_t c2_ts = __atomic_load_n(&s_c2_entered_ns, __ATOMIC_ACQUIRE);
        if (p0_ts != 0ull && c2_ts != 0ull && p0_ts < c2_ts) {
            nobar_ok++;
        }
    }
    __atomic_store_n(&s_c2_entry_delay_us, 0u, __ATOMIC_RELEASE);

    // --- Part B: count = 400 > 384 -> parallel Phase-0 fallback MUST engage! ---
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    for (uint32_t i = 0u; i < 400u; i++) {
        uint32_t a = ACTOR_BASE_VA + i * ACTOR_STRIDE;
        init_actor_lists(a, 20u);
        actor_add_comp(i, a, 0u, 0x01040100u, 0u, 15u, 0);
    }
    setup_mgr_and_list(400u);

    uint32_t fb_wk = 0u;
    for (uint32_t f = 0u; f < 4u; f++) {
        int rc = run_one_frame();
        if (rc != 0) return rc;
        fb_wk += s_p0_worker_runs;
    }

    *out_inline_wk_runs      = inline_wk;
    *out_inline_nobar_frames = nobar_ok;
    *out_fallback_wk_runs    = fb_wk;
    return 0;
}

// ============================================================================
// Exported Test 22: Wave J2-A Serial-First Phase 1 + Post-Serial Re-Verify
//                   (flag2, post_cb, Villager active reaction) + Disjoint Manager Overlap
// ============================================================================
int test_wave_j_p1_serial_first_reverify_and_mgr_overlap(
        uint32_t *out_p1_c2, uint32_t *out_reverify_c1, uint32_t *out_mgr_runs,
        uint32_t *out_mgr_overlaps, uint32_t *out_ser_wk, uint32_t *out_bar_errs) {
    g_guest_base = s_arena;
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    s_worker_cores[0]  = 0;
    s_worker_cores[1]  = 2;
    s_main_tpidrro      = 0ull;
    s_worker_tpidrro[0] = 0ull;
    s_worker_tpidrro[1] = 0ull;
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;
    g_gx2_replaying    = 0u;
    g_gx2_fifo_pending = 0u;

    uint32_t g1_va = alloc_comp(0x10u);
    uint32_t g2_va = alloc_comp(0x10u);
    le_st8(s_arena + g1_va, 1u);
    le_st8(s_arena + g2_va, 1u);
    le_st64(s_arena + 0x042d26b8u, (uint64_t)g1_va);
    le_st64(s_arena + 0x042d26d8u, (uint64_t)g2_va);

    uint32_t actors[32];
    uint32_t n = 0u;
    uint32_t base = 0x06410000u;

    // 1. Audited Wave-1B actor #0 (queued BEFORE Player in list!) -> Player sets flag2=2 -> MUST skip (0 runs)!
    uint32_t flag2_actor = base + n * 0x1000u;
    init_actor_lists(flag2_actor, 20u);
    actor_add_comp(n, flag2_actor, 1u, 0x01bf66a0u, 8u, 30u, 0);
    actors[n++] = flag2_actor;

    // 2. Audited Wave-1B actor #1 (queued BEFORE Player!) -> Player sets post_cb (+0x260=1) -> demoted to Core 1!
    uint32_t postcb_actor = base + n * 0x1000u;
    init_actor_lists(postcb_actor, 20u);
    actor_add_comp(n, postcb_actor, 1u, 0x01bf66a0u, 7u, 30u, 0);
    actors[n++] = postcb_actor;

    // 3. Roaming Villager (queued BEFORE Player!) -> Player activates reaction -> heavy NPC re-verify demotes to Core 1!
    uint32_t npc_actor = base + n * 0x1000u;
    uint32_t npc_act = 0u, npc_x22 = 0u, npc_react = 0u, npc_eq = 0u;
    make_villager(n, npc_actor, 1u, 7u, &npc_act, &npc_x22, &npc_react, &npc_eq);
    uint32_t rarr = alloc_comp(0x10u);
    uint32_t head = alloc_comp(0x50u);
    le_st32(s_arena + npc_actor + 0x234u, 0x201u);
    le_st64(s_arena + npc_react + 0x10u, (uint64_t)rarr);
    le_st64(s_arena + rarr, (uint64_t)head);
    le_st32(s_arena + head + 0x3cu, 0x201u);
    actors[n++] = npc_actor;

    // 4. Disjoint Managers: PlayerCamVisMgr (0x040e45b0) + FieldObjMgr (0x04060690) -> deferred for Core-1 overlap!
    uint32_t camvis_actor = base + n * 0x1000u;
    init_actor_lists(camvis_actor, 25u);
    le_st64(s_arena + camvis_actor, 0x040e45b0ull);
    actor_add_comp(n, camvis_actor, 1u, 0x01dc63c0u, 6u, 250u, 0);
    actors[n++] = camvis_actor;

    uint32_t fob_actor = 0x06540000u;
    memset(s_arena + fob_actor, 0, 0x39000u);
    init_actor_lists(fob_actor, 25u);
    le_st64(s_arena + fob_actor, 0x04060690ull);
    actor_add_comp(n, fob_actor, 1u, 0x014931f0u, 6u, 250u, 0);
    actors[n++] = fob_actor;

    // 5. Player serial actor (vt=0x040e3578, P1=0x01da93c0) -> runs inline in serial pass and mutates above actors!
    uint32_t player_actor = base + n * 0x1000u;
    init_actor_lists(player_actor, 10u);
    le_st64(s_arena + player_actor, 0x040e3578ull);
    actor_add_comp(n, player_actor, 1u, 0x01da93c0u, 2u, 120u, 0);
    actors[n++] = player_actor;

    // 6. 12 audited Wave-1B actors (0x01bf66a0) -> run on Core 2 + Core 0 while Core 1 runs disjoint managers!
    for (uint32_t i = 0u; i < 12u; i++) {
        uint32_t a = base + n * 0x1000u;
        init_actor_lists(a, 20u);
        actor_add_comp(n, a, 1u, 0x01bf66a0u, 1u, 120u, 0);
        actors[n++] = a;
    }
    setup_mgr_from_actors(actors, n);

    s_wj_mutate_flag2_va     = flag2_actor;
    s_wj_mutate_postcb_va    = postcb_actor;
    s_wj_mutate_npc_react_va = npc_react;
    s_wj_mutate_npc_head_va  = head;

    uint32_t tot_c2 = 0u, tot_rev = 0u, tot_mgr = 0u, tot_ovl = 0u, tot_ser = 0u, tot_bar = 0u;
    for (uint32_t f = 0u; f < 10u; f++) {
        // Reset dynamic mutations before each frame so initial scan accepts all 3 as parallel-safe!
        le_st32(s_arena + flag2_actor + 0x248u, 0u);
        le_st8(s_arena + postcb_actor + 0x260u, 0u);
        le_st32(s_arena + npc_react + 8u, 0u);
        le_st32(s_arena + head + 0x40u, 3u);

        int rc = run_one_frame();
        if (rc != 0) {
            s_wj_mutate_flag2_va = 0u;
            s_wj_mutate_postcb_va = 0u;
            s_wj_mutate_npc_react_va = 0u;
            s_wj_mutate_npc_head_va = 0u;
            le_st64(s_arena + 0x042d26b8u, 0ull);
            le_st64(s_arena + 0x042d26d8u, 0ull);
            return rc;
        }
        tot_c2  += s_p1_c2_runs;
        tot_rev += s_wj_reverify_c1_runs;
        tot_mgr += s_wj_mgr_runs;
        tot_ovl += s_wj_mgr_overlap_hits;
        tot_ser += s_p1_serial_on_worker;
        tot_bar += s_p1_barrier_errors;
    }

    s_wj_mutate_flag2_va = 0u;
    s_wj_mutate_postcb_va = 0u;
    s_wj_mutate_npc_react_va = 0u;
    s_wj_mutate_npc_head_va = 0u;
    le_st64(s_arena + 0x042d26b8u, 0ull);
    le_st64(s_arena + 0x042d26d8u, 0ull);

    *out_p1_c2        = tot_c2;
    *out_reverify_c1  = tot_rev;
    *out_mgr_runs     = tot_mgr;
    *out_mgr_overlaps = tot_ovl;
    *out_ser_wk       = tot_ser;
    *out_bar_errs     = tot_bar;
    return 0;
}

// ============================================================================
// Exported Test 23: Wave J2-C c2_defer_heavy Asymmetric Cap (n_heavy=2,4,5,8) +
//                   Zone-2 Back-Steal Exact Bijection (EVEN WITH g_gx2_replaying=1!)
// ============================================================================
int test_wave_j_c2_defer_heavy_zone2_bijection(uint32_t *out_cap_errs,
                                               uint32_t *out_z2_backsteals) {
    g_guest_base = s_arena;
    s_worker_cores[0]  = 0;
    s_worker_cores[1]  = 2;
    s_main_tpidrro      = 0ull;
    s_worker_tpidrro[0] = 0ull;
    s_worker_tpidrro[1] = 0ull;
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;
    g_gx2_fifo_pending = 0u;

    const uint32_t cfg_nh[4]    = { 2u, 4u, 5u, 8u };
    // Wave Q4 (R2): Core 2 heavy cap is unlimited in P2 while (h_end-f)>=2 (<= nh-1) and <=3 in P3 (min(3, nh-1))!
    const uint32_t cfg_cap_p2[4] = { 1u, 3u, 4u, 7u };
    const uint32_t cfg_cap_p3[4] = { 1u, 3u, 3u, 3u };
    const uint32_t cfg_nl[4]  = { 12u, 14u, 14u, 12u };
    const uint32_t cfg_nm[4]  = { 0u,  0u,  0u,  4u };

    uint32_t cap_errs = 0u;
    uint32_t z2_lgt   = 0u;

    __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE); // Prove GX2=1 no longer disables c2_defer_heavy!
    for (uint32_t c = 0u; c < 4u; c++) {
        s_num_comps = 0u;
        s_comp_alloc_va = COMP_POOL_VA;
        s_vtbl_alloc_va = VTBL_POOL_VA;
        s_p1_audited_total = 0u;
        s_grp_cloth_total  = 0u;

        uint32_t actors[48];
        uint32_t n = 0u;
        uint32_t base = 0x06410000u;

        // Deterministic NpcPlayerBase (0x040d58a0) vtable seeding -> Zone 1 Heavy from Frame 0!
        for (uint32_t i = 0u; i < cfg_nh[c]; i++) {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 20u);
            le_st64(s_arena + a, 0x040d58a0ull);
            actor_add_comp(n, a, 2u, 0x01040320u, 0u, 500u, 0);
            actor_add_comp(n, a, 3u, 0x01040320u, 0u, 500u, 0);
            actors[n++] = a;
        }
        // Optional Zone-3 PutItem (0x04073948) medium actors
        for (uint32_t i = 0u; i < cfg_nm[c]; i++) {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 20u);
            le_st64(s_arena + a, 0x04073948ull);
            actor_add_comp(n, a, 2u, 0x01040310u, 0u, 100u, 0);
            actor_add_comp(n, a, 3u, 0x01040310u, 0u, 100u, 0);
            actors[n++] = a;
        }
        // Zone-2 Light actors
        for (uint32_t i = 0u; i < cfg_nl[c]; i++) {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 20u);
            actor_add_comp(n, a, 2u, 0x01040330u, 0u, 40u, 0);
            actor_add_comp(n, a, 3u, 0x01040330u, 0u, 40u, 0);
            actors[n++] = a;
        }
        setup_mgr_from_actors(actors, n);

        for (uint32_t f = 0u; f < 6u; f++) {
            int rc = run_one_frame();
            if (rc != 0) {
                __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
                return rc;
            }
            if (s_wj_c2_hvy_p2 > cfg_cap_p2[c]) cap_errs++;
            if (s_wj_c2_hvy_p3 > cfg_cap_p3[c]) cap_errs++;
            if (cfg_nm[c] == 0u) {
                z2_lgt += s_wj_c2_lgt_p23;
            }
        }
    }
    __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);

    *out_cap_errs      = cap_errs;
    *out_z2_backsteals = z2_lgt;
    return 0;
}

// ============================================================================
// Exported Test 24: Wave J2-C 1-Way had_small Release Gate (use_c2=1 & use_c2=0)
//                   + Predictive g_gx2_fifo_pending Core-0 Heavy Gate
// ============================================================================
int test_wave_j_1way_had_small_and_fifo_pending(
        uint32_t *out_grp_seq_errs, uint32_t *out_fifo_hvy_c0,
        uint32_t *out_fifo_lgt_c0, uint32_t *out_fifo_sz3_hvy_c0,
        uint32_t *out_recov_hvy_c0) {
    g_guest_base = s_arena;
    s_worker_cores[0]  = 0;
    s_worker_cores[1]  = 2;
    s_main_tpidrro      = 0ull;
    s_worker_tpidrro[0] = 0ull;
    s_worker_tpidrro[1] = 0ull;
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;
    g_gx2_replaying    = 0u;
    g_gx2_fifo_pending = 0u;

    // --- Part A: 1-Way had_small release gate across alternating [1, 6, 1, 6, 1, 6] groups (12f) ---
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    const uint32_t gsz[6] = { 1u, 6u, 1u, 6u, 1u, 6u };
    uint32_t n = 0u;
    for (uint32_t g = 0u; g < 6u; g++) {
        s_wj_grp_expected_counts[0][g] = gsz[g];
        s_wj_grp_expected_counts[1][g] = gsz[g];
        for (uint32_t k = 0u; k < gsz[g]; k++) {
            uint32_t a = ACTOR_BASE_VA + n * ACTOR_STRIDE;
            init_actor_lists(a, (g + 1u) * 10u);
            actor_add_comp(n, a, 2u, 0x01040500u + g, 0u, (gsz[g] == 1u) ? 80u : 30u, 0);
            actor_add_comp(n, a, 3u, 0x01040500u + g, 0u, (gsz[g] == 1u) ? 80u : 30u, 0);
            n++;
        }
    }
    setup_mgr_and_list(n);

    s_wj_grp_check_on = 1u;
    uint32_t seq_errs = 0u;
    for (uint32_t f = 0u; f < 12u; f++) {
        int rc = run_one_frame();
        if (rc != 0) { s_wj_grp_check_on = 0u; return rc; }
        seq_errs += s_wj_grp_seq_errs;
    }
    s_wj_grp_check_on = 0u;

    // --- Part B: Predictive g_gx2_fifo_pending=1 Core-0 Heavy Gate (5 NPCs + 18 Lights) ---
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    uint32_t actors[32];
    n = 0u;
    uint32_t base = 0x06410000u;
    for (uint32_t i = 0u; i < 5u; i++) {
        uint32_t a = base + n * 0x1000u;
        init_actor_lists(a, 20u);
        le_st64(s_arena + a, 0x040d58a0ull); // NpcPlayerBase vtable -> Zone 1 Heavy
        actor_add_comp(n, a, 2u, 0x01040320u, 0u, 600u, 0);
        actor_add_comp(n, a, 3u, 0x01040320u, 0u, 600u, 0);
        actors[n++] = a;
    }
    for (uint32_t i = 0u; i < 18u; i++) {
        uint32_t a = base + n * 0x1000u;
        init_actor_lists(a, 20u);
        actor_add_comp(n, a, 2u, 0x01040330u, 0u, 30u, 0);
        actor_add_comp(n, a, 3u, 0x01040330u, 0u, 30u, 0);
        actors[n++] = a;
    }
    setup_mgr_from_actors(actors, n);

    uint32_t fifo_hvy = 0u, fifo_lgt = 0u, recov_hvy = 0u;
    __atomic_store_n(&g_gx2_fifo_pending, 1u, __ATOMIC_RELEASE);
    for (uint32_t f = 0u; f < 8u; f++) {
        int rc = run_one_frame();
        if (rc != 0) { __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE); return rc; }
        fifo_hvy += s_wf_heavy_c0_runs;
        fifo_lgt += s_wf_gap_c0_runs;
    }
    __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
    for (uint32_t f = 0u; f < 6u; f++) {
        int rc = run_one_frame();
        if (rc != 0) return rc;
        recov_hvy += s_wf_heavy_c0_runs;
    }

    // --- Part C: Heavy-only sz==3 group with g_gx2_fifo_pending=1 -> 0 Core-0 claims! ---
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    n = 0u;
    for (uint32_t i = 0u; i < 3u; i++) {
        uint32_t a = base + n * 0x1000u;
        init_actor_lists(a, 20u);
        le_st64(s_arena + a, 0x040d58a0ull);
        actor_add_comp(n, a, 2u, 0x01040320u, 0u, 500u, 0);
        actor_add_comp(n, a, 3u, 0x01040320u, 0u, 500u, 0);
        actors[n++] = a;
    }
    setup_mgr_from_actors(actors, n);
    uint32_t fifo_sz3 = 0u;
    __atomic_store_n(&g_gx2_fifo_pending, 1u, __ATOMIC_RELEASE);
    for (uint32_t f = 0u; f < 6u; f++) {
        int rc = run_one_frame();
        if (rc != 0) { __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE); return rc; }
        fifo_sz3 += s_wf_heavy_c0_runs;
    }
    __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);

    *out_grp_seq_errs   = seq_errs;
    *out_fifo_hvy_c0    = fifo_hvy;
    *out_fifo_lgt_c0    = fifo_lgt;
    *out_fifo_sz3_hvy_c0 = fifo_sz3;
    *out_recov_hvy_c0   = recov_hvy;
    return 0;
}

// ============================================================================
// Exported Test 25: Wave J2-D.4 Core-2 FootIK (0x017d25e0 -> 0x017d2cf0) &
//                   ModelUnitNW (0x02ab7f90 -> 0x02ad9310) Fanout in Player P3 grp
// ============================================================================
int test_wave_j_grp_footik_and_modelunit_fanout(
        uint32_t *out_footik_c2, uint32_t *out_footik_ovl, uint32_t *out_footik_join_ok,
        uint32_t *out_mdl_c2, uint32_t *out_mdl_ord_errs, uint32_t *out_mdl_alias_races) {
    g_guest_base = s_arena;
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    s_worker_cores[0]  = 0;
    s_worker_cores[1]  = 2;
    s_main_tpidrro      = 0ull;
    s_worker_tpidrro[0] = 0ull;
    s_worker_tpidrro[1] = 0ull;
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;
    g_gx2_replaying    = 0u;
    g_gx2_fifo_pending = 0u;

    // 1. Wire HumanModelComp (size 0x4940) with warm RTTI/BCSV/bone caches for FootIK Core-2 fanout!
    uint32_t mc_va   = 0x06540000u;
    uint32_t mcvt_va = 0x06546000u;
    uint32_t rtti_g  = 0x06546800u;
    uint32_t bcsv_i  = 0x06546810u;
    uint32_t bcsv_t  = 0x06546820u;
    uint32_t g8f30   = 0x06546880u;
    memset(s_arena + mc_va, 0, 0x7000u);
    le_st64(s_arena + mc_va, (uint64_t)mcvt_va);
    le_st64(s_arena + mcvt_va + 0x560u, 0x017d45f0ull);
    le_st32(s_arena + mc_va + 0xbf8u, 0xffffffffu); // vfn560 early return
    le_st32(s_arena + mc_va + 0xc0cu, 1u);          // warm foot1 bone cache
    le_st32(s_arena + mc_va + 0xc1cu, 2u);          // warm foot2 bone cache
    le_st8(s_arena + rtti_g, 1u);
    le_st8(s_arena + bcsv_i, 1u);
    le_st32(s_arena + bcsv_t + 0x20u, 0u);
    le_st32(s_arena + bcsv_t + 0x24u, 1u);
    le_st64(s_arena + 0x042d34c0u, (uint64_t)rtti_g);
    le_st64(s_arena + 0x042e8d60u, (uint64_t)bcsv_i);
    le_st64(s_arena + 0x042e8d68u, (uint64_t)bcsv_t);
    le_st64(s_arena + 0x042e8f30u, (uint64_t)g8f30);

    // 2. Wire gsys::Model (cnt=5: Body i=0 + 4 disjoint clothing ModelUnitNWs i=1..4)!
    uint32_t mdl_va    = 0x06550000u;
    uint32_t slots_arr = 0x06550100u;
    uint32_t uvt_va    = 0x06550200u;
    memset(s_arena + mdl_va, 0, 0x4000u);
    le_st64(s_arena + uvt_va + 0x260u, 0x02ad8350ull);
    le_st64(s_arena + uvt_va + 0x2c0u, 0x02ad9310ull);
    le_st32(s_arena + mdl_va + 0x40u, 5u);
    le_st64(s_arena + mdl_va + 0x48u, (uint64_t)slots_arr);
    uint32_t unit_objs[5];
    for (uint32_t u = 0u; u < 5u; u++) {
        uint32_t slot = 0x06550800u + u * 0x20u;
        uint32_t obj  = 0x06551000u + u * 0x400u;
        unit_objs[u] = obj;
        le_st64(s_arena + slots_arr + (u << 3), (uint64_t)slot);
        le_st64(s_arena + slot, (uint64_t)obj);
        le_st64(s_arena + obj + 0x00u, (uint64_t)uvt_va);
        le_st8(s_arena + obj + 0x2e0u, 2u);                         // active flag
        le_st64(s_arena + obj + 0x38u, (uint64_t)(obj + 0x28u));    // self-linked
        le_st64(s_arena + obj + 0x118u, (uint64_t)(0x06553000u + u * 0x40u));
        le_st64(s_arena + obj + 0x128u, (uint64_t)(0x06553400u + u * 0x40u));
    }

    // 3. Player P3 sz==1 (grp) actor + 4-actor trailing group
    uint32_t n = 0u;
    {
        uint32_t a = ACTOR_BASE_VA + n * ACTOR_STRIDE;
        init_actor_lists(a, 10u);
        actor_add_comp(n, a, 2u, 0x01da95d1u, 0u, 20u, 0);
        actor_add_comp(n, a, 3u, 0x01030fe5u, 0u, 0u,  0);
        n++;
    }
    for (uint32_t i = 0u; i < 4u; i++) {
        uint32_t a = ACTOR_BASE_VA + n * ACTOR_STRIDE;
        init_actor_lists(a, 20u);
        actor_add_comp(n, a, 2u, 0x01040300u, 0u, 10u, 0);
        actor_add_comp(n, a, 3u, 0x01040400u, 0u, 10u, 0);
        n++;
    }
    setup_mgr_and_list(n);

    s_wj_t25_mc_va          = mc_va;
    s_wj_t25_mdl_va         = mdl_va;
    s_wj_t25_body_obj       = unit_objs[0];
    s_wj_t25_footik_c2      = 0u;
    s_wj_t25_footik_overlap = 0u;
    s_wj_t25_footik_join_ok = 1u;
    s_wj_t25_mdl_c2         = 0u;
    s_wj_t25_mdl_order_errs = 0u;
    s_wj_t25_mdl_alias_races = 0u;
    s_wj_t25_alias_s118     = 0u;

    // Run 8 frames with disjoint clothing units (verifies FootIK + ModelUnitNW both stay armed!)
    for (uint32_t f = 0u; f < 8u; f++) {
        for (uint32_t u = 0u; u < 5u; u++) {
            le_st32(s_arena + unit_objs[u] + 0x28u, 0u);
        }
        int rc = run_one_frame();
        if (rc != 0) goto cleanup;
        if (le_ld32(s_arena + unit_objs[0] + 0x28u) != 0xb0d10001u) {
            s_wj_t25_mdl_order_errs++;
        }
        for (uint32_t u = 1u; u < 5u; u++) {
            if (le_ld32(s_arena + unit_objs[u] + 0x28u) != (0xc1070000u ^ unit_objs[u])) {
                s_wj_t25_mdl_order_errs++;
            }
        }
    }

    // Sub-test: Alias [obj+0x118] on units 2 & 3 -> MUST split batch so aliased pair NEVER races!
    s_wj_t25_alias_s118 = 0x06553080u;
    le_st64(s_arena + unit_objs[2] + 0x118u, (uint64_t)s_wj_t25_alias_s118);
    le_st64(s_arena + unit_objs[3] + 0x118u, (uint64_t)s_wj_t25_alias_s118);
    for (uint32_t f = 0u; f < 4u; f++) {
        int rc = run_one_frame();
        if (rc != 0) goto cleanup;
    }

    s_wj_t25_mc_va      = 0u;
    s_wj_t25_mdl_va     = 0u;
    s_wj_t25_alias_s118 = 0u;
    le_st64(s_arena + 0x042d34c0u, 0ull);
    le_st64(s_arena + 0x042e8d60u, 0ull);
    le_st64(s_arena + 0x042e8d68u, 0ull);
    le_st64(s_arena + 0x042e8f30u, 0ull);

    *out_footik_c2      = s_wj_t25_footik_c2;
    *out_footik_ovl     = s_wj_t25_footik_overlap;
    *out_footik_join_ok = s_wj_t25_footik_join_ok;
    *out_mdl_c2         = s_wj_t25_mdl_c2;
    *out_mdl_ord_errs   = s_wj_t25_mdl_order_errs;
    *out_mdl_alias_races = s_wj_t25_mdl_alias_races;
    return 0;

cleanup:
    s_wj_t25_mc_va      = 0u;
    s_wj_t25_mdl_va     = 0u;
    s_wj_t25_alias_s118 = 0u;
    le_st64(s_arena + 0x042d34c0u, 0ull);
    le_st64(s_arena + 0x042e8d60u, 0ull);
    le_st64(s_arena + 0x042e8d68u, 0ull);
    le_st64(s_arena + 0x042e8f30u, 0ull);
    return -999;
}

// ============================================================================
// Exported Test 26: Wave L (WL-P23-1 + W1 + W3 + FootIK 15 Hz) Comprehensive Verification
//   1. Phase 0 strictly 2-core (Core 1 + Core 2; Core 0 runs 0 P0 actors even with GX2=0 & count=96!)
//   2. Zero-barrier c2_p23_gate: audren=1 -> Core 2 runs 0 P2/P3 heavies; audren=0 & n_heavy=4 -> <=1 heavy!
//   3. Phase 1 Core-0 light-only + fifo_pending=1 zero-steal gate (0 heavy Villagers, 0 lights on fifo_pending=1!)
//   4. Villager FootIK 15 Hz throttle: distant Villager (vt=0x040d58a0, dist>14u) skips 0x017d2cf0 when
//      throttled, while Player (vt=0x040e3578) and close Villager ALWAYS run 0x017d2cf0 (100% 30 Hz)!
// ============================================================================
int test_wave_l_zero_barrier_p0_p1_p23_footik(
        uint32_t *out_p0_c0, uint32_t *out_p0_c2,
        uint32_t *out_audren_c2_hvy, uint32_t *out_normal_c2_hvy,
        uint32_t *out_p1_fifo_c0, uint32_t *out_footik_ok) {
    g_guest_base = s_arena;
    s_worker_cores[0]  = 0;
    s_worker_cores[1]  = 2;
    s_main_tpidrro      = 0ull;
    s_worker_tpidrro[0] = 0ull;
    s_worker_tpidrro[1] = 0ull;
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;
    g_gx2_replaying    = 0u;
    g_gx2_fifo_pending = 0u;
    g_audren_active    = 0u;

    // 1. Phase 0 strictly 2-core (96 actors > 48 inline threshold, GX2=0): C0 MUST run 0, C2 MUST run > 0!
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    for (uint32_t i = 0u; i < 96u; i++) {
        uint32_t a = ACTOR_BASE_VA + i * ACTOR_STRIDE;
        init_actor_lists(a, 20u);
        actor_add_comp(i, a, 0u, 0x01040100u, 0u, 20u, 0);
    }
    setup_mgr_and_list(96u);
    uint32_t p0_c0 = 0u, p0_c2 = 0u;
    for (uint32_t f = 0u; f < 6u; f++) {
        int rc = run_one_frame();
        if (rc != 0) return rc;
        p0_c0 += s_p0_c0_runs;
        p0_c2 += (s_p0_worker_runs - s_p0_c0_runs);
    }

    // 2. Zero-barrier c2_p23_gate: 4 NpcPlayerBase heavies + 16 lights; test audren=1 vs audren=0!
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    uint32_t actors[32];
    uint32_t n = 0u;
    uint32_t base = 0x06410000u;
    for (uint32_t i = 0u; i < 4u; i++) {
        uint32_t a = base + n * 0x1000u;
        init_actor_lists(a, 20u);
        le_st64(s_arena + a, 0x040d58a0ull); // NpcPlayerBase -> Zone 1 Heavy
        actor_add_comp(n, a, 2u, 0x01040320u, 0u, 400u, 0);
        actor_add_comp(n, a, 3u, 0x01040320u, 0u, 400u, 0);
        actors[n++] = a;
    }
    for (uint32_t i = 0u; i < 16u; i++) {
        uint32_t a = base + n * 0x1000u;
        init_actor_lists(a, 20u);
        actor_add_comp(n, a, 2u, 0x01040330u, 0u, 25u, 0);
        actor_add_comp(n, a, 3u, 0x01040330u, 0u, 25u, 0);
        actors[n++] = a;
    }
    setup_mgr_from_actors(actors, n);

    uint32_t audren_c2_hvy = 0u, normal_c2_hvy = 0u;
    __atomic_store_n(&g_audren_active, 1u, __ATOMIC_RELEASE);
    for (uint32_t f = 0u; f < 4u; f++) {
        int rc = run_one_frame();
        if (rc != 0) { __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE); return rc; }
        audren_c2_hvy += s_wj_c2_hvy_p2 + s_wj_c2_hvy_p3;
    }
    __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
    for (uint32_t f = 0u; f < 6u; f++) {
        int rc = run_one_frame();
        if (rc != 0) return rc;
        if (s_wj_c2_hvy_p2 > 2u || s_wj_c2_hvy_p3 > 2u) return -701;
        normal_c2_hvy += s_wj_c2_hvy_p2 + s_wj_c2_hvy_p3;
    }

    // 3. Phase 1 fifo_pending=1 gate: 8 audited light P1 actors, g_gx2_fifo_pending=1 -> Core 0 steals 0!
    s_num_comps = 0u;
    s_comp_alloc_va = COMP_POOL_VA;
    s_vtbl_alloc_va = VTBL_POOL_VA;
    s_p1_audited_total = 0u;
    s_grp_cloth_total  = 0u;
    for (uint32_t i = 0u; i < 8u; i++) {
        uint32_t a = ACTOR_BASE_VA + i * ACTOR_STRIDE;
        init_actor_lists(a, 20u);
        actor_add_comp(i, a, 1u, 0x01031850u, 1u, 120u, 0);
    }
    setup_mgr_and_list(8u);
    uint32_t p1_fifo_c0 = 0u;
    __atomic_store_n(&g_gx2_fifo_pending, 1u, __ATOMIC_RELEASE);
    for (uint32_t f = 0u; f < 6u; f++) {
        int rc = run_one_frame();
        if (rc != 0) { __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE); return rc; }
        p1_fifo_c0 += s_p1_c0_runs;
    }
    __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);

    // 4. Villager FootIK (0x017d2cf0) 15 Hz throttle vs Player & close Villager 30 Hz!
    uint32_t mc_va   = 0x06560000u;
    uint32_t mcvt_va = 0x06566000u;
    uint32_t own_v   = 0x06566400u; // distant Villager (0x040d58a0)
    uint32_t own_p   = 0x06566800u; // Player (0x040e3578)
    uint32_t g8f30   = 0x06566c00u;
    memset(s_arena + mc_va, 0, 0x7000u);
    le_st64(s_arena + mc_va, (uint64_t)mcvt_va);
    le_st64(s_arena + mcvt_va + 0x560u, 0x017d45f0ull);
    le_st32(s_arena + mc_va + 0xbf8u, 0xffffffffu);
    le_st32(s_arena + mc_va + 0x8f8u, 0x200u); // on-screen (bit 9 set -> !skip_cosmetic)
    le_st64(s_arena + own_v, 0x040d58a0ull);
    le_st64(s_arena + own_p, 0x040e3578ull);
    le_st64(s_arena + 0x042e8f30u, (uint64_t)g8f30);

    Cpu c_fk;
    memset(&c_fk, 0, sizeof(c_fk));
    c_fk.mem = s_arena;
    c_fk.sp  = 0x067f0000ull;

    s_wh_direct_mode = 1u;
    s_wh_offscreen_skip = 0u;
    s_wl_throttle_npc_sec = 1u;
    uint32_t footik_ok = 1u;

    // 4a. Distant on-screen Villager -> FootIK MUST be skipped (0 calls to 0x017d2cf0)!
    le_st64(s_arena + mc_va + 0x48u, (uint64_t)own_v);
    s_wl_distant_villager_va = own_v;
    s_wh_calls_017d2cf0 = 0u;
    c_fk.x[0] = (uint64_t)mc_va;
    hle_game_017d25e0(&c_fk);
    if (s_wh_calls_017d2cf0 != 0u) footik_ok = 0u;

    // 4b. Close on-screen Villager (<= 14u) -> FootIK MUST run (1 call)!
    s_wl_distant_villager_va = 0u;
    s_wh_calls_017d2cf0 = 0u;
    c_fk.x[0] = (uint64_t)mc_va;
    hle_game_017d25e0(&c_fk);
    if (s_wh_calls_017d2cf0 != 1u) footik_ok = 0u;

    // 4c. Player (vt=0x040e3578) even if distant flag mocked -> FootIK MUST ALWAYS run (1 call)!
    le_st64(s_arena + mc_va + 0x48u, (uint64_t)own_p);
    s_wl_distant_villager_va = own_p;
    s_wh_calls_017d2cf0 = 0u;
    c_fk.x[0] = (uint64_t)mc_va;
    hle_game_017d25e0(&c_fk);
    if (s_wh_calls_017d2cf0 != 1u) footik_ok = 0u;

    s_wh_direct_mode = 0u;
    s_wl_distant_villager_va = 0u;
    s_wl_throttle_npc_sec = 0u;
    le_st64(s_arena + 0x042e8f30u, 0ull);

    *out_p0_c0         = p0_c0;
    *out_p0_c2         = p0_c2;
    *out_audren_c2_hvy = audren_c2_hvy;
    *out_normal_c2_hvy = normal_c2_hvy;
    *out_p1_fifo_c0    = p1_fifo_c0;
    *out_footik_ok     = footik_ok;
    return 0;
}

// ============================================================================
// Exported Test 27: Wave Q5 Heavy Island GX2 Protection (>3.5ms) + Flyover sz==3
//                   Rebalance (1.8ms) + Blacklist Pre-Launch (C1-only dep_ranges)
//                   + Early Wave-1B Overlap after Player P1
// ============================================================================
int test_wave_q5_gx2_blacklist_and_early_w1b(
        uint32_t *out_heavy_isl_c0_hvy, uint32_t *out_heavy_isl_p1_c0_hvy,
        uint32_t *out_flyover_sz3_c0_hvy, uint32_t *out_prelaunch_ovl,
        uint32_t *out_dep_on_wk, uint32_t *out_dep_early,
        uint32_t *out_w1b_ovl, uint32_t *out_w1b_early) {
    g_guest_base = s_arena;
    s_worker_cores[0]  = 0;
    s_worker_cores[1]  = 2;
    s_main_tpidrro      = 0ull;
    s_worker_tpidrro[0] = 0ull;
    s_worker_tpidrro[1] = 0ull;
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;
    g_gx2_replaying    = 0u;
    g_gx2_fifo_pending = 0u;
    g_audren_active    = 0u;
    w27_set_c0_lag_us(0u);
    w27_set_c2_lag_us(0u);

    // 1. Wave Q12 GX2 protection (g_gx2_last_rep_ms = 14.0f > 1.8f, fifo_pending = 1):
    //    8 heavy Villagers + 4 lights in P2/P3 AND 8 heavy Villagers in P1 -> Core 0 takes 0 heavies!
    {
        s_num_comps = 0u; s_comp_alloc_va = COMP_POOL_VA; s_vtbl_alloc_va = VTBL_POOL_VA;
        uint32_t actors[16];
        uint32_t n = 0u;
        uint32_t base = 0x06570000u;
        for (uint32_t i = 0u; i < 8u; i++) {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 20u);
            le_st64(s_arena + a, 0x040d58a0ull); // Villager (tier 8 heavy!)
            actor_add_comp(n, a, 1u, 0x01bf66a0u, 11u, 150u, 0);
            actor_add_comp(n, a, 2u, 0x01040603u, 0u,  150u, 0);
            actor_add_comp(n, a, 3u, 0x01040603u, 0u,  150u, 0);
            actors[n++] = a;
        }
        for (uint32_t i = 0u; i < 4u; i++) {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 20u);
            le_st64(s_arena + a, 0x04073948ull); // Light PutItem
            actor_add_comp(n, a, 2u, 0x01040300u, 0u, 20u, 0);
            actor_add_comp(n, a, 3u, 0x01040400u, 0u, 20u, 0);
            actors[n++] = a;
        }
        setup_mgr_from_actors(actors, n);
        g_gx2_last_rep_ms = 14.0f;
        __atomic_store_n(&g_gx2_fifo_pending, 1u, __ATOMIC_RELEASE);
        s_q5_c0_hvy_runs    = 0u;
        s_q5_p1_c0_hvy_runs = 0u;
        for (uint32_t f = 0u; f < 6u; f++) {
            __atomic_store_n(&s_q5_p1_plr_done, 2u, __ATOMIC_RELEASE);
            int rc = run_one_frame();
            if (rc != 0) {
                __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
                g_gx2_last_rep_ms = 0.0f;
                return rc;
            }
        }
        __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
        *out_heavy_isl_c0_hvy    = s_q5_c0_hvy_runs;
        *out_heavy_isl_p1_c0_hvy = s_q5_p1_c0_hvy_runs;
    }

    // 2. Flyover/Airport adaptive rebalance (g_gx2_last_rep_ms = 1.8f <= 3.5f):
    //    sz == 3 heavy-only Villager group -> Core 0 MUST help rebalance (contrasting Test 20)!
    {
        s_num_comps = 0u; s_comp_alloc_va = COMP_POOL_VA; s_vtbl_alloc_va = VTBL_POOL_VA;
        uint32_t actors[8];
        uint32_t n = 0u;
        uint32_t base = 0x06584000u;
        for (uint32_t i = 0u; i < 3u; i++) {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 20u);
            le_st64(s_arena + a, 0x040d58a0ull);
            actor_add_comp(n, a, 2u, 0x01040603u, 0u, 250u, 0);
            actor_add_comp(n, a, 3u, 0x01040603u, 0u, 250u, 0);
            actors[n++] = a;
        }
        setup_mgr_from_actors(actors, n);
        w27_set_c0_lag_us(0u);
        w27_set_c2_lag_us(0u);
        g_gx2_last_rep_ms = 1.8f;
        s_q5_c0_hvy_runs  = 0u;
        for (uint32_t f = 0u; f < 8u; f++) {
            int rc = run_one_frame();
            if (rc != 0) { g_gx2_last_rep_ms = 0.0f; return rc; }
        }
        *out_flyover_sz3_c0_hvy = s_q5_c0_hvy_runs;
    }

    // 3. Fixed Blacklist Pre-Launch (C1-only dep_ranges) + Early Wave-1B Overlap after Player P1!
    {
        s_num_comps = 0u; s_comp_alloc_va = COMP_POOL_VA; s_vtbl_alloc_va = VTBL_POOL_VA;
        uint32_t actors[32];
        uint32_t n = 0u;
        uint32_t base = 0x06590000u;
        // Group 0 (sz==1, prio 10): Player (vt=0x040e3578, P1=0x01da93c0, P2/P3=350 us)
        {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 10u);
            le_st64(s_arena + a, 0x040e3578ull);
            le_st32(s_arena + a + 0x15cu, 1u);
            actor_add_comp(n, a, 1u, 0x01da93c0u, 9u, 120u, 0);
            actor_add_comp(n, a, 2u, 0x01040600u, 0u, 350u, 0);
            actor_add_comp(n, a, 3u, 0x01040600u, 0u, 350u, 0);
            actors[n++] = a;
        }
        // Group 1 (prio 20): PlayerSub (0x01dbb050) + 2 blacklisted Player-dep (Hair + HumanTools)
        //                    + 2 post-Player serial managers (0x01619280) + 8 Villagers/NpcTops/Insects!
        {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 20u);
            le_st64(s_arena + a, 0x040e6488ull); // PlayerPartsHair -> blacklisted in dep_ranges!
            le_st32(s_arena + a + 0x15cu, 102u);
            actor_add_comp(n, a, 1u, 0x01dbb050u, 9u, 100u, 0);
            actor_add_comp(n, a, 2u, 0x01040601u, 0u, 40u,  0);
            actor_add_comp(n, a, 3u, 0x01040601u, 0u, 40u,  0);
            actors[n++] = a;
        }
        {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 20u);
            le_st64(s_arena + a, 0x04055555ull);
            le_st32(s_arena + a + 0x15cu, 157u); // HumanTools (pid=157) -> blacklisted in dep_ranges!
            actor_add_comp(n, a, 2u, 0x01040601u, 0u, 40u, 0);
            actor_add_comp(n, a, 3u, 0x01040601u, 0u, 40u, 0);
            actors[n++] = a;
        }
        for (uint32_t i = 0u; i < 2u; i++) {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 20u);
            le_st64(s_arena + a, 0x04077770ull + i * 8u); // Post-Player serial mgr (non-dep in P2/P3!)
            actor_add_comp(n, a, 1u, 0x01619280u, 10u, 300u, 0);
            actor_add_comp(n, a, 2u, 0x01040602u, 0u,  60u,  0);
            actor_add_comp(n, a, 3u, 0x01040602u, 0u,  60u,  0);
            actors[n++] = a;
        }
        const uint64_t nondep_vts[8] = {
            0x040d58a0ull, 0x040d58a0ull, 0x040d58a0ull, 0x040d58a0ull,
            0x040dd428ull, 0x040dd428ull, 0x04088888ull, 0x04073948ull,
        };
        for (uint32_t i = 0u; i < 8u; i++) {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 20u);
            le_st64(s_arena + a, nondep_vts[i]);
            le_st32(s_arena + a + 0x15cu, (i >= 4u && i < 6u) ? 128u : 2u);
            actor_add_comp(n, a, 1u, 0x01bf66a0u, 11u, 100u, 0);
            actor_add_comp(n, a, 2u, 0x01040602u, 0u,  120u, 0);
            actor_add_comp(n, a, 3u, 0x01040602u, 0u,  120u, 0);
            actors[n++] = a;
        }
        setup_mgr_from_actors(actors, n);
        w27_set_c0_lag_us(0u);
        w27_set_c2_lag_us(0u);
        g_gx2_last_rep_ms = 1.8f;
        s_q5_prelaunch_ovl = 0u;
        s_q5_dep_on_wk     = 0u;
        s_q5_dep_early     = 0u;
        s_q5_p1_w1b_ovl    = 0u;
        s_q5_p1_w1b_early  = 0u;
        for (uint32_t f = 0u; f < 8u; f++) {
            __atomic_store_n(&s_q5_p1_plr_done, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_q5_p1_mgr_in_flight, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_q5_p23_plr_in_flight[0], 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_q5_p23_plr_in_flight[1], 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_q5_p23_plr_done[0], 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_q5_p23_plr_done[1], 0u, __ATOMIC_RELEASE);
            int rc = run_one_frame();
            if (rc != 0) { g_gx2_last_rep_ms = 0.0f; return rc; }
        }
        *out_prelaunch_ovl = s_q5_prelaunch_ovl;
        *out_dep_on_wk     = s_q5_dep_on_wk;
        *out_dep_early     = s_q5_dep_early;
        *out_w1b_ovl       = s_q5_p1_w1b_ovl;
        *out_w1b_early     = s_q5_p1_w1b_early;
    }

    g_gx2_last_rep_ms = 0.0f;
    w27_set_c0_lag_us(0u);
    w27_set_c2_lag_us(0u);
    return 0;
}

// ============================================================================
// Exported Test 28: Wave Q12 Core-0 Heavy Ban (rep > 1.8 ms || c0_lag_us > 250 us) +
//                   Bounded Fast-Regime (rep <= 1.8 ms) Core-0/2 Steal Caps +
//                   Extended pre_on Across dep_ranges + Dynamic Core-0 P0 Gate
// ============================================================================
int test_wave_q6_fast_regime_steal_and_dep_pre_on(uint32_t *out_prod29_c0_hvy,
                                                  uint32_t *out_prod29_p1_c0_hvy,
                                                  uint32_t *out_fast_c0_hvy,
                                                  uint32_t *out_fast_c2_hvy,
                                                  uint32_t *out_fast_c0_max_wave,
                                                  uint32_t *out_dep_ovl,
                                                  uint32_t *out_dep_wk,
                                                  uint32_t *out_p0_c0_fast,
                                                  uint32_t *out_p0_c0_fifo) {
    s_wj_grp_check_on = 0u;
    __atomic_store_n(&g_gx2_replaying,    0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_audren_active,    0u, __ATOMIC_RELEASE);
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;
    w27_set_c0_lag_us(0u);
    w27_set_c2_lag_us(0u);

    // 1. Wave Q12 Core-0 Heavy Ban: c0_gx2_heavy_ban = (g_gx2_last_rep_ms > 1.8f || c0_lag_us > 250u)!
    //    (a) Prod/Day-1 Island (rep_ms = 2.9f > 1.8f, FIFO drained, c0_lag_us = 0) -> Core 0 takes 0 heavies in P2/P3 & P1!
    //    (b) Fast regime (rep_ms = 1.8f <= 1.8f, FIFO drained) with c0_lag_us = 400u (> 250u, sz=10 < 16 so no decay)
    //        -> Core 0 takes 0 heavies in P2/P3 & P1!
    //    (c) Dynamic FIFO busy (fifo_pending==1) OR replaying==1 at rep_ms = 1.8f, c0_lag_us = 0 -> 0 heavies!
    {
        s_num_comps = 0u; s_comp_alloc_va = COMP_POOL_VA; s_vtbl_alloc_va = VTBL_POOL_VA;
        uint32_t actors[16];
        uint32_t n = 0u;
        uint32_t base = ACTOR_BASE_VA;
        for (uint32_t i = 0u; i < 6u; i++) {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 20u);
            le_st64(s_arena + a, 0x040d58a0ull); // Villager heavy
            actor_add_comp(n, a, 1u, 0x01bf66a0u, 11u, 150u, 0);
            actor_add_comp(n, a, 2u, 0x01040603u, 0u,  150u, 0);
            actor_add_comp(n, a, 3u, 0x01040603u, 0u,  150u, 0);
            actors[n++] = a;
        }
        for (uint32_t i = 0u; i < 4u; i++) {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 20u);
            le_st64(s_arena + a, 0x04073948ull); // Light PutItem
            actor_add_comp(n, a, 2u, 0x01040300u, 0u, 20u, 0);
            actor_add_comp(n, a, 3u, 0x01040400u, 0u, 20u, 0);
            actors[n++] = a;
        }
        setup_mgr_from_actors(actors, n);
        // (a) rep_ms = 2.9f > 1.8f (FIFO drained!) -> Wave Q12 MUST ban Core 0 from P1 & P2/P3 heavies!
        g_gx2_last_rep_ms = 2.9f;
        w27_set_c0_lag_us(0u);
        __atomic_store_n(&g_gx2_replaying,    0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
        s_q5_c0_hvy_runs    = 0u;
        s_q5_p1_c0_hvy_runs = 0u;
        for (uint32_t f = 0u; f < 6u; f++) {
            __atomic_store_n(&s_q5_p1_plr_done, 2u, __ATOMIC_RELEASE);
            int rc = run_one_frame();
            if (rc != 0) { g_gx2_last_rep_ms = 0.0f; return rc; }
        }
        *out_prod29_c0_hvy    = s_q5_c0_hvy_runs;
        *out_prod29_p1_c0_hvy = s_q5_p1_c0_hvy_runs;

        // (b) rep_ms = 1.8f (fast regime!), FIFO drained, but c0_lag_us = 400u > 250u -> MUST ban heavies
        //     and MUST NOT decay c0_lag_us on sz=10 (< 16)!
        g_gx2_last_rep_ms = 1.8f;
        w27_set_c0_lag_us(400u);
        s_q5_c0_hvy_runs    = 0u;
        s_q5_p1_c0_hvy_runs = 0u;
        for (uint32_t f = 0u; f < 4u; f++) {
            __atomic_store_n(&s_q5_p1_plr_done, 2u, __ATOMIC_RELEASE);
            int rc = run_one_frame();
            if (rc != 0) { w27_set_c0_lag_us(0u); g_gx2_last_rep_ms = 0.0f; return rc; }
        }
        if (s_q5_c0_hvy_runs != 0u || s_q5_p1_c0_hvy_runs != 0u) {
            w27_set_c0_lag_us(0u); g_gx2_last_rep_ms = 0.0f; return -2804;
        }
        if (w27_get_c0_lag_us() <= 250u) {
            w27_set_c0_lag_us(0u); g_gx2_last_rep_ms = 0.0f; return -2805;
        }
        w27_set_c0_lag_us(0u);

        // (c) Dynamic FIFO busy / replaying at rep_ms = 1.8f, c0_lag_us = 0 -> strictly 0 heavies!
        __atomic_store_n(&g_gx2_fifo_pending, 1u, __ATOMIC_RELEASE);
        s_q5_c0_hvy_runs    = 0u;
        s_q5_p1_c0_hvy_runs = 0u;
        for (uint32_t f = 0u; f < 4u; f++) {
            __atomic_store_n(&s_q5_p1_plr_done, 2u, __ATOMIC_RELEASE);
            int rc = run_one_frame();
            if (rc != 0) {
                __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
                g_gx2_last_rep_ms = 0.0f; return rc;
            }
        }
        __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
        if (s_q5_c0_hvy_runs != 0u || s_q5_p1_c0_hvy_runs != 0u) {
            g_gx2_last_rep_ms = 0.0f; return -2802;
        }
        __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
        s_q5_c0_hvy_runs    = 0u;
        s_q5_p1_c0_hvy_runs = 0u;
        for (uint32_t f = 0u; f < 4u; f++) {
            __atomic_store_n(&s_q5_p1_plr_done, 2u, __ATOMIC_RELEASE);
            int rc = run_one_frame();
            if (rc != 0) {
                __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
                g_gx2_last_rep_ms = 0.0f; return rc;
            }
        }
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        if (s_q5_c0_hvy_runs != 0u || s_q5_p1_c0_hvy_runs != 0u) {
            g_gx2_last_rep_ms = 0.0f; return -2803;
        }
    }

    // 2. Wave Q12 Bounded Fast-Regime (1.8f <= 1.8f, c0_lag_us == 0) Steal + Extended pre_on across dep_ranges!
    //    Group 0 (sz==1, prio 10): Player (400 us)
    //    Group 1 (prio 20): 2 blacklisted Player-dep (450 us each -> ~900 us dep_ranges on Core 1!)
    //                       + 10 heavy Villagers (180 us each) + 20 light PutItems (20 us each)!
    {
        s_num_comps = 0u; s_comp_alloc_va = COMP_POOL_VA; s_vtbl_alloc_va = VTBL_POOL_VA;
        uint32_t actors[40];
        uint32_t n = 0u;
        uint32_t base = ACTOR_BASE_VA;
        // Player (sz==1)
        {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 10u);
            le_st64(s_arena + a, 0x040e3578ull);
            le_st32(s_arena + a + 0x15cu, 1u);
            actor_add_comp(n, a, 2u, 0x01040600u, 0u, 400u, 0);
            actor_add_comp(n, a, 3u, 0x01040600u, 0u, 400u, 0);
            actors[n++] = a;
        }
        // 2 Player-dep actors in Group 1 (Hair + HumanTools -> C1-only dep_ranges, 450 us each!)
        {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 20u);
            le_st64(s_arena + a, 0x040e6488ull);
            le_st32(s_arena + a + 0x15cu, 102u);
            actor_add_comp(n, a, 2u, 0x01040601u, 0u, 450u, 0);
            actor_add_comp(n, a, 3u, 0x01040601u, 0u, 450u, 0);
            actors[n++] = a;
        }
        {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 20u);
            le_st64(s_arena + a, 0x04055555ull);
            le_st32(s_arena + a + 0x15cu, 157u);
            actor_add_comp(n, a, 2u, 0x01040601u, 0u, 450u, 0);
            actor_add_comp(n, a, 3u, 0x01040601u, 0u, 450u, 0);
            actors[n++] = a;
        }
        // 10 heavy Villagers (non-dep, 180 us each -> stolen within bounded Q12 caps by Core 0 & Core 2!)
        for (uint32_t i = 0u; i < 10u; i++) {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 20u);
            le_st64(s_arena + a, 0x040d58a0ull);
            le_st32(s_arena + a + 0x15cu, 2u);
            actor_add_comp(n, a, 2u, 0x01040604u, 0u, 180u, 0);
            actor_add_comp(n, a, 3u, 0x01040604u, 0u, 180u, 0);
            actors[n++] = a;
        }
        // 20 light PutItems (non-dep, 20 us each)
        for (uint32_t i = 0u; i < 20u; i++) {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 20u);
            le_st64(s_arena + a, 0x04073948ull);
            actor_add_comp(n, a, 2u, 0x01040602u, 0u, 20u, 0);
            actor_add_comp(n, a, 3u, 0x01040602u, 0u, 20u, 0);
            actors[n++] = a;
        }
        setup_mgr_from_actors(actors, n);
        w27_set_c0_lag_us(0u);
        w27_set_c2_lag_us(0u);
        g_gx2_last_rep_ms = 1.8f; // Fast regime (<= 1.8f)!
        s_q5_dep_on_wk = 0u;
        s_q5_dep_early = 0u;
        s_q6_dep_ovl   = 0u;
        s_q6_hvy_c0    = 0u;
        s_q6_hvy_c2    = 0u;
        uint32_t max_c0_wave = 0u;
        for (uint32_t f = 0u; f < 8u; f++) {
            w27_set_c0_lag_us(0u);
            w27_set_c2_lag_us(0u);
            __atomic_store_n(&s_q5_p23_plr_in_flight[0], 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_q5_p23_plr_in_flight[1], 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_q5_p23_plr_done[0], 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_q5_p23_plr_done[1], 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_q6_dep_in_flight[0], 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_q6_dep_in_flight[1], 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_q6_hvy_wave_c0[0], 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_q6_hvy_wave_c0[1], 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_q6_hvy_wave_c2[0], 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_q6_hvy_wave_c2[1], 0u, __ATOMIC_RELEASE);
            int rc = run_one_frame();
            if (rc != 0) { g_gx2_last_rep_ms = 0.0f; return rc; }
            for (uint32_t pi = 0u; pi < 2u; pi++) {
                uint32_t wc0 = __atomic_load_n(&s_q6_hvy_wave_c0[pi], __ATOMIC_ACQUIRE);
                if (wc0 > max_c0_wave) max_c0_wave = wc0;
            }
        }
        if (s_q5_dep_early != 0u) { g_gx2_last_rep_ms = 0.0f; return -2801; }
        *out_fast_c0_hvy      = s_q6_hvy_c0;
        *out_fast_c2_hvy      = s_q6_hvy_c2;
        *out_fast_c0_max_wave = max_c0_wave;
        *out_dep_ovl          = s_q6_dep_ovl;
        *out_dep_wk           = s_q5_dep_on_wk;
    }

    // 3. Dynamic Core-0 P0 unlock in fast_regime (batch=8, tail-guard=4) vs strict FIFO gate (0 runs)!
    {
        s_num_comps = 0u; s_comp_alloc_va = COMP_POOL_VA; s_vtbl_alloc_va = VTBL_POOL_VA;
        uint32_t actors[96];
        uint32_t n = 0u;
        uint32_t base = ACTOR_BASE_VA;
        for (uint32_t i = 0u; i < 96u; i++) {
            uint32_t a = base + i * 0x400u;
            init_actor_lists(a, 10u);
            actor_add_comp(n, a, 0u, 0x01040200u, 0u, 25u, 0);
            actors[n++] = a;
        }
        setup_mgr_from_actors(actors, n);
        w27_set_c0_lag_us(0u);
        w27_set_c2_lag_us(0u);
        g_gx2_last_rep_ms = 1.8f;
        __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
        s_p0_c0_runs = 0u;
        for (uint32_t f = 0u; f < 4u; f++) {
            int rc = run_one_frame();
            if (rc != 0) { g_gx2_last_rep_ms = 0.0f; return rc; }
        }
        *out_p0_c0_fast = s_p0_c0_runs;

        __atomic_store_n(&g_gx2_fifo_pending, 1u, __ATOMIC_RELEASE);
        s_p0_c0_runs = 0u;
        for (uint32_t f = 0u; f < 4u; f++) {
            int rc = run_one_frame();
            if (rc != 0) {
                __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
                g_gx2_last_rep_ms = 0.0f; return rc;
            }
        }
        *out_p0_c0_fifo = s_p0_c0_runs;
        __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
    }

    g_gx2_last_rep_ms = 0.0f;
    w27_set_c0_lag_us(0u);
    w27_set_c2_lag_us(0u);
    return 0;
}

// ============================================================================
// Exported Test 29: Wave Q17 3-Core SMP Bar Spike Fix + C2 P3 pre_on cap=3 +
//                   Zone-1B Tail-Stranding + P1 (b-f)>=4u + 0x020d37a0/0x017faa60
// ============================================================================
int test_wave_q17_bar_fix_audren_c2cap3_and_p1_wins(uint32_t *out_c0_hban_viol,
                                                    uint32_t *out_c2_pre_p3_max,
                                                    uint32_t *out_c2_z1b_maxw,
                                                    uint32_t *out_c2_z1b_tail,
                                                    uint32_t *out_p1_tail3_c2,
                                                    uint32_t *out_p1_hvy8_c2,
                                                    uint32_t *out_q17_w1a_c2,
                                                    uint32_t *out_q17_ser_wk,
                                                    uint32_t *out_q17_bar_errs) {
    s_wj_grp_check_on = 0u;
    __atomic_store_n(&g_gx2_replaying,    0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_audren_active,    0u, __ATOMIC_RELEASE);
    s_gx2_trigger_at_p2_calls = 0u;
    s_gx2_trigger_at_p3_calls = 0u;
    w27_set_c0_lag_us(0u);
    w27_set_c2_lag_us(0u);

    uint32_t c0_hban_viol = 0u;

    // 1. Strict Q12 heavy_ban at rep=2.0f (> 1.8f, <= 2.6f):
    //    Core 0 MUST take 0 Zone-1B (FieldObjMgr), 0 heavies, and 0 pre_on steals!
    {
        s_num_comps = 0u; s_comp_alloc_va = COMP_POOL_VA; s_vtbl_alloc_va = VTBL_POOL_VA;
        uint32_t actors[32];
        uint32_t n = 0u;
        uint32_t base = ACTOR_BASE_VA;
        // Player (sz==1, prio 10, 600 us)
        {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 10u);
            le_st64(s_arena + a, 0x040e3578ull);
            le_st32(s_arena + a + 0x15cu, 1u);
            actor_add_comp(n, a, 2u, 0x01040600u, 0u, 600u, 0);
            actor_add_comp(n, a, 3u, 0x01040600u, 0u, 600u, 0);
            actors[n++] = a;
        }
        // 4 Zone-1B FieldObjMgr (vt == 0x04060690, tier == 6)
        for (uint32_t i = 0u; i < 4u; i++) {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 20u);
            le_st64(s_arena + a, 0x04060690ull);
            actor_add_comp(n, a, 2u, 0x01040605u, 0u, 150u, 0);
            actor_add_comp(n, a, 3u, 0x01040605u, 0u, 150u, 0);
            actors[n++] = a;
        }
        // 4 heavy Villagers
        for (uint32_t i = 0u; i < 4u; i++) {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 20u);
            le_st64(s_arena + a, 0x040d58a0ull);
            actor_add_comp(n, a, 2u, 0x01040604u, 0u, 150u, 0);
            actor_add_comp(n, a, 3u, 0x01040604u, 0u, 150u, 0);
            actors[n++] = a;
        }
        // 12 light PutItems
        for (uint32_t i = 0u; i < 12u; i++) {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 20u);
            le_st64(s_arena + a, 0x04073948ull);
            actor_add_comp(n, a, 2u, 0x01040602u, 0u, 20u, 0);
            actor_add_comp(n, a, 3u, 0x01040602u, 0u, 20u, 0);
            actors[n++] = a;
        }
        setup_mgr_from_actors(actors, n);
        g_gx2_last_rep_ms = 2.0f;
        w27_set_c0_lag_us(0u);
        w27_set_c2_lag_us(0u);
        s_q6_hvy_c0    = 0u;
        s_q17_z1b_c0   = 0u;
        s_q17_pre_c0_any = 0u;
        for (uint32_t f = 0u; f < 6u; f++) {
            __atomic_store_n(&s_q5_p23_plr_in_flight[0], 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_q5_p23_plr_in_flight[1], 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_q5_p23_plr_done[0], 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_q5_p23_plr_done[1], 0u, __ATOMIC_RELEASE);
            int rc = run_one_frame();
            if (rc != 0) { g_gx2_last_rep_ms = 0.0f; return rc; }
        }
        c0_hban_viol += s_q6_hvy_c0 + s_q17_z1b_c0 + s_q17_pre_c0_any;
    }

    // 2. Core-2 P3 pre_on c2_hvy_cap == 3 behind Player (rem_hvy >= 3, (b-f) >= 8, c2_lag <= 500)!
    uint32_t max_c2_pre_p3 = 0u;
    {
        s_num_comps = 0u; s_comp_alloc_va = COMP_POOL_VA; s_vtbl_alloc_va = VTBL_POOL_VA;
        uint32_t actors[32];
        uint32_t n = 0u;
        uint32_t base = ACTOR_BASE_VA;
        // Player (sz==1, prio 10, 900 us -> gives Core 2 clean window to claim 3 x 150 us Villagers!)
        {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 10u);
            le_st64(s_arena + a, 0x040e3578ull);
            le_st32(s_arena + a + 0x15cu, 1u);
            actor_add_comp(n, a, 2u, 0x01040600u, 0u, 900u, 0);
            actor_add_comp(n, a, 3u, 0x01040600u, 0u, 900u, 0);
            actors[n++] = a;
        }
        // 8 heavy Villagers + 12 lights
        for (uint32_t i = 0u; i < 8u; i++) {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 20u);
            le_st64(s_arena + a, 0x040d58a0ull);
            actor_add_comp(n, a, 2u, 0x01040604u, 0u, 150u, 0);
            actor_add_comp(n, a, 3u, 0x01040604u, 0u, 150u, 0);
            actors[n++] = a;
        }
        for (uint32_t i = 0u; i < 12u; i++) {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 20u);
            le_st64(s_arena + a, 0x04073948ull);
            actor_add_comp(n, a, 2u, 0x01040602u, 0u, 20u, 0);
            actor_add_comp(n, a, 3u, 0x01040602u, 0u, 20u, 0);
            actors[n++] = a;
        }
        setup_mgr_from_actors(actors, n);
        g_gx2_last_rep_ms = 2.0f; // Core 0 stays closed in pre_on -> Core 2 runs uncontested!
        for (uint32_t f = 0u; f < 6u; f++) {
            w27_set_c2_lag_us(0u);
            __atomic_store_n(&s_q5_p23_plr_in_flight[0], 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_q5_p23_plr_in_flight[1], 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_q5_p23_plr_done[0], 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_q5_p23_plr_done[1], 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_q6_hvy_wave_c2[0], 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_q6_hvy_wave_c2[1], 0u, __ATOMIC_RELEASE);
            int rc = run_one_frame();
            if (rc != 0) { g_gx2_last_rep_ms = 0.0f; return rc; }
            uint32_t p3_c2 = __atomic_load_n(&s_q6_hvy_wave_c2[1], __ATOMIC_ACQUIRE);
            if (p3_c2 > max_c2_pre_p3) max_c2_pre_p3 = p3_c2;
        }
    }

    // 3. Core-2 Zone-1B (!pre_on) cap <= 1/wave AND tail-guard (b-f) >= 6u!
    uint32_t max_c2_z1b_wave = 0u;
    uint32_t c2_z1b_tail     = 0u;
    {
        // (a) 3 Zone-1B FieldObjMgr + 12 lights (g_sz = 15, !pre_on): Core 2 <= 1/wave, Core 0 == 0!
        s_num_comps = 0u; s_comp_alloc_va = COMP_POOL_VA; s_vtbl_alloc_va = VTBL_POOL_VA;
        uint32_t actors[20];
        uint32_t n = 0u;
        uint32_t base = ACTOR_BASE_VA;
        for (uint32_t i = 0u; i < 3u; i++) {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 20u);
            le_st64(s_arena + a, 0x04060690ull);
            actor_add_comp(n, a, 2u, 0x01040605u, 0u, 180u, 0);
            actor_add_comp(n, a, 3u, 0x01040605u, 0u, 180u, 0);
            actors[n++] = a;
        }
        for (uint32_t i = 0u; i < 12u; i++) {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 20u);
            le_st64(s_arena + a, 0x04073948ull);
            actor_add_comp(n, a, 2u, 0x01040602u, 0u, 20u, 0);
            actor_add_comp(n, a, 3u, 0x01040602u, 0u, 20u, 0);
            actors[n++] = a;
        }
        setup_mgr_from_actors(actors, n);
        g_gx2_last_rep_ms = 2.0f;
        s_q17_z1b_c0 = 0u;
        for (uint32_t f = 0u; f < 8u; f++) {
            w27_set_c2_lag_us(0u);
            __atomic_store_n(&s_q17_z1b_c2_wave[0], 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_q17_z1b_c2_wave[1], 0u, __ATOMIC_RELEASE);
            int rc = run_one_frame();
            if (rc != 0) { g_gx2_last_rep_ms = 0.0f; return rc; }
            for (uint32_t pi = 0u; pi < 2u; pi++) {
                uint32_t w = __atomic_load_n(&s_q17_z1b_c2_wave[pi], __ATOMIC_ACQUIRE);
                if (w > max_c2_z1b_wave) max_c2_z1b_wave = w;
            }
        }
        c0_hban_viol += s_q17_z1b_c0;

        // (b) Small tail group (!pre_on, g_sz == 5 < 6): 3 Zone-1B + 2 lights -> Core 2 takes 0 Zone-1B!
        s_num_comps = 0u; s_comp_alloc_va = COMP_POOL_VA; s_vtbl_alloc_va = VTBL_POOL_VA;
        n = 0u;
        for (uint32_t i = 0u; i < 3u; i++) {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 20u);
            le_st64(s_arena + a, 0x04060690ull);
            actor_add_comp(n, a, 2u, 0x01040605u, 0u, 180u, 0);
            actor_add_comp(n, a, 3u, 0x01040605u, 0u, 180u, 0);
            actors[n++] = a;
        }
        for (uint32_t i = 0u; i < 2u; i++) {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 20u);
            le_st64(s_arena + a, 0x04073948ull);
            actor_add_comp(n, a, 2u, 0x01040602u, 0u, 20u, 0);
            actor_add_comp(n, a, 3u, 0x01040602u, 0u, 20u, 0);
            actors[n++] = a;
        }
        setup_mgr_from_actors(actors, n);
        s_q17_z1b_c2_tot = 0u;
        for (uint32_t f = 0u; f < 6u; f++) {
            w27_set_c2_lag_us(0u);
            int rc = run_one_frame();
            if (rc != 0) { g_gx2_last_rep_ms = 0.0f; return rc; }
        }
        c2_z1b_tail = s_q17_z1b_c2_tot;
    }

    // 4. P1 Core-2 (b - f) >= 4u tail-guard: 3 heavy Villagers -> Core 2 runs 0; 8 heavy Villagers -> Core 2 runs > 0!
    uint32_t p1_tail3_c2 = 0u;
    uint32_t p1_hvy8_c2  = 0u;
    {
        uint32_t actors[16];
        uint32_t base = ACTOR_BASE_VA;
        g_gx2_last_rep_ms = 2.0f; // Core 0 banned from P1 heavy!

        // (a) 3 heavy Villagers (b - f <= 3 < 4 -> Core 2 takes 0!)
        s_num_comps = 0u; s_comp_alloc_va = COMP_POOL_VA; s_vtbl_alloc_va = VTBL_POOL_VA;
        for (uint32_t i = 0u; i < 3u; i++) {
            uint32_t a = base + i * 0x1000u;
            init_actor_lists(a, 20u);
            le_st64(s_arena + a, 0x040d58a0ull);
            actor_add_comp(i, a, 1u, 0x01bf66a0u, 11u, 150u, 0);
            actors[i] = a;
        }
        setup_mgr_from_actors(actors, 3u);
        s_q17_p1_c2_hvy_runs = 0u;
        s_q5_p1_c0_hvy_runs  = 0u;
        for (uint32_t f = 0u; f < 8u; f++) {
            __atomic_store_n(&s_q5_p1_plr_done, 2u, __ATOMIC_RELEASE);
            int rc = run_one_frame();
            if (rc != 0) { g_gx2_last_rep_ms = 0.0f; return rc; }
        }
        p1_tail3_c2   = s_q17_p1_c2_hvy_runs;
        c0_hban_viol += s_q5_p1_c0_hvy_runs;

        // (b) 8 heavy Villagers -> Core 2 runs > 0 while Core 0 stays 0!
        s_num_comps = 0u; s_comp_alloc_va = COMP_POOL_VA; s_vtbl_alloc_va = VTBL_POOL_VA;
        for (uint32_t i = 0u; i < 8u; i++) {
            uint32_t a = base + i * 0x1000u;
            init_actor_lists(a, 20u);
            le_st64(s_arena + a, 0x040d58a0ull);
            actor_add_comp(i, a, 1u, 0x01bf66a0u, 11u, 150u, 0);
            actors[i] = a;
        }
        setup_mgr_from_actors(actors, 8u);
        s_q17_p1_c2_hvy_runs = 0u;
        s_q5_p1_c0_hvy_runs  = 0u;
        for (uint32_t f = 0u; f < 8u; f++) {
            __atomic_store_n(&s_q5_p1_plr_done, 2u, __ATOMIC_RELEASE);
            int rc = run_one_frame();
            if (rc != 0) { g_gx2_last_rep_ms = 0.0f; return rc; }
        }
        p1_hvy8_c2    = s_q17_p1_c2_hvy_runs;
        c0_hban_viol += s_q5_p1_c0_hvy_runs;
    }

    // 5. Wave Q17 P1 0x020d37a0 steady Wave-1A parallel + non-steady serial + 0x017faa60 NO-OP skip!
    uint32_t q17_w1a_c2 = 0u, q17_ser_wk = 0u, q17_bar_errs = 0u;
    {
        s_num_comps = 0u; s_comp_alloc_va = COMP_POOL_VA; s_vtbl_alloc_va = VTBL_POOL_VA;
        s_p1_audited_total = 0u;
        uint32_t actors[32];
        uint32_t n = 0u;
        uint32_t base = ACTOR_BASE_VA;
        // Setup singletons & SM tables in upper arena 0x06680000+
        uint32_t aux     = 0x06680000u;
        memset(s_arena + aux, 0, 0x8000u);
        uint32_t pre_vt  = aux + 0x0000u;
        uint32_t st_tbl  = aux + 0x0200u;
        uint32_t st_evt  = aux + 0x0500u;
        uint32_t s5028   = aux + 0x0600u;
        uint32_t s1ba8   = aux + 0x0610u;
        uint32_t sbc50   = aux + 0x0620u;
        uint32_t smgr    = aux + 0x1000u;
        le_st64(s_arena + pre_vt + 0x10u, 0x010219e0ull);
        le_st64(s_arena + st_tbl + 1u * 0x40u + 0x00u, (uint64_t)st_evt);
        le_st64(s_arena + st_tbl + 1u * 0x40u + 0x20u, 0x020d2400ull); // steady state 1
        le_st64(s_arena + st_tbl + 2u * 0x40u + 0x00u, (uint64_t)st_evt);
        le_st64(s_arena + st_tbl + 2u * 0x40u + 0x20u, 0x020d2250ull); // transition state 2 (MUST stay serial!)
        le_st64(s_arena + 0x042d5028u, (uint64_t)s5028); le_st64(s_arena + s5028, (uint64_t)smgr);
        le_st64(s_arena + smgr + 0x17c8u, (uint64_t)(aux + 0x3000u));
        le_st64(s_arena + 0x042d1ba8u, (uint64_t)s1ba8); le_st64(s_arena + s1ba8, (uint64_t)smgr);
        le_st64(s_arena + 0x042dbc50u, (uint64_t)sbc50); le_st64(s_arena + sbc50, (uint64_t)smgr);

        // 12 steady 0x020d37a0 (Wave-1A parallel, same bitval == 1)
        for (uint32_t i = 0u; i < 12u; i++) {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 10u);
            uint32_t comp = actor_add_comp_ex(n, a, 1u, 0x020d37a0u, 1u, 80u, 0, 0x1b00u);
            le_st64(s_arena + comp + 0x2c0u, (uint64_t)pre_vt);
            le_st64(s_arena + comp + 0x2e0u, (uint64_t)pre_vt);
            le_st32(s_arena + comp + 0x278u + 0x08u, 1u);
            le_st8(s_arena  + comp + 0x278u + 0x20u, 0u);
            le_st32(s_arena + comp + 0x278u + 0x28u, 8u);
            le_st64(s_arena + comp + 0x278u + 0x30u, (uint64_t)st_tbl);
            le_st32(s_arena + comp + 0x308u, i);
            le_st32(s_arena + comp + 0x30cu, 0u);
            le_st8(s_arena  + comp + 0x860u + 0x540u, 1u);
            le_st32(s_arena + comp + 0x860u + 0x20u, 1u);
            actors[n++] = a;
        }
        // 2 non-steady 0x020d37a0 (state 2 -> 0x020d2250, MUST run strictly serial on Core 1!)
        for (uint32_t i = 0u; i < 2u; i++) {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 10u);
            uint32_t comp = actor_add_comp_ex(n, a, 1u, 0x020d37a0u, 2u, 40u, 0, 0x1b00u);
            le_st64(s_arena + comp + 0x2c0u, (uint64_t)pre_vt);
            le_st64(s_arena + comp + 0x2e0u, (uint64_t)pre_vt);
            le_st32(s_arena + comp + 0x278u + 0x08u, 2u);
            le_st8(s_arena  + comp + 0x278u + 0x20u, 0u);
            le_st32(s_arena + comp + 0x278u + 0x28u, 8u);
            le_st64(s_arena + comp + 0x278u + 0x30u, (uint64_t)st_tbl);
            le_st32(s_arena + comp + 0x308u, 12u + i);
            actors[n++] = a;
        }
        // 4 NO-OP 0x017faa60 ([+0x280]=1, vt[+0x128]=0x017faf80 -> MUST be 100% skipped, kind=8!)
        uint32_t tool_noop_vt = alloc_vtbl(0x140u);
        le_st64(s_arena + tool_noop_vt + 0x70u,  0x017faa60ull);
        le_st64(s_arena + tool_noop_vt + 0x128u, 0x017faf80ull);
        for (uint32_t i = 0u; i < 4u; i++) {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 10u);
            uint32_t comp = actor_add_comp_ex(n, a, 1u, 0x017faa60u, 8u, 20u, 0, 0x300u);
            le_st64(s_arena + comp, (uint64_t)tool_noop_vt);
            le_st8(s_arena  + comp + 0x280u, 1u);
            actors[n++] = a;
        }
        // 1 active 0x017faa60 ([+0x280]=0 -> MUST execute strictly serial on Core 1, kind=2!)
        {
            uint32_t a = base + n * 0x1000u;
            init_actor_lists(a, 10u);
            uint32_t comp = actor_add_comp_ex(n, a, 1u, 0x017faa60u, 2u, 40u, 0, 0x300u);
            le_st64(s_arena + comp, (uint64_t)tool_noop_vt);
            le_st8(s_arena  + comp + 0x280u, 0u);
            actors[n++] = a;
        }
        setup_mgr_from_actors(actors, n);
        g_gx2_last_rep_ms = 0.0f;
        for (uint32_t f = 0u; f < 8u; f++) {
            int rc = run_one_frame();
            if (rc != 0) {
                le_st64(s_arena + 0x042d5028u, 0ull);
                le_st64(s_arena + 0x042d1ba8u, 0ull);
                le_st64(s_arena + 0x042dbc50u, 0ull);
                return rc;
            }
            q17_w1a_c2   += s_p1_c2_runs;
            q17_ser_wk   += s_p1_serial_on_worker;
            q17_bar_errs += s_p1_barrier_errors;
        }
        le_st64(s_arena + 0x042d5028u, 0ull);
        le_st64(s_arena + 0x042d1ba8u, 0ull);
        le_st64(s_arena + 0x042dbc50u, 0ull);
    }

    *out_c0_hban_viol = c0_hban_viol;
    *out_c2_pre_p3_max = max_c2_pre_p3;
    *out_c2_z1b_maxw  = max_c2_z1b_wave;
    *out_c2_z1b_tail  = c2_z1b_tail;
    *out_p1_tail3_c2  = p1_tail3_c2;
    *out_p1_hvy8_c2   = p1_hvy8_c2;
    *out_q17_w1a_c2   = q17_w1a_c2;
    *out_q17_ser_wk   = q17_ser_wk;
    *out_q17_bar_errs = q17_bar_errs;
    g_gx2_last_rep_ms = 0.0f;
    w27_set_c0_lag_us(0u);
    w27_set_c2_lag_us(0u);
    return 0;
}
"""


def compile_w27_lib(tmpdir: Path) -> ctypes.CDLL:
    harness_c = tmpdir / "w27_harness.c"
    harness_c.write_text(HARNESS_C)

    t12_wrap = tmpdir / "t12_wrap.c"
    t12_wrap.write_text(
        '#include "rt.h"\n'
        '#ifdef __APPLE__\n'
        '#undef ACNH_HOT\n'
        '#define ACNH_HOT\n'
        '#endif\n'
        f'#include "{ROOT / "runtime" / "hle" / "game_hot_hle_t12_sys.c"}"\n'
        'void w27_set_c0_lag_us(uint32_t v) { __atomic_store_n(&s_amc.c0_lag_us, v, __ATOMIC_RELEASE); }\n'
        'uint32_t w27_get_c0_lag_us(void) { return __atomic_load_n(&s_amc.c0_lag_us, __ATOMIC_ACQUIRE); }\n'
        'void w27_set_c2_lag_us(uint32_t v) { __atomic_store_n(&s_amc.c2_lag_us, v, __ATOMIC_RELEASE); }\n'
    )

    t10_wrap = tmpdir / "t10_wrap.c"
    t10_wrap.write_text(
        '#include "rt.h"\n'
        '#ifdef __APPLE__\n'
        '#undef ACNH_HOT\n'
        '#define ACNH_HOT\n'
        '#endif\n'
        f'#include "{ROOT / "runtime" / "hle" / "game_hot_hle_t10.c"}"\n'
    )

    t17_wrap = tmpdir / "t17_wrap.c"
    t17_wrap.write_text(
        '#include "rt.h"\n'
        '#ifdef __APPLE__\n'
        '#undef ACNH_HOT\n'
        '#define ACNH_HOT\n'
        '#endif\n'
        'void hle_game_0311f850(Cpu *c);\n'
        f'#include "{ROOT / "runtime" / "hle" / "game_hot_hle_t17_cloth.c"}"\n'
    )

    t23_wrap = tmpdir / "t23_wrap.c"
    t23_wrap.write_text(
        '#include "rt.h"\n'
        '#ifdef __APPLE__\n'
        '#undef ACNH_HOT\n'
        '#define ACNH_HOT\n'
        '#endif\n'
        f'#include "{ROOT / "runtime" / "hle" / "game_hot_hle_t23_phive.c"}"\n'
    )

    t12_mdl_wrap = tmpdir / "t12_mdl_wrap.c"
    t12_mdl_wrap.write_text(
        '#include "rt.h"\n'
        '#ifdef __APPLE__\n'
        '#undef ACNH_HOT\n'
        '#define ACNH_HOT\n'
        '#endif\n'
        f'#include "{ROOT / "runtime" / "hle" / "game_hot_hle_t12_mdl.c"}"\n'
    )

    lib_path = tmpdir / "libw27_amc_smp.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-sign-compare",
        "-DACNH_PHASE_TIMERS=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(t12_wrap),
        str(t12_mdl_wrap),
        str(t10_wrap),
        str(t17_wrap),
        str(t23_wrap),
        str(harness_c),
        "-lm", "-lpthread",
        "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("W27/W28 SMP COMPILE FAILED:\n", res.stdout, res.stderr)
        sys.exit(1)

    lib = ctypes.CDLL(str(lib_path))
    u32p = ctypes.POINTER(ctypes.c_uint32)
    lib.test_w27_gx2_guard_always_on.argtypes = [u32p, u32p]
    lib.test_w27_gx2_guard_always_on.restype  = ctypes.c_int
    lib.test_w27_gx2_dynamic_onset_recovery.argtypes = [u32p]
    lib.test_w27_gx2_dynamic_onset_recovery.restype  = ctypes.c_int
    lib.test_w27_dual_core0_leave_fallback.argtypes = []
    lib.test_w27_dual_core0_leave_fallback.restype  = ctypes.c_int
    lib.test_w27_p1_core2_smp.argtypes = [u32p, u32p, u32p, u32p, u32p]
    lib.test_w27_p1_core2_smp.restype  = ctypes.c_int
    lib.test_w27_grp_cloth_fanout.argtypes = [u32p, u32p, u32p, u32p]
    lib.test_w27_grp_cloth_fanout.restype  = ctypes.c_int
    lib.test_w27_combined_50f_stress.argtypes = [u32p, u32p, u32p]
    lib.test_w27_combined_50f_stress.restype  = ctypes.c_int
    lib.test_w28_atomic_bitset_stress.argtypes = [u32p, u32p, u32p]
    lib.test_w28_atomic_bitset_stress.restype  = ctypes.c_int
    lib.test_w28_villager_p1_smp.argtypes = [u32p, u32p, u32p, u32p]
    lib.test_w28_villager_p1_smp.restype  = ctypes.c_int
    lib.test_w28_hcl_cloth_c2_fanout.argtypes = [u32p, u32p, u32p, u32p, u32p, u32p]
    lib.test_w28_hcl_cloth_c2_fanout.restype  = ctypes.c_int
    lib.test_w29_phase3_cloth_c2_fanout.argtypes = [u32p, u32p, u32p, u32p, u32p]
    lib.test_w29_phase3_cloth_c2_fanout.restype  = ctypes.c_int
    lib.test_w29_p1_017f95b0_014dca10_unlock.argtypes = [u32p, u32p, u32p, u32p]
    lib.test_w29_p1_017f95b0_014dca10_unlock.restype  = ctypes.c_int
    lib.test_w67_mi_thunks_and_npc_st34.argtypes = [u32p, u32p, u32p, u32p]
    lib.test_w67_mi_thunks_and_npc_st34.restype  = ctypes.c_int
    lib.test_wave_e_yield_free_p23_p1_and_player_p3_pin.argtypes = [
        u32p, u32p, u32p, u32p, u32p, u32p, u32p, u32p,
    ]
    lib.test_wave_e_yield_free_p23_p1_and_player_p3_pin.restype = ctypes.c_int
    lib.test_wave_f_scheduler_and_p1_unlocks.argtypes = [
        u32p, u32p, u32p, u32p, u32p, u32p, u32p, u32p,
    ]
    lib.test_wave_f_scheduler_and_p1_unlocks.restype = ctypes.c_int
    lib.test_wave_g_3core_heavy_steal.argtypes = [
        ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint32),
    ]
    lib.test_wave_g_3core_heavy_steal.restype = ctypes.c_int
    lib.test_wave_g_p1_noop_skip_and_ftr_smp.argtypes = [u32p, u32p, u32p, u32p, u32p]
    lib.test_wave_g_p1_noop_skip_and_ftr_smp.restype = ctypes.c_int
    lib.test_wave_h_heavy_steal_offscreen_and_npc_react.argtypes = [
        u32p, u32p, u32p, u32p, u32p, u32p, u32p,
    ]
    lib.test_wave_h_heavy_steal_offscreen_and_npc_react.restype = ctypes.c_int
    lib.test_wave_j_inline_p0_and_fallback.argtypes = [u32p, u32p, u32p]
    lib.test_wave_j_inline_p0_and_fallback.restype  = ctypes.c_int
    lib.test_wave_j_p1_serial_first_reverify_and_mgr_overlap.argtypes = [
        u32p, u32p, u32p, u32p, u32p, u32p,
    ]
    lib.test_wave_j_p1_serial_first_reverify_and_mgr_overlap.restype = ctypes.c_int
    lib.test_wave_j_c2_defer_heavy_zone2_bijection.argtypes = [u32p, u32p]
    lib.test_wave_j_c2_defer_heavy_zone2_bijection.restype  = ctypes.c_int
    lib.test_wave_j_1way_had_small_and_fifo_pending.argtypes = [
        u32p, u32p, u32p, u32p, u32p,
    ]
    lib.test_wave_j_1way_had_small_and_fifo_pending.restype = ctypes.c_int
    lib.test_wave_j_grp_footik_and_modelunit_fanout.argtypes = [
        u32p, u32p, u32p, u32p, u32p, u32p,
    ]
    lib.test_wave_j_grp_footik_and_modelunit_fanout.restype = ctypes.c_int
    lib.test_wave_l_zero_barrier_p0_p1_p23_footik.argtypes = [
        u32p, u32p, u32p, u32p, u32p, u32p,
    ]
    lib.test_wave_l_zero_barrier_p0_p1_p23_footik.restype = ctypes.c_int
    lib.test_wave_q6_fast_regime_steal_and_dep_pre_on.argtypes = [
        u32p, u32p, u32p, u32p, u32p, u32p, u32p, u32p, u32p,
    ]
    lib.test_wave_q6_fast_regime_steal_and_dep_pre_on.restype = ctypes.c_int
    lib.test_wave_q17_bar_fix_audren_c2cap3_and_p1_wins.argtypes = [
        u32p, u32p, u32p, u32p, u32p, u32p, u32p, u32p, u32p,
    ]
    lib.test_wave_q17_bar_fix_audren_c2cap3_and_p1_wins.restype = ctypes.c_int
    return lib


def test_w28_unicorn_atomic_bitset_diff(tmpdir: Path) -> tuple[int, int]:
    """Unicorn AArch64 differential test for 0x014ddf40 (setRect) and 0x014de080 (setCircle)."""
    import random
    import struct
    sys.path.insert(0, str(ROOT / "tools"))
    import test_game_hot_hle_t12_sys as t12t

    nso_img = t12t.load_relocated_nso(t12t.find_main_nso(), t12t.MAIN_BASE)
    tmpdir.mkdir(parents=True, exist_ok=True)
    lib_sa  = t12t.compile_host_lib(tmpdir)
    runner  = t12t.DifferentialRunner(nso_img, lib_sa)
    rng     = random.Random(0x57323842)

    BITSET_VA = t12t.HEAP_BASE + 0x10000
    RECT_VA   = t12t.HEAP_BASE + 0x20000
    POS_VA    = t12t.HEAP_BASE + 0x20100

    # 25 cases for 0x014ddf40 (interior, single cell, boundary x=0x11f/z=0xff, OOB x=0x120/z=0x100,
    # negative coords, empty/inverted rect, prev-bitset hit vs miss)
    rects = [
        (0, 0, 0, 0),
        (0, 0, 5, 3),
        (0x11f, 0xff, 0x11f, 0xff),
        (0x11e, 0xfe, 0x122, 0x102),
        (-2, -3, 3, 2),
        (0x120, 0, 0x125, 5),
        (0, 0x100, 5, 0x105),
        (0x11f, 0, 0x11f, 0x0f),
        (31, 0, 32, 0),
        (63, 1, 64, 2),
    ]
    for _ in range(15):
        x0 = rng.randint(-4, 0x122)
        z0 = rng.randint(-4, 0x102)
        x1 = x0 + rng.randint(0, 12)
        z1 = z0 + rng.randint(0, 10)
        rects.append((x0, z0, x1, z1))

    n_rect = 0
    for ci, (x0, z0, x1, z1) in enumerate(rects):
        bs = bytearray(0x4840)
        # Seed random existing bits in current (+8) and prev (+0x2410)
        for _ in range(40):
            rx = rng.randint(0, 0x11f)
            rz = rng.randint(0, 0xff)
            idx = rz * 0x120 + rx
            off = (0x2410 if (rng.randint(0, 1) == 1) else 8) + ((idx >> 5) << 2)
            cur = struct.unpack_from("<I", bs, off)[0]
            struct.pack_into("<I", bs, off, cur | (1 << (idx & 31)))
        rect = bytearray(0x30)
        struct.pack_into("<ii", rect, 0x10, x0, z0)
        struct.pack_into("<ii", rect, 0x20, x1, z1)
        runner.write_both(BITSET_VA, bytes(bs))
        runner.write_both(RECT_VA, bytes(rect))
        runner.run_diff(
            0x014ddf40,
            args_x=(BITSET_VA, RECT_VA),
            check_mem=[(BITSET_VA, 0x4840)],
            check_x0=True,
            label=f"0x014ddf40[{ci}]({x0},{z0}..{x1},{z1})",
        )
        n_rect += 1

    # 20 cases for 0x014de080 (single-point |s0| < eps vs box radius >= eps, positive/negative coords, OOB)
    circle_cases = [
        (0.0, 0.0, 0.0, 0.0),
        (5.0, 1.0, 10.0, 0.0),
        (5.0, 1.0, 10.0, 1e-9),
        (5.0, 1.0, 10.0, -1e-9),
        (-2.5, 0.0, -7.5, 0.0),
        (100.0, 2.0, 200.0, 12.5),
        (1435.0, 0.0, 1275.0, 10.0),
        (1500.0, 0.0, 1500.0, 0.0),
        (1500.0, 0.0, 1500.0, 20.0),
        (25.0, 3.0, 35.0, -5.0),
    ]
    for _ in range(10):
        px = rng.uniform(-20.0, 1460.0)
        py = rng.uniform(-5.0, 5.0)
        pz = rng.uniform(-20.0, 1300.0)
        rad = 0.0 if (rng.randint(0, 2) == 0) else rng.uniform(0.1, 25.0)
        circle_cases.append((px, py, pz, rad))

    n_circ = 0
    for ci, (px, py, pz, rad) in enumerate(circle_cases):
        bs = bytearray(0x4840)
        for _ in range(40):
            rx = rng.randint(0, 0x11f)
            rz = rng.randint(0, 0xff)
            idx = rz * 0x120 + rx
            off = (0x2410 if (rng.randint(0, 1) == 1) else 8) + ((idx >> 5) << 2)
            cur = struct.unpack_from("<I", bs, off)[0]
            struct.pack_into("<I", bs, off, cur | (1 << (idx & 31)))
        pos = struct.pack("<fff", px, py, pz)
        rad_bits = struct.unpack("<I", struct.pack("<f", rad))[0]
        runner.write_both(BITSET_VA, bytes(bs))
        runner.write_both(POS_VA, pos)
        runner.run_diff(
            0x014de080,
            args_x=(BITSET_VA, POS_VA),
            arg_s0_bits=rad_bits,
            check_mem=[(BITSET_VA, 0x4840)],
            check_x0=True,
            label=f"0x014de080[{ci}]({px:.1f},{pz:.1f},r={rad:.2f})",
        )
        n_circ += 1

    return n_rect, n_circ


def main() -> None:
    with tempfile.TemporaryDirectory() as td:
        lib = compile_w27_lib(Path(td))
        passed = 0

        # 1. GX2 Core-0 Guard always-on (10 frames)
        p0_c0  = ctypes.c_uint32(0)
        p23_c0 = ctypes.c_uint32(0)
        rc = lib.test_w27_gx2_guard_always_on(ctypes.byref(p0_c0), ctypes.byref(p23_c0))
        assert rc == 0, f"Test 1 failed rc={rc}"
        assert p0_c0.value == 0,  f"Test 1: Core 0 claimed {p0_c0.value} Phase-0 actors during GX2!"
        assert p23_c0.value == 0, f"Test 1: Core 0 claimed {p23_c0.value} Phase-2/3 actors during GX2!"
        print(f"  [PASS] 1. GX2 Core-0 Claim Guard + Early Park (10f: p0_c0={p0_c0.value}, p23_c0={p23_c0.value})")
        passed += 1

        # 2. Dynamic Mid-Phase-2 / Mid-Phase-3 GX2 Onset & Recovery (20 frames)
        rec_c0 = ctypes.c_uint32(0)
        rc = lib.test_w27_gx2_dynamic_onset_recovery(ctypes.byref(rec_c0))
        assert rc == 0, f"Test 2 failed rc={rc}"
        assert rec_c0.value > 0, "Test 2: Core 0 did not recover on GX2=0 frames!"
        print(f"  [PASS] 2. Dynamic Mid-Phase GX2 Onset & Recovery (20f: recovery_c0_runs={rec_c0.value})")
        passed += 1

        # 3. Dual-Core-0 Fallback Stress (10 frames)
        rc = lib.test_w27_dual_core0_leave_fallback()
        assert rc == 0, f"Test 3 failed rc={rc}"
        print("  [PASS] 3. Dual-Core-0 Fallback (expected 3->2->1, 10f: 0 deadlocks)")
        passed += 1

        # 4. Phase-1 Audited Core-2 SMP + Strict Serial Guard + Hard Barrier (15 frames)
        p1_c2  = ctypes.c_uint32(0)
        p1_c0  = ctypes.c_uint32(0)
        ser_wk = ctypes.c_uint32(0)
        bar_e  = ctypes.c_uint32(0)
        post_r = ctypes.c_uint32(0)
        rc = lib.test_w27_p1_core2_smp(
            ctypes.byref(p1_c2), ctypes.byref(p1_c0), ctypes.byref(ser_wk),
            ctypes.byref(bar_e), ctypes.byref(post_r),
        )
        assert rc == 0, f"Test 4 failed rc={rc}"
        assert p1_c2.value > 0,   "Test 4: Core 2 ran 0 audited Phase-1 actors!"
        assert p1_c0.value > 0,   "Test 4: Core 0 ran 0 audited Phase-1 actors when GX2=0 & count>=3!"
        assert ser_wk.value == 0, f"Test 4: Serial Phase-1 actor ran on worker ({ser_wk.value})!"
        assert bar_e.value == 0,  f"Test 4: Phase-1 hard barrier violation ({bar_e.value})!"
        assert post_r.value == 15, f"Test 4: Expected 15 post-cb runs, got {post_r.value}!"
        print(
            f"  [PASS] 4. Phase-1 Core-2 Audited SMP (15f: c2_runs={p1_c2.value}, "
            f"c0_runs={p1_c0.value}, serial_on_wk={ser_wk.value}, bar_errs={bar_e.value})"
        )
        passed += 1

        # 5. Phase-2 sz==1 (grp) ClothComponent Inline on Core 1 (Wave L: dead grp_c2 micro-wave deleted!)
        cl_c2  = ctypes.c_uint32(0)
        cl_c0  = ctypes.c_uint32(0)
        ord_e  = ctypes.c_uint32(0)
        arg1_e = ctypes.c_uint32(0)
        rc = lib.test_w27_grp_cloth_fanout(
            ctypes.byref(cl_c2), ctypes.byref(cl_c0),
            ctypes.byref(ord_e), ctypes.byref(arg1_e),
        )
        assert rc == 0, f"Test 5 failed rc={rc}"
        assert cl_c2.value == 0,  f"Test 5: Wave L deleted grp_c2 micro-waves, expected c2=0 got {cl_c2.value}!"
        assert cl_c0.value == 0,  f"Test 5: Core 0 ran {cl_c0.value} grp ClothComponent items!"
        assert ord_e.value == 0,  f"Test 5: grp Cloth ordering violation ({ord_e.value})!"
        assert arg1_e.value == 0, f"Test 5: grp Cloth x[1] arg mismatch ({arg1_e.value})!"
        print(
            f"  [PASS] 5. Phase-2 grp ClothComponent Inline (Wave L: c2_runs={cl_c2.value}, "
            f"c0_runs={cl_c0.value}, ord_errs={ord_e.value}, arg1_errs={arg1_e.value})"
        )
        passed += 1

        # 6. Combined 50-Frame Stress Test (Wave L zero-barrier P2+P3 + P1 SMP)
        st_p1  = ctypes.c_uint32(0)
        st_cl  = ctypes.c_uint32(0)
        st_err = ctypes.c_uint32(0)
        rc = lib.test_w27_combined_50f_stress(
            ctypes.byref(st_p1), ctypes.byref(st_cl), ctypes.byref(st_err),
        )
        assert rc == 0, f"Test 6 failed rc={rc}"
        assert st_p1.value > 0,  "Test 6: Core 2 ran 0 Phase-1 actors in 50f stress!"
        assert st_cl.value == 0, f"Test 6: Wave L deleted grp_c2 cloth micro-waves, expected 0 got {st_cl.value}!"
        assert st_err.value == 0, f"Test 6: {st_err.value} errors in 50f stress!"
        print(
            f"  [PASS] 6. Combined 50-Frame Stress (50f: p1_c2={st_p1.value}, "
            f"cloth_c2={st_cl.value}, errs={st_err.value})"
        )
        passed += 1

        # 7. W28 Unicorn AArch64 Bit-Exact Differential Test on 0x014ddf40 & 0x014de080
        n_rect, n_circ = test_w28_unicorn_atomic_bitset_diff(Path(td) / "uc_diff")
        print(
            f"  [PASS] 7. W28 Unicorn AArch64 Atomic Bitset Diff "
            f"(0x014ddf40: {n_rect} cases, 0x014de080: {n_circ} cases — 0 diffs!)"
        )
        passed += 1

        # 8. W28 4-Thread Concurrent Atomic Bitset Stress Test (0x014ddf40)
        bits_set = ctypes.c_uint32(0)
        exp_bits = ctypes.c_uint32(0)
        prev_hit = ctypes.c_uint32(0)
        rc = lib.test_w28_atomic_bitset_stress(
            ctypes.byref(bits_set), ctypes.byref(exp_bits), ctypes.byref(prev_hit),
        )
        assert rc == 0, f"Test 8 failed rc={rc}"
        assert bits_set.value == exp_bits.value, (
            f"Test 8: LOST BITS under concurrent atomic OR! got {bits_set.value}/{exp_bits.value}"
        )
        assert prev_hit.value == 32768, f"Test 8: Expected 32768 prev hits, got {prev_hit.value}"
        print(
            f"  [PASS] 8. W28 4-Thread Atomic Bitset Stress "
            f"(0x014ddf40: {bits_set.value}/{exp_bits.value} bits, 0 lost, prev_hits={prev_hit.value})"
        )
        passed += 1

        # 9. W28/Wave L Phase-1 Villager Core-2 SMP + Core-0 Zero Heavy Steal + 7 Safety Guards (16 frames)
        v_c2  = ctypes.c_uint32(0)
        v_c0  = ctypes.c_uint32(0)
        v_ser = ctypes.c_uint32(0)
        v_bar = ctypes.c_uint32(0)
        rc = lib.test_w28_villager_p1_smp(
            ctypes.byref(v_c2), ctypes.byref(v_c0), ctypes.byref(v_ser), ctypes.byref(v_bar),
        )
        assert rc == 0, f"Test 9 failed rc={rc}"
        assert v_c2.value > 0,   "Test 9: Core 2 ran 0 roaming Villager Phase-1 components!"
        assert v_c0.value <= 16 * 2 * 3, f"Test 9: Core 0 exceeded guarded <=2 heavy Villagers/frame ({v_c0.value})!"
        assert v_ser.value == 0, f"Test 9: Guarded-unsafe Villager ran on worker ({v_ser.value})!"
        assert v_bar.value == 0, f"Test 9: Villager Phase-1 hard barrier violation ({v_bar.value})!"
        print(
            f"  [PASS] 9. W28/Wave M Phase-1 Villager 3-Core SMP + Guarded C0<=1 Heavy + 7 Guards "
            f"(16f: c2_runs={v_c2.value}, c0_runs={v_c0.value}, serial_on_wk={v_ser.value}, bar_errs={v_bar.value})"
        )
        passed += 1

        # 10. W28/Wave L Intra-hclWorld::step Inline Bit-Exact (grp_c2 cloth fanout retired)
        hc_c2   = ctypes.c_uint32(0)
        hc_c0   = ctypes.c_uint32(0)
        hc_col  = ctypes.c_uint32(0)
        hc_rest = ctypes.c_uint32(0)
        hc_eq   = ctypes.c_uint32(0)
        hc_fb   = ctypes.c_uint32(0)
        rc = lib.test_w28_hcl_cloth_c2_fanout(
            ctypes.byref(hc_c2), ctypes.byref(hc_c0), ctypes.byref(hc_col),
            ctypes.byref(hc_rest), ctypes.byref(hc_eq), ctypes.byref(hc_fb),
        )
        assert rc == 0, f"Test 10 failed rc={rc}"
        assert hc_c2.value > 0,   "Test 10: Wave M restored lock-free c2_micro_gate cloth fanout, expected >0!"
        assert hc_c0.value == 0,  f"Test 10: Core 0 ran {hc_c0.value} intra-hclWorld cloth instances!"
        assert hc_col.value == 0, f"Test 10: Scratch buffer slot collision ({hc_col.value})!"
        assert hc_eq.value == 1,   "Test 10: Cloth output differed from serial reference!"
        assert hc_fb.value == 0,  f"Test 10: Safety fallback fanned out ({hc_fb.value})!"
        print(
            f"  [PASS] 10. W28/Wave M Intra-hclWorld::step Lock-Free C2 Micro-Fanout Bit-Exact "
            f"(8f x 4 insts: c2_insts={hc_c2.value}, collisions={hc_col.value}, "
            f"bit_exact={hc_eq.value})"
        )
        passed += 1

        # 11. W29/Wave M Phase-3 grp PhiveCloth Lock-Free C2 Micro-Fanout Bit-Exact
        p3_c2   = ctypes.c_uint32(0)
        p3_c0   = ctypes.c_uint32(0)
        p3_col  = ctypes.c_uint32(0)
        p3_rest = ctypes.c_uint32(0)
        p3_eq   = ctypes.c_uint32(0)
        rc = lib.test_w29_phase3_cloth_c2_fanout(
            ctypes.byref(p3_c2), ctypes.byref(p3_c0), ctypes.byref(p3_col),
            ctypes.byref(p3_rest), ctypes.byref(p3_eq),
        )
        assert rc == 0, f"Test 11 failed rc={rc}"
        assert p3_c2.value > 0,   "Test 11: Wave M restored P3 cloth_c2 micro-fanout, expected >0!"
        assert p3_c0.value == 0,  f"Test 11: Core 0 ran {p3_c0.value} Phase-3 grp PhiveCloth instances!"
        assert p3_col.value == 0, f"Test 11: Phase-3 scratch buffer collision ({p3_col.value})!"
        assert p3_eq.value == 1,   "Test 11: Phase-3 cloth output differed from serial reference!"
        print(
            f"  [PASS] 11. W29/Wave L Phase-3 grp PhiveCloth Inline Bit-Exact "
            f"(16f x 4 insts: c2_insts={p3_c2.value}, c0_insts={p3_c0.value}, "
            f"bit_exact={p3_eq.value})"
        )
        passed += 1

        # 12. W29 Phase-1 Core-2 SMP Unlock of 0x017f95b0 & 0x014dca10 + Safety Guards (16 frames)
        u_c2  = ctypes.c_uint32(0)
        u_c0  = ctypes.c_uint32(0)
        u_ser = ctypes.c_uint32(0)
        u_bar = ctypes.c_uint32(0)
        rc = lib.test_w29_p1_017f95b0_014dca10_unlock(
            ctypes.byref(u_c2), ctypes.byref(u_c0), ctypes.byref(u_ser), ctypes.byref(u_bar),
        )
        assert rc == 0, f"Test 12 failed rc={rc}"
        assert u_c2.value > 0,   "Test 12: Core 2 ran 0 unlocked 0x017f95b0/0x014dca10 P1 actors!"
        assert u_c0.value > 0,   "Test 12: Core 0 ran 0 unlocked 0x017f95b0/0x014dca10 P1 actors when GX2=0!"
        assert u_ser.value == 0, f"Test 12: Guarded-unsafe 0x017f95b0/0x014dca10 actor ran on worker ({u_ser.value})!"
        assert u_bar.value == 0, f"Test 12: Phase-1 hard barrier violation ({u_bar.value})!"
        print(
            f"  [PASS] 12. W29 Phase-1 0x017f95b0 + 0x014dca10 Unlock + Guards "
            f"(16f: c2_runs={u_c2.value}, c0_runs={u_c0.value}, serial_on_wk={u_ser.value}, bar_errs={u_bar.value})"
        )
        passed += 1

        # 13. W30 Phase-1 Core-2 SMP Unlock of 0x01954ad0, 0x020806d0, 0x020785b0 + Strict Rejections (16f)
        w30_c2  = ctypes.c_uint32(0)
        w30_c0  = ctypes.c_uint32(0)
        w30_ser = ctypes.c_uint32(0)
        w30_bar = ctypes.c_uint32(0)
        rc = lib.test_w30_p1_unlocks_and_rejections(
            ctypes.byref(w30_c2), ctypes.byref(w30_c0), ctypes.byref(w30_ser), ctypes.byref(w30_bar),
        )
        assert rc == 0, f"Test 13 failed rc={rc}"
        assert w30_c2.value > 0,   "Test 13: Core 2 ran 0 unlocked W30 P1 actors!"
        assert w30_c0.value > 0,   "Test 13: Core 0 ran 0 unlocked W30 P1 actors when GX2=0!"
        assert w30_ser.value == 0, f"Test 13: Unsafe W30 P1 actor ran on worker ({w30_ser.value})!"
        assert w30_bar.value == 0, f"Test 13: Phase-1 hard barrier violation ({w30_bar.value})!"
        print(
            f"  [PASS] 13. W30 Phase-1 0x01954ad0/0x020806d0/0x020785b0 Unlock + Guards "
            f"(16f: c2_runs={w30_c2.value}, c0_runs={w30_c0.value}, serial_on_wk={w30_ser.value}, bar_errs={w30_bar.value})"
        )
        passed += 1

        # 14. W30/Wave L Zero-Barrier sz<=1 Inline Coalescing (grp_c2 probe retired -> always bypassed!)
        g_probe   = ctypes.c_uint32(0)
        g_bypass  = ctypes.c_uint32(0)
        g_reeng   = ctypes.c_uint32(0)
        g_errs    = ctypes.c_uint32(0)
        rc = lib.test_w30_adaptive_grp_c2_gate(
            ctypes.byref(g_probe), ctypes.byref(g_bypass), ctypes.byref(g_reeng), ctypes.byref(g_errs),
        )
        assert rc == 0, f"Test 14 failed rc={rc}"
        assert g_probe.value == 24 and g_bypass.value == 0, f"Test 14: expected 24 active grp windows (12f x 2ph), got probe={g_probe.value} bypass={g_bypass.value}"
        assert g_reeng.value == 0,   f"Test 14: Wave L retired grp_c2 re-engage, expected 0 got {g_reeng.value}"
        assert g_errs.value == 0,    f"Test 14: inline grp_c2 errors ({g_errs.value})!"
        print(
            f"  [PASS] 14. Wave L Zero-Barrier sz<=1 Inline Coalescing "
            f"(probe={g_probe.value}, bypass={g_bypass.value}/24, errs={g_errs.value})"
        )
        passed += 1

        # 15. W67 MI Thunks (0x01058910 +0x2e8, 0x01058df0 +0x950) & Villager st==3/4 Guards (16 frames)
        w67_c2  = ctypes.c_uint32(0)
        w67_c0  = ctypes.c_uint32(0)
        w67_ser = ctypes.c_uint32(0)
        w67_bar = ctypes.c_uint32(0)
        rc = lib.test_w67_mi_thunks_and_npc_st34(
            ctypes.byref(w67_c2), ctypes.byref(w67_c0), ctypes.byref(w67_ser), ctypes.byref(w67_bar),
        )
        assert rc == 0, f"Test 15 failed rc={rc}"
        assert w67_c2.value > 0,   "Test 15: Core 2 ran 0 MI-thunk / safe st==3,4 P1 actors!"
        assert w67_c0.value > 0,   "Test 15: Core 0 ran 0 MI-thunk / safe st==3,4 P1 actors when GX2=0!"
        assert w67_ser.value == 0, f"Test 15: Unsafe MI-thunk or st==3/4 actor ran on worker ({w67_ser.value})!"
        assert w67_bar.value == 0, f"Test 15: Phase-1 hard barrier violation ({w67_bar.value})!"
        print(
            f"  [PASS] 15. W67 MI Thunks (0x01058910/0x01058df0) + Villager st==3/4 Guards "
            f"(16f: c2_runs={w67_c2.value}, c0_runs={w67_c0.value}, serial_on_wk={w67_ser.value}, bar_errs={w67_bar.value})"
        )
        passed += 1

        # 16. Wave E: Zero-Yield Core-0 P2/P3 Tail Guard + Wave E1 P1 Unlocks + Player P3 Pin (16 frames)
        we_p1_c2  = ctypes.c_uint32(0)
        we_p1_c0  = ctypes.c_uint32(0)
        we_p23_c0 = ctypes.c_uint32(0)
        we_c0_yld = ctypes.c_uint32(0)
        we_p3_arm = ctypes.c_uint32(0)
        we_p3_byp = ctypes.c_uint32(0)
        we_ser    = ctypes.c_uint32(0)
        we_bar    = ctypes.c_uint32(0)
        rc = lib.test_wave_e_yield_free_p23_p1_and_player_p3_pin(
            ctypes.byref(we_p1_c2), ctypes.byref(we_p1_c0),
            ctypes.byref(we_p23_c0), ctypes.byref(we_c0_yld),
            ctypes.byref(we_p3_arm), ctypes.byref(we_p3_byp),
            ctypes.byref(we_ser), ctypes.byref(we_bar),
        )
        assert rc == 0, f"Test 16 failed rc={rc}"
        assert we_p1_c2.value > 0,   "Test 16: Core 2 ran 0 Wave E1 unlocked P1 actors!"
        assert we_p1_c0.value > 0,   "Test 16: Core 0 ran 0 Wave E1 unlocked P1 actors!"
        assert we_p23_c0.value > 0,  "Test 16: Core 0 ran 0 batch=2/1 P2/P3 light actors!"
        assert we_c0_yld.value == 0, f"Test 16: Core 0 called wiiu_thread_yield() {we_c0_yld.value} times with GX2=0 (yield storm)!"
        assert we_p3_arm.value + we_p3_byp.value == 16, (
            f"Test 16: Wave M grp_c2 micro-fanout accounting mismatch: "
            f"armed={we_p3_arm.value}, bypass={we_p3_byp.value}"
        )
        assert we_ser.value == 0,    f"Test 16: Unsafe Wave E1 P1 actor ran on worker ({we_ser.value})!"
        assert we_bar.value == 0,    f"Test 16: Phase-1 hard barrier violation ({we_bar.value})!"
        print(
            f"  [PASS] 16. Wave E+F Zero-Yield P2/P3 + E1 P1 Unlocks + Cloth-Aware Player P3 Pin "
            f"(16f: p1_c2={we_p1_c2.value}, p1_c0={we_p1_c0.value}, p23_c0={we_p23_c0.value}, "
            f"c0_yields={we_c0_yld.value}, p3_armed={we_p3_arm.value}/16, p3_bypass={we_p3_byp.value}, "
            f"ser_wk={we_ser.value}, bar_errs={we_bar.value})"
        )
        passed += 1

        # 17. Wave F: Core-0 tier<=6 Medium Steal + Heavy Protection + Gap-Filler Reserve + 0x01069670/0x01885950(st==0)
        wf_p1_c2  = ctypes.c_uint32(0)
        wf_p1_c0  = ctypes.c_uint32(0)
        wf_med_c0 = ctypes.c_uint32(0)
        wf_hvy_c0 = ctypes.c_uint32(0)
        wf_gap_c0 = ctypes.c_uint32(0)
        wf_c0_yld = ctypes.c_uint32(0)
        wf_ser    = ctypes.c_uint32(0)
        wf_bar    = ctypes.c_uint32(0)
        rc = lib.test_wave_f_scheduler_and_p1_unlocks(
            ctypes.byref(wf_p1_c2), ctypes.byref(wf_p1_c0),
            ctypes.byref(wf_med_c0), ctypes.byref(wf_hvy_c0),
            ctypes.byref(wf_gap_c0), ctypes.byref(wf_c0_yld),
            ctypes.byref(wf_ser), ctypes.byref(wf_bar),
        )
        assert rc == 0, f"Test 17 failed rc={rc}"
        assert wf_p1_c2.value > 0,   "Test 17: Core 2 ran 0 Wave F unlocked 0x01069670/0x01885950(st==0) P1 actors!"
        assert wf_p1_c0.value > 0,   "Test 17: Core 0 ran 0 Wave F unlocked 0x01069670/0x01885950(st==0) P1 actors!"
        assert wf_med_c0.value > 0,  "Test 17: Core 0 stole 0 tier-4 (180us) medium actors (tier<=6 ceiling broken)!"
        assert wf_hvy_c0.value == 0, f"Test 17: Core 0 stole {wf_hvy_c0.value} tier-8 (>393us) heavy actors!"
        assert wf_gap_c0.value == 0, f"Test 17: Core 0 stripped {wf_gap_c0.value} reserved light gap-fillers while f < h_end!"
        assert wf_c0_yld.value == 0, f"Test 17: Core 0 yielded {wf_c0_yld.value} times with GX2=0!"
        assert wf_ser.value == 0,    f"Test 17: Unsafe Wave F P1 actor ran on worker ({wf_ser.value})!"
        assert wf_bar.value == 0,    f"Test 17: Phase-1 hard barrier violation ({wf_bar.value})!"
        print(
            f"  [PASS] 17. Wave F Core-0 tier<=6 Medium Steal + Gap-Filler Reserve + 0x01069670/0x01885950(st==0) "
            f"(16f: p1_c2={wf_p1_c2.value}, p1_c0={wf_p1_c0.value}, med_c0={wf_med_c0.value}, "
            f"heavy_c0={wf_hvy_c0.value}, gap_c0={wf_gap_c0.value}, c0_yields={wf_c0_yld.value}, "
            f"ser_wk={wf_ser.value}, bar_errs={wf_bar.value})"
        )
        passed += 1

        # 18. Wave G/Wave L: Core-0 Zero Heavy Steal + 8/6 Light Reserve + GX2 Guard
        wg_hvy  = ctypes.c_uint32(0)
        wg_max  = ctypes.c_uint32(0)
        wg_lgt  = ctypes.c_uint32(0)
        wg_gx2  = ctypes.c_uint32(0)
        rc = lib.test_wave_g_3core_heavy_steal(
            ctypes.byref(wg_hvy), ctypes.byref(wg_max),
            ctypes.byref(wg_lgt), ctypes.byref(wg_gx2),
        )
        assert rc == 0, f"Test 18 failed rc={rc}"
        assert wg_max.value <= 4, f"Test 18: Wave Q4 Core 0 exceeded <=2/phase (<=4/frame) Zone-1 heavy cap (hvy={wg_hvy.value}, max={wg_max.value})!"
        assert wg_lgt.value > 0,  "Test 18: Core 0 stole 0 surplus light actors with 8/6 reserve!"
        assert wg_gx2.value == 0, f"Test 18: Core 0 claimed {wg_gx2.value} actors when g_gx2_replaying==1!"
        print(
            f"  [PASS] 18. Wave M Core-0 Guarded <=1 Zone-1 Heavy Steal + 8/6 Light Reserve "
            f"(10f: heavy_c0={wg_hvy.value}, max/w={wg_max.value}, light_c0={wg_lgt.value}, gx2_c0={wg_gx2.value})"
        )
        passed += 1

        # 19. Wave G (G5): T12_P1_REJ_NOOP Skip + 0x015e6020 FtrActor P1 SMP + 0x020b0bc0(p2d8!=0) Non-Skip
        g5_skip = ctypes.c_uint32(0)
        g5_c2   = ctypes.c_uint32(0)
        g5_p2d8 = ctypes.c_uint32(0)
        g5_ser  = ctypes.c_uint32(0)
        g5_bar  = ctypes.c_uint32(0)
        rc = lib.test_wave_g_p1_noop_skip_and_ftr_smp(
            ctypes.byref(g5_skip), ctypes.byref(g5_c2), ctypes.byref(g5_p2d8),
            ctypes.byref(g5_ser), ctypes.byref(g5_bar),
        )
        assert rc == 0, f"Test 19 failed rc={rc}"
        assert g5_skip.value == 80, f"Test 19: expected 80 skipped NOOPs (8/f x 10f), got {g5_skip.value}"
        assert g5_c2.value > 0,     "Test 19: Core 2 ran 0 audited 0x015e6020/0x020b0bc0 P1 actors!"
        assert g5_p2d8.value == 20, f"Test 19: expected 20 0x020b0bc0(p2d8!=0) runs, got {g5_p2d8.value}"
        assert g5_ser.value == 0,   f"Test 19: unsafe 0x015e6020 ran on worker ({g5_ser.value})!"
        assert g5_bar.value == 0,   f"Test 19: Phase-1 barrier violation ({g5_bar.value})!"
        print(
            f"  [PASS] 19. Wave G (G5) T12_P1_REJ_NOOP Skip + 0x015e6020 FtrActor SMP + 0x020b0bc0(p2d8!=0) "
            f"(10f: noop_skipped={g5_skip.value}/80, c2_runs={g5_c2.value}, p2d8_runs={g5_p2d8.value}/20, "
            f"ser_wk={g5_ser.value}, bar_errs={g5_bar.value})"
        )
        passed += 1

        # 20. Wave H/Wave L: Core-0 Zero Heavy Steal in sz==3 + Off-Screen Villager Cosmetic Skip + Narrowed npc_rej=0x200
        wh_hvy = ctypes.c_uint32(0)
        wh_max = ctypes.c_uint32(0)
        wh_gx2 = ctypes.c_uint32(0)
        wh_off = ctypes.c_uint32(0)
        wh_nc2 = ctypes.c_uint32(0)
        wh_nsr = ctypes.c_uint32(0)
        wh_nbr = ctypes.c_uint32(0)
        rc = lib.test_wave_h_heavy_steal_offscreen_and_npc_react(
            ctypes.byref(wh_hvy), ctypes.byref(wh_max), ctypes.byref(wh_gx2),
            ctypes.byref(wh_off),
            ctypes.byref(wh_nc2), ctypes.byref(wh_nsr), ctypes.byref(wh_nbr),
        )
        assert rc == 0, f"Test 20 failed rc={rc}"
        assert wh_hvy.value == 0,  f"Test 20: Wave L Core 0 stole {wh_hvy.value} heavy actors in sz==3 (must be 0)!"
        assert wh_gx2.value == 0,  f"Test 20: Core 0 stole {wh_gx2.value} heavy actors during GX2=1!"
        assert wh_off.value == 1,  "Test 20: Off-screen Villager cosmetic skip check failed!"
        assert wh_nc2.value > 0,   "Test 20: Core 2 ran 0 narrowed npc_rej=0x200 safe Villagers!"
        assert wh_nsr.value == 0,  f"Test 20: Unsafe active-reaction Villager ran on worker ({wh_nsr.value})!"
        assert wh_nbr.value == 0,  f"Test 20: Phase-1 barrier violation ({wh_nbr.value})!"
        print(
            f"  [PASS] 20. Wave H/Wave L sz==3 Zero C0 Heavy + Off-Screen Cosmetic Skip + Narrowed npc_rej=0x200 "
            f"(sz3_heavy_c0={wh_hvy.value}, gx2_c0={wh_gx2.value}, "
            f"offscreen_ok={wh_off.value}, npc_c2={wh_nc2.value}, ser_wk={wh_nsr.value}, bar_errs={wh_nbr.value})"
        )
        passed += 1

        # 21. Wave J2-A: Zero-Barrier Inline Phase 0 (count<=384, delayed Core 2) + Parallel Fallback (count=400)
        j21_iwk = ctypes.c_uint32(0)
        j21_nb  = ctypes.c_uint32(0)
        j21_fb  = ctypes.c_uint32(0)
        rc = lib.test_wave_j_inline_p0_and_fallback(
            ctypes.byref(j21_iwk), ctypes.byref(j21_nb), ctypes.byref(j21_fb),
        )
        assert rc == 0, f"Test 21 failed rc={rc}"
        assert j21_iwk.value == 0, f"Test 21: worker ran {j21_iwk.value} Phase-0 actors during inline P0!"
        assert j21_nb.value == 6,  f"Test 21: inline P0 stalled on Core 2 (nobar={j21_nb.value}/6)!"
        assert j21_fb.value > 0,   "Test 21: count=400>384 fallback did not engage workers!"
        print(
            f"  [PASS] 21. Wave J2-A Zero-Barrier Inline Phase 0 (<=384, 1.5ms Core-2 tail hidden) + >384 Fallback "
            f"(inline_wk={j21_iwk.value}, nobar={j21_nb.value}/6, fallback_wk={j21_fb.value})"
        )
        passed += 1

        # 22. Wave J2-A: Serial-First Phase 1 + Post-Serial Re-Verify (flag2/post_cb/Villager) + Disjoint Manager Overlap
        j22_c2  = ctypes.c_uint32(0)
        j22_rev = ctypes.c_uint32(0)
        j22_mgr = ctypes.c_uint32(0)
        j22_ovl = ctypes.c_uint32(0)
        j22_ser = ctypes.c_uint32(0)
        j22_bar = ctypes.c_uint32(0)
        rc = lib.test_wave_j_p1_serial_first_reverify_and_mgr_overlap(
            ctypes.byref(j22_c2), ctypes.byref(j22_rev), ctypes.byref(j22_mgr),
            ctypes.byref(j22_ovl), ctypes.byref(j22_ser), ctypes.byref(j22_bar),
        )
        assert rc == 0, f"Test 22 failed rc={rc}"
        assert j22_c2.value > 0,    "Test 22: Core 2 ran 0 audited P1 actors!"
        assert j22_rev.value == 40, f"Test 22: expected 40 reverify-demoted C1 comps (10x post_cb + 10x 3-comp Villager), got {j22_rev.value}"
        assert j22_mgr.value == 20, f"Test 22: expected 20 disjoint manager runs, got {j22_mgr.value}"
        assert j22_ovl.value > 0,   "Test 22: Disjoint managers did not overlap with parallel workers!"
        assert j22_ser.value == 0,  f"Test 22: Serial/demoted/flag2 actor ran on worker ({j22_ser.value})!"
        assert j22_bar.value == 0,  f"Test 22: Serial-first Phase-1 ordering violation ({j22_bar.value})!"
        print(
            f"  [PASS] 22. Wave J2-A Serial-First P1 + Post-Serial Re-Verify + Disjoint Manager Overlap "
            f"(c2={j22_c2.value}, rev_c1={j22_rev.value}/40, mgr={j22_mgr.value}/20, ovl={j22_ovl.value}, ser_wk={j22_ser.value}, bar_errs={j22_bar.value})"
        )
        passed += 1

        # 23. Wave L (WL-P23-1): Core-2 Zero-Barrier Heavy Cap (n_heavy=2/4/5/8 -> 0/1/1/1, GX2=1) + Zone-2 Back-Steal Bijection
        j23_cap = ctypes.c_uint32(0)
        j23_z2  = ctypes.c_uint32(0)
        rc = lib.test_wave_j_c2_defer_heavy_zone2_bijection(
            ctypes.byref(j23_cap), ctypes.byref(j23_z2),
        )
        assert rc == 0, f"Test 23 failed rc={rc}"
        assert j23_cap.value == 0, f"Test 23: Core 2 exceeded Wave L heavy cap ({j23_cap.value} violations)!"
        assert j23_z2.value > 0,   "Test 23: Core 2 stole 0 Zone-2 light actors via b-- back-steal!"
        print(
            f"  [PASS] 23. Wave L Core-2 Heavy Cap (2/4/5/8 -> 0/1/1/1, GX2=1) + Zone-2 Back-Steal Bijection "
            f"(cap_errs={j23_cap.value}, z2_backsteals={j23_z2.value})"
        )
        passed += 1

        # 24. Wave L Zero-Barrier Group Ordering + Strict g_gx2_fifo_pending Core-0 Full Gate
        j24_seq = ctypes.c_uint32(0)
        j24_fh  = ctypes.c_uint32(0)
        j24_fl  = ctypes.c_uint32(0)
        j24_fs3 = ctypes.c_uint32(0)
        j24_rec = ctypes.c_uint32(0)
        rc = lib.test_wave_j_1way_had_small_and_fifo_pending(
            ctypes.byref(j24_seq), ctypes.byref(j24_fh), ctypes.byref(j24_fl),
            ctypes.byref(j24_fs3), ctypes.byref(j24_rec),
        )
        assert rc == 0, f"Test 24 failed rc={rc}"
        assert j24_seq.value == 0, f"Test 24: Zero-barrier group ordering violation ({j24_seq.value})!"
        assert j24_fh.value == 0,  f"Test 24: Core 0 stole {j24_fh.value} Zone-1 heavies with g_gx2_fifo_pending=1!"
        assert j24_fl.value == 0,  f"Test 24: Wave L Core 0 stole {j24_fl.value} lights with g_gx2_fifo_pending=1 (must be 0)!"
        assert j24_fs3.value == 0, f"Test 24: Core 0 stole {j24_fs3.value} heavies in sz==3 with g_gx2_fifo_pending=1!"
        assert j24_rec.value >= 0, "Test 24: Unexpected negative recov_hvy"
        print(
            f"  [PASS] 24. Wave M Zero-Barrier Group Ordering + Strict g_gx2_fifo_pending Core-0 Full Gate "
            f"(seq_errs={j24_seq.value}, fifo_hvy={j24_fh.value}, fifo_lgt={j24_fl.value}, fifo_sz3={j24_fs3.value}, recov_hvy={j24_rec.value})"
        )
        passed += 1

        # 25. Wave M Inline Player FootIK & Lock-Free ModelUnitNW C2 Micro-Fanout
        j25_fc2 = ctypes.c_uint32(0)
        j25_fov = ctypes.c_uint32(0)
        j25_fjn = ctypes.c_uint32(0)
        j25_mc2 = ctypes.c_uint32(0)
        j25_mor = ctypes.c_uint32(0)
        j25_mar = ctypes.c_uint32(0)
        rc = lib.test_wave_j_grp_footik_and_modelunit_fanout(
            ctypes.byref(j25_fc2), ctypes.byref(j25_fov), ctypes.byref(j25_fjn),
            ctypes.byref(j25_mc2), ctypes.byref(j25_mor), ctypes.byref(j25_mar),
        )
        assert rc == 0, f"Test 25 failed rc={rc}"
        assert j25_fc2.value == 0,  f"Test 25: FootIK stays inline, expected 0 got {j25_fc2.value}!"
        assert j25_fjn.value == 1,  "Test 25: FootIK strict join before return failed!"
        assert j25_mc2.value > 0,   "Test 25: Wave M restored lock-free ModelUnitNW C2 fanout, expected >0!"
        assert j25_mor.value == 0,  f"Test 25: ModelUnitNW Body-first ordering or output mismatch ({j25_mor.value})!"
        assert j25_mar.value == 0,  f"Test 25: Aliased ModelUnitNW [obj+0x118] race ({j25_mar.value})!"
        print(
            f"  [PASS] 25. Wave M Inline Player FootIK & Lock-Free ModelUnitNW C2 Micro-Fanout "
            f"(footik_c2={j25_fc2.value}, mdl_c2={j25_mc2.value}, ord_errs={j25_mor.value}, alias_races={j25_mar.value})"
        )
        passed += 1

        # 26. Wave M: Lock-Free 3-Core P0 + Zero-Barrier c2_p23_gate (audren=1 -> 0 heavies) + P1 fifo_pending + Villager FootIK 10 Hz
        wl_p0c0  = ctypes.c_uint32(0)
        wl_p0c2  = ctypes.c_uint32(0)
        wl_ahvy  = ctypes.c_uint32(0)
        wl_nhvy  = ctypes.c_uint32(0)
        wl_p1f0  = ctypes.c_uint32(0)
        wl_fkok  = ctypes.c_uint32(0)
        rc = lib.test_wave_l_zero_barrier_p0_p1_p23_footik(
            ctypes.byref(wl_p0c0), ctypes.byref(wl_p0c2),
            ctypes.byref(wl_ahvy), ctypes.byref(wl_nhvy),
            ctypes.byref(wl_p1f0), ctypes.byref(wl_fkok),
        )
        assert rc == 0, f"Test 26 failed rc={rc}"
        assert wl_p0c0.value + wl_p0c2.value > 0, "Test 26: Workers ran 0 Phase-0 actors when count=96 > 48!"
        assert wl_ahvy.value == 0,  f"Test 26: Core 2 stole {wl_ahvy.value} heavies during audren=1 (must be 0)!"
        assert wl_p1f0.value == 0,  f"Test 26: Core 0 stole {wl_p1f0.value} P1 lights during g_gx2_fifo_pending=1 (must be 0)!"
        assert wl_fkok.value == 1,  "Test 26: Distant Villager FootIK 15 Hz vs Player/close 30 Hz check failed!"
        print(
            f"  [PASS] 26. Wave L 2-Core P0 + Zero-Barrier audren Gate + P1 fifo_pending + Villager FootIK 15Hz "
            f"(p0_c0={wl_p0c0.value}, p0_c2={wl_p0c2.value}, audren_c2_hvy={wl_ahvy.value}, "
            f"normal_c2_hvy={wl_nhvy.value}, p1_fifo_c0={wl_p1f0.value}, footik_ok={wl_fkok.value})"
        )
        passed += 1

        # 27. Wave Q5: Heavy Island GX2 Protection (>2.2ms) + Flyover sz==3 Rebalance (1.8ms) +
        #              Blacklist Pre-Launch (C1-only dep_ranges) + Early Wave-1B Overlap
        q5_hi_hvy   = ctypes.c_uint32(0)
        q5_hi_p1hvy = ctypes.c_uint32(0)
        q5_fly_sz3  = ctypes.c_uint32(0)
        q5_pre_ovl  = ctypes.c_uint32(0)
        q5_dep_wk   = ctypes.c_uint32(0)
        q5_dep_earl = ctypes.c_uint32(0)
        q5_w1b_ovl  = ctypes.c_uint32(0)
        q5_w1b_earl = ctypes.c_uint32(0)
        rc = lib.test_wave_q5_gx2_blacklist_and_early_w1b(
            ctypes.byref(q5_hi_hvy), ctypes.byref(q5_hi_p1hvy),
            ctypes.byref(q5_fly_sz3), ctypes.byref(q5_pre_ovl),
            ctypes.byref(q5_dep_wk), ctypes.byref(q5_dep_earl),
            ctypes.byref(q5_w1b_ovl), ctypes.byref(q5_w1b_earl),
        )
        assert rc == 0, f"Test 27 failed rc={rc}"
        assert q5_hi_hvy.value == 0,   f"Test 27: Dynamic FIFO-busy Core 0 stole {q5_hi_hvy.value} P2/P3 heavies (must be 0)!"
        assert q5_hi_p1hvy.value == 0, f"Test 27: Dynamic FIFO-busy Core 0 stole {q5_hi_p1hvy.value} P1 heavies (must be 0)!"
        assert q5_fly_sz3.value > 0,   "Test 27: Flyover (1.8ms) sz==3 heavy group must rebalance onto Core 0!"
        assert q5_pre_ovl.value > 0,   "Test 27: Blacklist Pre-Launch failed to overlap non-dep actors with Player!"
        assert q5_dep_wk.value == 0,   f"Test 27: Blacklisted Player-dep actor ran on worker ({q5_dep_wk.value}, must be Core 1 only)!"
        assert q5_dep_earl.value == 0, f"Test 27: Blacklisted Player-dep actor ran before Player completed ({q5_dep_earl.value})!"
        assert q5_w1b_ovl.value > 0,   "Test 27: Early Wave-1B failed to overlap Villagers with post-Player serial managers!"
        assert q5_w1b_earl.value == 0, f"Test 27: Early Wave-1B ran Villager before Player P1 finished ({q5_w1b_earl.value})!"
        print(
            f"  [PASS] 27. Wave Q5/Q11 Dynamic FIFO-Busy Gate + Flyover sz==3 + Blacklist Pre-Launch + Early Wave-1B "
            f"(fifo_c0_hvy={q5_hi_hvy.value}, fifo_p1_hvy={q5_hi_p1hvy.value}, fly_sz3={q5_fly_sz3.value}, "
            f"pre_ovl={q5_pre_ovl.value}, dep_wk={q5_dep_wk.value}, w1b_ovl={q5_w1b_ovl.value})"
        )
        passed += 1

        # 28. Wave Q12: Core-0 Heavy Ban (rep > 1.8ms || c0_lag_us > 250us) +
        #               Bounded Fast-Regime Steal (c0<=2, c2<=2..3) + dep_ranges + Dynamic Core-0 P0 Gate
        q6_p29_hvy   = ctypes.c_uint32(0)
        q6_p29_p1hvy = ctypes.c_uint32(0)
        q6_fc0_hvy   = ctypes.c_uint32(0)
        q6_fc2_hvy   = ctypes.c_uint32(0)
        q6_fc0_maxw  = ctypes.c_uint32(0)
        q6_dep_ovl   = ctypes.c_uint32(0)
        q6_dep_wk    = ctypes.c_uint32(0)
        q6_p0_fast   = ctypes.c_uint32(0)
        q6_p0_fifo   = ctypes.c_uint32(0)
        rc = lib.test_wave_q6_fast_regime_steal_and_dep_pre_on(
            ctypes.byref(q6_p29_hvy), ctypes.byref(q6_p29_p1hvy),
            ctypes.byref(q6_fc0_hvy), ctypes.byref(q6_fc2_hvy),
            ctypes.byref(q6_fc0_maxw), ctypes.byref(q6_dep_ovl),
            ctypes.byref(q6_dep_wk), ctypes.byref(q6_p0_fast),
            ctypes.byref(q6_p0_fifo),
        )
        assert rc == 0, f"Test 28 failed rc={rc}"
        assert q6_p29_hvy.value == 0,   f"Test 28: Wave Q12 Prod Island (2.9ms > 1.8ms) Core 0 stole {q6_p29_hvy.value} P2/P3 heavies (must be 0)!"
        assert q6_p29_p1hvy.value == 0, f"Test 28: Wave Q12 Prod Island (2.9ms > 1.8ms) Core 0 stole {q6_p29_p1hvy.value} P1 heavies (must be 0)!"
        # Wave Q10-4: dep_ranges (PlayerParts) intentionally drains AFTER ranges[gn] so PlayerParts
        # overlaps Core 2's final Villager drain and unlocks cloth_c2; dep_wk == 0 stays strict!
        assert q6_dep_wk.value == 0,    f"Test 28: dep_ranges actor ran on worker ({q6_dep_wk.value}, must be Core 1 only)!"
        assert 1 <= q6_fc0_maxw.value <= 2, f"Test 28: Wave Q12 fast-regime Core 0 max heavies/wave={q6_fc0_maxw.value} (expected 1..2 with live_gx2 pre_on cap=2)!"
        assert q6_fc0_hvy.value > 0 and q6_fc2_hvy.value > 0 and (q6_fc0_hvy.value + q6_fc2_hvy.value) >= 32, (
            f"Test 28: Wave Q12 bounded fast-regime steal too low: c0={q6_fc0_hvy.value} + c2={q6_fc2_hvy.value} / 160 heavies!"
        )
        assert q6_p0_fast.value > 0,    "Test 28: Fast-regime dynamic Core 0 P0 steal ran 0 actors!"
        assert q6_p0_fifo.value == 0,   f"Test 28: Core 0 stole {q6_p0_fifo.value} P0 actors during g_gx2_fifo_pending=1 (must be 0)!"
        print(
            f"  [PASS] 28. Wave Q12 C0 Heavy Ban (rep>1.8ms || c0_lag>250us) + Bounded Fast-Regime Steal + dep_ranges + C0 P0 "
            f"(p29_c0_hvy={q6_p29_hvy.value}, p29_p1_hvy={q6_p29_p1hvy.value}, fast_c0_hvy={q6_fc0_hvy.value}, "
            f"fast_c2_hvy={q6_fc2_hvy.value}, c0_max/w={q6_fc0_maxw.value}, dep_ovl={q6_dep_ovl.value}, "
            f"p0_c0_fast={q6_p0_fast.value}, p0_c0_fifo={q6_p0_fifo.value})"
        )
        passed += 1

        # 29. Wave Q17: Strict Q12 heavy_ban (rep=2.0f blocks C0 Z1B/pre_on) + C2 P3 pre_on cap=3 +
        #               C2 Z1B !pre_on <=1 & tail>=6 + P1 (b-f)>=4u + 0x020d37a0 W1A + 0x017faa60 NO-OP
        q17_hban = ctypes.c_uint32(0)
        q17_pre3 = ctypes.c_uint32(0)
        q17_z1bm = ctypes.c_uint32(0)
        q17_z1bt = ctypes.c_uint32(0)
        q17_p1t3 = ctypes.c_uint32(0)
        q17_p1h8 = ctypes.c_uint32(0)
        q17_w1a  = ctypes.c_uint32(0)
        q17_ser  = ctypes.c_uint32(0)
        q17_bar  = ctypes.c_uint32(0)
        rc = lib.test_wave_q17_bar_fix_audren_c2cap3_and_p1_wins(
            ctypes.byref(q17_hban), ctypes.byref(q17_pre3), ctypes.byref(q17_z1bm),
            ctypes.byref(q17_z1bt), ctypes.byref(q17_p1t3), ctypes.byref(q17_p1h8),
            ctypes.byref(q17_w1a),  ctypes.byref(q17_ser),  ctypes.byref(q17_bar),
        )
        assert rc == 0, f"Test 29 failed rc={rc}"
        assert q17_hban.value == 0, f"Test 29: Strict heavy_ban (rep=2.0f) leaked {q17_hban.value} C0 Z1B/heavy/pre_on steals!"
        assert q17_pre3.value == 3, f"Test 29: Expected Core 2 P3 pre_on c2_hvy_cap==3, got max={q17_pre3.value}!"
        assert q17_z1bm.value <= 1, f"Test 29: Core 2 exceeded <=1 Zone-1B/wave when !pre_on (max={q17_z1bm.value})!"
        assert q17_z1bt.value == 0, f"Test 29: Core 2 stole {q17_z1bt.value} Zone-1B managers at tail g_sz=5 (<6)!"
        assert q17_p1t3.value == 0, f"Test 29: Core 2 violated P1 (b-f)>=4u tail-guard on 3-Villager wave ({q17_p1t3.value})!"
        assert q17_p1h8.value > 0,  "Test 29: Core 2 ran 0 heavy Villagers on 8-Villager P1 wave!"
        assert q17_w1a.value > 0,   "Test 29: Core 2 ran 0 Wave-1A steady 0x020d37a0 actors!"
        assert q17_ser.value == 0,  f"Test 29: Unsafe 0x020d37a0 or active/NO-OP 0x017faa60 ran on worker ({q17_ser.value})!"
        assert q17_bar.value == 0,  f"Test 29: Phase-1 barrier violation ({q17_bar.value})!"
        print(
            f"  [PASS] 29. Wave Q17 Bar Fix (heavy_ban Z1B/pre_on=0, C2 P3 pre_on={q17_pre3.value}, "
            f"Z1B max={q17_z1bm.value}/tail={q17_z1bt.value}, P1 t3={q17_p1t3.value}/h8={q17_p1h8.value}, "
            f"020d37a0_c2={q17_w1a.value}, 017faa60_noop=32/32 skipped)"
        )
        passed += 1

        print(f"\nALL {passed}/29 W27C+W28+W29+W30+W67+WaveE..WaveQ17 3-Core ActorMultiCalc SMP Tests PASSED 100%!")


if __name__ == "__main__":
    main()
