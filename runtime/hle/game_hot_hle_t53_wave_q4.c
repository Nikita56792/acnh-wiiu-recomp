// Native C HLE implementations of Tier-53 Wave Q4 + Wave Q5 (Engineer 6) ACNH v1.0.0 — 34 PCs:
//
// Wave Q4 (21 PCs):
// Priority 1 (Kills Swkbd 40ms spike + CharaMake):
//   1.  0x024b8540 (156i): Screen-space Pane AABB projector (18.3% self Swkbd!)
//         - Inlines 0x0292e900 (ui2d::Pane::getVertexPos), fast-paths 0x024b9920/0x024b9940,
//           and computes exact 0-ULP closed-form OrthoProjection (0x029a7800, 10.5% PC)
//           in scalar C + explicit fmaf() for ARM64 fmla -> kills 30 turbo_v_* calls!
//   2.  0x024b84f0 (20i):  COLD recursive tree walker calling hle_game_024b8540 directly.
//   3.  0x02914980 (28i):  nn::ui2d::MultiArcResourceAccessor::GetResource (archive list walk).
//   4.  0x02913c20 (60i):  ArcResourceAccessor::GetResource (inlines path format, 0x02915c30
//         SARC binary search, and 0x02915bb0 data lookup -> eliminates SNPrintf 17.6% PC!).
//
// Priority 2 (Core Island + Flyover + Airport compute leaves):
//   5.  0x02ab4090 (16i):  gsys::Layer3D::preStep (2.9% PC Island / 2.0-3.5% PC Flyover)
//   6.  0x029c36d0 (4i):   agl::DrawContext::setShaderMode (1-byte store at +0x101)
//   7.  0x02ad8280 (52i):  gsys::ModelUnit::calc (0.7-1.3% PC Island)
//   8.  0x01494960 (260i): FieldObjEntry::updateTransformMatrix (0.6-1.1% self Island)
//   9.  0x014aa070 (188i): FieldObjSubMgr 3-angle candidate grid probe
//  10.  0x02f20c50 (12i):  AS kernel u16 vtable getter in P0 (0.6-0.9% self)
//  11.  0x02ade3e0 (224i): gsys light/env param setup (0.7-1.5% self, direct weak 0x029daa30)
//  12.  0x02b26150 (248i): DepthShadow dispatcher (3.5% incl Island / 3.3% Flyover; preserves
//         exact lr=0x02b264e8 for acnh_perf_hooks.c directional shadow pinning!)
//  13.  0x02dd3e70 (28i):  eui::ScreenMgr::calcPrePost (1.7% incl Airport / 1.5% Island)
//  14.  0x01096680 (32i):  FrameStart job submit (COLD, 0.95-3.5% incl Flyover)
//  15.  0x010967e0 (240i): AppSys::PreCalc (1.7-2.9% incl)
//  16.  0x02c42f20 (96i):  aal sound handle calc (1.4-1.7% incl, inlines 0x02b84120)
//  17.  0x0201de90 (120i): Sound post-sync state advance (1.87-3.3% PC Flyover)
//  18.  0x0159a700 (224i): Flyover Spawner slot selector (1.87-5.7% incl Flyover)
//  19.  0x0119bdf0 (44i):  Pure leaf 5-plane x 288-bit flag unpacker (0.83-2.7% PC Flyover)
//  20.  0x018108d0 (492i): Airport P1 fade/occlusion controller (0.8-1.1% self Airport)
//  21.  0x02977840 (72i):  sead::GameFrameworkNx::procFrame_ (direct weak 0x02977960/c50/d00/e30/f20)
//
// Wave Q5 (13 PCs — High-ROI 0-ULP HLE Pack):
//  22.  0x02c78c20 (1i):   COLD ret no-op (2.73% Island)
//  23.  0x02935020 (17i):  COLD virtual getter (1.58% Island)
//  24.  0x029eb740 (63i):  2-RTTI compare (1.00% Island HOT0; 0 isync after one-time init!)
//  25.  0x02ae75c0 (62i):  ModelNw::drawSubMesh (1.15% Flyover HOT0; direct calls 6 HLEs!)
//  26.  0x029eeaf0 (60i):  gsys camera 4x4 matrix multiply (0.83% Flyover HOT0; 35 NEON -> fmaf C!)
//  27.  0x017371c0 (1044i): CloudDrawer::calc (0.85% Flyover / 0.54% Island; 0-ULP + skip-cloud-math
//         hook while ALWAYS executing 0x02ab8440 + 0x02ab8640 ParkVR_m enqueue every frame!)
//  28.  0x0160dad0 (15i):  P1 field event update dispatcher
//  29.  0x01c90350 (1i):   NpcSense update thunk (tail-calls hle_game_01c90360)
//  30.  0x01c90360 (283i): NpcSense pair awareness loop (direct calls 5 HLEs!)
//  31.  0x010d9cc0 (16i):  P1 sys check/update dispatcher
//  32.  0x01057590 (341i): SkyLight sun/moon calc (direct calls 3 HLEs!)
//  33.  0x018d9090 (1i):   Insect P3 no-op thunk (b 0x01198290 -> ret)
//  34.  0x01884fb0 (52i):  Insect P3 visibility/disp flag update (inlines 0x01953630/01197f90/01197fe0)
//
// Hardware & contract invariants:
//   - Real retail Wii U (PPC32 big-endian Espresso) primary target.
//   - #pragma STDC FP_CONTRACT OFF (ZERO unintended FMA; explicit fmaf() ONLY for ARM64 fmla).
//   - All guest memory accesses use endian-safe le_ld*/le_st* helpers via c->mem.
//   - ZERO lwarx/stwcx., ZERO eieio/dcbt/dcbtst/dcbi, ZERO __thread/TLS, ZERO guest reads < GUEST_LO.
//   - ZERO undefined weak relocations (every cross-TU weak import carries a fallback body).
//   - Self-registers via __attribute__((constructor, used)) before loader_load().
//   - All callee-saved guest registers (x[19]..x[30], v[8]..v[15], sp) strictly preserved.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "rt.h"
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
// Forward declarations for all 34 exported Wave Q4+Q5 HLE functions & registration
// ============================================================================
void hle_game_024b8540(Cpu *c);
void hle_game_024b84f0(Cpu *c);
void hle_game_02914980(Cpu *c);
void hle_game_02913c20(Cpu *c);
void hle_game_02ab4090(Cpu *c);
void hle_game_029c36d0(Cpu *c);
void hle_game_02ad8280(Cpu *c);
void hle_game_01494960(Cpu *c);
void hle_game_014aa070(Cpu *c);
void hle_game_02f20c50(Cpu *c);
void hle_game_02ade3e0(Cpu *c);
void hle_game_02b26150(Cpu *c);
void hle_game_02dd3e70(Cpu *c);
void hle_game_01096680(Cpu *c);
void hle_game_010967e0(Cpu *c);
void hle_game_02c42f20(Cpu *c);
void hle_game_0201de90(Cpu *c);
void hle_game_0159a700(Cpu *c);
void hle_game_0119bdf0(Cpu *c);
void hle_game_018108d0(Cpu *c);
void hle_game_02977840(Cpu *c);
void hle_game_02c78c20(Cpu *c);
void hle_game_02935020(Cpu *c);
void hle_game_029eb740(Cpu *c);
void hle_game_02ae75c0(Cpu *c);
void hle_game_029eeaf0(Cpu *c);
void hle_game_017371c0(Cpu *c);
void hle_game_0160dad0(Cpu *c);
void hle_game_01c90350(Cpu *c);
void hle_game_01c90360(Cpu *c);
void hle_game_010d9cc0(Cpu *c);
void hle_game_01057590(Cpu *c);
void hle_game_018d9090(Cpu *c);
void hle_game_01884fb0(Cpu *c);
// Wave Q8 Eng 6 (8 PCs: DepthShadow + AppSys::PreCalc callees)
void hle_game_02aa11d0(Cpu *c);
void hle_game_02aa1200(Cpu *c);
void hle_game_010d1f20(Cpu *c);
void hle_game_0171d000(Cpu *c);
void hle_game_021a7f80(Cpu *c);
void hle_game_02667390(Cpu *c);
void hle_game_010c7870(Cpu *c);
void hle_game_011b0f80(Cpu *c);

const GameHotHleEntry *game_hot_hle_t53_wave_q4_entries(uint32_t *out_count);
#ifndef GAME_HOT_HLE_STANDALONE
void register_game_hot_hle_t53_wave_q4(void);
void game_hot_hle_t53_wave_q4_register(void);
#endif

// ============================================================================
// Weak fallback definitions for cross-TU HLE direct calls (0 undef weak relocs!)
// ============================================================================
#ifndef GAME_HOT_HLE_STANDALONE
#define T53Q_WEAK_FALLBACK(sym, pc_u64) \
    __attribute__((weak)) void sym(Cpu *c) { \
        c->pc = (pc_u64); \
        rt_dispatch(c); \
    }

T53Q_WEAK_FALLBACK(hle_game_0101c360, 0x0101c360ull)
T53Q_WEAK_FALLBACK(hle_game_0101c3a0, 0x0101c3a0ull)
T53Q_WEAK_FALLBACK(hle_game_0101c9d0, 0x0101c9d0ull)
T53Q_WEAK_FALLBACK(hle_game_01034ad0, 0x01034ad0ull)
T53Q_WEAK_FALLBACK(hle_game_0103fa40, 0x0103fa40ull)
T53Q_WEAK_FALLBACK(hle_game_0103fe00, 0x0103fe00ull)
T53Q_WEAK_FALLBACK(hle_game_010d1e00, 0x010d1e00ull)
T53Q_WEAK_FALLBACK(hle_game_0152b280, 0x0152b280ull)
T53Q_WEAK_FALLBACK(hle_game_0152b3a0, 0x0152b3a0ull)
T53Q_WEAK_FALLBACK(hle_game_01da3fb0, 0x01da3fb0ull)
T53Q_WEAK_FALLBACK(hle_game_01da3fc0, 0x01da3fc0ull)
T53Q_WEAK_FALLBACK(hle_game_01da4020, 0x01da4020ull)
T53Q_WEAK_FALLBACK(hle_game_01ee9640, 0x01ee9640ull)
T53Q_WEAK_FALLBACK(hle_game_01f589e0, 0x01f589e0ull)
T53Q_WEAK_FALLBACK(hle_game_01fe8230, 0x01fe8230ull)
T53Q_WEAK_FALLBACK(hle_game_01fe8ab0, 0x01fe8ab0ull)
T53Q_WEAK_FALLBACK(hle_game_02977960, 0x02977960ull)
T53Q_WEAK_FALLBACK(hle_game_02977c50, 0x02977c50ull)
T53Q_WEAK_FALLBACK(hle_game_02977d00, 0x02977d00ull)
T53Q_WEAK_FALLBACK(hle_game_02977e30, 0x02977e30ull)
T53Q_WEAK_FALLBACK(hle_game_02977f20, 0x02977f20ull)
T53Q_WEAK_FALLBACK(hle_game_029904f0, 0x029904f0ull)
T53Q_WEAK_FALLBACK(hle_game_029aa0e0, 0x029aa0e0ull)
T53Q_WEAK_FALLBACK(hle_game_029daa30, 0x029daa30ull)
T53Q_WEAK_FALLBACK(hle_game_02c43970, 0x02c43970ull)
T53Q_WEAK_FALLBACK(hle_game_02c56a80, 0x02c56a80ull)
T53Q_WEAK_FALLBACK(hle_game_0320e5c0, 0x0320e5c0ull)
T53Q_WEAK_FALLBACK(hle_game_0320e5e0, 0x0320e5e0ull)
T53Q_WEAK_FALLBACK(hle_game_031fe930, 0x031fe930ull)
T53Q_WEAK_FALLBACK(hle_sead_cs_lock,   0x029a25a0ull)
T53Q_WEAK_FALLBACK(hle_sead_cs_unlock, 0x029a25c0ull)
// Wave Q5 cross-TU direct HLE calls
T53Q_WEAK_FALLBACK(hle_game_0103fcc0, 0x0103fcc0ull)
T53Q_WEAK_FALLBACK(hle_game_01058f00, 0x01058f00ull)
T53Q_WEAK_FALLBACK(hle_game_01197d10, 0x01197d10ull)
T53Q_WEAK_FALLBACK(hle_game_01759810, 0x01759810ull)
T53Q_WEAK_FALLBACK(hle_game_01794f70, 0x01794f70ull)
T53Q_WEAK_FALLBACK(hle_game_01795300, 0x01795300ull)
T53Q_WEAK_FALLBACK(hle_game_01c8e620, 0x01c8e620ull)
T53Q_WEAK_FALLBACK(hle_game_01ca4370, 0x01ca4370ull)
T53Q_WEAK_FALLBACK(hle_game_02967c40, 0x02967c40ull)
T53Q_WEAK_FALLBACK(hle_game_02967c60, 0x02967c60ull)
T53Q_WEAK_FALLBACK(hle_game_029c3350, 0x029c3350ull)
T53Q_WEAK_FALLBACK(hle_game_029c33b0, 0x029c33b0ull)
T53Q_WEAK_FALLBACK(hle_game_029c33f0, 0x029c33f0ull)
T53Q_WEAK_FALLBACK(hle_game_029c3a70, 0x029c3a70ull)
T53Q_WEAK_FALLBACK(hle_game_029cddb0, 0x029cddb0ull)
T53Q_WEAK_FALLBACK(hle_game_029cdee0, 0x029cdee0ull)
T53Q_WEAK_FALLBACK(hle_game_02ab6da0, 0x02ab6da0ull)
T53Q_WEAK_FALLBACK(hle_game_02ab6e20, 0x02ab6e20ull)
T53Q_WEAK_FALLBACK(hle_game_02ab8640, 0x02ab8640ull)
T53Q_WEAK_FALLBACK(hle_game_02ae76c0, 0x02ae76c0ull)
T53Q_WEAK_FALLBACK(hle_game_02f06900, 0x02f06900ull)
// Wave Q13 (t55_wave_q13) weak cross-TU direct C HLE imports (0 undef weaks!)
T53Q_WEAK_FALLBACK(hle_game_02da4960, 0x02da4960ull)
T53Q_WEAK_FALLBACK(hle_game_02ef0990, 0x02ef0990ull)
T53Q_WEAK_FALLBACK(hle_game_02da4790, 0x02da4790ull)
T53Q_WEAK_FALLBACK(hle_game_02d98200, 0x02d98200ull)
T53Q_WEAK_FALLBACK(hle_game_02da4a20, 0x02da4a20ull)
T53Q_WEAK_FALLBACK(hle_game_02da4b20, 0x02da4b20ull)
T53Q_WEAK_FALLBACK(hle_game_02da4c20, 0x02da4c20ull)
T53Q_WEAK_FALLBACK(hle_game_0265dd10, 0x0265dd10ull)
T53Q_WEAK_FALLBACK(hle_game_0297ce80, 0x0297ce80ull)

// Weak fallback for Wave Q5 CloudDrawer::calc skip-math hook (overridden by acnh_perf_hooks.c when present)
__attribute__((weak)) uint32_t acnh_perf_cpu_gov_level(void) {
    return 0u;
}
__attribute__((weak)) bool acnh_perf_should_skip_cloud_math(void) {
    return false;
}
__attribute__((weak)) bool acnh_perf_is_cam_cut_cooldown(void) {
    return false;
}
__attribute__((weak)) bool acnh_perf_dense_island_active(void) {
    return false;
}
__attribute__((weak)) uint32_t acnh_perf_get_frame_count32(void) {
    return 0u;
}
__attribute__((weak)) bool acnh_render_trace_active(void) {
    return false;
}
// Weak fallback for Wave Q9 (Cut Q9-1B) coarse Core-2 DepthShadow dispatch (strong def in t22_render_smp.c)
__attribute__((weak)) int t22_try_dispatch_depth_shadow_c2(Cpu *c, uint64_t ds_obj,
                                                           uint32_t draw_ctx_va, uint32_t view_va) {
    (void)c; (void)ds_obj; (void)draw_ctx_va; (void)view_va;
    return 0;
}
// Wave Q17 Cross-Engineer Contract (strong def in acnh_perf_hooks.c [Eng 2]; 0 undef weak relocs!)
__attribute__((weak)) bool acnh_perf_depth_shadow_clean_off_active(void) {
    return false;
}
// Defensive SoundUpdate sync before AppSys::PreCalc / ActorMgr::calc (strong def in t14_wait.c)
__attribute__((weak)) void game_hot_hle_t14_sync_deferred_sound(Cpu *c) {
    (void)c;
}
#endif

// ============================================================================
// Endian-safe guest memory, FP/V128, acquire-load & dispatch helpers
// ============================================================================
ACNH_ALWAYS_INLINE uint8_t  q4_ld8(const uint8_t *m, uint32_t a)   { return m[a]; }
ACNH_ALWAYS_INLINE uint16_t q4_ld16(const uint8_t *m, uint32_t a)  { return le_ld16(m + a); }
ACNH_ALWAYS_INLINE uint32_t q4_ld32(const uint8_t *m, uint32_t a)  { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE uint64_t q4_ld64(const uint8_t *m, uint32_t a)  { return le_ld64_off(m, a); }
ACNH_ALWAYS_INLINE float    q4_ldf32(const uint8_t *m, uint32_t a) { return le_ldf32(m + a); }

ACNH_ALWAYS_INLINE void q4_st8(uint8_t *m, uint32_t a, uint8_t v)   { m[a] = v; }
ACNH_ALWAYS_INLINE void q4_st16(uint8_t *m, uint32_t a, uint16_t v) { le_st16(m + a, v); }
ACNH_ALWAYS_INLINE void q4_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32(m + a, v); }
ACNH_ALWAYS_INLINE void q4_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64_off(m, a, v); }
ACNH_ALWAYS_INLINE void q4_stf32(uint8_t *m, uint32_t a, float v)   { le_stf32(m + a, v); }

ACNH_ALWAYS_INLINE float q4_fneg_s(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    u ^= 0x80000000u;
    float r;
    memcpy(&r, &u, 4);
    return r;
}

ACNH_ALWAYS_INLINE uint32_t q4_f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

ACNH_ALWAYS_INLINE float q4_u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, 4);
    return f;
}

ACNH_ALWAYS_INLINE float q4_v_getf32(const V128 *v) {
    return le_ldf32(v->b);
}

ACNH_ALWAYS_INLINE void q4_v_setf32(V128 *v, float f) {
    memset(v->b, 0, 16);
    le_stf32(v->b, f);
}

// Exact ARM64 fmin(a, 1.0f): propagates NaN, preserves -0.0f vs 1.0f.
ACNH_ALWAYS_INLINE float q4_fmin_one_s(float a) {
    if (a != a) return a;
    return (a < 1.0f) ? a : 1.0f;
}

// Exact ARM64 fcvtzs wd, sn (NaN -> 0, clamps to [INT32_MIN, INT32_MAX]).
ACNH_ALWAYS_INLINE int32_t q4_fcvtzs_s(float f) {
    if (f != f) return 0;
    if (f >= 2147483648.0f) return 0x7fffffff;
    if (f <= -2147483648.0f) return (int32_t)0x80000000u;
    return (int32_t)f;
}

// 1-byte acquire load (ARM64 ldarb) with ZERO lwarx and ZERO eieio on PPC32 Espresso.
ACNH_ALWAYS_INLINE uint8_t q4_ldarb(const uint8_t *m, uint32_t a) {
#ifdef __WIIU__
    uint8_t v = *(const volatile uint8_t *)(m + a);
    __asm__ volatile("isync" ::: "memory");
    return v;
#else
    return __atomic_load_n(m + a, __ATOMIC_ACQUIRE);
#endif
}

ACNH_ALWAYS_INLINE void t53q_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(!__builtin_constant_p(target), 0)) {
        if (target == 0x01050110ull) {
            c->x[0] += 0x24ull;
            return;
        }
        if (target == 0x02c78c20ull) {
            return;
        }
    }
#endif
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

ACNH_ALWAYS_INLINE void t53q_tail_call(Cpu *c, uint64_t target) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(!__builtin_constant_p(target), 0)) {
        if (target == 0x01050110ull) {
            c->x[0] += 0x24ull;
            return;
        }
        if (target == 0x02c78c20ull) {
            return;
        }
    }
#endif
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t53q_call_hle(Cpu *c, void (*fn)(Cpu *), uint64_t target, uint64_t ret_lr) {
    (void)target;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}

ACNH_ALWAYS_INLINE void t53q_tail_call_hle(Cpu *c, void (*fn)(Cpu *), uint64_t target) {
    (void)target;
    fn(c);
}
#else
#define t53q_call_hle(c, fn, target, ret_lr) t53q_call((c), (target), (ret_lr))
#define t53q_tail_call_hle(c, fn, target)    t53q_tail_call((c), (target))
#endif

ACNH_ALWAYS_INLINE float t53q_sinf(Cpu *c, float x, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    q4_v_setf32(&c->v[0], x);
    t53q_call(c, 0x0320e580ull, ret_lr);
    return q4_v_getf32(&c->v[0]);
#else
    (void)c;
    (void)ret_lr;
    return sinf(x);
#endif
}

ACNH_ALWAYS_INLINE float t53q_cosf(Cpu *c, float x, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    q4_v_setf32(&c->v[0], x);
    t53q_call(c, 0x0320e590ull, ret_lr);
    return q4_v_getf32(&c->v[0]);
#else
    (void)c;
    (void)ret_lr;
    return cosf(x);
#endif
}

ACNH_ALWAYS_INLINE float t53q_sqrtf(Cpu *c, float x, uint64_t ret_lr) {
    float r = sqrtf(x);
#ifdef GAME_HOT_HLE_STANDALONE
    if (r != r) {
        q4_v_setf32(&c->v[0], x);
        t53q_call(c, 0x0320e570ull, ret_lr);
        return q4_v_getf32(&c->v[0]);
    }
#else
    (void)c;
    (void)ret_lr;
#endif
    return r;
}

ACNH_ALWAYS_INLINE float t53q_atanf(Cpu *c, float x, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    q4_v_setf32(&c->v[0], x);
    t53q_call(c, 0x0320e5f0ull, ret_lr);
    return q4_v_getf32(&c->v[0]);
#else
    (void)c;
    (void)ret_lr;
    return atanf(x);
#endif
}

ACNH_ALWAYS_INLINE uint64_t t53q_get_system_tick(Cpu *c, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    t53q_call(c, 0x0320e420ull, ret_lr);
    return c->x[0];
#else
    (void)c;
    (void)ret_lr;
    return rt_ticks();
#endif
}

ACNH_ALWAYS_INLINE uint32_t t53q_get_sead_core_id(Cpu *c, uint64_t lr_tls, uint64_t lr_core) {
    const uint8_t *m = c->mem;
    uint32_t slot_ptr = (uint32_t)q4_ld64(m, 0x042d2198u);
    c->x[0] = (uint64_t)q4_ld32(m, slot_ptr);
    t53q_call_hle(c, hle_game_0320e5c0, 0x0320e5c0ull, lr_tls);
    if (c->x[0] != 0ull) {
        return (uint32_t)c->x[0] - 1u;
    }
    t53q_call_hle(c, hle_game_0320e5e0, 0x0320e5e0ull, lr_core);
    return (uint32_t)c->x[0];
}

// ============================================================================
// 1. 0x024b8540 (156i): Screen-space Pane AABB projector (18.3% self Swkbd!)
//    Inlines 0x0292e900 (ui2d::Pane::getVertexPos), fast-paths 0x024b9920/9940,
//    and computes closed-form 0-ULP OrthoProjection (0x029a7800, 10.5% PC)
//    with ZERO turbo_v_* calls and ZERO guest stack traffic on the fast path.
// ============================================================================
ACNH_ALWAYS_INLINE void q4_0292e900_core(const uint8_t *m, uint32_t pane,
                                         float *o0, float *o1, float *o2, float *o3) {
    uint8_t  b5b = q4_ld8(m, pane + 0x5bu);
    uint32_t hx  = (uint32_t)(b5b & 3u);
    uint32_t hy  = (uint32_t)((b5b >> 2) & 3u);
    float w50 = q4_ldf32(m, pane + 0x50u);
    float w54 = q4_ldf32(m, pane + 0x54u);

    float s0;
    if (hx == 2u)      s0 = q4_fneg_s(w50);
    else if (hx == 0u) s0 = w50 * -0.5f;
    else               s0 = 0.0f;

    float s2;
    if (hy == 0u)      s2 = w54 * 0.5f;
    else if (hy == 2u) s2 = w54;
    else               s2 = 0.0f;

    *o0 = s0;
    *o1 = s2;
    *o2 = s0 + w50;
    *o3 = s2 - w54;
}

ACNH_HOT void hle_game_024b8540(Cpu *c) {
    uint64_t x20 = c->x[0];
    if (x20 == 0ull) {
        return;
    }
    uint8_t *m = c->mem;
    uint32_t pane32 = (uint32_t)x20;
    uint32_t x19    = (uint32_t)c->x[1];

    // Step 1: Inlined 0x0292e900(pane) -> {s1, s0, s6, s4}
    float r0, r1, r2, r3;
    q4_0292e900_core(m, pane32, &r0, &r1, &r2, &r3);

    // Step 2: 024b856c..024b85d4 — transform two 2D corners by pane global 3x4 matrix [pane+0x70..+0x9f]
    // Exact ARM64 fmul + fmla + fmla(0, col2, ...) + fadd order -> 0-ULP!
    float a0 = q4_ldf32(m, pane32 + 0x70u);
    float a1 = q4_ldf32(m, pane32 + 0x74u);
    float a2 = q4_ldf32(m, pane32 + 0x78u);
    float a3 = q4_ldf32(m, pane32 + 0x7cu);
    float b0 = q4_ldf32(m, pane32 + 0x80u);
    float b1 = q4_ldf32(m, pane32 + 0x84u);
    float b2 = q4_ldf32(m, pane32 + 0x88u);
    float b3 = q4_ldf32(m, pane32 + 0x8cu);

    float v1_0 = a3 + fmaf(0.0f, a2, fmaf(a1, r3, a0 * r0));
    float v1_1 = b3 + fmaf(0.0f, b2, fmaf(b1, r3, b0 * r0));
    float v0_0 = a3 + fmaf(0.0f, a2, fmaf(a1, r1, a0 * r2));
    float v0_1 = b3 + fmaf(0.0f, b2, fmaf(b1, r1, b0 * r2));

    // Step 3: 024b85d8..024b85f0 — view matrix pointer via 0x024b9920 / 0x024b9940
    uint32_t mgr_slot = (uint32_t)q4_ld64(m, 0x0430ded8u);
    uint64_t mgr      = q4_ld64(m, mgr_slot);
    uint32_t x21;
    if (__builtin_expect(q4_ld8(m, (uint32_t)mgr + 0x4c8u) != 0u, 1)) {
        // Fast path: 0x024b9920 returns mgr+0x4cc; 0x024b9940 returns unused mgr+0x4fc (pure leaf!).
        x21 = (uint32_t)mgr + 0x4ccu;
    } else {
        // Slow path: materialize intermediate [x19] just in case, then call both helpers.
        q4_stf32(m, x19 + 0u,  v1_0);
        q4_stf32(m, x19 + 4u,  v0_1);
        q4_stf32(m, x19 + 8u,  v0_0);
        q4_stf32(m, x19 + 12u, v1_1);
        c->x[0] = mgr;
        t53q_call(c, 0x024b9920ull, 0x024b85e8ull);
        x21 = (uint32_t)c->x[0];
        c->x[0] = mgr;
        t53q_call(c, 0x024b9940ull, 0x024b85f4ull);
    }

    // Step 4: Closed-form 0x029a7520 + 0x029a77e0 + 0x029a6c70 -> 0x029a7800 (rows 0 & 1 of OrthoProj)
    float r_min_x = q4_ldf32(m, 0x0470ddf8u);
    float r_min_y = q4_ldf32(m, 0x0470ddfcu);
    float r_max_x = q4_ldf32(m, 0x0470de00u);
    float r_max_y = q4_ldf32(m, 0x0470de04u);

    float dy      = r_max_y - r_min_y;
    float dx      = r_max_x - r_min_x;
    float p_top   = dy * 0.5f;
    float p_bot   = dy * -0.5f;
    float p_left  = dx * -0.5f;
    float p_right = dx * 0.5f;

    float hx   = (p_right - p_left) * 0.5f;
    float sx   = (p_left + p_right) * -0.5f;
    float q6_0 = 1.0f / hx;
    float q6_3 = sx / hx;

    float hy   = (p_top - p_bot) * 0.5f;
    float sy   = (p_top + p_bot) * -0.5f;
    float q7_1 = 1.0f / hy;
    float q7_3 = sy / hy;

    // Step 5: 024b8660..024b870c — multiply OrthoProj rows 0..1 by view matrix [x21+0..0x2f]
    // Exact ARM64 fmul + fmla + fmla + fadd order -> 0-ULP!
    float v1_m[4], v0_m[4];
    for (uint32_t k = 0u; k < 4u; k++) {
        float m0 = q4_ldf32(m, x21 + 0x00u + (k << 2));
        float m1 = q4_ldf32(m, x21 + 0x10u + (k << 2));
        float m2 = q4_ldf32(m, x21 + 0x20u + (k << 2));
        float t1 = fmaf(m2, 0.0f, fmaf(m1, 0.0f, m0 * q6_0));
        float t0 = fmaf(m2, 0.0f, fmaf(m1, q7_1, m0 * 0.0f));
        v1_m[k]  = ((k == 3u) ? q6_3 : 0.0f) + t1;
        v0_m[k]  = ((k == 3u) ? q7_3 : 0.0f) + t0;
    }

    float s8  = 0.0f;
    float s16 = v1_0;
    float s17 = v0_1;
    float s4  = v0_0;
    float s5  = v1_1;

    float s6_v1 = s8 * v1_m[2];
    float s7_v1 = s8 * v1_m[3];
    float s18_v = s8 * v0_m[2];
    float s0_v0 = s8 * v0_m[3];

    float p0 = s7_v1 + (s6_v1 + (s16 * v1_m[0] + s5  * v1_m[1]));
    float p1 = s0_v0 + (s18_v + (s4  * v0_m[0] + s17 * v0_m[1]));
    float p2 = s7_v1 + (s6_v1 + (s4  * v1_m[0] + s17 * v1_m[1]));
    float p3 = s0_v0 + (s18_v + (s16 * v0_m[0] + s5  * v0_m[1]));

    // Step 6: 024b8714..024b8798 — NDC -> 1280x720 screen space + min/max ordering
    float c640 = q4_ldf32(m, 0x039d62b8u); // 640.0f
    float c360 = q4_ldf32(m, 0x039d5e80u); // 360.0f

    float x_a = ((p0 * c640) + (p1 * s8)) + c640;
    float y_a = ((x_a * s8)  - (p1 * c360)) + c360;
    float x_b = ((p2 * c640) + (p3 * s8)) + c640;
    float y_b = ((x_b * s8)  - (p3 * c360)) + c360;

    int ge_x = ((x_b - x_a) >= 0.0f);
    int ge_y = ((y_a - y_b) >= 0.0f);

    q4_stf32(m, x19 + 0u,  ge_x ? x_a : x_b);
    q4_stf32(m, x19 + 4u,  ge_y ? y_b : y_a);
    q4_stf32(m, x19 + 8u,  ge_x ? x_b : x_a);
    q4_stf32(m, x19 + 12u, ge_y ? y_a : y_b);
}

