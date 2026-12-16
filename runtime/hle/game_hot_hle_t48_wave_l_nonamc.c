// Native C HLE implementations of Tier-48 (Wave L Eng 5) ACNH v1.0.0 — 18 PCs:
//
//   Group 1 — L3 FieldRenderCache Hot Leaves (2 PCs):
//     0x015683a0 (32i): GridCoord10 -> GridCoord5 pure leaf (inlines 0x0152b420/b430/b2f0)
//     0x0166c710 (367i): FieldRenderCache::calcWaterSplash (1.4 ms every 10th frame;
//                        delegates atomic RMW to cpu_atomics.c ldx32/stx32, direct weak
//                        calls to 0x0173cbd0/0x01568360/0x0171dcd0/0x029904f0)
//
//   Group 2 — L4 Window C Step #6 Full Chain (4 PCs):
//     0x017f64a0 (155i): Step #6 worker loop (hoists RTTI guard [0x042d26b8] out of loops)
//     0x017f1570 (24i):  7x direct weak hle_game_014de3a0
//     0x01ca4370 (20i):  Item visitor array loop (fast-paths 0x017f80c0 + hoisted RTTI guard)
//     0x017f80c0 (64i, COLD main_p2): Item visitor callback (direct 0x0103fa40, skips 0x0103fcc0,
//                                     zero per-item lda8 atomic barriers)
//
//   Group 3 — L6 Dialogue & nonAmc Hotspots (4 PCs):
//     0x02c3eaf0 (330i): aal::EmitterTransform::calc (7-bit param cache, 6x sin/cos, exact fmaf matmul)
//     0x02c40cb0 (39i):  aal::EmitterMgr::calcAll (intrusive list -> direct weak 0x02c4a900/0x02c56a80)
//     0x01b27880 (26i, COLD main_p2): Dialogue/text controller tick (direct weak 0x0101e660)
//     0x02b673a0 (64i):  Recursive UI pane walker (direct self-recursion + hoisted RTTI guard [0x0430e180])
//
//   Group 4 — L7 HID + Small Player/Human Leaves (8 PCs):
//     0x029b8e90 (172i): sead::KeyboardMouseDevice::calc (100%-exact fast early-out on 131-iter kbd scan)
//     0x029baa20 (269i): sead::SixAxisSensor::calc (hoisted RTTI guard + 16-sample gyro ring loop)
//     0x026623f0 (13i, pure leaf):  Table stride-0xe8 + 0x60 getter
//     0x02662d70 (59i, COLD main_p5): Table stride-0x10 + 0x98 getter
//     0x02f29940 (65i, COLD main_p8): AS param table stride-0x32 lookup
//     0x02665e80 (5i, pure leaf):   BCSV relative header pointer getter
//     0x02665e60 (8i, pure leaf):   BCSV column table pointer getter
//     0x02665e50 (3i, pure leaf):   BCSV column count getter
//
//   Excluded (already HLE'd & registered — intentionally omitted to prevent duplicate symbols):
//     - 0x02b59f70: Already registered in game_hot_hle_t16_misc.c (direct-called from t20_hot.c)
//     - 0x02b52030: Already registered in game_hot_hle_t45_render_eui_k.c
//     - 0x02ac4220: Already registered in game_hot_hle_t45_render_eui_k.c
//
// Hardware & contract invariants:
//   - Real retail Wii U (PPC32 big-endian Espresso) primary target.
//   - #pragma STDC FP_CONTRACT OFF (ZERO unintended FMA; explicit fmaf() ONLY for ARM64 fmla).
//   - All guest memory accesses use endian-safe le_ld*/le_st* helpers via c->mem.
//   - ZERO lwarx/stwcx. in this TU (atomic increment in 0x0166c710 delegates to cpu_atomics.c).
//   - ZERO 64-bit atomics, ZERO __thread / TLS variables, ZERO reads below GUEST_LO (0x03200000).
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
#include <string.h>

#include "cpu.h"
#include "game_hot_hle.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "rt.h"
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Forward declarations for all 18 exported T48 HLE functions & registration
// ============================================================================
// Group 1 — L3 FieldRenderCache Hot Leaves (2 PCs)
void hle_game_015683a0(Cpu *c);
void hle_game_0166c710(Cpu *c);
// Group 2 — L4 Window C Step #6 Full Chain (4 PCs)
void hle_game_017f64a0(Cpu *c);
void hle_game_017f1570(Cpu *c);
void hle_game_01ca4370(Cpu *c);
void hle_game_017f80c0(Cpu *c);
// Group 3 — L6 Dialogue & nonAmc Hotspots (4 PCs)
void hle_game_02c3eaf0(Cpu *c);
void hle_game_02c40cb0(Cpu *c);
void hle_game_01b27880(Cpu *c);
void hle_game_02b673a0(Cpu *c);
// Group 4 — L7 HID + Small Player/Human Leaves (8 PCs)
void hle_game_029b8e90(Cpu *c);
void hle_game_029baa20(Cpu *c);
void hle_game_026623f0(Cpu *c);
void hle_game_02662d70(Cpu *c);
void hle_game_02f29940(Cpu *c);
void hle_game_02665e80(Cpu *c);
void hle_game_02665e60(Cpu *c);
void hle_game_02665e50(Cpu *c);

const GameHotHleEntry *game_hot_hle_t48_wave_l_nonamc_entries(uint32_t *out_count);
#ifndef GAME_HOT_HLE_STANDALONE
void register_game_hot_hle_t48_wave_l_nonamc(void);
void game_hot_hle_t48_register(void);
#endif

// ============================================================================
// Weak fallback definitions for cross-TU HLE direct calls (0 undef weak relocs!)
// ============================================================================
#ifndef GAME_HOT_HLE_STANDALONE
#define T48_WEAK_FALLBACK(sym, pc_u64) \
    __attribute__((weak)) void sym(Cpu *c) { \
        c->pc = (pc_u64); \
        rt_dispatch(c); \
    }

T48_WEAK_FALLBACK(hle_game_0101e660, 0x0101e660ull)
T48_WEAK_FALLBACK(hle_game_0103fa40, 0x0103fa40ull)
T48_WEAK_FALLBACK(hle_game_010582a0, 0x010582a0ull)
T48_WEAK_FALLBACK(hle_game_014de3a0, 0x014de3a0ull)
T48_WEAK_FALLBACK(hle_game_01568360, 0x01568360ull)
T48_WEAK_FALLBACK(hle_game_0171dcd0, 0x0171dcd0ull)
T48_WEAK_FALLBACK(hle_game_0173cbd0, 0x0173cbd0ull)
T48_WEAK_FALLBACK(hle_game_017bc0b0, 0x017bc0b0ull)
T48_WEAK_FALLBACK(hle_game_017bdaa0, 0x017bdaa0ull)
T48_WEAK_FALLBACK(hle_game_01da3fc0, 0x01da3fc0ull)
T48_WEAK_FALLBACK(hle_game_01e66810, 0x01e66810ull)
T48_WEAK_FALLBACK(hle_game_01e66950, 0x01e66950ull)
T48_WEAK_FALLBACK(hle_game_01e669c0, 0x01e669c0ull)
T48_WEAK_FALLBACK(hle_game_01e669e0, 0x01e669e0ull)
T48_WEAK_FALLBACK(hle_game_029904f0, 0x029904f0ull)
T48_WEAK_FALLBACK(hle_game_02990780, 0x02990780ull)
T48_WEAK_FALLBACK(hle_game_02c4a900, 0x02c4a900ull)
T48_WEAK_FALLBACK(hle_game_02c56a80, 0x02c56a80ull)
#undef T48_WEAK_FALLBACK

// Wave Q16 B#10: weak fallbacks for perf governor hooks (overridden by acnh_perf_hooks.c; 0 undef weaks!)
__attribute__((weak)) uint32_t acnh_perf_cpu_gov_level(void) { return 0u; }
__attribute__((weak)) bool     acnh_perf_dense_island_active(void) { return false; }
__attribute__((weak)) bool     acnh_perf_is_cam_cut_cooldown(void) { return false; }
__attribute__((weak)) uint32_t acnh_perf_get_frame_count32(void) { return 0u; }
__attribute__((weak)) bool     acnh_perf_outdoor_dialogue_ev_active(void) { return false; }
#endif

// ============================================================================
// Common endian-safe memory, exact ARM64 float, atomic, and dispatch helpers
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

ACNH_ALWAYS_INLINE uint32_t t48_f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof(u));
    return u;
}

ACNH_ALWAYS_INLINE float t48_u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

ACNH_ALWAYS_INLINE float t48_fneg_f32(float x) {
    return t48_u32_to_f32(t48_f32_to_u32(x) ^ 0x80000000u);
}

ACNH_ALWAYS_INLINE float t48_v_get_f32(const Cpu *c, uint32_t reg) {
    return t48_u32_to_f32(le_ld32(c->v[reg].b));
}

ACNH_ALWAYS_INLINE void t48_v_set_u32_zero_hi(Cpu *c, uint32_t reg, uint32_t bits) {
    uint8_t *dst = c->v[reg].b;
    le_st32(dst, bits);
    *(acnh_u32u *)(dst + 4) = 0u;
    *(acnh_u64u *)(dst + 8) = 0ull;
}

ACNH_ALWAYS_INLINE void t48_v_set_f32_zero_hi(Cpu *c, uint32_t reg, float f) {
    t48_v_set_u32_zero_hi(c, reg, t48_f32_to_u32(f));
}

// Exact ARM64 `fcvtzs w, s` (32-bit signed, round toward zero, saturate, NaN -> 0).
ACNH_ALWAYS_INLINE int32_t t48_fcvtzs_i32(float x) {
    uint32_t u = t48_f32_to_u32(x);
    if ((u & 0x7fffffffu) > 0x7f800000u) return 0;
    if (x >= 2147483648.0f) return INT32_MAX;
    if (x <= -2147483648.0f) return INT32_MIN;
    return (int32_t)x;
}

// Exact ARM64 `fmin s, s, s` (NaN propagates, -0.0 < +0.0).
ACNH_ALWAYS_INLINE float t48_fmin_f32(float a, float b) {
    uint32_t ua = t48_f32_to_u32(a);
    uint32_t ub = t48_f32_to_u32(b);
    if ((ua & 0x7fffffffu) > 0x7f800000u) return a;
    if ((ub & 0x7fffffffu) > 0x7f800000u) return b;
    if (a < b) return a;
    if (b < a) return b;
    return (ua == 0x80000000u) ? a : b;
}

// Out-of-line exclusive 32-bit increment (delegates to cpu_atomics.c on Wii U -> 0 lwarx in this TU).
ACNH_ALWAYS_INLINE uint32_t t48_excl_inc32(Cpu *c, uint32_t addr) {
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t old_v;
    do {
        old_v = (uint32_t)ldx32(c, (uint64_t)addr);
    } while (stx32(c, (uint64_t)addr, (uint64_t)(old_v + 1u)) != 0u);
    return old_v;
#else
    uint32_t old_v = m_ld32(c->mem, addr);
    m_st32(c->mem, addr, old_v + 1u);
    return old_v;
#endif
}

