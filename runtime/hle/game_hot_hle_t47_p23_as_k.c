// Native C HLE implementations of Tier-47 (Wave K Eng 6) ACNH v1.0.0 — 50 PCs:
//
//   Group 1 — AS Driver Pack (7 PCs: 3 requested + 4 pure-leaf callees):
//     0x02f3d0c0 (30i), 0x02f353d0 (112i), 0x02f2a620 (19i),
//     0x02f2a850 (17i), 0x02f2a8a0 (36i), 0x02f2a780 (2i), 0x02f2a500 (70i)
//
//   Group 2 — Core-2 Guest `aal` Audio Worker Pack (13 PCs: 4 requested + 9 tiny callees):
//     0x02b89090 (140i), 0x02b9fe30 (18i), 0x02c4a900 (76i), 0x02c4b3e0 (156i),
//     0x02b9c7d0 (3i), 0x02b90c00 (8i), 0x02ba1af0 (14i), 0x02b8c910 (9i),
//     0x02ba1a70 (16i), 0x02ba1a20 (20i), 0x02ba17b0 (20i), 0x02b89fe0 (30i),
//     0x02c56a80 (4i)
//
//   Group 3 — 0x02155650 Scene Visitor Chain (5 PCs: 4 requested + 1 recursive walker):
//     0x02154c20 (22i), 0x02155470 (18i), 0x02681430 (32i),
//     0x026801e0 (33i), 0x0267ead0 (39i)
//
//   Group 4 — 0x01055e20 Real COLD Callee Chain (4 PCs: 2 requested + 2 tiny callees):
//     0x010c6870 (46i), 0x010c7c00 (26i), 0x010c6980 (17i), 0x031ed6c0 (3i)
//
//   Group 5 — `grp` Player P2/P3 Un-HLE'd Callees (15 PCs: 10 requested + 5 tiny callees):
//     0x010b2d70 (88i), 0x010b2ed0 (53i), 0x01e16570 (154i), 0x01e7a090 (38i),
//     0x01e8b200 (28i), 0x01e5a560 (1i), 0x02f520d0 (11i),
//     0x01db3210 (84i), 0x01db2b40 (86i), 0x01db35d0 (57i), 0x01db37b0 (63i),
//     0x01dc80a0 (4i), 0x01da7b10 (3i), 0x01e6f350 (37i), 0x01e70590 (40i)
//
//   Group 6 — `nongrp` FieldObj / Insect P2/P3 Components (6 PCs: 3 un-HLE'd + 3 tiny callees):
//     0x01493960 (30i), 0x014ac500 (3i), 0x0149e6a0 (132i),
//     0x01885b50 (25i), 0x01954e00 (2i), 0x01954e10 (2i)
//     (Note: 0x0149f6e0 [t34], 0x01493dc0 [t7], 0x01885a70 [t34], 0x01044e20 [t33+perf_hooks]
//      are already HLE'd and intentionally excluded to prevent duplicate registration.)
//
// Hardware & contract invariants:
//   - Real retail Wii U (PPC32 big-endian Espresso) primary target.
//   - #pragma STDC FP_CONTRACT OFF (ZERO unintended FMA; no target in T47 uses fused fmadd/fmla).
//   - All guest memory accesses use endian-safe le_ld*/le_st* helpers via c->mem.
//   - ZERO lwarx/stwcx. or 64-bit atomics.
//   - ZERO __thread / TLS variables.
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
// Forward declarations for all 50 exported T47 HLE functions & registration
// ============================================================================
// Group 1 — AS Driver Pack (7 PCs)
void hle_game_02f3d0c0(Cpu *c);
void hle_game_02f353d0(Cpu *c);
void hle_game_02f2a620(Cpu *c);
void hle_game_02f2a850(Cpu *c);
void hle_game_02f2a8a0(Cpu *c);
void hle_game_02f2a780(Cpu *c);
void hle_game_02f2a500(Cpu *c);
// Group 2 — Core-2 Guest `aal` Audio Worker Pack (13 PCs)
void hle_game_02b89090(Cpu *c);
void hle_game_02b9fe30(Cpu *c);
void hle_game_02c4a900(Cpu *c);
void hle_game_02c4b3e0(Cpu *c);
void hle_game_02b9c7d0(Cpu *c);
void hle_game_02b90c00(Cpu *c);
void hle_game_02ba1af0(Cpu *c);
void hle_game_02b8c910(Cpu *c);
void hle_game_02ba1a70(Cpu *c);
void hle_game_02ba1a20(Cpu *c);
void hle_game_02ba17b0(Cpu *c);
void hle_game_02b89fe0(Cpu *c);
void hle_game_02c56a80(Cpu *c);
// Group 3 — 0x02155650 Scene Visitor Chain (5 PCs)
void hle_game_02154c20(Cpu *c);
void hle_game_02155470(Cpu *c);
void hle_game_02681430(Cpu *c);
void hle_game_026801e0(Cpu *c);
void hle_game_0267ead0(Cpu *c);
// Group 4 — 0x01055e20 Real COLD Callee Chain (4 PCs)
void hle_game_010c6870(Cpu *c);
void hle_game_010c7c00(Cpu *c);
void hle_game_010c6980(Cpu *c);
void hle_game_031ed6c0(Cpu *c);
// Group 5 — `grp` Player P2/P3 Un-HLE'd Callees (15 PCs)
void hle_game_010b2d70(Cpu *c);
void hle_game_010b2ed0(Cpu *c);
void hle_game_01e16570(Cpu *c);
void hle_game_01e167e0(Cpu *c);
void hle_game_01e7a090(Cpu *c);
void hle_game_01e8b200(Cpu *c);
void hle_game_01e5a560(Cpu *c);
void hle_game_02f520d0(Cpu *c);
void hle_game_01db3210(Cpu *c);
void hle_game_01db2b40(Cpu *c);
void hle_game_01db35d0(Cpu *c);
void hle_game_01db37b0(Cpu *c);
void hle_game_01dc80a0(Cpu *c);
void hle_game_01da7b10(Cpu *c);
void hle_game_01e6f350(Cpu *c);
void hle_game_01e70590(Cpu *c);
// Group 6 — `nongrp` FieldObj / Insect P2/P3 Components (12 PCs incl. Wave M)
void hle_game_01493960(Cpu *c);
void hle_game_014939e0(Cpu *c);
void hle_game_014a9470(Cpu *c);
void hle_game_014ac500(Cpu *c);
void hle_game_0149e6a0(Cpu *c);
void hle_game_0149e8b0(Cpu *c);
void hle_game_0149ed60(Cpu *c);
void hle_game_0149ef40(Cpu *c);
void hle_game_0149f040(Cpu *c);
void hle_game_01885b50(Cpu *c);
void hle_game_01954e00(Cpu *c);
void hle_game_01954e10(Cpu *c);

const GameHotHleEntry *game_hot_hle_t47_p23_as_k_entries(uint32_t *out_count);
#ifndef GAME_HOT_HLE_STANDALONE
void register_game_hot_hle_t47_p23_as_k(void);
void game_hot_hle_t47_p23_as_k_register(void);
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
    memcpy(&u, &f, sizeof(u));
    return u;
}

ACNH_ALWAYS_INLINE float u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

ACNH_ALWAYS_INLINE float arm_fneg_f32(float f) {
    return u32_to_f32(f32_to_u32(f) ^ 0x80000000u);
}

// Exact ARM64 FMAX Sd, Sn, Sm (propagates quieted NaN, +0.0 > -0.0)
ACNH_ALWAYS_INLINE float arm_fmax_f32(float a, float b) {
    uint32_t ua = f32_to_u32(a);
    uint32_t ub = f32_to_u32(b);
    if ((ua & 0x7fffffffu) > 0x7f800000u) return u32_to_f32(ua | 0x00400000u);
    if ((ub & 0x7fffffffu) > 0x7f800000u) return u32_to_f32(ub | 0x00400000u);
    if (((ua | ub) & 0x7fffffffu) == 0u) return u32_to_f32(ua & ub);
    return (a > b) ? a : b;
}

// Exact AArch64 FCVTZS Wd, Sn (32-bit signed int, round toward zero, saturate, NaN -> 0)
ACNH_ALWAYS_INLINE int32_t arm_fcvtzs_i32(float f) {
    if (f != f) return 0;
    if (f >= 2147483648.0f) return INT32_MAX;
    if (f <= -2147483648.0f) return INT32_MIN;
    return (int32_t)f;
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

// Exact ARM64 acquire-load byte without lwarx/stwcx.
ACNH_ALWAYS_INLINE uint8_t t47_ldarb(const uint8_t *m, uint32_t a) {
    uint8_t v = m_ld8(m, a);
#if defined(__PPC__) && !defined(__PPC64__)
    __asm__ volatile("isync" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
    return v;
}

static __attribute__((noinline)) void t47_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

static __attribute__((noinline)) void t47_tailcall(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

#ifdef __WIIU__
extern float __ieee754_sqrtf(float);
static inline float t47_sqrtf(float x) { return __ieee754_sqrtf(x); }
#else
static inline float t47_sqrtf(float x) { return sqrtf(x); }
#endif

// Exact ARM64 fsqrt + NaN fallback to libm sqrtf (0x0320e570)
static inline float t47_fsqrt_checked(Cpu *c, float x, uint64_t ret_lr) {
    float r = t47_sqrtf(x);
    if (__builtin_expect(r == r, 1)) return r;
    v_set_f32_zero_hi(c, 0u, x);
    t47_call(c, 0x0320e570ull, ret_lr);
    return v_get_f32(c, 0u);
}

// Direct sibling / cross-TU C HLE call wrappers (0 undefined weak relocs!)
#ifndef GAME_HOT_HLE_STANDALONE
#define T47_WEAK_EXT(hex, pc_ull)                             \
    __attribute__((weak)) void hle_game_##hex(Cpu *c) {       \
        c->pc = (pc_ull);                                     \
        rt_dispatch(c);                                       \
    }

T47_WEAK_EXT(02f24480, 0x02f24480ull) // t43_as_npc_hot
T47_WEAK_EXT(02b87da0, 0x02b87da0ull) // t15_ui_hk
T47_WEAK_EXT(02967c60, 0x02967c60ull) // t42_main_outside
T47_WEAK_EXT(02967c40, 0x02967c40ull) // t42_main_outside
T47_WEAK_EXT(02f067b0, 0x02f067b0ull) // t41_amc_p23_hot
T47_WEAK_EXT(029a25a0, 0x029a25a0ull) // t36_jq_nngfx
T47_WEAK_EXT(029a25c0, 0x029a25c0ull) // t36_jq_nngfx
T47_WEAK_EXT(017bc0b0, 0x017bc0b0ull) // t32_player_p23
T47_WEAK_EXT(017d14f0, 0x017d14f0ull) // t33_island_cold
T47_WEAK_EXT(017caf10, 0x017caf10ull) // t32_player_p23
T47_WEAK_EXT(01da3fc0, 0x01da3fc0ull) // t19_p1
T47_WEAK_EXT(01da4020, 0x01da4020ull) // t9
T47_WEAK_EXT(017be620, 0x017be620ull) // t12_sys
T47_WEAK_EXT(0101cb70, 0x0101cb70ull) // t19_p1
T47_WEAK_EXT(017bccf0, 0x017bccf0ull) // t19_p1
T47_WEAK_EXT(01157270, 0x01157270ull) // t19_p1
T47_WEAK_EXT(017bd740, 0x017bd740ull) // t18_p1
T47_WEAK_EXT(017c2d00, 0x017c2d00ull) // t44_amc_hot
T47_WEAK_EXT(017c5740, 0x017c5740ull) // t46_p1_walk_k (W2.3)
T47_WEAK_EXT(01fe8ab0, 0x01fe8ab0ull) // t24_p1_hot (Task 6c)
T47_WEAK_EXT(0103fef0, 0x0103fef0ull) // t12_sys (Task 6c)
T47_WEAK_EXT(01e66950, 0x01e66950ull) // t28_world_hot (Task 6c)
T47_WEAK_EXT(01e66810, 0x01e66810ull) // t43_as_npc_hot (Task 6c)
T47_WEAK_EXT(0152b3a0, 0x0152b3a0ull) // t46_p1_walk_k (Task 6c)
T47_WEAK_EXT(0152b280, 0x0152b280ull) // t19_p1 (Task 6c)
T47_WEAK_EXT(0152b3e0, 0x0152b3e0ull) // t19_p1 (Task 6c)
T47_WEAK_EXT(0152b260, 0x0152b260ull) // t24_p1_hot (Task 6c)
T47_WEAK_EXT(0152b340, 0x0152b340ull) // t41_amc_p23_hot (Task 6c)
T47_WEAK_EXT(02650090, 0x02650090ull) // t34_p1_serial (Task 6c)
T47_WEAK_EXT(01494960, 0x01494960ull) // t53_wave_q4 (Wave Q4 R8)
T47_WEAK_EXT(014aa070, 0x014aa070ull) // t53_wave_q4 (Wave Q4 R8)

// Strong definition in game_hot_hle_t44_amc_hot.c; weak fallback guarantees 0 undef weak relocs!
__attribute__((weak)) uint32_t t44_check_landing_3pass_fused(
    Cpu *c, uint32_t arg_va, uint32_t pass2_flags,
    uint32_t *out_c0_full_attr, uint8_t *out_has_c0_full) {
    uint8_t *m = c->mem;
    if (out_has_c0_full) *out_has_c0_full = 0u;
    if (out_c0_full_attr) *out_c0_full_attr = 0u;
    const uint32_t pf[3] = { 0x0bu, pass2_flags, 0x30u };
    const uint64_t lrs[3] = { 0x01e16c78ull, 0x01e16c94ull, 0x01e16cb4ull };
    for (uint32_t i = 0u; i < 3u; ++i) {
        m_st32(m, arg_va + 0x14u, pf[i]);
        c->x[0] = (uint64_t)arg_va;
        c->x[1] = 0ull;
        c->x[2] = 0ull;
        c->x[3] = 0ull;
        uint64_t saved_lr = c->x[30];
        c->x[30] = lrs[i];
        hle_game_017c2d00(c);
        c->x[30] = saved_lr;
        if ((c->x[0] & 1ull) != 0ull) return 1u;
    }
    return 0u;
}

ACNH_ALWAYS_INLINE void t47_call_hle(Cpu *c, GuestFn fn, uint64_t target, uint64_t ret_lr) {
    (void)target;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}

ACNH_ALWAYS_INLINE void t47_tail_hle(Cpu *c, GuestFn fn, uint64_t target) {
    (void)target;
    fn(c);
}
#else
ACNH_ALWAYS_INLINE void t47_call_hle(Cpu *c, GuestFn fn, uint64_t target, uint64_t ret_lr) {
    (void)fn;
    t47_call(c, target, ret_lr);
}

ACNH_ALWAYS_INLINE void t47_tail_hle(Cpu *c, GuestFn fn, uint64_t target) {
    (void)fn;
    t47_tailcall(c, target);
}
#define hle_game_02f24480 ((GuestFn)0)
#define hle_game_02b87da0 ((GuestFn)0)
#define hle_game_02967c60 ((GuestFn)0)
#define hle_game_02967c40 ((GuestFn)0)
#define hle_game_02f067b0 ((GuestFn)0)
#define hle_game_029a25a0 ((GuestFn)0)
#define hle_game_029a25c0 ((GuestFn)0)
#define hle_game_017bc0b0 ((GuestFn)0)
#define hle_game_017d14f0 ((GuestFn)0)
#define hle_game_017caf10 ((GuestFn)0)
#define hle_game_01da3fc0 ((GuestFn)0)
#define hle_game_01da4020 ((GuestFn)0)
#define hle_game_017be620 ((GuestFn)0)
#define hle_game_0101cb70 ((GuestFn)0)
#define hle_game_017bccf0 ((GuestFn)0)
#define hle_game_01157270 ((GuestFn)0)
#define hle_game_017bd740 ((GuestFn)0)
#define hle_game_017c2d00 ((GuestFn)0)
#define hle_game_017c5740 ((GuestFn)0)
#define hle_game_01fe8ab0 ((GuestFn)0)
#define hle_game_0103fef0 ((GuestFn)0)
#define hle_game_01e66950 ((GuestFn)0)
#define hle_game_01e66810 ((GuestFn)0)
#define hle_game_0152b3a0 ((GuestFn)0)
#define hle_game_0152b280 ((GuestFn)0)
#define hle_game_0152b3e0 ((GuestFn)0)
#define hle_game_0152b260 ((GuestFn)0)
#define hle_game_0152b340 ((GuestFn)0)
#define hle_game_02650090 ((GuestFn)0)
#define hle_game_01494960 ((GuestFn)0)
#define hle_game_014aa070 ((GuestFn)0)
#ifdef T47_FUSED_LANDING_TEST
extern uint32_t t44_check_landing_3pass_fused(
    Cpu *c, uint32_t arg_va, uint32_t pass2_flags,
    uint32_t *out_c0_full_attr, uint8_t *out_has_c0_full);
#endif
#endif

// ============================================================================
// Group 1 — AS Driver Pack (7 PCs)
// ============================================================================

// 1.1: 0x02f2a620 (19 insns, pure float leaf): ASClip::isFinished
ACNH_HOT void hle_game_02f2a620(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    float s0 = m_ldf32(m, x0 + 0x28u);
    if (s0 < 0.0f) {
        s0 = m_ldf32(m, x0 + 0x14u);
    }
    float s1 = m_ldf32(m, x0 + 0x18u);
    float s2 = (s1 > 0.0f) ? (s0 - s1) : 0.0f;
    if ((m_ld8(m, x0) & 2u) != 0u) {
        c->x[0] = 0ull;
        return;
    }
    float m1 = arm_fmax_f32(s2, 0.0f);
    float s2_24 = m_ldf32(m, x0 + 0x24u);
    float rhs = s0 - m1;
    c->x[0] = (s2_24 >= rhs) ? 1ull : 0ull;
}

// 1.2: 0x02f2a850 (17 insns, pure float leaf): ASClip::calcFrameFromRatio
ACNH_HOT void hle_game_02f2a850(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t w1 = (uint32_t)c->x[1];
    float s0 = v_get_f32(c, 0u);
    if ((w1 & 1u) != 0u) {
        float s1 = m_ldf32(m, x0 + 0x28u);
        if (s1 >= 0.0f) {
            float p1 = s1 * s0;
            float p2 = (1.0f - s0) * m_ldf32(m, x0 + 0x20u);
            v_set_f32_zero_hi(c, 0u, p1 + p2);
            return;
        }
    }
    float s2 = m_ldf32(m, x0 + 0x14u);
    float s1 = m_ldf32(m, x0 + 0x20u);
    float r = s1 + ((s2 - s1) * s0);
    v_set_f32_zero_hi(c, 0u, r);
}

// 1.3: 0x02f2a8a0 (36 insns, pure float leaf): ASClip::setFrame
ACNH_HOT void hle_game_02f2a8a0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    float s0 = v_get_f32(c, 0u);
    float s1_raw = m_ldf32(m, x0 + 0x28u);
    float s2 = m_ldf32(m, x0 + 0x14u);
    float s1 = (s1_raw < 0.0f) ? s2 : s1_raw;

    m_stf32(m, x0 + 0x24u, s0);
    m_stf32(m, x0 + 4u, s0);

    if (!(s2 <= s0)) {
        if (s1 <= s0) {
            m_stf32(m, x0 + 0x24u, s1);
        }
        return;
    }

    uint32_t w8 = m_ld32(m, x0) & 2u;
    // fcmp s1, s0; ccmp w8, #0, #0, le; b.eq -> taken iff !(s1 > s0) && w8 == 0
    if (!(s1 > s0) && w8 == 0u) {
        m_stf32(m, x0 + 4u, s2);
    } else if (!(s2 > 0.0f)) {
        m_stf32(m, x0 + 4u, 0.0f);
    } else {
        float s3 = s2 + s2;
        if (!(s3 > s0)) {
            int32_t iq = arm_fcvtzs_i32(s0 / s2);
            s2 = s2 * (float)iq;
        }
        m_stf32(m, x0 + 4u, s0 - s2);
    }

    if (s1 <= s0) {
        m_stf32(m, x0 + 0x24u, s1);
    }
}

// 1.4: 0x02f2a780 (2 insns, pure leaf): constant true
ACNH_HOT void hle_game_02f2a780(Cpu *c) {
    c->x[0] = 1ull;
}

// 1.5: 0x02f2a500 (70 insns, pure float leaf): ASClip::advanceFrame
ACNH_HOT void hle_game_02f2a500(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    float s0_dt = v_get_f32(c, 0u);

    uint32_t w8 = m_ld32(m, x0);
    m_st32(m, x0, w8 & ~0x10u);
    if ((w8 & 8u) != 0u) {
        m_st32(m, x0, w8 & ~0x18u);
        return;
    }

    float s1 = m_ldf32(m, x0 + 0xcu) * s0_dt;
    uint32_t w9 = m_ld32(m, x0 + 4u);
    m_st32(m, x0 + 8u, w9);

    float s2 = m_ldf32(m, x0 + 0x14u);
    float s3 = s1 + u32_to_f32(w9);
    float s0_28 = m_ldf32(m, x0 + 0x28u);
    float s4 = (s0_28 < 0.0f) ? s2 : s0_28;

    m_stf32(m, x0 + 4u, s3);
    if (s3 >= s2) {
        // fcmp s3, s4; and w9, w8, #2; ccmp w9, #0, #0, pl; b.eq -> taken iff !(s3 < s4) && (w8 & 2) == 0
        if (!(s3 < s4) && (w8 & 2u) == 0u) {
            s3 = s4;
            w9 = f32_to_u32(s4);
            m_stf32(m, x0 + 4u, s4);
        } else if (!(s2 > 0.0f)) {
            w9 = 0u;
            m_st32(m, x0 + 4u, 0u);
            s3 = 0.0f;
        } else {
            float two_s2 = s2 + s2;
            if (!(s3 < two_s2)) {
                int32_t iq = arm_fcvtzs_i32(s3 / s2);
                s3 = s3 - (s2 * (float)iq);
            } else {
                s3 = s3 - s2;
            }
            m_stf32(m, x0 + 4u, s3);
            w9 = f32_to_u32(s3);
        }
    } else {
        w9 = f32_to_u32(s3);
    }

    float s4_10 = m_ldf32(m, x0 + 0x10u);
    // fcmp s3, s4_10; and w8, w8, #6; ccmp w8, #6, #0, mi; b.ne
    if ((s3 < s4_10) && ((w8 & 6u) == 6u)) {
        float t = s3 + (s2 - s4_10);
        w9 = f32_to_u32(t);
        m_stf32(m, x0 + 4u, t);
    }

    if (!(s0_28 >= 0.0f)) {
        m_st32(m, x0 + 0x24u, w9);
        return;
    }

    float s1_new = s1 + m_ldf32(m, x0 + 0x24u);
    m_stf32(m, x0 + 0x24u, s1_new);
    if (s1_new >= s0_28) {
        uint32_t w8_2c = m_ld32(m, x0 + 0x2cu);
        m_stf32(m, x0 + 0x24u, s0_28);
        m_st32(m, x0 + 4u, w8_2c);
    }
}

// 1.6: 0x02f353d0 (112 insns): ASNode::updateClipTime
ACNH_HOT void hle_game_02f353d0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x0_this = (uint32_t)c->x[0];
    uint32_t x19     = (uint32_t)c->x[1];
    uint32_t x20     = (uint32_t)c->x[2];
    uint32_t x21     = (uint32_t)c->x[3];
    uint32_t x4_desc = (uint32_t)c->x[4];
    uint32_t w22     = (uint32_t)c->x[5];

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;

    float s8;
    uint32_t w8_use_state = 1u;
    uint32_t cnt = m_ld8(m, x4_desc + 0x12u);

    if (cnt != 0u) {
        uint32_t skip = m_ld8(m, x4_desc + 0x13u);
        uint32_t p10  = m_ldp32(m, x0_this + 0x10u);
        uint32_t arr_va = x4_desc + (skip << 2) + 0x14u;
        uint32_t tbl10  = m_ldp32(m, p10 + 8u);
        uint32_t tbl40  = m_ldp32(m, p10 + 0x40u);

        for (uint32_t i = 0u; i < cnt; i++) {
            uint32_t off1 = m_ld32(m, arr_va + (i << 2));
            int32_t  idx  = (int32_t)(int16_t)m_ld16(m, tbl10 + off1);
            uint64_t obj  = m_ld64(m, tbl40 + (uint32_t)(idx << 3));
            if (m_ld16(m, (uint32_t)obj + 8u) == 0xcu) {
                c->x[0] = obj;
                c->x[1] = (uint64_t)x19;
                c->x[2] = (uint64_t)x20;
                c->x[3] = (uint64_t)x21;
                t47_call(c, 0x02f3c4f0ull, 0x02f35450ull);
                float r = v_get_f32(c, 0u);
                // fcmp s0, #0.0; b.pl #0x2f354c8 (taken iff !(r < 0.0f))
                if (!(r < 0.0f)) {
                    s8 = r;
                    w8_use_state = 0u;
                } else {
                    s8 = m_ldf32(m, x21 + 0x80u);
                }
                goto check_bit5;
            }
        }
    }
    s8 = m_ldf32(m, x21 + 0x80u);

check_bit5:;
    uint32_t w9 = m_ld32(m, x19);
    if ((w9 & 0x20u) != 0u) {
        uint32_t x10 = m_ldp32(m, m_ldp32(m, x20 + 8u) + 0x70u);
        if (x10 != 0u) {
            int16_t s11 = (int16_t)m_ld16(m, x10 + 0x5au);
            if (s11 >= 0) {
                uint32_t slot = ((uint32_t)s11 < 4u) ? (uint32_t)s11 : 0u;
                uint64_t x12 = m_ld64(m, x10 + (slot << 3));
                uint64_t x13 = m_ld64(m, x10 + 0x90u);
                if (x12 != x13 && x13 != 0ull && x12 != 0ull) {
                    m_st32(m, x19, w9 & ~2u);
                }
            }
        }
    }

    if (!(s8 >= 0.0f)) {
        if ((w22 & 1u) != 0u) {
            c->sp = saved_sp;
            return;
        }
        uint32_t p8 = m_ldp32(m, x20 + 8u);
        float dt = m_ldf32(m, x20 + 0x10u) * m_ldf32(m, p8 + 0xa0u);
        c->x[0] = (uint64_t)x19;
        v_set_f32_zero_hi(c, 0u, dt);
        c->sp = saved_sp;
        t47_tail_hle(c, hle_game_02f2a500, 0x02f2a500ull);
        return;
    }

    float s9;
    if (w8_use_state != 0u) {
        c->x[0] = (uint64_t)x19;
        c->x[1] = 1ull;
        v_set_f32_zero_hi(c, 0u, m_ldf32(m, x21 + 0x88u));
        t47_call_hle(c, hle_game_02f2a850, 0x02f2a850ull, 0x02f35524ull);
        s9 = v_get_f32(c, 0u);
    } else {
        s9 = m_ldf32(m, x19 + 4u);
    }

    c->x[0] = (uint64_t)x19;
    c->x[1] = 1ull;
    v_set_f32_zero_hi(c, 0u, s8);
    t47_call_hle(c, hle_game_02f2a850, 0x02f2a850ull, 0x02f35568ull);

    c->x[0] = (uint64_t)x19;
    t47_call_hle(c, hle_game_02f2a8a0, 0x02f2a8a0ull, 0x02f35570ull);

    m_stf32(m, x19 + 8u, s9);
    c->x[0] = (uint64_t)x19;
    c->x[1] = 0ull;
    c->sp = saved_sp;
    t47_tail_hle(c, hle_game_02f2a780, 0x02f2a780ull);
}

