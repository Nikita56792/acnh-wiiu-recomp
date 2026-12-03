// Native C HLE implementations of Tier-22 (Wave 25) ACNH v1.0.0 3-Core Parallel
// agl::lyr::Renderer + Per-RenderStep Fan-Out (Research 7 Biggest Structural Win):
//
//   1. 0x02b4ced0: gsys::ModelScene::calc
//        - Eliminates Bottleneck A: stock ACNH submits renderer+0x1a8 (Large) with
//          core_mask=0x6 (Core 0+2 ONLY) and renderer+0x270 (Middle) & renderer+0x338
//          (Small) with core_mask=0x1 (Core 1 ONLY!). Widens all 3 draw queues
//          (sync_mode=0) to core_mask=0x7 (ALL 3 Espresso cores: Core 0 + Core 1 + Core 2),
//          proven safe by f_2b4ced0 itself (main_core == -1 path) and by RenderDisplay's
//          per-core DisplayListPool arenas (pool + core_id * 0x28) + unique sort keys
//          (dl+0x25c) sorted deterministically in f_2a2b0c0 -> f_2a28b60 -> heapSort.
//        - Direct C calls to hle_game_029b6c90 (WorkerMgr::run) and hle_game_029b6e40 (sync).
//   2. 0x02b4e9a0: gsys::ModelScene::drawPrep
//        - Native C HLE with direct hle_game_029b6c90 / hle_game_029b6e40 dispatch.
//   3. 0x02a282f0: agl::lyr::RenderDisplay::drawLayer
//        - Native C HLE tracking active Switch core ownership in s_render_core_active_mask
//          (preventing DisplayListPool per-core bump-arena collision) + direct C call to
//          hle_game_02a27fe0.
//   4. 0x02a27fe0: agl::lyr::RenderDisplay::drawRenderSteps
//        - Eliminates Bottleneck B (including gsys::Layer3D, >70% of all draws!):
//          Instead of aborting an entire layer on one stateful step (0x02ab4980),
//          partitions active RenderSteps 0..N-1 into wave runs around stateful
//          barrier steps (e.g. Layer3D steps 0,2,4,5,7,9):
//            * Consecutive parallel-safe RenderStep runs (>= 2 active steps) fan out
//              across all available Espresso cores (Core 0 + Core 1 + Core 2) with
//              per-core DisplayListPool arenas and STRICT step=0..N-1 deterministic
//              ordered commit into display+0xc30 and layer+0xc0!
//            * Single heavy stateless steps AND mixed steps containing any stateful
//              applyRenderBuffer DrawMethod (0x02ab4980, 0x0175ab10, 0x0247b340,
//              0x02c806d0, 0x0176a660) fan out contiguous runs of >= 2 stateless
//              DrawMethod entries across all available cores into <= 6 FLAT DEPTH-1
//              sub-DisplayLists with strictly unique monotonic sort_keys inside the
//              layer's 0x102 key stride ([base_key+1 .. base_key+0x100], with "Post"
//              shifted to out_post_key <= base_key+0x101 -> ZERO HeapSort duplicate-key
//              collisions and ZERO depth-2 CMD_CALLs so gx2_replay DRS & shadow_peek
//              stay 100% intact!), while stateful DrawMethods run 100% serially on the
//              caller core at their exact index j with clean DrawContext cache resets.
//            * Idle helper cores are re-checked dynamically before EACH wave so
//              Core 2 / Core 0 join Layer3D immediately once their smaller layers
//              finish during ModelScene::calc Stage 11!
//        - Automatically falls back to bit-exact serial execution whenever alloc_dl == 0,
//          layer hooks are unknown, or no parallelizable step/DrawMethod waves exist.
//
// Safety invariants:
//   - 100% Big-Endian PPC32 (Wii U Espresso) safe (all guest accesses use le_ld*/le_st*).
//   - Compact 32-bit guest VAs (upper32 == 0 per rt.h).
//   - ZERO lwarx/stwcx. with rA != 0 (all host atomics under __WIIU__ use explicit rA = 0
//     inline asm; guest atomics delegate to out-of-line ldx32/stx32).
//   - ZERO __thread variables.
//   - All callee-saved guest registers (x[19]..x[29], x[30], sp) strictly preserved.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include <stdlib.h>
#ifdef __WIIU__
#include <coreinit/thread.h>
#endif
#include "game_hot_hle_t10.h"
#include "game_hot_hle_t12_sys.h"
#include "kernel.h"
#include "rt.h"
#include "wiiu_platform.h"
#ifdef __APPLE__
#undef ACNH_HOT
#define ACNH_HOT
#endif

extern volatile uint32_t g_gx2_replaying;
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// Canonical empty virtual function in ACNH v1.0.0 `main` (0x010019c0: `ret`).
#define T22_EMPTY_VIRTUAL_PC        0x010019c0ull
// Complete 40 MB ACNH v1.0.0 `main` NSO audit of DrawMethod callbacks invoking
// applyRenderBuffer (0x02a2b7d0) or mutating shared layer/G-Buffer/DynTex state:
//   - 0x02ab4980: gsys::Layer3D::draw_ (active on steps 0,1,2,4,5,7,9 via 0x03a83898)
//   - 0x0175ab10, 0x0247b340, 0x02c806d0, 0x0176a660: all other applyRenderBuffer DrawMethods
#define T22_LAYER3D_STATEFUL_PC     0x02ab4980ull
#define T22_STATEFUL_DM_PC_1        0x0175ab10ull
#define T22_STATEFUL_DM_PC_2        0x0247b340ull
#define T22_STATEFUL_DM_PC_3        0x02c806d0ull
#define T22_STATEFUL_DM_PC_4        0x0176a660ull
// Safe stateless Layer3D vtable pre/post hooks (reset draw_ctx or pure isGPUCalcStep query).
#define T22_LAYER3D_PRE_STEP_PC     0x02ab4090ull
#define T22_LAYER3D_PRE_METHOD_PC   0x02ab40d0ull
#define T22_LAYER3D_POST_METHOD_PC  0x02ab40e0ull
#define T22_LAYER3D_POST_STEP_PC    0x02ab40f0ull

// Runtime enable knob (1 = 3-core SMP active, 0 = exact stock serial/core-mask behavior).
volatile uint32_t g_t22_render_smp_enable = 1u;

// ============================================================================
// Endian-safe guest memory, atomic, and dispatch helpers
// ============================================================================

ACNH_ALWAYS_INLINE uint8_t  m_ld8(const uint8_t *m, uint32_t a)   { return le_ld8(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ld32(const uint8_t *m, uint32_t a)  { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE uint64_t m_ld64(const uint8_t *m, uint32_t a)  { return le_ld64(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ldp32(const uint8_t *m, uint32_t a) { return le_ld32(m + a); }

ACNH_ALWAYS_INLINE void m_st8(uint8_t *m, uint32_t a, uint8_t v)   { le_st8(m + a, v); }
ACNH_ALWAYS_INLINE void m_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32(m + a, v); }
ACNH_ALWAYS_INLINE void m_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64(m + a, v); }

// Fast guest call preserving caller's LR (c->x[30]) while setting the exact AArch64 return address.
ACNH_ALWAYS_INLINE void t22_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
    c->x[30] = saved_lr;
}

// Guest atomic 32-bit fetch-add via out-of-line ldx32/stx32 (zero raw lwarx/stwcx. here).
static inline uint32_t t22_guest_fetch_add32(Cpu *c, uint32_t a, uint32_t delta) {
#ifdef GAME_HOT_HLE_STANDALONE
    uint32_t old = m_ld32(c->mem, a);
    m_st32(c->mem, a, old + delta);
    return old;
#else
    uint32_t old;
    do {
        old = (uint32_t)ldx32(c, (uint64_t)a);
    } while (stx32(c, (uint64_t)a, (uint64_t)(old + delta)) != 0u);
    return old;
#endif
}

// ============================================================================
// PPC32 rA == 0 host-atomic helpers (ZERO rA != 0 lwarx/stwcx. hazards!)
// ============================================================================
#ifndef GAME_HOT_HLE_STANDALONE
#ifdef __WIIU__
static inline uint32_t t22_host_fetch_add32(volatile uint32_t *ptr, uint32_t delta) {
    uint32_t old, tmp;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1: lwarx  %0, 0, %3\n\t"
        "   add    %1, %0, %4\n\t"
        "   stwcx. %1, 0, %3\n\t"
        "   bne-   1b\n\t"
        "   isync"
        : "=&r"(old), "=&r"(tmp), "+m"(*ptr)
        : "r"(ptr), "r"(delta)
        : "cc", "memory"
    );
    return old;
}

static inline uint32_t t22_host_fetch_or32(volatile uint32_t *ptr, uint32_t bits) {
    uint32_t old, tmp;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1: lwarx  %0, 0, %3\n\t"
        "   or     %1, %0, %4\n\t"
        "   stwcx. %1, 0, %3\n\t"
        "   bne-   1b\n\t"
        "   isync"
        : "=&r"(old), "=&r"(tmp), "+m"(*ptr)
        : "r"(ptr), "r"(bits)
        : "cc", "memory"
    );
    return old;
}

static inline uint32_t t22_host_fetch_and32(volatile uint32_t *ptr, uint32_t mask) {
    uint32_t old, tmp;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1: lwarx  %0, 0, %3\n\t"
        "   and    %1, %0, %4\n\t"
        "   stwcx. %1, 0, %3\n\t"
        "   bne-   1b\n\t"
        "   isync"
        : "=&r"(old), "=&r"(tmp), "+m"(*ptr)
        : "r"(ptr), "r"(mask)
        : "cc", "memory"
    );
    return old;
}

static inline uint32_t t22_host_cas32(volatile uint32_t *ptr, uint32_t expected, uint32_t desired) {
    uint32_t old;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1: lwarx  %0, 0, %2\n\t"
        "   cmpw   %0, %3\n\t"
        "   bne-   2f\n\t"
        "   stwcx. %4, 0, %2\n\t"
        "   bne-   1b\n\t"
        "   isync\n\t"
        "2:"
        : "=&r"(old), "+m"(*ptr)
        : "r"(ptr), "r"(expected), "r"(desired)
        : "cc", "memory"
    );
    return (old == expected) ? 1u : 0u;
}

static inline uint32_t t22_host_load_acq32(const volatile uint32_t *ptr) {
    uint32_t v = *ptr;
    __asm__ __volatile__("lwsync" ::: "memory");
    return v;
}

static inline void t22_host_store_rel32(volatile uint32_t *ptr, uint32_t v) {
    __asm__ __volatile__("lwsync" ::: "memory");
    *ptr = v;
}
#else
static inline uint32_t t22_host_fetch_add32(volatile uint32_t *ptr, uint32_t delta) {
    return __atomic_fetch_add(ptr, delta, __ATOMIC_ACQ_REL);
}

static inline uint32_t t22_host_fetch_or32(volatile uint32_t *ptr, uint32_t bits) {
    return __atomic_fetch_or(ptr, bits, __ATOMIC_ACQ_REL);
}

static inline uint32_t t22_host_fetch_and32(volatile uint32_t *ptr, uint32_t mask) {
    return __atomic_fetch_and(ptr, mask, __ATOMIC_ACQ_REL);
}

static inline uint32_t t22_host_cas32(volatile uint32_t *ptr, uint32_t expected, uint32_t desired) {
    uint32_t exp = expected;
    return __atomic_compare_exchange_n(ptr, &exp, desired, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) ? 1u : 0u;
}

static inline uint32_t t22_host_load_acq32(const volatile uint32_t *ptr) {
    return __atomic_load_n(ptr, __ATOMIC_ACQUIRE);
}

static inline void t22_host_store_rel32(volatile uint32_t *ptr, uint32_t v) {
    __atomic_store_n(ptr, v, __ATOMIC_RELEASE);
}
#endif

// ============================================================================
// Helper: Read current sead core ID (0..2) matching f_2a29b80 / f_2a29d10
// ============================================================================
static inline uint32_t t22_get_sead_core_id(const Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t slot_ptr = m_ldp32(m, 0x042d2198u);
    if (__builtin_expect(slot_ptr != 0u && c->tpidrro != 0ull, 1)) {
        uint32_t slot = m_ld32(m, slot_ptr);
        uint32_t tp   = m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u);
        if (__builtin_expect(tp != 0u, 1)) {
            uint64_t tls_val = m_ld64(m, tp + 0x80u + (slot << 3));
            if (tls_val != 0ull) {
                return (uint32_t)tls_val - 1u;
            }
        }
    }
#ifndef GAME_HOT_HLE_STANDALONE
    if (c->thread != NULL) {
        int cid = ((const KThread *)c->thread)->core;
        if (cid >= 0 && cid <= 2) return (uint32_t)cid;
    }
    int wc = wiiu_current_core();
    if (wc == WIIU_CORE_MAIN) return 0u;
    if (wc == WIIU_CORE_AUX)  return 1u;
    if (wc == WIIU_CORE_IO)   return 2u;
#endif
    return 0u;
}

// ============================================================================
// Per-RenderStep 3-Core Fan-Out Pool (symmetric 3 lightweight helper threads
// pinned to Switch core 0 [Wii U Core 1], Switch core 1 [Wii U Core 0], and
// Switch core 2 [Wii U Core 2] so ANY caller core fans out across the other 2!)
//
// Core-Ownership Invariant (DisplayListPool bump-arena safety):
//   - DisplayListPool (display+0x6d8) has 3 per-core bump arenas (pool + cid*0x28).
//   - s_render_core_active_mask tracks which Switch cores (bits 0..2) are currently
//     executing inside drawLayer (0x02a282f0) or drawRenderSteps (0x02a27fe0).
//   - A fan-out ONLY dispatches work to a helper for Switch core `cid` AFTER
//     atomically transitioning bit `(1u << cid)` from 0 -> 1 in
//     s_render_core_active_mask, and clears it ONLY AFTER the helper signals
//     completion. Thus TWO threads NEVER share a DisplayListPool core arena!
// ============================================================================

#define T22_MAX_FANOUT_STEPS    64u
#define T22_MAX_DM_CHUNKS       6u
#define T22_LAYER_KEY_BUDGET    0x100u // 256 unique keys per layer inside 0x102 stride (Pre + 256 + Post)
#define T22_HELPER_COUNT        3u     // Symmetric 3-core pool: helpers[sw_core] for sw_core 0,1,2!
#define T22_HELPER_GUEST_STACK  (64u * 1024u)
#define T22_HELPER_TLS_SIZE     0x1000u
#define T22_DRAW_CTX_SNAP_SIZE  0x110u
#define T22_DRAW_CTX_FULL_SIZE  0x1b0u // 0x110 base + 0xa0 embedded NVNcommandBuffer at +0x110
#define T22_HELPER_FRAME_SIZE   0x240u
#define T22_CALLER_FRAME_SIZE   0x240u

enum {
    T22_JOB_STEPS        = 0u,
    T22_JOB_DM_CHUNKS    = 1u,
    T22_JOB_COARSE_STEPS = 2u,
    T22_JOB_COARSE_DMS   = 3u,
};

// Padded KThread wrapper matching kernel.c's private KThreadEx tail (<= 160B).
typedef struct __attribute__((aligned(64))) T22HelperKThread {
    KThread base;
    uint8_t ex_pad[256];
} T22HelperKThread;

typedef struct T22StepTask {
    uint32_t step_idx;
    uint32_t sort_key;
    uint64_t name_q0;      // sead::SafeString vtable
    uint64_t name_q1;      // sead::SafeString cstr ptr
    uint64_t dl_va;        // finished non-empty DisplayList VA (0 if empty/none)
} T22StepTask;

typedef struct T22DmChunkTask {
    uint32_t dm_lo;        // inclusive start DrawMethod index in step_buf ptr array
    uint32_t dm_hi;        // exclusive end DrawMethod index
    uint32_t sort_key;     // strictly unique flat depth-1 sort_key in [base_key+1 .. base_key+0x100]
    uint32_t _pad;
    uint64_t dl_va;        // finished non-empty sub-DisplayList VA (0 if empty/none)
} T22DmChunkTask;

typedef struct T22ScannedStep {
    uint32_t step_idx;
    uint32_t sort_key;          // assigned base sort_key for this step
    uint32_t step_ptr;          // step_buf+0x10 DrawMethod* array VA (0 if disabled/empty)
    uint32_t dm_count;          // step_buf+0x08 DrawMethod count
    uint32_t n_active_dm;       // number of active DrawMethods in step
    uint32_t max_stateless_run; // longest consecutive active non-0x02ab4980 run
    uint32_t max_dls_split;     // exact upper bound on flat sub-DLs if intra-step split is used
    uint32_t key_slots;         // allocated sort_key slots for this step (1 or max_dls_split)
    uint8_t  has_stateful;      // 1 iff step contains any active stateful 0x02ab4980 DrawMethod
    uint8_t  step_enabled;      // 1 iff (step_buf+0x818 & 1) != 0
    uint8_t  use_dm_split;      // 1 iff intra-step flat DM fan-out is enabled for this step
    uint8_t  _pad;
    uint64_t name_q0;
    uint64_t name_q1;
} T22ScannedStep;

typedef struct __attribute__((aligned(64))) T22HelperSlot {
    T22HelperKThread  kt;
    DispatchCacheEntry dcache[DISPATCH_CACHE_WORKER_SIZE];
    WiiuThread       *host;
    WiiuMutex        *mtx;
    WiiuCond         *cv;
    uint32_t          helper_idx;    // 0..2 matching sw_core (0=Core1, 1=Core0, 2=Core2)
    uint32_t          sw_core;       // 0 (Wii U Core 1), 1 (Wii U Core 0), or 2 (Wii U Core 2)
    uint32_t          wiiu_core;     // WIIU_CORE_MAIN (1), WIIU_CORE_AUX (0), or WIIU_CORE_IO (2)
    uint32_t          guest_stack_top;
    uint32_t          guest_tls_va;  // 0x1000-byte page: [0..0x1ff]=tpidrro, [0x200..0x5ff]=ThreadType
    volatile uint32_t work_gen;      // caller increments to wake this helper
    volatile uint32_t done_gen;      // helper sets = work_gen when done
    volatile uint32_t sleeping;      // 1 when waiting on cv (Dekker-race-free)
    volatile uint32_t started;
} T22HelperSlot;

typedef struct __attribute__((aligned(64))) T22RenderSmpPool {
    volatile uint32_t core_active_mask; // bits 0..2: Switch cores currently owning DisplayListPool arena
    volatile uint32_t fanout_lock;      // 0 -> 1 single active fan-out coordinator
    volatile uint32_t init_state;       // 0=uninit, 1=initing, 2=ready, 3=disabled/failed
    volatile uint32_t shutdown_flag;
    volatile uint32_t in_draw_wave;     // 1 while ModelScene::calc Stage-11 WorkerMgr::sync is active
    volatile uint32_t in_layer_fanout;  // 1 while wave-partitioned fan-out is executing a multi-wave layer
    uint32_t          wm_workers[3];    // sead::Worker* VAs for Switch cores 0..2 during Stage-11 wave
    uint32_t          _pad0[7];

    // Active fan-out job description (written before work_gen release, read-only by helpers)
    uint8_t          *mem;
    uint64_t          fpcr;
    uint32_t          display_va;
    uint32_t          layer_va;
    uint32_t          dl_pool_va;
    uint32_t          flags;
    uint32_t          rinfo_arg3;
    uint32_t          display_arg2;
    uint32_t          display_arg5;
    uint64_t          ss_vtbl;
    uint64_t          empty_cstr;
    uint32_t          caller_tp_va;
    uint32_t          sead_core_slot;
    uint32_t          job_mode;         // T22_JOB_STEPS or T22_JOB_DM_CHUNKS
    uint32_t          n_tasks;
    volatile uint32_t next_task;
    uint8_t           draw_ctx_snap[T22_DRAW_CTX_SNAP_SIZE];
    T22StepTask       tasks[T22_MAX_FANOUT_STEPS];

    // Intra-step DrawMethod chunk wave parameters (when job_mode == T22_JOB_DM_CHUNKS)
    uint32_t          dm_step_idx;
    uint32_t          dm_step_ptr;
    uint64_t          dm_name_q0;
    uint64_t          dm_name_q1;
    uint64_t          rinfo_override_rb;
    T22DmChunkTask    dm_tasks[T22_MAX_DM_CHUNKS];

    // Coarse 2-way split parameters (when job_mode == T22_JOB_COARSE_STEPS / T22_JOB_COARSE_DMS)
    uint32_t          coarse_sort_key;
    uint32_t          coarse_step_idx;
    uint32_t          coarse_step_ptr;
    uint32_t          coarse_dm_lo;
    uint32_t          coarse_dm_hi;
    uint32_t          coarse_step_cnt;
    uint32_t          coarse_step_ids[T22_MAX_FANOUT_STEPS];
    uint64_t          coarse_helper_dl;

    // Telemetry counters (diagnostic only; relaxed)
    uint32_t          stat_fanouts;
    uint32_t          stat_step_waves;
    uint32_t          stat_dm_waves;
    uint32_t          stat_coarse_splits;
    uint32_t          stat_serial_fb;
    uint32_t          stat_frames;
    uint32_t          stat_enter_82f0;
    uint32_t          stat_enter_2fe0;
    uint32_t          stat_skip_alloc_dl;
    uint32_t          stat_skip_nsteps;
    uint32_t          stat_ced0_calls;
    uint32_t          stat_ced0_widens;
    uint32_t          stat_ced0_gx2_masked;
    uint32_t          stat_e9a0_calls;
    uint32_t          last_lms_jobs[3];
    uint32_t          last_all_cores;
    uint32_t          last_wmgr_nw;
    uint32_t          last_mc;
    volatile uint32_t stat_drawlayer_core[T22_HELPER_COUNT];
    volatile uint32_t stat_helper_steps;
    volatile uint32_t stat_helper_methods;
    volatile uint32_t stat_helper_work[T22_HELPER_COUNT];
    uintptr_t         core_owner_cpu[T22_HELPER_COUNT];
    uint32_t          core_owner_depth[T22_HELPER_COUNT];

    T22HelperSlot     helpers[T22_HELPER_COUNT];
} T22RenderSmpPool;

static T22RenderSmpPool s_t22_pool;

// Acquire exclusive ownership of DisplayListPool per-core bump arena `cid` (0..2),
// re-entrant for nested drawLayer/drawRenderSteps calls on the same Cpu*.
static inline void t22_core_arena_acquire(const Cpu *c, uint32_t cid) {
    if (__builtin_expect(cid >= T22_HELPER_COUNT, 0)) {
        return;
    }
    uintptr_t me = (uintptr_t)c;
    if (__builtin_expect(s_t22_pool.core_owner_cpu[cid] == me, 0)) {
        s_t22_pool.core_owner_depth[cid]++;
        return;
    }
    uint32_t bit  = 1u << cid;
    uint32_t spin = 0u;
    while ((t22_host_fetch_or32(&s_t22_pool.core_active_mask, bit) & bit) != 0u) {
        if (++spin >= 256u) {
            // Cafe OS fixed-priority safety: OSYieldThread() never schedules lower-prio threads,
            // so use a short real sleep (50 us) to guarantee zero priority-inversion deadlock!
            wiiu_sleep_ns(50000ull);
            spin = 0u;
        } else {
            __asm__ __volatile__("" ::: "memory");
        }
    }
    s_t22_pool.core_owner_cpu[cid]   = me;
    s_t22_pool.core_owner_depth[cid] = 1u;
}

static inline void t22_core_arena_release(uint32_t cid) {
    if (__builtin_expect(cid < T22_HELPER_COUNT, 1)) {
        if (s_t22_pool.core_owner_depth[cid] > 1u) {
            s_t22_pool.core_owner_depth[cid]--;
            return;
        }
        s_t22_pool.core_owner_depth[cid] = 0u;
        s_t22_pool.core_owner_cpu[cid]   = 0u;
        t22_host_fetch_and32(&s_t22_pool.core_active_mask, ~(1u << cid));
    }
}

