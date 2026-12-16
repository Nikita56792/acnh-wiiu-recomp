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
#include "acnh_perf_hooks.h"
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
extern volatile uint32_t g_audren_active;
extern void t12_set_jq_push_mask_override(uint32_t mask);
// Wave Q9 Cross-Engineer Contracts (strong defs in t12_sys.c [Eng 3] & t28_world_hot.c [Eng 5];
// weak fallbacks guarantee 0 undefined weak relocs in RPX and clean standalone test linking).
__attribute__((weak)) void t12_eui_calc_join_if_pending(void) {}
__attribute__((weak)) void t28_mainscene_c2_join_if_pending(void) {}
// Wave Q17 Cross-Engineer Contract (strong def in acnh_perf_hooks.c [Eng 2]; 0 undef weak relocs!)
__attribute__((weak)) bool acnh_perf_depth_shadow_clean_off_active(void) {
    return false;
}
// Wave W.2 Cross-Engineer Contract (strong def in acnh_perf_hooks.c; 0 undef weak relocs!)
__attribute__((weak)) bool acnh_perf_shadow_async_prepare(Cpu *c, uint64_t ds_obj) {
    (void)c;
    (void)ds_obj;
    return true;
}
// Wave W5.9 (Scoped Tent Light Fix 2A): Drain STRICTLY DynamicLightMgr::postCalc
// (fn == 0x0173d820ull, < 80 us) from AppJobMgr before Stage 1 (0x02ad0c80 -> 0x02af9640)
// clears [model + 0x281] &= ~2, leaving heavy non-light jobs (FrontFrameCalc, ItemLayerCacheUpdate)
// running asynchronously on AppJobMgr workers (saves 4.5-6.0 ms Cemu / 10-14 ms Real Wii U!).
// Strong def in t14_wait.c; weak fallback on host keeps standalone POSIX SMP test harnesses
// (linked without t14_wait.c) linking cleanly.
#ifdef __WIIU__
extern void t14_drain_light_app_jobs(Cpu *c);
#else
__attribute__((weak)) void t14_drain_light_app_jobs(Cpu *c) {
    (void)c;
}
#endif
#ifdef __WIIU__
extern volatile uint32_t g_nvn_last_frame_draws;
#else
// Weak fallbacks so standalone POSIX test harnesses (without nvn/objects.c or gx2_device.c) link cleanly;
// strongly overridden by nvn/objects.c & gx2_device.c in full runtime builds.
__attribute__((weak)) volatile uint32_t g_nvn_last_frame_draws = 0u;
__attribute__((weak)) volatile uint32_t g_gx2_fifo_pending = 0u;
__attribute__((weak)) bool g_gx2_is_real_wiiu = false;
__attribute__((weak)) AcnhC1Tel g_acnh_c1_tel;
__attribute__((weak)) AcnhC0Tel g_acnh_c0_tel;
__attribute__((weak)) AcnhC2Tel g_acnh_c2_tel;
#endif
// Wave Q6/Q9/Q10: Unlock CharaMake/Flyover/Island parallelism on Wii U while keeping host test defaults intact!
volatile uint32_t g_t22_coarse_min_draws = 48u;
#ifdef __WIIU__
volatile uint32_t g_t22_stage8_isolate_min_draws  = 48u;
volatile uint32_t g_t22_coarse_3way_min_draws     = 120u;
volatile uint32_t g_t22_max_coarse_cands          = 3u;
volatile uint32_t g_t22_coarse_min_dms            = 4u;
volatile uint32_t g_t22_md_min_shapes             = 12u;
volatile uint32_t g_t22_defer_c0_middle           = 1u;
volatile uint32_t g_t22_stage8_coarse_layers      = 0u;
volatile uint32_t g_t22_depth_shadow_c2_enable    = 1u;
volatile uint32_t g_t22_tail_steal_c2_eui_handoff = 1u;
volatile uint32_t g_t22_skip_c1_helper            = 1u;
volatile uint32_t g_t22_audren_allow_c2_coarse    = 1u;
#else
volatile uint32_t g_t22_stage8_isolate_min_draws  = 400u;
volatile uint32_t g_t22_coarse_3way_min_draws     = 400u;
volatile uint32_t g_t22_max_coarse_cands          = 2u;
volatile uint32_t g_t22_coarse_min_dms            = 2u;
volatile uint32_t g_t22_md_min_shapes             = 20u;
volatile uint32_t g_t22_defer_c0_middle           = 0u;
volatile uint32_t g_t22_stage8_coarse_layers      = 0u;
volatile uint32_t g_t22_depth_shadow_c2_enable    = 0u;
volatile uint32_t g_t22_tail_steal_c2_eui_handoff = 0u;
volatile uint32_t g_t22_skip_c1_helper            = 0u;
volatile uint32_t g_t22_audren_allow_c2_coarse    = 0u;
#endif
// Sub-pass ModelScene::draw (0x02adea80) parallel split knob (inside Layer3D 0x02af1670).
volatile uint32_t g_t22_model_draw_smp_enable = 1u;
// Bounded barrier timeout before quarantining a stalled helper core.
// Safe 100 ms hard ceiling on Wii U / Cemu (with helper 2 prio 14 avoiding IO preemption;
// never prematurely quarantines active NVN command-recording helpers into cmdbuf trim races!);
// 250 ms default on host unit tests.
#ifdef __WIIU__
volatile uint64_t g_t22_helper_timeout_ns = 100000000ull;
#else
volatile uint64_t g_t22_helper_timeout_ns = 250000000ull;
#endif
#ifndef __WIIU__
// Weak fallbacks so standalone POSIX test harnesses (without kernel.c/rt.c) link cleanly;
// strongly overridden by kernel.c and rt.c in full runtime builds.
__attribute__((weak)) void kernel_bind_external_thread(void *kt_base) {
    (void)kt_base;
}
__attribute__((weak)) uint64_t rt_ticks(void) {
    return wiiu_time_ns();
}
__attribute__((weak)) void acnh_perf_shadow_stage1_preeval(const uint8_t *mem) {
    (void)mem;
}
__attribute__((weak)) bool acnh_perf_shadow_preeval_will_skip(void) {
    return false;
}
__attribute__((weak)) volatile int g_rt_unwind = 0;
__attribute__((weak)) void         rt_unwind_point(void) {}
#ifndef T22_HAS_STRONG_WIIU_MUTEX_TRYLOCK
__attribute__((weak)) bool         wiiu_mutex_trylock(WiiuMutex *m) { (void)m; return false; }
#endif
#ifndef T22_HAS_STRONG_WIIU_COND_WAIT
__attribute__((weak)) void         wiiu_cond_wait(WiiuCond *cv, WiiuMutex *m) {
    (void)wiiu_cond_timedwait_ns(cv, m, 50000000ull);
}
#endif
#endif

static inline int t22_rt_unwinding(void) {
    return __builtin_expect(__atomic_load_n(&g_rt_unwind, __ATOMIC_RELAXED) != 0, 0);
}
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
static inline void t14_drain_light_app_jobs(Cpu *c) {
    (void)c;
}
#endif

// Canonical empty virtual function in ACNH v1.0.0 `main` (0x010019c0: `ret`).
#define T22_EMPTY_VIRTUAL_PC        0x010019c0ull
// Complete 40 MB ACNH v1.0.0 `main` NSO audit of DrawMethod callbacks invoking
// applyRenderBuffer (0x02a2b7d0) or mutating shared layer/G-Buffer/DynTex state:
//   - 0x02ab4980: gsys::Layer3D::draw_ (active on steps 0,1,2,4,5,7,9 via 0x03a83898)
//   - 0x0175ab10, 0x0247b340, 0x02c806d0, 0x0176a660: all other applyRenderBuffer DrawMethods
#define T22_LAYER3D_STATEFUL_PC     0x02ab4980ull
#define T22_LAYER3D_DELEGATE_INV_PC 0x02ab4f80ull
#define T22_STATEFUL_DM_PC_1        0x0175ab10ull
#define T22_STATEFUL_DM_PC_2        0x0247b340ull
#define T22_STATEFUL_DM_PC_3        0x02c806d0ull
#define T22_STATEFUL_DM_PC_4        0x0176a660ull
// Wave W.2 + W.3: nw::vfx::System / Effect / Ptcl draw methods whose per-core arrays
// (*(gfx+0x1708)[core] & *(gfx+0x1c8)[core]) only populate slot 0 -> NEVER assign to AcnhRndSmp0/2!
// Wave W.2 entries (internal callees, kept for defense-in-depth):
#define T22_VFX_STATEFUL_DM_PC_1    0x0171e180ull
#define T22_VFX_STATEFUL_DM_PC_2    0x02b08d40ull
#define T22_VFX_STATEFUL_DM_PC_3    0x02b08fe0ull
#define T22_VFX_STATEFUL_DM_PC_4    0x02c80850ull
#define T22_VFX_STATEFUL_DM_PC_5    0x02afed20ull
#define T22_VFX_STATEFUL_DM_PC_6    0x02b502c0ull
#define T22_VFX_STATEFUL_DM_PC_7    0x02b50600ull
// Wave W.3 + W.4: NSO-verified real agl::lyr::DrawMethod delegate entrypoints calling
// nw::vfx::System TLS-core-dependent callees above (0x02c80850 -> 0x02b4fce0 + 0x02b52790,
// both reading GOT 0x042d2198 sead::CoreId TLS slot).
// Wave W.4 audit removed 4 non-DrawMethod PCs from W3.5 (0x01712030, 0x01723d60, 0x01748bb0,
// 0x01662d90): all 4 are 5-arg IModelSceneCallback::drawPass vtable[+0x48] slots invoked
// exclusively by 0x02c5ce30 <- 0x02af1670 (ModelScene::drawOpa) <- 0x02ab4980 (Layer3D::draw_
// Step 4, already stateful via T22_LAYER3D_STATEFUL_PC) and never appear as DrawMethods.
#define T22_VFX_STATEFUL_DM_PC_8    0x02c806b0ull // LayoutLayer::drawParticlePreLayout -> 0x02c80850
#define T22_VFX_STATEFUL_DM_PC_9    0x02c806c0ull // LayoutLayer::drawParticlePostLayout -> 0x02c80850
// Wave Q6: Keep heavy Model/WorldField inner-SMP DrawMethods & verified 0x02adea80 callers
// excluded from outer coarse bundles so they run on Core 1 with my_ac->owner_cpu intact and
// unlock fine-grained 3-way t22_try_parallel_model_draw() / t22_try_active_list_smp()!
#define T22_INNER_SMP_DM_PC_1       0x02b23970ull // ModelSceneShadow::drawDepthShadow
#define T22_INNER_SMP_DM_PC_2       0x02af1670ull // ModelScene::drawOpa (Opa/AlphaMask)
#define T22_INNER_SMP_DM_PC_3       0x02b08cd4ull // ModelSceneView::drawModelList -> 0x02adea80 caller
#define T22_INNER_SMP_DM_PC_4       0x016630a8ull // WaterDepth pass 1 -> 0x02adea80 caller
#define T22_INNER_SMP_DM_PC_5       0x016632f4ull // WaterDepth pass 2 -> 0x02adea80 caller
#define T22_INNER_SMP_DM_PC_6       0x02b08c70ull // ModelSceneView::drawModelList entry
#define T22_INNER_SMP_DM_PC_7       0x01662e90ull // WaterDepth::setupAndDraw entry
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

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE uint32_t m_ld32_relaxed(const uint8_t *m, uint32_t a) {
#ifdef __WIIU__
    return le_ld32(m + a);
#else
    uint32_t v = __atomic_load_n((const uint32_t *)(const void *)(m + a), __ATOMIC_RELAXED);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    return __builtin_bswap32(v);
#else
    return v;
#endif
#endif
}
ACNH_ALWAYS_INLINE uint16_t m_ld16(const uint8_t *m, uint32_t a)  { return le_ld16(m + a); }
ACNH_ALWAYS_INLINE float    m_ldf32(const uint8_t *m, uint32_t a) { return le_ldf32(m + a); }
ACNH_ALWAYS_INLINE void m_st16(uint8_t *m, uint32_t a, uint16_t v) { le_st16(m + a, v); }
ACNH_ALWAYS_INLINE void m_stf32(uint8_t *m, uint32_t a, float v)   { le_stf32(m + a, v); }

ACNH_ALWAYS_INLINE void t22_v_set32(Cpu *c, uint32_t reg, uint32_t raw_bits) {
    uint8_t *dst = c->v[reg].b;
    le_st32(dst, raw_bits);
    *(acnh_u32u *)(dst + 4) = 0u;
    *(acnh_u64u *)(dst + 8) = 0ull;
}
#endif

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

#ifndef GAME_HOT_HLE_STANDALONE
// Weak fallbacks for cross-TU direct HLE calls (0 undefined weak relocs in RPX;
// in standalone POSIX SMP test harnesses without sibling HLE TUs, automatically fall back to rt_dispatch!).
#define T22_WEAK_FALLBACK(sym, pc_u64) \
    __attribute__((weak)) void sym(Cpu *c) { \
        c->pc = (pc_u64); \
        rt_dispatch(c); \
    }

T22_WEAK_FALLBACK(hle_game_029a9960, 0x029a9960ull)
T22_WEAK_FALLBACK(hle_game_029c3350, 0x029c3350ull)
T22_WEAK_FALLBACK(hle_game_029c33f0, 0x029c33f0ull)
T22_WEAK_FALLBACK(hle_game_02a28b70, 0x02a28b70ull)
T22_WEAK_FALLBACK(hle_game_02a29b80, 0x02a29b80ull)
T22_WEAK_FALLBACK(hle_game_02a29d10, 0x02a29d10ull)
T22_WEAK_FALLBACK(hle_game_02a2ac80, 0x02a2ac80ull)
T22_WEAK_FALLBACK(hle_game_02a2b0c0, 0x02a2b0c0ull)
T22_WEAK_FALLBACK(hle_game_02a2b710, 0x02a2b710ull)
T22_WEAK_FALLBACK(hle_game_02aa1200, 0x02aa1200ull)
T22_WEAK_FALLBACK(hle_game_02ab4980, 0x02ab4980ull)
T22_WEAK_FALLBACK(hle_game_02ac4220, 0x02ac4220ull)
T22_WEAK_FALLBACK(hle_game_02ad0c80, 0x02ad0c80ull)
T22_WEAK_FALLBACK(hle_game_02ad0cd0, 0x02ad0cd0ull)
T22_WEAK_FALLBACK(hle_game_02ad0d50, 0x02ad0d50ull)
T22_WEAK_FALLBACK(hle_game_02ad0db0, 0x02ad0db0ull)
T22_WEAK_FALLBACK(hle_game_02ad0e10, 0x02ad0e10ull)
T22_WEAK_FALLBACK(hle_game_02ad0e70, 0x02ad0e70ull)
T22_WEAK_FALLBACK(hle_game_02ad0ed0, 0x02ad0ed0ull)
T22_WEAK_FALLBACK(hle_game_02adba50, 0x02adba50ull)
T22_WEAK_FALLBACK(hle_game_02adbfb0, 0x02adbfb0ull)
T22_WEAK_FALLBACK(hle_game_02adc100, 0x02adc100ull)
T22_WEAK_FALLBACK(hle_game_02adc220, 0x02adc220ull)
T22_WEAK_FALLBACK(hle_game_02adf3e0, 0x02adf3e0ull)
T22_WEAK_FALLBACK(hle_game_02ae7b10, 0x02ae7b10ull)
T22_WEAK_FALLBACK(hle_game_02b4e5c0, 0x02b4e5c0ull)
T22_WEAK_FALLBACK(hle_game_02b52030, 0x02b52030ull)
#undef T22_WEAK_FALLBACK

// Weak fallbacks for Core 2 tail-steal wake (strong defs in t10.c & nn_os_hot_hle.c; 0 undef weak relocs!)
__attribute__((weak)) void t10_worker_latch_mark_signaled(uint32_t worker_va) {
    (void)worker_va;
}
__attribute__((weak)) uint32_t t10_worker_latch_try_wake(uint32_t worker_va) {
    (void)worker_va;
    return 0u;
}
__attribute__((weak)) void hle_nn_os_clear_light_event(Cpu *c) {
    m_st32(c->mem, (uint32_t)c->x[0], 0u);
}
__attribute__((weak)) void hle_nn_os_signal_light_event(Cpu *c) {
    m_st32(c->mem, (uint32_t)c->x[0], 2u);
}
__attribute__((weak)) void hle_sead_mq_push(Cpu *c) {
    c->pc = 0x029a28e0ull;
    rt_dispatch(c);
}

// Wave M: Weak NVN direct-host fast-path fallbacks (strongly overridden by runtime/nvn/cmdbuf.c
// in full runtime builds; returns NULL in standalone POSIX t22 test harness so mock hooks still fire).
typedef struct NvnCmdBufEx NvnCmdBufEx;
__attribute__((weak)) NvnCmdBufEx *nvn_resolve_cbx(const uint8_t *mem, uint32_t cmdbuf_va) {
    (void)mem;
    (void)cmdbuf_va;
    return NULL;
}
__attribute__((weak)) void nvn_cbx_set_line_width(NvnCmdBufEx *cbx, float w) {
    (void)cbx;
    (void)w;
}
__attribute__((weak)) void nvn_cbx_set_point_size(NvnCmdBufEx *cbx, float sz) {
    (void)cbx;
    (void)sz;
}

static inline void t22_guest_spinlock_acquire(Cpu *c, uint32_t lock_va) {
    const uint8_t *m = c->mem;
    uint32_t spins = 0u;
    for (;;) {
        while (m_ld32(m, lock_va) != 0u) {
            __asm__ __volatile__("" ::: "memory");
            if (++spins >= 4096u) {
                spins = 0u;
#ifdef __WIIU__
                wiiu_sleep_ns(10000ull);
#else
                wiiu_thread_yield();
#endif
            }
        }
        if ((uint32_t)ldx32(c, (uint64_t)lock_va) == 0u &&
            stx32(c, (uint64_t)lock_va, 1ull) == 0u) {
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            return;
        }
    }
}

static inline void t22_guest_spinlock_release(Cpu *c, uint32_t lock_va) {
    // Wave W5.10 + W6: Single release barrier (eliminates double full sync on Espresso PPC750CL).
    __atomic_thread_fence(__ATOMIC_RELEASE);
    m_st32(c->mem, lock_va, 0u);
}

ACNH_ALWAYS_INLINE void t22_call_hle(Cpu *c, void (*fn)(Cpu *), uint64_t pc, uint64_t ret_lr) {
    (void)pc;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}
#else
#define t22_call_hle(c, fn, pc, ret_lr) t22_call((c), (pc), (ret_lr))
#endif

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
    uint32_t v;
    __asm__ __volatile__(
        "lwz %0, 0(%1)\n\t"
        "cmpw 0, %0, %0\n\t"
        "bne- $+4\n\t"
        "isync"
        : "=r"(v)
        : "b"(ptr)
        : "cr0", "memory"
    );
    return v;
}

static inline uint32_t t22_host_load_rlx32(const volatile uint32_t *ptr) {
    return *ptr;
}

static inline void t22_host_store_rlx32(volatile uint32_t *ptr, uint32_t v) {
    *ptr = v;
}

static inline uint32_t t22_host_fetch_add_rlx32(volatile uint32_t *ptr, uint32_t delta) {
    uint32_t old, tmp;
    __asm__ __volatile__(
        "1: lwarx  %0, 0, %3\n\t"
        "   add    %1, %0, %4\n\t"
        "   stwcx. %1, 0, %3\n\t"
        "   bne-   1b"
        : "=&r"(old), "=&r"(tmp), "+m"(*ptr)
        : "r"(ptr), "r"(delta)
        : "cc"
    );
    return old;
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

static inline uint32_t t22_host_load_rlx32(const volatile uint32_t *ptr) {
    return __atomic_load_n(ptr, __ATOMIC_RELAXED);
}

static inline void t22_host_store_rlx32(volatile uint32_t *ptr, uint32_t v) {
    __atomic_store_n(ptr, v, __ATOMIC_RELAXED);
}

static inline uint32_t t22_host_fetch_add_rlx32(volatile uint32_t *ptr, uint32_t delta) {
    return __atomic_fetch_add(ptr, delta, __ATOMIC_RELAXED);
}

static inline void t22_host_store_rel32(volatile uint32_t *ptr, uint32_t v) {
    __atomic_store_n(ptr, v, __ATOMIC_RELEASE);
}
#endif

// Out-of-line seq_cst 32-bit atomic exchange (PPC32 rA == 0 lwarx/stwcx.):
// Guarantees real host locked-RMW StoreLoad ordering on Cemu 2.6 (where hwsync/lwsync are NOPs)
// AND full Espresso PPC32 seq_cst ordering on real Wii U, while REDUCING inline barrier bloat.
static __attribute__((noinline)) uint32_t t22_host_xchg32(volatile uint32_t *ptr, uint32_t val) {
#ifdef __WIIU__
    uint32_t old;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1:\n\t"
        "lwarx  %0, 0, %2\n\t"
        "stwcx. %3, 0, %2\n\t"
        "bne-   1b\n\t"
        "sync\n\t"
        : "=&r"(old), "+m"(*ptr)
        : "r"(ptr), "r"(val)
        : "cr0", "memory"
    );
    return old;
#else
    return __atomic_exchange_n(ptr, val, __ATOMIC_SEQ_CST);
#endif
}

static inline uint32_t t22_gx2_replaying(void) {
    return t22_host_load_rlx32(&g_gx2_replaying);
}

static inline uint32_t t22_gx2_busy(void) {
    return t22_gx2_replaying() | t22_host_load_rlx32(&g_gx2_fifo_pending);
}

static inline uint32_t t22_audren_active(void) {
    return t22_host_load_rlx32(&g_audren_active);
}

// ============================================================================
// Helper: Read current sead core ID (0..2) matching f_2a29b80 / f_2a29d10
// ============================================================================
static inline ACNH_HOT uint32_t t22_get_sead_core_id(const Cpu *c) {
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
#define T22_MAX_COARSE_CHUNKS   6u
#define T22_MAX_MULTI_SEGS      3u
#define T22_LAYER_KEY_BUDGET    0x100u // 256 unique keys per layer inside 0x102 stride (Pre + 256 + Post)
#define T22_HELPER_COUNT        3u     // Symmetric 3-core pool: helpers[sw_core] for sw_core 0,1,2!
#define T22_HELPER_GUEST_STACK  (64u * 1024u)
#define T22_HELPER_TLS_SIZE     0x1000u
#define T22_DRAW_CTX_SNAP_SIZE  0x110u
#define T22_DRAW_CTX_FULL_SIZE  0x1b0u // 0x110 base + 0xa0 embedded NVNcommandBuffer at +0x110
#define T22_RINFO_SIZE          0x58u  // agl::lyr::RenderInfo size (draw_ctx at +0x50, override_rb at +0x18)
#define T22_HELPER_FRAME_SIZE   0x240u
#define T22_CALLER_FRAME_SIZE   0x240u
#ifdef __WIIU__
#define T22_MD_MIN_SHAPES        12u
#define T22_MD_3WAY_MIN_SHAPES   24u
#define T22_MD_CHUNKS_MIN_SHAPES 24u
#define T22_AL_MIN_ACTIVE        6u
#define T22_AL_3WAY_MIN_ACTIVE   8u
#else
#define T22_MD_MIN_SHAPES        20u
#define T22_MD_3WAY_MIN_SHAPES   32u
#define T22_MD_CHUNKS_MIN_SHAPES 32u
#define T22_AL_MIN_ACTIVE        12u
#define T22_AL_3WAY_MIN_ACTIVE   24u
#endif
#define T22_MAX_MD_CHUNKS               6u
#define T22_FIXED_SLOT_CAP              24u
#define T22_R2_MAX_EXTRA_DLS_PER_FRAME  20u

enum {
    T22_JOB_STEPS                   = 0u,
    T22_JOB_DM_CHUNKS               = 1u,
    T22_JOB_COARSE_STEPS            = 2u,
    T22_JOB_COARSE_DMS              = 3u,
    T22_JOB_COARSE_CHUNK_STEPS      = 4u,
    T22_JOB_COARSE_CHUNK_DMS        = 5u,
    T22_JOB_COARSE_MULTI_DMS        = 6u,
    T22_JOB_COARSE_CHUNK_MULTI_DMS  = 7u,
    T22_JOB_MODEL_DRAW_SLICE        = 8u,
    T22_JOB_ACTIVE_LIST_SLICE       = 9u,
    T22_JOB_STAGE0_C2               = 10u,
    T22_JOB_MODEL_DRAW_CHUNKS       = 11u,
    T22_JOB_ACTIVE_LIST_CHUNKS      = 12u,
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

typedef struct T22StepDmSeg {
    uint32_t step_idx;
    uint32_t step_ptr;
    uint32_t dm_lo;
    uint32_t dm_hi;
} T22StepDmSeg;

typedef struct T22CoarseSlice {
    uint32_t     sort_key;
    uint32_t     dm_lo;
    uint32_t     dm_hi;
    uint32_t     step_cnt;
    uint32_t     step_ids[T22_MAX_FANOUT_STEPS];
    uint32_t     seg_cnt;
    uint32_t     ran;
    T22StepDmSeg segs[T22_MAX_MULTI_SEGS];
    uint64_t     dl_va;
    uint64_t     dirty_tex;
} T22CoarseSlice;

typedef struct T22CoarseChunk {
    uint32_t          sort_key;
    uint32_t          dm_lo;
    uint32_t          dm_hi;
    uint32_t          step_cnt;
    uint32_t          step_ids[T22_MAX_FANOUT_STEPS];
    uint32_t          seg_cnt;
    uint32_t          _seg_pad;
    T22StepDmSeg      segs[T22_MAX_MULTI_SEGS];
    volatile uint32_t ran; // 0=not run / DL alloc fail, 1=standalone flat DL, 2=embedded in dl_all
    volatile uint32_t owner_cid;
    uint64_t          dl_va;
    uint64_t          dirty_tex;
} T22CoarseChunk;

typedef struct T22ModelDrawSlice {
    uint32_t item_lo;
    uint32_t item_hi;
    uint32_t sort_key;
    uint32_t ran;
    uint64_t dl_va;
    uint64_t dirty_tex;
} T22ModelDrawSlice;

typedef struct T22ModelDrawChunk {
    uint32_t          item_lo;
    uint32_t          item_hi;
    uint32_t          sort_key;
    volatile uint32_t ran; // 0=not run, 1=standalone flat DL, 2=embedded in dl_all
    volatile uint32_t owner_cid;
    uint32_t          _pad;
    uint64_t          dl_va;
    uint64_t          dirty_tex;
} T22ModelDrawChunk;

typedef void (*T22ActiveListExecFn)(Cpu *c, uint32_t self_va, uint32_t draw_ctx_va,
                                    const uint32_t *nodes, uint32_t lo, uint32_t hi,
                                    uint32_t pass_idx);

typedef struct T22ActiveListSlice {
    uint32_t lo;
    uint32_t hi;
    uint32_t sort_key;
    uint32_t ran;
    uint64_t dl_va;
    uint64_t dirty_tex;
} T22ActiveListSlice;

typedef struct T22ActiveListChunk {
    uint32_t          lo;
    uint32_t          hi;
    uint32_t          sort_key;
    volatile uint32_t ran; // 0=not run, 1=standalone flat DL, 2=embedded in dl_all
    volatile uint32_t owner_cid;
    uint32_t          _pad;
    uint64_t          dl_va;
    uint64_t          dirty_tex;
} T22ActiveListChunk;

typedef struct T22ActiveCoarseCtx {
    uintptr_t  owner_cpu;
    uint32_t   md_active;
    uint32_t   display;
    uint32_t   draw_ctx;
    uint32_t   layer;
    uint32_t   dl_pool_va;
    uint32_t   dl_name_va;
    uint32_t   step_name_va;
    uint32_t   max_sort_key;
    uint32_t  *io_dl_all;
    uint32_t  *io_sort_key;
    uint32_t  *io_caller_slot;
    uint32_t  *io_helper_slot;
    uint32_t  *io_prev_sz;
} T22ActiveCoarseCtx;

typedef struct __attribute__((aligned(64))) T22HelperSlot {
    T22HelperKThread  kt;
    DispatchCacheEntry dcache[DISPATCH_CACHE_WORKER_SIZE];
    WiiuThread       *host;
    WiiuMutex        *mtx;
    WiiuCond         *cv;
    WiiuCond         *done_cv;
    uint32_t          helper_idx;    // 0..2 matching sw_core (0=Core1, 1=Core0, 2=Core2)
    uint32_t          sw_core;       // 0 (Wii U Core 1), 1 (Wii U Core 0), or 2 (Wii U Core 2)
    uint32_t          wiiu_core;     // WIIU_CORE_MAIN (1), WIIU_CORE_AUX (0), or WIIU_CORE_IO (2)
    uint32_t          guest_stack_base;
    uint32_t          guest_stack_top;
    uint32_t          guest_tls_va;  // 0x1000-byte page: [0..0x1ff]=tpidrro, [0x200..0x5ff]=ThreadType
    volatile uint32_t work_gen;      // caller increments to wake this helper
    volatile uint32_t done_gen;      // helper sets = work_gen when done
    volatile uint32_t sleeping;      // 1 when waiting on cv (Dekker-race-free)
    volatile uint32_t started;
    volatile uint32_t exited;        // 1 once t22_helper_thread_main has unwound and is returning
    volatile uint32_t in_flight;     // Audit #3: 1 iff helper timed out & is quarantined while still running
    volatile uint32_t in_flight_gen; // want_gen that must appear in done_gen before quarantine clears
    volatile uint32_t pending_shd;   // Wave Q9 + Wave W: 1 iff this helper (Core 2 or Core 0 fallback) owns coarse DepthShadow job
    volatile uint32_t waiter_sleeping __attribute__((aligned(64))); // 1 when caller waits on done_cv (Dekker)
} T22HelperSlot;

typedef struct __attribute__((aligned(64))) T22RenderSmpPool {
    volatile uint32_t core_active_mask; // bits 0..2: Switch cores currently owning DisplayListPool arena
    volatile uint32_t quarantined_mask; // Audit #3: bits 0..2 of timed-out in-flight helpers
    volatile uint32_t fanout_lock;      // 0 -> 1 single active fan-out coordinator
    volatile uint32_t init_state;       // 0=uninit, 1=initing, 2=ready, 3=disabled/failed
    volatile uint32_t shutdown_flag;
    volatile uint32_t in_draw_wave;     // 1 while ModelScene::calc Stage-11 WorkerMgr::sync is active
    volatile uint32_t in_layer_fanout;  // 1 while wave-partitioned fan-out is executing a multi-wave layer
    volatile uint32_t main_l3d_active;  // >0 while Core 1 (caller_cid==0) owns Large #0 Layer3D -> locks out Core 0 fanout contention
    volatile uint32_t gx2_idle_gen;     // Wave Q6: monotonic counter bumped by t22_notify_gx2_idle() to wake Core 0 helper into warm-spin
    volatile uint32_t audren_idle_gen;  // Wave T A3: monotonic counter bumped by t22_notify_audren_idle() to wake Core 2 helper into warm-spin
    uint32_t          wm_workers[3];    // sead::Worker* VAs for Switch cores 0..2 during Stage-11 wave
    uint32_t          tail_wmgr;        // Wave Q10: Stage 8..11 WorkerMgr* VA while pre_job0 (Layer3D) runs
    uint32_t          tail_pre_jq8;     // Wave Q10: Large jq8 VA (renderer + 0x1a8)
    uint32_t          tail_renderer;    // Wave Q10: agl::lyr::Renderer* VA
    volatile uint32_t tail_unlocked;    // Wave Q10: 1 once PostFX tail-steal unlocked w2/w1 for this wave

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
    uint32_t          job_mode;         // T22_JOB_STEPS, T22_JOB_DM_CHUNKS, or T22_JOB_COARSE_*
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

    // Coarse 2-way / 3-way split parameters (when job_mode == T22_JOB_COARSE_STEPS / T22_JOB_COARSE_DMS
    // or dynamic late-join multi-chunk T22_JOB_COARSE_CHUNK_STEPS / T22_JOB_COARSE_CHUNK_DMS)
    uint32_t          coarse_step_idx;
    uint32_t          coarse_step_ptr;
    uint32_t          coarse_caller_dctx;
    uint32_t          coarse_n_chunks;
    volatile uint32_t coarse_next_chunk;
    uint32_t          coarse_slot_base;
    uint8_t           coarse_ri_snap[T22_RINFO_SIZE];
    T22CoarseSlice    coarse_slices[T22_HELPER_COUNT];
    T22CoarseChunk    coarse_chunks[T22_MAX_COARSE_CHUNKS];

    // Per-core active coarse-layer context so concurrent Large #0 + Large #1 layers can each
    // invoke t22_try_parallel_model_draw() from 0x02af1670 without interfering with each other.
    T22ActiveCoarseCtx active_coarse[T22_HELPER_COUNT];

    // Sub-pass ModelScene::draw (0x02adea80) slice job descriptor (protected by fanout_lock)
    uint32_t          md_scene_va;
    uint32_t          md_items_ptr;
    uint32_t          md_mask_val;
    uint32_t          md_submesh;
    uint32_t          md_k_idx;
    uint32_t          md_w3;
    uint32_t          md_w4;
    uint32_t          md_w5;
    uint32_t          md_w6;
    uint32_t          md_w7;
    uint32_t          md_w8;
    uint32_t          md_arg38;
    uint32_t          md_view_idx;
    uint32_t          md_pass_f34;
    uint32_t          md_pass_f3c;
    uint32_t          md_pass_f40;
    uint32_t          md_pass_f44;
    uint32_t          md_ring_obj;
    T22ModelDrawSlice md_slices[T22_HELPER_COUNT];
    uint32_t          md_n_chunks;
    volatile uint32_t md_next_chunk;
    uint32_t          md_init_chunk[T22_HELPER_COUNT];
    T22ModelDrawChunk md_chunks[T22_MAX_MD_CHUNKS];

    // Wave M/N/Q5: Intra-list active-node SMP job descriptor (FieldMap::draw / WorldField::bindAndDraw)
    uint32_t            al_self_va;
    uint32_t            al_pass_idx;
    uint32_t            al_indirect_mode;
    const uint32_t     *al_nodes;
    T22ActiveListExecFn al_exec_fn;
    uint8_t             al_arg_snap[0x40u];
    uint8_t             al_p9_snap[0x80u];
    T22ActiveListSlice  al_slices[T22_HELPER_COUNT];
    uint32_t            al_n_chunks;
    volatile uint32_t   al_next_chunk;
    uint32_t            al_init_chunk[T22_HELPER_COUNT];
    T22ActiveListChunk  al_chunks[T22_MAX_MD_CHUNKS];

    // Wave Q5 (A2): Actual fixed-slot DLs opened per helper in chunked persistent-DL waves
    uint32_t            helper_slots_used[T22_HELPER_COUNT];
    // Wave R2 + Wave T (Real Wii U): Strict per-frame cap (<= T22_R2_MAX_EXTRA_DLS_PER_FRAME = 12,
    // strictly inside T22_FIXED_SLOT_CAP = 24 fixed pre-allocated arena slots -> 0 extra MEM2!) on
    // newly unlocked coarse DM (2..3 DM) and small MD (4..5-shape / 6..8-shape 3-way) splits,
    // protected by fanout_lock during waves and reset once per frame before Stage 8 WorkerMgr::run.
    volatile uint32_t   r2_frame_extra_dls;

    // Wave M: Stage-0 2-way SMP job descriptor (Core 2 runs Renderer::calc + EffectMgr || Core 1 ModelMgr)
    void              (*s0_fn)(Cpu *c2, void *arg);
    void               *s0_arg;
    volatile uint32_t   s0_ran;

    // Wave Q9 (Cut Q9-1B) + Wave W (Eng W6): Dedicated coarse DepthShadow (0x02aa1200) descriptor
    // (prefers Core 2 / sw_core=2, falls back cleanly to GX2-idle Core 0 / sw_core=1!).
    // Strictly disjoint from fanout_lock waves so Core 1 + the other free core can run concurrent
    // ModelDraw/ActiveList fanouts while shd_worker_idx records DepthShadow into its own flat DL!
    uint8_t            *shd_mem;
    uint64_t            shd_fpcr;
    uint32_t            shd_caller_tp_va;
    uint32_t            shd_sead_core_slot;
    volatile uint32_t   shd_active;
    uint32_t            shd_worker_idx;
    uint32_t            shd_want_gen;
    uint32_t            shd_dl_pool_va;
    uint32_t            shd_display_va;
    uint32_t            shd_layer_va;
    uint32_t            shd_caller_dctx;
    uint32_t            shd_view_va;
    uint32_t            shd_sort_key;
    uint32_t            shd_slot_idx;
    uint64_t            shd_ds_obj;
    uint64_t            shd_ss_vtbl;
    uint64_t            shd_empty_cstr;
    uint64_t            shd_dl_va;
    uint64_t            shd_dirty_tex;
    volatile uint32_t   shd_ran;
    uint8_t             shd_dctx_snap[T22_DRAW_CTX_SNAP_SIZE];
    uint32_t            stat_shd_c2_dispatches;
    uint32_t            stat_shd_c0_dispatches;

    // Telemetry counters (diagnostic only; relaxed)
    uint32_t          stat_fanouts;
    uint32_t          stat_step_waves;
    uint32_t          stat_dm_waves;
    uint32_t          stat_coarse_splits;
    uint32_t          stat_coarse_3way_splits;
    uint32_t          stat_coarse_late_joins;
    uint32_t          stat_md_splits;
    uint32_t          stat_md_3way_splits;
    uint32_t          stat_md_late_joins;
    volatile uint32_t stat_md_helper_items;
    uint32_t          stat_helper_timeouts;
    volatile uint32_t stat_serial_fb;
    uint32_t          stat_frames;
    volatile uint32_t stat_enter_82f0;
    volatile uint32_t stat_enter_2fe0;
    volatile uint32_t stat_skip_alloc_dl;
    volatile uint32_t stat_skip_nsteps;
    volatile uint32_t stat_skip_c2_busy;
    volatile uint32_t stat_skip_c0_gx2;
    volatile uint32_t stat_skip_bm0;
    uint32_t          stat_ced0_calls;
    uint32_t          stat_ced0_widens;
    uint32_t          stat_ced0_gx2_masked;
    uint32_t          stat_wave_gx2_masked;
    uint32_t          stat_e9a0_calls;
    volatile uint32_t stat_empty_stage_skips;
    uint32_t          last_lms_jobs[3];
    uint32_t          last_all_cores;
    uint32_t          last_wmgr_nw;
    uint32_t          last_mc;
    volatile uint32_t last_coarse_bm;
    volatile uint32_t last_coarse_bw;
    volatile uint32_t last_coarse_bact;
    volatile uint32_t stat_drawlayer_core[T22_HELPER_COUNT];
    volatile uint32_t stat_helper_steps;
    volatile uint32_t stat_helper_methods;
    volatile uint32_t stat_helper_work[T22_HELPER_COUNT];
    uintptr_t         core_owner_cpu[T22_HELPER_COUNT];
    uint32_t          core_owner_depth[T22_HELPER_COUNT];

    T22HelperSlot     helpers[T22_HELPER_COUNT];
} T22RenderSmpPool;

static T22RenderSmpPool s_t22_pool;

// Exported query for gx2_device.c post-swap cmdbuf trim guard (avoids s_overflow_lock convoy during Layer3D).
bool t22_is_main_l3d_active(void) {
    return t22_host_load_rlx32(&s_t22_pool.main_l3d_active) != 0u;
}

// Audit #3: Quarantine a timed-out helper WITHOUT clearing its core_active_mask bit so no
// thread can reuse its job slot or DisplayListPool arena until done_gen == in_flight_gen!
static __attribute__((noinline, cold)) void t22_quarantine_helper(T22RenderSmpPool *p, T22HelperSlot *h, uint32_t want) {
    t22_host_store_rlx32(&h->in_flight_gen, want);
    t22_host_store_rel32(&h->in_flight, 1u);
    t22_host_fetch_or32(&p->quarantined_mask, 1u << h->helper_idx);
    p->stat_helper_timeouts++;
}

// Cold slow path: Reap any quarantined helpers whose delayed work has finally completed
// (or exited cleanly), and nudge any still-sleeping quarantined helper to self-heal.
static __attribute__((noinline, cold)) uint32_t t22_reap_quarantined_helpers_slow(T22RenderSmpPool *p) {
    uint32_t qmask = t22_host_load_rlx32(&p->quarantined_mask);
    if (qmask == 0u) {
        return 0u;
    }
    for (uint32_t hi = 0u; hi < T22_HELPER_COUNT; hi++) {
        uint32_t bit = 1u << hi;
        if ((qmask & bit) != 0u) {
            T22HelperSlot *h = &p->helpers[hi];
            if (t22_host_load_acq32(&h->in_flight) != 0u) {
                if (t22_host_load_acq32(&h->done_gen) == t22_host_load_rlx32(&h->in_flight_gen) ||
                    t22_host_load_acq32(&h->exited) != 0u) {
                    if (t22_host_cas32(&h->in_flight, 1u, 0u) != 0u) {
                        // Clear quarantined_mask BEFORE releasing core_active_mask so no caller
                        // can reclaim this arena while quarantine metadata is still set.
                        t22_host_fetch_and32(&p->quarantined_mask, ~bit);
                        t22_host_fetch_and32(&p->core_active_mask, ~bit);
                    }
                } else if (t22_host_load_acq32(&h->sleeping) != 0u &&
                           h->mtx != NULL && h->cv != NULL) {
                    if (wiiu_mutex_trylock(h->mtx)) {
                        wiiu_cond_broadcast(h->cv);
                        wiiu_mutex_unlock(h->mtx);
                    }
                }
            }
        }
    }
    return t22_host_load_rlx32(&p->quarantined_mask);
}

// Reap any quarantined helpers whose delayed work has finally completed (done_gen == in_flight_gen).
// Returns the remaining bitmask of still-quarantined helpers (0 iff all helpers are clean).
static inline uint32_t t22_reap_quarantined_helpers(T22RenderSmpPool *p) {
    if (__builtin_expect(t22_host_load_rlx32(&p->quarantined_mask) == 0u, 1)) {
        return 0u;
    }
    return t22_reap_quarantined_helpers_slow(p);
}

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
        if (__builtin_expect(t22_rt_unwinding(), 0)) {
            rt_unwind_point();
            return;
        }
        if (__builtin_expect(t22_host_load_rlx32(&s_t22_pool.quarantined_mask) != 0u, 0)) {
            (void)t22_reap_quarantined_helpers(&s_t22_pool);
        }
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
        if (__builtin_expect(s_t22_pool.core_owner_depth[cid] == 0u, 0)) {
            return;
        }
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
static inline ACNH_HOT bool t22_worker_is_dormant(const uint8_t *m, uint32_t worker_va) {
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

// Wave Q13: Returns true iff sead::Worker[sw_core] is non-null AND 100% dormant (post-tail-steal
// completion with acquire ordering!), safe for Core 1 to reclaim during Step 5+ Xlu/Water/Foliage!
static inline bool t22_tail_helper_ready(const uint8_t *m, uint32_t sw_core) {
    uint32_t w = s_t22_pool.wm_workers[sw_core];
    return (w != 0u) && t22_worker_is_dormant(m, w);
}

// Returns true iff `fn` is a known ARM64 `ret` (0xd65f03c0) empty virtual stub in ACNH `main`
// (the compiler emits per-TU empty `ret` stubs like 0x010019c0, 0x0247ab00..30, 0x01026100, etc.)
static inline bool t22_is_empty_ret_stub(const uint8_t *m, uint64_t fn) {
    if (fn == T22_EMPTY_VIRTUAL_PC || fn == 0x0175cf20ull) {
        return true;
    }
#ifdef __WIIU__
    if (fn >= (uint64_t)GUEST_LO && fn < 0x03900000ull && ((fn & 3ull) == 0ull)) {
        return (m_ld32(m, (uint32_t)fn) == 0xd65f03c0u);
    }
#else
    if (fn >= 0x01000000ull && fn < 0x03900000ull && ((fn & 3ull) == 0ull)) {
        return (m_ld32(m, (uint32_t)fn) == 0xd65f03c0u);
    }
#endif
    return false;
}

// Wave Q4 (J4): Inline 0x02ab4090 (Layer3D::preStep — 14 insns):
//   dctx = *(u64*)(rinfo+0x50); step = *(u32*)rinfo; vfn = *(u64*)(*(u64*)layer + 0x78);
//   vfn(layer, step); *(u8*)(dctx + 0x101) = 0;
// Fast-paths the proven pure-leaf ACNH Layer3D vfn[+0x78] targets (0x0175ced0, 0x0247ab70,
// or empty `ret` stub) since 0x02ab4090 ignores the return value!
ACNH_ALWAYS_INLINE void t22_call_pre_step(Cpu *c, uint32_t layer,
                                          uint32_t rinfo_va, uint64_t fn_pre) {
    uint8_t *m = c->mem;
    if (t22_is_empty_ret_stub(m, fn_pre)) {
        return;
    }
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(fn_pre == T22_LAYER3D_PRE_STEP_PC, 1)) {
        uint32_t dctx = m_ldp32(m, rinfo_va + 0x50u);
        uint32_t step = m_ld32(m, rinfo_va);
        uint32_t lvt  = m_ldp32(m, layer);
        uint64_t vfn  = (lvt != 0u) ? m_ld64(m, lvt + 0x78u) : 0ull;
        if (__builtin_expect(vfn != 0ull &&
                             vfn != 0x0175ced0ull &&
                             vfn != 0x0247ab70ull &&
                             !t22_is_empty_ret_stub(m, vfn), 0)) {
            c->x[0] = (uint64_t)layer;
            c->x[1] = (uint64_t)step;
            t22_call(c, vfn, 0x02ab40b4ull);
        }
        if (__builtin_expect(dctx != 0u, 1)) {
            m_st8(m, dctx + 0x101u, 0u);
        }
        return;
    }
#endif
    c->x[0] = (uint64_t)layer;
    c->x[1] = (uint64_t)rinfo_va;
    t22_call(c, fn_pre, 0x02a26160ull);
}

// Wave Q3: Exact pure-`ret` no-op check for real ACNH Layer3D::draw_ (0x02ab4980).
// Matches hle_game_02ab4980 (t39_field_jq_hot.c) & jump table 0x03a83898: skips steps 3, 6, 8, >=10
// (and all steps != 2 when layer+0xd49 & 8), plus early-exit flags, eliminating ~4% PC dispatch ghost!
static inline bool t22_02ab4980_is_pure_noop(const uint8_t *m, uint32_t tp32, uint32_t rinfo_va) {
    uint32_t lvt = m_ldp32(m, tp32);
    if (lvt != 0x041ae918u && lvt != 0x040815e8u && lvt != 0x041c39d0u) {
        return false;
    }
    if (((m_ld8(m, tp32 + 0xaa4u) & 0x10u) != 0u && m_ld32(m, tp32 + 0x230u) != 0u) ||
        m_ld32(m, rinfo_va + 4u) != 0u ||
        m_ld64(m, tp32 + 0xce0u) == 0ull) {
        return true;
    }
    uint32_t step = m_ld32(m, rinfo_va);
    if ((m_ld8(m, tp32 + 0xd49u) & 8u) != 0u) {
        return (step != 2u);
    }
    return (step > 9u || (((0x2b7u >> step) & 1u) == 0u));
}

#ifndef GAME_HOT_HLE_STANDALONE
static ACNH_HOT void t22_join_depth_shadow_c2(Cpu *c);
static ACNH_HOT void t22_poll_reap_depth_shadow_c2(Cpu *c);
static ACNH_HOT void t22_unlock_c2_tail_steal(Cpu *c, uint32_t wm32, uint32_t w0, uint32_t w1, uint32_t w2,
                                              uint32_t pre_jq8, uint32_t renderer);
#endif

// Execute one DrawMethod (exact 0x02a26100 loop body: preMethod -> active dlg -> postMethod).
static inline ACNH_HOT void t22_exec_one_dm(Cpu *c, uint32_t layer_va, uint32_t rinfo_va, uint32_t dm) {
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
#ifndef GAME_HOT_HLE_STANDALONE
            // Wave Q3: Unwrap sead::Delegate1<Layer3D, RenderInfo&>::invoke (0x02ab4f80),
            // short-circuit pure-ret 0x02ab4980 steps directly, and direct-call hle_game_02ab4980!
            if (fn_dlg == T22_LAYER3D_DELEGATE_INV_PC) {
                uint64_t obj = m_ld64(m, dlg_va + 0x08u);
                if (obj != 0ull) {
                    uint64_t mptr = m_ld64(m, dlg_va + 0x10u);
                    uint64_t madj = m_ld64(m, dlg_va + 0x18u);
                    uint64_t is_v = madj & 1ull;
                    if ((is_v | mptr) != 0ull) {
                        uint64_t tp  = obj + (uint64_t)((int64_t)madj >> 1);
                        uint64_t tgt = is_v
                            ? m_ld64(m, (uint32_t)(m_ld64(m, (uint32_t)tp) + mptr))
                            : mptr;
                        if (tgt == T22_LAYER3D_STATEFUL_PC) {
                            if (!t22_02ab4980_is_pure_noop(m, (uint32_t)tp, rinfo_va)) {
                                c->x[0] = tp;
                                c->x[1] = (uint64_t)rinfo_va;
                                t22_call_hle(c, hle_game_02ab4980, T22_LAYER3D_STATEFUL_PC, 0x02a261a8ull);
                                if (__builtin_expect(t22_host_load_rlx32(&s_t22_pool.shd_active) != 0u &&
                                                     t22_get_sead_core_id(c) == 0u, 0)) {
                                    t22_join_depth_shadow_c2(c);
                                }
                            }
                        } else if (!t22_is_empty_ret_stub(m, tgt)) {
                            c->x[0] = tp;
                            c->x[1] = (uint64_t)rinfo_va;
                            t22_call(c, tgt, 0x02a261a8ull);
                        }
                    }
                }
            } else if (fn_dlg == T22_LAYER3D_STATEFUL_PC) {
                if (!t22_02ab4980_is_pure_noop(m, dlg_va, rinfo_va)) {
                    c->x[0] = (uint64_t)dlg_va;
                    c->x[1] = (uint64_t)rinfo_va;
                    t22_call_hle(c, hle_game_02ab4980, T22_LAYER3D_STATEFUL_PC, 0x02a261a8ull);
                    if (__builtin_expect(t22_host_load_rlx32(&s_t22_pool.shd_active) != 0u &&
                                         t22_get_sead_core_id(c) == 0u, 0)) {
                        t22_join_depth_shadow_c2(c);
                    }
                }
            } else
#endif
            {
                c->x[0] = (uint64_t)dlg_va;
                c->x[1] = (uint64_t)rinfo_va;
                t22_call(c, fn_dlg, 0x02a261a8ull);
            }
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

// Complete agl::DrawContext per-DisplayList cached state reset (forensically verified on
// agl::DrawContext ctor 0x029c3350, 0x029c3560, 0x029c3570, 0x029c36d0, 0x029cddb0):
//   +0x0f0: mDisplayList (cleared before f_2a29b80 binds the new DisplayList)
//   +0x0f8: cached shader/state pointer set by f_29c3560 (MUST be cleared across fresh DLs
//           so Half B / Tail never skip re-binding shader/lighting state -> fixes Airport flicker!)
//   +0x101: mShaderMode (reset to 0 matching Layer3D::preStep f_29c36d0(ctx, 0, 0))
//   +0x102: cached state flag byte (zeroed in ctor f_29c3350)
// Preserves +0x108 (mDirtyTextureBitmask) so RT/texture barriers still fire safely across halves.
static inline void t22_reset_draw_ctx_dl_state(uint8_t *m, uint32_t dctx_va) {
    m_st64(m, dctx_va + 0xf0u, 0ull);
    m_st64(m, dctx_va + 0xf8u, 0ull);
    m_st8(m,  dctx_va + 0x101u, 0u);
    m_st8(m,  dctx_va + 0x102u, 0u);
}

// Mid-pass DL reset inside an already-bound RenderStep (e.g. ModelScene::draw 0x02adea80):
// clears mDisplayList (+0xf0), mShaderMode (+0x101), and cached state byte (+0x102),
// while PRESERVING +0xf8 (mBoundRenderBuffer*) and +0x108 (mDirtyTextureBitmask)!
static inline void t22_reset_draw_ctx_midpass_dl_state(uint8_t *m, uint32_t dctx_va) {
    m_st64(m, dctx_va + 0xf0u, 0ull);
    m_st8(m,  dctx_va + 0x101u, 0u);
    m_st8(m,  dctx_va + 0x102u, 0u);
}

// Execute a single RenderStep task on `c` using stack-local draw_ctx copy (full 0x1b0 B)
// & RenderInfo. Does NOT touch layer+0xc0 or display+0xc28/0xc30 (merged in strict order!).
// Returns the number of active DrawMethods executed (for diagnostic telemetry).
static uint32_t t22_run_step_task(Cpu *c, const T22RenderSmpPool *p, T22StepTask *task,
                                           uint32_t draw_ctx_va, uint32_t rinfo_va,
                                           uint32_t dl_name_va, uint32_t step_name_va) {
    uint8_t *m = c->mem;

    // Fresh per-step DrawContext snapshot (0x110 base + 0xa0 zeroed embedded NVNcommandBuffer)
    // with complete per-DL cached state reset (+0xf0, +0xf8, +0x101, +0x102) while preserving
    // +0x108 (mDirtyTextureBitmask) so RT barriers still fire safely!
    memcpy(m + draw_ctx_va, p->draw_ctx_snap, T22_DRAW_CTX_SNAP_SIZE);
    memset(m + draw_ctx_va + T22_DRAW_CTX_SNAP_SIZE, 0,
           T22_DRAW_CTX_FULL_SIZE - T22_DRAW_CTX_SNAP_SIZE);
    t22_reset_draw_ctx_dl_state(m, draw_ctx_va);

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
    t22_call_hle(c, hle_game_02a29b80, 0x02a29b80ull, lr_begin);
    uint32_t dl_idx = (uint32_t)c->x[0];

    // 2. Initialize stack-local RenderInfo (f_2a2b710) & set step_idx
    c->x[0] = (uint64_t)rinfo_va;
    c->x[1] = (uint64_t)draw_ctx_va;
    c->x[2] = (uint64_t)p->display_arg2;
    c->x[3] = (uint64_t)p->rinfo_arg3;
    c->x[4] = (uint64_t)(p->display_va + 0x10u);
    c->x[5] = (uint64_t)p->display_arg5;
    c->x[6] = (uint64_t)p->layer_va;
    t22_call_hle(c, hle_game_02a2b710, 0x02a2b710ull, lr_rinfo);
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
        t22_call_hle(c, hle_game_02a29d10, 0x02a29d10ull, lr_end);
        uint64_t dl = c->x[0];
        if (dl != 0ull) {
            m_st64(m, (uint32_t)dl + 0x30u, 0ull);
            if ((m_ld8(m, (uint32_t)dl + 0x258u) & 1u) != 0u) {
                finished_dl = dl;
            }
        }
    }
    __atomic_thread_fence(__ATOMIC_RELEASE);
    task->dl_va = finished_dl;
    return ran_methods;
}

// Execute a contiguous slice [dm_lo .. dm_hi) of stateless DrawMethods inside a single
// RenderStep into a private per-core FLAT DEPTH-1 sub-DisplayList with strictly unique
// monotonic `chunk->sort_key` (never nested CMD_CALL, preserving DRS & shadow_peek!).
// Never touches layer+0xc0 or display+0xc30; committed in strict chunk order after barrier!
// Returns the number of active DrawMethods executed (for diagnostic telemetry).
static uint32_t t22_run_dm_chunk_task(Cpu *c, const T22RenderSmpPool *p,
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
    t22_reset_draw_ctx_dl_state(m, draw_ctx_va);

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
    t22_call_hle(c, hle_game_02a29b80, 0x02a29b80ull, lr_begin);
    uint32_t dl_idx = (uint32_t)c->x[0];

    // 2. Clone full 0x58-byte post-preStep/post-stateful RenderInfo and rebind DrawContext
    (void)lr_rinfo;
    memcpy(m + rinfo_va, p->coarse_ri_snap, T22_RINFO_SIZE);
    m_st64(m, rinfo_va + 0x50u, (uint64_t)draw_ctx_va);
    if (m_ld64(m, rinfo_va + 0x08u) == (uint64_t)p->coarse_caller_dctx) {
        m_st64(m, rinfo_va + 0x08u, (uint64_t)draw_ctx_va);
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
        t22_call_hle(c, hle_game_02a29d10, 0x02a29d10ull, lr_end);
        uint64_t dl = c->x[0];
        if (dl != 0ull) {
            m_st64(m, (uint32_t)dl + 0x30u, 0ull);
            if ((m_ld8(m, (uint32_t)dl + 0x258u) & 1u) != 0u) {
                finished_dl = dl;
            }
        }
    }
    __atomic_thread_fence(__ATOMIC_RELEASE);
    chunk->dl_va = finished_dl;
    return ran_methods;
}

// Check whether core command arena `pos` has reached the safe upper bound for fixed-slot pinning.
// Leaves at least 1/32 headroom on Wii U (3/64 on host) so nvnCommandBuffer never overflows cmd_end!
static inline bool t22_cmd_arena_is_full(uint32_t cmd_pos, uint32_t cmd_cap) {
    if (__builtin_expect(cmd_cap < 0x10000u, 0)) {
        return false;
    }
#ifdef __WIIU__
    uint32_t limit = (uint32_t)(((uint64_t)cmd_cap * 31u) >> 5);
#else
    uint32_t limit = (uint32_t)(((uint64_t)cmd_cap * 61u) >> 6);
#endif
    return (cmd_pos >= limit);
}

static inline bool t22_md_helper_arena_ok(const uint8_t *m, uint32_t dl_pool_va, uint32_t cid) {
    if (dl_pool_va != 0u && cid < T22_HELPER_COUNT) {
        uint32_t h_arena = dl_pool_va + cid * 0x28u;
        uint32_t h_pos   = m_ld32(m, h_arena + 0x98u);
        uint32_t h_cap   = m_ld32(m, h_arena + 0x9cu);
        if (t22_cmd_arena_is_full(h_pos, h_cap)) {
            return false;
        }
    }
    return true;
}

// Pin DisplayListPool per-core command bump offset (pool + cid*0x28 + 0x98) to a FIXED
// constant non-drifting byte offset inside core `cid`'s command arena before opening a
// coarse-split / model-draw / active-list DisplayList (Wave Q6: 24 fixed non-overlapping
// slots: 8/32..31/32 on Wii U/Cemu reserving [0..8/32)=25% for serial base commands and
// >=1/32 headroom before cmd_end; preserving 8/16 & 9/16 for slots 0..1 on host tests via
// shift=6 1/64 slices; never moves backwards -> ZERO origin drift / +0.0 MiB overflow leak!).
static inline ACNH_HOT void t22_pin_core_cmd_pos_slot(uint8_t *m, uint32_t dl_pool_va,
                                             uint32_t cid, uint32_t slot_idx) {
    if (__builtin_expect(dl_pool_va == 0u || cid >= T22_HELPER_COUNT, 0)) {
        return;
    }
    uint32_t arena_va = dl_pool_va + cid * 0x28u;
    uint32_t cmd_pos  = m_ld32(m, arena_va + 0x98u);
    uint32_t cmd_cap  = m_ld32(m, arena_va + 0x9cu);
    if (__builtin_expect(cmd_cap < 0x10000u, 0)) {
        return;
    }
#ifdef __WIIU__
    static const uint32_t k_num[T22_FIXED_SLOT_CAP] = {
         8u,  9u, 10u, 11u, 12u, 13u, 14u, 15u,
        16u, 17u, 18u, 19u, 20u, 21u, 22u, 23u,
        24u, 25u, 26u, 27u, 28u, 29u, 30u, 31u
    };
    const uint32_t shift = 5u;
#else
    // Host unit tests (Tests 10A/14B) verify slot 0 == 8/16 (32/64) and slot 1 == 9/16 (36/64)
    // while giving 24 strictly-ascending 4KB-aligned non-overlapping slots up to 61/64.
    static const uint32_t k_num[T22_FIXED_SLOT_CAP] = {
        32u, 36u, 40u, 41u, 42u, 43u, 44u, 45u,
        46u, 47u, 48u, 49u, 50u, 51u, 52u, 53u,
        54u, 55u, 56u, 57u, 58u, 59u, 60u, 61u
    };
    const uint32_t shift = 6u;
#endif
    uint32_t start = (slot_idx < T22_FIXED_SLOT_CAP) ? slot_idx : (T22_FIXED_SLOT_CAP - 1u);
    for (uint32_t s = start; s < T22_FIXED_SLOT_CAP; s++) {
        uint32_t fixed_off = (uint32_t)(((uint64_t)cmd_cap * (uint64_t)k_num[s]) >> shift) & ~0xFFFu;
        if (cmd_pos < fixed_off && fixed_off < cmd_cap) {
            m_st32(m, arena_va + 0x98u, fixed_off);
            return;
        }
    }
}

// Wave Q9 (Cut Q9-1A): Pin serial layer DisplayList cmd_pos to fixed 4 KiB-aligned per-layer
// slots inside the pre-SMP [0 .. 8/32) command-ring region (or monotonic 4 KiB grid once past
// the fixed slot) strictly for dynamic ring pools (cmd_cap >= 64 KiB) so serial layers hit the
// exact same Overflow nodes every frame with ZERO calloc/lock/trim churn.
static inline void t22_pin_serial_layer_cmd_pos(uint8_t *m, uint32_t dl_pool_va,
                                                uint32_t cid, uint32_t slot_hint) {
    if (__builtin_expect(dl_pool_va == 0u || cid >= T22_HELPER_COUNT, 0)) {
        return;
    }
    uint32_t arena_va = dl_pool_va + cid * 0x28u;
    uint32_t cmd_pos  = m_ld32(m, arena_va + 0x98u);
    uint32_t cmd_cap  = m_ld32(m, arena_va + 0x9cu);
    if (__builtin_expect(cmd_cap < 0x10000u, 0)) {
        return;
    }
    uint32_t limit = (uint32_t)(((uint64_t)cmd_cap * 31ull) >> 5) & ~0xFFFu;
    if (__builtin_expect(cmd_pos >= limit, 0)) {
        return;
    }
    if (slot_hint < 16u && cmd_cap >= 0x40000u) {
        uint32_t base_budget = (cmd_cap >> 2) & ~0xFFFu; // [0 .. 8/32), disjoint from SMP [8/32 .. 31/32)
        uint32_t stride      = (base_budget >> 4) & ~0xFFFu;
        if (stride >= 0x1000u) {
            uint32_t target = slot_hint * stride;
            if (cmd_pos <= target && target < base_budget) {
                if (target != cmd_pos) {
                    m_st32(m, arena_va + 0x98u, target);
                }
                return;
            }
        }
    }
    uint32_t aligned = (cmd_pos + 0xFFFu) & ~0xFFFu;
    if (aligned > cmd_pos && aligned < limit) {
        m_st32(m, arena_va + 0x98u, aligned);
    }
}

// Execute one helper slice (Slice B on Core 2 or Slice C on Core 0) of a retail bit12=0
// Layer3D Zero-Bloat 2-Way / 3-Way Coarse Split into EXACTLY ONE DisplayList at a fixed
// Execute 1..T22_MAX_MULTI_SEGS flattened stateless step-DM segments into the currently-open DisplayList.
static inline ACNH_HOT uint32_t t22_exec_step_dm_segs(Cpu *c, uint32_t display, uint32_t draw_ctx,
                                             uint32_t layer, uint32_t rinfo_arg3,
                                             uint32_t display_arg2, uint32_t display_arg5,
                                             uint32_t rinfo_va,
                                             const T22StepDmSeg *segs, uint32_t seg_cnt,
                                             uint64_t lr_rinfo) {
    uint8_t *m = c->mem;
    uint32_t ran_methods = 0u;
    for (uint32_t si = 0u; si < seg_cnt; si++) {
        const T22StepDmSeg *sg = &segs[si];
        c->x[0] = (uint64_t)rinfo_va;
        c->x[1] = (uint64_t)draw_ctx;
        c->x[2] = (uint64_t)display_arg2;
        c->x[3] = (uint64_t)rinfo_arg3;
        c->x[4] = (uint64_t)(display + 0x10u);
        c->x[5] = (uint64_t)display_arg5;
        c->x[6] = (uint64_t)layer;
        t22_call_hle(c, hle_game_02a2b710, 0x02a2b710ull, lr_rinfo);
        m_st32(m, rinfo_va, sg->step_idx);

        uint32_t lvt    = m_ldp32(m, layer);
        uint64_t fn_pre = m_ld64(m, lvt + 0x50u);
        t22_call_pre_step(c, layer, rinfo_va, fn_pre);

        uint32_t ptr = sg->step_ptr;
        for (uint32_t j = sg->dm_lo; j < sg->dm_hi; j++) {
            uint32_t dm = m_ldp32(m, ptr + (j << 3));
            if (dm != 0u && (m_ld8(m, dm + 0x38u) & 1u) != 0u) {
                ran_methods++;
            }
            t22_exec_one_dm(c, layer, rinfo_va, dm);
        }

        lvt = m_ldp32(m, layer);
        uint64_t fn_post = m_ld64(m, lvt + 0x68u);
        if (!t22_is_empty_ret_stub(m, fn_post) && fn_post != T22_LAYER3D_POST_STEP_PC) {
            c->x[0] = (uint64_t)layer;
            c->x[1] = (uint64_t)rinfo_va;
            t22_call(c, fn_post, 0x02a261dcull);
        }
    }
    return ran_methods;
}

// non-drifting origin (sort_key = sl->sort_key).
static ACNH_HOT uint32_t t22_run_coarse_helper_task(Cpu *c, T22RenderSmpPool *p, uint32_t sw_core,
                                                    uint32_t draw_ctx_va, uint32_t rinfo_va,
                                                    uint32_t dl_name_va, uint32_t step_name_va) {
    uint8_t *m = c->mem;
    T22CoarseSlice *sl = &p->coarse_slices[sw_core];
    sl->dl_va     = 0ull;
    sl->ran       = 0u;
    sl->dirty_tex = 0ull;

    // Fresh DrawContext snapshot from caller (reflects Pre + earlier steps + preStep +
    // leading stateful DMs), with COMPLETE per-DL cached state reset (+0xf0, +0xf8, +0x101,
    // +0x102) so neither helper ever skips shader/lighting binds! Preserves +0x108 (mDirtyTextureBitmask).
    memcpy(m + draw_ctx_va, p->draw_ctx_snap, T22_DRAW_CTX_SNAP_SIZE);
    memset(m + draw_ctx_va + T22_DRAW_CTX_SNAP_SIZE, 0,
           T22_DRAW_CTX_FULL_SIZE - T22_DRAW_CTX_SNAP_SIZE);
    t22_reset_draw_ctx_dl_state(m, draw_ctx_va);

    m_st64(m, dl_name_va + 0x00u, p->ss_vtbl);
    m_st64(m, dl_name_va + 0x08u, p->empty_cstr);
    m_st64(m, step_name_va + 0x00u, p->ss_vtbl);
    m_st64(m, step_name_va + 0x08u, 0x039bedb8ull); // "All"

    // Pin helper core's DisplayListPool bump offset to fixed constant slot (ZERO origin drift!)
    t22_pin_core_cmd_pos_slot(m, p->dl_pool_va, sw_core, p->coarse_slot_base);

    // 1. Open ONE DisplayList (f_2a29b80) on helper's private core_id arena
    c->x[0] = (uint64_t)p->dl_pool_va;
    c->x[1] = (uint64_t)draw_ctx_va;
    c->x[2] = (uint64_t)dl_name_va;
    c->x[3] = (uint64_t)step_name_va;
    c->x[4] = (uint64_t)sl->sort_key;
    t22_call_hle(c, hle_game_02a29b80, 0x02a29b80ull, 0x02a283c8ull);
    uint32_t dl_idx = (uint32_t)c->x[0];
    if (__builtin_expect(dl_idx == 0xffffffffu, 0)) {
        // Leave sl->ran = 0 so caller seamlessly runs this slice serially with zero dropped draws!
        return 0u;
    }

    uint32_t ran_methods = 0u;
    if (p->job_mode == T22_JOB_COARSE_STEPS) {
        uint32_t n_steps = sl->step_cnt;
        uint32_t buf_cap = m_ld32(m, p->layer_va + 0xb0u);
        uint32_t buf_arr = m_ldp32(m, p->layer_va + 0xb8u);
        for (uint32_t k = 0u; k < n_steps; k++) {
            uint32_t s_idx = sl->step_ids[k];
            c->x[0] = (uint64_t)rinfo_va;
            c->x[1] = (uint64_t)draw_ctx_va;
            c->x[2] = (uint64_t)p->display_arg2;
            c->x[3] = (uint64_t)p->rinfo_arg3;
            c->x[4] = (uint64_t)(p->display_va + 0x10u);
            c->x[5] = (uint64_t)p->display_arg5;
            c->x[6] = (uint64_t)p->layer_va;
            t22_call_hle(c, hle_game_02a2b710, 0x02a2b710ull, 0x02a28124ull);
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
    } else if (p->job_mode == T22_JOB_COARSE_MULTI_DMS) {
        ran_methods = t22_exec_step_dm_segs(c, p->display_va, draw_ctx_va, p->layer_va,
                                            p->rinfo_arg3, p->display_arg2, p->display_arg5,
                                            rinfo_va, sl->segs, sl->seg_cnt, 0x02a28124ull);
    } else {
        // T22_JOB_COARSE_DMS: clone exact 0x58-byte post-preStep/leading-DM RenderInfo from
        // caller (preserving all override_rb / viewport / scissor / camera mutations!) and
        // rebind its DrawContext pointer (+0x50, and +0x08 if matching caller dctx) to helper.
        memcpy(m + rinfo_va, p->coarse_ri_snap, T22_RINFO_SIZE);
        m_st64(m, rinfo_va + 0x50u, (uint64_t)draw_ctx_va);
        if (m_ld64(m, rinfo_va + 0x08u) == (uint64_t)p->coarse_caller_dctx) {
            m_st64(m, rinfo_va + 0x08u, (uint64_t)draw_ctx_va);
        }

        uint32_t ptr = p->coarse_step_ptr;
        for (uint32_t j = sl->dm_lo; j < sl->dm_hi; j++) {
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
    t22_call_hle(c, hle_game_02a29d10, 0x02a29d10ull, 0x02a285ccull);
    uint64_t dl = c->x[0];
    uint64_t finished_dl = 0ull;
    if (dl != 0ull) {
        m_st64(m, (uint32_t)dl + 0x30u, 0ull);
        if ((m_ld8(m, (uint32_t)dl + 0x258u) & 1u) != 0u) {
            finished_dl = dl;
        }
    }
    sl->dirty_tex = m_ld64(m, draw_ctx_va + 0x108u);
    sl->dl_va     = finished_dl;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    sl->ran       = 1u;
    return ran_methods;
}

// Wave Q5 (A2): Persistent per-core worker DL coarse chunk loop — keeps ONE open flat depth-1 DL
// across consecutive stolen chunks (`ci == open_next_ci`), cutting beginDL/endDL overhead while
// strictly preserving ascending sort_key order, core_active_mask arena ownership, quarantine, and
// +0x108 mDirtyTextureBitmask OR-merge!
static __attribute__((noinline)) ACNH_HOT uint32_t t22_run_coarse_chunks_persistent(
    Cpu *c, T22RenderSmpPool *p, uint32_t sw_core,
    uint32_t draw_ctx_va, uint32_t rinfo_va,
    uint32_t dl_name_va, uint32_t step_name_va, uint32_t *out_ran) {
    uint8_t *m         = c->mem;
    uint32_t n_chunks  = p->coarse_n_chunks;
    uint32_t slot_idx  = 0u;
    uint32_t ran_m     = 0u;
    uint32_t ran_c     = 0u;
    uint32_t open_dl   = 0xffffffffu;
    uint32_t open_fci  = 0u;
    uint32_t open_nci  = 0xffffffffu;

    m_st64(m, dl_name_va   + 0x00u, p->ss_vtbl);
    m_st64(m, dl_name_va   + 0x08u, p->empty_cstr);
    m_st64(m, step_name_va + 0x00u, p->ss_vtbl);
    m_st64(m, step_name_va + 0x08u, 0x039bedb8ull); // "All"

    for (;;) {
        if (ran_c > 0u &&
            ((sw_core == 1u && t22_gx2_busy() != 0u) ||
             (sw_core == 2u && t22_audren_active() != 0u &&
              (t22_gx2_busy() == 0u ||
               n_chunks <= 1u || t22_host_load_rlx32(&p->coarse_next_chunk) >= n_chunks - 1u)))) {
            break; // Yield cleanly to GX2 (Core 0), or to Audren (Core 2) only when Core 0 is free or <=1 chunk left
        }
        uint32_t ci = t22_host_fetch_add_rlx32(&p->coarse_next_chunk, 1u);
        if (ci >= n_chunks) {
            break;
        }
        T22CoarseChunk *ch = &p->coarse_chunks[ci];
        ch->dl_va     = 0ull;
        ch->dirty_tex = 0ull;
        t22_host_store_rlx32(&ch->owner_cid, sw_core);
        t22_host_store_rlx32(&ch->ran, 0u);

        int fused = (open_dl != 0xffffffffu && ci == open_nci) ? 1 : 0;
        if (!fused) {
            if (open_dl != 0xffffffffu) {
                c->x[0] = (uint64_t)p->dl_pool_va;
                c->x[1] = (uint64_t)open_dl;
                t22_call_hle(c, hle_game_02a29d10, 0x02a29d10ull, 0x02a285ccull);
                uint64_t dl = c->x[0];
                uint64_t finished_dl = 0ull;
                if (dl != 0ull) {
                    m_st64(m, (uint32_t)dl + 0x30u, 0ull);
                    if ((m_ld8(m, (uint32_t)dl + 0x258u) & 1u) != 0u) {
                        finished_dl = dl;
                    }
                }
                T22CoarseChunk *fch = &p->coarse_chunks[open_fci];
                fch->dirty_tex = m_ld64(m, draw_ctx_va + 0x108u);
                fch->dl_va     = finished_dl;
                t22_host_store_rel32(&fch->ran, 1u);
                open_dl = 0xffffffffu;
            }

            memcpy(m + draw_ctx_va, p->draw_ctx_snap, T22_DRAW_CTX_SNAP_SIZE);
            memset(m + draw_ctx_va + T22_DRAW_CTX_SNAP_SIZE, 0,
                   T22_DRAW_CTX_FULL_SIZE - T22_DRAW_CTX_SNAP_SIZE);
            t22_reset_draw_ctx_dl_state(m, draw_ctx_va);
            t22_pin_core_cmd_pos_slot(m, p->dl_pool_va, sw_core, p->coarse_slot_base + slot_idx++);

            c->x[0] = (uint64_t)p->dl_pool_va;
            c->x[1] = (uint64_t)draw_ctx_va;
            c->x[2] = (uint64_t)dl_name_va;
            c->x[3] = (uint64_t)step_name_va;
            c->x[4] = (uint64_t)ch->sort_key;
            t22_call_hle(c, hle_game_02a29b80, 0x02a29b80ull, 0x02a283c8ull);
            uint32_t dl_idx = (uint32_t)c->x[0];
            if (__builtin_expect(dl_idx == 0xffffffffu, 0)) {
                ran_c++;
                continue; // Leave ch->ran = 0 so caller runs chunk serially!
            }
            open_dl  = dl_idx;
            open_fci = ci;
            open_nci = ci + 1u;
        } else {
            open_nci = ci + 1u;
        }

        if (p->job_mode == T22_JOB_COARSE_CHUNK_STEPS) {
            uint32_t n_steps = ch->step_cnt;
            uint32_t buf_cap = m_ld32(m, p->layer_va + 0xb0u);
            uint32_t buf_arr = m_ldp32(m, p->layer_va + 0xb8u);
            for (uint32_t k = 0u; k < n_steps; k++) {
                uint32_t s_idx = ch->step_ids[k];
                c->x[0] = (uint64_t)rinfo_va;
                c->x[1] = (uint64_t)draw_ctx_va;
                c->x[2] = (uint64_t)p->display_arg2;
                c->x[3] = (uint64_t)p->rinfo_arg3;
                c->x[4] = (uint64_t)(p->display_va + 0x10u);
                c->x[5] = (uint64_t)p->display_arg5;
                c->x[6] = (uint64_t)p->layer_va;
                t22_call_hle(c, hle_game_02a2b710, 0x02a2b710ull, 0x02a28124ull);
                m_st32(m, rinfo_va, s_idx);

                if (buf_arr != 0u) {
                    uint32_t sb = (buf_cap > s_idx) ? (buf_arr + s_idx * 0x820u) : buf_arr;
                    if ((m_ld8(m, sb + 0x818u) & 1u) != 0u) {
                        uint32_t cnt = m_ld32(m, sb + 0x08u);
                        uint32_t ptr = m_ldp32(m, sb + 0x10u);
                        for (uint32_t j = 0u; j < cnt; j++) {
                            uint32_t dm = m_ldp32(m, ptr + (j << 3));
                            if (dm != 0u && (m_ld8(m, dm + 0x38u) & 1u) != 0u) {
                                ran_m++;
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
        } else if (p->job_mode == T22_JOB_COARSE_CHUNK_MULTI_DMS) {
            ran_m += t22_exec_step_dm_segs(c, p->display_va, draw_ctx_va, p->layer_va,
                                           p->rinfo_arg3, p->display_arg2, p->display_arg5,
                                           rinfo_va, ch->segs, ch->seg_cnt, 0x02a28124ull);
        } else {
            memcpy(m + rinfo_va, p->coarse_ri_snap, T22_RINFO_SIZE);
            m_st64(m, rinfo_va + 0x50u, (uint64_t)draw_ctx_va);
            if (m_ld64(m, rinfo_va + 0x08u) == (uint64_t)p->coarse_caller_dctx) {
                m_st64(m, rinfo_va + 0x08u, (uint64_t)draw_ctx_va);
            }

            uint32_t ptr = p->coarse_step_ptr;
            for (uint32_t j = ch->dm_lo; j < ch->dm_hi; j++) {
                uint32_t dm = m_ldp32(m, ptr + (j << 3));
                if (dm != 0u && (m_ld8(m, dm + 0x38u) & 1u) != 0u) {
                    ran_m++;
                }
                t22_exec_one_dm(c, p->layer_va, rinfo_va, dm);
            }
        }

        if (fused) {
            t22_host_store_rlx32(&ch->ran, 2u); // 2 = embedded in open_fci's DL!
        }
        ran_c++;
    }

    if (open_dl != 0xffffffffu) {
        c->x[0] = (uint64_t)p->dl_pool_va;
        c->x[1] = (uint64_t)open_dl;
        t22_call_hle(c, hle_game_02a29d10, 0x02a29d10ull, 0x02a285ccull);
        uint64_t dl = c->x[0];
        uint64_t finished_dl = 0ull;
        if (dl != 0ull) {
            m_st64(m, (uint32_t)dl + 0x30u, 0ull);
            if ((m_ld8(m, (uint32_t)dl + 0x258u) & 1u) != 0u) {
                finished_dl = dl;
            }
        }
        T22CoarseChunk *fch = &p->coarse_chunks[open_fci];
        fch->dirty_tex = m_ld64(m, draw_ctx_va + 0x108u);
        fch->dl_va     = finished_dl;
        t22_host_store_rel32(&fch->ran, 1u);
    }

    p->helper_slots_used[sw_core] = slot_idx;
    *out_ran = ran_c;
    return ran_m;
}

// ============================================================================
// Sub-Pass ModelScene::draw (0x02adea80) Parallel Slice Helpers
//   - Exact bit-identical ModelDrawContext initialization (0x02adbc10 + view +
//     premultiplied scene color + per-core UBO ring + pass fields + LineWidth /
//     PointSize), WITHOUT mutating shared scene+0x0d or elem+0x409 (pre-mutated
//     ONCE on caller core before waking helpers -> 100% TSan-clean!).
//   - Strict callee whitelist (0x02ae7b10 ModelNw::draw + 0x02adba50 -> 0x01667700
//     FieldMap::draw) and lazy fog UBO pre-warming (0x02adf3e0) guarantee zero
//     shared-memory writes across cores.
// ============================================================================

static const uint8_t s_t22_gc_template[0x6f] = {
    0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x80, 0x3f, 0x00, 0x00, 0x80, 0x3f,
    0x00, 0x00, 0x80, 0x3f, 0x00, 0x00, 0x80, 0x3f,
    0x00, 0x00, 0x00, 0x3f, 0xff, 0xff, 0xff, 0xff,
    0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff,
    5, 5, 6, 6, 1, 1, 5, 5, 6, 6, 1, 1, 5, 5, 6, 6,
    1, 1, 5, 5, 6, 6, 1, 1, 5, 5, 6, 6, 1, 1, 5, 5,
    6, 6, 1, 1, 5, 5, 6, 6, 1, 1, 5, 5, 6, 6, 1, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0x04, 0x02, 0x05, 0x01, 0x01, 0x01, 0x01, 0x02,
    0x02, 0x00, 0x00,
};

#define T22_BP8(s, d) \
    s, s, d, d, 1, 1, s, s, d, d, 1, 1, s, s, d, d, 1, 1, s, s, d, d, 1, 1, \
    s, s, d, d, 1, 1, s, s, d, d, 1, 1, s, s, d, d, 1, 1, s, s, d, d, 1, 1

static const uint8_t s_t22_blend_alt[2][48] = {
    { T22_BP8(0x61u, 0x64u) },
    { T22_BP8(0x09u, 0x01u) },
};
#undef T22_BP8

static __attribute__((noinline)) ACNH_HOT void t22_init_model_draw_ctx(
    uint8_t *m, uint32_t ctx, uint64_t draw_ctx, uint64_t scene_u64,
    uint32_t w3, uint32_t w4, uint32_t w5, uint32_t w6, uint32_t w7,
    uint32_t sp0_colmask, uint32_t sp8_val) {
    uint32_t scene = (uint32_t)scene_u64;

    m_st32(m, ctx + 0x00u, w6);
    m_st32(m, ctx + 0x04u, w3);
    m_st32(m, ctx + 0x08u, w4);
    m_st32(m, ctx + 0x0cu, sp8_val);
    m_st64(m, ctx + 0x10u, scene_u64);
    m_st64(m, ctx + 0x18u, draw_ctx);

    m_st8(m,  ctx + 0x20u, m_ld8(m, scene + 0x08u));
    m_st8(m,  ctx + 0x21u, (uint8_t)w5);
    m_st8(m,  ctx + 0x22u, (uint8_t)w7);
    m_st8(m,  ctx + 0x23u, 0u);
    m_st64(m, ctx + 0x28u, 0ull);
    m_st16(m, ctx + 0x30u, 0u);
    m_st16(m, ctx + 0x33u, 0xffffu);
    m_st32(m, ctx + 0x36u, 0xffff0000u);
    m_st64(m, ctx + 0x3cu, 0ull);
    m_st32(m, ctx + 0x148u, 0u);
    m_st32(m, ctx + 0x1a0u, 0xffffffffu);
    memset(m + ctx + 0x14cu, 0xff, 0x44u);
    memset(m + ctx + 0x1a4u, 0x00, 0x10u);
    m_st64(m, ctx + 0x1b8u, 0ull);
    memset(m + ctx + 0x1c0u, 0x00, 0x20u);

    memcpy(m + ctx + 0x1e0u, s_t22_gc_template, sizeof(s_t22_gc_template));
    m_st32(m, ctx + 0x250u, 0xffffffffu);

    m_st64(m, ctx + 0x258u, 0ull);
    m_st64(m, ctx + 0x260u, 0xffffffff00000000ull);
    m_st64(m, ctx + 0x268u, scene_u64 + 0x328ull);
    m_st8(m,  ctx + 0x35u,  0u);

    uint16_t flags36 = 0u;
    if (((w7 & 0x30u) | (w6 & 0x2000u)) != 0u) {
        flags36 = 0x0040u;
        memcpy(m + ctx + 0x208u, s_t22_blend_alt[0], 48u);
    } else if ((w6 & 0x800u) != 0u) {
        memcpy(m + ctx + 0x208u, s_t22_blend_alt[1], 48u);
    }

    uint32_t w9_rgb = ((w6 & 0x200u) == 0u) ? 1u : 0u;
    uint32_t w11_a;
    uint32_t pass_b = w5 & 0xffu;
    if (((uint32_t)(pass_b - 1u) < 2u) || (pass_b == 9u)) {
        w9_rgb = 0u;
        w11_a  = 0u;
    } else if (pass_b == 4u) {
        w11_a = 0u;
    } else {
        w11_a = 1u;
    }
    w9_rgb |= (w6 & 0x4000u) >> 14;
    w11_a  |= (w6 & 0x8000u) >> 15;
    uint32_t nib = (w9_rgb != 0u ? 7u : 0u) | (w11_a != 0u ? 8u : 0u);
    m_st32(m, ctx + 0x3cu, (nib * 0x11111111u) & sp0_colmask);

    if ((w6 & 0x100000u) == 0u) {
        flags36 |= 0x0020u;
    }
    uint8_t s_a = m_ld8(m, scene + 0x0au);
    if ((s_a & 1u) != 0u) flags36 |= 0x0001u;
    if ((s_a & 8u) != 0u) flags36 |= 0x0400u;
    if ((s_a & 4u) != 0u) flags36 |= 0x0100u;
    m_st16(m, ctx + 0x36u, flags36);

    memcpy(m + ctx + 0x48u, m + scene + 0x20u, 0xe8u);
    m_st8(m, ctx + 0x32u, 0xffu);
}

static __attribute__((noinline)) ACNH_HOT void t22_setup_model_draw_ctx(
    Cpu *c, uint32_t ctx_va, uint32_t draw_ctx, uint32_t scene, uint32_t sw_core,
    uint32_t w3, uint32_t w4, uint32_t w5, uint32_t w6, uint32_t w7, uint32_t w8,
    uint32_t arg38, uint32_t view_idx, uint32_t pass_f34, uint32_t pass_f3c,
    uint32_t pass_f40, uint32_t pass_f44, uint32_t ring_obj) {
    uint8_t *m = c->mem;

    t22_init_model_draw_ctx(m, ctx_va, (uint64_t)draw_ctx, (uint64_t)scene,
                            w3, w4, w5, w6, w7, w8, arg38);

    // View setup (READ-ONLY on scene; elem+0x409 |= 1 was pre-applied once on caller core!)
    if ((uint32_t)m_ld8(m, ctx_va + 0x39u) != view_idx) {
        m_st8(m, ctx_va + 0x39u, (uint8_t)view_idx);
        uint32_t v    = view_idx & 0xffu;
        uint32_t arr  = m_ldp32(m, scene + 0x18u);
        uint32_t cnt  = m_ld32(m, scene + 0x10u);
        uint32_t elem = (cnt > v) ? (arr + v * 0x410u) : arr;
        m_st64(m, ctx_va + 0x28u,  (uint64_t)elem + 0x390ull);
        m_st32(m, ctx_va + 0x148u, 0xffffffffu);
    }

    // Premultiplied scene color setup (0x02adc0c0)
    float alpha = m_ldf32(m, scene + 0x350u);
    m_stf32(m, ctx_va + 0x1a4u, m_ldf32(m, scene + 0x344u) * alpha);
    m_stf32(m, ctx_va + 0x1a8u, m_ldf32(m, scene + 0x348u) * alpha);
    m_stf32(m, ctx_va + 0x1acu, m_ldf32(m, scene + 0x34cu) * alpha);
    m_st32(m,  ctx_va + 0x1b0u, m_ld32(m, scene + 0x350u));

    // Per-core dynamic UBO ring lookup (ring_obj + sw_core * 0x30)
    uint32_t rbase    = ring_obj + sw_core * 0x30u;
    uint64_t ring_ptr = m_ld64(m, rbase + 0x20u);
    uint32_t ring_sz  = m_ld32(m, rbase + 0x28u) +
                        (m_ld32(m, rbase + 0x18u) - m_ld32(m, rbase + 0x20u));
    m_st64(m, ctx_va + 0x258u, ring_ptr);
    m_st32(m, ctx_va + 0x260u, ring_sz);

    // Pass fields (0x02adbf40)
    m_st8(m,  ctx_va + 0x35u,  (uint8_t)pass_f34);
    m_st8(m,  ctx_va + 0x38u,  (uint8_t)pass_f3c);
    m_st32(m, ctx_va + 0x1a0u, pass_f40);
    m_st8(m,  ctx_va + 0x23u,  (uint8_t)pass_f44);

    // Emit SetLineWidth & SetPointSize into THIS core's command buffer (Wave M: direct host fast-path!)
    uint32_t lw_slot = m_ldp32(m, 0x04318850u);
    uint32_t ps_slot = m_ldp32(m, 0x04318848u);
    uint64_t lw_fn   = (lw_slot != 0u) ? m_ld64(m, lw_slot) : 0ull;
    uint64_t ps_fn   = (ps_slot != 0u) ? m_ld64(m, ps_slot) : 0ull;
    uint32_t cb_va   = m_ldp32(m, draw_ctx + 0xc0u);
    NvnCmdBufEx *cbx = (lw_fn >= HLE_BASE || ps_fn >= HLE_BASE)
                     ? nvn_resolve_cbx(m, cb_va) : NULL;
    if (lw_fn != 0ull) {
        if (__builtin_expect(cbx != NULL && lw_fn >= HLE_BASE, 1)) {
            nvn_cbx_set_line_width(cbx, m_ldf32(m, scene + 0x354u));
        } else {
            c->x[0] = (uint64_t)cb_va;
            t22_v_set32(c, 0u, m_ld32(m, scene + 0x354u));
            t22_call(c, lw_fn, 0x02adec44ull);
        }
    }
    if (ps_fn != 0ull) {
        if (__builtin_expect(cbx != NULL && ps_fn >= HLE_BASE, 1)) {
            nvn_cbx_set_point_size(cbx, m_ldf32(m, scene + 0x358u));
        } else {
            c->x[0] = (uint64_t)cb_va;
            t22_v_set32(c, 0u, m_ld32(m, scene + 0x358u));
            t22_call(c, ps_fn, 0x02adec54ull);
        }
    }
}

static inline ACNH_HOT void t22_close_model_draw_occ_query(Cpu *c, uint32_t ctx_va) {
    uint8_t *m = c->mem;
    if (m_ld64(m, ctx_va + 0x1b8u) != 0ull) {
        uint32_t dctx_end = m_ldp32(m, ctx_va + 0x18u);
        uint32_t re_slot  = m_ldp32(m, 0x043188b8u);
        if (re_slot != 0u) {
            uint64_t re_fn = m_ld64(m, re_slot);
            if (re_fn != 0ull) {
                c->x[0] = m_ld64(m, dctx_end + 0xc0u);
                c->x[1] = 1ull;
                t22_call(c, re_fn, 0x02adbf94ull);
            }
        }
        m_st64(m, ctx_va + 0x1b8u, 0ull);
    }
}

static __attribute__((noinline)) ACNH_HOT uint32_t t22_exec_model_draw_range(
    Cpu *c, uint32_t ctx_va, uint32_t items_ptr, uint32_t item_lo, uint32_t item_hi,
    uint32_t mask_val, uint32_t submesh_filter, uint32_t k_idx) {
    uint8_t *m = c->mem;
    uint32_t track_first   = k_idx & 2u;
    uint32_t filter_sub    = k_idx & 4u;
    uint32_t mark_drawn    = k_idx & 8u;
    uint32_t use_occ_query = k_idx & 16u;
    uint32_t drawn         = 0u;

    for (uint32_t i = item_lo; i < item_hi; i++) {
        uint32_t item = m_ldp32(m, items_ptr + (i << 3));
        if ((mask_val & m_ld32(m, item + 0x08u)) == 0u) {
            continue;
        }
        if (filter_sub != 0u) {
            if ((uint32_t)m_ld16(m, item + 0x16u) != submesh_filter) {
                continue;
            }
        }

        uint32_t render_mode = ((uint32_t)m_ld8(m, item + 0x15u) >> 2) & 3u;
        int32_t  cached_mode = (int32_t)(int8_t)m_ld8(m, ctx_va + 0x33u);
        uint8_t  item_f14    = m_ld8(m, item + 0x14u);
        if ((int32_t)render_mode != cached_mode) {
            m_st8(m, ctx_va + 0x33u, (uint8_t)render_mode);
            uint8_t saved_b02 = m_ld8(m, ctx_va + 0x02u);
            if (item_f14 != 0xffu && (saved_b02 & 1u) == 0u) {
                // Elide wasted first GraphicsContext::apply inside applyRenderMode (0x02adc100):
                // ctx[0x32] becomes 0xff, so applyMaterialState (0x02adc220) immediately overwrites
                // ctx+0x1e0 and invokes 0x029a6380 before any draw!
                m_st8(m, ctx_va + 0x02u, (uint8_t)(saved_b02 | 1u));
                c->x[0] = (uint64_t)ctx_va;
                t22_call_hle(c, hle_game_02adc100, 0x02adc100ull, 0x02ae3a98ull);
                m_st8(m, ctx_va + 0x02u, saved_b02);
            } else {
                c->x[0] = (uint64_t)ctx_va;
                t22_call_hle(c, hle_game_02adc100, 0x02adc100ull, 0x02ae3a98ull);
            }
        }

        if (item_f14 != m_ld8(m, ctx_va + 0x32u)) {
            c->x[0] = (uint64_t)ctx_va;
            c->x[1] = (uint64_t)(item + 0x14u);
            t22_call_hle(c, hle_game_02adc220, 0x02adc220ull, 0x02ae3ab0ull);
        }

        uint64_t model_u64 = m_ld64(m, item);
        uint32_t model     = (uint32_t)model_u64;

        if (use_occ_query != 0u) {
            if ((m_ld8(m, ctx_va + 0x36u) & 1u) != 0u) {
                uint32_t q_holder = m_ldp32(m, model + 0x08u);
                uint64_t q_obj    = m_ld64(m, q_holder + 0x20u);
                if (q_obj != m_ld64(m, ctx_va + 0x1b8u)) {
                    c->x[0] = (uint64_t)ctx_va;
                    c->x[1] = q_obj;
                    t22_call_hle(c, hle_game_02adbfb0, 0x02adbfb0ull, 0x02ae3ad0ull);
                }
            }
        }

        uint32_t draw_flag = 1u;
        if (track_first != 0u) {
            uint8_t b15 = m_ld8(m, item + 0x15u);
            if ((b15 & 0x80u) == 0u) {
                m_st8(m, item + 0x15u, (uint8_t)(b15 | 0x80u));
                draw_flag |= 4u;
            } else {
                draw_flag |= 8u;
            }
        }

        uint32_t shape_idx = ((uint32_t)m_ld8(m, item + 0x15u) >> 4) & 7u;
        uint32_t m_vtbl    = m_ldp32(m, model);
        uint64_t draw_fn   = m_ld64(m, m_vtbl + 0x68u);

        c->x[0] = model_u64;
        c->x[1] = (uint64_t)ctx_va;
        c->x[2] = (uint64_t)shape_idx;
        c->x[3] = (uint64_t)draw_flag;
        if (__builtin_expect(draw_fn == 0x02ae7b10ull, 1)) {
            t22_call_hle(c, hle_game_02ae7b10, 0x02ae7b10ull, 0x02ae3b48ull);
        } else if (draw_fn == 0x02adba50ull) {
            // FieldMap (0x01667700) / WorldField (0x01760550) may invoke t22_try_active_list_smp()
            // and split dl_all -> tail_dl mid-loop: close any active occ query first and reset
            // ctx_va cached render_mode/item_f14 if draw_ctx+0xc0 switched to a fresh tail DL!
            if (use_occ_query != 0u) {
                t22_close_model_draw_occ_query(c, ctx_va);
                c->x[0] = model_u64;
                c->x[1] = (uint64_t)ctx_va;
                c->x[2] = (uint64_t)shape_idx;
                c->x[3] = (uint64_t)draw_flag;
            }
            uint32_t dctx_chk = m_ldp32(m, ctx_va + 0x18u);
            uint32_t prev_cb  = (dctx_chk != 0u) ? m_ldp32(m, dctx_chk + 0xc0u) : 0u;
            t22_call_hle(c, hle_game_02adba50, 0x02adba50ull, 0x02ae3b48ull);
            if (dctx_chk != 0u && m_ldp32(m, dctx_chk + 0xc0u) != prev_cb) {
                m_st8(m, ctx_va + 0x33u, 0xffu);
                m_st8(m, ctx_va + 0x32u, 0xffu);
            }
        } else {
            t22_call(c, draw_fn, 0x02ae3b48ull);
        }

        if (mark_drawn != 0u) {
            uint8_t b14 = m_ld8(m, item + 0x14u);
            m_st8(m, item + 0x14u, (uint8_t)(b14 | 0x80u));
        }
        drawn++;
    }
    return drawn;
}

static __attribute__((noinline)) ACNH_HOT uint32_t t22_run_model_draw_helper_task(
    Cpu *c, T22RenderSmpPool *p, uint32_t sw_core,
    uint32_t draw_ctx_va, uint32_t dl_name_va, uint32_t step_name_va) {
    uint8_t *m = c->mem;
    T22ModelDrawSlice *sl = &p->md_slices[sw_core];
    sl->dl_va     = 0ull;
    sl->dirty_tex = 0ull;
    sl->ran       = 0u;

    memcpy(m + draw_ctx_va, p->draw_ctx_snap, T22_DRAW_CTX_SNAP_SIZE);
    memset(m + draw_ctx_va + T22_DRAW_CTX_SNAP_SIZE, 0,
           T22_DRAW_CTX_FULL_SIZE - T22_DRAW_CTX_SNAP_SIZE);
    t22_reset_draw_ctx_midpass_dl_state(m, draw_ctx_va);

    m_st64(m, dl_name_va   + 0x00u, p->ss_vtbl);
    m_st64(m, dl_name_va   + 0x08u, p->empty_cstr);
    m_st64(m, step_name_va + 0x00u, p->ss_vtbl);
    m_st64(m, step_name_va + 0x08u, 0x039bedb8ull); // "All"

    t22_pin_core_cmd_pos_slot(m, p->dl_pool_va, sw_core, p->coarse_slot_base);

    c->x[0] = (uint64_t)p->dl_pool_va;
    c->x[1] = (uint64_t)draw_ctx_va;
    c->x[2] = (uint64_t)dl_name_va;
    c->x[3] = (uint64_t)step_name_va;
    c->x[4] = (uint64_t)sl->sort_key;
    t22_call_hle(c, hle_game_02a29b80, 0x02a29b80ull, 0x02a283c8ull);
    uint32_t dl_idx = (uint32_t)c->x[0];
    if (__builtin_expect(dl_idx == 0xffffffffu, 0)) {
        return 0u;
    }

    uint64_t saved_sp = c->sp;
    uint32_t md_sp    = (uint32_t)((saved_sp - 0x2f0ull) & ~15ull);
    uint32_t ctx_va   = md_sp + 0x30u;
    c->sp = (uint64_t)md_sp;

    t22_setup_model_draw_ctx(c, ctx_va, draw_ctx_va, p->md_scene_va, sw_core,
                             p->md_w3, p->md_w4, p->md_w5, p->md_w6, p->md_w7, p->md_w8,
                             p->md_arg38, p->md_view_idx,
                             p->md_pass_f34, p->md_pass_f3c, p->md_pass_f40, p->md_pass_f44,
                             p->md_ring_obj);

    uint32_t drawn = t22_exec_model_draw_range(c, ctx_va, p->md_items_ptr,
                                               sl->item_lo, sl->item_hi,
                                               p->md_mask_val, p->md_submesh, p->md_k_idx);
    t22_close_model_draw_occ_query(c, ctx_va);
    c->sp = saved_sp;

    c->x[0] = (uint64_t)p->dl_pool_va;
    c->x[1] = (uint64_t)dl_idx;
    t22_call_hle(c, hle_game_02a29d10, 0x02a29d10ull, 0x02a285ccull);
    uint64_t dl = c->x[0];
    uint64_t finished_dl = 0ull;
    if (dl != 0ull) {
        m_st64(m, (uint32_t)dl + 0x30u, 0ull);
        if ((m_ld8(m, (uint32_t)dl + 0x258u) & 1u) != 0u) {
            finished_dl = dl;
        }
    }
    sl->dirty_tex = m_ld64(m, draw_ctx_va + 0x108u);
    sl->dl_va     = finished_dl;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    sl->ran       = 1u;
    return drawn;
}

// Wave Q5 (A2): Persistent per-core worker DL ModelScene::draw work-stealing loop — keeps ONE
// open flat depth-1 DL + ModelDrawContext across consecutive stolen chunks (`ci == open_nci`),
// supporting both pre-assigned initial 3-way chunks and dynamic tail stealing!
static __attribute__((noinline)) ACNH_HOT uint32_t t22_run_model_draw_chunks_persistent(
    Cpu *c, T22RenderSmpPool *p, uint32_t sw_core,
    uint32_t draw_ctx_va, uint32_t dl_name_va, uint32_t step_name_va,
    uint32_t *out_ran) {
    uint8_t *m          = c->mem;
    uint32_t n_chunks   = p->md_n_chunks;
    uint32_t slot_idx   = 0u;
    uint32_t total_draw = 0u;
    uint32_t ran_c      = 0u;
    uint32_t open_dl    = 0xffffffffu;
    uint32_t open_fci   = 0u;
    uint32_t open_nci   = 0xffffffffu;

    uint64_t saved_sp = c->sp;
    uint32_t md_sp    = (uint32_t)((saved_sp - 0x2f0ull) & ~15ull);
    uint32_t ctx_va   = md_sp + 0x30u;
    c->sp = (uint64_t)md_sp;

    m_st64(m, dl_name_va   + 0x00u, p->ss_vtbl);
    m_st64(m, dl_name_va   + 0x08u, p->empty_cstr);
    m_st64(m, step_name_va + 0x00u, p->ss_vtbl);
    m_st64(m, step_name_va + 0x08u, 0x039bedb8ull); // "All"

    uint32_t init_ci  = p->md_init_chunk[sw_core];
    int      use_init = (init_ci < n_chunks) ? 1 : 0;

    for (;;) {
        uint32_t ci;
        if (use_init) {
            ci = init_ci;
            use_init = 0;
        } else {
            if (ran_c > 0u &&
                ((sw_core == 1u && t22_gx2_busy() != 0u) ||
                 (sw_core == 2u && t22_audren_active() != 0u &&
                  (t22_gx2_busy() == 0u ||
                   n_chunks <= 1u || t22_host_load_rlx32(&p->md_next_chunk) >= n_chunks - 1u)))) {
                break; // Yield cleanly to GX2 (Core 0), or to Audren (Core 2) only when Core 0 is free or <=1 chunk left
            }
            ci = t22_host_fetch_add_rlx32(&p->md_next_chunk, 1u);
            if (ci >= n_chunks) {
                break;
            }
        }

        T22ModelDrawChunk *ch = &p->md_chunks[ci];
        ch->dl_va     = 0ull;
        ch->dirty_tex = 0ull;
        t22_host_store_rlx32(&ch->owner_cid, sw_core);
        t22_host_store_rlx32(&ch->ran, 0u);

        if (ch->item_hi <= ch->item_lo) {
            if (open_dl != 0xffffffffu && ci == open_nci) {
                t22_host_store_rlx32(&ch->ran, 2u);
                open_nci = ci + 1u;
            } else {
                t22_host_store_rel32(&ch->ran, 1u);
            }
            ran_c++;
            continue;
        }

        if (open_dl != 0xffffffffu && ci == open_nci) {
            if (ch->item_hi > ch->item_lo) {
                total_draw += t22_exec_model_draw_range(c, ctx_va, p->md_items_ptr,
                                                        ch->item_lo, ch->item_hi,
                                                        p->md_mask_val, p->md_submesh, p->md_k_idx);
            }
            t22_host_store_rlx32(&ch->ran, 2u); // 2 = embedded in open_fci's DL!
            open_nci = ci + 1u;
            ran_c++;
            continue;
        }

        if (open_dl != 0xffffffffu) {
            t22_close_model_draw_occ_query(c, ctx_va);
            c->x[0] = (uint64_t)p->dl_pool_va;
            c->x[1] = (uint64_t)open_dl;
            t22_call_hle(c, hle_game_02a29d10, 0x02a29d10ull, 0x02a285ccull);
            uint64_t dl = c->x[0];
            uint64_t fin_dl = 0ull;
            if (dl != 0ull) {
                m_st64(m, (uint32_t)dl + 0x30u, 0ull);
                if ((m_ld8(m, (uint32_t)dl + 0x258u) & 1u) != 0u) {
                    fin_dl = dl;
                }
            }
            T22ModelDrawChunk *fch = &p->md_chunks[open_fci];
            fch->dirty_tex = m_ld64(m, draw_ctx_va + 0x108u);
            fch->dl_va     = fin_dl;
            t22_host_store_rel32(&fch->ran, 1u);
            open_dl = 0xffffffffu;
        }

        memcpy(m + draw_ctx_va, p->draw_ctx_snap, T22_DRAW_CTX_SNAP_SIZE);
        memset(m + draw_ctx_va + T22_DRAW_CTX_SNAP_SIZE, 0,
               T22_DRAW_CTX_FULL_SIZE - T22_DRAW_CTX_SNAP_SIZE);
        t22_reset_draw_ctx_midpass_dl_state(m, draw_ctx_va);
        t22_pin_core_cmd_pos_slot(m, p->dl_pool_va, sw_core, p->coarse_slot_base + slot_idx++);

        c->x[0] = (uint64_t)p->dl_pool_va;
        c->x[1] = (uint64_t)draw_ctx_va;
        c->x[2] = (uint64_t)dl_name_va;
        c->x[3] = (uint64_t)step_name_va;
        c->x[4] = (uint64_t)ch->sort_key;
        t22_call_hle(c, hle_game_02a29b80, 0x02a29b80ull, 0x02a283c8ull);
        uint32_t dl_idx = (uint32_t)c->x[0];
        if (__builtin_expect(dl_idx == 0xffffffffu, 0)) {
            ran_c++;
            continue;
        }
        open_dl  = dl_idx;
        open_fci = ci;
        open_nci = ci + 1u;

        t22_setup_model_draw_ctx(c, ctx_va, draw_ctx_va, p->md_scene_va, sw_core,
                                 p->md_w3, p->md_w4, p->md_w5, p->md_w6, p->md_w7, p->md_w8,
                                 p->md_arg38, p->md_view_idx,
                                 p->md_pass_f34, p->md_pass_f3c, p->md_pass_f40, p->md_pass_f44,
                                 p->md_ring_obj);

        if (ch->item_hi > ch->item_lo) {
            total_draw += t22_exec_model_draw_range(c, ctx_va, p->md_items_ptr,
                                                    ch->item_lo, ch->item_hi,
                                                    p->md_mask_val, p->md_submesh, p->md_k_idx);
        }
        ran_c++;
    }

    if (open_dl != 0xffffffffu) {
        t22_close_model_draw_occ_query(c, ctx_va);
        c->x[0] = (uint64_t)p->dl_pool_va;
        c->x[1] = (uint64_t)open_dl;
        t22_call_hle(c, hle_game_02a29d10, 0x02a29d10ull, 0x02a285ccull);
        uint64_t dl = c->x[0];
        uint64_t fin_dl = 0ull;
        if (dl != 0ull) {
            m_st64(m, (uint32_t)dl + 0x30u, 0ull);
            if ((m_ld8(m, (uint32_t)dl + 0x258u) & 1u) != 0u) {
                fin_dl = dl;
            }
        }
        T22ModelDrawChunk *fch = &p->md_chunks[open_fci];
        fch->dirty_tex = m_ld64(m, draw_ctx_va + 0x108u);
        fch->dl_va     = fin_dl;
        t22_host_store_rel32(&fch->ran, 1u);
    }

    c->sp = saved_sp;
    p->helper_slots_used[sw_core] = slot_idx;
    *out_ran = ran_c;
    return total_draw;
}

// Wave M: Helper slice executor for active intrusive-list SMP (FieldMap::draw 0x0166d670 &
// WorldField::bindAndDraw 0x01760550). Opens a private per-core flat depth-1 DisplayList at
// fixed non-drifting pool origin, runs `al_exec_fn` on nodes[lo..hi), closes DL, and records
// dirty_tex (+0x108) for OR-merge on caller core.
static __attribute__((noinline)) ACNH_HOT uint32_t t22_run_active_list_helper_task(
    Cpu *c, T22RenderSmpPool *p, uint32_t sw_core,
    uint32_t draw_ctx_va, uint32_t dl_name_va, uint32_t step_name_va) {
    uint8_t *m = c->mem;
    T22ActiveListSlice *sl = &p->al_slices[sw_core];
    sl->dl_va     = 0ull;
    sl->dirty_tex = 0ull;
    sl->ran       = 0u;

    memcpy(m + draw_ctx_va, p->draw_ctx_snap, T22_DRAW_CTX_SNAP_SIZE);
    memset(m + draw_ctx_va + T22_DRAW_CTX_SNAP_SIZE, 0,
           T22_DRAW_CTX_FULL_SIZE - T22_DRAW_CTX_SNAP_SIZE);
    t22_reset_draw_ctx_midpass_dl_state(m, draw_ctx_va);

    m_st64(m, dl_name_va   + 0x00u, p->ss_vtbl);
    m_st64(m, dl_name_va   + 0x08u, p->empty_cstr);
    m_st64(m, step_name_va + 0x00u, p->ss_vtbl);
    m_st64(m, step_name_va + 0x08u, 0x039bedb8ull); // "All"

    t22_pin_core_cmd_pos_slot(m, p->dl_pool_va, sw_core, p->coarse_slot_base);

    c->x[0] = (uint64_t)p->dl_pool_va;
    c->x[1] = (uint64_t)draw_ctx_va;
    c->x[2] = (uint64_t)dl_name_va;
    c->x[3] = (uint64_t)step_name_va;
    c->x[4] = (uint64_t)sl->sort_key;
    t22_call_hle(c, hle_game_02a29b80, 0x02a29b80ull, 0x02a283c8ull);
    uint32_t dl_idx = (uint32_t)c->x[0];
    if (__builtin_expect(dl_idx == 0xffffffffu, 0)) {
        return 0u;
    }

    uint32_t exec_arg_va = draw_ctx_va;
    uint64_t saved_sp    = c->sp;
    if (p->al_indirect_mode != 0u) {
        // Reserve 0xC0 bytes on helper's private guest stack for private DrawArg + ModelDrawContext
        // so indirect callers (e.g. WorldField::bindAndDraw 0x01760550) resolve helper's private DrawContext.
        uint32_t sp32     = (uint32_t)(saved_sp - 0xc0ull);
        uint32_t priv_arg = sp32;
        uint32_t priv_p9  = sp32 + 0x40u;
        memcpy(m + priv_arg, p->al_arg_snap, sizeof(p->al_arg_snap));
        memcpy(m + priv_p9,  p->al_p9_snap,  sizeof(p->al_p9_snap));
        m_st64(m, priv_p9  + 0x18u, (uint64_t)draw_ctx_va);
        m_st64(m, priv_arg + 0x00u, (uint64_t)priv_p9);
        c->sp       = (uint64_t)sp32;
        exec_arg_va = priv_arg;
    }

    uint32_t count = 0u;
    if (p->al_exec_fn != NULL && sl->hi > sl->lo) {
        p->al_exec_fn(c, p->al_self_va, exec_arg_va, p->al_nodes, sl->lo, sl->hi, p->al_pass_idx);
        count = sl->hi - sl->lo;
    }
    c->sp = saved_sp;

    c->x[0] = (uint64_t)p->dl_pool_va;
    c->x[1] = (uint64_t)dl_idx;
    t22_call_hle(c, hle_game_02a29d10, 0x02a29d10ull, 0x02a285ccull);
    uint64_t dl = c->x[0];
    uint64_t finished_dl = 0ull;
    if (dl != 0ull) {
        m_st64(m, (uint32_t)dl + 0x30u, 0ull);
        if ((m_ld8(m, (uint32_t)dl + 0x258u) & 1u) != 0u) {
            finished_dl = dl;
        }
    }
    sl->dirty_tex = m_ld64(m, draw_ctx_va + 0x108u);
    sl->dl_va     = finished_dl;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    sl->ran       = 1u;
    return count;
}

// Wave Q5 (A2): Persistent per-core worker DL ActiveList work-stealing loop — keeps ONE open flat
// depth-1 DL across consecutive stolen chunks (`ci == open_nci`), supporting pre-assigned 3-way
// initial chunks and dynamic tail stealing!
static __attribute__((noinline)) ACNH_HOT uint32_t t22_run_active_list_chunks_persistent(
    Cpu *c, T22RenderSmpPool *p, uint32_t sw_core,
    uint32_t draw_ctx_va, uint32_t dl_name_va, uint32_t step_name_va,
    uint32_t *out_ran) {
    uint8_t *m        = c->mem;
    uint32_t n_chunks = p->al_n_chunks;
    uint32_t slot_idx = 0u;
    uint32_t total_n  = 0u;
    uint32_t ran_c    = 0u;
    uint32_t open_dl  = 0xffffffffu;
    uint32_t open_fci = 0u;
    uint32_t open_nci = 0xffffffffu;

    uint32_t exec_arg_va = draw_ctx_va;
    uint64_t saved_sp    = c->sp;
    if (p->al_indirect_mode != 0u) {
        uint32_t sp32     = (uint32_t)(saved_sp - 0xc0ull);
        uint32_t priv_arg = sp32;
        uint32_t priv_p9  = sp32 + 0x40u;
        memcpy(m + priv_arg, p->al_arg_snap, sizeof(p->al_arg_snap));
        memcpy(m + priv_p9,  p->al_p9_snap,  sizeof(p->al_p9_snap));
        m_st64(m, priv_p9  + 0x18u, (uint64_t)draw_ctx_va);
        m_st64(m, priv_arg + 0x00u, (uint64_t)priv_p9);
        c->sp       = (uint64_t)sp32;
        exec_arg_va = priv_arg;
    }

    m_st64(m, dl_name_va   + 0x00u, p->ss_vtbl);
    m_st64(m, dl_name_va   + 0x08u, p->empty_cstr);
    m_st64(m, step_name_va + 0x00u, p->ss_vtbl);
    m_st64(m, step_name_va + 0x08u, 0x039bedb8ull); // "All"

    uint32_t init_ci  = p->al_init_chunk[sw_core];
    int      use_init = (init_ci < n_chunks) ? 1 : 0;

    for (;;) {
        uint32_t ci;
        if (use_init) {
            ci = init_ci;
            use_init = 0;
        } else {
            if (ran_c > 0u &&
                ((sw_core == 1u && t22_gx2_busy() != 0u) ||
                 (sw_core == 2u && t22_audren_active() != 0u &&
                  (t22_gx2_busy() == 0u ||
                   n_chunks <= 1u || t22_host_load_rlx32(&p->al_next_chunk) >= n_chunks - 1u)))) {
                break; // Yield cleanly to GX2 (Core 0), or to Audren (Core 2) only when Core 0 is free or <=1 chunk left
            }
            ci = t22_host_fetch_add_rlx32(&p->al_next_chunk, 1u);
            if (ci >= n_chunks) {
                break;
            }
        }

        T22ActiveListChunk *ch = &p->al_chunks[ci];
        ch->dl_va     = 0ull;
        ch->dirty_tex = 0ull;
        t22_host_store_rlx32(&ch->owner_cid, sw_core);
        t22_host_store_rlx32(&ch->ran, 0u);

        if (ch->hi <= ch->lo) {
            if (open_dl != 0xffffffffu && ci == open_nci) {
                t22_host_store_rlx32(&ch->ran, 2u);
                open_nci = ci + 1u;
            } else {
                t22_host_store_rel32(&ch->ran, 1u);
            }
            ran_c++;
            continue;
        }

        if (open_dl != 0xffffffffu && ci == open_nci) {
            if (p->al_exec_fn != NULL && ch->hi > ch->lo) {
                p->al_exec_fn(c, p->al_self_va, exec_arg_va, p->al_nodes,
                              ch->lo, ch->hi, p->al_pass_idx);
                total_n += ch->hi - ch->lo;
            }
            t22_host_store_rlx32(&ch->ran, 2u); // 2 = embedded in open_fci's DL!
            open_nci = ci + 1u;
            ran_c++;
            continue;
        }

        if (open_dl != 0xffffffffu) {
            c->x[0] = (uint64_t)p->dl_pool_va;
            c->x[1] = (uint64_t)open_dl;
            t22_call_hle(c, hle_game_02a29d10, 0x02a29d10ull, 0x02a285ccull);
            uint64_t dl = c->x[0];
            uint64_t fin_dl = 0ull;
            if (dl != 0ull) {
                m_st64(m, (uint32_t)dl + 0x30u, 0ull);
                if ((m_ld8(m, (uint32_t)dl + 0x258u) & 1u) != 0u) {
                    fin_dl = dl;
                }
            }
            T22ActiveListChunk *fch = &p->al_chunks[open_fci];
            fch->dirty_tex = m_ld64(m, draw_ctx_va + 0x108u);
            fch->dl_va     = fin_dl;
            t22_host_store_rel32(&fch->ran, 1u);
            open_dl = 0xffffffffu;
        }

        memcpy(m + draw_ctx_va, p->draw_ctx_snap, T22_DRAW_CTX_SNAP_SIZE);
        memset(m + draw_ctx_va + T22_DRAW_CTX_SNAP_SIZE, 0,
               T22_DRAW_CTX_FULL_SIZE - T22_DRAW_CTX_SNAP_SIZE);
        t22_reset_draw_ctx_midpass_dl_state(m, draw_ctx_va);
        t22_pin_core_cmd_pos_slot(m, p->dl_pool_va, sw_core, p->coarse_slot_base + slot_idx++);

        c->x[0] = (uint64_t)p->dl_pool_va;
        c->x[1] = (uint64_t)draw_ctx_va;
        c->x[2] = (uint64_t)dl_name_va;
        c->x[3] = (uint64_t)step_name_va;
        c->x[4] = (uint64_t)ch->sort_key;
        t22_call_hle(c, hle_game_02a29b80, 0x02a29b80ull, 0x02a283c8ull);
        uint32_t dl_idx = (uint32_t)c->x[0];
        if (__builtin_expect(dl_idx == 0xffffffffu, 0)) {
            ran_c++;
            continue;
        }
        open_dl  = dl_idx;
        open_fci = ci;
        open_nci = ci + 1u;

        if (p->al_exec_fn != NULL && ch->hi > ch->lo) {
            p->al_exec_fn(c, p->al_self_va, exec_arg_va, p->al_nodes,
                          ch->lo, ch->hi, p->al_pass_idx);
            total_n += ch->hi - ch->lo;
        }
        ran_c++;
    }

    if (open_dl != 0xffffffffu) {
        c->x[0] = (uint64_t)p->dl_pool_va;
        c->x[1] = (uint64_t)open_dl;
        t22_call_hle(c, hle_game_02a29d10, 0x02a29d10ull, 0x02a285ccull);
        uint64_t dl = c->x[0];
        uint64_t fin_dl = 0ull;
        if (dl != 0ull) {
            m_st64(m, (uint32_t)dl + 0x30u, 0ull);
            if ((m_ld8(m, (uint32_t)dl + 0x258u) & 1u) != 0u) {
                fin_dl = dl;
            }
        }
        T22ActiveListChunk *fch = &p->al_chunks[open_fci];
        fch->dirty_tex = m_ld64(m, draw_ctx_va + 0x108u);
        fch->dl_va     = fin_dl;
        t22_host_store_rel32(&fch->ran, 1u);
    }

    c->sp = saved_sp;
    p->helper_slots_used[sw_core] = slot_idx;
    *out_ran = ran_c;
    return total_n;
}

static ACNH_HOT void t22_helper_sync_tls_ex(T22HelperSlot *h, uint8_t *m,
                                   uint32_t caller_tp_va, uint32_t sead_core_slot) {
    uint32_t tpidrro_va = h->guest_tls_va;
    uint32_t tp_va      = tpidrro_va + 0x200u;

    // Copy caller's TLS slots [0..31] so sead/agl read-only TLS pointers are valid,
    // then pin this helper's sead core ID slot to (h->sw_core + 1), unique sead::Thread*
    // clone (+0x600), unique sead::Random clone (+0x800), and unique mutex tag.
    if (caller_tp_va != 0u) {
        memcpy(m + tp_va + 0x80u, m + caller_tp_va + 0x80u, 32u * 8u);
        uint64_t hi = (g_guest_arena_size != 0u) ? (GUEST_LO + (uint64_t)g_guest_arena_size) : 0x40000000ull;
        uint32_t tm_got = m_ldp32(m, 0x042d1f90u);
        if ((uint64_t)tm_got >= GUEST_LO && (uint64_t)tm_got + 8ull <= hi) {
            uint64_t tm_va = m_ld64(m, tm_got);
            if (tm_va >= GUEST_LO && tm_va + 0x70ull <= hi) {
                uint32_t tm_slot = m_ld32(m, (uint32_t)tm_va + 0x68u);
                if (tm_slot < 32u) {
                    uint64_t caller_sthr = m_ld64(m, caller_tp_va + 0x80u + (tm_slot << 3));
                    uint32_t sthr_va     = tpidrro_va + 0x600u;
                    if (caller_sthr >= GUEST_LO && caller_sthr + 0x108ull <= hi) {
                        memcpy(m + sthr_va, m + (uint32_t)caller_sthr, 0x108u);
                    } else {
                        memset(m + sthr_va, 0, 0x108u);
                    }
                    m_st32(m, sthr_va + 0x80u, T22_HELPER_GUEST_STACK);
                    m_st64(m, sthr_va + 0x98u, (uint64_t)sthr_va);
                    m_st64(m, sthr_va + 0xc8u, h->kt.base.id);
                    m_st64(m, sthr_va + 0xe8u, (uint64_t)tp_va);
                    m_st64(m, sthr_va + 0xf0u, (uint64_t)h->guest_stack_base);
                    m_st64(m, tp_va + 0x80u + (tm_slot << 3), (uint64_t)sthr_va);
                }
            }
        }
        uint32_t rng_got = m_ldp32(m, 0x042d2b68u);
        if ((uint64_t)rng_got >= GUEST_LO && (uint64_t)rng_got + 4ull <= hi) {
            uint32_t rng_slot = m_ld32(m, rng_got);
            if (rng_slot < 32u) {
                uint64_t caller_rng = m_ld64(m, caller_tp_va + 0x80u + (rng_slot << 3));
                if (caller_rng >= GUEST_LO && caller_rng + 0x10ull <= hi) {
                    uint32_t rng_va = tpidrro_va + 0x800u;
                    if (m_ld32(m, rng_va) == 0u && m_ld32(m, rng_va + 4u) == 0u) {
                        memcpy(m + rng_va, m + (uint32_t)caller_rng, 0x10u);
                        m_st32(m, rng_va, m_ld32(m, rng_va) ^ (0x517cc1b7u * (h->helper_idx + 1u)));
                    }
                    m_st64(m, tp_va + 0x80u + (rng_slot << 3), (uint64_t)rng_va);
                }
            }
        }
    }
    m_st64(m, tpidrro_va + 0x1f8u, (uint64_t)tp_va);
    m_st64(m, tp_va + 0x50u, (uint64_t)h->guest_stack_base);
    m_st64(m, tp_va + 0x58u, (uint64_t)T22_HELPER_GUEST_STACK);
    m_st64(m, tp_va + 0x60u, (uint64_t)h->guest_stack_base);
    m_st64(m, tp_va + 0x68u, (uint64_t)T22_HELPER_GUEST_STACK);
    m_st64(m, tp_va + 0x70u, 0ull); // fiber == NULL (nn::os::GetCurrentStackInfo 0x050d35a0)
    m_st32(m, tp_va + 0x1b0u, h->kt.base.handle);
    if (sead_core_slot < 32u) {
        m_st64(m, tp_va + 0x80u + (sead_core_slot << 3), (uint64_t)(h->sw_core + 1u));
    }

    h->kt.base.nn_ttype_ga = (uint64_t)tp_va;
    h->kt.base.nn_ttype_le = ACNH_HOST_BE ? __builtin_bswap32(tp_va) : tp_va;
    h->kt.base.nn_tag_le   = ACNH_HOST_BE ? __builtin_bswap32(h->kt.base.handle) : h->kt.base.handle;
}

static void t22_helper_sync_tls(T22HelperSlot *h, const T22RenderSmpPool *p) {
    t22_helper_sync_tls_ex(h, p->mem, p->caller_tp_va, p->sead_core_slot);
}

// Wave Q9 (Cut Q9-1B) + Wave W (Eng W6): Dedicated coarse DepthShadow (0x02aa1200) recorder
// running on Core 2 (worker_cid=2) or GX2-idle Core 0 fallback (worker_cid=1).
// Runs completely disjoint from fanout_lock waves (reads ONLY p->shd_*!) into its own
// fixed-slot flat depth-1 DisplayList at sort_key = p->shd_sort_key (strictly BEFORE Core 1's
// ShadowMask/Deferred Lighting/Opaque tail DL at shd_sort_key + 1!).
static ACNH_HOT void t22_run_depth_shadow_c2_task(Cpu *c, T22RenderSmpPool *p,
                                                  uint32_t worker_cid,
                                                  uint32_t draw_ctx_va,
                                                  uint32_t dl_name_va, uint32_t step_name_va) {
    uint8_t *m = c->mem;
    t22_pin_core_cmd_pos_slot(m, p->shd_dl_pool_va, worker_cid, p->shd_slot_idx);
    memcpy(m + draw_ctx_va, p->shd_dctx_snap, T22_DRAW_CTX_SNAP_SIZE);
    memset(m + draw_ctx_va + T22_DRAW_CTX_SNAP_SIZE, 0,
           T22_DRAW_CTX_FULL_SIZE - T22_DRAW_CTX_SNAP_SIZE);
    t22_reset_draw_ctx_dl_state(m, draw_ctx_va);

    m_st64(m, dl_name_va   + 0x00u, p->shd_ss_vtbl);
    m_st64(m, dl_name_va   + 0x08u, p->shd_empty_cstr);
    m_st64(m, step_name_va + 0x00u, p->shd_ss_vtbl);
    m_st64(m, step_name_va + 0x08u, 0x039bedb8ull); // "All"

    c->x[0] = (uint64_t)p->shd_dl_pool_va;
    c->x[1] = (uint64_t)draw_ctx_va;
    c->x[2] = (uint64_t)dl_name_va;
    c->x[3] = (uint64_t)step_name_va;
    c->x[4] = (uint64_t)p->shd_sort_key;
    t22_call_hle(c, hle_game_02a29b80, 0x02a29b80ull, 0x02a283c8ull);
    uint32_t dl_idx = (uint32_t)c->x[0];
    if (__builtin_expect(dl_idx == 0xffffffffu, 0)) {
        p->shd_dl_va     = 0ull;
        p->shd_dirty_tex = 0ull;
        t22_host_store_rel32(&p->shd_ran, 0u);
        return;
    }

    // Wave W.2: Call native C hle_game_02aa1200 directly with exact ret_lr = 0x02b264e8ull,
    // completely bypassing non-thread-safe acnh_perf_gate_depth_shadow on helper Core 2/0!
    // (Core 1 already validated & updated perf bookkeeping via acnh_perf_shadow_async_prepare.)
    c->x[0] = p->shd_ds_obj;
    c->x[1] = (uint64_t)draw_ctx_va;
    {
        uint32_t _shd_t0 = ACNH_C1_TB32();
        t22_call_hle(c, hle_game_02aa1200, 0x02aa1200ull, 0x02b264e8ull);
        if (worker_cid == 2u) {
            ACNH_C2_ADD(shd, _shd_t0);
        } else if (worker_cid == 1u) {
            ACNH_C0_ADD(rnd, _shd_t0);
        }
    }

    uint64_t dirty_tex   = m_ld64(m, draw_ctx_va + 0x108u);
    uint64_t finished_dl = 0ull;
    c->x[0] = (uint64_t)p->shd_dl_pool_va;
    c->x[1] = (uint64_t)dl_idx;
    t22_call_hle(c, hle_game_02a29d10, 0x02a29d10ull, 0x02a285ccull);
    uint64_t dl = c->x[0];
    if (dl != 0ull) {
        m_st64(m, (uint32_t)dl + 0x30u, 0ull);
        if ((m_ld8(m, (uint32_t)dl + 0x258u) & 1u) != 0u) {
            finished_dl = dl;
        }
    }
    p->shd_dl_va     = finished_dl;
    p->shd_dirty_tex = dirty_tex;
    t22_host_store_rel32(&p->shd_ran, 1u);
}

static inline void t22_helper_signal_done(T22HelperSlot *h, uint32_t seen_gen) {
    (void)t22_host_xchg32(&h->done_gen, seen_gen);
    if (__builtin_expect(t22_host_load_acq32(&h->waiter_sleeping) != 0u, 0)) {
        wiiu_mutex_lock(h->mtx);
        if (h->done_cv != NULL) {
            wiiu_cond_broadcast(h->done_cv);
        }
        wiiu_mutex_unlock(h->mtx);
    }
}

// Strict Dekker helper wakeup (shared out-of-line hot helper: seq_cst xchg work_gen ->
// acquire sleeping -> mutex+cond broadcast if asleep). Safe on Cemu 2.6 NOP-hwsync!
static __attribute__((noinline)) ACNH_HOT void t22_wake_helper(T22HelperSlot *h, uint32_t wg) {
    (void)t22_host_xchg32(&h->work_gen, wg);
    if (__builtin_expect(t22_host_load_acq32(&h->sleeping) != 0u, 0)) {
        wiiu_mutex_lock(h->mtx);
        wiiu_cond_broadcast(h->cv);
        wiiu_mutex_unlock(h->mtx);
    }
}

static __attribute__((noinline)) ACNH_HOT void t22_helper_thread_loop(T22HelperSlot *h, T22RenderSmpPool *p) {
    uint32_t seen_gen = 0u;

    for (;;) {
        // 1. Wave Q5/Q6: Persistent layer-barrier zero-sleep spin before sleeping on WiiuCond:
        //    - While a multi-wave layer (Layer3D Large #0) holds in_layer_fanout != 0, Core 0 and
        //      Core 2 stay warm in a timebase-bounded ~1.4 ms spin (87019 ticks @ 62.156 MHz) so
        //      consecutive coarse / ModelDraw / ActiveList waves pay ZERO cold OS mutex+cond sleeps!
        //    - Core 0 bails INSTANTLY to sleep on t22_gx2_busy() != 0 (and wakes immediately into
        //      warm-spin on t22_notify_gx2_idle()); Core 2 bails INSTANTLY on t22_audren_active() != 0;
        //      ALL cores bail INSTANTLY when in_layer_fanout drops to 0!
        uint32_t raw_core = h->wiiu_core;
        uint32_t seen_gx2_gen    = (raw_core == (uint32_t)WIIU_CORE_AUX)
                                 ? t22_host_load_rlx32(&p->gx2_idle_gen) : 0u;
        uint32_t seen_audren_gen = (raw_core == (uint32_t)WIIU_CORE_IO)
                                 ? t22_host_load_rlx32(&p->audren_idle_gen) : 0u;
        uint32_t woke = 0u;
        int spin_blocked =
            (raw_core == (uint32_t)WIIU_CORE_AUX && t22_gx2_busy() != 0u) ||
            (raw_core == (uint32_t)WIIU_CORE_IO  && t22_audren_active() != 0u);
        if (t22_host_load_acq32(&h->work_gen) != seen_gen ||
            t22_host_load_rlx32(&p->shutdown_flag) != 0u ||
            t22_rt_unwinding()) {
            woke = 1u;
        } else if (!spin_blocked &&
                   t22_host_load_rlx32(&p->in_layer_fanout) != 0u &&
                   t22_host_load_rlx32(&p->tail_unlocked) == 0u) {
            // Wave Q9 + Wave T A3: Keep Core 0 warm-spin ~100 us (6216 ticks) on Cemu/host, and extend to
            // ~350 us (21755 ticks) on Real Wii U Espresso (instant <1 us bail on t22_gx2_busy() != 0!).
            const uint32_t c0_spin_ticks = rt_is_real_wiiu() ? 21755u : 6216u;
            const uint32_t spin_ticks    = (raw_core == (uint32_t)WIIU_CORE_AUX) ? c0_spin_ticks : 37294u;
            uint32_t t0 = wiiu_tb32();
            uint32_t outer_iters = 0u;
            for (;;) {
                for (uint32_t sp = 0u; sp < 64u; sp++) {
                    if (__atomic_load_n(&h->work_gen, __ATOMIC_RELAXED) != seen_gen ||
                        __atomic_load_n(&p->shutdown_flag, __ATOMIC_RELAXED) != 0u ||
                        t22_rt_unwinding()) {
                        woke = 1u;
                        break;
                    }
                    __asm__ __volatile__("" ::: "memory");
                }
                if (woke != 0u) {
                    (void)t22_host_load_acq32(&h->work_gen);
                    break;
                }
                if ((raw_core == (uint32_t)WIIU_CORE_AUX && t22_gx2_busy() != 0u) ||
                    (raw_core == (uint32_t)WIIU_CORE_IO  && t22_audren_active() != 0u) ||
                    __atomic_load_n(&p->in_layer_fanout, __ATOMIC_RELAXED) == 0u ||
                    __atomic_load_n(&p->tail_unlocked, __ATOMIC_RELAXED) != 0u ||
                    (uint32_t)(wiiu_tb32() - t0) >= spin_ticks) {
                    break;
                }
#ifndef __WIIU__
                if ((++outer_iters & 15u) == 0u) {
                    wiiu_thread_yield();
                }
#else
                (void)outer_iters;
#endif
            }
        }

        if (woke == 0u) {
            wiiu_mutex_lock(h->mtx);
            (void)t22_host_xchg32(&h->sleeping, 1u);
            while (t22_host_load_acq32(&h->work_gen) == seen_gen &&
                   t22_host_load_acq32(&p->shutdown_flag) == 0u &&
                   !t22_rt_unwinding()) {
                if (raw_core == (uint32_t)WIIU_CORE_AUX &&
                    t22_host_load_rlx32(&p->gx2_idle_gen) != seen_gx2_gen &&
                    t22_gx2_busy() == 0u &&
                    t22_host_load_rlx32(&p->in_layer_fanout) != 0u &&
                    t22_host_load_rlx32(&p->tail_unlocked) == 0u) {
                    break;
                }
                if (raw_core == (uint32_t)WIIU_CORE_IO &&
                    t22_host_load_rlx32(&p->audren_idle_gen) != seen_audren_gen &&
                    t22_audren_active() == 0u &&
                    t22_host_load_rlx32(&p->in_layer_fanout) != 0u &&
                    t22_host_load_rlx32(&p->tail_unlocked) == 0u) {
                    break;
                }
                wiiu_cond_wait(h->cv, h->mtx);
            }
            t22_host_store_rel32(&h->sleeping, 0u);
            wiiu_mutex_unlock(h->mtx);
        }

        if (t22_host_load_acq32(&p->shutdown_flag) != 0u || t22_rt_unwinding()) {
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
        c->fpsr      = 0ull;
        c->excl_addr = ~0ull;
        c->tpidrro   = (uint64_t)h->guest_tls_va;
        c->thread    = &h->kt.base;

        uint32_t sp_frame     = (h->guest_stack_top - T22_HELPER_FRAME_SIZE) & ~15u;
        uint32_t draw_ctx_va  = sp_frame + 0x000u;
        uint32_t rinfo_va     = sp_frame + 0x1b0u;
        uint32_t dl_name_va   = sp_frame + 0x210u;
        uint32_t step_name_va = sp_frame + 0x220u;
        c->sp = (uint64_t)sp_frame;

        // Wave Q9 (Cut Q9-1B) + Wave W: Check dedicated coarse DepthShadow channel FIRST so it never
        // reads p->mem/p->fpcr/p->job_mode (100% TSan-disjoint from concurrent fanout waves!).
        if (__builtin_expect(t22_host_load_acq32(&h->pending_shd) != 0u, 0)) {
            t22_host_store_rel32(&h->pending_shd, 0u);
            c->mem  = p->shd_mem;
            c->fpcr = p->shd_fpcr;
            t22_helper_sync_tls_ex(h, p->shd_mem, p->shd_caller_tp_va, p->shd_sead_core_slot);
            t22_run_depth_shadow_c2_task(c, p, h->sw_core, draw_ctx_va, dl_name_va, step_name_va);
            t22_host_fetch_add_rlx32(&p->stat_helper_steps, 1u);
            t22_host_fetch_add_rlx32(&p->stat_helper_work[h->helper_idx], 1u);
            t22_helper_signal_done(h, seen_gen);
            continue;
        }

        uint32_t _rt0 = ACNH_C1_TB32();
        c->mem  = p->mem;
        c->fpcr = p->fpcr;
        t22_helper_sync_tls(h, p);

        uint32_t n_tasks     = p->n_tasks;
        uint32_t mode        = p->job_mode;
        uint32_t ran         = 0u;
        uint32_t ran_methods = 0u;
        if (mode == T22_JOB_MODEL_DRAW_SLICE) {
            uint32_t drawn = t22_run_model_draw_helper_task(c, p, h->sw_core,
                                                            draw_ctx_va, dl_name_va, step_name_va);
            if (drawn != 0u) {
                t22_host_fetch_add_rlx32(&p->stat_md_helper_items, drawn);
            }
            ran_methods = drawn;
            ran = 1u;
        } else if (mode == T22_JOB_MODEL_DRAW_CHUNKS) {
            uint32_t drawn = t22_run_model_draw_chunks_persistent(c, p, h->sw_core,
                                                                  draw_ctx_va, dl_name_va,
                                                                  step_name_va, &ran);
            if (drawn != 0u) {
                t22_host_fetch_add_rlx32(&p->stat_md_helper_items, drawn);
            }
            ran_methods = drawn;
        } else if (mode == T22_JOB_ACTIVE_LIST_SLICE) {
            uint32_t drawn = t22_run_active_list_helper_task(c, p, h->sw_core,
                                                             draw_ctx_va, dl_name_va, step_name_va);
            if (drawn != 0u) {
                t22_host_fetch_add_rlx32(&p->stat_md_helper_items, drawn);
            }
            ran_methods = drawn;
            ran = 1u;
        } else if (mode == T22_JOB_ACTIVE_LIST_CHUNKS) {
            uint32_t drawn = t22_run_active_list_chunks_persistent(c, p, h->sw_core,
                                                                   draw_ctx_va, dl_name_va,
                                                                   step_name_va, &ran);
            if (drawn != 0u) {
                t22_host_fetch_add_rlx32(&p->stat_md_helper_items, drawn);
            }
            ran_methods = drawn;
        } else if (mode == T22_JOB_STAGE0_C2) {
            if (p->s0_fn != NULL) {
                p->s0_fn(c, p->s0_arg);
            }
            __atomic_thread_fence(__ATOMIC_RELEASE);
            p->s0_ran = 1u;
            ran = 1u;
        } else if (mode == T22_JOB_COARSE_STEPS || mode == T22_JOB_COARSE_DMS ||
            mode == T22_JOB_COARSE_MULTI_DMS) {
            ran_methods = t22_run_coarse_helper_task(c, p, h->sw_core,
                                                     draw_ctx_va, rinfo_va,
                                                     dl_name_va, step_name_va);
            ran = 1u;
        } else if (mode == T22_JOB_COARSE_CHUNK_STEPS || mode == T22_JOB_COARSE_CHUNK_DMS ||
                   mode == T22_JOB_COARSE_CHUNK_MULTI_DMS) {
            ran_methods = t22_run_coarse_chunks_persistent(c, p, h->sw_core,
                                                           draw_ctx_va, rinfo_va,
                                                           dl_name_va, step_name_va, &ran);
        } else {
            for (;;) {
                uint32_t idx = t22_host_fetch_add_rlx32(&p->next_task, 1u);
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
            if (h->sw_core == 1u) {
                ACNH_C0_ADD(rnd, _rt0);
            } else if (h->sw_core == 2u) {
                ACNH_C2_ADD(rnd, _rt0);
            }
            t22_host_fetch_add_rlx32(&p->stat_helper_steps, ran);
            t22_host_fetch_add_rlx32(&p->stat_helper_work[h->helper_idx], ran);
            if (ran_methods != 0u) {
                t22_host_fetch_add_rlx32(&p->stat_helper_methods, ran_methods);
            }
        }

        // Signal completion (release fence ensures all guest memory & task->dl_va writes visible)
        t22_helper_signal_done(h, seen_gen);
    }
}

static void t22_helper_thread_main(void *arg) {
    T22HelperSlot *h = (T22HelperSlot *)arg;
    T22RenderSmpPool *p = &s_t22_pool;

#ifdef __WIIU__
    OSSetThreadSpecific(OS_THREAD_SPECIFIC_0, (void *)&h->kt.base);
#else
    kernel_bind_external_thread((void *)&h->kt.base);
#endif
    t22_host_store_rel32(&h->started, 1u);

    if (setjmp(h->kt.base.unwind) == 0) {
        h->kt.base.started = true;
        t22_helper_thread_loop(h, p);
    }

    h->kt.base.started = false;
#ifdef __WIIU__
    OSSetThreadSpecific(OS_THREAD_SPECIFIC_0, NULL);
#else
    kernel_bind_external_thread(NULL);
#endif
    (void)t22_host_xchg32(&h->exited, 1u);
    if (t22_host_load_acq32(&h->waiter_sleeping) != 0u && h->mtx != NULL && h->done_cv != NULL) {
        wiiu_mutex_lock(h->mtx);
        wiiu_cond_broadcast(h->done_cv);
        wiiu_mutex_unlock(h->mtx);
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
        h->guest_stack_base = (uint32_t)stk_va;
        h->guest_stack_top  = ((uint32_t)stk_va + T22_HELPER_GUEST_STACK) & ~15u;
        h->guest_tls_va     = (uint32_t)tls_va;
        h->work_gen        = 0u;
        h->done_gen        = 0u;
        h->sleeping        = 0u;
        h->waiter_sleeping = 0u;
        h->started         = 0u;
        h->exited          = 0u;
        h->in_flight       = 0u;
        h->in_flight_gen   = 0u;
        h->mtx             = wiiu_mutex_create();
        h->cv              = wiiu_cond_create();
        h->done_cv         = wiiu_cond_create();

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

        // Deadlock-free & preemption-safe priority ladder:
        //   - AcnhRndSmp1 (Core 1, i==0): prio 15 (strictly BELOW AcnhMain=14 so it can NEVER
        //     preempt AcnhMain; sw_core==0 is skipped by all helper claimers on Wii U!)
        //   - AcnhRndSmp0 (Core 0, i==1): prio 15 (above SeadWorker=16/AppJobMgr=18, below GX2=10)
        //   - AcnhRndSmp2 (Core 2, i==2): prio 14 (beats prio-16/18 IO/worker threads, cleanly
        //     preempted by Audren=8, Audout=9, aal=12, Doubutsugo=13).
        // 64 KiB host stack on Wii U (compact MEM2 footprint), 2 MiB on POSIX host tests.
#ifdef __WIIU__
        size_t host_stack_sz = 64u * 1024u;
#else
        size_t host_stack_sz = 2u * 1024u * 1024u;
#endif
        static const int k_wiiu_prios[T22_HELPER_COUNT] = { 15, 15, 14 };
        h->host = wiiu_thread_create(k_names[i], t22_helper_thread_main, h,
                                     host_stack_sz, k_wiiu_prios[i], k_wiiu_cores[i]);
        if (h->host == NULL) {
            t22_host_store_rel32(&s_t22_pool.init_state, 3u);
            return 0;
        }
    }

    t22_host_store_rel32(&s_t22_pool.init_state, 2u);
    return 1;
}

void game_hot_hle_t22_render_smp_signal_stop(void) {
    t22_host_store_rel32(&s_t22_pool.in_layer_fanout, 0u);
    t22_host_store_rel32(&s_t22_pool.shutdown_flag, 1u);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (t22_host_load_acq32(&s_t22_pool.init_state) != 2u) {
        return;
    }
    for (uint32_t i = 0u; i < T22_HELPER_COUNT; i++) {
        T22HelperSlot *h = &s_t22_pool.helpers[i];
        if (h->mtx != NULL) {
            bool lk = wiiu_mutex_trylock(h->mtx);
            if (h->cv != NULL) wiiu_cond_broadcast(h->cv);
            if (h->done_cv != NULL) wiiu_cond_broadcast(h->done_cv);
            if (lk) wiiu_mutex_unlock(h->mtx);
        }
    }
}

void game_hot_hle_t22_render_smp_shutdown_bounded(uint64_t timeout_ns) {
    game_hot_hle_t22_render_smp_signal_stop();
    if (t22_host_load_acq32(&s_t22_pool.init_state) != 2u) {
        return;
    }
    uint64_t deadline = wiiu_time_ns() + timeout_ns;
    for (;;) {
        int remaining = 0;
        for (uint32_t i = 0u; i < T22_HELPER_COUNT; i++) {
            T22HelperSlot *h = &s_t22_pool.helpers[i];
            if (h->host == NULL) continue;
            if (__atomic_load_n(&h->exited, __ATOMIC_ACQUIRE) != 0u) {
                WiiuThread *th = h->host;
                h->host = NULL;
                wiiu_thread_join(th);
            } else {
                remaining++;
            }
        }
        if (remaining == 0) break;
        uint64_t now = wiiu_time_ns();
        if (now >= deadline) break;
        game_hot_hle_t22_render_smp_signal_stop();
        uint64_t rem_ns = deadline - now;
        wiiu_sleep_ns(rem_ns < 2000000ull ? rem_ns : 2000000ull);
    }

    for (uint32_t i = 0u; i < T22_HELPER_COUNT; i++) {
        T22HelperSlot *h = &s_t22_pool.helpers[i];
        if (h->host == NULL) continue;
        if (__atomic_load_n(&h->exited, __ATOMIC_ACQUIRE) != 0u) {
            WiiuThread *th = h->host;
            h->host = NULL;
            wiiu_thread_join(th);
        } else {
            LOG("[t22-smp] bounded exit: skipping blocking join on live helper %u (sw_core=%u)\n",
                (unsigned)i, (unsigned)h->sw_core);
            h->host = NULL;
        }
    }
}

void game_hot_hle_t22_render_smp_shutdown(void) {
#ifdef __WIIU__
    game_hot_hle_t22_render_smp_shutdown_bounded(400000000ull);
#else
    if (t22_host_load_acq32(&s_t22_pool.init_state) != 2u) {
        return;
    }
    t22_host_store_rel32(&s_t22_pool.in_layer_fanout, 0u);
    t22_host_store_rel32(&s_t22_pool.shutdown_flag, 1u);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    for (uint32_t i = 0u; i < T22_HELPER_COUNT; i++) {
        T22HelperSlot *h = &s_t22_pool.helpers[i];
        if (h->mtx != NULL) {
            wiiu_mutex_lock(h->mtx);
            if (h->cv != NULL) wiiu_cond_broadcast(h->cv);
            if (h->done_cv != NULL) wiiu_cond_broadcast(h->done_cv);
            wiiu_mutex_unlock(h->mtx);
        }
        if (h->host != NULL) {
            wiiu_thread_join(h->host);
            h->host = NULL;
        }
        if (h->done_cv != NULL) {
            wiiu_cond_destroy(h->done_cv);
            h->done_cv = NULL;
        }
        if (h->cv != NULL) {
            wiiu_cond_destroy(h->cv);
            h->cv = NULL;
        }
        h->waiter_sleeping = 0u;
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
        h->in_flight       = 0u;
        h->in_flight_gen   = 0u;
        h->pending_shd     = 0u;
    }
    s_t22_pool.shd_active     = 0u;
    s_t22_pool.shd_worker_idx = 0u;
    t22_host_store_rel32(&s_t22_pool.init_state, 0u);
    s_t22_pool.core_active_mask = 0u;
    s_t22_pool.quarantined_mask = 0u;
    s_t22_pool.fanout_lock      = 0u;
    s_t22_pool.in_draw_wave     = 0u;
    s_t22_pool.in_layer_fanout  = 0u;
    s_t22_pool.main_l3d_active  = 0u;
    s_t22_pool.gx2_idle_gen     = 0u;
    s_t22_pool.audren_idle_gen  = 0u;
    s_t22_pool.wm_workers[0]    = 0u;
    s_t22_pool.wm_workers[1]    = 0u;
    s_t22_pool.wm_workers[2]    = 0u;
    s_t22_pool.tail_wmgr        = 0u;
    s_t22_pool.tail_pre_jq8     = 0u;
    s_t22_pool.tail_renderer    = 0u;
    s_t22_pool.tail_unlocked    = 0u;
    s_t22_pool.r2_frame_extra_dls = 0u;
#endif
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
    if (out_helper_work) *out_helper_work = t22_host_load_rlx32(&s_t22_pool.stat_helper_steps);
    if (out_serial_fb)   *out_serial_fb   = t22_host_load_rlx32(&s_t22_pool.stat_serial_fb);
}

void game_hot_hle_t22_render_smp_get_diag(uint32_t *out_wave_fanouts,
                                          uint32_t *out_intra_step_fanouts,
                                          uint32_t *out_helper_methods) {
    if (out_wave_fanouts)       *out_wave_fanouts       = s_t22_pool.stat_step_waves;
    if (out_intra_step_fanouts) *out_intra_step_fanouts = s_t22_pool.stat_dm_waves;
    if (out_helper_methods)     *out_helper_methods     = t22_host_load_rlx32(&s_t22_pool.stat_helper_methods);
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
        out_dl_cores[0] = t22_host_load_rlx32(&s_t22_pool.stat_drawlayer_core[0]);
        out_dl_cores[1] = t22_host_load_rlx32(&s_t22_pool.stat_drawlayer_core[1]);
        out_dl_cores[2] = t22_host_load_rlx32(&s_t22_pool.stat_drawlayer_core[2]);
    }
}

void game_hot_hle_t22_render_smp_get_helper_cores(uint32_t out_hw[3], uint32_t *out_coarse_splits) {
    if (out_hw) {
        out_hw[0] = t22_host_load_rlx32(&s_t22_pool.stat_helper_work[0]);
        out_hw[1] = t22_host_load_rlx32(&s_t22_pool.stat_helper_work[1]);
        out_hw[2] = t22_host_load_rlx32(&s_t22_pool.stat_helper_work[2]);
    }
    if (out_coarse_splits) {
        *out_coarse_splits = s_t22_pool.stat_coarse_splits;
    }
}

void game_hot_hle_t22_render_smp_get_quarantine_stats(uint32_t *out_qmask,
                                                      uint32_t *out_core_active_mask,
                                                      uint32_t *out_timeouts,
                                                      uint32_t *out_3way_splits) {
    (void)t22_reap_quarantined_helpers(&s_t22_pool);
    if (out_qmask)            *out_qmask            = t22_host_load_rlx32(&s_t22_pool.quarantined_mask);
    if (out_core_active_mask) *out_core_active_mask = t22_host_load_rlx32(&s_t22_pool.core_active_mask);
    if (out_timeouts)         *out_timeouts         = s_t22_pool.stat_helper_timeouts;
    if (out_3way_splits)      *out_3way_splits      = s_t22_pool.stat_coarse_3way_splits;
}

void game_hot_hle_t22_render_smp_get_late_join_stats(uint32_t *out_late_joins) {
    if (out_late_joins) *out_late_joins = s_t22_pool.stat_coarse_late_joins;
}

void game_hot_hle_t22_render_smp_get_last_coarse_topo(uint32_t *out_bm,
                                                      uint32_t *out_bw,
                                                      uint32_t *out_bact) {
    if (out_bm)   *out_bm   = t22_host_load_rlx32(&s_t22_pool.last_coarse_bm);
    if (out_bw)   *out_bw   = t22_host_load_rlx32(&s_t22_pool.last_coarse_bw);
    if (out_bact) *out_bact = t22_host_load_rlx32(&s_t22_pool.last_coarse_bact);
}

void game_hot_hle_t22_render_smp_get_coarse_topo(uint32_t *out_bm, uint32_t *out_bw,
                                                 uint32_t *out_bact) {
    if (out_bm)   *out_bm   = t22_host_load_rlx32(&s_t22_pool.last_coarse_bm);
    if (out_bw)   *out_bw   = t22_host_load_rlx32(&s_t22_pool.last_coarse_bw);
    if (out_bact) *out_bact = t22_host_load_rlx32(&s_t22_pool.last_coarse_bact);
}

void game_hot_hle_t22_render_smp_get_skip_diag(uint32_t *out_c2_busy,
                                               uint32_t *out_c0_gx2,
                                               uint32_t *out_bm0) {
    if (out_c2_busy) *out_c2_busy = t22_host_load_rlx32(&s_t22_pool.stat_skip_c2_busy);
    if (out_c0_gx2)  *out_c0_gx2  = t22_host_load_rlx32(&s_t22_pool.stat_skip_c0_gx2);
    if (out_bm0)     *out_bm0     = t22_host_load_rlx32(&s_t22_pool.stat_skip_bm0);
}

void game_hot_hle_t22_render_smp_get_md_stats(uint32_t *out_splits,
                                              uint32_t *out_3way,
                                              uint32_t *out_late_joins,
                                              uint32_t *out_helper_items) {
    if (out_splits)       *out_splits       = s_t22_pool.stat_md_splits;
    if (out_3way)         *out_3way         = s_t22_pool.stat_md_3way_splits;
    if (out_late_joins)   *out_late_joins   = s_t22_pool.stat_md_late_joins;
    if (out_helper_items) *out_helper_items = t22_host_load_rlx32(&s_t22_pool.stat_md_helper_items);
}

void game_hot_hle_t22_render_smp_get_empty_stage_skips(uint32_t *out_skips) {
    if (out_skips) *out_skips = t22_host_load_rlx32(&s_t22_pool.stat_empty_stage_skips);
}

uint32_t game_hot_hle_t22_in_layer_fanout(void) {
    return t22_host_load_rlx32(&s_t22_pool.in_layer_fanout);
}

// Wave Q6: Exported fast GX2-idle wakeup hook. Zero-cost single atomic check when Core 0 helper
// is not asleep or no Layer3D fanout is active; immediately wakes AcnhRndSmp0 into warm-spin
// so late-join Coarse / ModelDraw / ActiveList passes claim Core 0 with sub-microsecond latency!
void t22_notify_gx2_idle(void) {
    if (__builtin_expect(t22_host_load_acq32(&s_t22_pool.init_state) != 2u ||
                         t22_host_load_rlx32(&s_t22_pool.in_layer_fanout) == 0u, 1)) {
        return;
    }
    t22_host_fetch_add32(&s_t22_pool.gx2_idle_gen, 1u);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    T22HelperSlot *h = &s_t22_pool.helpers[1]; // sw_core=1 (Wii U Core 0 / WIIU_CORE_AUX)
    if (__builtin_expect(t22_host_load_acq32(&h->sleeping) == 0u, 1)) {
        return;
    }
    wiiu_mutex_lock(h->mtx);
    wiiu_cond_broadcast(h->cv);
    wiiu_mutex_unlock(h->mtx);
}

// Wave T A3: Exported fast Audren-idle wakeup hook mirroring t22_notify_gx2_idle().
// Wakes AcnhRndSmp2 (Core 2 / WIIU_CORE_IO) immediately into warm-spin when an Audren tick ends
// during an active Layer3D fanout so late-join Coarse / ModelDraw / ActiveList passes claim Core 2!
void t22_notify_audren_idle(void) {
    if (__builtin_expect(t22_host_load_acq32(&s_t22_pool.init_state) != 2u ||
                         t22_host_load_rlx32(&s_t22_pool.in_layer_fanout) == 0u, 1)) {
        return;
    }
    t22_host_fetch_add32(&s_t22_pool.audren_idle_gen, 1u);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    T22HelperSlot *h = &s_t22_pool.helpers[2]; // sw_core=2 (Wii U Core 2 / WIIU_CORE_IO)
    if (__builtin_expect(t22_host_load_acq32(&h->sleeping) == 0u, 1)) {
        return;
    }
    wiiu_mutex_lock(h->mtx);
    wiiu_cond_broadcast(h->cv);
    wiiu_mutex_unlock(h->mtx);
}

// Wave Q4 (J5): Non-blocking DisplayListPool per-core arena try-acquire/release exported
// for t10.c FixedSizeJQ::run 0x02a29050 assist. Rejects immediately whenever in_layer_fanout!=0
// or another thread/helper owns `cid`, guaranteeing zero deadlocks and zero arena collisions!
int game_hot_hle_t22_try_arena_acquire(const Cpu *c, uint32_t cid) {
    if (__builtin_expect(cid >= T22_HELPER_COUNT, 0)) {
        return 0;
    }
    if (t22_host_load_rlx32(&s_t22_pool.in_layer_fanout) != 0u) {
        return 0;
    }
    uint32_t bit = 1u << cid;
    if ((t22_host_fetch_or32(&s_t22_pool.core_active_mask, bit) & bit) != 0u) {
        return 0;
    }
    if (t22_host_load_rlx32(&s_t22_pool.in_layer_fanout) != 0u) {
        t22_host_fetch_and32(&s_t22_pool.core_active_mask, ~bit);
        return 0;
    }
    s_t22_pool.core_owner_cpu[cid]   = (uintptr_t)c;
    s_t22_pool.core_owner_depth[cid] = 1u;
    return 1;
}

void game_hot_hle_t22_arena_release(uint32_t cid) {
    t22_core_arena_release(cid);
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

static inline bool t22_dm_prefers_inner_smp(uint64_t pc) {
    return (pc == T22_INNER_SMP_DM_PC_1 ||
            pc == T22_INNER_SMP_DM_PC_2 ||
            pc == T22_INNER_SMP_DM_PC_3 ||
            pc == T22_INNER_SMP_DM_PC_4 ||
            pc == T22_INNER_SMP_DM_PC_5 ||
            pc == T22_INNER_SMP_DM_PC_6 ||
            pc == T22_INNER_SMP_DM_PC_7);
}

static inline bool t22_pc_in_stateful_denylist(uint64_t pc) {
    return (pc == T22_LAYER3D_STATEFUL_PC ||
            pc == T22_STATEFUL_DM_PC_1 ||
            pc == T22_STATEFUL_DM_PC_2 ||
            pc == T22_STATEFUL_DM_PC_3 ||
            pc == T22_STATEFUL_DM_PC_4 ||
            pc == T22_VFX_STATEFUL_DM_PC_1 ||
            pc == T22_VFX_STATEFUL_DM_PC_2 ||
            pc == T22_VFX_STATEFUL_DM_PC_3 ||
            pc == T22_VFX_STATEFUL_DM_PC_4 ||
            pc == T22_VFX_STATEFUL_DM_PC_5 ||
            pc == T22_VFX_STATEFUL_DM_PC_6 ||
            pc == T22_VFX_STATEFUL_DM_PC_7 ||
            pc == T22_VFX_STATEFUL_DM_PC_8 ||
            pc == T22_VFX_STATEFUL_DM_PC_9 ||
            t22_dm_prefers_inner_smp(pc));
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
// Layer3D vtables (0x041ae918 / 0x040815e8 / 0x041c39d0); all other vtables treat 0x02ab4980 as stateful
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
    if (vtbl == 0x041ae918u || vtbl == 0x040815e8u || vtbl == 0x041c39d0u) {
        if ((m_ld8(m, layer_va + 0xd49u) & 8u) != 0u) {
            return (step_idx == 2u);
        }
        // Jump table 0x03a83898 active steps: 0, 1, 2, 4, 5, 7, 9 -> bitmask 0x2b7
        return (step_idx <= 9u && (((0x2b7u >> step_idx) & 1u) != 0u));
    }
    return true;
}

// Wave R2 (Real Wii U): Lightweight non-trivial DrawMethod filter for effective coarse_min_dms = 2u.
// Rejects inactive DMs, null/empty `ret` delegates, proven 0-cycle Layer3D::draw_ (0x02ab4980)
// no-op entries on steps 3/6/8/>=10 (or layer+0xd49&8 && step!=2), and straight-line <= 4-insn
// pure leaf stubs (zero branch/call insns -> 0 draws, < 1 us) so tiny no-op DMs never split!
static inline bool t22_is_trivial_short_leaf(const uint8_t *m, uint64_t fn) {
    if (fn == 0ull || t22_is_empty_ret_stub(m, fn)) {
        return true;
    }
#ifdef __WIIU__
    if (fn >= (uint64_t)GUEST_LO && fn + 16ull <= 0x03900000ull && ((fn & 3ull) == 0ull)) {
#else
    if (fn >= 0x01000000ull && fn + 16ull <= 0x03900000ull && ((fn & 3ull) == 0ull)) {
#endif
        uint32_t pc = (uint32_t)fn;
        for (uint32_t i = 0u; i < 4u; i++) {
            uint32_t insn = m_ld32(m, pc + (i << 2));
            if (insn == 0xd65f03c0u) {
                return true; // Straight-line <= 4-insn pure leaf ending in RET (0 calls/draws)
            }
            if ((insn & 0x1c000000u) == 0x14000000u) {
                return false; // Any branch/call/system instruction -> treat as non-trivial
            }
        }
    }
    return false;
}

static inline bool t22_dm_is_nontrivial(const uint8_t *m, uint32_t layer_va,
                                        uint32_t step_idx, uint32_t dm) {
    if (!t22_dm_is_active(m, dm)) {
        return false;
    }
    uint32_t dlg_va = dm + 0x3cu;
    uint32_t dvt    = m_ldp32(m, dlg_va);
    if (dvt == 0u) {
        return false;
    }
    uint64_t fn_dlg = m_ld64(m, dvt);
    if (t22_is_trivial_short_leaf(m, fn_dlg)) {
        return false;
    }
    if (fn_dlg == T22_LAYER3D_DELEGATE_INV_PC) {
        uint64_t obj  = m_ld64(m, dlg_va + 0x08u);
        uint64_t mptr = m_ld64(m, dlg_va + 0x10u);
        uint64_t madj = m_ld64(m, dlg_va + 0x18u);
        if (obj == 0ull || ((madj & 1ull) | mptr) == 0ull) {
            return false;
        }
    }
    uint64_t target_pc = t22_resolve_dm_target_pc(m, dm);
    if (t22_is_trivial_short_leaf(m, target_pc)) {
        return false;
    }
    if (target_pc == T22_LAYER3D_STATEFUL_PC && !t22_dm_is_stateful(m, layer_va, step_idx, dm)) {
        return false; // Proven 0-cycle pure `ret` Layer3D::draw_ no-op step!
    }
    return true;
}

static inline bool t22_dm_counts_for_coarse(const uint8_t *m, uint32_t layer_va,
                                            uint32_t step_idx, uint32_t dm) {
    if (rt_is_real_wiiu()) {
        return t22_dm_is_nontrivial(m, layer_va, step_idx, dm);
    }
    return t22_dm_is_active(m, dm);
}

static inline uint32_t t22_step_coarse_weight(const uint8_t *m, uint32_t layer_va,
                                              const T22ScannedStep *sc) {
    if (!rt_is_real_wiiu()) {
        return sc->n_active_dm;
    }
    if (!sc->step_enabled || sc->step_ptr == 0u || sc->n_active_dm == 0u) {
        return 0u;
    }
    uint32_t w = 0u;
    for (uint32_t j = 0u; j < sc->dm_count; j++) {
        uint32_t dm = m_ldp32(m, sc->step_ptr + (j << 3));
        if (t22_dm_is_nontrivial(m, layer_va, sc->step_idx, dm)) {
            w++;
        }
    }
    return w;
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
static inline ACNH_HOT void t22_commit_dl_ordered(Cpu *c, uint32_t display_va, uint32_t layer_va, uint64_t dl) {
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
            t22_call_hle(c, hle_game_02a29b80, 0x02a29b80ull, lr_begin);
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
        t22_call_hle(c, hle_game_02a2b710, 0x02a2b710ull, lr_rinfo);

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
            t22_call_hle(c, hle_game_02a29d10, 0x02a29d10ull, lr_end);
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
static __attribute__((noinline)) ACNH_HOT uint32_t t22_claim_idle_helpers(const uint8_t *m, uint32_t caller_cid) {
    // Audit #3: While ANY helper is quarantined in-flight, fall back to serial execution so
    // shared s_t22_pool job descriptors and quarantined DisplayListPool arenas are never overwritten!
    if (__builtin_expect(t22_reap_quarantined_helpers(&s_t22_pool) != 0u, 0)) {
        return 0u;
    }
    uint32_t in_wave = (caller_cid == 0u)
                     ? t22_host_load_rlx32(&s_t22_pool.in_draw_wave)
                     : t22_host_load_acq32(&s_t22_pool.in_draw_wave);
    uint32_t claimed = 0u;
    // W27: Never claim sw_core=0 (Core 1 / AcnhMain — prio 14 main thread; contributed <0.1%
    // and risked cross-worker arena lock contention with Worker[0]), and skip sw_core=1 (Core 0)
    // whenever GX2 replay is active so Core 0 rep_ms is never slowed down!
    for (uint32_t sw_core = 1u; sw_core < T22_HELPER_COUNT; sw_core++) {
        if (sw_core == caller_cid) {
            continue;
        }
        if (sw_core == 1u && t22_gx2_busy() != 0u) {
            t22_host_fetch_add_rlx32(&s_t22_pool.stat_skip_c0_gx2, 1u);
            continue;
        }
        if (sw_core == 2u && t22_audren_active() != 0u && t22_gx2_busy() == 0u) {
            t22_host_fetch_add_rlx32(&s_t22_pool.stat_skip_c2_busy, 1u);
            continue;
        }
        uint32_t sw_bit = 1u << sw_core;
        uint32_t prev   = t22_host_fetch_or32(&s_t22_pool.core_active_mask, sw_bit);
        if ((prev & sw_bit) != 0u) {
            if (sw_core == 2u) {
                t22_host_fetch_add_rlx32(&s_t22_pool.stat_skip_c2_busy, 1u);
            }
            continue;
        }
        if (in_wave != 0u && !t22_worker_is_dormant(m, s_t22_pool.wm_workers[sw_core])) {
            t22_host_fetch_and32(&s_t22_pool.core_active_mask, ~sw_bit);
            if (sw_core == 2u) {
                t22_host_fetch_add_rlx32(&s_t22_pool.stat_skip_c2_busy, 1u);
            }
            continue;
        }
        claimed |= sw_bit;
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

// Bounded helper barrier wait (Wave W.6 Win #2A + W.8.2 spin tuning):
// 50 us (3108 ticks; 15 us / 932 ticks when helper core is preempted by AudRen/GX2)
// spin -> Dekker race-free wiiu_cond_timedwait_ns(h->done_cv, h->mtx, rem_ns) (ZERO 250 us
// infinite re-spinning, 0 overhead on fast path when waiter_sleeping == 0!).
static __attribute__((noinline)) ACNH_HOT int t22_wait_helper_done_slow(
    T22RenderSmpPool *p, T22HelperSlot *h, uint32_t want) {
#ifdef __WIIU__
    int      is_aux   = (wiiu_current_core() == WIIU_CORE_AUX);
    uint32_t spin_tb0 = wiiu_tb32();
    uint32_t spin     = 0u;
    for (;;) {
        if (t22_host_load_rlx32(&h->done_gen) == want) {
            (void)t22_host_load_acq32(&h->done_gen);
            return 1;
        }
        if (t22_host_load_rlx32(&p->shutdown_flag) != 0u ||
            t22_rt_unwinding() ||
            t22_host_load_rlx32(&h->exited) != 0u) {
            return 0;
        }
        if ((++spin & 63u) == 0u) {
            int preempted = (h->sw_core == 2u && t22_audren_active() != 0u) ||
                            (h->sw_core == 1u && t22_gx2_busy() != 0u) ||
                            (is_aux && t22_gx2_busy() != 0u);
            uint32_t spin_ticks = preempted ? 932u : 3108u; // 15 us if preempted, 50 us otherwise
            if ((uint32_t)(wiiu_tb32() - spin_tb0) >= spin_ticks) {
                break;
            }
        } else {
            __asm__ __volatile__("" ::: "memory");
        }
    }
#else
    int preempted = (h->sw_core == 2u && t22_audren_active() != 0u) ||
                    (h->sw_core == 1u && t22_gx2_busy() != 0u);
    uint32_t max_spins = preempted ? 128u : 512u;
    for (uint32_t spin = 0u; spin < max_spins; spin++) {
        if (t22_host_load_rlx32(&h->done_gen) == want) {
            (void)t22_host_load_acq32(&h->done_gen);
            return 1;
        }
        if (t22_host_load_rlx32(&p->shutdown_flag) != 0u ||
            t22_rt_unwinding() ||
            t22_host_load_rlx32(&h->exited) != 0u) {
            return 0;
        }
        __asm__ __volatile__("" ::: "memory");
    }
#endif

    uint64_t timeout_ns = g_t22_helper_timeout_ns;
    uint64_t wait_t0    = wiiu_time_ns();
    int      ok         = 0;

    if (__builtin_expect(h->mtx != NULL && h->done_cv != NULL, 1)) {
        wiiu_mutex_lock(h->mtx);
        (void)t22_host_xchg32(&h->waiter_sleeping, 1u);
        for (;;) {
            if (t22_host_load_acq32(&h->done_gen) == want) {
                ok = 1;
                break;
            }
            if (t22_host_load_acq32(&p->shutdown_flag) != 0u ||
                t22_rt_unwinding() ||
                t22_host_load_acq32(&h->exited) != 0u) {
                ok = 0;
                break;
            }
            uint64_t now     = wiiu_time_ns();
            uint64_t elapsed = (now >= wait_t0) ? (now - wait_t0) : 0ull;
            if (elapsed >= timeout_ns) {
                ok = 0;
                break;
            }
            uint64_t rem_ns = timeout_ns - elapsed;
#ifndef __WIIU__
            if (rem_ns > 20000000ull) rem_ns = 20000000ull;
#endif
            // Self-healing wakeup nudge: safe while holding h->mtx (paired with h->cv).
            if (__builtin_expect(t22_host_load_acq32(&h->sleeping) != 0u && h->cv != NULL, 0)) {
                wiiu_cond_broadcast(h->cv);
            }
            wiiu_cond_timedwait_ns(h->done_cv, h->mtx, rem_ns);
        }
        t22_host_store_rel32(&h->waiter_sleeping, 0u);
        wiiu_mutex_unlock(h->mtx);
    }

    if (ok || t22_host_load_acq32(&h->done_gen) == want) {
        return 1;
    }
    if (t22_host_load_acq32(&p->shutdown_flag) != 0u ||
        t22_rt_unwinding() ||
        t22_host_load_acq32(&h->exited) != 0u) {
        return 0;
    }
#ifdef __WIIU__
    for (uint32_t r = 0u; r < 2u; r++) {
        OSYieldThread();
        if (t22_host_load_acq32(&h->done_gen) == want) {
            return 1;
        }
        wiiu_sleep_ns(100000ull);
        if (t22_host_load_acq32(&h->done_gen) == want) {
            return 1;
        }
    }
    uint32_t timeout_ms = (uint32_t)(timeout_ns >> 10) / 1000u;
    LOG("[t22-smp] WARN: helper %u (sw_core=%u) soft timeout >%ums (done=%u want=%u) -> transient quarantine\n",
        (unsigned)h->helper_idx, (unsigned)h->sw_core,
        (unsigned)timeout_ms,
        (unsigned)t22_host_load_acq32(&h->done_gen), (unsigned)want);
#else
    uint32_t timeout_ms = (uint32_t)(timeout_ns >> 10) / 1000u;
    LOG("[t22-smp] WARN: helper %u (sw_core=%u) barrier timeout >%ums (done=%u want=%u) -> QUARANTINED\n",
        (unsigned)h->helper_idx, (unsigned)h->sw_core,
        (unsigned)timeout_ms,
        (unsigned)t22_host_load_acq32(&h->done_gen), (unsigned)want);
#endif
    return 0;
}

static inline int t22_wait_helper_done(T22RenderSmpPool *p, T22HelperSlot *h, uint32_t want) {
    if (__builtin_expect(t22_host_load_acq32(&h->done_gen) == want, 1)) {
        return 1;
    }
    return t22_wait_helper_done_slow(p, h, want);
}

// Wake claimed helpers, drain current pool wave on caller core, wait for helpers, and
// release helper Switch core bits in core_active_mask (OR quarantine on timeout — Audit #3!).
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
            t22_wake_helper(h, ng);
        }
    }

    uint32_t n_tasks = p->n_tasks;
    uint32_t mode    = p->job_mode;
    for (;;) {
        uint32_t idx = t22_host_fetch_add_rlx32(&p->next_task, 1u);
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
            if (t22_wait_helper_done(p, h, expected_gen[hi])) {
                t22_host_fetch_and32(&p->core_active_mask, ~(1u << hi));
            } else {
                // Audit #3: NEVER clear core_active_mask while helper is still in-flight!
                // Quarantine helper until done_gen == expected_gen[hi] is observed.
                t22_quarantine_helper(p, h, expected_gen[hi]);
            }
        }
    }
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
}

// Execute a single RenderStep serially on caller core (used for stateful barriers or when
// all helper cores are temporarily busy on other layers).
static void t22_run_single_step_serial(Cpu *c, const T22RenderSmpPool *p,
                                                const T22ScannedStep *sc,
                                                uint32_t draw_ctx, uint32_t local_ri_va,
                                                uint32_t dl_name_va, uint32_t step_name_va) {
    uint8_t *m = c->mem;
    if (sc->n_active_dm == 0u) {
        // Wave Q15: Parallel-safe layer with 0 active DrawMethods emits 0 GPU commands;
        // skip zero-work beginDL/endDL churn while preserving Layer3D::preStep +0x101 reset.
        m_st8(m, draw_ctx + 0x101u, 0u);
        return;
    }
    uint32_t is_skip_mode = p->flags & 1u;
    uint64_t lr_begin = is_skip_mode ? 0x02a2822cull : 0x02a280fcull;
    uint64_t lr_rinfo = is_skip_mode ? 0x02a28254ull : 0x02a28124ull;
    uint64_t lr_exec  = is_skip_mode ? 0x02a28264ull : 0x02a28134ull;
    uint64_t lr_end   = is_skip_mode ? 0x02a28278ull : 0x02a28148ull;

    m_st64(m, dl_name_va + 0x00u, p->ss_vtbl);
    m_st64(m, dl_name_va + 0x08u, p->empty_cstr);
    m_st64(m, step_name_va + 0x00u, sc->name_q0);
    m_st64(m, step_name_va + 0x08u, sc->name_q1);

    t22_reset_draw_ctx_dl_state(m, draw_ctx);
    c->x[0] = (uint64_t)p->dl_pool_va;
    c->x[1] = (uint64_t)draw_ctx;
    c->x[2] = (uint64_t)dl_name_va;
    c->x[3] = (uint64_t)step_name_va;
    c->x[4] = (uint64_t)sc->sort_key;
    t22_call_hle(c, hle_game_02a29b80, 0x02a29b80ull, lr_begin);
    uint32_t dl_idx = (uint32_t)c->x[0];

    c->x[0] = (uint64_t)local_ri_va;
    c->x[1] = (uint64_t)draw_ctx;
    c->x[2] = (uint64_t)p->display_arg2;
    c->x[3] = (uint64_t)p->rinfo_arg3;
    c->x[4] = (uint64_t)(p->display_va + 0x10u);
    c->x[5] = (uint64_t)p->display_arg5;
    c->x[6] = (uint64_t)p->layer_va;
    t22_call_hle(c, hle_game_02a2b710, 0x02a2b710ull, lr_rinfo);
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
        t22_call_hle(c, hle_game_02a29d10, 0x02a29d10ull, lr_end);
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
    t22_call_hle(c, hle_game_02a29d10, 0x02a29d10ull, lr_end);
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
static void t22_run_step_with_dm_fanout(Cpu *c, T22RenderSmpPool *p, uint32_t caller_cid,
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
    t22_call_hle(c, hle_game_02a2b710, 0x02a2b710ull, lr_rinfo);
    m_st32(m, local_ri_va, sc->step_idx);

    {
        uint32_t lvt = m_ldp32(m, p->layer_va);
        uint64_t fn_pre = m_ld64(m, lvt + 0x50u);
        t22_call_pre_step(c, p->layer_va, local_ri_va, fn_pre);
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
                t22_reset_draw_ctx_dl_state(m, draw_ctx);
                c->x[0] = (uint64_t)p->dl_pool_va;
                c->x[1] = (uint64_t)draw_ctx;
                c->x[2] = (uint64_t)dl_name_va;
                c->x[3] = (uint64_t)step_name_va;
                c->x[4] = (uint64_t)seg_key;
                t22_call_hle(c, hle_game_02a29b80, 0x02a29b80ull, lr_begin);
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
                            (m_ld32_relaxed(m, p->dl_pool_va + 0x80u) + max_chunks_run + 16u <= dl_cap)) &&
                           (arr_cap == 0u ||
                            (m_ld32_relaxed(m, p->display_va + 0xc28u) + max_chunks_run + 8u <= arr_cap)));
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

            // 4. Snapshot updated draw_ctx (post-preStep & post-stateful!) and full 0x58B RenderInfo
            memcpy(p->draw_ctx_snap, m + draw_ctx, T22_DRAW_CTX_SNAP_SIZE);
            memcpy(p->coarse_ri_snap, m + local_ri_va, T22_RINFO_SIZE);
            p->coarse_caller_dctx = draw_ctx;
            p->rinfo_override_rb  = m_ld64(m, local_ri_va + 0x18u);
            p->dm_step_idx        = sc->step_idx;
            p->dm_step_ptr        = ptr;
            p->dm_name_q0         = sc->name_q0;
            p->dm_name_q1         = sc->name_q1;
            p->job_mode           = T22_JOB_DM_CHUNKS;
            p->n_tasks            = n_chunks;
            t22_host_store_rlx32(&p->next_task, 0u);
            p->stat_dm_waves++;
            p->stat_fanouts++;

            // 5. Execute across all participating cores & wait at barrier!
            t22_dispatch_wave_and_wait(c, p, claimed,
                                       local_ctx_va, local_ri_va, dl_name_va, step_name_va);

            // Reset caller draw_ctx per-DL cached state (+0xf0, +0xf8, +0x101, +0x102) after
            // parallel DM wave so any trailing serial DrawMethod re-emits shader state cleanly!
            t22_reset_draw_ctx_dl_state(m, draw_ctx);

            // Restore full post-preStep/post-stateful RenderInfo after caller work-stealing
            memcpy(m + local_ri_va, p->coarse_ri_snap, T22_RINFO_SIZE);
            m_st64(m, local_ri_va + 0x50u, (uint64_t)draw_ctx);
            if (m_ld64(m, local_ri_va + 0x08u) == (uint64_t)p->coarse_caller_dctx) {
                m_st64(m, local_ri_va + 0x08u, (uint64_t)draw_ctx);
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
                t22_reset_draw_ctx_dl_state(m, draw_ctx);
                c->x[0] = (uint64_t)p->dl_pool_va;
                c->x[1] = (uint64_t)draw_ctx;
                c->x[2] = (uint64_t)dl_name_va;
                c->x[3] = (uint64_t)step_name_va;
                c->x[4] = (uint64_t)seg_key;
                t22_call_hle(c, hle_game_02a29b80, 0x02a29b80ull, lr_begin);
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
static ACNH_HOT int t22_try_fanout_render_steps(Cpu *c, uint32_t caller_cid,
                                                uint32_t display, uint32_t draw_ctx,
                                                uint32_t layer, uint32_t flags,
                                                uint32_t rinfo_arg3, uint32_t sort_key_base,
                                                uint32_t num_steps, uint32_t *out_post_key) {
    uint8_t *m = c->mem;

    if (out_post_key) {
        *out_post_key = 0u;
    }
    if (num_steps < 1u || num_steps > T22_MAX_FANOUT_STEPS) {
        t22_host_fetch_add_rlx32(&s_t22_pool.stat_skip_nsteps, 1u);
        return 0;
    }
    if (!t22_layer_hooks_parallel_safe(m, layer)) {
        t22_host_fetch_add_rlx32(&s_t22_pool.stat_serial_fb, 1u);
        return 0;
    }

    if (caller_cid != 0u && t22_host_load_rlx32(&s_t22_pool.main_l3d_active) != 0u) {
        return 0;
    }

    // Only one layer may coordinate a fan-out at a time (lock-free CAS)
    if (t22_host_cas32(&s_t22_pool.fanout_lock, 0u, 1u) == 0u) {
        t22_host_fetch_add_rlx32(&s_t22_pool.stat_serial_fb, 1u);
        return 0;
    }

    if (!t22_pool_ensure_init(c)) {
        t22_host_store_rel32(&s_t22_pool.fanout_lock, 0u);
        t22_host_fetch_add_rlx32(&s_t22_pool.stat_serial_fb, 1u);
        return 0;
    }

    // Audit #3: Never overwrite s_t22_pool job fields while ANY helper is quarantined in-flight!
    if (__builtin_expect(t22_reap_quarantined_helpers(&s_t22_pool) != 0u, 0)) {
        t22_host_store_rel32(&s_t22_pool.fanout_lock, 0u);
        t22_host_fetch_add_rlx32(&s_t22_pool.stat_serial_fb, 1u);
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
        uint32_t dl_used  = m_ld32_relaxed(m, dl_pool_va + 0x80u);
        uint32_t dl_cap   = m_ld32(m, dl_pool_va + 0x100u);
        uint32_t arr_used = m_ld32_relaxed(m, display + 0xc28u);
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
        t22_host_fetch_add_rlx32(&s_t22_pool.stat_serial_fb, 1u);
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
    t22_host_fetch_add_rlx32(&p->in_layer_fanout, 1u);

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
                    uint32_t run_len  = run_end - i;
                    uint32_t task_cnt = 0u;
                    for (uint32_t k = 0u; k < run_len; k++) {
                        if (scanned[i + k].n_active_dm == 0u) {
                            continue;
                        }
                        T22StepTask *t = &p->tasks[task_cnt++];
                        t->step_idx = scanned[i + k].step_idx;
                        t->sort_key = scanned[i + k].sort_key;
                        t->name_q0  = scanned[i + k].name_q0;
                        t->name_q1  = scanned[i + k].name_q1;
                        t->dl_va    = 0ull;
                    }
                    p->job_mode = T22_JOB_STEPS;
                    p->n_tasks  = task_cnt;
                    t22_host_store_rlx32(&p->next_task, 0u);
                    memcpy(p->draw_ctx_snap, m + draw_ctx, T22_DRAW_CTX_SNAP_SIZE);
                    p->stat_step_waves++;
                    p->stat_fanouts++;

                    t22_dispatch_wave_and_wait(c, p, claimed,
                                               local_ctx_va, local_ri_va,
                                               dl_name_va, step_name_va);

                    // Reset caller draw_ctx per-DL cached state (+0xf0, +0xf8, +0x101, +0x102)
                    // after parallel Step-Wave so any subsequent serial step re-emits state cleanly!
                    t22_reset_draw_ctx_dl_state(m, draw_ctx);

                    // Commit finished DLs in STRICT step order!
                    for (uint32_t k = 0u; k < task_cnt; k++) {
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

    t22_host_fetch_add_rlx32(&p->in_layer_fanout, 0xffffffffu);
    c->sp = saved_sp;
    t22_host_store_rel32(&p->fanout_lock, 0u);
    return 1;
}

// Claim up to `max_helpers` (1 or 2) idle helper Switch cores for the Zero-Bloat 2-Way / 3-Way
// & Late-Join Coarse Layer3D Split:
//   - Includes ALL 3 cores != caller_cid in strict priority order:
//       1. Dedicated Core 2 (sw_core=2, WIIU_CORE_IO) FIRST
//       2. Core 1 (sw_core=0, WIIU_CORE_MAIN, 2 MiB L2) SECOND (when Core 2/0 grabbed Layer3D
//          and Worker[0] is dormant; AcnhRndSmp1 runs at Cafe OS prio 13 > AcnhMain=14!)
//       3. Core 0 (sw_core=1, WIIU_CORE_AUX) LAST — ONLY when !t22_gx2_replaying()!
//   - Audit #3: Reaps completed quarantined helpers; returns 0 if ANY helper is still quarantined!
//   - During ModelScene::calc Stage-11 draw wave, requires sead::Worker[sw_core] to be 100% dormant.
// Returns count of claimed helpers (0, 1, or 2) written into `out_cids[0..n-1]`.
static __attribute__((noinline)) ACNH_HOT uint32_t t22_claim_coarse_helpers(const uint8_t *m, uint32_t caller_cid,
                                                                            uint32_t dl_pool_va,
                                                                            uint32_t max_helpers, uint32_t out_cids[2],
                                                                            bool count_diag) {
    if (__builtin_expect(max_helpers == 0u ||
                         t22_reap_quarantined_helpers(&s_t22_pool) != 0u, 0)) {
        return 0u;
    }
    static const uint32_t k_order_def[3] = { 2u, 0u, 1u };
    static const uint32_t k_order_aud[3] = { 1u, 2u, 0u };
    uint32_t allow_c2_aud = g_t22_audren_allow_c2_coarse;
    const uint32_t *order = (allow_c2_aud != 0u && t22_audren_active() != 0u && t22_gx2_busy() == 0u)
                          ? k_order_aud : k_order_def;
    uint32_t skip_c1   = g_t22_skip_c1_helper;
    uint32_t in_wave   = (caller_cid == 0u)
                       ? t22_host_load_rlx32(&s_t22_pool.in_draw_wave)
                       : t22_host_load_acq32(&s_t22_pool.in_draw_wave);
    uint32_t tail_unlk = (caller_cid == 0u) ? t22_host_load_rlx32(&s_t22_pool.tail_unlocked) : 0u;
    uint32_t n = 0u;
    for (uint32_t k = 0u; k < 3u && n < max_helpers; k++) {
        uint32_t sw_core = order[k];
        if (sw_core == caller_cid || (sw_core == 0u && skip_c1 != 0u)) {
            continue;
        }
        if (sw_core == 1u && t22_gx2_busy() != 0u) {
            if (count_diag) {
                t22_host_fetch_add_rlx32(&s_t22_pool.stat_skip_c0_gx2, 1u);
            }
            continue;
        }
        if (sw_core == 2u && allow_c2_aud == 0u && t22_audren_active() != 0u && t22_gx2_busy() == 0u) {
            if (count_diag) {
                t22_host_fetch_add_rlx32(&s_t22_pool.stat_skip_c2_busy, 1u);
            }
            continue;
        }
        uint32_t sw_bit = 1u << sw_core;
        uint32_t prev = t22_host_fetch_or32(&s_t22_pool.core_active_mask, sw_bit);
        if ((prev & sw_bit) != 0u) {
            if (count_diag && sw_core == 2u) {
                t22_host_fetch_add_rlx32(&s_t22_pool.stat_skip_c2_busy, 1u);
            }
            continue;
        }
        uint32_t w = s_t22_pool.wm_workers[sw_core];
        if ((((in_wave | tail_unlk) != 0u) && !t22_worker_is_dormant(m, w)) ||
            (tail_unlk != 0u && w == 0u) ||
            !t22_md_helper_arena_ok(m, dl_pool_va, sw_core)) {
            t22_host_fetch_and32(&s_t22_pool.core_active_mask, ~sw_bit);
            if (count_diag && sw_core == 2u) {
                t22_host_fetch_add_rlx32(&s_t22_pool.stat_skip_c2_busy, 1u);
            }
            continue;
        }
        out_cids[n++] = sw_core;
    }
    return n;
}

// Helper: Open caller's trailing dl_tail (`tail_key`) at a FIXED CONSTANT non-drifting origin
// slot after resetting DrawContext cached state (+0xf0, +0xf8, +0x101, +0x102), and restore
// post-preStep/leading-DM RenderInfo when best_mode == 2u.
static inline void t22_coarse_open_tail_dl_slot(Cpu *c, const T22RenderSmpPool *p, uint32_t caller_cid,
                                                uint32_t dl_pool_va, uint32_t draw_ctx,
                                                uint32_t dl_name_va, uint32_t step_name_va,
                                                uint32_t tail_key, uint32_t best_mode,
                                                uint32_t local_ri_va, uint32_t slot_idx,
                                                uint32_t *io_dl_all) {
    uint8_t *m = c->mem;
    t22_reset_draw_ctx_dl_state(m, draw_ctx);
    t22_pin_core_cmd_pos_slot(m, dl_pool_va, caller_cid, slot_idx);

    m_st64(m, dl_name_va   + 0x00u, p->ss_vtbl);
    m_st64(m, dl_name_va   + 0x08u, p->empty_cstr);
    m_st64(m, step_name_va + 0x00u, p->ss_vtbl);
    m_st64(m, step_name_va + 0x08u, 0x039bedb8ull); // "All"
    c->x[0] = (uint64_t)dl_pool_va;
    c->x[1] = (uint64_t)draw_ctx;
    c->x[2] = (uint64_t)dl_name_va;
    c->x[3] = (uint64_t)step_name_va;
    c->x[4] = (uint64_t)tail_key;
    t22_call_hle(c, hle_game_02a29b80, 0x02a29b80ull, 0x02a283c8ull);
    *io_dl_all = (uint32_t)c->x[0];

    if (best_mode == 2u) {
        memcpy(m + local_ri_va, p->coarse_ri_snap, T22_RINFO_SIZE);
        m_st64(m, local_ri_va + 0x50u, (uint64_t)draw_ctx);
        if (m_ld64(m, local_ri_va + 0x08u) == (uint64_t)p->coarse_caller_dctx) {
            m_st64(m, local_ri_va + 0x08u, (uint64_t)draw_ctx);
        }
    }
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
    t22_call_hle(c, hle_game_02a2b710, 0x02a2b710ull, lr_rinfo);

    m_st32(m, local_ri_va, step_idx);
    c->x[0] = (uint64_t)layer;
    c->x[1] = (uint64_t)local_ri_va;
    {
        uint64_t saved_lr = c->x[30];
        c->x[30] = lr_exec;
        hle_game_02a26100(c);
        c->x[30] = saved_lr;
    }
    if (__builtin_expect(t22_host_load_rlx32(&s_t22_pool.shd_active) != 0u && t22_get_sead_core_id(c) == 0u, 0)) {
        t22_join_depth_shadow_c2(c);
    }
}

// Execute a coarse chunk descriptor on caller core directly into its ALREADY-OPEN DisplayList.
static inline ACNH_HOT void t22_exec_coarse_chunk_val_into_open_dl(Cpu *c, const T22CoarseChunk *ch,
                                                          uint32_t coarse_step_ptr,
                                                          uint32_t display_arg2,
                                                          uint32_t display_arg5,
                                                          uint32_t display, uint32_t draw_ctx,
                                                          uint32_t layer, uint32_t rinfo_arg3,
                                                          uint32_t local_ri_va, uint32_t best_mode,
                                                          uint64_t lr_rinfo, uint64_t lr_exec) {
    uint8_t *m = c->mem;
    if (best_mode == 1u) {
        for (uint32_t k = 0u; k < ch->step_cnt; k++) {
            t22_exec_step_into_open_dl(c, display, draw_ctx, layer, rinfo_arg3,
                                       local_ri_va, ch->step_ids[k], lr_rinfo, lr_exec);
        }
    } else if (best_mode == 3u) {
        (void)t22_exec_step_dm_segs(c, display, draw_ctx, layer, rinfo_arg3,
                                    display_arg2, display_arg5,
                                    local_ri_va, ch->segs, ch->seg_cnt, lr_rinfo);
    } else {
        uint32_t ptr = coarse_step_ptr;
        for (uint32_t j = ch->dm_lo; j < ch->dm_hi; j++) {
            uint32_t dm = m_ldp32(m, ptr + (j << 3));
            t22_exec_one_dm(c, layer, local_ri_va, dm);
        }
    }
}

// Execute one coarse chunk on caller core directly into its ALREADY-OPEN DisplayList.
static inline void t22_exec_coarse_chunk_into_open_dl(Cpu *c, const T22RenderSmpPool *p,
                                                      uint32_t display, uint32_t draw_ctx,
                                                      uint32_t layer, uint32_t rinfo_arg3,
                                                      uint32_t local_ri_va, uint32_t best_mode,
                                                      uint32_t chunk_idx,
                                                      uint64_t lr_rinfo, uint64_t lr_exec) {
    t22_exec_coarse_chunk_val_into_open_dl(c, &p->coarse_chunks[chunk_idx],
                                           p->coarse_step_ptr, p->display_arg2, p->display_arg5,
                                           display, draw_ctx, layer, rinfo_arg3,
                                           local_ri_va, best_mode, lr_rinfo, lr_exec);
}

// Close caller's open DisplayList WITHOUT committing it yet (returns finished non-empty DL VA or 0).
static inline ACNH_HOT uint64_t t22_close_caller_dl_no_commit(Cpu *c, uint32_t dl_pool_va,
                                                     uint32_t draw_ctx, uint32_t *io_dl_idx) {
    if (*io_dl_idx == 0xffffffffu) {
        return 0ull;
    }
    uint8_t *m = c->mem;
    c->x[0] = (uint64_t)dl_pool_va;
    c->x[1] = (uint64_t)(*io_dl_idx);
    t22_call_hle(c, hle_game_02a29d10, 0x02a29d10ull, 0x02a285ccull);
    uint64_t dl = c->x[0];
    *io_dl_idx = 0xffffffffu;
    m_st64(m, draw_ctx + 0xf0u, 0ull);
    if (dl != 0ull) {
        m_st64(m, (uint32_t)dl + 0x30u, 0ull);
        if ((m_ld8(m, (uint32_t)dl + 0x258u) & 1u) != 0u) {
            return dl;
        }
    }
    return 0ull;
}

// Execute one non-prefix coarse chunk on caller core into its own flat depth-1 DisplayList
// (`sort_key = ch->sort_key`) at fixed constant slot `slot_idx` on caller's arena.
static __attribute__((noinline, cold)) void t22_run_coarse_chunk_caller_dl(Cpu *c, T22RenderSmpPool *p, uint32_t caller_cid,
                                                  uint32_t display, uint32_t draw_ctx,
                                                  uint32_t layer, uint32_t rinfo_arg3,
                                                  uint32_t local_ri_va, uint32_t dl_name_va,
                                                  uint32_t step_name_va, uint32_t best_mode,
                                                  uint32_t chunk_idx, uint32_t slot_idx,
                                                  uint64_t lr_rinfo, uint64_t lr_exec) {
    uint8_t *m = c->mem;
    T22CoarseChunk *ch = &p->coarse_chunks[chunk_idx];
    ch->dl_va     = 0ull;
    ch->dirty_tex = 0ull;
    t22_host_store_rlx32(&ch->owner_cid, caller_cid);
    t22_host_store_rlx32(&ch->ran, 0u);

    t22_reset_draw_ctx_dl_state(m, draw_ctx);
    t22_pin_core_cmd_pos_slot(m, p->dl_pool_va, caller_cid, slot_idx);

    m_st64(m, dl_name_va   + 0x00u, p->ss_vtbl);
    m_st64(m, dl_name_va   + 0x08u, p->empty_cstr);
    m_st64(m, step_name_va + 0x00u, p->ss_vtbl);
    m_st64(m, step_name_va + 0x08u, 0x039bedb8ull); // "All"

    c->x[0] = (uint64_t)p->dl_pool_va;
    c->x[1] = (uint64_t)draw_ctx;
    c->x[2] = (uint64_t)dl_name_va;
    c->x[3] = (uint64_t)step_name_va;
    c->x[4] = (uint64_t)ch->sort_key;
    t22_call_hle(c, hle_game_02a29b80, 0x02a29b80ull, 0x02a283c8ull);
    uint32_t dl_idx = (uint32_t)c->x[0];
    if (__builtin_expect(dl_idx == 0xffffffffu, 0)) {
        return;
    }

    if (best_mode == 2u) {
        memcpy(m + local_ri_va, p->coarse_ri_snap, T22_RINFO_SIZE);
        m_st64(m, local_ri_va + 0x50u, (uint64_t)draw_ctx);
        if (m_ld64(m, local_ri_va + 0x08u) == (uint64_t)p->coarse_caller_dctx) {
            m_st64(m, local_ri_va + 0x08u, (uint64_t)draw_ctx);
        }
    }
    t22_exec_coarse_chunk_into_open_dl(c, p, display, draw_ctx, layer, rinfo_arg3,
                                       local_ri_va, best_mode, chunk_idx, lr_rinfo, lr_exec);

    uint64_t finished_dl = t22_close_caller_dl_no_commit(c, p->dl_pool_va, draw_ctx, &dl_idx);
    ch->dl_va = finished_dl;
    t22_host_store_rlx32(&ch->ran, 1u);
}

static inline uint32_t t22_step_coarse_rank_pos(const uint8_t *m, uint32_t layer,
                                                const T22ScannedStep *sc,
                                                uint32_t rank, uint32_t step_w) {
    if (rank == 0u) {
        return 0u;
    }
    if (rank >= step_w) {
        return sc->dm_count;
    }
    uint32_t seen = 0u;
    for (uint32_t j = 0u; j < sc->dm_count; j++) {
        if (t22_dm_counts_for_coarse(m, layer, sc->step_idx,
                                     m_ldp32(m, sc->step_ptr + (j << 3)))) {
            if (seen == rank) {
                return j;
            }
            seen++;
        }
    }
    return sc->dm_count;
}

// Map active-DM rank slice [act_lo .. act_hi) across 2..T22_MAX_MULTI_SEGS active stateless steps
// inside `scanned[step_lo .. step_hi)` (skipping any empty intermediate steps with n_active_dm == 0)
// into 1..T22_MAX_MULTI_SEGS contiguous step_ptr index segments (exact ascending order, zero gaps/duplicates).
static void t22_fill_nstep_dm_range(const uint8_t *m, uint32_t layer,
                                    const T22ScannedStep *scanned,
                                    uint32_t step_lo, uint32_t step_hi,
                                    uint32_t act_lo, uint32_t act_hi,
                                    uint32_t total_weight,
                                    T22StepDmSeg out_segs[T22_MAX_MULTI_SEGS],
                                    uint32_t *out_cnt) {
    uint32_t cnt  = 0u;
    uint32_t base = 0u;
    for (uint32_t s = step_lo; s < step_hi && cnt < T22_MAX_MULTI_SEGS; s++) {
        const T22ScannedStep *sc = &scanned[s];
        uint32_t w = t22_step_coarse_weight(m, layer, sc);
        if (w == 0u) {
            // Preserve any active trivial-only intermediate step in exactly ONE chunk (0-ULP exact!)
            if (sc->step_enabled && sc->step_ptr != 0u && sc->n_active_dm > 0u &&
                ((base < total_weight && act_lo <= base && base < act_hi) ||
                 (base == total_weight && act_hi == total_weight))) {
                out_segs[cnt].step_idx = sc->step_idx;
                out_segs[cnt].step_ptr = sc->step_ptr;
                out_segs[cnt].dm_lo    = 0u;
                out_segs[cnt].dm_hi    = sc->dm_count;
                cnt++;
            }
            continue;
        }
        uint32_t next_base = base + w;
        if (act_lo < next_base && act_hi > base) {
            uint32_t lo_s  = (act_lo > base) ? (act_lo - base) : 0u;
            uint32_t hi_s  = (act_hi < next_base) ? (act_hi - base) : w;
            uint32_t dm_lo = t22_step_coarse_rank_pos(m, layer, sc, lo_s, w);
            uint32_t dm_hi = t22_step_coarse_rank_pos(m, layer, sc, hi_s, w);
            if (dm_lo < dm_hi) {
                out_segs[cnt].step_idx = sc->step_idx;
                out_segs[cnt].step_ptr = sc->step_ptr;
                out_segs[cnt].dm_lo    = dm_lo;
                out_segs[cnt].dm_hi    = dm_hi;
                cnt++;
            }
        }
        base = next_base;
    }
    *out_cnt = cnt;
}

// Partition a heavy coarse run into `want_chunks` (2..T22_MAX_COARSE_CHUNKS) balanced non-empty
// flat chunks in `p->coarse_chunks[0..n-1]`, assigning strictly monotonic sort_keys `base_key+1+ci`.
// When `small_first_chunk` is true (n_helpers == 0 at t=0 -> Core 1 starting solo waiting for
// Core 2 / Core 0 to finish Large#1 / Middle / GX2), front-loads Chunk 0 to 1 active unit so
// Core 1 polls for late-joining helpers after just 1 DrawMethod/step (zero extra DLs if none join!).
static uint32_t t22_build_coarse_chunks(const uint8_t *m, T22RenderSmpPool *p, uint32_t layer,
                                        const T22ScannedStep *scanned, uint32_t best_mode,
                                        uint32_t best_weight, uint32_t best_run_lo,
                                        uint32_t best_run_hi, uint32_t best_step_k,
                                        uint32_t best_dm_lo, uint32_t best_dm_hi,
                                        uint32_t base_key, uint32_t want_chunks,
                                        bool small_first_chunk) {
    if (want_chunks > T22_MAX_COARSE_CHUNKS) {
        want_chunks = T22_MAX_COARSE_CHUNKS;
    }
    if (want_chunks < 2u) {
        return 0u;
    }
    uint32_t n_chunks = 0u;
    if (best_mode == 1u) {
        uint32_t cur_lo  = best_run_lo;
        uint32_t cur_w   = 0u;
        uint32_t w0      = 0u;
        for (uint32_t ci = 0u; ci < want_chunks && cur_lo < best_run_hi; ci++) {
            uint32_t rem_chunks = want_chunks - ci;
            uint32_t target_w;
            if (small_first_chunk && ci == 0u) {
                target_w = 1u;
            } else if (small_first_chunk && want_chunks > 1u) {
                uint32_t rem_w = (best_weight > w0) ? (best_weight - w0) : 0u;
                target_w = w0 + (ci * rem_w) / (want_chunks - 1u);
            } else {
                target_w = ((ci + 1u) * best_weight) / want_chunks;
            }
            uint32_t cut        = cur_lo;
            if (rem_chunks == 1u) {
                cut = best_run_hi;
            } else {
                uint32_t chunk_act = 0u;
                while (cut < best_run_hi) {
                    uint32_t sw = t22_step_coarse_weight(m, layer, &scanned[cut]);
                    if (sw > 0u) {
                        cur_w += sw;
                        chunk_act++;
                    }
                    cut++;
                    // Leave at least (rem_chunks - 1) steps for remaining chunks
                    uint32_t rem_steps = best_run_hi - cut;
                    if (chunk_act > 0u && (cur_w >= target_w || rem_steps < rem_chunks)) {
                        break;
                    }
                }
            }
            if (ci == 0u) {
                w0 = cur_w;
            }
            if (cut <= cur_lo) {
                break;
            }
            T22CoarseChunk *ch = &p->coarse_chunks[n_chunks];
            ch->sort_key  = base_key + 1u + n_chunks;
            ch->dm_lo     = 0u;
            ch->dm_hi     = 0u;
            ch->seg_cnt   = 0u;
            ch->step_cnt  = cut - cur_lo;
            for (uint32_t k = 0u; k < ch->step_cnt; k++) {
                ch->step_ids[k] = scanned[cur_lo + k].step_idx;
            }
            ch->ran       = 0u;
            ch->owner_cid = 0xffffffffu;
            ch->dl_va     = 0ull;
            ch->dirty_tex = 0ull;
            n_chunks++;
            cur_lo = cut;
        }
    } else if (best_mode == 3u) {
        if (want_chunks > best_weight) {
            want_chunks = best_weight;
        }
        bool probe = small_first_chunk && (best_weight > want_chunks);
        for (uint32_t ci = 0u; ci < want_chunks; ci++) {
            uint32_t act_lo, act_hi;
            if (probe) {
                if (ci == 0u) {
                    act_lo = 0u;
                    act_hi = 1u;
                } else {
                    uint32_t rem_w = best_weight - 1u;
                    uint32_t rem_c = want_chunks - 1u;
                    act_lo = 1u + ((ci - 1u) * rem_w) / rem_c;
                    act_hi = 1u + (ci * rem_w) / rem_c;
                }
            } else {
                act_lo = (ci * best_weight) / want_chunks;
                act_hi = ((ci + 1u) * best_weight) / want_chunks;
            }
            if (act_hi <= act_lo) {
                continue;
            }
            T22CoarseChunk *ch = &p->coarse_chunks[n_chunks];
            ch->sort_key  = base_key + 1u + n_chunks;
            ch->dm_lo     = 0u;
            ch->dm_hi     = 0u;
            ch->step_cnt  = 0u;
            t22_fill_nstep_dm_range(m, layer, scanned, best_run_lo, best_run_hi,
                                    act_lo, act_hi, best_weight, ch->segs, &ch->seg_cnt);
            if (ch->seg_cnt == 0u) {
                continue;
            }
            ch->ran       = 0u;
            ch->owner_cid = 0xffffffffu;
            ch->dl_va     = 0ull;
            ch->dirty_tex = 0ull;
            n_chunks++;
        }
    } else {
        uint32_t ptr      = scanned[best_step_k].step_ptr;
        uint32_t step_idx = scanned[best_step_k].step_idx;
        uint32_t cur_lo   = best_dm_lo;
        uint32_t cur_act  = 0u;
        bool     probe    = small_first_chunk && (best_weight > want_chunks);
        for (uint32_t ci = 0u; ci < want_chunks && cur_lo < best_dm_hi; ci++) {
            uint32_t rem_chunks = want_chunks - ci;
            uint32_t target_act;
            if (probe) {
                target_act = (ci == 0u)
                    ? 1u
                    : (1u + (ci * (best_weight - 1u)) / (want_chunks - 1u));
            } else {
                target_act = ((ci + 1u) * best_weight) / want_chunks;
            }
            uint32_t cut        = cur_lo;
            if (rem_chunks == 1u) {
                cut = best_dm_hi;
            } else {
                uint32_t chunk_act = 0u;
                while (cut < best_dm_hi) {
                    if (t22_dm_counts_for_coarse(m, layer, step_idx,
                                                 m_ldp32(m, ptr + (cut << 3)))) {
                        cur_act++;
                        chunk_act++;
                    }
                    cut++;
                    if (chunk_act > 0u && cur_act >= target_act) {
                        break;
                    }
                }
            }
            if (cut <= cur_lo) {
                break;
            }
            T22CoarseChunk *ch = &p->coarse_chunks[n_chunks];
            ch->sort_key  = base_key + 1u + n_chunks;
            ch->dm_lo     = cur_lo;
            ch->dm_hi     = cut;
            ch->step_cnt  = 0u;
            ch->seg_cnt   = 0u;
            ch->ran       = 0u;
            ch->owner_cid = 0xffffffffu;
            ch->dl_va     = 0ull;
            ch->dirty_tex = 0ull;
            n_chunks++;
            cur_lo = cut;
        }
    }
    return n_chunks;
}

typedef struct T22CoarseCand {
    uint32_t mode;          // 0=none, 1=multi-step, 2=intra-step DM run, 3=flattened 2..3-step DM run
    uint32_t weight;        // active DMs in run
    uint32_t run_act_steps; // active steps in run
    uint32_t step_lo;       // inclusive scanned[] index
    uint32_t step_hi;       // exclusive scanned[] index
    uint32_t run_mid;       // balanced 2-way split index for mode 1
    uint32_t step_k;        // scanned[] index (step_lo for mode 1/3; step index for mode 2)
    uint32_t dm_lo;         // for mode 2: inclusive DM index
    uint32_t dm_mid;        // for mode 2: balanced 2-way DM split index
    uint32_t dm_hi;         // for mode 2: exclusive DM index
} T22CoarseCand;

static inline bool t22_coarse_cand_overlaps(const T22CoarseCand *a, const T22CoarseCand *b) {
    if (a == NULL || b == NULL || a->mode == 0u || b->mode == 0u) {
        return false;
    }
    if (a->step_hi <= b->step_lo || b->step_hi <= a->step_lo) {
        return false;
    }
    if (a->mode == 2u && b->mode == 2u && a->step_k == b->step_k) {
        return !(a->dm_hi <= b->dm_lo || b->dm_hi <= a->dm_lo);
    }
    return true;
}

static inline bool t22_coarse_cand_overlaps_any(const T22CoarseCand *probe,
                                                const T22CoarseCand *excludes,
                                                uint32_t n_excludes) {
    for (uint32_t i = 0u; i < n_excludes; i++) {
        if (t22_coarse_cand_overlaps(probe, &excludes[i])) {
            return true;
        }
    }
    return false;
}

// Find the heaviest coarse split candidate in `scanned[0..n_scanned)` disjoint from `excludes[0..n_excludes)`.
static void t22_find_best_coarse_cand(const uint8_t *m, uint32_t layer,
                                      const T22ScannedStep *scanned, uint32_t n_scanned,
                                      const T22CoarseCand *excludes, uint32_t n_excludes,
                                      T22CoarseCand *out) {
    memset(out, 0, sizeof(*out));
    uint32_t min_dms = g_t22_coarse_min_dms;
    if (rt_is_real_wiiu() && min_dms > 2u) {
        min_dms = 2u;
    }
    if (min_dms < 2u) {
        min_dms = 2u;
    }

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
                uint32_t sw = t22_step_coarse_weight(m, layer, &scanned[r_end]);
                if (sw > 0u) {
                    s_act++;
                    w_sum += sw;
                }
                r_end++;
            }
            if (s_act >= 2u && w_sum >= min_dms && w_sum > out->weight) {
                T22CoarseCand probe;
                memset(&probe, 0, sizeof(probe));
                probe.mode    = 1u;
                probe.step_lo = k;
                probe.step_hi = r_end;
                if (!t22_coarse_cand_overlaps_any(&probe, excludes, n_excludes)) {
                    uint32_t pct_2w = rt_is_real_wiiu() ? 50u : 40u;
                    uint32_t target = (w_sum * pct_2w + 50u) / 100u;
                    if (target < 1u) target = 1u;
                    if (target >= w_sum) target = w_sum - 1u;
                    uint32_t prefix = 0u;
                    uint32_t cut    = k + 1u;
                    uint32_t best_d = 0xffffffffu;
                    for (uint32_t s = k; s + 1u < r_end; s++) {
                        prefix += t22_step_coarse_weight(m, layer, &scanned[s]);
                        uint32_t rem = w_sum - prefix;
                        if (prefix > 0u && rem > 0u) {
                            uint32_t diff = (prefix >= target) ? (prefix - target) : (target - prefix);
                            if (diff < best_d) {
                                best_d = diff;
                                cut    = s + 1u;
                            }
                        }
                    }
                    out->mode          = 1u;
                    out->weight        = w_sum;
                    out->run_act_steps = s_act;
                    out->step_lo       = k;
                    out->run_mid       = cut;
                    out->step_hi       = r_end;
                    out->step_k        = k;
                }
            }
            k = r_end;
        }
    }

    // Candidate B: Contiguous stateless DrawMethod runs inside ANY step (including mixed Layer3D!)
    for (uint32_t k = 0u; k < n_scanned; k++) {
        const T22ScannedStep *sc = &scanned[k];
        if (!sc->step_enabled || sc->step_ptr == 0u || sc->max_stateless_run < min_dms ||
            sc->max_stateless_run <= out->weight) {
            continue;
        }
        bool step_blocked = false;
        for (uint32_t ei = 0u; ei < n_excludes; ei++) {
            if (excludes[ei].mode != 0u && excludes[ei].mode != 2u &&
                k >= excludes[ei].step_lo && k < excludes[ei].step_hi) {
                step_blocked = true;
                break;
            }
        }
        if (step_blocked) {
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
                if (t22_dm_counts_for_coarse(m, layer, sc->step_idx, dm2)) {
                    act_cnt++;
                }
                r_hi++;
            }
            if (act_cnt >= min_dms && act_cnt > out->weight) {
                T22CoarseCand probe;
                memset(&probe, 0, sizeof(probe));
                probe.mode    = 2u;
                probe.step_lo = k;
                probe.step_hi = k + 1u;
                probe.step_k  = k;
                probe.dm_lo   = j;
                probe.dm_hi   = r_hi;
                if (!t22_coarse_cand_overlaps_any(&probe, excludes, n_excludes)) {
                    uint32_t pct_2w = rt_is_real_wiiu() ? 50u : 40u;
                    uint32_t target = (act_cnt * pct_2w + 50u) / 100u;
                    if (target < 1u) target = 1u;
                    if (target >= act_cnt) target = act_cnt - 1u;
                    uint32_t cur    = 0u;
                    uint32_t mid    = j;
                    while (mid < r_hi && cur < target) {
                        uint32_t dm2 = m_ldp32(m, ptr + (mid << 3));
                        if (t22_dm_counts_for_coarse(m, layer, sc->step_idx, dm2)) {
                            cur++;
                        }
                        mid++;
                    }
                    if (mid > j && mid < r_hi) {
                        out->mode          = 2u;
                        out->weight        = act_cnt;
                        out->run_act_steps = 1u;
                        out->step_lo       = k;
                        out->step_hi       = k + 1u;
                        out->step_k        = k;
                        out->dm_lo         = j;
                        out->dm_mid        = mid;
                        out->dm_hi         = r_hi;
                    }
                }
            }
            j = r_hi;
        }
    }

    // Blocker 1 / Root Cause A fix: when the chosen run is a 2-active-step (>= 3 active DMs)
    // or 3-active-step (>= 4 active DMs, e.g. Island bm=1, bw=6, bact=3) stateless run,
    // flatten the active DrawMethods across those 2..3 steps (mode 3) so BOTH 3-way (can_3way_work)
    // AND up to 6-chunk dynamic late-join (max_lj_chunks) unlock instead of capping at bact!
    if (out->mode == 1u &&
        ((out->run_act_steps == 2u && out->weight >= 3u) ||
         (out->run_act_steps == 3u && out->weight >= 4u))) {
        uint32_t first_k = out->step_hi;
        uint32_t last_k  = out->step_hi;
        uint32_t act_cnt = 0u;
        for (uint32_t s = out->step_lo; s < out->step_hi; s++) {
            if (t22_step_coarse_weight(m, layer, &scanned[s]) > 0u) {
                if (first_k == out->step_hi) {
                    first_k = s;
                }
                last_k = s;
                act_cnt++;
            }
        }
        uint32_t any_act_in_span = 0u;
        if (act_cnt >= 2u && first_k < last_k && last_k < out->step_hi) {
            for (uint32_t s = first_k; s <= last_k; s++) {
                if (scanned[s].step_enabled && scanned[s].n_active_dm > 0u) {
                    any_act_in_span++;
                }
            }
        }
        if (act_cnt >= 2u && any_act_in_span <= T22_MAX_MULTI_SEGS &&
            first_k < last_k && last_k < out->step_hi) {
            out->mode    = 3u;
            out->step_lo = first_k;
            out->step_hi = last_k + 1u;
            out->step_k  = first_k;
        }
    }
}

// Execute a single coarse split candidate (2-way, P3 3-way, W32 late-join multi-chunk, or
// seamless serial fallback) starting inside the caller's already-open DisplayList `*io_dl_all`
// (sort_key = `*io_sort_key`), advancing `*io_sort_key`, `*io_caller_slot`, and `*io_helper_slot`
// whenever `*io_dl_all` is split and replaced with a trailing `dl_tail` at a fixed constant origin.
static ACNH_HOT void t22_exec_one_coarse_split(Cpu *c, uint32_t caller_cid,
                                               uint32_t display, uint32_t draw_ctx,
                                               uint32_t layer, uint32_t flags,
                                               uint32_t rinfo_arg3, uint32_t dl_pool_va,
                                               uint32_t dflags0, uint32_t local_ri_va,
                                               uint32_t dl_name_va, uint32_t step_name_va,
                                               uint64_t lr_rinfo, uint64_t lr_exec,
                                               const T22ScannedStep *scanned,
                                               const T22CoarseCand *cand,
                                               bool need_tail_dl,
                                               uint32_t *io_dl_all, uint32_t *io_sort_key,
                                               uint32_t *io_caller_slot, uint32_t *io_helper_slot,
                                               uint32_t *io_prev_sz) {
    uint8_t *m = c->mem;
    uint32_t best_mode          = cand->mode;
    uint32_t best_weight        = cand->weight;
    uint32_t best_run_act_steps = cand->run_act_steps;
    uint32_t best_run_lo        = cand->step_lo;
    uint32_t best_run_mid       = cand->run_mid;
    uint32_t best_run_hi        = cand->step_hi;
    uint32_t best_step_k        = cand->step_k;
    uint32_t best_dm_lo         = cand->dm_lo;
    uint32_t best_dm_mid        = cand->dm_mid;
    uint32_t best_dm_hi         = cand->dm_hi;
    uint32_t cur_key            = *io_sort_key;

    // Per-split fanout_lock (W71): acquire ONLY around this coarse split rather than holding across
    // the entire Layer3D scan + serial barriers so concurrent Large #0 (Core 1) + Large #1 (Core 2)
    // layers both share idle Core 0 (!g_gx2_replaying) across their splits without starving each other!
    // Audit #3 & pool guard: if fanout_lock is busy, any helper is still quarantined, caller has no
    // open DL, or a 2nd split would crowd caller's command arena (>= 87.5%), run serially WITHOUT
    // modifying any s_t22_pool job descriptors!
    // Reap completed Core-2 DepthShadow non-blockingly before claiming coarse helpers!
    t22_poll_reap_depth_shadow_c2(c);
    // Wave Q13: After tail-steal unlocks, allow Core 1 to reclaim w2/w1 for Step 5+ once dormant!
    uint32_t tail_unlk = (caller_cid == 0u) ? t22_host_load_rlx32(&s_t22_pool.tail_unlocked) : 0u;
    bool tail_blocks = (tail_unlk != 0u) &&
                       !t22_tail_helper_ready(m, 2u) &&
                       !(t22_gx2_busy() == 0u && t22_tail_helper_ready(m, 1u));
    bool main_l3d_blocks = (caller_cid != 0u &&
                            t22_host_load_rlx32(&s_t22_pool.main_l3d_active) != 0u) ||
                           tail_blocks;
    // Wave R2 + Wave T (Real Wii U): Strictly bound newly unlocked coarse DM splits (weight < Cemu default)
    // to <= T22_R2_MAX_EXTRA_DLS_PER_FRAME (12 extra DLs/frame <= T22_FIXED_SLOT_CAP=24) -> 0 extra MEM2!
    const bool is_r2_coarse_unlock =
        rt_is_real_wiiu() && (best_weight < g_t22_coarse_min_dms);
    uint32_t tail_dl_cost = need_tail_dl ? 1u : 0u;
    bool r2_precheck_ok = !is_r2_coarse_unlock ||
                          (t22_host_load_rlx32(&s_t22_pool.r2_frame_extra_dls) +
                           (1u + tail_dl_cost) <= T22_R2_MAX_EXTRA_DLS_PER_FRAME);
    bool has_lock  = !main_l3d_blocks &&
                     r2_precheck_ok &&
                     (*io_dl_all != 0xffffffffu) &&
                     (*io_caller_slot < T22_FIXED_SLOT_CAP) &&
                     (*io_helper_slot < T22_FIXED_SLOT_CAP) &&
                     (t22_host_cas32(&s_t22_pool.fanout_lock, 0u, 1u) != 0u);
    bool can_split = has_lock &&
                     (t22_reap_quarantined_helpers(&s_t22_pool) == 0u);
    uint32_t r2_rem_dls = T22_R2_MAX_EXTRA_DLS_PER_FRAME;
    if (can_split && is_r2_coarse_unlock) {
        uint32_t r2_used = t22_host_load_rlx32(&s_t22_pool.r2_frame_extra_dls);
        r2_rem_dls = (r2_used < T22_R2_MAX_EXTRA_DLS_PER_FRAME)
                   ? (T22_R2_MAX_EXTRA_DLS_PER_FRAME - r2_used)
                   : 0u;
        if (r2_rem_dls < (1u + tail_dl_cost)) {
            can_split = false;
        }
    }
    if (can_split && dl_pool_va != 0u && caller_cid < T22_HELPER_COUNT) {
        uint32_t c_arena = dl_pool_va + caller_cid * 0x28u;
        uint32_t c_pos   = m_ld32(m, c_arena + 0x98u);
        uint32_t c_cap   = m_ld32(m, c_arena + 0x9cu);
        if (t22_cmd_arena_is_full(c_pos, c_cap)) {
            can_split = false;
        }
    }

    // Verify pool headroom & claim 1 (2-way) or 2 (P3 3-way when draws >= 800 & Core 0 idle!)
    uint32_t dl_cap        = m_ld32(m, dl_pool_va + 0x100u);
    uint32_t arr_cap       = m_ld32(m, display + 0xc2cu);
    uint32_t dl_used       = m_ld32_relaxed(m, dl_pool_va + 0x80u);
    uint32_t arr_used      = m_ld32_relaxed(m, display + 0xc28u);
    bool     r2_ok_2way    = !is_r2_coarse_unlock || (r2_rem_dls >= (1u + tail_dl_cost));
    bool     r2_ok_3way    = !is_r2_coarse_unlock || (r2_rem_dls >= (2u + tail_dl_cost));
    bool     ok_room_2way  = can_split && r2_ok_2way &&
                             (dl_cap == 0u || (dl_used + 18u <= dl_cap)) &&
                             (arr_cap == 0u || (arr_used + 10u <= arr_cap));
    bool     ok_room_3way  = can_split && r2_ok_3way &&
                             (dl_cap == 0u || (dl_used + 20u <= dl_cap)) &&
                             (arr_cap == 0u || (arr_used + 12u <= arr_cap));
    bool     can_3way_work = (best_mode == 1u) ? (best_run_act_steps >= 3u && best_weight >= 3u)
                                               : (best_weight >= 3u);
    uint32_t want_helpers  = 0u;
    if (ok_room_3way && can_3way_work && g_nvn_last_frame_draws >= g_t22_coarse_3way_min_draws) {
        want_helpers = 2u;
    } else if (ok_room_2way) {
        want_helpers = 1u;
    }
    // Note: Keep want_helpers == 2u even if t22_gx2_replaying() != 0 at t=0!
    // t22_claim_coarse_helpers() already skips Core 0 (sw_core=1) while g_gx2_replaying != 0
    // AND claims Core 0 immediately whenever Core 2 is busy on Large #1 and !g_gx2_replaying!

    uint32_t helper_cids[2] = { 0xffffffffu, 0xffffffffu };
    uint32_t n_helpers      = t22_claim_coarse_helpers(m, caller_cid, dl_pool_va,
                                                       want_helpers, helper_cids, true);

    // W32/W71 Dynamic Late-Join Multi-Chunk Path:
    // If ANY target helper is still busy finishing Large #1 / Middle / Small layers (or Core 0 is
    // finishing GX2 replay) at best_step_k (`n_helpers < want_helpers`), partition the heavy run
    // into up to 6 flat depth-1 work-stealing chunks (front-loading Chunk 0 = 1 active unit when
    // n_helpers == 0 so Core 0 / Core 2 late-join after just 1 DrawMethod/step!) while keeping
    // 100% deterministic chunk 0..N-1 commit order, fixed slot origins, +0x108 merge, and quarantine!
    uint32_t max_lj_chunks = T22_MAX_COARSE_CHUNKS;
    if (is_r2_coarse_unlock) {
        uint32_t max_r2_chunks = (r2_ok_3way && want_helpers >= 2u) ? 3u : 2u;
        if (max_lj_chunks > max_r2_chunks) {
            max_lj_chunks = max_r2_chunks;
        }
    }
    uint32_t max_lj_units  = (best_mode == 1u) ? best_run_act_steps : best_weight;
    if (max_lj_chunks > max_lj_units) {
        max_lj_chunks = max_lj_units;
    }
    bool ok_room_lj = can_split &&
                      ((*io_caller_slot + 2u) <= T22_FIXED_SLOT_CAP) &&
                      ((*io_helper_slot + 2u) <= T22_FIXED_SLOT_CAP) &&
                      (dl_cap == 0u || (dl_used + max_lj_chunks + 16u <= dl_cap)) &&
                      (arr_cap == 0u || (arr_used + max_lj_chunks + 8u <= arr_cap));
    int late_join_done = 0;

    if (n_helpers < want_helpers && want_helpers > 0u && max_lj_chunks >= 2u && ok_room_lj) {
        T22RenderSmpPool *p = &s_t22_pool;
        bool small_first = (n_helpers == 0u && max_lj_units > max_lj_chunks);
        uint32_t n_chunks = t22_build_coarse_chunks(m, p, layer, scanned, best_mode, best_weight,
                                                    best_run_lo, best_run_hi, best_step_k,
                                                    best_dm_lo, best_dm_hi, cur_key, max_lj_chunks,
                                                    small_first);
        if (n_chunks >= 2u) {
            uint32_t empty_ptr  = m_ldp32(m, 0x042d07a8u);
            uint32_t slot_ptr   = m_ldp32(m, 0x042d2198u);
            p->mem                = m;
            p->fpcr               = c->fpcr;
            p->display_va         = display;
            p->layer_va           = layer;
            p->dl_pool_va         = dl_pool_va;
            p->flags              = flags;
            p->rinfo_arg3         = rinfo_arg3;
            p->display_arg2       = (uint32_t)m_ld8(m, display + 0x08u);
            p->display_arg5       = (dflags0 >> 3) & 1u;
            p->ss_vtbl            = m_ld64(m, 0x042d0668u) + 0x10ull;
            p->empty_cstr         = m_ld64(m, empty_ptr + 0x08u);
            p->caller_tp_va       = (c->tpidrro != 0ull) ? m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u) : 0u;
            p->sead_core_slot     = (slot_ptr != 0u) ? m_ld32(m, slot_ptr) : 0xffffffffu;
            p->coarse_caller_dctx = draw_ctx;
            p->coarse_n_chunks    = n_chunks;
            p->coarse_slot_base   = *io_helper_slot;
            p->helper_slots_used[0] = 0u;
            p->helper_slots_used[1] = 0u;
            p->helper_slots_used[2] = 0u;
            t22_host_store_rlx32(&p->coarse_next_chunk, 1u); // Chunk 0 reserved for Caller in dl_all!
            memcpy(p->draw_ctx_snap, m + draw_ctx, T22_DRAW_CTX_SNAP_SIZE);

            if (best_mode == 1u) {
                p->rinfo_override_rb = 0ull;
                p->job_mode          = T22_JOB_COARSE_CHUNK_STEPS;
            } else if (best_mode == 3u) {
                p->rinfo_override_rb = 0ull;
                p->job_mode          = T22_JOB_COARSE_CHUNK_MULTI_DMS;
            } else {
                p->coarse_step_idx   = scanned[best_step_k].step_idx;
                p->coarse_step_ptr   = scanned[best_step_k].step_ptr;
                p->rinfo_override_rb = m_ld64(m, local_ri_va + 0x18u);
                memcpy(p->coarse_ri_snap, m + local_ri_va, T22_RINFO_SIZE);
                p->job_mode          = T22_JOB_COARSE_CHUNK_DMS;
            }

            // Wave Q5 (A2 Bug 3): Hold in_layer_fanout refcount across the ENTIRE wave until AFTER join!
            t22_host_fetch_add_rlx32(&p->in_layer_fanout, 1u);
            int lf_held = 1;

            uint32_t active_helpers_mask = 0u;
            uint32_t helper_want_gen[T22_HELPER_COUNT] = { 0u, 0u, 0u };
            int      counted_split = 0;
            int      counted_3way  = 0;

            // Wake any helper(s) ALREADY dormant at t=0 onto chunks 1..N-1 immediately!
            if (n_helpers > 0u) {
                if (best_mode == 1u) p->stat_step_waves++;
                else                 p->stat_dm_waves++;
                p->stat_fanouts++;
                p->stat_coarse_splits++;
                counted_split = 1;
                for (uint32_t hi = 0u; hi < n_helpers; hi++) {
                    uint32_t cid     = helper_cids[hi];
                    T22HelperSlot *h = &p->helpers[cid];
                    uint32_t wg      = h->work_gen + 1u;
                    active_helpers_mask |= (1u << cid);
                    helper_want_gen[cid] = wg;
                    t22_wake_helper(h, wg);
                }
            }

            // Caller executes Chunk 0 directly in already-open dl_all (`cur_key`)!
            t22_exec_coarse_chunk_into_open_dl(c, p, display, draw_ctx, layer, rinfo_arg3,
                                               local_ri_va, best_mode, 0u, lr_rinfo, lr_exec);
            t22_host_store_rlx32(&p->coarse_chunks[0].owner_cid, caller_cid);
            t22_host_store_rlx32(&p->coarse_chunks[0].ran, 2u); // 2 = embedded in dl_all

            uint32_t caller_dl_all_open = 1u;
            uint32_t caller_prefix_hi   = 1u;
            uint32_t caller_slot_idx    = *io_caller_slot;
            uint64_t dl_a_saved         = 0ull;
            uint32_t c_open_dl          = 0xffffffffu;
            uint32_t c_open_fci         = 0u;
            uint32_t c_open_nci         = 0xffffffffu;

            for (;;) {
                // Dynamic late-join check: between chunks, check if Core 2 or idle Core 0
                // just finished its small Middle/Small layers and became dormant!
                uint32_t cur_nh    = t22_popcount3(active_helpers_mask);
                uint32_t peek_next = t22_host_load_rlx32(&p->coarse_next_chunk);
                if (cur_nh < want_helpers && peek_next < n_chunks) {
                    uint32_t rem_chunks = n_chunks - peek_next;
                    uint32_t max_new    = want_helpers - cur_nh;
                    if (max_new > rem_chunks) {
                        max_new = rem_chunks;
                    }
                    uint32_t new_cids[2] = { 0xffffffffu, 0xffffffffu };
                    uint32_t n_new = t22_claim_coarse_helpers(m, caller_cid, dl_pool_va,
                                                              max_new, new_cids, false);
                    if (n_new > 0u) {
                        // Refresh snapshot ONLY before the very first helper is woken (zero race!)
                        if (active_helpers_mask == 0u) {
                            memcpy(p->draw_ctx_snap, m + draw_ctx, T22_DRAW_CTX_SNAP_SIZE);
                            if (best_mode == 2u) {
                                memcpy(p->coarse_ri_snap, m + local_ri_va, T22_RINFO_SIZE);
                            }
                            if (!counted_split) {
                                if (best_mode == 1u) p->stat_step_waves++;
                                else                 p->stat_dm_waves++;
                                p->stat_fanouts++;
                                p->stat_coarse_splits++;
                                counted_split = 1;
                            }
                        }
                        p->stat_coarse_late_joins += n_new;
                        for (uint32_t nh = 0u; nh < n_new; nh++) {
                            uint32_t ncid    = new_cids[nh];
                            T22HelperSlot *h = &p->helpers[ncid];
                            uint32_t wg      = h->work_gen + 1u;
                            active_helpers_mask |= (1u << ncid);
                            helper_want_gen[ncid] = wg;
                            t22_wake_helper(h, wg);
                        }
                        if (t22_popcount3(active_helpers_mask) >= 2u && !counted_3way) {
                            p->stat_coarse_3way_splits++;
                            counted_3way = 1;
                        }
                        if (n_new >= rem_chunks) {
                            // Yield remaining chunk(s) to the freshly-woken helper(s)!
                            break;
                        }
                    }
                }

                uint32_t ci = t22_host_fetch_add_rlx32(&p->coarse_next_chunk, 1u);
                if (ci >= n_chunks) {
                    break;
                }

                if (caller_dl_all_open && ci == caller_prefix_hi) {
                    // If zero helpers joined and this is the final chunk, snapshot the chunk
                    // onto the stack BEFORE releasing fanout_lock, re-arm active_coarse so any
                    // nested 0x02af1670 can split sub-pass, execute purely from the local copy,
                    // and BREAK immediately (NEVER touch s_t22_pool after unlocking fanout_lock!).
                    if (active_helpers_mask == 0u && (ci + 1u) >= n_chunks && has_lock) {
                        T22CoarseChunk local_ch = p->coarse_chunks[ci];
                        uint32_t local_step_ptr = p->coarse_step_ptr;
                        uint32_t local_arg2     = p->display_arg2;
                        uint32_t local_arg5     = p->display_arg5;
                        if (lf_held) {
                            t22_host_fetch_add_rlx32(&p->in_layer_fanout, 0xffffffffu);
                            lf_held = 0;
                        }
                        t22_host_store_rel32(&s_t22_pool.fanout_lock, 0u);
                        has_lock = false;
                        int rearmed_ac = 0;
                        if (caller_cid < T22_HELPER_COUNT) {
                            s_t22_pool.active_coarse[caller_cid].owner_cpu = (uintptr_t)c;
                            rearmed_ac = 1;
                        }
                        t22_exec_coarse_chunk_val_into_open_dl(c, &local_ch, local_step_ptr,
                                                               local_arg2, local_arg5,
                                                               display, draw_ctx, layer, rinfo_arg3,
                                                               local_ri_va, best_mode,
                                                               lr_rinfo, lr_exec);
                        if (rearmed_ac) {
                            s_t22_pool.active_coarse[caller_cid].owner_cpu = 0u;
                        }
                        caller_prefix_hi = ci + 1u;
                        break;
                    }
                    // Contiguous prefix still uninterrupted by helpers -> keep writing into dl_all!
                    t22_exec_coarse_chunk_into_open_dl(c, p, display, draw_ctx, layer, rinfo_arg3,
                                                       local_ri_va, best_mode, ci, lr_rinfo, lr_exec);
                    t22_host_store_rlx32(&p->coarse_chunks[ci].owner_cid, caller_cid);
                    t22_host_store_rlx32(&p->coarse_chunks[ci].ran, 2u);
                    caller_prefix_hi = ci + 1u;
                } else {
                    if (caller_dl_all_open) {
                        dl_a_saved = t22_close_caller_dl_no_commit(c, dl_pool_va, draw_ctx, io_dl_all);
                        caller_dl_all_open = 0u;
                    }
                    T22CoarseChunk *ch = &p->coarse_chunks[ci];
                    ch->dl_va     = 0ull;
                    ch->dirty_tex = 0ull;
                    t22_host_store_rlx32(&ch->owner_cid, caller_cid);
                    t22_host_store_rlx32(&ch->ran, 0u);
                    if (c_open_dl != 0xffffffffu && ci == c_open_nci) {
                        // Persistent caller DL hit: consecutive chunk fuses directly into c_open_dl!
                        if (best_mode == 2u) {
                            memcpy(m + local_ri_va, p->coarse_ri_snap, T22_RINFO_SIZE);
                            m_st64(m, local_ri_va + 0x50u, (uint64_t)draw_ctx);
                            if (m_ld64(m, local_ri_va + 0x08u) == (uint64_t)p->coarse_caller_dctx) {
                                m_st64(m, local_ri_va + 0x08u, (uint64_t)draw_ctx);
                            }
                        }
                        t22_exec_coarse_chunk_into_open_dl(c, p, display, draw_ctx, layer, rinfo_arg3,
                                                           local_ri_va, best_mode, ci, lr_rinfo, lr_exec);
                        t22_host_store_rlx32(&ch->ran, 2u);
                        c_open_nci = ci + 1u;
                    } else {
                        if (c_open_dl != 0xffffffffu) {
                            uint64_t fdl = t22_close_caller_dl_no_commit(c, dl_pool_va, draw_ctx, &c_open_dl);
                            p->coarse_chunks[c_open_fci].dl_va = fdl;
                            t22_host_store_rlx32(&p->coarse_chunks[c_open_fci].ran, 1u);
                        }
                        t22_reset_draw_ctx_dl_state(m, draw_ctx);
                        t22_pin_core_cmd_pos_slot(m, dl_pool_va, caller_cid, caller_slot_idx++);
                        m_st64(m, dl_name_va   + 0x00u, p->ss_vtbl);
                        m_st64(m, dl_name_va   + 0x08u, p->empty_cstr);
                        m_st64(m, step_name_va + 0x00u, p->ss_vtbl);
                        m_st64(m, step_name_va + 0x08u, 0x039bedb8ull);
                        c->x[0] = (uint64_t)dl_pool_va;
                        c->x[1] = (uint64_t)draw_ctx;
                        c->x[2] = (uint64_t)dl_name_va;
                        c->x[3] = (uint64_t)step_name_va;
                        c->x[4] = (uint64_t)ch->sort_key;
                        t22_call_hle(c, hle_game_02a29b80, 0x02a29b80ull, 0x02a283c8ull);
                        uint32_t ndl = (uint32_t)c->x[0];
                        if (ndl != 0xffffffffu) {
                            c_open_dl  = ndl;
                            c_open_fci = ci;
                            c_open_nci = ci + 1u;
                            if (best_mode == 2u) {
                                memcpy(m + local_ri_va, p->coarse_ri_snap, T22_RINFO_SIZE);
                                m_st64(m, local_ri_va + 0x50u, (uint64_t)draw_ctx);
                                if (m_ld64(m, local_ri_va + 0x08u) == (uint64_t)p->coarse_caller_dctx) {
                                    m_st64(m, local_ri_va + 0x08u, (uint64_t)draw_ctx);
                                }
                            }
                            t22_exec_coarse_chunk_into_open_dl(c, p, display, draw_ctx, layer, rinfo_arg3,
                                                               local_ri_va, best_mode, ci, lr_rinfo, lr_exec);
                        }
                    }
                }
            }

            if (c_open_dl != 0xffffffffu) {
                uint64_t fdl = t22_close_caller_dl_no_commit(c, dl_pool_va, draw_ctx, &c_open_dl);
                p->coarse_chunks[c_open_fci].dl_va = fdl;
                t22_host_store_rlx32(&p->coarse_chunks[c_open_fci].ran, 1u);
            }

            if (active_helpers_mask != 0u) {
                // Join all helpers woken during this run (Audit #3 quarantine on timeout!)
                uint32_t timed_out_mask = 0u;
                uint32_t max_h_slots    = 1u;
                for (uint32_t cid = 0u; cid < T22_HELPER_COUNT; cid++) {
                    if ((active_helpers_mask & (1u << cid)) != 0u) {
                        T22HelperSlot *h = &p->helpers[cid];
                        if (t22_wait_helper_done(p, h, helper_want_gen[cid])) {
                            t22_host_fetch_and32(&p->core_active_mask, ~(1u << cid));
                            if (p->helper_slots_used[cid] > max_h_slots) {
                                max_h_slots = p->helper_slots_used[cid];
                            }
                        } else {
                            t22_quarantine_helper(p, h, helper_want_gen[cid]);
                            timed_out_mask |= (1u << cid);
                        }
                    }
                }
                __atomic_thread_fence(__ATOMIC_ACQUIRE);

                // Wave Q5 (A2 Bug 3): Decrement in_layer_fanout ONLY AFTER helpers joined!
                if (lf_held) {
                    t22_host_fetch_add_rlx32(&p->in_layer_fanout, 0xffffffffu);
                    lf_held = 0;
                }

                // Snapshot chunk status ONCE post-acquire (0 per-chunk barriers on normal path!)
                uint32_t ch_ran[T22_MAX_COARSE_CHUNKS];
                uint32_t ch_ocid[T22_MAX_COARSE_CHUNKS];
                for (uint32_t ci = caller_prefix_hi; ci < n_chunks; ci++) {
                    T22CoarseChunk *ch = &p->coarse_chunks[ci];
                    ch_ran[ci]  = (timed_out_mask == 0u)
                                ? t22_host_load_rlx32(&ch->ran)
                                : t22_host_load_acq32(&ch->ran);
                    ch_ocid[ci] = t22_host_load_rlx32(&ch->owner_cid);
                }

                // OR-merge mDirtyTextureBitmask (+0x108) from all completed helper chunks!
                for (uint32_t ci = caller_prefix_hi; ci < n_chunks; ci++) {
                    uint32_t ocid = ch_ocid[ci];
                    if (ch_ran[ci] == 1u && ocid != caller_cid &&
                        (ocid >= T22_HELPER_COUNT || (timed_out_mask & (1u << ocid)) == 0u)) {
                        uint64_t dt = p->coarse_chunks[ci].dirty_tex;
                        if (dt != 0ull) {
                            m_st64(m, draw_ctx + 0x108u, m_ld64(m, draw_ctx + 0x108u) | dt);
                        }
                    }
                }

                // Check if any trailing chunk actually requires closing dl_all (non-empty DL or fallback);
                // if all helper chunks completed with empty DLs, keep dl_all open (0 beginDL/endDL churn!).
                bool any_tail_work = (timed_out_mask != 0u);
                if (!any_tail_work) {
                    for (uint32_t ci = caller_prefix_hi; ci < n_chunks; ci++) {
                        uint32_t r = ch_ran[ci];
                        if (r == 0u || (r == 1u && p->coarse_chunks[ci].dl_va != 0ull)) {
                            any_tail_work = true;
                            break;
                        }
                    }
                }

                if (caller_dl_all_open && !any_tail_work) {
                    *io_helper_slot += max_h_slots;
                } else {
                    // Close dl_all if still open (covers chunks 0..caller_prefix_hi-1 at cur_key)
                    if (caller_dl_all_open) {
                        dl_a_saved = t22_close_caller_dl_no_commit(c, dl_pool_va, draw_ctx, io_dl_all);
                        caller_dl_all_open = 0u;
                    }
                    if (dl_a_saved != 0ull) {
                        *io_prev_sz += m_ld32(m, (uint32_t)dl_a_saved + 0x24u);
                        t22_commit_dl_ordered(c, display, layer, dl_a_saved);
                    }

                    // Commit chunks caller_prefix_hi .. n_chunks-1 in EXACT ascending order!
                    uint32_t r2_lj_opened = 0u;
                    for (uint32_t ci = caller_prefix_hi; ci < n_chunks; ci++) {
                        T22CoarseChunk *ch = &p->coarse_chunks[ci];
                        uint32_t r    = ch_ran[ci];
                        uint32_t ocid = ch_ocid[ci];
                        if (ocid < T22_HELPER_COUNT && (timed_out_mask & (1u << ocid)) != 0u) {
                            // Quarantined timed-out helper -> NEVER re-run in-flight chunk concurrently!
                            t22_host_fetch_add_rlx32(&p->stat_serial_fb, 1u);
                            continue;
                        }
                        if (r == 0u) {
                            if (timed_out_mask != 0u) {
                                t22_host_fetch_add_rlx32(&p->stat_serial_fb, 1u);
                                continue;
                            }
                            // Clean helper DL-alloc failure -> run chunk serially at its exact sort_key!
                            t22_host_fetch_add_rlx32(&p->stat_serial_fb, 1u);
                            t22_run_coarse_chunk_caller_dl(c, p, caller_cid, display, draw_ctx, layer,
                                                           rinfo_arg3, local_ri_va, dl_name_va, step_name_va,
                                                           best_mode, ci, caller_slot_idx++, lr_rinfo, lr_exec);
                            r = t22_host_load_rlx32(&ch->ran);
                        }
                        if (r == 1u && ch->dl_va != 0ull) {
                            *io_prev_sz += m_ld32(m, (uint32_t)ch->dl_va + 0x24u);
                            t22_commit_dl_ordered(c, display, layer, ch->dl_va);
                            r2_lj_opened++;
                        }
                    }

                    // Wave Q11 (Cut #4B): Open dl_tail ONLY when trailing DMs/steps or postDraw need a DL!
                    uint32_t tail_key = cur_key + 1u + n_chunks;
                    if (need_tail_dl) {
                        t22_coarse_open_tail_dl_slot(c, p, caller_cid, dl_pool_va, draw_ctx,
                                                     dl_name_va, step_name_va, tail_key, best_mode,
                                                     local_ri_va, caller_slot_idx++, io_dl_all);
                        if (*io_dl_all != 0xffffffffu) {
                            r2_lj_opened++;
                        }
                    } else {
                        t22_reset_draw_ctx_dl_state(m, draw_ctx);
                    }
                    if (is_r2_coarse_unlock && r2_lj_opened != 0u) {
                        t22_host_fetch_add_rlx32(&s_t22_pool.r2_frame_extra_dls, r2_lj_opened);
                    }
                    *io_sort_key    = tail_key;
                    *io_caller_slot = caller_slot_idx;
                    *io_helper_slot += max_h_slots;
                }
            }
            if (lf_held) {
                t22_host_fetch_add_rlx32(&p->in_layer_fanout, 0xffffffffu);
            }
            late_join_done = 1;
        }
    }

    // Compute balanced 2-way or 3-way slice bounds [lo_a..hi_a), [lo_b..hi_b), [lo_c..hi_c)
    uint32_t     slice_lo[3]      = { 0u, 0u, 0u };
    uint32_t     slice_hi[3]      = { 0u, 0u, 0u };
    T22StepDmSeg slice_segs[3][T22_MAX_MULTI_SEGS];
    uint32_t     slice_seg_cnt[3] = { 0u, 0u, 0u };
    if (!late_join_done && n_helpers == 2u) {
        // Wave T A3: On Real Wii U Espresso (Core 1 2 MiB L2 vs Core 0/2 512 KiB L2), rebalance
        // static 3-way splits to 36%/32%/32% (cut1=36%, cut2=68%) so Core 1 never stalls waiting
        // on slower 512 KiB helpers; preserve Cemu/host empirical 24%/38%/38% sweet spot!
        const uint32_t pct1_3w = rt_is_real_wiiu() ? 36u : 24u;
        const uint32_t pct2_3w = rt_is_real_wiiu() ? 68u : 62u;
        if (best_mode == 1u) {
            uint32_t target1  = (best_weight * pct1_3w + 50u) / 100u;
            if (target1 < 1u) target1 = 1u;
            uint32_t cut1     = 0u;
            uint32_t best_d1  = 0xffffffffu;
            uint32_t pref1    = 0u;
            uint32_t pref1_at = 0u;
            uint32_t act_so   = 0u;
            for (uint32_t s = best_run_lo; s + 2u < best_run_hi; s++) {
                uint32_t sw = t22_step_coarse_weight(m, layer, &scanned[s]);
                if (sw > 0u) {
                    act_so++;
                    pref1 += sw;
                }
                uint32_t rem_act = best_run_act_steps - act_so;
                if (pref1 > 0u && rem_act >= 2u) {
                    uint32_t d = (pref1 >= target1) ? (pref1 - target1) : (target1 - pref1);
                    if (d < best_d1) {
                        best_d1  = d;
                        cut1     = s + 1u;
                        pref1_at = pref1;
                    }
                }
            }
            uint32_t rem_w   = best_weight - pref1_at;
            uint32_t target2 = rem_w >> 1;
            if (target2 < 1u) target2 = 1u;
            uint32_t cut2    = 0u;
            uint32_t best_d2 = 0xffffffffu;
            uint32_t pref2   = 0u;
            if (cut1 > best_run_lo && cut1 + 1u < best_run_hi) {
                for (uint32_t s = cut1; s + 1u < best_run_hi; s++) {
                    pref2 += t22_step_coarse_weight(m, layer, &scanned[s]);
                    uint32_t rem2 = rem_w - pref2;
                    if (pref2 > 0u && rem2 > 0u) {
                        uint32_t d = (pref2 >= target2) ? (pref2 - target2) : (target2 - pref2);
                        if (d < best_d2) {
                            best_d2 = d;
                            cut2    = s + 1u;
                        }
                    }
                }
            }
            if (cut1 > best_run_lo && cut2 > cut1 && cut2 < best_run_hi) {
                slice_lo[0] = best_run_lo; slice_hi[0] = cut1;
                slice_lo[1] = cut1;        slice_hi[1] = cut2;
                slice_lo[2] = cut2;        slice_hi[2] = best_run_hi;
            } else {
                // Could not form 3 non-empty step slices -> release 2nd helper and drop to 2-way!
                t22_host_fetch_and32(&s_t22_pool.core_active_mask, ~(1u << helper_cids[1]));
                n_helpers = 1u;
            }
        } else if (best_mode == 3u) {
            uint32_t t1 = (best_weight * pct1_3w + 50u) / 100u;
            if (t1 < 1u) t1 = 1u;
            if (best_weight >= 3u && t1 + 2u > best_weight) t1 = best_weight - 2u;
            uint32_t t2 = (best_weight * pct2_3w + 50u) / 100u;
            if (t2 <= t1) t2 = t1 + 1u;
            if (best_weight >= 3u && t2 >= best_weight) t2 = best_weight - 1u;
            t22_fill_nstep_dm_range(m, layer, scanned, best_run_lo, best_run_hi,
                                    0u, t1, best_weight, slice_segs[0], &slice_seg_cnt[0]);
            t22_fill_nstep_dm_range(m, layer, scanned, best_run_lo, best_run_hi,
                                    t1, t2, best_weight, slice_segs[1], &slice_seg_cnt[1]);
            t22_fill_nstep_dm_range(m, layer, scanned, best_run_lo, best_run_hi,
                                    t2, best_weight, best_weight, slice_segs[2], &slice_seg_cnt[2]);
            if (slice_seg_cnt[0] == 0u || slice_seg_cnt[1] == 0u || slice_seg_cnt[2] == 0u) {
                t22_host_fetch_and32(&s_t22_pool.core_active_mask, ~(1u << helper_cids[1]));
                n_helpers = 1u;
            }
        } else {
            uint32_t ptr      = scanned[best_step_k].step_ptr;
            uint32_t step_idx = scanned[best_step_k].step_idx;
            uint32_t target1  = (best_weight * pct1_3w + 50u) / 100u;
            if (target1 < 1u) target1 = 1u;
            if (best_weight >= 3u && target1 + 2u > best_weight) target1 = best_weight - 2u;
            uint32_t target2 = (best_weight * pct2_3w + 50u) / 100u;
            if (target2 <= target1) target2 = target1 + 1u;
            if (best_weight >= 3u && target2 >= best_weight) target2 = best_weight - 1u;
            uint32_t cur_act = 0u;
            uint32_t cut1    = best_dm_lo;
            while (cut1 < best_dm_hi && cur_act < target1) {
                if (t22_dm_counts_for_coarse(m, layer, step_idx, m_ldp32(m, ptr + (cut1 << 3)))) {
                    cur_act++;
                }
                cut1++;
            }
            uint32_t cut2 = cut1;
            while (cut2 < best_dm_hi && cur_act < target2) {
                if (t22_dm_counts_for_coarse(m, layer, step_idx, m_ldp32(m, ptr + (cut2 << 3)))) {
                    cur_act++;
                }
                cut2++;
            }
            if (cut1 > best_dm_lo && cut2 > cut1 && cut2 < best_dm_hi) {
                slice_lo[0] = best_dm_lo; slice_hi[0] = cut1;
                slice_lo[1] = cut1;       slice_hi[1] = cut2;
                slice_lo[2] = cut2;       slice_hi[2] = best_dm_hi;
            } else {
                t22_host_fetch_and32(&s_t22_pool.core_active_mask, ~(1u << helper_cids[1]));
                n_helpers = 1u;
            }
        }
    }
    if (!late_join_done && n_helpers == 1u) {
        if (best_mode == 1u) {
            slice_lo[0] = best_run_lo;  slice_hi[0] = best_run_mid;
            slice_lo[1] = best_run_mid; slice_hi[1] = best_run_hi;
        } else if (best_mode == 3u) {
            uint32_t pct_2w = rt_is_real_wiiu() ? 50u : 40u;
            uint32_t t1 = (best_weight * pct_2w + 50u) / 100u;
            if (t1 < 1u) t1 = 1u;
            if (t1 >= best_weight) t1 = best_weight - 1u;
            t22_fill_nstep_dm_range(m, layer, scanned, best_run_lo, best_run_hi,
                                    0u, t1, best_weight, slice_segs[0], &slice_seg_cnt[0]);
            t22_fill_nstep_dm_range(m, layer, scanned, best_run_lo, best_run_hi,
                                    t1, best_weight, best_weight, slice_segs[1], &slice_seg_cnt[1]);
        } else {
            slice_lo[0] = best_dm_lo;   slice_hi[0] = best_dm_mid;
            slice_lo[1] = best_dm_mid;  slice_hi[1] = best_dm_hi;
        }
    }

    if (!late_join_done && n_helpers > 0u) {
        T22RenderSmpPool *p = &s_t22_pool;
        uint32_t empty_ptr  = m_ldp32(m, 0x042d07a8u);
        uint32_t slot_ptr   = m_ldp32(m, 0x042d2198u);

        p->mem                = m;
        p->fpcr               = c->fpcr;
        p->display_va         = display;
        p->layer_va           = layer;
        p->dl_pool_va         = dl_pool_va;
        p->flags              = flags;
        p->rinfo_arg3         = rinfo_arg3;
        p->display_arg2       = (uint32_t)m_ld8(m, display + 0x08u);
        p->display_arg5       = (dflags0 >> 3) & 1u;
        p->ss_vtbl            = m_ld64(m, 0x042d0668u) + 0x10ull;
        p->empty_cstr         = m_ld64(m, empty_ptr + 0x08u);
        p->caller_tp_va       = (c->tpidrro != 0ull) ? m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u) : 0u;
        p->sead_core_slot     = (slot_ptr != 0u) ? m_ld32(m, slot_ptr) : 0xffffffffu;
        p->coarse_caller_dctx = draw_ctx;
        p->coarse_slot_base   = *io_helper_slot;
        memcpy(p->draw_ctx_snap, m + draw_ctx, T22_DRAW_CTX_SNAP_SIZE);

        if (best_mode == 1u) {
            p->rinfo_override_rb = 0ull;
            p->job_mode          = T22_JOB_COARSE_STEPS;
            p->stat_step_waves++;
        } else if (best_mode == 3u) {
            p->rinfo_override_rb = 0ull;
            p->job_mode          = T22_JOB_COARSE_MULTI_DMS;
            p->stat_dm_waves++;
        } else {
            p->coarse_step_idx   = scanned[best_step_k].step_idx;
            p->coarse_step_ptr   = scanned[best_step_k].step_ptr;
            p->rinfo_override_rb = m_ld64(m, local_ri_va + 0x18u);
            memcpy(p->coarse_ri_snap, m + local_ri_va, T22_RINFO_SIZE);
            p->job_mode          = T22_JOB_COARSE_DMS;
            p->stat_dm_waves++;
        }

        for (uint32_t hi = 0u; hi < n_helpers; hi++) {
            uint32_t cid       = helper_cids[hi];
            T22CoarseSlice *sl = &p->coarse_slices[cid];
            sl->sort_key       = cur_key + 1u + hi;
            sl->ran            = 0u;
            sl->dl_va          = 0ull;
            sl->dirty_tex      = 0ull;
            if (best_mode == 1u) {
                uint32_t h_lo  = slice_lo[hi + 1u];
                uint32_t h_hi  = slice_hi[hi + 1u];
                uint32_t h_cnt = h_hi - h_lo;
                for (uint32_t k = 0u; k < h_cnt; k++) {
                    sl->step_ids[k] = scanned[h_lo + k].step_idx;
                }
                sl->step_cnt = h_cnt;
                sl->seg_cnt  = 0u;
                sl->dm_lo    = 0u;
                sl->dm_hi    = 0u;
            } else if (best_mode == 3u) {
                sl->step_cnt = 0u;
                sl->dm_lo    = 0u;
                sl->dm_hi    = 0u;
                sl->seg_cnt  = slice_seg_cnt[hi + 1u];
                for (uint32_t si = 0u; si < sl->seg_cnt; si++) {
                    sl->segs[si] = slice_segs[hi + 1u][si];
                }
            } else {
                sl->step_cnt = 0u;
                sl->seg_cnt  = 0u;
                sl->dm_lo    = slice_lo[hi + 1u];
                sl->dm_hi    = slice_hi[hi + 1u];
            }
        }

        p->n_tasks = n_helpers;
        p->stat_fanouts++;
        p->stat_coarse_splits++;
        if (n_helpers == 2u) {
            p->stat_coarse_3way_splits++;
        }

        // Wake claimed helper core(s) (Core 2 for 2-way; Core 2 + Core 0 for 3-way!)
        t22_host_fetch_add_rlx32(&p->in_layer_fanout, 1u);
        uint32_t want_gen[2] = { 0u, 0u };
        for (uint32_t hi = 0u; hi < n_helpers; hi++) {
            T22HelperSlot *h = &p->helpers[helper_cids[hi]];
            uint32_t wg      = h->work_gen + 1u;
            want_gen[hi]     = wg;
            t22_wake_helper(h, wg);
        }

        // CONCURRENTLY on Caller Core: execute Slice A directly into ALREADY-OPEN dl_all!
        if (best_mode == 1u) {
            for (uint32_t k = slice_lo[0]; k < slice_hi[0]; k++) {
                t22_exec_step_into_open_dl(c, display, draw_ctx, layer, rinfo_arg3,
                                           local_ri_va, scanned[k].step_idx, lr_rinfo, lr_exec);
            }
        } else if (best_mode == 3u) {
            (void)t22_exec_step_dm_segs(c, display, draw_ctx, layer, rinfo_arg3,
                                        p->display_arg2, p->display_arg5,
                                        local_ri_va, slice_segs[0], slice_seg_cnt[0], lr_rinfo);
        } else {
            uint32_t ptr = scanned[best_step_k].step_ptr;
            for (uint32_t j = slice_lo[0]; j < slice_hi[0]; j++) {
                uint32_t dm = m_ldp32(m, ptr + (j << 3));
                t22_exec_one_dm(c, layer, local_ri_va, dm);
            }
        }

        // Wait for all claimed helper cores (bounded timeout; Audit #3 quarantine on timeout!)
        int h_ok[2]  = { 1, 1 };
        int h_ran[2] = { 0, 0 };
        for (uint32_t hi = 0u; hi < n_helpers; hi++) {
            uint32_t cid     = helper_cids[hi];
            T22HelperSlot *h = &p->helpers[cid];
            h_ok[hi] = t22_wait_helper_done(p, h, want_gen[hi]);
            if (h_ok[hi]) {
                t22_host_fetch_and32(&p->core_active_mask, ~(1u << cid));
                h_ran[hi] = (p->coarse_slices[cid].ran != 0u) ? 1 : 0;
            } else {
                // Audit #3: QUARANTINE timed-out helper!
                // NEVER clear core_active_mask bit `cid` and NEVER re-run its slice concurrently!
                t22_quarantine_helper(p, h, want_gen[hi]);
                h_ran[hi] = 0;
            }
        }
        t22_host_fetch_add_rlx32(&p->in_layer_fanout, 0xffffffffu);

        // OR-merge mDirtyTextureBitmask (+0x108) from ALL helpers that completed & ran!
        for (uint32_t hi = 0u; hi < n_helpers; hi++) {
            if (h_ok[hi] && h_ran[hi]) {
                uint64_t dt = p->coarse_slices[helper_cids[hi]].dirty_tex;
                if (dt != 0ull) {
                    m_st64(m, draw_ctx + 0x108u, m_ld64(m, draw_ctx + 0x108u) | dt);
                }
            }
        }

        // Commit Slice A (`cur_key`), Slice B (`cur_key+1`), Slice C (`cur_key+2`) in EXACT
        // deterministic order, seamlessly running any DL-alloc-failed (h_ok && !h_ran) slice
        // serially while NEVER re-running any timed-out/quarantined (!h_ok) slice concurrently!
        uint32_t tail_key    = cur_key + 1u + n_helpers;
        int      dl_a_closed = 0;
        uint32_t r2_st_opened = 0u;
        for (uint32_t hi = 0u; hi < n_helpers; hi++) {
            uint32_t cid = helper_cids[hi];
            if (!h_ok[hi]) {
                // Helper timed out & quarantined -> do NOT re-run in-flight slice concurrently!
                t22_host_fetch_add_rlx32(&p->stat_serial_fb, 1u);
                continue;
            }
            if (!h_ran[hi]) {
                // Helper completed cleanly with DL alloc failure (pool full) -> run slice serially!
                t22_host_fetch_add_rlx32(&p->stat_serial_fb, 1u);
                if (dl_a_closed && *io_dl_all == 0xffffffffu) {
                    t22_coarse_open_tail_dl_slot(c, p, caller_cid, dl_pool_va, draw_ctx,
                                                 dl_name_va, step_name_va, tail_key, best_mode,
                                                 local_ri_va, (*io_caller_slot)++, io_dl_all);
                    if (*io_dl_all != 0xffffffffu) {
                        r2_st_opened++;
                    }
                }
                if (best_mode == 1u) {
                    for (uint32_t k = slice_lo[hi + 1u]; k < slice_hi[hi + 1u]; k++) {
                        t22_exec_step_into_open_dl(c, display, draw_ctx, layer, rinfo_arg3,
                                                   local_ri_va, scanned[k].step_idx, lr_rinfo, lr_exec);
                    }
                } else if (best_mode == 3u) {
                    (void)t22_exec_step_dm_segs(c, display, draw_ctx, layer, rinfo_arg3,
                                                p->display_arg2, p->display_arg5,
                                                local_ri_va, slice_segs[hi + 1u],
                                                slice_seg_cnt[hi + 1u], lr_rinfo);
                } else {
                    uint32_t ptr = scanned[best_step_k].step_ptr;
                    for (uint32_t j = slice_lo[hi + 1u]; j < slice_hi[hi + 1u]; j++) {
                        uint32_t dm = m_ldp32(m, ptr + (j << 3));
                        t22_exec_one_dm(c, layer, local_ri_va, dm);
                    }
                }
                continue;
            }
            uint64_t helper_dl = p->coarse_slices[cid].dl_va;
            if (helper_dl != 0ull) {
                if (!dl_a_closed) {
                    // 1. Close & commit dl_all (cur_key) on caller core FIRST!
                    c->x[0] = (uint64_t)dl_pool_va;
                    c->x[1] = (uint64_t)(*io_dl_all);
                    t22_call_hle(c, hle_game_02a29d10, 0x02a29d10ull, 0x02a285ccull);
                    uint64_t dl_a = c->x[0];
                    *io_dl_all = 0xffffffffu;
                    m_st64(m, draw_ctx + 0xf0u, 0ull);
                    if (dl_a != 0ull) {
                        m_st64(m, (uint32_t)dl_a + 0x30u, 0ull);
                        if ((m_ld8(m, (uint32_t)dl_a + 0x258u) & 1u) != 0u) {
                            *io_prev_sz += m_ld32(m, (uint32_t)dl_a + 0x24u);
                            t22_commit_dl_ordered(c, display, layer, dl_a);
                        }
                    }
                    dl_a_closed = 1;
                }
                // 2. Commit helper_dl (`cur_key + 1 + hi`) in exact deterministic order!
                *io_prev_sz += m_ld32(m, (uint32_t)helper_dl + 0x24u);
                t22_commit_dl_ordered(c, display, layer, helper_dl);
                r2_st_opened++;
            }
        }
        // 3. If dl_all was closed & dl_tail not yet opened, open ONE dl_tail (`tail_key`)
        //    ONLY when trailing DMs/steps or postDraw actually need a DL (Wave Q11 Cut #4B)!
        if (dl_a_closed) {
            if (*io_dl_all == 0xffffffffu) {
                if (need_tail_dl) {
                    t22_coarse_open_tail_dl_slot(c, p, caller_cid, dl_pool_va, draw_ctx,
                                                 dl_name_va, step_name_va, tail_key, best_mode,
                                                 local_ri_va, (*io_caller_slot)++, io_dl_all);
                    if (*io_dl_all != 0xffffffffu) {
                        r2_st_opened++;
                    }
                } else {
                    t22_reset_draw_ctx_dl_state(m, draw_ctx);
                }
            }
            if (is_r2_coarse_unlock && r2_st_opened != 0u) {
                t22_host_fetch_add_rlx32(&s_t22_pool.r2_frame_extra_dls, r2_st_opened);
            }
            *io_sort_key = tail_key;
            (*io_helper_slot)++;
        }
    } else if (!late_join_done) {
        // No eligible helper idle -> release fanout_lock immediately and execute split range
        // serially in stock single dl_all (re-arming active_coarse for any nested 0x02af1670)!
        if (has_lock) {
            t22_host_store_rel32(&s_t22_pool.fanout_lock, 0u);
            has_lock = false;
        }
        int rearmed_ac = 0;
        if (caller_cid < T22_HELPER_COUNT) {
            s_t22_pool.active_coarse[caller_cid].owner_cpu = (uintptr_t)c;
            rearmed_ac = 1;
        }
        if (best_mode == 1u || best_mode == 3u) {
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
        if (rearmed_ac) {
            s_t22_pool.active_coarse[caller_cid].owner_cpu = 0u;
        }
    }

    if (has_lock) {
        t22_host_store_rel32(&s_t22_pool.fanout_lock, 0u);
    }
}

// ============================================================================
// Sub-Pass Parallel ModelScene::draw (0x02adea80) Coordinator
//   Called from t23_gsys.c (hle_game_02af1670) on heavy GBuffer / ZPrePass /
//   Opa+AlphaMask / Silhouette passes while inside t22_try_coarse_2way_all_dl:
//     - Strict callee whitelist (0x02ae7b10 ModelNw::draw + 0x02adba50 ->
//       0x01667700 FieldMap::draw): any non-whitelisted items stay 100% serial
//       on the caller core in exact original order.
//     - Pre-mutates shared elem+0x409, scene+0x0d, and dirty lazy fog UBOs
//       (0x02adf3e0) ONCE on caller core BEFORE waking any helper -> 100% TSan-clean.
//     - Mid-Pass Dynamic Half-Split Late-Join: when Core 2 is busy at t=0
//       (the 96% Island case while Core 2 drains Large #1 + Middle layers),
//       Core 1 executes small batches (~16..40 shapes) directly into its
//       already-open dl_all and polls Core 2 / idle Core 0 between batches.
//       The instant a helper becomes dormant, Core 1 splits the entire
//       remaining safe range 50/50 (or 33/33/33 for 3-way) into ONE flat
//       depth-1 DisplayList per helper at fixed constant slot origins
//       ({4/8, 5/8, 6/8, 7/8} -> +0.0 MiB MEM2 overflow leak!), merges +0x108,
//       and commits in exact ascending sort_key order.
//     - Returns 1 if this function executed the entire 0x02adea80 pass, 0 for
//       seamless fallback to stock hle_game_02adea80().
// ============================================================================

static inline bool t22_va_in_arena(uint64_t va, uint64_t len, uint64_t arena_hi) {
    return (va >= (uint64_t)GUEST_LO && len <= arena_hi && va <= arena_hi - len);
}

// Wave Q8 (Cut A2): Returns parallel weight (0 = NOT parallel-safe / leave serial for standalone
// t22_try_active_list_smp; 1 = ModelNw::draw 0x02ae7b10; 1 + est_nodes/4 = small <=32-tile
// 0x02adba50 FieldMap 0x01667700 or WorldField 0x01760550 bucket!).
// Bounded OffsetList visibility counter for FieldMap (flag_off=0x18) & WorldField (flag_off=0x28):
// avoids shattering runs[] into serial chunks when a bucket has high raw mCount (> 64) before
// frustum/bit6 (0x40) or shadow/bit7 (0x80) culling while still leaving truly huge (> 128 visible)
// buckets standalone for t22_try_active_list_smp!
static inline uint32_t t22_offset_list_eff_nodes(const uint8_t *m, uint32_t lv, uint64_t first,
                                                 uint32_t lc, uint32_t flag_off, uint8_t vis_mask,
                                                 uint32_t rem_budget, uint64_t arena_hi) {
    if (lc == 0u) {
        return 0xffffffffu;
    }
    if (vis_mask == 0u) {
        return (lc <= rem_budget) ? lc : 0xffffffffu;
    }
    if (lc <= 32u) {
        return (lc <= rem_budget) ? lc : 0xffffffffu;
    }
    if (lc > 512u) {
        return 0xffffffffu;
    }
    int32_t list_off_i = (int32_t)m_ld32(m, lv + 0x14u);
    if (list_off_i < 0 || list_off_i > 0x1000) {
        return 0xffffffffu;
    }
    uint64_t list_off = (uint64_t)(uint32_t)list_off_i;
    if ((uint64_t)lv < list_off || first < list_off) {
        return 0xffffffffu;
    }
    uint64_t end_elem = (uint64_t)lv - list_off;
    uint64_t scan     = first - list_off;
    uint64_t req_len  = list_off + 0x10ull;
    if ((uint64_t)flag_off + 1ull > req_len) {
        req_len = (uint64_t)flag_off + 1ull;
    }
    uint32_t vis   = 0u;
    uint32_t steps = 0u;
    while (scan != end_elem && steps < lc) {
        if (!t22_va_in_arena(scan, req_len, arena_hi)) {
            return 0xffffffffu;
        }
        uint32_t n32 = (uint32_t)scan;
        if ((m_ld8(m, n32 + flag_off) & vis_mask) != 0u) {
            if (++vis > rem_budget) {
                return 0xffffffffu;
            }
        }
        uint64_t nxt = m_ld64(m, (uint32_t)(scan + list_off) + 8u);
        if (nxt < list_off) {
            return 0xffffffffu;
        }
        scan = nxt - list_off;
        steps++;
    }
    return vis;
}

static inline uint32_t t22_model_item_parallel_weight(const uint8_t *m, uint32_t model,
                                                      uint32_t pass_idx) {
    if (__builtin_expect(model == 0u, 0)) {
        return 0u;
    }
    uint32_t vt = m_ldp32(m, model);
    if (__builtin_expect(vt == 0u, 0)) {
        return 0u;
    }
    uint64_t draw_fn = m_ld64(m, vt + 0x68u);
    if (__builtin_expect(draw_fn == 0x02ae7b10ull, 1)) {
        return 1u;
    }
    if (draw_fn != 0x02adba50ull) {
        return 0u;
    }
    // Verify 0x02adba50 callback object: cb_obj = *(u64*)(model + 0x278) + 8, vfn = *(*(u64*)cb_obj)
    // (proven exact from hle_game_02adba50 in t14_gfx.c:877-888).
    uint64_t arena_hi = (g_guest_arena_size != 0u)
                      ? ((uint64_t)GUEST_LO + (uint64_t)g_guest_arena_size)
                      : 0x40000000ull;
    if (!t22_va_in_arena((uint64_t)model, 0x280ull, arena_hi)) {
        return 0u;
    }
    uint64_t cb_base = m_ld64(m, model + 0x278u);
    if (!t22_va_in_arena(cb_base, 0x10ull, arena_hi)) {
        return 0u;
    }
    uint32_t cb_obj  = (uint32_t)cb_base + 8u;
    uint64_t cb_vt64 = m_ld64(m, cb_obj);
    if (!t22_va_in_arena(cb_vt64, 0x08ull, arena_hi)) {
        return 0u;
    }
    uint64_t vfn = m_ld64(m, (uint32_t)cb_vt64);
    if (vfn != 0x01667700ull && vfn != 0x01760550ull) {
        return 0u;
    }

    uint64_t obj64 = m_ld64(m, model + 0x08u);
    if (!t22_va_in_arena(obj64, 0x78ull, arena_hi)) {
        return 0u;
    }
    uint64_t res64 = m_ld64(m, (uint32_t)obj64 + 0x70u);
    if (!t22_va_in_arena(res64, 0x08ull, arena_hi)) {
        return 0u;
    }
    int32_t w22 = (int32_t)m_ld32(m, (uint32_t)res64 + 0x04u);

    const uint32_t max_est_nodes = 128u;
    const uint8_t  vis_mask      = (pass_idx < 3u) ? 0x40u : ((pass_idx == 9u) ? 0x80u : 0u);
    uint32_t est_nodes = 0u;
    if (vfn == 0x01667700ull) {
        // FieldMap::draw (t13_fld.c:1038-1124): active OffsetLists at x21+0x20/0x38/0x50 (+0x68 for pass 13..14)
        if (!t22_va_in_arena((uint64_t)cb_obj, 0x498ull, arena_hi)) {
            return 0u;
        }
        uint32_t cnt488 = m_ld32(m, cb_obj + 0x488u);
        uint64_t arr490 = m_ld64(m, cb_obj + 0x490u);
        uint64_t x21_64 = ((uint32_t)w22 < cnt488)
                        ? (arr490 + (uint64_t)((int64_t)w22 * 0x4a8ll))
                        : arr490;
        if (!t22_va_in_arena(x21_64, 0x80ull, arena_hi)) {
            return 0u;
        }
        uint32_t x21     = (uint32_t)x21_64;
        uint32_t li0     = (pass_idx == 0x0eu) ? 3u : 0u;
        uint32_t n_lists = (((pass_idx - 0xdu) & 0xffu) <= 1u) ? 4u : 3u;
        for (uint32_t li = li0; li < n_lists; li++) {
            uint32_t lv    = x21 + 0x20u + li * 0x18u;
            uint64_t first = m_ld64(m, lv + 0x08u);
            if (first != (uint64_t)lv) {
                uint32_t lc  = m_ld32(m, lv + 0x10u);
                uint32_t add = t22_offset_list_eff_nodes(m, lv, first, lc, 0x18u, vis_mask,
                                                         max_est_nodes - est_nodes, arena_hi);
                if (add == 0xffffffffu) {
                    return 0u;
                }
                est_nodes += add;
            }
        }
    } else {
        // WorldField::bindAndDraw (t28_world_hot.c:2397-2462): active OffsetList at slot+0x20 (flags at +0x28)
        if (!t22_va_in_arena((uint64_t)cb_obj, 0x20ull, arena_hi)) {
            return 0u;
        }
        uint32_t cnt10  = m_ld32(m, cb_obj + 0x10u);
        uint64_t arr18  = m_ld64(m, cb_obj + 0x18u);
        uint64_t slot64 = ((uint32_t)w22 < cnt10)
                        ? (arr18 + (uint64_t)((int64_t)w22 * 0x78ll))
                        : arr18;
        if (!t22_va_in_arena(slot64, 0x38ull, arena_hi)) {
            return 0u;
        }
        uint32_t lv    = (uint32_t)slot64 + 0x20u;
        uint64_t first = m_ld64(m, lv + 0x08u);
        if (first != (uint64_t)lv) {
            uint32_t lc  = m_ld32(m, lv + 0x10u);
            uint32_t add = t22_offset_list_eff_nodes(m, lv, first, lc, 0x28u, vis_mask,
                                                     max_est_nodes, arena_hi);
            if (add == 0xffffffffu) {
                return 0u;
            }
            est_nodes = add;
        }
    }
    return 1u + (est_nodes >> 2);
}

static inline ACNH_HOT uint32_t t22_md_find_weight_cut(const uint8_t *m, uint32_t items_ptr,
                                              uint32_t lo, uint32_t hi,
                                              uint32_t mask_val, uint32_t filter_sub,
                                              uint32_t submesh, uint32_t pass_idx,
                                              uint32_t target_w, uint32_t *out_w_before) {
    uint32_t seen_w = 0u;
    for (uint32_t i = lo; i < hi; i++) {
        uint32_t item = m_ldp32(m, items_ptr + (i << 3));
        if ((mask_val & m_ld32(m, item + 0x08u)) == 0u) {
            continue;
        }
        if (filter_sub != 0u && (uint32_t)m_ld16(m, item + 0x16u) != submesh) {
            continue;
        }
        if (seen_w >= target_w) {
            if (out_w_before != NULL) {
                *out_w_before = seen_w;
            }
            return i;
        }
        uint32_t model = m_ldp32(m, item);
        uint32_t iw    = t22_model_item_parallel_weight(m, model, pass_idx);
        seen_w += (iw != 0u) ? iw : 1u;
    }
    if (out_w_before != NULL) {
        *out_w_before = seen_w;
    }
    return hi;
}

static inline uint32_t t22_md_find_last_match(const uint8_t *m, uint32_t items_ptr,
                                              uint32_t lo, uint32_t hi,
                                              uint32_t mask_val, uint32_t filter_sub,
                                              uint32_t submesh) {
    for (uint32_t i = hi; i > lo; i--) {
        uint32_t idx  = i - 1u;
        uint32_t item = m_ldp32(m, items_ptr + (idx << 3));
        if ((mask_val & m_ld32(m, item + 0x08u)) == 0u) {
            continue;
        }
        if (filter_sub != 0u && (uint32_t)m_ld16(m, item + 0x16u) != submesh) {
            continue;
        }
        return idx;
    }
    return hi;
}

static inline ACNH_HOT uint32_t t22_md_find_nth_match(const uint8_t *m, uint32_t items_ptr,
                                             uint32_t lo, uint32_t hi,
                                             uint32_t mask_val, uint32_t filter_sub,
                                             uint32_t submesh, uint32_t target_rank) {
    uint32_t seen = 0u;
    for (uint32_t i = lo; i < hi; i++) {
        uint32_t item = m_ldp32(m, items_ptr + (i << 3));
        if ((mask_val & m_ld32(m, item + 0x08u)) == 0u) {
            continue;
        }
        if (filter_sub != 0u && (uint32_t)m_ld16(m, item + 0x16u) != submesh) {
            continue;
        }
        if (seen == target_rank) {
            return i;
        }
        seen++;
    }
    return hi;
}

static inline ACNH_HOT void t22_md_open_tail_dl(Cpu *c, uint32_t caller_cid, uint32_t dl_pool_va,
                                       uint32_t draw_ctx, uint32_t dl_name_va,
                                       uint32_t step_name_va, uint64_t ss_vtbl,
                                       uint64_t empty_cstr, uint32_t tail_key,
                                       uint32_t slot_idx, uint32_t *io_dl_all) {
    uint8_t *m = c->mem;
    t22_reset_draw_ctx_midpass_dl_state(m, draw_ctx);
    t22_pin_core_cmd_pos_slot(m, dl_pool_va, caller_cid, slot_idx);
    m_st64(m, dl_name_va   + 0x00u, ss_vtbl);
    m_st64(m, dl_name_va   + 0x08u, empty_cstr);
    m_st64(m, step_name_va + 0x00u, ss_vtbl);
    m_st64(m, step_name_va + 0x08u, 0x039bedb8ull); // "All"
    c->x[0] = (uint64_t)dl_pool_va;
    c->x[1] = (uint64_t)draw_ctx;
    c->x[2] = (uint64_t)dl_name_va;
    c->x[3] = (uint64_t)step_name_va;
    c->x[4] = (uint64_t)tail_key;
    t22_call_hle(c, hle_game_02a29b80, 0x02a29b80ull, 0x02a283c8ull);
    *io_dl_all = (uint32_t)c->x[0];
}

// Acquire fanout_lock + claim 1..2 dormant helpers with fixed-slot headroom in ONE pass
// across ALL eligible cores (sw_core=2, sw_core=0, sw_core=1), checking arena headroom inline
// so a full arena on one core never blocks claiming another dormant core.
// Returns n_helpers > 0 WITH fanout_lock HELD (caller must release!), or 0 WITH lock released.
static __attribute__((noinline)) ACNH_HOT uint32_t t22_try_claim_md_helpers(
    const uint8_t *m, uint32_t caller_cid, uint32_t dl_pool_va,
    uint32_t want_helpers, uint32_t out_cids[2]) {
    out_cids[0] = 0xffffffffu;
    out_cids[1] = 0xffffffffu;
    if (want_helpers == 0u) {
        return 0u;
    }
    // Wave L/Q10/Q13: While Core 1 (caller_cid==0) owns main Layer3D, secondary cores (Core 0/2)
    // MUST NOT contend on fanout_lock or steal helpers from Large #0. Once Core 1 unlocks PostFX
    // tail-steal (tail_unlocked!=0), reclaim w2/w1 during Step 5+ Xlu/Water/Foliage ONLY after
    // t22_worker_is_dormant() proves tail-steal completed on that worker (acquire-fenced)!
    if (caller_cid != 0u && t22_host_load_rlx32(&s_t22_pool.main_l3d_active) != 0u) {
        return 0u;
    }
    uint32_t tail_unlk = (caller_cid == 0u) ? t22_host_load_rlx32(&s_t22_pool.tail_unlocked) : 0u;
    if (tail_unlk != 0u &&
        !t22_tail_helper_ready(m, 2u) &&
        !(t22_gx2_busy() == 0u && t22_tail_helper_ready(m, 1u))) {
        return 0u;
    }
    if (t22_host_cas32(&s_t22_pool.fanout_lock, 0u, 1u) == 0u) {
        return 0u;
    }
    if (t22_reap_quarantined_helpers(&s_t22_pool) != 0u) {
        t22_host_store_rel32(&s_t22_pool.fanout_lock, 0u);
        return 0u;
    }
    // Never claim sw_core==0 (Core 1 / AcnhMain). When AudRen is active and Core 0 is GX2-idle,
    // prefer un-preempted Core 0 first for 2-way while still allowing Core 2 for 3-way (dynamic
    // use_md_chunks absorbs brief prio-8 AudRen preemptions of prio-14 AcnhRndSmp2 cleanly!).
    static const uint32_t k_order_def[2] = { 2u, 1u };
    static const uint32_t k_order_aud[2] = { 1u, 2u };
    const uint32_t *order = (t22_audren_active() != 0u && t22_gx2_busy() == 0u)
                          ? k_order_aud : k_order_def;
    uint32_t in_wave = (caller_cid == 0u)
                     ? t22_host_load_rlx32(&s_t22_pool.in_draw_wave)
                     : t22_host_load_acq32(&s_t22_pool.in_draw_wave);
    uint32_t kept    = 0u;
    for (uint32_t k = 0u; k < 2u && kept < want_helpers; k++) {
        uint32_t sw_core = order[k];
        if (sw_core == caller_cid) {
            continue;
        }
        if (sw_core == 1u && t22_gx2_busy() != 0u) {
            continue;
        }
        uint32_t sw_bit = 1u << sw_core;
        uint32_t prev   = t22_host_fetch_or32(&s_t22_pool.core_active_mask, sw_bit);
        if ((prev & sw_bit) != 0u) {
            continue;
        }
        uint32_t w = s_t22_pool.wm_workers[sw_core];
        if ((((in_wave | tail_unlk) != 0u) && !t22_worker_is_dormant(m, w)) ||
            (tail_unlk != 0u && w == 0u) ||
            !t22_md_helper_arena_ok(m, dl_pool_va, sw_core)) {
            t22_host_fetch_and32(&s_t22_pool.core_active_mask, ~sw_bit);
            continue;
        }
        out_cids[kept++] = sw_core;
    }
    if (kept == 0u) {
        t22_host_store_rel32(&s_t22_pool.fanout_lock, 0u);
    }
    return kept;
}

// Non-blocking second-pass check (with fanout_lock ALREADY held and 1 helper claimed) to pick up
// a second dormant core (sw_core=2 or sw_core=1) if it became dormant right as helper #1 was claimed.
static __attribute__((noinline)) ACNH_HOT uint32_t t22_try_claim_second_md_helper(
    const uint8_t *m, uint32_t caller_cid, uint32_t dl_pool_va,
    uint32_t already_cid) {
    uint32_t tail_unlk = (caller_cid == 0u) ? t22_host_load_rlx32(&s_t22_pool.tail_unlocked) : 0u;
    static const uint32_t k_order[2] = { 2u, 1u };
    uint32_t in_wave = (caller_cid == 0u)
                     ? t22_host_load_rlx32(&s_t22_pool.in_draw_wave)
                     : t22_host_load_acq32(&s_t22_pool.in_draw_wave);
    for (uint32_t k = 0u; k < 2u; k++) {
        uint32_t sw_core = k_order[k];
        if (sw_core == caller_cid || sw_core == already_cid) {
            continue;
        }
        if (sw_core == 1u && t22_gx2_busy() != 0u) {
            continue;
        }
        uint32_t sw_bit = 1u << sw_core;
        uint32_t prev   = t22_host_fetch_or32(&s_t22_pool.core_active_mask, sw_bit);
        if ((prev & sw_bit) != 0u) {
            continue;
        }
        uint32_t w = s_t22_pool.wm_workers[sw_core];
        if ((((in_wave | tail_unlk) != 0u) && !t22_worker_is_dormant(m, w)) ||
            (tail_unlk != 0u && w == 0u) ||
            !t22_md_helper_arena_ok(m, dl_pool_va, sw_core)) {
            t22_host_fetch_and32(&s_t22_pool.core_active_mask, ~sw_bit);
            continue;
        }
        return sw_core;
    }
    return 0xffffffffu;
}

ACNH_HOT int t22_try_parallel_model_draw(Cpu *c, uint32_t scene,
                                         uint32_t draw_ctx, uint32_t arg_va) {
    if (__builtin_expect(g_t22_render_smp_enable == 0u ||
                         g_t22_model_draw_smp_enable == 0u, 0)) {
        return 0;
    }
    uint32_t caller_cid = t22_get_sead_core_id(c);
    if (__builtin_expect(caller_cid >= T22_HELPER_COUNT, 0)) {
        return 0;
    }
    T22ActiveCoarseCtx *ac = &s_t22_pool.active_coarse[caller_cid];
    if (__builtin_expect(ac->owner_cpu != (uintptr_t)c ||
                         ac->draw_ctx != draw_ctx ||
                         ac->md_active != 0u, 1)) {
        return 0;
    }
    if (__builtin_expect(ac->io_dl_all == NULL || *ac->io_dl_all == 0xffffffffu, 0)) {
        return 0;
    }
    if (*ac->io_caller_slot >= T22_FIXED_SLOT_CAP || *ac->io_helper_slot >= T22_FIXED_SLOT_CAP ||
        (*ac->io_sort_key + 4u) > ac->max_sort_key) {
        return 0;
    }

    uint8_t *m          = c->mem;
    uint32_t display    = ac->display;
    uint32_t layer      = ac->layer;
    uint32_t dl_pool_va = ac->dl_pool_va;
    if (dl_pool_va != 0u) {
        uint32_t c_arena = dl_pool_va + caller_cid * 0x28u;
        uint32_t c_pos   = m_ld32(m, c_arena + 0x98u);
        uint32_t c_cap   = m_ld32(m, c_arena + 0x9cu);
        if (t22_cmd_arena_is_full(c_pos, c_cap)) {
            return 0;
        }
    }

    // Check DisplayListPool & display sort-array headroom
    uint32_t dl_cap   = m_ld32(m, dl_pool_va + 0x100u);
    uint32_t arr_cap  = m_ld32(m, display + 0xc2cu);
    uint32_t dl_used  = m_ld32_relaxed(m, dl_pool_va + 0x80u);
    uint32_t arr_used = m_ld32_relaxed(m, display + 0xc28u);
    if ((dl_cap != 0u && dl_used + 18u > dl_cap) ||
        (arr_cap != 0u && arr_used + 10u > arr_cap)) {
        return 0;
    }

    // 0x02adea80 fast early-outs (zero stack or CPU register touched!)
    if (__builtin_expect(scene == 0u || draw_ctx == 0u || arg_va == 0u, 0)) {
        return 0;
    }
    uint32_t list  = m_ldp32(m, arg_va + 0x10u);
    if (__builtin_expect(list == 0u, 0)) {
        return 0;
    }
    // Wave W.9 Real Wii U md_min threshold (6u): maximizes Core 2 render parallelism on medium batches.
    const bool real_wiiu = rt_is_real_wiiu();
    uint32_t md_min = g_t22_md_min_shapes;
    if (real_wiiu) {
        md_min = 6u;
    }
    if (md_min < 2u) md_min = 2u;
    uint32_t w3    = m_ld32(m, arg_va + 0x18u);
    int32_t  count = (int32_t)m_ld32(m, list + 0x3cu);
    if (count < (int32_t)md_min) {
        return 0;
    }
    if ((m_ld32(m, list + 0x1cu) & w3) == 0u ||
        (m_ld8(m, scene + 0x0au) & 2u) != 0u) {
        return 0;
    }
    uint32_t ring_got = m_ldp32(m, 0x0431a7b0u);
    uint32_t ring_obj = (ring_got != 0u) ? m_ldp32(m, ring_got) : 0u;
    if (ring_obj == 0u) {
        return 0;
    }

    // 1-pass O(count) pre-scan BEFORE any guest callback call so fast-reject never touches c->x[]!
    // Wave Q6: Track EVERY maximal contiguous safe (0x02ae7b10) sub-run >= md_min (up to 16 runs,
    // keeping heaviest 16 if more exist, sorted chronologically) instead of stopping at 4 runs,
    // while executing isolated non-safe items serially in exact deterministic order between runs!
    uint32_t items_ptr  = m_ldp32(m, list + 0x28u);
    if (__builtin_expect(items_ptr == 0u, 0)) {
        return 0;
    }
    uint32_t ucount     = (uint32_t)count;
    uint32_t submesh    = m_ld32(m, arg_va + 0x2cu);
    uint32_t filter_sub = (submesh != 0xffffu) ? 1u : 0u;
    uint32_t pass_idx   = m_ld32(m, arg_va + 0x20u) & 0xffu;
    typedef struct T22MdRun {
        uint32_t lo;
        uint32_t hi;
        uint32_t match;
        uint32_t weight;
    } T22MdRun;
    enum { T22_MD_MAX_RUNS = 16u };
    T22MdRun runs[T22_MD_MAX_RUNS];
    memset(runs, 0, sizeof(runs));
    uint32_t run_lo     = 0u;
    uint32_t run_match  = 0u;
    uint32_t run_weight = 0u;
    for (uint32_t i = 0u; i < ucount; i++) {
        uint32_t item = m_ldp32(m, items_ptr + (i << 3));
        if ((w3 & m_ld32(m, item + 0x08u)) == 0u) {
            continue;
        }
        if (filter_sub != 0u && (uint32_t)m_ld16(m, item + 0x16u) != submesh) {
            continue;
        }
        uint32_t model = m_ldp32(m, item);
        uint32_t iw    = t22_model_item_parallel_weight(m, model, pass_idx);
        if (iw != 0u) {
            if (run_match == 0u) {
                run_lo = i;
            }
            run_match++;
            run_weight += iw;
        } else {
            if (run_weight >= md_min && run_match >= 2u) {
                for (uint32_t k = 0u; k < T22_MD_MAX_RUNS; k++) {
                    if (run_weight > runs[k].weight) {
                        for (uint32_t s = T22_MD_MAX_RUNS - 1u; s > k; s--) {
                            runs[s] = runs[s - 1u];
                        }
                        runs[k].lo     = run_lo;
                        runs[k].hi     = i;
                        runs[k].match  = run_match;
                        runs[k].weight = run_weight;
                        break;
                    }
                }
            }
            run_match  = 0u;
            run_weight = 0u;
        }
    }
    if (run_weight >= md_min && run_match >= 2u) {
        for (uint32_t k = 0u; k < T22_MD_MAX_RUNS; k++) {
            if (run_weight > runs[k].weight) {
                for (uint32_t s = T22_MD_MAX_RUNS - 1u; s > k; s--) {
                    runs[s] = runs[s - 1u];
                }
                runs[k].lo     = run_lo;
                runs[k].hi     = ucount;
                runs[k].match  = run_match;
                runs[k].weight = run_weight;
                break;
            }
        }
    }
    uint32_t n_runs = 0u;
    for (uint32_t k = 0u; k < T22_MD_MAX_RUNS; k++) {
        if (runs[k].weight >= md_min && runs[k].match >= 2u) {
            n_runs++;
        } else {
            break;
        }
    }
    if (n_runs == 0u) {
        return 0;
    }
    if (real_wiiu && runs[0].weight < g_t22_md_min_shapes &&
        t22_host_load_rlx32(&s_t22_pool.r2_frame_extra_dls) + 2u > T22_R2_MAX_EXTRA_DLS_PER_FRAME) {
        return 0;
    }
    for (uint32_t a = 1u; a < n_runs; a++) {
        T22MdRun key = runs[a];
        uint32_t b   = a;
        while (b > 0u && runs[b - 1u].lo > key.lo) {
            runs[b] = runs[b - 1u];
            b--;
        }
        runs[b] = key;
    }

    // Gate off if custom scene callback (scene+0x360) or draw callback (arg+0x48) is active!
    // MUST restore c->x[0..2] on fallback so hle_game_02adea80(c) receives intact (scene, draw_ctx, arg)!
    {
        uint64_t orig_x0 = c->x[0];
        uint64_t orig_x1 = c->x[1];
        uint64_t orig_x2 = c->x[2];
        uint32_t sc_cb = scene + 0x360u;
        uint32_t sc_vt = m_ldp32(m, sc_cb);
        uint64_t sc_fn = (sc_vt != 0u) ? m_ld64(m, sc_vt + 0x10u) : 0ull;
        if (sc_fn == 0ull) {
            return 0;
        }
        if (__builtin_expect(sc_fn == 0x02ae3c20ull || sc_fn == 0x02ae3bf0ull, 1)) {
            // Verified hot_0 f_2ae3c20 & main_p7 f_2ae3bf0: 2-insn `mov w0, #0; ret`
            c->x[0] = 0ull;
        } else {
            c->x[0] = (uint64_t)sc_cb;
            t22_call(c, sc_fn, 0x02adec04ull);
        }
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = orig_x0;
            c->x[1] = orig_x1;
            c->x[2] = orig_x2;
            return 0;
        }
        uint32_t draw_cb = arg_va + 0x48u;
        uint32_t cb_vt   = m_ldp32(m, draw_cb);
        uint64_t cb_fn   = (cb_vt != 0u) ? m_ld64(m, cb_vt + 0x10u) : 0ull;
        if (cb_fn == 0ull) {
            c->x[0] = orig_x0;
            c->x[1] = orig_x1;
            c->x[2] = orig_x2;
            return 0;
        }
        if (__builtin_expect(cb_fn == 0x02ae3c20ull || cb_fn == 0x02ae3bf0ull, 1)) {
            // Verified hot_0 f_2ae3c20 & main_p7 f_2ae3bf0: 2-insn `mov w0, #0; ret`
            c->x[0] = 0ull;
        } else {
            c->x[0] = (uint64_t)draw_cb;
            t22_call(c, cb_fn, 0x02adecb0ull);
        }
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = orig_x0;
            c->x[1] = orig_x1;
            c->x[2] = orig_x2;
            return 0;
        }
        c->x[0] = orig_x0;
        c->x[1] = orig_x1;
        c->x[2] = orig_x2;
    }

    // Compute exact 0x02adea80 DrawContext parameters (100% bit-exact with t15_draw.c)
    uint32_t w4         = m_ld32(m, arg_va + 0x1cu);
    uint32_t w5         = m_ld32(m, arg_va + 0x20u);
    uint32_t w6         = m_ld32(m, arg_va + 0x28u);
    uint32_t w8         = m_ld32(m, arg_va + 0x30u);
    uint32_t w11        = ((w6 >> 3) & 4u) | ((w6 << 1) & 8u);
    uint8_t  scene_mode = m_ld8(m, scene + 0x09u);
    if (w5 == 7u) {
        w8 |= 0xf0u;
    }
    uint32_t w9_base = w11 | (w6 & 0x10u);
    uint32_t w7;
    if (scene_mode == 2u) {
        w7 = w9_base | 0x20u;
    } else if (scene_mode == 1u) {
        w7 = w11 | 0x10u;
    } else {
        w7 = w9_base;
    }
    uint32_t arg38    = m_ld32(m, arg_va + 0x38u);
    uint32_t view_idx = m_ld32(m, arg_va + 0x24u);
    uint32_t pass_f34 = m_ld32(m, arg_va + 0x34u);
    uint32_t pass_f3c = m_ld32(m, arg_va + 0x3cu);
    uint32_t pass_f40 = m_ld32(m, arg_va + 0x40u);
    uint32_t pass_f44 = m_ld32(m, arg_va + 0x44u);

    // Pre-apply shared scene/view mutations ONCE on caller core BEFORE waking any helper!
    {
        uint32_t v    = view_idx & 0xffu;
        uint32_t arr  = m_ldp32(m, scene + 0x18u);
        uint32_t cnt  = m_ld32(m, scene + 0x10u);
        uint32_t elem = (cnt > v) ? (arr + v * 0x410u) : arr;
        m_st8(m, elem + 0x409u, (uint8_t)(m_ld8(m, elem + 0x409u) | 1u));
    }
    uint32_t s0d = (uint32_t)m_ld8(m, scene + 0x0du);
    if (((w6 & 0x800000u) != 0u) && (s0d == 0xffu)) {
        s0d = view_idx;
        m_st8(m, scene + 0x0du, (uint8_t)s0d);
    }

    uint32_t eq_view = (view_idx == (uint32_t)(int32_t)(int8_t)(s0d & 0xffu)) ? 1u : 0u;
    uint32_t b1_cond = (eq_view & ((w6 >> 24) & 1u)) | ((w6 >> 23) & 1u);
    uint32_t k_idx   = (b1_cond != 0u ? 2u : 0u)
                     | (filter_sub << 2)
                     | ((w6 & 1u) << 3)
                     | ((w6 >> 2) & 0x10u);

    // Pre-warm ALL dirty lazy fog/env UBO slots (0x02adf3e0) referenced by runs[0..n_runs-1]
    // on caller core BEFORE waking helpers so 0x02adf3e0 is 100% pure read-only during SMP!
    if (m_ld64(m, scene + 0x310u) != 0ull) {
        uint32_t arr390 = m_ldp32(m, scene + 0x390u);
        uint32_t cnt388 = m_ld32(m, scene + 0x388u);
        if (arr390 != 0u) {
            for (uint32_t r = 0u; r < n_runs; r++) {
                for (uint32_t i = runs[r].lo; i < runs[r].hi; i++) {
                    uint32_t item = m_ldp32(m, items_ptr + (i << 3));
                    if ((w3 & m_ld32(m, item + 0x08u)) == 0u) {
                        continue;
                    }
                    if (filter_sub != 0u && (uint32_t)m_ld16(m, item + 0x16u) != submesh) {
                        continue;
                    }
                    uint32_t model   = m_ldp32(m, item);
                    int32_t  fog_idx = (int32_t)(int8_t)m_ld8(m, model + 0x259u);
                    if (fog_idx >= 0) {
                        uint32_t ent = (cnt388 > (uint32_t)fog_idx)
                                     ? (arr390 + (uint32_t)fog_idx * 0xb8u)
                                     : arr390;
                        if ((m_ld8(m, ent + 0xb0u) & 1u) != 0u) {
                            c->x[0] = (uint64_t)scene;
                            c->x[1] = (uint64_t)(uint32_t)fog_idx;
                            t22_call_hle(c, hle_game_02adf3e0, 0x02adf3e0ull, 0x02adc908ull);
                        }
                    }
                }
            }
        }
    }

    // Prevent re-entrant nested 0x02adea80 callbacks via md_active=1 while KEEPING ac->owner_cpu
    // intact during serial gaps so heavy FieldMap (0x01667700) / WorldField (0x01760550) items
    // invoke t22_try_active_list_smp() cleanly!
    ac->md_active = 1u;

    // Reserve caller's ModelDrawContext frame on guest stack (exact 0x2f0-byte layout)
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)((saved_sp - 0x2f0ull) & ~15ull);
    uint32_t ctx_va   = sp_va + 0x30u;
    c->sp = (uint64_t)sp_va;

    t22_setup_model_draw_ctx(c, ctx_va, draw_ctx, scene, caller_cid,
                             w3, w4, w5, w6, w7, w8, arg38, view_idx,
                             pass_f34, pass_f3c, pass_f40, pass_f44, ring_obj);

    // Execute up to 2 disjoint whitelisted runs in strict chronological order, running
    // leading / intervening / trailing non-whitelisted items serially in `*ac->io_dl_all`!
    uint32_t cursor = 0u;
    for (uint32_t r = 0u; r < n_runs; r++) {
        uint32_t r_lo     = runs[r].lo;
        uint32_t r_hi     = runs[r].hi;
        uint32_t r_match  = runs[r].match;
        uint32_t r_weight = runs[r].weight;

        // 1. Run any leading/intervening non-whitelisted items [cursor .. r_lo) serially in dl_all!
        if (r_lo > cursor) {
            (void)t22_exec_model_draw_range(c, ctx_va, items_ptr, cursor, r_lo, w3, submesh, k_idx);
        }

        // Verify fixed-slot, sort-key, caller-arena, and pool headroom before attempting a split
        bool can_split_run = (*ac->io_dl_all != 0xffffffffu) &&
                             (*ac->io_caller_slot < T22_FIXED_SLOT_CAP) &&
                             (*ac->io_helper_slot < T22_FIXED_SLOT_CAP) &&
                             ((*ac->io_sort_key + 4u) <= ac->max_sort_key);
        if (can_split_run && dl_pool_va != 0u) {
            uint32_t c_arena = dl_pool_va + caller_cid * 0x28u;
            uint32_t c_pos   = m_ld32(m, c_arena + 0x98u);
            uint32_t c_cap   = m_ld32(m, c_arena + 0x9cu);
            if (t22_cmd_arena_is_full(c_pos, c_cap)) {
                can_split_run = false;
            }
        }
        uint32_t cur_dl_used  = m_ld32_relaxed(m, dl_pool_va + 0x80u);
        uint32_t cur_arr_used = m_ld32_relaxed(m, display + 0xc28u);
        if (can_split_run &&
            ((dl_cap != 0u && cur_dl_used + 18u > dl_cap) ||
             (arr_cap != 0u && cur_arr_used + 10u > arr_cap))) {
            can_split_run = false;
        }
        if (can_split_run && real_wiiu && r_weight < g_t22_md_min_shapes &&
            t22_host_load_rlx32(&s_t22_pool.r2_frame_extra_dls) + 2u > T22_R2_MAX_EXTRA_DLS_PER_FRAME) {
            can_split_run = false;
        }

        if (!can_split_run) {
            (void)t22_exec_model_draw_range(c, ctx_va, items_ptr, r_lo, r_hi, w3, submesh, k_idx);
            cursor = r_hi;
            continue;
        }

        // 2. Mid-Pass Dynamic Half-Split / 3-Way Late-Join over [r_lo .. r_hi):
        //    If Core 2 (or idle Core 0) is dormant at t=0, split immediately 2-way or 3-way.
        //    Otherwise record small batches (~8..40 shapes) directly into dl_all and poll after
        //    each batch so the microsecond Core 2 finishes Large #1 + Middle layers, it jumps in
        //    and takes 50% (or 33% w/ Core 0) of the entire remaining range in ONE flat DL!
        bool ok_room_3way = (dl_cap == 0u || (cur_dl_used + 20u <= dl_cap)) &&
                            (arr_cap == 0u || (cur_arr_used + 12u <= arr_cap)) &&
                            (g_nvn_last_frame_draws >= g_t22_coarse_3way_min_draws);
        // Wave W.9 Real Wii U md_3way_min threshold (12u).
        uint32_t md_3way_min = T22_MD_3WAY_MIN_SHAPES;
        if (real_wiiu) {
            md_3way_min = 12u;
        }
        uint32_t cur_lo     = r_lo;
        uint32_t rem_match  = r_match;
        uint32_t rem_weight = r_weight;
        uint32_t batch_sz   = r_match >> 3;
        if (batch_sz < 8u)  batch_sz = 8u;
        if (batch_sz > 16u) batch_sz = 16u;

        uint32_t helper_cids[2] = { 0xffffffffu, 0xffffffffu };
        uint32_t n_helpers      = 0u;
        bool     is_late_join   = false;
        bool     lock_held_zero_helpers = false;
        uint32_t md_want_init   = (ok_room_3way && rem_weight >= md_3way_min && rem_match >= 3u) ? 2u : 1u;

        while (cur_lo < r_hi && rem_weight >= md_min && rem_match >= 2u) {
            t22_poll_reap_depth_shadow_c2(c);
            uint32_t want = (ok_room_3way && rem_weight >= md_3way_min && rem_match >= 3u) ? 2u : 1u;
            n_helpers = t22_try_claim_md_helpers(m, caller_cid, dl_pool_va, want, helper_cids);
            if (n_helpers > 0u) {
                if (want == 2u && n_helpers == 1u) {
                    uint32_t extra = t22_try_claim_second_md_helper(m, caller_cid, dl_pool_va,
                                                                    helper_cids[0]);
                    if (extra != 0xffffffffu) {
                        helper_cids[n_helpers++] = extra;
                    }
                }
                break;
            }
            // Wave Q6/Q8 + Wave Q12/Q13: Lock-free late-join when n_helpers == 0 at t=0 inside Layer3D
            // (in_layer_fanout != 0, or post-tail-steal Step 5+ on Core 1 so w2/w1 can late-join the
            // millisecond tail-steal finishes!): gate 4..6-chunk queue at T22_MD_CHUNKS_MIN_SHAPES (24u)!
            uint32_t md_tail_unlk = (caller_cid == 0u) ? t22_host_load_rlx32(&s_t22_pool.tail_unlocked) : 0u;
            bool md_lj_window = (t22_host_load_rlx32(&s_t22_pool.in_layer_fanout) != 0u) ||
                                (md_tail_unlk != 0u &&
                                 t22_host_load_rlx32(&s_t22_pool.in_draw_wave) != 0u &&
                                 (s_t22_pool.wm_workers[2] != 0u || s_t22_pool.wm_workers[1] != 0u));
            if (!is_late_join &&
                rem_weight >= (real_wiiu ? 16u : T22_MD_CHUNKS_MIN_SHAPES) && rem_match >= 4u &&
                md_lj_window &&
                t22_host_load_acq32(&s_t22_pool.init_state) == 2u &&
                !(caller_cid != 0u && t22_host_load_rlx32(&s_t22_pool.main_l3d_active) != 0u) &&
                (*ac->io_sort_key + T22_MAX_MD_CHUNKS + 2u) <= ac->max_sort_key &&
                (*ac->io_caller_slot + 2u) < T22_FIXED_SLOT_CAP &&
                (*ac->io_helper_slot + 2u) < T22_FIXED_SLOT_CAP &&
                (dl_cap == 0u || cur_dl_used + T22_MAX_MD_CHUNKS + 16u <= dl_cap) &&
                (arr_cap == 0u || cur_arr_used + T22_MAX_MD_CHUNKS + 8u <= arr_cap)) {
                bool any_arena_ok = false;
                for (uint32_t k = 0u; k < T22_HELPER_COUNT; k++) {
                    if (k != caller_cid && t22_md_helper_arena_ok(m, dl_pool_va, k)) {
                        any_arena_ok = true;
                        break;
                    }
                }
                if (any_arena_ok && t22_host_cas32(&s_t22_pool.fanout_lock, 0u, 1u) != 0u) {
                    if (t22_reap_quarantined_helpers(&s_t22_pool) == 0u) {
                        lock_held_zero_helpers = true;
                        break;
                    }
                    t22_host_store_rel32(&s_t22_pool.fanout_lock, 0u);
                }
            }
            // No helper dormant yet -> execute ONE small batch directly in already-open dl_all!
            uint32_t take_w  = (rem_weight > batch_sz) ? batch_sz : rem_weight;
            uint32_t done_w  = 0u;
            uint32_t next_lo = t22_md_find_weight_cut(m, items_ptr, cur_lo, r_hi,
                                                      w3, filter_sub, submesh, pass_idx,
                                                      take_w, &done_w);
            if (next_lo <= cur_lo) {
                break;
            }
            uint32_t done_cnt = t22_exec_model_draw_range(c, ctx_va, items_ptr, cur_lo, next_lo,
                                                          w3, submesh, k_idx);
            cur_lo     = next_lo;
            rem_match  = (done_cnt < rem_match) ? (rem_match - done_cnt) : 0u;
            rem_weight = (done_w < rem_weight) ? (rem_weight - done_w) : 0u;
            is_late_join = true;
        }

        if (n_helpers > 0u || lock_held_zero_helpers) {
            // fanout_lock == 1 is HELD here!
            // Block nested active-list splits ONLY while this md fanout holds fanout_lock.
            ac->owner_cpu = 0u;
            T22RenderSmpPool *p = &s_t22_pool;
            uint32_t cur_key    = *ac->io_sort_key;
            uint32_t empty_ptr  = m_ldp32(m, 0x042d07a8u);
            uint32_t slot_ptr   = m_ldp32(m, 0x042d2198u);
            uint64_t ss_vtbl    = m_ld64(m, 0x042d0668u) + 0x10ull;
            uint64_t empty_str  = m_ld64(m, empty_ptr + 0x08u);

            p->mem                = m;
            p->fpcr               = c->fpcr;
            p->display_va         = display;
            p->layer_va           = layer;
            p->dl_pool_va         = dl_pool_va;
            p->ss_vtbl            = ss_vtbl;
            p->empty_cstr         = empty_str;
            p->caller_tp_va       = (c->tpidrro != 0ull) ? m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u) : 0u;
            p->sead_core_slot     = (slot_ptr != 0u) ? m_ld32(m, slot_ptr) : 0xffffffffu;
            p->coarse_slot_base   = *ac->io_helper_slot;
            memcpy(p->draw_ctx_snap, m + draw_ctx, T22_DRAW_CTX_SNAP_SIZE);

            p->md_scene_va        = scene;
            p->md_items_ptr       = items_ptr;
            p->md_mask_val        = w3;
            p->md_submesh         = submesh;
            p->md_k_idx           = k_idx;
            p->md_w3              = w3;
            p->md_w4              = w4;
            p->md_w5              = w5;
            p->md_w6              = w6;
            p->md_w7              = w7;
            p->md_w8              = w8;
            p->md_arg38           = arg38;
            p->md_view_idx        = view_idx;
            p->md_pass_f34        = pass_f34;
            p->md_pass_f3c        = pass_f3c;
            p->md_pass_f40        = pass_f40;
            p->md_pass_f44        = pass_f44;
            p->md_ring_obj        = ring_obj;

            // Wave R2 + Wave T (Real Wii U): Strictly enforce <= T22_R2_MAX_EXTRA_DLS_PER_FRAME (12)
            // under fanout_lock for newly unlocked small MD splits (4..5 shapes) and 6..8-shape 3-way upgrades!
            bool is_r2_md_unlock       = real_wiiu && (rem_weight < g_t22_md_min_shapes);
            bool is_r2_md_3way_upgrade = false;
            if (n_helpers > 0u) {
                uint32_t r2_cur = t22_host_load_rlx32(&s_t22_pool.r2_frame_extra_dls);
                if (is_r2_md_unlock) {
                    uint32_t need = (n_helpers >= 2u) ? 3u : 2u;
                    if (r2_cur + need > T22_R2_MAX_EXTRA_DLS_PER_FRAME) {
                        if (n_helpers >= 2u &&
                            r2_cur + 2u <= T22_R2_MAX_EXTRA_DLS_PER_FRAME) {
                            t22_host_fetch_and32(&s_t22_pool.core_active_mask, ~(1u << helper_cids[1]));
                            n_helpers = 1u;
                        } else {
                            for (uint32_t hi = 0u; hi < n_helpers; hi++) {
                                t22_host_fetch_and32(&s_t22_pool.core_active_mask, ~(1u << helper_cids[hi]));
                            }
                            n_helpers = 0u;
                        }
                    }
                } else if (real_wiiu && rem_weight < T22_MD_3WAY_MIN_SHAPES && n_helpers == 2u) {
                    if (r2_cur + 1u > T22_R2_MAX_EXTRA_DLS_PER_FRAME) {
                        t22_host_fetch_and32(&s_t22_pool.core_active_mask, ~(1u << helper_cids[1]));
                        n_helpers = 1u;
                    } else {
                        is_r2_md_3way_upgrade = true;
                    }
                }
            }

            // Wave Q8 (Cut A1): When n_helpers == 2 are ALREADY claimed at t=0, dispatch static
            // 3-way balanced slices (1 flat DL per core via T22_JOB_MODEL_DRAW_SLICE, ZERO c_open_dl
            // chunk churn, ZERO extra t22_setup_model_draw_ctx!). Keep dynamic use_md_chunks ONLY
            // for late-join (n_helpers == 0, or n_helpers == 1 with want == 2).
            uint32_t w1_va_md     = p->wm_workers[1];
            uint32_t c0_near_idle = (w1_va_md == 0u || m_ld32(m, w1_va_md + 0x128u) <= 1u) ? 1u : 0u;
            bool     c2_claimed   = (n_helpers >= 1u && helper_cids[0] == 2u) ||
                                    (n_helpers >= 2u && helper_cids[1] == 2u);
            uint32_t md_want      = (ok_room_3way && rem_weight >= md_3way_min && rem_match >= 3u) ? 2u : md_want_init;
            if (!ok_room_3way || rem_weight < md_3way_min || rem_match < 3u) {
                md_want = 1u;
            }
            // Wave W.8.2: Keep dynamic use_md_chunks ONLY for genuine late-join (n_helpers < md_want)
            // or active AudRen on Core 2 with large rem_weight >= 48 (avoiding chunk churn when
            // helpers are already claimed at t=0 and !audren!).
            uint32_t use_md_chunks =
                ((lock_held_zero_helpers ||
                  (ok_room_3way && md_want == 2u && n_helpers == 1u &&
                   (real_wiiu
                        ? ((c0_near_idle != 0u || t22_gx2_busy() == 0u) &&
                           rem_weight >= md_3way_min && rem_match >= 3u)
                        : (c0_near_idle != 0u &&
                           (t22_host_load_rlx32(&p->shd_active) != 0u || rem_weight >= 32u) &&
                           rem_weight >= T22_MD_CHUNKS_MIN_SHAPES && rem_match >= 3u))) ||
                  (real_wiiu &&
                   c2_claimed && t22_audren_active() != 0u &&
                   rem_weight >= 48u && rem_match >= 6u &&
                   (*ac->io_caller_slot + 4u) < T22_FIXED_SLOT_CAP &&
                   (*ac->io_helper_slot + 4u) < T22_FIXED_SLOT_CAP &&
                   (dl_cap == 0u || cur_dl_used + T22_MAX_MD_CHUNKS + 16u <= dl_cap) &&
                   (arr_cap == 0u || cur_arr_used + T22_MAX_MD_CHUNKS + 8u <= arr_cap))) &&
                 (cur_key + T22_MAX_MD_CHUNKS + 2u) <= ac->max_sort_key &&
                 (*ac->io_caller_slot + 2u) < T22_FIXED_SLOT_CAP &&
                 (*ac->io_helper_slot + 2u) < T22_FIXED_SLOT_CAP) ? 1u : 0u;

            if (use_md_chunks != 0u) {
                uint32_t n_chunks;
                uint32_t cuts[T22_MAX_MD_CHUNKS + 1u];
                cuts[0] = cur_lo;
                if (n_helpers == 0u) {
                    // Wave Q6/Q8: Front-load Chunk 0 small (~12..16%) weighted so Core 1 polls
                    // newly-freed Core 0 / Core 2 helpers early while keeping 0 extra DLs if none join!
                    n_chunks = (rem_weight >= 48u && rem_match >= 6u) ? 6u : 4u;
                    uint32_t w0 = rem_weight / (n_chunks * 2u);
                    if (w0 < 4u) w0 = 4u;
                    if (w0 >= rem_weight) w0 = rem_weight >> 1;
                    cuts[1] = t22_md_find_weight_cut(m, items_ptr, cur_lo, r_hi,
                                                     w3, filter_sub, submesh, pass_idx, w0, NULL);
                    uint32_t rem_after0 = (rem_weight > w0) ? (rem_weight - w0) : 1u;
                    for (uint32_t ci = 2u; ci < n_chunks; ci++) {
                        uint32_t tw = w0 + (rem_after0 * (ci - 1u)) / (n_chunks - 1u);
                        cuts[ci] = t22_md_find_weight_cut(m, items_ptr, cur_lo, r_hi,
                                                          w3, filter_sub, submesh, pass_idx, tw, NULL);
                    }
                } else {
                    n_chunks = (n_helpers == 2u && rem_weight >= 48u && rem_match >= 6u) ? 6u : 4u;
                    for (uint32_t ci = 1u; ci < n_chunks; ci++) {
                        uint32_t tw = (rem_weight * ci) / n_chunks;
                        cuts[ci] = t22_md_find_weight_cut(m, items_ptr, cur_lo, r_hi,
                                                          w3, filter_sub, submesh, pass_idx, tw, NULL);
                    }
                }
                cuts[n_chunks] = r_hi;
                for (uint32_t ci = 0u; ci < n_chunks; ci++) {
                    p->md_chunks[ci].item_lo   = cuts[ci];
                    p->md_chunks[ci].item_hi   = cuts[ci + 1u];
                    p->md_chunks[ci].sort_key  = cur_key + ci;
                    p->md_chunks[ci].ran       = 0u;
                    p->md_chunks[ci].owner_cid = 0xffffffffu;
                    p->md_chunks[ci].dl_va     = 0ull;
                    p->md_chunks[ci].dirty_tex = 0ull;
                }
                p->md_n_chunks = n_chunks;
                p->md_init_chunk[0]     = 0xffffffffu;
                p->md_init_chunk[1]     = 0xffffffffu;
                p->md_init_chunk[2]     = 0xffffffffu;
                p->helper_slots_used[0] = 0u;
                p->helper_slots_used[1] = 0u;
                p->helper_slots_used[2] = 0u;
                if (n_helpers == 2u) {
                    p->md_init_chunk[helper_cids[0]] = 1u;
                    p->md_init_chunk[helper_cids[1]] = 2u;
                    t22_host_store_rlx32(&p->md_next_chunk, 3u); // Chunks 0,1,2 pre-assigned; 3..N-1 stolen!
                } else {
                    t22_host_store_rlx32(&p->md_next_chunk, 1u); // Chunk 0 reserved for Caller in dl_all!
                }
                p->job_mode = T22_JOB_MODEL_DRAW_CHUNKS;

                int counted_split = 0;
                int counted_3way  = 0;
                if (n_helpers > 0u) {
                    p->stat_fanouts++;
                    p->stat_coarse_splits++;
                    p->stat_md_splits++;
                    counted_split = 1;
                    if (n_helpers >= 2u) {
                        p->stat_coarse_3way_splits++;
                        p->stat_md_3way_splits++;
                        counted_3way = 1;
                    }
                    if (is_late_join) {
                        p->stat_coarse_late_joins += n_helpers;
                        p->stat_md_late_joins     += n_helpers;
                    }
                }

                // Wave Q5/Q6: Hold in_layer_fanout refcount until AFTER t22_wait_helper_done!
                t22_host_fetch_add_rlx32(&p->in_layer_fanout, 1u);

                uint32_t want_gen[2] = { 0u, 0u };
                for (uint32_t hi = 0u; hi < n_helpers; hi++) {
                    uint32_t cid     = helper_cids[hi];
                    T22HelperSlot *h = &p->helpers[cid];
                    want_gen[hi] = h->work_gen + 1u;
                    t22_wake_helper(h, want_gen[hi]);
                }

                // Caller executes Chunk 0 directly in already-open dl_all (`cur_key`)!
                if (cuts[1] > cuts[0]) {
                    (void)t22_exec_model_draw_range(c, ctx_va, items_ptr, cuts[0], cuts[1],
                                                    w3, submesh, k_idx);
                }
                t22_host_store_rlx32(&p->md_chunks[0].owner_cid, caller_cid);
                t22_host_store_rlx32(&p->md_chunks[0].ran, 2u);

                uint32_t caller_dl_all_open = 1u;
                uint32_t caller_prefix_hi   = 1u;
                uint32_t caller_slot_idx    = *ac->io_caller_slot;
                uint64_t dl_a_saved         = 0ull;
                uint32_t c_open_dl          = 0xffffffffu;
                uint32_t c_open_fci         = 0u;
                uint32_t c_open_nci         = 0xffffffffu;

                for (;;) {
                    uint32_t peek_next = t22_host_load_rlx32(&p->md_next_chunk);
                    if (n_helpers < md_want && peek_next < n_chunks) {
                        uint32_t rem_chunks = n_chunks - peek_next;
                        uint32_t max_new    = md_want - n_helpers;
                        if (max_new > rem_chunks) {
                            max_new = rem_chunks;
                        }
                        uint32_t claimed_now = 0u;
                        t22_poll_reap_depth_shadow_c2(c);
                        while (claimed_now < max_new) {
                            uint32_t already = (n_helpers > 0u) ? helper_cids[0] : 0xffffffffu;
                            uint32_t extra = t22_try_claim_second_md_helper(m, caller_cid, dl_pool_va,
                                                                            already);
                            if (extra == 0xffffffffu) {
                                break;
                            }
                            // Refresh draw_ctx_snap ONLY before waking the very first helper (0 races!)
                            if (n_helpers == 0u) {
                                memcpy(p->draw_ctx_snap, m + draw_ctx, T22_DRAW_CTX_SNAP_SIZE);
                                if (!counted_split) {
                                    p->stat_fanouts++;
                                    p->stat_coarse_splits++;
                                    p->stat_md_splits++;
                                    counted_split = 1;
                                }
                            }
                            helper_cids[n_helpers] = extra;
                            T22HelperSlot *eh = &p->helpers[extra];
                            uint32_t wg = eh->work_gen + 1u;
                            want_gen[n_helpers] = wg;
                            n_helpers++;
                            claimed_now++;
                            p->stat_coarse_late_joins++;
                            p->stat_md_late_joins++;
                            if (n_helpers >= 2u && !counted_3way) {
                                p->stat_coarse_3way_splits++;
                                p->stat_md_3way_splits++;
                                counted_3way = 1;
                            }
                            t22_wake_helper(eh, wg);
                        }
                        if (claimed_now > 0u && claimed_now >= rem_chunks) {
                            break;
                        }
                    }

                    uint32_t ci = t22_host_fetch_add_rlx32(&p->md_next_chunk, 1u);
                    if (ci >= n_chunks) {
                        break;
                    }
                    T22ModelDrawChunk *ch = &p->md_chunks[ci];
                    if (caller_dl_all_open && ci == caller_prefix_hi) {
                        if (ch->item_hi > ch->item_lo) {
                            (void)t22_exec_model_draw_range(c, ctx_va, items_ptr,
                                                            ch->item_lo, ch->item_hi,
                                                            w3, submesh, k_idx);
                        }
                        t22_host_store_rlx32(&ch->owner_cid, caller_cid);
                        t22_host_store_rlx32(&ch->ran, 2u);
                        caller_prefix_hi = ci + 1u;
                    } else {
                        ch->dl_va     = 0ull;
                        ch->dirty_tex = 0ull;
                        t22_host_store_rlx32(&ch->owner_cid, caller_cid);
                        t22_host_store_rlx32(&ch->ran, 0u);
                        if (ch->item_hi <= ch->item_lo) {
                            if (c_open_dl != 0xffffffffu && ci == c_open_nci) {
                                t22_host_store_rlx32(&ch->ran, 2u);
                                c_open_nci = ci + 1u;
                            } else {
                                t22_host_store_rlx32(&ch->ran, 1u);
                            }
                            continue;
                        }
                        if (caller_dl_all_open) {
                            t22_close_model_draw_occ_query(c, ctx_va);
                            dl_a_saved = t22_close_caller_dl_no_commit(c, dl_pool_va, draw_ctx,
                                                                       ac->io_dl_all);
                            caller_dl_all_open = 0u;
                        }
                        if (c_open_dl != 0xffffffffu && ci == c_open_nci) {
                            // Persistent caller DL hit! Consecutive chunk fuses directly into c_open_dl!
                            if (ch->item_hi > ch->item_lo) {
                                (void)t22_exec_model_draw_range(c, ctx_va, items_ptr,
                                                                ch->item_lo, ch->item_hi,
                                                                w3, submesh, k_idx);
                            }
                            t22_host_store_rlx32(&ch->ran, 2u);
                            c_open_nci = ci + 1u;
                        } else {
                            if (c_open_dl != 0xffffffffu) {
                                t22_close_model_draw_occ_query(c, ctx_va);
                                uint64_t fdl = t22_close_caller_dl_no_commit(c, dl_pool_va, draw_ctx, &c_open_dl);
                                p->md_chunks[c_open_fci].dl_va = fdl;
                                t22_host_store_rlx32(&p->md_chunks[c_open_fci].ran, 1u);
                            }
                            t22_reset_draw_ctx_midpass_dl_state(m, draw_ctx);
                            t22_pin_core_cmd_pos_slot(m, dl_pool_va, caller_cid, caller_slot_idx++);
                            m_st64(m, ac->dl_name_va   + 0x00u, ss_vtbl);
                            m_st64(m, ac->dl_name_va   + 0x08u, empty_str);
                            m_st64(m, ac->step_name_va + 0x00u, ss_vtbl);
                            m_st64(m, ac->step_name_va + 0x08u, 0x039bedb8ull);
                            c->x[0] = (uint64_t)dl_pool_va;
                            c->x[1] = (uint64_t)draw_ctx;
                            c->x[2] = (uint64_t)ac->dl_name_va;
                            c->x[3] = (uint64_t)ac->step_name_va;
                            c->x[4] = (uint64_t)ch->sort_key;
                            t22_call_hle(c, hle_game_02a29b80, 0x02a29b80ull, 0x02a283c8ull);
                            uint32_t c_dl = (uint32_t)c->x[0];
                            if (c_dl != 0xffffffffu) {
                                c_open_dl  = c_dl;
                                c_open_fci = ci;
                                c_open_nci = ci + 1u;
                                t22_setup_model_draw_ctx(c, ctx_va, draw_ctx, scene, caller_cid,
                                                         w3, w4, w5, w6, w7, w8, arg38, view_idx,
                                                         pass_f34, pass_f3c, pass_f40, pass_f44, ring_obj);
                                if (ch->item_hi > ch->item_lo) {
                                    (void)t22_exec_model_draw_range(c, ctx_va, items_ptr,
                                                                    ch->item_lo, ch->item_hi,
                                                                    w3, submesh, k_idx);
                                }
                            }
                        }
                    }
                }

                if (n_helpers == 0u) {
                    // Zero helpers ever joined: all chunks ran contiguously in caller's open dl_all!
                    // 0 extra DLs, 0 slots consumed, 0 sort keys consumed!
                    t22_host_fetch_add_rlx32(&p->in_layer_fanout, 0xffffffffu);
                    t22_host_store_rel32(&s_t22_pool.fanout_lock, 0u);
                    ac->owner_cpu = (uintptr_t)c;
                    cursor = r_hi;
                    continue;
                }

                if (c_open_dl != 0xffffffffu) {
                    t22_close_model_draw_occ_query(c, ctx_va);
                    uint64_t fdl = t22_close_caller_dl_no_commit(c, dl_pool_va, draw_ctx, &c_open_dl);
                    p->md_chunks[c_open_fci].dl_va = fdl;
                    t22_host_store_rlx32(&p->md_chunks[c_open_fci].ran, 1u);
                }

                // Join all helpers & snapshot chunk results BEFORE releasing fanout_lock!
                uint32_t timed_out_mask = 0u;
                uint32_t max_h_slots    = 0u;
                for (uint32_t hi = 0u; hi < n_helpers; hi++) {
                    uint32_t cid     = helper_cids[hi];
                    T22HelperSlot *h = &p->helpers[cid];
                    if (t22_wait_helper_done(p, h, want_gen[hi])) {
                        t22_host_fetch_and32(&p->core_active_mask, ~(1u << cid));
                        if (p->helper_slots_used[cid] > max_h_slots) {
                            max_h_slots = p->helper_slots_used[cid];
                        }
                    } else {
                        t22_quarantine_helper(p, h, want_gen[hi]);
                        timed_out_mask |= (1u << cid);
                    }
                }
                __atomic_thread_fence(__ATOMIC_ACQUIRE);
                t22_host_fetch_add_rlx32(&p->in_layer_fanout, 0xffffffffu);

                uint32_t ch_ran[T22_MAX_MD_CHUNKS];
                uint32_t ch_ocid[T22_MAX_MD_CHUNKS];
                uint64_t ch_dl[T22_MAX_MD_CHUNKS];
                uint64_t ch_dirty[T22_MAX_MD_CHUNKS];
                uint32_t ch_lo[T22_MAX_MD_CHUNKS];
                uint32_t ch_hi[T22_MAX_MD_CHUNKS];
                uint32_t ch_key[T22_MAX_MD_CHUNKS];
                for (uint32_t ci = 0u; ci < n_chunks; ci++) {
                    ch_ran[ci]   = (timed_out_mask == 0u)
                                 ? t22_host_load_rlx32(&p->md_chunks[ci].ran)
                                 : t22_host_load_acq32(&p->md_chunks[ci].ran);
                    ch_ocid[ci]  = t22_host_load_rlx32(&p->md_chunks[ci].owner_cid);
                    ch_dl[ci]    = p->md_chunks[ci].dl_va;
                    ch_dirty[ci] = p->md_chunks[ci].dirty_tex;
                    ch_lo[ci]    = p->md_chunks[ci].item_lo;
                    ch_hi[ci]    = p->md_chunks[ci].item_hi;
                    ch_key[ci]   = p->md_chunks[ci].sort_key;
                }
                t22_host_store_rel32(&s_t22_pool.fanout_lock, 0u);

                // OR-merge mDirtyTextureBitmask (+0x108) from all completed helper chunks!
                for (uint32_t ci = caller_prefix_hi; ci < n_chunks; ci++) {
                    if (ch_ran[ci] == 1u && ch_ocid[ci] != caller_cid &&
                        (ch_ocid[ci] >= T22_HELPER_COUNT || (timed_out_mask & (1u << ch_ocid[ci])) == 0u) &&
                        ch_dirty[ci] != 0ull) {
                        m_st64(m, draw_ctx + 0x108u, m_ld64(m, draw_ctx + 0x108u) | ch_dirty[ci]);
                    }
                }

                // Keep dl_all open if all helper chunks completed with empty DLs (0 beginDL/endDL churn!)
                bool any_md_tail_work = (timed_out_mask != 0u);
                if (!any_md_tail_work) {
                    for (uint32_t ci = caller_prefix_hi; ci < n_chunks; ci++) {
                        if ((ch_ran[ci] == 0u && ch_hi[ci] > ch_lo[ci]) ||
                            (ch_ran[ci] == 1u && ch_dl[ci] != 0ull)) {
                            any_md_tail_work = true;
                            break;
                        }
                    }
                }

                if (caller_dl_all_open && !any_md_tail_work) {
                    *ac->io_helper_slot += max_h_slots;
                } else {
                    // Close dl_all if still open, then commit dl_all + chunks in exact ascending order!
                    if (caller_dl_all_open) {
                        t22_close_model_draw_occ_query(c, ctx_va);
                        dl_a_saved = t22_close_caller_dl_no_commit(c, dl_pool_va, draw_ctx, ac->io_dl_all);
                        caller_dl_all_open = 0u;
                    }
                    if (dl_a_saved != 0ull) {
                        *ac->io_prev_sz += m_ld32(m, (uint32_t)dl_a_saved + 0x24u);
                        t22_commit_dl_ordered(c, display, layer, dl_a_saved);
                    }

                    for (uint32_t ci = caller_prefix_hi; ci < n_chunks; ci++) {
                        if (ch_ocid[ci] < T22_HELPER_COUNT && (timed_out_mask & (1u << ch_ocid[ci])) != 0u) {
                            t22_host_fetch_add_rlx32(&p->stat_serial_fb, 1u);
                            continue;
                        }
                        if (ch_ran[ci] == 0u) {
                            if (ch_hi[ci] <= ch_lo[ci]) {
                                continue;
                            }
                            t22_host_fetch_add_rlx32(&p->stat_serial_fb, 1u);
                            if (timed_out_mask != 0u) {
                                continue;
                            }
                            // Clean DL-alloc failure -> run chunk serially in a fresh DL at ch_key[ci]!
                            t22_reset_draw_ctx_midpass_dl_state(m, draw_ctx);
                            t22_pin_core_cmd_pos_slot(m, dl_pool_va, caller_cid, caller_slot_idx++);
                            m_st64(m, ac->dl_name_va   + 0x00u, ss_vtbl);
                            m_st64(m, ac->dl_name_va   + 0x08u, empty_str);
                            m_st64(m, ac->step_name_va + 0x00u, ss_vtbl);
                            m_st64(m, ac->step_name_va + 0x08u, 0x039bedb8ull);
                            c->x[0] = (uint64_t)dl_pool_va;
                            c->x[1] = (uint64_t)draw_ctx;
                            c->x[2] = (uint64_t)ac->dl_name_va;
                            c->x[3] = (uint64_t)ac->step_name_va;
                            c->x[4] = (uint64_t)ch_key[ci];
                            t22_call_hle(c, hle_game_02a29b80, 0x02a29b80ull, 0x02a283c8ull);
                            uint32_t fb_dl = (uint32_t)c->x[0];
                            if (fb_dl != 0xffffffffu) {
                                t22_setup_model_draw_ctx(c, ctx_va, draw_ctx, scene, caller_cid,
                                                         w3, w4, w5, w6, w7, w8, arg38, view_idx,
                                                         pass_f34, pass_f3c, pass_f40, pass_f44, ring_obj);
                                (void)t22_exec_model_draw_range(c, ctx_va, items_ptr,
                                                                ch_lo[ci], ch_hi[ci],
                                                                w3, submesh, k_idx);
                                t22_close_model_draw_occ_query(c, ctx_va);
                                c->x[0] = (uint64_t)dl_pool_va;
                                c->x[1] = (uint64_t)fb_dl;
                                t22_call_hle(c, hle_game_02a29d10, 0x02a29d10ull, 0x02a285ccull);
                                uint64_t dl = c->x[0];
                                if (dl != 0ull) {
                                    m_st64(m, (uint32_t)dl + 0x30u, 0ull);
                                    if ((m_ld8(m, (uint32_t)dl + 0x258u) & 1u) != 0u) {
                                        *ac->io_prev_sz += m_ld32(m, (uint32_t)dl + 0x24u);
                                        t22_commit_dl_ordered(c, display, layer, dl);
                                    }
                                }
                            }
                            continue;
                        }
                        if (ch_ran[ci] == 1u && ch_dl[ci] != 0ull) {
                            *ac->io_prev_sz += m_ld32(m, (uint32_t)ch_dl[ci] + 0x24u);
                            t22_commit_dl_ordered(c, display, layer, ch_dl[ci]);
                        }
                    }

                    uint32_t tail_key = cur_key + 1u + n_chunks;
                    t22_md_open_tail_dl(c, caller_cid, dl_pool_va, draw_ctx,
                                        ac->dl_name_va, ac->step_name_va,
                                        ss_vtbl, empty_str, tail_key,
                                        caller_slot_idx++, ac->io_dl_all);
                    if (timed_out_mask != 0u && max_h_slots == 0u) {
                        max_h_slots = 1u;
                    }
                    *ac->io_sort_key    = tail_key;
                    *ac->io_caller_slot = caller_slot_idx;
                    *ac->io_helper_slot += max_h_slots;
                    if (r_hi < ucount) {
                        t22_setup_model_draw_ctx(c, ctx_va, draw_ctx, scene, caller_cid,
                                                 w3, w4, w5, w6, w7, w8, arg38, view_idx,
                                                 pass_f34, pass_f3c, pass_f40, pass_f44, ring_obj);
                    }
                }
                ac->owner_cpu = (uintptr_t)c;
            } else if (n_helpers == 0u) {
                t22_host_store_rel32(&s_t22_pool.fanout_lock, 0u);
                ac->owner_cpu = (uintptr_t)c;
                (void)t22_exec_model_draw_range(c, ctx_va, items_ptr, cur_lo, r_hi, w3, submesh, k_idx);
            } else {
            // Wave Q14.2 + Q15.2: Empirically optimal sweet-spot weighted splits:
            //   - 3-way (n_helpers == 2): 24% Core 1 / 38% Core 2 / 38% Core 0 (static 3-way flat DLs!)
            //   - 2-way (n_helpers == 1): 40% Core 1 / 60% helper
            uint32_t cut1;
            uint32_t cut2 = r_hi;
            if (n_helpers == 2u) {
                uint32_t pct1 = real_wiiu ? 36u : 24u;
                uint32_t pct2 = real_wiiu ? 68u : 62u;
                uint32_t w1 = (rem_weight * pct1 + 50u) / 100u;
                if (w1 < 1u) w1 = 1u;
                if (rem_weight >= 3u && w1 + 2u > rem_weight) w1 = rem_weight - 2u;
                uint32_t w2 = (rem_weight * pct2 + 50u) / 100u;
                if (w2 <= w1) w2 = w1 + 1u;
                if (rem_weight >= 3u && w2 >= rem_weight) w2 = rem_weight - 1u;
                cut1 = t22_md_find_weight_cut(m, items_ptr, cur_lo, r_hi,
                                              w3, filter_sub, submesh, pass_idx, w1, NULL);
                cut2 = t22_md_find_weight_cut(m, items_ptr, cur_lo, r_hi,
                                              w3, filter_sub, submesh, pass_idx, w2, NULL);
                if (rem_match >= 3u) {
                    if (cut1 <= cur_lo || cut1 >= r_hi) {
                        cut1 = t22_md_find_nth_match(m, items_ptr, cur_lo, r_hi,
                                                     w3, filter_sub, submesh, 1u);
                    }
                    if (cut2 <= cut1) {
                        cut2 = t22_md_find_nth_match(m, items_ptr, cut1, r_hi,
                                                     w3, filter_sub, submesh, 1u);
                    }
                    if (cut2 >= r_hi) {
                        uint32_t last_m = t22_md_find_last_match(m, items_ptr, cur_lo, r_hi,
                                                                 w3, filter_sub, submesh);
                        if (last_m > cut1 && last_m < r_hi) {
                            cut2 = last_m;
                        } else if (last_m > cur_lo && last_m < r_hi) {
                            uint32_t prev_m = t22_md_find_last_match(m, items_ptr, cur_lo, last_m,
                                                                     w3, filter_sub, submesh);
                            if (prev_m > cur_lo && prev_m < last_m) {
                                cut1 = prev_m;
                                cut2 = last_m;
                            }
                        }
                    }
                }
            } else {
                uint32_t pct_2w = real_wiiu ? 50u : 40u;
                uint32_t w1 = (rem_weight * pct_2w + 50u) / 100u;
                if (w1 < 1u) w1 = 1u;
                if (rem_weight >= 2u && w1 >= rem_weight) w1 = rem_weight - 1u;
                cut1 = t22_md_find_weight_cut(m, items_ptr, cur_lo, r_hi,
                                              w3, filter_sub, submesh, pass_idx, w1, NULL);
                if (rem_match >= 2u && (cut1 <= cur_lo || cut1 >= r_hi)) {
                    uint32_t last_m = t22_md_find_last_match(m, items_ptr, cur_lo, r_hi,
                                                             w3, filter_sub, submesh);
                    if (last_m > cur_lo && last_m < r_hi) {
                        cut1 = last_m;
                    }
                }
            }
            p->job_mode           = T22_JOB_MODEL_DRAW_SLICE;

            uint32_t h_lo[2] = { cut1, cut2 };
            uint32_t h_hi[2] = { (n_helpers == 2u) ? cut2 : r_hi, r_hi };
            uint32_t want_gen[2] = { 0u, 0u };

            p->stat_fanouts++;
            p->stat_coarse_splits++;
            p->stat_md_splits++;
            if (n_helpers >= 2u) {
                p->stat_coarse_3way_splits++;
                p->stat_md_3way_splits++;
            }
            if (is_late_join) {
                p->stat_coarse_late_joins += n_helpers;
                p->stat_md_late_joins     += n_helpers;
            }

            t22_host_fetch_add_rlx32(&p->in_layer_fanout, 1u);
            for (uint32_t hi = 0u; hi < n_helpers; hi++) {
                uint32_t cid          = helper_cids[hi];
                T22ModelDrawSlice *sl = &p->md_slices[cid];
                sl->item_lo   = h_lo[hi];
                sl->item_hi   = h_hi[hi];
                sl->sort_key  = cur_key + 1u + hi;
                sl->ran       = 0u;
                sl->dl_va     = 0ull;
                sl->dirty_tex = 0ull;

                T22HelperSlot *h = &p->helpers[cid];
                want_gen[hi] = h->work_gen + 1u;
                t22_wake_helper(h, want_gen[hi]);
            }

            // CONCURRENTLY on Caller Core: finish Slice A [cur_lo .. cut1) into ALREADY-OPEN dl_all!
            if (cut1 > cur_lo) {
                (void)t22_exec_model_draw_range(c, ctx_va, items_ptr, cur_lo, cut1, w3, submesh, k_idx);
            }
            t22_close_model_draw_occ_query(c, ctx_va);

            // Join all claimed helper cores & snapshot outputs BEFORE releasing fanout_lock!
            int      h_ok[2]    = { 1, 1 };
            int      h_ran[2]   = { 0, 0 };
            uint64_t h_dl[2]    = { 0ull, 0ull };
            uint64_t h_dirty[2] = { 0ull, 0ull };
            for (uint32_t hi = 0u; hi < n_helpers; hi++) {
                uint32_t cid     = helper_cids[hi];
                T22HelperSlot *h = &p->helpers[cid];
                h_ok[hi] = t22_wait_helper_done(p, h, want_gen[hi]);
                if (h_ok[hi]) {
                    t22_host_fetch_and32(&p->core_active_mask, ~(1u << cid));
                    h_ran[hi]   = (p->md_slices[cid].ran != 0u) ? 1 : 0;
                    h_dl[hi]    = p->md_slices[cid].dl_va;
                    h_dirty[hi] = p->md_slices[cid].dirty_tex;
                } else {
                    t22_quarantine_helper(p, h, want_gen[hi]);
                    h_ran[hi] = 0;
                }
            }
            t22_host_fetch_add_rlx32(&p->in_layer_fanout, 0xffffffffu);
            uint32_t fb_cnt = 0u;
            for (uint32_t hi = 0u; hi < n_helpers; hi++) {
                if (!h_ok[hi] || !h_ran[hi]) {
                    fb_cnt++;
                }
            }
            if (fb_cnt != 0u) {
                t22_host_fetch_add_rlx32(&p->stat_serial_fb, fb_cnt);
            }
            if (is_r2_md_unlock || is_r2_md_3way_upgrade) {
                uint32_t nonempty_h = 0u;
                for (uint32_t hi = 0u; hi < n_helpers; hi++) {
                    if (h_ok[hi] && h_ran[hi] && h_dl[hi] != 0ull) {
                        nonempty_h++;
                    }
                }
                if (is_r2_md_unlock && nonempty_h > 0u) {
                    t22_host_fetch_add_rlx32(&s_t22_pool.r2_frame_extra_dls, nonempty_h + 1u);
                } else if (is_r2_md_3way_upgrade && nonempty_h >= 2u) {
                    t22_host_fetch_add_rlx32(&s_t22_pool.r2_frame_extra_dls, 1u);
                }
            }
            // Release fanout_lock immediately now that all helpers are joined & outputs copied!
            t22_host_store_rel32(&s_t22_pool.fanout_lock, 0u);

            // OR-merge mDirtyTextureBitmask (+0x108) from all completed helpers
            for (uint32_t hi = 0u; hi < n_helpers; hi++) {
                if (h_ok[hi] && h_ran[hi] && h_dirty[hi] != 0ull) {
                    m_st64(m, draw_ctx + 0x108u, m_ld64(m, draw_ctx + 0x108u) | h_dirty[hi]);
                }
            }

            // Commit dl_all (`cur_key`) + helper DLs (`cur_key+1`, `cur_key+2`) in EXACT ascending order!
            uint32_t tail_key    = cur_key + 1u + n_helpers;
            int      dl_a_closed = 0;
            int      ctx_dirty   = 0;
            for (uint32_t hi = 0u; hi < n_helpers; hi++) {
                if (!h_ok[hi]) {
                    continue; // Quarantined helper -> NEVER re-run in-flight slice concurrently!
                }
                if (!h_ran[hi]) {
                    // Clean DL-alloc failure -> run slice serially at exact position!
                    if (dl_a_closed && *ac->io_dl_all == 0xffffffffu) {
                        t22_md_open_tail_dl(c, caller_cid, dl_pool_va, draw_ctx,
                                            ac->dl_name_va, ac->step_name_va,
                                            ss_vtbl, empty_str, tail_key,
                                            (*ac->io_caller_slot)++, ac->io_dl_all);
                        t22_setup_model_draw_ctx(c, ctx_va, draw_ctx, scene, caller_cid,
                                                 w3, w4, w5, w6, w7, w8, arg38, view_idx,
                                                 pass_f34, pass_f3c, pass_f40, pass_f44, ring_obj);
                        ctx_dirty = 0;
                    }
                    if (h_hi[hi] > h_lo[hi]) {
                        (void)t22_exec_model_draw_range(c, ctx_va, items_ptr, h_lo[hi], h_hi[hi],
                                                        w3, submesh, k_idx);
                    }
                    continue;
                }
                if (h_dl[hi] != 0ull) {
                    if (!dl_a_closed) {
                        t22_close_model_draw_occ_query(c, ctx_va);
                        uint64_t dl_a = t22_close_caller_dl_no_commit(c, dl_pool_va, draw_ctx,
                                                                      ac->io_dl_all);
                        if (dl_a != 0ull) {
                            *ac->io_prev_sz += m_ld32(m, (uint32_t)dl_a + 0x24u);
                            t22_commit_dl_ordered(c, display, layer, dl_a);
                        }
                        dl_a_closed = 1;
                        ctx_dirty   = 1;
                    }
                    *ac->io_prev_sz += m_ld32(m, (uint32_t)h_dl[hi] + 0x24u);
                    t22_commit_dl_ordered(c, display, layer, h_dl[hi]);
                }
            }

            if (dl_a_closed) {
                if (*ac->io_dl_all == 0xffffffffu) {
                    t22_md_open_tail_dl(c, caller_cid, dl_pool_va, draw_ctx,
                                        ac->dl_name_va, ac->step_name_va,
                                        ss_vtbl, empty_str, tail_key,
                                        (*ac->io_caller_slot)++, ac->io_dl_all);
                }
                *ac->io_sort_key = tail_key;
                (*ac->io_helper_slot)++;
                if (r_hi < ucount && ctx_dirty) {
                    t22_setup_model_draw_ctx(c, ctx_va, draw_ctx, scene, caller_cid,
                                             w3, w4, w5, w6, w7, w8, arg38, view_idx,
                                             pass_f34, pass_f3c, pass_f40, pass_f44, ring_obj);
                }
            }
            ac->owner_cpu = (uintptr_t)c;
            }
        } else if (cur_lo < r_hi) {
            // No helper ever became dormant -> finish remaining [cur_lo .. r_hi) in dl_all (0 extra DLs!)
            (void)t22_exec_model_draw_range(c, ctx_va, items_ptr, cur_lo, r_hi, w3, submesh, k_idx);
        }

        cursor = r_hi;
    }

    // 3. Run any non-whitelisted trailing suffix [cursor .. ucount) serially!
    if (cursor < ucount) {
        (void)t22_exec_model_draw_range(c, ctx_va, items_ptr, cursor, ucount, w3, submesh, k_idx);
    }

    t22_close_model_draw_occ_query(c, ctx_va);
    c->sp = saved_sp;
    ac->md_active = 0u;
    ac->owner_cpu = (uintptr_t)c;
    return 1;
}

// ============================================================================
// Wave M: Shared Intra-List 2-Way / 3-Way Active-Node SMP Helper
// Used by BOTH t12_nvn.c (0x0166d670 FieldMap::draw) AND t28_world_hot.c
// (0x01760550 WorldField::bindAndDraw).
//   - Triggers when n_active >= 16 (2-way with Core 2; 3-way with guarded Core 0
//     when n_active >= 40 && !g_gx2_replaying && !g_gx2_fifo_pending).
//   - Caller records nodes[0..cut1) into ALREADY-OPEN dl_all (which already holds
//     the caller's shader/blend/DS/RT preamble at cur_key), helpers record
//     nodes[cut1..cut2) and [cut2..n_active) into private flat depth-1 DLs at
//     fixed non-drifting pool origins (cur_key+1, cur_key+2), OR-merges
//     draw_ctx+0x108 (mDirtyTextureBitmask), commits in exact ascending order,
//     and reopens tail DL at cur_key+1+n_helpers.
// ============================================================================
ACNH_HOT int t22_try_active_list_smp(
    Cpu *c, uint32_t self_va, uint32_t draw_ctx_va,
    const uint32_t *nodes, uint32_t n_active, uint32_t pass_idx,
    void (*exec_slice_fn)(Cpu *c, uint32_t self_va, uint32_t draw_ctx_va,
                          const uint32_t *nodes, uint32_t lo, uint32_t hi,
                          uint32_t pass_idx)) {
    if (__builtin_expect(g_t22_render_smp_enable == 0u ||
                         g_t22_model_draw_smp_enable == 0u ||
                         n_active < T22_AL_MIN_ACTIVE ||
                         nodes == NULL ||
                         exec_slice_fn == NULL, 0)) {
        return 0;
    }
    uint32_t caller_cid = t22_get_sead_core_id(c);
    if (__builtin_expect(caller_cid >= T22_HELPER_COUNT, 0)) {
        return 0;
    }
    T22ActiveCoarseCtx *ac = &s_t22_pool.active_coarse[caller_cid];
    if (__builtin_expect(ac->owner_cpu != (uintptr_t)c ||
                         ac->draw_ctx == 0u, 1)) {
        return 0;
    }
    if (__builtin_expect(ac->io_dl_all == NULL || *ac->io_dl_all == 0xffffffffu, 0)) {
        return 0;
    }
    if (*ac->io_caller_slot >= T22_FIXED_SLOT_CAP || *ac->io_helper_slot >= T22_FIXED_SLOT_CAP ||
        (*ac->io_sort_key + 4u) > ac->max_sort_key) {
        return 0;
    }

    uint8_t *m             = c->mem;
    uint32_t real_dctx     = ac->draw_ctx;
    uint32_t indirect_mode = 0u;
    uint32_t orig_p9       = 0u;
    if (draw_ctx_va != real_dctx) {
        // Support indirect gsys::ModelUnit::DrawArg* (WorldField::bindAndDraw 0x01760550):
        //   [draw_ctx_va + 0x00] = ModelDrawContext* p9
        //   [p9          + 0x18] = agl::DrawContext* == ac->draw_ctx
        uint64_t arena_hi = (g_guest_arena_size != 0u)
                          ? ((uint64_t)GUEST_LO + (uint64_t)g_guest_arena_size)
                          : 0x40000000ull;
        if ((uint64_t)draw_ctx_va < (uint64_t)GUEST_LO ||
            (uint64_t)draw_ctx_va + 0x40ull > arena_hi) {
            return 0;
        }
        orig_p9 = m_ldp32(m, draw_ctx_va + 0x00u);
        if ((uint64_t)orig_p9 < (uint64_t)GUEST_LO ||
            (uint64_t)orig_p9 + 0x80ull > arena_hi ||
            m_ldp32(m, orig_p9 + 0x18u) != real_dctx) {
            return 0;
        }
        indirect_mode = 1u;
    }

    uint32_t display    = ac->display;
    uint32_t layer      = ac->layer;
    uint32_t dl_pool_va = ac->dl_pool_va;
    if (dl_pool_va != 0u) {
        uint32_t c_arena = dl_pool_va + caller_cid * 0x28u;
        uint32_t c_pos   = m_ld32(m, c_arena + 0x98u);
        uint32_t c_cap   = m_ld32(m, c_arena + 0x9cu);
        if (t22_cmd_arena_is_full(c_pos, c_cap)) {
            return 0;
        }
    }

    uint32_t dl_cap   = m_ld32(m, dl_pool_va + 0x100u);
    uint32_t arr_cap  = m_ld32(m, display + 0xc2cu);
    uint32_t dl_used  = m_ld32_relaxed(m, dl_pool_va + 0x80u);
    uint32_t arr_used = m_ld32_relaxed(m, display + 0xc28u);
    if ((dl_cap != 0u && dl_used + 18u > dl_cap) ||
        (arr_cap != 0u && arr_used + 10u > arr_cap)) {
        return 0;
    }

    if (!t22_pool_ensure_init(c)) {
        return 0;
    }

    // Reap completed Core-2 DepthShadow non-blockingly before claiming ActiveList helpers!
    t22_poll_reap_depth_shadow_c2(c);

    // Wave Q8 (Cut A4): Lower 3-way threshold to 9 on Wii U (24 on host tests) and keep
    // late-join chunking for n_helpers == 0 (or n_helpers == 1 with want == 2).
    const bool al_real_wiiu = rt_is_real_wiiu();
    uint32_t want = (n_active >= T22_AL_3WAY_MIN_ACTIVE &&
                     (dl_cap == 0u || dl_used + 20u <= dl_cap) &&
                     (arr_cap == 0u || arr_used + 12u <= arr_cap)) ? 2u : 1u;
    uint32_t helper_cids[2] = { 0xffffffffu, 0xffffffffu };
    uint32_t n_helpers = t22_try_claim_md_helpers(m, caller_cid, dl_pool_va, want, helper_cids);
    bool lock_held_zero_helpers = false;
    if (n_helpers == 0u) {
        uint32_t cur_key_chk  = *ac->io_sort_key;
        uint32_t al_tail_unlk = (caller_cid == 0u) ? t22_host_load_rlx32(&s_t22_pool.tail_unlocked) : 0u;
        bool main_l3d_blocks  = (caller_cid != 0u &&
                                 t22_host_load_rlx32(&s_t22_pool.main_l3d_active) != 0u);
        bool al_lj_window     = (al_tail_unlk == 0u)
                              ? (t22_host_load_rlx32(&s_t22_pool.in_layer_fanout) != 0u &&
                                 n_active >= T22_AL_3WAY_MIN_ACTIVE)
                              : (n_active >= (al_real_wiiu ? 8u : 16u) &&
                                 t22_host_load_rlx32(&s_t22_pool.in_draw_wave) != 0u &&
                                 (s_t22_pool.wm_workers[2] != 0u || s_t22_pool.wm_workers[1] != 0u));
        bool can_late_join_al =
            !main_l3d_blocks &&
            al_lj_window &&
            (cur_key_chk + T22_MAX_MD_CHUNKS + 2u) <= ac->max_sort_key &&
            (*ac->io_caller_slot + 2u) < T22_FIXED_SLOT_CAP &&
            (*ac->io_helper_slot + 2u) < T22_FIXED_SLOT_CAP &&
            (dl_cap == 0u || dl_used + T22_MAX_MD_CHUNKS + 16u <= dl_cap) &&
            (arr_cap == 0u || arr_used + T22_MAX_MD_CHUNKS + 8u <= arr_cap);
        if (can_late_join_al) {
            bool any_arena_ok = false;
            for (uint32_t k = 0u; k < T22_HELPER_COUNT; k++) {
                if (k != caller_cid && t22_md_helper_arena_ok(m, dl_pool_va, k)) {
                    any_arena_ok = true;
                    break;
                }
            }
            if (any_arena_ok && t22_host_cas32(&s_t22_pool.fanout_lock, 0u, 1u) != 0u) {
                if (t22_reap_quarantined_helpers(&s_t22_pool) == 0u) {
                    lock_held_zero_helpers = true;
                } else {
                    t22_host_store_rel32(&s_t22_pool.fanout_lock, 0u);
                }
            }
        }
        if (!lock_held_zero_helpers) {
            return 0;
        }
    }
    if (want == 2u && n_helpers == 1u) {
        uint32_t extra = t22_try_claim_second_md_helper(m, caller_cid, dl_pool_va, helper_cids[0]);
        if (extra != 0xffffffffu) {
            helper_cids[n_helpers++] = extra;
        }
    }

    // fanout_lock == 1 is HELD here; block re-entrant splits during caller slice execution.
    ac->owner_cpu = 0u;

    T22RenderSmpPool *p = &s_t22_pool;
    uint32_t cur_key    = *ac->io_sort_key;
    // Wave Q14.2 + Q15.2: Empirically optimal sweet-spot fork-join splits:
    //   - 3-way (n_helpers == 2): 24% Core 1 / 38% Core 2 / 38% Core 0
    //   - 2-way (n_helpers == 1): 40% Core 1 / 60% helper
    uint32_t cut1;
    uint32_t cut2 = n_active;
    if (n_helpers == 2u) {
        uint32_t pct1 = al_real_wiiu ? 36u : 24u;
        uint32_t pct2 = al_real_wiiu ? 68u : 62u;
        cut1 = (n_active * pct1 + 50u) / 100u;
        if (cut1 < 1u) cut1 = 1u;
        if (n_active >= 3u && cut1 + 2u > n_active) cut1 = n_active - 2u;
        cut2 = (n_active * pct2 + 50u) / 100u;
        if (cut2 <= cut1) cut2 = cut1 + 1u;
        if (n_active >= 3u && cut2 >= n_active) cut2 = n_active - 1u;
    } else if (n_helpers == 1u && n_active >= 2u) {
        uint32_t pct_2w = al_real_wiiu ? 50u : 40u;
        cut1 = (n_active * pct_2w + 50u) / 100u;
        if (cut1 >= n_active) cut1 = n_active - 1u;
        if (cut1 == 0u) cut1 = 1u;
    } else {
        cut1 = n_active;
    }

    uint32_t empty_ptr  = m_ldp32(m, 0x042d07a8u);
    uint32_t slot_ptr   = m_ldp32(m, 0x042d2198u);
    uint64_t ss_vtbl    = m_ld64(m, 0x042d0668u) + 0x10ull;
    uint64_t empty_str  = m_ld64(m, empty_ptr + 0x08u);

    p->mem              = m;
    p->fpcr             = c->fpcr;
    p->display_va       = display;
    p->layer_va         = layer;
    p->dl_pool_va       = dl_pool_va;
    p->ss_vtbl          = ss_vtbl;
    p->empty_cstr       = empty_str;
    p->caller_tp_va     = (c->tpidrro != 0ull) ? m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u) : 0u;
    p->sead_core_slot   = (slot_ptr != 0u) ? m_ld32(m, slot_ptr) : 0xffffffffu;
    p->coarse_slot_base = *ac->io_helper_slot;
    memcpy(p->draw_ctx_snap, m + real_dctx, T22_DRAW_CTX_SNAP_SIZE);

    p->al_self_va       = self_va;
    p->al_pass_idx      = pass_idx;
    p->al_indirect_mode = indirect_mode;
    p->al_nodes         = nodes;
    p->al_exec_fn       = exec_slice_fn;
    if (indirect_mode != 0u) {
        memcpy(p->al_arg_snap, m + draw_ctx_va, sizeof(p->al_arg_snap));
        memcpy(p->al_p9_snap,  m + orig_p9,     sizeof(p->al_p9_snap));
    }

    // Wave Q8 (Cut A1): When n_helpers == 2 are ALREADY claimed at t=0, dispatch static 3-way
    // balanced slices (1 flat DL per core via T22_JOB_ACTIVE_LIST_SLICE, ZERO c_open_dl churn!).
    // Keep dynamic use_al_chunks ONLY for late-join (n_helpers == 0, or n_helpers == 1 with want == 2).
    // Wave W.8.2: Keep dynamic use_al_chunks ONLY for genuine late-join (n_helpers < want)
    // or active AudRen on Core 2 with large n_active >= 48 (avoiding chunk churn when
    // helpers are already claimed at t=0 and !audren!).
    uint32_t w1_va_al      = p->wm_workers[1];
    uint32_t c0_al_idle    = (w1_va_al == 0u || m_ld32(m, w1_va_al + 0x128u) <= 1u) ? 1u : 0u;
    bool     c2_al_claimed = (n_helpers >= 1u && helper_cids[0] == 2u) ||
                             (n_helpers >= 2u && helper_cids[1] == 2u);
    uint32_t use_al_chunks =
        ((lock_held_zero_helpers ||
          (want == 2u && n_helpers == 1u &&
           (al_real_wiiu
                ? ((c0_al_idle != 0u || t22_gx2_busy() == 0u) && n_active >= 24u)
                : (c0_al_idle != 0u && n_active >= T22_AL_3WAY_MIN_ACTIVE))) ||
          (al_real_wiiu &&
           c2_al_claimed && t22_audren_active() != 0u &&
           n_active >= 48u &&
           (*ac->io_caller_slot + 4u) < T22_FIXED_SLOT_CAP &&
           (*ac->io_helper_slot + 4u) < T22_FIXED_SLOT_CAP &&
           (dl_cap == 0u || dl_used + T22_MAX_MD_CHUNKS + 16u <= dl_cap) &&
           (arr_cap == 0u || arr_used + T22_MAX_MD_CHUNKS + 8u <= arr_cap))) &&
         (cur_key + T22_MAX_MD_CHUNKS + 2u) <= ac->max_sort_key &&
         (*ac->io_caller_slot + 2u) < T22_FIXED_SLOT_CAP &&
         (*ac->io_helper_slot + 2u) < T22_FIXED_SLOT_CAP) ? 1u : 0u;

    if (use_al_chunks != 0u) {
        uint32_t n_chunks;
        if (n_helpers == 0u) {
            n_chunks = (n_active >= 48u) ? 6u : 4u;
            uint32_t lo0 = n_active / (n_chunks * 2u);
            if (lo0 < 4u) lo0 = 4u;
            if (lo0 >= n_active) lo0 = n_active >> 1;
            uint32_t rem_n = n_active - lo0;
            for (uint32_t ci = 0u; ci < n_chunks; ci++) {
                p->al_chunks[ci].lo = (ci == 0u) ? 0u : (lo0 + (rem_n * (ci - 1u)) / (n_chunks - 1u));
                p->al_chunks[ci].hi = (ci == 0u) ? lo0 : (lo0 + (rem_n * ci) / (n_chunks - 1u));
                p->al_chunks[ci].sort_key  = cur_key + ci;
                p->al_chunks[ci].ran       = 0u;
                p->al_chunks[ci].owner_cid = 0xffffffffu;
                p->al_chunks[ci].dl_va     = 0ull;
                p->al_chunks[ci].dirty_tex = 0ull;
            }
        } else {
            n_chunks = (n_helpers == 2u) ? ((n_active >= 96u) ? 6u : 5u) : ((n_active >= 48u) ? 6u : 4u);
            for (uint32_t ci = 0u; ci < n_chunks; ci++) {
                p->al_chunks[ci].lo        = (n_active * ci) / n_chunks;
                p->al_chunks[ci].hi        = (n_active * (ci + 1u)) / n_chunks;
                p->al_chunks[ci].sort_key  = cur_key + ci;
                p->al_chunks[ci].ran       = 0u;
                p->al_chunks[ci].owner_cid = 0xffffffffu;
                p->al_chunks[ci].dl_va     = 0ull;
                p->al_chunks[ci].dirty_tex = 0ull;
            }
        }
        p->al_n_chunks = n_chunks;
        p->al_init_chunk[0]     = 0xffffffffu;
        p->al_init_chunk[1]     = 0xffffffffu;
        p->al_init_chunk[2]     = 0xffffffffu;
        p->helper_slots_used[0] = 0u;
        p->helper_slots_used[1] = 0u;
        p->helper_slots_used[2] = 0u;
        if (n_helpers == 2u) {
            p->al_init_chunk[helper_cids[0]] = 1u;
            p->al_init_chunk[helper_cids[1]] = 2u;
            t22_host_store_rlx32(&p->al_next_chunk, 3u);
        } else {
            t22_host_store_rlx32(&p->al_next_chunk, 1u);
        }
        p->job_mode = T22_JOB_ACTIVE_LIST_CHUNKS;

        int counted_split = 0;
        int counted_3way  = 0;
        if (n_helpers > 0u) {
            p->stat_fanouts++;
            p->stat_coarse_splits++;
            counted_split = 1;
            if (n_helpers >= 2u) {
                p->stat_coarse_3way_splits++;
                counted_3way = 1;
            }
        }

        // Wave Q5/Q6: Hold in_layer_fanout refcount until AFTER t22_wait_helper_done!
        t22_host_fetch_add_rlx32(&p->in_layer_fanout, 1u);

        uint32_t want_gen[2] = { 0u, 0u };
        for (uint32_t hi = 0u; hi < n_helpers; hi++) {
            uint32_t cid     = helper_cids[hi];
            T22HelperSlot *h = &p->helpers[cid];
            want_gen[hi] = h->work_gen + 1u;
            t22_wake_helper(h, want_gen[hi]);
        }

        // Caller executes Chunk 0 directly in already-open dl_all (`cur_key`)!
        if (p->al_chunks[0].hi > p->al_chunks[0].lo) {
            exec_slice_fn(c, self_va, draw_ctx_va, nodes,
                          p->al_chunks[0].lo, p->al_chunks[0].hi, pass_idx);
        }
        t22_host_store_rlx32(&p->al_chunks[0].owner_cid, caller_cid);
        t22_host_store_rlx32(&p->al_chunks[0].ran, 2u);

        uint32_t caller_dl_all_open = 1u;
        uint32_t caller_prefix_hi   = 1u;
        uint32_t caller_slot_idx    = *ac->io_caller_slot;
        uint64_t dl_a_saved         = 0ull;
        uint32_t c_open_dl          = 0xffffffffu;
        uint32_t c_open_fci         = 0u;
        uint32_t c_open_nci         = 0xffffffffu;

        for (;;) {
            uint32_t peek_next = t22_host_load_rlx32(&p->al_next_chunk);
            if (n_helpers < want && peek_next < n_chunks) {
                uint32_t rem_chunks = n_chunks - peek_next;
                uint32_t max_new    = want - n_helpers;
                if (max_new > rem_chunks) {
                    max_new = rem_chunks;
                }
                uint32_t claimed_now = 0u;
                t22_poll_reap_depth_shadow_c2(c);
                while (claimed_now < max_new) {
                    uint32_t already = (n_helpers > 0u) ? helper_cids[0] : 0xffffffffu;
                    uint32_t extra = t22_try_claim_second_md_helper(m, caller_cid, dl_pool_va,
                                                                    already);
                    if (extra == 0xffffffffu) {
                        break;
                    }
                    // Refresh draw_ctx_snap ONLY before waking the very first helper (0 races!)
                    if (n_helpers == 0u) {
                        memcpy(p->draw_ctx_snap, m + real_dctx, T22_DRAW_CTX_SNAP_SIZE);
                        if (!counted_split) {
                            p->stat_fanouts++;
                            p->stat_coarse_splits++;
                            counted_split = 1;
                        }
                    }
                    helper_cids[n_helpers] = extra;
                    T22HelperSlot *eh = &p->helpers[extra];
                    uint32_t wg = eh->work_gen + 1u;
                    want_gen[n_helpers] = wg;
                    n_helpers++;
                    claimed_now++;
                    p->stat_coarse_late_joins++;
                    if (n_helpers >= 2u && !counted_3way) {
                        p->stat_coarse_3way_splits++;
                        counted_3way = 1;
                    }
                    t22_wake_helper(eh, wg);
                }
                if (claimed_now > 0u && claimed_now >= rem_chunks) {
                    break;
                }
            }

            uint32_t ci = t22_host_fetch_add_rlx32(&p->al_next_chunk, 1u);
            if (ci >= n_chunks) {
                break;
            }
            T22ActiveListChunk *ch = &p->al_chunks[ci];
            if (caller_dl_all_open && ci == caller_prefix_hi) {
                if (ch->hi > ch->lo) {
                    exec_slice_fn(c, self_va, draw_ctx_va, nodes, ch->lo, ch->hi, pass_idx);
                }
                t22_host_store_rlx32(&ch->owner_cid, caller_cid);
                t22_host_store_rlx32(&ch->ran, 2u);
                caller_prefix_hi = ci + 1u;
            } else {
                ch->dl_va     = 0ull;
                ch->dirty_tex = 0ull;
                t22_host_store_rlx32(&ch->owner_cid, caller_cid);
                t22_host_store_rlx32(&ch->ran, 0u);
                if (ch->hi <= ch->lo) {
                    if (c_open_dl != 0xffffffffu && ci == c_open_nci) {
                        t22_host_store_rlx32(&ch->ran, 2u);
                        c_open_nci = ci + 1u;
                    } else {
                        t22_host_store_rlx32(&ch->ran, 1u);
                    }
                    continue;
                }
                if (caller_dl_all_open) {
                    dl_a_saved = t22_close_caller_dl_no_commit(c, dl_pool_va, real_dctx,
                                                               ac->io_dl_all);
                    caller_dl_all_open = 0u;
                }
                if (c_open_dl != 0xffffffffu && ci == c_open_nci) {
                    if (ch->hi > ch->lo) {
                        exec_slice_fn(c, self_va, draw_ctx_va, nodes, ch->lo, ch->hi, pass_idx);
                    }
                    t22_host_store_rlx32(&ch->ran, 2u);
                    c_open_nci = ci + 1u;
                } else {
                    if (c_open_dl != 0xffffffffu) {
                        uint64_t fdl = t22_close_caller_dl_no_commit(c, dl_pool_va, real_dctx, &c_open_dl);
                        p->al_chunks[c_open_fci].dl_va = fdl;
                        t22_host_store_rlx32(&p->al_chunks[c_open_fci].ran, 1u);
                    }
                    t22_reset_draw_ctx_midpass_dl_state(m, real_dctx);
                    t22_pin_core_cmd_pos_slot(m, dl_pool_va, caller_cid, caller_slot_idx++);
                    m_st64(m, ac->dl_name_va   + 0x00u, ss_vtbl);
                    m_st64(m, ac->dl_name_va   + 0x08u, empty_str);
                    m_st64(m, ac->step_name_va + 0x00u, ss_vtbl);
                    m_st64(m, ac->step_name_va + 0x08u, 0x039bedb8ull);
                    c->x[0] = (uint64_t)dl_pool_va;
                    c->x[1] = (uint64_t)real_dctx;
                    c->x[2] = (uint64_t)ac->dl_name_va;
                    c->x[3] = (uint64_t)ac->step_name_va;
                    c->x[4] = (uint64_t)ch->sort_key;
                    t22_call_hle(c, hle_game_02a29b80, 0x02a29b80ull, 0x02a283c8ull);
                    uint32_t c_dl = (uint32_t)c->x[0];
                    if (c_dl != 0xffffffffu) {
                        c_open_dl  = c_dl;
                        c_open_fci = ci;
                        c_open_nci = ci + 1u;
                        if (ch->hi > ch->lo) {
                            exec_slice_fn(c, self_va, draw_ctx_va, nodes, ch->lo, ch->hi, pass_idx);
                        }
                    }
                }
            }
        }

        if (n_helpers == 0u) {
            // Zero helpers ever joined: all chunks ran contiguously in caller's open dl_all!
            // 0 extra DLs, 0 slots consumed, 0 sort keys consumed!
            t22_host_fetch_add_rlx32(&p->in_layer_fanout, 0xffffffffu);
            t22_host_store_rel32(&s_t22_pool.fanout_lock, 0u);
            ac->owner_cpu = (uintptr_t)c;
            return 1;
        }

        if (c_open_dl != 0xffffffffu) {
            uint64_t fdl = t22_close_caller_dl_no_commit(c, dl_pool_va, real_dctx, &c_open_dl);
            p->al_chunks[c_open_fci].dl_va = fdl;
            t22_host_store_rlx32(&p->al_chunks[c_open_fci].ran, 1u);
        }

        uint32_t timed_out_mask = 0u;
        uint32_t max_h_slots    = 0u;
        for (uint32_t hi = 0u; hi < n_helpers; hi++) {
            uint32_t cid     = helper_cids[hi];
            T22HelperSlot *h = &p->helpers[cid];
            if (t22_wait_helper_done(p, h, want_gen[hi])) {
                t22_host_fetch_and32(&p->core_active_mask, ~(1u << cid));
                if (p->helper_slots_used[cid] > max_h_slots) {
                    max_h_slots = p->helper_slots_used[cid];
                }
            } else {
                t22_quarantine_helper(p, h, want_gen[hi]);
                timed_out_mask |= (1u << cid);
            }
        }
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        t22_host_fetch_add_rlx32(&p->in_layer_fanout, 0xffffffffu);

        uint32_t ch_ran[T22_MAX_MD_CHUNKS];
        uint32_t ch_ocid[T22_MAX_MD_CHUNKS];
        uint64_t ch_dl[T22_MAX_MD_CHUNKS];
        uint64_t ch_dirty[T22_MAX_MD_CHUNKS];
        uint32_t ch_lo[T22_MAX_MD_CHUNKS];
        uint32_t ch_hi[T22_MAX_MD_CHUNKS];
        uint32_t ch_key[T22_MAX_MD_CHUNKS];
        for (uint32_t ci = 0u; ci < n_chunks; ci++) {
            ch_ran[ci]   = (timed_out_mask == 0u)
                         ? t22_host_load_rlx32(&p->al_chunks[ci].ran)
                         : t22_host_load_acq32(&p->al_chunks[ci].ran);
            ch_ocid[ci]  = t22_host_load_rlx32(&p->al_chunks[ci].owner_cid);
            ch_dl[ci]    = p->al_chunks[ci].dl_va;
            ch_dirty[ci] = p->al_chunks[ci].dirty_tex;
            ch_lo[ci]    = p->al_chunks[ci].lo;
            ch_hi[ci]    = p->al_chunks[ci].hi;
            ch_key[ci]   = p->al_chunks[ci].sort_key;
        }
        t22_host_store_rel32(&s_t22_pool.fanout_lock, 0u);

        for (uint32_t ci = caller_prefix_hi; ci < n_chunks; ci++) {
            if (ch_ran[ci] == 1u && ch_ocid[ci] != caller_cid &&
                (ch_ocid[ci] >= T22_HELPER_COUNT || (timed_out_mask & (1u << ch_ocid[ci])) == 0u) &&
                ch_dirty[ci] != 0ull) {
                m_st64(m, real_dctx + 0x108u, m_ld64(m, real_dctx + 0x108u) | ch_dirty[ci]);
            }
        }

        bool any_al_tail_work = (timed_out_mask != 0u);
        if (!any_al_tail_work) {
            for (uint32_t ci = caller_prefix_hi; ci < n_chunks; ci++) {
                if ((ch_ran[ci] == 0u && ch_hi[ci] > ch_lo[ci]) ||
                    (ch_ran[ci] == 1u && ch_dl[ci] != 0ull)) {
                    any_al_tail_work = true;
                    break;
                }
            }
        }

        if (caller_dl_all_open && !any_al_tail_work) {
            *ac->io_helper_slot += max_h_slots;
            ac->owner_cpu = (uintptr_t)c;
            return 1;
        }

        if (caller_dl_all_open) {
            dl_a_saved = t22_close_caller_dl_no_commit(c, dl_pool_va, real_dctx, ac->io_dl_all);
            caller_dl_all_open = 0u;
        }
        if (dl_a_saved != 0ull) {
            *ac->io_prev_sz += m_ld32(m, (uint32_t)dl_a_saved + 0x24u);
            t22_commit_dl_ordered(c, display, layer, dl_a_saved);
        }

        for (uint32_t ci = caller_prefix_hi; ci < n_chunks; ci++) {
            if (ch_ocid[ci] < T22_HELPER_COUNT && (timed_out_mask & (1u << ch_ocid[ci])) != 0u) {
                t22_host_fetch_add_rlx32(&p->stat_serial_fb, 1u);
                continue;
            }
            if (ch_ran[ci] == 0u) {
                if (ch_hi[ci] <= ch_lo[ci]) {
                    continue;
                }
                t22_host_fetch_add_rlx32(&p->stat_serial_fb, 1u);
                if (timed_out_mask != 0u) {
                    continue;
                }
                t22_reset_draw_ctx_midpass_dl_state(m, real_dctx);
                t22_pin_core_cmd_pos_slot(m, dl_pool_va, caller_cid, caller_slot_idx++);
                m_st64(m, ac->dl_name_va   + 0x00u, ss_vtbl);
                m_st64(m, ac->dl_name_va   + 0x08u, empty_str);
                m_st64(m, ac->step_name_va + 0x00u, ss_vtbl);
                m_st64(m, ac->step_name_va + 0x08u, 0x039bedb8ull);
                c->x[0] = (uint64_t)dl_pool_va;
                c->x[1] = (uint64_t)real_dctx;
                c->x[2] = (uint64_t)ac->dl_name_va;
                c->x[3] = (uint64_t)ac->step_name_va;
                c->x[4] = (uint64_t)ch_key[ci];
                t22_call_hle(c, hle_game_02a29b80, 0x02a29b80ull, 0x02a283c8ull);
                uint32_t fb_dl = (uint32_t)c->x[0];
                if (fb_dl != 0xffffffffu) {
                    exec_slice_fn(c, self_va, draw_ctx_va, nodes, ch_lo[ci], ch_hi[ci], pass_idx);
                    c->x[0] = (uint64_t)dl_pool_va;
                    c->x[1] = (uint64_t)fb_dl;
                    t22_call_hle(c, hle_game_02a29d10, 0x02a29d10ull, 0x02a285ccull);
                    uint64_t dl = c->x[0];
                    if (dl != 0ull) {
                        m_st64(m, (uint32_t)dl + 0x30u, 0ull);
                        if ((m_ld8(m, (uint32_t)dl + 0x258u) & 1u) != 0u) {
                            *ac->io_prev_sz += m_ld32(m, (uint32_t)dl + 0x24u);
                            t22_commit_dl_ordered(c, display, layer, dl);
                        }
                    }
                }
                continue;
            }
            if (ch_ran[ci] == 1u && ch_dl[ci] != 0ull) {
                *ac->io_prev_sz += m_ld32(m, (uint32_t)ch_dl[ci] + 0x24u);
                t22_commit_dl_ordered(c, display, layer, ch_dl[ci]);
            }
        }

        uint32_t tail_key = cur_key + 1u + n_chunks;
        t22_md_open_tail_dl(c, caller_cid, dl_pool_va, real_dctx,
                            ac->dl_name_va, ac->step_name_va,
                            ss_vtbl, empty_str, tail_key,
                            caller_slot_idx++, ac->io_dl_all);
        if (timed_out_mask != 0u && max_h_slots == 0u) {
            max_h_slots = 1u;
        }
        *ac->io_sort_key    = tail_key;
        *ac->io_caller_slot = caller_slot_idx;
        *ac->io_helper_slot += max_h_slots;
        ac->owner_cpu = (uintptr_t)c;
        return 1;
    }
    if (n_helpers == 0u) {
        t22_host_store_rel32(&s_t22_pool.fanout_lock, 0u);
        ac->owner_cpu = (uintptr_t)c;
        return 0;
    }

    p->job_mode         = T22_JOB_ACTIVE_LIST_SLICE;

    uint32_t h_lo[2]     = { cut1, cut2 };
    uint32_t h_hi[2]     = { (n_helpers == 2u) ? cut2 : n_active, n_active };
    uint32_t want_gen[2] = { 0u, 0u };

    p->stat_fanouts++;
    p->stat_coarse_splits++;
    if (n_helpers >= 2u) {
        p->stat_coarse_3way_splits++;
    }

    t22_host_fetch_add_rlx32(&p->in_layer_fanout, 1u);
    for (uint32_t hi = 0u; hi < n_helpers; hi++) {
        uint32_t cid           = helper_cids[hi];
        T22ActiveListSlice *sl = &p->al_slices[cid];
        sl->lo        = h_lo[hi];
        sl->hi        = h_hi[hi];
        sl->sort_key  = cur_key + 1u + hi;
        sl->ran       = 0u;
        sl->dl_va     = 0ull;
        sl->dirty_tex = 0ull;

        T22HelperSlot *h = &p->helpers[cid];
        want_gen[hi] = h->work_gen + 1u;
        t22_wake_helper(h, want_gen[hi]);
    }

    // CONCURRENTLY on Caller Core: execute Slice A [0 .. cut1) into ALREADY-OPEN dl_all!
    if (cut1 > 0u) {
        exec_slice_fn(c, self_va, draw_ctx_va, nodes, 0u, cut1, pass_idx);
    }

    // Join helpers & snapshot outputs BEFORE releasing fanout_lock
    int      h_ok[2]    = { 1, 1 };
    int      h_ran[2]   = { 0, 0 };
    uint64_t h_dl[2]    = { 0ull, 0ull };
    uint64_t h_dirty[2] = { 0ull, 0ull };
    for (uint32_t hi = 0u; hi < n_helpers; hi++) {
        uint32_t cid     = helper_cids[hi];
        T22HelperSlot *h = &p->helpers[cid];
        h_ok[hi] = t22_wait_helper_done(p, h, want_gen[hi]);
        if (h_ok[hi]) {
            t22_host_fetch_and32(&p->core_active_mask, ~(1u << cid));
            h_ran[hi]   = (p->al_slices[cid].ran != 0u) ? 1 : 0;
            h_dl[hi]    = p->al_slices[cid].dl_va;
            h_dirty[hi] = p->al_slices[cid].dirty_tex;
        } else {
            t22_quarantine_helper(p, h, want_gen[hi]);
            h_ran[hi] = 0;
        }
    }
    t22_host_fetch_add_rlx32(&p->in_layer_fanout, 0xffffffffu);
    uint32_t fb_cnt = 0u;
    for (uint32_t hi = 0u; hi < n_helpers; hi++) {
        if (!h_ok[hi] || !h_ran[hi]) {
            fb_cnt++;
        }
    }
    if (fb_cnt != 0u) {
        t22_host_fetch_add_rlx32(&p->stat_serial_fb, fb_cnt);
    }
    t22_host_store_rel32(&s_t22_pool.fanout_lock, 0u);

    // OR-merge mDirtyTextureBitmask (+0x108)
    for (uint32_t hi = 0u; hi < n_helpers; hi++) {
        if (h_ok[hi] && h_ran[hi] && h_dirty[hi] != 0ull) {
            m_st64(m, real_dctx + 0x108u, m_ld64(m, real_dctx + 0x108u) | h_dirty[hi]);
        }
    }

    // Commit dl_all (cur_key) + helper DLs (cur_key+1, cur_key+2) in exact ascending order!
    uint32_t tail_key    = cur_key + 1u + n_helpers;
    int      dl_a_closed = 0;
    for (uint32_t hi = 0u; hi < n_helpers; hi++) {
        if (!h_ok[hi]) {
            continue;
        }
        if (!h_ran[hi]) {
            if (dl_a_closed && *ac->io_dl_all == 0xffffffffu) {
                t22_md_open_tail_dl(c, caller_cid, dl_pool_va, real_dctx,
                                    ac->dl_name_va, ac->step_name_va,
                                    ss_vtbl, empty_str, tail_key,
                                    (*ac->io_caller_slot)++, ac->io_dl_all);
            }
            if (h_hi[hi] > h_lo[hi]) {
                exec_slice_fn(c, self_va, draw_ctx_va, nodes, h_lo[hi], h_hi[hi], pass_idx);
            }
            continue;
        }
        if (h_dl[hi] != 0ull) {
            if (!dl_a_closed) {
                uint64_t dl_a = t22_close_caller_dl_no_commit(c, dl_pool_va, real_dctx,
                                                              ac->io_dl_all);
                if (dl_a != 0ull) {
                    *ac->io_prev_sz += m_ld32(m, (uint32_t)dl_a + 0x24u);
                    t22_commit_dl_ordered(c, display, layer, dl_a);
                }
                dl_a_closed = 1;
            }
            *ac->io_prev_sz += m_ld32(m, (uint32_t)h_dl[hi] + 0x24u);
            t22_commit_dl_ordered(c, display, layer, h_dl[hi]);
        }
    }

    if (dl_a_closed) {
        if (*ac->io_dl_all == 0xffffffffu) {
            t22_md_open_tail_dl(c, caller_cid, dl_pool_va, real_dctx,
                                ac->dl_name_va, ac->step_name_va,
                                ss_vtbl, empty_str, tail_key,
                                (*ac->io_caller_slot)++, ac->io_dl_all);
        }
        *ac->io_sort_key = tail_key;
        (*ac->io_helper_slot)++;
    }

    ac->owner_cpu = (uintptr_t)c;
    return 1;
}

// ============================================================================
// Wave M: Stage-0 2-Way SMP Helper (Core 2 runs Renderer::calc + EffectMgr
// concurrently while Core 1 runs ModelMgr::calcActiveScenes_, hard-joining
// before Stage 1!). Gated on !g_audren_active to avoid Audren contention.
// Returns 1 if both callbacks executed (2-way), 0 if caller must run serially.
// ============================================================================
int t22_stage0_run_on_c2(Cpu *c,
                         void (*c2_fn)(Cpu *c2, void *arg), void *c2_arg,
                         void (*c1_fn)(Cpu *c1, void *arg), void *c1_arg) {
    if (__builtin_expect(g_t22_render_smp_enable == 0u ||
                         t22_audren_active() != 0u ||
                         c2_fn == NULL || c1_fn == NULL, 0)) {
        return 0;
    }
    if (t22_get_sead_core_id(c) != 0u) {
        return 0;
    }
    if (!t22_pool_ensure_init(c)) {
        return 0;
    }
    T22RenderSmpPool *p = &s_t22_pool;
    if (t22_host_cas32(&p->fanout_lock, 0u, 1u) == 0u) {
        return 0;
    }
    if (t22_reap_quarantined_helpers(p) != 0u) {
        t22_host_store_rel32(&p->fanout_lock, 0u);
        return 0;
    }
    const uint32_t c2_bit = 1u << 2u;
    if ((t22_host_fetch_or32(&p->core_active_mask, c2_bit) & c2_bit) != 0u) {
        t22_host_store_rel32(&p->fanout_lock, 0u);
        return 0;
    }

    uint8_t *m        = c->mem;
    uint32_t slot_ptr = m_ldp32(m, 0x042d2198u);
    p->mem            = m;
    p->fpcr           = c->fpcr;
    p->caller_tp_va   = (c->tpidrro != 0ull) ? m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u) : 0u;
    p->sead_core_slot = (slot_ptr != 0u) ? m_ld32(m, slot_ptr) : 0xffffffffu;
    p->job_mode       = T22_JOB_STAGE0_C2;
    p->s0_fn          = c2_fn;
    p->s0_arg         = c2_arg;
    p->s0_ran         = 0u;

    T22HelperSlot *h = &p->helpers[2];
    uint32_t want    = h->work_gen + 1u;
    t22_wake_helper(h, want);

    // CONCURRENTLY on Core 1: run ModelMgr::calcActiveScenes_
    c1_fn(c, c1_arg);

    // Hard-join Core 2 before Stage 1 (bounded safety cap 250 ms if soft timeout exceeded)
    int ok = t22_wait_helper_done(p, h, want);
    if (!ok && t22_host_load_acq32(&p->shutdown_flag) == 0u && !t22_rt_unwinding()) {
        uint64_t t0 = wiiu_time_ns();
        while (t22_host_load_acq32(&h->done_gen) != want &&
               t22_host_load_acq32(&p->shutdown_flag) == 0u &&
               !t22_rt_unwinding()) {
            if (wiiu_time_ns() - t0 >= 250000000ull) {
                break;
            }
            wiiu_sleep_ns(100000ull);
        }
        ok = (t22_host_load_acq32(&h->done_gen) == want) ? 1 : 0;
    }
    if (ok) {
        t22_host_fetch_and32(&p->core_active_mask, ~c2_bit);
    } else {
        t22_quarantine_helper(p, h, want);
    }
    t22_host_store_rel32(&p->fanout_lock, 0u);
    return 1;
}

// ============================================================================
// Wave Q9 (Cut Q9-1B) + Wave W (Eng W6): Coarse Core-2 (+ Core-0 Fallback) Parallel DepthShadow
//   - Dispatches 0x02aa1200 (100-160 shadow draw calls) as 1 coarse job on Core 2 (sw_core=2)
//     when Audren is idle and w[2] is dormant, or falls back cleanly to Core 0 (sw_core=1) when
//     Core 0 is GX2-idle (!t22_gx2_busy()) and w[1] is dormant!
//   - Records into a dedicated fixed-slot flat DisplayList at sort_key = cur_key + 1, while
//     Core 1 immediately continues ShadowMask/Lighting/Effects/Sky/Water/Opaque in
//     a new DL at cur_key + 2 (so 0x02a2b0c0 sorts DepthShadow STRICTLY BEFORE all
//     shadow-consuming passes!).
//   - Joins cleanly at 0x02ab4980 exit (BEFORE Step 5/7/PostFX/Layer3D exit & submit).
//   - Uses dedicated p->shd_* fields + h->pending_shd (NEVER holds fanout_lock), so
//     Core 1 + the other free core can still run ModelDraw/ActiveList waves concurrently!
// ============================================================================
// Wave W.2: Verify ModelSceneShadow's per-core 0x28-byte scratch slot for helper `cid` is
// allocated and has a non-NULL view pointer (+0x10) BEFORE claiming/waking `cid`.
// NSO-verified layout (0x02b2388c / 0x02b23d10):
//   [ds_obj + 0xfe0] -> sead::Delegate1<ModelSceneShadow, ...>* (inline at ds_obj + 0xfe8)
//   [cb_va  + 0x08]  -> ModelSceneShadow* (u21 in 0x02b26150, x20 in 0x02b23970)
//   [mgr    + 0x7a8] -> cap (must be > cid), [mgr + 0x7b0] -> arr, [arr + cid*0x28 + 0x10] -> view_va
static inline bool t22_ds_helper_slot_valid(const uint8_t *m, uint64_t ds_obj, uint32_t cid) {
    uint64_t arena_hi = (g_guest_arena_size != 0u)
                      ? ((uint64_t)GUEST_LO + (uint64_t)g_guest_arena_size)
                      : 0x40000000ull;
    if (!t22_va_in_arena(ds_obj, 0xfe8ull, arena_hi)) {
        return false;
    }
    uint64_t cb_va = m_ld64(m, (uint32_t)ds_obj + 0xfe0u);
    if (!t22_va_in_arena(cb_va, 0x10ull, arena_hi)) {
        return false;
    }
    uint64_t shd_mgr = m_ld64(m, (uint32_t)cb_va + 0x08u);
    if (!t22_va_in_arena(shd_mgr, 0x7b8ull, arena_hi)) {
        return false;
    }
    uint32_t cap = m_ld32(m, (uint32_t)shd_mgr + 0x7a8u);
    uint64_t arr = m_ld64(m, (uint32_t)shd_mgr + 0x7b0u);
    if (cap <= cid || !t22_va_in_arena(arr, ((uint64_t)cid + 1ull) * 0x28ull, arena_hi)) {
        return false;
    }
    return m_ldp32(m, (uint32_t)(arr + (uint64_t)cid * 0x28ull) + 0x10u) != 0u;
}

ACNH_HOT int t22_try_dispatch_depth_shadow_c2(Cpu *c, uint64_t ds_obj,
                                              uint32_t draw_ctx_va, uint32_t view_va) {
    if (__builtin_expect(g_t22_render_smp_enable == 0u ||
                         g_t22_depth_shadow_c2_enable == 0u ||
                         acnh_perf_depth_shadow_clean_off_active() ||
                         acnh_perf_shadow_preeval_will_skip() ||
                         ds_obj == 0ull || draw_ctx_va == 0u || view_va == 0u, 0)) {
        return 0;
    }
    if (t22_get_sead_core_id(c) != 0u) {
        return 0;
    }
    T22RenderSmpPool *p = &s_t22_pool;
    if (t22_host_load_rlx32(&p->shd_active) != 0u || t22_host_load_rlx32(&p->tail_unlocked) != 0u) {
        return 0;
    }
    T22ActiveCoarseCtx *ac = &p->active_coarse[0];
    if (ac->owner_cpu != (uintptr_t)c ||
        ac->md_active != 0u ||
        ac->dl_pool_va == 0u ||
        ac->draw_ctx != draw_ctx_va ||
        ac->io_dl_all == NULL ||
        *ac->io_dl_all == 0xffffffffu ||
        ac->io_sort_key == NULL ||
        ac->io_caller_slot == NULL ||
        ac->io_helper_slot == NULL ||
        ac->io_prev_sz == NULL) {
        return 0;
    }
    uint32_t cur_key = *ac->io_sort_key;
    if (cur_key + 2u >= ac->max_sort_key ||
        *ac->io_caller_slot >= T22_FIXED_SLOT_CAP ||
        *ac->io_helper_slot >= T22_FIXED_SLOT_CAP) {
        return 0;
    }
    uint8_t *m = c->mem;
    // Verify DisplayList pool & display commit array have >= 4 spare entries BEFORE closing dl_all.
    {
        uint32_t dl_used  = m_ld32_relaxed(m, ac->dl_pool_va + 0x80u);
        uint32_t dl_cap   = m_ld32(m, ac->dl_pool_va + 0x100u);
        uint32_t arr_used = m_ld32_relaxed(m, ac->display + 0xc28u);
        uint32_t arr_cap  = m_ld32(m, ac->display + 0xc2cu);
        if ((dl_cap  != 0u && (dl_used  + 4u) >= dl_cap) ||
            (arr_cap != 0u && (arr_used + 4u) >= arr_cap)) {
            return 0;
        }
    }
    // Wave W (Eng W6) + Wave W5.9 + Wave W7:
    //   1. Prefer Core 2 (sw_core=2, WIIU_CORE_IO) when !t22_audren_active() and w[2] is dormant.
    //   2. Fall back to Core 0 (sw_core=1, AcnhRndSmp0) when !t22_gx2_busy() and w[1] is dormant.
    //   3. If BOTH are busy (AudRen active AND Core 0 busy/unavailable), STILL allow Core 2 as
    //      last resort: Cafe OS prio-8 ACNHAudrenC2 strictly preempts prio-15 AcnhRndSmp2 (~0.8 ms),
    //      guaranteeing stale=0 audio while avoiding a full 3-5 ms synchronous Core 1 fallback!
    static const uint32_t k_shd_cids[3] = { 2u, 1u, 2u };
    uint32_t in_wave    = t22_host_load_rlx32(&p->in_draw_wave);
    uint32_t picked_cid = 0xffffffffu;
    int      c2_skipped_audren = 0;
    for (uint32_t k = 0u; k < 3u; k++) {
        uint32_t cid = k_shd_cids[k];
        if (k == 0u && t22_audren_active() != 0u) {
            c2_skipped_audren = 1;
            continue;
        }
        if (k == 1u && t22_gx2_busy() != 0u) {
            continue;
        }
        if (k == 2u && !c2_skipped_audren) {
            break;
        }
        if (!t22_md_helper_arena_ok(m, ac->dl_pool_va, cid) ||
            !t22_ds_helper_slot_valid(m, ds_obj, cid)) {
            continue;
        }
        if (in_wave != 0u) {
            uint32_t w = p->wm_workers[cid];
            if (w == 0u || !t22_worker_is_dormant(m, w)) {
                continue;
            }
        }
        picked_cid = cid;
        break;
    }
    if (picked_cid == 0xffffffffu) {
        return 0;
    }
    if (!t22_pool_ensure_init(c)) {
        return 0;
    }
    if (t22_reap_quarantined_helpers(p) != 0u) {
        return 0;
    }
    uint32_t shd_cid = 0xffffffffu;
    c2_skipped_audren = 0;
    for (uint32_t k = 0u; k < 3u; k++) {
        uint32_t cid = k_shd_cids[k];
        if (k == 0u && t22_audren_active() != 0u) {
            c2_skipped_audren = 1;
            continue;
        }
        if (k == 1u && t22_gx2_busy() != 0u) {
            continue;
        }
        if (k == 2u && !c2_skipped_audren) {
            break;
        }
        if (p->helpers[cid].host == NULL ||
            !t22_md_helper_arena_ok(m, ac->dl_pool_va, cid) ||
            !t22_ds_helper_slot_valid(m, ds_obj, cid)) {
            continue;
        }
        uint32_t cid_bit = 1u << cid;
        if ((t22_host_fetch_or32(&p->core_active_mask, cid_bit) & cid_bit) != 0u) {
            continue;
        }
        if (in_wave != 0u) {
            uint32_t w = p->wm_workers[cid];
            if (w == 0u || !t22_worker_is_dormant(m, w)) {
                t22_host_fetch_and32(&p->core_active_mask, ~cid_bit);
                continue;
            }
        }
        if (cid == 1u && t22_gx2_busy() != 0u) {
            t22_host_fetch_and32(&p->core_active_mask, ~cid_bit);
            continue;
        }
        if (k == 0u && t22_audren_active() != 0u && t22_gx2_busy() == 0u) {
            t22_host_fetch_and32(&p->core_active_mask, ~cid_bit);
            c2_skipped_audren = 1;
            continue;
        }
        shd_cid = cid;
        break;
    }
    if (shd_cid == 0xffffffffu) {
        return 0;
    }
    // Wave W.2: Verify steady-state 30 Hz shadow run & perform Core-1 perf bookkeeping BEFORE
    // closing dl_all or waking helper so helper Core 2/0 never runs acnh_perf_gate_depth_shadow!
    if (!acnh_perf_shadow_async_prepare(c, ds_obj)) {
        t22_host_fetch_and32(&p->core_active_mask, ~(1u << shd_cid));
        return 0;
    }

    // Pre-warm any dirty fog UBO entries (0x02adf3e0) on Core 1 BEFORE waking helper so
    // concurrent 0x02adea80 calls on Core 1 and helper NEVER race on lazy fog UBO init!
    if (m_ld64(m, view_va + 0x310u) != 0ull) {
        uint32_t cnt388 = m_ld32(m, view_va + 0x388u);
        uint64_t arr390 = m_ld64(m, view_va + 0x390u);
        if (cnt388 > 0u && cnt388 <= 32u && arr390 != 0ull && (arr390 >> 32) == 0ull) {
            for (uint32_t fi = 0u; fi < cnt388; fi++) {
                uint32_t ent = (uint32_t)arr390 + fi * 0xb8u;
                if ((m_ld8(m, ent + 0xb0u) & 1u) != 0u) {
                    c->x[0] = (uint64_t)view_va;
                    c->x[1] = (uint64_t)fi;
                    t22_call(c, 0x02adf3e0ull, 0x02adc908ull);
                }
            }
        }
    }

    // 1. Snapshot DrawContext BEFORE closing dl_all (captures exact +0x108 dirty tex mask).
    memcpy(p->shd_dctx_snap, m + draw_ctx_va, T22_DRAW_CTX_SNAP_SIZE);

    uint64_t ss_vtbl   = m_ld64(m, 0x042d0668u) + 0x10ull;
    uint32_t ep_va     = m_ldp32(m, 0x042d07a8u);
    uint64_t empty_str = (ep_va != 0u) ? m_ld64(m, ep_va + 0x08u) : 0ull;

    // 2. Close & commit Core 1's pre-DepthShadow DL (sort_key = cur_key).
    uint64_t dl_pre_shd = t22_close_caller_dl_no_commit(c, ac->dl_pool_va, draw_ctx_va, ac->io_dl_all);
    if (dl_pre_shd != 0ull) {
        *ac->io_prev_sz += m_ld32(m, (uint32_t)dl_pre_shd + 0x24u);
        t22_commit_dl_ordered(c, ac->display, ac->layer, dl_pre_shd);
    }

    // 3. Open Core 1's post-DepthShadow continuation DL at cur_key + 2 (strictly AFTER helper's cur_key + 1).
    // Clear cached shader/RT state pointer (+0xf8) so post-DepthShadow passes cleanly re-bind GPU state
    // after helper's 384x384 DepthShadow DL (cur_key + 1) finishes on the GPU!
    m_st64(m, draw_ctx_va + 0xf8u, 0ull);
    t22_md_open_tail_dl(c, 0u, ac->dl_pool_va, draw_ctx_va,
                        ac->dl_name_va, ac->step_name_va,
                        ss_vtbl, empty_str, cur_key + 2u,
                        (*ac->io_caller_slot)++, ac->io_dl_all);
    *ac->io_sort_key = cur_key + 2u;

    // 4. Populate dedicated p->shd_* descriptor and wake chosen helper (Core 2 or Core 0 fallback).
    uint32_t slot_ptr    = m_ldp32(m, 0x042d2198u);
    p->shd_mem            = m;
    p->shd_fpcr           = c->fpcr;
    p->shd_caller_tp_va   = (c->tpidrro != 0ull) ? m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u) : 0u;
    p->shd_sead_core_slot = (slot_ptr != 0u) ? m_ld32(m, slot_ptr) : 0xffffffffu;
    p->shd_dl_pool_va     = ac->dl_pool_va;
    p->shd_display_va     = ac->display;
    p->shd_layer_va       = ac->layer;
    p->shd_caller_dctx    = draw_ctx_va;
    p->shd_view_va        = view_va;
    p->shd_sort_key       = cur_key + 1u;
    p->shd_slot_idx       = (*ac->io_helper_slot)++;
    p->shd_ds_obj         = ds_obj;
    p->shd_ss_vtbl        = ss_vtbl;
    p->shd_empty_cstr     = empty_str;
    p->shd_dl_va          = 0ull;
    p->shd_dirty_tex      = 0ull;
    t22_host_store_rel32(&p->shd_ran, 0u);

    T22HelperSlot *h = &p->helpers[shd_cid];
    t22_host_store_rel32(&h->pending_shd, 1u);
    uint32_t want     = h->work_gen + 1u;
    p->shd_worker_idx = shd_cid;
    p->shd_want_gen   = want;
    t22_host_store_rel32(&p->shd_active, 1u);
    if (shd_cid == 2u) {
        p->stat_shd_c2_dispatches++;
    } else {
        p->stat_shd_c0_dispatches++;
    }
    t22_wake_helper(h, want);
    return 1;
}

static ACNH_HOT void t22_join_depth_shadow_c2(Cpu *c) {
    T22RenderSmpPool *p = &s_t22_pool;
    if (__builtin_expect(t22_host_load_rlx32(&p->shd_active) == 0u, 1)) {
        return;
    }
    uint32_t widx = p->shd_worker_idx;
    if (__builtin_expect(widx >= T22_HELPER_COUNT, 0)) {
        t22_host_store_rel32(&p->shd_active, 0u);
        return;
    }
    T22HelperSlot *h = &p->helpers[widx];
    uint32_t want    = p->shd_want_gen;
    int ok           = t22_wait_helper_done(p, h, want);
    uint8_t *m       = c->mem;

    if (ok) {
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (t22_host_load_acq32(&p->shd_ran) != 0u) {
            if (p->shd_dl_va != 0ull) {
                T22ActiveCoarseCtx *ac = &p->active_coarse[0];
                if (ac->io_prev_sz != NULL) {
                    *ac->io_prev_sz += m_ld32(m, (uint32_t)p->shd_dl_va + 0x24u);
                }
                t22_commit_dl_ordered(c, p->shd_display_va, p->shd_layer_va, p->shd_dl_va);
            }
            if (p->shd_caller_dctx != 0u && p->shd_dirty_tex != 0ull) {
                uint64_t cur_dt = m_ld64(m, p->shd_caller_dctx + 0x108u);
                m_st64(m, p->shd_caller_dctx + 0x108u, cur_dt | p->shd_dirty_tex);
            }
        } else {
            // Helper beginDL returned -1: lossless inline fallback on Core 1!
            // (Core 1 already ran acnh_perf_shadow_async_prepare -> invoke hle_game_02aa1200 directly.)
            c->x[0] = p->shd_ds_obj;
            c->x[1] = (uint64_t)p->shd_caller_dctx;
            {
                ACNH_C1_BEGIN();
                t22_call_hle(c, hle_game_02aa1200, 0x02aa1200ull, 0x02b264e8ull);
                ACNH_C1_END(ACNH_C1_SHD);
            }
        }
        t22_host_fetch_and32(&p->core_active_mask, ~(1u << widx));
    } else {
        t22_quarantine_helper(p, h, want);
    }
    if (p->shd_view_va != 0u) {
        m_st8(m, p->shd_view_va + 0xbu, 0u);
    }
    t22_host_store_rel32(&p->shd_active, 0u);
}

// Wave Q10 (Cut Q10-1A) + Wave W (Eng W6): Non-blocking reap of a completed Core-2 or Core-0
// DepthShadow job (touches ZERO c->x[] registers!) so that helper immediately rejoins 3-way
// md_3way / ActiveList waves as soon as DepthShadow finishes during PlanarRefl or early Opaque.
static ACNH_HOT void t22_poll_reap_depth_shadow_c2(Cpu *c) {
    T22RenderSmpPool *p = &s_t22_pool;
    if (__builtin_expect(t22_host_load_rlx32(&p->shd_active) == 0u, 1)) {
        return;
    }
    if (t22_get_sead_core_id(c) != 0u) {
        return;
    }
    uint32_t widx = p->shd_worker_idx;
    if (__builtin_expect(widx >= T22_HELPER_COUNT, 0)) {
        return;
    }
    T22HelperSlot *h = &p->helpers[widx];
    if (t22_host_load_acq32(&h->done_gen) != p->shd_want_gen) {
        return;
    }
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (t22_host_load_acq32(&p->shd_ran) == 0u) {
        // Rare beginDL failure fallback needs full guest call -> defer to hard join!
        return;
    }
    uint8_t *m = c->mem;
    if (p->shd_dl_va != 0ull) {
        T22ActiveCoarseCtx *ac = &p->active_coarse[0];
        if (ac->io_prev_sz != NULL) {
            *ac->io_prev_sz += m_ld32(m, (uint32_t)p->shd_dl_va + 0x24u);
        }
        t22_commit_dl_ordered(c, p->shd_display_va, p->shd_layer_va, p->shd_dl_va);
    }
    if (p->shd_caller_dctx != 0u && p->shd_dirty_tex != 0ull) {
        uint64_t cur_dt = m_ld64(m, p->shd_caller_dctx + 0x108u);
        m_st64(m, p->shd_caller_dctx + 0x108u, cur_dt | p->shd_dirty_tex);
    }
    t22_host_fetch_and32(&p->core_active_mask, ~(1u << widx));
    if (p->shd_view_va != 0u) {
        m_st8(m, p->shd_view_va + 0xbu, 0u);
    }
    t22_host_store_rel32(&p->shd_active, 0u);
}

// Wave Q10 (Cut Q10-1A): Exported hard-join called from t23_gsys.c strictly BEFORE
// 0x02a6ddc0(ds_obj+0x380), 0x02b265b0 (ShadowMask), and 0x02b26a80 (ShadowMask release).
ACNH_HOT void t22_join_depth_shadow_c2_if_active(Cpu *c) {
    if (__builtin_expect(t22_host_load_rlx32(&s_t22_pool.shd_active) != 0u &&
                         t22_get_sead_core_id(c) == 0u, 0)) {
        t22_join_depth_shadow_c2(c);
    }
}

// Wave Q10/Q11 (Cut #4B) + Step-5 Xlu unlock: Early Layer3D helper-mode -> tail-steal-mode transition!
// Triggered on Core 1 strictly AFTER heavy Opa (step 4, 0x02af1670) AND Xlu/Water/Foliage (step 5,
// 0x02af2190) finish and right BEFORE PostFX/Finalize tail steps (step_idx >= 6): joins DepthShadow
// if active, drops in_layer_fanout so AcnhRndSmp0/2 immediately yield Core 2 & Core 0, then wakes
// w2 (Large #1 + Middle eui::Draw! + cb8 + Small) and GX2-idle w1 (Stage 11 0x02af3540 + Small +
// cb8 + Middle tail) to overlap with Core 1's Layer3D Step 7 PostFX + Step 9 Finalize!
static ACNH_HOT void t22_try_early_tail_unlock(Cpu *c, uint32_t caller_cid, int *io_hold_layer_lf) {
    T22RenderSmpPool *p = &s_t22_pool;
    if (__builtin_expect(g_t22_tail_steal_c2_eui_handoff == 0u ||
                         caller_cid != 0u ||
                         p->tail_wmgr == 0u ||
                         t22_host_load_rlx32(&p->tail_unlocked) != 0u, 1)) {
        return;
    }
    if (__builtin_expect(t22_host_load_rlx32(&p->shd_active) != 0u, 0)) {
        t22_join_depth_shadow_c2(c);
    }
    if (t22_reap_quarantined_helpers(p) != 0u ||
        (t22_host_load_acq32(&p->core_active_mask) & 0x6u) != 0u ||
        t22_host_load_acq32(&p->fanout_lock) != 0u) {
        return;
    }
    if (io_hold_layer_lf != NULL && *io_hold_layer_lf != 0) {
        t22_host_fetch_add_rlx32(&p->in_layer_fanout, 0xffffffffu);
        *io_hold_layer_lf = 0;
    }
    t22_host_store_rel32(&p->tail_unlocked, 1u);
    t22_unlock_c2_tail_steal(c, p->tail_wmgr, p->wm_workers[0], p->wm_workers[1], p->wm_workers[2],
                             p->tail_pre_jq8, p->tail_renderer);
}

// Wave Q11 (Cut #4B): Exact check for whether RenderDisplay::drawLayer's post-draw phase
// (0x02a261f0 / Layer::postDrawImpl) may record GPU commands into draw_ctx.
// Proven from ACNH v1.0.0 disassembly of gsys::Layer3D::postDrawImpl (0x02ab4100):
// touches draw_ctx ONLY if vtbl[+0xb8] is non-empty, (layer+0x202 && !layer+0x218),
// (p220 && p220+0x202), layer+0x358 != 0, or (p210 && p210+0x810 && p210+0x811).
static inline bool t22_post_draw_needs_dl(const uint8_t *m, uint32_t display, uint32_t layer) {
    if ((m_ld32(m, display + 0x710u) & 0x28u) == 0x28u) {
        return true;
    }
    uint32_t lvt = m_ldp32(m, layer);
    if (lvt == 0u) {
        return true;
    }
    uint64_t fn_post = m_ld64(m, lvt + 0x70u);
    if (t22_is_empty_ret_stub(m, fn_post)) {
        return false;
    }
    if (fn_post != 0x02ab4100ull) {
        return true;
    }
    uint64_t fn_b8 = m_ld64(m, lvt + 0xb8u);
    if (!t22_is_empty_ret_stub(m, fn_b8)) {
        return true;
    }
    if (m_ld8(m, layer + 0x202u) != 0u && m_ld64(m, layer + 0x218u) == 0ull) {
        return true;
    }
    uint64_t arena_hi = (g_guest_arena_size != 0u)
                      ? ((uint64_t)GUEST_LO + (uint64_t)g_guest_arena_size)
                      : 0x40000000ull;
    uint64_t p220 = m_ld64(m, layer + 0x220u);
    if (p220 != 0ull) {
        if (!t22_va_in_arena(p220, 0x204ull, arena_hi) ||
            m_ld8(m, (uint32_t)p220 + 0x202u) != 0u) {
            return true;
        }
    }
    if (m_ld64(m, layer + 0x358u) != 0ull) {
        return true;
    }
    uint64_t p210 = m_ld64(m, layer + 0x210u);
    if (p210 != 0ull) {
        if (!t22_va_in_arena(p210, 0x814ull, arena_hi) ||
            (m_ld8(m, (uint32_t)p210 + 0x810u) != 0u &&
             m_ld8(m, (uint32_t)p210 + 0x811u) != 0u)) {
            return true;
        }
    }
    return false;
}

// Wave 29 / P3 Zero-Bloat 2-Way & 3-Way Coarse Split + W32 Dynamic Late-Join Multi-Chunk Split
// for retail bit12=0 monolithic Layer3D (up to 2 distinct stateless runs per Layer3D!):
//   - Selects up to 2 heaviest disjoint stateless runs (separated by 0x02ab4980 barriers across
//     steps OR inside the same mixed step) and executes them in strict chronological order using
//     FIXED CONSTANT non-drifting DL origin slots (slot 0 = 4/8, slot 1 = 5/8, ... -> +0.0 MiB leak!).
//   - Keeps Pre + earlier steps + Split #0 Slice A directly in the EXISTING stock "All" DL (`base_key`)
//     at caller's stock origin, and Split #1 Slice A directly in Split #0's `dl_tail` (ZERO extra DL!).
//   - When draws >= g_t22_coarse_3way_min_draws (400) AND Core 0 is idle (!g_gx2_replaying,
//     not quarantined) AND a run has >= 3 active units, splits 3-way across Core 1 + Core 2 + Core 0.
//   - Seamlessly falls back to 2-way (Core 1 + Core 2) whenever Core 0 is busy replaying GX2 or
//     draws < g_t22_coarse_3way_min_draws, and serial if both helpers are unavailable or quarantined!
//   - Audit #3: If any helper times out, it is quarantined (core_active_mask bit kept set,
//     in-flight slice NEVER re-run concurrently on Core 1, subsequent splits/waves serial until reaped!).
//   - Returns 1 if this function executed ALL steps of the layer, 0 for stock serial fallback.
static ACNH_HOT int t22_try_coarse_2way_all_dl(Cpu *c, uint32_t caller_cid,
                                               uint32_t display, uint32_t draw_ctx,
                                               uint32_t layer, uint32_t flags,
                                               uint32_t rinfo_arg3, uint32_t base_key,
                                               uint32_t *io_dl_all, uint32_t *out_prev_sz,
                                               int *io_hold_layer_lf) {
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

    if (!t22_pool_ensure_init(c)) {
        t22_host_fetch_add_rlx32(&s_t22_pool.stat_serial_fb, 1u);
        return 0;
    }
    // Audit #3: Never overwrite s_t22_pool job descriptors while ANY helper is quarantined in-flight!
    if (__builtin_expect(t22_reap_quarantined_helpers(&s_t22_pool) != 0u, 0)) {
        t22_host_fetch_add_rlx32(&s_t22_pool.stat_serial_fb, 1u);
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
        return 1;
    }

    // Phase 1.5 (Wave Q4/Q6): Select up to 6 heaviest disjoint coarse split candidates in the layer!
    //   mode 0 = none (pure serial into 1 stock "All" DL)
    //   mode 1 = multi-step stateless run [step_lo .. step_hi)
    //   mode 2 = intra-step stateless DM run [dm_lo .. dm_hi)
    //   mode 3 = flattened 2..3-step stateless DM run [step_lo .. step_hi)
    enum { T22_MAX_COARSE_CANDS_CAP = 6u };
    T22CoarseCand cands[T22_MAX_COARSE_CANDS_CAP];
    uint32_t n_cands   = 0u;
    uint32_t max_cands = g_t22_max_coarse_cands;
    if (rt_is_real_wiiu() && max_cands == 3u) {
        max_cands = 5u; // Wave T A3: Allow up to 5 disjoint coarse splits per Layer3D on Real Wii U!
    }
    if (max_cands > T22_MAX_COARSE_CANDS_CAP) {
        max_cands = T22_MAX_COARSE_CANDS_CAP;
    }
    for (uint32_t ci = 0u; ci < max_cands; ci++) {
        t22_find_best_coarse_cand(m, layer, scanned, n_scanned, cands, n_cands, &cands[n_cands]);
        if (cands[n_cands].mode == 0u) {
            break;
        }
        if (n_cands == 0u) {
            t22_host_store_rlx32(&s_t22_pool.last_coarse_bm, cands[0].mode);
            t22_host_store_rlx32(&s_t22_pool.last_coarse_bw, cands[0].weight);
            t22_host_store_rlx32(&s_t22_pool.last_coarse_bact, cands[0].run_act_steps);
        }
        n_cands++;
    }
    if (n_cands == 0u) {
        t22_host_store_rlx32(&s_t22_pool.last_coarse_bm, 0u);
        t22_host_store_rlx32(&s_t22_pool.last_coarse_bw, 0u);
        t22_host_store_rlx32(&s_t22_pool.last_coarse_bact, 0u);
    } else if (n_cands > 1u) {
        // Sort chronologically by (step_lo, dm_lo) so all splits execute in strict order!
        for (uint32_t a = 1u; a < n_cands; a++) {
            T22CoarseCand key = cands[a];
            uint32_t b = a;
            while (b > 0u &&
                   (key.step_lo < cands[b - 1u].step_lo ||
                    (key.step_lo == cands[b - 1u].step_lo && key.dm_lo < cands[b - 1u].dm_lo))) {
                cands[b] = cands[b - 1u];
                b--;
            }
            cands[b] = key;
        }
    }

    if (t22_host_load_rlx32(&s_t22_pool.in_draw_wave) == 0u) {
        t22_host_store_rlx32(&s_t22_pool.r2_frame_extra_dls, 0u);
    }
    uint32_t dflags0            = m_ld32(m, display + 0x710u);
    uint32_t dl_pool_va         = m_ldp32(m, display + 0x6d8u);
    uint32_t prev_sz            = 0u;
    uint32_t cur_sort_key       = base_key;
    uint32_t caller_slot_cursor = 0u;
    uint32_t helper_slot_base   = 0u;
    uint32_t cur_step_k         = 0u;
    int      in_open_step       = 0;
    uint32_t cur_dm_j           = 0u;

    // Publish per-core active coarse-layer context so 0x02af1670 (t23_gsys.c) can split heavy
    // 0x02adea80 model-draw passes across dormant helpers (even when n_cands == 0!).
    T22ActiveCoarseCtx *my_ac = (caller_cid < T22_HELPER_COUNT)
                              ? &s_t22_pool.active_coarse[caller_cid]
                              : NULL;
    if (my_ac != NULL) {
        my_ac->md_active      = 0u;
        my_ac->display        = display;
        my_ac->draw_ctx       = draw_ctx;
        my_ac->layer          = layer;
        my_ac->dl_pool_va     = dl_pool_va;
        my_ac->dl_name_va     = dl_name_va;
        my_ac->step_name_va   = step_name_va;
        my_ac->max_sort_key   = base_key + T22_LAYER_KEY_BUDGET;
        my_ac->io_dl_all      = io_dl_all;
        my_ac->io_sort_key    = &cur_sort_key;
        my_ac->io_caller_slot = &caller_slot_cursor;
        my_ac->io_helper_slot = &helper_slot_base;
        my_ac->io_prev_sz     = &prev_sz;
        my_ac->owner_cpu      = (uintptr_t)c;
    }

    if (n_cands == 0u) {
        // No DM-level stateless split -> still execute steps with active_coarse live so
        // 0x02af1670 can split heavy 0x02adea80 passes across Core 2 / Core 0!
        t22_host_fetch_add_rlx32(&s_t22_pool.stat_skip_bm0, 1u);
        for (uint32_t k = 0u; k < n_scanned; k++) {
            if (scanned[k].step_idx >= 6u) {
                t22_try_early_tail_unlock(c, caller_cid, io_hold_layer_lf);
            }
            if (scanned[k].n_active_dm == 0u) {
                m_st8(m, draw_ctx + 0x101u, 0u);
                continue;
            }
            t22_exec_step_into_open_dl(c, display, draw_ctx, layer, rinfo_arg3,
                                       local_ri_va, scanned[k].step_idx, lr_rinfo, lr_exec);
        }
        if (__builtin_expect(t22_host_load_rlx32(&s_t22_pool.shd_active) != 0u && caller_cid == 0u, 0)) {
            t22_join_depth_shadow_c2(c);
        }
        if (my_ac != NULL) {
            my_ac->owner_cpu = 0u;
        }
        *out_prev_sz = prev_sz;
        c->sp = saved_sp;
        if (cur_sort_key == base_key) {
            t22_host_fetch_add_rlx32(&s_t22_pool.stat_serial_fb, 1u);
        }
        return 1;
    }

    // Phase 2: Execute up to 2 disjoint coarse splits in strict chronological order, running
    // all leading / intervening / trailing steps & stateful barriers serially into `*io_dl_all`!
    for (uint32_t ci = 0u; ci < n_cands; ci++) {
        const T22CoarseCand *cand = &cands[ci];

        // If a previous mode-2 step is still open and this candidate is in a later step, finish it!
        if (in_open_step && (cand->mode != 2u || cand->step_k != cur_step_k)) {
            const T22ScannedStep *sc_prev = &scanned[cur_step_k];
            uint32_t ptr      = sc_prev->step_ptr;
            uint32_t dm_count = sc_prev->dm_count;
            for (uint32_t j = cur_dm_j; j < dm_count; j++) {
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
            in_open_step = 0;
            cur_step_k++;
        }

        // Execute all steps strictly BEFORE this candidate serially into `*io_dl_all`!
        if (!in_open_step) {
            for (uint32_t k = cur_step_k; k < cand->step_lo; k++) {
                if (scanned[k].step_idx >= 6u) {
                    t22_try_early_tail_unlock(c, caller_cid, io_hold_layer_lf);
                }
                if (scanned[k].n_active_dm == 0u) {
                    m_st8(m, draw_ctx + 0x101u, 0u);
                    continue;
                }
                t22_exec_step_into_open_dl(c, display, draw_ctx, layer, rinfo_arg3,
                                           local_ri_va, scanned[k].step_idx, lr_rinfo, lr_exec);
            }
            cur_step_k = cand->step_lo;
        }

        if (scanned[cand->step_lo].step_idx >= 6u) {
            t22_try_early_tail_unlock(c, caller_cid, io_hold_layer_lf);
        }

        if (cand->mode == 2u) {
            const T22ScannedStep *sc = &scanned[cand->step_k];
            if (!in_open_step) {
                // Initialize RenderInfo & run preStep ONCE on caller's draw_ctx
                c->x[0] = (uint64_t)local_ri_va;
                c->x[1] = (uint64_t)draw_ctx;
                c->x[2] = (uint64_t)m_ld8(m, display + 0x08u);
                c->x[3] = (uint64_t)rinfo_arg3;
                c->x[4] = (uint64_t)(display + 0x10u);
                c->x[5] = (uint64_t)((dflags0 >> 3) & 1u);
                c->x[6] = (uint64_t)layer;
                t22_call_hle(c, hle_game_02a2b710, 0x02a2b710ull, lr_rinfo);
                m_st32(m, local_ri_va, sc->step_idx);

                lvt = m_ldp32(m, layer);
                uint64_t fn_pre = m_ld64(m, lvt + 0x50u);
                t22_call_pre_step(c, layer, local_ri_va, fn_pre);
                in_open_step = 1;
                cur_dm_j     = 0u;
            }
            // Run leading/intervening DMs [cur_dm_j .. cand->dm_lo) (including any 0x02ab4980!)
            uint32_t ptr = sc->step_ptr;
            for (uint32_t j = cur_dm_j; j < cand->dm_lo; j++) {
                uint32_t dm = m_ldp32(m, ptr + (j << 3));
                t22_exec_one_dm(c, layer, local_ri_va, dm);
            }
            cur_dm_j = cand->dm_lo;
        }

        bool need_tail_dl = (ci + 1u < n_cands) || t22_post_draw_needs_dl(m, display, layer);
        if (!need_tail_dl) {
            uint32_t tail_step_lo = cand->step_hi;
            if (cand->mode == 2u) {
                const T22ScannedStep *sc_cur = &scanned[cand->step_k];
                uint64_t fn_post_step = m_ld64(m, m_ldp32(m, layer) + 0x68u);
                if (!t22_is_empty_ret_stub(m, fn_post_step) && fn_post_step != T22_LAYER3D_POST_STEP_PC) {
                    need_tail_dl = true;
                } else if (sc_cur->step_ptr != 0u) {
                    for (uint32_t j = cand->dm_hi; j < sc_cur->dm_count; j++) {
                        if (t22_dm_is_active(m, m_ldp32(m, sc_cur->step_ptr + (j << 3)))) {
                            need_tail_dl = true;
                            break;
                        }
                    }
                }
                tail_step_lo = cand->step_k + 1u;
            }
            if (!need_tail_dl) {
                for (uint32_t tk = tail_step_lo; tk < n_scanned; tk++) {
                    if (scanned[tk].n_active_dm > 0u) {
                        need_tail_dl = true;
                        break;
                    }
                }
            }
        }
        if (my_ac != NULL) {
            my_ac->owner_cpu = 0u;
        }
        t22_exec_one_coarse_split(c, caller_cid, display, draw_ctx, layer, flags, rinfo_arg3,
                                  dl_pool_va, dflags0, local_ri_va, dl_name_va, step_name_va,
                                  lr_rinfo, lr_exec, scanned, cand, need_tail_dl, io_dl_all,
                                  &cur_sort_key, &caller_slot_cursor, &helper_slot_base, &prev_sz);
        if (my_ac != NULL) {
            my_ac->owner_cpu = (uintptr_t)c;
        }

        if (cand->mode == 2u) {
            cur_dm_j = cand->dm_hi;
        } else {
            cur_step_k = cand->step_hi;
        }
    }

    // Phase 2C: Execute trailing DMs + postStep + all remaining steps into *io_dl_all!
    if (in_open_step) {
        const T22ScannedStep *sc = &scanned[cur_step_k];
        uint32_t ptr      = sc->step_ptr;
        uint32_t dm_count = sc->dm_count;
        for (uint32_t j = cur_dm_j; j < dm_count; j++) {
            uint32_t dm = m_ldp32(m, ptr + (j << 3));
            if (t22_dm_is_active(m, dm)) {
                t22_exec_one_dm(c, layer, local_ri_va, dm);
            }
        }
        lvt = m_ldp32(m, layer);
        uint64_t fn_post = m_ld64(m, lvt + 0x68u);
        if (!t22_is_empty_ret_stub(m, fn_post) && fn_post != T22_LAYER3D_POST_STEP_PC) {
            c->x[0] = (uint64_t)layer;
            c->x[1] = (uint64_t)local_ri_va;
            t22_call(c, fn_post, 0x02a261dcull);
        }
        cur_step_k++;
    }

    for (uint32_t k = cur_step_k; k < n_scanned; k++) {
        if (scanned[k].step_idx >= 6u) {
            t22_try_early_tail_unlock(c, caller_cid, io_hold_layer_lf);
        }
        if (scanned[k].n_active_dm == 0u) {
            m_st8(m, draw_ctx + 0x101u, 0u);
            continue;
        }
        t22_exec_step_into_open_dl(c, display, draw_ctx, layer, rinfo_arg3,
                                   local_ri_va, scanned[k].step_idx, lr_rinfo, lr_exec);
    }

    if (__builtin_expect(t22_host_load_rlx32(&s_t22_pool.shd_active) != 0u && caller_cid == 0u, 0)) {
        t22_join_depth_shadow_c2(c);
    }
    if (my_ac != NULL) {
        my_ac->owner_cpu = 0u;
    }
    *out_prev_sz = prev_sz;
    c->sp = saved_sp;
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
    uint32_t my_cid = t22_get_sead_core_id(c);
    int _c1_rdr_outer = (!caller_owns_arena && my_cid == 0u && s_t22_pool.core_owner_depth[0] == 0u);
    ACNH_C1_BEGIN();
    t22_host_fetch_add_rlx32(&s_t22_pool.stat_enter_2fe0, 1u);
#endif

    uint32_t lvt = m_ldp32(m, layer);
    uint64_t fn_get_num = m_ld64(m, lvt + 0x20u);
    c->x[0] = (uint64_t)layer;
    t22_call(c, fn_get_num, 0x02a28028ull);
    int32_t num_steps = (int32_t)(uint32_t)c->x[0];
    if (num_steps < 1) {
#ifndef GAME_HOT_HLE_STANDALONE
        t22_host_fetch_add_rlx32(&s_t22_pool.stat_skip_nsteps, 1u);
        if (_c1_rdr_outer) {
            ACNH_C1_END(ACNH_C1_RDR);
        }
#endif
        return;
    }

#ifndef GAME_HOT_HLE_STANDALONE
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
                if (_c1_rdr_outer) {
                    ACNH_C1_END(ACNH_C1_RDR);
                }
                return;
            }
        } else {
            t22_host_fetch_add_rlx32(&s_t22_pool.stat_skip_alloc_dl, 1u);
        }
    }

    t22_draw_render_steps_serial(c, display, draw_ctx, layer, flags, rinfo_arg3,
                                 alloc_dl, sort_key_base, (uint32_t)num_steps);

    if (!caller_owns_arena) {
        t22_core_arena_release(my_cid);
    }
    if (_c1_rdr_outer) {
        ACNH_C1_END(ACNH_C1_RDR);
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
    t22_call_hle(c, hle_game_02a29d10, 0x02a29d10ull, lr_end);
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
    t22_host_fetch_add_rlx32(&s_t22_pool.stat_enter_82f0, 1u);
    uint32_t my_cid = t22_get_sead_core_id(c);
    if (my_cid < T22_HELPER_COUNT) {
        t22_host_fetch_add_rlx32(&s_t22_pool.stat_drawlayer_core[my_cid], 1u);
    }
    t22_core_arena_acquire(c, my_cid);
    int _c1_rdr_outer = (my_cid == 0u && s_t22_pool.core_owner_depth[0] == 1u);
    int _cx_rdr_outer = ((my_cid == 1u || my_cid == 2u) && s_t22_pool.core_owner_depth[my_cid] == 1u);
    ACNH_C1_BEGIN();
#endif

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x230ull);
    c->sp = (uint64_t)sp_va;

    uint32_t str2_va     = sp_va + 0x08u;  // 0x10 B
    uint32_t draw_ctx_va = sp_va + 0x18u;  // 0x160 B (agl::DrawContext)
    uint32_t rinfo_va    = sp_va + 0x1c8u; // 0x58 B (RenderInfo / str1)

    // Construct agl::DrawContext on stack
    c->x[0] = (uint64_t)draw_ctx_va;
    t22_call_hle(c, hle_game_029c3350, 0x029c3350ull, 0x02a28324ull);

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
#ifndef GAME_HOT_HLE_STANDALONE
        t22_pin_serial_layer_cmd_pos(m, (uint32_t)c->x[0], my_cid, m_ld32(m, layer + 0x94u) & 0xFu);
#endif
        c->x[1] = (uint64_t)draw_ctx_va;
        c->x[2] = (uint64_t)rinfo_va;
        c->x[3] = (uint64_t)str2_va;
        c->x[4] = (uint64_t)base_key;
        t22_call_hle(c, hle_game_02a29b80, 0x02a29b80ull, 0x02a2837cull);
        dl_pre = (uint32_t)c->x[0];
    } else {
        m_st64(m, str2_va  + 0x00u, ss_vtbl);
        m_st64(m, str2_va  + 0x08u, 0x039bedb8ull); // "All"
        m_st64(m, rinfo_va + 0x00u, ss_vtbl);
        m_st64(m, rinfo_va + 0x08u, empty_str);

        c->x[0] = m_ld64(m, display + 0x6d8u);
#ifndef GAME_HOT_HLE_STANDALONE
        t22_pin_serial_layer_cmd_pos(m, (uint32_t)c->x[0], my_cid, m_ld32(m, layer + 0x94u) & 0xFu);
#endif
        c->x[1] = (uint64_t)draw_ctx_va;
        c->x[2] = (uint64_t)rinfo_va;
        c->x[3] = (uint64_t)str2_va;
        c->x[4] = (uint64_t)base_key;
        t22_call_hle(c, hle_game_02a29b80, 0x02a29b80ull, 0x02a283c8ull);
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
    t22_call_hle(c, hle_game_02a2b710, 0x02a2b710ull, 0x02a283fcull);

    c->x[0] = (uint64_t)(layer + 0x50u);
    c->x[1] = (uint64_t)draw_ctx_va;
    c->x[2] = (uint64_t)rb_va;
    t22_call_hle(c, hle_game_029a9960, 0x029a9960ull, 0x02a2840cull);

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
    // Wave 29/30 Coarse 2-Way Layer3D SMP Split (re-enabled with full DrawContext per-DL state
    // reset [+0xf0, +0xf8, +0x101, +0x102], +0x108 dirty-texture bitmask merge, full 0x58-byte
    // RenderInfo cloning, helper DL-alloc-failure serial fallback, and dense-scene draw gating
    // [g_nvn_last_frame_draws >= 400] so small rooms like Airport [~89 draws] stay 1-DL serial
    // while dense outdoor Island scenes split 2-way across Core 1 + Core 2!).
    static uint32_t s_t22_coarse_2way_enable = 1u;
    if (s_t22_coarse_2way_enable != 0u &&
        g_t22_render_smp_enable != 0u &&
        g_nvn_last_frame_draws >= g_t22_coarse_min_draws &&
        use_per_step == 0u &&
        dl_all != 0xffffffffu &&
        !(my_cid != 0u &&
          t22_host_load_rlx32(&s_t22_pool.main_l3d_active) != 0u) &&
        t22_is_coarse_split_eligible(m, layer)) {
        // Wave Q5 (A2 Bug 3): Hold persistent in_layer_fanout barrier ONCE across the entire
        // Layer3D pass (coarse + ModelDraw + ActiveList waves) so Core 0 & Core 2 helpers stay
        // warm with ZERO cold OS mutex+cond sleeps, clearing at PostFX tail unlock or Layer3D exit!
        int set_main_l3d  = (my_cid == 0u);
        int hold_layer_lf = (g_nvn_last_frame_draws >= g_t22_stage8_isolate_min_draws &&
                             t22_reap_quarantined_helpers(&s_t22_pool) == 0u) ? 1 : 0;
        if (set_main_l3d) {
            t22_host_fetch_add_rlx32(&s_t22_pool.main_l3d_active, 1u);
        }
        if (hold_layer_lf) {
            t22_host_fetch_add_rlx32(&s_t22_pool.in_layer_fanout, 1u);
        }
        coarse_done = t22_try_coarse_2way_all_dl(c, my_cid, display, draw_ctx_va, layer,
                                                 step_flags, 0u, base_key,
                                                 &dl_all, &coarse_prev_sz, &hold_layer_lf);
        if (hold_layer_lf) {
            t22_host_fetch_add_rlx32(&s_t22_pool.in_layer_fanout, 0xffffffffu);
            hold_layer_lf = 0;
        }
        if (set_main_l3d) {
            t22_host_fetch_add_rlx32(&s_t22_pool.main_l3d_active, 0xffffffffu);
        }
    }
#endif
    if (!coarse_done) {
#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = (uint64_t)display;
        c->x[1] = (uint64_t)draw_ctx_va;
        c->x[2] = (uint64_t)layer;
        c->x[3] = (uint64_t)step_flags;
        c->x[4] = 0ull;
        c->x[5] = (uint64_t)use_per_step;
        c->x[6] = (uint64_t)step_key;
        (void)out_post_key;
        (void)coarse_prev_sz;
        t22_call(c, 0x02a27fe0ull, 0x02a284a8ull);
#else
        // Wave K: Arm per-core active_coarse on non-Layer3D drawLayer passes (such as
        // DepthShadow when not skipped by L3/L2) so heavy 0x02adea80 model-draw passes can
        // 2-way/3-way split onto dormant Core 2 / Core 0 without touching non-model layers.
        T22ActiveCoarseCtx *non_l3d_ac = NULL;
        uint32_t non_l3d_sort_key      = base_key;
        uint32_t non_l3d_caller_slot   = 0u;
        uint32_t non_l3d_helper_slot   = 0u;
        if (g_t22_render_smp_enable != 0u &&
            g_t22_model_draw_smp_enable != 0u &&
            g_nvn_last_frame_draws >= g_t22_coarse_min_draws &&
            use_per_step == 0u &&
            dl_all != 0xffffffffu &&
            my_cid < T22_HELPER_COUNT &&
            !(my_cid != 0u &&
              t22_host_load_rlx32(&s_t22_pool.main_l3d_active) != 0u) &&
            s_t22_pool.active_coarse[my_cid].owner_cpu == 0u) {
            uint32_t non_l3d_pool = m_ldp32(m, display + 0x6d8u);
            if (non_l3d_pool != 0u && t22_pool_ensure_init(c)) {
                non_l3d_ac                 = &s_t22_pool.active_coarse[my_cid];
                non_l3d_ac->md_active      = 0u;
                non_l3d_ac->display        = display;
                non_l3d_ac->draw_ctx       = draw_ctx_va;
                non_l3d_ac->layer          = layer;
                non_l3d_ac->dl_pool_va     = non_l3d_pool;
                non_l3d_ac->dl_name_va     = rinfo_va;
                non_l3d_ac->step_name_va   = rinfo_va + 0x10u;
                non_l3d_ac->max_sort_key   = base_key + T22_LAYER_KEY_BUDGET;
                non_l3d_ac->io_dl_all      = &dl_all;
                non_l3d_ac->io_sort_key    = &non_l3d_sort_key;
                non_l3d_ac->io_caller_slot = &non_l3d_caller_slot;
                non_l3d_ac->io_helper_slot = &non_l3d_helper_slot;
                non_l3d_ac->io_prev_sz     = &coarse_prev_sz;
                non_l3d_ac->owner_cpu      = (uintptr_t)c;
            }
        }
        c->x[0] = (uint64_t)display;
        c->x[1] = (uint64_t)draw_ctx_va;
        c->x[2] = (uint64_t)layer;
        c->x[3] = (uint64_t)step_flags;
        c->x[4] = 0ull;
        c->x[5] = (uint64_t)use_per_step;
        c->x[6] = (uint64_t)step_key;
        {
            uint64_t saved_lr = c->x[30];
            c->x[30] = 0x02a284a8ull;
            t22_draw_render_steps_entry(c, 1, &out_post_key);
            c->x[30] = saved_lr;
        }
        if (non_l3d_ac != NULL) {
            if (__builtin_expect(t22_host_load_rlx32(&s_t22_pool.shd_active) != 0u && my_cid == 0u, 0)) {
                t22_join_depth_shadow_c2(c);
            }
            non_l3d_ac->owner_cpu = 0u;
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
#ifndef GAME_HOT_HLE_STANDALONE
        t22_pin_serial_layer_cmd_pos(m, (uint32_t)dl_pool_va, my_cid, 16u);
#endif
        c->x[0] = dl_pool_va;
        c->x[1] = (uint64_t)draw_ctx_va;
        c->x[2] = (uint64_t)rinfo_va;
        c->x[3] = (uint64_t)str2_va;
        c->x[4] = (uint64_t)post_key;
        t22_call_hle(c, hle_game_02a29b80, 0x02a29b80ull, 0x02a28500ull);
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
    t22_call_hle(c, hle_game_02a2b710, 0x02a2b710ull, 0x02a28530ull);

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
    t22_call_hle(c, hle_game_029c33f0, 0x029c33f0ull, 0x02a28624ull);

    c->sp = saved_sp;

#ifndef GAME_HOT_HLE_STANDALONE
    if (_c1_rdr_outer) {
        ACNH_C1_END(ACNH_C1_RDR);
    } else if (_cx_rdr_outer) {
        if (my_cid == 1u) {
            ACNH_C0_ADD(rnd, _acnh_c1_t0);
        } else {
            ACNH_C2_ADD(rnd, _acnh_c1_t0);
        }
    }
    t22_core_arena_release(my_cid);
#endif
}

// ============================================================================
// Shared helpers for gsys::ModelScene::calc (0x02b4ced0) & drawPrep (0x02b4e9a0)
// ============================================================================

static inline void t22_prof_begin(Cpu *c, uint32_t prof_slot_va, uint64_t ss_vtbl,
                                  uint64_t str_va, uint32_t sp_str_va, uint64_t ret_lr) {
    uint8_t *m = c->mem;
    uint64_t prof64 = m_ld64(m, prof_slot_va);
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t prof = (uint32_t)prof64;
    if (__builtin_expect(prof == 0u ||
                         m_ld8(m, prof + 0x94u) == 0u ||
                         m_ld32(m, prof + 0x90u) == 0u, 1)) {
        return;
    }
#endif
    m_st64(m, sp_str_va + 0x00u, ss_vtbl);
    m_st64(m, sp_str_va + 0x08u, str_va);
    c->x[0] = prof64;
    c->x[1] = (uint64_t)sp_str_va;
    c->x[2] = 3ull;
    t22_call(c, 0x02b44a80ull, ret_lr);
}

static inline void t22_prof_end(Cpu *c, uint32_t prof_slot_va, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint64_t prof64 = m_ld64(m, prof_slot_va);
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t prof = (uint32_t)prof64;
    if (__builtin_expect(prof == 0u ||
                         m_ld8(m, prof + 0x94u) == 0u ||
                         m_ld32(m, prof + 0x90u) == 0u, 1)) {
        return;
    }
#endif
    c->x[0] = prof64;
    t22_call(c, 0x02b44b00ull, ret_lr);
}

static inline bool t22_scene_cb_active(const uint8_t *m, uint32_t self) {
    return ((m_ld8(m, self + 0x469u) & 1u) != 0u &&
            m_ld64(m, self + 0x4a8u) != 0ull &&
            (m_ld8(m, self + 0x472u) & 2u) == 0u);
}

static inline void t22_scene_cb(Cpu *c, uint32_t self, uint32_t stage_id, uint64_t ret_lr) {
    uint8_t *m = c->mem;
    if (!t22_scene_cb_active(m, self)) {
        return;
    }
    uint64_t cb = m_ld64(m, self + 0x4a8u);
    uint64_t vtbl = m_ld64(m, (uint32_t)cb);
    uint64_t fn   = m_ld64(m, (uint32_t)vtbl);
    c->x[0] = cb;
    c->x[1] = (uint64_t)stage_id;
    c->x[2] = (uint64_t)(self + 0x4b0u);
    t22_call(c, fn, ret_lr);
}

#if !defined(GAME_HOT_HLE_STANDALONE) && ACNH_DIAG_PROFILERS
// Wave Q4 (J6): Lock-free, atomic-free per-core wiiu_tb32() 600-frame top-8 jq job callback
// PC profiler. Measures true per-PC wall-clock time directly around t10_call_jq_job() and
// pre_job0 (eliminating proportional count-weighted misattribution!).
#define T22_JQ_PROF_SLOTS     32u

typedef struct T22JqProfEntry {
    uint32_t pc;
    uint32_t stage_mask;
    uint32_t jobs;
    uint32_t pad;
    uint64_t total_tb;
} T22JqProfEntry;

static T22JqProfEntry s_t22_jq_prof_core[3][T22_JQ_PROF_SLOTS] __attribute__((aligned(64)));
static volatile uint32_t s_t22_jq_prof_active = 0u;
static volatile uint32_t s_t22_jq_prof_stage  = 0u;

static inline void t22_jq_prof_wave_begin(uint32_t stage_id) {
    if (g_t22_render_smp_enable != 0u) {
        s_t22_jq_prof_stage = stage_id;
        t22_host_store_rel32(&s_t22_jq_prof_active, 1u);
    }
}

static inline void t22_jq_prof_wave_end(void) {
    if (t22_host_load_acq32(&s_t22_jq_prof_active) != 0u) {
        t22_host_store_rel32(&s_t22_jq_prof_active, 0u);
    }
}

void t22_jq_prof_record_tb(uint32_t pc, uint32_t dt_tb) {
    if (__builtin_expect(pc == 0u || t22_host_load_acq32(&s_t22_jq_prof_active) == 0u, 1)) {
        return;
    }
    int raw_c = wiiu_current_core();
    uint32_t ci = ((uint32_t)raw_c < 3u) ? (uint32_t)raw_c : 1u;
    T22JqProfEntry *tab = s_t22_jq_prof_core[ci];
    uint32_t sbit = 1u << (s_t22_jq_prof_stage & 15u);
    uint32_t slot = T22_JQ_PROF_SLOTS;
    uint32_t empty = T22_JQ_PROF_SLOTS;
    for (uint32_t i = 0u; i < T22_JQ_PROF_SLOTS; i++) {
        if (tab[i].pc == pc) {
            slot = i;
            break;
        }
        if (empty == T22_JQ_PROF_SLOTS && tab[i].pc == 0u) {
            empty = i;
        }
    }
    if (slot == T22_JQ_PROF_SLOTS) {
        slot = empty;
    }
    if (slot < T22_JQ_PROF_SLOTS) {
        tab[slot].pc          = pc;
        tab[slot].stage_mask |= sbit;
        tab[slot].jobs       += 1u;
        tab[slot].total_tb   += (uint64_t)dt_tb;
    }
}

static void t22_jq_prof_log_and_reset(uint32_t frame_num) {
    typedef struct T22JqProfMerged {
        uint32_t pc;
        uint32_t stage_mask;
        uint32_t jobs;
        uint64_t total_tb;
        uint64_t c1_tb;
    } T22JqProfMerged;
    T22JqProfMerged merged[T22_JQ_PROF_SLOTS];
    memset(merged, 0, sizeof(merged));
    uint32_t n = 0u;

    for (uint32_t ci = 0u; ci < 3u; ci++) {
        for (uint32_t i = 0u; i < T22_JQ_PROF_SLOTS; i++) {
            const T22JqProfEntry *e = &s_t22_jq_prof_core[ci][i];
            if (e->pc == 0u || e->jobs == 0u) {
                continue;
            }
            uint32_t slot = n;
            for (uint32_t k = 0u; k < n; k++) {
                if (merged[k].pc == e->pc) {
                    slot = k;
                    break;
                }
            }
            if (slot == n && n < T22_JQ_PROF_SLOTS) {
                merged[n].pc = e->pc;
                n++;
            }
            if (slot < T22_JQ_PROF_SLOTS) {
                merged[slot].stage_mask |= e->stage_mask;
                merged[slot].jobs       += e->jobs;
                merged[slot].total_tb   += e->total_tb;
                if (ci == 1u) {
                    merged[slot].c1_tb  += e->total_tb;
                }
            }
        }
    }

    if (n > 0u) {
        uint32_t order[T22_JQ_PROF_SLOTS];
        for (uint32_t i = 0u; i < n; i++) {
            order[i] = i;
        }
        uint32_t top = (n < 8u) ? n : 8u;
        for (uint32_t i = 0u; i < top; i++) {
            uint32_t best = i;
            for (uint32_t j = i + 1u; j < n; j++) {
                if (merged[order[j]].total_tb > merged[order[best]].total_tb) {
                    best = j;
                }
            }
            uint32_t tmp = order[i];
            order[i]     = order[best];
            order[best]  = tmp;
        }
#ifdef __WIIU__
        const double ticks_per_ms_600f = 62156.25 * 600.0;
#else
        const double ticks_per_ms_600f = 62500.0 * 600.0;
#endif
        LOG("[jq-prof] f=%u top%u:", (unsigned)frame_num, (unsigned)top);
        for (uint32_t i = 0u; i < top; i++) {
            const T22JqProfMerged *e = &merged[order[i]];
            double ms_per_f = (double)e->total_tb / ticks_per_ms_600f;
            double c1_per_f = (double)e->c1_tb    / ticks_per_ms_600f;
            LOG(" 0x%08x(%.2fms/f,c1=%.2f,j=%u,st=0x%x)",
                (unsigned)e->pc, ms_per_f, c1_per_f, (unsigned)e->jobs, (unsigned)e->stage_mask);
        }
        LOG("\n");
    }
    memset(s_t22_jq_prof_core, 0, sizeof(s_t22_jq_prof_core));
}
#endif

#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q8 (Arch 1 Rank 3) + Wave Q9 (Cut Q9-1C): Skip empty-queue AND tiny (<= 4 light jobs)
// WorkerMgr::run + WorkerMgr::sync barriers on Stages 3, 6, 7, and 12 (drawPrep 0x02b4e9a0).
// Rejects EffectMgr (0x02b520d0) and non-calcGPU/heavy jobs in Stage 12. Executes pending jobs
// synchronously on Core 1, drains rings & updates exact wmgr/worker/JQ state with ZERO wakes!
static __attribute__((noinline)) ACNH_HOT int t22_try_inline_tiny_jqs_stage(Cpu *c, uint32_t wm32,
                                                                   uint32_t stage_id) {
    uint8_t *m = c->mem;
    if (m_ld8(m, wm32 + 0x8cu) != 0u || m_ld32(m, wm32 + 0x88u) == 0u) {
        return 0;
    }
    uint32_t nw   = m_ld32(m, wm32 + 0x68u);
    uint32_t warr = m_ldp32(m, wm32 + 0x70u);
    if (nw < 1u || nw > 8u || warr == 0u) {
        return 0;
    }
    uint8_t  all_bg   = m_ld8(m, wm32 + 0x8du);
    uint32_t w0       = m_ldp32(m, warr);
    if (all_bg == 0u) {
        uint32_t w0_vt = (w0 != 0u) ? m_ldp32(m, w0) : 0u;
        if (w0 == 0u || w0_vt == 0u ||
            m_ld64(m, w0_vt + 0x98u) != 0x029b7460ull ||
            m_ld32(m, w0 + 0x104u) != 0u ||
            m_ld32(m, w0 + 0x130u) != 0u) {
            return 0;
        }
    }
    uint64_t arena_hi = (g_guest_arena_size != 0u)
                      ? ((uint64_t)GUEST_LO + (uint64_t)g_guest_arena_size)
                      : 0x40000000ull;
    uint32_t w_vas[8];
    uint32_t w_cnts[8];
    uint32_t w_jqs[8][16];
    uint32_t uniq_jqs[16];
    uint32_t uniq_totals[16];
    uint32_t n_uniq     = 0u;
    uint32_t total_ring = 0u;
    uint32_t pend_job_va[4];
    uint64_t pend_job_fn[4];
    uint32_t n_pend     = 0u;

    for (uint32_t k = 0u; k < nw; k++) {
        uint32_t w = m_ldp32(m, warr + (k << 3));
        if (w == 0u ||
            m_ld32(m, w + 0x158u + 0x20u) != 2u ||
            m_ld8(m,  w + 0x158u + 0x24u) != 0u) {
            return 0;
        }
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (m_ld64(m, w + 0x138u) != 0ull ||
            m_ld32(m, w + 0x108u) != 0u ||
            m_ld32(m, w + 0x130u) != 0u) {
            return 0;
        }
        uint32_t cnt   = m_ld32(m, w + 0x128u);
        uint32_t head  = m_ld32(m, w + 0x124u);
        uint32_t cap   = m_ld32(m, w + 0x120u);
        uint64_t buf64 = m_ld64(m, w + 0x118u);
        if (cnt > 0u) {
            if (cap == 0u || cnt > cap || cnt > 16u || head >= cap ||
                !t22_va_in_arena(buf64, (uint64_t)cap * 8ull, arena_hi)) {
                return 0;
            }
            for (uint32_t j = 0u; j < cnt; j++) {
                uint32_t idx = head + j;
                if (idx >= cap) idx -= cap;
                uint64_t jq64 = m_ld64(m, (uint32_t)buf64 + (idx << 3));
                if (!t22_va_in_arena(jq64, 0xc8ull, arena_hi)) {
                    return 0;
                }
                uint32_t jq32 = (uint32_t)jq64;
                int seen = 0;
                for (uint32_t u = 0u; u < n_uniq; u++) {
                    if (uniq_jqs[u] == jq32) {
                        seen = 1;
                        break;
                    }
                }
                if (!seen) {
                    if (n_uniq >= 16u) {
                        return 0;
                    }
                    uint64_t vt64 = m_ld64(m, jq32);
                    if (!t22_va_in_arena(vt64, 0x20ull, arena_hi)) {
                        return 0;
                    }
                    if (m_ld64(m, (uint32_t)vt64 + 0x08u) != 0x029b6550ull ||
                        m_ld64(m, (uint32_t)vt64 + 0x10u) != 0x029b67c0ull) {
                        return 0;
                    }
                    uint32_t total = m_ld32(m, jq32 + 0xc0u);
                    uint32_t cur   = m_ld32(m, jq32 + 0xc4u);
                    uint32_t done  = m_ld32(m, jq32 + 0x70u);
                    if (total != 0u && cur < total) {
                        uint32_t pending = total - cur;
                        if (all_bg != 0u ||
                            m_ld32(m, jq32 + 0x18u) != 0u ||
                            (m_ld32(m, jq32 + 0x20u) & 1u) == 0u ||
                            done != cur ||
                            n_pend + pending > 4u) {
                            return 0;
                        }
                        uint32_t jcap  = m_ld32(m, jq32 + 0xb0u);
                        uint64_t jarr64 = m_ld64(m, jq32 + 0xb8u);
                        if (jcap < total ||
                            !t22_va_in_arena(jarr64, (uint64_t)total * 8ull, arena_hi)) {
                            return 0;
                        }
                        uint32_t jarr = (uint32_t)jarr64;
                        for (uint32_t ji = cur; ji < total; ji++) {
                            uint64_t j64 = m_ld64(m, jarr + (ji << 3));
                            if (!t22_va_in_arena(j64, 0x20ull, arena_hi)) {
                                return 0;
                            }
                            uint32_t j32   = (uint32_t)j64;
                            uint64_t jvt64 = m_ld64(m, j32);
                            if (!t22_va_in_arena(jvt64, 0x18ull, arena_hi)) {
                                return 0;
                            }
                            uint64_t jfn = m_ld64(m, (uint32_t)jvt64 + 0x10u);
                            if (jfn == 0ull || jfn == 0x02b520d0ull) {
                                return 0; // Never inline EffectMgr (0x02b520d0) or null fn!
                            }
                            if (stage_id == 12u) {
                                // Stage 12 (drawPrep 0x02b4e9a0): ONLY inline light calcGPU (+0x18 == 4),
                                // Stage-11-style light 0x02af3540, or empty ret (0x010019c0).
                                int ok12 = (jfn == 0x010019c0ull ||
                                            jfn == 0x02af3540ull ||
                                            (jfn == 0x02a29050ull && m_ld32(m, j32 + 0x18u) == 4u));
                                if (!ok12) {
                                    return 0;
                                }
                            }
                            pend_job_va[n_pend] = j32;
                            pend_job_fn[n_pend] = jfn;
                            n_pend++;
                        }
                    } else if (total != 0u && done < total) {
                        return 0;
                    }
                    uniq_jqs[n_uniq]    = jq32;
                    uniq_totals[n_uniq] = total;
                    n_uniq++;
                }
                w_jqs[k][j] = jq32;
                total_ring++;
            }
        }
        w_vas[k]  = w;
        w_cnts[k] = cnt;
    }
    if (total_ring == 0u) {
        return 0;
    }

    uint64_t tick     = rt_ticks();
    uint64_t saved_x0 = c->x[0];
    m_st32(m, wm32 + 0x90u, m_ld32(m, wm32 + 0x90u) + 1u);
    m_st64(m, wm32 + 0x98u, tick);
    for (uint32_t k = 0u; k < nw; k++) {
        uint32_t w   = w_vas[k];
        uint32_t cnt = w_cnts[k];
        if (cnt > 0u) {
            m_st32(m, w + 0x124u, 0u);
            m_st32(m, w + 0x128u, 0u);
        }
    }
    if (n_pend > 0u) {
        for (uint32_t u = 0u; u < n_uniq; u++) {
            uint32_t jq32  = uniq_jqs[u];
            uint32_t total = uniq_totals[u];
            if (m_ld32(m, jq32 + 0xc4u) < total) {
                m_st32(m, jq32 + 0xc4u, total);
            }
        }
        for (uint32_t pi = 0u; pi < n_pend; pi++) {
            uint64_t jfn = pend_job_fn[pi];
            if (jfn != T22_EMPTY_VIRTUAL_PC) {
                c->x[0] = (uint64_t)pend_job_va[pi];
                t22_call(c, jfn, 0x029b672cull);
            }
        }
        for (uint32_t u = 0u; u < n_uniq; u++) {
            uint32_t jq32  = uniq_jqs[u];
            uint32_t total = uniq_totals[u];
            if (m_ld32(m, jq32 + 0x70u) < total) {
                m_st32(m, jq32 + 0x70u, total);
            }
        }
    }
    for (uint32_t k = 0u; k < nw; k++) {
        uint32_t w   = w_vas[k];
        uint32_t cnt = w_cnts[k];
        if (cnt > 0u) {
            uint32_t cid      = m_ld32(m, w + 0x104u);
            int64_t  cid64    = (int64_t)(int32_t)cid;
            int64_t  slot_cid = (cid < 3u) ? cid64 : 0LL;
            for (uint32_t j = 0u; j < cnt; j++) {
                uint32_t jq32    = w_jqs[k][j];
                uint32_t cnt_cap = m_ld32(m, jq32 + 0x90u);
                uint32_t cnt_arr = m_ldp32(m, jq32 + 0x98u);
                if (cnt_arr != 0u) {
                    int64_t  coff   = (cnt_cap > cid) ? (cid64 << 2) : 0LL;
                    uint32_t cnt_va = (uint32_t)((int64_t)cnt_arr + coff);
                    uint32_t prev_c = m_ld32(m, cnt_va) + 1u;
                    m_st32(m, cnt_va, (prev_c >= 9u) ? (prev_c % 9u) : prev_c);
                }
                if (m_ld32(m, jq32 + 0x28u + 0x20u) != 2u) {
                    c->x[0] = (uint64_t)(jq32 + 0x28u + 0x20u);
                    hle_nn_os_signal_light_event(c);
                }
                m_st32(m, (uint32_t)((int64_t)jq32 + 0x64LL + (slot_cid << 2)), 0u);
            }
        }
        if (cnt > 0u || (k == 0u && all_bg == 0u)) {
            m_st32(m, w + 0x148u, m_ld32(m, w + 0x148u) + 1u);
            m_st64(m, w + 0x150u, tick);
            m_st64(m, w + 0x138u, 0ull);
            m_st64(m, w + 0x140u, 0ull);
            m_st32(m, w + 0x108u, 0u);
        }
    }
    c->x[0] = saved_x0;
    m_st32(m, wm32 + 0x88u, 0u);
    t22_host_fetch_add_rlx32(&s_t22_pool.stat_empty_stage_skips, 1u);
    return 1;
}
#endif

// C5: Fast-skip an empty WorkerMgr::run + WorkerMgr::sync pair in multi-threaded mode
// ONLY when mathematically proven that:
//   1. single_threaded (+0x8c) == 0 && mNumJobQueues (+0x88) == 0 && 1 <= nw <= 8 && warr != 0
//   2. EVERY worker w_k (0..nw-1) is 100% idle & already signaled (mFinishEvent+0x20 == 2,
//      isAutoClear+0x24 == 0, acquire fence, mQueueCount+0x128 == 0, mCurJobQueue+0x138 == 0,
//      mState+0x108 == 0)
//   3. If all_bg (+0x8d) == 0, worker[0] uses exact sead::Worker::proc_ (0x029b7460), core 0
//      (no spin latch), and uncontended spinlock (+0x130 == 0).
// Preserves 100% of observable guest state updates (wmgr+0x90/0x98/0x88 and, when all_bg==0,
// w0+0x148/0x150/0x138/0x140/0x108) while skipping spinlock atomics & LightEvent signal/wait!
static inline ACNH_HOT void t22_wmgr_run_sync(Cpu *c, uint64_t wmgr, uint32_t stage_id,
                                     uint64_t lr_run, uint64_t lr_sync) {
    if (wmgr == 0ull) {
        return;
    }
#ifdef GAME_HOT_HLE_STANDALONE
    (void)stage_id;
    c->x[0] = wmgr;
    t22_call(c, 0x029b6c90ull, lr_run);
    c->x[0] = wmgr;
    t22_call(c, 0x029b6e40ull, lr_sync);
#else
    if (__builtin_expect(g_t22_render_smp_enable != 0u, 1)) {
        uint8_t *m    = c->mem;
        uint32_t wm32 = (uint32_t)wmgr;
        if (m_ld8(m, wm32 + 0x8cu) == 0u && m_ld32(m, wm32 + 0x88u) == 0u) {
            uint32_t nw   = m_ld32(m, wm32 + 0x68u);
            uint32_t warr = m_ldp32(m, wm32 + 0x70u);
            if (nw >= 1u && nw <= 8u && warr != 0u) {
                uint8_t  all_bg    = m_ld8(m, wm32 + 0x8du);
                uint32_t w0        = m_ldp32(m, warr);
                bool     all_empty = true;
                for (uint32_t k = 0u; k < nw; k++) {
                    uint32_t w = m_ldp32(m, warr + (k << 3));
                    if (w == 0u ||
                        m_ld32(m, w + 0x158u + 0x20u) != 2u ||
                        m_ld8(m,  w + 0x158u + 0x24u) != 0u) {
                        all_empty = false;
                        break;
                    }
                    __atomic_thread_fence(__ATOMIC_ACQUIRE);
                    if (m_ld32(m, w + 0x128u) != 0u ||
                        m_ld64(m, w + 0x138u) != 0ull ||
                        m_ld32(m, w + 0x108u) != 0u) {
                        all_empty = false;
                        break;
                    }
                }
                if (all_empty && all_bg == 0u) {
                    uint32_t w0_vt = m_ldp32(m, w0);
                    if (w0_vt == 0u ||
                        m_ld64(m, w0_vt + 0x98u) != 0x029b7460ull ||
                        m_ld32(m, w0 + 0x104u) != 0u ||
                        m_ld32(m, w0 + 0x130u) != 0u) {
                        all_empty = false;
                    }
                }
                if (all_empty) {
                    uint64_t tick = rt_ticks();
                    // Exact WorkerMgr::run (0x029b6c90) state updates
                    m_st32(m, wm32 + 0x90u, m_ld32(m, wm32 + 0x90u) + 1u);
                    m_st64(m, wm32 + 0x98u, tick);
                    // Exact WorkerMgr::sync -> Worker::proc_ (0x029b7460) updates for worker[0]
                    if (all_bg == 0u) {
                        m_st32(m, w0 + 0x148u, m_ld32(m, w0 + 0x148u) + 1u);
                        m_st64(m, w0 + 0x150u, tick);
                        m_st64(m, w0 + 0x138u, 0ull);
                        m_st64(m, w0 + 0x140u, 0ull);
                        m_st32(m, w0 + 0x108u, 0u);
                    }
                    // Exact WorkerMgr::sync (0x029b6e40) post-condition
                    m_st32(m, wm32 + 0x88u, 0u);
                    t22_host_fetch_add_rlx32(&s_t22_pool.stat_empty_stage_skips, 1u);
                    return;
                }
            }
        } else if ((stage_id == 3u || stage_id == 6u || stage_id == 7u || stage_id == 12u) &&
                   t22_try_inline_tiny_jqs_stage(c, wm32, stage_id) != 0) {
            return;
        }
    }
#if ACNH_DIAG_PROFILERS
    t22_jq_prof_wave_begin(stage_id);
#else
    (void)stage_id;
#endif
    uint64_t saved_lr = c->x[30];
    c->x[0]  = wmgr;
    c->x[30] = lr_run;
    hle_game_029b6c90(c);
    c->x[0]  = wmgr;
    c->x[30] = lr_sync;
    hle_game_029b6e40(c);
    c->x[30] = saved_lr;
#if ACNH_DIAG_PROFILERS
    t22_jq_prof_wave_end();
#endif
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
#ifndef GAME_HOT_HLE_STANDALONE
// Shared out-of-line helper so masking busy helper cores adds only 1 isync total across the TU.
static __attribute__((noinline)) uint32_t t22_get_busy_helper_cores(void) {
    return t22_reap_quarantined_helpers(&s_t22_pool) |
           (t22_host_load_acq32(&s_t22_pool.core_active_mask) & 0x6u);
}
#endif

// HARD INVARIANT: Never route WorkerMgr render queues to a quarantined or helper-owned core
// (fixes low-draw Tent-exit draws < 48 deadlock on both Cemu and Real Wii U).
static inline uint32_t t22_mask_busy_helper_cores(uint32_t mask) {
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t busy = t22_get_busy_helper_cores();
    if (__builtin_expect(busy != 0u, 0)) {
        uint32_t safe = mask & ~busy;
        return (safe != 0u) ? safe : 0x1u;
    }
#endif
    return mask;
}

static inline uint32_t t22_render_queue_core_mask(const uint8_t *m, uint64_t wmgr,
                                                  uint32_t all_cores, uint32_t stock_mask) {
    uint32_t res = stock_mask;
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(g_t22_render_smp_enable != 0u &&
                         (all_cores & 0x5u) == 0x5u &&
                         wmgr != 0ull, 1)) {
        if (m_ld32(m, (uint32_t)wmgr + 0x68u) >= 3u) {
            s_t22_pool.stat_ced0_widens++;
            if (t22_gx2_busy() != 0u) {
                s_t22_pool.stat_ced0_gx2_masked++;
                res = all_cores & ~0x2u;
            } else {
                res = all_cores;
            }
        }
    }
#else
    (void)m;
    (void)wmgr;
    (void)all_cores;
#endif
    return t22_mask_busy_helper_cores(res);
}

#ifndef GAME_HOT_HLE_STANDALONE
// Wave J Fix P1.1b: Inspect jarr[1..nj8-1] of renderer+0x1a8 (jq8).
// In agl::lyr::Renderer draw-layer jobs (0x02a29050), [job+0x18] == 0 is heavy
// RenderDisplay::drawLayer, while non-zero (1=debug, 2=begin, 3=end) is a tiny non-drawLayer job!
// Returns 1 iff all tail jobs jarr[1..nj8-1] are valid non-drawLayer lightweight jobs.
static inline int t22_jq8_tail_is_light(const uint8_t *m, uint32_t jq8, uint32_t nj8) {
    if (nj8 < 2u || m_ld32(m, jq8 + 0xb0u) < nj8) {
        return 0;
    }
    uint32_t jarr = m_ldp32(m, jq8 + 0xb8u);
    if (jarr == 0u) {
        return 0;
    }
    for (uint32_t k = 1u; k < nj8; k++) {
        uint64_t jk = m_ld64(m, jarr + (k << 3));
        if (jk == 0ull || (jk >> 32) != 0ull) {
            return 0;
        }
        if (m_ld32(m, (uint32_t)jk + 0x18u) == 0u) {
            return 0;
        }
    }
    return 1;
}
#endif

// Stage 8 (Large = Layer3D) routing (Wave Q6 True Core-2 Reservation during pre_job0):
//   - Gated on g_t22_stage8_isolate_min_draws (48 draws on Wii U, matching g_t22_coarse_min_draws!)
//     so CharaMake, Airport, Flyover, and Island isolate Large #0 cleanly (c2_busy -> 0.0/f).
//   - When g_t22_defer_c0_middle != 0 && !wmgr_disabled && !all_bg && nj8 >= 2:
//     * ALWAYS return 0x1u (Core 1 only) at t=0 — even when Large #1 is a real drawLayer or
//       when GX2 is busy on Core 0 — so Core 2 stays 100% free as a helper for Large #0!
//     * Immediately after pre_job0 finishes Large #0, t22_unlock_c2_tail_steal() unlocks jq8
//       (Large #1) + jq9 (Middle) + cb8 + jq10 (Small) + jq11 for BOTH Core 2 AND GX2-idle Core 0!
//   - When nj8 == 1: 0x1u (Core 1 runs Large #0 immediately).
static inline uint32_t t22_render_large_queue_core_mask(const uint8_t *m, uint64_t wmgr,
                                                        uint32_t all_cores, uint32_t stock_mask,
                                                        uint32_t jq8, uint32_t nj8) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(g_t22_render_smp_enable != 0u &&
                         (all_cores & 0x5u) == 0x5u &&
                         wmgr != 0ull &&
                         g_nvn_last_frame_draws >= g_t22_stage8_isolate_min_draws, 0)) {
        if (m_ld32(m, (uint32_t)wmgr + 0x68u) >= 3u) {
            s_t22_pool.stat_ced0_widens++;
            uint32_t res = 0x1u;
            // Wave Q9 (Cut Q9-1B): Coarse whole-layer Stage 8 offload at t=0 — Core 1 pre-claims
            // Large #0 (Layer3D) and Core 2 immediately claims Large #1 (0x5u) instead of holding
            // Core 2 dormant while whole independent layers sit queued!
            if (g_t22_stage8_coarse_layers != 0u && g_t22_defer_c0_middle == 0u) {
                if (nj8 >= 2u) {
                    if (t22_gx2_busy() != 0u) {
                        s_t22_pool.stat_ced0_gx2_masked++;
                    }
                    res = all_cores & ~0x2u; // 0x5u: Core 1 (Large #0) + Core 2 (Large #1)
                }
            } else if (nj8 >= 2u) {
                int defer_reserve = (g_t22_defer_c0_middle != 0u &&
                                     m_ld8(m, (uint32_t)wmgr + 0x8cu) == 0u &&
                                     m_ld8(m, (uint32_t)wmgr + 0x8du) == 0u);
                if (t22_gx2_busy() != 0u) {
                    s_t22_pool.stat_ced0_gx2_masked++;
                    res = defer_reserve ? 0x1u : (all_cores & ~0x2u);
                } else if (defer_reserve) {
                    res = 0x1u;
                } else if ((all_cores & 0x3u) == 0x3u && t22_jq8_tail_is_light(m, jq8, nj8)) {
                    res = all_cores & ~0x4u;
                } else {
                    res = all_cores & ~0x2u;
                }
            }
            return t22_mask_busy_helper_cores(res);
        }
    }
#else
    (void)jq8;
    (void)nj8;
#endif
    return t22_render_queue_core_mask(m, wmgr, all_cores, stock_mask);
}

// Stage 9 (Middle) & Stage 10 (Small) routing (Wave Q6 + Wave R2):
//   - Gated on g_t22_stage8_isolate_min_draws (48 draws on Wii U).
//   - When g_t22_defer_c0_middle != 0 && !wmgr_disabled && !all_bg && stage8_nj >= 2u:
//     * For Middle (is_small == 0): return 0x1u so Core 2 stays 100% dormant for Layer3D Steps 0..4
//       and heavy Middle #0 (eui::Draw) routes to Core 2 at step_idx >= 5 tail-steal!
//     * For Small (is_small != 0): on Real Wii U when !t22_gx2_busy(), bypass defer_c0_middle at t=0
//       (returning 0x3u when stage8_nj >= 2u, or all_cores when stage8_nj < 2u) so idle Core 0
//       immediately drains Small alongside Stage 11 + cb8 while Core 1 + Core 2 run Layer3D Steps 0..4!
//   - When stage8_nj == 1u (and defer_reserve active): 0x5u (Core 1 + Core 2 ONLY).
static inline uint32_t t22_render_middle_queue_core_mask(const uint8_t *m, uint64_t wmgr,
                                                         uint32_t all_cores, uint32_t stock_mask,
                                                         uint32_t stage8_nj, int is_small) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(g_t22_render_smp_enable != 0u &&
                         (all_cores & 0x5u) == 0x5u &&
                         wmgr != 0ull &&
                         g_nvn_last_frame_draws >= g_t22_stage8_isolate_min_draws, 0)) {
        if (m_ld32(m, (uint32_t)wmgr + 0x68u) >= 3u) {
            s_t22_pool.stat_ced0_widens++;
            uint32_t res;
            // Wave Q9 (Cut Q9-1B): Coarse whole-layer Stage 8/9 offload at t=0 — route Middle
            // (heavy #0 = eui::Draw!) & Small to Core 2 (+ idle Core 0 when !t22_gx2_busy()) so
            // Core 1 runs ONLY Layer3D (dl c1 -> 1.00/f, eui::Draw 100% off Core 1!).
            if (g_t22_stage8_coarse_layers != 0u && g_t22_defer_c0_middle == 0u) {
                if (t22_gx2_busy() != 0u) {
                    s_t22_pool.stat_ced0_gx2_masked++;
                    res = all_cores & ~0x2u; // 0x5u: Core 1 + Core 2
                } else {
                    res = all_cores; // 0x7u: Core 2 takes heavy Middle #0 (eui::Draw), Core 0 takes Small/tail
                }
            } else {
                (void)is_small;
                uint32_t gx2_busy = t22_gx2_busy();
                // Keep BOTH Middle (eui::Draw) and Small deferred to 0x1u (0x5u when stage8_nj < 2u)
                // at Stage 8 t=0 even when rt_is_real_wiiu() && gx2_busy == 0 so Core 0 (w1) stays
                // 100% dormant during Steps 0..5 and immediately splits Forward Opaque & Step 5 Xlu
                // 50/50 with Core 1 while Core 2 runs shd_c2!
                int defer_reserve = (g_t22_defer_c0_middle != 0u &&
                                     m_ld8(m, (uint32_t)wmgr + 0x8cu) == 0u &&
                                     m_ld8(m, (uint32_t)wmgr + 0x8du) == 0u);
                if (gx2_busy != 0u) {
                    s_t22_pool.stat_ced0_gx2_masked++;
                    res = (defer_reserve && stage8_nj >= 2u) ? 0x1u : (all_cores & ~0x2u);
                } else if (defer_reserve) {
                    res = (stage8_nj >= 2u) ? 0x1u : (all_cores & ~0x2u);
                } else if (stage8_nj >= 2u && (all_cores & 0x3u) == 0x3u) {
                    res = all_cores & ~0x4u;
                } else {
                    res = all_cores;
                }
            }
            return t22_mask_busy_helper_cores(res);
        }
    }
#else
    (void)stage8_nj;
    (void)is_small;
#endif
    return t22_render_queue_core_mask(m, wmgr, all_cores, stock_mask);
}

// GX2-aware core mask for gsys::ModelScene::drawPrep (0x02b4e9a0) renderer+0x400 (calcGPU):
// avoids scheduling whole-layer calcGPU jobs onto Wii U Core 0 (Switch core 1 = bit 1) while
// AcnhGx2Owner is actively replaying, keeping Core 1 + Core 2 stall-free with zero extra DLs.
static inline uint32_t t22_e9a0_queue_core_mask(const uint8_t *m, uint64_t wmgr, uint32_t all_cores) {
    uint32_t res = all_cores;
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(g_t22_render_smp_enable != 0u &&
                         (all_cores & 0x5u) == 0x5u &&
                         wmgr != 0ull &&
                         t22_gx2_busy() != 0u, 0)) {
        if (m_ld32(m, (uint32_t)wmgr + 0x68u) >= 3u) {
            res = all_cores & ~0x2u;
        }
    }
#else
    (void)m;
    (void)wmgr;
#endif
    return t22_mask_busy_helper_cores(res);
}

// Global GX2 Core-0 masking helpers (Wave 71 Audit #4 + Wave K g_gx2_fifo_pending):
//   - Direct WorkerMgr::pushJobQueue (0x029b6b90) wrapper ensures bit 1 (Wii U Core 0 / Switch
//     core 1) is ALWAYS masked out whenever g_gx2_replaying|g_gx2_fifo_pending != 0 and another core (0x5) is set.
//   - RAII guard on sead::CoreInfo::sCoreIdMask (`*(u32*)(*(u32*)0x04319908)`) masks Core 0 across
//     ALL ModelScene/ModelMgr wave push helpers (0x02b52030, 0x02afa1e0, 0x02aef960) which call
//     hot_0 f_29b6b90 directly in C. Exhaustive gen_turbo audit proved 0x04319908 is written ONLY
//     once at boot (f_29ac9c0) and read ONLY on Core 1 during ModelScene::calc/drawPrep while
//     WorkerMgr background workers are asleep (always restored BEFORE WorkerMgr::run!).
static inline void t22_push_job_queue(Cpu *c, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t mask = (uint32_t)c->x[3];
    if (__builtin_expect(g_t22_render_smp_enable != 0u && t22_gx2_busy() != 0u, 0)) {
        if ((mask & 0x2u) != 0u && (mask & 0x5u) != 0u) {
            mask &= ~0x2u;
            s_t22_pool.stat_wave_gx2_masked++;
        }
    }
    if (__builtin_expect(mask != 0u, 1)) {
        mask = t22_mask_busy_helper_cores(mask);
        c->x[3] = (uint64_t)mask;
    }
#endif
    t22_call(c, 0x029b6b90ull, ret_lr);
}

#ifndef GAME_HOT_HLE_STANDALONE
typedef struct T22Gx2MaskGuard {
    uint32_t core_mask_va;
    uint32_t orig_mask;
    uint32_t masked;
    uint32_t push_override;
} T22Gx2MaskGuard;

static inline void t22_gx2_mask_global_begin(uint8_t *m, uint64_t wmgr, T22Gx2MaskGuard *g) {
    g->core_mask_va  = 0u;
    g->orig_mask     = 0u;
    g->masked        = 0u;
    g->push_override = 0u;
    if (__builtin_expect(g_t22_render_smp_enable != 0u &&
                         wmgr != 0ull &&
                         t22_gx2_busy() != 0u, 0)) {
        if (m_ld32(m, (uint32_t)wmgr + 0x68u) >= 3u) {
            uint32_t ptr = m_ldp32(m, 0x04319908u);
            if (ptr != 0u) {
                uint32_t orig = m_ld32(m, ptr);
                if ((orig & 0x2u) != 0u && (orig & 0x5u) != 0u) {
                    g->core_mask_va = ptr;
                    g->orig_mask    = orig;
                    g->masked       = 1u;
                    m_st32(m, ptr, orig & ~0x2u);
                    s_t22_pool.stat_wave_gx2_masked++;
                }
            }
        }
    }
}

// Wave O (Cut O4) + R6: Stage 1/2/3/6/7 Core-0 GX2 guard — mask Core 0 whenever GX2 is busy
// (t22_gx2_busy() != 0, i.e. g_gx2_replaying | g_gx2_fifo_pending) so active 12-17 ms GX2 replay
// does not let hot_0 Stage 1/2/3/6/7 pushes schedule SeadWorker1 onto Core 0 and stall Core 1 at
// WorkerMgr::sync!
static inline void t22_gx2_replaying_mask_global_begin(uint8_t *m, uint64_t wmgr, T22Gx2MaskGuard *g) {
    g->core_mask_va  = 0u;
    g->orig_mask     = 0u;
    g->masked        = 0u;
    g->push_override = 0u;
    if (__builtin_expect(g_t22_render_smp_enable != 0u &&
                         wmgr != 0ull &&
                         t22_gx2_busy() != 0u, 0)) {
        if (m_ld32(m, (uint32_t)wmgr + 0x68u) >= 3u) {
            uint32_t ptr = m_ldp32(m, 0x04319908u);
            if (ptr != 0u) {
                uint32_t orig = m_ld32(m, ptr);
                if ((orig & 0x2u) != 0u && (orig & 0x5u) != 0u) {
                    g->core_mask_va = ptr;
                    g->orig_mask    = orig;
                    g->masked       = 1u;
                    m_st32(m, ptr, orig & ~0x2u);
                    s_t22_pool.stat_wave_gx2_masked++;
                }
            }
        }
    }
}

static inline void t22_gx2_mask_global_end(uint8_t *m, const T22Gx2MaskGuard *g) {
    if (__builtin_expect(g->push_override != 0u, 0)) {
        t12_set_jq_push_mask_override(0u);
    }
    if (__builtin_expect(g->masked != 0u, 0)) {
        m_st32(m, g->core_mask_va, g->orig_mask);
    }
}

// Wave I (R1) + Wave K: Stage 8..11 global core mask guard on [0x04319908] + t12 push override:
//   - When g_gx2_replaying|g_gx2_fifo_pending != 0: masks bit 1 (~0x2u -> 0x5u) on [0x04319908],
//     and if Core 2 is reserved for Large #0 (stage8_nj >= 2 && dense), sets t12 push override to
//     0x1u (Core-1-only) so neither GX2 Core 0 nor Core 2 is polluted at t=0!
//   - When !gx2_busy && stage8_nj >= 2u in dense 3D scenes: masks bit 2 (~0x4u -> 0x3u,
//     Core 1 + Core 0 ONLY) AND brackets pushes with t12_set_jq_push_mask_override(0x3u) so
//     Stage-8 scene callbacks (0x02c6fea0) that bypass [0x04319908] cannot leak onto Core 2 at t=0!
//   - ALWAYS restored right after push by t22_gx2_mask_global_end() BEFORE WorkerMgr::run!
static inline void t22_stage11_mask_global_begin(uint8_t *m, uint64_t wmgr,
                                                 uint32_t stage8_nj, T22Gx2MaskGuard *g) {
    g->core_mask_va  = 0u;
    g->orig_mask     = 0u;
    g->masked        = 0u;
    g->push_override = 0u;
    if (__builtin_expect(wmgr == 0ull, 0)) {
        return;
    }
    if (m_ld32(m, (uint32_t)wmgr + 0x68u) < 3u) {
        return;
    }
    uint32_t ptr      = m_ldp32(m, 0x04319908u);
    uint32_t gx2_busy = 0u;
    if (__builtin_expect(g_t22_render_smp_enable != 0u, 1)) {
        gx2_busy          = t22_gx2_busy();
        int isolate       = (g_nvn_last_frame_draws >= g_t22_stage8_isolate_min_draws);
        int coarse_layers = (g_t22_stage8_coarse_layers != 0u && g_t22_defer_c0_middle == 0u && isolate);
        if (coarse_layers) {
            // Wave Q9 (Cut Q9-1B): Push cb8 (0x02c6fea0) & Stage 11 (0x02af3540) to Core 2 + idle
            // Core 0 at t=0 (0x5u when GX2 busy, 0x7u when GX2 idle) — NEVER hold Core 2 dormant!
            if (gx2_busy != 0u) {
                if (ptr != 0u) {
                    uint32_t orig = m_ld32(m, ptr);
                    if ((orig & 0x2u) != 0u && (orig & 0x5u) != 0u) {
                        g->core_mask_va = ptr;
                        g->orig_mask    = orig;
                        g->masked       = 1u;
                        m_st32(m, ptr, orig & ~0x2u);
                        s_t22_pool.stat_wave_gx2_masked++;
                    }
                }
                g->push_override = 0x5u;
                t12_set_jq_push_mask_override(0x5u);
            }
        } else {
            int reserve_c2 = (stage8_nj >= 2u && isolate);
            // Always keep Core 0 (w1) dormant at Stage 8 t=0 when g_t22_defer_c0_middle != 0u (even when
            // rt_is_real_wiiu() && gx2_busy == 0u) so Core 0 immediately joins Layer3D Steps 0..5 splits!
            int defer_c0   = (g_t22_defer_c0_middle != 0u &&
                              m_ld8(m, (uint32_t)wmgr + 0x8du) == 0u);
            if (gx2_busy != 0u) {
                if (ptr != 0u) {
                    uint32_t orig = m_ld32(m, ptr);
                    if ((orig & 0x2u) != 0u && (orig & 0x5u) != 0u) {
                        g->core_mask_va = ptr;
                        g->orig_mask    = orig;
                        g->masked       = 1u;
                        m_st32(m, ptr, orig & ~0x2u);
                        s_t22_pool.stat_wave_gx2_masked++;
                    }
                }
                if (reserve_c2) {
                    g->push_override = 0x1u;
                    t12_set_jq_push_mask_override(0x1u);
                }
            } else if (reserve_c2) {
                if (defer_c0) {
                    if (ptr != 0u) {
                        uint32_t orig = m_ld32(m, ptr);
                        if ((orig & 0x6u) != 0u && (orig & 0x1u) != 0u) {
                            g->core_mask_va = ptr;
                            g->orig_mask    = orig;
                            g->masked       = 1u;
                            m_st32(m, ptr, orig & ~0x6u);
                        }
                    }
                    g->push_override = 0x1u;
                    t12_set_jq_push_mask_override(0x1u);
                } else {
                    if (ptr != 0u) {
                        uint32_t orig = m_ld32(m, ptr);
                        if ((orig & 0x4u) != 0u && (orig & 0x3u) == 0x3u) {
                            g->core_mask_va = ptr;
                            g->orig_mask    = orig;
                            g->masked       = 1u;
                            m_st32(m, ptr, orig & ~0x4u);
                        }
                    }
                    g->push_override = 0x3u;
                    t12_set_jq_push_mask_override(0x3u);
                }
            } else if (isolate && defer_c0) {
                // stage8_nj == 1u && !gx2_busy: keep Core 0 dormant for Large #0, route cb(8..11)/Stage 11 to Core 1+2!
                if (ptr != 0u) {
                    uint32_t orig = m_ld32(m, ptr);
                    if ((orig & 0x2u) != 0u && (orig & 0x5u) == 0x5u) {
                        g->core_mask_va = ptr;
                        g->orig_mask    = orig;
                        g->masked       = 1u;
                        m_st32(m, ptr, orig & ~0x2u);
                    }
                }
                g->push_override = 0x5u;
                t12_set_jq_push_mask_override(0x5u);
            }
        }
    }

    // HARD INVARIANT: Never route WorkerMgr render queues to a quarantined / helper-owned core
    // (even on low-draw frames like Tent exit where draws < g_t22_stage8_isolate_min_draws!).
    uint32_t busy = t22_get_busy_helper_cores();
    if (__builtin_expect(busy != 0u, 0)) {
        if (ptr != 0u) {
            uint32_t cur  = m_ld32(m, ptr);
            uint32_t safe = cur & ~busy;
            if (safe == 0u) {
                safe = 0x1u;
            }
            if (safe != cur) {
                if (g->masked == 0u) {
                    g->core_mask_va = ptr;
                    g->orig_mask    = cur;
                    g->masked       = 1u;
                }
                m_st32(m, ptr, safe);
            }
        }
        uint32_t ovr_base = (g->push_override != 0u) ? g->push_override : ((gx2_busy != 0u) ? 0x5u : 0x7u);
        uint32_t ovr_safe = ovr_base & ~busy;
        if (ovr_safe == 0u) {
            ovr_safe = 0x1u;
        }
        if (ovr_safe != g->push_override) {
            g->push_override = ovr_safe;
            t12_set_jq_push_mask_override(ovr_safe);
        }
    }
}
// Wave Q13: Identify Stage-11 0x02af3540 job queues so they always sit at the TAIL of Core 1 (w0)
// and are absorbed by Core 0 (w1, rank 0!) / Core 2 (w2) instead of Core 1!
static inline bool t22_jq_is_stage11(const uint8_t *m, uint32_t jq) {
    if (jq == 0u) {
        return false;
    }
    uint32_t cap  = m_ld32(m, jq + 0xb0u);
    uint32_t jarr = m_ldp32(m, jq + 0xb8u);
    uint32_t idx  = m_ld32(m, jq + 0xc4u);
    uint32_t tot  = m_ld32(m, jq + 0xc0u);
    if (jarr == 0u || cap == 0u || tot == 0u) {
        return false;
    }
    uint32_t probe = (idx < tot && idx < cap) ? idx : 0u;
    if (probe >= cap) {
        return false;
    }
    uint64_t j = m_ld64(m, jarr + (probe << 3));
    if (j == 0ull || (j >> 32) != 0ull) {
        return false;
    }
    uint32_t jvt = m_ldp32(m, (uint32_t)j);
    if (jvt == 0u) {
        return false;
    }
    return (m_ld64(m, jvt + 0x10u) == 0x02af3540ull);
}

// Wave Q9/Q10: Shared ring priority ranking for Core 2 (w2) and Core 0 (w1):
//   - Core 2 (is_c2 == 1): [0: Large #1 (jq8), 1: Middle #0 (eui::Draw!), 2: cb8 (0x02c6fea0),
//     3: Small (jq10), 4: Stage 11 (0x02af3540)] -> Core 2 owns Large #1 + eui::Draw + cb8!
//   - Core 0 (is_c2 == 0): [0: Stage 11 (0x02af3540!), 1: Small (jq10), 2: cb8 (0x02c6fea0),
//     3: Middle tail, 4: Large #1] -> GX2-idle Core 0 drains Stage 11 + Small + cb8 immediately!
static inline uint32_t t22_stage8_ring_rank(const uint8_t *m, uint32_t jq,
                                            uint32_t renderer, int is_c2) {
    if (jq == renderer + 0x1a8u) {
        return (is_c2 == 1) ? 0u : 4u; // Large #1
    }
    if (jq == renderer + 0x270u) {
        // mode 2 (Real Wii U C0 t=0): Middle (eui::Draw) FIRST [Middle -> Stage 11 -> Small -> cb8]!
        return (is_c2 == 2) ? 0u : ((is_c2 == 1) ? 1u : 3u);
    }
    if (jq == renderer + 0x338u) {
        return (is_c2 == 2) ? 2u : ((is_c2 == 1) ? 3u : 1u); // Small
    }
    uint32_t cap  = m_ld32(m, jq + 0xb0u);
    uint32_t jarr = m_ldp32(m, jq + 0xb8u);
    uint32_t idx  = m_ld32(m, jq + 0xc4u);
    uint32_t tot  = m_ld32(m, jq + 0xc0u);
    if (jarr != 0u && idx < tot && idx < cap) {
        uint64_t j = m_ld64(m, jarr + (idx << 3));
        if (j != 0ull && (j >> 32) == 0ull) {
            uint32_t jvt = m_ldp32(m, (uint32_t)j);
            if (jvt != 0u) {
                uint64_t fn = m_ld64(m, jvt + 0x10u);
                if (fn == 0x02c6fea0ull) {
                    return (is_c2 == 2) ? 3u : 2u; // cb8 (0x02c6fea0)
                }
                if (fn == 0x02af3540ull) {
                    return (is_c2 == 2) ? 1u : ((is_c2 == 1) ? 4u : 0u); // Stage 11
                }
            }
        }
    }
    return (is_c2 == 2) ? 1u : ((is_c2 == 1) ? 4u : 0u);
}

static void t22_wake_dormant_worker(Cpu *c, uint32_t w, uint32_t w_vt, uint64_t wake_vfn) {
    uint8_t *m = c->mem;
    c->x[0] = (uint64_t)(w + 0x158u + 0x20u);
    hle_nn_os_clear_light_event(c);
    m_st32(m, w + 0x108u, 1u);
    __atomic_thread_fence(__ATOMIC_RELEASE);

    if (__builtin_expect(wake_vfn == 0x029a3a00ull, 1)) {
        int is_std_worker = (m_ld64(m, w_vt + 0x88u) == 0x029b7330ull &&
                             m_ld64(m, w_vt + 0x98u) == 0x029b7460ull);
        if (__builtin_expect(is_std_worker, 1)) {
            t10_worker_latch_mark_signaled(w);
            if (__builtin_expect(t10_worker_latch_try_wake(w) != 0u, 1)) {
                return;
            }
        }
        c->x[0] = (uint64_t)(w + 0x30u);
        c->x[1] = 1ull;
        c->x[2] = 1ull;
        hle_sead_mq_push(c);
    } else {
        c->x[0] = (uint64_t)w;
        c->x[1] = 1ull;
        c->x[2] = 1ull;
        t22_call(c, wake_vfn, 0x029b6e0cull);
    }
}

static int t22_worker_wake_ready(const uint8_t *m, uint32_t w, uint32_t expect_core,
                                 uint32_t *out_cap, uint32_t *out_buf,
                                 uint32_t *out_vt, uint64_t *out_wake_vfn) {
    if (w == 0u ||
        expect_core >= T22_HELPER_COUNT ||
        (t22_host_load_acq32(&s_t22_pool.core_active_mask) & (1u << expect_core)) != 0u ||
        !t22_worker_is_dormant(m, w) ||
        m_ld32(m, w + 0x104u) != expect_core) {
        return 0;
    }
    uint32_t w_cap = m_ld32(m, w + 0x120u);
    uint32_t w_buf = m_ldp32(m, w + 0x118u);
    uint32_t w_vt  = m_ldp32(m, w);
    if (w_cap == 0u || w_buf == 0u || w_vt == 0u) {
        return 0;
    }
    uint64_t wake_vfn = m_ld64(m, w_vt + 0x18u);
    if (wake_vfn == 0ull) {
        return 0;
    }
    if (wake_vfn == 0x029a3a00ull) {
        uint32_t wst = m_ld32(m, w + 0xccu);
        if ((uint32_t)(wst - 3u) < 2u || m_ld64(m, w + 0xc0u) == 1ull) {
            return 0;
        }
    }
    *out_cap      = w_cap;
    *out_buf      = w_buf;
    *out_vt       = w_vt;
    *out_wake_vfn = wake_vfn;
    return 1;
}

// Legacy Wave L/Q6 tail-steal priority (used when g_t22_tail_steal_c2_eui_handoff == 0u):
//   0 = heavy render/cb8 JQs (Large/Middle/Small, 0x02c6fea0, 0x02a29050),
//   2 = tiny Stage-11 (0x02af3540), 1 = everything else.
static inline uint32_t t22_jq_tail_priority(const uint8_t *m, uint32_t jq, uint32_t renderer) {
    if (jq == renderer + 0x1a8u || jq == renderer + 0x270u || jq == renderer + 0x338u) {
        return 0u;
    }
    uint32_t cap  = m_ld32(m, jq + 0xb0u);
    uint32_t jarr = m_ldp32(m, jq + 0xb8u);
    uint32_t idx  = m_ld32(m, jq + 0xc4u);
    uint32_t tot  = m_ld32(m, jq + 0xc0u);
    if (jarr != 0u && idx < tot && idx < cap) {
        uint64_t j = m_ld64(m, jarr + (idx << 3));
        if (j != 0ull && (j >> 32) == 0ull) {
            uint32_t jvt = m_ldp32(m, (uint32_t)j);
            if (jvt != 0u) {
                uint64_t fn = m_ld64(m, jvt + 0x10u);
                if (fn == 0x02c6fea0ull || fn == 0x02a29050ull) {
                    return 0u;
                }
                if (fn == 0x02af3540ull) {
                    return 2u;
                }
            }
        }
    }
    return 1u;
}

// Wave Q10 (Cut Q10-1A): Transition from Layer3D helper mode -> tail-steal mode!
//   - When g_t22_tail_steal_c2_eui_handoff != 0 (Wii U default):
//     * Wakes dormant Core 2 (w2) with [Large #1, Middle (eui::Draw!), cb8, Small, Stage 11]
//       and GX2-idle dormant Core 0 (w1) with [Stage 11 (0x02af3540!), Small, cb8, Middle tail, Large #1].
//     * Hands off Large #1 (jq8), Middle (jq9 = eui::Draw!), and Small (jq10) from Core 1 (w0)
//       to Core 2 (w2) ONLY for JQs confirmed pushed onto w2 -> guarantees dl c1 == 1.00/f and
//       eui_draw c1 == 0.00 ms with ZERO lost jobs and ZERO races (Phase A runs before any wake!).
//   - When g_t22_tail_steal_c2_eui_handoff == 0 (host test legacy mode):
//     * Preserves Wave L/Q6 heavy-first w2 ring & Middle->cb8->Large#1->Small->Stage11 w1 ring.
static ACNH_HOT void t22_unlock_c2_tail_steal(Cpu *c, uint32_t wm32, uint32_t w0, uint32_t w1, uint32_t w2,
                                              uint32_t pre_jq8, uint32_t renderer) {
    uint8_t *m = c->mem;
    int q10_handoff = (g_t22_tail_steal_c2_eui_handoff != 0u) ? 1 : 0;
    uint32_t w2_cap = 0u, w2_buf = 0u, w2_vt = 0u;
    uint64_t w2_wake_vfn = 0ull;
    int w2_ready = t22_worker_wake_ready(m, w2, 2u, &w2_cap, &w2_buf, &w2_vt, &w2_wake_vfn);

    uint32_t w1_cap = 0u, w1_buf = 0u, w1_vt = 0u;
    uint64_t w1_wake_vfn = 0ull;
    int w1_ready = (t22_gx2_busy() == 0u)
                 ? t22_worker_wake_ready(m, w1, 1u, &w1_cap, &w1_buf, &w1_vt, &w1_wake_vfn)
                 : 0;

    if (!w2_ready && !w1_ready) {
        return;
    }
    uint32_t num_jqs = m_ld32(m, wm32 + 0x88u);
    uint32_t jq_cap  = m_ld32(m, wm32 + 0x78u);
    uint32_t jq_arr  = m_ldp32(m, wm32 + 0x80u);
    if (num_jqs == 0u || jq_arr == 0u || jq_cap < num_jqs) {
        return;
    }

    uint32_t cand_jqs[16];
    uint32_t cand_prio[16];
    uint32_t n_cand    = 0u;
    uint32_t rem_total = 0u;

    uint32_t c0_jqs[16];
    uint32_t c0_prio[16];
    uint32_t n_c0      = 0u;
    uint32_t rem_c0    = 0u;

    for (uint32_t i = 0u; i < num_jqs; i++) {
        uint64_t jq64 = m_ld64(m, jq_arr + (i << 3));
        if (jq64 == 0ull || (jq64 >> 32) != 0ull) {
            continue;
        }
        uint32_t jq = (uint32_t)jq64;
        uint32_t jq_vt = m_ldp32(m, jq);
        if (jq_vt == 0u || m_ld64(m, jq_vt + 0x08u) != 0x029b6550ull) {
            continue;
        }
        if (m_ld32(m, jq + 0x18u) != 0u || m_ld32(m, jq + 0x60u) == 0u) {
            continue;
        }
        uint32_t total   = m_ld32(m, jq + 0xc0u);
        uint32_t claimed = m_ld32(m, jq + 0xc4u);
        if (claimed >= total) {
            continue;
        }
        uint32_t rem  = total - claimed;
        uint32_t mask = m_ld32(m, jq + 0x20u);

        if (w2_ready && n_cand < 16u && (mask & 0x4u) == 0u && m_ld32(m, jq + 0x6cu) == 0u) {
            int dup = 0;
            for (uint32_t d = 0u; d < n_cand; d++) {
                if (cand_jqs[d] == jq) {
                    dup = 1;
                    break;
                }
            }
            if (!dup) {
                cand_jqs[n_cand]  = jq;
                cand_prio[n_cand] = q10_handoff
                                  ? t22_stage8_ring_rank(m, jq, renderer, 1)
                                  : t22_jq_tail_priority(m, jq, renderer);
                n_cand++;
                rem_total += rem;
            }
        }

        // Phase A updates jq+0x20/+0x64/+0x68/+0x6c BEFORE waking w2 or w1 -> 100% TSan-clean!
        if (w1_ready && n_c0 < 16u &&
            (mask & 0x2u) == 0u && m_ld32(m, jq + 0x68u) == 0u &&
            (w2_ready || ((mask & 0x4u) == 0u && m_ld32(m, jq + 0x6cu) == 0u))) {
            int dup = 0;
            for (uint32_t d = 0u; d < n_c0; d++) {
                if (c0_jqs[d] == jq) {
                    dup = 1;
                    break;
                }
            }
            if (!dup) {
                uint32_t cp;
                if (q10_handoff) {
                    cp = w2_ready
                       ? t22_stage8_ring_rank(m, jq, renderer, 0)
                       : t22_stage8_ring_rank(m, jq, renderer, 1);
                } else {
                    uint32_t bp = t22_jq_tail_priority(m, jq, renderer);
                    if (jq == renderer + 0x270u) {
                        cp = 0u; // Middle FIRST on Core 0
                    } else if (jq == pre_jq8) {
                        cp = w2_ready ? 2u : 0u; // Large #1 after Middle/cb8 (first if w2 not ready)
                    } else if (bp == 0u && jq != renderer + 0x338u) {
                        cp = 1u; // cb8 (0x02c6fea0)
                    } else if (bp == 2u) {
                        cp = 4u; // Stage 11 (0x02af3540)
                    } else {
                        cp = 3u; // Small (jq10) / other
                    }
                }
                c0_jqs[n_c0]  = jq;
                c0_prio[n_c0] = cp;
                n_c0++;
                rem_c0 += rem;
            }
        }
    }

    // Phase A (ZERO wakes yet): Enqueue onto dormant w2 and dormant w1 before waking either!
    uint32_t w2_pushed_jqs[16];
    uint32_t pushed_w2 = 0u;
    if (w2_ready && n_cand > 0u && rem_total > 0u) {
        for (uint32_t a = 1u; a < n_cand; a++) {
            uint32_t kjq = cand_jqs[a];
            uint32_t kpr = cand_prio[a];
            uint32_t b   = a;
            while (b > 0u && cand_prio[b - 1u] > kpr) {
                cand_jqs[b]  = cand_jqs[b - 1u];
                cand_prio[b] = cand_prio[b - 1u];
                b--;
            }
            cand_jqs[b]  = kjq;
            cand_prio[b] = kpr;
        }

        t22_guest_spinlock_acquire(c, w2 + 0x130u);
        for (uint32_t i = 0u; i < n_cand; i++) {
            uint32_t cnt = m_ld32(m, w2 + 0x128u);
            if (cnt >= w2_cap) {
                break;
            }
            uint32_t jq = cand_jqs[i];
            if (m_ld32(m, jq + 0xc4u) >= m_ld32(m, jq + 0xc0u)) {
                continue;
            }
            m_st32(m, jq + 0x20u, m_ld32(m, jq + 0x20u) | 0x4u);
            m_st32(m, jq + 0x6cu, 1u);
            uint32_t head = m_ld32(m, w2 + 0x124u);
            uint32_t idx  = head + cnt;
            if (idx >= w2_cap) {
                idx -= w2_cap;
            }
            m_st64(m, w2_buf + (idx << 3), (uint64_t)jq);
            m_st32(m, w2 + 0x128u, cnt + 1u);
            w2_pushed_jqs[pushed_w2++] = jq;
        }
        t22_guest_spinlock_release(c, w2 + 0x130u);
    }

    uint32_t pushed_w1 = 0u;
    if (w1_ready && n_c0 > 0u && (rem_c0 >= 2u || (rem_c0 >= 1u && (pushed_w2 == 0u || rem_total >= 2u)))) {
        for (uint32_t a = 1u; a < n_c0; a++) {
            uint32_t kjq = c0_jqs[a];
            uint32_t kpr = c0_prio[a];
            uint32_t b   = a;
            while (b > 0u && c0_prio[b - 1u] > kpr) {
                c0_jqs[b]  = c0_jqs[b - 1u];
                c0_prio[b] = c0_prio[b - 1u];
                b--;
            }
            c0_jqs[b]  = kjq;
            c0_prio[b] = kpr;
        }
        t22_guest_spinlock_acquire(c, w1 + 0x130u);
        for (uint32_t i = 0u; i < n_c0; i++) {
            uint32_t cnt = m_ld32(m, w1 + 0x128u);
            if (cnt >= w1_cap) {
                break;
            }
            uint32_t jq = c0_jqs[i];
            if (m_ld32(m, jq + 0xc4u) >= m_ld32(m, jq + 0xc0u)) {
                continue;
            }
            m_st32(m, jq + 0x20u, m_ld32(m, jq + 0x20u) | 0x2u);
            m_st32(m, jq + 0x68u, 1u);
            uint32_t head = m_ld32(m, w1 + 0x124u);
            uint32_t idx  = head + cnt;
            if (idx >= w1_cap) {
                idx -= w1_cap;
            }
            m_st64(m, w1_buf + (idx << 3), (uint64_t)jq);
            m_st32(m, w1 + 0x128u, cnt + 1u);
            pushed_w1++;
        }
        t22_guest_spinlock_release(c, w1 + 0x130u);
    }

    // Demote-Not-Strip Large #1 (jq8), Middle (jq9 = eui::Draw!), and Small (jq10) to the TAIL
    // of Core 1 (w0) strictly AFTER cb8 and Stage-11 (0x02af3540), keeping core_mask |= 0x5u and
    // jq+0x64u intact! Core 2 takes Large #1 & Middle #0 (eui::Draw) while Core 1 steals any
    // unstarted tail layers atomically via FixedSizeJQ::run during heavy UI/Mailbox bursts
    // instead of sleeping dead in WorkerMgr::sync!
    if (q10_handoff && (pushed_w2 != 0u || pushed_w1 != 0u) && w0 != 0u) {
        uint32_t w0_cap = m_ld32(m, w0 + 0x120u);
        uint32_t w0_buf = m_ldp32(m, w0 + 0x118u);
        if (w0_cap != 0u && w0_buf != 0u) {
            t22_guest_spinlock_acquire(c, w0 + 0x130u);
            uint32_t w0_cnt  = m_ld32(m, w0 + 0x128u);
            uint32_t w0_head = m_ld32(m, w0 + 0x124u);
            if (w0_cnt > 0u && w0_cnt <= w0_cap && w0_cnt <= 16u && w0_head < w0_cap) {
                uint64_t kept_hi[16];
                uint64_t kept_s11[16];
                uint64_t kept_tail[16];
                uint32_t n_hi   = 0u;
                uint32_t n_s11  = 0u;
                uint32_t n_tail = 0u;
                bool     reordered = false;
                for (uint32_t i = 0u; i < w0_cnt; i++) {
                    uint32_t idx = w0_head + i;
                    if (idx >= w0_cap) {
                        idx -= w0_cap;
                    }
                    uint64_t q64 = m_ld64(m, w0_buf + (idx << 3));
                    uint32_t q32 = (uint32_t)q64;
                    int demote_tail = 0;
                    if (pushed_w2 != 0u && q64 != 0ull && (q64 >> 32) == 0ull &&
                        (q32 == pre_jq8 || q32 == renderer + 0x270u || q32 == renderer + 0x338u)) {
                        for (uint32_t p2 = 0u; p2 < pushed_w2; p2++) {
                            if (w2_pushed_jqs[p2] == q32) {
                                demote_tail = 1;
                                break;
                            }
                        }
                    }
                    if (demote_tail) {
                        m_st32(m, q32 + 0x20u, m_ld32(m, q32 + 0x20u) | 0x5u);
                        kept_tail[n_tail++] = q64;
                    } else if (q64 != 0ull && (q64 >> 32) == 0ull && t22_jq_is_stage11(m, q32)) {
                        if (n_tail != 0u) {
                            reordered = true;
                        }
                        kept_s11[n_s11++] = q64;
                    } else {
                        if (n_s11 != 0u || n_tail != 0u) {
                            reordered = true;
                        }
                        kept_hi[n_hi++] = q64;
                    }
                }
                if (reordered) {
                    uint32_t out = 0u;
                    for (uint32_t i = 0u; i < n_hi; i++) {
                        m_st64(m, w0_buf + (out++ << 3), kept_hi[i]);
                    }
                    for (uint32_t i = 0u; i < n_s11; i++) {
                        m_st64(m, w0_buf + (out++ << 3), kept_s11[i]);
                    }
                    for (uint32_t i = 0u; i < n_tail; i++) {
                        m_st64(m, w0_buf + (out++ << 3), kept_tail[i]);
                    }
                    m_st32(m, w0 + 0x124u, 0u);
                    m_st32(m, w0 + 0x128u, out);
                }
            }
            t22_guest_spinlock_release(c, w0 + 0x130u);
        }
    }

    // Phase B: Wake Core 2 (Large #1 -> Middle eui::Draw), then Core 0 (Stage 11 0x02af3540 -> Small)!
    uint64_t saved_lr = c->x[30];
    if (pushed_w2 != 0u) {
        t22_wake_dormant_worker(c, w2, w2_vt, w2_wake_vfn);
    }
    if (pushed_w1 != 0u) {
        t22_wake_dormant_worker(c, w1, w1_vt, w1_wake_vfn);
    }
    c->x[30] = saved_lr;
}
// Wave L + Wave Q13: Promote EffectMgr::calcAsync (0x02b520d0, eff_jq = p1 + 0x2a8) to slot `head`
// ONLY on background workers wi >= 1 (Core 2 wi==2 first; skip Core 0 wi==1 while t22_gx2_busy()),
// and DEMOTE eff_jq to `tail` (last slot) on Core 1 (wi == 0) whenever a background worker carries it
// so Core 1 burns parallel 0x02afa720 jobs instead of grabbing 0x02b520d0 68% of frames!
// Falls back to promoting on wi == 0 ONLY when no background worker carries eff_jq (1-core / unit tests).
static inline void t22_stage2_promote_effect_jq(uint8_t *m, uint64_t wmgr, uint32_t eff_jq) {
    if (wmgr == 0ull || eff_jq == 0u) {
        return;
    }
    uint32_t wm32 = (uint32_t)wmgr;
    if (m_ld8(m, wm32 + 0x8cu) != 0u) {
        return;
    }
    uint32_t nw   = m_ld32(m, wm32 + 0x68u);
    uint32_t warr = m_ldp32(m, wm32 + 0x70u);
    if (nw == 0u || nw > 8u || warr == 0u) {
        return;
    }
    // Phase 1: Scan background workers (wi == 2 Core 2 first, then wi == 1 Core 0 if !gx2_busy, then wi >= 3).
    uint32_t bg_order[8];
    uint32_t n_bg = 0u;
    if (nw >= 3u) {
        bg_order[n_bg++] = 2u;
    }
    if (nw >= 2u && t22_gx2_busy() == 0u) {
        bg_order[n_bg++] = 1u;
    }
    for (uint32_t wi = 3u; wi < nw; wi++) {
        bg_order[n_bg++] = wi;
    }
    int promoted_bg = 0;
    for (uint32_t bi = 0u; bi < n_bg; bi++) {
        uint32_t wi = bg_order[bi];
        uint32_t w  = m_ldp32(m, warr + (wi << 3));
        if (w == 0u) {
            continue;
        }
        uint32_t cnt  = m_ld32(m, w + 0x128u);
        uint32_t cap  = m_ld32(m, w + 0x120u);
        uint32_t buf  = m_ldp32(m, w + 0x118u);
        uint32_t head = m_ld32(m, w + 0x124u);
        if (cnt == 0u || cap == 0u || cnt > cap || buf == 0u || head >= cap) {
            continue;
        }
        uint64_t first = m_ld64(m, buf + (head << 3));
        if (first == (uint64_t)eff_jq) {
            promoted_bg = 1;
            continue;
        }
        for (uint32_t k = 1u; k < cnt; k++) {
            uint32_t idx = head + k;
            if (idx >= cap) {
                idx -= cap;
            }
            if (m_ld64(m, buf + (idx << 3)) == (uint64_t)eff_jq) {
                m_st64(m, buf + (idx << 3), first);
                m_st64(m, buf + (head << 3), (uint64_t)eff_jq);
                promoted_bg = 1;
                break;
            }
        }
    }
    // Phase 2: On Core 1 (wi == 0), DEMOTE eff_jq to tail if a background worker carries it;
    // otherwise promote to head (single-core fallback / unit test compatibility).
    uint32_t w0 = m_ldp32(m, warr);
    if (w0 == 0u) {
        return;
    }
    uint32_t cnt  = m_ld32(m, w0 + 0x128u);
    uint32_t cap  = m_ld32(m, w0 + 0x120u);
    uint32_t buf  = m_ldp32(m, w0 + 0x118u);
    uint32_t head = m_ld32(m, w0 + 0x124u);
    if (cnt < 2u || cap == 0u || cnt > cap || buf == 0u || head >= cap) {
        return;
    }
    if (promoted_bg != 0) {
        for (uint32_t k = 0u; k + 1u < cnt; k++) {
            uint32_t idx = head + k;
            if (idx >= cap) {
                idx -= cap;
            }
            if (m_ld64(m, buf + (idx << 3)) == (uint64_t)eff_jq) {
                for (uint32_t s = k; s + 1u < cnt; s++) {
                    uint32_t dst_i = head + s;
                    if (dst_i >= cap) dst_i -= cap;
                    uint32_t src_i = dst_i + 1u;
                    if (src_i >= cap) src_i -= cap;
                    m_st64(m, buf + (dst_i << 3), m_ld64(m, buf + (src_i << 3)));
                }
                uint32_t tail_i = head + (cnt - 1u);
                if (tail_i >= cap) tail_i -= cap;
                m_st64(m, buf + (tail_i << 3), (uint64_t)eff_jq);
                break;
            }
        }
    } else {
        uint64_t first = m_ld64(m, buf + (head << 3));
        if (first == (uint64_t)eff_jq) {
            return;
        }
        for (uint32_t k = 1u; k < cnt; k++) {
            uint32_t idx = head + k;
            if (idx >= cap) {
                idx -= cap;
            }
            if (m_ld64(m, buf + (idx << 3)) == (uint64_t)eff_jq) {
                m_st64(m, buf + (idx << 3), first);
                m_st64(m, buf + (head << 3), (uint64_t)eff_jq);
                break;
            }
        }
    }
}

// Wave L: Order parallel 0x02a29050 render jobs in Middle (jq9) heavy-drawLayer-first (descending
// previous DL size at layer+0xc0, with non-drawLayer [j+0x18]!=0 jobs last) BEFORE WorkerMgr::run
// so Core 0 claims heavy Middle drawLayers at t=0 rather than leaving one at the tail straggler!
static inline void t22_order_render_jq_heavy_first(uint8_t *m, uint32_t jq, uint32_t nj) {
    if (nj < 2u || nj > 32u) {
        return;
    }
    if (m_ld32(m, jq + 0x18u) != 0u ||
        m_ld32(m, jq + 0xc0u) != nj ||
        m_ld32(m, jq + 0xc4u) != 0u ||
        m_ld32(m, jq + 0xb0u) < nj) {
        return;
    }
    uint32_t jarr = m_ldp32(m, jq + 0xb8u);
    if (jarr == 0u) {
        return;
    }
    uint64_t jobs[32];
    uint32_t weights[32];
    int      any_heavy = 0;
    for (uint32_t i = 0u; i < nj; i++) {
        uint64_t jk = m_ld64(m, jarr + (i << 3));
        if (jk == 0ull || (jk >> 32) != 0ull) {
            return;
        }
        uint32_t j32 = (uint32_t)jk;
        uint32_t jvt = m_ldp32(m, j32);
        if (jvt == 0u || m_ld64(m, jvt + 0x10u) != 0x02a29050ull) {
            return;
        }
        jobs[i] = jk;
        if (m_ld32(m, j32 + 0x18u) == 0u) {
            uint32_t layer = m_ldp32(m, j32 + 0x20u);
            uint32_t sz    = (layer != 0u) ? m_ld32(m, layer + 0xc0u) : 0u;
            weights[i] = (sz < 0xffffffffu) ? (sz + 1u) : 0xffffffffu;
            any_heavy = 1;
        } else {
            weights[i] = 0u;
        }
    }
    if (!any_heavy) {
        return;
    }
    // Stable insertion sort by descending weight
    for (uint32_t a = 1u; a < nj; a++) {
        uint64_t kj = jobs[a];
        uint32_t kw = weights[a];
        uint32_t b  = a;
        while (b > 0u && weights[b - 1u] < kw) {
            jobs[b]    = jobs[b - 1u];
            weights[b] = weights[b - 1u];
            b--;
        }
        jobs[b]    = kj;
        weights[b] = kw;
    }
    for (uint32_t i = 0u; i < nj; i++) {
        m_st64(m, jarr + (i << 3), jobs[i]);
    }
}

// Wave Q9 (Cut Q9-1B): Pre-WorkerMgr::run ring ordering for Core 2 (w2) and Core 0 (w1) while
// both workers are 100% asleep (ZERO races, NEVER touches w0 / Core 1!); uses shared t22_stage8_ring_rank.
static inline void t22_stage8_order_worker_ring(uint8_t *m, uint32_t w,
                                                uint32_t renderer, int is_c2) {
    if (w == 0u) {
        return;
    }
    uint32_t cnt  = m_ld32(m, w + 0x128u);
    uint32_t cap  = m_ld32(m, w + 0x120u);
    uint32_t buf  = m_ldp32(m, w + 0x118u);
    uint32_t head = m_ld32(m, w + 0x124u);
    if (cnt < 2u || cnt > 16u || cap == 0u || cnt > cap || buf == 0u || head >= cap) {
        return;
    }
    uint64_t jqs[16];
    uint32_t ranks[16];
    for (uint32_t k = 0u; k < cnt; k++) {
        uint32_t idx = head + k;
        if (idx >= cap) idx -= cap;
        uint64_t q = m_ld64(m, buf + (idx << 3));
        jqs[k]   = q;
        ranks[k] = (q != 0ull && (q >> 32) == 0ull)
                 ? t22_stage8_ring_rank(m, (uint32_t)q, renderer, is_c2) : 5u;
    }
    for (uint32_t a = 1u; a < cnt; a++) {
        uint64_t kq = jqs[a];
        uint32_t kr = ranks[a];
        uint32_t b  = a;
        while (b > 0u && ranks[b - 1u] > kr) {
            jqs[b]   = jqs[b - 1u];
            ranks[b] = ranks[b - 1u];
            b--;
        }
        jqs[b]   = kq;
        ranks[b] = kr;
    }
    for (uint32_t k = 0u; k < cnt; k++) {
        uint32_t idx = head + k;
        if (idx >= cap) idx -= cap;
        m_st64(m, buf + (idx << 3), jqs[k]);
    }
}

// Wave Q13: Stable-partition asleep Core 1 (w0) ring so Stage-11 (0x02af3540) JQs always sit at
// the TAIL of w0 (absorbed by Core 0 / Core 2 instead of Core 1), preserving FIFO order of all else.
static inline void t22_demote_stage11_to_tail(uint8_t *m, uint32_t w) {
    if (w == 0u) {
        return;
    }
    uint32_t cnt  = m_ld32(m, w + 0x128u);
    uint32_t cap  = m_ld32(m, w + 0x120u);
    uint32_t buf  = m_ldp32(m, w + 0x118u);
    uint32_t head = m_ld32(m, w + 0x124u);
    if (cnt < 2u || cnt > 16u || cap == 0u || cnt > cap || buf == 0u || head >= cap) {
        return;
    }
    uint64_t non_s11[16];
    uint64_t s11[16];
    uint32_t n_non = 0u;
    uint32_t n_s11 = 0u;
    bool reordered = false;
    for (uint32_t k = 0u; k < cnt; k++) {
        uint32_t idx = head + k;
        if (idx >= cap) idx -= cap;
        uint64_t q = m_ld64(m, buf + (idx << 3));
        if (q != 0ull && (q >> 32) == 0ull && t22_jq_is_stage11(m, (uint32_t)q)) {
            s11[n_s11++] = q;
        } else {
            if (n_s11 != 0u) reordered = true;
            non_s11[n_non++] = q;
        }
    }
    if (!reordered) {
        return;
    }
    for (uint32_t k = 0u; k < n_non; k++) {
        uint32_t idx = head + k;
        if (idx >= cap) idx -= cap;
        m_st64(m, buf + (idx << 3), non_s11[k]);
    }
    for (uint32_t k = 0u; k < n_s11; k++) {
        uint32_t idx = head + n_non + k;
        if (idx >= cap) idx -= cap;
        m_st64(m, buf + (idx << 3), s11[k]);
    }
}
#endif

// ============================================================================
// 3. 0x02b4ced0: gsys::ModelScene::calc
//    - Widens renderer+0x1a8 (Large), +0x270 (Middle), +0x338 (Small) to 3-core 0x7
//      in SMP mode, eliminating Core-1-only Bottleneck A!
// ============================================================================

ACNH_HOT void hle_game_02b4ced0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
#ifndef GAME_HOT_HLE_STANDALONE
    ACNH_C1_BEGIN();
    uint32_t _mdl_rdr0 = g_acnh_c1_tel.tb[ACNH_C1_RDR];
    uint32_t _mdl_ui0  = g_acnh_c1_tel.tb[ACNH_C1_UI];
    (void)t22_reap_quarantined_helpers(&s_t22_pool);
#endif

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
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q9 Cross-Engineer Contract (Eng 5): Join any pending async MainScene Core-2 work
    // strictly BEFORE Stage 0 (0x02b4e5c0)!
    t28_mainscene_c2_join_if_pending();
#endif
    t22_prof_begin(c, prof_slot, ss_vtbl, 0x0398fe99ull, sp_str_va, 0x02b4cf54ull);
    uint64_t w0 = ((m_ld32(m, self + 0x468u) & 0x200u) != 0u) ? wmgr : 0ull;
    m_st64(m, self + 0x4b0u, w0);
    {
        int stage0_cb_ran = 0;
        int stage0_direct = 0;
#ifndef GAME_HOT_HLE_STANDALONE
        // Wave L: Stage-0 Direct Execution — when WorkerMgr starts idle and self+0x5b0 is the
        // stock 0x02b4f1a0 SystemTask::calc job, run scene_cb(0) first; if scene_cb(0) pushed 0
        // jobs (mNumJobQueues == 0), invoke hle_game_02b4e5c0 directly on Core 1 so Stage 0 skips
        // pushing self+0x4e0 and t22_wmgr_run_sync takes its zero-wake empty-stage fast path!
        if (g_t22_render_smp_enable != 0u && w0 != 0ull && w0 == wmgr) {
            uint32_t wm32   = (uint32_t)w0;
            uint32_t jq_s0  = self + 0x4e0u;
            uint64_t job_s0 = m_ld64(m, self + 0x5b0u);
            uint32_t s0_got = m_ldp32(m, 0x042e8290u);
            if (m_ld8(m, wm32 + 0x8cu) == 0u &&
                m_ld32(m, wm32 + 0x88u) == 0u &&
                m_ld32(m, jq_s0 + 0xb0u) >= 1u &&
                s0_got != 0u &&
                job_s0 != 0ull && (job_s0 >> 32) == 0ull) {
                uint32_t jvt_s0 = m_ldp32(m, (uint32_t)job_s0);
                if (jvt_s0 != 0u && m_ld64(m, jvt_s0 + 0x10u) == 0x02b4f1a0ull) {
                    t22_scene_cb(c, self, 0u, 0x02b4d010ull);
                    stage0_cb_ran = 1;
                    if (m_ld32(m, wm32 + 0x88u) == 0u) {
                        if (m_ld32(m, (uint32_t)job_s0 + 0x18u) == 0u) {
                            c->x[0] = m_ld64(m, s0_got);
                            t22_call_hle(c, hle_game_02b4e5c0, 0x02b4e5c0ull, 0x02b4d020ull);
                        }
                        stage0_direct = 1;
                    }
                }
            }
        }
#endif
        if (!stage0_direct) {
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
                uint64_t w_cur = stage0_cb_ran ? w0 : m_ld64(m, self + 0x4b0u);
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
                        c->x[3] = 1ull; // 1u << 0
                        c->x[4] = 0ull;
                        c->x[5] = 0ull;
                        t22_push_job_queue(c, 0x02b4cfe4ull);
                    }
                }
            } else {
                c->x[0] = (uint64_t)self;
                t22_call_hle(c, hle_game_02b4e5c0, 0x02b4e5c0ull, 0x02b4d020ull);
            }
            if (!stage0_cb_ran) {
                t22_scene_cb(c, self, 0u, 0x02b4d010ull);
            }
        }
    }
    t22_wmgr_run_sync(c, wmgr, 0u, 0x02b4d034ull, 0x02b4d03cull);
    t22_prof_end(c, prof_slot, 0x02b4d044ull);

    // Stage 1
    // Wave N: Pre-evaluate DepthShadow skip ONCE after ActorMgr::calc & Stage 0 finish camera/WorldCurve
    // updates and BEFORE Stage 1/2 0x02afa720 ModelUnit::calc runs Pass A shadow-cascade culling!
#ifndef GAME_HOT_HLE_STANDALONE
    acnh_perf_shadow_stage1_preeval(m);
#endif
    // Wave W5.9 (Scoped Tent Light Fix 2A): Drain STRICTLY DynamicLightMgr::postCalc
    // (0x0173d820, < 80 us) before Stage 1 (0x02ad0c80 -> 0x02af9640) clears [model + 0x281] &= ~2,
    // leaving heavy non-light jobs untouched on AppJobMgr workers (saves 4.5-6 ms Core 1!).
    t14_drain_light_app_jobs(c);
    t22_prof_begin(c, prof_slot, ss_vtbl, 0x0398b8dcull, sp_str_va, 0x02b4d064ull);
    uint32_t mdl_slot = m_ldp32(m, 0x042e8aa0u);
    {
        uint64_t mdl = m_ld64(m, mdl_slot);
#ifndef GAME_HOT_HLE_STANDALONE
        T22Gx2MaskGuard g1 = { 0u, 0u, 0u, 0u };
        if (mdl != 0ull || t22_scene_cb_active(m, self)) {
            t22_gx2_replaying_mask_global_begin(m, m_ld64(m, self + 0x4b0u), &g1);
        }
#endif
        t22_scene_cb(c, self, 1u, 0x02b4d090ull);
        if (mdl != 0ull) {
            c->x[0] = mdl;
            c->x[1] = m_ld64(m, self + 0x4b0u);
            t22_call_hle(c, hle_game_02ad0c80, 0x02ad0c80ull, 0x02b4d0a8ull);
        }
#ifndef GAME_HOT_HLE_STANDALONE
        t22_gx2_mask_global_end(m, &g1);
#endif
    }
    t22_wmgr_run_sync(c, wmgr, 1u, 0x02b4d0b4ull, 0x02b4d0bcull);
    t22_prof_end(c, prof_slot, 0x02b4d0c4ull);

    // Stage 2
    t22_prof_begin(c, prof_slot, ss_vtbl, 0x03927e74ull, sp_str_va, 0x02b4d0e4ull);
    {
        uint32_t s1  = m_ldp32(m, 0x042e7db8u);
        uint64_t p1  = m_ld64(m, s1);
        uint32_t s2  = m_ldp32(m, 0x0431a7b0u);
        uint64_t p2  = m_ld64(m, s2);
        uint64_t mdl = m_ld64(m, mdl_slot);
#ifndef GAME_HOT_HLE_STANDALONE
        T22Gx2MaskGuard g2 = { 0u, 0u, 0u, 0u };
        if (p1 != 0ull || mdl != 0ull || t22_scene_cb_active(m, self)) {
            t22_gx2_replaying_mask_global_begin(m, m_ld64(m, self + 0x4b0u), &g2);
        }
#endif
        t22_scene_cb(c, self, 2u, 0x02b4d110ull);
        if (p1 != 0ull) {
            c->x[0] = p1;
            c->x[1] = m_ld64(m, self + 0x4b0u);
            t22_call_hle(c, hle_game_02b52030, 0x02b52030ull, 0x02b4d128ull);
        }
        p2 = m_ld64(m, s2);
        if (p2 != 0ull) {
            c->x[0] = p2;
            c->x[1] = m_ld64(m, self + 0x4b0u);
            t22_call_hle(c, hle_game_02ac4220, 0x02ac4220ull, 0x02b4d140ull);
        }
        mdl = m_ld64(m, mdl_slot);
        if (mdl != 0ull) {
            c->x[0] = mdl;
            c->x[1] = m_ld64(m, self + 0x4b0u);
            t22_call_hle(c, hle_game_02ad0cd0, 0x02ad0cd0ull, 0x02b4d150ull);
        }
#ifndef GAME_HOT_HLE_STANDALONE
        t22_gx2_mask_global_end(m, &g2);
        if (g_t22_render_smp_enable != 0u && p1 != 0ull) {
            t22_stage2_promote_effect_jq(m, wmgr, (uint32_t)p1 + 0x2a8u);
        }
#endif
    }
    t22_wmgr_run_sync(c, wmgr, 2u, 0x02b4d15cull, 0x02b4d164ull);
    t22_prof_end(c, prof_slot, 0x02b4d16cull);

    // Stage 3
    t22_prof_begin(c, prof_slot, ss_vtbl, 0x03931984ull, sp_str_va, 0x02b4d18cull);
    {
        uint64_t w3 = ((m_ld32(m, self + 0x468u) & 0x400u) != 0u) ? wmgr : 0ull;
        m_st64(m, self + 0x4b0u, w3);
        uint64_t mdl = m_ld64(m, mdl_slot);
#ifndef GAME_HOT_HLE_STANDALONE
        T22Gx2MaskGuard g3 = { 0u, 0u, 0u, 0u };
        if (mdl != 0ull || t22_scene_cb_active(m, self)) {
            t22_gx2_replaying_mask_global_begin(m, w3, &g3);
        }
#endif
        t22_scene_cb(c, self, 3u, 0x02b4d1c4ull);
        mdl = m_ld64(m, mdl_slot);
        if (mdl != 0ull) {
            c->x[0] = mdl;
            c->x[1] = m_ld64(m, self + 0x4b0u);
            t22_call_hle(c, hle_game_02ad0d50, 0x02ad0d50ull, 0x02b4d1d4ull);
        }
#ifndef GAME_HOT_HLE_STANDALONE
        t22_gx2_mask_global_end(m, &g3);
#endif
    }
    t22_wmgr_run_sync(c, wmgr, 3u, 0x02b4d1e0ull, 0x02b4d1e8ull);
    t22_prof_end(c, prof_slot, 0x02b4d1f0ull);

    if ((m_ld8(m, self + 0x46cu) & 4u) == 0u) {
        c->sp = saved_sp;
#ifndef GAME_HOT_HLE_STANDALONE
        ACNH_C1_END(ACNH_C1_MDL);
#endif
        return;
    }

    // Stage 6
    t22_prof_begin(c, prof_slot, ss_vtbl, 0x0397e09cull, sp_str_va, 0x02b4d218ull);
    {
        uint64_t w6 = ((m_ld32(m, self + 0x468u) & 0x2000u) != 0u) ? wmgr : 0ull;
        m_st64(m, self + 0x4b0u, w6);
        uint64_t mdl = m_ld64(m, mdl_slot);
#ifndef GAME_HOT_HLE_STANDALONE
        T22Gx2MaskGuard g6 = { 0u, 0u, 0u, 0u };
        if (mdl != 0ull || t22_scene_cb_active(m, self)) {
            t22_gx2_replaying_mask_global_begin(m, w6, &g6);
        }
#endif
        if (mdl != 0ull) {
            c->x[0] = mdl;
            c->x[1] = w6;
            t22_call_hle(c, hle_game_02ad0db0, 0x02ad0db0ull, 0x02b4d234ull);
        }
        t22_scene_cb(c, self, 6u, 0x02b4d260ull);
#ifndef GAME_HOT_HLE_STANDALONE
        t22_gx2_mask_global_end(m, &g6);
#endif
    }
    t22_wmgr_run_sync(c, wmgr, 6u, 0x02b4d26cull, 0x02b4d274ull);
    t22_prof_end(c, prof_slot, 0x02b4d27cull);

    // Stage 7
    t22_prof_begin(c, prof_slot, ss_vtbl, 0x039d3418ull, sp_str_va, 0x02b4d29cull);
    {
        uint64_t w7 = ((m_ld32(m, self + 0x468u) & 0x4000u) != 0u) ? wmgr : 0ull;
        m_st64(m, self + 0x4b0u, w7);
        uint64_t mdl = m_ld64(m, mdl_slot);
#ifndef GAME_HOT_HLE_STANDALONE
        T22Gx2MaskGuard g7 = { 0u, 0u, 0u, 0u };
        if (mdl != 0ull || t22_scene_cb_active(m, self)) {
            t22_gx2_replaying_mask_global_begin(m, w7, &g7);
        }
#endif
        if (mdl != 0ull) {
            c->x[0] = mdl;
            c->x[1] = w7;
            t22_call_hle(c, hle_game_02ad0e10, 0x02ad0e10ull, 0x02b4d2b8ull);
        }
        t22_scene_cb(c, self, 7u, 0x02b4d2e4ull);
#ifndef GAME_HOT_HLE_STANDALONE
        t22_gx2_mask_global_end(m, &g7);
#endif
    }
    t22_wmgr_run_sync(c, wmgr, 7u, 0x02b4d2f0ull, 0x02b4d2f8ull);
    t22_prof_end(c, prof_slot, 0x02b4d300ull);

    // Stage 8/9/10/11: agl::lyr::Renderer::calc + 3-Core Parallel Draw Wave
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q9 Cross-Engineer Contract (Eng 3): Join any pending async Core-2+0 eui::Calc
    // strictly BEFORE Stage 8 Renderer::calc / eui::Draw! Bill join stalls to ACNH_C1_UI
    // (and subtract _mdl_ui at exit) so EUI join waits are never mis-billed to mdl!
    {
        uint32_t _eui_join_t0 = ACNH_C1_TB32();
        t12_eui_calc_join_if_pending();
        uint32_t _eui_join_dt = (uint32_t)(ACNH_C1_TB32() - _eui_join_t0);
        if (__builtin_expect(_eui_join_dt > 0u && _eui_join_dt < ACNH_C1_TB_MAX_DT, 1)) {
            g_acnh_c1_tel.tb[ACNH_C1_UI] += _eui_join_dt;
        }
    }
#endif
    t22_prof_begin(c, prof_slot, ss_vtbl, 0x039c939full, sp_str_va, 0x02b4d320ull);
    {
        uint64_t w8 = ((m_ld32(m, self + 0x468u) & 0x8000u) != 0u) ? wmgr : 0ull;
        m_st64(m, self + 0x4b0u, w8);
        uint32_t par = (w8 != 0ull) ? 1u : 0u;
        t22_prof_begin(c, prof_slot, ss_vtbl, 0x0393198eull, sp_str_va, 0x02b4d354ull);
        c->x[0] = (uint64_t)renderer;
        c->x[1] = (uint64_t)par;
        c->x[2] = 1ull;
        t22_call_hle(c, hle_game_02a2ac80, 0x02a2ac80ull, 0x02b4d368ull);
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

    // Stage 8/9/10: Wave O (Cut O4) Queue Reorder (runtime build):
    // Push Large (jq8) FIRST and Middle (jq9, heavy-first 0x02a29050) SECOND onto Core 0
    // (wm_workers[1]) BEFORE scene_cb(8) (0x02c6fea0) and Stage-11 (0x02af3540), so Core 0
    // burns heavy Middle render jobs immediately while Large #0 runs on Core 1+2, AND Core 2
    // can steal scene_cb(8) / Stage-11 tail jobs via t22_unlock_c2_tail_steal once Large #0 finishes!
    uint32_t stage8_nj = 0u;
#ifndef GAME_HOT_HLE_STANDALONE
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
            s_t22_pool.last_lms_jobs[0] = nj8;
            if (nj8 != 0u) {
                stage8_nj = nj8;
                uint32_t svt = m_ldp32(m, sp_str_va);
                c->x[0] = (uint64_t)sp_str_va;
                t22_call(c, m_ld64(m, svt + 0x18u), 0x02b4d410ull);

                c->x[0] = w_cur;
                c->x[1] = m_ld64(m, sp_str_va + 0x08u);
                c->x[2] = (uint64_t)jq;
                c->x[3] = (uint64_t)t22_render_large_queue_core_mask(m, w_cur, all_cores, cur_mask, jq, nj8);
                c->x[4] = 0ull;
                c->x[5] = 0ull;
                t22_push_job_queue(c, 0x02b4d42cull);
            }
        }
    }

    // Stage 9 -> renderer+0x270: RenderDisplay::draw(Middle, heavy-first) pushed BEFORE scene_cb(8)!
    {
        uint32_t mc2 = m_ld32(m, self + 0x450u);
        if (mc2 != 0xffffffffu) {
            cur_mask = 1u << (mc2 & 31u);
        }
    }
    if (((m_ld32(m, self + 0x468u) >> 22) & 1u) != 0u) {
        uint64_t w_cur = m_ld64(m, self + 0x4b0u);
        if (w_cur != 0ull) {
            uint32_t jq    = renderer + 0x270u;
            uint32_t jq_vt = m_ldp32(m, jq);
            c->x[0] = (uint64_t)jq;
            t22_call(c, m_ld64(m, jq_vt + 0x10u), 0x02b4d498ull);
            uint32_t nj9 = (uint32_t)c->x[0];
            s_t22_pool.last_lms_jobs[1] = nj9;
            if (nj9 != 0u) {
                if (g_t22_render_smp_enable != 0u) {
                    t22_order_render_jq_heavy_first(m, jq, nj9);
                }
                c->x[0] = w_cur;
                c->x[1] = 0x0393d091ull;
                c->x[2] = (uint64_t)jq;
                c->x[3] = (uint64_t)t22_render_middle_queue_core_mask(m, w_cur, all_cores, cur_mask, stage8_nj, 0);
                c->x[4] = 0ull;
                c->x[5] = 0ull;
                t22_push_job_queue(c, 0x02b4d4bcull);
            }
        }
    }

    // Scene callbacks 8, 9, 10 (each wrapped in Stage-11 mask guard so 0x02c6fea0 routes after
    // Middle jq9 on Core 0/1 without polluting Core 2 at t=0, and becomes stealable by Core 2!)
    {
        uint32_t nj8_eff = stage8_nj ? stage8_nj : m_ld32(m, renderer + 0x1a8u + 0xc0u);
        T22Gx2MaskGuard g8 = { 0u, 0u, 0u, 0u };
        if (t22_scene_cb_active(m, self)) {
            t22_stage11_mask_global_begin(m, m_ld64(m, self + 0x4b0u), nj8_eff, &g8);
        }
        t22_scene_cb(c, self, 8u, 0x02b4d3c4ull);
        t22_gx2_mask_global_end(m, &g8);
    }
    {
        T22Gx2MaskGuard g9 = { 0u, 0u, 0u, 0u };
        if (t22_scene_cb_active(m, self)) {
            t22_stage11_mask_global_begin(m, m_ld64(m, self + 0x4b0u), stage8_nj, &g9);
        }
        t22_scene_cb(c, self, 9u, 0x02b4d474ull);
        t22_gx2_mask_global_end(m, &g9);
    }
    {
        T22Gx2MaskGuard g10 = { 0u, 0u, 0u, 0u };
        if (t22_scene_cb_active(m, self)) {
            t22_stage11_mask_global_begin(m, m_ld64(m, self + 0x4b0u), stage8_nj, &g10);
        }
        t22_scene_cb(c, self, 10u, 0x02b4d4e8ull);
        t22_gx2_mask_global_end(m, &g10);
    }

    // Stage 10 -> renderer+0x338: RenderDisplay::draw(Small)
    if (((m_ld32(m, self + 0x468u) >> 22) & 1u) != 0u) {
        uint64_t w_cur = m_ld64(m, self + 0x4b0u);
        if (w_cur != 0ull) {
            uint32_t jq    = renderer + 0x338u;
            uint32_t jq_vt = m_ldp32(m, jq);
            c->x[0] = (uint64_t)jq;
            t22_call(c, m_ld64(m, jq_vt + 0x10u), 0x02b4d50cull);
            uint32_t nj10 = (uint32_t)c->x[0];
            s_t22_pool.last_lms_jobs[2] = nj10;
            if (nj10 != 0u) {
                c->x[0] = w_cur;
                c->x[1] = 0x039d3660ull;
                c->x[2] = (uint64_t)jq;
                c->x[3] = (uint64_t)t22_render_middle_queue_core_mask(m, w_cur, all_cores, cur_mask, stage8_nj, 1);
                c->x[4] = 0ull;
                c->x[5] = 0ull;
                t22_push_job_queue(c, 0x02b4d530ull);
            }
        }
    }
#else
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
            if (nj8 != 0u) {
                stage8_nj = nj8;
                uint32_t svt = m_ldp32(m, sp_str_va);
                c->x[0] = (uint64_t)sp_str_va;
                t22_call(c, m_ld64(m, svt + 0x18u), 0x02b4d410ull);

                c->x[0] = w_cur;
                c->x[1] = m_ld64(m, sp_str_va + 0x08u);
                c->x[2] = (uint64_t)jq;
                c->x[3] = (uint64_t)t22_render_large_queue_core_mask(m, w_cur, all_cores, cur_mask, jq, nj8);
                c->x[4] = 0ull;
                c->x[5] = 0ull;
                t22_push_job_queue(c, 0x02b4d42cull);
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
            if (nj9 != 0u) {
                c->x[0] = w_cur;
                c->x[1] = 0x0393d091ull;
                c->x[2] = (uint64_t)jq;
                c->x[3] = (uint64_t)t22_render_middle_queue_core_mask(m, w_cur, all_cores, cur_mask, stage8_nj, 0);
                c->x[4] = 0ull;
                c->x[5] = 0ull;
                t22_push_job_queue(c, 0x02b4d4bcull);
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
            if (nj10 != 0u) {
                c->x[0] = w_cur;
                c->x[1] = 0x039d3660ull;
                c->x[2] = (uint64_t)jq;
                c->x[3] = (uint64_t)t22_render_middle_queue_core_mask(m, w_cur, all_cores, cur_mask, stage8_nj, 1);
                c->x[4] = 0ull;
                c->x[5] = 0ull;
                t22_push_job_queue(c, 0x02b4d530ull);
            }
        }
    }
#endif

    // Stage 11 + execute wave + sort DisplayLists (f_2a2b0c0)
    // Wave I (R1): Mask [0x04319908] during Stage 11 push (0x02ad0e70 -> 0x02aef960 x2):
    //   - g_gx2_replaying != 0 -> mask ~0x2u (0x5u: Core 1 + Core 2, protecting Core 0 GX2)
    //   - !g_gx2_replaying && stage8_nj >= 2u (dense 3D) -> mask ~0x4u (0x3u: Core 1 + Core 0,
    //     so Core 2 finishes Large #1 and goes immediately dormant to late-join Large #0!)
    //   - ALWAYS restored by t22_gx2_mask_global_end() right after Stage 11 push BEFORE WorkerMgr::run!
    {
        uint64_t w11 = ((m_ld32(m, self + 0x468u) & 0x10000u) != 0u) ? wmgr : 0ull;
        m_st64(m, self + 0x4b0u, w11);
        uint64_t mdl = m_ld64(m, mdl_slot);
#ifndef GAME_HOT_HLE_STANDALONE
        T22Gx2MaskGuard g11 = { 0u, 0u, 0u, 0u };
        if (mdl != 0ull || t22_scene_cb_active(m, self)) {
            t22_stage11_mask_global_begin(m, w11, stage8_nj, &g11);
        }
#endif
        t22_scene_cb(c, self, 11u, 0x02b4d568ull);
        mdl = m_ld64(m, mdl_slot);
        if (mdl != 0ull) {
            c->x[0] = mdl;
            c->x[1] = m_ld64(m, self + 0x4b0u);
            t22_call_hle(c, hle_game_02ad0e70, 0x02ad0e70ull, 0x02b4d578ull);
        }
#ifndef GAME_HOT_HLE_STANDALONE
        t22_gx2_mask_global_end(m, &g11);
#endif
    }
    // Stage 11 draw wave: snapshot WorkerMgr workers, run WorkerMgr::run FIRST (which clears
    // worker[1..2]+0x158 and sets mState=1 for active workers), then enable in_draw_wave for
    // WorkerMgr::sync so per-RenderStep fan-out only borrows 100%-dormant worker arenas!
#ifndef GAME_HOT_HLE_STANDALONE
    if (wmgr != 0ull) {
        uint32_t wm32 = (uint32_t)wmgr;
        int track_wave = (m_ld8(m, wm32 + 0x8cu) == 0u && m_ld32(m, wm32 + 0x68u) >= 3u);
        t22_host_store_rlx32(&s_t22_pool.r2_frame_extra_dls, 0u);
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
#if ACNH_DIAG_PROFILERS
        t22_jq_prof_wave_begin(8u);
#endif
        // Wave H + Wave Q4 (J1): Stage 8/11 ordering — when draws >= g_t22_stage8_isolate_min_draws
        // (48 draws on Wii U) and nj8 >= 2 Large jobs, pre-claim Large #0 (jarr[0]) deterministically
        // for Core 1 (2 MiB L2) BEFORE WorkerMgr::run wakes workers!
        uint64_t pre_job0 = 0ull;
        uint64_t pre_jfn0 = 0ull;
        uint32_t pre_jq8  = 0u;
        if (track_wave && m_ld8(m, wm32 + 0x8du) == 0u &&
            g_t22_render_smp_enable != 0u &&
            g_nvn_last_frame_draws >= g_t22_stage8_isolate_min_draws &&
            stage8_nj >= 2u) {
            uint32_t jq8    = renderer + 0x1a8u;
            uint32_t jq8_vt = m_ldp32(m, jq8);
            if (jq8_vt != 0u &&
                m_ld64(m, jq8_vt + 0x08u) == 0x029b6550ull &&
                m_ld32(m, jq8 + 0x18u) == 0u &&
                m_ld32(m, jq8 + 0x64u) != 0u &&
                m_ld32(m, jq8 + 0x70u) == 0u &&
                m_ld32(m, jq8 + 0xc0u) == stage8_nj &&
                m_ld32(m, jq8 + 0xc4u) == 0u &&
                m_ld32(m, jq8 + 0xb0u) >= stage8_nj) {
                uint32_t jarr8 = m_ldp32(m, jq8 + 0xb8u);
                if (jarr8 != 0u) {
                    uint64_t j0 = m_ld64(m, jarr8);
                    if (j0 != 0ull && (j0 >> 32) == 0ull) {
                        uint32_t jvt0 = m_ldp32(m, (uint32_t)j0);
                        if (jvt0 != 0u) {
                            uint64_t fn0 = m_ld64(m, jvt0 + 0x10u);
                            if (fn0 != 0ull && fn0 != T22_EMPTY_VIRTUAL_PC) {
                                pre_job0 = j0;
                                pre_jfn0 = fn0;
                                pre_jq8  = jq8;
                                m_st32(m, jq8 + 0xc4u, 1u);
                                __atomic_thread_fence(__ATOMIC_RELEASE);
                            }
                        }
                    }
                }
            }
        }
        if (pre_job0 != 0ull) {
            t22_host_fetch_add_rlx32(&s_t22_pool.main_l3d_active, 1u);
            s_t22_pool.tail_wmgr     = wm32;
            s_t22_pool.tail_pre_jq8  = pre_jq8;
            s_t22_pool.tail_renderer = renderer;
            t22_host_store_rel32(&s_t22_pool.tail_unlocked, 0u);
        }
        // Wave Q9 + Wave Q13 + Wave R2: Order asleep worker rings right BEFORE WorkerMgr::run wakes workers!
        // Always ensure Stage-11 (0x02af3540) sits at the tail of Core 1 (w0) so Core 0/2 absorb it;
        // on Real Wii U with !gx2_busy, order Core 0 (w1) as [Stage 11 -> Small -> cb8] at t=0!
        if (track_wave && g_t22_render_smp_enable != 0u) {
            t22_demote_stage11_to_tail(m, s_t22_pool.wm_workers[0]);
            if (g_nvn_last_frame_draws >= g_t22_stage8_isolate_min_draws) {
                if (g_t22_stage8_coarse_layers != 0u && g_t22_defer_c0_middle == 0u) {
                    t22_stage8_order_worker_ring(m, s_t22_pool.wm_workers[2], renderer, 1);
                    if (t22_gx2_busy() == 0u) {
                        t22_stage8_order_worker_ring(m, s_t22_pool.wm_workers[1], renderer, 0);
                    }
                }
            }
        }
        uint64_t saved_lr = c->x[30];
        c->x[0]  = wmgr;
        c->x[30] = 0x02b4d584ull;
        hle_game_029b6c90(c);
        if (pre_job0 != 0ull) {
#if defined(ACNH_PHASE_TIMERS) && ACNH_PHASE_TIMERS
            const int      ph_main = (g_acnh_phase_timers.main_cpu == (const void *)c);
            const uint64_t ph_t0   = ph_main ? wiiu_time_ns() : 0ull;
#endif
            c->x[0] = pre_job0;
#if ACNH_DIAG_PROFILERS
            uint32_t pre_tb0 = wiiu_tb32();
#endif
            t22_call(c, pre_jfn0, 0x029b672cull);
#if ACNH_DIAG_PROFILERS
            t22_jq_prof_record_tb((uint32_t)pre_jfn0, (uint32_t)(wiiu_tb32() - pre_tb0));
#endif
            // Match FixedSizeJQ::run completion counter ([jq+0x70] += 1) via out-of-line ldx32/stx32!
            // If Core 2 already completed Large #1 (so we are the final job), signal jq+0x28 too!
            uint32_t old_done;
            do {
                old_done = (uint32_t)ldx32(c, (uint64_t)(pre_jq8 + 0x70u));
            } while (stx32(c, (uint64_t)(pre_jq8 + 0x70u), (uint64_t)(old_done + 1u)) != 0u);
            if (old_done + 1u >= m_ld32(m, pre_jq8 + 0xc0u) &&
                m_ld32(m, pre_jq8 + 0x28u + 0x20u) != 2u) {
                c->x[0] = (uint64_t)(pre_jq8 + 0x28u + 0x20u);
                hle_nn_os_signal_light_event(c);
            }
            t22_host_fetch_add_rlx32(&s_t22_pool.main_l3d_active, 0xffffffffu);
#if defined(ACNH_PHASE_TIMERS) && ACNH_PHASE_TIMERS
            if (ph_main) {
                uint64_t ph_dt = wiiu_time_ns() - ph_t0;
                acnh_phase_acc(ACNH_PH_JQ, ph_dt);
                acnh_phase_acc(ACNH_PH_JQ_SYNC, ph_dt);
                g_acnh_phase_timers.jq_calls++;
            }
#endif
            // Wave Q10 (Cut Q10-1A): Fallback tail-steal unlock if Layer3D did not hit PostFX
            // early-unlock (step_idx >= 8): wakes w2 (Large #1 + Middle eui::Draw) & GX2-idle w1
            // (Stage 11) and hands off render queues from w0 BEFORE WorkerMgr::sync!
            if (t22_host_load_rlx32(&s_t22_pool.tail_unlocked) == 0u) {
                t22_host_store_rel32(&s_t22_pool.tail_unlocked, 1u);
                t22_unlock_c2_tail_steal(c, wm32,
                                         s_t22_pool.wm_workers[0],
                                         s_t22_pool.wm_workers[1],
                                         s_t22_pool.wm_workers[2],
                                         pre_jq8, renderer);
            }
        }
        c->x[0]  = wmgr;
        c->x[30] = 0x02b4d58cull;
        hle_game_029b6e40(c);
#if ACNH_DIAG_PROFILERS
        t22_jq_prof_wave_end();
#endif
        s_t22_pool.tail_wmgr     = 0u;
        s_t22_pool.tail_pre_jq8  = 0u;
        s_t22_pool.tail_renderer = 0u;
        t22_host_store_rel32(&s_t22_pool.tail_unlocked, 0u);
        if (track_wave) {
            t22_host_store_rel32(&s_t22_pool.in_draw_wave, 0u);
            s_t22_pool.wm_workers[0] = 0u;
            s_t22_pool.wm_workers[1] = 0u;
            s_t22_pool.wm_workers[2] = 0u;
        }
        c->x[30] = saved_lr;
    }
#else
    (void)stage8_nj;
    t22_wmgr_run_sync(c, wmgr, 8u, 0x02b4d584ull, 0x02b4d58cull);
#endif
    t22_scene_cb(c, self, 14u, 0x02b4d5b8ull);

    c->x[0] = (uint64_t)renderer;
    t22_call_hle(c, hle_game_02a2b0c0, 0x02a2b0c0ull, 0x02b4d5c0ull);
    t22_prof_end(c, prof_slot, 0x02b4d5c8ull);

    if ((m_ld8(m, self + 0x470u) & 0x80u) != 0u) {
        m_st32(m, renderer + 0x190u, m_ld32(m, renderer + 0x190u) & 0xfffffeffu);
    }
    m_st32(m, self + 0x46cu, m_ld32(m, self + 0x46cu) | 2u);

#if !defined(GAME_HOT_HLE_STANDALONE) && ACNH_DIAG_PROFILERS
    if (g_t22_render_smp_enable != 0u) {
        uint32_t f = ++s_t22_pool.stat_frames;
        if ((f % 600u) == 0u) {
            LOG("[t22-smp] f=%u ced0=(%u w:%u gm:%u wgm:%u lms:%u/%u/%u ac:0x%x nw:%u mc:%d) e9a0=%u "
                "dl=(c0:%u c1:%u c2:%u) fan=%u(cs:%u cs3:%u lj:%u md:%u/%u/%u/%u to:%u bm:%u bw:%u bact:%u) hw=%u(c0:%u c1:%u c2:%u) "
                "skip=(adl:%u nst:%u c2_busy:%u c0_gx2:%u bm0:%u) shd_c2=%u shd_c0=%u\n",
                (unsigned)f,
                (unsigned)s_t22_pool.stat_ced0_calls,
                (unsigned)s_t22_pool.stat_ced0_widens,
                (unsigned)s_t22_pool.stat_ced0_gx2_masked,
                (unsigned)s_t22_pool.stat_wave_gx2_masked,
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
                (unsigned)s_t22_pool.stat_coarse_3way_splits,
                (unsigned)s_t22_pool.stat_coarse_late_joins,
                (unsigned)s_t22_pool.stat_md_splits,
                (unsigned)s_t22_pool.stat_md_3way_splits,
                (unsigned)s_t22_pool.stat_md_late_joins,
                (unsigned)t22_host_load_rlx32(&s_t22_pool.stat_md_helper_items),
                (unsigned)s_t22_pool.stat_helper_timeouts,
                (unsigned)t22_host_load_rlx32(&s_t22_pool.last_coarse_bm),
                (unsigned)t22_host_load_rlx32(&s_t22_pool.last_coarse_bw),
                (unsigned)t22_host_load_rlx32(&s_t22_pool.last_coarse_bact),
                (unsigned)t22_host_load_rlx32(&s_t22_pool.stat_helper_steps),
                (unsigned)t22_host_load_rlx32(&s_t22_pool.stat_helper_work[1]),
                (unsigned)t22_host_load_rlx32(&s_t22_pool.stat_helper_work[0]),
                (unsigned)t22_host_load_rlx32(&s_t22_pool.stat_helper_work[2]),
                (unsigned)t22_host_load_rlx32(&s_t22_pool.stat_skip_alloc_dl),
                (unsigned)t22_host_load_rlx32(&s_t22_pool.stat_skip_nsteps),
                (unsigned)t22_host_load_rlx32(&s_t22_pool.stat_skip_c2_busy),
                (unsigned)t22_host_load_rlx32(&s_t22_pool.stat_skip_c0_gx2),
                (unsigned)t22_host_load_rlx32(&s_t22_pool.stat_skip_bm0),
                (unsigned)s_t22_pool.stat_shd_c2_dispatches,
                (unsigned)s_t22_pool.stat_shd_c0_dispatches);
            t22_jq_prof_log_and_reset(f);
        }
    }
#endif

    c->sp = saved_sp;
#ifndef GAME_HOT_HLE_STANDALONE
    {
        uint32_t _mdl_rdr = (uint32_t)(g_acnh_c1_tel.tb[ACNH_C1_RDR] - _mdl_rdr0);
        uint32_t _mdl_ui  = (uint32_t)(g_acnh_c1_tel.tb[ACNH_C1_UI]  - _mdl_ui0);
        uint32_t _mdl_dt  = (uint32_t)(ACNH_C1_TB32() - _acnh_c1_t0);
        if (__builtin_expect(_mdl_dt > 0u && _mdl_dt < ACNH_C1_TB_MAX_DT, 1)) {
            uint32_t _excl = (_mdl_rdr < _mdl_dt) ? (_mdl_dt - _mdl_rdr) : 0u;
            _excl = (_mdl_ui < _excl) ? (_excl - _mdl_ui) : 0u;
            g_acnh_c1_tel.tb[ACNH_C1_MDL] += _excl;
        }
    }
#endif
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

#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = (uint64_t)renderer;
    c->x[1] = (w_cur != 0ull) ? 1ull : 0ull;
    t22_call(c, 0x02a2b130ull, 0x02b4ea5cull);
#else
    // Wave Q5 (B5): Inline 20-insn 0x02a2b130 (agl::lyr::Renderer::drawPrep):
    // When w_cur != 0 (x1 == 1), 0x02a2b130 immediately returns with zero side effects!
    // When w_cur == 0 (x1 == 0), check [renderer+0x539]%[renderer+0x53a]==0 && [renderer+0x194]==1
    // and direct-call hle_game_02a28b70 (RenderDisplay::pushGpuJobs) for each display!
    if (__builtin_expect(w_cur == 0ull, 0)) {
        uint32_t b539 = (uint32_t)m_ld8(m, renderer + 0x539u);
        uint32_t b53a = (uint32_t)m_ld8(m, renderer + 0x53au);
        uint32_t rem  = (b53a != 0u) ? (b539 % b53a) : b539;
        if (rem == 0u && m_ld8(m, renderer + 0x194u) == 1u) {
            uint32_t cnt = m_ld32(m, renderer + 0x10u);
            if (cnt != 0u) {
                uint32_t arr = m_ldp32(m, renderer + 0x18u);
                for (uint32_t i = 0u; i < cnt; i++) {
                    c->x[0] = m_ld64(m, arr + (i << 3));
                    c->x[1] = 0ull;
                    t22_call_hle(c, hle_game_02a28b70, 0x02a28b70ull, 0x02a2b184ull);
                }
            }
        }
    }
#endif

    uint64_t w2 = m_ld64(m, self + 0x4b0u);
    if (w2 != 0ull) {
        uint32_t core_mask_ptr = m_ldp32(m, 0x04319908u);
        uint32_t all_cores     = m_ld32(m, core_mask_ptr);
        uint32_t jq            = renderer + 0x400u;
        uint32_t jq_vt         = m_ldp32(m, jq);
        uint64_t fn_get_num    = m_ld64(m, jq_vt + 0x10u);
        uint32_t nj;
#ifndef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect(fn_get_num == 0x029b67c0ull, 1)) {
            nj = m_ld32(m, jq + 0xc0u);
        } else {
            c->x[0] = (uint64_t)jq;
            t22_call(c, fn_get_num, 0x02b4ea84ull);
            nj = (uint32_t)c->x[0];
        }
#else
        c->x[0] = (uint64_t)jq;
        t22_call(c, fn_get_num, 0x02b4ea84ull);
        nj = (uint32_t)c->x[0];
#endif
        if (nj != 0u) {
            c->x[0] = w2;
            c->x[1] = 0x03958b4dull;
            c->x[2] = (uint64_t)jq;
            c->x[3] = (uint64_t)t22_e9a0_queue_core_mask(m, w2, all_cores);
            c->x[4] = 0ull;
            c->x[5] = 0ull;
            t22_push_job_queue(c, 0x02b4eaa8ull);
        }
    }

    uint32_t mdl_slot = m_ldp32(m, 0x042e8aa0u);
    uint64_t mdl      = m_ld64(m, mdl_slot);
    {
#ifndef GAME_HOT_HLE_STANDALONE
        T22Gx2MaskGuard g13 = { 0u, 0u, 0u, 0u };
        if (mdl != 0ull || t22_scene_cb_active(m, self)) {
            t22_gx2_mask_global_begin(m, m_ld64(m, self + 0x4b0u), &g13);
        }
#endif
        if (mdl != 0ull) {
            c->x[0] = mdl;
            c->x[1] = m_ld64(m, self + 0x4b0u);
            t22_call_hle(c, hle_game_02ad0ed0, 0x02ad0ed0ull, 0x02b4eac0ull);
        }
        t22_scene_cb(c, self, 13u, 0x02b4eaecull);
#ifndef GAME_HOT_HLE_STANDALONE
        t22_gx2_mask_global_end(m, &g13);
#endif
    }

    uint64_t w3 = m_ld64(m, self + 0x4b0u);
    t22_wmgr_run_sync(c, w3, 12u, 0x02b4eafcull, 0x02b4eb04ull);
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
#else
int t22_try_active_list_smp(
    Cpu *c, uint32_t self_va, uint32_t draw_ctx_va,
    const uint32_t *nodes, uint32_t n_active, uint32_t pass_idx,
    void (*exec_slice_fn)(Cpu *c, uint32_t self_va, uint32_t draw_ctx_va,
                          const uint32_t *nodes, uint32_t lo, uint32_t hi,
                          uint32_t pass_idx)) {
    (void)c; (void)self_va; (void)draw_ctx_va; (void)nodes;
    (void)n_active; (void)pass_idx; (void)exec_slice_fn;
    return 0;
}
int t22_stage0_run_on_c2(Cpu *c,
                         void (*c2_fn)(Cpu *c2, void *arg), void *c2_arg,
                         void (*c1_fn)(Cpu *c1, void *arg), void *c1_arg) {
    (void)c; (void)c2_fn; (void)c2_arg; (void)c1_fn; (void)c1_arg;
    return 0;
}
#endif