// 1.7: 0x02f3d0c0 (30 insns): ASClipNode::calc (direct-calls 02f24480 + 02f353d0 + 02f2a620)
ACNH_HOT void hle_game_02f3d0c0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];

    int8_t b78 = (int8_t)m_ld8(m, x19 + 0x78u);
    if (b78 < 0) {
        return;
    }

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    c->x[0] = m_ld64(m, x20 + 8u);
    c->x[1] = (uint64_t)(uint32_t)(int32_t)b78;
    t47_call_hle(c, hle_game_02f24480, 0x02f24480ull, 0x02f3d0ecull);
    uint64_t x22 = c->x[0];

    uint64_t p18 = m_ld64(m, x21 + 0x18u);
    c->x[0] = (uint64_t)x21;
    c->x[1] = x22;
    c->x[2] = (uint64_t)x20;
    c->x[3] = (uint64_t)x19;
    c->x[4] = p18 + 0x10ull;
    c->x[5] = 0ull;
    t47_call_hle(c, hle_game_02f353d0, 0x02f353d0ull, 0x02f3d110ull);

    c->x[0] = x22;
    t47_call_hle(c, hle_game_02f2a620, 0x02f2a620ull, 0x02f3d118ull);
    if ((c->x[0] & 1ull) != 0ull) {
        uint16_t h = m_ld16(m, x19 + 0x7au);
        m_st16(m, x19 + 0x7au, (uint16_t)(h | 1u));
    }

    c->sp = saved_sp;
}

// ============================================================================
// Group 2 — Core-2 Guest `aal` Audio Worker Pack (13 PCs)
// ============================================================================

// 2.1: 0x02b9c7d0 (3 insns, pure leaf): aal::isNewAudioBackend
ACNH_HOT void hle_game_02b9c7d0(Cpu *c) {
    c->x[0] = (uint64_t)m_ld8(c->mem, 0x04a78050u);
}

// 2.2: 0x02b90c00 (8 insns, pure leaf): aal::System::getMasterParam
ACNH_HOT void hle_game_02b90c00(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t slot = m_ldp32(m, 0x04300388u);
    uint32_t sys  = m_ldp32(m, slot);
    c->x[0] = (sys != 0u) ? m_ld64(m, sys + 0x10u) : 0ull;
}

// 2.3: 0x02ba1af0 (14 insns): aal::Voice::getSubHandle
ACNH_HOT void hle_game_02ba1af0(Cpu *c) {
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;
    t47_call_hle(c, hle_game_02b9c7d0, 0x02b9c7d0ull, 0x02ba1b04ull);
    c->sp = saved_sp;
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)(x19 + 0x50u);
        t47_tailcall(c, 0x02ba1480ull);
        return;
    }
    c->x[0] = m_ld64(c->mem, x19 + 0x38u);
}

// 2.4: 0x02b8c910 (9 insns): aal::SoundVoice::isFlag5
ACNH_HOT void hle_game_02b8c910(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x10ull;
    c->x[0] = m_ld64(m, (uint32_t)c->x[0] + 8u);
    t47_call_hle(c, hle_game_02ba1af0, 0x02ba1af0ull, 0x02b8c920ull);
    if (c->x[0] != 0ull) {
        c->x[0] = (uint64_t)((m_ld8(m, (uint32_t)c->x[0] + 0x11u) >> 5) & 1u);
    }
    c->sp = saved_sp;
}

// 2.5: 0x02ba1a70 (16 insns): aal::Voice::isPlaying
ACNH_HOT void hle_game_02ba1a70(Cpu *c) {
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;
    t47_call_hle(c, hle_game_02b9c7d0, 0x02b9c7d0ull, 0x02ba1a84ull);
    c->sp = saved_sp;
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)(x19 + 0x50u);
        t47_tailcall(c, 0x02ba1260ull);
        return;
    }
    c->x[0] = (m_ld32(c->mem, x19 + 0x10u) != 0u) ? 1ull : 0ull;
}

// 2.6: 0x02ba1a20 (20 insns): aal::Voice::setGain
ACNH_HOT void hle_game_02ba1a20(Cpu *c) {
    uint32_t x19 = (uint32_t)c->x[0];
    float s8 = v_get_f32(c, 0u);
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;
    t47_call_hle(c, hle_game_02b9c7d0, 0x02b9c7d0ull, 0x02ba1a3cull);
    c->sp = saved_sp;
    v_set_f32_zero_hi(c, 0u, s8);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)(x19 + 0x50u);
        t47_tailcall(c, 0x02ba1420ull);
    } else {
        c->x[0] = (uint64_t)(x19 + 8u);
        t47_tailcall(c, 0x02b8c350ull);
    }
}

// 2.7: 0x02ba17b0 (20 insns): aal::Voice::setPitch
ACNH_HOT void hle_game_02ba17b0(Cpu *c) {
    uint32_t x19 = (uint32_t)c->x[0];
    float s8 = v_get_f32(c, 0u);
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;
    t47_call_hle(c, hle_game_02b9c7d0, 0x02b9c7d0ull, 0x02ba17ccull);
    c->sp = saved_sp;
    v_set_f32_zero_hi(c, 0u, s8);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)(x19 + 0x50u);
        t47_tailcall(c, 0x02ba1050ull);
    } else {
        c->x[0] = (uint64_t)(x19 + 8u);
        t47_tailcall(c, 0x02b8c040ull);
    }
}

// 2.8: 0x02b89fe0 (30 insns): aal::SoundInstance::calcParams
ACNH_HOT void hle_game_02b89fe0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    c->x[0] = m_ld64(m, x19 + 0xd8u);
    c->x[1] = (uint64_t)(x19 + 0x38u);
    c->x[2] = (uint64_t)(x19 + 0x88u);
    t47_call_hle(c, hle_game_02b87da0, 0x02b87da0ull, 0x02b8a000ull);

    uint32_t p110 = m_ldp32(m, x19 + 0x110u);
    if (p110 != 0u) {
        c->x[0] = m_ld64(m, x19 + 0xd8u);
        c->x[1] = (uint64_t)(p110 + 0x10u);
        t47_call(c, 0x02b87b60ull, 0x02b8a014ull);

        c->x[0] = m_ld64(m, x19 + 0x110u);
        t47_call(c, 0x02b83100ull, 0x02b8a01cull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = m_ld64(m, x19 + 0xd8u);
            v_set_f32_zero_hi(c, 0u, 0.0f);
            t47_call(c, 0x02b87840ull, 0x02b8a02cull);
        }
    }

    uint32_t p108 = m_ldp32(m, x19 + 0x108u);
    if (p108 != 0u) {
        c->x[0] = m_ld64(m, x19 + 0xd8u);
        c->x[1] = m_ld64(m, p108 + 0x138u);
        t47_call(c, 0x02b87b60ull, 0x02b8a040ull);
    }

    c->x[0] = m_ld64(m, x19 + 0xd8u);
    t47_call(c, 0x02b87a50ull, 0x02b8a048ull);

    c->x[0] = m_ld64(m, x19 + 0xd8u);
    c->sp = saved_sp;
    t47_tailcall(c, 0x02b87ad0ull);
}

// 2.9: 0x02b89090 (140 insns): aal::SoundInstance::calcVoice
ACNH_HOT void hle_game_02b89090(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    t47_call_hle(c, hle_game_02b89fe0, 0x02b89fe0ull, 0x02b890a8ull);

    c->x[0] = m_ld64(m, m_ldp32(m, x19 + 0x120u) + 8u);
    t47_call_hle(c, hle_game_02ba1a70, 0x02ba1a70ull, 0x02b890b4ull);
    bool active = ((c->x[0] & 1ull) != 0ull);
    if (!active) {
        c->x[0] = m_ld64(m, x19 + 0x120u);
        t47_call_hle(c, hle_game_02b8c910, 0x02b8c910ull, 0x02b890c0ull);
        active = ((c->x[0] & 1ull) != 0ull);
    }

    if (active) {
        float s8 = m_ldf32(m, m_ldp32(m, x19 + 0xd8u) + 8u);
        t47_call_hle(c, hle_game_02b90c00, 0x02b90c00ull, 0x02b890d0ull);
        s8 = s8 * m_ldf32(m, (uint32_t)c->x[0] + 0x10u);

        uint32_t p108 = m_ldp32(m, x19 + 0x108u);
        if (p108 != 0u) {
            s8 = s8 * m_ldf32(m, p108 + 0x148u);
        }

        uint32_t p128 = m_ldp32(m, x19 + 0x128u);
        if (p128 != 0u) {
            v_set_f32_zero_hi(c, 0u, m_ldf32(m, p128 + 8u));
            c->x[0] = (uint64_t)m_ld32(m, x19 + 0x34u);
            t47_call(c, 0x02bb0ac0ull, 0x02b890fcull);
            s8 = s8 * v_get_f32(c, 0u);
        }

        if (m_ld16(m, x19 + 0xeau) != 0u) {
            s8 = s8 * m_ldf32(m, x19 + 0xf8u);
            uint32_t w20 = 0u;
            do {
                v_set_f32_zero_hi(c, 0u, s8);
                c->x[0] = (uint64_t)x19;
                c->x[1] = (uint64_t)w20;
                t47_call(c, 0x02b8a8b0ull, 0x02b89124ull);
                w20++;
            } while (w20 < m_ld16(m, x19 + 0xeau));
        }

        c->x[0] = (uint64_t)x19;
        t47_call(c, 0x02b8a060ull, 0x02b8913cull);

        c->x[0] = m_ld64(m, x19 + 0x120u);
        t47_call_hle(c, hle_game_02b8c910, 0x02b8c910ull, 0x02b89144ull);
        if ((c->x[0] & 1ull) == 0ull) {
            float pitch = m_ldf32(m, m_ldp32(m, x19 + 0xd8u) + 0x20u);
            uint32_t p1e8 = m_ldp32(m, x19 + 0x1e8u);
            if (p1e8 != 0u) {
                pitch = pitch * m_ldf32(m, p1e8 + 0x10u);
            }
            v_set_f32_zero_hi(c, 0u, pitch);
            c->x[0] = m_ld64(m, m_ldp32(m, x19 + 0x120u) + 8u);
            t47_call_hle(c, hle_game_02ba17b0, 0x02ba17b0ull, 0x02b8916cull);
        }

        uint32_t w20_200 = m_ld32(m, x19 + 0x200u);
        uint32_t guard_va = m_ldp32(m, 0x04312c70u);
        if (__builtin_expect((m_ld8(m, guard_va) & 1u) == 0u, 0)) {
            c->x[0] = (uint64_t)guard_va;
            t47_call(c, 0x0320e3e0ull, 0x02b892a0ull);
            if ((uint32_t)c->x[0] != 0u) {
                c->x[0] = m_ld64(m, 0x04312c78u);
                t47_call(c, 0x02626aa0ull, 0x02b892b0ull);
                c->x[0] = (uint64_t)guard_va;
                t47_call(c, 0x0320e3f0ull, 0x02b892bcull);
            }
        }

        uint32_t arr_obj = m_ldp32(m, 0x04312c78u);
        int32_t n9 = (int32_t)m_ld32(m, arr_obj);
        int32_t found = -1;
        if (n9 >= 1) {
            uint32_t p11 = m_ldp32(m, arr_obj + 8u);
            for (int32_t i = 0; i < n9; i++) {
                if (m_ld32(m, p11 + (uint32_t)(i << 2)) == 0u) {
                    found = i;
                    break;
                }
            }
        }

        c->x[0] = (uint64_t)x19;
        if (w20_200 == (uint32_t)found) {
            t47_call(c, 0x02b8a380ull, 0x02b891c4ull);
            c->x[0] = (uint64_t)x19;
            t47_call(c, 0x02b8a470ull, 0x02b891ccull);
        } else {
            t47_call(c, 0x02b8a640ull, 0x02b891ecull);
        }
    }

    if ((m_ld8(m, x19 + 0x14u) & 8u) != 0u) {
        int32_t prev20 = (int32_t)m_ld32(m, x19 + 0x20u);
        c->x[0] = m_ld64(m, x19 + 0x120u);
        t47_call(c, 0x02b8cfb0ull, 0x02b89200ull);
        int32_t cur20 = (int32_t)(uint32_t)c->x[0];
        m_st32(m, x19 + 0x20u, (uint32_t)cur20);
        if (cur20 >= 0 && cur20 < prev20) {
            m_st32(m, x19 + 0x24u, m_ld32(m, x19 + 0x24u) + 1u);
        }
    }

    uint32_t p1f8 = m_ldp32(m, x19 + 0x1f8u);
    if (p1f8 != 0u) {
        c->x[0] = (uint64_t)p1f8;
        c->x[1] = (uint64_t)m_ld32(m, x19 + 0x20u);
        c->x[2] = (uint64_t)m_ld32(m, x19 + 0x24u);
        t47_call(c, 0x02b85d80ull, 0x02b8922cull);
    }

    float gain = m_ldf32(m, x19 + 0xf4u) * m_ldf32(m, x19 + 0xfcu);
    uint64_t x20_v = m_ld64(m, m_ldp32(m, x19 + 0x120u) + 8u);
    uint32_t p1e8_2 = m_ldp32(m, x19 + 0x1e8u);
    if (p1e8_2 != 0u) {
        gain = gain * m_ldf32(m, p1e8_2 + 0x18u);
    } else {
        uint32_t p118 = m_ldp32(m, x19 + 0x118u);
        if (p118 != 0u) {
            uint64_t fn48 = m_ld64(m, m_ldp32(m, p118) + 0x48u);
            c->x[0] = (uint64_t)p118;
            t47_call(c, fn48, 0x02b89264ull);
            gain = gain * v_get_f32(c, 0u);
        }
    }

    c->x[0] = x20_v;
    v_set_f32_zero_hi(c, 0u, gain);
    c->sp = saved_sp;
    t47_tail_hle(c, hle_game_02ba1a20, 0x02ba1a20ull);
}

// 2.10: 0x02b9fe30 (18 insns): aal::BusBitset::test
ACNH_HOT void hle_game_02b9fe30(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x1  = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    uint64_t fn48 = m_ld64(m, m_ldp32(m, x1) + 0x48u);
    c->x[0] = (uint64_t)x1;
    t47_call(c, fn48, 0x02b9fe50ull);

    uint32_t bit = (uint32_t)c->x[0];
    uint32_t word_idx = (bit >> 5) & 0x7ffu;
    uint32_t word = m_ld32(m, x19 + (word_idx << 2) + 0x10u);
    uint32_t mask = 1u << (bit & 31u);
    c->x[0] = ((word & mask) != 0u) ? 1ull : 0ull;
    c->sp = saved_sp;
}

// 2.11: 0x02c56a80 (4 insns): aal::Handle::getVtable20
ACNH_HOT void hle_game_02c56a80(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t p18 = m_ld64(m, (uint32_t)c->x[0] + 0x18u);
    uint64_t fn20 = m_ld64(m, m_ldp32(m, (uint32_t)p18) + 0x20u);
    c->x[0] = p18;
    t47_tailcall(c, fn20);
}

// 2.12: 0x02c4a900 (76 insns): aal::Emitter::calc
ACNH_HOT void hle_game_02c4a900(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;

    uint32_t w8 = m_ld32(m, x19 + 8u);
    if ((w8 & 0x40u) != 0u) {
        if ((w8 & 0x10u) == 0u) {
            c->x[0] = (uint64_t)x19;
            c->x[1] = m_ld64(m, x19 + 0x30u);
            t47_call(c, 0x02c4a5c0ull, 0x02c4a930ull);
            w8 = m_ld32(m, x19 + 8u);
        }
        m_st32(m, x19 + 8u, w8 & ~0x40u);
    }

    uint64_t fn30 = m_ld64(m, m_ldp32(m, x19) + 0x30u);
    c->x[0] = (uint64_t)x19;
    t47_call(c, fn30, 0x02c4a94cull);

    uint32_t w21 = 1u;
    uint32_t p58 = m_ldp32(m, x19 + 0x58u);
    if (p58 != 0u) {
        uint64_t fn28 = m_ld64(m, m_ldp32(m, p58) + 0x28u);
        c->x[0] = (uint64_t)p58;
        t47_call(c, fn28, 0x02c4a960ull);
        if ((c->x[0] & 1ull) != 0ull) {
            uint32_t p58b = m_ldp32(m, x19 + 0x58u);
            m_st64(m, x19 + 0x58u, 0ull);
            uint64_t fn18 = m_ld64(m, m_ldp32(m, p58b) + 0x18u);
            c->x[0] = (uint64_t)p58b;
            t47_call(c, fn18, 0x02c4a978ull);
        } else {
            w21 = 0u;
        }
    }

    uint32_t cnt88 = m_ld32(m, x19 + 0x88u);
    uint32_t w8_res;
    if (cnt88 == 0u) {
        w8_res = 1u;
    } else {
        uint32_t head = x19 + 0x78u;
        uint32_t node = m_ldp32(m, x19 + 0x80u);
        if (node != head) {
            uint32_t off = m_ld32(m, x19 + 0x8cu);
            uint32_t sentinel = head - off;
            uint32_t x20 = node - off;
            do {
                uint32_t next_node = m_ldp32(m, node + 8u);
                uint64_t fn10 = m_ld64(m, m_ldp32(m, x20) + 0x10u);
                c->x[0] = (uint64_t)x20;
                t47_call(c, fn10, 0x02c4a9bcull);
                if ((uint32_t)c->x[0] != 0u) {
                    uint32_t cur_off = m_ld32(m, x19 + 0x8cu);
                    c->x[0] = (uint64_t)(x20 + cur_off);
                    t47_call_hle(c, hle_game_02967c60, 0x02967c60ull, 0x02c4a9ccull);
                    m_st32(m, x19 + 0x88u, m_ld32(m, x19 + 0x88u) - 1u);

                    c->x[0] = m_ld64(m, m_ldp32(m, x19 + 0x28u) + 0x30u);
                    t47_call_hle(c, hle_game_02c56a80, 0x02c56a80ull, 0x02c4a9e4ull);
                    c->x[1] = (uint64_t)x20;
                    t47_call(c, 0x02c50640ull, 0x02c4a9ecull);
                }
                node = next_node;
                x20 = node - off;
            } while (x20 != sentinel);
            cnt88 = m_ld32(m, x19 + 0x88u);
        }
        w8_res = (cnt88 == 0u) ? 1u : 0u;
    }

    c->x[0] = (uint64_t)(w21 & w8_res);
    c->sp = saved_sp;
}