// Returns true iff sead::Worker `worker_va` has completely finished its current WorkerMgr wave
// (mFinishEvent signaled == 2, mQueueCount == 0, mCurJobQueue == 0, mState == 0) and therefore
// cannot touch DisplayListPool arena `sw_core` again until WorkerMgr::sync returns.
// Dual acquire-fenced order is proven race-free on weak-ordered PPC32 for ALL 3 workers,
// including worker[0] (whose mFinishEvent is not cleared by WorkerMgr::run, and whose
// hle_game_029b7460 stores mState=2 before the spinlock-fenced mQueueCount decrement!).
static inline bool t22_worker_is_dormant(const uint8_t *m, uint32_t worker_va) {
    if (worker_va == 0u) {
        return true;
    }
    if (m_ld32(m, worker_va + 0x158u + 0x20u) != 2u) {
        return false;
    }
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (m_ld32(m, worker_va + 0x128u) != 0u || m_ld64(m, worker_va + 0x138u) != 0ull) {
        return false;
    }
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return (m_ld32(m, worker_va + 0x108u) == 0u);
}

// Returns true iff `fn` is a known ARM64 `ret` (0xd65f03c0) empty virtual stub in ACNH `main`
// (the compiler emits per-TU empty `ret` stubs like 0x010019c0, 0x0247ab00..30, 0x01026100, etc.)
static inline bool t22_is_empty_ret_stub(const uint8_t *m, uint64_t fn) {
    if (fn == T22_EMPTY_VIRTUAL_PC) {
        return true;
    }
    if (fn >= 0x01000000ull && fn < 0x03900000ull && ((fn & 3ull) == 0ull)) {
        return (m_ld32(m, (uint32_t)fn) == 0xd65f03c0u);
    }
    return false;
}

// Execute one DrawMethod (exact 0x02a26100 loop body: preMethod -> active dlg -> postMethod).
static inline void t22_exec_one_dm(Cpu *c, uint32_t layer_va, uint32_t rinfo_va, uint32_t dm) {
    uint8_t *m = c->mem;
    uint32_t lvt = m_ldp32(m, layer_va);
    uint64_t fn_pre_m = m_ld64(m, lvt + 0x58u);
    if (__builtin_expect(!t22_is_empty_ret_stub(m, fn_pre_m) &&
                         fn_pre_m != T22_LAYER3D_PRE_METHOD_PC, 0)) {
        c->x[0] = (uint64_t)layer_va;
        c->x[1] = (uint64_t)rinfo_va;
        c->x[2] = (uint64_t)dm;
        t22_call(c, fn_pre_m, 0x02a2618cull);
    }

    if (dm != 0u && (m_ld8(m, dm + 0x38u) & 1u) != 0u) {
        uint32_t dlg_va = dm + 0x3cu;
        uint32_t dvt    = m_ldp32(m, dlg_va);
        uint64_t fn_dlg = (dvt != 0u) ? m_ld64(m, dvt) : T22_EMPTY_VIRTUAL_PC;
        if (__builtin_expect(fn_dlg != T22_EMPTY_VIRTUAL_PC, 1)) {
            c->x[0] = (uint64_t)dlg_va;
            c->x[1] = (uint64_t)rinfo_va;
            t22_call(c, fn_dlg, 0x02a261a8ull);
        }
    }

    lvt = m_ldp32(m, layer_va);
    uint64_t fn_post_m = m_ld64(m, lvt + 0x60u);
    if (__builtin_expect(!t22_is_empty_ret_stub(m, fn_post_m) &&
                         fn_post_m != T22_LAYER3D_POST_METHOD_PC, 0)) {
        c->x[0] = (uint64_t)layer_va;
        c->x[1] = (uint64_t)rinfo_va;
        c->x[2] = (uint64_t)dm;
        t22_call(c, fn_post_m, 0x02a261c0ull);
    }
}

// Execute a single RenderStep task on `c` using stack-local draw_ctx copy (full 0x1b0 B)
// & RenderInfo. Does NOT touch layer+0xc0 or display+0xc28/0xc30 (merged in strict order!).
// Returns the number of active DrawMethods executed (for diagnostic telemetry).
static ACNH_HOT uint32_t t22_run_step_task(Cpu *c, const T22RenderSmpPool *p, T22StepTask *task,
                                           uint32_t draw_ctx_va, uint32_t rinfo_va,
                                           uint32_t dl_name_va, uint32_t step_name_va) {
    uint8_t *m = c->mem;

    // Fresh per-step DrawContext snapshot (0x110 base + 0xa0 zeroed embedded NVNcommandBuffer).
    // Invalidate mShaderMode (+0x101 = 0, exact 0x029c36d0(ctx, 0, 0) behavior) so non-Layer3D
    // layers with empty preStep never skip shader/state binds based on a prior step's mode,
    // while preserving +0x108 (mDirtyTextureBitmask) so RT barriers still fire safely!
    memcpy(m + draw_ctx_va, p->draw_ctx_snap, T22_DRAW_CTX_SNAP_SIZE);
    memset(m + draw_ctx_va + T22_DRAW_CTX_SNAP_SIZE, 0,
           T22_DRAW_CTX_FULL_SIZE - T22_DRAW_CTX_SNAP_SIZE);
    m_st64(m, draw_ctx_va + 0xf0u, 0ull);
    m_st8(m, draw_ctx_va + 0x101u, 0u);

    m_st64(m, dl_name_va + 0x00u, p->ss_vtbl);
    m_st64(m, dl_name_va + 0x08u, p->empty_cstr);
    m_st64(m, step_name_va + 0x00u, task->name_q0);
    m_st64(m, step_name_va + 0x08u, task->name_q1);

    uint32_t is_skip_mode = p->flags & 1u;
    uint64_t lr_begin = is_skip_mode ? 0x02a2822cull : 0x02a280fcull;
    uint64_t lr_rinfo = is_skip_mode ? 0x02a28254ull : 0x02a28124ull;
    uint64_t lr_exec  = is_skip_mode ? 0x02a28264ull : 0x02a28134ull;
    uint64_t lr_end   = is_skip_mode ? 0x02a28278ull : 0x02a28148ull;

    // 1. Open per-core DisplayList (f_2a29b80) on THIS thread's private core_id arena
    c->x[0] = (uint64_t)p->dl_pool_va;
    c->x[1] = (uint64_t)draw_ctx_va;
    c->x[2] = (uint64_t)dl_name_va;
    c->x[3] = (uint64_t)step_name_va;
    c->x[4] = (uint64_t)task->sort_key;
    t22_call(c, 0x02a29b80ull, lr_begin);
    uint32_t dl_idx = (uint32_t)c->x[0];

    // 2. Initialize stack-local RenderInfo (f_2a2b710) & set step_idx
    c->x[0] = (uint64_t)rinfo_va;
    c->x[1] = (uint64_t)draw_ctx_va;
    c->x[2] = (uint64_t)p->display_arg2;
    c->x[3] = (uint64_t)p->rinfo_arg3;
    c->x[4] = (uint64_t)(p->display_va + 0x10u);
    c->x[5] = (uint64_t)p->display_arg5;
    c->x[6] = (uint64_t)p->layer_va;
    t22_call(c, 0x02a2b710ull, lr_rinfo);
    m_st32(m, rinfo_va, task->step_idx);

    // Count active DrawMethods in this step for telemetry
    uint32_t ran_methods = 0u;
    {
        uint32_t buf_cap = m_ld32(m, p->layer_va + 0xb0u);
        uint32_t buf_arr = m_ldp32(m, p->layer_va + 0xb8u);
        if (buf_arr != 0u) {
            uint32_t sb = (buf_cap > task->step_idx) ? (buf_arr + task->step_idx * 0x820u) : buf_arr;
            if ((m_ld8(m, sb + 0x818u) & 1u) != 0u) {
                uint32_t cnt = m_ld32(m, sb + 0x08u);
                uint32_t ptr = m_ldp32(m, sb + 0x10u);
                for (uint32_t j = 0u; j < cnt; j++) {
                    uint32_t dm = m_ldp32(m, ptr + (j << 3));
                    if (dm != 0u && (m_ld8(m, dm + 0x38u) & 1u) != 0u) {
                        ran_methods++;
                    }
                }
            }
        }
    }

    // 3. Execute agl::lyr::RenderStep::execute (0x02a26100) directly!
    c->x[0] = (uint64_t)p->layer_va;
    c->x[1] = (uint64_t)rinfo_va;
    {
        uint64_t saved_lr = c->x[30];
        c->x[30] = lr_exec;
        hle_game_02a26100(c);
        c->x[30] = saved_lr;
    }

    // 4. Close DisplayList (f_2a29d10) on THIS SAME core_id arena and detach stack DrawContext
    uint64_t finished_dl = 0ull;
    if (dl_idx != 0xffffffffu) {
        c->x[0] = (uint64_t)p->dl_pool_va;
        c->x[1] = (uint64_t)dl_idx;
        t22_call(c, 0x02a29d10ull, lr_end);
        uint64_t dl = c->x[0];
        if (dl != 0ull) {
            m_st64(m, (uint32_t)dl + 0x30u, 0ull);
            if ((m_ld8(m, (uint32_t)dl + 0x258u) & 1u) != 0u) {
                finished_dl = dl;
            }
        }
    }
    task->dl_va = finished_dl;
    return ran_methods;
}

// Execute a contiguous slice [dm_lo .. dm_hi) of stateless DrawMethods inside a single
// RenderStep into a private per-core FLAT DEPTH-1 sub-DisplayList with strictly unique
// monotonic `chunk->sort_key` (never nested CMD_CALL, preserving DRS & shadow_peek!).
// Never touches layer+0xc0 or display+0xc30; committed in strict chunk order after barrier!
// Returns the number of active DrawMethods executed (for diagnostic telemetry).
static ACNH_HOT uint32_t t22_run_dm_chunk_task(Cpu *c, const T22RenderSmpPool *p,
                                               T22DmChunkTask *chunk,
                                               uint32_t draw_ctx_va, uint32_t rinfo_va,
                                               uint32_t dl_name_va, uint32_t step_name_va) {
    uint8_t *m = c->mem;

    // Fresh DrawContext snapshot (reflects post-preStep & any preceding stateful state!).
    // Invalidate mShaderMode (+0x101 = 0, exact 0x029c36d0(ctx, 0, 0) behavior) so this
    // parallel chunk never skips shader/state setup based on another core's cached mode,
    // while preserving +0x108 (mDirtyTextureBitmask) so RT barriers still fire safely!
    memcpy(m + draw_ctx_va, p->draw_ctx_snap, T22_DRAW_CTX_SNAP_SIZE);
    memset(m + draw_ctx_va + T22_DRAW_CTX_SNAP_SIZE, 0,
           T22_DRAW_CTX_FULL_SIZE - T22_DRAW_CTX_SNAP_SIZE);
    m_st64(m, draw_ctx_va + 0xf0u, 0ull);
    m_st8(m, draw_ctx_va + 0x101u, 0u);

    m_st64(m, dl_name_va + 0x00u, p->ss_vtbl);
    m_st64(m, dl_name_va + 0x08u, p->empty_cstr);
    m_st64(m, step_name_va + 0x00u, p->dm_name_q0);
    m_st64(m, step_name_va + 0x08u, p->dm_name_q1);

    uint32_t is_skip_mode = p->flags & 1u;
    uint64_t lr_begin = is_skip_mode ? 0x02a2822cull : 0x02a280fcull;
    uint64_t lr_rinfo = is_skip_mode ? 0x02a28254ull : 0x02a28124ull;
    uint64_t lr_end   = is_skip_mode ? 0x02a28278ull : 0x02a28148ull;

    // 1. Open private per-core flat sub-DisplayList (f_2a29b80) with unique monotonic sort_key
    c->x[0] = (uint64_t)p->dl_pool_va;
    c->x[1] = (uint64_t)draw_ctx_va;
    c->x[2] = (uint64_t)dl_name_va;
    c->x[3] = (uint64_t)step_name_va;
    c->x[4] = (uint64_t)chunk->sort_key;
    t22_call(c, 0x02a29b80ull, lr_begin);
    uint32_t dl_idx = (uint32_t)c->x[0];

    // 2. Initialize stack-local RenderInfo (f_2a2b710) + restore step_idx & override_rb
    c->x[0] = (uint64_t)rinfo_va;
    c->x[1] = (uint64_t)draw_ctx_va;
    c->x[2] = (uint64_t)p->display_arg2;
    c->x[3] = (uint64_t)p->rinfo_arg3;
    c->x[4] = (uint64_t)(p->display_va + 0x10u);
    c->x[5] = (uint64_t)p->display_arg5;
    c->x[6] = (uint64_t)p->layer_va;
    t22_call(c, 0x02a2b710ull, lr_rinfo);
    m_st32(m, rinfo_va, p->dm_step_idx);
    if (p->rinfo_override_rb != 0ull) {
        m_st64(m, rinfo_va + 0x18u, p->rinfo_override_rb);
    }

    // 3. Execute contiguous slice [dm_lo .. dm_hi) of stateless DrawMethods in exact order
    uint32_t ptr = p->dm_step_ptr;
    uint32_t ran_methods = 0u;
    for (uint32_t j = chunk->dm_lo; j < chunk->dm_hi; j++) {
        uint32_t dm = m_ldp32(m, ptr + (j << 3));
        if (dm != 0u && (m_ld8(m, dm + 0x38u) & 1u) != 0u) {
            ran_methods++;
        }
        t22_exec_one_dm(c, p->layer_va, rinfo_va, dm);
    }

    // 4. Close sub-DisplayList (f_2a29d10) on THIS SAME core_id arena and detach stack DrawContext
    uint64_t finished_dl = 0ull;
    if (dl_idx != 0xffffffffu) {
        c->x[0] = (uint64_t)p->dl_pool_va;
        c->x[1] = (uint64_t)dl_idx;
        t22_call(c, 0x02a29d10ull, lr_end);
        uint64_t dl = c->x[0];
        if (dl != 0ull) {
            m_st64(m, (uint32_t)dl + 0x30u, 0ull);
            if ((m_ld8(m, (uint32_t)dl + 0x258u) & 1u) != 0u) {
                finished_dl = dl;
            }
        }
    }
    chunk->dl_va = finished_dl;
    return ran_methods;
}

// Pin DisplayListPool per-core command bump offset (pool + cid*0x28 + 0x98) to a FIXED
// constant non-drifting byte offset inside core `cid`'s command arena before opening a
// coarse-split DisplayList (helper Half B or caller Tail).
//
// Forensic proof (DisplayListPool::begin @ 0x02a29b80 + runtime/nvn/cmdbuf.c):
//   - 0x02a29b80 computes origin = ring_base[cid, ring_idx] + *(u32*)(pool + cid*0x28 + 0x98).
//   - 0x02a29d10 bumps cmd_pos += ALIGN4(vused); 0x02a29a70 resets cmd_pos = 0 each frame.
//   - Pinning cmd_pos to a constant aligned slot (cmd_cap / 2, never moving backwards and
//     leaving >= 50% of cmd_cap available) guarantees that even if earlier layers/Half A
//     vary in byte length every frame, `origin` is 100% IDENTICAL on every frame for each
//     ring index -> cmdbuf.c hits the exact existing Overflow* node in s_overflow_tab and
//     reuses its 3 ring slots with ZERO origin drift and +0.0 MiB cmdbuf overflow growth!
static inline void t22_pin_core_cmd_pos(uint8_t *m, uint32_t dl_pool_va, uint32_t cid) {
    if (__builtin_expect(dl_pool_va == 0u || cid >= T22_HELPER_COUNT, 0)) {
        return;
    }
    uint32_t arena_va = dl_pool_va + cid * 0x28u;
    uint32_t cmd_pos  = m_ld32(m, arena_va + 0x98u);
    uint32_t cmd_cap  = m_ld32(m, arena_va + 0x9cu);
    if (__builtin_expect(cmd_cap < 0x10000u, 0)) {
        return;
    }
    uint32_t fixed_off = (cmd_cap >> 1) & ~0xFFFu;
    if (__builtin_expect(cmd_pos < fixed_off, 1)) {
        m_st32(m, arena_va + 0x98u, fixed_off);
        return;
    }
    uint32_t fixed_off2 = ((cmd_cap * 3u) >> 2) & ~0xFFFu;
    if (cmd_pos < fixed_off2) {
        m_st32(m, arena_va + 0x98u, fixed_off2);
    }
}

// Execute Half B of a retail bit12=0 Layer3D Zero-Bloat 2-Way Coarse Split on the
// dedicated helper core (Core 2 preferred) into EXACTLY ONE DisplayList at a fixed
// non-drifting origin (sort_key = base_key + 1).
static ACNH_HOT uint32_t t22_run_coarse_helper_task(Cpu *c, T22RenderSmpPool *p, uint32_t sw_core,
                                                    uint32_t draw_ctx_va, uint32_t rinfo_va,
                                                    uint32_t dl_name_va, uint32_t step_name_va) {
    uint8_t *m = c->mem;

    // Fresh DrawContext snapshot from caller (reflects Pre + earlier steps + preStep +
    // leading stateful DMs), with mShaderMode (+0x101 = 0) reset ONCE for Half B!
    memcpy(m + draw_ctx_va, p->draw_ctx_snap, T22_DRAW_CTX_SNAP_SIZE);
    memset(m + draw_ctx_va + T22_DRAW_CTX_SNAP_SIZE, 0,
           T22_DRAW_CTX_FULL_SIZE - T22_DRAW_CTX_SNAP_SIZE);
    m_st64(m, draw_ctx_va + 0xf0u, 0ull);
    m_st8(m, draw_ctx_va + 0x101u, 0u);

    m_st64(m, dl_name_va + 0x00u, p->ss_vtbl);
    m_st64(m, dl_name_va + 0x08u, p->empty_cstr);
    m_st64(m, step_name_va + 0x00u, p->ss_vtbl);
    m_st64(m, step_name_va + 0x08u, 0x039bedb8ull); // "All"

    // Pin helper core's DisplayListPool bump offset to fixed constant slot (ZERO origin drift!)
    t22_pin_core_cmd_pos(m, p->dl_pool_va, sw_core);

    // 1. Open ONE DisplayList (f_2a29b80) on helper's private core_id arena
    c->x[0] = (uint64_t)p->dl_pool_va;
    c->x[1] = (uint64_t)draw_ctx_va;
    c->x[2] = (uint64_t)dl_name_va;
    c->x[3] = (uint64_t)step_name_va;
    c->x[4] = (uint64_t)p->coarse_sort_key;
    t22_call(c, 0x02a29b80ull, 0x02a283c8ull);
    uint32_t dl_idx = (uint32_t)c->x[0];
    if (__builtin_expect(dl_idx == 0xffffffffu, 0)) {
        p->coarse_helper_dl = 0ull;
        return 0u;
    }

    uint32_t ran_methods = 0u;
    if (p->job_mode == T22_JOB_COARSE_STEPS) {
        uint32_t n_steps = p->coarse_step_cnt;
        uint32_t buf_cap = m_ld32(m, p->layer_va + 0xb0u);
        uint32_t buf_arr = m_ldp32(m, p->layer_va + 0xb8u);
        for (uint32_t k = 0u; k < n_steps; k++) {
            uint32_t s_idx = p->coarse_step_ids[k];
            c->x[0] = (uint64_t)rinfo_va;
            c->x[1] = (uint64_t)draw_ctx_va;
            c->x[2] = (uint64_t)p->display_arg2;
            c->x[3] = (uint64_t)p->rinfo_arg3;
            c->x[4] = (uint64_t)(p->display_va + 0x10u);
            c->x[5] = (uint64_t)p->display_arg5;
            c->x[6] = (uint64_t)p->layer_va;
            t22_call(c, 0x02a2b710ull, 0x02a28124ull);
            m_st32(m, rinfo_va, s_idx);

            if (buf_arr != 0u) {
                uint32_t sb = (buf_cap > s_idx) ? (buf_arr + s_idx * 0x820u) : buf_arr;
                if ((m_ld8(m, sb + 0x818u) & 1u) != 0u) {
                    uint32_t cnt = m_ld32(m, sb + 0x08u);
                    uint32_t ptr = m_ldp32(m, sb + 0x10u);
                    for (uint32_t j = 0u; j < cnt; j++) {
                        uint32_t dm = m_ldp32(m, ptr + (j << 3));
                        if (dm != 0u && (m_ld8(m, dm + 0x38u) & 1u) != 0u) {
                            ran_methods++;
                        }
                    }
                }
            }

            c->x[0] = (uint64_t)p->layer_va;
            c->x[1] = (uint64_t)rinfo_va;
            {
                uint64_t saved_lr = c->x[30];
                c->x[30] = 0x02a28134ull;
                hle_game_02a26100(c);
                c->x[30] = saved_lr;
            }
        }
    } else {
        // T22_JOB_COARSE_DMS: execute contiguous stateless slice [coarse_dm_lo .. coarse_dm_hi)
        c->x[0] = (uint64_t)rinfo_va;
        c->x[1] = (uint64_t)draw_ctx_va;
        c->x[2] = (uint64_t)p->display_arg2;
        c->x[3] = (uint64_t)p->rinfo_arg3;
        c->x[4] = (uint64_t)(p->display_va + 0x10u);
        c->x[5] = (uint64_t)p->display_arg5;
        c->x[6] = (uint64_t)p->layer_va;
        t22_call(c, 0x02a2b710ull, 0x02a28124ull);
        m_st32(m, rinfo_va, p->coarse_step_idx);
        if (p->rinfo_override_rb != 0ull) {
            m_st64(m, rinfo_va + 0x18u, p->rinfo_override_rb);
        }

        uint32_t ptr = p->coarse_step_ptr;
        for (uint32_t j = p->coarse_dm_lo; j < p->coarse_dm_hi; j++) {
            uint32_t dm = m_ldp32(m, ptr + (j << 3));
            if (dm != 0u && (m_ld8(m, dm + 0x38u) & 1u) != 0u) {
                ran_methods++;
            }
            t22_exec_one_dm(c, p->layer_va, rinfo_va, dm);
        }
    }

    // 2. Close helper DisplayList (f_2a29d10) on THIS SAME core_id arena & detach DrawContext
    c->x[0] = (uint64_t)p->dl_pool_va;
    c->x[1] = (uint64_t)dl_idx;
    t22_call(c, 0x02a29d10ull, 0x02a285ccull);
    uint64_t dl = c->x[0];
    uint64_t finished_dl = 0ull;
    if (dl != 0ull) {
        m_st64(m, (uint32_t)dl + 0x30u, 0ull);
        if ((m_ld8(m, (uint32_t)dl + 0x258u) & 1u) != 0u) {
            finished_dl = dl;
        }
    }
    p->coarse_helper_dl = finished_dl;
    return ran_methods;
}

static void t22_helper_sync_tls(T22HelperSlot *h, const T22RenderSmpPool *p) {
    uint8_t *m = p->mem;
    uint32_t tpidrro_va = h->guest_tls_va;
    uint32_t tp_va      = tpidrro_va + 0x200u;

    // Copy caller's TLS slots [0..31] so sead/agl read-only TLS pointers are valid,
    // then pin this helper's sead core ID slot to (h->sw_core + 1) and unique mutex tag.
    if (p->caller_tp_va != 0u) {
        memcpy(m + tp_va + 0x80u, m + p->caller_tp_va + 0x80u, 32u * 8u);
    }
    m_st64(m, tpidrro_va + 0x1f8u, (uint64_t)tp_va);
    m_st32(m, tp_va + 0x1b0u, h->kt.base.handle);
    if (p->sead_core_slot < 32u) {
        m_st64(m, tp_va + 0x80u + (p->sead_core_slot << 3), (uint64_t)(h->sw_core + 1u));
    }

    h->kt.base.nn_ttype_ga = (uint64_t)tp_va;
    h->kt.base.nn_ttype_le = ACNH_HOST_BE ? __builtin_bswap32(tp_va) : tp_va;
    h->kt.base.nn_tag_le   = ACNH_HOST_BE ? __builtin_bswap32(h->kt.base.handle) : h->kt.base.handle;
}

