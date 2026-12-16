// Native C HLE implementations of Tier-26 (W27C) ACNH v1.0.0 True Outdoor Island
// (`ISLAND_DAY1`) Hotspots — 20 primary functions + 6 vtable thunks + 7 FieldActor/Critter
// P1 0x01885950 subclass wrappers = 33 registered PCs:
//
// Cluster A — Top Island Micro-Leaves & Camera/World Hot Helpers:
//   1. 0x02c3b850: Global singleton getter (4 insns, 0.49-0.60% PC, pure leaf)
//   2. 0x02c49140: Global singleton getter (4 insns, 0.25-0.50% PC, pure leaf)
//   3. 0x0152c9e0: FieldPos iterator ptr +0x10 (2 insns, 0.50-0.70% PC, pure leaf)
//   4. 0x01660e60: Constant true predicate (2 insns, 0.50% PC, pure leaf)
//   5. 0x02afa1c0: Draw-sort key comparator (6 insns, 0.50% PC, pure leaf)
//   6. 0x02b25fb0: gsys::Light::calcFadeFactor (12 insns, 0.50% PC, pure leaf)
//   7. 0x0101adc0: FieldObj::ShapeBase::dtor (13 insns, 0.40-0.60% PC, inlines 2x no-ops)
//   8. 0x02c75760: sead::Camera::updateMatrix snapshot (37 insns, 0.35-0.80% self)
//
// Cluster B — Island Actor / Phase-1 / Event / Allocator Workhorses:
//   9. 0x01885950: FieldActor/Critter::calcPhase1State (54 insns, 0.21 ms p1prof, COLD main_p2)
//                  + 6 standalone 1-insn `b 0x01885950` thunks:
//                    0x01895560, 0x01897150, 0x0189b800, 0x018a3350, 0x018be3b0, 0x018c5f30
//                  + 7 COLD main_p2 subclass calcPhase1 wrappers calling 0x01885950:
//                    0x01891210, 0x018988d0, 0x018c0410, 0x018b33c0, 0x018b8600, 0x018c3200, 0x018a7d40
//  10. 0x01793d00: WorldMgr::dispatchListeners (57 insns, 0.32-0.40% self, ldarb-free fast path)
//  11. 0x0176c880: EventMgr::notifyList (58 insns, 0.50-1.15% PC, ldarb-free fast path)
//  12. 0x017c24a0: Actor::checkPlayerFieldDist (61 insns, 0.34% self, direct HLE subcalls)
//  13. 0x02f94330: hkThreadMemory::deallocate (70 insns, 0.24-0.60% PC)
//  14. 0x01071570: XLinkComponent::calcPhase2 (80 insns, 0.40% PC)
//  15. 0x01c8e460: Npc::checkLookTarget (112 insns, 0.44% self, direct hle_game_01c8e620)
//
// Cluster C — Heavy Island Terrain / FieldCol / gsys Render & Skeletal Blend Workhorses:
//  16. 0x02b001d0: gsys::ModelScene::setupViewUniforms (162 insns, 0.37% self)
//  17. 0x01176b10: FieldCol::queryQuadTwoTris (182 insns, 0.40-0.50% self)
//  18. 0x02b50b30: gsys::ShadowMap::buildViewUBO (198 insns, 0.50% self)
//  19. 0x02abd170: gsys::ModelAnimation::calcSkeletalBlend (292 insns, 0.30-0.60% self)
//  20. 0x0115eb20: FieldCol::solveWallSlide (474 insns, 0.30-0.50% self, 0x0115f290 callee)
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
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle.h"
#include "game_hot_hle_t26_island_hot.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "rt.h"
extern void hle_game_0118b470(Cpu *c);
extern void hle_game_0152b260(Cpu *c);
extern void hle_game_0152b280(Cpu *c);
extern void hle_game_017bd740(Cpu *c);
extern void hle_game_01c8e620(Cpu *c);
extern void hle_game_0295d330(Cpu *c);
// Weak fallback bodies for cross-TU direct calls (0 undefined weak relocs!)
__attribute__((weak)) void hle_game_0103fef0(Cpu *c) {
    c->pc = 0x0103fef0ull;
    rt_dispatch(c);
}
__attribute__((weak)) void hle_game_017d6d40(Cpu *c) {
    c->pc = 0x017d6d40ull;
    rt_dispatch(c);
}
__attribute__((weak)) void hle_game_02c75800(Cpu *c) {
    c->pc = 0x02c75800ull;
    rt_dispatch(c);
}
__attribute__((weak)) void hle_game_02ae0880(Cpu *c) {
    c->pc = 0x02ae0880ull;
    rt_dispatch(c);
}
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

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

ACNH_ALWAYS_INLINE void v_set_u32_zero_hi(Cpu *c, uint32_t reg, uint32_t bits) {
    uint8_t *dst = c->v[reg].b;
    le_st32(dst, bits);
    *(acnh_u32u *)(dst + 4) = 0u;
    *(acnh_u64u *)(dst + 8) = 0ull;
}

ACNH_ALWAYS_INLINE void v_set_f32_zero_hi(Cpu *c, uint32_t reg, float f) {
    v_set_u32_zero_hi(c, reg, f32_to_u32(f));
}

ACNH_ALWAYS_INLINE int t26_isnan_f32(float x) {
    return (f32_to_u32(x) & 0x7fffffffu) > 0x7f800000u;
}

// Exact ARM64 `fmin` semantics: NaN-propagating (quieted), -0.0 < +0.0.
ACNH_ALWAYS_INLINE float t26_fmin_f32(float a, float b) {
    uint32_t ua = f32_to_u32(a);
    uint32_t ub = f32_to_u32(b);
    if ((ua & 0x7fffffffu) > 0x7f800000u) return u32_to_f32(ua | 0x00400000u);
    if ((ub & 0x7fffffffu) > 0x7f800000u) return u32_to_f32(ub | 0x00400000u);
    if (((ua | ub) & 0x7fffffffu) == 0u) return u32_to_f32(ua | ub);
    return (a < b) ? a : b;
}

// Exact ARM64 `fmax` semantics: NaN-propagating (quieted), +0.0 > -0.0.
ACNH_ALWAYS_INLINE float t26_fmax_f32(float a, float b) {
    uint32_t ua = f32_to_u32(a);
    uint32_t ub = f32_to_u32(b);
    if ((ua & 0x7fffffffu) > 0x7f800000u) return u32_to_f32(ua | 0x00400000u);
    if ((ub & 0x7fffffffu) > 0x7f800000u) return u32_to_f32(ub | 0x00400000u);
    if (((ua | ub) & 0x7fffffffu) == 0u) return u32_to_f32(ua & ub);
    return (a > b) ? a : b;
}

// Exact ARM64 `fsqrt` semantics: preserves -0.0f/+0.0f, canonical QNaN on negative.
ACNH_ALWAYS_INLINE float t26_fsqrt_f32(float x) {
    uint32_t bits = f32_to_u32(x);
    if ((bits & 0x7fffffffu) == 0u) return x;
    if (bits > 0x80000000u && (bits & 0x7fffffffu) <= 0x7f800000u) {
        return u32_to_f32(0x7fc00000u);
    }
    if ((bits & 0x7fffffffu) > 0x7f800000u) {
        return u32_to_f32(bits | 0x00400000u);
    }
    return sqrtf(x);
}

// Exact ARM64 `fabd` semantics: |a - b| (preserves NaN without forcing sign bit if NaN).
ACNH_ALWAYS_INLINE float t26_fabd_f32(float a, float b) {
    float d = a - b;
    uint32_t bits = f32_to_u32(d);
    if ((bits & 0x7fffffffu) > 0x7f800000u) return d;
    return u32_to_f32(bits & 0x7fffffffu);
}

static __attribute__((noinline)) void t26_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