ACNH_ALWAYS_INLINE void t48_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(!__builtin_constant_p(target), 0)) {
        if (target == 0x010019c0ull || target == 0x0173b8b0ull || target == 0x02c78c20ull) {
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

ACNH_ALWAYS_INLINE void t48_tailcall(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t48_call_hle(Cpu *c, void (*fn)(Cpu *), uint64_t pc, uint64_t ret_lr) {
    (void)pc;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t48_tailcall_hle(Cpu *c, void (*fn)(Cpu *), uint64_t pc) {
    (void)pc;
    fn(c);
}
#else
#define t48_call_hle(c, fn, pc, ret_lr) t48_call((c), (pc), (ret_lr))
#define t48_tailcall_hle(c, fn, pc)     t48_tailcall((c), (pc))
#endif

// Verified 1-insn `ret` no-op `0x0103fcc0` (skipped on Wii U, invoked in standalone for call-log parity).
ACNH_ALWAYS_INLINE void t48_call_noop_0103fcc0(Cpu *c, uint64_t arg0, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = arg0;
    t48_call(c, 0x0103fcc0ull, ret_lr);
#else
    (void)c;
    (void)arg0;
    (void)ret_lr;
#endif
}

// Direct C libm trig on Wii U; PLT stubs in standalone for 0-ULP Unicorn differential parity.
ACNH_ALWAYS_INLINE float t48_sinf(Cpu *c, float x, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    t48_v_set_f32_zero_hi(c, 0u, x);
    t48_call(c, 0x0320e580ull, ret_lr);
    return t48_v_get_f32(c, 0u);
#else
    (void)c;
    (void)ret_lr;
    return sinf(x);
#endif
}

ACNH_ALWAYS_INLINE float t48_cosf(Cpu *c, float x, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    t48_v_set_f32_zero_hi(c, 0u, x);
    t48_call(c, 0x0320e590ull, ret_lr);
    return t48_v_get_f32(c, 0u);
#else
    (void)c;
    (void)ret_lr;
    return cosf(x);
#endif
}

ACNH_ALWAYS_INLINE float t48_atanf(Cpu *c, float x, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    t48_v_set_f32_zero_hi(c, 0u, x);
    t48_call(c, 0x0320e5f0ull, ret_lr);
    return t48_v_get_f32(c, 0u);
#else
    (void)c;
    (void)ret_lr;
    return atanf(x);
#endif
}

// Exact wrap to [0, 2*pi) matching 0x0166c850..0x0166c8ac (fcmp + fccmp lt + fcsel hi).
ACNH_ALWAYS_INLINE float t48_wrap_2pi(float ang, float inv2pi, float two_pi) {
    float qf = ang * inv2pi;
    int32_t q = t48_fcvtzs_i32(qf);
    if (qf != (float)q && qf < 0.0f) {
        q -= 1;
    }
    float rem = ang - ((float)q * two_pi);
    return (rem < two_pi && rem > 0.0f) ? rem : 0.0f;
}

// Shared C++ static RTTI guard init helper for [0x042d26b8] / [0x042d26c0] -> [0x042d1dd0]+0x10.
static inline void t48_ensure_step6_rtti_guard(Cpu *c, uint64_t lr_acq, uint64_t lr_rel) {
    uint8_t *m = c->mem;
    uint32_t guard_va = m_ldp32(m, 0x042d26b8u);
    if (__builtin_expect((m_ld8(m, guard_va) & 1u) == 0u, 0)) {
        c->x[0] = (uint64_t)guard_va;
        t48_call(c, 0x0320e3e0ull, lr_acq);
        if ((uint32_t)c->x[0] != 0u) {
            uint64_t ti_val = m_ld64(m, 0x042d1dd0u) + 0x10ull;
            uint32_t ti_dst = m_ldp32(m, 0x042d26c0u);
            m_st64(m, ti_dst, ti_val);
            c->x[0] = (uint64_t)m_ldp32(m, 0x042d26b8u);
            t48_call(c, 0x0320e3f0ull, lr_rel);
        }
    }
}

#ifndef GAME_HOT_HLE_STANDALONE
#ifndef __WIIU__
__attribute__((weak)) size_t g_guest_arena_size = 0;
#endif
static inline bool t48_va_ok(uint64_t va, uint64_t len) {
    uint64_t hi = (g_guest_arena_size > 0u &&
                   (uint64_t)GUEST_LO + (uint64_t)g_guest_arena_size < (uint64_t)GUEST_HI)
                      ? ((uint64_t)GUEST_LO + (uint64_t)g_guest_arena_size)
                      : (uint64_t)GUEST_HI;
    return va >= (uint64_t)GUEST_LO && len <= hi && va <= hi - len;
}

// EventFlowMgr singleton cutscene check (*GOT[0x042d3d98] + 0x1da0 != 0 while cutscene/EventFlow active).
static inline bool t48_in_event_cutscene(const uint8_t *m) {
    if (!t48_va_ok(0x042d3d98ull, 8ull)) return false;
    uint64_t efm_slot = m_ld64(m, 0x042d3d98u);
    if (!t48_va_ok(efm_slot, 8ull)) return false;
    uint64_t efm = m_ld64(m, (uint32_t)efm_slot);
    if (!t48_va_ok(efm, 0x1da8ull)) return false;
    return m_ld64(m, (uint32_t)efm + 0x1da0u) != 0ull;
}

// Live main LookAtCamera focus target `at` (*GOT[0x042e8158]->larr[0]->+0x78->+0x44..0x4c).
static inline bool t48_read_cam_at(const uint8_t *m, float *out_ax, float *out_ay, float *out_az) {
    if (!t48_va_ok(0x042e8158ull, 8ull)) return false;
    uint64_t r_slot = m_ld64(m, 0x042e8158u);
    if (!t48_va_ok(r_slot, 8ull)) return false;
    uint64_t renderer = m_ld64(m, (uint32_t)r_slot);
    if (!t48_va_ok(renderer, 0x30ull)) return false;
    uint32_t lcnt = m_ld32(m, (uint32_t)renderer + 0x20u);
    uint64_t larr = m_ld64(m, (uint32_t)renderer + 0x28u);
    if (lcnt == 0u || !t48_va_ok(larr, 8ull)) return false;
    uint64_t layer0 = m_ld64(m, (uint32_t)larr);
    if (!t48_va_ok(layer0, 0x80ull)) return false;
    uint64_t cam = m_ld64(m, (uint32_t)layer0 + 0x78u);
    if (!t48_va_ok(cam, 0x50ull)) return false;
    float ax = m_ldf32(m, (uint32_t)cam + 0x44u);
    float ay = m_ldf32(m, (uint32_t)cam + 0x48u);
    float az = m_ldf32(m, (uint32_t)cam + 0x4cu);
    if (!isfinite(ax) || !isfinite(ay) || !isfinite(az)) return false;
    *out_ax = ax;
    *out_ay = ay;
    *out_az = az;
    return true;
}

// Wave Q16 B#10: Binary-verified steady-state guard for xlink2::EventELink (`cur`) inside
// 0x02c40cb0 (xlink2::UserInstanceELink::calcEvent; vtable 0x041c08f8, "-- EventELink(%d) --").
// Returns true ONLY when `cur` has ZERO pending re-triggers, ZERO dirty params, ZERO TriggerCtrl,
// ZERO finished/waiting/fading/expired/clipped/pre-roll executors, AND every attached EmitterSet
// is live, mature (>= 2.0f), and > 20.0u from cam.at (100% shields Player & close hero VFX at 30Hz).
static inline bool t48_elink_event_can_skip_odd(const uint8_t *m, uint32_t cur,
                                                bool has_cam, float ax, float ay, float az,
                                                float min_dsq) {
    if (!has_cam) return false;
    if (!t48_va_ok((uint64_t)cur, 0x190ull)) return false;
    if ((m_ld32(m, cur + 8u) & 0x40u) != 0u) return false; // Pending re-trigger/reset -> MUST run 30Hz
    if (m_ld32(m, cur + 0x184u) != 0u) return false;       // Dirty EventELink params -> MUST run 30Hz
    if (m_ld64(m, cur + 0x58u) != 0ull) return false;      // Active TriggerCtrl -> MUST run 30Hz

    uint32_t cnt88 = m_ld32(m, cur + 0x88u);
    if (cnt88 == 0u || cnt88 > 16u) return false;          // Empty -> MUST reap via 0x02c502b0 now!

    uint32_t head = cur + 0x78u;
    uint32_t node = m_ldp32(m, cur + 0x80u);
    if (node == head) return false;

    uint32_t off      = m_ld32(m, cur + 0x8cu);
    uint32_t sentinel = head - off;
    uint32_t exec     = node - off;
    uint32_t seen     = 0u;
    do {
        if (!t48_va_ok((uint64_t)exec, 0xb8ull) || !t48_va_ok((uint64_t)node, 0x10ull)) return false;
        if (m_ld64(m, exec) != 0x041c0870ull) return false;          // Exact AssetExecutorELink vtable
        if (m_ld32(m, exec + 0x30u) != 3u) return false;             // 3=steady active; 0/1/2/4/5 MUST run 30Hz
        if (m_ld32(m, exec + 0x9cu) != 0u) return false;             // Clipped/re-emitting -> MUST run 30Hz
        if (m_ld8(m,  exec + 0xa0u) != 0u) return false;             // First-frame flag -> MUST run 30Hz
        if ((m_ld8(m, exec + 0x98u) & 0x08u) != 0u) return false;    // Pre-roll advance -> MUST run 30Hz

        uint64_t es = m_ld64(m, exec + 0xa8u);
        if (!t48_va_ok(es, 0x190ull)) return false;
        uint32_t es32 = (uint32_t)es;
        if (m_ld32(m, es32 + 0x34u) != m_ld32(m, exec + 0xb0u)) return false; // Expired -> MUST reap 30Hz!
        if (m_ld8(m,  es32 + 0x1cu) == 0u) return false;
        if ((int32_t)m_ld32(m, es32 + 0x18cu) < 1) return false;
        if (!(m_ldf32(m, es32 + 0x58u) >= 2.0f)) return false;       // Fresh burst -> MUST run 30Hz!

        float ex = m_ldf32(m, es32 + 0xa0u);
        float ey = m_ldf32(m, es32 + 0xa4u);
        float ez = m_ldf32(m, es32 + 0xa8u);
        if (!isfinite(ex) || !isfinite(ey) || !isfinite(ez) ||
            (ex == 0.0f && ey == 0.0f && ez == 0.0f)) {
            return false;
        }
        float dx  = ex - ax;
        float dy  = ey - ay;
        float dz  = ez - az;
        float dsq = (dx * dx) + (dy * dy) + (dz * dz);
        if (!(dsq > min_dsq)) return false; // <= 20u (!ev) or <= 35u (outdoor dialogue ev) stays 30Hz!

        seen++;
        if (seen > cnt88) return false; // Defensive cycle guard
        node = m_ldp32(m, node + 8u);
        exec = node - off;
    } while (exec != sentinel);

    return seen > 0u;
}
#endif

// ============================================================================
// Group 1 — L3 FieldRenderCache Hot Leaves (2 PCs)
// ============================================================================

// 1.1: 0x015683a0 (32 insns): GridCoord10 -> GridCoord5 conversion
//      Inlines 0x0152b420 (5.0f), 0x0152b430 (5.0f), and 0x0152b2f0 (20i pure leaf).
ACNH_HOT void hle_game_015683a0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t src = (uint32_t)c->x[0];
    uint64_t dst = c->x[1];
    if (dst == 0ull) return;

    int32_t tx = (int32_t)m_ld32(m, src + 8u);
    int32_t ty = (int32_t)m_ld32(m, src + 12u);

    float px = ((float)tx * 10.0f) + (5.0f * 0.5f);
    float pz = ((float)ty * 10.0f) + (5.0f * 0.5f);

    int32_t gx = (int32_t)((uint32_t)t48_fcvtzs_i32((float)t48_fcvtzs_i32(px) / 5.0f) -
                           ((px < 0.0f) ? 1u : 0u));
    int32_t gz = (int32_t)((uint32_t)t48_fcvtzs_i32((float)t48_fcvtzs_i32(pz) / 5.0f) -
                           ((pz < 0.0f) ? 1u : 0u));

    m_st32(m, (uint32_t)dst + 8u,  (uint32_t)gx);
    m_st32(m, (uint32_t)dst + 12u, (uint32_t)gz);
}

// 1.2: 0x0166c710 (367 insns): FieldRenderCache::calcWaterSplash (runs every 10th frame)
ACNH_HOT void hle_game_0166c710(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t x20 = c->x[1];

    uint32_t x21   = m_ldp32(m, 0x042d0780u);
    uint32_t g_mgr = m_ldp32(m, x21);
    int32_t  frame = (int32_t)m_ld32(m, g_mgr + 0x140u);
    if ((frame % 10) != 0) return;
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q16 B#10 + Wave W Eng W7: Halve 1.4 ms every-10th-frame Env_RiverRipple* spawn spike to
    // every 20th frame strictly under gov >= 3 dense outdoor Island (!cam_cut, !cutscene or outdoor dialogue).
    if ((frame % 20) != 0 &&
        acnh_perf_dense_island_active() &&
        acnh_perf_cpu_gov_level() >= 3u &&
        !acnh_perf_is_cam_cut_cooldown() &&
        (!t48_in_event_cutscene(m) || acnh_perf_outdoor_dialogue_ev_active())) {
        return;
    }
#endif

    uint32_t p70 = m_ldp32(m, g_mgr + 0x70u);
    if (m_ld8(m, p70 + 0xcfu) != 0u) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x110ull);
    c->sp             = (uint64_t)sp;

    uint32_t x22 = m_ldp32(m, 0x042d06b0u);
    m_st8(m,  sp + 0xdcu, 0u); // [x29 - 0x24]
    m_st32(m, sp + 0x88u, m_ld32(m, x22 + 8u));
    m_st8(m,  sp + 0xd8u, 0u); // [x29 - 0x28]
    m_st64(m, sp + 0x80u, m_ld64(m, x22 + 0u));
    m_st32(m, sp + 0x78u, 0u);
    m_st32(m, sp + 0x38u, 0u);

    uint32_t p50 = m_ldp32(m, g_mgr + 0x50u);
    c->x[0] = m_ld64(m, p50 + 0x118u); // (p50 + 0x38) + 0xe0
    c->x[1] = (uint64_t)(sp + 0xdcu);
    c->x[2] = (uint64_t)(sp + 0xd8u);
    c->x[3] = (uint64_t)(sp + 0x80u);
    c->x[4] = (uint64_t)(sp + 0x78u);
    c->x[5] = x20;
    t48_call(c, 0x0171d780ull, 0x0166c7e0ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->sp = saved_sp;
        return;
    }

    uint32_t g_mgr2 = m_ldp32(m, x21);
    uint64_t p78    = m_ld64(m, g_mgr2 + 0x78u);
    float s2_cmp;
    if (p78 != 0ull) {
        m_st64(m, sp + 0x38u, m_ld64(m, (uint32_t)p78 + 0x50u));
        m_st32(m, sp + 0x40u, m_ld32(m, (uint32_t)p78 + 0x58u));
        c->x[0] = (uint64_t)(sp + 0x38u);
        t48_call_hle(c, hle_game_0173cbd0, 0x0173cbd0ull, 0x0166c808ull);
        s2_cmp = t48_v_get_f32(c, 2u);
    } else {
        s2_cmp = 0.0f;
    }
    if (!(s2_cmp < m_ldf32(m, sp + 0x88u))) {
        c->sp = saved_sp;
        return;
    }

    float k_ang    = m_ldf32(m, 0x039d63ccu);
    float k_pi     = m_ldf32(m, 0x039d5b98u);
    float k_inv2pi = m_ldf32(m, 0x039d6278u);
    float k_2pi    = m_ldf32(m, 0x039d5db8u);

    float ang0 = ((float)m_ld32(m, sp + 0x78u) * k_ang) + k_pi;
    float s8   = t48_wrap_2pi(ang0, k_inv2pi, k_2pi);

    m_st32(m, sp + 0x70u, m_ld32(m, x22 + 8u));
    m_st64(m, sp + 0x68u, m_ld64(m, x22 + 0u));

    c->x[0] = x20;
    c->x[1] = (uint64_t)(sp + 0x68u);
    t48_call_hle(c, hle_game_01568360, 0x01568360ull, 0x0166c8b4ull);

    c->x[0] = (uint64_t)(sp + 0x68u);
    c->x[1] = 0ull;
    t48_call(c, 0x017263f0ull, 0x0166c8c0ull);
    m_stf32(m, sp + 0x84u, t48_v_get_f32(c, 0u));
    m_stf32(m, sp + 0x00u, k_inv2pi);
    m_stf32(m, sp + 0x04u, k_pi);

    uint8_t b_dc = m_ld8(m, sp + 0xdcu);
    uint8_t b_d8 = m_ld8(m, sp + 0xd8u);
    float p_x, p_z;
    if (b_dc == 0u && b_d8 != 0u) {
        float a10 = s8 + m_ldf32(m, 0x039d5fbcu);
        float sn  = t48_sinf(c, a10, 0x0166c8ecull);
        float cs  = t48_cosf(c, a10, 0x0166c8f8ull);
        float abs_sn = (sn < 0.0f) ? t48_fneg_f32(sn) : sn;
        float abs_cs = (cs < 0.0f) ? t48_fneg_f32(cs) : cs;
        if (abs_sn > abs_cs) {
            float dz = (sn > 0.0f) ? -2.5f : 2.5f;
            p_x = m_ldf32(m, sp + 0x80u);
            p_z = dz + m_ldf32(m, sp + 0x88u);
            m_stf32(m, sp + 0x88u, p_z);
        } else {
            float dx = (cs > 0.0f) ? 2.5f : -2.5f;
            p_x = dx + m_ldf32(m, sp + 0x80u);
            p_z = m_ldf32(m, sp + 0x88u);
            m_stf32(m, sp + 0x80u, p_x);
        }
    } else {
        float x80 = m_ldf32(m, sp + 0x80u);
        float x68 = m_ldf32(m, sp + 0x68u);
        float z88 = m_ldf32(m, sp + 0x88u);
        float z70 = m_ldf32(m, sp + 0x70u);
        float k4  = m_ldf32(m, 0x039d62b0u);
        p_x = x80 + ((x68 - x80) * k4);
        p_z = z88 + ((z70 - z88) * k4);
        m_stf32(m, sp + 0x80u, p_x);
        m_stf32(m, sp + 0x88u, p_z);
    }

    float z0     = 0.0f;
    float s15_01 = m_ldf32(m, 0x039d5e88u);
    float s10_x  = p_x + z0;
    float s11_y  = m_ldf32(m, sp + 0x84u) + s15_01;
    float s12_z  = p_z + z0;

    float sn8 = t48_sinf(c, s8, 0x0166c9b0ull);
    float cs8 = t48_cosf(c, s8, 0x0166c9bcull);

    float m1 = sn8 * z0;
    float m3 = sn8 + z0;
    float m5 = cs8 * z0;
    float m0 = (m1 * z0) + 1.0f;
    float m2 = t48_fneg_f32(sn8);

    m_stf32(m, sp + 0x38u, cs8);
    m_stf32(m, sp + 0x3cu, m1);
    m_stf32(m, sp + 0x40u, m3);
    m_stf32(m, sp + 0x44u, s10_x);
    m_stf32(m, sp + 0x48u, m5);
    m_stf32(m, sp + 0x4cu, m0);
    m_stf32(m, sp + 0x50u, m1);
    m_stf32(m, sp + 0x54u, s11_y);
    m_stf32(m, sp + 0x58u, m2);
    m_stf32(m, sp + 0x5cu, m5);
    m_stf32(m, sp + 0x60u, cs8);
    m_stf32(m, sp + 0x64u, s12_z);

    m_stf32(m, sp + 0x18u, m_ldf32(m, sp + 0x80u) + z0);
    m_stf32(m, sp + 0x1cu, m_ldf32(m, sp + 0x84u) + s15_01);
    m_stf32(m, sp + 0x20u, m_ldf32(m, sp + 0x88u) + z0);

    c->x[0] = (uint64_t)(sp + 0x28u);
    c->x[1] = (uint64_t)(sp + 0x18u);
    c->x[2] = 0ull;
    t48_call_hle(c, hle_game_0171dcd0, 0x0171dcd0ull, 0x0166ca1cull);

    float vx = m_ldf32(m, sp + 0x28u);
    float vz = m_ldf32(m, sp + 0x30u);
    float ang;
    if (vx == 0.0f) {
        uint32_t gt0 = (vz > 0.0f) ? 1u : 0u;
        ang = m_ldf32(m, 0x039d4f98u + (gt0 << 2));
    } else {
        ang = t48_atanf(c, vz / vx, 0x0166ca4cull);
        vx  = m_ldf32(m, sp + 0x28u);
    }

    uint32_t gt1 = (vx > 0.0f) ? 1u : 0u;
    ang = ang + m_ldf32(m, 0x039d4e78u + (gt1 << 2));

    // Exact wrap of -ang using q = floor(ang * (-1/(2*pi)))
    float q1f = ang * m_ldf32(m, 0x039d5c98u);
    int32_t q1 = t48_fcvtzs_i32(q1f);
    if (q1f != (float)q1 && q1f < 0.0f) q1 -= 1;
    float w1 = t48_fneg_f32(ang) - ((float)q1 * k_2pi);
    w1 = (w1 < k_2pi && w1 > 0.0f) ? w1 : 0.0f;

    float diff = w1 - s8;
    float w2   = t48_wrap_2pi(diff, m_ldf32(m, sp + 0x00u), k_2pi);
    float s_sg = (w2 < m_ldf32(m, sp + 0x04u)) ? w2 : (w2 + m_ldf32(m, 0x039d638cu));
    float s10_abs = (s_sg < 0.0f) ? t48_fneg_f32(s_sg) : s_sg;

    uint32_t x22_40  = m_ldp32(m, x19 + 0x40u);
    uint32_t x20_540 = x22_40 + 0x540u;

    uint64_t fn_f0_a = m_ld64(m, m_ldp32(m, x20_540) + 0xf0u);
    c->x[0] = (uint64_t)x20_540;
    t48_call(c, fn_f0_a, 0x0166cb30ull);
    float s8_min = m_ldf32(m, (uint32_t)c->x[0]);

    uint64_t fn_f0_b = m_ld64(m, m_ldp32(m, x20_540) + 0xf0u);
    c->x[0] = (uint64_t)x20_540;
    t48_call(c, fn_f0_b, 0x0166cb44ull);
    float s0_base = m_ldf32(m, (uint32_t)c->x[0]);

    float t_norm  = s10_abs / m_ldf32(m, 0x039d5fbcu);
    float val     = s0_base + ((1.0f - s0_base) * t_norm);
    float val_min = t48_fmin_f32(val, 1.0f);

    int32_t w8_idx = (int32_t)t48_excl_inc32(c, x19 + 0x1994u);
    if (w8_idx > 0x3e7) {
        c->sp = saved_sp;
        return;
    }

    float store_v    = (val < s8_min) ? s8_min : val_min;
    uint32_t base_a  = x19 + 0x9f4u;
    uint32_t slot_va = ((uint32_t)w8_idx < 0x3e8u)
                           ? (base_a + (uint32_t)(w8_idx << 2))
                           : base_a;
    m_stf32(m, slot_va, store_v);

    uint64_t vt_s = m_ld64(m, 0x042d0668u) + 0x10ull;
    m_st64(m, sp + 0x18u, vt_s);
    m_st64(m, sp + 0x20u, 0x039b9d8full);

    uint64_t s_va;
    if (m_ld8(m, sp + 0xdcu) != 0u) {
        uint32_t p70_2 = m_ldp32(m, m_ldp32(m, x21) + 0x70u);
        s_va = (m_ldf32(m, p70_2 + 0xf4u) < 0.5f) ? 0x0395abb0ull : 0x03964ed2ull;
    } else if (m_ld8(m, sp + 0xd8u) != 0u) {
        s_va = 0x0394b679ull;
    } else {
        s_va = 0x039c6bb3ull;
    }
    m_st64(m, sp + 0x08u, vt_s);
    m_st64(m, sp + 0x10u, s_va);

    c->x[0] = (uint64_t)(sp + 0x18u);
    c->x[1] = (uint64_t)(sp + 0x08u);
    t48_call_hle(c, hle_game_029904f0, 0x029904f0ull, 0x0166cc24ull);

    uint32_t x20_eff = m_ldp32(m, m_ldp32(m, 0x042d0f60u)) + 0xa20u;
    uint64_t fn18    = m_ld64(m, m_ldp32(m, sp + 0x18u) + 0x18u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(fn18 != 0x010019c0ull, 0)) {
        c->x[0] = (uint64_t)(sp + 0x18u);
        t48_call(c, fn18, 0x0166cc44ull);
    }
#else
    c->x[0] = (uint64_t)(sp + 0x18u);
    t48_call(c, fn18, 0x0166cc44ull);
#endif

    c->x[0] = (uint64_t)x20_eff;
    c->x[1] = m_ld64(m, sp + 0x20u);
    t48_call(c, 0x02c39240ull, 0x0166cc50ull);
    if (c->x[0] != 0ull) {
        m_st64(m, sp + 0x08u, 0x3f8000003f800000ull);
        m_st32(m, sp + 0x10u, 0x3f800000u);
        c->x[1] = (uint64_t)(sp + 0x38u);
        c->x[2] = m_ld64(m, 0x042e71a8u);
        c->x[3] = (uint64_t)(sp + 0x08u);
        c->x[4] = (uint64_t)slot_va;
        t48_call(c, 0x02c38e70ull, 0x0166cc7cull);
    }

    uint64_t opt_obj = m_ld64(m, m_ldp32(m, 0x042e71b0u));
    if (opt_obj != 0ull) {
        m_st64(m, sp + 0x08u, m_ld64(m, sp + 0x80u));
        m_st32(m, sp + 0x10u, m_ld32(m, sp + 0x88u));
        c->x[0] = opt_obj;
        c->x[1] = (uint64_t)(sp + 0x08u);
        t48_call(c, 0x026419e0ull, 0x0166cca4ull);
    }

    c->sp = saved_sp;
}

// ============================================================================
// Group 2 — L4 Window C Step #6 Full Chain (4 PCs)
// ============================================================================

// 2.1: 0x017f1570 (24 insns): 7x direct weak hle_game_014de3a0
ACNH_HOT void hle_game_017f1570(Cpu *c) {
    const uint8_t *m = c->mem;

    c->x[0] = m_ld64(m, 0x042d7420u);
    t48_call_hle(c, hle_game_014de3a0, 0x014de3a0ull, 0x017f1584ull);

    c->x[0] = m_ld64(m, 0x042e62f8u);
    t48_call_hle(c, hle_game_014de3a0, 0x014de3a0ull, 0x017f1590ull);

    c->x[0] = m_ld64(m, 0x042d7428u);
    t48_call_hle(c, hle_game_014de3a0, 0x014de3a0ull, 0x017f159cull);

    c->x[0] = m_ld64(m, 0x042e94d8u);
    t48_call_hle(c, hle_game_014de3a0, 0x014de3a0ull, 0x017f15a8ull);

    c->x[0] = m_ld64(m, 0x042e5fe8u);
    t48_call_hle(c, hle_game_014de3a0, 0x014de3a0ull, 0x017f15b4ull);

    c->x[0] = m_ld64(m, 0x042e94e8u);
    t48_call_hle(c, hle_game_014de3a0, 0x014de3a0ull, 0x017f15c0ull);

    c->x[0] = m_ld64(m, 0x042e5f20u);
    t48_tailcall_hle(c, hle_game_014de3a0, 0x014de3a0ull);
}

// Shared inner helper for 0x017f80c0 (supports hoisted RTTI guard when called from 0x01ca4370).
static inline void t48_017f80c0_exec(Cpu *c, uint64_t x19, uint64_t handle_va,
                                     int *guard_ready_io, uint64_t ti_va) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x30ull);
    c->sp             = (uint64_t)sp;

    c->x[0] = (uint64_t)sp;
    c->x[1] = handle_va;
    c->x[2] = 0ull;
    t48_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x017f80e0ull);

    uint64_t actor = m_ld64(m, sp);
    if (actor != 0ull) {
        if (!(*guard_ready_io)) {
            t48_ensure_step6_rtti_guard(c, 0x017f8188ull, 0x017f81b8ull);
            *guard_ready_io = 1;
        }
        uint64_t vfn20 = m_ld64(m, m_ldp32(m, (uint32_t)actor) + 0x20u);
        c->x[0] = actor;
        c->x[1] = ti_va;
        if (vfn20 == 0x010582a0ull) {
            t48_call_hle(c, hle_game_010582a0, 0x010582a0ull, 0x017f810cull);
        } else {
            t48_call(c, vfn20, 0x017f810cull);
        }
        if ((c->x[0] & 1ull) == 0ull) {
            m_st8(m, sp + 9u, 0u);
        }
        actor = m_ld64(m, sp);
        if (actor != 0ull &&
            m_ld8(m, sp + 8u) != 0u &&
            m_ld8(m, sp + 9u) != 0u &&
            m_ld8(m, sp + 0xau) != 0u) {
            if (m_ld8(m, (uint32_t)x19 + 8u) != 0u) {
                c->x[0] = actor;
                t48_call_hle(c, hle_game_017bc0b0, 0x017bc0b0ull, 0x017f8140ull);
                uint64_t sub   = c->x[0];
                uint64_t vfnf8 = m_ld64(m, m_ldp32(m, (uint32_t)sub) + 0xf8u);
                c->x[0] = sub;
                t48_call(c, vfnf8, 0x017f814cull);
                if ((c->x[0] & 1ull) != 0ull) {
                    c->x[0] = m_ld64(m, sp);
                    c->x[1] = 0ull;
                    t48_call_hle(c, hle_game_017bdaa0, 0x017bdaa0ull, 0x017f815cull);
                }
            } else {
                c->x[0] = actor;
                c->x[1] = 0ull;
                t48_call_hle(c, hle_game_017bdaa0, 0x017bdaa0ull, 0x017f815cull);
            }
        }
    }

    t48_call_noop_0103fcc0(c, (uint64_t)sp, 0x017f8164ull);
    c->sp = saved_sp;
}