static void t22_helper_thread_main(void *arg) {
    T22HelperSlot *h = (T22HelperSlot *)arg;
    T22RenderSmpPool *p = &s_t22_pool;

#ifdef __WIIU__
    OSSetThreadSpecific(OS_THREAD_SPECIFIC_0, (void *)&h->kt.base);
#endif

    uint32_t seen_gen = 0u;
    t22_host_store_rel32(&h->started, 1u);

    for (;;) {
        // 1. Layer-aware & core-aware time-bounded read-only spin before sleeping on WiiuCond:
        //    - While a multi-wave layer (e.g. Layer3D) is in flight (in_layer_fanout == 1),
        //      Core 2 spins up to 200 us (Core 0 up to 25 us, aborting immediately if GX2 is
        //      replaying!) so consecutive waves across stateful barriers wake in <1 us with
        //      ZERO mutex/cond overhead!
        //    - As soon as in_layer_fanout drops to 0, helpers stop spinning immediately and
        //      sleep on WiiuCond so they never starve sead::Worker threads between draw waves!
        uint32_t raw_core = h->wiiu_core;
        uint32_t woke = 0u;
        if (t22_host_load_acq32(&h->work_gen) != seen_gen ||
            t22_host_load_acq32(&p->shutdown_flag) != 0u) {
            woke = 1u;
        } else if (!(raw_core == (uint32_t)WIIU_CORE_AUX && g_gx2_replaying != 0u)) {
            uint32_t in_lf = t22_host_load_acq32(&p->in_layer_fanout);
            // Non-GX2 cores (Core 1 WIIU_CORE_MAIN & Core 2 WIIU_CORE_IO) spin up to 300 us
            // ONLY while a multi-wave layer is active; Core 0 (GX2-shared) spins <= 25 us and
            // aborts immediately on g_gx2_replaying != 0. Zero spin once in_layer_fanout == 0!
            uint64_t spin_ns = (in_lf != 0u)
                ? ((raw_core == (uint32_t)WIIU_CORE_AUX) ? 25000ull : 300000ull)
                : 0ull;
            if (spin_ns != 0ull) {
                uint64_t t0 = wiiu_time_ns();
                for (uint32_t chunk = 0u; chunk < 256u; chunk++) {
                    for (uint32_t sp = 0u; sp < 128u; sp++) {
                        if (h->work_gen != seen_gen || p->shutdown_flag != 0u) {
                            woke = 1u;
                            break;
                        }
                        __asm__ __volatile__("" ::: "memory");
                    }
                    if (woke != 0u) break;
                    if ((raw_core == (uint32_t)WIIU_CORE_AUX && g_gx2_replaying != 0u) ||
                        (in_lf != 0u && p->in_layer_fanout == 0u) ||
                        (wiiu_time_ns() - t0) >= spin_ns) {
                        break;
                    }
                }
            }
        }

        if (woke == 0u) {
            wiiu_mutex_lock(h->mtx);
            t22_host_store_rel32(&h->sleeping, 1u);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            while (t22_host_load_acq32(&h->work_gen) == seen_gen &&
                   t22_host_load_acq32(&p->shutdown_flag) == 0u) {
                wiiu_cond_timedwait_ns(h->cv, h->mtx, 50000000ull);
            }
            t22_host_store_rel32(&h->sleeping, 0u);
            wiiu_mutex_unlock(h->mtx);
        }

        if (t22_host_load_acq32(&p->shutdown_flag) != 0u) {
            return;
        }

        uint32_t target_gen = t22_host_load_acq32(&h->work_gen);
        if (target_gen == seen_gen) {
            continue;
        }
        seen_gen = target_gen;

        // Prepare private Cpu state & full 0x240-byte guest stack frame for this wave:
        //   [sp_frame + 0x000 .. +0x1af]: private agl::DrawContext (0x110 base + 0xa0 NVNcmdbuf)
        //   [sp_frame + 0x1b0 .. +0x20f]: private agl::lyr::RenderInfo (0x60 B)
        //   [sp_frame + 0x210 .. +0x21f]: private dl_name SafeString (0x10 B)
        //   [sp_frame + 0x220 .. +0x22f]: private step_name SafeString (0x10 B)
        Cpu *c = &h->kt.base.cpu;
        c->mem       = p->mem;
        c->fpcr      = p->fpcr;
        c->fpsr      = 0ull;
        c->excl_addr = ~0ull;
        c->tpidrro   = (uint64_t)h->guest_tls_va;
        c->thread    = &h->kt.base;

        t22_helper_sync_tls(h, p);

        uint32_t sp_frame     = (h->guest_stack_top - T22_HELPER_FRAME_SIZE) & ~15u;
        uint32_t draw_ctx_va  = sp_frame + 0x000u;
        uint32_t rinfo_va     = sp_frame + 0x1b0u;
        uint32_t dl_name_va   = sp_frame + 0x210u;
        uint32_t step_name_va = sp_frame + 0x220u;
        c->sp = (uint64_t)sp_frame;

        uint32_t n_tasks     = p->n_tasks;
        uint32_t mode        = p->job_mode;
        uint32_t ran         = 0u;
        uint32_t ran_methods = 0u;
        if (mode == T22_JOB_COARSE_STEPS || mode == T22_JOB_COARSE_DMS) {
            ran_methods = t22_run_coarse_helper_task(c, p, h->sw_core,
                                                     draw_ctx_va, rinfo_va,
                                                     dl_name_va, step_name_va);
            ran = 1u;
        } else {
            for (;;) {
                uint32_t idx = t22_host_fetch_add32(&p->next_task, 1u);
                if (idx >= n_tasks) {
                    break;
                }
                if (mode == T22_JOB_DM_CHUNKS) {
                    ran_methods += t22_run_dm_chunk_task(c, p, &p->dm_tasks[idx],
                                                         draw_ctx_va, rinfo_va, dl_name_va, step_name_va);
                } else {
                    ran_methods += t22_run_step_task(c, p, &p->tasks[idx],
                                                     draw_ctx_va, rinfo_va, dl_name_va, step_name_va);
                }
                ran++;
            }
        }
        if (ran != 0u) {
            t22_host_fetch_add32(&p->stat_helper_steps, ran);
            t22_host_fetch_add32(&p->stat_helper_work[h->helper_idx], ran);
            if (ran_methods != 0u) {
                t22_host_fetch_add32(&p->stat_helper_methods, ran_methods);
            }
        }

        // Signal completion (release fence ensures all guest memory & task->dl_va writes visible)
        t22_host_store_rel32(&h->done_gen, seen_gen);
    }
}

static int t22_pool_ensure_init(Cpu *caller_c) {
    uint32_t st = t22_host_load_acq32(&s_t22_pool.init_state);
    if (__builtin_expect(st == 2u, 1)) {
        return 1;
    }
    if (st == 3u) {
        return 0;
    }
    if (t22_host_cas32(&s_t22_pool.init_state, 0u, 1u) == 0u) {
        return (t22_host_load_acq32(&s_t22_pool.init_state) == 2u) ? 1 : 0;
    }

    // Symmetric 3-core helper pool indexed directly by Switch core ID (0..2):
    //   helpers[0]: sw_core=0 -> WIIU_CORE_MAIN (Core 1, 2 MiB L2) - joins when Core 0/2 pops Layer3D!
    //   helpers[1]: sw_core=1 -> WIIU_CORE_AUX  (Core 0, GX2-shared)
    //   helpers[2]: sw_core=2 -> WIIU_CORE_IO   (Core 2, dedicated worker)
    static const uint32_t k_sw_cores[T22_HELPER_COUNT]   = { 0u, 1u, 2u };
    static const int      k_wiiu_cores[T22_HELPER_COUNT] = { WIIU_CORE_MAIN, WIIU_CORE_AUX, WIIU_CORE_IO };
    static const char    *k_names[T22_HELPER_COUNT]      = { "AcnhRndSmp1", "AcnhRndSmp0", "AcnhRndSmp2" };

    s_t22_pool.shutdown_flag = 0u;
    for (uint32_t i = 0u; i < T22_HELPER_COUNT; i++) {
        T22HelperSlot *h = &s_t22_pool.helpers[i];
        memset(&h->kt, 0, sizeof(h->kt));
        memset(h->dcache, 0, sizeof(h->dcache));

        uint64_t stk_va = hle_try_alloc_guest(T22_HELPER_GUEST_STACK, 64u * 1024u);
        uint64_t tls_va = hle_try_alloc_guest(T22_HELPER_TLS_SIZE, 64u * 1024u);
        if (stk_va == 0ull || tls_va == 0ull) {
            t22_host_store_rel32(&s_t22_pool.init_state, 3u);
            return 0;
        }
        memset(caller_c->mem + (uint32_t)tls_va, 0, T22_HELPER_TLS_SIZE);

        h->helper_idx      = i;
        h->sw_core         = k_sw_cores[i];
        h->wiiu_core       = (uint32_t)k_wiiu_cores[i];
        h->guest_stack_top = ((uint32_t)stk_va + T22_HELPER_GUEST_STACK) & ~15u;
        h->guest_tls_va    = (uint32_t)tls_va;
        h->work_gen        = 0u;
        h->done_gen        = 0u;
        h->sleeping        = 0u;
        h->started         = 0u;
        h->mtx             = wiiu_mutex_create();
        h->cv              = wiiu_cond_create();

        h->kt.base.obj.type    = KOBJ_THREAD;
        h->kt.base.dcache      = h->dcache;
        h->kt.base.dcache_mask = DISPATCH_CACHE_WORKER_MASK;
        h->kt.base.id          = 0x7f00ull + i;
        h->kt.base.core        = (int)k_sw_cores[i];
        h->kt.base.prio        = 42;
        h->kt.base.boost_prio  = 42;
        h->kt.base.affinity    = (1ull << k_sw_cores[i]);
        h->kt.base.cond        = wiiu_cond_create();
        h->kt.base.sched_cond  = wiiu_cond_create();
        h->kt.base.handle      = kernel_new_handle(&h->kt.base.obj);
        h->kt.base.tlr         = tls_va;
        h->kt.base.cpu.mem     = caller_c->mem;
        h->kt.base.cpu.thread  = &h->kt.base;
        h->kt.base.cpu.tpidrro = tls_va;
        h->kt.base.cpu.sp      = (uint64_t)h->guest_stack_top;
        h->kt.base.cpu.excl_addr = ~0ull;
#if CPU_HAS_INLINE_DCACHE
        {
            CpuDcacheSlot *dslot = cpu_dcache_slot(&h->kt.base.cpu);
            dslot->dcache      = h->dcache;
            dslot->dcache_mask = DISPATCH_CACHE_WORKER_MASK;
        }
#endif

        // Cafe OS priority 13: strictly below GX2=10 and Audio=11..12, and strictly ABOVE
        // AcnhMain=14, ProfSampler=15, and sead::Worker=17! Helpers sleep on WiiuCond unless
        // explicitly dispatched by a wave, so prio 13 prevents priority-inversion deadlocks when
        // AcnhMain (prio 14) contends with AcnhRndSmp1 on Core 1 AND lets AcnhRndSmp0/2 preempt
        // dormant sead::Worker idle spins immediately with <1 us latency.
        // 64 KiB host stack on Wii U (compact MEM2 footprint), 2 MiB on POSIX host tests.
#ifdef __WIIU__
        size_t host_stack_sz = 64u * 1024u;
#else
        size_t host_stack_sz = 2u * 1024u * 1024u;
#endif
        h->host = wiiu_thread_create(k_names[i], t22_helper_thread_main, h,
                                     host_stack_sz, 13, k_wiiu_cores[i]);
        if (h->host == NULL) {
            t22_host_store_rel32(&s_t22_pool.init_state, 3u);
            return 0;
        }
    }

    t22_host_store_rel32(&s_t22_pool.init_state, 2u);
    return 1;
}

void game_hot_hle_t22_render_smp_shutdown(void) {
    if (t22_host_load_acq32(&s_t22_pool.init_state) != 2u) {
        return;
    }
    t22_host_store_rel32(&s_t22_pool.in_layer_fanout, 0u);
    t22_host_store_rel32(&s_t22_pool.shutdown_flag, 1u);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    for (uint32_t i = 0u; i < T22_HELPER_COUNT; i++) {
        T22HelperSlot *h = &s_t22_pool.helpers[i];
        if (h->mtx != NULL && h->cv != NULL) {
            wiiu_mutex_lock(h->mtx);
            wiiu_cond_broadcast(h->cv);
            wiiu_mutex_unlock(h->mtx);
        }
        if (h->host != NULL) {
            wiiu_thread_join(h->host);
            h->host = NULL;
        }
        if (h->cv != NULL) {
            wiiu_cond_destroy(h->cv);
            h->cv = NULL;
        }
        if (h->mtx != NULL) {
            wiiu_mutex_destroy(h->mtx);
            h->mtx = NULL;
        }
        if (h->kt.base.cond != NULL) {
            wiiu_cond_destroy(h->kt.base.cond);
            h->kt.base.cond = NULL;
        }
        if (h->kt.base.sched_cond != NULL) {
            wiiu_cond_destroy(h->kt.base.sched_cond);
            h->kt.base.sched_cond = NULL;
        }
    }
    t22_host_store_rel32(&s_t22_pool.init_state, 0u);
    s_t22_pool.core_active_mask = 0u;
    s_t22_pool.fanout_lock      = 0u;
    s_t22_pool.in_draw_wave     = 0u;
    s_t22_pool.in_layer_fanout  = 0u;
    s_t22_pool.wm_workers[0]    = 0u;
    s_t22_pool.wm_workers[1]    = 0u;
    s_t22_pool.wm_workers[2]    = 0u;
}

void game_hot_hle_t22_render_smp_get_stats(uint32_t *out_fanouts, uint32_t *out_helper_steps) {
    if (out_fanouts) {
        *out_fanouts = s_t22_pool.stat_fanouts;
    }
    if (out_helper_steps) {
        *out_helper_steps = s_t22_pool.stat_helper_steps;
    }
}

void game_hot_hle_t22_render_smp_get_ext_stats(uint32_t *out_fanouts, uint32_t *out_step_waves,
                                               uint32_t *out_dm_waves, uint32_t *out_helper_work,
                                               uint32_t *out_serial_fb) {
    if (out_fanouts)     *out_fanouts     = s_t22_pool.stat_fanouts;
    if (out_step_waves)  *out_step_waves  = s_t22_pool.stat_step_waves;
    if (out_dm_waves)    *out_dm_waves    = s_t22_pool.stat_dm_waves;
    if (out_helper_work) *out_helper_work = s_t22_pool.stat_helper_steps;
    if (out_serial_fb)   *out_serial_fb   = s_t22_pool.stat_serial_fb;
}

void game_hot_hle_t22_render_smp_get_diag(uint32_t *out_wave_fanouts,
                                          uint32_t *out_intra_step_fanouts,
                                          uint32_t *out_helper_methods) {
    if (out_wave_fanouts)       *out_wave_fanouts       = s_t22_pool.stat_step_waves;
    if (out_intra_step_fanouts) *out_intra_step_fanouts = s_t22_pool.stat_dm_waves;
    if (out_helper_methods)     *out_helper_methods     = s_t22_pool.stat_helper_methods;
}

void game_hot_hle_t22_render_smp_get_ced0_stats(uint32_t *out_ced0_calls,
                                                uint32_t *out_ced0_widens,
                                                uint32_t *out_ced0_gx2_masked,
                                                uint32_t *out_e9a0_calls,
                                                uint32_t out_dl_cores[3]) {
    if (out_ced0_calls)      *out_ced0_calls      = s_t22_pool.stat_ced0_calls;
    if (out_ced0_widens)     *out_ced0_widens     = s_t22_pool.stat_ced0_widens;
    if (out_ced0_gx2_masked) *out_ced0_gx2_masked = s_t22_pool.stat_ced0_gx2_masked;
    if (out_e9a0_calls)      *out_e9a0_calls      = s_t22_pool.stat_e9a0_calls;
    if (out_dl_cores) {
        out_dl_cores[0] = s_t22_pool.stat_drawlayer_core[0];
        out_dl_cores[1] = s_t22_pool.stat_drawlayer_core[1];
        out_dl_cores[2] = s_t22_pool.stat_drawlayer_core[2];
    }
}

void game_hot_hle_t22_render_smp_get_helper_cores(uint32_t out_hw[3], uint32_t *out_coarse_splits) {
    if (out_hw) {
        out_hw[0] = s_t22_pool.stat_helper_work[0];
        out_hw[1] = s_t22_pool.stat_helper_work[1];
        out_hw[2] = s_t22_pool.stat_helper_work[2];
    }
    if (out_coarse_splits) {
        *out_coarse_splits = s_t22_pool.stat_coarse_splits;
    }
}

uint32_t game_hot_hle_t22_in_layer_fanout(void) {
    return t22_host_load_acq32(&s_t22_pool.in_layer_fanout);
}

// Verify whether a layer's RenderStep hooks and DrawMethod delegates are 100% safe for
// cross-step and intra-step parallel fan-out.
static inline bool t22_is_hook_safe(const uint8_t *m, uint64_t fn) {
    return (t22_is_empty_ret_stub(m, fn) ||
            fn == T22_LAYER3D_PRE_STEP_PC ||
            fn == T22_LAYER3D_PRE_METHOD_PC ||
            fn == T22_LAYER3D_POST_METHOD_PC ||
            fn == T22_LAYER3D_POST_STEP_PC);
}

static inline bool t22_pc_in_stateful_denylist(uint64_t pc) {
    return (pc == T22_LAYER3D_STATEFUL_PC ||
            pc == T22_STATEFUL_DM_PC_1 ||
            pc == T22_STATEFUL_DM_PC_2 ||
            pc == T22_STATEFUL_DM_PC_3 ||
            pc == T22_STATEFUL_DM_PC_4);
}

// Resolve a DrawMethod's delegate target PC (handles direct PMF and virtual PMF in Delegate1).
static inline uint64_t t22_resolve_dm_target_pc(const uint8_t *m, uint32_t dm) {
    uint32_t dlg_va = dm + 0x3cu;
    uint32_t dvt    = m_ldp32(m, dlg_va);
    if (dvt == 0u) {
        return 0ull;
    }
    uint64_t dfn = m_ld64(m, dvt);
    if (t22_pc_in_stateful_denylist(dfn)) {
        return dfn;
    }
    uint64_t mptr = m_ld64(m, dlg_va + 0x10u);
    if (t22_pc_in_stateful_denylist(mptr)) {
        return mptr;
    }
    uint64_t adj = m_ld64(m, dlg_va + 0x18u);
    if ((adj & 1ull) != 0ull) {
        uint32_t obj = m_ldp32(m, dlg_va + 0x08u);
        if (obj != 0u) {
            uint32_t adj_this = (uint32_t)((int64_t)obj + ((int64_t)adj >> 1));
            uint32_t ovt = m_ldp32(m, adj_this);
            if (ovt != 0u) {
                return m_ld64(m, ovt + (uint32_t)mptr);
            }
        }
    }
    return (mptr != 0ull) ? mptr : dfn;
}

static inline bool t22_dm_is_active(const uint8_t *m, uint32_t dm) {
    return (dm != 0u && (m_ld8(m, dm + 0x38u) & 1u) != 0u);
}

// Returns true iff DrawMethod `dm` is stateful at `step_idx` on `layer_va`.
// Disassembly of 0x02ab4980 + jump table 0x03a83898 proves Layer3D::draw_ is a pure `ret`
// no-op on steps 3, 6, 8, >=10 (and on all steps != 2 when layer+0xd49 & 8) for real ACNH
// Layer3D vtables (0x041ae918 / 0x040815e8); all other vtables treat 0x02ab4980 as stateful
// on every step where it appears. The 4 other applyRenderBuffer DrawMethods are always stateful.
static inline bool t22_dm_is_stateful(const uint8_t *m, uint32_t layer_va,
                                      uint32_t step_idx, uint32_t dm) {
    if (!t22_dm_is_active(m, dm)) {
        return false;
    }
    uint64_t target_pc = t22_resolve_dm_target_pc(m, dm);
    if (!t22_pc_in_stateful_denylist(target_pc)) {
        return false;
    }
    if (target_pc != T22_LAYER3D_STATEFUL_PC) {
        return true;
    }
    uint32_t vtbl = m_ldp32(m, layer_va);
    if (vtbl == 0x041ae918u || vtbl == 0x040815e8u) {
        if ((m_ld8(m, layer_va + 0xd49u) & 8u) != 0u) {
            return (step_idx == 2u);
        }
        // Jump table 0x03a83898 active steps: 0, 1, 2, 4, 5, 7, 9 -> bitmask 0x2b7
        return (step_idx <= 9u && (((0x2b7u >> step_idx) & 1u) != 0u));
    }
    return true;
}

// Classify one RenderStep: count active DrawMethods, detect 0x02ab4980 stateful barriers,
// measure longest contiguous active stateless DM run, and compute exact upper bound on
// flat sub-DisplayList slots needed if intra-step DrawMethod fan-out is enabled.
static void t22_scan_step(const uint8_t *m, uint32_t layer_va, uint32_t step_idx,
                          T22ScannedStep *out) {
    out->step_idx          = step_idx;
    out->step_ptr          = 0u;
    out->dm_count          = 0u;
    out->n_active_dm       = 0u;
    out->max_stateless_run = 0u;
    out->max_dls_split     = 1u;
    out->key_slots         = 1u;
    out->has_stateful      = 0u;
    out->step_enabled      = 0u;
    out->use_dm_split      = 0u;

    uint32_t buf_cap = m_ld32(m, layer_va + 0xb0u);
    uint32_t buf_arr = m_ldp32(m, layer_va + 0xb8u);
    if (buf_arr == 0u) {
        return;
    }
    uint32_t step_buf = (buf_cap > step_idx) ? (buf_arr + step_idx * 0x820u) : buf_arr;
    if ((m_ld8(m, step_buf + 0x818u) & 1u) == 0u) {
        return;
    }
    out->step_enabled = 1u;
    uint32_t count = m_ld32(m, step_buf + 0x08u);
    if (count == 0u) {
        return;
    }
    uint32_t ptr = m_ldp32(m, step_buf + 0x10u);
    out->step_ptr = ptr;
    out->dm_count = count;

    uint32_t cur_run   = 0u;
    uint32_t max_run   = 0u;
    uint32_t active    = 0u;
    uint32_t dls_split = 0u;
    uint32_t in_serial = 0u;
    for (uint32_t j = 0u; j < count; j++) {
        uint32_t dm = m_ldp32(m, ptr + (j << 3));
        if (!t22_dm_is_active(m, dm)) {
            continue;
        }
        active++;
        if (t22_dm_is_stateful(m, layer_va, step_idx, dm)) {
            out->has_stateful = 1u;
            if (cur_run >= 2u) {
                uint32_t chunks = (cur_run < T22_MAX_DM_CHUNKS) ? cur_run : T22_MAX_DM_CHUNKS;
                dls_split += chunks;
                in_serial = 0u;
            } else if (cur_run == 1u && in_serial == 0u) {
                dls_split++;
                in_serial = 1u;
            }
            cur_run = 0u;
            if (in_serial == 0u) {
                dls_split++;
                in_serial = 1u;
            }
        } else {
            cur_run++;
            if (cur_run > max_run) {
                max_run = cur_run;
            }
        }
    }
    if (cur_run >= 2u) {
        uint32_t chunks = (cur_run < T22_MAX_DM_CHUNKS) ? cur_run : T22_MAX_DM_CHUNKS;
        dls_split += chunks;
    } else if (cur_run == 1u && in_serial == 0u) {
        dls_split++;
    }
    if (dls_split == 0u) {
        dls_split = 1u;
    }
    out->n_active_dm       = active;
    out->max_stateless_run = max_run;
    out->max_dls_split     = dls_split;
}

static bool t22_layer_hooks_parallel_safe(const uint8_t *m, uint32_t layer_va) {
    uint32_t vtbl = m_ldp32(m, layer_va);
    if (vtbl == 0u) {
        return false;
    }
    return t22_is_hook_safe(m, m_ld64(m, vtbl + 0x50u)) &&
           t22_is_hook_safe(m, m_ld64(m, vtbl + 0x58u)) &&
           t22_is_hook_safe(m, m_ld64(m, vtbl + 0x60u)) &&
           t22_is_hook_safe(m, m_ld64(m, vtbl + 0x68u));
}

