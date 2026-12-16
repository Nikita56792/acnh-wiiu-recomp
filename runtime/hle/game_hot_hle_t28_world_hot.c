// Native C HLE implementations of Tier-28 (W29 + Wave C5) ACNH v1.0.0 World/Island
// Hotspot + Renderer/Stage-Pusher/MainScene-Callee HLE Pack — 42 registered PCs:
//
//   1. 0x01fe5dc0: Scene::calc orchestrator (101i, 5.56% self / 7.34% incl)
//   2. 0x02ae7b00: gsys::Model::setFlag258 (2i pure leaf, 0.68% self)
//   3. 0x010317d0: ClothComponent::getParam10 (6i pure leaf, 0.89% self)
//   4. 0x01044c70: ModelComponent::vfn_1b8 (35i, 4.41% incl)
//   5. 0x01f41b80: LockGuard::unlockPair (16i, 0.65% PC)
//   6. 0x01047660: Frustum::isSphereInside (94i pure FP leaf, 0.35% PC)
//   7. 0x0149a930: FieldObj::updateTimerAndDrift (94i, 0.74% self)
//   8. 0x011889b0: FieldGrid::queryRegion (72i, 0.30% self)
//   9. 0x01175600: FieldCol::queryEdgeWall2 (184i, 0.57% self)
//  10. 0x01172c60: FieldCol::getGroundHeight (257i, 0.43% self)
//  11. 0x01760550: WorldField::bindAndDraw (200i, 0.40% self / 0.59% PC)
//  12. 0x01748120: WorldField::stageUniformBlocks (301i, 0.44% Island / 0.85% Title)
//  --- Wave C5 (30 PCs) ---
//  13. 0x02a2ac80: Renderer::calc (261i, inlines 0x02968060 & 0x02a29200 in heapsort)
//  14. 0x02a2b0c0: Renderer::draw (28i)
//  15..21. 7 ModelScene stage pushers: 0x02ad0c80, 0x02ad0cd0, 0x02ad0d50,
//          0x02ad0db0, 0x02ad0e10, 0x02ad0e70, 0x02ad0ed0
//  22..29. 8 ModelScene inner helpers: 0x02aef8a0, 0x02aef8d0, 0x02aef8e0,
//          0x02aef950, 0x02aef960 (shared pushJobs), 0x02aefd90, 0x02af11d0, 0x02af1350
//  30..42. 13 tiny MainScene::calc callees (direct-called from hle_game_01fe5dc0):
//          0x010b2540, 0x010cf220, 0x017f6710, 0x0148c520, 0x01851d00, 0x015652f0,
//          0x01ff1bf0, 0x02665d20, 0x01f1dae0, 0x01f1db10, 0x021014c0, 0x0156feb0, 0x01b12d30
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso.
// Pure replacement HLEs ONLY (ZERO own-PC dispatch_lookup fallbacks).
// ZERO lwarx/stwcx. or 64-bit atomics emitted in this TU.
// ZERO __thread / TLS variables.
// All callee-saved guest registers (x[19]..x[29], x[30], d[8]..d[15], sp) are strictly preserved.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle.h"
#include "game_hot_hle_t28_world_hot.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "acnh_perf_hooks.h"
#include "kernel.h"
#include "../nvn/nvn.h"
#include "rt.h"
#include "wiiu_platform.h"
// Weak fallback bodies for all cross-TU HLE direct calls (0 undef weak relocs!)
#define T28_WEAK_FALLBACK(sym, pc_u64) \
    __attribute__((weak)) void sym(Cpu *c) { \
        c->pc = (pc_u64); \
        rt_dispatch(c); \
    }

T28_WEAK_FALLBACK(hle_game_02f06900, 0x02f06900ull)
T28_WEAK_FALLBACK(hle_game_01794d70, 0x01794d70ull)
T28_WEAK_FALLBACK(hle_game_0104a1d0, 0x0104a1d0ull)
T28_WEAK_FALLBACK(hle_game_015652a0, 0x015652a0ull)
T28_WEAK_FALLBACK(hle_game_01794dc0, 0x01794dc0ull)
T28_WEAK_FALLBACK(hle_game_0152fef0, 0x0152fef0ull)
T28_WEAK_FALLBACK(hle_game_02ab7f90, 0x02ab7f90ull)
T28_WEAK_FALLBACK(hle_game_015685d0, 0x015685d0ull)
T28_WEAK_FALLBACK(hle_game_01176b10, 0x01176b10ull)
T28_WEAK_FALLBACK(hle_game_0152b280, 0x0152b280ull)
T28_WEAK_FALLBACK(hle_game_01172b00, 0x01172b00ull)
T28_WEAK_FALLBACK(hle_game_0101adc0, 0x0101adc0ull)
T28_WEAK_FALLBACK(hle_game_01661000, 0x01661000ull)
T28_WEAK_FALLBACK(hle_game_029dab90, 0x029dab90ull)
T28_WEAK_FALLBACK(hle_game_029daa30, 0x029daa30ull)
T28_WEAK_FALLBACK(hle_game_01da3fc0, 0x01da3fc0ull)
T28_WEAK_FALLBACK(hle_game_014de3a0, 0x014de3a0ull)
T28_WEAK_FALLBACK(hle_game_01fe8ab0, 0x01fe8ab0ull)
T28_WEAK_FALLBACK(hle_game_0103fe00, 0x0103fe00ull)
T28_WEAK_FALLBACK(hle_game_029a25a0, 0x029a25a0ull)
T28_WEAK_FALLBACK(hle_game_029a25c0, 0x029a25c0ull)
T28_WEAK_FALLBACK(hle_game_029aa0e0, 0x029aa0e0ull)
// Wave H Eng 6 direct weak calls into t42_main_outside.c
T28_WEAK_FALLBACK(hle_game_01b262a0, 0x01b262a0ull)
T28_WEAK_FALLBACK(hle_game_0154f1b0, 0x0154f1b0ull)
T28_WEAK_FALLBACK(hle_game_01ca3500, 0x01ca3500ull)
T28_WEAK_FALLBACK(hle_game_01d26b70, 0x01d26b70ull)
T28_WEAK_FALLBACK(hle_game_01d23660, 0x01d23660ull)
T28_WEAK_FALLBACK(hle_game_01bdb290, 0x01bdb290ull)
T28_WEAK_FALLBACK(hle_game_01cc2ae0, 0x01cc2ae0ull)
T28_WEAK_FALLBACK(hle_game_011f3d40, 0x011f3d40ull)
T28_WEAK_FALLBACK(hle_game_015726b0, 0x015726b0ull)
T28_WEAK_FALLBACK(hle_game_02089140, 0x02089140ull)
T28_WEAK_FALLBACK(hle_game_02082c90, 0x02082c90ull)
T28_WEAK_FALLBACK(hle_game_01ee9640, 0x01ee9640ull)
T28_WEAK_FALLBACK(hle_game_029a6c70, 0x029a6c70ull)
// Wave J Eng 3 direct weak call into t40_render_jq.c
T28_WEAK_FALLBACK(hle_game_02ade860, 0x02ade860ull)
// Wave L Eng 5 direct weak call into t48_wave_l_nonamc.c (Window C Step #6 chain)
T28_WEAK_FALLBACK(hle_game_017f64a0, 0x017f64a0ull)
// Wave N Eng 4 direct weak calls (t42, t45, t49, t30, t51, t52, acnh_perf_hooks)
T28_WEAK_FALLBACK(hle_perf_model_sync_transform, 0x01044d00ull)
T28_WEAK_FALLBACK(hle_game_01af3200, 0x01af3200ull)
T28_WEAK_FALLBACK(hle_game_01b02870, 0x01b02870ull)
T28_WEAK_FALLBACK(hle_game_029b6340, 0x029b6340ull)
T28_WEAK_FALLBACK(hle_game_02a28bd0, 0x02a28bd0ull)
T28_WEAK_FALLBACK(hle_game_02a27e80, 0x02a27e80ull)
T28_WEAK_FALLBACK(hle_game_02977960, 0x02977960ull)
T28_WEAK_FALLBACK(hle_game_02977f20, 0x02977f20ull)
// Wave O Eng 4 direct weak call into t23_p1.c (Arch 2 Cut 5: AttachModelComp::syncTransform)
T28_WEAK_FALLBACK(hle_game_017cbe60, 0x017cbe60ull)
// Wave Q3 direct weak calls into strong cross-TU HLEs (0 undef weak relocs!)
T28_WEAK_FALLBACK(hle_game_02669bd0, 0x02669bd0ull)
T28_WEAK_FALLBACK(hle_game_01163370, 0x01163370ull)
T28_WEAK_FALLBACK(hle_game_029c3a70, 0x029c3a70ull)
T28_WEAK_FALLBACK(hle_game_02a09530, 0x02a09530ull)
T28_WEAK_FALLBACK(hle_game_02afa160, 0x02afa160ull)
T28_WEAK_FALLBACK(hle_game_029b6380, 0x029b6380ull)
T28_WEAK_FALLBACK(hle_game_01e665e0, 0x01e665e0ull)
T28_WEAK_FALLBACK(hle_game_01e66810, 0x01e66810ull)
T28_WEAK_FALLBACK(hle_game_029904f0, 0x029904f0ull)
T28_WEAK_FALLBACK(hle_game_0103fa40, 0x0103fa40ull)
// Wave Q5 direct weak calls (0 undef weak relocs!)
T28_WEAK_FALLBACK(acnh_perf_gate_weather_bb, 0x0109be90ull)
T28_WEAK_FALLBACK(hle_game_01494960, 0x01494960ull)
T28_WEAK_FALLBACK(hle_game_02a29050, 0x02a29050ull)
#undef T28_WEAK_FALLBACK

__attribute__((weak)) int nvn_pool_is_cpu_cached(const uint8_t *mem, uint32_t pool_va) {
    (void)mem;
    (void)pool_va;
    return -1;
}

__attribute__((weak)) bool acnh_perf_last_msync_was_t1_static(uint32_t mc_va) {
    (void)mc_va;
    return false;
}
__attribute__((weak)) void acnh_perf_shadow_stage1_preeval(const uint8_t *mem) {
    (void)mem;
}
// Defined weak fallback (0 undef weak relocs in RPX & macOS host tests; strongly overridden by t51).
__attribute__((weak)) void t51_signal_proc_reset_ready(void) {
}
// Wave Q9 + Wave Q13 weak fallbacks (strong defs in acnh_perf_hooks.c / gx2_device.c; 0 undef weak relocs!)
__attribute__((weak)) uint32_t acnh_perf_cpu_gov_level(void) {
    return 0u;
}
__attribute__((weak)) uint32_t acnh_perf_prop_gov_level(void) {
    return 0u;
}
__attribute__((weak)) bool acnh_perf_dense_island_active(void) {
    return false;
}
__attribute__((weak)) bool acnh_perf_is_cam_cut_cooldown(void) {
    return false;
}
// Wave Q11 Cut #1b + Wave Q12 + Wave Q17 + Wave R1 A1 + Wave W.4 + Wave W5.7: Dynamic GX2 busy check + Core-0 guard!
// On Real Wii U (rt_is_real_wiiu()), gate prio-13 AcnhMsC0 Core-0 fallbacks (Windows A/B/C & Step #17)
// whenever g_gx2_replaying != 0 || g_gx2_fifo_pending != 0 || g_gx2_last_rep_ms > 24.0f (restored from
// W4.6b's 6.0f which killed 100% of Core-0 offloads on 9.5..15.6 ms 3D frames even when GX2 was idle;
// live g_gx2_replaying | g_gx2_fifo_pending remains the instant guard!).
// Strong defs in gx2_device.c / loader.c / host_null_backend.c; weak fallbacks ensure 0 undef relocs!
__attribute__((weak)) volatile uint32_t g_heap_destroy_epoch = 1u;
__attribute__((weak)) bool              g_gx2_is_real_wiiu   = false;
__attribute__((weak)) volatile uint32_t g_gx2_replaying      = 0u;
__attribute__((weak)) volatile uint32_t g_gx2_fifo_pending   = 0u;
__attribute__((weak)) volatile float    g_gx2_last_rep_ms    = 0.0f;
static inline int t28_gx2_heavy_island(void) {
    const float rep_cutoff = rt_is_real_wiiu() ? 24.0f : 3.2f;
#ifdef __WIIU__
    uint32_t v = g_gx2_replaying | g_gx2_fifo_pending;
    float    r = g_gx2_last_rep_ms;
    __asm__ __volatile__("lwsync" ::: "memory");
    return (v != 0u || r > rep_cutoff) ? 1 : 0;
#else
    return ((__atomic_load_n(&g_gx2_replaying, __ATOMIC_ACQUIRE) |
             __atomic_load_n(&g_gx2_fifo_pending, __ATOMIC_ACQUIRE)) != 0u ||
            g_gx2_last_rep_ms > rep_cutoff) ? 1 : 0;
#endif
}

// Wave Q10-2 + Wave W.4 + Wave W5.7: Guard Core-2 MainScene Window C (#6+#7), Window B (#15), and
// Window A (#19+#20) submits against active or imminent 5 ms ACNHAudrenC2 ticks (~310,781 ticks
// @ 62.15625 MHz) so prio-8 audren stops preempting AcnhMsC2 mid-task and stalling Core 1!
// On Real Wii U (rt_is_real_wiiu()), restore 242,000 -> 285,000 (~0.41 ms headroom before prio-8
// ACNHAudrenC2; safe now that W4.9 cut Core-2 AudRen DSP CPU by -45%); keep 248,600 (~1.00 ms) on Cemu.
#ifdef __WIIU__
extern volatile uint32_t g_audren_active;
extern volatile uint32_t g_audren_last_end_tb32;
static inline int t28_audren_busy_or_near(void) {
    uint32_t act = g_audren_active;
    __asm__ __volatile__("lwsync" ::: "memory");
    if (act != 0u) {
        return 1;
    }
    uint32_t last = g_audren_last_end_tb32;
    __asm__ __volatile__("lwsync" ::: "memory");
    if (last == 0u) {
        return 0;
    }
    uint32_t elapsed_tb = (uint32_t)(wiiu_tb32() - last);
    const uint32_t near_tb = rt_is_real_wiiu() ? 285000u : 248600u;
    return (elapsed_tb > near_tb && elapsed_tb < 350000u) ? 1 : 0;
}
#else
static inline int t28_audren_busy_or_near(void) {
    return 0;
}
#endif

// Weak fallbacks for MainScene Core-2 parallel helper latch (strong defs in t12_sys.c; 0 undef weak relocs!)
__attribute__((weak)) bool t12_c2_mainscene_submit(
    void (*fn)(Cpu *c, uint64_t a0, uint64_t a1), uint64_t a0, uint64_t a1) {
    (void)fn;
    (void)a0;
    (void)a1;
    return false;
}
__attribute__((weak)) bool t12_c2_mainscene_submit_bg(
    void (*fn)(Cpu *c, uint64_t a0, uint64_t a1), uint64_t a0, uint64_t a1) {
    return t12_c2_mainscene_submit(fn, a0, a1);
}
__attribute__((weak)) void t12_c2_mainscene_join(void) {}

// Weak fallbacks for MainScene Core-0 parallel helper latch (strong defs in t12_sys.c; 0 undef weak relocs!)
__attribute__((weak)) bool t12_c0_mainscene_submit_bg(
    void (*fn)(Cpu *c, uint64_t arg0, uint64_t arg1), uint64_t arg0, uint64_t arg1) {
    (void)fn;
    (void)arg0;
    (void)arg1;
    return false;
}
__attribute__((weak)) void t12_c0_mainscene_join(void) {}

// Wave M/N cross-TU weak fallbacks (overridden by strong defs in cmdbuf.c, objects.c & t22_render_smp.c; 0 undef weak relocs!)
__attribute__((weak)) HostFn nvn_lookup_proc(const char *name) {
    (void)name;
    return NULL;
}
__attribute__((weak)) uint64_t hle_register(const char *name, HostFn fn) {
    (void)name;
    (void)fn;
    return 0ull;
}
__attribute__((weak)) NvnCmdBufEx *nvn_resolve_cbx(const uint8_t *mem, uint32_t cmdbuf_va) {
    (void)mem;
    (void)cmdbuf_va;
    return NULL;
}
__attribute__((weak)) void nvn_cbx_bind_ubo4(NvnCmdBufEx *cbx, uint32_t slot,
                                             uint64_t gpu_addr, uint64_t size) {
    (void)cbx;
    (void)slot;
    (void)gpu_addr;
    (void)size;
}
__attribute__((weak)) void nvn_cbx_call_cmd1(NvnCmdBufEx *cbx, uint64_t handle) {
    (void)cbx;
    (void)handle;
}
#ifdef __WIIU__
extern void nvn_cbx_call_ubo_batch(NvnCmdBufEx *cbx, uint64_t handle, uint32_t ubo_slot,
                                   uint32_t ubo_size, const uint64_t *gpu_addrs, uint32_t count);
#else
__attribute__((weak)) void nvn_cbx_call_ubo_batch(NvnCmdBufEx *cbx, uint64_t handle,
                                                  uint32_t ubo_slot, uint32_t ubo_size,
                                                  const uint64_t *gpu_addrs, uint32_t count) {
    uint64_t sz64 = (uint64_t)ubo_size;
    for (uint32_t i = 0u; i < count; i++) {
        nvn_cbx_bind_ubo4(cbx, ubo_slot, gpu_addrs[i], sz64);
        nvn_cbx_call_cmd1(cbx, handle);
    }
}
#endif
__attribute__((weak)) int t22_try_active_list_smp(
    Cpu *c, uint32_t self_va, uint32_t draw_ctx_va,
    const uint32_t *nodes, uint32_t n_active, uint32_t pass_idx,
    void (*exec_slice_fn)(Cpu *c, uint32_t self_va, uint32_t draw_ctx_va,
                          const uint32_t *nodes, uint32_t lo, uint32_t hi,
                          uint32_t pass_idx)) {
    (void)c;
    (void)self_va;
    (void)draw_ctx_va;
    (void)nodes;
    (void)n_active;
    (void)pass_idx;
    (void)exec_slice_fn;
    return 0;
}

#define T28_NVN_PROCS(X) \
    X(nvnCommandBufferBindUniformBuffer) \
    X(nvnCommandBufferCallCommands) \
    X(nvnQueueSubmitCommands) \
    X(nvnQueueFenceSync) \
    X(nvnQueueFlush) \
    X(nvnCommandBufferGetCommandMemoryUsed) \
    X(nvnCommandBufferGetControlMemoryUsed) \
    X(nvnMemoryPoolMap) \
    X(nvnMemoryPoolGetFlags) \
    X(nvnMemoryPoolFlushMappedRange)

#define T28_DECL_NVN(name) \
    static HostFn   s_t28_fn_##name   = NULL; \
    static uint32_t s_t28_va_##name   = 0u; \
    static uint32_t s_t28_slot_##name = 0u;
T28_NVN_PROCS(T28_DECL_NVN)
#undef T28_DECL_NVN
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// Forward declarations for Wave C5 intra-TU direct calls & exported symbols
void hle_game_02a2ac80(Cpu *c);
void hle_game_02a2b0c0(Cpu *c);
void hle_game_02ad0c80(Cpu *c);
void hle_game_02ad0cd0(Cpu *c);
void hle_game_02ad0d50(Cpu *c);
void hle_game_02ad0db0(Cpu *c);
void hle_game_02ad0e10(Cpu *c);
void hle_game_02ad0e70(Cpu *c);
void hle_game_02ad0ed0(Cpu *c);
void hle_game_02aef8a0(Cpu *c);
void hle_game_02aef8d0(Cpu *c);
void hle_game_02aef8e0(Cpu *c);
void hle_game_02aef950(Cpu *c);
void hle_game_02aef960(Cpu *c);
void hle_game_02aefd90(Cpu *c);
void hle_game_02af11d0(Cpu *c);
void hle_game_02af1350(Cpu *c);
void hle_game_010b2540(Cpu *c);
void hle_game_010cf220(Cpu *c);
void hle_game_017f6710(Cpu *c);
void hle_game_0148c520(Cpu *c);
void hle_game_01851d00(Cpu *c);
void hle_game_015652f0(Cpu *c);
void hle_game_01ff1bf0(Cpu *c);
void hle_game_02665d20(Cpu *c);
void hle_game_01f1dae0(Cpu *c);
void hle_game_01f1db10(Cpu *c);
void hle_game_021014c0(Cpu *c);
void hle_game_0156feb0(Cpu *c);
void hle_game_01b12d30(Cpu *c);
// Wave E MainScene::calc remaining cold callees + virtual #11 / #14 targets (12 PCs)
void hle_game_01e66b40(Cpu *c);
void hle_game_01e66b60(Cpu *c);
void hle_game_01e66950(Cpu *c);
void hle_game_01e8b500(Cpu *c);
void hle_game_0163e9a0(Cpu *c);
void hle_game_016415f0(Cpu *c);
void hle_game_014616d0(Cpu *c);
void hle_game_01fe8230(Cpu *c);
void hle_game_01ca3460(Cpu *c);
void hle_game_011570e0(Cpu *c);
void hle_game_011978b0(Cpu *c);
void hle_game_01fed850(Cpu *c);
// Wave F Eng 5 (23 PCs): EventFlowMgr COLD ticks, MainScene vfn_98 & calc #16, TaskMgr COLD thunks
void hle_game_01462f80(Cpu *c);
void hle_game_01463130(Cpu *c);
void hle_game_014638a0(Cpu *c);
void hle_game_01463450(Cpu *c);
void hle_game_01463740(Cpu *c);
void hle_game_01201170(Cpu *c);
void hle_game_01d18dd0(Cpu *c);
void hle_game_01d1fcf0(Cpu *c);
void hle_game_01ca3760(Cpu *c);
void hle_game_01ca3820(Cpu *c);
void hle_game_01d29710(Cpu *c);
void hle_game_02c703a0(Cpu *c);
void hle_game_02c703b0(Cpu *c);
void hle_game_02c703c0(Cpu *c);
void hle_game_02c703d0(Cpu *c);
void hle_game_02c703e0(Cpu *c);
void hle_game_02c703f0(Cpu *c);
void hle_game_02977c50(Cpu *c);
void hle_game_02977d00(Cpu *c);
void hle_game_02977e30(Cpu *c);
void hle_game_02978330(Cpu *c);
void hle_game_02979420(Cpu *c);
void hle_game_0297cc70(Cpu *c);
// Wave I Eng 4 (1 PC): WorldAoMap::calcViewMatrix NEON view/proj/bias matrix multiply
void hle_game_0179f720(Cpu *c);
// Wave N Eng 4 (7 PCs): Renderer::calc/draw helpers + Step #14 tail leaves
void hle_game_02a28b60(Cpu *c);
void hle_game_02a26070(Cpu *c);
void hle_game_02a28a80(Cpu *c);
void hle_game_02a28b70(Cpu *c);
void hle_game_010b5f40(Cpu *c);
void hle_game_01d18ec0(Cpu *c);
void hle_game_010b6250(Cpu *c);
// Wave Q8 Rank 5.2 (2 PCs): Step #19 callee 0x01876e70 + Step #10 leaf 0x010b5f20
void hle_game_01876e70(Cpu *c);
void hle_game_010b5f20(Cpu *c);

// ============================================================================
// Common endian-safe memory, exact ARM64 float, and dispatch helpers
// ============================================================================

ACNH_ALWAYS_INLINE uint8_t  m_ld8(const uint8_t *m, uint32_t a)   { return le_ld8(m + a); }
ACNH_ALWAYS_INLINE uint16_t m_ld16(const uint8_t *m, uint32_t a)  { return le_ld16(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ld32(const uint8_t *m, uint32_t a)  { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE uint64_t m_ld64(const uint8_t *m, uint32_t a)  { return le_ld64(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ldp32(const uint8_t *m, uint32_t a) { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE float    m_ldf32(const uint8_t *m, uint32_t a) { return le_ldf32(m + a); }

ACNH_ALWAYS_INLINE void m_st8(uint8_t *m, uint32_t a, uint8_t v)   { le_st8(m + a, v); }
ACNH_ALWAYS_INLINE void m_st16(uint8_t *m, uint32_t a, uint16_t v) { le_st16(m + a, v); }
ACNH_ALWAYS_INLINE void m_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32(m + a, v); }
ACNH_ALWAYS_INLINE void m_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64(m + a, v); }
ACNH_ALWAYS_INLINE void m_stf32(uint8_t *m, uint32_t a, float v)   { le_stf32(m + a, v); }

ACNH_ALWAYS_INLINE uint32_t f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

ACNH_ALWAYS_INLINE float u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

ACNH_ALWAYS_INLINE float v_get_f32(const Cpu *c, uint32_t reg) {
    return u32_to_f32(le_ld32(c->v[reg].b));
}

ACNH_ALWAYS_INLINE void v_set_f32_zero_hi(Cpu *c, uint32_t reg, float f) {
    uint8_t *dst = c->v[reg].b;
    le_st32(dst, f32_to_u32(f));
    *(acnh_u32u *)(dst + 4) = 0u;
    *(acnh_u64u *)(dst + 8) = 0ull;
}

ACNH_ALWAYS_INLINE float t28_fneg_f32(float x) {
#ifdef __WIIU__
    float r;
    __asm__("fneg %0, %1" : "=f"(r) : "f"(x));
    return r;
#else
    return u32_to_f32(f32_to_u32(x) ^ 0x80000000u);
#endif
}

#ifdef __WIIU__
extern float __ieee754_sqrtf(float);
static inline float t28_sqrtf(float x) { return __ieee754_sqrtf(x); }

typedef union __attribute__((aligned(16))) {
    float    f[4];
    uint32_t u[4];
} T28PsVec4;

ACNH_ALWAYS_INLINE void t28_ps_stage_in4(const uint8_t *m, uint32_t va, T28PsVec4 *dst) {
    const uint8_t *p = m + va;
    dst->u[0] = le_ld32(p + 0u);
    dst->u[1] = le_ld32(p + 4u);
    dst->u[2] = le_ld32(p + 8u);
    dst->u[3] = le_ld32(p + 12u);
}

ACNH_ALWAYS_INLINE void t28_ps_stage_out4(uint8_t *m, uint32_t va, const T28PsVec4 *src) {
    uint8_t *p = m + va;
    le_st32(p + 0u,  src->u[0]);
    le_st32(p + 4u,  src->u[1]);
    le_st32(p + 8u,  src->u[2]);
    le_st32(p + 12u, src->u[3]);
}
#else
static inline float t28_sqrtf(float x) { return sqrtf(x); }
#endif

// Exact ARM64 `fcvtzs x, s` (64-bit signed, round toward zero, saturate, NaN -> 0).
ACNH_ALWAYS_INLINE int64_t t28_fcvtzs_i64(float x) {
    uint32_t u = f32_to_u32(x);
    if ((u & 0x7fffffffu) > 0x7f800000u) return 0ll;
    if (x >= 9223372036854775808.0f) return (int64_t)0x7fffffffffffffffll;
    if (x <= -9223372036854775808.0f) return (int64_t)0x8000000000000000ull;
    return (int64_t)x;
}

// Exact ARM64 `fcvtzs w, s` (32-bit signed, round toward zero, saturate, NaN -> 0).
ACNH_ALWAYS_INLINE int32_t t28_fcvtzs_i32(float x) {
    uint32_t u = f32_to_u32(x);
    if ((u & 0x7fffffffu) > 0x7f800000u) return 0;
    if (x >= 2147483648.0f) return (int32_t)0x7fffffff;
    if (x <= -2147483648.0f) return (int32_t)0x80000000u;
    return (int32_t)x;
}

// Exact ARM64 `fsqrt s, s` (preserves -0.0f/+0.0f, canonical QNaN on negative).
ACNH_ALWAYS_INLINE float t28_fsqrt_f32(float x) {
    if (__builtin_expect(x > 0.0f, 1)) return t28_sqrtf(x);
    uint32_t bits = f32_to_u32(x);
    if ((bits & 0x7fffffffu) == 0u) return x;
    if (bits > 0x80000000u && (bits & 0x7fffffffu) <= 0x7f800000u) {
        return u32_to_f32(0x7fc00000u);
    }
    return u32_to_f32(bits | 0x00400000u);
}

// Exact ARM64 `fmin s, s, s` (NaN propagates, -0.0 < +0.0).
ACNH_ALWAYS_INLINE float t28_fmin_f32(float a, float b) {
    if (__builtin_expect(a < b, 1)) return a;
    if (__builtin_expect(b < a, 1)) return b;
    if (a != a) return a;
    if (b != b) return b;
    if (a == 0.0f) return (f32_to_u32(a) == 0x80000000u) ? a : b;
    return a;
}

// Exact ARM64 `ldarb` acquire load (zero lwarx/stwcx. on PPC32).
ACNH_ALWAYS_INLINE uint8_t t28_ldarb(const uint8_t *m, uint32_t a) {
#if defined(__PPC__) || defined(__powerpc__)
    uint8_t v = m_ld8(m, a);
    __asm__ volatile("isync" ::: "memory");
    return v;
#else
    return __atomic_load_n(m + a, __ATOMIC_ACQUIRE);
#endif
}

// Exact sead::SafeStringBase::calcLength 3-byte unrolled scan bounded by 0x80000.
ACNH_ALWAYS_INLINE uint32_t t28_calc_len_term(const uint8_t *m, uint32_t s_va, uint8_t term) {
    uint32_t i = 0u;
    for (;;) {
        if (m_ld8(m, s_va + i) == term) return i;
        if (m_ld8(m, s_va + i + 1u) == term) return i + 1u;
        if (m_ld8(m, s_va + i + 2u) == term) return i + 2u;
        uint32_t chk = i + 2u;
        i += 3u;
        if ((chk >> 19) != 0u) return 0u;
    }
}

ACNH_ALWAYS_INLINE void t28_call(Cpu *c, uint64_t addr, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(!__builtin_constant_p(addr), 0)) {
        if (addr == 0x02c78c20ull || addr == 0x010019c0ull || addr == 0x0173b8b0ull) {
            return;
        }
        if (addr == 0x01050110ull) {
            c->x[0] += 0x24ull;
            return;
        }
    }
#endif
    c->x[30] = ret_lr;
    guest_call(c, addr);
}

ACNH_ALWAYS_INLINE void t28_tailcall(Cpu *c, uint64_t addr) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(!__builtin_constant_p(addr), 0)) {
        if (addr == 0x02c78c20ull || addr == 0x010019c0ull || addr == 0x0173b8b0ull) {
            return;
        }
        if (addr == 0x01050110ull) {
            c->x[0] += 0x24ull;
            return;
        }
    }
#endif
    guest_call(c, addr);
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t28_call_hle(Cpu *c, void (*fn)(Cpu *), uint64_t addr, uint64_t ret_lr) {
    (void)addr;
    c->x[30] = ret_lr;
    fn(c);
}

ACNH_ALWAYS_INLINE void t28_tailcall_hle(Cpu *c, void (*fn)(Cpu *), uint64_t addr) {
    (void)addr;
    fn(c);
}

// Direct inline nn::os::GetTlsValue (0x0320e5c0) matching kernel.c:2592 without PLT / rt_dispatch overhead!
ACNH_ALWAYS_INLINE void t28_get_tls_value(Cpu *c, uint64_t ret_lr) {
    (void)ret_lr;
    const uint8_t *m  = c->mem;
    const KThread *kt = (const KThread *)c->thread;
    uint32_t ttype    = (kt && kt->nn_ttype_ga)
                            ? (uint32_t)kt->nn_ttype_ga
                            : m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u);
    c->x[0] = m_ld64(m, ttype + 0x80u + ((uint32_t)c->x[0] << 3));
}

ACNH_ALWAYS_INLINE uint32_t t28_nvn_resolve_slot(const uint8_t *m, uint32_t got_va,
                                                 uint32_t *slot_cache) {
    uint32_t slot = *slot_cache;
    if (__builtin_expect(slot == 0u, 0)) {
        slot = m_ldp32(m, got_va);
        *slot_cache = slot;
    }
    return slot;
}

ACNH_ALWAYS_INLINE int t28_nvn_is_direct(const uint8_t *m, uint32_t got_va,
                                         uint32_t *slot_cache, uint32_t expected_va,
                                         HostFn direct_fn) {
    if (__builtin_expect(direct_fn == NULL || expected_va == 0u, 0)) {
        return 0;
    }
    uint32_t slot = t28_nvn_resolve_slot(m, got_va, slot_cache);
    return (m_ld32(m, slot) == expected_va && m_ld32(m, slot + 4u) == 0u);
}

ACNH_ALWAYS_INLINE void t28_call_nvn_direct(Cpu *c, uint32_t got_va, uint32_t *slot_cache,
                                            uint32_t expected_va, HostFn direct_fn,
                                            uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t slot = t28_nvn_resolve_slot(m, got_va, slot_cache);
    uint32_t lo   = m_ld32(m, slot);
    uint32_t hi   = m_ld32(m, slot + 4u);
    if (__builtin_expect(direct_fn != NULL && expected_va != 0u &&
                         lo == expected_va && hi == 0u, 1)) {
        direct_fn(c);
        return;
    }
    t28_call(c, ((uint64_t)hi << 32) | (uint64_t)lo, ret_lr);
}

#define T28_NVN_IS_DIRECT(m, got, proc) \
    t28_nvn_is_direct((m), (got), &s_t28_slot_##proc, s_t28_va_##proc, s_t28_fn_##proc)
#define T28_CALL_NVN(c, got, proc, lr) \
    t28_call_nvn_direct((c), (got), &s_t28_slot_##proc, s_t28_va_##proc, s_t28_fn_##proc, (lr))
#else
#define t28_call_hle(c, fn, addr, ret_lr) t28_call((c), (addr), (ret_lr))
#define t28_tailcall_hle(c, fn, addr)     t28_tailcall((c), (addr))
#define t28_get_tls_value(c, ret_lr)      t28_call((c), 0x0320e5c0ull, (ret_lr))
#define T28_CALL_NVN(c, got, proc, lr) \
    t28_call((c), m_ld64((c)->mem, m_ldp32((c)->mem, (got))), (lr))
#endif

// Verified 1-insn `ret` no-ops in ACNH v1.0.0 (`0x0103fcc0`, `0x01040040`),
// plus verified 10-insn leaf `0x02967c60` (`sead::ListNode::erase`).
// Standalone tests call the real stub so call-log parity stays 100%.
ACNH_ALWAYS_INLINE void t28_call_noop_0103fcc0(Cpu *c, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    t28_call(c, 0x0103fcc0ull, ret_lr);
#else
    (void)c; (void)ret_lr;
#endif
}

ACNH_ALWAYS_INLINE void t28_call_noop_01040040(Cpu *c, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    t28_call(c, 0x01040040ull, ret_lr);
#else
    (void)c; (void)ret_lr;
#endif
}

ACNH_ALWAYS_INLINE void t28_list_erase_02967c60(Cpu *c, uint64_t node, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = node;
    t28_call(c, 0x02967c60ull, ret_lr);
#else
    (void)ret_lr;
    uint8_t *m    = c->mem;
    uint32_t n32  = (uint32_t)node;
    uint64_t prev = m_ld64(m, n32);
    if (prev != 0ull) {
        m_st64(m, (uint32_t)prev + 8u, m_ld64(m, n32 + 8u));
    }
    uint64_t next = m_ld64(m, n32 + 8u);
    if (next != 0ull) {
        m_st64(m, (uint32_t)next, m_ld64(m, n32));
    }
    m_st64(m, n32, 0ull);
    m_st64(m, n32 + 8u, 0ull);
#endif
}

#ifndef GAME_HOT_HLE_STANDALONE
// Wave I + Wave M NAMC-3 Core-2 parallel overlap callbacks for MainScene::calc (0x01fe5dc0).
// Every pair is statically proven data-race-free across all transitive callees and GOT globals:
//   - Window C (Pre-AMC, Wave N revert of Wave M NAMC-3):
//                          Step #1 (0x02f06900, ~0.03 ms network/session SM) runs inline FIRST
//                          on Core 1; then Core 2 runs ONLY Steps #6 (0x017f6710) + #7 (0x01e8b500)
//                          while Core 1 (2 MiB L2) runs Step #2 (0x01794d70, ~0.55 ms), joining
//                          strictly BEFORE Step #3/#4 (WeatherBB)/#5/#8 (ActorMgr::calc)!
//                          (Restores Wave L v15 behavior so Core 2 never serializes #2+#6+#7
//                          against ACNHAudrenC2 on its 512 KiB L2.)
//   - Window B (Post-AMC): Core 2 runs Step #15 (0x0156feb0 2D grid tick) while Core 1 runs
//                          Step #14 (0x01fed850 Weather/IslandTime); joined strictly BEFORE Step #16.
//   - Window A (Post-AMC, SaveMgr-safe): Strictly AFTER Step #16b EventFlowMgr, #16c, AND
//                          Step #16d (0x01ca3460, kept strictly on AcnhMain Core 1 because it
//                          calls 0x01ee9640 -> isMainThread() AND locks SaveMgr obj0->rwlock
//                          concurrently with Step #17 Structure/Tent Placement & Step #22
//                          SupportWorker Sub1/2!), Core 2 runs ONLY Steps #19 (0x01851d00) + #20
//                          (0x01794dc0) (0 SaveMgr / 0 isMainThread calls) while Core 1 runs
//                          Steps #16e (0x01b12d30) + #17 (0x021014c0) + #18 (0x010cf220) +
//                          #21 (0x015652f0) + #22 (0x0152fef0); joined strictly BEFORE return!
static void t28_c2_win_c_steps67(Cpu *c, uint64_t arg6, uint64_t arg7) {
    uint64_t saved_lr = c->x[30];
    // 6. 0x017f6710
    c->x[0] = arg6;
    t28_call_hle(c, hle_game_017f6710, 0x017f6710ull, 0x01fe5e24ull);
    // 7. 0x01e8b500
    c->x[0] = arg7;
    t28_call_hle(c, hle_game_01e8b500, 0x01e8b500ull, 0x01fe5e34ull);
    c->x[30] = saved_lr;
}

static void t28_c2_win_b_step15(Cpu *c, uint64_t arg15, uint64_t unused) {
    (void)unused;
    uint64_t saved_lr = c->x[30];
    c->x[0] = arg15;
    t28_call_hle(c, hle_game_0156feb0, 0x0156feb0ull, 0x01fe5eb4ull);
    c->x[30] = saved_lr;
}

static void t28_c2_win_a_light(Cpu *c, uint64_t arg19, uint64_t arg20) {
    uint64_t saved_lr = c->x[30];
    if (arg19 != 0ull) {
        c->x[0] = arg19;
        t28_call_hle(c, hle_game_01851d00, 0x01851d00ull, 0x01fe5f28ull);
    }
    c->x[0] = arg20;
    t28_call_hle(c, hle_game_01794dc0, 0x01794dc0ull, 0x01fe5f30ull);
    c->x[30] = saved_lr;
}

static void t28_c0_win_a_step17(Cpu *c, uint64_t arg17, uint64_t unused) {
    (void)unused;
    uint64_t saved_lr = c->x[30];
    c->x[0] = arg17;
    t28_call_hle(c, hle_game_021014c0, 0x021014c0ull, 0x01fe5f04ull);
    c->x[30] = saved_lr;
}

static inline int t28_va_ok(uint64_t va, uint64_t len) {
#if defined(GUEST_LO) && defined(GUEST_HI)
    return (va >= GUEST_LO && len <= GUEST_HI && va <= GUEST_HI - len &&
            (g_guest_arena_size == 0u || (va - GUEST_LO) + len <= (uint64_t)g_guest_arena_size));
#else
    return (va >= 0x03200000ull && len <= 0x37800000ull && va <= 0x37800000ull - len);
#endif
}

static inline int t28_ev_active(const uint8_t *m) {
    if (!t28_va_ok(0x042d3d98ull, 8ull)) return 0;
    uint64_t efm_slot = m_ld64(m, 0x042d3d98u);
    if (!t28_va_ok(efm_slot, 8ull)) return 0;
    uint64_t efm = m_ld64(m, (uint32_t)efm_slot);
    if (!t28_va_ok(efm, 0x1da8ull)) return 0;
    return (m_ld64(m, (uint32_t)efm + 0x1da0u) != 0ull) ? 1 : 0;
}

// Wave Q9-3B: Deferred Window A (#19+#20) join latch on Core 1 (strictly single-core writer/reader).
static volatile uint32_t s_t28_win_a_c2_pending = 0u;
#endif

// Wave Q9 Cross-Engineer Interface Contract (EXACT signature — idempotent on Core 1):
// Joins deferred MainScene::calc Window A (#19+#20) on AcnhMsC2 right before Stage 0
// (0x02b4e5c0) AND defensively at entry to next frame's MainScene::calc (0x01fe5dc0).
void t28_mainscene_c2_join_if_pending(void) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (s_t28_win_a_c2_pending != 0u) {
        s_t28_win_a_c2_pending = 0u;
        t12_c2_mainscene_join();
    }
#endif
}

// ============================================================================
// 1. 0x01fe5dc0: Scene::calc orchestrator (101 insns, 5.56% self / 7.34% incl)
//    Direct C calls to already-HLE'd callees with clean x[30] save/set/restore
//    and weak standalone fallbacks; 0x0109be90 stays via guest_call so
//    acnh_perf_gate_weather_bb continues to hook it.
// ============================================================================
ACNH_HOT void hle_game_01fe5dc0(Cpu *c) {
#if !defined(GAME_HOT_HLE_STANDALONE) && ACNH_PHASE_TIMERS
    const int ph_on = (g_acnh_phase_timers.main_cpu == (const void *)c);
    const uint64_t ph_t0 = ph_on ? wiiu_time_ns() : 0ull;
#endif
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];

    uint32_t act_slot = m_ldp32(m, 0x042d0de0u);
    uint64_t x20_act  = m_ld64(m, act_slot);
    uint32_t w22      = m_ld32(m, (uint32_t)x20_act + 0x5d0u) - 3u;

    uint32_t x21_scene = m_ldp32(m, 0x042d0780u);
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q9-3B defensive join: ensure any deferred Window A (#19+#20) from the previous
    // frame has completed before Window C reuses AcnhMsC2 (e.g. if Stage 0 was skipped).
    t28_mainscene_c2_join_if_pending();

    // Wave N Window C (Pre-AMC): run Step #1 (0x02f06900, ~0.03 ms session SM) inline FIRST on
    // Core 1; then submit ONLY Steps #6 (0x017f6710) + #7 (0x01e8b500) to Core 2 while Core 1
    // (2 MiB L2) executes Step #2 (0x01794d70, ~0.55 ms), joining strictly BEFORE Step #3..#5!
    {
        // 1. 0x02f06900 (StateMachine::execute — Core 1 inline first)
        c->x[0] = m_ld64(m, m_ldp32(m, 0x042f5de8u));
        t28_call_hle(c, hle_game_02f06900, 0x02f06900ull, 0x01fe5df8ull);

        uint64_t s5_obj = m_ld64(m, 0x042ffd28u);
        int s5_idle = 0;
        if (s5_obj != 0ull) {
            uint32_t s5_str  = m_ldp32(m, (uint32_t)s5_obj + 8u);
            uint32_t empty_p = m_ldp32(m, 0x042d0660u);
            if (s5_str >= 0x03200000u && empty_p >= 0x03200000u &&
                m_ld8(m, s5_str) == m_ld8(m, empty_p)) {
                s5_idle = 1;
            }
        }
        uint32_t win_c_core = 0u; // 0 = inline Core 1, 2 = AcnhMsC2, 1 = AcnhMsC0
        if (s5_idle) {
            uint64_t arg6 = m_ld64(m, m_ldp32(m, 0x042d3df0u));
            uint64_t arg7 = m_ld64(m, m_ldp32(m, 0x042d3e00u));
            if (!t28_audren_busy_or_near() &&
                t12_c2_mainscene_submit(t28_c2_win_c_steps67, arg6, arg7)) {
                win_c_core = 2u;
            } else if (!t28_gx2_heavy_island() &&
                       t12_c0_mainscene_submit_bg(t28_c2_win_c_steps67, arg6, arg7)) {
                // Wave Q11 Cut #5a: Fallback to GX2-idle Core 0 when audren blocks Core 2!
                win_c_core = 1u;
            }
        }

        // 2. 0x01794d70 (SceneMgr::preTick32 — Core 1 2 MiB L2 overlaps Core 2/0 #6+#7!)
        c->x[0] = m_ld64(m, x21_scene);
        t28_call_hle(c, hle_game_01794d70, 0x01794d70ull, 0x01fe5e08ull);

        if (win_c_core == 2u) {
#if ACNH_DIAG_PROFILERS
            c->x[30] = 0x017f6710ull;
            t12_c2_mainscene_join();
            c->x[30] = 0x01fe5e08ull;
#else
            t12_c2_mainscene_join();
#endif
        } else if (win_c_core == 1u) {
#if ACNH_DIAG_PROFILERS
            c->x[30] = 0x017f6710ull;
            t12_c0_mainscene_join();
            c->x[30] = 0x01fe5e08ull;
#else
            t12_c0_mainscene_join();
#endif
        }

        // 3..5. 0x02665d20 (noop), 0x0109be90 (direct perf-hooked WeatherBB), 0x01ff1bf0
        t28_call_hle(c, hle_game_02665d20, 0x02665d20ull, 0x01fe5e0cull);
        t28_call_hle(c, acnh_perf_gate_weather_bb, 0x0109be90ull, 0x01fe5e10ull);
        t28_call_hle(c, hle_game_01ff1bf0, 0x01ff1bf0ull, 0x01fe5e14ull);

        if (win_c_core == 0u) {
            // 6. 0x017f6710 (inline fallback)
            c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3df0u));
            t28_call_hle(c, hle_game_017f6710, 0x017f6710ull, 0x01fe5e24ull);

            // 7. 0x01e8b500 (inline fallback)
            c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3e00u));
            t28_call_hle(c, hle_game_01e8b500, 0x01e8b500ull, 0x01fe5e34ull);
        }
    }
#else
    // 1. 0x02f06900 (StateMachine::execute — direct HLE)
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042f5de8u));
    t28_call_hle(c, hle_game_02f06900, 0x02f06900ull, 0x01fe5df8ull);

    // 2. 0x01794d70 (SceneMgr::preTick32 — direct HLE)
    c->x[0] = m_ld64(m, x21_scene);
    t28_call_hle(c, hle_game_01794d70, 0x01794d70ull, 0x01fe5e08ull);

    // 3..5. 0x02665d20 (direct HLE), 0x0109be90 (perf-hooked — MUST stay t28_call!), 0x01ff1bf0 (direct HLE)
    t28_call_hle(c, hle_game_02665d20, 0x02665d20ull, 0x01fe5e0cull);
    t28_call(c, 0x0109be90ull, 0x01fe5e10ull);
    t28_call_hle(c, hle_game_01ff1bf0, 0x01ff1bf0ull, 0x01fe5e14ull);

    // 6. 0x017f6710 (direct HLE)
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3df0u));
    t28_call_hle(c, hle_game_017f6710, 0x017f6710ull, 0x01fe5e24ull);

    // 7. 0x01e8b500 (direct HLE)
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3e00u));
    t28_call_hle(c, hle_game_01e8b500, 0x01e8b500ull, 0x01fe5e34ull);
#endif

    // 8. 0x0104a1d0 (ActorMgr::calc — direct HLE)
    c->x[0] = x20_act;
#if !defined(GAME_HOT_HLE_STANDALONE) && ACNH_DIAG_PROFILERS
    t28_call_hle(c, hle_game_0104a1d0, 0x0104a1d0ull, 0x0104a1d0ull);
    c->x[30] = 0x01fe5e3cull;
#else
    t28_call_hle(c, hle_game_0104a1d0, 0x0104a1d0ull, 0x01fe5e3cull);
#endif

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave O Arch 4 Cut C1: pre-evaluate Stage-1 shadow skip strictly AFTER Step #8
    // (ActorMgr::calc / camera update) and right BEFORE Step #9 (FieldMgr::calcPhase1),
    // so Step #9 FRC shadow-pass tile skipping observes the current frame's decision!
    acnh_perf_shadow_stage1_preeval(m);
#endif

    // 9. 0x015652a0 (FieldMgr::calcPhase1 — direct HLE)
    uint32_t x20_fld = m_ldp32(m, 0x042d1ba8u);
    c->x[0] = m_ld64(m, x20_fld);
    t28_call_hle(c, hle_game_015652a0, 0x015652a0ull, 0x01fe5e4cull);

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave O Arch 4 Cut C6 + Wave Q10-2 + Wave Q11 Cut #5a: Window B (Post-Step-#9): submit
    // Step #15 (0x0156feb0) to Core 2 when ACNHAudrenC2 is neither active nor imminent (< 1.0 ms),
    // or fallback to GX2-idle Core 0 (AcnhMsC0) when audren blocks Core 2!
    // Join strictly BEFORE Step #16a; SaveMgr Steps #16d/#16e/#17/#22 stay 100% Core-1-safe!
    uint64_t arg15 = m_ld64(m, m_ldp32(m, 0x042e43f0u));
    uint32_t win_b_core = 0u; // 0 = inline Core 1, 2 = AcnhMsC2, 1 = AcnhMsC0
    if (arg15 != 0ull && m_ld32(m, (uint32_t)arg15 + 0x10u) != 0u) {
        if (!t28_audren_busy_or_near() &&
            t12_c2_mainscene_submit_bg(t28_c2_win_b_step15, arg15, 0ull)) {
            win_b_core = 2u;
        } else if (!t28_gx2_heavy_island() &&
                   t12_c0_mainscene_submit_bg(t28_c2_win_b_step15, arg15, 0ull)) {
            win_b_core = 1u;
        }
    }
#endif

    // 10. 0x016415f0 (direct HLE)
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d4c98u));
    t28_call_hle(c, hle_game_016415f0, 0x016415f0ull, 0x01fe5e5cull);

    // 11. [[0x042d0de8]]->vtable[+0x40]() (direct HLE for 0x011978b0)
    {
        uint64_t obj = m_ld64(m, m_ldp32(m, 0x042d0de8u));
        uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x40u);
        c->x[0] = obj;
        if (fn == 0x011978b0ull) {
            t28_call_hle(c, hle_game_011978b0, fn, 0x01fe5e74ull);
        } else {
            t28_call(c, fn, 0x01fe5e74ull);
        }
    }

    // 12. 0x010b2540 (direct HLE)
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d1a40u));
    t28_call_hle(c, hle_game_010b2540, 0x010b2540ull, 0x01fe5e84ull);

    // 13. 0x0148c520 (direct HLE)
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d6f98u));
    t28_call_hle(c, hle_game_0148c520, 0x0148c520ull, 0x01fe5e94ull);

#ifndef GAME_HOT_HLE_STANDALONE
    {
        uint64_t fn14 = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x98u);

        // 14. x19->vtable[+0x98](x19)
        c->x[0] = x19;
        if (fn14 == 0x01fed850ull) {
            t28_call_hle(c, hle_game_01fed850, fn14, 0x01fe5ea4ull);
        } else if (fn14 != 0x01fe6300ull) {
            t28_call(c, fn14, 0x01fe5ea4ull);
        }

        if (win_b_core == 2u) {
#if ACNH_DIAG_PROFILERS
            c->x[30] = 0x0156feb0ull;
            t12_c2_mainscene_join();
            c->x[30] = 0x01fe5ea4ull;
#else
            t12_c2_mainscene_join();
#endif
        } else if (win_b_core == 1u) {
#if ACNH_DIAG_PROFILERS
            c->x[30] = 0x0156feb0ull;
            t12_c0_mainscene_join();
            c->x[30] = 0x01fe5ea4ull;
#else
            t12_c0_mainscene_join();
#endif
        } else {
            // 15. 0x0156feb0 (inline fallback)
            c->x[0] = arg15;
            t28_call_hle(c, hle_game_0156feb0, 0x0156feb0ull, 0x01fe5eb4ull);
        }
    }

    // 16a..16c. Strictly serial on Core 1 BEFORE Window A (EventFlowMgr may mutate world/actors)!
    if (w22 >= 2u) {
        t28_call_hle(c, hle_game_01f1dae0, 0x01f1dae0ull, 0x01fe5ec0ull);
        c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3d98u));
#if ACNH_PHASE_TIMERS
        const uint64_t ev_t0 = ph_on ? wiiu_time_ns() : 0ull;
#endif
        t28_call_hle(c, hle_game_014616d0, 0x014616d0ull, 0x01fe5ed0ull);
#if ACNH_PHASE_TIMERS
        if (ph_on) {
            acnh_phase_acc(ACNH_PH_EV_FLOW, wiiu_time_ns() - ev_t0);
        }
#endif
        t28_call_hle(c, hle_game_01f1db10, 0x01f1db10ull, 0x01fe5ed4ull);
    }

    // Wave Q9 + Wave Q10-2 + Wave Q11 Cut #1b/#5a Window A:
    //   1. Step #16d (0x01ca3460) & Step #16e (0x01b12d30 SaveMgr) stay strictly on Core 1!
    //   2. Dynamic GX2 gate (g_gx2_replaying | g_gx2_fifo_pending) replaces static 2.2 ms ban:
    //      when audren blocks Core 2, route Window A (#19+#20) to GX2-idle Core 0 (AcnhMsC0)
    //      instead of serializing on Core 1; when Core 2 takes Window A and Core 0 is GX2-idle,
    //      run Step #17 (0x021014c0) on Core 0 for full 3-way parallelism!
    //   3. Window A ALWAYS joins strictly inside MainScene::calc AFTER Step #22!
    if (w22 >= 2u) {
        // 16d. 0x01ca3460 — MUST run on AcnhMain (Core 1) before #17/#22: calls
        // 0x01ee9640 -> isMainThread() AND locks SaveMgr obj0->rwlock (shared with #17/#22!).
        c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3e18u));
        t28_call_hle(c, hle_game_01ca3460, 0x01ca3460ull, 0x01fe5ee4ull);
    }

    uint64_t arg19      = m_ld64(m, m_ldp32(m, 0x042d71a0u));
    uint64_t arg20      = m_ld64(m, x21_scene);
    uint32_t win_a_core = 0u; // 0 = inline Core 1, 2 = AcnhMsC2, 1 = AcnhMsC0
    if (!t28_audren_busy_or_near() &&
        t12_c2_mainscene_submit_bg(t28_c2_win_a_light, arg19, arg20)) {
        win_a_core = 2u;
    } else if (!t28_gx2_heavy_island() &&
               t12_c0_mainscene_submit_bg(t28_c2_win_a_light, arg19, arg20)) {
        win_a_core = 1u;
    }

    uint64_t arg17    = m_ld64(m, m_ldp32(m, 0x042d5028u));
    bool     win_a_c0 = false;
    if (win_a_core != 1u && !t28_gx2_heavy_island() && (w22 >= 2u || win_a_core == 0u)) {
        win_a_c0 = t12_c0_mainscene_submit_bg(t28_c0_win_a_step17, arg17, 0ull);
    }

    if (w22 >= 2u) {
        // 16e. 0x01b12d30 (HEAVY — stays on 2 MiB L2 Core 1!)
        c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0f28u));
        t28_call_hle(c, hle_game_01b12d30, 0x01b12d30ull, 0x01fe5ef4ull);
    }

    if (!win_a_c0) {
        // 17. 0x021014c0 (inline fallback on Core 1)
        c->x[0] = arg17;
        t28_call_hle(c, hle_game_021014c0, 0x021014c0ull, 0x01fe5f04ull);
    }

    // 18. 0x010cf220 (direct HLE — noop)
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d2a60u));
    t28_call_hle(c, hle_game_010cf220, 0x010cf220ull, 0x01fe5f14ull);

    if (win_a_core == 0u) {
        // 19. Optional 0x01851d00 (inline fallback)
        if (arg19 != 0ull) {
            c->x[0] = arg19;
            t28_call_hle(c, hle_game_01851d00, 0x01851d00ull, 0x01fe5f28ull);
        }

        // 20. 0x01794dc0 (SceneMgr::postTick32 — inline fallback)
        c->x[0] = arg20;
        t28_call_hle(c, hle_game_01794dc0, 0x01794dc0ull, 0x01fe5f30ull);
    }

    if (win_a_c0) {
#if ACNH_DIAG_PROFILERS
        c->x[30] = 0x021014c0ull;
        t12_c0_mainscene_join();
        c->x[30] = 0x01fe5f14ull;
#else
        t12_c0_mainscene_join();
#endif
    }

    // 21. 0x015652f0 (direct HLE — MUST precede #22 on Core 1; clears layer+0x184 on fld layers)
    c->x[0] = m_ld64(m, x20_fld);
    t28_call_hle(c, hle_game_015652f0, 0x015652f0ull, 0x01fe5f38ull);

    // 22. Tail-call 0x0152fef0(fld + 0x3d18) — direct HLE
    c->x[0]  = m_ld64(m, x20_fld) + 0x3d18ull;
    c->x[30] = saved_lr;
    t28_tailcall_hle(c, hle_game_0152fef0, 0x0152fef0ull);

    if (win_a_core == 2u) {
#if ACNH_DIAG_PROFILERS
        c->x[30] = 0x01794dc0ull;
        t12_c2_mainscene_join();
        c->x[30] = saved_lr;
#else
        t12_c2_mainscene_join();
#endif
    } else if (win_a_core == 1u) {
#if ACNH_DIAG_PROFILERS
        c->x[30] = 0x01794dc0ull;
        t12_c0_mainscene_join();
        c->x[30] = saved_lr;
#else
        t12_c0_mainscene_join();
#endif
    }
#else
    // 14. x19->vtable[+0x98](x19) (direct HLE for MainScene 0x01fed850)
    {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x98u);
        c->x[0] = x19;
        if (fn == 0x01fed850ull) {
            t28_call_hle(c, hle_game_01fed850, fn, 0x01fe5ea4ull);
        } else {
            t28_call(c, fn, 0x01fe5ea4ull);
        }
    }

    // 15. 0x0156feb0 (direct HLE)
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042e43f0u));
    t28_call_hle(c, hle_game_0156feb0, 0x0156feb0ull, 0x01fe5eb4ull);

    // 16. Conditional block when (uint32_t)([act+0x5d0] - 3) >= 2
    if (w22 >= 2u) {
        t28_call_hle(c, hle_game_01f1dae0, 0x01f1dae0ull, 0x01fe5ec0ull);
        c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3d98u));
        t28_call_hle(c, hle_game_014616d0, 0x014616d0ull, 0x01fe5ed0ull);
        t28_call_hle(c, hle_game_01f1db10, 0x01f1db10ull, 0x01fe5ed4ull);
        c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3e18u));
        t28_call_hle(c, hle_game_01ca3460, 0x01ca3460ull, 0x01fe5ee4ull);
        c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0f28u));
        t28_call_hle(c, hle_game_01b12d30, 0x01b12d30ull, 0x01fe5ef4ull);
    }

    // 17. 0x021014c0 (direct HLE)
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d5028u));
    t28_call_hle(c, hle_game_021014c0, 0x021014c0ull, 0x01fe5f04ull);

    // 18. 0x010cf220 (direct HLE)
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d2a60u));
    t28_call_hle(c, hle_game_010cf220, 0x010cf220ull, 0x01fe5f14ull);

    // 19. Optional 0x01851d00 (direct HLE)
    {
        uint64_t opt = m_ld64(m, m_ldp32(m, 0x042d71a0u));
        if (opt != 0ull) {
            c->x[0] = opt;
            t28_call_hle(c, hle_game_01851d00, 0x01851d00ull, 0x01fe5f28ull);
        }
    }

    // 20. 0x01794dc0 (SceneMgr::postTick32 — direct HLE)
    c->x[0] = m_ld64(m, x21_scene);
    t28_call_hle(c, hle_game_01794dc0, 0x01794dc0ull, 0x01fe5f30ull);

    // 21. 0x015652f0 (direct HLE)
    c->x[0] = m_ld64(m, x20_fld);
    t28_call_hle(c, hle_game_015652f0, 0x015652f0ull, 0x01fe5f38ull);

    // 22. Tail-call 0x0152fef0(fld + 0x3d18) — direct HLE
    c->x[0]  = m_ld64(m, x20_fld) + 0x3d18ull;
    c->x[30] = saved_lr;
    t28_tailcall_hle(c, hle_game_0152fef0, 0x0152fef0ull);
#endif
#if !defined(GAME_HOT_HLE_STANDALONE) && ACNH_PHASE_TIMERS
    if (ph_on) {
        acnh_phase_acc(ACNH_PH_MAIN_CALC, wiiu_time_ns() - ph_t0);
    }
#endif
}

// ============================================================================
// 2. 0x02ae7b00: gsys::Model::setFlag258 (2 insns, pure leaf, 0.68% self)
// ============================================================================
ACNH_HOT void hle_game_02ae7b00(Cpu *c) {
    m_st8(c->mem, (uint32_t)c->x[0] + 0x258u, (uint8_t)c->x[1]);
}

// ============================================================================
// 3. 0x010317d0: ClothComponent::getParam10 (6 insns, pure leaf, 0.89% self)
// ============================================================================
ACNH_HOT void hle_game_010317d0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t p = m_ld64(m, (uint32_t)c->x[0] + 0x288u);
    c->x[0] = (p != 0ull) ? (uint64_t)m_ld32(m, (uint32_t)p + 0x10u) : 0ull;
}

// ============================================================================
// 4. 0x01044c70: ModelComponent::vfn_1b8 (35 insns, 4.41% incl)
//    vtable[+0x1c0] goes via guest_call so acnh_perf_hooks (0x01044d00)
//    continues to intercept ModelComponent::syncTransform; tail-calls
//    hle_game_02ab7f90 directly!
// ============================================================================
#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q11: Tier-A static outdoor decorative prop ActorProfileId mask (exact match to
// acnh_perf_hooks.c k_actor_tier_a_mask: trees, rocks, buildings/structures, field props —
// strictly excludes ALL Player, Villager/NPC, Door, Camera, EventFlow, UI, Demo, Managers!).
static const uint32_t k_t28_tier_a_prop_mask[5] = {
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
#endif

ACNH_HOT void hle_game_01044c70(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint32_t x19_32   = (uint32_t)x19;

    uint64_t owner = m_ld64(m, x19_32 + 0x48u);
    uint64_t x20   = m_ld64(m, (uint32_t)owner + 0x68u);
    if (x20 != 0ull && m_ld32(m, x19_32 + 0x170u) != 0xffffffffu) {
        uint64_t fn_e0 = m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0xe0u);
        // NSO-verified 2-insn leaf 0x010262f0 (`mov w0, #1; ret`): skips fn_e8 directly!
        if (__builtin_expect(fn_e0 != 0x010262f0ull, 0)) {
            c->x[0] = x20;
            t28_call(c, fn_e0, 0x01044ca8ull);
            if ((uint32_t)c->x[0] != 1u) {
                uint64_t fn_e8 = m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0xe8u);
                c->x[0] = x20;
                c->x[1] = (uint64_t)m_ld32(m, x19_32 + 0x170u);
                t28_call(c, fn_e8, 0x01044cc4ull);
                x20 = c->x[0];
            }
        }
    }

    uint64_t fn_1c0 = m_ld64(m, m_ldp32(m, x19_32) + 0x1c0u);
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q11: Expand 0-ULP Phase-0 0x02ab7f90 (Model::calc bounding-sphere update) skip
    // to strictly static Tier-A trees/rocks/buildings whose transform+scale are bit-identical
    // across fn_1c0, have 0 skeletal animation layers, standard/null ModelCallback, and whose
    // units already completed prior-frame bounds calculation ([unit+0x2e0]&2 == 0).
    // NEVER skips doors, players, NPCs, critters, moving props, or skeletal-animated models!
    int      static_pre_ok = 0;
    uint64_t mdl_pre       = m_ld64(m, x19_32 + 0x8a8u);
    uint32_t pre_ucnt      = 0u;
    uint32_t pre_units[8];
    uint8_t  pre_xf[72];
    if (mdl_pre != 0ull && x20 != 0ull &&
        t28_va_ok(owner, 0x264ull) && t28_va_ok(x20, 0x2d0ull) && t28_va_ok(mdl_pre, 0x284ull)) {
        uint32_t own32 = (uint32_t)owner;
        uint32_t pid   = m_ld32(m, own32 + 0x15cu);
        if (pid < 158u &&
            (k_t28_tier_a_prop_mask[pid >> 5] & (1u << (pid & 31u))) != 0u &&
            m_ld32(m, own32 + 0x150u) == 1u &&
            (m_ld32(m, own32 + 0x248u) & 0x3882u) == 0u &&
            m_ldf32(m, (uint32_t)x20 + 0x290u) == 0.0f &&
            m_ld8(m, (uint32_t)x20 + 0x2c8u) == 0u) {
            uint32_t m32 = (uint32_t)mdl_pre;
            if ((m_ld8(m, m32 + 0x280u) & 1u) == 0u) {
                uint64_t cb  = m_ld64(m, m32 + 0x58u);
                int cb_ok    = (cb == 0ull);
                if (!cb_ok && t28_va_ok(cb, 8ull)) {
                    uint64_t cvt = m_ld64(m, (uint32_t)cb);
                    cb_ok = (cvt == 0x0415a640ull || cvt == 0x0415a4a0ull || cvt == 0x040225f0ull);
                }
                uint64_t am  = m_ld64(m, m32 + 0x50u);
                int am_ok    = (am == 0ull) ||
                               (t28_va_ok(am, 0x90ull) && (int32_t)m_ld32(m, (uint32_t)am + 0x80u) <= 0);
                uint32_t uc  = m_ld32(m, m32 + 0x40u);
                if (cb_ok && am_ok && uc >= 1u && uc <= 8u) {
                    uint64_t uarr = m_ld64(m, m32 + 0x48u);
                    if (t28_va_ok(uarr, (uint64_t)uc << 3)) {
                        int units_ok = 1;
                        for (uint32_t ui = 0u; ui < uc; ui++) {
                            uint64_t slot = m_ld64(m, (uint32_t)uarr + (ui << 3));
                            if (!t28_va_ok(slot, 8ull)) { units_ok = 0; break; }
                            uint64_t uobj = m_ld64(m, (uint32_t)slot);
                            if (!t28_va_ok(uobj, 0x2e4ull)) { units_ok = 0; break; }
                            uint32_t u32  = (uint32_t)uobj;
                            if ((m_ld8(m, u32 + 0x2e0u) & 2u) != 0u) { units_ok = 0; break; }
                            uint64_t uvt  = m_ld64(m, u32);
                            if (!t28_va_ok(uvt, 0x2c8ull) ||
                                m_ld64(m, (uint32_t)uvt + 0x260u) != 0x02ad8350ull ||
                                m_ld64(m, (uint32_t)uvt + 0x2c0u) != 0x02ad9310ull) {
                                units_ok = 0;
                                break;
                            }
                            pre_units[ui] = u32;
                        }
                        if (units_ok) {
                            memcpy(pre_xf, m + m32 + 0x238u, sizeof(pre_xf));
                            pre_ucnt      = uc;
                            static_pre_ok = 1;
                        }
                    }
                }
            }
        }
    }
#endif

    c->x[0] = x19;
    c->x[1] = x20;
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(fn_1c0 == 0x01044d00ull, 1)) {
        t28_call_hle(c, hle_perf_model_sync_transform, 0x01044d00ull, 0x01044cdcull);
        // Wave N Arch 4 Cut 3: 0-ULP bit-exact Phase-0 skip of 0x02ab7f90 (gsys::Model::calc)
        // when ModelComponent::syncTransform hit the Tier-1 static unchanged path!
        if (acnh_perf_last_msync_was_t1_static(x19_32)) {
            c->x[30] = saved_lr;
            return;
        }
    } else if (fn_1c0 == 0x017cbe60ull) {
        // Wave O Arch 2 Cut 5: direct-call AttachModelComp::syncTransform (0x017cbe60) and
        // skip redundant Phase-0 0x02ab7f90 (+ 0x02ab6310) when parent Villager/Player is
        // stationary and hle_game_017cbe60 latched acnh_perf_mark_attach_model_static(x19)!
        t28_call_hle(c, hle_game_017cbe60, 0x017cbe60ull, 0x01044cdcull);
        if (acnh_perf_last_msync_was_t1_static(x19_32)) {
            c->x[30] = saved_lr;
            return;
        }
    } else {
        t28_call(c, fn_1c0, 0x01044cdcull);
    }
#else
    t28_call(c, fn_1c0, 0x01044cdcull);
#endif

    uint64_t mdl = m_ld64(m, x19_32 + 0x8a8u);
    c->x[0]  = mdl;
    c->x[30] = saved_lr;
    if (mdl != 0ull) {
#ifndef GAME_HOT_HLE_STANDALONE
        uint32_t m32 = (uint32_t)mdl;
        if (m_ld32(m, m32 + 0x40u) == 0u) {
            return;
        }
        if (static_pre_ok && mdl == mdl_pre &&
            (m_ld8(m, m32 + 0x280u) & 1u) == 0u &&
            m_ld32(m, m32 + 0x40u) == pre_ucnt &&
            memcmp(m + m32 + 0x238u, pre_xf, sizeof(pre_xf)) == 0) {
            for (uint32_t ui = 0u; ui < pre_ucnt; ui++) {
                uint8_t fl = m_ld8(m, pre_units[ui] + 0x2e0u);
                if ((fl & 2u) != 0u) {
                    m_st8(m, pre_units[ui] + 0x2e0u, (uint8_t)(fl & ~2u));
                }
            }
            return;
        }
#endif
        t28_tailcall_hle(c, hle_game_02ab7f90, 0x02ab7f90ull);
    }
}

// ============================================================================
// 5. 0x01f41b80: LockGuard::unlockPair (16 insns, 0.65% PC)
// ============================================================================
ACNH_HOT void hle_game_01f41b80(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint32_t x19_32   = (uint32_t)x19;

    if (m_ld64(m, x19_32) != 0ull) {
        uint64_t second = m_ld64(m, x19_32 + 8u);
        c->x[0] = second;
        if (second != 0ull) {
            t28_call_hle(c, hle_game_02669bd0, 0x02669bd0ull, 0x01f41ba4ull);
            c->x[0]  = m_ld64(m, x19_32);
            c->x[30] = saved_lr;
            t28_tailcall_hle(c, hle_game_02669bd0, 0x02669bd0ull);
            return;
        }
    }
    c->x[30] = saved_lr;
}

// ============================================================================
// 6. 0x01047660: Frustum::isSphereInside (94 insns, pure FP leaf, 0.35% PC)
//    Exact ARM64 FP evaluation order & NaN branch semantics.
// ============================================================================
#ifdef __WIIU__
ACNH_ALWAYS_INLINE float t28_ps_frustum_plane_d(const uint8_t *m, uint32_t n_va, uint32_t d_va,
                                                const T28PsVec4 *vv) {
    T28PsVec4 pn;
    pn.u[0] = le_ld32(m + n_va + 0u);
    pn.u[1] = le_ld32(m + n_va + 4u);
    pn.u[2] = le_ld32(m + n_va + 8u);
    pn.u[3] = le_ld32(m + d_va);
    float out;
    double v0, v1, n0, n1, t0, t1, dv;
    __asm__ volatile(
        "psq_l      %[v0],  0(%[vp]), 0, 0\n\t"
        "psq_l      %[v1],  8(%[vp]), 0, 0\n\t"
        "psq_l      %[n0],  0(%[np]), 0, 0\n\t"
        "psq_l      %[n1],  8(%[np]), 0, 0\n\t"
        "ps_mul     %[t0],  %[v0], %[n0]\n\t"
        "ps_mul     %[t1],  %[v1], %[n1]\n\t"
        "ps_sum0    %[t0],  %[t0], %[t0], %[t0]\n\t"
        "ps_add     %[t0],  %[t0], %[t1]\n\t"
        "ps_merge11 %[dv],  %[n1], %[n1]\n\t"
        "ps_sub     %[out], %[t0], %[dv]\n\t"
        : [out] "=&f"(out), [v0] "=&f"(v0), [v1] "=&f"(v1),
          [n0] "=&f"(n0), [n1] "=&f"(n1), [t0] "=&f"(t0), [t1] "=&f"(t1),
          [dv] "=&f"(dv)
        : [vp] "b"(vv), [np] "b"(&pn), "m"(*vv), "m"(pn)
    );
    return out;
}
#endif

ACNH_HOT void hle_game_01047660(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t fr  = (uint32_t)c->x[0];
    uint32_t pos = (uint32_t)c->x[1];
    float s0 = v_get_f32(c, 0);

#ifdef __WIIU__
    T28PsVec4 pv, r2;
    pv.u[0] = le_ld32(m + pos + 0u);
    pv.u[1] = le_ld32(m + pos + 4u);
    pv.u[2] = le_ld32(m + pos + 8u);
    pv.u[3] = 0u;
    t28_ps_stage_in4(m, fr + 0x20u, &r2);

    float s1;
    {
        double p0, p1, a0, a1, t0, t1, wv;
        __asm__ volatile(
            "psq_l      %[p0], 0(%[pp]), 0, 0\n\t"
            "psq_l      %[p1], 8(%[pp]), 0, 0\n\t"
            "psq_l      %[a0], 0(%[rp]), 0, 0\n\t"
            "psq_l      %[a1], 8(%[rp]), 0, 0\n\t"
            "ps_mul     %[t0], %[a0], %[p0]\n\t"
            "ps_mul     %[t1], %[a1], %[p1]\n\t"
            "ps_sum0    %[t0], %[t0], %[t0], %[t0]\n\t"
            "ps_add     %[t0], %[t0], %[t1]\n\t"
            "ps_merge11 %[wv], %[a1], %[a1]\n\t"
            "ps_add     %[vz], %[wv], %[t0]\n\t"
            : [vz] "=&f"(s1), [p0] "=&f"(p0), [p1] "=&f"(p1),
              [a0] "=&f"(a0), [a1] "=&f"(a1), [t0] "=&f"(t0), [t1] "=&f"(t1),
              [wv] "=&f"(wv)
            : [pp] "b"(&pv), [rp] "b"(&r2), "m"(pv), "m"(r2)
        );
    }

    // Near plane: returns 0 iff (near - r) > -vz
    float s6 = m_ldf32(m, fr + 0xe0u) - s0;
    float s2 = t28_fneg_f32(s1);
    if (s6 > s2) {
        c->x[0] = 0ull;
        return;
    }

    // Far plane: returns 0 iff far < (-vz - r)
    s6 = m_ldf32(m, fr + 0xe4u);
    s2 = s2 - s0;
    if (s6 < s2) {
        c->x[0] = 0ull;
        return;
    }

    T28PsVec4 r0, r1, vv;
    t28_ps_stage_in4(m, fr + 0x00u, &r0);
    t28_ps_stage_in4(m, fr + 0x10u, &r1);
    float vx, vy;
    {
        double p0, p1, a0, a1, t0, t1, wv;
        __asm__ volatile(
            "psq_l      %[p0], 0(%[pp]),  0, 0\n\t"
            "psq_l      %[p1], 8(%[pp]),  0, 0\n\t"
            "psq_l      %[a0], 0(%[r0p]), 0, 0\n\t"
            "psq_l      %[a1], 8(%[r0p]), 0, 0\n\t"
            "ps_mul     %[t0], %[a0], %[p0]\n\t"
            "ps_mul     %[t1], %[a1], %[p1]\n\t"
            "ps_sum0    %[t0], %[t0], %[t0], %[t0]\n\t"
            "ps_add     %[t0], %[t0], %[t1]\n\t"
            "ps_merge11 %[wv], %[a1], %[a1]\n\t"
            "ps_add     %[vx], %[wv], %[t0]\n\t"
            "psq_l      %[a0], 0(%[r1p]), 0, 0\n\t"
            "psq_l      %[a1], 8(%[r1p]), 0, 0\n\t"
            "ps_mul     %[t0], %[a0], %[p0]\n\t"
            "ps_mul     %[t1], %[a1], %[p1]\n\t"
            "ps_sum0    %[t0], %[t0], %[t0], %[t0]\n\t"
            "ps_add     %[t0], %[t0], %[t1]\n\t"
            "ps_merge11 %[wv], %[a1], %[a1]\n\t"
            "ps_add     %[vy], %[wv], %[t0]\n\t"
            : [vx] "=&f"(vx), [vy] "=&f"(vy), [p0] "=&f"(p0), [p1] "=&f"(p1),
              [a0] "=&f"(a0), [a1] "=&f"(a1), [t0] "=&f"(t0), [t1] "=&f"(t1),
              [wv] "=&f"(wv)
            : [pp] "b"(&pv), [r0p] "b"(&r0), [r1p] "b"(&r1),
              "m"(pv), "m"(r0), "m"(r1)
        );
    }
    vv.f[0] = vx;
    vv.f[1] = vy;
    vv.f[2] = s1;
    vv.f[3] = 0.0f;

    if (!(t28_ps_frustum_plane_d(m, fr + 0x104u, fr + 0x134u, &vv) < s0)) {
        c->x[0] = 0ull;
        return;
    }
    if (!(t28_ps_frustum_plane_d(m, fr + 0x110u, fr + 0x138u, &vv) < s0)) {
        c->x[0] = 0ull;
        return;
    }
    if (!(t28_ps_frustum_plane_d(m, fr + 0x11cu, fr + 0x13cu, &vv) < s0)) {
        c->x[0] = 0ull;
        return;
    }
    c->x[0] = (t28_ps_frustum_plane_d(m, fr + 0x128u, fr + 0x140u, &vv) < s0) ? 1ull : 0ull;
#else
    float s4 = m_ldf32(m, pos + 0u);
    float s5 = m_ldf32(m, pos + 4u);
    float s3 = m_ldf32(m, pos + 8u);

    // View-space Z
    float s1 = m_ldf32(m, fr + 0x20u) * s4;
    float s2 = m_ldf32(m, fr + 0x24u) * s5;
    s1 = s1 + s2;
    s2 = m_ldf32(m, fr + 0x28u) * s3;
    s1 = s1 + s2;
    s1 = m_ldf32(m, fr + 0x2cu) + s1;

    // Near plane: fcmp (near - r), -vz; b.le next -> returns 0 iff (near - r) > -vz
    float s6 = m_ldf32(m, fr + 0xe0u) - s0;
    s2 = t28_fneg_f32(s1);
    if (s6 > s2) {
        c->x[0] = 0ull;
        return;
    }

    // Far plane: fcmp far, (-vz - r); b.pl next -> returns 0 iff far < (-vz - r)
    s6 = m_ldf32(m, fr + 0xe4u);
    s2 = s2 - s0;
    if (s6 < s2) {
        c->x[0] = 0ull;
        return;
    }

    // View-space X
    float vx = m_ldf32(m, fr + 0x00u) * s4 + m_ldf32(m, fr + 0x04u) * s5;
    vx = vx + m_ldf32(m, fr + 0x08u) * s3;
    vx = m_ldf32(m, fr + 0x0cu) + vx;

    // View-space Y
    float vy = m_ldf32(m, fr + 0x10u) * s4 + m_ldf32(m, fr + 0x14u) * s5;
    vy = vy + m_ldf32(m, fr + 0x18u) * s3;
    vy = m_ldf32(m, fr + 0x1cu) + vy;

    // Plane 0: b.pl ret0 -> returns 0 iff !(d < s0)
    float d0 = ((vx * m_ldf32(m, fr + 0x104u)) + (vy * m_ldf32(m, fr + 0x108u)))
               + (s1 * m_ldf32(m, fr + 0x10cu));
    d0 = d0 - m_ldf32(m, fr + 0x134u);
    if (!(d0 < s0)) {
        c->x[0] = 0ull;
        return;
    }

    // Plane 1
    float d1 = ((vx * m_ldf32(m, fr + 0x110u)) + (vy * m_ldf32(m, fr + 0x114u)))
               + (s1 * m_ldf32(m, fr + 0x118u));
    d1 = d1 - m_ldf32(m, fr + 0x138u);
    if (!(d1 < s0)) {
        c->x[0] = 0ull;
        return;
    }

    // Plane 2
    float d2 = ((vx * m_ldf32(m, fr + 0x11cu)) + (vy * m_ldf32(m, fr + 0x120u)))
               + (s1 * m_ldf32(m, fr + 0x124u));
    d2 = d2 - m_ldf32(m, fr + 0x13cu);
    if (!(d2 < s0)) {
        c->x[0] = 0ull;
        return;
    }

    // Plane 3: cset w0, mi -> 1 iff d3 < s0
    float d3 = ((vx * m_ldf32(m, fr + 0x128u)) + (vy * m_ldf32(m, fr + 0x12cu)))
               + (s1 * m_ldf32(m, fr + 0x130u));
    d3 = d3 - m_ldf32(m, fr + 0x140u);
    c->x[0] = (d3 < s0) ? 1ull : 0ull;
#endif
}

// ============================================================================
// 7. 0x0149a930: FieldObj::updateTimerAndDrift (94 insns, 0.74% self)
// ============================================================================
ACNH_HOT void hle_game_0149a930(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint32_t x19_32   = (uint32_t)x19;

    int32_t cnt = (int32_t)(int8_t)m_ld8(m, x19_32 + 0xdau) - 1;
    if (cnt >= 0) {
        m_st8(m, x19_32 + 0xdau, (uint8_t)cnt);
        if (m_ld8(m, x19_32 + 0xdbu) != 0u) {
            uint32_t x20_slot = m_ldp32(m, 0x042d3e60u);
            uint32_t mgr      = m_ldp32(m, x20_slot);
            uint64_t fn0      = m_ld64(m, m_ldp32(m, mgr + 0x1b8u) + 0xf0u);
            c->x[0] = (uint64_t)(mgr + 0x1b8u);
            t28_call(c, fn0, 0x0149a978ull);

            float s8 = u32_to_f32(0x4b360b61u); // 11930465.0f (0x039d6388)
            float s0 = m_ldf32(m, (uint32_t)c->x[0]);
            uint32_t r98 = m_ld32(m, x19_32 + 0x98u);
            uint32_t d98 = (uint32_t)(uint64_t)t28_fcvtzs_i64(s0 * s8);
            m_st32(m, x19_32 + 0x98u, r98 + d98);

            mgr = m_ldp32(m, x20_slot);
            uint64_t fn1 = m_ld64(m, m_ldp32(m, mgr + 0x1e8u) + 0xf0u);
            c->x[0] = (uint64_t)(mgr + 0x1e8u);
            t28_call(c, fn1, 0x0149a9acull);

            s0 = m_ldf32(m, (uint32_t)c->x[0]);
            float s1 = m_ldf32(m, x19_32 + 0x88u);
            float s2 = m_ldf32(m, x19_32 + 0x8cu);
            float s3 = m_ldf32(m, x19_32 + 0x90u);
            float s4 = m_ldf32(m, x19_32 + 0x94u);
            float s7 = s0 * s8;
            s1 = s1 + s4;
            float bc  = m_ldf32(m, x19_32 + 0xbcu);
            float p80 = m_ldf32(m, x19_32 + 0x80u);
            float p84 = m_ldf32(m, x19_32 + 0x84u);
            uint32_t da0 = (uint32_t)(uint64_t)t28_fcvtzs_i64(s7);
            if (s2 > 0.0f) {
                da0 = 0u - da0;
            }
            m_stf32(m, x19_32 + 0x80u, s2 + p80);
            m_stf32(m, x19_32 + 0x90u, s3 - bc);
            m_stf32(m, x19_32 + 0x84u, p84 + s3);
            m_stf32(m, x19_32 + 0x88u, s1);
            m_st32(m, x19_32 + 0xa0u, m_ld32(m, x19_32 + 0xa0u) + da0);

            c->x[0]  = x19;
            c->x[30] = saved_lr;
            t28_tailcall_hle(c, hle_game_01494960, 0x01494960ull);
            return;
        }
        c->x[30] = saved_lr;
        return;
    }

    if (m_ld8(m, x19_32 + 0xdbu) != 0u) {
        uint64_t fl = m_ld64(m, x19_32 + 0xd0u);
        m_st64(m, x19_32 + 0xd0u, fl | 0x2028ull);
        if ((fl & 0x10ull) != 0ull) {
            c->x[0] = (uint64_t)m_ld32(m, x19_32 + 0xccu);
            c->x[1] = (uint64_t)m_ld8(m, x19_32 + 0xdeu);
            c->x[2] = 0xffffffffull;
            t28_call(c, 0x01d8ae30ull, 0x0149aa38ull);
            m_st64(m, x19_32 + 0xd0u, m_ld64(m, x19_32 + 0xd0u) & ~0x10ull);
        }
        uint32_t g = m_ld32(m, m_ldp32(m, 0x042d1430u));
        m_st32(m, x19_32 + 0x98u, g);
        m_st32(m, x19_32 + 0x9cu, g);
    } else {
        m_st8(m, x19_32 + 0xdbu, 1u);
        uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d3e60u));
        uint64_t fn  = m_ld64(m, m_ldp32(m, mgr + 0xf8u) + 0xf0u);
        c->x[0] = (uint64_t)(mgr + 0xf8u);
        t28_call(c, fn, 0x0149aa84ull);
        m_st8(m, x19_32 + 0xdau, (uint8_t)m_ld32(m, (uint32_t)c->x[0]));
        m_st64(m, x19_32 + 0xd0u, m_ld64(m, x19_32 + 0xd0u) | 0x4000ull);
    }
    c->x[30] = saved_lr;
}

// ============================================================================
// 8. 0x011889b0: FieldGrid::queryRegion (72 insns, 0.30% self)
//    Direct C call to hle_game_015685d0; inlines all 8 iterator/ctor/dtor
//    leaves (0x0152ba70, 0x0152b260, 0x0152c950, 0x0152b3a0, 0x0152c960,
//    0x0152c970, 0x0152c9b0, 0x0152c9e0, 0x0152c0e0)!
// ============================================================================
ACNH_HOT void hle_game_011889b0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t x20      = c->x[0];
    uint64_t x19      = c->x[1];

    uint32_t sp = (uint32_t)(saved_sp - 0xc0ull);
    c->sp = (uint64_t)sp;

    uint64_t vtbl_378 = m_ld64(m, 0x042e4378u) + 0x10ull;
    uint64_t vtbl_368 = m_ld64(m, 0x042e4368u) + 0x10ull;

    // Inlined 0x0152ba70(sp + 0x48) -> 2x 0x0152b260
    uint32_t range_va = sp + 0x48u;
    uint32_t min_va   = sp + 0x50u;
    uint32_t max_va   = sp + 0x60u;
    m_st64(m, range_va,     vtbl_378);
    m_st64(m, min_va,       vtbl_368);
    m_st64(m, min_va + 8u,  0ull);
    m_st64(m, max_va,       vtbl_368);
    m_st64(m, max_va + 8u,  0ull);

    // 0x015685d0(x20, sp + 0x48) — direct HLE
    c->x[0] = x20;
    c->x[1] = (uint64_t)range_va;
    t28_call_hle(c, hle_game_015685d0, 0x015685d0ull, 0x011889e4ull);

    int32_t min_x = (int32_t)m_ld32(m, min_va + 8u);
    int32_t min_z = (int32_t)m_ld32(m, min_va + 0xcu);
    int32_t max_x = (int32_t)m_ld32(m, max_va + 8u);
    int32_t max_z = (int32_t)m_ld32(m, max_va + 0xcu);

    // Inlined 0x0152c950(sp+0x28, min, max, min) & 0x0152c950(sp+0x70, min, max, max) + 0x0152c970
    uint32_t it_va = sp + 0x28u;
    m_st64(m, it_va + 0x00u, (uint64_t)min_va);
    m_st64(m, it_va + 0x08u, (uint64_t)max_va);
    m_st64(m, it_va + 0x10u, vtbl_368);

    int32_t cur_x = min_x;
    int32_t cur_z = min_z;
    // end = advance(max) -> since max_x >= max_x, end = (min_x, max_z + 1)
    int32_t end_x = min_x;
    int32_t end_z = (int32_t)((uint32_t)max_z + 1u);

    uint32_t acc = 0u;
    uint32_t mgr_slot = m_ldp32(m, 0x042d0de8u);
    while (cur_x != end_x || cur_z != end_z) {
        m_st32(m, it_va + 0x18u, (uint32_t)cur_x);
        m_st32(m, it_va + 0x1cu, (uint32_t)cur_z);
        uint64_t mgr = m_ld64(m, mgr_slot);
        if (mgr != 0ull && m_ld64(m, (uint32_t)mgr + 0xa0u) != 0ull) {
            c->x[0] = mgr + 0x28ull;
            c->x[1] = (uint64_t)(it_va + 0x10u);
            c->x[2] = x19;
            t28_call_hle(c, hle_game_01163370, 0x01163370ull, 0x01188a84ull);
            acc |= (uint32_t)c->x[0];
        }
        // Re-read in case 0x01163370 modified cur_x/cur_z (purely read-only in practice, safe either way)
        cur_x = (int32_t)m_ld32(m, it_va + 0x18u);
        cur_z = (int32_t)m_ld32(m, it_va + 0x1cu);
        if (cur_x < max_x) {
            cur_x = (int32_t)((uint32_t)cur_x + 1u);
        } else {
            cur_x = min_x;
            cur_z = (int32_t)((uint32_t)cur_z + 1u);
        }
    }

    c->x[0]  = (uint64_t)(acc & 1u);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 9. 0x01175600: FieldCol::queryEdgeWall2 (184 insns, 0.57% self)
//    Inlines 0x0152b4c0 (grid->world * 5.0f) & 0x01186c60 (==8 || ==0x1c);
//    direct C call to hle_game_01176b10.
// ============================================================================
ACNH_HOT void hle_game_01175600(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];

    uint32_t x21 = (uint32_t)c->x[0];
    uint64_t x19 = c->x[1];
    uint32_t x20 = (uint32_t)c->x[2];
    uint32_t x22 = (uint32_t)c->x[3];
    uint32_t x4  = (uint32_t)c->x[4];
    uint32_t w5  = (uint32_t)c->x[5];
    uint32_t w6  = (uint32_t)c->x[6];

    uint32_t sp = (uint32_t)(saved_sp - 0xa0ull);
    c->sp = (uint64_t)sp;

    // 0x01175618..0x01175658: switch on w5 (1..4 via jtbl @0x039ee428, default -> 0x01175754)
    uint32_t w23 = 3u;
    int do_branch_774 = 0;
    int do_branch_6b8 = 0;

    if (w5 == 1u) {
        w23 = 3u;
        do_branch_6b8 = 1;
    } else if (w5 == 2u) {
        w23 = 2u;
        do_branch_6b8 = 1;
    } else if (w5 == 3u) {
        w23 = 5u;
        do_branch_6b8 = 1;
    } else if (w5 == 4u) {
        // 0x0117565c..0x011756b4
        float s2 = m_ldf32(m, x20 + 4u);
        float s3 = m_ldf32(m, x20 + 8u);
        float s1 = m_ldf32(m, x22 + 4u);
        float s0 = m_ldf32(m, x22 + 8u);
        s0 = s0 - s2;
        s1 = s1 - s3;
        // fcmp s0, 1.25; fccmp s1, 1.25, #0, le; b.gt 0x1175774
        // Taken iff (s0 > 1.25f) || (!(s0 > 1.25f) && (s1 > 1.25f))
        // Note: on NaN for s0: fcmp sets Z=0,N=0,C=1,V=1 -> le (Z==1||N!=V) is TRUE -> checks s1 > 1.25f!
        if ((s0 > 1.25f) || (s1 > 1.25f)) {
            do_branch_774 = 1;
        } else {
            float s4 = m_ldf32(m, x20 + 0u);
            float mn1 = (s4 < s3) ? s4 : s3;
            float mx1 = (s4 > s3) ? s4 : s3;
            float mn2 = (s2 < s3) ? s2 : s3;
            float mx2 = (s2 > s3) ? s2 : s3;
            float mn  = (s4 < s2) ? mn1 : mn2;
            float mx  = (s4 > s2) ? mx1 : mx2;
            float diff = mx - mn;
            float lim  = m_ldf32(m, x21 + 0x28u);
            // fcmp diff, lim; b.mi 0x1175890
            if (diff < lim) {
                // 0x01175890: fcmp s1, -1.25; fccmp s0, -1.25, #8(N=1), pl; cinc w23, #1, pl
                // If s1 < -1.25 -> N=1 -> pl FALSE -> w23 = 1
                // Else (s1 >= -1.25 or NaN) -> compares s0 with -1.25 -> if s0 < -1.25 -> pl FALSE -> w23 = 1, else w23 = 2
                if ((s1 < -1.25f) || (s0 < -1.25f)) {
                    w23 = 1u;
                } else {
                    w23 = 2u;
                }
            } else {
                w23 = 2u;
            }
            do_branch_6b8 = 1;
        }
    } else {
        // 0x01175754..0x011758dc
        float s4 = m_ldf32(m, x20 + 4u);
        float s5 = m_ldf32(m, x20 + 8u);
        float s0 = m_ldf32(m, x22 + 4u);
        float s1 = m_ldf32(m, x22 + 8u);
        float s3 = s1 - s4;
        float s2 = s0 - s5;
        // fcmp s3, 1.25; fccmp s2, 1.25, #0, le; b.le 0x11757ec
        // Fall through to 0x1175774 iff (s3 > 1.25f) || (s2 > 1.25f)
        if ((s3 > 1.25f) || (s2 > 1.25f)) {
            do_branch_774 = 1;
        } else {
            float s6  = m_ldf32(m, x20 + 0u);
            float mn1 = (s6 < s5) ? s6 : s5;
            float mx1 = (s6 > s5) ? s6 : s5;
            float mn2 = (s4 < s5) ? s4 : s5;
            float mx2 = (s4 > s5) ? s4 : s5;
            float mn  = (s6 < s4) ? mn1 : mn2;
            float mx  = (s6 > s4) ? mx1 : mx2;
            float d0  = mx - mn;
            float lim = m_ldf32(m, x21 + 0x28u);
            // fcmp d0, lim; b.pl ret -> returns iff !(d0 < lim)
            if (!(d0 < lim)) {
                c->sp    = saved_sp;
                c->x[30] = saved_lr;
                return;
            }
            // fcmp s3, -1.25; fccmp s2, -1.25, #8, pl; b.pl 0x11758a8
            if ((s3 < -1.25f) || (s2 < -1.25f)) {
                w23 = 1u;
                do_branch_6b8 = 1;
            } else {
                // 0x011758a8
                float c2   = m_ldf32(m, x22 + 0u);
                float cmn1 = (c2 < s1) ? c2 : s1;
                float cmx1 = (c2 > s1) ? c2 : s1;
                float cmn2 = (s0 < s1) ? s0 : s1;
                float cmx2 = (s0 > s1) ? s0 : s1;
                float cmn  = (c2 < s0) ? cmn1 : cmn2;
                float cmx  = (c2 > s0) ? cmx1 : cmx2;
                float d1   = cmx - cmn;
                if (d1 < lim) {
                    c->sp    = saved_sp;
                    c->x[30] = saved_lr;
                    return;
                }
                w23 = 2u;
                do_branch_6b8 = 1;
            }
        }
    }

    // Inlined 0x0152b4c0(x4, out): world_x = (float)(int32_t)[x4+8] * 5.0f, world_z = (float)(int32_t)[x4+0xc] * 5.0f
    float wx = (float)(int32_t)m_ld32(m, x4 + 8u) * 5.0f;
    float wz = (float)(int32_t)m_ld32(m, x4 + 0xcu) * 5.0f;
    float cell = m_ldf32(m, x21 + 0x20u);

    if (do_branch_6b8) {
        // 0x011756b8..0x01175750 -> 0x01175870
        uint64_t flag5 = (w23 == 3u) ? 0x10ull : ((w23 == 5u) ? 0x400ull : 0x8ull);
        float px = wx + cell;
        float pz = cell + wz;
        uint32_t pz_raw = f32_to_u32(wz);
        uint32_t y4 = m_ld32(m, x20 + 4u);
        uint32_t y8 = m_ld32(m, x20 + 8u);

        m_stf32(m, sp + 0x40u, px);
        m_st32(m,  sp + 0x44u, y8);
        m_st32(m,  sp + 0x48u, pz_raw);

        m_stf32(m, sp + 0x30u, px);
        m_st32(m,  sp + 0x34u, y4);
        m_stf32(m, sp + 0x38u, pz);

        m_stf32(m, sp + 0x20u, px);
        m_st32(m,  sp + 0x24u, y4);
        m_stf32(m, sp + 0x28u, pz);

        m_stf32(m, sp + 0x10u, px);
        m_st32(m,  sp + 0x14u, y8);
        m_st32(m,  sp + 0x18u, pz_raw);

        m_st8(m, sp + 0x00u, 0u);
        m_st8(m, sp + 0x08u, 0u);

        c->x[0] = x19;
        c->x[1] = (uint64_t)(sp + 0x40u);
        c->x[2] = (uint64_t)(sp + 0x30u);
        c->x[3] = (uint64_t)(sp + 0x20u);
        c->x[4] = (uint64_t)(sp + 0x10u);
        c->x[5] = flag5;
        c->x[6] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d1c88u));
        c->x[7] = 0ull;
        t28_call_hle(c, hle_game_01176b10, 0x01176b10ull, 0x01175878ull);
    } else if (do_branch_774) {
        // 0x01175774..0x01175874
        float px = wx + cell;
        float pz = cell + wz;
        uint32_t pz_raw = f32_to_u32(wz);

        m_stf32(m, sp + 0x40u, px);
        m_st32(m,  sp + 0x44u, m_ld32(m, x20 + 8u));
        m_st32(m,  sp + 0x48u, pz_raw);

        m_stf32(m, sp + 0x30u, px);
        m_st32(m,  sp + 0x34u, m_ld32(m, x20 + 4u));
        m_stf32(m, sp + 0x38u, pz);

        m_stf32(m, sp + 0x20u, px);
        m_st32(m,  sp + 0x24u, m_ld32(m, x22 + 8u));
        m_stf32(m, sp + 0x28u, pz);

        m_stf32(m, sp + 0x10u, px);
        m_st32(m,  sp + 0x14u, m_ld32(m, x22 + 4u));
        m_st32(m,  sp + 0x18u, pz_raw);

        uint8_t sp8_flag = 0u;
        if (m_ld8(m, (uint32_t)x19 + 0x4c99u) != 0u) {
            // Inlined 0x01186c60(&w6): w6 == 8 || w6 == 0x1c
            sp8_flag = (w6 == 8u || w6 == 0x1cu) ? 1u : 0u;
        }
        m_st8(m, sp + 0x00u, 0u);
        m_st8(m, sp + 0x08u, sp8_flag);

        c->x[0] = x19;
        c->x[1] = (uint64_t)(sp + 0x40u);
        c->x[2] = (uint64_t)(sp + 0x30u);
        c->x[3] = (uint64_t)(sp + 0x20u);
        c->x[4] = (uint64_t)(sp + 0x10u);
        c->x[5] = 4ull;
        c->x[6] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d1c88u));
        c->x[7] = 0ull;
        t28_call_hle(c, hle_game_01176b10, 0x01176b10ull, 0x01175878ull);
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 10. 0x01172c60: FieldCol::getGroundHeight (257 insns, 0.43% self)
//     Direct C calls to hle_game_0152b280 / hle_game_01172b00 / hle_game_0101adc0;
//     inlines 0x0152b4c0, 0x0118ba40, 0x0101a480, 0x0101aee0, 0x0152b400;
//     skips 1-insn no-op 0x0152b3e0!
// ============================================================================
static float t28_inline_0101a480(const uint8_t *m, uint32_t plane_va, float px, float pz) {
    // Exact 0x0101a480..0x0101a50c
    float eps_p = u32_to_f32(0x34000000u); //  1.1920929e-7f
    float eps_n = u32_to_f32(0xb4000000u); // -1.1920929e-7f
    float nx = m_ldf32(m, plane_va + 0x08u);
    float nz = m_ldf32(m, plane_va + 0x10u);
    // fcmp nx, eps_p; b.hi 0x101a4c4 (hi = C==1 && Z==0 -> nx > eps_p || NaN)
    // fcmp nx, eps_n; b.lt 0x101a4c4 (lt = N!=V -> nx < eps_n || NaN)
    if (nx <= eps_p && nx >= eps_n && nz <= eps_p && nz >= eps_n) {
        return t28_fneg_f32(m_ldf32(m, plane_va + 0x14u));
    }
    float ny = m_ldf32(m, plane_va + 0x0cu);
    if (ny <= eps_p && ny >= eps_n) {
        return 0.0f;
    }
    float d = m_ldf32(m, plane_va + 0x14u);
    float num = d + (nx * px + nz * pz);
    return t28_fneg_f32(num / ny);
}

static void t28_inline_0101aee0(Cpu *c, uint32_t dst_va,
                                uint32_t p0_va, uint32_t p1_va, uint32_t p2_va) {
    // Exact 0x0101aee0..0x0101b000 (single-load vertices, zero redundant byte-swaps)
    uint8_t *m = c->mem;
    memmove(m + dst_va + 0x08u, m + p0_va, 12u);
    memmove(m + dst_va + 0x14u, m + p1_va, 12u);
    memmove(m + dst_va + 0x20u, m + p2_va, 12u);

    float p0x = m_ldf32(m, dst_va + 0x08u);
    float p0y = m_ldf32(m, dst_va + 0x0cu);
    float p0z = m_ldf32(m, dst_va + 0x10u);

    float s0 = m_ldf32(m, dst_va + 0x14u) - p0x;
    float s1 = m_ldf32(m, dst_va + 0x18u) - p0y;
    float s4 = m_ldf32(m, dst_va + 0x1cu) - p0z;

    float s2 = m_ldf32(m, dst_va + 0x20u) - p0x;
    float s3 = m_ldf32(m, dst_va + 0x24u) - p0y;
    float s5 = m_ldf32(m, dst_va + 0x28u) - p0z;

    float t7 = s4 * s3;
    float t4 = s4 * s2;
    float t6 = s1 * s5;
    float t5 = s0 * s5;
    float t0 = s0 * s3;
    float s9 = t4 - t5;
    float s8 = t6 - t7;
    float t1 = s1 * s2;
    float s10 = t0 - t1;

    float len_sq = (s10 * s10) + ((s8 * s8) + (s9 * s9));
    float len = t28_sqrtf(len_sq);
    if (len > 0.0f) {
        float inv = 1.0f / len;
        s8  = inv * s8;
        s9  = inv * s9;
        s10 = inv * s10;
    }
    float d = t28_fneg_f32(((s8 * p0x) + (s9 * p0y)) + (s10 * p0z));
    m_stf32(m, dst_va + 0x38u, s8);
    m_stf32(m, dst_va + 0x3cu, s9);
    m_stf32(m, dst_va + 0x40u, s10);
    m_stf32(m, dst_va + 0x44u, d);
}

ACNH_HOT void hle_game_01172c60(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];

    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];
    uint32_t w22 = (uint32_t)c->x[3];

    uint32_t sp = (uint32_t)(saved_sp - 0x100ull);
    c->sp = (uint64_t)sp;
    // x29 = sp + 0xf0 -> [x29 - 0x50] = sp + 0xa0
    uint32_t upos_va = sp + 0xa0u;

    // 0x0152b280(upos_va, x20) — direct HLE
    c->x[0] = (uint64_t)upos_va;
    c->x[1] = (uint64_t)x20;
    t28_call_hle(c, hle_game_0152b280, 0x0152b280ull, 0x01172c94ull);

    int32_t gx = (int32_t)m_ld32(m, upos_va + 8u);
    int32_t gz = (int32_t)m_ld32(m, upos_va + 0xcu);
    uint32_t gw = m_ld32(m, x21 + 0x30u);
    uint32_t gh = m_ld32(m, x21 + 0x34u);

    if (gx < 0 || gz < 0 || (uint32_t)gx >= gw || (uint32_t)gz >= gh) {
        // Out of bounds: inlined 0x0118ba40()
        uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d0de8u));
        uint32_t flag = 0u;
        if (mgr != 0u && m_ld64(m, mgr + 0xa0u) != 0ull) {
            flag = (m_ld8(m, mgr + 0xf10u) != 0u) ? 1u : 0u;
        }
        float fallback = (flag != 0u) ? 0.0f : m_ldf32(m, m_ldp32(m, 0x042d7198u));
        // 0x0152b3e0 is 1-insn `ret` no-op -> skipped!
        v_set_f32_zero_hi(c, 0, fallback);
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    // Inlined 0x0152b4c0(upos_va, sp+0x90)
    float tx = (float)gx * 5.0f;
    float tz = (float)gz * 5.0f;
    float px = m_ldf32(m, x20 + 0u);
    float pz = m_ldf32(m, x20 + 8u);
    float s9 = px - tx;
    float s8 = pz - tz;
    float cell = m_ldf32(m, x21 + 0x20u);
    float s1 = (s9 + s8) - cell;
    float s2 = s8 - s9;

    // Determine quadrant:
    //   q = 0: s2 < 0 && s1 < 0  (attr +0x30, tri +0x00)
    //   q = 1: s2 >= 0 && s1 < 0 (attr +0x31, tri +0x0c)
    //   q = 2: s2 < 0 && s1 >= 0 (attr +0x33, tri +0x24)
    //   q = 3: s2 >= 0 && s1 >= 0(attr +0x32, tri +0x18)
    uint32_t q;
    if (s2 < 0.0f) {
        q = (s1 < 0.0f) ? 0u : 2u;
    } else {
        q = (s1 < 0.0f) ? 1u : 3u;
    }

    static const uint32_t k_attr_off[4] = { 0x30u, 0x31u, 0x33u, 0x32u };
    static const uint32_t k_tri_off[4]  = { 0x00u, 0x0cu, 0x24u, 0x18u };

    uint32_t idx = gw * (uint32_t)gz + (uint32_t)gx;
    uint32_t attr_off = k_attr_off[q];
    uint32_t tri_off  = k_tri_off[q];

    uint32_t w23;
    uint32_t h_ptr;
    uint64_t ovr = m_ld64(m, x21 + 0x58u);
    int use_ovr = 0;
    if (ovr != 0ull && idx < m_ld32(m, x21 + 0x50u)) {
        uint32_t ovr_elem = (uint32_t)ovr + idx * 0x34u;
        w23 = (uint32_t)m_ld8(m, ovr_elem + attr_off);
        if (w23 != 7u && (w22 & 1u) == 0u) {
            h_ptr = ovr_elem + tri_off;
            use_ovr = 1;
        }
    }
    if (!use_ovr) {
        uint32_t base_elem = m_ldp32(m, x21 + 0x48u) + idx * 0x34u;
        w23   = (uint32_t)m_ld8(m, base_elem + attr_off);
        h_ptr = base_elem + tri_off;
    }

    uint32_t half_bits = m_ld32(m, x21 + 0x24u);
    uint32_t cell_bits = f32_to_u32(cell);
    uint32_t h0 = m_ld32(m, h_ptr + 0u);
    uint32_t h1 = m_ld32(m, h_ptr + 4u);
    uint32_t h2 = m_ld32(m, h_ptr + 8u);

    // v0 at [x29 - 0x70] = sp + 0x80
    uint32_t v0_va = sp + 0x80u;
    uint32_t v1_va = sp + 0x70u;
    uint32_t v2_va = sp + 0x60u;

    m_st32(m, v0_va + 0u, half_bits);
    m_st32(m, v0_va + 4u, h0);
    m_st32(m, v0_va + 8u, half_bits);

    if (q == 0u) {
        m_st32(m, v1_va + 0u, cell_bits); m_st32(m, v1_va + 4u, h1); m_st32(m, v1_va + 8u, 0u);
        m_st32(m, v2_va + 0u, 0u);        m_st32(m, v2_va + 4u, h2); m_st32(m, v2_va + 8u, 0u);
    } else if (q == 1u) {
        m_st32(m, v1_va + 0u, 0u);        m_st32(m, v1_va + 4u, h1); m_st32(m, v1_va + 8u, 0u);
        m_st32(m, v2_va + 0u, 0u);        m_st32(m, v2_va + 4u, h2); m_st32(m, v2_va + 8u, cell_bits);
    } else if (q == 2u) {
        m_st32(m, v1_va + 0u, cell_bits); m_st32(m, v1_va + 4u, h1); m_st32(m, v1_va + 8u, cell_bits);
        m_st32(m, v2_va + 0u, cell_bits); m_st32(m, v2_va + 4u, h2); m_st32(m, v2_va + 8u, 0u);
    } else {
        m_st32(m, v1_va + 0u, 0u);        m_st32(m, v1_va + 4u, h1); m_st32(m, v1_va + 8u, cell_bits);
        m_st32(m, v2_va + 0u, cell_bits); m_st32(m, v2_va + 4u, h2); m_st32(m, v2_va + 8u, cell_bits);
    }

    // 0x01172b00(sp + 0x18, v0, v1, v2) — direct HLE
    uint32_t tri_va = sp + 0x18u;
    c->x[0] = (uint64_t)tri_va;
    c->x[1] = (uint64_t)v0_va;
    c->x[2] = (uint64_t)v1_va;
    c->x[3] = (uint64_t)v2_va;
    t28_call_hle(c, hle_game_01172b00, 0x01172b00ull, 0x01172ff0ull);

    // Inlined 0x0101a480(tri_va + 0x30, (s9, 0, s8))
    float out_h = t28_inline_0101a480(m, tri_va + 0x30u, s9, s8);

    uint32_t pos_x_bits = m_ld32(m, x20 + 0u);
    uint32_t pos_z_bits = m_ld32(m, x20 + 8u);

    // Inlined 0x0101aee0(x19, v0, v1, v2)
    t28_inline_0101aee0(c, x19, v0_va, v1_va, v2_va);

    // Populate output struct [x19 + 0x48..0x73]
    uint32_t fl4c = m_ld32(m, x19 + 0x4cu) | 0x20u;
    m_st32(m, x19 + 0x48u, w23);
    m_st32(m, x19 + 0x4cu, fl4c);
    uint32_t g_c88 = m_ld32(m, m_ldp32(m, 0x042d1c88u));
    m_st32(m, x19 + 0x50u, g_c88);
    m_st32(m, x19 + 0x54u, pos_x_bits);
    m_stf32(m, x19 + 0x58u, out_h);
    m_st32(m, x19 + 0x5cu, pos_z_bits);

    // Inlined 0x0152b400(x19 + 0x68, upos_va)
    m_st32(m, x19 + 0x70u, m_ld32(m, upos_va + 8u));
    m_st32(m, x19 + 0x74u, m_ld32(m, upos_va + 0xcu));

    // 0x0101adc0(tri_va) — direct HLE
    c->x[0] = (uint64_t)tri_va;
    t28_call_hle(c, hle_game_0101adc0, 0x0101adc0ull, 0x01173060ull);

    // 0x0152b3e0 is 1-insn `ret` no-op -> skipped!
    v_set_f32_zero_hi(c, 0, out_h);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 11. 0x01760550: WorldField::bindAndDraw (200 insns, 0.40% self / 0.59% PC)
//     Inlines 0x0175e250; direct C call to hle_game_01661000.
//     Wave M M3.1/M3.2: Direct weak nvn_resolve_cbx + nvn_cbx_call_cmd1 AND
//     intra-list active_nodes[512] snapshot + t22_try_active_list_smp fan-out!
// ============================================================================
#ifndef GAME_HOT_HLE_STANDALONE
static void t28_worldfield_exec_slice(Cpu *c, uint32_t self_va, uint32_t draw_ctx_va,
                                      const uint32_t *nodes, uint32_t lo, uint32_t hi,
                                      uint32_t pass_idx) {
    if (lo >= hi) {
        return;
    }
    uint8_t *m = c->mem;

    // Wave N Arch 2 Cut N4: hoist all loop-invariant cmdbuf/UBO/DL fields out of the per-instance loop
    // and emit direct nvn_cbx_bind_ubo4 + nvn_cbx_call_cmd1 (matching t12_0166d670_exec_slice).
    uint32_t ubo_va   = self_va + 0xa8u;
    uint32_t p9       = m_ldp32(m, draw_ctx_va + 0u);
    uint32_t x22      = m_ldp32(m, p9 + 0x18u);
    uint32_t x23      = m_ldp32(m, m_ldp32(m, draw_ctx_va + 0x10u) + 8u) + 0xa0u;
    uint32_t p8       = m_ldp32(m, draw_ctx_va + 8u);
    uint32_t p10      = m_ldp32(m, p8 + 0x20u);
    int32_t  s8       = (int32_t)m_ld32(m, draw_ctx_va + 0x18u);
    uint8_t  b36      = m_ld8(m, p9 + 0x36u);
    uint32_t ubo_vt   = m_ldp32(m, ubo_va);
    uint64_t fn_align = m_ld64(m, ubo_vt + 0x20u);
    uint64_t fn_bind  = m_ld64(m, ubo_vt + 0x40u);

    int use_nvn = 0;
    uint32_t e10 = 0u;
    if ((b36 & 0x20u) != 0u) {
        e10 = m_ldp32(m, p10 + 0xe10u);
        if (m_ld8(m, e10 + (uint32_t)s8 * 0x260u + 0x258u) != 0u) {
            use_nvn = 1;
        }
    }

    if (__builtin_expect(
            use_nvn &&
            fn_align == 0x029dad00ull &&
            fn_bind == 0x029dad40ull &&
            T28_NVN_IS_DIRECT(m, 0x04317c90u, nvnCommandBufferBindUniformBuffer) &&
            T28_NVN_IS_DIRECT(m, 0x042e71c8u, nvnCommandBufferCallCommands), 1)) {
        uint64_t cb_va = m_ld64(m, x22 + 0xc0u);
        NvnCmdBufEx *cbx = nvn_resolve_cbx(m, (uint32_t)cb_va);
        if (__builtin_expect(cbx != NULL, 1)) {
            const uint32_t loc32     = m_ld32(m, x23);
            const uint64_t base_idx  = (uint64_t)m_ld16(m, self_va + 0xe2u) *
                                       (uint64_t)m_ld8(m, self_va + 0xe1u);
            const uint64_t base_gpu  = m_ld64(m, self_va + 0x118u);
            const uint32_t ubo_sz    = m_ld32(m, self_va + 0xd8u);
            const uint64_t stride    = (uint64_t)((ubo_sz + 0xffu) & ~0xffu);
            const uint64_t ubo_sz64  = (uint64_t)ubo_sz;
            const uint64_t dl_handle = m_ld64(m, e10 + (uint32_t)s8 * 0x260u + 0x250u);

            if (__builtin_expect(loc32 != 0xffffffffu, 1)) {
                // Wave O Arch 3 Cut O2 + Wave Q11: hoist base_gpu + stride * base_idx out of
                // the per-instance loop and batch identical-dl_handle WorldField instances via
                // nvn_cbx_call_ubo_batch (all instances in [lo..hi) share dl_handle/loc32/ubo_sz).
                const uint64_t base_gpu_off = base_gpu + stride * base_idx;
                uint64_t gpu_addrs[64];
                uint32_t idx = lo;
                while (idx < hi) {
                    uint32_t chunk = hi - idx;
                    if (chunk > 64u) {
                        chunk = 64u;
                    }
                    const uint32_t *chunk_nodes = nodes + idx;
                    for (uint32_t k = 0u; k < chunk; k++) {
                        int64_t e0 = (int64_t)(int32_t)m_ld32(m, chunk_nodes[k]);
                        gpu_addrs[k] = base_gpu_off + stride * (uint64_t)e0;
                    }
                    if (__builtin_expect(chunk > 1u, 1)) {
                        nvn_cbx_call_ubo_batch(cbx, dl_handle, loc32, ubo_sz, gpu_addrs, chunk);
                    } else {
                        nvn_cbx_bind_ubo4(cbx, loc32, gpu_addrs[0], ubo_sz64);
                        nvn_cbx_call_cmd1(cbx, dl_handle);
                    }
                    idx += chunk;
                }
            } else {
                for (uint32_t idx = lo; idx < hi; idx++) {
                    nvn_cbx_call_cmd1(cbx, dl_handle);
                }
            }
            return;
        }
    }

    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint32_t sp       = (uint32_t)(saved_sp - 0x90ull);
    c->sp             = (uint64_t)sp;

    const uint64_t lr_align0 = (pass_idx != 0u) ? 0x01760644ull : 0x01760774ull;
    const uint64_t lr_align1 = (pass_idx != 0u) ? 0x0176065cull : 0x0176078cull;
    const uint64_t lr_bind   = (pass_idx != 0u) ? 0x01760688ull : 0x017607b8ull;
    const uint64_t lr_draw   = (pass_idx != 0u) ? 0x017606d8ull : 0x01760808ull;
    const uint64_t lr_nvn    = (pass_idx != 0u) ? 0x01760704ull : 0x01760834ull;

    for (uint32_t idx = lo; idx < hi; idx++) {
        uint32_t cur_elem = nodes[idx];
        uint32_t cur_x23 = m_ldp32(m, m_ldp32(m, draw_ctx_va + 0x10u) + 8u) + 0xa0u;
        uint32_t cur_x22 = m_ldp32(m, m_ldp32(m, draw_ctx_va) + 0x18u);
        int64_t  e0  = (int64_t)(int32_t)m_ld32(m, cur_elem);
        uint64_t e1  = (uint64_t)m_ld8(m, self_va + 0xe1u);
        uint64_t e2  = (uint64_t)m_ld16(m, self_va + 0xe2u);
        uint64_t x26 = e2 * e1 + (uint64_t)e0;
        uint64_t x25 = m_ld64(m, self_va + 0x118u);
        uint32_t d8  = m_ld32(m, self_va + 0xd8u);

        uint32_t a0;
        {
            uint64_t fn0 = m_ld64(m, m_ldp32(m, ubo_va) + 0x20u);
            if (__builtin_expect(fn0 == 0x029dad00ull, 1)) {
                a0 = 0x100u;
            } else {
                c->x[0] = (uint64_t)ubo_va;
                t28_call(c, fn0, lr_align0);
                a0 = (uint32_t)c->x[0];
            }
        }
        uint32_t tmp = d8 + a0 - 1u;

        uint32_t a1;
        {
            uint64_t fn1 = m_ld64(m, m_ldp32(m, ubo_va) + 0x20u);
            if (__builtin_expect(fn1 == 0x029dad00ull, 1)) {
                a1 = 0x100u;
            } else {
                c->x[0] = (uint64_t)ubo_va;
                t28_call(c, fn1, lr_align1);
                a1 = (uint32_t)c->x[0];
            }
        }
        uint32_t aligned  = tmp & (0u - a1);
        uint64_t gpu_addr = x25 + (uint64_t)aligned * x26;
        m_st64(m, sp + 0x28u, gpu_addr);

        // 0x01661000(ubo_va, cur_x22, sp+0x28, cur_x23, 0, [self_va+0xd8]) — direct HLE
        c->x[0] = (uint64_t)ubo_va;
        c->x[1] = (uint64_t)cur_x22;
        c->x[2] = (uint64_t)(sp + 0x28u);
        c->x[3] = (uint64_t)cur_x23;
        c->x[4] = 0ull;
        c->x[5] = (uint64_t)m_ld32(m, self_va + 0xd8u);
        t28_call_hle(c, hle_game_01661000, 0x01661000ull, lr_bind);

        uint32_t cur_p9  = m_ldp32(m, draw_ctx_va + 0u);
        uint32_t cur_p8  = m_ldp32(m, draw_ctx_va + 8u);
        uint32_t cur_p10 = m_ldp32(m, cur_p8 + 0x20u);
        int32_t  cur_s8  = (int32_t)m_ld32(m, draw_ctx_va + 0x18u);
        uint8_t  cur_b36 = m_ld8(m, cur_p9 + 0x36u);

        int cur_use_nvn = 0;
        uint32_t cur_e10 = 0u;
        if ((cur_b36 & 0x20u) != 0u) {
            cur_e10 = m_ldp32(m, cur_p10 + 0xe10u);
            if (m_ld8(m, cur_e10 + (uint32_t)cur_s8 * 0x260u + 0x258u) != 0u) {
                cur_use_nvn = 1;
            }
        }

        if (cur_use_nvn) {
            uint32_t cmd        = m_ldp32(m, cur_p9 + 0x18u);
            uint64_t cb_va      = m_ld64(m, cmd + 0xc0u);
            uint32_t handle_ptr = cur_e10 + (uint32_t)cur_s8 * 0x260u + 0x250u;
            NvnCmdBufEx *cbx    = nvn_resolve_cbx(m, (uint32_t)cb_va);
            if (__builtin_expect(cbx != NULL, 1)) {
                nvn_cbx_call_cmd1(cbx, m_ld64(m, handle_ptr));
            } else {
                c->x[0] = cb_va;
                c->x[1] = 1ull;
                c->x[2] = (uint64_t)handle_ptr;
                uint64_t nvn_fn = m_ld64(m, m_ldp32(m, 0x042e71c8u));
                t28_call(c, nvn_fn, lr_nvn);
            }
        } else {
            uint32_t shape_arr = m_ldp32(m, m_ldp32(m, cur_p10 + 8u) + 0x18u);
            uint32_t shape     = shape_arr + (uint32_t)cur_s8 * 0x38u;
            uint32_t cmd       = m_ldp32(m, cur_p9 + 0x18u);
            c->x[0] = (uint64_t)shape;
            c->x[1] = (uint64_t)(cmd + 8u);
            c->x[2] = 0ull;
            c->x[3] = (uint64_t)m_ld16(m, shape + 0x34u);
            c->x[4] = 1ull;
            t28_call(c, 0x02953320ull, lr_draw);
        }
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

static __attribute__((noinline)) void t28_worldfield_buffered_walk(
    Cpu *c, uint32_t x20, uint32_t x19, uint32_t cur_elem, uint32_t end_elem,
    uint32_t link_u, uint32_t next_off, uint32_t w21,
    int req_main_vis, int refl_clutter, int use_nvn) {
    uint8_t *m = c->mem;
    const uint32_t al_smp_min = (use_nvn != 0) ? 256u : 12u;
    uint32_t active_nodes[512];
    uint32_t outer_guard = 0u;
    do {
        uint32_t n_active = 0u;
        uint32_t inner_guard = 0u;
        if (req_main_vis) {
            do {
                if ((m_ld8(m, cur_elem + 0x28u) & 0x40u) != 0u) {
                    active_nodes[n_active++] = cur_elem;
                }
                cur_elem = m_ldp32(m, cur_elem + next_off) - link_u;
            } while (cur_elem != end_elem && n_active < 512u && ++inner_guard < 65536u);
        } else if (w21 == 9u) {
            do {
                if ((m_ld8(m, cur_elem + 0x28u) & 0x80u) != 0u) {
                    active_nodes[n_active++] = cur_elem;
                }
                cur_elem = m_ldp32(m, cur_elem + next_off) - link_u;
            } while (cur_elem != end_elem && n_active < 512u && ++inner_guard < 65536u);
        } else if (refl_clutter) {
            do {
                // Exact IEEE-754 positive-range check: !(isfinite(spr) && spr > 0.01f && spr < 5.5f)
                uint32_t spr_bits = m_ld32(m, cur_elem + 0x24u);
                if (!(spr_bits > 0x3c23d70au && spr_bits < 0x40b00000u)) {
                    active_nodes[n_active++] = cur_elem;
                }
                cur_elem = m_ldp32(m, cur_elem + next_off) - link_u;
            } while (cur_elem != end_elem && n_active < 512u && ++inner_guard < 65536u);
        } else {
            do {
                active_nodes[n_active++] = cur_elem;
                cur_elem = m_ldp32(m, cur_elem + next_off) - link_u;
            } while (cur_elem != end_elem && n_active < 512u && ++inner_guard < 65536u);
        }

        if (n_active > 0u) {
            // Wave W.8.2: On the UBO-batch fast path (use_nvn != 0), recording < 256 instances
            // inline via CMD_CALL_UBO_BATCH (~1.5-5 us) beats fork-join overhead (40-120 us);
            // keep t22_try_active_list_smp ONLY for genuinely huge lists (>= 256) or !use_nvn fallback!
            if (!rt_is_real_wiiu() || n_active < al_smp_min ||
                !t22_try_active_list_smp(c, x20, x19, active_nodes, n_active, w21,
                                         t28_worldfield_exec_slice)) {
                t28_worldfield_exec_slice(c, x20, x19, active_nodes, 0u, n_active, w21);
            }
        }
        if (inner_guard >= 65536u || ++outer_guard > 256u) {
            break;
        }
    } while (cur_elem != end_elem);
}
#endif

ACNH_HOT void hle_game_01760550(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];

    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];

    // Inlined 0x0175e250([[x19+8]+8])
    uint32_t sub  = m_ldp32(m, x19 + 8u);
    uint32_t obj  = m_ldp32(m, sub + 8u);
    uint32_t info = (obj != 0u) ? m_ldp32(m, obj + 0x70u) : 0u;

    int32_t  idx  = (int32_t)m_ld32(m, info + 4u);
    uint32_t cnt  = m_ld32(m, x20 + 0x10u);
    uint32_t arr  = m_ldp32(m, x20 + 0x18u);
    uint32_t slot = ((uint32_t)idx < cnt) ? (arr + (uint32_t)idx * 0x78u) : arr;

    uint32_t head = slot + 0x20u;
    uint32_t node = m_ldp32(m, slot + 0x28u);
    if (node == head) {
        return;
    }

    int32_t  link_off = (int32_t)m_ld32(m, slot + 0x34u);
    uint32_t end_elem = head - (uint32_t)link_off;
    uint32_t cur_elem = node - (uint32_t)link_off;
    uint32_t ctx_va   = m_ldp32(m, x19);
    uint32_t w21      = (uint32_t)m_ld8(m, ctx_va + 0x21u);

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q9 CUT R1-D4 + Wave Q14 Ranks 4 & 5 + Wave Q16 A#1 & B#7:
    //   1. Off-screen shadow-only leakage fix: main-camera passes w21 in {3,4,5,7,10}
    //      require main_vis (flags & 0x40) when view_idx == 0 (main camera) on dense outdoor!
    //      NEVER gate DepthShadow (9), PlanarRefl (6), CubeMap (8), WorldAo (12), or Minimap (13,14)!
    //   2. Wave Q16 A#1 (Sky-Only PlanarRefl): Under dense outdoor Island gov >= 3, early-skip ALL
    //      WorldField draws in pass_idx == 6 (reflection pass ONLY — NEVER main pass or water pass!).
    //      At gov < 3, retain Wave Q9 clutter filter (spr < 5.5f).
    //   3. Wave Q16 B#7 (view_idx == 0 && dense_outdoor && gov >= 3):
    //      - Early-return (0 draws) for w21 == 1 (Outline/ZOnly), w21 == 4 (DepthSilhouette/ZOnly),
    //        and w21 == 5 (Outline/Color).
    //      - Visual Fix #3: Main pass (w21 == 0) NEVER drops small clutter via raw camera-eye nz here;
    //        upstream 0x01761420 culls far-horizon tiny clutter strictly relative to cam.at!
    uint32_t vid = (uint32_t)m_ld8(m, ctx_va + 0x20u);
    const uint32_t prop_gov = acnh_perf_prop_gov_level();
    const uint32_t cpu_gov  = acnh_perf_cpu_gov_level();
    const uint32_t gov      = (prop_gov > cpu_gov) ? prop_gov : cpu_gov;
    const int dense_island  = acnh_perf_dense_island_active() ? 1 : 0;
    const int dense_outdoor = (dense_island || prop_gov >= 2u);
    const int gov3_main     = (vid == 0u && dense_outdoor && gov >= 3u);
    if (dense_island && gov >= 3u && w21 == 6u) {
        return;
    }
    if (gov3_main && (w21 == 1u || w21 == 4u || w21 == 5u)) {
        return;
    }
    const int req_main_vis     = (w21 < 3u) ||
                                 (dense_outdoor && vid == 0u &&
                                  (w21 == 3u || w21 == 4u || w21 == 5u || w21 == 7u || w21 == 10u));
    const int refl_clutter     = (dense_outdoor && w21 == 6u);

    // Wave Q11 + Wave W.8.2: Hoist loop-invariant link stride and check direct NVN UBO-batch
    // fast path up front. When on the UBO-batch fast path (use_nvn != 0) and guaranteed single-core
    // (!rt_is_real_wiiu() or raw list mCount in 1..255), stream gpu_addrs[64] directly into
    // nvn_cbx_call_ubo_batch during the linked-list walk (0 active_nodes[512] copy, 0 second pass,
    // 100% 0-ULP / record-identical to t28_worldfield_exec_slice)!
    const uint32_t link_u   = (uint32_t)link_off;
    const uint32_t next_off = link_u + 8u;
    const uint32_t raw_cnt  = m_ld32(m, slot + 0x30u);

    uint32_t p8_p10  = m_ldp32(m, sub + 0x20u);
    int32_t  s8      = (int32_t)m_ld32(m, x19 + 0x18u);
    uint8_t  b36     = m_ld8(m, ctx_va + 0x36u);
    int      use_nvn = 0;
    uint32_t e10     = 0u;
    if ((b36 & 0x20u) != 0u && p8_p10 != 0u && s8 >= 0) {
        e10 = m_ldp32(m, p8_p10 + 0xe10u);
        if (e10 != 0u && m_ld8(m, e10 + (uint32_t)s8 * 0x260u + 0x258u) != 0u) {
            use_nvn = 1;
        }
    }

    if (__builtin_expect(use_nvn != 0 &&
                         (!rt_is_real_wiiu() || (raw_cnt > 0u && raw_cnt < 256u)), 1)) {
        uint32_t ubo_vt  = m_ldp32(m, x20 + 0xa8u);
        uint32_t x22     = m_ldp32(m, ctx_va + 0x18u);
        uint32_t arg_p10 = m_ldp32(m, x19 + 0x10u);
        uint32_t x23_b   = (arg_p10 != 0u) ? m_ldp32(m, arg_p10 + 8u) : 0u;
        if (__builtin_expect(
                ubo_vt != 0u && x22 != 0u && x23_b != 0u &&
                m_ld64(m, ubo_vt + 0x20u) == 0x029dad00ull &&
                m_ld64(m, ubo_vt + 0x40u) == 0x029dad40ull &&
                T28_NVN_IS_DIRECT(m, 0x04317c90u, nvnCommandBufferBindUniformBuffer) &&
                T28_NVN_IS_DIRECT(m, 0x042e71c8u, nvnCommandBufferCallCommands), 1)) {
            NvnCmdBufEx *cbx = nvn_resolve_cbx(m, (uint32_t)m_ld64(m, x22 + 0xc0u));
            const uint32_t loc32 = m_ld32(m, x23_b + 0xa0u);
            if (__builtin_expect(cbx != NULL && loc32 != 0xffffffffu, 1)) {
                const uint64_t base_idx     = (uint64_t)m_ld16(m, x20 + 0xe2u) *
                                              (uint64_t)m_ld8(m, x20 + 0xe1u);
                const uint64_t base_gpu     = m_ld64(m, x20 + 0x118u);
                const uint32_t ubo_sz       = m_ld32(m, x20 + 0xd8u);
                const uint64_t stride       = (uint64_t)((ubo_sz + 0xffu) & ~0xffu);
                const uint64_t base_gpu_off = base_gpu + stride * base_idx;
                const uint64_t dl_handle    = m_ld64(m, e10 + (uint32_t)s8 * 0x260u + 0x250u);
                uint64_t gpu_addrs[64];
                uint32_t bn    = 0u;
                uint32_t guard = 0u;
                if (req_main_vis) {
                    do {
                        if ((m_ld8(m, cur_elem + 0x28u) & 0x40u) != 0u) {
                            int64_t e0 = (int64_t)(int32_t)m_ld32(m, cur_elem);
                            gpu_addrs[bn++] = base_gpu_off + stride * (uint64_t)e0;
                            if (__builtin_expect(bn == 64u, 0)) {
                                nvn_cbx_call_ubo_batch(cbx, dl_handle, loc32, ubo_sz, gpu_addrs, 64u);
                                bn = 0u;
                            }
                        }
                        cur_elem = m_ldp32(m, cur_elem + next_off) - link_u;
                    } while (cur_elem != end_elem && ++guard < 65536u);
                } else if (w21 == 9u) {
                    do {
                        if ((m_ld8(m, cur_elem + 0x28u) & 0x80u) != 0u) {
                            int64_t e0 = (int64_t)(int32_t)m_ld32(m, cur_elem);
                            gpu_addrs[bn++] = base_gpu_off + stride * (uint64_t)e0;
                            if (__builtin_expect(bn == 64u, 0)) {
                                nvn_cbx_call_ubo_batch(cbx, dl_handle, loc32, ubo_sz, gpu_addrs, 64u);
                                bn = 0u;
                            }
                        }
                        cur_elem = m_ldp32(m, cur_elem + next_off) - link_u;
                    } while (cur_elem != end_elem && ++guard < 65536u);
                } else if (refl_clutter) {
                    do {
                        uint32_t spr_bits = m_ld32(m, cur_elem + 0x24u);
                        if (!(spr_bits > 0x3c23d70au && spr_bits < 0x40b00000u)) {
                            int64_t e0 = (int64_t)(int32_t)m_ld32(m, cur_elem);
                            gpu_addrs[bn++] = base_gpu_off + stride * (uint64_t)e0;
                            if (__builtin_expect(bn == 64u, 0)) {
                                nvn_cbx_call_ubo_batch(cbx, dl_handle, loc32, ubo_sz, gpu_addrs, 64u);
                                bn = 0u;
                            }
                        }
                        cur_elem = m_ldp32(m, cur_elem + next_off) - link_u;
                    } while (cur_elem != end_elem && ++guard < 65536u);
                } else {
                    do {
                        int64_t e0 = (int64_t)(int32_t)m_ld32(m, cur_elem);
                        gpu_addrs[bn++] = base_gpu_off + stride * (uint64_t)e0;
                        if (__builtin_expect(bn == 64u, 0)) {
                            nvn_cbx_call_ubo_batch(cbx, dl_handle, loc32, ubo_sz, gpu_addrs, 64u);
                            bn = 0u;
                        }
                        cur_elem = m_ldp32(m, cur_elem + next_off) - link_u;
                    } while (cur_elem != end_elem && ++guard < 65536u);
                }
                if (bn > 1u) {
                    nvn_cbx_call_ubo_batch(cbx, dl_handle, loc32, ubo_sz, gpu_addrs, bn);
                } else if (bn == 1u) {
                    nvn_cbx_bind_ubo4(cbx, loc32, gpu_addrs[0], (uint64_t)ubo_sz);
                    nvn_cbx_call_cmd1(cbx, dl_handle);
                }
                c->sp    = saved_sp;
                c->x[30] = saved_lr;
                return;
            }
        }
    }

    t28_worldfield_buffered_walk(c, x20, x19, cur_elem, end_elem,
                                 link_u, next_off, w21,
                                 req_main_vis, refl_clutter, use_nvn);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
#else
    uint32_t sp = (uint32_t)(saved_sp - 0x90ull);
    c->sp = (uint64_t)sp;
    uint32_t ubo_va = x20 + 0xa8u;

    // Exact ret_lr values per half (w21 != 0 vs w21 == 0)
    const uint64_t lr_align0 = (w21 != 0u) ? 0x01760644ull : 0x01760774ull;
    const uint64_t lr_align1 = (w21 != 0u) ? 0x0176065cull : 0x0176078cull;
    const uint64_t lr_bind   = (w21 != 0u) ? 0x01760688ull : 0x017607b8ull;
    const uint64_t lr_draw   = (w21 != 0u) ? 0x017606d8ull : 0x01760808ull;
    const uint64_t lr_nvn    = (w21 != 0u) ? 0x01760704ull : 0x01760834ull;

    do {
        uint8_t flags = m_ld8(m, cur_elem + 0x28u);
        int do_draw;
        if (w21 == 0u) {
            do_draw = ((flags & 0x40u) != 0u);
        } else if (w21 < 3u) {
            do_draw = ((flags & 0x40u) != 0u);
        } else if (w21 == 9u) {
            do_draw = ((flags & 0x80u) != 0u);
        } else {
            do_draw = 1;
        }

        if (do_draw) {
            uint32_t x23 = m_ldp32(m, m_ldp32(m, x19 + 0x10u) + 8u) + 0xa0u;
            uint32_t x22 = m_ldp32(m, m_ldp32(m, x19) + 0x18u);
            int64_t  e0  = (int64_t)(int32_t)m_ld32(m, cur_elem);
            uint64_t e1  = (uint64_t)m_ld8(m, x20 + 0xe1u);
            uint64_t e2  = (uint64_t)m_ld16(m, x20 + 0xe2u);
            uint64_t x26 = e2 * e1 + (uint64_t)e0;
            uint64_t x25 = m_ld64(m, x20 + 0x118u);
            uint32_t d8  = m_ld32(m, x20 + 0xd8u);

            uint32_t a0;
            {
                uint64_t fn0 = m_ld64(m, m_ldp32(m, ubo_va) + 0x20u);
                if (__builtin_expect(fn0 == 0x029dad00ull, 1)) {
                    a0 = 0x100u; // 0x029dad00: mov w0, #0x100; ret
                } else {
                    c->x[0] = (uint64_t)ubo_va;
                    t28_call(c, fn0, lr_align0);
                    a0 = (uint32_t)c->x[0];
                }
            }
            uint32_t tmp = d8 + a0 - 1u;

            uint32_t a1;
            {
                uint64_t fn1 = m_ld64(m, m_ldp32(m, ubo_va) + 0x20u);
                if (__builtin_expect(fn1 == 0x029dad00ull, 1)) {
                    a1 = 0x100u; // 0x029dad00: mov w0, #0x100; ret
                } else {
                    c->x[0] = (uint64_t)ubo_va;
                    t28_call(c, fn1, lr_align1);
                    a1 = (uint32_t)c->x[0];
                }
            }
            uint32_t aligned = tmp & (0u - a1);

            uint64_t gpu_addr = x25 + (uint64_t)aligned * x26;
            m_st64(m, sp + 0x28u, gpu_addr);

            // 0x01661000(ubo_va, x22, sp+0x28, x23, 0, [x20+0xd8]) — direct HLE
            c->x[0] = (uint64_t)ubo_va;
            c->x[1] = (uint64_t)x22;
            c->x[2] = (uint64_t)(sp + 0x28u);
            c->x[3] = (uint64_t)x23;
            c->x[4] = 0ull;
            c->x[5] = (uint64_t)m_ld32(m, x20 + 0xd8u);
            t28_call_hle(c, hle_game_01661000, 0x01661000ull, lr_bind);

            uint32_t p9  = m_ldp32(m, x19 + 0u);
            uint32_t p8  = m_ldp32(m, x19 + 8u);
            uint32_t p10 = m_ldp32(m, p8 + 0x20u);
            int32_t  s8  = (int32_t)m_ld32(m, x19 + 0x18u);
            uint8_t  b36 = m_ld8(m, p9 + 0x36u);

            int use_nvn = 0;
            uint32_t e10 = 0u;
            if ((b36 & 0x20u) != 0u) {
                e10 = m_ldp32(m, p10 + 0xe10u);
                if (m_ld8(m, e10 + (uint32_t)s8 * 0x260u + 0x258u) != 0u) {
                    use_nvn = 1;
                }
            }

            if (use_nvn) {
                uint32_t cmd = m_ldp32(m, p9 + 0x18u);
                c->x[0] = m_ld64(m, cmd + 0xc0u);
                c->x[1] = 1ull;
                c->x[2] = (uint64_t)(e10 + (uint32_t)s8 * 0x260u + 0x250u);
                uint64_t nvn_fn = m_ld64(m, m_ldp32(m, 0x042e71c8u));
                t28_call(c, nvn_fn, lr_nvn);
            } else {
                uint32_t shape_arr = m_ldp32(m, m_ldp32(m, p10 + 8u) + 0x18u);
                uint32_t shape     = shape_arr + (uint32_t)s8 * 0x38u;
                uint32_t cmd       = m_ldp32(m, p9 + 0x18u);
                c->x[0] = (uint64_t)shape;
                c->x[1] = (uint64_t)(cmd + 8u);
                c->x[2] = 0ull;
                c->x[3] = (uint64_t)m_ld16(m, shape + 0x34u);
                c->x[4] = 1ull;
                t28_call(c, 0x02953320ull, lr_draw);
            }
        }

        uint32_t next_node = m_ldp32(m, cur_elem + (uint32_t)link_off + 8u);
        cur_elem = next_node - (uint32_t)link_off;
    } while (cur_elem != end_elem);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
#endif
}

// ============================================================================
// 12. 0x01748120: WorldField::stageUniformBlocks (301 insns, 0.44% Isl / 0.85% Tit)
//     Two identical staging blocks (+0x2b8 and +0x330); direct C calls to
//     hle_game_029dab90 (2x) and hle_game_029daa30 (8x)!
// ============================================================================
ACNH_ALWAYS_INLINE uint32_t t28_ubo_get_align(Cpu *c, uint32_t ubo_va, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint64_t fn = m_ld64(m, m_ldp32(m, ubo_va) + 0x20u);
    if (__builtin_expect(fn == 0x029dad00ull, 1)) {
        return 0x100u; // 0x029dad00: mov w0, #0x100; ret (pure constant leaf)
    }
    c->x[0] = (uint64_t)ubo_va;
    t28_call(c, fn, ret_lr);
    return (uint32_t)c->x[0];
}

static void t28_stage_ubo_half(Cpu *c, uint32_t x19, uint32_t base_off,
                               uint32_t sp, const uint64_t lr[16]) {
    uint8_t *m      = c->mem;
    uint32_t ubo_va = x19 + base_off;
    uint32_t w24    = (uint32_t)m_ld8(m, ubo_va + 0x39u);
    // Wave Q4: Hoist vt[+0x20] == 0x029dad00 (constant 0x100) ONCE per half instead of 14x/half!
    uint32_t fast_align = (m_ld64(m, m_ldp32(m, ubo_va) + 0x20u) == 0x029dad00ull) ? 0x100u : 0u;

    // Block 0: 0x029dab90 (direct HLE)
    {
        uint64_t x21 = m_ld64(m, x19 + 0x290u);
        uint32_t w22 = m_ld32(m, x19 + 0x3b0u);
        uint64_t x23 = m_ld64(m, ubo_va + 0x10u);

        if (__builtin_expect(fast_align == 0u, 0)) {
            (void)t28_ubo_get_align(c, ubo_va, lr[0]);
            (void)t28_ubo_get_align(c, ubo_va, lr[1]);
        }

        c->x[0] = (uint64_t)ubo_va;
        c->x[1] = x23;
        c->x[2] = 0ull;
        c->x[3] = x21;
        c->x[4] = 0ull;
        c->x[5] = (uint64_t)w22;
        c->x[6] = 0x20ull;
        t28_call_hle(c, hle_game_029dab90, 0x029dab90ull, lr[2]);
    }

    // Blocks 1..4: 4x 0x029daa30 (direct HLE)
    for (uint32_t k = 1u; k <= 4u; k++) {
        uint64_t x21 = m_ld64(m, x19 + 0x290u + (k << 3));
        uint64_t x22 = m_ld64(m, ubo_va + 0x10u);
        uint32_t li  = 3u + (k - 1u) * 3u;

        if (__builtin_expect(fast_align == 0u, 0)) {
            (void)t28_ubo_get_align(c, ubo_va, lr[li + 0u]);
            (void)t28_ubo_get_align(c, ubo_va, lr[li + 1u]);
        }

        c->x[0] = (uint64_t)ubo_va;
        c->x[1] = x22;
        c->x[2] = (uint64_t)k;
        c->x[3] = x21;
        c->x[4] = 0ull;
        c->x[5] = 0x200ull;
        t28_call_hle(c, hle_game_029daa30, 0x029daa30ull, lr[li + 2u]);
    }

    // Flush range via 0x029c3a70
    {
        uint32_t w21 = (uint32_t)m_ld16(m, ubo_va + 0x3au) * (uint32_t)m_ld8(m, ubo_va + 0x39u);
        uint32_t w22 = m_ld32(m, ubo_va + 0x30u);

        uint32_t aligned;
        if (__builtin_expect(fast_align != 0u, 1)) {
            aligned = (w22 + 0xffu) & ~0xffu;
        } else {
            w22     = w22 + t28_ubo_get_align(c, ubo_va, lr[15]) - 1u;
            aligned = w22 & (0u - t28_ubo_get_align(c, ubo_va, lr[15] + 0x18ull));
        }
        uint32_t off0    = m_ld32(m, ubo_va + 0x18u) + w21 * aligned;
        uint32_t w9      = m_ld32(m, ubo_va + 0x1cu);
        uint64_t q10     = m_ld64(m, ubo_va + 0x20u);
        uint64_t q11     = m_ld64(m, ubo_va + 0x28u);

        m_st32(m, sp + 0x08u, off0);
        m_st32(m, sp + 0x0cu, w9);
        m_st64(m, sp + 0x10u, q10);
        m_st64(m, sp + 0x18u, q11);

#ifndef GAME_HOT_HLE_STANDALONE
        if (q10 != 0ull) {
            int cached = nvn_pool_is_cpu_cached(m, (uint32_t)q10);
            if (__builtin_expect(cached < 0, 0)) {
                c->x[0] = q10;
                T28_CALL_NVN(c, 0x04317b00u, nvnMemoryPoolGetFlags, 0x029c3a9cull);
                cached = ((c->x[0] & 4ull) != 0ull) ? 1 : 0;
            }
            if (__builtin_expect(cached != 0, 0)) {
                c->x[0] = q10;
                c->x[1] = (uint64_t)off0;
                c->x[2] = (uint64_t)m_ld32(m, ubo_va + 0x30u);
                T28_CALL_NVN(c, 0x04317fc8u, nvnMemoryPoolFlushMappedRange, lr[15] + 0x48ull);
            }
        }
#else
        c->x[0] = (uint64_t)(sp + 0x08u);
        c->x[1] = (uint64_t)m_ld32(m, ubo_va + 0x30u);
        t28_call_hle(c, hle_game_029c3a70, 0x029c3a70ull, lr[15] + 0x48ull);
#endif
    }

    // Flip ping-pong byte & compute next mapped address
    {
        uint32_t flipped = (w24 == 0u) ? 1u : 0u;
        m_st8(m, ubo_va + 0x39u, (uint8_t)flipped);
        uint32_t w21 = (w24 == 0u) ? (uint32_t)m_ld16(m, ubo_va + 0x3au) : 0u;
        uint32_t w22 = m_ld32(m, ubo_va + 0x30u);

        uint32_t aligned;
        if (__builtin_expect(fast_align != 0u, 1)) {
            aligned = (w22 + 0xffu) & ~0xffu;
        } else {
            w22     = w22 + t28_ubo_get_align(c, ubo_va, lr[15] + 0x70ull) - 1u;
            aligned = w22 & (0u - t28_ubo_get_align(c, ubo_va, lr[15] + 0x88ull));
        }
        uint32_t delta   = m_ld32(m, ubo_va + 0x18u) + aligned * w21;
        uint64_t buf     = m_ld64(m, ubo_va + 0x20u);
        c->x[0] = buf;
        if (buf != 0ull) {
            T28_CALL_NVN(c, 0x042e7060u, nvnMemoryPoolMap, lr[15] + 0xb0ull);
        }
        m_st64(m, ubo_va + 0x10u, c->x[0] + (uint64_t)delta);
    }
}

ACNH_HOT void hle_game_01748120(Cpu *c) {
    if ((uint32_t)c->x[1] != 0xdu) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint32_t x19      = (uint32_t)c->x[0];
    uint32_t sp       = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)sp;

    static const uint64_t k_lr_half0[16] = {
        0x01748168ull, 0x01748178ull, 0x01748198ull,
        0x017481b0ull, 0x017481c0ull, 0x017481dcull,
        0x017481f4ull, 0x01748204ull, 0x01748220ull,
        0x01748238ull, 0x01748248ull, 0x01748264ull,
        0x0174827cull, 0x0174828cull, 0x017482a8ull,
        0x017482c8ull,
    };
    static const uint64_t k_lr_half1[16] = {
        0x017483a4ull, 0x017483b4ull, 0x017483d4ull,
        0x017483ecull, 0x017483fcull, 0x01748418ull,
        0x01748430ull, 0x01748440ull, 0x0174845cull,
        0x01748474ull, 0x01748484ull, 0x017484a0ull,
        0x017484b8ull, 0x017484c8ull, 0x017484e4ull,
        0x01748504ull,
    };

    t28_stage_ubo_half(c, x19, 0x2b8u, sp, k_lr_half0);
    t28_stage_ubo_half(c, x19, 0x330u, sp, k_lr_half1);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 13. 0x02a2ac80: Renderer::calc (261 insns; inlines 0x02968060 & 0x02a29200)
// ============================================================================
ACNH_ALWAYS_INLINE void t28_init_ptr_array_256(uint8_t *m, uint32_t arr_va) {
    // Exact inlined 0x02968060(arr_va, 0x100, arr_va + 0x10) using tight 32-bit word stores
    m_st32(m, arr_va + 0u,  0u);
    m_st32(m, arr_va + 4u,  0x100u);
    m_st32(m, arr_va + 8u,  arr_va + 0x10u);
    m_st32(m, arr_va + 12u, 0u);
}

ACNH_ALWAYS_INLINE uint32_t t28_cmp_2a29200_neg(const uint8_t *m, uint64_t a, uint64_t b) {
    // Exact inlined 0x02a29200(a, b) sign bit: ((u32)[b+0x30] - (u32)[a+0x30]) >> 31
    uint32_t diff = m_ld32(m, (uint32_t)b + 0x30u) - m_ld32(m, (uint32_t)a + 0x30u);
    return diff >> 31;
}

typedef struct T28HeapItem {
    uint32_t key;
    uint64_t ptr;
} T28HeapItem;

ACNH_ALWAYS_INLINE void t28_heapsort_desc_2a2ac80(T28HeapItem *items, int32_t n) {
    // Exact ARM64 heapsort (heapify + extract-max) matching 0x02a2aec0..0x02a2b014
    // with comparator ((b.key - a.key) >> 31).
    int32_t x19 = (int32_t)((uint32_t)n >> 1);
    do {
        int32_t w25 = x19;
        x19 -= 1;
        int32_t w27 = w25 << 1;
        T28HeapItem val = items[x19];
        int32_t w28 = w25;
        while (w27 <= n) {
            if (w27 < n) {
                uint32_t c0k = items[w27 - 1].key;
                uint32_t c1k = items[w27].key;
                w28 = w27 | (int32_t)((uint32_t)(c1k - c0k) >> 31);
            } else {
                w28 = w27;
            }
            T28HeapItem cval = items[w28 - 1];
            if (((uint32_t)(cval.key - val.key) >> 31) == 0u) {
                w28 = w25;
                break;
            }
            items[w25 - 1] = cval;
            w25 = w28;
            w27 = w28 << 1;
        }
        items[w28 - 1] = val;
    } while (x19 > 0);

    int32_t x23 = n;
    do {
        int32_t x24_end = x23 - 1;
        T28HeapItem top = items[0];
        T28HeapItem val = items[x24_end];
        items[x24_end] = top;
        int32_t w25;
        if (x23 <= 2) {
            w25 = 1;
        } else {
            int32_t w19 = 1;
            int32_t w27 = 2;
            for (;;) {
                if (x24_end > w27) {
                    uint32_t c0k = items[w27 - 1].key;
                    uint32_t c1k = items[w27].key;
                    w25 = w27 | (int32_t)((uint32_t)(c1k - c0k) >> 31);
                } else {
                    w25 = w27;
                }
                T28HeapItem cval = items[w25 - 1];
                if (((uint32_t)(cval.key - val.key) >> 31) == 0u) {
                    w25 = w19;
                    break;
                }
                items[w19 - 1] = cval;
                w19 = w25;
                w27 = w25 << 1;
                if (x23 <= w27) {
                    break;
                }
            }
        }
        items[w25 - 1] = val;
        x23 = x24_end;
    } while (x23 >= 2);
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t28_heapsort_asc_2a09530(T28HeapItem *items, int32_t n) {
    // Exact ARM64 heapsort matching 0x02a09530 with comparator 0x02a293a0 ((a.key - b.key) >> 31).
    int32_t x24 = (int32_t)((uint32_t)n >> 1);
    do {
        int32_t w25 = x24;
        x24 -= 1;
        int32_t w27 = w25 << 1;
        T28HeapItem val = items[x24];
        int32_t w26 = w25;
        while (w27 <= n) {
            if (w27 < n) {
                uint32_t c0k = items[w27 - 1].key;
                uint32_t c1k = items[w27].key;
                w26 = w27 | (int32_t)((uint32_t)(c0k - c1k) >> 31);
            } else {
                w26 = w27;
            }
            T28HeapItem cval = items[w26 - 1];
            if (((uint32_t)(val.key - cval.key) >> 31) == 0u) {
                w26 = w25;
                break;
            }
            items[w25 - 1] = cval;
            w25 = w26;
            w27 = w26 << 1;
        }
        items[w26 - 1] = val;
    } while (x24 > 0);

    int32_t x22 = n;
    do {
        int32_t x23 = x22 - 1;
        T28HeapItem top = items[0];
        T28HeapItem val = items[x23];
        items[x23] = top;
        int32_t w25;
        if (x22 <= 2) {
            w25 = 1;
        } else {
            int32_t w24 = 1;
            int32_t w26 = 2;
            for (;;) {
                if (x23 > w26) {
                    uint32_t c0k = items[w26 - 1].key;
                    uint32_t c1k = items[w26].key;
                    w25 = w26 | (int32_t)((uint32_t)(c0k - c1k) >> 31);
                } else {
                    w25 = w26;
                }
                T28HeapItem cval = items[w25 - 1];
                if (((uint32_t)(val.key - cval.key) >> 31) == 0u) {
                    w25 = w24;
                    break;
                }
                items[w24 - 1] = cval;
                w24 = w25;
                w26 = w25 << 1;
                if (x22 <= w26) {
                    break;
                }
            }
        }
        items[w25 - 1] = val;
        x22 = x23;
    } while (x22 >= 2);
}
#endif

ACNH_ALWAYS_INLINE void t28_call_02a29010(Cpu *c, uint64_t job, uint64_t disp,
                                          uint32_t prio, uint64_t list_va, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = job;
    c->x[1] = disp;
    c->x[2] = (uint64_t)prio;
    c->x[3] = list_va;
    t28_call(c, 0x02a29010ull, ret_lr);
#else
    uint8_t *m = c->mem;
    m_st64(m, (uint32_t)job + 0x28u, disp);
    m_st32(m, (uint32_t)job + 0x30u, prio);
    if (list_va != 0ull) {
        uint32_t l32 = (uint32_t)list_va;
        int32_t cnt = (int32_t)m_ld32(m, l32);
        int32_t cap = (int32_t)m_ld32(m, l32 + 4u);
        if (cnt < cap) {
            uint32_t arr = m_ldp32(m, l32 + 8u);
            m_st64(m, arr + (uint32_t)cnt * 8u, job);
            m_st32(m, l32, (uint32_t)(cnt + 1));
        }
        return;
    }
    uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)job) + 0x10u);
    c->x[0] = job;
    c->x[1] = fn;
    if (__builtin_expect(fn == 0x02a29050ull, 1)) {
        t28_call_hle(c, hle_game_02a29050, fn, ret_lr);
    } else {
        t28_call(c, fn, ret_lr);
    }
#endif
}

// Wave N Eng 4: 0x02a28a80 (55 insns): RenderDisplay::pushCalcJobs
ACNH_HOT void hle_game_02a28a80(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x20      = c->x[0];
    uint64_t x19      = c->x[1];
    uint32_t x20_32   = (uint32_t)x20;

    int32_t cnt = (int32_t)m_ld32(m, x20_32 + 0x718u);
    int32_t w21_prio;
    if (cnt != 0) {
        uint32_t arr = m_ldp32(m, x20_32 + 0x720u);
        int32_t w24  = 0x7fffffff;
        uint64_t rem = (uint64_t)(int64_t)cnt;
        do {
            uint64_t item = m_ld64(m, arr);
            arr += 8u;
            uint32_t item32 = (uint32_t)item;
            uint64_t fn98   = m_ld64(m, m_ldp32(m, item32) + 0x98u);
            c->x[0] = item;
#ifndef GAME_HOT_HLE_STANDALONE
            if (fn98 == 0x0247ab70ull) {
                c->x[0] = 0ull;
            } else {
                t28_call(c, fn98, 0x02a28ac8ull);
            }
#else
            t28_call(c, fn98, 0x02a28ac8ull);
#endif

            int32_t w22 = (int32_t)m_ld32(m, item32 + 0x98u);
            t28_call_02a29010(c, m_ld64(m, item32 + 0xc8u), x20, (uint32_t)w22, x19, 0x02a28ae0ull);
            t28_call_02a29010(c, m_ld64(m, item32 + 0xd0u), x20, (uint32_t)(w22 - 1), x19, 0x02a28af4ull);
            if (w22 < w24) {
                w24 = w22;
            }
            rem -= 1ull;
        } while (rem != 0ull);
        w21_prio = w24 - 1;
    } else {
        w21_prio = 0x7ffffffe;
    }

    t28_call_02a29010(c, m_ld64(m, x20_32 + 0x730u), x20, (uint32_t)w21_prio, x19, 0x02a28b24ull);

    uint32_t w8  = m_ld32(m, x20_32 + 0x728u);
    uint64_t x9  = m_ld64(m, x20_32 + 0x730u);
    uint64_t job = (w8 > 1u) ? (x9 + 0x38ull) : x9;
    c->x[30] = saved_lr;
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = job;
    c->x[1] = x20;
    c->x[2] = (uint64_t)(uint32_t)w21_prio;
    c->x[3] = x19;
    t28_tailcall(c, 0x02a29010ull);
#else
    {
        uint8_t *mw = c->mem;
        m_st64(mw, (uint32_t)job + 0x28u, x20);
        m_st32(mw, (uint32_t)job + 0x30u, (uint32_t)w21_prio);
        if (x19 != 0ull) {
            uint32_t l32 = (uint32_t)x19;
            int32_t lc   = (int32_t)m_ld32(mw, l32);
            int32_t lcap = (int32_t)m_ld32(mw, l32 + 4u);
            if (lc < lcap) {
                uint32_t larr = m_ldp32(mw, l32 + 8u);
                m_st64(mw, larr + (uint32_t)lc * 8u, job);
                m_st32(mw, l32, (uint32_t)(lc + 1));
            }
            return;
        }
        uint64_t fn = m_ld64(mw, m_ldp32(mw, (uint32_t)job) + 0x10u);
        c->x[0] = job;
        c->x[1] = fn;
        if (__builtin_expect(fn == 0x02a29050ull, 1)) {
            t28_tailcall_hle(c, hle_game_02a29050, fn);
        } else {
            t28_tailcall(c, fn);
        }
    }
#endif
}

// Wave N Eng 4: 0x02a28b70 (22 insns): RenderDisplay::pushGpuJobs
ACNH_HOT void hle_game_02a28b70(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t x20      = c->x[0];
    uint32_t x20_32   = (uint32_t)x20;
    int32_t cnt       = (int32_t)m_ld32(m, x20_32 + 0x718u);
    if (cnt == 0) {
        return;
    }
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[1];
    uint32_t arr      = m_ldp32(m, x20_32 + 0x720u);
    uint64_t rem      = (uint64_t)(int64_t)cnt;
    do {
        uint32_t item = m_ldp32(m, arr);
        arr += 8u;
        t28_call_02a29010(c, m_ld64(m, item + 0xd8u), x20, m_ld32(m, item + 0x98u), x19, 0x02a28bb0ull);
        rem -= 1ull;
    } while (rem != 0ull);
    c->x[30] = saved_lr;
}

// Wave N Eng 4: 0x02a28b60 (4 insns): RenderDisplay::sortDLs
ACNH_HOT void hle_game_02a28b60(Cpu *c) {
    uint8_t *m      = c->mem;
    uint64_t cmp_fn = m_ld64(m, 0x0431a0f0u);
    uint64_t arr_va = c->x[0] + 0xc28ull;
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(cmp_fn == 0x02a293a0ull, 1)) {
        int32_t n = (int32_t)m_ld32(m, (uint32_t)arr_va);
        if (n < 2) {
            return;
        }
        if (n <= 256) {
            uint32_t arr = m_ldp32(m, (uint32_t)arr_va + 8u);
            T28HeapItem items[256];
            for (int32_t i = 0; i < n; i++) {
                uint64_t ptr = m_ld64(m, arr + (uint32_t)i * 8u);
                items[i].ptr = ptr;
                items[i].key = m_ld32(m, (uint32_t)ptr + 0x25cu);
            }
            t28_heapsort_asc_2a09530(items, n);
            for (int32_t i = 0; i < n; i++) {
                m_st64(m, arr + (uint32_t)i * 8u, items[i].ptr);
            }
            return;
        }
    }
#endif
    c->x[0] = arr_va;
    c->x[1] = cmp_fn;
    t28_tailcall_hle(c, hle_game_02a09530, 0x02a09530ull);
}

// Wave N Eng 4: 0x02a26070 (3 insns): Renderer::draw display vfn[+0x40] tail-call
ACNH_HOT void hle_game_02a26070(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t fn      = m_ld64(m, m_ldp32(m, (uint32_t)c->x[0]) + 0x40u);
    c->x[1] = fn;
    if (fn == 0x02a28bd0ull) {
        t28_tailcall_hle(c, hle_game_02a28bd0, fn);
    } else if (fn == 0x02a27e80ull) {
        t28_tailcall_hle(c, hle_game_02a27e80, fn);
    } else {
        t28_tailcall(c, fn);
    }
}

ACNH_HOT void hle_game_02a2ac80(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x20 = c->x[0];
    uint32_t x20_32 = (uint32_t)x20;

    uint32_t w8  = m_ld8(m, x20_32 + 0x539u);
    uint32_t w9  = m_ld8(m, x20_32 + 0x53au);
    uint32_t rem = (w9 != 0u) ? (w8 % w9) : w8;
    if (rem != 0u || m_ld8(m, x20_32 + 0x194u) != 1u) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint32_t w1_arg   = (uint32_t)c->x[1];
    uint32_t w21      = (uint32_t)c->x[2];

    uint32_t sp = (uint32_t)(saved_sp - 0x28d0ull);
    c->sp = (uint64_t)sp;

    uint32_t w24 = m_ld32(m, x20_32 + 0x10u);
    if ((w1_arg & 1u) == 0u) {
        if (w24 != 0u) {
            uint64_t x25 = m_ld64(m, x20_32 + 0x18u);
            for (uint32_t idx = 0u; idx < w24; idx++) {
                if (((1u << (idx & 31u)) & w21) != 0u) {
                    c->x[0] = m_ld64(m, (uint32_t)x25 + idx * 8u);
                    c->x[1] = 0ull;
                    t28_call_hle(c, hle_game_02a28a80, 0x02a28a80ull, 0x02a2ae5cull);
                }
            }
        }
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    // Wave Q13: Keep b0..b2 counts in registers (never passed to callees; avoids redundant
    // bucket header init/reloads per item), init tmp_arr header ONCE outside loop, and
    // hoist lim_d0 / lim_cc out of the inner do-while loop (100% 0-ULP bit-exact!).
    uint32_t b0 = sp + 0x828u;
    int32_t  b_cnt[3] = { 0, 0, 0 };
    t28_init_ptr_array_256(m, b0 + 0x1830u);

    if (w24 != 0u) {
        uint64_t x25 = m_ld64(m, x20_32 + 0x18u);
        uint32_t tmp_arr = sp + 0x18u;
        int      tmp_inited = 0;
        for (uint32_t idx = 0u; idx < w24; idx++) {
            if (((1u << (idx & 31u)) & w21) != 0u) {
                if (!tmp_inited) {
                    t28_init_ptr_array_256(m, tmp_arr);
                    tmp_inited = 1;
                } else {
                    m_st32(m, tmp_arr, 0u);
                }
                c->x[0] = m_ld64(m, (uint32_t)x25 + idx * 8u);
                c->x[1] = (uint64_t)tmp_arr;
                t28_call_hle(c, hle_game_02a28a80, 0x02a28a80ull, 0x02a2adb8ull);

                int32_t cnt_tmp = (int32_t)m_ld32(m, tmp_arr);
                if (cnt_tmp > 0) {
                    int32_t  lim_d0 = (int32_t)m_ld32(m, x20_32 + 0x4d0u);
                    int32_t  lim_cc = (int32_t)m_ld32(m, x20_32 + 0x4ccu);
                    uint32_t ptr    = m_ldp32(m, tmp_arr + 8u);
                    uint32_t rem_items = (uint32_t)cnt_tmp;
                    do {
                        uint64_t item = m_ld64(m, ptr);
                        int32_t  prio = (int32_t)m_ld32(m, (uint32_t)item + 0x30u);
                        uint32_t bi   = (prio <= lim_d0) ? 2u : ((prio <= lim_cc) ? 1u : 0u);
                        int32_t  bc   = b_cnt[bi];
                        if (bc < 256) {
                            m_st64(m, (b0 + bi * 0x810u + 0x10u) + (uint32_t)bc * 8u, item);
                            b_cnt[bi] = bc + 1;
                        }
                        ptr += 8u;
                        rem_items -= 1u;
                    } while (rem_items != 0u);
                }
            }
        }
    }

    {
        uint32_t n = m_ld32(m, x20_32 + 0x10u);
        if (n != 0u) {
            uint64_t arr = m_ld64(m, x20_32 + 0x18u);
            uint64_t b3  = (uint64_t)(b0 + 0x1830u);
            for (uint32_t i = 0u; i < n; i++) {
                c->x[0] = m_ld64(m, (uint32_t)arr + i * 8u);
                c->x[1] = b3;
                t28_call_hle(c, hle_game_02a28b70, 0x02a28b70ull, 0x02a2ae90ull);
            }
        }
    }

    for (uint32_t bi = 0u; bi < 4u; bi++) {
        uint32_t bva = b0 + bi * 0x810u;
        int32_t  n   = (bi < 3u) ? b_cnt[bi] : (int32_t)m_ld32(m, bva);
        if (n <= 0) {
            continue;
        }
        uint32_t arr = (bi < 3u) ? (bva + 0x10u) : (uint32_t)m_ld64(m, bva + 8u);
        uint64_t jq  = x20 + 0x1a8ull + (uint64_t)bi * 0xc8ull;

        if (n > 1 && n <= 256) {
            T28HeapItem items[256];
            for (int32_t i = 0; i < n; i++) {
                uint64_t ptr = m_ld64(m, arr + (uint32_t)i * 8u);
                items[i].ptr = ptr;
                items[i].key = m_ld32(m, (uint32_t)ptr + 0x30u);
            }
            t28_heapsort_desc_2a2ac80(items, n);
#ifdef GAME_HOT_HLE_STANDALONE
            for (int32_t i = 0; i < n; i++) {
                m_st64(m, arr + (uint32_t)i * 8u, items[i].ptr);
            }
#endif
            for (int32_t i = 0; i < n; i++) {
                c->x[0] = jq;
                c->x[1] = items[i].ptr;
                t28_call_hle(c, hle_game_029b6340, 0x029b6340ull, 0x02a2b058ull);
            }
        } else {
            if (n > 1) {
                // Exact fallback for n > 256 (defensive; bucket capacity is 256)
                int64_t x19 = (int64_t)((uint32_t)n >> 1);
                do {
                    int32_t w25 = (int32_t)x19;
                    x19 -= 1;
                    int32_t w27 = w25 << 1;
                    uint64_t val = m_ld64(m, arr + (uint32_t)x19 * 8u);
                    int32_t w28 = w25;
                    while (w27 <= n) {
                        if (w27 < n) {
                            uint64_t c0 = m_ld64(m, arr + (uint32_t)(w27 - 1) * 8u);
                            uint64_t c1 = m_ld64(m, arr + (uint32_t)w27 * 8u);
                            w28 = w27 | (int32_t)t28_cmp_2a29200_neg(m, c0, c1);
                        } else {
                            w28 = w27;
                        }
                        uint64_t cval = m_ld64(m, arr + (uint32_t)(w28 - 1) * 8u);
                        if (t28_cmp_2a29200_neg(m, val, cval) == 0u) {
                            w28 = w25;
                            break;
                        }
                        m_st64(m, arr + (uint32_t)(w25 - 1) * 8u, cval);
                        w25 = w28;
                        w27 = w28 << 1;
                    }
                    m_st64(m, arr + (uint32_t)(w28 - 1) * 8u, val);
                } while (x19 > 0);

                int64_t x23 = (int64_t)n;
                do {
                    int64_t x24_end = x23 - 1;
                    uint64_t top = m_ld64(m, arr);
                    uint64_t val = m_ld64(m, arr + (uint32_t)x24_end * 8u);
                    m_st64(m, arr + (uint32_t)x24_end * 8u, top);
                    int32_t w25;
                    if (x23 <= 2) {
                        w25 = 1;
                    } else {
                        int32_t w19 = 1;
                        int32_t w27 = 2;
                        for (;;) {
                            if (x24_end > (int64_t)w27) {
                                uint64_t c0 = m_ld64(m, arr + (uint32_t)(w27 - 1) * 8u);
                                uint64_t c1 = m_ld64(m, arr + (uint32_t)w27 * 8u);
                                w25 = w27 | (int32_t)t28_cmp_2a29200_neg(m, c0, c1);
                            } else {
                                w25 = w27;
                            }
                            uint64_t cval = m_ld64(m, arr + (uint32_t)(w25 - 1) * 8u);
                            if (t28_cmp_2a29200_neg(m, val, cval) == 0u) {
                                w25 = w19;
                                break;
                            }
                            m_st64(m, arr + (uint32_t)(w19 - 1) * 8u, cval);
                            w19 = w25;
                            w27 = w25 << 1;
                            if (x23 <= (int64_t)w27) {
                                break;
                            }
                        }
                    }
                    m_st64(m, arr + (uint32_t)(w25 - 1) * 8u, val);
                    x23 = x24_end;
                } while (x23 >= 2);
            }

            uint64_t rem_push = (uint64_t)(int64_t)n;
            uint32_t p = arr;
            do {
                c->x[0] = jq;
                c->x[1] = m_ld64(m, p);
                t28_call_hle(c, hle_game_029b6340, 0x029b6340ull, 0x02a2b058ull);
                p += 8u;
                rem_push -= 1ull;
            } while (rem_push != 0ull);
        }
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 14. 0x02a2b0c0: Renderer::draw (28 insns)
// ============================================================================
ACNH_HOT void hle_game_02a2b0c0(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint32_t x19      = (uint32_t)c->x[0];

    if (m_ld8(m, x19 + 0x194u) == 1u) {
        uint32_t cnt = m_ld32(m, x19 + 0x10u);
        if (cnt != 0u) {
            uint32_t arr = (uint32_t)m_ld64(m, x19 + 0x18u);
            do {
                c->x[0] = m_ld64(m, arr);
                t28_call_hle(c, hle_game_02a28b60, 0x02a28b60ull, 0x02a2b0f4ull);
                arr += 8u;
                cnt -= 1u;
            } while (cnt != 0u);
        }
    }

    uint32_t cnt2 = m_ld32(m, x19 + 0x20u);
    if (cnt2 != 0u) {
        uint32_t arr2 = (uint32_t)m_ld64(m, x19 + 0x28u);
        do {
            uint64_t obj = m_ld64(m, arr2);
            if (obj != 0ull) {
                c->x[0] = obj;
                t28_call_hle(c, hle_game_02a26070, 0x02a26070ull, 0x02a2b114ull);
            }
            arr2 += 8u;
            cnt2 -= 1u;
        } while (cnt2 != 0u);
    }

    c->x[30] = saved_lr;
}

// ============================================================================
// 15..21. 7 ModelScene Stage Pushers (0x02ad0c80..0x02ad0ed0)
// ============================================================================
ACNH_HOT void hle_game_02ad0c80(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0_32   = (uint32_t)c->x[0];
    int32_t  cnt     = (int32_t)m_ld32(m, x0_32 + 0x30u);
    if (cnt == 0) {
        return;
    }
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[1];
    uint32_t arr      = (uint32_t)m_ld64(m, x0_32 + 0x38u);
    uint64_t rem      = (uint64_t)(int64_t)cnt;
    do {
        c->x[0] = m_ld64(m, arr);
        c->x[1] = x19;
        t28_call_hle(c, hle_game_02aef8a0, 0x02aef8a0ull, 0x02ad0cb0ull);
        arr += 8u;
        rem -= 1ull;
    } while (rem != 0ull);
    c->x[30] = saved_lr;
}

ACNH_HOT void hle_game_02ad0cd0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x20      = c->x[0];
    uint64_t x19      = c->x[1];
    uint64_t x21      = x20 + 0x118ull;

    c->x[0] = x21;
    t28_call_hle(c, hle_game_029a25a0, 0x029a25a0ull, 0x02ad0cf4ull);

    m_st64(m, (uint32_t)x20 + 0x1a0u, x20 + 0x188ull);

    c->x[0] = x21;
    t28_call_hle(c, hle_game_029a25c0, 0x029a25c0ull, 0x02ad0d04ull);

    uint32_t fl  = m_ld32(m, (uint32_t)x20 + 8u);
    uint64_t arg = ((fl & 3u) == 3u) ? x19 : 0ull;
    int32_t  cnt = (int32_t)m_ld32(m, (uint32_t)x20 + 0x30u);
    if (cnt != 0) {
        uint32_t arr = (uint32_t)m_ld64(m, (uint32_t)x20 + 0x38u);
        uint64_t rem = (uint64_t)(int64_t)cnt;
        do {
            c->x[0] = m_ld64(m, arr);
            c->x[1] = arg;
            t28_call_hle(c, hle_game_02aef8d0, 0x02aef8d0ull, 0x02ad0d34ull);
            arr += 8u;
            rem -= 1ull;
        } while (rem != 0ull);
    }
    c->x[30] = saved_lr;
}

ACNH_ALWAYS_INLINE void t28_stage_pusher_common(Cpu *c, uint32_t mask,
                                                void (*fn)(Cpu *), uint64_t addr, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t x0_32   = (uint32_t)c->x[0];
    uint32_t fl      = m_ld32(m, x0_32 + 8u);
    uint64_t arg     = ((fl & mask) == mask) ? c->x[1] : 0ull;
    int32_t  cnt     = (int32_t)m_ld32(m, x0_32 + 0x30u);
    if (cnt == 0) {
        return;
    }
    uint64_t saved_lr = c->x[30];
    uint32_t arr      = (uint32_t)m_ld64(m, x0_32 + 0x38u);
    uint64_t rem      = (uint64_t)(int64_t)cnt;
    do {
        c->x[0] = m_ld64(m, arr);
        c->x[1] = arg;
        t28_call_hle(c, fn, addr, ret_lr);
        arr += 8u;
        rem -= 1ull;
    } while (rem != 0ull);
    c->x[30] = saved_lr;
}

ACNH_HOT void hle_game_02ad0d50(Cpu *c) {
    t28_stage_pusher_common(c, 0x05u, hle_game_02aef8e0, 0x02aef8e0ull, 0x02ad0d90ull);
}

ACNH_HOT void hle_game_02ad0db0(Cpu *c) {
    t28_stage_pusher_common(c, 0x05u, hle_game_02aef950, 0x02aef950ull, 0x02ad0df0ull);
}

ACNH_HOT void hle_game_02ad0e10(Cpu *c) {
    t28_stage_pusher_common(c, 0x09u, hle_game_02aefd90, 0x02aefd90ull, 0x02ad0e50ull);
}

ACNH_HOT void hle_game_02ad0e70(Cpu *c) {
    t28_stage_pusher_common(c, 0x11u, hle_game_02af11d0, 0x02af11d0ull, 0x02ad0eb0ull);
}

ACNH_HOT void hle_game_02ad0ed0(Cpu *c) {
    t28_stage_pusher_common(c, 0x21u, hle_game_02af1350, 0x02af1350ull, 0x02ad0f10ull);
}

// ============================================================================
// 22..29. 8 ModelScene Inner Helpers (0x02aef8a0..0x02af1350)
// ============================================================================
ACNH_HOT void hle_game_02aef8a0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x0 = c->x[0];
    uint64_t x1 = c->x[1];
    uint32_t w9 = m_ld32(m, (uint32_t)x0 + 0x55e4u);
    c->x[0] = x0 + 0x4d98ull;
    c->x[1] = ((w9 & 0xc0u) != 0xc0u) ? 1ull : 0ull;
    c->x[2] = x1;
    t28_tailcall(c, 0x02af9fe0ull);
}

ACNH_HOT void hle_game_02aef8d0(Cpu *c) {
    c->x[0] = c->x[0] + 0x4d98ull;
    t28_tailcall_hle(c, hle_game_02afa160, 0x02afa160ull);
}

ACNH_HOT void hle_game_02aef8e0(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x20      = c->x[0];
    uint64_t x19      = c->x[1];

    uint32_t cnt = m_ld32(m, (uint32_t)x20 + 0x108u);
    if (cnt != 0u) {
        uint64_t x21 = m_ld64(m, (uint32_t)x20 + 0x110u);
        do {
            c->x[0] = m_ld64(m, (uint32_t)x20 + 0x5628u);
            c->x[1] = x21;
            t28_call(c, 0x02b50250ull, 0x02aef910ull);
            x21 += 0x430ull;
            cnt -= 1u;
        } while (cnt != 0u);
    }

    c->x[0] = x20 + 0x4d98ull;
    c->x[1] = x19;
    t28_call(c, 0x02afa1e0ull, 0x02aef92cull);

    c->x[0]  = x20 + 0x15f8ull;
    c->x[1]  = x19;
    c->x[30] = saved_lr;
    t28_tailcall(c, 0x02b246f0ull);
}

ACNH_HOT void hle_game_02aef950(Cpu *c) {
    c->x[2] = 2ull;
    c->x[3] = 7ull;
    c->x[4] = 0ull;
    t28_tailcall_hle(c, hle_game_02aef960, 0x02aef960ull);
}

#ifndef GAME_HOT_HLE_STANDALONE
// Returns 1 iff the ModelScene job pool at x19+0x5700 dispatches through 0x02af3540
// (where kind=0 sub=10, kind=3 sub>=2, and kind=4 sub>=4 are proven unconditional no-ops).
static inline int t28_is_af3540_pool(const uint8_t *m, uint32_t x19_32) {
    uint32_t cap = m_ld32(m, x19_32 + 0x56f8u);
    if (cap == 0u) {
        return 0;
    }
    uint64_t base = m_ld64(m, x19_32 + 0x5700u);
    if (base == 0ull || (base >> 32) != 0ull) {
        return 0;
    }
    uint32_t vt = m_ldp32(m, (uint32_t)base);
    if (vt == 0u) {
        return 0;
    }
    return (m_ld64(m, vt + 0x10u) == 0x02af3540ull) ? 1 : 0;
}

static inline void t28_enque_model_job(Cpu *c, uint64_t x19, uint32_t x19_32,
                                       uint32_t slot_idx, uint32_t kind,
                                       uint32_t sub, uint32_t view_idx, uint64_t lr) {
    uint8_t *m    = c->mem;
    uint64_t base = m_ld64(m, x19_32 + 0x5700u);
    uint32_t cap  = m_ld32(m, x19_32 + 0x56f8u);
    uint64_t job  = (cap > slot_idx) ? (base + (uint64_t)((int64_t)(int32_t)slot_idx * 0x30ll)) : base;
    c->x[0] = x19 + 0x5630ull;
    c->x[1] = job;
    t28_call_hle(c, hle_game_029b6340, 0x029b6340ull, lr);

    base = m_ld64(m, x19_32 + 0x5700u);
    cap  = m_ld32(m, x19_32 + 0x56f8u);
    job  = (cap > slot_idx) ? (base + (uint64_t)((int64_t)(int32_t)slot_idx * 0x30ll)) : base;
    m_st32(m, (uint32_t)job + 0x20u, kind);
    m_st32(m, (uint32_t)job + 0x24u, sub);
    m_st32(m, (uint32_t)job + 0x28u, view_idx);
}
#endif

ACNH_HOT void hle_game_02aef960(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint32_t x19_32   = (uint32_t)x19;
    uint64_t wmgr     = c->x[1];
    uint32_t w23      = (uint32_t)c->x[2];
    uint32_t w28      = (uint32_t)c->x[3];
    uint32_t w20      = (uint32_t)c->x[4];

    if (w20 == 0u) {
        c->x[0] = x19 + 0x5630ull;
        t28_call_hle(c, hle_game_029b6380, 0x029b6380ull, 0x02aefa20ull);
    }

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave J Fix P1.3a: Skip 5 proven pure unconditional NO-OP jobs in 0x02af3540
    // (kind=0 sub=10, kind=3 sub>=2, kind=4 sub>=4) and schedule heaviest sub-jobs first
    // (LPT order) for Stage 6 (kind=2) and Stage 7 (kind=0) parallel waves!
    const int is_af3540 = (wmgr != 0ull) ? t28_is_af3540_pool(m, x19_32) : 0;
    if (is_af3540) {
        if (w23 > 1u) {
            uint32_t eff_w28 = w28;
            if (w23 == 3u && eff_w28 > 2u) {
                eff_w28 = 2u; // kind=3 sub>=2 is unconditional return in 0x02af3540
            } else if (w23 == 4u && eff_w28 > 4u) {
                eff_w28 = 4u; // kind=4 sub>=4 (4,5,6) is unconditional return in 0x02af3540
            }
            if (eff_w28 != 0u) {
                if (w23 == 2u && eff_w28 == 7u && wmgr != 0ull) {
                    // Stage 6 LPT: heaviest global tasks (LightPrePass/PostFx) first
                    static const uint8_t k_lpt_k2[7] = { 0u, 4u, 3u, 5u, 1u, 2u, 6u };
                    for (uint32_t idx = 0u; idx < 7u; idx++) {
                        t28_enque_model_job(c, x19, x19_32, w20 + idx, w23,
                                            (uint32_t)k_lpt_k2[idx], 0u, 0x02aef9dcull);
                    }
                    w20 += 7u;
                } else {
                    for (uint32_t w21 = 0u; w21 < eff_w28; w21++) {
                        t28_enque_model_job(c, x19, x19_32, w20 + w21, w23,
                                            w21, 0u, 0x02aef9dcull);
                    }
                    w20 += eff_w28;
                }
            }
        } else {
            if (w28 != 0u) {
                if (w23 == 0u && w28 == 12u && wmgr != 0ull) {
                    // Stage 7 LPT: heaviest view tasks (Shadow/EnvProbe/ViewCtx/PostFx8) first,
                    // skipping dead kind=0 sub=10 (case 10u: return in 0x02aefda0)!
                    static const uint8_t k_lpt_k0[11] = {
                        1u, 2u, 4u, 9u, 8u, 0u, 3u, 11u, 6u, 7u, 5u
                    };
                    for (uint32_t idx = 0u; idx < 11u; idx++) {
                        uint32_t sub   = (uint32_t)k_lpt_k0[idx];
                        uint32_t n_sub = m_ld32(m, x19_32 + 0x108u);
                        if (n_sub != 0u) {
                            uint64_t x22 = m_ld64(m, x19_32 + 0x110u) + 0x3c8ull;
                            for (uint32_t w21 = 0u; w21 < n_sub; w21++) {
                                if ((m_ld8(m, (uint32_t)x22) & 1u) != 0u) {
                                    t28_enque_model_job(c, x19, x19_32, w20, w23,
                                                        sub, w21, 0x02aefa80ull);
                                    w20 += 1u;
                                }
                                x22 += 0x430ull;
                            }
                        }
                    }
                } else {
                    for (uint32_t w25 = 0u; w25 < w28; w25++) {
                        if (w23 == 0u && w25 == 10u) {
                            continue; // kind=0 sub=10 is unconditional return in 0x02aefda0
                        }
                        uint32_t n_sub = m_ld32(m, x19_32 + 0x108u);
                        if (n_sub != 0u) {
                            uint64_t x22 = m_ld64(m, x19_32 + 0x110u) + 0x3c8ull;
                            for (uint32_t w21 = 0u; w21 < n_sub; w21++) {
                                if ((m_ld8(m, (uint32_t)x22) & 1u) != 0u) {
                                    t28_enque_model_job(c, x19, x19_32, w20, w23,
                                                        w25, w21, 0x02aefa80ull);
                                    w20 += 1u;
                                }
                                x22 += 0x430ull;
                            }
                        }
                    }
                }
            }
        }
    } else
#endif
    if (w23 > 1u) {
        if (w28 != 0u) {
            uint32_t w21 = 0u;
            do {
                uint32_t w26  = w20 + w21;
                uint64_t base = m_ld64(m, x19_32 + 0x5700u);
                uint32_t cap  = m_ld32(m, x19_32 + 0x56f8u);
                uint64_t job  = (cap > w26) ? (base + (uint64_t)((int64_t)(int32_t)w26 * 0x30ll)) : base;
                c->x[0] = x19 + 0x5630ull;
                c->x[1] = job;
                t28_call_hle(c, hle_game_029b6340, 0x029b6340ull, 0x02aef9dcull);

                base = m_ld64(m, x19_32 + 0x5700u);
                cap  = m_ld32(m, x19_32 + 0x56f8u);
                job  = (cap > w26) ? (base + (uint64_t)((int64_t)(int32_t)w26 * 0x30ll)) : base;
                m_st32(m, (uint32_t)job + 0x20u, w23);
                m_st32(m, (uint32_t)job + 0x24u, w21);
                m_st32(m, (uint32_t)job + 0x28u, 0u);
                w21 += 1u;
            } while (w21 != w28);
            w20 += w21;
        }
    } else {
        if (w28 != 0u) {
            for (uint32_t w25 = 0u; w25 < w28; w25++) {
                uint32_t n_sub = m_ld32(m, x19_32 + 0x108u);
                if (n_sub != 0u) {
                    uint64_t x22 = m_ld64(m, x19_32 + 0x110u) + 0x3c8ull;
                    for (uint32_t w21 = 0u; w21 < n_sub; w21++) {
                        if ((m_ld8(m, (uint32_t)x22) & 1u) != 0u) {
                            uint64_t base = m_ld64(m, x19_32 + 0x5700u);
                            uint32_t cap  = m_ld32(m, x19_32 + 0x56f8u);
                            uint64_t job  = (cap > w20) ? (base + (uint64_t)((int64_t)(int32_t)w20 * 0x30ll)) : base;
                            c->x[0] = x19 + 0x5630ull;
                            c->x[1] = job;
                            t28_call_hle(c, hle_game_029b6340, 0x029b6340ull, 0x02aefa80ull);

                            base = m_ld64(m, x19_32 + 0x5700u);
                            cap  = m_ld32(m, x19_32 + 0x56f8u);
                            job  = (cap > w20) ? (base + (uint64_t)((int64_t)(int32_t)w20 * 0x30ll)) : base;
                            w20 += 1u;
                            m_st32(m, (uint32_t)job + 0x20u, w23);
                            m_st32(m, (uint32_t)job + 0x24u, w25);
                            m_st32(m, (uint32_t)job + 0x28u, w21);
                        }
                        x22 += 0x430ull;
                    }
                }
            }
        }
    }

    if (wmgr != 0ull) {
        c->x[0]  = wmgr;
        c->x[1]  = 0x039ad5e1ull; // "ModelScene::calc"
        c->x[2]  = x19 + 0x5630ull;
        c->x[3]  = (uint64_t)m_ld32(m, m_ldp32(m, 0x04319908u));
        c->x[4]  = 0ull;
        c->x[5]  = 0ull;
        c->x[30] = saved_lr;
        t28_tailcall(c, 0x029b6b90ull);
        return;
    }

    if (w20 != 0u) {
        for (uint32_t w21 = 0u; w21 < w20; w21++) {
            uint64_t base = m_ld64(m, x19_32 + 0x5700u);
            uint32_t cap  = m_ld32(m, x19_32 + 0x56f8u);
            uint64_t job  = (cap > w21) ? (base + (uint64_t)((int64_t)(int32_t)w21 * 0x30ll)) : base;
            uint64_t fn   = m_ld64(m, m_ldp32(m, (uint32_t)job) + 0x10u);
            c->x[0] = job;
            t28_call(c, fn, 0x02aefb40ull);
        }
    }

    c->x[30] = saved_lr;
}

ACNH_HOT void hle_game_02aefd90(Cpu *c) {
    c->x[2] = 0ull;
    c->x[3] = 0xcull;
    c->x[4] = 0ull;
    t28_tailcall_hle(c, hle_game_02aef960, 0x02aef960ull);
}

ACNH_HOT void hle_game_02af11d0(Cpu *c) {
    uint64_t saved_lr = c->x[30];
    uint64_t x20      = c->x[0];
    uint64_t x19      = c->x[1];

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave J Fix P1.3a: Coalesce duplicate WorkerMgr::pushJobQueue(wmgr, x20+0x5630) for
    // kind=3 (sub=0,1; skip dead sub=2) + kind=1 (sub=0..3 per active view) into ONE push!
    if (x19 != 0ull && t28_is_af3540_pool(c->mem, (uint32_t)x20)) {
        const uint8_t *m = c->mem;
        uint32_t x20_32  = (uint32_t)x20;
        c->x[0] = x20 + 0x5630ull;
        t28_call_hle(c, hle_game_029b6380, 0x029b6380ull, 0x02aefa20ull);

        uint32_t slot = 0u;
        for (uint32_t sub = 0u; sub < 2u; sub++) {
            t28_enque_model_job(c, x20, x20_32, slot, 3u, sub, 0u, 0x02aef9dcull);
            slot += 1u;
        }
        for (uint32_t sub = 0u; sub < 4u; sub++) {
            uint32_t n_sub = m_ld32(m, x20_32 + 0x108u);
            if (n_sub != 0u) {
                uint64_t x22 = m_ld64(m, x20_32 + 0x110u) + 0x3c8ull;
                for (uint32_t vi = 0u; vi < n_sub; vi++) {
                    if ((m_ld8(m, (uint32_t)x22) & 1u) != 0u) {
                        t28_enque_model_job(c, x20, x20_32, slot, 1u, sub, vi, 0x02aefa80ull);
                        slot += 1u;
                    }
                    x22 += 0x430ull;
                }
            }
        }
        c->x[0]  = x19;
        c->x[1]  = 0x039ad5e1ull; // "ModelScene::calc"
        c->x[2]  = x20 + 0x5630ull;
        c->x[3]  = (uint64_t)m_ld32(m, m_ldp32(m, 0x04319908u));
        c->x[4]  = 0ull;
        c->x[5]  = 0ull;
        c->x[30] = saved_lr;
        t28_tailcall(c, 0x029b6b90ull);
        return;
    }
#endif

    c->x[2] = 3ull;
    c->x[3] = 3ull;
    c->x[4] = 0ull;
    t28_call_hle(c, hle_game_02aef960, 0x02aef960ull, 0x02af11f4ull);

    c->x[0]  = x20;
    c->x[1]  = x19;
    c->x[2]  = 1ull;
    c->x[3]  = 4ull;
    c->x[4]  = 3ull;
    c->x[30] = saved_lr;
    t28_tailcall_hle(c, hle_game_02aef960, 0x02aef960ull);
}

ACNH_HOT void hle_game_02af1350(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];

    c->x[2] = 4ull;
    c->x[3] = 7ull;
    c->x[4] = 0ull;
    t28_call_hle(c, hle_game_02aef960, 0x02aef960ull, 0x02af1370ull);

    uint64_t obj = m_ld64(m, (uint32_t)x19 + 0x55d8u);
    if (obj != 0ull) {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x68u);
        c->x[0]  = obj;
        c->x[1]  = x19;
        c->x[30] = saved_lr;
        t28_tailcall(c, fn);
        return;
    }

    c->x[0]  = 0ull;
    c->x[30] = saved_lr;
}

// ============================================================================
// 30..42. 13 Tiny MainScene::calc Callees (1..14 insns each)
// ============================================================================
ACNH_HOT void hle_game_010b2540(Cpu *c) {
    (void)c;
}

ACNH_HOT void hle_game_010cf220(Cpu *c) {
    (void)c;
}

ACNH_HOT void hle_game_017f6710(Cpu *c) {
    c->x[0] = 0ull;
    t28_tailcall_hle(c, hle_game_017f64a0, 0x017f64a0ull);
}

ACNH_HOT void hle_game_0148c520(Cpu *c) {
    c->x[0] = c->x[0] + 0x10ull;
#ifdef GAME_HOT_HLE_STANDALONE
    t28_tailcall(c, 0x0147c1d0ull);
#endif
}

// Wave Q8 Rank 5.2: 0x01876e70 (29i, Step #19 callee from 0x01851d00)
ACNH_HOT void hle_game_01876e70(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    if (__builtin_expect(m_ld8(m, x19 + 0x118u) != 0u, 0)) {
        uint64_t saved_lr = c->x[30];
        m_st8(m, x19 + 0x118u, 0u);
        c->x[0] = (uint64_t)x19;
        t28_call(c, 0x018754d0ull, 0x01876e94ull);
        c->x[30] = saved_lr;
    }
    uint32_t t0 = m_ld32(m, x19 + 0x134u) + 1u;
    m_st32(m, x19 + 0x134u, t0);
    if (m_ld8(m, x19 + 0x144u) == 0u) {
        uint32_t lim0 = m_ld32(m, x19 + 0x13cu);
        if (t0 > lim0) {
            m_st32(m, x19 + 0x134u, lim0);
        }
    }
    uint32_t t1 = m_ld32(m, x19 + 0x138u) + 1u;
    m_st32(m, x19 + 0x138u, t1);
    if (m_ld8(m, x19 + 0x145u) == 0u) {
        uint32_t lim1 = m_ld32(m, x19 + 0x140u);
        if (t1 > lim1) {
            m_st32(m, x19 + 0x138u, lim1);
        }
    }
}

// Wave Q8 Rank 5.2: 0x010b5f20 (5i pure leaf, Step #10 & t34 callee)
ACNH_HOT void hle_game_010b5f20(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t p8 = m_ldp32(m, 0x042d2598u);
    m_st16(m, (uint32_t)c->x[0], m_ld16(m, p8));
}

ACNH_HOT void hle_game_01851d00(Cpu *c) {
    c->x[0] = c->x[0] + 0x998ull;
#ifdef __WIIU__
    hle_game_01876e70(c);
#else
    t28_tailcall(c, 0x01876e70ull);
#endif
}

ACNH_HOT void hle_game_015652f0(Cpu *c) {
    c->x[0] = c->x[0] + 0x28ull;
    t28_tailcall_hle(c, hle_game_0154f1b0, 0x0154f1b0ull);
}

ACNH_HOT void hle_game_01ff1bf0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t obj = m_ld64(m, 0x042ffd28u);
    c->x[0] = obj;
#ifndef GAME_HOT_HLE_STANDALONE
    // Proven 5-insn idle early-out of 0x01ffcd80 (0x01ffcd94..0x01ffcdac -> 0x01ffcea8 ret):
    // When first byte of [obj+8] matches empty string byte at [*(0x042d0660)], returns immediately!
    if (__builtin_expect(obj != 0ull &&
                         m_ld8(m, m_ldp32(m, (uint32_t)obj + 8u)) ==
                         m_ld8(m, m_ldp32(m, 0x042d0660u)), 1)) {
        return;
    }
#endif
    t28_tailcall(c, 0x01ffcd80ull);
}

ACNH_HOT void hle_game_02665d20(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t obj = m_ld64(m, m_ldp32(m, 0x042d4110u));
    c->x[0] = obj;
#ifdef GAME_HOT_HLE_STANDALONE
    if (obj != 0ull) {
        t28_tailcall(c, 0x02f33560ull);
    }
#endif
}

ACNH_HOT void hle_game_01f1dae0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t obj = m_ld64(m, m_ldp32(m, 0x042d3d30u));
    if (obj != 0ull) {
        uint32_t a = (uint32_t)obj + 0x004fa3d0u;
        m_st32(m, a, m_ld32(m, a) | 0x400u);
    }
}

ACNH_HOT void hle_game_01f1db10(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t obj = m_ld64(m, m_ldp32(m, 0x042d3d30u));
    if (obj != 0ull) {
        uint32_t a = (uint32_t)obj + 0x004fa3d0u;
        m_st32(m, a, m_ld32(m, a) & ~0x400u);
    }
}

ACNH_HOT void hle_game_021014c0(Cpu *c) {
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q9-3B: Throttle steady-state non-placement idle scans in Step #17:
    //   - 0x02089140 (structure placement SM): instant 30 Hz on warmup (< 10 frames),
    //     instance change, cam-cut, pending transition ([s19+0x50] bit31==0 or [sm+0x20]!=0),
    //     state change, or any active placement state (sm_cur != 0 && sm_cur != -1);
    //     throttle steady-state idle check (sm_cur == 0) to 10 Hz (frame % 3 == 0).
    //   - 0x02082c90 (28-slot static building coord sync via 0x02080ee0): instant 30 Hz on
    //     warmup/transition/active placement; throttle steady-state idle to 2 Hz (frame % 15 == 0).
    const uint8_t *m = c->mem;
    static uint32_t s_t17_last_x19    = 0u;
    static uint32_t s_t17_heap_epoch  = 0u;
    static uint32_t s_t17_frame       = 0u;
    static uint32_t s_t17_last_sm_cur = 0xfffffffeu;
    uint32_t x19_32 = (uint32_t)x19;
    uint32_t cur_ep = rt_heap_destroy_epoch();
    bool cam_cd = acnh_perf_is_cam_cut_cooldown();
    if (x19_32 != s_t17_last_x19 || cur_ep != s_t17_heap_epoch || cam_cd) {
        s_t17_last_x19    = x19_32;
        s_t17_heap_epoch  = cur_ep;
        s_t17_frame       = 0u;
        s_t17_last_sm_cur = 0xfffffffeu;
    }
    int run_sm   = 1;
    int run_sync = 1;
    if (s_t17_frame >= 10u && !cam_cd && t28_va_ok(x19 + 0x18a0ull, 0x60ull)) {
        uint32_t s19     = x19_32 + 0x18a0u; // (x19 + 0x17f0) + 0xb0
        uint32_t w8      = m_ld32(m, s19 + 0x50u);
        uint32_t sm_cur  = m_ld32(m, s19 + 0x10u); // (s19 + 8) + 0x08
        uint8_t  sm_pend = m_ld8(m,  s19 + 0x28u); // (s19 + 8) + 0x20
        int idle_state = ((w8 & 0x80000000u) != 0u && sm_pend == 0u &&
                          sm_cur == s_t17_last_sm_cur &&
                          (sm_cur == 0u || sm_cur == 0xffffffffu));
        if (idle_state) {
            if (sm_cur == 0u && (s_t17_frame % 3u) != 0u) {
                run_sm = 0;
            }
            if ((s_t17_frame % 15u) != 0u) {
                run_sync = 0;
            }
        }
    }
    s_t17_frame++;

    if (run_sm) {
        c->x[0] = x19 + 0x17f0ull;
        t28_call_hle(c, hle_game_02089140, 0x02089140ull, 0x021014dcull);
        if (t28_va_ok(x19 + 0x18a0ull, 0x20ull)) {
            s_t17_last_sm_cur = m_ld32(m, x19_32 + 0x18b0u);
        }
    }

    c->x[30] = saved_lr;
    if (run_sync) {
        c->x[0] = x19 + 0x1408ull;
        t28_tailcall_hle(c, hle_game_02082c90, 0x02082c90ull);
    }
#else
    c->x[0] = x19 + 0x17f0ull;
    t28_call_hle(c, hle_game_02089140, 0x02089140ull, 0x021014dcull);

    c->x[0]  = x19 + 0x1408ull;
    c->x[30] = saved_lr;
    t28_tailcall_hle(c, hle_game_02082c90, 0x02082c90ull);
#endif
}

ACNH_HOT void hle_game_0156feb0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t cnt = m_ld32(m, (uint32_t)c->x[0] + 0x10u);
    if (cnt == 0u) {
        return;
    }
    uint64_t saved_lr = c->x[30];
    uint64_t ptr      = m_ld64(m, (uint32_t)c->x[0] + 0x18u);
    do {
        c->x[0] = ptr;
        t28_call_hle(c, hle_game_015726b0, 0x015726b0ull, 0x0156fed0ull);
        ptr += 0x18ull;
        cnt -= 1u;
    } while (cnt != 0u);
    c->x[30] = saved_lr;
}

// STRICTLY Core-1-only (SaveMgr / AcnhMain Step #16e)
ACNH_HOT void hle_game_01b12d30(Cpu *c) {
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q9-3B: Zero-behavior-change fast exits for idle sub-steps in Step #16e:
    //   1. 0x01af3200(x19 + 0x7658): NSO-verified 1-insn `ret` when idx == 0 (fn == 0x01af27b0).
    //   2. 0x01b262a0(x19 + 8): ALWAYS 30 Hz! Drives TalkMgr/MsgMgr typewriter & p10->vt[+0x20]
    //      unconditionally; throttling it slows Airport/Island dialogues 3.4x!
    //   3. 0x01b02870(x19 + 0x2988): exact no-op when nested list count <= 0 and async loader state != 1.
    const uint8_t *m = c->mem;
    uint32_t x19_32 = (uint32_t)x19;

    // 1. 0x01af3200(x19 + 0x7658)
    if (!t28_va_ok(x19 + 0x7690ull, 4ull) ||
        m_ld32(m, x19_32 + 0x7690u) != 0u) {
        c->x[0] = x19 + 0x7658ull;
        t28_call_hle(c, hle_game_01af3200, 0x01af3200ull, 0x01b12d4cull);
    }

    // 2. 0x01b262a0(x19 + 8) — ALWAYS 100% 30 Hz!
    c->x[0] = x19 + 8ull;
    t28_call_hle(c, hle_game_01b262a0, 0x01b262a0ull, 0x01b12d54ull);

    // 3. 0x01b02870(x19 + 0x2988)
    c->x[30] = saved_lr;
    if (!t28_va_ok(x19 + 0x2988ull, 0x68ull) ||
        (int32_t)m_ld32(m, x19_32 + 0x29e0u) >= 1 ||
        m_ld32(m, x19_32 + 0x29e8u) == 1u) {
        c->x[0] = x19 + 0x2988ull;
        t28_tailcall_hle(c, hle_game_01b02870, 0x01b02870ull);
    }
#else
    c->x[0] = x19 + 0x7658ull;
    t28_call_hle(c, hle_game_01af3200, 0x01af3200ull, 0x01b12d4cull);

    c->x[0] = x19 + 8ull;
    t28_call_hle(c, hle_game_01b262a0, 0x01b262a0ull, 0x01b12d54ull);

    c->x[0]  = x19 + 0x2988ull;
    c->x[30] = saved_lr;
    t28_tailcall_hle(c, hle_game_01b02870, 0x01b02870ull);
#endif
}

// ============================================================================
// Wave E (12 PCs): Remaining Cold Callees of MainScene::calc (0x01fe5dc0)
//   - 0x01e66b40, 0x01e66b60, 0x01e66950, 0x01e8b500 (#7)
//   - 0x0163e9a0, 0x016415f0 (#10)
//   - 0x014616d0 (#15 EventFlowMgr::calc)
//   - 0x01fe8230, 0x01ca3460 (#16)
//   - 0x011570e0, 0x011978b0 (#11 [[0x042d0de8]]->vt[+0x40])
//   - 0x01fed850 (#14 MainScene->vt[+0x98])
// ============================================================================

// 43. 0x01e66b40 (5 insns): PlayerIdIter::begin_x8 -> tail 0x01e665e0(x8, 1, 1, 0)
ACNH_HOT void hle_game_01e66b40(Cpu *c) {
    c->x[0] = c->x[8];
    c->x[1] = 1ull;
    c->x[2] = 1ull;
    c->x[3] = 0ull;
    t28_tailcall_hle(c, hle_game_01e665e0, 0x01e665e0ull);
}

// 44. 0x01e66b60 (14 insns): PlayerIdIter::end_x8 (inlines 3-insn leaf 0x01da3fb0)
ACNH_HOT void hle_game_01e66b60(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t dst = (uint32_t)c->x[8];
    m_st8(m, dst, 0xffu);
    m_st32(m, dst + 4u, 1u);
    m_st8(m, dst + 8u, 0u);
}

// 45. 0x01e66950 (21 insns): PlayerIdIter::operator!= (pure leaf; inlines 0x01da4020)
ACNH_HOT void hle_game_01e66950(Cpu *c) {
    const uint8_t *m = c->mem;
    uint8_t b1 = m_ld8(m, (uint32_t)c->x[1]);
    uint8_t b0 = m_ld8(m, (uint32_t)c->x[0]);
    uint32_t v1 = (b1 < 8u) ? (uint32_t)b1 : 0xffu;
    uint32_t v0 = (b0 < 8u) ? (uint32_t)b0 : 0xffu;
    c->x[0] = (v1 != v0) ? 1ull : 0ull;
}

// 46. 0x01e8b500 (57 insns): MainScene::calc #7
ACNH_HOT void hle_game_01e8b500(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint32_t self     = (uint32_t)c->x[0];

    uint32_t v = m_ld32(m, self + 0xd4cu);
    if (v != 0u) m_st32(m, self + 0xd4cu, v - 1u);
    v = m_ld32(m, self + 0xd30u);
    if (v != 0u) m_st32(m, self + 0xd30u, v - 1u);
    v = m_ld32(m, self + 0xd34u);
    if (v != 0u) m_st32(m, self + 0xd34u, v - 1u);

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sp32;

    c->x[8] = (uint64_t)(sp32 + 0x20u);
    t28_call_hle(c, hle_game_01e66b40, 0x01e66b40ull, 0x01e8b548ull);

    c->x[8] = (uint64_t)(sp32 + 0x10u);
    t28_call_hle(c, hle_game_01e66b60, 0x01e66b60ull, 0x01e8b550ull);

    c->x[0] = (uint64_t)sp32;
    c->x[1] = (uint64_t)(sp32 + 0x20u);
    t28_call_hle(c, hle_game_01da3fc0, 0x01da3fc0ull, 0x01e8b55cull);

    m_st8(m, sp32 + 8u, m_ld8(m, sp32 + 0x28u));
    m_st32(m, sp32 + 4u, m_ld32(m, sp32 + 0x24u));

    c->x[0] = (uint64_t)sp32;
    c->x[1] = (uint64_t)(sp32 + 0x10u);
    t28_call_hle(c, hle_game_01e66950, 0x01e66950ull, 0x01e8b578ull);
    while ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)(sp32 + 0x38u);
        c->x[1] = (uint64_t)sp32;
        t28_call_hle(c, hle_game_01da3fc0, 0x01da3fc0ull, 0x01e8b5a4ull);

        c->x[0] = (uint64_t)(sp32 + 0x38u);
        t28_call(c, 0x01eab780ull, 0x01e8b5acull);
        uint64_t r = c->x[0];
        if (r != 0ull) {
            c->x[0] = r + 0x10ull;
            t28_call(c, 0x01ea6240ull, 0x01e8b5bcull);
            if ((c->x[0] & 1ull) != 0ull) {
                t28_call(c, 0x01f1d850ull, 0x01e8b5c4ull);
            }
            if (m_ld32(m, (uint32_t)r + 0x4d8u) != 0u) {
                t28_call(c, 0x01f1d850ull, 0x01e8b5d0ull);
            }
        }

        c->x[0] = (uint64_t)sp32;
        t28_call_hle(c, hle_game_01e66810, 0x01e66810ull, 0x01e8b588ull);

        c->x[0] = (uint64_t)sp32;
        c->x[1] = (uint64_t)(sp32 + 0x10u);
        t28_call_hle(c, hle_game_01e66950, 0x01e66950ull, 0x01e8b594ull);
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 47. 0x0163e9a0 (21 insns): FieldGridMgr::flipAll6Grids (6x direct weak hle_game_014de3a0)
ACNH_HOT void hle_game_0163e9a0(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];

    c->x[0] = m_ld64(m, 0x042d6cd0u);
    t28_call_hle(c, hle_game_014de3a0, 0x014de3a0ull, 0x0163e9b4ull);

    c->x[0] = m_ld64(m, 0x042d7438u);
    t28_call_hle(c, hle_game_014de3a0, 0x014de3a0ull, 0x0163e9c0ull);

    c->x[0] = m_ld64(m, 0x042d7430u);
    t28_call_hle(c, hle_game_014de3a0, 0x014de3a0ull, 0x0163e9ccull);

    c->x[0] = m_ld64(m, 0x042e6d48u);
    t28_call_hle(c, hle_game_014de3a0, 0x014de3a0ull, 0x0163e9d8ull);

    c->x[0] = m_ld64(m, 0x042d6cd8u);
    t28_call_hle(c, hle_game_014de3a0, 0x014de3a0ull, 0x0163e9e4ull);

    c->x[0]  = m_ld64(m, 0x042e6d50u);
    c->x[30] = saved_lr;
    t28_tailcall_hle(c, hle_game_014de3a0, 0x014de3a0ull);
}

// 48. 0x016415f0 (33 insns): MainScene::calc #10
ACNH_HOT void hle_game_016415f0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x30ull);
    c->sp             = (uint64_t)sp32;
    uint64_t x19      = c->x[0];

    t28_call_hle(c, hle_game_0163e9a0, 0x0163e9a0ull, 0x01641608ull);

    m_st32(m, sp32 + 8u, 0x12u);
    c->x[0] = (uint64_t)(sp32 + 8u);
    t28_call_hle(c, hle_game_01fe8ab0, 0x01fe8ab0ull, 0x01641618ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = x19;
        t28_call(c, 0x01641680ull, 0x01641624ull);
    }

    if (m_ld8(m, (uint32_t)x19 + 0x68u) != 0u) {
        uint64_t mgr = m_ld64(m, m_ldp32(m, 0x042d0780u));
        uint64_t p   = m_ld64(m, (uint32_t)mgr + 0x100u);
        if (p != 0ull) {
            c->x[0] = p;
            c->x[1] = x19 + 0x40ull;
            c->x[2] = x19 + 0x6aull;
            c->x[3] = 0ull;
            t28_call(c, 0x0168ff10ull, 0x01641654ull);
            if ((c->x[0] & 1ull) != 0ull) {
                m_st8(m, (uint32_t)x19 + 0x68u, 0u);
                c->x[0] = x19 + 0x6aull;
                t28_call_hle(c, hle_game_010b5f20, 0x010b5f20ull, 0x01641664ull);
            }
        }
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 49. 0x014616d0 (24 insns): EventFlowMgr::calc (MainScene::calc #15)
ACNH_HOT void hle_game_014616d0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint32_t self32   = (uint32_t)x19;

#ifndef GAME_HOT_HLE_STANDALONE
    // Proven early-out in 0x01461730 (0x01461750..0x0146176c -> 0x01461a24 epilogue):
    // When bit 0 of [self+0xdf40] is set OR request list is empty ([self+0x168] == self+0x160),
    // 0x01461730 returns immediately with 0 writes.
    if ((m_ld8(m, self32 + 0xdf40u) & 1u) == 0u &&
        m_ld64(m, self32 + 0x168u) != (x19 + 0x160ull)) {
        c->x[0] = x19;
        t28_call(c, 0x01461730ull, 0x014616e4ull);
    }
#else
    c->x[0] = x19;
    t28_call(c, 0x01461730ull, 0x014616e4ull);
#endif

    uint64_t x20 = m_ld64(m, self32 + 0x1d90u);
    if (x20 != 0ull) {
        c->x[0] = x20;
        t28_call_hle(c, hle_game_01462f80, 0x01462f80ull, 0x014616f4ull);
        if (m_ld32(m, (uint32_t)x20 + 8u) == 5u) {
            if (m_ld64(m, self32 + 0x1da0u) == x20) {
                m_st64(m, self32 + 0x1da0u, 0ull);
            }
            uint64_t vfn0 = m_ld64(m, m_ldp32(m, (uint32_t)x20));
            c->x[0] = x20;
            t28_call(c, vfn0, 0x01461720ull);
            m_st64(m, self32 + 0x1d90u, 0ull);
        }
    }

    c->x[30] = saved_lr;
}

#ifndef GAME_HOT_HLE_STANDALONE
// Exact inlined 0x01001bf0: MurmurHash3_32 over NUL-terminated guest C string
ACNH_ALWAYS_INLINE uint32_t t28_murmur3_32_cstr(const uint8_t *m, uint32_t s_va, uint32_t seed) {
    uint32_t h1  = seed;
    uint32_t len = 0u;
    uint8_t  b0  = m_ld8(m, s_va);
    if (b0 != 0u) {
        for (;;) {
            uint8_t b1 = m_ld8(m, s_va + len + 1u);
            if (b1 == 0u) {
                uint32_t k1 = (uint32_t)b0 * 0xcc9e2d51u;
                k1 = ((k1 << 15) | (k1 >> 17)) * 0x1b873593u;
                h1 ^= k1;
                len += 1u;
                break;
            }
            uint8_t b2 = m_ld8(m, s_va + len + 2u);
            if (b2 == 0u) {
                uint32_t k1 = ((uint32_t)b0 | ((uint32_t)b1 << 8)) * 0xcc9e2d51u;
                k1 = ((k1 << 15) | (k1 >> 17)) * 0x1b873593u;
                h1 ^= k1;
                len += 2u;
                break;
            }
            uint8_t b3 = m_ld8(m, s_va + len + 3u);
            if (b3 == 0u) {
                uint32_t k1 = ((uint32_t)b0 | ((uint32_t)b1 << 8) | ((uint32_t)b2 << 16)) * 0xcc9e2d51u;
                k1 = ((k1 << 15) | (k1 >> 17)) * 0x1b873593u;
                h1 ^= k1;
                len += 3u;
                break;
            }
            uint32_t k1 = (uint32_t)b0 | ((uint32_t)b1 << 8) |
                          ((uint32_t)b2 << 16) | ((uint32_t)b3 << 24);
            k1 *= 0xcc9e2d51u;
            k1 = ((k1 << 15) | (k1 >> 17)) * 0x1b873593u;
            h1 ^= k1;
            h1 = ((h1 << 13) | (h1 >> 19)) * 5u + 0xe6546b64u;
            len += 4u;
            b0 = m_ld8(m, s_va + len);
            if (b0 == 0u) break;
        }
    }
    h1 ^= len;
    h1 ^= h1 >> 16;
    h1 *= 0x85ebca6bu;
    h1 ^= h1 >> 13;
    h1 *= 0xc2b2ae35u;
    h1 ^= h1 >> 16;
    return h1;
}
#endif

// 50. 0x01fe8230 (13 insns): Scene::isMainSceneActive
ACNH_HOT void hle_game_01fe8230(Cpu *c) {
#ifndef GAME_HOT_HLE_STANDALONE
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    // Inlined 0x02f027b0: x8 = [[0x042d0c88]]; if (!x8 || ![x8 + 0x330]) return 0;
    uint32_t sm_slot = m_ldp32(m, 0x042d0c88u);
    if (__builtin_expect(sm_slot == 0u, 0)) {
        t28_call(c, 0x02f027b0ull, 0x01fe823cull);
        if (c->x[0] != 0ull) {
            t28_call(c, 0x02f02870ull, 0x01fe8244ull);
            c->x[1] = 0ull;
            t28_call(c, 0x01001bf0ull, 0x01fe824cull);
            c->x[0] = ((uint32_t)c->x[0] == 0x758f7eafu) ? 1ull : 0ull;
        }
        c->x[30] = saved_lr;
        return;
    }
    uint32_t sm = m_ldp32(m, sm_slot);
    if (sm == 0u || m_ld64(m, sm + 0x330u) == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    // Inlined 0x02f02870: obj = [[0x042d08d8]]; w1 = [sm + 0x338]; s_va = *[obj->vt[+0x18](obj, w1)]
    uint64_t obj = m_ld64(m, m_ldp32(m, 0x042d08d8u));
    uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x18u);
    c->x[0] = obj;
    c->x[1] = (uint64_t)m_ld32(m, sm + 0x338u);
    t28_call(c, fn, 0x02f028a0ull);
    uint32_t s_va = m_ldp32(m, (uint32_t)c->x[0]);
    uint32_t h1   = t28_murmur3_32_cstr(m, s_va, 0u);
    c->x[0]  = (h1 == 0x758f7eafu) ? 1ull : 0ull;
    c->x[30] = saved_lr;
#else
    uint64_t saved_lr = c->x[30];
    t28_call(c, 0x02f027b0ull, 0x01fe823cull);
    if (c->x[0] != 0ull) {
        t28_call(c, 0x02f02870ull, 0x01fe8244ull);
        c->x[1] = 0ull;
        t28_call(c, 0x01001bf0ull, 0x01fe824cull);
        c->x[0] = ((uint32_t)c->x[0] == 0x758f7eafu) ? 1ull : 0ull;
    }
    c->x[30] = saved_lr;
#endif
}

// 51. 0x01ca3460 (38 insns): MainScene::calc #16
ACNH_HOT void hle_game_01ca3460(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];

    t28_call_hle(c, hle_game_01fe8230, 0x01fe8230ull, 0x01ca3474ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[30] = saved_lr;
        return;
    }

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q8 Rank 5.1 + Wave Q13 Idle Dialogue-Free 15 Hz Gate:
    //   - Slow scans (0x01ca3760, 0x01d26b70, 0x01d29710) stay 6 Hz (1 in 5 frames).
    //   - Strictly when ev == 0 && [x19+0x15638] == 0 (no active dialogue/talk timers) on
    //     dense Island gov >= 3 (!cam_cut): decimate 0x01ca3500 (NpcTalkMgr::updateActivePlayers)
    //     and 0x01bdb290 to 15 Hz (wakes IMMEDIATELY at 30 Hz on ev != 0 or any active talk/entry!).
    //   - Step #16e 0x01b12d30 -> 0x01b262a0 (TalkMgr) remains strictly 30 Hz!
    static uint32_t s_ca3460_frame      = 0u;
    static uint32_t s_ca3460_last_x19   = 0u;
    static uint32_t s_ca3460_heap_epoch = 0u;
    uint32_t x19_32 = (uint32_t)x19;
    uint32_t cur_ep = rt_heap_destroy_epoch();
    if (x19_32 != s_ca3460_last_x19 || cur_ep != s_ca3460_heap_epoch) {
        s_ca3460_last_x19   = x19_32;
        s_ca3460_heap_epoch = cur_ep;
        s_ca3460_frame      = 0u;
    }
    const uint32_t f_cur       = s_ca3460_frame++;
    const int run_slow_6hz     = (f_cur < 10u) || ((f_cur % 5u) == 0u);
    const int idle_15hz_gate   = (f_cur >= 10u) &&
                                 !t28_ev_active(m) &&
                                 t28_va_ok(x19 + 0x15638ull, 4ull) &&
                                 m_ld32(m, x19_32 + 0x15638u) == 0u &&
                                 acnh_perf_dense_island_active() &&
                                 (acnh_perf_cpu_gov_level() >= 3u || acnh_perf_prop_gov_level() >= 3u) &&
                                 !acnh_perf_is_cam_cut_cooldown();
    const int run_idle_15hz    = !idle_15hz_gate || ((f_cur & 1u) == 0u);
#endif

#ifndef GAME_HOT_HLE_STANDALONE
    if (run_idle_15hz)
#endif
    {
        c->x[0] = x19;
        t28_call_hle(c, hle_game_01ca3500, 0x01ca3500ull, 0x01ca3480ull);
    }

#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = x19 + 0x2968ull;
    t28_call(c, 0x010e4d50ull, 0x01ca348cull);

    c->x[0] = x19 + 0x2db0ull;
    t28_call(c, 0x010e4d50ull, 0x01ca3498ull);
#endif

#ifndef GAME_HOT_HLE_STANDALONE
    if (run_slow_6hz)
#endif
    {
        t28_call_hle(c, hle_game_01d1fcf0, 0x01d1fcf0ull, 0x01ca349cull);
        t28_call_hle(c, hle_game_01d26b70, 0x01d26b70ull, 0x01ca34a0ull);
    }

    t28_call_hle(c, hle_game_01d1fcf0, 0x01d1fcf0ull, 0x01ca34a4ull);
    c->x[1] = 0ull;
    c->x[2] = 0ull;
    c->x[3] = 0ull;
    t28_call_hle(c, hle_game_01d23660, 0x01d23660ull, 0x01ca34b4ull);

#ifndef GAME_HOT_HLE_STANDALONE
    if (run_slow_6hz)
#endif
    {
        t28_call_hle(c, hle_game_01d1fcf0, 0x01d1fcf0ull, 0x01ca34b8ull);
        t28_call_hle(c, hle_game_01d29710, 0x01d29710ull, 0x01ca34bcull);
    }

#ifndef GAME_HOT_HLE_STANDALONE
    if (run_idle_15hz)
#endif
    {
        c->x[0] = x19 + 0xd00ull;
        t28_call_hle(c, hle_game_01bdb290, 0x01bdb290ull, 0x01ca34c4ull);
    }

#ifndef GAME_HOT_HLE_STANDALONE
    if (run_slow_6hz)
#endif
    {
        c->x[0] = x19;
        t28_call_hle(c, hle_game_01ca3760, 0x01ca3760ull, 0x01ca34ccull);
    }

    c->x[0] = x19;
    t28_call_hle(c, hle_game_01ca3820, 0x01ca3820ull, 0x01ca34d4ull);

    c->x[0]  = m_ld64(m, m_ldp32(m, 0x042d3e50u));
    c->x[30] = saved_lr;
    t28_tailcall_hle(c, hle_game_01cc2ae0, 0x01cc2ae0ull);
}

// 52. 0x011570e0 (16 insns): callee of 0x011978b0
ACNH_HOT void hle_game_011570e0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x20ull);
    c->sp             = (uint64_t)sp32;
    uint32_t x19      = (uint32_t)c->x[0];

    m_st32(m, sp32 + 8u, 3u);
    c->x[0] = (uint64_t)(sp32 + 8u);
    t28_call_hle(c, hle_game_01fe8ab0, 0x01fe8ab0ull, 0x01157100ull);
    if ((c->x[0] & 1ull) != 0ull && m_ld8(m, x19 + 0xf20u) != 0u) {
        t28_call(c, 0x0156d720ull, 0x01157110ull);
        m_st8(m, x19 + 0xf20u, 0u);
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 53. 0x011978b0 (13 insns): MainScene::calc #11 [[0x042d0de8]]->vt[+0x40]
ACNH_HOT void hle_game_011978b0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x19     = c->x[0];
    if (m_ld8(m, (uint32_t)x19 + 0xf60u) != 0u) {
        return;
    }
    uint64_t saved_lr = c->x[30];
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = x19 + 8ull;
    t28_call(c, 0x0118d860ull, 0x011978d4ull);
#endif
    c->x[0]  = x19 + 0x28ull;
    c->x[30] = saved_lr;
    t28_tailcall_hle(c, hle_game_011570e0, 0x011570e0ull);
}

// 54. 0x01fed850 (22 insns): MainScene::calc #14 MainScene->vt[+0x98]
ACNH_HOT void hle_game_01fed850(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d1a38u));
    t28_call_hle(c, hle_game_01201170, 0x01201170ull, 0x01fed868ull);

#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d1cd8u));
    t28_call(c, 0x010f69a0ull, 0x01fed878ull);
#endif

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d79e0u));
    t28_call_hle(c, hle_game_011f3d40, 0x011f3d40ull, 0x01fed888ull);

    uint64_t opt = m_ld64(m, m_ldp32(m, 0x042faa38u));
    c->x[30] = saved_lr;
    if (opt != 0ull) {
        c->x[0] = opt;
        t28_tailcall_hle(c, hle_game_01d18dd0, 0x01d18dd0ull);
    }
}

// ============================================================================
// Wave F Eng 5 (23 PCs):
//   - EventFlowMgr COLD tick dispatchers (5 PCs):
//     0x01462f80, 0x01463130, 0x014638a0, 0x01463450, 0x01463740
//   - MainScene::vfn_98 COLD callees (2 PCs): 0x01201170, 0x01d18dd0
//   - MainScene::calc #16 hot subs (4 PCs): 0x01d1fcf0, 0x01ca3760, 0x01ca3820, 0x01d29710
//   - TaskMgr / Framework COLD thunks & dispatchers (12 PCs):
//     0x02c703a0..0x02c703f0, 0x02977c50, 0x02977d00, 0x02977e30, 0x02978330,
//     0x02979420, 0x0297cc70
// ============================================================================

// 55. 0x01462f80 (107 insns): EventFlow::tickStateMachine (direct-calls 4 COLD ticks)
ACNH_HOT void hle_game_01462f80(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x30ull);
    c->sp             = (uint64_t)sp32;

    uint64_t x19   = c->x[0];
    uint32_t x19_32 = (uint32_t)x19;
    uint32_t w0    = m_ld32(m, x19_32 + 8u);

    if (w0 == 1u) {
        c->x[0] = x19;
        t28_call_hle(c, hle_game_01463130, 0x01463130ull, 0x01462fd8ull);
        uint32_t r = (uint32_t)c->x[0];
        if (r == 6u) {
            w0 = m_ld32(m, x19_32 + 8u);
            m_st32(m, x19_32 + 0xcu, m_ld32(m, x19_32 + 0xcu) + 1u);
        } else {
            w0 = r;
            m_st32(m, x19_32 + 8u, w0);
            m_st32(m, x19_32 + 0xcu, 0u);
        }
    }

    if (w0 == 2u) {
        c->x[0] = x19;
        t28_call_hle(c, hle_game_014638a0, 0x014638a0ull, 0x01462ffcull);
        if ((c->x[0] & 1ull) == 0ull) {
            m_st32(m, sp32 + 0x18u, 4u);
            c->x[0] = x19 + 0x2de8ull;
            c->x[1] = (uint64_t)(sp32 + 0x18u);
            t28_call(c, 0x01465300ull, 0x01463118ull);
            w0 = 5u;
            m_st32(m, x19_32 + 8u, 5u);
            m_st32(m, x19_32 + 0xcu, 0u);
        } else {
            c->x[0] = x19 + 0xb0ull;
            c->x[1] = x19 + 0x4b08ull;
            t28_call(c, 0x0144b360ull, 0x01463010ull);
            if ((c->x[0] & 1ull) != 0ull) {
                m_st32(m, sp32, 5u);
                c->x[0] = x19 + 0x2de8ull;
                c->x[1] = (uint64_t)sp32;
                t28_call(c, 0x01465300ull, 0x01463030ull);
                w0 = 3u;
                m_st32(m, x19_32 + 8u, 3u);
                m_st32(m, x19_32 + 0xcu, 0u);
            } else {
                m_st32(m, sp32 + 8u, 4u);
                c->x[0] = x19 + 0x2de8ull;
                c->x[1] = (uint64_t)(sp32 + 8u);
                t28_call(c, 0x01465300ull, 0x01463118ull);
                w0 = 5u;
                m_st32(m, x19_32 + 8u, 5u);
                m_st32(m, x19_32 + 0xcu, 0u);
            }
        }
    }

    if (w0 == 3u) {
        c->x[0] = x19;
        t28_call_hle(c, hle_game_01463450, 0x01463450ull, 0x01463048ull);
        uint32_t r = (uint32_t)c->x[0];
        if (r == 6u) {
            w0 = m_ld32(m, x19_32 + 8u);
            m_st32(m, x19_32 + 0xcu, m_ld32(m, x19_32 + 0xcu) + 1u);
        } else {
            w0 = r;
            m_st32(m, x19_32 + 8u, w0);
            m_st32(m, x19_32 + 0xcu, 0u);
        }
    }

    if (w0 == 4u) {
        c->x[0] = x19;
        t28_call_hle(c, hle_game_01463740, 0x01463740ull, 0x0146306cull);
        uint32_t r = (uint32_t)c->x[0];
        if (r == 6u) {
            w0 = m_ld32(m, x19_32 + 8u);
            m_st32(m, x19_32 + 0xcu, m_ld32(m, x19_32 + 0xcu) + 1u);
        } else {
            w0 = r;
            m_st32(m, x19_32 + 8u, w0);
            m_st32(m, x19_32 + 0xcu, 0u);
        }
    }

    if (w0 == 5u) {
        if (m_ld32(m, x19_32 + 0xcu) == 0u) {
            c->x[0] = x19 + 0xb0ull;
            t28_call(c, 0x0144b4f0ull, 0x01463098ull);
            if (m_ld32(m, x19_32 + 0x2ea0u) == 0u) {
                t28_call(c, 0x0265fee0ull, 0x014630a4ull);
            }
        }
        m_st32(m, x19_32 + 0xcu, m_ld32(m, x19_32 + 0xcu) + 1u);
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 56. 0x01463130 (198 insns): EventFlow::tickState1 (init/load)
ACNH_HOT void hle_game_01463130(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x130ull);
    c->sp             = (uint64_t)sp32;

    uint64_t x19    = c->x[0];
    uint32_t x19_32 = (uint32_t)x19;
    uint32_t ret_st = 6u;

    if (m_ld32(m, x19_32 + 0xcu) == 0u) {
        // [x19 + 0x2df0]->vt[+0x18]()
        {
            uint64_t fn = m_ld64(m, m_ldp32(m, x19_32 + 0x2df0u) + 0x18u);
            c->x[0] = x19 + 0x2df0ull;
            t28_call(c, fn, 0x014631b4ull);
        }
        uint64_t vt_str = m_ld64(m, 0x042d0668u) + 0x10ull;
        m_st64(m, sp32 + 0xd0u, vt_str);
        m_st64(m, sp32 + 0xd8u, m_ld64(m, x19_32 + 0x2df8u));

        // [x19 + 0x2e48]->vt[+0x18]()
        {
            uint64_t fn = m_ld64(m, m_ldp32(m, x19_32 + 0x2e48u) + 0x18u);
            c->x[0] = x19 + 0x2e48ull;
            t28_call(c, fn, 0x014631dcull);
        }
        uint64_t s2_ptr = m_ld64(m, x19_32 + 0x2e50u);
        m_st64(m, sp32 + 0xc0u, vt_str);
        m_st64(m, sp32 + 0xc8u, s2_ptr);

        uint64_t empty_ptr = m_ld64(m, 0x042d0660u);
        uint8_t  term_ch   = m_ld8(m, (uint32_t)empty_ptr);
        if (m_ld8(m, (uint32_t)s2_ptr) == term_ch) {
            c->x[0] = (uint64_t)(sp32 + 0xc0u);
            c->x[1] = 0x04419a88ull;
            t28_call_hle(c, hle_game_029904f0, 0x029904f0ull, 0x0146320cull);
        }

        if (m_ld32(m, x19_32 + 0x2ea0u) == 0u) {
            m_st64(m, sp32 + 0xa0u, vt_str);
            m_st64(m, sp32 + 0xa8u, empty_ptr);
            m_st64(m, sp32 + 0xb0u, vt_str);
            m_st64(m, sp32 + 0xb8u, empty_ptr);

            uint64_t fn = m_ld64(m, m_ldp32(m, sp32 + 0xd0u) + 0x18u);
            c->x[0] = (uint64_t)(sp32 + 0xd0u);
            t28_call(c, fn, 0x01463238ull);

            c->x[0] = (uint64_t)(sp32 + 8u);
            c->x[1] = 0x039ba472ull;
            c->x[2] = m_ld64(m, sp32 + 0xd8u);
            t28_call(c, 0x010568c0ull, 0x0146324cull);

            c->x[0] = (uint64_t)(sp32 + 0xb0u);
            c->x[1] = (uint64_t)(sp32 + 8u);
            t28_call_hle(c, hle_game_029904f0, 0x029904f0ull, 0x01463258ull);

            c->x[0] = (uint64_t)(sp32 + 0xa0u);
            c->x[1] = (uint64_t)(sp32 + 8u);
            t28_call_hle(c, hle_game_029904f0, 0x029904f0ull, 0x01463264ull);

            c->x[0] = (uint64_t)(sp32 + 0xa0u);
            t28_call(c, 0x0265fec0ull, 0x0146326cull);
        }

        // Copy string 1 ([sp+0xd0]) -> [x19+0x2ed8] (cap [x19+0x2ee0])
        {
            uint64_t dst1 = m_ld64(m, x19_32 + 0x2ed8u);
            uint64_t fn   = m_ld64(m, m_ldp32(m, sp32 + 0xd0u) + 0x18u);
            c->x[0] = (uint64_t)(sp32 + 0xd0u);
            t28_call(c, fn, 0x01463284ull);
            uint64_t src1 = m_ld64(m, sp32 + 0xd8u);
            if (dst1 != src1) {
                fn = m_ld64(m, m_ldp32(m, sp32 + 0xd0u) + 0x18u);
                c->x[0] = (uint64_t)(sp32 + 0xd0u);
                t28_call(c, fn, 0x014632a0ull);
                uint32_t s9  = (uint32_t)m_ld64(m, sp32 + 0xd8u);
                uint32_t len = t28_calc_len_term(m, s9, term_ch);
                int32_t  cap = (int32_t)m_ld32(m, x19_32 + 0x2ee0u);
                int32_t  n   = ((int32_t)len < cap) ? (int32_t)len : (cap - 1);
                c->x[0] = dst1;
                c->x[1] = src1;
                c->x[2] = (uint64_t)(int64_t)n;
                t28_call(c, 0x0320e430ull, 0x01463328ull);
                m_st8(m, (uint32_t)(dst1 + (uint64_t)(int64_t)n), term_ch);
            }
        }

        // Copy string 2 ([sp+0xc0]) -> [x19+0x2f30] (cap [x19+0x2f38])
        {
            uint64_t dst2 = m_ld64(m, x19_32 + 0x2f30u);
            uint64_t fn   = m_ld64(m, m_ldp32(m, sp32 + 0xc0u) + 0x18u);
            c->x[0] = (uint64_t)(sp32 + 0xc0u);
            t28_call(c, fn, 0x01463344ull);
            uint64_t src2 = m_ld64(m, sp32 + 0xc8u);
            if (dst2 != src2) {
                fn = m_ld64(m, m_ldp32(m, sp32 + 0xc0u) + 0x18u);
                c->x[0] = (uint64_t)(sp32 + 0xc0u);
                t28_call(c, fn, 0x01463360ull);
                uint32_t s9  = (uint32_t)m_ld64(m, sp32 + 0xc8u);
                uint32_t len = t28_calc_len_term(m, s9, term_ch);
                int32_t  cap = (int32_t)m_ld32(m, x19_32 + 0x2f38u);
                int32_t  n   = ((int32_t)len < cap) ? (int32_t)len : (cap - 1);
                c->x[0] = dst2;
                c->x[1] = src2;
                c->x[2] = (uint64_t)(int64_t)n;
                t28_call(c, 0x0320e430ull, 0x014633d8ull);
                m_st8(m, (uint32_t)(dst2 + (uint64_t)(int64_t)n), term_ch);
            }
        }

        c->x[0] = x19 + 0x2eb8ull;
        if (m_ld32(m, x19_32 + 0x2ea0u) == 1u) {
            t28_call(c, 0x01465e40ull, 0x014633f0ull);
        } else {
            t28_call(c, 0x01465ad0ull, 0x014633fcull);
        }
        if ((c->x[0] & 1ull) == 0ull) {
            m_st8(m, x19_32 + 0x5884u, (uint8_t)(m_ld8(m, x19_32 + 0x5884u) | 1u));
            m_st32(m, sp32 + 8u, 4u);
            c->x[0] = x19 + 0x2de8ull;
            c->x[1] = (uint64_t)(sp32 + 8u);
            t28_call(c, 0x01465300ull, 0x01463428ull);
            ret_st = 5u;
            goto out_3130;
        }
    }

    c->x[0] = x19 + 0x2eb8ull;
    t28_call(c, 0x014661e0ull, 0x01463164ull);
    {
        uint32_t r = (uint32_t)c->x[0];
        if (r == 1u) {
            m_st8(m, x19_32 + 0x5884u, (uint8_t)(m_ld8(m, x19_32 + 0x5884u) | 1u));
            m_st32(m, sp32 + 8u, 4u);
            c->x[0] = x19 + 0x2de8ull;
            c->x[1] = (uint64_t)(sp32 + 8u);
            t28_call(c, 0x01465300ull, 0x01463428ull);
            ret_st = 5u;
        } else if ((m_ld32(m, x19_32 + 0x2ea0u) | r) == 0u) {
            t28_call(c, 0x0265ff60ull, 0x014632ecull);
            ret_st = ((c->x[0] & 1ull) == 0ull) ? 6u : 2u;
        } else {
            ret_st = (r == 0u) ? 2u : 6u;
        }
    }

out_3130:
    c->x[0]  = (uint64_t)ret_st;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 57. 0x014638a0 (112 insns): EventFlow::tickState2 (actor setup)
ACNH_HOT void hle_game_014638a0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0xd0ull);
    c->sp             = (uint64_t)sp32;

    uint64_t x19    = c->x[0];
    uint32_t x19_32 = (uint32_t)x19;
    uint64_t x20    = x19 + 0x10ull;

    c->x[0] = x19 + 0x2eb8ull;
    c->x[1] = x20;
    c->x[2] = m_ld64(m, x19_32 + 0xa8u);
    t28_call(c, 0x014663b0ull, 0x014638dcull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0]  = 0ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    uint64_t x21 = x19 + 0xb0ull;
    m_st64(m, sp32 + 8u, x20);

    uint32_t w8 = m_ld32(m, x19_32 + 0x40u);
    if (w8 != 0u) {
        uint64_t x10 = m_ld64(m, x19_32 + 0x38u);
        uint64_t x28 = x10;
        uint64_t x27 = m_ld64(m, 0x042e1540u) + 0x10ull;
        uint64_t x25 = m_ld64(m, x19_32 + 0xa8u);
        uint64_t x23 = x19 + 0x5818ull;
        uint64_t x24 = x19 + 0x2de8ull;
        uint64_t x26 = x19 + 0x4b08ull;
        for (;;) {
            m_st64(m, sp32 + 0x40u, x27);
            m_st64(m, sp32 + 0x48u, x21);
            m_st64(m, sp32 + 0x50u, x23);
            m_st64(m, sp32 + 0x58u, x24);
            m_st64(m, sp32 + 0x60u, x26);
            m_st64(m, sp32 + 0x68u, x25);

            uint32_t w9 = m_ld32(m, (uint32_t)x28 + 0x20u);
            if (w9 != 0u) {
                uint64_t x8  = m_ld64(m, (uint32_t)x28 + 0x18u);
                uint64_t x22 = x8;
                for (;;) {
                    if (m_ld8(m, (uint32_t)x22 + 0x41u) != 0u &&
                        m_ld8(m, (uint32_t)x22 + 0x40u) == 0u) {
                        c->x[0] = (uint64_t)(sp32 + 0x40u);
                        c->x[1] = x22;
                        c->x[2] = m_ld64(m, (uint32_t)x22 + 0x38u);
                        t28_call(c, 0x0145dd50ull, 0x01463974ull);
                        x8 = m_ld64(m, (uint32_t)x28 + 0x18u);
                        w9 = m_ld32(m, (uint32_t)x28 + 0x20u);
                    }
                    uint64_t end_in = x8 + (uint64_t)((int64_t)(int32_t)w9 * 0x48ll);
                    x22 += 0x48ull;
                    if (x22 == end_in) break;
                }
                x10 = m_ld64(m, x19_32 + 0x38u);
                w8  = m_ld32(m, x19_32 + 0x40u);
            }
            uint64_t end_out = x10 + (uint64_t)((int64_t)(int32_t)w8 * 0x30ll);
            x28 += 0x30ull;
            if (x28 == end_out) break;
        }
    }

    x20 = m_ld64(m, sp32 + 8u);
    m_st64(m, sp32 + 0x38u, m_ld64(m, 0x042e1548u) + 0x10ull);
    c->x[0] = x20;
    c->x[1] = (uint64_t)(sp32 + 0x38u);
    t28_call(c, 0x01463b80ull, 0x014639c8ull);

    m_st64(m, sp32 + 0x30u, m_ld64(m, 0x042e1550u) + 0x10ull);
    c->x[0] = x20;
    c->x[1] = (uint64_t)(sp32 + 0x30u);
    t28_call(c, 0x01463cf0ull, 0x014639e4ull);

    c->x[0] = x21;
    c->x[1] = m_ld64(m, x19_32 + 0xa8u);
    t28_call(c, 0x0144b300ull, 0x014639f0ull);

    m_st64(m, sp32 + 0x20u, m_ld64(m, 0x042e1558u) + 0x10ull);
    m_st64(m, sp32 + 0x28u, x21);
    c->x[0] = x20;
    c->x[1] = (uint64_t)(sp32 + 0x20u);
    t28_call(c, 0x01463e60ull, 0x01463a0cull);

    m_st64(m, sp32 + 0x10u, m_ld64(m, 0x042e1560u) + 0x10ull);
    m_st64(m, sp32 + 0x18u, x21);
    c->x[0] = x20;
    c->x[1] = (uint64_t)(sp32 + 0x10u);
    t28_call(c, 0x01463fe0ull, 0x01463a28ull);

    m_st64(m, x19_32 + 0x78u, m_ld64(m, 0x042e1568u));

    c->x[0]  = 1ull;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 58. 0x01463450 (185 insns): EventFlow::tickState3 (active execution)
ACNH_HOT void hle_game_01463450(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x50ull);
    c->sp             = (uint64_t)sp32;

    uint64_t x19    = c->x[0];
    uint32_t x19_32 = (uint32_t)x19;
    uint64_t x20    = x19 + 0xb0ull;

    if (m_ld32(m, x19_32 + 0xcu) == 0u) {
        {
            uint64_t x22  = x19 + 0x2ed0ull;
            uint64_t dst  = m_ld64(m, x19_32 + 0x5830u);
            uint64_t fn   = m_ld64(m, m_ldp32(m, x19_32 + 0x2ed0u) + 0x18u);
            c->x[0] = x22;
            t28_call(c, fn, 0x01463490ull);
            uint64_t src  = m_ld64(m, x19_32 + 0x2ed8u);
            if (dst != src) {
                fn = m_ld64(m, m_ldp32(m, x19_32 + 0x2ed0u) + 0x18u);
                c->x[0] = x22;
                t28_call(c, fn, 0x014634acull);
                uint32_t s9      = (uint32_t)m_ld64(m, x19_32 + 0x2ed8u);
                uint8_t  term_ch = m_ld8(m, m_ldp32(m, 0x042d0660u));
                uint32_t len     = t28_calc_len_term(m, s9, term_ch);
                int32_t  cap     = (int32_t)m_ld32(m, x19_32 + 0x5838u);
                int32_t  n       = ((int32_t)len < cap) ? (int32_t)len : (cap - 1);
                c->x[0] = dst;
                c->x[1] = src;
                c->x[2] = (uint64_t)(int64_t)n;
                t28_call(c, 0x0320e430ull, 0x01463534ull);
                m_st8(m, (uint32_t)(dst + (uint64_t)(int64_t)n), term_ch);
            }
        }

        c->x[0] = x20;
        t28_call(c, 0x0144b550ull, 0x01463544ull);

        if (m_ld32(m, x19_32 + 0x2ea0u) == 0u) {
            int did_target = 0;
            if (m_ld32(m, x19_32 + 0x2ea4u) != 0u) {
                c->x[0] = (uint64_t)sp32;
                c->x[1] = x19 + 0x2ea4ull;
                c->x[2] = 0ull;
                t28_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x01463568ull);
                uint64_t p = m_ld64(m, sp32);
                if (p != 0ull && m_ld8(m, sp32 + 8u) != 0u && m_ld8(m, sp32 + 9u) != 0u) {
                    uint64_t p98 = m_ld64(m, (uint32_t)p + 0x98u);
                    if (p98 != 0ull) {
                        uint64_t p290 = m_ld64(m, (uint32_t)p98 + 0x290u);
                        if (p290 != 0ull) {
                            c->x[0] = x19 + 0x5818ull;
                            c->x[1] = p290;
                            t28_call(c, 0x01af2540ull, 0x01463678ull);
                            c->x[0] = (uint64_t)sp32;
                            t28_call_noop_0103fcc0(c, 0x01463680ull);
                            did_target = 1;
                        }
                    }
                }
                if (!did_target) {
                    c->x[0] = (uint64_t)sp32;
                    t28_call_noop_0103fcc0(c, 0x014635a4ull);
                }
            }

            if (!did_target) {
                c->x[0] = x20;
                t28_call(c, 0x0144b7f0ull, 0x014635acull);
                uint32_t w8 = m_ld32(m, (uint32_t)c->x[0]);
                m_st32(m, sp32 + 0x18u, w8);
                if (w8 == 0u) {
                    c->x[0] = (uint64_t)sp32;
                    c->x[1] = m_ld64(m, 0x042e1470u);
                    c->x[2] = 0ull;
                    t28_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x014635ccull);
                    uint64_t x21 = m_ld64(m, sp32);
                    if (x21 != 0ull) {
                        uint32_t g = m_ldp32(m, 0x042e1478u);
                        if ((t28_ldarb(m, g) & 1u) == 0u) {
                            c->x[0] = (uint64_t)g;
                            t28_call(c, 0x0320e3e0ull, 0x01463708ull);
                            if ((uint32_t)c->x[0] != 0u) {
                                m_st64(m, m_ldp32(m, 0x042e1480u), m_ld64(m, 0x042d1620u) + 0x10ull);
                                c->x[0] = (uint64_t)m_ldp32(m, 0x042e1478u);
                                t28_call(c, 0x0320e3f0ull, 0x01463730ull);
                            }
                        }
                        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x21) + 0x20u);
                        c->x[0] = x21;
                        c->x[1] = m_ld64(m, 0x042e1480u);
                        t28_call(c, fn, 0x014635fcull);
                        if ((c->x[0] & 1ull) == 0ull) {
                            m_st8(m, sp32 + 9u, 0u);
                        }
                        uint64_t p0 = m_ld64(m, sp32);
                        if (p0 != 0ull && m_ld8(m, sp32 + 8u) != 0u && m_ld8(m, sp32 + 9u) != 0u) {
                            c->x[0] = p0;
                            t28_call(c, 0x014692f0ull, 0x01463620ull);
                            uint32_t id = m_ld32(m, (uint32_t)c->x[0]);
                            m_st32(m, sp32 + 0x18u, id);
                            m_st32(m, x19_32 + 0x5880u, id);
                        }
                    }
                    c->x[0] = (uint64_t)sp32;
                    t28_call_noop_0103fcc0(c, 0x01463638ull);
                }

                c->x[0] = (uint64_t)sp32;
                c->x[1] = (uint64_t)(sp32 + 0x18u);
                c->x[2] = 0ull;
                t28_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x01463648ull);
                uint64_t p = m_ld64(m, sp32);
                if (p != 0ull && m_ld8(m, sp32 + 8u) != 0u && m_ld8(m, sp32 + 9u) != 0u) {
                    uint64_t p98 = m_ld64(m, (uint32_t)p + 0x98u);
                    if (p98 != 0ull) {
                        c->x[0] = x19 + 0x5818ull;
                        c->x[1] = m_ld64(m, (uint32_t)p98 + 0x290u);
                        t28_call(c, 0x01af2540ull, 0x01463678ull);
                    }
                }
                c->x[0] = (uint64_t)sp32;
                t28_call_noop_0103fcc0(c, 0x01463680ull);
            }

            c->x[0] = x20;
            t28_call(c, 0x0144b410ull, 0x01463688ull);
            c->x[0] = x19 + 0x4b08ull;
            t28_call(c, 0x01468380ull, 0x01463694ull);
        }

        c->x[0] = x19 + 0x10ull;
        c->x[1] = 0ull;
        t28_call(c, 0x032049f0ull, 0x014636a0ull);
    }

    c->x[0] = x20;
    t28_call(c, 0x0144b5b0ull, 0x014636acull);
    if (m_ld32(m, x19_32 + 0x94u) != 0u) {
        c->x[0] = x20;
        t28_call(c, 0x0144bb70ull, 0x014636bcull);
        if ((c->x[0] & 1ull) == 0ull) {
            c->x[0]  = 6ull;
            c->sp    = saved_sp;
            c->x[30] = saved_lr;
            return;
        }
    }
    if (m_ld32(m, x19_32 + 0x2ea0u) == 0u) {
        c->x[0] = x20;
        t28_call(c, 0x0144b480ull, 0x014636d0ull);
    }
    c->x[0] = x20;
    t28_call(c, 0x0144b620ull, 0x014636d8ull);

    c->x[0]  = 4ull;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 59. 0x01463740 (87 insns): EventFlow::tickState4 (cleanup/finish)
ACNH_HOT void hle_game_01463740(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x40ull);
    c->sp             = (uint64_t)sp32;

    uint64_t x19    = c->x[0];
    uint32_t x19_32 = (uint32_t)x19;

    if (m_ld32(m, x19_32 + 0xcu) == 0u && m_ld32(m, x19_32 + 0x5880u) != 0u) {
        c->x[0] = (uint64_t)sp32;
        c->x[1] = m_ld64(m, 0x042e1470u);
        c->x[2] = 0ull;
        t28_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x01463784ull);
        uint64_t x21 = m_ld64(m, sp32);
        if (x21 != 0ull) {
            uint32_t g = m_ldp32(m, 0x042e1478u);
            if ((t28_ldarb(m, g) & 1u) == 0u) {
                c->x[0] = (uint64_t)g;
                t28_call(c, 0x0320e3e0ull, 0x01463870ull);
                if ((uint32_t)c->x[0] != 0u) {
                    m_st64(m, m_ldp32(m, 0x042e1480u), m_ld64(m, 0x042d1620u) + 0x10ull);
                    c->x[0] = (uint64_t)m_ldp32(m, 0x042e1478u);
                    t28_call(c, 0x0320e3f0ull, 0x01463898ull);
                }
            }
            uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x21) + 0x20u);
            c->x[0] = x21;
            c->x[1] = m_ld64(m, 0x042e1480u);
            t28_call(c, fn, 0x014637b4ull);
            if ((c->x[0] & 1ull) == 0ull) {
                m_st8(m, sp32 + 9u, 0u);
            }
            uint64_t p0 = m_ld64(m, sp32);
            if (p0 != 0ull && m_ld8(m, sp32 + 8u) != 0u && m_ld8(m, sp32 + 9u) != 0u) {
                c->x[0] = p0;
                c->x[1] = x19 + 0x5880ull;
                t28_call(c, 0x01469350ull, 0x014637dcull);
            }
        }
        c->x[0] = (uint64_t)sp32;
        t28_call_noop_0103fcc0(c, 0x014637e4ull);
    }

    uint64_t x20    = x19 + 0x2de8ull;
    uint32_t ret_st = 5u;
    if (m_ld32(m, x19_32 + 0x2ea0u) != 0u) {
        m_st32(m, sp32, 6u);
        c->x[0] = x20;
        c->x[1] = (uint64_t)sp32;
        t28_call(c, 0x01465300ull, 0x01463848ull);
    } else {
        uint64_t x22 = x19 + 0x5818ull;
        c->x[0] = x22;
        t28_call(c, 0x01af2640ull, 0x01463810ull);
        if ((c->x[0] & 1ull) == 0ull) {
            ret_st = 6u;
        } else {
            c->x[0] = x22;
            t28_call(c, 0x01af25f0ull, 0x01463820ull);
            c->x[0] = x22;
            t28_call(c, 0x01af2580ull, 0x01463828ull);
            c->x[0] = x19 + 0x4b08ull;
            c->x[1] = 0ull;
            t28_call(c, 0x01468510ull, 0x01463838ull);
            m_st32(m, sp32, 6u);
            c->x[0] = x20;
            c->x[1] = (uint64_t)sp32;
            t28_call(c, 0x01465300ull, 0x01463848ull);
        }
    }

    c->x[0]  = (uint64_t)ret_st;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 60. 0x01201170 (~260 insns): MainScene::vfn_98 weather/time calc
ACNH_HOT void hle_game_01201170(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x80ull);
    c->sp             = (uint64_t)sp32;

    uint64_t x19    = c->x[0];
    uint32_t x19_32 = (uint32_t)x19;

    t28_call_hle(c, hle_game_01ee9640, 0x01ee9640ull, 0x0120119cull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    uint32_t x25 = m_ldp32(m, 0x042d1cd0u);
    uint64_t x20 = x19 + 0x651c8ull;
    uint32_t x20_32 = (uint32_t)x20;
#ifndef GAME_HOT_HLE_STANDALONE
    // Inlined 0x011fcac0 (2 insns): ldr x0, [x0, #0x4060]; ret
    uint64_t t_now = m_ld64(m, m_ldp32(m, x25) + 0x4060u);
#else
    c->x[0] = m_ld64(m, x25);
    t28_call(c, 0x011fcac0ull, 0x012011bcull);
    uint64_t t_now = c->x[0];
#endif

    int32_t hr = (int32_t)(int8_t)((t_now >> 32) & 0xffu);
    int32_t mn = (int32_t)(int8_t)((t_now >> 40) & 0xffu);
    int32_t sc = (int32_t)(int8_t)((t_now >> 48) & 0xffu);

    uint64_t x10 = m_ld64(m, x19_32 + 0x651e8u);
    uint64_t x21 = x20 + 0x10ull;
    uint64_t x22 = x19 + 0x651e0ull;

#ifndef GAME_HOT_HLE_STANDALONE
    // Exact bit-exact 1 Hz cache for the 3x 0x011fbcd0 (ToPosixTime+ToCalendarTime) shifts:
    // t_now (hr/mn/sc) and x10 change at most 1 Hz, eliminating 3x SDK calendar calls on 29/30 frames!
    static uint32_t s_clk_x19        = 0u;
    static uint32_t s_clk_heap_epoch = 0u;
    static uint32_t s_clk_hms        = 0xffffffffu;
    static uint64_t s_clk_x10        = 0ull;
    static uint64_t s_clk_out_d0     = 0ull;
    static uint64_t s_clk_out_d8     = 0ull;
    static uint64_t s_clk_out_e0     = 0ull;
    static uint8_t  s_clk_valid      = 0u;
    uint32_t hms_key = (uint32_t)((t_now >> 32) & 0xffffffu);
    uint32_t clk_ep  = rt_heap_destroy_epoch();
    if (s_clk_valid != 0u && s_clk_heap_epoch == clk_ep &&
        s_clk_x19 == x19_32 && s_clk_hms == hms_key && s_clk_x10 == x10) {
        m_st64(m, x19_32 + 0x651d0u, s_clk_out_d0);
        m_st64(m, (uint32_t)x21,     s_clk_out_d8);
        m_st64(m, (uint32_t)x22,     s_clk_out_e0);
    } else {
        m_st64(m, x19_32 + 0x651d0u, x10);
        m_st64(m, (uint32_t)x21, x10);
        m_st64(m, (uint32_t)x22, x10);

        int32_t h6 = hr - 6;
        c->x[0] = x19 + 0x651d0ull;
        c->x[1] = (uint64_t)(uint32_t)((h6 < 0) ? (hr + 18) : h6);
        c->x[2] = (uint64_t)(uint32_t)mn;
        c->x[3] = (uint64_t)(uint32_t)sc;
        t28_call(c, 0x011fbcd0ull, 0x0120121cull);

        int32_t h5 = hr - 5;
        c->x[0] = x21;
        c->x[1] = (uint64_t)(uint32_t)((h5 < 0) ? (hr + 19) : h5);
        c->x[2] = (uint64_t)(uint32_t)mn;
        c->x[3] = (uint64_t)(uint32_t)sc;
        t28_call(c, 0x011fbcd0ull, 0x0120123cull);

        int32_t h4 = hr - 4;
        c->x[0] = x22;
        c->x[1] = (uint64_t)(uint32_t)((h4 < 0) ? (hr + 20) : h4);
        c->x[2] = (uint64_t)(uint32_t)mn;
        c->x[3] = (uint64_t)(uint32_t)sc;
        t28_call(c, 0x011fbcd0ull, 0x0120125cull);

        s_clk_x19        = x19_32;
        s_clk_heap_epoch = clk_ep;
        s_clk_hms        = hms_key;
        s_clk_x10        = x10;
        s_clk_out_d0     = m_ld64(m, x19_32 + 0x651d0u);
        s_clk_out_d8     = m_ld64(m, (uint32_t)x21);
        s_clk_out_e0     = m_ld64(m, (uint32_t)x22);
        s_clk_valid      = 1u;
    }

    // Inlined 0x011fb970 (3 insns): ldrh w8, [x0]; cmp w8, #0; cset w0, ne; ret
    uint64_t valid_cal = (m_ld16(m, x20_32) != 0u) ? 1ull : 0ull;
    int date_changed = 0;
    if (valid_cal == 0ull ||
#else
    m_st64(m, x19_32 + 0x651d0u, x10);
    m_st64(m, (uint32_t)x21, x10);
    m_st64(m, (uint32_t)x22, x10);

    {
        int32_t h6 = hr - 6;
        c->x[0] = x19 + 0x651d0ull;
        c->x[1] = (uint64_t)(uint32_t)((h6 < 0) ? (hr + 18) : h6);
        c->x[2] = (uint64_t)(uint32_t)mn;
        c->x[3] = (uint64_t)(uint32_t)sc;
        t28_call(c, 0x011fbcd0ull, 0x0120121cull);

        int32_t h5 = hr - 5;
        c->x[0] = x21;
        c->x[1] = (uint64_t)(uint32_t)((h5 < 0) ? (hr + 19) : h5);
        c->x[2] = (uint64_t)(uint32_t)mn;
        c->x[3] = (uint64_t)(uint32_t)sc;
        t28_call(c, 0x011fbcd0ull, 0x0120123cull);

        int32_t h4 = hr - 4;
        c->x[0] = x22;
        c->x[1] = (uint64_t)(uint32_t)((h4 < 0) ? (hr + 20) : h4);
        c->x[2] = (uint64_t)(uint32_t)mn;
        c->x[3] = (uint64_t)(uint32_t)sc;
        t28_call(c, 0x011fbcd0ull, 0x0120125cull);
    }

    c->x[0] = x20;
    t28_call(c, 0x011fb970ull, 0x01201264ull);
    if ((c->x[0] & 1ull) == 0ull ||
#endif
        m_ld8(m, x19_32 + 0x651ccu) != m_ld8(m, x19_32 + 0x651dcu) ||
        m_ld16(m, x20_32) != m_ld16(m, x20_32 + 0x10u) ||
        m_ld8(m, x19_32 + 0x651cau) != m_ld8(m, x19_32 + 0x651dau) ||
        m_ld8(m, x19_32 + 0x651cbu) != m_ld8(m, x19_32 + 0x651dbu)) {
#ifndef GAME_HOT_HLE_STANDALONE
        date_changed = 1;
#endif
        c->x[0] = x19;
        c->x[1] = x21;
        t28_call(c, 0x01201050ull, 0x012012e4ull);
        m_st32(m, x19_32 + 0x653f0u, (uint32_t)c->x[0]);
        c->x[0] = x20;
        t28_call(c, 0x011fb9c0ull, 0x012012f8ull);
    }

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave N Arch 1 E3: 1 Hz cache for 0x01200970 / 0x01200bc0 / 0x01200d80 (Core-1-only).
    // Strictly keyed on (x19, hms_key, x10, date_changed==0, dirty_448==0, seed_3f0, rain_43c, flag_b4, fe8ab0(0)).
    {
        static uint32_t s_wth_x19        = 0u;
        static uint32_t s_wth_heap_epoch = 0u;
        static uint32_t s_wth_hms        = 0xffffffffu;
        static uint64_t s_wth_x10        = 0ull;
        static uint32_t s_wth_3f0        = 0u;
        static uint32_t s_wth_43c        = 0u;
        static uint8_t  s_wth_b4         = 0xfeu;
        static uint8_t  s_wth_fe8        = 0xfeu;
        static uint8_t  s_wth_valid      = 0u;
        static uint32_t s_wth_out334     = 0u;
        static uint32_t s_wth_out350     = 0u;
        static uint32_t s_wth_out354     = 0u;

        uint32_t wth_ep  = rt_heap_destroy_epoch();
        uint32_t cur_3f0 = m_ld32(m, x19_32 + 0x653f0u);
        uint32_t cur_43c = m_ld32(m, x19_32 + 0x6543cu);
        uint32_t p_27d0  = m_ldp32(m, m_ldp32(m, 0x042d27d0u));
        uint8_t  cur_b4  = (p_27d0 != 0u) ? m_ld8(m, p_27d0 + 0xb4u) : 0xffu;
        m_st32(m, sp32 + 0x40u, 0u);
        c->x[0] = (uint64_t)(sp32 + 0x40u);
        t28_call_hle(c, hle_game_01fe8ab0, 0x01fe8ab0ull, 0x01200da4ull);
        uint8_t  cur_fe8 = (uint8_t)(c->x[0] & 1ull);

        if (s_wth_valid != 0u && !date_changed && m_ld8(m, x19_32 + 0x65448u) == 0u &&
            s_wth_heap_epoch == wth_ep &&
            s_wth_x19 == x19_32 && s_wth_hms == hms_key && s_wth_x10 == x10 &&
            s_wth_3f0 == cur_3f0 && s_wth_43c == cur_43c &&
            s_wth_b4 == cur_b4 && s_wth_fe8 == cur_fe8) {
            m_st32(m, x19_32 + 0x65334u, s_wth_out334);
            m_st32(m, x19_32 + 0x65350u, s_wth_out350);
            m_st32(m, x19_32 + 0x65354u, s_wth_out354);
        } else {
            c->x[0] = x19;
            t28_call(c, 0x01200970ull, 0x01201300ull);
            uint32_t o334 = (uint32_t)c->x[0];
            m_st32(m, x19_32 + 0x65334u, o334);

            c->x[0] = x19;
            t28_call(c, 0x01200bc0ull, 0x01201314ull);
            uint32_t o350 = (uint32_t)c->x[0];
            m_st32(m, x19_32 + 0x65350u, o350);

            c->x[0] = x19;
            t28_call(c, 0x01200d80ull, 0x01201328ull);
            uint32_t o354 = le_ld32(c->v[0].b);
            m_st32(m, x19_32 + 0x65354u, o354);

            s_wth_x19        = x19_32;
            s_wth_heap_epoch = wth_ep;
            s_wth_hms        = hms_key;
            s_wth_x10        = x10;
            s_wth_3f0        = cur_3f0;
            s_wth_43c        = cur_43c;
            s_wth_b4         = cur_b4;
            s_wth_fe8        = cur_fe8;
            s_wth_out334     = o334;
            s_wth_out350     = o350;
            s_wth_out354     = o354;
            s_wth_valid      = 1u;
        }
    }
#else
    c->x[0] = x19;
    t28_call(c, 0x01200970ull, 0x01201300ull);
    m_st32(m, x19_32 + 0x65334u, (uint32_t)c->x[0]);

    c->x[0] = x19;
    t28_call(c, 0x01200bc0ull, 0x01201314ull);
    m_st32(m, x19_32 + 0x65350u, (uint32_t)c->x[0]);

    c->x[0] = x19;
    t28_call(c, 0x01200d80ull, 0x01201328ull);
    m_st32(m, x19_32 + 0x65354u, le_ld32(c->v[0].b));
#endif

    c->x[0] = (uint64_t)sp32;
    c->x[1] = m_ld64(m, 0x042d1d68u);
    c->x[2] = 0ull;
    t28_call_hle(c, hle_game_0103fe00, 0x0103fe00ull, 0x01201348ull);
    {
        uint64_t p21 = m_ld64(m, sp32);
        if (p21 != 0ull) {
            uint32_t g = m_ldp32(m, 0x042d1d70u);
            if ((t28_ldarb(m, g) & 1u) == 0u) {
                c->x[0] = (uint64_t)g;
                t28_call(c, 0x0320e3e0ull, 0x01201558ull);
                if ((uint32_t)c->x[0] != 0u) {
                    m_st64(m, m_ldp32(m, 0x042d1d78u), m_ld64(m, 0x042d1620u) + 0x10ull);
                    c->x[0] = (uint64_t)m_ldp32(m, 0x042d1d70u);
                    t28_call(c, 0x0320e3f0ull, 0x01201580ull);
                }
            }
            uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)p21) + 0x20u);
            c->x[0] = p21;
            c->x[1] = m_ld64(m, 0x042d1d78u);
            t28_call(c, fn, 0x01201378ull);
            if ((c->x[0] & 1ull) == 0ull) {
                m_st8(m, sp32 + 0xau, 0u);
            }
            uint64_t p0 = m_ld64(m, sp32);
            if (p0 != 0ull && m_ld8(m, sp32 + 8u) != 0u && m_ld8(m, sp32 + 0xau) != 0u) {
                c->x[0] = p0;
                t28_call(c, 0x01133c80ull, 0x0120139cull);
                uint32_t pos_va = (uint32_t)c->x[0];

                uint64_t obj_da0 = x19 + 0x64da0ull;
                uint64_t f0 = m_ld64(m, m_ldp32(m, (uint32_t)obj_da0) + 0xf0u);
                c->x[0] = obj_da0;
                t28_call(c, f0, 0x012013bcull);
                float s8_raw = m_ldf32(m, (uint32_t)c->x[0]);
#ifndef GAME_HOT_HLE_STANDALONE
                float s0_raw = s8_raw;
#else
                f0 = m_ld64(m, m_ldp32(m, (uint32_t)obj_da0) + 0xf0u);
                c->x[0] = obj_da0;
                t28_call(c, f0, 0x012013d0ull);
                float s0_raw = m_ldf32(m, (uint32_t)c->x[0]);
#endif

                float px = m_ldf32(m, pos_va);
                float s8 = px - s8_raw;
                float s9 = s0_raw + px;

                uint64_t obj_e30 = x19 + 0x64e30ull;
                f0 = m_ld64(m, m_ldp32(m, (uint32_t)obj_e30) + 0xf0u);
                c->x[0] = obj_e30;
                t28_call(c, f0, 0x012013f8ull);
                uint32_t w22 = m_ld32(m, (uint32_t)c->x[0]);

                uint64_t obj_dd0 = x19 + 0x64dd0ull;
                f0 = m_ld64(m, m_ldp32(m, (uint32_t)obj_dd0) + 0xf0u);
                c->x[0] = obj_dd0;
                t28_call(c, f0, 0x01201414ull);
                float s10 = m_ldf32(m, (uint32_t)c->x[0]);

                uint64_t obj_e00 = x19 + 0x64e00ull;
                f0 = m_ld64(m, m_ldp32(m, (uint32_t)obj_e00) + 0xf0u);
                c->x[0] = obj_e00;
                t28_call(c, f0, 0x01201430ull);
                float s1_b = m_ldf32(m, (uint32_t)c->x[0]);

                float pz = m_ldf32(m, pos_va + 8u);
                m_stf32(m, x19_32 + 0x65338u, s8);
                m_st32(m,  x19_32 + 0x6533cu, 0u);
                m_stf32(m, x19_32 + 0x65340u, pz - s10);
                m_stf32(m, x19_32 + 0x65344u, s9);
                m_st32(m,  x19_32 + 0x65348u, w22);
                m_stf32(m, x19_32 + 0x6534cu, s1_b + pz);
            }
        }
    }

    c->x[0] = (uint64_t)sp32;
    t28_call_noop_01040040(c, 0x01201490ull);

    if (m_ld32(m, x20_32 + 0x23cu) != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
        m_st64(m, sp32, m_ld64(m, m_ldp32(m, x25) + 0x4060u));
#else
        c->x[0] = m_ld64(m, x25);
        t28_call(c, 0x011fcac0ull, 0x012014a0ull);
        m_st64(m, sp32, c->x[0]);
#endif
        c->x[0] = (uint64_t)sp32;
        c->x[1] = x19 + 0x653fcull;
        t28_call(c, 0x011fd420ull, 0x012014b8ull);
        int32_t diff = (int32_t)c->x[0];
        if (diff >= 0x384) {
            m_st32(m, x20_32 + 0x23cu, 0u);
            m_st32(m, x19_32 + 0x65408u, 0u);
        } else {
            float s0 = (float)(int32_t)(0x384u - (uint32_t)diff) / m_ldf32(m, 0x039d627cu);
            float s1 = t28_fmin_f32(s0, 1.0f);
            float r  = (s0 < 0.0f) ? 0.0f : s1;
            m_stf32(m, x19_32 + 0x65408u, r);
        }
    } else {
        m_st32(m, x19_32 + 0x65408u, 0u);
    }

    c->x[0] = x19;
    t28_call(c, 0x01201590ull, 0x0120151cull);
    m_st8(m, x19_32 + 0x65448u, 0u);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// Wave N Eng 4: 0x010b5f40 (44 insns): BitId::ctor(dst, idx_ptr, sub_idx)
ACNH_HOT void hle_game_010b5f40(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t dst      = (uint32_t)c->x[0];
    uint32_t idx_val  = m_ld32(m, (uint32_t)c->x[1]);
    uint32_t w2       = (uint32_t)c->x[2];

    m_st16(m, dst, 0u);
    uint32_t g = m_ldp32(m, 0x042d4b80u);
    if (__builtin_expect((t28_ldarb(m, g) & 1u) == 0u, 0)) {
        uint64_t saved_lr = c->x[30];
        uint64_t saved_sp = c->sp;
        c->sp   = saved_sp - 0x30ull;
        c->x[0] = (uint64_t)g;
        t28_call(c, 0x0320e3e0ull, 0x010b5fb4ull);
        if ((uint32_t)c->x[0] != 0u) {
            c->x[0] = (uint64_t)m_ldp32(m, 0x042d4b88u);
            t28_call(c, 0x010b55f0ull, 0x010b5fd4ull);
            c->x[0] = (uint64_t)m_ldp32(m, 0x042d4b80u);
            t28_call(c, 0x0320e3f0ull, 0x010b5fe0ull);
        }
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
    }

    uint32_t tbl  = m_ldp32(m, 0x042d4b88u);
    uint32_t cnt  = m_ld32(m, tbl);
    uint32_t arr  = m_ldp32(m, tbl + 8u);
    uint32_t slot = (cnt > idx_val) ? idx_val : 0u;
    uint32_t val  = m_ld32(m, arr + slot * 4u);
    uint16_t res  = (uint16_t)((w2 & 0x7fu) | (val << 11));
    m_st16(m, dst, res);
}

// Wave N Eng 4: 0x010b6250 (1 insn): BitId::dtor (`ret` no-op)
ACNH_HOT void hle_game_010b6250(Cpu *c) {
    (void)c;
}

// Wave N Eng 4: 0x01d18ec0 (83 insns): MainScene::vfn_98 slot tick
ACNH_HOT void hle_game_01d18ec0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x20      = c->x[0];
    uint64_t x21      = c->x[1];
    uint32_t x20_32   = (uint32_t)x20;

#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t x21_32   = (uint32_t)x21;
    // Inlined 0x010b6270 (7i): ldrh w8, [x1]; ldrh w9, [[0x042d2598]]; w8 != w9
    if (m_ld16(m, x21_32) == m_ld16(m, m_ldp32(m, 0x042d2598u))) {
        return;
    }
    uint64_t x22 = m_ld64(m, m_ldp32(m, 0x042d25a0u));
    if (x22 == 0ull) {
        return;
    }
    // Inlined 0x010b68a0 (3i): ldrh w8, [x1]; and w0, w8, #0x7f
    uint32_t idx = (uint32_t)(m_ld16(m, x21_32) & 0x7fu);
#else
    uint64_t saved_sp_sa = c->sp;
    c->sp = saved_sp_sa - 0x70ull;
    c->x[0] = x21;
    t28_call(c, 0x010b6270ull, 0x01d18ee8ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->sp    = saved_sp_sa;
        c->x[30] = saved_lr;
        return;
    }
    uint64_t x22 = m_ld64(m, m_ldp32(m, 0x042d25a0u));
    if (x22 == 0ull) {
        c->sp    = saved_sp_sa;
        c->x[30] = saved_lr;
        return;
    }
    c->x[0] = x21;
    t28_call(c, 0x010b68a0ull, 0x01d18f04ull);
    uint32_t idx = (uint32_t)c->x[0];
    c->sp = saved_sp_sa;
#endif

    uint32_t x23 = (idx < 8u) ? (x20_32 + 8u + idx * 4u) : (x20_32 + 8u);
    uint32_t st  = m_ld32(m, x23);
    if (st == 0u) {
        uint32_t p28 = (idx < 8u) ? (x20_32 + 0x28u + idx) : (x20_32 + 0x28u);
        if (__builtin_expect(m_ld8(m, p28) == 0u, 1)) {
            c->x[30] = saved_lr;
            return;
        }
        uint64_t saved_sp = c->sp;
        uint32_t sp32     = (uint32_t)(saved_sp - 0x70ull);
        c->sp             = (uint64_t)sp32;

        m_st32(m, x23, 1u);
        t28_call(c, 0x01eecf00ull, 0x01d18f4cull);
        c->x[1] = c->x[0] + 0x1f40c8ull;
        c->x[0] = (uint64_t)(sp32 + 8u);
        c->x[2] = 1ull;
        t28_call(c, 0x01ee9350ull, 0x01d18f64ull);

        m_st64(m, sp32 + 8u, m_ld64(m, 0x042d9ea0u) + 0x10ull);
        uint32_t p10 = m_ldp32(m, sp32 + 0x10u);
        uint64_t v9  = m_ld64(m, p10 + 8u);
        uint64_t v8  = m_ld64(m, p10 + 0x10u);
        c->x[0] = v8 + v9;
        c->x[1] = (uint64_t)idx;
        c->x[8] = (uint64_t)(sp32 + 0x20u);
        t28_call(c, 0x01fcd0b0ull, 0x01d18f8cull);

        c->x[0] = (uint64_t)(sp32 + 8u);
        t28_call(c, 0x01ee93d0ull, 0x01d18f94ull);

        c->x[0] = (uint64_t)(sp32 + 0x20u);
        c->x[1] = 2ull;
        c->x[2] = 0ull;
        t28_call(c, 0x01643f60ull, 0x01d18fa4ull);

#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = (uint64_t)(sp32 + 0x20u);
        t28_call(c, 0x0152b3e0ull, 0x01d18facull);
#endif
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    if (st == 1u) {
        uint64_t saved_sp = c->sp;
        c->sp   = saved_sp - 0x70ull;
        c->x[0] = x22;
        c->x[1] = x21;
        t28_call(c, 0x010b7720ull, 0x01d18fbcull);
        c->sp = saved_sp;
        if ((c->x[0] & 1ull) == 0ull) {
            uint32_t p28 = (idx < 8u) ? (x20_32 + 0x28u + idx) : (x20_32 + 0x28u);
            m_st32(m, x23, 0u);
            m_st8(m, p28, 0u);
            c->x[1]  = x21;
            c->x[30] = saved_lr;
            t28_tailcall(c, 0x01d19010ull);
            return;
        }
    }

    c->x[30] = saved_lr;
}

// 61. 0x01d18dd0 (58 insns): MainScene::vfn_98 tail callee
//     Wave N Arch 1 E3: hoist invariant 0x042d4b88 scan outside the 8x loop + direct HLE leaves!
ACNH_HOT void hle_game_01d18dd0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x40ull);
    c->sp             = (uint64_t)sp32;

    uint64_t x19 = c->x[0];
    uint32_t x21 = m_ldp32(m, 0x042d4b80u);
    uint32_t x22 = m_ldp32(m, 0x042d4b88u);

    // Hoist once-init guard + invariant array scan for 3u outside the 8x loop
    if ((t28_ldarb(m, x21) & 1u) == 0u) {
        c->x[0] = (uint64_t)x21;
        t28_call(c, 0x0320e3e0ull, 0x01d18e08ull);
        if ((uint32_t)c->x[0] != 0u) {
            c->x[0] = (uint64_t)x22;
            t28_call(c, 0x010b55f0ull, 0x01d18e14ull);
            c->x[0] = (uint64_t)x21;
            t28_call(c, 0x0320e3f0ull, 0x01d18e1cull);
        }
    }
    int32_t  n     = (int32_t)m_ld32(m, x22);
    uint32_t found = 0u;
    if (n >= 1) {
        uint32_t arr = m_ldp32(m, x22 + 8u);
        for (int64_t i = 0; i < (int64_t)n; i++) {
            if (m_ld32(m, arr + (uint32_t)i * 4u) == 3u) {
                if ((uint32_t)i != 0xffffffffu) {
                    found = (uint32_t)i;
                }
                break;
            }
        }
    }
    m_st32(m, sp32, found);

    for (uint32_t w20 = 0u; w20 < 8u; w20++) {
        c->x[0] = (uint64_t)(sp32 + 8u);
        c->x[1] = (uint64_t)sp32;
        c->x[2] = (uint64_t)w20;
        t28_call_hle(c, hle_game_010b5f40, 0x010b5f40ull, 0x01d18e84ull);

        c->x[0] = x19;
        c->x[1] = (uint64_t)(sp32 + 8u);
        t28_call_hle(c, hle_game_01d18ec0, 0x01d18ec0ull, 0x01d18e90ull);

#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = (uint64_t)(sp32 + 8u);
        t28_call(c, 0x010b6250ull, 0x01d18e98ull);
#endif
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 62. 0x01d1fcf0 (3 insns): MainScene::calc #16 singleton getter
ACNH_HOT void hle_game_01d1fcf0(Cpu *c) {
    c->x[0] = 0x04584520ull;
}

// 63. 0x01ca3760 (46 insns): MainScene::calc #16 flag scan
ACNH_HOT void hle_game_01ca3760(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x80ull);
    c->sp             = (uint64_t)sp32;

    uint32_t flag_va = (uint32_t)c->x[0] + 0x2960u;
    m_st8(m, flag_va, 0u);

    c->x[0] = (uint64_t)(sp32 + 0x38u);
    c->x[1] = 0ull;
    t28_call(c, 0x01955640ull, 0x01ca378cull);

    c->x[0] = (uint64_t)(sp32 + 0x20u);
    c->x[1] = 0ull;
    t28_call(c, 0x01955c30ull, 0x01ca3798ull);

    m_st64(m, sp32 + 8u,   m_ld64(m, sp32 + 0x38u));
    m_st64(m, sp32 + 0x10u, m_ld64(m, sp32 + 0x40u));
    m_st64(m, sp32 + 0x18u, m_ld64(m, sp32 + 0x48u));

    c->x[0] = (uint64_t)(sp32 + 8u);
    c->x[1] = (uint64_t)(sp32 + 0x20u);
    t28_call(c, 0x01956140ull, 0x01ca37b4ull);
    if ((c->x[0] & 1ull) == 0ull) {
        for (;;) {
            c->x[0] = (uint64_t)(sp32 + 8u);
            t28_call(c, 0x01956240ull, 0x01ca37c8ull);
            if (c->x[0] != 0ull) {
                t28_call(c, 0x0194e8c0ull, 0x01ca37d0ull);
                uint32_t d = (uint32_t)c->x[0] - 0x280u;
                if (d <= 6u && (((1u << d) & 0x49u) != 0u)) {
                    m_st8(m, flag_va, 1u);
                    break;
                }
            }
            c->x[0] = (uint64_t)(sp32 + 8u);
            t28_call(c, 0x01955c40ull, 0x01ca37f0ull);
            c->x[0] = (uint64_t)(sp32 + 8u);
            c->x[1] = (uint64_t)(sp32 + 0x20u);
            t28_call(c, 0x01956140ull, 0x01ca37fcull);
            if ((c->x[0] & 1ull) != 0ull) break;
        }
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 64. 0x01ca3820 (322 insns): MainScene::calc #16 villager group convo calc
ACNH_HOT void hle_game_01ca3820(Cpu *c) {
    uint8_t *m  = c->mem;
    uint64_t x0 = c->x[0];
    uint64_t x25 = m_ld64(m, (uint32_t)x0 + 0x2488u);
    if (x25 == (x0 + 0x2480ull)) {
        return;
    }

    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0xa0ull);
    c->sp             = (uint64_t)sp32;

    uint32_t x21 = m_ldp32(m, 0x042d2630u);
    uint32_t x23 = m_ldp32(m, 0x042d2638u);
    uint64_t x28 = x0 + 0x23a0ull;
    uint64_t x22 = x25 - 0xe0ull;
    m_st64(m, sp32 + 0x10u, m_ld64(m, 0x042d9040u) + 0x10ull);
    m_st64(m, sp32 + 0x18u, m_ld64(m, 0x042d2640u) + 0x10ull);

    do {
        if (m_ld64(m, (uint32_t)x22 + 0xd0u) != 0ull) {
            m_st64(m, sp32 + 0x20u, 0x040dc578ull);
            uint64_t x24 = m_ld64(m, (uint32_t)x22 + 8u);
            uint64_t x19 = x25 - 0xf0ull;
            uint64_t x1  = x24 - 0x10ull;
            int all_ok   = 1;

            if (x1 != x19) {
                c->x[0] = (uint64_t)(sp32 + 0x20u);
                c->x[1] = x1;
                t28_call(c, 0x01cb2560ull, 0x01ca3b8cull);
                if ((c->x[0] & 1ull) == 0ull) {
                    all_ok = 0;
                } else {
                    for (;;) {
                        x24 = m_ld64(m, (uint32_t)x24 + 8u);
                        x1  = x24 - 0x10ull;
                        if (x1 == x19) break;
                        uint64_t fn = m_ld64(m, m_ldp32(m, sp32 + 0x20u));
                        c->x[0] = (uint64_t)(sp32 + 0x20u);
                        c->x[1] = x1;
                        t28_call(c, fn, 0x01ca3bb0ull);
                        if ((c->x[0] & 1ull) == 0ull) {
                            all_ok = 0;
                            break;
                        }
                    }
                }
            }

            if (all_ok) {
                c->x[0] = x22;
                c->x[1] = 0ull;
                t28_call(c, 0x02967d30ull, 0x01ca3bc4ull);
                uint64_t elem = (c->x[0] == 0ull) ? 0ull : (c->x[0] - 0x10ull);
                c->x[0] = (uint64_t)(sp32 + 0x20u);
                c->x[1] = elem;
                c->x[2] = 0ull;
                t28_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x01ca3bdcull);

                uint64_t p24 = m_ld64(m, sp32 + 0x20u);
                if (p24 != 0ull) {
                    if ((t28_ldarb(m, x21) & 1u) == 0u) {
                        c->x[0] = (uint64_t)x21;
                        t28_call(c, 0x0320e3e0ull, 0x01ca3ac8ull);
                        if ((uint32_t)c->x[0] != 0u) {
                            m_st64(m, x23, m_ld64(m, sp32 + 0x18u));
                            c->x[0] = (uint64_t)x21;
                            t28_call(c, 0x0320e3f0ull, 0x01ca3adcull);
                        }
                    }
                    uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)p24) + 0x20u);
                    c->x[0] = p24;
                    c->x[1] = (uint64_t)x23;
                    t28_call(c, fn, 0x01ca3c00ull);
                    if ((c->x[0] & 1ull) == 0ull) {
                        m_st8(m, sp32 + 0x29u, 0u);
                    }
                }

                uint64_t p8 = m_ld64(m, sp32 + 0x20u);
                if (p8 != 0ull && m_ld8(m, sp32 + 0x28u) != 0u && m_ld8(m, sp32 + 0x29u) != 0u) {
                    uint64_t p_f = m_ld64(m, (uint32_t)p8 + 0x2f8u);
                    uint32_t g2  = m_ldp32(m, 0x042d9030u);
                    if ((t28_ldarb(m, g2) & 1u) == 0u) {
                        c->x[0] = (uint64_t)g2;
                        t28_call(c, 0x0320e3e0ull, 0x01ca3aecull);
                        if ((uint32_t)c->x[0] != 0u) {
                            m_st64(m, m_ldp32(m, 0x042d9038u), m_ld64(m, sp32 + 0x10u));
                            c->x[0] = (uint64_t)m_ldp32(m, 0x042d9030u);
                            t28_call(c, 0x0320e3f0ull, 0x01ca3b0cull);
                        }
                    }
                    if (p_f != 0ull) {
                        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)p_f));
                        c->x[0] = p_f;
                        c->x[1] = m_ld64(m, 0x042d9038u);
                        t28_call(c, fn, 0x01ca3c50ull);
                        if ((c->x[0] & 1ull) != 0ull) {
                            c->x[0] = p_f;
                            c->x[1] = 1ull;
                            t28_call(c, 0x01c0d210ull, 0x01ca3c60ull);
                        }
                    }
                }
                c->x[0] = (uint64_t)(sp32 + 0x20u);
                t28_call_noop_0103fcc0(c, 0x01ca3c68ull);
            }

            // Speaker timer tick
            uint64_t spk   = m_ld64(m, (uint32_t)x22 + 0xd0u);
            int32_t  old_t = (int32_t)m_ld32(m, (uint32_t)spk + 8u);
            if (old_t > 0) {
                m_st32(m, (uint32_t)spk + 8u, (uint32_t)(old_t - 1));
                if (old_t == 1) {
                    uint8_t  bdc     = m_ld8(m, (uint32_t)x22 + 0xdcu);
                    uint64_t spk1    = m_ld64(m, (uint32_t)x22 + 0xd0u);
                    int      do_set3 = (bdc != 0u);
                    if (!do_set3) {
                        uint32_t st = m_ld32(m, (uint32_t)spk1 + 4u);
                        if (st == 3u) {
                            do_set3 = 1;
                        } else {
                            if (st == 1u) {
                                uint32_t w24_cnt = m_ld32(m, (uint32_t)x22 + 0x10u);
                                c->x[0] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d2b68u));
                                t28_get_tls_value(c, 0x01ca39a4ull);
                                t28_call_hle(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x01ca39a8ull);
                                uint32_t rng  = (uint32_t)c->x[0];
                                uint64_t cur  = m_ld64(m, (uint32_t)x22 + 8u);
                                uint64_t node = cur - 0x10ull;
                                if (node != x19) {
                                    uint32_t w11 = (uint32_t)(((uint64_t)rng * (uint64_t)(w24_cnt - 1u)) >> 32);
                                    uint32_t w9  = 0u;
                                    do {
                                        if (w9 == w11) {
                                            uint64_t old_spk = m_ld64(m, (uint32_t)x22 + 0xd0u);
                                            if (old_spk != node) {
                                                m_st32(m, (uint32_t)old_spk + 4u, 2u);
                                                m_st64(m, (uint32_t)x22 + 0xd0u, node);
                                                m_st32(m, (uint32_t)node + 4u, 0u);
                                                uint64_t nspk = m_ld64(m, (uint32_t)x22 + 0xd0u);
                                                m_st32(m, (uint32_t)nspk + 8u, 0u);
                                                m_st32(m, (uint32_t)x22 + 0xd8u, 0u);
                                                break;
                                            }
                                            w11 = m_ld32(m, (uint32_t)x22 + 0x10u) - 1u;
                                        }
                                        cur  = m_ld64(m, (uint32_t)cur + 8u);
                                        node = cur - 0x10ull;
                                        w9++;
                                    } while (node != x19);
                                }
                            }
                            spk1 = m_ld64(m, (uint32_t)x22 + 0xd0u);
                            if (m_ld32(m, (uint32_t)spk1 + 4u) == 0u) {
                                c->x[0] = (uint64_t)(sp32 + 0x20u);
                                c->x[1] = spk1;
                                c->x[2] = 0ull;
                                t28_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x01ca3a10ull);
                                uint64_t p24 = m_ld64(m, sp32 + 0x20u);
                                if (p24 != 0ull) {
                                    if ((t28_ldarb(m, x21) & 1u) == 0u) {
                                        c->x[0] = (uint64_t)x21;
                                        t28_call(c, 0x0320e3e0ull, 0x01ca3b44ull);
                                        if ((uint32_t)c->x[0] != 0u) {
                                            m_st64(m, x23, m_ld64(m, 0x042d2640u) + 0x10ull);
                                            c->x[0] = (uint64_t)x21;
                                            t28_call(c, 0x0320e3f0ull, 0x01ca3b60ull);
                                        }
                                    }
                                    uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)p24) + 0x20u);
                                    c->x[0] = p24;
                                    c->x[1] = (uint64_t)x23;
                                    t28_call(c, fn, 0x01ca3a34ull);
                                    if ((c->x[0] & 1ull) == 0ull) {
                                        m_st8(m, sp32 + 0x29u, 0u);
                                    }
                                }
                                uint64_t p8 = m_ld64(m, sp32 + 0x20u);
                                if (p8 != 0ull && m_ld8(m, sp32 + 0x28u) != 0u && m_ld8(m, sp32 + 0x29u) != 0u) {
                                    m_st32(m, m_ldp32(m, (uint32_t)p8 + 0x2f8u) + 0xac1cu, 0u);
                                }
                                uint64_t cur  = m_ld64(m, (uint32_t)x22 + 8u);
                                uint64_t node = cur - 0x10ull;
                                while (node != x19) {
                                    if (m_ld64(m, (uint32_t)x22 + 0xd0u) != node) {
                                        m_st32(m, (uint32_t)node + 4u, 2u);
                                    }
                                    cur  = m_ld64(m, (uint32_t)cur + 8u);
                                    node = cur - 0x10ull;
                                }
                                c->x[0] = (uint64_t)(sp32 + 0x20u);
                                t28_call_noop_0103fcc0(c, 0x01ca3cf0ull);
                            }
                        }
                    }
                    if (do_set3) {
                        c->x[0] = (uint64_t)(sp32 + 0x20u);
                        c->x[1] = spk1;
                        c->x[2] = 0ull;
                        t28_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x01ca3c98ull);
                        uint64_t p24 = m_ld64(m, sp32 + 0x20u);
                        if (p24 != 0ull) {
                            if ((t28_ldarb(m, x21) & 1u) == 0u) {
                                c->x[0] = (uint64_t)x21;
                                t28_call(c, 0x0320e3e0ull, 0x01ca3b1cull);
                                if ((uint32_t)c->x[0] != 0u) {
                                    m_st64(m, x23, m_ld64(m, 0x042d2640u) + 0x10ull);
                                    c->x[0] = (uint64_t)x21;
                                    t28_call(c, 0x0320e3f0ull, 0x01ca3b38ull);
                                }
                            }
                            uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)p24) + 0x20u);
                            c->x[0] = p24;
                            c->x[1] = (uint64_t)x23;
                            t28_call(c, fn, 0x01ca3cbcull);
                            if ((c->x[0] & 1ull) == 0ull) {
                                m_st8(m, sp32 + 0x29u, 0u);
                            }
                        }
                        uint64_t p8 = m_ld64(m, sp32 + 0x20u);
                        if (p8 != 0ull && m_ld8(m, sp32 + 0x28u) != 0u && m_ld8(m, sp32 + 0x29u) != 0u) {
                            m_st32(m, m_ldp32(m, (uint32_t)p8 + 0x2f8u) + 0xac1cu, 3u);
                        }
                        c->x[0] = (uint64_t)(sp32 + 0x20u);
                        t28_call_noop_0103fcc0(c, 0x01ca3cf0ull);
                    }
                }
            }

            // Non-speaker member timers
            uint64_t x27 = m_ld64(m, (uint32_t)x22 + 8u);
            uint64_t m24 = x27 - 0x10ull;
            while (m24 != x19) {
                if (m_ld64(m, (uint32_t)x22 + 0xd0u) != m24) {
                    int32_t old_m = (int32_t)m_ld32(m, (uint32_t)m24 + 8u);
                    if (old_m > 0) {
                        m_st32(m, (uint32_t)m24 + 8u, (uint32_t)(old_m - 1));
                        if (old_m == 1) {
                            c->x[0] = (uint64_t)(sp32 + 0x20u);
                            c->x[1] = m24;
                            c->x[2] = 0ull;
                            t28_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x01ca38e0ull);
                            uint64_t p0 = m_ld64(m, sp32 + 0x20u);
                            if (p0 != 0ull) {
                                if ((t28_ldarb(m, x21) & 1u) == 0u) {
                                    c->x[0] = (uint64_t)x21;
                                    t28_call(c, 0x0320e3e0ull, 0x01ca394cull);
                                    if ((uint32_t)c->x[0] != 0u) {
                                        m_st64(m, x23, m_ld64(m, 0x042d2640u) + 0x10ull);
                                        c->x[0] = (uint64_t)x21;
                                        t28_call(c, 0x0320e3f0ull, 0x01ca3970ull);
                                    }
                                }
                                uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)p0) + 0x20u);
                                c->x[0] = p0;
                                c->x[1] = (uint64_t)x23;
                                t28_call(c, fn, 0x01ca3900ull);
                                if ((c->x[0] & 1ull) == 0ull) {
                                    m_st8(m, sp32 + 0x29u, 0u);
                                }
                            }
                            uint64_t p8 = m_ld64(m, sp32 + 0x20u);
                            if (p8 != 0ull && m_ld8(m, sp32 + 0x28u) != 0u && m_ld8(m, sp32 + 0x29u) != 0u) {
                                uint32_t w9 = m_ld32(m, (uint32_t)m24 + 4u);
                                if (w9 != 5u) {
                                    m_st32(m, m_ldp32(m, (uint32_t)p8 + 0x2f8u) + 0xac1cu, w9);
                                }
                            }
                            c->x[0] = (uint64_t)(sp32 + 0x20u);
                            t28_call_noop_0103fcc0(c, 0x01ca393cull);
                        }
                    }
                }
                x27 = m_ld64(m, (uint32_t)x27 + 8u);
                m24 = x27 - 0x10ull;
            }
        }
        x25 = m_ld64(m, (uint32_t)x25 + 8u);
        x22 = x25 - 0xe0ull;
    } while (x22 != x28);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 65. 0x01d29710 (~508 insns): MainScene::calc #16 New Year countdown check
//     (15-insn native C fast-path returns immediately 364/365 days!)
ACNH_HOT void hle_game_01d29710(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x70ull);
    c->sp             = (uint64_t)sp32;

    uint32_t x19 = (uint32_t)c->x[0];

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0df0u));
    t28_call(c, 0x01bc8740ull, 0x01d29744ull);
    if ((c->x[0] & 1ull) == 0ull) goto out_9710;

#ifndef GAME_HOT_HLE_STANDALONE
    uint64_t t_9710 = m_ld64(m, m_ldp32(m, m_ldp32(m, 0x042d1cd0u)) + 0x4060u);
    {
        uint64_t x20    = t_9710;
#else
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d1cd0u));
    t28_call(c, 0x011fcac0ull, 0x01d29758ull);
    {
        uint64_t x20    = c->x[0];
#endif
        uint32_t month  = (uint32_t)((x20 >> 16) & 0xffu);
        uint32_t day    = (uint32_t)((x20 >> 24) & 0xffu);
        uint32_t hour_u = (uint32_t)((x20 >> 32) & 0xffu);
        int32_t  hour_s = (int32_t)(int8_t)hour_u;
        int32_t  min_s  = (int32_t)(int8_t)((x20 >> 40) & 0xffu);

        if (month == 1u) {
            if (day != 1u) goto out_9710;
            uint64_t vt = m_ld64(m, 0x042d0668u) + 0x10ull;
            if (hour_s > 1) {
                if (hour_s > 4) goto out_9710;
                m_st64(m, sp32,      vt);
                m_st64(m, sp32 + 8u, 0x03965821ull);
                c->x[0] = (uint64_t)sp32;
                t28_call(c, 0x01f46b50ull, 0x01d29a64ull);
                if ((int32_t)c->x[0] > 5) goto out_9710;
                m_st64(m, sp32,      vt);
                m_st64(m, sp32 + 8u, 0x03965821ull);
                c->x[0] = (uint64_t)sp32;
                c->x[1] = 6ull;
                t28_call(c, 0x01f46c70ull, 0x01d29a7cull);
                goto clear_all_9710;
            }
            uint32_t tgt = ((hour_u == 1u) ? 4u : 2u) | ((min_s > 0x1d) ? 1u : 0u);
            m_st64(m, sp32,      vt);
            m_st64(m, sp32 + 8u, 0x03965821ull);
            c->x[0] = (uint64_t)sp32;
            t28_call(c, 0x01f46b50ull, 0x01d29828ull);
            if ((int32_t)c->x[0] >= (int32_t)tgt) goto out_9710;
            m_st64(m, sp32,      vt);
            m_st64(m, sp32 + 8u, 0x03965821ull);
            c->x[0] = (uint64_t)sp32;
            c->x[1] = (uint64_t)tgt;
            t28_call(c, 0x01f46c70ull, 0x01d29840ull);

            c->x[0] = 0x6622bd46ull;
            t28_call(c, 0x01fe8370ull, 0x01d2984cull);

            m_st64(m, sp32,      vt);
            m_st64(m, sp32 + 8u, 0x03965821ull);
            c->x[0] = (uint64_t)sp32;
            t28_call(c, 0x01f46b50ull, 0x01d29858ull);
            uint32_t cur_st = (uint32_t)c->x[0];
            uint32_t mask   = 0xffffffffu;
            if (cur_st != 2u) {
                uint32_t w26 = 2u - cur_st;
                uint32_t rng_slot = m_ldp32(m, 0x042d2b68u);
                do {
                    for (uint32_t i = 0u; i < 10u; i++) {
                        if (m_ld8(m, x19 + 0x9edu + i * 0x9f8u) == 0u) {
                            mask &= ~(1u << i);
                        } else {
                            c->x[0] = (uint64_t)m_ld32(m, rng_slot);
                            t28_get_tls_value(c, 0x01d298b0ull + (uint64_t)i * 0x28ull);
                            t28_call_hle(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x01d298b4ull + (uint64_t)i * 0x28ull);
                            uint32_t r = (uint32_t)(((uint64_t)(uint32_t)c->x[0] * 100ull) >> 32);
                            if (r <= 0x13u) {
                                mask &= ~(1u << i);
                            }
                        }
                    }
                    w26++;
                } while (w26 != 0u);
            }
            for (uint32_t i = 0u; i < 10u; i++) {
                if (m_ld8(m, x19 + 0x9edu + i * 0x9f8u) != 0u) {
                    c->x[0] = (uint64_t)i;
                    c->x[1] = (uint64_t)((mask >> i) & 1u);
                    t28_call(c, 0x01cc4f00ull, 0x01d29e10ull + (uint64_t)i * 0x18ull);
                }
            }
            goto out_9710;
        }

        if (month == 12u && day == 31u && hour_u == 23u) {
            uint64_t vt = m_ld64(m, 0x042d0668u) + 0x10ull;
            m_st64(m, sp32,      vt);
            m_st64(m, sp32 + 8u, 0x03965821ull);
            c->x[0] = (uint64_t)sp32;
            t28_call(c, 0x01f46b50ull, 0x01d297a4ull);
            if ((uint32_t)c->x[0] == 0u) {
                if (min_s < 0x1e) goto clear_all_9710;
                if (min_s < 0x32) {
                    m_st64(m, sp32,      vt);
                    m_st64(m, sp32 + 8u, 0x03965821ull);
                    c->x[0] = (uint64_t)sp32;
                    c->x[1] = 1ull;
                    t28_call(c, 0x01f46c70ull, 0x01d29f1cull);
                    c->x[0] = 0x6622bd46ull;
                    t28_call(c, 0x01fe8370ull, 0x01d29f28ull);
                    uint32_t w21  = (uint32_t)c->x[0];
                    uint32_t mask = 0u;
                    for (uint32_t i = 0u; i < 10u; i++) {
                        if (m_ld8(m, x19 + 0x9edu + i * 0x9f8u) != 0u) {
                            uint64_t lr_ea0 = (i == 0u) ? 0x01d29f4cull : (0x01d29f90ull + (uint64_t)(i - 1u) * 0x38ull);
                            uint64_t lr_8c0 = (i == 0u) ? 0x01d29f54ull : (0x01d29f98ull + (uint64_t)(i - 1u) * 0x38ull);
                            c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3e50u));
                            c->x[1] = (uint64_t)i;
                            c->x[2] = 0ull;
                            t28_call(c, 0x01cc1ea0ull, lr_ea0);
                            c->x[1] = (uint64_t)w21;
                            t28_call(c, 0x01cc18c0ull, lr_8c0);
                            if ((c->x[0] & 1ull) != 0ull) {
                                mask |= (1u << i);
                            }
                        }
                    }
                    c->x[0] = (uint64_t)mask;
                    t28_call(c, 0x0298b590ull, 0x01d2a16cull);
                    float   s0  = (float)(int32_t)c->x[0] * m_ldf32(m, 0x039d5e28u) + 0.5f;
                    int32_t cnt = t28_fcvtzs_i32(s0);
                    if (cnt != 0) {
                        uint64_t x19_cnt  = (uint64_t)(uint32_t)cnt;
                        uint32_t rng_slot = m_ldp32(m, 0x042d2b68u);
                        for (;;) {
                            c->x[0] = (uint64_t)m_ld32(m, rng_slot);
                            t28_get_tls_value(c, 0x01d2a1a4ull);
                            t28_call_hle(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x01d2a1a8ull);
                            uint32_t w23 = (uint32_t)((x19_cnt * (uint64_t)(uint32_t)c->x[0]) >> 32) + 1u;
                            c->x[0] = (uint64_t)mask;
                            t28_call(c, 0x0298b590ull, 0x01d2a1d0ull);
                            if ((int32_t)c->x[0] < (int32_t)w23) {
                                c->x[0] = 0xffffffffull;
                            } else {
                                c->x[0] = (uint64_t)mask;
                                c->x[1] = (uint64_t)w23;
                                t28_call(c, 0x0298b630ull, 0x01d2a1ecull);
                            }
                            c->x[1] = 1ull;
                            t28_call(c, 0x01cc4f00ull, 0x01d2a1fcull);
                            int done = ((uint32_t)x19_cnt == 1u);
                            x19_cnt -= 1ull;
                            if (done) break;
                        }
                    }
                    goto out_9710;
                }
            } else {
                m_st64(m, sp32,      vt);
                m_st64(m, sp32 + 8u, 0x03965821ull);
                c->x[0] = (uint64_t)sp32;
                t28_call(c, 0x01f46b50ull, 0x01d297b8ull);
                if (min_s < 0x32 || (uint32_t)c->x[0] != 1u) goto out_9710;
            }

            // 0x01d29a94: Dec 31 23:50+
            m_st64(m, sp32,      vt);
            m_st64(m, sp32 + 8u, 0x03965821ull);
            c->x[0] = (uint64_t)sp32;
            c->x[1] = 2ull;
            t28_call(c, 0x01f46c70ull, 0x01d29aa8ull);
            c->x[0] = 0x6622bd46ull;
            t28_call(c, 0x01fe8370ull, 0x01d29ab4ull);
            uint32_t w20_id = (uint32_t)c->x[0];
            for (uint32_t i = 0u; i < 10u; i++) {
                if (m_ld8(m, x19 + 0x9edu + i * 0x9f8u) != 0u) {
                    uint64_t lr_ea0 = 0x01d29ad8ull + (uint64_t)i * 0x3cull;
                    uint64_t lr_8c0 = 0x01d29ae0ull + (uint64_t)i * 0x3cull;
                    uint64_t lr_f00 = (i == 9u) ? 0x01d29ee8ull : (0x01d29af0ull + (uint64_t)i * 0x3cull);
                    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3e50u));
                    c->x[1] = (uint64_t)i;
                    c->x[2] = 0ull;
                    t28_call(c, 0x01cc1ea0ull, lr_ea0);
                    c->x[1] = (uint64_t)w20_id;
                    t28_call(c, 0x01cc18c0ull, lr_8c0);
                    if ((c->x[0] & 1ull) != 0ull) {
                        c->x[0] = (uint64_t)i;
                        c->x[1] = 1ull;
                        t28_call(c, 0x01cc4f00ull, lr_f00);
                    }
                }
            }
        }
        goto out_9710;
    }

clear_all_9710:
    for (uint32_t i = 0u; i < 10u; i++) {
        if (m_ld8(m, x19 + 0x9edu + i * 0x9f8u) != 0u) {
            uint64_t lr_clr = (i == 9u) ? 0x01d29ee8ull : (0x01d29d20ull + (uint64_t)i * 0x18ull);
            c->x[0] = (uint64_t)i;
            c->x[1] = 0ull;
            t28_call(c, 0x01cc4f00ull, lr_clr);
        }
    }

out_9710:
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 66..71. TaskMgr / Framework COLD 1-insn tail-branch thunks (0x02c703a0..0x02c703f0)
ACNH_HOT void hle_game_02c703a0(Cpu *c) {
    t28_tailcall_hle(c, hle_game_02977c50, 0x02977c50ull);
}
ACNH_HOT void hle_game_02c703b0(Cpu *c) {
    t28_tailcall_hle(c, hle_game_02977960, 0x02977960ull);
}
ACNH_HOT void hle_game_02c703c0(Cpu *c) {
    t28_tailcall_hle(c, hle_game_02977d00, 0x02977d00ull);
}
ACNH_HOT void hle_game_02c703d0(Cpu *c) {
    t28_tailcall_hle(c, hle_game_02977f20, 0x02977f20ull);
}
ACNH_HOT void hle_game_02c703e0(Cpu *c) {
    t28_tailcall_hle(c, hle_game_02977e30, 0x02977e30ull);
}
ACNH_HOT void hle_game_02c703f0(Cpu *c) {
    t28_tailcall_hle(c, hle_game_02978330, 0x02978330ull);
}

// 72. 0x02977c50 (41 insns): Framework::procCalc_ (target of 0x02c703a0)
ACNH_HOT void hle_game_02977c50(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];

    c->x[0] = m_ld64(m, (uint32_t)x19 + 0x38u);
    t28_call(c, 0x0297ce70ull, 0x02977c68ull);

    x19 = m_ld64(m, (uint32_t)x19 + 0x40u);
    uint32_t g = m_ldp32(m, 0x043192c0u);
    if ((t28_ldarb(m, g) & 1u) == 0u) {
        c->x[0] = (uint64_t)g;
        t28_call(c, 0x0320e3e0ull, 0x02977cb8ull);
        if ((uint32_t)c->x[0] != 0u) {
            m_st64(m, m_ldp32(m, 0x043192c8u), m_ld64(m, 0x043192d0u) + 0x10ull);
            c->x[0] = (uint64_t)m_ldp32(m, 0x043192c0u);
            t28_call(c, 0x0320e3f0ull, 0x02977ce0ull);
        }
    }

    if (x19 != 0ull) {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x19));
        c->x[0] = x19;
        c->x[1] = m_ld64(m, 0x043192c8u);
        t28_call(c, fn, 0x02977c98ull);
        c->x[0] = ((c->x[0] & 1ull) != 0ull) ? x19 : 0ull;
    } else {
        c->x[0] = 0ull;
    }

    c->x[30] = saved_lr;
    t28_tailcall(c, 0x0297abe0ull);
}

// 73. 0x02977d00 (75 insns): Framework::procDrawEnd_ (target of 0x02c703c0)
ACNH_HOT void hle_game_02977d00(Cpu *c) {
    uint8_t *m  = c->mem;
    uint64_t x0 = c->x[0];
    if (m_ld8(m, (uint32_t)x0 + 0x243u) == 0u) {
        return;
    }

    uint64_t saved_lr = c->x[30];
    uint64_t x19      = x0;
    uint32_t x19_32   = (uint32_t)x19;
    uint64_t x20      = m_ld64(m, m_ldp32(m, 0x042e7ad8u)) + 0x118ull;

    c->x[0] = x20;
    t28_call_hle(c, hle_game_029a25a0, 0x029a25a0ull, 0x02977d34ull);

    m_st8(m, x19_32 + 0x241u, 1u);
#ifndef GAME_HOT_HLE_STANDALONE
    t51_signal_proc_reset_ready();
#endif

    uint64_t x21 = x19 + 0x248ull;
    {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x21) + 0x10u);
        c->x[0] = x21;
        t28_call(c, fn, 0x02977d50ull);
    }
    uint64_t x1_1c8 = m_ld64(m, x19_32 + 0x1c8u);
    uint64_t x2_208 = x19 + 0x208ull;
    if ((c->x[0] & 1ull) != 0ull) {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x21));
        c->x[0] = x21;
        c->x[1] = x1_1c8;
        c->x[2] = x2_208;
        t28_call(c, fn, 0x02977d6cull);
    } else {
        c->x[0] = x1_1c8;
        c->x[1] = 1ull;
        c->x[2] = x2_208;
        T28_CALL_NVN(c, 0x04317e78u, nvnQueueSubmitCommands, 0x02977d8cull);
    }

    {
        c->x[0] = m_ld64(m, x19_32 + 0x1c8u);
        c->x[1] = m_ld64(m, x19_32 + 0x1f0u);
        c->x[2] = 0ull;
        c->x[3] = 0ull;
        T28_CALL_NVN(c, 0x043189f0u, nvnQueueFenceSync, 0x02977dacull);
    }
    {
        c->x[0] = m_ld64(m, x19_32 + 0x1c8u);
        T28_CALL_NVN(c, 0x04317e80u, nvnQueueFlush, 0x02977dc0ull);
    }
    {
        uint64_t prev = m_ld64(m, x19_32 + 0x1b8u);
        c->x[0] = m_ld64(m, x19_32 + 0x188u);
        T28_CALL_NVN(c, 0x04318700u, nvnCommandBufferGetCommandMemoryUsed, 0x02977dd8ull);
        m_st64(m, x19_32 + 0x1b8u, (prev > c->x[0]) ? prev : c->x[0]);
    }
    {
        uint64_t prev = m_ld64(m, x19_32 + 0x1c0u);
        c->x[0] = m_ld64(m, x19_32 + 0x188u);
        T28_CALL_NVN(c, 0x04318718u, nvnCommandBufferGetControlMemoryUsed, 0x02977dfcull);
        m_st64(m, x19_32 + 0x1c0u, (prev > c->x[0]) ? prev : c->x[0]);
    }
    {
        uint64_t fn = m_ld64(m, m_ldp32(m, x19_32) + 0x100u);
        c->x[0] = x19;
        t28_call(c, fn, 0x02977e18ull);
    }

    c->x[0]  = x20;
    c->x[30] = saved_lr;
    t28_tailcall_hle(c, hle_game_029a25c0, 0x029a25c0ull);
}

// 74. 0x02977e30 (18 insns): Framework::procPresent_ (target of 0x02c703e0)
ACNH_HOT void hle_game_02977e30(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x0      = c->x[0];
    uint32_t x0_32   = (uint32_t)x0;
    if (m_ld32(m, x0_32 + 0x50u) != 2u) {
        return;
    }

    uint64_t saved_lr = c->x[30];
    uint64_t cb       = m_ld64(m, x0_32 + 0x170u);
    if (cb != 0ull) {
        t28_call(c, cb, 0x02977e58ull);
    }

    c->x[0]  = m_ld64(m, x0_32 + 0x158u);
    c->x[30] = saved_lr;
    if (m_ld8(m, x0_32 + 0xbeu) != 0u) {
        t28_tailcall(c, 0x0297f220ull);
    } else {
        t28_tailcall(c, 0x0297f1c0ull);
    }
}

// 75. 0x02978330 (22 insns): Framework::procFrameTime_ (target of 0x02c703f0)
ACNH_HOT void hle_game_02978330(Cpu *c) {
    uint8_t *m      = c->mem;
    uint64_t x19    = c->x[0];
    uint32_t x19_32 = (uint32_t)x19;
    if (((uint32_t)(~m_ld8(m, x19_32 + 0x242u)) & 3u) == 0u) {
        return;
    }

    uint64_t saved_lr = c->x[30];
    c->x[0] = m_ld64(m, x19_32 + 0x198u);
    t28_call(c, 0x029801a0ull, 0x02978358ull);

    c->x[0] = m_ld64(m, x19_32 + 0x198u) + 0x10ull;
    t28_call(c, 0x029801a0ull, 0x02978364ull);

    int64_t dt = (int64_t)(c->x[0] - m_ld64(m, x19_32 + 0xf8u));
    if ((int64_t)m_ld64(m, x19_32 + 0x130u) < dt) {
        m_st64(m, x19_32 + 0x130u, (uint64_t)dt);
    }

    c->x[30] = saved_lr;
}

// 76. 0x02979420 (31 insns): sead::MethodTreeMgr / TaskMgr::dispatchCalc (direct-calls 0x0297cc70)
ACNH_HOT void hle_game_02979420(Cpu *c) {
    uint8_t *m      = c->mem;
    uint64_t x19    = c->x[0];
    uint32_t x19_32 = (uint32_t)x19;
    if (m_ld8(m, x19_32 + 8u) == 0u) {
        return;
    }

    uint64_t saved_lr = c->x[30];
    uint64_t x21      = x19 + 0x20ull;
    uint64_t cur      = m_ld64(m, x19_32 + 0x28u);
    if (cur != x21) {
        uint64_t x20 = m_ld64(m, x19_32 + 0x10u);
        do {
            uint64_t next = m_ld64(m, (uint32_t)cur + 8u);
            uint64_t obj  = m_ld64(m, (uint32_t)cur + 0x10u) + 0x40ull;
            uint64_t fn   = m_ld64(m, m_ldp32(m, (uint32_t)obj));
            c->x[0] = obj;
            c->x[1] = x20;
            t28_call(c, fn, 0x0297946cull);
            cur = next;
        } while (cur != x21);
    }

    c->x[0] = m_ld64(m, x19_32 + 0x38u);
    t28_call_hle(c, hle_game_0297cc70, 0x0297cc70ull, 0x02979484ull);

    m_st8(m,  x19_32 + 8u, 0u);
    m_st64(m, x19_32 + 0x10u, 0ull);
    c->x[30] = saved_lr;
}

// 77. 0x0297cc70 (125 insns): sead::TaskMgr::calc
ACNH_HOT void hle_game_0297cc70(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint32_t x19_32   = (uint32_t)x19;

    t28_call_hle(c, hle_game_029a25a0, 0x029a25a0ull, 0x0297cc8cull);

    uint64_t x20 = m_ld64(m, x19_32 + 0x120u);
    if (x20 != 0ull) {
        c->x[0] = m_ld64(m, m_ldp32(m, x19_32 + 0x40u) + 0x40u) + 8ull;
        t28_call(c, 0x029a25b0ull, 0x0297cca4ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = x19;
            c->x[1] = x20;
            t28_call(c, 0x0297c740ull, 0x0297ccb4ull);
            c->x[0] = m_ld64(m, m_ldp32(m, x19_32 + 0x40u) + 0x40u) + 8ull;
            t28_call_hle(c, hle_game_029a25c0, 0x029a25c0ull, 0x0297ccc4ull);
        }
    }

    // Drain 4 task OffsetLists
    static const struct {
        uint32_t sent_off, head_off, cnt_off;
        uint64_t erase_lr;
    } kLists[4] = {
        { 0x58u, 0x60u, 0x68u, 0x0297cce8ull },
        { 0x88u, 0x90u, 0x98u, 0x0297cd24ull },
        { 0xb8u, 0xc0u, 0xc8u, 0x0297cd60ull },
        { 0xd0u, 0xd8u, 0xe0u, 0x0297cda0ull },
    };
    for (uint32_t li = 0u; li < 4u; li++) {
        uint64_t sent = x19 + (uint64_t)kLists[li].sent_off;
        uint64_t cur  = m_ld64(m, x19_32 + kLists[li].head_off);
        while (cur != sent) {
            uint64_t next = m_ld64(m, (uint32_t)cur + 8u);
            if (m_ld64(m, (uint32_t)cur + 0x18u) != 0ull) {
                m_st64(m, (uint32_t)cur + 0x18u, 0ull);
                t28_list_erase_02967c60(c, cur, kLists[li].erase_lr);
                m_st32(m, x19_32 + kLists[li].cnt_off, m_ld32(m, x19_32 + kLists[li].cnt_off) - 1u);
            }
            cur = next;
        }
    }

    {
        uint32_t cnt_va = m_ldp32(m, 0x04319380u);
        int32_t  w8     = (int32_t)m_ld32(m, cnt_va);
        if (w8 >= 1) {
            int64_t i = 0;
            do {
                uint64_t obj = m_ld64(m, x19_32 + 0xe8u + (uint32_t)i * 8u);
                if (obj != 0ull) {
                    uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x58u);
                    c->x[0] = obj;
                    t28_call(c, fn, 0x0297cde8ull);
                    w8 = (int32_t)m_ld32(m, cnt_va);
                }
                i++;
            } while (i < (int64_t)w8);
        }
    }

    c->x[0] = x19;
    t28_call(c, 0x0297b900ull, 0x0297ce00ull);

    m_st64(m, x19_32 + 0x120u, 0ull);
    m_st32(m, x19_32 + 0x1d4u, 1u);
    m_st64(m, x19_32 + 0x1c0u, x19 + 0x120ull);
    m_st64(m, x19_32 + 0x1b0u, 0ull);

    c->x[0] = x19;
    t28_call_hle(c, hle_game_029a25a0, 0x029a25a0ull, 0x0297ce20ull);

    uint64_t p1b0 = m_ld64(m, x19_32 + 0x1b0u);
    if (p1b0 != 0ull) {
        c->x[0] = p1b0;
        c->x[1] = x19 + 0x128ull;
        t28_call(c, 0x0297d7a0ull, 0x0297ce30ull);
    } else {
        c->x[0] = x19;
        c->x[1] = x19 + 0x128ull;
        c->x[2] = 0ull;
        t28_call(c, 0x0297c470ull, 0x0297ce44ull);
    }

    c->x[0] = x19;
    t28_call_hle(c, hle_game_029a25c0, 0x029a25c0ull, 0x0297ce4cull);

    c->x[0]  = x19;
    c->x[30] = saved_lr;
    t28_tailcall_hle(c, hle_game_029a25c0, 0x029a25c0ull);
}

// ============================================================================
// 78. 0x0179f720: WorldAoMap::calcViewMatrix (227 insns, NEON view*proj*bias)
//     0-ULP Big-Endian-safe native C HLE; direct-calls hle_game_029a6c70,
//     inlines 0x01795ae0 & skips 1-insn ret dtors 0x029a6c50 / 0x029a4dd0!
// ============================================================================
ACNH_HOT void hle_game_0179f720(Cpu *c) {
    if ((uint32_t)c->x[1] != 0u) {
        return;
    }

    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x180ull);
    c->sp             = (uint64_t)sp32;

    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[3];
    uint32_t x23 = m_ldp32(m, m_ldp32(m, x21 + 0x280u) + 8u);
    uint32_t x25 = sp32 + 0xb0u;
    uint32_t x20 = x25 + 8u;

    // [x23 + 0x250]->vt[+0xf0]
    uint32_t x22_p;
    {
        uint32_t obj = x23 + 0x250u;
        uint64_t fn  = m_ld64(m, m_ldp32(m, obj) + 0xf0u);
        c->x[0] = (uint64_t)obj;
        t28_call(c, fn, 0x0179f774ull);
        x22_p = (uint32_t)c->x[0];
    }

    uint32_t w8  = m_ld32(m, x21 + 0x734u);
    uint32_t w24 = m_ld32(m, x21 + 0x738u);
    uint32_t w9  = m_ld32(m, x21 + 0x73cu);

    // Initialize stack LookAtCamera at [sp + 0xb0]
    uint32_t id_mtx = m_ldp32(m, 0x042d17b0u);
    memcpy(m + sp32 + 0xb8u, m + id_mtx, 0x30u);

    uint64_t x26_vt = m_ld64(m, 0x042d5cc8u);
    m_st64(m, sp32 + 0xb0u, x26_vt + 0x10ull);
    m_st32(m, sp32 + 0xe8u, w8);
    m_st32(m, sp32 + 0xecu, w24);
    m_st32(m, sp32 + 0xf0u, w9);
    m_st32(m, sp32 + 0xf4u, w8);
    m_st32(m, sp32 + 0xf8u, 0u);
    m_st32(m, sp32 + 0xfcu, w9);

    // Up-vector normalize (0x0179f7c4..0x0179f834, 0x0179fa98..0x0179faa8)
    {
        uint32_t vec_va = m_ldp32(m, 0x042d4a50u);
        float vx  = m_ldf32(m, vec_va + 0u);
        float vy  = m_ldf32(m, vec_va + 4u);
        float vz  = m_ldf32(m, vec_va + 8u);
        float s10 = t28_fneg_f32(vx);
        float s8  = t28_fneg_f32(vy);
        float s9  = t28_fneg_f32(vz);
        float sq  = ((vx * vx) + (vy * vy)) + (vz * vz);
        float s0  = t28_fsqrt_f32(sq);
        m_stf32(m, sp32 + 0x100u, s10);
        m_stf32(m, sp32 + 0x104u, s8);
        m_stf32(m, sp32 + 0x108u, s9);
        if ((f32_to_u32(s0) & 0x7fffffffu) > 0x7f800000u) {
            v_set_f32_zero_hi(c, 0u, sq);
            t28_call(c, 0x0320e570ull, 0x0179faa0ull);
            s0 = v_get_f32(c, 0u);
        }
        if (s0 > 0.0f) {
            float inv = 1.0f / s0;
            m_stf32(m, sp32 + 0x100u, inv * s10);
            m_stf32(m, sp32 + 0x104u, inv * s8);
            m_stf32(m, sp32 + 0x108u, inv * s9);
        }
    }

    // Call LookAtCamera::doUpdateMatrix via [x26_vt + 0x30]
    {
        uint64_t fn_cam = m_ld64(m, (uint32_t)x26_vt + 0x30u);
        c->x[0] = (uint64_t)x25;
        c->x[1] = (uint64_t)x20;
        t28_call(c, fn_cam, 0x0179f844ull);
    }

    uint32_t x26_dst = m_ldp32(m, x19 + 0x18u);
    memcpy(m + x26_dst + 0x6db0u, m + x20, 0x30u);

    // [x23 + 0x1f0]->vt[+0xf0] and [x23 + 0x220]->vt[+0xf0]
    float s8_near;
    {
        uint32_t obj = x23 + 0x1f0u;
        uint64_t fn  = m_ld64(m, m_ldp32(m, obj) + 0xf0u);
        c->x[0] = (uint64_t)obj;
        t28_call(c, fn, 0x0179f870ull);
        s8_near = m_ldf32(m, (uint32_t)c->x[0]);
    }
    float s0_far_add;
    {
        uint32_t obj = x23 + 0x220u;
        uint64_t fn  = m_ld64(m, m_ldp32(m, obj) + 0xf0u);
        c->x[0] = (uint64_t)obj;
        t28_call(c, fn, 0x0179f884ull);
        s0_far_add = m_ldf32(m, (uint32_t)c->x[0]);
    }

    // Build OrthoProjection at [sp + 0x00] via 0x029a75a0 & 0x029a6c70
    {
        float s1_far = (u32_to_f32(w24) + m_ldf32(m, 0x039d6280u)) + s0_far_add;
        float s5_px  = m_ldf32(m, x22_p + 0u);
        float s2_py  = m_ldf32(m, x22_p + 4u);
        c->x[0] = (uint64_t)sp32;
        v_set_f32_zero_hi(c, 0u, s8_near);
        v_set_f32_zero_hi(c, 1u, s1_far);
        v_set_f32_zero_hi(c, 2u, s2_py);
        v_set_f32_zero_hi(c, 3u, t28_fneg_f32(s2_py));
        v_set_f32_zero_hi(c, 4u, t28_fneg_f32(s5_px));
        v_set_f32_zero_hi(c, 5u, s5_px);
        t28_call(c, 0x029a75a0ull, 0x0179f8b4ull);
    }

    uint32_t x22_dst = m_ldp32(m, x19 + 0x18u);
    c->x[0] = (uint64_t)sp32;
    t28_call_hle(c, hle_game_029a6c70, 0x029a6c70ull, 0x0179f8c0ull);
    uint32_t pmtx = (uint32_t)c->x[0];

    // Copy 4x4 projection matrix -> [x22_dst + 0x6e70..0x6eaf]
    memcpy(m + x22_dst + 0x6e70u, m + pmtx, 0x40u);

    // Exact 0-ULP NEON view * proj * texture-bias matrix multiply (0x0179f8c0..0x0179f9b4)
#ifdef __WIIU__
    {
        static const T28PsVec4 k_ao_c = { .f = { 0.5f, -0.5f, 0.0f, 0.0f } };
        T28PsVec4 pm[4], vm[3], rm[4], om[4];
        t28_ps_stage_in4(m, pmtx + 0x00u, &pm[0]);
        t28_ps_stage_in4(m, pmtx + 0x10u, &pm[1]);
        t28_ps_stage_in4(m, pmtx + 0x20u, &pm[2]);
        t28_ps_stage_in4(m, pmtx + 0x30u, &pm[3]);
        t28_ps_stage_in4(m, x26_dst + 0x6db0u, &vm[0]);
        t28_ps_stage_in4(m, x26_dst + 0x6dc0u, &vm[1]);
        t28_ps_stage_in4(m, x26_dst + 0x6dd0u, &vm[2]);
        // Pass 1: rm[r] = vm[0]*pm[r][0] + vm[1]*pm[r][1] + vm[2]*pm[r][2] + {0,0,0,pm[r][3]}
        {
            double v00, v01, v10, v11, v20, v21, z, p01, p23, t0, t1, w;
            __asm__ volatile(
                "psq_l      %[v00],  0(%[v]), 0, 0\n\t"
                "psq_l      %[v01],  8(%[v]), 0, 0\n\t"
                "psq_l      %[v10], 16(%[v]), 0, 0\n\t"
                "psq_l      %[v11], 24(%[v]), 0, 0\n\t"
                "psq_l      %[v20], 32(%[v]), 0, 0\n\t"
                "psq_l      %[v21], 40(%[v]), 0, 0\n\t"
                "psq_l      %[z],    8(%[kc]), 0, 0\n\t"
                // Row 0
                "psq_l      %[p01],  0(%[p]), 0, 0\n\t"
                "psq_l      %[p23],  8(%[p]), 0, 0\n\t"
                "ps_muls0   %[t0],  %[v00], %[p01]\n\t"
                "ps_muls0   %[t1],  %[v01], %[p01]\n\t"
                "ps_madds1  %[t0],  %[v10], %[p01], %[t0]\n\t"
                "ps_madds1  %[t1],  %[v11], %[p01], %[t1]\n\t"
                "ps_madds0  %[t0],  %[v20], %[p23], %[t0]\n\t"
                "ps_madds0  %[t1],  %[v21], %[p23], %[t1]\n\t"
                "ps_merge11 %[w],   %[z],   %[p23]\n\t"
                "ps_add     %[t0],  %[z],   %[t0]\n\t"
                "ps_add     %[t1],  %[w],   %[t1]\n\t"
                "psq_st     %[t0],   0(%[r]), 0, 0\n\t"
                "psq_st     %[t1],   8(%[r]), 0, 0\n\t"
                // Row 1
                "psq_l      %[p01], 16(%[p]), 0, 0\n\t"
                "psq_l      %[p23], 24(%[p]), 0, 0\n\t"
                "ps_muls0   %[t0],  %[v00], %[p01]\n\t"
                "ps_muls0   %[t1],  %[v01], %[p01]\n\t"
                "ps_madds1  %[t0],  %[v10], %[p01], %[t0]\n\t"
                "ps_madds1  %[t1],  %[v11], %[p01], %[t1]\n\t"
                "ps_madds0  %[t0],  %[v20], %[p23], %[t0]\n\t"
                "ps_madds0  %[t1],  %[v21], %[p23], %[t1]\n\t"
                "ps_merge11 %[w],   %[z],   %[p23]\n\t"
                "ps_add     %[t0],  %[z],   %[t0]\n\t"
                "ps_add     %[t1],  %[w],   %[t1]\n\t"
                "psq_st     %[t0],  16(%[r]), 0, 0\n\t"
                "psq_st     %[t1],  24(%[r]), 0, 0\n\t"
                // Row 2
                "psq_l      %[p01], 32(%[p]), 0, 0\n\t"
                "psq_l      %[p23], 40(%[p]), 0, 0\n\t"
                "ps_muls0   %[t0],  %[v00], %[p01]\n\t"
                "ps_muls0   %[t1],  %[v01], %[p01]\n\t"
                "ps_madds1  %[t0],  %[v10], %[p01], %[t0]\n\t"
                "ps_madds1  %[t1],  %[v11], %[p01], %[t1]\n\t"
                "ps_madds0  %[t0],  %[v20], %[p23], %[t0]\n\t"
                "ps_madds0  %[t1],  %[v21], %[p23], %[t1]\n\t"
                "ps_merge11 %[w],   %[z],   %[p23]\n\t"
                "ps_add     %[t0],  %[z],   %[t0]\n\t"
                "ps_add     %[t1],  %[w],   %[t1]\n\t"
                "psq_st     %[t0],  32(%[r]), 0, 0\n\t"
                "psq_st     %[t1],  40(%[r]), 0, 0\n\t"
                // Row 3
                "psq_l      %[p01], 48(%[p]), 0, 0\n\t"
                "psq_l      %[p23], 56(%[p]), 0, 0\n\t"
                "ps_muls0   %[t0],  %[v00], %[p01]\n\t"
                "ps_muls0   %[t1],  %[v01], %[p01]\n\t"
                "ps_madds1  %[t0],  %[v10], %[p01], %[t0]\n\t"
                "ps_madds1  %[t1],  %[v11], %[p01], %[t1]\n\t"
                "ps_madds0  %[t0],  %[v20], %[p23], %[t0]\n\t"
                "ps_madds0  %[t1],  %[v21], %[p23], %[t1]\n\t"
                "ps_merge11 %[w],   %[z],   %[p23]\n\t"
                "ps_add     %[t0],  %[z],   %[t0]\n\t"
                "ps_add     %[t1],  %[w],   %[t1]\n\t"
                "psq_st     %[t0],  48(%[r]), 0, 0\n\t"
                "psq_st     %[t1],  56(%[r]), 0, 0\n\t"
                : [v00] "=&f"(v00), [v01] "=&f"(v01), [v10] "=&f"(v10), [v11] "=&f"(v11),
                  [v20] "=&f"(v20), [v21] "=&f"(v21), [z] "=&f"(z),
                  [p01] "=&f"(p01), [p23] "=&f"(p23), [t0] "=&f"(t0), [t1] "=&f"(t1),
                  [w] "=&f"(w), "=m"(rm)
                : [v] "b"(vm), [p] "b"(pm), [r] "b"(rm), [kc] "b"(&k_ao_c),
                  "m"(vm), "m"(pm), "m"(k_ao_c)
            );
        }
        // Pass 2: exact texture-bias matrix multiply on lo (k=0,1) & hi (k=2,3) halves
        {
            double hn, z, r0, r1, r2, r3, o0, o1, o2, vz;
            __asm__ volatile(
                "psq_l     %[hn], 0(%[kc]), 0, 0\n\t"
                "psq_l     %[z],  8(%[kc]), 0, 0\n\t"
                // Low half (k = 0, 1)
                "psq_l     %[r0],  0(%[r]), 0, 0\n\t"
                "psq_l     %[r1], 16(%[r]), 0, 0\n\t"
                "psq_l     %[r2], 32(%[r]), 0, 0\n\t"
                "psq_l     %[r3], 48(%[r]), 0, 0\n\t"
                "ps_muls0  %[o0], %[r0], %[hn]\n\t"
                "ps_madds0 %[o0], %[r1], %[z],  %[o0]\n\t"
                "ps_muls0  %[vz], %[r0], %[z]\n\t"
                "ps_madds1 %[o1], %[r1], %[hn], %[vz]\n\t"
                "ps_madds0 %[vz], %[r1], %[z],  %[vz]\n\t"
                "ps_madds0 %[o0], %[r2], %[z],  %[o0]\n\t"
                "ps_madds0 %[o1], %[r2], %[z],  %[o1]\n\t"
                "ps_madds0 %[o2], %[r2], %[hn], %[vz]\n\t"
                "ps_madds0 %[vz], %[r2], %[z],  %[vz]\n\t"
                "ps_madds0 %[o0], %[r3], %[hn], %[o0]\n\t"
                "ps_madds0 %[o1], %[r3], %[hn], %[o1]\n\t"
                "ps_madds0 %[o2], %[r3], %[hn], %[o2]\n\t"
                "ps_add    %[vz], %[r3], %[vz]\n\t"
                "psq_st    %[o0],  0(%[o]), 0, 0\n\t"
                "psq_st    %[o1], 16(%[o]), 0, 0\n\t"
                "psq_st    %[o2], 32(%[o]), 0, 0\n\t"
                "psq_st    %[vz], 48(%[o]), 0, 0\n\t"
                // High half (k = 2, 3)
                "psq_l     %[r0],  8(%[r]), 0, 0\n\t"
                "psq_l     %[r1], 24(%[r]), 0, 0\n\t"
                "psq_l     %[r2], 40(%[r]), 0, 0\n\t"
                "psq_l     %[r3], 56(%[r]), 0, 0\n\t"
                "ps_muls0  %[o0], %[r0], %[hn]\n\t"
                "ps_madds0 %[o0], %[r1], %[z],  %[o0]\n\t"
                "ps_muls0  %[vz], %[r0], %[z]\n\t"
                "ps_madds1 %[o1], %[r1], %[hn], %[vz]\n\t"
                "ps_madds0 %[vz], %[r1], %[z],  %[vz]\n\t"
                "ps_madds0 %[o0], %[r2], %[z],  %[o0]\n\t"
                "ps_madds0 %[o1], %[r2], %[z],  %[o1]\n\t"
                "ps_madds0 %[o2], %[r2], %[hn], %[vz]\n\t"
                "ps_madds0 %[vz], %[r2], %[z],  %[vz]\n\t"
                "ps_madds0 %[o0], %[r3], %[hn], %[o0]\n\t"
                "ps_madds0 %[o1], %[r3], %[hn], %[o1]\n\t"
                "ps_madds0 %[o2], %[r3], %[hn], %[o2]\n\t"
                "ps_add    %[vz], %[r3], %[vz]\n\t"
                "psq_st    %[o0],  8(%[o]), 0, 0\n\t"
                "psq_st    %[o1], 24(%[o]), 0, 0\n\t"
                "psq_st    %[o2], 40(%[o]), 0, 0\n\t"
                "psq_st    %[vz], 56(%[o]), 0, 0\n\t"
                : [hn] "=&f"(hn), [z] "=&f"(z),
                  [r0] "=&f"(r0), [r1] "=&f"(r1), [r2] "=&f"(r2), [r3] "=&f"(r3),
                  [o0] "=&f"(o0), [o1] "=&f"(o1), [o2] "=&f"(o2), [vz] "=&f"(vz),
                  "=m"(om)
                : [kc] "b"(&k_ao_c), [r] "b"(rm), [o] "b"(om), "m"(k_ao_c), "m"(rm)
            );
        }
        t28_ps_stage_out4(m, x21 + 0x420u, &om[0]);
        t28_ps_stage_out4(m, x21 + 0x430u, &om[1]);
        t28_ps_stage_out4(m, x21 + 0x440u, &om[2]);
        t28_ps_stage_out4(m, x21 + 0x450u, &om[3]);
    }
#else
    {
        float p0[4], p1[4], p2[4], p3[4];
        float v0[4], v1[4], v2[4];
        for (uint32_t k = 0u; k < 4u; k++) {
            p0[k] = m_ldf32(m, pmtx + 0x00u + (k << 2));
            p1[k] = m_ldf32(m, pmtx + 0x10u + (k << 2));
            p2[k] = m_ldf32(m, pmtx + 0x20u + (k << 2));
            p3[k] = m_ldf32(m, pmtx + 0x30u + (k << 2));
            v0[k] = m_ldf32(m, x26_dst + 0x6db0u + (k << 2));
            v1[k] = m_ldf32(m, x26_dst + 0x6dc0u + (k << 2));
            v2[k] = m_ldf32(m, x26_dst + 0x6dd0u + (k << 2));
        }

        const float pos_half = 0.5f;
        const float neg_half = -0.5f;
        const float zero_f   = 0.0f;

        for (uint32_t k = 0u; k < 4u; k++) {
            float t0 = fmaf(v2[k], p0[2], fmaf(v1[k], p0[1], v0[k] * p0[0]));
            float r0 = ((k == 3u) ? p0[3] : zero_f) + t0;

            float t1 = fmaf(v2[k], p1[2], fmaf(v1[k], p1[1], v0[k] * p1[0]));
            float r1 = ((k == 3u) ? p1[3] : zero_f) + t1;

            float t2 = fmaf(v2[k], p2[2], fmaf(v1[k], p2[1], v0[k] * p2[0]));
            float r2 = ((k == 3u) ? p2[3] : zero_f) + t2;

            float t3 = fmaf(v2[k], p3[2], fmaf(v1[k], p3[1], v0[k] * p3[0]));
            float r3 = ((k == 3u) ? p3[3] : zero_f) + t3;

            // Exact ARM64 fmul + fmla sequence (preserves -0.0f and NaN/Inf bit-exact!)
            float o0 = r0 * pos_half;
            o0 = fmaf(zero_f, r1, o0);

            float vz = r0 * zero_f;
            float o1 = vz;
            vz = fmaf(zero_f, r1, vz);
            o1 = fmaf(neg_half, r1, o1);

            o0 = fmaf(zero_f, r2, o0);
            o1 = fmaf(zero_f, r2, o1);

            float o2 = vz;
            vz = fmaf(zero_f, r2, vz);
            o2 = fmaf(pos_half, r2, o2);

            o0 = fmaf(pos_half, r3, o0);
            o1 = fmaf(pos_half, r3, o1);
            o2 = fmaf(pos_half, r3, o2);
            float o3 = r3 + vz;

            m_stf32(m, x21 + 0x450u + (k << 2), o3);
            m_stf32(m, x21 + 0x420u + (k << 2), o0);
            m_stf32(m, x21 + 0x430u + (k << 2), o1);
            m_stf32(m, x21 + 0x440u + (k << 2), o2);
        }
    }
#endif

    // 0x01795ae0([[0x042d0780]], 0) -> optional AO shader uniform block update
    uint32_t x24_slot = m_ldp32(m, 0x042d0780u);
    uint64_t ao_res;
#ifndef GAME_HOT_HLE_STANDALONE
    {
        uint32_t mgr = m_ldp32(m, x24_slot);
        uint32_t p50 = m_ldp32(m, mgr + 0x50u);
        ao_res = (p50 != 0u) ? m_ld64(m, p50 + 0x38u + 0x50u) : 0ull;
    }
#else
    c->x[0] = m_ld64(m, x24_slot);
    c->x[1] = 0ull;
    t28_call(c, 0x01795ae0ull, 0x0179f9c4ull);
    ao_res = c->x[0];
#endif

    if (ao_res != 0ull) {
        uint32_t r32 = (uint32_t)ao_res;
        memcpy(m + r32 + 0x290u, m + x21 + 0x420u, 0x40u);

        uint32_t p70 = m_ldp32(m, m_ldp32(m, x24_slot) + 0x70u);
        m_st32(m, r32 + 0x2d0u, m_ld32(m, p70 + 0x1f8u));

        {
            uint32_t obj = x23 + 0x2f0u;
            uint64_t fn  = m_ld64(m, m_ldp32(m, obj) + 0xf0u);
            c->x[0] = (uint64_t)obj;
            t28_call(c, fn, 0x0179fa0cull);
            m_st32(m, r32 + 0x2d4u, m_ld32(m, (uint32_t)c->x[0]));
        }
        uint32_t w21_v;
        {
            uint32_t obj = x23 + 0x380u;
            uint64_t fn  = m_ld64(m, m_ldp32(m, obj) + 0xf0u);
            c->x[0] = (uint64_t)obj;
            t28_call(c, fn, 0x0179fa24ull);
            w21_v = m_ld32(m, (uint32_t)c->x[0]);
        }
        uint32_t w8_v;
        {
            uint32_t obj = x23 + 0x3b0u;
            uint64_t fn  = m_ld64(m, m_ldp32(m, obj) + 0xf0u);
            c->x[0] = (uint64_t)obj;
            t28_call(c, fn, 0x0179fa38ull);
            w8_v = m_ld32(m, (uint32_t)c->x[0]);
        }
        m_st32(m, r32 + 0x2d8u, w21_v);
        m_st32(m, r32 + 0x2dcu, w8_v);
        m_st64(m, r32 + 0x2e0u, 0ull);
    }

    // 0x02ade860(x19, 0x1b, x20, sp, x20)
    c->x[0] = (uint64_t)x19;
    c->x[1] = 0x1bull;
    c->x[2] = (uint64_t)x20;
    c->x[3] = (uint64_t)sp32;
    c->x[4] = (uint64_t)x20;
    t28_call_hle(c, hle_game_02ade860, 0x02ade860ull, 0x0179fa60ull);

#ifdef GAME_HOT_HLE_STANDALONE
    // Both 0x029a6c50 (~OrthoProjection) and 0x029a4dd0 (~LookAtCamera) are 1-insn `ret` no-ops
    c->x[0] = (uint64_t)sp32;
    t28_call(c, 0x029a6c50ull, 0x0179fa68ull);
    c->x[0] = (uint64_t)x25;
    t28_call(c, 0x029a4dd0ull, 0x0179fa70ull);
#endif

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// Registration table
// ============================================================================
const GameHotHleEntry g_game_hot_hle_t28_world_hot_table[] = {
    { 0x01fe5dc0u, hle_game_01fe5dc0, "game_01fe5dc0_Scene_calc" },
    { 0x02ae7b00u, hle_game_02ae7b00, "game_02ae7b00_gsysModel_setFlag258" },
    { 0x010317d0u, hle_game_010317d0, "game_010317d0_ClothComp_getParam10" },
    { 0x01044c70u, hle_game_01044c70, "game_01044c70_ModelComp_vfn1b8" },
    { 0x01f41b80u, hle_game_01f41b80, "game_01f41b80_LockGuard_unlockPair" },
    { 0x01047660u, hle_game_01047660, "game_01047660_Frustum_isSphereInside" },
    { 0x0149a930u, hle_game_0149a930, "game_0149a930_FieldObj_updateTimerDrift" },
    { 0x011889b0u, hle_game_011889b0, "game_011889b0_FieldGrid_queryRegion" },
    { 0x01175600u, hle_game_01175600, "game_01175600_FieldCol_queryEdgeWall2" },
    { 0x01172c60u, hle_game_01172c60, "game_01172c60_FieldCol_getGroundHeight" },
    { 0x01760550u, hle_game_01760550, "game_01760550_WorldField_bindAndDraw" },
    { 0x01748120u, hle_game_01748120, "game_01748120_WorldField_stageUBO" },
    { 0x02a2ac80u, hle_game_02a2ac80, "game_02a2ac80_Renderer_calc" },
    { 0x02a2b0c0u, hle_game_02a2b0c0, "game_02a2b0c0_Renderer_draw" },
    { 0x02ad0c80u, hle_game_02ad0c80, "game_02ad0c80_ModelScene_pushStage0" },
    { 0x02ad0cd0u, hle_game_02ad0cd0, "game_02ad0cd0_ModelScene_pushStage1" },
    { 0x02ad0d50u, hle_game_02ad0d50, "game_02ad0d50_ModelScene_pushStage2" },
    { 0x02ad0db0u, hle_game_02ad0db0, "game_02ad0db0_ModelScene_pushStage3" },
    { 0x02ad0e10u, hle_game_02ad0e10, "game_02ad0e10_ModelScene_pushStage4" },
    { 0x02ad0e70u, hle_game_02ad0e70, "game_02ad0e70_ModelScene_pushStage5" },
    { 0x02ad0ed0u, hle_game_02ad0ed0, "game_02ad0ed0_ModelScene_pushStage6" },
    { 0x02aef8a0u, hle_game_02aef8a0, "game_02aef8a0_ModelScene_inner0" },
    { 0x02aef8d0u, hle_game_02aef8d0, "game_02aef8d0_ModelScene_inner1" },
    { 0x02aef8e0u, hle_game_02aef8e0, "game_02aef8e0_ModelScene_inner2" },
    { 0x02aef950u, hle_game_02aef950, "game_02aef950_ModelScene_inner3" },
    { 0x02aef960u, hle_game_02aef960, "game_02aef960_ModelScene_pushJobs" },
    { 0x02aefd90u, hle_game_02aefd90, "game_02aefd90_ModelScene_inner4" },
    { 0x02af11d0u, hle_game_02af11d0, "game_02af11d0_ModelScene_inner5" },
    { 0x02af1350u, hle_game_02af1350, "game_02af1350_ModelScene_inner6" },
    { 0x010b2540u, hle_game_010b2540, "game_010b2540_MainScene_noop0" },
    { 0x010cf220u, hle_game_010cf220, "game_010cf220_MainScene_noop1" },
    { 0x017f6710u, hle_game_017f6710, "game_017f6710_MainScene_thunk0" },
    { 0x0148c520u, hle_game_0148c520, "game_0148c520_MainScene_thunk1" },
    { 0x01851d00u, hle_game_01851d00, "game_01851d00_MainScene_thunk2" },
    { 0x015652f0u, hle_game_015652f0, "game_015652f0_MainScene_thunk3" },
    { 0x01ff1bf0u, hle_game_01ff1bf0, "game_01ff1bf0_MainScene_thunk4" },
    { 0x02665d20u, hle_game_02665d20, "game_02665d20_MainScene_optCall" },
    { 0x01f1dae0u, hle_game_01f1dae0, "game_01f1dae0_MainScene_setFlag400" },
    { 0x01f1db10u, hle_game_01f1db10, "game_01f1db10_MainScene_clrFlag400" },
    { 0x021014c0u, hle_game_021014c0, "game_021014c0_MainScene_pairCall" },
    { 0x0156feb0u, hle_game_0156feb0, "game_0156feb0_MainScene_loopCall" },
    { 0x01b12d30u, hle_game_01b12d30, "game_01b12d30_MainScene_tripleCall" },
    { 0x01e66b40u, hle_game_01e66b40, "game_01e66b40_PlayerIdIter_begin" },
    { 0x01e66b60u, hle_game_01e66b60, "game_01e66b60_PlayerIdIter_end" },
    { 0x01e66950u, hle_game_01e66950, "game_01e66950_PlayerIdIter_ne" },
    { 0x01e8b500u, hle_game_01e8b500, "game_01e8b500_MainScene_calc7" },
    { 0x0163e9a0u, hle_game_0163e9a0, "game_0163e9a0_FieldGrid_flip6" },
    { 0x016415f0u, hle_game_016415f0, "game_016415f0_MainScene_calc10" },
    { 0x014616d0u, hle_game_014616d0, "game_014616d0_EventFlowMgr_calc" },
    { 0x01fe8230u, hle_game_01fe8230, "game_01fe8230_Scene_isMainActive" },
    { 0x01ca3460u, hle_game_01ca3460, "game_01ca3460_MainScene_calc16" },
    { 0x011570e0u, hle_game_011570e0, "game_011570e0_MainScene_calc11_tail" },
    { 0x011978b0u, hle_game_011978b0, "game_011978b0_MainScene_calc11_v40" },
    { 0x01fed850u, hle_game_01fed850, "game_01fed850_MainScene_calc14_v98" },
    { 0x01462f80u, hle_game_01462f80, "game_01462f80_EventFlow_tickSM" },
    { 0x01463130u, hle_game_01463130, "game_01463130_EventFlow_tick1" },
    { 0x014638a0u, hle_game_014638a0, "game_014638a0_EventFlow_tick2" },
    { 0x01463450u, hle_game_01463450, "game_01463450_EventFlow_tick3" },
    { 0x01463740u, hle_game_01463740, "game_01463740_EventFlow_tick4" },
    { 0x01201170u, hle_game_01201170, "game_01201170_MainScene_v98_weather" },
    { 0x01d18dd0u, hle_game_01d18dd0, "game_01d18dd0_MainScene_v98_tail" },
    { 0x01d1fcf0u, hle_game_01d1fcf0, "game_01d1fcf0_MainScene_calc16_inst" },
    { 0x01ca3760u, hle_game_01ca3760, "game_01ca3760_MainScene_calc16_flag" },
    { 0x01ca3820u, hle_game_01ca3820, "game_01ca3820_MainScene_calc16_convo" },
    { 0x01d29710u, hle_game_01d29710, "game_01d29710_MainScene_calc16_ny" },
    { 0x02c703a0u, hle_game_02c703a0, "game_02c703a0_TaskMgr_thunkA" },
    { 0x02c703b0u, hle_game_02c703b0, "game_02c703b0_TaskMgr_thunkB" },
    { 0x02c703c0u, hle_game_02c703c0, "game_02c703c0_TaskMgr_thunkC" },
    { 0x02c703d0u, hle_game_02c703d0, "game_02c703d0_TaskMgr_thunkD" },
    { 0x02c703e0u, hle_game_02c703e0, "game_02c703e0_TaskMgr_thunkE" },
    { 0x02c703f0u, hle_game_02c703f0, "game_02c703f0_TaskMgr_thunkF" },
    { 0x02977c50u, hle_game_02977c50, "game_02977c50_Framework_procCalc" },
    { 0x02977d00u, hle_game_02977d00, "game_02977d00_Framework_procDrawEnd" },
    { 0x02977e30u, hle_game_02977e30, "game_02977e30_Framework_procPresent" },
    { 0x02978330u, hle_game_02978330, "game_02978330_Framework_procFrameTime" },
    { 0x02979420u, hle_game_02979420, "game_02979420_TaskMgr_dispatchCalc" },
    { 0x0297cc70u, hle_game_0297cc70, "game_0297cc70_TaskMgr_calc" },
    { 0x0179f720u, hle_game_0179f720, "game_0179f720_WorldAoMap_calcViewMtx" },
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_N)
    // Wave N Eng 4 (7 PCs)
    { 0x02a28b60u, hle_game_02a28b60, "game_02a28b60_RenderDisplay_sortDLs" },
    { 0x02a26070u, hle_game_02a26070, "game_02a26070_Renderer_drawDisplayV40" },
    { 0x02a28a80u, hle_game_02a28a80, "game_02a28a80_RenderDisplay_pushCalcJobs" },
    { 0x02a28b70u, hle_game_02a28b70, "game_02a28b70_RenderDisplay_pushGpuJobs" },
    { 0x010b5f40u, hle_game_010b5f40, "game_010b5f40_BitId_ctor" },
    { 0x01d18ec0u, hle_game_01d18ec0, "game_01d18ec0_MainScene_v98_slotTick" },
    { 0x010b6250u, hle_game_010b6250, "game_010b6250_BitId_dtor" },
    // Wave Q8 Rank 5.2 (2 PCs)
    { 0x01876e70u, hle_game_01876e70, "game_01876e70_MainScene_step19_timers" },
    { 0x010b5f20u, hle_game_010b5f20, "game_010b5f20_MainScene_step10_copyU16" },
#endif
};

const uint32_t g_game_hot_hle_t28_world_hot_count =
    (uint32_t)(sizeof(g_game_hot_hle_t28_world_hot_table) /
               sizeof(g_game_hot_hle_t28_world_hot_table[0]));

const GameHotHleEntry *game_hot_hle_t28_world_hot_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = g_game_hot_hle_t28_world_hot_count;
    }
    return g_game_hot_hle_t28_world_hot_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t28_world_hot_register(void) {
#define T28_CACHE_NVN(name) \
    s_t28_fn_##name   = nvn_lookup_proc(#name); \
    s_t28_va_##name   = (s_t28_fn_##name != NULL) ? (uint32_t)hle_register(#name, s_t28_fn_##name) : 0u; \
    s_t28_slot_##name = 0u;
    T28_NVN_PROCS(T28_CACHE_NVN)
#undef T28_CACHE_NVN

    for (uint32_t i = 0u; i < g_game_hot_hle_t28_world_hot_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t28_world_hot_table[i].guest_pc,
                     g_game_hot_hle_t28_world_hot_table[i].fn,
                     g_game_hot_hle_t28_world_hot_table[i].name);
    }
}
#endif