// 2.2: 0x017f80c0 (64 insns, COLD main_p2): Step #6 item visitor callback
ACNH_HOT void hle_game_017f80c0(Cpu *c) {
    uint64_t x19 = c->x[0];
    uint64_t x1  = c->x[1];
    uint64_t ti  = m_ld64(c->mem, 0x042d26c0u);
    int guard_ready = 0;
    t48_017f80c0_exec(c, x19, x1, &guard_ready, ti);
}

// 2.3: 0x01ca4370 (20 insns): Item visitor array loop
ACNH_HOT void hle_game_01ca4370(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0      = (uint32_t)c->x[0];
    uint64_t x19     = c->x[1];

    int32_t cnt = (int32_t)m_ld32(m, x0 + 0xb70u);
    if (cnt == 0) return;

    uint32_t arr = m_ldp32(m, x0 + 0xb78u);
#ifndef GAME_HOT_HLE_STANDALONE
    uint64_t first_vfn = m_ld64(m, m_ldp32(m, (uint32_t)x19));
    if (__builtin_expect(first_vfn == 0x017f80c0ull, 1)) {
        // Fast-path Step #6 item loop: hoist RTTI guard [0x042d26b8] across ALL items!
        uint64_t ti_va  = m_ld64(m, 0x042d26c0u);
        int guard_ready = 0;
        uint64_t rem    = (uint64_t)(int64_t)cnt << 3;
        do {
            uint64_t elem = m_ld64(m, arr);
            arr += 8u;
            t48_017f80c0_exec(c, x19, elem, &guard_ready, ti_va);
            rem -= 8ull;
        } while (rem != 0ull);
        return;
    }
#endif
    uint64_t rem = (uint64_t)(int64_t)cnt << 3;
    do {
        uint64_t elem = m_ld64(m, arr);
        arr += 8u;
        uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)x19));
        c->x[0] = x19;
        c->x[1] = elem;
        t48_call(c, vfn, 0x01ca43a8ull);
        rem -= 8ull;
    } while (rem != 0ull);
}