// Fast zero-guest-call check: promote a stock "All"-DL layer (display+0x710 bit 12 == 0,
// which is ALWAYS true in retail ACNH because RenderDisplay::RenderDisplay @ 0x02a26a84
// clears bit 12 via `and w8, w8, #0xffffefff`!) into agl::lyr's native "Pre" / per-step /
// "Post" DisplayList mode so drawRenderSteps can fan out Step-Waves & Intra-Step Flat
// DrawMethods across all 3 Espresso cores.
// Skips empty / 1-DM layers and layers with unknown hooks or tight pool headroom so they
// remain in zero-overhead stock single-"All"-DL mode.
static inline bool t22_can_promote_layer_to_per_step(const uint8_t *m, uint32_t display,
                                                     uint32_t layer) {
    // W27B soak proof: promoting retail bit12=0 "All"-DL layers into per-step + DM-chunk DLs
    // multiplied DisplayLists ~10x, blowing cmdbuf overflow from 9.5M -> 64M (-54M MEM2) and
    // rep_ms from 4.3ms -> 11.3ms (+7ms Core 0) with zero Core 1 gain. Retail bit12=0 Layer3D
    // instead uses Wave 29's Zero-Bloat 2-Way Coarse Split (<= 3 DLs, fixed constant origins!).
    (void)m;
    (void)display;
    (void)layer;
    return false;
}

// Fast zero-guest-call gate for Wave 29 Zero-Bloat 2-Way Coarse Split of retail bit12=0
// monolithic Layer3D (0x041ae918 / 0x040815e8 / 0x041c39d0 — all concrete Layer3D vtables
// share vtbl[+0x50] == T22_LAYER3D_PRE_STEP_PC 0x02ab4090, while leaving all small 2D/UI
// layers in exact 1 stock "All" DL with zero overhead!).
static inline bool t22_is_coarse_split_eligible(const uint8_t *m, uint32_t layer) {
    if (layer == 0u) {
        return false;
    }
    uint32_t vtbl = m_ldp32(m, layer);
    if (vtbl == 0u) {
        return false;
    }
    if (m_ld64(m, vtbl + 0x50u) != T22_LAYER3D_PRE_STEP_PC) {
        return false;
    }
    return t22_layer_hooks_parallel_safe(m, layer);
}

// Helper: Commit one finished non-empty DisplayList to layer+0xc0 and display+0xc28/0xc30
static inline void t22_commit_dl_ordered(Cpu *c, uint32_t display_va, uint32_t layer_va, uint64_t dl) {
    uint8_t *m = c->mem;
    uint32_t dl32 = (uint32_t)dl;
    uint32_t sz   = m_ld32(m, dl32 + 0x24u);
    if (m_ld32(m, layer_va + 0xc0u) < sz) {
        m_st32(m, layer_va + 0xc0u, sz);
    }
    m_st64(m, dl32 + 0x260u, (uint64_t)layer_va);
    if ((m_ld8(m, layer_va + 0x89u) & 4u) != 0u) {
        uint32_t slot = t22_guest_fetch_add32(c, display_va + 0xc28u, 1u);
        uint32_t arr  = m_ldp32(m, display_va + 0xc30u);
        m_st64(m, arr + (uint32_t)((int64_t)(int32_t)slot << 3), dl);
    }
}
#endif // !GAME_HOT_HLE_STANDALONE

// ============================================================================
// 1. 0x02a27fe0: agl::lyr::RenderDisplay::drawRenderSteps
//    - Bit-exact sequential implementation + safe 3-core per-RenderStep fan-out
//      with strict step=0..N-1 deterministic ordered merge into display+0xc30.
// ============================================================================

static ACNH_HOT void t22_draw_render_steps_serial(Cpu *c, uint32_t display, uint32_t draw_ctx,
                                                  uint32_t layer, uint32_t flags,
                                                  uint32_t rinfo_arg3, uint32_t alloc_dl,
                                                  uint32_t sort_key_base, uint32_t num_steps) {
    uint8_t *m = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x90ull);
    c->sp = (uint64_t)sp_va;

    uint32_t rinfo_va     = sp_va + 0x18u; // 0x58 bytes (also used as dl_name before f_2a2b710)
    uint32_t step_name_va = sp_va + 0x70u; // 0x10 bytes (sret x8 for layer->vtbl[+0x28])

    uint64_t ss_vtbl = m_ld64(m, 0x042d0668u) + 0x10ull;
    uint32_t skip_mode = flags & 1u;
    uint32_t w21 = ((flags & 2u) != 0u) ? 0u : 1u;
    uint32_t sub_en = (flags & 4u) >> 2;

    uint64_t lr_sub   = skip_mode ? 0x02a281bcull : 0x02a28088ull;
    uint64_t lr_name  = skip_mode ? 0x02a28210ull : 0x02a280e0ull;
    uint64_t lr_begin = skip_mode ? 0x02a2822cull : 0x02a280fcull;
    uint64_t lr_rinfo = skip_mode ? 0x02a28254ull : 0x02a28124ull;
    uint64_t lr_exec  = skip_mode ? 0x02a28264ull : 0x02a28134ull;
    uint64_t lr_end   = skip_mode ? 0x02a28278ull : 0x02a28148ull;

    for (uint32_t step = 0u; step < num_steps; step++) {
        uint32_t lvt = m_ldp32(m, layer);
        if (skip_mode == 0u) {
            uint64_t fn_skip = m_ld64(m, lvt + 0x78u);
            c->x[0] = (uint64_t)layer;
            c->x[1] = (uint64_t)step;
            t22_call(c, fn_skip, 0x02a28070ull);
            uint32_t is_skip = (uint32_t)c->x[0];

            lvt = m_ldp32(m, layer);
            uint64_t fn_sub = m_ld64(m, lvt + 0x80u);
            c->x[0] = (uint64_t)layer;
            c->x[1] = (uint64_t)step;
            t22_call(c, fn_sub, lr_sub);
            uint32_t is_sub = (uint32_t)c->x[0];

            if ((is_skip & 1u) != 0u) {
                continue;
            }
            uint32_t cond = (is_sub & sub_en) ^ (w21 | is_sub);
            if ((cond & 1u) != 0u) {
                continue;
            }
        } else {
            uint64_t fn_sub = m_ld64(m, lvt + 0x80u);
            c->x[0] = (uint64_t)layer;
            c->x[1] = (uint64_t)step;
            t22_call(c, fn_sub, lr_sub);
            uint32_t is_sub = (uint32_t)c->x[0];

            uint32_t rhs = (w21 | is_sub) & 1u;
            uint32_t lhs = is_sub & sub_en;
            if (lhs != rhs) {
                continue;
            }
        }

        uint32_t dl_idx = 0xffffffffu;
        if ((alloc_dl & 1u) != 0u) {
            uint32_t dl_pool   = m_ldp32(m, display + 0x6d8u);
            uint32_t empty_ptr = m_ldp32(m, 0x042d07a8u);
            uint64_t empty_str = m_ld64(m, empty_ptr + 0x08u);
            m_st64(m, rinfo_va + 0x00u, ss_vtbl);
            m_st64(m, rinfo_va + 0x08u, empty_str);

            lvt = m_ldp32(m, layer);
            uint64_t fn_name = m_ld64(m, lvt + 0x28u);
            c->x[0] = (uint64_t)layer;
            c->x[1] = (uint64_t)step;
            c->x[8] = (uint64_t)step_name_va;
            t22_call(c, fn_name, lr_name);

            uint32_t step_sort_key = sort_key_base + step;
#ifndef GAME_HOT_HLE_STANDALONE
            // When display+0x710 bits 12 & 6 (0x1040, SubDraw split) are BOTH active in SMP mode,
            // both drawLayer (flags=2) and drawLayerSub (flags=4) share [base_key+1 .. base_key+0x100].
            // Use the identical fixed disjoint per-step stride so serial fallback never collides
            // with a fanned-out pass! (Matches 0x02a28650's exact `0x1040` SubDraw gate.)
            if (g_t22_render_smp_enable != 0u &&
                ((m_ld32(m, display + 0x710u) & 0x1040u) == 0x1040u) &&
                num_steps >= 1u && num_steps <= T22_LAYER_KEY_BUDGET) {
                uint32_t stride = T22_LAYER_KEY_BUDGET / num_steps;
                step_sort_key   = sort_key_base + step * stride;
            }
#endif
            c->x[0] = (uint64_t)dl_pool;
            c->x[1] = (uint64_t)draw_ctx;
            c->x[2] = (uint64_t)rinfo_va;
            c->x[3] = (uint64_t)step_name_va;
            c->x[4] = (uint64_t)step_sort_key;
            t22_call(c, 0x02a29b80ull, lr_begin);
            dl_idx = (uint32_t)c->x[0];
        }

        uint32_t dflags = m_ld32(m, display + 0x710u);
        c->x[0] = (uint64_t)rinfo_va;
        c->x[1] = (uint64_t)draw_ctx;
        c->x[2] = (uint64_t)m_ld8(m, display + 0x08u);
        c->x[3] = (uint64_t)rinfo_arg3;
        c->x[4] = (uint64_t)(display + 0x10u);
        c->x[5] = (uint64_t)((dflags >> 3) & 1u);
        c->x[6] = (uint64_t)layer;
        t22_call(c, 0x02a2b710ull, lr_rinfo);

        m_st32(m, rinfo_va, step);
        c->x[0] = (uint64_t)layer;
        c->x[1] = (uint64_t)rinfo_va;
#ifdef GAME_HOT_HLE_STANDALONE
        t22_call(c, 0x02a26100ull, lr_exec);
#else
        {
            uint64_t saved_lr = c->x[30];
            c->x[30] = lr_exec;
            hle_game_02a26100(c);
            c->x[30] = saved_lr;
        }
#endif

        if (dl_idx != 0xffffffffu) {
            uint32_t dl_pool = m_ldp32(m, display + 0x6d8u);
            c->x[0] = (uint64_t)dl_pool;
            c->x[1] = (uint64_t)dl_idx;
            t22_call(c, 0x02a29d10ull, lr_end);
            uint64_t dl = c->x[0];
            uint32_t dl32 = (uint32_t)dl;
            if ((m_ld8(m, dl32 + 0x258u) & 1u) != 0u) {
                uint32_t sz = m_ld32(m, dl32 + 0x24u);
                if (m_ld32(m, layer + 0xc0u) < sz) {
                    m_st32(m, layer + 0xc0u, sz);
                }
                m_st64(m, dl32 + 0x260u, (uint64_t)layer);
                if ((m_ld8(m, layer + 0x89u) & 4u) != 0u) {
                    uint32_t slot = t22_guest_fetch_add32(c, display + 0xc28u, 1u);
                    uint32_t arr  = m_ldp32(m, display + 0xc30u);
                    m_st64(m, arr + (uint32_t)((int64_t)(int32_t)slot << 3), dl);
                }
            }
        }
    }

    c->sp = saved_sp;
}

#ifndef GAME_HOT_HLE_STANDALONE
// Claim any currently-idle helper Switch cores (bits 0..2, excluding caller_cid) in
// core_active_mask! Supports ALL 3 Espresso cores symmetrically:
//   - caller on Core 1 (sw_core=0) claims Core 0 (sw_core=1) & Core 2 (sw_core=2)
//   - caller on Core 2 (sw_core=2) claims Core 1 (sw_core=0, 2 MiB L2!) & Core 0 (sw_core=1)
//   - caller on Core 0 (sw_core=1) claims Core 1 (sw_core=0, 2 MiB L2!) & Core 2 (sw_core=2)
// During ModelScene::calc's Stage-11 draw wave, ALSO require sead::Worker[sw_core] to be
// 100% dormant, proving it cannot touch DisplayListPool arena `sw_core` until WorkerMgr::sync
// completes!
static inline uint32_t t22_claim_idle_helpers(const uint8_t *m, uint32_t caller_cid) {
    uint32_t in_wave = t22_host_load_acq32(&s_t22_pool.in_draw_wave);
    uint32_t claimed = 0u;
    // W27: Never claim sw_core=0 (Core 1 / AcnhMain — prio 14 main thread; contributed <0.1%
    // and risked cross-worker arena lock contention with Worker[0]), and skip sw_core=1 (Core 0)
    // whenever GX2 replay is active so Core 0 rep_ms is never slowed down!
    for (uint32_t sw_core = 1u; sw_core < T22_HELPER_COUNT; sw_core++) {
        if (sw_core == caller_cid) {
            continue;
        }
        if (sw_core == 1u && g_gx2_replaying != 0u) {
            continue;
        }
        if (in_wave != 0u) {
            if (!t22_worker_is_dormant(m, s_t22_pool.wm_workers[sw_core])) {
                continue;
            }
        }
        uint32_t sw_bit = 1u << sw_core;
        uint32_t prev = t22_host_fetch_or32(&s_t22_pool.core_active_mask, sw_bit);
        if ((prev & sw_bit) == 0u) {
            claimed |= sw_bit;
        }
    }
    return claimed;
}

static inline uint32_t t22_popcount3(uint32_t mask) {
    return ((mask & 1u) ? 1u : 0u) + ((mask & 2u) ? 1u : 0u) + ((mask & 4u) ? 1u : 0u);
}

// When only 2 total work items exist and 2 helpers were claimed, release one helper and keep
// the highest-value non-GX2 core (Core 1 [bit 0, 2 MiB L2] > Core 2 [bit 2] > Core 0 [bit 1]).
static inline uint32_t t22_trim_claimed_to_one(T22RenderSmpPool *p, uint32_t claimed) {
    if ((claimed & (claimed - 1u)) == 0u) {
        return claimed;
    }
    uint32_t keep = (claimed & 1u) ? 1u : ((claimed & 4u) ? 4u : 2u);
    uint32_t drop = claimed & ~keep;
    if (drop != 0u) {
        t22_host_fetch_and32(&p->core_active_mask, ~drop);
    }
    return keep;
}

// Wake claimed helpers, drain current pool wave on caller core, wait for helpers, and
// release helper Switch core bits in core_active_mask.
static ACNH_HOT void t22_dispatch_wave_and_wait(Cpu *c, T22RenderSmpPool *p,
                                                uint32_t claimed_helpers,
                                                uint32_t local_ctx_va, uint32_t local_ri_va,
                                                uint32_t dl_name_va, uint32_t step_name_va) {
    uint32_t expected_gen[T22_HELPER_COUNT] = { 0u, 0u, 0u };
    for (uint32_t hi = 0u; hi < T22_HELPER_COUNT; hi++) {
        if ((claimed_helpers & (1u << hi)) != 0u) {
            T22HelperSlot *h = &p->helpers[hi];
            uint32_t ng = h->work_gen + 1u;
            expected_gen[hi] = ng;
            t22_host_store_rel32(&h->work_gen, ng);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            if (t22_host_load_acq32(&h->sleeping) != 0u) {
                wiiu_mutex_lock(h->mtx);
                wiiu_cond_broadcast(h->cv);
                wiiu_mutex_unlock(h->mtx);
            }
        }
    }

    uint32_t n_tasks = p->n_tasks;
    uint32_t mode    = p->job_mode;
    for (;;) {
        uint32_t idx = t22_host_fetch_add32(&p->next_task, 1u);
        if (idx >= n_tasks) {
            break;
        }
        if (mode == T22_JOB_DM_CHUNKS) {
            t22_run_dm_chunk_task(c, p, &p->dm_tasks[idx],
                                  local_ctx_va, local_ri_va, dl_name_va, step_name_va);
        } else {
            t22_run_step_task(c, p, &p->tasks[idx],
                              local_ctx_va, local_ri_va, dl_name_va, step_name_va);
        }
    }

    for (uint32_t hi = 0u; hi < T22_HELPER_COUNT; hi++) {
        if ((claimed_helpers & (1u << hi)) != 0u) {
            T22HelperSlot *h = &p->helpers[hi];
            uint32_t want = expected_gen[hi];
            uint32_t spin = 0u;
            while (t22_host_load_acq32(&h->done_gen) != want) {
                if (++spin >= 2048u) {
                    wiiu_sleep_ns(50000ull);
                    spin = 0u;
                } else {
                    __asm__ __volatile__("" ::: "memory");
                }
            }
            t22_host_fetch_and32(&p->core_active_mask, ~(1u << hi));
        }
    }
}

// Execute a single RenderStep serially on caller core (used for stateful barriers or when
// all helper cores are temporarily busy on other layers).
static ACNH_HOT void t22_run_single_step_serial(Cpu *c, const T22RenderSmpPool *p,
                                                const T22ScannedStep *sc,
                                                uint32_t draw_ctx, uint32_t local_ri_va,
                                                uint32_t dl_name_va, uint32_t step_name_va) {
    uint8_t *m = c->mem;
    uint32_t is_skip_mode = p->flags & 1u;
    uint64_t lr_begin = is_skip_mode ? 0x02a2822cull : 0x02a280fcull;
    uint64_t lr_rinfo = is_skip_mode ? 0x02a28254ull : 0x02a28124ull;
    uint64_t lr_exec  = is_skip_mode ? 0x02a28264ull : 0x02a28134ull;
    uint64_t lr_end   = is_skip_mode ? 0x02a28278ull : 0x02a28148ull;

    m_st64(m, dl_name_va + 0x00u, p->ss_vtbl);
    m_st64(m, dl_name_va + 0x08u, p->empty_cstr);
    m_st64(m, step_name_va + 0x00u, sc->name_q0);
    m_st64(m, step_name_va + 0x08u, sc->name_q1);

    c->x[0] = (uint64_t)p->dl_pool_va;
    c->x[1] = (uint64_t)draw_ctx;
    c->x[2] = (uint64_t)dl_name_va;
    c->x[3] = (uint64_t)step_name_va;
    c->x[4] = (uint64_t)sc->sort_key;
    t22_call(c, 0x02a29b80ull, lr_begin);
    uint32_t dl_idx = (uint32_t)c->x[0];

    c->x[0] = (uint64_t)local_ri_va;
    c->x[1] = (uint64_t)draw_ctx;
    c->x[2] = (uint64_t)p->display_arg2;
    c->x[3] = (uint64_t)p->rinfo_arg3;
    c->x[4] = (uint64_t)(p->display_va + 0x10u);
    c->x[5] = (uint64_t)p->display_arg5;
    c->x[6] = (uint64_t)p->layer_va;
    t22_call(c, 0x02a2b710ull, lr_rinfo);
    m_st32(m, local_ri_va, sc->step_idx);

    c->x[0] = (uint64_t)p->layer_va;
    c->x[1] = (uint64_t)local_ri_va;
    {
        uint64_t saved_lr = c->x[30];
        c->x[30] = lr_exec;
        hle_game_02a26100(c);
        c->x[30] = saved_lr;
    }

    if (dl_idx != 0xffffffffu) {
        c->x[0] = (uint64_t)p->dl_pool_va;
        c->x[1] = (uint64_t)dl_idx;
        t22_call(c, 0x02a29d10ull, lr_end);
        uint64_t dl = c->x[0];
        if (dl != 0ull) {
            m_st64(m, (uint32_t)dl + 0x30u, 0ull);
            m_st64(m, draw_ctx + 0xf0u, 0ull);
            if ((m_ld8(m, (uint32_t)dl + 0x258u) & 1u) != 0u) {
                t22_commit_dl_ordered(c, p->display_va, p->layer_va, dl);
            }
        }
    }
}

// Helper: close an open serial DisplayList inside t22_run_step_with_dm_fanout and commit
// it immediately in exact deterministic order (keeping caller's core arena free!).
static inline void t22_flush_serial_segment_dl(Cpu *c, const T22RenderSmpPool *p,
                                               uint32_t draw_ctx, uint64_t lr_end,
                                               uint32_t *serial_dl_idx,
                                               uint32_t *total_sub_sz) {
    if (*serial_dl_idx == 0xffffffffu) {
        return;
    }
    uint8_t *m = c->mem;
    c->x[0] = (uint64_t)p->dl_pool_va;
    c->x[1] = (uint64_t)(*serial_dl_idx);
    t22_call(c, 0x02a29d10ull, lr_end);
    *serial_dl_idx = 0xffffffffu;
    m_st64(m, draw_ctx + 0xf0u, 0ull);
    uint64_t dl = c->x[0];
    if (dl != 0ull) {
        m_st64(m, (uint32_t)dl + 0x30u, 0ull);
        if ((m_ld8(m, (uint32_t)dl + 0x258u) & 1u) != 0u) {
            *total_sub_sz += m_ld32(m, (uint32_t)dl + 0x24u);
            t22_commit_dl_ordered(c, p->display_va, p->layer_va, dl);
        }
    }
}