static __attribute__((noinline)) void t26_tailcall(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

// Forward declarations for Wave J direct-call skeletal blend helpers in this TU
void hle_game_0295cd80(Cpu *c);
void hle_game_0295d380(Cpu *c);
void hle_game_0295d3e0(Cpu *c);
void hle_game_0295a070(Cpu *c);
void hle_game_0295a100(Cpu *c);
// Wave M: Direct-call vt+0x40 Controller targets for 0x02c75760
void hle_game_02c77e60(Cpu *c);
void hle_game_011b2680(Cpu *c);

// Direct C HLE subcalls under normal runtime; routed through guest_call in standalone test
#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t26_call_0118b470(Cpu *c, uint64_t ret_lr) { (void)ret_lr; hle_game_0118b470(c); }
ACNH_ALWAYS_INLINE void t26_call_0152b260(Cpu *c, uint64_t ret_lr) { (void)ret_lr; hle_game_0152b260(c); }
ACNH_ALWAYS_INLINE void t26_call_0152b280(Cpu *c, uint64_t ret_lr) { (void)ret_lr; hle_game_0152b280(c); }
ACNH_ALWAYS_INLINE void t26_call_017bd740(Cpu *c, uint64_t ret_lr) { (void)ret_lr; hle_game_017bd740(c); }
ACNH_ALWAYS_INLINE void t26_call_01c8e620(Cpu *c, uint64_t ret_lr) { (void)ret_lr; hle_game_01c8e620(c); }
ACNH_ALWAYS_INLINE void t26_call_0295d330(Cpu *c, uint64_t ret_lr) { (void)ret_lr; hle_game_0295d330(c); }
ACNH_ALWAYS_INLINE void t26_call_0295cd80(Cpu *c, uint64_t ret_lr) { (void)ret_lr; hle_game_0295cd80(c); }
ACNH_ALWAYS_INLINE void t26_call_0295d3e0(Cpu *c, uint64_t ret_lr) { (void)ret_lr; hle_game_0295d3e0(c); }
ACNH_ALWAYS_INLINE void t26_call_0295d380(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_0295d380(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t26_call_0295a070(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_0295a070(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t26_call_0295a100(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_0295a100(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t26_tailcall_0295a100(Cpu *c) { hle_game_0295a100(c); }
ACNH_ALWAYS_INLINE void t26_call_0103fef0(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_0103fef0(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t26_call_017d6d40(Cpu *c, uint64_t ret_lr) {
    (void)ret_lr;
    hle_game_017d6d40(c);
}
ACNH_ALWAYS_INLINE void t26_call_02c75800(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_02c75800(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t26_call_02ae0880(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_02ae0880(c);
    c->x[30] = saved_lr;
}

// Fast native PPC32 sincosf matching libc_hle.c fast_sinf/fast_cosf bit-for-bit
// (< 1 ULP, zero rt_dispatch, single Cody-Waite reduction per angle, instant zero fast-path).
static inline void t26_fast_sincosf(float x, float *out_s, float *out_c) {
    if (x == 0.0f) {
        *out_s = x;
        *out_c = 1.0f;
        return;
    }
    const double INV_PIO2 = 6.36619772367581382e-01; // 2 / pi
    const double PIO2_HI  = 1.57079632673412561e+00; // 0x1.921fb54400000p+0
    const double PIO2_LO  = 6.07710050650619225e-11; // 0x1.0b4611a626331p-34
    double xd = (double)x;
    double fn = xd * INV_PIO2;
    int32_t k = (int32_t)((fn >= 0.0) ? (fn + 0.5) : (fn - 0.5));
    double kd = (double)k;
    float r = (float)((xd - kd * PIO2_HI) - kd * PIO2_LO);
    float r2 = r * r;
    const float S1 = -1.666666664e-01f;
    const float S2 =  8.333329309e-03f;
    const float S3 = -1.983931326e-04f;
    const float S4 =  2.718128930e-06f;
    float sv = r + (r * r2) * (S1 + r2 * (S2 + r2 * (S3 + r2 * S4)));
    const float C1 =  4.166666662e-02f;
    const float C2 = -1.388888348e-03f;
    const float C3 =  2.479945481e-05f;
    const float C4 = -2.720535733e-07f;
    float cv = (1.0f - 0.5f * r2) + (r2 * r2) * (C1 + r2 * (C2 + r2 * (C3 + r2 * C4)));
    int32_t q = k & 3;
    if (q == 0) {
        *out_s =  sv; *out_c =  cv;
    } else if (q == 1) {
        *out_s =  cv; *out_c = -sv;
    } else if (q == 2) {
        *out_s = -sv; *out_c = -cv;
    } else {
        *out_s = -cv; *out_c =  sv;
    }
}

// Single-word PPC32-atomic direct-mapped RTTI cache for 0x01c8e460's pure virtual
// HumanModel checkDerivedRuntimeTypeInfo([vtbl + 0x10]). Keyed on 8-byte aligned vtbl;
// bit 0 stores the immutable boolean result. Populated only after first vcall miss
// (so any static RTTI guards inside the callee initialize normally) and only when
// guard_va is initialized. Zero lwarx/stwcx. or 64-bit atomics.
static volatile uint32_t s_c8e460_rtti_cache[64];
#else
ACNH_ALWAYS_INLINE void t26_call_0103fef0(Cpu *c, uint64_t ret_lr) { t26_call(c, 0x0103fef0ull, ret_lr); }
ACNH_ALWAYS_INLINE void t26_call_017d6d40(Cpu *c, uint64_t ret_lr) { t26_call(c, 0x017d6d40ull, ret_lr); }
ACNH_ALWAYS_INLINE void t26_call_0118b470(Cpu *c, uint64_t ret_lr) { t26_call(c, 0x0118b470ull, ret_lr); }
ACNH_ALWAYS_INLINE void t26_call_0152b260(Cpu *c, uint64_t ret_lr) { t26_call(c, 0x0152b260ull, ret_lr); }
ACNH_ALWAYS_INLINE void t26_call_0152b280(Cpu *c, uint64_t ret_lr) { t26_call(c, 0x0152b280ull, ret_lr); }
ACNH_ALWAYS_INLINE void t26_call_017bd740(Cpu *c, uint64_t ret_lr) { t26_call(c, 0x017bd740ull, ret_lr); }
ACNH_ALWAYS_INLINE void t26_call_01c8e620(Cpu *c, uint64_t ret_lr) { t26_call(c, 0x01c8e620ull, ret_lr); }
ACNH_ALWAYS_INLINE void t26_call_0295d330(Cpu *c, uint64_t ret_lr) { t26_call(c, 0x0295d330ull, ret_lr); }
ACNH_ALWAYS_INLINE void t26_call_0295cd80(Cpu *c, uint64_t ret_lr) { t26_call(c, 0x0295cd80ull, ret_lr); }
ACNH_ALWAYS_INLINE void t26_call_0295d3e0(Cpu *c, uint64_t ret_lr) { t26_call(c, 0x0295d3e0ull, ret_lr); }
ACNH_ALWAYS_INLINE void t26_call_0295d380(Cpu *c, uint64_t ret_lr) { t26_call(c, 0x0295d380ull, ret_lr); }
ACNH_ALWAYS_INLINE void t26_call_0295a070(Cpu *c, uint64_t ret_lr) { t26_call(c, 0x0295a070ull, ret_lr); }
ACNH_ALWAYS_INLINE void t26_call_0295a100(Cpu *c, uint64_t ret_lr) { t26_call(c, 0x0295a100ull, ret_lr); }
ACNH_ALWAYS_INLINE void t26_tailcall_0295a100(Cpu *c) { t26_tailcall(c, 0x0295a100ull); }
ACNH_ALWAYS_INLINE void t26_call_02c75800(Cpu *c, uint64_t ret_lr) { t26_call(c, 0x02c75800ull, ret_lr); }
ACNH_ALWAYS_INLINE void t26_call_02ae0880(Cpu *c, uint64_t ret_lr) { t26_call(c, 0x02ae0880ull, ret_lr); }
#endif

// ============================================================================
// Cluster A — Micro-Leaves & Camera/World Hot Helpers
// ============================================================================

// 1. 0x02c3b850 (4 insns, 0.49-0.60% PC, pure leaf):
//    adrp x8, #0x42d0000; ldr x8, [x8, #0xf60]; ldr x0, [x8]; ret
ACNH_HOT void hle_game_02c3b850(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t ptr = m_ldp32(m, 0x042d0f60u);
    c->x[0] = m_ld64(m, ptr);
}

// 2. 0x02c49140 (4 insns, 0.25-0.50% PC, pure leaf):
//    adrp x8, #0x42d3000; ldr x8, [x8, #0xc98]; ldr x0, [x8]; ret
ACNH_HOT void hle_game_02c49140(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t ptr = m_ldp32(m, 0x042d3c98u);
    c->x[0] = m_ld64(m, ptr);
}

// 3. 0x0152c9e0 (2 insns, 0.50-0.70% PC, pure leaf):
//    add x0, x0, #0x10; ret
ACNH_HOT void hle_game_0152c9e0(Cpu *c) {
    c->x[0] = c->x[0] + 0x10ull;
}

// 4. 0x01660e60 (2 insns, 0.50% PC, pure leaf):
//    mov w0, #1; ret
ACNH_HOT void hle_game_01660e60(Cpu *c) {
    c->x[0] = 1ull;
}

// 5. 0x02afa1c0 (6 insns, 0.50% PC, pure leaf):
//    Draw-sort comparator: (u32)(*(u16*)(*(ptr*)x1 + 0xb4) - *(u16*)(*(ptr*)x0 + 0xb4))
ACNH_HOT void hle_game_02afa1c0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t p1 = m_ldp32(m, (uint32_t)c->x[1]);
    uint32_t p0 = m_ldp32(m, (uint32_t)c->x[0]);
    uint32_t k1 = (uint32_t)m_ld16(m, p1 + 0xb4u);
    uint32_t k0 = (uint32_t)m_ld16(m, p0 + 0xb4u);
    c->x[0] = (uint64_t)(uint32_t)(k1 - k0);
}

// 6. 0x02b25fb0 (12 insns, 0.50% PC, pure leaf):
//    gsys::Light::calcFadeFactor: clamp(s0, 0, 1) * clamp(s3, 0, 1)
//    Exact ARM64 fmin + fcmp #0.0 + fcsel(mi) semantics (preserves -0.0f & NaN!).
ACNH_HOT void hle_game_02b25fb0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    float s0 = m_ldf32(m, self + 0x4d8u);
    float s3 = m_ldf32(m, self + 0x59cu);
    float m0 = t26_fmin_f32(s0, 1.0f);
    float m3 = t26_fmin_f32(s3, 1.0f);
    // fcmp s0, #0.0; fcsel s2, 0.0f, m0, mi  (mi = strictly < 0.0f, false on NaN & -0.0f)
    float c0 = (s0 < 0.0f) ? 0.0f : m0;
    float c3 = (s3 < 0.0f) ? 0.0f : m3;
    v_set_f32_zero_hi(c, 0u, c0 * c3);
}

// 7. 0x0101adc0 (13 insns, 0.40-0.60% PC, pure leaf after inlining 0x0101a400 -> 0x0101ab10 ret):
//    FieldObj::ShapeBase::dtor: stores [*(u64*)0x042d1408 + 0x10] into [x0], returns x0.
ACNH_HOT void hle_game_0101adc0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint64_t vt = m_ld64(m, 0x042d1408u) + 0x10ull;
    m_st64(m, self, vt);
    // 0x0101a400 is `b 0x0101ab10`, and 0x0101ab10 is `ret` (pure no-ops).
    // x0 is preserved (returns original self).
}

// Wave M: 0x02c77e60 (105 insns, pure leaf) — Controller::calcGyro vt+0x40 target #1
ACNH_HOT void hle_game_02c77e60(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t mask = m_ld32(m, self + 0xc30u);
    uint32_t mgr  = m_ldp32(m, m_ldp32(m, 0x042d08e0u));

    m_st32(m, self + 0x150u, 0u);
    m_st64(m, self + 0x148u, 0ull);

    uint32_t bit;
    if      ((mask & (1u << 0)) != 0u) bit = 0u;
    else if ((mask & (1u << 1)) != 0u) bit = 1u;
    else if ((mask & (1u << 2)) != 0u) bit = 2u;
    else if ((mask & (1u << 3)) != 0u) bit = 3u;
    else if ((mask & (1u << 4)) != 0u) bit = 4u;
    else if ((mask & (1u << 5)) != 0u) bit = 5u;
    else if ((mask & (1u << 6)) != 0u) bit = 6u;
    else if ((mask & (1u << 7)) != 0u) bit = 7u;
    else if ((mask & (1u << 8)) != 0u) bit = 8u;
    else return;

    uint32_t slot = mgr + 0x330u; // index 0 < 5 -> mgr + 0x330
    uint32_t cap  = m_ld32(m, slot);
    uint32_t arr  = m_ldp32(m, slot + 8u);
    uint32_t idx  = (cap > bit) ? bit : 0u;
    uint32_t src  = m_ldp32(m, arr + (idx << 3));

    uint64_t cnt_pair = m_ld64(m, src + 0x14cu);
    m_st64(m, self + 0x14cu, cnt_pair);
    uint32_t hdr = m_ld32(m, src + 0x148u);
    m_st32(m, self + 0x148u, hdr);

    int32_t c0  = (int32_t)(uint32_t)cnt_pair;
    int32_t c1  = (int32_t)(uint32_t)(cnt_pair >> 32);
    int32_t cnt = (c0 > c1) ? c0 : c1;
    if (cnt < 1) return;

    uint32_t src_base = src + 0x154u;
    uint32_t dst_base = self + 0x154u;
    for (int32_t i = 0; i < cnt; i++) {
        uint32_t off = ((uint32_t)i < 16u) ? ((uint32_t)i * 0xa8u) : 0u;
        memcpy(m + dst_base + off, m + src_base + off, 0xa8u);
    }
}

// Wave M: 0x011b2680 (80 insns) — Controller::calcGyro vt+0x40 target #2
ACNH_HOT void hle_game_011b2680(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t self     = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp             = saved_sp - 0x20ull;

    m_st32(m, self + 0x150u, 0u);
    m_st64(m, self + 0x148u, 0ull);

    c->x[0] = 0ull;
    t26_call(c, 0x02efbf30ull, 0x011b26a0ull);
    uint32_t src = (uint32_t)c->x[0];

    int32_t c0  = (int32_t)m_ld32(m, src + 0x14cu);
    int32_t c1  = (int32_t)m_ld32(m, src + 0x150u);
    uint32_t h  = m_ld32(m, src + 0x148u);
    m_st32(m, self + 0x14cu, (uint32_t)c0);
    m_st32(m, self + 0x150u, (uint32_t)c1);
    m_st32(m, self + 0x148u, h);

    int32_t cnt = (c0 > c1) ? c0 : c1;
    if (cnt >= 1) {
        uint32_t src_base = src + 0x154u;
        uint32_t dst_base = self + 0x154u;
        for (int32_t i = 0; i < cnt; i++) {
            uint32_t off = ((uint32_t)i < 16u) ? ((uint32_t)i * 0xa8u) : 0u;
            memcpy(m + dst_base + off, m + src_base + off, 0xa8u);
        }
    }

    c->sp = saved_sp;
}

// 8. 0x02c75760 (37 insns, 0.35-0.80% self):
//    sead::Camera::updateMatrix snapshot: copies [x0+8..0xa7] -> [x0+0xa8..0x147] (0xa0 bytes),
//    invokes vtable+0x38 if [x0+0xbd8]==0 and vtable+0x40 if [x0+0xbd9]==0, clears [x0+0xbd8..0xbd9].
ACNH_HOT void hle_game_02c75760(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    // 0x02c7577c (memcpy 0x90 bytes) + 0x02c75780..0x02c75798 (16 bytes) = contiguous 0xa0 copy
    memcpy(m + x19 + 0xa8u, m + x19 + 8u, 0xa0u);

    if (m_ld8(m, x19 + 0xbd8u) == 0u) {
        uint32_t vt = m_ldp32(m, x19);
        uint64_t fn = m_ld64(m, vt + 0x38u);
        c->x[0] = (uint64_t)x19;
        if (__builtin_expect(fn == 0x02c75800ull, 1)) {
            t26_call_02c75800(c, 0x02c757ccull);
        } else {
            t26_call(c, fn, 0x02c757ccull);
        }
    }
    if (m_ld8(m, x19 + 0xbd9u) == 0u) {
        uint32_t vt = m_ldp32(m, x19);
        uint64_t fn = m_ld64(m, vt + 0x40u);
        c->x[0] = (uint64_t)x19;
#ifndef GAME_HOT_HLE_STANDALONE
        if (fn == 0x02c77e60ull) {
            uint64_t saved_lr = c->x[30];
            c->x[30] = 0x02c757e4ull;
            hle_game_02c77e60(c);
            c->x[30] = saved_lr;
        } else if (fn == 0x011b2680ull) {
            uint64_t saved_lr = c->x[30];
            c->x[30] = 0x02c757e4ull;
            hle_game_011b2680(c);
            c->x[30] = saved_lr;
        } else {
            t26_call(c, fn, 0x02c757e4ull);
        }
#else
        t26_call(c, fn, 0x02c757e4ull);
#endif
    }

    m_st16(m, x19 + 0xbd8u, 0u);
    c->sp = saved_sp;
}

// ============================================================================
// Cluster B — Island Actor / P1 / Event / Allocator Workhorses
// ============================================================================

// 9. 0x01885950 (54 insns + 6 thunks, 0.21 ms p1prof, COLD main_p2):
//    FieldActor/Critter::calcPhase1State
//    Inlines 4-insn pure leaves 0x01953650 (*(u32*)(p+0x2d0)==3) and 0x01953630 (*(u32*)(p+0x2d0)!=0).
ACNH_HOT void hle_game_01885950(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    // 0x01885960: bl 0x01954e20([x19 + 0x3d0])
    c->x[0] = m_ld64(m, x19 + 0x3d0u);
    t26_call(c, 0x01954e20ull, 0x01885968ull);
    if ((c->x[0] & 1ull) != 0ull) {
        m_st32(m, x19 + 0x3e4u, 0u);
    }

    if (m_ld8(m, x19 + 0x432u) != 0u) {
        c->x[0] = (uint64_t)x19;
        c->sp = saved_sp;
        t26_tailcall(c, 0x018d9070ull);
        return;
    }

    uint64_t p = m_ld64(m, x19 + 0x3d0u);
    if (p == 0ull) {
        c->x[0] = (uint64_t)x19;
        c->sp = saved_sp;
        t26_tailcall(c, 0x018d9070ull);
        return;
    }

    // Inlined 0x01953650 (4 insns, pure leaf): *(u32*)(p + 0x2d0) == 3
    uint32_t state = m_ld32(m, (uint32_t)p + 0x2d0u);
    if (state == 3u) {
        // 0x01885998..0x018859c8
        c->x[0] = p;
        t26_call(c, 0x01954e00ull, 0x018859a8ull);
        if ((c->x[0] & 1ull) == 0ull) {
            c->sp = saved_sp;
            return;
        }
        c->x[0] = m_ld64(m, x19 + 0x3d0u);
        t26_call(c, 0x01954e10ull, 0x018859b4ull);
        if ((c->x[0] & 1ull) == 0ull) {
            c->sp = saved_sp;
            return;
        }
        p = m_ld64(m, x19 + 0x3d0u);
        if (p == 0ull) {
            c->sp = saved_sp;
            return;
        }
        c->x[0] = p;
        c->sp = saved_sp;
        t26_tailcall(c, 0x010295b0ull);
        return;
    }

    // Inlined 0x01953630 (4 insns, pure leaf): *(u32*)(p + 0x2d0) != 0
    if (state != 0u) {
        c->sp = saved_sp;
        return;
    }

    // 0x018859e4..0x01885a24
    p = m_ld64(m, x19 + 0x3d0u);
    if (p == 0ull) {
        c->x[0] = (uint64_t)x19;
        c->sp = saved_sp;
        t26_tailcall(c, 0x018d9070ull);
        return;
    }
    c->x[0] = p;
    t26_call(c, 0x01954e20ull, 0x018859f0ull);
    if ((c->x[0] & 1ull) == 0ull || m_ld8(m, x19 + 0x433u) != 0u) {
        c->x[0] = (uint64_t)x19;
        c->sp = saved_sp;
        t26_tailcall(c, 0x018d9070ull);
        return;
    }

    c->x[0] = m_ld64(m, x19 + 0x3d0u);
    t26_call(c, 0x01954e40ull, 0x01885a04ull);
    uint64_t arg1 = c->x[0];

    uint32_t vt = m_ldp32(m, x19);
    uint64_t vfn = m_ld64(m, vt + 0x218u);
    c->x[0] = (uint64_t)x19;
    c->x[1] = arg1;
    t26_call(c, vfn, 0x01885a18ull);

    c->x[0] = (uint64_t)x19;
    c->sp = saved_sp;
    t26_tailcall(c, 0x018d9070ull);
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t26_call_01885950(Cpu *c, uint64_t ret_lr) { (void)ret_lr; hle_game_01885950(c); }
#else
ACNH_ALWAYS_INLINE void t26_call_01885950(Cpu *c, uint64_t ret_lr) { t26_call(c, 0x01885950ull, ret_lr); }
#endif

// 9b. 0x01891210, 0x018988d0, 0x018c0410 (3x identical 17-insn COLD main_p2 P1 wrappers):
//     Calls 0x01885950(self); if [self+0x3d8] != 0 && (0x019e0520(self+0x498) & 1),
//     tail-calls 0x01199370([self+0x3d8]).
ACNH_ALWAYS_INLINE void t26_01885950_post_19e0520(Cpu *c, uint64_t lr1, uint64_t lr2) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    t26_call_01885950(c, lr1);
    if (m_ld64(m, x19 + 0x3d8u) != 0ull) {
        c->x[0] = (uint64_t)(x19 + 0x498u);
        t26_call(c, 0x019e0520ull, lr2);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = m_ld64(m, x19 + 0x3d8u);
            c->sp = saved_sp;
            t26_tailcall(c, 0x01199370ull);
            return;
        }
    }
    c->sp = saved_sp;
}

static ACNH_HOT void hle_game_01891210(Cpu *c) {
    t26_01885950_post_19e0520(c, 0x01891224ull, 0x01891234ull);
}

static ACNH_HOT void hle_game_018988d0(Cpu *c) {
    t26_01885950_post_19e0520(c, 0x018988e4ull, 0x018988f4ull);
}

static ACNH_HOT void hle_game_018c0410(Cpu *c) {
    t26_01885950_post_19e0520(c, 0x018c0424ull, 0x018c0434ull);
}

// 9c. 0x018b33c0 (23 insns, COLD main_p2 P1 wrapper):
//     Calls 0x01885950(self); if [self+0x4e8] == 1, claims global slot [*(0x042d3eb8)+0x620]
//     with owner actor ID (state -> 2) or transitions to state 3 if already occupied.
static ACNH_HOT void hle_game_018b33c0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    t26_call_01885950(c, 0x018b33d4ull);
    if (m_ld32(m, x19 + 0x4e8u) == 1u) {
        uint32_t g = m_ldp32(m, m_ldp32(m, 0x042d3eb8u));
        if (m_ld32(m, g + 0x620u) != 0u) {
            m_st32(m, x19 + 0x4e8u, 3u);
        } else {
            uint32_t owner = m_ldp32(m, x19 + 0x48u);
            m_st32(m, g + 0x620u, m_ld32(m, owner + 0x230u));
            m_st32(m, x19 + 0x4e8u, 2u);
        }
    }
    c->sp = saved_sp;
}

// 9d. 0x018b8600 (32 insns, COLD main_p2 P1 wrapper):
//     Calls 0x01885950(self); inlines 2-insn 0x018d8c70 ([self+0x280]) and 3-insn 0x01197d10
//     ([self+0x300]+0x278); when state == 4 || state == 7, emits effect via 0x01f588a0 + 0x014be580.
static ACNH_HOT void hle_game_018b8600(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x30ull);
    c->sp = (uint64_t)sp;

    t26_call_01885950(c, 0x018b8618ull);
    uint32_t st = m_ld32(m, x19 + 0x280u);
    if (st == 4u || st == 7u) {
        uint64_t x20 = m_ld64(m, m_ldp32(m, 0x042d3e60u));
        c->x[0] = (uint64_t)(sp + 8u);
        c->x[1] = 0x17full;
        t26_call(c, 0x01f588a0ull, 0x018b8650ull);

        uint64_t pos_va = m_ld64(m, x19 + 0x300u) + 0x278ull;
        v_set_u32_zero_hi(c, 0u, m_ld32(m, x19 + 0x534u));
        c->x[0] = x20;
        c->x[1] = (uint64_t)x19;
        c->x[2] = (uint64_t)(sp + 8u);
        c->x[3] = pos_va;
        t26_call(c, 0x014be580ull, 0x018b8670ull);
    }
    c->sp = saved_sp;
}

// 9e. 0x018c3200 (16 insns, COLD main_p2 P1 wrapper):
//     Lazily evaluates 0x018c3240(self) into [self+0x4c8] if 0 (else normalizes to 1),
//     then tail-calls 0x01885950(self).
static ACNH_HOT void hle_game_018c3200(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    if (m_ld8(m, x19 + 0x4c8u) != 0u) {
        m_st8(m, x19 + 0x4c8u, 1u);
    } else {
        c->x[0] = (uint64_t)x19;
        t26_call(c, 0x018c3240ull, 0x018c3228ull);
        m_st8(m, x19 + 0x4c8u, (uint8_t)(c->x[0] & 1ull));
    }

    c->x[0] = (uint64_t)x19;
    c->sp = saved_sp;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_01885950(c);
#else
    t26_tailcall(c, 0x01885950ull);
#endif
}

// 9f. 0x018a7d40 (91 insns, COLD main_p2 P1 wrapper):
//     Calls 0x01885950(self); inlines 0x018d8c70 ([self+0x280]) and 0x01197d10 ([self+0x300]+0x278);
//     when state == 4 || state == 7, builds exact Mtx34 from sead sinCosIdx table (0x042d1428)
//     and emits effect via 0x01f588a0(sp+8, 0x560) + 0x014be590(x20, self, sp+8, sp+0x10, 1.0f).
static ACNH_HOT void hle_game_018a7d40(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)sp;

    t26_call_01885950(c, 0x018a7d58ull);
    uint32_t st = m_ld32(m, x19 + 0x280u);
    if (st == 4u || st == 7u) {
        uint32_t w8  = m_ld32(m, x19 + 0x520u);
        uint32_t x9  = m_ldp32(m, 0x042d1428u);
        float    s2  = m_ldf32(m, x9 + 8u);
        float    s3  = m_ldf32(m, x9 + 12u);
        float    s0  = (float)(w8 & 0xffffffu);
        float    s4  = 0.0f;
        float    s5  = m_ldf32(m, x9 + 0u);
        float    s6  = m_ldf32(m, x9 + 4u);
        float    s1  = u32_to_f32(0x33800000u); // 2^-24 (0x039d5c7c)
        s6 = s6 * s4;
        s3 = s3 * s4;
        uint32_t x8  = x9 + ((w8 >> 20) & 0xff0u);
        s4 = m_ldf32(m, x8 + 0u);
        float    s7  = m_ldf32(m, x8 + 4u);
        s5 = s5 + s6;
        s0 = s0 * s1;
        s2 = s2 + s3;
        s3 = m_ldf32(m, x8 + 8u);
        s6 = m_ldf32(m, x8 + 12u);
        s1 = s0 * s7;
        s0 = s0 * s6;
        s6 = s5 * s2;
        s0 = s3 + s0;
        s1 = s4 + s1;
        s3 = s5 * s5;
        s4 = u32_to_f32(f32_to_u32(s5) ^ 0x80000000u); // fneg s4, s5
        s7 = s2 * s2;
        m_stf32(m, sp + 0x38u, s7);
        m_stf32(m, sp + 0x30u, s4);
        m_stf32(m, sp + 0x34u, s6);
        s4 = s2 * s1;
        s2 = s2 * s0;
        s6 = s3 * s0;
        s3 = s3 * s1;
        s1 = s5 * s1;
        s7 = s5 * s0;
        m_stf32(m, sp + 0x10u, s2);
        s3 = s3 + s2;
        s2 = s5 * s2;
        float s17 = s5 * s4;
        s6 = s6 - s4;
        s1 = s1 + s2;
        s0 = s17 - s7;
        m_stf32(m, sp + 0x14u, s6);
        m_stf32(m, sp + 0x18u, s1);
        m_stf32(m, sp + 0x28u, s0);
        m_stf32(m, sp + 0x20u, s4);
        m_stf32(m, sp + 0x24u, s3);

        uint32_t pos_va = (uint32_t)(m_ld64(m, x19 + 0x300u) + 0x278ull);
        m_st32(m, sp + 0x1cu, m_ld32(m, pos_va + 0u));
        m_st32(m, sp + 0x2cu, m_ld32(m, pos_va + 4u));
        m_st32(m, sp + 0x3cu, m_ld32(m, pos_va + 8u));

        uint64_t x20 = m_ld64(m, m_ldp32(m, 0x042d3e60u));
        c->x[0] = (uint64_t)(sp + 8u);
        c->x[1] = 0x560ull;
        t26_call(c, 0x01f588a0ull, 0x018a7e84ull);

        v_set_u32_zero_hi(c, 0u, 0x3f800000u); // 1.0f
        c->x[0] = x20;
        c->x[1] = (uint64_t)x19;
        c->x[2] = (uint64_t)(sp + 8u);
        c->x[3] = (uint64_t)(sp + 0x10u);
        t26_call(c, 0x014be590ull, 0x018a7e9cull);
    }
    c->sp = saved_sp;
}

// 10. 0x01793d00 (57 insns, 0.32-0.40% self):
//     WorldMgr::dispatchListeners: 32-slot loop [x0+0x40..0x13f], eliminates ldarb barrier.
ACNH_HOT void hle_game_01793d00(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t base = (uint32_t)c->x[0] + 0x40u;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x50ull;

    uint32_t guard_va = m_ldp32(m, 0x042e7078u);
    uint32_t rtti_va  = m_ldp32(m, 0x042e7080u);
    uint64_t rtti_vt  = m_ld64(m, 0x042e70a0u) + 0x10ull;

    for (uint32_t off = 0u; off < 0x100u; off += 8u) {
        uint64_t elem64 = m_ld64(m, base + off);
        if (elem64 == 0ull) {
            continue;
        }
        uint32_t elem = (uint32_t)elem64;

        // 0x01793d64: bl 0x02f027b0()
        // Note: ARM64 does NOT set x0 before bl 0x02f027b0 (0x02f027b0 takes 0 args).
        t26_call(c, 0x02f027b0ull, 0x01793d68ull);
        uint32_t w25 = 0u;
        if (c->x[0] != 0ull) {
            if (m_ld32(m, (uint32_t)c->x[0] + 8u) == 4u) {
                w25 = 1u;
            }
        }

        // Static local RTTI guard check (ldarb-free fast path on bit 0)
        if ((m_ld8(m, guard_va) & 1u) == 0u) {
            c->x[0] = (uint64_t)guard_va;
            t26_call(c, 0x0320e3e0ull, 0x01793d48ull);
            if ((uint32_t)c->x[0] != 0u) {
                m_st64(m, rtti_va, rtti_vt);
                c->x[0] = (uint64_t)guard_va;
                t26_call(c, 0x0320e3f0ull, 0x01793d58ull);
            }
        }

        uint32_t vt = m_ldp32(m, elem);
        uint64_t check_fn = m_ld64(m, vt);
        c->x[0] = elem64;
        c->x[1] = (uint64_t)rtti_va;
        t26_call(c, check_fn, 0x01793da8ull);

        if (((w25 | (uint32_t)c->x[0]) & 1u) != 0u) {
            uint32_t vt2 = m_ldp32(m, elem);
            uint64_t cb_fn = m_ld64(m, vt2 + 0x78u);
            c->x[0] = elem64;
            t26_call(c, cb_fn, 0x01793dc0ull);
        }
    }

    c->sp = saved_sp;
}

// 11. 0x0176c880 (58 insns, 0.50-1.15% PC!):
//     EventMgr::notifyList: intrusive doubly-linked list walk, eliminates ldarb barrier.
ACNH_HOT void hle_game_0176c880(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x0_mgr = (uint32_t)c->x[0];
    uint64_t x19_ev = c->x[1];
    uint32_t ev_kind = m_ld32(m, (uint32_t)x19_ev);
    if (ev_kind != 6u && ev_kind != 3u) {
        return;
    }

    uint32_t head = x0_mgr + 0x10u;
    uint32_t node = m_ldp32(m, x0_mgr + 0x18u);
    if (node == head) {
        return;
    }

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x50ull;

    uint32_t w20_flag = (ev_kind != 3u) ? 1u : 0u;
    uint32_t guard_va = m_ldp32(m, 0x042e6ff8u);
    uint32_t rtti_va  = m_ldp32(m, 0x042e7000u);
    uint64_t rtti_vt  = m_ld64(m, 0x042e7008u) + 0x10ull;

    do {
        uint64_t obj64 = m_ld64(m, node + 0x10u);
        if ((m_ld8(m, guard_va) & 1u) == 0u) {
            c->x[0] = (uint64_t)guard_va;
            t26_call(c, 0x0320e3e0ull, 0x0176c8ecull);
            if ((uint32_t)c->x[0] != 0u) {
                m_st64(m, rtti_va, rtti_vt);
                c->x[0] = (uint64_t)guard_va;
                t26_call(c, 0x0320e3f0ull, 0x0176c8fcull);
            }
        }
        if (obj64 != 0ull) {
            uint32_t obj = (uint32_t)obj64;
            uint32_t vt = m_ldp32(m, obj);
            uint64_t check_fn = m_ld64(m, vt);
            c->x[0] = obj64;
            c->x[1] = (uint64_t)rtti_va;
            t26_call(c, check_fn, 0x0176c928ull);
            if ((c->x[0] & 1ull) != 0ull) {
                uint32_t vt2 = m_ldp32(m, obj);
                uint64_t notify_fn = m_ld64(m, vt2 + 0xf0u);
                c->x[0] = obj64;
                c->x[1] = (uint64_t)w20_flag;
                c->x[2] = x19_ev;
                t26_call(c, notify_fn, 0x0176c944ull);
            }
        }
        node = m_ldp32(m, node + 8u);
    } while (node != head);

    c->sp = saved_sp;
}

// 12. 0x017c24a0 (61 insns, 0.34% self):
//     Actor::checkPlayerFieldDist: direct-calls hle_game_017bd740, hle_game_0152b280,
//     hle_game_0152b260, skips 2x 1-insn no-op 0x0152b3e0!
ACNH_HOT void hle_game_017c24a0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19_pos = (uint32_t)c->x[0];
    uint32_t w20_skip_dist = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x80ull);
    c->sp = (uint64_t)sp;

    // 0x017c24c0: bl 0x017bd740() -> returns HFA (s0, s1, s2)
    t26_call_017bd740(c, 0x017c24c4ull);
    float s9_px = v_get_f32(c, 0u);
    float s8_pz = v_get_f32(c, 2u);

    // 0x017c24d4: bl 0x0152b280(sp + 0x18, x19)
    c->x[0] = (uint64_t)(sp + 0x18u);
    c->x[1] = (uint64_t)x19_pos;
    t26_call_0152b280(c, 0x017c24d8ull);

    // 0x017c24dc: bl 0x0152b260(sp + 8)
    c->x[0] = (uint64_t)(sp + 8u);
    t26_call_0152b260(c, 0x017c24e0ull);

    // 0x017c24e4: bl 0x01a13760(sp + 0x28)
    c->x[0] = (uint64_t)(sp + 0x28u);
    t26_call(c, 0x01a13760ull, 0x017c24e8ull);

    // 0x017c24f8: bl 0x01a14d00(sp + 0x28, 0, sp + 0x18, sp + 8)
    c->x[0] = (uint64_t)(sp + 0x28u);
    c->x[1] = 0ull;
    c->x[2] = (uint64_t)(sp + 0x18u);
    c->x[3] = (uint64_t)(sp + 8u);
    t26_call(c, 0x01a14d00ull, 0x017c24fcull);
    uint64_t x21 = c->x[0];

    // 0x017c2504: bl 0x01a13820(sp + 0x28)
    c->x[0] = (uint64_t)(sp + 0x28u);
    t26_call(c, 0x01a13820ull, 0x017c2508ull);

    // 0x017c250c & 0x017c2514: 2x bl 0x0152b3e0 (pure 1-insn `ret` no-ops — skipped!)

    // 0x017c251c: bl 0x01f59280(x21)
    c->x[0] = x21;
    t26_call(c, 0x01f59280ull, 0x017c2520ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }

    if ((w20_skip_dist & 1u) != 0u) {
        c->x[0] = 1ull;
        c->sp = saved_sp;
        return;
    }

    float dx = s9_px - m_ldf32(m, x19_pos);
    float dz = s8_pz - m_ldf32(m, x19_pos + 8u);
    float dist_sq = (dx * dx) + (dz * dz);
    float dist = t26_fsqrt_f32(dist_sq);
    if (t26_isnan_f32(dist)) {
        v_set_f32_zero_hi(c, 0u, dist_sq);
        t26_call(c, 0x0320e570ull, 0x017c256cull);
        dist = v_get_f32(c, 0u);
    }
    // b.ls 5.0f (<= 5.0f, false on NaN) -> 1, else 0
    c->x[0] = (dist <= 5.0f) ? 1ull : 0ull;
    c->sp = saved_sp;
}

// 13. 0x02f94330 (70 insns, 0.24-0.60% PC):
//     hkThreadMemory::deallocate: fast-path freelist push, inlines 0x02f71620 (memcpy).
ACNH_HOT void hle_game_02f94330(Cpu *c) {
    uint64_t x19_ptr = c->x[1];
    if (x19_ptr == 0ull) {
        return;
    }

    uint8_t *m = c->mem;
    uint32_t x20_self = (uint32_t)c->x[0];
    uint64_t size = c->x[2];

    if (size > 0x2000ull) {
        uint64_t mgr64 = m_ld64(m, x20_self + 8u);
        uint32_t vt = m_ldp32(m, (uint32_t)mgr64);
        uint64_t fn = m_ld64(m, vt + 0x18u);
        c->x[0] = mgr64;
        c->x[1] = x19_ptr;
        c->x[2] = size;
        t26_tailcall(c, fn);
        return;
    }

    int32_t idx;
    if (size <= 0x280ull) {
        uint32_t tbl = m_ldp32(m, 0x0432a100u);
        idx = (int32_t)m_ld8(m, tbl + (uint32_t)((size + 0xfull) >> 4));
    } else {
        uint32_t tbl = m_ldp32(m, 0x0432a108u);
        uint32_t off = (uint32_t)(((size - 1ull) >> 8) & ~3ull);
        idx = (int32_t)m_ld32(m, tbl + off);
    }

    uint32_t row_base = (uint32_t)((int64_t)x20_self + (int64_t)idx * 0x48ll);
    uint32_t count_va = row_base + 0x58u;
    int32_t cnt = (int32_t)m_ld32(m, count_va);
    if (cnt <= 7) {
        m_st32(m, count_va, (uint32_t)(cnt + 1));
        uint32_t slot_va = (uint32_t)((int64_t)row_base + (int64_t)cnt * 8ll + 0x18ll);
        m_st64(m, slot_va, x19_ptr);
        return;
    }

    // Flush full small-block cache row back to backing allocator
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;

    uint32_t sz_tbl = m_ldp32(m, 0x0432a0f8u);
    uint32_t elem_sz = m_ld32(m, (uint32_t)((int64_t)sz_tbl + (int64_t)idx * 4ll));
    uint64_t mgr64 = m_ld64(m, x20_self + 8u);
    uint32_t vt = m_ldp32(m, (uint32_t)mgr64);
    uint64_t flush_fn = m_ld64(m, vt + 0x30u);
    uint32_t x21_arr = row_base + 0x18u;

    c->x[0] = mgr64;
    c->x[1] = (uint64_t)x21_arr;
    c->x[2] = 5ull;
    c->x[3] = (uint64_t)elem_sz;
    t26_call(c, flush_fn, 0x02f94410ull);

    // 0x02f94424: bl 0x02f71620 (b memcpy) -> 0x18 bytes from row_base+0x40 to row_base+0x18
    memmove(m + x21_arr, m + row_base + 0x40u, 0x18u);
    m_st64(m, row_base + 0x30u, x19_ptr);
    m_st32(m, count_va, 4u);

    c->sp = saved_sp;
}

// 14. 0x01071570 (80 insns, 0.40% PC):
//     XLinkComponent::calcPhase2: builds XYZ Euler Mtx34 from u32 angles at [body+0x2b0..0x2b8],
//     copies pos from [body+0x278..0x280], tail-calls vtable+0x120.
//     Wave K: replaces 6x rt_dispatch sinf/cosf with 3x inline native t26_fast_sincosf (bit-exact
//     with libc_hle.c fast_sinf/fast_cosf, instant zero-angle fast-path, zero rt_dispatch).
ACNH_HOT void hle_game_01071570(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t owner = m_ldp32(m, x19 + 0x48u);
    uint32_t x20 = m_ldp32(m, owner + 0x68u);

    if (x20 != 0u) {
        const float scale = u32_to_f32(0x30c90fdbu); // 2*pi / 2^32 (0x039d63cc)
        uint32_t ax = m_ld32(m, x20 + 0x2b0u);
        uint32_t ay = m_ld32(m, x20 + 0x2b4u);
        uint32_t az = m_ld32(m, x20 + 0x2b8u);
        float rx = (float)ax * scale;
        float ry = (float)ay * scale;
        float rz = (float)az * scale;

        float sx, sy, sz, cx, cy, cz;
#ifdef GAME_HOT_HLE_STANDALONE
        uint64_t saved_sp = c->sp;
        c->sp = saved_sp - 0x50ull;

        v_set_f32_zero_hi(c, 0u, rx);
        t26_call(c, 0x0320e580ull, 0x010715ccull); // sinf(rx)
        sx = v_get_f32(c, 0u); // s11

        v_set_f32_zero_hi(c, 0u, ry);
        t26_call(c, 0x0320e580ull, 0x010715d8ull); // sinf(ry)
        sy = v_get_f32(c, 0u); // s12

        v_set_f32_zero_hi(c, 0u, rz);
        t26_call(c, 0x0320e580ull, 0x010715e4ull); // sinf(rz)
        sz = v_get_f32(c, 0u); // s13

        v_set_f32_zero_hi(c, 0u, rx);
        t26_call(c, 0x0320e590ull, 0x010715f0ull); // cosf(rx)
        cx = v_get_f32(c, 0u); // s8

        v_set_f32_zero_hi(c, 0u, ry);
        t26_call(c, 0x0320e590ull, 0x010715fcull); // cosf(ry)
        cy = v_get_f32(c, 0u); // s9

        v_set_f32_zero_hi(c, 0u, rz);
        t26_call(c, 0x0320e590ull, 0x01071608ull); // cosf(rz)
        cz = v_get_f32(c, 0u); // s0

        c->sp = saved_sp;
#else
        t26_fast_sincosf(rx, &sx, &cx);
        t26_fast_sincosf(ry, &sy, &cy);
        t26_fast_sincosf(rz, &sz, &cz);
#endif

        // Exact ARM64 operation order from 0x01071608..0x01071670 (FP_CONTRACT OFF!)
        float s2 = sx * sy;
        float s5 = sz * cy;
        float s4 = cy * cz;
        float s1 = cx * cz;
        float s3 = sz * cx;
        m_stf32(m, x19 + 0x288u, s5);
        float s5_b = s2 * sz;
        m_stf32(m, x19 + 0x278u, s4);
        m_stf32(m, x19 + 0x298u, -sy);
        float s4_b = s2 * cz;
        float s0_b = sx * cz;
        float s2_b = s5_b + s1;
        float s1_b = sy * s1;
        float s4_c = s4_b - s3;
        m_stf32(m, x19 + 0x28cu, s2_b);
        m_stf32(m, x19 + 0x27cu, s4_c);
        m_stf32(m, x19 + 0x29cu, sx * cy);
        m_stf32(m, x19 + 0x280u, (sx * sz) + s1_b);
        m_stf32(m, x19 + 0x290u, (sy * s3) - s0_b);
        m_stf32(m, x19 + 0x2a0u, cx * cy);

        m_st32(m, x19 + 0x284u, m_ld32(m, x20 + 0x278u));
        m_st32(m, x19 + 0x294u, m_ld32(m, x20 + 0x27cu));
        m_st32(m, x19 + 0x2a4u, m_ld32(m, x20 + 0x280u));
    }

    uint32_t vt = m_ldp32(m, x19);
    uint64_t tail_fn = m_ld64(m, vt + 0x120u);
    c->x[0] = (uint64_t)x19;
    t26_tailcall(c, tail_fn);
}

// 15. 0x01c8e460 (112 insns, 0.44% self):
//     Npc::checkLookTarget: Wave K direct-calls hle_game_0103fef0 + hle_game_017d6d40 +
//     hle_game_01c8e620, skips 1-insn `ret` no-op 0x01040040, hoists RTTI guard check,
//     uses 32-bit guest VA walk + lock-free 64-entry vtbl RTTI cache (0 rt_dispatch hot path!).
ACNH_HOT void hle_game_01c8e460(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x20_self = (uint32_t)c->x[0];
    uint64_t x1_arg   = c->x[1];
    uint64_t x19_arg2 = c->x[2];

    uint32_t p8 = m_ldp32(m, x20_self + 8u);
    uint32_t p48 = m_ldp32(m, p8 + 0x48u);
    if (__builtin_expect(p48 == 0u, 0)) {
        c->x[0] = 0ull;
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x80ull);
    c->sp = (uint64_t)sp;

    m_st32(m, sp, m_ld32(m, p48 + 0x230u));
    c->x[0] = (uint64_t)(sp + 0x10u);
    c->x[1] = x1_arg;
    c->x[2] = (uint64_t)sp;
    c->x[3] = 0ull;
    t26_call_0103fef0(c, 0x01c8e4acull);

    uint32_t w19_res = 0u;
    uint32_t actor;
    uint32_t x24_body;
    if (m_ld8(m, sp + 0x1au) != 0u &&
        (actor = m_ldp32(m, sp + 0x10u)) != 0u &&
        (x24_body = m_ldp32(m, actor + 0x68u)) != 0u) {

        uint32_t list_head  = actor + 0xa8u;
        uint32_t first_node = m_ldp32(m, actor + 0xb0u);
        uint32_t found_comp = 0u;

        if (__builtin_expect(first_node != list_head, 1)) {
            uint32_t guard_va   = m_ldp32(m, 0x042d26d8u);
            uint32_t rtti_va    = m_ldp32(m, 0x042d26e0u);
            uint32_t node_off   = m_ld32(m, actor + 0xbcu);
            uint32_t sentinel   = list_head - node_off;
            uint32_t cur        = first_node - node_off;
            uint32_t guard_init = m_ld8(m, guard_va) & 1u;

            do {
                if (__builtin_expect(!guard_init, 0)) {
                    if ((m_ld8(m, guard_va) & 1u) == 0u) {
                        c->x[0] = (uint64_t)guard_va;
                        t26_call(c, 0x0320e3e0ull, 0x01c8e544ull);
                        if ((uint32_t)c->x[0] != 0u) {
                            uint64_t rtti_vt = m_ld64(m, 0x042d1908u) + 0x10ull;
                            m_st64(m, rtti_va, rtti_vt);
                            c->x[0] = (uint64_t)guard_va;
                            t26_call(c, 0x0320e3f0ull, 0x01c8e554ull);
                            guard_init = 1u;
                        }
                    } else {
                        guard_init = 1u;
                    }
                }
                uint32_t vt = m_ldp32(m, cur);
                uint32_t match;
#ifndef GAME_HOT_HLE_STANDALONE
                uint32_t slot = (vt >> 4) & 63u;
                uint32_t cached = s_c8e460_rtti_cache[slot];
                if (__builtin_expect(guard_init && vt != 0u && (vt & 7u) == 0u &&
                                     (cached & ~1u) == vt, 1)) {
                    match = cached & 1u;
                } else {
                    uint64_t fn = m_ld64(m, vt + 0x10u);
                    c->x[0] = (uint64_t)cur;
                    c->x[1] = (uint64_t)rtti_va;
                    t26_call(c, fn, 0x01c8e51cull);
                    match = (uint32_t)(c->x[0] & 1ull);
                    if (guard_init && vt != 0u && (vt & 7u) == 0u) {
                        s_c8e460_rtti_cache[slot] = vt | match;
                    }
                }
#else
                uint64_t fn = m_ld64(m, vt + 0x10u);
                c->x[0] = (uint64_t)cur;
                c->x[1] = (uint64_t)rtti_va;
                t26_call(c, fn, 0x01c8e51cull);
                match = (uint32_t)(c->x[0] & 1ull);
#endif
                if (cur != 0u && match != 0u) {
                    found_comp = cur;
                    break;
                }
                uint32_t nxt = m_ldp32(m, cur + node_off + 8u);
                cur = nxt - node_off;
            } while (cur != sentinel);
        }

        float vx, vy, vz;
        if (found_comp != 0u) {
            c->x[0] = (uint64_t)found_comp;
            c->x[1] = 0xaull;
            c->x[2] = 1ull;
            t26_call_017d6d40(c, 0x01c8e5b4ull);
            vx = v_get_f32(c, 0u);
            vy = v_get_f32(c, 1u);
            vz = v_get_f32(c, 2u);
        } else {
            uint32_t zero_vec = m_ldp32(m, 0x042d06b0u);
            vx = m_ldf32(m, zero_vec);
            vy = m_ldf32(m, zero_vec + 4u);
            vz = m_ldf32(m, zero_vec + 8u);
        }

        m_stf32(m, sp,      vx + m_ldf32(m, x24_body + 0x278u));
        m_stf32(m, sp + 4u, vy + m_ldf32(m, x24_body + 0x27cu));
        m_stf32(m, sp + 8u, vz + m_ldf32(m, x24_body + 0x280u));

        c->x[0] = (uint64_t)x20_self;
        c->x[1] = (uint64_t)sp;
        c->x[2] = x19_arg2;
        t26_call_01c8e620(c, 0x01c8e5f0ull);
        w19_res = (uint32_t)c->x[0];
    }

#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = (uint64_t)(sp + 0x10u);
    t26_call(c, 0x01040040ull, 0x01c8e5fcull);
#endif

    c->x[0] = (uint64_t)(w19_res & 1u);
    c->sp = saved_sp;
}

// ============================================================================
// Cluster C — Heavy Island Terrain / FieldCol / gsys Render & Skeletal Workhorses
// ============================================================================

// 16. 0x02b001d0 (162 insns, 0.37% self):
//     gsys::ModelScene::setupViewUniforms (called directly by t23_gsys.c)
ACNH_HOT void hle_game_02b001d0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint64_t x21 = c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];
    uint64_t x22 = c->x[3];

    // Fast-path early out before stack frame
    uint32_t view_mgr = m_ldp32(m, x20 + 0x248u);
    uint32_t vidx = (uint32_t)m_ld8(m, x19 + 8u);
    uint32_t vcnt = m_ld32(m, view_mgr + 8u);
    uint32_t varr = m_ldp32(m, view_mgr + 0x10u);
    uint32_t vslot = (vcnt > vidx) ? (varr + vidx * 0x2558u) : varr;
    if ((m_ld8(m, vslot) & 0x10u) != 0u) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x70ull);
    c->sp = (uint64_t)sp;

    uint32_t ctx = m_ldp32(m, x19 + 0x3d0u);
    uint32_t w23 = (uint32_t)(m_ld8(m, ctx + 0x93u) & 3u);
    uint32_t w9_has_col = 0u;

    if (x22 != 0ull) {
        c->x[0] = x22;
        t26_call(c, 0x02b0a630ull, 0x02b0023cull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = x22;
            t26_call(c, 0x02b0a610ull, 0x02b00248ull);
            uint32_t col_va = (uint32_t)c->x[0];
            float inv255_div = 255.0f; // 0x039d6060 = 0x437f0000
            float c3 = (float)(uint32_t)m_ld8(m, col_va + 3u) / inv255_div;
            float c2 = (float)(uint32_t)m_ld8(m, col_va + 2u) / inv255_div;
            float c1 = (float)(uint32_t)m_ld8(m, col_va + 1u) / inv255_div;
            float c0 = (float)(uint32_t)m_ld8(m, col_va)      / inv255_div;
            m_stf32(m, sp + 0x10u, c3);
            m_stf32(m, sp + 0x14u, c2);
            m_stf32(m, sp + 0x18u, c1);
            m_stf32(m, sp + 0x1cu, c0);
            w9_has_col = 1u;
            ctx = m_ldp32(m, x19 + 0x3d0u);
        } else {
            ctx = m_ldp32(m, x19 + 0x3d0u);
        }
    }

    if (w9_has_col == 0u) {
        m_st64(m, sp + 0x10u, m_ld64(m, ctx + 0x9cu));
        m_st64(m, sp + 0x18u, m_ld64(m, ctx + 0xa4u));
    }

    uint64_t x10_ptr = m_ld64(m, x19 + 0x318u);
    uint32_t flags16 = (uint32_t)m_ld16(m, ctx + 0xaa4u);
    uint32_t w11 = ((w23 != 0u) ? 1u : 0u) | w9_has_col;
    uint32_t w10 = (x10_ptr != 0ull) ? 1u : 0u;
    uint32_t w8_cond = w9_has_col | (((flags16 & 2u) == 0u) ? 1u : 0u);
    uint32_t w8_val = (w8_cond != 0u) ? w10 : (w10 | 2u);
    uint32_t w3_mode = (w11 != 0u) ? (w8_val | 4u) : w8_val;

    uint32_t p18 = m_ldp32(m, x19 + 0x18u);
    c->x[0] = m_ld64(m, x20 + 0x248u);
    c->x[1] = x21;
    c->x[2] = (uint64_t)m_ld8(m, x19 + 8u);
    c->x[3] = (uint64_t)w3_mode;
    c->x[4] = (uint64_t)(sp + 0x10u);
    c->x[5] = (uint64_t)(p18 + 0x60u);
    t26_call(c, 0x02b45880ull, 0x02b00308ull);

    // Re-read view slot after 0x02b45880
    vidx = (uint32_t)m_ld8(m, x19 + 8u);
    uint32_t stride_off = vidx * 0x2558u;

    view_mgr = m_ldp32(m, x20 + 0x248u);
    vcnt = m_ld32(m, view_mgr + 8u);
    varr = m_ldp32(m, view_mgr + 0x10u);
    vslot = (vcnt > vidx) ? (varr + stride_off) : varr;
    m_st64(m, x19 + 0xa8u, (uint64_t)(vslot + 0x780u));

    view_mgr = m_ldp32(m, x20 + 0x248u);
    vcnt = m_ld32(m, view_mgr + 8u);
    varr = m_ldp32(m, view_mgr + 0x10u);
    vslot = (vcnt > vidx) ? (varr + stride_off) : varr;
    m_st64(m, x19 + 0xb0u, (uint64_t)(vslot + 0x860u));

    view_mgr = m_ldp32(m, x20 + 0x248u);
    vcnt = m_ld32(m, view_mgr + 8u);
    varr = m_ldp32(m, view_mgr + 0x10u);
    vslot = (vcnt > vidx) ? (varr + stride_off) : varr;

    // 0x02b00378: bl 0x029a9be0(vslot + 0xb18, sp + 0x38, vslot + 0x320)
    // Note: x29 = sp + 0x60 => x29 - 0x28 = sp + 0x38
    c->x[0] = (uint64_t)(vslot + 0xb18u);
    c->x[1] = (uint64_t)(sp + 0x38u);
    c->x[2] = (uint64_t)(vslot + 0x320u);
    t26_call(c, 0x029a9be0ull, 0x02b0037cull);

    float w_diff = m_ldf32(m, vslot + 0xb28u) - m_ldf32(m, vslot + 0xb20u);
    float h_diff = m_ldf32(m, vslot + 0xb2cu) - m_ldf32(m, vslot + 0xb24u);
    m_stf32(m, sp + 8u, w_diff);
    m_stf32(m, sp + 0xcu, h_diff);

    for (uint32_t i = 0u; i < 0x1cu; i++) {
        uint32_t arg2_va;
        if (i == 1u) {
            float sx = m_ldf32(m, sp + 0x38u) * 0.5f;
            float sy = m_ldf32(m, sp + 0x3cu) * 0.5f;
            m_stf32(m, sp, sx);
            m_stf32(m, sp + 4u, sy);
            arg2_va = sp;
        } else if (i == 2u) {
            float sx = m_ldf32(m, sp + 0x38u) * 0.25f;
            float sy = m_ldf32(m, sp + 0x3cu) * 0.25f;
            m_stf32(m, sp, sx);
            m_stf32(m, sp + 4u, sy);
            arg2_va = sp;
        } else {
            arg2_va = sp + 0x38u;
        }
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)i;
        c->x[2] = (uint64_t)arg2_va;
        c->x[3] = (uint64_t)(sp + 8u);
        t26_call_02ae0880(c,
                 (i == 1u) ? 0x02b003d8ull :
                 (i == 2u) ? 0x02b0040cull : 0x02b00430ull);
    }

    c->sp = saved_sp;
}