// 2.4: 0x017f64a0 (155 insns): Window C Step #6 worker loop
ACNH_HOT void hle_game_017f64a0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t w19      = (uint32_t)c->x[0];
    uint32_t w21      = w19 & 1u;
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x90ull);
    c->sp             = (uint64_t)sp;

    // Step 1: 0x017f1570 (7x 0x014de3a0)
    t48_call_hle(c, hle_game_017f1570, 0x017f1570ull, 0x017f64c0ull);

    // Step 2: Iterator begin/end setup (note: x8 sret convention for 0x01e669c0 & 0x01e669e0!)
    c->x[8] = (uint64_t)(sp + 0x50u); // x29 - 0x30
    t48_call_hle(c, hle_game_01e669c0, 0x01e669c0ull, 0x017f64c8ull);

    c->x[8] = (uint64_t)(sp + 0x40u);
    t48_call_hle(c, hle_game_01e669e0, 0x01e669e0ull, 0x017f64d0ull);

    c->x[0] = (uint64_t)(sp + 0x30u);
    c->x[1] = (uint64_t)(sp + 0x50u);
    t48_call_hle(c, hle_game_01da3fc0, 0x01da3fc0ull, 0x017f64dcull);

    m_st8(m,  sp + 0x38u, m_ld8(m,  sp + 0x58u));
    m_st32(m, sp + 0x34u, m_ld32(m, sp + 0x54u));

    c->x[0] = (uint64_t)(sp + 0x30u);
    c->x[1] = (uint64_t)(sp + 0x40u);
    t48_call_hle(c, hle_game_01e66950, 0x01e66950ull, 0x017f64f8ull);

    if ((c->x[0] & 1ull) != 0ull) {
        uint64_t ti_va  = m_ld64(m, 0x042d26c0u);
        int guard_ready = 0;

        if (w21 != 0u) {
            do {
                c->x[0] = (uint64_t)(sp + 0x30u);
                t48_call(c, 0x01e666f0ull, 0x017f6574ull);
                uint32_t h = (uint32_t)c->x[0];
                m_st32(m, sp + 0x28u, h);
                if (h != 0u) {
                    c->x[0] = (uint64_t)(sp + 8u);
                    c->x[1] = (uint64_t)(sp + 0x28u);
                    c->x[2] = 0ull;
                    t48_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x017f658cull);

                    uint64_t actor = m_ld64(m, sp + 8u);
                    if (actor != 0ull) {
                        if (!guard_ready) {
                            t48_ensure_step6_rtti_guard(c, 0x017f654cull, 0x017f6564ull);
                            guard_ready = 1;
                        }
                        uint64_t vfn20 = m_ld64(m, m_ldp32(m, (uint32_t)actor) + 0x20u);
                        c->x[0] = actor;
                        c->x[1] = ti_va;
                        if (vfn20 == 0x010582a0ull) {
                            t48_call_hle(c, hle_game_010582a0, 0x010582a0ull, 0x017f65acull);
                        } else {
                            t48_call(c, vfn20, 0x017f65acull);
                        }
                        if ((c->x[0] & 1ull) == 0ull) {
                            m_st8(m, sp + 0x11u, 0u);
                        }
                    }
                    actor = m_ld64(m, sp + 8u);
                    if (actor != 0ull &&
                        m_ld8(m, sp + 0x10u) != 0u &&
                        m_ld8(m, sp + 0x11u) != 0u &&
                        m_ld8(m, sp + 0x12u) != 0u) {
                        c->x[0] = actor;
                        t48_call_hle(c, hle_game_017bc0b0, 0x017bc0b0ull, 0x017f65d8ull);
                        uint64_t sub   = c->x[0];
                        uint64_t vfnf8 = m_ld64(m, m_ldp32(m, (uint32_t)sub) + 0xf8u);
                        c->x[0] = sub;
                        t48_call(c, vfnf8, 0x017f65e4ull);
                        if ((c->x[0] & 1ull) != 0ull) {
                            c->x[0] = m_ld64(m, sp + 8u);
                            c->x[1] = 0ull;
                            t48_call_hle(c, hle_game_017bdaa0, 0x017bdaa0ull, 0x017f65f4ull);
                        }
                    }
                    t48_call_noop_0103fcc0(c, (uint64_t)(sp + 8u), 0x017f65fcull);
                }
                c->x[0] = (uint64_t)(sp + 0x30u);
                t48_call_hle(c, hle_game_01e66810, 0x01e66810ull, 0x017f6604ull);
                c->x[0] = (uint64_t)(sp + 0x30u);
                c->x[1] = (uint64_t)(sp + 0x40u);
                t48_call_hle(c, hle_game_01e66950, 0x01e66950ull, 0x017f6610ull);
            } while ((c->x[0] & 1ull) != 0ull);
        } else {
            do {
                c->x[0] = (uint64_t)(sp + 0x30u);
                t48_call(c, 0x01e666f0ull, 0x017f664cull);
                uint32_t h = (uint32_t)c->x[0];
                m_st32(m, sp + 0x28u, h);
                if (h != 0u) {
                    c->x[0] = (uint64_t)(sp + 8u);
                    c->x[1] = (uint64_t)(sp + 0x28u);
                    c->x[2] = 0ull;
                    t48_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x017f6664ull);

                    uint64_t actor = m_ld64(m, sp + 8u);
                    if (actor != 0ull) {
                        if (!guard_ready) {
                            t48_ensure_step6_rtti_guard(c, 0x017f6624ull, 0x017f663cull);
                            guard_ready = 1;
                        }
                        uint64_t vfn20 = m_ld64(m, m_ldp32(m, (uint32_t)actor) + 0x20u);
                        c->x[0] = actor;
                        c->x[1] = ti_va;
                        if (vfn20 == 0x010582a0ull) {
                            t48_call_hle(c, hle_game_010582a0, 0x010582a0ull, 0x017f6684ull);
                        } else {
                            t48_call(c, vfn20, 0x017f6684ull);
                        }
                        if ((c->x[0] & 1ull) == 0ull) {
                            m_st8(m, sp + 0x11u, 0u);
                        }
                    }
                    actor = m_ld64(m, sp + 8u);
                    if (actor != 0ull &&
                        m_ld8(m, sp + 0x10u) != 0u &&
                        m_ld8(m, sp + 0x11u) != 0u &&
                        m_ld8(m, sp + 0x12u) != 0u) {
                        c->x[0] = actor;
                        c->x[1] = 0ull;
                        t48_call_hle(c, hle_game_017bdaa0, 0x017bdaa0ull, 0x017f66b4ull);
                    }
                    t48_call_noop_0103fcc0(c, (uint64_t)(sp + 8u), 0x017f66bcull);
                }
                c->x[0] = (uint64_t)(sp + 0x30u);
                t48_call_hle(c, hle_game_01e66810, 0x01e66810ull, 0x017f66c4ull);
                c->x[0] = (uint64_t)(sp + 0x30u);
                c->x[1] = (uint64_t)(sp + 0x40u);
                t48_call_hle(c, hle_game_01e66950, 0x01e66950ull, 0x017f66d0ull);
            } while ((c->x[0] & 1ull) != 0ull);
        }
    }

    // Step 3: Visit array via 0x01ca4370 with stack visitor (vtbl = 0x0408ad38 -> 0x017f80c0)
    m_st64(m, sp + 8u,   0x0408ad38ull);
    m_st8(m,  sp + 0x10u, (uint8_t)w21);
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3e18u));
    c->x[1] = (uint64_t)(sp + 8u);
    t48_call_hle(c, hle_game_01ca4370, 0x01ca4370ull, 0x017f66f8ull);

    c->sp = saved_sp;
}