// 2.13: 0x02c4b3e0 (156 insns): aal::EmitterVoice::step
ACNH_HOT void hle_game_02c4b3e0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;

    uint32_t p18 = m_ldp32(m, x19 + 0x18u);
    uint32_t x21;

    if (p18 == 0u) {
        float s0_2c = m_ldf32(m, x19 + 0x2cu);
        if (s0_2c < 0.0f) {
            c->x[0] = 1ull;
            c->sp = saved_sp;
            return;
        }
        x21 = m_ldp32(m, m_ldp32(m, x19 + 0x10u) + 0x28u);
        // fcmp s0, #0.0; b.lt #0x2c4b4cc -> NaN enters b.lt with w0=0 (!= 1) -> returns 0!
        if (!(s0_2c >= 0.0f)) {
            c->x[0] = 0ull;
            c->sp = saved_sp;
            return;
        }
    } else {
        x21 = m_ldp32(m, m_ldp32(m, x19 + 0x10u) + 0x28u);
        uint64_t fn38 = m_ld64(m, m_ldp32(m, p18) + 0x38u);
        c->x[0] = (uint64_t)p18;
        t47_call(c, fn38, 0x02c4b414ull);

        if ((c->x[0] & 1ull) != 0ull) {
            uint32_t x20 = m_ldp32(m, x19 + 0x10u);
            uint32_t x22 = m_ldp32(m, x19 + 0x18u);
            c->x[0] = (uint64_t)(x22 + m_ld32(m, x20 + 0x74u));
            t47_call_hle(c, hle_game_02967c60, 0x02967c60ull, 0x02c4b428ull);
            m_st32(m, x20 + 0x70u, m_ld32(m, x20 + 0x70u) - 1u);

            c->x[0] = (uint64_t)(x20 + 0x78u);
            c->x[1] = (uint64_t)(x22 + m_ld32(m, x20 + 0x8cu));
            t47_call_hle(c, hle_game_02967c40, 0x02967c40ull, 0x02c4b444ull);
            m_st32(m, x20 + 0x88u, m_ld32(m, x20 + 0x88u) + 1u);

            uint32_t pa = m_ldp32(m, x19 + 0x18u);
            c->x[0] = (uint64_t)pa;
            c->x[1] = 0ull;
            t47_call(c, m_ld64(m, m_ldp32(m, pa) + 0x30u), 0x02c4b464ull);

            uint32_t pb = m_ldp32(m, x19 + 0x18u);
            c->x[0] = (uint64_t)pb;
            t47_call(c, m_ld64(m, m_ldp32(m, pb) + 0x40u), 0x02c4b474ull);

            m_st64(m, x19 + 0x18u, 0ull);
            c->x[0] = m_ld64(m, x21 + 0x30u);
            t47_call_hle(c, hle_game_02c56a80, 0x02c56a80ull, 0x02c4b480ull);
            uint32_t mgr = (uint32_t)c->x[0];
            c->x[0] = (uint64_t)mgr;
            c->x[1] = m_ld64(m, x19 + 0x10u);
            t47_call(c, m_ld64(m, m_ldp32(m, mgr) + 0x30u), 0x02c4b490ull);
            m_st64(m, x19 + 0x18u, c->x[0]);

            c->x[0] = (uint64_t)x19;
            t47_call(c, m_ld64(m, m_ldp32(m, x19) + 0x20u), 0x02c4b4a4ull);
            if ((c->x[0] & 1ull) == 0ull) {
                goto cleanup_ret1;
            }
        }

        uint32_t pc_obj = m_ldp32(m, x19 + 0x18u);
        c->x[0] = (uint64_t)pc_obj;
        t47_call(c, m_ld64(m, m_ldp32(m, pc_obj) + 0x10u), 0x02c4b4b8ull);
        uint32_t st = (uint32_t)c->x[0];
        if (st == 2u) {
            goto cleanup_ret1;
        }
        float s0_2c = m_ldf32(m, x19 + 0x2cu);
        if (!(s0_2c >= 0.0f)) {
            if (st != 1u) {
                c->x[0] = 0ull;
                c->sp = saved_sp;
                return;
            }
            goto step_counter;
        }
    }

    // Timer decrement path (0x02c4b4f8)
    {
        float s8 = m_ldf32(m, m_ldp32(m, x19 + 0x10u) + 0x90u);
        c->x[0] = m_ld64(m, x21 + 0x30u);
        t47_call_hle(c, hle_game_02c56a80, 0x02c56a80ull, 0x02c4b508ull);
        float dt = s8 * m_ldf32(m, (uint32_t)c->x[0] + 0x88u);
        float rem = m_ldf32(m, x19 + 0x30u) - dt;
        m_stf32(m, x19 + 0x30u, rem);
        // fcmp s0, #0.0; b.hi #0x2c4b638 -> taken iff !(rem <= 0.0f)
        if (!(rem <= 0.0f)) {
            c->x[0] = 0ull;
            c->sp = saved_sp;
            return;
        }

        uint32_t x20 = m_ldp32(m, x19 + 0x18u);
        if (x20 != 0u) {
            uint32_t x22 = m_ldp32(m, x19 + 0x10u);
            c->x[0] = (uint64_t)(x20 + m_ld32(m, x22 + 0x74u));
            t47_call_hle(c, hle_game_02967c60, 0x02967c60ull, 0x02c4b53cull);
            m_st32(m, x22 + 0x70u, m_ld32(m, x22 + 0x70u) - 1u);

            c->x[0] = (uint64_t)(x22 + 0x78u);
            c->x[1] = (uint64_t)(x20 + m_ld32(m, x22 + 0x8cu));
            t47_call_hle(c, hle_game_02967c40, 0x02967c40ull, 0x02c4b558ull);
            m_st32(m, x22 + 0x88u, m_ld32(m, x22 + 0x88u) + 1u);

            uint32_t pd = m_ldp32(m, x19 + 0x18u);
            c->x[0] = (uint64_t)pd;
            t47_call(c, m_ld64(m, m_ldp32(m, pd) + 0x40u), 0x02c4b574ull);

            uint32_t w2c = m_ld32(m, x19 + 0x2cu);
            m_st64(m, x19 + 0x18u, 0ull);
            m_st32(m, x19 + 0x30u, w2c);
        }
    }

step_counter:;
    int32_t w8_28 = (int32_t)m_ld32(m, x19 + 0x28u);
    if (w8_28 >= 1) {
        w8_28--;
        m_st32(m, x19 + 0x28u, (uint32_t)w8_28);
    }
    if (w8_28 == 0) {
        goto cleanup_ret1;
    }

    if (m_ldp32(m, x19 + 0x18u) == 0u) {
        c->x[0] = m_ld64(m, x21 + 0x30u);
        t47_call_hle(c, hle_game_02c56a80, 0x02c56a80ull, 0x02c4b5a8ull);
        uint32_t mgr = (uint32_t)c->x[0];
        c->x[0] = (uint64_t)mgr;
        c->x[1] = m_ld64(m, x19 + 0x10u);
        t47_call(c, m_ld64(m, m_ldp32(m, mgr) + 0x30u), 0x02c4b5b8ull);
        m_st64(m, x19 + 0x18u, c->x[0]);
    }

    c->x[0] = (uint64_t)x19;
    t47_call(c, m_ld64(m, m_ldp32(m, x19) + 0x20u), 0x02c4b5ccull);
    if ((c->x[0] & 1ull) != 0ull) {
        uint32_t pe = m_ldp32(m, x19 + 0x18u);
        c->x[0] = (uint64_t)pe;
        t47_call(c, m_ld64(m, m_ldp32(m, pe) + 0x10u), 0x02c4b5e0ull);
        if ((uint32_t)((uint32_t)c->x[0] - 1u) > 1u) {
            c->x[0] = 0ull;
            c->sp = saved_sp;
            return;
        }
    }

cleanup_ret1:;
    uint32_t pf = m_ldp32(m, x19 + 0x18u);
    if (pf != 0u) {
        uint32_t x20 = m_ldp32(m, x19 + 0x10u);
        c->x[0] = (uint64_t)(pf + m_ld32(m, x20 + 0x74u));
        t47_call_hle(c, hle_game_02967c60, 0x02967c60ull, 0x02c4b604ull);
        m_st32(m, x20 + 0x70u, m_ld32(m, x20 + 0x70u) - 1u);

        uint32_t pg = m_ldp32(m, x19 + 0x18u);
        m_st64(m, x19 + 0x18u, 0ull);
        c->x[0] = m_ld64(m, x21 + 0x30u);
        t47_call_hle(c, hle_game_02c56a80, 0x02c56a80ull, 0x02c4b620ull);
        c->x[1] = (uint64_t)pg;
        t47_call(c, 0x02c50640ull, 0x02c4b628ull);
    }
    m_st32(m, x19 + 0x2cu, 0xbf800000u);
    c->x[0] = 1ull;
    c->sp = saved_sp;
}

// ============================================================================
// Group 3 — 0x02155650 Scene Visitor Chain (5 PCs)
// ============================================================================

// 3.1: 0x02154c20 (22 insns): State reset + vtable[+0x1e0]
ACNH_HOT void hle_game_02154c20(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    uint32_t w1 = m_ld32(m, x19 + 0x1f0u);
    if (w1 == 0xffffffffu) {
        w1 = m_ld32(m, x19 + 0x1f4u);
    }
    if (w1 != 0xffffffffu) {
        c->x[0] = (uint64_t)(x19 + 0x1a8u);
        c->x[1] = (uint64_t)w1;
        t47_call_hle(c, hle_game_02f067b0, 0x02f067b0ull, 0x02154c50ull);
        m_st64(m, x19 + 0x1f0u, 0xffffffffffffffffull);
    }

    uint64_t fn1e0 = m_ld64(m, m_ldp32(m, x19) + 0x1e0u);
    c->x[0] = (uint64_t)x19;
    t47_call(c, fn1e0, 0x02154c68ull);
    m_st8(m, x19 + 0x201u, 0u);
    c->sp = saved_sp;
}

// 3.2: 0x0267ead0 (39 insns): Recursive locked scene node visitor
ACNH_HOT void hle_game_0267ead0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x21 = (uint32_t)c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;

    uint64_t fn0 = m_ld64(m, m_ldp32(m, x19));
    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)x20;
    t47_call(c, fn0, 0x0267eb04ull);

    uint32_t lock_va = x20 + 0x168u;
    c->x[0] = (uint64_t)lock_va;
    t47_call_hle(c, hle_game_029a25a0, 0x029a25a0ull, 0x0267eb10ull);

    uint32_t head = x21 + 0x50u;
    uint32_t first = m_ldp32(m, x21 + 0x58u);
    if (first != head) {
        uint32_t off = m_ld32(m, x21 + 0x64u);
        uint32_t sentinel = head - off;
        uint32_t cur = first - off;
        do {
            c->x[0] = (uint64_t)cur;
            c->x[1] = (uint64_t)cur;
            c->x[2] = (uint64_t)x19;
            t47_call_hle(c, hle_game_0267ead0, 0x0267ead0ull, 0x0267eb40ull);
            cur = m_ldp32(m, cur + off + 8u) - off;
        } while (cur != sentinel);
    }

    c->x[0] = (uint64_t)lock_va;
    c->sp = saved_sp;
    t47_tail_hle(c, hle_game_029a25c0, 0x029a25c0ull);
}

// 3.3: 0x026801e0 (33 insns): Locked group list visitor -> 0x0267ead0
ACNH_HOT void hle_game_026801e0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0] + 0xd0u;
    uint32_t x21 = (uint32_t)c->x[1];
    uint64_t x19 = c->x[2];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;

    c->x[0] = (uint64_t)x20;
    t47_call_hle(c, hle_game_029a25a0, 0x029a25a0ull, 0x02680208ull);

    uint32_t head = x21 + 0x40u;
    uint32_t first = m_ldp32(m, x21 + 0x48u);
    if (first != head) {
        uint32_t off = m_ld32(m, x21 + 0x54u);
        uint32_t sentinel = head - off;
        uint32_t cur = first - off;
        do {
            c->x[0] = (uint64_t)cur;
            c->x[1] = (uint64_t)cur;
            c->x[2] = x19;
            t47_call_hle(c, hle_game_0267ead0, 0x0267ead0ull, 0x02680238ull);
            cur = m_ldp32(m, cur + off + 8u) - off;
        } while (cur != sentinel);
    }

    c->x[0] = (uint64_t)x20;
    c->sp = saved_sp;
    t47_tail_hle(c, hle_game_029a25c0, 0x029a25c0ull);
}

// 3.4: 0x02681430 (32 insns): Locked root list visitor -> 0x026801e0
ACNH_HOT void hle_game_02681430(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint64_t x19 = c->x[1];
    uint32_t x20 = x21 + 0x520u;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;

    c->x[0] = (uint64_t)x20;
    t47_call_hle(c, hle_game_029a25a0, 0x029a25a0ull, 0x02681458ull);

    uint32_t head = x21 + 0x4f0u;
    uint32_t first = m_ldp32(m, head);
    if (first != head) {
        uint32_t off = m_ld32(m, x21 + 0x504u);
        uint32_t sentinel = head - off;
        uint32_t cur = first - off;
        do {
            c->x[0] = (uint64_t)cur;
            c->x[1] = (uint64_t)cur;
            c->x[2] = x19;
            t47_call_hle(c, hle_game_026801e0, 0x026801e0ull, 0x02681488ull);
            cur = m_ldp32(m, cur + off) - off;
        } while (cur != sentinel);
    }

    c->x[0] = (uint64_t)x20;
    c->sp = saved_sp;
    t47_tail_hle(c, hle_game_029a25c0, 0x029a25c0ull);
}

// 3.5: 0x02155470 (18 insns): Dispatch 0x02155650 visitor via 0x02681430 + 0x02541d60
ACNH_HOT void hle_game_02155470(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x20ull);
    c->sp = (uint64_t)sp;

    m_st64(m, sp + 8u, 0x040fd128ull);
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3fa0u));
    c->x[1] = (uint64_t)(sp + 8u);
    t47_call_hle(c, hle_game_02681430, 0x02681430ull, 0x0215549cull);

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d07c0u));
    t47_call(c, 0x02541d60ull, 0x021554acull);

    c->sp = saved_sp;
}

// ============================================================================
// Group 4 — 0x01055e20 Real COLD Callee Chain (4 PCs)
// ============================================================================

// 4.1: 0x031ed6c0 (3 insns, pure leaf): Task flag bit 1 test
ACNH_HOT void hle_game_031ed6c0(Cpu *c) {
    c->x[0] = (uint64_t)((m_ld8(c->mem, (uint32_t)c->x[0] + 8u) >> 1) & 1u);
}

// 4.2: 0x010c6980 (17 insns): TaskHandle::isActiveOrFlagged
ACNH_HOT void hle_game_010c6980(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    c->x[0] = (uint64_t)(x19 + 0x10u);
    t47_call_hle(c, hle_game_031ed6c0, 0x031ed6c0ull, 0x010c6998ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = 1ull;
    } else {
        c->x[0] = (m_ld8(m, x19 + 8u) != 0u) ? 1ull : 0ull;
    }
    c->sp = saved_sp;
}

// 4.3: 0x010c7c00 (26 insns): TaskMgr::releaseTask
ACNH_HOT void hle_game_010c7c00(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t x20 = x19 + 0x110u;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    c->x[0] = (uint64_t)x20;
    t47_call_hle(c, hle_game_010c6980, 0x010c6980ull, 0x010c7c24ull);
    if ((c->x[0] & 1ull) != 0ull) {
        int32_t idx = (int32_t)m_ld32(m, x19 + 0x108u);
        uint32_t cnt = m_ld32(m, x21 + 8u);
        uint64_t elem = 0ull;
        if (cnt > (uint32_t)idx) {
            elem = m_ld64(m, m_ldp32(m, x21 + 0x10u) + (uint32_t)((int64_t)idx * 8ll));
        }
        c->x[0] = elem;
        c->x[1] = (uint64_t)x20;
        t47_call(c, 0x010c9c30ull, 0x010c7c50ull);
    }

    m_st8(m, x19 + 0x15au, 1u);
    c->sp = saved_sp;
}

// 4.4: 0x010c6870 (46 insns): AsyncTaskSlot::pollAndCleanup
ACNH_HOT void hle_game_010c6870(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = x19 + 0x10u;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    c->x[0] = (uint64_t)x20;
    t47_call_hle(c, hle_game_031ed6c0, 0x031ed6c0ull, 0x010c688cull);
    bool done = false;
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)x20;
        t47_call(c, 0x031ed3c0ull, 0x010c6898ull);
        if ((c->x[0] & 1ull) != 0ull) {
            done = true;
        }
    }

    if (!done) {
        if (m_ld8(m, x19 + 8u) != 0u) {
            done = true;
        } else {
            uint32_t p0 = m_ldp32(m, x19);
            if (p0 != 0u && m_ld8(m, p0 + 0x159u) != 0u) {
                done = true;
            }
        }
    }

    if (!done) {
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }

    if (m_ldp32(m, x19) != 0u) {
        c->x[0] = (uint64_t)x20;
        c->x[1] = 0ull;
        t47_call(c, 0x031ed810ull, 0x010c68b8ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)x20;
            t47_call(c, 0x031ee010ull, 0x010c68c4ull);
            if ((c->x[0] & 1ull) != 0ull) {
                m_st8(m, x19 + 8u, 1u);
            }
        }

        c->x[0] = m_ld64(m, m_ldp32(m, 0x042d05f8u));
        c->x[1] = m_ld64(m, x19);
        t47_call_hle(c, hle_game_010c7c00, 0x010c7c00ull, 0x010c68e4ull);
        m_st64(m, x19, 0ull);
    }

    c->x[0] = 1ull;
    c->sp = saved_sp;
}

// ============================================================================
// Group 5 — `grp` Player P2/P3 Un-HLE'd Callees (15 PCs)
// ============================================================================

// 5.1: 0x010b2ed0 (53 insns): Wind-OBB shape-type array singleton getter
ACNH_HOT void hle_game_010b2ed0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t g1 = m_ldp32(m, 0x042d4b10u);
    if (__builtin_expect((m_ld8(m, g1) & 1u) != 0u, 1)) {
        c->x[0] = m_ld64(m, 0x042d4b18u);
        return;
    }

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;
    c->x[0] = (uint64_t)g1;
    t47_call(c, 0x0320e3e0ull, 0x010b2f0cull);
    if ((uint32_t)c->x[0] != 0u) {
        uint32_t x20 = m_ldp32(m, 0x042d4b18u);
        m_st32(m, x20, 0u);
        m_st64(m, x20 + 8u, 0ull);

        t47_call(c, 0x0298b8f0ull, 0x010b2f24ull);
        uint64_t x19 = c->x[0];
        t47_call_hle(c, hle_game_029a25a0, 0x029a25a0ull, 0x010b2f2cull);

        if (m_ld64(m, x20 + 8u) == 0ull) {
            uint32_t g2 = m_ldp32(m, 0x042d4b20u);
            if ((m_ld8(m, g2) & 1u) == 0u) {
                c->x[0] = (uint64_t)g2;
                t47_call(c, 0x0320e3e0ull, 0x010b2f7cull);
                if ((uint32_t)c->x[0] != 0u) {
                    m_st64(m, m_ldp32(m, 0x042d4b28u), 0x0000000900000005ull);
                    c->x[0] = (uint64_t)g2;
                    t47_call(c, 0x0320e3f0ull, 0x010b2fa0ull);
                }
            }
            m_st32(m, x20, 2u);
            m_st64(m, x20 + 8u, m_ld64(m, 0x042d4b28u));
        }

        c->x[0] = x19;
        t47_call_hle(c, hle_game_029a25c0, 0x029a25c0ull, 0x010b2f60ull);
        c->x[0] = (uint64_t)g1;
        t47_call(c, 0x0320e3f0ull, 0x010b2f6cull);
    }

    c->x[0] = m_ld64(m, 0x042d4b18u);
    c->sp = saved_sp;
}

// 5.2: 0x010b2d70 (88 insns): Wind-OBB collision test (called from t12_sys.c:9937)
ACNH_HOT void hle_game_010b2d70(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t x20 = (uint32_t)c->x[2];
    uint32_t x21 = (uint32_t)c->x[3];
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp;

    uint32_t p18 = m_ldp32(m, x21 + 0x18u);
    c->x[0] = (uint64_t)p18;
    t47_call(c, m_ld64(m, m_ldp32(m, p18) + 0x20u), 0x010b2da0ull);

    uint32_t shape = (uint32_t)c->x[0];
    c->x[0] = (uint64_t)shape;
    t47_call(c, m_ld64(m, m_ldp32(m, shape)), 0x010b2dacull);
    uint32_t w22 = (uint32_t)c->x[0];

    t47_call_hle(c, hle_game_010b2ed0, 0x010b2ed0ull, 0x010b2db4ull);
    uint32_t tbl1 = (uint32_t)c->x[0];
    int32_t n9 = (int32_t)m_ld32(m, tbl1);
    uint32_t found = 0u;
    if (n9 >= 1) {
        uint32_t arr = m_ldp32(m, tbl1 + 8u);
        for (int32_t i = 0; i < n9; i++) {
            if (m_ld32(m, arr + (uint32_t)(i << 2)) == w22) {
                found = ((uint32_t)i != 0xffffffffu) ? (uint32_t)i : 0u;
                break;
            }
        }
    }

    t47_call_hle(c, hle_game_010b2ed0, 0x010b2ed0ull, 0x010b2df8ull);
    uint32_t tbl2 = (uint32_t)c->x[0];
    uint32_t n9_2 = m_ld32(m, tbl2);
    uint32_t arr2 = m_ldp32(m, tbl2 + 8u);
    uint32_t idx2 = (n9_2 > found) ? found : 0u;
    uint32_t kind = m_ld32(m, arr2 + (idx2 << 2));

    if (kind == 9u) {
        uint32_t p18_2 = m_ldp32(m, x21 + 0x18u);
        c->x[0] = (uint64_t)p18_2;
        t47_call(c, m_ld64(m, m_ldp32(m, p18_2) + 0x20u), 0x010b2e98ull);
        c->x[1] = c->x[0];
        c->x[0] = (uint64_t)x20;
        c->x[2] = (uint64_t)x19;
        c->sp = saved_sp;
        t47_tailcall(c, 0x02efa240ull);
        return;
    }

    if (kind == 5u) {
        uint32_t p18_2 = m_ldp32(m, x21 + 0x18u);
        c->x[0] = (uint64_t)p18_2;
        t47_call(c, m_ld64(m, m_ldp32(m, p18_2) + 0x20u), 0x010b2e30ull);
        c->x[1] = (uint64_t)x20;
        c->x[2] = (uint64_t)x19;
        t47_call(c, 0x02ef9f90ull, 0x010b2e3cull);

        uint32_t res = (uint32_t)(c->x[0] & 1ull);
        float s2 = m_ldf32(m, x19);
        float s3 = m_ldf32(m, x19 + 4u);
        float s0 = m_ldf32(m, x19 + 8u);
        float s1 = m_ldf32(m, x19 + 0xcu);
        float s4 = m_ldf32(m, x19 + 0x10u);
        float s5 = m_ldf32(m, x19 + 0x14u);
        float s6 = m_ldf32(m, x19 + 0x18u);

        m_stf32(m, x19,        arm_fneg_f32(s2));
        m_stf32(m, x19 + 4u,   arm_fneg_f32(s3));
        m_stf32(m, x19 + 8u,   arm_fneg_f32(s0));
        m_stf32(m, x19 + 0x10u, (s1 * s2) + s4);
        m_stf32(m, x19 + 0x14u, (s1 * s3) + s5);
        m_stf32(m, x19 + 0x18u, (s1 * s0) + s6);

        c->x[0] = (uint64_t)res;
        c->sp = saved_sp;
        return;
    }

    c->x[0] = 0ull;
    c->sp = saved_sp;
}