// ============================================================================
// 2. 0x024b84f0 (20i): COLD recursive tree walker calling hle_game_024b8540
// ============================================================================
static void q4_024b84f0_walk(Cpu *c, uint64_t node) {
    uint8_t *m = c->mem;
    c->x[0] = q4_ld64(m, (uint32_t)node + 0x20u);
    c->x[1] = node + 0x30ull;
    hle_game_024b8540(c);

    c->x[0] = q4_ld64(m, (uint32_t)node + 0x28u);
    c->x[1] = node + 0x40ull;
    hle_game_024b8540(c);

    uint64_t child = q4_ld64(m, (uint32_t)node + 8u);
    while (child != 0ull) {
        uint64_t next = q4_ld64(m, (uint32_t)child + 0x18u);
        q4_024b84f0_walk(c, child);
        child = next;
    }
}

ACNH_HOT void hle_game_024b84f0(Cpu *c) {
    q4_024b84f0_walk(c, c->x[0]);
}

// ============================================================================
// 3 & 4. 0x02914980 (28i) + 0x02913c20 (60i):
//        MultiArcResourceAccessor::GetResource / ArcResourceAccessor::GetResource
//        Inlines path formatting (eliminating SNPrintf 17.6% PC!), 0x02915c30
//        (SARC binary search, unsigned byte hash), and 0x02915bb0 (data offset).
// ============================================================================
ACNH_ALWAYS_INLINE size_t q4_append_cstr_cap(char *dst, size_t pos, size_t max_chars, const char *src) {
    while (*src && pos < max_chars) {
        dst[pos++] = *src++;
    }
    return pos;
}

ACNH_ALWAYS_INLINE int32_t q4_sarc_find_entry_02915c30(const uint8_t *m, uint32_t arc, const char *path) {
    uint64_t sfat_hdr_va = q4_ld64(m, arc + 8u);
    int32_t  count       = (int32_t)q4_ld32(m, arc + 0x20u);
    uint64_t fat         = q4_ld64(m, arc + 0x18u);
    if (__builtin_expect(sfat_hdr_va == 0ull || fat == 0ull || count <= 0, 0)) {
        return -1;
    }
    uint32_t is_le = q4_ld32(m, arc + 0x30u);
    uint32_t key   = q4_ld32(m, (uint32_t)sfat_hdr_va + 8u);
    if (is_le == 0u) {
        key = __builtin_bswap32(key);
    }

    // 02915c60..02915c8c: unsigned byte SARC hash (`add w22, w12, w10, uxtb`)
    uint32_t h = 0u;
    for (const uint8_t *p = (const uint8_t *)path; *p != 0u; p++) {
        h = h * key + (uint32_t)(*p);
    }

    // 02915c90..02915d60: exact binary search
    int32_t mid = count / 2;
    uint32_t raw_h = q4_ld32(m, (uint32_t)(fat + (uint64_t)((int64_t)mid << 4)));
    uint32_t cur_h = (is_le == 0u) ? __builtin_bswap32(raw_h) : raw_h;
    int32_t found  = -1;
    if (cur_h == h) {
        found = mid;
    } else {
        int32_t lo = 0;
        int32_t hi = count;
        for (;;) {
            if (cur_h < h) {
                if (lo == mid) {
                    found = -1;
                    break;
                }
                lo = mid;
            } else {
                if (hi == mid) {
                    found = -1;
                    break;
                }
                hi = mid;
            }
            int32_t sum = lo + hi;
            mid = (sum < 0 ? sum + 1 : sum) >> 1;
            raw_h = q4_ld32(m, (uint32_t)(fat + (uint64_t)((int64_t)mid << 4)));
            cur_h = (is_le == 0u) ? __builtin_bswap32(raw_h) : raw_h;
            if (cur_h == h) {
                found = mid;
                break;
            }
        }
    }

    if (found == -1) {
        return -1;
    }

    uint32_t attr = q4_ld32(m, (uint32_t)(fat + (uint64_t)((int64_t)found << 4) + 4ull));
    if (is_le == 0u) {
        attr = __builtin_bswap32(attr);
    }
    if (attr == 0u) {
        return found;
    }

    uint32_t col   = attr >> 24;
    int32_t  w21   = (found + 1) - (int32_t)col;
    if (w21 >= count) {
        return w21;
    }
    int64_t  idx64 = (int64_t)(found - (int32_t)col) + 1;
    uint64_t str_base  = q4_ld64(m, arc + 0x10u);
    uint64_t data_base = q4_ld64(m, arc + 0x28u);

    while (idx64 < (int64_t)count) {
        uint32_t ent = (uint32_t)(fat + (uint64_t)(idx64 << 4));
        uint32_t eh  = q4_ld32(m, ent);
        if (is_le == 0u) {
            eh = __builtin_bswap32(eh);
        }
        if (eh != h) {
            return -1;
        }
        uint32_t ea_raw = q4_ld32(m, ent + 4u);
        uint32_t name_off_w = (is_le == 0u)
                                  ? __builtin_bswap32(ea_raw & 0xffffff00u)
                                  : (ea_raw & 0x00ffffffu);
        if (str_base + (uint64_t)name_off_w > data_base) {
            return -1;
        }
        uint32_t name_off_b = name_off_w << 2;
        const char *cand = (const char *)(m + (uint32_t)(str_base + (uint64_t)name_off_b));
        if (strcmp(path, cand) == 0) {
            return (int32_t)idx64;
        }
        idx64++;
        w21++;
    }
    return w21;
}

static uint64_t q4_02913c20_core(uint8_t *m, uint64_t acc, uint64_t root_path,
                                 uint32_t res_type, uint64_t name_va, uint64_t out_size_va) {
    char fourcc[5];
    fourcc[0] = (char)((res_type >> 24) & 0xffu);
    fourcc[1] = (char)((res_type >> 16) & 0xffu);
    fourcc[2] = (char)((res_type >> 8)  & 0xffu);
    fourcc[3] = (char)(res_type & 0xffu);
    fourcc[4] = '\0';

    // Exact SNPrintf(buf, 0xff, ...) -> max 254 chars + NUL
    char path[256];
    const size_t max_chars = 254u;
    size_t pos = 0u;
    const char *root_s = (const char *)(m + (uint32_t)root_path);
    const char *name_s = (const char *)(m + (uint32_t)name_va);
    if (root_s[0] == '.' && root_s[1] == '\0') {
        pos = q4_append_cstr_cap(path, pos, max_chars, fourcc);
        if (pos < max_chars) path[pos++] = '/';
        pos = q4_append_cstr_cap(path, pos, max_chars, name_s);
    } else {
        pos = q4_append_cstr_cap(path, pos, max_chars, root_s);
        if (pos < max_chars) path[pos++] = '/';
        pos = q4_append_cstr_cap(path, pos, max_chars, fourcc);
        if (pos < max_chars) path[pos++] = '/';
        pos = q4_append_cstr_cap(path, pos, max_chars, name_s);
    }
    path[pos] = '\0';

    uint32_t arc = (uint32_t)(acc + 8ull);
    int32_t entry_id = q4_sarc_find_entry_02915c30(m, arc, path);
    if (entry_id == -1) {
        return 0ull;
    }

    // Inlined 0x02915bb0(arc, &info, entry_id)
    int32_t count = (int32_t)q4_ld32(m, arc + 0x20u);
    if (entry_id < 0 || entry_id >= count) {
        if (out_size_va != 0ull) {
            // Note: on 0x02915bb0 returning NULL without writing [sp], [sp+4] was 0 (`str xzr, [sp]`)!
            q4_st64(m, (uint32_t)out_size_va, 0ull);
        }
        return 0ull;
    }
    uint64_t fat   = q4_ld64(m, arc + 0x18u);
    uint32_t is_le = q4_ld32(m, arc + 0x30u);
    uint32_t ent   = (uint32_t)(fat + (uint64_t)((int64_t)entry_id << 4));
    uint32_t st    = q4_ld32(m, ent + 8u);
    uint32_t ed    = q4_ld32(m, ent + 12u);
    if (is_le == 0u) {
        st = __builtin_bswap32(st);
        ed = __builtin_bswap32(ed);
    }
    if (ed < st) {
        if (out_size_va != 0ull) {
            q4_st64(m, (uint32_t)out_size_va, 0ull);
        }
        return 0ull;
    }
    uint32_t fsz = ed - st;
    if (out_size_va != 0ull) {
        q4_st64(m, (uint32_t)out_size_va, (uint64_t)(int64_t)(int32_t)fsz);
    }
    uint64_t data_base = q4_ld64(m, arc + 0x28u);
    return data_base + (uint64_t)st;
}

ACNH_HOT void hle_game_02913c20(Cpu *c) {
    c->x[0] = q4_02913c20_core(c->mem, c->x[0], c->x[1], (uint32_t)c->x[2], c->x[3], c->x[4]);
}

ACNH_HOT void hle_game_02914980(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x0  = c->x[0];
    uint64_t x21 = c->x[1];          // out_size_ptr
    uint32_t w20 = (uint32_t)c->x[2]; // res_type
    uint64_t x19 = c->x[3];          // name

    uint64_t sent = x0 + 8ull;
    uint64_t node = q4_ld64(m, (uint32_t)x0 + 0x10u);
    while (node != sent) {
        uint64_t acc = q4_ld64(m, (uint32_t)node + 0x10u);
        uint64_t res = q4_02913c20_core(m, acc, acc + 0x40ull, w20, x19, x21);
        if (res != 0ull) {
            c->x[0] = res;
            return;
        }
        node = q4_ld64(m, (uint32_t)node + 8u);
    }
    c->x[0] = 0ull;
}

// ============================================================================
// 5 & 6. 0x02ab4090 (16i, Layer3D::preStep) + 0x029c36d0 (4i, 1-store callee)
// ============================================================================
ACNH_HOT void hle_game_029c36d0(Cpu *c) {
    q4_st8(c->mem, (uint32_t)c->x[0] + 0x101u, (uint8_t)c->x[1]);
}

ACNH_HOT void hle_game_02ab4090(Cpu *c) {
    uint8_t *m    = c->mem;
    uint64_t self = c->x[0];
    uint64_t arg1 = c->x[1];
    uint64_t ctx  = q4_ld64(m, (uint32_t)arg1 + 0x50u);
    uint64_t vtbl = q4_ld64(m, (uint32_t)self);
    uint64_t vfn  = q4_ld64(m, (uint32_t)vtbl + 0x78u);

    c->x[0] = self;
    c->x[1] = (uint64_t)q4_ld32(m, (uint32_t)arg1);
    if (__builtin_expect(vfn != 0x010019c0ull && vfn != 0x02da5e60ull && vfn != 0x02da5e70ull, 1)) {
        t53q_call(c, vfn, 0x02ab40b0ull);
    }
    // Inlined tail-call 0x029c36d0(ctx, 0, 0)
    q4_st8(m, (uint32_t)ctx + 0x101u, 0u);
    c->x[0] = ctx;
    c->x[1] = 0ull;
    c->x[2] = 0ull;
}

// ============================================================================
// 7. 0x02ad8280 (52i): gsys::ModelUnit::calc (0.7-1.3% PC Island)
// ============================================================================
ACNH_HOT void hle_game_02ad8280(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint64_t x20 = c->x[1];
    uint32_t w2  = (uint32_t)c->x[2];
    uint32_t u19 = (uint32_t)x19;
    uint32_t u20 = (uint32_t)x20;

    if ((w2 & 0x10u) != 0u) {
        uint8_t  b2e5 = q4_ld8(m, u19 + 0x2e5u);
        uint32_t w10  = (uint32_t)q4_ld8(m, u19 + 0x2e2u);
        uint32_t w8   = (uint32_t)(b2e5 & 3u) + 1u;
        uint32_t rem  = (w10 != 0u) ? (w8 % w10) : w8; // ARM64 udiv returns 0 on div-by-zero
        q4_st8(m, u19 + 0x2e5u, (uint8_t)((b2e5 & 0xfcu) | (rem & 0xffu)));

        uint8_t f = q4_ld8(m, u20 + 0x55e0u);
        uint8_t out_b;
        if ((f & 2u) != 0u) {
            out_b = (uint8_t)(rem & 3u);
        } else {
            uint8_t b2e4 = q4_ld8(m, u19 + 0x2e4u);
            out_b = (b2e4 != 0xffu) ? b2e4 : (uint8_t)(rem & 3u);
        }
        q4_st8(m, u19 + 0x2e3u, out_b);
    }

    uint64_t p10 = q4_ld64(m, u19 + 0x10u);
    if (p10 != 0ull) {
        c->x[0] = p10;
        c->x[1] = (uint64_t)((q4_ld8(m, u19 + 0x2e0u) >> 4) & 1u);
        t53q_call(c, 0x02b35af0ull, 0x02ad82f0ull);
    }

    uint64_t vtbl = q4_ld64(m, u19);
    uint64_t vfn  = q4_ld64(m, (uint32_t)vtbl + 0x260u);
    if (__builtin_expect(vfn != 0x010019c0ull && vfn != 0x02da5e60ull && vfn != 0x02da5e70ull, 1)) {
        c->x[0] = x19;
        t53q_call(c, vfn, 0x02ad8300ull);
    }

    uint8_t b2e0 = q4_ld8(m, u19 + 0x2e0u);
    q4_st8(m, u19 + 0x2e0u, (uint8_t)(b2e0 & 0xefu));

    uint64_t p178 = q4_ld64(m, u19 + 0x178u);
    if (p178 != 0ull) {
        c->x[0] = p178;
        c->x[1] = x19;
        q4_v_setf32(&c->v[0], q4_ldf32(m, u20 + 0x5604u));
        t53q_call(c, 0x02ac0ca0ull, 0x02ad8324ull);

        uint64_t p178_2 = q4_ld64(m, u19 + 0x178u);
        if ((int32_t)q4_ld32(m, (uint32_t)p178_2 + 0x10u) >= 1) {
            q4_st8(m, u19 + 0x2e0u, (uint8_t)(q4_ld8(m, u19 + 0x2e0u) | 0x20u));
        }
    }
}

// ============================================================================
// 8. 0x01494960 (260i): FieldObjEntry::updateTransformMatrix (0.6-1.1% self)
// ============================================================================
ACNH_HOT void hle_game_01494960(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t u19 = (uint32_t)x19;
    uint32_t kind = q4_ld32(m, u19 + 0xc4u);
    if (kind > 3u) {
        return;
    }

    const float c_ang = q4_ldf32(m, 0x039d63ccu); // 2*pi / 2^32
    float ang_case2 = 0.0f;

    if (kind == 0u) {
        uint64_t flags = q4_ld64(m, u19 + 0xd0u);
        if ((flags & (1ull << 24)) != 0ull) {
            // 01494b08: Y-rotation from [x19 + 0x9c]
            float ang = (float)q4_ld32(m, u19 + 0x9cu) * c_ang;
            float s9  = t53q_sinf(c, ang, 0x01494b24ull);
            float s0  = t53q_cosf(c, ang, 0x01494b30ull);
            float z   = 0.0f;
            float s2  = s9 * z;
            float s4  = s0 * z;
            float s5  = s9 + z;
            float s1  = (s2 * z) + 1.0f;
            float s6  = q4_fneg_s(s9);
            uint32_t px = q4_ld32(m, u19 + 0x80u);
            uint32_t py = q4_ld32(m, u19 + 0x84u);
            uint32_t pz = q4_ld32(m, u19 + 0x88u);

            q4_stf32(m, u19 + 0x08u, s0);
            q4_stf32(m, u19 + 0x0cu, s2);
            q4_stf32(m, u19 + 0x10u, s5);
            q4_st32 (m, u19 + 0x14u, px);
            q4_stf32(m, u19 + 0x18u, s4);
            q4_stf32(m, u19 + 0x1cu, s1);
            q4_stf32(m, u19 + 0x20u, s2);
            q4_st32 (m, u19 + 0x24u, py);
            q4_stf32(m, u19 + 0x28u, s6);
            q4_stf32(m, u19 + 0x2cu, s4);
            q4_stf32(m, u19 + 0x30u, s0);
            q4_st32 (m, u19 + 0x34u, pz);
            return;
        }
        uint32_t sub = q4_ld32(m, u19 + 0xc8u);
        if (sub == 0x11u) {
            goto identity_case;
        }
        if ((flags & (1ull << 12)) != 0ull) {
            uint8_t bdf = q4_ld8(m, u19 + 0xdfu);
            if (bdf != 0xffu) {
                uint32_t px = q4_ld32(m, u19 + 0x80u);
                uint32_t py = q4_ld32(m, u19 + 0x84u);
                if (bdf != 0u) {
                    // 01494ba8..01494c08
                    q4_st64(m, u19 + 0x08u, 0xbe9f5d503e2a5bc4ull);
                    q4_st32(m, u19 + 0x10u, 0x3f6f86bdu);
                    q4_st32(m, u19 + 0x14u, px);
                    q4_st32(m, u19 + 0x18u, 0x3f1ef255u);
                    q4_st64(m, u19 + 0x1cu, 0x3e1553bc3f452d05ull);
                    q4_st32(m, u19 + 0x24u, py);
                    q4_st32(m, u19 + 0x28u, 0xbf441b7du);
                    q4_st64(m, u19 + 0x2cu, 0x3ea48dbc3f0e81f4ull);
                } else {
                    // 01494d08..01494d68
                    q4_st64(m, u19 + 0x08u, 0xbda2516c3f7e0e2full);
                    q4_st32(m, u19 + 0x10u, 0x3dc0b229u);
                    q4_st32(m, u19 + 0x14u, px);
                    q4_st32(m, u19 + 0x18u, 0x3db1d0d3u);
                    q4_st64(m, u19 + 0x1cu, 0xbda2516c3f7e3992ull);
                    q4_st32(m, u19 + 0x24u, py);
                    q4_st32(m, u19 + 0x28u, 0xbdb27eb5u);
                    q4_st64(m, u19 + 0x2cu, 0x3f7e0e2f3db1d0d3ull);
                }
                q4_st32(m, u19 + 0x34u, q4_ld32(m, u19 + 0x88u));
                return;
            }
        }
        // 01494c0c
        uint32_t g_ang_ptr = (uint32_t)q4_ld64(m, 0x042d73f0u);
        uint32_t w9_ang    = q4_ld32(m, u19 + 0x98u);
        uint32_t w10_ref   = q4_ld32(m, g_ang_ptr);
        if (w9_ang != w10_ref) {
            // 01494d00 -> 014949e4 (case 2 Y-rotation using w9_ang!)
            ang_case2 = (float)w9_ang * c_ang;
            goto rot_y_case2;
        }
        uint32_t w0_9c = q4_ld32(m, u19 + 0x9cu);
        if (w0_9c == w9_ang) {
            goto identity_case;
        }
        if ((flags & (1ull << 8)) == 0ull) {
            q4_v_setf32(&c->v[0], q4_ldf32(m, 0x039d5e88u));
            c->x[0] = x19 + 0x9cull;
            c->x[1] = 0ull;
            c->x[2] = 0x7fffffffull;
            c->x[3] = 0ull;
            t53q_call_hle(c, hle_game_0101c9d0, 0x0101c9d0ull, 0x01494c54ull);
            w0_9c = q4_ld32(m, u19 + 0x9cu);
        }
        float s8_px  = q4_ldf32(m, u19 + 0x80u);
        float s9_py  = q4_ldf32(m, u19 + 0x84u);
        uint32_t w20 = q4_ld32(m, u19 + 0x88u);

        c->x[0] = (uint64_t)w0_9c;
        t53q_call_hle(c, hle_game_0101c3a0, 0x0101c3a0ull, 0x01494c64ull);
        float cos_i = q4_v_getf32(&c->v[0]);
        float s11   = s9_py + ((1.0f - cos_i) * 3.75f);

        c->x[0] = (uint64_t)q4_ld32(m, u19 + 0x9cu);
        t53q_call_hle(c, hle_game_0101c360, 0x0101c360ull, 0x01494c80ull);
        float sin_i = q4_v_getf32(&c->v[0]);
        float s10   = s8_px + (sin_i * 3.75f);

        float ang_z = (float)q4_ld32(m, u19 + 0x9cu) * c_ang;
        float s9    = t53q_sinf(c, ang_z, 0x01494ca4ull);
        float s0    = t53q_cosf(c, ang_z, 0x01494cb0ull);
        float z     = 0.0f;
        float s2    = s9 * z;
        float s1_t  = s0 * z;
        float r_1c  = s2 + s0;
        float r_0c  = s1_t - s9;
        float r_10  = s2 + s1_t;
        float r_20  = s2 - s1_t;

        q4_stf32(m, u19 + 0x08u, s0);
        q4_stf32(m, u19 + 0x0cu, r_0c);
        q4_stf32(m, u19 + 0x10u, r_10);
        q4_stf32(m, u19 + 0x14u, s10);
        q4_stf32(m, u19 + 0x18u, s9);
        q4_stf32(m, u19 + 0x1cu, r_1c);
        q4_stf32(m, u19 + 0x20u, r_20);
        q4_stf32(m, u19 + 0x24u, s11);
        q4_st32 (m, u19 + 0x28u, 0x80000000u);
        q4_st64 (m, u19 + 0x2cu, 0x3f80000000000000ull);
        q4_st32 (m, u19 + 0x34u, w20);
        return;
    }

    if (kind == 1u) {
identity_case:;
        uint32_t px = q4_ld32(m, u19 + 0x80u);
        uint32_t py = q4_ld32(m, u19 + 0x84u);
        uint32_t pz = q4_ld32(m, u19 + 0x88u);
        q4_st64(m, u19 + 0x08u, 0x000000003f800000ull);
        q4_st32(m, u19 + 0x10u, 0u);
        q4_st32(m, u19 + 0x14u, px);
        q4_st64(m, u19 + 0x18u, 0x3f80000000000000ull);
        q4_st32(m, u19 + 0x20u, 0u);
        q4_st32(m, u19 + 0x24u, py);
        q4_st64(m, u19 + 0x28u, 0ull);
        q4_st32(m, u19 + 0x30u, 0x3f800000u);
        q4_st32(m, u19 + 0x34u, pz);
        return;
    }

    if (kind == 2u) {
        ang_case2 = (float)q4_ld32(m, u19 + 0x98u) * c_ang;
rot_y_case2:;
        float s9 = t53q_sinf(c, ang_case2, 0x014949f8ull);
        float s0 = t53q_cosf(c, ang_case2, 0x01494a04ull);
        float z  = 0.0f;
        float s2 = s9 * z;
        float s3 = q4_fneg_s(s9);
        float s4 = s0 * z;
        float s3_m = s2 * z;
        float s1_a = s9 + z;
        float s1_b = s3_m + 1.0f;
        uint32_t px = q4_ld32(m, u19 + 0x80u);
        uint32_t py = q4_ld32(m, u19 + 0x84u);
        uint32_t pz = q4_ld32(m, u19 + 0x88u);

        q4_stf32(m, u19 + 0x08u, s0);
        q4_stf32(m, u19 + 0x0cu, s2);
        q4_stf32(m, u19 + 0x10u, s1_a);
        q4_st32 (m, u19 + 0x14u, px);
        q4_stf32(m, u19 + 0x18u, s4);
        q4_stf32(m, u19 + 0x1cu, s1_b);
        q4_stf32(m, u19 + 0x20u, s2);
        q4_st32 (m, u19 + 0x24u, py);
        q4_stf32(m, u19 + 0x28u, s3);
        q4_stf32(m, u19 + 0x2cu, s4);
        q4_stf32(m, u19 + 0x30u, s0);
        q4_st32 (m, u19 + 0x34u, pz);
        return;
    }

    // kind == 3u: 01494a4c..01494b04
    {
        float ang8 = (float)q4_ld32(m, u19 + 0x98u) * c_ang;
        float ang9 = (float)q4_ld32(m, u19 + 0xa0u) * c_ang;
        float s10  = t53q_sinf(c, ang8, 0x01494a74ull);
        float s11  = t53q_sinf(c, ang9, 0x01494a80ull);
        float s8   = t53q_cosf(c, ang8, 0x01494a8cull);
        float s0   = t53q_cosf(c, ang9, 0x01494a98ull);
        float z    = 0.0f;

        float r_28 = q4_fneg_s(s10);
        float r_08 = s8 * s0;
        float r_18 = s11 * s8;
        float r_2c = s8 * z;
        float s2_t = s10 * s0;
        float s6_t = s0 * z;
        float s3_a = s11 * z;
        float r_10 = s3_a + s2_t;
        float s3_b = s10 * z;
        float r_20 = (s10 * s11) - s6_t;
        float r_0c = (s3_b * s0) - s11;
        float r_1c = (s3_b * s11) + s0;

        uint32_t px = q4_ld32(m, u19 + 0x80u);
        uint32_t py = q4_ld32(m, u19 + 0x84u);
        uint32_t pz = q4_ld32(m, u19 + 0x88u);

        q4_stf32(m, u19 + 0x08u, r_08);
        q4_stf32(m, u19 + 0x0cu, r_0c);
        q4_stf32(m, u19 + 0x10u, r_10);
        q4_st32 (m, u19 + 0x14u, px);
        q4_stf32(m, u19 + 0x18u, r_18);
        q4_stf32(m, u19 + 0x1cu, r_1c);
        q4_stf32(m, u19 + 0x20u, r_20);
        q4_st32 (m, u19 + 0x24u, py);
        q4_stf32(m, u19 + 0x28u, r_28);
        q4_stf32(m, u19 + 0x2cu, r_2c);
        q4_stf32(m, u19 + 0x30u, s8);
        q4_st32 (m, u19 + 0x34u, pz);
    }
}

// ============================================================================
// 9. 0x014aa070 (188i): FieldObjSubMgr 3-angle candidate grid probe
// ============================================================================
ACNH_HOT void hle_game_014aa070(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0xf0ull);
    c->sp = (uint64_t)sp32;

    uint64_t x20 = c->x[0];
    uint32_t u19 = (uint32_t)c->x[1];

    uint32_t ang_offs[3];
    ang_offs[0] = q4_ld32(m, (uint32_t)q4_ld64(m, 0x042d1430u));
    ang_offs[1] = 0x15555560u;
    ang_offs[2] = 0xeaaaaaa0u;

    uint32_t x26 = (uint32_t)q4_ld64(m, 0x042d1428u);
    float    s8  = 0.0f;
    float    s9  = q4_ldf32(m, 0x039d5c7cu);
    float    s10 = 5.0f;
    uint64_t x28 = q4_ld64(m, 0x042e2268u) + 0x10ull;

    uint32_t dedup_x[3], dedup_y[3];
    int32_t  w25 = 0;
    uint32_t w23 = 0u;

    for (uint32_t iter = 0u; iter < 3u; iter++) {
        uint32_t w8 = ang_offs[iter] + q4_ld32(m, u19 + 0x2b4u);
        uint32_t w9 = w8 & 0x00ffffffu;
        uint32_t hi = w8 >> 24;
        uint32_t tbl_ent = x26 + (hi << 4);

        float t_s2  = q4_ldf32(m, x26 + 0u);
        float t_s3  = q4_ldf32(m, x26 + 4u) * s8;
        float t_s4  = q4_ldf32(m, x26 + 8u);
        float t_s20 = q4_ldf32(m, x26 + 12u) * s8;

        float s6_raw = (float)w9 * s9;
        float s2 = t_s2 + t_s3;
        float s3 = t_s4 + t_s20;

        float e0 = q4_ldf32(m, tbl_ent + 0u);
        float e1 = q4_ldf32(m, tbl_ent + 4u);
        float e2 = q4_ldf32(m, tbl_ent + 8u);
        float e3 = q4_ldf32(m, tbl_ent + 12u);

        float s4  = s3 * s3;
        float s5  = s2 * s3;
        float s7  = e0 + (s6_raw * e1);
        float s6  = e2 + (s6_raw * e3);

        float s16_a = s2 * s7;
        float s17   = s3 * s6;
        float s6_b  = s2 * s6;
        float s3_a  = s3 * s16_a;
        float s18   = s2 * s16_a;
        float s2_a  = s2 * s2;
        float s19   = s4 * s7;
        float s16_b = s5 * s7;
        float s7_a  = s7 * s8;

        float s2_b  = s2_a + s19;
        float s3_b  = s3_a - s5;
        float s4_b  = s4 + s18;
        float s16_c = s16_b - s5;

        float s19_b = s17 * s8;
        float s6_c  = s6_b * s8;
        float s7_b  = s6_c - s7_a;
        float s4_c  = s4_b * s8;
        float s3_c  = s3_b * s8;

        float s2_c  = s2_b * s10;
        float s21   = s16_c * s10;
        float s3_d  = s19_b + s3_c;
        float s4_d  = s6_c + s4_c;

        float s17_b = s17 * s10;
        float s7_c  = s17_b + s7_b;
        float s2_d  = s2_c + s3_d;
        float s3_e  = s21 + s4_d;

        float px = q4_ldf32(m, u19 + 0x278u) + s2_d;
        float py = q4_ldf32(m, u19 + 0x27cu) + s3_e;
        float pz = q4_ldf32(m, u19 + 0x280u) + s7_c;

        q4_stf32(m, sp32 + 0x60u, px);
        q4_stf32(m, sp32 + 0x64u, py);
        q4_stf32(m, sp32 + 0x68u, pz);

        c->x[0] = (uint64_t)(sp32 + 0x10u);
        c->x[1] = (uint64_t)(sp32 + 0x60u);
        t53q_call_hle(c, hle_game_0152b280, 0x0152b280ull, 0x014aa20cull);

        q4_st64(m, sp32 + 0x10u, x28);
        c->x[0] = (uint64_t)(sp32 + 0x10u);
        t53q_call(c, 0x014bb640ull, 0x014aa218ull);

        bool dup = false;
        if (w25 >= 1) {
            uint32_t ux = q4_ld32(m, sp32 + 0x18u);
            uint32_t uy = q4_ld32(m, sp32 + 0x1cu);
            for (int32_t k = 0; k < w25; k++) {
                if (dedup_x[k] == ux && dedup_y[k] == uy) {
                    dup = true;
                    break;
                }
            }
        }
        if (!dup) {
            c->x[0] = (uint64_t)sp32;
            c->x[1] = (uint64_t)(sp32 + 0x10u);
            t53q_call_hle(c, hle_game_0152b3a0, 0x0152b3a0ull, 0x014aa2d0ull);

            c->x[0] = x20;
            c->x[1] = (uint64_t)sp32;
            c->x[2] = 1ull;
            t53q_call(c, 0x0149e070ull, 0x014aa2e0ull);
            if (((uint32_t)c->x[0] & 1u) != 0u) {
                // Inlined 0x0152b400 (8i copy of +8/+0xc)
                dedup_x[w25] = q4_ld32(m, sp32 + 0x18u);
                dedup_y[w25] = q4_ld32(m, sp32 + 0x1cu);
                w25++;
                w23 = 1u;
            }
        }
    }

    c->x[0] = (uint64_t)(w23 & 1u);
    c->sp = saved_sp;
}