// 17. 0x01176b10 (182 insns, 0.40-0.50% self):
//     FieldCol::queryQuadTwoTris: tests 2 triangles of a field collision quad,
//     direct-calls hle_game_0152b260 & intra-TU hle_game_0101adc0, skips no-op 0x0152b3e0.
ACNH_HOT void hle_game_01176b10(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x23 = (uint32_t)c->x[1];
    uint32_t x24 = (uint32_t)c->x[2];
    uint32_t x28 = (uint32_t)c->x[3];
    uint32_t x27 = (uint32_t)c->x[4];
    uint32_t w21 = (uint32_t)c->x[5];
    uint32_t w26 = (uint32_t)c->x[6];
    uint64_t x25 = c->x[7];

    uint64_t saved_sp = c->sp;
    // Stack args at entry: [saved_sp + 0x00] (x29+0x10), [saved_sp + 0x08] (x29+0x18)
    uint32_t arg8_flag = (uint32_t)(m_ld8(m, (uint32_t)saved_sp) & 1u);
    uint8_t  arg9_byte = m_ld8(m, (uint32_t)saved_sp + 8u);

    uint32_t sp = (uint32_t)(saved_sp - 0x120ull);
    c->sp = (uint64_t)sp;

    m_st32(m, sp + 4u, arg8_flag);

    uint64_t vt = m_ld64(m, 0x042d6de0u) + 0x10ull;
    uint32_t x19_shape = sp + 0x30u;
    uint32_t x22_fpos  = sp + 0x98u;
    m_st64(m, sp + 0x28u, vt);

    c->x[0] = (uint64_t)x19_shape;
    t26_call(c, 0x0101ace0ull, 0x01176b7cull);

    uint32_t zvec = m_ldp32(m, 0x042d06b0u);
    m_st64(m, sp + 0x78u, 7ull);
    m_st32(m, sp + 0x80u, 0u);
    m_st8(m,  sp + 0x90u, 0u);
    m_st32(m, sp + 0x8cu, m_ld32(m, zvec + 8u));
    m_st64(m, sp + 0x84u, m_ld64(m, zvec));

    c->x[0] = (uint64_t)x22_fpos;
    t26_call_0152b260(c, 0x01176bb0ull);

    m_st32(m, sp + 0xa8u, 0u);
    m_st32(m, sp + 0x80u, w26);
    m_st64(m, sp + 0xb0u, x25);

    m_st64(m, sp + 0x18u, m_ld64(m, x28));
    m_st32(m, sp + 0x20u, m_ld32(m, x28 + 8u));
    m_st64(m, sp + 8u,    m_ld64(m, x27));
    m_st32(m, sp + 0x10u, m_ld32(m, x27 + 8u));

    if ((w21 & 4u) != 0u) {
        uint8_t flg = m_ld8(m, x20 + 0x4cc2u);
        float s0_c = m_ldf32(m, x20 + 0xcu);
        float s1_38 = m_ldf32(m, x20 + 0x38u);
        float s2_eps = u32_to_f32(0x3c23d70au); // 0.01f (0x039d62f0)
        // fcsel s2, s0, s2, eq; fcsel s0, s1, s0, eq; fadd s1, s0, s2
        float lhs = (flg == 0u) ? (s1_38 + s0_c) : (s0_c + s2_eps);
        float y1 = m_ldf32(m, x23 + 4u) + 20.0f;
        int do_check = 0;
        if (lhs < y1) {
            do_check = 1;
        } else {
            float y2 = m_ldf32(m, x24 + 4u) + 20.0f;
            if (lhs < y2) {
                do_check = 1;
            }
        }
        if (do_check) {
            if (m_ld8(m, x20 + 0x4c98u) != 0u || (arg9_byte & 1u) != 0u) {
                m_stf32(m, sp + 0x1cu, m_ldf32(m, sp + 0x1cu) + 20.0f);
                m_stf32(m, sp + 0xcu,  m_ldf32(m, sp + 0xcu)  + 20.0f);
            }
        }
    } else if ((w21 & 8u) != 0u) {
        m_stf32(m, sp + 0x1cu, m_ldf32(m, sp + 0x1cu) + 20.0f);
        m_stf32(m, sp + 0xcu,  m_ldf32(m, sp + 0xcu)  + 20.0f);
    } else if ((w21 & 0x410u) != 0u) {
        float off50 = 50.0f; // 0x039d62ac = 0x42480000
        m_stf32(m, sp + 0x1cu, m_ldf32(m, sp + 0x1cu) + off50);
        m_stf32(m, sp + 0xcu,  m_ldf32(m, sp + 0xcu)  + off50);
    }

    // Triangle 1: (x23, x24, sp+0x18)
    uint32_t hit = 0u;
    c->x[0] = (uint64_t)x20;
    c->x[1] = (uint64_t)x23;
    c->x[2] = (uint64_t)x24;
    c->x[3] = (uint64_t)(sp + 0x18u);
    t26_call(c, 0x01176df0ull, 0x01176ca8ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)x19_shape;
        c->x[1] = (uint64_t)x23;
        c->x[2] = (uint64_t)x24;
        c->x[3] = (uint64_t)(sp + 0x18u);
        t26_call(c, 0x0101aee0ull, 0x01176cc0ull);

        float p0 = m_ldf32(m, sp + 0x68u);
        float p1 = m_ldf32(m, sp + 0x6cu);
        float p2 = m_ldf32(m, sp + 0x70u);
        float p3 = m_ldf32(m, sp + 0x74u);
        float a0 = m_ldf32(m, x20 + 8u);
        float a1 = m_ldf32(m, x20 + 0xcu);
        float a2 = m_ldf32(m, x20 + 0x10u);
        float dot = (((p0 * a0) + (p1 * a1)) + (p2 * a2));
        float signed_d = p3 + dot;
        if (signed_d > -2.5f) {
            m_st8(m, sp + 0x90u, (uint8_t)m_ld32(m, sp + 4u));
            m_st32(m, sp + 0x7cu, m_ld32(m, sp + 0x7cu) | w21);
            c->x[0] = (uint64_t)x20;
            c->x[1] = (uint64_t)(sp + 0x28u);
            t26_call(c, 0x01159c50ull, 0x01176d14ull);
            hit = (uint32_t)c->x[0];
        }
    }

    // Triangle 2: (x23, sp+0x18, sp+8)
    c->x[0] = (uint64_t)x20;
    c->x[1] = (uint64_t)x23;
    c->x[2] = (uint64_t)(sp + 0x18u);
    c->x[3] = (uint64_t)(sp + 8u);
    t26_call(c, 0x01176df0ull, 0x01176d34ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)x19_shape;
        c->x[1] = (uint64_t)x23;
        c->x[2] = (uint64_t)(sp + 0x18u);
        c->x[3] = (uint64_t)(sp + 8u);
        t26_call(c, 0x0101aee0ull, 0x01176d4cull);

        float p0 = m_ldf32(m, sp + 0x68u);
        float p1 = m_ldf32(m, sp + 0x6cu);
        float p2 = m_ldf32(m, sp + 0x70u);
        float p3 = m_ldf32(m, sp + 0x74u);
        float a0 = m_ldf32(m, x20 + 8u);
        float a1 = m_ldf32(m, x20 + 0xcu);
        float a2 = m_ldf32(m, x20 + 0x10u);
        float dot = (((p0 * a0) + (p1 * a1)) + (p2 * a2));
        float signed_d = p3 + dot;
        if (signed_d > -2.5f) {
            m_st8(m, sp + 0x90u, (uint8_t)m_ld32(m, sp + 4u));
            m_st32(m, sp + 0x7cu, m_ld32(m, sp + 0x7cu) | w21);
            c->x[0] = (uint64_t)x20;
            c->x[1] = (uint64_t)(sp + 0x28u);
            t26_call(c, 0x01159c50ull, 0x01176da0ull);
            hit |= (uint32_t)c->x[0];
        }
    }

    // Epilogue cleanup: reset vtable, skip no-op 0x0152b3e0, call intra-TU hle_game_0101adc0
    uint64_t vt2 = m_ld64(m, 0x042d6de0u) + 0x10ull;
    m_st64(m, sp + 0x28u, vt2);
    c->x[0] = (uint64_t)x19_shape;
    hle_game_0101adc0(c);

    c->x[0] = (uint64_t)(hit & 1u);
    c->sp = saved_sp;
}