#ifndef GAME_HOT_HLE_STANDALONE
#ifdef __WIIU__
#include <coreinit/core.h>
static inline uint32_t t47_core_idx(const Cpu *c) {
    (void)c;
    return (uint32_t)OSGetCoreId() & 3u;
}
#else
static inline uint32_t t47_core_idx(const Cpu *c) {
    return (uint32_t)(((uintptr_t)c >> 8) & 3u);
}
#endif

__attribute__((weak)) uint32_t acnh_perf_get_frame_count32(void) {
    return 0u;
}
__attribute__((weak)) uint32_t acnh_perf_cpu_gov_level(void) {
    return 0u;
}
__attribute__((weak)) bool acnh_perf_dense_island_active(void) {
    return false;
}
__attribute__((weak)) bool acnh_perf_is_cam_cut_cooldown(void) {
    return false;
}

typedef struct T47PlayerObsCache {
    uint32_t frame;
    uint32_t x19;
    uint32_t field_mgr;
    uint32_t cam_ang;
    uint32_t pos_x;
    uint32_t pos_y;
    uint32_t pos_z;
    uint32_t yaw;
    uint32_t act_state;
    uint32_t sub_150;
    uint32_t pa0_cnt;
    uint32_t stick0;
    uint32_t stick1;
    uint32_t stick2;
    uint32_t inp0;
    uint32_t inp1;
    uint32_t inp2;
    uint16_t u580;
    uint8_t  cb0;
    uint8_t  res;
} T47PlayerObsCache;

static T47PlayerObsCache s_t47_player_obs_cache[4][4];
#endif

// 5.3: 0x01e16570 (154 insns): Player P2/P3 ledge/step/water check
ACNH_HOT void hle_game_01e16570(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w21 = (uint32_t)c->x[1];
    uint32_t w20 = (uint32_t)c->x[2];

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave M G4: Cache Player landing-obstacle probe when bit-exact stationary (vel == 0),
    // invalidating immediately on any move/yaw/stick/action/contact/camera/stage change (4f TTL).
    T47PlayerObsCache *obs_ce = &s_t47_player_obs_cache[t47_core_idx(c)][(w21 & 1u) | ((w20 & 1u) << 1)];
    uint32_t obs_frame = acnh_perf_get_frame_count32();
    int      obs_can_cache = 0;
    uint32_t obs_field_mgr = 0u, obs_cam_ang = 0u;
    uint32_t obs_px = 0u, obs_py = 0u, obs_pz = 0u, obs_yaw = 0u;
    uint32_t obs_act = 0u, obs_sub150 = 0u, obs_pa0_cnt = 0u;
    uint32_t obs_s0 = 0u, obs_s1 = 0u, obs_s2 = 0u;
    uint32_t obs_i0 = 0u, obs_i1 = 0u, obs_i2 = 0u;
    uint16_t obs_u580 = 0u;
    uint8_t  obs_cb0 = 0u;

    if (obs_frame != 0u && x19 >= 0x03200000u) {
        uint32_t xf = m_ldp32(m, x19 + 0x68u);
        if (xf >= 0x03200000u) {
            obs_px = m_ld32(m, xf + 0x278u);
            obs_py = m_ld32(m, xf + 0x27cu);
            obs_pz = m_ld32(m, xf + 0x280u);
            if (obs_px == m_ld32(m, xf + 0x284u) &&
                obs_py == m_ld32(m, xf + 0x288u) &&
                obs_pz == m_ld32(m, xf + 0x28cu) &&
                m_ldf32(m, xf + 0x290u) == 0.0f &&
                m_ldf32(m, xf + 0x294u) == 0.0f &&
                m_ldf32(m, xf + 0x298u) == 0.0f &&
                m_ldf32(m, xf + 0x2e0u) == 0.0f) {
                uint32_t fld_p = m_ldp32(m, 0x042d0de8u);
                uint32_t cam_p = m_ldp32(m, 0x042d6180u);
                obs_field_mgr = (fld_p >= 0x03200000u) ? m_ldp32(m, fld_p) : 0u;
                obs_cam_ang   = (cam_p >= 0x03200000u) ? m_ld32(m, cam_p) : 0u;
                obs_yaw       = m_ld32(m, xf + 0x2b4u);
                obs_act       = m_ld32(m, x19 + 0x2f8u);
                obs_sub150    = m_ld32(m, x19 + 0x150u);
                obs_u580      = m_ld16(m, x19 + 0x580u);
                obs_cb0       = m_ld8(m, x19 + 0xcb0u);
                uint32_t p_a0 = m_ldp32(m, x19 + 0xa0u);
                obs_pa0_cnt   = (p_a0 >= 0x03200000u) ? m_ld32(m, p_a0 + 0x2ef4u) : 0u;
                uint32_t sp_va = (obs_cb0 == 0u) ? m_ldp32(m, 0x042fbb78u) : (x19 + 0xc54u);
                if (sp_va >= 0x03200000u) {
                    obs_s0 = m_ld32(m, sp_va + 0u);
                    obs_s1 = m_ld32(m, sp_va + 4u);
                    obs_s2 = m_ld32(m, sp_va + 8u);
                }
                obs_i0 = m_ld32(m, x19 + 0xc30u);
                obs_i1 = m_ld32(m, x19 + 0xc34u);
                obs_i2 = m_ld32(m, x19 + 0xc38u);
                obs_can_cache = 1;

                if (obs_ce->frame != 0u &&
                    (obs_frame - obs_ce->frame) < 4u &&
                    obs_ce->x19 == x19 &&
                    obs_ce->field_mgr == obs_field_mgr &&
                    obs_ce->cam_ang == obs_cam_ang &&
                    obs_ce->pos_x == obs_px &&
                    obs_ce->pos_y == obs_py &&
                    obs_ce->pos_z == obs_pz &&
                    obs_ce->yaw == obs_yaw &&
                    obs_ce->act_state == obs_act &&
                    obs_ce->sub_150 == obs_sub150 &&
                    obs_ce->pa0_cnt == obs_pa0_cnt &&
                    obs_ce->u580 == obs_u580 &&
                    obs_ce->cb0 == obs_cb0 &&
                    obs_ce->stick0 == obs_s0 &&
                    obs_ce->stick1 == obs_s1 &&
                    obs_ce->stick2 == obs_s2 &&
                    obs_ce->inp0 == obs_i0 &&
                    obs_ce->inp1 == obs_i1 &&
                    obs_ce->inp2 == obs_i2) {
                    c->x[0] = (uint64_t)obs_ce->res;
                    return;
                }
            } else {
                obs_ce->frame = 0u;
            }
        }
    }
#endif

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x80ull);
    c->sp = (uint64_t)sp;
    uint32_t ret_res = 0u;

    m_st64(m, sp + 0x28u, 0ull);
    uint32_t zv = m_ldp32(m, 0x042d06b0u);
    uint64_t zv0 = m_ld64(m, zv);
    uint32_t zv2 = m_ld32(m, zv + 8u);
    m_st64(m, sp + 0x10u, zv0);
    m_st32(m, sp + 0x18u, zv2);
    m_st64(m, sp + 0x1cu, zv0);
    m_st32(m, sp + 0x24u, zv2);
    m_st32(m, sp + 0x30u, 3u);
    m_st64(m, sp + 0x38u, 0ull);

    if ((w20 & 1u) != 0u) {
        uint64_t arg0 = (m_ld8(m, x19 + 0xcb0u) == 0u)
                            ? m_ld64(m, 0x042fbb78u)
                            : (uint64_t)(x19 + 0xc54u);
        c->x[0] = arg0;
        t47_call(c, 0x01e9ec80ull, 0x01e165e4ull);
        if (v_get_f32(c, 0u) < m_ldf32(m, 0x039d5e8cu)) {
            goto done_ret;
        }

        c->x[0] = (uint64_t)x19;
        t47_call_hle(c, hle_game_017bc0b0, 0x017bc0b0ull, 0x01e165fcull);
        c->x[1] = 0ull;
        t47_call_hle(c, hle_game_017d14f0, 0x017d14f0ull, 0x01e16604ull);
        t47_call(c, 0x017e5aa0ull, 0x01e16608ull);
        if (c->x[0] != 0ull) {
            m_st32(m, sp, 7u);
            t47_call_hle(c, hle_game_017caf10, 0x017caf10ull, 0x01e16618ull);
            if (c->x[0] != 0ull) {
                uint32_t bit_idx = m_ld32(m, sp);
                uint32_t byte_off = (uint32_t)(((int32_t)bit_idx < 0 ? (int32_t)(bit_idx + 7u) : (int32_t)bit_idx) >> 3);
                uint8_t b = m_ld8(m, (uint32_t)c->x[0] + byte_off);
                if ((b & (1u << (bit_idx & 7u))) != 0u) {
                    goto done_ret;
                }
            }
        }

        float s0_2e0 = m_ldf32(m, m_ldp32(m, x19 + 0x68u) + 0x2e0u);
        // fcmp s0, #0.0; fcsel s8, -s0, s0, lt (lt is !(s0 >= 0.0f), true on NaN!)
        float s8_abs = !(s0_2e0 >= 0.0f) ? arm_fneg_f32(s0_2e0) : s0_2e0;

        t47_call(c, 0x01da7550ull, 0x01e16664ull);
        uint32_t sub = (uint32_t)c->x[0] + 0xde0u;
        c->x[0] = (uint64_t)sub;
        t47_call(c, m_ld64(m, m_ldp32(m, sub) + 0xf0u), 0x01e16678ull);
        if (s8_abs > m_ldf32(m, (uint32_t)c->x[0])) {
            goto done_ret;
        }

        m_st32(m, sp + 0x30u, 1u);
        m_st64(m, sp + 0x38u, (uint64_t)(m_ldp32(m, x19 + 0x68u) + 0x2b4u));
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(sp + 0x10u);
        t47_call_hle(c, hle_game_017c5740, 0x017c5740ull, 0x01e166a4ull);
        if ((c->x[0] & 1ull) != 0ull) {
            goto done_ret;
        }

        m_st32(m, sp + 0x30u, 6u);
        m_st64(m, sp + 0x38u, (uint64_t)(m_ldp32(m, x19 + 0x68u) + 0x2b4u));
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(sp + 0x10u);
        t47_call_hle(c, hle_game_017c5740, 0x017c5740ull, 0x01e166c8ull);
        if ((c->x[0] & 1ull) == 0ull) {
            goto done_ret;
        }
    } else {
        float s8 = m_ldf32(m, m_ldp32(m, 0x042fbb50u));
        const float scales[3] = { m_ldf32(m, 0x039d5e28u), 1.0f, 1.5f };
        const uint64_t lrs1[3] = { 0x01e166f8ull, 0x01e16724ull, 0x01e16754ull };
        const uint64_t lrs2[3] = { 0x01e1670cull, 0x01e16738ull, 0x01e16768ull };
        for (uint32_t k = 0u; k < 3u; k++) {
            float dist = (k == 1u) ? s8 : (s8 * scales[k]);
            v_set_f32_zero_hi(c, 0u, dist);
            v_set_f32_zero_hi(c, 1u, 0.0f);
            c->x[0] = (uint64_t)x19;
            t47_call(c, 0x017bf0e0ull, lrs1[k]);
            m_stf32(m, sp,      v_get_f32(c, 0u));
            m_stf32(m, sp + 4u, v_get_f32(c, 1u));
            m_stf32(m, sp + 8u, v_get_f32(c, 2u));

            v_set_f32_zero_hi(c, 0u, 0.0f);
            c->x[0] = (uint64_t)sp;
            t47_call(c, 0x017c1e80ull, lrs2[k]);
            if ((c->x[0] & 1ull) == 0ull) {
                goto done_ret;
            }
        }
    }

    w21 &= 1u;
    w20 &= 1u;
    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)w21;
    c->x[2] = (uint64_t)(sp + 0x10u);
    c->x[3] = (uint64_t)w20;
    t47_call_hle(c, hle_game_01e167e0, 0x01e167e0ull, 0x01e16788ull);
    ret_res = (uint32_t)c->x[0];
    if (ret_res == 0u) {
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)w21;
        c->x[2] = (uint64_t)(sp + 0x1cu);
        c->x[3] = (uint64_t)w20;
        t47_call_hle(c, hle_game_01e167e0, 0x01e167e0ull, 0x01e167acull);
        ret_res = (uint32_t)c->x[0];
    }

done_ret:
#ifndef GAME_HOT_HLE_STANDALONE
    if (obs_can_cache && ret_res <= 0xffu) {
        obs_ce->x19       = x19;
        obs_ce->field_mgr = obs_field_mgr;
        obs_ce->cam_ang   = obs_cam_ang;
        obs_ce->pos_x     = obs_px;
        obs_ce->pos_y     = obs_py;
        obs_ce->pos_z     = obs_pz;
        obs_ce->yaw       = obs_yaw;
        obs_ce->act_state = obs_act;
        obs_ce->sub_150   = obs_sub150;
        obs_ce->pa0_cnt   = obs_pa0_cnt;
        obs_ce->u580      = obs_u580;
        obs_ce->cb0       = obs_cb0;
        obs_ce->stick0    = obs_s0;
        obs_ce->stick1    = obs_s1;
        obs_ce->stick2    = obs_s2;
        obs_ce->inp0      = obs_i0;
        obs_ce->inp1      = obs_i1;
        obs_ce->inp2      = obs_i2;
        obs_ce->res       = (uint8_t)ret_res;
        obs_ce->frame     = obs_frame;
    }
#endif
    c->x[0] = (uint64_t)ret_res;
    c->sp = saved_sp;
}