// ============================================================================
// 10. 0x02f20c50 (12i): AS kernel u16 vtable getter in P0 (0.6-0.9% self)
// ============================================================================
ACNH_HOT void hle_game_02f20c50(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t obj = q4_ld64(m, (uint32_t)c->x[0] + 0xd0u);
    uint64_t vt  = q4_ld64(m, (uint32_t)obj);
    uint64_t vfn = q4_ld64(m, (uint32_t)vt + 0x48u);
    c->x[0] = obj;
    t53q_call(c, vfn, 0x02f20c68ull);
    c->x[0] = (uint64_t)((uint32_t)c->x[0] & 0xffffu);
}

// ============================================================================
// 11. 0x02ade3e0 (224i): gsys light/env param setup (0.7-1.5% self)
// ============================================================================
ACNH_HOT void hle_game_02ade3e0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x20 = c->x[0];
    uint32_t u20 = (uint32_t)x20;
    uint32_t w19 = (uint32_t)c->x[1];

    q4_st8(m, u20 + 0xau, 0u);
    q4_st64(m, u20 + 0x320u, 0ull);
    q4_st64(m, u20 + 0x318u, 0ull);

    uint32_t x9_slot = (uint32_t)q4_ld64(m, 0x042d1b78u);
    for (uint32_t i = 0u; i < 0x2bu; i++) {
        uint64_t base_tbl = q4_ld64(m, x9_slot);
        int64_t  idx      = (int64_t)(int32_t)q4_ld32(m, 0x03a83930u + (i << 2));
        uint64_t val      = q4_ld64(m, (uint32_t)(base_tbl + ((uint64_t)idx << 3) + 8ull));
        q4_st64(m, u20 + 0x20u + (i << 3), val);
    }

    // Contiguous zero-fills: [x20+0x178..+0x2cf] (0x158 bytes) & [x20+0x328..+0x343] (0x1c bytes)
    memset(m + u20 + 0x178u, 0, 0x158u);
    memset(m + u20 + 0x328u, 0, 0x1cu);
    q4_st8(m, u20 + 0xdu, 0xffu);

    if (w19 == 0xffffffffu) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0xb0ull);
    c->sp = (uint64_t)sp32;

    uint32_t mode = (uint32_t)(q4_ld8(m, u20 + 8u) & 3u);
    q4_stf32(m, sp32 + 0x40u, (mode == 0u) ? 1.0f : 0.0f);
    q4_stf32(m, sp32 + 0x44u, (mode == 1u) ? 1.0f : 0.0f);
    q4_stf32(m, sp32 + 0x48u, (mode == 2u) ? 1.0f : 0.0f);
    q4_stf32(m, sp32 + 0x4cu, (mode == 3u) ? 1.0f : 0.0f);

    uint32_t cnt1 = q4_ld32(m, u20 + 0x10u);
    if (cnt1 != 0u) {
        uint8_t row0[16], row1[16], row2[16];
        memcpy(row0, m + 0x039d5680u, 16);
        memcpy(row1, m + 0x039d59a0u, 16);
        memcpy(row2, m + 0x039d50f0u, 16);

        uint64_t arr1 = q4_ld64(m, u20 + 0x18u);
        uint32_t w26  = w19 & 0xffu;
        for (uint32_t i = 0u; i < cnt1; i++) {
            uint64_t x28 = arr1 + (uint64_t)i * 0x410ull;
            uint32_t u28 = (uint32_t)x28;
            uint32_t w23 = w26 * (uint32_t)q4_ld16(m, u28 + 0x3cau);

            memcpy(m + u28 + 0x00u, row0, 16);
            memcpy(m + u28 + 0x10u, row1, 16);
            memcpy(m + u28 + 0x20u, row2, 16);
            memcpy(m + u28 + 0x30u, row0, 16);
            memcpy(m + u28 + 0x40u, row1, 16);
            memcpy(m + u28 + 0x50u, row2, 16);

            q4_st8(m, u28 + 0x409u, 0u);
            q4_st8(m, u28 + 0x3c9u, (uint8_t)w19);

            uint64_t x22 = x28 + 0x390ull;
            uint32_t w21 = q4_ld32(m, u28 + 0x3c0u);

            uint64_t vfn = q4_ld64(m, (uint32_t)q4_ld64(m, u28 + 0x390u) + 0x20u);
            c->x[0] = x22;
            t53q_call(c, vfn, 0x02ade5acull);
            w21 = (w21 + (uint32_t)c->x[0]) - 1u;

            vfn = q4_ld64(m, (uint32_t)q4_ld64(m, u28 + 0x390u) + 0x20u);
            c->x[0] = x22;
            t53q_call(c, vfn, 0x02ade5c4ull);
            uint32_t align_mask = 0u - (uint32_t)c->x[0];
            uint32_t aligned    = w21 & align_mask;
            uint32_t off        = w23 * aligned + q4_ld32(m, u28 + 0x3a8u);

            uint64_t buf = q4_ld64(m, u28 + 0x3b0u);
            if (buf != 0ull) {
                uint64_t fn_map = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042e7060u));
                c->x[0] = buf;
                t53q_call(c, fn_map, 0x02ade5ecull);
                buf = c->x[0];
            }
            q4_st64(m, u28 + 0x3a0u, buf + (uint64_t)off);

            q4_st32(m, sp32 + 0x30u, (uint32_t)q4_ld8(m, u20 + 8u));
            q4_st64(m, sp32 + 0x34u, 0ull);
            q4_st32(m, sp32 + 0x3cu, 0u);

            uint64_t x23 = q4_ld64(m, u28 + 0x3a0u);
            vfn = q4_ld64(m, (uint32_t)q4_ld64(m, u28 + 0x390u) + 0x20u);
            c->x[0] = x22;
            t53q_call(c, vfn, 0x02ade618ull);

            vfn = q4_ld64(m, (uint32_t)q4_ld64(m, u28 + 0x390u) + 0x20u);
            c->x[0] = x22;
            t53q_call(c, vfn, 0x02ade628ull);

            c->x[0] = x22;
            c->x[1] = x23;
            c->x[2] = 0x17ull;
            c->x[3] = (uint64_t)(sp32 + 0x30u);
            c->x[4] = 0ull;
            c->x[5] = 1ull;
            t53q_call_hle(c, hle_game_029daa30, 0x029daa30ull, 0x02ade644ull);

            x23 = q4_ld64(m, u28 + 0x3a0u);
            vfn = q4_ld64(m, (uint32_t)q4_ld64(m, u28 + 0x390u) + 0x20u);
            c->x[0] = x22;
            t53q_call(c, vfn, 0x02ade658ull);

            vfn = q4_ld64(m, (uint32_t)q4_ld64(m, u28 + 0x390u) + 0x20u);
            c->x[0] = x22;
            t53q_call(c, vfn, 0x02ade668ull);

            c->x[0] = x22;
            c->x[1] = x23;
            c->x[2] = 0x18ull;
            c->x[3] = (uint64_t)(sp32 + 0x40u);
            c->x[4] = 0ull;
            c->x[5] = 1ull;
            t53q_call_hle(c, hle_game_029daa30, 0x029daa30ull, 0x02ade684ull);
        }
    }

    uint32_t cnt2 = q4_ld32(m, u20 + 0x388u);
    if (cnt2 != 0u) {
        uint64_t arr2 = q4_ld64(m, u20 + 0x390u);
        uint32_t w23  = w19 & 0xffu;
        for (uint32_t i = 0u; i < cnt2; i++) {
            uint64_t elem = arr2 + (uint64_t)i * 0xb8ull;
            uint32_t uel  = (uint32_t)elem;
            uint32_t w28  = w23 * (uint32_t)q4_ld16(m, uel + 0x3au);

            q4_st8(m, uel + 0xb0u, 1u);
            q4_st64(m, uel + 0x78u, 0x00000000ffffffffull); // ARM64 `mov w26, #-1; str x26` -> upper32=0!
            q4_st8(m, uel + 0x39u, (uint8_t)w19);

            uint32_t w27 = q4_ld32(m, uel + 0x30u);
            uint64_t vfn = q4_ld64(m, (uint32_t)q4_ld64(m, uel) + 0x20u);
            c->x[0] = elem;
            t53q_call(c, vfn, 0x02ade6e0ull);
            w27 = (w27 + (uint32_t)c->x[0]) - 1u;

            vfn = q4_ld64(m, (uint32_t)q4_ld64(m, uel) + 0x20u);
            c->x[0] = elem;
            t53q_call(c, vfn, 0x02ade6f8ull);
            uint32_t align_mask = 0u - (uint32_t)c->x[0];
            uint32_t aligned    = w27 & align_mask;
            uint32_t off        = w28 * aligned + q4_ld32(m, uel + 0x18u);

            uint64_t buf = q4_ld64(m, uel + 0x20u);
            if (buf != 0ull) {
                uint64_t fn_map = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042e7060u));
                c->x[0] = buf;
                t53q_call(c, fn_map, 0x02ade720ull);
                buf = c->x[0];
            }
            q4_st64(m, uel + 0x10u, buf + (uint64_t)off);
        }
    }

    c->sp = saved_sp;
}

// ============================================================================
// 12. 0x02b26150 (248i): DepthShadow dispatcher (3.5% incl Island / 3.3% Flyover)
//     Preserves exact ret_lr = 0x02b264e8ull on 0x02aa1200 for acnh_perf_hooks.c!
// ============================================================================
ACNH_HOT void hle_game_02b26150(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0xa0ull);
    c->sp = (uint64_t)sp32;

    uint64_t x21    = c->x[0];
    uint64_t arg1   = c->x[1];
    uint64_t x19    = c->x[2];
    uint32_t u21    = (uint32_t)x21;
    uint32_t u19    = (uint32_t)x19;
    uint64_t sp10_v = q4_ld64(m, u19 + 0x3e8u);
    uint64_t sp08_v = q4_ld64(m, u19 + 0x3d8u);

    uint64_t cfg = q4_ld64(m, u21 + 8u);
    if (q4_ld8(m, (uint32_t)cfg + 0x4f0u) != 0u) {
        int32_t w_i = (int32_t)q4_ld32(m, (uint32_t)cfg + 0x1680u);
        int32_t h_i = (int32_t)q4_ld32(m, (uint32_t)cfg + 0x16a0u);

        uint32_t cid = t53q_get_sead_core_id(c, 0x02b261b4ull, 0x02b261c4ull);
        int64_t  cid_s = (int64_t)(int32_t)cid;
        uint64_t arr   = q4_ld64(m, u21 + 0x7b0u);
        uint32_t cap   = q4_ld32(m, u21 + 0x7a8u);
        uint64_t x26   = (cap > cid) ? (arr + (uint64_t)(cid_s * 0x28LL)) : arr;
        uint32_t u26   = (uint32_t)x26;

        q4_st64(m, u26 + 8u,  sp10_v);
        q4_st64(m, u26 + 16u, x19);
        q4_st8 (m, u26 + 0x20u, 1u);

        int32_t n_spot = (int32_t)q4_ld32(m, u21 + 0x1628u);
#ifndef GAME_HOT_HLE_STANDALONE
        // Wave Q8 Eng 6: Spot-light shadow delegate (0x02b23970 -> 0x02adea80) ONLY draws layer
        // mask 0x20 from renderView[2] (sp10_v + 0x80). When renderView[2] has zero draw items
        // ([+0x3c] < 1) or zero layer-0x20 shadow casters (([+0x1c] & 0x20) == 0), skip all
        // empty spot-light shadow passes cleanly! (NEVER touches directional DepthShadow below!)
        if (n_spot >= 1 && sp10_v != 0ull) {
            uint32_t rv2 = (uint32_t)sp10_v + 0x80u;
            if ((int32_t)q4_ld32(m, rv2 + 0x3cu) < 1 ||
                (q4_ld32(m, rv2 + 0x1cu) & 0x20u) == 0u) {
                n_spot = 0;
            }
        }
#endif
        if (n_spot >= 1) {
            float inv_w = 1.0f / (float)w_i;
            float inv_h = 1.0f / (float)h_i;
            uint32_t cur_cap = (uint32_t)n_spot;
            for (uint32_t idx = 0u; idx < (uint32_t)n_spot; idx++) {
                if (idx != 0u) {
                    cur_cap = q4_ld32(m, u21 + 0x1628u);
                }
                uint64_t base_arr = q4_ld64(m, u21 + 0x1630u);
                uint64_t x23 = (idx < cur_cap) ? (base_arr + (uint64_t)idx * 0x68ull) : base_arr;
                uint32_t u23 = (uint32_t)x23;
                uint64_t x22 = q4_ld64(m, u23 + 0x30u);
                if (x22 == 0ull) continue;
                uint32_t u22 = (uint32_t)x22;

#ifndef GAME_HOT_HLE_STANDALONE
                // Skip provably unlit/disabled spot light (0x02af5ab0/02af5b10 check +0x140 & +0x58).
                if (q4_ld8(m, u22 + 0x140u) == 0u || q4_ld8(m, u22 + 0x58u) == 0u) continue;
#endif

                uint32_t view_bit = (uint32_t)q4_ld8(m, u19 + 8u);
                int32_t  masked   = (int32_t)((1u << (view_bit & 31u)) & q4_ld32(m, u22 + 0x1a0u));
                if (masked < 1) continue;

                q4_st32(m, u26, idx + 0xau);

                uint32_t p318 = (uint32_t)q4_ld64(m, u19 + 0x318u);
                float d0 = q4_ldf32(m, p318 + 0x18u) - q4_ldf32(m, p318 + 0x10u);
                float d1 = q4_ldf32(m, p318 + 0x1cu) - q4_ldf32(m, p318 + 0x14u);
                float s0 = q4_fmin_one_s(inv_w * d0);
                float s1 = q4_fmin_one_s(inv_h * d1);
                float sc = (s0 > s1) ? s0 : s1;

                uint32_t ds_cap = q4_ld32(m, u23);
                uint64_t ds_arr = q4_ld64(m, u23 + 8u);
                uint64_t x27    = (ds_cap > view_bit) ? (ds_arr + (uint64_t)view_bit * 0x1010ull) : ds_arr;

                float f_w = (float)(int32_t)q4_ld32(m, u22 + 0x1a8u);
                float f_h = (float)(int32_t)q4_ld32(m, u22 + 0x1acu);
                int32_t tw = q4_fcvtzs_s(sc * f_w);
                int32_t th = q4_fcvtzs_s(sc * f_h);
                if (tw <= 0x20) tw = 0x20;
                if (th <= 0x20) th = 0x20;

#ifndef GAME_HOT_HLE_STANDALONE
                // Inlined 9-insn leaf 0x02a6f2a0(x27 + 0x380, {tw, th}): round up to multiple of 8.
                q4_st32(m, (uint32_t)x27 + 0x380u + 0x68u, ((uint32_t)tw + 7u) & ~7u);
                q4_st32(m, (uint32_t)x27 + 0x380u + 0x88u, ((uint32_t)th + 7u) & ~7u);
#else
                q4_st32(m, sp32 + 0x28u, (uint32_t)tw);
                q4_st32(m, sp32 + 0x2cu, (uint32_t)th);
                c->x[0] = x27 + 0x380ull;
                c->x[1] = (uint64_t)(sp32 + 0x28u);
                t53q_call(c, 0x02a6f2a0ull, 0x02b262fcull);
#endif

                uint32_t vb2     = (uint32_t)q4_ld8(m, u19 + 8u);
                uint32_t ds_cap2 = q4_ld32(m, u23);
                uint64_t ds_arr2 = q4_ld64(m, u23 + 8u);
                uint64_t ds_cur  = (ds_cap2 > vb2) ? (ds_arr2 + (uint64_t)vb2 * 0x1010ull) : ds_arr2;

                c->x[0] = ds_cur;
                c->x[1] = arg1;
#ifndef GAME_HOT_HLE_STANDALONE
                t53q_call_hle(c, hle_game_02aa11d0, 0x02aa11d0ull, 0x02b26324ull);

                c->x[0] = ds_cur;
                c->x[1] = arg1;
                t53q_call_hle(c, hle_game_02aa1200, 0x02aa1200ull, 0x02b26330ull);
#else
                t53q_call(c, 0x02aa11d0ull, 0x02b26324ull);

                c->x[0] = ds_cur;
                c->x[1] = arg1;
                t53q_call(c, 0x02aa1200ull, 0x02b26330ull);
#endif

                uint64_t vfn_b0 = q4_ld64(m, (uint32_t)q4_ld64(m, u22) + 0xb0u);
                c->x[0] = x22;
                t53q_call(c, vfn_b0, 0x02b26340ull);

                uint32_t ref_ptr = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, 0x0431aab0u));
                int32_t  ref_val = (int32_t)(int16_t)q4_ld16(m, ref_ptr);
                if ((int32_t)(uint32_t)c->x[0] == ref_val) {
                    uint32_t slot_id = (uint32_t)q4_ld16(m, u22 + 0xb0u);
                    if (slot_id <= 0xdu) {
                        uint64_t tex = q4_ld64(m, (uint32_t)x27 + 0x550u);
                        q4_st64(m, u19 + 0x108u + (slot_id << 3), tex);
                    }
                }
            }
        }
    }

    // 02b26378: Main directional DepthShadow pass
    uint64_t cfg2 = q4_ld64(m, u21 + 8u);
    if (q4_ld8(m, (uint32_t)cfg2 + 0xa10u) == 0u ||
        q4_ld8(m, (uint32_t)cfg2 + 0x4d0u) == 0u ||
        q4_ld8(m, (uint32_t)cfg2 + 0x1660u) != 0u) {
        c->sp = saved_sp;
        return;
    }

    uint32_t vb   = (uint32_t)q4_ld8(m, u19 + 8u);
    uint32_t mask = q4_ld32(m, u21 + 0x550u);
    if ((mask & (1u << (vb & 31u))) == 0u) {
        c->sp = saved_sp;
        return;
    }

    uint64_t arr_d = q4_ld64(m, u21 + 0x480u);
    uint32_t cap_d = q4_ld32(m, u21 + 0x478u);
    uint64_t x22;
    if ((q4_ld8(m, u21 + 0x558u) & 1u) != 0u &&
        (int32_t)(int8_t)q4_ld8(m, u21 + 0x55au) == (int32_t)vb) {
        int64_t  sidx = (int64_t)(int8_t)q4_ld8(m, u21 + 0x559u);
        uint32_t uidx = (uint32_t)sidx;
        x22 = (cap_d > uidx) ? (arr_d + (uint64_t)(sidx * 0x1010LL)) : arr_d;
    } else {
        x22 = (cap_d > vb) ? (arr_d + (uint64_t)vb * 0x1010ull) : arr_d;
    }

    uint64_t x11_tex = q4_ld64(m, (uint32_t)x22 + 0x550u);
    uint32_t w20_ty  = (uint32_t)q4_ld16(m, (uint32_t)x11_tex + 0x3au);
    uint64_t own_ds  = (cap_d > vb) ? (arr_d + (uint64_t)vb * 0x1010ull) : arr_d;

    if (x22 != own_ds) {
        int32_t s559 = (int32_t)(int8_t)q4_ld8(m, u21 + 0x559u);
        if (s559 >= 0 && (int32_t)cap_d > s559) {
            if (w20_ty == 1u) q4_st64(m, u19 + 0x20u, x11_tex);
            else              q4_st64(m, u19 + 0x28u, x11_tex);
        }
        c->sp = saved_sp;
        return;
    }

    uint32_t cid2  = t53q_get_sead_core_id(c, 0x02b26474ull, 0x02b2648cull);
    int64_t  cid2s = (int64_t)(int32_t)cid2;
    uint64_t arr2  = q4_ld64(m, u21 + 0x7b0u);
    uint32_t cap2  = q4_ld32(m, u21 + 0x7a8u);
    uint64_t slot2 = (cap2 > cid2) ? (arr2 + (uint64_t)(cid2s * 0x28LL)) : arr2;
    uint32_t us2   = (uint32_t)slot2;

    q4_st32(m, us2 + 0u,    5u);
    q4_st64(m, us2 + 8u,    sp10_v);
    q4_st64(m, us2 + 0x10u, x19);
    q4_st64(m, us2 + 0x18u, sp08_v);
    q4_st8 (m, us2 + 0x20u, 0u);

    if (q4_ld64(m, (uint32_t)x22 + 0x558u) == 0ull) {
        c->x[0] = x22;
        c->x[1] = arg1;
#ifndef GAME_HOT_HLE_STANDALONE
        t53q_call_hle(c, hle_game_02aa11d0, 0x02aa11d0ull, 0x02b264dcull);
#else
        t53q_call(c, 0x02aa11d0ull, 0x02b264dcull);
#endif
    }

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q9 (Cut Q9-1B) + Wave Q10 (Cut Q10-1A): Coarse Core-2 parallel DepthShadow (0x02aa1200)
    // dispatch on BOTH Forward (0x02af1758, Island/Flyover!) AND Deferred (0x02af190c) paths!
    // Steady-state NSO-verified preconditions (0x02a6de00/0x02a6e100/0x02aa1200/0x02b23970):
    //   - Core 1 caller (cid2 == 0) with valid Core-2 scratch slot (cap2 > 2).
    //   - RT already allocated ([x22+0xf61] == 0, [x22+0x550] == x22+0x560, [x22+0x3c8] != 1).
    //   - PlanarRefl bit-27 clutter filter in t23_gsys.c runs strictly BEFORE 0x02b26150 (and
    //     0x02b23970 reads only renderView[2] and never touches bit 27 -> ZERO race!).
    // Core 1 populates BOTH Core-0 fallback (arr2 + 1*0x28, sw_core=1) AND Core-2 (arr2 + 2*0x28,
    // sw_core=2) scratch slots + publishes u19+0x20/28/30/38 BEFORE waking the chosen helper;
    // t22_poll_reap_depth_shadow_c2() / t22_join_depth_shadow_c2_if_active() joins the helper
    // strictly BEFORE 0x02a6ddc0 / ShadowMask / release, merges dirty_tex, commits the DL
    // at sort_key = cur_key + 1 (strictly BEFORE ShadowMask/Lighting/Opaque at cur_key + 2),
    // and clears u19+0x0b = 0!
    if (cid2 == 0u && cap2 > 2u && arr2 != 0ull &&
        !acnh_perf_depth_shadow_clean_off_active() &&
        q4_ld8(m, (uint32_t)x22 + 0xf61u) == 0u &&
        q4_ld64(m, (uint32_t)x22 + 0x550u) == (x22 + 0x560ull) &&
        q4_ld32(m, (uint32_t)x22 + 0x3c8u) != 1u) {
        for (uint32_t s = 1u; s < 3u; s++) {
            uint32_t dst_us2 = (uint32_t)(arr2 + (uint64_t)s * 0x28ull);
            q4_st32(m, dst_us2 + 0u,    5u);
            q4_st64(m, dst_us2 + 8u,    sp10_v);
            q4_st64(m, dst_us2 + 0x10u, x19);
            q4_st64(m, dst_us2 + 0x18u, sp08_v);
            q4_st8 (m, dst_us2 + 0x20u, 0u);
        }
        uint64_t tex_out = x22 + 0x560ull;
        if (w20_ty == 1u) {
            q4_st64(m, u19 + 0x20u, tex_out);
        } else {
            q4_st64(m, u19 + 0x28u, tex_out);
            if (q4_ld8(m, (uint32_t)x22 + 0x4c8u) != 0u) {
                q4_st64(m, u19 + 0x30u, x22 + 0x730ull);
            }
            if (q4_ld8(m, (uint32_t)x22 + 0x508u) != 0u) {
                q4_st64(m, u19 + 0x38u, x22 + 0x818ull);
            }
        }
        if (t22_try_dispatch_depth_shadow_c2(c, x22, (uint32_t)arg1, u19) != 0) {
            c->sp = saved_sp;
            return;
        }
    }
#endif

    // Exact ret_lr = 0x02b264e8ull required by acnh_perf_hooks.c:is_pinned_directional_shadow_call!
    c->x[0] = x22;
    c->x[1] = arg1;
    t53q_call(c, 0x02aa1200ull, 0x02b264e8ull);

    uint64_t tex_out = q4_ld64(m, (uint32_t)x22 + 0x550u);
    if (w20_ty == 1u) {
        q4_st64(m, u19 + 0x20u, tex_out);
    } else {
        q4_st64(m, u19 + 0x28u, tex_out);
        if (q4_ld8(m, (uint32_t)x22 + 0x4c8u) != 0u) {
            q4_st64(m, u19 + 0x30u, x22 + 0x730ull);
        }
        if (q4_ld8(m, (uint32_t)x22 + 0x508u) != 0u) {
            q4_st64(m, u19 + 0x38u, x22 + 0x818ull);
        }
    }
    q4_st8(m, u19 + 0xbu, 0u);
    c->sp = saved_sp;
}

// ============================================================================
// 13. 0x02dd3e70 (28i): eui::ScreenMgr::calcPrePost (1.7% Airport / 1.5% Island)
// ============================================================================
ACNH_HOT void hle_game_02dd3e70(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t u19 = (uint32_t)c->x[0];
    q4_st32(m, u19 + 0x500u, q4_ld32(m, u19 + 0x500u) + 1u);

    c->x[0] = q4_ld64(m, u19 + 0x448u);
    t53q_call_hle(c, hle_game_02da4960, 0x02da4960ull, 0x02dd3e94ull);

    c->x[0] = q4_ld64(m, u19 + 0x418u);
    t53q_call_hle(c, hle_game_02ef0990, 0x02ef0990ull, 0x02dd3e9cull);

    c->x[0] = q4_ld64(m, u19 + 0x448u);
    c->x[1] = 1ull;
    t53q_call_hle(c, hle_game_02da4790, 0x02da4790ull, 0x02dd3ea8ull);

    c->x[0] = q4_ld64(m, u19 + 0x440u);
    t53q_call_hle(c, hle_game_02d98200, 0x02d98200ull, 0x02dd3eb0ull);

    c->x[0] = q4_ld64(m, u19 + 0x448u);
    c->x[1] = q4_ld64(m, u19 + 0x440u);
    c->x[2] = 0ull;
    t53q_call_hle(c, hle_game_02da4a20, 0x02da4a20ull, 0x02dd3ec0ull);

    c->x[0] = q4_ld64(m, u19 + 0x448u);
    c->x[1] = q4_ld64(m, u19 + 0x440u);
    c->x[2] = 0ull;
    t53q_call_hle(c, hle_game_02da4b20, 0x02da4b20ull, 0x02dd3ed0ull);

    c->x[0] = q4_ld64(m, u19 + 0x448u);
    t53q_tail_call_hle(c, hle_game_02da4c20, 0x02da4c20ull);
}

// ============================================================================
// 14. 0x01096680 (32i): FrameStart job submit (COLD, 0.95-3.5% incl Flyover)
// ============================================================================
ACNH_HOT void hle_game_01096680(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x70ull);
    c->sp = (uint64_t)sp32;

    uint64_t x0  = c->x[0];
    uint64_t x9  = q4_ld64(m, 0x042d0668u) + 0x10ull;
    uint64_t x10 = q4_ld64(m, 0x042d0660u);

    q4_st16(m, sp32 + 0x18u, 0u);
    q4_st64(m, sp32 + 0x20u, x0 + 0x138ull);
    q4_st64(m, sp32 + 0x28u, 0ull);
    q4_st64(m, sp32 + 0x30u, 0ull);
    q4_st64(m, sp32 + 0x38u, 0ull);
    q4_st64(m, sp32 + 0x40u, x0 + 0xa0ull);
    q4_st64(m, sp32 + 0x48u, 0ull);
    q4_st64(m, sp32 + 0x50u, x9);
    q4_st64(m, sp32 + 0x58u, x10);
    q4_st64(m, sp32 + 0x08u, x9);
    q4_st64(m, sp32 + 0x10u, 0x039750aeull);

    c->x[0] = (uint64_t)(sp32 + 0x50u);
    c->x[1] = (uint64_t)(sp32 + 0x08u);
    t53q_call_hle(c, hle_game_029904f0, 0x029904f0ull, 0x010966dcull);

    uint32_t jq_slot = (uint32_t)q4_ld64(m, 0x042d3c90u);
    c->x[0] = q4_ld64(m, jq_slot);
    c->x[1] = (uint64_t)(sp32 + 0x18u);
    t53q_call_hle(c, hle_game_010d1e00, 0x010d1e00ull, 0x010966f0ull);

    c->sp = saved_sp;
}

#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q9: Leaf inline of 0x010b3c90 (100 insns, 0 side-effect calls).
// CRITICAL (loader.c:5955 hle_ares_mem_watchdog_ok): On Wii U, 0x031ead60 (isShortage)
// and 0x031ead70 (isFragmented) are overridden to return 0 so Switch 4 GiB RAM thresholds
// NEVER trigger ReserveMemErrorReenter (infinite Demo_PublicAnnouncement reboot loop)!
static inline void t53q_inline_010b3c90(uint8_t *m, uint32_t u19) {
    uint32_t u21 = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d05f8u));
    if (u21 == 0u) return;

    const uint32_t b_20 = 0u;
    const uint32_t b_0  = 0u;

    int32_t  w10 = (int32_t)q4_ld32(m, u19 + 0x18u);
    int32_t  w9  = (int32_t)q4_ld32(m, u19 + 0x10u);
    uint32_t w8  = b_20 & 1u;
    if (w10 >= w9) {
        int32_t w11 = w10 - 1;
        if (w11 >= 0) {
            w10 = w11;
            q4_st32(m, u19 + 0x18u, (uint32_t)w11);
        }
    }
    if (w10 < w9) {
        int32_t  w11   = (int32_t)q4_ld32(m, u19 + 0x14u);
        int32_t  eff11 = (w11 < 1) ? w9 : w11;
        int32_t  w12   = eff11 - 1;
        q4_st32(m, u19 + 0x14u, (uint32_t)w12);
        q4_st32(m, u19 + 0x18u, (uint32_t)(w10 + 1));
        uint32_t arr = (uint32_t)q4_ld64(m, u19 + 8u);
        int32_t  adj = (eff11 > w9) ? w9 : 0;
        q4_st8(m, (uint32_t)((int32_t)arr + (w12 - adj)), (uint8_t)w8);
    }
    if (w8 != 0u) {
        w8 = q4_ld32(m, u19 + 0x728u) + 1u;
    }
    q4_st32(m, u19 + 0x728u, w8);

    int32_t r2_cnt = (int32_t)q4_ld32(m, u19 + 0x740u);
    int32_t r2_cap = (int32_t)q4_ld32(m, u19 + 0x738u);
    if (r2_cnt >= r2_cap) {
        int32_t d = r2_cnt - 1;
        if (d >= 0) {
            r2_cnt = d;
            q4_st32(m, u19 + 0x740u, (uint32_t)d);
        }
    }
    if (r2_cnt < r2_cap) {
        int32_t  r2_hd = (int32_t)q4_ld32(m, u19 + 0x73cu);
        int32_t  eff   = (r2_hd < 1) ? r2_cap : r2_hd;
        int32_t  nhd   = eff - 1;
        q4_st32(m, u19 + 0x740u, (uint32_t)(r2_cnt + 1));
        uint32_t arr2  = (uint32_t)q4_ld64(m, u19 + 0x730u);
        int32_t  adj2  = (eff > r2_cap) ? r2_cap : 0;
        q4_st32(m, u19 + 0x73cu, (uint32_t)nhd);
        q4_st8(m, (uint32_t)((int32_t)arr2 + (nhd - adj2)), (uint8_t)(b_0 & 1u));
    }
    uint32_t c2 = ((b_0 & 1u) != 0u) ? (q4_ld32(m, u19 + 0xe50u) + 1u) : 0u;
    int32_t  c1 = (int32_t)q4_ld32(m, u19 + 0x728u);
    int32_t  t1 = (int32_t)q4_ld32(m, u19 + 0x72cu);
    q4_st32(m, u19 + 0xe50u, c2);
    uint8_t out_b = (c1 >= t1 || (int32_t)c2 >= (int32_t)q4_ld32(m, u19 + 0xe54u)) ? 1u : 0u;
    q4_st8(m, u19 + 0xe58u, out_b);
}
#endif