// 18. 0x02b50b30 (198 insns, 0.50% self):
//     gsys::ShadowMap::buildViewUBO: intra-TU calls hle_game_02b25fb0, inlines 7i leaf 0x029d7880.
ACNH_HOT void hle_game_02b50b30(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x0_in = (uint32_t)c->x[0];
    uint32_t x20   = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x70ull);
    c->sp = (uint64_t)sp;

    m_st64(m, sp + 0x10u, 0ull);
    m_st64(m, sp + 0x18u, 0ull);

    c->x[0] = m_ld64(m, x0_in + 0x18u);
    c->x[1] = (uint64_t)(sp + 8u);
    c->x[2] = 0x1b0ull;
    t26_call(c, 0x02b41670ull, 0x02b50b64ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }

    uint64_t x19_64 = m_ld64(m, sp + 8u);
    uint32_t x19 = (uint32_t)x19_64;
    uint32_t p_c8 = m_ldp32(m, x20 + 0xc8u);
    uint32_t x22 = m_ldp32(m, p_c8 + 0x10u);

    if (x22 != 0u) {
        // Copy 64B (4x q) from x22+0x2658 -> x19+0xd0
        memcpy(m + x19 + 0xd0u, m + x22 + 0x2658u, 64u);

        float fade;
        if (m_ld32(m, x22 + 0x2c10u) != 0u) {
            uint32_t light = m_ldp32(m, x22 + 0x2c18u);
            memcpy(m + x19 + 0x110u, m + light + 0x520u, 48u);
            c->x[0] = (uint64_t)light;
            c->x[1] = 0ull;
            hle_game_02b25fb0(c);
            fade = v_get_f32(c, 0u);
        } else {
            uint32_t def_blk = m_ldp32(m, 0x042d17b0u);
            memcpy(m + x19 + 0x110u, m + def_blk, 48u);
            fade = 0.0f;
        }
        m_stf32(m, x19 + 0x1a0u, fade);

        uint32_t w23 = m_ld32(m, x20 + 0xb0u);
        c->x[0] = (uint64_t)(x22 + 0x15f8u);
        t26_call(c, 0x02b26e90ull, 0x02b50c1cull);

        if ((c->x[0] & 1ull) != 0ull) {
            uint32_t mask = m_ld32(m, x22 + 0x1b48u);
            if ((mask & (1u << (w23 & 31u))) != 0u) {
                int32_t idx_s = (int32_t)m_ld32(m, x20 + 0xb0u);
                uint32_t cnt  = m_ld32(m, x22 + 0x1a70u);
                uint32_t arr  = m_ldp32(m, x22 + 0x1a78u);
                uint32_t x9   = (cnt > (uint32_t)idx_s)
                    ? (uint32_t)((int64_t)arr + (int64_t)idx_s * 0x1010ll)
                    : arr;
                if (x9 != 0u) {
                    m_st32(m, x19,      0x7f7fffffu);
                    m_st32(m, x19 + 4u, 0x7f7fffffu);
                    m_st32(m, x19 + 8u, 0x7f7fffffu);

                    int32_t cascades = (int32_t)m_ld32(m, x9 + 0x238u);
                    if (cascades >= 1) {
                        uint32_t c0 = m_ldp32(m, x9 + 0x378u);
                        memcpy(m + x19 + 0x10u, m + c0 + 0x2e0u, 64u);
                        uint32_t splits = m_ldp32(m, x9 + 0x318u);
                        m_st32(m, x19, m_ld32(m, splits + 4u));
                        if (cascades != 1) {
                            uint32_t c_cnt = m_ld32(m, x9 + 0x370u);
                            uint32_t c_arr = m_ldp32(m, x9 + 0x378u);
                            uint32_t c1 = (c_cnt > 1u) ? (c_arr + 0x5d0u) : c_arr;
                            memcpy(m + x19 + 0x50u, m + c1 + 0x2e0u, 64u);
                            splits = m_ldp32(m, x9 + 0x318u);
                            m_st32(m, x19 + 4u, m_ld32(m, splits + 8u));
                            if (cascades >= 3) {
                                c_cnt = m_ld32(m, x9 + 0x370u);
                                c_arr = m_ldp32(m, x9 + 0x378u);
                                uint32_t c2 = (c_cnt > 2u) ? (c_arr + 0xba0u) : c_arr;
                                memcpy(m + x19 + 0x90u, m + c2 + 0x2e0u, 64u);
                                splits = m_ldp32(m, x9 + 0x318u);
                                m_st32(m, x19 + 8u, m_ld32(m, splits + 0xcu));
                            }
                        }
                    }

                    // Fill remaining cascades [cascades .. 2] with {0,0,0,0}x3 + {0,0,0,1.0f}
                    if (cascades < 3) {
                        static const uint8_t k_zero_row[48] = {0};
                        int64_t rem = 3ll - (int64_t)cascades;
                        uint32_t w8 = (uint32_t)cascades;
                        uint32_t cur_va = (uint32_t)((int64_t)x19 + 0x10ll + ((int64_t)cascades << 6));
                        uint32_t base_va = x19 + 0x10u;
                        do {
                            uint32_t dst = (w8 < 3u) ? cur_va : base_va;
                            w8++;
                            cur_va += 0x40u;
                            memcpy(m + dst, k_zero_row, 48u);
                            m_st32(m, dst + 0x30u, 0u);
                            m_st32(m, dst + 0x34u, 0u);
                            m_st32(m, dst + 0x38u, 0u);
                            m_st32(m, dst + 0x3cu, 0x3f800000u); // 1.0f
                            rem--;
                        } while (rem != 0ll);
                    }
                    m_st32(m, x19 + 0xcu, 0u);
                }
            }
        }
    }

    uint32_t p_c8_2 = m_ldp32(m, x20 + 0xc8u);
    uint32_t x21 = m_ldp32(m, p_c8_2 + 8u);
    if (x21 != 0u) {
        uint32_t w = (uint32_t)m_ld16(m, x21 + 0x30u);
        if (w <= 1u) w = 1u;
        float inv_w = 1.0f / (float)w;

        // Inlined 0x029d7880 (7-insn pure leaf): (*(u16*)(x21+0x3a) == 3) ? *(u16*)(x21+0x32) : 1
        int32_t h0 = (m_ld16(m, x21 + 0x3au) == 3u) ? (int32_t)m_ld16(m, x21 + 0x32u) : 1;
        int32_t h1 = (int32_t)m_ld16(m, x21 + 0x32u);
        uint32_t h = (uint32_t)((h0 > h1) ? h0 : h1);
        float inv_h = 1.0f / (float)h;

        float f8c = m_ldf32(m, x20 + 0x8cu);
        float f84 = m_ldf32(m, x20 + 0x84u);
        float prod = f8c * f84;
        m_stf32(m, x19 + 0x140u, prod);
        m_stf32(m, x19 + 0x144u, prod);
        m_stf32(m, x19 + 0x148u, inv_w);
        m_stf32(m, x19 + 0x14cu, inv_h);

        float f90 = m_ldf32(m, x20 + 0x90u);
        float f94 = m_ldf32(m, x20 + 0x94u);
        m_stf32(m, x19 + 0x150u, ((f90 + f90) * f8c) * f84);
        m_stf32(m, x19 + 0x154u, (f94 + f94) * f8c);
        m_st64(m,  x19 + 0x158u, 0ull);
    }

    memset(m + x19 + 0x160u, 0, 64u);
    c->x[0] = x19_64;
    c->sp = saved_sp;
}