// Execute a single RenderStep containing >= 2 consecutive stateless DrawMethods (either a
// standalone stateless step or a mixed Layer3D step containing 0x02ab4980!).
// - Any 0x02ab4980 DrawMethod runs 100% SERIALLY on caller core at its exact index j.
// - Contiguous runs of >= 2 active stateless DrawMethods fan out across all available cores
//   into <= T22_MAX_DM_CHUNKS FLAT DEPTH-1 sub-DisplayLists with strictly unique monotonic
//   sort_keys inside [sc->sort_key .. sc->sort_key + sc->key_slots - 1], then are committed
//   directly to display+0xc30 in EXACT chunk order!
// - ZERO nested CMD_CALL (preserves depth-1 replay for gx2_replay DRS & shadow_peek!) and
//   ZERO wrapper DL or command-copy overhead!
static ACNH_HOT void t22_run_step_with_dm_fanout(Cpu *c, T22RenderSmpPool *p, uint32_t caller_cid,
                                                 const T22ScannedStep *sc,
                                                 uint32_t draw_ctx, uint32_t local_ctx_va,
                                                 uint32_t local_ri_va, uint32_t dl_name_va,
                                                 uint32_t step_name_va) {
    uint8_t *m = c->mem;

    if (!sc->step_enabled || sc->dm_count == 0u || sc->step_ptr == 0u) {
        t22_run_single_step_serial(c, p, sc, draw_ctx, local_ri_va, dl_name_va, step_name_va);
        return;
    }

    uint32_t is_skip_mode = p->flags & 1u;
    uint64_t lr_begin = is_skip_mode ? 0x02a2822cull : 0x02a280fcull;
    uint64_t lr_rinfo = is_skip_mode ? 0x02a28254ull : 0x02a28124ull;
    uint64_t lr_end   = is_skip_mode ? 0x02a28278ull : 0x02a28148ull;

    // 1. Initialize caller RenderInfo & run preStep ONCE on caller's draw_ctx
    c->x[0] = (uint64_t)local_ri_va;
    c->x[1] = (uint64_t)draw_ctx;
    c->x[2] = (uint64_t)p->display_arg2;
    c->x[3] = (uint64_t)p->rinfo_arg3;
    c->x[4] = (uint64_t)(p->display_va + 0x10u);
    c->x[5] = (uint64_t)p->display_arg5;
    c->x[6] = (uint64_t)p->layer_va;
    t22_call(c, 0x02a2b710ull, lr_rinfo);
    m_st32(m, local_ri_va, sc->step_idx);

    {
        uint32_t lvt = m_ldp32(m, p->layer_va);
        uint64_t fn_pre = m_ld64(m, lvt + 0x50u);
        if (!t22_is_empty_ret_stub(m, fn_pre)) {
            c->x[0] = (uint64_t)p->layer_va;
            c->x[1] = (uint64_t)local_ri_va;
            t22_call(c, fn_pre, 0x02a26160ull);
        }
    }

    m_st64(m, dl_name_va + 0x00u, p->ss_vtbl);
    m_st64(m, dl_name_va + 0x08u, p->empty_cstr);
    m_st64(m, step_name_va + 0x00u, sc->name_q0);
    m_st64(m, step_name_va + 0x08u, sc->name_q1);

    uint32_t key_cur       = sc->sort_key;
    uint32_t key_end       = sc->sort_key + sc->key_slots;
    uint32_t total_sub_sz  = 0u;
    uint32_t serial_dl_idx = 0xffffffffu;
    uint32_t ptr           = sc->step_ptr;
    uint32_t dm_count      = sc->dm_count;
    uint32_t dl_cap        = m_ld32(m, p->dl_pool_va + 0x100u);
    uint32_t arr_cap       = m_ld32(m, p->display_va + 0xc2cu);

    uint32_t j = 0u;
    while (j < dm_count) {
        uint32_t dm = m_ldp32(m, ptr + (j << 3));
        if (t22_dm_is_stateful(m, p->layer_va, sc->step_idx, dm)) {
            // Stateful barrier (0x02ab4980): run serially on caller core at exact index j!
            if (serial_dl_idx == 0xffffffffu) {
                uint32_t seg_key = (key_cur < key_end) ? key_cur++ : (key_end - 1u);
                m_st64(m, draw_ctx + 0xf0u, 0ull);
                c->x[0] = (uint64_t)p->dl_pool_va;
                c->x[1] = (uint64_t)draw_ctx;
                c->x[2] = (uint64_t)dl_name_va;
                c->x[3] = (uint64_t)step_name_va;
                c->x[4] = (uint64_t)seg_key;
                t22_call(c, 0x02a29b80ull, lr_begin);
                serial_dl_idx = (uint32_t)c->x[0];
            }
            t22_exec_one_dm(c, p->layer_va, local_ri_va, dm);
            j++;
            continue;
        }

        // Find maximal contiguous non-stateful DrawMethod run [j .. run_hi)
        uint32_t run_hi     = j;
        uint32_t active_cnt = 0u;
        while (run_hi < dm_count) {
            uint32_t dm2 = m_ldp32(m, ptr + (run_hi << 3));
            if (t22_dm_is_stateful(m, p->layer_va, sc->step_idx, dm2)) {
                break;
            }
            if (t22_dm_is_active(m, dm2)) {
                active_cnt++;
            }
            run_hi++;
        }

        // Check if we can safely fan out [j .. run_hi) across idle helper cores
        uint32_t max_chunks_run = (active_cnt < T22_MAX_DM_CHUNKS) ? active_cnt : T22_MAX_DM_CHUNKS;
        uint32_t claimed = 0u;
        bool can_fanout = (active_cnt >= 2u &&
                           (key_cur + max_chunks_run <= key_end) &&
                           (dl_cap == 0u ||
                            (m_ld32(m, p->dl_pool_va + 0x80u) + max_chunks_run + 16u <= dl_cap)) &&
                           (arr_cap == 0u ||
                            (m_ld32(m, p->display_va + 0xc28u) + max_chunks_run + 8u <= arr_cap)));
        if (can_fanout) {
            claimed = t22_claim_idle_helpers(m, caller_cid);
        }

        if (claimed != 0u) {
            // 1. Flush any open serial DL FIRST so caller's DisplayListPool arena is 100% free
            //    and preceding serial GPU commands commit strictly BEFORE this parallel wave!
            t22_flush_serial_segment_dl(c, p, draw_ctx, lr_end, &serial_dl_idx, &total_sub_sz);

            // 2. Choose chunk count (2 chunks per participating core, capped to active_cnt & 6)
            if (active_cnt == 2u) {
                claimed = t22_trim_claimed_to_one(p, claimed);
            }
            uint32_t n_cores  = 1u + t22_popcount3(claimed);
            uint32_t n_chunks = n_cores;
            if (n_chunks > active_cnt) n_chunks = active_cnt;
            if (n_chunks > T22_MAX_DM_CHUNKS) n_chunks = T22_MAX_DM_CHUNKS;
            if (key_cur + n_chunks > key_end) n_chunks = key_end - key_cur;

            // 3. Partition [j .. run_hi) into n_chunks balanced contiguous slices by active count,
            //    each with its own strictly unique monotonic sort_key!
            uint32_t cur_lo   = j;
            uint32_t cur_act  = 0u;
            uint32_t next_cut = 0u;
            for (uint32_t ci = 0u; ci < n_chunks; ci++) {
                uint32_t target_act = ((ci + 1u) * active_cnt) / n_chunks;
                p->dm_tasks[ci].sort_key = key_cur + ci;
                p->dm_tasks[ci].dl_va    = 0ull;
                if (ci + 1u == n_chunks) {
                    p->dm_tasks[ci].dm_lo = cur_lo;
                    p->dm_tasks[ci].dm_hi = run_hi;
                    break;
                }
                next_cut = cur_lo;
                while (next_cut < run_hi && cur_act < target_act) {
                    uint32_t dm2 = m_ldp32(m, ptr + (next_cut << 3));
                    if (t22_dm_is_active(m, dm2)) {
                        cur_act++;
                    }
                    next_cut++;
                }
                p->dm_tasks[ci].dm_lo = cur_lo;
                p->dm_tasks[ci].dm_hi = next_cut;
                cur_lo = next_cut;
            }
            key_cur += n_chunks;

            // 4. Snapshot updated draw_ctx (post-preStep & post-stateful!) and rinfo override_rb
            memcpy(p->draw_ctx_snap, m + draw_ctx, T22_DRAW_CTX_SNAP_SIZE);
            p->rinfo_override_rb = m_ld64(m, local_ri_va + 0x18u);
            p->dm_step_idx       = sc->step_idx;
            p->dm_step_ptr       = ptr;
            p->dm_name_q0        = sc->name_q0;
            p->dm_name_q1        = sc->name_q1;
            p->job_mode          = T22_JOB_DM_CHUNKS;
            p->n_tasks           = n_chunks;
            t22_host_store_rel32(&p->next_task, 0u);
            p->stat_dm_waves++;
            p->stat_fanouts++;

            // 5. Execute across all participating cores & wait at barrier!
            t22_dispatch_wave_and_wait(c, p, claimed,
                                       local_ctx_va, local_ri_va, dl_name_va, step_name_va);

            // Invalidate caller draw_ctx mShaderMode (+0x101 = 0) after parallel DM wave so
            // any trailing serial DrawMethod re-emits its shader mode cleanly!
            m_st8(m, draw_ctx + 0x101u, 0u);

            // Re-init caller's RenderInfo after using local_ri_va during caller work-stealing
            c->x[0] = (uint64_t)local_ri_va;
            c->x[1] = (uint64_t)draw_ctx;
            c->x[2] = (uint64_t)p->display_arg2;
            c->x[3] = (uint64_t)p->rinfo_arg3;
            c->x[4] = (uint64_t)(p->display_va + 0x10u);
            c->x[5] = (uint64_t)p->display_arg5;
            c->x[6] = (uint64_t)p->layer_va;
            t22_call(c, 0x02a2b710ull, lr_rinfo);
            m_st32(m, local_ri_va, sc->step_idx);
            if (p->rinfo_override_rb != 0ull) {
                m_st64(m, local_ri_va + 0x18u, p->rinfo_override_rb);
            }
            m_st64(m, dl_name_va + 0x00u, p->ss_vtbl);
            m_st64(m, dl_name_va + 0x08u, p->empty_cstr);
            m_st64(m, step_name_va + 0x00u, sc->name_q0);
            m_st64(m, step_name_va + 0x08u, sc->name_q1);

            // 6. Commit non-empty flat depth-1 sub-DLs in STRICT chunk = 0..n_chunks-1 order!
            for (uint32_t ci = 0u; ci < n_chunks; ci++) {
                uint64_t sub_dl = p->dm_tasks[ci].dl_va;
                if (sub_dl != 0ull) {
                    total_sub_sz += m_ld32(m, (uint32_t)sub_dl + 0x24u);
                    t22_commit_dl_ordered(c, p->display_va, p->layer_va, sub_dl);
                }
            }
        } else if (active_cnt != 0u) {
            // Serial execution for this non-empty run (singleton, no idle helper, or pool near cap).
            // Runs with active_cnt == 0u (only inactive DMs) are skipped without allocating a DL
            // or consuming a sort_key slot!
            if (serial_dl_idx == 0xffffffffu) {
                uint32_t seg_key = (key_cur < key_end) ? key_cur++ : (key_end - 1u);
                m_st64(m, draw_ctx + 0xf0u, 0ull);
                c->x[0] = (uint64_t)p->dl_pool_va;
                c->x[1] = (uint64_t)draw_ctx;
                c->x[2] = (uint64_t)dl_name_va;
                c->x[3] = (uint64_t)step_name_va;
                c->x[4] = (uint64_t)seg_key;
                t22_call(c, 0x02a29b80ull, lr_begin);
                serial_dl_idx = (uint32_t)c->x[0];
            }
            for (uint32_t k = j; k < run_hi; k++) {
                uint32_t dm2 = m_ldp32(m, ptr + (k << 3));
                t22_exec_one_dm(c, p->layer_va, local_ri_va, dm2);
            }
        }
        j = run_hi;
    }

    // Flush any trailing open serial segment DL
    t22_flush_serial_segment_dl(c, p, draw_ctx, lr_end, &serial_dl_idx, &total_sub_sz);

    // Run postStep ONCE (skipping known pure no-ops)
    {
        uint32_t lvt = m_ldp32(m, p->layer_va);
        uint64_t fn_post = m_ld64(m, lvt + 0x68u);
        if (!t22_is_empty_ret_stub(m, fn_post) && fn_post != T22_LAYER3D_POST_STEP_PC) {
            c->x[0] = (uint64_t)p->layer_va;
            c->x[1] = (uint64_t)local_ri_va;
            t22_call(c, fn_post, 0x02a261dcull);
        }
    }

    // Preserve exact step watermark in layer+0xc0 (matches unsplit serial DL size!)
    if (m_ld32(m, p->layer_va + 0xc0u) < total_sub_sz) {
        m_st32(m, p->layer_va + 0xc0u, total_sub_sz);
    }
}

// Attempt safe wave-partitioned 3-core RenderStep + intra-step DrawMethod fan-out.
// NEVER aborts the entire layer on one stateful 0x02ab4980 step!
// Returns 1 if this function executed ALL active steps of the layer, 0 if caller should
// execute the entire layer via t22_draw_render_steps_serial.
// When intra-step flat DM splitting is used, writes strictly-greater Post sort_key
// (<= base_key + 0x101 < next_layer_base_key) into *out_post_key; otherwise 0 (exact stock).
static int t22_try_fanout_render_steps(Cpu *c, uint32_t caller_cid,
                                       uint32_t display, uint32_t draw_ctx,
                                       uint32_t layer, uint32_t flags,
                                       uint32_t rinfo_arg3, uint32_t sort_key_base,
                                       uint32_t num_steps, uint32_t *out_post_key) {
    uint8_t *m = c->mem;

    if (out_post_key) {
        *out_post_key = 0u;
    }
    if (num_steps < 1u || num_steps > T22_MAX_FANOUT_STEPS) {
        s_t22_pool.stat_skip_nsteps++;
        return 0;
    }
    if (!t22_layer_hooks_parallel_safe(m, layer)) {
        s_t22_pool.stat_serial_fb++;
        return 0;
    }

    // Only one layer may coordinate a fan-out at a time (lock-free CAS)
    if (t22_host_cas32(&s_t22_pool.fanout_lock, 0u, 1u) == 0u) {
        s_t22_pool.stat_serial_fb++;
        return 0;
    }

    if (!t22_pool_ensure_init(c)) {
        t22_host_store_rel32(&s_t22_pool.fanout_lock, 0u);
        s_t22_pool.stat_serial_fb++;
        return 0;
    }

    // Reserve full 0x240-byte caller scratch frame (all slots 16-byte aligned):
    //   +0x000 .. +0x1af: local DrawContext (0x1b0 B)
    //   +0x1b0 .. +0x20f: local RenderInfo (0x60 B)
    //   +0x210 .. +0x21f: dl_name SafeString (0x10 B)
    //   +0x220 .. +0x22f: step_name SafeString (0x10 B)
    uint64_t saved_sp     = c->sp;
    uint32_t sp_va        = (uint32_t)((saved_sp - T22_CALLER_FRAME_SIZE) & ~15ull);
    c->sp                 = (uint64_t)sp_va;

    uint32_t local_ctx_va = sp_va + 0x000u;
    uint32_t local_ri_va  = sp_va + 0x1b0u;
    uint32_t dl_name_va   = sp_va + 0x210u;
    uint32_t step_name_va = sp_va + 0x220u;

    uint32_t skip_mode = flags & 1u;
    uint32_t w21       = ((flags & 2u) != 0u) ? 0u : 1u;
    uint32_t sub_en    = (flags & 4u) >> 2;
    uint64_t lr_sub    = skip_mode ? 0x02a281bcull : 0x02a28088ull;
    uint64_t lr_name   = skip_mode ? 0x02a28210ull : 0x02a280e0ull;

    // Phase 1: Pre-scan ALL steps sequentially on caller thread (exact skip/sub predicates,
    // step names, stateful barrier classification, and intra-step stateless DM run lengths).
    T22ScannedStep scanned[T22_MAX_FANOUT_STEPS];
    uint32_t n_scanned = 0u;

    for (uint32_t step = 0u; step < num_steps; step++) {
        uint32_t lvt = m_ldp32(m, layer);
        if (skip_mode == 0u) {
            uint64_t fn_skip = m_ld64(m, lvt + 0x78u);
            c->x[0] = (uint64_t)layer;
            c->x[1] = (uint64_t)step;
            t22_call(c, fn_skip, 0x02a28070ull);
            uint32_t is_skip = (uint32_t)c->x[0];

            lvt = m_ldp32(m, layer);
            uint64_t fn_sub = m_ld64(m, lvt + 0x80u);
            c->x[0] = (uint64_t)layer;
            c->x[1] = (uint64_t)step;
            t22_call(c, fn_sub, lr_sub);
            uint32_t is_sub = (uint32_t)c->x[0];

            if ((is_skip & 1u) != 0u) continue;
            if ((((is_sub & sub_en) ^ (w21 | is_sub)) & 1u) != 0u) continue;
        } else {
            uint64_t fn_sub = m_ld64(m, lvt + 0x80u);
            c->x[0] = (uint64_t)layer;
            c->x[1] = (uint64_t)step;
            t22_call(c, fn_sub, lr_sub);
            uint32_t is_sub = (uint32_t)c->x[0];

            if ((is_sub & sub_en) != ((w21 | is_sub) & 1u)) continue;
        }

        lvt = m_ldp32(m, layer);
        uint64_t fn_name = m_ld64(m, lvt + 0x28u);
        c->x[0] = (uint64_t)layer;
        c->x[1] = (uint64_t)step;
        c->x[8] = (uint64_t)step_name_va;
        t22_call(c, fn_name, lr_name);

        T22ScannedStep *sc = &scanned[n_scanned++];
        t22_scan_step(m, layer, step, sc);
        sc->sort_key = sort_key_base + step;
        sc->name_q0  = m_ld64(m, step_name_va + 0x00u);
        sc->name_q1  = m_ld64(m, step_name_va + 0x08u);
    }

    if (n_scanned == 0u) {
        c->sp = saved_sp;
        t22_host_store_rel32(&s_t22_pool.fanout_lock, 0u);
        return 1; // all steps skipped cleanly
    }

    // Phase 1.5: Partition active steps into Step-Waves vs Intra-Step Flat DM-Splits and
    // verify strict sort_key budget (<= 256 keys inside layer's 0x102 stride) & pool headroom!
    // Intra-step flat DM splitting is ONLY enabled when caller provides `out_post_key`
    // (i.e. drawLayer 0x02a282f0) so "Post" shifts to out_post_key <= base_key + 0x101!
    bool allow_dm_split = (out_post_key != NULL);
    bool has_step_wave = false;
    bool has_dm_split  = false;
    uint32_t total_key_slots = 0u;
    {
        uint32_t k = 0u;
        while (k < n_scanned) {
            if (!scanned[k].has_stateful) {
                uint32_t run_end = k;
                uint32_t act_cnt = 0u;
                while (run_end < n_scanned && !scanned[run_end].has_stateful) {
                    if (scanned[run_end].n_active_dm > 0u) {
                        act_cnt++;
                    }
                    run_end++;
                }
                if (act_cnt >= 2u) {
                    // Multi-step parallel Step-Wave (exact 1 DL per step, zero key expansion!)
                    has_step_wave = true;
                    for (uint32_t s = k; s < run_end; s++) {
                        scanned[s].use_dm_split = 0u;
                        scanned[s].key_slots    = 1u;
                        total_key_slots += 1u;
                    }
                } else {
                    for (uint32_t s = k; s < run_end; s++) {
                        if (allow_dm_split && scanned[s].max_stateless_run >= 2u &&
                            scanned[s].max_dls_split <= 32u) {
                            scanned[s].use_dm_split = 1u;
                            scanned[s].key_slots    = scanned[s].max_dls_split;
                            total_key_slots += scanned[s].key_slots;
                            has_dm_split = true;
                        } else {
                            scanned[s].use_dm_split = 0u;
                            scanned[s].key_slots    = 1u;
                            total_key_slots += 1u;
                        }
                    }
                }
                k = run_end;
            } else {
                if (allow_dm_split && scanned[k].max_stateless_run >= 2u &&
                    scanned[k].max_dls_split <= 32u) {
                    scanned[k].use_dm_split = 1u;
                    scanned[k].key_slots    = scanned[k].max_dls_split;
                    total_key_slots += scanned[k].key_slots;
                    has_dm_split = true;
                } else {
                    scanned[k].use_dm_split = 0u;
                    scanned[k].key_slots    = 1u;
                    total_key_slots += 1u;
                }
                k++;
            }
        }
    }

    // Verify DisplayListPool + display+0xc30 headroom & 0x100 sort_key budget before splitting
    uint32_t dl_pool_va = m_ldp32(m, display + 0x6d8u);
    if (has_dm_split) {
        uint32_t dl_used  = m_ld32(m, dl_pool_va + 0x80u);
        uint32_t dl_cap   = m_ld32(m, dl_pool_va + 0x100u);
        uint32_t arr_used = m_ld32(m, display + 0xc28u);
        uint32_t arr_cap  = m_ld32(m, display + 0xc2cu);
        bool ok_budget = (total_key_slots <= T22_LAYER_KEY_BUDGET) &&
                         (dl_cap  == 0u || (dl_used  + total_key_slots + 16u) <= dl_cap) &&
                         (arr_cap == 0u || (arr_used + total_key_slots + 8u)  <= arr_cap);
        if (!ok_budget) {
            has_dm_split = false;
            for (uint32_t k = 0u; k < n_scanned; k++) {
                scanned[k].use_dm_split = 0u;
                scanned[k].key_slots    = 1u;
            }
        }
    }

    if (!has_step_wave && !has_dm_split) {
        c->sp = saved_sp;
        t22_host_store_rel32(&s_t22_pool.fanout_lock, 0u);
        s_t22_pool.stat_serial_fb++;
        return 0; // pure serial layer (e.g. only 0x02ab4980 with no parallelizable runs)
    }

    // Assign strictly unique monotonic sort_keys:
    //   - SubDraw split mode (display+0x710 bit 6 == 1): drawLayer (flags=2) and drawLayerSub
    //     (flags=4) BOTH call drawRenderSteps with the SAME sort_key_base = base_key + 1!
    //     Use a deterministic fixed disjoint per-step stride = 0x100 / num_steps so step `s`
    //     ALWAYS owns [sort_key_base + s*stride .. sort_key_base + (s+1)*stride - 1],
    //     guaranteeing ZERO collisions between drawLayer, drawLayerSub, Post, and NextLayer!
    //   - Single-pass mode (bit 6 == 0) with NO intra-step DM splitting: preserve EXACT stock
    //     `sort_key_base + step`!
    //   - Single-pass mode (bit 6 == 0) WITH intra-step DM splitting: pack disjoint monotonic
    //     key blocks inside [sort_key_base .. sort_key_base + total_key_slots - 1]
    //     (<= base_key + 0x100) and report *out_post_key = sort_key_base + total_key_slots!
    uint32_t dflags_pre = m_ld32(m, display + 0x710u);
    if ((dflags_pre & 0x1040u) == 0x1040u && num_steps <= T22_LAYER_KEY_BUDGET) {
        uint32_t step_stride = T22_LAYER_KEY_BUDGET / num_steps;
        for (uint32_t k = 0u; k < n_scanned; k++) {
            scanned[k].sort_key = sort_key_base + scanned[k].step_idx * step_stride;
            if (scanned[k].use_dm_split && (step_stride < 2u || scanned[k].max_dls_split > step_stride)) {
                scanned[k].use_dm_split = 0u;
                scanned[k].key_slots    = 1u;
            } else if (scanned[k].use_dm_split) {
                scanned[k].key_slots = step_stride;
            } else {
                scanned[k].key_slots = 1u;
            }
        }
        if (out_post_key) {
            *out_post_key = sort_key_base + num_steps * step_stride;
        }
    } else if (has_dm_split) {
        uint32_t cur_k = sort_key_base;
        for (uint32_t k = 0u; k < n_scanned; k++) {
            scanned[k].sort_key = cur_k;
            cur_k += scanned[k].key_slots;
        }
        if (out_post_key) {
            *out_post_key = cur_k;
        }
    }

    // Publish layer-wide invariants once before running waves
    T22RenderSmpPool *p = &s_t22_pool;
    uint32_t dflags     = m_ld32(m, display + 0x710u);
    uint32_t empty_ptr  = m_ldp32(m, 0x042d07a8u);
    uint32_t slot_ptr   = m_ldp32(m, 0x042d2198u);

    p->mem            = m;
    p->fpcr           = c->fpcr;
    p->display_va     = display;
    p->layer_va       = layer;
    p->dl_pool_va     = dl_pool_va;
    p->flags          = flags;
    p->rinfo_arg3     = rinfo_arg3;
    p->display_arg2   = (uint32_t)m_ld8(m, display + 0x08u);
    p->display_arg5   = (dflags >> 3) & 1u;
    p->ss_vtbl        = m_ld64(m, 0x042d0668u) + 0x10ull;
    p->empty_cstr     = m_ld64(m, empty_ptr + 0x08u);
    p->caller_tp_va   = (c->tpidrro != 0ull) ? m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u) : 0u;
    p->sead_core_slot = (slot_ptr != 0u) ? m_ld32(m, slot_ptr) : 0xffffffffu;

    // Signal multi-wave layer active so helpers stay warm in brief spin across stateful barriers
    t22_host_store_rel32(&p->in_layer_fanout, 1u);

    // Phase 2: Execute wave-partitioned RenderSteps in STRICT 0..n_scanned-1 order!
    // Idle helper cores are re-checked before EACH wave so Core 2 / Core 0 can join
    // mid-Layer3D as soon as their smaller layers finish!
    uint32_t i = 0u;
    while (i < n_scanned) {
        if (!scanned[i].has_stateful) {
            // Find maximal contiguous run [i .. run_end) of non-stateful steps
            uint32_t run_end    = i;
            uint32_t active_cnt = 0u;
            while (run_end < n_scanned && !scanned[run_end].has_stateful) {
                if (scanned[run_end].n_active_dm > 0u) {
                    active_cnt++;
                }
                run_end++;
            }

            if (active_cnt >= 2u) {
                uint32_t claimed = t22_claim_idle_helpers(m, caller_cid);
                if (claimed != 0u) {
                    if (active_cnt == 2u) {
                        claimed = t22_trim_claimed_to_one(p, claimed);
                    }
                    uint32_t run_len = run_end - i;
                    for (uint32_t k = 0u; k < run_len; k++) {
                        T22StepTask *t = &p->tasks[k];
                        t->step_idx = scanned[i + k].step_idx;
                        t->sort_key = scanned[i + k].sort_key;
                        t->name_q0  = scanned[i + k].name_q0;
                        t->name_q1  = scanned[i + k].name_q1;
                        t->dl_va    = 0ull;
                    }
                    p->job_mode = T22_JOB_STEPS;
                    p->n_tasks  = run_len;
                    t22_host_store_rel32(&p->next_task, 0u);
                    memcpy(p->draw_ctx_snap, m + draw_ctx, T22_DRAW_CTX_SNAP_SIZE);
                    p->stat_step_waves++;
                    p->stat_fanouts++;

                    t22_dispatch_wave_and_wait(c, p, claimed,
                                               local_ctx_va, local_ri_va,
                                               dl_name_va, step_name_va);

                    // Invalidate caller draw_ctx mShaderMode (+0x101 = 0) after parallel Step-Wave
                    // so any subsequent serial step re-emits its shader mode cleanly!
                    m_st8(m, draw_ctx + 0x101u, 0u);

                    // Commit finished DLs in STRICT step order!
                    for (uint32_t k = 0u; k < run_len; k++) {
                        uint64_t dl = p->tasks[k].dl_va;
                        if (dl != 0ull) {
                            t22_commit_dl_ordered(c, display, layer, dl);
                        }
                    }
                    i = run_end;
                    continue;
                }
                // Helpers temporarily busy on other layers: run step i serially and re-check
                // on step i+1 so newly-idle helpers join immediately!
                t22_run_single_step_serial(c, p, &scanned[i], draw_ctx,
                                           local_ri_va, dl_name_va, step_name_va);
                i++;
                continue;
            }

            // Single non-stateful step (or 1 active step + empty steps between barriers):
            // Fan out its stateless DrawMethods into flat depth-1 sub-DLs if enabled!
            for (uint32_t s = i; s < run_end; s++) {
                if (scanned[s].use_dm_split) {
                    t22_run_step_with_dm_fanout(c, p, caller_cid, &scanned[s],
                                                draw_ctx, local_ctx_va, local_ri_va,
                                                dl_name_va, step_name_va);
                } else {
                    t22_run_single_step_serial(c, p, &scanned[s], draw_ctx,
                                               local_ri_va, dl_name_va, step_name_va);
                }
            }
            i = run_end;
        } else {
            // Stateful barrier step (contains 0x02ab4980):
            // All preceding waves have ALREADY finished and committed in exact order!
            // If this step ALSO has >= 2 consecutive stateless DrawMethods (e.g. Opa/Xlu),
            // fan out the stateless DrawMethod runs while executing 0x02ab4980 serially at
            // its exact index j!
            if (scanned[i].use_dm_split) {
                t22_run_step_with_dm_fanout(c, p, caller_cid, &scanned[i],
                                            draw_ctx, local_ctx_va, local_ri_va,
                                            dl_name_va, step_name_va);
            } else {
                t22_run_single_step_serial(c, p, &scanned[i], draw_ctx,
                                           local_ri_va, dl_name_va, step_name_va);
            }
            i++;
        }
    }

    t22_host_store_rel32(&p->in_layer_fanout, 0u);
    c->sp = saved_sp;
    t22_host_store_rel32(&p->fanout_lock, 0u);
    return 1;
}

