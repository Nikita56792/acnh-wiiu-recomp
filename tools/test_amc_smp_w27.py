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
void wiiu_cond_broadcast(WiiuCond *cv) { pthread_cond_broadcast(&cv->c); }
bool wiiu_cond_timedwait_ns(WiiuCond *cv, WiiuMutex *m, uint64_t timeout_ns) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t ns = (uint64_t)ts.tv_nsec + timeout_ns;
    ts.tv_sec  += (time_t)(ns / 1000000000ull);
    ts.tv_nsec  = (long)(ns % 1000000000ull);
    return pthread_cond_timedwait(&cv->c, &m->m, &ts) == 0;
}

void wiiu_thread_yield(void) { sched_yield(); }
uint64_t wiiu_time_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
void wiiu_log(const char *fmt, ...) { (void)fmt; }

static _Thread_local int s_sim_core = 1;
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
extern void hle_game_02f5f500(Cpu *c);
extern void hle_game_03097330(Cpu *c);
extern void hle_game_03097330_ex(Cpu *c, uint32_t alt_hcl_ctx);

// ---- Shared guest arena & mock actor/component world ----
#define ARENA_SIZE      0x06800000u
#define MGR_VA          0x06400000u
#define ARR_VA          0x06402000u
#define ACTOR_BASE_VA   0x06410000u
#define ACTOR_STRIDE    0x400u
#define COMP_POOL_VA    0x06500000u
#define VTBL_POOL_VA    0x06600000u
#define MAX_ACTORS      128u
#define MAX_COMPS       1024u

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
static volatile uint32_t s_p1_audited_total;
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
static volatile uint32_t s_post_cb_runs;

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
        uint32_t inst    = (uint32_t)le_ld64(c->mem + ctx_va + 0x10u);
        uint32_t buf_arr = (uint32_t)le_ld64(c->mem + inst + 0x20u);
        uint32_t buf0    = (uint32_t)le_ld64(c->mem + buf_arr);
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

    uint32_t this_va = (uint32_t)c->x[0];
    int ci = find_comp_by_va_and_pc(this_va, pc);
    if (ci < 0) {
        __atomic_fetch_add(&s_unknown_dispatch_errors, 1u, __ATOMIC_RELAXED);
        return;
    }

    const CompExpect *ce = &s_comps[ci];
    uint32_t phase = ce->phase;
    int cur_core = wiiu_current_core();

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

    if (phase == 0u && cur_core == 0 && tid != 0u) {
        __atomic_fetch_add(&s_p0_c0_runs, 1u, __ATOMIC_RELAXED);
    }
    if ((phase == 2u || phase == 3u) && cur_core == 0 && tid != 0u) {
        __atomic_fetch_add(&s_p23_c0_runs, 1u, __ATOMIC_RELAXED);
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
            if (tid != 0u && cur_core == 2) {
                __atomic_fetch_add(&s_p1_c2_runs, 1u, __ATOMIC_RELAXED);
            }
            busy_wait_us(ce->sleep_us);
            __atomic_fetch_add(&s_p1_audited_done, 1u, __ATOMIC_RELEASE);
        } else if (ce->kind == 2u) {
            if (tid != 0u) {
                __atomic_fetch_add(&s_p1_serial_on_worker, 1u, __ATOMIC_RELAXED);
            }
            // Hard barrier check: ALL audited Phase-1 components MUST have finished!
            if (__atomic_load_n(&s_p1_audited_done, __ATOMIC_ACQUIRE) != s_p1_audited_total) {
                __atomic_fetch_add(&s_p1_barrier_errors, 1u, __ATOMIC_RELAXED);
            }
            busy_wait_us(ce->sleep_us);
        }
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
static void actor_add_comp(uint32_t actor_idx, uint32_t actor_va, uint32_t phase,
                           uint32_t target_pc, uint32_t kind, uint32_t sleep_us, int is_actor_base_comp) {
    uint32_t dlg_va  = alloc_comp(0x40u);
    uint32_t dlg_vt  = alloc_vtbl(0x40u);
    uint32_t comp_va = alloc_comp(0x80u);
    uint32_t comp_vt = alloc_vtbl(0x100u);

    le_st64(s_arena + dlg_vt, 0x01032490ull); // sead::Delegate::invoke
    le_st64(s_arena + dlg_va + 0x00u, (uint64_t)dlg_vt);
    le_st64(s_arena + dlg_va + 0x08u, (uint64_t)comp_va);
    le_st64(s_arena + dlg_va + 0x10u, 0x010320e0ull + ((uint64_t)phase << 4)); // ComponentBase::calcPhase{ph}
    le_st64(s_arena + dlg_va + 0x18u, 0ull); // non-virtual PMF

    uint32_t tracked_this = comp_va;
    if (is_actor_base_comp) {
        // ActorBaseComponent -> devirtualizes to [comp+0x48] actor vtbl[+0x68 + ph*8]
        uint32_t act_vt = alloc_vtbl(0x100u);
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
    s_p1_c0_runs = 0u;
    s_p1_c2_runs = 0u;
    s_p1_audited_done = 0u;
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
        if (s_comp_runs[i] != 1u) {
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
        tot_errs  += s_p1_c0_runs + s_p1_serial_on_worker + s_p1_barrier_errors +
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

    // 4 SAFE roaming Villagers (npc_id 0..3) -> MUST run in parallel on Core 1 + Core 2!
    for (uint32_t i = 0u; i < 4u; i++) {
        actors[n] = make_villager(n, base + n * 0x800u, i, 1u, NULL, NULL, NULL, NULL);
        n++;
    }

    // 7 UNSAFE Villagers -> ALL MUST stay 100% SERIAL on Core 1!
    uint32_t act_va, x22_va, react_va, equip_va;
    // (1) Talking state (st = 4 in 3..7)
    actors[n] = make_villager(n, base + n * 0x800u, 4u, 2u, &act_va, &x22_va, &react_va, &equip_va);
    le_st32(s_arena + x22_va, 4u);
    n++;

    // (2) Conversation flag (x22 + 0x33d9 & 8)
    actors[n] = make_villager(n, base + n * 0x800u, 5u, 2u, &act_va, &x22_va, &react_va, &equip_va);
    le_st8(s_arena + x22_va + 0x33d9u, 8u);
    n++;

    // (3) Pending SM transition (act + 0x7780 != 0)
    actors[n] = make_villager(n, base + n * 0x800u, 6u, 2u, &act_va, &x22_va, &react_va, &equip_va);
    le_st8(s_arena + act_va + 0x7780u, 1u);
    n++;

    // (4) Active reaction ([react+8] != 0)
    actors[n] = make_villager(n, base + n * 0x800u, 7u, 2u, &act_va, &x22_va, &react_va, &equip_va);
    le_st32(s_arena + react_va + 8u, 1u);
    n++;

    // (5) Pending equipment spawn ([equip + 0xbb0]->[+0xec] != 0)
    actors[n] = make_villager(n, base + n * 0x800u, 8u, 2u, &act_va, &x22_va, &react_va, &equip_va);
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
    actors[n] = make_villager(n, base + n * 0x800u, 9u, 2u, &act_va, &x22_va, &react_va, &equip_va);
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

    // Mock operator vtbl[+0x28] -> 0x03110000
    le_st64(s_arena + op_vt + 0x28u, 0x03110000ull);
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
        actor_add_comp(n, a, 2u, 0x01da95d0u, 0u, 20u, 0); // Player P2 (no cloth)
        actor_add_comp(n, a, 3u, 0x01030fe1u, 0u, 0u,  0); // Player P3 -> PhiveCloth 4 insts!
        n++;
    }
    // Actor 1: sz==1 (prio 15) Camera — Phase 2 & Phase 3 serial work
    {
        uint32_t a = ACTOR_BASE_VA + n * ACTOR_STRIDE;
        init_actor_lists(a, 15u);
        actor_add_comp(n, a, 2u, 0x01116d90u, 0u, 15u, 0);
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
            // Now populate Core-2 Havok TLS router & restore sentinels to test lazy refresh + exact restore!
            setup_t10_tls(tls_c2, 0x065b9000u);
            le_st64(s_arena + world_va + 0xe0u, 0x1111222233334444ull);
            le_st32(s_arena + world_va + 0xe8u, 0x00000007u);
            le_st32(s_arena + world_va + 0xecu, 0x80000007u);
            le_st64(s_arena + world_va + 0xf0u, 0x5555666677778888ull);
            le_st32(s_arena + world_va + 0xf8u, 0x00000009u);
            le_st32(s_arena + world_va + 0xfcu, 0x80000009u);
        }
        g_gx2_replaying = (f >= 8u) ? 1u : 0u; // Test both GX2=0 and GX2=1!
        int rc = run_one_frame();
        if (rc != 0) { g_gx2_replaying = 0u; return rc; }
        if (f >= 1u) {
            if (le_ld64(s_arena + world_va + 0xe0u) != 0x1111222233334444ull ||
                le_ld32(s_arena + world_va + 0xe8u) != 7u ||
                le_ld32(s_arena + world_va + 0xecu) != 0x80000007u ||
                le_ld64(s_arena + world_va + 0xf0u) != 0x5555666677778888ull ||
                le_ld32(s_arena + world_va + 0xf8u) != 9u ||
                le_ld32(s_arena + world_va + 0xfcu) != 0x80000009u) {
                restore_ok = 0u;
            }
        }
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

    lib_path = tmpdir / "libw27_amc_smp.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-sign-compare",
        "-DACNH_PHASE_TIMERS=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(t12_wrap),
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
        assert p1_c0.value == 0,  f"Test 4: Core 0 ran {p1_c0.value} Phase-1 actors (must stay 100% free for GX2)!"
        assert ser_wk.value == 0, f"Test 4: Serial Phase-1 actor ran on worker ({ser_wk.value})!"
        assert bar_e.value == 0,  f"Test 4: Phase-1 hard barrier violation ({bar_e.value})!"
        assert post_r.value == 15, f"Test 4: Expected 15 post-cb runs, got {post_r.value}!"
        print(
            f"  [PASS] 4. Phase-1 Core-2 Audited SMP (15f: c2_runs={p1_c2.value}, "
            f"c0_runs={p1_c0.value}, serial_on_wk={ser_wk.value}, bar_errs={bar_e.value})"
        )
        passed += 1

        # 5. Phase-2 sz==1 (grp) ClothComponent Core-2 Fan-Out (16 frames, GX2=0 & GX2=1)
        cl_c2  = ctypes.c_uint32(0)
        cl_c0  = ctypes.c_uint32(0)
        ord_e  = ctypes.c_uint32(0)
        arg1_e = ctypes.c_uint32(0)
        rc = lib.test_w27_grp_cloth_fanout(
            ctypes.byref(cl_c2), ctypes.byref(cl_c0),
            ctypes.byref(ord_e), ctypes.byref(arg1_e),
        )
        assert rc == 0, f"Test 5 failed rc={rc}"
        assert cl_c2.value > 0,   "Test 5: Core 2 ran 0 grp ClothComponent items!"
        assert cl_c0.value == 0,  f"Test 5: Core 0 ran {cl_c0.value} grp ClothComponent items!"
        assert ord_e.value == 0,  f"Test 5: grp Cloth ordering violation ({ord_e.value})!"
        assert arg1_e.value == 0, f"Test 5: grp Cloth x[1] arg mismatch ({arg1_e.value})!"
        print(
            f"  [PASS] 5. Phase-2 grp ClothComponent Core-2 Fan-Out (16f: c2_runs={cl_c2.value}, "
            f"c0_runs={cl_c0.value}, ord_errs={ord_e.value}, arg1_errs={arg1_e.value})"
        )
        passed += 1

        # 6. Combined 50-Frame Stress Test
        st_p1  = ctypes.c_uint32(0)
        st_cl  = ctypes.c_uint32(0)
        st_err = ctypes.c_uint32(0)
        rc = lib.test_w27_combined_50f_stress(
            ctypes.byref(st_p1), ctypes.byref(st_cl), ctypes.byref(st_err),
        )
        assert rc == 0, f"Test 6 failed rc={rc}"
        assert st_p1.value > 0,  "Test 6: Core 2 ran 0 Phase-1 actors in 50f stress!"
        assert st_cl.value > 0,  "Test 6: Core 2 ran 0 grp Cloth components in 50f stress!"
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

        # 9. W28 Phase-1 Villager Core-2 SMP + Guarded Serial Fallbacks (16 frames)
        v_c2  = ctypes.c_uint32(0)
        v_c0  = ctypes.c_uint32(0)
        v_ser = ctypes.c_uint32(0)
        v_bar = ctypes.c_uint32(0)
        rc = lib.test_w28_villager_p1_smp(
            ctypes.byref(v_c2), ctypes.byref(v_c0), ctypes.byref(v_ser), ctypes.byref(v_bar),
        )
        assert rc == 0, f"Test 9 failed rc={rc}"
        assert v_c2.value > 0,   "Test 9: Core 2 ran 0 roaming Villager Phase-1 components!"
        assert v_c0.value == 0,  f"Test 9: Core 0 ran {v_c0.value} Villager Phase-1 components!"
        assert v_ser.value == 0, f"Test 9: Guarded-unsafe Villager ran on worker ({v_ser.value})!"
        assert v_bar.value == 0, f"Test 9: Villager Phase-1 hard barrier violation ({v_bar.value})!"
        print(
            f"  [PASS] 9. W28 Phase-1 Villager Core-2 SMP + 7 Safety Guards "
            f"(16f: c2_runs={v_c2.value}, c0_runs={v_c0.value}, serial_on_wk={v_ser.value}, bar_errs={v_bar.value})"
        )
        passed += 1

        # 10. W28 Intra-hclWorld::step + PhiveCloth Core-2 Cloth Instance Fan-Out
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
        assert hc_c2.value > 0,   "Test 10: Core 2 ran 0 intra-hclWorld cloth instances!"
        assert hc_c0.value == 0,  f"Test 10: Core 0 ran {hc_c0.value} intra-hclWorld cloth instances!"
        assert hc_col.value == 0, f"Test 10: Scratch buffer slot collision ({hc_col.value})!"
        assert hc_rest.value == 1, "Test 10: world+0xe0..0xfc not restored bit-exact!"
        assert hc_eq.value == 1,   "Test 10: Parallel cloth output differed from serial reference!"
        assert hc_fb.value == 0,  f"Test 10: Safety fallback (aliased buf / shared TLS) fanned out ({hc_fb.value})!"
        print(
            f"  [PASS] 10. W28 Intra-hclWorld::step + PhiveCloth Core-2 Fan-Out "
            f"(8f x 4 insts: c2_insts={hc_c2.value}, collisions={hc_col.value}, "
            f"restore_ok={hc_rest.value}, bit_exact={hc_eq.value}, fallback_c2={hc_fb.value})"
        )
        passed += 1

        # 11. W29 Phase-3 sz==1 (grp) PhiveCloth Core-2 Fan-Out + Lazy TLS Refresh (16 frames)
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
        assert p3_c2.value > 0,   "Test 11: Core 2 ran 0 Phase-3 grp PhiveCloth instances!"
        assert p3_c0.value == 0,  f"Test 11: Core 0 ran {p3_c0.value} Phase-3 grp PhiveCloth instances!"
        assert p3_col.value == 0, f"Test 11: Phase-3 scratch buffer collision ({p3_col.value})!"
        assert p3_rest.value == 1, "Test 11: Phase-3 world+0xe0..0xfc not restored bit-exact!"
        assert p3_eq.value == 1,   "Test 11: Phase-3 parallel cloth output differed from serial reference!"
        print(
            f"  [PASS] 11. W29 Phase-3 grp PhiveCloth Core-2 Fan-Out + Lazy TLS "
            f"(16f x 4 insts: c2_insts={p3_c2.value}, c0_insts={p3_c0.value}, "
            f"collisions={p3_col.value}, restore_ok={p3_rest.value}, bit_exact={p3_eq.value})"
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
        assert u_c0.value == 0,  f"Test 12: Core 0 ran {u_c0.value} P1 actors!"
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
        assert w30_c0.value == 0,  f"Test 13: Core 0 ran {w30_c0.value} P1 actors!"
        assert w30_ser.value == 0, f"Test 13: Unsafe W30 P1 actor ran on worker ({w30_ser.value})!"
        assert w30_bar.value == 0, f"Test 13: Phase-1 hard barrier violation ({w30_bar.value})!"
        print(
            f"  [PASS] 13. W30 Phase-1 0x01954ad0/0x020806d0/0x020785b0 Unlock + Guards "
            f"(16f: c2_runs={w30_c2.value}, c0_runs={w30_c0.value}, serial_on_wk={w30_ser.value}, bar_errs={w30_bar.value})"
        )
        passed += 1

        # 14. W30 Adaptive grp_c2 Demand Gate Bypass + Instant Re-Engage (16 frames)
        g_probe   = ctypes.c_uint32(0)
        g_bypass  = ctypes.c_uint32(0)
        g_reeng   = ctypes.c_uint32(0)
        g_errs    = ctypes.c_uint32(0)
        rc = lib.test_w30_adaptive_grp_c2_gate(
            ctypes.byref(g_probe), ctypes.byref(g_bypass), ctypes.byref(g_reeng), ctypes.byref(g_errs),
        )
        assert rc == 0, f"Test 14 failed rc={rc}"
        assert g_probe.value == 6,  f"Test 14: expected 6 probe windows (3f x 2ph), got {g_probe.value}"
        assert g_bypass.value == 18, f"Test 14: expected 18 bypassed windows (9f x 2ph), got {g_bypass.value}"
        assert g_reeng.value > 0,   f"Test 14: Core 2 failed to re-engage on cloth demand ({g_reeng.value})!"
        assert g_errs.value == 0,   f"Test 14: adaptive grp_c2 errors ({g_errs.value})!"
        print(
            f"  [PASS] 14. W30 Adaptive grp_c2 Gate Bypass + Re-Engage "
            f"(probe={g_probe.value}, bypass={g_bypass.value}, reengage_c2={g_reeng.value}, errs={g_errs.value})"
        )
        passed += 1

        print(f"\nALL {passed}/14 W27C+W28+W29+W30 3-Core ActorMultiCalc SMP + Atomic Bitset + P3 Cloth + Adaptive Gate Tests PASSED 100%!")


if __name__ == "__main__":
    main()