// 19. 0x02abd170 (292 insns, 0.30-0.60% self):
//     gsys::ModelAnimation::calcSkeletalBlend (called by t3.c, direct-calls hle_game_0295d330)
ACNH_HOT void hle_game_02abd170(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t w23 = (uint32_t)c->x[1];
    uint64_t x24_64 = c->x[2];
    uint32_t x24 = (uint32_t)x24_64;

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x1a80ull);
    c->sp = (uint64_t)sp;

    uint32_t grp_arr = m_ldp32(m, x20 + 0x10u);
    uint32_t grp_cnt = m_ld32(m, x20 + 8u);
    uint32_t x19 = (grp_cnt > w23)
        ? (uint32_t)((int64_t)grp_arr + (int64_t)(int32_t)w23 * 0x18ll)
        : grp_arr;

    uint64_t x21_skel = m_ld64(m, x24 + 0x110u);
    m_st64(m, x20 + 0xd8u, x24_64);

    uint32_t anim_cnt = (uint32_t)m_ld16(m, x19 + 0x10u);
    if (anim_cnt == 1u) {
        uint32_t idx_ptr = m_ldp32(m, x19 + 8u);
        uint32_t idx0 = (uint32_t)m_ld16(m, idx_ptr);
        c->x[0] = (uint64_t)x20;
        c->x[1] = (uint64_t)w23;
        c->x[2] = (uint64_t)idx0;
        c->x[3] = x24_64;
        t26_call(c, 0x02abd600ull, 0x02abd1e4ull);

        idx_ptr = m_ldp32(m, x19 + 8u);
        idx0 = (uint32_t)m_ld16(m, idx_ptr);
        uint32_t slot_arr = m_ldp32(m, x20 + 0x40u);
        uint32_t slot_cnt = m_ld32(m, x20 + 0x38u);
        uint32_t x22 = (slot_cnt > idx0) ? (slot_arr + idx0 * 0xb8u) : slot_arr;

        int32_t sub_idx = (int32_t)(int16_t)m_ld16(m, x22 + 2u);
        uint32_t sub_cnt = m_ld32(m, x20 + 0x80u);
        uint32_t sub_arr = m_ldp32(m, x20 + 0x88u);
        uint32_t sub = (sub_cnt > (uint32_t)sub_idx)
            ? (uint32_t)((int64_t)sub_arr + (int64_t)sub_idx * 0x28ll)
            : sub_arr;

        if ((m_ld8(m, sub + 0x20u) & 4u) == 0u) {
            c->sp = saved_sp;
            return;
        }

        uint32_t w23_id = m_ld32(m, x22);
        uint32_t anim_obj = x22 + 0x18u;
        c->x[0] = (uint64_t)anim_obj;
        t26_call_0295a070(c, 0x02abd234ull);

        uint64_t cb_obj = m_ld64(m, x20 + 0xc0u);
        if (cb_obj != 0ull) {
            uint32_t vt = m_ldp32(m, (uint32_t)cb_obj);
            uint64_t fn = m_ld64(m, vt);
            c->x[0] = cb_obj;
            c->x[1] = (uint64_t)x20;
            c->x[2] = x24_64;
            c->x[3] = (uint64_t)w23_id;
            c->x[4] = (uint64_t)anim_obj;
            t26_call(c, fn, 0x02abd258ull);
        }

        c->x[0] = (uint64_t)anim_obj;
        c->x[1] = x21_skel;
        c->sp = saved_sp;
        t26_tailcall_0295a100(c);
        return;
    }

    // Multi-animation blend path
    uint16_t bone_cnt = m_ld16(m, (uint32_t)x21_skel + 0x50u);
    uint32_t x22_blender = x20 + 0x18u;
    m_st16(m, x20 + 0x22u, bone_cnt);
    c->x[0] = (uint64_t)x22_blender;
    t26_call_0295cd80(c, 0x02abd298ull);

    uint32_t cnt_a = (uint32_t)m_ld16(m, x19 + 0x10u);
    uint32_t cnt_b = m_ld32(m, x19);
    uint32_t count = (cnt_b < cnt_a) ? cnt_b : cnt_a;
    m_st64(m, sp + 8u, x21_skel);

    uint32_t flag_base  = sp + 0x18u;
    uint32_t list2_base = sp + 0x218u;
    uint32_t list1_base = sp + 0xa18u;
    uint32_t list3_base = sp + 0x1218u;

    uint32_t n_list1 = 0u;
    uint32_t n_list2 = 0u;
    uint32_t n_list3 = 0u;
    m_st32(m, sp + 0x14u, 0u);

    if (count != 0u) {
        uint32_t idx_arr = m_ldp32(m, x19 + 8u);
        for (uint32_t i = 0u; i < count; i++) {
            uint32_t k = (uint32_t)m_ld16(m, idx_arr + (i << 1));
            m_st8(m, flag_base + k, 1u);
        }

        for (uint32_t i = 0u; i < count; i++) {
            uint32_t idx = (uint32_t)m_ld16(m, idx_arr + (i << 1));
            m_st16(m, x20 + 0xeau, (uint16_t)idx);
            c->x[0] = (uint64_t)x20;
            c->x[1] = (uint64_t)w23;
            c->x[2] = (uint64_t)idx;
            c->x[3] = x24_64;
            t26_call(c, 0x02abd600ull, 0x02abd374ull);

            uint32_t cur_idx = (uint32_t)m_ld16(m, x20 + 0xeau);
            uint32_t slot_arr = m_ldp32(m, x20 + 0x40u);
            uint32_t slot_cnt = m_ld32(m, x20 + 0x38u);
            uint32_t slot = (slot_cnt > cur_idx) ? (slot_arr + cur_idx * 0xb8u) : slot_arr;

            int32_t sub_idx = (int32_t)(int16_t)m_ld16(m, slot + 2u);
            uint32_t sub_cnt = m_ld32(m, x20 + 0x80u);
            uint32_t sub_arr = m_ldp32(m, x20 + 0x88u);
            uint32_t sub = (sub_cnt > (uint32_t)sub_idx)
                ? (uint32_t)((int64_t)sub_arr + (int64_t)sub_idx * 0x28ll)
                : sub_arr;

            if ((m_ld8(m, sub + 0x20u) & 4u) == 0u) {
                continue;
            }

            uint32_t sflags = m_ld32(m, slot + 0xa8u);
            if ((sflags & 8u) == 0u) {
                m_st32(m, list1_base + (n_list1 << 2), cur_idx);
                n_list1++;
            } else {
                m_st32(m, list2_base + (n_list2 << 2), cur_idx);
                n_list2++;
                uint32_t base_idx = (uint32_t)m_ld16(m, slot + 0xb0u);
                if ((int32_t)slot_cnt > (int32_t)base_idx) {
                    m_st8(m, flag_base + base_idx, 0u);
                }
            }

            if ((sflags & 1u) != 0u) {
                m_st32(m, list3_base + (n_list3 << 2), i);
                n_list3++;
                m_st32(m, sp + 0x14u, n_list3);
            }
        }
    }

    uint32_t blend_mode;
    if ((m_ld8(m, x20 + 0x24u) & 2u) != 0u) {
        blend_mode = 2u;
    } else {
        blend_mode = ((uint32_t)(m_ld8(m, x20 + 0xecu) & 1u)) << 1;
    }

    if ((int32_t)n_list1 >= 1) {
        c->x[0] = (uint64_t)x22_blender;
        c->x[1] = (uint64_t)blend_mode;
        t26_call_0295d380(c, 0x02abd478ull);

        for (uint32_t i = 0u; i < n_list1; i++) {
            uint32_t val = m_ld32(m, list1_base + (i << 2));
            uint32_t idx = val & 0xffffu;
            m_st16(m, x20 + 0xeau, (uint16_t)val);
            if (m_ld8(m, flag_base + idx) != 0u) {
                uint32_t slot_arr = m_ldp32(m, x20 + 0x40u);
                uint32_t slot_cnt = m_ld32(m, x20 + 0x38u);
                uint32_t slot = (slot_cnt > idx) ? (slot_arr + idx * 0xb8u) : slot_arr;
                v_set_f32_zero_hi(c, 0u, m_ldf32(m, slot + 0x10u));
                c->x[0] = (uint64_t)x22_blender;
                c->x[1] = (uint64_t)(slot + 0x18u);
                t26_call(c, 0x0295cdb0ull, 0x02abd4c0ull);
            }
        }
        c->x[0] = (uint64_t)x22_blender;
        t26_call_0295d3e0(c, 0x02abd4d4ull);
    }

    if ((int32_t)n_list2 >= 1) {
        c->x[0] = (uint64_t)x22_blender;
        c->x[1] = (uint64_t)(blend_mode | 1u);
        t26_call_0295d380(c, 0x02abd4e8ull);

        for (uint32_t i = 0u; i < n_list2; i++) {
            uint32_t val = m_ld32(m, list2_base + (i << 2));
            uint32_t idx = val & 0xffffu;
            m_st16(m, x20 + 0xeau, (uint16_t)val);
            if (m_ld8(m, flag_base + idx) != 0u) {
                uint32_t slot_arr = m_ldp32(m, x20 + 0x40u);
                uint32_t slot_cnt = m_ld32(m, x20 + 0x38u);
                uint32_t slot = (slot_cnt > idx) ? (slot_arr + idx * 0xb8u) : slot_arr;
                uint32_t b_idx = (uint32_t)m_ld16(m, slot + 0xb0u);
                uint32_t b_slot = (slot_cnt > b_idx) ? (slot_arr + b_idx * 0xb8u) : slot_arr;
                v_set_f32_zero_hi(c, 0u, m_ldf32(m, slot + 0x10u));
                c->x[0] = (uint64_t)x22_blender;
                c->x[1] = (uint64_t)(slot + 0x18u);
                c->x[2] = (uint64_t)(b_slot + 0x18u);
                t26_call(c, 0x0295ce60ull, 0x02abd544ull);
            }
        }
        c->x[0] = (uint64_t)x22_blender;
        t26_call_0295d3e0(c, 0x02abd558ull);
    }

    uint64_t cb_obj = m_ld64(m, x20 + 0xc0u);
    if (cb_obj != 0ull) {
        uint32_t vt = m_ldp32(m, (uint32_t)cb_obj);
        uint64_t fn = m_ld64(m, vt + 8u);
        c->x[0] = cb_obj;
        c->x[1] = (uint64_t)x20;
        c->x[2] = x24_64;
        c->x[3] = (uint64_t)x22_blender;
        t26_call(c, fn, 0x02abd578ull);
    }

    uint64_t skel64 = m_ld64(m, sp + 8u);
    c->x[0] = (uint64_t)x22_blender;
    c->x[1] = skel64;
    t26_call_0295d330(c, 0x02abd588ull);

    uint32_t post_cnt = m_ld32(m, sp + 0x14u);
    if ((int32_t)post_cnt >= 1) {
        for (uint32_t i = 0u; i < post_cnt; i++) {
            int32_t idx_s = (int32_t)m_ld32(m, list3_base + (i << 2));
            uint32_t slot_arr = m_ldp32(m, x20 + 0x40u);
            uint32_t slot_cnt = m_ld32(m, x20 + 0x38u);
            uint32_t slot = (slot_cnt > (uint32_t)idx_s)
                ? (uint32_t)((int64_t)slot_arr + (int64_t)idx_s * 0xb8ll)
                : slot_arr;
            uint32_t anim_obj = slot + 0x18u;
            c->x[0] = (uint64_t)anim_obj;
            t26_call_0295a070(c, 0x02abd5c8ull);
            c->x[0] = (uint64_t)anim_obj;
            c->x[1] = skel64;
            t26_call_0295a100(c, 0x02abd5d4ull);
        }
    }

    c->sp = saved_sp;
}