// ============================================================================
// Group 3 — L6 Dialogue & nonAmc Hotspots (4 PCs)
// ============================================================================

// Helper: 3-insn leaf 0x02c40c90(obj) = *(u64*)(*(u64*)(obj+0x30) + 0x18) + 0x28
static inline uint64_t t48_02c40c90(Cpu *c, uint64_t obj, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = obj;
    t48_call(c, 0x02c40c90ull, ret_lr);
    return c->x[0];
#else
    (void)ret_lr;
    const uint8_t *m = c->mem;
    uint32_t p30 = m_ldp32(m, (uint32_t)obj + 0x30u);
    return m_ld64(m, p30 + 0x18u) + 0x28ull;
#endif
}

// Helper for the 7 identical parameter-cache evaluation channels in 0x02c3eaf0.
static inline float t48_02c3eaf0_param(Cpu *c, uint32_t x19, uint32_t param_id,
                                       uint32_t bit_mask_94, uint32_t cache_off,
                                       uint32_t ba_mask, uint32_t dst_off,
                                       uint64_t eval_fn, uint64_t lr_a20,
                                       uint64_t lr_c90, uint64_t lr_eval) {
    uint8_t *m   = c->mem;
    uint64_t p20 = m_ld64(m, x19 + 0x20u);
    uint64_t p28 = m_ld64(m, x19 + 0x28u);

    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)param_id;
    t48_call(c, 0x02c40a20ull, lr_a20);

    uint32_t w94 = m_ld32(m, x19 + 0x94u);
    float val;
    if ((w94 & bit_mask_94) != 0u && (c->x[0] & 1ull) != 0ull) {
        val = m_ldf32(m, x19 + cache_off);
    } else {
        m_st32(m, x19 + 0x94u, w94 | bit_mask_94);
        uint64_t a0 = t48_02c40c90(c, m_ld64(m, x19 + 0x20u), lr_c90);
        c->x[0] = a0;
        c->x[1] = p28;
        c->x[2] = p20;
        t48_call(c, eval_fn, lr_eval);
        val = t48_v_get_f32(c, 0u);
        m_stf32(m, x19 + cache_off, val);
    }

    m_st16(m, x19 + 0xbau, (uint16_t)(m_ld16(m, x19 + 0xbau) | ba_mask));
    m_stf32(m, x19 + dst_off, val);
    return val;
}

// 3.1: 0x02c3eaf0 (330 insns, +1.23% SELF DIALOG): aal::EmitterTransform::calc
//      7-channel param cache + 6x sinf/cosf + exact ARM64 fmla matmul + 4x4 transpose store.
ACNH_HOT void hle_game_02c3eaf0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint32_t x21 = (uint32_t)c->x[2];

    if (m_ld64(m, x19 + 0x28u) == 0ull) {
        m_st8(m, x19 + 0x98u, (uint8_t)(m_ld8(m, x19 + 0x98u) & 0xfeu));
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x110ull);
    c->sp             = (uint64_t)sp;

    uint16_t flags = m_ld16(m, x19 + 0xb8u);
    float s8_scale;
    if ((flags & (1u << 0)) != 0u) {
        s8_scale = t48_02c3eaf0_param(c, x19, 1u, 1u << 1, 0x54u, 1u << 0, 0xbcu,
                                      0x02c3be50ull, 0x02c3eb50ull, 0x02c3eb74ull, 0x02c3eb80ull);
        flags = m_ld16(m, x19 + 0xb8u);
    } else {
        s8_scale = m_ldf32(m, x19 + 0xbcu);
    }
    if ((flags & (1u << 1)) != 0u) {
        (void)t48_02c3eaf0_param(c, x19, 2u, 1u << 2, 0x58u, 1u << 1, 0xc0u,
                                 0x02c3bee0ull, 0x02c3ebb0ull, 0x02c3ebd4ull, 0x02c3ebe0ull);
        flags = m_ld16(m, x19 + 0xb8u);
    }
    if ((flags & (1u << 2)) != 0u) {
        (void)t48_02c3eaf0_param(c, x19, 3u, 1u << 3, 0x5cu, 1u << 2, 0xc4u,
                                 0x02c3bf70ull, 0x02c3ec28ull, 0x02c3ec4cull, 0x02c3ec58ull);
        flags = m_ld16(m, x19 + 0xb8u);
    }
    if ((flags & (1u << 3)) != 0u) {
        (void)t48_02c3eaf0_param(c, x19, 4u, 1u << 4, 0x60u, 1u << 3, 0xc8u,
                                 0x02c3c000ull, 0x02c3ec84ull, 0x02c3eca8ull, 0x02c3ecb4ull);
        flags = m_ld16(m, x19 + 0xb8u);
    }
    if ((flags & (1u << 4)) != 0u) {
        (void)t48_02c3eaf0_param(c, x19, 5u, 1u << 5, 0x64u, 1u << 4, 0xccu,
                                 0x02c3c090ull, 0x02c3ece0ull, 0x02c3ed04ull, 0x02c3ed10ull);
        flags = m_ld16(m, x19 + 0xb8u);
    }
    if ((flags & (1u << 5)) != 0u) {
        (void)t48_02c3eaf0_param(c, x19, 6u, 1u << 6, 0x68u, 1u << 5, 0xd0u,
                                 0x02c3c120ull, 0x02c3ed3cull, 0x02c3ed60ull, 0x02c3ed6cull);
        flags = m_ld16(m, x19 + 0xb8u);
    }
    float s14_in;
    if ((flags & (1u << 6)) != 0u) {
        s14_in = t48_02c3eaf0_param(c, x19, 7u, 1u << 7, 0x6cu, 1u << 6, 0xd4u,
                                    0x02c3c1b0ull, 0x02c3ed9cull, 0x02c3edc0ull, 0x02c3edccull);
    } else {
        s14_in = m_ldf32(m, x19 + 0xd4u);
    }

    float sp40    = m_ldf32(m, x19 + 0xc0u);
    float sp44    = m_ldf32(m, x19 + 0xc4u);
    float sp48    = m_ldf32(m, x19 + 0xc8u);
    float s12_in  = m_ldf32(m, x19 + 0xccu);
    float s13_in  = m_ldf32(m, x19 + 0xd0u);
    float s8_sx   = m_ldf32(m, x21 + 0u);
    float sp3c_sy = m_ldf32(m, x21 + 4u);
    float s15_sz  = m_ldf32(m, x21 + 8u);

    uint64_t vfn18 = m_ld64(m, m_ldp32(m, x19) + 0x18u);
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q16 B#10 (0-ULP bit-exact): Inline pure-leaf 0x02c40b30 (isAssetValid) + 0x028d4370
    // (Handle::GetEmitterSet) BEFORE 6x sinf/cosf so expired/dead targets skip trig completely,
    // AND fast-path +0.0f Euler angles (sinf(+0.0f)=+0.0f, cosf(+0.0f)=1.0f, 0-ULP exact!).
    uint64_t target = 0ull;
    int      valid  = 0;
    if (__builtin_expect(vfn18 == 0x02c40b30ull, 1)) {
        uint64_t es = m_ld64(m, x19 + 0xa8u);
        if (es != 0ull && m_ld32(m, (uint32_t)es + 0x34u) == m_ld32(m, x19 + 0xb0u)) {
            target = es;
            valid  = 1;
        }
        if (!valid ||
            (int32_t)m_ld32(m, (uint32_t)target + 0x18cu) < 1 ||
            m_ld8(m, (uint32_t)target + 0x1cu) == 0u) {
            m_st8(m, x19 + 0x98u, (uint8_t)(m_ld8(m, x19 + 0x98u) & 0xfeu));
            c->sp = saved_sp;
            return;
        }
    }
    float s9  = (t48_f32_to_u32(s12_in) == 0u) ? 0.0f : sinf(s12_in);
    float s10 = (t48_f32_to_u32(s13_in) == 0u) ? 0.0f : sinf(s13_in);
    float s11 = (t48_f32_to_u32(s14_in) == 0u) ? 0.0f : sinf(s14_in);
    float s12 = (t48_f32_to_u32(s12_in) == 0u) ? 1.0f : cosf(s12_in);
    float s13 = (t48_f32_to_u32(s13_in) == 0u) ? 1.0f : cosf(s13_in);
    float s14 = (t48_f32_to_u32(s14_in) == 0u) ? 1.0f : cosf(s14_in);

    float tx = m_ldf32(m, x20 + 0u);
    float ty = m_ldf32(m, x20 + 4u);
    float tz = m_ldf32(m, x20 + 8u);

    if (!valid) {
        c->x[0] = (uint64_t)x19;
        t48_call(c, vfn18, 0x02c3ee88ull);
        if ((c->x[0] & 1ull) != 0ull) {
            uint64_t es = m_ld64(m, x19 + 0xa8u);
            target = (es != 0ull && m_ld32(m, (uint32_t)es + 0x34u) == m_ld32(m, x19 + 0xb0u)) ? es : 0ull;
            valid  = 1;
        }
    }
    if (valid && target != 0ull) {
#else
    float s9  = t48_sinf(c, s12_in, 0x02c3ee14ull);
    float s10 = t48_sinf(c, s13_in, 0x02c3ee20ull);
    float s11 = t48_sinf(c, s14_in, 0x02c3ee2cull);
    float s12 = t48_cosf(c, s12_in, 0x02c3ee38ull);
    float s13 = t48_cosf(c, s13_in, 0x02c3ee44ull);
    float s14 = t48_cosf(c, s14_in, 0x02c3ee50ull);

    float tx = m_ldf32(m, x20 + 0u);
    float ty = m_ldf32(m, x20 + 4u);
    float tz = m_ldf32(m, x20 + 8u);

    c->x[0] = (uint64_t)x19;
    t48_call(c, vfn18, 0x02c3ee88ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)(x19 + 0xa8u);
        t48_call(c, 0x028d4370ull, 0x02c3ee94ull);
        uint64_t target = c->x[0];
#endif
        if ((int32_t)m_ld32(m, (uint32_t)target + 0x18cu) >= 1 &&
            m_ld8(m, (uint32_t)target + 0x1cu) != 0u) {
            float s0  = s9 * s10;
            float s1  = s11 * s12;
            float s23 = s0 * s11;
            float s5  = (s0 * s14) - s1;
            float s6a = s12 * s14;

            float s18  = s8_scale * s8_sx;
            float s6b  = s8_scale * sp3c_sy;
            float s20b = s8_scale * s15_sz;

            float s17  = (s9 * s11) + (s10 * s6a);
            float s0a  = s23 + s6a;
            float s1a  = (s10 * s1) - (s9 * s14);

            float v2[4];
            float v3[4];
            float v18[4];

            v2[0]  = s18 * (s13 * s14);
            v2[1]  = s6b * s5;
            v2[2]  = s20b * s17;
            v2[3]  = sp40 * s8_sx;

            v3[0]  = s18 * (s11 * s13);
            v3[1]  = s6b * s0a;
            v3[2]  = s20b * s1a;
            v3[3]  = sp44 * sp3c_sy;

            v18[0] = t48_fneg_f32(s18 * s10);
            v18[1] = s6b * (s9 * s13);
            v18[2] = s20b * (s12 * s13);
            v18[3] = sp48 * s15_sz;

            const float q1[4] = { 0.0f, 0.0f, 0.0f, tx };
            const float q3[4] = { 0.0f, 0.0f, 0.0f, ty };
            const float q2[4] = { 0.0f, 0.0f, 0.0f, tz };

            // Exact ARM64 fmul + 6x fmla + fadd + zip/st2 column-major 4x4 store at sp + 0x50
            for (uint32_t k = 0u; k < 4u; k++) {
                float a4 = v2[k] * 0.0f;
                float a0 = a4;
                float a2 = fmaf(0.0f, v18[k], fmaf(0.0f, v3[k], v2[k]));
                a4       = fmaf(1.0f, v18[k], fmaf(0.0f, v3[k], a4));
                a0       = fmaf(0.0f, v18[k], fmaf(1.0f, v3[k], a0));

                uint32_t col = sp + 0x50u + (k << 4);
                m_stf32(m, col + 0x0u, q1[k] + a2);
                m_stf32(m, col + 0x4u, q3[k] + a0);
                m_stf32(m, col + 0x8u, q2[k] + a4);
                m_st32(m,  col + 0xcu, 0u);
            }

            c->x[0] = target;
            c->x[1] = (uint64_t)(sp + 0x50u);
            t48_call(c, 0x028d3fd0ull, 0x02c3efe8ull);
        }
    }

    m_st8(m, x19 + 0x98u, (uint8_t)(m_ld8(m, x19 + 0x98u) & 0xfeu));
    c->sp = saved_sp;
}