// ============================================================================
// 15. 0x010967e0 (240i): AppSys::PreCalc (1.7-2.9% incl)
// ============================================================================
ACNH_HOT void hle_game_010967e0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sp32;

    uint64_t x19 = c->x[0];
    uint32_t u19 = (uint32_t)x19;

    c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d3c90u));
#ifndef GAME_HOT_HLE_STANDALONE
    t53q_call_hle(c, hle_game_010d1f20, 0x010d1f20ull, 0x01096808ull);
    // Guarantee Frame N's deferred SoundUpdate is joined before SoundMgr::preCalc /
    // XLink::preCalc / ActorMgr::calc even if a paused bucket early-returned waitAll.
    game_hot_hle_t14_sync_deferred_sound(c);
    t53q_call_hle(c, hle_game_0171d000, 0x0171d000ull, 0x0109680cull);
    t53q_call_hle(c, hle_game_021a7f80, 0x021a7f80ull, 0x01096810ull);
#else
    t53q_call(c, 0x010d1f20ull, 0x01096808ull);
    t53q_call(c, 0x0171d000ull, 0x0109680cull);
    t53q_call(c, 0x021a7f80ull, 0x01096810ull);
#endif

    if (q4_ld64(m, u19 + 0x508u) == 1ull) {
        uint64_t p = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d3ca0u));
        if (p != 0ull) {
            c->x[0] = p;
            t53q_call(c, 0x02f5a290ull, 0x01096830ull);
            uint64_t o = c->x[0];
            uint64_t vfn = q4_ld64(m, (uint32_t)q4_ld64(m, (uint32_t)o) + 0x20u);
            c->x[0] = o;
            t53q_call(c, vfn, 0x0109683cull);
        }
    }

#ifdef GAME_HOT_HLE_STANDALONE
    t53q_call(c, 0x02667390ull, 0x01096840ull);
    t53q_call(c, 0x02f027b0ull, 0x01096844ull);
    uint64_t sc1 = c->x[0];
#else
    // 0x02667390 is a verified 1-insn `ret` no-op; inline 0x02f027b0.
    uint64_t sm_mgr1 = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d0c88u));
    uint64_t sc1     = (sm_mgr1 != 0ull) ? q4_ld64(m, (uint32_t)sm_mgr1 + 0x330u) : 0ull;
#endif
    if (sc1 != 0ull && q4_ld32(m, (uint32_t)sc1 + 8u) == 4u) {
        uint64_t x20 = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d3ca8u));
        if (x20 != 0ull) {
            if (q4_ld8(m, u19 + 0x52bu) != 0u) {
                q4_st8(m, u19 + 0x52bu, 1u);
                t53q_call(c, 0x01099360ull, 0x01096878ull);
                if (((uint32_t)c->x[0] & 1u) != 0u) {
                    c->x[0] = x20;
                    t53q_call(c, 0x010b3c20ull, 0x010968a4ull);
                    q4_st8(m, u19 + 0x52bu, 0u);
                }
            } else {
#ifndef GAME_HOT_HLE_STANDALONE
                t53q_inline_010b3c90(m, (uint32_t)x20);
#else
                c->x[0] = x20;
                t53q_call(c, 0x010b3c90ull, 0x01096888ull);
#endif
                uint8_t b = q4_ld8(m, (uint32_t)x20 + 0xe58u);
                q4_st8(m, u19 + 0x52bu, b);
                if (b != 0u) {
                    t53q_call(c, 0x01099360ull, 0x01096898ull);
                    if (((uint32_t)c->x[0] & 1u) != 0u) {
                        c->x[0] = x20;
                        t53q_call(c, 0x010b3c20ull, 0x010968a4ull);
                        q4_st8(m, u19 + 0x52bu, 0u);
                    }
                }
            }
        }
    } else {
        q4_st8(m, u19 + 0x52bu, 0u);
    }

    c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d05f8u));
#ifndef GAME_HOT_HLE_STANDALONE
    t53q_call_hle(c, hle_game_010c7870, 0x010c7870ull, 0x010968b8ull);
#else
    t53q_call(c, 0x010c7870ull, 0x010968b8ull);
#endif

    q4_st8(m, (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d3cb0u)) + 8u, 0u);

#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d2910u));
    t53q_call(c, 0x011b0f80ull, 0x010968d8ull);
#endif
    // Note: 0x011b0f80 is a verified 1-insn `ret` no-op in ACNH v1.0.0.

    // x29 = sp32 + 0x40 => x29 - 0x18 = sp32 + 0x28
    q4_st16(m, sp32 + 0x28u, 0u);
#ifdef GAME_HOT_HLE_STANDALONE
    t53q_call(c, 0x02f027b0ull, 0x010968e0ull);
    uint64_t sc2 = c->x[0];
#else
    uint64_t sm_mgr2 = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d0c88u));
    uint64_t sc2     = (sm_mgr2 != 0ull) ? q4_ld64(m, (uint32_t)sm_mgr2 + 0x330u) : 0ull;
#endif
    uint8_t flag0 = 0u;
    if (sc2 != 0ull && q4_ld32(m, (uint32_t)sc2 + 8u) == 4u) {
        t53q_call_hle(c, hle_game_01fe8230, 0x01fe8230ull, 0x010968f4ull);
        if (((uint32_t)c->x[0] & 1u) != 0u) {
            q4_st32(m, sp32 + 0x18u, 0x12u);
            c->x[0] = (uint64_t)(sp32 + 0x18u);
            t53q_call_hle(c, hle_game_01fe8ab0, 0x01fe8ab0ull, 0x01096908ull);
            flag0 = (uint8_t)((~(uint32_t)c->x[0]) & 1u);
        }
    }
    q4_st8(m, sp32 + 0x28u, flag0);
    t53q_call_hle(c, hle_game_01ee9640, 0x01ee9640ull, 0x01096920ull);
    q4_st8(m, sp32 + 0x29u, (uint8_t)((uint32_t)c->x[0] & 1u));

    c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d0e18u));
    c->x[1] = (uint64_t)(sp32 + 0x28u);
    t53q_call(c, 0x02055e60ull, 0x0109693cull);

    q4_st8(m, sp32 + 0x10u, 0u);
#ifdef GAME_HOT_HLE_STANDALONE
    t53q_call(c, 0x02f027b0ull, 0x01096944ull);
    uint64_t sc3 = c->x[0];
#else
    uint64_t sm_mgr3 = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d0c88u));
    uint64_t sc3     = (sm_mgr3 != 0ull) ? q4_ld64(m, (uint32_t)sm_mgr3 + 0x330u) : 0ull;
#endif
    uint8_t flag1 = 0u;
    if (sc3 != 0ull && q4_ld32(m, (uint32_t)sc3 + 8u) == 4u) {
        t53q_call_hle(c, hle_game_01fe8230, 0x01fe8230ull, 0x01096958ull);
        if (((uint32_t)c->x[0] & 1u) != 0u) {
            q4_st32(m, sp32 + 0x08u, 0x12u);
            c->x[0] = (uint64_t)(sp32 + 0x08u);
            t53q_call_hle(c, hle_game_01fe8ab0, 0x01fe8ab0ull, 0x0109696cull);
            if (((uint32_t)c->x[0] & 1u) == 0u) {
                t53q_call_hle(c, hle_game_01ee9640, 0x01ee9640ull, 0x01096ae0ull);
                flag1 = (uint8_t)((uint32_t)c->x[0] & 1u);
            }
        }
    }
    q4_st8(m, sp32 + 0x10u, flag1);

    c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d3cb8u));
    c->x[1] = (uint64_t)(sp32 + 0x10u);
    t53q_call_hle(c, hle_game_0265dd10, 0x0265dd10ull, 0x0109698cull);

#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d0788u));
    t53q_call(c, 0x010a6d80ull, 0x0109699cull);
    c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d3cc0u));
    t53q_call(c, 0x025c3000ull, 0x010969acull);
    c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d3cc8u));
    t53q_call(c, 0x010d3300ull, 0x010969bcull);
    c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d3cd0u));
    t53q_call(c, 0x0119bb00ull, 0x010969ccull);
    c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d3cd8u));
    t53q_call(c, 0x015e1d80ull, 0x010969dcull);
    c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d25a0u));
    t53q_call(c, 0x010b7b50ull, 0x010969ecull);
    c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d29f0u));
    t53q_call(c, 0x02119510ull, 0x010969fcull);
    c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d3ce0u));
    t53q_call(c, 0x01ed9840ull, 0x01096a0cull);
    c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d3ce8u));
    t53q_call(c, 0x01bd75f0ull, 0x01096a1cull);
    c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d3cf0u));
    t53q_call(c, 0x01bd3b20ull, 0x01096a2cull);
#else
    // Wave Q9: Bit-exact 0-ULP inlined guards & direct weak hle_game_02f06900 calls
    // (0x010a6d80 & 0x015e1d80 are verified 1-insn `ret` no-ops in ACNH v1.0.0!).
    c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d3cc0u));
    t53q_call(c, 0x025c3000ull, 0x010969acull);

    // 0x010d3300 = `add x0, x0, #0x68; b 0x02f06900`
    c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d3cc8u)) + 0x68ull;
    t53q_call_hle(c, hle_game_02f06900, 0x02f06900ull, 0x010969bcull);

    c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d3cd0u));
    t53q_call(c, 0x0119bb00ull, 0x010969ccull);

    // 0x010b7b50 fast-exit guard: returns immediately if (int32_t)[x0] < 1
    {
        uint64_t o_b7 = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d25a0u));
        if ((int32_t)q4_ld32(m, (uint32_t)o_b7) >= 1) {
            c->x[0] = o_b7;
            t53q_call(c, 0x010b7b50ull, 0x010969ecull);
        }
    }
    // Wave Q13 / E8: 0x02119510 (TVProgramMgr::PreCalc): NEVER skip when [x0 + 0xee8] == 0
    // (`cbz w8, 0x021195f8` tail-calls 0x02119610 updateSchedule for ActorTVProgramCommon init!).
    // Once initialized ([x0 + 0xee8] != 0) on steady dense Island, gate to 2 Hz (every 15th frame).
    {
        uint64_t o_tv    = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d29f0u));
        bool     tv_skip = (o_tv != 0ull &&
                            q4_ld8(m, (uint32_t)o_tv + 0xee8u) != 0u &&
                            acnh_perf_dense_island_active() &&
                            (acnh_perf_get_frame_count32() % 15u) != 0u);
        if (!tv_skip) {
            c->x[0] = o_tv;
            t53q_call(c, 0x02119510ull, 0x010969fcull);
        }
    }
    // 0x01ed9840 (22 insns): inline scene check + flag clear -> tail 0x01ed98a0
    {
        uint64_t o_ed  = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d3ce0u));
        uint64_t sm_ed = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d0c88u));
        uint64_t sc_ed = (sm_ed != 0ull) ? q4_ld64(m, (uint32_t)sm_ed + 0x330u) : 0ull;
        if (sc_ed != 0ull && q4_ld32(m, (uint32_t)sc_ed + 8u) == 4u &&
            q4_ld8(m, (uint32_t)o_ed + 0x8f120u) != 0u) {
            q4_st8(m, (uint32_t)o_ed + 0x8f120u, 0u);
            c->x[0] = o_ed;
            t53q_call(c, 0x01ed98a0ull, 0x01096a0cull);
        }
    }
    // 0x01bd75f0 fast-exit guard via inlined 3-insn 0x01bd8140: (*(*(u64*)x0)+8 & 1) == 0 -> ret
    {
        uint64_t o_bd = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d3ce8u));
        uint32_t p0   = (uint32_t)q4_ld64(m, (uint32_t)o_bd);
        uint32_t p1   = (uint32_t)q4_ld64(m, p0);
        if ((q4_ld8(m, p1 + 8u) & 1u) != 0u) {
            c->x[0] = o_bd;
            t53q_call(c, 0x01bd75f0ull, 0x01096a1cull);
        }
    }
    // 0x01bd3b20 = `b 0x02f06900`
    c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d3cf0u));
    t53q_call_hle(c, hle_game_02f06900, 0x02f06900ull, 0x01096a2cull);
#endif

    uint64_t g_ui = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d0780u));
    if (g_ui != 0ull) {
        uint64_t guard1 = q4_ld64(m, 0x042d3cf8u);
        if (__builtin_expect((q4_ldarb(m, (uint32_t)guard1) & 1u) == 0u, 0)) {
            c->x[0] = guard1;
            t53q_call(c, 0x0320e3e0ull, 0x01096afcull);
            if ((uint32_t)c->x[0] != 0u) {
                uint64_t s_arr = q4_ld64(m, 0x042d3d00u);
                q4_st32(m, (uint32_t)s_arr, 0u);
                q4_st64(m, (uint32_t)s_arr + 8u, 0ull);

                t53q_call(c, 0x0298b8f0ull, 0x01096b1cull);
                uint64_t cs = c->x[0];
                c->x[0] = cs;
                t53q_call_hle(c, hle_sead_cs_lock, 0x029a25a0ull, 0x01096b24ull);

                if (q4_ld64(m, (uint32_t)s_arr + 8u) == 0ull) {
                    uint64_t guard2 = q4_ld64(m, 0x042d3d10u);
                    if ((q4_ldarb(m, (uint32_t)guard2) & 1u) == 0u) {
                        c->x[0] = guard2;
                        t53q_call(c, 0x0320e3e0ull, 0x01096b78ull);
                        if ((uint32_t)c->x[0] != 0u) {
                            uint64_t d18 = q4_ld64(m, 0x042d3d18u);
                            q4_st64(m, (uint32_t)d18, 0x0000001e0000001dull);
                            c->x[0] = guard2;
                            t53q_call(c, 0x0320e3f0ull, 0x01096b9cull);
                        }
                    }
                    q4_st32(m, (uint32_t)s_arr, 2u);
                    q4_st64(m, (uint32_t)s_arr + 8u, q4_ld64(m, 0x042d3d18u));
                }

                c->x[0] = cs;
                t53q_call_hle(c, hle_sead_cs_unlock, 0x029a25c0ull, 0x01096b58ull);
                c->x[0] = guard1;
                t53q_call(c, 0x0320e3f0ull, 0x01096b64ull);
            }
        }

        uint64_t s_arr = q4_ld64(m, 0x042d3d00u);
        int64_t  n     = (int64_t)(int32_t)q4_ld32(m, (uint32_t)s_arr);
        uint32_t found_i = 0u;
        if (n >= 1) {
            uint64_t buf = q4_ld64(m, (uint32_t)s_arr + 8u);
            for (int64_t i = 0; i < n; i++) {
                if (q4_ld32(m, (uint32_t)(buf + ((uint64_t)i << 2))) == 0x1eu) {
                    if ((uint32_t)i != 0xffffffffu) {
                        found_i = (uint32_t)i;
                    }
                    break;
                }
            }
        }
        q4_st32(m, sp32, found_i);
#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = g_ui;
        c->x[1] = (uint64_t)sp32;
        t53q_call(c, 0x01795130ull, 0x01096a9cull);
        uint32_t res_u = (uint32_t)c->x[0];
#else
        // Wave Q9: guard1 (0x042d3cf8) is guaranteed initialized right above -> inline 0x01795130+0x01795180!
        uint32_t sa_n  = q4_ld32(m, (uint32_t)s_arr);
        uint64_t sa_b  = q4_ld64(m, (uint32_t)s_arr + 8u);
        uint32_t idx0  = (sa_n > found_i) ? found_i : 0u;
        uint32_t val0  = q4_ld32(m, (uint32_t)(sa_b + ((uint64_t)(int64_t)(int32_t)idx0 << 2)));
        uint64_t rnd   = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042e8158u));
        uint32_t r_n   = q4_ld32(m, (uint32_t)rnd + 0x20u);
        uint64_t r_b   = q4_ld64(m, (uint32_t)rnd + 0x28u);
        int64_t  v64   = (int64_t)(int32_t)val0;
        uint32_t res_u = (uint32_t)q4_ld64(m, (uint32_t)(r_b + ((r_n > val0) ? ((uint64_t)v64 << 3) : 0ull)));
#endif
        q4_st64(m, res_u + 0x30u, 0ull);
        q4_st64(m, res_u + 0x38u, 0x4434000044a00000ull);
    }

#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d2a60u));
    t53q_call(c, 0x010cf200ull, 0x01096ab8ull);
    c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d3d08u));
    t53q_call(c, 0x010d17c0ull, 0x01096ac8ull);
#else
    // 0x010cf200 = if ([x0+0x15c] != 0) b 0x02f06900(x0 + 8)
    {
        uint64_t o_cf = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d2a60u));
        if (q4_ld32(m, (uint32_t)o_cf + 0x15cu) != 0u) {
            c->x[0] = o_cf + 8ull;
            t53q_call_hle(c, hle_game_02f06900, 0x02f06900ull, 0x01096ab8ull);
        }
    }
    // 0x010d17c0 fast-exit guard: returns immediately if [x0+8] == ~0ull || [x0+0x18] != 0
    {
        uint64_t o_d1 = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d3d08u));
        if (q4_ld64(m, (uint32_t)o_d1 + 8u) != ~0ull &&
            q4_ld8(m, (uint32_t)o_d1 + 0x18u) == 0u) {
            c->x[0] = o_d1;
            t53q_call(c, 0x010d17c0ull, 0x01096ac8ull);
        }
    }
#endif

    c->sp = saved_sp;
}

// ============================================================================
// 16. 0x02c42f20 (96i): aal sound handle calc (1.4-1.7% incl, inlines 0x02b84120)
// ============================================================================
ACNH_ALWAYS_INLINE uint32_t q4_02b84120_is_active(const uint8_t *m, uint32_t handle) {
    uint64_t p = q4_ld64(m, handle);
    if (p == 0ull) return 0u;
    uint32_t up = (uint32_t)p;
    if (q4_ld32(m, handle + 8u) != q4_ld32(m, up + 0x10u)) return 0u;
    uint32_t st = q4_ld32(m, up + 0xcu);
    if (st == 0u || st == 7u) return 0u;
    return 1u;
}

ACNH_HOT void hle_game_02c42f20(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t u19 = (uint32_t)x19;
    int32_t  w8  = (int32_t)q4_ld32(m, u19 + 0x30u);

    if (w8 < 2 || w8 == 5) {
        c->x[0] = 1ull;
        return;
    }

    uint32_t w21 = 0u;
    if (w8 == 2) {
        uint32_t p18 = (uint32_t)q4_ld64(m, u19 + 0x18u);
        float s8     = q4_ldf32(m, p18 + 0x90u);
        uint32_t p28 = (uint32_t)q4_ld64(m, p18 + 0x28u);
        c->x[0] = q4_ld64(m, p28 + 0x30u);
        t53q_call_hle(c, hle_game_02c56a80, 0x02c56a80ull, 0x02c42f70ull);

        float s9 = q4_ldf32(m, (uint32_t)c->x[0] + 0x88u);
        float s0 = q4_ldf32(m, u19 + 0x34u);
        if (s0 <= 0.0f) {
            c->x[0] = x19;
            t53q_call(c, 0x02c430a0ull, 0x02c42fccull);
            if (((uint32_t)c->x[0] & 1u) == 0u) {
                c->x[0] = 2ull;
                return;
            }
            s0  = q4_ldf32(m, u19 + 0x34u);
            w8  = 3;
            w21 = 1u;
            q4_st32(m, u19 + 0x30u, 3u);
        } else {
            w8  = (int32_t)q4_ld32(m, u19 + 0x30u);
            w21 = 0u;
        }
        q4_stf32(m, u19 + 0x34u, s0 - (s8 * s9));
    }

    uint64_t x20 = x19 + 0x68ull;
    uint32_t u20 = (uint32_t)x20;
    if ((uint32_t)(w8 - 3) <= 1u) {
        if (q4_02b84120_is_active(m, u20) == 0u) {
            q4_st32(m, u19 + 0x30u, 5u);
            uint32_t act2 = q4_02b84120_is_active(m, u20);
            if (w21 == 0u && act2 != 0u) {
                c->x[0] = x19;
                t53q_call_hle(c, hle_game_02c43970, 0x02c43970ull, 0x02c43014ull);
            }
            goto post_calc;
        }
    }

    {
        uint32_t act = q4_02b84120_is_active(m, u20);
        if (w21 == 0u && act != 0u) {
            c->x[0] = x19;
            t53q_call_hle(c, hle_game_02c43970, 0x02c43970ull, 0x02c43014ull);
        }
    }

post_calc:;
    uint64_t g_sys = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d3c98u));
    uint64_t x21_p = q4_ld64(m, u19 + 0x18u);
    uint64_t x22_p = q4_ld64(m, u19 + 0x20u);
    uint64_t cb1   = q4_ld64(m, (uint32_t)g_sys + 0x9b0u);
    uint64_t cb2   = q4_ld64(m, (uint32_t)x22_p + 0x118u);

    if (__builtin_expect(cb1 != 0ull || cb2 != 0ull, 0)) {
        uint64_t saved_sp = c->sp;
        uint32_t sp32     = (uint32_t)(saved_sp - 0x70ull);
        c->sp = (uint64_t)sp32;
        if (cb1 != 0ull) {
            q4_st64(m, sp32 + 0x08u, x22_p);
            q4_st64(m, sp32 + 0x10u, x20);
            q4_st64(m, sp32 + 0x18u, q4_ld64(m, u19 + 0x28u));
            q4_st64(m, sp32 + 0x20u, x19);
            q4_st64(m, sp32 + 0x28u, x21_p);
            uint64_t vfn = q4_ld64(m, (uint32_t)q4_ld64(m, (uint32_t)cb1) + 0x30u);
            c->x[0] = cb1;
            c->x[1] = (uint64_t)(sp32 + 0x08u);
            t53q_call(c, vfn, 0x02c4304cull);
            cb2 = q4_ld64(m, (uint32_t)x22_p + 0x118u);
        }
        if (cb2 != 0ull) {
            q4_st64(m, sp32 + 0x08u, x22_p);
            q4_st64(m, sp32 + 0x10u, x20);
            q4_st64(m, sp32 + 0x18u, q4_ld64(m, u19 + 0x28u));
            q4_st64(m, sp32 + 0x20u, x19);
            q4_st64(m, sp32 + 0x28u, x21_p);
            uint64_t vfn = q4_ld64(m, (uint32_t)q4_ld64(m, (uint32_t)cb2) + 0x30u);
            c->x[0] = cb2;
            c->x[1] = (uint64_t)(sp32 + 0x08u);
            t53q_call(c, vfn, 0x02c43074ull);
        }
        c->sp = saved_sp;
    }

    c->x[0] = (q4_ld32(m, u19 + 0x30u) == 5u) ? 1ull : 0ull;
}

// ============================================================================
// 17. 0x0201de90 (120i): Sound post-sync state advance (1.87-3.3% PC Flyover)
// ============================================================================
ACNH_HOT void hle_game_0201de90(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x20 = c->x[0];
    uint32_t u20 = (uint32_t)x20;
    uint64_t x19 = x20 + 0x38ull;

    c->x[0] = x19;
    t53q_call_hle(c, hle_sead_cs_lock, 0x029a25a0ull, 0x0201dec0ull);

    uint64_t cur78 = q4_ld64(m, u20 + 0x78u);
    if (cur78 != 0ull) {
        uint8_t b = q4_ld8(m, (uint32_t)cur78 + 1u);
        if (b != 0xffu) {
            q4_st8(m, (uint32_t)cur78 + 1u, (uint8_t)(b + 1u));
        }
    }

    uint64_t x24  = q4_ld64(m, u20 + 0x88u);
    uint64_t head = x20 + 0x80ull;
    if (x24 != head) {
        uint64_t x25 = q4_ld64(m, (uint32_t)(x24 - 8ull));
        uint32_t u25 = (uint32_t)x25;
        uint8_t  b1  = q4_ld8(m, u25 + 1u);
        bool do_apply = true;
        if (b1 != 0xffu) {
            b1 = (uint8_t)(b1 + 1u);
            q4_st8(m, u25 + 1u, b1);
            if (b1 < 2u) {
                do_apply = false;
            }
        }
        if (do_apply) {
            uint64_t saved_sp = c->sp;
            uint32_t sp32     = (uint32_t)(saved_sp - 0x70ull);
            c->sp = (uint64_t)sp32;

            q4_st8(m, u20 + 0x20u, q4_ld8(m, u25 + 3u));
            uint64_t x26 = q4_ld64(m, u25 + 0x18u);
            uint64_t mgr = q4_ld64(m, (uint32_t)q4_ld64(m, 0x04300388u));
            uint64_t x21 = q4_ld64(m, (uint32_t)mgr + 0x98u);
            uint64_t vt  = q4_ld64(m, 0x042d0668u) + 0x10ull;

            // Param 1: 0x0395bd1c -> bit 2 of x26
            q4_st64(m, sp32,      vt);
            q4_st64(m, sp32 + 8u, 0x0395bd1cull);
            c->x[0] = x21;
            c->x[1] = (uint64_t)sp32;
            t53q_call(c, 0x02bb8070ull, 0x0201df58ull);
            if (c->x[0] != 0ull) {
                uint64_t x22 = c->x[0];
                t53q_call(c, 0x02bb7160ull, 0x0201df64ull);
                uint32_t want = (uint32_t)((x26 >> 2) & 1ull);
                if ((((uint32_t)c->x[0] ^ want) & 1u) != 0u) {
                    c->x[0] = x22;
                    c->x[1] = (uint64_t)want;
                    t53q_call(c, 0x02bb7190ull, 0x0201df78ull);
                }
            }

            // Param 2: 0x039bd90e -> force 1
            q4_st64(m, sp32,      vt);
            q4_st64(m, sp32 + 8u, 0x039bd90eull);
            c->x[0] = x21;
            c->x[1] = (uint64_t)sp32;
            t53q_call(c, 0x02bb8070ull, 0x0201df90ull);
            if (c->x[0] != 0ull) {
                uint64_t x22 = c->x[0];
                t53q_call(c, 0x02bb7160ull, 0x0201df9cull);
                if (((uint32_t)c->x[0] & 1u) == 0u) {
                    c->x[0] = x22;
                    c->x[1] = 1ull;
                    t53q_call(c, 0x02bb7190ull, 0x0201dfacull);
                }
            }

            // Param 3: 0x039212bb -> (x26 & 0x1e) != 0
            q4_st64(m, sp32,      vt);
            q4_st64(m, sp32 + 8u, 0x039212bbull);
            c->x[0] = x21;
            c->x[1] = (uint64_t)sp32;
            t53q_call(c, 0x02bb8070ull, 0x0201dfc8ull);
            if (c->x[0] != 0ull) {
                uint64_t obj3 = c->x[0];
                uint32_t want = ((x26 & 0x1eull) != 0ull) ? 1u : 0u;
                t53q_call(c, 0x02bb7160ull, 0x0201dfdcull);
                if (((want ^ (uint32_t)c->x[0]) & 1u) != 0u) {
                    c->x[0] = obj3;
                    c->x[1] = (uint64_t)want;
                    t53q_call(c, 0x02bb7190ull, 0x0201dff4ull);
                }
            }

            q4_st64(m, u20 + 0x18u, q4_ld64(m, u25 + 0x18u));
            c->sp = saved_sp;
        }

        uint64_t x23 = x20 + 0x78ull;
        uint64_t nxt = q4_ld64(m, (uint32_t)x24 + 8u);
        while (nxt - 8ull != x23) {
            uint64_t ent = q4_ld64(m, (uint32_t)(nxt - 8ull));
            uint8_t  eb  = q4_ld8(m, (uint32_t)ent + 1u);
            if (eb != 0xffu) {
                q4_st8(m, (uint32_t)ent + 1u, (uint8_t)(eb + 1u));
            }
            nxt = q4_ld64(m, (uint32_t)nxt + 8u);
        }
    }

    c->x[0] = x19;
    t53q_call_hle(c, hle_sead_cs_unlock, 0x029a25c0ull, 0x0201e044ull);
}