// Helper for 0x0115eb20 endpoint quadratic pushout solver (exact ARM64 FP order)
ACNH_ALWAYS_INLINE void t26_solve_wall_endpoint(
    Cpu *c,
    float a, float b, float cc,
    float dir_x, float dir_z,
    float base_x, float base_z,
    float *out_x, float *out_z,
    uint64_t lr_sq1, uint64_t lr_sq2)
{
    const float eps_pos = u32_to_f32(0x34000000u); //  1.1920928955078125e-07f
    const float eps_neg = u32_to_f32(0xb4000000u); // -1.1920928955078125e-07f

    *out_x = base_x;
    *out_z = base_z;
    if (cc >= 0.0f) {
        return;
    }

    float t;
    if (a <= eps_pos && a >= eps_neg) {
        if (b <= eps_pos && b >= eps_neg) {
            t = 0.0f;
            *out_x = base_x + (dir_x * t);
            *out_z = base_z + (dir_z * t);
            return;
        }
        t = cc / (b * -2.0f);
        if (!(t < 0.0f)) {
            *out_x = base_x + (dir_x * t);
            *out_z = base_z + (dir_z * t);
        }
        return;
    }

    float disc = (b * b) - (cc * a);
    if (disc <= eps_pos && disc >= eps_neg) {
        t = b / (a * -2.0f);
        if (!(t < 0.0f)) {
            *out_x = base_x + (dir_x * t);
            *out_z = base_z + (dir_z * t);
        }
        return;
    }

    if (disc < 0.0f) {
        t = 0.0f;
        *out_x = base_x + (dir_x * t);
        *out_z = base_z + (dir_z * t);
        return;
    }

    float sq_raw = t26_fsqrt_f32(disc);
    float inv_a = 1.0f / a;
    float sq1 = sq_raw;
    if (t26_isnan_f32(sq_raw)) {
        v_set_f32_zero_hi(c, 0u, disc);
        t26_call(c, 0x0320e570ull, lr_sq1);
        sq1 = v_get_f32(c, 0u);
    }
    float r1 = inv_a * (sq1 - b);
    float neg_b = -b;
    float sq2 = sq_raw;
    if (t26_isnan_f32(sq_raw)) {
        v_set_f32_zero_hi(c, 0u, disc);
        t26_call(c, 0x0320e570ull, lr_sq2);
        sq2 = v_get_f32(c, 0u);
    }
    float r2 = inv_a * (neg_b - sq2);
    t = (r1 > r2) ? r1 : r2;
    if (!(t < 0.0f)) {
        *out_x = base_x + (dir_x * t);
        *out_z = base_z + (dir_z * t);
    }
}