// 3.2: 0x02c40cb0 (39 insns): xlink2::UserInstanceELink::calcEvent (vtable 0x041c08f8, "-- EventELink(%d) --")
// Wave Q11 Cut #9a: Compact 32-bit Espresso loop arithmetic + hoisted next_off + cold removal path.
// Wave Q16 B#10: Safe per-event 15 Hz steady-state decimation under dense outdoor Island gov >= 3
// (!cam_cut, !cutscene). Strictly preserves pending emits/fades/reaps/re-triggers/dirty-params/
// TriggerCtrl/transient UserInstance flags/custom callbacks/Player & <=20u hero VFX at 30 Hz.
// Audio (SLink2 0x02c45c40 / 48 kHz Core 2 BGM/SFX/voices) is 100% separate and untouched!
ACNH_HOT void hle_game_02c40cb0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19     = (uint32_t)c->x[0];
    uint32_t x20     = x19 + 8u;
    uint32_t first   = m_ldp32(m, x19 + 0x10u);
    if (__builtin_expect(first == x20, 0)) return;

#ifndef GAME_HOT_HLE_STANDALONE
    bool  try_skip_odd = false;
    bool  has_cam      = false;
    float cam_ax = 0.0f, cam_ay = 0.0f, cam_az = 0.0f;
    float min_dsq      = 400.0f;
    if (acnh_perf_dense_island_active() &&
        acnh_perf_cpu_gov_level() >= 3u &&
        !acnh_perf_is_cam_cut_cooldown() &&
        (((acnh_perf_get_frame_count32() ^ ((x19 >> 6) & 1u)) & 1u) != 0u) &&
        (m_ld8(m,  x19 + 0xd8u) & 4u) == 0u &&
        m_ld64(m,  x19 + 0x68u) == 0ull &&
        m_ld64(m,  x19 + 0x70u) == 0ull &&
        m_ld64(m,  x19 + 0xf8u) == 0ull) {
        bool in_ev = t48_in_event_cutscene(m);
        if (!in_ev || acnh_perf_outdoor_dialogue_ev_active()) {
            min_dsq      = in_ev ? 1225.0f : 400.0f;
            has_cam      = t48_read_cam_at(m, &cam_ax, &cam_ay, &cam_az);
            try_skip_odd = has_cam;
        }
    }
#endif

    uint32_t off      = m_ld32(m, x19 + 0x1cu);
    uint32_t next_off = off + 8u;
    uint32_t cur      = first - off;
    uint32_t end      = x20 - off;

    do {
        uint32_t next = m_ldp32(m, cur + next_off) - off;

#ifndef GAME_HOT_HLE_STANDALONE
        if (try_skip_odd && t48_elink_event_can_skip_odd(m, cur, has_cam, cam_ax, cam_ay, cam_az, min_dsq)) {
            cur = next;
            continue;
        }
#endif
        c->x[0] = (uint64_t)cur;
        t48_call_hle(c, hle_game_02c4a900, 0x02c4a900ull, 0x02c40d10ull);
        if (__builtin_expect((c->x[0] & 1ull) != 0ull, 0)) {
            c->x[0] = m_ld64(m, x19 + 0x30u);
            t48_call_hle(c, hle_game_02c56a80, 0x02c56a80ull, 0x02c40d1cull);
            c->x[1] = (uint64_t)cur;
            c->x[2] = (uint64_t)x20;
            t48_call(c, 0x02c502b0ull, 0x02c40d28ull);
        }
        cur = next;
    } while (cur != end);
}

// 3.3: 0x01b27880 (26 insns, COLD main_p2, +0.48% INCL DIALOG): Dialogue/text controller tick
ACNH_HOT void hle_game_01b27880(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint32_t w20;
    if ((m_ld32(m, x19 + 0x2188u) | 4u) == 5u) {
        m_st8(m, x19 + 0x1480u, 0u);
        c->x[0] = (uint64_t)x19;
        t48_call_hle(c, hle_game_0101e660, 0x0101e660ull, 0x01b278b0ull);
        w20 = 0u;
    } else {
        w20 = 1u;
    }

    c->x[0] = (uint64_t)x19 + 0x1030ull;
    c->x[1] = (uint64_t)x19 + 0x218ull;
    c->x[2] = (uint64_t)x19 + 0x6f8ull;
    t48_call(c, 0x01ae4ae0ull, 0x01b278d0ull);

    c->x[0] = (uint64_t)(w20 & (((uint32_t)c->x[0] == 0u) ? 1u : 0u));
}

// 3.4: 0x02b673a0 (64 insns, +0.30% SELF): Recursive UI pane walker
//      Hoists RTTI guard [0x0430e180] outside the child pane loop -> zero per-pane lda8 barriers!
ACNH_HOT void hle_game_02b673a0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint64_t x20 = c->x[1];

    c->x[0] = x20;
    c->x[1] = x19;
    t48_call(c, 0x02b5ce10ull, 0x02b673ccull);

    uint64_t head = x20 + 0x20ull;
    uint64_t cur  = m_ld64(m, (uint32_t)x20 + 0x28u);
    if (cur == head) return;

    // Hoisted static RTTI guard init (executes at most once before iterating child panes!)
    uint32_t g20  = m_ldp32(m, 0x0430e180u);
    uint32_t g21  = m_ldp32(m, 0x0430e060u);
    uint64_t ti25 = m_ld64(m, 0x0430e068u);
    uint64_t ti26 = m_ld64(m, 0x0430e188u);

    if (__builtin_expect((m_ld8(m, g20) & 1u) == 0u, 0)) {
        c->x[0] = (uint64_t)g20;
        t48_call(c, 0x0320e3e0ull, 0x02b67408ull);
        if ((uint32_t)c->x[0] != 0u) {
            if ((m_ld8(m, g21) & 1u) == 0u) {
                c->x[0] = (uint64_t)g21;
                t48_call(c, 0x0320e3e0ull, 0x02b6742cull);
                if ((uint32_t)c->x[0] != 0u) {
                    m_st64(m, (uint32_t)ti25, 0ull);
                    c->x[0] = (uint64_t)g21;
                    t48_call(c, 0x0320e3f0ull, 0x02b6743cull);
                }
            }
            m_st64(m, (uint32_t)ti26, ti25);
            c->x[0] = (uint64_t)g20;
            t48_call(c, 0x0320e3f0ull, 0x02b67420ull);
        }
    }

    do {
        uint64_t pane  = cur - 8ull;
        uint64_t vfn10 = m_ld64(m, m_ldp32(m, (uint32_t)pane) + 0x10u);
        c->x[0] = pane;
        t48_call(c, vfn10, 0x02b6745cull);

        uint64_t ti = c->x[0];
        int is_excluded = 0;
        while (ti != 0ull) {
            if (ti == ti26) {
                is_excluded = 1;
                break;
            }
            ti = m_ld64(m, (uint32_t)ti);
        }
        if (!is_excluded) {
            c->x[0] = x19;
            c->x[1] = pane;
            uint64_t saved_lr = c->x[30];
            c->x[30] = 0x02b6747cull;
            hle_game_02b673a0(c);
            c->x[30] = saved_lr;
        }
        cur = m_ld64(m, (uint32_t)cur + 8u);
    } while (cur != head);
}

// ============================================================================
// Group 4 — L7 HID + Small Player/Human Leaves (8 PCs)
// ============================================================================

// 4.1: 0x029b8e90 (172 insns): sead::KeyboardMouseDevice::calc
//      100%-exact fast early-out on the 131-iter mouse+USB keyboard scan when idle!
ACNH_HOT void hle_game_029b8e90(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t x19      = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x2f0ull);
    c->sp             = (uint64_t)sp;

    c->x[0] = (uint64_t)(sp + 0x30u);
    c->x[1] = 0x10ull;
    t48_call(c, 0x03210730ull, 0x029b8ebcull);
    int32_t w20 = (int32_t)(uint32_t)c->x[0];

    uint32_t w8_1b8 = m_ld32(m, x19 + 0x1b8u);
    m_st32(m, x19 + 0x1b8u, w8_1b8 & 0xfffffffcu);
    m_st64(m, x19 + 0x1bcu, 0ull);
    memset(m + x19 + 0x48u, 0, 0x60u);

    if ((m_ld8(m, sp + 0x54u) & 1u) != 0u) {
        c->sp = saved_sp;
        return;
    }

    m_st32(m, x19 + 0x1b8u, w8_1b8 | 3u);
    c->x[0] = (uint64_t)sp;
    t48_call(c, 0x03210740ull, 0x029b8f08ull);

    uint32_t w11 = 0u;
    // Fast idle early-out: mouse buttons (bits 0..4 at sp+0x50), 256 keyboard bits (sp+0x10..0x2f),
    // and previous pressed mask (x19+0x28..0x47) are all zero on 99.99% of frames!
    uint32_t mouse_btns = m_ld32(m, sp + 0x50u) & 0x1fu;
    uint64_t kbd_any = m_ld64(m, sp + 0x10u) | m_ld64(m, sp + 0x18u) |
                       m_ld64(m, sp + 0x20u) | m_ld64(m, sp + 0x28u);
    uint64_t prev_any = m_ld64(m, x19 + 0x28u) | m_ld64(m, x19 + 0x30u) |
                        m_ld64(m, x19 + 0x38u) | m_ld64(m, x19 + 0x40u);

    if (__builtin_expect(mouse_btns == 0u && kbd_any == 0ull && prev_any == 0ull, 1)) {
        // Verify repeat-counter span [x19+0xa8 .. x19+0x19f] (covers max x12=243 -> 0x19b).
        // When already zero (every frame after boot), skip the entire 131-iter table walk!
        uint64_t rep_any = 0ull;
        for (uint32_t off = 0xa8u; off < 0x1a0u; off += 8u) {
            rep_any |= m_ld64(m, x19 + off);
        }
        if (__builtin_expect(rep_any != 0ull, 0)) {
            const uint8_t *tbl = m + 0x03a55413u;
            for (uint32_t i = 0u; i < 131u; i++) {
                m_st8(m, x19 + 0xa8u + (uint32_t)tbl[i * 2u], 0u);
            }
        }
    } else {
        const uint8_t *tbl = m + 0x03a55413u;
        for (int64_t idx = -6; idx < 0x7d; idx++) {
            uint32_t x12 = tbl[0];
            uint32_t x13 = tbl[1];
            tbl += 2;

            uint32_t pressed;
            if (idx == -1 || (uint64_t)idx <= 0x7cull) {
                uint64_t qw = m_ld64(m, sp + 0x10u + ((x13 >> 3) & 0x18u));
                pressed = ((qw & (1ull << (x13 & 63u))) != 0ull) ? 1u : 0u;
            } else {
                uint32_t dw = m_ld32(m, sp + 0x50u + ((x13 >> 3) & 0x1cu));
                pressed = ((dw & (1u << (x13 & 31u))) != 0u) ? 1u : 0u;
            }

            uint32_t w_off = (x12 >> 3) & 0x1cu;
            uint32_t bit   = 1u << (x12 & 31u);
            uint32_t w15   = m_ld32(m, x19 + 0x28u + w_off);
            uint32_t was   = w15 & bit;

            if (pressed != 0u) {
                m_st32(m, x19 + 0x28u + w_off, w15 | bit);
                if (was == 0u) {
                    m_st32(m, x19 + 0x48u + w_off, m_ld32(m, x19 + 0x48u + w_off) | bit);
                }
                uint8_t cnt = m_ld8(m, x19 + 0xa8u + x12);
                if (cnt < 0x1eu) {
                    m_st8(m, x19 + 0xa8u + x12, (uint8_t)(cnt + 1u));
                } else {
                    m_st32(m, x19 + 0x88u + w_off, m_ld32(m, x19 + 0x88u + w_off) | bit);
                }
                w11 = 1u;
            } else {
                m_st32(m, x19 + 0x28u + w_off, w15 & ~bit);
                if (was != 0u) {
                    m_st32(m, x19 + 0x68u + w_off, m_ld32(m, x19 + 0x68u + w_off) | bit);
                }
                m_st8(m, x19 + 0xa8u + x12, 0u);
            }
        }
    }

    uint32_t f1b8 = m_ld32(m, x19 + 0x1b8u);
    f1b8 = ((w11 & 1u) != 0u) ? (f1b8 | 4u) : (f1b8 & ~4u);
    m_st32(m, x19 + 0x1b8u, f1b8);

    float fx = (float)(int32_t)m_ld32(m, sp + 0x38u);
    float fy = (float)(int32_t)m_ld32(m, sp + 0x3cu);
    m_stf32(m, x19 + 0x1acu, fy);
    m_stf32(m, x19 + 0x1a8u, fx);

    float ny = fy / m_ldf32(m, 0x039d633cu); // 720.0f
    float nx = fx / m_ldf32(m, 0x039d5ddcu); // 1280.0f
    ny = (ny + ny) + (-1.0f);
    nx = (nx + nx) + (-1.0f);
    m_stf32(m, x19 + 0x1b4u, ny);
    m_stf32(m, x19 + 0x1b0u, nx);

    if (w20 >= 1) {
        int64_t last_sn = (int64_t)m_ld64(m, x19 + 0x1c8u);
        for (int32_t i = 0; i < w20; i++) {
            uint32_t ent = sp + 0x30u + (uint32_t)i * 0x28u;
            int64_t  sn  = (int64_t)m_ld64(m, ent);
            if (sn <= last_sn) break;
            uint32_t acc = m_ld32(m, x19 + 0x1c0u) + m_ld32(m, ent + 0x18u);
            m_st32(m, x19 + 0x1c0u, acc);
        }
    }

    m_st64(m, x19 + 0x1c8u, m_ld64(m, sp + 0x30u));

    // Exact signed division by 120 matching 0x029b9104..0x029b9124
    int64_t  s_val = (int64_t)(int32_t)m_ld32(m, x19 + 0x1c0u);
    uint64_t prod  = (uint64_t)s_val * 0xffffffff88888889ull;
    uint32_t sum   = (uint32_t)(prod >> 32) + (uint32_t)s_val;
    uint32_t div   = (uint32_t)((int32_t)sum >> 6) + (sum >> 31);
    m_st32(m, x19 + 0x1bcu, div);

    c->sp = saved_sp;
}