// 5.3b (Wave L W2.1): 0x01e167e0 (454L hot_0_t2_027.c): Player jump/pole-vault landing search
// Fuses the 3 back-to-back 0x017c2d00(0x0b / 0x04 / 0x30) calls via t44_check_landing_3pass_fused
// with a shared stack-local 9-point terrain probe cache (up to 7x fewer terrain queries!).
ACNH_HOT void hle_game_01e167e0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t w20 = (uint32_t)c->x[1];
    uint32_t x2_in = (uint32_t)c->x[2];
    uint32_t w19 = (uint32_t)c->x[3];

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x120ull);
    c->sp = (uint64_t)sp;

    c->x[0] = (uint64_t)x2_in;
    c->x[8] = (uint64_t)(sp + 0x70u);
    t47_call(c, 0x0101d530ull, 0x01e16828ull);

    uint32_t w8_ang;
    if ((w19 & 1u) != 0u) {
        w8_ang = m_ld32(m, m_ldp32(m, 0x042d6180u)) + m_ld32(m, sp + 0x70u);
    } else {
        w8_ang = m_ld32(m, m_ldp32(m, x21 + 0x68u) + 0x2b4u);
    }
    m_st32(m, sp + 0x68u, w8_ang);

    t47_call(c, 0x01da7550ull, 0x01e16854ull);
    uint32_t sub_db0 = (uint32_t)c->x[0] + 0xdb0u;
    c->x[0] = (uint64_t)sub_db0;
    t47_call(c, m_ld64(m, m_ldp32(m, sub_db0) + 0xf0u), 0x01e16868ull);

    if ((w19 & 1u) != 0u) {
        float s8_lim = m_ldf32(m, (uint32_t)c->x[0]);
        c->x[0] = (uint64_t)(m_ldp32(m, x21 + 0x68u) + 0x2b4u);
        c->x[1] = (uint64_t)(sp + 0x68u);
        t47_call(c, 0x0101d710ull, 0x01e16880ull);
        if (v_get_f32(c, 0u) > s8_lim) {
            c->x[0] = 0ull;
            c->sp = saved_sp;
            return;
        }
        c->x[0] = (uint64_t)(x21 + 0xc30u);
        c->x[8] = (uint64_t)(sp + 0x18u);
        t47_call(c, 0x01e9eff0ull, 0x01e16894ull);
        c->x[0] = (uint64_t)(sp + 0x18u);
        c->x[1] = (uint64_t)(sp + 0x68u);
        t47_call(c, 0x0101d710ull, 0x01e168a0ull);
        if (v_get_f32(c, 0u) > s8_lim) {
            c->x[0] = 0ull;
            c->sp = saved_sp;
            return;
        }
    }

    uint32_t p68 = m_ldp32(m, x21 + 0x68u);
    c->x[0] = (uint64_t)(((w20 & 1u) != 0u) ? (p68 + 0x284u) : (p68 + 0x278u));
    t47_call(c, 0x01e16ef0ull, 0x01e168c0ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }

    m_st32(m, sp + 0x60u, m_ld32(m, sp + 0x68u));
    c->x[0] = (uint64_t)(sp + 0x60u);
    t47_call(c, 0x0101cf30ull, 0x01e168d4ull);
    uint32_t dir_idx = (uint32_t)c->x[0];
    m_st32(m, sp + 0x64u, dir_idx);

    c->x[0] = (uint64_t)dir_idx;
    c->x[8] = (uint64_t)(sp + 0x58u);
    t47_call(c, 0x0101cfb0ull, 0x01e168e4ull);

    v_set_f32_zero_hi(c, 0u, 1.0f);
    c->x[0] = (uint64_t)(sp + 0x58u);
    c->x[1] = (uint64_t)(sp + 0x48u);
    t47_call_hle(c, hle_game_0101cb70, 0x0101cb70ull, 0x01e168f4ull);

    uint32_t dir_bits = m_ld32(m, sp + 0x64u);
    uint32_t x22 = m_ldp32(m, x21 + 0x68u) + (((w20 & 1u) != 0u) ? 0x284u : 0x278u);
    int32_t  w9_cnt = ((dir_bits & 1u) == 0u) ? 3 : 1;
    float    step_d = ((dir_bits & 1u) != 0u) ? m_ldf32(m, 0x039d6240u) : 5.0f;
    float    s8_dist = step_d * (float)w9_cnt;
    float    thr_h2 = m_ldf32(m, m_ldp32(m, 0x042fbb50u));
    thr_h2 = thr_h2 + thr_h2;
    m_stf32(m, sp + 0x08u, step_d);
    m_stf32(m, sp + 0x0cu, thr_h2);

    float    s9_maxd = 0.0f;
    uint32_t w26 = 0u;
    uint32_t w25 = 0u;

    for (;; s8_dist = m_ldf32(m, sp + 0x08u) + s8_dist) {
        // Candidate pos at sp + 0x38..0x40
        float cx = (s8_dist * m_ldf32(m, sp + 0x48u)) + m_ldf32(m, x22 + 0u);
        float cy = (s8_dist * m_ldf32(m, sp + 0x4cu)) + m_ldf32(m, x22 + 4u);
        float cz = (s8_dist * m_ldf32(m, sp + 0x50u)) + m_ldf32(m, x22 + 8u);
        m_stf32(m, sp + 0x38u, cx);
        m_stf32(m, sp + 0x3cu, cy);
        m_stf32(m, sp + 0x40u, cz);

        v_set_f32_zero_hi(c, 0u, 4.5f);
        c->x[0] = (uint64_t)(sp + 0x38u);
        t47_call(c, 0x017c3b10ull, 0x01e169c8ull);
        uint32_t w24_b1 = (uint32_t)c->x[0];

        v_set_f32_zero_hi(c, 0u, 4.5f);
        v_set_f32_zero_hi(c, 1u, m_ldf32(m, x22 + 4u));
        c->x[0] = (uint64_t)(sp + 0x38u);
        t47_call(c, 0x017c3b80ull, 0x01e169dcull);
        uint32_t w23_b2 = (uint32_t)c->x[0];

        float mx = (m_ldf32(m, sp + 0x38u) + m_ldf32(m, x22 + 0u)) * 0.5f;
        float my = (m_ldf32(m, sp + 0x3cu) + m_ldf32(m, x22 + 4u)) * 0.5f;
        float mz = (m_ldf32(m, sp + 0x40u) + m_ldf32(m, x22 + 8u)) * 0.5f;
        m_stf32(m, sp + 0x18u, mx);
        m_stf32(m, sp + 0x1cu, my);
        m_stf32(m, sp + 0x20u, mz);

        v_set_f32_zero_hi(c, 0u, 0.0f);
        c->x[0] = (uint64_t)(sp + 0x18u);
        c->x[1] = 0ull;
        c->x[2] = 0ull;
        t47_call_hle(c, hle_game_017bccf0, 0x017bccf0ull, 0x01e16a28ull);
        float s13_mid = v_get_f32(c, 0u);

        v_set_f32_zero_hi(c, 0u, 0.0f);
        c->x[0] = (uint64_t)(sp + 0x38u);
        c->x[1] = 0ull;
        c->x[2] = 0ull;
        t47_call_hle(c, hle_game_017bccf0, 0x017bccf0ull, 0x01e16a40ull);
        float s14_end = v_get_f32(c, 0u);

        if ((w24_b1 & 1u) != 0u) {
            t47_call(c, 0x01da7550ull, 0x01e16a4cull);
            uint32_t p = (uint32_t)c->x[0] + 0xd20u;
            c->x[0] = (uint64_t)p;
            t47_call(c, m_ld64(m, m_ldp32(m, p) + 0xf0u), 0x01e16a60ull);
            float lim = m_ldf32(m, (uint32_t)c->x[0]);
            s9_maxd = (s9_maxd > lim) ? s9_maxd : lim;
            w25 = 1u;
        } else if ((w23_b2 & 1u) != 0u) {
            t47_call(c, 0x01da7550ull, 0x01e16a84ull);
            uint32_t p = (uint32_t)c->x[0] + 0xd50u;
            c->x[0] = (uint64_t)p;
            t47_call(c, m_ld64(m, m_ldp32(m, p) + 0xf0u), 0x01e16a98ull);
            float lim = m_ldf32(m, (uint32_t)c->x[0]);
            s9_maxd = (s9_maxd > lim) ? s9_maxd : lim;
        } else {
            v_set_f32_zero_hi(c, 0u, 4.5f);
            c->x[0] = (uint64_t)(sp + 0x38u);
            c->x[1] = 8ull;
            c->x[2] = 0ull;
            c->x[3] = 0ull;
            c->x[4] = 0ull;
            c->x[5] = 0ull;
            t47_call(c, 0x017c04c0ull, 0x01e16ad0ull);
            if ((c->x[0] & 1ull) != 0ull) {
                t47_call(c, 0x01da7550ull, 0x01e16adcull);
                uint32_t p = (uint32_t)c->x[0] + 0xd80u;
                c->x[0] = (uint64_t)p;
                t47_call(c, m_ld64(m, m_ldp32(m, p) + 0xf0u), 0x01e16af0ull);
                float lim = m_ldf32(m, (uint32_t)c->x[0]);
                s9_maxd = (s9_maxd > lim) ? s9_maxd : lim;
            }
        }
        uint32_t w24_flag = 4u;

        int do_b40 = 0;
        if ((w26 & 1u) != 0u) {
            do_b40 = 1;
        } else {
            float base_y = m_ldf32(m, m_ldp32(m, x21 + 0x68u) + 0x27cu);
            float d1 = s14_end - base_y;
            float ad1 = !(d1 >= 0.0f) ? arm_fneg_f32(d1) : d1;
            if (ad1 > m_ldf32(m, sp + 0x0cu)) {
                do_b40 = 1;
            } else {
                float d2 = s13_mid - base_y;
                float ad2 = !(d2 >= 0.0f) ? arm_fneg_f32(d2) : d2;
                if (ad2 > m_ldf32(m, sp + 0x0cu)) {
                    do_b40 = 1;
                }
            }
        }
        if (do_b40) {
            t47_call(c, 0x01da7550ull, 0x01e16b44ull);
            uint32_t p = (uint32_t)c->x[0] + 0xd50u;
            c->x[0] = (uint64_t)p;
            t47_call(c, m_ld64(m, m_ldp32(m, p) + 0xf0u), 0x01e16b58ull);
            float lim = m_ldf32(m, (uint32_t)c->x[0]);
            s9_maxd = (s9_maxd > lim) ? lim : s9_maxd;
            w26 = 1u;
        } else {
            w26 = 0u;
        }

        if ((w25 & 1u) != 0u) {
            t47_call(c, 0x017bfda0ull, 0x01e16b74ull);
            if ((c->x[0] & 1ull) != 0ull) {
                m_st32(m, sp + 0x18u, 0u);
                c->x[0] = (uint64_t)(m_ldp32(m, m_ldp32(m, 0x042d0de8u)) + 0x28u);
                c->x[1] = (uint64_t)x22;
                c->x[2] = (uint64_t)(sp + 0x18u);
                t47_call_hle(c, hle_game_01157270, 0x01157270ull, 0x01e16b98ull);
                if (m_ld32(m, sp + 0x18u) == 0x2du) {
                    c->x[0] = 0ull;
                    c->sp = saved_sp;
                    return;
                }
            }
        }

        for (uint32_t w23 = 0u; w23 < 2u; ++w23) {
            if (w23 != 0u) {
                c->x[0] = (uint64_t)(sp + 0x38u);
                t47_call_hle(c, hle_game_017bd740, 0x017bd740ull, 0x01e16bc4ull);
                m_stf32(m, sp + 0x38u, v_get_f32(c, 0u));
                m_stf32(m, sp + 0x3cu, v_get_f32(c, 1u));
                m_stf32(m, sp + 0x40u, v_get_f32(c, 2u));
            }

            c->x[0] = (uint64_t)x21;
            c->x[1] = (uint64_t)(sp + 0x38u);
            c->x[2] = 0ull;
            t47_call(c, 0x01dad150ull, 0x01e16bdcu);
            float cand_y = v_get_f32(c, 0u);
            m_stf32(m, sp + 0x3cu, cand_y);

            float dx0 = m_ldf32(m, x22 + 0u) - m_ldf32(m, sp + 0x38u);
            float dz0 = m_ldf32(m, x22 + 8u) - m_ldf32(m, sp + 0x40u);
            float dist0 = t47_fsqrt_checked(c, (dx0 * dx0) + (dz0 * dz0), 0x01e16c18ull);
            if (dist0 > s9_maxd) {
                c->x[0] = 0ull;
                c->sp = saved_sp;
                return;
            }

            float dy0 = cand_y - m_ldf32(m, x22 + 4u);
            float ady0 = !(dy0 >= 0.0f) ? arm_fneg_f32(dy0) : dy0;
            if (ady0 > 5.0f) {
                continue;
            }

            // Build 0x017c2d00 query struct at sp + 0x18..0x32
            m_st32(m, sp + 0x18u, m_ld32(m, sp + 0x38u));
            m_stf32(m, sp + 0x1cu, cand_y);
            m_st32(m, sp + 0x20u, m_ld32(m, sp + 0x40u));
            m_st64(m, sp + 0x24u, 0x3f80000040880000ull); // r=4.25f, h=1.0f
            m_st32(m, sp + 0x2cu, 0x0bu);
            m_st16(m, sp + 0x30u, 0u);
            m_st8(m,  sp + 0x32u, 0u);

            uint32_t c0_full_attr = 0u;
            uint8_t  has_c0_full  = 0u;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(T47_FUSED_LANDING_TEST)
            if (t44_check_landing_3pass_fused(
                    c, sp + 0x18u, w24_flag, &c0_full_attr, &has_c0_full) != 0u) {
                continue;
            }
#else
            c->x[0] = (uint64_t)(sp + 0x18u);
            c->x[1] = 0ull; c->x[2] = 0ull; c->x[3] = 0ull;
            t47_call(c, 0x017c2d00ull, 0x01e16c78ull);
            if ((c->x[0] & 1ull) != 0ull) continue;

            m_st32(m, sp + 0x2cu, w24_flag);
            c->x[0] = (uint64_t)(sp + 0x18u);
            c->x[1] = 0ull; c->x[2] = 0ull; c->x[3] = 0ull;
            t47_call(c, 0x017c2d00ull, 0x01e16c94ull);
            if ((c->x[0] & 1ull) != 0ull) continue;

            m_st32(m, sp + 0x2cu, 0x30u);
            c->x[0] = (uint64_t)(sp + 0x18u);
            c->x[1] = 0ull; c->x[2] = 0ull; c->x[3] = 0ull;
            t47_call(c, 0x017c2d00ull, 0x01e16cb4ull);
            if ((c->x[0] & 1ull) != 0ull) continue;
#endif

            if ((w25 & 1u) != 0u) {
                t47_call(c, 0x017bfda0ull, 0x01e16cc0ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    uint32_t attr_c0;
                    if (has_c0_full) {
                        attr_c0 = c0_full_attr;
                    } else {
                        m_st32(m, sp + 0x10u, 0u);
                        c->x[0] = (uint64_t)(m_ldp32(m, m_ldp32(m, 0x042d0de8u)) + 0x28u);
                        c->x[1] = (uint64_t)(sp + 0x38u);
                        c->x[2] = (uint64_t)(sp + 0x10u);
                        t47_call_hle(c, hle_game_01157270, 0x01157270ull, 0x01e16ce4ull);
                        attr_c0 = m_ld32(m, sp + 0x10u);
                    }
                    if (attr_c0 == 0x2du) {
                        continue;
                    }
                }
            }

            if (w23 != 0u) {
                v_set_f32_zero_hi(c, 0u, 4.25f);
                c->x[0] = (uint64_t)(sp + 0x38u);
                c->x[1] = 0ull; c->x[2] = 0ull; c->x[3] = 0ull;
                t47_call(c, 0x017c1bb0ull, 0x01e16d0cull);
                if ((c->x[0] & 1ull) != 0ull) {
                    break; // -> L_1e16970 (advance outer step)
                }
            } else {
                v_set_f32_zero_hi(c, 0u, 4.25f);
                c->x[0] = (uint64_t)(sp + 0x38u);
                t47_call(c, 0x017c1860ull, 0x01e16d18ull);
                if ((c->x[0] & 1ull) == 0ull) {
                    continue;
                }
            }

            // Slope check 1: cand + normalize(x22 - cand) * 7.5f
            {
                float vx = m_ldf32(m, x22 + 0u) - m_ldf32(m, sp + 0x38u);
                float vz = m_ldf32(m, x22 + 8u) - m_ldf32(m, sp + 0x40u);
                float l2 = ((vx * vx) + 0.0f) + (vz * vz);
                float ln = t47_fsqrt_checked(c, l2, 0x01e16d78ull);
                float vy = 0.0f;
                if (ln > 0.0f) {
                    float inv = 1.0f / ln;
                    vx = vx * inv;
                    vy = inv * 0.0f;
                    vz = vz * inv;
                }
                m_stf32(m, sp + 0x18u, (vx * 7.5f) + m_ldf32(m, sp + 0x38u));
                m_stf32(m, sp + 0x1cu, (vy * 7.5f) + m_ldf32(m, sp + 0x3cu));
                m_stf32(m, sp + 0x20u, (vz * 7.5f) + m_ldf32(m, sp + 0x40u));
                v_set_f32_zero_hi(c, 0u, 2.5f);
                c->x[0] = (uint64_t)(sp + 0x18u);
                t47_call(c, 0x017c0390ull, 0x01e16dbcull);
                if ((v_get_f32(c, 0u) - m_ldf32(m, x22 + 4u)) > 2.5f) {
                    c->x[0] = 0ull;
                    c->sp = saved_sp;
                    return;
                }
            }

            // Slope check 2: x22 + normalize(cand - x22) * 7.5f
            {
                float vx = m_ldf32(m, sp + 0x38u) - m_ldf32(m, x22 + 0u);
                float vz = m_ldf32(m, sp + 0x40u) - m_ldf32(m, x22 + 8u);
                float l2 = ((vx * vx) + 0.0f) + (vz * vz);
                float ln = t47_fsqrt_checked(c, l2, 0x01e16e28ull);
                float vy = 0.0f;
                if (ln > 0.0f) {
                    float inv = 1.0f / ln;
                    vx = vx * inv;
                    vy = inv * 0.0f;
                    vz = vz * inv;
                }
                m_stf32(m, sp + 0x18u, (vx * 7.5f) + m_ldf32(m, x22 + 0u));
                m_stf32(m, sp + 0x1cu, (vy * 7.5f) + m_ldf32(m, x22 + 4u));
                m_stf32(m, sp + 0x20u, (vz * 7.5f) + m_ldf32(m, x22 + 8u));
                v_set_f32_zero_hi(c, 0u, 2.5f);
                c->x[0] = (uint64_t)(sp + 0x18u);
                t47_call(c, 0x017c0390ull, 0x01e16e6cull);
                if ((v_get_f32(c, 0u) - m_ldf32(m, x22 + 4u)) > 2.5f) {
                    c->x[0] = 0ull;
                    c->sp = saved_sp;
                    return;
                }
            }

            c->x[0] = (uint64_t)x21;
            c->x[1] = (uint64_t)(sp + 0x38u);
            c->x[2] = (uint64_t)(w20 & 1u);
            c->x[3] = (uint64_t)(w19 & 1u);
            t47_call(c, 0x01e17070ull, 0x01e16e90ull);
            uint32_t found = (uint32_t)c->x[0];
            if (found != 0u) {
                c->x[0] = (uint64_t)found;
                c->sp = saved_sp;
                return;
            }
        }
    }
}

// 5.4: 0x01e7a090 (38 insns): Player flag/action query
ACNH_HOT void hle_game_01e7a090(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t w21 = (uint32_t)c->x[2] & 1u;
    uint32_t w22 = (uint32_t)c->x[3] & 1u;
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp;

    c->x[0] = (uint64_t)sp;
    c->x[1] = m_ld64(m, 0x042d1d60u);
    t47_call_hle(c, hle_game_01da3fc0, 0x01da3fc0ull, 0x01e7a0c4ull);

    m_st32(m, sp + 4u, 0u);
    m_st32(m, sp + 8u, m_ld32(m, m_ldp32(m, 0x042d1c88u)));
    m_st32(m, sp + 0xcu, 0x00010001u);

    c->x[0] = (uint64_t)x20;
    t47_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x01e7a0e4ull);

    uint8_t b8 = ((c->x[0] & 1ull) != 0ull) ? m_ld8(m, x20) : 0xffu;
    m_st32(m, sp + 4u, 1u);
    m_st32(m, sp + 8u, x19);
    m_st8(m, sp + 0xdu, 0u);
    m_st8(m, sp + 0xeu, (uint8_t)w21);
    m_st8(m, sp, b8);
    m_st8(m, sp + 0xcu, (uint8_t)w22);

    c->x[0] = (uint64_t)sp;
    t47_call(c, 0x01e7acd0ull, 0x01e7a110ull);
    c->x[0] = c->x[0] & 1ull;
    c->sp = saved_sp;
}

// 5.5: 0x01e8b200 (28 insns, pure float leaf): Global 2D AABB containment test
ACNH_HOT void hle_game_01e8b200(Cpu *c) {
    const uint8_t *m = c->mem;
    float s1 = m_ldf32(m, 0x045ccbf0u);
    float s0 = m_ldf32(m, 0x045ccbf8u);
    if (s1 > s0) {
        c->x[0] = 0ull;
        return;
    }
    float s3 = m_ldf32(m, 0x045ccbf4u);
    float s2 = m_ldf32(m, 0x045ccbfcu);
    if (s3 > s2) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t x0 = (uint32_t)c->x[0];
    float s4 = m_ldf32(m, x0);
    float s5 = m_ldf32(m, x0 + 8u);
    c->x[0] = (s1 <= s4 && s4 <= s0 && s3 <= s5 && s5 <= s2) ? 1ull : 0ull;
}

// 5.6: 0x01e5a560 (1 insn): Tail thunk -> hle_game_017be620
ACNH_HOT void hle_game_01e5a560(Cpu *c) {
    t47_tail_hle(c, hle_game_017be620, 0x017be620ull);
}

// 5.7: 0x02f520d0 (11 insns, pure leaf): Indexed stride-0x88 element+8 getter
ACNH_HOT void hle_game_02f520d0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t w1 = (uint32_t)c->x[1];
    if (m_ld32(m, x0 + 0x90u) <= w1) {
        c->x[0] = m_ld64(m, 0x042d06b0u);
        return;
    }
    uint64_t base = m_ld64(m, x0 + 0x98u);
    c->x[0] = base + (uint64_t)((int64_t)(int32_t)w1 * 0x88ll) + 8ull;
}

// 5.8: 0x01dc80a0 (4 insns, pure leaf): Player state == 0 check
ACNH_HOT void hle_game_01dc80a0(Cpu *c) {
    c->x[0] = (m_ld32(c->mem, (uint32_t)c->x[0] + 0x178u) == 0u) ? 1ull : 0ull;
}

// 5.9: 0x01da7b10 (3 insns, pure leaf): Player + 0x15e8 sub-object offset
ACNH_HOT void hle_game_01da7b10(Cpu *c) {
    c->x[0] = c->x[0] + 0x15e8ull;
}

// 5.10: 0x01e6f350 (37 insns): Global save bitset A getter
ACNH_HOT void hle_game_01e6f350(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t p = m_ldp32(m, m_ldp32(m, 0x042d3e00u));
    if (__builtin_expect(p != 0u, 1)) {
        c->x[0] = (uint64_t)(p + 0x1fcu);
        return;
    }
    if (__builtin_expect((m_ld8(m, 0x045cca30u) & 1u) == 0u, 0)) {
        uint64_t saved_sp = c->sp;
        c->sp = saved_sp - 0x20ull;
        c->x[0] = 0x045cca30ull;
        t47_call(c, 0x0320e3e0ull, 0x01e6f3a4ull);
        if ((uint32_t)c->x[0] != 0u) {
            m_st32(m, 0x045cc9f0u, 0u);
            c->x[0] = 0x045cca30ull;
            t47_call(c, 0x0320e3f0ull, 0x01e6f3c0ull);
        }
        c->sp = saved_sp;
    }
    c->x[0] = 0x045cc9f0ull;
}

// 5.11: 0x01e70590 (40 insns): Per-player save bitset B getter
ACNH_HOT void hle_game_01e70590(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x21 = m_ldp32(m, m_ldp32(m, 0x042d3e00u));
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    if (__builtin_expect(x21 != 0u, 1)) {
        uint32_t x19 = x21 + 0x204u;
        c->x[0] = (uint64_t)x20;
        t47_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x01e705b8ull);
        if ((c->x[0] & 1ull) != 0ull && m_ld8(m, x20) <= 7u) {
            c->x[0] = (uint64_t)x20;
            t47_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x01e705d4ull);
            if ((c->x[0] & 1ull) != 0ull) {
                int8_t b8 = (int8_t)m_ld8(m, x20);
                if ((uint8_t)b8 < 8u) {
                    x19 = x21 + (uint32_t)((int32_t)b8 << 3) + 0x204u;
                }
            }
        }
        c->x[0] = (uint64_t)x19;
        c->sp = saved_sp;
        return;
    }

    if (__builtin_expect((m_ld8(m, 0x045cca60u) & 1u) == 0u, 0)) {
        c->x[0] = 0x045cca60ull;
        t47_call(c, 0x0320e3e0ull, 0x01e70620ull);
        if ((uint32_t)c->x[0] != 0u) {
            m_st64(m, 0x045cca58u, 0ull);
            c->x[0] = 0x045cca60ull;
            t47_call(c, 0x0320e3f0ull, 0x01e70630ull);
        }
    }
    c->x[0] = 0x045cca58ull;
    c->sp = saved_sp;
}

// 5.12: 0x01db3210 (84 insns): Player P2 tutorial/flag check A (bit 4 in 0x01e6f350)
ACNH_HOT void hle_game_01db3210(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp;

    t47_call_hle(c, hle_game_01dc80a0, 0x01dc80a0ull, 0x01db3228ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }

    c->x[0] = (uint64_t)x19;
    t47_call_hle(c, hle_game_01da7b10, 0x01da7b10ull, 0x01db3234ull);
    t47_call_hle(c, hle_game_01e6f350, 0x01e6f350ull, 0x01db3238ull);
    if ((m_ld32(m, (uint32_t)c->x[0]) & (1u << 4)) != 0u) {
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }

    t47_call_hle(c, hle_game_01e6f350, 0x01e6f350ull, 0x01db3294ull);
    uint32_t bs2 = (uint32_t)c->x[0];
    m_st32(m, bs2, m_ld32(m, bs2) | (1u << 4));

    t47_call(c, 0x01e25d00ull, 0x01db32d4ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)x19;
        t47_call(c, 0x017be330ull, 0x01db32e0ull);
        uint32_t o = (uint32_t)c->x[0];
        m_st64(m, sp + 0x10u, m_ld64(m, 0x042d0668u) + 0x10ull);
        m_st64(m, sp + 0x18u, 0x039c2ce9ull);
        c->x[0] = (uint64_t)(o + 0x46c0u);
        c->x[1] = (uint64_t)(sp + 0x10u);
        c->x[2] = 0ull;
        t47_call(c, 0x017f58d0ull, 0x01db330cull);
    } else {
        t47_call(c, 0x02070a10ull, 0x01db3314ull);
        m_st64(m, sp,      m_ld64(m, 0x042d0668u) + 0x10ull);
        m_st64(m, sp + 8u, 0x0399cb15ull);
        c->x[1] = (uint64_t)sp;
        t47_call(c, 0x02046a00ull, 0x01db3334ull);

        v_set_f32_zero_hi(c, 0u, 1.0f);
        c->x[0] = 0x045bdb38ull;
        c->x[1] = 0ull;
        c->x[2] = 0ull;
        t47_call(c, 0x02070480ull, 0x01db334cull);
    }

    c->x[0] = 1ull;
    c->sp = saved_sp;
}

// 5.13: 0x01db2b40 (86 insns): Player P2 tutorial/flag check B (bit 30 in 0x01e70590)
ACNH_HOT void hle_game_01db2b40(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp;

    t47_call_hle(c, hle_game_01dc80a0, 0x01dc80a0ull, 0x01db2b58ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }

    c->x[0] = (uint64_t)x19;
    t47_call_hle(c, hle_game_01da7b10, 0x01da7b10ull, 0x01db2b64ull);
    uint64_t x20 = c->x[0];
    t47_call_hle(c, hle_game_01e70590, 0x01e70590ull, 0x01db2b6cull);
    if ((m_ld32(m, (uint32_t)c->x[0]) & (1u << 30)) != 0u) {
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }

    c->x[0] = x20;
    t47_call_hle(c, hle_game_01e70590, 0x01e70590ull, 0x01db2bccull);
    uint32_t bs2 = (uint32_t)c->x[0];
    m_st32(m, bs2, m_ld32(m, bs2) | (1u << 30));

    t47_call(c, 0x01e25d00ull, 0x01db2c0cull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)x19;
        t47_call(c, 0x017be330ull, 0x01db2c18ull);
        uint32_t o = (uint32_t)c->x[0];
        m_st64(m, sp + 0x10u, m_ld64(m, 0x042d0668u) + 0x10ull);
        m_st64(m, sp + 0x18u, 0x039c2ce9ull);
        c->x[0] = (uint64_t)(o + 0x46c0u);
        c->x[1] = (uint64_t)(sp + 0x10u);
        c->x[2] = 0ull;
        t47_call(c, 0x017f58d0ull, 0x01db2c44ull);
    } else {
        t47_call(c, 0x02070a10ull, 0x01db2c4cull);
        m_st64(m, sp,      m_ld64(m, 0x042d0668u) + 0x10ull);
        m_st64(m, sp + 8u, 0x0394c407ull);
        c->x[1] = (uint64_t)sp;
        t47_call(c, 0x02046a00ull, 0x01db2c6cull);

        v_set_f32_zero_hi(c, 0u, 1.0f);
        c->x[0] = 0x045bdb38ull;
        c->x[1] = 0ull;
        c->x[2] = 0ull;
        t47_call(c, 0x02070480ull, 0x01db2c84ull);
    }

    c->x[0] = 1ull;
    c->sp = saved_sp;
}