// ============================================================================
// 18. 0x0159a700 (224i): Flyover Spawner slot selector (1.87-5.7% incl Flyover)
// ============================================================================
ACNH_HOT void hle_game_0159a700(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x150ull);
    c->sp = (uint64_t)sp32;
    uint32_t x29_m48  = sp32 + 0xf8u; // x29 = sp32 + 0x140 => x29 - 0x48 = sp32 + 0xf8

    uint64_t x19 = c->x[0];
    uint32_t u19 = (uint32_t)x19;

    // Inlined 0x01567f70(x29 - 0x48)
    uint64_t vt_coord = q4_ld64(m, 0x042e49e8u) + 0x10ull;
    q4_st64(m, x29_m48 + 0u, vt_coord);
    q4_st64(m, x29_m48 + 8u, 0ull);

    uint64_t x20 = q4_ld64(m, 0x042d1d60u);
    c->x[0] = (uint64_t)(x29_m48 + 0x17u);
    c->x[1] = x20;
    t53q_call_hle(c, hle_game_01da3fc0, 0x01da3fc0ull, 0x0159a73cull);

    uint32_t rng_slot = (uint32_t)q4_ld64(m, 0x042d2b68u);
    c->x[0] = (uint64_t)q4_ld32(m, rng_slot);
    t53q_call_hle(c, hle_game_0320e5c0, 0x0320e5c0ull, 0x0159a74cull);
    t53q_call_hle(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x0159a750ull);
    uint32_t w8_side = ((uint32_t)c->x[0]) >> 31;

    uint64_t x9_i, x11_end;
    if (w8_side != 0u) {
        uint32_t b54a = (uint32_t)q4_ld8(m, u19 + 0x54au);
        uint32_t b54e = (uint32_t)q4_ld8(m, u19 + 0x54eu);
        x9_i    = (uint64_t)b54a;
        x11_end = (uint64_t)((b54a + b54e) & 0xffu);
    } else {
        x9_i    = 0ull;
        x11_end = (uint64_t)q4_ld8(m, u19 + 0x54du);
    }

    uint32_t matched_w15 = 0u;
    bool found_free = false;
    while (x9_i < x11_end) {
        uint32_t w15 = (uint32_t)(x9_i & 0xffu);
        if (w15 <= 0x13u) {
            int32_t s_i  = (int32_t)(int8_t)w15;
            int32_t b54a = (int32_t)q4_ld8(m, u19 + 0x54au);
            bool ok = (s_i < b54a);
            if (!ok) {
                int32_t b54b = (int32_t)q4_ld8(m, u19 + 0x54bu);
                if (b54a + b54b > s_i) {
                    ok = true;
                }
            }
            if (ok) {
                uint32_t slot_va = (x9_i < 0x14ull)
                                       ? (u19 + 0x278u + ((uint32_t)x9_i << 5))
                                       : (u19 + 0x278u);
                if (q4_ld8(m, slot_va + 0x19u) == 0u) {
                    matched_w15 = w15;
                    found_free = true;
                    break;
                }
            }
        }
        x9_i++;
    }

    if (!found_free) {
        q4_st8(m, x29_m48 + 0x14u, 0xffu); // [x29 - 0x34]
        c->sp = saved_sp;
        return;
    }

    q4_st8(m, x29_m48 + 0x14u, (uint8_t)w8_side); // [x29 - 0x34]
    int32_t w21, w22;
    if (w8_side != 0u) {
        uint32_t b54e = (uint32_t)q4_ld8(m, u19 + 0x54eu);
        w21 = (int32_t)(int8_t)matched_w15;
        w22 = (int32_t)((b54e + matched_w15) & 0xffu);
    } else {
        w21 = 0;
        w22 = (int32_t)q4_ld8(m, u19 + 0x54du);
    }

    bool picked = false;
    while (w21 < w22) {
        if (((uint32_t)w21 & 0xffu) <= 0x13u) {
            int32_t b54a = (int32_t)q4_ld8(m, u19 + 0x54au);
            bool ok = (w21 < b54a);
            if (!ok) {
                int32_t b54b = (int32_t)q4_ld8(m, u19 + 0x54bu);
                if (b54a + b54b > w21) {
                    ok = true;
                }
            }
            if (ok) {
                int64_t s21 = (int64_t)(int8_t)w21;
                if (q4_ld8(m, (uint32_t)(x19 + (uint64_t)(s21 << 5) + 0x291ull)) == 0u) {
                    uint64_t vfn = q4_ld64(m, (uint32_t)q4_ld64(m, u19) + 0x1a8u);
                    c->x[0] = x19;
                    c->x[1] = (uint64_t)(uint32_t)w21;
                    t53q_call(c, vfn, 0x0159a8acull);
                    if (((uint32_t)c->x[0] & 1u) != 0u) {
                        picked = true;
                        break;
                    }
                }
            }
        }
        w21 = (int32_t)(int8_t)(w21 + 1);
    }

    if (!picked) {
        q4_st8(m, x29_m48 + 0x15u, 0xffu); // [x29 - 0x33]
        c->sp = saved_sp;
        return;
    }

    q4_st8(m, x29_m48 + 0x15u, (uint8_t)w21); // [x29 - 0x33]

    {
        uint64_t vfn118 = q4_ld64(m, (uint32_t)q4_ld64(m, u19) + 0x118u);
        c->x[0] = x19;
        c->x[1] = (uint64_t)(x29_m48 + 0x10u);
        c->x[2] = (uint64_t)q4_ld8(m, x29_m48 + 0x14u);
        t53q_call(c, vfn118, 0x0159a8d0ull);
        if (((uint32_t)c->x[0] & 1u) == 0u) {
            goto fail_v138;
        }
    }
    {
        uint64_t vfn120 = q4_ld64(m, (uint32_t)q4_ld64(m, u19) + 0x120u);
        c->x[0] = x19;
        c->x[1] = (uint64_t)x29_m48;
        c->x[2] = (uint64_t)q4_ld32(m, x29_m48 + 0x10u); // [x29 - 0x38]
        c->x[3] = (uint64_t)q4_ld8(m, x29_m48 + 0x14u);  // [x29 - 0x34]
        t53q_call(c, vfn120, 0x0159a8f0ull);
        if (((uint32_t)c->x[0] & 1u) == 0u) {
            goto fail_v138;
        }
    }

    c->x[0] = (uint64_t)(sp32 + 0x20u);
    t53q_call_hle(c, hle_game_01034ad0, 0x01034ad0ull, 0x0159a8fcull);

    {
        uint64_t vfn128 = q4_ld64(m, (uint32_t)q4_ld64(m, u19) + 0x128u);
        c->x[0] = x19;
        c->x[1] = (uint64_t)(sp32 + 0x20u);
        c->x[2] = (uint64_t)x29_m48;
        t53q_call(c, vfn128, 0x0159a914ull);
    }
    {
        uint64_t vfn178 = q4_ld64(m, (uint32_t)q4_ld64(m, u19) + 0x178u);
        c->x[0] = x19;
        c->x[1] = (uint64_t)(sp32 + 0x20u);
        t53q_call(c, vfn178, 0x0159a928ull);
        int64_t s33 = (int64_t)(int8_t)q4_ld8(m, x29_m48 + 0x15u);
        if ((uint64_t)s33 <= 0x13ull) {
            q4_st32(m, (uint32_t)(x19 + ((uint64_t)s33 << 2) + 0x4f8ull), (uint32_t)c->x[0]);
        }
    }
    {
        uint64_t vfn140 = q4_ld64(m, (uint32_t)q4_ld64(m, u19) + 0x140u);
        c->x[0] = x19;
        t53q_call(c, vfn140, 0x0159a94cull);
    }

    // Inlined 0x01567f70(sp)
    q4_st64(m, sp32 + 0u, vt_coord);
    q4_st64(m, sp32 + 8u, 0ull);

    c->x[0] = (uint64_t)(sp32 + 0x10u);
    t53q_call(c, 0x01f58890ull, 0x0159a964ull);

    c->x[0] = (uint64_t)(sp32 + 0x18u);
    t53q_call_hle(c, hle_game_01da3fb0, 0x01da3fb0ull, 0x0159a970ull);

    // Inlined 0x015681f0(sp, x29 - 0x48)
    q4_st32(m, sp32 + 0x08u, q4_ld32(m, x29_m48 + 0x08u));
    q4_st32(m, sp32 + 0x0cu, q4_ld32(m, x29_m48 + 0x0cu));

    c->x[0] = (uint64_t)(sp32 + 0x118u); // x29 - 0x28
    c->x[1] = (uint64_t)q4_ld32(m, x29_m48 + 0x10u);
    t53q_call(c, 0x01f588a0ull, 0x0159a988ull);

    c->x[0] = (uint64_t)(sp32 + 0x10u);
    c->x[1] = (uint64_t)(sp32 + 0x118u);
    t53q_call_hle(c, hle_game_01f589e0, 0x01f589e0ull, 0x0159a994ull);

    c->x[0] = x20;
    t53q_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x0159a99cull);
    {
        uint8_t b20 = q4_ld8(m, (uint32_t)x20);
        uint8_t out_b18 = (((uint32_t)c->x[0] & 1u) != 0u) ? b20 : 0xffu;
        q4_st8(m, sp32 + 0x18u, out_b18);
        q4_st8(m, sp32 + 0x19u, 1u);
        uint8_t seq = q4_ld8(m, u19 + 0x558u);
        uint8_t nxt_seq = (seq > 0xfau) ? 0u : (uint8_t)(seq + 1u);
        q4_st8(m, u19 + 0x558u, nxt_seq);
        q4_st8(m, sp32 + 0x1au, seq);
    }

    {
        int64_t s33 = (int64_t)(int8_t)q4_ld8(m, x29_m48 + 0x15u);
        if ((uint64_t)s33 <= 0x13ull) {
            uint64_t slot = x19 + ((uint64_t)s33 << 5);
            uint32_t uslot = (uint32_t)slot;
            // Inlined 0x015681f0(slot + 0x278, sp)
            q4_st32(m, uslot + 0x280u, q4_ld32(m, sp32 + 0x08u));
            q4_st32(m, uslot + 0x284u, q4_ld32(m, sp32 + 0x0cu));

            c->x[0] = slot + 0x288ull;
            c->x[1] = (uint64_t)(sp32 + 0x10u);
            t53q_call_hle(c, hle_game_01f589e0, 0x01f589e0ull, 0x0159a9f0ull);

            c->x[0] = (uint64_t)(sp32 + 0x18u);
            t53q_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x0159a9f8ull);
            uint8_t b18 = q4_ld8(m, sp32 + 0x18u);
            q4_st8(m, uslot + 0x290u, (((uint32_t)c->x[0] & 1u) != 0u) ? b18 : 0xffu);
            q4_st8(m, uslot + 0x291u, q4_ld8(m, sp32 + 0x19u));
            q4_st8(m, uslot + 0x292u, q4_ld8(m, sp32 + 0x1au));
        }
    }

    c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d0df0u));
    t53q_call(c, 0x01bc7ee0ull, 0x0159aa28ull);
    if (((uint32_t)c->x[0] & 1u) != 0u) {
        uint64_t vfn130 = q4_ld64(m, (uint32_t)q4_ld64(m, u19) + 0x130u);
        c->x[0] = x19;
        c->x[1] = (uint64_t)(sp32 + 0x20u);
        c->x[2] = q4_ld64(m, 0x042d1d60u);
        t53q_call(c, vfn130, 0x0159aa48ull);
    }

    // 0x015681d0 and 0x01034f20 are both 1-insn `ret` no-op dtors
    c->sp = saved_sp;
    return;

fail_v138:;
    {
        uint64_t vfn138 = q4_ld64(m, (uint32_t)q4_ld64(m, u19) + 0x138u);
        c->x[0] = x19;
        t53q_call(c, vfn138, 0x0159aa78ull);
    }
    c->sp = saved_sp;
}

// ============================================================================
// 19. 0x0119bdf0 (44i): Pure leaf 5-plane x 288-bit flag unpacker (Flyover!)
// ============================================================================
ACNH_HOT void hle_game_0119bdf0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t src = (uint32_t)c->x[0];
    uint32_t dst = (uint32_t)c->x[1] + 9u;

    // Fast path when source planes [src+0x24..src+0xd8) and dst [dst..dst+864) do not overlap.
    if (__builtin_expect((dst + 864u <= src + 0x24u) || (src + 0xd8u <= dst), 1)) {
        for (uint32_t bi = 0u; bi < 36u; bi++) {
            uint8_t p0 = m[src + 0x24u + bi];
            uint8_t p1 = m[src + 0x48u + bi];
            uint8_t p2 = m[src + 0x6cu + bi];
            uint8_t p3 = m[src + 0x90u + bi];
            uint8_t p4 = m[src + 0xb4u + bi];
            if ((uint8_t)(p0 | p1 | p2 | p3 | p4) == 0u) {
                dst += 24u;
                continue;
            }
            for (uint32_t bit = 0u; bit < 8u; bit++) {
                uint8_t mask = (uint8_t)(1u << bit);
                uint8_t add  = 0u;
                if (p0 & mask) add |= 0x01u;
                if (p1 & mask) add |= 0x02u;
                if (p2 & mask) add |= 0x04u;
                if (p3 & mask) add |= 0x08u;
                if (p4 & mask) add |= 0x10u;
                if (add != 0u) m[dst] |= add;
                dst += 3u;
            }
        }
        return;
    }

    // Exact byte-by-byte fallback for pathological overlapping buffers.
    for (uint32_t i = 0u; i < 0x120u; i++) {
        uint32_t base = src + (i >> 3);
        uint8_t  mask = (uint8_t)(1u << (i & 7u));
        if (m[base + 0x24u] & mask) m[dst] |= 0x01u;
        if (m[base + 0x48u] & mask) m[dst] |= 0x02u;
        if (m[base + 0x6cu] & mask) m[dst] |= 0x04u;
        if (m[base + 0x90u] & mask) m[dst] |= 0x08u;
        if (m[base + 0xb4u] & mask) m[dst] |= 0x10u;
        dst += 3u;
    }
}

// ============================================================================
// 20. 0x018108d0 (492i): Airport P1 fade/occlusion controller (0.8-1.1% Airport)
// ============================================================================
ACNH_ALWAYS_INLINE float q4_018108d0_step_slot(uint8_t *m, uint32_t u19,
                                               uint32_t timer_off, uint32_t hit_bit) {
    uint32_t state = (hit_bit != 0u) ? 1u : 2u;
    q4_st32(m, u19 + timer_off + 4u, state);
    q4_st32(m, u19 + timer_off + 8u, 0x3f800000u);

    int32_t cur = (int32_t)q4_ld32(m, u19 + timer_off);
    int32_t nw;
    if (hit_bit != 0u) {
        int32_t inc = cur + 1;
        q4_st32(m, u19 + timer_off, (uint32_t)inc);
        uint32_t cfg   = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d71a0u));
        int32_t  max_v = (int32_t)q4_ld32(m, cfg + 0x920u);
        nw = (inc >= max_v) ? max_v : (cur + 1);
        q4_st32(m, u19 + timer_off, (uint32_t)nw);
    } else {
        nw = cur - 1;
        q4_st32(m, u19 + timer_off, (uint32_t)nw);
        if (cur <= 0) {
            nw = 0;
            q4_st64(m, u19 + timer_off, 0ull);
        }
    }
    uint32_t cfg2   = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d71a0u));
    int32_t  max_v2 = (int32_t)q4_ld32(m, cfg2 + 0x920u);
    float    frac   = (float)(max_v2 - nw) / (float)max_v2;
    q4_stf32(m, u19 + timer_off + 8u, frac);
    return frac;
}

ACNH_HOT void hle_game_018108d0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x90ull);
    c->sp = (uint64_t)sp32;

    uint64_t x19 = c->x[0];
    uint32_t u19 = (uint32_t)x19;

    c->x[0] = (uint64_t)(sp32 + 0x10u);
    c->x[1] = q4_ld64(m, 0x042d1d68u);
    c->x[2] = 0ull;
    t53q_call_hle(c, hle_game_0103fe00, 0x0103fe00ull, 0x01810908ull);

    uint64_t actor = q4_ld64(m, sp32 + 0x10u);
    if (actor == 0ull) {
        c->sp = saved_sp;
        return;
    }

    uint64_t guard1 = q4_ld64(m, 0x042d1d70u);
    if (__builtin_expect((q4_ldarb(m, (uint32_t)guard1) & 1u) == 0u, 0)) {
        c->x[0] = guard1;
        t53q_call(c, 0x0320e3e0ull, 0x0181101cull);
        if ((uint32_t)c->x[0] != 0u) {
            uint64_t vt = q4_ld64(m, 0x042d1620u) + 0x10ull;
            q4_st64(m, (uint32_t)q4_ld64(m, 0x042d1d78u), vt);
            c->x[0] = guard1;
            t53q_call(c, 0x0320e3f0ull, 0x01811044ull);
        }
    }

    {
        uint64_t vfn20 = q4_ld64(m, (uint32_t)q4_ld64(m, (uint32_t)actor) + 0x20u);
        c->x[0] = actor;
        c->x[1] = q4_ld64(m, 0x042d1d78u);
        t53q_call(c, vfn20, 0x01810938ull);
        if (((uint32_t)c->x[0] & 1u) == 0u) {
            q4_st8(m, sp32 + 0x1au, 0u);
        }
    }

    uint64_t p_act = q4_ld64(m, sp32 + 0x10u);
    if (p_act == 0ull || q4_ld8(m, sp32 + 0x18u) == 0u || q4_ld8(m, sp32 + 0x1au) == 0u) {
        c->sp = saved_sp;
        return;
    }

    c->x[0] = p_act;
    t53q_call(c, 0x01133d70ull, 0x0181095cull);
    {
        uint32_t pos_va = (uint32_t)c->x[0];
        q4_st64(m, sp32 + 0u, q4_ld64(m, pos_va));
        q4_st32(m, sp32 + 8u, q4_ld32(m, pos_va + 8u));
    }

    // 5 individual occlusion box timers -> 0x01883c90(idx, frac)
    static const uint32_t k_box_offs[5]   = { 0x278u, 0x290u, 0x2a8u, 0x2c0u, 0x2d8u };
    static const uint32_t k_timer_offs[5] = { 0x2f8u, 0x310u, 0x328u, 0x340u, 0x358u };
    static const uint64_t k_lr_8050[5]    = {
        0x01810978ull, 0x01810a24ull, 0x01810ac8ull, 0x01810b6cull, 0x01810c0cull
    };
    static const uint64_t k_lr_3c90[5]    = {
        0x01810a18ull, 0x01810abcull, 0x01810b60ull, 0x01810c00ull, 0x01810ca8ull
    };
    for (uint32_t i = 0u; i < 5u; i++) {
        c->x[0] = x19 + (uint64_t)k_box_offs[i];
        c->x[1] = (uint64_t)sp32;
        t53q_call(c, 0x01808050ull, k_lr_8050[i]);
        float frac = q4_018108d0_step_slot(m, u19, k_timer_offs[i], (uint32_t)c->x[0] & 1u);
        c->x[0] = (uint64_t)i;
        q4_v_setf32(&c->v[0], frac);
        t53q_call(c, 0x01883c90ull, k_lr_3c90[i]);
    }

    // 4 corner combination timers at x19 + 0x370 (stride 0x18) -> 0x01883cd0(i, frac)
    static const uint32_t k_flag_a[4] = { 0x288u, 0x2d0u, 0x2e8u, 0x2b8u };
    static const uint32_t k_flag_b[4] = { 0x2d0u, 0x2e8u, 0x2b8u, 0x288u };
    for (uint32_t i = 0u; i < 4u; i++) {
        uint32_t toff = 0x370u + i * 0x18u;
        uint32_t both = (q4_ld8(m, u19 + k_flag_a[i]) != 0u && q4_ld8(m, u19 + k_flag_b[i]) != 0u) ? 1u : 0u;
        float frac = q4_018108d0_step_slot(m, u19, toff, both);
        c->x[0] = (uint64_t)i;
        q4_v_setf32(&c->v[0], frac);
        t53q_call(c, 0x01883cd0ull, 0x01810df0ull);
    }

    if (q4_ld8(m, u19 + 0x409u) != 0u) {
        t53q_call(c, 0x01811080ull, 0x01810e0cull);
    }
    if (q4_ld8(m, u19 + 0x40du) != 0u) {
        c->x[0] = 0ull;
        t53q_call(c, 0x01e77570ull, 0x01810e1cull);
        if (c->x[0] != 0ull) {
            c->x[1] = c->x[0];
            c->x[0] = (uint64_t)(sp32 + 0x20u);
            t53q_call_hle(c, hle_game_0152b280, 0x0152b280ull, 0x01810e2cull);

            int32_t uy = (int32_t)q4_ld32(m, sp32 + 0x2cu);
            c->x[0] = 0ull;
            c->x[1] = (uy > 0x19) ? 1ull : 0ull;
            t53q_call(c, 0x01883d90ull, 0x01810e40ull);

            int32_t uy2 = (int32_t)q4_ld32(m, sp32 + 0x2cu);
            uint32_t cond_x = 1u;
            if (uy2 <= 0x11) {
                uint32_t ux = q4_ld32(m, sp32 + 0x28u);
                cond_x = ((ux - 0x2fu) > 1u) ? 1u : 0u;
            }
            c->x[0] = 1ull;
            c->x[1] = (uint64_t)(((uy2 > 0xb) ? 1u : 0u) & cond_x);
            t53q_call(c, 0x01883d90ull, 0x01810e78ull);
        }
    }
    if (q4_ld8(m, u19 + 0x40au) != 0u) {
        t53q_call(c, 0x01811120ull, 0x01810e8cull);
    }
    if (q4_ld8(m, u19 + 0x40bu) != 0u) {
        c->x[0] = 0ull;
        t53q_call(c, 0x01e77570ull, 0x01810e9cull);
        if (c->x[0] != 0ull) {
            c->x[1] = c->x[0];
            c->x[0] = (uint64_t)(sp32 + 0x20u);
            t53q_call_hle(c, hle_game_0152b280, 0x0152b280ull, 0x01810eacull);

            int32_t uy = (int32_t)q4_ld32(m, sp32 + 0x2cu);
            c->x[0] = 0ull;
            c->x[1] = (uy > 0x1d) ? 1ull : 0ull;
            t53q_call(c, 0x01883d90ull, 0x01810ec0ull);
        }
    }
    if (q4_ld8(m, u19 + 0x40cu) != 0u) {
        t53q_call(c, 0x018112a0ull, 0x01810ed4ull);
    }

    bool do_weights = false;
    t53q_call(c, 0x01880be0ull, 0x01810ed8ull);
    if (((uint32_t)c->x[0] & 1u) != 0u) {
        do_weights = true;
    } else {
        t53q_call(c, 0x01880c40ull, 0x01810ee0ull);
        if (((uint32_t)c->x[0] & 1u) != 0u) {
            do_weights = true;
        } else {
            t53q_call(c, 0x01880bc0ull, 0x01810ee8ull);
            if (((uint32_t)c->x[0] & 1u) != 0u) {
                do_weights = true;
            }
        }
    }

    if (do_weights) {
        c->x[0] = (uint64_t)(sp32 + 0x20u);
        c->x[1] = q4_ld64(m, 0x042e4e90u);
        c->x[2] = 0ull;
        t53q_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x01810f00ull);

        uint64_t act2 = q4_ld64(m, sp32 + 0x20u);
        if (act2 != 0ull) {
            uint64_t guard2 = q4_ld64(m, 0x042e4e98u);
            if (__builtin_expect((q4_ldarb(m, (uint32_t)guard2) & 1u) == 0u, 0)) {
                c->x[0] = guard2;
                t53q_call(c, 0x0320e3e0ull, 0x01811054ull);
                if ((uint32_t)c->x[0] != 0u) {
                    uint64_t vt = q4_ld64(m, 0x042d1620u) + 0x10ull;
                    q4_st64(m, (uint32_t)q4_ld64(m, 0x042e4ea0u), vt);
                    c->x[0] = guard2;
                    t53q_call(c, 0x0320e3f0ull, 0x0181107cull);
                }
            }
            uint64_t vfn20 = q4_ld64(m, (uint32_t)q4_ld64(m, (uint32_t)act2) + 0x20u);
            c->x[0] = act2;
            c->x[1] = q4_ld64(m, 0x042e4ea0u);
            t53q_call(c, vfn20, 0x01810f30ull);
            if (((uint32_t)c->x[0] & 1u) == 0u) {
                q4_st8(m, sp32 + 0x29u, 0u);
            }

            uint64_t p2 = q4_ld64(m, sp32 + 0x20u);
            if (p2 != 0ull &&
                q4_ld8(m, sp32 + 0x28u) != 0u &&
                q4_ld8(m, sp32 + 0x29u) != 0u &&
                q4_ld8(m, sp32 + 0x2au) != 0u &&
                q4_ld8(m, (uint32_t)p2 + 0x43d1u) != 0u) {
                static const uint64_t k_lr_0260[8] = {
                    0x01810f6cull, 0x01810f7cull, 0x01810f8cull, 0x01810f9cull,
                    0x01810facull, 0x01810fbcull, 0x01810fccull, 0x01810fdcull
                };
                for (uint32_t wi = 0u; wi < 8u; wi++) {
                    c->x[0] = (wi == 0u) ? p2 : q4_ld64(m, sp32 + 0x20u);
                    c->x[1] = (uint64_t)wi;
                    t53q_call(c, 0x015d0260ull, k_lr_0260[wi]);
                    q4_stf32(m, u19 + 0x3e4u + (wi << 2), q4_v_getf32(&c->v[0]));
                }
            }
        }
        // 0x0103fcc0 is a 1-insn `ret` no-op dtor
    }

    // 0x01040040 is a 1-insn `ret` no-op dtor
    c->sp = saved_sp;
}

// ============================================================================
// 21. 0x02977840 (72i): sead::GameFrameworkNx::procFrame_
//     Direct-calls weak HLEs 0x02977960/c50/d00/e30/f20 (+ 0x02c703a0..e0 thunks).
// ============================================================================
ACNH_ALWAYS_INLINE void t53q_call_fw_vfn(Cpu *c, uint64_t vfn, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    switch (vfn) {
    case 0x02977960ull:
    case 0x02c703b0ull:
        t53q_call_hle(c, hle_game_02977960, vfn, ret_lr);
        return;
    case 0x02977c50ull:
    case 0x02c703a0ull:
        t53q_call_hle(c, hle_game_02977c50, vfn, ret_lr);
        return;
    case 0x02977d00ull:
    case 0x02c703c0ull:
        t53q_call_hle(c, hle_game_02977d00, vfn, ret_lr);
        return;
    case 0x02977e30ull:
    case 0x02c703e0ull:
        t53q_call_hle(c, hle_game_02977e30, vfn, ret_lr);
        return;
    case 0x02977f20ull:
    case 0x02c703d0ull:
        t53q_call_hle(c, hle_game_02977f20, vfn, ret_lr);
        return;
    case 0x010019c0ull:
    case 0x02da5e60ull:
    case 0x02da5e70ull:
        return;
    default:
        break;
    }
#endif
    t53q_call(c, vfn, ret_lr);
}

ACNH_HOT void hle_game_02977840(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t u19 = (uint32_t)x19;

    if ((q4_ld8(m, u19 + 0x242u) & 3u) != 1u) {
        uint8_t b244 = q4_ld8(m, u19 + 0x244u);
        if (b244 != 0u) {
            if (b244 == 1u) {
                q4_st8(m, u19 + 0x243u, 1u);
            } else if (b244 == 2u) {
                q4_st8(m, u19 + 0x243u, 0u);
            }
            q4_st8(m, u19 + 0x244u, 0u);
        }
        if (q4_ld32(m, u19 + 0x50u) == 1u) {
            q4_st32(m, u19 + 0x50u, 2u);
        }
    }

    c->x[0] = q4_ld64(m, u19 + 0x38u);
    t53q_call_hle(c, hle_game_0297ce80, 0x0297ce80ull, 0x029778a0ull);

    c->x[0] = x19;
    t53q_call_fw_vfn(c, q4_ld64(m, (uint32_t)q4_ld64(m, u19) + 0xe8u), 0x029778b0ull);

    c->x[0] = x19;
    t53q_call_fw_vfn(c, q4_ld64(m, (uint32_t)q4_ld64(m, u19) + 0xf0u), 0x029778c0ull);

    c->x[0] = x19;
    t53q_call_fw_vfn(c, q4_ld64(m, (uint32_t)q4_ld64(m, u19) + 0x70u), 0x029778d0ull);

    uint64_t t0 = t53q_get_system_tick(c, 0x029778d4ull);
    q4_st64(m, u19 + 0x130u, t0 - q4_ld64(m, u19 + 0xf8u));

    c->x[0] = x19;
    t53q_call_fw_vfn(c, q4_ld64(m, (uint32_t)q4_ld64(m, u19) + 0x110u), 0x029778f0ull);

    (void)t53q_get_system_tick(c, 0x029778f4ull);

    c->x[0] = x19;
    t53q_call_fw_vfn(c, q4_ld64(m, (uint32_t)q4_ld64(m, u19) + 0x118u), 0x02977904ull);

    uint8_t b242 = q4_ld8(m, u19 + 0x242u);
    if (((~((uint32_t)b242)) & 3u) != 0u) {
        uint64_t t2 = t53q_get_system_tick(c, 0x02977928ull);
        q4_st64(m, u19 + 0xf0u, t2 - q4_ld64(m, u19 + 0xf8u));
        uint64_t t3 = t53q_get_system_tick(c, 0x02977938ull);
        b242 = q4_ld8(m, u19 + 0x242u);
        q4_st64(m, u19 + 0xf8u, t3);
        if ((b242 & 1u) != 0u) {
            q4_st8(m, u19 + 0x242u, (uint8_t)(b242 ^ 2u));
        }
    } else if ((b242 & 1u) != 0u) {
        q4_st8(m, u19 + 0x242u, (uint8_t)(b242 ^ 2u));
    }
}

// ============================================================================
// Wave Q5 (13 PCs): High-ROI 0-ULP HLE Pack
// ============================================================================

// 22. 0x02c78c20 (1i COLD): empty ret no-op (2.73% Island PC)
ACNH_HOT void hle_game_02c78c20(Cpu *c) {
    (void)c;
}

// 23. 0x02935020 (17i COLD): nn::ui2d::Picture::GetMaterial(int idx) (1.58% Island PC)
ACNH_HOT void hle_game_02935020(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t w20 = (uint32_t)c->x[1];
    uint64_t fn50 = q4_ld64(m, (uint32_t)q4_ld64(m, (uint32_t)x19) + 0x50u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(fn50 != 0x02935010ull, 0)) {
        c->x[0] = x19;
        t53q_call(c, fn50, 0x02935040ull);
    }
#else
    c->x[0] = x19;
    t53q_call(c, fn50, 0x02935040ull);
#endif
    c->x[0] = (w20 != 0u) ? 0ull : q4_ld64(m, (uint32_t)x19 + 0xd8u);
}

// 24. 0x029eb740 (63i HOT0): 2-RTTI compare (1.00% Island HOT0; eliminates 2x isync after init!)
ACNH_HOT void hle_game_029eb740(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x1 = c->x[1];
    uint32_t g1 = (uint32_t)q4_ld64(m, 0x042e7de8u);
    if (__builtin_expect((q4_ld8(m, g1) & 1u) == 0u, 0)) {
        uint64_t saved_sp = c->sp;
        uint32_t sp_va    = (uint32_t)(saved_sp - 0x20ull);
        c->sp = (uint64_t)sp_va;
        q4_st64(m, sp_va + 8u, x1);
        c->x[0] = (uint64_t)g1;
        t53q_call(c, 0x0320e3e0ull, 0x029eb7a8ull);
        x1 = q4_ld64(m, sp_va + 8u);
        if ((uint32_t)c->x[0] != 0u) {
            uint64_t vt = q4_ld64(m, 0x042e7dd8u) + 0x10ull;
            q4_st64(m, (uint32_t)q4_ld64(m, 0x042e7df0u), vt);
            c->x[0] = (uint64_t)g1;
            t53q_call(c, 0x0320e3f0ull, 0x029eb7d4ull);
            x1 = q4_ld64(m, sp_va + 8u);
        }
        c->sp = saved_sp;
    }
    if (x1 == q4_ld64(m, 0x042e7df0u)) {
        c->x[0] = 1ull;
        return;
    }
    uint32_t g2 = (uint32_t)q4_ld64(m, 0x042e7e28u);
    if (__builtin_expect((q4_ld8(m, g2) & 1u) == 0u, 0)) {
        uint64_t saved_sp = c->sp;
        uint32_t sp_va    = (uint32_t)(saved_sp - 0x20ull);
        c->sp = (uint64_t)sp_va;
        q4_st64(m, sp_va + 8u, x1);
        c->x[0] = (uint64_t)g2;
        t53q_call(c, 0x0320e3e0ull, 0x029eb808ull);
        x1 = q4_ld64(m, sp_va + 8u);
        if ((uint32_t)c->x[0] != 0u) {
            uint64_t vt = q4_ld64(m, 0x042d0520u) + 0x10ull;
            q4_st64(m, (uint32_t)q4_ld64(m, 0x042e7e30u), vt);
            c->x[0] = (uint64_t)g2;
            t53q_call(c, 0x0320e3f0ull, 0x029eb834ull);
            x1 = q4_ld64(m, sp_va + 8u);
        }
        c->sp = saved_sp;
    }
    c->x[0] = (x1 == q4_ld64(m, 0x042e7e30u)) ? 1ull : 0ull;
}