// 20. 0x0115eb20 (474 insns, 0.30-0.50% self, called 2x by 0x0115f290 in t24_p1_hot.c):
//     FieldCol::solveWallSlide: circle-vs-wall-segment slide & endpoint pushout solver.
//     Direct-calls hle_game_0118b470, skips 1-insn no-op 0x01018f00 (b 0x0101ab10 -> ret).
ACNH_HOT void hle_game_0115eb20(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t w22 = (uint32_t)c->x[2];
    uint32_t w20 = (uint32_t)c->x[3];

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0xd0ull);
    c->sp = (uint64_t)sp;

    const float eps_pos = u32_to_f32(0x34000000u); //  1.1920928955078125e-07f
    const float eps_neg = u32_to_f32(0xb4000000u); // -1.1920928955078125e-07f
    const float k_001   = u32_to_f32(0x3c23d70au); //  0.01f
    const float k_m005  = u32_to_f32(0xbd4ccccdu); // -0.05f

    uint32_t wall_base = x19 + 0xe8u;
    uint32_t x23 = (w20 < 0x40u)
        ? (uint32_t)((int64_t)wall_base + (int64_t)(int32_t)w20 * 0x90ll)
        : wall_base;

    float s0_r = m_ldf32(m, x19 + 0x2cu);
    float s9 = s0_r;
    if ((m_ld8(m, x23 + 0x54u) & 8u) != 0u) {
        s9 = m_ldf32(m, x19 + 0x30u);
    }

    uint32_t x24 = x19 + 0x4cc2u;
    if (m_ld8(m, x24) != 0u) {
        float diff = m_ldf32(m, x19 + 0x4cc4u) - m_ldf32(m, x19 + 0xcu);
        if (diff <= eps_pos && diff >= eps_neg) {
            c->sp = saved_sp;
            return;
        }
        if (diff < 0.0f) {
            s9 = s0_r;
        } else {
            float scaled = s0_r * (diff / m_ldf32(m, x19 + 0x38u));
            // fcmp s1, s0; fcsel s9, s1, s0, le (le = !(s1 > s0), true on NaN!)
            s9 = !(scaled > s0_r) ? scaled : s0_r;
        }
    }

    // 0x0115ebf0: bl 0x01018ea0(sp + 0x38, x19 + 8, s9)
    uint32_t x21 = x19 + 8u;
    v_set_f32_zero_hi(c, 0u, s9);
    c->x[0] = (uint64_t)(sp + 0x38u);
    c->x[1] = (uint64_t)x21;
    t26_call(c, 0x01018ea0ull, 0x0115ebf4ull);

    float nx0 = m_ldf32(m, x23 + 0x40u);
    float nz0 = m_ldf32(m, x23 + 0x48u);
    float n_sq = (nx0 * nx0) + (nz0 * nz0);
    float s10 = t26_fsqrt_f32(n_sq);
    if (t26_isnan_f32(s10)) {
        v_set_f32_zero_hi(c, 0u, n_sq);
        t26_call(c, 0x0320e570ull, 0x0115ec2cull);
        s10 = v_get_f32(c, 0u);
    }
    if (s10 <= eps_pos && s10 >= eps_neg) {
        c->sp = saved_sp;
        return;
    }

    float s12_nx = m_ldf32(m, x23 + 0x40u);
    float s13_nz = m_ldf32(m, x23 + 0x48u);
    float s8_y;
    if (m_ld8(m, x24) != 0u) {
        s8_y = m_ldf32(m, x19 + 0xcu) + k_001;
    } else {
        s8_y = m_ldf32(m, x19 + 0x38u) + m_ldf32(m, x19 + 0xcu);
    }

    // 0x0115ec98: bl 0x0115e690(x0_unchanged, x23+8, sp+0x34, sp+0x30, sp+0x2c, sp+0x28, s0=s8_y)
    v_set_f32_zero_hi(c, 0u, s8_y);
    c->x[1] = (uint64_t)(x23 + 8u);
    c->x[2] = (uint64_t)(sp + 0x34u);
    c->x[3] = (uint64_t)(sp + 0x30u);
    c->x[4] = (uint64_t)(sp + 0x2cu);
    c->x[5] = (uint64_t)(sp + 0x28u);
    t26_call(c, 0x0115e690ull, 0x0115ec9cull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->sp = saved_sp;
        return;
    }

    float inv_n = 1.0f / s10;
    float r_over_n = s9 * inv_n;
    float off_x = r_over_n * s12_nx; // s4
    float off_z = r_over_n * s13_nz; // s3

    float p0x = off_x + m_ldf32(m, sp + 0x34u); // s2
    float p0z = off_z + m_ldf32(m, sp + 0x30u); // s5
    float p1x = off_x + m_ldf32(m, sp + 0x2cu); // s6
    float p1z = off_z + m_ldf32(m, sp + 0x28u); // s16

    float seg_x = p1x - p0x; // s17
    float seg_z = p1z - p0z; // s0
    float seg_len_sq = (seg_x * seg_x) + (seg_z * seg_z); // s20

    m_stf32(m, sp + 0x28u, p1z);
    m_stf32(m, sp + 0x2cu, p1x);
    m_stf32(m, sp + 0x30u, p0z);
    m_stf32(m, sp + 0x34u, p0x);

    float cx = m_ldf32(m, x19 + 8u);   // s7
    float cz = m_ldf32(m, x19 + 0x10u); // s18
    if (seg_len_sq <= eps_pos && seg_len_sq >= eps_neg) {
        c->sp = saved_sp;
        return;
    }

    float proj_t = ((seg_x * (cx - p0x)) + (seg_z * (cz - p0z))) / seg_len_sq; // s21
    float cl_x = p0x + (seg_x * proj_t); // s20
    float cl_z = p0z + (seg_z * proj_t); // s17

    uint32_t t_gt0 = (proj_t > 0.0f) ? 1u : 0u;
    uint32_t t_lt1 = (proj_t < 1.0f) ? 1u : 0u;

    float to_cl_x = cl_x - cx; // s21
    float to_cl_z = cl_z - cz; // s22
    float d2 = (to_cl_z * to_cl_z) + (to_cl_x * to_cl_x); // s0 (note fadd s23, s0 order!)
    float r2 = s9 * s9; // s19
    if (d2 > r2) {
        c->sp = saved_sp;
        return;
    }

    float dot_off = (off_x * to_cl_x) + (off_z * to_cl_z);
    if (dot_off < 0.0f) {
        c->sp = saved_sp;
        return;
    }

    if ((t_gt0 & t_lt1) != 0u) {
        // Interior segment pushout (w22 must be 0)
        if (w22 != 0u) {
            c->sp = saved_sp;
            return;
        }
        m_stf32(m, sp + 0x18u, cl_x - off_x);
        m_stf32(m, sp + 0x1cu, s8_y);
        m_stf32(m, sp + 0x20u, cl_z - off_z);

        float dist = t26_fsqrt_f32(d2);
        if (t26_isnan_f32(dist)) {
            v_set_f32_zero_hi(c, 0u, d2);
            t26_call(c, 0x0320e570ull, 0x0115eda8ull);
            dist = v_get_f32(c, 0u);
        }
        float push = t26_fmax_f32((inv_n * dist) + k_m005, 0.0f);
        m_st32(m,  sp + 0xcu,  0u);
        m_stf32(m, sp + 8u,    m_ldf32(m, x23 + 0x40u) * push);
        m_stf32(m, sp + 0x10u, push * m_ldf32(m, x23 + 0x48u));

        c->x[1] = (uint64_t)x19;
        c->x[2] = (uint64_t)w20;
        c->x[3] = (uint64_t)(sp + 0x18u);
        c->x[4] = (uint64_t)(sp + 8u);
        t26_call(c, 0x0115e930ull, 0x0115edf4ull);
        c->sp = saved_sp;
        return;
    }

    // Endpoint pushout (w22 must be 1)
    if (w22 != 1u) {
        c->sp = saved_sp;
        return;
    }

    float e0x = p0x - off_x; // s2
    float e0z = p0z - off_z; // s0
    float e1x = p1x - off_x; // s4
    float e1z = p1z - off_z; // s3
    float d0x = e0x - cx;    // s5
    float d0z = e0z - cz;    // s6
    float d0_sq = (d0x * d0x) + (d0z * d0z); // s12
    float d1x = e1x - cx;    // s16
    float d1z = e1z - cz;    // s7
    float d1_sq = (d1x * d1x) + (d1z * d1z); // s18

    m_stf32(m, sp + 0x30u, e0z);
    m_stf32(m, sp + 0x34u, e0x);
    m_stf32(m, sp + 0x28u, e1z);
    m_stf32(m, sp + 0x2cu, e1x);

    float res_x, res_z, delta_x, delta_z;
    if (d0_sq < d1_sq) {
        if (d0_sq > r2 || t26_fabd_f32(d0_sq, r2) < k_001) {
            c->sp = saved_sp;
            return;
        }
        float cc = d0_sq - r2;
        float qa, qb, qdx, qdz;
        if ((d0x <= eps_pos && d0x >= eps_neg) && (d0z <= eps_pos && d0z >= eps_neg)) {
            float nx = m_ldf32(m, x23 + 0x40u);
            float nz = m_ldf32(m, x23 + 0x48u);
            qdx = -nx;
            qdz = -nz;
            qa = (nx * nx) + (nz * nz);
            qb = (d0x * qdx) - (d0z * nz);
        } else {
            qa = d0_sq;
            qb = d0_sq;
            qdx = d0x;
            qdz = d0z;
        }
        t26_solve_wall_endpoint(c, qa, qb, cc, qdx, qdz, e0x, e0z,
                                &res_x, &res_z, 0x0115f1bcull, 0x0115f1d8ull);
        delta_x = e0x - res_x;
        delta_z = e0z - res_z;
    } else {
        if (d1_sq > r2 || t26_fabd_f32(d1_sq, r2) < k_001) {
            c->sp = saved_sp;
            return;
        }
        float cc = d1_sq - r2;
        float qa, qb, qdx, qdz;
        if ((d1x <= eps_pos && d1x >= eps_neg) && (d1z <= eps_pos && d1z >= eps_neg)) {
            float nx = m_ldf32(m, x23 + 0x40u);
            float nz = m_ldf32(m, x23 + 0x48u);
            qdx = -nx;
            qdz = -nz;
            qa = (nz * nz) + (nx * nx);
            qb = (d1z * qdz) - (d1x * nx);
        } else {
            qa = d1_sq;
            qb = d1_sq;
            qdx = d1x;
            qdz = d1z;
        }
        t26_solve_wall_endpoint(c, qa, qb, cc, qdx, qdz, e1x, e1z,
                                &res_x, &res_z, 0x0115f238ull, 0x0115f254ull);
        delta_x = e1x - res_x;
        delta_z = e1z - res_z;
    }

    m_stf32(m, sp + 0x18u, res_x);
    m_stf32(m, sp + 0x1cu, s8_y);
    m_stf32(m, sp + 0x20u, res_z);
    m_stf32(m, sp + 8u,    delta_x);
    m_st32(m,  sp + 0xcu,  0u);
    m_stf32(m, sp + 0x10u, delta_z);

    c->x[1] = (uint64_t)x19;
    c->x[2] = (uint64_t)w20;
    c->x[3] = (uint64_t)(sp + 0x18u);
    c->x[4] = (uint64_t)(sp + 8u);
    t26_call(c, 0x0115e930ull, 0x0115f120ull);

    float px = delta_x + m_ldf32(m, x19 + 8u);
    float py = m_ldf32(m, x19 + 0xcu) + 0.0f;
    float pz = delta_z + m_ldf32(m, x19 + 0x10u);
    m_stf32(m, x19 + 8u,   px);
    m_stf32(m, x19 + 0xcu, py);
    m_stf32(m, x19 + 0x10u, pz);

    c->x[0] = (uint64_t)x21;
    c->x[1] = 0ull;
    t26_call_0118b470(c, 0x0115f150ull);
    float gnd_y = v_get_f32(c, 0u);
    if (m_ldf32(m, x19 + 0x4cbcu) < gnd_y) {
        m_stf32(m, x19 + 0xcu, gnd_y);
    }

    // 0x0115f168: bl 0x01018f00 (b 0x0101ab10 -> ret, pure no-op — skipped!)
    c->sp = saved_sp;
}