// 5.14: 0x01db35d0 (57 insns): Player P2 tutorial/flag check C (bit 31 in 0x01e70590)
ACNH_HOT void hle_game_01db35d0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    t47_call_hle(c, hle_game_01dc80a0, 0x01dc80a0ull, 0x01db35e4ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }

    c->x[0] = (uint64_t)x19;
    t47_call_hle(c, hle_game_01da7b10, 0x01da7b10ull, 0x01db35f0ull);
    uint64_t sub = c->x[0];
    t47_call_hle(c, hle_game_01e70590, 0x01e70590ull, 0x01db35f8ull);
    if ((m_ld32(m, (uint32_t)c->x[0]) & 0x80000000u) != 0u) {
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }

    c->x[0] = sub;
    t47_call_hle(c, hle_game_01e70590, 0x01e70590ull, 0x01db3650ull);
    uint32_t bs2 = (uint32_t)c->x[0];
    m_st32(m, bs2, m_ld32(m, bs2) | 0x80000000u);

    v_set_f32_zero_hi(c, 0u, 1.0f);
    c->x[0] = 0x045bdb38ull;
    c->x[1] = 0ull;
    c->x[2] = 0ull;
    t47_call(c, 0x02070480ull, 0x01db36a4ull);

    c->x[0] = 1ull;
    c->sp = saved_sp;
}

// 5.15: 0x01db37b0 (63 insns): Player P2 tutorial/flag check D (bit 33 in 0x01e70590)
ACNH_HOT void hle_game_01db37b0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp;

    t47_call_hle(c, hle_game_01dc80a0, 0x01dc80a0ull, 0x01db37c8ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }

    c->x[0] = (uint64_t)x19;
    t47_call_hle(c, hle_game_01da7b10, 0x01da7b10ull, 0x01db37d4ull);
    uint64_t sub = c->x[0];
    t47_call_hle(c, hle_game_01e70590, 0x01e70590ull, 0x01db37dcull);
    if ((m_ld32(m, (uint32_t)c->x[0] + 4u) & 2u) != 0u) {
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }

    c->x[0] = sub;
    t47_call_hle(c, hle_game_01e70590, 0x01e70590ull, 0x01db383cull);
    uint32_t bs2 = (uint32_t)c->x[0];
    m_st32(m, bs2 + 4u, m_ld32(m, bs2 + 4u) | 2u);

    t47_call(c, 0x02070a10ull, 0x01db3878ull);
    m_st64(m, sp + 8u,  m_ld64(m, 0x042d0668u) + 0x10ull);
    m_st64(m, sp + 0x10u, 0x03992f47ull);
    c->x[1] = (uint64_t)(sp + 8u);
    t47_call(c, 0x02046a00ull, 0x01db3898ull);

    c->x[0] = 1ull;
    c->sp = saved_sp;
}

// ============================================================================
// Group 6 — `nongrp` FieldObj / Insect P2/P3 Components (6 PCs)
// ============================================================================

// 6.1: 0x014ac500 (3 insns): FieldObj 0x2400-byte zero memset
ACNH_HOT void hle_game_014ac500(Cpu *c) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[1] = 0ull;
    c->x[2] = 0x2400ull;
    t47_tailcall(c, 0x0320e440ull);
#else
    // Wave Q5: 64-bit zero-skip clear avoids dirtying 288 clean L1D cache lines/buffer when already 0.
    uint8_t *p = c->mem + (uint32_t)c->x[0];
    for (uint32_t i = 0u; i < 0x480u; i++) {
        acnh_u64u *w = (acnh_u64u *)(p + (i << 3));
        if (*w != 0ull) {
            *w = 0ull;
        }
    }
#endif
}

// 6.2a (Wave M M4): 0x014939e0 (246 insns): FieldObjEntry::calcPhase2 (called up to 1,000x/f!)
static ACNH_HOT void t47_field_obj_entry_014939e0(Cpu *c, uint32_t x19) {
    uint8_t *m = c->mem;
    uint64_t flg8 = m_ld64(m, x19 + 0xd0u);
    if ((flg8 & 1ull) != 0ull) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp;

    if ((flg8 & 2ull) == 0ull) {
        int8_t e0 = (int8_t)m_ld8(m, x19 + 0xe0u);
        if (e0 != -1) {
            uint32_t base = m_ldp32(m, 0x042e22d0u);
            uint32_t u_e0 = (uint32_t)(uint8_t)e0;
            uint32_t ptr  = (u_e0 < 0x78u) ? (base + u_e0 * 0x28u) : base;
            c->x[0] = (uint64_t)ptr;
            t47_call(c, 0x025b8b50ull, 0x01493a30ull);
        }

        uint32_t st = m_ld32(m, x19 + 0xc8u);
        switch (st) {
            case 0x00u: {
                uint64_t d0 = m_ld64(m, x19 + 0xd0u);
                if ((d0 & 0x900ull) == 0x100ull) {
                    c->x[0] = (uint64_t)x19;
                    t47_call(c, 0x0149a6e0ull, 0x01493a70ull);
                } else if ((d0 & 0x1000000ull) != 0ull) {
                    c->x[0] = (uint64_t)x19;
                    t47_call(c, 0x014996f0ull, 0x01493bf0ull);
                    c->x[0] = (uint64_t)x19;
                    t47_call_hle(c, hle_game_01494960, 0x01494960ull, 0x01493bf8ull);
                }
                break;
            }
            case 0x03u: {
                c->x[0] = (uint64_t)x19;
                t47_call(c, 0x0149a060ull, 0x01493ac8ull);
                if ((c->x[0] & 1ull) == 0ull) {
                    m_st64(m, x19 + 0xd0u, m_ld64(m, x19 + 0xd0u) | 0x28ull);
                    c->x[0] = (uint64_t)(uint32_t)(int32_t)(int8_t)m_ld8(m, x19 + 0xd9u);
                    t47_call(c, 0x014d8a10ull, 0x01493ae4ull);
                }
                break;
            }
            case 0x0du: {
                c->x[0] = (uint64_t)x19;
                t47_call(c, 0x0149add0ull, 0x01493afcull);
                if ((c->x[0] & 1ull) != 0ull) {
                    m_st32(m, x19 + 0xc8u, 0xeu);
                    m_st64(m, x19 + 0xd0u, m_ld64(m, x19 + 0xd0u) | 3ull);
                }
                break;
            }
            case 0x11u: {
                c->x[0] = (uint64_t)x19;
                t47_call(c, 0x0149a810ull, 0x01493b1cull);
                break;
            }
            case 0x13u: {
                c->x[0] = (uint64_t)x19;
                t47_call(c, 0x0149a930ull, 0x01493b34ull);
                break;
            }
            case 0x1au: {
                uint32_t p80 = x19 + 0x80u;
                float px = m_ldf32(m, p80 + 0x00u);
                float py = m_ldf32(m, p80 + 0x04u);
                float pz = m_ldf32(m, p80 + 0x08u);
                float vx = m_ldf32(m, p80 + 0x0cu);
                float vy = m_ldf32(m, p80 + 0x10u);
                float vz = m_ldf32(m, p80 + 0x14u);
                float gr = m_ldf32(m, p80 + 0x3cu);
                m_stf32(m, p80 + 0x00u, px + vx);
                m_stf32(m, p80 + 0x04u, py + vy);
                m_stf32(m, p80 + 0x08u, pz + vz);
                m_stf32(m, p80 + 0x10u, vy - gr);
                c->x[0] = (uint64_t)(p80 + 0x58u);
                c->x[1] = (uint64_t)p80;
                t47_call(c, 0x014bd4f0ull, 0x01493b80ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    m_st64(m, x19 + 0xd0u, m_ld64(m, x19 + 0xd0u) | 0x28ull);
                } else {
                    c->x[0] = (uint64_t)x19;
                    t47_call_hle(c, hle_game_01494960, 0x01494960ull, 0x01493bf8ull);
                }
                break;
            }
            default:
                break;
        }

        int8_t e0_post = (int8_t)m_ld8(m, x19 + 0xe0u);
        if (e0_post != -1) {
            uint32_t base = m_ldp32(m, 0x042e22d0u);
            uint32_t u_e0 = (uint32_t)(uint8_t)e0_post;
            uint32_t ptr  = (u_e0 < 0x78u) ? (base + u_e0 * 0x28u) : base;
            float s0 = m_ldf32(m, ptr + 0x1cu);
            float s1 = m_ldf32(m, ptr + 0x20u);
            if (s0 == s1) {
                m_st8(m, x19 + 0xe0u, 0xffu);
                if (m_ld32(m, x19 + 0xc8u) == 0x19u) {
                    uint64_t d0 = m_ld64(m, x19 + 0xd0u);
                    m_st32(m, x19 + 0xc8u, 0u);
                    m_st64(m, x19 + 0xd0u, d0 | 3ull);
                }
            }
        }
        c->sp = saved_sp;
        return;
    }

    // (flg8 & 2ull) != 0ull: state entry transition via JT2 (0x039f5d64)
    uint32_t st = m_ld32(m, x19 + 0xc8u);
    switch (st) {
        case 0x02u:
        case 0x1cu:
            c->x[0] = (uint64_t)x19;
            c->x[1] = 1ull;
            t47_call(c, 0x0149a3a0ull, 0x01493bb0ull);
            break;
        case 0x03u:
        case 0x0bu:
        case 0x18u:
            c->x[0] = (uint64_t)x19;
            c->x[1] = 0ull;
            t47_call(c, 0x0149a3a0ull, 0x01493bb0ull);
            break;
        case 0x0au:
        case 0x0cu: {
            float s0 = ((flg8 & 0x8000ull) == 0ull) ? 0.0f : m_ldf32(m, 0x039d64c8u);
            m_st64(m, x19 + 0xd0u, flg8 & ~0x100ull);
            m_st64(m, x19 + 0x8cu, 0x3f33333300000000ull);
            m_stf32(m, x19 + 0x94u, s0);
            break;
        }
        case 0x0du:
            c->x[0] = (uint64_t)x19;
            c->x[1] = 0ull;
            t47_call(c, 0x0149a3a0ull, 0x01493c5cull);
            if ((m_ld8(m, x19 + 0xd0u) & 0x10u) != 0u) {
                c->x[0] = (uint64_t)m_ld32(m, x19 + 0xccu);
                c->x[1] = (uint64_t)m_ld8(m, x19 + 0xdeu);
                c->x[2] = 0xffffffffull;
                t47_call(c, 0x01d8ae30ull, 0x01493c74ull);
                m_st64(m, x19 + 0xd0u, m_ld64(m, x19 + 0xd0u) & ~0x10ull);
            }
            break;
        case 0x0eu:
            m_st8(m, x19 + 0xdau, 0xau);
            break;
        case 0x0fu:
            m_st64(m, x19 + 0x8cu, 0x3f33333300000000ull);
            m_st32(m, x19 + 0x94u, 0x3ecccccdU);
            break;
        case 0x10u: {
            m_st8(m, x19 + 0xdau, 0x32u);
            m_st32(m, x19 + 0xbcu, 0u);
            c->x[0] = (uint64_t)(x19 + 0x70u);
            c->x[1] = (uint64_t)sp;
            t47_call(c, 0x0152b530ull, 0x01493cc4ull);
            uint32_t fld = m_ldp32(m, m_ldp32(m, 0x042d0de8u));
            c->x[0] = (uint64_t)(fld + 0x28u);
            c->x[1] = (uint64_t)sp;
            c->x[2] = 0ull;
            t47_call_hle(c, hle_game_01157270, 0x01157270ull, 0x01493ce0ull);
            float sy = v_get_f32(c, 0u);
            m_stf32(m, sp + 4u, sy);
            float px = m_ldf32(m, x19 + 0x80u);
            float py = m_ldf32(m, x19 + 0x84u);
            float pz = m_ldf32(m, x19 + 0x88u);
            int32_t n_da = (int32_t)(int8_t)m_ld8(m, x19 + 0xdau);
            float sx = m_ldf32(m, sp);
            float sz = m_ldf32(m, sp + 8u);
            float inv = 1.0f / (float)n_da;
            m_stf32(m, x19 + 0x8cu, (sx - px) * inv);
            m_stf32(m, x19 + 0x90u, (sy - py) * inv);
            m_stf32(m, x19 + 0x94u, (sz - pz) * inv);
            break;
        }
        case 0x11u: {
            m_st8(m, x19 + 0xdau, 8u);
            uint32_t p_430 = m_ldp32(m, 0x042d1430u);
            m_st32(m, x19 + 0x9cu, m_ld32(m, p_430));
            c->x[0] = (uint64_t)(x19 + 0xd8u);
            c->x[1] = 0ull;
            t47_call(c, 0x01e6f860ull, 0x01493d4cull);
            uint32_t obj20 = (uint32_t)c->x[0];
            if (obj20 != 0u) {
                uint32_t pos_va = x19 + 0x80u;
                c->x[0] = (uint64_t)(x19 + 0x70u);
                c->x[1] = (uint64_t)pos_va;
                t47_call(c, 0x0152b530ull, 0x01493d64ull);
                c->x[8] = (uint64_t)sp;
                c->x[0] = (uint64_t)obj20;
                c->x[1] = (uint64_t)pos_va;
                t47_call(c, 0x0101c780ull, 0x01493d74ull);
                m_st32(m, x19 + 0x98u, m_ld32(m, sp));
                c->x[0] = (uint64_t)x19;
                t47_call_hle(c, hle_game_01494960, 0x01494960ull, 0x01493d84ull);
            } else {
                m_st32(m, x19 + 0x98u, m_ld32(m, p_430));
            }
            break;
        }
        case 0x13u:
            c->x[0] = (uint64_t)x19;
            t47_call(c, 0x0149a5a0ull, 0x01493d90ull);
            break;
        case 0x14u:
        case 0x15u:
        case 0x16u:
        case 0x17u:
            m_st64(m, x19 + 0x8cu, 0ull);
            m_st32(m, x19 + 0x94u, 0u);
            break;
        default:
            break;
    }

    m_st64(m, x19 + 0xd0u, m_ld64(m, x19 + 0xd0u) & ~2ull);
    c->sp = saved_sp;
}

ACNH_HOT void hle_game_014939e0(Cpu *c) {
    t47_field_obj_entry_014939e0(c, (uint32_t)c->x[0]);
}

// 6.2b (Wave M M4): 0x014a9470 (290 insns, 24-slot unrolled): FieldObjSubMgr::findPlayerTracker
ACNH_HOT void hle_game_014a9470(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self   = (uint32_t)c->x[0];
    uint32_t target = m_ld32(m, (uint32_t)c->x[1]);
    uint32_t base   = self + 0x13b08u;

    for (uint32_t i = 0u; i < 24u; i++, base += 0x20u) {
        uint8_t fl = m_ld8(m, base + 8u);
        if ((fl & 1u) != 0u && m_ld32(m, base) == target) {
            m_st8(m, base + 8u, (uint8_t)(fl | 2u));
            c->x[0] = (uint64_t)i;
            return;
        }
    }
    c->x[0] = 0xffffffffull;
}

#ifndef GAME_HOT_HLE_STANDALONE
typedef struct {
    float px, pz;
    float tx, tz;
    float fx, fz;
    float rx, rz;
    int   valid;
} T47CamXZ;

static inline int t47_va_ok(uint64_t va, uint64_t len) {
#if defined(GUEST_LO) && defined(GUEST_HI)
    return (va >= GUEST_LO && len <= GUEST_HI && va <= GUEST_HI - len &&
            (g_guest_arena_size == 0u || (va - GUEST_LO) + len <= (uint64_t)g_guest_arena_size));
#else
    return (va >= 0x03200000ull && len <= 0x37800000ull && va <= 0x37800000ull - len);
#endif
}

// Wave Q4 (R8): Read live unshifted XZ camera once per FieldObjMgr::calcPhase2 (0x01493960).
static void t47_read_live_cam_xz(const uint8_t *m, T47CamXZ *out) {
    out->valid = 0;
    if (!t47_va_ok(0x042e8158ull, 8ull)) return;
    uint64_t got_va = m_ld64(m, 0x042e8158u);
    if (!t47_va_ok(got_va, 8ull)) return;
    uint64_t renderer = m_ld64(m, (uint32_t)got_va);
    if (!t47_va_ok(renderer, 0x30ull) || m_ld32(m, (uint32_t)renderer + 0x20u) == 0u) return;
    uint64_t layer_arr = m_ld64(m, (uint32_t)renderer + 0x28u);
    if (!t47_va_ok(layer_arr, 8ull)) return;
    uint64_t layer0 = m_ld64(m, (uint32_t)layer_arr);
    if (!t47_va_ok(layer0, 0x80ull)) return;
    uint64_t cam = m_ld64(m, (uint32_t)layer0 + 0x78u);
    if (!t47_va_ok(cam, 0x50ull)) return;

    uint32_t c32 = (uint32_t)cam;
    float px = m_ldf32(m, c32 + 0x38u);
    float pz = m_ldf32(m, c32 + 0x40u);
    float tx = m_ldf32(m, c32 + 0x44u);
    float tz = m_ldf32(m, c32 + 0x4cu);

    if (t47_va_ok(0x042d0780ull, 8ull)) {
        uint64_t ms = m_ld64(m, 0x042d0780u);
        if (t47_va_ok(ms, 8ull)) {
            uint64_t mgr = m_ld64(m, (uint32_t)ms);
            if (t47_va_ok(mgr, 0x80ull)) {
                uint64_t wc = m_ld64(m, (uint32_t)mgr + 0x78u);
                if (t47_va_ok(wc, 0x40ull) && m_ldf32(m, (uint32_t)wc + 0x3cu) != 0.0f) {
                    float z_off = m_ldf32(m, (uint32_t)wc + 0x38u);
                    if (isfinite(z_off)) {
                        pz -= z_off;
                        tz -= z_off;
                    }
                }
            }
        }
    }
    if (!isfinite(px) || !isfinite(pz) || !isfinite(tx) || !isfinite(tz)) return;
    float dx = tx - px;
    float dz = tz - pz;
    float l2 = (dx * dx) + (dz * dz);
    if (!isfinite(l2) || l2 <= 1e-4f) return;
    float inv = 1.0f / t47_sqrtf(l2);
    out->px    = px;
    out->pz    = pz;
    out->tx    = tx;
    out->tz    = tz;
    out->fx    = dx * inv;
    out->fz    = dz * inv;
    out->rx    = -out->fz;
    out->rz    = out->fx;
    out->valid = 1;
}

static uint32_t s_t47_fobj_frame = 0u;
#endif

// 6.2: 0x01493960 (30 insns): FieldObj array update + 2x 0x2400 buffer clear
ACNH_HOT void hle_game_01493960(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t cnt_va = self + 0x38cd0u;
    uint32_t elem   = self + 0x278u;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

#ifndef GAME_HOT_HLE_STANDALONE
    T47CamXZ cam_xz;
    t47_read_live_cam_xz(m, &cam_xz);
    uint32_t fno    = s_t47_fobj_frame++;
    uint32_t imod6  = fno % 6u;
    uint32_t imod10 = fno % 10u;
#endif

    for (uint32_t i = 0u; i < 0x3e8u; i++) {
        int32_t lim = (int32_t)m_ld32(m, cnt_va);
        if ((int64_t)(uint64_t)i >= (int64_t)lim) {
            break;
        }
        if (m_ld32(m, elem + 0xc4u) != 4u) {
#ifndef GAME_HOT_HLE_STANDALONE
            // Wave M M4 + Wave Q4 R8 + Wave Q5: inline 0x014939e0 directly and throttle idle wind-sway
            // entries ((flg8 & 0x0100893b)==0x100 && [elem+0xc8]==0 && [elem+0xe0]==-1):
            //   - strictly off-camera >30u: 3 Hz (imod10 != 0)
            //   - strictly off-camera <=30u: 5 Hz (imod6 != 0)
            //   - far on-screen >28u: 15 Hz ((imod6 & 1) != 0)
            // Instant 30 Hz wake on any shake/harvest/dirty bit or camera turn!
            uint64_t flg8 = m_ld64(m, elem + 0xd0u);
            if ((flg8 & 1ull) == 0ull) {
                int skip_sway = 0;
                if ((imod6 != 0u || imod10 != 0u) && cam_xz.valid != 0 &&
                    (flg8 & 0x0100893bull) == 0x100ull &&
                    m_ld32(m, elem + 0xc8u) == 0u &&
                    (int8_t)m_ld8(m, elem + 0xe0u) == -1) {
                    // Exact 0x0152b530 grid -> world XZ conversion: wx = gx * 5.0f + 5.0f, wz = gz * 5.0f + 5.0f
                    float wx  = (float)(int32_t)m_ld32(m, elem + 0x78u) * 5.0f + 5.0f;
                    float wz  = (float)(int32_t)m_ld32(m, elem + 0x7cu) * 5.0f + 5.0f;
                    float dax = wx - cam_xz.tx;
                    float daz = wz - cam_xz.tz;
                    float dsq = (dax * dax) + (daz * daz);
                    float dpx = wx - cam_xz.px;
                    float dpz = wz - cam_xz.pz;
                    float nz  = (dpx * cam_xz.fx) + (dpz * cam_xz.fz);
                    float lat = fabsf((dpx * cam_xz.rx) + (dpz * cam_xz.rz));
                    if (nz < 0.0f || lat > (0.90f * nz + 20.0f)) {
                        if (dsq > 900.0f) {
                            skip_sway = (imod10 != 0u);
                        } else {
                            skip_sway = (imod6 != 0u);
                        }
                    } else if (dsq > 784.0f) {
                        skip_sway = ((imod6 & 1u) != 0u);
                    }
                }
                if (!skip_sway) {
                    t47_field_obj_entry_014939e0(c, elem);
                }
            }
#else
            c->x[0] = (uint64_t)elem;
            t47_call(c, 0x014939e0ull, 0x014939a4ull);
#endif
        }
#ifndef GAME_HOT_HLE_STANDALONE
        if (++imod6 == 6u) {
            imod6 = 0u;
        }
        if (++imod10 == 10u) {
            imod10 = 0u;
        }
#endif
        elem += 0xe8u;
    }

    c->x[0] = m_ld64(m, 0x042e22d8u);
    t47_call_hle(c, hle_game_014ac500, 0x014ac500ull, 0x014939c0ull);

    c->x[0] = m_ld64(m, 0x042e22e8u);
    c->sp = saved_sp;
    t47_tail_hle(c, hle_game_014ac500, 0x014ac500ull);
}