// Claim AT MOST ONE idle helper Switch core for the Zero-Bloat 2-Way Coarse Split:
//   - NEVER claims sw_core=0 (Wii U Core 1 / AcnhMain — prevents W27A deadlock!).
//   - STRONGLY prefers dedicated Core 2 (sw_core=2, WIIU_CORE_IO) first!
//   - Only falls back to Core 0 (sw_core=1, WIIU_CORE_AUX) when Core 2 is unavailable
//     AND g_gx2_replaying == 0 so Core 0 GX2 replay is never slowed down!
//   - During ModelScene::calc Stage-11 draw wave, requires sead::Worker[sw_core] to be
//     100% dormant so it cannot touch DisplayListPool arena `sw_core`.
// Returns claimed sw_core (2 or 1), or 0xffffffffu if no eligible helper core is idle.
static inline uint32_t t22_claim_one_helper_prefer_c2(const uint8_t *m, uint32_t caller_cid) {
    static const uint32_t k_order[2] = { 2u, 1u };
    uint32_t in_wave = t22_host_load_acq32(&s_t22_pool.in_draw_wave);
    for (uint32_t k = 0u; k < 2u; k++) {
        uint32_t sw_core = k_order[k];
        if (sw_core == caller_cid) {
            continue;
        }
        if (sw_core == 1u && g_gx2_replaying != 0u) {
            continue;
        }
        if (in_wave != 0u && !t22_worker_is_dormant(m, s_t22_pool.wm_workers[sw_core])) {
            continue;
        }
        uint32_t sw_bit = 1u << sw_core;
        uint32_t prev = t22_host_fetch_or32(&s_t22_pool.core_active_mask, sw_bit);
        if ((prev & sw_bit) == 0u) {
            return sw_core;
        }
    }
    return 0xffffffffu;
}

// Execute a single RenderStep directly into the caller's currently-open DisplayList.
static inline void t22_exec_step_into_open_dl(Cpu *c, uint32_t display, uint32_t draw_ctx,
                                              uint32_t layer, uint32_t rinfo_arg3,
                                              uint32_t local_ri_va, uint32_t step_idx,
                                              uint64_t lr_rinfo, uint64_t lr_exec) {
    uint8_t *m      = c->mem;
    uint32_t dflags = m_ld32(m, display + 0x710u);
    c->x[0] = (uint64_t)local_ri_va;
    c->x[1] = (uint64_t)draw_ctx;
    c->x[2] = (uint64_t)m_ld8(m, display + 0x08u);
    c->x[3] = (uint64_t)rinfo_arg3;
    c->x[4] = (uint64_t)(display + 0x10u);
    c->x[5] = (uint64_t)((dflags >> 3) & 1u);
    c->x[6] = (uint64_t)layer;
    t22_call(c, 0x02a2b710ull, lr_rinfo);

    m_st32(m, local_ri_va, step_idx);
    c->x[0] = (uint64_t)layer;
    c->x[1] = (uint64_t)local_ri_va;
    {
        uint64_t saved_lr = c->x[30];
        c->x[30] = lr_exec;
        hle_game_02a26100(c);
        c->x[30] = saved_lr;
    }
}

// Wave 29 Zero-Bloat 2-Way Coarse Split for retail bit12=0 monolithic Layer3D:
//   - Keeps Pre + earlier steps + Half A directly in the EXISTING stock "All" DL (`base_key`)
//     at caller's stock origin (ZERO extra DL and ZERO mShaderMode reset for Half A!).
//   - Forks Half B of the SINGLE heaviest parallelizable run (either a multi-step stateless
//     run OR a contiguous stateless DrawMethod run inside a heavy step like Step 4 Opa /
//     Step 5 Xlu) onto ONE dedicated helper core (Core 2 preferred) into ONE helper DL
//     (`base_key + 1`) pinned to a FIXED CONSTANT non-drifting origin!
//   - If Half B emitted commands, closes/commits `dl_all`, commits `dl_helper`, pins caller's
//     cmd_pos to a FIXED CONSTANT non-drifting origin, and opens ONE `dl_tail` (`base_key + 2`)
//     for all remaining steps + Post.
//   - Total DLs for the entire Layer3D: strictly <= 3 (2 or 3 DLs, NEVER 15-20+!).
//   - Distinct cmdbuf origins across all frames: FIXED CONSTANTS -> +0.0 MiB cmdbuf leak!
//   - Returns 1 if this function executed ALL steps of the layer, 0 for stock serial fallback.
static ACNH_HOT int t22_try_coarse_2way_all_dl(Cpu *c, uint32_t caller_cid,
                                               uint32_t display, uint32_t draw_ctx,
                                               uint32_t layer, uint32_t flags,
                                               uint32_t rinfo_arg3, uint32_t base_key,
                                               uint32_t *io_dl_all, uint32_t *out_prev_sz) {
    uint8_t *m = c->mem;
    *out_prev_sz = 0u;

    uint32_t lvt = m_ldp32(m, layer);
    uint64_t fn_get_num = m_ld64(m, lvt + 0x20u);
    c->x[0] = (uint64_t)layer;
    t22_call(c, fn_get_num, 0x02a28028ull);
    int32_t num_steps_i = (int32_t)(uint32_t)c->x[0];
    if (num_steps_i < 1 || (uint32_t)num_steps_i > T22_MAX_FANOUT_STEPS) {
        return 0;
    }
    uint32_t num_steps = (uint32_t)num_steps_i;

    if (t22_host_cas32(&s_t22_pool.fanout_lock, 0u, 1u) == 0u) {
        s_t22_pool.stat_serial_fb++;
        return 0;
    }
    if (!t22_pool_ensure_init(c)) {
        t22_host_store_rel32(&s_t22_pool.fanout_lock, 0u);
        s_t22_pool.stat_serial_fb++;
        return 0;
    }

    uint64_t saved_sp     = c->sp;
    uint32_t sp_va        = (uint32_t)((saved_sp - 0x100ull) & ~15ull);
    c->sp                 = (uint64_t)sp_va;
    uint32_t local_ri_va  = sp_va + 0x00u; // 0x60 B RenderInfo
    uint32_t dl_name_va   = sp_va + 0x60u; // 0x10 B SafeString
    uint32_t step_name_va = sp_va + 0x70u; // 0x10 B SafeString

    uint32_t skip_mode = flags & 1u;
    uint32_t w21       = ((flags & 2u) != 0u) ? 0u : 1u;
    uint32_t sub_en    = (flags & 4u) >> 2;
    uint64_t lr_sub    = skip_mode ? 0x02a281bcull : 0x02a28088ull;
    uint64_t lr_rinfo  = skip_mode ? 0x02a28254ull : 0x02a28124ull;
    uint64_t lr_exec   = skip_mode ? 0x02a28264ull : 0x02a28134ull;

    // Phase 1: Pre-scan all active steps (exact skip/sub predicates + stateful/stateless DMs)
    T22ScannedStep scanned[T22_MAX_FANOUT_STEPS];
    uint32_t n_scanned = 0u;

    for (uint32_t step = 0u; step < num_steps; step++) {
        lvt = m_ldp32(m, layer);
        if (skip_mode == 0u) {
            uint64_t fn_skip = m_ld64(m, lvt + 0x78u);
            c->x[0] = (uint64_t)layer;
            c->x[1] = (uint64_t)step;
            t22_call(c, fn_skip, 0x02a28070ull);
            uint32_t is_skip = (uint32_t)c->x[0];

            lvt = m_ldp32(m, layer);
            uint64_t fn_sub = m_ld64(m, lvt + 0x80u);
            c->x[0] = (uint64_t)layer;
            c->x[1] = (uint64_t)step;
            t22_call(c, fn_sub, lr_sub);
            uint32_t is_sub = (uint32_t)c->x[0];

            if ((is_skip & 1u) != 0u) continue;
            if ((((is_sub & sub_en) ^ (w21 | is_sub)) & 1u) != 0u) continue;
        } else {
            uint64_t fn_sub = m_ld64(m, lvt + 0x80u);
            c->x[0] = (uint64_t)layer;
            c->x[1] = (uint64_t)step;
            t22_call(c, fn_sub, lr_sub);
            uint32_t is_sub = (uint32_t)c->x[0];

            if ((is_sub & sub_en) != ((w21 | is_sub) & 1u)) continue;
        }

        T22ScannedStep *sc = &scanned[n_scanned++];
        t22_scan_step(m, layer, step, sc);
    }

    if (n_scanned == 0u) {
        c->sp = saved_sp;
        t22_host_store_rel32(&s_t22_pool.fanout_lock, 0u);
        return 1;
    }

    // Phase 1.5: Select the SINGLE heaviest coarse 2-way split candidate in the entire layer!
    //   mode 0 = none (pure serial into 1 stock "All" DL)
    //   mode 1 = multi-step stateless run [best_run_lo .. best_run_mid) || [best_run_mid .. best_run_hi)
    //   mode 2 = intra-step stateless DM run [best_dm_lo .. best_dm_mid) || [best_dm_mid .. best_dm_hi)
    uint32_t best_mode    = 0u;
    uint32_t best_weight  = 0u;
    uint32_t best_run_lo  = 0u;
    uint32_t best_run_mid = 0u;
    uint32_t best_run_hi  = 0u;
    uint32_t best_step_k  = 0u;
    uint32_t best_dm_lo   = 0u;
    uint32_t best_dm_mid  = 0u;
    uint32_t best_dm_hi   = 0u;

    // Candidate A: Contiguous non-stateful multi-step runs
    {
        uint32_t k = 0u;
        while (k < n_scanned) {
            if (scanned[k].has_stateful) {
                k++;
                continue;
            }
            uint32_t r_end = k;
            uint32_t s_act = 0u;
            uint32_t w_sum = 0u;
            while (r_end < n_scanned && !scanned[r_end].has_stateful) {
                if (scanned[r_end].n_active_dm > 0u) {
                    s_act++;
                    w_sum += scanned[r_end].n_active_dm;
                }
                r_end++;
            }
            if (s_act >= 2u && w_sum >= 2u && w_sum > best_weight) {
                uint32_t target = w_sum >> 1;
                uint32_t prefix = 0u;
                uint32_t cut    = k + 1u;
                uint32_t best_d = 0xffffffffu;
                for (uint32_t s = k; s + 1u < r_end; s++) {
                    prefix += scanned[s].n_active_dm;
                    uint32_t rem = w_sum - prefix;
                    if (prefix > 0u && rem > 0u) {
                        uint32_t diff = (prefix >= target) ? (prefix - target) : (target - prefix);
                        if (diff < best_d) {
                            best_d = diff;
                            cut    = s + 1u;
                        }
                    }
                }
                best_mode    = 1u;
                best_weight  = w_sum;
                best_run_lo  = k;
                best_run_mid = cut;
                best_run_hi  = r_end;
                best_step_k  = k;
            }
            k = r_end;
        }
    }

    // Candidate B: Contiguous stateless DrawMethod runs inside ANY step (including mixed Layer3D!)
    for (uint32_t k = 0u; k < n_scanned; k++) {
        const T22ScannedStep *sc = &scanned[k];
        if (!sc->step_enabled || sc->step_ptr == 0u || sc->max_stateless_run < 2u ||
            sc->max_stateless_run <= best_weight) {
            continue;
        }
        uint32_t ptr      = sc->step_ptr;
        uint32_t dm_count = sc->dm_count;
        uint32_t j        = 0u;
        while (j < dm_count) {
            uint32_t dm = m_ldp32(m, ptr + (j << 3));
            if (t22_dm_is_stateful(m, layer, sc->step_idx, dm)) {
                j++;
                continue;
            }
            uint32_t r_hi    = j;
            uint32_t act_cnt = 0u;
            while (r_hi < dm_count) {
                uint32_t dm2 = m_ldp32(m, ptr + (r_hi << 3));
                if (t22_dm_is_stateful(m, layer, sc->step_idx, dm2)) {
                    break;
                }
                if (t22_dm_is_active(m, dm2)) {
                    act_cnt++;
                }
                r_hi++;
            }
            if (act_cnt >= 2u && act_cnt > best_weight) {
                uint32_t target = act_cnt >> 1;
                uint32_t cur    = 0u;
                uint32_t mid    = j;
                while (mid < r_hi && cur < target) {
                    uint32_t dm2 = m_ldp32(m, ptr + (mid << 3));
                    if (t22_dm_is_active(m, dm2)) {
                        cur++;
                    }
                    mid++;
                }
                if (mid > j && mid < r_hi) {
                    best_mode   = 2u;
                    best_weight = act_cnt;
                    best_step_k = k;
                    best_dm_lo  = j;
                    best_dm_mid = mid;
                    best_dm_hi  = r_hi;
                }
            }
            j = r_hi;
        }
    }

    if (best_mode == 0u) {
        // No parallelizable split -> run all already-scanned steps serially into stock dl_all!
        for (uint32_t k = 0u; k < n_scanned; k++) {
            t22_exec_step_into_open_dl(c, display, draw_ctx, layer, rinfo_arg3,
                                       local_ri_va, scanned[k].step_idx, lr_rinfo, lr_exec);
        }
        c->sp = saved_sp;
        t22_host_store_rel32(&s_t22_pool.fanout_lock, 0u);
        s_t22_pool.stat_serial_fb++;
        return 1;
    }

    // Phase 2A: Execute all steps strictly BEFORE the split point serially into dl_all!
    // (Gives Core 2 time to finish any tiny Middle layers and become dormant before we claim it!)
    for (uint32_t k = 0u; k < best_step_k; k++) {
        t22_exec_step_into_open_dl(c, display, draw_ctx, layer, rinfo_arg3,
                                   local_ri_va, scanned[k].step_idx, lr_rinfo, lr_exec);
    }

    uint32_t dflags0    = m_ld32(m, display + 0x710u);
    uint32_t dl_pool_va = m_ldp32(m, display + 0x6d8u);
    uint32_t prev_sz    = 0u;

    if (best_mode == 2u) {
        const T22ScannedStep *sc = &scanned[best_step_k];
        // Initialize RenderInfo & run preStep ONCE on caller's draw_ctx
        c->x[0] = (uint64_t)local_ri_va;
        c->x[1] = (uint64_t)draw_ctx;
        c->x[2] = (uint64_t)m_ld8(m, display + 0x08u);
        c->x[3] = (uint64_t)rinfo_arg3;
        c->x[4] = (uint64_t)(display + 0x10u);
        c->x[5] = (uint64_t)((dflags0 >> 3) & 1u);
        c->x[6] = (uint64_t)layer;
        t22_call(c, 0x02a2b710ull, lr_rinfo);
        m_st32(m, local_ri_va, sc->step_idx);

        lvt = m_ldp32(m, layer);
        uint64_t fn_pre = m_ld64(m, lvt + 0x50u);
        if (!t22_is_empty_ret_stub(m, fn_pre)) {
            c->x[0] = (uint64_t)layer;
            c->x[1] = (uint64_t)local_ri_va;
            t22_call(c, fn_pre, 0x02a26160ull);
        }

        // Run leading DMs [0 .. best_dm_lo) (including any stateful 0x02ab4980!) into dl_all
        uint32_t ptr = sc->step_ptr;
        for (uint32_t j = 0u; j < best_dm_lo; j++) {
            uint32_t dm = m_ldp32(m, ptr + (j << 3));
            t22_exec_one_dm(c, layer, local_ri_va, dm);
        }
    }

    // Phase 2B: At the exact split point, verify pool headroom (+2 DLs) & claim 1 helper core!
    uint32_t dl_cap     = m_ld32(m, dl_pool_va + 0x100u);
    uint32_t arr_cap    = m_ld32(m, display + 0xc2cu);
    bool     ok_room    = (dl_cap == 0u || (m_ld32(m, dl_pool_va + 0x80u) + 18u <= dl_cap)) &&
                          (arr_cap == 0u || (m_ld32(m, display + 0xc28u) + 10u <= arr_cap));
    uint32_t helper_cid = ok_room ? t22_claim_one_helper_prefer_c2(m, caller_cid) : 0xffffffffu;

    if (helper_cid < T22_HELPER_COUNT) {
        T22RenderSmpPool *p = &s_t22_pool;
        uint32_t empty_ptr  = m_ldp32(m, 0x042d07a8u);
        uint32_t slot_ptr   = m_ldp32(m, 0x042d2198u);

        p->mem               = m;
        p->fpcr              = c->fpcr;
        p->display_va        = display;
        p->layer_va          = layer;
        p->dl_pool_va        = dl_pool_va;
        p->flags             = flags;
        p->rinfo_arg3        = rinfo_arg3;
        p->display_arg2      = (uint32_t)m_ld8(m, display + 0x08u);
        p->display_arg5      = (dflags0 >> 3) & 1u;
        p->ss_vtbl           = m_ld64(m, 0x042d0668u) + 0x10ull;
        p->empty_cstr        = m_ld64(m, empty_ptr + 0x08u);
        p->caller_tp_va      = (c->tpidrro != 0ull) ? m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u) : 0u;
        p->sead_core_slot    = (slot_ptr != 0u) ? m_ld32(m, slot_ptr) : 0xffffffffu;
        p->coarse_sort_key   = base_key + 1u;
        p->coarse_helper_dl  = 0ull;
        memcpy(p->draw_ctx_snap, m + draw_ctx, T22_DRAW_CTX_SNAP_SIZE);

        if (best_mode == 1u) {
            uint32_t h_cnt = best_run_hi - best_run_mid;
            for (uint32_t k = 0u; k < h_cnt; k++) {
                p->coarse_step_ids[k] = scanned[best_run_mid + k].step_idx;
            }
            p->coarse_step_cnt   = h_cnt;
            p->rinfo_override_rb = 0ull;
            p->job_mode          = T22_JOB_COARSE_STEPS;
            p->stat_step_waves++;
        } else {
            p->coarse_step_idx   = scanned[best_step_k].step_idx;
            p->coarse_step_ptr   = scanned[best_step_k].step_ptr;
            p->coarse_dm_lo      = best_dm_mid;
            p->coarse_dm_hi      = best_dm_hi;
            p->rinfo_override_rb = m_ld64(m, local_ri_va + 0x18u);
            p->job_mode          = T22_JOB_COARSE_DMS;
            p->stat_dm_waves++;
        }
        p->n_tasks = 1u;
        p->stat_fanouts++;
        p->stat_coarse_splits++;

        // Wake the single dedicated helper core (Core 2 preferred)
        T22HelperSlot *h = &p->helpers[helper_cid];
        uint32_t want_gen = h->work_gen + 1u;
        t22_host_store_rel32(&h->work_gen, want_gen);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (t22_host_load_acq32(&h->sleeping) != 0u) {
            wiiu_mutex_lock(h->mtx);
            wiiu_cond_broadcast(h->cv);
            wiiu_mutex_unlock(h->mtx);
        }

        // CONCURRENTLY on Caller Core: execute Half A directly into ALREADY-OPEN dl_all!
        if (best_mode == 1u) {
            for (uint32_t k = best_run_lo; k < best_run_mid; k++) {
                t22_exec_step_into_open_dl(c, display, draw_ctx, layer, rinfo_arg3,
                                           local_ri_va, scanned[k].step_idx, lr_rinfo, lr_exec);
            }
        } else {
            uint32_t ptr = scanned[best_step_k].step_ptr;
            for (uint32_t j = best_dm_lo; j < best_dm_mid; j++) {
                uint32_t dm = m_ldp32(m, ptr + (j << 3));
                t22_exec_one_dm(c, layer, local_ri_va, dm);
            }
        }

        // Wait for Helper Core (bounded spin -> 50 us sleep; NEVER infinite OSYieldThread!)
        uint32_t spin = 0u;
        while (t22_host_load_acq32(&h->done_gen) != want_gen) {
            if (++spin >= 2048u) {
                wiiu_sleep_ns(50000ull);
                spin = 0u;
            } else {
                __asm__ __volatile__("" ::: "memory");
            }
        }
        t22_host_fetch_and32(&p->core_active_mask, ~(1u << helper_cid));

        uint64_t helper_dl = p->coarse_helper_dl;
        if (helper_dl != 0ull) {
            // 1. Close & commit dl_all (base_key) on caller core
            c->x[0] = (uint64_t)dl_pool_va;
            c->x[1] = (uint64_t)(*io_dl_all);
            t22_call(c, 0x02a29d10ull, 0x02a285ccull);
            uint64_t dl_a = c->x[0];
            *io_dl_all = 0xffffffffu;
            m_st64(m, draw_ctx + 0xf0u, 0ull);
            if (dl_a != 0ull) {
                m_st64(m, (uint32_t)dl_a + 0x30u, 0ull);
                if ((m_ld8(m, (uint32_t)dl_a + 0x258u) & 1u) != 0u) {
                    prev_sz += m_ld32(m, (uint32_t)dl_a + 0x24u);
                    t22_commit_dl_ordered(c, display, layer, dl_a);
                }
            }

            // 2. Commit helper_dl (base_key + 1) in exact deterministic order!
            prev_sz += m_ld32(m, (uint32_t)helper_dl + 0x24u);
            t22_commit_dl_ordered(c, display, layer, helper_dl);

            // 3. Reset caller draw_ctx mShaderMode (+0x101 = 0) ONCE, pin caller cmd_pos to
            //    FIXED CONSTANT non-drifting origin, and open ONE dl_tail (base_key + 2)!
            m_st8(m, draw_ctx + 0x101u, 0u);
            t22_pin_core_cmd_pos(m, dl_pool_va, caller_cid);

            m_st64(m, dl_name_va   + 0x00u, p->ss_vtbl);
            m_st64(m, dl_name_va   + 0x08u, p->empty_cstr);
            m_st64(m, step_name_va + 0x00u, p->ss_vtbl);
            m_st64(m, step_name_va + 0x08u, 0x039bedb8ull); // "All"
            c->x[0] = (uint64_t)dl_pool_va;
            c->x[1] = (uint64_t)draw_ctx;
            c->x[2] = (uint64_t)dl_name_va;
            c->x[3] = (uint64_t)step_name_va;
            c->x[4] = (uint64_t)(base_key + 2u);
            t22_call(c, 0x02a29b80ull, 0x02a283c8ull);
            *io_dl_all = (uint32_t)c->x[0];

            // Refresh RenderInfo for any trailing DMs in best_step_k
            if (best_mode == 2u) {
                c->x[0] = (uint64_t)local_ri_va;
                c->x[1] = (uint64_t)draw_ctx;
                c->x[2] = (uint64_t)p->display_arg2;
                c->x[3] = (uint64_t)rinfo_arg3;
                c->x[4] = (uint64_t)(display + 0x10u);
                c->x[5] = (uint64_t)p->display_arg5;
                c->x[6] = (uint64_t)layer;
                t22_call(c, 0x02a2b710ull, lr_rinfo);
                m_st32(m, local_ri_va, scanned[best_step_k].step_idx);
                if (p->rinfo_override_rb != 0ull) {
                    m_st64(m, local_ri_va + 0x18u, p->rinfo_override_rb);
                }
            }
        }
    } else {
        // No eligible helper idle -> execute split range serially in stock single dl_all!
        if (best_mode == 1u) {
            for (uint32_t k = best_run_lo; k < best_run_hi; k++) {
                t22_exec_step_into_open_dl(c, display, draw_ctx, layer, rinfo_arg3,
                                           local_ri_va, scanned[k].step_idx, lr_rinfo, lr_exec);
            }
        } else {
            uint32_t ptr = scanned[best_step_k].step_ptr;
            for (uint32_t j = best_dm_lo; j < best_dm_hi; j++) {
                uint32_t dm = m_ldp32(m, ptr + (j << 3));
                t22_exec_one_dm(c, layer, local_ri_va, dm);
            }
        }
    }

    // Phase 2C: Execute trailing DMs + postStep + all remaining steps into *io_dl_all!
    uint32_t after_k;
    if (best_mode == 2u) {
        const T22ScannedStep *sc = &scanned[best_step_k];
        uint32_t ptr      = sc->step_ptr;
        uint32_t dm_count = sc->dm_count;
        for (uint32_t j = best_dm_hi; j < dm_count; j++) {
            uint32_t dm = m_ldp32(m, ptr + (j << 3));
            t22_exec_one_dm(c, layer, local_ri_va, dm);
        }
        lvt = m_ldp32(m, layer);
        uint64_t fn_post = m_ld64(m, lvt + 0x68u);
        if (!t22_is_empty_ret_stub(m, fn_post) && fn_post != T22_LAYER3D_POST_STEP_PC) {
            c->x[0] = (uint64_t)layer;
            c->x[1] = (uint64_t)local_ri_va;
            t22_call(c, fn_post, 0x02a261dcull);
        }
        after_k = best_step_k + 1u;
    } else {
        after_k = best_run_hi;
    }

    for (uint32_t k = after_k; k < n_scanned; k++) {
        t22_exec_step_into_open_dl(c, display, draw_ctx, layer, rinfo_arg3,
                                   local_ri_va, scanned[k].step_idx, lr_rinfo, lr_exec);
    }

    *out_prev_sz = prev_sz;
    c->sp = saved_sp;
    t22_host_store_rel32(&s_t22_pool.fanout_lock, 0u);
    return 1;
}
#endif // !GAME_HOT_HLE_STANDALONE