// 4.2: 0x029baa20 (269 insns): sead::SixAxisSensor::calc (16-sample gyro ring loop)
ACNH_HOT void hle_game_029baa20(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = m_ldp32(m, x19 + 0x20u);

    uint8_t w21 = m_ld8(m, x20 + 0x17du);
    uint32_t w24 = 0u;
    if (w21 != m_ld8(m, x19 + 0x4b7u)) {
        w24 = 1u;
        m_st8(m, x19 + 0x4b7u, w21);
    }

    uint64_t vfn30 = m_ld64(m, m_ldp32(m, x20) + 0x30u);
    c->x[0] = (uint64_t)x20;
    t48_call(c, vfn30, 0x029baa78ull);
    if (w21 == 5u || (c->x[0] & 1ull) == 0ull) {
        c->x[0] = 0ull;
        return;
    }

    uint32_t x25   = m_ldp32(m, m_ldp32(m, 0x04319810u));
    uint64_t head  = (uint64_t)x25 + 0x170ull;
    uint64_t first = m_ld64(m, x25 + 0x178u);
    if (first == head) {
        c->x[0] = 0ull;
        return;
    }

    int64_t  off      = (int64_t)(int32_t)m_ld32(m, x25 + 0x184u);
    uint64_t cur      = first - (uint64_t)off;
    uint32_t guard_va = m_ldp32(m, 0x04319078u);
    uint64_t ti_va    = m_ld64(m, 0x04319080u);
    uint64_t ti_init  = m_ld64(m, 0x04319088u) + 0x10ull;

    // Hoisted static RTTI guard init outside the controller-list search loop
    if (__builtin_expect((m_ld8(m, guard_va) & 1u) == 0u, 0)) {
        c->x[0] = (uint64_t)guard_va;
        t48_call(c, 0x0320e3e0ull, 0x029bab18ull);
        if ((uint32_t)c->x[0] != 0u) {
            m_st64(m, (uint32_t)ti_va, ti_init);
            c->x[0] = (uint64_t)guard_va;
            t48_call(c, 0x0320e3f0ull, 0x029bab2cull);
        }
    }

    uint32_t found = 0u;
    for (;;) {
        uint64_t vfn0 = m_ld64(m, m_ldp32(m, (uint32_t)cur));
        c->x[0] = cur;
        c->x[1] = ti_va;
        t48_call(c, vfn0, 0x029baae8ull);
        if (cur != 0ull && (c->x[0] & 1ull) != 0ull) {
            found = (uint32_t)cur;
            break;
        }
        uint64_t nxt_node = m_ld64(m, (uint32_t)(cur + (uint64_t)off) + 8u);
        cur = nxt_node - (uint64_t)off;
        int64_t end_off = (int64_t)(int32_t)m_ld32(m, x25 + 0x184u);
        if (cur == (head - (uint64_t)end_off)) {
            c->x[0] = 0ull;
            return;
        }
    }

    int32_t  s_idx = (int32_t)m_ld32(m, x20 + 0x178u);
    uint32_t base  = found + 0x58u;
    uint32_t x15   = ((uint32_t)s_idx < 9u) ? (base + (uint32_t)(s_idx * 0xe98)) : base;
    uint32_t cnt_s = m_ld32(m, x15 + 0x280u);
    if (cnt_s == 0u) {
        c->x[0] = 0ull;
        return;
    }

    uint32_t x16 = (cnt_s == 2u) ? ((uint32_t)m_ld8(m, x19 + 0x4b4u) ^ 1u) : 0u;
    uint32_t w8_mode = (m_ld8(m, x20 + 0x17du) == 4u)
                           ? ((m_ld32(m, found + 0x2cu) == 1u) ? 1u : 0u)
                           : 0u;

    uint32_t x10   = x15 + x16 * 0x600u;
    uint64_t x12sn = m_ld64(m, x10 + 0x298u);
    uint32_t w13_n;
    if (w24 != 0u) {
        w13_n = 0u;
    } else {
        int32_t diff = (int32_t)((uint32_t)x12sn - m_ld32(m, x19 + 0x4a8u));
        if (diff >= 16) diff = 16;
        if (diff < 0) diff = 0;
        w13_n = (uint32_t)diff;
    }
    m_st32(m, x19 + 0x4b0u, w13_n);
    m_st64(m, x19 + 0x4a8u, x12sn);

    uint32_t g12_va = m_ldp32(m, 0x042d5cb8u);
    uint32_t g13_va = m_ldp32(m, 0x042e5f18u);
    uint32_t g17_va = m_ldp32(m, 0x042d4a50u);
    float g12_0 = m_ldf32(m, g12_va + 0u), g12_1 = m_ldf32(m, g12_va + 4u), g12_2 = m_ldf32(m, g12_va + 8u);
    float g13_0 = m_ldf32(m, g13_va + 0u), g13_1 = m_ldf32(m, g13_va + 4u), g13_2 = m_ldf32(m, g13_va + 8u);
    float g17_0 = m_ldf32(m, g17_va + 0u), g17_1 = m_ldf32(m, g17_va + 4u), g17_2 = m_ldf32(m, g17_va + 8u);

    uint32_t w9_zero_flag = 0u;
    uint32_t src_base     = x10 + 0x290u;

    for (uint32_t i = 0u; i < 16u; i++) {
        uint32_t src = src_base + i * 0x60u;
        uint32_t dst = x19 + i * 0x48u;

        float    s1_raw = m_ldf32(m, src + 0x10u);
        float    s0_raw = m_ldf32(m, src + 0x14u);
        uint32_t w18    = m_ld32(m,  src + 0x18u);

        float s1, s0, s6, s2, s7, s4, s3, s5;
        uint32_t w0_c, w1_c, w2_c;

        if (w8_mode == 0u) {
            s1 = t48_fneg_f32(s1_raw);
            s0 = s0_raw;
            m_stf32(m, dst + 0x28u, s1);
            m_st32(m,  dst + 0x2cu, w18);
            m_stf32(m, dst + 0x30u, s0);

            float f1c = t48_fneg_f32(m_ldf32(m, src + 0x1cu));
            uint32_t u20 = m_ld32(m, src + 0x20u);
            uint32_t u24 = m_ld32(m, src + 0x24u);
            m_stf32(m, dst + 0x34u, f1c);
            m_st32(m,  dst + 0x38u, u24);
            m_st32(m,  dst + 0x3cu, u20);

            float f28 = t48_fneg_f32(m_ldf32(m, src + 0x28u));
            uint32_t u2c = m_ld32(m, src + 0x2cu);
            uint32_t u30 = m_ld32(m, src + 0x30u);
            m_stf32(m, dst + 0x40u, f28);
            m_st32(m,  dst + 0x44u, u30);
            m_st32(m,  dst + 0x48u, u2c);

            w0_c = m_ld32(m, src + 0x34u);
            m_st32(m, dst + 0x4cu, w0_c);
            s6 = t48_fneg_f32(m_ldf32(m, src + 0x3cu));
            m_stf32(m, dst + 0x50u, s6);
            s2 = t48_fneg_f32(m_ldf32(m, src + 0x38u));
            m_stf32(m, dst + 0x54u, s2);

            s7 = t48_fneg_f32(m_ldf32(m, src + 0x4cu));
            uint32_t u50 = m_ld32(m, src + 0x50u);
            w1_c         = m_ld32(m, src + 0x54u);
            m_stf32(m, dst + 0x58u, s7);
            m_st32(m,  dst + 0x5cu, w1_c);
            m_st32(m,  dst + 0x60u, u50);
            s4 = t48_u32_to_f32(u50);

            s3 = t48_fneg_f32(m_ldf32(m, src + 0x40u));
            w2_c         = m_ld32(m, src + 0x44u);
            uint32_t u48 = m_ld32(m, src + 0x48u);
            s5 = t48_u32_to_f32(u48);
            m_stf32(m, dst + 0x64u, s3);
            m_st32(m,  dst + 0x68u, u48);
            m_st32(m,  dst + 0x6cu, w2_c);
        } else {
            s1 = s1_raw;
            s0 = t48_fneg_f32(s0_raw);
            m_stf32(m, dst + 0x28u, s1);
            m_st32(m,  dst + 0x2cu, w18);
            m_stf32(m, dst + 0x30u, s0);

            uint32_t u1c = m_ld32(m, src + 0x1cu);
            float f20    = t48_fneg_f32(m_ldf32(m, src + 0x20u));
            uint32_t u24 = m_ld32(m, src + 0x24u);
            m_st32(m,  dst + 0x34u, u1c);
            m_st32(m,  dst + 0x38u, u24);
            m_stf32(m, dst + 0x3cu, f20);

            uint32_t u28 = m_ld32(m, src + 0x28u);
            float f2c    = t48_fneg_f32(m_ldf32(m, src + 0x2cu));
            uint32_t u30 = m_ld32(m, src + 0x30u);
            m_st32(m,  dst + 0x40u, u28);
            m_st32(m,  dst + 0x44u, u30);
            m_stf32(m, dst + 0x48u, f2c);

            w0_c         = m_ld32(m, src + 0x34u);
            s2           = t48_fneg_f32(m_ldf32(m, src + 0x38u));
            uint32_t u3c = m_ld32(m, src + 0x3cu);
            m_st32(m,  dst + 0x4cu, w0_c);
            m_st32(m,  dst + 0x50u, u3c);
            m_stf32(m, dst + 0x54u, s2);
            s6 = t48_u32_to_f32(u3c);

            uint32_t u4c = m_ld32(m, src + 0x4cu);
            s4           = t48_fneg_f32(m_ldf32(m, src + 0x50u));
            w1_c         = m_ld32(m, src + 0x54u);
            m_st32(m,  dst + 0x58u, u4c);
            m_st32(m,  dst + 0x5cu, w1_c);
            m_stf32(m, dst + 0x60u, s4);
            s7 = t48_u32_to_f32(u4c);

            s3   = t48_fneg_f32(m_ldf32(m, src + 0x40u));
            w2_c = m_ld32(m, src + 0x44u);
            s5   = t48_fneg_f32(m_ldf32(m, src + 0x48u));
            m_stf32(m, dst + 0x64u, s3);
            m_stf32(m, dst + 0x68u, s5);
            m_st32(m,  dst + 0x6cu, w2_c);
        }

        if (s1 == 0.0f && t48_u32_to_f32(w18) == 0.0f && s0 == 0.0f) {
            w9_zero_flag = 1u;
        } else if (g12_0 == t48_u32_to_f32(w0_c) && s6 == g12_1 && s2 == g12_2 &&
                   s7 == g13_0 && g13_1 == t48_u32_to_f32(w1_c) && s4 == g13_2 &&
                   s3 == g17_0 && s5 == g17_1 && g17_2 == t48_u32_to_f32(w2_c)) {
            w9_zero_flag = 1u;
        }
    }

    m_st8(m, x19 + 0x4b5u, (uint8_t)(w9_zero_flag & 1u));
    if ((w9_zero_flag & 1u) != 0u && m_ld8(m, x19 + 0x4b6u) != 0u) {
        m_st32(m, x19 + 0x4b0u, 0u);
    }
    c->x[0] = 0ull;
}