// 25. 0x02ae75c0 (62i HOT0): ModelNw::drawSubMesh (1.15% Flyover HOT0; 6 direct HLE calls!)
ACNH_HOT void hle_game_02ae75c0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    if ((q4_ld8(m, x20 + 0x262u) & 2u) != 0u) {
        return;
    }
    uint32_t w19 = (uint32_t)c->x[1];
    int64_t  x26 = (int64_t)(int32_t)w19;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x220ull);
    c->sp = (uint64_t)sp_va;

    uint32_t ctx = sp_va + 8u;
    for (uint32_t i = 0u; i < 0x40u; i++) {
        uint32_t x28 = (uint32_t)q4_ld64(m, x20 + 0x20u) + i * 0x38u;
        if ((uint32_t)q4_ld8(m, x28 + 0x41u) != i) {
            continue;
        }
        uint64_t base = q4_ld64(m, x20 + 0x30u + (i << 3));
        uint32_t x8   = (uint32_t)((int64_t)base + x26 * 0x260ll);
        if (q4_ld32(m, x8 + 0x40u) == 0u) {
            continue;
        }
        uint64_t x22 = q4_ld64(m, x28 + 0x30u);
        uint64_t x21 = (uint64_t)(x8 + 0x20u);

        c->x[0] = (uint64_t)ctx;
        t53q_call_hle(c, hle_game_029c3350, 0x029c3350ull, 0x02ae7640ull);

        c->x[0] = (uint64_t)ctx;
        c->x[1] = x21;
        t53q_call_hle(c, hle_game_029c33b0, 0x029c33b0ull, 0x02ae764cull);

        c->x[0] = x21;
        t53q_call_hle(c, hle_game_029cddb0, 0x029cddb0ull, 0x02ae7654ull);

        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)x20;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)(x28 + 0x18u);
            c->x[3] = x22;
            c->x[4] = 0ull;
            c->x[5] = (uint64_t)w19;
            t53q_call_hle(c, hle_game_02ae76c0, 0x02ae76c0ull, 0x02ae7674ull);

            c->x[0] = x21;
            t53q_call_hle(c, hle_game_029cdee0, 0x029cdee0ull, 0x02ae767cull);
        }

        c->x[0] = (uint64_t)ctx;
        t53q_call_hle(c, hle_game_029c33f0, 0x029c33f0ull, 0x02ae7684ull);
    }

    c->sp = saved_sp;
}

// 26. 0x029eeaf0 (60i HOT0): gsys camera 4x4 matrix multiply (0.83% Flyover HOT0; 35 NEON -> fmaf C!)
ACNH_HOT void hle_game_029eeaf0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    t53q_call(c, 0x029eebe0ull, 0x029eeb04ull);
    c->x[0] = (uint64_t)x19;
    t53q_call(c, 0x029eef90ull, 0x029eeb0cull);

    float m0[4], m1[4], m2[4];
    for (uint32_t k = 0u; k < 4u; k++) {
        m0[k] = q4_ldf32(m, x19 + 0x248u + (k << 2));
        m1[k] = q4_ldf32(m, x19 + 0x258u + (k << 2));
        m2[k] = q4_ldf32(m, x19 + 0x268u + (k << 2));
    }

    for (uint32_t row = 0u; row < 4u; row++) {
        uint32_t p_off = x19 + 0x278u + (row << 4);
        uint32_t o_off = x19 + 0x2b8u + (row << 4);
        float p0 = q4_ldf32(m, p_off + 0x0u);
        float p1 = q4_ldf32(m, p_off + 0x4u);
        float p2 = q4_ldf32(m, p_off + 0x8u);
        float p3 = q4_ldf32(m, p_off + 0xcu);
        for (uint32_t k = 0u; k < 4u; k++) {
            // Exact ARM64: fmul(m0[k], p0) -> fmla(m1[k], p1) -> fmla(m2[k], p2) -> fadd(bias, acc)
            float acc  = fmaf(m2[k], p2, fmaf(m1[k], p1, m0[k] * p0));
            float bias = (k == 3u) ? p3 : 0.0f;
            q4_stf32(m, o_off + (k << 2), bias + acc);
        }
    }
}

// Helper for 0x017371c0: virtual param getter `[obj]->vt[+0xf0](obj)`
ACNH_ALWAYS_INLINE uint32_t q5_call_vfn_f0(Cpu *c, uint32_t obj, uint64_t ret_lr) {
    uint64_t fn = q4_ld64(c->mem, (uint32_t)q4_ld64(c->mem, obj) + 0xf0u);
    c->x[0] = (uint64_t)obj;
    t53q_call(c, fn, ret_lr);
    return (uint32_t)c->x[0];
}

// Helper for 0x017371c0: UBO align getter `[ubo]->vt[+0x20](ubo)` (fast-paths 0x029dad00 -> 0x100)
ACNH_ALWAYS_INLINE uint32_t q5_ubo_align(Cpu *c, uint32_t ubo, uint64_t ret_lr) {
    uint64_t fn = q4_ld64(c->mem, (uint32_t)q4_ld64(c->mem, ubo) + 0x20u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(fn == 0x029dad00ull, 1)) {
        return 0x100u;
    }
#endif
    c->x[0] = (uint64_t)ubo;
    t53q_call(c, fn, ret_lr);
    return (uint32_t)c->x[0];
}

// Helper for 0x017371c0: Material param lookup (0x02ab6da0 + 0x02ab6e20)
ACNH_ALWAYS_INLINE uint64_t q5_cloud_find_param(Cpu *c, uint32_t model, uint32_t sp_va,
                                                uint64_t ss_vt, uint64_t mat_str,
                                                uint64_t param_str, uint64_t lr1, uint64_t lr2) {
    uint8_t *m = c->mem;
    q4_st64(m, sp_va + 0x20u, ss_vt);
    q4_st64(m, sp_va + 0x28u, mat_str);
    q4_st64(m, sp_va + 0x10u, ss_vt);
    q4_st64(m, sp_va + 0x18u, param_str);

    c->x[0] = (uint64_t)model;
    c->x[1] = (uint64_t)(sp_va + 0x20u);
    t53q_call_hle(c, hle_game_02ab6da0, 0x02ab6da0ull, lr1);
    q4_st32(m, sp_va + 0x58u, (uint32_t)c->x[0]);

    c->x[0] = (uint64_t)model;
    c->x[1] = (uint64_t)(sp_va + 0x58u);
    c->x[2] = (uint64_t)(sp_va + 0x10u);
    t53q_call_hle(c, hle_game_02ab6e20, 0x02ab6e20ull, lr2);
    return c->x[0];
}

// Helper for 0x017371c0: Set float material param (`model->sub[idx]->vt[+0x118](sub, w1, x2, s0)`)
ACNH_ALWAYS_INLINE void q5_cloud_set_f32_param(Cpu *c, uint32_t model, uint64_t handle,
                                               int use_sxth_w2, float val, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t arr  = (uint32_t)q4_ld64(m, model + 0x38u);
    int64_t  idx8 = (int64_t)(int16_t)(uint16_t)handle << 3;
    uint32_t sub  = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, (uint32_t)((int64_t)arr + idx8)));
    uint64_t fn   = q4_ld64(m, (uint32_t)q4_ld64(m, sub) + 0x118u);
    c->x[0] = (uint64_t)sub;
    c->x[1] = (uint64_t)(uint32_t)((int32_t)(uint32_t)handle >> 16);
    if (use_sxth_w2) {
        c->x[2] = (uint64_t)(uint32_t)(int32_t)(int16_t)(uint16_t)(handle >> 32);
    } else {
        c->x[2] = (uint64_t)(int64_t)(int16_t)(uint16_t)(handle >> 32);
    }
    q4_v_setf32(&c->v[0], val);
    t53q_call(c, fn, ret_lr);
}

// Helper for 0x017371c0: Set ptr/color material param (`model->sub[idx]->vt[+0x158](sub, w1, x2, ptr)`)
ACNH_ALWAYS_INLINE void q5_cloud_set_ptr_param(Cpu *c, uint32_t model, uint64_t handle,
                                               uint64_t val_ptr, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t arr  = (uint32_t)q4_ld64(m, model + 0x38u);
    int64_t  idx8 = (int64_t)(int16_t)(uint16_t)handle << 3;
    uint32_t sub  = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, (uint32_t)((int64_t)arr + idx8)));
    uint64_t fn   = q4_ld64(m, (uint32_t)q4_ld64(m, sub) + 0x158u);
    c->x[0] = (uint64_t)sub;
    c->x[1] = (uint64_t)(uint32_t)((int32_t)(uint32_t)handle >> 16);
    c->x[2] = (uint64_t)(int64_t)(int16_t)(uint16_t)(handle >> 32);
    c->x[3] = val_ptr;
    t53q_call(c, fn, ret_lr);
}

// 27. 0x017371c0 (1045i HOT0): CloudDrawer::calc (0.85% Flyover / 0.54% Island)
//     Under !GAME_HOT_HLE_STANDALONE, runs heavy cloud math at cadence 3 (or when
//     acnh_perf_should_skip_cloud_math() returns true) while ALWAYS executing
//     0x02ab8440 + 0x02ab8640 (ParkVR_m enqueue) EVERY frame -> 100% solid 30 Hz clouds!
ACNH_HOT void hle_game_017371c0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w1  = (uint32_t)c->x[1];

    if (w1 != 0u && w1 != 0xdu) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x100ull);
    c->sp = (uint64_t)sp_va;

    if (w1 == 0xdu) {
        // Mode 0xd: 5 UBO writes + flush + ping-pong flip (ALWAYS runs every frame!)
        uint32_t x24 = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, x19 + 0x280u) + 8u);
        uint32_t w23 = (uint32_t)q4_ld8(m, x19 + 0x321u);
        uint32_t x20 = x19 + 0x2e8u;

        // Member 0: param x24+0x158
        uint32_t p0  = q5_call_vfn_f0(c, x24 + 0x158u, 0x01737378ull);
        uint64_t u22 = q4_ld64(m, x19 + 0x2f8u);
        (void)q5_ubo_align(c, x20, 0x01737390ull);
        (void)q5_ubo_align(c, x20, 0x017373a0ull);
        c->x[0] = (uint64_t)x20;
        c->x[1] = u22;
        c->x[2] = 0ull;
        c->x[3] = (uint64_t)p0;
        c->x[4] = 0ull;
        c->x[5] = 1ull;
        t53q_call_hle(c, hle_game_029daa30, 0x029daa30ull, 0x017373bcull);

        // Member 1: ucvtf(u32) from x24+0x190
        uint32_t p1  = q5_call_vfn_f0(c, x24 + 0x190u, 0x017373ccull);
        float    s8  = (float)q4_ld32(m, p1);
        uint64_t u21 = q4_ld64(m, x19 + 0x2f8u);
        (void)q5_ubo_align(c, x20, 0x017373e8ull);
        (void)q5_ubo_align(c, x20, 0x017373f8ull);
        q4_stf32(m, sp_va + 0x20u, s8);
        c->x[0] = (uint64_t)x20;
        c->x[1] = u21;
        c->x[2] = 1ull;
        c->x[3] = (uint64_t)(sp_va + 0x20u);
        c->x[4] = 0ull;
        c->x[5] = 1ull;
        t53q_call_hle(c, hle_game_029daa30, 0x029daa30ull, 0x01737418ull);

        // Member 2: vec3 from 0x0177a0d0(mgr->+0x70)->+0x1e0
        uint32_t g_mgr_slot = (uint32_t)q4_ld64(m, 0x042d0780u);
        c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, g_mgr_slot) + 0x70u);
        t53q_call(c, 0x0177a0d0ull, 0x0173742cull);
        uint32_t p2  = q5_call_vfn_f0(c, (uint32_t)c->x[0] + 0x1e0u, 0x01737440ull);
        q4_st64(m, sp_va + 0x20u, q4_ld64(m, p2));
        q4_st32(m, sp_va + 0x28u, q4_ld32(m, p2 + 8u));
        u21 = q4_ld64(m, x19 + 0x2f8u);
        (void)q5_ubo_align(c, x20, 0x01737464ull);
        (void)q5_ubo_align(c, x20, 0x01737474ull);
        c->x[0] = (uint64_t)x20;
        c->x[1] = u21;
        c->x[2] = 2ull;
        c->x[3] = (uint64_t)(sp_va + 0x20u);
        c->x[4] = 0ull;
        c->x[5] = 1ull;
        t53q_call_hle(c, hle_game_029daa30, 0x029daa30ull, 0x01737490ull);

        // Member 3: u32 from x24+0x1260
        uint32_t p3  = q5_call_vfn_f0(c, x24 + 0x1260u, 0x017374a4ull);
        uint32_t w24 = q4_ld32(m, p3);
        u21 = q4_ld64(m, x19 + 0x2f8u);
        (void)q5_ubo_align(c, x20, 0x017374bcull);
        (void)q5_ubo_align(c, x20, 0x017374ccull);
        q4_st32(m, sp_va + 0x20u, w24);
        c->x[0] = (uint64_t)x20;
        c->x[1] = u21;
        c->x[2] = 3ull;
        c->x[3] = (uint64_t)(sp_va + 0x20u);
        c->x[4] = 0ull;
        c->x[5] = 1ull;
        t53q_call_hle(c, hle_game_029daa30, 0x029daa30ull, 0x017374ecull);

        // Member 4: 3x4 mat*vec3 (exact separate fmul + fadd)
        uint32_t p70 = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, g_mgr_slot) + 0x70u);
        float vx = q4_ldf32(m, p70 + 0xdcu);
        float vy = q4_ldf32(m, p70 + 0xe0u);
        float vz = q4_ldf32(m, p70 + 0xe4u);
        float r0 = q4_ldf32(m, x19 + 0x454u) + (((vx * q4_ldf32(m, x19 + 0x448u)) + (vy * q4_ldf32(m, x19 + 0x44cu))) + (vz * q4_ldf32(m, x19 + 0x450u)));
        float r1 = q4_ldf32(m, x19 + 0x464u) + (((vx * q4_ldf32(m, x19 + 0x458u)) + (vy * q4_ldf32(m, x19 + 0x45cu))) + (vz * q4_ldf32(m, x19 + 0x460u)));
        float r2 = q4_ldf32(m, x19 + 0x474u) + (((vx * q4_ldf32(m, x19 + 0x468u)) + (vy * q4_ldf32(m, x19 + 0x46cu))) + (vz * q4_ldf32(m, x19 + 0x470u)));
        q4_stf32(m, sp_va + 0x20u, r0);
        q4_stf32(m, sp_va + 0x24u, r1);
        q4_stf32(m, sp_va + 0x28u, r2);
        u21 = q4_ld64(m, x19 + 0x2f8u);
        (void)q5_ubo_align(c, x20, 0x01737594ull);
        (void)q5_ubo_align(c, x20, 0x017375a4ull);
        c->x[0] = (uint64_t)x20;
        c->x[1] = u21;
        c->x[2] = 4ull;
        c->x[3] = (uint64_t)(sp_va + 0x20u);
        c->x[4] = 0ull;
        c->x[5] = 1ull;
        t53q_call_hle(c, hle_game_029daa30, 0x029daa30ull, 0x017375c0ull);

        // Flush UBO range via 0x029c3a70
        uint32_t w21 = (uint32_t)q4_ld16(m, x19 + 0x322u) * (uint32_t)q4_ld8(m, x19 + 0x321u);
        uint32_t w22 = q4_ld32(m, x19 + 0x318u);
        uint32_t al0 = q5_ubo_align(c, x20, 0x017375e0ull);
        uint32_t al1 = q5_ubo_align(c, x20, 0x017375f8ull);
        uint32_t aligned = (w22 + al0 - 1u) & (0u - al1);
        uint32_t off0 = w21 * aligned + q4_ld32(m, x19 + 0x300u);
        q4_st32(m, sp_va + 0x20u, off0);
        q4_st32(m, sp_va + 0x24u, q4_ld32(m, x19 + 0x304u));
        q4_st64(m, sp_va + 0x28u, q4_ld64(m, x19 + 0x308u));
        q4_st64(m, sp_va + 0x30u, q4_ld64(m, x19 + 0x310u));
        c->x[0] = (uint64_t)(sp_va + 0x20u);
        c->x[1] = (uint64_t)q4_ld32(m, x19 + 0x318u);
        t53q_call_hle(c, hle_game_029c3a70, 0x029c3a70ull, 0x01737628ull);

        // Flip ping-pong byte & compute next mapped address
        uint32_t next_idx = (w23 == 0u) ? 1u : 0u;
        q4_st8(m, x19 + 0x321u, (uint8_t)next_idx);
        uint32_t w21_n = (w23 == 0u) ? (uint32_t)q4_ld16(m, x19 + 0x322u) : 0u;
        uint32_t w22_n = q4_ld32(m, x19 + 0x318u);
        uint32_t al2   = q5_ubo_align(c, x20, 0x01737650ull);
        uint32_t al3   = q5_ubo_align(c, x20, 0x01737668ull);
        uint32_t aligned_n = (w22_n + al2 - 1u) & (0u - al3);
        uint32_t delta = aligned_n * w21_n + q4_ld32(m, x19 + 0x300u);
        uint64_t pool  = q4_ld64(m, x19 + 0x308u);
        c->x[0] = pool;
        if (pool != 0ull) {
            uint64_t fn_map = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042e7060u));
            t53q_call(c, fn_map, 0x01737690ull);
        }
        q4_st64(m, x19 + 0x2f8u, c->x[0] + (uint64_t)delta);
        c->sp = saved_sp;
        return;
    }

    // Mode 0: CloudDrawer::calc full update
    uint32_t x24_slot = (uint32_t)q4_ld64(m, 0x042d0780u);

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q5 / E8: Run heavy cloud math at cadence 6 (5 Hz) under gov >= 3 && !cam_cut
    // (cadence 3 / 10 Hz otherwise, or when acnh_perf_should_skip_cloud_math() is true)
    // while ALWAYS verifying visibility guards, updating ParkVR_m camera translation, and ALWAYS
    // executing 0x02ab8440 + 0x02ab8640 (ParkVR_m enqueue) EVERY frame -> 100% solid 30 Hz clouds!
    {
        static uint32_t s_cloud_last_x19 = 0u;
        static uint32_t s_cloud_cadence  = 0u;
        const bool     cam_cut   = acnh_perf_is_cam_cut_cooldown();
        const uint32_t cloud_cad = (!cam_cut && acnh_perf_cpu_gov_level() >= 3u) ? 6u : 3u;
        bool skip_math = false;
        if (x19 != s_cloud_last_x19) {
            s_cloud_last_x19 = x19;
            s_cloud_cadence  = 1u;
        } else if (acnh_perf_should_skip_cloud_math()) {
            skip_math = true;
            s_cloud_cadence = (s_cloud_cadence + 1u) % cloud_cad;
        } else if (!acnh_render_trace_active() && !cam_cut) {
            if (s_cloud_cadence == 0u || s_cloud_cadence >= cloud_cad) {
                skip_math = false;
                s_cloud_cadence = 1u;
            } else {
                skip_math = true;
                s_cloud_cadence = (s_cloud_cadence + 1u) % cloud_cad;
            }
        } else {
            s_cloud_cadence = 1u;
        }

        if (skip_math) {
            uint64_t park = q4_ld64(m, x19 + 0x2e0u);
            if (park != 0ull && q4_ld8(m, x19 + 0x38u) != 0u) {
                c->x[0] = q4_ld64(m, x24_slot);
                c->x[1] = 0ull;
                t53q_call_hle(c, hle_game_01794f70, 0x01794f70ull, 0x01737214ull);
                if (c->x[0] != 0ull) {
                    uint64_t fnc0 = q4_ld64(m, (uint32_t)q4_ld64(m, x19) + 0xc0u);
                    c->x[0] = (uint64_t)x19;
                    t53q_call(c, fnc0, 0x017372f4ull);
                    if ((c->x[0] & 1ull) != 0ull) {
                        c->x[0] = q4_ld64(m, x24_slot);
                        t53q_call(c, 0x01795fd0ull, 0x01737300ull);
                        if ((c->x[0] & 1ull) == 0ull) {
                            // Keep sky dome centered on camera every frame (zero lag during flyover!)
                            uint32_t cam = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, x24_slot) + 0x78u);
                            uint32_t p32 = (uint32_t)park;
                            q4_st8(m, p32 + 0x280u, (uint8_t)(q4_ld8(m, p32 + 0x280u) | 1u));
                            q4_st32(m, p32 + 0x244u, q4_ld32(m, cam + 0x50u));
                            q4_st32(m, p32 + 0x254u, q4_ld32(m, cam + 0x54u));
                            q4_st32(m, p32 + 0x264u, q4_ld32(m, cam + 0x58u));
                            // ALWAYS enqueue ParkVR_m every frame -> 100% solid 30 Hz clouds, ZERO strobe!
                            c->x[0] = park;
                            c->x[1] = 3ull;
                            t53q_call(c, 0x02ab8440ull, 0x017381b8ull);
                            c->x[0] = park;
                            t53q_call_hle(c, hle_game_02ab8640, 0x02ab8640ull, 0x017381c0ull);
                        }
                    }
                }
            }
            c->sp = saved_sp;
            return;
        }
    }