// ============================================================================
// Wave J — Direct-Call Skeletal Blend Callees of 0x02abd170 (5 PCs)
// ============================================================================

// 21. 0x0295cd80 (9 insns): nn::g3d::SkeletalAnimBlender::ClearResult (inlines memset)
ACNH_HOT void hle_game_0295cd80(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    m_st32(m, x0 + 0xcu, m_ld32(m, x0 + 0xcu) | 4u);
    uint64_t cnt = (uint64_t)m_ld16(m, x0 + 0xau);
    uint64_t dst = m_ld64(m, x0);
    uint64_t len = cnt * 0x50ull;
    if (len != 0ull) {
        memset(m + (uint32_t)dst, 0, (size_t)len);
    }
    c->x[0] = dst;
}

// 22. 0x0295d380 (21 insns): nn::g3d::SkeletalAnimBlender::BeginBlend
ACNH_HOT void hle_game_0295d380(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x19_64 = c->x[0];
    uint32_t x19 = (uint32_t)x19_64;
    uint32_t w20 = (uint32_t)c->x[1];

    uint32_t old_b = m_ld32(m, x19 + 0xcu) & 2u;
    if (old_b != (w20 & 2u)) {
        uint32_t tbl = m_ldp32(m, 0x04318fc0u);
        uint32_t ent = tbl + (old_b << 3);
        uint64_t fn = m_ld64(m, ent);
        uint64_t adj_u = m_ld64(m, ent + 8u);
        uint64_t adj_s = (adj_u >> 1) | (adj_u & 0x8000000000000000ull);
        c->x[0] = x19_64 + adj_s;
        t26_call(c, fn, 0x0295d3c0ull);
    }
    m_st32(m, x19 + 0xcu, 8u | (w20 & 3u));
}

// 23. 0x0295d3e0 (33 insns, pure FP leaf): nn::g3d::SkeletalAnimBlender::EndBlend
ACNH_HOT void hle_game_0295d3e0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t cnt = (uint32_t)m_ld16(m, x0 + 0xau);
    if (cnt != 0u) {
        float eps = m_ldf32(m, 0x039d6404u); // 0x3a83126f (0.001f)
        uint32_t p = m_ldp32(m, x0);
        uint64_t i = 0ull;
        do {
            float w = m_ldf32(m, p + 0x44u);
            float aw = u32_to_f32(f32_to_u32(w) & 0x7fffffffu);
            if (!(aw < eps)) {
                if ((m_ld8(m, x0 + 0xcu) & 1u) == 0u) {
                    float d = w + (-1.0f);
                    float ad = u32_to_f32(f32_to_u32(d) & 0x7fffffffu);
                    if (!(ad < eps)) {
                        float inv = 1.0f / w;
                        for (uint32_t k = 0u; k < 8u; k++) {
                            m_stf32(m, p + (k << 2), m_ldf32(m, p + (k << 2)) * inv);
                        }
                    }
                }
                m_st32(m, p + 0x44u, 0x3f800000u);
                cnt = (uint32_t)m_ld16(m, x0 + 0xau);
            }
            i++;
            p += 0x50u;
        } while (i < (uint64_t)cnt);
    }
    m_st32(m, x0 + 0xcu, (m_ld32(m, x0 + 0xcu) | 4u) ^ 8u);
}

// 24. 0x0295a070 (22 insns): nn::g3d::SkeletalAnimObj::Calculate (fast-path frame cache)
ACNH_HOT void hle_game_0295a070(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x0_64 = c->x[0];
    uint32_t x0 = (uint32_t)x0_64;
    uint32_t p8 = m_ldp32(m, x0 + 8u);
    if (m_ldf32(m, x0 + 0x40u) == m_ldf32(m, p8)) {
        return;
    }
    uint32_t idx = (m_ld32(m, x0 + 0x7cu) >> 5) & 3u;
    uint32_t ent = m_ldp32(m, 0x04318f78u) + (idx << 4);
    uint64_t fn = m_ld64(m, ent);
    uint64_t adj_u = m_ld64(m, ent + 8u);
    uint64_t adj_s = (adj_u >> 1) | (adj_u & 0x8000000000000000ull);
    c->x[0] = x0_64 + adj_s;
    t26_call(c, fn, 0x0295a0b4ull);
    p8 = m_ldp32(m, x0 + 8u);
    m_st32(m, x0 + 0x40u, m_ld32(m, p8));
}

// 25. 0x0295a100 (9 insns): nn::g3d::SkeletalAnimObj::ApplyTo
ACNH_HOT void hle_game_0295a100(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x0_64 = c->x[0];
    uint32_t x0 = (uint32_t)x0_64;
    uint32_t p68 = m_ldp32(m, x0 + 0x68u);
    uint32_t idx = (m_ld32(m, p68 + 4u) >> 12) & 7u;
    uint32_t ent = m_ldp32(m, 0x04318f80u) + (idx << 4);
    uint64_t fn = m_ld64(m, ent);
    uint64_t adj_u = m_ld64(m, ent + 8u);
    uint64_t adj_s = (adj_u >> 1) | (adj_u & 0x8000000000000000ull);
    c->x[0] = x0_64 + adj_s;
    c->x[2] = fn;
    t26_tailcall(c, fn);
}

// ============================================================================
// Registration table (25 primary + 6 thunks + 7 subclass wrappers = 38 PCs)
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t26_island_hot_table[] = {
    // Cluster A — Micro-Leaves & Camera/World Hot Helpers
    { 0x02c3b850u, hle_game_02c3b850, "game_02c3b850_getGlobalSingletonA" },
    { 0x02c49140u, hle_game_02c49140, "game_02c49140_getGlobalSingletonB" },
    { 0x0152c9e0u, hle_game_0152c9e0, "game_0152c9e0_FieldPosIter_ptr" },
    { 0x01660e60u, hle_game_01660e60, "game_01660e60_constTrue" },
    { 0x02afa1c0u, hle_game_02afa1c0, "game_02afa1c0_drawSortKeyCmp" },
    { 0x02b25fb0u, hle_game_02b25fb0, "game_02b25fb0_gsysLight_calcFadeFactor" },
    { 0x0101adc0u, hle_game_0101adc0, "game_0101adc0_ShapeBase_dtor" },
    { 0x02c75760u, hle_game_02c75760, "game_02c75760_seadCam_updateSnapshot" },
#ifndef GAME_HOT_HLE_STANDALONE
    { 0x02c77e60u, hle_game_02c77e60, "game_02c77e60_Controller_calcGyroV40_A" },
    { 0x011b2680u, hle_game_011b2680, "game_011b2680_Controller_calcGyroV40_B" },
#endif

    // Cluster B — Island Actor / P1 / Event / Allocator Workhorses (+ 6 thunks + 7 wrappers)
    { 0x01885950u, hle_game_01885950, "game_01885950_FieldActor_calcPhase1State" },
    { 0x01895560u, hle_game_01885950, "game_01895560_thunk_01885950" },
    { 0x01897150u, hle_game_01885950, "game_01897150_thunk_01885950" },
    { 0x0189b800u, hle_game_01885950, "game_0189b800_thunk_01885950" },
    { 0x018a3350u, hle_game_01885950, "game_018a3350_thunk_01885950" },
    { 0x018be3b0u, hle_game_01885950, "game_018be3b0_thunk_01885950" },
    { 0x018c5f30u, hle_game_01885950, "game_018c5f30_thunk_01885950" },
    { 0x01891210u, hle_game_01891210, "game_01891210_FieldActorSub_calcPhase1" },
    { 0x018988d0u, hle_game_018988d0, "game_018988d0_FieldActorSub_calcPhase1" },
    { 0x018a7d40u, hle_game_018a7d40, "game_018a7d40_FieldActorSub_calcPhase1Mtx" },
    { 0x018b33c0u, hle_game_018b33c0, "game_018b33c0_FieldActorSub_calcPhase1Claim" },
    { 0x018b8600u, hle_game_018b8600, "game_018b8600_FieldActorSub_calcPhase1Fx" },
    { 0x018c0410u, hle_game_018c0410, "game_018c0410_FieldActorSub_calcPhase1" },
    { 0x018c3200u, hle_game_018c3200, "game_018c3200_FieldActorSub_calcPhase1Lazy" },
    { 0x01793d00u, hle_game_01793d00, "game_01793d00_WorldMgr_dispatchListeners" },
    { 0x0176c880u, hle_game_0176c880, "game_0176c880_EventMgr_notifyList" },
    { 0x017c24a0u, hle_game_017c24a0, "game_017c24a0_Actor_checkPlayerFieldDist" },
    { 0x02f94330u, hle_game_02f94330, "game_02f94330_hkThreadMem_deallocate" },
    { 0x01071570u, hle_game_01071570, "game_01071570_XLinkComp_calcPhase2" },
    { 0x01c8e460u, hle_game_01c8e460, "game_01c8e460_Npc_checkLookTarget" },

    // Cluster C — Heavy Island Terrain / FieldCol / gsys Render & Skeletal Workhorses
    { 0x02b001d0u, hle_game_02b001d0, "game_02b001d0_gsysModelScene_setupViewUBO" },
    { 0x01176b10u, hle_game_01176b10, "game_01176b10_FieldCol_queryQuadTwoTris" },
    { 0x02b50b30u, hle_game_02b50b30, "game_02b50b30_gsysShadowMap_buildViewUBO" },
    { 0x02abd170u, hle_game_02abd170, "game_02abd170_gsysModelAnim_calcSkeletalBlend" },
    { 0x0115eb20u, hle_game_0115eb20, "game_0115eb20_FieldCol_solveWallSlide" },

    // Wave J — Direct-Call Skeletal Blend Callees (5 PCs)
    { 0x0295cd80u, hle_game_0295cd80, "game_0295cd80_SkelBlender_clearResult" },
    { 0x0295d380u, hle_game_0295d380, "game_0295d380_SkelBlender_beginBlend" },
    { 0x0295d3e0u, hle_game_0295d3e0, "game_0295d3e0_SkelBlender_endBlend" },
    { 0x0295a070u, hle_game_0295a070, "game_0295a070_SkelAnimObj_calculate" },
    { 0x0295a100u, hle_game_0295a100, "game_0295a100_SkelAnimObj_applyTo" },
};

const uint32_t g_game_hot_hle_t26_island_hot_count = (uint32_t)(
    sizeof(g_game_hot_hle_t26_island_hot_table) / sizeof(g_game_hot_hle_t26_island_hot_table[0]));

const GameHotHleEntry *game_hot_hle_t26_island_hot_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = g_game_hot_hle_t26_island_hot_count;
    }
    return g_game_hot_hle_t26_island_hot_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t26_island_hot_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t26_island_hot_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t26_island_hot_table[i].guest_pc,
                     g_game_hot_hle_t26_island_hot_table[i].fn,
                     g_game_hot_hle_t26_island_hot_table[i].name);
    }
}
#endif
