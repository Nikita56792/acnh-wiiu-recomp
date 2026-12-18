// Native C HLE implementations of Tier-51 (Wave M Eng 5) ACNH v1.0.0 — 19 PCs:
//
//   Group 1 — Step #9b Dirty Tile Ring (NAMC-2, 3 PCs):
//     0x01545c00 (69i):  FieldDirtyTileMgr::calc (inlines 0x0166d950/0156c840/01568050/0156c880/015681d0;
//                        direct intra-TU 0x01545de0 & 0x0266a130, weak direct 0x0266a2c0)
//     0x01545de0 (176i): FieldDirtyTileMgr::updateTile (inlines 0x0156b100/0156a2e0/0154d020/0154c8d0;
//                        direct weak 0x01568360, exact sinf/cosf 3x4 transform)
//     0x0266a130 (20i):  BitSet::resetBit (pure leaf with guard count inc/dec)
//
//   Group 2 — nonAmc Hot Leaves (NAMC-2/3, 7 PCs):
//     0x02f5fb80 (2i):   PhiveCloth COLD thunk (`mov x2, x3; b 0x02f5ec70`, direct weak hle_game_02f5ec70)
//     0x02669bd0 (40i):  LockGuard::unlock (direct weak GetTlsValue & 0x029a35d0 readUnlock, dmb ish)
//     0x01568130 (24i):  GridCoord10::div2Floor (COLD pure FP floor-div leaf)
//     0x0109be90 (6i):   WeatherBB Step #3b entry wrapper -> intra-TU 0x0109beb0
//     0x0109beb0 (96i):  WeatherBB Step #3b sync body (direct weak 0x02665500)
//     0x01528e60 (132i): Field dirty-ring Step #9c (zero-frame fast exit, inlined 0x01545bf0 -> 0x01545c00)
//     0x02c43970 (256i): aal::Emitter::calc (inlines 0x0298b6b0/0298b5e0 popcount, NEON 4x4->3x4 transpose,
//                        direct weak 0x02c56a80)
//
//   Group 3 — other Hot Dispatchers & Leaves (OTH-1/4/5, 9 PCs):
//     0x01794e00 (20i):  WorldMgr::v60 32-slot loop (static 1-insn ret whitelist skip; ZERO reads < GUEST_LO!)
//     0x01b2b070 (15i):  Dialog/Actor reset helper tail-called by 0x01b12d20 -> 0x01b26270
//     0x02953910 (32i):  g3d::ResAnimCurve::EvalLoop (direct weak 0x0294fa50)
//     0x02950c30 (59i):  g3d::CalcTexSrtMatrix (pure FP Hermite sin/cos table leaf, exact fnmul)
//     0x02c55260 (22i):  aal::ActiveList::calc (ptr array virtual vt+0x00 dispatch loop)
//     0x02c86440 (37i):  Linked-list triple-walker virtual vt+0xa0 loop + tail vt+0xa8
//     0x02962bf0 (207i): g3d::Skeleton::CalcBillboardMtx (exact NEON 3x4 inverse with frecpe/frecps & fmaf)
//     0x02a6b420 (357i): agl::pfx::Bloom::drawBlur (out-of-line ldx32/stx32 atomics, direct weak 0x029a6380/01667160/029a9960)
//     0x0171e180 (431i): FieldShadowWaterPass::draw (out-of-line ldx32/stx32 atomics, direct weak 0x02a08280/01667160/016636f0/029a9960/029a6380/029daa30/029d9dc0)
//
//   Excluded (intentionally omitted):
//     - 0x01b12d20: Already registered in game_hot_hle_t39_field_jq_hot.c (implemented 0x01b2b070 instead).
//     - 0x02c951a0: Unbounded 415-insn SceneMgr transition state machine with 45+ cold callees.
//
// Hardware & contract invariants:
//   - Real retail Wii U (PPC32 big-endian Espresso) primary target.
//   - #pragma STDC FP_CONTRACT OFF (ZERO unintended FMA; explicit fmaf() ONLY for ARM64 fmla/fmls).
//   - All guest memory accesses use endian-safe le_ld*/le_st* helpers via c->mem.
//   - ZERO lwarx/stwcx. in this TU (all guest atomics delegate to out-of-line ldx32/stx32 in cpu_atomics.c).
//   - ZERO 64-bit atomics, ZERO __thread / TLS variables, ZERO guest reads < GUEST_LO (0x03200000).
//   - ZERO undefined weak relocations (every cross-TU weak import carries a fallback body).
//   - All callee-saved guest registers (x[19]..x[29], x[30], d[8]..d[15], sp) strictly preserved.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "acnh_perf_hooks.h"
#include "kernel.h"
#include "rt.h"
#ifdef __WIIU__
#include <coreinit/thread.h>
#endif
#if defined(__APPLE__)
#undef ACNH_HOT
#define ACNH_HOT
#endif
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Forward declarations for all 19 exported T51 HLE functions & registration
// ============================================================================
// Group 1 — Step #9b Dirty Tile Ring (3 PCs)
void hle_game_01545c00(Cpu *c);
void hle_game_01545de0(Cpu *c);
void hle_game_0266a130(Cpu *c);
// Group 2 — nonAmc Hot Leaves (7 PCs)
void hle_game_02f5fb80(Cpu *c);
void hle_game_02669bd0(Cpu *c);
void hle_game_01568130(Cpu *c);
void hle_game_0109be90(Cpu *c);
void hle_game_0109beb0(Cpu *c);
void hle_game_01528e60(Cpu *c);
void hle_game_02c43970(Cpu *c);
// Group 3 — other Hot Dispatchers & Leaves (9 PCs)
void hle_game_01794e00(Cpu *c);
void hle_game_01b2b070(Cpu *c);
void hle_game_02953910(Cpu *c);
void hle_game_02950c30(Cpu *c);
void hle_game_02c55260(Cpu *c);
void hle_game_02c86440(Cpu *c);
void hle_game_02962bf0(Cpu *c);
void hle_game_02a6b420(Cpu *c);
void hle_game_0171e180(Cpu *c);
// Group 4 — Wave N PostCalc / AAL / SceneMgr::draw / procReset_ (9 PCs)
void hle_game_01096ba0(Cpu *c);
void hle_game_01096da0(Cpu *c);
void hle_game_02c4f800(Cpu *c);
void hle_game_02c56fd0(Cpu *c);
void hle_game_02c55fb0(Cpu *c);
void hle_game_02c4b070(Cpu *c);
void hle_game_02c940b0(Cpu *c);
void hle_game_02c77740(Cpu *c);
void hle_game_02977f20(Cpu *c);
// Group 5 — Wave O Cut C3: Dead SEAD_ASSERT_MSG -> VSNPrintf HLE Pack (10 PCs)
void hle_game_02f20c80(Cpu *c);
void hle_game_02f20da0(Cpu *c);
void hle_game_02f27e80(Cpu *c);
void hle_game_02f28e80(Cpu *c);
void hle_game_02f28f70(Cpu *c);
void hle_game_02f296c0(Cpu *c);
void hle_game_02662620(Cpu *c);
void hle_game_02662800(Cpu *c);
void hle_game_02661d10(Cpu *c);
void hle_game_02ab4570(Cpu *c);
// Group 6 — Wave O Cut C5: XLink/SLink PostCalc + FieldSound 15 Hz Gate (5 PCs)
void hle_game_0265dd50(Cpu *c);
void hle_game_0265b0e0(Cpu *c);
void hle_game_025cb3e0(Cpu *c);
void hle_game_025ca690(Cpu *c);
void hle_game_017129d0(Cpu *c);
// Group 7 — Wave O Cut C7: AppSys::FrameStart + Hot Leaves (5 PCs)
void hle_game_01096700(Cpu *c);
void hle_game_01793c10(Cpu *c);
void hle_game_02957250(Cpu *c);
void hle_game_025c5580(Cpu *c);
void hle_game_025e77c0(Cpu *c);
// Group 8 — Wave Q8 Eng 6: CameraHistory mat34 inverse & 0xa88 memcpy (3 PCs)
void hle_game_011b0270(Cpu *c);
void hle_game_011b2fc0(Cpu *c);
void hle_game_011b32c0(Cpu *c);
// Group 9 — Wave Q9 Eng 6: SoundMgr::preCalc, ui::ScreenBase::calcSelf, SceneMgr::calc (3 PCs)
void hle_game_02055e60(Cpu *c);
void hle_game_02154530(Cpu *c);
void hle_game_02c951a0(Cpu *c);
// Group 10 — Wave Q10-5: UI ModelSlot StateMachine fast-path (2 PCs)
void hle_game_02593240(Cpu *c);
void hle_game_0257e030(Cpu *c);

#ifndef GAME_HOT_HLE_STANDALONE
// Strong export called by Stage 0 (hle_game_02b4e5c0); legacy AcnhMsC2 join (non-blocking for AcnhAudBgC2)
void t51_join_c2_aal_if_pending(void);
// Strong export for joining dedicated prio-16 Core-2 AcnhAudBgC2 thread
void t51_join_audbg_c2_if_pending(void);
// Strong export called by Framework::procDrawEnd_ (t28_world_hot.c) right after [gf+0x241] = 1
void t51_signal_proc_reset_ready(void);
void game_hot_hle_t51_audbg_signal_stop(void);
void game_hot_hle_t51_audbg_shutdown_bounded(uint64_t timeout_ns);
#endif

const GameHotHleEntry *game_hot_hle_t51_wave_m_nonamc_other_entries(uint32_t *out_count);
#ifndef GAME_HOT_HLE_STANDALONE
void register_game_hot_hle_t51_wave_m_nonamc_other(void);
void game_hot_hle_t51_register(void);
void hle_t51_register(void);
#endif

// ============================================================================
// Weak fallback definitions for cross-TU HLE direct calls (0 undef weak relocs!)
// ============================================================================
#ifndef GAME_HOT_HLE_STANDALONE
#define T51_WEAK_FALLBACK(sym, pc_u64) \
    __attribute__((weak)) void sym(Cpu *c) { \
        c->pc = (pc_u64); \
        rt_dispatch(c); \
    }

T51_WEAK_FALLBACK(hle_game_01568360, 0x01568360ull)
T51_WEAK_FALLBACK(hle_game_016636f0, 0x016636f0ull)
T51_WEAK_FALLBACK(hle_game_01667160, 0x01667160ull)
T51_WEAK_FALLBACK(hle_game_01ee9640, 0x01ee9640ull)
T51_WEAK_FALLBACK(hle_game_01fe8230, 0x01fe8230ull)
T51_WEAK_FALLBACK(hle_game_01fe8ab0, 0x01fe8ab0ull)
T51_WEAK_FALLBACK(hle_game_02665500, 0x02665500ull)
T51_WEAK_FALLBACK(hle_game_0266a2c0, 0x0266a2c0ull)
T51_WEAK_FALLBACK(hle_game_0294fa50, 0x0294fa50ull)
T51_WEAK_FALLBACK(hle_game_02967c60, 0x02967c60ull)
T51_WEAK_FALLBACK(hle_game_029a25a0, 0x029a25a0ull)
T51_WEAK_FALLBACK(hle_game_029a25c0, 0x029a25c0ull)
T51_WEAK_FALLBACK(hle_game_029a35d0, 0x029a35d0ull)
T51_WEAK_FALLBACK(hle_game_029a6380, 0x029a6380ull)
T51_WEAK_FALLBACK(hle_game_029a9960, 0x029a9960ull)
T51_WEAK_FALLBACK(hle_game_029d9dc0, 0x029d9dc0ull)
T51_WEAK_FALLBACK(hle_game_029daa30, 0x029daa30ull)
T51_WEAK_FALLBACK(hle_game_02c4b3e0, 0x02c4b3e0ull)
T51_WEAK_FALLBACK(hle_game_02c56a80, 0x02c56a80ull)
T51_WEAK_FALLBACK(hle_game_02c57340, 0x02c57340ull)
T51_WEAK_FALLBACK(hle_game_02c57390, 0x02c57390ull)
T51_WEAK_FALLBACK(hle_game_02c75760, 0x02c75760ull)
T51_WEAK_FALLBACK(hle_game_02f5ec70, 0x02f5ec70ull)
T51_WEAK_FALLBACK(hle_nn_os_nnos_get_tls_value, 0x0320e5c0ull)
// Wave O Eng 4 direct weak calls (t23_world, t10/t11/t14/t48/etc.; 0 undef weak relocs!)
T51_WEAK_FALLBACK(hle_game_0103fe00, 0x0103fe00ull)
T51_WEAK_FALLBACK(hle_game_010d1e00, 0x010d1e00ull)

// Wave Q13: Direct NVN C bridge weak fallbacks for nvnWindowAcquireTexture (0 undef weak relocs!)
__attribute__((weak)) HostFn nvn_lookup_proc(const char *name) {
    (void)name;
    return NULL;
}
__attribute__((weak)) uint64_t hle_register(const char *name, HostFn fn) {
    (void)name;
    (void)fn;
    return 0ull;
}
static HostFn   s_t51_fn_nvnWindowAcquireTexture   = NULL;
static uint32_t s_t51_va_nvnWindowAcquireTexture   = 0u;
static uint32_t s_t51_slot_nvnWindowAcquireTexture = 0u;
T51_WEAK_FALLBACK(hle_game_01565070, 0x01565070ull)
T51_WEAK_FALLBACK(hle_game_026500d0, 0x026500d0ull)
T51_WEAK_FALLBACK(hle_game_02653ec0, 0x02653ec0ull)
T51_WEAK_FALLBACK(hle_game_02967c40, 0x02967c40ull)
T51_WEAK_FALLBACK(hle_game_029ca240, 0x029ca240ull)
T51_WEAK_FALLBACK(hle_game_02f06900, 0x02f06900ull)
// Wave Q8 Eng 6 direct weak calls (t52 & t53; 0 undef weak relocs!)
T51_WEAK_FALLBACK(hle_game_02c45c40, 0x02c45c40ull)
T51_WEAK_FALLBACK(hle_game_010d1f20, 0x010d1f20ull)
// Wave Q11 Cut #9a direct weak call into t48_wave_l_nonamc.c (0 undef weak relocs!)
T51_WEAK_FALLBACK(hle_game_02c40cb0, 0x02c40cb0ull)
// Wave W.1 Eng W1.5: direct weak call into t56_wave_w.c (0 undef weak relocs!)
T51_WEAK_FALLBACK(hle_game_0166d490, 0x0166d490ull)

// Wave W.1 Eng W1.5: monotonic UI map tile-batch sequence bumped on Core 1 whenever
// FieldDirtyTileMgr::calc (0x01545c00) submits >= 1 tile (single writer -> zero lwarx/stwcx.!).
volatile uint32_t g_t51_ui_map_tile_seq = 0u;

#ifndef __WIIU__
extern void kernel_bind_external_thread(void *kt);
__attribute__((weak)) WiiuCond   *wiiu_cond_create(void) { return NULL; }
__attribute__((weak)) void        wiiu_cond_wait(WiiuCond *cv, WiiuMutex *m) { (void)cv; (void)m; }
__attribute__((weak)) bool        wiiu_cond_timedwait_ns(WiiuCond *cv, WiiuMutex *m, uint64_t ns) {
    (void)cv; (void)m; (void)ns;
    return false;
}
__attribute__((weak)) void        wiiu_cond_signal(WiiuCond *cv) { (void)cv; }
__attribute__((weak)) void        wiiu_cond_broadcast(WiiuCond *cv) { (void)cv; }
__attribute__((weak)) WiiuThread *wiiu_thread_create(const char *n, WiiuThreadFn f, void *a,
                                                     size_t s, int p, int c) {
    (void)n; (void)f; (void)a; (void)s; (void)p; (void)c;
    return NULL;
}
__attribute__((weak)) void        wiiu_thread_yield(void) {}
__attribute__((weak)) uint64_t    hle_try_alloc_guest(uint64_t sz, uint64_t mr) { (void)sz; (void)mr; return 0ull; }
__attribute__((weak)) KThread    *kernel_current_thread(void) { return NULL; }
__attribute__((weak)) uint32_t    kernel_new_handle(KObject *o) { (void)o; return 0u; }
__attribute__((weak)) void        kernel_bind_external_thread(void *kt) { (void)kt; }
__attribute__((weak)) volatile int g_rt_unwind = 0;
__attribute__((weak)) void        rt_unwind_point(void) {}
__attribute__((weak)) bool        wiiu_mutex_trylock(WiiuMutex *m) { (void)m; return false; }
__attribute__((weak)) void        wiiu_thread_join(WiiuThread *t) { (void)t; }
__attribute__((weak)) uint64_t    wiiu_time_ns(void) { return 0ull; }
__attribute__((weak)) void        wiiu_sleep_ns(uint64_t ns) { (void)ns; }
#endif

static inline int t51_rt_unwinding(void) {
    return __builtin_expect(__atomic_load_n(&g_rt_unwind, __ATOMIC_ACQUIRE) != 0, 0);
}

__attribute__((weak)) uint32_t acnh_perf_cpu_gov_level(void) { return 0u; }
__attribute__((weak)) uint32_t acnh_perf_get_frame_count32(void) { return 0u; }
__attribute__((weak)) bool     acnh_perf_is_cam_cut_cooldown(void) { return false; }
__attribute__((weak)) bool     acnh_perf_dense_island_active(void) { return false; }
__attribute__((weak)) bool     acnh_perf_should_trim_bloom_tail(void) { return false; }
__attribute__((weak)) bool     acnh_perf_outdoor_dialogue_ev_active(void) { return false; }
__attribute__((weak)) bool     acnh_perf_indoor_pressure_active(void) { return false; }
__attribute__((weak)) void     acnh_c1_record_wait_ns(uint64_t dt_ns) { (void)dt_ns; }

__attribute__((weak)) bool t12_c2_mainscene_submit(
    void (*fn)(Cpu *c, uint64_t arg0, uint64_t arg1), uint64_t arg0, uint64_t arg1) {
    (void)fn; (void)arg0; (void)arg1;
    return false;
}
// Wave Q5 B1: Offload XLink+AAL to Core 2 even while audren is active!
// Strong t12_c2_mainscene_submit_bg in t12_sys.c overrides this weak stub on Wii U;
// returns false cleanly in standalone host tests!
__attribute__((weak)) bool t12_c2_mainscene_submit_bg(
    void (*fn)(Cpu *c, uint64_t arg0, uint64_t arg1), uint64_t arg0, uint64_t arg1) {
    (void)fn; (void)arg0; (void)arg1;
    return false;
}
__attribute__((weak)) void t12_c2_mainscene_join(void) {}
__attribute__((weak)) bool t12_c0_mainscene_submit_bg(
    void (*fn)(Cpu *c, uint64_t arg0, uint64_t arg1), uint64_t arg0, uint64_t arg1) {
    (void)fn; (void)arg0; (void)arg1;
    return false;
}
__attribute__((weak)) void t12_c0_mainscene_join(void) {}
__attribute__((weak)) void game_hot_hle_t14_sync_deferred_sound(Cpu *c) { (void)c; }
__attribute__((weak)) void game_hot_hle_t14_sync_deferred_doubutsugo(Cpu *c) { (void)c; }

static inline bool t51_in_event_cutscene(const uint8_t *m) {
    uint32_t slot = le_ld32(m + 0x042d3d98u);
    if (slot < (uint32_t)GUEST_LO || slot >= (uint32_t)GUEST_HI) return false;
    uint32_t efm = le_ld32(m + slot);
    if (efm < (uint32_t)GUEST_LO || efm + 0x1da8u > (uint32_t)GUEST_HI) return false;
    return le_ld64_off(m, efm + 0x1da0u) != 0ull;
}
#endif

// ============================================================================
// Endian-safe guest memory & dispatch helpers
// ============================================================================
ACNH_ALWAYS_INLINE uint8_t  m_ld8(const uint8_t *m, uint32_t a)  { return m[a]; }
ACNH_ALWAYS_INLINE uint16_t m_ld16(const uint8_t *m, uint32_t a) { return le_ld16(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ld32(const uint8_t *m, uint32_t a) { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE uint64_t m_ld64(const uint8_t *m, uint32_t a) { return le_ld64_off(m, a); }
ACNH_ALWAYS_INLINE uint32_t m_ldp32(const uint8_t *m, uint32_t a) { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE float    m_ldf32(const uint8_t *m, uint32_t a) { return le_ldf32(m + a); }

ACNH_ALWAYS_INLINE void m_st8(uint8_t *m, uint32_t a, uint8_t v)   { m[a] = v; }
ACNH_ALWAYS_INLINE void m_st16(uint8_t *m, uint32_t a, uint16_t v) { le_st16(m + a, v); }
ACNH_ALWAYS_INLINE void m_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32(m + a, v); }
ACNH_ALWAYS_INLINE void m_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64(m + a, v); }
ACNH_ALWAYS_INLINE void m_stf32(uint8_t *m, uint32_t a, float v)   { le_stf32(m + a, v); }

ACNH_ALWAYS_INLINE uint32_t t51_f32_to_u32(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
ACNH_ALWAYS_INLINE float    t51_u32_to_f32(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
ACNH_ALWAYS_INLINE float    t51_negf_exact(float f) { return t51_u32_to_f32(t51_f32_to_u32(f) ^ 0x80000000u); }

ACNH_ALWAYS_INLINE void t51_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

ACNH_ALWAYS_INLINE void t51_tail_call(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t51_call_hle(Cpu *c, void (*fn)(Cpu *), uint64_t target, uint64_t ret_lr) {
    (void)target;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t51_tail_hle(Cpu *c, void (*fn)(Cpu *), uint64_t target) {
    (void)target;
    fn(c);
}
#else
#define t51_call_hle(c, fn, target, ret_lr) t51_call((c), (target), (ret_lr))
#define t51_tail_hle(c, fn, target)         t51_tail_call((c), (target))
#endif

// Wave Q11 Cut #3: Inline 0x029a6140 (vtable[+0x38](rb, ctx)) on Wii U; keep exact stub in standalone.
ACNH_ALWAYS_INLINE void t51_call_029a6140(Cpu *c, uint64_t rb_va, uint64_t ctx_va, uint64_t ret_lr) {
    c->x[0] = rb_va;
    c->x[1] = ctx_va;
#ifndef GAME_HOT_HLE_STANDALONE
    uint64_t vfn38 = m_ld64(c->mem, m_ldp32(c->mem, (uint32_t)rb_va) + 0x38u);
    t51_call(c, vfn38, ret_lr);
#else
    t51_call(c, 0x029a6140ull, ret_lr);
#endif
}

// Out-of-line atomic RMW helpers (ZERO inline lwarx/stwcx. in this TU!)
static inline void t51_atomic_or32(Cpu *c, uint32_t addr, uint32_t bits) {
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t old;
    do {
        old = (uint32_t)ldx32(c, (uint64_t)addr);
    } while (stx32(c, (uint64_t)addr, (uint64_t)(old | bits)) != 0u);
#else
    uint32_t old = m_ld32(c->mem, addr);
    m_st32(c->mem, addr, old | bits);
#endif
}

static inline uint32_t t51_atomic_or32_fetch_old(Cpu *c, uint32_t addr, uint32_t bits) {
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t old;
    do {
        old = (uint32_t)ldx32(c, (uint64_t)addr);
    } while (stx32(c, (uint64_t)addr, (uint64_t)(old | bits)) != 0u);
    return old;
#else
    uint32_t old = m_ld32(c->mem, addr);
    m_st32(c->mem, addr, old | bits);
    return old;
#endif
}

static inline void t51_atomic_store32(Cpu *c, uint32_t addr, uint32_t val) {
#ifndef GAME_HOT_HLE_STANDALONE
    do {
        (void)ldx32(c, (uint64_t)addr);
    } while (stx32(c, (uint64_t)addr, (uint64_t)val) != 0u);
#else
    m_st32(c->mem, addr, val);
#endif
}

// Prevent compiler from folding sinf+cosf into sincosf
static __attribute__((noinline)) float t51_sinf_exact(float x) { return sinf(x); }
static __attribute__((noinline)) float t51_cosf_exact(float x) { return cosf(x); }

// Exact ARM64 fcvtzs (float32 -> int32_t / int64_t) saturating conversions
static inline int32_t t51_fcvtzs_i32(float f) {
    if (f != f) return 0;
    if (f >= 2147483648.0f) return INT32_MAX;
    if (f <= -2147483648.0f) return INT32_MIN;
    return (int32_t)f;
}

static inline int64_t t51_fcvtzs_i64(float f) {
    if (f != f) return 0;
    if (f >= 9223372036854775808.0f) return INT64_MAX;
    if (f <= -9223372036854775808.0f) return INT64_MIN;
    return (int64_t)f;
}

static inline uint32_t t51_fcvtzu_u32(float f) {
    if (f != f || f <= 0.0f) return 0u;
    if (f >= 4294967296.0f) return UINT32_MAX;
    return (uint32_t)f;
}

// Portable 64x64->hi64 signed multiply (works on PPC32 without __int128)
static inline int64_t t51_smulh(int64_t a, int64_t b) {
    uint64_t ua = (uint64_t)a, ub = (uint64_t)b;
    uint64_t a_lo = ua & 0xffffffffull, a_hi = ua >> 32;
    uint64_t b_lo = ub & 0xffffffffull, b_hi = ub >> 32;
    uint64_t p0 = a_lo * b_lo;
    uint64_t p1 = a_lo * b_hi;
    uint64_t p2 = a_hi * b_lo;
    uint64_t p3 = a_hi * b_hi;
    uint64_t mid = (p0 >> 32) + (p1 & 0xffffffffull) + (p2 & 0xffffffffull);
    uint64_t uhi = p3 + (p1 >> 32) + (p2 >> 32) + (mid >> 32);
    if (a < 0) uhi -= ub;
    if (b < 0) uhi -= ua;
    return (int64_t)uhi;
}

// Exact AArch64 FRECPE (float32, RN) + FRECPS (2.0 - a*b with Inf*0 -> 2.0)
static const uint8_t t51_recip_tab[256] = {
    255, 253, 251, 249, 247, 245, 243, 241, 240, 238, 236, 234, 232, 230, 229, 227,
    225, 223, 221, 220, 218, 216, 215, 213, 211, 210, 208, 206, 205, 203, 201, 200,
    198, 197, 195, 194, 192, 191, 189, 188, 186, 185, 183, 182, 180, 179, 177, 176,
    174, 173, 172, 170, 169, 167, 166, 165, 163, 162, 161, 159, 158, 157, 156, 154,
    153, 152, 150, 149, 148, 147, 145, 144, 143, 142, 141, 139, 138, 137, 136, 135,
    134, 132, 131, 130, 129, 128, 127, 126, 124, 123, 122, 121, 120, 119, 118, 117,
    116, 115, 114, 113, 112, 111, 110, 109, 108, 107, 106, 105, 104, 103, 102, 101,
    100,  99,  98,  97,  96,  95,  94,  93,  92,  91,  90,  89,  88,  88,  87,  86,
     85,  84,  83,  82,  81,  81,  80,  79,  78,  77,  76,  75,  75,  74,  73,  72,
     71,  70,  70,  69,  68,  67,  66,  66,  65,  64,  63,  63,  62,  61,  60,  59,
     59,  58,  57,  56,  56,  55,  54,  53,  53,  52,  51,  51,  50,  49,  48,  48,
     47,  46,  46,  45,  44,  44,  43,  42,  42,  41,  40,  40,  39,  38,  38,  37,
     36,  36,  35,  34,  34,  33,  32,  32,  31,  30,  30,  29,  29,  28,  27,  27,
     26,  26,  25,  24,  24,  23,  23,  22,  21,  21,  20,  20,  19,  18,  18,  17,
     17,  16,  16,  15,  15,  14,  13,  13,  12,  12,  11,  11,  10,  10,   9,   9,
      8,   7,   7,   6,   6,   5,   5,   4,   4,   3,   3,   2,   2,   1,   1,   0,
};

static inline float t51_frecpe_f32(float a) {
    uint32_t x   = t51_f32_to_u32(a);
    uint32_t s   = x & 0x80000000u;
    uint32_t mag = x & 0x7fffffffu;
    if (mag > 0x7f800000u) return t51_u32_to_f32(x | 0x00400000u);
    if (mag == 0x7f800000u) return t51_u32_to_f32(s);
    if (mag == 0u || mag < (1u << 21)) return t51_u32_to_f32(s | 0x7f800000u);
    int32_t  e    = (int32_t)(mag >> 23);
    uint32_t frac = mag & 0x7fffffu;
    if (e == 0) {
        if (!(frac >> 22)) { e = -1; frac = (frac << 2) & 0x7fffffu; }
        else               {         frac = (frac << 1) & 0x7fffffu; }
    }
    int32_t  re  = 253 - e;
    uint32_t est = (uint32_t)t51_recip_tab[frac >> 15];
    uint32_t f   = est << 15;
    if (re == 0)       { f = (f >> 1) | (1u << 22); }
    else if (re == -1) { f = (f >> 2) | (1u << 21); re = 0; }
    return t51_u32_to_f32(s | ((uint32_t)re << 23) | f);
}

static inline float t51_frecps_f32(float a, float b) {
    uint32_t ua = t51_f32_to_u32(a) & 0x7fffffffu;
    uint32_t ub = t51_f32_to_u32(b) & 0x7fffffffu;
    if ((ua == 0x7f800000u && ub == 0u) || (ua == 0u && ub == 0x7f800000u)) {
        return 2.0f;
    }
    return fmaf(-a, b, 2.0f);
}

// Exact AArch64 FRSQRTE (float32, RN) + FRSQRTS ((3.0 - a*b) / 2.0 with Inf*0 -> 1.5)
static const uint8_t t51_rsqrt_tab[384] = {
    255, 253, 251, 249, 247, 245, 243, 242, 240, 238, 236, 234, 233, 231, 229, 228,
    226, 224, 223, 221, 219, 218, 216, 215, 213, 212, 210, 209, 207, 206, 204, 203,
    201, 200, 198, 197, 196, 194, 193, 192, 190, 189, 188, 186, 185, 184, 183, 181,
    180, 179, 178, 176, 175, 174, 173, 172, 170, 169, 168, 167, 166, 165, 164, 163,
    162, 160, 159, 158, 157, 156, 155, 154, 153, 152, 151, 150, 149, 148, 147, 146,
    145, 144, 143, 142, 141, 140, 140, 139, 138, 137, 136, 135, 134, 133, 132, 131,
    131, 130, 129, 128, 127, 126, 126, 125, 124, 123, 122, 121, 121, 120, 119, 118,
    118, 117, 116, 115, 114, 114, 113, 112, 111, 111, 110, 109, 109, 108, 107, 106,
    105, 105, 104, 104, 103, 103, 101, 101, 100, 100,  99,  99,  97,  97,  96,  96,
     95,  95,  93,  93,  92,  92,  91,  91,  90,  90,  88,  88,  87,  87,  86,  86,
     85,  85,  84,  84,  82,  82,  81,  81,  80,  80,  79,  79,  78,  78,  77,  77,
     76,  76,  75,  75,  74,  74,  72,  72,  71,  71,  70,  70,  69,  69,  68,  68,
     67,  67,  66,  66,  65,  65,  64,  64,  63,  63,  62,  62,  61,  61,  60,  60,
     60,  60,  59,  59,  58,  58,  57,  57,  56,  56,  55,  55,  54,  54,  53,  53,
     52,  52,  51,  51,  51,  51,  50,  50,  49,  49,  48,  48,  47,  47,  46,  46,
     46,  46,  45,  45,  44,  44,  43,  43,  42,  42,  42,  42,  41,  41,  40,  40,
     39,  39,  38,  38,  38,  38,  37,  37,  36,  36,  35,  35,  35,  35,  34,  34,
     33,  33,  33,  33,  32,  32,  31,  31,  30,  30,  30,  30,  29,  29,  28,  28,
     28,  28,  27,  27,  26,  26,  26,  26,  25,  25,  24,  24,  24,  24,  23,  23,
     22,  22,  22,  22,  21,  21,  20,  20,  20,  20,  19,  19,  19,  19,  18,  18,
     17,  17,  17,  17,  16,  16,  16,  16,  15,  15,  14,  14,  14,  14,  13,  13,
     13,  13,  12,  12,  11,  11,  11,  11,  10,  10,  10,  10,   9,   9,   9,   9,
      8,   8,   8,   8,   7,   7,   6,   6,   6,   6,   5,   5,   5,   5,   4,   4,
      4,   4,   3,   3,   3,   3,   2,   2,   2,   2,   1,   1,   1,   1,   0,   0,
};

static inline float t51_frsqrte_f32(float a) {
    uint32_t x   = t51_f32_to_u32(a);
    uint32_t s   = x & 0x80000000u;
    uint32_t mag = x & 0x7fffffffu;
    if (mag > 0x7f800000u) return t51_u32_to_f32(x | 0x00400000u);
    if (mag == 0u) return t51_u32_to_f32(s | 0x7f800000u);
    if (s != 0u) return t51_u32_to_f32(0x7fc00000u);
    if (mag == 0x7f800000u) return 0.0f;
    int32_t  e    = (int32_t)(mag >> 23);
    uint32_t frac = mag & 0x7fffffu;
    if (e == 0) {
        while ((frac >> 22) == 0u) {
            frac <<= 1;
            e--;
        }
        frac = (frac << 1) & 0x7fffffu;
    }
    int32_t  scaled = (e & 1) ? (128 | (int32_t)(frac >> 16)) : (256 | (int32_t)(frac >> 15));
    int32_t  re     = (380 - e) / 2;
    uint32_t est    = (uint32_t)t51_rsqrt_tab[scaled - 128];
    return t51_u32_to_f32(((uint32_t)re << 23) | (est << 15));
}

static inline float t51_frsqrts_f32(float a, float b) {
    uint32_t ua = t51_f32_to_u32(a) & 0x7fffffffu;
    uint32_t ub = t51_f32_to_u32(b) & 0x7fffffffu;
    if ((ua == 0x7f800000u && ub == 0u) || (ua == 0u && ub == 0x7f800000u)) {
        return 1.5f;
    }
    const float min_n2 = t51_u32_to_f32(2u << 23);
    float na = t51_negf_exact(a);
    if (fabsf(na) >= min_n2) return fmaf(na * 0.5f, b, 1.5f);
    if (fabsf(b) >= min_n2)  return fmaf(na, b * 0.5f, 1.5f);
    return fmaf(na, b, 3.0f) * 0.5f;
}

static inline uint32_t t51_popcnt32(uint32_t x) {
    x = x - ((x >> 1) & 0x55555555u);
    x = (x & 0x33333333u) + ((x >> 2) & 0x33333333u);
    x = (x + (x >> 4)) & 0x0f0f0f0fu;
    x = x + (x >> 8);
    x = x + (x >> 16);
    return x & 0x3fu;
}

// Exact inline 0x0298b6b0 (64-bit bitset prefix popcount, bits 0..bit_idx inclusive)
static inline uint32_t t51_bitmask64_rank(uint64_t mask, uint32_t bit_idx) {
    uint64_t b = 1ull << (bit_idx & 63u);
    uint64_t m = mask & ((b - 1ull) | b);
    return t51_popcnt32((uint32_t)m) + t51_popcnt32((uint32_t)(m >> 32));
}

// Exact inline 0x0298b5e0 (32-bit bitset prefix popcount, bits 0..bit_idx inclusive)
static inline uint32_t t51_bitmask32_rank(uint32_t mask, uint32_t bit_idx) {
    uint32_t b = 1u << (bit_idx & 31u);
    uint32_t m = mask & ((b - 1u) | b);
    return t51_popcnt32(m);
}

// Shared agl::ShaderProgram lock/sync sequence (0x02a6b750 / 0x02a6b8c0 / 0x0171e6e0)
static inline void t51_agl_shader_sync(Cpu *c, uint32_t prog, uint64_t lr_sync, uint64_t lr_sleep) {
    uint8_t *m = c->mem;
    uint32_t lock_va = prog + 0x14u;
    uint32_t old = t51_atomic_or32_fetch_old(c, lock_va, 0x80000000u);
    if ((old & 0x7fffffffu) != 0u) {
        if ((old & 0x80000000u) == 0u) {
            c->x[0] = (uint64_t)prog;
            c->x[1] = (uint64_t)old;
            t51_call(c, 0x029d5320ull, lr_sync);
        } else if ((m_ld32(m, lock_va) & 0x80000000u) != 0u) {
            int64_t freq = (int64_t)m_ld64(m, m_ldp32(m, 0x042d1150u));
            int64_t hi   = t51_smulh(freq, (int64_t)0x431bde82d7b634dbll);
            int64_t dur  = (hi >> 18) + (int64_t)((uint64_t)hi >> 63);
            do {
                c->x[0] = (uint64_t)dur;
                t51_call(c, 0x029a2f90ull, lr_sleep);
            } while ((m_ld32(m, lock_va) & 0x80000000u) != 0u);
        }
    }
    t51_atomic_store32(c, lock_va, 0u);
}

// ============================================================================
// Group 1 — Step #9b Dirty Tile Ring (3 PCs)
// ============================================================================

// 1.3: 0x0266a130 (20 insns, pure leaf): BitSet::resetBit(self, bit_idx)
static inline void t51_bitset_reset_bit(uint8_t *m, uint32_t self, int32_t bit_idx) {
    uint32_t g = m_ld32(m, self + 0xcu) + 1u;
    m_st32(m, self + 0xcu, g);
    if (bit_idx >= 0) {
        uint64_t ptr = m_ld64(m, self);
        if (ptr != 0ull && (int32_t)m_ld32(m, self + 8u) > bit_idx) {
            uint32_t word_off = ((uint32_t)bit_idx >> 5) << 2;
            uint32_t word_va  = (uint32_t)ptr + word_off;
            uint32_t cur      = m_ld32(m, word_va);
            m_st32(m, word_va, cur & ~(1u << ((uint32_t)bit_idx & 31u)));
            g = m_ld32(m, self + 0xcu);
        }
    }
    m_st32(m, self + 0xcu, g - 1u);
}

ACNH_HOT void hle_game_0266a130(Cpu *c) {
    t51_bitset_reset_bit(c->mem, (uint32_t)c->x[0], (int32_t)(uint32_t)c->x[1]);
}

// Inline 0x0156c840: ring buffer front element pointer
static inline uint64_t t51_dirty_ring_front(const uint8_t *m, uint32_t ring) {
    int32_t cnt = (int32_t)m_ld32(m, ring + 0x30u);
    if (cnt == 0) return 0ull;
    uint64_t base = m_ld64(m, ring + 0x20u);
    if (cnt < 1) return base;
    int32_t cap  = (int32_t)m_ld32(m, ring + 0x28u);
    int32_t head = (int32_t)m_ld32(m, ring + 0x2cu);
    int32_t idx  = (head < cap) ? head : (head - cap);
    return base + (uint64_t)((int64_t)idx << 2);
}

// Inline 0x0156c880: ring buffer pop front + clear dirty bitset
static inline void t51_dirty_ring_pop(uint8_t *m, uint32_t ring) {
    int32_t cnt = (int32_t)m_ld32(m, ring + 0x30u);
    if (cnt == 0) return;
    uint64_t elem = m_ld64(m, ring + 0x20u);
    if (cnt >= 1) {
        int32_t cap  = (int32_t)m_ld32(m, ring + 0x28u);
        int32_t head = (int32_t)m_ld32(m, ring + 0x2cu);
        int32_t idx  = (head < cap) ? head : (head - cap);
        elem += (uint64_t)((int64_t)idx << 2);
    }
    int32_t ex = (int32_t)(int16_t)m_ld16(m, (uint32_t)elem);
    int32_t ez = (int32_t)(int16_t)m_ld16(m, (uint32_t)elem + 2u);
    int32_t stride = (int32_t)m_ld32(m, ring + 8u);
    t51_bitset_reset_bit(m, ring + 0x10u, stride * ez + ex);
    int32_t rem = (int32_t)m_ld32(m, ring + 0x30u) - 1;
    if (rem < 0) return;
    int32_t cap  = (int32_t)m_ld32(m, ring + 0x28u);
    int32_t head = (int32_t)m_ld32(m, ring + 0x2cu);
    int32_t next_head = (head + 1 >= cap) ? 0 : (head + 1);
    m_st32(m, ring + 0x2cu, (uint32_t)next_head);
    m_st32(m, ring + 0x30u, (uint32_t)rem);
}

// 1.2: 0x01545de0 (176 insns): FieldDirtyTileMgr::updateTile(self, coord_ptr)
ACNH_HOT void hle_game_01545de0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self     = (uint32_t)c->x[0];
    uint64_t coord_va = c->x[1];

    uint32_t world_mgr = m_ldp32(m, m_ldp32(m, 0x042d0780u));
    uint64_t x20 = m_ld64(m, world_mgr + 0xd0u);
    if (x20 == 0ull) { c->x[0] = 0ull; return; }
    uint64_t map_ptr = m_ld64(m, self + 0x10u);
    if (map_ptr == 0ull) { c->x[0] = 0ull; return; }

    // Inline 0x0156b100(map_ptr, coord_va): resolve tile cell ptr x21
    uint32_t dx = m_ld32(m, (uint32_t)coord_va + 8u) - m_ld32(m, (uint32_t)map_ptr + 0x28u);
    uint32_t dz = m_ld32(m, (uint32_t)coord_va + 0xcu) - m_ld32(m, (uint32_t)map_ptr + 0x2cu);
    uint32_t w  = m_ld32(m, (uint32_t)map_ptr + 0x18u);
    uint32_t h  = m_ld32(m, (uint32_t)map_ptr + 0x1cu);
    uint64_t x21;
    if (w > dx && h > dz) {
        uint32_t idx = w * dz + dx;
        uint64_t arr = m_ld64(m, (uint32_t)map_ptr + 0x38u);
        uint32_t cnt = m_ld32(m, (uint32_t)map_ptr + 0x30u);
        x21 = (cnt > idx) ? (arr + (uint64_t)((int64_t)(int32_t)idx * 0x68ll)) : arr;
    } else {
        x21 = 0x04460d30ull;
    }

    // Inline 0x0156a2e0(x21)
    if ((m_ld8(m, (uint32_t)x21 + 0xdu) & 1u) == 0u) {
        c->x[0] = 0ull;
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0xc0ull);
    c->sp = (uint64_t)sp;

    uint32_t id_mtx_va = m_ldp32(m, 0x042d17b0u);
    uint32_t zvec_va   = m_ldp32(m, 0x042d06b0u);
    const float k_ang_scale = t51_u32_to_f32(0x30c90fdbu); // 1.4629181e-9f (2*pi / 2^32)
    const float k_layer1_dy = t51_u32_to_f32(0x3d4ccccdu); // 0.05f

    for (uint32_t layer = 0u; layer < 2u; layer++) {
        if (layer == 1u && (m_ld8(m, (uint32_t)x21 + 0xcu) & 0x10u) == 0u) {
            break;
        }
        // Copy 48B template matrix into [sp + 0x00 .. 0x2f]
        memcpy(m + sp, m + id_mtx_va, 48u);

        // Inline 0x0154d020((int8_t)[x21 + 0x10])
        int32_t lv = (int32_t)(int8_t)m_ld8(m, (uint32_t)x21 + 0x10u);
        float s8 = (lv == 4) ? 0.0f : ((float)lv * 15.0f);
        if (layer == 1u) s8 = s8 + k_layer1_dy;

        // Inline 0x0154c8d0((int8_t)[x21 + 0x1c + layer])
        int32_t rot = (int32_t)(int8_t)m_ld8(m, (uint32_t)x21 + 0x1cu + layer);
        uint32_t ang_u32 = ((uint32_t)rot) << 30;

        // Copy 12B zero vec3 to [sp + 0x30..0x3b], call 0x01568360(coord_va, sp + 0x30)
        m_st64(m, sp + 0x30u, m_ld64(m, zvec_va));
        m_st32(m, sp + 0x38u, m_ld32(m, zvec_va + 8u));
        c->x[0] = coord_va;
        c->x[1] = (uint64_t)(sp + 0x30u);
        t51_call_hle(c, hle_game_01568360, 0x01568360ull,
                     (layer == 0u) ? 0x01545ebcull : 0x01545fdcull);

        m_stf32(m, sp + 0x34u, s8);

        float rad = (float)ang_u32 * k_ang_scale;
        float s9  = t51_sinf_exact(rad);
        float s0  = t51_cosf_exact(rad);
        float z0  = 0.0f;
        float s2  = s0 * z0;
        float s1  = s9 * z0;
        float s3n = t51_negf_exact(s9);
        float s3a = s9 + z0;
        float s3m = (s1 * z0) + 1.0f;

        uint32_t px = m_ld32(m, sp + 0x30u);
        uint32_t py = m_ld32(m, sp + 0x34u);
        uint32_t pz = m_ld32(m, sp + 0x38u);

        m_stf32(m, sp + 0x00u, s0);
        m_stf32(m, sp + 0x04u, s1);
        m_stf32(m, sp + 0x08u, s3a);
        m_st32(m,  sp + 0x0cu, px);

        m_stf32(m, sp + 0x10u, s2);
        m_stf32(m, sp + 0x14u, s3m);
        m_stf32(m, sp + 0x18u, s1);
        m_st32(m,  sp + 0x1cu, py);

        m_stf32(m, sp + 0x20u, s3n);
        m_stf32(m, sp + 0x24u, s2);
        m_stf32(m, sp + 0x28u, s0);
        m_st32(m,  sp + 0x2cu, pz);
        m_st32(m,  sp + 0x30u, layer);

        uint32_t model_id = m_ld32(m, (uint32_t)x21 + 0x14u + (layer << 2));
        if ((int32_t)model_id >= 0) {
            c->x[0] = x20;
            c->x[1] = (uint64_t)model_id;
            c->x[2] = (uint64_t)sp;
            c->x[3] = coord_va;
            t51_call_hle(c, hle_game_0166d490, 0x0166d490ull,
                         (layer == 0u) ? 0x01545f58ull : 0x0154606cull);
        }
    }

    c->sp   = saved_sp;
    c->x[0] = 1ull;
}

// 1.1: 0x01545c00 (69 insns): FieldDirtyTileMgr::calc(self)
ACNH_HOT void hle_game_01545c00(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    if (m_ld32(m, self + 0x58u) == 0u) return;
    if (m_ld64(m, self + 0x10u) == 0ull) return;

    uint32_t world_mgr = m_ldp32(m, m_ldp32(m, 0x042d0780u));
    uint64_t fld_cache = m_ld64(m, world_mgr + 0xd0u);
    if (fld_cache == 0ull) return;

    // Inline 0x0166d950(fld_cache, [self + 0x20])
    uint32_t w_50 = m_ldp32(m, world_mgr + 0x50u);
    uint32_t slot0 = m_ldp32(m, w_50 + 0x38u + 0x78u);
    m_st32(m, slot0 + 0x7a0u, m_ld32(m, self + 0x20u));

    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sp;

    if ((int32_t)m_ld32(m, self + 0x24u) >= 1) {
        int32_t done = 0;
        uint32_t ring   = self + 0x28u;
        uint32_t bitset = self + 0x60u;
        uint64_t gc_vt  = m_ld64(m, 0x042e49e8u) + 0x10ull;

        for (;;) {
            uint64_t front = t51_dirty_ring_front(m, ring);
            if (front == 0ull) break;

            uint32_t map_ptr = m_ldp32(m, self + 0x10u);
            int32_t bx = (int32_t)m_ld32(m, map_ptr + 0x28u);
            int32_t bz = (int32_t)m_ld32(m, map_ptr + 0x2cu);
            int32_t fx = (int32_t)(int16_t)m_ld16(m, (uint32_t)front);
            int32_t fz = (int32_t)(int16_t)m_ld16(m, (uint32_t)front + 2u);

            // Inline 0x01568050(sp, bx + fx, bz + fz)
            m_st64(m, sp + 0u, gc_vt);
            m_st32(m, sp + 8u, (uint32_t)(bx + fx));
            m_st32(m, sp + 0xcu, (uint32_t)(bz + fz));

            c->x[0] = (uint64_t)self;
            c->x[1] = (uint64_t)sp;
            t51_call_hle(c, hle_game_01545de0, 0x01545de0ull, 0x01545c9cull);
            done += (int32_t)(c->x[0] & 1ull);

            t51_dirty_ring_pop(m, ring);

            if ((m_ld8(m, self + 8u) & 2u) == 0u) {
                int32_t cx = (int32_t)(int16_t)m_ld16(m, (uint32_t)front);
                int32_t cz = (int32_t)(int16_t)m_ld16(m, (uint32_t)front + 2u);
                int32_t stride = (int32_t)m_ld32(m, self + 0x18u);
                t51_bitset_reset_bit(m, bitset, stride * cz + cx);
            }
            // 0x015681d0 is verified 1-insn `ret` no-op
            if (done >= (int32_t)m_ld32(m, self + 0x24u)) break;
        }
#ifndef GAME_HOT_HLE_STANDALONE
        if (done > 0) {
            __atomic_store_n(&g_t51_ui_map_tile_seq,
                             g_t51_ui_map_tile_seq + 1u,
                             __ATOMIC_RELEASE);
        }
#endif
    }

    if ((m_ld8(m, self + 8u) & 2u) == 0u) {
        c->x[0] = (uint64_t)(self + 0x60u);
        t51_call_hle(c, hle_game_0266a2c0, 0x0266a2c0ull, 0x01545cf0ull);
        if ((c->x[0] & 1ull) != 0ull) {
            m_st32(m, self + 8u, m_ld32(m, self + 8u) | 2u);
        }
    }

    c->sp = saved_sp;
}

// ============================================================================
// Group 2 — nonAmc Hot Leaves (7 PCs)
// ============================================================================

// 2.1: 0x02f5fb80 (2 insns, COLD thunk): `mov x2, x3; b 0x02f5ec70`
ACNH_HOT void hle_game_02f5fb80(Cpu *c) {
    c->x[2] = c->x[3];
    t51_tail_hle(c, hle_game_02f5ec70, 0x02f5ec70ull);
}

// 2.2: 0x02669bd0 (40 insns): LockGuard::unlock(self)
ACNH_HOT void hle_game_02669bd0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t tls_holder = m_ldp32(m, m_ldp32(m, 0x042d1f90u));
    c->x[0] = (uint64_t)m_ld32(m, tls_holder + 0x68u);
    t51_call_hle(c, hle_nn_os_nnos_get_tls_value, 0x0320e5c0ull, 0x02669bf4ull);
    uint64_t tid = c->x[0];

    uint32_t cnt = m_ld32(m, self + 8u);
    if (cnt == 0u) return;

    uint64_t arr = m_ld64(m, self + 0x10u);
    uint64_t x20 = arr + 0xcull;
    uint32_t rem = cnt;
    for (;;) {
        if (m_ld64(m, (uint32_t)(x20 - 0xcull)) == tid) break;
        x20 += 0x10ull;
        if (--rem == 0u) return;
    }
    if (x20 == 0xcull) return;

    int32_t rec = (int32_t)m_ld32(m, (uint32_t)x20) - 1;
    m_st32(m, (uint32_t)x20, (uint32_t)rec);
    if (rec > 0) return;

    uint8_t is_read = m_ld8(m, (uint32_t)(x20 - 4ull));
    c->x[0] = (uint64_t)(self + 0x58u);
    if (is_read != 0u) {
        t51_call_hle(c, hle_game_029a35d0, 0x029a35d0ull, 0x02669c48ull);
    } else {
        t51_call(c, 0x029a36c0ull, 0x02669c50ull);
    }
    m_st32(m, (uint32_t)x20, 0xacacacacu);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    m_st64(m, (uint32_t)(x20 - 0xcull), 0ull);
}

// 2.3: 0x01568130 (24 insns, COLD pure leaf): GridCoord10::div2Floor(dst, src)
ACNH_HOT void hle_game_01568130(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t dst = (uint32_t)c->x[0];
    uint32_t src = (uint32_t)c->x[1];

    int32_t a0 = (int32_t)m_ld32(m, src + 8u);
    int32_t a1 = (int32_t)m_ld32(m, src + 0xcu);

    float f0 = (float)a0 * 0.5f;
    int32_t q0 = t51_fcvtzs_i32(f0);
    if (f0 < 0.0f && f0 != (float)q0) q0 -= 1;

    float f1 = (float)a1 * 0.5f;
    int32_t q1 = t51_fcvtzs_i32(f1);
    if (f1 < 0.0f && f1 != (float)q1) q1 -= 1;

    m_st32(m, dst + 8u,  (uint32_t)q0);
    m_st32(m, dst + 0xcu, (uint32_t)q1);
}

// 2.5: 0x0109beb0 (96 insns): WeatherBB Step #3b sync body
ACNH_HOT void hle_game_0109beb0(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x19 = c->x[0];

    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp;

    uint32_t x21 = m_ldp32(m, 0x042d1a38u);
    uint64_t obj = m_ld64(m, x21);
    uint64_t ss_vt = m_ld64(m, 0x042d0668u) + 0x10ull;

    if (obj != 0ull) {
        uint32_t val = 0u;
        if ((int32_t)m_ld32(m, (uint32_t)obj + 0x65334u) >= 1) {
            val = 1u;
        } else if ((int32_t)m_ld32(m, (uint32_t)obj + 0x65350u) >= 1) {
            val = 2u;
        }
        m_st32(m, sp + 0x1cu, val);
        m_st64(m, sp + 0x00u, ss_vt);
        m_st64(m, sp + 0x08u, 0x0393311eull);
        c->x[0] = x19;
        c->x[1] = (uint64_t)sp;
        c->x[2] = (uint64_t)val;
        c->x[3] = 0ull;
        t51_call(c, 0x026654c0ull, 0x0109bf48ull);
        obj = m_ld64(m, x21);
    }

    c->x[0] = obj;
    c->x[1] = 1ull;
    t51_call(c, 0x01204a70ull, 0x0109bf54ull);

    ss_vt = m_ld64(m, 0x042d0668u) + 0x10ull;
    m_st64(m, sp + 0x00u, ss_vt);
    m_st64(m, sp + 0x08u, 0x0399bb5eull);
    c->x[0] = x19;
    c->x[1] = (uint64_t)sp;
    c->x[2] = 0ull;
    t51_call_hle(c, hle_game_02665500, 0x02665500ull, 0x0109bf7cull);

    c->x[0] = m_ld64(m, x21);
    c->x[1] = 0ull;
    t51_call(c, 0x01204a70ull, 0x0109bf88ull);

    m_st64(m, sp + 0x00u, ss_vt);
    m_st64(m, sp + 0x08u, 0x0393310dull);
    c->x[0] = x19;
    c->x[1] = (uint64_t)sp;
    c->x[2] = 0ull;
    t51_call_hle(c, hle_game_02665500, 0x02665500ull, 0x0109bfa4ull);

    t51_call(c, 0x02070b10ull, 0x0109bfa8ull);
    t51_call(c, 0x02045240ull, 0x0109bfacull);

    m_st64(m, sp + 0x00u, ss_vt);
    m_st64(m, sp + 0x08u, 0x0394614cull);
    c->x[0] = x19;
    c->x[1] = (uint64_t)sp;
    c->x[2] = 0ull;
    t51_call_hle(c, hle_game_02665500, 0x02665500ull, 0x0109bfc8ull);

    uint64_t mgr2 = m_ld64(m, m_ldp32(m, 0x042d2a60u));
    if (mgr2 != 0ull) {
        m_st64(m, sp + 0x00u, ss_vt);
        m_st64(m, sp + 0x08u, 0x039d038eull);
        c->x[0] = x19;
        c->x[1] = (uint64_t)sp;
        c->x[2] = (m_ld32(m, (uint32_t)mgr2 + 0x15cu) != 0u) ? 1ull : 0ull;
        c->x[3] = 0ull;
        t51_call(c, 0x026654c0ull, 0x0109c000ull);
    }

    t51_call(c, 0x0257a620ull, 0x0109c004ull);
    uint64_t bval = c->x[0] & 1ull;
    m_st64(m, sp + 0x00u, ss_vt);
    m_st64(m, sp + 0x08u, 0x0397fa65ull);
    c->x[0] = x19;
    c->x[1] = (uint64_t)sp;
    c->x[2] = bval;
    c->x[3] = 0ull;
    t51_call(c, 0x026654c0ull, 0x0109c024ull);

    c->sp = saved_sp;
}

// 2.4: 0x0109be90 (6 insns): WeatherBB Step #3b entry wrapper
ACNH_HOT void hle_game_0109be90(Cpu *c) {
    uint64_t obj = m_ld64(c->mem, m_ldp32(c->mem, 0x042d07b0u));
    if (obj == 0ull) return;
    c->x[0] = obj + 0x28ull;
    t51_tail_hle(c, hle_game_0109beb0, 0x0109beb0ull);
}

// 2.6: 0x01528e60 (132 insns): Step #9c dirty-ring & one-time stage sync
ACNH_HOT void hle_game_01528e60(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w8  = m_ld32(m, x19 + 8u);
    if ((w8 & 1u) == 0u) return;

    uint64_t x0_b0 = m_ld64(m, x19 + 0xb0u);
    if ((w8 & 0x15u) == 0x15u && (m_ld8(m, (uint32_t)x0_b0 + 8u) & 2u) != 0u) {
        return; // Steady-state hot early-out (zero frame alloc!)
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x150ull);
    uint32_t x29      = sp + 0x140u;
    c->sp = (uint64_t)sp;

    c->x[0] = x0_b0;
#ifndef GAME_HOT_HLE_STANDALONE
    if ((m_ld8(m, (uint32_t)x0_b0 + 8u) & 1u) != 0u) {
        t51_call_hle(c, hle_game_01545c00, 0x01545c00ull, 0x01528e9cull);
    }
#else
    t51_call(c, 0x01545bf0ull, 0x01528e9cull);
#endif

    if ((m_ld8(m, m_ldp32(m, x19 + 0xb0u) + 8u) & 2u) == 0u) {
        c->sp = saved_sp;
        return;
    }

    w8 = m_ld32(m, x19 + 8u);
    if ((w8 & 2u) == 0u) {
        uint64_t mgr = m_ld64(m, m_ldp32(m, 0x042d1ba8u));
        uint32_t a0  = m_ldp32(m, x19 + 0xa0u);
        c->x[0] = mgr + 0x14d8ull;
        c->x[1] = m_ld64(m, a0 + 0xb8u);
        c->x[2] = 0x6622bd46ull;
        t51_call(c, 0x014dd4d0ull, 0x01528ed8ull);
        w8 = m_ld32(m, x19 + 8u) | 2u;
        m_st32(m, x19 + 8u, w8);
    }

    if ((w8 & 4u) == 0u) {
        uint64_t mgr = m_ld64(m, m_ldp32(m, 0x042d1ba8u));
        m_st8(m, x29 - 0x30u, 1u);
        m_st64(m, sp + 0x18u, 0x04063c20ull);
        m_st64(m, sp + 0x20u, (uint64_t)(x29 - 0x30u));
        c->x[0] = mgr + 0x14d8ull;
        c->x[1] = (uint64_t)(sp + 0x18u);
        t51_call(c, 0x014dd460ull, 0x01528f1cull);
        uint8_t ok = m_ld8(m, x29 - 0x30u);
        w8 = m_ld32(m, x19 + 8u);
        if (ok != 0u) {
            w8 |= 4u;
            m_st32(m, x19 + 8u, w8);
        }
    }

    if ((w8 & 8u) == 0u) {
        t51_call(c, 0x0148c720ull, 0x01528f38ull);
        uint32_t r0 = (uint32_t)c->x[0];
        c->x[0] = (uint64_t)(x29 - 0x30u);
        c->x[1] = (uint64_t)r0;
        t51_call(c, 0x0147b6e0ull, 0x01528f44ull);

        c->x[0] = (uint64_t)(x29 - 0x40u);
        t51_call(c, 0x0152b260ull, 0x01528f4cull);

        c->x[0] = (uint64_t)(x29 - 0x30u);
        t51_call(c, 0x0147b750ull, 0x01528f54ull);
        uint64_t x20 = m_ld64(m, 0x042d0668u) + 0x10ull;
        m_st64(m, sp + 0x18u, x20);
        m_st64(m, sp + 0x20u, c->x[0]);

        c->x[0] = (uint64_t)(sp + 0x18u);
        c->x[1] = (uint64_t)(x19 + 0xc0u);
        c->x[2] = (uint64_t)(x29 - 0x40u);
        t51_call(c, 0x0118a0a0ull, 0x01528f74ull);

        c->x[0] = (uint64_t)(x29 - 0x40u);
        c->x[1] = (uint64_t)(x29 - 0x50u);
        t51_call(c, 0x0152b4c0ull, 0x01528f80ull);

        m_st32(m, x29 - 0x4cu, 0u);
        c->x[0] = (uint64_t)(sp + 0x18u);
        t51_call(c, 0x01034ad0ull, 0x01528f8cull);

        uint32_t g_val = m_ld32(m, m_ldp32(m, 0x042e16f0u));
        m_st32(m, sp + 0x1cu, g_val);
        c->x[0] = (uint64_t)(sp + 0x18u);
        c->x[1] = (uint64_t)(x29 - 0x50u);
        t51_call(c, 0x01034d60ull, 0x01528fa8ull);

        c->x[0] = (uint64_t)(sp + 0x18u);
        c->x[1] = 0ull;
        c->x[2] = 1ull;
        t51_call(c, 0x01034da0ull, 0x01528fb8ull);

        c->x[0] = (uint64_t)(x29 - 0x30u);
        t51_call(c, 0x0147b750ull, 0x01528fc0ull);
        m_st64(m, sp + 0x08u, x20);
        m_st64(m, sp + 0x10u, c->x[0]);

        c->x[0] = (uint64_t)(sp + 0x18u);
        c->x[1] = (uint64_t)(sp + 0x08u);
        t51_call(c, 0x01034dc0ull, 0x01528fd0ull);

        c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0de0u));
        c->x[1] = (uint64_t)(sp + 0x18u);
        c->x[2] = (uint64_t)m_ld32(m, sp + 0x18u);
        c->x[3] = 0ull;
        t51_call(c, 0x010490f0ull, 0x01528fecull);

        m_st32(m, x19 + 0xd0u, (uint32_t)c->x[0]);
        m_st32(m, x19 + 0xd4u, m_ld32(m, x29 - 0x50u));
        m_st32(m, x19 + 0xd8u, m_ld32(m, x29 - 0x4cu));
        m_st32(m, x19 + 0xdcu, m_ld32(m, x29 - 0x48u));
        m_st32(m, x19 + 8u, m_ld32(m, x19 + 8u) | 8u);

        c->x[0] = (uint64_t)(sp + 0x18u);
        t51_call(c, 0x01034f20ull, 0x01529018ull);

        c->x[0] = (uint64_t)(x29 - 0x40u);
        t51_call(c, 0x0152b3e0ull, 0x01529020ull);

        c->x[0] = (uint64_t)(x29 - 0x30u);
        t51_call(c, 0x0147b730ull, 0x01529028ull);

        w8 = m_ld32(m, x19 + 8u);
    }

    if ((w8 & 0x10u) == 0u) {
        c->x[0] = (uint64_t)(sp + 0x18u);
        c->x[1] = (uint64_t)(x19 + 0xd0u);
        c->x[2] = 0ull;
        t51_call(c, 0x0103fe00ull, 0x01529040ull);
        if (m_ld64(m, sp + 0x18u) == 0ull) {
            m_st32(m, x19 + 8u, m_ld32(m, x19 + 8u) | 0x10u);
        }
#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = (uint64_t)(sp + 0x18u);
        t51_call(c, 0x01040040ull, 0x0152905cull);
#endif
    }

    c->sp = saved_sp;
}

// Helper for 0x02c43970: resolve compressed 32-bit pointer in aal bank
static inline uint64_t t51_aal_resolve_ptr(const uint8_t *m, uint32_t off32) {
    uint64_t lo_thresh = m_ld64(m, m_ldp32(m, 0x04300218u));
    uint64_t hi_base   = m_ld64(m, m_ldp32(m, 0x04300220u));
    uint64_t p = hi_base | (uint64_t)off32;
    return (lo_thresh > (uint64_t)off32) ? (p + 0x100000000ull) : p;
}

// Helper for 0x02c43970: fetch optional emitter float param and clamp by FLT_MAX
static inline void t51_aal_update_param(Cpu *c, uint32_t sp, uint32_t x19,
                                        int has_ov_bit, uint32_t ov_bit, uint32_t base_bit,
                                        uint16_t flag_mask, uint32_t dst_off, uint64_t lr_eval) {
    uint8_t *m = c->mem;
    uint64_t ov = m_ld64(m, sp + 0x60u);
    uint64_t val_va = 0ull;
    if (has_ov_bit && ov != 0ull && ((m_ld32(m, (uint32_t)ov) >> ov_bit) & 1u) != 0u) {
        uint32_t w0 = m_ld32(m, (uint32_t)ov);
        uint32_t idx = t51_bitmask32_rank(w0, ov_bit);
        val_va = ov + (uint64_t)((int64_t)(int32_t)idx << 2);
    } else {
        uint32_t p58 = m_ldp32(m, sp + 0x58u);
        uint64_t blk = t51_aal_resolve_ptr(m, m_ld32(m, p58 + 0x18u));
        uint64_t mask = m_ld64(m, (uint32_t)blk);
        if (((mask >> base_bit) & 1ull) == 0ull) return;
        uint32_t idx = t51_bitmask64_rank(mask, base_bit);
        val_va = blk + (uint64_t)((int64_t)(int32_t)idx << 2) + 4ull;
    }
    c->x[0] = (uint64_t)(sp + 0x48u);
    c->x[1] = val_va;
    t51_call(c, 0x02c454a0ull, lr_eval);
    float s0 = v_getf32(&c->v[0], 0);
    float s1 = (s0 < 0.0f) ? t51_negf_exact(s0) : s0;
    float flt_max = t51_u32_to_f32(0x7f7fffffu);
    if (!(s1 > flt_max)) {
        uint16_t fl = m_ld16(m, x19 + 0x7au);
        m_stf32(m, x19 + dst_off, s0);
        m_st16(m, x19 + 0x7au, (uint16_t)(fl | flag_mask));
    }
}

// 2.7: 0x02c43970 (256 insns): aal::Emitter::calc(self)
ACNH_HOT void hle_game_02c43970(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0xc0ull);
    c->sp = (uint64_t)sp;

    uint64_t p20 = m_ld64(m, x19 + 0x20u);
    uint64_t x21 = m_ld64(m, x19 + 0x28u);
    uint32_t w20 = m_ld32(m, x19 + 0x38u);
    m_st64(m, sp + 0x48u, p20);
    uint64_t p30 = m_ld64(m, (uint32_t)p20 + 0x30u);
    uint64_t x24 = m_ld64(m, (uint32_t)p30 + 0x18u);
    m_st64(m, sp + 0x50u, x24);
    m_st64(m, sp + 0x58u, x21);
    m_st64(m, sp + 0x60u, 0ull);
    m_st32(m, sp + 0x68u, 0u);
    m_st8(m,  sp + 0x6cu, 0u);

    uint64_t x25 = t51_aal_resolve_ptr(m, m_ld32(m, (uint32_t)x21 + 0x18u));
    uint64_t mask25 = m_ld64(m, (uint32_t)x25);
    if ((mask25 & (1ull << 0x11)) != 0ull) {
        uint32_t idx = t51_bitmask64_rank(mask25, 0x11u);
        int32_t slot = (int32_t)m_ld32(m, (uint32_t)x24 + 0x10u);
        uint32_t arr_slot = (uint32_t)x24 + 0x18u + (((uint32_t)slot < 2u) ? ((uint32_t)slot << 3) : 0u);
        uint64_t s0 = m_ld64(m, arr_slot);
        uint64_t s1 = m_ld64(m, (uint32_t)s0);
        uint32_t raw = m_ld32(m, (uint32_t)(x25 + (uint64_t)((int64_t)(int32_t)idx << 2) + 4ull)) & 0xffffffu;
        uint64_t tbl = m_ld64(m, (uint32_t)s1 + 0x48u);
        m_st32(m, sp + 0x68u, m_ld32(m, (uint32_t)tbl + (raw << 2)));
    }

    {
        int32_t slot = (int32_t)m_ld32(m, (uint32_t)x24 + 0x10u);
        uint32_t arr_slot = (uint32_t)x24 + 0x18u + (((uint32_t)slot < 2u) ? ((uint32_t)slot << 3) : 0u);
        uint64_t bank = m_ld64(m, arr_slot);
        uint64_t base28 = m_ld64(m, (uint32_t)bank + 0x28u);
        uint32_t cnt78  = m_ld32(m, (uint32_t)bank + 0x78u);
        uint64_t ptr80  = m_ld64(m, (uint32_t)bank + 0x80u);
        uint64_t diff   = x21 - base28;
        uint32_t idx32  = (uint32_t)(diff >> 5);
        int64_t  byte_off = ((int64_t)(diff << 27)) >> 29;
        uint64_t ent = (cnt78 > idx32) ? (ptr80 + (uint64_t)byte_off) : ptr80;
        m_st8(m, sp + 0x6cu, (uint8_t)((m_ld8(m, (uint32_t)ent + 2u) >> 1) & 1u));
    }

    if (w20 != 0u) {
        m_st64(m, sp + 0x60u, t51_aal_resolve_ptr(m, w20));
    }

    uint64_t x20 = m_ld64(m, x19 + 0x18u);
    c->x[0] = (uint64_t)(x19 + 0x68u);
    t51_call(c, 0x02b846e0ull, 0x02c43aa0ull);
    uint64_t hnd = c->x[0];
    if (hnd != 0ull) {
        uint64_t x21_s = hnd + 0x160ull;
        uint8_t fl9b = m_ld8(m, (uint32_t)x20 + 0x9bu);
        uint8_t fl50;
        if ((fl9b & 0x10u) != 0u) {
            uint8_t e1 = m_ld8(m, (uint32_t)x20 + 0xe1u);
            c->x[0] = x21_s;
            c->x[1] = (e1 == 0u) ? 1ull : 0ull;
            t51_call(c, 0x02bf33b0ull, 0x02c43af0ull);
            fl50 = m_ld8(m, x19 + 0x50u);
            if (e1 != 0u) fl50 |= 2u;
            else          fl50 &= (uint8_t)~2u;
            m_st8(m, x19 + 0x50u, fl50);
        } else {
            fl50 = m_ld8(m, x19 + 0x50u);
        }

        if ((fl50 & 2u) == 0u && (fl50 & 0xcu) != 8u) {
            uint64_t mtx_ptr = m_ld64(m, x19 + 0x40u);
            bool do_transpose = false;
            if (mtx_ptr != 0ull) {
                do_transpose = (m_ld8(m, x19 + 0x48u) != 0u);
            } else {
                uint64_t x8 = m_ld64(m, x19 + 0x58u);
                do_transpose = (m_ld8(m, (uint32_t)x8 + 0x10u) != 0u);
                mtx_ptr = m_ld64(m, (uint32_t)x8 + 8u);
            }

            if (do_transpose) {
                // Exact NEON 4x4 column-major -> 3x4 row-major transpose
                uint32_t mp = (uint32_t)mtx_ptr;
                for (uint32_t r = 0u; r < 3u; r++) {
                    m_st32(m, sp + 0x10u + r * 0x10u + 0x0u, m_ld32(m, mp + 0x00u + r * 4u));
                    m_st32(m, sp + 0x10u + r * 0x10u + 0x4u, m_ld32(m, mp + 0x10u + r * 4u));
                    m_st32(m, sp + 0x10u + r * 0x10u + 0x8u, m_ld32(m, mp + 0x20u + r * 4u));
                    m_st32(m, sp + 0x10u + r * 0x10u + 0xcu, m_ld32(m, mp + 0x30u + r * 4u));
                }
            } else {
                memcpy(m + sp + 0x10u, m + (uint32_t)mtx_ptr, 48u);
            }

            if ((m_ld8(m, (uint32_t)x20 + 0x99u) & 2u) != 0u) {
                m_st32(m, sp + 0x1cu, m_ld32(m, (uint32_t)x20 + 0xc0u));
                m_st32(m, sp + 0x2cu, m_ld32(m, (uint32_t)x20 + 0xc4u));
                m_st32(m, sp + 0x3cu, m_ld32(m, (uint32_t)x20 + 0xc8u));
            }

            c->x[0] = x21_s;
            c->x[1] = (uint64_t)(sp + 0x10u);
            t51_call(c, 0x02bf33d0ull, 0x02c43b7cull);

            if ((m_ld8(m, (uint32_t)x20 + 0x9bu) & 4u) == 0u) {
                uint32_t tx_u = m_ld32(m, sp + 0x1cu);
                uint32_t ty_u = m_ld32(m, sp + 0x2cu);
                uint32_t tz_u = m_ld32(m, sp + 0x3cu);
                float dx = t51_u32_to_f32(tx_u) - m_ldf32(m, x19 + 0x90u);
                float dy = t51_u32_to_f32(ty_u) - m_ldf32(m, x19 + 0x94u);
                float dz = t51_u32_to_f32(tz_u) - m_ldf32(m, x19 + 0x98u);
                m_stf32(m, sp + 0x0u, dx);
                m_stf32(m, sp + 0x4u, dy);
                m_stf32(m, sp + 0x8u, dz);
                c->x[0] = x21_s;
                c->x[1] = (uint64_t)sp;
                t51_call(c, 0x02bf33f0ull, 0x02c43bc4ull);
                m_st32(m, x19 + 0x90u, tx_u);
                m_st32(m, x19 + 0x94u, ty_u);
                m_st32(m, x19 + 0x98u, tz_u);
            } else {
                c->x[0] = x20;
                t51_call(c, 0x02c41be0ull, 0x02c43bd8ull);
                uint64_t vel_va = c->x[0];
                c->x[0] = x21_s;
                c->x[1] = vel_va;
                t51_call(c, 0x02bf33f0ull, 0x02c43be4ull);
            }

            fl50 = m_ld8(m, x19 + 0x50u) | 8u;
            m_st8(m, x19 + 0x50u, fl50);
        }

        if ((fl50 & 2u) == 0u) {
            uint64_t q20 = m_ld64(m, x19 + 0x20u);
            c->x[0] = m_ld64(m, (uint32_t)q20 + 0x30u);
            t51_call_hle(c, hle_game_02c56a80, 0x02c56a80ull, 0x02c43c00ull);
            uint32_t ctx = (uint32_t)c->x[0];
            uint32_t sub = (m_ld8(m, ctx + 0x968u) == 0u) ? (ctx + 0x538u) : (ctx + 0x108u);
            if ((m_ld8(m, sub + 2u) & 0x10u) != 0u) {
                c->x[0] = x21_s;
                c->x[1] = 0ull;
                t51_call(c, 0x02bf33b0ull, 0x02c43c28ull);
            }
        }
    }

    // Optional parameter updates (bits 0, 1, 2, 3, 5 of [x19 + 0x78])
    if ((m_ld8(m, x19 + 0x78u) & 0x01u) != 0u) {
        t51_aal_update_param(c, sp, x19, 1, 0u, 3u,  0x01u, 0x7cu, 0x02c43c94ull);
    }
    if ((m_ld8(m, x19 + 0x78u) & 0x02u) != 0u) {
        t51_aal_update_param(c, sp, x19, 0, 0u, 4u,  0x02u, 0x80u, 0x02c43d0cull);
    }
    if ((m_ld8(m, x19 + 0x78u) & 0x04u) != 0u) {
        t51_aal_update_param(c, sp, x19, 1, 1u, 6u,  0x04u, 0x84u, 0x02c43da4ull);
    }
    if ((m_ld8(m, x19 + 0x78u) & 0x08u) != 0u) {
        t51_aal_update_param(c, sp, x19, 1, 2u, 7u,  0x08u, 0x88u, 0x02c43e3cull);
    }
    if ((m_ld8(m, x19 + 0x78u) & 0x20u) != 0u) {
        t51_aal_update_param(c, sp, x19, 1, 6u, 13u, 0x20u, 0x8cu, 0x02c43ed4ull);
    }

    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)m_ld16(m, (uint32_t)x20 + 0x9au);
    t51_call(c, 0x02c45010ull, 0x02c43f0cull);

    c->sp = saved_sp;
}

// ============================================================================
// Group 3 — other Hot Dispatchers & Leaves (9 PCs)
// ============================================================================

// 3.1: 0x01794e00 (20 insns): WorldMgr::v60 32-slot loop
// Static whitelist of verified 1-insn `ret` (0xD65F03C0) vt+0x60 targets in ACNH v1.0.0
// (ZERO guest reads < GUEST_LO = 0x03200000!)
#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE int t51_is_worldmgr_v60_ret(uint64_t fn) {
    return (fn == 0x01661b90ull || fn == 0x0173b0e0ull ||
            fn == 0x0173ca80ull || fn == 0x0177b760ull) ? 1 : 0;
}
#endif

ACNH_HOT void hle_game_01794e00(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t slots = (uint32_t)c->x[0] + 0x40u;
    uint64_t x19   = c->x[1];
    for (uint32_t off = 0u; off < 0x100u; off += 8u) {
        uint64_t obj = m_ld64(m, slots + off);
        if (obj == 0ull) continue;
        uint32_t vt = m_ldp32(m, (uint32_t)obj);
        uint64_t fn = m_ld64(m, vt + 0x60u);
#ifndef GAME_HOT_HLE_STANDALONE
        if (t51_is_worldmgr_v60_ret(fn)) continue;
#endif
        c->x[0] = obj;
        c->x[1] = x19;
        t51_call(c, fn, 0x01794e34ull);
    }
}

// 3.2: 0x01b2b070 (15 insns): Actor/Dialog reset helper (tail-called by 0x01b12d20 -> 0x01b26270)
ACNH_HOT void hle_game_01b2b070(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    m_st32(m, x19 + 0x08u, 0u);
    m_st64(m, x19 + 0x10u, 0ull);
    m_st8(m,  x19 + 0x18u, 0u);
    m_st32(m, x19 + 0x1cu, 0u);

    c->x[0] = (uint64_t)(x19 + 0x58u);
    t51_call(c, 0x01b2fc40ull, 0x01b2b098ull);

    c->x[0] = (uint64_t)(x19 + 0x158u);
    t51_call(c, 0x01af1140ull, 0x01b2b0a0ull);

    c->x[0] = (uint64_t)(x19 + 0x20u);
    t51_tail_call(c, 0x026500b0ull);
}

// 3.3: 0x02953910 (32 insns): g3d::ResAnimCurve::EvalLoop(res, out_buf, cache_arr, s0=frame)
ACNH_HOT void hle_game_02953910(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t n   = (uint32_t)m_ld8(m, x21 + 0x2eu);
    if (n == 0u) return;

    uint32_t x20   = (uint32_t)c->x[1];
    uint64_t x19   = c->x[2];
    V128     v8    = c->v[0];
    uint32_t total = n * 0x30u;

    for (uint32_t off = 0u; off != total; off += 0x30u) {
        uint64_t curve = m_ld64(m, x21 + 8u) + (uint64_t)off;
        uint32_t dst_off = m_ld32(m, (uint32_t)curve + 0x14u);
        c->x[0] = curve;
        c->x[1] = x19;
        c->v[0] = v8;
        t51_call_hle(c, hle_game_0294fa50, 0x0294fa50ull, 0x02953964ull);
        m_st32(m, x20 + dst_off, t51_f32_to_u32(v_getf32(&c->v[0], 0)));
        x19 += 0xcull;
    }
}

// 3.4: 0x02950c30 (59 insns, pure FP leaf): g3d::CalcTexSrtMatrix(out_mtx, in_srt)
ACNH_HOT void hle_game_02950c30(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t x1 = (uint32_t)c->x[1];

    float rot  = m_ldf32(m, x1 + 0xcu);
    uint32_t u_s1 = m_ld32(m, m_ldp32(m, 0x043179e0u));
    float s1_f = (float)u_s1;
    float s2_f = m_ldf32(m, m_ldp32(m, 0x04317890u));
    float ang  = rot * (s1_f / s2_f);

    int64_t x8 = t51_fcvtzs_i64(ang);
    uint32_t idx  = (uint32_t)(((uint64_t)x8 >> 24) & 0xffull);
    uint32_t frac_u = (uint32_t)x8 & 0xffffffu;
    float frac = (float)frac_u * t51_u32_to_f32(0x33800000u);

    uint32_t tbl = m_ldp32(m, 0x043179e8u) + (idx << 4);
    float t0 = m_ldf32(m, tbl + 0x0u);
    float t1 = m_ldf32(m, tbl + 0x4u);
    float t2 = m_ldf32(m, tbl + 0x8u);
    float t3 = m_ldf32(m, tbl + 0xcu);

    float s_sin = t1 + (t3 * frac);
    float s_cos = t0 + (t2 * frac);

    float sx = m_ldf32(m, x1 + 0x04u);
    float sy = m_ldf32(m, x1 + 0x08u);
    float tx = m_ldf32(m, x1 + 0x10u);
    float ty = m_ldf32(m, x1 + 0x14u);

    m_stf32(m, x0 + 0x00u, sx * s_cos);
    m_stf32(m, x0 + 0x04u, t51_negf_exact(sy * s_sin));
    float half_sin = (s_sin * 0.5f) + (-0.5f);
    m_stf32(m, x0 + 0x08u, sx * s_sin);
    float mhalf_cos = s_cos * (-0.5f);
    float m11 = s_cos * sy;
    float p_x = mhalf_cos - half_sin;
    float p_y = mhalf_cos + half_sin;
    m_stf32(m, x0 + 0x0cu, m11);

    float r4 = sx * (p_x - tx);
    m_stf32(m, x0 + 0x10u, r4);

    float r5 = (sy * (p_y + ty)) + 1.0f;
    m_stf32(m, x0 + 0x14u, r5);

    c->x[0] = 0x18ull;
}

// 3.5: 0x02c55260 (22 insns): aal::ActiveList::calc (ptr array vt+0x00 loop)
ACNH_HOT void hle_game_02c55260(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    int32_t  idx = (int32_t)m_ld32(m, x0);
    uint32_t slot = x0 + 8u + (((uint32_t)idx < 2u) ? ((uint32_t)idx << 3) : 0u);
    uint64_t obj = m_ld64(m, slot);
    if (obj == 0ull) return;
    uint32_t cnt = m_ld32(m, (uint32_t)obj + 0x68u);
    if (cnt == 0u) return;
    uint64_t arr = m_ld64(m, (uint32_t)obj + 0x70u);
    for (uint32_t i = 0u; i < cnt; i++) {
        uint64_t elem = m_ld64(m, (uint32_t)arr + (i << 3));
        uint32_t vt   = m_ldp32(m, (uint32_t)elem);
        uint64_t fn   = m_ld64(m, vt);
        c->x[0] = elem;
#ifndef GAME_HOT_HLE_STANDALONE
        if (fn == 0x02c43970ull) {
            t51_call_hle(c, hle_game_02c43970, 0x02c43970ull, 0x02c552a4ull);
            continue;
        }
        if (fn == 0x02c4b3e0ull) {
            t51_call_hle(c, hle_game_02c4b3e0, 0x02c4b3e0ull, 0x02c552a4ull);
            continue;
        }
#endif
        t51_call(c, fn, 0x02c552a4ull);
    }
}

// 3.6: 0x02c86440 (37 insns): Triple linked-list walker vt+0xa0 + tail vt+0xa8
ACNH_HOT void hle_game_02c86440(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x19 = c->x[0];
    uint64_t x20 = m_ld64(m, (uint32_t)c->x[1] + 0x28u);
    if (x20 != 0ull) {
        V128     v8  = c->v[0];
        uint64_t x8  = c->x[2] + 0x28ull;
        uint64_t x22 = x19 + 0x28ull;
        for (;;) {
            uint64_t n0  = m_ld64(m, (uint32_t)x22);
            uint64_t x21 = m_ld64(m, (uint32_t)x8);
            if (n0 == 0ull || x21 == 0ull) break;
            x22 = n0 + 0x10ull;
            uint32_t vt = m_ldp32(m, (uint32_t)n0);
            uint64_t fn = m_ld64(m, vt + 0xa0u);
            c->v[0] = v8;
            c->x[0] = n0;
            c->x[1] = x20;
            c->x[2] = x21;
            t51_call(c, fn, 0x02c8649cull);
            x20 = m_ld64(m, (uint32_t)x20 + 0x10u);
            x8  = x21 + 0x10ull;
            if (x20 == 0ull) break;
        }
    }
    m_st32(m, (uint32_t)x19 + 0x20u, m_ld32(m, (uint32_t)x19 + 0x20u) | 0x01000000u);
    uint32_t vt = m_ldp32(m, (uint32_t)x19);
    uint64_t fn = m_ld64(m, vt + 0xa8u);
    c->x[0] = x19;
    t51_tail_call(c, fn);
}

// Helper for 0x02962bf0: 100% bit-exact NEON 3x4 affine inverse (frecpe + 2x frecps + fmls)
static inline void t51_inv3x4_neon(const float c0[4], const float c1[4],
                                   const float c2[4], const float c3[4],
                                   float o0[4], float o1[4], float o2[4], float o3[4]) {
    // det = sum((c0 * c1[1,2,0,3] * c2[2,0,1,3]) - (c0 * c1[2,0,1,3] * c2[1,2,0,3]))
    const int p1[4] = { 1, 2, 0, 3 };
    const int p2[4] = { 2, 0, 1, 3 };
    float d4[4];
    for (int i = 0; i < 4; i++) {
        float t1 = (c0[i] * c1[p1[i]]) * c2[p2[i]];
        float t2 = (c0[i] * c1[p2[i]]) * c2[p1[i]];
        d4[i] = t1 - t2;
    }
    float det = (d4[0] + d4[1]) + (d4[2] + d4[3]);

    float e = t51_frecpe_f32(det);
    e = e * t51_frecps_f32(e, det);
    float inv = e * t51_frecps_f32(e, det);
    uint32_t nz_mask = (det == 0.0f) ? 0u : 0xffffffffu;

    // Transposed rows (lane 3 = 0.0f)
    float r0[4] = { c0[0], c1[0], c2[0], 0.0f };
    float r1[4] = { c0[1], c1[1], c2[1], 0.0f };
    float r2[4] = { c0[2], c1[2], c2[2], 0.0f };

    float ic0[4], ic1[4], ic2[4], ic3[4];
    for (int i = 0; i < 4; i++) {
        int a = p1[i], b = p2[i];
        float cof0 = fmaf(-r2[a], r1[b], r1[a] * r2[b]);
        float cof1 = fmaf(-r0[a], r2[b], r2[a] * r0[b]);
        float cof2 = fmaf(-r1[a], r0[b], r1[b] * r0[a]);
        ic0[i] = inv * cof0;
        ic1[i] = inv * cof1;
        ic2[i] = inv * cof2;
        float t = t51_negf_exact(ic0[i] * c3[0]);
        t = fmaf(-ic1[i], c3[1], t);
        t = fmaf(-ic2[i], c3[2], t);
        ic3[i] = t;

        o0[i] = t51_u32_to_f32(t51_f32_to_u32(ic0[i]) & nz_mask);
        o1[i] = t51_u32_to_f32(t51_f32_to_u32(ic1[i]) & nz_mask);
        o2[i] = t51_u32_to_f32(t51_f32_to_u32(ic2[i]) & nz_mask);
        o3[i] = t51_u32_to_f32(t51_f32_to_u32(ic3[i]) & nz_mask);
    }
}

static inline void t51_ld_f4(const uint8_t *m, uint32_t a, float v[4]) {
    v[0] = m_ldf32(m, a + 0x0u);
    v[1] = m_ldf32(m, a + 0x4u);
    v[2] = m_ldf32(m, a + 0x8u);
    v[3] = m_ldf32(m, a + 0xcu);
}

static inline void t51_st_f4(uint8_t *m, uint32_t a, const float v[4]) {
    m_stf32(m, a + 0x0u, v[0]);
    m_stf32(m, a + 0x4u, v[1]);
    m_stf32(m, a + 0x8u, v[2]);
    m_stf32(m, a + 0xcu, v[3]);
}

// 3.7: 0x02962bf0 (207 insns): g3d::Skeleton::CalcBillboardMtx(skel, out_mtx, view_mtx, bone_idx, flag)
ACNH_HOT void hle_game_02962bf0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t x22 = (uint32_t)c->x[2];
    int32_t  w3  = (int32_t)(uint32_t)c->x[3];
    uint32_t w20 = (uint32_t)c->x[4];

    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x90ull);
    c->sp = (uint64_t)sp;

    int64_t  x10 = (int64_t)w3;
    int64_t  x11 = (x10 + (x10 << 1)) << 5; // w3 * 0x60
    uint32_t x21 = (uint32_t)(m_ld64(m, x0 + 0x20u) + (uint64_t)(x10 << 6));
    uint32_t bone_res = (uint32_t)(m_ld64(m, x0 + 0x10u) + (uint64_t)x11);
    uint32_t w8  = m_ld32(m, bone_res + 0x34u) & 0x70000u;

    float b0[4], b1[4], b2[4], b3[4];
    float v4[4], v5[4], v7[4], v16[4];
    t51_ld_f4(m, x21 + 0x00u, b0);
    t51_ld_f4(m, x21 + 0x10u, b1);
    t51_ld_f4(m, x21 + 0x20u, b2);
    t51_ld_f4(m, x21 + 0x30u, b3);
    t51_ld_f4(m, x22 + 0x00u, v4);
    t51_ld_f4(m, x22 + 0x10u, v5);
    t51_ld_f4(m, x22 + 0x20u, v7);
    t51_ld_f4(m, x22 + 0x30u, v16);

    float s0[4], s1[4], s2[4], s3[4];
    for (int i = 0; i < 4; i++) {
        s0[i] = fmaf(v7[i], b0[2], fmaf(v5[i], b0[1], v4[i] * b0[0]));
        s1[i] = fmaf(v7[i], b1[2], fmaf(v5[i], b1[1], v4[i] * b1[0]));
        s2[i] = fmaf(v7[i], b2[2], fmaf(v5[i], b2[1], v4[i] * b2[0]));
        s3[i] = v16[i] + fmaf(v7[i], b3[2], fmaf(v5[i], b3[1], v4[i] * b3[0]));
    }
    t51_st_f4(m, sp + 0x00u, s0);
    t51_st_f4(m, sp + 0x10u, s1);
    t51_st_f4(m, sp + 0x20u, s2);
    t51_st_f4(m, sp + 0x30u, s3);

    uint64_t x9_18 = m_ld64(m, x0 + 0x18u) + (uint64_t)x11 + 0x20ull;
    c->x[0] = (uint64_t)w8;
    c->x[1] = (uint64_t)sp;
    c->x[2] = (uint64_t)x22;
    c->x[3] = (uint64_t)x21;
    c->x[4] = x9_18;
    t51_call(c, 0x02963780ull, 0x02962cb8ull);

    // Reload view_mtx (x22) and sp_mtx (sp) after 0x02963780
    float vm0[4], vm1[4], vm2[4], vm3[4];
    float sp0[4], sp1[4], sp2[4], sp3[4];
    t51_ld_f4(m, x22 + 0x00u, vm0);
    t51_ld_f4(m, x22 + 0x10u, vm1);
    t51_ld_f4(m, x22 + 0x20u, vm2);
    t51_ld_f4(m, x22 + 0x30u, vm3);
    t51_ld_f4(m, sp  + 0x00u, sp0);
    t51_ld_f4(m, sp  + 0x10u, sp1);
    t51_ld_f4(m, sp  + 0x20u, sp2);
    t51_ld_f4(m, sp  + 0x30u, sp3);

    float mi0[4], mi1[4], mi2[4], mi3[4];
    t51_inv3x4_neon(vm0, vm1, vm2, vm3, mi0, mi1, mi2, mi3);

    float out0[4], out1[4], out2[4], out3[4];
    for (int i = 0; i < 4; i++) {
        out0[i] = fmaf(mi2[i], sp0[2], fmaf(mi1[i], sp0[1], mi0[i] * sp0[0]));
        out1[i] = fmaf(mi2[i], sp1[2], fmaf(mi1[i], sp1[1], mi0[i] * sp1[0]));
        out2[i] = fmaf(mi2[i], sp2[2], fmaf(mi1[i], sp2[1], mi0[i] * sp2[0]));
        out3[i] = fmaf(mi2[i], sp3[2], fmaf(mi1[i], sp3[1], mi0[i] * sp3[0])) + mi3[i];
    }
    t51_st_f4(m, x19 + 0x00u, out0);
    t51_st_f4(m, x19 + 0x10u, out1);
    t51_st_f4(m, x19 + 0x20u, out2);
    t51_st_f4(m, x19 + 0x30u, out3);

    if ((w20 & 1u) == 0u) {
        float w0[4], w1[4], w2[4], w3v[4];
        t51_ld_f4(m, x21 + 0x00u, w0);
        t51_ld_f4(m, x21 + 0x10u, w1);
        t51_ld_f4(m, x21 + 0x20u, w2);
        t51_ld_f4(m, x21 + 0x30u, w3v);

        float bi0[4], bi1[4], bi2[4], bi3[4];
        t51_inv3x4_neon(w0, w1, w2, w3v, bi0, bi1, bi2, bi3);

        float fin0[4], fin1[4], fin2[4], fin3[4];
        for (int i = 0; i < 4; i++) {
            fin0[i] = fmaf(out2[i], bi0[2], fmaf(out1[i], bi0[1], out0[i] * bi0[0]));
            fin1[i] = fmaf(out2[i], bi1[2], fmaf(out1[i], bi1[1], out0[i] * bi1[0]));
            fin2[i] = fmaf(out2[i], bi2[2], fmaf(out1[i], bi2[1], out0[i] * bi2[0]));
            fin3[i] = out3[i] + fmaf(out2[i], bi3[2], fmaf(out1[i], bi3[1], out0[i] * bi3[0]));
        }
        t51_st_f4(m, x19 + 0x00u, fin0);
        t51_st_f4(m, x19 + 0x10u, fin1);
        t51_st_f4(m, x19 + 0x20u, fin2);
        t51_st_f4(m, x19 + 0x30u, fin3);
    }

    c->sp = saved_sp;
}

// 3.8: 0x02a6b420 (357 insns): agl::pfx::Bloom::drawBlur
ACNH_HOT void hle_game_02a6b420(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x23 = (uint32_t)c->x[0];
    uint64_t x19 = c->x[1];
    uint32_t w2  = (uint32_t)c->x[2];
    int32_t  w22_in = (int32_t)(uint32_t)c->x[3];
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q5 C1 defense-in-depth: Bloom 64x36 mip-2 tail cut (lv >= 1 skipped cleanly!)
    if (__builtin_expect(w22_in >= 1 && acnh_perf_should_trim_bloom_tail(), 0)) {
        return;
    }
#endif
    float    s8  = v_getf32(&c->v[0], 0);

    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x170ull);
    c->sp = (uint64_t)sp;

    uint64_t arr5c8 = m_ld64(m, x23 + 0x5c8u);
    uint32_t cnt5c0 = m_ld32(m, x23 + 0x5c0u);
    uint32_t x26 = (uint32_t)((cnt5c0 > w2)
                                  ? (arr5c8 + (uint64_t)((int64_t)(int32_t)w2 * 0x838ll))
                                  : arr5c8);
    uint32_t x20 = x26 + 0x410u;
    uint32_t x21 = x26 + 0x4f0u;

    c->x[0] = (uint64_t)(sp + 0x70u);
    t51_call(c, 0x029a62e0ull, 0x02a6b484ull);
    m_st16(m, sp + 0x70u, 0u);
    m_st32(m, sp + 0x74u, m_ld32(m, sp + 0x74u) & 0xfffffffeu);
    c->x[0] = (uint64_t)(sp + 0x70u);
    c->x[1] = x19;
    t51_call_hle(c, hle_game_029a6380, 0x029a6380ull, 0x02a6b4a0ull);

    int64_t x8_s = (int64_t)w22_in;
    int64_t x25_s = x8_s + 1ll;
    uint32_t mip_lvl;
    if ((m_ld8(m, x23 + 0x7e0u) & 0x40u) == 0u) {
        uint32_t x22_a = x26 + 0x3e8u;
        c->x[0] = (uint64_t)x20;
        c->x[1] = m_ld64(m, (uint32_t)((int64_t)x22_a + (x8_s << 3)));
        t51_call(c, 0x029d9c00ull, 0x02a6b4c0ull);

        c->x[0] = (uint64_t)x21;
        c->x[1] = m_ld64(m, (uint32_t)((int64_t)x22_a + (x25_s << 3)));
        c->x[2] = (uint64_t)m_ld8(m, x26 + 0x5c6u);
        c->x[3] = (uint64_t)m_ld16(m, x26 + 0x5c4u);
        t51_call_hle(c, hle_game_01667160, 0x01667160ull, 0x02a6b4d4ull);
        mip_lvl = (uint32_t)m_ld8(m, x26 + 0x5c6u);
    } else {
        float f_mip = (float)w22_in;
        m_stf32(m, x26 + 0x4ccu, f_mip);
        m_stf32(m, x26 + 0x4c8u, f_mip);
        m_st32(m,  x26 + 0x4d0u, 0u);
        t51_atomic_or32(c, x26 + 0x4e4u, 8u);
        mip_lvl = (uint32_t)m_ld8(m, x26 + 0x5c6u);
        if ((uint32_t)x25_s != mip_lvl) {
            t51_atomic_or32(c, x26 + 0x5c0u, 1u);
            m_st8(m, x26 + 0x5c6u, (uint8_t)x25_s);
            mip_lvl = (uint32_t)x25_s;
        }
    }

    uint32_t w_mip = ((uint32_t)m_ld16(m, x26 + 0x528u)) >> (mip_lvl & 31u);
    if ((int32_t)w_mip <= 1) w_mip = 1u;
    float s10 = (float)w_mip;
    m_st64(m, sp + 0x18u, (uint64_t)x25_s);

    uint32_t x28 = x26 + 0x4f8u;
    c->x[0] = (uint64_t)x28;
    t51_call(c, 0x029d7880ull, 0x02a6b550ull);
    int32_t min_h = (int32_t)(uint32_t)c->x[0];
    int32_t h_mip = (int32_t)(((uint32_t)m_ld16(m, x26 + 0x52au)) >> (mip_lvl & 31u));
    uint32_t h_clamped = (uint32_t)((min_h > h_mip) ? min_h : h_mip);
    float s9 = (float)h_clamped;

    uint32_t x27 = x26 + 0x380u;
    m_stf32(m, x26 + 0x388u, s10);
    m_st64(m,  x26 + 0x390u, 0ull);
    m_stf32(m, x26 + 0x38cu, s9);
    m_stf32(m, x26 + 0x398u, s10);
    m_stf32(m, x26 + 0x39cu, s9);

    t51_call_029a6140(c, (uint64_t)x27, x19, 0x02a6b588ull);

    c->x[0] = (uint64_t)(sp + 0x48u);
    c->x[1] = (uint64_t)x27;
    t51_call(c, 0x029a9880ull, 0x02a6b594ull);

    c->x[0] = (uint64_t)(sp + 0x48u);
    c->x[1] = x19;
    c->x[2] = (uint64_t)x27;
    t51_call_hle(c, hle_game_029a9960, 0x029a9960ull, 0x02a6b5a4ull);

    c->x[0] = m_ld64(m, m_ldp32(m, 0x04319bb8u));
    c->x[1] = x19;
    c->x[2] = 0ull;
    t51_call(c, 0x029cff40ull, 0x02a6b5bcull);

    uint32_t sh_mgr_ptr = m_ldp32(m, 0x042e8c28u);
    uint64_t sh_mgr = m_ld64(m, sh_mgr_ptr);
    uint64_t sh_arr = m_ld64(m, (uint32_t)sh_mgr + 0x10u);
    uint64_t sh_200 = m_ld64(m, (uint32_t)sh_arr + 0x200u);
    uint64_t sh_sub = m_ld64(m, (uint32_t)sh_200 + 8u);
    uint64_t prog0  = m_ld64(m, (uint32_t)sh_sub + 0x28u);

    c->x[0] = prog0;
    c->x[1] = x19;
    t51_call(c, 0x029d4d90ull, 0x02a6b5e4ull);
    // Pass return value c->x[0] directly into 0x02a6a770!
    c->x[1] = x19;
    c->x[2] = prog0;
    c->x[3] = (uint64_t)x20;
    t51_call(c, 0x02a6a770ull, 0x02a6b5f4ull);

    m_st64(m, sp + 0x30u, (uint64_t)x21);
    c->x[0] = (uint64_t)x21;
    c->x[1] = x19;
    t51_call(c, 0x029d1360ull, 0x02a6b604ull);

    sh_mgr = m_ld64(m, sh_mgr_ptr);
    uint64_t x25_sh = 0ull;
    if (m_ld32(m, (uint32_t)sh_mgr + 8u) >= 0x40u) {
        x25_sh = m_ld64(m, m_ldp32(m, (uint32_t)sh_mgr + 0x10u) + 0x1f8u);
    }

    uint32_t x22_pool = x26 + 0x808u;
    uint64_t ss_vt = m_ld64(m, 0x042d0668u) + 0x10ull;
    m_st64(m, sp + 0x38u, ss_vt);
    m_st64(m, sp + 0x40u, 0x0399a012ull);
    m_st32(m, sp + 0x00u, 0u);
    m_st8(m,  sp + 0x08u, 1u);

    c->x[0] = (uint64_t)x22_pool;
    c->x[1] = x19;
    c->x[2] = (uint64_t)(sp + 0x38u);
    c->x[3] = 0x1aull;
    c->x[4] = (uint64_t)t51_fcvtzu_u32(s10);
    c->x[5] = (uint64_t)t51_fcvtzu_u32(s9);
    c->x[6] = 1ull;
    c->x[7] = 0ull;
    float inv_w = 1.0f / s10;
    t51_call(c, 0x02a48800ull, 0x02a6b674ull);
    uint64_t tmp_tex = c->x[0];

    c->x[0] = (uint64_t)x20;
    c->x[1] = (uint64_t)x28;
    t51_call(c, 0x029d9c00ull, 0x02a6b684ull);

    m_st64(m, sp + 0x20u, (uint64_t)x22_pool);
    m_st64(m, sp + 0x28u, (uint64_t)x28);

    uint32_t w2_bind;
    if ((m_ld8(m, x23 + 0x7e0u) & 0x40u) == 0u) {
        w2_bind = (uint32_t)m_ld8(m, x26 + 0x5c6u);
    } else {
        float f_next = (float)(int32_t)m_ld32(m, sp + 0x18u);
        m_stf32(m, x26 + 0x4c8u, f_next);
        m_stf32(m, x26 + 0x4ccu, f_next);
        m_st32(m,  x26 + 0x4d0u, 0u);
        t51_atomic_or32(c, x26 + 0x4e4u, 8u);
        if (m_ld8(m, x26 + 0x5c6u) != 0u) {
            t51_atomic_or32(c, x26 + 0x5c0u, 1u);
            m_st8(m, x26 + 0x5c6u, 0u);
        }
        w2_bind = 0u;
    }

    float inv_h = 1.0f / s9;
    c->x[0] = m_ld64(m, sp + 0x30u);
    c->x[1] = tmp_tex;
    c->x[2] = (uint64_t)w2_bind;
    c->x[3] = (uint64_t)m_ld16(m, x26 + 0x5c4u);
    t51_call_hle(c, hle_game_01667160, 0x01667160ull, 0x02a6b704ull);

    t51_call_029a6140(c, (uint64_t)x27, x19, 0x02a6b710ull);

    c->x[0] = m_ld64(m, m_ldp32(m, 0x04319bb8u));
    c->x[1] = x19;
    c->x[2] = 0ull;
    t51_call(c, 0x029cff40ull, 0x02a6b728ull);

    // Horizontal blur pass
    uint32_t prog_h = m_ldp32(m, m_ldp32(m, (uint32_t)x25_sh + 8u) + 0x18u);
    c->x[0] = (uint64_t)prog_h;
    c->x[1] = x19;
    t51_call(c, 0x029d4d90ull, 0x02a6b73cull);

    m_st64(m,  sp + 0x3cu, 0ull);
    m_st32(m,  sp + 0x44u, 0u);
    m_stf32(m, sp + 0x38u, inv_w * s8);
    t51_agl_shader_sync(c, prog_h, 0x02a6b774ull, 0x02a6b7b0ull);
    {
        uint32_t u_cnt = m_ld32(m, prog_h + 0x30u);
        uint64_t u_arr = m_ld64(m, prog_h + 0x38u);
        uint64_t u_loc = (u_cnt > 6u) ? (u_arr + 0x90ull) : u_arr;
        c->x[0] = u_loc;
        if (m_ld32(m, (uint32_t)u_loc) != 0xffffffffu) {
            c->x[1] = x19;
            c->x[2] = 4ull;
            c->x[3] = (uint64_t)(sp + 0x38u);
            t51_call(c, 0x029d1e10ull, 0x02a6b7f4ull);
        }
    }
    c->x[1] = x19;
    c->x[2] = (uint64_t)prog_h;
    c->x[3] = (uint64_t)x20;
    t51_call(c, 0x02a6a770ull, 0x02a6b804ull);

    uint64_t rt_va = m_ld64(m, sp + 0x30u);
    c->x[0] = rt_va;
    c->x[1] = x19;
    t51_call(c, 0x029d1360ull, 0x02a6b814ull);

    if ((m_ld8(m, x23 + 0x7e0u) & 0x40u) == 0u) {
        c->x[0] = rt_va;
        c->x[1] = (uint64_t)x20;
        c->x[2] = (uint64_t)m_ld8(m, x26 + 0x5c6u);
        c->x[3] = (uint64_t)m_ld16(m, x26 + 0x5c4u);
        t51_call_hle(c, hle_game_01667160, 0x01667160ull, 0x02a6b830ull);
    } else {
        c->x[0] = rt_va;
        c->x[1] = (uint64_t)x20;
        c->x[2] = m_ld64(m, sp + 0x18u);
        c->x[3] = 0ull;
        t51_call_hle(c, hle_game_01667160, 0x01667160ull, 0x02a6b848ull);
        m_st64(m, x26 + 0x4c8u, 0ull);
        m_st32(m, x26 + 0x4d0u, 0u);
        t51_atomic_or32(c, x26 + 0x4e4u, 8u);
    }

    c->x[0] = (uint64_t)x20;
    c->x[1] = tmp_tex;
    t51_call(c, 0x029d9c00ull, 0x02a6b874ull);

    t51_call_029a6140(c, (uint64_t)x27, x19, 0x02a6b880ull);

    c->x[0] = m_ld64(m, m_ldp32(m, 0x04319bb8u));
    c->x[1] = x19;
    c->x[2] = 0ull;
    t51_call(c, 0x029cff40ull, 0x02a6b898ull);

    // Vertical blur pass
    uint32_t prog_v = m_ldp32(m, m_ldp32(m, prog_h + 8u) + 0x28u);
    c->x[0] = (uint64_t)prog_v;
    c->x[1] = x19;
    t51_call(c, 0x029d4d90ull, 0x02a6b8acull);

    m_st32(m,  sp + 0x38u, 0u);
    m_st64(m,  sp + 0x40u, 0ull);
    m_stf32(m, sp + 0x3cu, inv_h * s8);
    t51_agl_shader_sync(c, prog_v, 0x02a6b8e8ull, 0x02a6b924ull);
    uint64_t restore_tex = m_ld64(m, sp + 0x28u);
    {
        uint32_t u_cnt = m_ld32(m, prog_v + 0x30u);
        uint64_t u_arr = m_ld64(m, prog_v + 0x38u);
        uint64_t u_loc = (u_cnt > 6u) ? (u_arr + 0x90ull) : u_arr;
        c->x[0] = u_loc;
        if (m_ld32(m, (uint32_t)u_loc) != 0xffffffffu) {
            c->x[1] = x19;
            c->x[2] = 4ull;
            c->x[3] = (uint64_t)(sp + 0x38u);
            t51_call(c, 0x029d1e10ull, 0x02a6b968ull);
        }
    }

    c->x[1] = x19;
    c->x[2] = (uint64_t)prog_v;
    c->x[3] = (uint64_t)x20;
    t51_call(c, 0x02a6a770ull, 0x02a6b978ull);

    c->x[0] = m_ld64(m, sp + 0x30u);
    c->x[1] = x19;
    t51_call(c, 0x029d1360ull, 0x02a6b984ull);

    c->x[0] = (uint64_t)x20;
    c->x[1] = restore_tex;
    t51_call(c, 0x029d9c00ull, 0x02a6b990ull);

    c->x[0] = m_ld64(m, sp + 0x20u);
    c->x[1] = tmp_tex;
    t51_call(c, 0x02a488b0ull, 0x02a6b99cull);

    c->sp = saved_sp;
}

// 3.9: 0x0171e180 (431 insns): FieldShadowWaterPass::draw(self, view_idx, cmd_ctx, draw_info, scene)
ACNH_HOT void hle_game_0171e180(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t w21 = (uint32_t)c->x[1];
    uint64_t x19 = c->x[2];
    uint32_t x24 = (uint32_t)c->x[3];
    uint64_t x27 = c->x[4];

    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x3a0ull);
    uint32_t x29      = sp + 0x390u;
    c->sp = (uint64_t)sp;

    m_st32(m, x29 - 0x64u, w21);
    uint32_t x23 = m_ldp32(m, m_ldp32(m, x20 + 0x280u) + 8u);
    uint32_t x22_ptr = m_ldp32(m, 0x042d0780u);
    c->x[0] = m_ld64(m, x22_ptr);
    t51_call(c, 0x01795fb0ull, 0x0171e1d8ull);
    m_st64(m, sp + 0x18u, (uint64_t)x23);

    uint32_t p_sub = ((c->x[0] & 1ull) != 0ull) ? (x23 + 0xbe0u) : (x23 + 0xc10u);
    uint64_t fn_f0 = m_ld64(m, m_ldp32(m, p_sub) + 0xf0u);
    c->x[0] = (uint64_t)p_sub;
    t51_call(c, fn_f0, 0x0171e1fcull);
    (void)m_ld32(m, (uint32_t)c->x[0]);

    c->x[0] = m_ld64(m, x22_ptr);
    c->x[1] = (uint64_t)w21;
    t51_call(c, 0x01795aa0ull, 0x0171e210ull);
    uint32_t x25 = m_ldp32(m, (uint32_t)c->x[0] + 0x7e0u);

    uint32_t tw = (uint32_t)m_ld16(m, x25 + 0x30u);
    if (tw <= 1u) tw = 1u;
    float s9 = (float)tw;

    c->x[0] = (uint64_t)x25;
    t51_call(c, 0x029d7880ull, 0x0171e22cull);
    int32_t min_h = (int32_t)(uint32_t)c->x[0];
    int32_t th    = (int32_t)(uint32_t)m_ld16(m, x25 + 0x32u);
    float s8 = (float)(uint32_t)((min_h > th) ? min_h : th);

    uint64_t tmp_pool = m_ld64(m, m_ldp32(m, 0x042e70c0u));
    c->x[0] = (uint64_t)(sp + 0x1b8u);
    c->x[1] = 0x03946da2ull;
    c->x[2] = (uint64_t)w21;
    t51_call(c, 0x010568c0ull, 0x0171e25cull);

    m_st8(m,  sp + 0x10u, 0u);
    m_st8(m,  sp + 0x08u, 1u);
    m_st32(m, sp + 0x00u, 0u);
    c->x[0] = tmp_pool;
    c->x[1] = x19;
    c->x[2] = (uint64_t)(sp + 0x1b8u);
    c->x[3] = 9ull;
    c->x[4] = (uint64_t)t51_fcvtzu_u32(s9);
    c->x[5] = (uint64_t)t51_fcvtzu_u32(s8);
    c->x[6] = 1ull;
    c->x[7] = 0ull;
    t51_call(c, 0x02a08280ull, 0x0171e290ull);
    uint64_t x26 = c->x[0];

    uint32_t wm = m_ldp32(m, x22_ptr);
    uint32_t w50 = m_ldp32(m, wm + 0x50u) + 0x38u;
    int32_t  vi  = (int32_t)m_ld32(m, x29 - 0x64u);
    uint32_t slot_va = ((uint32_t)vi < 2u) ? (w50 + (uint32_t)((int64_t)vi * 0x348ll)) : w50;
    uint64_t x23_rt  = m_ld64(m, m_ldp32(m, slot_va + 0x108u) + 0x290u);
    uint64_t draw_arg = m_ld64(m, x24 + 0x3468u);

    uint32_t fb0 = x29 - 0xe0u;
    c->x[0] = (uint64_t)fb0;
    t51_call(c, 0x029d01d0ull, 0x0171e2c8ull);

    uint32_t x21_vec = m_ldp32(m, 0x042d1748u);
    m_stf32(m, x29 - 0xd8u, s9);
    m_stf32(m, x29 - 0xd4u, s8);
    m_st32(m,  x29 - 0xd0u, m_ld32(m, x21_vec));
    m_st32(m,  x29 - 0xccu, m_ld32(m, x21_vec + 4u));
    m_stf32(m, x29 - 0xc8u, s9);
    m_stf32(m, x29 - 0xc4u, s8);

    c->x[0] = (uint64_t)(sp + 0x1b8u);
    t51_call(c, 0x029d1000ull, 0x0171e2e8ull);

    c->x[0] = (uint64_t)(sp + 0x1b8u);
    c->x[1] = x26;
    c->x[2] = (uint64_t)m_ld8(m, sp + 0x28eu);
    c->x[3] = (uint64_t)m_ld16(m, sp + 0x28cu);
    t51_call_hle(c, hle_game_01667160, 0x01667160ull, 0x0171e2fcull);

    uint32_t depth_rt = sp + 0xc0u;
    c->x[0] = (uint64_t)depth_rt;
    t51_call(c, 0x029d1180ull, 0x0171e308ull);

    c->x[0] = (uint64_t)depth_rt;
    c->x[1] = (uint64_t)x25;
    c->x[2] = (uint64_t)m_ld8(m, sp + 0x196u);
    c->x[3] = (uint64_t)m_ld16(m, sp + 0x194u);
    t51_call_hle(c, hle_game_016636f0, 0x016636f0ull, 0x0171e31cull);

    c->x[0] = (uint64_t)fb0;
    t51_call(c, 0x029d0290ull, 0x0171e324ull);

    m_st64(m, x29 - 0x80u, (uint64_t)depth_rt);
    m_st64(m, x29 - 0xc0u, (uint64_t)(sp + 0x1b8u));
    t51_call_029a6140(c, (uint64_t)fb0, x19, 0x0171e33cull);

    c->x[0] = (uint64_t)(sp + 0x98u);
    c->x[1] = (uint64_t)fb0;
    t51_call(c, 0x029a9880ull, 0x0171e348ull);

    c->x[0] = (uint64_t)(sp + 0x98u);
    c->x[1] = x19;
    c->x[2] = (uint64_t)fb0;
    t51_call_hle(c, hle_game_029a9960, 0x029a9960ull, 0x0171e358ull);

    m_st64(m, sp + 0x20u, 0ull);
    m_st64(m, sp + 0x28u, 0ull);
    memset(&c->v[0], 0, sizeof(c->v[0]));
    c->x[0] = (uint64_t)fb0;
    c->x[1] = x19;
    c->x[2] = 0ull;
    c->x[3] = 1ull;
    c->x[4] = (uint64_t)(sp + 0x20u);
    c->x[5] = 0ull;
    c->x[6] = (uint64_t)(sp + 0x98u);
    c->x[7] = 1ull;
    t51_call(c, 0x029d0c00ull, 0x0171e384ull);

    c->x[0] = (uint64_t)(sp + 0x20u);
    t51_call(c, 0x029a62e0ull, 0x0171e38cull);
    m_st16(m, sp + 0x20u, 1u);
    m_st32(m, sp + 0x24u, m_ld32(m, sp + 0x24u) | 1u);
    m_st32(m, sp + 0x3cu, (m_ld32(m, sp + 0x3cu) & 0xfffffff0u) | 1u);
    c->x[0] = (uint64_t)(sp + 0x20u);
    c->x[1] = x19;
    t51_call_hle(c, hle_game_029a6380, 0x029a6380ull, 0x0171e3b8ull);

    c->x[0] = x27;
    c->x[1] = x19;
    c->x[2] = draw_arg;
    c->x[3] = 0x18ull;
    c->x[4] = 0ull;
    c->x[5] = 0ull;
    c->x[6] = 0ull;
    t51_call(c, 0x02b08d40ull, 0x0171e3d8ull);

    c->x[0] = (uint64_t)fb0;
    c->x[1] = x19;
    t51_call(c, 0x029d0330ull, 0x0171e3e4ull);

    m_st64(m, depth_rt, m_ld64(m, 0x042e70c8u) + 0x10ull);
    c->x[0] = (uint64_t)(depth_rt + 0x58u);
    t51_call(c, 0x029cc130ull, 0x0171e400ull);

    uint64_t rt_vt_base = m_ld64(m, 0x042e70d0u);
    uint32_t col_rt = sp + 0x1b8u;
    m_st64(m, col_rt, rt_vt_base + 0x10ull);
    c->x[0] = (uint64_t)(col_rt + 0x58u);
    t51_call(c, 0x029cc130ull, 0x0171e418ull);

    c->x[0] = (uint64_t)fb0;
    t51_call(c, 0x029d0250ull, 0x0171e420ull);

    if (x23_rt != 0ull) {
        uint32_t fb1 = sp + 0x20u;
        c->x[0] = (uint64_t)fb1;
        t51_call(c, 0x029d01d0ull, 0x0171e42cull);

        uint32_t rw = (uint32_t)m_ld16(m, (uint32_t)x23_rt + 0x30u);
        if (rw <= 1u) rw = 1u;
        float s10 = (float)rw;

        c->x[0] = x23_rt;
        t51_call(c, 0x029d7880ull, 0x0171e444ull);
        int32_t mh2 = (int32_t)(uint32_t)c->x[0];
        int32_t rh  = (int32_t)(uint32_t)m_ld16(m, (uint32_t)x23_rt + 0x32u);
        float s0_h  = (float)(uint32_t)((mh2 > rh) ? mh2 : rh);

        m_st32(m,  sp + 0x30u, m_ld32(m, x21_vec));
        m_st32(m,  sp + 0x34u, m_ld32(m, x21_vec + 4u));
        m_stf32(m, sp + 0x28u, s10);
        m_stf32(m, sp + 0x2cu, s0_h);
        m_stf32(m, sp + 0x38u, s10);
        m_stf32(m, sp + 0x3cu, s0_h);

        c->x[0] = (uint64_t)col_rt;
        t51_call(c, 0x029d1000ull, 0x0171e46cull);

        c->x[0] = (uint64_t)col_rt;
        c->x[1] = x23_rt;
        c->x[2] = 0ull;
        c->x[3] = 1ull;
        t51_call_hle(c, hle_game_01667160, 0x01667160ull, 0x0171e480ull);

        c->x[0] = (uint64_t)fb1;
        t51_call(c, 0x029d0290ull, 0x0171e488ull);

        m_st64(m, sp + 0x40u, (uint64_t)col_rt);
        t51_call_029a6140(c, (uint64_t)fb1, x19, 0x0171e498ull);

        c->x[0] = (uint64_t)fb0;
        c->x[1] = (uint64_t)fb1;
        t51_call(c, 0x029a9880ull, 0x0171e4a4ull);

        c->x[0] = (uint64_t)fb0;
        c->x[1] = x19;
        c->x[2] = (uint64_t)fb1;
        t51_call_hle(c, hle_game_029a9960, 0x029a9960ull, 0x0171e4b4ull);

        m_st64(m, sp + 0xc0u, 0ull);
        m_st64(m, sp + 0xc8u, 0ull);
        memset(&c->v[0], 0, sizeof(c->v[0]));
        c->x[0] = (uint64_t)fb1;
        c->x[1] = x19;
        c->x[2] = 0ull;
        c->x[3] = 1ull;
        c->x[4] = (uint64_t)(sp + 0xc0u);
        c->x[5] = 0ull;
        c->x[6] = (uint64_t)fb0;
        c->x[7] = 1ull;
        t51_call(c, 0x029d0c00ull, 0x0171e4e4ull);

        uint32_t wm2 = m_ldp32(m, m_ldp32(m, 0x042d0780u));
        uint32_t s38 = m_ldp32(m, m_ldp32(m, wm2 + 0x40u) + 0x38u);
        uint64_t prog = 0ull;
        if (m_ld32(m, s38) >= 0x1cu) {
            prog = m_ld64(m, m_ldp32(m, s38 + 8u) + 0xd8u);
        }

        c->x[0] = prog;
        c->x[1] = x19;
        t51_call(c, 0x029d4d90ull, 0x0171e520ull);

        c->x[0] = (uint64_t)(x20 + 0x610u);
        c->x[1] = x19;
        t51_call_hle(c, hle_game_029a6380, 0x029a6380ull, 0x0171e52cull);

        uint32_t samp = sp + 0xc0u;
        c->x[0] = (uint64_t)samp;
        t51_call(c, 0x029d9af0ull, 0x0171e534ull);

        c->x[0] = (uint64_t)samp;
        c->x[1] = x26;
        t51_call(c, 0x029d9c00ull, 0x0171e540ull);

        m_st16(m, sp + 0x184u, 0u);
        m_st8(m,  sp + 0x186u, 0u);
        t51_atomic_or32(c, samp + 0xd4u, 4u);
        m_st16(m, sp + 0x187u, 0x0707u);
        m_st8(m,  sp + 0x189u, 7u);
        t51_atomic_or32(c, samp + 0xd4u, 2u);

        uint32_t ubo = x20 + 0xc68u;
        float inv_s9 = 1.0f / s9;
        uint64_t ubo_v20;

        // Uniform 0: 1.0f / s9
        uint64_t ubo_id = m_ld64(m, x20 + 0xc78u);
        ubo_v20 = m_ld64(m, m_ldp32(m, ubo) + 0x20u);
        c->x[0] = (uint64_t)ubo;
        t51_call(c, ubo_v20, 0x0171e5acull);
        ubo_v20 = m_ld64(m, m_ldp32(m, ubo) + 0x20u);
        c->x[0] = (uint64_t)ubo;
        t51_call(c, ubo_v20, 0x0171e5bcull);
        m_stf32(m, sp + 0x98u, inv_s9);
        c->x[0] = (uint64_t)ubo;
        c->x[1] = ubo_id;
        c->x[2] = 0ull;
        c->x[3] = (uint64_t)(sp + 0x98u);
        c->x[4] = 0ull;
        c->x[5] = 1ull;
        t51_call_hle(c, hle_game_029daa30, 0x029daa30ull, 0x0171e5dcull);

        // Uniform 1: 1.0f / s8
        float inv_s8 = 1.0f / s8;
        ubo_id = m_ld64(m, x20 + 0xc78u);
        ubo_v20 = m_ld64(m, m_ldp32(m, ubo) + 0x20u);
        c->x[0] = (uint64_t)ubo;
        t51_call(c, ubo_v20, 0x0171e5f4ull);
        ubo_v20 = m_ld64(m, m_ldp32(m, ubo) + 0x20u);
        c->x[0] = (uint64_t)ubo;
        t51_call(c, ubo_v20, 0x0171e604ull);
        m_stf32(m, sp + 0x98u, inv_s8);
        c->x[0] = (uint64_t)ubo;
        c->x[1] = ubo_id;
        c->x[2] = 1ull;
        c->x[3] = (uint64_t)(sp + 0x98u);
        c->x[4] = 0ull;
        c->x[5] = 1ull;
        t51_call_hle(c, hle_game_029daa30, 0x029daa30ull, 0x0171e624ull);

        // Uniform 5: param from [sp+0x18]+0x248
        uint32_t p248 = (uint32_t)m_ld64(m, sp + 0x18u) + 0x248u;
        c->x[0] = (uint64_t)p248;
        t51_call(c, m_ld64(m, m_ldp32(m, p248) + 0xf0u), 0x0171e638ull);
        uint32_t w21_p = m_ld32(m, (uint32_t)c->x[0]);
        ubo_id = m_ld64(m, x20 + 0xc78u);
        ubo_v20 = m_ld64(m, m_ldp32(m, ubo) + 0x20u);
        c->x[0] = (uint64_t)ubo;
        t51_call(c, ubo_v20, 0x0171e650ull);
        ubo_v20 = m_ld64(m, m_ldp32(m, ubo) + 0x20u);
        c->x[0] = (uint64_t)ubo;
        t51_call(c, ubo_v20, 0x0171e660ull);
        m_st32(m, sp + 0x98u, w21_p);
        c->x[0] = (uint64_t)ubo;
        c->x[1] = ubo_id;
        c->x[2] = 5ull;
        c->x[3] = (uint64_t)(sp + 0x98u);
        c->x[4] = 0ull;
        c->x[5] = 1ull;
        t51_call_hle(c, hle_game_029daa30, 0x029daa30ull, 0x0171e680ull);

        // Uniform 6: { 1.0f, 1.0f }
        m_st64(m, sp + 0x98u, 0x3f8000003f800000ull);
        ubo_id = m_ld64(m, x20 + 0xc78u);
        ubo_v20 = m_ld64(m, m_ldp32(m, ubo) + 0x20u);
        c->x[0] = (uint64_t)ubo;
        t51_call(c, ubo_v20, 0x0171e69cull);
        ubo_v20 = m_ld64(m, m_ldp32(m, ubo) + 0x20u);
        c->x[0] = (uint64_t)ubo;
        t51_call(c, ubo_v20, 0x0171e6acull);
        c->x[0] = (uint64_t)ubo;
        c->x[1] = ubo_id;
        c->x[2] = 6ull;
        c->x[3] = (uint64_t)(sp + 0x98u);
        c->x[4] = 0ull;
        c->x[5] = 1ull;
        t51_call_hle(c, hle_game_029daa30, 0x029daa30ull, 0x0171e6c8ull);

        c->x[0] = prog;
        c->x[1] = x19;
        c->x[2] = 0ull;
        c->x[3] = (uint64_t)ubo;
        c->x[4] = 0ull;
        t51_call(c, 0x01660eb0ull, 0x0171e6e0ull);

        t51_agl_shader_sync(c, (uint32_t)prog, 0x0171e708ull, 0x0171e744ull);

        c->x[0] = (uint64_t)samp;
        c->x[1] = x19;
        c->x[2] = m_ld64(m, (uint32_t)prog + 0x68u);
        c->x[3] = 0xffffffffull;
        c->x[4] = 0ull;
        t51_call_hle(c, hle_game_029d9dc0, 0x029d9dc0ull, 0x0171e774ull);

        c->x[0] = (uint64_t)(x20 + 0x3d0u);
        c->x[1] = x19;
        t51_call(c, 0x029db560ull, 0x0171e780ull);

        uint32_t idx_cnt = m_ld32(m, x20 + 0x5d8u);
        if (idx_cnt != 0u) {
            uint32_t prim_t = m_ld32(m, x20 + 0x5bcu);
            uint64_t nvn_cb = m_ld64(m, (uint32_t)x19 + 0xc0u);
            uint64_t fn_buf = m_ld64(m, m_ldp32(m, 0x042e7890u));
            c->x[0] = (uint64_t)(x20 + 0x5e0u);
            t51_call(c, fn_buf, 0x0171e7a4ull);
            uint64_t gpu_va = c->x[0];

            uint32_t idx_t  = m_ld32(m, x20 + 0x5b8u);
            uint64_t fn_drw = m_ld64(m, m_ldp32(m, 0x042e7898u));
            c->x[0] = nvn_cb;
            c->x[1] = (uint64_t)prim_t;
            c->x[2] = (uint64_t)idx_t;
            c->x[3] = (uint64_t)idx_cnt;
            c->x[4] = gpu_va;
            t51_call(c, fn_drw, 0x0171e7c8ull);
        }

        c->x[0] = (uint64_t)fb1;
        c->x[1] = x19;
        t51_call(c, 0x029d0330ull, 0x0171e7d4ull);

        c->x[0] = (uint64_t)(samp + 0xdau);
        t51_call(c, 0x029cc640ull, 0x0171e7dcull);

        c->x[0] = (uint64_t)(samp + 0x50u);
        t51_call(c, 0x029cc130ull, 0x0171e7e4ull);

        m_st64(m, col_rt, rt_vt_base + 0x10ull);
        c->x[0] = (uint64_t)(col_rt + 0x58u);
        t51_call(c, 0x029cc130ull, 0x0171e7f8ull);

        c->x[0] = (uint64_t)fb1;
        t51_call(c, 0x029d0250ull, 0x0171e800ull);
    }

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042e70c0u));
    c->x[1] = x26;
    t51_call(c, 0x02a08b80ull, 0x0171e814ull);

    c->sp = saved_sp;
}

// ============================================================================
// Group 4 — Wave N (Arch 1 Cuts A3 & A5): PostCalc, AAL, SceneMgr::draw, procReset_
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE
// ============================================================================
// Wave Q8 Eng 6 / E8 / R6 Rank 3: Dedicated Priority-15 Core-2 Background Audio/XLink
// Worker (`AcnhAudBgC2`, Core 2 WIIU_CORE_IO, Cafe OS priority 15, boosted to 13 on
// blocking join after fast-spin miss).
//
// Thread-safety & priority-ladder verification (Core 2 WIIU_CORE_IO prio 15):
//   - Core 2 Cafe OS ladder: ACNHAudrenC2=8, ACNHAudoutC2=9, guest aal=12,
//     AcnhPresent/AcnhMsC2=13, SeadWorkerC2/AcnhRndSmp2=14,
//     **AcnhAudBgC2=15** (strictly below Audren=8/9, aal=12, Present/MsC2=13,
//     SeadWorkerC2/RndSmp2=14; beats AppJobW=16, DoubutsugoC2=17 and unpinned 18..27).
//     NEVER contends with Core 0's AcnhGx2Owner (10) or ActorCalcSub1/SeadWorker1/UIJob1 (15)!
//   - Zero GX2 calls (XLink 0x0265dd50, AAL 0x02c4f800, SoundMgr 0x02055e70); shares
//     Core 2's 512 KiB L2 directly with guest aal & ACNHAudrenC2.
//   - All aal::System::calc / AppJobMgr / Doubutsugo waits use blocking Horizon mutexes/
//     events (svcArbitrateLock / LightEvent, ZERO spin), so prio-12 aal never livelocks
//     against prio-16 AcnhAudBgC2, and w->kt.host remains NULL so kernel.c PI never
//     demotes AcnhAudBgC2 to worker_prio_to_wiiu(52)=24.
//   - `ex_pad[256]` immediately after `KThread kt` matches kernel.c KThreadEx tail
//     (fixes PPC32 OOB corruption into dcache / 4x KERN_DEAD_LOCK_OWNER).
//   - Zero idle spin (sleeps immediately on WiiuCond when queue empty).
//   - Entire T51AudBgC2 struct (KThread + ex_pad + 4 KiB worker dcache + 2-slot FIFO)
//     is dynamically allocated in MEM2 (wiiu_mem2_alloc) and host stack (64 KiB)
//     by wiiu_thread_create -> <= 16 B static BSS!
//   - 2-slot strict FIFO queue lets AppSys::PostCalc (0x01096ba0) submit Phase 1
//     {XLink (0x0265dd50) + AAL (0x02c4f800)} and AppSys::PostUICalc (0x01096da0)
//     enqueue Phase 2 {SoundMgr::calc (0x02055e70)} WITHOUT blocking Core 1!
//   - Joined cleanly at AppSys::FrameStart (0x01096700) BEFORE 0x010d1f20, plus on
//     any sync fallback / scene transition / suspend.
// ============================================================================
#define T51_AUDBG_GUEST_STACK (64u * 1024u)
#define T51_AUDBG_GUEST_TLS   (4u * 1024u)

enum {
    T51_AUDBG_JOB_XLINK_AAL = 1u,
    T51_AUDBG_JOB_SOUNDMGR  = 2u,
};

typedef struct T51AudBgJob {
    uint64_t arg0;
    uint64_t arg1;
    uint64_t caller_heap;
    uint64_t caller_fpcr;
    uint8_t  kind;
    uint8_t  flag0;
    uint8_t  flag1;
    uint8_t  flag2;
} T51AudBgJob;

typedef struct T51AudBgC2 {
    KThread            kt;
    uint8_t            ex_pad[256]; // Matches kernel.c private KThreadEx tail (prevents dcache/KThreadEx OOB!)
    DispatchCacheEntry dcache[DISPATCH_CACHE_WORKER_SIZE];
    WiiuMutex         *mtx;
    WiiuCond          *cv_work;
    WiiuCond          *cv_done;
    WiiuThread        *host;
    uint32_t           guest_stack_base;
    uint32_t           guest_stack_top;
    uint32_t           guest_tls_va;
    const uint8_t     *cached_mem;
    uint64_t           cached_caller_tp;
    uint64_t           cached_caller_sthr;
    uint32_t           cached_tm_slot;
    uint8_t            tls_inited;
    uint8_t            join_waiting;
    volatile uint32_t  shutdown;
    volatile uint32_t  exited;
    uint32_t           head_seq;
    uint32_t           tail_seq;
    uint32_t           done_seq;
    T51AudBgJob        slots[2];
} T51AudBgC2;

_Static_assert(offsetof(T51AudBgC2, ex_pad) == sizeof(KThread),
               "T51AudBgC2.ex_pad must immediately follow KThread");

static T51AudBgC2 *s_t51_audbg               = NULL;
static uint8_t     s_t51_audbg_init_failed   = 0u;
static uint8_t     s_t51_audbg_local_pending = 0u;
static uint16_t    s_t51_sm_last_stage_id    = 0xffffu;
static uint16_t    s_t51_pc_last_stage_id    = 0xffffu;

// Lightweight host condvar for Framework::procReset_ (0x02977f20) waiting on [gf+0x241] != 0
// signaled by Framework::procDrawEnd_ (t28_world_hot.c) right after writing [gf+0x241] = 1.
static WiiuMutex  *s_proc_reset_mtx          = NULL;
static WiiuCond   *s_proc_reset_cv           = NULL;

void t51_signal_proc_reset_ready(void) {
    WiiuMutex *mtx = __atomic_load_n(&s_proc_reset_mtx, __ATOMIC_ACQUIRE);
    WiiuCond  *cv  = __atomic_load_n(&s_proc_reset_cv,  __ATOMIC_ACQUIRE);
    if (__builtin_expect(mtx == NULL || cv == NULL, 0)) {
        return;
    }
    wiiu_mutex_lock(mtx);
    wiiu_cond_broadcast(cv);
    wiiu_mutex_unlock(mtx);
}

static inline int t51_va_in_arena(uint64_t va, uint64_t sz) {
    if (va < (uint64_t)GUEST_LO) return 0;
    uint64_t hi = (g_guest_arena_size > 0u && (uint64_t)GUEST_LO + (uint64_t)g_guest_arena_size < (uint64_t)GUEST_HI)
                      ? ((uint64_t)GUEST_LO + (uint64_t)g_guest_arena_size)
                      : (uint64_t)GUEST_HI;
    return (va <= hi && sz <= hi - va) ? 1 : 0;
}

static inline uint16_t t51_read_cur_stage_id(const uint8_t *m) {
    uint32_t stage_slot = m_ldp32(m, 0x042ffd60u);
    if (!t51_va_in_arena((uint64_t)stage_slot, 2ull)) return 0xffffu;
    return m_ld16(m, stage_slot);
}

// Verified ACNH v1.0.0 non-conflicting AppJobMgr background jobs (zero actor spawn/load/Ares
// and zero XLink/AAL/SoundMgr state access; delegate fn at [[job + 0x10] + 0x10]).
// R6 Rank 6: When allow_ambient_spawn != 0 (used by SoundMgr::calc, NOT XLink), also allow
// 0x010d4df0 (ambient insect/fish spawn — disjoint from SoundMgr::calc), while still
// rejecting 0x020512f0 (SoundUpdate), 0x01096ec0 (PreSceneParalell), and any unknown jobs.
static inline int t51_is_safe_bg_appjob(const uint8_t *m, uint64_t job, int allow_ambient_spawn) {
    if (!t51_va_in_arena(job, 0x98ull)) return 0;
    uint64_t del = m_ld64(m, (uint32_t)job + 0x10u);
    if (!t51_va_in_arena(del, 0x18ull)) return 0;
    uint64_t fn = m_ld64(m, (uint32_t)del + 0x10u);
    if (fn == 0x014db950ull || // ItemLayerCacheUpdate
        fn == 0x0173d820ull || // DynamicLightMgr::postCalc
        fn == 0x017248c0ull || // WaveSimulation::CalcParam
        fn == 0x021a5820ull || // UIChatBalloonSeq
        fn == 0x01715bf0ull || // WaterModelMgr::calcWaveMesh
        fn == 0x01096e70ull) { // FrontFrameCalc (ClockMgr tick)
        return 1;
    }
    if (allow_ambient_spawn && fn == 0x010d4df0ull) { // Ambient insect/fish spawn
        return 1;
    }
    return 0;
}

static int t51_appjobmgr_busy_impl(Cpu *c, int allow_ambient_spawn) {
    const uint8_t *m = c->mem;
    uint32_t jm_slot = m_ldp32(m, 0x042d3c90u);
    if (!t51_va_in_arena((uint64_t)jm_slot, 8ull)) return 1;
    uint64_t jm = m_ld64(m, jm_slot);
    if (!t51_va_in_arena(jm, 0x10ull)) return 1;
    uint64_t pool = m_ld64(m, (uint32_t)jm + 8u);
    if (!t51_va_in_arena(pool, 0x90ull)) return 1;
    uint32_t pool32 = (uint32_t)pool;
    uint32_t nw = m_ld32(m, pool32 + 0x68u);
    if (nw > 16u) return 1;

    // Fast lock-free idle path: 0 queued AND no worker mid-dequeue (0x40) or running (0x80).
    if (m_ld32(m, pool32 + 0x20u) == 0u) {
        int any_active = 0;
        if (nw != 0u) {
            uint64_t warr = m_ld64(m, pool32 + 0x70u);
            if (!t51_va_in_arena(warr, (uint64_t)nw << 3)) return 1;
            for (uint32_t i = 0u; i < nw; i++) {
                uint64_t w = m_ld64(m, (uint32_t)warr + (i << 3));
                if (!t51_va_in_arena(w, 0x110ull)) return 1;
                if ((m_ld8(m, (uint32_t)w + 0x104u) & 0xc0u) != 0u) {
                    any_active = 1;
                    break;
                }
            }
        }
        if (!any_active) return 0;
    }

    // Standard mc::JobPool (vtbl 0x042ce160, sead::CriticalSection at pool+0x80):
    // briefly lock pool+0x80 for an atomic snapshot so non-conflicting background jobs
    // (especially per-frame ItemLayerCacheUpdate) never trigger false sync fallback for
    // XLink::PostCalc & SoundMgr::calc, while keeping busy=1 for actor-spawn/load/Ares/
    // SoundUpdate/PreSceneParalell/unknown jobs or any ambiguity!
    if (m_ld64(m, pool32) != 0x042ce160ull || !t51_va_in_arena(pool, 0xc0ull)) {
        return 1;
    }

    uint64_t saved_x0 = c->x[0];
    c->x[0] = pool + 0x80ull;
    t51_call_hle(c, hle_game_029a25a0, 0x029a25a0ull, 0x031fe95cull);

    int      busy  = 0;
    uint32_t q_cnt = m_ld32(m, pool32 + 0x20u);
    if (q_cnt != 0u) {
        if (q_cnt > 256u) {
            busy = 1;
        } else {
            int64_t  list_off = (int64_t)(int32_t)m_ld32(m, pool32 + 0x24u);
            uint64_t sent     = pool + 0x10ull;
            uint64_t node     = m_ld64(m, pool32 + 0x18u);
            uint32_t visited  = 0u;
            while (node != sent && visited < q_cnt) {
                if (!t51_va_in_arena(node, 0x10ull)) {
                    busy = 1;
                    break;
                }
                uint64_t job = node - (uint64_t)list_off;
                if (!t51_is_safe_bg_appjob(m, job, allow_ambient_spawn)) {
                    busy = 1;
                    break;
                }
                node = m_ld64(m, (uint32_t)node + 8u);
                visited++;
            }
            if (!busy && (node != sent || visited != q_cnt)) {
                busy = 1;
            }
        }
    }

    if (!busy) {
        uint32_t nw_lk = m_ld32(m, pool32 + 0x68u);
        if (nw_lk > 16u) {
            busy = 1;
        } else if (nw_lk != 0u) {
            uint64_t warr = m_ld64(m, pool32 + 0x70u);
            if (!t51_va_in_arena(warr, (uint64_t)nw_lk << 3)) {
                busy = 1;
            } else {
                for (uint32_t i = 0u; i < nw_lk; i++) {
                    uint64_t w = m_ld64(m, (uint32_t)warr + (i << 3));
                    if (!t51_va_in_arena(w, 0x110ull)) {
                        busy = 1;
                        break;
                    }
                    // R6 Rank 6: Under pool+0x80 lock, every queued job was already checked
                    // above and no worker with (wf & 0x80u) == 0 can have dequeued an unchecked
                    // job yet — only treat a worker as running a job when (wf & 0x80u) != 0!
                    uint8_t wf = m_ld8(m, (uint32_t)w + 0x104u);
                    if ((wf & 0x80u) != 0u) {
                        uint64_t wjob = m_ld64(m, (uint32_t)w + 0x108u);
                        if (wjob == 0ull || !t51_is_safe_bg_appjob(m, wjob, allow_ambient_spawn)) {
                            busy = 1;
                            break;
                        }
                    }
                }
            }
        }
    }

    c->x[0] = pool + 0x80ull;
    t51_call_hle(c, hle_game_029a25c0, 0x029a25c0ull, 0x031fe9ecull);
    c->x[0] = saved_x0;
    return busy;
}

static int t51_appjobmgr_busy(Cpu *c) {
    return t51_appjobmgr_busy_impl(c, 0);
}

static int t51_appjobmgr_has_audio_or_scene_job(Cpu *c) {
    return t51_appjobmgr_busy_impl(c, 1);
}

static void t51_audbg_exec_job(T51AudBgC2 *w, const T51AudBgJob *job) {
    Cpu     *c2  = &w->kt.cpu;
    uint8_t *mem = c2->mem;

    // Core 2 exclusively updates its own Cpu & cloned sead::Thread::mCurrentHeap (+0xb0)
    // so Core 1 never touches w->kt.cpu or Core 2 TLS while in-flight (100% TSan race-free!).
    if (w->tls_inited != 0u && job->caller_heap != 0ull) {
        m_st64(mem, w->guest_tls_va + 0x600u + 0xb0u, job->caller_heap);
    }
    c2->sp        = (uint64_t)w->guest_stack_top;
    c2->fpcr      = job->caller_fpcr;
    c2->excl_addr = ~0ull;

    if (job->kind == T51_AUDBG_JOB_XLINK_AAL) {
        if (job->flag1 != 0u) {
            uint64_t saved_sp = c2->sp;
            uint32_t sp       = (uint32_t)(saved_sp - 0x10ull);
            c2->sp            = (uint64_t)sp;
            m_st8(mem, sp, job->flag0);
            c2->x[0] = job->arg0;
            c2->x[1] = (uint64_t)sp;
            t51_call_hle(c2, hle_game_0265dd50, 0x0265dd50ull, 0x01096cf0ull);
            c2->sp = saved_sp;
        }
        if (job->flag2 != 0u) {
            c2->x[0] = job->arg1;
            t51_call_hle(c2, hle_game_02c4f800, 0x02c4f800ull, 0x01096d00ull);
        }
    } else if (job->kind == T51_AUDBG_JOB_SOUNDMGR) {
        uint64_t saved_sp = c2->sp;
        uint32_t sp       = (uint32_t)(saved_sp - 0x10ull);
        c2->sp            = (uint64_t)sp;
        m_st8(mem, sp + 0u, job->flag0);
        m_st8(mem, sp + 1u, job->flag1);
        c2->x[0] = job->arg0;
        c2->x[1] = (uint64_t)sp;
        // Dispatch via rt_dispatch so acnh_perf_hooks' hle_perf_sound_mgr_calc runs!
        t51_call(c2, 0x02055e70ull, 0x01096e24ull);
        c2->sp = saved_sp;
    }
}

static void t51_audbg_thread_loop(T51AudBgC2 *w) {
    for (;;) {
        wiiu_mutex_lock(w->mtx);
        while (w->head_seq == w->tail_seq &&
               __atomic_load_n(&w->shutdown, __ATOMIC_ACQUIRE) == 0u &&
               !t51_rt_unwinding()) {
            wiiu_cond_wait(w->cv_work, w->mtx);
        }
        if (__atomic_load_n(&w->shutdown, __ATOMIC_ACQUIRE) != 0u || t51_rt_unwinding()) {
            wiiu_cond_broadcast(w->cv_done);
            wiiu_mutex_unlock(w->mtx);
            break;
        }
        T51AudBgJob job = w->slots[w->head_seq & 1u];
        w->head_seq++;
        wiiu_mutex_unlock(w->mtx);

        t51_audbg_exec_job(w, &job);

        wiiu_mutex_lock(w->mtx);
        uint32_t next_done = w->done_seq + 1u;
        __atomic_store_n(&w->done_seq, next_done, __ATOMIC_RELEASE);
        if (next_done == w->tail_seq && w->join_waiting != 0u) {
            wiiu_cond_broadcast(w->cv_done);
        }
        wiiu_mutex_unlock(w->mtx);
    }
}

static void t51_audbg_thread_main(void *arg) {
    T51AudBgC2 *w = (T51AudBgC2 *)arg;
#ifdef __WIIU__
    OSSetThreadSpecific(OS_THREAD_SPECIFIC_0, (void *)&w->kt);
#else
    kernel_bind_external_thread((void *)&w->kt);
#endif
    if (setjmp(w->kt.unwind) == 0) {
        w->kt.started = true;
        t51_audbg_thread_loop(w);
    }
    w->kt.started = false;
#ifdef __WIIU__
    OSSetThreadSpecific(OS_THREAD_SPECIFIC_0, NULL);
#else
    kernel_bind_external_thread(NULL);
#endif
    __atomic_store_n(&w->exited, 1u, __ATOMIC_RELEASE);
}

static T51AudBgC2 *t51_audbg_ensure_init(uint8_t *mem) {
    if (__builtin_expect(s_t51_audbg != NULL, 1)) return s_t51_audbg;
    if (s_t51_audbg_init_failed != 0u || mem == NULL) return NULL;

    uint64_t stk_va = hle_try_alloc_guest(T51_AUDBG_GUEST_STACK, 64u * 1024u);
    uint64_t tls_va = hle_try_alloc_guest(T51_AUDBG_GUEST_TLS,   64u * 1024u);
    if (stk_va == 0ull || tls_va == 0ull) {
        s_t51_audbg_init_failed = 1u;
        return NULL;
    }
    memset(mem + (uint32_t)tls_va, 0, T51_AUDBG_GUEST_TLS);

#ifdef __WIIU__
    T51AudBgC2 *w = (T51AudBgC2 *)wiiu_mem2_alloc(sizeof(T51AudBgC2), 64u);
#else
    T51AudBgC2 *w = (T51AudBgC2 *)calloc(1u, sizeof(T51AudBgC2));
#endif
    if (w == NULL) {
        s_t51_audbg_init_failed = 1u;
        return NULL;
    }
    memset(w, 0, sizeof(*w));

    w->mtx     = wiiu_mutex_create();
    w->cv_work = wiiu_cond_create();
    w->cv_done = wiiu_cond_create();
    if (w->mtx == NULL || w->cv_work == NULL || w->cv_done == NULL) {
        s_t51_audbg_init_failed = 1u;
        return NULL;
    }

    w->guest_stack_base = (uint32_t)stk_va;
    w->guest_stack_top  = ((uint32_t)stk_va + T51_AUDBG_GUEST_STACK) & ~15u;
    w->guest_tls_va     = (uint32_t)tls_va;

    w->kt.obj.type      = KOBJ_THREAD;
    w->kt.dcache        = w->dcache;
    w->kt.dcache_mask   = DISPATCH_CACHE_WORKER_MASK;
    w->kt.id            = 0x7f82ull;
    w->kt.core          = 1;
    w->kt.prio          = 52;
    w->kt.boost_prio    = 52;
    w->kt.affinity      = (1ull << 1);
    w->kt.cond          = wiiu_cond_create();
    w->kt.sched_cond    = wiiu_cond_create();
    w->kt.handle        = kernel_new_handle(&w->kt.obj);
    w->kt.tlr           = tls_va;
    w->kt.cpu.mem       = mem;
    w->kt.cpu.thread    = &w->kt;
    w->kt.cpu.tpidrro   = tls_va;
    w->kt.cpu.sp        = (uint64_t)w->guest_stack_top;
    w->kt.cpu.excl_addr = ~0ull;
#if CPU_HAS_INLINE_DCACHE
    {
        CpuDcacheSlot *dslot = cpu_dcache_slot(&w->kt.cpu);
        dslot->dcache        = w->dcache;
        dslot->dcache_mask   = DISPATCH_CACHE_WORKER_MASK;
    }
#endif

    // E8 / R6 Rank 3: Background audio/XLink thread (zero GX2 calls: XLink 0x0265dd50,
    // AAL 0x02c4f800, SoundMgr 0x02055e70) on Core 2 (WIIU_CORE_IO) at Cafe OS priority 15 —
    // strictly below Audren=8/9, aal=12, Present/MsC2=13, Worker2/RndSmp2=14,
    // strictly above AppJobW=16, DoubutsugoC2=17 & unpinned 18..27, never contending with
    // Core 0's AcnhGx2Owner (10) or ActorCalcSub1/SeadWorker1 (15)!
    w->host = wiiu_thread_create("AcnhAudBgC2", t51_audbg_thread_main, w,
                                 64u * 1024u, 15, WIIU_CORE_IO);
    if (w->host == NULL) {
        s_t51_audbg_init_failed = 1u;
        return NULL;
    }

    __atomic_store_n(&s_t51_audbg, w, __ATOMIC_RELEASE);
    return w;
}

static void t51_audbg_sync_tls_idle(T51AudBgC2 *w, uint8_t *mem, KThread *caller_kt,
                                    uint64_t *out_heap) {
    uint32_t tpidrro_va = w->guest_tls_va;
    uint32_t tp_va      = tpidrro_va + 0x200u;
    *out_heap = 0ull;

    if (caller_kt == NULL || caller_kt->cpu.tpidrro == 0ull) return;
    uint64_t caller_tp = m_ld64(mem, (uint32_t)caller_kt->cpu.tpidrro + 0x1f8u);

    if (__builtin_expect(w->tls_inited != 0u &&
                         w->cached_mem == mem &&
                         w->cached_caller_tp == caller_tp &&
                         w->cached_tm_slot < 32u, 1)) {
        uint64_t cur_sthr = m_ld64(mem, (uint32_t)caller_tp + 0x80u + (w->cached_tm_slot << 3));
        if (__builtin_expect(cur_sthr == w->cached_caller_sthr && cur_sthr != 0ull, 1)) {
            *out_heap = m_ld64(mem, (uint32_t)cur_sthr + 0xb0u);
            return;
        }
    }

    // Must be idle before rewriting Core 2's TLS block!
    if (s_t51_audbg_local_pending != 0u) {
        t51_join_audbg_c2_if_pending();
    }

    uint64_t new_sthr = 0ull;
    uint32_t new_slot = 0xffffffffu;
    if (t51_va_in_arena(caller_tp, 0x180ull)) {
        memcpy(mem + tp_va + 0x80u, mem + (uint32_t)caller_tp + 0x80u, 32u * 8u);
        uint32_t tm_got = m_ldp32(mem, 0x042d1f90u);
        if (t51_va_in_arena((uint64_t)tm_got, 8ull)) {
            uint64_t tm_va = m_ld64(mem, tm_got);
            if (t51_va_in_arena(tm_va, 0x70ull)) {
                uint32_t tm_slot = m_ld32(mem, (uint32_t)tm_va + 0x68u);
                if (tm_slot < 32u) {
                    uint64_t caller_sthr = m_ld64(mem, (uint32_t)caller_tp + 0x80u + (tm_slot << 3));
                    uint32_t sthr_va     = tpidrro_va + 0x600u;
                    if (t51_va_in_arena(caller_sthr, 0x108ull)) {
                        memcpy(mem + sthr_va, mem + (uint32_t)caller_sthr, 0x108u);
                        new_sthr  = caller_sthr;
                        new_slot  = tm_slot;
                        *out_heap = m_ld64(mem, (uint32_t)caller_sthr + 0xb0u);
                    } else {
                        memset(mem + sthr_va, 0, 0x108u);
                    }
                    m_st32(mem, sthr_va + 0x80u, T51_AUDBG_GUEST_STACK);
                    m_st64(mem, sthr_va + 0x98u, (uint64_t)sthr_va);
                    m_st64(mem, sthr_va + 0xc8u, w->kt.id);
                    m_st64(mem, sthr_va + 0xe8u, (uint64_t)tp_va);
                    m_st64(mem, sthr_va + 0xf0u, (uint64_t)w->guest_stack_base);
                    m_st64(mem, tp_va + 0x80u + (tm_slot << 3), (uint64_t)sthr_va);
                }
            }
        }
        uint32_t rng_got = m_ldp32(mem, 0x042d2b68u);
        if (t51_va_in_arena((uint64_t)rng_got, 4ull)) {
            uint32_t rng_slot = m_ld32(mem, rng_got);
            if (rng_slot < 32u) {
                uint64_t caller_rng = m_ld64(mem, (uint32_t)caller_tp + 0x80u + (rng_slot << 3));
                if (t51_va_in_arena(caller_rng, 0x10ull)) {
                    uint32_t rng_va = tpidrro_va + 0x800u;
                    if (m_ld32(mem, rng_va) == 0u && m_ld32(mem, rng_va + 4u) == 0u) {
                        memcpy(mem + rng_va, mem + (uint32_t)caller_rng, 0x10u);
                        m_st32(mem, rng_va, m_ld32(mem, rng_va) ^ 0xa5a55a5au);
                    }
                    m_st64(mem, tp_va + 0x80u + (rng_slot << 3), (uint64_t)rng_va);
                }
            }
        }
    }
    uint32_t slot_ptr = m_ldp32(mem, 0x042d2198u);
    if (t51_va_in_arena((uint64_t)slot_ptr, 4ull)) {
        uint32_t sead_slot = m_ld32(mem, slot_ptr);
        if (sead_slot < 32u) {
            m_st64(mem, tp_va + 0x80u + (sead_slot << 3), 2ull);
        }
    }
    m_st64(mem, tpidrro_va + 0x1f8u, (uint64_t)tp_va);
    m_st64(mem, tp_va + 0x50u, (uint64_t)w->guest_stack_base);
    m_st64(mem, tp_va + 0x58u, (uint64_t)T51_AUDBG_GUEST_STACK);
    m_st64(mem, tp_va + 0x60u, (uint64_t)w->guest_stack_base);
    m_st64(mem, tp_va + 0x68u, (uint64_t)T51_AUDBG_GUEST_STACK);
    m_st64(mem, tp_va + 0x70u, 0ull);
    m_st32(mem, tp_va + 0x1b0u, w->kt.handle);
    w->kt.nn_ttype_ga = (uint64_t)tp_va;
    w->kt.nn_ttype_le = ACNH_HOST_BE ? __builtin_bswap32(tp_va) : tp_va;
    w->kt.nn_tag_le   = ACNH_HOST_BE ? __builtin_bswap32(w->kt.handle) : w->kt.handle;
    w->kt.cpu.mem     = mem;
    w->kt.cpu.tpidrro = (uint64_t)tpidrro_va;

    if (new_sthr != 0ull && new_slot < 32u) {
        w->cached_mem         = mem;
        w->cached_caller_tp   = caller_tp;
        w->cached_caller_sthr = new_sthr;
        w->cached_tm_slot     = new_slot;
        w->tls_inited         = 1u;
    } else {
        w->tls_inited         = 0u;
    }
}

static int t51_audbg_submit(Cpu *caller_c, const T51AudBgJob *in_job) {
    if (t51_rt_unwinding()) return 0;
    KThread *caller_kt = kernel_current_thread();
    uint8_t *mem = (caller_c != NULL && caller_c->mem != NULL)
                       ? caller_c->mem
                       : ((caller_kt != NULL) ? caller_kt->cpu.mem : g_guest_base);
    T51AudBgC2 *w = t51_audbg_ensure_init(mem);
    if (__builtin_expect(w == NULL || __atomic_load_n(&w->shutdown, __ATOMIC_ACQUIRE) != 0u, 0)) return 0;

    T51AudBgJob job = *in_job;
    job.caller_fpcr = (caller_c != NULL) ? caller_c->fpcr : 0ull;
    t51_audbg_sync_tls_idle(w, mem, caller_kt, &job.caller_heap);

    wiiu_mutex_lock(w->mtx);
    if ((uint32_t)(w->tail_seq - __atomic_load_n(&w->done_seq, __ATOMIC_ACQUIRE)) >= 2u) {
        wiiu_mutex_unlock(w->mtx);
        return 0;
    }
    w->slots[w->tail_seq & 1u] = job;
    w->tail_seq++;
    wiiu_cond_signal(w->cv_work);
    wiiu_mutex_unlock(w->mtx);

    s_t51_audbg_local_pending = 1u;
    return 1;
}

void t51_join_audbg_c2_if_pending(void) {
    if (__builtin_expect(s_t51_audbg_local_pending == 0u, 1)) return;
    T51AudBgC2 *w = __atomic_load_n(&s_t51_audbg, __ATOMIC_ACQUIRE);
    if (w != NULL) {
        if (t51_rt_unwinding() || __atomic_load_n(&w->shutdown, __ATOMIC_ACQUIRE) != 0u) {
            s_t51_audbg_local_pending = 0u;
            if (t51_rt_unwinding()) rt_unwind_point();
            return;
        }
        // Wave Q13: Acquire fast-path + brief bounded spin avoids OS mutex lock/unlock
        // on the common already-completed frame-boundary join (0 lwarx/stwcx., deadlock-free!).
        uint32_t want = w->tail_seq;
        if (__builtin_expect(__atomic_load_n(&w->done_seq, __ATOMIC_ACQUIRE) != want, 0)) {
            for (uint32_t sp = 0u; sp < 256u; sp++) {
                if (__atomic_load_n(&w->done_seq, __ATOMIC_ACQUIRE) == want ||
                    __atomic_load_n(&w->shutdown, __ATOMIC_ACQUIRE) != 0u ||
                    t51_rt_unwinding()) {
                    goto audbg_joined;
                }
                __asm__ __volatile__("" ::: "memory");
            }
#ifdef __WIIU__
            // R6 Rank 3: Boost AcnhAudBgC2 (15 -> 13) only after fast-spin miss while
            // Core 1 is actively blocked on the join, then restore 15 after unlock.
            WiiuThread *h = w->host;
            if (h != NULL) {
                wiiu_thread_set_priority(h, 13);
            }
#endif
            wiiu_mutex_lock(w->mtx);
            while (__atomic_load_n(&w->done_seq, __ATOMIC_ACQUIRE) != want &&
                   __atomic_load_n(&w->shutdown, __ATOMIC_ACQUIRE) == 0u &&
                   !t51_rt_unwinding()) {
                w->join_waiting = 1u;
                uint64_t t0 = wiiu_time_ns();
                wiiu_cond_wait(w->cv_done, w->mtx);
                uint64_t t1 = wiiu_time_ns();
                if (t1 > t0) {
                    acnh_c1_record_wait_ns(t1 - t0);
                }
            }
            w->join_waiting = 0u;
            wiiu_mutex_unlock(w->mtx);
#ifdef __WIIU__
            if (h != NULL) {
                wiiu_thread_set_priority(h, 15);
            }
#endif
        }
    }
audbg_joined:
    s_t51_audbg_local_pending = 0u;
    if (t51_rt_unwinding()) {
        rt_unwind_point();
    }
}

void game_hot_hle_t51_audbg_signal_stop(void) {
    WiiuMutex *pmtx = __atomic_load_n(&s_proc_reset_mtx, __ATOMIC_ACQUIRE);
    WiiuCond  *pcv  = __atomic_load_n(&s_proc_reset_cv,  __ATOMIC_ACQUIRE);
    if (pmtx != NULL && pcv != NULL) {
        bool plk = wiiu_mutex_trylock(pmtx);
        wiiu_cond_broadcast(pcv);
        if (plk) wiiu_mutex_unlock(pmtx);
    }
    T51AudBgC2 *w = __atomic_load_n(&s_t51_audbg, __ATOMIC_ACQUIRE);
    if (w == NULL) return;
    __atomic_store_n(&w->shutdown, 1u, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (w->mtx != NULL) {
        bool lk = wiiu_mutex_trylock(w->mtx);
        if (w->cv_work != NULL) wiiu_cond_broadcast(w->cv_work);
        if (w->cv_done != NULL) wiiu_cond_broadcast(w->cv_done);
        if (lk) wiiu_mutex_unlock(w->mtx);
    }
}

void game_hot_hle_t51_audbg_shutdown_bounded(uint64_t timeout_ns) {
    game_hot_hle_t51_audbg_signal_stop();
    T51AudBgC2 *w = __atomic_load_n(&s_t51_audbg, __ATOMIC_ACQUIRE);
    if (w == NULL || w->host == NULL) return;

    uint64_t deadline = wiiu_time_ns() + timeout_ns;
    while (__atomic_load_n(&w->exited, __ATOMIC_ACQUIRE) == 0u) {
        uint64_t now = wiiu_time_ns();
        if (now >= deadline) break;
        game_hot_hle_t51_audbg_signal_stop();
        uint64_t rem_ns = deadline - now;
        wiiu_sleep_ns(rem_ns < 2000000ull ? rem_ns : 2000000ull);
    }

    if (__atomic_load_n(&w->exited, __ATOMIC_ACQUIRE) != 0u) {
        WiiuThread *h = w->host;
        w->host = NULL;
        wiiu_thread_join(h);
    } else {
        LOG("[t51-audbg] bounded exit: skipping blocking join on live AcnhAudBgC2\n");
        w->host = NULL;
    }
}

// Legacy export called by Stage 0 (game_hot_hle_t23_gsys.c:1010): no-op now that
// XLink + AAL + SoundMgr run on dedicated prio-16 Core-2 AcnhAudBgC2 and join at FrameStart!
void t51_join_c2_aal_if_pending(void) {}

static inline void t51_call_mutex_vfn(Cpu *c, uint64_t fn, uint64_t ret_lr) {
    if (fn == 0x029a25a0ull) {
        t51_call_hle(c, hle_game_029a25a0, 0x029a25a0ull, ret_lr);
        return;
    }
    if (fn == 0x029a25c0ull) {
        t51_call_hle(c, hle_game_029a25c0, 0x029a25c0ull, ret_lr);
        return;
    }
    t51_call(c, fn, ret_lr);
}
#else
static inline void t51_call_mutex_vfn(Cpu *c, uint64_t fn, uint64_t ret_lr) {
    t51_call(c, fn, ret_lr);
}
#endif

// 4.1: 0x02c56fd0 (23 insns): aal::System dirty-flag sub-list walk -> 0x02c58cf0
ACNH_HOT void hle_game_02c56fd0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t self = c->x[0];
    uint64_t head = self + 0x20ull;
    uint64_t x9   = m_ld64(m, (uint32_t)self + 0x28u);
    if (x9 == head) return;

    int64_t  off = (int64_t)(int32_t)m_ld32(m, (uint32_t)self + 0x34u);
    uint64_t end = head - (uint64_t)off;
    uint64_t cur = x9 - (uint64_t)off;
    do {
        c->x[0] = cur;
        t51_call(c, 0x02c58cf0ull, 0x02c57008ull);
        uint64_t next = m_ld64(m, (uint32_t)(cur + (uint64_t)off) + 8u);
        cur = next - (uint64_t)off;
    } while (cur != end);
}

// 4.2: 0x02c55fb0 (44 insns): aal::ActiveList::calcArray (double-buffered slot array vt+0x00)
ACNH_HOT void hle_game_02c55fb0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x19 = c->x[0];
    uint64_t x20 = x19 + 8ull;
    int32_t  idx0 = (int32_t)m_ld32(m, (uint32_t)x19);
    uint64_t slot0 = ((uint32_t)idx0 < 2u) ? (x20 + ((uint64_t)(int64_t)idx0 << 3)) : x20;
    uint64_t obj0 = m_ld64(m, (uint32_t)slot0);
    if (obj0 == 0ull) return;
    int32_t cnt = (int32_t)m_ld32(m, (uint32_t)obj0 + 0x50u);
    if (cnt < 1) return;

    uint64_t last = (uint64_t)(uint32_t)cnt - 1ull;
    uint64_t i    = 0ull;
    uint64_t off8 = 0ull;
    for (;;) {
        int32_t  idx  = (int32_t)m_ld32(m, (uint32_t)x19);
        uint64_t slot = ((uint32_t)idx < 2u) ? (x20 + ((uint64_t)(int64_t)idx << 3)) : x20;
        uint64_t obj  = m_ld64(m, (uint32_t)slot);
        uint64_t cap  = (uint64_t)m_ld32(m, (uint32_t)obj + 0x50u);
        uint64_t arr  = m_ld64(m, (uint32_t)obj + 0x58u);
        uint64_t elem = m_ld64(m, (uint32_t)(arr + ((i < cap) ? off8 : 0ull)));
        if (elem != 0ull) {
            uint32_t vt = m_ldp32(m, (uint32_t)elem);
            uint64_t fn = m_ld64(m, vt);
            c->x[0] = elem;
#ifndef GAME_HOT_HLE_STANDALONE
            if (fn == 0x02c43970ull) {
                t51_call_hle(c, hle_game_02c43970, 0x02c43970ull, 0x02c56044ull);
            } else if (fn == 0x02c4b3e0ull) {
                t51_call_hle(c, hle_game_02c4b3e0, 0x02c4b3e0ull, 0x02c56044ull);
            } else {
                t51_call(c, fn, 0x02c56044ull);
            }
#else
            t51_call(c, fn, 0x02c56044ull);
#endif
        }
        if (i == last) break;
        i++;
        off8 += 8ull;
    }
}

// Note: 0x02c57340 is already defined & registered in game_hot_hle_t23_world.c
// (invoked directly via weak fallback hle_game_02c57340 from hle_game_02c4f800).

// 4.3: 0x02c4b070 (61 insns): aal::DelayTimerMgr::calc (mutex-locked free-list timer tick)
ACNH_HOT void hle_game_02c4b070(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x19 = c->x[0];
    if (m_ld8(m, (uint32_t)x19 + 0x1880u) == 0u) return;

    uint64_t mtx = x19 + 0x10ull;
    c->x[0] = mtx;
    t51_call_hle(c, hle_game_029a25a0, 0x029a25a0ull, 0x02c4b0a4ull);

    uint64_t x23  = m_ld64(m, (uint32_t)x19 + 0x58u);
    uint64_t head = x19 + 0x50ull;
    if (x23 != head) {
        uint64_t x24 = x19 + 0x30ull;
        uint64_t x25 = x23 - 0x20ull;
        uint64_t x22 = x23;
        do {
            int32_t w8 = (int32_t)m_ld32(m, (uint32_t)x25 + 0x18u);
            x23 = m_ld64(m, (uint32_t)x23 + 8u);
            m_st32(m, (uint32_t)x25 + 0x18u, (uint32_t)(w8 - 1));
            if (w8 <= 0) {
                uint64_t obj = m_ld64(m, (uint32_t)x25);
                if (obj != 0ull &&
                    m_ld32(m, (uint32_t)obj + 0x20u) == m_ld32(m, (uint32_t)x25 + 8u)) {
                    c->x[0] = obj;
                    c->x[1] = 0xffffffffull;
                    t51_call(c, 0x02c4ab20ull, 0x02c4b110ull);
                }
                m_st64(m, (uint32_t)x25 + 0x10u, 0ull);
                c->x[0] = x22;
                t51_call_hle(c, hle_game_02967c60, 0x02967c60ull, 0x02c4b11cull);
                m_st32(m, (uint32_t)x19 + 0x60u, m_ld32(m, (uint32_t)x19 + 0x60u) - 1u);
                m_st64(m, (uint32_t)x25, m_ld64(m, (uint32_t)x19 + 0x68u));
                m_st64(m, (uint32_t)x19 + 0x68u, x25);
            }
            x25 = x23 - 0x20ull;
            x22 = x23;
        } while (x25 != x24);
    }

    c->x[0] = mtx;
    t51_tail_hle(c, hle_game_029a25c0, 0x029a25c0ull);
}

// 4.5: 0x02c4f800 (134 insns): aal::System::calc (self-contained, mutex-protected)
ACNH_HOT void hle_game_02c4f800(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x19 = c->x[0];
    if (m_ld8(m, (uint32_t)x19 + 0x78u) == 0u) return;

    uint32_t flag_va = (m_ld8(m, (uint32_t)x19 + 0x968u) == 0u)
                           ? ((uint32_t)x19 + 0x538u)
                           : ((uint32_t)x19 + 0x108u);
    if ((m_ld32(m, flag_va) & 0x008004efu) != 0u) {
        c->x[0] = x19;
        t51_call(c, m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x38u), 0x02c4f860ull);
        uint64_t x20 = c->x[0];
        c->x[0] = x20;
        t51_call_mutex_vfn(c, m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0x10u), 0x02c4f870ull);

        uint64_t x9   = m_ld64(m, (uint32_t)x19 + 0x18u);
        uint64_t head = x19 + 0x10ull;
        if (x9 != head) {
            int64_t  x22 = (int64_t)(int32_t)m_ld32(m, (uint32_t)x19 + 0x24u);
            uint64_t x24 = head - (uint64_t)x22;
            uint64_t x21 = x9 - (uint64_t)x22;
            do {
                c->x[0] = x21;
                t51_call_hle(c, hle_game_02c56fd0, 0x02c56fd0ull, 0x02c4f898ull);
                x21 = m_ld64(m, (uint32_t)(x21 + (uint64_t)x22) + 8u) - (uint64_t)x22;
            } while (x21 != x24);
        }

        c->x[0] = x20;
        t51_call_mutex_vfn(c, m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0x18u), 0x02c4f8bcull);
    }

    c->x[0] = x19;
    t51_call(c, m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x38u), 0x02c4f8ccull);
    uint64_t x20 = c->x[0];
    c->x[0] = x20;
    t51_call_mutex_vfn(c, m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0x10u), 0x02c4f8dcull);

    int64_t n90 = (int64_t)(int32_t)m_ld32(m, (uint32_t)x19 + 0x90u);
    if ((uint32_t)n90 != 0u) {
        uint64_t x21 = m_ld64(m, (uint32_t)x19 + 0x98u);
        uint64_t x22 = x21 + (uint64_t)(n90 << 3);
        do {
            uint64_t x10  = m_ld64(m, (uint32_t)x21);
            uint64_t x9   = m_ld64(m, (uint32_t)x10 + 0x28u);
            uint64_t head = x10 + 0x20ull;
            if (x9 != head) {
                int64_t  x23 = (int64_t)(int32_t)m_ld32(m, (uint32_t)x10 + 0x34u);
                uint64_t x25 = head - (uint64_t)x23;
                uint64_t x26 = x9 - (uint64_t)x23;
                do {
                    if ((m_ld8(m, (uint32_t)x26 + 0xd8u) & 2u) == 0u) {
                        c->x[0] = x26 + 0x80ull;
                        t51_call_hle(c, hle_game_02c55fb0, 0x02c55fb0ull, 0x02c4f920ull);
                    }
                    x26 = m_ld64(m, (uint32_t)(x26 + (uint64_t)x23) + 8u) - (uint64_t)x23;
                } while (x26 != x25);
            }
            x21 += 8ull;
        } while (x21 != x22);
    }

    if (m_ld8(m, (uint32_t)x19 + 0x7au) != 0u) {
        uint64_t x9   = m_ld64(m, (uint32_t)x19 + 0x18u);
        uint64_t head = x19 + 0x10ull;
        if (x9 != head) {
            int64_t  x22 = (int64_t)(int32_t)m_ld32(m, (uint32_t)x19 + 0x24u);
            uint64_t x24 = head - (uint64_t)x22;
            uint64_t x25 = x9 - (uint64_t)x22;
            do {
                uint64_t ix9   = m_ld64(m, (uint32_t)x25 + 0x28u);
                uint64_t ihead = x25 + 0x20ull;
                if (ix9 != ihead) {
                    int64_t  x26 = (int64_t)(int32_t)m_ld32(m, (uint32_t)x25 + 0x34u);
                    uint64_t x28 = ihead - (uint64_t)x26;
                    uint64_t x21 = ix9 - (uint64_t)x26;
                    do {
                        if ((m_ld8(m, (uint32_t)x21 + 0xd8u) & 2u) == 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
                            // Wave Q8 Eng 6: Fuse 0x02c57340 + 0x02c57390 (single 0x02c56a80 lookup,
                            // direct hle_game_02c55260 / hle_game_02c45c40, empty 0x02c40cb0 fast-skip,
                            // and skip redundant dirty writes when bit-2 clear & +0x68/+0x70 == 0!).
                            c->x[0] = m_ld64(m, (uint32_t)x21 + 0x30u);
                            t51_call_hle(c, hle_game_02c56a80, 0x02c56a80ull, 0x02c57360ull);
                            uint64_t sys2 = c->x[0];
                            if (sys2 != 0ull && m_ld8(m, (uint32_t)sys2 + 0x78u) != 0u) {
                                c->x[0] = x21 + 0x80ull;
                                t51_call_hle(c, hle_game_02c55260, 0x02c55260ull, 0x02c4f998ull);

                                uint64_t vfn28 = m_ld64(m, m_ldp32(m, (uint32_t)x21) + 0x28u);
                                if (vfn28 == 0x02c40cb0ull) {
                                    if (m_ld64(m, (uint32_t)x21 + 0x10u) != x21 + 8ull) {
                                        c->x[0] = x21;
                                        t51_call_hle(c, hle_game_02c40cb0, 0x02c40cb0ull, 0x02c573ccull);
                                    }
                                } else if (vfn28 == 0x02c45c40ull) {
                                    c->x[0] = x21;
                                    t51_call_hle(c, hle_game_02c45c40, 0x02c45c40ull, 0x02c573ccull);
                                } else {
                                    c->x[0] = x21;
                                    t51_call(c, vfn28, 0x02c573ccull);
                                }

                                uint8_t flg = m_ld8(m, (uint32_t)x21 + 0xd8u);
                                if ((flg & 4u) != 0u) {
                                    m_st8(m, (uint32_t)x21 + 0xd8u, (uint8_t)(flg & 0xfbu));
                                }
                                if (m_ld64(m, (uint32_t)x21 + 0x68u) != 0ull) {
                                    m_st64(m, (uint32_t)x21 + 0x68u, 0ull);
                                }
                                if (m_ld64(m, (uint32_t)x21 + 0x70u) != 0ull) {
                                    m_st64(m, (uint32_t)x21 + 0x70u, 0ull);
                                }
                            }
#else
                            c->x[0] = x21;
                            t51_call_hle(c, hle_game_02c57340, 0x02c57340ull, 0x02c4f998ull);
                            c->x[0] = x21;
                            t51_call_hle(c, hle_game_02c57390, 0x02c57390ull, 0x02c4f9a0ull);
#endif
                        }
                        x21 = m_ld64(m, (uint32_t)(x21 + (uint64_t)x26) + 8u) - (uint64_t)x26;
                    } while (x21 != x28);
                }
                x25 = m_ld64(m, (uint32_t)(x25 + (uint64_t)x22) + 8u) - (uint64_t)x22;
            } while (x25 != x24);
        }
    }

    c->x[0] = x20;
    t51_call_mutex_vfn(c, m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0x18u), 0x02c4f9d8ull);

#ifdef GAME_HOT_HLE_STANDALONE
    uint64_t p68 = m_ld64(m, (uint32_t)x19 + 0x68u);
    if (p68 != 0ull) {
        c->x[0] = p68;
        t51_call(c, 0x02c54b10ull, 0x02c4f9e4ull);
    }
#endif
    // Note: 0x02c54b10 is a verified 1-insn `ret` no-op in ACNH v1.0.0.

    uint64_t p70 = m_ld64(m, (uint32_t)x19 + 0x70u);
    if (p70 != 0ull) {
        c->x[0] = p70;
        t51_call_hle(c, hle_game_02c4b070, 0x02c4b070ull, 0x02c4f9f0ull);
    }

    m_st32(m, (uint32_t)x19 + 0xd0u, m_ld32(m, (uint32_t)x19 + 0xd0u) + 1u);
}

// 4.6: 0x01096ba0 (125 insns): AppSys::PostCalc (with prio-18 Core-2 offload of XLink+AAL)
ACNH_HOT void hle_game_01096ba0(Cpu *c) {
#ifndef GAME_HOT_HLE_STANDALONE
    // Defensive join in case AppSys::FrameStart (0x01096700) was bypassed on a non-standard scene frame
    t51_join_audbg_c2_if_pending();
#endif
    uint8_t *m = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x30ull);
    c->sp = (uint64_t)sp;

    c->x[0] = (uint64_t)(sp + 0x10u);
    c->x[1] = m_ld64(m, 0x042d1d68u);
    c->x[2] = 0ull;
    t51_call(c, 0x0103fa40ull, 0x01096bc0ull);

    uint64_t actor = m_ld64(m, sp + 0x10u);
    if (actor != 0ull) {
        uint32_t guard_va = m_ldp32(m, 0x042d1d70u);
        uint8_t  gb       = m_ld8(m, guard_va);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if ((gb & 1u) == 0u) {
            m_st64(m, sp, actor);
            c->x[0] = (uint64_t)guard_va;
            t51_call(c, 0x0320e3e0ull, 0x01096d5cull);
            uint32_t acq = (uint32_t)c->x[0];
            actor = m_ld64(m, sp);
            if (acq != 0u) {
                uint64_t vt = m_ld64(m, 0x042d1620u) + 0x10ull;
                m_st64(m, m_ldp32(m, 0x042d1d78u), vt);
                c->x[0] = (uint64_t)guard_va;
                t51_call(c, 0x0320e3f0ull, 0x01096d8cull);
                actor = m_ld64(m, sp);
            }
        }
        uint64_t fn20 = m_ld64(m, m_ldp32(m, (uint32_t)actor) + 0x20u);
        c->x[0] = actor;
        c->x[1] = m_ld64(m, 0x042d1d78u);
        t51_call(c, fn20, 0x01096becull);
        if ((c->x[0] & 1ull) == 0ull) {
            m_st8(m, sp + 0x19u, 0u);
        }
        actor = m_ld64(m, sp + 0x10u);
        if (actor != 0ull &&
            m_ld8(m, sp + 0x18u) != 0u &&
            m_ld8(m, sp + 0x19u) != 0u &&
            m_ld8(m, sp + 0x1au) != 0u) {
            c->x[0] = actor;
            t51_call(c, 0x01133a10ull, 0x01096c18ull);
        }
    }
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = (uint64_t)(sp + 0x10u);
    t51_call(c, 0x0103fcc0ull, 0x01096c20ull);
#endif
    // Note: 0x0103fcc0 is a verified 1-insn `ret` no-op in ACNH v1.0.0.

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0780u));
    t51_call(c, 0x01793d00ull, 0x01096c30ull);

    // Wave Q6: 0x011b0f90 is a verified 1-insn `ret` no-op in ACNH v1.0.0.
    // Wave Q6: 0x010ab6f0 (8-slot check `0x01da4020(slot+4) == (b < 8)` -> `0x010aa9d0(slot)`).
    {
        uint64_t obj = m_ld64(m, m_ldp32(m, 0x042d3d20u));
        for (uint32_t i = 0u; i < 8u; i++) {
            uint32_t slot = (uint32_t)obj + 0x40u + (i << 5);
            if (m_ld8(m, slot + 4u) < 8u) {
                c->x[0] = (uint64_t)slot;
                t51_call(c, 0x010aa9d0ull, 0x010ab798ull);
            }
        }
    }

    // Wave Q6: 0x010acf00 is a verified pure no-op in ACNH v1.0.0
    // (8x pure read-only 0x010ac5f0 -> 0x01da4020, conditionally calling 1-insn `ret` 0x010abf80).

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3d30u));
    t51_call(c, 0x01f1d410ull, 0x01096c70ull);

    // Wave Q6: Inlined 3x verified 7-insn null-check tail wrappers -> direct weak hle_game_02f06900!
    //   0x01f7bc60: **[0x042ff6f0] + 0x88 -> b 0x02f06900
    //   0x01fd6f00: **[0x042ffb28] + 0x50 -> b 0x02f06900
    //   0x01fd4950: **[0x042ff788] + 0x08 -> b 0x02f06900
    {
        uint64_t p = m_ld64(m, m_ldp32(m, 0x042ff6f0u));
        if (p != 0ull) {
            c->x[0] = p + 0x88ull;
            t51_call_hle(c, hle_game_02f06900, 0x02f06900ull, 0x01096c74ull);
        }
    }
    {
        uint64_t p = m_ld64(m, m_ldp32(m, 0x042ffb28u));
        if (p != 0ull) {
            c->x[0] = p + 0x50ull;
            t51_call_hle(c, hle_game_02f06900, 0x02f06900ull, 0x01096c78ull);
        }
    }
    {
        uint64_t p = m_ld64(m, m_ldp32(m, 0x042ff788u));
        if (p != 0ull) {
            c->x[0] = p + 0x08ull;
            t51_call_hle(c, hle_game_02f06900, 0x02f06900ull, 0x01096c7cull);
        }
    }

    // Wave Q6: 0x01faf210 early-out fast-path ([x19+0x50] == 0 -> skips lock/unlock 0x029a25a0/25c0).
    {
        uint64_t obj = m_ld64(m, m_ldp32(m, 0x042d3d38u));
#ifndef GAME_HOT_HLE_STANDALONE
        if (obj != 0ull && m_ld32(m, (uint32_t)obj + 0x50u) != 0u)
#endif
        {
            c->x[0] = obj;
            t51_call(c, 0x01faf210ull, 0x01096c8cull);
        }
    }

    // Wave Q6: 0x01fb3280 verified read-only early-out (obj==0 || +0x34==0 || +0x35==0 || +0x36!=0).
    {
        uint64_t obj = m_ld64(m, m_ldp32(m, 0x042dcb30u));
        if (obj != 0ull &&
            m_ld8(m, (uint32_t)obj + 0x34u) != 0u &&
            m_ld8(m, (uint32_t)obj + 0x35u) != 0u &&
            m_ld8(m, (uint32_t)obj + 0x36u) == 0u) {
            t51_call(c, 0x01fb3280ull, 0x01096c90ull);
        }
    }

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d07e0u));
    t51_call(c, 0x01ed7a90ull, 0x01096ca0ull);

    m_st8(m, sp + 8u, 0u);
    uint64_t sc;
#ifndef GAME_HOT_HLE_STANDALONE
    {
        uint64_t sm_mgr = m_ld64(m, m_ldp32(m, 0x042d0c88u));
        sc = (sm_mgr != 0ull) ? m_ld64(m, (uint32_t)sm_mgr + 0x330u) : 0ull;
    }
#else
    t51_call(c, 0x02f027b0ull, 0x01096ca8ull);
    sc = c->x[0];
#endif
    uint8_t flag8 = 0u;
    if (sc != 0ull && m_ld32(m, (uint32_t)sc + 8u) == 4u) {
        t51_call_hle(c, hle_game_01fe8230, 0x01fe8230ull, 0x01096cbcull);
        if ((c->x[0] & 1ull) != 0ull) {
            m_st32(m, sp + 0x10u, 0x12u);
            c->x[0] = (uint64_t)(sp + 0x10u);
            t51_call_hle(c, hle_game_01fe8ab0, 0x01fe8ab0ull, 0x01096cd0ull);
            if ((c->x[0] & 1ull) == 0ull) {
                t51_call_hle(c, hle_game_01ee9640, 0x01ee9640ull, 0x01096d40ull);
                flag8 = (uint8_t)(c->x[0] & 1ull);
            }
        }
    }
    m_st8(m, sp + 8u, flag8);

    uint64_t xlink_obj = m_ld64(m, m_ldp32(m, 0x042d3cb8u));
    uint64_t aal_sys   = m_ld64(m, m_ldp32(m, 0x042d0f60u));
#ifndef GAME_HOT_HLE_STANDALONE
    uint8_t run_xlink = (xlink_obj != 0ull) ? 1u : 0u;
    uint8_t run_aal   = (aal_sys != 0ull && m_ld8(m, (uint32_t)aal_sys + 0x78u) != 0u) ? 1u : 0u;
    if (run_xlink != 0u || run_aal != 0u) {
        uint16_t cur_stage  = t51_read_cur_stage_id(m);
        uint16_t prev_stage = s_t51_pc_last_stage_id;
        s_t51_pc_last_stage_id = cur_stage;

        // Drain deferred SoundUpdate & DoubutsugoBlend on Core 1 before offloading XLink/AAL to Core 2.
        game_hot_hle_t14_sync_deferred_sound(c);
        game_hot_hle_t14_sync_deferred_doubutsugo(c);

        // Wave Q13: Decouple AAL (0x02c4f800) from AppJobMgr actor-spawn activity!
        // Keep XLink (0x0265dd50) strictly guarded by !t51_appjobmgr_busy(m), while allowing
        // mutex-protected & actor-disjoint AAL onto AcnhAudBgC2 during steady MainScene
        // (sc+8 == 4 && same stage) even when ambient Insect/Fish/Fg spawn jobs run!
        int steady_main = (sc != 0ull && m_ld32(m, (uint32_t)sc + 8u) == 4u &&
                           cur_stage == prev_stage);
        int base_async  = (steady_main && !t51_appjobmgr_busy(c));
        int safe_async  = (base_async &&
                           !acnh_perf_is_cam_cut_cooldown() &&
                           (run_xlink == 0u || (m_ld8(m, (uint32_t)xlink_obj + 9u) & 1u) == 0u));
        T51AudBgJob job;
        job.arg0        = xlink_obj;
        job.arg1        = aal_sys;
        job.caller_heap = 0ull;
        job.caller_fpcr = 0ull;
        job.kind        = T51_AUDBG_JOB_XLINK_AAL;
        job.flag0       = flag8;
        job.flag1       = run_xlink;
        job.flag2       = run_aal;
        if (!safe_async || !t51_audbg_submit(c, &job)) {
            if (run_xlink != 0u) {
                c->x[0] = xlink_obj;
                c->x[1] = (uint64_t)(sp + 8u);
                t51_call_hle(c, hle_game_0265dd50, 0x0265dd50ull, 0x01096cf0ull);
            }
            // Wave Q11 Cut #9a + Wave Q13: Even when XLink ran synchronously on Core 1 (cam-cut,
            // xlink+9 bit0, or AppJobMgr ambient actor spawn), AAL (0x02c4f800) is 100%
            // mutex-protected & actor-disjoint, so submit AAL-only to AcnhAudBgC2 during steady
            // MainScene (joined cleanly before sync SoundMgr::calc / FrameStart)!
            int aal_offloaded = 0;
            if (run_aal != 0u && steady_main) {
                job.flag1 = 0u;
                job.flag2 = 1u;
                aal_offloaded = t51_audbg_submit(c, &job);
            }
            if (run_aal != 0u && !aal_offloaded) {
                c->x[0] = aal_sys;
                t51_call_hle(c, hle_game_02c4f800, 0x02c4f800ull, 0x01096d00ull);
            }
        }
    }
#else
    c->x[0] = xlink_obj;
    c->x[1] = (uint64_t)(sp + 8u);
    t51_call(c, 0x0265dd50ull, 0x01096cf0ull);

    c->x[0] = aal_sys;
    t51_call(c, 0x02c4f800ull, 0x01096d00ull);
#endif

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3d40u));
    t51_call(c, 0x010cb940ull, 0x01096d10ull);

    // Wave Q6: 0x010d3310 is a verified 1-insn `ret` no-op in ACNH v1.0.0.

    // Wave Q6: 0x01eea5f0 fast-path: skips lock/SignalLightEvent/unlock when queue empty
    // ([x19+0x70]==0) AND embedded ManualClear LightEvent ([x19+0x60]) is already signaled (==2).
    {
        uint64_t obj = m_ld64(m, m_ldp32(m, 0x042d3d48u));
#ifndef GAME_HOT_HLE_STANDALONE
        if (obj != 0ull &&
            (m_ld32(m, (uint32_t)obj + 0x70u) != 0u ||
             m_ld32(m, (uint32_t)obj + 0x60u) != 2u))
#endif
        {
            c->x[0] = obj;
            t51_call(c, 0x01eea5f0ull, 0x01096d30ull);
        }
    }

    c->sp = saved_sp;
}

// 4.7: 0x01096da0 (38 insns): AppSys::PostUICalc — enqueues SoundMgr::calc asynchronously
//      onto prio-16 Core-2 AcnhAudBgC2 right behind Phase 1 (XLink+AAL) WITHOUT blocking Core 1!
ACNH_HOT void hle_game_01096da0(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp;

    m_st16(m, sp + 0x18u, 0u);
    uint64_t sc;
#ifndef GAME_HOT_HLE_STANDALONE
    {
        uint64_t sm_mgr = m_ld64(m, m_ldp32(m, 0x042d0c88u));
        sc = (sm_mgr != 0ull) ? m_ld64(m, (uint32_t)sm_mgr + 0x330u) : 0ull;
    }
#else
    t51_call(c, 0x02f027b0ull, 0x01096dbcull);
    sc = c->x[0];
#endif
    uint32_t w21 = (sc != 0ull && m_ld32(m, (uint32_t)sc + 8u) == 4u) ? 0u : 1u;

    t51_call_hle(c, hle_game_01fe8230, 0x01fe8230ull, 0x01096dd8ull);
    uint32_t w19 = (uint32_t)c->x[0];

    m_st32(m, sp + 8u, 0x12u);
    c->x[0] = (uint64_t)(sp + 8u);
    t51_call_hle(c, hle_game_01fe8ab0, 0x01fe8ab0ull, 0x01096decull);
    uint32_t w20 = (uint32_t)c->x[0];

    t51_call_hle(c, hle_game_01ee9640, 0x01ee9640ull, 0x01096df4ull);
    uint32_t w0 = (uint32_t)c->x[0];

    uint32_t w9 = (~((w21 | ~w19) | w20)) & 1u;
    m_st8(m, sp + 0x19u, (uint8_t)(w0 & 1u));
    m_st8(m, sp + 0x18u, (uint8_t)w9);

    uint64_t smgr = m_ld64(m, m_ldp32(m, 0x042d0e18u));
#ifndef GAME_HOT_HLE_STANDALONE
    {
        uint16_t cur_stage  = t51_read_cur_stage_id(m);
        uint16_t prev_stage = s_t51_sm_last_stage_id;
        s_t51_sm_last_stage_id = cur_stage;

        // Drain deferred SoundUpdate & DoubutsugoBlend on Core 1 before checking AppJobMgr & submitting Phase 2
        // so Core 2's hle_perf_sound_mgr_calc never races Doubutsugo/aal or s_deferred_sound_pool!
        game_hot_hle_t14_sync_deferred_sound(c);
        game_hot_hle_t14_sync_deferred_doubutsugo(c);

        // Wave Q9 Eng 6 (Cut Q9-5A): Relax Flyover steady-state guard!
        // On Flyover, w9==0 / (w0&1)==0 / smgr+0x221bc==0xffff (because 0x02055e70 skips
        // stage updates when (w0&1)==0). Allowing BOTH steady active (1->1, Island) AND
        // steady inactive (0->0, Flyover) eliminates Flyover's PostUICalc sync-stall while
        // keeping rising/falling pause/cutscene edges (active_now != active_prev) synchronous!
        uint32_t active_now  = (w9 != 0u && (w0 & 1u) != 0u) ? 1u : 0u;
        uint32_t active_prev = ((m_ld8(m, (uint32_t)smgr + 0x215e8u) & 2u) != 0u) ? 1u : 0u;
        int      stage_steady = (cur_stage == prev_stage &&
                                 (cur_stage == 0xffffu ||
                                  (w0 & 1u) == 0u ||
                                  cur_stage == m_ld16(m, (uint32_t)smgr + 0x221bcu)));
        if (smgr >= (uint64_t)GUEST_LO &&
            w21 == 0u &&
            !acnh_perf_is_cam_cut_cooldown() &&
            stage_steady &&
            active_now == active_prev &&
            !t51_appjobmgr_has_audio_or_scene_job(c)) {
            T51AudBgJob job;
            job.arg0        = smgr;
            job.arg1        = 0ull;
            job.caller_heap = 0ull;
            job.caller_fpcr = 0ull;
            job.kind        = T51_AUDBG_JOB_SOUNDMGR;
            job.flag0       = (uint8_t)w9;
            job.flag1       = (uint8_t)(w0 & 1u);
            job.flag2       = 0u;
            if (t51_audbg_submit(c, &job)) {
                c->sp = saved_sp;
                return;
            }
        }
        // Sync fallback (scene transition, pause edge, actor spawn/load job): join Phase 1 first!
        t51_join_audbg_c2_if_pending();
    }
#endif
    // Must dispatch 0x02055e70 via t51_call (rt_dispatch) so acnh_perf_hooks'
    // hle_perf_sound_mgr_calc override intercepts it!
    c->x[0] = smgr;
    c->x[1] = (uint64_t)(sp + 0x18u);
    t51_call(c, 0x02055e70ull, 0x01096e24ull);

    c->sp = saved_sp;
}

#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q5 B5: NSO-verified 1-instruction `ret` (0xd65f03c0) SceneMgr::draw NOOP targets
// (skips cold RPL trampolines, eliminating 0x02c78c20's 2.4-4.6% cpuprof/pc hot-bounce!).
static inline int t51_is_scenemgr_draw_noop(uint64_t fn) {
    return (fn == 0x02c78c20ull || fn == 0x02c7f9f0ull || fn == 0x02c990c0ull ||
            fn == 0x02cac0e0ull || fn == 0x026815f0ull || fn == 0x0298b520ull ||
            fn == 0x01fe6320ull);
}

static inline void t51_scenemgr_dispatch(Cpu *c, uint64_t fn, uint64_t ret_lr) {
    if (__builtin_expect(t51_is_scenemgr_draw_noop(fn), 1)) {
        return;
    }
    if (fn == 0x029ca240ull) {
        t51_call_hle(c, hle_game_029ca240, 0x029ca240ull, ret_lr);
        return;
    }
    t51_call(c, fn, ret_lr);
}
#endif

// 4.8: 0x02c940b0 (42 insns): SceneMgr::draw
ACNH_HOT void hle_game_02c940b0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x0  = c->x[0];
    uint64_t x19 = c->x[1];

    if (m_ld32(m, (uint32_t)x0 + 8u) == 4u) {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x0) + 0x38u);
#ifndef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect(fn == 0x01fe5fa0ull, 1)) {
            // Exact inlined 0x01fe5fa0 (MainScene::draw, 16 insns):
            //   hle_game_01794e00(*(uint64_t*)(*(uint32_t*)(0x042d0780)), x19), then br x0->vt[+0xa8]!
            uint64_t wm = m_ld64(m, m_ldp32(m, 0x042d0780u));
            c->x[0] = wm;
            c->x[1] = x19;
            t51_call_hle(c, hle_game_01794e00, 0x01794e00ull, 0x01fe5fc4ull);
            uint64_t fn_a8 = m_ld64(m, m_ldp32(m, (uint32_t)x0) + 0xa8u);
            if (!t51_is_scenemgr_draw_noop(fn_a8)) {
                c->x[0] = x0;
                c->x[1] = x19;
                t51_scenemgr_dispatch(c, fn_a8, 0x02c940dcull);
            }
        } else if (!t51_is_scenemgr_draw_noop(fn)) {
            c->x[0] = x0;
            c->x[1] = x19;
            t51_scenemgr_dispatch(c, fn, 0x02c940dcull);
        }
#else
        c->x[0] = x0;
        c->x[1] = x19;
        t51_call(c, fn, 0x02c940dcull);
#endif
    }

    uint64_t o1 = m_ld64(m, m_ldp32(m, 0x042d0c98u));
    if (o1 != 0ull) {
        uint64_t fn1 = m_ld64(m, m_ldp32(m, (uint32_t)o1) + 0xc0u);
        c->x[0] = o1;
        c->x[1] = x19;
#ifndef GAME_HOT_HLE_STANDALONE
        t51_scenemgr_dispatch(c, fn1, 0x02c940fcull);
#else
        t51_call(c, fn1, 0x02c940fcull);
#endif
    }

    uint64_t o2 = m_ld64(m, m_ldp32(m, 0x042d0ca0u));
    {
        uint64_t fn2 = m_ld64(m, m_ldp32(m, (uint32_t)o2) + 0xc0u);
        c->x[0] = o2;
        c->x[1] = x19;
#ifndef GAME_HOT_HLE_STANDALONE
        t51_scenemgr_dispatch(c, fn2, 0x02c94118ull);
#else
        t51_call(c, fn2, 0x02c94118ull);
#endif
    }

    uint64_t o3 = m_ld64(m, m_ldp32(m, 0x042d0c90u));
    {
        uint64_t fn3 = m_ld64(m, m_ldp32(m, (uint32_t)o3) + 0xc0u);
        c->x[0] = o3;
        c->x[1] = x19;
#ifndef GAME_HOT_HLE_STANDALONE
        t51_scenemgr_dispatch(c, fn3, 0x02c94134ull);
#else
        t51_call(c, fn3, 0x02c94134ull);
#endif
    }

    uint64_t o4 = m_ld64(m, m_ldp32(m, 0x042d0c50u));
    {
        uint64_t fn4 = m_ld64(m, m_ldp32(m, (uint32_t)o4) + 0xc0u);
        c->x[0] = o4;
        c->x[1] = x19;
#ifndef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect(t51_is_scenemgr_draw_noop(fn4), 1)) {
            return;
        }
        if (fn4 == 0x029ca240ull) {
            t51_tail_hle(c, hle_game_029ca240, 0x029ca240ull);
            return;
        }
#endif
        t51_tail_call(c, fn4);
    }
}

#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q10-5: Bit-exact disconnected NpadController fast-skip for 0x02c77740 (ControllerMgr::calc).
// Disassembly proof (0x02c75760 + 0x02c75800 + 0x02c75890 + 0x02c765c0 + 0x02c76600 + 0x02c768e0):
//   When a standard NpadController (vt+0x38 == 0x02c75800, vt+0x40 == 0x02c75890) has
//   [ctrl+0xbd8..0xbd9] == 0, its ControlDevice dev ([ctrl+0xc20]) is NULL or disconnected
//   (dev->vt+0x30 == 0x029b9890 && ([dev+0x17c] & 1) == 0 && buttons/sticks == 0 && RTTI guard
//   [*0x042d4f80] & 1 != 0), AND ctrl has already executed one full disconnected clear (cur/prev
//   buttons, trig, rel, sticks, gyro count/headers, +0xbd4 all zero), calling 0x02c75760 again
//   is 100% idempotent (writes identical zeros + 16x constant 0x02c768e0 fills, ZERO external writes!).
//   Eliminates ~10x cold 0x02c75890 + 160x cold 0x02c768e0 calls/frame on disconnected Wii U pads!
static uint32_t s_t51_disconn_clean_ctrls[16];

static inline int t51_ctrl_is_disconnected_std(const uint8_t *m, uint32_t ctrl32) {
    if (ctrl32 < (uint32_t)GUEST_LO || ctrl32 + 0xc30u > (uint32_t)GUEST_HI) {
        return 0;
    }
    uint32_t vt = m_ldp32(m, ctrl32);
    if (vt < (uint32_t)GUEST_LO || vt + 0x48u > (uint32_t)GUEST_HI) {
        return 0;
    }
    if (m_ld64(m, vt + 0x38u) != 0x02c75800ull ||
        m_ld64(m, vt + 0x40u) != 0x02c75890ull ||
        m_ld16(m, ctrl32 + 0xbd8u) != 0u) {
        return 0;
    }
    uint64_t dev64 = m_ld64(m, ctrl32 + 0xc20u);
    if (dev64 != 0ull) {
        if ((dev64 >> 32) != 0ull) {
            return 0;
        }
        uint32_t dev32 = (uint32_t)dev64;
        if (dev32 < (uint32_t)GUEST_LO || dev32 + 0x180u > (uint32_t)GUEST_HI) {
            return 0;
        }
        uint32_t dvt = m_ldp32(m, dev32);
        if (dvt < (uint32_t)GUEST_LO || dvt + 0x38u > (uint32_t)GUEST_HI) {
            return 0;
        }
        if (m_ld64(m, dvt + 0x30u) != 0x029b9890ull ||
            (m_ld8(m, dev32 + 0x17cu) & 1u) != 0u ||
            m_ld32(m, dev32 + 0x114u) != 0u ||
            m_ld64(m, dev32 + 0x120u) != 0ull ||
            m_ld64(m, dev32 + 0x128u) != 0ull) {
            return 0;
        }
        uint32_t guard_va = m_ldp32(m, 0x042d4f80u);
        if (guard_va < (uint32_t)GUEST_LO || guard_va >= (uint32_t)GUEST_HI ||
            (m_ld8(m, guard_va) & 1u) == 0u) {
            return 0;
        }
    }
    return 1;
}

static inline int t51_ctrl_state_is_clean_zero(const uint8_t *m, uint32_t ctrl32) {
    return (m_ld32(m, ctrl32 + 0x08u)  == 0u &&
            m_ld32(m, ctrl32 + 0xa8u)  == 0u &&
            m_ld32(m, ctrl32 + 0x8cu)  == 0u &&
            m_ld32(m, ctrl32 + 0x90u)  == 0u &&
            m_ld64(m, ctrl32 + 0x98u)  == 0ull &&
            m_ld64(m, ctrl32 + 0xa0u)  == 0ull &&
            m_ld64(m, ctrl32 + 0x138u) == 0ull &&
            m_ld64(m, ctrl32 + 0x140u) == 0ull &&
            m_ld64(m, ctrl32 + 0x148u) == 0ull &&
            m_ld32(m, ctrl32 + 0x150u) == 0u &&
            m_ld32(m, ctrl32 + 0xbd4u) == 0u);
}

static inline void t51_calc_ctrl_02c75760(Cpu *c, uint64_t ctrl64, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t ctrl32  = (uint32_t)ctrl64;
    uint32_t slot    = ((ctrl32 >> 6) ^ (ctrl32 >> 12)) & 15u;
    if ((ctrl64 >> 32) == 0ull && t51_ctrl_is_disconnected_std(m, ctrl32)) {
        if (s_t51_disconn_clean_ctrls[slot] == ctrl32 &&
            t51_ctrl_state_is_clean_zero(m, ctrl32)) {
            return;
        }
        c->x[0] = ctrl64;
        t51_call_hle(c, hle_game_02c75760, 0x02c75760ull, ret_lr);
        if (t51_ctrl_is_disconnected_std(c->mem, ctrl32) &&
            t51_ctrl_state_is_clean_zero(c->mem, ctrl32)) {
            s_t51_disconn_clean_ctrls[slot] = ctrl32;
        }
        return;
    }
    if (s_t51_disconn_clean_ctrls[slot] == ctrl32) {
        s_t51_disconn_clean_ctrls[slot] = 0u;
    }
    c->x[0] = ctrl64;
    t51_call_hle(c, hle_game_02c75760, 0x02c75760ull, ret_lr);
}
#endif

// 4.9: 0x02c77740 (109 insns): sead::ControllerMgr::calc (Wave Q10-5: skip clamped repeats & idle disconnected pads)
ACNH_HOT void hle_game_02c77740(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x19  = c->x[0];
    uint32_t mode = m_ld32(m, (uint32_t)x19 + 0x3d0u);

    if (mode != 0u) {
        uint32_t w2 = 0u;
        if (mode == 2u) {
            w2 = 8u;
        } else if (mode == 3u) {
            uint64_t o = m_ld64(m, (uint32_t)x19 + 0x3c8u);
            c->x[0] = o;
            t51_call(c, m_ld64(m, m_ldp32(m, (uint32_t)o) + 0x30u), 0x02c77790ull);
            w2 = ((c->x[0] & 1ull) != 0ull) ? 8u : 0u;
        } else if (mode == 4u) {
            uint64_t o = m_ld64(m, (uint32_t)x19 + 0x388u);
            c->x[0] = o;
            t51_call(c, m_ld64(m, m_ldp32(m, (uint32_t)o) + 0x30u), 0x02c777acull);
            w2 = ((c->x[0] & 1ull) != 0ull) ? 0u : 8u;
        }
        c->x[0] = x19;
        c->x[1] = 0ull;
        c->x[2] = (uint64_t)w2;
        t51_call(c, 0x02c775f0ull, 0x02c777c0ull);
    }

    // Slot 0x338: up to 9 NpadControllers (Wave Q10-5: skip redundant clamped i >= cnt
    // repeats on arr[0] and bit-exact skip clean disconnected controllers!)
    static const uint64_t k_lr_338[9] = {
        0x02c777e8ull, 0x02c77800ull, 0x02c7781cull,
        0x02c77834ull, 0x02c77850ull, 0x02c77868ull,
        0x02c77880ull, 0x02c77898ull, 0x02c778b4ull
    };
    {
        uint32_t arr0 = m_ldp32(m, (uint32_t)x19 + 0x338u);
#ifndef GAME_HOT_HLE_STANDALONE
        t51_calc_ctrl_02c75760(c, m_ld64(m, arr0), k_lr_338[0]);
        for (uint32_t i = 1u; i <= 8u; i++) {
            uint32_t cnt = m_ld32(m, (uint32_t)x19 + 0x330u);
            if (__builtin_expect(cnt <= i, 0)) {
                break;
            }
            uint32_t arr = m_ldp32(m, (uint32_t)x19 + 0x338u);
            t51_calc_ctrl_02c75760(c, m_ld64(m, arr + (i << 3)), k_lr_338[i]);
        }
#else
        c->x[0] = m_ld64(m, arr0);
        t51_call_hle(c, hle_game_02c75760, 0x02c75760ull, k_lr_338[0]);
        for (uint32_t i = 1u; i <= 8u; i++) {
            uint32_t cnt = m_ld32(m, (uint32_t)x19 + 0x330u);
            uint32_t arr = m_ldp32(m, (uint32_t)x19 + 0x338u);
            c->x[0] = m_ld64(m, arr + ((cnt > i) ? (i << 3) : 0u));
            t51_call_hle(c, hle_game_02c75760, 0x02c75760ull, k_lr_338[i]);
        }
#endif
    }
    // Slots 0x348, 0x358, 0x368, 0x378
    for (uint32_t off = 0x348u; off < 0x388u; off += 0x10u) {
        uint32_t arr = m_ldp32(m, (uint32_t)x19 + off);
#ifndef GAME_HOT_HLE_STANDALONE
        t51_calc_ctrl_02c75760(c, m_ld64(m, arr), 0x02c778d0ull);
#else
        c->x[0] = m_ld64(m, arr);
        t51_call_hle(c, hle_game_02c75760, 0x02c75760ull, 0x02c778d0ull);
#endif
    }

    c->x[0] = x19;
#ifdef GAME_HOT_HLE_STANDALONE
    t51_tail_call(c, 0x02c77900ull);
#endif
    // Verified 1-insn `ret` (0xd65f03c0) at 0x02c77900 in ACNH v1.0.0.
}

// Direct system tick getter: zero-hop rt_ticks() on Wii U, PLT 0x0320e420 on host/standalone tests.
ACNH_ALWAYS_INLINE uint64_t t51_get_system_tick(Cpu *c, uint64_t ret_lr) {
#if !defined(GAME_HOT_HLE_STANDALONE) && defined(__WIIU__)
    (void)c;
    (void)ret_lr;
    return rt_ticks();
#else
    t51_call(c, 0x0320e420ull, ret_lr);
    return c->x[0];
#endif
}

// Helper for 0x02977f20: exact vsync event wait loop (0x02978080/8108/8178)
static inline void t51_proc_reset_vsync_wait(Cpu *c, uint64_t x19,
                                             uint64_t lr_ev1, uint64_t lr_ev_loop,
                                             uint64_t lr_tick) {
    const uint8_t *m = c->mem;
    uint64_t ev = x19 + 0x210ull;
    c->x[0] = ev;
    t51_call(c, 0x0320f1a0ull, lr_ev1);
    uint32_t w8 = m_ld32(m, (uint32_t)x19 + 0xa0u);
    if (w8 < 2u) return;

    float k60  = t51_u32_to_f32(0x42700000u); // 60.0f @ 0x039d6108
    float k099 = t51_u32_to_f32(0x3f7d70a4u); // 0.99f @ 0x039d5db0
    float s0   = k60 / (float)w8;
    int64_t freq = (int64_t)m_ld64(m, m_ldp32(m, 0x042d1150u));
    s0 = (k099 / s0) * (float)freq;
    int64_t target_ticks = t51_fcvtzs_i64(s0);

    for (;;) {
        int64_t now  = (int64_t)t51_get_system_tick(c, lr_tick);
        int64_t diff = now - (int64_t)m_ld64(m, (uint32_t)x19 + 0xf8u);
        if (diff >= target_ticks) break;
        c->x[0] = ev;
        t51_call(c, 0x0320f1a0ull, lr_ev_loop);
    }
}

// 4.10: 0x02977f20 (220 insns): Framework::procReset_
ACNH_HOT void hle_game_02977f20(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x19 = c->x[0];

    uint32_t b242 = (uint32_t)m_ld8(m, (uint32_t)x19 + 0x242u);
    if ((~b242 & 3u) == 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
        // Suspend / sleep path: join prio-16 Core-2 audio worker before sleeping
        t51_join_audbg_c2_if_pending();
#endif
        float k60  = t51_u32_to_f32(0x42700000u);
        float s0   = ((float)m_ld32(m, (uint32_t)x19 + 0xa0u) * 0.5f) / k60;
        int64_t freq = (int64_t)m_ld64(m, m_ldp32(m, 0x042d1150u));
        int64_t x20  = t51_fcvtzs_i64(s0 * (float)freq);
        int64_t t_f8 = (int64_t)m_ld64(m, (uint32_t)x19 + 0xf8u);
        int64_t now  = (int64_t)t51_get_system_tick(c, 0x02977f80ull);
        int64_t rem  = (t_f8 - now) + x20;
        if (rem >= 1ll) {
            c->x[0] = (uint64_t)rem;
            t51_tail_call(c, 0x029a2f90ull);
        }
        return;
    }

    if (m_ld8(m, (uint32_t)x19 + 0x243u) == 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
        // Non-normal / shutdown frame reset: join cleanly
        t51_join_audbg_c2_if_pending();
#endif
        if (m_ld32(m, (uint32_t)x19 + 0xa0u) != 0u) {
            t51_proc_reset_vsync_wait(c, x19, 0x0297808cull, 0x029780d8ull, 0x029780dcull);
        }
    } else {
        if (m_ld8(m, (uint32_t)x19 + 0x241u) == 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
            WiiuMutex *pmtx = __atomic_load_n(&s_proc_reset_mtx, __ATOMIC_ACQUIRE);
            WiiuCond  *pcv  = __atomic_load_n(&s_proc_reset_cv,  __ATOMIC_ACQUIRE);
            if (__builtin_expect(pmtx != NULL && pcv != NULL, 1)) {
                wiiu_mutex_lock(pmtx);
                while (m_ld32(m, (uint32_t)x19 + 0x50u) == 2u &&
                       __atomic_load_n(m + (uint32_t)x19 + 0x241u, __ATOMIC_RELAXED) == 0u &&
                       !t51_rt_unwinding()) {
                    (void)wiiu_cond_timedwait_ns(pcv, pmtx, 1000000ull);
                }
                wiiu_mutex_unlock(pmtx);
                if (t51_rt_unwinding()) {
                    rt_unwind_point();
                }
            } else
#endif
            {
                int64_t freq = (int64_t)m_ld64(m, m_ldp32(m, 0x042d1150u));
                int64_t hi   = t51_smulh(freq, (int64_t)0x20c49ba5e353f7cfll);
                int64_t dur  = (hi >> 7) + (int64_t)((uint64_t)hi >> 63);
                while (m_ld32(m, (uint32_t)x19 + 0x50u) == 2u) {
                    c->x[0] = (uint64_t)dur;
                    t51_call(c, 0x029a2f90ull, 0x02977fecull);
                    if (m_ld8(m, (uint32_t)x19 + 0x241u) != 0u) break;
                }
            }
        }

        uint64_t mtx = m_ld64(m, m_ldp32(m, 0x042e7ad8u)) + 0x118ull;
        c->x[0] = mtx;
        t51_call_hle(c, hle_game_029a25a0, 0x029a25a0ull, 0x0297800cull);

        uint64_t cb160 = m_ld64(m, (uint32_t)x19 + 0x160u);
        if (cb160 != 0ull) {
            c->x[0] = 0ull;
            t51_call(c, cb160, 0x0297801cull);
        }

        if (m_ld8(m, (uint32_t)x19 + 0xbeu) != 0u) {
            // Keep nvnSyncWait (0x043189f8) going through rt_dispatch for unwind/sched points!
            c->x[0] = m_ld64(m, (uint32_t)x19 + 0x1f0u);
            c->x[1] = ~0ull;
            t51_call(c, m_ld64(m, m_ldp32(m, 0x043189f8u)), 0x0297803cull);

            if (m_ld32(m, (uint32_t)x19 + 0x50u) != 2u) {
                t51_proc_reset_vsync_wait(c, x19, 0x02978114ull, 0x02978160ull, 0x02978164ull);
            } else {
                int8_t s245 = (int8_t)m_ld8(m, (uint32_t)x19 + 0x245u);
                if (s245 == -1) {
                    int64_t now  = (int64_t)t51_get_system_tick(c, 0x02978230ull);
                    int64_t t140 = (int64_t)m_ld64(m, (uint32_t)x19 + 0x140u);
                    int64_t t148 = (int64_t)m_ld64(m, (uint32_t)x19 + 0x148u);
                    int64_t diff = now - t140;
                    uint64_t p158 = m_ld64(m, (uint32_t)x19 + 0x158u);
                    if (m_ld8(m, (uint32_t)p158 + 0x49u) == 2u) {
                        if (diff > t148) {
                            c->x[0] = p158;
                            c->x[1] = 3ull;
                            t51_call(c, 0x0297f2e0ull, 0x02978258ull);
                        }
                    } else if (diff < t148) {
                        int64_t t138 = (int64_t)m_ld64(m, (uint32_t)x19 + 0x138u);
                        int64_t t150 = (int64_t)m_ld64(m, (uint32_t)x19 + 0x150u);
                        if ((t140 - t138) > t150 && m_ld32(m, (uint32_t)p158 + 0x20u) == 1u) {
                            c->x[0] = p158;
                            c->x[1] = 2ull;
                            t51_call(c, 0x0297f2e0ull, 0x02978324ull);
                        }
                    }
                } else if (s245 == 1) {
                    uint64_t p158 = m_ld64(m, (uint32_t)x19 + 0x158u);
                    if (m_ld8(m, (uint32_t)p158 + 0x49u) != 3u) {
                        c->x[0] = p158;
                        c->x[1] = 3ull;
                        t51_call(c, 0x0297f2e0ull, 0x02978274ull);
                    }
                    m_st8(m, (uint32_t)x19 + 0xbeu, 0u);
                    m_st8(m, (uint32_t)x19 + 0x245u, 0xffu);
                } else if (s245 == 0) {
                    uint64_t p158 = m_ld64(m, (uint32_t)x19 + 0x158u);
                    if (m_ld8(m, (uint32_t)p158 + 0x49u) != 2u) {
                        c->x[0] = p158;
                        c->x[1] = 2ull;
                        t51_call(c, 0x0297f2e0ull, 0x02978274ull);
                    }
                    m_st8(m, (uint32_t)x19 + 0xbeu, 0u);
                    m_st8(m, (uint32_t)x19 + 0x245u, 0xffu);
                } else {
                    m_st8(m, (uint32_t)x19 + 0x245u, 0xffu);
                }

                uint64_t p158_a = m_ld64(m, (uint32_t)x19 + 0x158u);
#ifndef GAME_HOT_HLE_STANDALONE
                // Wave Q4 Rank 6 + Wave Q13: Inline 0x0297f250 (7i nvnWindowAcquireTexture thunk)
                // and invoke nvnWindowAcquireTexture directly via its parity-guarded C bridge
                // (nvnSyncWait right before/after keeps unwind/sched points intact!).
                {
                    uint32_t p32 = (uint32_t)p158_a;
                    c->x[0] = m_ld64(m, p32 + 0x10u);
                    c->x[1] = m_ld64(m, p32 + 0x18u);
                    c->x[2] = p158_a + 0x20ull;
                    uint32_t slot = s_t51_slot_nvnWindowAcquireTexture;
                    if (__builtin_expect(slot == 0u, 0)) {
                        slot = m_ldp32(m, 0x04317f18u);
                        s_t51_slot_nvnWindowAcquireTexture = slot;
                    }
                    uint32_t fn_lo = m_ld32(m, slot);
                    uint32_t fn_hi = m_ld32(m, slot + 4u);
                    if (__builtin_expect(s_t51_fn_nvnWindowAcquireTexture != NULL &&
                                         s_t51_va_nvnWindowAcquireTexture != 0u &&
                                         fn_lo == s_t51_va_nvnWindowAcquireTexture &&
                                         fn_hi == 0u, 1)) {
                        uint64_t saved_lr = c->x[30];
                        c->x[30] = 0x02978288ull;
                        s_t51_fn_nvnWindowAcquireTexture(c);
                        c->x[30] = saved_lr;
                    } else {
                        t51_call(c, ((uint64_t)fn_hi << 32) | (uint64_t)fn_lo, 0x02978288ull);
                    }
                }
#else
                c->x[0] = p158_a;
                t51_call(c, 0x0297f250ull, 0x02978288ull);
#endif
                m_st64(m, (uint32_t)x19 + 0x138u, t51_get_system_tick(c, 0x0297828cull));

                uint64_t p158_b = m_ld64(m, (uint32_t)x19 + 0x158u);
#ifndef GAME_HOT_HLE_STANDALONE
                // Wave Q4 Rank 6: Inline 0x0297f270 (6i nvnSyncWait thunk; keeps NVN dispatch!)
                c->x[0] = m_ld64(m, (uint32_t)p158_b + 0x18u);
                c->x[1] = ~0ull;
                t51_call(c, m_ld64(m, m_ldp32(m, 0x043189f8u)), 0x02978298ull);
#else
                c->x[0] = p158_b;
                t51_call(c, 0x0297f270ull, 0x02978298ull);
#endif
                m_st64(m, (uint32_t)x19 + 0x140u, t51_get_system_tick(c, 0x0297829cull));
            }
        } else {
            if (m_ld32(m, (uint32_t)x19 + 0x50u) == 2u) {
                uint64_t p158_c = m_ld64(m, (uint32_t)x19 + 0x158u);
#ifndef GAME_HOT_HLE_STANDALONE
                // Wave Q4 Rank 6: Inline 0x0297f270 (6i nvnSyncWait thunk; keeps NVN dispatch!)
                c->x[0] = m_ld64(m, (uint32_t)p158_c + 0x18u);
                c->x[1] = ~0ull;
                t51_call(c, m_ld64(m, m_ldp32(m, 0x043189f8u)), 0x02978104ull);
#else
                c->x[0] = p158_c;
                t51_call(c, 0x0297f270ull, 0x02978104ull);
#endif
            } else {
                t51_proc_reset_vsync_wait(c, x19, 0x02978184ull, 0x029781d0ull, 0x029781d4ull);
            }
            c->x[0] = m_ld64(m, (uint32_t)x19 + 0x1f0u);
            c->x[1] = ~0ull;
            t51_call(c, m_ld64(m, m_ldp32(m, 0x043189f8u)), 0x029781fcull);

            uint8_t b245 = m_ld8(m, (uint32_t)x19 + 0x245u);
            if (b245 != 0xffu) {
                m_st8(m, (uint32_t)x19 + 0xbeu, 1u);
                if (b245 == 2u) {
                    m_st8(m, (uint32_t)x19 + 0x245u, 0xffu);
                }
            }
        }

        uint64_t cb160_end = m_ld64(m, (uint32_t)x19 + 0x160u);
        if (cb160_end != 0ull) {
            c->x[0] = 1ull;
            t51_call(c, cb160_end, 0x029782b0ull);
        }

        c->x[0] = mtx;
        t51_call_hle(c, hle_game_029a25c0, 0x029a25c0ull, 0x029782b8ull);
    }

    {
        uint64_t p158_d = m_ld64(m, (uint32_t)x19 + 0x158u);
#ifndef GAME_HOT_HLE_STANDALONE
        // Wave Q4 Rank 6: Inline 0x0297f350 (17i conditional nvnWindowSetCrop; 99.99% no-op!)
        uint32_t p32 = (uint32_t)p158_d;
        if (__builtin_expect(m_ld8(m, p32 + 0x4au) != 0u, 0)) {
            c->x[0] = m_ld64(m, p32 + 0x10u);
            c->x[1] = (uint64_t)m_ld32(m, p32 + 0x4cu);
            c->x[2] = (uint64_t)m_ld32(m, p32 + 0x50u);
            c->x[3] = (uint64_t)m_ld32(m, p32 + 0x54u);
            c->x[4] = (uint64_t)m_ld32(m, p32 + 0x58u);
            t51_call(c, m_ld64(m, m_ldp32(m, 0x04317f38u)), 0x0297f384ull);
            m_st8(m, p32 + 0x4au, 0u);
        }
#else
        c->x[0] = p158_d;
        t51_call(c, 0x0297f350ull, 0x029782c0ull);
#endif
    }

    if (m_ld8(m, (uint32_t)x19 + 0xc0u) != 0u) {
        uint64_t gfx_mgr = m_ld64(m, m_ldp32(m, 0x042e7ad8u));
#ifndef GAME_HOT_HLE_STANDALONE
        // Wave Q4 Rank 6: Inline 0x02980120 (9i conditional nvnDeviceSetWindowOriginMode/present)
        if (__builtin_expect(m_ld8(m, (uint32_t)gfx_mgr + 0x201u) != 0u, 0)) {
            c->x[0] = m_ld64(m, (uint32_t)gfx_mgr + 0x30u);
            c->x[1] = 5ull;
            t51_tail_call(c, m_ld64(m, m_ldp32(m, 0x04317d70u)));
        }
#else
        c->x[0] = gfx_mgr;
        t51_tail_call(c, 0x02980120ull);
#endif
    }
}

// ============================================================================
// Group 5 — Wave O Cut C3: Dead SEAD_ASSERT_MSG -> VSNPrintf HLE Pack (10 PCs)
//   All 10 functions format a SEAD_ASSERT_MSG string onto a local stack buffer
//   via 0x02990820 / 0x01012860 and immediately discard it on return.
//   On Wii U (!GAME_HOT_HLE_STANDALONE), the dead stack VSNPrintf is elided;
//   under GAME_HOT_HLE_STANDALONE it is preserved verbatim for Unicorn 0-diff!
// ============================================================================

#ifdef GAME_HOT_HLE_STANDALONE
// Exact dead-assert local-stack FixedSafeString<256>::format(0x039b23d4, arg_x2) helper
static inline void t51_dead_assert_fmt256(Cpu *c, uint32_t sp, uint64_t arg_x2, uint64_t ret_lr) {
    uint8_t *m = c->mem;
    uint32_t str_va = sp + 8u;
    uint64_t vt0    = (uint64_t)m_ldp32(m, 0x042d0670u) + 0x10ull;
    uint64_t buf_va = (uint64_t)(str_va + 0x14u);
    m_st64(m, str_va, vt0);
    m_st64(m, str_va + 8u, buf_va);
    m_st32(m, str_va + 0x10u, 0x100u);
    m_st8(m, (uint32_t)buf_va + 0xffu, 0u);
    m_st8(m, m_ldp32(m, str_va + 8u), m_ld8(m, m_ldp32(m, 0x042d0660u)));
    m_st64(m, str_va, (uint64_t)m_ldp32(m, 0x042d07a0u) + 0x10ull);
    c->x[0] = (uint64_t)str_va;
    c->x[1] = 0x039b23d4ull;
    c->x[2] = arg_x2;
    t51_call(c, 0x02990820ull, ret_lr);
}

static inline uint64_t t51_dead_assert_ctx_name(const uint8_t *m, uint32_t base_va, uint32_t off) {
    uint32_t p = m_ldp32(m, base_va + off);
    p = m_ldp32(m, p + 0x10u);
    p = m_ldp32(m, p + 8u);
    int64_t d1 = (int64_t)(int32_t)m_ld32(m, p + 0x24u);
    int64_t d2 = (int64_t)(int32_t)m_ld32(m, p + 8u);
    return (uint64_t)((int64_t)p + d1 + d2);
}
#endif

// 5.1: 0x02f20c80 — setIntParamByName (dead assert on idx < 0)
ACNH_HOT void hle_game_02f20c80(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w20 = (uint32_t)c->x[2];
    uint64_t vfn = m_ld64(m, m_ldp32(m, x19) + 0x1e8u);
    t51_call(c, vfn, 0x02f20ca8ull);
    int32_t idx = (int32_t)(uint32_t)c->x[0];
    if (__builtin_expect(idx >= 0, 1)) {
        uint32_t cap = m_ld32(m, x19 + 0x20u);
        uint32_t arr = m_ldp32(m, x19 + 0x28u);
        uint32_t off = (cap > (uint32_t)idx) ? ((uint32_t)idx << 2) : 0u;
        m_st32(m, arr + off, w20);
        return;
    }
#ifdef GAME_HOT_HLE_STANDALONE
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x150ull);
    c->sp = (uint64_t)sp;
    t51_dead_assert_fmt256(c, sp, m_ld64(m, x19 + 8u), 0x02f20d28ull);
    c->sp = saved_sp;
#endif
}

// 5.2: 0x02f20da0 — setFloatParamByName (dead assert on idx < 0)
ACNH_HOT void hle_game_02f20da0(Cpu *c) {
    uint8_t *m      = c->mem;
    uint32_t x19    = (uint32_t)c->x[0];
    uint32_t val_u  = le_ld32(c->v[0].b);
    uint64_t vfn    = m_ld64(m, m_ldp32(m, x19) + 0x1f0u);
    t51_call(c, vfn, 0x02f20dc8ull);
    int32_t idx = (int32_t)(uint32_t)c->x[0];
    if (__builtin_expect(idx >= 0, 1)) {
        uint32_t cap = m_ld32(m, x19 + 0x30u);
        uint32_t arr = m_ldp32(m, x19 + 0x38u);
        uint32_t off = (cap > (uint32_t)idx) ? ((uint32_t)idx << 2) : 0u;
        m_st32(m, arr + off, val_u);
        return;
    }
#ifdef GAME_HOT_HLE_STANDALONE
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x150ull);
    c->sp = (uint64_t)sp;
    t51_dead_assert_fmt256(c, sp, m_ld64(m, x19 + 8u), 0x02f20e48ull);
    c->sp = saved_sp;
#endif
}

// 5.3: 0x02f27e80 — ASModel::getBonePosPtr (dead assert on OOB or null)
ACNH_HOT void hle_game_02f27e80(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    int32_t  w1  = (int32_t)(uint32_t)c->x[1];
    if (w1 >= 0) {
        int32_t cnt = (int32_t)m_ld32(m, x19 + 0x18u);
        if (cnt > w1) {
            if ((m_ld8(m, x19 + 0x1d09u) & 4u) != 0u) {
                c->x[0] = m_ld64(m, 0x042d06b0u);
                return;
            }
            uint64_t arr  = m_ld64(m, x19 + 0x20u);
            uint64_t elem = ((uint32_t)cnt > (uint32_t)w1)
                                ? (arr + ((uint64_t)(int64_t)w1 << 4))
                                : arr;
            uint64_t p0  = m_ld64(m, (uint32_t)elem);
            uint64_t p28 = m_ld64(m, (uint32_t)p0 + 0x28u);
            if (p28 != 0ull) {
                c->x[0] = p28 + 0xcull;
                return;
            }
        }
    }
#ifdef GAME_HOT_HLE_STANDALONE
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x140ull);
    c->sp = (uint64_t)sp;
    t51_dead_assert_fmt256(c, sp, t51_dead_assert_ctx_name(m, x19, 0x50u), 0x02f27f88ull);
    c->sp = saved_sp;
#endif
    c->x[0] = m_ld64(m, 0x042d06b0u);
}

// 5.4: 0x02f28e80 — AnimEventRecorder::allocTrigger (dead assert on full)
ACNH_HOT void hle_game_02f28e80(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    int32_t  cur = (int32_t)m_ld32(m, x19 + 0x98u);
    int32_t  cap = (int32_t)m_ld32(m, x19);
    if (__builtin_expect(cur < cap, 1)) {
        uint64_t arr = m_ld64(m, x19 + 8u);
        uint64_t dst = ((uint32_t)cap > (uint32_t)cur)
                           ? (arr + (uint64_t)(int64_t)cur * 0x18ull)
                           : arr;
        m_st32(m, x19 + 0x98u, (uint32_t)(cur + 1));
        m_st64(m, (uint32_t)dst, c->x[1]);
        m_st32(m, (uint32_t)dst + 0x08u, le_ld32(c->v[0].b));
        m_st32(m, (uint32_t)dst + 0x0cu, le_ld32(c->v[1].b));
        m_st32(m, (uint32_t)dst + 0x10u, le_ld32(c->v[2].b));
        m_st32(m, (uint32_t)dst + 0x14u, le_ld32(c->v[3].b));
        c->x[0] = dst;
        return;
    }
#ifdef GAME_HOT_HLE_STANDALONE
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x140ull);
    c->sp = (uint64_t)sp;
    t51_dead_assert_fmt256(c, sp, t51_dead_assert_ctx_name(m, x19, 0x90u), 0x02f28f5cull);
    c->sp = saved_sp;
#endif
    c->x[0] = 0ull;
}

// 5.5: 0x02f28f70 — AnimEventRecorder::addTriggerEvent (dead assert on full)
ACNH_HOT void hle_game_02f28f70(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t x19_32 = (uint32_t)x19;
    uint64_t x21 = c->x[1];
    uint64_t x20 = c->x[2];
    uint64_t x22 = c->x[3];
    int32_t  cnt = (int32_t)m_ld32(m, x19_32 + 0x9cu);
    int32_t  cap = (int32_t)m_ld32(m, x19_32 + 0x10u);

    if (__builtin_expect(cnt >= cap, 0)) {
#ifdef GAME_HOT_HLE_STANDALONE
        uint64_t saved_sp = c->sp;
        uint32_t sp = (uint32_t)(saved_sp - 0x170ull);
        c->sp = (uint64_t)sp;
        t51_dead_assert_fmt256(c, sp, t51_dead_assert_ctx_name(m, x19_32, 0x90u), 0x02f290d0ull);
        c->sp = saved_sp;
#endif
        return;
    }

    int32_t  id   = (int32_t)m_ld32(m, (uint32_t)x21 + 4u);
    uint32_t bit  = 1u << ((uint32_t)id & 31u);
    uint32_t mask = m_ld32(m, (uint32_t)((int64_t)x19_32 + ((int64_t)(id >> 5) << 2) + 0x30ll));
    if ((mask & bit) != 0u) {
        uint64_t g = m_ld64(m, m_ldp32(m, 0x042d4110u));
        uint32_t gm = m_ld32(m, (uint32_t)((int64_t)(uint32_t)g + ((int64_t)(id >> 5) << 2) + 0xd4ll));
        if ((gm & bit) == 0u && cnt >= 1) {
            uint32_t w23 = m_ldp32(m, x19_32 + 0x18u);
            c->x[0] = x19;
            c->x[1] = m_ld64(m, w23 + 0x10u);
            c->x[2] = m_ld64(m, w23);
            c->x[3] = x22;
            c->x[4] = x21;
            t51_call(c, 0x02f29190ull, 0x02f29108ull);
            int matched = ((c->x[0] & 1ull) != 0ull);
            if (!matched) {
                uint64_t i = 1ull;
                uint64_t off = 0x20ull;
                for (;;) {
                    cnt = (int32_t)m_ld32(m, x19_32 + 0x9cu);
                    cap = (int32_t)m_ld32(m, x19_32 + 0x10u);
                    if ((int64_t)i >= (int64_t)cnt) {
                        break;
                    }
                    uint64_t arr = m_ld64(m, x19_32 + 0x18u);
                    w23 = (i < (uint64_t)(uint32_t)cap) ? (uint32_t)(arr + off) : (uint32_t)arr;
                    c->x[0] = x19;
                    c->x[1] = m_ld64(m, w23 + 0x10u);
                    c->x[2] = m_ld64(m, w23);
                    c->x[3] = x22;
                    c->x[4] = x21;
                    t51_call(c, 0x02f29190ull, 0x02f2914cull);
                    i++;
                    off += 0x20ull;
                    if ((c->x[0] & 1ull) != 0ull) {
                        matched = 1;
                        break;
                    }
                }
            }
            if (matched) {
                float s0 = m_ldf32(m, (uint32_t)x20 + 0x10u);
                float s1 = m_ldf32(m, w23 + 0x18u);
                float s2 = m_ldf32(m, w23 + 0x1cu);
                m_stf32(m, w23 + 0x18u, s0 + s1);
                float s0b = m_ldf32(m, (uint32_t)x20 + 0x10u);
                if (s2 < s0b) {
                    m_st64(m, w23 + 8u, x20);
                    m_st32(m, w23 + 0x1cu, m_ld32(m, (uint32_t)x20 + 0x10u));
                }
                return;
            }
        }
    }

    m_st32(m, x19_32 + 0x9cu, (uint32_t)(cnt + 1));
    uint64_t arr = m_ld64(m, x19_32 + 0x18u);
    uint64_t dst = ((uint32_t)cap > (uint32_t)cnt)
                       ? (arr + ((uint64_t)(int64_t)cnt << 5))
                       : arr;
    m_st64(m, (uint32_t)dst + 0x00u, x21);
    m_st64(m, (uint32_t)dst + 0x08u, x20);
    m_st64(m, (uint32_t)dst + 0x10u, x22);
    m_st32(m, (uint32_t)dst + 0x18u, m_ld32(m, (uint32_t)x20 + 0x10u));
    m_st32(m, (uint32_t)dst + 0x1cu, m_ld32(m, (uint32_t)x20 + 0x10u));

    uint32_t id2 = m_ld32(m, (uint32_t)x21 + 4u);
    if (id2 <= 0x7fu) {
        uint32_t off = (id2 >> 3) & 0x1ffffffcu;
        uint32_t cur = m_ld32(m, x19_32 + off + 0x30u);
        m_st32(m, x19_32 + off + 0x30u, cur | (1u << (id2 & 31u)));
    }
}

// 5.6: 0x02f296c0 — AnimEventRecorder::allocHold (dead assert on full)
ACNH_HOT void hle_game_02f296c0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    int32_t  cur = (int32_t)m_ld32(m, x19 + 0xa8u);
    int32_t  cap = (int32_t)m_ld32(m, x19 + 0x70u);
    if (__builtin_expect(cur < cap, 1)) {
        m_st32(m, x19 + 0xa8u, (uint32_t)(cur + 1));
        uint64_t arr = m_ld64(m, x19 + 0x78u);
        c->x[0] = ((uint32_t)cap > (uint32_t)cur)
                      ? (arr + (uint64_t)(int64_t)cur * 0x1cull)
                      : arr;
        return;
    }
#ifdef GAME_HOT_HLE_STANDALONE
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x140ull);
    c->sp = (uint64_t)sp;
    t51_dead_assert_fmt256(c, sp, t51_dead_assert_ctx_name(m, x19, 0x90u), 0x02f29788ull);
    c->sp = saved_sp;
#endif
    c->x[0] = 0ull;
}

// 5.7: 0x02662620 — ModelComp::queryAnimEventA (dead assert on invalid slot)
ACNH_HOT void hle_game_02662620(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t w19 = (uint32_t)c->x[1];
    uint64_t x20 = c->x[2];
    uint32_t w3  = (uint32_t)c->x[3];
    uint64_t x21 = m_ld64(m, x0 + 0x70u);

    uint32_t cap = (x21 != 0ull) ? m_ld32(m, (uint32_t)x21 + 0x18u) : 0u;
    uint32_t idx = (cap > w3) ? w3 : 0u;
    if (x20 != 0ull) {
        m_st64(m, (uint32_t)x20 + 0x00u, 0ull);
        m_st64(m, (uint32_t)x20 + 0x08u, 0ull);
        m_st64(m, (uint32_t)x20 + 0x10u, 0ull);
        m_st64(m, (uint32_t)x20 + 0x18u, 0ull);
        x21 = m_ld64(m, x0 + 0x70u);
    }

    int32_t n18 = (int32_t)m_ld32(m, (uint32_t)x21 + 0x18u);
    if (__builtin_expect((int32_t)idx < 0 || n18 <= (int32_t)idx, 0)) {
#ifdef GAME_HOT_HLE_STANDALONE
        uint64_t saved_sp = c->sp;
        uint32_t sp = (uint32_t)(saved_sp - 0x160ull);
        c->sp = (uint64_t)sp;
        t51_dead_assert_fmt256(c, sp, t51_dead_assert_ctx_name(m, (uint32_t)x21, 0x50u), 0x02662770ull);
        c->sp = saved_sp;
#endif
        c->x[0] = 0ull;
        return;
    }

    uint64_t arr  = m_ld64(m, (uint32_t)x21 + 0x20u);
    uint64_t elem = ((uint32_t)n18 > idx) ? (arr + ((uint64_t)(int64_t)(int32_t)idx << 4)) : arr;
    uint64_t sub  = m_ld64(m, m_ldp32(m, (uint32_t)elem) + 0x98u);
    if (sub == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t bit  = 1u << (w19 & 31u);
    uint32_t mask = m_ld32(m, (uint32_t)((int64_t)(uint32_t)sub + ((int64_t)((int32_t)w19 >> 5) << 2) + 0x30ll));
    if ((mask & bit) == 0u) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t cnt = m_ld32(m, (uint32_t)sub + 0x9cu);
    if (cnt == 0u) {
        c->x[0] = 0ull;
        return;
    }
    uint64_t sarr = m_ld64(m, (uint32_t)sub + 0x18u);
    uint32_t scap = m_ld32(m, (uint32_t)sub + 0x10u);
    for (uint32_t i = 0u; i < cnt; i++) {
        uint32_t ent = (i < scap) ? (uint32_t)(sarr + ((uint64_t)i << 5)) : (uint32_t)sarr;
        if (ent != 0u && m_ld32(m, m_ldp32(m, ent) + 4u) == w19) {
            if (x20 != 0ull) {
                c->x[0] = sub;
                c->x[1] = (uint64_t)ent;
                t51_call(c, 0x02f297a0ull, 0x026627e0ull);
                m_st64(m, (uint32_t)x20 + 0x00u, c->x[0]);
                m_st32(m, (uint32_t)x20 + 0x08u, cnt);
                m_st32(m, (uint32_t)x20 + 0x0cu, w19);
                m_st64(m, (uint32_t)x20 + 0x10u, sub);
                m_st64(m, (uint32_t)x20 + 0x18u, (uint64_t)ent);
            }
            c->x[0] = 1ull;
            return;
        }
    }
    c->x[0] = 0ull;
}

// 5.8: 0x02662800 — ModelComp::queryAnimEventB (dead assert on invalid slot)
ACNH_HOT void hle_game_02662800(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t w19 = (uint32_t)c->x[1];
    uint64_t x20 = c->x[2];
    uint32_t w3  = (uint32_t)c->x[3];
    uint64_t x21 = m_ld64(m, x0 + 0x70u);

    uint32_t cap = (x21 != 0ull) ? m_ld32(m, (uint32_t)x21 + 0x18u) : 0u;
    uint32_t idx = (cap > w3) ? w3 : 0u;
    if (x20 != 0ull) {
        m_st64(m, (uint32_t)x20 + 0x00u, 0ull);
        m_st64(m, (uint32_t)x20 + 0x08u, 0ull);
        m_st64(m, (uint32_t)x20 + 0x10u, 0ull);
        m_st64(m, (uint32_t)x20 + 0x18u, 0ull);
        x21 = m_ld64(m, x0 + 0x70u);
    }

    int32_t n18 = (int32_t)m_ld32(m, (uint32_t)x21 + 0x18u);
    if (__builtin_expect((int32_t)idx < 0 || n18 <= (int32_t)idx, 0)) {
#ifdef GAME_HOT_HLE_STANDALONE
        uint64_t saved_sp = c->sp;
        uint32_t sp = (uint32_t)(saved_sp - 0x160ull);
        c->sp = (uint64_t)sp;
        t51_dead_assert_fmt256(c, sp, t51_dead_assert_ctx_name(m, (uint32_t)x21, 0x50u), 0x02662958ull);
        c->sp = saved_sp;
#endif
        c->x[0] = 0ull;
        return;
    }

    uint64_t arr  = m_ld64(m, (uint32_t)x21 + 0x20u);
    uint64_t elem = ((uint32_t)n18 > idx) ? (arr + ((uint64_t)(int64_t)(int32_t)idx << 4)) : arr;
    uint64_t sub  = m_ld64(m, m_ldp32(m, (uint32_t)elem) + 0x98u);
    if (sub == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t bit  = 1u << (w19 & 31u);
    uint32_t mask = m_ld32(m, (uint32_t)((int64_t)(uint32_t)sub + ((int64_t)((int32_t)w19 >> 5) << 2) + 0x40ll));
    if ((mask & bit) == 0u) {
        c->x[0] = 0ull;
        return;
    }
    int32_t cnt = (int32_t)m_ld32(m, (uint32_t)sub + 0xa0u);
    if (cnt < 1) {
        c->x[0] = 0ull;
        return;
    }
    uint64_t sarr = m_ld64(m, (uint32_t)sub + 0x28u);
    uint32_t scap = m_ld32(m, (uint32_t)sub + 0x20u);
    for (int32_t i = 0; i < cnt; i++) {
        uint32_t ent = ((uint32_t)i < scap)
                           ? (uint32_t)(sarr + (uint64_t)(uint32_t)i * 0x28ull)
                           : (uint32_t)sarr;
        if (ent != 0u && m_ld32(m, m_ldp32(m, ent) + 4u) == w19) {
            if (x20 != 0ull) {
                c->x[0] = sub;
                c->x[1] = (uint64_t)ent;
                t51_call(c, 0x02f297e0ull, 0x026629c8ull);
                m_st64(m, (uint32_t)x20 + 0x00u, c->x[0]);
                m_st32(m, (uint32_t)x20 + 0x08u, (uint32_t)cnt);
                m_st32(m, (uint32_t)x20 + 0x0cu, w19);
                m_st64(m, (uint32_t)x20 + 0x10u, sub);
                m_st64(m, (uint32_t)x20 + 0x18u, (uint64_t)ent);
            }
            c->x[0] = 1ull;
            return;
        }
    }
    c->x[0] = 0ull;
}

// 5.9: 0x02661d10 — ModelComp::getAnimFrame (dead assert on invalid slot)
ACNH_HOT void hle_game_02661d10(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t w1  = (uint32_t)c->x[1];
    if (m_ld8(m, x0 + 0xa6u) == 0u) {
        v_set32(&c->v[0], 0u);
        return;
    }
    uint32_t w19 = m_ldp32(m, x0 + 0x70u);
    uint32_t n18 = (w19 != 0u) ? m_ld32(m, w19 + 0x18u) : 0u;
    uint32_t idx = (n18 > w1) ? w1 : 0u;
    if (__builtin_expect((int32_t)idx >= 0 && (int32_t)n18 > (int32_t)idx, 1)) {
        uint64_t arr  = m_ld64(m, w19 + 0x20u);
        uint64_t elem = (n18 > idx) ? (arr + ((uint64_t)(int64_t)(int32_t)idx << 4)) : arr;
        c->x[0] = m_ld64(m, (uint32_t)elem);
        t51_tail_call(c, 0x02f24270ull);
        return;
    }
#ifdef GAME_HOT_HLE_STANDALONE
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x140ull);
    c->sp = (uint64_t)sp;
    t51_dead_assert_fmt256(c, sp, t51_dead_assert_ctx_name(m, w19, 0x50u), 0x02661df4ull);
    c->sp = saved_sp;
#endif
    v_set32(&c->v[0], 0u);
}

// 5.10: 0x02ab4570 — gsys::Model assert-only formatter (100% pure dead-assert on Wii U!)
ACNH_HOT void hle_game_02ab4570(Cpu *c) {
#ifndef GAME_HOT_HLE_STANDALONE
    (void)c;
    return;
#else
    uint8_t *m = c->mem;
    if (c->x[3] == 0ull) return;
    uint64_t x19 = (uint64_t)(uint32_t)c->x[1];
    uint32_t w2  = (uint32_t)c->x[2];
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0xc70ull);
    c->sp = (uint64_t)sp;

    if (w2 == 4u) {
        uint32_t s838 = sp + 0x838u;
        m_st64(m, s838 + 8u, (uint64_t)(s838 + 0x14u));
        m_st32(m, s838 + 0x10u, 0x400u);
        m_st64(m, s838, (uint64_t)m_ldp32(m, 0x042d0670u) + 0x10ull);
        m_st8(m, s838 + 0x14u + 0x3ffu, 0u);
        m_st8(m, m_ldp32(m, s838 + 8u), m_ld8(m, m_ldp32(m, 0x042d0660u)));
        m_st64(m, s838, (uint64_t)m_ldp32(m, 0x042d1740u) + 0x10ull);
        c->x[0] = (uint64_t)(sp + 0x420u);
        c->x[1] = 0x0397de1full;
        c->x[2] = m_ld64(m, 0x041ae8b0u + (uint32_t)(x19 << 3));
        t51_call(c, 0x01012860ull, 0x02ab45fcull);
    } else {
        uint64_t off = x19 << 3;
        c->x[0] = (uint64_t)(sp + 8u);
        c->x[1] = 0x039b4f2dull;
        c->x[2] = m_ld64(m, 0x041ae838u + (uint32_t)off);
        c->x[3] = m_ld64(m, 0x041ae890u + (w2 << 3));
        t51_call(c, 0x01012860ull, 0x02ab4634ull);

        uint32_t s838 = sp + 0x838u;
        m_st64(m, s838 + 8u, (uint64_t)(s838 + 0x14u));
        m_st32(m, s838 + 0x10u, 0x400u);
        m_st64(m, s838, (uint64_t)m_ldp32(m, 0x042d0670u) + 0x10ull);
        m_st8(m, s838 + 0x14u + 0x3ffu, 0u);
        m_st8(m, m_ldp32(m, s838 + 8u), m_ld8(m, m_ldp32(m, 0x042d0660u)));
        uint64_t s_name = m_ld64(m, 0x041ae8b0u + (uint32_t)off);
        m_st64(m, s838, (uint64_t)m_ldp32(m, 0x042d1740u) + 0x10ull);

        uint64_t vfn1 = m_ld64(m, m_ldp32(m, sp + 8u) + 0x18u);
        c->x[0] = (uint64_t)(sp + 8u);
        t51_call(c, vfn1, 0x02ab46a0ull);

        c->x[0] = (uint64_t)(sp + 0x420u);
        c->x[1] = 0x0399e587ull;
        c->x[2] = s_name;
        c->x[3] = m_ld64(m, sp + 0x10u);
        t51_call(c, 0x01012860ull, 0x02ab46b8ull);
    }

    uint64_t vfn2 = m_ld64(m, m_ldp32(m, sp + 0x420u) + 0x18u);
    c->x[0] = (uint64_t)(sp + 0x420u);
    t51_call(c, vfn2, 0x02ab46c8ull);

    c->x[0] = (uint64_t)(sp + 0x838u);
    c->x[1] = 0x039538d0ull;
    c->x[2] = m_ld64(m, sp + 0x428u);
    t51_call(c, 0x02990820ull, 0x02ab46dcull);
    c->sp = saved_sp;
#endif
}

// ============================================================================
// Group 6 — Wave O Cut C5: XLink/SLink PostCalc + FieldSound 15 Hz Gate (5 PCs)
// ============================================================================

// Inline 0x0264ffd0: finalize pending XLink user handle if state==2 && status==2
static inline void t51_xlink_0264ffd0(Cpu *c, uint64_t obj, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = obj;
    t51_call(c, 0x0264ffd0ull, ret_lr);
#else
    (void)ret_lr;
    uint8_t *m = c->mem;
    uint32_t o32 = (uint32_t)obj;
    uint8_t b8 = m_ld8(m, o32 + 8u);
    if ((b8 & 3u) == 2u && m_ld32(m, o32 + 0x20u) == 2u) {
        uint64_t p10 = m_ld64(m, o32 + 0x10u);
        if (p10 != 0ull) {
            c->x[0] = p10;
            t51_call(c, 0x02653ad0ull, 0x02650008ull);
            b8 = m_ld8(m, o32 + 8u);
        }
        m_st8(m, o32 + 8u, (uint8_t)(b8 | 1u));
    }
#endif
}

static inline uint32_t t51_xlink_0264fdf0(Cpu *c, uint64_t obj, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = obj;
    t51_call(c, 0x0264fdf0ull, ret_lr);
    return (uint32_t)c->x[0];
#else
    (void)ret_lr;
    return (uint32_t)(m_ld8(c->mem, (uint32_t)obj + 8u) & 1u);
#endif
}

static inline void t51_safestr_assign_029904f0(Cpu *c, uint32_t dst_va, uint32_t src_va, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = (uint64_t)dst_va;
    c->x[1] = (uint64_t)src_va;
    t51_call(c, 0x029904f0ull, ret_lr);
#else
    (void)ret_lr;
    uint8_t *m = c->mem;
    m_st64(m, dst_va + 8u, m_ld64(m, src_va + 8u));
#endif
}

// 6.1: 0x0265b0e0 (31 insns) — XLink global listener calc -> direct weak hle_game_026500d0
ACNH_HOT void hle_game_0265b0e0(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sp;

    uint64_t x19 = m_ld64(m, 0x04313650u);
    t51_xlink_0264ffd0(c, x19, 0x0265b100ull);

    m_st8(m, sp + 0x18u, 0u);
    m_st8(m, sp + 0x28u, 1u);
    m_st64(m, sp + 0x20u, m_ld64(m, 0x042d06b0u));
    m_st64(m, sp + 0x10u, m_ld64(m, 0x042d3058u) + 0x10ull);
    m_st64(m, sp + 0x00u, 0ull);
    m_st64(m, sp + 0x08u, (uint64_t)(sp + 0x10u));

    if ((t51_xlink_0264fdf0(c, x19, 0x0265b138ull) & 1u) != 0u) {
        c->x[0] = m_ld64(m, 0x04313650u);
        c->x[1] = (uint64_t)sp;
        t51_call_hle(c, hle_game_026500d0, 0x026500d0ull, 0x0265b14cull);
    }

    c->sp = saved_sp;
}

// 6.2: 0x025ca690 (188 insns) — FieldEnv/SLink weather emitter updater -> direct weak 0x026500d0
ACNH_HOT void hle_game_025ca690(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0xf0ull);
    uint32_t x29      = sp + 0xe0u;
    c->sp = (uint64_t)sp;

    m_st32(m, x19 + 0xef0u, m_ld32(m, x20 + 0x08u));
    m_st32(m, x19 + 0xf00u, m_ld32(m, x20 + 0x0cu));
    m_st32(m, x19 + 0xf10u, m_ld32(m, x20 + 0x10u));

    uint8_t b_ee1 = m_ld8(m, x19 + 0xee1u);
    if ((b_ee1 & 2u) != 0u) {
        uint8_t b_ee0 = m_ld8(m, x19 + 0xee0u);
        if ((b_ee0 & 1u) != 0u) {
            m_st8(m, x19 + 0xee0u, (uint8_t)(b_ee0 & 0xfeu));
        }
        b_ee1 = (uint8_t)(b_ee1 & 0xfdu);
        m_st8(m, x19 + 0xee1u, b_ee1);
    }
    if ((b_ee1 & 1u) != 0u) {
        uint8_t b_ee0 = m_ld8(m, x19 + 0xee0u);
        if ((b_ee0 & 1u) == 0u) {
            m_st8(m, x19 + 0xee0u, (uint8_t)(b_ee0 | 1u));
        }
        b_ee1 = (uint8_t)(b_ee1 & 0xfeu);
        m_st8(m, x19 + 0xee1u, b_ee1);
    }

    int32_t  w_id = (int32_t)m_ld32(m, x20 + 4u);
    int32_t  sh   = (w_id > 0x1f) ? (w_id - 0x20) : w_id;
    uint32_t bit  = 1u << ((uint32_t)sh & 31u);
    uint32_t w24  = bit & ((w_id > 0x1f) ? 0x1fu : 0xfffffff8u);
    uint32_t w25  = bit & ((w_id > 0x1f) ? 0u : 6u);

    uint64_t x21 = (uint64_t)(x19 + 0xf18u);
    if (w_id != 0 && m_ld32(m, x19 + 0xf50u) != (uint32_t)w_id) {
        uint64_t x22 = (uint64_t)(x19 + 0xee4u);
        c->x[0] = x21;
        c->x[1] = 0ull;
        t51_call(c, 0x02650570ull, 0x025ca7a0ull);

        if (w24 != 0u) {
            uint64_t vt_ss  = m_ld64(m, 0x042d0668u) + 0x10ull;
            uint64_t empty  = m_ld64(m, 0x042d0660u);
            int32_t  wid2   = (int32_t)m_ld32(m, x20 + 4u);
            uint32_t base35 = x19 + 0x350u;
            uint32_t ent35  = ((uint32_t)wid2 < 0x25u) ? (base35 + (uint32_t)wid2 * 0x50u) : base35;
            uint64_t nm     = m_ld64(m, ent35 + 0x20u);
            uint64_t vt_488 = m_ld64(m, 0x04311488u) + 0x10ull;

            m_st64(m, x29 - 0x50u, vt_ss);
            m_st64(m, x29 - 0x48u, nm);
            m_st64(m, sp + 0x60u, vt_ss); m_st64(m, sp + 0x68u, empty);
            m_st64(m, sp + 0x70u, vt_ss); m_st64(m, sp + 0x78u, empty);
            m_st64(m, sp + 0x80u, 0ull);  m_st64(m, sp + 0x88u, x22);
            m_st16(m, sp + 0x00u, 0u);
            m_st64(m, sp + 0x08u, (uint64_t)(sp + 0x58u));
            m_st64(m, sp + 0x10u, vt_ss); m_st64(m, sp + 0x18u, empty);
            m_st64(m, sp + 0x20u, vt_ss); m_st64(m, sp + 0x28u, empty);
            m_st64(m, sp + 0x30u, vt_ss); m_st64(m, sp + 0x38u, empty);
            m_st64(m, sp + 0x40u, vt_ss); m_st64(m, sp + 0x48u, empty);
            m_st64(m, sp + 0x50u, 0ull);  m_st64(m, sp + 0x58u, vt_488);

            t51_safestr_assign_029904f0(c, sp + 0x40u, x19 + 0x40u, 0x025ca82cull);
            t51_safestr_assign_029904f0(c, sp + 0x20u, x29 - 0x50u, 0x025ca838ull);
            t51_safestr_assign_029904f0(c, sp + 0x30u, x19 + 0x458u, 0x025ca8b4ull);

            c->x[0] = x21;
            c->x[1] = (uint64_t)sp;
            t51_call(c, 0x0264fe60ull, 0x025ca8c0ull);
        } else if (w25 != 0u) {
            uint64_t vt_ss  = m_ld64(m, 0x042d0668u) + 0x10ull;
            uint64_t empty  = m_ld64(m, 0x042d0660u);
            uint64_t vt_490 = m_ld64(m, 0x04311490u) + 0x10ull;

            m_st64(m, sp + 0x80u, 0ull);  m_st64(m, sp + 0x88u, x22);
            m_st16(m, sp + 0x00u, 0u);
            m_st64(m, sp + 0x08u, (uint64_t)(sp + 0x58u));
            m_st64(m, sp + 0x10u, vt_ss); m_st64(m, sp + 0x18u, empty);
            m_st64(m, sp + 0x20u, vt_ss); m_st64(m, sp + 0x28u, empty);
            m_st64(m, sp + 0x30u, vt_ss); m_st64(m, sp + 0x38u, empty);
            m_st64(m, sp + 0x40u, vt_ss); m_st64(m, sp + 0x48u, empty);
            m_st64(m, sp + 0x50u, 0ull);  m_st64(m, sp + 0x58u, vt_490);
            m_st64(m, sp + 0x60u, vt_ss); m_st64(m, sp + 0x68u, empty);
            m_st64(m, sp + 0x70u, vt_ss); m_st64(m, sp + 0x78u, empty);

            t51_safestr_assign_029904f0(c, sp + 0x40u, x19 + 8u, 0x025ca8a8ull);
            t51_safestr_assign_029904f0(c, sp + 0x10u, x19 + 0x3b8u, 0x025ca8b4ull);

            c->x[0] = x21;
            c->x[1] = (uint64_t)sp;
            t51_call(c, 0x0264fe60ull, 0x025ca8c0ull);
        }
        m_st32(m, x19 + 0xf50u, m_ld32(m, x20 + 4u));
    }

    t51_xlink_0264ffd0(c, x21, 0x025ca8d4ull);
    if ((t51_xlink_0264fdf0(c, x21, 0x025ca8dcull) & 1u) != 0u) {
        if (w24 != 0u || w25 != 0u) {
            m_st8(m, sp + 0x08u, 0u);
            m_st64(m, sp + 0x10u, 0ull);
            m_st16(m, sp + 0x18u, 1u);
            uint64_t vt_emit = m_ld64(m, (w24 != 0u) ? 0x04311498u : 0x043114a0u) + 0x10ull;
            m_st64(m, sp + 0x00u, vt_emit);
            uint8_t b0 = m_ld8(m, x20);
            if (b0 != 0u) {
                b0 = (uint8_t)(m_ld8(m, x19 + 0xee0u) & 1u);
            }
            m_st8(m, sp + 0x19u, b0);
            m_st64(m, sp + 0x58u, 0ull);
            m_st64(m, sp + 0x60u, (uint64_t)sp);
            c->x[0] = x21;
            c->x[1] = (uint64_t)(sp + 0x58u);
            t51_call_hle(c, hle_game_026500d0, 0x026500d0ull, 0x025ca92cull);
        }
    }

#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = x21;
    t51_call(c, 0x02650550ull, 0x025ca934ull);
#endif
    // Note: 0x02650550 is a verified 1-insn `ret` no-op in ACNH v1.0.0.
    c->sp = saved_sp;
}

// 6.3: 0x025cb3e0 (494 insns) — SLink one-shot sound queue & BST updater -> direct weak 0x026500d0
ACNH_HOT void hle_game_025cb3e0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x1  = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x140ull);
    uint32_t x29      = sp + 0x130u;
    c->sp = (uint64_t)sp;

    if (m_ld8(m, x1) != 0u) {
        c->x[0] = (uint64_t)x19;
        t51_call(c, 0x025cbba0ull, 0x025cb414ull);
    }

    // 1. Drain stop-request ring [x19 + 0xb8]
    uint32_t w23 = m_ld32(m, x19 + 0xb8u);
    if (w23 != 0u) {
        uint64_t x20 = (uint64_t)(x19 + 0x70u);
        for (uint32_t w24 = 0u; w24 < w23; w24++) {
            int32_t cap = (int32_t)m_ld32(m, x19 + 0xb0u);
            int32_t hd  = (int32_t)m_ld32(m, x19 + 0xb4u);
            int32_t idx = hd + (int32_t)w24;
            if (idx >= cap) idx -= cap;
            uint64_t root = m_ld64(m, x19 + 0x70u);
            if (root == 0ull) continue;
            uint32_t arr = m_ldp32(m, x19 + 0xa8u);
            int32_t  key = (int32_t)m_ld32(m, arr + ((uint32_t)idx << 2));
            uint64_t cur = root;
            while (cur != 0ull) {
                int32_t nk = (int32_t)m_ld32(m, (uint32_t)cur + 0x20u);
                if (key < nk)      cur = m_ld64(m, (uint32_t)cur + 0x08u);
                else if (nk < key) cur = m_ld64(m, (uint32_t)cur + 0x10u);
                else break;
            }
            if (cur == 0ull) continue;

            uint64_t x22 = m_ld64(m, (uint32_t)cur + 0x28u);
            c->x[0] = x22;
            c->x[1] = 0xffffffffull;
            t51_call(c, 0x0264b680ull, 0x025cb494ull);
            c->x[0] = x22;
            t51_call(c, 0x0264b660ull, 0x025cb49cull);

            int32_t  cap2  = (int32_t)m_ld32(m, x19 + 0xb0u);
            int32_t  hd2   = (int32_t)m_ld32(m, x19 + 0xb4u);
            uint64_t root2 = m_ld64(m, x19 + 0x70u);
            int32_t  idx2  = hd2 + (int32_t)w24;
            if (idx2 >= cap2) idx2 -= cap2;
            if (root2 != 0ull) {
                uint32_t arr2 = m_ldp32(m, x19 + 0xa8u);
                int32_t  key2 = (int32_t)m_ld32(m, arr2 + ((uint32_t)idx2 << 2));
                uint64_t cur2 = root2;
                while (cur2 != 0ull) {
                    int32_t nk = (int32_t)m_ld32(m, (uint32_t)cur2 + 0x20u);
                    if (key2 < nk)      cur2 = m_ld64(m, (uint32_t)cur2 + 0x08u);
                    else if (nk < key2) cur2 = m_ld64(m, (uint32_t)cur2 + 0x10u);
                    else break;
                }
                if (cur2 != 0ull) {
                    m_st32(m, sp + 0x20u, (uint32_t)key2);
                    c->x[0] = x20;
                    c->x[1] = root2;
                    c->x[2] = (uint64_t)(sp + 0x20u);
                    t51_call(c, 0x025cbfe0ull, 0x025cb508ull);
                    uint64_t nr = c->x[0];
                    m_st64(m, (uint32_t)x20, nr);
                    if (nr != 0ull) {
                        m_st64(m, (uint32_t)nr + 0x18u, 1ull);
                    }
                }
            }

            int32_t fcnt = (int32_t)m_ld32(m, x19 + 0x68u);
            int32_t fcap = (int32_t)m_ld32(m, x19 + 0x60u);
            if (fcnt < fcap) {
                int32_t  fhd  = (int32_t)m_ld32(m, x19 + 0x64u);
                m_st32(m, x19 + 0x68u, (uint32_t)(fcnt + 1));
                uint32_t farr = m_ldp32(m, x19 + 0x58u);
                int32_t  pos  = fhd + fcnt;
                if (pos >= fcap) pos -= fcap;
                m_st64(m, farr + ((uint32_t)pos << 3), x22);
            }
        }
    }
    m_st64(m, x19 + 0xb4u, 0ull);

    // 2. Bank reload trigger ([x19+0xe0] != 0 || [x19+0x170] != 0)
    if (m_ld32(m, x19 + 0xe0u) != 0u || m_ld32(m, x19 + 0x170u) != 0u) {
        if (m_ld32(m, x19 + 0x88u) != 0u) {
            uint64_t node = m_ld64(m, x19 + 0x70u);
            if (node != 0ull) {
                // Exact parent-link rebuild traversal (lines 101-139 of 025cb3e0.asm)
                while (node != 0ull) {
                    uint64_t l = m_ld64(m, (uint32_t)node + 8u);
                    if (l != 0ull) {
                        do {
                            uint64_t p = m_ld64(m, (uint32_t)l + 0x18u);
                            m_st64(m, (uint32_t)l + 0x18u, (p & 1ull) | node);
                            node = l;
                            l = m_ld64(m, (uint32_t)node + 8u);
                        } while (l != 0ull);
                    }
                    for (;;) {
                        uint64_t r = m_ld64(m, (uint32_t)node + 0x10u);
                        if (r != 0ull) {
                            uint64_t p = m_ld64(m, (uint32_t)r + 0x18u);
                            m_st64(m, (uint32_t)r + 0x18u, (p & 1ull) | node);
                            node = r;
                            uint64_t nl = m_ld64(m, (uint32_t)node + 8u);
                            while (nl != 0ull) {
                                uint64_t np = m_ld64(m, (uint32_t)nl + 0x18u);
                                m_st64(m, (uint32_t)nl + 0x18u, (np & 1ull) | node);
                                node = nl;
                                nl = m_ld64(m, (uint32_t)node + 8u);
                            }
                            continue;
                        }
                        for (;;) {
                            uint64_t par = m_ld64(m, (uint32_t)node + 0x18u) & ~1ull;
                            if (par == 0ull) {
                                node = 0ull;
                                break;
                            }
                            uint64_t pl = m_ld64(m, (uint32_t)par + 8u);
                            uint64_t prev = node;
                            node = par;
                            if (pl == prev) {
                                break;
                            }
                        }
                        if (node == 0ull) break;
                    }
                }
            }
        }
        uint64_t x20 = (uint64_t)(x19 + 8u);
        m_st64(m, x19 + 0x40u, 0ull);
        c->x[0] = x20;
        c->x[1] = 0ull;
        t51_call(c, 0x02650570ull, 0x025cb620ull);

        uint64_t vt_ss = m_ld64(m, 0x042d0668u) + 0x10ull;
        uint64_t s1    = m_ld64(m, x19 + 0xd8u);
        uint64_t s2    = m_ld64(m, x19 + 0x168u);
        m_st64(m, x29 - 0x68u, vt_ss); m_st64(m, x29 - 0x60u, s1);
        m_st64(m, x29 - 0x78u, vt_ss); m_st64(m, x29 - 0x70u, s2);
        uint64_t empty = m_ld64(m, 0x042d0660u);
        uint8_t  nul   = m_ld8(m, (uint32_t)empty);
        if (m_ld8(m, (uint32_t)s1) != nul || m_ld8(m, (uint32_t)s2) != nul) {
            uint64_t vt_48 = m_ld64(m, 0x042d3048u) + 0x10ull;
            m_st64(m, sp + 0x80u, vt_ss); m_st64(m, sp + 0x88u, empty);
            m_st64(m, sp + 0x90u, vt_ss); m_st64(m, sp + 0x98u, empty);
            m_st64(m, sp + 0xa0u, 0ull);
            m_st32(m, sp + 0xa8u, m_ld32(m, x19 + 0x98u));
            m_st64(m, sp + 0xb0u, 0ull);
            m_st64(m, sp + 0x70u, 0ull);  m_st64(m, sp + 0x78u, vt_48);
            m_st16(m, sp + 0x20u, 0u);
            m_st64(m, sp + 0x28u, (uint64_t)(sp + 0x78u));
            m_st64(m, sp + 0x30u, vt_ss); m_st64(m, sp + 0x38u, empty);
            m_st64(m, sp + 0x40u, vt_ss); m_st64(m, sp + 0x48u, empty);
            m_st64(m, sp + 0x50u, vt_ss); m_st64(m, sp + 0x58u, empty);
            m_st64(m, sp + 0x60u, vt_ss); m_st64(m, sp + 0x68u, empty);
            m_st64(m, sp + 0x10u, vt_ss); m_st64(m, sp + 0x18u, 0x03996f61ull);

            t51_safestr_assign_029904f0(c, sp + 0x60u, sp + 0x10u, 0x025cb6c8ull);
            t51_safestr_assign_029904f0(c, sp + 0x40u, x29 - 0x68u, 0x025cb6d4ull);
            t51_safestr_assign_029904f0(c, sp + 0x50u, x29 - 0x78u, 0x025cb6e0ull);
            m_st64(m, sp + 0x70u, 0ull);
            c->x[0] = x20;
            c->x[1] = (uint64_t)(sp + 0x20u);
            t51_call(c, 0x0264fe60ull, 0x025cb6f0ull);
            s1 = m_ld64(m, x19 + 0xd8u);
        }
        m_st8(m, (uint32_t)s1, nul);
        m_st32(m, x19 + 0xe0u, 0u);
        m_st8(m, m_ldp32(m, x19 + 0x168u), nul);
        m_st32(m, x19 + 0x170u, 0u);
    }

    // 3. Lazy-bind [x19 + 0x40] user instance
    if (m_ld64(m, x19 + 0x40u) == 0ull) {
        uint64_t x20_h = (uint64_t)(x19 + 8u);
        t51_xlink_0264ffd0(c, x20_h, 0x025cb7e0ull);
        c->x[0] = x20_h;
        t51_call(c, 0x02650090ull, 0x025cb7e8ull);
        uint64_t inst = c->x[0];

        uint32_t g_va = m_ldp32(m, 0x042e6d18u);
        uint8_t  gb   = m_ld8(m, g_va);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if ((gb & 1u) == 0u) {
            c->x[0] = (uint64_t)g_va;
            t51_call(c, 0x0320e3e0ull, 0x025cbb30ull);
            if ((uint32_t)c->x[0] != 0u) {
                m_st64(m, m_ldp32(m, 0x042e6d20u), m_ld64(m, 0x042d3270u) + 0x10ull);
                c->x[0] = (uint64_t)m_ldp32(m, 0x042e6d18u);
                t51_call(c, 0x0320e3f0ull, 0x025cbb58ull);
            }
        }
        int ok = 0;
        if (inst != 0ull) {
            uint64_t vfn0 = m_ld64(m, m_ldp32(m, (uint32_t)inst));
            c->x[0] = inst;
            c->x[1] = m_ld64(m, 0x042e6d20u);
            t51_call(c, vfn0, 0x025cb818ull);
            ok = ((c->x[0] & 1ull) != 0ull);
        }
        if (!ok) {
            m_st64(m, x19 + 0x40u, 0ull);
            if (m_ld32(m, x19 + 0xd0u) != 0u || m_ld32(m, x19 + 0xa0u) != 0u) {
                m_st64(m, x19 + 0xccu, 0ull);
                m_st64(m, x19 + 0x9cu, 0ull);
            }
            c->sp = saved_sp;
            return;
        }
        m_st64(m, x19 + 0x40u, inst);
    }

    // 4. Push suppression entries [x19 + 0xd0] into cooldown list [x19 + 0x1f8]
    uint32_t n_d0 = m_ld32(m, x19 + 0xd0u);
    if (n_d0 != 0u) {
        uint8_t  nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
        int32_t  cur_cnt = (int32_t)m_ld32(m, x19 + 0x208u);
        uint32_t w21 = 0u;
        uint32_t last = n_d0 - 1u;
        for (;;) {
            int32_t cap = (int32_t)m_ld32(m, x19 + 0xc8u);
            int32_t hd  = (int32_t)m_ld32(m, x19 + 0xccu);
            int32_t lim = (int32_t)m_ld32(m, x19 + 0x220u);
            if (cur_cnt >= lim) break;
            uint64_t arr = m_ld64(m, x19 + 0xc0u);
            uint64_t x26 = m_ld64(m, x19 + 0x210u);
            int32_t  idx = hd + (int32_t)w21;
            if (idx >= cap) idx -= cap;
            if (x26 != 0ull) {
                m_st64(m, x19 + 0x210u, m_ld64(m, (uint32_t)x26));
            }
            uint32_t src = (uint32_t)(arr + (int64_t)idx * 0x98ll);
            m_st32(m, (uint32_t)x26, m_ld32(m, src));
            uint64_t buf_ptr = x26 + 0x18ull;
            m_st8(m, (uint32_t)buf_ptr, nul);
            m_st64(m, (uint32_t)x26 + 0x08u, buf_ptr);
            m_st64(m, (uint32_t)x26 + 0x10u, 0x8000000000ull);
            c->x[0] = x26 + 8ull;
            c->x[1] = m_ld64(m, src + 8u);
            c->x[2] = (uint64_t)m_ld32(m, src + 0x10u);
            t51_call(c, 0x02990dc0ull, 0x025cb7a0ull);
            m_st64(m, (uint32_t)x26 + 0xa0u, 0ull);
            m_st64(m, (uint32_t)x26 + 0x98u, 0ull);
            c->x[0] = (uint64_t)(x19 + 0x1f8u);
            c->x[1] = x26 + 0x98ull;
            t51_call_hle(c, hle_game_02967c40, 0x02967c40ull, 0x025cb7b4ull);
            cur_cnt = (int32_t)m_ld32(m, x19 + 0x208u) + 1;
            m_st32(m, x19 + 0x208u, (uint32_t)cur_cnt);
            if (x26 == 0ull || w21 == last) break;
            w21++;
        }
    }
    m_st64(m, x19 + 0xccu, 0ull);

    // 5. Emit queued sounds [x19 + 0xa0]
    uint32_t n_a0 = m_ld32(m, x19 + 0xa0u);
    if (n_a0 != 0u) {
        uint64_t vt_ss  = m_ld64(m, 0x042d0668u) + 0x10ull;
        uint32_t g_6b0  = m_ldp32(m, 0x042d06b0u);
        uint64_t vt_4e0 = m_ld64(m, 0x043114e0u) + 0x10ull;
        uint64_t x23    = (uint64_t)(x19 + 0x160u);
        uint64_t x20    = (uint64_t)(x19 + 0x70u);

        for (uint32_t w22 = 0u; w22 < n_a0; w22++) {
            int32_t  cap = (int32_t)m_ld32(m, x19 + 0x98u);
            int32_t  hd  = (int32_t)m_ld32(m, x19 + 0x9cu);
            uint64_t arr = m_ld64(m, x19 + 0x90u);
            int32_t  idx = hd + (int32_t)w22;
            if (idx >= cap) idx -= cap;

            // Check suppression cooldown list
            uint64_t ln = m_ld64(m, x19 + 0x200u);
            uint64_t nd = ln - 0x98ull;
            int suppressed = 0;
            if (nd != x23) {
                uint32_t ent = (uint32_t)(arr + (int64_t)idx * 0xa0ll);
                int32_t  elen = (int32_t)m_ld32(m, ent + 0x18u);
                uint32_t estr = m_ldp32(m, ent + 0x10u);
                do {
                    if ((int32_t)m_ld32(m, (uint32_t)nd + 0x10u) == elen) {
                        if (elen < 1 || memcmp(m + m_ldp32(m, (uint32_t)nd + 8u), m + estr, (size_t)elen) == 0) {
                            suppressed = 1;
                            break;
                        }
                    }
                    ln = m_ld64(m, (uint32_t)ln + 8u);
                    nd = ln - 0x98ull;
                } while (nd != x23);
            }
            if (suppressed) continue;

            uint32_t ent = (uint32_t)(arr + (int64_t)idx * 0xa0ll);
            int32_t  req_id = (int32_t)m_ld32(m, ent);
            uint64_t x25 = 0ull;
            if (req_id >= 0) {
                int32_t fcnt = (int32_t)m_ld32(m, x19 + 0x68u);
                if (fcnt == 0) break;
                int32_t nfcnt = fcnt - 1;
                if (nfcnt >= 0) {
                    int32_t  fcap = (int32_t)m_ld32(m, x19 + 0x60u);
                    int32_t  fhd  = (int32_t)m_ld32(m, x19 + 0x64u);
                    uint32_t farr = m_ldp32(m, x19 + 0x58u);
                    int32_t  fidx = (fhd < fcap) ? fhd : (fhd - fcap);
                    x25 = m_ld64(m, farr + ((uint32_t)fidx << 3));
                    int32_t  nhd  = (fhd + 1 >= fcap) ? 0 : (fhd + 1);
                    m_st32(m, x19 + 0x64u, (uint32_t)nhd);
                    m_st32(m, x19 + 0x68u, (uint32_t)nfcnt);
                }
            }

            uint64_t empty = m_ld64(m, 0x042d0660u);
            m_st64(m, sp + 0x20u, vt_ss);
            m_st64(m, sp + 0x28u, empty);
            m_st64(m, sp + 0x30u, 0ull);
            m_st64(m, sp + 0x38u, m_ld64(m, g_6b0));
            m_st32(m, sp + 0x40u, m_ld32(m, g_6b0 + 8u));
            m_st16(m, sp + 0x44u, 0u);
            m_st64(m, sp + 0x78u, vt_ss);
            m_st64(m, sp + 0x80u, m_ld64(m, ent + 0x10u));
            t51_safestr_assign_029904f0(c, sp + 0x20u, sp + 0x78u, 0x025cb984ull);

            int32_t  cap2 = (int32_t)m_ld32(m, x19 + 0x98u);
            int32_t  hd2  = (int32_t)m_ld32(m, x19 + 0x9cu);
            uint64_t arr2 = m_ld64(m, x19 + 0x90u);
            int32_t  idx2 = hd2 + (int32_t)w22;
            if (idx2 >= cap2) idx2 -= cap2;
            uint32_t ent2 = (uint32_t)(arr2 + (int64_t)idx2 * 0xa0ll);
            m_st32(m, sp + 0x38u, m_ld32(m, ent2 + 4u));
            m_st32(m, sp + 0x3cu, m_ld32(m, ent2 + 8u));
            m_st32(m, sp + 0x40u, m_ld32(m, ent2 + 0xcu));
            m_st64(m, sp + 0x30u, x25);

            c->x[0] = m_ld64(m, x19 + 0x40u);
            c->x[1] = (uint64_t)(sp + 0x20u);
            t51_call(c, 0x026282e0ull, 0x025cb9c8ull);
            if ((c->x[0] & 1ull) != 0ull) {
                if (x25 != 0ull) {
                    int32_t tcnt = (int32_t)m_ld32(m, x19 + 0x88u);
                    int32_t tcap = (int32_t)m_ld32(m, x19 + 0x8cu);
                    if (tcnt < tcap) {
                        int32_t  cap3 = (int32_t)m_ld32(m, x19 + 0x98u);
                        int32_t  hd3  = (int32_t)m_ld32(m, x19 + 0x9cu);
                        uint64_t arr3 = m_ld64(m, x19 + 0x90u);
                        uint64_t fnod = m_ld64(m, x19 + 0x78u);
                        int32_t  idx3 = hd3 + (int32_t)w22;
                        if (idx3 >= cap3) idx3 -= cap3;
                        uint32_t ent3 = (uint32_t)(arr3 + (int64_t)idx3 * 0xa0ll);
                        if (fnod != 0ull) {
                            m_st64(m, x19 + 0x78u, m_ld64(m, (uint32_t)fnod));
                        }
                        m_st64(m, (uint32_t)fnod + 0x00u, vt_4e0);
                        m_st64(m, (uint32_t)fnod + 0x08u, 0ull);
                        m_st64(m, (uint32_t)fnod + 0x10u, 0ull);
                        m_st64(m, (uint32_t)fnod + 0x18u, 0ull);
                        m_st32(m, (uint32_t)fnod + 0x20u, m_ld32(m, ent3));
                        m_st64(m, (uint32_t)fnod + 0x28u, x25);
                        m_st64(m, (uint32_t)fnod + 0x30u, x20);
                        m_st32(m, x19 + 0x88u, (uint32_t)(tcnt + 1));
                        c->x[0] = x20;
                        c->x[1] = m_ld64(m, x19 + 0x70u);
                        c->x[2] = fnod;
                        t51_call(c, 0x025cc580ull, 0x025cba38ull);
                        uint64_t nr = c->x[0];
                        m_st64(m, x19 + 0x70u, nr);
                        m_st64(m, (uint32_t)nr + 0x18u, 1ull);
                    } else {
                        // Return x25 to free ring and stop loop
                        int32_t fcnt = (int32_t)m_ld32(m, x19 + 0x68u);
                        int32_t fcap = (int32_t)m_ld32(m, x19 + 0x60u);
                        if (fcnt < fcap) {
                            int32_t  fhd  = (int32_t)m_ld32(m, x19 + 0x64u);
                            m_st32(m, x19 + 0x68u, (uint32_t)(fcnt + 1));
                            uint32_t farr = m_ldp32(m, x19 + 0x58u);
                            int32_t  pos  = fhd + fcnt;
                            if (pos >= fcap) pos -= fcap;
                            m_st64(m, farr + ((uint32_t)pos << 3), x25);
                        }
                        break;
                    }
                }
            } else {
                if (x25 != 0ull) {
                    int32_t fcnt = (int32_t)m_ld32(m, x19 + 0x68u);
                    int32_t fcap = (int32_t)m_ld32(m, x19 + 0x60u);
                    if (fcnt < fcap) {
                        int32_t  fhd  = (int32_t)m_ld32(m, x19 + 0x64u);
                        m_st32(m, x19 + 0x68u, (uint32_t)(fcnt + 1));
                        uint32_t farr = m_ldp32(m, x19 + 0x58u);
                        int32_t  pos  = fhd + fcnt;
                        if (pos >= fcap) pos -= fcap;
                        m_st64(m, farr + ((uint32_t)pos << 3), x25);
                    }
                }
                break;
            }
        }
    }
    m_st64(m, x19 + 0x9cu, 0ull);

    // 6. Commit XLink/SLink emitter update via direct weak hle_game_026500d0!
    m_st8(m, sp + 0x28u, 0u);
    m_st64(m, sp + 0x30u, 0ull);
    m_st8(m, sp + 0x38u, 1u);
    m_st64(m, sp + 0x20u, m_ld64(m, 0x042d3058u) + 0x10ull);
    m_st64(m, sp + 0x78u, 0ull);
    m_st64(m, sp + 0x80u, (uint64_t)(sp + 0x20u));
    c->x[0] = (uint64_t)(x19 + 8u);
    c->x[1] = (uint64_t)(sp + 0x78u);
    t51_call_hle(c, hle_game_026500d0, 0x026500d0ull, 0x025cbac4ull);

    // 7. Age suppression cooldown list [x19 + 0x1f8]
    uint64_t ln   = m_ld64(m, x19 + 0x200u);
    uint64_t head = (uint64_t)(x19 + 0x1f8u);
    if (ln != head) {
        uint64_t end_nd = (uint64_t)(x19 + 0x160u);
        uint64_t nd     = ln - 0x98ull;
        do {
            uint64_t cur_ln = ln;
            ln = m_ld64(m, (uint32_t)ln + 8u);
            int32_t rem = (int32_t)m_ld32(m, (uint32_t)nd) - 1;
            m_st32(m, (uint32_t)nd, (uint32_t)rem);
            if (rem <= 0) {
                c->x[0] = cur_ln;
                t51_call_hle(c, hle_game_02967c60, 0x02967c60ull, 0x025cbaf8ull);
                m_st32(m, x19 + 0x208u, m_ld32(m, x19 + 0x208u) - 1u);
                m_st64(m, (uint32_t)nd, m_ld64(m, x19 + 0x210u));
                m_st64(m, x19 + 0x210u, nd);
            }
            nd = ln - 0x98ull;
        } while (nd != end_nd);
    }

    c->sp = saved_sp;
}

// 6.4: 0x0265dd50 (55 insns) — AppSys::PostCalc XLink/SLink master tick (co-offloaded to Core 2!)
ACNH_HOT void hle_game_0265dd50(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t x19_32 = (uint32_t)x19;
    uint32_t x20 = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sp;

    uint8_t b9  = m_ld8(m, x19_32 + 9u);
    uint8_t w21 = (uint8_t)(b9 & 1u);
    if (w21 != 0u) {
        m_st8(m, x19_32 + 9u, (uint8_t)(b9 & 0xfeu));
    }

    t51_call_hle(c, hle_game_0265b0e0, 0x0265b0e0ull, 0x0265dd8cull);

    c->x[0] = x19;
    t51_call(c, 0x0265de30ull, 0x0265dd94ull);

    m_st8(m, sp + 8u, 0u);
    uint32_t g_6b0 = m_ldp32(m, 0x042d06b0u);
    m_st32(m, sp + 0x0cu, 0u);
    m_st64(m, sp + 0x10u, m_ld64(m, g_6b0));
    m_st32(m, sp + 0x18u, m_ld32(m, g_6b0 + 8u));

    uint64_t env_ptr = 0ull;
    if (m_ld8(m, x20) == 0u) {
        t51_call(c, 0x02070500ull, 0x0265ddc0ull);
        env_ptr = c->x[0];
    }
    if (env_ptr == 0ull) {
        t51_call(c, 0x020704e0ull, 0x0265ddc8ull);
        env_ptr = c->x[0];
    }
    if (env_ptr != 0ull) {
        m_st32(m, sp + 0x0cu, m_ld32(m, (uint32_t)env_ptr));
    }

    m_st32(m, sp + 0x10u, m_ld32(m, x19_32 + 0x6cu));
    m_st32(m, sp + 0x14u, m_ld32(m, x19_32 + 0x70u));
    m_st32(m, sp + 0x18u, m_ld32(m, x19_32 + 0x74u));
    m_st8(m,  sp + 0x08u, m_ld8(m, x20));

    c->x[0] = x19 + 0x1818ull;
    c->x[1] = (uint64_t)(sp + 8u);
    t51_call_hle(c, hle_game_025ca690, 0x025ca690ull, 0x0265de04ull);

    m_st8(m, sp + 0x08u, w21);
    c->x[0] = x19 + 0x2770ull;
    c->x[1] = (uint64_t)(sp + 8u);
    t51_call_hle(c, hle_game_025cb3e0, 0x025cb3e0ull, 0x0265de18ull);

    c->sp = saved_sp;
}

// Helper for 0x017129d0: probe/emit/stop one water/river ambient point
static inline void t51_017129d0_emit_slot(Cpu *c, uint32_t sp, uint32_t x19, uint32_t x20,
                                          uint32_t handle_off, uint64_t key_str_va,
                                          int check_water_first) {
    uint8_t *m = c->mem;
    int hit_water = 0;
    int hit_river = 0;
    if (check_water_first) {
        c->x[0] = (uint64_t)(sp + 8u);
        t51_call(c, 0x01188b00ull, (handle_off == 0x70u) ? 0x01712d48ull : 0x01712ea0ull);
        hit_water = ((c->x[0] & 1ull) != 0ull);
        if (!hit_water) {
            c->x[0] = (uint64_t)(sp + 8u);
            t51_call(c, 0x01188980ull, (handle_off == 0x70u) ? 0x01712d90ull : 0x01712ee8ull);
            hit_river = ((c->x[0] & 1ull) != 0ull);
        }
    } else {
        c->x[0] = (uint64_t)(sp + 8u);
        t51_call(c, 0x01188980ull, 0x01713048ull);
        hit_river = ((c->x[0] & 1ull) != 0ull);
        if (!hit_river) {
            c->x[0] = (uint64_t)(sp + 8u);
            t51_call(c, 0x01188b00ull, 0x017130c4ull);
            hit_water = ((c->x[0] & 1ull) != 0ull);
        }
    }

    if (hit_water || hit_river) {
        int do_y_off = 0;
        if (hit_water) {
            uint32_t wm  = m_ldp32(m, m_ldp32(m, 0x042d0780u));
            uint32_t p50 = m_ldp32(m, wm + 0x50u);
            m_st32(m, sp + 0x28u, 0u);
            uint64_t p_e0 = m_ld64(m, p50 + 0x38u + 0xe0u);
            if (p_e0 != 0ull) {
                c->x[0] = p_e0;
                t51_call(c, 0x0171d560ull,
                         check_water_first ? ((handle_off == 0x70u) ? 0x01712d84ull : 0x01712edcull)
                                           : 0x01713100ull);
                do_y_off = 1;
            }
        } else {
            c->x[1] = (uint64_t)(sp + 8u);
            t51_call(c, 0x01713220ull,
                     check_water_first ? ((handle_off == 0x70u) ? 0x01712d9cull : 0x01712ef4ull)
                                       : 0x01713054ull);
            do_y_off = 1;
        }
        if (do_y_off) {
            float y_base = v_getf32(&c->v[0], 0);
            uint64_t vfn = m_ld64(m, m_ldp32(m, x20) + 0xf0u);
            c->x[0] = (uint64_t)x20;
            t51_call(c, vfn,
                     check_water_first ? ((handle_off == 0x70u) ? 0x01712db0ull : 0x01712f08ull)
                                       : (hit_river ? 0x01713068ull : 0x01713114ull));
            float y_off = m_ldf32(m, (uint32_t)c->x[0] + 4u);
            m_stf32(m, sp + 0x1cu, y_base + y_off);
        }

        uint64_t h_va = (uint64_t)(x19 + handle_off);
        c->x[0] = h_va;
        t51_call(c, 0x0264b5b0ull,
                 check_water_first ? ((handle_off == 0x70u) ? 0x01712dc8ull : 0x01712f20ull)
                                   : (hit_river ? 0x01713080ull : 0x0171312cull));
        if ((c->x[0] & 1ull) == 0ull) {
            c->x[0] = (uint64_t)(x19 + 0x38u);
            t51_call(c, 0x02650090ull,
                     check_water_first ? ((handle_off == 0x70u) ? 0x01712dd4ull : 0x01712f2cull)
                                       : (hit_river ? 0x0171308cull : 0x01713138ull));
            uint64_t inst = c->x[0];
            if (inst != 0ull) {
                uint32_t g_6b0 = m_ldp32(m, 0x042d06b0u);
                uint64_t vt_ss = m_ld64(m, 0x042d0668u) + 0x10ull;
                uint64_t empty = m_ld64(m, 0x042d0660u);
                m_st64(m, sp + 0x28u, vt_ss);
                m_st64(m, sp + 0x30u, empty);
                m_st64(m, sp + 0x38u, h_va);
                m_st64(m, sp + 0x40u, m_ld64(m, g_6b0));
                m_st32(m, sp + 0x48u, m_ld32(m, g_6b0 + 8u));
                m_st8(m,  sp + 0x4cu, 0u);
                t51_safestr_assign_029904f0(c, sp + 0x28u, (uint32_t)key_str_va,
                    check_water_first ? ((handle_off == 0x70u) ? 0x01712e24ull : 0x01712f7cull)
                                      : 0x01713180ull);
                m_st64(m, sp + 0x40u, m_ld64(m, sp + 0x18u));
                m_st32(m, sp + 0x48u, m_ld32(m, sp + 0x20u));
                c->x[0] = inst;
                c->x[1] = (uint64_t)(sp + 0x28u);
                t51_call(c, 0x0263b820ull,
                         check_water_first ? ((handle_off == 0x70u) ? 0x01712e40ull : 0x01712f98ull)
                                           : 0x0171319cull);
            }
        }
        m_st64(m, sp + 0x28u, 0x3f8000003f800000ull);
        m_st32(m, sp + 0x30u, 0x3f800000u);
        c->x[0] = h_va;
        c->x[1] = (uint64_t)(sp + 0x18u);
        c->x[2] = (uint64_t)(sp + 0x28u);
        t51_call(c, 0x0264b810ull,
                 check_water_first ? ((handle_off == 0x70u) ? 0x01712e60ull : 0x01712fb8ull)
                                   : 0x017131b4ull);
    } else {
        c->x[0] = (uint64_t)(sp + 8u);
        t51_call(c, 0x01188ad0ull,
                 check_water_first ? ((handle_off == 0x70u) ? 0x01712e6cull : 0x01712fc4ull)
                                   : 0x017131c0ull);
        c->x[0] = (uint64_t)(x19 + handle_off);
        c->x[1] = 0xffffffffull;
        t51_call(c, 0x0264b680ull,
                 check_water_first ? ((handle_off == 0x70u) ? 0x01712e78ull : 0x01712fd0ull)
                                   : 0x017131ccull);
    }

#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = (uint64_t)(sp + 8u);
    t51_call(c, 0x015681d0ull,
             check_water_first ? ((handle_off == 0x70u) ? 0x01712e80ull : 0x01712fd8ull)
                               : 0x017131d4ull);
#endif
}

// 6.5: 0x017129d0 (532 insns) — FieldSound ambient updater (15 Hz gated under 3D load on Wii U!)
ACNH_HOT void hle_game_017129d0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t smgr = m_ldp32(m, m_ldp32(m, 0x042d0e18u));
    if (smgr == 0u || (m_ld8(m, smgr + 0x215e8u) & 0x10u) != 0u) {
        return;
    }

    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t wm  = m_ldp32(m, m_ldp32(m, 0x042d0780u));
    uint32_t p70 = m_ldp32(m, wm + 0x70u);
    uint64_t x21 = m_ld64(m, wm + 0x78u);
    uint8_t  b_c8 = m_ld8(m, p70 + 0xc8u);
    uint32_t g_7d0 = m_ldp32(m, m_ldp32(m, 0x042d27d0u));
    uint8_t  mute_sig = (uint8_t)((b_c8 != 0u ? 1u : 0u) |
                                  (x21 == 0ull ? 2u : 0u) |
                                  ((g_7d0 != 0u && m_ld8(m, g_7d0 + 0xb4u) != 0u) ? 4u : 0u) |
                                  ((x21 != 0ull && m_ld8(m, (uint32_t)x21 + 0x80u) != 0u) ? 8u : 0u));

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q6 + P3: Gate FieldSound ambient water/river probes from 15 Hz -> 6 Hz (frame % 5 == 0, !ev)
    // under 3D load (cpu_gov_level >= 1) or indoor pressure (outdoor river probes are silent indoors),
    // with immediate 30 Hz refresh on ev/scene/self/mute/cam-cut!
    static uint32_t s_fs_last_self  = 0u;
    static uint32_t s_fs_last_wm    = 0u;
    static uint32_t s_fs_last_frame = 0xffffffffu;
    static uint8_t  s_fs_last_mute  = 0xffu;

    uint32_t cur_frame = acnh_perf_get_frame_count32();
    if ((acnh_perf_cpu_gov_level() >= 1u || acnh_perf_indoor_pressure_active()) &&
        !acnh_perf_is_cam_cut_cooldown() &&
        (!t51_in_event_cutscene(m) || acnh_perf_outdoor_dialogue_ev_active()) &&
        s_fs_last_self == x19 &&
        s_fs_last_wm == wm &&
        s_fs_last_mute == mute_sig &&
        wm != 0u) {
        if ((cur_frame % 5u) != 0u || cur_frame == s_fs_last_frame) {
            return;
        }
        s_fs_last_frame = cur_frame;
    } else {
        s_fs_last_self  = x19;
        s_fs_last_wm    = wm;
        s_fs_last_mute  = mute_sig;
        s_fs_last_frame = cur_frame;
    }
#else
    (void)mute_sig;
#endif

    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0xf0ull);
    c->sp = (uint64_t)sp;

    int do_update = 0;
    if (x21 != 0ull && b_c8 == 0u) {
        int stop_all = 0;
        if (g_7d0 != 0u && m_ld8(m, g_7d0 + 0xb4u) != 0u) {
            stop_all = 1;
        } else if (m_ld8(m, (uint32_t)x21 + 0x80u) != 0u) {
            stop_all = 1;
        }
        if (stop_all) {
            static const uint32_t k_offs[9] = {
                0x70u, 0x98u, 0xc0u, 0xe8u, 0x110u, 0x138u, 0x160u, 0x188u, 0x1b0u
            };
            static const uint64_t k_lrs[9] = {
                0x01712a74ull, 0x01712a80ull, 0x01712a8cull,
                0x01712a98ull, 0x01712aa4ull, 0x01712ab0ull,
                0x01712abcull, 0x01712ac8ull, 0x01712ad4ull
            };
            for (uint32_t i = 0u; i < 9u; i++) {
                c->x[0] = (uint64_t)(x19 + k_offs[i]);
                c->x[1] = 0xffffffffull;
                t51_call(c, 0x0264b680ull, k_lrs[i]);
            }
        } else {
            do_update = 1;
        }
    }

    if (do_update) {
        c->x[0] = (uint64_t)wm;
        c->x[1] = 0ull;
        t51_call(c, 0x01795300ull, 0x01712be0ull);
        uint64_t cam = c->x[0];
        uint32_t x22 = m_ldp32(m, x19 + 0x1e0u);
        if (cam != 0ull && x22 != 0u) {
            m_st64(m, sp + 0x28u, m_ld64(m, (uint32_t)x21 + 0x50u));
            m_st32(m, sp + 0x30u, m_ld32(m, (uint32_t)x21 + 0x58u));
            c->x[0] = (uint64_t)(sp + 0x28u);
            t51_call(c, 0x0173cbd0ull, 0x01712c0cull);
            float s8 = v_getf32(&c->v[2], 0);

            c->x[0] = cam + 0x38ull;
            t51_call(c, 0x0173cbd0ull, 0x01712c18ull);
            float s9  = v_getf32(&c->v[0], 0);
            float s2c = v_getf32(&c->v[2], 0);

            uint32_t wm2  = m_ldp32(m, m_ldp32(m, 0x042d0780u));
            uint32_t p70b = m_ldp32(m, wm2 + 0x70u);
            float s1 = m_ldf32(m, p70b + 0xe4u);
            float s0 = m_ldf32(m, p70b + 0xdcu);
            float s3 = t51_negf_exact(s1);
            s0 = t51_negf_exact(s0);
            float s11 = s2c - s8;
            // ARM64 `fcmp s1, #0.0; fcsel s1, s1, s3, hi` -> `!(s1 <= 0.0f)`
            float s1_abs = (s1 > 0.0f || s1 != s1) ? s1 : s3;
            float s12 = s11 * (s0 / s1_abs);

            c->x[0] = (uint64_t)(x22 + 0x190u);
            t51_call(c, m_ld64(m, m_ldp32(m, x22 + 0x190u) + 0xf0u), 0x01712c60ull);
            float s13 = m_ldf32(m, (uint32_t)c->x[0]);
            float s10 = s12 * s13;
            float k_m150 = t51_u32_to_f32(0xc3160000u); // -150.0f @ 0x039d5cf0
            float k_175  = t51_u32_to_f32(0x432f0000u); // 175.0f  @ 0x039d60d0
            float t_z = (s11 + k_m150) / k_175;

            uint32_t p1c0 = x22 + 0x1c0u;
            c->x[0] = (uint64_t)p1c0;
            t51_call(c, m_ld64(m, m_ldp32(m, p1c0) + 0xf0u), 0x01712c94ull);
            float s14 = m_ldf32(m, (uint32_t)c->x[0]);
            c->x[0] = (uint64_t)p1c0;
            t51_call(c, m_ld64(m, m_ldp32(m, p1c0) + 0xf0u), 0x01712ca8ull);
            float s0_lim = s14 + (t_z * (m_ldf32(m, (uint32_t)c->x[0] + 4u) - s14));
            float neg_s10 = t51_negf_exact(s12 * s13);
            float abs_s10 = (s10 < 0.0f) ? neg_s10 : s10;
            // ARM64 `fcmp s1, s0; b.le L_cd8` -> taken on !(abs_s10 > s0_lim)
            if (abs_s10 > s0_lim) {
                float neg_lim = t51_negf_exact(s0_lim);
                s10 = (s10 > 0.0f) ? s0_lim : neg_lim;
            }
            s9 = s9 + s10;

            uint32_t x20_158 = x22 + 0x158u;
            c->x[0] = (uint64_t)x20_158;
            t51_call(c, m_ld64(m, m_ldp32(m, x20_158) + 0xf0u), 0x01712cf0ull);
            uint32_t p_off = (uint32_t)c->x[0];
            float base_x = s9 + m_ldf32(m, p_off + 0u);
            float base_y = m_ldf32(m, p_off + 4u) + 0.0f;
            float base_z = s8 + m_ldf32(m, p_off + 8u);

            t51_call(c, 0x01567f30ull, 0x01712d0cull);
            float step = v_getf32(&c->v[0], 0);
            float step0 = step * 0.0f;
            float px0 = step0 + base_x;
            float py0 = step0 + base_y;
            float pz0 = step0 + base_z;

            // Probe 0: slot +0x70 (water first)
            m_stf32(m, sp + 0x18u, px0);
            m_stf32(m, sp + 0x1cu, py0);
            m_stf32(m, sp + 0x20u, pz0);
            c->x[0] = (uint64_t)(sp + 8u);
            c->x[1] = (uint64_t)(sp + 0x18u);
            t51_call(c, 0x01567f90ull, 0x01712d40ull);
            t51_017129d0_emit_slot(c, sp, x19, x20_158, 0x70u, 0x04496ff8ull, 1);

            // Probe 1: slot +0x98 (water first, z + step)
            m_stf32(m, sp + 0x18u, px0);
            m_stf32(m, sp + 0x1cu, py0);
            m_stf32(m, sp + 0x20u, step + base_z);
            c->x[0] = (uint64_t)(sp + 8u);
            c->x[1] = (uint64_t)(sp + 0x18u);
            t51_call(c, 0x01567f90ull, 0x01712e98ull);
            t51_017129d0_emit_slot(c, sp, x19, x20_158, 0x98u, 0x04496ff8ull, 1);

            // Probes 2..8: 7 offsets from 0x039f76bc (stride 12B), slots +0xc0..+0x1b0 (river first)
            uint32_t tab_va = 0x039f76c0u;
            for (uint32_t h_off = 0xc0u; h_off < 0x1d8u; h_off += 0x28u, tab_va += 0xcu) {
                float ox = (step * m_ldf32(m, tab_va - 4u)) + base_x;
                float oy = (step * m_ldf32(m, tab_va + 0u)) + base_y;
                float oz = (step * m_ldf32(m, tab_va + 4u)) + base_z;
                m_stf32(m, sp + 0x18u, ox);
                m_stf32(m, sp + 0x1cu, oy);
                m_stf32(m, sp + 0x20u, oz);
                c->x[0] = (uint64_t)(sp + 8u);
                c->x[1] = (uint64_t)(sp + 0x18u);
                t51_call(c, 0x01567f90ull, 0x01713040ull);
                t51_017129d0_emit_slot(c, sp, x19, x20_158, h_off, 0x04497008ull, 0);
            }
        }
    }

    // Final player-speed parameter + commit 0x026500d0
    m_st8(m,  sp + 0x30u, 0u);
    m_st64(m, sp + 0x38u, 0ull);
    m_st8(m,  sp + 0x40u, 1u);
    m_st64(m, sp + 0x28u, m_ld64(m, 0x042e77c8u) + 0x10ull);

    c->x[0] = (uint64_t)(sp + 8u);
    c->x[1] = m_ld64(m, 0x042d1d68u);
    c->x[2] = 0ull;
    t51_call_hle(c, hle_game_0103fe00, 0x0103fe00ull, 0x01712b08ull);

    uint64_t actor = m_ld64(m, sp + 8u);
    if (actor != 0ull) {
        uint32_t g_va = m_ldp32(m, 0x042d1d70u);
        uint8_t  gb   = m_ld8(m, g_va);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if ((gb & 1u) == 0u) {
            c->x[0] = (uint64_t)g_va;
            t51_call(c, 0x0320e3e0ull, 0x017131f4ull);
            if ((uint32_t)c->x[0] != 0u) {
                m_st64(m, m_ldp32(m, 0x042d1d78u), m_ld64(m, 0x042d1620u) + 0x10ull);
                c->x[0] = (uint64_t)m_ldp32(m, 0x042d1d70u);
                t51_call(c, 0x0320e3f0ull, 0x0171321cull);
            }
        }
        uint64_t fn20 = m_ld64(m, m_ldp32(m, (uint32_t)actor) + 0x20u);
        c->x[0] = actor;
        c->x[1] = m_ld64(m, 0x042d1d78u);
        t51_call(c, fn20, 0x01712b38ull);
        if ((c->x[0] & 1ull) == 0ull) {
            m_st8(m, sp + 0x12u, 0u);
        }
    }

    float spd = 0.0f;
    if (m_ld8(m, sp + 0x12u) != 0u) {
        uint64_t act2 = m_ld64(m, sp + 8u);
        if (act2 != 0ull) {
            c->x[0] = act2;
            t51_call(c, 0x01133e60ull, 0x01712b58ull);
            uint32_t vp = (uint32_t)c->x[0];
            float vx = m_ldf32(m, vp + 0u);
            float vy = m_ldf32(m, vp + 4u);
            float vz = m_ldf32(m, vp + 8u);
            float sq = ((vx * vx) + (vy * vy)) + (vz * vz);
            spd = sqrtf(sq);
            if (spd != spd) {
                v_set32(&c->v[0], t51_f32_to_u32(sq));
                t51_call(c, 0x0320e570ull, 0x01712b88ull);
                spd = v_getf32(&c->v[0], 0);
            }
        }
    }
    m_stf32(m, sp + 0x44u, spd);
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = (uint64_t)(sp + 8u);
    t51_call(c, 0x01040040ull, 0x01712b94ull);
#endif
    // Note: 0x01040040 is a verified 1-insn `ret` no-op in ACNH v1.0.0.

    m_st64(m, sp + 0x08u, 0ull);
    m_st64(m, sp + 0x10u, (uint64_t)(sp + 0x28u));
    c->x[0] = (uint64_t)(x19 + 0x38u);
    c->x[1] = (uint64_t)(sp + 8u);
    t51_call_hle(c, hle_game_026500d0, 0x026500d0ull, 0x01712ba8ull);

    c->sp = saved_sp;
}

// ============================================================================
// Group 7 — Wave O Cut C7: AppSys::FrameStart + 3 Hot Leaves (5 PCs)
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE
// Complete NSO-verified 1-insn `ret` whitelist for WorldMgr sub-manager vtable[+0x70]
// across all 56 WorldMgr sub-manager vtables (ZERO guest reads < GUEST_LO!).
static inline int t51_is_world_v70_noop(uint64_t fn) {
    switch (fn) {
    case 0x01660e00ull:
    case 0x01661ba0ull:
    case 0x01661bb0ull:
    case 0x01663450ull:
    case 0x01666110ull:
    case 0x01711a10ull:
    case 0x01738210ull:
    case 0x0173b020ull:
    case 0x0173c040ull:
    case 0x01757c00ull:
    case 0x01764210ull:
    case 0x01791dc0ull:
    case 0x01797f50ull:
    case 0x0179dd10ull:
    case 0x017a0cf0ull:
        return 1;
    default:
        return 0;
    }
}
#endif

// 7.1: 0x01793c10 (57 insns) — WorldMgr::v70 32-slot loop (hoisted 0x02f027b0 & lda8 guard!)
ACNH_HOT void hle_game_01793c10(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t x19  = m_ldp32(m, 0x042e7078u);
    uint64_t x20  = m_ld64(m, 0x042e7080u);
    uint64_t x24  = m_ld64(m, 0x042e70a0u) + 0x10ull;
    uint32_t base = (uint32_t)c->x[0] + 0x40u;

#ifndef GAME_HOT_HLE_STANDALONE
    // Hoist [0x042e7078] acquire-guard check & SceneMgr state check ONCE outside the 32-slot loop!
    uint8_t gb = m_ld8(m, x19);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    int guard_init = ((gb & 1u) != 0u);
    uint32_t sm_slot = m_ldp32(m, 0x042d0c88u);

    for (uint32_t off = 0u; off < 0x100u; off += 8u) {
        uint64_t obj = m_ld64(m, base + off);
        if (obj == 0ull) {
            continue;
        }
        if (__builtin_expect(!guard_init, 0)) {
            c->x[0] = (uint64_t)x19;
            t51_call(c, 0x0320e3e0ull, 0x01793c58ull);
            if ((uint32_t)c->x[0] != 0u) {
                m_st64(m, (uint32_t)x20, x24);
                c->x[0] = (uint64_t)x19;
                t51_call(c, 0x0320e3f0ull, 0x01793c68ull);
            }
            guard_init = 1;
        }
        uint32_t vt    = m_ldp32(m, (uint32_t)obj);
        uint64_t vfn70 = m_ld64(m, vt + 0x70u);
        if (t51_is_world_v70_noop(vfn70)) {
            continue;
        }
        uint64_t sm_mgr = m_ld64(m, sm_slot);
        uint64_t sc     = (sm_mgr != 0ull) ? m_ld64(m, (uint32_t)sm_mgr + 0x330u) : 0ull;
        uint32_t w25    = (sc != 0ull && m_ld32(m, (uint32_t)sc + 8u) == 4u) ? 1u : 0u;
        if (w25 == 0u) {
            uint64_t vfn0 = m_ld64(m, vt);
            c->x[0] = obj;
            c->x[1] = x20;
            t51_call(c, vfn0, 0x01793cb8ull);
            if ((c->x[0] & 1ull) == 0ull) {
                continue;
            }
            vfn70 = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x70u);
        }
        c->x[0] = obj;
        t51_call(c, vfn70, 0x01793cd0ull);
    }
#else
    for (uint32_t off = 0u; off < 0x100u; off += 8u) {
        t51_call(c, 0x02f027b0ull, 0x01793c70ull);
        uint64_t sc = c->x[0];
        uint32_t w25 = (sc != 0ull && m_ld32(m, (uint32_t)sc + 8u) == 4u) ? 1u : 0u;
        uint64_t obj = m_ld64(m, base + off);
        if (obj == 0ull) continue;
        uint8_t gb = m_ld8(m, x19);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if ((gb & 1u) == 0u) {
            c->x[0] = (uint64_t)x19;
            t51_call(c, 0x0320e3e0ull, 0x01793c58ull);
            if ((uint32_t)c->x[0] != 0u) {
                m_st64(m, (uint32_t)x20, x24);
                c->x[0] = (uint64_t)x19;
                t51_call(c, 0x0320e3f0ull, 0x01793c68ull);
            }
        }
        uint64_t vfn0 = m_ld64(m, m_ldp32(m, (uint32_t)obj));
        c->x[0] = obj;
        c->x[1] = x20;
        t51_call(c, vfn0, 0x01793cb8ull);
        if (((w25 | (uint32_t)c->x[0]) & 1u) != 0u) {
            uint64_t vfn70 = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x70u);
            c->x[0] = obj;
            t51_call(c, vfn70, 0x01793cd0ull);
        }
    }
#endif
}

// 7.2: 0x01096700 (54 insns) — AppSys::FrameStart (elides 2x 1-insn no-op 0x02c4fa20!)
ACNH_HOT void hle_game_01096700(Cpu *c) {
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q8 Eng 6 / E8: Join prior frame's async prio-16 Core-2 XLink+AAL+SoundMgr
    // STRICTLY BEFORE 0x010d1f20 & next-frame actor updates!
    t51_join_audbg_c2_if_pending();
#endif
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t x20 = m_ldp32(m, 0x042d3c90u);
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x80ull);
    c->sp = (uint64_t)sp;

    c->x[0] = m_ld64(m, x20);
    t51_call_hle(c, hle_game_010d1f20, 0x010d1f20ull, 0x01096724ull);

#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0f60u));
    t51_call(c, 0x02c4fa20ull, 0x01096734ull);
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3c98u));
    t51_call(c, 0x02c4fa20ull, 0x01096744ull);
#endif
    // Note: 0x02c4fa20 is a verified 1-insn `ret` no-op in ACNH v1.0.0.

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d2910u));
#ifndef GAME_HOT_HLE_STANDALONE
    t51_call_hle(c, hle_game_011b0270, 0x011b0270ull, 0x01096754ull);
#else
    t51_call(c, 0x011b0270ull, 0x01096754ull);
#endif

    m_st64(m, (uint32_t)x19 + 0x508u, m_ld64(m, (uint32_t)x19 + 0x508u) + 1ull);

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0780u));
    t51_call_hle(c, hle_game_01793c10, 0x01793c10ull, 0x01096770ull);

    uint64_t vt_ss = m_ld64(m, 0x042d0668u) + 0x10ull;
    uint64_t empty = m_ld64(m, 0x042d0660u);
    m_st16(m, sp + 0x18u, 0u);
    m_st64(m, sp + 0x20u, x19 + 0x288ull);
    m_st64(m, sp + 0x28u, 0ull);
    m_st64(m, sp + 0x30u, 0ull);
    m_st64(m, sp + 0x38u, 0ull);
    m_st64(m, sp + 0x40u, x19 + 0x1f0ull);
    m_st64(m, sp + 0x48u, 0ull);
    m_st64(m, sp + 0x50u, vt_ss);
    m_st64(m, sp + 0x58u, empty);
    m_st64(m, sp + 0x08u, vt_ss);
    m_st64(m, sp + 0x10u, 0x0394feb3ull);

    t51_safestr_assign_029904f0(c, sp + 0x50u, sp + 8u, 0x010967bcull);

    c->x[0] = m_ld64(m, x20);
    c->x[1] = (uint64_t)(sp + 0x18u);
    t51_call_hle(c, hle_game_010d1e00, 0x010d1e00ull, 0x010967c8ull);

    c->sp = saved_sp;
}

// 7.3: 0x02957250 (193 insns) — nn::g3d bone retarget quaternion leaf (0-ULP bit-exact;
//      exported non-static and direct-called from hle_game_02959cc0 in t14_gfx.c!)
ACNH_HOT void hle_game_02957250(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint32_t x2  = (uint32_t)c->x[2];

    float v3[4] = {
        m_ldf32(m, x2 + 0x54u),
        m_ldf32(m, x2 + 0x58u),
        m_ldf32(m, x2 + 0x5cu),
        0.0f
    };
    float s1 = ((v3[2] * v3[2]) + (v3[0] * v3[0])) + ((v3[3] * v3[3]) + (v3[1] * v3[1]));
    if (s1 == 0.0f) {
        c->x[0] = 0ull;
        return;
    }
    float s0 = sqrtf(s1);
    if (s0 != s0) {
        v_set32(&c->v[0], t51_f32_to_u32(s1));
        t51_call(c, 0x0320e570ull, 0x029572b0ull);
        s0 = v_getf32(&c->v[0], 0);
    }

    float v4[4] = {
        m_ldf32(m, x20 + 0x54u),
        m_ldf32(m, x20 + 0x58u),
        m_ldf32(m, x20 + 0x5cu),
        0.0f
    };
    float s6 = ((v4[2] * v4[2]) + (v4[0] * v4[0])) + ((v4[3] * v4[3]) + (v4[1] * v4[1]));
    if (s6 == 0.0f) {
        c->x[0] = 0ull;
        return;
    }

    const float s10 = 1.0f;
    float s5 = s10 / s0;
    float v17[4] = { v3[0] * s5, v3[1] * s5, v3[2] * s5, v3[3] * s5 };

    float s0_b = sqrtf(s6);
    if (s0_b != s0_b) {
        v_set32(&c->v[0], t51_f32_to_u32(s6));
        t51_call(c, 0x0320e570ull, 0x02957324ull);
        s0_b = v_getf32(&c->v[0], 0);
    }

    float s0_c = s5 * (s6 / s0_b);
    float s8   = sqrtf(s0_c);

    // Exact NEON frsqrte + 2x frsqrts on s6
    float y = t51_frsqrte_f32(s6);
    y = y * t51_frsqrts_f32(y, s6 * y);
    y = y * t51_frsqrts_f32(y, s6 * y);
    uint32_t nz_mask = (s6 == 0.0f) ? 0u : 0xffffffffu;
    float v18[4] = {
        t51_u32_to_f32(t51_f32_to_u32(v4[0] * y) & nz_mask),
        t51_u32_to_f32(t51_f32_to_u32(v4[1] * y) & nz_mask),
        t51_u32_to_f32(t51_f32_to_u32(v4[2] * y) & nz_mask),
        t51_u32_to_f32(t51_f32_to_u32(v4[3] * y) & nz_mask),
    };

    float dot_s1 = (((v17[2] * v18[2]) + (v17[0] * v18[0])) +
                    ((v17[3] * v18[3]) + (v17[1] * v18[1]))) + s10;
    float s9 = dot_s1 + dot_s1;

    if (s8 != s8) {
        v_set32(&c->v[0], t51_f32_to_u32(s0_c));
        t51_call(c, 0x0320e570ull, 0x0295748cull);
        s8 = v_getf32(&c->v[0], 0);
    }

    const float eps = t51_u32_to_f32(0x34000000u); // 1.1920929e-7f @ 0x039d6484
    if (s9 < eps) {
        // Anti-parallel 180-deg branch (lines 83-141 of 02957250.asm)
        uint32_t u0 = m_ld32(m, m_ldp32(m, 0x043179e0u));
        float    f1 = m_ldf32(m, m_ldp32(m, 0x04317890u));
        float    f2 = m_ldf32(m, m_ldp32(m, 0x04317900u));
        float    ang = (f2 * 0.5f) * ((float)u0 / f1);
        int64_t  x9  = t51_fcvtzs_i64(ang);

        int cond_le = !(v17[0] > v17[1]); // exact ARM64 `fcmp s17, s2; le` (true on NaN)
        float v3_0   = cond_le ? 0.0f : t51_negf_exact(v17[2]);
        float s2_sel = cond_le ? t51_negf_exact(v17[1]) : v17[0];

        float norm2 = ((s2_sel * s2_sel) + (v3_0 * v3_0)) + (0.0f + 0.0f);
        uint32_t lut = m_ldp32(m, 0x043179e8u) + (((uint32_t)((uint64_t)x9 >> 24) & 0xffu) << 4);
        float frac   = (float)((uint32_t)x9 & 0xffffffu) * t51_u32_to_f32(0x33800000u);
        float l0     = m_ldf32(m, lut + 0u);
        float l4     = m_ldf32(m, lut + 4u);
        float l8     = m_ldf32(m, lut + 8u);
        float lc     = m_ldf32(m, lut + 12u);

        float s5_val = s8 * (l4 + (lc * frac));
        float sc     = s5_val / norm2;
        m_stf32(m, x19 + 0x0u, sc * v3_0);
        m_stf32(m, x19 + 0x4u, sc * 0.0f);
        m_stf32(m, x19 + 0x8u, s2_sel * sc);
        m_stf32(m, x19 + 0xcu, s8 * (l0 + (l8 * frac)));
        c->x[0] = 1ull;
        return;
    }

    float s0_sq = sqrtf(s9);
    if (s0_sq != s0_sq) {
        v_set32(&c->v[0], t51_f32_to_u32(s9));
        t51_call(c, 0x0320e570ull, 0x029574bcu);
        s0_sq = v_getf32(&c->v[0], 0);
    }

    // Exact tbl + fmul + fmls cross product
    float c0 = fmaf(-v17[2], v18[1], v17[1] * v18[2]);
    float c1 = fmaf(-v17[0], v18[2], v17[2] * v18[0]);
    float c2 = fmaf(-v17[1], v18[0], v17[0] * v18[1]);

    float inv_sq = s10 / s0_sq;
    float s1_sc  = s8 * inv_sq;
    m_stf32(m, x19 + 0x0u, s1_sc * c0);
    m_stf32(m, x19 + 0x4u, s1_sc * c1);
    m_stf32(m, x19 + 0x8u, s1_sc * c2);
    m_stf32(m, x19 + 0xcu, ((s8 * 0.5f) * s9) * inv_sq);
    c->x[0] = 1ull;
}

// 7.4: 0x025c5580 (77 insns) — FieldSound 2D active-region grid scan
ACNH_HOT void hle_game_025c5580(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint64_t x19 = c->x[1];

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d1ba8u));
    c->x[1] = 0ull;
    t51_call_hle(c, hle_game_01565070, 0x01565070ull, 0x025c55bcull);
    uint32_t x21 = (uint32_t)c->x[0];

    uint32_t rows = m_ld32(m, x20 + 0xcu);
    if (rows == 0u) {
        c->x[0] = 0ull;
        return;
    }

    uint32_t cols = m_ld32(m, x20 + 8u);
    uint64_t arr  = m_ld64(m, x20 + 0x10u);
    int32_t  minx = (int32_t)m_ld32(m, x21 + 0x20u);
    int32_t  miny = (int32_t)m_ld32(m, x21 + 0x24u);
    int32_t  maxx = (int32_t)m_ld32(m, x21 + 0x30u);
    int32_t  maxy = (int32_t)m_ld32(m, x21 + 0x34u);

    uint32_t w24 = 0u, w25 = 0u;
    for (;;) {
        int32_t  idx  = (int32_t)(w24 * cols + w25);
        uint32_t elem = (uint32_t)(arr + (int64_t)idx * 0x228ll);
        // Inlined 0x025c4d90: ([elem + 0x224] & 6) == 2
        if ((m_ld32(m, elem + 0x224u) & 6u) == 2u) {
            int32_t stride = (int32_t)m_ld32(m, x20);
            int32_t gx = stride * (int32_t)w25;
            int32_t gy = stride * (int32_t)w24;
            // Inlined 0x0152c770: [x21+0x20..0x34] inclusive 2D containment
            if (minx <= gx && gx <= maxx && miny <= gy && gy <= maxy) {
                uint64_t saved_sp = c->sp;
                uint32_t sp       = (uint32_t)(saved_sp - 0x80ull);
                c->sp = (uint64_t)sp;
                uint64_t vt = m_ld64(m, 0x042e49e8u) + 0x10ull;
                m_st64(m, sp + 0x10u, vt);
                m_st32(m, sp + 0x18u, (uint32_t)gx);
                m_st32(m, sp + 0x1cu, (uint32_t)gy);
                int32_t s_m1 = stride - 1;
                int32_t rx   = gx + s_m1;
                int32_t ry   = gy + s_m1;
                int32_t limx = (int32_t)m_ld32(m, x21 + 0x30u);
                int32_t limy = (int32_t)m_ld32(m, x21 + 0x34u);
                m_st64(m, sp + 0x00u, vt);
                m_st32(m, sp + 0x08u, (uint32_t)((rx < limx) ? rx : limx));
                m_st32(m, sp + 0x0cu, (uint32_t)((ry < limy) ? ry : limy));
                c->x[0] = x19;
                c->x[1] = (uint64_t)(sp + 0x10u);
                c->x[2] = (uint64_t)sp;
                t51_call(c, 0x0156bba0ull, 0x025c5680ull);
                c->sp   = saved_sp;
                c->x[0] = 1ull;
                return;
            }
        }
        uint32_t next_x = w25 + 1u;
        if ((int32_t)next_x >= (int32_t)cols) {
            w25 = 0u;
            w24 += 1u;
            if (w24 == rows) break;
        } else {
            w25 = next_x;
        }
    }
    c->x[0] = 0ull;
}

// Helpers for 0x025e77c0
static inline float t51_025e77c0_sinf(Cpu *c, float x, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    v_set32(&c->v[0], t51_f32_to_u32(x));
    t51_call(c, 0x0320e580ull, ret_lr);
    return v_getf32(&c->v[0], 0);
#else
    (void)c; (void)ret_lr;
    return t51_sinf_exact(x);
#endif
}

static inline float t51_025e77c0_cosf(Cpu *c, float x, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    v_set32(&c->v[0], t51_f32_to_u32(x));
    t51_call(c, 0x0320e590ull, ret_lr);
    return v_getf32(&c->v[0], 0);
#else
    (void)c; (void)ret_lr;
    return t51_cosf_exact(x);
#endif
}

static inline void t51_025e77c0_init_info_struct(uint8_t *m, uint32_t sp) {
    m_st8(m,  sp + 0x30u, 0u);
    m_st64(m, sp + 0x34u, 0xffffffffffffffffull);
    m_st64(m, sp + 0x3cu, 0xffffffffffffffffull);
    m_st32(m, sp + 0x44u, 0xffffffffu);
    m_st64(m, sp + 0x48u, 0x00000000bf800000ull);
    m_st64(m, sp + 0x50u, 0ull);
    m_st64(m, sp + 0x58u, 0xffffffffffffffffull);
    m_st64(m, sp + 0x60u, 0xffffffff00000000ull);
    m_st64(m, sp + 0x68u, 0xffffffff00000000ull);
    m_st64(m, sp + 0x70u, 0xffffffffffffffffull);
    m_st64(m, sp + 0x78u, 0ull);
    m_st64(m, sp + 0x80u, 0x00000000ffffffffull);
    m_st64(m, sp + 0x88u, 0xffffffff00000000ull);
    m_st64(m, sp + 0x90u, 0ull);
    m_st64(m, sp + 0x98u, 0xffffffffffffffffull);
    m_st32(m, sp + 0xa0u, 0xffffffffu);
    m_st32(m, sp + 0xa8u, 0u);
    m_st64(m, sp + 0xb0u, 0ull);
    m_st32(m, sp + 0xb8u, 0u);
    m_st64(m, sp + 0xc0u, 0ull);
    m_st32(m, sp + 0xc8u, 0xffffffffu);
}

// 7.5: 0x025e77c0 (1300 insns) — FieldEnv/SLink ActorSoundState updater (0-ULP bit-exact)
ACNH_HOT void hle_game_025e77c0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t arg1 = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x1d0ull);
    uint32_t x29      = sp + 0x1c0u;
    c->sp = (uint64_t)sp;

    uint64_t x21 = m_ld64(m, arg1 + 0x08u);
    uint32_t x25 = m_ldp32(m, arg1 + 0x10u);

    uint64_t p10 = m_ld64(m, (uint32_t)x21 + 0x10u);
    if (p10 != 0ull) {
        c->x[0] = p10;
        c->x[1] = (uint64_t)(x19 + 0x1b0u);
        c->x[2] = (uint64_t)(x19 + 0x1e0u);
        c->x[3] = 0ull;
        t51_call(c, 0x0265ea90ull, 0x025e7814ull);
    }

    // 1. Transform / Euler matrix + 4x4 transpose update (skipped if unchanged within +-1.1920929e-7f)
    uint32_t pos_va = m_ldp32(m, x25 + 0x10u);
    if (pos_va != 0u) {
        const float eps_p = t51_u32_to_f32(0x34000000u); // +1.1920929e-7f
        const float eps_n = t51_u32_to_f32(0xb4000000u); // -1.1920929e-7f
        uint32_t px_u = m_ld32(m, pos_va + 0u);
        uint32_t py_u = m_ld32(m, pos_va + 4u);
        uint32_t pz_u = m_ld32(m, pos_va + 8u);
        uint32_t rx_u = m_ld32(m, x25 + 0x58u);
        uint32_t ry_u = m_ld32(m, x25 + 0x5cu);
        uint32_t rz_u = m_ld32(m, x25 + 0x60u);
        uint32_t sx_u = m_ld32(m, x25 + 0x64u);
        uint32_t sy_u = m_ld32(m, x25 + 0x68u);
        uint32_t sz_u = m_ld32(m, x25 + 0x6cu);

        float d;
        uint32_t eq_pos = 0u;
        d = m_ldf32(m, x19 + 0x810u) - t51_u32_to_f32(px_u);
        if (d <= eps_p && d >= eps_n) {
            d = m_ldf32(m, x19 + 0x814u) - t51_u32_to_f32(py_u);
            if (d <= eps_p && d >= eps_n) {
                d = m_ldf32(m, x19 + 0x818u) - t51_u32_to_f32(pz_u);
                eq_pos = (d >= eps_n && d <= eps_p) ? 1u : 0u;
            }
        }
        uint32_t eq_rot = 0u;
        d = m_ldf32(m, x19 + 0x81cu) - t51_u32_to_f32(rx_u);
        if (d <= eps_p && d >= eps_n) {
            d = m_ldf32(m, x19 + 0x820u) - t51_u32_to_f32(ry_u);
            if (d <= eps_p && d >= eps_n) {
                d = m_ldf32(m, x19 + 0x824u) - t51_u32_to_f32(rz_u);
                eq_rot = (d >= eps_n && d <= eps_p) ? 1u : 0u;
            }
        }
        uint32_t eq_scl = 0u;
        d = m_ldf32(m, x19 + 0x828u) - t51_u32_to_f32(sx_u);
        if (d <= eps_p && d >= eps_n) {
            d = m_ldf32(m, x19 + 0x82cu) - t51_u32_to_f32(sy_u);
            if (d <= eps_p && d >= eps_n) {
                d = m_ldf32(m, x19 + 0x830u) - t51_u32_to_f32(sz_u);
                eq_scl = (d >= eps_n && d <= eps_p) ? 1u : 0u;
            }
        }

        if (!(eq_pos && eq_rot && eq_scl)) {
            float rx = t51_u32_to_f32(rx_u);
            float ry = t51_u32_to_f32(ry_u);
            float rz = t51_u32_to_f32(rz_u);
            float sx = t51_u32_to_f32(sx_u);
            float sy = t51_u32_to_f32(sy_u);
            float sz = t51_u32_to_f32(sz_u);

            float sr_x = t51_025e77c0_sinf(c, rx, 0x025e79a4ull);
            float sr_y = t51_025e77c0_sinf(c, ry, 0x025e79b8ull);
            float sr_z = t51_025e77c0_sinf(c, rz, 0x025e79c8ull);
            float cr_x = t51_025e77c0_cosf(c, rx, 0x025e79d8ull);
            float cr_y = t51_025e77c0_cosf(c, ry, 0x025e79e8ull);
            float cr_z = t51_025e77c0_cosf(c, rz, 0x025e79f4ull);

            float m00 = (cr_y * cr_z) * sx;
            float m10 = (sr_z * cr_y) * sx;
            float m20 = t51_negf_exact(sr_y * sx);
            float s2  = sr_x * sr_y;
            float s3  = sr_z * cr_x;
            float s1  = cr_x * cr_z;
            float m01 = sy * ((s2 * cr_z) - s3);
            float m11 = sy * ((s2 * sr_z) + s1);
            float m21 = sy * (sr_x * cr_y);
            float m02 = ((sr_x * sr_z) + (sr_y * s1)) * sz;
            float m12 = ((sr_y * s3) - (sr_x * cr_z)) * sz;
            float m22 = (cr_x * cr_y) * sz;

            m_stf32(m, x19 + 0x1b0u, m00); m_stf32(m, x19 + 0x1b4u, m01);
            m_stf32(m, x19 + 0x1b8u, m02); m_st32(m,  x19 + 0x1bcu, px_u);
            m_stf32(m, x19 + 0x1c0u, m10); m_stf32(m, x19 + 0x1c4u, m11);
            m_stf32(m, x19 + 0x1c8u, m12); m_st32(m,  x19 + 0x1ccu, py_u);
            m_stf32(m, x19 + 0x1d0u, m20); m_stf32(m, x19 + 0x1d4u, m21);
            m_stf32(m, x19 + 0x1d8u, m22); m_st32(m,  x19 + 0x1dcu, pz_u);

            // Exact st2 3x4 -> 4x4 transpose at [x19 + 0x840..0x87c]
            m_stf32(m, x19 + 0x840u, m00); m_stf32(m, x19 + 0x844u, m10);
            m_stf32(m, x19 + 0x848u, m20); m_st32(m,  x19 + 0x84cu, 0u);
            m_stf32(m, x19 + 0x850u, m01); m_stf32(m, x19 + 0x854u, m11);
            m_stf32(m, x19 + 0x858u, m21); m_st32(m,  x19 + 0x85cu, 0u);
            m_stf32(m, x19 + 0x860u, m02); m_stf32(m, x19 + 0x864u, m12);
            m_stf32(m, x19 + 0x868u, m22); m_st32(m,  x19 + 0x86cu, 0u);
            m_st32(m,  x19 + 0x870u, px_u); m_st32(m,  x19 + 0x874u, py_u);
            m_st32(m,  x19 + 0x878u, pz_u); m_st32(m,  x19 + 0x87cu, 0u);

            uint32_t g_6b0 = m_ldp32(m, 0x042d06b0u);
            m_st64(m, sp + 0x30u, m_ld64(m, g_6b0));
            m_st32(m, sp + 0x38u, m_ld32(m, g_6b0 + 8u));
            m_st32(m, sp + 0x3cu, 0u);
            uint64_t p1a8 = m_ld64(m, x19 + 0x1a8u);
            if (p1a8 != 0ull) {
                uint64_t mdl = m_ld64(m, (uint32_t)p1a8 + 0x8a8u);
                if (mdl != 0ull) {
                    c->x[0] = mdl;
                    c->x[1] = (uint64_t)(sp + 0x30u);
                    t51_call(c, 0x02ab81e0ull, 0x025e7b14ull);
                }
            }
            uint32_t y_mdl_u = m_ld32(m, sp + 0x34u);

#ifdef GAME_HOT_HLE_STANDALONE
            sr_x = t51_025e77c0_sinf(c, rx, 0x025e7b24ull);
            sr_y = t51_025e77c0_sinf(c, ry, 0x025e7b34ull);
            sr_z = t51_025e77c0_sinf(c, rz, 0x025e7b40ull);
            cr_x = t51_025e77c0_cosf(c, rx, 0x025e7b4cull);
            cr_y = t51_025e77c0_cosf(c, ry, 0x025e7b58ull);
            cr_z = t51_025e77c0_cosf(c, rz, 0x025e7b64ull);
#endif
            float u1 = sr_x * sr_y;
            float u2 = sr_z * cr_x;
            float u3 = cr_x * cr_z;
            m_stf32(m, x19 + 0x1e0u, cr_y * cr_z);
            m_stf32(m, x19 + 0x1e4u, (u1 * cr_z) - u2);
            m_stf32(m, x19 + 0x1e8u, (sr_x * sr_z) + (sr_y * u3));
            m_st32(m,  x19 + 0x1ecu, px_u);
            m_stf32(m, x19 + 0x1f0u, sr_z * cr_y);
            m_stf32(m, x19 + 0x1f4u, (u1 * sr_z) + u3);
            m_stf32(m, x19 + 0x1f8u, (sr_y * u2) - (sr_x * cr_z));
            m_st32(m,  x19 + 0x1fcu, y_mdl_u);
            m_stf32(m, x19 + 0x200u, t51_negf_exact(sr_y));
            m_stf32(m, x19 + 0x204u, sr_x * cr_y);
            m_stf32(m, x19 + 0x208u, cr_x * cr_y);
            m_st32(m,  x19 + 0x20cu, pz_u);

            if (!eq_pos) {
                m_st32(m, x19 + 0x810u, px_u);
                m_st32(m, x19 + 0x814u, py_u);
                m_st32(m, x19 + 0x818u, pz_u);
            }
            if (!eq_rot) {
                m_st32(m, x19 + 0x81cu, rx_u);
                m_st32(m, x19 + 0x820u, ry_u);
                m_st32(m, x19 + 0x824u, rz_u);
            }
            if (!eq_scl) {
                m_st32(m, x19 + 0x828u, sx_u);
                m_st32(m, x19 + 0x82cu, sy_u);
                m_st32(m, x19 + 0x830u, sz_u);
            }
        }
    }

    // 2. One-time actor attribute metadata init ([x19 + 0x894] != 0)
    if (m_ld8(m, x19 + 0x894u) != 0u) {
        uint64_t a_id = m_ld64(m, x25 + 0x28u);
        if (a_id != 0ull) {
            m_st8(m, x19 + 0x894u, 0u);
        }
        c->x[0] = (uint64_t)(sp + 0x30u);
        c->x[1] = a_id;
        t51_call(c, 0x01a9c290ull, 0x025e7c18ull);

        c->x[0] = (uint64_t)(sp + 0x30u);
        t51_call(c, 0x01aab220ull, 0x025e7c20ull);
        uint32_t v0 = (uint32_t)c->x[0];
        m_st32(m, x19 + 0x230u, (v0 >= 7u) ? 0u : (v0 + 1u));

        c->x[0] = (uint64_t)(sp + 0x30u);
        t51_call(c, 0x01aab060ull, 0x025e7c3cull);
        uint32_t v1 = (uint32_t)c->x[0];
        uint32_t t1 = 0x04a55038u;
        m_st32(m, x19 + 0x234u, m_ld32(m, (v1 < 0x19u) ? (t1 + (v1 << 2)) : t1));

        c->x[0] = (uint64_t)(sp + 0x30u);
        t51_call(c, 0x01aa8840ull, 0x025e7c68ull);
        uint32_t v2 = (uint32_t)c->x[0];
        uint32_t t2 = 0x04a55460u;
        m_st32(m, x19 + 0x238u, m_ld32(m, (v2 < 0x37u) ? (t2 + (v2 << 2)) : t2));

        c->x[0] = (uint64_t)(sp + 0x30u);
        t51_call(c, 0x01aa64a0ull, 0x025e7c90ull);
        m_st32(m, x19 + 0x23cu, (uint32_t)c->x[0]);
    }

    // 3. Outdoor flag, speed/wind, directional move mode
    uint32_t outdoor = 0u;
    {
        uint32_t wm = m_ldp32(m, m_ldp32(m, 0x042d0780u));
        if (wm != 0u) {
            uint32_t p70 = m_ldp32(m, wm + 0x70u);
            if (p70 != 0u) {
                outdoor = (uint32_t)(m_ld8(m, p70 + 0xc8u) ^ 1u);
            }
        }
    }
    float s8_spd = m_ldf32(m, x25 + 0x74u);
    t51_call(c, 0x02070b10ull, 0x025e7cc0ull);
    t51_call(c, 0x02045240ull, 0x025e7cc4ull);
    float s0_env = v_getf32(&c->v[0], 0);
    s8_spd = (s8_spd > s0_env) ? s8_spd : s0_env;

    uint32_t dir_mode = 0u;
    {
        uint32_t w8 = m_ld32(m, x25 + 0x78u);
        float vx = m_ldf32(m, x25 + 0x50u);
        float vz = m_ldf32(m, x25 + 0x54u);
        if (vx != 0.0f && vz == 0.0f) {
            if (w8 <= 3u) dir_mode = ((w8 & 1u) != 0u) ? 1u : 2u;
        } else if (vx == 0.0f && vz != 0.0f) {
            if (w8 <= 3u) dir_mode = ((w8 & 1u) != 0u) ? 2u : 1u;
        }
    }

    // 4. Footprint terrain-material histogram (when state in {4, 5})
    uint32_t st_a4 = m_ld32(m, x25 + 0x20u);
    uint32_t st_a8;
    if (st_a4 == 7u || st_a4 == 2u || st_a4 == 3u) {
        st_a8 = 0u;
    } else {
        st_a8 = m_ld32(m, x25 + 0x1cu);
    }
    if ((st_a4 & 0xfffffffeu) == 4u) {
        float x0f = m_ldf32(m, x25 + 0x40u), z0f = m_ldf32(m, x25 + 0x44u);
        float x1f = m_ldf32(m, x25 + 0x48u), z1f = m_ldf32(m, x25 + 0x4cu);
        float nx  = (x1f - x0f) / 5.0f;
        float nz  = (z1f - z0f) / 5.0f;
        uint32_t py_u = m_ld32(m, m_ldp32(m, x25 + 0x10u) + 4u);
        uint32_t hist[30];
        memset(hist, 0, sizeof(hist));
        if (nx > 0.0f && nz > 0.0f) {
            int32_t ix = 0;
            float fx_idx = 0.0f;
            do {
                float px = x0f + (fx_idx * 5.0f);
                int32_t iz = 1;
                float fz_idx = 0.0f;
                do {
                    float pz = z0f + (fz_idx * 5.0f);
                    m_stf32(m, x29 - 0xb8u, px);
                    m_st32(m,  x29 - 0xb4u, py_u);
                    m_stf32(m, x29 - 0xb0u, pz);
                    m_st64(m, sp + 0xe0u, 0xffffffffffffffffull);
                    m_st64(m, sp + 0xe8u, 0xffffffffffffffffull);
                    c->x[0] = (uint64_t)(sp + 0xe0u);
                    c->x[1] = (uint64_t)(x29 - 0xb8u);
                    t51_call(c, 0x025e8c10ull, 0x025e7e20ull);
                    for (uint32_t k = 0u; k < 4u; k++) {
                        uint32_t m_id = m_ld32(m, sp + 0xe0u + (k << 2));
                        hist[(m_id < 0x1eu) ? m_id : 0u] += 1u;
                    }
                    fz_idx = (float)iz;
                    iz++;
                } while (nz > fz_idx);
                ix++;
                fx_idx = (float)ix;
            } while (nx > fx_idx);
        }
        float denom = (nx * 4.0f) * nz;
        for (uint32_t k = 0u; k < 30u; k++) {
            m_stf32(m, x19 + 0x244u + k * 0x28u, (float)(int32_t)hist[k] / denom);
        }
    }

    // 5. Push 10 XLink property values (indices 1..10)
    {
        static const uint64_t k_prop_lrs[9] = {
            0x025e814cull, 0x025e815cull, 0x025e816cull,
            0x025e817cull, 0x025e818cull, 0x025e819cull,
            0x025e81acull, 0x025e81bcull, 0x025e81dcull
        };
        uint32_t vals[9] = {
            m_ld32(m, x19 + 0x230u), m_ld32(m, x19 + 0x728u), m_ld32(m, x19 + 0x234u),
            m_ld32(m, x19 + 0x238u), m_ld32(m, x25 + 0x20u),  m_ld32(m, x25 + 0x1cu),
            m_ld32(m, x19 + 0x23cu), outdoor,                 dir_mode
        };
        for (uint32_t i = 0u; i < 8u; i++) {
            c->x[0] = x21;
            c->x[1] = (uint64_t)(i + 1u);
            c->x[2] = (uint64_t)vals[i];
            t51_call(c, 0x02656de0ull, k_prop_lrs[i]);
        }
        c->x[0] = x21;
        c->x[1] = 9ull;
        v_set32(&c->v[0], t51_f32_to_u32(s8_spd));
        t51_call(c, 0x02656d80ull, 0x025e81ccull);

        c->x[0] = x21;
        c->x[1] = 0xaull;
        c->x[2] = (uint64_t)vals[8];
        t51_call(c, 0x02656de0ull, k_prop_lrs[8]);
    }

    // 6. Action state slot 0 ([x19 + 0x184])
    if (m_ld8(m, x25 + 0x19u) != 0u) {
        m_st32(m, x19 + 0x184u, 0u);
    }
    uint32_t sp20_lo = 0u, sp20_hi = 0u;
    uint32_t cur_184 = m_ld32(m, x19 + 0x184u);
    if (cur_184 != st_a8) {
        uint32_t w20 = st_a8;
        if (st_a8 == 3u) {
            w20 = (cur_184 == 1u) ? 3u : 4u;
        } else if (st_a8 == 7u) {
            w20 = (cur_184 == 5u) ? 7u : 8u;
        }
        int handled_spec = 0;
        if ((m_ld8(m, x19 + 0x180u) & 0x10u) != 0u && (st_a8 == 1u || st_a8 == 5u)) {
            t51_call(c, 0x015ef400ull, (st_a8 == 1u) ? 0x025e8268ull : 0x025e8280ull);
            if ((c->x[0] & 1ull) != 0ull) {
                w20 = (st_a8 == 1u) ? 2u : 6u;
                sp20_lo = 0u;
                sp20_hi = 0u;
                handled_spec = 1;
            }
        }
        if (!handled_spec) {
            if (w20 == 1u || w20 == 4u)      { sp20_lo = 0u; sp20_hi = 1u; }
            else if (w20 == 5u || w20 == 8u) { sp20_lo = 1u; sp20_hi = 0u; }
            else                             { sp20_lo = 0u; sp20_hi = 0u; }
        }
        uint64_t o218 = m_ld64(m, x19 + 0x218u);
        c->x[0] = o218;
        t51_call(c, m_ld64(m, m_ldp32(m, (uint32_t)o218) + 0x20u), 0x025e82fcull);

        uint64_t act_str;
        if (w20 <= 8u) {
            t51_call(c, 0x025eb320ull, 0x025e8314ull);
            act_str = m_ld64(m, (uint32_t)c->x[0] + (w20 << 3));
        } else {
            act_str = 0x039b9d8full;
        }
        c->x[0] = x21;
        c->x[1] = act_str;
        c->x[2] = (uint64_t)m_ld32(m, x19 + 0x210u);
        t51_call(c, 0x02656c50ull, 0x025e8324ull);
        m_st32(m, x19 + 0x184u, st_a8);
        cur_184 = st_a8;
    }

    if ((cur_184 | 4u) == 5u) {
        uint64_t p8 = m_ld64(m, (uint32_t)x21 + 8u);
        if (p8 != 0ull) {
            c->x[0] = p8;
            c->x[1] = 0ull;
            t51_call(c, 0x02c58780ull, 0x025e8348ull);
            uint8_t b180 = m_ld8(m, x19 + 0x180u);
            b180 = ((c->x[0] & 1ull) != 0ull) ? (uint8_t)(b180 | 2u) : (uint8_t)(b180 & 0xfdu);
            m_st8(m, x19 + 0x180u, b180);
        }
    } else {
        m_st8(m, x19 + 0x180u, (uint8_t)(m_ld8(m, x19 + 0x180u) & 0xfdu));
    }

    // 7. Action state slot 1 ([x19 + 0x188]) + extended edge-material trigger
    if (m_ld32(m, x19 + 0x188u) != st_a4) {
        uint64_t o220 = m_ld64(m, x19 + 0x220u);
        c->x[0] = o220;
        t51_call(c, m_ld64(m, m_ldp32(m, (uint32_t)o220) + 0x20u), 0x025e8380ull);
        uint64_t act_str;
        if (st_a4 <= 7u) {
            t51_call(c, 0x025eb170ull, 0x025e839cull);
            act_str = m_ld64(m, (uint32_t)c->x[0] + (st_a4 << 3));
        } else {
            act_str = 0x039b9d8full;
        }
        c->x[0] = x21;
        c->x[1] = act_str;
        c->x[2] = (uint64_t)(m_ld32(m, x19 + 0x210u) + 1u);
        t51_call(c, 0x02656c50ull, 0x025e83b0ull);

        if ((st_a4 & 0xfffffffeu) == 4u) {
            float x0f = m_ldf32(m, x25 + 0x40u), z0f = m_ldf32(m, x25 + 0x44u);
            float x1f = m_ldf32(m, x25 + 0x48u), z1f = m_ldf32(m, x25 + 0x4cu);
            float nx  = (x1f - x0f) / 5.0f;
            float nz  = (z1f - z0f) / 5.0f;
            uint32_t py_u = m_ld32(m, m_ldp32(m, x25 + 0x10u) + 4u);
            float k_p01 = t51_u32_to_f32(0x3c23d70au); // +0.01f
            float k_m01 = t51_u32_to_f32(0xbc23d70au); // -0.01f
            float vx = m_ldf32(m, x25 + 0x50u);
            if (vx > k_p01) {
                nx = nx + 1.0f;
            } else if (vx < k_m01) {
                nx = nx + 1.0f;
                x0f = x0f + (-5.0f);
            }
            float vz = m_ldf32(m, x25 + 0x54u);
            if (vz > k_p01) {
                nz = nz + 1.0f;
            } else if (vz < k_m01) {
                nz = nz + 1.0f;
                z0f = z0f + (-5.0f);
            }

            uint32_t hist2[30];
            memset(hist2, 0, sizeof(hist2));
            if (nx > 0.0f && nz > 0.0f) {
                int32_t ix = 0;
                float fx_idx = 0.0f;
                do {
                    float px = x0f + (fx_idx * 5.0f);
                    int32_t iz = 1;
                    float fz_idx = 0.0f;
                    do {
                        float pz = z0f + (fz_idx * 5.0f);
                        m_stf32(m, x29 - 0xb8u, px);
                        m_st32(m,  x29 - 0xb4u, py_u);
                        m_stf32(m, x29 - 0xb0u, pz);
                        int inside = (m_ldf32(m, x25 + 0x40u) <= px && px <= m_ldf32(m, x25 + 0x48u) &&
                                      m_ldf32(m, x25 + 0x44u) <= pz && pz <= m_ldf32(m, x25 + 0x4cu));
                        if (!inside) {
                            m_st64(m, sp + 0xe0u, 0xffffffffffffffffull);
                            m_st64(m, sp + 0xe8u, 0xffffffffffffffffull);
                            c->x[0] = (uint64_t)(sp + 0xe0u);
                            c->x[1] = (uint64_t)(x29 - 0xb8u);
                            t51_call(c, 0x025e8c10ull, 0x025e8514ull);
                            for (uint32_t k = 0u; k < 4u; k++) {
                                uint32_t m_id = m_ld32(m, sp + 0xe0u + (k << 2));
                                hist2[(m_id < 0x1eu) ? m_id : 0u] += 1u;
                            }
                        }
                        fz_idx = (float)iz;
                        iz++;
                    } while (nz > fz_idx);
                    ix++;
                    fx_idx = (float)ix;
                } while (nx > fx_idx);
            }

            uint32_t s_arr = 0x04a54f90u;
            uint32_t dst_m = x19 + 0x298u;
            for (uint32_t k = 2u; k < 30u; k++, dst_m += 0x28u) {
                if (m_ldf32(m, dst_m - 4u) > 0.0f || (int32_t)hist2[k] >= 1) {
                    m_st8(m, dst_m - 8u, 1u);
                    uint64_t vfn18 = m_ld64(m, m_ldp32(m, s_arr) + 0x18u);
#ifndef GAME_HOT_HLE_STANDALONE
                    if (vfn18 != 0x010019c0ull) {
                        c->x[0] = (uint64_t)s_arr;
                        t51_call(c, vfn18, 0x025e8600ull);
                    }
#else
                    c->x[0] = (uint64_t)s_arr;
                    t51_call(c, vfn18, 0x025e8600ull);
#endif
                    c->x[0] = x21;
                    c->x[1] = m_ld64(m, s_arr + 8u);
                    c->x[2] = 0ull;
                    c->x[8] = (uint64_t)(sp + 0xe0u); // AArch64 sret!
                    t51_call(c, 0x02656c10ull, 0x025e8614ull);
                    m_st64(m, dst_m + 0u, m_ld64(m, sp + 0xe0u));
                    m_st32(m, dst_m + 8u, m_ld32(m, sp + 0xe8u));
                }
            }
        }
        m_st32(m, x19 + 0x188u, st_a4);
    }

    // 8. Action state slot 2 ([x19 + 0x18c])
    uint32_t st_18c = (st_a4 == 7u || st_a4 == 2u || st_a4 == 3u) ? 0u : 1u;
    if (m_ld32(m, x19 + 0x18cu) != st_18c) {
        uint64_t o228 = m_ld64(m, x19 + 0x228u);
        c->x[0] = o228;
        t51_call(c, m_ld64(m, m_ldp32(m, (uint32_t)o228) + 0x20u), 0x025e8690ull);
        uint64_t act_str;
        if (st_18c <= 1u) {
            t51_call(c, 0x025eb830ull, 0x025e86acull);
            act_str = m_ld64(m, (uint32_t)c->x[0] + (st_18c << 3));
        } else {
            act_str = 0x039b9d8full;
        }
        c->x[0] = x21;
        c->x[1] = act_str;
        c->x[2] = (uint64_t)(m_ld32(m, x19 + 0x210u) + 2u);
        t51_call(c, 0x02656c50ull, 0x025e86c0ull);
        m_st32(m, x19 + 0x18cu, st_18c);
    }

    // 9. Optional one-shot sound trigger string at [x25 + 0x30]
    uint32_t w24_mask = (1u << (st_a8 & 31u)) & 0x1eu;
    uint32_t w20_mask = (1u << (st_a8 & 31u)) & 0x1e0u;
    {
        uint32_t s30 = sp + 0x30u;
        uint32_t buf = s30 + 0x14u;
        m_st64(m, s30 + 0u, m_ld64(m, 0x042d0670u) + 0x10ull);
        m_st64(m, s30 + 8u, (uint64_t)buf);
        m_st32(m, s30 + 0x10u, 0x40u);
        m_st8(m, buf + 0x3fu, 0u);
        m_st64(m, s30 + 0u, m_ld64(m, 0x042d17a0u) + 0x10ull);

        uint32_t src_s = x25 + 0x30u;
        uint64_t vfn_a = m_ld64(m, m_ldp32(m, src_s) + 0x18u);
#ifndef GAME_HOT_HLE_STANDALONE
        if (vfn_a != 0x010019c0ull) {
            c->x[0] = (uint64_t)src_s;
            t51_call(c, vfn_a, 0x025e8720ull);
        }
#else
        c->x[0] = (uint64_t)src_s;
        t51_call(c, vfn_a, 0x025e8720ull);
#endif
        uint32_t src_b = m_ldp32(m, src_s + 8u);
        uint8_t  nul   = m_ld8(m, m_ldp32(m, 0x042d0660u));
        if (buf != src_b) {
            uint64_t vfn_b = m_ld64(m, m_ldp32(m, src_s) + 0x18u);
#ifndef GAME_HOT_HLE_STANDALONE
            if (vfn_b != 0x010019c0ull) {
                c->x[0] = (uint64_t)src_s;
                t51_call(c, vfn_b, 0x025e873cull);
            }
#else
            c->x[0] = (uint64_t)src_s;
            t51_call(c, vfn_b, 0x025e873cull);
#endif
            const uint8_t *scan = m + m_ldp32(m, src_s + 8u);
            uint32_t len = 0u;
            for (;;) {
                if (scan[len] == nul) break;
                if (scan[len + 1u] == nul) { len += 1u; break; }
                if (scan[len + 2u] == nul) { len += 2u; break; }
                uint32_t chk = len + 2u;
                len += 3u;
                if ((chk >> 19) != 0u) { len = 0u; break; }
            }
            uint32_t n = (len < 0x40u) ? len : 0x3fu;
            if (n > 0u) memcpy(m + buf, m + src_b, (size_t)n);
            m_st8(m, buf + n, nul);
        }
        m_st64(m, s30 + 0u, m_ld64(m, 0x042d1298u) + 0x10ull);
        if (m_ld8(m, m_ldp32(m, s30 + 8u)) != nul) {
            m_st8(m, m_ldp32(m, s30 + 8u) + m_ld32(m, s30 + 0x10u) - 1u, 0u);
            c->x[0] = x21;
            c->x[1] = m_ld64(m, s30 + 8u);
            c->x[2] = 0ull;
            c->x[8] = (uint64_t)(sp + 0xe0u); // AArch64 sret!
            t51_call(c, 0x02656b10ull, 0x025e88f0ull);
            c->x[0] = (uint64_t)(sp + 0xe0u);
            t51_call(c, 0x0264b590ull, 0x025e88f8ull);
        }
    }

    // 10. Optional sound-component sub-ticks (bits 2, 3, 5 of [x19 + 0x180])
    if ((m_ld8(m, x19 + 0x180u) & 4u) != 0u) {
        if (w24_mask != 0u) {
            m_st32(m, sp + 0xe0u, m_ld32(m, x19 + 0x728u));
            m_st32(m, sp + 0x30u, 0u);
            c->x[0] = (uint64_t)(sp + 0x30u);
            c->x[1] = (uint64_t)(sp + 0xe0u);
            t51_call(c, 0x02070a90ull, 0x025e8920ull);
            c->x[0] = (uint64_t)(x19 + 0x730u);
            c->x[1] = (uint64_t)m_ld32(m, sp + 0x30u);
            c->x[2] = (uint64_t)(x19 + 0x728u);
            t51_call(c, 0x0200e620ull, 0x025e8930ull);
        } else if (w20_mask != 0u &&
                   (m_ld64(m, x19 + 0x740u) != 0ull || m_ld64(m, x19 + 0x738u) != 0ull)) {
            m_st32(m, sp + 0x30u, 0u);
            m_st32(m, sp + 0xe0u, m_ld32(m, x19 + 0x728u));
            c->x[0] = (uint64_t)(sp + 0x30u);
            c->x[1] = (uint64_t)(sp + 0xe0u);
            t51_call(c, 0x02070a90ull, 0x025e8964ull);
            c->x[0] = (uint64_t)(x19 + 0x730u);
            c->x[1] = (uint64_t)m_ld32(m, sp + 0x30u);
            c->x[2] = (uint64_t)(x19 + 0x728u);
            t51_call(c, 0x0200e680ull, 0x025e8974ull);
        }
        m_st32(m, sp + 0x30u, 2u);
        m_st64(m, sp + 0x38u, 0ull);
        c->x[0] = (uint64_t)(sp + 0x30u);
        c->x[1] = (uint64_t)(x25 + 0x70u);
        t51_call(c, 0x02070ad0ull, 0x025e898cull);
        uint64_t q10 = m_ld64(m, (uint32_t)x21 + 0x10u);
        if (q10 != 0ull) m_st64(m, sp + 0x38u, m_ld64(m, (uint32_t)q10 + 0x40u));
        c->x[0] = (uint64_t)(x19 + 0x730u);
        c->x[1] = (uint64_t)(sp + 0x30u);
        t51_call(c, 0x0200e6f0ull, 0x025e89a8ull);
    }

    if ((m_ld8(m, x19 + 0x180u) & 8u) != 0u) {
        if (w24_mask != 0u) {
            c->x[0] = (uint64_t)(x19 + 0x780u);
            t51_call(c, 0x02033ab0ull, 0x025e89bcull);
        } else if (w20_mask != 0u &&
                   (m_ld64(m, x19 + 0x790u) != 0ull || m_ld64(m, x19 + 0x788u) != 0ull)) {
            c->x[0] = (uint64_t)(x19 + 0x780u);
            t51_call(c, 0x02033af0ull, 0x025e89e8ull);
        }
        m_st64(m, sp + 0x30u, 0ull);
        uint64_t q10 = m_ld64(m, (uint32_t)x21 + 0x10u);
        if (q10 != 0ull) m_st64(m, sp + 0x30u, m_ld64(m, (uint32_t)q10 + 0x40u));
        c->x[0] = (uint64_t)(x19 + 0x780u);
        c->x[1] = (uint64_t)(sp + 0x30u);
        t51_call(c, 0x02033b40ull, 0x025e8a08ull);
    }

    if ((m_ld8(m, x19 + 0x180u) & 0x20u) != 0u) {
        if (w24_mask != 0u) {
            c->x[0] = (uint64_t)(x19 + 0x7c8u);
            t51_call(c, 0x0203d4a0ull, 0x025e8a1cull);
        } else if (w20_mask != 0u &&
                   (m_ld64(m, x19 + 0x7d8u) != 0ull || m_ld64(m, x19 + 0x7d0u) != 0ull)) {
            c->x[0] = (uint64_t)(x19 + 0x7c8u);
            t51_call(c, 0x0203d4d0ull, 0x025e8a48ull);
        }
        m_st64(m, sp + 0x30u, 0ull);
        uint64_t q10 = m_ld64(m, (uint32_t)x21 + 0x10u);
        if (q10 != 0ull) m_st64(m, sp + 0x30u, m_ld64(m, (uint32_t)q10 + 0x40u));
        c->x[0] = (uint64_t)(x19 + 0x7c8u);
        c->x[1] = (uint64_t)(sp + 0x30u);
        t51_call(c, 0x0203d500ull, 0x025e8a68ull);
    }

    // 11. Optional listener/spatial-audio emitter callbacks ([x19+0x190], [x19+0x198], [x19+0x1a0])
    if (m_ld64(m, x19 + 0x190u) != 0ull) {
        t51_025e77c0_init_info_struct(m, sp);
        c->x[0] = (uint64_t)(sp + 0x30u);
        t51_call(c, 0x02070a70ull, 0x025e8874ull);
        m_st32(m, sp + 0xf0u, 0u);
        m_st8(m,  sp + 0xf4u, m_ld8(m, x25 + 0x7cu));
        uint64_t a_p10 = m_ld64(m, m_ldp32(m, arg1 + 8u) + 0x10u);
        int32_t  cnt_a8 = (int32_t)m_ld32(m, sp + 0xa8u);
        uint64_t sub_p  = (cnt_a8 < 1) ? 0x0414eac8ull : (uint64_t)(sp + 0xa8u);
        m_st64(m, sp + 0xe0u, a_p10);
        m_st64(m, sp + 0xe8u, sub_p);
        uint32_t comb = sp20_lo | sp20_hi;
        if (comb == 1u) {
            m_st32(m, sp + 0xf0u, (sp20_hi == 0u) ? 2u : 1u);
        }
        c->x[0] = m_ld64(m, x19 + 0x190u);
        c->x[1] = (uint64_t)(sp + 0xe0u);
        t51_call(c, 0x02027b40ull, 0x025e88d0ull);
    } else if (m_ld64(m, x19 + 0x198u) != 0ull) {
        t51_025e77c0_init_info_struct(m, sp);
        c->x[0] = (uint64_t)(sp + 0x30u);
        t51_call(c, 0x02070a70ull, 0x025e8ad0ull);
        m_st16(m, sp + 0xe9u, 0u);
        uint64_t a_p10 = m_ld64(m, m_ldp32(m, arg1 + 8u) + 0x10u);
        float    f4c   = m_ldf32(m, sp + 0x4cu);
        uint8_t  b30   = m_ld8(m, sp + 0x30u);
        uint32_t w40   = m_ld32(m, sp + 0x40u);
        m_st64(m, sp + 0xe0u, a_p10);
        m_st8(m,  sp + 0xe8u, (uint8_t)w40);
        uint8_t out_e9;
        if (b30 != 0u) {
            out_e9 = 0xffu;
        } else {
            uint32_t w8 = w40 & 0xffu;
            float    prod = f4c * (float)w8;
            // Exact ARM64 `fcvtzs w9, s0, #2`
            int32_t w9;
            if (prod != prod)             w9 = 0;
            else if (prod >= 536870912.0f)  w9 = INT32_MAX;
            else if (prod <= -536870912.0f) w9 = INT32_MIN;
            else                          w9 = (int32_t)(prod * 4.0f);
            int32_t w10 = w9 + 1;
            int32_t w9_adj = (w10 < 0) ? (w9 + 2) : (w9 + 1);
            if (w10 < -1) {
                out_e9 = 0u;
            } else {
                uint32_t half = (uint32_t)(w9_adj >> 1);
                out_e9 = (half < (w8 << 1)) ? (uint8_t)half : 0u;
            }
        }
        m_st8(m, sp + 0xe9u, out_e9);
        m_st8(m, sp + 0xeau, (uint8_t)sp20_hi);
        c->x[0] = m_ld64(m, x19 + 0x198u);
        c->x[1] = (uint64_t)(sp + 0xe0u);
        t51_call(c, 0x020270d0ull, 0x025e8be0ull);
    } else if (m_ld64(m, x19 + 0x1a0u) != 0ull) {
        t51_025e77c0_init_info_struct(m, sp);
        c->x[0] = (uint64_t)(sp + 0x30u);
        t51_call(c, 0x02070a70ull, 0x025e8b64ull);
        uint64_t a_p10 = m_ld64(m, m_ldp32(m, arg1 + 8u) + 0x10u);
        m_st64(m, sp + 0xe0u, a_p10);
        m_st8(m,  sp + 0xe8u, (uint8_t)sp20_hi);
        c->x[0] = m_ld64(m, x19 + 0x1a0u);
        c->x[1] = (uint64_t)(sp + 0xe0u);
        t51_call(c, 0x02026db0ull, 0x025e8b88ull);
    }

    c->sp = saved_sp;
}

// ============================================================================
// Group 8 — Wave Q8 Eng 6: Native C HLE 0x011b0270 + 0x011b2fc0 + 0x011b32c0
//   Replaces ~1,200 COLD g_ld32_u/g_st32_u calls copying 0xa88 bytes with a
//   single memmove + bit-exact native C sead::Matrix34f::setInverse (0x01058f00).
// ============================================================================

// Bit-exact native C implementation of sead::Matrix34f::setInverse (0x01058f00, 84 insns).
// Matches exact ARM64 instruction sequence (ZERO FMA, FP_CONTRACT OFF) -> 0 ULP!
static inline void t51_mat34_invert_01058f00(const uint8_t *m, uint32_t src_va, float out[12]) {
    float s5  = m_ldf32(m, src_va + 0x00u);
    float s3  = m_ldf32(m, src_va + 0x04u);
    float s18 = m_ldf32(m, src_va + 0x08u);
    float s1  = m_ldf32(m, src_va + 0x10u);
    float s4  = m_ldf32(m, src_va + 0x14u);
    float s16 = m_ldf32(m, src_va + 0x18u);
    float s6  = m_ldf32(m, src_va + 0x20u);
    float s7  = m_ldf32(m, src_va + 0x24u);
    float s17 = m_ldf32(m, src_va + 0x28u);

    float s0   = (s4 * s17) - (s7 * s16);
    float s19  = s16 * s6;
    float s20  = s17 * s1;
    float s18b = s19 - s20;
    float s21  = (s5 * s0) + (s3 * s18b);
    float s2   = (s7 * s1) - (s4 * s6);
    s21 = (s18 * s2) + s21;
    if (s21 == 0.0f) return;

    float inv_det = 1.0f / s21;
    float s23_a   = (s17 * s3) - (s7 * s18);
    float s25_a   = s16 * s3;
    float s19_b   = s20 - s19;
    float s20_a   = s4 * s18;
    float s17_b   = (s5 * s17) - (s6 * s18);
    float s16_b   = (s5 * s16) - (s1 * s18);
    float s6_b    = (s5 * s7)  - (s3 * s6);
    float s1_b    = (s5 * s4)  - (s3 * s1);
    float s18_c   = s25_a - s20_a;

    float tx = m_ldf32(m, src_va + 0x0cu);
    float ty = m_ldf32(m, src_va + 0x1cu);
    float tz = m_ldf32(m, src_va + 0x2cu);

    float r00 = s0 * inv_det;
    float r01_pos = s23_a * inv_det;
    float r01 = t51_negf_exact(r01_pos);
    float r10_pos = s19_b * inv_det;
    float r10 = t51_negf_exact(r10_pos);
    float r12_pos = s16_b * inv_det;
    float r12 = t51_negf_exact(r12_pos);
    float r20 = s2 * inv_det;
    float r21_pos = s6_b * inv_det;
    float r21 = t51_negf_exact(r21_pos);
    float r11 = s17_b * inv_det;
    float r02 = s18_c * inv_det;
    float r22 = s1_b * inv_det;

    float r03 = ((ty * r01_pos) - (r00 * tx)) - (r02 * tz);
    float r13 = ((r10_pos * tx) - (r11 * ty)) + (tz * r12_pos);
    float r23 = ((ty * r21_pos) - (r20 * tx)) - (r22 * tz);

    out[0]  = r00; out[1]  = r01; out[2]  = r02; out[3]  = r03;
    out[4]  = r10; out[5]  = r11; out[6]  = r12; out[7]  = r13;
    out[8]  = r20; out[9]  = r21; out[10] = r22; out[11] = r23;
}

// 8.1: 0x011b32c0 (71 insns, COLD main_p0_021.c:27201) — exact 0xa88-byte struct copy
ACNH_HOT void hle_game_011b32c0(Cpu *c) {
    uint8_t *m = c->mem;
    memmove(m + (uint32_t)c->x[0], m + (uint32_t)c->x[1], 0xa88u);
}

// 8.2: 0x011b2fc0 (189 insns) — CameraHistoryEntry::recordSnapshot (bit-exact mat34 inv + direct copy)
ACNH_HOT void hle_game_011b2fc0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    int32_t  idx = (int32_t)m_ld32(m, (uint32_t)x19 + 0x13c08u);
    if (idx == -1) return;

    uint64_t mgr  = m_ld64(m, m_ldp32(m, 0x042d2910u));
    uint64_t base = mgr + 0x4f098ull;
    uint64_t x20  = m_ld64(m, (uint32_t)(((uint32_t)idx < 4u)
                                             ? (base + (uint64_t)((int64_t)idx << 3))
                                             : base));
    if (x20 == 0ull) return;

#ifdef GAME_HOT_HLE_STANDALONE
    // Preserve exact uninitialized guest-stack bytes for byte-for-byte Unicorn diff tests!
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0xb30ull);
    uint32_t dst_buf  = sp_va + 0x30u;
    float inv_buf[12];
    for (int k = 0; k < 12; k++) inv_buf[k] = m_ldf32(m, sp_va + (uint32_t)(k << 2));
#else
    // Advance ring buffer first; if capacity <= 0, nothing is written (matches 0x011b3234..0x011b3258).
    int32_t w9 = (int32_t)m_ld32(m, (uint32_t)x19 + 0x10u);
    int32_t w8 = (int32_t)m_ld32(m, (uint32_t)x19 + 8u);
    if (w9 >= w8) {
        int32_t w10 = w9 - 1;
        if (w10 >= 0) {
            w9 = w10;
            m_st32(m, (uint32_t)x19 + 0x10u, (uint32_t)w10);
        }
        if (w9 >= w8) return;
    }
    int32_t w10 = (int32_t)m_ld32(m, (uint32_t)x19 + 0x0cu);
    if (w10 < 1) w10 = w8;
    int32_t w11 = w10 - 1;
    w9 += 1;
    m_st32(m, (uint32_t)x19 + 0x0cu, (uint32_t)w11);
    m_st32(m, (uint32_t)x19 + 0x10u, (uint32_t)w9);
    uint64_t ring_ptr = m_ld64(m, (uint32_t)x19);
    int32_t  slot_idx = w11 - ((w10 > w8) ? w8 : 0);
    uint32_t dst_buf  = (uint32_t)((int64_t)ring_ptr + (int64_t)slot_idx * 0xa88ll);
    float inv_buf[12];
    memset(inv_buf, 0, sizeof(inv_buf));
#endif

    const float z = 0.0f;
    uint32_t x21 = (uint32_t)x20 + 0x154u;

    m_st32(m, dst_buf + 0x544u, 0u);
    int32_t cnt1 = (int32_t)m_ld32(m, (uint32_t)x20 + 0x14cu);
    m_st32(m, dst_buf, (uint32_t)cnt1);
    if (cnt1 > 0) {
        uint32_t x23 = dst_buf + 4u;
        uint32_t x25 = x21;
        uint32_t x24 = x23;
        for (int64_t i = 0; i < (int64_t)cnt1; i++, x25 += 0xa8u, x24 += 0x54u) {
            uint32_t x26 = ((uint64_t)i < 16ull) ? x25 : x21;
            uint32_t x27 = ((uint64_t)i < 16ull) ? x24 : x23;
            m_st32(m, x27 + 0x00u, m_ld32(m, x26 + 0x00u));
            m_st32(m, x27 + 0x04u, m_ld32(m, x26 + 0x04u));
            m_st32(m, x27 + 0x08u, m_ld32(m, x26 + 0x08u));

            t51_mat34_invert_01058f00(m, x26 + 0x18u, inv_buf);
            float s0 = ((inv_buf[0] * z) - inv_buf[1]) + (inv_buf[2] * z);
            float s3 = ((inv_buf[4] * z) - inv_buf[5]) + (inv_buf[6] * z);
            float s1 = ((inv_buf[8] * z) - inv_buf[9]) + (inv_buf[10] * z);
            m_stf32(m, x27 + 0x0cu, m_ldf32(m, x26 + 0x00u) - s0);
            m_stf32(m, x27 + 0x10u, m_ldf32(m, x26 + 0x04u) - s3);
            m_stf32(m, x27 + 0x14u, m_ldf32(m, x26 + 0x08u) - s1);
            m_st32(m, x27 + 0x18u, m_ld32(m, x26 + 0x78u));
            m_st32(m, x27 + 0x1cu, m_ld32(m, x26 + 0x7cu));
            m_st32(m, x27 + 0x20u, m_ld32(m, x26 + 0x80u));
            memcpy(m + x27 + 0x24u, m + x26 + 0x18u, 0x30u);
        }
    }

    int32_t cnt2 = (int32_t)m_ld32(m, (uint32_t)x20 + 0x150u);
    m_st32(m, dst_buf + 0x544u, (uint32_t)cnt2);
    if (cnt2 > 0) {
        uint32_t x23 = dst_buf + 0x548u;
        uint32_t x20p = x21;
        uint32_t x24 = x23;
        for (int64_t i = 0; i < (int64_t)cnt2; i++, x20p += 0xa8u, x24 += 0x54u) {
            uint32_t x25 = ((uint64_t)i < 16ull) ? x20p : x21;
            uint32_t x26 = ((uint64_t)i < 16ull) ? x24  : x23;
            m_st32(m, x26 + 0x00u, m_ld32(m, x25 + 0x0cu));
            m_st32(m, x26 + 0x04u, m_ld32(m, x25 + 0x10u));
            m_st32(m, x26 + 0x08u, m_ld32(m, x25 + 0x14u));

            t51_mat34_invert_01058f00(m, x25 + 0x48u, inv_buf);
            float s0 = ((inv_buf[0] * z) - inv_buf[1]) + (inv_buf[2] * z);
            float s3 = ((inv_buf[4] * z) - inv_buf[5]) + (inv_buf[6] * z);
            float s1 = ((inv_buf[8] * z) - inv_buf[9]) + (inv_buf[10] * z);
            m_stf32(m, x26 + 0x0cu, m_ldf32(m, x25 + 0x0cu) - s0);
            m_stf32(m, x26 + 0x10u, m_ldf32(m, x25 + 0x10u) - s3);
            m_stf32(m, x26 + 0x14u, m_ldf32(m, x25 + 0x14u) - s1);
            m_st32(m, x26 + 0x18u, m_ld32(m, x25 + 0x84u));
            m_st32(m, x26 + 0x1cu, m_ld32(m, x25 + 0x88u));
            m_st32(m, x26 + 0x20u, m_ld32(m, x25 + 0x8cu));
            memcpy(m + x26 + 0x24u, m + x25 + 0x48u, 0x30u);
        }
    }

#ifdef GAME_HOT_HLE_STANDALONE
    int32_t w9 = (int32_t)m_ld32(m, (uint32_t)x19 + 0x10u);
    int32_t w8 = (int32_t)m_ld32(m, (uint32_t)x19 + 8u);
    if (w9 >= w8) {
        int32_t w10 = w9 - 1;
        if (w10 >= 0) {
            w9 = w10;
            m_st32(m, (uint32_t)x19 + 0x10u, (uint32_t)w10);
        }
        if (w9 >= w8) return;
    }
    int32_t w10 = (int32_t)m_ld32(m, (uint32_t)x19 + 0x0cu);
    if (w10 < 1) w10 = w8;
    int32_t w11 = w10 - 1;
    w9 += 1;
    m_st32(m, (uint32_t)x19 + 0x0cu, (uint32_t)w11);
    m_st32(m, (uint32_t)x19 + 0x10u, (uint32_t)w9);
    uint64_t ring_ptr = m_ld64(m, (uint32_t)x19);
    int32_t  slot_idx = w11 - ((w10 > w8) ? w8 : 0);
    uint32_t ring_dst = (uint32_t)((int64_t)ring_ptr + (int64_t)slot_idx * 0xa88ll);
    memmove(m + ring_dst, m + dst_buf, 0xa88u);
#endif
}

// 8.3: 0x011b0270 (25 insns) — AppInputMgr::calc (direct-calls hle_game_02c75760 & hle_game_011b2fc0)
ACNH_HOT void hle_game_011b0270(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];

    c->x[0] = m_ld64(m, (uint32_t)x19 + 8u);
    t51_call_hle(c, hle_game_02c75760, 0x02c75760ull, 0x011b0288ull);

    c->x[0] = x19;
    t51_call(c, 0x011b02e0ull, 0x011b0290ull);
    c->x[0] = x19;
    t51_call(c, 0x011b0620ull, 0x011b0298ull);
    c->x[0] = x19;
    t51_call(c, 0x011b0890ull, 0x011b02a0ull);
    c->x[0] = x19;
    t51_call(c, 0x011b0c70ull, 0x011b02a8ull);

    int32_t cnt = (int32_t)m_ld32(m, (uint32_t)x19 + 0x18u);
    if (cnt != 0) {
        uint64_t arr = m_ld64(m, (uint32_t)x19 + 0x20u);
        uint64_t n   = (uint64_t)(int64_t)cnt;
        for (uint64_t i = 0ull; i < n; i++) {
            c->x[0] = m_ld64(m, (uint32_t)(arr + (i << 3)));
#ifndef GAME_HOT_HLE_STANDALONE
            t51_call_hle(c, hle_game_011b2fc0, 0x011b2fc0ull, 0x011b02c0ull);
#else
            t51_call(c, 0x011b2fc0ull, 0x011b02c0ull);
#endif
        }
    }
}

// ============================================================================
// Group 9 — Wave Q9 Eng 6 (Cuts Q9-5A & Q9-5C):
//   9.1: 0x02055e60 (4i + 15i leaf): SoundMgr::preCalc -> 0x0204f270
//   9.2: 0x02154530 (48i):           ui::ScreenBase::calcSelf (178 vtables; 95.5% fast path!)
//   9.3: 0x02c951a0 (416i):          SceneMgr::calc (steady-state fast path + exact transitions)
// ============================================================================

// 9.1: 0x02055e60 -> 0x0204f270 (19 insns total, pure leaf): SoundMgr::preCalc
ACNH_HOT void hle_game_02055e60(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t base = (uint32_t)(c->x[0] + 0x155fe0ull);
    uint32_t w8   = m_ld32(m, base + 8u) + 1u;
    m_st32(m, base + 8u, w8);
    if (w8 >= 6u) {
        m_st64(m, base + 8u, 0xbf80000000000006ull);
        uint32_t src = m_ldp32(m, 0x043001b8u);
        uint64_t x9  = m_ld64(m, src);
        uint32_t w8b = m_ld32(m, src + 8u);
        m_st32(m, base + 0x18u, w8b);
        m_st64(m, base + 0x10u, x9);
    }
}

#ifndef GAME_HOT_HLE_STANDALONE
// All 65 NSO-verified 1-instruction `ret` (0xd65f03c0) vt[+0x198] targets across 178 UI
// screen vtables referencing 0x02154530 (sorted ascending; covers 92/178 screens!).
static const uint32_t k_t51_screen_198_ret_pcs[] = {
    0x02136ef0u, 0x02137ea0u, 0x02139c10u, 0x02154e90u, 0x02159a60u,
    0x021789a0u, 0x021798b0u, 0x02192e40u, 0x021ac580u, 0x021b57c0u,
    0x021c1050u, 0x021c48d0u, 0x021d1050u, 0x021d6ce0u, 0x021dff40u,
    0x021e8940u, 0x021eb4c0u, 0x021ec610u, 0x021edf00u, 0x022048b0u,
    0x0220bb30u, 0x02211c90u, 0x0221b400u, 0x022473d0u, 0x02265b40u,
    0x022834d0u, 0x0228fd50u, 0x022910f0u, 0x02292290u, 0x022cd880u,
    0x022d6230u, 0x022d8c50u, 0x022dae00u, 0x022e0930u, 0x022eb590u,
    0x022fbe00u, 0x022fe030u, 0x02301b30u, 0x0232c8a0u, 0x02360530u,
    0x0240e930u, 0x0240f840u, 0x02420ab0u, 0x02423a60u, 0x0242c000u,
    0x0242db60u, 0x0242f630u, 0x02430d20u, 0x0243b140u, 0x02446d40u,
    0x02453eb0u, 0x024593c0u, 0x0245cbc0u, 0x0245fb90u, 0x02464060u,
    0x02468d10u, 0x0246bb00u, 0x0246f7a0u, 0x0253ff40u, 0x0256e0a0u,
    0x02572a10u, 0x025954b0u, 0x025a0f90u, 0x025ad030u, 0x025b6880u,
};

static inline int t51_is_screen_198_ret(uint64_t fn) {
    if (fn == 0x02154e90ull) return 1;
    uint32_t pc = (uint32_t)fn;
    if (pc < 0x02136ef0u || pc > 0x025b6880u) return 0;
    uint32_t lo = 0u;
    uint32_t hi = (uint32_t)(sizeof(k_t51_screen_198_ret_pcs) / sizeof(k_t51_screen_198_ret_pcs[0]));
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint32_t v   = k_t51_screen_198_ret_pcs[mid];
        if (v == pc) return 1;
        if (v < pc) lo = mid + 1u;
        else        hi = mid;
    }
    return 0;
}
#endif

#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q10-5: Bit-exact inline StateMachine::execute (0x02f06900) idle/noop fast-path.
// Returns 1 if handled inline with ZERO calls (only clears +0x21 and increments step counter +0x0c),
// 0 if real state enter/exec callback must run via hle_game_02f06900.
static inline int t51_sm_step_idle_inline(uint8_t *m, uint32_t sm) {
    uint32_t cur = m_ld32(m, sm + 0x08u);
    if (cur == 0xffffffffu) {
        if (m_ld8(m, sm + 0x20u) == 0u) {
            m_st8(m, sm + 0x21u, 0u);
            m_st32(m, sm + 0x0cu, m_ld32(m, sm + 0x0cu) + 1u);
            return 1;
        }
        return 0;
    }
    uint32_t cap = m_ld32(m, sm + 0x28u);
    uint64_t arr = m_ld64(m, sm + 0x30u);
    uint64_t obj = (cap > cur) ? (arr + ((uint64_t)(int64_t)(int32_t)cur << 6)) : arr;
    if (obj != 0ull && (obj >> 32) == 0ull) {
        uint64_t vtbl = m_ld64(m, (uint32_t)obj);
        if (vtbl != 0ull && (vtbl >> 32) == 0ull) {
            uint64_t fn_exec = m_ld64(m, (uint32_t)vtbl + 0x08u);
            if (fn_exec == 0x010019c0ull || fn_exec == 0x02c78c20ull) {
                m_st8(m, sm + 0x21u, 0u);
                m_st32(m, sm + 0x0cu, m_ld32(m, sm + 0x0cu) + 1u);
                return 1;
            }
        }
    }
    return 0;
}

static inline void t51_sm_step_fast(Cpu *c, uint32_t sm, uint64_t ret_lr) {
    if (__builtin_expect(t51_sm_step_idle_inline(c->mem, sm), 1)) {
        return;
    }
    c->x[0] = (uint64_t)sm;
    t51_call_hle(c, hle_game_02f06900, 0x02f06900ull, ret_lr);
}
#endif

// 10.1: 0x02593240 (16 insns): UIModelSlot::calc (0.6-0.8% self; called 270x by 0x0257e030 & 7x by 0x02333a10!)
ACNH_HOT void hle_game_02593240(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t sm  = x19 + 0xf0u;
#ifndef GAME_HOT_HLE_STANDALONE
    t51_sm_step_fast(c, sm, 0x0259325cull);
#else
    c->x[0] = (uint64_t)sm;
    t51_call(c, 0x02f06900ull, 0x0259325cull);
#endif
    uint32_t pend = m_ld32(m, x19 + 0x138u);
    if (__builtin_expect(pend != 0xffffffffu, 0)) {
        c->x[0] = (uint64_t)sm;
        c->x[1] = (uint64_t)pend;
        t51_call(c, 0x02f067b0ull, 0x02593270ull);
        m_st32(m, x19 + 0x138u, 0xffffffffu);
    }
}

// 10.2: 0x0257e030 (29 insns): UIModelSlotMgr::calcAll (270-slot UIModelSlot loop called by 30+ ScreenBase vt+0x198!)
ACNH_HOT void hle_game_0257e030(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t base = (uint32_t)c->x[0];
    for (uint32_t i = 0u; i < 0x10eu; i++) {
        uint32_t x24 = base + i * 0x1a0u;
        uint32_t x20 = x24 + 8u;
#ifndef GAME_HOT_HLE_STANDALONE
        uint32_t sm = x20 + 0xf0u;
        t51_sm_step_fast(c, sm, 0x0259325cull);
        uint32_t pend = m_ld32(m, x20 + 0x138u);
        if (__builtin_expect(pend != 0xffffffffu, 0)) {
            c->x[0] = (uint64_t)sm;
            c->x[1] = (uint64_t)pend;
            t51_call(c, 0x02f067b0ull, 0x02593270ull);
            m_st32(m, x20 + 0x138u, 0xffffffffu);
        }
#else
        c->x[0] = (uint64_t)x20;
        t51_call(c, 0x02593240ull, 0x0257e064ull);
#endif
        if (__builtin_expect(m_ld32(m, x24 + 0x1a0u) == 1u, 0)) {
            c->x[0] = (uint64_t)x20;
            t51_call(c, 0x02593290ull, 0x0257e078ull);
            if ((c->x[0] & 1ull) != 0ull) {
                m_st32(m, x24 + 0x1a0u, 2u);
            }
        }
    }
}

// 9.2: 0x02154530 (48 insns): ui::ScreenBase::calcSelf (178 vtables; Wave Q10-5 hidden/idle fast-exit!)
ACNH_HOT void hle_game_02154530(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t x19      = c->x[0];
    uint32_t x19_32   = (uint32_t)x19;
#ifdef GAME_HOT_HLE_STANDALONE
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x50ull);
    c->sp             = (uint64_t)sp;
#endif

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q10-5: Bit-exact fast-exit for hidden / inactive UI screens (95.5% use fn1f8 == 0x0212f770,
    // 92/178 screens have 1-insn ret fn198, and idle SMs take the 0-call inline fast path!):
    // skips transient [x19+0x200]=1/0 stores and hle_game_02f06900 call overhead when zero callbacks fire!
    {
        uint32_t vt    = m_ldp32(m, x19_32);
        uint64_t fn198 = m_ld64(m, vt + 0x198u);
        uint64_t fn1f8 = m_ld64(m, vt + 0x1f8u);
        if (__builtin_expect(fn1f8 == 0x0212f770ull && t51_is_screen_198_ret(fn198), 1)) {
            if (m_ld32(m, x19_32 + 0x1c4u) == 0u ||
                t51_sm_step_idle_inline(m, x19_32 + 0x1a8u)) {
                if (m_ld8(m, x19_32 + 0x200u) != 0u) {
                    m_st8(m, x19_32 + 0x200u, 0u);
                }
                return;
            }
        }
    }
#endif

    m_st8(m, x19_32 + 0x200u, 1u);
    if (m_ld32(m, x19_32 + 0x1c4u) != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
        t51_sm_step_fast(c, x19_32 + 0x1a8u, 0x02154560ull);
#else
        c->x[0] = x19 + 0x1a8ull;
        t51_call(c, 0x02f06900ull, 0x02154560ull);
#endif
    }

    {
        uint64_t fn198 = m_ld64(m, m_ldp32(m, x19_32) + 0x198u);
#ifndef GAME_HOT_HLE_STANDALONE
        if (t51_is_screen_198_ret(fn198)) {
            // Verified 1-insn `ret`
        } else if (fn198 == 0x02156fb0ull) {
            m_st32(m, x19_32 + 0x224u, 0u);
        } else if (fn198 == 0x021f1060ull) {
            int32_t v = (int32_t)m_ld32(m, x19_32 + 0x270u);
            m_st32(m, x19_32 + 0x270u, (v > 0) ? (uint32_t)(v - 1) : 0u);
        } else if (fn198 == 0x02218fd0ull) {
            if (m_ld32(m, x19_32 + 0x218u) != 0u) {
                m_st8(m, x19_32 + 0x239u, (uint8_t)(m_ld8(m, x19_32 + 0x239u) | 2u));
            }
        } else if (fn198 == 0x02295c10ull || fn198 == 0x022a2530ull) {
            uint64_t sub = m_ld64(m, x19_32 + 0x218u);
            if (sub != 0ull) {
                c->x[0] = sub;
                t51_call(c, 0x0232d220ull, 0x02154570ull);
            }
        } else if (fn198 == 0x021caa70ull) {
            c->x[0] = x19 + 0x220ull;
            t51_call_hle(c, hle_game_0257e030, 0x0257e030ull, 0x02154570ull);
        } else {
            c->x[0] = x19;
            t51_call(c, fn198, 0x02154570ull);
        }
#else
        c->x[0] = x19;
        t51_call(c, fn198, 0x02154570ull);
#endif
    }

    uint32_t w20;
    {
        uint64_t fn1f8 = m_ld64(m, m_ldp32(m, x19_32) + 0x1f8u);
#ifndef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect(fn1f8 == 0x0212f770ull, 1)) {
            // Verified 2-insn leaf (`mov w0, #-1; ret`), used by 170/178 screens (95.5%)!
            w20 = 0xffffffffu;
        } else {
            c->x[0] = x19;
            t51_call(c, fn1f8, 0x02154580ull);
            w20 = (uint32_t)c->x[0];
        }
#else
        c->x[0] = x19;
        t51_call(c, fn1f8, 0x02154580ull);
        w20 = (uint32_t)c->x[0];
#endif
    }

    if (w20 != 0xffffffffu) {
        uint64_t x21;
#ifndef GAME_HOT_HLE_STANDALONE
        // Exact inlined 0x02557e90 (4 insns): *(*(*0x042d07c0) + 0x30)
        x21 = m_ld64(m, m_ldp32(m, m_ldp32(m, 0x042d07c0u)) + 0x30u);
#else
        t51_call(c, 0x02557e90ull, 0x02154590ull);
        x21 = c->x[0];
#endif
        if (x21 != 0ull) {
            uint32_t already_eq;
#ifndef GAME_HOT_HLE_STANDALONE
            // Exact inlined 0x02559a30 (13 insns): (w20 != -1 && [x21+0x50] != -1 && [x21+0x50] == w20)
            uint32_t cur_id = m_ld32(m, (uint32_t)x21 + 0x50u);
            already_eq = (cur_id != 0xffffffffu && cur_id == w20) ? 1u : 0u;
#else
            c->x[0] = x21;
            c->x[1] = (uint64_t)w20;
            t51_call(c, 0x02559a30ull, 0x021545a0ull);
            already_eq = (uint32_t)(c->x[0] & 1ull);
#endif
            if (already_eq == 0u) {
                uint64_t fn_e0 = m_ld64(m, m_ldp32(m, x19_32) + 0xe0u);
                uint32_t ok_e0;
#ifndef GAME_HOT_HLE_STANDALONE
                if (fn_e0 == 0x02154e20ull) {
                    ok_e0 = 0u;
                } else if (fn_e0 == 0x0212f610ull) {
                    ok_e0 = 1u;
                } else {
                    c->x[0] = x19;
                    t51_call(c, fn_e0, 0x021545b4ull);
                    ok_e0 = (uint32_t)(c->x[0] & 1ull);
                }
#else
                c->x[0] = x19;
                t51_call(c, fn_e0, 0x021545b4ull);
                ok_e0 = (uint32_t)(c->x[0] & 1ull);
#endif
                if (ok_e0 != 0u && m_ld8(m, x19_32 + 0x201u) == 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
                    uint64_t saved_sp = c->sp;
                    uint32_t sp       = (uint32_t)(saved_sp - 0x50ull);
                    c->sp             = (uint64_t)sp;
#endif
                    m_st32(m, sp + 0x08u, w20);
                    m_st64(m, sp + 0x10u, 0ull);
                    m_st8(m,  sp + 0x18u, 0u);
                    c->x[0] = x21;
                    c->x[1] = (uint64_t)(sp + 0x08u);
                    t51_call(c, 0x025597c0ull, 0x021545d8ull);
#ifndef GAME_HOT_HLE_STANDALONE
                    c->sp = saved_sp;
#endif
                }
            }
        }
    }

    m_st8(m, x19_32 + 0x200u, 0u);
#ifdef GAME_HOT_HLE_STANDALONE
    c->sp = saved_sp;
#endif
}

#ifndef GAME_HOT_HLE_STANDALONE
// Exact inlined 0x02c75140 (24 insns): returns 1 if scene calc is unpaused / active.
static inline uint32_t t51_02c75140_inline(Cpu *c, uint64_t x0) {
    const uint8_t *m = c->mem;
    uint32_t w8 = m_ld32(m, (uint32_t)x0 + 0x32cu);
    if (__builtin_expect(w8 == 0u, 1)) {
        return 1u;
    }
    if (w8 != 0x100u) {
        return 0u;
    }
    uint64_t g   = m_ld64(m, m_ldp32(m, 0x042d07d8u));
    uint32_t w20 = m_ld32(m, (uint32_t)g + 0x32cu);
    if (m_ld8(m, (uint32_t)x0 + 0x335u) != 0u) {
        if (w20 == 1u) return 1u;
        c->x[0] = g;
        t51_call(c, 0x02c721d0ull, 0x02c75184ull);
        if ((c->x[0] & 1ull) != 0ull) return 1u;
    }
    if (w20 == 2u && m_ld8(m, (uint32_t)x0 + 0x336u) != 0u) {
        return 1u;
    }
    return 0u;
}
#endif

static inline uint32_t t51_call_02c75140(Cpu *c, uint64_t obj, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    return t51_02c75140_inline(c, obj);
#else
    c->x[0] = obj;
    t51_call(c, 0x02c75140ull, ret_lr);
    return (uint32_t)(c->x[0] & 1ull);
#endif
}

// 9.3: 0x02c951a0 (416 insns): SceneMgr::calc (49% INCL, 100% bit-exact steady + transitions!)
ACNH_HOT void hle_game_02c951a0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x180ull);
    c->sp             = (uint64_t)sp;

    uint64_t x19    = c->x[0];
    uint32_t x19_32 = (uint32_t)x19;

    int32_t w8_cnt = (int32_t)m_ld32(m, x19_32 + 0x698u);
    int32_t w9_cnt = w8_cnt + 1;
    m_st32(m, x19_32 + 0x698u, (uint32_t)w9_cnt);
    if (__builtin_expect(w9_cnt < 2, 0)) {
        c->sp = saved_sp;
        return;
    }

    if (__builtin_expect(w8_cnt == 2, 0)) {
        uint64_t p0 = m_ld64(m, m_ldp32(m, 0x042e8158u));
        uint64_t p1 = m_ld64(m, (uint32_t)p0 + 0x18u);
        uint64_t p2 = m_ld64(m, (uint32_t)p1);
        m_st32(m, (uint32_t)p2 + 0x738u, 2u);
    } else if (__builtin_expect(w8_cnt == 1, 0)) {
        c->x[0] = m_ld64(m, m_ldp32(m, 0x042e79d8u));
        c->x[1] = 1ull;
        c->sp   = saved_sp;
        t51_tail_call(c, 0x02977760ull);
        return;
    }

    uint32_t x22_got = m_ldp32(m, 0x042f7980u);
    uint64_t x20     = m_ld64(m, m_ldp32(m, x22_got) + 0x108u);
    uint32_t st690   = m_ld32(m, x19_32 + 0x690u);

    // State 0: pending initial scene start
    if (__builtin_expect(st690 == 0u, 0)) {
        if (m_ld8(m, x19_32 + 0x6a8u) != 0u) {
            uint64_t d8_obj = m_ld64(m, m_ldp32(m, 0x042d08d8u));
            uint64_t fn40   = m_ld64(m, m_ldp32(m, (uint32_t)d8_obj) + 0x40u);
            c->x[0] = d8_obj;
            t51_call(c, fn40, 0x02c953a8ull);
            if ((c->x[0] & 1ull) != 0ull) {
                m_st32(m, x19_32 + 0x690u, 1u);
                c->x[0] = m_ld64(m, x19_32 + 0x330u);
                t51_call(c, 0x02c94160ull, 0x02c953bcull);
                c->x[0] = m_ld64(m, x19_32 + 0x330u);
                t51_call(c, 0x02c944c0ull, 0x02c953c4ull);
                m_st8(m, x19_32 + 0x6d0u, 1u);
                c->x[0] = m_ld64(m, x19_32 + 0x6e8u);
                t51_call(c, 0x02f036e0ull, 0x02c953d0ull);
            }
        }
    }

    // Main active scene calc (states 1 and 2)
    if (m_ld64(m, x19_32 + 0x330u) != 0ull) {
        uint32_t cur_st = m_ld32(m, x19_32 + 0x690u);
        if ((uint32_t)(cur_st - 1u) <= 1u) {
            uint64_t c48_obj = m_ld64(m, m_ldp32(m, 0x042d0c48u));
            if (t51_call_02c75140(c, c48_obj, 0x02c9526cull) != 0u) {
                c->x[0] = m_ld64(m, x19_32 + 0x330u);
                t51_call(c, 0x02c94520ull, 0x02c95278ull);
            }
            c->x[0] = m_ld64(m, x19_32 + 0x330u);
            t51_call(c, 0x02c94600ull, 0x02c95280ull);
        }
    }

    // Fader tick
    uint32_t x24_got = m_ldp32(m, 0x042d0c48u);
    {
        uint64_t c48_obj = m_ld64(m, x24_got);
        uint32_t active  = t51_call_02c75140(c, c48_obj, 0x02c95290ull);
        if (active != 0u || m_ld8(m, x19_32 + 0x345u) != 0u) {
            uint64_t fdr  = m_ld64(m, x19_32 + 0x6d8u);
            uint64_t fn38 = m_ld64(m, m_ldp32(m, (uint32_t)fdr) + 0x38u);
            c->x[0] = fdr;
            t51_call(c, fn38, 0x02c952acull);
        }
    }

    // Request scene transition (state 1 -> state 2)
    if (__builtin_expect(m_ld8(m, x19_32 + 0x344u) != 0u &&
                         m_ld32(m, x19_32 + 0x690u) == 1u, 0)) {
        uint64_t fdr  = m_ld64(m, x19_32 + 0x6d8u);
        uint64_t fn10 = m_ld64(m, m_ldp32(m, (uint32_t)fdr) + 0x10u);
        c->x[0] = fdr;
        t51_call(c, fn10, 0x02c952d0ull);
        if ((uint32_t)c->x[0] == 0u) {
            uint64_t vt670 = m_ld64(m, 0x042d0670u) + 0x10ull;
            m_st64(m, sp + 0x18u, vt670);
            m_st64(m, sp + 0x20u, (uint64_t)(sp + 0x2cu));
            m_st32(m, sp + 0x28u, 0x100u);
            c->x[0] = (uint64_t)(sp + 0x18u);
            t51_call(c, 0x02990780ull, 0x02c95300ull);

            uint8_t  nul_ch = m_ld8(m, m_ldp32(m, 0x042d0660u));
            uint32_t dst_p  = m_ldp32(m, sp + 0x20u);
            m_st8(m, dst_p, nul_ch);
            m_st64(m, sp + 0x18u, m_ld64(m, 0x042d07a0u) + 0x10ull);
            c->x[0] = (uint64_t)(sp + 0x18u);
            c->x[1] = x19 + 0x578ull;
            t51_call(c, 0x02f045e0ull, 0x02c95330ull);

            m_st64(m, sp + 0x08u, m_ld64(m, 0x042d0668u) + 0x10ull);
            m_st64(m, sp + 0x10u, 0x03968834ull); // "FaderFastIn"
            c->x[0] = (uint64_t)(sp + 0x18u);
            c->x[1] = (uint64_t)(sp + 0x08u);
            t51_call(c, 0x02f04b90ull, 0x02c95354ull);

            uint32_t find_res = (uint32_t)c->x[0];
            uint64_t fdr2     = m_ld64(m, x19_32 + 0x6d8u);
            uint32_t fdr2_vt  = m_ldp32(m, (uint32_t)fdr2);
            if (find_res != 0xffffffffu) {
                c->x[0] = fdr2;
                t51_call(c, m_ld64(m, fdr2_vt + 0x28u), 0x02c95370ull);
                c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0ca0u));
                memset(&c->v[0], 0, sizeof(c->v[0]));
                t51_call(c, 0x02c99040ull, 0x02c95384ull);
            } else {
                c->x[0] = fdr2;
                t51_call(c, m_ld64(m, fdr2_vt + 0x18u), 0x02c953e4ull);
                c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0ca0u));
                t51_call(c, 0x02c98fe0ull, 0x02c953f4ull);
            }

            c->x[0] = m_ld64(m, m_ldp32(m, x22_got) + 0x108u);
            c->x[1] = 0ull;
            t51_call(c, 0x02ca7990ull, 0x02c95404ull);

            c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0708u));
            t51_call(c, 0x02c68a70ull, 0x02c95414ull);

            uint64_t sc_cur = m_ld64(m, x19_32 + 0x330u);
            if (sc_cur != 0ull) {
                uint64_t pe8 = m_ld64(m, (uint32_t)sc_cur + 0xe8u);
                if (pe8 != 0ull) {
                    m_st8(m, (uint32_t)pe8 + 0x160u, 0u);
                }
                sc_cur = m_ld64(m, x19_32 + 0x330u);
                uint64_t pf0 = m_ld64(m, (uint32_t)sc_cur + 0xf0u);
                if (pf0 != 0ull) {
                    m_st8(m, (uint32_t)pf0 + 0x0cu, 0u);
                }
            }

            uint64_t d8_o = m_ld64(m, m_ldp32(m, 0x042d08d8u));
            c->x[0] = d8_o;
            t51_call(c, m_ld64(m, m_ldp32(m, (uint32_t)d8_o) + 0x28u), 0x02c95450ull);

            c->x[0] = m_ld64(m, x19_32 + 0x6e8u);
            t51_call(c, 0x02f03760ull, 0x02c95458ull);

            m_st64(m, x19_32 + 0x690u, 0x0000000200000002ull);
        }
    }

    // 0x02c95460: Transition state machine check (always runs vt+0x60)
    uint32_t x23_got = m_ldp32(m, 0x042d08d8u);
    uint32_t w22_flg;
    {
        uint64_t d8_o = m_ld64(m, x23_got);
        c->x[0] = d8_o;
        t51_call(c, m_ld64(m, m_ldp32(m, (uint32_t)d8_o) + 0x60u), 0x02c95478ull);
        w22_flg = (uint32_t)c->x[0];
    }
    uint64_t x21_mgr = m_ld64(m, m_ldp32(m, 0x042d07d8u));

    uint32_t st_cur = m_ld32(m, x19_32 + 0x690u);
    int      skip_st3 = 0;

    // State 2: Wait for fade-in & subsystems ready -> enter state 3
    if (__builtin_expect(st_cur == 2u, 0)) {
        uint64_t fdr = m_ld64(m, x19_32 + 0x6d8u);
        c->x[0] = fdr;
        t51_call(c, m_ld64(m, m_ldp32(m, (uint32_t)fdr) + 0x10u), 0x02c954a4ull);
        if ((uint32_t)c->x[0] == 2u) {
            c->x[0] = x20;
            t51_call(c, 0x02ca7850ull, 0x02c954b4ull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0ca0u));
                t51_call(c, 0x02c99060ull, 0x02c954c8ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0708u));
                    t51_call(c, 0x02c68a80ull, 0x02c954dcull);
                    if ((c->x[0] & 1ull) != 0ull) {
                        int ok_21;
                        c->x[0] = x21_mgr;
                        if ((w22_flg & 1u) != 0u) {
                            t51_call(c, 0x02c721d0ull, 0x02c954ecull);
                            ok_21 = ((c->x[0] & 1ull) == 0ull) ? 1 : 0;
                        } else {
                            t51_call(c, 0x02c72270ull, 0x02c954f8ull);
                            ok_21 = ((c->x[0] & 1ull) != 0ull) ? 1 : 0;
                        }
                        if (ok_21) {
                            uint64_t d8_o = m_ld64(m, x23_got);
                            c->x[0] = d8_o;
                            t51_call(c, m_ld64(m, m_ldp32(m, (uint32_t)d8_o) + 0x30u), 0x02c9550cull);
                            if ((c->x[0] & 1ull) != 0ull) {
                                int32_t cnt694 = (int32_t)m_ld32(m, x19_32 + 0x694u);
                                if (cnt694 <= 0) {
                                    // 0x02c957ec: enter state 3 with countdown = 2 (skips state 3 body!)
                                    c->x[0] = m_ld64(m, x19_32 + 0x6e8u);
                                    t51_call(c, 0x02f037d0ull, 0x02c957f4ull);
                                    uint64_t sc3 = m_ld64(m, x19_32 + 0x330u);
                                    if (sc3 != 0ull) {
                                        c->x[0] = sc3;
                                        t51_call(c, 0x02c94670ull, 0x02c95800ull);
                                    }
                                    m_st8(m, m_ldp32(m, x24_got) + 0x334u, 1u);
                                    m_st64(m, x19_32 + 0x690u, 0x0000000300000003ull);
                                    m_st32(m, x19_32 + 0x694u, 2u);
                                    skip_st3 = 1;
                                } else {
                                    m_st32(m, x19_32 + 0x694u, (uint32_t)(cnt694 - 1));
                                }
                            }
                        }
                    }
                }
            }
        }
        if (!skip_st3) {
            st_cur = m_ld32(m, x19_32 + 0x690u);
        }
    }

    // State 3: Destroy old scene & create/load new scene -> state 0
    if (__builtin_expect(!skip_st3 && st_cur == 3u, 0)) {
        int32_t cnt694 = (int32_t)m_ld32(m, x19_32 + 0x694u);
        if (cnt694 > 0) {
            m_st32(m, x19_32 + 0x694u, (uint32_t)(cnt694 - 1));
        } else {
            uint64_t d8_o = m_ld64(m, x23_got);
            c->x[0] = d8_o;
            t51_call(c, m_ld64(m, m_ldp32(m, (uint32_t)d8_o) + 0x38u), 0x02c95550ull);
            if ((c->x[0] & 1ull) == 0ull) {
                int32_t cur_c = (int32_t)m_ld32(m, x19_32 + 0x694u);
                m_st32(m, x19_32 + 0x694u, (uint32_t)(cur_c - 1));
            } else {
                int do_swap;
                c->x[0] = x21_mgr;
                if ((w22_flg & 1u) != 0u) {
                    t51_call(c, 0x02c721d0ull, 0x02c95560ull);
                    do_swap = ((c->x[0] & 1ull) == 0ull) ? 1 : 0;
                } else {
                    t51_call(c, 0x02c72270ull, 0x02c95674ull);
                    do_swap = ((c->x[0] & 1ull) != 0ull) ? 1 : 0;
                }
                if (do_swap) {
                    c->x[0] = x20;
                    c->x[1] = 1ull;
                    t51_call(c, 0x02ca7990ull, 0x02c95684ull);

                    if (m_ld64(m, x19_32 + 0x330u) != 0ull) {
                        uint64_t o50 = m_ld64(m, x23_got);
                        c->x[0] = o50;
                        t51_call(c, m_ld64(m, m_ldp32(m, (uint32_t)o50) + 0x50u), 0x02c9569cull);

                        c->x[0] = m_ld64(m, x19_32 + 0x330u);
                        t51_call(c, 0x02c94790ull, 0x02c956a4ull);

                        uint64_t sc_d = m_ld64(m, x19_32 + 0x330u);
                        uint64_t heap = m_ld64(m, (uint32_t)sc_d + 0xd0u);
                        c->x[0] = heap;
                        t51_call(c, m_ld64(m, m_ldp32(m, (uint32_t)heap) + 0x20u), 0x02c956b8ull);

                        m_st64(m, x19_32 + 0x330u, 0ull);

                        uint64_t o58 = m_ld64(m, x23_got);
                        c->x[0] = o58;
                        t51_call(c, m_ld64(m, m_ldp32(m, (uint32_t)o58) + 0x58u), 0x02c956ccull);
                    }

                    uint64_t o88 = m_ld64(m, x23_got);
                    c->x[0] = o88;
                    t51_call(c, m_ld64(m, m_ldp32(m, (uint32_t)o88) + 0x88u), 0x02c956dcull);

                    uint64_t vt668 = m_ld64(m, 0x042d0668u) + 0x10ull;
                    m_st64(m, sp + 0x18u, vt668);
                    m_st64(m, sp + 0x20u, 0x0399ff6cull); // "Scene"
                    int64_t  h_idx = (int64_t)(int32_t)m_ld32(m, x19_32 + 0xacu);
                    uint64_t parent_heap = m_ld64(m, (uint32_t)(x19 + ((uint64_t)h_idx << 3) + 0x88ull));
                    c->x[0] = (uint64_t)(int64_t)(int32_t)(uint32_t)c->x[0];
                    c->x[1] = (uint64_t)(sp + 0x18u);
                    c->x[2] = parent_heap;
                    c->x[3] = 8ull;
                    c->x[4] = 1ull;
                    c->x[5] = 1ull;
                    t51_call(c, 0x02983e00ull, 0x02c95718ull);

                    uint64_t new_heap = c->x[0];
                    c->x[0] = x19;
                    c->x[1] = (uint64_t)m_ld32(m, x19_32 + 0x33cu);
                    c->x[2] = new_heap;
                    t51_call(c, 0x02c95830ull, 0x02c95728ull);

                    m_st64(m, x19_32 + 0x330u, c->x[0]);
                    m_st32(m, x19_32 + 0x690u, 0u);
                    m_st8(m,  x19_32 + 0x6a8u, 0u);

                    c->x[0] = x20;
                    c->x[1] = x19 + 0x69cull;
                    c->x[2] = x19 + 0x6a0ull;
                    c->x[3] = 0ull;
                    t51_call(c, 0x02ca7aa0ull, 0x02c9574cull);

                    m_st64(m, sp + 0x08u, vt668);
                    m_st64(m, sp + 0x10u, 0x039c0ab1ull); // "SceneLoad"
                    c->x[0] = (uint64_t)(sp + 0x08u);
                    c->x[8] = (uint64_t)(sp + 0x18u); // AAPCS64 indirect return!
                    t51_call(c, 0x02ca6ca0ull, 0x02c95764ull);

                    uint32_t load_prio = m_ld32(m, sp + 0x18u);
                    c->x[0] = x20;
                    c->x[1] = x19 + 0x69cull;
                    t51_call(c, 0x02ca7b00ull, 0x02c95774ull);

                    uint64_t thr = c->x[0];
                    c->x[0] = thr;
                    c->x[1] = (uint64_t)load_prio;
                    t51_call(c, m_ld64(m, m_ldp32(m, (uint32_t)thr) + 0x58u), 0x02c95784ull);

                    c->x[0] = x20;
                    c->x[1] = (uint64_t)m_ld32(m, x19_32 + 0x69cu);
                    c->x[2] = 1ull;
                    t51_call(c, 0x02ca7f40ull, 0x02c95794ull);
                }
            }
        }
    }

    // 0x02c95574: State 1 fade-out completion check (fast-skipped in steady gameplay when +0x6d0 == 0!)
    if (__builtin_expect(m_ld32(m, x19_32 + 0x690u) == 1u &&
                         m_ld8(m, x19_32 + 0x6d0u) != 0u, 0)) {
        uint64_t fdr = m_ld64(m, x19_32 + 0x6d8u);
        c->x[0] = fdr;
        t51_call(c, m_ld64(m, m_ldp32(m, (uint32_t)fdr) + 0x10u), 0x02c95598ull);
        if ((uint32_t)c->x[0] == 2u) {
            int run_fade_out = 0;
            int run_post_f0  = 1;
            if (m_ld8(m, x19_32 + 0x345u) != 0u) {
                run_fade_out = 1;
            } else {
                uint64_t sc_fo = m_ld64(m, x19_32 + 0x330u);
                if (sc_fo == 0ull) {
                    run_post_f0 = 0;
                } else if ((int32_t)m_ld32(m, (uint32_t)sc_fo + 0xe0u) >= 1) {
                    uint64_t d8_o = m_ld64(m, x23_got);
                    c->x[0] = d8_o;
                    t51_call(c, m_ld64(m, m_ldp32(m, (uint32_t)d8_o) + 0x48u), 0x02c95668ull);
                    if ((c->x[0] & 1ull) != 0ull) {
                        run_fade_out = 1;
                    }
                }
            }

            if (run_fade_out) {
                uint64_t vt670 = m_ld64(m, 0x042d0670u) + 0x10ull;
                m_st64(m, sp + 0x18u, vt670);
                m_st64(m, sp + 0x20u, (uint64_t)(sp + 0x2cu));
                m_st32(m, sp + 0x28u, 0x100u);
                c->x[0] = (uint64_t)(sp + 0x18u);
                t51_call(c, 0x02990780ull, 0x02c955d4ull);

                uint8_t  nul_ch = m_ld8(m, m_ldp32(m, 0x042d0660u));
                uint32_t dst_p  = m_ldp32(m, sp + 0x20u);
                m_st8(m, dst_p, nul_ch);
                m_st64(m, sp + 0x18u, m_ld64(m, 0x042d07a0u) + 0x10ull);
                c->x[0] = (uint64_t)(sp + 0x18u);
                c->x[1] = x19 + 0x578ull;
                t51_call(c, 0x02f045e0ull, 0x02c95604ull);

                m_st64(m, sp + 0x08u, m_ld64(m, 0x042d0668u) + 0x10ull);
                m_st64(m, sp + 0x10u, 0x039b37aaull); // "FaderFastOut"
                c->x[0] = (uint64_t)(sp + 0x18u);
                c->x[1] = (uint64_t)(sp + 0x08u);
                t51_call(c, 0x02f04b90ull, 0x02c95628ull);

                uint32_t find_res = (uint32_t)c->x[0];
                uint64_t fdr3     = m_ld64(m, x19_32 + 0x6d8u);
                uint32_t fdr3_vt  = m_ldp32(m, (uint32_t)fdr3);
                uint64_t fdr_fn   = (find_res == 0xffffffffu)
                                        ? m_ld64(m, fdr3_vt + 0x20u)
                                        : m_ld64(m, fdr3_vt + 0x30u);
                c->x[0] = fdr3;
                t51_call(c, fdr_fn, 0x02c957acull);

                c->x[0] = m_ld64(m, x19_32 + 0x6e8u);
                t51_call(c, 0x02f03750ull, 0x02c957b4ull);
            }

            if (run_post_f0 &&
                m_ld64(m, x19_32 + 0x330u) != 0ull &&
                m_ld32(m, x19_32 + 0x690u) == 1u) {
                c->x[0] = m_ld64(m, x19_32 + 0x6f0u);
                t51_call(c, 0x02f02270ull, 0x02c957d0ull);
            }
        }
    }

    c->sp = saved_sp;
}
// ============================================================================

static const GameHotHleEntry g_t51_wave_m_nonamc_other_table[] = {
    // Group 1 — Step #9b Dirty Tile Ring (3 PCs)
    { 0x01545c00u, hle_game_01545c00, "game_01545c00_FieldDirtyTileMgr_calc" },
    { 0x01545de0u, hle_game_01545de0, "game_01545de0_FieldDirtyTileMgr_updateTile" },
    { 0x0266a130u, hle_game_0266a130, "game_0266a130_BitSet_resetBit" },
    // Group 2 — nonAmc Hot Leaves (7 PCs)
    { 0x02f5fb80u, hle_game_02f5fb80, "game_02f5fb80_PhiveCloth_calcThunk" },
    { 0x02669bd0u, hle_game_02669bd0, "game_02669bd0_LockGuard_unlock" },
    { 0x01568130u, hle_game_01568130, "game_01568130_GridCoord10_div2Floor" },
    { 0x0109be90u, hle_game_0109be90, "game_0109be90_WeatherBB_step3b" },
    { 0x0109beb0u, hle_game_0109beb0, "game_0109beb0_WeatherBB_step3bBody" },
    { 0x01528e60u, hle_game_01528e60, "game_01528e60_FieldDirtyMgr_step9c" },
    { 0x02c43970u, hle_game_02c43970, "game_02c43970_aal_Emitter_calc" },
    // Group 3 — other Hot Dispatchers & Leaves (9 PCs)
    { 0x01794e00u, hle_game_01794e00, "game_01794e00_WorldMgr_v60" },
    { 0x01b2b070u, hle_game_01b2b070, "game_01b2b070_DialogActor_reset" },
    { 0x02953910u, hle_game_02953910, "game_02953910_g3d_ResAnimCurve_evalLoop" },
    { 0x02950c30u, hle_game_02950c30, "game_02950c30_g3d_CalcTexSrtMatrix" },
    { 0x02c55260u, hle_game_02c55260, "game_02c55260_aal_ActiveList_calc" },
    { 0x02c86440u, hle_game_02c86440, "game_02c86440_TripleList_walkVtableA0" },
    { 0x02962bf0u, hle_game_02962bf0, "game_02962bf0_g3d_Skeleton_calcBillboardMtx" },
    { 0x02a6b420u, hle_game_02a6b420, "game_02a6b420_agl_Bloom_drawBlur" },
    { 0x0171e180u, hle_game_0171e180, "game_0171e180_FieldShadowWaterPass_draw" },
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_N)
    // Group 4 — Wave N (Arch 1 Cuts A3 & A5, 9 PCs)
    { 0x01096ba0u, hle_game_01096ba0, "game_01096ba0_AppSys_PostCalc" },
    { 0x01096da0u, hle_game_01096da0, "game_01096da0_AppSys_PostGSys" },
    { 0x02c4f800u, hle_game_02c4f800, "game_02c4f800_aal_System_calc" },
    { 0x02c56fd0u, hle_game_02c56fd0, "game_02c56fd0_aal_System_dirtyWalk" },
    { 0x02c55fb0u, hle_game_02c55fb0, "game_02c55fb0_aal_ActiveList_calcArray" },
    { 0x02c4b070u, hle_game_02c4b070, "game_02c4b070_aal_DelayTimerMgr_calc" },
    { 0x02c940b0u, hle_game_02c940b0, "game_02c940b0_SceneMgr_draw" },
    { 0x02c77740u, hle_game_02c77740, "game_02c77740_CameraSnapshot_calc" },
    { 0x02977f20u, hle_game_02977f20, "game_02977f20_Framework_procReset" },
#endif
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_O)
    // Group 5 — Wave O Cut C3: Dead SEAD_ASSERT_MSG -> VSNPrintf HLE Pack (10 PCs)
    { 0x02f20c80u, hle_game_02f20c80, "game_02f20c80_ASParam_setIntByName" },
    { 0x02f20da0u, hle_game_02f20da0, "game_02f20da0_ASParam_setFloatByName" },
    { 0x02f27e80u, hle_game_02f27e80, "game_02f27e80_ASModel_getBonePosPtr" },
    { 0x02f28e80u, hle_game_02f28e80, "game_02f28e80_AnimEvent_allocTrigger" },
    { 0x02f28f70u, hle_game_02f28f70, "game_02f28f70_AnimEvent_addTriggerEvent" },
    { 0x02f296c0u, hle_game_02f296c0, "game_02f296c0_AnimEvent_allocHold" },
    { 0x02662620u, hle_game_02662620, "game_02662620_ModelComp_queryAnimEventA" },
    { 0x02662800u, hle_game_02662800, "game_02662800_ModelComp_queryAnimEventB" },
    { 0x02661d10u, hle_game_02661d10, "game_02661d10_ModelComp_getAnimFrame" },
    { 0x02ab4570u, hle_game_02ab4570, "game_02ab4570_gsys_deadAssertFormat" },
    // Group 6 — Wave O Cut C5: XLink/SLink PostCalc + FieldSound 15 Hz Gate (5 PCs)
    { 0x0265dd50u, hle_game_0265dd50, "game_0265dd50_XLink_PostCalc" },
    { 0x0265b0e0u, hle_game_0265b0e0, "game_0265b0e0_XLink_GlobalListenerCalc" },
    { 0x025cb3e0u, hle_game_025cb3e0, "game_025cb3e0_SLink_OneShotQueueCalc" },
    { 0x025ca690u, hle_game_025ca690, "game_025ca690_FieldEnv_SLinkWeatherCalc" },
    { 0x017129d0u, hle_game_017129d0, "game_017129d0_FieldSound_ambientCalc" },
    // Group 7 — Wave O Cut C7: AppSys::FrameStart + 3 Hot Leaves (5 PCs)
    { 0x01096700u, hle_game_01096700, "game_01096700_AppSys_FrameStart" },
    { 0x01793c10u, hle_game_01793c10, "game_01793c10_WorldMgr_v70" },
    { 0x02957250u, hle_game_02957250, "game_02957250_g3d_CalcRetargetQuat" },
    { 0x025c5580u, hle_game_025c5580, "game_025c5580_FieldSound_scanActiveGrid" },
    { 0x025e77c0u, hle_game_025e77c0, "game_025e77c0_ActorSoundState_calc" },
#endif
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_Q8)
    // Group 8 — Wave Q8 Eng 6: AppInputMgr::calc + CameraHistory mat34 inv & 0xa88 memcpy (3 PCs)
    { 0x011b0270u, hle_game_011b0270, "game_011b0270_AppInputMgr_calc" },
    { 0x011b2fc0u, hle_game_011b2fc0, "game_011b2fc0_CamHistory_recordSnapshot" },
    { 0x011b32c0u, hle_game_011b32c0, "game_011b32c0_CamHistory_copy0xa88" },
#endif
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_Q9)
    // Group 9 — Wave Q9 Eng 6: SoundMgr::preCalc, ui::ScreenBase::calcSelf, SceneMgr::calc (3 PCs)
    { 0x02055e60u, hle_game_02055e60, "game_02055e60_SoundMgr_preCalc" },
    { 0x02154530u, hle_game_02154530, "game_02154530_ScreenBase_calcSelf" },
    { 0x02c951a0u, hle_game_02c951a0, "game_02c951a0_SceneMgr_calc" },
#endif
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_Q10)
    // Group 10 — Wave Q10-5: UIModelSlot StateMachine fast-path (2 PCs)
    { 0x02593240u, hle_game_02593240, "game_02593240_UIModelSlot_calc" },
    { 0x0257e030u, hle_game_0257e030, "game_0257e030_UIModelSlotMgr_calcAll" },
#endif
};

const GameHotHleEntry *game_hot_hle_t51_wave_m_nonamc_other_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_t51_wave_m_nonamc_other_table) / sizeof(g_t51_wave_m_nonamc_other_table[0]));
    }
    return g_t51_wave_m_nonamc_other_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void register_game_hot_hle_t51_wave_m_nonamc_other(void) {
    if (s_proc_reset_mtx == NULL) {
        __atomic_store_n(&s_proc_reset_mtx, wiiu_mutex_create(), __ATOMIC_RELEASE);
    }
    if (s_proc_reset_cv == NULL) {
        __atomic_store_n(&s_proc_reset_cv, wiiu_cond_create(), __ATOMIC_RELEASE);
    }

    s_t51_fn_nvnWindowAcquireTexture   = nvn_lookup_proc("nvnWindowAcquireTexture");
    s_t51_va_nvnWindowAcquireTexture   = (s_t51_fn_nvnWindowAcquireTexture != NULL)
                                             ? (uint32_t)hle_register("nvnWindowAcquireTexture",
                                                                      s_t51_fn_nvnWindowAcquireTexture)
                                             : 0u;
    s_t51_slot_nvnWindowAcquireTexture = 0u;

    uint32_t count = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t51_wave_m_nonamc_other_entries(&count);
    for (uint32_t i = 0u; i < count; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}

void game_hot_hle_t51_register(void) {
    register_game_hot_hle_t51_wave_m_nonamc_other();
}

void hle_t51_register(void) {
    register_game_hot_hle_t51_wave_m_nonamc_other();
}
#endif