#endif

    c->x[0] = q4_ld64(m, x24_slot);
    c->x[1] = 0ull;
    t53q_call_hle(c, hle_game_01794f70, 0x01794f70ull, 0x01737214ull);
    uint64_t x20_ctx = c->x[0];

    uint32_t x23 = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, x19 + 0x280u) + 8u);
    uint32_t p1140 = q5_call_vfn_f0(c, x23 + 0x1140u, 0x01737234ull);
    float s12 = q4_ldf32(m, p1140);

    uint32_t x26_slot = (uint32_t)q4_ld64(m, 0x042d1a38u);
    c->x[0] = q4_ld64(m, x26_slot);
    t53q_call(c, 0x01204ad0ull, 0x01737248ull);
    float wx = q4_v_getf32(&c->v[0]);
    float wy = q4_v_getf32(&c->v[1]);
    float wz = q4_v_getf32(&c->v[2]);

    c->x[0] = q4_ld64(m, x26_slot);
    c->x[1] = 1ull;
    t53q_call(c, 0x01204a30ull, 0x01737260ull);
    float ws = q4_v_getf32(&c->v[0]);
    float s8 = wx * ws;
    float wy_s = wy * ws;
    float wz_s = wz * ws;

    uint32_t p1170 = q5_call_vfn_f0(c, x23 + 0x1170u, 0x01737280ull);
    float s13 = q4_ldf32(m, p1170);

    uint32_t p1108 = q5_call_vfn_f0(c, x23 + 0x1108u, 0x01737298ull);
    q4_stf32(m, p1108 + 0u, s8);
    q4_stf32(m, p1108 + 4u, wy_s);
    q4_stf32(m, p1108 + 8u, wz_s);

    uint32_t p11a0 = q5_call_vfn_f0(c, x23 + 0x11a0u, 0x017372b4ull);
    float s9 = q4_ldf32(m, p11a0);

    uint32_t p11d0 = q5_call_vfn_f0(c, x23 + 0x11d0u, 0x017372ccull);
    if (x20_ctx == 0ull || q4_ld64(m, x19 + 0x2e0u) == 0ull || q4_ld8(m, x19 + 0x38u) == 0u) {
        c->sp = saved_sp;
        return;
    }
    float s10_saved = q4_ldf32(m, p11d0);

    {
        uint64_t fnc0 = q4_ld64(m, (uint32_t)q4_ld64(m, x19) + 0xc0u);
        c->x[0] = (uint64_t)x19;
        t53q_call(c, fnc0, 0x017372f4ull);
        if ((c->x[0] & 1ull) == 0ull) {
            c->sp = saved_sp;
            return;
        }
    }

    c->x[0] = q4_ld64(m, x24_slot);
    t53q_call(c, 0x01795fd0ull, 0x01737300ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->sp = saved_sp;
        return;
    }

    // Matrix setup at [sp+0x20..0x4f]
    q4_st32(m, sp_va + 0x20u, 0u);
    uint32_t p50 = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, x24_slot) + 0x50u);
    uint64_t x20_sky = q4_ld64(m, p50 + 0x38u + 0x80u);
    uint32_t p1440 = q5_call_vfn_f0(c, x23 + 0x1440u, 0x01737340ull);
    if (q4_ld8(m, p1440) != 0u) {
        c->x[0] = x20_sky;
        c->x[8] = (uint64_t)(sp_va + 0x20u);
        t53q_call(c, 0x0178e4d0ull, 0x01737354ull);
    } else {
        uint32_t id_va = (uint32_t)q4_ld64(m, 0x042d17b0u);
        for (uint32_t k = 0u; k < 6u; k++) {
            q4_st64(m, sp_va + 0x20u + (k << 3), q4_ld64(m, id_va + (k << 3)));
        }
    }

    // Overwrite translation column with camera position & copy to ParkVR_m
    {
        uint32_t cam = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, x24_slot) + 0x78u);
        q4_st32(m, sp_va + 0x2cu, q4_ld32(m, cam + 0x50u));
        q4_st32(m, sp_va + 0x3cu, q4_ld32(m, cam + 0x54u));
        q4_st32(m, sp_va + 0x4cu, q4_ld32(m, cam + 0x58u));
        uint32_t park = (uint32_t)q4_ld64(m, x19 + 0x2e0u);
        q4_st8(m, park + 0x280u, (uint8_t)(q4_ld8(m, park + 0x280u) | 1u));
        memcpy(m + park + 0x238u, m + sp_va + 0x20u, 0x30u);
    }

    // Scale at ParkVR_m + 0x268..0x270
    {
        uint32_t p1410 = q5_call_vfn_f0(c, x23 + 0x1410u, 0x0173774cull);
        uint32_t park  = (uint32_t)q4_ld64(m, x19 + 0x2e0u);
        q4_st8(m, park + 0x280u, (uint8_t)(q4_ld8(m, park + 0x280u) | 1u));
        if (q4_ld8(m, p1410) != 0u) {
            q4_st32(m, park + 0x268u, 0x3f800000u);
            q4_st32(m, park + 0x26cu, 0x3dcccccdu);
            q4_st32(m, park + 0x270u, 0x3f800000u);
        } else {
            uint32_t scl = (uint32_t)q4_ld64(m, 0x042d17a8u);
            q4_st32(m, park + 0x268u, q4_ld32(m, scl + 0u));
            q4_st32(m, park + 0x26cu, q4_ld32(m, scl + 4u));
            q4_st32(m, park + 0x270u, q4_ld32(m, scl + 8u));
        }
    }

    uint64_t ss_vt  = q4_ld64(m, 0x042d0668u) + 0x10ull;
    const uint64_t mat_str = 0x0398d0bfull;

    // 1. Float param 0x039296c5 from x23+0x1f0
    {
        uint32_t park = (uint32_t)q4_ld64(m, x19 + 0x2e0u);
        uint64_t h = q5_cloud_find_param(c, park, sp_va, ss_vt, mat_str, 0x039296c5ull, 0x017377ccull, 0x017377e0ull);
        uint32_t pv = q5_call_vfn_f0(c, x23 + 0x1f0u, 0x017377fcull);
        q5_cloud_set_f32_param(c, (uint32_t)q4_ld64(m, x19 + 0x2e0u), h, 0, q4_ldf32(m, pv), 0x01737824ull);
    }

    // 2. Float param 0x0399bad1 from x23+0x220
    {
        uint32_t park = (uint32_t)q4_ld64(m, x19 + 0x2e0u);
        uint64_t h = q5_cloud_find_param(c, park, sp_va, ss_vt, mat_str, 0x0399bad1ull, 0x01737844ull, 0x01737858ull);
        uint32_t pv = q5_call_vfn_f0(c, x23 + 0x220u, 0x01737874ull);
        q5_cloud_set_f32_param(c, (uint32_t)q4_ld64(m, x19 + 0x2e0u), h, 0, q4_ldf32(m, pv), 0x0173789cull);
    }

    // 3. Weather-blended float param 0x0394b7b4 (offsets +0x258/+0x228)
    float s11_const = q4_ldf32(m, 0x039d62f0u); // 0.01f
    {
        uint32_t park = (uint32_t)q4_ld64(m, x19 + 0x2e0u);
        uint64_t h = q5_cloud_find_param(c, park, sp_va, ss_vt, mat_str, 0x0394b7b4ull, 0x017378bcull, 0x017378d0ull);
        (void)q5_call_vfn_f0(c, x23 + 0x1f0u, 0x017378e8ull);
        q4_stf32(m, sp_va + 0xcu, s10_saved);
        float blend_in;
        if (q4_ld8(m, x19 + 0x494u) != 0u) {
            uint32_t cfg = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, x19 + 0x280u) + 8u);
            uint32_t pv  = q5_call_vfn_f0(c, cfg + 0x250u, 0x0173790cull);
            blend_in = q4_ldf32(m, pv);
        } else {
            c->x[0] = q4_ld64(m, x26_slot);
            t53q_call(c, 0x01205bb0ull, 0x0173791cull);
            blend_in = q4_v_getf32(&c->v[0]);
        }
        float bmin = q4_fmin_one_s(blend_in);
        float s15  = (blend_in < 0.0f) ? 0.0f : bmin;
        float out0 = 0.0f;
        uint32_t cfg = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, x19 + 0x280u) + 8u);
        if (cfg != 0u) {
            uint32_t w9 = q4_ld32(m, x19 + 0x490u);
            q4_st32(m, sp_va + 0x20u, w9);
            uint32_t idx = w9 - 1u;
            if (idx <= 4u) {
                uint32_t blk = cfg + 0x280u + idx * 0x2e8u;
                float a = q4_ldf32(m, q5_call_vfn_f0(c, blk + 0x258u, 0x017379a8ull));
                float b = q4_ldf32(m, q5_call_vfn_f0(c, blk + 0x228u, 0x017379bcull));
                out0 = a + (s15 * (b - a));
            }
        }
        q5_cloud_set_f32_param(c, (uint32_t)q4_ld64(m, x19 + 0x2e0u), h, 1, out0, 0x017379f8ull);
    }

    float s15_wind = s13 * s11_const;
    float s13_tx0  = s12 * s8;
    float s12_tx2  = s8 * s15_wind;

    // 4. Weather-blended float param 0x0396fcfe (offsets +0x2b8/+0x288)
    {
        uint32_t park = (uint32_t)q4_ld64(m, x19 + 0x2e0u);
        uint64_t h = q5_cloud_find_param(c, park, sp_va, ss_vt, mat_str, 0x0396fcfeull, 0x01737a24ull, 0x01737a38ull);
        (void)q5_call_vfn_f0(c, x23 + 0x220u, 0x01737a50ull);
        float blend_in;
        if (q4_ld8(m, x19 + 0x494u) != 0u) {
            uint32_t cfg = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, x19 + 0x280u) + 8u);
            uint32_t pv  = q5_call_vfn_f0(c, cfg + 0x250u, 0x01737a70ull);
            blend_in = q4_ldf32(m, pv);
        } else {
            c->x[0] = q4_ld64(m, x26_slot);
            t53q_call(c, 0x01205bb0ull, 0x01737a80ull);
            blend_in = q4_v_getf32(&c->v[0]);
        }
        float bmin = q4_fmin_one_s(blend_in);
        float s14  = (blend_in < 0.0f) ? 0.0f : bmin;
        float out0 = 0.0f;
        uint32_t cfg = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, x19 + 0x280u) + 8u);
        if (cfg != 0u) {
            uint32_t w9 = q4_ld32(m, x19 + 0x490u);
            q4_st32(m, sp_va + 0x20u, w9);
            uint32_t idx = w9 - 1u;
            if (idx <= 4u) {
                uint32_t blk = cfg + 0x280u + idx * 0x2e8u;
                float a = q4_ldf32(m, q5_call_vfn_f0(c, blk + 0x2b8u, 0x01737b08ull));
                float b = q4_ldf32(m, q5_call_vfn_f0(c, blk + 0x288u, 0x01737b1cull));
                out0 = a + (s14 * (b - a));
            }
        }
        q5_cloud_set_f32_param(c, (uint32_t)q4_ld64(m, x19 + 0x2e0u), h, 1, out0, 0x01737b54ull);
    }

    // 5..6. Float params (x23+0x12f0, x23+0x1320)
    static const struct { uint64_t str_va; uint32_t off; uint64_t lr1, lr2, lrf, lrs; } k_f32_a[2] = {
        { 0x03950975ull, 0x12f0u, 0x01737b78ull, 0x01737b8cull, 0x01737ba8ull, 0x01737bd0ull },
        { 0x039ba71bull, 0x1320u, 0x01737bf0ull, 0x01737c04ull, 0x01737c20ull, 0x01737c48ull },
    };
    for (uint32_t i = 0u; i < 2u; i++) {
        uint32_t park = (uint32_t)q4_ld64(m, x19 + 0x2e0u);
        uint64_t h = q5_cloud_find_param(c, park, sp_va, ss_vt, mat_str, k_f32_a[i].str_va, k_f32_a[i].lr1, k_f32_a[i].lr2);
        uint32_t pv = q5_call_vfn_f0(c, x23 + k_f32_a[i].off, k_f32_a[i].lrf);
        q5_cloud_set_f32_param(c, (uint32_t)q4_ld64(m, x19 + 0x2e0u), h, 0, q4_ldf32(m, pv), k_f32_a[i].lrs);
    }

    // 7..10. Ptr/Color params (x23+0x1350, +0x1390, +0x13d0, +0x1470)
    static const struct { uint64_t str_va; uint32_t off; uint64_t lr1, lr2, lrf, lrs; } k_ptr_p[4] = {
        { 0x03996f02ull, 0x1350u, 0x01737c68ull, 0x01737c7cull, 0x01737c98ull, 0x01737cc0ull },
        { 0x039a5aadull, 0x1390u, 0x01737ce0ull, 0x01737cf4ull, 0x01737d10ull, 0x01737d38ull },
        { 0x0393e8bcull, 0x13d0u, 0x01737d58ull, 0x01737d6cull, 0x01737d88ull, 0x01737db0ull },
        { 0x039af1f2ull, 0x1470u, 0x01737dd0ull, 0x01737de4ull, 0x01737e00ull, 0x01737e28ull },
    };
    for (uint32_t i = 0u; i < 4u; i++) {
        uint32_t park = (uint32_t)q4_ld64(m, x19 + 0x2e0u);
        uint64_t h = q5_cloud_find_param(c, park, sp_va, ss_vt, mat_str, k_ptr_p[i].str_va, k_ptr_p[i].lr1, k_ptr_p[i].lr2);
        uint32_t pv = q5_call_vfn_f0(c, x23 + k_ptr_p[i].off, k_ptr_p[i].lrf);
        q5_cloud_set_ptr_param(c, (uint32_t)q4_ld64(m, x19 + 0x2e0u), h, (uint64_t)pv, k_ptr_p[i].lrs);
    }

    // 11..12. Float params (x23+0x14b0, x23+0x14e0)
    static const struct { uint64_t str_va; uint32_t off; uint64_t lr1, lr2, lrf, lrs; } k_f32_b[2] = {
        { 0x039cb1deull, 0x14b0u, 0x01737e48ull, 0x01737e5cull, 0x01737e78ull, 0x01737ea0ull },
        { 0x039a62e6ull, 0x14e0u, 0x01737ec0ull, 0x01737ed4ull, 0x01737ef0ull, 0x01737f18ull },
    };
    for (uint32_t i = 0u; i < 2u; i++) {
        uint32_t park = (uint32_t)q4_ld64(m, x19 + 0x2e0u);
        uint64_t h = q5_cloud_find_param(c, park, sp_va, ss_vt, mat_str, k_f32_b[i].str_va, k_f32_b[i].lr1, k_f32_b[i].lr2);
        uint32_t pv = q5_call_vfn_f0(c, x23 + k_f32_b[i].off, k_f32_b[i].lrf);
        q5_cloud_set_f32_param(c, (uint32_t)q4_ld64(m, x19 + 0x2e0u), h, 0, q4_ldf32(m, pv), k_f32_b[i].lrs);
    }

    // 13. TexSRT 0 (0x039d0268)
    {
        uint32_t park = (uint32_t)q4_ld64(m, x19 + 0x2e0u);
        uint64_t h    = q5_cloud_find_param(c, park, sp_va, ss_vt, mat_str, 0x039d0268ull, 0x01737f38ull, 0x01737f4cull);
        int64_t  idx8 = (int64_t)(int16_t)(uint16_t)h << 3;
        uint32_t w20  = (uint32_t)((int32_t)(uint32_t)h >> 16);
        uint64_t x21  = (uint64_t)(int64_t)(int16_t)(uint16_t)(h >> 32);
        uint32_t arr  = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, x19 + 0x2e0u) + 0x38u);
        uint32_t sub  = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, (uint32_t)((int64_t)arr + idx8)));
        uint64_t fn70 = q4_ld64(m, (uint32_t)q4_ld64(m, sub) + 0x170u);
        c->x[0] = (uint64_t)sub;
        c->x[1] = (uint64_t)w20;
        c->x[2] = x21;
        c->x[3] = (uint64_t)(sp_va + 0x20u);
        c->x[4] = (uint64_t)(sp_va + 0x58u);
        c->x[5] = (uint64_t)(sp_va + 0x10u);
        t53q_call(c, fn70, 0x01737f8cull);

        q4_stf32(m, sp_va + 0x10u, s13_tx0 + q4_ldf32(m, sp_va + 0x10u));
        uint32_t pv = q5_call_vfn_f0(c, x23 + 0x1200u, 0x01737facull);
        q4_stf32(m, sp_va + 0x14u, q4_ldf32(m, sp_va + 0x14u) + (q4_ldf32(m, pv) * s11_const));

        arr = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, x19 + 0x2e0u) + 0x38u);
        sub = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, (uint32_t)((int64_t)arr + idx8)));
        uint64_t fn78 = q4_ld64(m, (uint32_t)q4_ld64(m, sub) + 0x178u);
        c->x[0] = (uint64_t)sub;
        c->x[1] = (uint64_t)w20;
        c->x[2] = x21;
        c->x[3] = (uint64_t)(sp_va + 0x20u);
        c->x[4] = (uint64_t)(sp_va + 0x10u);
        q4_v_setf32(&c->v[0], q4_ldf32(m, sp_va + 0x58u));
        t53q_call(c, fn78, 0x01737ff0ull);
    }

    // 14. TexSRT 1 (0x0391fd17)
    {
        uint32_t park = (uint32_t)q4_ld64(m, x19 + 0x2e0u);
        uint64_t h    = q5_cloud_find_param(c, park, sp_va, ss_vt, mat_str, 0x0391fd17ull, 0x01738010ull, 0x01738024ull);
        int64_t  idx8 = (int64_t)(int16_t)(uint16_t)h << 3;
        uint32_t w20  = (uint32_t)((int32_t)(uint32_t)h >> 16);
        uint64_t x21  = (uint64_t)(int64_t)(int16_t)(uint16_t)(h >> 32);
        uint32_t arr  = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, x19 + 0x2e0u) + 0x38u);
        uint32_t sub  = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, (uint32_t)((int64_t)arr + idx8)));
        uint64_t fn70 = q4_ld64(m, (uint32_t)q4_ld64(m, sub) + 0x170u);
        c->x[0] = (uint64_t)sub;
        c->x[1] = (uint64_t)w20;
        c->x[2] = x21;
        c->x[3] = (uint64_t)(sp_va + 0x20u);
        c->x[4] = (uint64_t)(sp_va + 0x58u);
        c->x[5] = (uint64_t)(sp_va + 0x10u);
        t53q_call(c, fn70, 0x01738064ull);

        uint32_t pv = q5_call_vfn_f0(c, x23 + 0x1230u, 0x01738078ull);
        q4_stf32(m, sp_va + 0x10u, q4_ldf32(m, pv) + q4_ldf32(m, sp_va + 0x10u));

        arr = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, x19 + 0x2e0u) + 0x38u);
        sub = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, (uint32_t)((int64_t)arr + idx8)));
        uint64_t fn78 = q4_ld64(m, (uint32_t)q4_ld64(m, sub) + 0x178u);
        c->x[0] = (uint64_t)sub;
        c->x[1] = (uint64_t)w20;
        c->x[2] = x21;
        c->x[3] = (uint64_t)(sp_va + 0x20u);
        c->x[4] = (uint64_t)(sp_va + 0x10u);
        q4_v_setf32(&c->v[0], q4_ldf32(m, sp_va + 0x58u));
        t53q_call(c, fn78, 0x017380b8ull);
    }

    // 15. TexSRT 2 (0x03996f36)
    {
        uint32_t park = (uint32_t)q4_ld64(m, x19 + 0x2e0u);
        uint64_t h    = q5_cloud_find_param(c, park, sp_va, ss_vt, mat_str, 0x03996f36ull, 0x017380d8ull, 0x017380ecull);
        int64_t  idx8 = (int64_t)(int16_t)(uint16_t)h << 3;
        uint32_t w20  = (uint32_t)((int32_t)(uint32_t)h >> 16);
        uint64_t x21  = (uint64_t)(int64_t)(int16_t)(uint16_t)(h >> 32);
        uint32_t arr  = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, x19 + 0x2e0u) + 0x38u);
        uint32_t sub  = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, (uint32_t)((int64_t)arr + idx8)));
        uint64_t fn70 = q4_ld64(m, (uint32_t)q4_ld64(m, sub) + 0x170u);
        c->x[0] = (uint64_t)sub;
        c->x[1] = (uint64_t)w20;
        c->x[2] = x21;
        c->x[3] = (uint64_t)(sp_va + 0x20u);
        c->x[4] = (uint64_t)(sp_va + 0x58u);
        c->x[5] = (uint64_t)(sp_va + 0x10u);
        t53q_call(c, fn70, 0x0173812cull);

        q4_stf32(m, sp_va + 0x10u, s12_tx2 + q4_ldf32(m, sp_va + 0x10u));

        arr = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, x19 + 0x2e0u) + 0x38u);
        sub = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, (uint32_t)((int64_t)arr + idx8)));
        uint64_t fn78 = q4_ld64(m, (uint32_t)q4_ld64(m, sub) + 0x178u);
        c->x[0] = (uint64_t)sub;
        c->x[1] = (uint64_t)w20;
        c->x[2] = x21;
        c->x[3] = (uint64_t)(sp_va + 0x20u);
        c->x[4] = (uint64_t)(sp_va + 0x10u);
        q4_v_setf32(&c->v[0], q4_ldf32(m, sp_va + 0x58u));
        t53q_call(c, fn78, 0x01738168ull);
    }

    // 16. Layer3D cloud shadow density/scroll update
    {
        c->x[0] = q4_ld64(m, x24_slot);
        c->x[1] = 0ull;
        t53q_call(c, 0x01794f30ull, 0x01738174ull);
        uint32_t lyr = (uint32_t)q4_ld64(m, (uint32_t)c->x[0] + 0x2c18u);
        float s0 = q4_ldf32(m, x19 + 0x4e0u);
        if (s0 == 0.0f) {
            uint32_t raw = q4_ld32(m, lyr + 0x374u);
            s0 = q4_u32_to_f32(raw);
            q4_st32(m, x19 + 0x4e0u, raw);
        }
        float s1 = (s8 * s9) * s11_const;
        float s2 = q4_ldf32(m, sp_va + 0xcu);
        q4_stf32(m, lyr + 0x370u, s1);
        q4_stf32(m, lyr + 0x374u, s2 * s0);
    }

    // 17. ParkVR_m enqueue (ALWAYS executed every frame!)
    {
        uint64_t park = q4_ld64(m, x19 + 0x2e0u);
        c->x[0] = park;
        c->x[1] = 3ull;
        t53q_call(c, 0x02ab8440ull, 0x017381b8ull);
        c->x[0] = park;
        t53q_call_hle(c, hle_game_02ab8640, 0x02ab8640ull, 0x017381c0ull);
    }

    // 18. SkyScatter params (+0x3d4, +0x3d8)
    {
        c->x[0] = q4_ld64(m, x24_slot);
        c->x[1] = 0ull;
        t53q_call(c, 0x01795ae0ull, 0x017381ccull);
        uint32_t sc = (uint32_t)c->x[0];
        if (sc != 0u) {
            uint32_t p1 = q5_call_vfn_f0(c, x23 + 0x1290u, 0x017381e8ull);
            q4_st32(m, sc + 0x3d4u, q4_ld32(m, p1));
            uint32_t p2 = q5_call_vfn_f0(c, x23 + 0x12c0u, 0x01738204ull);
            q4_st32(m, sc + 0x3d8u, q4_ld32(m, p2));
        }
    }

    c->sp = saved_sp;
}

// 28. 0x0160dad0 (15i HOT0): P1 field event update dispatcher
ACNH_HOT void hle_game_0160dad0(Cpu *c) {
    uint64_t x19 = c->x[0];
    t53q_call(c, 0x0160db10ull, 0x0160dae4ull);
    c->x[0] = x19 + 0x398ull;
    t53q_call(c, 0x0160dc50ull, 0x0160daecull);
    c->x[0] = x19;
    t53q_call(c, 0x01611cc0ull, 0x0160daf4ull);
    c->x[0] = x19;
    t53q_call(c, 0x0160dda0ull, 0x0160dafcull);
    c->x[0] = x19;
    t53q_tail_call(c, 0x0160e040ull);
}

// 29. 0x01c90350 (1i HOT0): NpcSense update thunk -> hle_game_01c90360
ACNH_HOT void hle_game_01c90350(Cpu *c) {
    t53q_tail_call_hle(c, hle_game_01c90360, 0x01c90360ull);
}

// Helper for 0x01c90360: check if actor name starts with "gst" (exact 0x01c90550..0x01c90574 loop)
ACNH_ALWAYS_INLINE int q5_matches_gst(const uint8_t *m, uint32_t name_va, uint8_t term) {
    uint32_t s = name_va;
    uint32_t p = 0x039975aeu; // "st"
    uint8_t ch = 0x67u;       // 'g'
    for (;;) {
        if (q4_ld8(m, s) != ch) {
            return 0;
        }
        ch = q4_ld8(m, p++);
        s++;
        if (ch == term) {
            return 1;
        }
    }
}

// Helper for 0x01c90360: push NpcSense pair entry into dst's free-list + intrusive list
ACNH_ALWAYS_INLINE void q5_npcsense_push_pair(Cpu *c, uint32_t dst_sense, uint32_t src_actor,
                                              uint32_t sp_va, uint32_t saw, uint64_t lr_push) {
    uint8_t *m = c->mem;
    if (saw == 0u) {
        q4_st8(m, sp_va + 0xcu, 0u);
    }
    int32_t cnt = (int32_t)q4_ld32(m, dst_sense + 0x2d8u);
    int32_t cap = (int32_t)q4_ld32(m, dst_sense + 0x2f0u);
    if (cnt >= cap) {
        return;
    }
    uint32_t src_id = q4_ld32(m, src_actor + 0x230u);
    uint32_t w9_val = q4_ld32(m, sp_va + 0x10u);
    uint64_t node64 = q4_ld64(m, dst_sense + 0x2e0u);
    if (node64 != 0ull) {
        q4_st64(m, dst_sense + 0x2e0u, q4_ld64(m, (uint32_t)node64));
    }
    uint32_t node = (uint32_t)node64;
    q4_st32(m, node + 0u, src_id);
    q4_st32(m, node + 4u, w9_val);
    if (saw != 0u) {
        q4_st8(m, node + 8u, 1u);
        uint16_t h16 = q4_ld16(m, sp_va + 0xcu);
        uint8_t  b8  = q4_ld8(m, sp_va + 0xeu);
        q4_st64(m, node + 0x10u, 0ull);
        q4_st8(m, node + 0xbu, b8);
        q4_st16(m, node + 0x9u, h16);
    } else {
        uint32_t w8 = q4_ld32(m, sp_va + 0xcu);
        q4_st64(m, node + 0x10u, 0ull);
        q4_st32(m, node + 0x8u, w8);
    }
    q4_st64(m, node + 0x18u, 0ull);
    c->x[0] = (uint64_t)(dst_sense + 0x2c8u);
    c->x[1] = (uint64_t)(node + 0x10u);
    t53q_call_hle(c, hle_game_02967c40, 0x02967c40ull, lr_push);
    q4_st32(m, dst_sense + 0x2d8u, q4_ld32(m, dst_sense + 0x2d8u) + 1u);
}

// 30. 0x01c90360 (283i HOT0): NpcSense pair awareness loop (5 direct HLE calls!)
ACNH_HOT void hle_game_01c90360(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x240ull);
    c->sp = (uint64_t)sp_va;

    uint32_t x20 = sp_va + 0x38u;
    q4_st64(m, sp_va + 0x38u, 0ull);
    q4_st64(m, sp_va + 0x40u, 0ull);
    q4_st64(m, sp_va + 0x48u, (uint64_t)(x20 + 0x20u));
    q4_st64(m, sp_va + 0x50u, (uint64_t)(x20 + 0x20u));
    for (uint32_t k = 0u; k < 15u; k++) {
        q4_st64(m, x20 + 0x20u + (k << 4), (uint64_t)(x20 + 0x30u + (k << 4)));
    }
    q4_st64(m, x20 + 0x110u, 0ull);

#ifndef GAME_HOT_HLE_STANDALONE
    q4_st64(m, x20 + 8u, (uint64_t)(x20 + 0x120u));
    q4_st32(m, x20 + 0u, 0u);
    q4_st32(m, x20 + 4u, 0x10u);
#else
    c->x[0] = (uint64_t)x20;
    c->x[1] = 0x10ull;
    c->x[2] = (uint64_t)(x20 + 0x120u);
    t53q_call(c, 0x02968060ull, 0x01c90424ull);
#endif

    q4_st32(m, sp_va + 0x30u, q4_ld32(m, x19 + 0x230u));
    q4_st64(m, sp_va + 0x10u, 0x040dbb18ull);
    q4_st64(m, sp_va + 0x18u, (uint64_t)x20);
    q4_st64(m, sp_va + 0x20u, (uint64_t)(sp_va + 0x30u));
    c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d3e18u));
    c->x[1] = (uint64_t)(sp_va + 0x10u);
    t53q_call_hle(c, hle_game_01ca4370, 0x01ca4370ull, 0x01c90454ull);

    int32_t n = (int32_t)q4_ld32(m, sp_va + 0x38u);
    if (n == 0) {
        c->sp = saved_sp;
        return;
    }

    // Pass 1: clear existing pair lists for all valid actors
    {
        uint32_t arr = (uint32_t)q4_ld64(m, sp_va + 0x40u);
        uint32_t end = arr + (uint32_t)((int64_t)n << 3);
        for (uint32_t p = arr; p != end; p += 8u) {
            uint32_t hnd = (uint32_t)q4_ld64(m, p);
            uint32_t act = (uint32_t)q4_ld64(m, hnd);
            if (act == 0u || q4_ld8(m, hnd + 8u) == 0u || q4_ld8(m, hnd + 9u) == 0u) {
                continue;
            }
            uint32_t sense = (uint32_t)q4_ld64(m, act + 0x300u);
            uint32_t head  = sense + 0x2c8u;
            uint32_t cur   = (uint32_t)q4_ld64(m, sense + 0x2d0u);
            while (cur != head) {
                uint32_t nxt = (uint32_t)q4_ld64(m, cur + 8u);
                c->x[0] = (uint64_t)cur;
                t53q_call_hle(c, hle_game_02967c60, 0x02967c60ull, 0x01c904a0ull);
                q4_st32(m, sense + 0x2d8u, q4_ld32(m, sense + 0x2d8u) - 1u);
                uint64_t old_free = q4_ld64(m, sense + 0x2e0u);
                uint32_t slot     = cur - 0x10u;
                q4_st64(m, slot, old_free);
                q4_st64(m, sense + 0x2e0u, (uint64_t)slot);
                cur = nxt;
            }
        }
    }

    // Pass 2: pairwise awareness check
    n = (int32_t)q4_ld32(m, sp_va + 0x38u);
    if (n == 0) {
        c->sp = saved_sp;
        return;
    }

    uint8_t  term = q4_ld8(m, (uint32_t)q4_ld64(m, 0x042d0660u));
    uint32_t arr0 = (uint32_t)q4_ld64(m, sp_va + 0x40u);
    uint32_t end0 = arr0 + (uint32_t)((int64_t)n << 3);
    int32_t  w25  = 1;
    for (uint32_t p19 = arr0; p19 != end0; p19 += 8u, w25++) {
        uint32_t h26 = (uint32_t)q4_ld64(m, p19);
        if (q4_ld64(m, h26) == 0ull || q4_ld8(m, h26 + 8u) == 0u) {
            continue;
        }
        if (q4_ld8(m, h26 + 9u) == 0u || w25 >= n) {
            continue;
        }
        for (int64_t idx27 = (int64_t)(uint32_t)w25; ; ) {
            uint32_t arr_cur = (uint32_t)q4_ld64(m, sp_va + 0x40u);
            uint32_t h28     = (uint32_t)q4_ld64(m, arr_cur + (uint32_t)(idx27 << 3));
            uint32_t act28   = (uint32_t)q4_ld64(m, h28);
            if (act28 != 0u && q4_ld8(m, h28 + 8u) != 0u &&
                q4_ld8(m, h28 + 9u) != 0u && term != 0x67u) {
                // Direction A: h26 senses h28
                if (!q5_matches_gst(m, (uint32_t)q4_ld64(m, act28 + 0x328u), term)) {
                    q4_st32(m, sp_va + 0x10u, 0u);
                    uint32_t act26 = (uint32_t)q4_ld64(m, h26);
                    uint32_t mv28  = (uint32_t)q4_ld64(m, act28 + 0x68u);
                    c->x[0] = q4_ld64(m, act26 + 0x300u);
                    c->x[1] = (uint64_t)(mv28 + 0x278u);
                    c->x[2] = (uint64_t)(sp_va + 0x10u);
                    t53q_call_hle(c, hle_game_01c8e620, 0x01c8e620ull, 0x01c90598ull);
                    uint32_t saw = (uint32_t)(c->x[0] & 1ull);
                    uint32_t sense26 = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, h26) + 0x300u);
                    q5_npcsense_push_pair(c, sense26, (uint32_t)q4_ld64(m, h28), sp_va, saw, 0x01c9064cull);
                }

                // Direction B: h28 senses h26
                uint32_t act26 = (uint32_t)q4_ld64(m, h26);
                if (!q5_matches_gst(m, (uint32_t)q4_ld64(m, act26 + 0x328u), term)) {
                    q4_st32(m, sp_va + 0x10u, 0u);
                    uint32_t a28  = (uint32_t)q4_ld64(m, h28);
                    uint32_t mv26 = (uint32_t)q4_ld64(m, act26 + 0x68u);
                    c->x[0] = q4_ld64(m, a28 + 0x300u);
                    c->x[1] = (uint64_t)(mv26 + 0x278u);
                    c->x[2] = (uint64_t)(sp_va + 0x10u);
                    t53q_call_hle(c, hle_game_01c8e620, 0x01c8e620ull, 0x01c906a4ull);
                    uint32_t saw = (uint32_t)(c->x[0] & 1ull);
                    uint32_t sense28 = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, h28) + 0x300u);
                    q5_npcsense_push_pair(c, sense28, (uint32_t)q4_ld64(m, h26), sp_va, saw, 0x01c90758ull);
                }
            }
            n = (int32_t)q4_ld32(m, sp_va + 0x38u);
            idx27++;
            if (n <= (int32_t)(uint32_t)idx27) {
                break;
            }
        }
    }

    // Cleanup loop: 0x0103fcc0 (1-insn ret no-op in game!)
    if (n >= 1) {
#ifdef GAME_HOT_HLE_STANDALONE
        for (int64_t i = 0; i < (int64_t)n; ) {
            uint32_t arr_c = (uint32_t)q4_ld64(m, sp_va + 0x40u);
            c->x[0] = q4_ld64(m, arr_c + (uint32_t)(i << 3));
            t53q_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x01c9079cull);
            n = (int32_t)q4_ld32(m, sp_va + 0x38u);
            i++;
        }
#endif
    }

    c->sp = saved_sp;
}

// 31. 0x010d9cc0 (16i HOT0): P1 sys check/update dispatcher
ACNH_HOT void hle_game_010d9cc0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    t53q_call(c, 0x010d9d00ull, 0x010d9cd4ull);
    if ((c->x[0] & 1ull) == 0ull) {
        return;
    }
    t53q_call(c, 0x010d9880ull, 0x010d9cdcull);
    uint32_t w0 = (uint32_t)c->x[0];
    q4_st32(m, (uint32_t)x19 + 0x274u, w0);
    if (w0 == 0u) {
        return;
    }
    c->x[0] = x19;
    t53q_tail_call(c, 0x010d9a30ull);
}