// 4.3: 0x026623f0 (13 insns, pure leaf): Table stride-0xe8 + 0x60 getter
ACNH_HOT void hle_game_026623f0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0      = (uint32_t)c->x[0];
    uint32_t w1      = (uint32_t)c->x[1];

    uint64_t p70 = m_ld64(m, x0 + 0x70u);
    uint32_t w8  = (p70 != 0ull) ? m_ld32(m, (uint32_t)p70 + 0x18u) : 0u;
    uint32_t idx = (w8 > w1) ? w1 : 0u;

    uint32_t w9   = m_ld32(m, x0 + 0x78u);
    uint64_t arr  = m_ld64(m, x0 + 0x80u);
    uint64_t elem = (w9 > idx)
                        ? (arr + (uint64_t)((int64_t)(int32_t)idx * 0xe8ll))
                        : arr;
    c->x[0] = elem + 0x60ull;
}

// 4.4: 0x02662d70 (59 insns, COLD main_p5): Table stride-0x10 + 0x98 getter
ACNH_HOT void hle_game_02662d70(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    int32_t  w1  = (int32_t)(uint32_t)c->x[1];

    uint64_t x19 = m_ld64(m, x0 + 0x70u);
    if (x19 == 0ull) {
        c->x[0] = 0ull;
        return;
    }

    if (w1 >= 0) {
        int32_t cnt = (int32_t)m_ld32(m, (uint32_t)x19 + 0x18u);
        if (cnt > w1) {
            uint64_t arr = m_ld64(m, (uint32_t)x19 + 0x20u);
            uint64_t ent = ((uint32_t)cnt > (uint32_t)w1)
                               ? (arr + ((uint64_t)(int64_t)w1 << 4))
                               : arr;
            uint64_t ptr = m_ld64(m, (uint32_t)ent);
            c->x[0] = m_ld64(m, (uint32_t)ptr + 0x98u);
            return;
        }
    }

    // Cold OOB warning path (0x02662dbc..0x02662e44)
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x140ull);
    c->sp             = (uint64_t)sp;

    m_st64(m, sp + 0x08u, m_ld64(m, 0x042d0670u) + 0x10ull);
    m_st64(m, sp + 0x10u, (uint64_t)(sp + 0x1cu));
    m_st32(m, sp + 0x18u, 0x100u);

    c->x[0] = (uint64_t)(sp + 0x08u);
    t48_call_hle(c, hle_game_02990780, 0x02990780ull, 0x02662de4ull);

    m_st8(m, m_ldp32(m, sp + 0x10u), m_ld8(m, m_ldp32(m, 0x042d0660u)));
    m_st64(m, sp + 0x08u, m_ld64(m, 0x042d07a0u) + 0x10ull);

    uint32_t p50 = m_ldp32(m, (uint32_t)x19 + 0x50u);
    uint32_t p10 = m_ldp32(m, p50 + 0x10u);
    uint64_t p8  = m_ld64(m, p10 + 8u);
    int64_t  o24 = (int64_t)(int32_t)m_ld32(m, (uint32_t)p8 + 0x24u);
    int64_t  o8  = (int64_t)(int32_t)m_ld32(m, (uint32_t)p8 + 0x08u);

    c->x[0] = (uint64_t)(sp + 0x08u);
    c->x[1] = 0x039b23d4ull;
    c->x[2] = p8 + (uint64_t)o24 + (uint64_t)o8;
    t48_call(c, 0x02990820ull, 0x02662e34ull);

    c->x[0] = 0ull;
    c->sp   = saved_sp;
}

// 4.5: 0x02f29940 (65 insns, COLD main_p8): AS param table stride-0x32 lookup
ACNH_HOT void hle_game_02f29940(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    int32_t  w2  = (int32_t)(uint32_t)c->x[2];

    uint64_t p = m_ld64(m, x19);
    if (p == 0ull) {
        // Cold NULL warning path (0x02f299a8..0x02f29a2c)
        uint64_t saved_sp = c->sp;
        uint32_t sp       = (uint32_t)(saved_sp - 0x140ull);
        c->sp             = (uint64_t)sp;

        m_st64(m, sp + 0x08u, m_ld64(m, 0x042d0670u) + 0x10ull);
        m_st64(m, sp + 0x10u, (uint64_t)(sp + 0x1cu));
        m_st32(m, sp + 0x18u, 0x100u);

        c->x[0] = (uint64_t)(sp + 0x08u);
        t48_call_hle(c, hle_game_02990780, 0x02990780ull, 0x02f299d0ull);

        m_st8(m, m_ldp32(m, sp + 0x10u), m_ld8(m, m_ldp32(m, 0x042d0660u)));
        m_st64(m, sp + 0x08u, m_ld64(m, 0x042d07a0u) + 0x10ull);

        uint32_t p10 = m_ldp32(m, x19 + 0x10u);
        uint64_t p8  = m_ld64(m, p10 + 8u);
        int64_t  o24 = (int64_t)(int32_t)m_ld32(m, (uint32_t)p8 + 0x24u);
        int64_t  o8  = (int64_t)(int32_t)m_ld32(m, (uint32_t)p8 + 0x08u);

        c->x[0] = (uint64_t)(sp + 0x08u);
        c->x[1] = 0x039b23d4ull;
        c->x[2] = p8 + (uint64_t)o24 + (uint64_t)o8;
        t48_call(c, 0x02990820ull, 0x02f29a1cull);

        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }

    int32_t w8 = (int32_t)m_ld32(m, (uint32_t)p + 8u);
    if (w8 < 0x60000000) {
        c->x[0] = m_ld64(m, x19 + 0x10u);
        c->x[1] = p;
        t48_tailcall(c, 0x02f2f250ull);
        return;
    }

    uint32_t idx = (uint32_t)w8 - 0x60000000u;
    uint32_t cnt = m_ld32(m, x0 + 0x80u);
    uint64_t arr = m_ld64(m, x0 + 0x88u);
    uint64_t ent = (cnt > idx)
                       ? (arr + (uint64_t)((int64_t)(int32_t)idx * 0x32ll))
                       : arr;
    uint32_t boff = (uint32_t)m_ld8(m, (uint32_t)((int64_t)ent + (int64_t)w2) + 0x20u);
    c->x[0] = (uint64_t)m_ld32(m, (uint32_t)ent + boff);
}

// 4.6: 0x02665e80 (5 insns, pure leaf): BCSV relative header pointer getter
ACNH_HOT void hle_game_02665e80(Cpu *c) {
    uint64_t x0 = c->x[0];
    uint32_t w8 = m_ld32(c->mem, (uint32_t)x0);
    c->x[0] = (w8 == 0u) ? 0ull : (x0 - (uint64_t)w8);
}

// 4.7: 0x02665e60 (8 insns, pure leaf): BCSV column table pointer getter
ACNH_HOT void hle_game_02665e60(Cpu *c) {
    uint64_t x0 = c->x[0];
    if (x0 == 0ull) return;
    uint32_t off = (m_ld8(c->mem, (uint32_t)x0 + 0xau) == 0u) ? 0xcu : 0x1cu;
    c->x[0] = x0 + (uint64_t)off;
}

// 4.8: 0x02665e50 (3 insns, pure leaf): BCSV column count getter
ACNH_HOT void hle_game_02665e50(Cpu *c) {
    uint64_t x0 = c->x[0];
    if (x0 == 0ull) return;
    c->x[0] = (uint64_t)m_ld16(c->mem, (uint32_t)x0 + 8u);
}

// ============================================================================
// Registration Table (18 PCs)
// ============================================================================

static const GameHotHleEntry g_t48_wave_l_nonamc_table[] = {
    // Group 1 — L3 FieldRenderCache Hot Leaves (2 PCs)
    { 0x015683a0u, hle_game_015683a0, "game_015683a0_GridCoord10_toGridCoord5" },
    { 0x0166c710u, hle_game_0166c710, "game_0166c710_FieldRenderCache_calcWaterSplash" },
    // Group 2 — L4 Window C Step #6 Full Chain (4 PCs)
    { 0x017f64a0u, hle_game_017f64a0, "game_017f64a0_MainScene_step6Worker" },
    { 0x017f1570u, hle_game_017f1570, "game_017f1570_FieldGrid_flip7" },
    { 0x01ca4370u, hle_game_01ca4370, "game_01ca4370_ItemMgr_visitArray" },
    { 0x017f80c0u, hle_game_017f80c0, "game_017f80c0_Step6_itemVisitorCb" },
    // Group 3 — L6 Dialogue & nonAmc Hotspots (4 PCs)
    { 0x02c3eaf0u, hle_game_02c3eaf0, "game_02c3eaf0_aal_EmitterTransform_calc" },
    { 0x02c40cb0u, hle_game_02c40cb0, "game_02c40cb0_aal_EmitterMgr_calcAll" },
    { 0x01b27880u, hle_game_01b27880, "game_01b27880_DialogCtrl_tick" },
    { 0x02b673a0u, hle_game_02b673a0, "game_02b673a0_eui_Pane_walkRecursive" },
    // Group 4 — L7 HID + Small Player/Human Leaves (8 PCs)
    { 0x029b8e90u, hle_game_029b8e90, "game_029b8e90_sead_KeyboardMouseDevice_calc" },
    { 0x029baa20u, hle_game_029baa20, "game_029baa20_sead_SixAxisSensor_calc" },
    { 0x026623f0u, hle_game_026623f0, "game_026623f0_TableE8_getField60" },
    { 0x02662d70u, hle_game_02662d70, "game_02662d70_Table10_getField98" },
    { 0x02f29940u, hle_game_02f29940, "game_02f29940_ASParam_table32Lookup" },
    { 0x02665e80u, hle_game_02665e80, "game_02665e80_Bcsv_getHeaderRel" },
    { 0x02665e60u, hle_game_02665e60, "game_02665e60_Bcsv_getColumnTable" },
    { 0x02665e50u, hle_game_02665e50, "game_02665e50_Bcsv_getColumnCount" },
};

const GameHotHleEntry *game_hot_hle_t48_wave_l_nonamc_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_t48_wave_l_nonamc_table) / sizeof(g_t48_wave_l_nonamc_table[0]));
    }
    return g_t48_wave_l_nonamc_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void register_game_hot_hle_t48_wave_l_nonamc(void) {
    uint32_t count = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t48_wave_l_nonamc_entries(&count);
    for (uint32_t i = 0u; i < count; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}

void game_hot_hle_t48_register(void) {
    register_game_hot_hle_t48_wave_l_nonamc();
}
#endif