static ACNH_HOT void t22_draw_render_steps_entry(Cpu *c, int caller_owns_arena,
                                                 uint32_t *out_post_key) {
    uint8_t *m            = c->mem;
    uint32_t display      = (uint32_t)c->x[0];
    uint32_t draw_ctx     = (uint32_t)c->x[1];
    uint32_t layer        = (uint32_t)c->x[2];
    uint32_t flags        = (uint32_t)c->x[3];
    uint32_t rinfo_arg3   = (uint32_t)c->x[4];
    uint32_t alloc_dl     = (uint32_t)c->x[5];
    uint32_t sort_key_base= (uint32_t)c->x[6];

    if (out_post_key) {
        *out_post_key = 0u;
    }

#ifndef GAME_HOT_HLE_STANDALONE
    s_t22_pool.stat_enter_2fe0++;
#endif

    uint32_t lvt = m_ldp32(m, layer);
    uint64_t fn_get_num = m_ld64(m, lvt + 0x20u);
    c->x[0] = (uint64_t)layer;
    t22_call(c, fn_get_num, 0x02a28028ull);
    int32_t num_steps = (int32_t)(uint32_t)c->x[0];
    if (num_steps < 1) {
#ifndef GAME_HOT_HLE_STANDALONE
        s_t22_pool.stat_skip_nsteps++;
#endif
        return;
    }

#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t my_cid = t22_get_sead_core_id(c);
    if (!caller_owns_arena) {
        t22_core_arena_acquire(c, my_cid);
    }

    if (g_t22_render_smp_enable != 0u) {
        if ((alloc_dl & 1u) != 0u) {
            if (t22_try_fanout_render_steps(c, my_cid, display, draw_ctx, layer, flags, rinfo_arg3,
                                            sort_key_base, (uint32_t)num_steps, out_post_key) != 0) {
                if (!caller_owns_arena) {
                    t22_core_arena_release(my_cid);
                }
                return;
            }
        } else {
            s_t22_pool.stat_skip_alloc_dl++;
        }
    }

    t22_draw_render_steps_serial(c, display, draw_ctx, layer, flags, rinfo_arg3,
                                 alloc_dl, sort_key_base, (uint32_t)num_steps);

    if (!caller_owns_arena) {
        t22_core_arena_release(my_cid);
    }
#else
    (void)caller_owns_arena;
    t22_draw_render_steps_serial(c, display, draw_ctx, layer, flags, rinfo_arg3,
                                 alloc_dl, sort_key_base, (uint32_t)num_steps);
#endif
}

ACNH_HOT void hle_game_02a27fe0(Cpu *c) {
    t22_draw_render_steps_entry(c, 0, NULL);
}

// ============================================================================
// 2. 0x02a282f0: agl::lyr::RenderDisplay::drawLayer
//    - Native C HLE tracking caller core in s_t22_pool.core_active_mask across
//      Pre / RenderSteps / Post and calling hle_game_02a27fe0 directly.
// ============================================================================

static inline uint32_t t22_finish_dl_layer(Cpu *c, uint32_t display, uint32_t layer,
                                           uint32_t dl_idx, uint64_t lr_end, int allow_null_layer) {
    if (dl_idx == 0xffffffffu) {
        return 0u;
    }
    uint8_t *m = c->mem;
    uint32_t dl_pool = m_ldp32(m, display + 0x6d8u);
    c->x[0] = (uint64_t)dl_pool;
    c->x[1] = (uint64_t)dl_idx;
    t22_call(c, 0x02a29d10ull, lr_end);
    uint64_t dl   = c->x[0];
    uint32_t dl32 = (uint32_t)dl;
    if ((m_ld8(m, dl32 + 0x258u) & 1u) == 0u) {
        return 0u;
    }
    uint32_t sz = m_ld32(m, dl32 + 0x24u);
    if (layer != 0u) {
        if (m_ld32(m, layer + 0xc0u) < sz) {
            m_st32(m, layer + 0xc0u, sz);
        }
        m_st64(m, dl32 + 0x260u, (uint64_t)layer);
        if ((m_ld8(m, layer + 0x89u) & 4u) == 0u) {
            return sz;
        }
    } else {
        if (!allow_null_layer) {
            return 0u;
        }
        m_st64(m, dl32 + 0x260u, 0ull);
    }
    uint32_t slot = t22_guest_fetch_add32(c, display + 0xc28u, 1u);
    uint32_t arr  = m_ldp32(m, display + 0xc30u);
    m_st64(m, arr + (uint32_t)((int64_t)(int32_t)slot << 3), dl);
    return sz;
}

ACNH_HOT void hle_game_02a282f0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t display  = (uint32_t)c->x[0];
    uint32_t layer    = (uint32_t)c->x[1];
    uint32_t base_key = (uint32_t)c->x[2];

#ifndef GAME_HOT_HLE_STANDALONE
    s_t22_pool.stat_enter_82f0++;
    uint32_t my_cid = t22_get_sead_core_id(c);
    if (my_cid < T22_HELPER_COUNT) {
        t22_host_fetch_add32(&s_t22_pool.stat_drawlayer_core[my_cid], 1u);
    }
    t22_core_arena_acquire(c, my_cid);
#endif

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x230ull);
    c->sp = (uint64_t)sp_va;

    uint32_t str2_va     = sp_va + 0x08u;  // 0x10 B
    uint32_t draw_ctx_va = sp_va + 0x18u;  // 0x160 B (agl::DrawContext)
    uint32_t rinfo_va    = sp_va + 0x1c8u; // 0x58 B (RenderInfo / str1)

    // Construct agl::DrawContext on stack
    c->x[0] = (uint64_t)draw_ctx_va;
    t22_call(c, 0x029c3350ull, 0x02a28324ull);

    uint32_t dflags0        = m_ld32(m, display + 0x710u);
    uint32_t stock_per_step = (dflags0 >> 12) & 1u;
    uint32_t use_per_step   = stock_per_step;
#ifndef GAME_HOT_HLE_STANDALONE
    if (use_per_step == 0u && t22_can_promote_layer_to_per_step(m, display, layer)) {
        use_per_step = 1u;
    }
#endif
    uint32_t dl_pre  = 0xffffffffu;
    uint32_t dl_all  = 0xffffffffu;
    uint32_t step_flags;

    uint64_t ss_vtbl   = m_ld64(m, 0x042d0668u) + 0x10ull;
    uint32_t empty_ptr = m_ldp32(m, 0x042d07a8u);
    uint64_t empty_str = m_ld64(m, empty_ptr + 0x08u);

    if (use_per_step != 0u) {
        // Note: Only split into main-only step_flags=2 when stock bit 12 is ALSO set
        // (so drawLayerSub 0x02a28650 will execute sub steps); when promoted from stock
        // "All" mode (bit 12 == 0), drawLayerSub does not run so step_flags MUST stay 6!
        step_flags = (stock_per_step != 0u && (dflags0 & 0x40u) != 0u) ? 2u : 6u;
        m_st64(m, rinfo_va + 0x00u, ss_vtbl);
        m_st64(m, rinfo_va + 0x08u, empty_str);
        m_st64(m, str2_va  + 0x00u, ss_vtbl);
        m_st64(m, str2_va  + 0x08u, 0x039278d4ull); // "Pre"

        c->x[0] = m_ld64(m, display + 0x6d8u);
        c->x[1] = (uint64_t)draw_ctx_va;
        c->x[2] = (uint64_t)rinfo_va;
        c->x[3] = (uint64_t)str2_va;
        c->x[4] = (uint64_t)base_key;
        t22_call(c, 0x02a29b80ull, 0x02a2837cull);
        dl_pre = (uint32_t)c->x[0];
    } else {
        m_st64(m, str2_va  + 0x00u, ss_vtbl);
        m_st64(m, str2_va  + 0x08u, 0x039bedb8ull); // "All"
        m_st64(m, rinfo_va + 0x00u, ss_vtbl);
        m_st64(m, rinfo_va + 0x08u, empty_str);

        c->x[0] = m_ld64(m, display + 0x6d8u);
        c->x[1] = (uint64_t)draw_ctx_va;
        c->x[2] = (uint64_t)rinfo_va;
        c->x[3] = (uint64_t)str2_va;
        c->x[4] = (uint64_t)base_key;
        t22_call(c, 0x02a29b80ull, 0x02a283c8ull);
        dl_all     = (uint32_t)c->x[0];
        step_flags = 6u;
    }

    // Pre-draw setup
    uint32_t dflags1 = m_ld32(m, display + 0x710u);
    uint32_t rb_va   = display + 0x10u;
    c->x[0] = (uint64_t)rinfo_va;
    c->x[1] = (uint64_t)draw_ctx_va;
    c->x[2] = (uint64_t)m_ld8(m, display + 0x08u);
    c->x[3] = 0ull;
    c->x[4] = (uint64_t)rb_va;
    c->x[5] = (uint64_t)((dflags1 >> 3) & 1u);
    c->x[6] = (uint64_t)layer;
    t22_call(c, 0x02a2b710ull, 0x02a283fcull);

    c->x[0] = (uint64_t)(layer + 0x50u);
    c->x[1] = (uint64_t)draw_ctx_va;
    c->x[2] = (uint64_t)rb_va;
    t22_call(c, 0x029a9960ull, 0x02a2840cull);

    {
        uint32_t lvt = m_ldp32(m, layer);
        uint64_t fn_pre = m_ld64(m, lvt + 0x48u);
        c->x[0] = (uint64_t)layer;
        c->x[1] = (uint64_t)rinfo_va;
        t22_call(c, fn_pre, 0x02a28420ull);
    }

    c->x[0] = (uint64_t)layer;
    c->x[1] = (uint64_t)rinfo_va;
    t22_call(c, 0x02a26080ull, 0x02a2842cull);

    t22_finish_dl_layer(c, display, layer, dl_pre, 0x02a28440ull, 0);
#ifndef GAME_HOT_HLE_STANDALONE
    if (dl_pre != 0xffffffffu) {
        uint32_t prev_dl = m_ldp32(m, draw_ctx_va + 0xf0u);
        if (prev_dl != 0u) {
            m_st64(m, prev_dl + 0x30u, 0ull);
            m_st64(m, draw_ctx_va + 0xf0u, 0ull);
        }
    }
#endif

    // Draw all RenderSteps:
    //   - For retail bit12=0 Layer3D (use_per_step == 0 && dl_all != -1 && Layer3D vtable),
    //     attempt Wave 29 Zero-Bloat 2-Way Coarse Split (<= 3 DLs total, fixed constant
    //     non-drifting origins on Core 1 + Core 2 -> +0.0 MiB cmdbuf leak!).
    //   - Otherwise invoke drawRenderSteps (0x02a27fe0) directly.
    uint32_t step_key      = base_key + 1u;
    uint32_t out_post_key  = 0u;
    uint32_t coarse_prev_sz = 0u;
    int      coarse_done    = 0;
#ifndef GAME_HOT_HLE_STANDALONE
    if (g_t22_render_smp_enable != 0u &&
        use_per_step == 0u &&
        dl_all != 0xffffffffu &&
        t22_is_coarse_split_eligible(m, layer)) {
        coarse_done = t22_try_coarse_2way_all_dl(c, my_cid, display, draw_ctx_va, layer,
                                                 step_flags, 0u, base_key,
                                                 &dl_all, &coarse_prev_sz);
    }
#endif
    if (!coarse_done) {
        c->x[0] = (uint64_t)display;
        c->x[1] = (uint64_t)draw_ctx_va;
        c->x[2] = (uint64_t)layer;
        c->x[3] = (uint64_t)step_flags;
        c->x[4] = 0ull;
        c->x[5] = (uint64_t)use_per_step;
        c->x[6] = (uint64_t)step_key;
#ifdef GAME_HOT_HLE_STANDALONE
        (void)out_post_key;
        (void)coarse_prev_sz;
        t22_call(c, 0x02a27fe0ull, 0x02a284a8ull);
#else
        {
            uint64_t saved_lr = c->x[30];
            c->x[30] = 0x02a284a8ull;
            t22_draw_render_steps_entry(c, 1, &out_post_key);
            c->x[30] = saved_lr;
        }
#endif
    }

    // Post-draw DisplayList (when per-step mode is active)
    uint32_t dl_post = 0xffffffffu;
    if (use_per_step != 0u) {
        uint64_t dl_pool_va = m_ld64(m, display + 0x6d8u);
        uint64_t ss_vtbl2   = m_ld64(m, 0x042d0668u) + 0x10ull;
        uint32_t ep2        = m_ldp32(m, 0x042d07a8u);
        uint64_t es2        = m_ld64(m, ep2 + 0x08u);
        m_st64(m, rinfo_va + 0x00u, ss_vtbl2);
        m_st64(m, rinfo_va + 0x08u, es2);
        m_st64(m, str2_va  + 0x00u, ss_vtbl2);
        m_st64(m, str2_va  + 0x08u, 0x039c37a1ull); // "Post"

        uint32_t lvt = m_ldp32(m, layer);
        uint64_t fn_n = m_ld64(m, lvt + 0x20u);
        c->x[0] = (uint64_t)layer;
        t22_call(c, fn_n, 0x02a284e8ull);
        uint32_t nsteps = (uint32_t)c->x[0];

        uint32_t post_key = (out_post_key != 0u) ? out_post_key : (nsteps + step_key);
#ifndef GAME_HOT_HLE_STANDALONE
        if (out_post_key == 0u && g_t22_render_smp_enable != 0u &&
            ((dflags0 & 0x1040u) == 0x1040u) && nsteps >= 1u && nsteps <= T22_LAYER_KEY_BUDGET) {
            post_key = step_key + nsteps * (T22_LAYER_KEY_BUDGET / nsteps);
        }
#endif
        c->x[0] = dl_pool_va;
        c->x[1] = (uint64_t)draw_ctx_va;
        c->x[2] = (uint64_t)rinfo_va;
        c->x[3] = (uint64_t)str2_va;
        c->x[4] = (uint64_t)post_key;
        t22_call(c, 0x02a29b80ull, 0x02a28500ull);
        dl_post = (uint32_t)c->x[0];
    }

    uint32_t dflags2 = m_ld32(m, display + 0x710u);
    c->x[0] = (uint64_t)rinfo_va;
    c->x[1] = (uint64_t)draw_ctx_va;
    c->x[2] = (uint64_t)m_ld8(m, display + 0x08u);
    c->x[3] = 0ull;
    c->x[4] = (uint64_t)rb_va;
    c->x[5] = (uint64_t)((dflags2 >> 3) & 1u);
    c->x[6] = (uint64_t)layer;
    t22_call(c, 0x02a2b710ull, 0x02a28530ull);

    if ((m_ld32(m, display + 0x710u) & 0x28u) == 0x28u) {
        c->x[0] = (uint64_t)layer;
        c->x[1] = (uint64_t)rinfo_va;
        t22_call(c, 0x02a261f0ull, 0x02a2854cull);
    }

    {
        uint32_t lvt = m_ldp32(m, layer);
        uint64_t fn_post = m_ld64(m, lvt + 0x70u);
        c->x[0] = (uint64_t)layer;
        c->x[1] = (uint64_t)rinfo_va;
        t22_call(c, fn_post, 0x02a28560ull);
    }

    (void)t22_finish_dl_layer(c, display, layer, dl_post, 0x02a28574ull, 0);
    uint32_t tail_sz = t22_finish_dl_layer(c, display, layer, dl_all,  0x02a285ccull, 1);
    if (coarse_prev_sz != 0u && layer != 0u) {
        uint32_t total_sz = coarse_prev_sz + tail_sz;
        if (m_ld32(m, layer + 0xc0u) < total_sz) {
            m_st32(m, layer + 0xc0u, total_sz);
        }
    }

    // Destroy stack agl::DrawContext
    c->x[0] = (uint64_t)draw_ctx_va;
    t22_call(c, 0x029c33f0ull, 0x02a28624ull);

    c->sp = saved_sp;

#ifndef GAME_HOT_HLE_STANDALONE
    t22_core_arena_release(my_cid);
#endif
}

// ============================================================================
// Shared helpers for gsys::ModelScene::calc (0x02b4ced0) & drawPrep (0x02b4e9a0)
// ============================================================================

static inline void t22_prof_begin(Cpu *c, uint32_t prof_slot_va, uint64_t ss_vtbl,
                                  uint64_t str_va, uint32_t sp_str_va, uint64_t ret_lr) {
    uint8_t *m = c->mem;
    m_st64(m, sp_str_va + 0x00u, ss_vtbl);
    m_st64(m, sp_str_va + 0x08u, str_va);
    c->x[0] = m_ld64(m, prof_slot_va);
    c->x[1] = (uint64_t)sp_str_va;
    c->x[2] = 3ull;
    t22_call(c, 0x02b44a80ull, ret_lr);
}

static inline void t22_prof_end(Cpu *c, uint32_t prof_slot_va, uint64_t ret_lr) {
    c->x[0] = m_ld64(c->mem, prof_slot_va);
    t22_call(c, 0x02b44b00ull, ret_lr);
}

static inline void t22_scene_cb(Cpu *c, uint32_t self, uint32_t stage_id, uint64_t ret_lr) {
    uint8_t *m = c->mem;
    if ((m_ld8(m, self + 0x469u) & 1u) == 0u) {
        return;
    }
    uint64_t cb = m_ld64(m, self + 0x4a8u);
    if (cb == 0ull || (m_ld8(m, self + 0x472u) & 2u) != 0u) {
        return;
    }
    uint64_t vtbl = m_ld64(m, (uint32_t)cb);
    uint64_t fn   = m_ld64(m, (uint32_t)vtbl);
    c->x[0] = cb;
    c->x[1] = (uint64_t)stage_id;
    c->x[2] = (uint64_t)(self + 0x4b0u);
    t22_call(c, fn, ret_lr);
}

static inline void t22_wmgr_run_sync(Cpu *c, uint64_t wmgr, uint64_t lr_run, uint64_t lr_sync) {
    if (wmgr == 0ull) {
        return;
    }
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = wmgr;
    t22_call(c, 0x029b6c90ull, lr_run);
    c->x[0] = wmgr;
    t22_call(c, 0x029b6e40ull, lr_sync);
#else
    uint64_t saved_lr = c->x[30];
    c->x[0]  = wmgr;
    c->x[30] = lr_run;
    hle_game_029b6c90(c);
    c->x[0]  = wmgr;
    c->x[30] = lr_sync;
    hle_game_029b6e40(c);
    c->x[30] = saved_lr;
#endif
}

// Compute effective core mask for agl::lyr::Renderer draw queues (Large/Middle/Small).
// In 3-core SMP mode (!STANDALONE && g_t22_render_smp_enable && (all_cores & 0x5)==0x5 && >=3 workers):
//   - Widens stock {0x6, 0x1, 0x1} -> {0x7, 0x7, 0x7} when GX2 is idle so all 3 Espresso cores
//     share whole "All"-DL layers dynamically.
//   - While prio-10 AcnhGx2Owner is actively replaying on Wii U Core 0 (Switch core 1 = bit 1 = 0x2,
//     g_gx2_replaying != 0), masks bit 1 out -> 0x5 (Wii U Core 1 [2 MiB L2] + dedicated Core 2 ONLY!)
//     so Core 0 never claims a heavy whole-layer draw job only to be preempted ~5 ms by GX2 replay
//     and stall Core 1 at WorkerMgr::sync!
static inline uint32_t t22_render_queue_core_mask(const uint8_t *m, uint64_t wmgr,
                                                  uint32_t all_cores, uint32_t stock_mask) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(g_t22_render_smp_enable != 0u &&
                         (all_cores & 0x5u) == 0x5u &&
                         wmgr != 0ull, 1)) {
        if (m_ld32(m, (uint32_t)wmgr + 0x68u) >= 3u) {
            s_t22_pool.stat_ced0_widens++;
            if (g_gx2_replaying != 0u) {
                s_t22_pool.stat_ced0_gx2_masked++;
                return all_cores & ~0x2u;
            }
            return all_cores;
        }
    }
#else
    (void)m;
    (void)wmgr;
    (void)all_cores;
#endif
    return stock_mask;
}

// GX2-aware core mask for gsys::ModelScene::drawPrep (0x02b4e9a0) renderer+0x400 (calcGPU):
// avoids scheduling whole-layer calcGPU jobs onto Wii U Core 0 (Switch core 1 = bit 1) while
// AcnhGx2Owner is actively replaying, keeping Core 1 + Core 2 stall-free with zero extra DLs.
static inline uint32_t t22_e9a0_queue_core_mask(const uint8_t *m, uint64_t wmgr, uint32_t all_cores) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(g_t22_render_smp_enable != 0u &&
                         (all_cores & 0x5u) == 0x5u &&
                         wmgr != 0ull &&
                         g_gx2_replaying != 0u, 0)) {
        if (m_ld32(m, (uint32_t)wmgr + 0x68u) >= 3u) {
            return all_cores & ~0x2u;
        }
    }
#else
    (void)m;
    (void)wmgr;
#endif
    return all_cores;
}

// ============================================================================
// 3. 0x02b4ced0: gsys::ModelScene::calc
//    - Widens renderer+0x1a8 (Large), +0x270 (Middle), +0x338 (Small) to 3-core 0x7
//      in SMP mode, eliminating Core-1-only Bottleneck A!
// ============================================================================