// 32. 0x01057590 (341i Flyover P2): SkyLight sun/moon calc (3 direct HLE calls!)
ACNH_HOT void hle_game_01057590(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x21 = (uint32_t)q4_ld64(m, 0x042d0780u);

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0xd0ull);
    c->sp = (uint64_t)sp_va;

    c->x[0] = q4_ld64(m, x21);
    c->x[1] = 0ull;
    t53q_call_hle(c, hle_game_01795300, 0x01795300ull, 0x010575d0ull);
    uint32_t res1 = (uint32_t)c->x[0] + 8u;
    memcpy(m + sp_va + 0x30u, m + res1, 0x30u);

    c->x[0] = (uint64_t)(sp_va + 0x30u);
    c->x[1] = (uint64_t)res1;
    t53q_call_hle(c, hle_game_01058f00, 0x01058f00ull, 0x010575f8ull);

    {
        uint32_t p6b0 = (uint32_t)q4_ld64(m, 0x042d06b0u);
        q4_st32(m, sp_va + 0x3cu, q4_ld32(m, p6b0 + 0u));
        q4_st32(m, sp_va + 0x4cu, q4_ld32(m, p6b0 + 4u));
        q4_st32(m, sp_va + 0x5cu, q4_ld32(m, p6b0 + 8u));
    }

    {
        uint32_t mgr = (uint32_t)q4_ld64(m, x21);
        uint32_t p70 = (uint32_t)q4_ld64(m, mgr + 0x70u);
        q4_st64(m, sp_va + 0x20u, q4_ld64(m, p70 + 0xdcu));
        q4_st32(m, sp_va + 0x28u, q4_ld32(m, p70 + 0xe4u));
        uint32_t p50 = (uint32_t)q4_ld64(m, mgr + 0x50u);
        q4_st32(m, sp_va + 0x10u, 0u);
        c->x[0] = q4_ld64(m, p50 + 0x38u + 0x80u);
        c->x[1] = (uint64_t)(sp_va + 0x20u);
        t53q_call(c, 0x0178e400ull, 0x01057658ull);
    }

    float d0 = q4_v_getf32(&c->v[0]);
    float d1 = q4_v_getf32(&c->v[1]);
    float d2 = q4_v_getf32(&c->v[2]);
    q4_stf32(m, sp_va + 0x20u, d0);
    q4_stf32(m, sp_va + 0x24u, d1);
    q4_stf32(m, sp_va + 0x28u, d2);

    float dist = q4_ldf32(m, x19 + 0x274u);
    uint32_t mgr0 = (uint32_t)q4_ld64(m, x21);
    float s8 = q4_ldf32(m, (uint32_t)q4_ld64(m, mgr0 + 0x70u) + 0xf4u);
    float s12 = d0 * dist;
    float s13 = d1 * dist;
    float s14 = d2 * dist;

    c->x[0] = (uint64_t)mgr0;
    c->x[1] = 0ull;
    t53q_call(c, 0x017953f0ull, 0x01057684ull);

    uint32_t cam = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, x21) + 0x78u);
    float s9  = q4_ldf32(m, cam + 0x50u);
    float s10 = q4_ldf32(m, cam + 0x54u);
    float s11 = q4_ldf32(m, cam + 0x58u);

    // Sun/moon positions & scales on MoverComponent [x19+0x68]
    s12 = s9 - s12;
    s13 = s10 - s13;
    s14 = s11 - s14;
    for (uint32_t idx = 0u; idx < 2u; idx++) {
        uint64_t lr_e8a = (idx == 0u) ? 0x010576a8ull : 0x01057704ull;
        uint64_t lr_100 = (idx == 0u) ? 0x010576ccull : 0x0105771cull;
        uint64_t lr_e8b = (idx == 0u) ? 0x010576e0ull : 0x01057730ull;
        uint64_t lr_170 = (idx == 0u) ? 0x010576f0ull : 0x01057740ull;

        uint32_t mv = (uint32_t)q4_ld64(m, x19 + 0x68u);
        c->x[0] = (uint64_t)mv;
        c->x[1] = (uint64_t)idx;
        t53q_call(c, q4_ld64(m, (uint32_t)q4_ld64(m, mv) + 0xe8u), lr_e8a);
        uint32_t sub = (uint32_t)c->x[0];
        q4_stf32(m, sp_va + 0x10u, s12);
        q4_stf32(m, sp_va + 0x14u, s13);
        q4_stf32(m, sp_va + 0x18u, s14);
        c->x[0] = (uint64_t)sub;
        c->x[1] = (uint64_t)(sp_va + 0x10u);
        t53q_call(c, q4_ld64(m, (uint32_t)q4_ld64(m, sub) + 0x100u), lr_100);

        mv = (uint32_t)q4_ld64(m, x19 + 0x68u);
        c->x[0] = (uint64_t)mv;
        c->x[1] = (uint64_t)idx;
        t53q_call(c, q4_ld64(m, (uint32_t)q4_ld64(m, mv) + 0xe8u), lr_e8b);
        sub = (uint32_t)c->x[0];
        c->x[0] = (uint64_t)sub;
        q4_v_setf32(&c->v[0], q4_ldf32(m, x19 + 0x278u + (idx << 2)));
        t53q_call(c, q4_ld64(m, (uint32_t)q4_ld64(m, sub) + 0x170u), lr_170);
    }

    // Material params on ModelComponent [x19+0x60] (indices 0 & 1)
    uint64_t ss_vt = q4_ld64(m, 0x042d0668u) + 0x10ull;
    {
        uint32_t mc = (uint32_t)q4_ld64(m, x19 + 0x60u);
        c->x[0] = (uint64_t)mc;
        c->x[1] = 0ull;
        t53q_call(c, q4_ld64(m, (uint32_t)q4_ld64(m, mc) + 0xe8u), 0x01057754ull);
        q4_st64(m, sp_va + 0x10u, ss_vt);
        q4_st64(m, sp_va + 0x18u, 0x039a5acfull);
        c->x[1] = (uint64_t)(sp_va + 0x10u);
        q4_v_setf32(&c->v[0], s8);
        t53q_call(c, 0x01046330ull, 0x01057778ull);
    }
    {
        uint32_t mc = (uint32_t)q4_ld64(m, x19 + 0x60u);
        c->x[0] = (uint64_t)mc;
        c->x[1] = 1ull;
        t53q_call(c, q4_ld64(m, (uint32_t)q4_ld64(m, mc) + 0xe8u), 0x0105778cull);
        q4_st64(m, sp_va + 0x10u, ss_vt);
        q4_st64(m, sp_va + 0x18u, 0x03933067ull);
        c->x[1] = (uint64_t)(sp_va + 0x10u);
        q4_v_setf32(&c->v[0], 1.0f - s8);
        t53q_call(c, 0x01046330ull, 0x010577a8ull);
    }

    // Anim frame sync on ModelComponent[0]->+0x890
    {
        uint32_t mc = (uint32_t)q4_ld64(m, x19 + 0x60u);
        c->x[0] = (uint64_t)mc;
        c->x[1] = 0ull;
        t53q_call(c, q4_ld64(m, (uint32_t)q4_ld64(m, mc) + 0xe8u), 0x010577bcull);
        uint64_t anim = q4_ld64(m, (uint32_t)c->x[0] + 0x890u);
        if (anim != 0ull) {
            c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, x21) + 0x70u);
            t53q_call(c, 0x0177b520ull, 0x010577d0ull);
            float f_frame = (float)(int32_t)(uint32_t)c->x[0];
            c->x[0] = anim;
            c->x[1] = 0ull;
            q4_v_setf32(&c->v[0], f_frame);
            t53q_call(c, 0x02661be0ull, 0x010577e0ull);
        }
    }

    // Moon direction vector into mgr->+0x70 + {0x220, 0x224, 0x228}
    {
        c->x[0] = q4_ld64(m, x21);
        c->x[1] = 0ull;
        t53q_call_hle(c, hle_game_01795300, 0x01795300ull, 0x010577ecull);
        uint32_t x20_m = (uint32_t)c->x[0];
        if (x20_m != 0u) {
            uint32_t mgr = (uint32_t)q4_ld64(m, x21);
            uint32_t p70 = (uint32_t)q4_ld64(m, mgr + 0x70u);
            q4_st64(m, sp_va + 0x10u, q4_ld64(m, p70 + 0xe8u));
            q4_st32(m, sp_va + 0x18u, q4_ld32(m, p70 + 0xf0u));
            uint32_t p50 = (uint32_t)q4_ld64(m, mgr + 0x50u);
            q4_st32(m, sp_va + 0x0u, 0u);
            c->x[0] = q4_ld64(m, p50 + 0x38u + 0x80u);
            c->x[1] = (uint64_t)(sp_va + 0x10u);
            t53q_call(c, 0x0178e400ull, 0x01057838ull);
            float m0 = q4_v_getf32(&c->v[0]);
            float m1 = q4_v_getf32(&c->v[1]);
            float m2 = q4_v_getf32(&c->v[2]);
            q4_stf32(m, sp_va + 0x10u, m0);
            q4_stf32(m, sp_va + 0x14u, m1);
            q4_stf32(m, sp_va + 0x18u, m2);
            float md  = q4_ldf32(m, x19 + 0x274u);
            float rx  = (s9  - (m0 * md)) - q4_ldf32(m, x20_m + 0x38u);
            float ry  = (s10 - (m1 * md)) - q4_ldf32(m, x20_m + 0x3cu);
            float rz  = (s11 - (m2 * md)) - q4_ldf32(m, x20_m + 0x40u);
            float lsq = ((rx * rx) + (ry * ry)) + (rz * rz);
            float len = t53q_sqrtf(c, lsq, 0x01057a04ull);
            if (len > 0.0f) {
                float inv = 1.0f / len;
                rx *= inv;
                ry *= inv;
                rz *= inv;
            }
            uint32_t p70_o = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, x21) + 0x70u);
            q4_stf32(m, p70_o + 0x220u, rx);
            q4_stf32(m, p70_o + 0x224u, ry);
            q4_stf32(m, p70_o + 0x228u, rz);
        }
    }

    // Optional RTTI-guarded moon tex-SRT rotation update
    uint32_t x20_opt = (uint32_t)q4_ld64(m, x19 + 0x258u);
    uint32_t g_rtti  = (uint32_t)q4_ld64(m, 0x042d23e8u);
    if (__builtin_expect((q4_ld8(m, g_rtti) & 1u) == 0u, 0)) {
        c->x[0] = (uint64_t)g_rtti;
        t53q_call(c, 0x0320e3e0ull, 0x01057ab4ull);
        if ((uint32_t)c->x[0] != 0u) {
            uint64_t vt = q4_ld64(m, 0x042d23f8u) + 0x10ull;
            q4_st64(m, (uint32_t)q4_ld64(m, 0x042d23f0u), vt);
            c->x[0] = (uint64_t)g_rtti;
            t53q_call(c, 0x0320e3f0ull, 0x01057adcull);
        }
    }
    if (x20_opt == 0u) {
        c->sp = saved_sp;
        return;
    }

    {
        uint64_t fn10 = q4_ld64(m, (uint32_t)q4_ld64(m, x20_opt) + 0x10u);
        c->x[0] = (uint64_t)x20_opt;
        c->x[1] = q4_ld64(m, 0x042d23f0u);
        t53q_call(c, fn10, 0x010578ecull);
        if ((c->x[0] & 1ull) == 0ull) {
            c->sp = saved_sp;
            return;
        }
    }

    {
        uint32_t mc = (uint32_t)q4_ld64(m, x19 + 0x60u);
        c->x[0] = (uint64_t)mc;
        c->x[1] = 0ull;
        t53q_call(c, q4_ld64(m, (uint32_t)q4_ld64(m, mc) + 0xe8u), 0x01057904ull);
        c->x[0] = c->x[0] + 0x8b8ull;
        c->x[1] = 0ull;
        t53q_call_hle(c, hle_game_01759810, 0x01759810ull, 0x01057910ull);
        uint64_t h = c->x[0];
        if ((h & 0xffff00000000ull) == 0xffff00000000ull ||
            (h & 0x0000ffff0000ull) == 0x0000ffff0000ull ||
            (h & 0x00000000ffffull) == 0x00000000ffffull) {
            c->sp = saved_sp;
            return;
        }
    }

    // Re-fetch handle, get TexSRT, update rotation, set TexSRT
    uint64_t h22;
    {
        uint32_t mc = (uint32_t)q4_ld64(m, x19 + 0x60u);
        c->x[0] = (uint64_t)mc;
        c->x[1] = 0ull;
        t53q_call(c, q4_ld64(m, (uint32_t)q4_ld64(m, mc) + 0xe8u), 0x01057950ull);
        c->x[0] = c->x[0] + 0x8b8ull;
        c->x[1] = 0ull;
        t53q_call_hle(c, hle_game_01759810, 0x01759810ull, 0x0105795cull);
        h22 = c->x[0];
    }

    int64_t  x23_idx = (int64_t)(int16_t)(uint16_t)h22;
    uint32_t w21_m   = (uint32_t)((int32_t)(uint32_t)h22 >> 16);
    uint64_t x22_m   = (uint64_t)(int64_t)(int16_t)(uint16_t)(h22 >> 32);
    {
        uint32_t mc = (uint32_t)q4_ld64(m, x19 + 0x60u);
        c->x[0] = (uint64_t)mc;
        c->x[1] = 0ull;
        t53q_call(c, q4_ld64(m, (uint32_t)q4_ld64(m, mc) + 0xe8u), 0x01057974ull);
        uint32_t arr  = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, (uint32_t)c->x[0] + 0x8a8u) + 0x38u);
        uint32_t sub  = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, (uint32_t)((int64_t)arr + (x23_idx << 3))));
        uint64_t fn70 = q4_ld64(m, (uint32_t)q4_ld64(m, sub) + 0x170u);
        c->x[0] = (uint64_t)sub;
        c->x[1] = (uint64_t)w21_m;
        c->x[2] = x22_m;
        c->x[3] = (uint64_t)(sp_va + 0x10u);
        c->x[4] = (uint64_t)(sp_va + 0xcu);
        c->x[5] = (uint64_t)sp_va;
        t53q_call(c, fn70, 0x010579b4ull);
    }

    float tz = q4_ldf32(m, sp_va + 0x28u);
    float tx = q4_ldf32(m, sp_va + 0x20u);
    float rot;
    if (tz == 0.0f) {
        uint32_t idx = (tx > 0.0f) ? 1u : 0u;
        float ang = q4_ldf32(m, 0x039d4e78u + (idx << 2));
        q4_stf32(m, sp_va + 0xcu, ang);
        uint32_t pv = q5_call_vfn_f0(c, x20_opt + 0xc0u, 0x010579ecull);
        rot = q4_fneg_s(q4_ldf32(m, pv) * q4_ldf32(m, sp_va + 0xcu));
    } else {
        float ang = t53q_atanf(c, tx / tz, 0x01057a18ull);
        uint32_t pv = q5_call_vfn_f0(c, x20_opt + 0xc0u, 0x01057a2cull);
        rot = q4_fneg_s(ang * q4_ldf32(m, pv));
    }
    q4_stf32(m, sp_va + 0xcu, rot);

    {
        uint32_t mc = (uint32_t)q4_ld64(m, x19 + 0x60u);
        c->x[0] = (uint64_t)mc;
        c->x[1] = 0ull;
        t53q_call(c, q4_ld64(m, (uint32_t)q4_ld64(m, mc) + 0xe8u), 0x01057a50ull);
        uint32_t arr  = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, (uint32_t)c->x[0] + 0x8a8u) + 0x38u);
        uint32_t sub  = (uint32_t)q4_ld64(m, (uint32_t)q4_ld64(m, (uint32_t)((int64_t)arr + (x23_idx << 3))));
        uint64_t fn78 = q4_ld64(m, (uint32_t)q4_ld64(m, sub) + 0x178u);
        c->x[0] = (uint64_t)sub;
        c->x[1] = (uint64_t)w21_m;
        c->x[2] = x22_m;
        c->x[3] = (uint64_t)(sp_va + 0x10u);
        c->x[4] = (uint64_t)sp_va;
        q4_v_setf32(&c->v[0], q4_ldf32(m, sp_va + 0xcu));
        t53q_call(c, fn78, 0x01057a80ull);
    }

    c->sp = saved_sp;
}

// 33. 0x018d9090 (1i): Insect P3 no-op thunk (b 0x01198290 -> ret)
ACNH_HOT void hle_game_018d9090(Cpu *c) {
#ifdef GAME_HOT_HLE_STANDALONE
    t53q_tail_call(c, 0x01198290ull);
#else
    (void)c;
#endif
}

// Helper for 0x01884fb0: inlined 0x01197f90
ACNH_ALWAYS_INLINE uint32_t q5_call_01197f90(Cpu *c, uint64_t x19, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    const uint8_t *m = c->mem;
    uint32_t p48 = (uint32_t)q4_ld64(m, (uint32_t)x19 + 0x48u);
    if (p48 == 0u) return 0u;
    uint32_t p60 = (uint32_t)q4_ld64(m, p48 + 0x60u);
    if (p60 == 0u) return 0u;
    uint64_t fnf8 = q4_ld64(m, (uint32_t)q4_ld64(m, p60) + 0xf8u);
    c->x[0] = (uint64_t)p60;
    c->x[1] = fnf8;
    t53q_call(c, fnf8, ret_lr);
    return (uint32_t)c->x[0];
#else
    c->x[0] = x19;
    t53q_call(c, 0x01197f90ull, ret_lr);
    return (uint32_t)c->x[0];
#endif
}

// Helper for 0x01884fb0: inlined 0x01197fe0 (tail-call)
ACNH_ALWAYS_INLINE void q5_tail_01197fe0(Cpu *c, uint64_t x19, uint32_t flag) {
#ifndef GAME_HOT_HLE_STANDALONE
    uint8_t *m = c->mem;
    uint32_t p48 = (uint32_t)q4_ld64(m, (uint32_t)x19 + 0x48u);
    if (p48 == 0u) { c->x[0] = 0ull; return; }
    uint32_t p60 = (uint32_t)q4_ld64(m, p48 + 0x60u);
    if (p60 == 0u) { c->x[0] = 0ull; return; }
    uint32_t v = q4_ld32(m, p60 + 0x8f8u);
    v = ((flag & 1u) != 0u) ? (v | 1u) : (v & 0xfffffffeu);
    q4_st32(m, p60 + 0x8f8u, v);
    c->x[0] = 1ull;
#else
    c->x[0] = x19;
    c->x[1] = (uint64_t)flag;
    t53q_tail_call(c, 0x01197fe0ull);
#endif
}

// 34. 0x01884fb0 (52i): Insect P3 visibility/disp flag update
ACNH_HOT void hle_game_01884fb0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t u19 = (uint32_t)x19;

    {
        uint64_t fn208 = q4_ld64(m, (uint32_t)q4_ld64(m, u19) + 0x208u);
#ifndef GAME_HOT_HLE_STANDALONE
        if (fn208 != 0x018d9090ull && fn208 != 0x01198290ull && fn208 != 0x02c78c20ull) {
            c->x[0] = x19;
            t53q_call(c, fn208, 0x01884fccull);
        }
#else
        c->x[0] = x19;
        t53q_call(c, fn208, 0x01884fccull);
#endif
    }

    {
        uint64_t fn1c0 = q4_ld64(m, (uint32_t)q4_ld64(m, u19) + 0x1c0u);
        c->x[0] = x19;
        t53q_call(c, fn1c0, 0x01884fdcull);
    }

    uint8_t w9;
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = x19;
        t53q_call_hle(c, hle_game_01197d10, 0x01197d10ull, 0x01884fe8ull);
        t53q_call(c, 0x014c1850ull, 0x01884fecull);
        w9 = q4_ld8(m, u19 + 0x3e0u);
        if ((c->x[0] & 1ull) == 0ull) {
            q4_st8(m, u19 + 0x3e0u, (uint8_t)(w9 | 1u));
            if ((q5_call_01197f90(c, x19, 0x01885008ull) & 1u) != 0u) {
                q5_tail_01197fe0(c, x19, 0u);
            }
            return;
        }
    } else {
        w9 = q4_ld8(m, u19 + 0x3e0u);
    }

    w9 = (uint8_t)(w9 & 0xfeu);
    q4_st8(m, u19 + 0x3e0u, w9);
    if (w9 == 0u) {
        uint64_t p3d0 = q4_ld64(m, u19 + 0x3d0u);
        int hidden = 0;
        if (p3d0 != 0ull) {
#ifndef GAME_HOT_HLE_STANDALONE
            hidden = (q4_ld32(m, (uint32_t)p3d0 + 0x2d0u) != 0u) ? 1 : 0;
#else
            c->x[0] = p3d0;
            t53q_call(c, 0x01953630ull, 0x01885050ull);
            hidden = ((c->x[0] & 1ull) != 0ull) ? 1 : 0;
#endif
        }
        if (!hidden) {
            if ((q5_call_01197f90(c, x19, 0x0188505cull) & 1u) == 0u) {
                q5_tail_01197fe0(c, x19, 1u);
            }
            return;
        }
    }

    if ((q5_call_01197f90(c, x19, 0x0188502cull) & 1u) != 0u) {
        q5_tail_01197fe0(c, x19, 0u);
    }
}

// ============================================================================
// Wave Q8 Eng 6 (8 PCs): DepthShadow (0x02aa11d0/0x02aa1200) & AppSys::PreCalc
// callees (0x010d1f20, 0x0171d000, 0x021a7f80, 0x02667390, 0x010c7870, 0x011b0f80)
// ============================================================================

// 35. 0x02aa11d0 (10i): agl::DepthShadow::allocBuffer -> tail-call 0x02a6dbc0
ACNH_HOT void hle_game_02aa11d0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x0 = c->x[0];
    uint32_t u0 = (uint32_t)x0;
    int32_t  w8 = (int32_t)q4_ld32(m, u0 + 0x238u);
    int32_t  w9 = (int32_t)q4_ld32(m, u0 + 0x370u);
    w8 = (w8 > 1) ? w8 : 1;
    int32_t  w2 = (w8 < w9) ? w8 : w9;
    c->x[3] = (uint64_t)q4_ld32(m, u0 + 0x258u);
    c->x[2] = (uint64_t)(uint32_t)w2;
    c->x[0] = x0 + 0x380ull;
    t53q_tail_call(c, 0x02a6dbc0ull);
}

// 36. 0x02aa1200 (62i): agl::DepthShadow::draw
ACNH_HOT void hle_game_02aa1200(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)sp32;

    uint64_t x20 = c->x[0];
    uint64_t x19 = c->x[1];
    uint32_t u20 = (uint32_t)x20;
    uint64_t x21 = x20 + 0x380ull;

    int32_t w8 = (int32_t)q4_ld32(m, u20 + 0x238u);
    int32_t w9 = (w8 > 1) ? w8 : 1;
    int32_t cap = (int32_t)q4_ld32(m, u20 + 0x370u);
    if (w9 >= cap) w9 = cap;

    q4_st32(m, sp32 + 0x08u, 0u);
    q4_st64(m, sp32 + 0x10u, x20);
    q4_st64(m, sp32 + 0x18u, x19);

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q17: Clean DepthShadow OFF (rollback: gate_depth_shadow_off=0).
    // Strictly pinned single-cascade directional shadow (lr == 0x02b264e8, [ds+0x3c8] != 1, w9 == 1):
    // STILL runs 0x02a6de00(..., x5=1) to hardware-clear the D16 shadow map to 1.0f white and
    // STILL runs 0x02a6e100 to unbind & publish [ds+0x550] = ds+0x560, skipping ONLY the caster
    // draw delegate [ds+0xfe0] (0x02b23970)! Spot-light shadows (lr == 0x02b26330), WorldAoMap,
    // and CloudShadow (0x02b265b0) continue running 100% cleanly!
    const bool clean_shadow_off =
        (c->x[30] == 0x02b264e8ull) &&
        (q4_ld32(m, u20 + 0x3c8u) != 1u) &&
        (w9 == 1) &&
        acnh_perf_depth_shadow_clean_off_active();
#endif

    if (w9 >= 1) {
        uint64_t off = 0ull;
        uint32_t cur_cap = (uint32_t)cap;
        for (int64_t i = 0; i < (int64_t)w9; i++, off += 0x5d0ull) {
            if (i != 0) {
                cur_cap = q4_ld32(m, u20 + 0x370u);
            }
            uint64_t arr  = q4_ld64(m, u20 + 0x378u);
            uint64_t elem = ((uint64_t)i < (uint64_t)cur_cap) ? (arr + off) : arr;
            c->x[0] = x21;
            c->x[1] = x19;
            c->x[2] = (uint64_t)(uint32_t)i;
            c->x[3] = elem + 0x5c0ull;
            c->x[4] = elem + 0x5c8ull;
            c->x[5] = 1ull;
            t53q_call(c, 0x02a6de00ull, 0x02aa1290ull);

            q4_st32(m, sp32 + 0x08u, (uint32_t)i);
#ifndef GAME_HOT_HLE_STANDALONE
            if (!clean_shadow_off)
#endif
            {
                uint64_t cb = q4_ld64(m, u20 + 0xfe0u);
                if (cb != 0ull) {
                    uint64_t vfn = q4_ld64(m, (uint32_t)q4_ld64(m, (uint32_t)cb));
                    c->x[0] = cb;
                    c->x[1] = (uint64_t)(sp32 + 0x08u);
                    t53q_call(c, vfn, 0x02aa12acull);
                }
            }

            c->x[0] = x21;
            c->x[1] = x19;
            c->x[2] = (uint64_t)(uint32_t)i;
            t53q_call(c, 0x02a6e100ull, 0x02aa12bcull);
        }
    }

    if (q4_ld32(m, u20 + 0x3c8u) == 1u) {
        c->x[0] = x21;
        c->x[1] = x19;
        t53q_call(c, 0x02a6e7d0ull, 0x02aa12e0ull);
    }

    c->sp = saved_sp;
}

// 37. 0x010d1f20 (2i): AppJobMgr::waitAll thunk (`ldr x0, [x0, #8]; b 0x31fe930`)
//     Preserves caller's c->x[30] so t14_wait.c SoundUpdate deferral matches exact LR!
ACNH_HOT void hle_game_010d1f20(Cpu *c) {
    c->x[0] = q4_ld64(c->mem, (uint32_t)c->x[0] + 8u);
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_031fe930(c);
#else
    t53q_tail_call(c, 0x031fe930ull);
#endif
}

// 38. 0x0171d000 (21i): AppSys::PreCalc WorldMgr sub-tick guard
ACNH_HOT void hle_game_0171d000(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t wm = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d0780u));
    if (wm == 0ull) return;
    uint64_t p50 = q4_ld64(m, (uint32_t)wm + 0x50u);
    if (p50 == 0ull) return;
    uint64_t obj = q4_ld64(m, (uint32_t)p50 + 0x38u + 0xe0u);
    if (obj == 0ull || q4_ld8(m, (uint32_t)obj + 0xe0au) == 0u) return;
    c->x[0] = obj;
    t53q_tail_call(c, 0x0171d060ull);
}

// 39. 0x021a7f80 (39i): AppSys::PreCalc async job submit guard
ACNH_HOT void hle_game_021a7f80(Cpu *c) {
    uint8_t *m  = c->mem;
    uint64_t x8 = q4_ld64(m, (uint32_t)q4_ld64(m, 0x043054d8u));
    if (x8 == 0ull || q4_ld8(m, (uint32_t)x8 + 0x1940u) == 0u) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x70ull);
    c->sp = (uint64_t)sp32;

    uint64_t vt_ss = q4_ld64(m, 0x042d0668u) + 0x10ull;
    uint64_t empty = q4_ld64(m, 0x042d0660u);
    q4_st16(m, sp32 + 0x18u, 0u);
    q4_st64(m, sp32 + 0x20u, x8 + 0x1948ull);
    q4_st64(m, sp32 + 0x28u, 0ull);
    q4_st64(m, sp32 + 0x30u, 0ull);
    q4_st64(m, sp32 + 0x38u, x8 + 0x1968ull);
    q4_st64(m, sp32 + 0x40u, 0ull);
    q4_st64(m, sp32 + 0x48u, 0ull);
    q4_st64(m, sp32 + 0x50u, vt_ss);
    q4_st64(m, sp32 + 0x58u, empty);
    q4_st64(m, sp32 + 0x08u, vt_ss);
    q4_st64(m, sp32 + 0x10u, 0x039a781bull);

    c->x[0] = (uint64_t)(sp32 + 0x50u);
    c->x[1] = (uint64_t)(sp32 + 0x08u);
    t53q_call_hle(c, hle_game_029904f0, 0x029904f0ull, 0x021a7ffcull);

    c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d3c90u));
    c->x[1] = (uint64_t)(sp32 + 0x18u);
    t53q_call_hle(c, hle_game_010d1e00, 0x010d1e00ull, 0x021a8010ull);

    c->sp = saved_sp;
}

// 40. 0x02667390 (1i): pure `ret` no-op
ACNH_HOT void hle_game_02667390(Cpu *c) { (void)c; }

// 41. 0x010c7870 (28i): AppSys::PreCalc 300-frame periodic maintenance check
ACNH_HOT void hle_game_010c7870(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t g_600   = (uint32_t)q4_ld64(m, 0x042d0600u);
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = q4_ld64(m, g_600);
    t53q_call(c, 0x01098b40ull, 0x010c788cull);
    if ((c->x[0] & 1ull) == 0ull) return;
#else
    uint64_t sm_mgr = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d0c88u));
    uint64_t sc     = (sm_mgr != 0ull) ? q4_ld64(m, (uint32_t)sm_mgr + 0x330u) : 0ull;
    if (sc == 0ull || q4_ld32(m, (uint32_t)sc + 8u) != 4u) return;
#endif
    uint64_t app_sys = q4_ld64(m, g_600);
    uint64_t fc      = q4_ld64(m, (uint32_t)app_sys + 0x508u);
    if ((fc % 300ull) != 0ull) return;
    c->x[0] = q4_ld64(m, (uint32_t)q4_ld64(m, 0x042d3d50u));
    t53q_tail_call(c, 0x031f0be0ull);
}

// 42. 0x011b0f80 (1i): pure `ret` no-op
ACNH_HOT void hle_game_011b0f80(Cpu *c) { (void)c; }

// ============================================================================
// Registration Table (21 Wave Q4 + 13 Wave Q5 = 34 PCs) + Constructor Self-Reg
// ============================================================================
static const GameHotHleEntry g_t53_wave_q4_table[] = {
    { 0x024b8540u, hle_game_024b8540, "game_024b8540_Swkbd_projectPaneAABB" },
    { 0x024b84f0u, hle_game_024b84f0, "game_024b84f0_Swkbd_walkPaneAABBs" },
    { 0x02914980u, hle_game_02914980, "game_02914980_MultiArcResAcc_getResource" },
    { 0x02913c20u, hle_game_02913c20, "game_02913c20_ArcResAcc_getResource" },
    { 0x02ab4090u, hle_game_02ab4090, "game_02ab4090_Layer3D_preStep" },
    { 0x029c36d0u, hle_game_029c36d0, "game_029c36d0_DrawContext_setShaderMode" },
    { 0x02ad8280u, hle_game_02ad8280, "game_02ad8280_ModelUnit_calc" },
    { 0x01494960u, hle_game_01494960, "game_01494960_FieldObjEntry_updateTransformMtx" },
    { 0x014aa070u, hle_game_014aa070, "game_014aa070_FieldObjSubMgr_probe3" },
    { 0x02f20c50u, hle_game_02f20c50, "game_02f20c50_AS_getVtableU16" },
    { 0x02ade3e0u, hle_game_02ade3e0, "game_02ade3e0_gsys_setupLightEnvParams" },
    { 0x02b26150u, hle_game_02b26150, "game_02b26150_DepthShadow_dispatch" },
    { 0x02dd3e70u, hle_game_02dd3e70, "game_02dd3e70_ScreenMgr_calcPrePost" },
    { 0x01096680u, hle_game_01096680, "game_01096680_AppSys_frameStartSubmit" },
    { 0x010967e0u, hle_game_010967e0, "game_010967e0_AppSys_preCalc" },
    { 0x02c42f20u, hle_game_02c42f20, "game_02c42f20_aal_SoundHandle_calc" },
    { 0x0201de90u, hle_game_0201de90, "game_0201de90_Sound_postSyncAdvance" },
    { 0x0159a700u, hle_game_0159a700, "game_0159a700_FlyoverSpawner_selectSlot" },
    { 0x0119bdf0u, hle_game_0119bdf0, "game_0119bdf0_Bitplane5x288_unpack" },
    { 0x018108d0u, hle_game_018108d0, "game_018108d0_Airport_updateFadeTimers" },
    { 0x02977840u, hle_game_02977840, "game_02977840_GameFrameworkNx_procFrame" },
    // Wave Q5 (13 PCs)
    { 0x02c78c20u, hle_game_02c78c20, "game_02c78c20_cold_ret_noop" },
    { 0x02935020u, hle_game_02935020, "game_02935020_Picture_GetMaterial" },
    { 0x029eb740u, hle_game_029eb740, "game_029eb740_rtti_compare2" },
    { 0x02ae75c0u, hle_game_02ae75c0, "game_02ae75c0_ModelNw_drawSubMesh" },
    { 0x029eeaf0u, hle_game_029eeaf0, "game_029eeaf0_gsys_cam_matmul4x4" },
    { 0x017371c0u, hle_game_017371c0, "game_017371c0_CloudDrawer_calc" },
    { 0x0160dad0u, hle_game_0160dad0, "game_0160dad0_P1_fieldEventUpdate" },
    { 0x01c90350u, hle_game_01c90350, "game_01c90350_NpcSense_updateThunk" },
    { 0x01c90360u, hle_game_01c90360, "game_01c90360_NpcSense_pairLoop" },
    { 0x010d9cc0u, hle_game_010d9cc0, "game_010d9cc0_P1_sysCheckDispatch" },
    { 0x01057590u, hle_game_01057590, "game_01057590_SkyLight_sunMoonCalc" },
    { 0x018d9090u, hle_game_018d9090, "game_018d9090_Insect_noopThunk" },
    { 0x01884fb0u, hle_game_01884fb0, "game_01884fb0_Insect_dispFlagUpdate" },
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_Q8)
    // Wave Q8 Eng 6 (8 PCs: DepthShadow + AppSys::PreCalc callees)
    { 0x02aa11d0u, hle_game_02aa11d0, "game_02aa11d0_agl_DepthShadow_allocBuf" },
    { 0x02aa1200u, hle_game_02aa1200, "game_02aa1200_agl_DepthShadow_draw" },
    { 0x010d1f20u, hle_game_010d1f20, "game_010d1f20_AppJobMgr_waitAll" },
    { 0x0171d000u, hle_game_0171d000, "game_0171d000_PreCalc_worldSubTick" },
    { 0x021a7f80u, hle_game_021a7f80, "game_021a7f80_PreCalc_submitJob" },
    { 0x02667390u, hle_game_02667390, "game_02667390_PreCalc_noop" },
    { 0x010c7870u, hle_game_010c7870, "game_010c7870_PreCalc_periodic300f" },
    { 0x011b0f80u, hle_game_011b0f80, "game_011b0f80_PreCalc_noop2" },
#endif
};

const GameHotHleEntry *game_hot_hle_t53_wave_q4_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_t53_wave_q4_table) / sizeof(g_t53_wave_q4_table[0]));
    }
    return g_t53_wave_q4_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void register_game_hot_hle_t53_wave_q4(void) {
    uint32_t count = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t53_wave_q4_entries(&count);
    for (uint32_t i = 0u; i < count; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}

void game_hot_hle_t53_wave_q4_register(void) {
    register_game_hot_hle_t53_wave_q4();
}

__attribute__((constructor, used))
static void game_hot_hle_t53_wave_q4_auto_register(void) {
    register_game_hot_hle_t53_wave_q4();
}
#endif
