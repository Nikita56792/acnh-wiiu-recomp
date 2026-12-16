// Native C HLE implementations of Tier-46 (Wave K Eng 5) ACNH v1.0.0 Core 1 Walking & Phase-0 Pack:
//   Group 1 — 6 FieldCol Walking Sibling Queries:
//     0x01178cd0, 0x01179310, 0x01178050, 0x0117abf0, 0x01174c90, 0x01181dd0
//   Group 2 — 0x017c2d00 Bit-6/Probe Callees (12 PCs) + Player Walking SM Handlers (4 PCs):
//     0x01a13760, 0x01a13820, 0x0163d660, 0x0152bc00, 0x0152c950, 0x0152c960,
//     0x0152c970, 0x0152c9b0, 0x0152b3a0, 0x01186960, 0x011869e0, 0x011875b0,
//     0x017c0c50, 0x01da82e0, 0x01e1ac10, 0x01e9b2e0
//   Group 3 — PlayerBase (8), FieldGridCull (3), Insect 0x01899e70 (12), PlayerSub 0x01dbb050 (7):
//     0x01da5a90, 0x01daaad0, 0x01daabe0, 0x01daadf0, 0x01dab080, 0x01dab4d0, 0x017f60c0, 0x017be3e0,
//     0x01618b30, 0x0161a080, 0x0161a3b0,
//     0x0189a7c0, 0x0189aa50, 0x0189ac50, 0x018857a0, 0x01886ec0, 0x01886ee0,
//     0x01197f00, 0x01197f10, 0x01197f20, 0x018d8c70, 0x0101caa0, 0x01954e20,
//     0x01dbd0f0, 0x01dbce10, 0x01dbab30, 0x01db89c0, 0x0113c440, 0x01064a20, 0x017f42f0
//   Group 4 — Phase-0 Callees (9 COLD + 3 HOT):
//     0x017d0be0, 0x017d1150, 0x017d1710, 0x01c62200, 0x01c62830, 0x01c634f0,
//     0x01c63ed0, 0x017cfaf0, 0x01759730, 0x02ab6310, 0x02ab6da0, 0x02665500
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso.
// ZERO unintended FMA (-ffp-contract=off + pragma FP_CONTRACT OFF); ZERO FMA instructions in all 64 targets.
// ZERO lwarx/stwcx. or 64-bit atomics emitted in this TU.
// ZERO __thread / TLS variables.
// ZERO eieio / dcbt / dcbtst / dcbi instructions.
// ZERO undefined weak relocations (every weak external import carries a fallback body).
// All callee-saved guest registers (x[19]..x[29], x[30], d[8]..d[15], sp) are strictly preserved.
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

#ifdef __WIIU__
extern float __ieee754_sqrtf(float);
static inline float t46_sqrtf(float x) { return __ieee754_sqrtf(x); }
#else
static inline float t46_sqrtf(float x) { return sqrtf(x); }
#endif

// ============================================================================
// Forward declarations for all 64 exported T46 HLE functions & registration
// ============================================================================
// Group 1 — FieldCol Walking Siblings (6 PCs)
void hle_game_01178cd0(Cpu *c);
void hle_game_01179310(Cpu *c);
void hle_game_01178050(Cpu *c);
void hle_game_0117abf0(Cpu *c);
void hle_game_01174c90(Cpu *c);
void hle_game_01181dd0(Cpu *c);
// Group 2 — 0x017c2d00 Bit-6/Probe Callees (12 PCs) + Player Walking SM Handlers (4 PCs)
void hle_game_01a13760(Cpu *c);
void hle_game_01a13820(Cpu *c);
void hle_game_0163d660(Cpu *c);
void hle_game_0152bc00(Cpu *c);
void hle_game_0152c950(Cpu *c);
void hle_game_0152c960(Cpu *c);
void hle_game_0152c970(Cpu *c);
void hle_game_0152c9b0(Cpu *c);
void hle_game_0152b3a0(Cpu *c);
void hle_game_01186960(Cpu *c);
void hle_game_011869e0(Cpu *c);
void hle_game_01187240(Cpu *c);
void hle_game_011875b0(Cpu *c);
void hle_game_017bcec0(Cpu *c);
void hle_game_017c0c50(Cpu *c);
void hle_game_017c0fe0(Cpu *c);
void hle_game_017c5740(Cpu *c);
void hle_game_01da82e0(Cpu *c);
void hle_game_01e1ac10(Cpu *c);
void hle_game_01e9b2e0(Cpu *c);
// Group 3 — PlayerBase (8), FieldGridCull (3), Insect (12), PlayerSub (7)
void hle_game_01da5a90(Cpu *c);
void hle_game_01daaad0(Cpu *c);
void hle_game_01daabe0(Cpu *c);
void hle_game_01daadf0(Cpu *c);
void hle_game_01dab080(Cpu *c);
void hle_game_01dab4d0(Cpu *c);
void hle_game_017f60c0(Cpu *c);
void hle_game_017be3e0(Cpu *c);
void hle_game_01618b30(Cpu *c);
void hle_game_0161a080(Cpu *c);
void hle_game_0161a3b0(Cpu *c);
void hle_game_0189a7c0(Cpu *c);
void hle_game_0189aa50(Cpu *c);
void hle_game_0189ac50(Cpu *c);
void hle_game_018857a0(Cpu *c);
void hle_game_01886ec0(Cpu *c);
void hle_game_01886ee0(Cpu *c);
void hle_game_01197f00(Cpu *c);
void hle_game_01197f10(Cpu *c);
void hle_game_01197f20(Cpu *c);
void hle_game_018d8c70(Cpu *c);
void hle_game_0101caa0(Cpu *c);
void hle_game_01954e20(Cpu *c);
void hle_game_01dbd0f0(Cpu *c);
void hle_game_01dbce10(Cpu *c);
void hle_game_01dbab30(Cpu *c);
void hle_game_01db89c0(Cpu *c);
void hle_game_0113c440(Cpu *c);
void hle_game_01064a20(Cpu *c);
void hle_game_017f42f0(Cpu *c);
// Group 4 — Phase-0 Callees (9 COLD + 3 HOT)
void hle_game_017d0be0(Cpu *c);
void hle_game_017d1150(Cpu *c);
void hle_game_017d1710(Cpu *c);
void hle_game_01c62200(Cpu *c);
void hle_game_01c62830(Cpu *c);
void hle_game_01c634f0(Cpu *c);
void hle_game_01c63ed0(Cpu *c);
void hle_game_017cfaf0(Cpu *c);
void hle_game_01759730(Cpu *c);
void hle_game_02ab6310(Cpu *c);
void hle_game_02ab6da0(Cpu *c);
void hle_game_02665500(Cpu *c);

const GameHotHleEntry *game_hot_hle_t46_p1_walk_k_entries(uint32_t *out_count);
#ifndef GAME_HOT_HLE_STANDALONE
void register_game_hot_hle_t46_p1_walk_k(void);
void game_hot_hle_t46_p1_walk_k_register(void);
#endif

// ============================================================================
// Common endian-safe memory, float, and dispatch helpers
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

// Exact ARM64 FMIN Sd, Sn, Sm (propagates quieted NaN, -0.0 < +0.0)
ACNH_ALWAYS_INLINE float arm_fmin_f32(float a, float b) {
    if (a != a) return u32_to_f32(f32_to_u32(a) | 0x00400000u);
    if (b != b) return u32_to_f32(f32_to_u32(b) | 0x00400000u);
    if (a == 0.0f && b == 0.0f) {
        return ((f32_to_u32(a) | f32_to_u32(b)) & 0x80000000u) ? -0.0f : 0.0f;
    }
    return (a < b) ? a : b;
}

// Exact AArch64 FCVTZS Wd, Sn (32-bit signed int, round toward zero, saturate, NaN -> 0)
ACNH_ALWAYS_INLINE int32_t arm_fcvtzs_i32(float f) {
    if (f != f) return 0;
    if (f >= 2147483648.0f) return INT32_MAX;
    if (f <= -2147483648.0f) return INT32_MIN;
    return (int32_t)f;
}

// Exact AArch64 FCVTZS Xd, Sn (64-bit signed int, round toward zero, saturate, NaN -> 0)
ACNH_ALWAYS_INLINE int64_t arm_fcvtzs_i64(float f) {
    if (f != f) return 0;
    if (f >= 9223372036854775808.0f) return INT64_MAX;
    if (f <= -9223372036854775808.0f) return INT64_MIN;
    return (int64_t)f;
}

// Exact AArch64 `fneg s1, s0; fcmp s0, #0.0; fcsel sd, s1, s0, lt`
// Note: preserves sign of -0.0 (not < 0.0) and leaves NaN untouched (not < 0.0)
ACNH_ALWAYS_INLINE float arm_fcmp_abs_f32(float x) {
    return (x < 0.0f) ? arm_fneg_f32(x) : x;
}

ACNH_ALWAYS_INLINE void v_set_u32_zero_hi(Cpu *c, uint32_t reg, uint32_t bits) {
    uint8_t *dst = c->v[reg].b;
    le_st32(dst, bits);
    *(acnh_u32u *)(dst + 4) = 0u;
    *(acnh_u64u *)(dst + 8) = 0ull;
}

ACNH_ALWAYS_INLINE void v_setf32_zero_hi(Cpu *c, uint32_t reg, float f) {
    v_set_u32_zero_hi(c, reg, f32_to_u32(f));
}

ACNH_ALWAYS_INLINE float v_get_f32(const Cpu *c, uint32_t reg) {
    return u32_to_f32(le_ld32(c->v[reg].b));
}

// Exact ARM64 acquire-load byte without lwarx/stwcx.
ACNH_ALWAYS_INLINE uint8_t t46_ldarb(const uint8_t *m, uint32_t a) {
    uint8_t v = m_ld8(m, a);
#if defined(__PPC__) && !defined(__PPC64__)
    __asm__ volatile("isync" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
    return v;
}

static __attribute__((noinline)) void t46_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

static __attribute__((noinline)) void t46_tailcall(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

// Weak fallback definitions for cross-TU HLEs (0 undefined weak relocations on Wii U!)
#ifndef GAME_HOT_HLE_STANDALONE
#define T46_WEAK_EXT(hex, addr)                                         \
    __attribute__((weak)) void hle_game_##hex(Cpu *c) {                 \
        t46_call(c, (addr), c->x[30]);                                  \
    }
T46_WEAK_EXT(0101c3a0, 0x0101c3a0ull)
T46_WEAK_EXT(0101c6a0, 0x0101c6a0ull)
T46_WEAK_EXT(0101c780, 0x0101c780ull)
T46_WEAK_EXT(0101cb70, 0x0101cb70ull)
T46_WEAK_EXT(0103fa40, 0x0103fa40ull)
T46_WEAK_EXT(0103fcc0, 0x0103fcc0ull)
T46_WEAK_EXT(01043de0, 0x01043de0ull)
T46_WEAK_EXT(01044be0, 0x01044be0ull)
T46_WEAK_EXT(01046c90, 0x01046c90ull)
T46_WEAK_EXT(01046e10, 0x01046e10ull)
T46_WEAK_EXT(01047080, 0x01047080ull)
T46_WEAK_EXT(01047130, 0x01047130ull)
T46_WEAK_EXT(01157270, 0x01157270ull)
T46_WEAK_EXT(01162dc0, 0x01162dc0ull)
T46_WEAK_EXT(01176fd0, 0x01176fd0ull)
T46_WEAK_EXT(011771f0, 0x011771f0ull)
T46_WEAK_EXT(01177410, 0x01177410ull)
T46_WEAK_EXT(01177630, 0x01177630ull)
T46_WEAK_EXT(01177850, 0x01177850ull)
T46_WEAK_EXT(01177a50, 0x01177a50ull)
T46_WEAK_EXT(01177c50, 0x01177c50ull)
T46_WEAK_EXT(01186a40, 0x01186a40ull)
T46_WEAK_EXT(01186a50, 0x01186a50ull)
T46_WEAK_EXT(01186b00, 0x01186b00ull)
T46_WEAK_EXT(01186c30, 0x01186c30ull)
T46_WEAK_EXT(01186c40, 0x01186c40ull)
T46_WEAK_EXT(01186c50, 0x01186c50ull)
T46_WEAK_EXT(01186d10, 0x01186d10ull)
T46_WEAK_EXT(0152b260, 0x0152b260ull)
T46_WEAK_EXT(0152b280, 0x0152b280ull)
T46_WEAK_EXT(0152b3e0, 0x0152b3e0ull)
T46_WEAK_EXT(01759810, 0x01759810ull)
T46_WEAK_EXT(017599f0, 0x017599f0ull)
T46_WEAK_EXT(017bc0b0, 0x017bc0b0ull)
T46_WEAK_EXT(017bccf0, 0x017bccf0ull)
T46_WEAK_EXT(017bd740, 0x017bd740ull)
T46_WEAK_EXT(017c2d00, 0x017c2d00ull)
T46_WEAK_EXT(017cc070, 0x017cc070ull)
T46_WEAK_EXT(017cf9a0, 0x017cf9a0ull)
T46_WEAK_EXT(017d04a0, 0x017d04a0ull)
T46_WEAK_EXT(017d1030, 0x017d1030ull)
T46_WEAK_EXT(017d1e60, 0x017d1e60ull)
T46_WEAK_EXT(017d35e0, 0x017d35e0ull)
T46_WEAK_EXT(01885de0, 0x01885de0ull)
T46_WEAK_EXT(01a9c290, 0x01a9c290ull)
T46_WEAK_EXT(01a9f670, 0x01a9f670ull)
T46_WEAK_EXT(01da3fb0, 0x01da3fb0ull)
T46_WEAK_EXT(01da3fc0, 0x01da3fc0ull)
T46_WEAK_EXT(01da4020, 0x01da4020ull)
T46_WEAK_EXT(01da7b20, 0x01da7b20ull)
T46_WEAK_EXT(01db8cd0, 0x01db8cd0ull)
T46_WEAK_EXT(01dd5bf0, 0x01dd5bf0ull)
T46_WEAK_EXT(01e6fb50, 0x01e6fb50ull)
T46_WEAK_EXT(01e712f0, 0x01e712f0ull)
T46_WEAK_EXT(01e99b10, 0x01e99b10ull)
T46_WEAK_EXT(01f589b0, 0x01f589b0ull)
T46_WEAK_EXT(01f589e0, 0x01f589e0ull)
T46_WEAK_EXT(01f58d00, 0x01f58d00ull)
T46_WEAK_EXT(01f59280, 0x01f59280ull)
T46_WEAK_EXT(02967c40, 0x02967c40ull)
T46_WEAK_EXT(02967c60, 0x02967c60ull)
T46_WEAK_EXT(029aa0e0, 0x029aa0e0ull)
T46_WEAK_EXT(02ab6ad0, 0x02ab6ad0ull)
T46_WEAK_EXT(02ab6e20, 0x02ab6e20ull)
T46_WEAK_EXT(02f068d0, 0x02f068d0ull)
T46_WEAK_EXT(0320e5c0, 0x0320e5c0ull)
// Wave M T50 direct-C callees
T46_WEAK_EXT(01a14d00, 0x01a14d00ull)
T46_WEAK_EXT(01dacb10, 0x01dacb10ull)
T46_WEAK_EXT(01e1a4d0, 0x01e1a4d0ull)
T46_WEAK_EXT(01e2c510, 0x01e2c510ull)
T46_WEAK_EXT(01e9ec80, 0x01e9ec80ull)
T46_WEAK_EXT(01e9eff0, 0x01e9eff0ull)
T46_WEAK_EXT(01ea7780, 0x01ea7780ull)
T46_WEAK_EXT(01f58f20, 0x01f58f20ull)
#undef T46_WEAK_EXT

ACNH_ALWAYS_INLINE void t46_call_ext(Cpu *c, void (*fn)(Cpu *), uint64_t addr, uint64_t ret_lr) {
    (void)addr;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t46_tailcall_ext(Cpu *c, void (*fn)(Cpu *), uint64_t addr) {
    (void)addr;
    fn(c);
}
#else
#define t46_call_ext(c, fn, addr, ret_lr) t46_call((c), (addr), (ret_lr))
#define t46_tailcall_ext(c, fn, addr)     t46_tailcall((c), (addr))
#endif

// Exact ARM64 fsqrt + NaN fallback to libm sqrtf (0x0320e570)
static inline float t46_fsqrt_checked(Cpu *c, float x, uint64_t ret_lr) {
    float r = t46_sqrtf(x);
    if (r != r) {
        v_setf32_zero_hi(c, 0u, x);
        t46_call(c, 0x0320e570ull, ret_lr);
        r = v_get_f32(c, 0u);
    }
    return r;
}

// Exact sead::SafeString length helper matching the unrolled 3-byte loop (max 0x80000)
static inline uint32_t t46_safestr_len_3x(const uint8_t *m, uint32_t s_va, uint8_t nul) {
    uint64_t idx = 0u;
    for (;;) {
        if (m_ld8(m, s_va + (uint32_t)idx) == nul) return (uint32_t)idx;
        if (m_ld8(m, s_va + (uint32_t)idx + 1u) == nul) return (uint32_t)(idx + 1u);
        if (m_ld8(m, s_va + (uint32_t)idx + 2u) == nul) return (uint32_t)(idx + 2u);
        uint64_t chk = idx + 2u;
        idx += 3u;
        if ((chk >> 19) != 0u) return 0u;
    }
}

// Exact sead::SafeString length helper matching the unrolled 2-byte loop (max 0x80000)
static inline uint32_t t46_safestr_len_2x(const uint8_t *m, uint32_t s_va, uint8_t nul) {
    if (m_ld8(m, s_va) == nul) return 0u;
    uint64_t idx = 0u;
    for (;;) {
        if ((idx >> 19) != 0u) return 0u;
        if (m_ld8(m, s_va + (uint32_t)idx + 1u) == nul) return (uint32_t)(idx + 1u);
        idx += 2u;
        if (m_ld8(m, s_va + (uint32_t)idx) == nul) return (uint32_t)idx;
    }
}

// Exact sead::SafeString equality check matching the 0x80001-bound 2x/3x loop
static inline int t46_safestr_eq_2x(const uint8_t *m, uint32_t a_va, uint32_t b_va, uint8_t nul) {
    if (a_va == b_va) return 1;
    uint64_t i = 0u;
    for (;;) {
        uint8_t ca = m_ld8(m, a_va + (uint32_t)i);
        uint8_t cb = m_ld8(m, b_va + (uint32_t)i);
        if (ca != cb) return 0;
        if (ca == nul) return 1;
        if (i + 1u >= 0x80001ull) return 0;
        uint8_t ca1 = m_ld8(m, a_va + (uint32_t)i + 1u);
        uint8_t cb1 = m_ld8(m, b_va + (uint32_t)i + 1u);
        if (ca1 != cb1) return 0;
        if (ca1 == nul) return 1;
        i += 2u;
    }
}

// Exact sead::SafeString equality check matching the 3x loop (bound 0x80001 or <= 0x80000)
static inline int t46_safestr_eq_3x(const uint8_t *m, uint32_t a_va, uint32_t b_va, uint8_t nul, uint64_t limit) {
    if (a_va == b_va) return 1;
    uint64_t i = 0u;
    for (;;) {
        uint8_t c0a = m_ld8(m, a_va + (uint32_t)i);
        uint8_t c0b = m_ld8(m, b_va + (uint32_t)i);
        if (c0a != c0b) return 0;
        if (c0a == nul) return 1;
        uint8_t c1a = m_ld8(m, a_va + (uint32_t)i + 1u);
        uint8_t c1b = m_ld8(m, b_va + (uint32_t)i + 1u);
        if (c1a != c1b) return 0;
        if (c1a == nul) return 1;
        uint8_t c2a = m_ld8(m, a_va + (uint32_t)i + 2u);
        uint8_t c2b = m_ld8(m, b_va + (uint32_t)i + 2u);
        if (c2a != c2b) return 0;
        if (c2a == nul) return 1;
        i += 3u;
        if (i >= limit) return 0;
    }
}

// Exact C++ static RTTI guard init helper (eliminates lwarx/stwcx., uses ldarb acquire fence)
static inline void t46_init_rtti_guard(
    Cpu *c, uint32_t guard_va, uint32_t obj_va, uint64_t vtbl_val,
    uint64_t lr_acq, uint64_t lr_rel) {
    uint8_t *m = c->mem;
    if ((t46_ldarb(m, guard_va) & 1u) == 0u) {
        c->x[0] = (uint64_t)guard_va;
        t46_call(c, 0x0320e3e0ull, lr_acq);
        if ((uint32_t)c->x[0] != 0u) {
            m_st64(m, obj_va, vtbl_val);
            c->x[0] = (uint64_t)guard_va;
            t46_call(c, 0x0320e3f0ull, lr_rel);
        }
    }
}

// Exact sead::BufferedSafeString::copy helper (memcpy + null terminator)
static inline void t46_bufstr_copy(
    Cpu *c, uint32_t dst_buf, uint32_t dst_cap, uint32_t src_str_obj,
    uint8_t nul, uint64_t lr_v1, uint64_t lr_v2, uint64_t lr_memcpy) {
    uint8_t *m = c->mem;
    uint64_t fn1 = m_ld64(m, m_ldp32(m, src_str_obj) + 0x18u);
    c->x[0] = (uint64_t)src_str_obj;
    t46_call(c, fn1, lr_v1);
    uint32_t src_ptr = m_ldp32(m, src_str_obj + 8u);
    if (dst_buf == src_ptr) return;
    uint64_t fn2 = m_ld64(m, m_ldp32(m, src_str_obj) + 0x18u);
    c->x[0] = (uint64_t)src_str_obj;
    t46_call(c, fn2, lr_v2);
    uint32_t src_len_ptr = m_ldp32(m, src_str_obj + 8u);
    uint32_t slen = t46_safestr_len_3x(m, src_len_ptr, nul);
    int32_t cap_i = (int32_t)dst_cap;
    int32_t n_i = ((int32_t)slen < cap_i) ? (int32_t)slen : (cap_i - 1);
    c->x[0] = (uint64_t)dst_buf;
    c->x[1] = (uint64_t)src_ptr;
    c->x[2] = (uint64_t)(int64_t)n_i;
    t46_call(c, 0x0320e430ull, lr_memcpy);
    m_st8(m, (uint32_t)((int64_t)dst_buf + (int64_t)n_i), nul);
}

// ============================================================================
// Group 1 — 6 FieldCol Walking Sibling Queries
//   0x01178cd0, 0x01179310, 0x01178050, 0x0117abf0, 0x01174c90, 0x01181dd0
// ============================================================================

static inline uint32_t t46_fc_base_u8(const uint8_t *m, uint32_t self, uint32_t unit_va, uint32_t off) {
    int32_t tx = (int32_t)m_ld32(m, unit_va + 8u);
    if (tx < 0) return 0u;
    int32_t tz = (int32_t)m_ld32(m, unit_va + 0xcu);
    if (tz < 0) return 0u;
    uint32_t w = m_ld32(m, self + 0x30u);
    if (w <= (uint32_t)tx) return 0u;
    uint32_t h = m_ld32(m, self + 0x34u);
    if (h <= (uint32_t)tz) return 0u;
    uint32_t idx = w * (uint32_t)tz + (uint32_t)tx;
    if (m_ld32(m, self + 0x40u) <= idx) return 0u;
    uint64_t base = m_ld64(m, self + 0x48u);
    uint64_t ptr = (uint64_t)((int64_t)(int32_t)idx * 0x34ll + (int64_t)base);
    if (ptr == 0ull) return 0u;
    return m_ld8(m, (uint32_t)ptr + off);
}

static inline uint32_t t46_fc_ovl_u8(const uint8_t *m, uint32_t self, uint32_t unit_va, uint32_t off) {
    int32_t tx = (int32_t)m_ld32(m, unit_va + 8u);
    if (tx < 0) return 0u;
    int32_t tz = (int32_t)m_ld32(m, unit_va + 0xcu);
    if (tz < 0) return 0u;
    uint32_t w = m_ld32(m, self + 0x30u);
    if (w <= (uint32_t)tx) return 0u;
    uint32_t h = m_ld32(m, self + 0x34u);
    if (h <= (uint32_t)tz) return 0u;
    uint32_t idx = w * (uint32_t)tz + (uint32_t)tx;
    uint64_t base58 = m_ld64(m, self + 0x58u);
    uint64_t ovl = 0ull;
    if (base58 != 0ull && m_ld32(m, self + 0x50u) > idx) {
        ovl = (uint64_t)((int64_t)(int32_t)idx * 0x34ll + (int64_t)base58);
    }
    uint64_t bas = 0ull;
    if (m_ld32(m, self + 0x40u) > idx) {
        bas = (uint64_t)((int64_t)(int32_t)idx * 0x34ll + (int64_t)m_ld64(m, self + 0x48u));
    }
    if (ovl != 0ull) {
        uint8_t b = m_ld8(m, (uint32_t)ovl + off);
        if (b != 7u) return b;
    }
    return (bas != 0ull) ? (uint32_t)m_ld8(m, (uint32_t)bas + off) : 0u;
}

// Parameterized helper for the 4 identical 397-399i FieldCol internal-edge twins:
//   0x01178cd0 (0x31, 0x32), 0x01179310 (0x32, 0x31), 0x01178050 (0x30, 0x31), 0x0117abf0 (0x30, 0x33)
static inline void t46_fc_classify_internal_edge(
    Cpu *c, uint32_t off_a, uint32_t off_b,
    void (*fn_chk1_ext)(Cpu *), uint64_t fn_chk1,
    void (*fn_chk2_ext)(Cpu *), uint64_t fn_chk2,
    uint64_t lr_a40, uint64_t lr_a50, uint64_t lr_chk1, uint64_t lr_chk2,
    uint64_t lr_b00_1, uint64_t lr_b00_2,
    uint64_t lr_c40, uint64_t lr_c50,
    uint64_t lr_c30_1, uint64_t lr_c30_2) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp_va;

    uint32_t w21 = 0u;
    m_st32(m, sp_va + 0x18u, t46_fc_base_u8(m, x19, x20, off_a));
    c->x[0] = (uint64_t)(sp_va + 0x18u);
    t46_call_ext(c, hle_game_01186a40, 0x01186a40ull, lr_a40);
    if ((c->x[0] & 1ull) != 0ull) {
        m_st32(m, sp_va + 8u, t46_fc_base_u8(m, x19, x20, off_b));
        c->x[0] = (uint64_t)(sp_va + 8u);
        t46_call_ext(c, hle_game_01186a50, 0x01186a50ull, lr_a50);
        if ((c->x[0] & 1ull) != 0ull) {
            w21 = 1u;
            goto check_water;
        }
    }

    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)x20;
    t46_call_ext(c, fn_chk1_ext, fn_chk1, lr_chk1);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)x20;
        t46_call_ext(c, fn_chk2_ext, fn_chk2, lr_chk2);
        if ((c->x[0] & 1ull) != 0ull) w21 = 1u;
    }

check_water:
    m_st32(m, sp_va + 0x18u, t46_fc_ovl_u8(m, x19, x20, off_b));
    c->x[0] = (uint64_t)(sp_va + 0x18u);
    t46_call_ext(c, hle_game_01186b00, 0x01186b00ull, lr_b00_1);
    if ((c->x[0] & 1ull) != 0ull) {
        m_st32(m, sp_va + 8u, t46_fc_ovl_u8(m, x19, x20, off_a));
        c->x[0] = (uint64_t)(sp_va + 8u);
        t46_call_ext(c, hle_game_01186b00, 0x01186b00ull, lr_b00_2);
        if ((c->x[0] & 1ull) == 0ull) w21 = 2u;
    }

    m_st32(m, sp_va + 0x18u, t46_fc_ovl_u8(m, x19, x20, off_b));
    c->x[0] = (uint64_t)(sp_va + 0x18u);
    t46_call_ext(c, hle_game_01186c40, 0x01186c40ull, lr_c40);
    if ((c->x[0] & 1ull) != 0ull) {
        m_st32(m, sp_va + 8u, t46_fc_ovl_u8(m, x19, x20, off_a));
        c->x[0] = (uint64_t)(sp_va + 8u);
        t46_call_ext(c, hle_game_01186c50, 0x01186c50ull, lr_c50);
        if ((c->x[0] & 1ull) != 0ull) w21 = 2u;
    }

    m_st32(m, sp_va + 0x18u, t46_fc_ovl_u8(m, x19, x20, off_b));
    c->x[0] = (uint64_t)(sp_va + 0x18u);
    t46_call_ext(c, hle_game_01186c30, 0x01186c30ull, lr_c30_1);
    if ((c->x[0] & 1ull) != 0ull) {
        m_st32(m, sp_va + 8u, t46_fc_ovl_u8(m, x19, x20, off_a));
        c->x[0] = (uint64_t)(sp_va + 8u);
        t46_call_ext(c, hle_game_01186c30, 0x01186c30ull, lr_c30_2);
        if ((c->x[0] & 1ull) == 0ull) w21 = 4u;
    }

    c->x[0] = (uint64_t)w21;
    c->sp = saved_sp;
}

// G1.1: 0x01178cd0 (399i): FieldCol::classifyInternalEdgeNE_SW (0x31 -> 0x32)
ACNH_HOT void hle_game_01178cd0(Cpu *c) {
#ifndef GAME_HOT_HLE_STANDALONE
    t46_fc_classify_internal_edge(
        c, 0x31u, 0x32u, hle_game_01177a50, 0x01177a50ull, hle_game_01177410, 0x01177410ull,
#else
    t46_fc_classify_internal_edge(
        c, 0x31u, 0x32u, NULL, 0x01177a50ull, NULL, 0x01177410ull,
#endif
        0x01178d54ull, 0x01178dc0ull, 0x01178e00ull, 0x01178e10ull,
        0x01178f48ull, 0x011790f4ull, 0x01178fd8ull, 0x01179290ull,
        0x011791a8ull, 0x011792e8ull);
}

// G1.2: 0x01179310 (399i): FieldCol::classifyInternalEdgeSW_NE (0x32 -> 0x31)
ACNH_HOT void hle_game_01179310(Cpu *c) {
#ifndef GAME_HOT_HLE_STANDALONE
    t46_fc_classify_internal_edge(
        c, 0x32u, 0x31u, hle_game_01177c50, 0x01177c50ull, hle_game_011771f0, 0x011771f0ull,
#else
    t46_fc_classify_internal_edge(
        c, 0x32u, 0x31u, NULL, 0x01177c50ull, NULL, 0x011771f0ull,
#endif
        0x01179394ull, 0x01179400ull, 0x01179440ull, 0x01179450ull,
        0x01179588ull, 0x01179734ull, 0x01179618ull, 0x011798d0ull,
        0x011797e8ull, 0x01179928ull);
}

// G1.3: 0x01178050 (399i): FieldCol::classifyInternalEdgeNW_NE (0x30 -> 0x31)
ACNH_HOT void hle_game_01178050(Cpu *c) {
#ifndef GAME_HOT_HLE_STANDALONE
    t46_fc_classify_internal_edge(
        c, 0x30u, 0x31u, hle_game_01177850, 0x01177850ull, hle_game_011771f0, 0x011771f0ull,
#else
    t46_fc_classify_internal_edge(
        c, 0x30u, 0x31u, NULL, 0x01177850ull, NULL, 0x011771f0ull,
#endif
        0x011780d4ull, 0x01178140ull, 0x01178180ull, 0x01178190ull,
        0x011782c8ull, 0x01178474ull, 0x01178358ull, 0x01178610ull,
        0x01178528ull, 0x01178668ull);
}

// G1.4: 0x0117abf0 (397i): FieldCol::classifyInternalEdgeNW_SE (0x30 -> 0x33)
ACNH_HOT void hle_game_0117abf0(Cpu *c) {
#ifndef GAME_HOT_HLE_STANDALONE
    t46_fc_classify_internal_edge(
        c, 0x30u, 0x33u, hle_game_01177850, 0x01177850ull, hle_game_01177630, 0x01177630ull,
#else
    t46_fc_classify_internal_edge(
        c, 0x30u, 0x33u, NULL, 0x01177850ull, NULL, 0x01177630ull,
#endif
        0x0117ac74ull, 0x0117ace0ull, 0x0117ad20ull, 0x0117ad30ull,
        0x0117ae54ull, 0x0117b014ull, 0x0117af00ull, 0x0117b1a8ull,
        0x0117b0c4ull, 0x0117b200ull);
}

// G1.5: 0x01174c90 (207i): FieldCol::classifyEdgeNorth
ACNH_HOT void hle_game_01174c90(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x22 = (uint32_t)c->x[0];
    uint32_t w1  = (uint32_t)c->x[1];
    uint32_t w2  = (uint32_t)c->x[2];
    uint32_t x20 = (uint32_t)c->x[3];
    uint32_t x19 = (uint32_t)c->x[4];
    uint32_t w21 = (uint32_t)c->x[5];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sp_va;

    m_st32(m, sp_va + 0x18u, w1);
    m_st32(m, sp_va + 8u, w2);

    uint32_t w23 = 0u;
    c->x[0] = (uint64_t)(sp_va + 0x18u);
    t46_call_ext(c, hle_game_01186a40, 0x01186a40ull, 0x01174cc8ull);
    if ((c->x[0] & 1ull) != 0ull) {
        m_st32(m, sp_va, t46_fc_base_u8(m, x22, x19, 0x30u));
        c->x[0] = (uint64_t)sp_va;
        t46_call_ext(c, hle_game_01186a50, 0x01186a50ull, 0x01174d34ull);
        if ((c->x[0] & 1ull) != 0ull) {
            w23 = 1u;
            goto step2;
        }
    }

    c->x[0] = (uint64_t)x22;
    c->x[1] = (uint64_t)x20;
    t46_call_ext(c, hle_game_01177c50, 0x01177c50ull, 0x01174d44ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)x22;
        c->x[1] = (uint64_t)x19;
        t46_call_ext(c, hle_game_01176fd0, 0x01176fd0ull, 0x01174d54ull);
        if ((c->x[0] & 1ull) != 0ull) {
            w23 = 1u;
        }
    }

step2:
    m_st32(m, sp_va, t46_fc_ovl_u8(m, x22, x19, 0x30u));
    c->x[0] = (uint64_t)sp_va;
    t46_call_ext(c, hle_game_01186b00, 0x01186b00ull, 0x01174e08ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)(sp_va + 0x18u);
        t46_call_ext(c, hle_game_01186b00, 0x01186b00ull, 0x01174e14ull);
        if ((c->x[0] & 1ull) == 0ull) w23 = 2u;
    }

    c->x[0] = (uint64_t)(sp_va + 0x18u);
    t46_call_ext(c, hle_game_01186c50, 0x01186c50ull, 0x01174e28ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)(sp_va + 8u);
        t46_call_ext(c, hle_game_01186c40, 0x01186c40ull, 0x01174ed0ull);
        if ((c->x[0] & 1ull) != 0ull) w23 = 2u;
    }

    m_st32(m, sp_va, t46_fc_ovl_u8(m, x22, x19, 0x30u));
    c->x[0] = (uint64_t)sp_va;
    t46_call_ext(c, hle_game_01186c30, 0x01186c30ull, 0x01174ef4ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)(sp_va + 0x18u);
        t46_call_ext(c, hle_game_01186c30, 0x01186c30ull, 0x01174f00ull);
        if ((c->x[0] & 1ull) == 0ull) w23 = 4u;
    }

    if ((w21 & 1u) != 0u) {
        c->x[0] = (uint64_t)x20;
        t46_call_ext(c, hle_game_01186d10, 0x01186d10ull, 0x01174f18ull);
        if ((c->x[0] & 1ull) == 0ull) {
            c->x[0] = (uint64_t)x19;
            t46_call_ext(c, hle_game_01186d10, 0x01186d10ull, 0x01174f24ull);
            if ((c->x[0] & 1ull) != 0ull) w23 = 3u;
        }
    }

    c->x[0] = (uint64_t)w23;
    c->sp = saved_sp;
}

// G1.6: 0x01181dd0 (41i, pure leaf): FieldCol::getUnitQuadrantAttrs
ACNH_HOT void hle_game_01181dd0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t unit = (uint32_t)c->x[1];
    int32_t tx = (int32_t)m_ld32(m, unit + 8u);
    if (tx < 0) { c->x[0] = 0ull; return; }
    int32_t tz = (int32_t)m_ld32(m, unit + 0xcu);
    if (tz < 0) { c->x[0] = 0ull; return; }
    uint32_t w = m_ld32(m, self + 0x30u);
    if (w <= (uint32_t)tx) { c->x[0] = 0ull; return; }
    uint32_t h = m_ld32(m, self + 0x34u);
    if (h <= (uint32_t)tz) { c->x[0] = 0ull; return; }
    uint32_t idx = w * (uint32_t)tz + (uint32_t)tx;
    if (m_ld32(m, self + 0x40u) <= idx) { c->x[0] = 0ull; return; }
    uint64_t base = m_ld64(m, self + 0x48u);
    uint64_t ptr = (uint64_t)((int64_t)(int32_t)idx * 0x34ll + (int64_t)base);
    if (ptr == 0ull) { c->x[0] = 0ull; return; }
    uint32_t p32 = (uint32_t)ptr;
    m_st32(m, (uint32_t)c->x[2], (uint32_t)m_ld8(m, p32 + 0x30u));
    m_st32(m, (uint32_t)c->x[3], (uint32_t)m_ld8(m, p32 + 0x31u));
    m_st32(m, (uint32_t)c->x[4], (uint32_t)m_ld8(m, p32 + 0x32u));
    m_st32(m, (uint32_t)c->x[5], (uint32_t)m_ld8(m, p32 + 0x33u));
    c->x[0] = 1ull;
}

// ============================================================================
// Group 2 — 0x017c2d00 Bit-6/Probe Callees (12 PCs) + Player Walking SM Handlers (4 PCs)
// ============================================================================

// G2.1: 0x01a13760 (18i): FieldLayerQuery::ctor
ACNH_HOT void hle_game_01a13760(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    m_st32(m, x19 + 8u, 0u);
    m_st64(m, x19, m_ld64(m, 0x042f02e8u) + 0x10ull);

    t46_call(c, 0x01fef380ull, 0x01a13788ull);
    uint32_t w0 = m_ld32(m, (uint32_t)c->x[0] + 0x38u);
    m_st32(m, x19 + 0xcu, w0);

    c->x[0] = (uint64_t)w0;
    t46_call(c, 0x018815b0ull, 0x01a13794ull);
    m_st8(m, x19 + 0x10u, (uint8_t)(c->x[0] & 1ull));

    c->sp = saved_sp;
}

// G2.2: 0x01a13820 (1i, pure leaf no-op): FieldLayerQuery::dtor
ACNH_HOT void hle_game_01a13820(Cpu *c) {
    (void)c;
}

// G2.3: 0x0163d660 (3i): FieldUnitGrid::queryLayer thunk -> 0x01643760
ACNH_HOT void hle_game_0163d660(Cpu *c) {
    c->x[0] = c->x[1];
    c->x[1] = (uint64_t)(uint32_t)c->x[2];
    t46_tailcall(c, 0x01643760ull);
}

// G2.4: 0x0152bc00 (28i): UnitRect::ctorFromTwoUnits
ACNH_HOT void hle_game_0152bc00(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    m_st64(m, x21, m_ld64(m, 0x042e4378u) + 0x10ull);

    c->x[0] = (uint64_t)(x21 + 8u);
    t46_call_ext(c, hle_game_0152b260, 0x0152b260ull, 0x0152bc30ull);

    c->x[0] = (uint64_t)(x21 + 0x18u);
    t46_call_ext(c, hle_game_0152b260, 0x0152b260ull, 0x0152bc38ull);

    int32_t a0 = (int32_t)m_ld32(m, x20 + 8u);
    int32_t a1 = (int32_t)m_ld32(m, x20 + 0xcu);
    int32_t b0 = (int32_t)m_ld32(m, x19 + 8u);
    int32_t b1 = (int32_t)m_ld32(m, x19 + 0xcu);
    int32_t min0 = (a0 < b0) ? a0 : b0;
    int32_t max0 = (a0 < b0) ? b0 : a0;
    int32_t min1 = (a1 < b1) ? a1 : b1;
    int32_t max1 = (a1 < b1) ? b1 : a1;

    m_st32(m, x21 + 0x10u, (uint32_t)min0);
    m_st32(m, x21 + 0x14u, (uint32_t)min1);
    m_st32(m, x21 + 0x20u, (uint32_t)max0);
    m_st32(m, x21 + 0x24u, (uint32_t)max1);

    c->sp = saved_sp;
}

// G2.5: 0x0152c950 (3i): UnitRectIter::ctor -> tail 0x0152b3a0
ACNH_HOT void hle_game_0152c950(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    m_st64(m, x0 + 0u, c->x[1]);
    m_st64(m, x0 + 8u, c->x[2]);
    c->x[0] = (uint64_t)(x0 + 0x10u);
    c->x[1] = c->x[3];
    t46_tailcall_ext(c, hle_game_0152b3a0, 0x0152b3a0ull);
}

// G2.6: 0x0152c960 (2i): UnitRectIter::dtor -> tail 0x0152b3e0
ACNH_HOT void hle_game_0152c960(Cpu *c) {
    c->x[0] = c->x[0] + 0x10ull;
    t46_tailcall_ext(c, hle_game_0152b3e0, 0x0152b3e0ull);
}

// G2.7: 0x0152c970 (15i, pure leaf): UnitRectIter::operator++
ACNH_HOT void hle_game_0152c970(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t p_max = m_ldp32(m, x0 + 8u);
    int32_t  cur_x = (int32_t)m_ld32(m, x0 + 0x18u);
    int32_t  max_x = (int32_t)m_ld32(m, p_max + 8u);
    if (cur_x < max_x) {
        m_st32(m, x0 + 0x18u, (uint32_t)(cur_x + 1));
    } else {
        uint32_t p_min = m_ldp32(m, x0);
        m_st32(m, x0 + 0x18u, m_ld32(m, p_min + 8u));
        m_st32(m, x0 + 0x1cu, m_ld32(m, x0 + 0x1cu) + 1u);
    }
}

// G2.8: 0x0152c9b0 (11i, pure leaf): UnitRectIter::operator!=
ACNH_HOT void hle_game_0152c9b0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t x1 = (uint32_t)c->x[1];
    if (m_ld32(m, x1 + 0x18u) != m_ld32(m, x0 + 0x18u)) {
        c->x[0] = 1ull;
        return;
    }
    c->x[0] = (m_ld32(m, x1 + 0x1cu) != m_ld32(m, x0 + 0x1cu)) ? 1ull : 0ull;
}

// G2.9: 0x0152b3a0 (13i, pure leaf): UnitPos::copyCtor
ACNH_HOT void hle_game_0152b3a0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t x1 = (uint32_t)c->x[1];
    m_st32(m, x0 + 8u,  m_ld32(m, x1 + 8u));
    m_st32(m, x0 + 0xcu, m_ld32(m, x1 + 0xcu));
    m_st64(m, x0, m_ld64(m, 0x042e4368u) + 0x10ull);
}

// G2.10: 0x01186960 (6i): FieldAttr::isWaterOrPool -> tail 0x0118ef20
ACNH_HOT void hle_game_01186960(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t w1 = m_ld32(m, (uint32_t)c->x[0]);
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3d88u));
    c->x[1] = (uint64_t)w1;
    t46_tailcall(c, 0x0118ef20ull);
}

// G2.11: 0x011869e0 (6i): FieldAttr::isBit5Kind -> tail 0x0118f5b0
ACNH_HOT void hle_game_011869e0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t w1 = m_ld32(m, (uint32_t)c->x[0]);
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3d88u));
    c->x[1] = (uint64_t)w1;
    t46_tailcall(c, 0x0118f5b0ull);
}

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
// Wave M M2.3/M2.4/M2.5: Zero-call native grid & box helpers (100% 0-ULP bit-exact)
ACNH_ALWAYS_INLINE int32_t t46_f_to_grid5(float f) {
    return (int32_t)((uint32_t)arm_fcvtzs_i32((float)arm_fcvtzs_i32(f) / 5.0f) -
                     ((f < 0.0f) ? 1u : 0u));
}

ACNH_ALWAYS_INLINE int32_t t46_grid5_to_grid10(int32_t g) {
    float    h   = (float)g * 0.5f;
    int32_t  i   = arm_fcvtzs_i32(h);
    uint32_t sub = ((h != (float)i) && (h < 0.0f)) ? 1u : 0u;
    return (int32_t)((uint32_t)i - sub);
}

// Exact column-major `0xfffe` empty-tile fast check for stage 0 (matches 0x01a14d00 -> 0x01530730!)
ACNH_ALWAYS_INLINE int t46_inline_stage0_is_fffe(
    const uint8_t *m, uint32_t layer_u32, int32_t gx, int32_t gz) {
    uint32_t g_fm   = m_ldp32(m, 0x042d1ba8u);
    uint32_t fm     = (g_fm != 0u) ? m_ldp32(m, g_fm) : 0u;
    uint32_t stage0 = (fm != 0u) ? m_ldp32(m, fm + 0x1c0u) : 0u;
    uint32_t lay    = (layer_u32 < 8u) ? layer_u32 : 0u;
    if (__builtin_expect(stage0 == 0u || m_ld64(m, stage0 + 0x60u + (lay << 3)) == 0ull, 0)) {
        uint32_t dp = m_ldp32(m, 0x042d25e0u);
        return (dp != 0u && (int16_t)m_ld16(m, dp) == (int16_t)-2) ? 1 : 0;
    }
    if (gx < (int32_t)m_ld32(m, stage0 + 0x48u) || gx > (int32_t)m_ld32(m, stage0 + 0x58u) ||
        gz < (int32_t)m_ld32(m, stage0 + 0x4cu) || gz > (int32_t)m_ld32(m, stage0 + 0x5cu)) {
        uint32_t dp = m_ldp32(m, 0x042d25e0u);
        return (dp != 0u && (int16_t)m_ld16(m, dp) == (int16_t)-2) ? 1 : 0;
    }
    uint32_t tbl = m_ldp32(m, stage0 + 0xc8u + (lay << 4) + 8u);
    if (__builtin_expect(tbl == 0u, 0)) {
        uint32_t dp = m_ldp32(m, 0x042d25e0u);
        return (dp != 0u && (int16_t)m_ld16(m, dp) == (int16_t)-2) ? 1 : 0;
    }
    uint32_t tidx   = m_ld32(m, tbl + 0x198u);
    uint32_t grid   = tbl + 0x130u + ((tidx < 2u) ? (tidx * 0x30u) : 0u);
    uint32_t dx     = (uint32_t)gx - m_ld32(m, grid + 0x28u);
    uint32_t dz     = (uint32_t)gz - m_ld32(m, grid + 0x2cu);
    uint32_t stride = m_ld32(m, grid + 0xcu);
    uint32_t cell   = stride * dx + dz; // Column-major (0x0153079c)
    if (__builtin_expect(cell >= m_ld32(m, grid + 0x10u), 0)) {
        uint32_t dp = m_ldp32(m, 0x042d25e0u);
        return (dp != 0u && (int16_t)m_ld16(m, dp) == (int16_t)-2) ? 1 : 0;
    }
    uint32_t arr = m_ldp32(m, grid + 0x18u);
    uint32_t p   = (uint32_t)((int64_t)arr + ((int64_t)(int32_t)cell << 3));
    return ((int16_t)m_ld16(m, p) == (int16_t)-2) ? 1 : 0;
}

// Exact inlined 0x0152c770 (UnitBox::contains)
ACNH_ALWAYS_INLINE int t46_inline_0152c770(const uint8_t *m, uint32_t rect_va, int32_t gx, int32_t gz) {
    return ((int32_t)m_ld32(m, rect_va + 0x10u) <= gx &&
            gx <= (int32_t)m_ld32(m, rect_va + 0x20u) &&
            (int32_t)m_ld32(m, rect_va + 0x14u) <= gz &&
            gz <= (int32_t)m_ld32(m, rect_va + 0x24u)) ? 1 : 0;
}

// Exact inlined 0x01a0ead0 (TrapezoidUnitBox::contains)
ACNH_ALWAYS_INLINE int t46_inline_01a0ead0(const uint8_t *m, uint32_t box_va, int32_t gx, int32_t gz) {
    if (!t46_inline_0152c770(m, box_va, gx, gz)) return 0;
    float slope = m_ldf32(m, box_va + 0x28u);
    if (slope == 0.0f) return 1;
    int32_t dz    = (int32_t)((uint32_t)gz - m_ld32(m, box_va + 0x14u));
    int32_t inset = arm_fcvtzs_i32(slope * (float)dz);
    if (inset < 1) return 1;
    int32_t lo = (int32_t)(m_ld32(m, box_va + 0x10u) + (uint32_t)inset);
    int32_t hi = (int32_t)(m_ld32(m, box_va + 0x20u) - (uint32_t)inset);
    return (lo <= gx && hi >= gx) ? 1 : 0;
}
#endif

// G2.12: 0x011875b0 (20i): FieldCol::isUnitBlockedBit1
ACNH_HOT void hle_game_011875b0(Cpu *c) {
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
    // Wave M M2.3: Zero-call inline direct grid lookup (kills 0x01567f70/0x01568130/0x0154cb60/0x015681d0!)
    const uint8_t *m   = c->mem;
    uint32_t       x19 = (uint32_t)c->x[0];
    int32_t        hx  = t46_grid5_to_grid10((int32_t)m_ld32(m, x19 + 8u));
    int32_t        hz  = t46_grid5_to_grid10((int32_t)m_ld32(m, x19 + 0xcu));

    uint32_t fm     = m_ldp32(m, m_ldp32(m, 0x042d1ba8u));
    uint32_t stage0 = m_ldp32(m, fm + 0x1c0u);
    if (__builtin_expect(stage0 == 0u, 0)) { c->x[0] = 0ull; return; }
    uint32_t g = m_ldp32(m, stage0 + 0xb0u);
    if (__builtin_expect(g == 0u, 0)) { c->x[0] = 0ull; return; }

    uint32_t dx = (uint32_t)hx - m_ld32(m, g + 0x28u);
    uint32_t dz = (uint32_t)hz - m_ld32(m, g + 0x2cu);
    uint32_t gw = m_ld32(m, g + 0x18u);
    uint32_t gh = m_ld32(m, g + 0x1cu);
    uint32_t cell;
    if (dx < gw && dz < gh) {
        uint32_t cidx = gw * dz + dx; // Row-major (0x0156b170)
        uint32_t arr  = m_ldp32(m, g + 0x38u);
        cell = (cidx < m_ld32(m, g + 0x30u))
                   ? (uint32_t)((int64_t)arr + (int64_t)(int32_t)cidx * 0x68ll)
                   : arr;
    } else {
        cell = 0x04460d30u;
    }
    c->x[0] = (uint64_t)(((uint32_t)m_ld8(m, cell + 0xcu) >> 1) & 1u);
#else
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x30ull);
    c->sp = (uint64_t)sp_va;

    c->x[0] = (uint64_t)sp_va;
    t46_call(c, 0x01567f70ull, 0x011875ccull);

    c->x[0] = (uint64_t)sp_va;
    c->x[1] = (uint64_t)x19;
    t46_call(c, 0x01568130ull, 0x011875d8ull);

    c->x[0] = (uint64_t)sp_va;
    t46_call(c, 0x0154cb60ull, 0x011875e0ull);
    uint32_t res = (uint32_t)c->x[0] & 1u;

    c->x[0] = (uint64_t)sp_va;
    t46_call(c, 0x015681d0ull, 0x011875ecull);

    c->x[0] = (uint64_t)res;
    c->sp = saved_sp;
#endif
}

// W2.5a: 0x01187240 (29i, HOT0): FieldCol::testFlag0x100AtUnit
ACNH_HOT void hle_game_01187240(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x0_in = c->x[0];
    uint64_t saved_sp = c->sp;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
    // Wave M M2.3: Inline 0x011635b0 via direct hle_game_01162dc0 + 4-attr mask (0x100 => attr == 8u)
    uint32_t slot = m_ldp32(m, 0x042d0de8u);
    uint32_t mgr  = m_ldp32(m, slot);
    if (mgr == 0u || m_ldp32(m, mgr + 0xa0u) == 0u) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t sp_va = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp_va;
    m_st32(m, sp_va + 0x28u, 0u);
    m_st32(m, sp_va + 0x18u, 0u);
    m_st32(m, sp_va + 0x10u, 0u);
    m_st32(m, sp_va + 0x08u, 0u);

    c->x[0] = (uint64_t)(mgr + 0x28u);
    c->x[1] = x0_in;
    c->x[2] = (uint64_t)(sp_va + 0x28u);
    c->x[3] = (uint64_t)(sp_va + 0x18u);
    c->x[4] = (uint64_t)(sp_va + 0x10u);
    c->x[5] = (uint64_t)(sp_va + 0x08u);
    t46_call_ext(c, hle_game_01162dc0, 0x01162dc0ull, 0x011635e8ull);
    uint32_t hit = 0u;
    if ((c->x[0] & 1ull) != 0ull) {
        if (m_ld32(m, sp_va + 0x28u) == 8u ||
            m_ld32(m, sp_va + 0x18u) == 8u ||
            m_ld32(m, sp_va + 0x10u) == 8u ||
            m_ld32(m, sp_va + 0x08u) == 8u) {
            hit = 1u;
        }
    }
    c->x[0] = (uint64_t)hit;
    c->sp = saved_sp;
#else
    uint32_t sp_va = (uint32_t)(saved_sp - 0x20ull);
    c->sp = (uint64_t)sp_va;

    m_st64(m, sp_va + 8u, 0x100ull);
    uint32_t slot = m_ldp32(m, 0x042d0de8u);
    uint32_t mgr  = m_ldp32(m, slot);
    if (mgr == 0u || m_ldp32(m, mgr + 0xa0u) == 0u) {
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }

    c->x[0] = (uint64_t)(mgr + 0x28u);
    c->x[1] = x0_in;
    c->x[2] = (uint64_t)(sp_va + 8u);
    t46_call(c, 0x011635b0ull, 0x0118727cull);
    c->x[0] = (uint64_t)((uint32_t)c->x[0] & 1u);
    c->sp = saved_sp;
#endif
}

// W2.5b: 0x017c0fe0 (273i, HOT0): PlayerMove::checkRingFlag0x100
ACNH_HOT void hle_game_017c0fe0(Cpu *c) {
    static const uint64_t k_lr_cb70[8] = {
        0x017c1050ull, 0x017c10c8ull, 0x017c1140ull, 0x017c11b8ull,
        0x017c1230ull, 0x017c12a8ull, 0x017c1324ull, 0x017c13a0ull
    };
    static const uint64_t k_lr_b280[8] = {
        0x017c1094ull, 0x017c110cull, 0x017c1184ull, 0x017c11fcull,
        0x017c1274ull, 0x017c12ecull, 0x017c1368ull, 0x017c13e4ull
    };
    static const uint64_t k_lr_7240[8] = {
        0x017c109cull, 0x017c1114ull, 0x017c118cull, 0x017c1204ull,
        0x017c127cull, 0x017c12f4ull, 0x017c1370ull, 0x017c13ecull
    };
    static const uint64_t k_lr_b3e0[8] = {
        0x017c10a8ull, 0x017c1120ull, 0x017c1198ull, 0x017c1210ull,
        0x017c1288ull, 0x017c1300ull, 0x017c137cull, 0x017c13f8ull
    };

    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    float    s8  = v_get_f32(c, 0u);

    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x80ull);
    c->sp = (uint64_t)sp_va;

    uint32_t res = 0u;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
    // Wave M M2.3: Deduplicate identical 5-unit (gx, gz) tiles across all 9 ring points!
    (void)k_lr_b280;
    (void)k_lr_b3e0;
    uint64_t vt_upos = m_ld64(m, 0x042e4368u) + 0x10ull;
    float cx = m_ldf32(m, x19 + 0u);
    float cz = m_ldf32(m, x19 + 8u);
    int32_t gx0 = t46_f_to_grid5(cx);
    int32_t gz0 = t46_f_to_grid5(cz);

    m_st64(m, sp_va + 0x40u, vt_upos);
    m_st32(m, sp_va + 0x48u, (uint32_t)gx0);
    m_st32(m, sp_va + 0x4cu, (uint32_t)gz0);
    c->x[0] = (uint64_t)(sp_va + 0x40u);
    t46_call_ext(c, hle_game_01187240, 0x01187240ull, 0x017c1014ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = 1ull;
        c->sp = saved_sp;
        return;
    }

    if (arm_fcmp_abs_f32(s8) <= m_ldf32(m, 0x039d6484u)) {
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }

    int32_t seen_x[9];
    int32_t seen_z[9];
    uint32_t seen_n = 1u;
    seen_x[0] = gx0;
    seen_z[0] = gz0;
    uint32_t ang_step = m_ld32(m, 0x044a2d24u);

    for (uint32_t i = 0u; i < 8u; ++i) {
        uint32_t ang = (i == 0u) ? 0u : (ang_step * i);
        m_st32(m, sp_va + 0x38u, ang);
        v_setf32_zero_hi(c, 0u, 1.0f);
        c->x[0] = (uint64_t)(sp_va + 0x38u);
        c->x[1] = (uint64_t)(sp_va + 0x28u);
        t46_call_ext(c, hle_game_0101cb70, 0x0101cb70ull, k_lr_cb70[i]);

        float px = (m_ldf32(m, sp_va + 0x28u) * s8) + cx;
        float pz = (m_ldf32(m, sp_va + 0x30u) * s8) + cz;
        int32_t gx = t46_f_to_grid5(px);
        int32_t gz = t46_f_to_grid5(pz);

        int dup = 0;
        for (uint32_t k = 0u; k < seen_n; ++k) {
            if (seen_x[k] == gx && seen_z[k] == gz) {
                dup = 1;
                break;
            }
        }
        if (dup) continue;

        m_st64(m, sp_va + 0x08u, vt_upos);
        m_st32(m, sp_va + 0x10u, (uint32_t)gx);
        m_st32(m, sp_va + 0x14u, (uint32_t)gz);
        c->x[0] = (uint64_t)(sp_va + 8u);
        t46_call_ext(c, hle_game_01187240, 0x01187240ull, k_lr_7240[i]);
        if ((c->x[0] & 1ull) != 0ull) {
            res = 1u;
            break;
        }
        seen_x[seen_n] = gx;
        seen_z[seen_n] = gz;
        seen_n++;
    }

    c->x[0] = (uint64_t)res;
    c->sp = saved_sp;
#else
    c->x[0] = (uint64_t)(sp_va + 0x40u);
    c->x[1] = (uint64_t)x19;
    t46_call_ext(c, hle_game_0152b280, 0x0152b280ull, 0x017c100cull);

    c->x[0] = (uint64_t)(sp_va + 0x40u);
    t46_call_ext(c, hle_game_01187240, 0x01187240ull, 0x017c1014ull);
    if ((c->x[0] & 1ull) != 0ull) {
        res = 1u;
        goto cleanup;
    }

    if (arm_fcmp_abs_f32(s8) <= m_ldf32(m, 0x039d6484u)) {
        res = 0u;
        goto cleanup;
    }

    for (uint32_t i = 0u; i < 8u; ++i) {
        uint32_t ang = (i == 0u) ? 0u : (m_ld32(m, 0x044a2d24u) * i);
        m_st32(m, sp_va + 0x38u, ang);
        v_setf32_zero_hi(c, 0u, 1.0f);
        c->x[0] = (uint64_t)(sp_va + 0x38u);
        c->x[1] = (uint64_t)(sp_va + 0x28u);
        t46_call_ext(c, hle_game_0101cb70, 0x0101cb70ull, k_lr_cb70[i]);

        float vx = m_ldf32(m, sp_va + 0x28u) * s8;
        float vy = m_ldf32(m, sp_va + 0x2cu) * s8;
        float vz = m_ldf32(m, sp_va + 0x30u) * s8;
        m_stf32(m, sp_va + 0x28u, vx);
        m_stf32(m, sp_va + 0x2cu, vy);
        m_stf32(m, sp_va + 0x30u, vz);

        float px = vx + m_ldf32(m, x19 + 0u);
        float py = vy + m_ldf32(m, x19 + 4u);
        float pz = vz + m_ldf32(m, x19 + 8u);
        m_stf32(m, sp_va + 0x18u, px);
        m_stf32(m, sp_va + 0x1cu, py);
        m_stf32(m, sp_va + 0x20u, pz);

        c->x[0] = (uint64_t)(sp_va + 8u);
        c->x[1] = (uint64_t)(sp_va + 0x18u);
        t46_call_ext(c, hle_game_0152b280, 0x0152b280ull, k_lr_b280[i]);

        c->x[0] = (uint64_t)(sp_va + 8u);
        t46_call_ext(c, hle_game_01187240, 0x01187240ull, k_lr_7240[i]);
        uint32_t w20 = (uint32_t)c->x[0];

        c->x[0] = (uint64_t)(sp_va + 8u);
        t46_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, k_lr_b3e0[i]);

        if ((w20 & 1u) != 0u) {
            res = 1u;
            break;
        }
    }

cleanup:
    c->x[0] = (uint64_t)(sp_va + 0x40u);
    t46_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x017c1408ull);

    c->x[0] = (uint64_t)(res & 1u);
    c->sp = saved_sp;
#endif
}

// W2.5c: 0x017bcec0 (176i, HOT0): PlayerMove::getGroundHeightWithFurniture
ACNH_HOT void hle_game_017bcec0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t w21 = (uint32_t)c->x[2];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x80ull);
    c->sp = (uint64_t)sp_va;

    m_st32(m, sp_va, 0u);
    uint32_t x19 = (c->x[1] == 0ull) ? sp_va : (uint32_t)c->x[1];

    uint32_t slot = m_ldp32(m, 0x042d0de8u);
    uint32_t mgr  = m_ldp32(m, slot);
    c->x[0] = (uint64_t)(mgr + 0x28u);
    c->x[1] = (uint64_t)x20;
    c->x[2] = (uint64_t)x19;
    t46_call_ext(c, hle_game_01157270, 0x01157270ull, 0x017bcf10ull);
    V128  v8_bits = c->v[0];
    float s8      = v_get_f32(c, 0u);
    int   s8_mod  = 0;

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
    // Wave M M2.3: Inline 0xfffe empty-tile fast-path on Layer 0!
    int32_t gx = t46_f_to_grid5(m_ldf32(m, x20 + 0u));
    int32_t gz = t46_f_to_grid5(m_ldf32(m, x20 + 8u));
    if (__builtin_expect(t46_inline_stage0_is_fffe(m, 0u, gx, gz) != 0, 1)) {
        goto set_attr7_and_ret;
    }
#endif

    c->x[0] = (uint64_t)(sp_va + 0x18u);
    c->x[1] = (uint64_t)x20;
    t46_call_ext(c, hle_game_0152b280, 0x0152b280ull, 0x017bcf20ull);

    c->x[0] = (uint64_t)(sp_va + 8u);
    t46_call_ext(c, hle_game_0152b260, 0x0152b260ull, 0x017bcf28ull);

    c->x[0] = (uint64_t)(sp_va + 0x28u);
    t46_call_ext(c, hle_game_01a13760, 0x01a13760ull, 0x017bcf30ull);

    c->x[0] = (uint64_t)(sp_va + 0x28u);
    c->x[1] = 0ull;
    c->x[2] = (uint64_t)(sp_va + 0x18u);
    c->x[3] = (uint64_t)(sp_va + 8u);
    t46_call_ext(c, hle_game_01a14d00, 0x01a14d00ull, 0x017bcf44ull);
    uint32_t x22 = (uint32_t)c->x[0];

    c->x[0] = (uint64_t)(sp_va + 0x28u);
    t46_call_ext(c, hle_game_01a13820, 0x01a13820ull, 0x017bcf50ull);

    c->x[0] = (uint64_t)(sp_va + 8u);
    t46_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x017bcf58ull);

    c->x[0] = (uint64_t)(sp_va + 0x18u);
    t46_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x017bcf60ull);

    if ((int16_t)m_ld16(m, x22) == -2) {
        goto set_attr7_and_ret;
    }

    c->x[0] = (uint64_t)x22;
    t46_call_ext(c, hle_game_01f58f20, 0x01f58f20ull, 0x017bcf74ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)(sp_va + 0x28u);
        c->x[1] = (uint64_t)x22;
        t46_call(c, 0x014d4a90ull, 0x017bcf84ull);

        c->x[0] = (uint64_t)x22;
        t46_call_ext(c, hle_game_01f59280, 0x01f59280ull, 0x017bcf8cull);
        uint32_t w23 = (uint32_t)c->x[0];

        c->x[0] = (uint64_t)x22;
        t46_call(c, 0x01f59aa0ull, 0x017bcf98ull);
        uint32_t w8 = (uint32_t)c->x[0];
        m_st32(m, sp_va + 0x18u, w8);

        if (w8 == 1u || w8 == 2u) {
            if (w8 == 2u && (w21 & 1u) == 0u) {
                c->x[0] = (uint64_t)x20;
                t46_call_ext(c, hle_game_017bd740, 0x017bd740ull, 0x017bcfbcull);
                float dx = v_get_f32(c, 0u) - m_ldf32(m, x20 + 0u);
                float dz = v_get_f32(c, 2u) - m_ldf32(m, x20 + 8u);
                float d2 = dx * dx + dz * dz;
                float dist = t46_fsqrt_checked(c, d2, 0x017bcfecull);
                if (!(dist <= 5.0f)) {
                    goto ret_v8;
                }
            }
            m_st32(m, x19, 7u);
            if ((w23 & 1u) == 0u) {
                c->x[0] = (uint64_t)(sp_va + 0x28u);
                c->x[1] = 0ull;
                t46_call(c, 0x014d58f0ull, 0x017bd010ull);
                s8 = s8 + v_get_f32(c, 0u);
                s8_mod = 1;
            }
            goto ret_v8;
        }
    }

    c->x[0] = (uint64_t)x22;
    t46_call_ext(c, hle_game_01f58d00, 0x01f58d00ull, 0x017bd020ull);
    if ((c->x[0] & 1ull) == 0ull) {
        goto set_attr7_and_ret;
    }

    c->x[0] = (uint64_t)x22;
    t46_call(c, 0x01f59290ull, 0x017bd02cull);
    if ((c->x[0] & 1ull) != 0ull) {
        goto set_attr7_and_ret;
    }

    c->x[0] = (uint64_t)x22;
    t46_call(c, 0x01f59470ull, 0x017bd038ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)(sp_va + 0x28u);
        c->x[1] = (uint64_t)x22;
        t46_call_ext(c, hle_game_01a9c290, 0x01a9c290ull, 0x017bd048ull);

        c->x[0] = (uint64_t)(sp_va + 0x28u);
        t46_call(c, 0x01aa8310ull, 0x017bd050ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)(sp_va + 0x18u);
            c->x[1] = (uint64_t)x20;
            t46_call_ext(c, hle_game_0152b280, 0x0152b280ull, 0x017bd060ull);

            c->x[0] = (uint64_t)(sp_va + 0x18u);
            t46_call(c, 0x0118bc40ull, 0x017bd068ull);
            uint32_t w21_hit = (uint32_t)c->x[0];

            c->x[0] = (uint64_t)(sp_va + 0x18u);
            t46_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x017bd074ull);

            if ((w21_hit & 1u) != 0u) {
                m_st32(m, x19, 7u);
                c->x[0] = (uint64_t)(sp_va + 0x28u);
                t46_call(c, 0x01aa9460ull, 0x017bd088ull);
                float dh = v_get_f32(c, 0u);
                if (dh == 0.0f) dh = 5.0f;
                s8 = s8 + dh;
                s8_mod = 1;
            }
        }
    }

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
    // Wave M M2.3: Inline 0xfffe empty-tile fast-path on Layer 1!
    if (__builtin_expect(t46_inline_stage0_is_fffe(m, 1u, gx, gz) != 0, 1)) {
        goto set_attr7_and_ret;
    }
#endif

    c->x[0] = (uint64_t)(sp_va + 0x18u);
    c->x[1] = (uint64_t)x20;
    t46_call_ext(c, hle_game_0152b280, 0x0152b280ull, 0x017bd0a4ull);

    c->x[0] = (uint64_t)(sp_va + 8u);
    t46_call_ext(c, hle_game_0152b260, 0x0152b260ull, 0x017bd0acull);

    c->x[0] = (uint64_t)(sp_va + 0x28u);
    t46_call_ext(c, hle_game_01a13760, 0x01a13760ull, 0x017bd0b4ull);

    c->x[0] = (uint64_t)(sp_va + 0x28u);
    c->x[1] = 1ull;
    c->x[2] = (uint64_t)(sp_va + 0x18u);
    c->x[3] = (uint64_t)(sp_va + 8u);
    t46_call_ext(c, hle_game_01a14d00, 0x01a14d00ull, 0x017bd0c8ull);
    uint32_t x21_item = (uint32_t)c->x[0];

    c->x[0] = (uint64_t)(sp_va + 0x28u);
    t46_call_ext(c, hle_game_01a13820, 0x01a13820ull, 0x017bd0d4ull);

    c->x[0] = (uint64_t)(sp_va + 8u);
    t46_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x017bd0dcull);

    c->x[0] = (uint64_t)(sp_va + 0x18u);
    t46_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x017bd0e4ull);

    if ((int16_t)m_ld16(m, x21_item) != -2) {
        c->x[0] = (uint64_t)x21_item;
        t46_call_ext(c, hle_game_01f58d00, 0x01f58d00ull, 0x017bd0f8ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)x21_item;
            t46_call(c, 0x01f59470ull, 0x017bd104ull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = (uint64_t)(sp_va + 0x28u);
                c->x[1] = (uint64_t)x21_item;
                t46_call_ext(c, hle_game_01a9c290, 0x01a9c290ull, 0x017bd114ull);

                c->x[0] = (uint64_t)(sp_va + 0x28u);
                t46_call(c, 0x01aa8310ull, 0x017bd11cull);
                if ((c->x[0] & 1ull) != 0ull) {
                    c->x[0] = (uint64_t)(sp_va + 0x18u);
                    c->x[1] = (uint64_t)x20;
                    t46_call_ext(c, hle_game_0152b280, 0x0152b280ull, 0x017bd12cull);

                    c->x[0] = (uint64_t)(sp_va + 0x18u);
                    t46_call(c, 0x0118bc40ull, 0x017bd134ull);
                    uint32_t w20_hit = (uint32_t)c->x[0];

                    c->x[0] = (uint64_t)(sp_va + 0x18u);
                    t46_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x017bd140ull);

                    if ((w20_hit & 1u) != 0u) {
                        m_st32(m, x19, 7u);
                        c->x[0] = (uint64_t)(sp_va + 0x28u);
                        t46_call(c, 0x01aa9460ull, 0x017bd154ull);
                        s8 = s8 + v_get_f32(c, 0u);
                        s8_mod = 1;
                    }
                }
            }
        }
    }

set_attr7_and_ret:
    m_st32(m, x19, 7u);
ret_v8:
    if (s8_mod) {
        v_setf32_zero_hi(c, 0u, s8);
    } else {
        c->v[0] = v8_bits;
    }
    c->sp = saved_sp;
}

// G2.13: 0x017c0c50 (228i, HOT0): PlayerMove::checkFlatRingArea (direct-calls hle_game_017c2d00!)
ACNH_HOT void hle_game_017c0c50(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t w20 = (uint32_t)c->x[1];
    uint32_t w19 = (uint32_t)c->x[2];
    uint32_t w22_flag = (uint32_t)c->x[3];
    float    s8  = v_get_f32(c, 0u);

    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0xc0ull);
    c->sp = (uint64_t)sp_va;

    float s9;
    if ((w19 & 1u) != 0u) {
        v_setf32_zero_hi(c, 0u, s8);
        c->x[0] = (uint64_t)x21;
        t46_call_ext(c, hle_game_017c0fe0, 0x017c0fe0ull, 0x017c0c9cull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = 0ull;
            c->sp = saved_sp;
            return;
        }
        v_setf32_zero_hi(c, 0u, 0.0f);
        c->x[0] = (uint64_t)x21;
        c->x[1] = 0ull;
        c->x[2] = 0ull;
        t46_call_ext(c, hle_game_017bccf0, 0x017bccf0ull, 0x017c0d08ull);
        s9 = v_get_f32(c, 0u);
    } else {
        v_setf32_zero_hi(c, 0u, 0.0f);
        c->x[0] = (uint64_t)x21;
        c->x[1] = 0ull;
        c->x[2] = 0ull;
        t46_call_ext(c, hle_game_017bccf0, 0x017bccf0ull, 0x017c0cbcull);
        s9 = v_get_f32(c, 0u);

        c->x[0] = (uint64_t)x21;
        c->x[1] = 0ull;
        c->x[2] = 0ull;
        t46_call_ext(c, hle_game_017bcec0, 0x017bcec0ull, 0x017c0cd0ull);
        float diff = arm_fcmp_abs_f32(s9 - v_get_f32(c, 0u));
        if (diff > 1.0f) {
            c->x[0] = 0ull;
            c->sp = saved_sp;
            return;
        }
    }

    float abs_s8 = arm_fcmp_abs_f32(s8);
    float eps = m_ldf32(m, 0x039d6484u);
    if (abs_s8 <= eps) {
        c->x[0] = 1ull;
        c->sp = saved_sp;
        return;
    }

    if ((w20 & 1u) == 0u) {
        m_st32(m, sp_va + 0x20u, m_ld32(m, x21 + 0u));
        m_st32(m, sp_va + 0x24u, m_ld32(m, x21 + 4u));
        m_st32(m, sp_va + 0x28u, m_ld32(m, x21 + 8u));
        m_stf32(m, sp_va + 0x2cu, s8);
        m_st32(m, sp_va + 0x30u, 0x3f800000u);
        m_st32(m, sp_va + 0x34u, 8u);
        m_st8(m,  sp_va + 0x38u, 0u);
        m_st16(m, sp_va + 0x39u, 0u);
        c->x[0] = (uint64_t)(sp_va + 0x20u);
        c->x[1] = 0ull;
        c->x[2] = 0ull;
        c->x[3] = 0ull;
        t46_call_ext(c, hle_game_017c2d00, 0x017c2d00ull, 0x017c0d74ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = 0ull;
            c->sp = saved_sp;
            return;
        }
    }

    int check_water = ((w22_flag & 1u) != 0u);
    uint64_t lr_cb70 = check_water ? 0x017c0dbcull : 0x017c0eecull;
    uint64_t lr_ccf0 = check_water ? 0x017c0e3cull : 0x017c0f3cull;
    uint64_t lr_cec0 = check_water ? 0x017c0e50ull : 0x017c0f50ull;
    uint64_t lr_2d00 = check_water ? 0x017c0e8cull : 0x017c0f8cull;

    for (uint32_t i = 0u; i < 8u; ++i) {
        uint32_t ang = m_ld32(m, 0x044a2d24u) * i;
        m_st32(m, sp_va + 0x48u, ang);
        v_setf32_zero_hi(c, 0u, 1.0f);
        c->x[0] = (uint64_t)(sp_va + 0x48u);
        c->x[1] = (uint64_t)(sp_va + 0x10u);
        t46_call_ext(c, hle_game_0101cb70, 0x0101cb70ull, lr_cb70);

        float vx = m_ldf32(m, sp_va + 0x10u) * s8;
        float vy = m_ldf32(m, sp_va + 0x14u) * s8;
        float vz = m_ldf32(m, sp_va + 0x18u) * s8;
        m_stf32(m, sp_va + 0x10u, vx);
        m_stf32(m, sp_va + 0x14u, vy);
        m_stf32(m, sp_va + 0x18u, vz);

        float px = vx + m_ldf32(m, x21 + 0u);
        float py = vy + m_ldf32(m, x21 + 4u);
        float pz = vz + m_ldf32(m, x21 + 8u);
        m_stf32(m, sp_va + 0u, px);
        m_stf32(m, sp_va + 4u, py);
        m_stf32(m, sp_va + 8u, pz);

        if (check_water) {
            m_stf32(m, sp_va + 0x20u, px);
            m_stf32(m, sp_va + 0x24u, py);
            m_stf32(m, sp_va + 0x28u, pz);
            m_st64(m, sp_va + 0x2cu, 0x3f80000000000000ull);
            m_st32(m, sp_va + 0x34u, 1u);
            m_st16(m, sp_va + 0x38u, 0u);
            m_st8(m,  sp_va + 0x3au, 0u);
            c->x[0] = (uint64_t)(sp_va + 0x20u);
            c->x[1] = 0ull;
            c->x[2] = 0ull;
            c->x[3] = 0ull;
            t46_call_ext(c, hle_game_017c2d00, 0x017c2d00ull, 0x017c0e20ull);
            if ((c->x[0] & 1ull) != 0ull) {
                continue;
            }
        }

        float s12;
        if ((w19 & 1u) != 0u) {
            v_setf32_zero_hi(c, 0u, 0.0f);
            c->x[0] = (uint64_t)sp_va;
            c->x[1] = 0ull;
            c->x[2] = 0ull;
            t46_call_ext(c, hle_game_017bccf0, 0x017bccf0ull, lr_ccf0);
            s12 = v_get_f32(c, 0u);
        } else {
            c->x[0] = (uint64_t)sp_va;
            c->x[1] = 0ull;
            c->x[2] = 0ull;
            t46_call_ext(c, hle_game_017bcec0, 0x017bcec0ull, lr_cec0);
            s12 = v_get_f32(c, 0u);
        }

        if ((w20 & 1u) == 0u) {
            m_st64(m, sp_va + 0x20u, m_ld64(m, sp_va + 0u));
            m_st32(m, sp_va + 0x28u, m_ld32(m, sp_va + 8u));
            m_st64(m, sp_va + 0x2cu, 0x3f80000000000000ull);
            m_st32(m, sp_va + 0x34u, 8u);
            m_st16(m, sp_va + 0x38u, 0u);
            m_st8(m,  sp_va + 0x3au, 0u);
            c->x[0] = (uint64_t)(sp_va + 0x20u);
            c->x[1] = 0ull;
            c->x[2] = 0ull;
            c->x[3] = 0ull;
            t46_call_ext(c, hle_game_017c2d00, 0x017c2d00ull, lr_2d00);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = 0ull;
                c->sp = saved_sp;
                return;
            }
        }

        float hdiff = arm_fcmp_abs_f32(s9 - s12);
        if (hdiff > 1.0f) {
            c->x[0] = 0ull;
            c->sp = saved_sp;
            return;
        }
    }

    c->x[0] = 1ull;
    c->sp = saved_sp;
}

// G2.14: 0x01da82e0 (239i, HOT0): PlayerBase::calcPostStateMachine
ACNH_HOT void hle_game_01da82e0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sp_va;

    t46_call(c, 0x01dac140ull, 0x01da82fcull);

    c->x[0] = (uint64_t)x19;
    t46_call_ext(c, hle_game_01dd5bf0, 0x01dd5bf0ull, 0x01da8304ull);
    uint32_t st = (uint32_t)c->x[0];
    m_st32(m, sp_va + 0x1cu, st);
    if (st != 0xcdu && st != 0xceu && st != 0x59u) {
        c->x[0] = (uint64_t)x19;
        t46_call(c, 0x01e2c1a0ull, 0x01da8334ull);
        if ((c->x[0] & 1ull) == 0ull) {
            c->x[0] = (uint64_t)x19;
            t46_call(c, 0x01e2cf50ull, 0x01da8340ull);
            if (v_get_f32(c, 0u) > m_ldf32(m, 0x039d5e88u)) {
                c->x[0] = (uint64_t)x19;
                t46_call(c, 0x017be330ull, 0x01da8358ull);
                uint32_t tgt = (uint32_t)c->x[0] + 0x46c0u;
                m_st64(m, sp_va + 8u,  m_ld64(m, 0x042d0668u) + 0x10ull);
                m_st64(m, sp_va + 0x10u, 0x039893b1ull);
                c->x[0] = (uint64_t)tgt;
                c->x[1] = (uint64_t)(sp_va + 8u);
                c->x[2] = 0ull;
                t46_call(c, 0x017f5a60ull, 0x01da8384ull);
            }
        }
    }

    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x01dc80a0ull, 0x01da838cull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = (uint64_t)x19;
        c->x[1] = 0ull;
        c->x[2] = 1ull;
        c->x[3] = 0ull;
        t46_call(c, 0x01dc8690ull, 0x01da83a4ull);
    }

    c->x[0] = m_ld64(m, x19 + 0x60u);
    t46_call_ext(c, hle_game_01047130, 0x01047130ull, 0x01da83acull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->sp = saved_sp;
        return;
    }

    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x01e2a660ull, 0x01da83b8ull);

    c->x[0] = (uint64_t)x19;
    t46_call_ext(c, hle_game_017bc0b0, 0x017bc0b0ull, 0x01da83c0ull);
    t46_call(c, 0x017db9f0ull, 0x01da83c4ull);
    float s8 = v_get_f32(c, 0u);
    float s0 = m_ldf32(m, x19 + 0x12e8u);
    if (s8 < s0) {
        float s1 = s8 + m_ldf32(m, 0x039d605cu);
        s8 = ((s1 < s8) || (s1 >= s0)) ? s0 : s1;
    } else if (s8 > s0) {
        float s1 = s8 + m_ldf32(m, 0x039d5f24u);
        s8 = ((s8 < s1) || (s1 <= s0)) ? s0 : s1;
    }

    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x017be330ull, 0x01da8414ull);
    v_setf32_zero_hi(c, 0u, s8);
    t46_call(c, 0x017dba00ull, 0x01da841cull);

    uint32_t w8 = m_ld32(m, x19 + 0xf08u);
    if ((w8 & 1u) == 0u) {
        uint32_t w9 = m_ld32(m, x19 + 0xefcu);
        w8 |= 1u;
        m_st32(m, x19 + 0xf08u, w8);
        if ((w9 & (1u << 18)) != 0u) {
            float s2 = m_ldf32(m, x19 + 0xf78u);
            if (s2 != 0.0f) {
                float tgt = m_ldf32(m, x19 + 0xf74u);
                float cur = m_ldf32(m, x19 + 0xf50u);
                if (cur < tgt) {
                    float nxt = s2 + cur;
                    if (nxt >= tgt || nxt < cur) {
                        m_stf32(m, x19 + 0xf50u, tgt);
                        m_st32(m, x19 + 0xefcu, w9 & ~0x40000u);
                    } else {
                        m_stf32(m, x19 + 0xf50u, nxt);
                    }
                } else if (cur > tgt) {
                    float nxt = cur - s2;
                    if (nxt <= tgt || cur < nxt) {
                        m_stf32(m, x19 + 0xf50u, tgt);
                        m_st32(m, x19 + 0xefcu, w9 & ~0x40000u);
                    } else {
                        m_stf32(m, x19 + 0xf50u, nxt);
                    }
                } else {
                    m_st32(m, x19 + 0xefcu, w9 & ~0x40000u);
                }
            } else {
                m_st32(m, x19 + 0xefcu, w9 & ~0x40000u);
            }
        }
    }

    if ((w8 & 4u) == 0u) {
        w8 |= 4u;
        m_st32(m, x19 + 0xf08u, w8);
        uint32_t efc = m_ld32(m, x19 + 0xefcu);
        if ((efc & (1u << 20)) != 0u) {
            uint32_t w9 = m_ld32(m, x19 + 0xf88u);
            if (w9 == 0u) {
                m_st32(m, x19 + 0xefcu, efc & ~0x100000u);
            } else {
                uint32_t comp68 = m_ldp32(m, x19 + 0x68u);
                uint64_t fn140 = m_ld64(m, m_ldp32(m, comp68) + 0x140u);
                c->x[0] = (uint64_t)comp68;
                t46_call(c, fn140, 0x01da8474ull);
                c->x[0] = c->x[0] + 4ull;
                c->x[1] = (uint64_t)m_ld32(m, x19 + 0xf84u);
                c->x[2] = (uint64_t)m_ld32(m, x19 + 0xf88u);
                t46_call_ext(c, hle_game_0101caa0, 0x0101caa0ull, 0x01da8484ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    m_st32(m, x19 + 0xefcu, m_ld32(m, x19 + 0xefcu) & ~0x100000u);
                }
            }
        }
    }

    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x01dac450ull, 0x01da849cull);

    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x01dc80b0ull, 0x01da84a4ull);
    int copy_rot = 1;
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = (uint64_t)x19;
        t46_call_ext(c, hle_game_01dd5bf0, 0x01dd5bf0ull, 0x01da84b0ull);
        uint32_t st2 = (uint32_t)c->x[0];
        m_st32(m, sp_va + 8u, st2);
        if (st2 == 0xcu) copy_rot = 0;
    }
    if (copy_rot) {
        uint32_t comp68 = m_ldp32(m, x19 + 0x68u);
        m_st32(m, x19 + 0xf44u, m_ld32(m, comp68 + 0x2b0u));
        m_st32(m, x19 + 0xf48u, m_ld32(m, comp68 + 0x2b4u));
        m_st32(m, x19 + 0xf4cu, m_ld32(m, comp68 + 0x2b8u));
    }

    if ((m_ld8(m, x19 + 0xefcu) & 0x10u) != 0u) {
        c->x[0] = (uint64_t)x19;
        t46_call(c, 0x01dd5b10ull, 0x01da84ecull);
        float step;
        if ((c->x[0] & 1ull) != 0ull) {
            step = m_ldf32(m, x19 + 0xf60u);
            if (step > 0.0f) {
                t46_call_ext(c, hle_game_01e6fb50, 0x01e6fb50ull, 0x01da8500ull);
                uint32_t sub = (uint32_t)c->x[0] + 0x780u;
                uint64_t fn = m_ld64(m, m_ldp32(m, sub) + 0xf0u);
                c->x[0] = (uint64_t)sub;
                t46_call(c, fn, 0x01da8514ull);
                uint32_t bits = m_ld32(m, (uint32_t)c->x[0]);
                m_st32(m, x19 + 0xf60u, bits);
                step = u32_to_f32(bits);
            }
        } else {
            m_st64(m, x19 + 0xf58u, 0x8000000000000000ull);
            m_st32(m, x19 + 0xf60u, 0u);
            step = 0.0f;
        }
        float cur = m_ldf32(m, x19 + 0xf58u);
        float lim = m_ldf32(m, x19 + 0xf5cu);
        float sum = step + cur;
        float res = ((sum < lim) && (lim < 0.0f)) ? lim : sum;
        m_stf32(m, x19 + 0xf58u, res);
    }

    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x01dac550ull, 0x01da855cull);
    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x01dac780ull, 0x01da8560ull);
    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x01daca00ull, 0x01da8568ull);

    uint32_t efc2 = m_ld32(m, x19 + 0xefcu);
    if ((efc2 & (1u << 25)) == 0u) {
        t46_call_ext(c, hle_game_01e6fb50, 0x01e6fb50ull, 0x01da857cull);
        uint32_t s150 = (uint32_t)c->x[0] + 0x150u;
        c->x[0] = (uint64_t)s150;
        t46_call(c, m_ld64(m, m_ldp32(m, s150) + 0xf0u), 0x01da8590ull);
        float v1 = m_ldf32(m, (uint32_t)c->x[0]);

        t46_call_ext(c, hle_game_01e6fb50, 0x01e6fb50ull, 0x01da8598ull);
        uint32_t s180 = (uint32_t)c->x[0] + 0x180u;
        c->x[0] = (uint64_t)s180;
        t46_call(c, m_ld64(m, m_ldp32(m, s180) + 0xf0u), 0x01da85acull);
        float v2 = m_ldf32(m, (uint32_t)c->x[0]);

        t46_call_ext(c, hle_game_01e6fb50, 0x01e6fb50ull, 0x01da85b4ull);
        uint32_t s1b0 = (uint32_t)c->x[0] + 0x1b0u;
        c->x[0] = (uint64_t)s1b0;
        t46_call(c, m_ld64(m, m_ldp32(m, s1b0) + 0xf0u), 0x01da85c8ull);
        float v3 = m_ldf32(m, (uint32_t)c->x[0]);

        v_setf32_zero_hi(c, 0u, 0.0f);
        v_setf32_zero_hi(c, 1u, v1);
        v_setf32_zero_hi(c, 2u, v2);
        v_setf32_zero_hi(c, 3u, v3);
        c->x[0] = (uint64_t)(x19 + 0xef0u);
        t46_call(c, 0x02eff3d0ull, 0x01da85e0ull);
        efc2 = m_ld32(m, x19 + 0xefcu);
    }

    m_st32(m, x19 + 0xefcu, efc2 & ~0x02000000u);
    c->x[0] = (uint64_t)x19;
    c->x[1] = 0ull;
    t46_call_ext(c, hle_game_01da7b20, 0x01da7b20ull, 0x01da85f8ull);

    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x01e5a6a0ull, 0x01da8600ull);
    t46_call(c, 0x01db5190ull, 0x01da8604ull);
    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x01dd9090ull, 0x01da860cull);
    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x01e25f50ull, 0x01da8614ull);
    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x01e37520ull, 0x01da861cull);
    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x01e075a0ull, 0x01da8624ull);
    c->x[0] = (uint64_t)x19;
    t46_call_ext(c, hle_game_01dacb10, 0x01dacb10ull, 0x01da862cull);
    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x01e38730ull, 0x01da8634ull);

    c->sp = saved_sp;
}

// G2.15: 0x01e1ac10 (546i, HOT0): PlayerMoveSM::stateWalkExec
ACNH_HOT void hle_game_01e1ac10(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0xe0ull);
    c->sp = (uint64_t)sp_va;

    t46_call(c, 0x01dc80a0ull, 0x01e1ac40ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->sp = saved_sp;
        return;
    }

    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x01e254a0ull, 0x01e1ac4cull);
    uint32_t w20 = (uint32_t)c->x[0];
    t46_call(c, 0x01e25d00ull, 0x01e1ac54ull);
    if ((w20 & 1u) != 0u || (c->x[0] & 1ull) == 0ull) {
        c->x[0] = (uint64_t)(sp_va + 0x18u);
        t46_call(c, 0x01d75270ull, 0x01e1ac68ull);

        uint32_t comp68 = m_ldp32(m, x19 + 0x68u);
        m_st32(m, sp_va + 0x18u, m_ld32(m, comp68 + 0x278u));
        m_st32(m, sp_va + 0x1cu, m_ld32(m, comp68 + 0x27cu));
        m_st32(m, sp_va + 0x20u, m_ld32(m, comp68 + 0x280u));
        m_st32(m, sp_va + 0x24u, m_ld32(m, comp68 + 0x2b4u));
        m_st32(m, sp_va + 0x28u, m_ld32(m, comp68 + 0x2dcu));

        uint64_t stick_ptr = (m_ld8(m, x19 + 0xcb0u) == 0u)
                                 ? m_ld64(m, 0x042fbb78u)
                                 : (uint64_t)(x19 + 0xc54u);
        c->x[0] = stick_ptr;
        t46_call_ext(c, hle_game_01e9ec80, 0x01e9ec80ull, 0x01e1acb0ull);
        m_stf32(m, sp_va + 0x2cu, v_get_f32(c, 0u));

        c->x[0] = (uint64_t)(x19 + 0xc30u);
        c->x[8] = (uint64_t)(sp_va + 0x40u);
        t46_call_ext(c, hle_game_01e9eff0, 0x01e9eff0ull, 0x01e1acc0ull);
        m_st32(m, sp_va + 0x30u, m_ld32(m, sp_va + 0x40u));
        m_st32(m, sp_va + 0x40u, m_ld32(m, m_ldp32(m, 0x042d1c88u)));

        c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3f08u));
        c->x[1] = (uint64_t)(sp_va + 0x18u);
        c->x[2] = (uint64_t)(sp_va + 0x40u);
        t46_call(c, 0x01d75280ull, 0x01e1acf0ull);
        uint32_t res = (uint32_t)c->x[0];
        m_st32(m, sp_va + 8u, res);
        if (res == 2u) {
            c->x[0] = (uint64_t)x19;
            c->x[1] = 0xa5ull;
            c->x[2] = 0ull;
            t46_call(c, 0x01dd5d90ull, 0x01e1ad14ull);

            c->x[0] = m_ld64(m, x19 + 0x68u);
            c->x[1] = (uint64_t)(sp_va + 0x18u);
            t46_call(c, 0x0102eae0ull, 0x01e1ad20ull);

            uint32_t c68 = m_ldp32(m, x19 + 0x68u);
            c->x[0] = (uint64_t)c68;
            c->x[1] = (uint64_t)(sp_va + 0x24u);
            t46_call(c, m_ld64(m, m_ldp32(m, c68) + 0x158u), 0x01e1ad34ull);
            c->sp = saved_sp;
            return;
        }
        if (res == 1u) {
            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)m_ld32(m, sp_va + 0x40u);
            c->x[2] = 0ull;
            t46_call(c, 0x01e2d510ull, 0x01e1ad54ull);
            c->sp = saved_sp;
            return;
        }
    }

    c->x[0] = (uint64_t)x19;
    t46_call_ext(c, hle_game_017bc0b0, 0x017bc0b0ull, 0x01e1ad60ull);
    c->x[1] = 0x045c0da8ull;
    c->x[2] = 0ull;
    t46_call_ext(c, hle_game_017d1e60, 0x017d1e60ull, 0x01e1ad70ull);

    uint32_t efc = m_ld32(m, x19 + 0xefcu);
    m_st32(m, x19 + 0xefcu, ((c->x[0] & 1ull) != 0ull) ? (efc | 6u) : (efc & ~6u));

    uint64_t x21_def = m_ld64(m, 0x042fbb78u);
    uint64_t x22_stk = (uint64_t)(x19 + 0xc54u);
    uint32_t x20_a80 = x19 + 0xa80u;
    c->x[0] = (uint64_t)x20_a80;
    c->x[1] = (uint64_t)x19;
    c->x[2] = (m_ld8(m, x19 + 0xcb0u) == 0u) ? x21_def : x22_stk;
    t46_call_ext(c, hle_game_01ea7780, 0x01ea7780ull, 0x01e1adb0ull);

    c->x[0] = (uint64_t)x20_a80;
    t46_call(c, 0x01ea7cb0ull, 0x01e1adb8ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)x19;
        c->x[1] = 0ull;
        t46_call(c, 0x01e2fd90ull, 0x01e1adc8ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->sp = saved_sp;
            return;
        }
    }

    c->x[0] = (uint64_t)x19;
    t46_call_ext(c, hle_game_017bc0b0, 0x017bc0b0ull, 0x01e1add4ull);
    c->x[1] = 0ull;
    t46_call(c, 0x010468d0ull, 0x01e1addcull);

    uint32_t w23 = 0u;
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = (uint64_t)x19;
        t46_call(c, 0x01e43a10ull, 0x01e1adecull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)x19;
            t46_call(c, 0x017c80d0ull, 0x01e1adf8ull);
            if ((uint32_t)c->x[0] == 0xau) {
                m_st32(m, sp_va + 0x18u, 0u);
                if (m_ld32(m, x19 + 0xd5cu) != 0u) {
                    t46_call(c, 0x01e8b1d0ull, 0x01e1ae24ull);
                    if ((c->x[0] & 1ull) == 0ull) {
                        c->x[0] = (uint64_t)x19;
                        c->x[1] = 1ull;
                        t46_call(c, 0x01da9ec0ull, 0x01e1ae34ull);
                        if ((c->x[0] & 1ull) != 0ull) {
                            c->x[0] = (uint64_t)x19;
                            t46_call(c, 0x01db0ed0ull, 0x01e1ae40ull);
                            if (m_ld32(m, x19 + 0xf70u) == 0u) {
                                c->x[0] = (uint64_t)x19;
                                t46_call_ext(c, hle_game_017bc0b0, 0x017bc0b0ull, 0x01e1ae50ull);
                                c->x[1] = 0x045c0da8ull;
                                c->x[2] = 0ull;
                                t46_call_ext(c, hle_game_017d1e60, 0x017d1e60ull, 0x01e1ae60ull);
                                if ((c->x[0] & 1ull) == 0ull) {
                                    c->x[0] = (uint64_t)x19;
                                    t46_call(c, 0x017be330ull, 0x01e1ae6cull);
                                    c->x[1] = 0x045c0da8ull;
                                    c->x[2] = 6ull;
                                    c->x[3] = 0ull;
                                    t46_call(c, 0x017d57a0ull, 0x01e1ae80ull);
                                    m_st32(m, x19 + 0xf70u, 0xcu);
                                }
                            }
                            m_st32(m, x19 + 0xf64u, 0u);
                            m_st32(m, x19 + 0xefcu, m_ld32(m, x19 + 0xefcu) | 6u);
                            w23 = 1u;
                        }
                    }
                }
            }
        }
    }

    uint32_t x20_c30 = x19 + 0xc30u;
    uint32_t f70 = m_ld32(m, x19 + 0xf70u);
    if (f70 != 0u) {
        m_st32(m, x19 + 0xf70u, f70 - 1u);
    }

    c->x[0] = (uint64_t)x19;
    t46_call_ext(c, hle_game_017bc0b0, 0x017bc0b0ull, 0x01e1aeccull);
    c->x[1] = 0ull;
    t46_call(c, 0x010468d0ull, 0x01e1aed4ull);
    if (((w23 | (uint32_t)c->x[0]) & 1u) == 0u) {
        c->x[0] = (m_ld8(m, x19 + 0xcb0u) == 0u) ? x21_def : x22_stk;
        t46_call_ext(c, hle_game_01e9ec80, 0x01e9ec80ull, 0x01e1aeecull);
        m_stf32(m, sp_va + 0x18u, v_get_f32(c, 0u));
        m_st64(m, sp_va + 0x1cu, 0ull);
        m_st32(m, sp_va + 0x24u, 0u);
        m_st8(m,  sp_va + 0x28u, 1u);

        c->x[0] = (uint64_t)x20_c30;
        c->x[8] = (uint64_t)(sp_va + 0x40u);
        t46_call_ext(c, hle_game_01e9eff0, 0x01e9eff0ull, 0x01e1af0cull);
        m_st32(m, sp_va + 0x1cu, m_ld32(m, sp_va + 0x40u));
        m_st32(m, sp_va + 0x20u, m_ld32(m, m_ldp32(m, x19 + 0x68u) + 0x2b4u));

        float f64_s = m_ldf32(m, x19 + 0xf64u) * m_ldf32(m, 0x039d6388u);
        m_st32(m, sp_va + 0x24u, (uint32_t)(int32_t)arm_fcvtzs_i64(f64_s));

        m_st32(m, sp_va + 0x40u, 0xcu);
        c->x[0] = (uint64_t)x19;
        t46_call_ext(c, hle_game_01dd5bf0, 0x01dd5bf0ull, 0x01e1af48ull);
        uint32_t st_cur = (uint32_t)c->x[0];
        m_st32(m, sp_va + 8u, st_cur);
        m_st8(m, sp_va + 0x28u, (st_cur != m_ld32(m, sp_va + 0x40u)) ? 1u : 0u);

        c->x[0] = m_ld64(m, x19 + 0x15c0u);
        c->x[1] = (uint64_t)(sp_va + 0x18u);
        t46_call(c, 0x0266b180ull, 0x01e1af6cull);

        c->x[0] = (m_ld8(m, x19 + 0xcb0u) == 0u) ? x21_def : x22_stk;
        t46_call_ext(c, hle_game_01e9ec80, 0x01e9ec80ull, 0x01e1af7cull);
        float s8 = v_get_f32(c, 0u);

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
        // Wave M M2.4: 0x01e9ec80 is 100% pure read-only; hoist duplicate stick-mag check!
        float s9 = s8;
#else
        c->x[0] = (m_ld8(m, x19 + 0xcb0u) == 0u) ? x21_def : x22_stk;
        t46_call(c, 0x01e9ec80ull, 0x01e1af90ull);
        float s9 = v_get_f32(c, 0u);
#endif
        uint32_t w24 = (s9 > 0.0f) ? 1u : 0u;

        c->x[0] = (uint64_t)x20_c30;
        c->x[8] = (uint64_t)(sp_va + 0x58u);
        t46_call_ext(c, hle_game_01e9eff0, 0x01e9eff0ull, 0x01e1afa8ull);

        uint32_t w25 = 0u;
        if (m_ld8(m, x19 + 0xcb0u) != 0u) {
            m_st32(m, sp_va + 0x18u, 2u);
            if ((m_ld32(m, x19 + 0xc38u) & 4u) != 0u) {
                w25 = 3u;
            }
        }
        float s10 = s8 * s8;
        if (s9 > 0.0f) {
            c->x[0] = (uint64_t)(m_ldp32(m, x19 + 0x68u) + 0x2b4u);
            c->x[1] = (uint64_t)(sp_va + 0x58u);
            t46_call(c, 0x0101d710ull, 0x01e1b020ull);
            s9 = v_get_f32(c, 0u);
        } else {
            s9 = m_ldf32(m, 0x039d6180u);
        }

        float s12 = m_ldf32(m, 0x039d5e24u);
        float s11 = (float)m_ld32(m, m_ldp32(m, x19 + 0x68u) + 0x2b4u) * s12;

        v_setf32_zero_hi(c, 0u, s10);
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(sp_va + 0x58u);
        t46_call(c, 0x01e1a960ull, 0x01e1b04cull);

        c->x[0] = (uint64_t)x19;
        t46_call(c, 0x01dac3e0ull, 0x01e1b054ull);

        float ang_after = (float)m_ld32(m, m_ldp32(m, x19 + 0x68u) + 0x2b4u) * s12;
        m_st32(m, sp_va + 0x18u, 0u);
        v_setf32_zero_hi(c, 0u, s11);
        v_setf32_zero_hi(c, 1u, ang_after);
        c->x[0] = (uint64_t)(sp_va + 0x18u);
        t46_call_ext(c, hle_game_0101c6a0, 0x0101c6a0ull, 0x01e1b074ull);
        float da = m_ldf32(m, sp_va + 0x18u);
        s11 = ((int32_t)(uint32_t)c->x[0] > 0) ? da : arm_fneg_f32(da);
        m_stf32(m, x19 + 0xf64u, s11);

        t46_call(c, 0x01da7550ull, 0x01e1b08cull);
        uint32_t p810 = (uint32_t)c->x[0] + 0x810u;
        c->x[0] = (uint64_t)p810;
        t46_call(c, m_ld64(m, m_ldp32(m, p810) + 0xf0u), 0x01e1b0a0ull);
        float step_eec = m_ldf32(m, (uint32_t)c->x[0]);
        float cur_eec = m_ldf32(m, x19 + 0xeecu);
        if (cur_eec < s10) {
            float nxt = step_eec + cur_eec;
            float res = ((nxt >= s10) || (nxt < cur_eec)) ? s10 : nxt;
            m_stf32(m, x19 + 0xeecu, res);
        } else if (cur_eec > s10) {
            float nxt = cur_eec - step_eec;
            float res = ((nxt <= s10) || (cur_eec < nxt)) ? s10 : nxt;
            m_stf32(m, x19 + 0xeecu, res);
        }

        m_st32(m, sp_va + 0x40u, w25);
        m_stf32(m, sp_va + 0x44u, s10);
        m_st8(m,  sp_va + 0x48u, (uint8_t)w24);
        m_stf32(m, sp_va + 0x4cu, s9);
        c->x[0] = (uint64_t)x20_c30;
        t46_call(c, 0x01e9f010ull, 0x01e1b104ull);
        float s0_f010 = v_get_f32(c, 0u);

        m_stf32(m, sp_va + 0x50u, s0_f010);
        m_st8(m,  sp_va + 0x54u, 1u);
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(sp_va + 0x40u);
        t46_call(c, 0x01e1a330ull, 0x01e1b11cull);
        float s0_turn_scale = v_get_f32(c, 0u);

        m_st32(m, sp_va + 0x18u, m_ld32(m, x19 + 0xf50u));
        m_st8(m,  sp_va + 0x1cu, (uint8_t)w24);
        m_stf32(m, sp_va + 0x20u, s8);
        m_st32(m, sp_va + 0x24u, m_ld32(m, x19 + 0xeecu));
        m_stf32(m, sp_va + 0x28u, s9);
        m_stf32(m, sp_va + 0x2cu, s0_turn_scale);
        m_st32(m, sp_va + 0x30u, w25);
        m_st32(m, sp_va + 0x34u, 0u);
        m_st16(m, sp_va + 0x38u, 1u);
        m_st32(m, sp_va + 0x3cu, m_ld32(m, x19 + 0xed0u));
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(sp_va + 0x18u);
        t46_call_ext(c, hle_game_01e1a4d0, 0x01e1a4d0ull, 0x01e1b154ull);
        float new_f50 = v_get_f32(c, 0u);
        m_stf32(m, x19 + 0xf50u, new_f50);

        c->x[0] = (uint64_t)x19;
        t46_call(c, 0x01db15e0ull, 0x01e1b164ull);
        float spd_ref = v_get_f32(c, 0u);
        t46_call(c, 0x01da7550ull, 0x01e1b16cull);
        uint32_t prm_sub = (uint32_t)c->x[0] + ((new_f50 > spd_ref) ? 0x630u : 0x600u);
        c->x[0] = (uint64_t)prm_sub;
        t46_call(c, m_ld64(m, m_ldp32(m, prm_sub) + 0xf0u), 0x01e1b188ull);
        float lean_step = m_ldf32(m, (uint32_t)c->x[0]);

        float f50_cur = m_ldf32(m, x19 + 0xf50u);
        c->x[0] = (uint64_t)x19;
        t46_call(c, 0x01db15b0ull, 0x01e1b198ull);
        float half_min = v_get_f32(c, 0u) * 0.5f;
        float lean_tgt = (f50_cur > half_min) ? s11 : 0.0f;
        float f6c = m_ldf32(m, x19 + 0xf6cu);
        if (f6c < lean_tgt) {
            float nxt = lean_step + f6c;
            float res = ((nxt >= lean_tgt) || (nxt < f6c)) ? lean_tgt : nxt;
            m_stf32(m, x19 + 0xf6cu, res);
        } else if (f6c > lean_tgt) {
            float nxt = f6c - lean_step;
            float res = ((nxt <= lean_tgt) || (f6c < nxt)) ? lean_tgt : nxt;
            m_stf32(m, x19 + 0xf6cu, res);
        }

        float spd_cur = m_ldf32(m, x19 + 0xf50u);
        t46_call(c, 0x01da7550ull, 0x01e1b1fcull);
        uint32_t p6c0 = (uint32_t)c->x[0] + 0x6c0u;
        c->x[0] = (uint64_t)p6c0;
        t46_call(c, m_ld64(m, m_ldp32(m, p6c0) + 0xf0u), 0x01e1b210ull);
        float spd_min = m_ldf32(m, (uint32_t)c->x[0]);
        float spd_anim = ((spd_cur < spd_min) || (spd_cur == 0.0f)) ? spd_min : spd_cur;

        c->x[0] = (uint64_t)x19;
        t46_call(c, 0x017be330ull, 0x01e1b228ull);
        v_setf32_zero_hi(c, 0u, m_ldf32(m, x19 + 0xf6cu));
        c->x[1] = m_ld64(m, 0x042fd500u);
        t46_call_ext(c, hle_game_017d35e0, 0x017d35e0ull, 0x01e1b238ull);

        c->x[0] = (uint64_t)x19;
        t46_call(c, 0x017be330ull, 0x01e1b240ull);
        v_setf32_zero_hi(c, 0u, spd_anim);
        c->x[1] = m_ld64(m, 0x042fd508u);
        t46_call_ext(c, hle_game_017d35e0, 0x017d35e0ull, 0x01e1b250ull);

        c->x[0] = (uint64_t)x19;
        t46_call(c, 0x017be330ull, 0x01e1b258ull);
        m_st64(m, sp_va + 8u,  m_ld64(m, 0x042d0668u) + 0x10ull);
        m_st64(m, sp_va + 0x10u, 0x0399cd29ull);
        c->x[1] = (uint64_t)(sp_va + 8u);
        c->x[2] = 6ull;
        c->x[3] = 0ull;
        c->x[4] = 0ull;
        t46_call(c, 0x017d4f50ull, 0x01e1b284ull);
    }

    c->x[0] = (m_ld8(m, x19 + 0xcb0u) == 0u) ? x21_def : x22_stk;
    t46_call_ext(c, hle_game_01e9ec80, 0x01e9ec80ull, 0x01e1b294ull);
    float s9_mag_pre = v_get_f32(c, 0u);
    if (s9_mag_pre == 0.0f) {
        uint32_t stk_p = (uint32_t)((m_ld8(m, x19 + 0xcb0u) == 0u) ? x21_def : x22_stk);
        float dx = m_ldf32(m, stk_p + 0u) - m_ldf32(m, x19 + 0xeacu);
        float dy = m_ldf32(m, stk_p + 4u) - m_ldf32(m, x19 + 0xeb0u);
        float dist = t46_fsqrt_checked(c, dx * dx + dy * dy, 0x01e1b43cull);
        if (dist <= m_ldf32(m, 0x039d5e88u)) {
            c->x[0] = (uint64_t)x19;
            c->x[1] = 6ull;
            c->x[2] = 1ull;
            t46_call(c, 0x01dd3460ull, 0x01e1b45cull);
            c->sp = saved_sp;
            return;
        }
    }

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
    float s9_mag = s9_mag_pre;
#else
    c->x[0] = (m_ld8(m, x19 + 0xcb0u) == 0u) ? x21_def : x22_stk;
    t46_call(c, 0x01e9ec80ull, 0x01e1b2f4ull);
    float s9_mag = v_get_f32(c, 0u);
#endif

    c->x[0] = (uint64_t)x20_c30;
    c->x[8] = (uint64_t)(sp_va + 0x18u);
    t46_call_ext(c, hle_game_01e9eff0, 0x01e9eff0ull, 0x01e1b304ull);

    c->x[0] = (uint64_t)(m_ldp32(m, x19 + 0x68u) + 0x2b4u);
    c->x[1] = (uint64_t)(sp_va + 0x18u);
    t46_call(c, 0x0101d760ull, 0x01e1b314ull);
    float s8_ang = v_get_f32(c, 0u);

    t46_call(c, 0x01da7550ull, 0x01e1b31cull);
    uint32_t p9f0 = (uint32_t)c->x[0] + 0x9f0u;
    c->x[0] = (uint64_t)p9f0;
    t46_call(c, m_ld64(m, m_ldp32(m, p9f0) + 0xf0u), 0x01e1b330ull);

    t46_call(c, 0x01da7550ull, 0x01e1b334ull);
    uint32_t pa20 = (uint32_t)c->x[0] + 0xa20u;
    c->x[0] = (uint64_t)pa20;
    t46_call(c, m_ld64(m, m_ldp32(m, pa20) + 0xf0u), 0x01e1b348ull);

    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x01db15e0ull, 0x01e1b350ull);
    float s10_e = v_get_f32(c, 0u);

    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x01db1610ull, 0x01e1b35cull);
    float s11_e = v_get_f32(c, 0u);

    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x01db15e0ull, 0x01e1b368ull);
    float s12_e = v_get_f32(c, 0u);

    if ((w23 & 1u) == 0u && m_ld32(m, x19 + 0xf70u) == 0u) {
        float s13 = m_ldf32(m, 0x039d6328u);
        c->x[0] = (uint64_t)x19;
        t46_call(c, 0x01dd5f50ull, 0x01e1b388ull);
        uint32_t frames = (uint32_t)c->x[0];
        if (!(s9_mag < s13) && frames >= 5u) {
            float thresh = s10_e + (s11_e - s12_e) * s13;
            float spd_now = m_ldf32(m, m_ldp32(m, x19 + 0x68u) + 0x2dcu);
            if (spd_now > thresh) {
                t46_call(c, 0x01da7550ull, 0x01e1b3b8ull);
                uint32_t pab0 = (uint32_t)c->x[0] + 0xab0u;
                c->x[0] = (uint64_t)pab0;
                t46_call(c, m_ld64(m, m_ldp32(m, pab0) + 0xf0u), 0x01e1b3ccull);
                float lim_ang = m_ldf32(m, 0x039d6180u) - m_ldf32(m, (uint32_t)c->x[0]);
                if (s8_ang > lim_ang) {
                    uint32_t c68 = m_ldp32(m, x19 + 0x68u);
                    c->x[0] = (uint64_t)x20_c30;
                    c->x[8] = (uint64_t)(sp_va + 8u);
                    t46_call_ext(c, hle_game_01e9eff0, 0x01e9eff0ull, 0x01e1b3f4ull);
                    uint32_t pi_ang = m_ld32(m, m_ldp32(m, 0x042d6180u)) + m_ld32(m, sp_va + 8u);
                    m_st32(m, sp_va + 0x40u, pi_ang);

                    c->x[0] = (uint64_t)c68;
                    c->x[1] = (uint64_t)(sp_va + 0x40u);
                    t46_call(c, m_ld64(m, m_ldp32(m, c68) + 0x158u), 0x01e1b420ull);

                    c->x[0] = (uint64_t)x19;
                    c->x[1] = 0xcull;
                    c->x[2] = 0ull;
                    t46_call(c, 0x01dd5c40ull, 0x01e1b430ull);
                }
            }
        }
    }

    c->sp = saved_sp;
}

// G2.16: 0x01e9b2e0 (157i, HOT0): PlayerInput::updateStickState
ACNH_HOT void hle_game_01e9b2e0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sp_va;

    t46_call_ext(c, hle_game_01e6fb50, 0x01e6fb50ull, 0x01e9b308ull);
    uint32_t x21 = (uint32_t)c->x[0];
    c->x[0] = (uint64_t)(x21 + 0x150u);
    t46_call(c, m_ld64(m, m_ldp32(m, x21 + 0x150u) + 0xf0u), 0x01e9b31cull);
    c->x[0] = (uint64_t)(x21 + 0x180u);
    t46_call(c, m_ld64(m, m_ldp32(m, x21 + 0x180u) + 0xf0u), 0x01e9b32cull);
    c->x[0] = (uint64_t)(x21 + 0x1b0u);
    t46_call(c, m_ld64(m, m_ldp32(m, x21 + 0x1b0u) + 0xf0u), 0x01e9b33cull);

    uint32_t p10 = m_ldp32(m, x20 + 0x10u);
    float s10 = 0.0f, s9 = 0.0f;
    if (p10 != 0u) {
        s10 = m_ldf32(m, p10 + 0x98u);
        s9  = m_ldf32(m, p10 + 0x9cu);
    }
    float s8 = t46_fsqrt_checked(c, s9 * s9 + s10 * s10, 0x01e9b370ull);

    t46_call_ext(c, hle_game_01e6fb50, 0x01e6fb50ull, 0x01e9b378ull);
    uint32_t p2020 = (uint32_t)c->x[0] + 0x2020u;
    c->x[0] = (uint64_t)p2020;
    t46_call(c, m_ld64(m, m_ldp32(m, p2020) + 0xf0u), 0x01e9b390ull);

    c->x[0] = (uint64_t)(x20 + 0x24u);
    t46_call(c, 0x01e81390ull, 0x01e9b398ull);
    uint32_t r_1390 = (uint32_t)c->x[0];

    int zero_stick = 0;
    if (m_ld8(m, x20 + 1u) != 0u && r_1390 == 1u) {
        zero_stick = 1;
    } else if (m_ld8(m, x20 + 1u) != 0u && m_ld8(m, x20 + 2u) == 0u) {
        t46_call(c, 0x02574c80ull, 0x01e9b544ull);
        if ((c->x[0] & 1ull) != 0ull) {
            zero_stick = 1;
        }
    } else {
        c->x[0] = (uint64_t)(x20 + 0x28u);
        t46_call(c, 0x017c9950ull, 0x01e9b3b8ull);
        if ((c->x[0] & 1ull) != 0ull) {
            zero_stick = 1;
        }
    }

    if (!zero_stick && !(s8 >= m_ldf32(m, 0x039d5bc4u))) {
        zero_stick = 1;
    }

    if (zero_stick) {
        uint32_t z2 = m_ldp32(m, 0x042d1748u);
        s8 = 0.0f;
        m_st32(m, x19 + 0x24u, m_ld32(m, z2 + 0u));
        m_st32(m, x19 + 0x28u, m_ld32(m, z2 + 4u));
    } else {
        m_stf32(m, x19 + 0x24u, s10);
        m_stf32(m, x19 + 0x28u, s9);
        c->x[0] = (uint64_t)(x19 + 0x24u);
        c->x[1] = (uint64_t)m_ld32(m, m_ldp32(m, x19 + 0x40u) + 0x230u);
        t46_call(c, 0x01e9e9e0ull, 0x01e9b428ull);
        m_stf32(m, x19 + 0x24u, v_get_f32(c, 0u));
        m_stf32(m, x19 + 0x28u, v_get_f32(c, 1u));
    }

    float s0_cur = m_ldf32(m, x19 + 0x34u);
    m_stf32(m, x19 + 0x30u, s8);
    if (s0_cur < s8) {
        float s1 = s0_cur + m_ldf32(m, 0x039d5c90u);
        s0_cur = ((s1 >= s8) || (s1 < s0_cur)) ? s8 : s1;
        m_stf32(m, x19 + 0x34u, s0_cur);
    } else if (s0_cur > s8) {
        float s1 = s0_cur + m_ldf32(m, 0x039d5d10u);
        s0_cur = ((s1 <= s8) || (s0_cur < s1)) ? s8 : s1;
        m_stf32(m, x19 + 0x34u, s0_cur);
    }

    if (s0_cur > m_ldf32(m, 0x039d5ed0u)) {
        uint32_t c68 = m_ldp32(m, m_ldp32(m, x19 + 0x40u) + 0x68u);
        c->x[0] = (m_ld8(m, x19 + 0x80u) == 0u)
                      ? m_ld64(m, 0x042fbb78u)
                      : (uint64_t)(x19 + 0x24u);
        c->x[8] = (uint64_t)(sp_va + 8u);
        t46_call(c, 0x01e9e5d0ull, 0x01e9b4c4ull);
        uint32_t w8 = m_ld32(m, sp_va + 8u) - m_ld32(m, c68 + 0x2b4u);
        uint32_t w9 = (((w8 >> 28) + 2u) >> 2) & 3u;
        m_st32(m, x19 + 0x288u, w9);
        if (w9 == 2u) {
            uint32_t half_pi = m_ld32(m, m_ldp32(m, 0x042d0630u)) >> 1;
            uint32_t t = (((w8 - half_pi) >> 28) + 2u) & 0xcu;
            w9 = (t != 4u) ? 3u : 1u;
        }
        m_st32(m, x19 + 0x28cu, w9);
    }

    uint32_t p10_b = m_ldp32(m, x20 + 0x10u);
    if (p10_b != 0u) {
        m_st32(m, x19 + 0x38u, m_ld32(m, p10_b + 0xa0u));
        m_st32(m, x19 + 0x3cu, m_ld32(m, p10_b + 0xa4u));
    } else {
        m_st32(m, x19 + 0x38u, 0u);
        m_st32(m, x19 + 0x3cu, 0u);
    }

    c->sp = saved_sp;
}

// ============================================================================
// Group 3A — PlayerBase::calcPhase1 Callees (8 PCs)
//   0x01da5a90, 0x01daaad0, 0x01daabe0, 0x01daadf0,
//   0x01dab080, 0x01dab4d0, 0x017f60c0, 0x017be3e0
// ============================================================================

// G3A.1: 0x01da5a90 (48i): PlayerSlotTable::clearFlags
ACNH_HOT void hle_game_01da5a90(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    t46_call_ext(c, hle_game_01da4020, 0x01da4020ull, 0x01da5aa4ull);
    if ((c->x[0] & 1ull) == 0ull || m_ld8(m, x19) > 7u) {
        c->sp = saved_sp;
        return;
    }

    static const uint32_t k_offs[3] = { 0x00u, 0x1cu, 0x38u };
    static const uint64_t k_lrs[3]  = { 0x01da5abcull, 0x01da5aecull, 0x01da5b1cull };
    for (uint32_t i = 0u; i < 3u; ++i) {
        c->x[0] = (uint64_t)x19;
        t46_call_ext(c, hle_game_01da4020, 0x01da4020ull, k_lrs[i]);
        uint32_t addr = 0x045bcf48u;
        if ((c->x[0] & 1ull) != 0ull) {
            int8_t sb = (int8_t)m_ld8(m, x19);
            if ((uint8_t)sb < 8u) {
                addr = (uint32_t)((int64_t)addr + (int64_t)sb * 0x54ll);
            }
        }
        m_st8(m, addr + k_offs[i], 0u);
    }

    c->sp = saved_sp;
}

// G3A.2: 0x01daaad0 (68i): PlayerBase::syncAnimFlags
ACNH_HOT void hle_game_01daaad0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;

    uint32_t w20 = ((m_ld8(m, x19 + 0x1014u) & 2u) != 0u) ? 1u : 0u;

    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x017be330ull, 0x01daab58ull);
    c->x[1] = 0x045bd720ull;
    c->x[2] = (uint64_t)w20;
    t46_call_ext(c, hle_game_017d04a0, 0x017d04a0ull, 0x01daab6cull);

    float s8 = (w20 != 0u) ? 1.0f : 0.0f;
    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x017be330ull, 0x01daab84ull);
    v_setf32_zero_hi(c, 0u, s8);
    c->x[1] = 0x045bd730ull;
    t46_call_ext(c, hle_game_017d35e0, 0x017d35e0ull, 0x01daab90ull);

    uint32_t f0c = (uint32_t)m_ld8(m, x19 + 0xf0cu);
    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x017be330ull, 0x01daab9cull);
    c->x[1] = 0x045bd710ull;
    c->x[2] = (uint64_t)f0c;
    t46_call_ext(c, hle_game_017d04a0, 0x017d04a0ull, 0x01daaba8ull);

    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x017be330ull, 0x01daabb0ull);
    uint64_t x20 = c->x[0];
    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x01e25980ull, 0x01daabbcull);
    uint32_t b2 = (uint32_t)c->x[0] & 1u;

    c->x[0] = x20;
    c->x[1] = 0x045bd6f0ull;
    c->x[2] = (uint64_t)b2;
    c->sp = saved_sp;
    t46_tailcall_ext(c, hle_game_017d04a0, 0x017d04a0ull);
}

// G3A.3: 0x01daabe0 (132i): PlayerBase::updateInputController
ACNH_HOT void hle_game_01daabe0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = x19 + 0x15e8u;
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x70ull);
    c->sp = (uint64_t)sp_va;

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d4f90u));
    c->x[1] = (uint64_t)x20;
    t46_call(c, 0x01eab6a0ull, 0x01daac1cull);
    uint32_t w21 = (uint32_t)c->x[0];

    uint32_t w22 = 0u;
    if ((int32_t)w21 >= 0) {
        c->x[0] = (uint64_t)x19;
        t46_call(c, 0x01dc80a0ull, 0x01daac2cull);
        if ((c->x[0] & 1ull) != 0ull &&
            (m_ld32(m, x19 + 0xefcu) & 0x08004000u) == 0x08000000u) {
            t46_call(c, 0x01e869d0ull, 0x01daac50ull);
            if ((c->x[0] & 1ull) == 0ull) {
                c->x[0] = (uint64_t)x20;
                t46_call(c, 0x01e86a60ull, 0x01daac5cull);
                if ((c->x[0] & 1ull) == 0ull) {
                    c->x[0] = (uint64_t)x20;
                    t46_call(c, 0x01e70590ull, 0x01daadb8ull);
                    uint32_t bits_va = (uint32_t)c->x[0];
                    m_st32(m, sp_va + 8u, 1u);
                    w22 = ((m_ld32(m, bits_va) & 2u) == 0u) ? 1u : 0u;
                }
            }
        }
    }

    t46_call(c, 0x01e25d00ull, 0x01daac68ull);
    uint32_t w23 = (uint32_t)c->x[0] & 1u;

    c->x[8] = (uint64_t)(sp_va + 8u);
    t46_call_ext(c, hle_game_01e712f0, 0x01e712f0ull, 0x01daac78ull);

    c->x[0] = (uint64_t)(sp_va + 8u);
    t46_call_ext(c, hle_game_01da4020, 0x01da4020ull, 0x01daac80ull);
    uint32_t id_a = ((c->x[0] & 1ull) != 0ull) ? (uint32_t)m_ld8(m, sp_va + 8u) : 0xffu;

    c->x[0] = (uint64_t)x20;
    t46_call_ext(c, hle_game_01da4020, 0x01da4020ull, 0x01daac98ull);
    uint32_t id_b = ((c->x[0] & 1ull) != 0ull) ? (uint32_t)m_ld8(m, x20) : 0xffu;

    if (id_a == id_b) {
        uint32_t g_ptr = m_ldp32(m, 0x042d3e00u);
        uint32_t mgr = m_ldp32(m, g_ptr);
        uint32_t v = m_ld32(m, mgr + 0x1efcu);
        if (v != 0u) {
            c->x[0] = (uint64_t)(x19 + 0xc30u);
            c->x[1] = (uint64_t)v;
            t46_call(c, 0x01e9ed50ull, 0x01daacc8ull);
            m_st32(m, m_ldp32(m, g_ptr) + 0x1efcu, 0u);
        }
    }

    m_st8(m,  sp_va + 8u,  1u);
    m_st32(m, sp_va + 0xcu, 0u);
    m_st16(m, sp_va + 0x10u, 0x0100u);
    m_st8(m,  sp_va + 0x12u, 0u);
    m_st32(m, sp_va + 0x14u, 0u);
    c->x[0] = (uint64_t)(sp_va + 0x18u);
    c->x[1] = m_ld64(m, 0x042d1d60u);
    t46_call_ext(c, hle_game_01da3fc0, 0x01da3fc0ull, 0x01daacfcull);

    m_st32(m, sp_va + 0x1cu, m_ld32(m, m_ldp32(m, 0x042d1c88u)));
    m_st8(m,  sp_va + 8u,  (uint8_t)w22);
    m_st32(m, sp_va + 0xcu, w21);
    m_st8(m,  sp_va + 0x10u, (uint8_t)w23);

    uint8_t b12 = 0u;
    if (w23 != 0u) {
        c->x[0] = (uint64_t)x19;
        t46_call(c, 0x01e254a0ull, 0x01daad24ull);
        m_st8(m, sp_va + 0x11u, (uint8_t)(c->x[0] & 1ull));
        c->x[0] = (uint64_t)x20;
        t46_call(c, 0x01e70e10ull, 0x01daad34ull);
        b12 = ((uint32_t)c->x[0] != 0u) ? 1u : 0u;
    } else {
        m_st8(m, sp_va + 0x11u, 1u);
    }
    m_st8(m, sp_va + 0x12u, b12);

    c->x[0] = (uint64_t)x20;
    t46_call_ext(c, hle_game_01da4020, 0x01da4020ull, 0x01daad54ull);
    uint8_t id_c = ((c->x[0] & 1ull) != 0ull) ? m_ld8(m, x20) : 0xffu;
    m_st8(m,  sp_va + 0x18u, id_c);
    m_st32(m, sp_va + 0x14u, 0u);
    m_st32(m, sp_va + 0x1cu, m_ld32(m, x19 + 0x230u));

    c->x[0] = (uint64_t)(x19 + 0xc30u);
    c->x[1] = (uint64_t)(sp_va + 8u);
    t46_call_ext(c, hle_game_01e99b10, 0x01e99b10ull, 0x01daad7cull);

    uint32_t efc = m_ld32(m, x19 + 0xefcu);
    m_st32(m, x19 + 0xefcu, ((c->x[0] & 1ull) != 0ull) ? (efc | 0x00200000u) : (efc & ~0x00200000u));

    c->sp = saved_sp;
}

// G3A.4: 0x01daadf0 (162i): PlayerBase::updateFtrPushSensor
ACNH_HOT void hle_game_01daadf0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x90ull);
    c->sp = (uint64_t)sp_va;

    t46_call(c, 0x01dc80b0ull, 0x01daae14ull);
    if ((c->x[0] & 1ull) != 0ull) { c->sp = saved_sp; return; }

    uint32_t x23 = m_ldp32(m, x20 + 0xa0u);
    if (x23 == 0u) { c->sp = saved_sp; return; }

    uint32_t x21 = x20 + 0x15e8u;
    c->x[0] = (uint64_t)x21;
    t46_call(c, 0x01e76d50ull, 0x01daae30ull);
    uint32_t x19 = (uint32_t)c->x[0];
    if (x19 == 0u) { c->sp = saved_sp; return; }

    if (m_ld8(m, x23 + 0x5074u) == 0u) {
        float spd = m_ldf32(m, m_ldp32(m, x20 + 0x68u) + 0x2dcu);
        c->x[0] = (uint64_t)(x19 + 0x50u);
        t46_call(c, 0x01620210ull, 0x01daaf1cull);
        if (spd > m_ldf32(m, 0x039d5e88u)) {
            c->x[0] = (uint64_t)x19;
            c->sp = saved_sp;
            t46_tailcall(c, 0x01620130ull);
            return;
        }
        c->sp = saved_sp;
        return;
    }

    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x01620130ull, 0x01daae4cull);

    uint32_t w22 = m_ld32(m, x23 + 0x2ef4u);
    if (w22 == 0u) {
        m_st32(m, x19 + 0x44u, 0u);
        c->sp = saved_sp;
        return;
    }

    m_st32(m, sp_va, 0u);
    c->x[0] = (uint64_t)(sp_va + 4u);
    t46_call_ext(c, hle_game_01da3fb0, 0x01da3fb0ull, 0x01daae64ull);

    m_st32(m, sp_va + 0x14u, 0u);
    c->x[0] = (uint64_t)x21;
    t46_call_ext(c, hle_game_01da4020, 0x01da4020ull, 0x01daae70ull);
    uint8_t b_id = ((c->x[0] & 1ull) != 0ull) ? m_ld8(m, x21) : 0xffu;
    m_st8(m, sp_va + 4u, b_id);

    uint32_t comp68 = m_ldp32(m, x20 + 0x68u);
    m_st32(m, sp_va + 0x14u, m_ld32(m, comp68 + 0x2b4u));
    m_st32(m, sp_va + 8u,    m_ld32(m, comp68 + 0x278u));
    m_st32(m, sp_va + 0xcu,  m_ld32(m, comp68 + 0x27cu));
    m_st32(m, sp_va + 0x10u, m_ld32(m, comp68 + 0x280u));

    t46_call_ext(c, hle_game_01e6fb50, 0x01e6fb50ull, 0x01daaea4ull);
    uint32_t p2a0 = (uint32_t)c->x[0] + 0x2a0u;
    c->x[0] = (uint64_t)p2a0;
    t46_call(c, m_ld64(m, m_ldp32(m, p2a0) + 0xf0u), 0x01daaeb8ull);
    float rad = m_ldf32(m, (uint32_t)c->x[0]) * m_ldf32(m, 0x039d5db0u);
    m_stf32(m, sp_va + 0x18u, rad);

    m_st32(m, sp_va + 0x4cu, 0xbu);
    c->x[0] = (uint64_t)x20;
    t46_call_ext(c, hle_game_01dd5bf0, 0x01dd5bf0ull, 0x01daaedcull);
    uint32_t st1 = (uint32_t)c->x[0];
    m_st32(m, sp_va + 0x48u, st1);
    uint32_t v2_ptr;
    if (st1 == 0xbu) {
        v2_ptr = (m_ld8(m, x20 + 0xcb0u) == 0u) ? m_ldp32(m, 0x042fbb78u) : (x20 + 0xc54u);
    } else {
        v2_ptr = m_ldp32(m, 0x042d1748u);
    }
    m_st32(m, sp_va + 0x1cu, m_ld32(m, v2_ptr + 0u));
    m_st32(m, sp_va + 0x20u, m_ld32(m, v2_ptr + 4u));

    m_st32(m, sp_va + 0x4cu, 0xbu);
    c->x[0] = (uint64_t)x20;
    t46_call_ext(c, hle_game_01dd5bf0, 0x01dd5bf0ull, 0x01daaf68ull);
    uint32_t st2 = (uint32_t)c->x[0];
    m_st32(m, sp_va + 0x48u, st2);
    uint32_t v3_ptr = (st2 == 0xbu) ? (m_ldp32(m, x20 + 0x68u) + 0x294u) : m_ldp32(m, 0x042d06b0u);
    m_st32(m, sp_va + 0x24u, m_ld32(m, v3_ptr + 0u));
    m_st32(m, sp_va + 0x28u, m_ld32(m, v3_ptr + 4u));
    m_st32(m, sp_va + 0x2cu, m_ld32(m, v3_ptr + 8u));
    m_st8(m,  sp_va + 0x30u, (uint8_t)((m_ld32(m, x20 + 0xf00u) >> 12) & 1u));

    c->x[0] = (uint64_t)x21;
    t46_call(c, 0x01e70590ull, 0x01daafbcull);
    m_st32(m, sp_va + 0x4cu, 0x12u);
    m_st8(m,  sp_va + 0x31u, ((m_ld32(m, (uint32_t)c->x[0]) & (1u << 18)) != 0u) ? 1u : 0u);

    uint32_t arr_base = x23 + 0x2ef8u;
    uint32_t mgr_slot = m_ldp32(m, 0x042d4c98u);
    for (uint32_t idx = 0u; idx < w22; ++idx) {
        uint32_t ent = (idx < 0x40u) ? (arr_base + idx * 0x80u) : arr_base;
        uint32_t key = m_ld32(m, ent + 0x50u);
        if (key != 0u) {
            m_st32(m, sp_va + 0x00u, key);
            m_st32(m, sp_va + 0x34u, m_ld32(m, ent + 0x38u));
            m_st32(m, sp_va + 0x38u, m_ld32(m, ent + 0x3cu));
            m_st32(m, sp_va + 0x3cu, m_ld32(m, ent + 0x40u));
            c->x[0] = m_ld64(m, mgr_slot);
            c->x[1] = (uint64_t)x19;
            c->x[2] = (uint64_t)sp_va;
            t46_call(c, 0x01642c80ull, 0x01dab044ull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->sp = saved_sp;
                return;
            }
        }
    }

    m_st32(m, x19 + 0x44u, 0u);
    c->sp = saved_sp;
}

// G3A.5: 0x01dab080 (273i): PlayerBase::updateSwimOrMoveBlend
ACNH_HOT void hle_game_01dab080(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0xb0ull);
    c->sp = (uint64_t)sp_va;

    m_st32(m, x19 + 0x1588u, m_ld32(m, m_ldp32(m, x19 + 0x68u) + 0x2b4u));

    t46_call(c, 0x01dc80b0ull, 0x01dab0b0ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)x19;
        t46_call(c, 0x017be330ull, 0x01dab0bcull);
        v_setf32_zero_hi(c, 0u, 0.0f);
        c->x[1] = m_ld64(m, 0x042fbb80u);
        t46_call_ext(c, hle_game_017d35e0, 0x017d35e0ull, 0x01dab0d0ull);

        c->x[0] = (uint64_t)x19;
        t46_call(c, 0x017be330ull, 0x01dab0d8ull);
        v_setf32_zero_hi(c, 0u, 0.0f);
        c->x[1] = m_ld64(m, 0x042fbb88u);
        t46_call_ext(c, hle_game_017d35e0, 0x017d35e0ull, 0x01dab0e8ull);

        m_st64(m, x19 + 0xee0u, 0ull);
        c->sp = saved_sp;
        return;
    }

    c->x[0] = (uint64_t)(x19 + 0x15e8u);
    t46_call(c, 0x011f2800ull, 0x01dab0fcull);
    if ((uint32_t)c->x[0] != 0x11u) {
        c->sp = saved_sp;
        return;
    }

    uint32_t zv = m_ldp32(m, 0x042d06b0u);
    uint64_t z01 = m_ld64(m, zv);
    uint32_t z2  = m_ld32(m, zv + 8u);
    m_st64(m, sp_va + 0x30u, z01);
    m_st32(m, sp_va + 0x38u, z2);
    m_st64(m, sp_va + 0x3cu, z01);
    m_st32(m, sp_va + 0x44u, z2);
    m_st64(m, sp_va + 0x48u, 0ull);
    m_st32(m, sp_va + 0x50u, 3u);
    m_st64(m, sp_va + 0x58u, (uint64_t)(m_ldp32(m, x19 + 0x68u) + 0x2b4u));

    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)(sp_va + 0x30u);
    t46_call_ext(c, hle_game_017c5740, 0x017c5740ull, 0x01dab148ull);
    float s8 = 1.0f;
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)(sp_va + 0x30u);
        c->x[8] = (uint64_t)(sp_va + 0x18u);
        t46_call(c, 0x0101d530ull, 0x01dab158ull);
        uint32_t ang = m_ld32(m, m_ldp32(m, 0x042d6180u)) + m_ld32(m, sp_va + 0x18u);
        m_st32(m, sp_va + 8u, ang);

        c->x[0] = (uint64_t)(m_ldp32(m, x19 + 0x68u) + 0x2b4u);
        c->x[1] = (uint64_t)(sp_va + 8u);
        t46_call(c, 0x0101d710ull, 0x01dab180ull);
        float f_ang = v_get_f32(c, 0u) * m_ldf32(m, 0x039d6388u);
        c->x[0] = (uint64_t)arm_fcvtzs_i64(f_ang);
        t46_call_ext(c, hle_game_0101c3a0, 0x0101c3a0ull, 0x01dab194ull);
        float s0 = 1.0f - v_get_f32(c, 0u);
        float c04 = m_ldf32(m, 0x039d62b0u);
        float c06 = m_ldf32(m, 0x039d5e28u);
        float s1 = arm_fmin_f32(s0, 1.0f) * c04 + c06;
        s8 = (s0 < 0.0f) ? c06 : s1;
    }

    c->x[0] = (m_ld8(m, x19 + 0xcb0u) == 0u)
                  ? m_ld64(m, 0x042fbb78u)
                  : (uint64_t)(x19 + 0xc54u);
    t46_call_ext(c, hle_game_01e9ec80, 0x01e9ec80ull, 0x01dab1e8ull);
    s8 = s8 * v_get_f32(c, 0u);

    m_stf32(m, sp_va + 0x18u, s8);
    m_st64(m,  sp_va + 0x1cu, 0ull);
    m_st32(m,  sp_va + 0x24u, 0u);
    m_st8(m,   sp_va + 0x28u, 1u);

    c->x[0] = (uint64_t)(x19 + 0xc30u);
    c->x[8] = (uint64_t)(sp_va + 8u);
    t46_call_ext(c, hle_game_01e9eff0, 0x01e9eff0ull, 0x01dab20cull);
    m_st32(m, sp_va + 0x1cu, m_ld32(m, sp_va + 8u));
    m_st32(m, sp_va + 0x20u, m_ld32(m, m_ldp32(m, x19 + 0x68u) + 0x2b4u));

    c->x[0] = (uint64_t)x19;
    t46_call_ext(c, hle_game_017bc0b0, 0x017bc0b0ull, 0x01dab228ull);
    c->x[1] = 0ull;
    c->x[8] = (uint64_t)(sp_va + 8u);
    t46_call(c, 0x01046fa0ull, 0x01dab234ull);
    m_st32(m, sp_va + 0x24u, m_ld32(m, sp_va + 0xcu));

    m_st32(m, sp_va + 8u, 0xcu);
    c->x[0] = (uint64_t)x19;
    t46_call_ext(c, hle_game_01dd5bf0, 0x01dd5bf0ull, 0x01dab24cull);
    uint32_t st1 = (uint32_t)c->x[0];
    m_st32(m, sp_va + 0x6cu, st1);
    uint8_t b28 = 0u;
    if (st1 != m_ld32(m, sp_va + 8u)) {
        m_st32(m, sp_va + 8u, 0x8du);
        c->x[0] = (uint64_t)x19;
        t46_call_ext(c, hle_game_01dd5bf0, 0x01dd5bf0ull, 0x01dab274ull);
        uint32_t st2 = (uint32_t)c->x[0];
        m_st32(m, sp_va + 0x6cu, st2);
        b28 = (st2 != m_ld32(m, sp_va + 8u)) ? 1u : 0u;
    }
    m_st8(m, sp_va + 0x28u, b28);

    c->x[0] = m_ld64(m, x19 + 0x15c0u);
    c->x[1] = (uint64_t)(sp_va + 0x18u);
    t46_call(c, 0x0266b180ull, 0x01dab298ull);

    m_st32(m, sp_va + 8u, 2u);
    float ee8_cur = m_ldf32(m, x19 + 0xee8u);
    float ee8_tgt = ((m_ld32(m, x19 + 0xc38u) & 4u) != 0u) ? 1.5f : 1.0f;
    float ee8_out = ee8_cur;
    if (ee8_cur < ee8_tgt) {
        float nxt = ee8_cur + m_ldf32(m, 0x039d5e88u);
        if (nxt >= ee8_tgt || nxt < ee8_cur) {
            ee8_out = ee8_tgt;
        } else {
            ee8_out = nxt;
        }
        m_stf32(m, x19 + 0xee8u, ee8_out);
    } else if (ee8_cur > ee8_tgt) {
        float nxt = ee8_cur + m_ldf32(m, 0x039d632cu);
        if (nxt <= ee8_tgt || ee8_cur < nxt) {
            ee8_out = ee8_tgt;
        } else {
            ee8_out = nxt;
        }
        m_stf32(m, x19 + 0xee8u, ee8_out);
    }

    s8 = s8 * ee8_out;
    float ee4_cur = m_ldf32(m, x19 + 0xee4u);
    float s11 = ee4_cur + (-1.0f);
    float s12 = s8 + (-1.0f);
    float s10 = arm_fcmp_abs_f32(s8 - ee4_cur);

    t46_call_ext(c, hle_game_01e6fb50, 0x01e6fb50ull, 0x01dab3ccull);
    uint32_t pf0 = (uint32_t)c->x[0] + 0xf0u;
    c->x[0] = (uint64_t)pf0;
    t46_call(c, m_ld64(m, m_ldp32(m, pf0) + 0xf0u), 0x01dab3d8ull);
    float s9_step = m_ldf32(m, (uint32_t)c->x[0]);

    int snap_s8 = 0;
    if (!(s11 * s12 < 0.0f) && !(s8 > 1.0f)) {
        t46_call_ext(c, hle_game_01e6fb50, 0x01e6fb50ull, 0x01dab3f8ull);
        uint32_t pc0 = (uint32_t)c->x[0] + 0xc0u;
        c->x[0] = (uint64_t)pc0;
        t46_call(c, m_ld64(m, m_ldp32(m, pc0) + 0xf0u), 0x01dab404ull);
        if (!(s10 > m_ldf32(m, (uint32_t)c->x[0]))) {
            snap_s8 = 1;
        }
    }

    if (snap_s8) {
        m_stf32(m, x19 + 0xee4u, s8);
    } else {
        float cur = m_ldf32(m, x19 + 0xee4u);
        if (cur < s8) {
            float nxt = s9_step + cur;
            m_stf32(m, x19 + 0xee4u, (nxt >= s8 || nxt < cur) ? s8 : nxt);
        } else if (cur > s8) {
            float nxt = cur - s9_step;
            m_stf32(m, x19 + 0xee4u, (nxt <= s8 || cur < nxt) ? s8 : nxt);
        }
    }

    uint32_t p15c0 = m_ldp32(m, x19 + 0x15c0u);
    int32_t idx_e0 = (int32_t)m_ld32(m, p15c0 + 0xe0u);
    uint32_t ent = ((uint32_t)idx_e0 < 8u) ? (uint32_t)((int64_t)p15c0 + (int64_t)idx_e0 * 0x1cll) : p15c0;
    m_st32(m, x19 + 0xee0u, m_ld32(m, ent + 0x18u));

    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x017be330ull, 0x01dab480ull);
    v_setf32_zero_hi(c, 0u, m_ldf32(m, x19 + 0xee4u));
    c->x[1] = m_ld64(m, 0x042fbb80u);
    t46_call_ext(c, hle_game_017d35e0, 0x017d35e0ull, 0x01dab490ull);

    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x017be330ull, 0x01dab498ull);
    v_setf32_zero_hi(c, 0u, m_ldf32(m, x19 + 0xee0u));
    c->x[1] = m_ld64(m, 0x042fbb88u);
    t46_call_ext(c, hle_game_017d35e0, 0x017d35e0ull, 0x01dab4a8ull);

    c->sp = saved_sp;
}

// G3A.6: 0x01dab4d0 (219i): PlayerBase::tryEnterDemoWarp
ACNH_HOT void hle_game_01dab4d0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w20 = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x70ull);
    c->sp = (uint64_t)sp_va;

    t46_call(c, 0x01dc80a0ull, 0x01dab4ecull);
    if ((c->x[0] & 1ull) == 0ull || (m_ld8(m, x19 + 0xeffu) & 8u) == 0u) {
        c->x[0] = 0ull; c->sp = saved_sp; return;
    }

    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x01dad250ull, 0x01dab528ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = 0ull; c->sp = saved_sp; return;
    }

    t46_call(c, 0x01e25d00ull, 0x01dab544ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)x19;
        t46_call(c, 0x01e25980ull, 0x01dab550ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = 0ull; c->sp = saved_sp; return;
        }
    }

    if ((int32_t)m_ld32(m, x19 + 0xf1cu) >= 0) {
        c->x[0] = 0ull; c->sp = saved_sp; return;
    }
    if ((m_ld8(m, x19 + 0xefeu) & 0x20u) == 0u) {
        c->x[0] = 0ull; c->sp = saved_sp; return;
    }

    t46_call(c, 0x01e6f3f0ull, 0x01dab5a4ull);
    m_st32(m, sp_va + 0x38u, 1u);
    if ((m_ld32(m, (uint32_t)c->x[0]) & 2u) != 0u) {
        c->x[0] = 0ull; c->sp = saved_sp; return;
    }

    if ((w20 & 1u) == 0u) {
        m_st32(m, sp_va + 0x38u, 0xcu);
        c->x[0] = (uint64_t)x19;
        t46_call_ext(c, hle_game_01dd5bf0, 0x01dd5bf0ull, 0x01dab5f8ull);
        uint32_t st = (uint32_t)c->x[0];
        m_st32(m, sp_va + 0x20u, st);
        if (st != 0xcu) {
            c->x[0] = (uint64_t)(x19 + 0x15e8u);
            c->x[1] = (uint64_t)m_ld32(m, x19 + 0x230u);
            c->x[2] = 1ull;
            t46_call(c, 0x01e88e70ull, 0x01dab620ull);
            if ((c->x[0] & 1ull) == 0ull) {
                c->x[0] = 0ull; c->sp = saved_sp; return;
            }
        }
    }

    c->x[0] = (uint64_t)(m_ldp32(m, x19 + 0x68u) + 0x278u);
    c->x[1] = 0ull;
    t46_call(c, 0x01fefcb0ull, 0x01dab634ull);
    int32_t warp_id = (int32_t)(uint32_t)c->x[0];
    if (warp_id < 0) {
        c->x[0] = 0ull; c->sp = saved_sp; return;
    }

    uint32_t info_va = sp_va + 0x38u; // x29 - 0x28
    m_st32(m, sp_va + 0x48u, 0u);     // x29 - 0x18
    c->x[0] = (uint64_t)info_va;
    c->x[1] = (uint64_t)(uint32_t)warp_id;
    t46_call(c, 0x01fef780ull, 0x01dab64cull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = 0ull; c->sp = saved_sp; return;
    }

    m_st32(m, x19 + 0xf1cu, (uint32_t)warp_id);

    t46_call(c, 0x01e6f3f0ull, 0x01dab660ull);
    uint32_t flags_va = (uint32_t)c->x[0];
    m_st32(m, sp_va + 0x20u, 1u);
    m_st32(m, flags_va, m_ld32(m, flags_va) | 2u);

    uint32_t zv = m_ldp32(m, 0x042d06b0u);
    uint32_t z_ang = m_ld32(m, m_ldp32(m, 0x042d1430u));
    uint64_t z01 = m_ld64(m, zv);
    uint32_t z2  = m_ld32(m, zv + 8u);
    m_st16(m, sp_va + 0x18u, 0x0100u);
    m_st64(m, sp_va + 0x20u, z01);
    m_st32(m, sp_va + 0x28u, z2);
    m_st32(m, sp_va + 0x2cu, z_ang);
    m_st64(m, sp_va + 0x08u, z01);
    m_st32(m, sp_va + 0x10u, z2);
    m_st32(m, sp_va + 0x14u, z_ang);
    m_st16(m, sp_va + 0x30u, 0u);

    uint32_t kind = m_ld32(m, info_va + 0u);
    uint32_t d_x  = m_ld32(m, info_va + 4u);
    uint64_t d_yz = m_ld64(m, info_va + 8u);
    uint32_t d_r  = m_ld32(m, info_va + 0x10u);

    switch (kind) {
    case 1u:
    case 3u:
        m_st32(m, sp_va + 0x20u, d_x);
        m_st64(m, sp_va + 0x24u, d_yz);
        m_st32(m, sp_va + 0x2cu, d_r);
        m_st8(m,  sp_va + 0x30u, 1u);
        m_st8(m,  sp_va + 0x31u, (kind == 3u) ? 1u : 0u);
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(sp_va + 0x20u);
        t46_call(c, 0x01e2f190ull, 0x01dab788ull);
        break;
    case 2u:
    case 4u:
        m_st32(m, sp_va + 0x20u, d_x);
        m_st64(m, sp_va + 0x24u, d_yz);
        m_st32(m, sp_va + 0x2cu, d_r);
        m_st8(m,  sp_va + 0x30u, 0u);
        m_st8(m,  sp_va + 0x31u, (kind == 4u) ? 1u : 0u);
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(sp_va + 0x20u);
        t46_call(c, 0x01e2f190ull, 0x01dab788ull);
        break;
    case 5u:
    case 6u:
    case 7u:
        m_st32(m, sp_va + 0x08u, d_x);
        m_st64(m, sp_va + 0x0cu, d_yz);
        m_st32(m, sp_va + 0x14u, d_r);
        m_st16(m, sp_va + 0x18u, (kind == 5u) ? 0x0000u : ((kind == 6u) ? 0x0001u : 0x0101u));
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(sp_va + 0x08u);
        t46_call(c, 0x01e2e160ull, 0x01dab828ull);
        break;
    default:
        c->x[0] = (uint64_t)x19;
        c->x[1] = 0xeull;
        c->x[2] = 0ull;
        t46_call(c, 0x01dd5c40ull, 0x01dab79cull);
        {
            uint32_t efc = m_ld32(m, x19 + 0xefcu);
            if ((efc & 0x00400000u) == 0u) {
                m_st32(m, x19 + 0xefcu, efc | 0x00400000u);
                c->x[0] = (uint64_t)(x19 + 0xf20u);
                c->x[1] = 0x3cull;
                t46_call(c, 0x01804f90ull, 0x01dab7b8ull);
            }
        }
        break;
    }

    c->x[0] = 1ull;
    c->sp = saved_sp;
}

// G3A.7: 0x017f60c0 (49i, pure leaf): ActorEffectTimer::expireFourSlots
ACNH_HOT void hle_game_017f60c0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t g_slot = m_ldp32(m, 0x042d0600u);
    for (uint32_t off = 0x70u; off <= 0x1f0u; off += 0x80u) {
        if (m_ld8(m, self + off + 8u) != 0u && m_ld8(m, self + off + 2u) == 0u) {
            uint32_t cur_frame = m_ld32(m, m_ldp32(m, g_slot) + 0x508u);
            if (m_ld32(m, self + off + 0xcu) != cur_frame) {
                m_st8(m, self + off + 8u, 0u);
            }
        }
    }
}

// Helper for 0x017be3e0: get [x19 + 0x60] or lazy-init static default at 0x0449e370
static uint32_t t46_017be3e0_get_p60(Cpu *c, uint32_t x19, uint64_t lr_acq, uint64_t lr_ctor, uint64_t lr_atexit, uint64_t lr_rel) {
    uint8_t *m = c->mem;
    uint32_t p60 = m_ldp32(m, x19 + 0x60u);
    if (p60 != 0u) return p60;
    if ((t46_ldarb(m, 0x044a2cb0u) & 1u) == 0u) {
        c->x[0] = 0x044a2cb0ull;
        t46_call(c, 0x0320e3e0ull, lr_acq);
        if ((uint32_t)c->x[0] != 0u) {
            c->x[0] = 0x0449e370ull;
            t46_call(c, 0x017cd010ull, lr_ctor);
            c->x[0] = m_ld64(m, 0x042e8d28u);
            c->x[1] = 0x0449e370ull;
            c->x[2] = 0x0401c000ull;
            t46_call(c, 0x010001c0ull, lr_atexit);
            c->x[0] = 0x044a2cb0ull;
            t46_call(c, 0x0320e3f0ull, lr_rel);
        }
    }
    return 0x0449e370u;
}

// G3A.8: 0x017be3e0 (143i): ActorBase::syncSubModelBonePose
ACNH_HOT void hle_game_017be3e0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w1  = (uint32_t)c->x[1];
    if (m_ld64(m, x19 + 0x2d8u) == 0ull) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp_va;

    if ((w1 & 1u) != 0u) {
        uint32_t p60_a = t46_017be3e0_get_p60(c, x19, 0x017be548ull, 0x017be55cull, 0x017be574ull, 0x017be580ull);
        c->x[0] = (uint64_t)p60_a;
        t46_call(c, m_ld64(m, m_ldp32(m, p60_a) + 0xf8u), 0x017be434ull);
        uint32_t w20 = (uint32_t)c->x[0] & 1u;

        uint32_t p60_b = t46_017be3e0_get_p60(c, x19, 0x017be590ull, 0x017be5a4ull, 0x017be5bcull, 0x017be5c8ull);
        c->x[0] = (uint64_t)p60_b;
        c->x[1] = 1ull;
        t46_call(c, m_ld64(m, m_ldp32(m, p60_b) + 0x4c0u), 0x017be468ull);

        c->x[0] = m_ld64(m, x19 + 0x60u);
        t46_call_ext(c, hle_game_01044be0, 0x01044be0ull, 0x017be470ull);

        uint32_t p60_c = t46_017be3e0_get_p60(c, x19, 0x017be5dcull, 0x017be5f0ull, 0x017be608ull, 0x017be614ull);
        c->x[0] = (uint64_t)p60_c;
        c->x[1] = (uint64_t)w20;
        t46_call(c, m_ld64(m, m_ldp32(m, p60_c) + 0x4c0u), 0x017be4a0ull);
    }

    uint32_t p60_d = t46_017be3e0_get_p60(c, x19, 0x017be500ull, 0x017be514ull, 0x017be52cull, 0x017be538ull);
    c->x[0] = (uint64_t)p60_d;
    c->x[1] = 2ull;
    c->x[2] = (uint64_t)sp_va;
    t46_call_ext(c, hle_game_017cf9a0, 0x017cf9a0ull, 0x017be4d0ull);

    c->x[0] = m_ld64(m, x19 + 0x2d8u);
    c->x[1] = m_ld64(m, x19 + 0x60u);
    c->x[2] = (uint64_t)sp_va;
    t46_call(c, 0x017f8a70ull, 0x017be4e0ull);

    c->sp = saved_sp;
}

// ============================================================================
// Group 3B — FieldGridCull::calcPhase1 Walking Callees (3 PCs)
//   0x01618b30, 0x0161a080, 0x0161a3b0
// ============================================================================

// Shared helper for FieldGridCull::destroyRingItems (0x01618b30 & 0x0161a3b0)
static inline void t46_fgc_destroy_ring(Cpu *c, uint32_t ring_base, uint32_t unit_va, uint64_t lr_elem, uint64_t lr_unit) {
    const uint8_t *m = c->mem;
    int32_t count = (int32_t)m_ld32(m, ring_base + 0x10u);
    for (int32_t i = 0; i < count; ++i) {
        int32_t cap  = (int32_t)m_ld32(m, ring_base + 0x08u);
        int32_t head = (int32_t)m_ld32(m, ring_base + 0x0cu);
        uint32_t buf = m_ldp32(m, ring_base + 0x00u);
        int32_t sum  = i + head;
        int32_t idx  = (sum < cap) ? sum : (sum - cap);
        c->x[0] = (uint64_t)((int64_t)buf + (int64_t)idx * 0x18ll);
        t46_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, lr_elem);
        count = (int32_t)m_ld32(m, ring_base + 0x10u);
    }
    c->x[0] = (uint64_t)unit_va;
    t46_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, lr_unit);
}

// G3B.1: 0x01618b30 (455i): FieldGridCull::spawnVisiblePutItems
ACNH_HOT void hle_game_01618b30(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x23 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x1a0ull);
    c->sp = (uint64_t)sp_va;

    uint32_t list_head = x23 + 0x1578u;
    uint32_t list_end_node = x23 + 0x14d8u;
    m_st64(m, sp_va + 8u, (uint64_t)list_head);

    uint64_t total_mem = 0ull;
    uint32_t active_cnt = 0u;
    uint32_t cur_link = m_ldp32(m, x23 + 0x1580u);
    if (cur_link != list_head) {
        uint32_t node = cur_link - 0xa0u;
        while (node != list_end_node) {
            cur_link = m_ldp32(m, cur_link + 8u);
            m_st64(m, sp_va + 0x78u, 0ull);
            c->x[1] = (uint64_t)(sp_va + 0x78u);
            c->x[2] = (uint64_t)node;
            t46_call(c, 0x01619d40ull, 0x01618b90ull);
            if ((c->x[0] & 1ull) != 0ull) {
                total_mem += m_ld64(m, sp_va + 0x78u);
                active_cnt += 1u;
            }
            node = cur_link - 0xa0u;
        }
    }

    uint64_t base_mem = m_ld64(m, x23 + 0x16e28u);
    uint32_t query_va = sp_va + 0x120u; // x29 - 0x70
    c->x[0] = (uint64_t)query_va;
    t46_call_ext(c, hle_game_01a13760, 0x01a13760ull, 0x01618bccull);
    m_st32(m, sp_va + 0x118u, 0u); // x29 - 0x78
    m_st64(m, query_va, m_ld64(m, 0x042d6df8u) + 0x10ull);

    uint32_t x22 = m_ldp32(m, x23 + 0x1580u);
    uint32_t x21 = x22 - 0xa0u;
    if (x21 != list_end_node) {
        uint64_t x25_vt_base = m_ld64(m, 0x042e67f0u);
        uint64_t vt_4be8 = x25_vt_base + 0x10ull;
        uint64_t vt_0fa8 = m_ld64(m, 0x042d1dd0u) + 0x10ull;
        uint32_t x20_unit = sp_va + 0x80u;
        uint32_t ring_base = sp_va + 0x98u;
        uint32_t ring_buf  = sp_va + 0xacu;
        uint32_t tail_buf  = sp_va + 0x110u;

        m_st64(m, sp_va + 0x30u, (uint64_t)ring_base);
        m_st64(m, sp_va + 0x20u, (uint64_t)tail_buf);
        m_st64(m, sp_va + 0x28u, (uint64_t)ring_buf);
        uint64_t min_m = (base_mem < total_mem) ? base_mem : total_mem;
        uint64_t cur_mem = base_mem - min_m;
        m_st64(m, sp_va + 0x38u, cur_mem);
        m_st64(m, sp_va + 0x18u, vt_4be8);
        m_st64(m, sp_va + 0x00u, vt_0fa8);

        for (;;) {
            x22 = m_ldp32(m, x22 + 8u);
            if (m_ld8(m, x21 + 0x9eu) != 0u) {
                x21 = x22 - 0xa0u;
                if (x21 == list_end_node) break;
                continue;
            }

            m_st64(m, sp_va + 0x78u, vt_4be8);
            c->x[0] = (uint64_t)x20_unit;
            c->x[1] = (uint64_t)(x21 + 8u);
            t46_call_ext(c, hle_game_0152b3a0, 0x0152b3a0ull, 0x01618cfcu);

            m_st32(m, sp_va + 0x90u, m_ld32(m, x21 + 0x18u));
            m_st64(m, sp_va + 0x98u, (uint64_t)ring_buf);
            m_st64(m, sp_va + 0xa0u, 4ull);
            m_st32(m, sp_va + 0xa8u, 0u);
            c->x[0] = (uint64_t)ring_base;
            c->x[1] = (uint64_t)(x21 + 0x20u);
            t46_call(c, 0x0161ac10ull, 0x01618d20ull);

            m_st32(m, tail_buf + 3u, m_ld32(m, x21 + 0x9bu));
            m_st32(m, tail_buf + 0u, m_ld32(m, x21 + 0x98u));

            c->x[0] = (uint64_t)x23;
            t46_call(c, 0x01614570ull, 0x01618d3cull);
            uint32_t w19_cap = m_ld32(m, (uint32_t)c->x[0] + 0x298u);

            c->x[0] = (uint64_t)query_va;
            c->x[1] = (uint64_t)m_ld32(m, sp_va + 0x118u);
            c->x[2] = (uint64_t)x20_unit;
            t46_call(c, 0x0163cc00ull, 0x01618d50ull);
            uint32_t actor_id = m_ld32(m, (uint32_t)c->x[0]);
            m_st32(m, sp_va + 0x70u, actor_id);

            uint32_t status = 0u; // 0 = done/normal, 7 = continue, 1 = break
            int run_ring_spawn = 0;

            if (actor_id != 0u) {
                c->x[0] = (uint64_t)(sp_va + 0x48u);
                c->x[1] = (uint64_t)(sp_va + 0x70u);
                c->x[2] = 0ull;
                t46_call_ext(c, hle_game_0103fa40, 0x0103fa40ull, 0x01618d6cull);
                uint32_t obj = m_ldp32(m, sp_va + 0x48u);
                if (obj != 0u) {
                    t46_init_rtti_guard(c, m_ldp32(m, 0x042d6e08u), m_ldp32(m, 0x042d6e10u), vt_0fa8, 0x01618c80ull, 0x01618ca8ull);
                    c->x[0] = (uint64_t)obj;
                    c->x[1] = m_ld64(m, 0x042d6e10u);
                    t46_call(c, m_ld64(m, m_ldp32(m, obj) + 0x20u), 0x01618d9cull);
                    if ((c->x[0] & 1ull) == 0ull) m_st8(m, sp_va + 0x51u, 0u);
                }
                uint64_t cost;
                if (m_ld8(m, sp_va + 0x52u) != 0u) {
                    c->x[0] = m_ld64(m, m_ldp32(m, sp_va + 0x48u) + 0x78u);
                    t46_call(c, 0x010562b0ull, 0x01618db8ull);
                    cost = c->x[0];
                } else {
                    c->x[0] = (uint64_t)query_va;
                    c->x[1] = (uint64_t)m_ld32(m, sp_va + 0x118u);
                    c->x[2] = (uint64_t)x20_unit;
                    c->x[8] = (uint64_t)(sp_va + 0x68u);
                    t46_call(c, 0x01a13f30ull, 0x01618ef8ull);
                    c->x[0] = (uint64_t)(sp_va + 0x68u);
                    t46_call(c, 0x01647c40ull, 0x01618f00ull);
                    cost = c->x[0];
                }
                uint64_t next_mem = cost + m_ld64(m, sp_va + 0x38u);
                if (next_mem >= 0x0f7f4900ull) {
                    c->x[0] = (uint64_t)(sp_va + 0x48u);
                    t46_call_ext(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x01619134ull);
                    status = 1u;
                } else {
                    active_cnt -= 1u;
                    m_st8(m, x21 + 0x9du, 1u);
                    c->x[0] = (uint64_t)(sp_va + 0x48u);
                    t46_call_ext(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x01618f30ull);
                    m_st64(m, sp_va + 0x38u, next_mem);
                    run_ring_spawn = 1;
                }
            } else {
                if (w19_cap == 0u) {
                    status = 7u;
                } else {
                    c->x[0] = (uint64_t)x23;
                    t46_call(c, 0x01614570ull, 0x01618dc8ull);
                    int32_t rem = 0xc8 - (int32_t)m_ld32(m, (uint32_t)c->x[0] + 0x390u);
                    c->x[0] = (uint64_t)(sp_va + 0x78u);
                    t46_call(c, 0x01656f10ull, 0x01618ddcull);
                    if (rem < (int32_t)(uint32_t)c->x[0]) {
                        status = 7u;
                    } else {
                        c->x[0] = (uint64_t)query_va;
                        c->x[1] = (uint64_t)m_ld32(m, sp_va + 0x118u);
                        c->x[2] = (uint64_t)x20_unit;
                        c->x[8] = (uint64_t)(sp_va + 0x48u);
                        t46_call(c, 0x01a13f30ull, 0x01618df8ull);
                        c->x[0] = (uint64_t)(sp_va + 0x48u);
                        t46_call_ext(c, hle_game_01f58d00, 0x01f58d00ull, 0x01618e00ull);
                        if ((c->x[0] & 1ull) == 0ull) {
                            status = 7u;
                        } else {
                            c->x[0] = (uint64_t)(sp_va + 0x48u);
                            t46_call(c, 0x01647c40ull, 0x01618e0cull);
                            uint64_t item_cost = c->x[0];
                            uint64_t cand_mem = item_cost + m_ld64(m, sp_va + 0x38u);
                            if (cand_mem <= 0x0f7f48ffull) {
                                c->x[0] = (uint64_t)(sp_va + 0x48u);
                                t46_call(c, 0x01f59470ull, 0x01619144ull);
                                if ((c->x[0] & 1ull) == 0ull) {
                                    status = 7u;
                                } else {
                                    c->x[0] = (uint64_t)(sp_va + 0x48u);
                                    t46_call(c, 0x01f58e20ull, 0x01619150ull);
                                    if ((c->x[0] & 1ull) == 0ull) {
                                        status = 7u;
                                    } else {
                                        m_st32(m, sp_va + 0x68u, 0u);
                                        c->x[0] = (uint64_t)x23;
                                        t46_call(c, 0x01614570ull, 0x01619160ull);
                                        c->x[1] = (uint64_t)(sp_va + 0x68u);
                                        c->x[2] = (uint64_t)(sp_va + 0x48u);
                                        c->x[3] = (uint64_t)x20_unit;
                                        c->x[4] = (uint64_t)(sp_va + 0x118u);
                                        t46_call(c, 0x01610980ull, 0x01619174ull);
                                        if (m_ld32(m, sp_va + 0x68u) != 6u) {
                                            status = 7u;
                                        } else {
                                            m_st8(m, x21 + 0x9du, 1u);
                                            m_st64(m, sp_va + 0x38u, cand_mem);
                                            run_ring_spawn = 1;
                                        }
                                    }
                                }
                            } else {
                                if ((int32_t)active_cnt < 1) {
                                    status = 1u;
                                } else {
                                    uint32_t rev_link = m_ldp32(m, list_head);
                                    uint32_t rev_node = rev_link - 0xa0u;
                                    int freed_enough = 0;
                                    while (rev_node != list_end_node) {
                                        rev_link = m_ldp32(m, rev_link);
                                        m_st64(m, sp_va + 0x68u, 0ull);
                                        if (m_ld8(m, rev_node + 0x9eu) == 0u) {
                                            if (m_ld32(m, rev_node + 0x10u) == m_ld32(m, sp_va + 0x88u) &&
                                                m_ld32(m, rev_node + 0x14u) == m_ld32(m, sp_va + 0x8cu)) {
                                                break;
                                            }
                                            c->x[1] = (uint64_t)(sp_va + 0x68u);
                                            c->x[2] = (uint64_t)rev_node;
                                            t46_call(c, 0x01619d40ull, 0x01618e90ull);
                                            uint64_t cur_m = m_ld64(m, sp_va + 0x38u);
                                            if ((c->x[0] & 1ull) != 0ull) {
                                                cur_m -= m_ld64(m, sp_va + 0x68u);
                                                active_cnt -= 1u;
                                                m_st8(m, rev_node + 0x9eu, 1u);
                                            }
                                            if (cur_m + item_cost < 0x0f7f4900ull) {
                                                m_st8(m, x21 + 0x9du, 1u);
                                                m_st64(m, sp_va + 0x38u, cur_m + item_cost);
                                                freed_enough = 1;
                                                break;
                                            }
                                            m_st64(m, sp_va + 0x38u, cur_m);
                                        }
                                        rev_node = rev_link - 0xa0u;
                                    }
                                    if (freed_enough) {
                                        run_ring_spawn = 1;
                                    } else {
                                        status = 1u;
                                    }
                                }
                            }
                        }
                    }
                }
            }

            if (run_ring_spawn) {
                if (m_ld32(m, sp_va + 0xa8u) == 0u) {
                    m_st64(m, sp_va + 0x78u, vt_4be8);
                    c->x[0] = (uint64_t)x20_unit;
                    t46_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x016191a4ull);
                    x21 = x22 - 0xa0u;
                    if (x21 == list_end_node) break;
                    continue;
                }
                c->x[0] = (uint64_t)(sp_va + 0x70u);
                t46_call(c, 0x0163ef40ull, 0x01618f44ull);
                int do_ring_loop = 1;
                if ((c->x[0] & 1ull) != 0ull) {
                    m_st64(m, sp_va + 0x10u, (uint64_t)x23);
                    c->x[0] = (uint64_t)(sp_va + 0x48u);
                    c->x[1] = (uint64_t)(sp_va + 0x70u);
                    c->x[2] = 0ull;
                    t46_call_ext(c, hle_game_0103fa40, 0x0103fa40ull, 0x01618f5cull);
                    uint32_t obj = m_ldp32(m, sp_va + 0x48u);
                    if (obj != 0u) {
                        t46_init_rtti_guard(c, m_ldp32(m, 0x042d6e08u), m_ldp32(m, 0x042d6e10u), vt_0fa8, 0x01618cb8ull, 0x01618cd8ull);
                        c->x[0] = (uint64_t)obj;
                        c->x[1] = m_ld64(m, 0x042d6e10u);
                        t46_call(c, m_ld64(m, m_ldp32(m, obj) + 0x20u), 0x01618f8cull);
                        if ((c->x[0] & 1ull) == 0ull) m_st8(m, sp_va + 0x51u, 0u);
                    }
                    uint64_t p48 = m_ld64(m, sp_va + 0x48u);
                    uint8_t b50 = m_ld8(m, sp_va + 0x50u);
                    uint8_t b51 = m_ld8(m, sp_va + 0x51u);
                    uint8_t b52 = m_ld8(m, sp_va + 0x52u);
                    c->x[0] = (uint64_t)(sp_va + 0x48u);
                    t46_call_ext(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x01618facull);
                    if (p48 == 0ull || b50 == 0u || b51 == 0u || b52 == 0u) {
                        status = 7u;
                        do_ring_loop = 0;
                    }
                }
                if (do_ring_loop) {
                    m_st32(m, sp_va + 0x60u, m_ld32(m, sp_va + 0x118u) + 1u);
                    uint32_t cnt = m_ld32(m, sp_va + 0xa8u);
                    for (uint32_t ri = 0u; ri < cnt; ++ri) {
                        int32_t cap  = (int32_t)m_ld32(m, sp_va + 0xa0u);
                        int32_t head = (int32_t)m_ld32(m, sp_va + 0xa4u);
                        uint32_t buf = m_ldp32(m, sp_va + 0x98u);
                        int32_t sum  = (int32_t)ri + head;
                        int32_t idx  = (sum < cap) ? sum : (sum - cap);
                        uint32_t elem = (uint32_t)((int64_t)buf + (int64_t)idx * 0x18ll);

                        c->x[0] = (uint64_t)(sp_va + 0x48u);
                        c->x[1] = (uint64_t)elem;
                        t46_call_ext(c, hle_game_0152b3a0, 0x0152b3a0ull, 0x01619014ull);
                        m_st32(m, sp_va + 0x58u, m_ld32(m, elem + 0x10u));

                        c->x[0] = (uint64_t)query_va;
                        c->x[1] = (uint64_t)m_ld32(m, sp_va + 0x60u);
                        c->x[2] = (uint64_t)(sp_va + 0x48u);
                        t46_call(c, 0x0163cc00ull, 0x0161902cull);
                        uint32_t sub_id = m_ld32(m, (uint32_t)c->x[0]);
                        int break_ring = 0;
                        if (sub_id == 0u) {
                            c->x[0] = (uint64_t)query_va;
                            c->x[1] = (uint64_t)m_ld32(m, sp_va + 0x60u);
                            c->x[2] = (uint64_t)(sp_va + 0x48u);
                            c->x[8] = (uint64_t)(sp_va + 0x68u);
                            t46_call(c, 0x01a13f30ull, 0x0161906cull);
                            c->x[0] = (uint64_t)(sp_va + 0x68u);
                            t46_call_ext(c, hle_game_01f58d00, 0x01f58d00ull, 0x01619074ull);
                            if ((c->x[0] & 1ull) != 0ull) {
                                c->x[0] = (uint64_t)(sp_va + 0x68u);
                                t46_call(c, 0x01647c40ull, 0x01619084ull);
                                uint64_t nm = c->x[0] + m_ld64(m, sp_va + 0x38u);
                                if (nm > 0x0f7f48ffull) {
                                    break_ring = 1;
                                } else {
                                    c->x[0] = (uint64_t)(sp_va + 0x68u);
                                    t46_call(c, 0x01f59470ull, 0x016190bcull);
                                    if ((c->x[0] & 1ull) != 0ull) {
                                        c->x[0] = (uint64_t)(sp_va + 0x68u);
                                        t46_call(c, 0x01f58e20ull, 0x016190ccull);
                                        if ((c->x[0] & 1ull) != 0ull) {
                                            m_st32(m, sp_va + 0x40u, 0u);
                                            c->x[0] = (uint64_t)x23;
                                            t46_call(c, 0x01614570ull, 0x016190e0ull);
                                            c->x[1] = (uint64_t)(sp_va + 0x40u);
                                            c->x[2] = (uint64_t)(sp_va + 0x68u);
                                            c->x[3] = (uint64_t)(sp_va + 0x48u);
                                            c->x[4] = (uint64_t)(sp_va + 0x60u);
                                            t46_call(c, 0x01610980ull, 0x016190f4ull);
                                            if (m_ld32(m, sp_va + 0x40u) == 6u) {
                                                m_st64(m, sp_va + 0x38u, nm);
                                            }
                                        }
                                    }
                                }
                            }
                        }
                        c->x[0] = (uint64_t)(sp_va + 0x48u);
                        t46_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull,
                                     (sub_id != 0u) ? 0x01619040ull : (break_ring ? 0x016190a8ull : 0x01619114ull));
                        if (break_ring) break;
                    }
                    status = 0u;
                }
            }

            m_st64(m, sp_va + 0x78u, vt_4be8);
            t46_fgc_destroy_ring(c, ring_base, x20_unit, 0x016191f4ull, 0x0161920cull);
            if (status != 7u && status != 0u) {
                break;
            }
            x21 = x22 - 0xa0u;
            if (x21 == list_end_node) break;
        }
    }

    c->x[0] = (uint64_t)query_va;
    t46_call_ext(c, hle_game_01a13820, 0x01a13820ull, 0x0161922cull);
    c->sp = saved_sp;
}

// G3B.2: 0x0161a080 (201i): FieldGridCull::despawnOutOfRangePutItems
ACNH_HOT void hle_game_0161a080(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0xa0ull);
    c->sp = (uint64_t)sp_va;

    c->x[0] = (uint64_t)(sp_va + 0x28u);
    t46_call_ext(c, hle_game_01a13760, 0x01a13760ull, 0x0161a0acull);
    m_st64(m, sp_va + 0x28u, m_ld64(m, 0x042d6df8u) + 0x10ull);

    uint32_t list288 = x19 + 0x288u;
    uint32_t nd = m_ldp32(m, x19 + 0x290u);
    while (nd != list288) {
        uint32_t nxt = m_ldp32(m, nd + 8u);
        c->x[0] = (uint64_t)nd;
        t46_call_ext(c, hle_game_02967c60, 0x02967c60ull, 0x0161a0d8ull);
        m_st32(m, x19 + 0x298u, m_ld32(m, x19 + 0x298u) - 1u);
        uint32_t slot = nd - 8u;
        m_st64(m, slot, m_ld64(m, x19 + 0x2a0u));
        m_st64(m, x19 + 0x2a0u, (uint64_t)slot);
        nd = nxt;
    }

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
    // Wave M M2.5: Hoist 0x01614570(self) = [self+0x48] ONCE out of both loops,
    // and inline 0x015fde40, UnitPos, 0x01a0ead0 (trapezoid AABB), and 0x0152c770 (rect)!
    uint32_t owner_mgr = m_ldp32(m, x19 + 0x48u);
    uint32_t link      = m_ldp32(m, owner_mgr + 0x340u);
    int64_t  off34c    = (int64_t)(int32_t)m_ld32(m, owner_mgr + 0x34cu);
    uint32_t x26       = m_ldp32(m, link + 8u);
    uint32_t x22       = (uint32_t)((int64_t)link - off34c);
    uint32_t end_node  = (uint32_t)((int64_t)(owner_mgr + 0x338u) - off34c);

    if (x22 != end_node) {
        uint32_t box_va   = x19 + 0x16d98u;
        uint32_t rect_va  = x19 + 0x16e30u;
        uint32_t g_e08    = m_ldp32(m, 0x042d6e08u);
        uint32_t g_e10    = m_ldp32(m, 0x042d6e10u);
        uint64_t vt_0fa8  = m_ld64(m, 0x042d1dd0u) + 0x10ull;

        do {
            m_st32(m, sp_va + 8u, m_ld32(m, owner_mgr + 0x230u));

            c->x[0] = (uint64_t)(sp_va + 0x18u);
            c->x[1] = (uint64_t)x22;
            c->x[2] = (uint64_t)(sp_va + 8u);
            c->x[3] = 0ull;
            t46_call(c, 0x0103fb30ull, 0x0161a1c0ull);

            uint32_t obj = m_ldp32(m, sp_va + 0x18u);
            if (obj != 0u) {
                t46_init_rtti_guard(c, g_e08, g_e10, vt_0fa8, 0x0161a17cull, 0x0161a194ull);
                c->x[0] = (uint64_t)obj;
                c->x[1] = (uint64_t)g_e10;
                t46_call(c, m_ld64(m, m_ldp32(m, obj) + 0x20u), 0x0161a1e0ull);
                if ((c->x[0] & 1ull) == 0ull) m_st8(m, sp_va + 0x21u, 0u);
            }

            if (m_ld8(m, sp_va + 0x21u) != 0u) {
                uint32_t obj2 = m_ldp32(m, sp_va + 0x18u);
                if (obj2 != 0u) {
                    // Inlined 0x015fde40 + 0x0152b280 + 0x01a0ead0 + 0x0152c770!
                    uint32_t pos_va = m_ldp32(m, obj2 + 0x68u) + 0x278u;
                    int32_t  gx     = t46_f_to_grid5(m_ldf32(m, pos_va + 0u));
                    int32_t  gz     = t46_f_to_grid5(m_ldf32(m, pos_va + 8u));
                    if (!t46_inline_01a0ead0(m, box_va, gx, gz) &&
                        !t46_inline_0152c770(m, rect_va, gx, gz) &&
                        m_ld32(m, obj2 + 0x2d4u) == 0u &&
                        (int32_t)m_ld32(m, x19 + 0x298u) < (int32_t)m_ld32(m, x19 + 0x2b0u)) {
                        uint32_t free_n = m_ldp32(m, x19 + 0x2a0u);
                        if (free_n != 0u) {
                            m_st64(m, x19 + 0x2a0u, m_ld64(m, free_n));
                        }
                        m_st64(m, free_n + 0x10u, 0ull);
                        m_st32(m, free_n + 0x00u, m_ld32(m, x22));
                        m_st64(m, free_n + 0x08u, 0ull);
                        c->x[0] = (uint64_t)list288;
                        c->x[1] = (uint64_t)(free_n + 8u);
                        t46_call_ext(c, hle_game_02967c40, 0x02967c40ull, 0x0161a270ull);
                        m_st32(m, x19 + 0x298u, m_ld32(m, x19 + 0x298u) + 1u);
                    }
                }
            }

            x22 = (uint32_t)((int64_t)x26 - off34c);
            x26 = m_ldp32(m, x26 + 8u);
        } while (x22 != end_node);
    }

    uint32_t x23_nd = m_ldp32(m, x19 + 0x290u);
    if (x23_nd != list288) {
        uint32_t g_e08    = m_ldp32(m, 0x042d6e08u);
        uint32_t g_e10    = m_ldp32(m, 0x042d6e10u);
        uint64_t vt_0fa8  = m_ld64(m, 0x042d1dd0u) + 0x10ull;
        uint32_t end_slot = list288 - 8u;
        uint32_t cur_slot = x23_nd - 8u;
        do {
            x23_nd = m_ldp32(m, x23_nd + 8u);
            m_st32(m, sp_va + 8u, m_ld32(m, owner_mgr + 0x230u));

            c->x[0] = (uint64_t)(sp_va + 0x18u);
            c->x[1] = (uint64_t)cur_slot;
            c->x[2] = (uint64_t)(sp_va + 8u);
            c->x[3] = 0ull;
            t46_call(c, 0x0103fb30ull, 0x0161a328ull);

            uint32_t obj = m_ldp32(m, sp_va + 0x18u);
            if (obj != 0u) {
                t46_init_rtti_guard(c, g_e08, g_e10, vt_0fa8, 0x0161a2ecull, 0x0161a2fcull);
                c->x[0] = (uint64_t)obj;
                c->x[1] = (uint64_t)g_e10;
                t46_call(c, m_ld64(m, m_ldp32(m, obj) + 0x20u), 0x0161a34cull);
                if ((c->x[0] & 1ull) == 0ull) m_st8(m, sp_va + 0x21u, 0u);
            }

            if (m_ld8(m, sp_va + 0x21u) != 0u) {
                uint32_t obj2 = m_ldp32(m, sp_va + 0x18u);
                if (obj2 != 0u) {
                    c->x[0] = (uint64_t)obj2;
                    t46_call(c, 0x01602a80ull, 0x0161a368ull);
                }
            }

            cur_slot = x23_nd - 8u;
        } while (cur_slot != end_slot);
    }
#else
    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x01614570ull, 0x0161a108ull);
    uint32_t mgr1 = (uint32_t)c->x[0];
    uint32_t link = m_ldp32(m, mgr1 + 0x340u);
    int64_t  off34c = (int64_t)(int32_t)m_ld32(m, mgr1 + 0x34cu);
    uint32_t x26 = m_ldp32(m, link + 8u);
    uint32_t x22 = (uint32_t)((int64_t)link - off34c);

    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x01614570ull, 0x0161a120ull);
    uint32_t mgr2 = (uint32_t)c->x[0];
    uint32_t end_node = (uint32_t)((int64_t)(mgr2 + 0x338u) - (int64_t)(int32_t)m_ld32(m, mgr2 + 0x34cu));

    if (x22 != end_node) {
        uint32_t box_va = x19 + 0x16d98u;
        uint32_t rect_va = x19 + 0x16e30u;
        uint32_t g_e08 = m_ldp32(m, 0x042d6e08u);
        uint32_t g_e10 = m_ldp32(m, 0x042d6e10u);
        uint64_t vt_0fa8 = m_ld64(m, 0x042d1dd0u) + 0x10ull;

        do {
            c->x[0] = (uint64_t)x19;
            t46_call(c, 0x01614570ull, 0x0161a1a4ull);
            m_st32(m, sp_va + 8u, m_ld32(m, (uint32_t)c->x[0] + 0x230u));

            c->x[0] = (uint64_t)(sp_va + 0x18u);
            c->x[1] = (uint64_t)x22;
            c->x[2] = (uint64_t)(sp_va + 8u);
            c->x[3] = 0ull;
            t46_call(c, 0x0103fb30ull, 0x0161a1c0ull);

            uint32_t obj = m_ldp32(m, sp_va + 0x18u);
            if (obj != 0u) {
                t46_init_rtti_guard(c, g_e08, g_e10, vt_0fa8, 0x0161a17cull, 0x0161a194ull);
                c->x[0] = (uint64_t)obj;
                c->x[1] = (uint64_t)g_e10;
                t46_call(c, m_ld64(m, m_ldp32(m, obj) + 0x20u), 0x0161a1e0ull);
                if ((c->x[0] & 1ull) == 0ull) m_st8(m, sp_va + 0x21u, 0u);
            }

            if (m_ld8(m, sp_va + 0x21u) != 0u) {
                uint32_t obj2 = m_ldp32(m, sp_va + 0x18u);
                if (obj2 != 0u) {
                    c->x[0] = (uint64_t)obj2;
                    t46_call(c, 0x015fde40ull, 0x0161a1fcull);
                    c->x[1] = c->x[0];
                    c->x[0] = (uint64_t)(sp_va + 8u);
                    t46_call_ext(c, hle_game_0152b280, 0x0152b280ull, 0x0161a208ull);

                    c->x[0] = (uint64_t)box_va;
                    c->x[1] = (uint64_t)(sp_va + 8u);
                    c->x[2] = 0ull;
                    t46_call(c, 0x01a0ead0ull, 0x0161a218ull);
                    if ((c->x[0] & 1ull) == 0ull) {
                        c->x[0] = (uint64_t)rect_va;
                        c->x[1] = (uint64_t)(sp_va + 8u);
                        t46_call(c, 0x0152c770ull, 0x0161a228ull);
                        if ((c->x[0] & 1ull) == 0ull &&
                            m_ld32(m, m_ldp32(m, sp_va + 0x18u) + 0x2d4u) == 0u &&
                            (int32_t)m_ld32(m, x19 + 0x298u) < (int32_t)m_ld32(m, x19 + 0x2b0u)) {
                            uint32_t free_n = m_ldp32(m, x19 + 0x2a0u);
                            if (free_n != 0u) {
                                m_st64(m, x19 + 0x2a0u, m_ld64(m, free_n));
                            }
                            m_st64(m, free_n + 0x10u, 0ull);
                            m_st32(m, free_n + 0x00u, m_ld32(m, x22));
                            m_st64(m, free_n + 0x08u, 0ull);
                            c->x[0] = (uint64_t)list288;
                            c->x[1] = (uint64_t)(free_n + 8u);
                            t46_call_ext(c, hle_game_02967c40, 0x02967c40ull, 0x0161a270ull);
                            m_st32(m, x19 + 0x298u, m_ld32(m, x19 + 0x298u) + 1u);
                        }
                    }
                    c->x[0] = (uint64_t)(sp_va + 8u);
                    t46_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x0161a284ull);
                }
            }

            c->x[0] = (uint64_t)(sp_va + 0x18u);
            t46_call_ext(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x0161a28cull);

            x22 = (uint32_t)((int64_t)x26 - off34c);
            x26 = m_ldp32(m, x26 + 8u);

            c->x[0] = (uint64_t)x19;
            t46_call(c, 0x01614570ull, 0x0161a29cull);
            uint32_t mgr3 = (uint32_t)c->x[0];
            end_node = (uint32_t)((int64_t)(mgr3 + 0x338u) - (int64_t)(int32_t)m_ld32(m, mgr3 + 0x34cu));
        } while (x22 != end_node);
    }

    uint32_t x23_nd = m_ldp32(m, x19 + 0x290u);
    if (x23_nd != list288) {
        uint32_t g_e08 = m_ldp32(m, 0x042d6e08u);
        uint32_t g_e10 = m_ldp32(m, 0x042d6e10u);
        uint64_t vt_0fa8 = m_ld64(m, 0x042d1dd0u) + 0x10ull;
        uint32_t end_slot = list288 - 8u;
        uint32_t cur_slot = x23_nd - 8u;
        do {
            x23_nd = m_ldp32(m, x23_nd + 8u);
            c->x[0] = (uint64_t)x19;
            t46_call(c, 0x01614570ull, 0x0161a30cull);
            m_st32(m, sp_va + 8u, m_ld32(m, (uint32_t)c->x[0] + 0x230u));

            c->x[0] = (uint64_t)(sp_va + 0x18u);
            c->x[1] = (uint64_t)cur_slot;
            c->x[2] = (uint64_t)(sp_va + 8u);
            c->x[3] = 0ull;
            t46_call(c, 0x0103fb30ull, 0x0161a328ull);

            uint32_t obj = m_ldp32(m, sp_va + 0x18u);
            if (obj != 0u) {
                t46_init_rtti_guard(c, g_e08, g_e10, vt_0fa8, 0x0161a2ecull, 0x0161a2fcull);
                c->x[0] = (uint64_t)obj;
                c->x[1] = (uint64_t)g_e10;
                t46_call(c, m_ld64(m, m_ldp32(m, obj) + 0x20u), 0x0161a34cull);
                if ((c->x[0] & 1ull) == 0ull) m_st8(m, sp_va + 0x21u, 0u);
            }

            if (m_ld8(m, sp_va + 0x21u) != 0u) {
                uint32_t obj2 = m_ldp32(m, sp_va + 0x18u);
                if (obj2 != 0u) {
                    c->x[0] = (uint64_t)obj2;
                    t46_call(c, 0x01602a80ull, 0x0161a368ull);
                }
            }
            c->x[0] = (uint64_t)(sp_va + 0x18u);
            t46_call_ext(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x0161a370ull);

            cur_slot = x23_nd - 8u;
        } while (cur_slot != end_slot);
    }
#endif

    c->x[0] = (uint64_t)(sp_va + 0x28u);
    t46_call_ext(c, hle_game_01a13820, 0x01a13820ull, 0x0161a384ull);
    c->sp = saved_sp;
}

// G3B.3: 0x0161a3b0 (259i): FieldGridCull::cleanupUnmarkedPutItems
ACNH_HOT void hle_game_0161a3b0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x150ull);
    c->sp = (uint64_t)sp_va;

    uint32_t query_va = sp_va + 0xd0u; // x29 - 0x70
    c->x[0] = (uint64_t)query_va;
    t46_call_ext(c, hle_game_01a13760, 0x01a13760ull, 0x0161a3dcull);
    m_st64(m, sp_va + 8u, (uint64_t)x19);
    m_st64(m, query_va, m_ld64(m, 0x042d6df8u) + 0x10ull);

    uint32_t list_head = x19 + 0x1578u;
    uint32_t end_node  = x19 + 0x14d8u;
    uint32_t unit_va   = sp_va + 0x38u;
    uint32_t ring_base = sp_va + 0x50u;
    uint32_t ring_buf  = sp_va + 0x64u;
    uint32_t tail_buf  = sp_va + 0xc8u;

    for (int pass = 0; pass < 2; ++pass) {
        uint32_t x24 = m_ldp32(m, x19 + 0x1580u);
        uint32_t x26 = x24 - 0xa0u;
        if (pass == 0 ? (x24 == list_head) : (x26 == end_node)) continue;

        uint64_t vt_4be8 = m_ld64(m, 0x042e67f0u) + 0x10ull;
        uint64_t vt_0fa8 = m_ld64(m, 0x042d1dd0u) + 0x10ull;
        m_st64(m, sp_va, vt_0fa8);

        do {
            x24 = m_ldp32(m, x24 + 8u);
            m_st64(m, sp_va + 0x30u, vt_4be8);
            c->x[0] = (uint64_t)unit_va;
            c->x[1] = (uint64_t)(x26 + 8u);
            t46_call_ext(c, hle_game_0152b3a0, 0x0152b3a0ull, pass == 0 ? 0x0161a4a0ull : 0x0161a66cull);

            m_st32(m, sp_va + 0x48u, m_ld32(m, x26 + 0x18u));
            m_st64(m, sp_va + 0x50u, (uint64_t)ring_buf);
            m_st64(m, sp_va + 0x58u, 4ull);
            m_st32(m, sp_va + 0x60u, 0u);
            c->x[0] = (uint64_t)ring_base;
            c->x[1] = (uint64_t)(x26 + 0x20u);
            t46_call(c, 0x0161ac10ull, pass == 0 ? 0x0161a4c0ull : 0x0161a68cull);

            m_st32(m, tail_buf + 3u, m_ld32(m, x26 + 0x9bu));
            m_st32(m, tail_buf + 0u, m_ld32(m, x26 + 0x98u));

            int do_despawn = 0;
            if (pass == 0) {
                if (m_ld8(m, sp_va + 0xccu) == 0u) {
                    c->x[0] = (uint64_t)query_va;
                    c->x[1] = 0ull;
                    c->x[2] = (uint64_t)unit_va;
                    t46_call(c, 0x0163cc00ull, 0x0161a4e8ull);
                    uint32_t id = m_ld32(m, (uint32_t)c->x[0]);
                    m_st32(m, sp_va + 0x28u, id);
                    if (id != 0u) do_despawn = 1;
                }
            } else {
                c->x[0] = (uint64_t)query_va;
                c->x[1] = 0ull;
                c->x[2] = (uint64_t)unit_va;
                t46_call(c, 0x0163cc00ull, 0x0161a6acull);
                uint32_t id = m_ld32(m, (uint32_t)c->x[0]);
                m_st32(m, sp_va + 0x28u, id);
                if (id != 0u && m_ld8(m, sp_va + 0xcdu) == 0u) do_despawn = 1;
            }

            if (do_despawn) {
                c->x[0] = (uint64_t)x19;
                t46_call(c, 0x01614570ull, pass == 0 ? 0x0161a4fcull : 0x0161a6c8ull);
                m_st32(m, sp_va + 0x10u, m_ld32(m, (uint32_t)c->x[0] + 0x230u));

                c->x[0] = (uint64_t)(sp_va + 0x18u);
                c->x[1] = (uint64_t)(sp_va + 0x28u);
                c->x[2] = (uint64_t)(sp_va + 0x10u);
                c->x[3] = 0ull;
                t46_call(c, 0x0103fb30ull, pass == 0 ? 0x0161a518ull : 0x0161a6e4ull);

                uint32_t obj = m_ldp32(m, sp_va + 0x18u);
                if (obj != 0u) {
                    t46_init_rtti_guard(c, m_ldp32(m, 0x042d6e08u), m_ldp32(m, 0x042d6e10u), vt_0fa8,
                                        pass == 0 ? 0x0161a45cull : 0x0161a628ull,
                                        pass == 0 ? 0x0161a484ull : 0x0161a650ull);
                    c->x[0] = (uint64_t)obj;
                    c->x[1] = m_ld64(m, 0x042d6e10u);
                    t46_call(c, m_ld64(m, m_ldp32(m, obj) + 0x20u), pass == 0 ? 0x0161a544ull : 0x0161a710ull);
                    if ((c->x[0] & 1ull) == 0ull) m_st8(m, sp_va + 0x21u, 0u);
                }

                if (m_ld8(m, sp_va + 0x21u) != 0u) {
                    uint32_t obj2 = m_ldp32(m, sp_va + 0x18u);
                    if (obj2 != 0u) {
                        c->x[0] = (uint64_t)obj2;
                        t46_call(c, 0x01602a80ull, pass == 0 ? 0x0161a560ull : 0x0161a72cull);
                    }
                }
                c->x[0] = (uint64_t)(sp_va + 0x18u);
                t46_call_ext(c, hle_game_0103fcc0, 0x0103fcc0ull, pass == 0 ? 0x0161a568ull : 0x0161a734ull);
            }

            m_st64(m, sp_va + 0x30u, vt_4be8);
            t46_fgc_destroy_ring(c, ring_base, unit_va,
                                 pass == 0 ? 0x0161a5a4ull : 0x0161a770ull,
                                 pass == 0 ? 0x0161a5bcull : 0x0161a788ull);
            x26 = x24 - 0xa0u;
        } while (x26 != end_node);
    }

    c->x[0] = (uint64_t)query_va;
    t46_call_ext(c, hle_game_01a13820, 0x01a13820ull, 0x0161a79cull);
    c->sp = saved_sp;
}


// ============================================================================
// Group 3C — Insect (0x01899e70) 12 Callees (12 PCs)
//   0x0189a7c0, 0x0189aa50, 0x0189ac50, 0x018857a0, 0x01886ec0, 0x01886ee0,
//   0x01197f00, 0x01197f10, 0x01197f20, 0x018d8c70, 0x0101caa0, 0x01954e20
// ============================================================================

// Shared helper for 0x0189a7c0 random [0, 1) float from xorshift32 (bfxil #0x3f800000, r, 9, 23) - 1.0f
static inline float t46_insect_rand01(Cpu *c, uint32_t rng_slot, uint64_t lr_e5c0, uint64_t lr_a0e0) {
    const uint8_t *m = c->mem;
    c->x[0] = (uint64_t)m_ld32(m, rng_slot);
    t46_call_ext(c, hle_game_0320e5c0, 0x0320e5c0ull, lr_e5c0);
    t46_call_ext(c, hle_game_029aa0e0, 0x029aa0e0ull, lr_a0e0);
    uint32_t bits = 0x3f800000u | (((uint32_t)c->x[0] >> 9) & 0x007fffffu);
    return u32_to_f32(bits) + (-1.0f);
}

// G3C.1: 0x0189a7c0 (162i): InsectMoveHop::setupHopParams
ACNH_HOT void hle_game_0189a7c0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x50ull;

    uint32_t p4d8 = m_ldp32(m, x19 + 0x4d8u);
    c->x[0] = (uint64_t)(p4d8 + 0x158u);
    t46_call(c, m_ld64(m, m_ldp32(m, p4d8 + 0x158u) + 0xf0u), 0x0189a7f0ull);
    float s8 = m_ldf32(m, (uint32_t)c->x[0]);

    p4d8 = m_ldp32(m, x19 + 0x4d8u);
    c->x[0] = (uint64_t)(p4d8 + 0xc8u);
    t46_call(c, m_ld64(m, m_ldp32(m, p4d8 + 0xc8u) + 0xf0u), 0x0189a804ull);
    float s9 = m_ldf32(m, (uint32_t)c->x[0]);

    p4d8 = m_ldp32(m, x19 + 0x4d8u);
    c->x[0] = (uint64_t)(p4d8 + 0xc8u);
    t46_call(c, m_ld64(m, m_ldp32(m, p4d8 + 0xc8u) + 0xf0u), 0x0189a818ull);
    float s10 = m_ldf32(m, (uint32_t)c->x[0]);

    c->x[0] = m_ld64(m, x19 + 0x3d0u);
    t46_call_ext(c, hle_game_01954e20, 0x01954e20ull, 0x0189a824ull);
    if ((c->x[0] & 1ull) != 0ull) {
        float dx = m_ldf32(m, x19 + 0x334u) - m_ldf32(m, x19 + 0x328u);
        float dz = m_ldf32(m, x19 + 0x33cu) - m_ldf32(m, x19 + 0x330u);
        if (dx * dx + dz * dz > s9 * s10) {
            p4d8 = m_ldp32(m, x19 + 0x4d8u);
            c->x[0] = (uint64_t)(p4d8 + 0xc8u);
            t46_call(c, m_ld64(m, m_ldp32(m, p4d8 + 0xc8u) + 0xf0u), 0x0189a868ull);
            float lim = m_ldf32(m, (uint32_t)c->x[0]);
            uint32_t p300 = m_ldp32(m, x19 + 0x300u);
            float px = m_ldf32(m, p300 + 0x278u) - m_ldf32(m, x19 + 0x328u);
            float pz = m_ldf32(m, p300 + 0x280u) - m_ldf32(m, x19 + 0x330u);
            float s3 = s8 * m_ldf32(m, 0x039d5dbcu);
            if (px * px + pz * pz > lim * lim) {
                s8 = s3;
            }
        }
    }

    float v0 = m_ldf32(m, x19 + 0x4a8u) / s8;
    v0 = v0 + v0;
    m_stf32(m, x19 + 0x308u, v0);
    m_stf32(m, x19 + 0x318u, arm_fneg_f32(v0 / s8));

    uint32_t p4d0 = m_ldp32(m, x19 + 0x4d0u);
    c->x[0] = (uint64_t)(p4d0 + 0x30u);
    t46_call(c, m_ld64(m, m_ldp32(m, p4d0 + 0x30u) + 0xf0u), 0x0189a8d8ull);
    s9 = m_ldf32(m, (uint32_t)c->x[0]);

    p4d0 = m_ldp32(m, x19 + 0x4d0u);
    c->x[0] = (uint64_t)(p4d0 + 0x60u);
    t46_call(c, m_ld64(m, m_ldp32(m, p4d0 + 0x60u) + 0xf0u), 0x0189a8ecull);
    s10 = m_ldf32(m, (uint32_t)c->x[0]);

    uint32_t rng_slot = m_ldp32(m, 0x042d2b68u);
    float r1 = t46_insect_rand01(c, rng_slot, 0x0189a900ull, 0x0189a904ull);
    s9 = s9 - s10 * r1;

    p4d0 = m_ldp32(m, x19 + 0x4d0u);
    c->x[0] = (uint64_t)(p4d0 + 0x90u);
    t46_call(c, m_ld64(m, m_ldp32(m, p4d0 + 0x90u) + 0xf0u), 0x0189a934ull);
    s10 = m_ldf32(m, (uint32_t)c->x[0]);

    p4d0 = m_ldp32(m, x19 + 0x4d0u);
    c->x[0] = (uint64_t)(p4d0 + 0x90u);
    t46_call(c, m_ld64(m, m_ldp32(m, p4d0 + 0x90u) + 0xf0u), 0x0189a948ull);
    float s11 = s10 * m_ldf32(m, (uint32_t)c->x[0]);

    p4d0 = m_ldp32(m, x19 + 0x4d0u);
    c->x[0] = (uint64_t)(p4d0 + 0xf0u);
    t46_call(c, m_ld64(m, m_ldp32(m, p4d0 + 0xf0u) + 0xf0u), 0x0189a960ull);
    float g1 = m_ldf32(m, (uint32_t)c->x[0]);
    m_stf32(m, x19 + 0x554u, s9 + s11 / (g1 + g1));

    p4d0 = m_ldp32(m, x19 + 0x4d0u);
    c->x[0] = (uint64_t)(p4d0 + 0x30u);
    t46_call(c, m_ld64(m, m_ldp32(m, p4d0 + 0x30u) + 0xf0u), 0x0189a984ull);
    s9 = m_ldf32(m, (uint32_t)c->x[0]);

    p4d0 = m_ldp32(m, x19 + 0x4d0u);
    c->x[0] = (uint64_t)(p4d0 + 0x60u);
    t46_call(c, m_ld64(m, m_ldp32(m, p4d0 + 0x60u) + 0xf0u), 0x0189a998ull);
    s10 = m_ldf32(m, (uint32_t)c->x[0]);

    float r2 = t46_insect_rand01(c, rng_slot, 0x0189a9a4ull, 0x0189a9a8ull);
    s8 = s9 + s10 * r2;

    p4d0 = m_ldp32(m, x19 + 0x4d0u);
    c->x[0] = (uint64_t)(p4d0 + 0xc0u);
    t46_call(c, m_ld64(m, m_ldp32(m, p4d0 + 0xc0u) + 0xf0u), 0x0189a9ccull);
    s9 = m_ldf32(m, (uint32_t)c->x[0]);

    p4d0 = m_ldp32(m, x19 + 0x4d0u);
    c->x[0] = (uint64_t)(p4d0 + 0xc0u);
    t46_call(c, m_ld64(m, m_ldp32(m, p4d0 + 0xc0u) + 0xf0u), 0x0189a9e0ull);
    s9 = s9 * m_ldf32(m, (uint32_t)c->x[0]);

    p4d0 = m_ldp32(m, x19 + 0x4d0u);
    c->x[0] = (uint64_t)(p4d0 + 0xf0u);
    t46_call(c, m_ld64(m, m_ldp32(m, p4d0 + 0xf0u) + 0xf0u), 0x0189a9f8ull);
    float g2 = m_ldf32(m, (uint32_t)c->x[0]);
    m_stf32(m, x19 + 0x558u, s8 - s9 / (g2 + g2));

    p4d0 = m_ldp32(m, x19 + 0x4d0u);
    c->x[0] = (uint64_t)(p4d0 + 0x90u);
    t46_call(c, m_ld64(m, m_ldp32(m, p4d0 + 0x90u) + 0xf0u), 0x0189aa1cull);
    m_st32(m, x19 + 0x40cu, m_ld32(m, (uint32_t)c->x[0]));

    m_st32(m, x19 + 0x4f0u, m_ld32(m, x19 + 0x4f4u));
    m_st8(m, x19 + 0x4b0u, 0u);

    c->sp = saved_sp;
}

// Shared helper for 0x0189aa50 & 0x018857a0 insect net-sync bit-pack (bytes 0..3)
static inline void t46_insect_pack_pos(uint8_t *m, uint32_t dst_va, uint32_t state_id, float px, float pz) {
    uint8_t b0 = m_ld8(m, dst_va);
    b0 = (uint8_t)((b0 & 0x7fu) | ((state_id & 1u) << 7));
    m_st8(m, dst_va, b0);

    int32_t ix = arm_fcvtzs_i32(px) >> 2;
    uint32_t uix = (uint32_t)ix;
    uint8_t b1 = (uint8_t)(((uix << 3) & 0xf8u) | ((state_id >> 1) & 0x7u));
    m_st8(m, dst_va + 1u, b1);

    int32_t iz = arm_fcvtzs_i32(pz) >> 2;
    uint32_t uiz = (uint32_t)iz;
    uint8_t b2 = (uint8_t)(((uiz << 5) & 0xe0u) | ((uix >> 5) & 0x1fu));
    m_st8(m, dst_va + 2u, b2);

    uint8_t b3 = m_ld8(m, dst_va + 3u);
    b3 = (uint8_t)((b3 & 0x80u) | ((uiz >> 3) & 0x7fu));
    m_st8(m, dst_va + 3u, b3);
}

// G3C.2: 0x0189aa50 (96i): InsectMoveHop::updateTargetAndSync
ACNH_HOT void hle_game_0189aa50(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x30ull);
    c->sp = (uint64_t)sp_va;

    uint32_t p4d8 = m_ldp32(m, x19 + 0x4d8u);
    c->x[0] = (uint64_t)(p4d8 + 0x98u);
    t46_call(c, m_ld64(m, m_ldp32(m, p4d8 + 0x98u) + 0xf0u), 0x0189aa78ull);
    float s8 = m_ldf32(m, (uint32_t)c->x[0]);

    p4d8 = m_ldp32(m, x19 + 0x4d8u);
    c->x[0] = (uint64_t)(p4d8 + 0xc8u);
    t46_call(c, m_ld64(m, m_ldp32(m, p4d8 + 0xc8u) + 0xf0u), 0x0189aa8cull);
    float s1 = m_ldf32(m, (uint32_t)c->x[0]);

    v_setf32_zero_hi(c, 0u, s8);
    v_setf32_zero_hi(c, 1u, s1);
    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)(x19 + 0x320u);
    c->x[2] = 0ull;
    t46_call(c, 0x018bed10ull, 0x0189aaa4ull);
    if ((c->x[0] & 1ull) != 0ull) {
        m_st32(m, sp_va + 0xcu, 1u);
        c->x[0] = (uint64_t)(x19 + 0x278u);
        c->x[1] = 1ull;
        c->sp = saved_sp;
        t46_tailcall_ext(c, hle_game_02f068d0, 0x02f068d0ull);
        return;
    }

    if (m_ld8(m, x19 + 0x4b0u) != 0u) {
        m_st32(m, x19 + 0x4acu, 0x2aab0000u);
        c->x[0] = m_ld64(m, x19 + 0x3d0u);
        t46_call(c, 0x01954e40ull, 0x0189aae0ull);
        uint32_t x20 = (uint32_t)c->x[0];
        if (x20 != 0u) {
            c->x[0] = (uint64_t)x19;
            t46_call_ext(c, hle_game_018d8c70, 0x018d8c70ull, 0x0189aaf0ull);
            t46_insect_pack_pos(m, x20, (uint32_t)c->x[0],
                                m_ldf32(m, x19 + 0x328u), m_ldf32(m, x19 + 0x330u));
            c->x[0] = m_ld64(m, x19 + 0x3d0u);
            t46_call(c, 0x01954e80ull, 0x0189ab58ull);
        }

        if (m_ld8(m, x19 + 0x564u) == 0u) {
            uint32_t p300 = m_ldp32(m, x19 + 0x300u);
            c->x[0] = (uint64_t)(p300 + 0x278u);
            c->x[1] = (uint64_t)(x19 + 0x328u);
            c->x[8] = (uint64_t)(sp_va + 8u);
            t46_call_ext(c, hle_game_0101c780, 0x0101c780ull, 0x0189ab74ull);
            m_st32(m, x19 + 0x4a0u, m_ld32(m, sp_va + 8u));

            p300 = m_ldp32(m, x19 + 0x300u);
            float dx = m_ldf32(m, p300 + 0x278u) - m_ldf32(m, x19 + 0x328u);
            float dz = m_ldf32(m, p300 + 0x280u) - m_ldf32(m, x19 + 0x330u);
            float dist = t46_fsqrt_checked(c, dx * dx + dz * dz, 0x0189abb8ull);
            m_stf32(m, x19 + 0x4a8u, dist);
        }
        m_st8(m, x19 + 0x564u, 0u);
    }

    c->sp = saved_sp;
}

// G3C.3: 0x0189ac50 (80i): InsectMoveHop::updateRunAwayOrNextTarget
ACNH_HOT void hle_game_0189ac50(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x30ull);
    c->sp = (uint64_t)sp_va;

    t46_call_ext(c, hle_game_01885de0, 0x01885de0ull, 0x0189ac68ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->sp = saved_sp;
        return;
    }

    uint32_t p4d8 = m_ldp32(m, x19 + 0x4d8u);
    c->x[0] = (uint64_t)(p4d8 + 0x98u);
    t46_call(c, m_ld64(m, m_ldp32(m, p4d8 + 0x98u) + 0xf0u), 0x0189ac7cull);
    float s8 = m_ldf32(m, (uint32_t)c->x[0]);

    uint32_t p4d0 = m_ldp32(m, x19 + 0x4d0u);
    c->x[0] = (uint64_t)(p4d0 + 0x1e0u);
    t46_call(c, m_ld64(m, m_ldp32(m, p4d0 + 0x1e0u) + 0xf0u), 0x0189ac94ull);
    s8 = s8 * m_ldf32(m, (uint32_t)c->x[0]);

    p4d8 = m_ldp32(m, x19 + 0x4d8u);
    c->x[0] = (uint64_t)(p4d8 + 0xc8u);
    t46_call(c, m_ld64(m, m_ldp32(m, p4d8 + 0xc8u) + 0xf0u), 0x0189acacull);
    float s9 = m_ldf32(m, (uint32_t)c->x[0]);

    p4d0 = m_ldp32(m, x19 + 0x4d0u);
    c->x[0] = (uint64_t)(p4d0 + 0x1e0u);
    t46_call(c, m_ld64(m, m_ldp32(m, p4d0 + 0x1e0u) + 0xf0u), 0x0189acc4ull);
    float s1 = s9 * m_ldf32(m, (uint32_t)c->x[0]);

    v_setf32_zero_hi(c, 0u, s8);
    v_setf32_zero_hi(c, 1u, s1);
    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x018bf640ull, 0x0189acd8ull);
    if ((c->x[0] & 1ull) != 0ull) {
        m_st32(m, sp_va + 0x1cu, 1u);
        c->x[0] = (uint64_t)(x19 + 0x278u);
        c->x[1] = 1ull;
        c->sp = saved_sp;
        t46_tailcall_ext(c, hle_game_02f068d0, 0x02f068d0ull);
        return;
    }

    if (m_ld8(m, x19 + 0x4b0u) != 0u) {
        m_st32(m, x19 + 0x4acu, 0x2aab0000u);
        c->x[0] = (uint64_t)x19;
        t46_call(c, 0x01885a30ull, 0x0189ad14ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)x19;
            t46_call_ext(c, hle_game_018d8c70, 0x018d8c70ull, 0x0189ad20ull);
            uint32_t sid = (uint32_t)c->x[0];
            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)sid;
            t46_call_ext(c, hle_game_018857a0, 0x018857a0ull, 0x0189ad2cull);

            c->x[0] = (uint64_t)x19;
            c->x[8] = (uint64_t)(sp_va + 0x18u);
            t46_call(c, 0x01197f70ull, 0x0189ad38ull);
            m_st32(m, x19 + 0x4a0u, m_ld32(m, sp_va + 0x18u));

            uint32_t p300 = m_ldp32(m, x19 + 0x300u);
            float dx = m_ldf32(m, p300 + 0x278u) - m_ldf32(m, x19 + 0x328u);
            float dz = m_ldf32(m, p300 + 0x280u) - m_ldf32(m, x19 + 0x330u);
            float dist = t46_fsqrt_checked(c, dx * dx + dz * dz, 0x0189ad7cull);
            m_stf32(m, x19 + 0x4a8u, dist);
        }
    }

    c->sp = saved_sp;
}

// G3C.4: 0x018857a0 (64i): InsectMoveBase::syncNetMovePacket
ACNH_HOT void hle_game_018857a0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w20 = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    uint64_t p3d0 = m_ld64(m, x19 + 0x3d0u);
    if (p3d0 == 0ull) { c->sp = saved_sp; return; }

    c->x[0] = p3d0;
    t46_call(c, 0x01954e00ull, 0x018857c0ull);
    if ((c->x[0] & 1ull) == 0ull) { c->sp = saved_sp; return; }

    c->x[0] = m_ld64(m, x19 + 0x3d0u);
    t46_call(c, 0x01954e10ull, 0x018857ccull);
    if ((c->x[0] & 1ull) == 0ull) { c->sp = saved_sp; return; }

    uint32_t obj3d0 = m_ldp32(m, x19 + 0x3d0u);
    if (m_ld32(m, obj3d0 + 0x17cu) == 1u) { c->sp = saved_sp; return; }

    c->x[0] = (uint64_t)obj3d0;
    t46_call(c, 0x01954e90ull, 0x018857e4ull);
    uint64_t ret_e90 = c->x[0];

    uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d3e70u));
    uint32_t arr = m_ldp32(m, mgr + 0x10u);
    if (arr == 0u) { c->sp = saved_sp; return; }

    int32_t idx = (int32_t)m_ld32(m, (uint32_t)ret_e90 + 8u);
    uint32_t cap = m_ld32(m, mgr + 8u);
    uint32_t dst = (cap > (uint32_t)idx)
                       ? (uint32_t)((int64_t)arr + (int64_t)idx * 0xall)
                       : arr;

    t46_insect_pack_pos(m, dst, w20, m_ldf32(m, x19 + 0x328u), m_ldf32(m, x19 + 0x330u));
    uint8_t b6 = m_ld8(m, dst + 6u);
    uint8_t f3fa = m_ld8(m, x19 + 0x3fau);
    m_st8(m, dst + 6u, (uint8_t)((b6 & 0xf3u) | ((f3fa & 3u) << 2)));

    c->x[0] = ret_e90;
    c->sp = saved_sp;
    t46_tailcall(c, 0x0119d820ull);
}

// G3C.5: 0x01886ec0 (3i): InsectMoveBase::setAnimStateA
ACNH_HOT void hle_game_01886ec0(Cpu *c) {
    c->x[2] = 0xau;
    c->x[3] = 0ull;
    t46_tailcall(c, 0x01198040ull);
}

// G3C.6: 0x01886ee0 (4i): InsectMoveBase::notifySub3d8
ACNH_HOT void hle_game_01886ee0(Cpu *c) {
    uint64_t p = m_ld64(c->mem, (uint32_t)c->x[0] + 0x3d8u);
    c->x[0] = p;
    if (p == 0ull) return;
    t46_tailcall(c, 0x01199480ull);
}

// G3C.7: 0x01197f00 (4i): InsectMoveBase::isSpeedNonPositive
ACNH_HOT void hle_game_01197f00(Cpu *c) {
    float s0 = m_ldf32(c->mem, (uint32_t)c->x[0] + 0x308u);
    // ARM64 fcmp s0, #0.0; cset w0, ls -> true if (s0 <= 0.0f) — false for NaN!
    c->x[0] = (s0 <= 0.0f) ? 1ull : 0ull;
}

// G3C.8: 0x01197f10 (2i): InsectMoveBase::clearSpeed308
ACNH_HOT void hle_game_01197f10(Cpu *c) {
    m_st32(c->mem, (uint32_t)c->x[0] + 0x308u, 0u);
}

// G3C.9: 0x01197f20 (2i): InsectMoveBase::clearAccel318
ACNH_HOT void hle_game_01197f20(Cpu *c) {
    m_st32(c->mem, (uint32_t)c->x[0] + 0x318u, 0u);
}

// G3C.10: 0x018d8c70 (2i): InsectMoveBase::getStateId280
ACNH_HOT void hle_game_018d8c70(Cpu *c) {
    c->x[0] = (uint64_t)m_ld32(c->mem, (uint32_t)c->x[0] + 0x280u);
}

// G3C.11: 0x0101caa0 (51i): Angle32::approachTarget
ACNH_HOT void hle_game_0101caa0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t ptr = (uint32_t)c->x[0];
    uint32_t cur = m_ld32(m, ptr);
    uint32_t tgt = (uint32_t)c->x[1];
    uint32_t spd = (uint32_t)c->x[2];

    int64_t dir;
    if (cur == tgt) {
        dir = 0ll;
    } else {
        uint32_t d_fwd = tgt - cur;
        uint32_t d_bwd = cur - tgt;
        // cmp cur, tgt (from subs w10, cur, tgt): hi => cur > tgt
        uint32_t dist = (cur > tgt) ? d_bwd : d_fwd;
        int64_t x11 = (cur <= tgt) ? 1ll : -1ll;
        int64_t x12 = (cur <= tgt) ? -1ll : 1ll;
        dir = (dist < 0x80000001u) ? x11 : x12;
    }

    int64_t delta = dir * (int64_t)(uint64_t)spd;
    uint32_t next = cur + (uint32_t)delta;

    if (delta >= 1ll) {
        int reached;
        if (next <= cur) {
            reached = (cur <= tgt) || (next >= tgt);
        } else {
            reached = (cur <= tgt) && (next >= tgt);
        }
        if (reached) {
            m_st32(m, ptr, tgt);
            c->x[0] = 1ull;
        } else {
            m_st32(m, ptr, next);
            c->x[0] = 0ull;
        }
        return;
    }

    if (delta < 0ll) {
        int reached;
        if (cur <= next) {
            reached = (cur >= tgt) || (next <= tgt);
        } else {
            reached = (cur >= tgt) && (next <= tgt);
        }
        if (reached) {
            m_st32(m, ptr, tgt);
            c->x[0] = 1ull;
        } else {
            m_st32(m, ptr, next);
            c->x[0] = 0ull;
        }
        return;
    }

    c->x[0] = ((uint32_t)delta == 0u) ? 1ull : 0ull;
}

// G3C.12: 0x01954e20 (8i): InsectNetSync::isNotActive
ACNH_HOT void hle_game_01954e20(Cpu *c) {
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x10ull;
    c->x[0] = (uint64_t)((uint32_t)c->x[0] + 0x2d8u);
    t46_call(c, 0x0119d800ull, 0x01954e30ull);
    c->x[0] = ((~c->x[0]) & 1ull);
    c->sp = saved_sp;
}

// ============================================================================
// Group 3D — PlayerSub (0x01dbb050) 7 Callees (7 PCs)
//   0x01dbd0f0, 0x01dbce10, 0x01dbab30, 0x01db89c0,
//   0x0113c440, 0x01064a20, 0x017f42f0
// ============================================================================

// Shared helper for 0x01dbd0f0 equipment-slot visibility bit test
static inline uint32_t t46_psub_vis_flag(const uint8_t *m, uint32_t x19, uint32_t w20, uint32_t bit_idx) {
    if (w20 == 0u || bit_idx > 0xau) return 0u;
    uint32_t word_off = ((bit_idx >> 3) & 0x1ffffffcu);
    uint32_t mask_word = m_ld32(m, x19 + word_off + 0xabe4u);
    return ((mask_word & (1u << (bit_idx & 31u))) != 0u) ? 1u : 0u;
}

// G3D.1: 0x01dbd0f0 (292i): PlayerParts::syncVisibility
ACNH_HOT void hle_game_01dbd0f0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x30ull);
    c->sp = (uint64_t)sp_va;

    uint32_t sys = m_ldp32(m, m_ldp32(m, 0x042d5028u));
    uint32_t b1834 = (m_ld8(m, sys + 0x1834u) == 0u) ? 1u : 0u;
    uint32_t b_abe4 = (m_ld32(m, x19 + 0xabe4u) >> 1) & 1u;
    uint32_t w20 = b1834 & b_abe4;

    uint32_t f8f8 = m_ld32(m, x19 + 0x8f8u);
    m_st32(m, x19 + 0x8f8u, (w20 != 0u) ? (f8f8 | 1u) : (f8f8 & ~1u));

    static const uint32_t k_ptr_offs[11] = {
        0xbb0u, 0xbb8u, 0xbc0u, 0xa800u,
        0xa7c0u, 0xa7c8u, 0xa7d0u, 0xa7d8u, 0xa7e0u, 0xa7e8u, 0xa7f0u
    };
    static const uint32_t k_bits[11] = {
        0xau, 0xau, 0xau, 0u,
        2u, 3u, 4u, 5u, 6u, 7u, 8u
    };
    static const uint64_t k_lrs[11] = {
        0x01dbd19cull, 0x01dbd1ecull, 0x01dbd23cull, 0x01dbd294ull,
        0x01dbd2ecull, 0x01dbd344ull, 0x01dbd39cull, 0x01dbd3f4ull,
        0x01dbd44cull, 0x01dbd4a4ull, 0x01dbd4fcull
    };
    for (uint32_t i = 0u; i < 11u; ++i) {
        m_st32(m, sp_va + 0xcu, k_bits[i]);
        c->x[0] = m_ld64(m, x19 + k_ptr_offs[i]);
        c->x[1] = (uint64_t)t46_psub_vis_flag(m, x19, w20, k_bits[i]);
        c->x[2] = (uint64_t)m_ld32(m, m_ldp32(m, x19 + 0x48u) + 0x230u);
        uint64_t target = (i == 3u) ? 0x01dc0b30ull : 0x01069d90ull;
        t46_call(c, target, k_lrs[i]);
    }

    m_st32(m, sp_va + 0xcu, 9u);
    c->x[0] = m_ld64(m, x19 + 0xa7f8u);
    c->x[1] = (uint64_t)t46_psub_vis_flag(m, x19, w20, 9u);
    c->x[2] = (uint64_t)m_ld32(m, m_ldp32(m, x19 + 0x48u) + 0x230u);
    c->sp = saved_sp;
    t46_tailcall(c, 0x01069d90ull);
}

// Shared helper for SafeString copy with double vt[0x18] check + memcpy (0x0320e430)
static inline void t46_copy_safestr_checked(Cpu *c, uint32_t dst_buf, uint32_t dst_cap_va,
                                            uint32_t src_ss_va, uint8_t nul,
                                            uint64_t lr_vt1, uint64_t lr_vt2, uint64_t lr_memcpy) {
    uint8_t *m = c->mem;
    c->x[0] = (uint64_t)src_ss_va;
    t46_call(c, m_ld64(m, m_ldp32(m, src_ss_va) + 0x18u), lr_vt1);
    uint32_t src_buf = m_ldp32(m, src_ss_va + 8u);
    if (dst_buf == src_buf) return;
    c->x[0] = (uint64_t)src_ss_va;
    t46_call(c, m_ld64(m, m_ldp32(m, src_ss_va) + 0x18u), lr_vt2);
    uint32_t src_buf2 = m_ldp32(m, src_ss_va + 8u);
    uint32_t slen = t46_safestr_len_3x(m, src_buf2, nul);
    int32_t cap = (int32_t)m_ld32(m, dst_cap_va);
    int32_t cpy = ((int32_t)slen < cap) ? (int32_t)slen : (cap - 1);
    int64_t n = (int64_t)cpy;
    c->x[0] = (uint64_t)dst_buf;
    c->x[1] = (uint64_t)src_buf;
    c->x[2] = (uint64_t)n;
    t46_call(c, 0x0320e430ull, lr_memcpy);
    m_st8(m, (uint32_t)((int64_t)dst_buf + n), nul);
}

// G3D.2: 0x01dbce10 (112i): PlayerBodyPart::applyParam
ACNH_HOT void hle_game_01dbce10(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x1  = (uint32_t)c->x[1];
    uint32_t x2  = (uint32_t)c->x[2];
    uint32_t x20 = (uint32_t)c->x[3];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x50ull;

    uint32_t cur_id = m_ld32(m, x19 + 0x9cu);
    uint32_t new_id = m_ld32(m, x1);
    if (cur_id != new_id || m_ld8(m, x19 + 0xa0u) != m_ld8(m, x1 + 4u)) {
        m_st16(m, x19 + 0x180u, 0u);
        cur_id = m_ld32(m, x1);
    }
    m_st32(m, x19 + 0x9cu, cur_id);
    m_st8(m,  x19 + 0xa0u, m_ld8(m, x1 + 4u));

    uint32_t w24 = m_ld32(m, x19 + 0xa4u);
    m_st32(m, x19 + 0xa4u, m_ld32(m, x2));

    for (uint32_t off = 0u; off <= 0x18u; off += 4u) {
        m_st32(m, x19 + 0xa8u + off, m_ld32(m, x20 + off));
    }
    uint64_t q1 = m_ld64(m, x20 + 0x1cu);
    uint64_t q2 = m_ld64(m, x20 + 0x24u);
    m_st64(m, x19 + 0xccu, q2);
    m_st64(m, x19 + 0xc4u, q1);

    uint32_t dst_buf = m_ldp32(m, x19 + 0xe0u);
    uint8_t nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
    t46_copy_safestr_checked(c, dst_buf, x19 + 0xe8u, x20 + 0x30u, nul,
                             0x01dbced0ull, 0x01dbceecull, 0x01dbcf70ull);

    m_st64(m, x19 + 0x170u, m_ld64(m, x20 + 0xc8u));
    m_st64(m, x19 + 0x178u, m_ld64(m, x20 + 0xd0u));

    if (w24 == 1u && m_ld32(m, x19 + 0xa4u) == 0u) {
        c->x[0] = (uint64_t)x19;
        c->x[1] = 1ull;
        c->x[2] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d1c88u));
        c->sp = saved_sp;
        t46_tailcall(c, 0x01dc0b30ull);
        return;
    }

    c->sp = saved_sp;
}

// Shared helper for 0x01dbab30: pick part+0xcc vs part+0xd4 and assign to mgr+dst_off
static inline void t46_psub_assign_slot(Cpu *c, uint32_t part_va, uint32_t mgr_slot,
                                        uint32_t dst_off, uint64_t lr_d00, uint64_t lr_9e0) {
    const uint8_t *m = c->mem;
    uint32_t mgr = m_ldp32(m, mgr_slot);
    c->x[0] = (uint64_t)(part_va + 0xccu);
    t46_call_ext(c, hle_game_01f58d00, 0x01f58d00ull, lr_d00);
    c->x[1] = ((c->x[0] & 1ull) != 0ull) ? (uint64_t)(part_va + 0xccu) : (uint64_t)(part_va + 0xd4u);
    c->x[0] = (uint64_t)(mgr + dst_off);
    t46_call_ext(c, hle_game_01f589e0, 0x01f589e0ull, lr_9e0);
}

// G3D.3: 0x01dbab30 (325i): PlayerParts::updateEquipModels
ACNH_HOT void hle_game_01dbab30(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0xb0ull);
    c->sp = (uint64_t)sp_va;

    uint32_t g_e00 = m_ldp32(m, 0x042d3e00u);
    uint32_t x24   = x20 + 0xa7e0u;
    uint32_t buf_d60 = m_ldp32(m, g_e00) + 0xd60u;

    c->x[0] = (uint64_t)buf_d60;
    c->x[1] = 0ull;
    c->x[2] = 0x1198ull;
    t46_call(c, 0x0320e440ull, 0x01dbab80ull);

    c->x[0] = (uint64_t)buf_d60;
    t46_call(c, 0x01fa2b90ull, 0x01dbab88ull);

    uint32_t x22 = x20 + 0xa7c0u;
    t46_psub_assign_slot(c, m_ldp32(m, x22), g_e00, 0xd60u, 0x01dbaba4ull, 0x01dbabb8ull);

    uint32_t x26 = x20 + 0xa7c8u;
    t46_psub_assign_slot(c, m_ldp32(m, x26), g_e00, 0x1610u, 0x01dbabd4ull, 0x01dbabecull);

    uint32_t x27 = x20 + 0xa7d0u;
    t46_psub_assign_slot(c, m_ldp32(m, x27), g_e00, 0x1618u, 0x01dbac08ull, 0x01dbac20ull);

    uint32_t slot_d8 = x20 + 0xa7d8u;
    m_st64(m, sp_va + 8u, (uint64_t)slot_d8);
    {
        uint32_t p_d8 = m_ldp32(m, slot_d8);
        c->x[0] = (uint64_t)(p_d8 + 0xccu);
        t46_call_ext(c, hle_game_01f58d00, 0x01f58d00ull, 0x01dbac3cull);
        c->x[0] = ((c->x[0] & 1ull) != 0ull) ? (uint64_t)(p_d8 + 0xccu) : (uint64_t)(p_d8 + 0xd4u);
        t46_call_ext(c, hle_game_01f58d00, 0x01f58d00ull, 0x01dbac4cull);
        if ((c->x[0] & 1ull) != 0ull) {
            t46_psub_assign_slot(c, m_ldp32(m, slot_d8), g_e00, 0x1620u, 0x01dbac68ull, 0x01dbac80ull);
        }
    }

    t46_psub_assign_slot(c, m_ldp32(m, x24 + 0x00u), g_e00, 0x1ed0u, 0x01dbac94ull, 0x01dbacacull);
    t46_psub_assign_slot(c, m_ldp32(m, x24 + 0x08u), g_e00, 0x1ed8u, 0x01dbacc0ull, 0x01dbacd8ull);
    t46_psub_assign_slot(c, m_ldp32(m, x24 + 0x10u), g_e00, 0x1ee0u, 0x01dbacecull, 0x01dbad04ull);
    t46_psub_assign_slot(c, m_ldp32(m, x24 + 0x18u), g_e00, 0x1ee8u, 0x01dbad18ull, 0x01dbad30ull);

    c->x[0] = (uint64_t)(m_ldp32(m, g_e00) + 0xd60u);
    t46_call(c, 0x01f27fe0ull, 0x01dbad3cull);
    c->x[1] = c->x[0];
    c->x[0] = (uint64_t)(sp_va + 0x28u);
    t46_call_ext(c, hle_game_01f589b0, 0x01f589b0ull, 0x01dbad48ull);

    if (m_ld8(m, x20 + 0xabf9u) != 0u) {
        c->x[0] = (uint64_t)(sp_va + 0x28u);
        c->x[1] = m_ld64(m, 0x042d25e0u);
        t46_call_ext(c, hle_game_01f589e0, 0x01f589e0ull, 0x01dbad64ull);
    }

    m_st32(m, sp_va + 0x38u, 0u);
    c->x[0] = m_ld64(m, x22);
    c->x[1] = (uint64_t)(sp_va + 0x28u);
    c->x[2] = (uint64_t)(sp_va + 0x38u);
    c->x[3] = (uint64_t)x19;
    c->x[4] = 0xffffffffull;
    t46_call_ext(c, hle_game_017f42f0, 0x017f42f0ull, 0x01dbad84ull);

    uint64_t p_x26 = m_ld64(m, x26);
    c->x[0] = (uint64_t)(m_ldp32(m, g_e00) + 0xd60u);
    t46_call(c, 0x01f28a90ull, 0x01dbad94ull);
    m_st32(m, sp_va + 0x38u, 0u);
    c->x[1] = c->x[0];
    c->x[0] = p_x26;
    c->x[2] = (uint64_t)(sp_va + 0x38u);
    c->x[3] = (uint64_t)x19;
    c->x[4] = 0xffffffffull;
    t46_call_ext(c, hle_game_017f42f0, 0x017f42f0ull, 0x01dbadb0ull);

    uint64_t p_x27 = m_ld64(m, x27);
    c->x[0] = (uint64_t)(m_ldp32(m, g_e00) + 0xd60u);
    t46_call(c, 0x01f28bc0ull, 0x01dbadc0ull);
    m_st32(m, sp_va + 0x38u, 0u);
    c->x[1] = c->x[0];
    c->x[0] = p_x27;
    c->x[2] = (uint64_t)(sp_va + 0x38u);
    c->x[3] = (uint64_t)x19;
    c->x[4] = 0xffffffffull;
    t46_call_ext(c, hle_game_017f42f0, 0x017f42f0ull, 0x01dbaddcull);

    c->x[0] = (uint64_t)(m_ldp32(m, g_e00) + 0xd60u);
    t46_call(c, 0x01fa2bd0ull, 0x01dbade8ull);
    c->x[1] = c->x[0];
    c->x[0] = (uint64_t)(sp_va + 0x20u);
    t46_call_ext(c, hle_game_01f589b0, 0x01f589b0ull, 0x01dbadf4ull);

    c->x[0] = (uint64_t)(m_ldp32(m, g_e00) + 0xd60u);
    t46_call(c, 0x01f28540ull, 0x01dbae00ull);
    uint64_t shoe_item = c->x[0];

    uint32_t p_bb0 = m_ldp32(m, x20 + 0xbb0u);
    c->x[0] = (uint64_t)(p_bb0 + 0xccu);
    t46_call_ext(c, hle_game_01f58d00, 0x01f58d00ull, 0x01dbae14ull);
    c->x[2] = ((c->x[0] & 1ull) != 0ull) ? (uint64_t)(p_bb0 + 0xccu) : (uint64_t)(p_bb0 + 0xd4u);
    c->x[0] = (uint64_t)(sp_va + 0x20u);
    c->x[1] = shoe_item;
    t46_call_ext(c, hle_game_01db89c0, 0x01db89c0ull, 0x01dbae2cull);
    uint32_t w21 = ((c->x[0] & 1ull) != 0ull) ? 1u : 0xffffffffu;

    if (m_ld8(m, x20 + 0xabfau) != 0u) {
        c->x[0] = (uint64_t)(sp_va + 0x20u);
        t46_call_ext(c, hle_game_01f58d00, 0x01f58d00ull, 0x01dbae4cull);
        uint32_t arg1_va;
        if ((c->x[0] & 1ull) != 0ull) {
            arg1_va = sp_va + 0x20u;
        } else {
            uint32_t it_c8 = x20 + 0xabc8u;
            m_st32(m, sp_va + 0x10u, 5u);
            c->x[0] = (uint64_t)it_c8;
            t46_call_ext(c, hle_game_01f58d00, 0x01f58d00ull, 0x01dbae7cull);
            uint64_t src_it = m_ld64(m, 0x042d25e0u);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = (uint64_t)(sp_va + 0x38u);
                c->x[1] = (uint64_t)it_c8;
                t46_call_ext(c, hle_game_01a9c290, 0x01a9c290ull, 0x01dbae8cull);
                c->x[0] = (uint64_t)(sp_va + 0x38u);
                t46_call_ext(c, hle_game_01a9f670, 0x01a9f670ull, 0x01dbae94ull);
                uint32_t kind = (uint32_t)c->x[0];
                m_st32(m, sp_va + 0x34u, kind);
                if (kind == m_ld32(m, sp_va + 0x10u)) {
                    src_it = (uint64_t)it_c8;
                }
            }
            c->x[0] = (uint64_t)(sp_va + 0x18u);
            c->x[1] = src_it;
            t46_call_ext(c, hle_game_01f589b0, 0x01f589b0ull, 0x01dbaec4ull);
            arg1_va = sp_va + 0x18u;
        }
        m_st32(m, sp_va + 0x38u, 0u);
        c->x[0] = m_ld64(m, slot_d8);
        c->x[1] = (uint64_t)arg1_va;
        c->x[2] = (uint64_t)(sp_va + 0x38u);
        c->x[3] = (uint64_t)x19;
        c->x[4] = (uint64_t)w21;
        t46_call_ext(c, hle_game_017f42f0, 0x017f42f0ull, 0x01dbaee4ull);
    }

    c->x[0] = (uint64_t)(m_ldp32(m, g_e00) + 0xd60u);
    t46_call(c, 0x01fa2c20ull, 0x01dbaef0ull);
    c->x[1] = c->x[0];
    c->x[0] = (uint64_t)(sp_va + 0x18u);
    t46_call_ext(c, hle_game_01f589b0, 0x01f589b0ull, 0x01dbaefcull);

    c->x[0] = (uint64_t)(sp_va + 0x20u);
    t46_call_ext(c, hle_game_01db8cd0, 0x01db8cd0ull, 0x01dbaf04ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = (uint64_t)(sp_va + 0x18u);
        t46_call_ext(c, hle_game_01f58d00, 0x01f58d00ull, 0x01dbaf10ull);
        if ((c->x[0] & 1ull) == 0ull) {
            uint32_t it_d0 = x20 + 0xabd0u;
            m_st32(m, sp_va + 0x34u, 8u);
            c->x[0] = (uint64_t)it_d0;
            t46_call_ext(c, hle_game_01f58d00, 0x01f58d00ull, 0x01dbaf2cull);
            uint64_t src_it = m_ld64(m, 0x042d25e0u);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = (uint64_t)(sp_va + 0x38u);
                c->x[1] = (uint64_t)it_d0;
                t46_call_ext(c, hle_game_01a9c290, 0x01a9c290ull, 0x01dbaf3cull);
                c->x[0] = (uint64_t)(sp_va + 0x38u);
                t46_call_ext(c, hle_game_01a9f670, 0x01a9f670ull, 0x01dbaf44ull);
                uint32_t kind = (uint32_t)c->x[0];
                m_st32(m, sp_va + 0x30u, kind);
                if (kind == m_ld32(m, sp_va + 0x34u)) {
                    src_it = (uint64_t)it_d0;
                }
            }
            c->x[0] = (uint64_t)(sp_va + 0x10u);
            c->x[1] = src_it;
            t46_call_ext(c, hle_game_01f589b0, 0x01f589b0ull, 0x01dbaf74ull);

            c->x[0] = (uint64_t)(sp_va + 0x18u);
            c->x[1] = (uint64_t)(sp_va + 0x10u);
            t46_call_ext(c, hle_game_01f589e0, 0x01f589e0ull, 0x01dbaf80ull);
        }
    }

    m_st32(m, sp_va + 0x38u, 0u);
    c->x[0] = m_ld64(m, x24 + 0x00u);
    c->x[1] = (uint64_t)(sp_va + 0x18u);
    c->x[2] = (uint64_t)(sp_va + 0x38u);
    c->x[3] = (uint64_t)x19;
    c->x[4] = 0xffffffffull;
    t46_call_ext(c, hle_game_017f42f0, 0x017f42f0ull, 0x01dbafa0ull);

    uint64_t p_e8 = m_ld64(m, x24 + 0x08u);
    c->x[0] = (uint64_t)(m_ldp32(m, g_e00) + 0xd60u);
    t46_call(c, 0x01f283c0ull, 0x01dbafb0ull);
    m_st32(m, sp_va + 0x38u, 0u);
    c->x[1] = c->x[0];
    c->x[0] = p_e8;
    c->x[2] = (uint64_t)(sp_va + 0x38u);
    c->x[3] = (uint64_t)x19;
    c->x[4] = 0xffffffffull;
    t46_call_ext(c, hle_game_017f42f0, 0x017f42f0ull, 0x01dbafccull);

    uint64_t p_f0 = m_ld64(m, x24 + 0x10u);
    c->x[0] = (uint64_t)(m_ldp32(m, g_e00) + 0xd60u);
    t46_call(c, 0x01f28480ull, 0x01dbafdcull);
    m_st32(m, sp_va + 0x38u, 0u);
    c->x[1] = c->x[0];
    c->x[0] = p_f0;
    c->x[2] = (uint64_t)(sp_va + 0x38u);
    c->x[3] = (uint64_t)x19;
    c->x[4] = 0xffffffffull;
    t46_call_ext(c, hle_game_017f42f0, 0x017f42f0ull, 0x01dbaff8ull);

    uint64_t p_f8 = m_ld64(m, x24 + 0x18u);
    c->x[0] = (uint64_t)(m_ldp32(m, g_e00) + 0xd60u);
    t46_call(c, 0x01f28540ull, 0x01dbb008ull);
    m_st32(m, sp_va + 0x38u, 0u);
    c->x[1] = c->x[0];
    c->x[0] = p_f8;
    c->x[2] = (uint64_t)(sp_va + 0x38u);
    c->x[3] = (uint64_t)x19;
    c->x[4] = 0xffffffffull;
    t46_call_ext(c, hle_game_017f42f0, 0x017f42f0ull, 0x01dbb024ull);

    c->sp = saved_sp;
}

// G3D.4: 0x01db89c0 (146i): PlayerParts::isKimonoWithZoriOrSocks
ACNH_HOT void hle_game_01db89c0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x90ull);
    c->sp = (uint64_t)sp_va;

    t46_call_ext(c, hle_game_01f58d00, 0x01f58d00ull, 0x01db89ecull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }

    c->x[0] = (uint64_t)(sp_va + 0x28u);
    c->x[1] = (uint64_t)x21;
    t46_call_ext(c, hle_game_01a9c290, 0x01a9c290ull, 0x01db89fcull);

    c->x[0] = (uint64_t)(sp_va + 0x28u);
    c->x[8] = (uint64_t)sp_va;
    t46_call(c, 0x01aa1420ull, 0x01db8a08ull);

    uint64_t vt_ss = m_ld64(m, 0x042d0668u) + 0x10ull;
    uint32_t x23_kimono = 0x0394c46cu; // "Kimono"
    m_st64(m, sp_va + 0x18u, vt_ss);
    m_st64(m, sp_va + 0x20u, (uint64_t)x23_kimono);

    c->x[0] = (uint64_t)sp_va;
    t46_call(c, m_ld64(m, m_ldp32(m, sp_va) + 0x18u), 0x01db8a30ull);

    uint32_t x22 = m_ldp32(m, sp_va + 8u);
    uint8_t nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
    uint32_t len_hay = t46_safestr_len_3x(m, x22, nul);
    uint32_t len_ndl = t46_safestr_len_2x(m, x23_kimono, nul);
    int32_t w25 = (int32_t)len_hay - (int32_t)len_ndl;
    if (w25 < 0) {
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }

    int32_t w24 = ((int32_t)len_ndl < 0x80000) ? (int32_t)len_ndl : 0x80000;
    if ((int32_t)len_ndl >= 1) {
        c->x[0] = (uint64_t)(sp_va + 0x18u);
        t46_call(c, 0x010019c0ull, 0x01db8b28ull);
        uint32_t ndl_p = m_ldp32(m, sp_va + 0x20u);
        if (x22 != ndl_p) {
            int64_t pos = 0ll;
            int64_t lim_cmp = (int64_t)w24;
            int64_t lim_pos = (int64_t)w25;
            for (;;) {
                int matched = 1;
                for (uint64_t k = 0u; k < (uint64_t)lim_cmp; ++k) {
                    uint8_t b1 = m_ld8(m, x22 + (uint32_t)k);
                    uint8_t b2 = m_ld8(m, ndl_p + (uint32_t)k);
                    if (b1 != b2) {
                        matched = 0;
                        break;
                    }
                    if (b1 == nul) break;
                }
                if (matched) break;
                if (pos >= lim_pos) {
                    c->x[0] = 0ull;
                    c->sp = saved_sp;
                    return;
                }
                pos += 1ll;
                x22 = m_ldp32(m, sp_va + 8u) + (uint32_t)pos;
                c->x[0] = (uint64_t)(sp_va + 0x18u);
                t46_call(c, m_ld64(m, m_ldp32(m, sp_va + 0x18u) + 0x18u), 0x01db8b90ull);
                ndl_p = m_ldp32(m, sp_va + 0x20u);
                if (x22 == ndl_p) break;
            }
            if ((uint32_t)pos == 0xffffffffu) {
                c->x[0] = 0ull;
                c->sp = saved_sp;
                return;
            }
        }
    }

    c->x[0] = (uint64_t)x20;
    t46_call_ext(c, hle_game_01f58d00, 0x01f58d00ull, 0x01db8bacull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = 1ull;
        c->sp = saved_sp;
        return;
    }

    c->x[0] = (uint64_t)x19;
    t46_call_ext(c, hle_game_01f58d00, 0x01f58d00ull, 0x01db8bb8ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }

    c->x[0] = (uint64_t)sp_va;
    c->x[1] = (uint64_t)x19;
    t46_call_ext(c, hle_game_01a9c290, 0x01a9c290ull, 0x01db8bc8ull);

    c->x[0] = (uint64_t)sp_va;
    t46_call(c, 0x01a9d0b0ull, 0x01db8bd0ull);
    uint32_t kind = (uint32_t)c->x[0];
    m_st32(m, sp_va + 0x18u, kind);
    c->x[0] = (kind == 0x10u) ? 1ull : 0ull;
    c->sp = saved_sp;
}

// Shared helper for 0x0113c440 BCSV cached field lookup
static int t46_bcsv_find_field(Cpu *c, uint32_t x20, uint32_t cache_off, uint32_t hash,
                               uint64_t lr_e80_a, uint64_t lr_e80_b,
                               uint64_t lr_e60, uint64_t lr_e50, uint32_t *out_va) {
    uint8_t *m = c->mem;
    if (m_ld32(m, x20) == 0u) return 0;

    uint32_t flag_va = m_ldp32(m, 0x042d6810u);
    uint32_t tbl_va  = m_ldp32(m, 0x042d6818u);

    for (;;) {
        uint32_t x22;
        if (m_ld8(m, flag_va) == 0u) {
            m_st8(m, flag_va, 1u);
            for (uint32_t off = 0u; off <= 0xa8u; off += 4u) {
                m_st32(m, tbl_va + off, 0xffffffffu);
            }
            c->x[0] = (uint64_t)x20;
            t46_call(c, 0x02665e80ull, lr_e80_b);
            x22 = (uint32_t)c->x[0];
            if (x22 == 0u) return 0;
        } else {
            int32_t cached = (int32_t)m_ld32(m, tbl_va + cache_off);
            if (cached >= 0) {
                uint64_t va = (uint64_t)((int64_t)cached + (int64_t)(uint64_t)x20);
                if (va == 0ull) return 0;
                *out_va = (uint32_t)va;
                return 1;
            }
            if (cached != -1) return 0;
            c->x[0] = (uint64_t)x20;
            t46_call(c, 0x02665e80ull, lr_e80_a);
            x22 = (uint32_t)c->x[0];
            if (x22 == 0u) return 0;
        }

        c->x[0] = (uint64_t)x22;
        t46_call(c, 0x02665e60ull, lr_e60);
        uint32_t x21 = (uint32_t)c->x[0];
        if (x21 == 0u) return 0;

        c->x[0] = (uint64_t)x22;
        t46_call(c, 0x02665e50ull, lr_e50);
        uint32_t cnt = (uint32_t)c->x[0];
        m_st32(m, tbl_va + cache_off, (uint32_t)-2);
        if (cnt == 0u) return 0;

        int found = 0;
        for (uint32_t i = 0u; i < cnt; ++i) {
            if (m_ld32(m, x21 + i * 8u) == hash) {
                uint32_t foff = m_ld32(m, x21 + i * 8u + 4u);
                if (foff == 0xffffffffu) foff = 0u;
                m_st32(m, tbl_va + cache_off, foff);
                found = 1;
                break;
            }
        }
        if (!found) return 0;
        if (m_ld32(m, x20) == 0u) return 0;
    }
}

// G3D.5: 0x0113c440 (290i): Bcsv::readHairStyleInfo (indirect return in x8)
ACNH_HOT void hle_game_0113c440(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[8];
    uint64_t p8  = m_ld64(m, (uint32_t)c->x[0] + 8u);
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x70ull);
    c->sp = (uint64_t)sp_va;

    uint64_t vt_ss = m_ld64(m, 0x042d0668u) + 0x10ull;
    uint64_t empty = m_ld64(m, m_ldp32(m, 0x042d07a8u) + 8u);

    uint32_t x20 = 0u;
    if (p8 != 0ull) {
        c->x[0] = p8;
        t46_call(c, 0x0113c8d0ull, 0x0113c470ull);
        x20 = (uint32_t)c->x[0];
    }

    if (x20 == 0u) {
        m_st64(m, x19 + 0x00u, 0ull);
        m_st64(m, x19 + 0x38u, 0ull);
        m_st16(m, x19 + 0x00u, 0xffffu);
        m_st64(m, x19 + 0x08u, vt_ss); m_st64(m, x19 + 0x10u, empty);
        m_st64(m, x19 + 0x18u, vt_ss); m_st64(m, x19 + 0x20u, empty);
        m_st64(m, x19 + 0x28u, vt_ss); m_st64(m, x19 + 0x30u, empty);
        m_st16(m, x19 + 0x38u, 0u);
        c->sp = saved_sp;
        return;
    }

    m_st16(m, x19 + 0x00u, 0xffffu);
    m_st16(m, x19 + 0x38u, 0u);
    m_st64(m, x19 + 0x08u, vt_ss); m_st64(m, x19 + 0x10u, empty);
    m_st64(m, x19 + 0x18u, vt_ss); m_st64(m, x19 + 0x20u, empty);
    m_st64(m, x19 + 0x28u, vt_ss); m_st64(m, x19 + 0x30u, empty);

    uint32_t fva = 0u;
    uint16_t id16 = 0u;
    if (t46_bcsv_find_field(c, x20, 0x90u, 0x54706054u,
                            0x0113c4f0ull, 0x0113c5a0ull,
                            0x0113c4fcull, 0x0113c50cull, &fva)) {
        id16 = m_ld16(m, fva);
    }
    m_st16(m, x19 + 0x00u, id16);

    c->x[0] = (uint64_t)x20;
    t46_call(c, 0x0113ca20ull, 0x0113c5b8ull);
    m_st64(m, sp_va, vt_ss);
    m_st64(m, sp_va + 8u, c->x[0]);
    c->x[0] = (uint64_t)(x19 + 8u);
    c->x[1] = (uint64_t)sp_va;
    t46_call(c, 0x029904f0ull, 0x0113c5c8ull);

    c->x[0] = (uint64_t)x20;
    t46_call(c, 0x0113cb80ull, 0x0113c5d0ull);
    m_st64(m, sp_va, vt_ss);
    m_st64(m, sp_va + 8u, c->x[0]);
    c->x[0] = (uint64_t)(x19 + 0x18u);
    c->x[1] = (uint64_t)sp_va;
    t46_call(c, 0x029904f0ull, 0x0113c5e0ull);

    c->x[0] = (uint64_t)x20;
    t46_call(c, 0x0113cce0ull, 0x0113c5e8ull);
    m_st64(m, sp_va, vt_ss);
    m_st64(m, sp_va + 8u, c->x[0]);
    c->x[0] = (uint64_t)(x19 + 0x28u);
    c->x[1] = (uint64_t)sp_va;
    t46_call(c, 0x029904f0ull, 0x0113c5f8ull);

    uint8_t flg38 = 0u;
    if (t46_bcsv_find_field(c, x20, 0x9cu, 0xd1b1b453u,
                            0x0113c644ull, 0x0113c6f0ull,
                            0x0113c650ull, 0x0113c660ull, &fva)) {
        flg38 = (m_ld8(m, fva) != 0u) ? 1u : 0u;
    }
    m_st8(m, x19 + 0x38u, flg38);

    uint8_t flg39 = 0u;
    if (t46_bcsv_find_field(c, x20, 0xa8u, 0x617794ffu,
                            0x0113c7a0ull, 0x0113c84cull,
                            0x0113c7acull, 0x0113c7bcull, &fva)) {
        flg39 = (m_ld8(m, fva) != 0u) ? 1u : 0u;
    }
    m_st8(m, x19 + 0x39u, flg39);

    c->sp = saved_sp;
}

// G3D.6: 0x01064a20 (142i): AsyncModelLoader::calcStep
ACNH_HOT void hle_game_01064a20(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;

    uint32_t state = m_ld32(m, x19);
    switch (state) {
    case 0u: {
        uint8_t nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
        if (m_ld8(m, m_ldp32(m, x19 + 0x40u)) == nul) break;
        if (m_ld64(m, x19 + 8u) == 0ull) break;

        uint32_t x22 = x19 + 0x38u;
        uint32_t x24 = m_ldp32(m, x22 + 0x58u); // [x19 + 0x90]
        uint32_t x20 = m_ldp32(m, x24 + 8u);
        t46_copy_safestr_checked(c, x20, x24 + 0x10u, x22, nul,
                                 0x01064a9cull, 0x01064ab8ull, 0x01064c34ull);

        uint32_t req = m_ldp32(m, x19 + 0x90u);
        c->x[0] = m_ld64(m, x19 + 8u);
        c->x[1] = (uint64_t)m_ld32(m, req + 0x58u);
        c->x[2] = (uint64_t)req;
        c->x[3] = 0ull;
        t46_call(c, 0x01056580ull, 0x01064c4cull);
        m_st32(m, x19, 1u);
        break;
    }
    case 1u: {
        uint64_t mgr = m_ld64(m, x19 + 8u);
        if (mgr == 0ull) break;
        c->x[0] = mgr;
        c->x[1] = (uint64_t)m_ld32(m, m_ldp32(m, x19 + 0x90u) + 0x58u);
        t46_call(c, 0x01056870ull, 0x01064b14ull);
        if ((c->x[0] & 1ull) != 0ull) {
            m_st32(m, x19, 2u);
        }
        break;
    }
    case 2u: {
        if (m_ld8(m, x19 + 0x168u) == 0u) {
            m_st32(m, x19, 3u);
        }
        break;
    }
    case 3u: {
        c->x[0] = m_ld64(m, x19 + 8u);
        c->x[1] = m_ld64(m, x19 + 0x90u);
        t46_call(c, 0x01055fe0ull, 0x01064b44ull);
        uint64_t x20 = c->x[0];

        uint32_t p98 = m_ldp32(m, x19 + 0x98u);
        uint8_t nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
        if (m_ld8(m, m_ldp32(m, p98 + 8u)) != nul) {
            c->x[0] = m_ld64(m, x19 + 8u);
            c->x[1] = (uint64_t)m_ld32(m, p98 + 0x58u);
            t46_call(c, 0x01056770ull, 0x01064b74ull);
            p98 = m_ldp32(m, x19 + 0x98u);
        }

        uint32_t x21 = x19 + 0x18u;
        uint32_t vt9 = m_ldp32(m, x21);
        uint64_t old90 = m_ld64(m, x21 + 0x78u);
        m_st64(m, x21 + 0x78u, (uint64_t)p98);
        m_st64(m, x21 + 0x80u, old90);

        c->x[0] = (uint64_t)x21;
        t46_call(c, m_ld64(m, vt9 + 0x10u), 0x01064b94ull);
        if (x20 != 0ull && (c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)x21;
            c->x[1] = x20;
            t46_call(c, m_ld64(m, m_ldp32(m, x21)), 0x01064bb0ull);
        }
        m_st32(m, x19, 4u);
        m_st32(m, x19 + 0x16cu, 3u);
        break;
    }
    case 4u: {
        uint32_t cnt = m_ld32(m, x19 + 0x16cu);
        if (cnt == 0u) {
            m_st32(m, x19, 5u);
        }
        m_st32(m, x19 + 0x16cu, cnt - 1u);
        break;
    }
    case 5u: {
        c->x[0] = (uint64_t)x19;
        c->sp = saved_sp;
        t46_tailcall(c, 0x01064c60ull);
        return;
    }
    default:
        break;
    }

    c->sp = saved_sp;
}

// G3D.7: 0x017f42f0 (115i): HumanEquipPart::applyEquipRequest
ACNH_HOT void hle_game_017f42f0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x23 = (uint32_t)c->x[1];
    uint32_t x22 = (uint32_t)c->x[2];
    uint32_t x20 = (uint32_t)c->x[3];
    uint32_t w21 = (uint32_t)c->x[4];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x50ull;

    uint32_t x24 = x19 + 0xd4u;
    c->x[0] = (uint64_t)x23;
    c->x[1] = (uint64_t)x24;
    t46_call(c, 0x01f58db0ull, 0x017f432cull);
    if ((c->x[0] & 1ull) == 0ull) {
        m_st16(m, x19 + 0xeeu, 0u);
    }

    uint32_t w25 = m_ld32(m, x19 + 0xe8u);
    m_st32(m, x19 + 0x1d0u, w21);
    c->x[0] = (uint64_t)x24;
    c->x[1] = (uint64_t)x23;
    t46_call_ext(c, hle_game_01f589e0, 0x01f589e0ull, 0x017f4348ull);

    m_st32(m, x19 + 0xe0u, w21);
    m_st32(m, x19 + 0xe8u, m_ld32(m, x22));

    for (uint32_t off = 0u; off <= 0x18u; off += 4u) {
        m_st32(m, x19 + 0xf8u + off, m_ld32(m, x20 + off));
    }
    uint64_t q1 = m_ld64(m, x20 + 0x1cu);
    uint64_t q2 = m_ld64(m, x20 + 0x24u);
    m_st64(m, x19 + 0x11cu, q2);
    m_st64(m, x19 + 0x114u, q1);

    uint32_t dst_buf = m_ldp32(m, x19 + 0x130u);
    uint8_t nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
    t46_copy_safestr_checked(c, dst_buf, x19 + 0x138u, x20 + 0x30u, nul,
                             0x017f43bcull, 0x017f43d8ull, 0x017f445cull);

    m_st64(m, x19 + 0x1c0u, m_ld64(m, x20 + 0xc8u));
    m_st64(m, x19 + 0x1c8u, m_ld64(m, x20 + 0xd0u));

    if (w25 == 1u && m_ld32(m, x19 + 0xe8u) == 0u) {
        c->x[0] = (uint64_t)x19;
        c->x[1] = 1ull;
        c->x[2] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d1c88u));
        c->sp = saved_sp;
        t46_tailcall(c, 0x01069d90ull);
        return;
    }

    c->sp = saved_sp;
}

// ============================================================================
// Group 4 — Phase-0 Callees (9 COLD + 3 HOT = 12 PCs)
//   COLD: 0x017d0be0, 0x017d1150, 0x017d1710, 0x01c62200, 0x01c62830,
//         0x01c634f0, 0x01c63ed0, 0x017cfaf0, 0x01759730
//   HOT:  0x02ab6310, 0x02ab6da0, 0x02665500
// ============================================================================

// G4.1: 0x017d0be0 (274i, COLD): HumanModel::initBoneOffsetsAndLegLen
ACNH_HOT void hle_game_017d0be0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x80ull);
    c->sp = (uint64_t)sp_va;

    uint64_t p8a8 = m_ld64(m, x19 + 0x8a8u);
    if (p8a8 == 0ull) {
        c->sp = saved_sp;
        return;
    }

    c->x[0] = p8a8;
    t46_call(c, 0x02ab7830ull, 0x017d0c0cull);

    uint64_t vt_ss = m_ld64(m, 0x042d0668u) + 0x10ull;
    for (uint32_t i = 0u; i < 0x14u; ++i) {
        uint64_t mdl = m_ld64(m, x19 + 0x8a8u);
        t46_call_ext(c, hle_game_017cc070, 0x017cc070ull, 0x017d0c2cull);
        uint64_t bname = m_ld64(m, (uint32_t)c->x[0] + i * 8u);
        m_st64(m, sp_va, vt_ss);
        m_st64(m, sp_va + 8u, bname);
        c->x[0] = mdl;
        c->x[1] = (uint64_t)sp_va;
        t46_call_ext(c, hle_game_02ab6ad0, 0x02ab6ad0ull, 0x017d0c40ull);
        uint32_t h = (uint32_t)c->x[0];
        m_st32(m, x19 + 0xbd0u + i * 4u, h);
        if ((h & 0xffffu) != 0xffffu && h <= 0xfffeffffu) {
            uint32_t mdl32 = m_ldp32(m, x19 + 0x8a8u);
            uint32_t arr38 = m_ldp32(m, mdl32 + 0x38u);
            int64_t slot_off = (int64_t)(int16_t)(h & 0xffffu) * 8ll;
            uint32_t obj = m_ldp32(m, m_ldp32(m, (uint32_t)((int64_t)arr38 + slot_off)));
            c->x[0] = (uint64_t)obj;
            c->x[1] = (uint64_t)sp_va;
            c->x[2] = (uint64_t)(uint32_t)((int32_t)h >> 16);
            t46_call(c, m_ld64(m, m_ldp32(m, obj) + 0x70u), 0x017d0c88ull);

            uint32_t dst = x19 + 0xc20u + i * 0xcu;
            m_st32(m, dst + 0u, m_ld32(m, sp_va + 0xcu));
            m_st32(m, dst + 4u, m_ld32(m, sp_va + 0x1cu));
            m_st32(m, dst + 8u, m_ld32(m, sp_va + 0x2cu));
        }
    }

    m_st64(m, sp_va, vt_ss);
    m_st64(m, sp_va + 8u, 0x039a668eull); // "CommonSitWait"
    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)sp_va;
    c->x[2] = 0ull;
    c->x[3] = 0ull;
    c->x[4] = 0ull;
    t46_call(c, 0x017d4970ull, 0x017d0cdcull);

    c->x[0] = (uint64_t)x19;
    c->x[1] = 0ull;
    c->x[2] = 1ull;
    c->x[3] = 0ull;
    t46_call(c, 0x017d5110ull, 0x017d0cf0ull);

    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)sp_va;
    c->x[3] = 0ull;
    t46_call(c, 0x017d4c90ull, 0x017d0d00ull);

    c->x[0] = m_ld64(m, x19 + 0x8a8u);
    c->x[1] = 7ull;
    t46_call(c, 0x02ab7c50ull, 0x017d0d0cull);

    {
        uint32_t mdl = m_ldp32(m, x19 + 0x8a8u);
        int64_t idx  = (int64_t)(int16_t)m_ld16(m, x19 + 0xbfcu);
        uint32_t obj = m_ldp32(m, m_ldp32(m, (uint32_t)((int64_t)m_ldp32(m, mdl + 0x38u) + idx * 8ll)));
        c->x[0] = (uint64_t)obj;
        c->x[1] = (uint64_t)sp_va;
        c->x[2] = (uint64_t)(uint32_t)(int32_t)(int16_t)m_ld16(m, x19 + 0xbfeu);
        t46_call(c, m_ld64(m, m_ldp32(m, obj) + 0x70u), 0x017d0d34ull);
        m_st32(m, x19 + 0xd10u, m_ld32(m, sp_va + 0xcu));
        m_st32(m, x19 + 0xd14u, m_ld32(m, sp_va + 0x1cu));
        m_st32(m, x19 + 0xd18u, m_ld32(m, sp_va + 0x2cu));
    }

    {
        uint32_t mdl = m_ldp32(m, x19 + 0x8a8u);
        int64_t idx  = (int64_t)(int16_t)m_ld16(m, x19 + 0xbd0u);
        uint32_t obj = m_ldp32(m, m_ldp32(m, (uint32_t)((int64_t)m_ldp32(m, mdl + 0x38u) + idx * 8ll)));
        c->x[0] = (uint64_t)obj;
        c->x[1] = (uint64_t)sp_va;
        c->x[2] = (uint64_t)(uint32_t)(int32_t)(int16_t)m_ld16(m, x19 + 0xbd2u);
        t46_call(c, m_ld64(m, m_ldp32(m, obj) + 0x70u), 0x017d0d74ull);
        float dx = m_ldf32(m, x19 + 0xd10u) - m_ldf32(m, sp_va + 0xcu);
        float dy = m_ldf32(m, x19 + 0xd14u) - m_ldf32(m, sp_va + 0x1cu);
        float dz = m_ldf32(m, x19 + 0xd18u) - m_ldf32(m, sp_va + 0x2cu);
        m_stf32(m, x19 + 0xd10u, dx);
        m_stf32(m, x19 + 0xd14u, dy);
        m_stf32(m, x19 + 0xd18u, dz);
    }

    m_st64(m, sp_va, vt_ss);
    m_st64(m, sp_va + 8u, 0x039b9e02ull); // "PlayerWait"
    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)sp_va;
    c->x[2] = 0ull;
    c->x[3] = 0ull;
    c->x[4] = 0ull;
    t46_call(c, 0x017d4970ull, 0x017d0dc8ull);

    c->x[0] = (uint64_t)x19;
    c->x[1] = 0ull;
    c->x[2] = 1ull;
    c->x[3] = 0ull;
    t46_call(c, 0x017d5110ull, 0x017d0ddcull);

    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)sp_va;
    c->x[3] = 0ull;
    t46_call(c, 0x017d4c90ull, 0x017d0decull);

    c->x[0] = m_ld64(m, x19 + 0x8a8u);
    c->x[1] = 7ull;
    t46_call(c, 0x02ab7c50ull, 0x017d0df8ull);

    m_st32(m, x19 + 0x48f0u, 0u);
    {
        uint32_t vc = x19 + 0xc20u + 0xcu * 0xcu;
        uint32_t vd = x19 + 0xc20u + 0xdu * 0xcu;
        uint32_t ve = x19 + 0xc20u + 0xeu * 0xcu;

        m_st32(m, sp_va, 0xdu);
        float dx1 = m_ldf32(m, vc + 0u) - m_ldf32(m, vd + 0u);
        float dy1 = m_ldf32(m, vc + 4u) - m_ldf32(m, vd + 4u);
        float dz1 = m_ldf32(m, vc + 8u) - m_ldf32(m, vd + 8u);
        float d1  = t46_fsqrt_checked(c, (dx1 * dx1 + dy1 * dy1) + dz1 * dz1, 0x017d0ee0ull);
        float acc = d1 + m_ldf32(m, x19 + 0x48f0u);
        m_stf32(m, x19 + 0x48f0u, acc);

        m_st32(m, sp_va, 0xdu);
        float dx2 = m_ldf32(m, ve + 0u) - m_ldf32(m, vd + 0u);
        float dy2 = m_ldf32(m, ve + 4u) - m_ldf32(m, vd + 4u);
        float dz2 = m_ldf32(m, ve + 8u) - m_ldf32(m, vd + 8u);
        float d2  = t46_fsqrt_checked(c, (dx2 * dx2 + dy2 * dy2) + dz2 * dz2, 0x017d0fbcull);
        acc = d2 + m_ldf32(m, x19 + 0x48f0u);
        m_stf32(m, x19 + 0x48f0u, acc);

        m_st32(m, sp_va, 0xeu);
        acc = acc + m_ldf32(m, ve + 4u);
        m_stf32(m, x19 + 0x48f0u, acc);
    }

    c->sp = saved_sp;
}

// Shared helper for FixedSafeString<0x80> clear-to-empty + optional actor-name copy + 0x02664c70
static inline void t46_clear_and_notify_890(Cpu *c, uint32_t x19, uint32_t sp_va,
                                            uint8_t nul, int copy_actor_name,
                                            uint64_t lr_780, uint64_t lr_440,
                                            uint64_t lr_9b20, uint64_t lr_vt1,
                                            uint64_t lr_vt2, uint64_t lr_430,
                                            uint64_t lr_4c70) {
    uint8_t *m = c->mem;
    uint64_t vt_buf = m_ld64(m, 0x042d0670u) + 0x10ull;
    uint64_t vt_fix = m_ld64(m, 0x042d1690u) + 0x10ull;
    uint64_t vt_arg = m_ld64(m, 0x042d1698u) + 0x10ull;

    m_st64(m, sp_va, vt_buf);
    m_st64(m, sp_va + 8u, (uint64_t)(sp_va + 0x14u));
    m_st32(m, sp_va + 0x10u, 0x80u);
    c->x[0] = (uint64_t)sp_va;
    t46_call(c, 0x02990780ull, lr_780);

    uint32_t buf = m_ldp32(m, sp_va + 8u);
    m_st64(m, sp_va, vt_fix);
    if (buf != 0x039d4e28u) {
        int32_t sz = (int32_t)m_ld32(m, sp_va + 0x10u);
        int64_t n = (sz > 0) ? 0ll : (int64_t)(sz - 1);
        c->x[0] = (uint64_t)buf;
        c->x[1] = 0ull;
        c->x[2] = (uint64_t)n;
        t46_call(c, 0x0320e440ull, lr_440);
        m_st8(m, (uint32_t)((int64_t)buf + n), nul);
    }

    m_st64(m, sp_va, vt_arg);
    m_st8(m, sp_va + 0x98u, 1u);

    if (copy_actor_name) {
        c->x[0] = m_ld64(m, x19 + 0x48u);
        t46_call(c, 0x01029b20ull, lr_9b20);
        uint32_t src_ss = (uint32_t)c->x[0];
        uint32_t dst_buf = m_ldp32(m, sp_va + 8u);
        t46_copy_safestr_checked(c, dst_buf, sp_va + 0x10u, src_ss, nul,
                                 lr_vt1, lr_vt2, lr_430);
        m_st8(m, sp_va + 0x98u, 1u);
    }

    c->x[0] = m_ld64(m, x19 + 0x890u);
    c->x[1] = (uint64_t)sp_va;
    t46_call(c, 0x02664c70ull, lr_4c70);
}

// G4.2: 0x017d1150 (232i, COLD): HumanModel::initFaceAnimAndOwnerRtti
ACNH_HOT void hle_game_017d1150(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x170ull);
    c->sp = (uint64_t)sp_va;

    if (m_ld64(m, x19 + 0x890u) != 0ull) {
        m_st32(m, sp_va, 0u);
        c->x[0] = (uint64_t)x19;
        c->x[1] = 0ull;
        t46_call_ext(c, hle_game_01046e10, 0x01046e10ull, 0x017d118cull);
        uint32_t x20 = (uint32_t)c->x[0];

        uint64_t vt_buf = m_ld64(m, 0x042d0670u) + 0x10ull;
        m_st64(m, sp_va + 0xb0u, vt_buf);
        m_st64(m, sp_va + 0xb8u, (uint64_t)(sp_va + 0xc4u));
        m_st32(m, sp_va + 0xc0u, 0x40u);
        c->x[0] = (uint64_t)(sp_va + 0xb0u);
        t46_call(c, 0x02990780ull, 0x017d11b8ull);

        uint32_t dst_buf = m_ldp32(m, sp_va + 0xb8u);
        m_st64(m, sp_va + 0xb0u, m_ld64(m, 0x042d17a0u) + 0x10ull);
        uint8_t nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
        t46_copy_safestr_checked(c, dst_buf, sp_va + 0xc0u, x20, nul,
                                 0x017d11dcull, 0x017d11f8ull, 0x017d128cull);

        m_st64(m, sp_va + 0xb0u, m_ld64(m, 0x042d1298u) + 0x10ull);
        m_st32(m, sp_va + 0x108u, m_ld32(m, x20 + 0x58u));

        uint32_t p_b8 = m_ldp32(m, sp_va + 0xb8u);
        if (m_ld8(m, p_b8) == nul) {
            c->x[0] = (uint64_t)x19;
            c->x[8] = (uint64_t)(sp_va + 0xa0u);
            t46_call(c, m_ld64(m, m_ldp32(m, x19) + 0x218u), 0x017d12ccull);
        } else {
            m_st64(m, sp_va + 0xa0u, m_ld64(m, 0x042d0668u) + 0x10ull);
            m_st64(m, sp_va + 0xa8u, (uint64_t)p_b8);
        }

        uint32_t w23 = 0u;
        m_st32(m, sp_va, 2u);
        c->x[0] = (uint64_t)x19;
        c->x[1] = 2ull;
        t46_call_ext(c, hle_game_01046e10, 0x01046e10ull, 0x017d12f4ull);
        if (m_ld8(m, m_ldp32(m, (uint32_t)c->x[0] + 8u)) == nul) {
            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)(sp_va + 0xa0u);
            c->x[2] = 0ull;
            c->x[3] = 2ull;
            c->x[4] = 0ull;
            t46_call(c, 0x017d4970ull, 0x017d131cull);
            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)(sp_va + 0xa0u);
            c->x[3] = 2ull;
            t46_call(c, 0x017d4c90ull, 0x017d132cull);
            w23 = 1u;
        }

        uint32_t w26 = 0u;
        m_st32(m, sp_va, 3u);
        c->x[0] = (uint64_t)x19;
        c->x[1] = 3ull;
        t46_call_ext(c, hle_game_01046e10, 0x01046e10ull, 0x017d134cull);
        if (m_ld8(m, m_ldp32(m, (uint32_t)c->x[0] + 8u)) == nul) {
            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)(sp_va + 0xa0u);
            c->x[2] = 0ull;
            c->x[3] = 3ull;
            c->x[4] = 0ull;
            t46_call(c, 0x017d4970ull, 0x017d1374ull);
            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)(sp_va + 0xa0u);
            c->x[3] = 3ull;
            t46_call(c, 0x017d4c90ull, 0x017d1384ull);
            w26 = 1u;
        }

        c->x[0] = (uint64_t)x19;
        t46_call_ext(c, hle_game_01044be0, 0x01044be0ull, 0x017d1398ull);

        t46_clear_and_notify_890(c, x19, sp_va, nul, 0,
                                 0x017d13bcull, 0x017d1404ull,
                                 0ull, 0ull, 0ull, 0ull, 0x017d142cull);

        if (w23 != 0u) {
            c->x[0] = (uint64_t)x19;
            c->x[1] = 6ull;
            c->x[2] = 2ull;
            t46_call(c, 0x017d1580ull, 0x017d1440ull);
        }
        if (w26 != 0u) {
            c->x[0] = (uint64_t)x19;
            c->x[1] = 6ull;
            c->x[2] = 3ull;
            t46_call(c, 0x017d1580ull, 0x017d1454ull);
        }
    }

    uint32_t owner = m_ldp32(m, x19 + 0x48u);
    uint32_t g_b8  = m_ldp32(m, 0x042d26b8u);
    uint32_t g_c0  = m_ldp32(m, 0x042d26c0u);
    t46_init_rtti_guard(c, g_b8, g_c0, m_ld64(m, 0x042d1dd0u) + 0x10ull,
                        0x017d149cull, 0x017d14c4ull);

    uint64_t res = 0ull;
    if (owner != 0u) {
        c->x[0] = (uint64_t)owner;
        c->x[1] = (uint64_t)g_c0;
        t46_call(c, m_ld64(m, m_ldp32(m, owner) + 0x20u), 0x017d1484ull);
        if ((c->x[0] & 1ull) != 0ull) {
            res = (uint64_t)owner;
        }
    }
    m_st64(m, x19 + 0xbc8u, res);

    c->sp = saved_sp;
}

// G4.3: 0x017d1710 (381i, COLD): HumanModel::setupPhase0Model
ACNH_HOT void hle_game_017d1710(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x110ull);
    c->sp = (uint64_t)sp_va;

    t46_call_ext(c, hle_game_01043de0, 0x01043de0ull, 0x017d1738ull);

    uint64_t vt_ss = m_ld64(m, 0x042d0668u) + 0x10ull;
    m_st64(m, sp_va, vt_ss);
    m_st64(m, sp_va + 8u, 0x03934151ull); // "HumanCharaKind"
    m_st32(m, sp_va + 0xa4u, 2u);         // x29 - 0x5c
    uint32_t w2 = ((m_ld32(m, x19 + 0xd1cu) & 4u) != 0u) ? 0u : 1u;

    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)sp_va;
    c->x[2] = (uint64_t)w2;
    t46_call_ext(c, hle_game_01047080, 0x01047080ull, 0x017d17a4ull);

    c->x[0] = (uint64_t)x19;
    t46_call_ext(c, hle_game_017d1030, 0x017d1030ull, 0x017d17acull);

    c->x[0] = (uint64_t)x19;
    t46_call(c, 0x017d1d10ull, 0x017d17b4ull);

    uint32_t p890 = m_ldp32(m, x19 + 0x890u);
    if (p890 != 0u) {
        m_st8(m, p890 + 0xadu, 1u);
    }
    m_st8(m, x19 + 0x493bu, 1u);

    m_st64(m, sp_va, vt_ss);
    m_st64(m, sp_va + 8u, 0x0397a579ull); // "CommonBedWait"
    m_st32(m, sp_va + 0xa4u, 0u);
    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)sp_va;
    c->x[2] = 0ull;
    t46_call_ext(c, hle_game_01046c90, 0x01046c90ull, 0x017d17f8ull);

    if ((c->x[0] & 1ull) != 0ull) {
        uint8_t nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
        static const uint64_t k_lrs[4][7] = {
            { 0x017d182cull, 0x017d1874ull, 0x017d1898ull, 0x017d18acull, 0x017d18c8ull, 0x017d1940ull, 0x017d1954ull },
            { 0x017d1974ull, 0x017d19acull, 0x017d19c8ull, 0x017d19dcull, 0x017d19f8ull, 0x017d1a70ull, 0x017d1a84ull },
            { 0x017d1aa4ull, 0x017d1adcull, 0x017d1af8ull, 0x017d1b0cull, 0x017d1b28ull, 0x017d1ba0ull, 0x017d1bb4ull },
            { 0x017d1bd4ull, 0x017d1c0cull, 0x017d1c28ull, 0x017d1c3cull, 0x017d1c58ull, 0x017d1cd0ull, 0x017d1ce4ull },
        };
        for (uint32_t i = 0u; i < 4u; ++i) {
            t46_clear_and_notify_890(c, x19, sp_va, nul, 1,
                                     k_lrs[i][0], k_lrs[i][1], k_lrs[i][2],
                                     k_lrs[i][3], k_lrs[i][4], k_lrs[i][5], k_lrs[i][6]);
        }
    }

    c->sp = saved_sp;
}

// Shared helper for 0x01c62200 & 0x01c62830: endsWith check matching ARM64 ptr_before/ptr_after
static int t46_ss_ends_with(Cpu *c, uint32_t ss_va, uint32_t sfx_va, uint8_t nul,
                            uint32_t *io_prev_buf, uint64_t lr_vt) {
    const uint8_t *m = c->mem;
    uint32_t sfx_len = t46_safestr_len_2x(m, sfx_va, nul);
    if (sfx_len == 0u) return 1;

    uint32_t cmp_buf = *io_prev_buf;
    c->x[0] = (uint64_t)ss_va;
    t46_call(c, m_ld64(m, m_ldp32(m, ss_va) + 0x18u), lr_vt);
    uint32_t cur_buf = m_ldp32(m, ss_va + 8u);
    *io_prev_buf = cur_buf;

    uint32_t str_len = t46_safestr_len_3x(m, cur_buf, nul);
    int32_t start = (int32_t)str_len - (int32_t)sfx_len;
    if (start < 0) return 0;
    if ((int32_t)sfx_len < 1) return 1;

    for (uint32_t i = 0u; i < sfx_len; ++i) {
        int32_t idx = start + (int32_t)i;
        if (m_ld8(m, (uint32_t)((int64_t)cmp_buf + (int64_t)idx)) != m_ld8(m, sfx_va + i)) {
            return 0;
        }
    }
    return 1;
}

// Shared helper for 0x01c62200 & 0x01c62830: apply skin color vec4 to material via 0x01759810 + vt[0x158]
static inline void t46_apply_skin_color_mat(Cpu *c, uint32_t x19, uint32_t vec_va,
                                            uint64_t lr_9810, uint64_t lr_vt) {
    const uint8_t *m = c->mem;
    uint32_t p8a8 = m_ldp32(m, x19 + 0x8a8u);
    if (p8a8 == 0u) return;

    c->x[0] = (uint64_t)(x19 + 0x8b8u);
    c->x[1] = 0ull;
    t46_call_ext(c, hle_game_01759810, 0x01759810ull, lr_9810);
    uint64_t pk = c->x[0];
    uint32_t lo16  = (uint32_t)(pk & 0xffffull);
    uint32_t mid16 = (uint32_t)((pk >> 16) & 0xffffull);
    uint32_t hi16  = (uint32_t)((pk >> 32) & 0xffffull);
    if (hi16 == 0xffffu || lo16 == 0xffffu || mid16 == 0xffffu) return;

    uint32_t arr38 = m_ldp32(m, p8a8 + 0x38u);
    int64_t slot_off = (int64_t)(int16_t)lo16 * 8ll;
    uint32_t obj = m_ldp32(m, m_ldp32(m, (uint32_t)((int64_t)arr38 + slot_off)));
    c->x[0] = (uint64_t)obj;
    c->x[1] = (uint64_t)(uint32_t)(int32_t)(int16_t)mid16;
    c->x[2] = (uint64_t)(uint32_t)(int32_t)(int16_t)hi16;
    c->x[3] = (uint64_t)vec_va;
    t46_call(c, m_ld64(m, m_ldp32(m, obj) + 0x158u), lr_vt);
}

// G4.4: 0x01c62200 (379i, COLD): NpcModel::updateTopsSkinMask
ACNH_HOT void hle_game_01c62200(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x90ull);
    c->sp = (uint64_t)sp_va;

    float s0, s1, s2, s3;
    if (m_ld32(m, x19 + 0x4988u) == 0u) {
        c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3f28u));
        c->x[1] = (uint64_t)(x19 + 0x4948u);
        c->x[2] = (uint64_t)x20;
        t46_call(c, 0x01d31c60ull, 0x01c6235cull);
        s0 = v_get_f32(c, 0u); s1 = v_get_f32(c, 1u);
        s2 = v_get_f32(c, 2u); s3 = v_get_f32(c, 3u);
        m_stf32(m, x19 + 0x4accu, s0);
        m_stf32(m, x19 + 0x4ad0u, s1);
        m_stf32(m, x19 + 0x4ad4u, s2);
        m_stf32(m, x19 + 0x4ad8u, s3);
    } else {
        c->x[0] = (uint64_t)x20;
        t46_call_ext(c, hle_game_01f58d00, 0x01f58d00ull, 0x01c62238ull);
        if ((c->x[0] & 1ull) == 0ull) {
            s0 = s1 = s2 = s3 = 0.0f;
            m_st64(m, x19 + 0x4ad4u, 0ull);
            m_st64(m, x19 + 0x4accu, 0ull);
        } else {
            c->x[0] = (uint64_t)(sp_va + 0x28u);
            c->x[1] = (uint64_t)x20;
            t46_call_ext(c, hle_game_01a9c290, 0x01a9c290ull, 0x01c62248ull);

            c->x[0] = (uint64_t)(sp_va + 0x28u);
            c->x[8] = (uint64_t)(sp_va + 0x18u);
            t46_call(c, 0x01aa0150ull, 0x01c62254ull);

            uint8_t nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
            uint32_t prev_buf = m_ldp32(m, sp_va + 0x20u);
            uint32_t tag_va = 0x0394c2c6u; // "N" (default)
            // Note: in ARM64, H/HF/HM all share x21="H" at 0x01c6269c, L uses x21="L"!
            if (t46_ss_ends_with(c, sp_va + 0x18u, 0x039c7382u, nul, &prev_buf, 0x01c622bcull) ||
                t46_ss_ends_with(c, sp_va + 0x18u, 0x0394753eu, nul, &prev_buf, 0x01c623fcull) ||
                t46_ss_ends_with(c, sp_va + 0x18u, 0x039b643bu, nul, &prev_buf, 0x01c624fcull)) {
                tag_va = 0x039c7382u; // "H"
            } else if (t46_ss_ends_with(c, sp_va + 0x18u, 0x039bd26fu, nul, &prev_buf, 0x01c625fcull)) {
                tag_va = 0x039bd26fu; // "L"
            }

            m_st64(m, sp_va + 8u,  m_ld64(m, 0x042d0668u) + 0x10ull);
            m_st64(m, sp_va + 0x10u, (uint64_t)tag_va);
            c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3f30u));
            c->x[1] = (uint64_t)(x19 + 0x4948u);
            c->x[2] = (uint64_t)(sp_va + 8u);
            t46_call(c, 0x01d15d90ull, 0x01c626c8ull);
            s0 = v_get_f32(c, 0u); s1 = v_get_f32(c, 1u);
            s2 = v_get_f32(c, 2u); s3 = v_get_f32(c, 3u);
            m_stf32(m, x19 + 0x4accu, s0);
            m_stf32(m, x19 + 0x4ad0u, s1);
            m_stf32(m, x19 + 0x4ad4u, s2);
            m_stf32(m, x19 + 0x4ad8u, s3);
        }
    }

    float b0 = m_ldf32(m, x19 + 0x4adcu);
    float b1 = m_ldf32(m, x19 + 0x4ae0u);
    float b2 = m_ldf32(m, x19 + 0x4ae4u);
    float b3 = m_ldf32(m, x19 + 0x4ae8u);
    m_stf32(m, sp_va + 0x28u, (s0 > b0) ? s0 : b0);
    m_stf32(m, sp_va + 0x2cu, (s1 > b1) ? s1 : b1);
    m_stf32(m, sp_va + 0x30u, (s2 > b2) ? s2 : b2);
    m_stf32(m, sp_va + 0x34u, (s3 > b3) ? s3 : b3);

    t46_apply_skin_color_mat(c, x19, sp_va + 0x28u, 0x01c6274cull, 0x01c627a0ull);
    c->sp = saved_sp;
}

// G4.5: 0x01c62830 (160i, COLD): NpcModel::updateBottomsSkinMask
ACNH_HOT void hle_game_01c62830(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x70ull);
    c->sp = (uint64_t)sp_va;

    int clear_mask = 1;
    if (m_ld32(m, x19 + 0x4988u) != 0u) {
        c->x[0] = (uint64_t)x20;
        t46_call_ext(c, hle_game_01f58d00, 0x01f58d00ull, 0x01c62864ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)(sp_va + 0x18u);
            c->x[1] = (uint64_t)x20;
            t46_call_ext(c, hle_game_01a9c290, 0x01a9c290ull, 0x01c62874ull);

            c->x[0] = (uint64_t)(sp_va + 0x18u);
            c->x[8] = (uint64_t)(sp_va + 8u);
            t46_call(c, 0x01aa0150ull, 0x01c62880ull);

            uint8_t nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
            uint32_t prev_buf = m_ldp32(m, sp_va + 0x10u);
            if (!t46_ss_ends_with(c, sp_va + 8u, 0x03992db8u, nul, &prev_buf, 0x01c628e8ull)) {
                clear_mask = 0;
            }
        }
    }

    float s0, s1, s2, s3;
    if (clear_mask) {
        s0 = s1 = s2 = s3 = 0.0f;
        m_st64(m, x19 + 0x4ae4u, 0ull);
        m_st64(m, x19 + 0x4adcu, 0ull);
    } else {
        c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3f30u));
        c->x[1] = (uint64_t)(x19 + 0x4948u);
        t46_call(c, 0x01d16d70ull, 0x01c62a8cull);
        s0 = v_get_f32(c, 0u); s1 = v_get_f32(c, 1u);
        s2 = v_get_f32(c, 2u); s3 = v_get_f32(c, 3u);
        m_stf32(m, x19 + 0x4adcu, s0);
        m_stf32(m, x19 + 0x4ae0u, s1);
        m_stf32(m, x19 + 0x4ae4u, s2);
        m_stf32(m, x19 + 0x4ae8u, s3);
    }

    float a0 = m_ldf32(m, x19 + 0x4accu);
    float a1 = m_ldf32(m, x19 + 0x4ad0u);
    float a2 = m_ldf32(m, x19 + 0x4ad4u);
    float a3 = m_ldf32(m, x19 + 0x4ad8u);
    m_stf32(m, sp_va + 0x18u, (a0 > s0) ? a0 : s0);
    m_stf32(m, sp_va + 0x1cu, (a1 > s1) ? a1 : s1);
    m_stf32(m, sp_va + 0x20u, (a2 > s2) ? a2 : s2);
    m_stf32(m, sp_va + 0x24u, (a3 > s3) ? a3 : s3);

    t46_apply_skin_color_mat(c, x19, sp_va + 0x18u, 0x01c629ecull, 0x01c62a40ull);
    c->sp = saved_sp;
}

// Shared helper for 0x01c634f0 & 0x01c63ed0: SafeString::isEqual (2-byte loop, max 0x80001)
static int t46_ss_equal_pair(Cpu *c, uint32_t ss_a, uint32_t ss_b, uint8_t nul,
                             uint64_t lr_a1, uint64_t lr_a2, uint64_t lr_b) {
    const uint8_t *m = c->mem;
    c->x[0] = (uint64_t)ss_a;
    t46_call(c, m_ld64(m, m_ldp32(m, ss_a) + 0x18u), lr_a1);
    c->x[0] = (uint64_t)ss_a;
    t46_call(c, m_ld64(m, m_ldp32(m, ss_a) + 0x18u), lr_a2);
    uint32_t pa = m_ldp32(m, ss_a + 8u);
    c->x[0] = (uint64_t)ss_b;
    t46_call(c, m_ld64(m, m_ldp32(m, ss_b) + 0x18u), lr_b);
    uint32_t pb = m_ldp32(m, ss_b + 8u);
    if (pa == pb) return 1;
    uint32_t pa2 = m_ldp32(m, ss_a + 8u);
    for (uint32_t i = 0u; ; i += 2u) {
        uint8_t ca = m_ld8(m, pa2 + i);
        uint8_t cb = m_ld8(m, pb + i);
        if (ca != cb) return 0;
        if (ca == nul) return 1;
        if (i + 1u >= 0x80001u) return 0;
        uint8_t ca1 = m_ld8(m, pa2 + i + 1u);
        uint8_t cb1 = m_ld8(m, pb + i + 1u);
        if (ca1 != cb1) return 0;
        if (ca1 == nul) return 1;
    }
}

// Shared helper for 0x01c634f0 & 0x01c63ed0: find headgear/acc transform table entry
static uint32_t t46_npc_find_attach_prm(Cpu *c, uint32_t x19, uint32_t sp_va,
                                        uint32_t kind_off, uint32_t idx_off,
                                        uint32_t ss_off, uint32_t match_off,
                                        uint64_t lr_1c70, uint64_t lr_e690_1,
                                        uint64_t lr_e690_2, uint64_t lr_vt) {
    uint8_t *m = c->mem;
    m_st32(m, sp_va + idx_off, 0u);
    c->x[0] = (uint64_t)(sp_va + idx_off);
    c->x[1] = (uint64_t)(sp_va + kind_off);
    t46_call(c, 0x017f1c70ull, lr_1c70);
    if ((c->x[0] & 1ull) == 0ull) return 0u;

    int32_t w22 = (int32_t)m_ld32(m, sp_va + idx_off);
    uint64_t key_str;
    if ((uint32_t)w22 > 0x13u) {
        key_str = 0x039b9d8full;
    } else {
        t46_call(c, 0x017de690ull, lr_e690_1);
        key_str = m_ld64(m, (uint32_t)((int64_t)c->x[0] + (int64_t)w22 * 8ll));
    }

    m_st32(m, sp_va + match_off, 0u);
    m_st64(m, sp_va + ss_off, m_ld64(m, 0x042d0668u) + 0x10ull);
    m_st64(m, sp_va + ss_off + 8u, key_str);

    uint8_t nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
    int32_t found_idx = -1;
    for (uint32_t k = 0u; k < 0x14u; ++k) {
        t46_call(c, 0x017de690ull, lr_e690_2);
        uint32_t cand = m_ldp32(m, (uint32_t)c->x[0] + k * 8u);

        c->x[0] = (uint64_t)(sp_va + ss_off);
        t46_call(c, m_ld64(m, m_ldp32(m, sp_va + ss_off) + 0x18u), lr_vt);
        uint32_t target = m_ldp32(m, sp_va + ss_off + 8u);

        int eq = (cand == target);
        if (!eq) {
            for (uint32_t j = 0u; ; j += 3u) {
                uint8_t a0 = m_ld8(m, cand + j), b0 = m_ld8(m, target + j);
                if (a0 != b0) break;
                if (a0 == nul) { eq = 1; break; }
                uint8_t a1 = m_ld8(m, cand + j + 1u), b1 = m_ld8(m, target + j + 1u);
                if (a1 != b1) break;
                if (a1 == nul) { eq = 1; break; }
                uint8_t a2 = m_ld8(m, cand + j + 2u), b2 = m_ld8(m, target + j + 2u);
                if (a2 != b2) break;
                if (a2 == nul) { eq = 1; break; }
                if (j + 3u > 0x80000u) break;
            }
        }
        if (eq) {
            m_st32(m, sp_va + match_off, k);
            found_idx = (int32_t)k;
            break;
        }
    }

    if (found_idx <= 0) return 0u;
    uint32_t cnt = m_ld32(m, x19 + 0x1018u);
    if (cnt <= (uint32_t)found_idx) return 0u;
    return m_ldp32(m, m_ldp32(m, x19 + 0x1020u) + (uint32_t)found_idx * 8u);
}

// Shared helper for 0x01c634f0 & 0x01c63ed0: write Euler or 90-deg const 3x4 matrix + scale into comp
static void t46_npc_write_attach_mtx(Cpu *c, uint32_t comp_va, uint32_t prm_va, uint32_t is_flag,
                                     const uint64_t lrs[9]) {
    uint8_t *m = c->mem;
    uint32_t def_s = m_ldp32(m, 0x042d17a8u);
    uint32_t sc0 = m_ld32(m, def_s + 0u);
    uint32_t sc1 = m_ld32(m, def_s + 4u);
    uint32_t sc2 = m_ld32(m, def_s + 8u);

    uint32_t q2[4], q1[4], q0[4];
    if ((is_flag & 1u) != 0u) {
        uint32_t zv = m_ldp32(m, 0x042d06b0u);
        uint32_t s2 = m_ld32(m, 0x039d5d04u); // -4.3711388e-8f
        uint32_t s1 = m_ld32(m, 0x039d5c8cu); // -0.0f
        uint32_t s0 = 0x3f800000u;            // 1.0f
        uint32_t s3 = m_ld32(m, 0x039d5f44u); // +4.3711388e-8f
        q2[0] = s2; q2[1] = s0; q2[2] = s3;                    q2[3] = m_ld32(m, zv + 0u);
        q1[0] = s1; q1[1] = s2; q1[2] = s0;                    q1[3] = m_ld32(m, zv + 4u);
        q0[0] = s0; q0[1] = s3; q0[2] = m_ld32(m, 0x039d6288u); q0[3] = m_ld32(m, zv + 8u);
    } else {
        c->x[0] = (uint64_t)(prm_va + 0xa0u);
        t46_call(c, m_ld64(m, m_ldp32(m, prm_va + 0xa0u) + 0xf0u), lrs[0]);
        uint32_t pos_va = (uint32_t)c->x[0];

        c->x[0] = (uint64_t)(prm_va + 0x68u);
        t46_call(c, m_ld64(m, m_ldp32(m, prm_va + 0x68u) + 0xf0u), lrs[1]);
        uint32_t rot_va = (uint32_t)c->x[0];

        c->x[0] = (uint64_t)(prm_va + 0x30u);
        t46_call(c, m_ld64(m, m_ldp32(m, prm_va + 0x30u) + 0xf0u), lrs[2]);
        uint32_t scl_va = (uint32_t)c->x[0];
        sc0 = m_ld32(m, scl_va + 0u);
        sc1 = m_ld32(m, scl_va + 4u);
        sc2 = m_ld32(m, scl_va + 8u);

        v_setf32_zero_hi(c, 0u, m_ldf32(m, rot_va + 0u));
        t46_call(c, 0x0320e580ull, lrs[3]);
        float s8 = v_get_f32(c, 0u);

        v_setf32_zero_hi(c, 0u, m_ldf32(m, rot_va + 4u));
        t46_call(c, 0x0320e580ull, lrs[4]);
        float s9 = v_get_f32(c, 0u);

        v_setf32_zero_hi(c, 0u, m_ldf32(m, rot_va + 8u));
        t46_call(c, 0x0320e580ull, lrs[5]);
        float s10 = v_get_f32(c, 0u);

        v_setf32_zero_hi(c, 0u, m_ldf32(m, rot_va + 0u));
        t46_call(c, 0x0320e590ull, lrs[6]);
        float s11 = v_get_f32(c, 0u);

        v_setf32_zero_hi(c, 0u, m_ldf32(m, rot_va + 4u));
        t46_call(c, 0x0320e590ull, lrs[7]);
        float s12 = v_get_f32(c, 0u);

        v_setf32_zero_hi(c, 0u, m_ldf32(m, rot_va + 8u));
        t46_call(c, 0x0320e590ull, lrs[8]);
        float cz = v_get_f32(c, 0u);

        float s4 = s8 * s9;
        float s5 = s10 * s11;
        float s7 = s8 * s10;
        float s3 = s11 * cz;

        q2[0] = f32_to_u32(s12 * cz);
        q2[1] = f32_to_u32(s4 * cz - s5);
        q2[2] = f32_to_u32(s7 + s9 * s3);
        q2[3] = m_ld32(m, pos_va + 0u);

        q1[0] = f32_to_u32(s10 * s12);
        q1[1] = f32_to_u32(s4 * s10 + s3);
        q1[2] = f32_to_u32(s9 * s5 - s8 * cz);
        q1[3] = m_ld32(m, pos_va + 4u);

        q0[0] = f32_to_u32(arm_fneg_f32(s9));
        q0[1] = f32_to_u32(s8 * s12);
        q0[2] = f32_to_u32(s11 * s12);
        q0[3] = m_ld32(m, pos_va + 8u);
    }

    for (uint32_t i = 0u; i < 4u; ++i) {
        m_st32(m, comp_va + 0x344u + i * 4u, q2[i]);
        m_st32(m, comp_va + 0x354u + i * 4u, q1[i]);
        m_st32(m, comp_va + 0x364u + i * 4u, q0[i]);
    }
    m_st32(m, comp_va + 0x3a4u, sc0);
    m_st32(m, comp_va + 0x3a8u, sc1);
    m_st32(m, comp_va + 0x3acu, sc2);
}

// G4.6: 0x01c634f0 (600i, COLD): NpcModel::applyHeadgearEquip
ACNH_HOT void hle_game_01c634f0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0xf0ull);
    c->sp = (uint64_t)sp_va;

    if ((int16_t)m_ld16(m, x20) == -2) {
        uint32_t sub = x19 + 0x8b8u;
        c->x[0] = (uint64_t)sub;
        c->x[1] = 2ull;
        c->x[2] = 1ull;
        t46_call_ext(c, hle_game_017599f0, 0x017599f0ull, 0x01c63540ull);

        c->x[0] = (uint64_t)sub;
        c->x[1] = 3ull;
        t46_call(c, 0x017599a0ull, 0x01c6354cull);
        uint64_t pk = c->x[0];
        if ((pk & 0xffff0000ull) != 0xffff0000ull && (pk & 0xffffull) != 0xffffull) {
            c->x[0] = (uint64_t)sub;
            c->x[1] = 3ull;
            c->x[2] = 1ull;
            c->sp = saved_sp;
            t46_tailcall_ext(c, hle_game_017599f0, 0x017599f0ull);
            return;
        }
        c->sp = saved_sp;
        return;
    }

    c->x[0] = (uint64_t)(sp_va + 0x58u);
    c->x[1] = (uint64_t)x20;
    t46_call_ext(c, hle_game_01a9c290, 0x01a9c290ull, 0x01c635acull);

    c->x[0] = (uint64_t)(sp_va + 0x58u);
    c->x[1] = 0x6aull;
    t46_call(c, 0x01a9cb60ull, 0x01c635b8ull);
    uint32_t w21 = (uint32_t)c->x[0];

    int species_hit = 0; // 1 = Sza, 2 = Dod
    if (m_ld32(m, x19 + 0x4988u) == 1u) {
        m_st64(m, sp_va + 0x30u, m_ld64(m, 0x042d0670u) + 0x10ull);
        m_st64(m, sp_va + 0x38u, (uint64_t)(sp_va + 0x44u));
        m_st32(m, sp_va + 0x40u, 0x10u);
        c->x[0] = (uint64_t)(sp_va + 0x30u);
        t46_call(c, 0x02990780ull, 0x01c635f4ull);

        uint8_t nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
        m_st8(m, m_ldp32(m, sp_va + 0x38u), nul);
        m_st64(m, sp_va + 0x30u, m_ld64(m, 0x042d11a0u) + 0x10ull);
        c->x[0] = (uint64_t)(sp_va + 0x30u);
        c->x[1] = (uint64_t)(x19 + 0x4948u);
        t46_call(c, 0x01d35270ull, 0x01c63628ull);

        c->x[0] = (uint64_t)(sp_va + 0x30u);
        t46_call(c, 0x029956d0ull, 0x01c63630ull);

        uint64_t vt_ss = m_ld64(m, 0x042d0668u) + 0x10ull;
        m_st64(m, sp_va + 0x20u, vt_ss);
        m_st64(m, sp_va + 0x28u, 0x0397bdd0ull); // "Sza"
        if (t46_ss_equal_pair(c, sp_va + 0x30u, sp_va + 0x20u, nul,
                              0x01c63658ull, 0x01c63668ull, 0x01c6367cull)) {
            species_hit = 1;
        } else {
            m_st64(m, sp_va + 0x20u, vt_ss);
            m_st64(m, sp_va + 0x28u, 0x0399805dull); // "Dod"
            if (t46_ss_equal_pair(c, sp_va + 0x30u, sp_va + 0x20u, nul,
                                  0x01c63710ull, 0x01c63720ull, 0x01c63734ull)) {
                species_hit = 2;
            }
        }
    }

    if (species_hit == 1 || species_hit == 2) {
        c->x[0] = (uint64_t)(sp_va + 0x58u);
        t46_call(c, (species_hit == 1) ? 0x01aa1a70ull : 0x01aa1c00ull,
                 (species_hit == 1) ? 0x01c637c4ull : 0x01c637d0ull);
        c->x[2] = (~c->x[0]) & 1ull;
        c->x[0] = (uint64_t)(x19 + 0x8b8u);
        c->x[1] = 2ull;
        t46_call_ext(c, hle_game_017599f0, 0x017599f0ull, 0x01c637e4ull);
    } else {
        c->x[0] = (uint64_t)x20;
        t46_call_ext(c, hle_game_01f58d00, 0x01f58d00ull, 0x01c637a8ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)(x19 + 0x8b8u);
            c->x[1] = 2ull;
            c->x[2] = 0ull;
            t46_call_ext(c, hle_game_017599f0, 0x017599f0ull, 0x01c637e4ull);
        }
    }

    c->x[0] = (uint64_t)(sp_va + 0x58u);
    t46_call(c, 0x01aa1910ull, 0x01c637ecull);
    m_st32(m, sp_va + 0x18u, (uint32_t)c->x[0]);

    uint32_t x22 = t46_npc_find_attach_prm(c, x19, sp_va, 0x18u, 0x10u, 0x30u, 0x20u,
                                           0x01c63800ull, 0x01c63820ull,
                                           0x01c6386cull, 0x01c63880ull);

    m_st32(m, sp_va + 8u, 0u);
    uint32_t p4a78 = m_ldp32(m, x19 + 0x4a78u);
    uint32_t slot_id = m_ld32(m, p4a78 + ((m_ld32(m, p4a78 + 0x10u) & 1u) << 5) + 0x28u);
    m_st32(m, sp_va + 8u, slot_id);
    if (slot_id != 0u) {
        c->x[0] = (uint64_t)(sp_va + 0x30u);
        c->x[1] = (uint64_t)(sp_va + 8u);
        c->x[2] = 0ull;
        t46_call(c, 0x0103fd00ull, 0x01c63960ull);

        uint32_t obj = m_ldp32(m, sp_va + 0x30u);
        if (obj != 0u) {
            t46_init_rtti_guard(c, m_ldp32(m, 0x042f9100u), m_ldp32(m, 0x042f9108u),
                                m_ld64(m, 0x042e8f60u) + 0x10ull, 0x01c63db4ull, 0x01c63ddcull);
            c->x[0] = (uint64_t)obj;
            c->x[1] = m_ld64(m, 0x042f9108u);
            t46_call(c, m_ld64(m, m_ldp32(m, obj) + 0x20u), 0x01c63990ull);
            if ((c->x[0] & 1ull) == 0ull) m_st8(m, sp_va + 0x39u, 0u);

            uint32_t obj2 = m_ldp32(m, sp_va + 0x30u);
            if (obj2 != 0u && m_ld8(m, sp_va + 0x38u) != 0u && m_ld8(m, sp_va + 0x39u) != 0u) {
                uint32_t c68 = m_ldp32(m, obj2 + 0x68u);
                uint32_t x24 = 0u;
                if (c68 != 0u) {
                    t46_init_rtti_guard(c, m_ldp32(m, 0x042d17c0u), m_ldp32(m, 0x042d17c8u),
                                        m_ld64(m, 0x042d15e8u) + 0x10ull, 0x01c63decull, 0x01c63e14ull);
                    c->x[0] = (uint64_t)c68;
                    c->x[1] = m_ld64(m, 0x042d17c8u);
                    t46_call(c, m_ld64(m, m_ldp32(m, c68) + 0x10u), 0x01c639e0ull);
                    if ((c->x[0] & 1ull) != 0ull) x24 = c68;
                    obj2 = m_ldp32(m, sp_va + 0x30u);
                }
                uint32_t c60 = m_ldp32(m, obj2 + 0x60u);
                if (c60 != 0u) {
                    t46_init_rtti_guard(c, m_ldp32(m, 0x042d16b0u), m_ldp32(m, 0x042d16b8u),
                                        m_ld64(m, 0x042d15f0u) + 0x10ull, 0x01c63e24ull, 0x01c63e4cull);
                    c->x[0] = (uint64_t)c60;
                    c->x[1] = m_ld64(m, 0x042d16b8u);
                    t46_call(c, m_ld64(m, m_ldp32(m, c60) + 0x10u), 0x01c63be0ull);
                }
                if (x24 != 0u && (x22 != 0u || (w21 & 1u) != 0u)) {
                    static const uint64_t k_mlrs[9] = {
                        0x01c63c74ull, 0x01c63c88ull, 0x01c63c9cull,
                        0x01c63cacull, 0x01c63cb8ull, 0x01c63cc4ull,
                        0x01c63cd0ull, 0x01c63cdcull, 0x01c63ce8ull
                    };
                    t46_npc_write_attach_mtx(c, x24, x22, w21, k_mlrs);
                }
                if (m_ld8(m, m_ldp32(m, x19 + 0x48u) + 0x224u) == 1u) {
                    c->x[0] = m_ld64(m, x19 + 0x4a78u);
                    c->x[1] = 1ull;
                    t46_call(c, 0x017d8140ull, 0x01c63da0ull);
                }
            }
        }
        c->x[0] = (uint64_t)(sp_va + 0x30u);
        t46_call_ext(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x01c63a04ull);
    }

    uint32_t sub = x19 + 0x8b8u;
    c->x[0] = (uint64_t)sub;
    c->x[1] = 3ull;
    t46_call(c, 0x017599a0ull, 0x01c63a14ull);
    uint64_t pk3 = c->x[0];
    if ((pk3 & 0xffff0000ull) == 0xffff0000ull || (pk3 & 0xffffull) == 0xffffull) {
        c->sp = saved_sp;
        return;
    }

    c->x[0] = (uint64_t)(sp_va + 0x30u);
    c->x[1] = (uint64_t)x20;
    t46_call_ext(c, hle_game_01a9c290, 0x01a9c290ull, 0x01c63a3cull);

    c->x[0] = (uint64_t)(sp_va + 0x30u);
    t46_call(c, 0x01aa1910ull, 0x01c63a44ull);

    m_st32(m, sp_va + 4u, 0u);
    if (x22 != 0u) {
        c->x[0] = (uint64_t)(x22 + 0xd8u);
        t46_call(c, m_ld64(m, m_ldp32(m, x22 + 0xd8u) + 0xf0u), 0x01c63a5cull);
        m_st32(m, sp_va + 4u, m_ld32(m, (uint32_t)c->x[0]));
    }
    uint32_t ear_mode = m_ld32(m, sp_va + 4u);
    uint32_t ear_vis  = (ear_mode != 2u && ear_mode != 3u) ? 1u : 0u;
    uint32_t havok_en = (ear_mode == 0u || ear_mode == 2u) ? 1u : 0u;

    c->x[0] = (uint64_t)sub;
    c->x[1] = 3ull;
    c->x[2] = (uint64_t)ear_vis;
    t46_call_ext(c, hle_game_017599f0, 0x017599f0ull, 0x01c63a9cull);

    uint32_t p48 = m_ldp32(m, x19 + 0x48u);
    uint32_t head = p48 + 0xa8u;
    uint32_t link = m_ldp32(m, p48 + 0xb0u);
    if (link != head) {
        int64_t off_bc = (int64_t)(int32_t)m_ld32(m, p48 + 0xbcu);
        uint32_t end_comp = (uint32_t)((int64_t)head - off_bc);
        uint32_t comp = (uint32_t)((int64_t)link - off_bc);
        uint32_t g_48 = m_ldp32(m, 0x042d1a48u);
        uint32_t g_50 = m_ldp32(m, 0x042d1a50u);
        uint64_t vt_e758 = m_ld64(m, 0x042d15f0u) + 0x10ull;

        for (;;) {
            t46_init_rtti_guard(c, g_48, g_50, vt_e758, 0x01c63b20ull, 0x01c63b30ull);
            c->x[0] = (uint64_t)comp;
            c->x[1] = (uint64_t)g_50;
            t46_call(c, m_ld64(m, m_ldp32(m, comp) + 0x10u), 0x01c63af8ull);
            if (comp != 0u && (c->x[0] & 1ull) != 0ull) {
                uint64_t vt_ss = m_ld64(m, 0x042d0668u) + 0x10ull;
                m_st64(m, sp_va + 0x20u, vt_ss);
                m_st64(m, sp_va + 0x28u, 0x039d1641ull); // "Havok_Ear_L"
                c->x[0] = (uint64_t)comp;
                c->x[1] = (uint64_t)(sp_va + 0x20u);
                c->x[2] = (uint64_t)havok_en;
                t46_call(c, 0x01031650ull, 0x01c63b5cull);

                m_st64(m, sp_va + 0x20u, vt_ss);
                m_st64(m, sp_va + 0x28u, 0x039424ffull); // "Havok_Ear_R"
                c->x[0] = (uint64_t)comp;
                c->x[1] = (uint64_t)(sp_va + 0x20u);
                c->x[2] = (uint64_t)havok_en;
                t46_call(c, 0x01031650ull, 0x01c63b78ull);
                break;
            }
            uint32_t nxt = m_ldp32(m, (uint32_t)((int64_t)comp + off_bc) + 8u);
            comp = (uint32_t)((int64_t)nxt - off_bc);
            if (comp == end_comp) break;
        }
    }

    c->sp = saved_sp;
}

// G4.7: 0x01c63ed0 (335i, COLD): NpcModel::applyAccessoryEquip
ACNH_HOT void hle_game_01c63ed0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x1  = (uint32_t)c->x[1];
    if ((int16_t)m_ld16(m, x1) == -2) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0xc0ull);
    c->sp = (uint64_t)sp_va;

    c->x[0] = (uint64_t)(sp_va + 0x28u);
    c->x[1] = (uint64_t)x1;
    t46_call_ext(c, hle_game_01a9c290, 0x01a9c290ull, 0x01c63f10ull);

    c->x[0] = (uint64_t)(sp_va + 0x28u);
    c->x[1] = 0x6aull;
    t46_call(c, 0x01a9cb60ull, 0x01c63f1cull);
    uint32_t w20 = (uint32_t)c->x[0];

    c->x[0] = (uint64_t)(sp_va + 0x28u);
    t46_call(c, 0x01aa1910ull, 0x01c63f28ull);
    m_st32(m, sp_va + 0x20u, (uint32_t)c->x[0]);

    uint32_t x21 = t46_npc_find_attach_prm(c, x19, sp_va, 0x20u, 0x18u, 8u, 0x48u,
                                           0x01c63f3cull, 0x01c63f5cull,
                                           0x01c63fa0ull, 0x01c63fb4ull);

    m_st32(m, sp_va + 0x48u, 0u);
    uint32_t p4a80 = m_ldp32(m, x19 + 0x4a80u);
    uint32_t slot_id = m_ld32(m, p4a80 + ((m_ld32(m, p4a80 + 0x10u) & 1u) << 5) + 0x28u);
    m_st32(m, sp_va + 0x48u, slot_id);
    if (slot_id != 0u) {
        c->x[0] = (uint64_t)(sp_va + 8u);
        c->x[1] = (uint64_t)(sp_va + 0x48u);
        c->x[2] = 0ull;
        t46_call(c, 0x0103fd00ull, 0x01c64094ull);

        uint32_t obj = m_ldp32(m, sp_va + 8u);
        if (obj != 0u) {
            t46_init_rtti_guard(c, m_ldp32(m, 0x042f9110u), m_ldp32(m, 0x042f9118u),
                                m_ld64(m, 0x042e8f60u) + 0x10ull, 0x01c64370ull, 0x01c64398ull);
            c->x[0] = (uint64_t)obj;
            c->x[1] = m_ld64(m, 0x042f9118u);
            t46_call(c, m_ld64(m, m_ldp32(m, obj) + 0x20u), 0x01c640c4ull);
            if ((c->x[0] & 1ull) == 0ull) m_st8(m, sp_va + 0x11u, 0u);

            uint32_t obj2 = m_ldp32(m, sp_va + 8u);
            if (obj2 != 0u && m_ld8(m, sp_va + 0x10u) != 0u && m_ld8(m, sp_va + 0x11u) != 0u) {
                uint32_t c68 = m_ldp32(m, obj2 + 0x68u);
                uint32_t x23 = 0u;
                if (c68 != 0u) {
                    t46_init_rtti_guard(c, m_ldp32(m, 0x042d17c0u), m_ldp32(m, 0x042d17c8u),
                                        m_ld64(m, 0x042d15e8u) + 0x10ull, 0x01c643a8ull, 0x01c643d0ull);
                    c->x[0] = (uint64_t)c68;
                    c->x[1] = m_ld64(m, 0x042d17c8u);
                    t46_call(c, m_ld64(m, m_ldp32(m, c68) + 0x10u), 0x01c64114ull);
                    if ((c->x[0] & 1ull) != 0ull) x23 = c68;
                    obj2 = m_ldp32(m, sp_va + 8u);
                }
                uint32_t c60 = m_ldp32(m, obj2 + 0x60u);
                if (c60 != 0u) {
                    t46_init_rtti_guard(c, m_ldp32(m, 0x042d16b0u), m_ldp32(m, 0x042d16b8u),
                                        m_ld64(m, 0x042d15f0u) + 0x10ull, 0x01c643e0ull, 0x01c64408ull);
                    c->x[0] = (uint64_t)c60;
                    c->x[1] = m_ld64(m, 0x042d16b8u);
                    t46_call(c, m_ld64(m, m_ldp32(m, c60) + 0x10u), 0x01c64160ull);
                }
                if (x23 != 0u && (x21 != 0u || (w20 & 1u) != 0u)) {
                    static const uint64_t k_mlrs[9] = {
                        0x01c64228ull, 0x01c6423cull, 0x01c64250ull,
                        0x01c64260ull, 0x01c6426cull, 0x01c64278ull,
                        0x01c64284ull, 0x01c64290ull, 0x01c6429cull
                    };
                    t46_npc_write_attach_mtx(c, x23, x21, w20, k_mlrs);
                    uint32_t sub = x19 + 0x8b8u;
                    c->x[0] = (uint64_t)sub;
                    c->x[1] = 0ull;
                    c->x[2] = 0ull;
                    t46_call_ext(c, hle_game_017599f0, 0x017599f0ull, 0x01c6434cull);
                    c->x[0] = (uint64_t)sub;
                    c->x[1] = 1ull;
                    c->x[2] = 0ull;
                    t46_call_ext(c, hle_game_017599f0, 0x017599f0ull, 0x01c6435cull);
                }
            }
        }
        c->x[0] = (uint64_t)(sp_va + 8u);
        t46_call_ext(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x01c641ecull);
    }

    c->sp = saved_sp;
}

// G4.8: 0x017cfaf0 (55i, COLD): Model::readByamlBoneScale
ACNH_HOT void hle_game_017cfaf0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sp_va;

    t46_call(c, m_ld64(m, m_ldp32(m, x0) + 0x540u), 0x017cfb14ull);
    if (c->x[0] == 0ull) { c->x[0] = 0ull; c->sp = saved_sp; return; }

    c->x[1] = c->x[0];
    c->x[0] = (uint64_t)(sp_va + 0x20u);
    t46_call(c, 0x02b7b9a0ull, 0x017cfb24ull);

    c->x[0] = (uint64_t)(sp_va + 0x20u);
    t46_call(c, 0x02b7ba10ull, 0x017cfb2cull);
    if ((c->x[0] & 1ull) == 0ull) { c->x[0] = 0ull; c->sp = saved_sp; return; }

    c->x[0] = (uint64_t)(sp_va + 0x10u);
    t46_call(c, 0x02b7b990ull, 0x017cfb38ull);

    c->x[0] = (uint64_t)x20;
    t46_call(c, m_ld64(m, m_ldp32(m, x20) + 0x18u), 0x017cfb48ull);

    c->x[0] = (uint64_t)(sp_va + 0x20u);
    c->x[1] = (uint64_t)(sp_va + 0x10u);
    c->x[2] = m_ld64(m, x20 + 8u);
    t46_call(c, 0x02b7bf60ull, 0x017cfb58ull);
    if ((c->x[0] & 1ull) == 0ull) { c->x[0] = 0ull; c->sp = saved_sp; return; }

    c->x[0] = (uint64_t)sp_va;
    t46_call(c, 0x02b7b990ull, 0x017cfb64ull);

    c->x[0] = (uint64_t)(sp_va + 0x10u);
    c->x[1] = (uint64_t)sp_va;
    c->x[2] = 0x039253cfull; // "scale"
    t46_call(c, 0x02b7bf60ull, 0x017cfb78ull);
    if ((c->x[0] & 1ull) == 0ull) { c->x[0] = 0ull; c->sp = saved_sp; return; }

    c->x[0] = (uint64_t)sp_va; c->x[1] = (uint64_t)(x19 + 0u); c->x[2] = 0ull;
    t46_call(c, 0x02b7c6e0ull, 0x017cfb8cull);
    c->x[0] = (uint64_t)sp_va; c->x[1] = (uint64_t)(x19 + 4u); c->x[2] = 1ull;
    t46_call(c, 0x02b7c6e0ull, 0x017cfba0ull);
    c->x[0] = (uint64_t)sp_va; c->x[1] = (uint64_t)(x19 + 8u); c->x[2] = 2ull;
    t46_call(c, 0x02b7c6e0ull, 0x017cfbb0ull);

    c->x[0] = 1ull;
    c->sp = saved_sp;
}

// G4.9: 0x01759730 (54i, COLD): ModelMatCache::bindParamSlot
ACNH_HOT void hle_game_01759730(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t w19 = (uint32_t)c->x[1];
    uint64_t x2  = c->x[2];
    uint64_t x21 = c->x[3];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x30ull);
    c->sp = (uint64_t)sp_va;

    if (m_ld64(m, x20 + 0x20u) == 0ull) {
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }
    uint64_t mdl = m_ld64(m, x20);
    if (mdl == 0ull) {
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }

    c->x[0] = mdl;
    c->x[1] = x2;
    t46_call_ext(c, hle_game_02ab6da0, 0x02ab6da0ull, 0x01759764ull);
    uint32_t mh = (uint32_t)c->x[0];
    m_st32(m, sp_va + 8u, mh);
    if ((mh & 0xffffu) == 0xffffu || mh > 0xfffeffffu) {
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }

    c->x[0] = m_ld64(m, x20);
    c->x[1] = (uint64_t)(sp_va + 8u);
    c->x[2] = x21;
    t46_call_ext(c, hle_game_02ab6e20, 0x02ab6e20ull, 0x01759790ull);
    uint64_t res = c->x[0];

    uint32_t cap = m_ld32(m, x20 + 0x18u);
    uint32_t arr = m_ldp32(m, x20 + 0x20u);
    uint32_t dst = (cap > w19)
                       ? (uint32_t)((int64_t)arr + (int64_t)(int32_t)w19 * 8ll)
                       : arr;
    m_st64(m, dst, res);

    cap = m_ld32(m, x20 + 0x18u);
    arr = m_ldp32(m, x20 + 0x20u);
    dst = (cap > w19)
              ? (uint32_t)((int64_t)arr + (int64_t)(int32_t)w19 * 8ll)
              : arr;

    if ((int16_t)m_ld16(m, dst + 0u) == -1 ||
        (int16_t)m_ld16(m, dst + 2u) == -1 ||
        (int16_t)m_ld16(m, dst + 4u) == -1) {
        c->x[0] = 0ull;
    } else {
        c->x[0] = 1ull;
    }

    c->sp = saved_sp;
}

// G4.10: 0x02ab6310 (35i, HOT): gsys::Model::setScene
ACNH_HOT void hle_game_02ab6310(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t x20 = c->x[1];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    uint64_t old = m_ld64(m, x19 + 0x70u);
    if (old != 0ull && old != x20) {
        c->x[0] = old;
        c->x[1] = (uint64_t)x19;
        t46_call(c, 0x02aeecb0ull, 0x02ab6340ull);
    }
    m_st64(m, x19 + 0x70u, x20);

    if (x20 != 0ull) {
        c->x[0] = x20;
        c->x[1] = (uint64_t)x19;
        t46_call(c, 0x02aeec10ull, 0x02ab6354ull);

        uint32_t w8 = (uint32_t)m_ld16(m, x19 + 0x284u);
        uint32_t w9 = m_ld32(m, x19 + 0x20u);
        uint32_t cnt = (w9 < w8) ? w9 : w8;
        if (cnt != 0u) {
            uint32_t ptr = m_ldp32(m, x19 + 0x28u);
            for (uint32_t i = 0u; i < cnt; ++i) {
                uint32_t obj = m_ldp32(m, ptr);
                ptr += 0x38u;
                c->x[0] = (uint64_t)obj;
                c->x[1] = m_ld64(m, x19 + 0x70u);
                t46_call(c, m_ld64(m, m_ldp32(m, obj) + 0x268u), 0x02ab6384ull);
            }
        }
    }

    c->sp = saved_sp;
}

// G4.11: 0x02ab6da0 (31i, HOT): gsys::Model::searchMaterial
ACNH_HOT void hle_game_02ab6da0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint64_t x19 = c->x[1];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    int32_t n = (int32_t)m_ld32(m, x0 + 0x30u);
    if (n != 0) {
        uint32_t arr = m_ldp32(m, x0 + 0x38u);
        uint32_t i = 0u;
        uint64_t rem = ((uint64_t)(int64_t)n) << 3;
        do {
            uint32_t obj = m_ldp32(m, m_ldp32(m, arr + i * 8u));
            c->x[0] = (uint64_t)obj;
            c->x[1] = x19;
            t46_call(c, m_ld64(m, m_ldp32(m, obj) + 0xc0u), 0x02ab6de0ull);
            uint32_t r = (uint32_t)c->x[0];
            if (r != 0xffffffffu) {
                c->x[0] = (uint64_t)((r << 16) | (i & 0xffffu));
                c->sp = saved_sp;
                return;
            }
            i += 1u;
            rem -= 8ull;
        } while (rem != 0ull);
    }

    c->x[0] = 0xffffffffull;
    c->sp = saved_sp;
}

// G4.12: 0x02665500 (13i, HOT): ModelPartArray::dispatchSlot30
ACNH_HOT void hle_game_02665500(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t w2 = (uint32_t)c->x[2];
    if (m_ld32(m, x0 + 0x48u) <= w2) return;

    uint32_t base = x0 + 8u;
    uint32_t slot = (w2 < 4u)
                        ? (uint32_t)((int64_t)base + (int64_t)(int32_t)w2 * 8ll)
                        : base;
    uint64_t obj = m_ld64(m, slot);
    c->x[0] = obj;
    if (obj == 0ull) return;

    uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x30u);
    c->x[2] = fn;
    t46_tailcall(c, fn);
}

// ============================================================================
// Registration Table (64 entries — Wave K Engineer 5)
// ============================================================================

// Wave L W2.3: 0x017c5740 (219L hot_0_t0_003.c, 0 vcalls): PlayerMove::queryWallContactNormal
ACNH_HOT void hle_game_017c5740(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x0_pl = (uint32_t)c->x[0];
    uint32_t x19   = (uint32_t)c->x[1];

    m_st64(m, x19 + 0x10u, 0x3f80000000000000ull);
    m_st64(m, x19 + 0x00u, 0ull);
    m_st64(m, x19 + 0x08u, 0x000000003f800000ull);

    uint32_t col = m_ldp32(m, x0_pl + 0xa0u);
    if (col == 0u) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t cnt = m_ld32(m, col + 0x2ef4u);
    if (cnt == 0u) {
        c->x[0] = 0ull;
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0xc0ull);
    c->sp = (uint64_t)sp;

    m_st32(m, x19 + 0x18u, cnt);
    uint32_t g_6180   = m_ldp32(m, 0x042d6180u);
    uint32_t base_arr = col + 0x2ef8u;
    float    thr_30   = m_ldf32(m, 0x039d6030u);

    float    s8  = 0.0f;
    float    s10 = 0.0f, s13 = 0.0f;
    float    s11 = 0.0f, s12 = 0.0f;
    float    s15 = 0.0f, s14 = 0.0f;
    uint32_t w21 = 0u;

    for (uint32_t idx = 0u; idx != cnt; ++idx) {
        uint32_t elem = (idx < 0x40u) ? (base_arr + idx * 0x80u) : base_arr;

        uint32_t nx_u = m_ld32(m, elem + 0x38u);
        uint32_t nz_u = m_ld32(m, elem + 0x40u);
        m_st32(m, sp + 0x10u, nx_u);
        m_st32(m, sp + 0x14u, 0u);
        m_st32(m, sp + 0x18u, nz_u);

        float nx   = u32_to_f32(nx_u);
        float nz   = u32_to_f32(nz_u);
        float len2 = ((nx * nx) + 0.0f) + (nz * nz);
        float len  = t46_fsqrt_checked(c, len2, 0x017c5938ull);
        if (len > 0.0f) {
            float inv = 1.0f / len;
            float sx  = inv * m_ldf32(m, sp + 0x10u);
            float sy  = inv * m_ldf32(m, sp + 0x14u);
            float sz  = inv * m_ldf32(m, sp + 0x18u);
            m_stf32(m, sp + 0x10u, sx);
            m_stf32(m, sp + 0x14u, sy);
            m_stf32(m, sp + 0x18u, sz);
        }

        c->x[0] = (uint64_t)(sp + 0x10u);
        c->x[8] = (uint64_t)(sp + 0x08u);
        t46_call(c, 0x0101d530ull, 0x017c5850ull);

        uint64_t ref_ang = m_ld64(m, x19 + 0x28u);
        if (ref_ang != 0ull) {
            uint32_t ang_sum = m_ld32(m, g_6180) + m_ld32(m, sp + 0x08u);
            m_st32(m, sp, ang_sum);
            c->x[0] = (uint64_t)sp;
            c->x[1] = ref_ang;
            t46_call(c, 0x0101d760ull, 0x017c5870ull);
            if (v_get_f32(c, 0u) > thr_30) {
                continue;
            }
        }

        uint32_t mask = m_ld32(m, x19 + 0x20u);
        int accept = 0;
        if ((mask & 2u) != 0u && (m_ld8(m, elem + 0x4cu) & 8u) != 0u) {
            accept = 1;
        } else if ((mask & 4u) != 0u && (m_ld8(m, elem + 0x4du) & 1u) != 0u) {
            accept = 1;
        } else if ((mask & 1u) != 0u) {
            uint32_t fl = m_ld32(m, elem + 0x4cu);
            if ((fl & 0x40u) == 0u && (fl & 0x84u) != 0u) {
                accept = 1;
            }
        }
        if (!accept) {
            continue;
        }

        float vx = m_ldf32(m, sp + 0x10u);
        if (vx < s10) {
            s10 = vx;
        } else if (vx > s13) {
            s13 = vx;
        }

        float vy = m_ldf32(m, sp + 0x14u);
        if (vy < s11) {
            s11 = vy;
        } else if (vy > s12) {
            s12 = vy;
        }

        float vz = m_ldf32(m, sp + 0x18u);
        if (vz < s15) {
            s15 = vz;
        } else if (vz > s14) {
            s14 = vz;
        }

        w21 += 1u;
        uint64_t ref_ang2 = m_ld64(m, x19 + 0x28u);
        if (ref_ang2 != 0ull) {
            c->x[0] = (uint64_t)(sp + 0x08u);
            c->x[1] = ref_ang2;
            t46_call(c, 0x0101d760ull, 0x017c58f8ull);
            float sc = v_get_f32(c, 0u);
            if (sc > s8) {
                s8 = sc;
                m_st32(m, x19 + 0x0cu, m_ld32(m, sp + 0x10u));
                m_st32(m, x19 + 0x10u, m_ld32(m, sp + 0x14u));
                m_st32(m, x19 + 0x14u, m_ld32(m, sp + 0x18u));
            }
        }
    }

    m_st32(m, x19 + 0x1cu, w21);
    if (w21 == 0u) {
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }

    float sum_z = s14 + s15;
    float sum_x = s13 + s10;
    float sum_y = s12 + s11;
    m_stf32(m, x19 + 0x00u, sum_x);
    m_stf32(m, x19 + 0x04u, sum_y);
    m_stf32(m, x19 + 0x08u, sum_z);
    if (sum_z == 0.0f && sum_x == 0.0f) {
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }

    float l2 = (sum_z * sum_z) + ((sum_x * sum_x) + 0.0f);
    m_st32(m, x19 + 0x04u, 0u);
    float len = t46_fsqrt_checked(c, l2, 0x017c5a68ull);
    if (len > 0.0f) {
        float inv = 1.0f / len;
        m_stf32(m, x19 + 0x00u, inv * m_ldf32(m, x19 + 0x00u));
        m_stf32(m, x19 + 0x04u, inv * m_ldf32(m, x19 + 0x04u));
        m_stf32(m, x19 + 0x08u, inv * m_ldf32(m, x19 + 0x08u));
    }
    if (m_ld64(m, x19 + 0x28u) == 0ull) {
        m_st64(m, x19 + 0x0cu, m_ld64(m, x19 + 0x00u));
        m_st32(m, x19 + 0x14u, m_ld32(m, x19 + 0x08u));
    }
    c->x[0] = 1ull;
    c->sp = saved_sp;
}

static const GameHotHleEntry g_game_hot_hle_t46_p1_walk_k_table[] = {
    // Group 1: FieldCol Walking Sibling Queries (6)
    { 0x01178cd0u, hle_game_01178cd0, "game_01178cd0_FieldCol_classifyInternalEdgeNE" },
    { 0x01179310u, hle_game_01179310, "game_01179310_FieldCol_classifyInternalEdgeSW" },
    { 0x01178050u, hle_game_01178050, "game_01178050_FieldCol_classifyInternalEdgeN" },
    { 0x0117abf0u, hle_game_0117abf0, "game_0117abf0_FieldCol_classifyInternalEdgeS" },
    { 0x01174c90u, hle_game_01174c90, "game_01174c90_FieldCol_addEdgeWallWest" },
    { 0x01181dd0u, hle_game_01181dd0, "game_01181dd0_FieldCol_getTileCornerAttr" },

    // Group 2: 0x017c2d00 Bit-6 Probe Callees + Player Walking SM Handlers (16)
    { 0x01a13760u, hle_game_01a13760, "game_01a13760_FieldUnitQuery_ctor" },
    { 0x01a13820u, hle_game_01a13820, "game_01a13820_FieldUnitQuery_dtor" },
    { 0x0163d660u, hle_game_0163d660, "game_0163d660_FieldUnitGrid_isPlaceableOnUnit" },
    { 0x0152bc00u, hle_game_0152bc00, "game_0152bc00_UnitBox_setHalfExtents" },
    { 0x0152c950u, hle_game_0152c950, "game_0152c950_UnitBox_beginIter" },
    { 0x0152c960u, hle_game_0152c960, "game_0152c960_UnitBox_endIter" },
    { 0x0152c970u, hle_game_0152c970, "game_0152c970_UnitBoxIter_next" },
    { 0x0152c9b0u, hle_game_0152c9b0, "game_0152c9b0_UnitBoxIter_getCoord" },
    { 0x0152b3a0u, hle_game_0152b3a0, "game_0152b3a0_UnitCoord_copyCtor" },
    { 0x01186960u, hle_game_01186960, "game_01186960_FieldCol_getUnitBaseHeight" },
    { 0x011869e0u, hle_game_011869e0, "game_011869e0_FieldCol_testCliffWallPair" },
    { 0x01187240u, hle_game_01187240, "game_01187240_FieldCol_testFlag0x100AtUnit" },
    { 0x011875b0u, hle_game_011875b0, "game_011875b0_FieldCol_testSlopeOrBridgePair" },
    { 0x017bcec0u, hle_game_017bcec0, "game_017bcec0_PlayerMove_getGroundHeightWithFurniture" },
    { 0x017c0c50u, hle_game_017c0c50, "game_017c0c50_PlayerMove_calcPhase1WalkStep" },
    { 0x017c0fe0u, hle_game_017c0fe0, "game_017c0fe0_PlayerMove_checkRingFlag0x100" },
    { 0x017c5740u, hle_game_017c5740, "game_017c5740_PlayerMove_queryWallContactNormal" },
    { 0x01da82e0u, hle_game_01da82e0, "game_01da82e0_PlayerMove_updateFootstepAndPush" },
    { 0x01e1ac10u, hle_game_01e1ac10, "game_01e1ac10_PlayerStateMove_exeWalkRun" },
    { 0x01e9b2e0u, hle_game_01e9b2e0, "game_01e9b2e0_PlayerInput_updateStickState" },

    // Group 3A: PlayerBase::calcPhase1 Callees (8)
    { 0x01da5a90u, hle_game_01da5a90, "game_01da5a90_PlayerSlotTable_clearFlags" },
    { 0x01daaad0u, hle_game_01daaad0, "game_01daaad0_PlayerBase_syncAnimFlags" },
    { 0x01daabe0u, hle_game_01daabe0, "game_01daabe0_PlayerBase_updateInputController" },
    { 0x01daadf0u, hle_game_01daadf0, "game_01daadf0_PlayerBase_updateFtrPushSensor" },
    { 0x01dab080u, hle_game_01dab080, "game_01dab080_PlayerBase_updateSwimOrMoveBlend" },
    { 0x01dab4d0u, hle_game_01dab4d0, "game_01dab4d0_PlayerBase_updateToolOrLight" },
    { 0x017f60c0u, hle_game_017f60c0, "game_017f60c0_HumanAction_updateIdleTimer" },
    { 0x017be3e0u, hle_game_017be3e0, "game_017be3e0_HumanBase_updateModelSync" },

    // Group 3B: FieldGridCull::calcPhase1 Walking Callees (3)
    { 0x01618b30u, hle_game_01618b30, "game_01618b30_FieldGridCull_spawnVisiblePutItems" },
    { 0x0161a080u, hle_game_0161a080, "game_0161a080_FieldGridCull_despawnOutOfRangePutItems" },
    { 0x0161a3b0u, hle_game_0161a3b0, "game_0161a3b0_FieldGridCull_cleanupUnmarkedPutItems" },

    // Group 3C: Insect (0x01899e70) 12 Callees (12)
    { 0x0189a7c0u, hle_game_0189a7c0, "game_0189a7c0_InsectMoveHop_setupHopParams" },
    { 0x0189aa50u, hle_game_0189aa50, "game_0189aa50_InsectMoveHop_updateTargetAndSync" },
    { 0x0189ac50u, hle_game_0189ac50, "game_0189ac50_InsectMoveHop_updateRunAwayOrNextTarget" },
    { 0x018857a0u, hle_game_018857a0, "game_018857a0_InsectMoveBase_syncNetMovePacket" },
    { 0x01886ec0u, hle_game_01886ec0, "game_01886ec0_InsectMoveBase_setAnimStateA" },
    { 0x01886ee0u, hle_game_01886ee0, "game_01886ee0_InsectMoveBase_notifySub3d8" },
    { 0x01197f00u, hle_game_01197f00, "game_01197f00_InsectMoveBase_isSpeedNonPositive" },
    { 0x01197f10u, hle_game_01197f10, "game_01197f10_InsectMoveBase_clearSpeed308" },
    { 0x01197f20u, hle_game_01197f20, "game_01197f20_InsectMoveBase_clearAccel318" },
    { 0x018d8c70u, hle_game_018d8c70, "game_018d8c70_InsectMoveBase_getStateId280" },
    { 0x0101caa0u, hle_game_0101caa0, "game_0101caa0_Angle32_approachTarget" },
    { 0x01954e20u, hle_game_01954e20, "game_01954e20_InsectNetSync_isNotActive" },

    // Group 3D: PlayerSub (0x01dbb050) 7 Callees (7)
    { 0x01dbd0f0u, hle_game_01dbd0f0, "game_01dbd0f0_PlayerParts_syncVisibility" },
    { 0x01dbce10u, hle_game_01dbce10, "game_01dbce10_PlayerBodyPart_applyParam" },
    { 0x01dbab30u, hle_game_01dbab30, "game_01dbab30_PlayerParts_updateEquipModels" },
    { 0x01db89c0u, hle_game_01db89c0, "game_01db89c0_PlayerParts_isKimonoWithZoriOrSocks" },
    { 0x0113c440u, hle_game_0113c440, "game_0113c440_Bcsv_readHairStyleInfo" },
    { 0x01064a20u, hle_game_01064a20, "game_01064a20_AsyncModelLoader_calcStep" },
    { 0x017f42f0u, hle_game_017f42f0, "game_017f42f0_HumanEquipPart_applyEquipRequest" },

    // Group 4: Phase-0 9 COLD + 3 HOT Callees (12)
    { 0x017d0be0u, hle_game_017d0be0, "game_017d0be0_HumanModel_initBoneOffsetsAndLegLen" },
    { 0x017d1150u, hle_game_017d1150, "game_017d1150_HumanModel_initFaceAnimAndOwnerRtti" },
    { 0x017d1710u, hle_game_017d1710, "game_017d1710_HumanModel_setupPhase0Model" },
    { 0x01c62200u, hle_game_01c62200, "game_01c62200_NpcModel_updateTopsSkinMask" },
    { 0x01c62830u, hle_game_01c62830, "game_01c62830_NpcModel_updateBottomsSkinMask" },
    { 0x01c634f0u, hle_game_01c634f0, "game_01c634f0_NpcModel_applyHeadgearEquip" },
    { 0x01c63ed0u, hle_game_01c63ed0, "game_01c63ed0_NpcModel_applyAccessoryEquip" },
    { 0x017cfaf0u, hle_game_017cfaf0, "game_017cfaf0_Model_readByamlBoneScale" },
    { 0x01759730u, hle_game_01759730, "game_01759730_ModelMatCache_bindParamSlot" },
    { 0x02ab6310u, hle_game_02ab6310, "game_02ab6310_gsys_Model_setScene" },
    { 0x02ab6da0u, hle_game_02ab6da0, "game_02ab6da0_gsys_Model_searchMaterial" },
    { 0x02665500u, hle_game_02665500, "game_02665500_ModelPartArray_dispatchSlot30" },
};

const GameHotHleEntry *game_hot_hle_t46_p1_walk_k_entries(uint32_t *out_count) {
    if (out_count != NULL) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t46_p1_walk_k_table) /
                                sizeof(g_game_hot_hle_t46_p1_walk_k_table[0]));
    }
    return g_game_hot_hle_t46_p1_walk_k_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void register_game_hot_hle_t46_p1_walk_k(void) {
    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t46_p1_walk_k_entries(&n);
    for (uint32_t i = 0u; i < n; ++i) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}

void game_hot_hle_t46_p1_walk_k_register(void) {
    register_game_hot_hle_t46_p1_walk_k();
}
#endif