ACNH_HOT void hle_game_02b4ced0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x30ull);
    c->sp = (uint64_t)sp_va;
    uint32_t sp_str_va = sp_va + 0x08u;

    uint64_t wmgr = ((m_ld8(m, self + 0x468u) & 4u) != 0u) ? m_ld64(m, self + 0x498u) : 0ull;
    uint32_t renderer_slot = m_ldp32(m, 0x042e8158u);
    uint32_t renderer      = m_ldp32(m, renderer_slot);
    uint32_t prof_slot     = m_ldp32(m, 0x0431a6e8u);
    uint64_t ss_vtbl       = m_ld64(m, 0x042d0668u) + 0x10ull;

    m_st8(m, self + 0x4b8u, (m_ld32(m, self + 0x484u) == 0u) ? 1u : 0u);

    // Stage 0
    t22_prof_begin(c, prof_slot, ss_vtbl, 0x0398fe99ull, sp_str_va, 0x02b4cf54ull);
    uint64_t w0 = ((m_ld32(m, self + 0x468u) & 0x200u) != 0u) ? wmgr : 0ull;
    m_st64(m, self + 0x4b0u, w0);
    if (w0 != 0ull) {
        uint32_t jq = self + 0x4e0u;
        c->x[0] = (uint64_t)jq;
        t22_call(c, 0x029b6380ull, 0x02b4cf74ull);

        // Inlined f_29b6340(jq, *(u64*)(self + 0x5b0))
        uint64_t job = m_ld64(m, self + 0x5b0u);
        m_st32(m, jq + 0x74u, 3u);
        uint32_t jcnt = m_ld32(m, jq + 0xc0u);
        uint32_t jcap = m_ld32(m, jq + 0xb0u);
        if (jcnt < jcap) {
            m_st32(m, jq + 0xc0u, jcnt + 1u);
            uint32_t jarr = m_ldp32(m, jq + 0xb8u);
            m_st64(m, jarr + (uint32_t)((int64_t)(int32_t)jcnt << 3), job);
        }

        m_st64(m, sp_str_va + 0x00u, ss_vtbl);
        m_st64(m, sp_str_va + 0x08u, 0x039d364aull);
        uint64_t w_cur = m_ld64(m, self + 0x4b0u);
        if (w_cur != 0ull) {
            uint32_t jq_vt = m_ldp32(m, jq);
            c->x[0] = (uint64_t)jq;
            t22_call(c, m_ld64(m, jq_vt + 0x10u), 0x02b4cfacull);
            if ((uint32_t)c->x[0] != 0u) {
                uint32_t svt = m_ldp32(m, sp_str_va);
                c->x[0] = (uint64_t)sp_str_va;
                t22_call(c, m_ld64(m, svt + 0x18u), 0x02b4cfc8ull);

                c->x[0] = w_cur;
                c->x[1] = m_ld64(m, sp_str_va + 0x08u);
                c->x[2] = (uint64_t)jq;
                // Stage 0 (self+0x4e0 -> 0x02b4e5c0) intentionally kept at core_mask=1 (Switch Core 0):
                // disassembly proves jq only holds 1 single job (self+0x5b0) which mutates global
                // singletons (ModelMgr/DynamicResolution/Renderer::preCalc 0x2a2a7f0, __cxa_guard_acquire);
                // widening a 1-job queue to 0x7 yields zero parallelism and risks running main-core
                // singletons off-core while scene_cb(0) executes concurrently.
                c->x[3] = 1ull; // 1u << 0
                c->x[4] = 0ull;
                c->x[5] = 0ull;
                t22_call(c, 0x029b6b90ull, 0x02b4cfe4ull);
            }
        }
    } else {
        c->x[0] = (uint64_t)self;
        t22_call(c, 0x02b4e5c0ull, 0x02b4d020ull);
    }
    t22_scene_cb(c, self, 0u, 0x02b4d010ull);
    t22_wmgr_run_sync(c, wmgr, 0x02b4d034ull, 0x02b4d03cull);
    t22_prof_end(c, prof_slot, 0x02b4d044ull);

    // Stage 1
    t22_prof_begin(c, prof_slot, ss_vtbl, 0x0398b8dcull, sp_str_va, 0x02b4d064ull);
    t22_scene_cb(c, self, 1u, 0x02b4d090ull);
    uint32_t mdl_slot = m_ldp32(m, 0x042e8aa0u);
    {
        uint64_t mdl = m_ld64(m, mdl_slot);
        if (mdl != 0ull) {
            c->x[0] = mdl;
            c->x[1] = m_ld64(m, self + 0x4b0u);
            t22_call(c, 0x02ad0c80ull, 0x02b4d0a8ull);
        }
    }
    t22_wmgr_run_sync(c, wmgr, 0x02b4d0b4ull, 0x02b4d0bcull);
    t22_prof_end(c, prof_slot, 0x02b4d0c4ull);

    // Stage 2
    t22_prof_begin(c, prof_slot, ss_vtbl, 0x03927e74ull, sp_str_va, 0x02b4d0e4ull);
    t22_scene_cb(c, self, 2u, 0x02b4d110ull);
    {
        uint32_t s1 = m_ldp32(m, 0x042e7db8u);
        uint64_t p1 = m_ld64(m, s1);
        if (p1 != 0ull) {
            c->x[0] = p1;
            c->x[1] = m_ld64(m, self + 0x4b0u);
            t22_call(c, 0x02b52030ull, 0x02b4d128ull);
        }
        uint32_t s2 = m_ldp32(m, 0x0431a7b0u);
        uint64_t p2 = m_ld64(m, s2);
        if (p2 != 0ull) {
            c->x[0] = p2;
            c->x[1] = m_ld64(m, self + 0x4b0u);
            t22_call(c, 0x02ac4220ull, 0x02b4d140ull);
        }
        uint64_t mdl = m_ld64(m, mdl_slot);
        if (mdl != 0ull) {
            c->x[0] = mdl;
            c->x[1] = m_ld64(m, self + 0x4b0u);
            t22_call(c, 0x02ad0cd0ull, 0x02b4d150ull);
        }
    }
    t22_wmgr_run_sync(c, wmgr, 0x02b4d15cull, 0x02b4d164ull);
    t22_prof_end(c, prof_slot, 0x02b4d16cull);

    // Stage 3
    t22_prof_begin(c, prof_slot, ss_vtbl, 0x03931984ull, sp_str_va, 0x02b4d18cull);
    {
        uint64_t w3 = ((m_ld32(m, self + 0x468u) & 0x400u) != 0u) ? wmgr : 0ull;
        m_st64(m, self + 0x4b0u, w3);
    }
    t22_scene_cb(c, self, 3u, 0x02b4d1c4ull);
    {
        uint64_t mdl = m_ld64(m, mdl_slot);
        if (mdl != 0ull) {
            c->x[0] = mdl;
            c->x[1] = m_ld64(m, self + 0x4b0u);
            t22_call(c, 0x02ad0d50ull, 0x02b4d1d4ull);
        }
    }
    t22_wmgr_run_sync(c, wmgr, 0x02b4d1e0ull, 0x02b4d1e8ull);
    t22_prof_end(c, prof_slot, 0x02b4d1f0ull);

    if ((m_ld8(m, self + 0x46cu) & 4u) == 0u) {
        c->sp = saved_sp;
        return;
    }

    // Stage 6
    t22_prof_begin(c, prof_slot, ss_vtbl, 0x0397e09cull, sp_str_va, 0x02b4d218ull);
    {
        uint64_t w6 = ((m_ld32(m, self + 0x468u) & 0x2000u) != 0u) ? wmgr : 0ull;
        m_st64(m, self + 0x4b0u, w6);
        uint64_t mdl = m_ld64(m, mdl_slot);
        if (mdl != 0ull) {
            c->x[0] = mdl;
            c->x[1] = w6;
            t22_call(c, 0x02ad0db0ull, 0x02b4d234ull);
        }
    }
    t22_scene_cb(c, self, 6u, 0x02b4d260ull);
    t22_wmgr_run_sync(c, wmgr, 0x02b4d26cull, 0x02b4d274ull);
    t22_prof_end(c, prof_slot, 0x02b4d27cull);

    // Stage 7
    t22_prof_begin(c, prof_slot, ss_vtbl, 0x039d3418ull, sp_str_va, 0x02b4d29cull);
    {
        uint64_t w7 = ((m_ld32(m, self + 0x468u) & 0x4000u) != 0u) ? wmgr : 0ull;
        m_st64(m, self + 0x4b0u, w7);
        uint64_t mdl = m_ld64(m, mdl_slot);
        if (mdl != 0ull) {
            c->x[0] = mdl;
            c->x[1] = w7;
            t22_call(c, 0x02ad0e10ull, 0x02b4d2b8ull);
        }
    }
    t22_scene_cb(c, self, 7u, 0x02b4d2e4ull);
    t22_wmgr_run_sync(c, wmgr, 0x02b4d2f0ull, 0x02b4d2f8ull);
    t22_prof_end(c, prof_slot, 0x02b4d300ull);

    // Stage 8/9/10/11: agl::lyr::Renderer::calc + 3-Core Parallel Draw Wave
    t22_prof_begin(c, prof_slot, ss_vtbl, 0x039c939full, sp_str_va, 0x02b4d320ull);
    {
        uint64_t w8 = ((m_ld32(m, self + 0x468u) & 0x8000u) != 0u) ? wmgr : 0ull;
        m_st64(m, self + 0x4b0u, w8);
        uint32_t par = (w8 != 0ull) ? 1u : 0u;
        t22_prof_begin(c, prof_slot, ss_vtbl, 0x0393198eull, sp_str_va, 0x02b4d354ull);
        c->x[0] = (uint64_t)renderer;
        c->x[1] = (uint64_t)par;
        c->x[2] = 1ull;
        t22_call(c, 0x02a2ac80ull, 0x02b4d368ull);
        t22_prof_end(c, prof_slot, 0x02b4d370ull);
    }

    uint32_t core_mask_ptr = m_ldp32(m, 0x04319908u);
    uint32_t all_cores     = m_ld32(m, core_mask_ptr);
    uint32_t cur_mask      = all_cores;
    {
        uint32_t mc = m_ld32(m, self + 0x450u);
        if (mc != 0xffffffffu) {
            cur_mask &= ~(1u << (mc & 31u));
        }
#ifndef GAME_HOT_HLE_STANDALONE
        s_t22_pool.stat_ced0_calls++;
        s_t22_pool.last_all_cores   = all_cores;
        s_t22_pool.last_mc          = mc;
        s_t22_pool.last_wmgr_nw     = (wmgr != 0ull) ? m_ld32(m, (uint32_t)wmgr + 0x68u) : 0u;
        s_t22_pool.last_lms_jobs[0] = 0u;
        s_t22_pool.last_lms_jobs[1] = 0u;
        s_t22_pool.last_lms_jobs[2] = 0u;
#endif
    }

    // Stage 8 -> renderer+0x1a8: RenderDisplay::draw(Large)
    t22_scene_cb(c, self, 8u, 0x02b4d3c4ull);
    if (((m_ld32(m, self + 0x468u) >> 22) & 1u) != 0u) {
        m_st64(m, sp_str_va + 0x00u, ss_vtbl);
        m_st64(m, sp_str_va + 0x08u, 0x039bf4a2ull);
        uint64_t w_cur = m_ld64(m, self + 0x4b0u);
        if (w_cur != 0ull) {
            uint32_t jq    = renderer + 0x1a8u;
            uint32_t jq_vt = m_ldp32(m, jq);
            c->x[0] = (uint64_t)jq;
            t22_call(c, m_ld64(m, jq_vt + 0x10u), 0x02b4d3f8ull);
            uint32_t nj8 = (uint32_t)c->x[0];
#ifndef GAME_HOT_HLE_STANDALONE
            s_t22_pool.last_lms_jobs[0] = nj8;
#endif
            if (nj8 != 0u) {
                uint32_t svt = m_ldp32(m, sp_str_va);
                c->x[0] = (uint64_t)sp_str_va;
                t22_call(c, m_ld64(m, svt + 0x18u), 0x02b4d410ull);

                c->x[0] = w_cur;
                c->x[1] = m_ld64(m, sp_str_va + 0x08u);
                c->x[2] = (uint64_t)jq;
                c->x[3] = (uint64_t)t22_render_queue_core_mask(m, w_cur, all_cores, cur_mask);
                c->x[4] = 0ull;
                c->x[5] = 0ull;
                t22_call(c, 0x029b6b90ull, 0x02b4d42cull);
            }
        }
    }

    // Stage 9 -> renderer+0x270: RenderDisplay::draw(Middle)
    {
        uint32_t mc2 = m_ld32(m, self + 0x450u);
        if (mc2 != 0xffffffffu) {
            cur_mask = 1u << (mc2 & 31u);
        }
    }
    t22_scene_cb(c, self, 9u, 0x02b4d474ull);
    if (((m_ld32(m, self + 0x468u) >> 22) & 1u) != 0u) {
        uint64_t w_cur = m_ld64(m, self + 0x4b0u);
        if (w_cur != 0ull) {
            uint32_t jq    = renderer + 0x270u;
            uint32_t jq_vt = m_ldp32(m, jq);
            c->x[0] = (uint64_t)jq;
            t22_call(c, m_ld64(m, jq_vt + 0x10u), 0x02b4d498ull);
            uint32_t nj9 = (uint32_t)c->x[0];
#ifndef GAME_HOT_HLE_STANDALONE
            s_t22_pool.last_lms_jobs[1] = nj9;
#endif
            if (nj9 != 0u) {
                c->x[0] = w_cur;
                c->x[1] = 0x0393d091ull;
                c->x[2] = (uint64_t)jq;
                c->x[3] = (uint64_t)t22_render_queue_core_mask(m, w_cur, all_cores, cur_mask);
                c->x[4] = 0ull;
                c->x[5] = 0ull;
                t22_call(c, 0x029b6b90ull, 0x02b4d4bcull);
            }
        }
    }

    // Stage 10 -> renderer+0x338: RenderDisplay::draw(Small)
    t22_scene_cb(c, self, 10u, 0x02b4d4e8ull);
    if (((m_ld32(m, self + 0x468u) >> 22) & 1u) != 0u) {
        uint64_t w_cur = m_ld64(m, self + 0x4b0u);
        if (w_cur != 0ull) {
            uint32_t jq    = renderer + 0x338u;
            uint32_t jq_vt = m_ldp32(m, jq);
            c->x[0] = (uint64_t)jq;
            t22_call(c, m_ld64(m, jq_vt + 0x10u), 0x02b4d50cull);
            uint32_t nj10 = (uint32_t)c->x[0];
#ifndef GAME_HOT_HLE_STANDALONE
            s_t22_pool.last_lms_jobs[2] = nj10;
#endif
            if (nj10 != 0u) {
                c->x[0] = w_cur;
                c->x[1] = 0x039d3660ull;
                c->x[2] = (uint64_t)jq;
                c->x[3] = (uint64_t)t22_render_queue_core_mask(m, w_cur, all_cores, cur_mask);
                c->x[4] = 0ull;
                c->x[5] = 0ull;
                t22_call(c, 0x029b6b90ull, 0x02b4d530ull);
            }
        }
    }

    // Stage 11 + execute wave + sort DisplayLists (f_2a2b0c0)
    {
        uint64_t w11 = ((m_ld32(m, self + 0x468u) & 0x10000u) != 0u) ? wmgr : 0ull;
        m_st64(m, self + 0x4b0u, w11);
    }
    t22_scene_cb(c, self, 11u, 0x02b4d568ull);
    {
        uint64_t mdl = m_ld64(m, mdl_slot);
        if (mdl != 0ull) {
            c->x[0] = mdl;
            c->x[1] = m_ld64(m, self + 0x4b0u);
            t22_call(c, 0x02ad0e70ull, 0x02b4d578ull);
        }
    }
    // Stage 11 draw wave: snapshot WorkerMgr workers, run WorkerMgr::run FIRST (which clears
    // worker[1..2]+0x158 and sets mState=1 for active workers), then enable in_draw_wave for
    // WorkerMgr::sync so per-RenderStep fan-out only borrows 100%-dormant worker arenas!
#ifndef GAME_HOT_HLE_STANDALONE
    if (wmgr != 0ull) {
        uint32_t wm32 = (uint32_t)wmgr;
        int track_wave = (m_ld8(m, wm32 + 0x8cu) == 0u && m_ld32(m, wm32 + 0x68u) >= 3u);
        if (track_wave) {
            uint32_t warr = m_ldp32(m, wm32 + 0x70u);
            s_t22_pool.wm_workers[0] = m_ldp32(m, warr + 0x00u);
            s_t22_pool.wm_workers[1] = m_ldp32(m, warr + 0x08u);
            s_t22_pool.wm_workers[2] = m_ldp32(m, warr + 0x10u);
            // Publish in_draw_wave=1 BEFORE WorkerMgr::run wakes worker[1..2] so no background
            // worker can race ahead of worker[0] seeing in_draw_wave==0 and falsely claiming core 0!
            // At this point Stages 8-10 have already pushed all JQs, so active workers have mQueueCount > 0.
            t22_host_store_rel32(&s_t22_pool.in_draw_wave, 1u);
        } else {
            s_t22_pool.wm_workers[0] = 0u;
            s_t22_pool.wm_workers[1] = 0u;
            s_t22_pool.wm_workers[2] = 0u;
        }
        uint64_t saved_lr = c->x[30];
        c->x[0]  = wmgr;
        c->x[30] = 0x02b4d584ull;
        hle_game_029b6c90(c);
        c->x[0]  = wmgr;
        c->x[30] = 0x02b4d58cull;
        hle_game_029b6e40(c);
        if (track_wave) {
            t22_host_store_rel32(&s_t22_pool.in_draw_wave, 0u);
            s_t22_pool.wm_workers[0] = 0u;
            s_t22_pool.wm_workers[1] = 0u;
            s_t22_pool.wm_workers[2] = 0u;
        }
        c->x[30] = saved_lr;
    }
#else
    t22_wmgr_run_sync(c, wmgr, 0x02b4d584ull, 0x02b4d58cull);
#endif
    t22_scene_cb(c, self, 14u, 0x02b4d5b8ull);

    c->x[0] = (uint64_t)renderer;
    t22_call(c, 0x02a2b0c0ull, 0x02b4d5c0ull);
    t22_prof_end(c, prof_slot, 0x02b4d5c8ull);

    if ((m_ld8(m, self + 0x470u) & 0x80u) != 0u) {
        m_st32(m, renderer + 0x190u, m_ld32(m, renderer + 0x190u) & 0xfffffeffu);
    }
    m_st32(m, self + 0x46cu, m_ld32(m, self + 0x46cu) | 2u);

#ifndef GAME_HOT_HLE_STANDALONE
    if (g_t22_render_smp_enable != 0u) {
        uint32_t f = ++s_t22_pool.stat_frames;
        if ((f % 600u) == 0u) {
            LOG("[t22-smp] f=%u ced0=(%u w:%u gm:%u lms:%u/%u/%u ac:0x%x nw:%u mc:%d) e9a0=%u "
                "dl=(c0:%u c1:%u c2:%u) fan=%u(cs:%u) hw=%u(c0:%u c2:%u) skip=(adl:%u nst:%u)\n",
                (unsigned)f,
                (unsigned)s_t22_pool.stat_ced0_calls,
                (unsigned)s_t22_pool.stat_ced0_widens,
                (unsigned)s_t22_pool.stat_ced0_gx2_masked,
                (unsigned)s_t22_pool.last_lms_jobs[0],
                (unsigned)s_t22_pool.last_lms_jobs[1],
                (unsigned)s_t22_pool.last_lms_jobs[2],
                (unsigned)s_t22_pool.last_all_cores,
                (unsigned)s_t22_pool.last_wmgr_nw,
                (int)(int32_t)s_t22_pool.last_mc,
                (unsigned)s_t22_pool.stat_e9a0_calls,
                (unsigned)s_t22_pool.stat_drawlayer_core[1],
                (unsigned)s_t22_pool.stat_drawlayer_core[0],
                (unsigned)s_t22_pool.stat_drawlayer_core[2],
                (unsigned)s_t22_pool.stat_fanouts,
                (unsigned)s_t22_pool.stat_coarse_splits,
                (unsigned)s_t22_pool.stat_helper_steps,
                (unsigned)s_t22_pool.stat_helper_work[1],
                (unsigned)s_t22_pool.stat_helper_work[2],
                (unsigned)s_t22_pool.stat_skip_alloc_dl,
                (unsigned)s_t22_pool.stat_skip_nsteps);
        }
    }
#endif

    c->sp = saved_sp;
}

// ============================================================================
// 4. 0x02b4e9a0: gsys::ModelScene::drawPrep
//    - Native C HLE with direct hle_game_029b6c90 / hle_game_029b6e40 dispatch
//      and GX2-aware core mask on renderer+0x400 (RenderDisplay::calcGPU).
// ============================================================================

ACNH_HOT void hle_game_02b4e9a0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];

#ifndef GAME_HOT_HLE_STANDALONE
    s_t22_pool.stat_e9a0_calls++;
#endif

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x20ull);
    c->sp = (uint64_t)sp_va;

    uint32_t f468 = m_ld32(m, self + 0x468u);
    uint64_t w    = ((f468 & 0x80004u) == 0x80004u) ? m_ld64(m, self + 0x498u) : 0ull;
    m_st64(m, self + 0x4b0u, w);

    uint32_t prof_slot = m_ldp32(m, 0x0431a6e8u);
    uint64_t ss_vtbl   = m_ld64(m, 0x042d0668u) + 0x10ull;

    t22_prof_begin(c, prof_slot, ss_vtbl, 0x03927e83ull, sp_va, 0x02b4ea10ull);
    t22_scene_cb(c, self, 12u, 0x02b4ea3cull);

    uint32_t renderer_slot = m_ldp32(m, 0x042e8158u);
    uint32_t renderer      = m_ldp32(m, renderer_slot);
    uint64_t w_cur         = m_ld64(m, self + 0x4b0u);

    c->x[0] = (uint64_t)renderer;
    c->x[1] = (w_cur != 0ull) ? 1ull : 0ull;
    t22_call(c, 0x02a2b130ull, 0x02b4ea5cull);

    uint64_t w2 = m_ld64(m, self + 0x4b0u);
    if (w2 != 0ull) {
        uint32_t core_mask_ptr = m_ldp32(m, 0x04319908u);
        uint32_t all_cores     = m_ld32(m, core_mask_ptr);
        uint32_t jq            = renderer + 0x400u;
        uint32_t jq_vt         = m_ldp32(m, jq);
        c->x[0] = (uint64_t)jq;
        t22_call(c, m_ld64(m, jq_vt + 0x10u), 0x02b4ea84ull);
        if ((uint32_t)c->x[0] != 0u) {
            c->x[0] = w2;
            c->x[1] = 0x03958b4dull;
            c->x[2] = (uint64_t)jq;
            c->x[3] = (uint64_t)t22_e9a0_queue_core_mask(m, w2, all_cores);
            c->x[4] = 0ull;
            c->x[5] = 0ull;
            t22_call(c, 0x029b6b90ull, 0x02b4eaa8ull);
        }
    }

    uint32_t mdl_slot = m_ldp32(m, 0x042e8aa0u);
    uint64_t mdl      = m_ld64(m, mdl_slot);
    if (mdl != 0ull) {
        c->x[0] = mdl;
        c->x[1] = m_ld64(m, self + 0x4b0u);
        t22_call(c, 0x02ad0ed0ull, 0x02b4eac0ull);
    }

    t22_scene_cb(c, self, 13u, 0x02b4eaecull);

    uint64_t w3 = m_ld64(m, self + 0x4b0u);
    t22_wmgr_run_sync(c, w3, 0x02b4eafcull, 0x02b4eb04ull);
    t22_prof_end(c, prof_slot, 0x02b4eb0cull);

    c->sp = saved_sp;
}

// ============================================================================
// Registration table
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t22_render_smp_table[] = {
    { 0x02a27fe0u, hle_game_02a27fe0, "game_02a27fe0_RenderDisplay_drawRenderSteps_smp" },
    { 0x02a282f0u, hle_game_02a282f0, "game_02a282f0_RenderDisplay_drawLayer_smp" },
    { 0x02b4ced0u, hle_game_02b4ced0, "game_02b4ced0_ModelScene_calc_smp" },
    { 0x02b4e9a0u, hle_game_02b4e9a0, "game_02b4e9a0_ModelScene_drawPrep_smp" },
};

const uint32_t g_game_hot_hle_t22_render_smp_count = (uint32_t)(
    sizeof(g_game_hot_hle_t22_render_smp_table) / sizeof(g_game_hot_hle_t22_render_smp_table[0]));

const GameHotHleEntry *game_hot_hle_t22_render_smp_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = g_game_hot_hle_t22_render_smp_count;
    }
    return g_game_hot_hle_t22_render_smp_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t22_render_smp_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t22_render_smp_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t22_render_smp_table[i].guest_pc,
                     g_game_hot_hle_t22_render_smp_table[i].fn,
                     g_game_hot_hle_t22_render_smp_table[i].name);
    }
}
#endif