// 6.3: 0x0149e6a0 (132 insns): FieldObj 25-byte timer decay + status flags update
#ifndef GAME_HOT_HLE_STANDALONE
static uint32_t s_t47_e6a0_skip_x19 = 0u;
#endif
ACNH_HOT void hle_game_0149e6a0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q8 Rank 2.4: Decimate FieldObjSubMgr P2/P3 (0x0149e6a0) to 15 Hz on dense Island
    // with conserved -2 (clamped >= 0) step on the 25-byte timer decay on the next active frame.
    if (acnh_perf_dense_island_active() && (acnh_perf_get_frame_count32() & 1u) != 0u) {
        s_t47_e6a0_skip_x19 = x19;
        c->sp = saved_sp;
        return;
    }
    uint32_t decay_step = (s_t47_e6a0_skip_x19 == x19) ? 2u : 1u;
    s_t47_e6a0_skip_x19 = 0u;
#else
    const uint32_t decay_step = 1u;
#endif

    t47_call_hle(c, hle_game_0149e8b0, 0x0149e8b0ull, 0x0149e6c0ull);

    uint8_t *timers = m + x19 + 0x143a8u;
    for (uint32_t i = 0u; i < 25u; i++) {
        uint8_t v = timers[i];
        if (v != 0u) {
            timers[i] = (v > decay_step) ? (uint8_t)(v - decay_step) : 0u;
        }
    }

    uint32_t x20 = m_ldp32(m, 0x042e23d0u);
    uint16_t h = m_ld16(m, x20);
    if ((h & 2u) != 0u) {
        m_st16(m, x20, (uint16_t)((h & 0xfffcu) | 1u));
    }

    c->x[0] = (uint64_t)x19;
    t47_call_hle(c, hle_game_0149ed60, 0x0149ed60ull, 0x0149e880ull);
    uint16_t h2 = m_ld16(m, x20);
    m_st16(m, x20, (uint16_t)(((c->x[0] & 1ull) != 0ull) ? (h2 | 8u) : (h2 & (uint16_t)~8u)));

    c->x[0] = (uint64_t)x19;
    t47_call_hle(c, hle_game_0149ef40, 0x0149ef40ull, 0x0149e8a0ull);

    c->x[0] = (uint64_t)x19;
    c->sp = saved_sp;
    t47_tail_hle(c, hle_game_0149f040, 0x0149f040ull);
}

// 6.3a (Task 6c): 0x0149e8b0 (300 insns): FieldObjSubMgr::updatePlayerTrackers
ACNH_HOT void hle_game_0149e8b0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0xd0ull);
    c->sp = (uint64_t)sp;

    m_st32(m, sp + 0x40u, 1u);
    c->x[0] = (uint64_t)(sp + 0x40u);
    t47_call_hle(c, hle_game_01fe8ab0, 0x01fe8ab0ull, 0x0149e8e8ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->sp = saved_sp;
        return;
    }

    uint32_t x27 = x19 + 0x18e0cu;
    uint32_t cnt = m_ld32(m, x27);
    if (cnt != 0u) {
        uint32_t x19_14538 = x19 + 0x14538u;
        uint64_t rtti_1908 = m_ld64(m, 0x042d1908u) + 0x10ull;
        uint64_t vt_2268   = m_ld64(m, 0x042e2268u) + 0x10ull;
        uint32_t x24       = x19 + 0x13df8u;
        uint32_t x22       = x19 + 0x13af8u;

        for (uint32_t w28 = 0u; w28 < cnt; ) {
            uint32_t x26 = (w28 < 0x18u) ? (x24 + (w28 << 2)) : x24;
            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)x26;
            t47_call_hle(c, hle_game_014a9470, 0x014a9470ull, 0x0149e9b4ull);
            int32_t w25 = (int32_t)(uint32_t)c->x[0];
            if (w25 == -1) {
                c->x[0] = (uint64_t)x19;
                t47_call(c, 0x014a91d0ull, 0x0149e9d0ull);
                w25 = (int32_t)(uint32_t)c->x[0];
                if (w25 == -1) {
                    goto next_iter;
                }
                uint32_t w21 = m_ld32(m, x26);
                c->x[8] = (uint64_t)(sp + 0x40u);
                t47_call(c, 0x01e66a20ull, 0x0149e9e8ull);
                c->x[8] = (uint64_t)(sp + 0x30u);
                t47_call(c, 0x01e66a40ull, 0x0149e9f0ull);
                c->x[0] = (uint64_t)(sp + 0x20u);
                c->x[1] = (uint64_t)(sp + 0x40u);
                t47_call_hle(c, hle_game_01da3fc0, 0x01da3fc0ull, 0x0149e9fcull);
                m_st8(m,  sp + 0x28u, m_ld8(m,  sp + 0x48u));
                m_st32(m, sp + 0x24u, m_ld32(m, sp + 0x44u));

                uint32_t w9_found = 0u;
                c->x[0] = (uint64_t)(sp + 0x20u);
                c->x[1] = (uint64_t)(sp + 0x30u);
                t47_call_hle(c, hle_game_01e66950, 0x01e66950ull, 0x0149ea20ull);
                while ((c->x[0] & 1ull) != 0ull) {
                    c->x[0] = (uint64_t)(sp + 0x20u);
                    t47_call(c, 0x01e666f0ull, 0x0149ea48ull);
                    if ((uint32_t)c->x[0] == w21) {
                        w9_found = 1u;
                        break;
                    }
                    c->x[0] = (uint64_t)(sp + 0x20u);
                    t47_call_hle(c, hle_game_01e66810, 0x01e66810ull, 0x0149ea30ull);
                    c->x[0] = (uint64_t)(sp + 0x20u);
                    c->x[1] = (uint64_t)(sp + 0x30u);
                    t47_call_hle(c, hle_game_01e66950, 0x01e66950ull, 0x0149ea3cull);
                }

                uint32_t slot = ((uint32_t)w25 < 0x18u)
                                    ? (uint32_t)((int64_t)x22 + ((int64_t)w25 << 5))
                                    : x22;
                uint8_t fl = m_ld8(m, slot + 0x18u);
                fl = (w9_found != 0u) ? (uint8_t)((fl | 0x20u) | 5u) : (uint8_t)((fl & 0xdau) | 5u);
                m_st8(m, slot + 0x18u, fl);
                m_st32(m, slot + 0x10u, m_ld32(m, x26));
            }

            uint32_t x25 = ((uint32_t)w25 < 0x18u)
                               ? (uint32_t)((int64_t)x22 + ((int64_t)w25 << 5))
                               : x22;
            m_st8(m, x25 + 0x18u, m_ld8(m, x25 + 0x18u) & (uint8_t)~8u);
            m_st32(m, sp + 0x30u, m_ld32(m, x19 + 0x230u));
            c->x[0] = (uint64_t)(sp + 0x40u);
            c->x[1] = (uint64_t)(x25 + 0x10u);
            c->x[2] = (uint64_t)(sp + 0x30u);
            c->x[3] = 0ull;
            t47_call_hle(c, hle_game_0103fef0, 0x0103fef0ull, 0x0149ead4ull);

            uint32_t act = m_ldp32(m, sp + 0x40u);
            if (act == 0u || m_ld8(m, sp + 0x48u) == 0u || m_ld8(m, sp + 0x4au) == 0u) {
                if ((m_ld8(m, x25 + 0x18u) & 0x10u) != 0u) {
                    m_st8(m, x25 + 0x18u, 0u);
                    m_st64(m, x25 + 0x10u, 0ull);
                }
                goto next_iter;
            }

            uint32_t p60 = m_ldp32(m, act + 0x60u);
            {
                uint32_t g1 = m_ldp32(m, 0x042d26d8u);
                if ((t47_ldarb(m, g1) & 1u) == 0u) {
                    c->x[0] = (uint64_t)g1;
                    t47_call(c, 0x0320e3e0ull, 0x0149ebbcull);
                    if ((uint32_t)c->x[0] != 0u) {
                        m_st64(m, m_ldp32(m, 0x042d26e0u), rtti_1908);
                        c->x[0] = (uint64_t)g1;
                        t47_call(c, 0x0320e3f0ull, 0x0149ebdcull);
                    }
                }
            }

            if (p60 != 0u) {
                uint64_t vfn = m_ld64(m, m_ldp32(m, p60) + 0x10u);
                c->x[0] = (uint64_t)p60;
                c->x[1] = m_ld64(m, 0x042d26e0u);
                t47_call(c, vfn, 0x0149eb1cull);
                if ((c->x[0] & 1ull) != 0ull) {
                    uint32_t sub = p60 + 0x4430u;
                    uint32_t g2  = m_ldp32(m, 0x042e23d8u);
                    if ((t47_ldarb(m, g2) & 1u) == 0u) {
                        c->x[0] = (uint64_t)g2;
                        t47_call(c, 0x0320e3e0ull, 0x0149e978ull);
                        if ((uint32_t)c->x[0] != 0u) {
                            c->x[0] = m_ld64(m, 0x042e23e0u);
                            t47_call(c, 0x014aaf40ull, 0x0149e988ull);
                            c->x[0] = (uint64_t)g2;
                            t47_call(c, 0x0320e3f0ull, 0x0149e994ull);
                        }
                    }
                    uint32_t tbl  = m_ldp32(m, 0x042e23e0u);
                    int32_t  tcnt = (int32_t)m_ld32(m, tbl);
                    uint32_t fidx = 0u;
                    if (tcnt >= 1) {
                        uint32_t tbuf = m_ldp32(m, tbl + 8u);
                        for (int32_t ti = 0; ti < tcnt; ++ti) {
                            if (m_ld32(m, tbuf + ((uint32_t)ti << 2)) == 0x14u) {
                                if ((uint32_t)ti != 0xffffffffu) fidx = (uint32_t)ti;
                                break;
                            }
                        }
                    }
                    m_st32(m, sp + 0x30u, fidx);
                    uint64_t vfn2 = m_ld64(m, m_ldp32(m, sub) + 0x118u);
                    c->x[0] = (uint64_t)sub;
                    c->x[1] = (uint64_t)(sp + 0x30u);
                    t47_call(c, vfn2, 0x0149eba0ull);
                    if ((c->x[0] & 1ull) != 0ull) {
                        m_st8(m, x25 + 0x18u, 0u);
                        m_st64(m, x25 + 0x10u, 0ull);
                        goto next_iter;
                    }
                }
            }

            m_st8(m, x25 + 0x18u, m_ld8(m, x25 + 0x18u) | 0x10u);
            uint32_t p68 = m_ldp32(m, m_ldp32(m, sp + 0x40u) + 0x68u);
            if (p68 != 0u) {
                c->x[0] = (uint64_t)(sp + 0x30u);
                c->x[1] = (uint64_t)x25;
                t47_call_hle(c, hle_game_0152b3a0, 0x0152b3a0ull, 0x0149ec04ull);

                m_st64(m, sp + 0x50u, m_ld64(m, p68 + 0x278u));
                m_st32(m, sp + 0x58u, m_ld32(m, p68 + 0x280u));
                c->x[0] = (uint64_t)(sp + 0x20u);
                c->x[1] = (uint64_t)(sp + 0x50u);
                t47_call_hle(c, hle_game_0152b280, 0x0152b280ull, 0x0149ec20ull);

                m_st64(m, sp + 0x20u, vt_2268);
#ifndef GAME_HOT_HLE_STANDALONE
                // Inline exact 0x014bb640 (clear LSB of +8/+0xc) + 0x0152b400 (copy +8/+0xc)
                {
                    uint32_t tx = m_ld32(m, sp + 0x28u) & ~1u;
                    uint32_t tz = m_ld32(m, sp + 0x2cu) & ~1u;
                    m_st32(m, sp + 0x28u, tx);
                    m_st32(m, sp + 0x2cu, tz);
                    m_st32(m, x25 + 8u, tx);
                    m_st32(m, x25 + 0xcu, tz);
                }
#else
                c->x[0] = (uint64_t)(sp + 0x20u);
                t47_call(c, 0x014bb640ull, 0x0149ec30ull);

                c->x[0] = (uint64_t)x25;
                c->x[1] = (uint64_t)(sp + 0x20u);
                t47_call(c, 0x0152b400ull, 0x0149ec3cull);
#endif

                c->x[0] = (uint64_t)x19_14538;
                c->x[1] = (uint64_t)x25;
                c->x[2] = 0ull;
                t47_call(c, 0x01a0ead0ull, 0x0149ec4cull);
                if ((c->x[0] & 1ull) != 0ull) {
                    uint8_t old_fl = m_ld8(m, x25 + 0x18u);
                    m_st8(m, x25 + 0x18u, old_fl | 8u);
                    if ((old_fl & 4u) == 0u) {
                        m_st32(m, x25 + 0x14u, m_ld32(m, p68 + 0x2dcu));
                    }
                    if (m_ld32(m, x25 + 8u) != m_ld32(m, sp + 0x38u) ||
                        m_ld32(m, x25 + 0xcu) != m_ld32(m, sp + 0x3cu)) {
                        v_set_f32_zero_hi(c, 0u, m_ldf32(m, x25 + 0x14u));
                        v_set_f32_zero_hi(c, 1u, m_ldf32(m, p68 + 0x27cu));
                        c->x[0] = (uint64_t)x19;
                        c->x[1] = (uint64_t)x25;
                        c->x[2] = (uint64_t)((old_fl >> 5) & 1u);
                        t47_call(c, 0x014a5700ull, 0x0149eca0ull);
                    }
                    if (!(m_ldf32(m, x25 + 0x14u) < 0.5f)) {
                        c->x[0] = (uint64_t)x19;
                        c->x[1] = (uint64_t)p68;
                        t47_call_hle(c, hle_game_014aa070, 0x014aa070ull, 0x0149ecb8ull);
                    }
                }
                c->x[0] = (uint64_t)(sp + 0x20u);
                t47_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x0149ecc0ull);
                c->x[0] = (uint64_t)(sp + 0x30u);
                t47_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x0149ecc8ull);
            }

next_iter:
            // 0x01040040 is 1-insn `ret`; elided.
            cnt = m_ld32(m, x27);
            w28++;
        }
    }

    uint32_t p = x19 + 0x13b10u;
    for (uint32_t i = 0u; i < 0x18u; ++i, p += 0x20u) {
        uint8_t fl = m_ld8(m, p);
        if ((fl & 1u) == 0u) {
            m_st8(m, p, fl & (uint8_t)~2u);
        } else if ((fl & 4u) != 0u) {
            m_st8(m, p, fl & (uint8_t)~4u);
        } else if ((fl & 2u) == 0u) {
            m_st8(m, p, 0u);
            m_st64(m, p - 8u, 0ull);
        }
    }

    c->sp = saved_sp;
}

// 6.3b (Task 6c): 0x0149ed60 (117 insns): FieldObjSubMgr::updateCameraFocus
ACNH_HOT void hle_game_0149ed60(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)sp;

    m_st32(m, sp + 0x30u, 0u);
    c->x[0] = (uint64_t)(sp + 0x30u);
    t47_call_hle(c, hle_game_01fe8ab0, 0x01fe8ab0ull, 0x0149ed80ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }

    uint32_t res = 0u;
    m_st32(m, sp + 0x18u, m_ld32(m, x19 + 0x230u));
    c->x[0] = (uint64_t)(sp + 0x30u);
    c->x[1] = m_ld64(m, 0x042d1d68u);
    c->x[2] = (uint64_t)(sp + 0x18u);
    c->x[3] = 0ull;
    t47_call_hle(c, hle_game_0103fef0, 0x0103fef0ull, 0x0149eda8ull);

    uint32_t obj1 = m_ldp32(m, sp + 0x30u);
    if (obj1 == 0u) goto done;

    {
        uint32_t g1 = m_ldp32(m, 0x042d1d70u);
        if ((t47_ldarb(m, g1) & 1u) == 0u) {
            c->x[0] = (uint64_t)g1;
            t47_call(c, 0x0320e3e0ull, 0x0149eed0ull);
            if ((uint32_t)c->x[0] != 0u) {
                uint64_t rtti_v = m_ld64(m, 0x042d1620u) + 0x10ull;
                m_st64(m, m_ldp32(m, 0x042d1d78u), rtti_v);
                c->x[0] = (uint64_t)g1;
                t47_call(c, 0x0320e3f0ull, 0x0149eef8ull);
            }
        }
        uint64_t vfn = m_ld64(m, m_ldp32(m, obj1) + 0x20u);
        c->x[0] = (uint64_t)obj1;
        c->x[1] = m_ld64(m, 0x042d1d78u);
        t47_call(c, vfn, 0x0149edd8ull);
        if ((c->x[0] & 1ull) == 0ull) {
            m_st8(m, sp + 0x3au, 0u);
        }
    }

    obj1 = m_ldp32(m, sp + 0x30u);
    if (obj1 == 0u || m_ld8(m, sp + 0x38u) == 0u || m_ld8(m, sp + 0x3au) == 0u) goto done;

    c->x[0] = (uint64_t)obj1;
    t47_call(c, 0x01133b10ull, 0x0149edfcull);
    uint32_t cam_id = (uint32_t)c->x[0];
    m_st32(m, sp + 0x28u, cam_id);
    if (cam_id == 0u) goto done;

    m_st32(m, sp + 8u, m_ld32(m, x19 + 0x230u));
    c->x[0] = (uint64_t)(sp + 0x18u);
    c->x[1] = (uint64_t)(sp + 0x28u);
    c->x[2] = (uint64_t)(sp + 8u);
    c->x[3] = 0ull;
    t47_call_hle(c, hle_game_0103fef0, 0x0103fef0ull, 0x0149ee20ull);

    uint32_t obj2 = m_ldp32(m, sp + 0x18u);
    if (obj2 == 0u) goto done;

    {
        uint32_t g2 = m_ldp32(m, 0x042d1dd8u);
        if ((t47_ldarb(m, g2) & 1u) == 0u) {
            c->x[0] = (uint64_t)g2;
            t47_call(c, 0x0320e3e0ull, 0x0149ef08ull);
            if ((uint32_t)c->x[0] != 0u) {
                uint64_t rtti_v = m_ld64(m, 0x042d1620u) + 0x10ull;
                m_st64(m, m_ldp32(m, 0x042d1de0u), rtti_v);
                c->x[0] = (uint64_t)g2;
                t47_call(c, 0x0320e3f0ull, 0x0149ef30ull);
            }
        }
        uint64_t vfn = m_ld64(m, m_ldp32(m, obj2) + 0x20u);
        c->x[0] = (uint64_t)obj2;
        c->x[1] = m_ld64(m, 0x042d1de0u);
        t47_call(c, vfn, 0x0149ee50ull);
        if ((c->x[0] & 1ull) == 0ull) {
            m_st8(m, sp + 0x22u, 0u);
        }
    }

    obj2 = m_ldp32(m, sp + 0x18u);
    if (obj2 == 0u || m_ld8(m, sp + 0x20u) == 0u || m_ld8(m, sp + 0x22u) == 0u) goto done;

    m_st64(m, sp + 0x08u, m_ld64(m, obj2 + 0x2a8u));
    m_st32(m, sp + 0x10u, m_ld32(m, obj2 + 0x2b0u));
    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)(sp + 8u);
    t47_call(c, 0x014a7660ull, 0x0149ee8cull);
    res = (uint32_t)c->x[0] & 1u;

done:
    // Both 0x01040040 calls are 1-insn `ret`; elided.
    c->x[0] = (uint64_t)res;
    c->sp = saved_sp;
}

// 6.3c (Task 6c): 0x0149ef40 (62 insns): FieldObjSubMgr::updateEntryEffects
ACNH_HOT void hle_game_0149ef40(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x23 = x19 + 0x18e08u;
    int32_t  cnt = (int32_t)m_ld32(m, x23);
    if (cnt < 1) return;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x60ull;

    uint32_t g7d0 = m_ldp32(m, 0x042d27d0u);
    uint32_t gdf0 = m_ldp32(m, 0x042d0df0u);
    uint32_t x21  = x19 + 0x278u;
    for (int32_t w24 = 0; w24 < cnt; ++w24, x21 += 0x50u) {
        if ((m_ld8(m, x21 + 0x44u) & 8u) != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
            // Wave Q8 Rank 2.4: Fast-out exact 0x014d9c20 precondition ((w[+0x3c]-1) <= 1 && (b[+0x44] & 0x40))
            if ((m_ld8(m, x21 + 0x44u) & 0x40u) == 0u ||
                (m_ld32(m, x21 + 0x3cu) - 1u) > 1u) {
                continue;
            }
#endif
            c->x[0] = (uint64_t)x21;
            c->x[1] = (uint64_t)m_ld32(m, x19 + 0x230u);
            t47_call(c, 0x014d9c20ull, 0x0149efb8ull);
            if ((c->x[0] & 1ull) != 0ull) {
                uint32_t hide = m_ldp32(m, g7d0);
                if (hide == 0u || m_ld8(m, hide + 0xb4u) == 0u) {
                    uint64_t str_arg = 0x03929d6full;
                    if ((m_ld8(m, x21 + 0x44u) & 0x80u) != 0u) {
                        c->x[0] = m_ld64(m, gdf0);
                        t47_call(c, 0x01bc8740ull, 0x0149efdcull);
                        if ((c->x[0] & 1ull) != 0ull) {
                            str_arg = 0x03929d4dull;
                        }
                    }
                    v_set_f32_zero_hi(c, 0u, 0.0f);
                    c->x[0] = (uint64_t)x19;
                    c->x[1] = (uint64_t)x21;
                    c->x[2] = str_arg;
                    c->x[3] = 0ull;
                    t47_call(c, 0x014a5c70ull, 0x0149f008ull);
                }
            }
        }
        cnt = (int32_t)m_ld32(m, x23);
    }

    c->sp = saved_sp;
}

// Helper for 0x0149f040: stop/emit sound slot with terrain height + identity 3x4 mtx
static inline void t47_0149f040_stop_slot(
    Cpu *c, uint32_t sp, uint32_t uc_va, uint32_t pos_va,
    uint32_t x21, uint64_t ss_vt, uint32_t w20,
    uint64_t lr_340, uint64_t lr_530, uint64_t lr_270,
    uint64_t lr_090, uint64_t lr_c10, uint64_t lr_3e0) {
    uint8_t *m = c->mem;

    c->x[0] = (uint64_t)uc_va;
    c->x[1] = 0ull;
    c->x[2] = 0ull;
    t47_call_hle(c, hle_game_0152b340, 0x0152b340ull, lr_340);

    c->x[0] = (uint64_t)uc_va;
    c->x[1] = (uint64_t)pos_va;
    t47_call(c, 0x0152b530ull, lr_530);

    uint32_t fm = m_ldp32(m, m_ldp32(m, 0x042d0de8u));
    c->x[0] = (uint64_t)(fm + 0x28u);
    c->x[1] = (uint64_t)pos_va;
    c->x[2] = 0ull;
    t47_call_hle(c, hle_game_01157270, 0x01157270ull, lr_270);
    float h = v_get_f32(c, 0u);

    // Copy 3x4 identity rows from sp+0x40, sp+0x30, sp+0x20 to sp+0xd0..sp+0xff
    memcpy(m + sp + 0xd0u, m + sp + 0x40u, 16u);
    memcpy(m + sp + 0xe0u, m + sp + 0x30u, 16u);
    memcpy(m + sp + 0xf0u, m + sp + 0x20u, 16u);
    uint32_t px = m_ld32(m, pos_va + 0u);
    uint32_t pz = m_ld32(m, pos_va + 8u);
    m_stf32(m, pos_va + 4u, h);
    m_st32(m,  sp + 0xdcu, px);
    m_stf32(m, sp + 0xecu, h);
    m_st32(m,  sp + 0xfcu, pz);
    m_st32(m,  sp + 0xb8u, 0u);
    m_st32(m,  sp + 0xb0u, 0u);

    c->x[0] = (uint64_t)x21;
    t47_call_hle(c, hle_game_02650090, 0x02650090ull, lr_090);

    m_st64(m, sp + 0x80u, ss_vt);
    m_st64(m, sp + 0x88u, 0x03946babull);
    m_st64(m, sp + 0x90u, 0ull);
    m_st64(m, sp + 0x98u, m_ld64(m, pos_va));
    m_st32(m, sp + 0xa0u, m_ld32(m, pos_va + 8u));

    // c->x[0] already holds return value from 0x02650090
    c->x[1] = (uint64_t)(sp + 0x80u);
    c->x[2] = (uint64_t)(sp + 0xa8u);
    c->x[3] = 0ull;
    c->x[4] = (uint64_t)w20;
    c->x[5] = (uint64_t)(sp + 0xd0u);
    t47_call(c, 0x02615c10ull, lr_c10);

    c->x[0] = (uint64_t)uc_va;
    t47_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull, lr_3e0);
}

// 6.3d (Task 6c): 0x0149f040 (424 insns): FieldObjSubMgr::update8SoundEmitters
ACNH_HOT void hle_game_0149f040(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x170ull);
    c->sp = (uint64_t)sp;

    m_st32(m, sp + 0xd0u, 3u);
    c->x[0] = (uint64_t)(sp + 0xd0u);
    t47_call_hle(c, hle_game_01fe8ab0, 0x01fe8ab0ull, 0x0149f074ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->sp = saved_sp;
        return;
    }

    uint32_t x23       = x19 + 0x18e14u;
    uint32_t hide      = m_ldp32(m, m_ldp32(m, 0x042d27d0u));
    uint32_t hidden_fl = (hide != 0u && m_ld8(m, hide + 0xb4u) != 0u) ? 1u : 0u;
    uint32_t x21       = x19 + 0x14428u;
    uint32_t x19_14598 = x19 + 0x14598u;
    uint32_t x27       = m_ldp32(m, 0x042e23d0u);
    uint64_t ss_vt     = m_ld64(m, 0x042d0668u) + 0x10ull;

    memcpy(m + sp + 0x40u, m + 0x039d5680u, 16u);
    memcpy(m + sp + 0x30u, m + 0x039d59a0u, 16u);
    memcpy(m + sp + 0x20u, m + 0x039d50f0u, 16u);

    for (uint32_t w20 = 0u; w20 < 8u; ++w20) {
        uint16_t bit = (uint16_t)(1u << w20);
        m_st8(m, sp + 0x7cu, 0u);

        if ((m_ld8(m, x27) & 0x20u) != 0u && (m_ld16(m, x23) & bit) != 0u) {
            uint16_t m2 = m_ld16(m, x23 + 2u);
            if ((m2 & bit) != 0u) {
                m_st16(m, x23 + 2u, (uint16_t)(m2 & (uint16_t)~bit));
                t47_0149f040_stop_slot(c, sp, sp + 0x68u, sp + 0x58u, x21, ss_vt, w20,
                                       0x0149f5f4ull, 0x0149f600ull, 0x0149f61cull,
                                       0x0149f65cull, 0x0149f690ull, 0x0149f698ull);
            } else {
                uint16_t m4 = m_ld16(m, x23 + 4u);
                if ((m4 & bit) != 0u) {
                    m_st16(m, x23 + 4u, (uint16_t)(m4 & (uint16_t)~bit));
                    t47_0149f040_stop_slot(c, sp, sp + 0x68u, sp + 0x58u, x21, ss_vt, w20,
                                           0x0149f5f4ull, 0x0149f600ull, 0x0149f61cull,
                                           0x0149f65cull, 0x0149f690ull, 0x0149f698ull);
                }
            }
            continue;
        }

        c->x[0] = (uint64_t)(sp + 0x68u);
        t47_call_hle(c, hle_game_0152b260, 0x0152b260ull, 0x0149f2f0ull);

        c->x[0] = (uint64_t)w20;
        c->x[1] = (uint64_t)(sp + 0x68u);
        c->x[2] = (uint64_t)(sp + 0x7cu);
        t47_call(c, 0x014c1d20ull, 0x0149f300ull);
        if ((c->x[0] & 1ull) != 0ull) {
            if ((m_ld8(m, x27) & 0x40u) != 0u) {
                if ((hidden_fl & 1u) != 0u) goto dtor_68;
            } else if (hidden_fl != 0u) {
                uint16_t m2 = m_ld16(m, x23 + 2u);
                if ((m2 & bit) != 0u) {
                    m_st16(m, x23 + 2u, (uint16_t)(m2 & (uint16_t)~bit));
                    t47_0149f040_stop_slot(c, sp, sp + 0x58u, sp + 0xc0u, x21, ss_vt, w20,
                                           0x0149f528ull, 0x0149f534ull, 0x0149f550ull,
                                           0x0149f590ull, 0x0149f5c4ull, 0x0149f5ccull);
                } else {
                    uint16_t m4 = m_ld16(m, x23 + 4u);
                    if ((m4 & bit) != 0u) {
                        m_st16(m, x23 + 4u, (uint16_t)(m4 & (uint16_t)~bit));
                        t47_0149f040_stop_slot(c, sp, sp + 0x58u, sp + 0xc0u, x21, ss_vt, w20,
                                               0x0149f148ull, 0x0149f154ull, 0x0149f170ull,
                                               0x0149f1b0ull, 0x0149f5c4ull, 0x0149f5ccull);
                    }
                }
                goto dtor_68;
            }

            c->x[0] = (uint64_t)x19_14598;
            c->x[1] = (uint64_t)(sp + 0x68u);
            c->x[2] = 0ull;
            t47_call(c, 0x01a0ead0ull, 0x0149f348ull);
            if ((c->x[0] & 1ull) != 0ull) {
                if (m_ld8(m, sp + 0x7cu) != 0u) {
                    uint16_t m2 = m_ld16(m, x23 + 2u);
                    if ((m2 & bit) != 0u) {
                        m_st16(m, x23 + 2u, (uint16_t)(m2 & (uint16_t)~bit));
                        t47_0149f040_stop_slot(c, sp, sp + 0x58u, sp + 0xc0u, x21, ss_vt, w20,
                                               0x0149f37cull, 0x0149f388ull, 0x0149f3a4ull,
                                               0x0149f3e4ull, 0x0149f418ull, 0x0149f420ull);
                    }
                    uint16_t m4 = m_ld16(m, x23 + 4u);
                    if ((m4 & bit) == 0u) {
                        m_st16(m, x23 + 4u, (uint16_t)(m4 | bit));
                        c->x[0] = (uint64_t)x19;
                        c->x[1] = (uint64_t)(sp + 0x68u);
                        c->x[2] = (uint64_t)m_ld8(m, sp + 0x7cu);
                        c->x[3] = 1ull;
                        c->x[4] = (uint64_t)w20;
                        t47_call(c, 0x014a2ac0ull, 0x0149f2acull);
                    }
                } else {
                    uint16_t m4 = m_ld16(m, x23 + 4u);
                    if ((m4 & bit) != 0u) {
                        m_st16(m, x23 + 4u, (uint16_t)(m4 & (uint16_t)~bit));
                        t47_0149f040_stop_slot(c, sp, sp + 0x58u, sp + 0xc0u, x21, ss_vt, w20,
                                               0x0149f1dcull, 0x0149f1e8ull, 0x0149f204ull,
                                               0x0149f244ull, 0x0149f278ull, 0x0149f280ull);
                    }
                    uint16_t m2 = m_ld16(m, x23 + 2u);
                    if ((m2 & bit) == 0u) {
                        m_st16(m, x23 + 2u, (uint16_t)(m2 | bit));
                        c->x[0] = (uint64_t)x19;
                        c->x[1] = (uint64_t)(sp + 0x68u);
                        c->x[2] = (uint64_t)m_ld8(m, sp + 0x7cu);
                        c->x[3] = 1ull;
                        c->x[4] = (uint64_t)w20;
                        t47_call(c, 0x014a2ac0ull, 0x0149f2acull);
                    }
                }
                goto dtor_68;
            }
        }

        // Inactive fallback
        {
            uint16_t m2 = m_ld16(m, x23 + 2u);
            if ((m2 & bit) != 0u) {
                m_st16(m, x23 + 2u, (uint16_t)(m2 & (uint16_t)~bit));
                t47_0149f040_stop_slot(c, sp, sp + 0x58u, sp + 0xc0u, x21, ss_vt, w20,
                                       0x0149f460ull, 0x0149f46cull, 0x0149f488ull,
                                       0x0149f4c8ull, 0x0149f4fcull, 0x0149f504ull);
            }
            uint16_t m4 = m_ld16(m, x23 + 4u);
            if ((m4 & bit) != 0u) {
                m_st16(m, x23 + 4u, (uint16_t)(m4 & (uint16_t)~bit));
                t47_0149f040_stop_slot(c, sp, sp + 0x58u, sp + 0xc0u, x21, ss_vt, w20,
                                       0x0149f528ull, 0x0149f534ull, 0x0149f550ull,
                                       0x0149f590ull, 0x0149f5c4ull, 0x0149f5ccull);
            }
        }

dtor_68:
        c->x[0] = (uint64_t)(sp + 0x68u);
        t47_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x0149f698ull);
    }

    uint16_t fl = m_ld16(m, x27);
    m_st16(m, x27, (uint16_t)(hidden_fl ? (fl | 0x40u) : (fl & (uint16_t)~0x40u)));
    c->sp = saved_sp;
}

// 6.4: 0x01954e00 (2 insns): Thunk +0x2d8 -> 0x0119d7e0
ACNH_HOT void hle_game_01954e00(Cpu *c) {
    c->x[0] = c->x[0] + 0x2d8ull;
    t47_tailcall(c, 0x0119d7e0ull);
}

// 6.5: 0x01954e10 (2 insns): Thunk +0x2d8 -> 0x0119d800
ACNH_HOT void hle_game_01954e10(Cpu *c) {
    c->x[0] = c->x[0] + 0x2d8ull;
    t47_tailcall(c, 0x0119d800ull);
}

// 6.6: 0x01885b50 (25 insns): Insect P2/P3 calc wrapper
ACNH_HOT void hle_game_01885b50(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q5: Insect P3 cadence matching 0x01885a70 P2 — offscreen > 14u -> 6 Hz (cad 5),
    // distant perched/stationary > 16u -> 15 Hz (cad 2); foreground flying & close stay 30 Hz!
    // Never skip initial state (x19+0x3e4 == 1) or during camera cut cooldown.
    if (acnh_perf_dense_island_active() &&
        acnh_perf_cpu_gov_level() >= 2u &&
        !acnh_perf_is_cam_cut_cooldown() &&
        t47_va_ok((uint64_t)x19, 0x3e8u) &&
        m_ld32(m, x19 + 0x3e4u) != 1u) {
        uint64_t act64 = m_ld64(m, x19 + 0x48u);
        if (t47_va_ok(act64, 0x70u)) {
            uint32_t act32 = (uint32_t)act64;
            uint64_t mc64  = m_ld64(m, act32 + 0x60u);
            uint64_t xf64  = m_ld64(m, x19 + 0x300u);
            if (xf64 == 0ull) {
                xf64 = m_ld64(m, act32 + 0x68u);
            }
            if (t47_va_ok(mc64, 0x900u) && t47_va_ok(xf64, 0x2d0u)) {
                T47CamXZ cam_xz;
                t47_read_live_cam_xz(m, &cam_xz);
                if (cam_xz.valid != 0) {
                    uint32_t xf32 = (uint32_t)xf64;
                    float ax = m_ldf32(m, xf32 + 0x278u);
                    float az = m_ldf32(m, xf32 + 0x280u);
                    if (isfinite(ax) && isfinite(az)) {
                        float dx = ax - cam_xz.tx;
                        float dz = az - cam_xz.tz;
                        float dist_sq = (dx * dx) + (dz * dz);
                        uint32_t mc_flags = m_ld32(m, (uint32_t)mc64 + 0x8f8u);
                        bool offscreen = ((mc_flags & 0x600u) == 0u);
                        uint32_t cur_frame = acnh_perf_get_frame_count32();
                        bool skip_p3 = false;
                        if (offscreen && dist_sq > 196.0f) {
                            skip_p3 = ((((act32 >> 6) + cur_frame) % 5u) != 0u);
                        } else if (!offscreen && dist_sq > 256.0f) {
                            bool stationary =
                                m_ldf32(m, xf32 + 0x290u) == 0.0f &&
                                m_ld32(m, xf32 + 0x2c8u) == 0u &&
                                m_ld32(m, xf32 + 0x278u) == m_ld32(m, xf32 + 0x284u) &&
                                m_ld32(m, xf32 + 0x27cu) == m_ld32(m, xf32 + 0x288u) &&
                                m_ld32(m, xf32 + 0x280u) == m_ld32(m, xf32 + 0x28cu);
                            if (stationary) {
                                skip_p3 = ((((act32 >> 6) + cur_frame) & 1u) != 0u);
                            }
                        }
                        if (skip_p3) {
                            c->sp = saved_sp;
                            return;
                        }
                    }
                }
            }
        }
    }
#endif

    t47_call(c, 0x018d9090ull, 0x01885b64ull);

    if (m_ldp32(m, x19 + 0x3d0u) == 0u) {
        c->sp = saved_sp;
        return;
    }

    c->x[0] = (uint64_t)x19;
    t47_call(c, 0x01884fb0ull, 0x01885b74ull);

    uint64_t p3d0 = m_ld64(m, x19 + 0x3d0u);
    if (p3d0 == 0ull) {
        c->sp = saved_sp;
        return;
    }

    c->x[0] = p3d0;
    t47_call_hle(c, hle_game_01954e00, 0x01954e00ull, 0x01885b80ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->sp = saved_sp;
        return;
    }

    c->x[0] = m_ld64(m, x19 + 0x3d0u);
    t47_call_hle(c, hle_game_01954e10, 0x01954e10ull, 0x01885b8cull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->sp = saved_sp;
        return;
    }

    if (m_ld8(m, x19 + 0x432u) != 0u) {
        c->sp = saved_sp;
        return;
    }

    c->x[0] = m_ld64(m, x19 + 0x3d0u);
    c->sp = saved_sp;
    t47_tailcall(c, 0x01954e80ull);
}

// ============================================================================
// Registration Table (50 PCs)
// ============================================================================

static const GameHotHleEntry g_t47_p23_as_k_table[] = {
    // Group 1 — AS Driver Pack (7 PCs)
    { 0x02f3d0c0u, hle_game_02f3d0c0, "game_02f3d0c0_ASClipNode_calc" },
    { 0x02f353d0u, hle_game_02f353d0, "game_02f353d0_ASNode_updateClipTime" },
    { 0x02f2a620u, hle_game_02f2a620, "game_02f2a620_ASClip_isFinished" },
    { 0x02f2a850u, hle_game_02f2a850, "game_02f2a850_ASClip_calcFrameFromRatio" },
    { 0x02f2a8a0u, hle_game_02f2a8a0, "game_02f2a8a0_ASClip_setFrame" },
    { 0x02f2a780u, hle_game_02f2a780, "game_02f2a780_ASClip_constTrue" },
    { 0x02f2a500u, hle_game_02f2a500, "game_02f2a500_ASClip_advanceFrame" },
    // Group 2 — Core-2 Guest `aal` Audio Worker Pack (13 PCs)
    { 0x02b89090u, hle_game_02b89090, "game_02b89090_aal_SoundInst_calcVoice" },
    { 0x02b9fe30u, hle_game_02b9fe30, "game_02b9fe30_aal_BusBitset_test" },
    { 0x02c4a900u, hle_game_02c4a900, "game_02c4a900_aal_Emitter_calc" },
    { 0x02c4b3e0u, hle_game_02c4b3e0, "game_02c4b3e0_aal_EmitterVoice_step" },
    { 0x02b9c7d0u, hle_game_02b9c7d0, "game_02b9c7d0_aal_isNewAudioBackend" },
    { 0x02b90c00u, hle_game_02b90c00, "game_02b90c00_aal_System_getMasterParam" },
    { 0x02ba1af0u, hle_game_02ba1af0, "game_02ba1af0_aal_Voice_getSubHandle" },
    { 0x02b8c910u, hle_game_02b8c910, "game_02b8c910_aal_SoundVoice_isFlag5" },
    { 0x02ba1a70u, hle_game_02ba1a70, "game_02ba1a70_aal_Voice_isPlaying" },
    { 0x02ba1a20u, hle_game_02ba1a20, "game_02ba1a20_aal_Voice_setGain" },
    { 0x02ba17b0u, hle_game_02ba17b0, "game_02ba17b0_aal_Voice_setPitch" },
    { 0x02b89fe0u, hle_game_02b89fe0, "game_02b89fe0_aal_SoundInst_calcParams" },
    { 0x02c56a80u, hle_game_02c56a80, "game_02c56a80_aal_Handle_getVtable20" },
    // Group 3 — 0x02155650 Scene Visitor Chain (5 PCs)
    { 0x02154c20u, hle_game_02154c20, "game_02154c20_StateReset_vcall1e0" },
    { 0x02155470u, hle_game_02155470, "game_02155470_SceneVisitor_dispatch" },
    { 0x02681430u, hle_game_02681430, "game_02681430_SceneRoot_visitLocked" },
    { 0x026801e0u, hle_game_026801e0, "game_026801e0_SceneGroup_visitLocked" },
    { 0x0267ead0u, hle_game_0267ead0, "game_0267ead0_SceneNode_visitRecursive" },
    // Group 4 — 0x01055e20 Real COLD Callee Chain (4 PCs)
    { 0x010c6870u, hle_game_010c6870, "game_010c6870_AsyncTask_pollCleanup" },
    { 0x010c7c00u, hle_game_010c7c00, "game_010c7c00_TaskMgr_releaseTask" },
    { 0x010c6980u, hle_game_010c6980, "game_010c6980_TaskHandle_isActive" },
    { 0x031ed6c0u, hle_game_031ed6c0, "game_031ed6c0_TaskFlag_bit1" },
    // Group 5 — `grp` Player P2/P3 Un-HLE'd Callees (15 PCs)
    { 0x010b2d70u, hle_game_010b2d70, "game_010b2d70_WindOBB_test" },
    { 0x010b2ed0u, hle_game_010b2ed0, "game_010b2ed0_WindOBB_shapeTypeTbl" },
    { 0x01e16570u, hle_game_01e16570, "game_01e16570_Player_checkStepWater" },
    { 0x01e167e0u, hle_game_01e167e0, "game_01e167e0_Player_findJumpLanding" },
    { 0x01e7a090u, hle_game_01e7a090, "game_01e7a090_Player_flagQuery" },
    { 0x01e8b200u, hle_game_01e8b200, "game_01e8b200_GlobalAABB2D_contains" },
    { 0x01e5a560u, hle_game_01e5a560, "game_01e5a560_Player_calcP2Thunk" },
    { 0x02f520d0u, hle_game_02f520d0, "game_02f520d0_ArrayStride88_get" },
    { 0x01db3210u, hle_game_01db3210, "game_01db3210_PlayerP2_checkFlag4" },
    { 0x01db2b40u, hle_game_01db2b40, "game_01db2b40_PlayerP2_checkFlag30" },
    { 0x01db35d0u, hle_game_01db35d0, "game_01db35d0_PlayerP2_checkFlag31" },
    { 0x01db37b0u, hle_game_01db37b0, "game_01db37b0_PlayerP2_checkFlag33" },
    { 0x01dc80a0u, hle_game_01dc80a0, "game_01dc80a0_Player_stateIsZero" },
    { 0x01da7b10u, hle_game_01da7b10, "game_01da7b10_Player_getSub15e8" },
    { 0x01e6f350u, hle_game_01e6f350, "game_01e6f350_SaveFlagBitsetA_get" },
    { 0x01e70590u, hle_game_01e70590, "game_01e70590_SaveFlagBitsetB_get" },
    // Group 6 — `nongrp` FieldObj / Insect P2/P3 Components (10 PCs)
    { 0x01493960u, hle_game_01493960, "game_01493960_FieldObj_calcArray" },
    { 0x014ac500u, hle_game_014ac500, "game_014ac500_FieldObj_zeroBuf2400" },
    { 0x0149e6a0u, hle_game_0149e6a0, "game_0149e6a0_FieldObj_decayTimers" },
    { 0x0149e8b0u, hle_game_0149e8b0, "game_0149e8b0_FieldObjSubMgr_updatePlayerTrackers" },
    { 0x0149ed60u, hle_game_0149ed60, "game_0149ed60_FieldObjSubMgr_updateCameraFocus" },
    { 0x0149ef40u, hle_game_0149ef40, "game_0149ef40_FieldObjSubMgr_updateEntryEffects" },
    { 0x0149f040u, hle_game_0149f040, "game_0149f040_FieldObjSubMgr_update8SoundEmitters" },
    { 0x01885b50u, hle_game_01885b50, "game_01885b50_Insect_calcP2Wrap" },
    { 0x01954e00u, hle_game_01954e00, "game_01954e00_InsectSub_thunk7e0" },
    { 0x01954e10u, hle_game_01954e10, "game_01954e10_InsectSub_thunk800" },
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_M)
    { 0x014939e0u, hle_game_014939e0, "game_014939e0_FieldObjEntry_calcPhase2" },
    { 0x014a9470u, hle_game_014a9470, "game_014a9470_FieldObjSubMgr_findPlayerTracker" },
#endif
};

const GameHotHleEntry *game_hot_hle_t47_p23_as_k_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_t47_p23_as_k_table) / sizeof(g_t47_p23_as_k_table[0]));
    }
    return g_t47_p23_as_k_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void register_game_hot_hle_t47_p23_as_k(void) {
    uint32_t count = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t47_p23_as_k_entries(&count);
    for (uint32_t i = 0u; i < count; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}

void game_hot_hle_t47_p23_as_k_register(void) {
    register_game_hot_hle_t47_p23_as_k();
}
#endif
