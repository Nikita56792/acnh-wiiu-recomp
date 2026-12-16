// Native C HLE implementations of Tier-44 (Wave J Eng 5) ACNH v1.0.0:
//   Group 1 — Camera P2 (3 PCs):
//     0x01102450, 0x0173c5c0, 0x01134440
//   Group 2 — Player P1 Walking & FieldCol (8 PCs):
//     0x017c2d00, 0x0115bbf0, 0x01174fd0, 0x01174070,
//     0x01178690, 0x01179950, 0x01182290, 0x01163370
//   Group 3 — Fish/Equip P1 & Player P2/P3 (5 PCs):
//     0x015aa2b0, 0x01c62cb0, 0x017f2c00, 0x017d7330, 0x02f64410
//   Group 4 — Top Un-HLE'd AMC P2/P3 Actors (8 PCs):
//     0x01070170, 0x0179cf30, 0x01198cd0, 0x026598a0,
//     0x0265c4b0, 0x02663040, 0x010aab90, 0x01a9c3a0
//   Group 5 — PutItem P3 Tiny Callees (9 PCs):
//     0x0152ba70, 0x01aaf8b0, 0x0163d140, 0x0165d910, 0x0163e940,
//     0x0152c0e0, 0x0161cbf0, 0x01aa9310, 0x01880cb0
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso.
// ZERO unintended FMA (-ffp-contract=off + pragma FP_CONTRACT OFF); explicit fmaf() used ONLY
// where ARM64 emits fused fmla (0x01c62cb0, 0x02f64410) for 0-ULP IEEE single-precision parity.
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
#include "wiiu_platform.h"
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

#if !defined(GAME_HOT_HLE_STANDALONE) && defined(ACNH_RT_HAS_HEAP_EPOCH)
static inline uint32_t t44_heap_epoch(void) { return rt_heap_destroy_epoch(); }
static inline bool     t44_is_real_wiiu(void) { return rt_is_real_wiiu(); }
#else
static inline uint32_t t44_heap_epoch(void) { return 1u; }
static inline bool     t44_is_real_wiiu(void) { return false; }
#endif

#ifdef __WIIU__
extern float __ieee754_sqrtf(float);
static inline float t44_sqrtf(float x) { return __ieee754_sqrtf(x); }
#else
static inline float t44_sqrtf(float x) { return sqrtf(x); }
#endif

// Wave N Cut 5: Weak fallbacks for safe 10 Hz off-camera idle Fish P1 gate
// (strong definitions in acnh_perf_hooks.c; zero undefined weak relocations on Wii U!).
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
__attribute__((weak)) uint32_t acnh_perf_cpu_gov_level(void) { return 0u; }
__attribute__((weak)) bool acnh_perf_dense_island_active(void) { return false; }
__attribute__((weak)) bool acnh_perf_should_throttle_distant_fish_p1(
    const uint8_t *mem, uint32_t actor_va, float px, float pz) {
    (void)mem;
    (void)actor_va;
    (void)px;
    (void)pz;
    return false;
}
static inline bool t44_va_ok(uint64_t va, uint64_t len) {
#if !defined(GAME_HOT_HLE_STANDALONE) && defined(ACNH_RT_HAS_GUEST_VA_OK)
    return (len <= 0xFFFFFFFFull) && (guest_va_ok(va, (uint32_t)len) != 0);
#elif !defined(GAME_HOT_HLE_STANDALONE) && defined(GUEST_LO) && defined(GUEST_HI)
    return (va >= GUEST_LO && len <= GUEST_HI && va <= GUEST_HI - len &&
            (g_guest_arena_size == 0u || (va - GUEST_LO) + len <= (uint64_t)g_guest_arena_size));
#else
    return (va >= 0x03200000ull && len <= 0x37800000ull && va <= 0x37800000ull - len);
#endif
}
#endif

// ============================================================================
// Forward declarations for all 33 exported T44 HLE functions & registration
// ============================================================================
// Group 1 — Camera P2 (5 PCs)
void hle_game_01102450(Cpu *c);
void hle_game_0173c5c0(Cpu *c);
void hle_game_011343d0(Cpu *c);
void hle_game_01134440(Cpu *c);
void hle_game_01794f70(Cpu *c);
// Group 2 — Player P1 Walking & FieldCol (8 PCs)
void hle_game_017c2d00(Cpu *c);
void hle_game_0115bbf0(Cpu *c);
void hle_game_01174fd0(Cpu *c);
void hle_game_01174070(Cpu *c);
void hle_game_01178690(Cpu *c);
void hle_game_01179950(Cpu *c);
void hle_game_01182290(Cpu *c);
void hle_game_01163370(Cpu *c);
// Group 3 — Fish/Equip P1 & Player P2/P3 (5 PCs)
void hle_game_015aa2b0(Cpu *c);
void hle_game_01c62cb0(Cpu *c);
void hle_game_017f2c00(Cpu *c);
void hle_game_017d7330(Cpu *c);
void hle_game_02f64410(Cpu *c);
// Group 4 — Top Un-HLE'd AMC P2/P3 Actors (8 PCs)
void hle_game_01070170(Cpu *c);
void hle_game_0179cf30(Cpu *c);
void hle_game_01198cd0(Cpu *c);
void hle_game_026598a0(Cpu *c);
void hle_game_0265c4b0(Cpu *c);
void hle_game_02663040(Cpu *c);
void hle_game_010aab90(Cpu *c);
void hle_game_01a9c3a0(Cpu *c);
// Group 5 — PutItem P3 Tiny Callees (9 PCs)
void hle_game_0152ba70(Cpu *c);
void hle_game_01aaf8b0(Cpu *c);
void hle_game_0163d140(Cpu *c);
void hle_game_0165d910(Cpu *c);
void hle_game_0163e940(Cpu *c);
void hle_game_0152c0e0(Cpu *c);
void hle_game_0161cbf0(Cpu *c);
void hle_game_01aa9310(Cpu *c);
void hle_game_01880cb0(Cpu *c);

const GameHotHleEntry *game_hot_hle_t44_amc_hot_entries(uint32_t *out_count);
#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t44_amc_hot_register(void);
#endif

// ============================================================================
// Common endian-safe memory, float, and dispatch helpers
// ============================================================================

ACNH_ALWAYS_INLINE uint8_t  m_ld8(const uint8_t *m, uint32_t a)   { return le_ld8(m + a); }
ACNH_ALWAYS_INLINE uint16_t m_ld16(const uint8_t *m, uint32_t a)  { return le_ld16(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ld32(const uint8_t *m, uint32_t a)  { return le_ld32_off(m, a); }
ACNH_ALWAYS_INLINE uint64_t m_ld64(const uint8_t *m, uint32_t a)  { return le_ld64_off(m, a); }
ACNH_ALWAYS_INLINE uint32_t m_ldp32(const uint8_t *m, uint32_t a) { return le_ld32_off(m, a); }
ACNH_ALWAYS_INLINE float    m_ldf32(const uint8_t *m, uint32_t a) { return le_ldf32(m + a); }

ACNH_ALWAYS_INLINE void m_st8(uint8_t *m, uint32_t a, uint8_t v)   { le_st8(m + a, v); }
ACNH_ALWAYS_INLINE void m_st16(uint8_t *m, uint32_t a, uint16_t v) { le_st16(m + a, v); }
ACNH_ALWAYS_INLINE void m_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32_off(m, a, v); }
ACNH_ALWAYS_INLINE void m_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64_off(m, a, v); }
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
ACNH_ALWAYS_INLINE double u64_to_f64(uint64_t u) {
    double d;
    memcpy(&d, &u, sizeof(d));
    return d;
}
ACNH_ALWAYS_INLINE float arm_fneg_f32(float f) {
    return u32_to_f32(f32_to_u32(f) ^ 0x80000000u);
}

// Exact ARM64 FMAX Sd, Sn, Sm (propagates quieted NaN, +0.0 > -0.0)
ACNH_ALWAYS_INLINE float arm_fmax_f32(float a, float b) {
    if (a != a) return u32_to_f32(f32_to_u32(a) | 0x00400000u);
    if (b != b) return u32_to_f32(f32_to_u32(b) | 0x00400000u);
    if (a == 0.0f && b == 0.0f) {
        return ((f32_to_u32(a) & f32_to_u32(b)) & 0x80000000u) ? -0.0f : 0.0f;
    }
    return (a > b) ? a : b;
}

// Exact ARM64 FMAXNM Sd, Sn, Sm (returns non-NaN operand if one is NaN, +0.0 > -0.0)
ACNH_ALWAYS_INLINE float arm_fmaxnm_f32(float a, float b) {
    if (a != a) {
        if (b != b) return u32_to_f32(f32_to_u32(a) | 0x00400000u);
        return b;
    }
    if (b != b) return a;
    if (a == 0.0f && b == 0.0f) {
        return ((f32_to_u32(a) & f32_to_u32(b)) & 0x80000000u) ? -0.0f : 0.0f;
    }
    return (a > b) ? a : b;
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

ACNH_ALWAYS_INLINE uint32_t v_get_u32(const Cpu *c, uint32_t reg) {
    return le_ld32(c->v[reg].b);
}

// Exact ARM64 acquire-load byte without lwarx/stwcx.
ACNH_ALWAYS_INLINE uint8_t t44_ldarb(const uint8_t *m, uint32_t a) {
    uint8_t v = m_ld8(m, a);
#if defined(__PPC__) && !defined(__PPC64__)
    __asm__ volatile("isync" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
    return v;
}

static __attribute__((noinline)) void t44_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

static __attribute__((noinline)) void t44_tailcall(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

// Weak fallback definitions for cross-TU HLEs (0 undefined weak relocations on Wii U!)
#ifndef GAME_HOT_HLE_STANDALONE
#define T44_WEAK_EXT(hex, addr)                                         \
    __attribute__((weak)) void hle_game_##hex(Cpu *c) {                 \
        t44_call(c, (addr), c->x[30]);                                  \
    }
T44_WEAK_EXT(0101c520, 0x0101c520ull)
T44_WEAK_EXT(0101cb70, 0x0101cb70ull)
T44_WEAK_EXT(0103fa40, 0x0103fa40ull)
T44_WEAK_EXT(0103fcc0, 0x0103fcc0ull)
T44_WEAK_EXT(0103fe00, 0x0103fe00ull)
T44_WEAK_EXT(0103fef0, 0x0103fef0ull)
T44_WEAK_EXT(01046e10, 0x01046e10ull)
T44_WEAK_EXT(01058f00, 0x01058f00ull)
T44_WEAK_EXT(01157270, 0x01157270ull)
T44_WEAK_EXT(011577a0, 0x011577a0ull)
T44_WEAK_EXT(01176b10, 0x01176b10ull)
T44_WEAK_EXT(01176fd0, 0x01176fd0ull)
T44_WEAK_EXT(011771f0, 0x011771f0ull)
T44_WEAK_EXT(01177410, 0x01177410ull)
T44_WEAK_EXT(01177630, 0x01177630ull)
T44_WEAK_EXT(01177850, 0x01177850ull)
T44_WEAK_EXT(01177a50, 0x01177a50ull)
T44_WEAK_EXT(01177c50, 0x01177c50ull)
T44_WEAK_EXT(01177e50, 0x01177e50ull)
T44_WEAK_EXT(01186a40, 0x01186a40ull)
T44_WEAK_EXT(01186a50, 0x01186a50ull)
T44_WEAK_EXT(01186b00, 0x01186b00ull)
T44_WEAK_EXT(01186c30, 0x01186c30ull)
T44_WEAK_EXT(01186c40, 0x01186c40ull)
T44_WEAK_EXT(01186c50, 0x01186c50ull)
T44_WEAK_EXT(01186d10, 0x01186d10ull)
T44_WEAK_EXT(0118ba40, 0x0118ba40ull)
T44_WEAK_EXT(014ddf40, 0x014ddf40ull)
T44_WEAK_EXT(0152b260, 0x0152b260ull)
T44_WEAK_EXT(0152b280, 0x0152b280ull)
T44_WEAK_EXT(0152b340, 0x0152b340ull)
T44_WEAK_EXT(0152b3e0, 0x0152b3e0ull)
T44_WEAK_EXT(0152b4c0, 0x0152b4c0ull)
T44_WEAK_EXT(0152c9e0, 0x0152c9e0ull)
T44_WEAK_EXT(01565070, 0x01565070ull)
T44_WEAK_EXT(01568360, 0x01568360ull)
T44_WEAK_EXT(015685d0, 0x015685d0ull)
T44_WEAK_EXT(0179d920, 0x0179d920ull)
T44_WEAK_EXT(017bccf0, 0x017bccf0ull)
T44_WEAK_EXT(017c24a0, 0x017c24a0ull)
T44_WEAK_EXT(017caf10, 0x017caf10ull)
T44_WEAK_EXT(017e58c0, 0x017e58c0ull)
T44_WEAK_EXT(01a9c290, 0x01a9c290ull)
T44_WEAK_EXT(01bc8790, 0x01bc8790ull)
T44_WEAK_EXT(01da3fc0, 0x01da3fc0ull)
T44_WEAK_EXT(01da4020, 0x01da4020ull)
T44_WEAK_EXT(01e66810, 0x01e66810ull)
T44_WEAK_EXT(01e66950, 0x01e66950ull)
T44_WEAK_EXT(01e669b0, 0x01e669b0ull)
T44_WEAK_EXT(01e669c0, 0x01e669c0ull)
T44_WEAK_EXT(01e669e0, 0x01e669e0ull)
T44_WEAK_EXT(01e6fb50, 0x01e6fb50ull)
T44_WEAK_EXT(01e6fbf0, 0x01e6fbf0ull)
T44_WEAK_EXT(01f589b0, 0x01f589b0ull)
T44_WEAK_EXT(01f58d00, 0x01f58d00ull)
T44_WEAK_EXT(01f59280, 0x01f59280ull)
T44_WEAK_EXT(01fe8ab0, 0x01fe8ab0ull)
T44_WEAK_EXT(02990780, 0x02990780ull)
T44_WEAK_EXT(029a2a80, 0x029a2a80ull)
T44_WEAK_EXT(029a2a90, 0x029a2a90ull)
T44_WEAK_EXT(029aa0e0, 0x029aa0e0ull)
T44_WEAK_EXT(029c3a70, 0x029c3a70ull)
T44_WEAK_EXT(029daa30, 0x029daa30ull)
T44_WEAK_EXT(02a25050, 0x02a25050ull)
T44_WEAK_EXT(02f51df0, 0x02f51df0ull)
T44_WEAK_EXT(0320e5c0, 0x0320e5c0ull)
// Wave K T46 direct-C callees
T44_WEAK_EXT(01181dd0, 0x01181dd0ull)
T44_WEAK_EXT(01186960, 0x01186960ull)
T44_WEAK_EXT(011869e0, 0x011869e0ull)
T44_WEAK_EXT(011875b0, 0x011875b0ull)
T44_WEAK_EXT(0152b3a0, 0x0152b3a0ull)
T44_WEAK_EXT(0152bc00, 0x0152bc00ull)
T44_WEAK_EXT(0152c950, 0x0152c950ull)
T44_WEAK_EXT(0152c960, 0x0152c960ull)
T44_WEAK_EXT(0152c970, 0x0152c970ull)
T44_WEAK_EXT(0152c9b0, 0x0152c9b0ull)
T44_WEAK_EXT(0163d660, 0x0163d660ull)
T44_WEAK_EXT(01a13760, 0x01a13760ull)
T44_WEAK_EXT(01a13820, 0x01a13820ull)
// Wave L W2.1 cached terrain/item helpers
T44_WEAK_EXT(017bd740, 0x017bd740ull)
T44_WEAK_EXT(017bcec0, 0x017bcec0ull)
// Wave M T50 direct-C callees
T44_WEAK_EXT(0115cde0, 0x0115cde0ull)
T44_WEAK_EXT(011714b0, 0x011714b0ull)
T44_WEAK_EXT(0156bf80, 0x0156bf80ull)
T44_WEAK_EXT(01795300, 0x01795300ull)
T44_WEAK_EXT(01a14d00, 0x01a14d00ull)
T44_WEAK_EXT(01f58f20, 0x01f58f20ull)
// Wave R3 direct-C callees (t34 + t55 Group 8)
T44_WEAK_EXT(0103fb30, 0x0103fb30ull)
T44_WEAK_EXT(017fabb0, 0x017fabb0ull)
#undef T44_WEAK_EXT

__attribute__((weak)) void hle_sead_cs_lock(Cpu *c) {
    t44_call(c, 0x029a25a0ull, c->x[30]);
}
__attribute__((weak)) void hle_sead_cs_unlock(Cpu *c) {
    t44_call(c, 0x029a25c0ull, c->x[30]);
}

ACNH_ALWAYS_INLINE void t44_call_ext(Cpu *c, void (*fn)(Cpu *), uint64_t addr, uint64_t ret_lr) {
    (void)addr;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t44_tailcall_ext(Cpu *c, void (*fn)(Cpu *), uint64_t addr) {
    (void)addr;
    fn(c);
}
#else
#define t44_call_ext(c, fn, addr, ret_lr) t44_call((c), (addr), (ret_lr))
#define t44_tailcall_ext(c, fn, addr)     t44_tailcall((c), (addr))
#endif

// Exact ARM64 fsqrt + NaN fallback to libm sqrtf (0x0320e570)
static inline float t44_fsqrt_checked(Cpu *c, float x, uint64_t ret_lr) {
    float r = t44_sqrtf(x);
    if (r != r) {
        v_setf32_zero_hi(c, 0u, x);
        t44_call(c, 0x0320e570ull, ret_lr);
        r = v_get_f32(c, 0u);
    }
    return r;
}

// ============================================================================
// Group 1 — Camera P2 (3 PCs: 0x01102450, 0x0173c5c0, 0x01134440)
// ============================================================================

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
// Wave M G3 + Wave R0: Single-use per-core handoff (heap_epoch-hardened) eliminating duplicate
// 0x01134440 call between t12_cam_update_view_mtx_impl (0x01102e50, LR=0x01102e64) and 0x01102450.
typedef struct {
    uint32_t heap_epoch;
    uint32_t cam_va;
    uint32_t actor_id;
    uint8_t  valid;
} T44CamActiveHandoff;
static T44CamActiveHandoff s_t44_cam_handoff[4];

ACNH_ALWAYS_INLINE uint32_t t44_core_idx(void) {
#if !defined(GAME_HOT_HLE_STANDALONE) && defined(__WIIU__)
    int rc = wiiu_current_core();
    return ((uint32_t)rc < 3u) ? (uint32_t)rc : 1u;
#else
    return 0u;
#endif
}
#endif

#ifndef GAME_HOT_HLE_STANDALONE
// Wave R3: Lock-free per-core RTTI vcall cache (heap_epoch-hardened, 0-ULP bit-exact).
typedef struct {
    const uint8_t *mem;
    uint32_t       heap_epoch;
    uint32_t       vt32;
    uint32_t       fn32;
    uint32_t       rtti32;
    uint8_t        res;
    uint8_t        valid;
    uint16_t       _pad;
} T44RttiCacheEntry;

static T44RttiCacheEntry s_t44_rtti_cache[3][8] __attribute__((aligned(64)));

static inline uint32_t t44_rtti_vcall_cached(Cpu *c, uint32_t obj, uint32_t vt_off,
                                             uint64_t rtti_va, uint64_t ret_lr) {
    const uint8_t *m      = c->mem;
    uint32_t       vt32   = m_ldp32(m, obj);
    uint64_t       fn     = m_ld64(m, vt32 + vt_off);
    uint32_t       fn32   = (uint32_t)fn;
    uint32_t       rtti32 = (uint32_t)rtti_va;
    const int      cacheable = (fn >= 0x01000000ull && fn < 0x03250000ull);
    uint32_t       ep     = t44_heap_epoch();
    uint32_t       ci     = t44_core_idx();
    uint32_t       slot   = ((vt32 >> 4) ^ (rtti32 >> 3) ^ (vt_off >> 4)) & 7u;
    T44RttiCacheEntry *ent = &s_t44_rtti_cache[ci][slot];
    if (__builtin_expect(cacheable && ent->valid != 0u && ent->heap_epoch == ep &&
                         ent->mem == m && ent->vt32 == vt32 && ent->fn32 == fn32 &&
                         ent->rtti32 == rtti32, 1)) {
        return (uint32_t)ent->res;
    }
    c->x[0] = (uint64_t)obj;
    c->x[1] = rtti_va;
    t44_call(c, fn, ret_lr);
    uint32_t res = (uint32_t)(c->x[0] & 1ull);
    if (cacheable && t44_heap_epoch() == ep) {
        ent->mem        = m;
        ent->heap_epoch = ep;
        ent->vt32       = vt32;
        ent->fn32       = fn32;
        ent->rtti32     = rtti32;
        ent->res        = (uint8_t)res;
        ent->valid      = 1u;
    }
    return res;
}

// Wave R3: 0-ULP bit-exact per-core memoization of RollingFieldCurvature::calcHorizon (0x0173c5c0).
// Lookat X (s13) is NOT used in any of the 9 trig calls; s14/s15 are constant while walking on
// flat ground -> eliminates acosf + 2*asinf + 2*sinf + 2*cosf + 2*tanf + 3 double divs on ~95% frames!
typedef struct {
    const uint8_t *mem;
    uint32_t       heap_epoch;
    uint32_t       x19;
    uint32_t       s14_u;
    uint32_t       s15_u;
    uint32_t       r0_40_u;
    uint32_t       x19_44_u;
    uint32_t       x19_4c_u;
    uint32_t       out_48;
    uint32_t       out_54;
    uint32_t       out_58;
    uint32_t       out_5c;
    uint32_t       out_60;
    uint32_t       out_64;
    uint32_t       out_68;
    uint32_t       out_6c;
    uint32_t       out_78;
    uint32_t       out_7c;
    uint8_t        wrote_mask; // bit0: branch1, bit1: branch2
    uint8_t        valid;
    uint16_t       _pad;
} T44HorizonCache;

static T44HorizonCache s_t44_horizon_cache[3] __attribute__((aligned(64)));

// Wave R3: 0-ULP bit-exact per-core memoization of PerspectiveProjection::setFovy (0x029a71c0).
typedef struct {
    uint32_t heap_epoch;
    uint32_t fovy_u;
    uint32_t sin_u;
    uint32_t cos_u;
    uint32_t tan_u;
    uint8_t  valid;
    uint8_t  _pad[3];
} T44FovyCache;

static T44FovyCache s_t44_fovy_cache[3] __attribute__((aligned(32)));

// Wave R3: 0-ULP bit-exact per-core BCSV (w58 -> w21) cache for PlayerModel::updateItemEquipScales.
typedef struct {
    const uint8_t *mem;
    uint32_t       heap_epoch;
    uint32_t       bcsv_mgr;
    uint32_t       w58;
    uint8_t        w21;
    uint8_t        valid;
    uint16_t       _pad;
} T44BcsvW21Entry;

static T44BcsvW21Entry s_t44_bcsv_w21_cache[3][8] __attribute__((aligned(64)));
#endif

// G1.3: 0x01134440 (76i): FieldCamera::isActiveCamera
ACNH_HOT void hle_game_01134440(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp_va;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
    uint32_t ho_ep = t44_heap_epoch();
#endif

    uint32_t id = m_ld32(m, x19 + 0x230u);
    m_st32(m, sp_va + 0x10u, id);

    uint32_t mgr_va = m_ldp32(m, 0x042d1d68u);
    c->x[0] = (uint64_t)sp_va;
    c->x[1] = (uint64_t)mgr_va;
    c->x[2] = (uint64_t)(sp_va + 0x10u);
    c->x[3] = 0ull;
    t44_call_ext(c, hle_game_0103fef0, 0x0103fef0ull, 0x01134474ull);

    uint32_t obj = m_ldp32(m, sp_va);
    if (obj != 0u) {
        uint32_t guard_va = m_ldp32(m, 0x042d1d70u);
        if ((t44_ldarb(m, guard_va) & 1u) == 0u) {
            c->x[0] = (uint64_t)guard_va;
            t44_call(c, 0x0320e3e0ull, 0x01134538ull);
            if ((uint32_t)c->x[0] != 0u) {
                uint64_t vtbl = m_ld64(m, 0x042d1620u) + 0x10ull;
                uint32_t rtti_va = m_ldp32(m, 0x042d1d78u);
                m_st64(m, rtti_va, vtbl);
                c->x[0] = (uint64_t)m_ldp32(m, 0x042d1d70u);
                t44_call(c, 0x0320e3f0ull, 0x01134568ull);
            }
        }
#ifndef GAME_HOT_HLE_STANDALONE
        if (t44_rtti_vcall_cached(c, obj, 0x20u, (uint64_t)m_ldp32(m, 0x042d1d78u), 0x011344a0ull) == 0u) {
            m_st8(m, sp_va + 0x0au, 0u);
        }
#else
        uint32_t obj_vtbl = m_ldp32(m, obj);
        uint64_t fn = m_ld64(m, obj_vtbl + 0x20u);
        c->x[0] = (uint64_t)obj;
        c->x[1] = (uint64_t)m_ldp32(m, 0x042d1d78u);
        t44_call(c, fn, 0x011344a0ull);
        if ((c->x[0] & 1ull) == 0ull) {
            m_st8(m, sp_va + 0x0au, 0u);
        }
#endif
    }

    uint32_t res = 0u;
    if (m_ld8(m, sp_va + 0x0au) != 0u) {
        uint32_t x20 = m_ldp32(m, sp_va);
        if (x20 != 0u) {
            uint32_t w20;
            uint32_t h278 = m_ld32(m, x20 + 0x278u);
            if (h278 != 0u) {
                c->x[0] = (uint64_t)(sp_va + 0x10u);
                c->x[1] = (uint64_t)(x20 + 0x278u);
                c->x[2] = 0ull;
                t44_call_ext(c, hle_game_0103fe00, 0x0103fe00ull, 0x011344d0ull);
                uint8_t ok = m_ld8(m, sp_va + 0x19u);
                if (ok != 0u) {
                    w20 = m_ld32(m, x20 + 0x278u);
                } else {
                    w20 = m_ld32(m, x20 + 0x274u);
                }
            } else {
                w20 = m_ld32(m, x20 + 0x274u);
            }
            res = (w20 == m_ld32(m, x19 + 0x230u)) ? 1u : 0u;
        }
    }

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
    {
        T44CamActiveHandoff *h = &s_t44_cam_handoff[t44_core_idx()];
        if (res == 1u && c->x[30] == 0x01102e64ull && t44_heap_epoch() == ho_ep) {
            h->heap_epoch = ho_ep;
            h->cam_va     = x19;
            h->actor_id   = m_ld32(m, x19 + 0x230u);
            h->valid      = 1u;
        } else {
            h->valid = 0u;
        }
    }
#endif

    // 0x01040040 is a 1-insn `ret` (no-op destructor); 3 calls elided.
    c->x[0] = (uint64_t)res;
    c->sp = saved_sp;
}

// Task 6a: 0x011343d0 (26i): FieldCamera::copySharedCameraParams (locked 24-byte copy)
ACNH_HOT void hle_game_011343d0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = m_ldp32(m, 0x042d6740u);

    c->x[0] = (uint64_t)x20;
    t44_call_ext(c, hle_sead_cs_lock, 0x029a25a0ull, 0x011343f0ull);

    uint32_t dst = m_ldp32(m, 0x042d6748u);
    m_st32(m, dst + 0x00u, m_ld32(m, x19 + 0x00u));
    m_st32(m, dst + 0x04u, m_ld32(m, x19 + 0x04u));
    m_st32(m, dst + 0x08u, m_ld32(m, x19 + 0x08u));
    m_st32(m, dst + 0x0cu, m_ld32(m, x19 + 0x0cu));
    m_st32(m, dst + 0x10u, m_ld32(m, x19 + 0x10u));
    m_st32(m, dst + 0x14u, m_ld32(m, x19 + 0x14u));

    c->x[0] = (uint64_t)x20;
    t44_tailcall_ext(c, hle_sead_cs_unlock, 0x029a25c0ull);
}

// Task 6a: 0x01794f70 (55i): SceneEnvMgr::getTypedSceneByIndex
ACNH_HOT void hle_game_01794f70(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x0_in = (uint32_t)c->x[0];
    int32_t  w1_in = (int32_t)(uint32_t)c->x[1];

    uint32_t x19 = 0u;
    if (m_ld64(m, x0_in + 0x58u) != 0ull) {
        uint32_t slot = m_ldp32(m, 0x042e8158u);
        uint32_t arr  = m_ldp32(m, slot);
        uint32_t cap  = m_ld32(m, arr + 0x20u);
        uint32_t buf  = m_ldp32(m, arr + 0x28u);
        int64_t  idx  = (cap > (uint32_t)w1_in) ? (int64_t)w1_in : 0ll;
        x19 = m_ldp32(m, (uint32_t)((int64_t)buf + (idx << 3)));
    }

    uint32_t guard_va = m_ldp32(m, 0x042e8180u);
    if ((t44_ldarb(m, guard_va) & 1u) == 0u) {
        c->x[0] = (uint64_t)guard_va;
        t44_call(c, 0x0320e3e0ull, 0x01795010ull);
        if ((uint32_t)c->x[0] != 0u) {
            uint64_t rtti_src = m_ld64(m, 0x042e8190u) + 0x10ull;
            uint32_t rtti_dst = m_ldp32(m, 0x042e8188u);
            m_st64(m, rtti_dst, rtti_src);
            c->x[0] = (uint64_t)guard_va;
            t44_call(c, 0x0320e3f0ull, 0x01795038ull);
        }
    }

    if (x19 == 0u) {
        c->x[0] = 0ull;
        return;
    }

#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t ok = t44_rtti_vcall_cached(c, x19, 0x10u, m_ld64(m, 0x042e8188u), 0x01794ff0ull);
    c->x[0] = (ok != 0u) ? (uint64_t)x19 : 0ull;
#else
    uint32_t vt = m_ldp32(m, x19);
    uint64_t fn = m_ld64(m, vt + 0x10u);
    c->x[0] = (uint64_t)x19;
    c->x[1] = m_ld64(m, 0x042e8188u);
    t44_call(c, fn, 0x01794ff0ull);
    c->x[0] = ((c->x[0] & 1ull) != 0ull) ? (uint64_t)x19 : 0ull;
#endif
}

// G1.2: 0x0173c5c0 (271i): RollingFieldCurvature::calcHorizon
ACNH_HOT void hle_game_0173c5c0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x90ull);
    c->sp = (uint64_t)sp_va;

    uint32_t x20 = m_ldp32(m, 0x042d0780u);
    c->x[0] = m_ld64(m, x20);
    c->x[1] = 0ull;
    t44_call_ext(c, hle_game_01794f70, 0x01794f70ull, 0x0173c5f8ull);
    uint32_t scene = (uint32_t)c->x[0];
    if (scene == 0u) {
        c->sp = saved_sp;
        return;
    }
    uint32_t cam = m_ldp32(m, scene + 0x78u);
    if (cam == 0u) {
        c->sp = saved_sp;
        return;
    }

    float s14 = m_ldf32(m, cam + 0x3cu);
    float s15 = m_ldf32(m, cam + 0x40u);
    float s13 = m_ldf32(m, cam + 0x44u);
    float s0_init = m_ldf32(m, cam + 0x4cu);

    uint32_t g7d0 = m_ldp32(m, m_ldp32(m, 0x042d27d0u));
    uint32_t w8 = (g7d0 == 0u) ? 1u : ((m_ld8(m, g7d0 + 0xb4u) == 0u) ? 1u : 0u);
    if (w8 == 0u || m_ldf32(m, x19 + 0x3cu) == 0.0f || m_ld8(m, x19 + 0x80u) != 0u) {
        float zero = 0.0f;
        float s2 = (s13 * zero) + (-10.0f);
        float s3 = s0_init * zero;
        m_stf32(m, x19 + 0x58u, s0_init);
        m_stf32(m, x19 + 0x7cu, s0_init);
        float d = s2 + s3;
        m_st32(m, x19 + 0x54u, 0xc1200000u); // -10.0f
        m_st32(m, x19 + 0x78u, 0xc1200000u);
        m_st64(m, x19 + 0x5cu, 0x0000000044960000ull); // 1200.0f, 0.0f
        m_stf32(m, x19 + 0x50u, s13);
        m_stf32(m, x19 + 0x74u, s13);
        m_st64(m, x19 + 0x64u, 0x000000003f800000ull); // 1.0f, 0.0f
        m_stf32(m, x19 + 0x6cu, d);
        c->sp = saved_sp;
        return;
    }

    const double k_two_pi = u64_to_f64(0x401921fb60000000ull);
    const double k_57600  = u64_to_f64(0x40ec200000000000ull);

    uint32_t r0 = m_ldp32(m, m_ldp32(m, x20) + 0x78u);
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t hc_ep       = t44_heap_epoch();
    uint32_t hc_s14_u    = f32_to_u32(s14);
    uint32_t hc_s15_u    = f32_to_u32(s15);
    uint32_t hc_r0_40_u  = m_ld32(m, r0 + 0x40u);
    uint32_t hc_x19_44_u = m_ld32(m, x19 + 0x44u);
    uint32_t hc_x19_4c_u = m_ld32(m, x19 + 0x4cu);
    int      hc_ok       = (r0 == x19) ? 1 : 0;
    uint8_t  hc_mask     = 0u;
    T44HorizonCache *hc  = &s_t44_horizon_cache[t44_core_idx()];
    if (__builtin_expect(hc_ok && hc->valid != 0u && hc->heap_epoch == hc_ep &&
                         hc->mem == m && hc->x19 == x19 &&
                         hc->s14_u == hc_s14_u && hc->s15_u == hc_s15_u &&
                         hc->r0_40_u == hc_r0_40_u && hc->x19_44_u == hc_x19_44_u &&
                         hc->x19_4c_u == hc_x19_4c_u, 1)) {
        if ((hc->wrote_mask & 1u) != 0u) {
            m_st32(m, x19 + 0x48u, hc->out_48);
            m_st32(m, x19 + 0x54u, hc->out_54);
            m_st32(m, x19 + 0x58u, hc->out_58);
            m_st32(m, x19 + 0x5cu, hc->out_5c);
        }
        if ((hc->wrote_mask & 2u) != 0u) {
            m_st32(m, x19 + 0x60u, hc->out_60);
            m_st32(m, x19 + 0x64u, hc->out_64);
            m_st32(m, x19 + 0x68u, hc->out_68);
            m_st32(m, x19 + 0x6cu, hc->out_6c);
            m_st32(m, x19 + 0x78u, hc->out_78);
            m_st32(m, x19 + 0x7cu, hc->out_7c);
        }
        m_stf32(m, x19 + 0x50u, s13);
        m_stf32(m, x19 + 0x74u, s13);
        c->sp = saved_sp;
        return;
    }
#endif
    float s0_r = (float)(k_57600 / ((double)m_ldf32(m, r0 + 0x40u) * k_two_pi));
    float sp14 = s0_r;
    float s11 = arm_fneg_f32(s0_r) - s14;
    float s8 = 0.0f;
    float s12 = s8 - s15;
    float s10 = (s12 * s12) + ((s11 * s11) + s8);
    float s9 = t44_sqrtf(s10);
    float sp2c = s9;
    if (s9 != s9) {
#ifndef GAME_HOT_HLE_STANDALONE
        hc_ok = 0;
#endif
        v_setf32_zero_hi(c, 0u, s10);
        t44_call(c, 0x0320e570ull, 0x0173c754ull);
        sp2c = v_get_f32(c, 0u);
        // Note: ARM64 checks fcmp s9, s9 again on original NaN s9!
        if (s9 != s9) {
            v_setf32_zero_hi(c, 0u, s10);
            t44_call(c, 0x0320e570ull, 0x0173c768ull);
            s9 = v_get_f32(c, 0u);
        }
    }

    float s0_dot;
    if (s9 > 0.0f) {
        float inv = 1.0f / s9;
        float s1_z = 0.0f;
        float s3 = inv * s1_z;
        s11 = inv * s11;
        s12 = s12 * inv;
        s0_dot = s3 * s1_z;
    } else {
        s0_dot = s8;
    }
    float ac_in = (s0_dot + (s11 * s8)) - s12;
    float s11_ang = acosf(ac_in);
    float sp10 = s11_ang;

    uint32_t r1 = m_ldp32(m, m_ldp32(m, x20) + 0x78u);
    float s9_rad = (float)(k_57600 / ((double)m_ldf32(m, r1 + 0x40u) * k_two_pi));
    float ratio1 = s9_rad / sp2c;
    float abs_r1 = (ratio1 < 0.0f) ? arm_fneg_f32(ratio1) : ratio1;
    if (!(abs_r1 > 1.0f)) {
        float s10_asin = asinf(ratio1);
        float a_neg = arm_fneg_f32(s11_ang - s10_asin);
        float s11_rot = a_neg - m_ldf32(m, x19 + 0x4cu);
        m_stf32(m, x19 + 0x48u, a_neg);

        float sv = sinf(s11_rot);
        float cv = cosf(s11_rot);

        float z = 0.0f;
        float t1 = sv * z;
        float t2 = cv * z;
        float t3 = ((t1 - t2) * z) + z;
        float t5 = t1 + t2;
        float t2b = sv - (t2 * z);
        float t4 = cv + (t1 * z);
        float s11_c = (t1 - cv) + z;
        float sp0c = (t3 - t5) + z;
        float s12_c = (t2b + ((t4 * z) + z)) + z;

        float tv = tanf(s10_asin);
        float dist = s9_rad / tv;
        float pz = s15 + (s11_c * dist);
        m_stf32(m, x19 + 0x58u, pz);
        m_stf32(m, x19 + 0x5cu, dist);
        float px = (dist * sp0c) + z;
        float py = s14 + (dist * s12_c);
        m_stf32(m, x19 + 0x50u, px);
        m_stf32(m, x19 + 0x54u, py);
#ifndef GAME_HOT_HLE_STANDALONE
        hc_mask |= 1u;
#endif

        uint32_t r2 = m_ldp32(m, m_ldp32(m, x20) + 0x78u);
        s9_rad = (float)(k_57600 / ((double)m_ldf32(m, r2 + 0x40u) * k_two_pi));
    }

    float s11_rad2 = s9_rad - m_ldf32(m, x19 + 0x44u);
    float ratio2 = s11_rad2 / sp2c;
    float abs_r2 = (ratio2 < 0.0f) ? arm_fneg_f32(ratio2) : ratio2;
    if (!(abs_r2 > 1.0f)) {
        float s8_asin = asinf(ratio2);
        float s9_rot = arm_fneg_f32(sp10 - s8_asin) - m_ldf32(m, x19 + 0x4cu);

        float sv = sinf(s9_rot);
        float cv = cosf(s9_rot);

        float z = 0.0f;
        float t1 = sv * z;
        float t2 = cv * z;
        float t3 = ((t1 - t2) * z) + z;
        float t5 = t1 + t2;
        float t2b = sv - (t2 * z);
        float t4 = cv + (t1 * z);
        float s12_c = (t1 - cv) + z;
        float sp2c_c = (t3 - t5) + z;
        float s10_c = (t2b + ((t4 * z) + z)) + z;

        float tv = tanf(s8_asin);
        float dist2 = s11_rad2 / tv;
        float pz2 = s15 + (s12_c * dist2);
        float px2 = (dist2 * sp2c_c) + z;
        float py2 = s14 + (dist2 * s10_c);
        m_stf32(m, x19 + 0x74u, px2);
        m_stf32(m, x19 + 0x78u, py2);
        float ny = py2 + sp14;
        float len2 = (pz2 * pz2) + ((px2 * px2) + (ny * ny));
        m_stf32(m, x19 + 0x7cu, pz2);
#ifndef GAME_HOT_HLE_STANDALONE
        if (len2 < 0.0f || len2 != len2) hc_ok = 0;
#endif
        float len = t44_fsqrt_checked(c, len2, 0x0173c9b0ull);
        if (len > 0.0f) {
            float inv = 1.0f / len;
            px2 = inv * px2;
            ny  = inv * ny;
            pz2 = pz2 * inv;
        }
        float qx = m_ldf32(m, x19 + 0x74u);
        float qy = m_ldf32(m, x19 + 0x78u);
        float qz = m_ldf32(m, x19 + 0x7cu);
        float d2 = ((px2 * qx) + (ny * qy)) + (pz2 * qz);
        m_stf32(m, x19 + 0x60u, px2);
        m_stf32(m, x19 + 0x64u, ny);
        m_stf32(m, x19 + 0x68u, pz2);
        m_stf32(m, x19 + 0x6cu, d2);
#ifndef GAME_HOT_HLE_STANDALONE
        hc_mask |= 2u;
#endif
    }

#ifndef GAME_HOT_HLE_STANDALONE
    if (hc_ok && t44_heap_epoch() == hc_ep) {
        hc->mem        = m;
        hc->heap_epoch = hc_ep;
        hc->x19        = x19;
        hc->s14_u      = hc_s14_u;
        hc->s15_u      = hc_s15_u;
        hc->r0_40_u    = hc_r0_40_u;
        hc->x19_44_u   = hc_x19_44_u;
        hc->x19_4c_u   = hc_x19_4c_u;
        hc->out_48     = m_ld32(m, x19 + 0x48u);
        hc->out_54     = m_ld32(m, x19 + 0x54u);
        hc->out_58     = m_ld32(m, x19 + 0x58u);
        hc->out_5c     = m_ld32(m, x19 + 0x5cu);
        hc->out_60     = m_ld32(m, x19 + 0x60u);
        hc->out_64     = m_ld32(m, x19 + 0x64u);
        hc->out_68     = m_ld32(m, x19 + 0x68u);
        hc->out_6c     = m_ld32(m, x19 + 0x6cu);
        hc->out_78     = m_ld32(m, x19 + 0x78u);
        hc->out_7c     = m_ld32(m, x19 + 0x7cu);
        hc->wrote_mask = hc_mask;
        hc->valid      = 1u;
    }
#endif

    m_stf32(m, x19 + 0x50u, s13);
    m_stf32(m, x19 + 0x74u, s13);
    c->sp = saved_sp;
}

// G1.1: 0x01102450 (452i): FieldCamera::applyToScene
// CRITICAL: preserves exact ret_lr = 0x011029f4 and 0x01102a78 for hle_game_029a5230 live-camera hook!
ACNH_HOT void hle_game_01102450(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t w23 = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x120ull);
    c->sp = (uint64_t)sp_va;

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
    {
        T44CamActiveHandoff *h = &s_t44_cam_handoff[t44_core_idx()];
        uint8_t handoff_ok = h->valid;
        h->valid = 0u; // Single-use token
        if (!(handoff_ok && h->heap_epoch == t44_heap_epoch() &&
              h->cam_va == x20 && w23 == 0u &&
              h->actor_id == m_ld32(m, x20 + 0x230u))) {
            c->x[0] = (uint64_t)x20;
            t44_call_ext(c, hle_game_01134440, 0x01134440ull, 0x0110248cull);
            if ((c->x[0] & 1ull) == 0ull) {
                c->x[0] = (uint64_t)w23;
                c->sp = saved_sp;
                return;
            }
        }
    }
#else
    c->x[0] = (uint64_t)x20;
    t44_call_ext(c, hle_game_01134440, 0x01134440ull, 0x0110248cull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = (uint64_t)w23;
        c->sp = saved_sp;
        return;
    }
#endif

    uint32_t w19_px, w26_py, w22_pz;
    if (m_ld8(m, x20 + 0x2dau) != 0u) {
        uint32_t zvec = m_ldp32(m, 0x042d06b0u);
        m_st32(m, x20 + 0x278u, m_ld32(m, zvec + 0u));
        w19_px = m_ld32(m, x20 + 0x290u);
        w26_py = m_ld32(m, x20 + 0x294u);
        uint32_t zy = m_ld32(m, zvec + 4u);
        uint32_t zz = m_ld32(m, zvec + 8u);
        w22_pz = m_ld32(m, x20 + 0x298u);
        m_st32(m, x20 + 0x284u, w19_px);
        m_st32(m, x20 + 0x288u, w26_py);
        m_st32(m, x20 + 0x28cu, w22_pz);
        m_st32(m, x20 + 0x280u, zz);
        m_st32(m, x20 + 0x27cu, zy);
        m_st8(m, x20 + 0x2dau, 0u);
    } else {
        float px = m_ldf32(m, x20 + 0x290u);
        float dx = px - m_ldf32(m, x20 + 0x284u);
        float py = m_ldf32(m, x20 + 0x294u);
        float dy = py - m_ldf32(m, x20 + 0x288u);
        m_stf32(m, x20 + 0x284u, px);
        w19_px = f32_to_u32(px);
        float pz = m_ldf32(m, x20 + 0x298u);
        w22_pz = f32_to_u32(pz);
        m_stf32(m, x20 + 0x278u, dx);
        float dz = pz - m_ldf32(m, x20 + 0x28cu);
        m_stf32(m, x20 + 0x27cu, dy);
        w26_py = f32_to_u32(py);
        m_stf32(m, x20 + 0x288u, py);
        m_stf32(m, x20 + 0x28cu, pz);
        m_stf32(m, x20 + 0x280u, dz);
    }

    uint32_t w24_lx = m_ld32(m, x20 + 0x2a8u);
    uint32_t w21_ly = m_ld32(m, x20 + 0x2acu);
    uint32_t w23_lz = m_ld32(m, x20 + 0x2b0u);
    float s13_zero = 0.0f;

    uint32_t g_pos = m_ldp32(m, 0x042d5cc0u);
    m_st32(m, g_pos + 0u, w19_px);
    m_st32(m, g_pos + 4u, w26_py);
    m_st32(m, g_pos + 8u, w22_pz);

    uint32_t g_at = m_ldp32(m, 0x042d2b50u);
    m_st32(m, g_at + 0u, w24_lx);
    m_st32(m, g_at + 4u, w21_ly);
    m_st32(m, g_at + 8u, w23_lz);

    float s8_dx = m_ldf32(m, x20 + 0x2c0u) - m_ldf32(m, x20 + 0x29cu);
    float s9_dz = m_ldf32(m, x20 + 0x2c8u) - m_ldf32(m, x20 + 0x2a4u);
    float len2 = ((s8_dx * s8_dx) + s13_zero) + (s9_dz * s9_dz);
    float len = t44_fsqrt_checked(c, len2, 0x01102598ull);
    if (len > 0.0f) {
        float inv = 1.0f / len;
        float nx = s8_dx * inv;
        float ny = inv * s13_zero;
        float nz = s9_dz * inv;
        m_stf32(m, x20 + 0x340u, nx);
        m_stf32(m, x20 + 0x344u, ny);
        m_stf32(m, x20 + 0x348u, nz);
        float nlen2 = (nz * nz) + ((nx * nx) + (ny * ny));
        float nlen = t44_fsqrt_checked(c, nlen2, 0x0110261cull);
        if (nlen > 0.0f) {
            float inv2 = 1.0f / nlen;
            nx = inv2 * m_ldf32(m, x20 + 0x340u);
            ny = inv2 * m_ldf32(m, x20 + 0x344u);
            nz = inv2 * m_ldf32(m, x20 + 0x348u);
            m_stf32(m, x20 + 0x340u, nx);
            m_stf32(m, x20 + 0x344u, ny);
            m_stf32(m, x20 + 0x348u, nz);
        } else {
            nx = m_ldf32(m, x20 + 0x340u);
            ny = m_ldf32(m, x20 + 0x344u);
            nz = m_ldf32(m, x20 + 0x348u);
        }
        float d = ((nx * m_ldf32(m, x20 + 0x2c0u)) + (ny * m_ldf32(m, x20 + 0x2c4u)))
                + (nz * m_ldf32(m, x20 + 0x2c8u));
        m_stf32(m, x20 + 0x34cu, d);
        uint32_t g_pl = m_ldp32(m, 0x042d20a0u);
        m_stf32(m, g_pl + 0u, nx);
        m_stf32(m, g_pl + 4u, ny);
        m_stf32(m, g_pl + 8u, nz);
        m_stf32(m, g_pl + 12u, d);
    }

    float f_lz = u32_to_f32(w23_lz);
    float f_pz_rel = u32_to_f32(w22_pz) - f_lz;
    uint8_t b2d9 = m_ld8(m, x20 + 0x2d9u);
    float s8_shift = (b2d9 == 0u) ? s13_zero : f_lz;
    uint32_t w28_lz = (b2d9 == 0u) ? w23_lz : 0u;
    uint32_t w22_pz_eff = (b2d9 == 0u) ? w22_pz : f32_to_u32(f_pz_rel);

    float s9  = u32_to_f32(w24_lx) - u32_to_f32(w19_px);
    float s10 = u32_to_f32(w21_ly) - u32_to_f32(w26_py);
    float s11 = u32_to_f32(w28_lz) - u32_to_f32(w22_pz_eff);
    float z0 = s10 * s13_zero;
    float z1 = s9  * s13_zero;
    float z2 = s11 * s13_zero;
    float s12 = s11 - z0;
    float s13 = z1  - z2;
    float s14 = z0  - s9;
    uint32_t eq12 = (s12 == 0.0f) ? 1u : 0u;
    uint32_t eq13 = (s13 == 0.0f) ? 1u : 0u;
    uint32_t eq14 = (s14 == 0.0f) ? 1u : 0u;
    uint32_t eq9  = (s9  == 0.0f) ? 1u : 0u;
    uint32_t eq10 = (s10 == 0.0f) ? 1u : 0u;
    uint32_t eq11 = (s11 == 0.0f) ? 1u : 0u;

    if ((w23 & 1u) != 0u || (m_ld8(m, x20 + 0x2dcu) & 1u) == 0u) {
        c->x[0] = (uint64_t)w23;
        c->sp = saved_sp;
        return;
    }

    uint32_t x19_mgr = m_ldp32(m, 0x042d0780u);
    c->x[0] = m_ld64(m, x19_mgr);
    c->x[1] = 0ull;
    t44_call_ext(c, hle_game_01795300, 0x01795300ull, 0x01102720ull);
    uint32_t look_cam = (uint32_t)c->x[0];
    if (look_cam == 0u) {
        c->x[0] = (uint64_t)w23;
        c->sp = saved_sp;
        return;
    }

    m_st32(m, look_cam + 0x38u, w19_px);
    m_st32(m, look_cam + 0x3cu, w26_py);
    m_st32(m, look_cam + 0x40u, w22_pz_eff);
    m_st32(m, look_cam + 0x44u, w24_lx);
    m_st32(m, look_cam + 0x48u, w21_ly);
    m_st32(m, look_cam + 0x4cu, w28_lz);

    uint32_t degen = (eq14 & eq12 & eq13) | (eq9 & eq10 & eq11);
    if (degen == 0u) {
        float l_side2 = (s14 * s14) + ((s12 * s12) + (s13 * s13));
        float l_fwd_xy = (s9 * s9) + (s10 * s10);
        float l_fwd_z  = s11 * s11;
        float l_side = t44_sqrtf(l_side2);
        if (l_side != l_side) {
            v_setf32_zero_hi(c, 0u, l_side2);
            t44_call(c, 0x0320e570ull, 0x01102824ull);
            l_side = v_get_f32(c, 0u);
        }
        float l_fwd2 = l_fwd_xy + l_fwd_z;
        if (l_side > 0.0f) {
            float inv = 1.0f / l_side;
            s12 = s12 * inv;
            s13 = s13 * inv;
            s14 = s14 * inv;
        }
        float l_fwd = t44_fsqrt_checked(c, l_fwd2, 0x011027d0ull);
        if (l_fwd > 0.0f) {
            float inv = 1.0f / l_fwd;
            s9  = s9  * inv;
            s10 = s10 * inv;
            s11 = s11 * inv;
        }
        float upx = (s14 * s10) - (s13 * s11);
        float upy = (s12 * s11) - (s14 * s9);
        float upz = (s13 * s9)  - (s12 * s10);

        uint32_t roll_u = m_ld32(m, x20 + 0x2d4u);
        uint32_t idx_off = (uint32_t)((roll_u >> 21) & 0x7f0u);
        float frac = (float)((roll_u >> 1) & 0x00ffffffu) * u32_to_f32(0x33800000u);
        uint32_t sin_tbl = m_ldp32(m, 0x042d1428u) + idx_off;
        float s4_sin = m_ldf32(m, sin_tbl + 0u) + (m_ldf32(m, sin_tbl + 4u) * frac);
        float s3_cos = m_ldf32(m, sin_tbl + 8u) + (frac * m_ldf32(m, sin_tbl + 12u));

        float qy = s10 * s4_sin;
        float qx = s9  * s4_sin;
        float qz = s11 * s4_sin;

        float t7  = (upx * s3_cos) + ((upz * qy) - (upy * qz));
        float t16 = (upy * s3_cos) + ((upx * qz) - (upz * qx));
        float t17 = (upz * s3_cos) + ((upy * qx) - (upx * qy));
        float t0  = (arm_fneg_f32(upx * qx) - (upy * qy)) - (upz * qz);

        float r1 = ((qy * t17) + ((s3_cos * t7) - (qz * t16))) - (qx * t0);
        float r2 = (((qz * t7) + (s3_cos * t16)) - (qx * t17)) - (qy * t0);
        float r0 = ((s3_cos * t17) + ((qx * t16) - (qy * t7))) - (qz * t0);

        m_stf32(m, look_cam + 0x50u, r1);
        m_stf32(m, look_cam + 0x54u, r2);
        m_stf32(m, look_cam + 0x58u, r0);

        float up_l2 = (r0 * r0) + ((r1 * r1) + (r2 * r2));
        float up_l = t44_fsqrt_checked(c, up_l2, 0x011029b0ull);
        if (up_l > 0.0f) {
            float inv = 1.0f / up_l;
            m_stf32(m, look_cam + 0x50u, inv * m_ldf32(m, look_cam + 0x50u));
            m_stf32(m, look_cam + 0x54u, inv * m_ldf32(m, look_cam + 0x54u));
            m_stf32(m, look_cam + 0x58u, inv * m_ldf32(m, look_cam + 0x58u));
        }
    }

    // Call LookAtCamera::doUpdateMatrix(look_cam, look_cam + 8) with exact LR 0x011029f4!
    // CRITICAL: hle_game_029a5230 inspects c->x[20] (+0x2d9 curved-world flag) at LR=0x011029f4
    // so curved-world frames skip the Z-shifted call and capture unshifted coords at LR=0x01102a78.
    uint64_t saved_x20 = c->x[20];
    c->x[20] = (uint64_t)x20;
    uint32_t cam_vtbl = m_ldp32(m, look_cam);
    uint64_t fn_upd = m_ld64(m, cam_vtbl + 0x20u);
    c->x[0] = (uint64_t)look_cam;
    c->x[1] = (uint64_t)(look_cam + 8u);
    t44_call(c, fn_upd, 0x011029f4ull);
    c->x[20] = saved_x20;

    if (m_ld8(m, x20 + 0x2d9u) != 0u) {
        uint32_t id_mtx = m_ldp32(m, 0x042d17b0u);
        for (uint32_t i = 0u; i < 48u; i += 8u) {
            m_st64(m, sp_va + 0x20u + i, m_ld64(m, id_mtx + i));
        }
        uint32_t vtbl_base = m_ldp32(m, 0x042d5cc8u);
        uint64_t fn_upd2 = m_ld64(m, vtbl_base + 0x30u);
        m_st64(m, sp_va + 0x18u, (uint64_t)(vtbl_base + 0x10u));
        m_st64(m, sp_va + 0x6cu, 0x000000003f800000ull);
        m_st32(m, sp_va + 0x5cu, m_ld32(m, x20 + 0x2a8u));
        m_st32(m, sp_va + 0x60u, m_ld32(m, x20 + 0x2acu));
        m_st32(m, sp_va + 0x64u, m_ld32(m, x20 + 0x2b0u));
        m_st32(m, sp_va + 0x68u, 0u);
        m_st32(m, sp_va + 0x50u, m_ld32(m, x20 + 0x290u));
        m_st32(m, sp_va + 0x54u, m_ld32(m, x20 + 0x294u));
        m_st32(m, sp_va + 0x58u, m_ld32(m, x20 + 0x298u));

        // CRITICAL: exact LR 0x01102a78 triggers live 3D camera capture in hle_game_029a5230!
        c->x[0] = (uint64_t)(sp_va + 0x18u);
        c->x[1] = (uint64_t)(sp_va + 0x20u);
        t44_call(c, fn_upd2, 0x01102a78ull);

        for (uint32_t i = 0u; i < 48u; i += 8u) {
            m_st64(m, x20 + 0x2e0u + i, m_ld64(m, sp_va + 0x20u + i));
        }
#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = (uint64_t)(sp_va + 0x18u);
        t44_call(c, 0x029a4dd0ull, 0x01102a98ull);
#endif
    } else {
        for (uint32_t i = 0u; i < 48u; i += 8u) {
            m_st64(m, x20 + 0x2e0u + i, m_ld64(m, look_cam + 8u + i));
        }
    }

    c->x[0] = (uint64_t)(x20 + 0x310u);
    c->x[1] = (uint64_t)(x20 + 0x2e0u);
    t44_call_ext(c, hle_game_01058f00, 0x01058f00ull, 0x01102ac4ull);

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave R3: 0-ULP inline of 0x01795550 (getPerspectiveProjection, index 0) + 0x029a71c0 (setFovy)
    // with per-core heap_epoch-hardened RTTI & fovy trig caches (eliminates 3 trig calls + 2 dispatches/f!).
    {
        uint32_t mgr_obj = m_ldp32(m, x19_mgr);
        uint32_t proj    = 0u;
        if (m_ld64(m, mgr_obj + 0x58u) != 0ull) {
            uint32_t arr = m_ldp32(m, m_ldp32(m, 0x042e8158u));
            uint32_t buf = m_ldp32(m, arr + 0x28u);
            uint32_t sc0 = m_ldp32(m, buf);
            if (sc0 != 0u) {
                proj = m_ldp32(m, sc0 + 0x80u);
            }
        }
        uint32_t guard_va = m_ldp32(m, 0x042e8ad8u);
        if ((t44_ldarb(m, guard_va) & 1u) == 0u) {
            c->x[0] = (uint64_t)guard_va;
            t44_call(c, 0x0320e3e0ull, 0x017955f8ull);
            if ((uint32_t)c->x[0] != 0u) {
                uint64_t rtti_src = m_ld64(m, 0x042e8ae8u) + 0x10ull;
                uint32_t rtti_dst = m_ldp32(m, 0x042e8ae0u);
                m_st64(m, rtti_dst, rtti_src);
                c->x[0] = (uint64_t)guard_va;
                t44_call(c, 0x0320e3f0ull, 0x01795620ull);
            }
        }
        if (proj != 0u) {
            uint32_t ok = t44_rtti_vcall_cached(c, proj, 0x00u, m_ld64(m, 0x042e8ae0u), 0x017955d8ull);
            if (ok != 0u) {
                uint32_t fovy_u = m_ld32(m, x20 + 0x2ccu);
                uint32_t ci     = t44_core_idx();
                uint32_t ep     = t44_heap_epoch();
                T44FovyCache *fc = &s_t44_fovy_cache[ci];
                uint32_t sin_u, cos_u, tan_u;
                if (__builtin_expect(fc->valid != 0u && fc->heap_epoch == ep &&
                                     fc->fovy_u == fovy_u, 1)) {
                    sin_u = fc->sin_u;
                    cos_u = fc->cos_u;
                    tan_u = fc->tan_u;
                } else {
                    float half = u32_to_f32(fovy_u) * 0.5f;
                    sin_u = f32_to_u32(sinf(half));
                    cos_u = f32_to_u32(cosf(half));
                    tan_u = f32_to_u32(tanf(half));
                    fc->heap_epoch = ep;
                    fc->fovy_u     = fovy_u;
                    fc->sin_u      = sin_u;
                    fc->cos_u      = cos_u;
                    fc->tan_u      = tan_u;
                    fc->valid      = 1u;
                }
                m_st32(m, proj + 0xa0u, fovy_u);
                m_st32(m, proj + 0xa4u, sin_u);
                m_st32(m, proj + 0xa8u, cos_u);
                m_st32(m, proj + 0xacu, tan_u);
                m_st8(m,  proj + 0x08u, 1u);
            }
        }
    }
#else
    c->x[0] = m_ld64(m, x19_mgr);
    c->x[1] = 0ull;
    t44_call(c, 0x01795550ull, 0x01102ad0ull);
    if (c->x[0] != 0ull) {
        v_setf32_zero_hi(c, 0u, m_ldf32(m, x20 + 0x2ccu));
        t44_call(c, 0x029a71c0ull, 0x01102adcull);
    }
#endif

    c->x[0] = m_ld64(m, m_ldp32(m, x19_mgr) + 0x78u);
    t44_call_ext(c, hle_game_0173c5c0, 0x0173c5c0ull, 0x01102ae8ull);

    v_setf32_zero_hi(c, 0u, m_ldf32(m, x20 + 0x2ccu));
    c->x[0] = m_ld64(m, x19_mgr);
    c->x[1] = 0ull;
    t44_call(c, 0x01795680ull, 0x01102af8ull);

    uint32_t ret_v = w23 | 1u;
    if (m_ld8(m, x20 + 0x2d9u) != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
        // 0x0173ca70 is verified 2-insn `mov w0, wzr; ret` (always returns 0).
        uint32_t curv = m_ldp32(m, m_ldp32(m, x19_mgr) + 0x78u);
        m_stf32(m, curv + 0x38u, arm_fneg_f32(s8_shift));
        uint32_t curv2 = m_ldp32(m, m_ldp32(m, x19_mgr) + 0x78u);
        uint32_t w40_v = (m_ld8(m, x20 + 0x2d8u) != 0u) ? m_ld32(m, x20 + 0x2d0u) : 0x3f800000u;
        m_st32(m, curv2 + 0x40u, w40_v);
#else
        uint32_t curv = m_ldp32(m, m_ldp32(m, x19_mgr) + 0x78u);
        c->x[0] = (uint64_t)curv;
        t44_call(c, 0x0173ca70ull, 0x01102b14ull);
        if ((c->x[0] & 1ull) == 0ull) {
            m_stf32(m, curv + 0x38u, arm_fneg_f32(s8_shift));
        }
        uint32_t curv2 = m_ldp32(m, m_ldp32(m, x19_mgr) + 0x78u);
        if (m_ld8(m, x20 + 0x2d8u) != 0u) {
            uint32_t w19_v = m_ld32(m, x20 + 0x2d0u);
            c->x[0] = (uint64_t)curv2;
            t44_call(c, 0x0173ca70ull, 0x01102b3cull);
            if ((c->x[0] & 1ull) == 0ull) {
                m_st32(m, curv2 + 0x40u, w19_v);
            }
        } else {
            c->x[0] = (uint64_t)curv2;
            t44_call(c, 0x0173ca70ull, 0x01102b50ull);
            if ((c->x[0] & 1ull) == 0ull) {
                m_st32(m, curv2 + 0x40u, 0x3f800000u);
            }
        }
#endif
    }

    c->x[0] = (uint64_t)ret_v;
    c->sp = saved_sp;
}

// ============================================================================
// Group 2 — Player P1 Walking & FieldCol (8 PCs)
//   0x017c2d00, 0x0115bbf0, 0x01174fd0, 0x01174070,
//   0x01178690, 0x01179950, 0x01182290, 0x01163370
// ============================================================================

// Wave L W2.1: Stack-local per-point terrain probe cache shared across:
//   - all bit checks within a single 0x017c2d00 probe point (Bits 0, 2, 4, 5), and
//   - all 3 back-to-back 0x017c2d00(0x0b / 0x04 / 0x30) calls in 0x01e167e0 (9-point cache).
// 0x011577a0 (base) and 0x01157270 (full) are pure read-only terrain queries, so caching
// (base_h, base_attr, full_h, full_attr) per identical (x, y, z) point cuts redundant
// queries up to 7x while preserving 100% 0-ULP bit-exact results and early-exit order.
typedef struct {
    uint8_t  has_base;
    uint8_t  has_full;
    float    base_h;
    uint32_t base_attr;
    float    full_h;
    uint32_t full_attr;
} T44TerrainPtCache;

static inline float t44_cached_011577a0(
    Cpu *c, uint32_t probe_va, uint32_t tmp_attr_va,
    T44TerrainPtCache *pt, uint64_t ret_lr) {
    uint8_t *m = c->mem;
    if (!pt->has_base) {
        uint32_t fc_ptr = m_ldp32(m, 0x042d0de8u);
        m_st32(m, tmp_attr_va, 0u);
        c->x[0] = (uint64_t)(m_ldp32(m, fc_ptr) + 0x28u);
        c->x[1] = (uint64_t)probe_va;
        c->x[2] = (uint64_t)tmp_attr_va;
        t44_call_ext(c, hle_game_011577a0, 0x011577a0ull, ret_lr);
        pt->base_h    = v_get_f32(c, 0u);
        pt->base_attr = m_ld32(m, tmp_attr_va);
        pt->has_base  = 1u;
    } else {
        m_st32(m, tmp_attr_va, pt->base_attr);
    }
    return pt->base_h;
}

static inline float t44_cached_01157270(
    Cpu *c, uint32_t probe_va, uint32_t tmp_attr_va,
    T44TerrainPtCache *pt, uint64_t ret_lr) {
    uint8_t *m = c->mem;
    if (!pt->has_full) {
        uint32_t fc_ptr = m_ldp32(m, 0x042d0de8u);
        m_st32(m, tmp_attr_va, 0u);
        c->x[0] = (uint64_t)(m_ldp32(m, fc_ptr) + 0x28u);
        c->x[1] = (uint64_t)probe_va;
        c->x[2] = (uint64_t)tmp_attr_va;
        t44_call_ext(c, hle_game_01157270, 0x01157270ull, ret_lr);
        pt->full_h    = v_get_f32(c, 0u);
        pt->full_attr = m_ld32(m, tmp_attr_va);
        pt->has_full  = 1u;
    } else {
        m_st32(m, tmp_attr_va, pt->full_attr);
    }
    return pt->full_h;
}

static inline float t44_param_get_f32(Cpu *c, uint32_t param_va, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t vtbl = m_ldp32(m, param_va);
    uint64_t fn   = m_ld64(m, vtbl + 0xf0u);
    if (__builtin_expect(fn == 0x01037a50ull, 1)) {
        return m_ldf32(m, param_va + 0x24u);
    }
    c->x[0] = (uint64_t)param_va;
    t44_call(c, fn, ret_lr);
    return m_ldf32(m, (uint32_t)c->x[0]);
}

static inline uint32_t t44_helper_01186cb0_grid(const uint8_t *m, int32_t gx, int32_t gz) {
    uint32_t gmgr = m_ldp32(m, m_ldp32(m, 0x042d0de8u));
    if (gmgr == 0u) return 0u;
    uint32_t pbc = m_ldp32(m, gmgr + 0xa0u);
    if (pbc == 0u) return 0u;
    uint32_t w = m_ld32(m, pbc + 0x30u);
    if (w <= (uint32_t)gx) return 0u;
    uint32_t h = m_ld32(m, pbc + 0x34u);
    if (h <= (uint32_t)gz) return 0u;
    uint32_t idx = w * (uint32_t)gz + (uint32_t)gx;
    if (m_ld32(m, pbc + 0x60u) <= idx) return 0u;
    uint32_t arr = m_ldp32(m, pbc + 0x68u);
    uint32_t p   = (uint32_t)((int64_t)arr + ((int64_t)(int32_t)idx << 2));
    if (p == 0u) return 0u;
    return ((m_ld32(m, p) & (1u << 3)) != 0u) ? 1u : 0u;
}

// Exact 0x017bccf0(probe_va, out_attr=NULL, flag=0, offset_y=0.0f) using T44TerrainPtCache!
static float t44_eval_017bccf0_cached(Cpu *c, uint32_t pos_va, T44TerrainPtCache *pt) {
    uint8_t *m = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sub_sp   = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sub_sp;

    uint32_t attr_base_va = sub_sp + 0x18u;
    uint32_t attr_full_va = sub_sp + 0x10u;
    float s9  = t44_cached_011577a0(c, pos_va, attr_base_va, pt, 0x017bcd48ull);
    float s10 = t44_cached_01157270(c, pos_va, attr_full_va, pt, 0x017bcd5cull);

    t44_call_ext(c, hle_game_01e6fb50, 0x01e6fb50ull, 0x017bcd64ull);
    float s11 = t44_param_get_f32(c, (uint32_t)c->x[0] + 0x330u, 0x017bcd78ull);

    uint32_t attr_full = pt->full_attr;
    if (attr_full == 8u) {
        c->x[0] = (uint64_t)attr_base_va;
        t44_call_ext(c, hle_game_01186960, 0x01186960ull, 0x017bcd90ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)attr_full_va;
            t44_call_ext(c, hle_game_01186960, 0x01186960ull, 0x017bcd9cull);
            if ((c->x[0] & 1ull) == 0ull) {
                s9 = (s10 > s11) ? s11 : s10;
            }
        }
    } else {
        float fx = m_ldf32(m, pos_va + 0u);
        float fz = m_ldf32(m, pos_va + 8u);
        int32_t gx = (int32_t)((uint32_t)arm_fcvtzs_i32((float)arm_fcvtzs_i32(fx) / 5.0f) - ((fx < 0.0f) ? 1u : 0u));
        int32_t gz = (int32_t)((uint32_t)arm_fcvtzs_i32((float)arm_fcvtzs_i32(fz) / 5.0f) - ((fz < 0.0f) ? 1u : 0u));
        if (t44_helper_01186cb0_grid(m, gx, gz) == 0u) {
            c->x[0] = (uint64_t)attr_base_va;
            t44_call_ext(c, hle_game_01186960, 0x01186960ull, 0x017bce04ull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = (uint64_t)attr_full_va;
                t44_call_ext(c, hle_game_01186960, 0x01186960ull, 0x017bce10ull);
                if ((c->x[0] & 1ull) == 0ull) {
                    s10 = (s10 > s11) ? s11 : s10;
                }
            }
        }
        s9 = s10;
    }

    m_st32(m, sub_sp, 1u);
    c->x[0] = (uint64_t)sub_sp;
    t44_call_ext(c, hle_game_01fe8ab0, 0x01fe8ab0ull, 0x017bce4cull);
    if ((c->x[0] & 1ull) != 0ull) {
        uint32_t fld   = m_ldp32(m, m_ldp32(m, 0x042d0780u));
        uint32_t sub   = (fld != 0u) ? m_ldp32(m, fld + 0x50u) : 0u;
        uint32_t wctrl = (sub != 0u) ? m_ldp32(m, sub + 0x118u) : 0u;
        float floor_y;
        if (wctrl != 0u) {
            uint32_t p = m_ldp32(m, wctrl + 0x280u);
            uint32_t q = (p != 0u) ? m_ldp32(m, p + 8u) : 0u;
            float wy = (q != 0u) ? t44_param_get_f32(c, q + 0x428u, 0x0171d58cull) : 0.0f;
            t44_call_ext(c, hle_game_01e6fb50, 0x01e6fb50ull, 0x017bce64ull);
            float off_y = t44_param_get_f32(c, (uint32_t)c->x[0] + 0x13e0u, 0x017bce7cull);
            floor_y = wy + off_y;
        } else {
            floor_y = -20.0f;
        }
        float clamped = (s9 < floor_y) ? floor_y : s9;
        s9 = clamped + 0.0f;
    }

    c->sp = saved_sp;
    return s9;
}

// Wave M M2.2/M2.3: Ring-level tile deduplication & zero-call grid helpers
typedef struct {
    int32_t b1_hx[8];
    int32_t b1_hz[8];
    uint8_t b1_cnt;
    int32_t empty_gx[16];
    int32_t empty_gz[16];
    uint8_t empty_cnt;
} T44RingDedup;

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
ACNH_ALWAYS_INLINE int32_t t44_f_to_grid5(float f) {
    return (int32_t)((uint32_t)arm_fcvtzs_i32((float)arm_fcvtzs_i32(f) / 5.0f) -
                     ((f < 0.0f) ? 1u : 0u));
}

// Exact inlined 0x01568130: 5-unit grid coord -> 10-unit grid coord (`floor((float)g * 0.5f)`)
ACNH_ALWAYS_INLINE int32_t t44_grid5_to_grid10(int32_t g) {
    float   h   = (float)g * 0.5f;
    int32_t i   = arm_fcvtzs_i32(h);
    uint32_t sub = ((h != (float)i) && (h < 0.0f)) ? 1u : 0u;
    return (int32_t)((uint32_t)i - sub);
}

// Exact inlined 0x011875b0 (zero-call direct grid lookup `((m_ld8(cell+0xc) >> 1) & 1)`)
ACNH_ALWAYS_INLINE uint32_t t44_inline_011875b0_hx(const uint8_t *m, int32_t hx, int32_t hz) {
    uint32_t fm     = m_ldp32(m, m_ldp32(m, 0x042d1ba8u));
    uint32_t stage0 = m_ldp32(m, fm + 0x1c0u);
    if (__builtin_expect(stage0 == 0u, 0)) return 0u;
    uint32_t g = m_ldp32(m, stage0 + 0xb0u);
    if (__builtin_expect(g == 0u, 0)) return 0u;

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
    return ((uint32_t)m_ld8(m, cell + 0xcu) >> 1) & 1u;
}

// Exact column-major `0xfffe` empty-tile fast check for stage 0 (matches 0x01a14d00 -> 0x01530730!)
// Returns 1 ONLY when 0x01a14d00(stage0, layer_u32, (gx,gz), _) is guaranteed to yield id == 0xfffe (-2).
ACNH_ALWAYS_INLINE int t44_inline_stage0_is_fffe(
    const uint8_t *m, uint32_t layer_u32, int32_t gx, int32_t gz) {
    uint32_t fm     = m_ldp32(m, m_ldp32(m, 0x042d1ba8u));
    uint32_t stage0 = m_ldp32(m, fm + 0x1c0u);
    uint32_t lay    = (layer_u32 < 8u) ? layer_u32 : 0u;
    if (__builtin_expect(stage0 == 0u || m_ld64(m, stage0 + 0x60u + (lay << 3)) == 0ull, 0)) {
        return ((int16_t)m_ld16(m, m_ldp32(m, 0x042d25e0u)) == (int16_t)-2) ? 1 : 0;
    }
    if (gx < (int32_t)m_ld32(m, stage0 + 0x48u) || gx > (int32_t)m_ld32(m, stage0 + 0x58u) ||
        gz < (int32_t)m_ld32(m, stage0 + 0x4cu) || gz > (int32_t)m_ld32(m, stage0 + 0x5cu)) {
        return ((int16_t)m_ld16(m, m_ldp32(m, 0x042d25e0u)) == (int16_t)-2) ? 1 : 0;
    }
    uint32_t tbl = m_ldp32(m, stage0 + 0xc8u + (lay << 4) + 8u);
    if (__builtin_expect(tbl == 0u, 0)) {
        return ((int16_t)m_ld16(m, m_ldp32(m, 0x042d25e0u)) == (int16_t)-2) ? 1 : 0;
    }
    uint32_t tidx   = m_ld32(m, tbl + 0x198u);
    uint32_t grid   = tbl + 0x130u + ((tidx < 2u) ? (tidx * 0x30u) : 0u);
    uint32_t dx     = (uint32_t)gx - m_ld32(m, grid + 0x28u);
    uint32_t dz     = (uint32_t)gz - m_ld32(m, grid + 0x2cu);
    uint32_t stride = m_ld32(m, grid + 0xcu);
    uint32_t cell   = stride * dx + dz; // Column-major (0x0153079c)
    if (__builtin_expect(cell >= m_ld32(m, grid + 0x10u), 0)) {
        return ((int16_t)m_ld16(m, m_ldp32(m, 0x042d25e0u)) == (int16_t)-2) ? 1 : 0;
    }
    uint32_t arr = m_ldp32(m, grid + 0x18u);
    uint32_t p   = (uint32_t)((int64_t)arr + ((int64_t)(int32_t)cell << 3));
    return ((int16_t)m_ld16(m, p) == (int16_t)-2) ? 1 : 0;
}

ACNH_ALWAYS_INLINE int t44_dedup_has_b1_zero(const T44RingDedup *d, int32_t hx, int32_t hz) {
    if (!d) return 0;
    for (uint32_t i = 0u; i < d->b1_cnt; ++i) {
        if (d->b1_hx[i] == hx && d->b1_hz[i] == hz) return 1;
    }
    return 0;
}

ACNH_ALWAYS_INLINE void t44_dedup_add_b1_zero(T44RingDedup *d, int32_t hx, int32_t hz) {
    if (d && d->b1_cnt < 8u) {
        d->b1_hx[d->b1_cnt] = hx;
        d->b1_hz[d->b1_cnt] = hz;
        d->b1_cnt++;
    }
}

ACNH_ALWAYS_INLINE int t44_dedup_has_empty(const T44RingDedup *d, int32_t gx, int32_t gz) {
    if (!d) return 0;
    for (uint32_t i = 0u; i < d->empty_cnt; ++i) {
        if (d->empty_gx[i] == gx && d->empty_gz[i] == gz) return 1;
    }
    return 0;
}

ACNH_ALWAYS_INLINE void t44_dedup_add_empty(T44RingDedup *d, int32_t gx, int32_t gz) {
    if (d && d->empty_cnt < 16u) {
        d->empty_gx[d->empty_cnt] = gx;
        d->empty_gz[d->empty_cnt] = gz;
        d->empty_cnt++;
    }
}
#endif

// Exact 0x017bcec0(probe_va, out_attr=NULL, flag=b_arg) using T44TerrainPtCache + 0xfffe fast-path!
static float t44_eval_017bcec0_cached(
    Cpu *c, uint32_t pos_va, uint32_t b_arg, T44TerrainPtCache *pt, T44RingDedup *dedup) {
    uint8_t *m = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sub_sp   = (uint32_t)(saved_sp - 0x80ull);
    c->sp = (uint64_t)sub_sp;

    float s8 = t44_cached_01157270(c, pos_va, sub_sp, pt, 0x017bcf10ull);

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
    int32_t gx = t44_f_to_grid5(m_ldf32(m, pos_va + 0u));
    int32_t gz = t44_f_to_grid5(m_ldf32(m, pos_va + 8u));
    if (t44_dedup_has_empty(dedup, gx, gz)) {
        c->sp = saved_sp;
        return s8;
    }
    if (__builtin_expect(t44_inline_stage0_is_fffe(m, 0u, gx, gz) != 0, 1)) {
        t44_dedup_add_empty(dedup, gx, gz);
        c->sp = saved_sp;
        return s8;
    }
#else
    (void)dedup;
#endif

    c->x[0] = (uint64_t)(sub_sp + 0x18u);
    c->x[1] = (uint64_t)pos_va;
    t44_call_ext(c, hle_game_0152b280, 0x0152b280ull, 0x017bcf20ull);
    c->x[0] = (uint64_t)(sub_sp + 0x08u);
    t44_call_ext(c, hle_game_0152b260, 0x0152b260ull, 0x017bcf28ull);
    c->x[0] = (uint64_t)(sub_sp + 0x28u);
    t44_call_ext(c, hle_game_01a13760, 0x01a13760ull, 0x017bcf30ull);
    c->x[0] = (uint64_t)(sub_sp + 0x28u);
    c->x[1] = 0ull;
    c->x[2] = (uint64_t)(sub_sp + 0x18u);
    c->x[3] = (uint64_t)(sub_sp + 0x08u);
    t44_call_ext(c, hle_game_01a14d00, 0x01a14d00ull, 0x017bcf44ull);
    uint32_t w22 = (uint32_t)c->x[0];
    c->x[0] = (uint64_t)(sub_sp + 0x28u);
    t44_call_ext(c, hle_game_01a13820, 0x01a13820ull, 0x017bcf50ull);

    if ((uint32_t)((int32_t)(int16_t)m_ld16(m, w22) + 2) == 0u) {
        c->sp = saved_sp;
        return s8;
    }

    c->x[0] = (uint64_t)w22;
    t44_call_ext(c, hle_game_01f58f20, 0x01f58f20ull, 0x017bcf74ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)(sub_sp + 0x28u);
        c->x[1] = (uint64_t)w22;
        t44_call(c, 0x014d4a90ull, 0x017bcf84ull);
        c->x[0] = (uint64_t)w22;
        t44_call_ext(c, hle_game_01f59280, 0x01f59280ull, 0x017bcf8cull);
        uint32_t w23 = (uint32_t)c->x[0];
        c->x[0] = (uint64_t)w22;
        t44_call(c, 0x01f59aa0ull, 0x017bcf98ull);
        uint32_t w8 = (uint32_t)c->x[0];
        if (w8 == 1u || w8 == 2u) {
            if (w8 == 2u && (b_arg & 1u) == 0u) {
                c->x[0] = (uint64_t)pos_va;
                t44_call_ext(c, hle_game_017bd740, 0x017bd740ull, 0x017bcfbcull);
                float dx = v_get_f32(c, 0u) - m_ldf32(m, pos_va + 0u);
                float dz = v_get_f32(c, 2u) - m_ldf32(m, pos_va + 8u);
                float dist = t44_fsqrt_checked(c, (dx * dx) + (dz * dz), 0x017bcfecull);
                if (!(dist <= 5.0f)) {
                    c->sp = saved_sp;
                    return s8;
                }
            }
            if ((w23 & 1u) == 0u) {
                c->x[0] = (uint64_t)(sub_sp + 0x28u);
                c->x[1] = 0ull;
                t44_call(c, 0x014d58f0ull, 0x017bd010ull);
                s8 = s8 + v_get_f32(c, 0u);
            }
            c->sp = saved_sp;
            return s8;
        }
    }

    c->x[0] = (uint64_t)w22;
    t44_call_ext(c, hle_game_01f58d00, 0x01f58d00ull, 0x017bd020ull);
    if ((c->x[0] & 1ull) == 0ull) { c->sp = saved_sp; return s8; }
    c->x[0] = (uint64_t)w22;
    t44_call(c, 0x01f59290ull, 0x017bd02cull);
    if ((c->x[0] & 1ull) != 0ull) { c->sp = saved_sp; return s8; }
    c->x[0] = (uint64_t)w22;
    t44_call(c, 0x01f59470ull, 0x017bd038ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)(sub_sp + 0x28u);
        c->x[1] = (uint64_t)w22;
        t44_call_ext(c, hle_game_01a9c290, 0x01a9c290ull, 0x017bd048ull);
        c->x[0] = (uint64_t)(sub_sp + 0x28u);
        t44_call(c, 0x01aa8310ull, 0x017bd050ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)(sub_sp + 0x18u);
            c->x[1] = (uint64_t)pos_va;
            t44_call_ext(c, hle_game_0152b280, 0x0152b280ull, 0x017bd060ull);
            c->x[0] = (uint64_t)(sub_sp + 0x18u);
            t44_call(c, 0x0118bc40ull, 0x017bd068ull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = (uint64_t)(sub_sp + 0x28u);
                t44_call(c, 0x01aa9460ull, 0x017bd088ull);
                float add_h = v_get_f32(c, 0u);
                s8 = s8 + ((add_h == 0.0f) ? 5.0f : add_h);
            }
        }
    }

    // Layer 1 check
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
    if (__builtin_expect(t44_inline_stage0_is_fffe(m, 1u, gx, gz) != 0, 1)) {
        c->sp = saved_sp;
        return s8;
    }
#endif
    c->x[0] = (uint64_t)(sub_sp + 0x18u);
    c->x[1] = (uint64_t)pos_va;
    t44_call_ext(c, hle_game_0152b280, 0x0152b280ull, 0x017bd0a4ull);
    c->x[0] = (uint64_t)(sub_sp + 0x08u);
    t44_call_ext(c, hle_game_0152b260, 0x0152b260ull, 0x017bd0acull);
    c->x[0] = (uint64_t)(sub_sp + 0x28u);
    t44_call_ext(c, hle_game_01a13760, 0x01a13760ull, 0x017bd0b4ull);
    c->x[0] = (uint64_t)(sub_sp + 0x28u);
    c->x[1] = 1ull;
    c->x[2] = (uint64_t)(sub_sp + 0x18u);
    c->x[3] = (uint64_t)(sub_sp + 0x08u);
    t44_call_ext(c, hle_game_01a14d00, 0x01a14d00ull, 0x017bd0c8ull);
    uint32_t w21 = (uint32_t)c->x[0];
    c->x[0] = (uint64_t)(sub_sp + 0x28u);
    t44_call_ext(c, hle_game_01a13820, 0x01a13820ull, 0x017bd0d4ull);
    if ((uint32_t)((int32_t)(int16_t)m_ld16(m, w21) + 2) != 0u) {
        c->x[0] = (uint64_t)w21;
        t44_call_ext(c, hle_game_01f58d00, 0x01f58d00ull, 0x017bd0f8ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)w21;
            t44_call(c, 0x01f59470ull, 0x017bd104ull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = (uint64_t)(sub_sp + 0x28u);
                c->x[1] = (uint64_t)w21;
                t44_call_ext(c, hle_game_01a9c290, 0x01a9c290ull, 0x017bd114ull);
                c->x[0] = (uint64_t)(sub_sp + 0x28u);
                t44_call(c, 0x01aa8310ull, 0x017bd11cull);
                if ((c->x[0] & 1ull) != 0ull) {
                    c->x[0] = (uint64_t)(sub_sp + 0x18u);
                    c->x[1] = (uint64_t)pos_va;
                    t44_call_ext(c, hle_game_0152b280, 0x0152b280ull, 0x017bd12cull);
                    c->x[0] = (uint64_t)(sub_sp + 0x18u);
                    t44_call(c, 0x0118bc40ull, 0x017bd134ull);
                    if ((c->x[0] & 1ull) != 0ull) {
                        c->x[0] = (uint64_t)(sub_sp + 0x28u);
                        t44_call(c, 0x01aa9460ull, 0x017bd154ull);
                        s8 = s8 + v_get_f32(c, 0u);
                    }
                }
            }
        }
    }

    c->sp = saved_sp;
    return s8;
}

// Helper for 0x017c2d00: probe one point against bits 0,1,4,5,2,3 using per-point terrain cache.
// Returns 1 if early-out (x20 == 0 && hit), else 0 (updating *io_hit).
static inline int t44_probe_017c2d00(
    Cpu *c, uint32_t sp_va, uint32_t probe_va, uint32_t bit3_src_va,
    uint32_t x24_out, uint32_t x20_same, uint32_t x19_ign, uint32_t same_ptr,
    uint32_t *io_hit, T44TerrainPtCache *pt_cache, T44RingDedup *dedup,
    uint64_t lr_b0_a, uint64_t lr_b0_b, uint64_t lr_b0_c,
    uint64_t lr_b1_a, uint64_t lr_b1_b, uint64_t lr_b1_c,
    uint64_t lr_b4_a,
    uint64_t lr_b5_a, uint64_t lr_b5_b,
    uint64_t lr_b2_a, uint64_t lr_b2_b, uint64_t lr_b2_c, uint64_t lr_b2_d,
    uint64_t lr_b2_e, uint64_t lr_b2_f, uint64_t lr_b2_g, uint64_t lr_b2_h,
    uint64_t lr_b2_i, uint64_t lr_b2_j, uint64_t lr_b2_k, uint64_t lr_b2_l,
    uint64_t lr_b2_m, uint64_t lr_b2_n,
    uint64_t lr_b3_a,
    int do_bit6) {
    uint8_t *m = c->mem;
    uint32_t x29_m_b8 = sp_va + 0xc8u;
    uint32_t x29_m_a4 = sp_va + 0xdcu;
    uint32_t x29_m_a0 = sp_va + 0xe0u;
    uint32_t x29_m_98 = sp_va + 0xe8u;
    uint32_t hit = *io_hit;
    T44TerrainPtCache local_pt = { 0u, 0u, 0.0f, 0u, 0.0f, 0u };
    T44TerrainPtCache *pt = (pt_cache != NULL) ? pt_cache : &local_pt;

    // Bit 0
    if ((m_ld8(m, x29_m_a4) & 1u) != 0u) {
        (void)t44_cached_011577a0(c, probe_va, sp_va + 0x60u, pt, lr_b0_a);
        (void)t44_cached_01157270(c, probe_va, x29_m_98, pt, lr_b0_b);

        c->x[0] = (uint64_t)(sp_va + 0x60u);
        t44_call_ext(c, hle_game_01186960, 0x01186960ull, lr_b0_c);
        if ((c->x[0] & 1ull) != 0ull && m_ld32(m, sp_va + 0x60u) == m_ld32(m, x29_m_98)) {
            if ((hit & 1u) == 0u) {
                m_st32(m, x24_out + 0u, m_ld32(m, probe_va + 0u));
                m_st32(m, x24_out + 4u, m_ld32(m, probe_va + 4u));
                m_st32(m, x24_out + 8u, m_ld32(m, probe_va + 8u));
            }
            hit = 1u;
            if (x20_same == 0u) { *io_hit = hit; return 1; }
        }
    }

    // Bit 1
    if ((m_ld8(m, x29_m_a4) & 2u) != 0u) {
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
        (void)lr_b1_a; (void)lr_b1_b; (void)lr_b1_c;
        int32_t hx = t44_grid5_to_grid10(t44_f_to_grid5(m_ldf32(m, probe_va + 0u)));
        int32_t hz = t44_grid5_to_grid10(t44_f_to_grid5(m_ldf32(m, probe_va + 8u)));
        uint32_t ok = 0u;
        if (!t44_dedup_has_b1_zero(dedup, hx, hz)) {
            ok = t44_inline_011875b0_hx(m, hx, hz);
            if (ok == 0u) {
                t44_dedup_add_b1_zero(dedup, hx, hz);
            }
        }
#else
        c->x[0] = (uint64_t)(sp_va + 0x60u);
        c->x[1] = (uint64_t)probe_va;
        t44_call_ext(c, hle_game_0152b280, 0x0152b280ull, lr_b1_a);
        c->x[0] = (uint64_t)(sp_va + 0x60u);
        t44_call_ext(c, hle_game_011875b0, 0x011875b0ull, lr_b1_b);
        uint32_t ok = (uint32_t)c->x[0];
        c->x[0] = (uint64_t)(sp_va + 0x60u);
        t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, lr_b1_c);
#endif
        if ((ok & 1u) != 0u) {
            if ((hit & 1u) == 0u) {
                m_st32(m, x24_out + 0u, m_ld32(m, probe_va + 0u));
                m_st32(m, x24_out + 4u, m_ld32(m, probe_va + 4u));
                m_st32(m, x24_out + 8u, m_ld32(m, probe_va + 8u));
            }
            hit = 1u;
            if (x20_same == 0u) { *io_hit = hit; return 1; }
        }
    }

    // Bit 4
    if ((m_ld8(m, x29_m_a4) & 0x10u) != 0u) {
        (void)t44_cached_011577a0(c, probe_va, sp_va + 0x60u, pt, lr_b4_a);
        if (m_ld32(m, sp_va + 0x60u) == 0x2eu) {
            if ((hit & 1u) == 0u) {
                m_st32(m, x24_out + 0u, m_ld32(m, probe_va + 0u));
                m_st32(m, x24_out + 4u, m_ld32(m, probe_va + 4u));
                m_st32(m, x24_out + 8u, m_ld32(m, probe_va + 8u));
            }
            hit = 1u;
            if (x20_same == 0u) { *io_hit = hit; return 1; }
        }
    }

    // Bit 5
    if ((m_ld8(m, x29_m_a4) & 0x20u) != 0u) {
        (void)t44_cached_01157270(c, probe_va, sp_va + 0x60u, pt, lr_b5_a);
        c->x[0] = (uint64_t)(sp_va + 0x60u);
        t44_call_ext(c, hle_game_011869e0, 0x011869e0ull, lr_b5_b);
        if ((c->x[0] & 1ull) != 0ull) {
            if ((hit & 1u) == 0u) {
                m_st32(m, x24_out + 0u, m_ld32(m, probe_va + 0u));
                m_st32(m, x24_out + 4u, m_ld32(m, probe_va + 4u));
                m_st32(m, x24_out + 8u, m_ld32(m, probe_va + 8u));
            }
            hit = 1u;
            if (x20_same == 0u) { *io_hit = hit; return 1; }
        }
    }

    // Bit 6 (center pass ONLY)
    if (do_bit6 && (m_ld8(m, x29_m_a4) & 0x40u) != 0u) {
        m_st32(m, sp_va + 0x60u, 0u);
        c->x[0] = (uint64_t)(sp_va + 0x60u);
        t44_call_ext(c, hle_game_01fe8ab0, 0x01fe8ab0ull, 0x017c2f64ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)(sp_va + 0x88u);
            t44_call_ext(c, hle_game_01a13760, 0x01a13760ull, 0x017c2f70ull);
            uint64_t vtbl = m_ld64(m, 0x042d6df8u) + 0x10ull;
            m_st64(m, sp_va + 0x88u, vtbl);

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
            // Wave M M2.3: Collapse 22 UnitPos/UnitBox/UnitBoxIterator HLE calls into native (tz, tx) loop
            float rad97 = m_ldf32(m, x29_m_b8 + 0x0cu) * u32_to_f32(0x3f7851ecu);
            float cx = m_ldf32(m, x29_m_b8 + 0u);
            float cz = m_ldf32(m, x29_m_b8 + 8u);
            int32_t gx0 = t44_f_to_grid5(cx - rad97);
            int32_t gz0 = t44_f_to_grid5(cz - rad97);
            int32_t gx1 = t44_f_to_grid5(rad97 + cx);
            int32_t gz1 = t44_f_to_grid5(rad97 + cz);
            int32_t min_x = (gx0 < gx1) ? gx0 : gx1;
            int32_t max_x = (gx0 < gx1) ? gx1 : gx0;
            int32_t min_z = (gz0 < gz1) ? gz0 : gz1;
            int32_t max_z = (gz0 < gz1) ? gz1 : gz0;

            uint64_t upos_vtbl = m_ld64(m, 0x042e4368u) + 0x10ull;
            uint32_t g_layer   = m_ldp32(m, 0x042d1c88u);
            m_st64(m, sp_va + 0x10u, upos_vtbl);
            for (int32_t tz = min_z; tz <= max_z; ++tz) {
                for (int32_t tx = min_x; tx <= max_x; ++tx) {
                    m_st32(m, sp_va + 0x18u, (uint32_t)tx);
                    m_st32(m, sp_va + 0x1cu, (uint32_t)tz);
                    c->x[0] = (uint64_t)(sp_va + 0x88u);
                    c->x[1] = (uint64_t)(sp_va + 0x10u);
                    c->x[2] = (uint64_t)m_ld32(m, g_layer);
                    t44_call_ext(c, hle_game_0163d660, 0x0163d660ull,
                                 (x20_same != 0u) ? 0x017c30c0ull : 0x017c3aa0ull);
                    uint32_t r = (uint32_t)c->x[0];
                    if ((r & 1u) != 0u) {
                        if ((hit & 1u) == 0u) {
                            m_st32(m, x24_out + 0u, m_ld32(m, x29_m_b8 + 0u));
                            m_st32(m, x24_out + 4u, m_ld32(m, x29_m_b8 + 4u));
                            m_st32(m, x24_out + 8u, m_ld32(m, x29_m_b8 + 8u));
                        }
                        hit = 1u;
                        if (x20_same == 0u) {
                            *io_hit = 1u;
                            return 1;
                        }
                    }
                }
            }
#else
            float rad97 = m_ldf32(m, x29_m_b8 + 0x0cu) * u32_to_f32(0x3f7851ecu);
            float cx = m_ldf32(m, x29_m_b8 + 0u);
            uint32_t cy_u = m_ld32(m, x29_m_b8 + 4u);
            float cz = m_ldf32(m, x29_m_b8 + 8u);
            m_stf32(m, sp_va + 0x20u, cx - rad97);
            m_st32(m,  sp_va + 0x24u, cy_u);
            m_stf32(m, sp_va + 0x28u, cz - rad97);
            c->x[0] = (uint64_t)x29_m_98;
            c->x[1] = (uint64_t)(sp_va + 0x20u);
            t44_call_ext(c, hle_game_0152b280, 0x0152b280ull, 0x017c2fbcull);

            cx = m_ldf32(m, x29_m_b8 + 0u);
            cy_u = m_ld32(m, x29_m_b8 + 4u);
            cz = m_ldf32(m, x29_m_b8 + 8u);
            m_stf32(m, sp_va + 0x10u, rad97 + cx);
            m_st32(m,  sp_va + 0x14u, cy_u);
            m_stf32(m, sp_va + 0x18u, rad97 + cz);
            c->x[0] = (uint64_t)(sp_va + 0x40u);
            c->x[1] = (uint64_t)(sp_va + 0x10u);
            t44_call_ext(c, hle_game_0152b280, 0x0152b280ull, 0x017c2fecull);

            c->x[0] = (uint64_t)(sp_va + 0x60u);
            c->x[1] = (uint64_t)x29_m_98;
            c->x[2] = (uint64_t)(sp_va + 0x40u);
            t44_call_ext(c, hle_game_0152bc00, 0x0152bc00ull, 0x017c2ffcull);

            c->x[0] = (uint64_t)(sp_va + 0x40u);
            t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x017c3004ull);
            c->x[0] = (uint64_t)x29_m_98;
            t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x017c300cull);

            uint32_t u_min = sp_va + 0x68u;
            uint32_t u_max = sp_va + 0x78u;
            c->x[0] = (uint64_t)(sp_va + 0x40u);
            c->x[1] = (uint64_t)u_min;
            c->x[2] = (uint64_t)u_max;
            c->x[3] = (uint64_t)u_min;
            t44_call_ext(c, hle_game_0152c950, 0x0152c950ull, 0x017c3028ull);

            c->x[0] = (uint64_t)x29_m_98;
            c->x[1] = (uint64_t)u_min;
            c->x[2] = (uint64_t)u_max;
            c->x[3] = (uint64_t)u_max;
            t44_call_ext(c, hle_game_0152c950, 0x0152c950ull, 0x017c3040ull);

            c->x[0] = (uint64_t)x29_m_98;
            t44_call_ext(c, hle_game_0152c970, 0x0152c970ull, 0x017c3048ull);
            uint32_t it_res = (uint32_t)c->x[0];
            m_st64(m, sp_va + 0x20u, m_ld64(m, it_res + 0u));
            m_st64(m, sp_va + 0x28u, m_ld64(m, it_res + 8u));
            c->x[0] = (uint64_t)(sp_va + 0x30u);
            c->x[1] = (uint64_t)(it_res + 0x10u);
            t44_call_ext(c, hle_game_0152b3a0, 0x0152b3a0ull, 0x017c3060ull);

            c->x[0] = (uint64_t)x29_m_98;
            t44_call_ext(c, hle_game_0152c960, 0x0152c960ull, 0x017c3068ull);

            m_st64(m, x29_m_98 + 0u, m_ld64(m, sp_va + 0x40u));
            m_st64(m, x29_m_98 + 8u, m_ld64(m, sp_va + 0x48u));
            c->x[0] = (uint64_t)(x29_m_98 + 0x10u);
            c->x[1] = (uint64_t)(sp_va + 0x50u);
            t44_call_ext(c, hle_game_0152b3a0, 0x0152b3a0ull, 0x017c307cull);

            c->x[0] = (uint64_t)x29_m_98;
            c->x[1] = (uint64_t)(sp_va + 0x20u);
            t44_call_ext(c, hle_game_0152c9b0, 0x0152c9b0ull, 0x017c3088ull);
            uint32_t cont = 1u;
            if ((c->x[0] & 1ull) != 0ull) {
                uint32_t g_layer = m_ldp32(m, 0x042d1c88u);
                if (x20_same != 0u) {
                    do {
                        uint32_t prev_hit = hit;
                        c->x[0] = (uint64_t)x29_m_98;
                        t44_call_ext(c, hle_game_0152c9e0, 0x0152c9e0ull, 0x017c30a4ull);
                        c->x[1] = c->x[0];
                        c->x[0] = (uint64_t)(sp_va + 0x10u);
                        t44_call_ext(c, hle_game_0152b3a0, 0x0152b3a0ull, 0x017c30b0ull);
                        c->x[0] = (uint64_t)(sp_va + 0x88u);
                        c->x[1] = (uint64_t)(sp_va + 0x10u);
                        c->x[2] = (uint64_t)m_ld32(m, g_layer);
                        t44_call_ext(c, hle_game_0163d660, 0x0163d660ull, 0x017c30c0ull);
                        uint32_t r = (uint32_t)c->x[0];
                        hit |= r;
                        if ((prev_hit & 1u) == 0u && (r & 1u) != 0u) {
                            m_st32(m, x24_out + 0u, m_ld32(m, x29_m_b8 + 0u));
                            m_st32(m, x24_out + 4u, m_ld32(m, x29_m_b8 + 4u));
                            m_st32(m, x24_out + 8u, m_ld32(m, x29_m_b8 + 8u));
                            hit = 1u;
                        }
                        c->x[0] = (uint64_t)(sp_va + 0x10u);
                        t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x017c30f0ull);
                        c->x[0] = (uint64_t)x29_m_98;
                        t44_call_ext(c, hle_game_0152c970, 0x0152c970ull, 0x017c30f8ull);
                        c->x[0] = (uint64_t)x29_m_98;
                        c->x[1] = (uint64_t)(sp_va + 0x20u);
                        t44_call_ext(c, hle_game_0152c9b0, 0x0152c9b0ull, 0x017c3104ull);
                    } while ((c->x[0] & 1ull) != 0ull);
                } else {
                    do {
                        c->x[0] = (uint64_t)x29_m_98;
                        t44_call_ext(c, hle_game_0152c9e0, 0x0152c9e0ull, 0x017c3a84ull);
                        c->x[1] = c->x[0];
                        c->x[0] = (uint64_t)(sp_va + 0x10u);
                        t44_call_ext(c, hle_game_0152b3a0, 0x0152b3a0ull, 0x017c3a90ull);
                        c->x[0] = (uint64_t)(sp_va + 0x88u);
                        c->x[1] = (uint64_t)(sp_va + 0x10u);
                        c->x[2] = (uint64_t)m_ld32(m, g_layer);
                        t44_call_ext(c, hle_game_0163d660, 0x0163d660ull, 0x017c3aa0ull);
                        uint32_t r = (uint32_t)c->x[0];
                        if ((hit & 1u) == 0u && (r & 1u) != 0u) {
                            m_st32(m, x24_out + 0u, m_ld32(m, x29_m_b8 + 0u));
                            m_st32(m, x24_out + 4u, m_ld32(m, x29_m_b8 + 4u));
                            m_st32(m, x24_out + 8u, m_ld32(m, x29_m_b8 + 8u));
                            c->x[0] = (uint64_t)(sp_va + 0x10u);
                            t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x017c3af8ull);
                            hit = 1u;
                            cont = 0u;
                            break;
                        }
                        hit |= r;
                        c->x[0] = (uint64_t)(sp_va + 0x10u);
                        t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x017c3ab8ull);
                        if ((r & 1u) != 0u) {
                            cont = 0u;
                            break;
                        }
                        c->x[0] = (uint64_t)x29_m_98;
                        t44_call_ext(c, hle_game_0152c970, 0x0152c970ull, 0x017c3ac4ull);
                        c->x[0] = (uint64_t)x29_m_98;
                        c->x[1] = (uint64_t)(sp_va + 0x20u);
                        t44_call_ext(c, hle_game_0152c9b0, 0x0152c9b0ull, 0x017c3ad0ull);
                    } while ((c->x[0] & 1ull) != 0ull);
                }
            }
            c->x[0] = (uint64_t)x29_m_98;
            t44_call_ext(c, hle_game_0152c960, 0x0152c960ull, 0x017c3114ull);
            c->x[0] = (uint64_t)(sp_va + 0x20u);
            t44_call_ext(c, hle_game_0152c960, 0x0152c960ull, 0x017c311cull);
            c->x[0] = (uint64_t)(sp_va + 0x40u);
            t44_call_ext(c, hle_game_0152c960, 0x0152c960ull, 0x017c3124ull);
            c->x[0] = (uint64_t)(sp_va + 0x60u);
            t44_call_ext(c, hle_game_0152c0e0, 0x0152c0e0ull, 0x017c312cull);
            c->x[0] = (uint64_t)(sp_va + 0x88u);
            t44_call_ext(c, hle_game_01a13820, 0x01a13820ull, 0x017c3134ull);
            if (cont == 0u) {
                *io_hit = 1u;
                return 1;
            }
#endif
        }
    }

    // Bit 2
    if ((m_ld8(m, x29_m_a4) & 4u) != 0u) {
        uint8_t b_arg = m_ld8(m, x29_m_a0);
        (void)lr_b2_a;
        (void)lr_b2_b;
        float h1 = t44_eval_017bccf0_cached(c, probe_va, pt);
        float h2 = t44_eval_017bcec0_cached(c, probe_va, (uint32_t)b_arg, pt, dedup);
        float diff = h1 - h2;
        float adiff = (diff < 0.0f) ? arm_fneg_f32(diff) : diff;
        if (adiff > u32_to_f32(0x3dcccccdU)) {
            if ((hit & 1u) == 0u) {
                m_st32(m, x24_out + 0u, m_ld32(m, probe_va + 0u));
                m_st32(m, x24_out + 4u, m_ld32(m, probe_va + 4u));
                m_st32(m, x24_out + 8u, m_ld32(m, probe_va + 8u));
            }
            c->x[0] = (uint64_t)(sp_va + 0x20u);
            t44_call_ext(c, hle_game_0152b260, 0x0152b260ull, lr_b2_c);
            c->x[0] = (uint64_t)x29_m_98;
            c->x[1] = (uint64_t)probe_va;
            t44_call_ext(c, hle_game_0152b280, 0x0152b280ull, lr_b2_d);
            c->x[0] = (uint64_t)(sp_va + 0x40u);
            t44_call_ext(c, hle_game_0152b260, 0x0152b260ull, lr_b2_e);
            c->x[0] = (uint64_t)(sp_va + 0x60u);
            t44_call_ext(c, hle_game_01a13760, 0x01a13760ull, lr_b2_f);
            c->x[0] = (uint64_t)(sp_va + 0x60u);
            c->x[1] = 0ull;
            c->x[2] = (uint64_t)x29_m_98;
            c->x[3] = (uint64_t)(sp_va + 0x40u);
            t44_call_ext(c, hle_game_01a14d00, 0x01a14d00ull, lr_b2_g);
            c->x[0] = (uint64_t)(sp_va + 0x60u);
            t44_call_ext(c, hle_game_01a13820, 0x01a13820ull, lr_b2_h);
            c->x[0] = (uint64_t)(sp_va + 0x20u);
            c->x[1] = (uint64_t)(sp_va + 0x40u);
            t44_call(c, 0x0152b400ull, lr_b2_i);
            c->x[0] = (uint64_t)(sp_va + 0x40u);
            t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, lr_b2_j);
            c->x[0] = (uint64_t)x29_m_98;
            t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, lr_b2_k);

            int matched_ign = 0;
            if (x19_ign != 0u &&
                m_ld32(m, x19_ign + 8u) == m_ld32(m, sp_va + 0x28u) &&
                m_ld32(m, x19_ign + 0xcu) == m_ld32(m, sp_va + 0x2cu)) {
                matched_ign = 1;
            }
            if (!matched_ign) {
                uint32_t inv_u = m_ldp32(m, 0x042d7370u);
                uint32_t ax = m_ld32(m, sp_va + 0xa8u);
                uint32_t az = m_ld32(m, sp_va + 0xacu);
                if (ax == m_ld32(m, inv_u + 8u) && az == m_ld32(m, inv_u + 0xcu)) {
                    c->x[0] = (uint64_t)(sp_va + 0xa0u);
                    c->x[1] = (uint64_t)(sp_va + 0x20u);
                    t44_call(c, 0x0152b400ull, lr_b2_l);
                    c->x[0] = (uint64_t)(sp_va + 0x20u);
                    t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, lr_b2_m);
                    hit = 1u;
                    if (x20_same == 0u) { *io_hit = hit; return 1; }
                    goto after_bit2;
                }
                if (ax != m_ld32(m, sp_va + 0x28u) || az != m_ld32(m, sp_va + 0x2cu)) {
                    m_st8(m, same_ptr, 0u);
                }
            }
            c->x[0] = (uint64_t)(sp_va + 0x20u);
            t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, lr_b2_n);
            hit = 1u;
            if (x20_same == 0u) { *io_hit = hit; return 1; }
        }
    }
after_bit2:

    // Bit 3
    if ((m_ld8(m, x29_m_a4) & 8u) != 0u) {
        c->x[0] = (uint64_t)probe_va;
        c->x[1] = (uint64_t)m_ld8(m, x29_m_a0);
        t44_call_ext(c, hle_game_017c24a0, 0x017c24a0ull, lr_b3_a);
        if ((c->x[0] & 1ull) != 0ull) {
            if ((hit & 1u) == 0u) {
                m_st32(m, x24_out + 0u, m_ld32(m, bit3_src_va + 0u));
                m_st32(m, x24_out + 4u, m_ld32(m, bit3_src_va + 4u));
                m_st32(m, x24_out + 8u, m_ld32(m, bit3_src_va + 8u));
            }
            hit = 1u;
            if (x20_same == 0u) { *io_hit = hit; return 1; }
        }
    }

    *io_hit = hit;
    return 0;
}

// G2.1: 0x017c2d00 (899i): PlayerMove::checkLandingObstacle
ACNH_HOT void hle_game_017c2d00(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x22 = (uint32_t)c->x[1];
    uint32_t x20 = (uint32_t)c->x[2];
    uint32_t x19 = (uint32_t)c->x[3];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x190ull);
    c->sp = (uint64_t)sp_va;

    uint32_t x29_m_b8 = sp_va + 0xc8u;
    m_st64(m, x29_m_b8 + 0x00u, m_ld64(m, x21 + 0x00u));
    m_st64(m, x29_m_b8 + 0x08u, m_ld64(m, x21 + 0x08u));
    m_st64(m, x29_m_b8 + 0x10u, m_ld64(m, x21 + 0x10u));
    m_st32(m, x29_m_b8 + 0x18u, m_ld32(m, x21 + 0x18u));

    float rad = m_ldf32(m, x21 + 0x0cu);
    if (rad < 0.0f) {
        t44_call_ext(c, hle_game_01e6fb50, 0x01e6fb50ull, 0x017c2d60ull);
        uint32_t cfg = (uint32_t)c->x[0];
        uint32_t p210 = cfg + 0x210u;
        uint64_t fn = m_ld64(m, m_ldp32(m, p210) + 0xf0u);
        c->x[0] = (uint64_t)p210;
        t44_call(c, fn, 0x017c2d74ull);
        uint32_t r_u = m_ld32(m, (uint32_t)c->x[0]);
        m_st32(m, x29_m_b8 + 0x0cu, r_u);
        rad = u32_to_f32(r_u);
    } else {
        rad = m_ldf32(m, x29_m_b8 + 0x0cu);
    }
    rad = m_ldf32(m, x29_m_b8 + 0x10u) * rad;
    m_stf32(m, x29_m_b8 + 0x0cu, rad);

    uint32_t x24_out  = (x22 == 0u) ? (sp_va + 0xb8u) : x22;
    uint32_t same_ptr = (x20 == 0u) ? (sp_va + 0xb4u) : x20;
    m_st8(m, same_ptr, 1u);

    c->x[0] = (uint64_t)(sp_va + 0xa0u);
    t44_call_ext(c, hle_game_0152b260, 0x0152b260ull, 0x017c2dc0ull);

    uint32_t hit = 0u;
    T44RingDedup dedup;
    dedup.b1_cnt = 0u;
    dedup.empty_cnt = 0u;
    T44TerrainPtCache pt_center = { 0u, 0u, 0.0f, 0u, 0.0f, 0u };
    if (t44_probe_017c2d00(
            c, sp_va, x29_m_b8, x21, x24_out, x20, x19, same_ptr, &hit, &pt_center, &dedup,
            0x017c2decull, 0x017c2e00ull, 0x017c2e08ull,
            0x017c2e60ull, 0x017c2e68ull, 0x017c2e74ull,
            0x017c2ec4ull,
            0x017c2f1cull, 0x017c2f24ull,
            0x017c3158ull, 0x017c316cull, 0x017c31b0ull, 0x017c31bcull,
            0x017c31c4ull, 0x017c31ccull, 0x017c31e0ull, 0x017c31e8ull,
            0x017c31f4ull, 0x017c31fcull, 0x017c3204ull, 0x017c325cull,
            0x017c3264ull, 0x017c329cull,
            0x017c32b8ull, 1)) {
        goto cleanup;
    }

    float cur_rad = m_ldf32(m, x29_m_b8 + 0x0cu);
    float abs_rad = (cur_rad < 0.0f) ? arm_fneg_f32(cur_rad) : cur_rad;
    if (abs_rad < u32_to_f32(0x34000000u)) {
        hit = 0u;
        goto cleanup;
    }

    if (m_ld8(m, x21 + 0x19u) != 0u) {
        // 8 compass offsets from rodata table 0x039f7b7c
        for (uint32_t i = 0u; i < 8u; ++i) {
            float r = (i == 0u) ? cur_rad : m_ldf32(m, x29_m_b8 + 0x0cu);
            uint32_t tv = 0x039f7b7cu + i * 12u;
            float ox = m_ldf32(m, tv + 0u) * r;
            float oy = m_ldf32(m, tv + 4u) * r;
            float oz = m_ldf32(m, tv + 8u) * r;
            m_stf32(m, sp_va + 0x88u, ox + m_ldf32(m, x29_m_b8 + 0u));
            m_stf32(m, sp_va + 0x8cu, oy + m_ldf32(m, x29_m_b8 + 4u));
            m_stf32(m, sp_va + 0x90u, oz + m_ldf32(m, x29_m_b8 + 8u));
            T44TerrainPtCache pt_ring = { 0u, 0u, 0.0f, 0u, 0.0f, 0u };
            if (t44_probe_017c2d00(
                    c, sp_va, sp_va + 0x88u, sp_va + 0x88u, x24_out, x20, x19, same_ptr,
                    &hit, &pt_ring, &dedup,
                    0x017c339cull, 0x017c33b0ull, 0x017c33b8ull,
                    0x017c3404ull, 0x017c340cull, 0x017c3418ull,
                    0x017c3460ull,
                    0x017c34b0ull, 0x017c34b8ull,
                    0x017c3500ull, 0x017c3514ull, 0x017c3550ull, 0x017c355cull,
                    0x017c3564ull, 0x017c356cull, 0x017c3580ull, 0x017c3588ull,
                    0x017c3594ull, 0x017c359cull, 0x017c35a4ull, 0x017c35f4ull,
                    0x017c35fcull, 0x017c3630ull,
                    0x017c364cull, 0)) {
                hit = 1u;
                goto cleanup;
            }
        }
    } else {
        uint8_t fine = m_ld8(m, sp_va + 0xe2u);
        uint32_t n_steps = (fine == 0u) ? 8u : 16u;
        uint32_t step_ang = m_ld32(m, (fine == 0u) ? 0x044a2d24u : 0x044a2d28u);
        uint32_t ang = 0u;
        for (uint32_t i = 0u; i < n_steps; ++i, ang += step_ang) {
            m_st32(m, sp_va + 8u, ang);
            v_setf32_zero_hi(c, 0u, 1.0f);
            c->x[0] = (uint64_t)(sp_va + 8u);
            c->x[1] = (uint64_t)(sp_va + 0x88u);
            t44_call_ext(c, hle_game_0101cb70, 0x0101cb70ull, 0x017c36dcull);

            float dx = m_ldf32(m, sp_va + 0x88u);
            float dy = m_ldf32(m, sp_va + 0x8cu);
            float dz = m_ldf32(m, sp_va + 0x90u);
            float r  = m_ldf32(m, x29_m_b8 + 0x0cu);
            float sx = r * dx;
            float sy = r * dy;
            float sz = r * dz;
            m_stf32(m, sp_va + 0x88u, sx);
            m_stf32(m, sp_va + 0x8cu, sy);
            m_stf32(m, sp_va + 0x90u, sz);
            m_stf32(m, sp_va + 0x10u, sx + m_ldf32(m, x29_m_b8 + 0u));
            m_stf32(m, sp_va + 0x14u, sy + m_ldf32(m, x29_m_b8 + 4u));
            m_stf32(m, sp_va + 0x18u, sz + m_ldf32(m, x29_m_b8 + 8u));

            T44TerrainPtCache pt_ring = { 0u, 0u, 0.0f, 0u, 0.0f, 0u };
            if (t44_probe_017c2d00(
                    c, sp_va, sp_va + 0x10u, sp_va + 0x10u, x24_out, x20, x19, same_ptr,
                    &hit, &pt_ring, &dedup,
                    0x017c3738ull, 0x017c374cull, 0x017c3754ull,
                    0x017c37a0ull, 0x017c37a8ull, 0x017c37b4ull,
                    0x017c37fcull,
                    0x017c384cull, 0x017c3854ull,
                    0x017c389cull, 0x017c38b0ull, 0x017c38ecull, 0x017c38f8ull,
                    0x017c3900ull, 0x017c3908ull, 0x017c391cull, 0x017c3924ull,
                    0x017c3930ull, 0x017c3938ull, 0x017c3940ull, 0x017c3998ull,
                    0x017c39a0ull, 0x017c3a2cull,
                    0x017c39bcull, 0)) {
                hit = 1u;
                goto cleanup;
            }
        }
    }

cleanup:
    c->x[0] = (uint64_t)(sp_va + 0xa0u);
    t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x017c3a48ull);
    c->x[0] = (uint64_t)(hit & 1u);
    c->sp = saved_sp;
}

// Wave L W2.1: Fused 3-pass 0x017c2d00(flags=0x0b / pass2_flags[0x04] / 0x30) for 0x01e167e0!
// Shares a stack-local 9-point T44TerrainPtCache across all 3 passes (center + 8 ring points)
// with identical (x, y, z, r=4.25, h=1.0, b_arg=0, compass=0, fine=0, out=NULL, same=NULL, ign=NULL).
// Preserves 100% exact 0x0b -> 0x04 -> 0x30 early-exit semantics while cutting terrain queries up to 7x!
ACNH_HOT uint32_t t44_check_landing_3pass_fused(
    Cpu *c, uint32_t arg_va, uint32_t pass2_flags,
    uint32_t *out_c0_full_attr, uint8_t *out_has_c0_full) {
    uint8_t *m = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x190ull);
    c->sp = (uint64_t)sp_va;

    uint32_t x29_m_b8 = sp_va + 0xc8u;
    uint32_t x29_m_a4 = sp_va + 0xdcu;
    uint32_t x29_m_a0 = sp_va + 0xe0u;
    uint32_t x24_out  = sp_va + 0xb8u;
    uint32_t same_ptr = sp_va + 0xb4u;

    m_st64(m, x29_m_b8 + 0x00u, m_ld64(m, arg_va + 0x00u));
    m_st64(m, x29_m_b8 + 0x08u, m_ld64(m, arg_va + 0x08u));
    m_st64(m, x29_m_b8 + 0x10u, m_ld64(m, arg_va + 0x10u));
    m_st32(m, x29_m_b8 + 0x18u, m_ld32(m, arg_va + 0x18u));

    float rad = m_ldf32(m, x29_m_b8 + 0x0cu) * m_ldf32(m, x29_m_b8 + 0x10u);
    m_stf32(m, x29_m_b8 + 0x0cu, rad);
    m_st8(m, x29_m_a0, 0u);

    // Precompute the 9 probe points ONCE (center + 8 circle points)
    float pts[9][3];
    pts[0][0] = m_ldf32(m, x29_m_b8 + 0u);
    pts[0][1] = m_ldf32(m, x29_m_b8 + 4u);
    pts[0][2] = m_ldf32(m, x29_m_b8 + 8u);
    uint32_t step_ang = m_ld32(m, 0x044a2d24u);
    uint8_t  ring_ready = 0u;

    T44TerrainPtCache cache[9];
    memset(cache, 0, sizeof(cache));
    T44RingDedup dedup;
    dedup.b1_cnt = 0u;
    dedup.empty_cnt = 0u;

    const uint32_t pass_flags[3] = { 0x0bu, pass2_flags, 0x30u };
    for (uint32_t p = 0u; p < 3u; ++p) {
        m_st32(m, x29_m_a4, pass_flags[p]);
        m_st8(m, same_ptr, 1u);
        // Reset stack UnitPos at sp_va+0xa0 (0x0152b260 inlined)
        m_st64(m, sp_va + 0xa0u, m_ld64(m, 0x042e4368u) + 0x10ull);
        m_st64(m, sp_va + 0xa8u, 0ull);

        uint32_t hit = 0u;
        // Center point (index 0)
        if (t44_probe_017c2d00(
                c, sp_va, x29_m_b8, arg_va, x24_out, 0u, 0u, same_ptr, &hit, &cache[0], &dedup,
                0x017c2decull, 0x017c2e00ull, 0x017c2e08ull,
                0x017c2e60ull, 0x017c2e68ull, 0x017c2e74ull,
                0x017c2ec4ull,
                0x017c2f1cull, 0x017c2f24ull,
                0x017c3158ull, 0x017c316cull, 0x017c31b0ull, 0x017c31bcull,
                0x017c31c4ull, 0x017c31ccull, 0x017c31e0ull, 0x017c31e8ull,
                0x017c31f4ull, 0x017c31fcull, 0x017c3204ull, 0x017c325cull,
                0x017c3264ull, 0x017c329cull,
                0x017c32b8ull, 0)) {
            if (out_has_c0_full) *out_has_c0_full = cache[0].has_full;
            if (out_c0_full_attr) *out_c0_full_attr = cache[0].full_attr;
            c->sp = saved_sp;
            return 1u;
        }

        // Compute 8 ring points lazily (only if center passed Pass 1)
        if (!ring_ready) {
            uint32_t ang = 0u;
            for (uint32_t i = 0u; i < 8u; ++i, ang += step_ang) {
                m_st32(m, sp_va + 8u, ang);
                v_setf32_zero_hi(c, 0u, 1.0f);
                c->x[0] = (uint64_t)(sp_va + 8u);
                c->x[1] = (uint64_t)(sp_va + 0x88u);
                t44_call_ext(c, hle_game_0101cb70, 0x0101cb70ull, 0x017c36dcull);
                pts[1u + i][0] = (rad * m_ldf32(m, sp_va + 0x88u)) + pts[0][0];
                pts[1u + i][1] = (rad * m_ldf32(m, sp_va + 0x8cu)) + pts[0][1];
                pts[1u + i][2] = (rad * m_ldf32(m, sp_va + 0x90u)) + pts[0][2];
            }
            ring_ready = 1u;
        }

        for (uint32_t i = 0u; i < 8u; ++i) {
            m_stf32(m, sp_va + 0x10u, pts[1u + i][0]);
            m_stf32(m, sp_va + 0x14u, pts[1u + i][1]);
            m_stf32(m, sp_va + 0x18u, pts[1u + i][2]);
            if (t44_probe_017c2d00(
                    c, sp_va, sp_va + 0x10u, sp_va + 0x10u, x24_out, 0u, 0u, same_ptr,
                    &hit, &cache[1u + i], &dedup,
                    0x017c3738ull, 0x017c374cull, 0x017c3754ull,
                    0x017c37a0ull, 0x017c37a8ull, 0x017c37b4ull,
                    0x017c37fcull,
                    0x017c384cull, 0x017c3854ull,
                    0x017c389cull, 0x017c38b0ull, 0x017c38ecull, 0x017c38f8ull,
                    0x017c3900ull, 0x017c3908ull, 0x017c391cull, 0x017c3924ull,
                    0x017c3930ull, 0x017c3938ull, 0x017c3940ull, 0x017c3998ull,
                    0x017c39a0ull, 0x017c3a2cull,
                    0x017c39bcull, 0)) {
                if (out_has_c0_full) *out_has_c0_full = cache[0].has_full;
                if (out_c0_full_attr) *out_c0_full_attr = cache[0].full_attr;
                c->sp = saved_sp;
                return 1u;
            }
        }
    }

    if (out_has_c0_full) *out_has_c0_full = cache[0].has_full;
    if (out_c0_full_attr) *out_c0_full_attr = cache[0].full_attr;
    c->sp = saved_sp;
    return 0u;
}

// Helpers for 0x0115bbf0
static void t44_mark_box_0115bbf0(
    Cpu *c, uint32_t sp_va, uint32_t x19, uint32_t box_va,
    uint64_t lr_it0, uint64_t lr_it1, uint64_t lr_nxt, uint64_t lr_cp1,
    uint64_t lr_d1, uint64_t lr_ne0, uint64_t lr_deref, uint64_t lr_cp2,
    uint64_t lr_gw, uint64_t lr_gh, uint64_t lr_du, uint64_t lr_inc,
    uint64_t lr_ne1, uint64_t lr_de0, uint64_t lr_de1) {
    uint8_t *m = c->mem;
    uint32_t u_min = box_va + 8u;
    uint32_t u_max = box_va + 0x18u;
    uint32_t x29_m_100 = sp_va + 0x1a0u;
    uint32_t x29_m_b8  = sp_va + 0x1e8u;

    c->x[0] = (uint64_t)(sp_va + 0x88u);
    c->x[1] = (uint64_t)u_min;
    c->x[2] = (uint64_t)u_max;
    c->x[3] = (uint64_t)u_min;
    t44_call_ext(c, hle_game_0152c950, 0x0152c950ull, lr_it0);

    c->x[0] = (uint64_t)x29_m_b8;
    c->x[1] = (uint64_t)u_min;
    c->x[2] = (uint64_t)u_max;
    c->x[3] = (uint64_t)u_max;
    t44_call_ext(c, hle_game_0152c950, 0x0152c950ull, lr_it1);

    c->x[0] = (uint64_t)x29_m_b8;
    t44_call_ext(c, hle_game_0152c970, 0x0152c970ull, lr_nxt);
    uint32_t r = (uint32_t)c->x[0];
    m_st64(m, sp_va + 0x68u, m_ld64(m, r + 0u));
    m_st64(m, sp_va + 0x70u, m_ld64(m, r + 8u));
    c->x[0] = (uint64_t)(sp_va + 0x78u);
    c->x[1] = (uint64_t)(r + 0x10u);
    t44_call_ext(c, hle_game_0152b3a0, 0x0152b3a0ull, lr_cp1);

    c->x[0] = (uint64_t)x29_m_b8;
    t44_call_ext(c, hle_game_0152c960, 0x0152c960ull, lr_d1);

    c->x[0] = (uint64_t)(sp_va + 0x88u);
    c->x[1] = (uint64_t)(sp_va + 0x68u);
    t44_call_ext(c, hle_game_0152c9b0, 0x0152c9b0ull, lr_ne0);
    while ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)(sp_va + 0x88u);
        t44_call_ext(c, hle_game_0152c9e0, 0x0152c9e0ull, lr_deref);
        c->x[1] = c->x[0];
        c->x[0] = (uint64_t)x29_m_b8;
        t44_call_ext(c, hle_game_0152b3a0, 0x0152b3a0ull, lr_cp2);

        int32_t dx = (int32_t)(m_ld32(m, x29_m_b8 + 8u) + m_ld32(m, sp_va + 0xd8u) - m_ld32(m, x29_m_100 + 0x10u));
        if (dx >= 0) {
            c->x[0] = (uint64_t)x29_m_100;
            t44_call(c, 0x0152c270ull, lr_gw);
            if (dx < (int32_t)(uint32_t)c->x[0]) {
                int32_t dz = (int32_t)(m_ld32(m, x29_m_b8 + 0xcu) + m_ld32(m, sp_va + 0xdcu) - m_ld32(m, x29_m_100 + 0x14u));
                if (dz >= 0) {
                    c->x[0] = (uint64_t)x29_m_100;
                    t44_call(c, 0x0152c290ull, lr_gh);
                    if (dz < (int32_t)(uint32_t)c->x[0] && (uint32_t)dx <= 11u && (uint32_t)dz <= 11u) {
                        uint32_t bit = (uint32_t)dz * 12u + (uint32_t)dx;
                        if (bit <= 0x8fu) {
                            uint32_t woff = x19 + 0x4c80u + ((bit >> 5) << 2);
                            m_st32(m, woff, m_ld32(m, woff) | (1u << (bit & 31u)));
                        }
                    }
                }
            }
        }

        c->x[0] = (uint64_t)x29_m_b8;
        t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, lr_du);
        c->x[0] = (uint64_t)(sp_va + 0x88u);
        t44_call_ext(c, hle_game_0152c970, 0x0152c970ull, lr_inc);
        c->x[0] = (uint64_t)(sp_va + 0x88u);
        c->x[1] = (uint64_t)(sp_va + 0x68u);
        t44_call_ext(c, hle_game_0152c9b0, 0x0152c9b0ull, lr_ne1);
    }

    c->x[0] = (uint64_t)(sp_va + 0x68u);
    t44_call_ext(c, hle_game_0152c960, 0x0152c960ull, lr_de0);
    c->x[0] = (uint64_t)(sp_va + 0x88u);
    t44_call_ext(c, hle_game_0152c960, 0x0152c960ull, lr_de1);
}

static float t44_query_max_y_0115bbf0(
    Cpu *c, uint32_t self, uint32_t pos_va, uint32_t attr_va,
    uint64_t lr_bg, uint64_t lr_lk, uint64_t lr_vf, uint64_t lr_ul) {
    uint8_t *m = c->mem;
    t44_call_ext(c, hle_game_0118ba40, 0x0118ba40ull, lr_bg);
    m_st32(m, attr_va, ((c->x[0] & 1ull) != 0ull) ? 0u : 7u);

    c->x[0] = (uint64_t)(self + 8u);
    t44_call_ext(c, hle_game_029a2a80, 0x029a2a80ull, lr_lk);

    float max_y = -500.0f;
    uint32_t head = m_ldp32(m, self + 0x50u);
    uint32_t sent = self + 0x48u;
    if (head != sent) {
        int32_t node_off = (int32_t)m_ld32(m, self + 0x5cu);
        uint32_t end_elem = (uint32_t)((int32_t)sent - node_off);
        uint32_t cur = (uint32_t)((int32_t)head - node_off);
        do {
            uint64_t fn = m_ld64(m, m_ldp32(m, cur) + 0x30u);
            c->x[0] = (uint64_t)cur;
            c->x[1] = (uint64_t)pos_va;
            c->x[2] = (uint64_t)attr_va;
            c->x[3] = 0ull;
            t44_call(c, fn, lr_vf);
            float ry = v_get_f32(c, 0u);
            if (max_y < ry) max_y = ry;
            uint32_t next_node = m_ldp32(m, (uint32_t)((int32_t)cur + node_off) + 8u);
            cur = (uint32_t)((int32_t)next_node - node_off);
        } while (cur != end_elem);
    }

    c->x[0] = (uint64_t)(self + 8u);
    t44_call_ext(c, hle_game_029a2a90, 0x029a2a90ull, lr_ul);
    return max_y;
}

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
// Wave M Bonus p23: Check once per 0x0115bbf0 call that empty sentinel (id=0xfffe, b3&3=0)
// is rejected by BOTH 0x01f58d00 (-> 0x01a1e8c0) and 0x01f58f20 (-> 0x014c6110).
ACNH_ALWAYS_INLINE int t44_inline_0115bbf0_fffe_rejected(const uint8_t *m) {
    uint32_t g1   = m_ldp32(m, 0x042d3b88u);
    uint32_t mgr1 = (g1 != 0u) ? m_ldp32(m, g1) : 0u;
    if (mgr1 != 0u) {
        uint32_t t1 = m_ldp32(m, mgr1 + 0x57e58u);
        if (t1 == 0u) return 0;
        uint32_t idx1 = 0xfffeu - (uint32_t)m_ld16(m, t1 + 0x1f8u);
        if (idx1 < m_ld32(m, t1 + 0x1d8u)) {
            uint32_t arr1 = m_ldp32(m, t1 + 0x1e0u);
            if (arr1 == 0u ||
                m_ld64(m, (uint32_t)((int64_t)arr1 + ((int64_t)(int32_t)idx1 << 3))) != 0ull) {
                return 0;
            }
        }
    }
    uint32_t g2   = m_ldp32(m, 0x042e2648u);
    uint32_t mgr2 = (g2 != 0u) ? m_ldp32(m, g2) : 0u;
    if (mgr2 != 0u) {
        uint32_t p1 = m_ldp32(m, mgr2 + 0xb0u);
        uint32_t p2 = m_ldp32(m, mgr2 + 0x2b0u);
        if (p1 != 0u && m_ld64(m, p1 + 8u) != 0ull &&
            p2 != 0u && m_ld64(m, p2 + 8u) != 0ull) {
            uint32_t idx2 = 0xfffeu - (uint32_t)m_ld16(m, mgr2 + 0x1f8u);
            if (idx2 < m_ld32(m, mgr2 + 0x1d8u)) {
                uint32_t arr2 = m_ldp32(m, mgr2 + 0x1e0u);
                if (arr2 == 0u ||
                    m_ld64(m, (uint32_t)((int64_t)arr2 + ((int64_t)(int32_t)idx2 << 3))) != 0ull) {
                    return 0;
                }
            }
        }
    }
    return 1;
}
#endif

// G2.2: 0x0115bbf0 (1145i): FieldCollision::buildLocalBoxCollider
ACNH_HOT void hle_game_0115bbf0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t x19  = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x2b0ull);
    c->sp = (uint64_t)sp_va;

    uint32_t x29_m_100 = sp_va + 0x1a0u;
    uint32_t x29_m_d8  = sp_va + 0x1c8u;
    uint32_t x29_m_c8  = sp_va + 0x1d8u;
    uint32_t x29_m_b8  = sp_va + 0x1e8u;
    uint32_t x29_m_88  = sp_va + 0x218u;

    c->x[0] = (uint64_t)x29_m_c8;
    c->x[1] = (uint64_t)(x19 + 0x4ca4u);
    t44_call_ext(c, hle_game_0152b280, 0x0152b280ull, 0x0115bc38ull);

    c->x[0] = (uint64_t)x29_m_d8;
    c->x[1] = (uint64_t)(x19 + 0x4cb0u);
    t44_call_ext(c, hle_game_0152b280, 0x0152b280ull, 0x0115bc48ull);

    c->x[0] = (uint64_t)x29_m_100;
    c->x[1] = (uint64_t)x29_m_c8;
    c->x[2] = (uint64_t)x29_m_d8;
    t44_call_ext(c, hle_game_0152bc00, 0x0152bc00ull, 0x0115bc58ull);

    c->x[0] = (uint64_t)(sp_va + 0x188u);
    t44_call_ext(c, hle_game_01a13760, 0x01a13760ull, 0x0115bc60ull);
    m_st64(m, sp_va + 0x188u, m_ld64(m, 0x042d6df8u) + 0x10ull);

    c->x[0] = (uint64_t)x29_m_100;
    t44_call(c, 0x0152c270ull, 0x0115bc78ull);
    int32_t bw = (int32_t)(uint32_t)c->x[0];
    int32_t bh = 0;
    if (bw <= 12) {
        c->x[0] = (uint64_t)x29_m_100;
        t44_call(c, 0x0152c290ull, 0x0115bc8cull);
        bh = (int32_t)(uint32_t)c->x[0];
    }

    if (bw > 12 || bh >= 13) {
        // Overflow diagnostic path
        m_st32(m, sp_va + 0x110u, m_ld32(m, x19 + 0x4c9cu));
        c->x[0] = (uint64_t)x29_m_b8;
        c->x[1] = (uint64_t)(sp_va + 0x110u);
        c->x[2] = 0ull;
        t44_call(c, 0x0103fd00ull, 0x0115bcb0ull);
        uint32_t act = m_ldp32(m, x29_m_b8);
        if (act != 0u) {
            uint32_t guard_va = m_ldp32(m, 0x042d1610u);
            if ((t44_ldarb(m, guard_va) & 1u) == 0u) {
                c->x[0] = (uint64_t)guard_va;
                t44_call(c, 0x0320e3e0ull, 0x0115cda8ull);
                if ((uint32_t)c->x[0] != 0u) {
                    m_st64(m, m_ldp32(m, 0x042d1618u), m_ld64(m, 0x042d0520u) + 0x10ull);
                    c->x[0] = (uint64_t)m_ldp32(m, 0x042d1610u);
                    t44_call(c, 0x0320e3f0ull, 0x0115cdd0ull);
                }
            }
            uint64_t fn = m_ld64(m, m_ldp32(m, act) + 0x20u);
            c->x[0] = (uint64_t)act;
            c->x[1] = (uint64_t)m_ldp32(m, 0x042d1618u);
            t44_call(c, fn, 0x0115bce0ull);
            if ((c->x[0] & 1ull) == 0ull) {
                m_st8(m, x29_m_b8 + 9u, 0u);
            }
        }
        uint64_t str_vtbl = m_ld64(m, 0x042d0670u) + 0x10ull;
        m_st64(m, sp_va + 0x130u, str_vtbl);
        m_st64(m, sp_va + 0x138u, (uint64_t)(sp_va + 0x144u));
        m_st32(m, sp_va + 0x140u, 0x40u);
        c->x[0] = (uint64_t)(sp_va + 0x130u);
        t44_call_ext(c, hle_game_02990780, 0x02990780ull, 0x0115bd10ull);
        uint8_t nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
        m_st8(m, m_ldp32(m, sp_va + 0x138u), nul);
        m_st64(m, sp_va + 0x130u, m_ld64(m, 0x042d1298u) + 0x10ull);
        m_st8(m, m_ldp32(m, sp_va + 0x138u), nul);
        if (m_ld8(m, x29_m_b8 + 9u) != 0u) {
            uint32_t a0 = m_ldp32(m, x29_m_b8);
            if (a0 != 0u) {
                c->x[0] = (uint64_t)a0;
                t44_call(c, 0x010294a0ull, 0x0115bd50ull);
                if (c->x[0] != 0ull) {
                    c->x[0] = (uint64_t)m_ldp32(m, x29_m_b8);
                    t44_call(c, 0x010294a0ull, 0x0115bd5cull);
                    t44_call(c, 0x01061d40ull, 0x0115bd60ull);
                    uint32_t s_obj = (uint32_t)c->x[0];
                    uint32_t dst_buf = m_ldp32(m, sp_va + 0x138u);
                    uint64_t fn1 = m_ld64(m, m_ldp32(m, s_obj) + 0x18u);
                    c->x[0] = (uint64_t)s_obj;
                    t44_call(c, fn1, 0x0115bd74ull);
                    uint32_t src_buf = m_ldp32(m, s_obj + 8u);
                    if (dst_buf != src_buf) {
                        uint64_t fn2 = m_ld64(m, m_ldp32(m, s_obj) + 0x18u);
                        c->x[0] = (uint64_t)s_obj;
                        t44_call(c, fn2, 0x0115bd90ull);
                        uint32_t p = m_ldp32(m, s_obj + 8u);
                        uint32_t slen = 0u;
                        for (uint32_t i = 0u; ; i += 3u) {
                            if (m_ld8(m, p + i) == nul) { slen = i; break; }
                            if (m_ld8(m, p + i + 1u) == nul) { slen = i + 1u; break; }
                            if (m_ld8(m, p + i + 2u) == nul) { slen = i + 2u; break; }
                            if (((i + 2u) >> 19) != 0u) { slen = 0u; break; }
                        }
                        int32_t cap = (int32_t)m_ld32(m, sp_va + 0x140u);
                        int32_t copy_n = ((int32_t)slen < cap) ? (int32_t)slen : (cap - 1);
                        c->x[0] = (uint64_t)dst_buf;
                        c->x[1] = (uint64_t)src_buf;
                        c->x[2] = (uint64_t)(int64_t)copy_n;
                        t44_call(c, 0x0320e430ull, 0x0115bf38ull);
                        m_st8(m, dst_buf + (uint32_t)copy_n, nul);
                    }
                }
            }
        }
        c->x[0] = (uint64_t)x29_m_b8;
        t44_call_ext(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x0115bf44ull);
        goto final_cleanup;
    }

    uint32_t x26 = x19 + 0x4c9cu;
    c->x[0] = (uint64_t)(x19 + 0x4d00u);
    c->x[1] = (uint64_t)x29_m_100;
    t44_call(c, 0x0152c170ull, 0x0115bdf0ull);

    m_st64(m, x19 + 0x4c88u, 0ull);
    m_st64(m, x19 + 0x4c80u, 0ull);
    m_st32(m, x19 + 0x4c90u, 0u);

    uint32_t outer_min = x29_m_100 + 8u;
    uint32_t outer_max = x29_m_100 + 0x18u;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
    {
        int32_t min_x = (int32_t)m_ld32(m, x29_m_100 + 0x10u);
        int32_t min_z = (int32_t)m_ld32(m, x29_m_100 + 0x14u);
        int32_t max_x = (int32_t)m_ld32(m, x29_m_100 + 0x20u);
        int32_t max_z = (int32_t)m_ld32(m, x29_m_100 + 0x24u);
        if (min_x <= max_x && min_z <= max_z) {
            float s10_eps  = u32_to_f32(0x34000000u);
            float s12_neps = u32_to_f32(0xb4000000u);
            float s11_minh = m_ldf32(m, m_ldp32(m, 0x042d6e00u));
            float s14_51   = u32_to_f32(0x40a33333u);
            uint64_t rtti_vtbl = m_ld64(m, 0x042d1dd0u) + 0x10ull;
            uint64_t vt_upos   = m_ld64(m, 0x042e4368u) + 0x10ull;

            // Hoist stage0 layer-0 item grid + 0xfffe rejection invariant ONCE outside tile loop!
            int      fffe_ok    = (m_ld32(m, sp_va + 0x188u + 8u) == 0u)
                                  ? t44_inline_0115bbf0_fffe_rejected(m) : 0;
            uint32_t def_p      = m_ldp32(m, 0x042d25e0u);
            int      def_fffe   = (fffe_ok && def_p != 0u &&
                                   m_ld16(m, def_p) == 0xfffeu &&
                                   (m_ld8(m, def_p + 3u) & 3u) == 0u);
            int      has_grid   = 0;
            int32_t  rect_min_x = 0, rect_min_z = 0, rect_max_x = 0, rect_max_z = 0;
            uint32_t org_x = 0u, org_z = 0u, stride = 0u, cap = 0u, arr = 0u;
            if (fffe_ok) {
                uint32_t g_fm   = m_ldp32(m, 0x042d1ba8u);
                uint32_t fm     = (g_fm != 0u) ? m_ldp32(m, g_fm) : 0u;
                uint32_t stage0 = (fm != 0u) ? m_ldp32(m, fm + 0x1c0u) : 0u;
                if (stage0 != 0u && m_ld64(m, stage0 + 0x60u) != 0ull) {
                    uint32_t tbl = m_ldp32(m, stage0 + 0xd0u);
                    if (tbl != 0u) {
                        uint32_t tidx = m_ld32(m, tbl + 0x198u);
                        uint32_t grid = tbl + 0x130u + ((tidx < 2u) ? (tidx * 0x30u) : 0u);
                        rect_min_x = (int32_t)m_ld32(m, stage0 + 0x48u);
                        rect_min_z = (int32_t)m_ld32(m, stage0 + 0x4cu);
                        rect_max_x = (int32_t)m_ld32(m, stage0 + 0x58u);
                        rect_max_z = (int32_t)m_ld32(m, stage0 + 0x5cu);
                        org_x      = m_ld32(m, grid + 0x28u);
                        org_z      = m_ld32(m, grid + 0x2cu);
                        stride     = m_ld32(m, grid + 0xcu);
                        cap        = m_ld32(m, grid + 0x10u);
                        arr        = m_ldp32(m, grid + 0x18u);
                        has_grid   = (arr != 0u);
                    }
                }
            }

            uint8_t force_no_skip = m_ld8(m, x26 + 0x5du);
            for (int32_t tz = min_z; tz <= max_z; ++tz) {
                for (int32_t tx = min_x; tx <= max_x; ++tx) {
                    uint32_t ux = (uint32_t)tx - (uint32_t)min_x;
                    uint32_t uz = (uint32_t)tz - (uint32_t)min_z;
                    if (ux <= 11u && uz <= 11u && force_no_skip == 0u) {
                        uint32_t bit = uz * 12u + ux;
                        if (bit <= 0x8fu) {
                            uint32_t w = m_ld32(m, x19 + 0x4c80u + ((bit >> 5) << 2));
                            if ((w & (1u << (bit & 31u))) != 0u) {
                                continue;
                            }
                        }
                    }

                    // Bonus p23 fast-path: skip empty 0xfffe tiles in 6 insns (eliminates 11 calls/tile!)
                    if (__builtin_expect(fffe_ok != 0, 1)) {
                        if (__builtin_expect(!has_grid ||
                                             tx < rect_min_x || tx > rect_max_x ||
                                             tz < rect_min_z || tz > rect_max_z, 0)) {
                            if (def_fffe) continue;
                        } else {
                            uint32_t cell = stride * ((uint32_t)tx - org_x) + ((uint32_t)tz - org_z);
                            if (__builtin_expect(cell >= cap, 0)) {
                                if (def_fffe) continue;
                            } else {
                                uint32_t p = (uint32_t)((int64_t)arr + ((int64_t)(int32_t)cell << 3));
                                if (__builtin_expect(m_ld16(m, p) == 0xfffeu &&
                                                     (m_ld8(m, p + 3u) & 3u) == 0u, 1)) {
                                    continue;
                                }
                            }
                        }
                    }

                    // Non-empty tile: materialize UnitPos locals & execute exact item collider path
                    m_st64(m, sp_va + 0xe0u, vt_upos);
                    m_st32(m, sp_va + 0xe8u, (uint32_t)tx);
                    m_st32(m, sp_va + 0xecu, (uint32_t)tz);
                    m_st64(m, sp_va + 0xd0u, vt_upos);
                    m_st64(m, sp_va + 0xd8u, 0ull);

                    c->x[0] = (uint64_t)(sp_va + 0x188u);
                    c->x[1] = 0ull;
                    c->x[2] = (uint64_t)(sp_va + 0xe0u);
                    c->x[3] = (uint64_t)(sp_va + 0xd0u);
                    t44_call_ext(c, hle_game_01a14d00, 0x01a14d00ull, 0x0115c048ull);
                    c->x[1] = c->x[0];
                    c->x[0] = (uint64_t)x29_m_88;
                    t44_call_ext(c, hle_game_01f589b0, 0x01f589b0ull, 0x0115c054ull);

                    c->x[0] = (uint64_t)x29_m_88;
                    t44_call_ext(c, hle_game_01f58d00, 0x01f58d00ull, 0x0115c05cull);
                    if ((c->x[0] & 1ull) != 0ull) {
                        c->x[0] = (uint64_t)(sp_va + 0xb8u);
                        c->x[1] = (uint64_t)x29_m_88;
                        t44_call_ext(c, hle_game_01a9c290, 0x01a9c290ull, 0x0115c06cull);
                        c->x[0] = (uint64_t)(sp_va + 0xb8u);
                        t44_call(c, 0x01aa7f80ull, 0x0115c074ull);
                        if ((c->x[0] & 1ull) == 0ull) continue;

                        c->x[0] = (uint64_t)(sp_va + 0x188u);
                        c->x[1] = 0ull;
                        c->x[2] = (uint64_t)(sp_va + 0xd0u);
                        t44_call(c, 0x0163cc00ull, 0x0115c088ull);
                        uint32_t item_hdl_ptr = (uint32_t)c->x[0];

                        c->x[0] = (uint64_t)(sp_va + 0xa8u);
                        c->x[1] = (uint64_t)item_hdl_ptr;
                        c->x[2] = (uint64_t)x26;
                        c->x[3] = 0ull;
                        t44_call(c, 0x0103fd80ull, 0x0115c0a0ull);
                        uint32_t x28_act = m_ldp32(m, sp_va + 0xa8u);
                        if (x28_act != 0u) {
                            uint32_t guard_va = m_ldp32(m, 0x042d6e08u);
                            if ((t44_ldarb(m, guard_va) & 1u) == 0u) {
                                c->x[0] = (uint64_t)guard_va;
                                t44_call(c, 0x0320e3e0ull, 0x0115bfa0ull);
                                if ((uint32_t)c->x[0] != 0u) {
                                    m_st64(m, m_ldp32(m, 0x042d6e10u), rtti_vtbl);
                                    c->x[0] = (uint64_t)m_ldp32(m, 0x042d6e08u);
                                    t44_call(c, 0x0320e3f0ull, 0x0115bfc0ull);
                                }
                            }
                            uint64_t fn = m_ld64(m, m_ldp32(m, x28_act) + 0x20u);
                            c->x[0] = (uint64_t)x28_act;
                            c->x[1] = (uint64_t)m_ldp32(m, 0x042d6e10u);
                            t44_call(c, fn, 0x0115c0d0ull);
                            if ((c->x[0] & 1ull) == 0ull) m_st8(m, sp_va + 0xb1u, 0u);
                        }

                        c->x[0] = (uint64_t)(sp_va + 0x130u);
                        t44_call_ext(c, hle_game_0152ba70, 0x0152ba70ull, 0x0115c0e0ull);
                        c->x[0] = (uint64_t)(sp_va + 0xb8u);
                        c->x[1] = (uint64_t)(sp_va + 0x130u);
                        t44_call(c, 0x01aafb60ull, 0x0115c0ecull);

                        t44_mark_box_0115bbf0(
                            c, sp_va, x19, sp_va + 0x130u,
                            0x0115c100ull, 0x0115c114ull, 0x0115c11cull, 0x0115c130ull,
                            0x0115c138ull, 0x0115c144ull, 0x0115c174ull, 0x0115c180ull,
                            0x0115c1a0ull, 0x0115c1c8ull, 0x0115c154ull, 0x0115c15cull,
                            0x0115c168ull, 0x0115c374ull, 0x0115c37cull);

                        uint32_t act_ok = m_ldp32(m, sp_va + 0xa8u);
                        if (act_ok != 0u && m_ld8(m, sp_va + 0xb0u) != 0u && m_ld8(m, sp_va + 0xb1u) != 0u) {
                            uint32_t col_obj = act_ok + 0x468u;
                            c->x[0] = (uint64_t)col_obj;
                            c->x[1] = (uint64_t)m_ld32(m, x26 + 4u);
                            t44_call(c, 0x01170fd0ull, 0x0115c3a4ull);
                            if ((c->x[0] & 1ull) != 0ull) {
                                c->x[0] = (uint64_t)x29_m_88;
                                t44_call(c, 0x01f59aa0ull, 0x0115c3b0ull);
                                uint32_t k = (uint32_t)c->x[0];
                                if (k == 1u) {
                                    c->x[0] = (uint64_t)col_obj;
                                    c->x[1] = (uint64_t)x19;
                                    c->x[2] = (uint64_t)item_hdl_ptr;
                                    t44_call_ext(c, hle_game_011714b0, 0x011714b0ull, 0x0115c3c8ull);
                                } else {
                                    c->x[0] = (uint64_t)x29_m_88;
                                    t44_call(c, 0x01f59aa0ull, 0x0115c9ccull);
                                    if ((uint32_t)c->x[0] == 4u) {
                                        c->x[0] = (uint64_t)col_obj;
                                        c->x[1] = (uint64_t)x19;
                                        c->x[2] = (uint64_t)item_hdl_ptr;
                                        t44_call(c, 0x01171520ull, 0x0115c9e4ull);
                                    } else {
                                        c->x[0] = (uint64_t)x29_m_88;
                                        t44_call(c, 0x01f59aa0ull, 0x0115ca34ull);
                                        if ((uint32_t)c->x[0] == 3u) {
                                            c->x[0] = (uint64_t)col_obj;
                                            c->x[1] = (uint64_t)x19;
                                            c->x[2] = (uint64_t)item_hdl_ptr;
                                            t44_call(c, 0x01171590ull, 0x0115ca4cull);
                                        }
                                    }
                                }
                            }
                        } else {
                            c->x[0] = (uint64_t)(sp_va + 0xb8u);
                            t44_call(c, 0x01aa9460ull, 0x0115c704ull);
                            float s8_h = v_get_f32(c, 0u);
                            if (s8_h > s10_eps || s8_h < s12_neps) {
                                c->x[0] = (uint64_t)(sp_va + 0x130u);
                                c->x[1] = (uint64_t)x29_m_b8;
                                t44_call(c, 0x0152c6b0ull, 0x0115c724ull);
                                c->x[0] = (uint64_t)(sp_va + 0x130u);
                                c->x[1] = (uint64_t)(sp_va + 0x88u);
                                t44_call(c, 0x0152c710ull, 0x0115c730ull);
                                c->x[0] = (uint64_t)(sp_va + 0x130u);
                                c->x[1] = (uint64_t)(sp_va + 0x68u);
                                t44_call(c, 0x0152c5f0ull, 0x0115c73cull);
                                c->x[0] = (uint64_t)(sp_va + 0xd0u);
                                c->x[1] = (uint64_t)(sp_va + 0x58u);
                                t44_call_ext(c, hle_game_0152b4c0, 0x0152b4c0ull, 0x0115c748ull);
                                m_stf32(m, sp_va + 0x68u, m_ldf32(m, sp_va + 0x58u) + m_ldf32(m, sp_va + 0x68u));
                                m_stf32(m, sp_va + 0x70u, m_ldf32(m, sp_va + 0x60u) + m_ldf32(m, sp_va + 0x70u));

                                float max_y = t44_query_max_y_0115bbf0(
                                    c, self, sp_va + 0x68u, sp_va + 0x48u,
                                    0x0115c76cull, 0x0115c784ull, 0x0115c7d4ull, 0x0115c7f8ull);
                                float sx = m_ldf32(m, sp_va + 0x88u) - m_ldf32(m, x29_m_b8 + 0u);
                                float sz = m_ldf32(m, sp_va + 0x90u) - m_ldf32(m, x29_m_b8 + 8u);
                                float sy = (s8_h < s11_minh) ? s11_minh : s8_h;
                                m_stf32(m, sp_va + 0x48u, sx);
                                m_stf32(m, sp_va + 0x4cu, sy);
                                m_stf32(m, sp_va + 0x50u, sz);
                                m_stf32(m, sp_va + 0x6cu, max_y);

                                c->x[0] = (uint64_t)x29_m_88;
                                t44_call(c, 0x01f59aa0ull, 0x0115c82cull);
                                if ((uint32_t)c->x[0] == 1u) {
                                    c->x[0] = (uint64_t)x19;
                                    c->x[1] = (uint64_t)(sp_va + 0x48u);
                                    c->x[2] = (uint64_t)m_ldp32(m, 0x042d06b0u);
                                    c->x[3] = (uint64_t)(sp_va + 0x68u);
                                    c->x[4] = 0x00100080ull;
                                    c->x[5] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d1c88u));
                                    c->x[6] = 0ull;
                                    t44_call(c, 0x01159e40ull, 0x0115c864ull);
                                } else {
                                    c->x[0] = (uint64_t)x29_m_88;
                                    t44_call(c, 0x01f59aa0ull, 0x0115c9f0ull);
                                    if ((uint32_t)c->x[0] == 4u) {
                                        c->x[0] = (uint64_t)x19;
                                        c->x[1] = (uint64_t)(sp_va + 0x48u);
                                        c->x[2] = (uint64_t)m_ldp32(m, 0x042d06b0u);
                                        c->x[3] = (uint64_t)(sp_va + 0x68u);
                                        c->x[4] = 0x00100080ull;
                                        c->x[5] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d1c88u));
                                        c->x[6] = 0ull;
                                        t44_call(c, 0x0115a400ull, 0x0115ca28ull);
                                    } else {
                                        c->x[0] = (uint64_t)x29_m_88;
                                        t44_call(c, 0x01f59aa0ull, 0x0115ca58ull);
                                        if ((uint32_t)c->x[0] == 3u) {
                                            c->x[0] = (uint64_t)x19;
                                            c->x[1] = (uint64_t)(sp_va + 0x48u);
                                            c->x[2] = (uint64_t)m_ldp32(m, 0x042d06b0u);
                                            c->x[3] = (uint64_t)(sp_va + 0x68u);
                                            c->x[4] = 0x00100080ull;
                                            c->x[5] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d1c88u));
                                            c->x[6] = 0ull;
                                            t44_call(c, 0x0115aa80ull, 0x0115ca90ull);
                                        }
                                    }
                                }
                            }
                        }
                        c->x[0] = (uint64_t)(sp_va + 0x130u);
                        t44_call_ext(c, hle_game_0152c0e0, 0x0152c0e0ull, 0x0115ca98ull);
                        // 0x0103fcc0 is verified 1-insn ret
                    } else {
                        c->x[0] = (uint64_t)x29_m_88;
                        t44_call_ext(c, hle_game_01f58f20, 0x01f58f20ull, 0x0115c21cull);
                        if ((c->x[0] & 1ull) == 0ull) continue;

                        c->x[0] = (uint64_t)x29_m_88;
                        t44_call(c, 0x01f59aa0ull, 0x0115c228ull);
                        if ((uint32_t)c->x[0] == 2u) {
                            c->x[0] = (uint64_t)(sp_va + 0x130u);
                            t44_call_ext(c, hle_game_0152ba70, 0x0152ba70ull, 0x0115c238ull);
                            c->x[0] = (uint64_t)(sp_va + 0x130u);
                            c->x[1] = (uint64_t)x29_m_88;
                            t44_call(c, 0x014d4c00ull, 0x0115c244ull);

                            t44_mark_box_0115bbf0(
                                c, sp_va, x19, sp_va + 0x130u,
                                0x0115c258ull, 0x0115c26cull, 0x0115c274ull, 0x0115c288ull,
                                0x0115c290ull, 0x0115c29cull, 0x0115c2ccull, 0x0115c2d8ull,
                                0x0115c2f8ull, 0x0115c320ull, 0x0115c2acull, 0x0115c2b4ull,
                                0x0115c2c0ull, 0x0115c52cull, 0x0115c534ull);

                            c->x[0] = (uint64_t)x29_m_b8;
                            c->x[1] = (uint64_t)x29_m_88;
                            t44_call(c, 0x014d4a90ull, 0x0115c540ull);
                            c->x[0] = (uint64_t)x29_m_b8;
                            c->x[1] = 0ull;
                            t44_call(c, 0x014d58f0ull, 0x0115c54cull);
                            float h = v_get_f32(c, 0u);
                            if (h > s10_eps || h < s12_neps) {
                                float s8_h = arm_fmax_f32(h, s14_51);
                                c->x[0] = (uint64_t)(sp_va + 0x130u);
                                c->x[1] = (uint64_t)(sp_va + 0x88u);
                                t44_call(c, 0x0152c6b0ull, 0x0115c56cull);
                                c->x[0] = (uint64_t)(sp_va + 0x130u);
                                c->x[1] = (uint64_t)(sp_va + 0x68u);
                                t44_call(c, 0x0152c710ull, 0x0115c578ull);
                                c->x[0] = (uint64_t)(sp_va + 0x130u);
                                c->x[1] = (uint64_t)(sp_va + 0xb8u);
                                t44_call(c, 0x0152c5f0ull, 0x0115c584ull);
                                c->x[0] = (uint64_t)(sp_va + 0xd0u);
                                c->x[1] = (uint64_t)(sp_va + 0xa8u);
                                t44_call_ext(c, hle_game_0152b4c0, 0x0152b4c0ull, 0x0115c590ull);
                                m_stf32(m, sp_va + 0xb8u, m_ldf32(m, sp_va + 0xa8u) + m_ldf32(m, sp_va + 0xb8u));
                                m_stf32(m, sp_va + 0xc0u, m_ldf32(m, sp_va + 0xb0u) + m_ldf32(m, sp_va + 0xc0u));

                                float max_y = t44_query_max_y_0115bbf0(
                                    c, self, sp_va + 0xb8u, sp_va + 0x58u,
                                    0x0115c5b4ull, 0x0115c5ccull, 0x0115c61cull, 0x0115c640ull);
                                m_stf32(m, sp_va + 0xbcu, max_y);

                                c->x[0] = (uint64_t)x29_m_88;
                                c->x[1] = (uint64_t)(sp_va + 0xe0u);
                                t44_call(c, 0x01f59be0ull, 0x0115c650ull);
                                float cyl_r = v_get_f32(c, 0u);
                                c->x[0] = (uint64_t)x29_m_88;
                                t44_call_ext(c, hle_game_01f59280, 0x01f59280ull, 0x0115c65cull);
                                uint64_t flags2 = ((c->x[0] & 1ull) != 0ull) ? 0x00080100ull : 0x00080080ull;
                                v_setf32_zero_hi(c, 0u, cyl_r);
                                v_setf32_zero_hi(c, 1u, s8_h);
                                c->x[0] = (uint64_t)x19;
                                c->x[1] = (uint64_t)(sp_va + 0xb8u);
                                c->x[2] = flags2;
                                c->x[3] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d1c88u));
                                c->x[4] = 0ull;
                                t44_call(c, 0x0115b680ull, 0x0115c698ull);
                                if ((c->x[0] & 1ull) != 0ull) {
                                    uint32_t cnt = m_ld32(m, x19 + 0x24e8u);
                                    uint32_t arr_c = x19 + 0x24ecu;
                                    int dup = 0;
                                    if (cnt != 0u) {
                                        float px = m_ldf32(m, sp_va + 0xb8u);
                                        float pz = m_ldf32(m, sp_va + 0xc0u);
                                        for (uint32_t i = 0u; i < cnt; ++i) {
                                            uint32_t ep = (i < 0x20u) ? (arr_c + i * 12u) : arr_c;
                                            if (m_ldf32(m, ep) == px && m_ldf32(m, ep + 8u) == pz) {
                                                dup = 1;
                                                break;
                                            }
                                        }
                                    }
                                    if (!dup && cnt <= 0x1fu) {
                                        uint32_t dst = arr_c + cnt * 12u;
                                        m_st32(m, dst + 0u, m_ld32(m, sp_va + 0xb8u));
                                        m_st32(m, dst + 4u, m_ld32(m, sp_va + 0xbcu));
                                        m_st32(m, dst + 8u, m_ld32(m, sp_va + 0xc0u));
                                        m_st32(m, x19 + 0x24e8u, cnt + 1u);
                                    }
                                }
                            }
                            c->x[0] = (uint64_t)(sp_va + 0x130u);
                            t44_call_ext(c, hle_game_0152c0e0, 0x0152c0e0ull, 0x0115cad4ull);
                        } else {
                            c->x[0] = (uint64_t)x29_m_88;
                            t44_call(c, 0x01f59aa0ull, 0x0115c3d4ull);
                            if ((uint32_t)c->x[0] == 1u) {
                                c->x[0] = (uint64_t)(sp_va + 0x130u);
                                t44_call_ext(c, hle_game_0152ba70, 0x0152ba70ull, 0x0115c3e4ull);
                                c->x[0] = (uint64_t)(sp_va + 0xb8u);
                                c->x[1] = (uint64_t)x29_m_88;
                                t44_call(c, 0x014d4a90ull, 0x0115c3f0ull);
                                c->x[0] = (uint64_t)(sp_va + 0x130u);
                                c->x[1] = (uint64_t)x29_m_88;
                                t44_call(c, 0x014d4c00ull, 0x0115c3fcull);

                                t44_mark_box_0115bbf0(
                                    c, sp_va, x19, sp_va + 0x130u,
                                    0x0115c410ull, 0x0115c424ull, 0x0115c42cull, 0x0115c440ull,
                                    0x0115c448ull, 0x0115c454ull, 0x0115c484ull, 0x0115c490ull,
                                    0x0115c4b0ull, 0x0115c4d8ull, 0x0115c464ull, 0x0115c46cull,
                                    0x0115c478ull, 0x0115c870ull, 0x0115c878ull);

                                c->x[0] = (uint64_t)(sp_va + 0xb8u);
                                c->x[1] = 0ull;
                                t44_call(c, 0x014d58f0ull, 0x0115c884ull);
                                float s8_h = v_get_f32(c, 0u);
                                c->x[0] = (uint64_t)(sp_va + 0x130u);
                                c->x[1] = (uint64_t)x29_m_b8;
                                t44_call(c, 0x0152c6b0ull, 0x0115c894ull);
                                c->x[0] = (uint64_t)(sp_va + 0x130u);
                                c->x[1] = (uint64_t)(sp_va + 0x88u);
                                t44_call(c, 0x0152c710ull, 0x0115c8a0ull);
                                c->x[0] = (uint64_t)(sp_va + 0x130u);
                                c->x[1] = (uint64_t)(sp_va + 0x68u);
                                t44_call(c, 0x0152c5f0ull, 0x0115c8acull);
                                c->x[0] = (uint64_t)(sp_va + 0xd0u);
                                c->x[1] = (uint64_t)(sp_va + 0xa8u);
                                t44_call_ext(c, hle_game_0152b4c0, 0x0152b4c0ull, 0x0115c8b8ull);
                                m_stf32(m, sp_va + 0x68u, m_ldf32(m, sp_va + 0xa8u) + m_ldf32(m, sp_va + 0x68u));
                                m_stf32(m, sp_va + 0x70u, m_ldf32(m, sp_va + 0xb0u) + m_ldf32(m, sp_va + 0x70u));

                                float max_y = t44_query_max_y_0115bbf0(
                                    c, self, sp_va + 0x68u, sp_va + 0x58u,
                                    0x0115c8dcull, 0x0115c8f4ull, 0x0115c944ull, 0x0115c968ull);
                                m_stf32(m, sp_va + 0x6cu, max_y);
                                m_stf32(m, sp_va + 0x58u, m_ldf32(m, sp_va + 0x88u) - m_ldf32(m, x29_m_b8 + 0u));
                                m_stf32(m, sp_va + 0x5cu, s8_h);
                                m_stf32(m, sp_va + 0x60u, m_ldf32(m, sp_va + 0x90u) - m_ldf32(m, x29_m_b8 + 8u));

                                c->x[0] = (uint64_t)x19;
                                c->x[1] = (uint64_t)(sp_va + 0x58u);
                                c->x[2] = (uint64_t)m_ldp32(m, 0x042d06b0u);
                                c->x[3] = (uint64_t)(sp_va + 0x68u);
                                c->x[4] = 0x00400080ull;
                                c->x[5] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d1c88u));
                                c->x[6] = 0ull;
                                t44_call(c, 0x01159e40ull, 0x0115c9c0ull);

                                c->x[0] = (uint64_t)(sp_va + 0x130u);
                                t44_call_ext(c, hle_game_0152c0e0, 0x0152c0e0ull, 0x0115cad4ull);
                            }
                        }
                    }
                }
            }
        }
    }
    (void)outer_min;
    (void)outer_max;
#else
    c->x[0] = (uint64_t)(sp_va + 0x110u);
    c->x[1] = (uint64_t)outer_min;
    c->x[2] = (uint64_t)outer_max;
    c->x[3] = (uint64_t)outer_min;
    t44_call_ext(c, hle_game_0152c950, 0x0152c950ull, 0x0115be1cull);

    c->x[0] = (uint64_t)(sp_va + 0x130u);
    c->x[1] = (uint64_t)outer_min;
    c->x[2] = (uint64_t)outer_max;
    c->x[3] = (uint64_t)outer_max;
    t44_call_ext(c, hle_game_0152c950, 0x0152c950ull, 0x0115be38ull);

    c->x[0] = (uint64_t)(sp_va + 0x130u);
    t44_call_ext(c, hle_game_0152c970, 0x0152c970ull, 0x0115be40ull);
    {
        uint32_t r = (uint32_t)c->x[0];
        m_st64(m, sp_va + 0xf0u, m_ld64(m, r + 0u));
        m_st64(m, sp_va + 0xf8u, m_ld64(m, r + 8u));
        c->x[0] = (uint64_t)(sp_va + 0x100u);
        c->x[1] = (uint64_t)(r + 0x10u);
        t44_call_ext(c, hle_game_0152b3a0, 0x0152b3a0ull, 0x0115be5cull);
    }
    c->x[0] = (uint64_t)(sp_va + 0x130u);
    t44_call_ext(c, hle_game_0152c960, 0x0152c960ull, 0x0115be64ull);

    c->x[0] = (uint64_t)(sp_va + 0x110u);
    c->x[1] = (uint64_t)(sp_va + 0xf0u);
    t44_call_ext(c, hle_game_0152c9b0, 0x0152c9b0ull, 0x0115be70ull);
    if ((c->x[0] & 1ull) != 0ull) {
        float s10_eps  = u32_to_f32(0x34000000u);
        float s12_neps = u32_to_f32(0xb4000000u);
        float s11_minh = m_ldf32(m, m_ldp32(m, 0x042d6e00u));
        float s14_51   = u32_to_f32(0x40a33333u);
        uint64_t rtti_vtbl = m_ld64(m, 0x042d1dd0u) + 0x10ull;

        do {
            c->x[0] = (uint64_t)(sp_va + 0x110u);
            t44_call_ext(c, hle_game_0152c9e0, 0x0152c9e0ull, 0x0115bfccull);
            c->x[1] = c->x[0];
            c->x[0] = (uint64_t)(sp_va + 0xe0u);
            t44_call_ext(c, hle_game_0152b3a0, 0x0152b3a0ull, 0x0115bfd8ull);

            uint32_t ux = m_ld32(m, sp_va + 0xe8u) - m_ld32(m, x29_m_100 + 0x10u);
            uint32_t uz = m_ld32(m, sp_va + 0xecu) - m_ld32(m, x29_m_100 + 0x14u);
            if (ux <= 11u && uz <= 11u) {
                uint32_t bit = uz * 12u + ux;
                if (bit <= 0x8fu) {
                    uint32_t w = m_ld32(m, x19 + 0x4c80u + ((bit >> 5) << 2));
                    if ((w & (1u << (bit & 31u))) != 0u && m_ld8(m, x26 + 0x5du) == 0u) {
                        goto next_tile;
                    }
                }
            }

            c->x[0] = (uint64_t)(sp_va + 0xd0u);
            t44_call_ext(c, hle_game_0152b260, 0x0152b260ull, 0x0115c034ull);

            c->x[0] = (uint64_t)(sp_va + 0x188u);
            c->x[1] = 0ull;
            c->x[2] = (uint64_t)(sp_va + 0xe0u);
            c->x[3] = (uint64_t)(sp_va + 0xd0u);
            t44_call_ext(c, hle_game_01a14d00, 0x01a14d00ull, 0x0115c048ull);
            c->x[1] = c->x[0];
            c->x[0] = (uint64_t)x29_m_88;
            t44_call_ext(c, hle_game_01f589b0, 0x01f589b0ull, 0x0115c054ull);

            c->x[0] = (uint64_t)x29_m_88;
            t44_call_ext(c, hle_game_01f58d00, 0x01f58d00ull, 0x0115c05cull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = (uint64_t)(sp_va + 0xb8u);
                c->x[1] = (uint64_t)x29_m_88;
                t44_call_ext(c, hle_game_01a9c290, 0x01a9c290ull, 0x0115c06cull);
                c->x[0] = (uint64_t)(sp_va + 0xb8u);
                t44_call(c, 0x01aa7f80ull, 0x0115c074ull);
                if ((c->x[0] & 1ull) == 0ull) goto destroy_d0;

                c->x[0] = (uint64_t)(sp_va + 0x188u);
                c->x[1] = 0ull;
                c->x[2] = (uint64_t)(sp_va + 0xd0u);
                t44_call(c, 0x0163cc00ull, 0x0115c088ull);
                uint32_t item_hdl_ptr = (uint32_t)c->x[0];

                c->x[0] = (uint64_t)(sp_va + 0xa8u);
                c->x[1] = (uint64_t)item_hdl_ptr;
                c->x[2] = (uint64_t)x26;
                c->x[3] = 0ull;
                t44_call(c, 0x0103fd80ull, 0x0115c0a0ull);
                uint32_t x28_act = m_ldp32(m, sp_va + 0xa8u);
                if (x28_act != 0u) {
                    uint32_t guard_va = m_ldp32(m, 0x042d6e08u);
                    if ((t44_ldarb(m, guard_va) & 1u) == 0u) {
                        c->x[0] = (uint64_t)guard_va;
                        t44_call(c, 0x0320e3e0ull, 0x0115bfa0ull);
                        if ((uint32_t)c->x[0] != 0u) {
                            m_st64(m, m_ldp32(m, 0x042d6e10u), rtti_vtbl);
                            c->x[0] = (uint64_t)m_ldp32(m, 0x042d6e08u);
                            t44_call(c, 0x0320e3f0ull, 0x0115bfc0ull);
                        }
                    }
                    uint64_t fn = m_ld64(m, m_ldp32(m, x28_act) + 0x20u);
                    c->x[0] = (uint64_t)x28_act;
                    c->x[1] = (uint64_t)m_ldp32(m, 0x042d6e10u);
                    t44_call(c, fn, 0x0115c0d0ull);
                    if ((c->x[0] & 1ull) == 0ull) m_st8(m, sp_va + 0xb1u, 0u);
                }

                c->x[0] = (uint64_t)(sp_va + 0x130u);
                t44_call_ext(c, hle_game_0152ba70, 0x0152ba70ull, 0x0115c0e0ull);
                c->x[0] = (uint64_t)(sp_va + 0xb8u);
                c->x[1] = (uint64_t)(sp_va + 0x130u);
                t44_call(c, 0x01aafb60ull, 0x0115c0ecull);

                t44_mark_box_0115bbf0(
                    c, sp_va, x19, sp_va + 0x130u,
                    0x0115c100ull, 0x0115c114ull, 0x0115c11cull, 0x0115c130ull,
                    0x0115c138ull, 0x0115c144ull, 0x0115c174ull, 0x0115c180ull,
                    0x0115c1a0ull, 0x0115c1c8ull, 0x0115c154ull, 0x0115c15cull,
                    0x0115c168ull, 0x0115c374ull, 0x0115c37cull);

                uint32_t act_ok = m_ldp32(m, sp_va + 0xa8u);
                if (act_ok != 0u && m_ld8(m, sp_va + 0xb0u) != 0u && m_ld8(m, sp_va + 0xb1u) != 0u) {
                    uint32_t col_obj = act_ok + 0x468u;
                    c->x[0] = (uint64_t)col_obj;
                    c->x[1] = (uint64_t)m_ld32(m, x26 + 4u);
                    t44_call(c, 0x01170fd0ull, 0x0115c3a4ull);
                    if ((c->x[0] & 1ull) != 0ull) {
                        c->x[0] = (uint64_t)x29_m_88;
                        t44_call(c, 0x01f59aa0ull, 0x0115c3b0ull);
                        uint32_t k = (uint32_t)c->x[0];
                        if (k == 1u) {
                            c->x[0] = (uint64_t)col_obj;
                            c->x[1] = (uint64_t)x19;
                            c->x[2] = (uint64_t)item_hdl_ptr;
                            t44_call_ext(c, hle_game_011714b0, 0x011714b0ull, 0x0115c3c8ull);
                        } else {
                            c->x[0] = (uint64_t)x29_m_88;
                            t44_call(c, 0x01f59aa0ull, 0x0115c9ccull);
                            if ((uint32_t)c->x[0] == 4u) {
                                c->x[0] = (uint64_t)col_obj;
                                c->x[1] = (uint64_t)x19;
                                c->x[2] = (uint64_t)item_hdl_ptr;
                                t44_call(c, 0x01171520ull, 0x0115c9e4ull);
                            } else {
                                c->x[0] = (uint64_t)x29_m_88;
                                t44_call(c, 0x01f59aa0ull, 0x0115ca34ull);
                                if ((uint32_t)c->x[0] == 3u) {
                                    c->x[0] = (uint64_t)col_obj;
                                    c->x[1] = (uint64_t)x19;
                                    c->x[2] = (uint64_t)item_hdl_ptr;
                                    t44_call(c, 0x01171590ull, 0x0115ca4cull);
                                }
                            }
                        }
                    }
                } else {
                    c->x[0] = (uint64_t)(sp_va + 0xb8u);
                    t44_call(c, 0x01aa9460ull, 0x0115c704ull);
                    float s8_h = v_get_f32(c, 0u);
                    if (s8_h > s10_eps || s8_h < s12_neps) {
                        c->x[0] = (uint64_t)(sp_va + 0x130u);
                        c->x[1] = (uint64_t)x29_m_b8;
                        t44_call(c, 0x0152c6b0ull, 0x0115c724ull);
                        c->x[0] = (uint64_t)(sp_va + 0x130u);
                        c->x[1] = (uint64_t)(sp_va + 0x88u);
                        t44_call(c, 0x0152c710ull, 0x0115c730ull);
                        c->x[0] = (uint64_t)(sp_va + 0x130u);
                        c->x[1] = (uint64_t)(sp_va + 0x68u);
                        t44_call(c, 0x0152c5f0ull, 0x0115c73cull);
                        c->x[0] = (uint64_t)(sp_va + 0xd0u);
                        c->x[1] = (uint64_t)(sp_va + 0x58u);
                        t44_call_ext(c, hle_game_0152b4c0, 0x0152b4c0ull, 0x0115c748ull);
                        m_stf32(m, sp_va + 0x68u, m_ldf32(m, sp_va + 0x58u) + m_ldf32(m, sp_va + 0x68u));
                        m_stf32(m, sp_va + 0x70u, m_ldf32(m, sp_va + 0x60u) + m_ldf32(m, sp_va + 0x70u));

                        float max_y = t44_query_max_y_0115bbf0(
                            c, self, sp_va + 0x68u, sp_va + 0x48u,
                            0x0115c76cull, 0x0115c784ull, 0x0115c7d4ull, 0x0115c7f8ull);
                        float sx = m_ldf32(m, sp_va + 0x88u) - m_ldf32(m, x29_m_b8 + 0u);
                        float sz = m_ldf32(m, sp_va + 0x90u) - m_ldf32(m, x29_m_b8 + 8u);
                        float sy = (s8_h < s11_minh) ? s11_minh : s8_h;
                        m_stf32(m, sp_va + 0x48u, sx);
                        m_stf32(m, sp_va + 0x4cu, sy);
                        m_stf32(m, sp_va + 0x50u, sz);
                        m_stf32(m, sp_va + 0x6cu, max_y);

                        c->x[0] = (uint64_t)x29_m_88;
                        t44_call(c, 0x01f59aa0ull, 0x0115c82cull);
                        if ((uint32_t)c->x[0] == 1u) {
                            c->x[0] = (uint64_t)x19;
                            c->x[1] = (uint64_t)(sp_va + 0x48u);
                            c->x[2] = (uint64_t)m_ldp32(m, 0x042d06b0u);
                            c->x[3] = (uint64_t)(sp_va + 0x68u);
                            c->x[4] = 0x00100080ull;
                            c->x[5] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d1c88u));
                            c->x[6] = 0ull;
                            t44_call(c, 0x01159e40ull, 0x0115c864ull);
                        } else {
                            c->x[0] = (uint64_t)x29_m_88;
                            t44_call(c, 0x01f59aa0ull, 0x0115c9f0ull);
                            if ((uint32_t)c->x[0] == 4u) {
                                c->x[0] = (uint64_t)x19;
                                c->x[1] = (uint64_t)(sp_va + 0x48u);
                                c->x[2] = (uint64_t)m_ldp32(m, 0x042d06b0u);
                                c->x[3] = (uint64_t)(sp_va + 0x68u);
                                c->x[4] = 0x00100080ull;
                                c->x[5] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d1c88u));
                                c->x[6] = 0ull;
                                t44_call(c, 0x0115a400ull, 0x0115ca28ull);
                            } else {
                                c->x[0] = (uint64_t)x29_m_88;
                                t44_call(c, 0x01f59aa0ull, 0x0115ca58ull);
                                if ((uint32_t)c->x[0] == 3u) {
                                    c->x[0] = (uint64_t)x19;
                                    c->x[1] = (uint64_t)(sp_va + 0x48u);
                                    c->x[2] = (uint64_t)m_ldp32(m, 0x042d06b0u);
                                    c->x[3] = (uint64_t)(sp_va + 0x68u);
                                    c->x[4] = 0x00100080ull;
                                    c->x[5] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d1c88u));
                                    c->x[6] = 0ull;
                                    t44_call(c, 0x0115aa80ull, 0x0115ca90ull);
                                }
                            }
                        }
                    }
                }
                c->x[0] = (uint64_t)(sp_va + 0x130u);
                t44_call_ext(c, hle_game_0152c0e0, 0x0152c0e0ull, 0x0115ca98ull);
                c->x[0] = (uint64_t)(sp_va + 0xa8u);
                t44_call_ext(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x0115caa0ull);
            } else {
                c->x[0] = (uint64_t)x29_m_88;
                t44_call_ext(c, hle_game_01f58f20, 0x01f58f20ull, 0x0115c21cull);
                if ((c->x[0] & 1ull) == 0ull) goto destroy_d0;

                c->x[0] = (uint64_t)x29_m_88;
                t44_call(c, 0x01f59aa0ull, 0x0115c228ull);
                if ((uint32_t)c->x[0] == 2u) {
                    c->x[0] = (uint64_t)(sp_va + 0x130u);
                    t44_call_ext(c, hle_game_0152ba70, 0x0152ba70ull, 0x0115c238ull);
                    c->x[0] = (uint64_t)(sp_va + 0x130u);
                    c->x[1] = (uint64_t)x29_m_88;
                    t44_call(c, 0x014d4c00ull, 0x0115c244ull);

                    t44_mark_box_0115bbf0(
                        c, sp_va, x19, sp_va + 0x130u,
                        0x0115c258ull, 0x0115c26cull, 0x0115c274ull, 0x0115c288ull,
                        0x0115c290ull, 0x0115c29cull, 0x0115c2ccull, 0x0115c2d8ull,
                        0x0115c2f8ull, 0x0115c320ull, 0x0115c2acull, 0x0115c2b4ull,
                        0x0115c2c0ull, 0x0115c52cull, 0x0115c534ull);

                    c->x[0] = (uint64_t)x29_m_b8;
                    c->x[1] = (uint64_t)x29_m_88;
                    t44_call(c, 0x014d4a90ull, 0x0115c540ull);
                    c->x[0] = (uint64_t)x29_m_b8;
                    c->x[1] = 0ull;
                    t44_call(c, 0x014d58f0ull, 0x0115c54cull);
                    float h = v_get_f32(c, 0u);
                    if (h > s10_eps || h < s12_neps) {
                        float s8_h = arm_fmax_f32(h, s14_51);
                        c->x[0] = (uint64_t)(sp_va + 0x130u);
                        c->x[1] = (uint64_t)(sp_va + 0x88u);
                        t44_call(c, 0x0152c6b0ull, 0x0115c56cull);
                        c->x[0] = (uint64_t)(sp_va + 0x130u);
                        c->x[1] = (uint64_t)(sp_va + 0x68u);
                        t44_call(c, 0x0152c710ull, 0x0115c578ull);
                        c->x[0] = (uint64_t)(sp_va + 0x130u);
                        c->x[1] = (uint64_t)(sp_va + 0xb8u);
                        t44_call(c, 0x0152c5f0ull, 0x0115c584ull);
                        c->x[0] = (uint64_t)(sp_va + 0xd0u);
                        c->x[1] = (uint64_t)(sp_va + 0xa8u);
                        t44_call_ext(c, hle_game_0152b4c0, 0x0152b4c0ull, 0x0115c590ull);
                        m_stf32(m, sp_va + 0xb8u, m_ldf32(m, sp_va + 0xa8u) + m_ldf32(m, sp_va + 0xb8u));
                        m_stf32(m, sp_va + 0xc0u, m_ldf32(m, sp_va + 0xb0u) + m_ldf32(m, sp_va + 0xc0u));

                        float max_y = t44_query_max_y_0115bbf0(
                            c, self, sp_va + 0xb8u, sp_va + 0x58u,
                            0x0115c5b4ull, 0x0115c5ccull, 0x0115c61cull, 0x0115c640ull);
                        m_stf32(m, sp_va + 0xbcu, max_y);

                        c->x[0] = (uint64_t)x29_m_88;
                        c->x[1] = (uint64_t)(sp_va + 0xe0u);
                        t44_call(c, 0x01f59be0ull, 0x0115c650ull);
                        float cyl_r = v_get_f32(c, 0u);
                        c->x[0] = (uint64_t)x29_m_88;
                        t44_call_ext(c, hle_game_01f59280, 0x01f59280ull, 0x0115c65cull);
                        uint64_t flags2 = ((c->x[0] & 1ull) != 0ull) ? 0x00080100ull : 0x00080080ull;
                        v_setf32_zero_hi(c, 0u, cyl_r);
                        v_setf32_zero_hi(c, 1u, s8_h);
                        c->x[0] = (uint64_t)x19;
                        c->x[1] = (uint64_t)(sp_va + 0xb8u);
                        c->x[2] = flags2;
                        c->x[3] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d1c88u));
                        c->x[4] = 0ull;
                        t44_call(c, 0x0115b680ull, 0x0115c698ull);
                        if ((c->x[0] & 1ull) != 0ull) {
                            uint32_t cnt = m_ld32(m, x19 + 0x24e8u);
                            uint32_t arr = x19 + 0x24ecu;
                            int dup = 0;
                            if (cnt != 0u) {
                                float px = m_ldf32(m, sp_va + 0xb8u);
                                float pz = m_ldf32(m, sp_va + 0xc0u);
                                for (uint32_t i = 0u; i < cnt; ++i) {
                                    uint32_t ep = (i < 0x20u) ? (arr + i * 12u) : arr;
                                    if (m_ldf32(m, ep) == px && m_ldf32(m, ep + 8u) == pz) {
                                        dup = 1;
                                        break;
                                    }
                                }
                            }
                            if (!dup && cnt <= 0x1fu) {
                                uint32_t dst = arr + cnt * 12u;
                                m_st32(m, dst + 0u, m_ld32(m, sp_va + 0xb8u));
                                m_st32(m, dst + 4u, m_ld32(m, sp_va + 0xbcu));
                                m_st32(m, dst + 8u, m_ld32(m, sp_va + 0xc0u));
                                m_st32(m, x19 + 0x24e8u, cnt + 1u);
                            }
                        }
                    }
                    c->x[0] = (uint64_t)(sp_va + 0x130u);
                    t44_call_ext(c, hle_game_0152c0e0, 0x0152c0e0ull, 0x0115cad4ull);
                } else {
                    c->x[0] = (uint64_t)x29_m_88;
                    t44_call(c, 0x01f59aa0ull, 0x0115c3d4ull);
                    if ((uint32_t)c->x[0] == 1u) {
                        c->x[0] = (uint64_t)(sp_va + 0x130u);
                        t44_call_ext(c, hle_game_0152ba70, 0x0152ba70ull, 0x0115c3e4ull);
                        c->x[0] = (uint64_t)(sp_va + 0xb8u);
                        c->x[1] = (uint64_t)x29_m_88;
                        t44_call(c, 0x014d4a90ull, 0x0115c3f0ull);
                        c->x[0] = (uint64_t)(sp_va + 0x130u);
                        c->x[1] = (uint64_t)x29_m_88;
                        t44_call(c, 0x014d4c00ull, 0x0115c3fcull);

                        t44_mark_box_0115bbf0(
                            c, sp_va, x19, sp_va + 0x130u,
                            0x0115c410ull, 0x0115c424ull, 0x0115c42cull, 0x0115c440ull,
                            0x0115c448ull, 0x0115c454ull, 0x0115c484ull, 0x0115c490ull,
                            0x0115c4b0ull, 0x0115c4d8ull, 0x0115c464ull, 0x0115c46cull,
                            0x0115c478ull, 0x0115c870ull, 0x0115c878ull);

                        c->x[0] = (uint64_t)(sp_va + 0xb8u);
                        c->x[1] = 0ull;
                        t44_call(c, 0x014d58f0ull, 0x0115c884ull);
                        float s8_h = v_get_f32(c, 0u);
                        c->x[0] = (uint64_t)(sp_va + 0x130u);
                        c->x[1] = (uint64_t)x29_m_b8;
                        t44_call(c, 0x0152c6b0ull, 0x0115c894ull);
                        c->x[0] = (uint64_t)(sp_va + 0x130u);
                        c->x[1] = (uint64_t)(sp_va + 0x88u);
                        t44_call(c, 0x0152c710ull, 0x0115c8a0ull);
                        c->x[0] = (uint64_t)(sp_va + 0x130u);
                        c->x[1] = (uint64_t)(sp_va + 0x68u);
                        t44_call(c, 0x0152c5f0ull, 0x0115c8acull);
                        c->x[0] = (uint64_t)(sp_va + 0xd0u);
                        c->x[1] = (uint64_t)(sp_va + 0xa8u);
                        t44_call_ext(c, hle_game_0152b4c0, 0x0152b4c0ull, 0x0115c8b8ull);
                        m_stf32(m, sp_va + 0x68u, m_ldf32(m, sp_va + 0xa8u) + m_ldf32(m, sp_va + 0x68u));
                        m_stf32(m, sp_va + 0x70u, m_ldf32(m, sp_va + 0xb0u) + m_ldf32(m, sp_va + 0x70u));

                        float max_y = t44_query_max_y_0115bbf0(
                            c, self, sp_va + 0x68u, sp_va + 0x58u,
                            0x0115c8dcull, 0x0115c8f4ull, 0x0115c944ull, 0x0115c968ull);
                        m_stf32(m, sp_va + 0x6cu, max_y);
                        m_stf32(m, sp_va + 0x58u, m_ldf32(m, sp_va + 0x88u) - m_ldf32(m, x29_m_b8 + 0u));
                        m_stf32(m, sp_va + 0x5cu, s8_h);
                        m_stf32(m, sp_va + 0x60u, m_ldf32(m, sp_va + 0x90u) - m_ldf32(m, x29_m_b8 + 8u));

                        c->x[0] = (uint64_t)x19;
                        c->x[1] = (uint64_t)(sp_va + 0x58u);
                        c->x[2] = (uint64_t)m_ldp32(m, 0x042d06b0u);
                        c->x[3] = (uint64_t)(sp_va + 0x68u);
                        c->x[4] = 0x00400080ull;
                        c->x[5] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d1c88u));
                        c->x[6] = 0ull;
                        t44_call(c, 0x01159e40ull, 0x0115c9c0ull);

                        c->x[0] = (uint64_t)(sp_va + 0x130u);
                        t44_call_ext(c, hle_game_0152c0e0, 0x0152c0e0ull, 0x0115cad4ull);
                    }
                }
            }

        destroy_d0:
            c->x[0] = (uint64_t)(sp_va + 0xd0u);
            t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x0115cadcull);
        next_tile:
            c->x[0] = (uint64_t)(sp_va + 0xe0u);
            t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x0115cae4ull);
            c->x[0] = (uint64_t)(sp_va + 0x110u);
            t44_call_ext(c, hle_game_0152c970, 0x0152c970ull, 0x0115caecull);
            c->x[0] = (uint64_t)(sp_va + 0x110u);
            c->x[1] = (uint64_t)(sp_va + 0xf0u);
            t44_call_ext(c, hle_game_0152c9b0, 0x0152c9b0ull, 0x0115caf8ull);
        } while ((c->x[0] & 1ull) != 0ull);
    }

    c->x[0] = (uint64_t)(sp_va + 0xf0u);
    t44_call_ext(c, hle_game_0152c960, 0x0152c960ull, 0x0115cb04ull);
    c->x[0] = (uint64_t)(sp_va + 0x110u);
    t44_call_ext(c, hle_game_0152c960, 0x0152c960ull, 0x0115cb10ull);
#endif

    t44_call(c, 0x01880a10ull, 0x0115cb14ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)(sp_va + 0xf0u);
        t44_call_ext(c, hle_game_01a13760, 0x01a13760ull, 0x0115cb20ull);
        m_st64(m, sp_va + 0xf0u, m_ld64(m, 0x042d6df8u) + 0x10ull);

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
        {
            int32_t min_x = (int32_t)m_ld32(m, x29_m_100 + 0x10u);
            int32_t min_z = (int32_t)m_ld32(m, x29_m_100 + 0x14u);
            int32_t max_x = (int32_t)m_ld32(m, x29_m_100 + 0x20u);
            int32_t max_z = (int32_t)m_ld32(m, x29_m_100 + 0x24u);
            if (min_x <= max_x && min_z <= max_z) {
                uint64_t vt_upos = m_ld64(m, 0x042e4368u) + 0x10ull;
                uint32_t w28_h   = m_ld32(m, m_ldp32(m, 0x042d6e00u));
                uint32_t x23_box = x19 + 0x4cd0u;
                uint32_t arg_id  = m_ld32(m, x26);
                for (int32_t tz = min_z; tz <= max_z; ++tz) {
                    for (int32_t tx = min_x; tx <= max_x; ++tx) {
                        m_st64(m, sp_va + 0x130u, vt_upos);
                        m_st32(m, sp_va + 0x138u, (uint32_t)tx);
                        m_st32(m, sp_va + 0x13cu, (uint32_t)tz);

                        c->x[0] = (uint64_t)(sp_va + 0xf0u);
                        c->x[1] = (uint64_t)(sp_va + 0x130u);
                        c->x[2] = (uint64_t)arg_id;
                        t44_call_ext(c, hle_game_0163d660, 0x0163d660ull, 0x0115cbecull);
                        if ((c->x[0] & 1ull) != 0ull) {
                            uint32_t dx = (uint32_t)tx - (uint32_t)min_x;
                            uint32_t dz = (uint32_t)tz - (uint32_t)min_z;
                            if (dx <= 11u && dz <= 11u) {
                                uint32_t bit = dz * 12u + dx;
                                if (bit <= 0x8fu) {
                                    uint32_t woff = x19 + 0x4c80u + ((bit >> 5) << 2);
                                    m_st32(m, woff, m_ld32(m, woff) | (1u << (bit & 31u)));
                                }
                            }
                            c->x[0] = (uint64_t)(sp_va + 0x130u);
                            c->x[1] = (uint64_t)(sp_va + 0x88u);
                            t44_call_ext(c, hle_game_0152b4c0, 0x0152b4c0ull, 0x0115cc48ull);
                            c->x[0] = (uint64_t)(sp_va + 0x130u);
                            c->x[1] = (uint64_t)(sp_va + 0x68u);
                            t44_call(c, 0x0152b530ull, 0x0115cc54ull);
                            c->x[0] = (uint64_t)(sp_va + 0x130u);
                            c->x[1] = (uint64_t)(sp_va + 0xb8u);
                            t44_call(c, 0x0152b5a0ull, 0x0115cc60ull);

                            float max_y = t44_query_max_y_0115bbf0(
                                c, self, sp_va + 0xb8u, sp_va + 0xe0u,
                                0x0115cc64ull, 0x0115cc7cull, 0x0115ccc4ull, 0x0115cce8ull);
                            m_stf32(m, sp_va + 0xbcu, max_y);
                            m_stf32(m, sp_va + 0xe0u, m_ldf32(m, sp_va + 0x68u) - m_ldf32(m, sp_va + 0x88u));
                            m_st32(m,  sp_va + 0xe4u, w28_h);
                            m_stf32(m, sp_va + 0xe8u, m_ldf32(m, sp_va + 0x70u) - m_ldf32(m, sp_va + 0x90u));

                            c->x[0] = (uint64_t)x19;
                            c->x[1] = (uint64_t)(sp_va + 0xe0u);
                            c->x[2] = (uint64_t)m_ldp32(m, 0x042d06b0u);
                            c->x[3] = (uint64_t)(sp_va + 0xb8u);
                            c->x[4] = 0x00100080ull;
                            c->x[5] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d1c88u));
                            c->x[6] = 0ull;
                            t44_call(c, 0x01159e40ull, 0x0115cd40ull);

                            if (m_ld8(m, x26 + 0x2du) != 0u) {
                                c->x[0] = (uint64_t)x23_box;
                                c->x[1] = (uint64_t)(sp_va + 0x130u);
                                t44_call(c, 0x0152c770ull, 0x0115cd54ull);
                                if ((c->x[0] & 1ull) != 0ull) {
                                    m_st8(m, x26 + 0x5cu, 1u);
                                }
                            }
                        }
                    }
                }
            }
        }
#else
        c->x[0] = (uint64_t)x29_m_b8;
        c->x[1] = (uint64_t)outer_min;
        c->x[2] = (uint64_t)outer_max;
        c->x[3] = (uint64_t)outer_min;
        t44_call_ext(c, hle_game_0152c950, 0x0152c950ull, 0x0115cb48ull);

        c->x[0] = (uint64_t)(sp_va + 0x130u);
        c->x[1] = (uint64_t)outer_min;
        c->x[2] = (uint64_t)outer_max;
        c->x[3] = (uint64_t)outer_max;
        t44_call_ext(c, hle_game_0152c950, 0x0152c950ull, 0x0115cb5cull);

        c->x[0] = (uint64_t)(sp_va + 0x130u);
        t44_call_ext(c, hle_game_0152c970, 0x0152c970ull, 0x0115cb64ull);
        {
            uint32_t r = (uint32_t)c->x[0];
            m_st64(m, sp_va + 0x110u, m_ld64(m, r + 0u));
            m_st64(m, sp_va + 0x118u, m_ld64(m, r + 8u));
            c->x[0] = (uint64_t)(sp_va + 0x120u);
            c->x[1] = (uint64_t)(r + 0x10u);
            t44_call_ext(c, hle_game_0152b3a0, 0x0152b3a0ull, 0x0115cb7cull);
        }
        c->x[0] = (uint64_t)(sp_va + 0x130u);
        t44_call_ext(c, hle_game_0152c960, 0x0152c960ull, 0x0115cb84ull);

        c->x[0] = (uint64_t)x29_m_b8;
        c->x[1] = (uint64_t)(sp_va + 0x110u);
        t44_call_ext(c, hle_game_0152c9b0, 0x0152c9b0ull, 0x0115cb90ull);
        if ((c->x[0] & 1ull) != 0ull) {
            uint32_t w28_h = m_ld32(m, m_ldp32(m, 0x042d6e00u));
            uint32_t x23_box = x19 + 0x4cd0u;
            do {
                c->x[0] = (uint64_t)x29_m_b8;
                t44_call_ext(c, hle_game_0152c9e0, 0x0152c9e0ull, 0x0115cbc4ull);
                c->x[1] = c->x[0];
                c->x[0] = (uint64_t)(sp_va + 0x130u);
                t44_call_ext(c, hle_game_0152b3a0, 0x0152b3a0ull, 0x0115cbd0ull);

                uint32_t ux_val = m_ld32(m, sp_va + 0x138u);
                uint32_t uz_val = m_ld32(m, sp_va + 0x13cu);
                uint32_t min_x = m_ld32(m, x29_m_100 + 0x10u);
                uint32_t min_z = m_ld32(m, x29_m_100 + 0x14u);

                c->x[0] = (uint64_t)(sp_va + 0xf0u);
                c->x[1] = (uint64_t)(sp_va + 0x130u);
                c->x[2] = (uint64_t)m_ld32(m, x26);
                t44_call_ext(c, hle_game_0163d660, 0x0163d660ull, 0x0115cbecull);
                if ((c->x[0] & 1ull) != 0ull) {
                    uint32_t dx = ux_val - min_x;
                    uint32_t dz = uz_val - min_z;
                    if (dx <= 11u && dz <= 11u) {
                        uint32_t bit = dz * 12u + dx;
                        if (bit <= 0x8fu) {
                            uint32_t woff = x19 + 0x4c80u + ((bit >> 5) << 2);
                            m_st32(m, woff, m_ld32(m, woff) | (1u << (bit & 31u)));
                        }
                    }
                    c->x[0] = (uint64_t)(sp_va + 0x130u);
                    c->x[1] = (uint64_t)(sp_va + 0x88u);
                    t44_call_ext(c, hle_game_0152b4c0, 0x0152b4c0ull, 0x0115cc48ull);
                    c->x[0] = (uint64_t)(sp_va + 0x130u);
                    c->x[1] = (uint64_t)(sp_va + 0x68u);
                    t44_call(c, 0x0152b530ull, 0x0115cc54ull);
                    c->x[0] = (uint64_t)(sp_va + 0x130u);
                    c->x[1] = (uint64_t)(sp_va + 0xb8u);
                    t44_call(c, 0x0152b5a0ull, 0x0115cc60ull);

                    float max_y = t44_query_max_y_0115bbf0(
                        c, self, sp_va + 0xb8u, sp_va + 0xe0u,
                        0x0115cc64ull, 0x0115cc7cull, 0x0115ccc4ull, 0x0115cce8ull);
                    m_stf32(m, sp_va + 0xbcu, max_y);
                    m_stf32(m, sp_va + 0xe0u, m_ldf32(m, sp_va + 0x68u) - m_ldf32(m, sp_va + 0x88u));
                    m_st32(m,  sp_va + 0xe4u, w28_h);
                    m_stf32(m, sp_va + 0xe8u, m_ldf32(m, sp_va + 0x70u) - m_ldf32(m, sp_va + 0x90u));

                    c->x[0] = (uint64_t)x19;
                    c->x[1] = (uint64_t)(sp_va + 0xe0u);
                    c->x[2] = (uint64_t)m_ldp32(m, 0x042d06b0u);
                    c->x[3] = (uint64_t)(sp_va + 0xb8u);
                    c->x[4] = 0x00100080ull;
                    c->x[5] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d1c88u));
                    c->x[6] = 0ull;
                    t44_call(c, 0x01159e40ull, 0x0115cd40ull);

                    if (m_ld8(m, x26 + 0x2du) != 0u) {
                        c->x[0] = (uint64_t)x23_box;
                        c->x[1] = (uint64_t)(sp_va + 0x130u);
                        t44_call(c, 0x0152c770ull, 0x0115cd54ull);
                        if ((c->x[0] & 1ull) != 0ull) {
                            m_st8(m, x26 + 0x5cu, 1u);
                        }
                    }
                }
                c->x[0] = (uint64_t)(sp_va + 0x130u);
                t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x0115cd68ull);
                c->x[0] = (uint64_t)x29_m_b8;
                t44_call_ext(c, hle_game_0152c970, 0x0152c970ull, 0x0115cd70ull);
                c->x[0] = (uint64_t)x29_m_b8;
                c->x[1] = (uint64_t)(sp_va + 0x110u);
                t44_call_ext(c, hle_game_0152c9b0, 0x0152c9b0ull, 0x0115cd7cull);
            } while ((c->x[0] & 1ull) != 0ull);
        }
        c->x[0] = (uint64_t)(sp_va + 0x110u);
        t44_call_ext(c, hle_game_0152c960, 0x0152c960ull, 0x0115cd88ull);
        c->x[0] = (uint64_t)x29_m_b8;
        t44_call_ext(c, hle_game_0152c960, 0x0152c960ull, 0x0115cd90ull);
#endif
        c->x[0] = (uint64_t)(sp_va + 0xf0u);
        t44_call_ext(c, hle_game_01a13820, 0x01a13820ull, 0x0115cd98ull);
    }

final_cleanup:
    c->x[0] = (uint64_t)(sp_va + 0x188u);
    t44_call_ext(c, hle_game_01a13820, 0x01a13820ull, 0x0115bf4cull);
    c->x[0] = (uint64_t)x29_m_100;
    t44_call_ext(c, hle_game_0152c0e0, 0x0152c0e0ull, 0x0115bf54ull);
    c->x[0] = (uint64_t)x29_m_d8;
    t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x0115bf5cull);
    c->x[0] = (uint64_t)x29_m_c8;
    t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x0115bf64ull);
    c->sp = saved_sp;
}

// Exact ARM64 min3/max3 spread helper (matches fcmp/fcsel mi & gt verbatim)
static inline float t44_spread3(float a, float b, float c_val) {
    float lo_ac = (a < c_val) ? a : c_val;
    float hi_ac = (a > c_val) ? a : c_val;
    float lo_bc = (b < c_val) ? b : c_val;
    float hi_bc = (b > c_val) ? b : c_val;
    float lo    = (a < b) ? lo_ac : lo_bc;
    float hi    = (a > b) ? hi_ac : hi_bc;
    return hi - lo;
}

// G2.3: 0x01174fd0 (188i): FieldCol::addEdgeWallNorth
ACNH_HOT void hle_game_01174fd0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t x20 = (uint32_t)c->x[2];
    uint32_t x22 = (uint32_t)c->x[3];
    uint32_t x4  = (uint32_t)c->x[4];
    uint32_t w5  = (uint32_t)c->x[5];
    uint32_t w6  = (uint32_t)c->x[6];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0xa0ull);
    c->sp = (uint64_t)sp_va;
    uint32_t x29_m_40 = sp_va + 0x50u;
    uint32_t x29_m_28 = sp_va + 0x68u;
    m_st32(m, x29_m_28, w6);

    uint32_t w23 = 3u;
    uint32_t sw = w5 - 1u;
    if (sw <= 3u) {
        if (sw == 0u) {
            w23 = 3u;
            goto emit_wall;
        } else if (sw == 1u) {
            w23 = 2u;
            goto emit_wall;
        } else if (sw == 2u) {
            w23 = 5u;
            goto emit_wall;
        } else {
            // sw == 3 (w5 == 4)
            float s2 = m_ldf32(m, x20 + 4u);
            float s3 = m_ldf32(m, x20 + 8u);
            float s1 = m_ldf32(m, x22 + 4u);
            float s0 = m_ldf32(m, x22 + 8u);
            float d0 = s0 - s2;
            float d1 = s1 - s3;
            if (d0 > 1.25f || d1 > 1.25f) goto emit_cliff;
            float sp3 = t44_spread3(m_ldf32(m, x20), s2, s3);
            if (sp3 < m_ldf32(m, x21 + 0x28u)) {
                w23 = (!(d1 < -1.25f) && !(d0 < -1.25f)) ? 2u : 1u;
                goto emit_wall;
            }
            w23 = 2u;
            goto emit_wall;
        }
    } else {
        float s4 = m_ldf32(m, x20 + 4u);
        float s5 = m_ldf32(m, x20 + 8u);
        float s0 = m_ldf32(m, x22 + 4u);
        float s1 = m_ldf32(m, x22 + 8u);
        float d3 = s1 - s4;
        float d2 = s0 - s5;
        if (d3 > 1.25f || d2 > 1.25f) goto emit_cliff;
        float sp3 = t44_spread3(m_ldf32(m, x20), s4, s5);
        float thresh = m_ldf32(m, x21 + 0x28u);
        if (!(sp3 < thresh)) goto done;
        if (d3 < -1.25f || d2 < -1.25f) {
            w23 = 1u;
            goto emit_wall;
        }
        float sp3_nb = t44_spread3(m_ldf32(m, x22), s0, s1);
        if (sp3_nb < thresh) goto done;
        w23 = 2u;
        goto emit_wall;
    }

emit_wall:
    c->x[0] = (uint64_t)x4;
    c->x[1] = (uint64_t)x29_m_40;
    t44_call_ext(c, hle_game_0152b4c0, 0x0152b4c0ull, 0x01175094ull);
    m_st32(m, x29_m_40 + 4u, 0u);
    {
        float s0 = m_ldf32(m, x21 + 0x20u);
        float s2 = m_ldf32(m, x29_m_40 + 0u) + s0;
        float s1 = s0 + m_ldf32(m, x29_m_40 + 8u);
        float s0_l = s2 - s0;
        uint32_t w9 = m_ld32(m, x20 + 4u);
        uint32_t w8 = m_ld32(m, x20 + 8u);
        m_stf32(m, sp_va + 0x40u, s2);
        m_st32(m,  sp_va + 0x44u, w8);
        m_stf32(m, sp_va + 0x48u, s1);
        m_stf32(m, sp_va + 0x30u, s0_l);
        m_st32(m,  sp_va + 0x34u, w9);
        m_stf32(m, sp_va + 0x38u, s1);
        m_stf32(m, sp_va + 0x20u, s0_l);
        m_st32(m,  sp_va + 0x24u, w9);
        m_stf32(m, sp_va + 0x28u, s1);
        m_stf32(m, sp_va + 0x10u, s2);
        m_st32(m,  sp_va + 0x14u, w8);
        m_stf32(m, sp_va + 0x18u, s1);
        m_st8(m, sp_va + 8u, 0u);
        m_st8(m, sp_va + 0u, 0u);

        uint64_t mask5 = (w23 == 3u) ? 0x10ull : ((w23 == 5u) ? 0x400ull : 8ull);
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(sp_va + 0x40u);
        c->x[2] = (uint64_t)(sp_va + 0x30u);
        c->x[3] = (uint64_t)(sp_va + 0x20u);
        c->x[4] = (uint64_t)(sp_va + 0x10u);
        c->x[5] = mask5;
        c->x[6] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d1c88u));
        c->x[7] = 0ull;
        t44_call_ext(c, hle_game_01176b10, 0x01176b10ull, 0x01175258ull);
    }
    goto done;

emit_cliff:
    c->x[0] = (uint64_t)x4;
    c->x[1] = (uint64_t)x29_m_40;
    t44_call_ext(c, hle_game_0152b4c0, 0x0152b4c0ull, 0x01175158ull);
    m_st32(m, x29_m_40 + 4u, 0u);
    {
        float s2 = m_ldf32(m, x21 + 0x20u);
        float s1 = m_ldf32(m, x29_m_40 + 0u) + s2;
        float s0 = s2 + m_ldf32(m, x29_m_40 + 8u);
        float s2_l = s1 - s2;
        m_stf32(m, sp_va + 0x40u, s1);
        m_st32(m,  sp_va + 0x44u, m_ld32(m, x20 + 8u));
        m_stf32(m, sp_va + 0x48u, s0);
        m_stf32(m, sp_va + 0x30u, s2_l);
        m_st32(m,  sp_va + 0x34u, m_ld32(m, x20 + 4u));
        m_stf32(m, sp_va + 0x38u, s0);
        m_stf32(m, sp_va + 0x20u, s2_l);
        m_st32(m,  sp_va + 0x24u, m_ld32(m, x22 + 8u));
        m_stf32(m, sp_va + 0x28u, s0);
        m_stf32(m, sp_va + 0x10u, s1);
        m_st32(m,  sp_va + 0x14u, m_ld32(m, x22 + 4u));
        m_stf32(m, sp_va + 0x18u, s0);

        uint8_t flag8 = 0u;
        if (m_ld8(m, x19 + 0x4c99u) != 0u) {
            c->x[0] = (uint64_t)x29_m_28;
            t44_call(c, 0x01186c60ull, 0x011751c8ull);
            flag8 = (uint8_t)(c->x[0] & 1ull);
        }
        m_st8(m, sp_va + 0u, 0u);
        m_st8(m, sp_va + 8u, flag8);
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(sp_va + 0x40u);
        c->x[2] = (uint64_t)(sp_va + 0x30u);
        c->x[3] = (uint64_t)(sp_va + 0x20u);
        c->x[4] = (uint64_t)(sp_va + 0x10u);
        c->x[5] = 4ull;
        c->x[6] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d1c88u));
        c->x[7] = 0ull;
        t44_call_ext(c, hle_game_01176b10, 0x01176b10ull, 0x01175258ull);
    }

done:
    c->sp = saved_sp;
}

// Shared FieldCol tile byte helpers (0x34-byte stride, overlay!=7 override)
static inline uint32_t t44_fc_base_u8(const uint8_t *m, uint32_t self, uint32_t unit_va, uint32_t off) {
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
    uint32_t base = m_ldp32(m, self + 0x48u);
    uint32_t ptr = (uint32_t)((int64_t)(int32_t)idx * 0x34 + (int64_t)base);
    if (ptr == 0u) return 0u;
    return m_ld8(m, ptr + off);
}

static inline uint32_t t44_fc_ovl_u8(const uint8_t *m, uint32_t self, uint32_t unit_va, uint32_t off) {
    int32_t tx = (int32_t)m_ld32(m, unit_va + 8u);
    if (tx < 0) return 0u;
    int32_t tz = (int32_t)m_ld32(m, unit_va + 0xcu);
    if (tz < 0) return 0u;
    uint32_t w = m_ld32(m, self + 0x30u);
    if (w <= (uint32_t)tx) return 0u;
    uint32_t h = m_ld32(m, self + 0x34u);
    if (h <= (uint32_t)tz) return 0u;
    uint32_t idx = w * (uint32_t)tz + (uint32_t)tx;
    uint32_t base58 = m_ldp32(m, self + 0x58u);
    uint32_t ovl = 0u;
    if (base58 != 0u && m_ld32(m, self + 0x50u) > idx) {
        ovl = (uint32_t)((int64_t)(int32_t)idx * 0x34 + (int64_t)base58);
    }
    uint32_t bas = 0u;
    if (m_ld32(m, self + 0x40u) > idx) {
        bas = (uint32_t)((int64_t)(int32_t)idx * 0x34 + (int64_t)m_ldp32(m, self + 0x48u));
    }
    if (ovl != 0u) {
        uint8_t b = m_ld8(m, ovl + off);
        if (b != 7u) return b;
    }
    return (bas != 0u) ? (uint32_t)m_ld8(m, bas + off) : 0u;
}

// G2.4: 0x01174070 (207i): FieldCol::classifyEdgeSouth
ACNH_HOT void hle_game_01174070(Cpu *c) {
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
    t44_call_ext(c, hle_game_01186a40, 0x01186a40ull, 0x011740a8ull);
    if ((c->x[0] & 1ull) != 0ull) {
        uint32_t b = t44_fc_base_u8(m, x22, x19, 0x32u);
        m_st32(m, sp_va, b);
        c->x[0] = (uint64_t)sp_va;
        t44_call_ext(c, hle_game_01186a50, 0x01186a50ull, 0x01174114ull);
        if ((c->x[0] & 1ull) != 0ull) {
            w23 = 1u;
            goto step2;
        }
    }

    c->x[0] = (uint64_t)x22;
    c->x[1] = (uint64_t)x20;
    t44_call_ext(c, hle_game_01177850, 0x01177850ull, 0x01174124ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)x22;
        c->x[1] = (uint64_t)x19;
        t44_call_ext(c, hle_game_01177410, 0x01177410ull, 0x01174134ull);
        if ((c->x[0] & 1ull) != 0ull) {
            w23 = 1u;
        }
    }

step2:
    m_st32(m, sp_va, t44_fc_ovl_u8(m, x22, x19, 0x32u));
    c->x[0] = (uint64_t)sp_va;
    t44_call_ext(c, hle_game_01186b00, 0x01186b00ull, 0x011741e8ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)(sp_va + 0x18u);
        t44_call_ext(c, hle_game_01186b00, 0x01186b00ull, 0x011741f4ull);
        if ((c->x[0] & 1ull) == 0ull) w23 = 2u;
    }

    c->x[0] = (uint64_t)(sp_va + 0x18u);
    t44_call_ext(c, hle_game_01186c50, 0x01186c50ull, 0x01174208ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)(sp_va + 8u);
        t44_call_ext(c, hle_game_01186c40, 0x01186c40ull, 0x011742b0ull);
        if ((c->x[0] & 1ull) != 0ull) w23 = 2u;
    }

    m_st32(m, sp_va, t44_fc_ovl_u8(m, x22, x19, 0x32u));
    c->x[0] = (uint64_t)sp_va;
    t44_call_ext(c, hle_game_01186c30, 0x01186c30ull, 0x011742d4ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)(sp_va + 0x18u);
        t44_call_ext(c, hle_game_01186c30, 0x01186c30ull, 0x011742e0ull);
        if ((c->x[0] & 1ull) == 0ull) w23 = 4u;
    }

    if ((w21 & 1u) != 0u) {
        c->x[0] = (uint64_t)x20;
        t44_call_ext(c, hle_game_01186d10, 0x01186d10ull, 0x011742f8ull);
        if ((c->x[0] & 1ull) == 0ull) {
            c->x[0] = (uint64_t)x19;
            t44_call_ext(c, hle_game_01186d10, 0x01186d10ull, 0x01174304ull);
            if ((c->x[0] & 1ull) != 0ull) w23 = 3u;
        }
    }

    c->x[0] = (uint64_t)w23;
    c->sp = saved_sp;
}

// G2.5: 0x01178690 (399i): FieldCol::classifyInternalEdgeNW
ACNH_HOT void hle_game_01178690(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp_va;

    uint32_t w21 = 0u;
    m_st32(m, sp_va + 0x18u, t44_fc_base_u8(m, x19, x20, 0x31u));
    c->x[0] = (uint64_t)(sp_va + 0x18u);
    t44_call_ext(c, hle_game_01186a40, 0x01186a40ull, 0x01178714ull);
    if ((c->x[0] & 1ull) != 0ull) {
        m_st32(m, sp_va + 8u, t44_fc_base_u8(m, x19, x20, 0x30u));
        c->x[0] = (uint64_t)(sp_va + 8u);
        t44_call_ext(c, hle_game_01186a50, 0x01186a50ull, 0x01178780ull);
        if ((c->x[0] & 1ull) != 0ull) {
            w21 = 1u;
            goto check_water;
        }
    }

    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)x20;
    t44_call_ext(c, hle_game_01177a50, 0x01177a50ull, 0x011787c0ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)x20;
        t44_call_ext(c, hle_game_01176fd0, 0x01176fd0ull, 0x011787d0ull);
        if ((c->x[0] & 1ull) != 0ull) w21 = 1u;
    }

check_water:
    m_st32(m, sp_va + 0x18u, t44_fc_ovl_u8(m, x19, x20, 0x30u));
    c->x[0] = (uint64_t)(sp_va + 0x18u);
    t44_call_ext(c, hle_game_01186b00, 0x01186b00ull, 0x011787f0ull);
    if ((c->x[0] & 1ull) != 0ull) {
        m_st32(m, sp_va + 8u, t44_fc_ovl_u8(m, x19, x20, 0x31u));
        c->x[0] = (uint64_t)(sp_va + 8u);
        t44_call_ext(c, hle_game_01186b00, 0x01186b00ull, 0x01178ab4ull);
        if ((c->x[0] & 1ull) == 0ull) w21 = 2u;
    }

    m_st32(m, sp_va + 0x18u, t44_fc_ovl_u8(m, x19, x20, 0x30u));
    c->x[0] = (uint64_t)(sp_va + 0x18u);
    t44_call_ext(c, hle_game_01186c40, 0x01186c40ull, 0x01178998ull);
    if ((c->x[0] & 1ull) != 0ull) {
        m_st32(m, sp_va + 8u, t44_fc_ovl_u8(m, x19, x20, 0x31u));
        c->x[0] = (uint64_t)(sp_va + 8u);
        t44_call_ext(c, hle_game_01186c50, 0x01186c50ull, 0x01178c50ull);
        if ((c->x[0] & 1ull) != 0ull) w21 = 2u;
    }

    m_st32(m, sp_va + 0x18u, t44_fc_ovl_u8(m, x19, x20, 0x30u));
    c->x[0] = (uint64_t)(sp_va + 0x18u);
    t44_call_ext(c, hle_game_01186c30, 0x01186c30ull, 0x01178b68ull);
    if ((c->x[0] & 1ull) != 0ull) {
        m_st32(m, sp_va + 8u, t44_fc_ovl_u8(m, x19, x20, 0x31u));
        c->x[0] = (uint64_t)(sp_va + 8u);
        t44_call_ext(c, hle_game_01186c30, 0x01186c30ull, 0x01178ca8ull);
        if ((c->x[0] & 1ull) == 0ull) w21 = 4u;
    }

    c->x[0] = (uint64_t)w21;
    c->sp = saved_sp;
}

// G2.6: 0x01179950 (397i): FieldCol::classifyInternalEdgeSE
ACNH_HOT void hle_game_01179950(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp_va;

    uint32_t w21 = 0u;
    m_st32(m, sp_va + 0x18u, t44_fc_base_u8(m, x19, x20, 0x32u));
    c->x[0] = (uint64_t)(sp_va + 0x18u);
    t44_call_ext(c, hle_game_01186a40, 0x01186a40ull, 0x011799d4ull);
    if ((c->x[0] & 1ull) != 0ull) {
        m_st32(m, sp_va + 8u, t44_fc_base_u8(m, x19, x20, 0x33u));
        c->x[0] = (uint64_t)(sp_va + 8u);
        t44_call_ext(c, hle_game_01186a50, 0x01186a50ull, 0x01179a40ull);
        if ((c->x[0] & 1ull) != 0ull) {
            w21 = 1u;
            goto check_water;
        }
    }

    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)x20;
    t44_call_ext(c, hle_game_01177c50, 0x01177c50ull, 0x01179a80ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)x20;
        t44_call_ext(c, hle_game_01177630, 0x01177630ull, 0x01179a90ull);
        if ((c->x[0] & 1ull) != 0ull) w21 = 1u;
    }

check_water:
    m_st32(m, sp_va + 0x18u, t44_fc_ovl_u8(m, x19, x20, 0x33u));
    c->x[0] = (uint64_t)(sp_va + 0x18u);
    t44_call_ext(c, hle_game_01186b00, 0x01186b00ull, 0x01179ab0ull);
    if ((c->x[0] & 1ull) != 0ull) {
        m_st32(m, sp_va + 8u, t44_fc_ovl_u8(m, x19, x20, 0x32u));
        c->x[0] = (uint64_t)(sp_va + 8u);
        t44_call_ext(c, hle_game_01186b00, 0x01186b00ull, 0x01179d74ull);
        if ((c->x[0] & 1ull) == 0ull) w21 = 2u;
    }

    m_st32(m, sp_va + 0x18u, t44_fc_ovl_u8(m, x19, x20, 0x33u));
    c->x[0] = (uint64_t)(sp_va + 0x18u);
    t44_call_ext(c, hle_game_01186c40, 0x01186c40ull, 0x01179c60ull);
    if ((c->x[0] & 1ull) != 0ull) {
        m_st32(m, sp_va + 8u, t44_fc_ovl_u8(m, x19, x20, 0x32u));
        c->x[0] = (uint64_t)(sp_va + 8u);
        t44_call_ext(c, hle_game_01186c50, 0x01186c50ull, 0x01179f08ull);
        if ((c->x[0] & 1ull) != 0ull) w21 = 2u;
    }

    m_st32(m, sp_va + 0x18u, t44_fc_ovl_u8(m, x19, x20, 0x33u));
    c->x[0] = (uint64_t)(sp_va + 0x18u);
    t44_call_ext(c, hle_game_01186c30, 0x01186c30ull, 0x01179e24ull);
    if ((c->x[0] & 1ull) != 0ull) {
        m_st32(m, sp_va + 8u, t44_fc_ovl_u8(m, x19, x20, 0x32u));
        c->x[0] = (uint64_t)(sp_va + 8u);
        t44_call_ext(c, hle_game_01186c30, 0x01186c30ull, 0x01179f60ull);
        if ((c->x[0] & 1ull) == 0ull) w21 = 4u;
    }

    c->x[0] = (uint64_t)w21;
    c->sp = saved_sp;
}

// Helper for 0x01182290: neighbor quadrant pointer lookup
static inline uint32_t t44_nb_quad_ptr(
    const uint8_t *m, uint32_t x21, int32_t nx, int32_t nz,
    uint32_t raw_flag, uint32_t ovl_byte_off, uint32_t quad_off) {
    uint32_t w = m_ld32(m, x21 + 0x30u);
    uint32_t h = m_ld32(m, x21 + 0x34u);
    if (nx >= 0 && nz >= 0 && w > (uint32_t)nx && h > (uint32_t)nz) {
        uint32_t base58 = m_ldp32(m, x21 + 0x58u);
        uint32_t idx = w * (uint32_t)nz + (uint32_t)nx;
        if (base58 != 0u && m_ld32(m, x21 + 0x50u) > idx) {
            uint32_t ovl = (uint32_t)((int64_t)(int32_t)idx * 0x34 + (int64_t)base58);
            if (m_ld8(m, ovl + ovl_byte_off) != 7u && (raw_flag & 1u) == 0u) {
                return ovl + quad_off;
            }
        }
    }
    uint32_t idx = w * (uint32_t)nz + (uint32_t)nx;
    if (m_ld32(m, x21 + 0x40u) > idx) {
        uint32_t bas = (uint32_t)((int64_t)(int32_t)idx * 0x34 + (int64_t)m_ldp32(m, x21 + 0x48u));
        return bas + quad_off;
    }
    return quad_off;
}

static inline int t44_check_edge_step(
    const uint8_t *m, uint32_t x21, uint32_t nb_q_ptr,
    float cur_a, float cur_b, float cur_c) {
    float nb_c = m_ldf32(m, nb_q_ptr + 8u);
    float d2 = nb_c - cur_b;
    if (d2 > 1.25f) return 1;
    float nb_b = m_ldf32(m, nb_q_ptr + 4u);
    float d3 = nb_b - cur_c;
    if (d3 > 1.25f) return 1;
    float thresh = m_ldf32(m, x21 + 0x28u);
    if (t44_spread3(cur_a, cur_b, cur_c) < thresh) {
        if (d2 < -1.25f || d3 < -1.25f) return 1;
        float nb_a = m_ldf32(m, nb_q_ptr + 0u);
        if (!(t44_spread3(nb_a, nb_b, nb_c) < thresh)) return 1;
    }
    return 0;
}

// G2.7: 0x01182290 (609i): FieldCol::hasCliffInUnitBox
ACNH_HOT void hle_game_01182290(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint32_t w19 = (uint32_t)c->x[2];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x130ull);
    c->sp = (uint64_t)sp_va;

    uint32_t u_min = x20 + 8u;
    uint32_t u_max = x20 + 0x18u;
    c->x[0] = (uint64_t)(sp_va + 0x70u);
    c->x[1] = (uint64_t)u_min;
    c->x[2] = (uint64_t)u_max;
    c->x[3] = (uint64_t)u_min;
    t44_call_ext(c, hle_game_0152c950, 0x0152c950ull, 0x011822e0ull);

    c->x[0] = (uint64_t)(sp_va + 0x90u);
    c->x[1] = (uint64_t)u_min;
    c->x[2] = (uint64_t)u_max;
    c->x[3] = (uint64_t)u_max;
    t44_call_ext(c, hle_game_0152c950, 0x0152c950ull, 0x011822f4ull);

    c->x[0] = (uint64_t)(sp_va + 0x90u);
    t44_call_ext(c, hle_game_0152c970, 0x0152c970ull, 0x011822fcull);
    {
        uint32_t r = (uint32_t)c->x[0];
        m_st64(m, sp_va + 0x50u, m_ld64(m, r + 0u));
        m_st64(m, sp_va + 0x58u, m_ld64(m, r + 8u));
        c->x[0] = (uint64_t)(sp_va + 0x60u);
        c->x[1] = (uint64_t)(r + 0x10u);
        t44_call_ext(c, hle_game_0152b3a0, 0x0152b3a0ull, 0x01182318ull);
    }
    c->x[0] = (uint64_t)(sp_va + 0x90u);
    t44_call_ext(c, hle_game_0152c960, 0x0152c960ull, 0x01182320ull);

    uint32_t res = 0u;
    c->x[0] = (uint64_t)(sp_va + 0x70u);
    c->x[1] = (uint64_t)(sp_va + 0x50u);
    t44_call_ext(c, hle_game_0152c9b0, 0x0152c9b0ull, 0x0118232cull);
    while ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)(sp_va + 0x70u);
        t44_call_ext(c, hle_game_0152c9e0, 0x0152c9e0ull, 0x0118233cull);
        c->x[1] = c->x[0];
        c->x[0] = (uint64_t)(sp_va + 0x90u);
        t44_call_ext(c, hle_game_0152b3a0, 0x0152b3a0ull, 0x01182348ull);

        int32_t tx = (int32_t)m_ld32(m, sp_va + 0x98u);
        int32_t tz = (int32_t)m_ld32(m, sp_va + 0x9cu);
        uint32_t w = m_ld32(m, x21 + 0x30u);
        uint32_t h = m_ld32(m, x21 + 0x34u);
        if (tx < 0 || tz < 0 || w <= (uint32_t)tx || h <= (uint32_t)tz) {
            c->x[0] = (uint64_t)(sp_va + 0x90u);
            t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x0118246cull);
            goto next_iter;
        }

        uint32_t idx = w * (uint32_t)tz + (uint32_t)tx;
        float q0a, q0b, q0c, q1a, q1b, q1c, q2a, q2b, q2c, q3a, q3b, q3c;
        if ((w19 & 1u) != 0u) {
            uint32_t tp = (uint32_t)((int64_t)(int32_t)idx * 0x34 + (int64_t)m_ldp32(m, x21 + 0x48u));
            q0a = m_ldf32(m, tp + 0x00u); q0b = m_ldf32(m, tp + 0x04u); q0c = m_ldf32(m, tp + 0x08u);
            q1a = m_ldf32(m, tp + 0x0cu); q1b = m_ldf32(m, tp + 0x10u); q1c = m_ldf32(m, tp + 0x14u);
            q2a = m_ldf32(m, tp + 0x18u); q2b = m_ldf32(m, tp + 0x1cu); q2c = m_ldf32(m, tp + 0x20u);
            q3a = m_ldf32(m, tp + 0x24u); q3b = m_ldf32(m, tp + 0x28u); q3c = m_ldf32(m, tp + 0x2cu);
        } else {
            uint32_t base58 = m_ldp32(m, x21 + 0x58u);
            uint32_t ovl = (base58 != 0u && m_ld32(m, x21 + 0x50u) > idx)
                ? (uint32_t)((int64_t)(int32_t)idx * 0x34 + (int64_t)base58) : 0u;
            uint32_t bas = (m_ld32(m, x21 + 0x40u) > idx)
                ? (uint32_t)((int64_t)(int32_t)idx * 0x34 + (int64_t)m_ldp32(m, x21 + 0x48u)) : 0u;
            uint32_t p0 = (ovl != 0u && m_ld8(m, ovl + 0x30u) != 7u) ? ovl : bas;
            uint32_t p1 = (ovl != 0u && m_ld8(m, ovl + 0x31u) != 7u) ? ovl : bas;
            uint32_t p2 = (ovl != 0u && m_ld8(m, ovl + 0x32u) != 7u) ? ovl : bas;
            uint32_t p3 = (ovl != 0u && m_ld8(m, ovl + 0x33u) != 7u) ? ovl : bas;
            q0a = m_ldf32(m, p0 + 0x00u); q0b = m_ldf32(m, p0 + 0x04u); q0c = m_ldf32(m, p0 + 0x08u);
            q1a = m_ldf32(m, p1 + 0x0cu); q1b = m_ldf32(m, p1 + 0x10u); q1c = m_ldf32(m, p1 + 0x14u);
            q2a = m_ldf32(m, p2 + 0x18u); q2b = m_ldf32(m, p2 + 0x1cu); q2c = m_ldf32(m, p2 + 0x20u);
            q3a = m_ldf32(m, p3 + 0x24u); q3b = m_ldf32(m, p3 + 0x28u); q3c = m_ldf32(m, p3 + 0x2cu);
        }

        // North neighbor (tx, tz - 1) -> sp+0x40
        c->x[0] = (uint64_t)(sp_va + 0x40u);
        c->x[1] = (uint64_t)(uint32_t)tx;
        c->x[2] = (uint64_t)(uint32_t)(tz - 1);
        t44_call_ext(c, hle_game_0152b340, 0x0152b340ull, 0x011823c8ull);
        {
            int32_t nx = (int32_t)m_ld32(m, sp_va + 0x48u);
            int32_t nz = (int32_t)m_ld32(m, sp_va + 0x4cu);
            if (nx >= 0 && nz >= 0 && m_ld32(m, x21 + 0x30u) > (uint32_t)nx && m_ld32(m, x21 + 0x34u) > (uint32_t)nz) {
                c->x[0] = (uint64_t)x20;
                c->x[1] = (uint64_t)(sp_va + 0x40u);
                t44_call(c, 0x0152c770ull, 0x011823fcull);
                if ((c->x[0] & 1ull) != 0ull) {
                    int32_t rnx = (int32_t)m_ld32(m, sp_va + 0x48u);
                    int32_t rnz = (int32_t)m_ld32(m, sp_va + 0x4cu);
                    uint32_t nb = t44_nb_quad_ptr(m, x21, rnx, rnz, w19, 0x32u, 0x18u);
                    if (t44_check_edge_step(m, x21, nb, q0a, q0b, q0c)) {
                        c->x[0] = (uint64_t)(sp_va + 0x40u);
                        t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01182c08ull);
                        c->x[0] = (uint64_t)(sp_va + 0x90u);
                        t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01182c10ull);
                        res = 1u;
                        goto finish;
                    }
                }
            }
        }

        // West neighbor (tx - 1, tz) -> sp+0x30
        {
            int32_t cx = (int32_t)m_ld32(m, sp_va + 0x98u);
            int32_t cz = (int32_t)m_ld32(m, sp_va + 0x9cu);
            c->x[0] = (uint64_t)(sp_va + 0x30u);
            c->x[1] = (uint64_t)(uint32_t)(cx - 1);
            c->x[2] = (uint64_t)(uint32_t)cz;
            t44_call_ext(c, hle_game_0152b340, 0x0152b340ull, 0x0118262cull);
            int32_t nx = (int32_t)m_ld32(m, sp_va + 0x38u);
            int32_t nz = (int32_t)m_ld32(m, sp_va + 0x3cu);
            if (nx >= 0 && nz >= 0 && m_ld32(m, x21 + 0x30u) > (uint32_t)nx && m_ld32(m, x21 + 0x34u) > (uint32_t)nz) {
                c->x[0] = (uint64_t)x20;
                c->x[1] = (uint64_t)(sp_va + 0x30u);
                t44_call(c, 0x0152c770ull, 0x01182660ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    int32_t rnx = (int32_t)m_ld32(m, sp_va + 0x38u);
                    int32_t rnz = (int32_t)m_ld32(m, sp_va + 0x3cu);
                    uint32_t nb = t44_nb_quad_ptr(m, x21, rnx, rnz, w19, 0x33u, 0x24u);
                    if (t44_check_edge_step(m, x21, nb, q1a, q1b, q1c)) {
                        c->x[0] = (uint64_t)(sp_va + 0x30u);
                        t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01182ba4ull);
                        c->x[0] = (uint64_t)(sp_va + 0x40u);
                        t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01182bacull);
                        c->x[0] = (uint64_t)(sp_va + 0x90u);
                        t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01182bb4ull);
                        res = 1u;
                        goto finish;
                    }
                }
            }
        }

        // South neighbor (tx, tz + 1) -> sp+0x20
        {
            int32_t cx = (int32_t)m_ld32(m, sp_va + 0x98u);
            int32_t cz = (int32_t)m_ld32(m, sp_va + 0x9cu);
            c->x[0] = (uint64_t)(sp_va + 0x20u);
            c->x[1] = (uint64_t)(uint32_t)cx;
            c->x[2] = (uint64_t)(uint32_t)(cz + 1);
            t44_call_ext(c, hle_game_0152b340, 0x0152b340ull, 0x01182758ull);
            int32_t nx = (int32_t)m_ld32(m, sp_va + 0x28u);
            int32_t nz = (int32_t)m_ld32(m, sp_va + 0x2cu);
            if (nx >= 0 && nz >= 0 && m_ld32(m, x21 + 0x30u) > (uint32_t)nx && m_ld32(m, x21 + 0x34u) > (uint32_t)nz) {
                c->x[0] = (uint64_t)x20;
                c->x[1] = (uint64_t)(sp_va + 0x20u);
                t44_call(c, 0x0152c770ull, 0x0118278cull);
                if ((c->x[0] & 1ull) != 0ull) {
                    int32_t rnx = (int32_t)m_ld32(m, sp_va + 0x28u);
                    int32_t rnz = (int32_t)m_ld32(m, sp_va + 0x2cu);
                    uint32_t nb = t44_nb_quad_ptr(m, x21, rnx, rnz, w19, 0x30u, 0x00u);
                    if (t44_check_edge_step(m, x21, nb, q2a, q2b, q2c)) {
                        c->x[0] = (uint64_t)(sp_va + 0x20u);
                        t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01182b9cull);
                        c->x[0] = (uint64_t)(sp_va + 0x30u);
                        t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01182ba4ull);
                        c->x[0] = (uint64_t)(sp_va + 0x40u);
                        t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01182bacull);
                        c->x[0] = (uint64_t)(sp_va + 0x90u);
                        t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01182bb4ull);
                        res = 1u;
                        goto finish;
                    }
                }
            }
        }

        // East neighbor (tx + 1, tz) -> sp+0x10
        uint32_t found = 0u;
        {
            int32_t cx = (int32_t)m_ld32(m, sp_va + 0x98u);
            int32_t cz = (int32_t)m_ld32(m, sp_va + 0x9cu);
            c->x[0] = (uint64_t)(sp_va + 0x10u);
            c->x[1] = (uint64_t)(uint32_t)(cx + 1);
            c->x[2] = (uint64_t)(uint32_t)cz;
            t44_call_ext(c, hle_game_0152b340, 0x0152b340ull, 0x01182884ull);
            int32_t nx = (int32_t)m_ld32(m, sp_va + 0x18u);
            int32_t nz = (int32_t)m_ld32(m, sp_va + 0x1cu);
            if (nx >= 0 && nz >= 0 && m_ld32(m, x21 + 0x30u) > (uint32_t)nx && m_ld32(m, x21 + 0x34u) > (uint32_t)nz) {
                c->x[0] = (uint64_t)x20;
                c->x[1] = (uint64_t)(sp_va + 0x10u);
                t44_call(c, 0x0152c770ull, 0x011828b8ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    int32_t rnx = (int32_t)m_ld32(m, sp_va + 0x18u);
                    int32_t rnz = (int32_t)m_ld32(m, sp_va + 0x1cu);
                    uint32_t nb = t44_nb_quad_ptr(m, x21, rnx, rnz, w19, 0x31u, 0x0cu);
                    if (t44_check_edge_step(m, x21, nb, q3a, q3b, q3c)) {
                        found = 1u;
                    }
                }
            }
        }

        if (found == 0u) {
            // Internal quadrant-seam checks (4 pairs of seams)
            float da0 = q1b - q0c; float db0 = q1a - q0a;
            float da1 = q2b - q1c; float db1 = q2a - q1a;
            float da2 = q3a - q2a; float db2 = q3b - q2c;
            float da3 = q0a - q3a; float db3 = q0b - q3c;
            if (da0 > 1.25f || db0 > 1.25f || da0 < -1.25f || db0 < -1.25f ||
                da1 > 1.25f || db1 > 1.25f || da1 < -1.25f || db1 < -1.25f ||
                da2 > 1.25f || db2 > 1.25f || da2 < -1.25f || db2 < -1.25f ||
                da3 > 1.25f || db3 > 1.25f || da3 < -1.25f || db3 < -1.25f) {
                found = 1u;
            }
        }

        c->x[0] = (uint64_t)(sp_va + 0x10u);
        t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01182b94ull);
        c->x[0] = (uint64_t)(sp_va + 0x20u);
        t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01182b9cull);
        c->x[0] = (uint64_t)(sp_va + 0x30u);
        t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01182ba4ull);
        c->x[0] = (uint64_t)(sp_va + 0x40u);
        t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01182bacull);
        c->x[0] = (uint64_t)(sp_va + 0x90u);
        t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01182bb4ull);
        if (found != 0u) {
            res = 1u;
            goto finish;
        }

    next_iter:
        c->x[0] = (uint64_t)(sp_va + 0x70u);
        t44_call_ext(c, hle_game_0152c970, 0x0152c970ull, 0x01182474ull);
        c->x[0] = (uint64_t)(sp_va + 0x70u);
        c->x[1] = (uint64_t)(sp_va + 0x50u);
        t44_call_ext(c, hle_game_0152c9b0, 0x0152c9b0ull, 0x01182480ull);
    }

finish:
    c->x[0] = (uint64_t)(sp_va + 0x50u);
    t44_call_ext(c, hle_game_0152c960, 0x0152c960ull, 0x01182bccull);
    c->x[0] = (uint64_t)(sp_va + 0x70u);
    t44_call_ext(c, hle_game_0152c960, 0x0152c960ull, 0x01182bd4ull);
    c->x[0] = (uint64_t)res;
    c->sp = saved_sp;
}

// G2.8: 0x01163370 (71i): FieldCol::testAnyQuadrantAttrBit
ACNH_HOT void hle_game_01163370(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint64_t x1 = c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp_va;

    m_st32(m, sp_va + 0x28u, 0u);
    m_st32(m, sp_va + 0x18u, 0u);
    m_st32(m, sp_va + 0x10u, 0u);
    m_st32(m, sp_va + 0x08u, 0u);

    c->x[0] = m_ld64(m, x0 + 0x78u);
    c->x[1] = x1;
    c->x[2] = (uint64_t)(sp_va + 0x28u);
    c->x[3] = (uint64_t)(sp_va + 0x18u);
    c->x[4] = (uint64_t)(sp_va + 0x10u);
    c->x[5] = (uint64_t)(sp_va + 0x08u);
    t44_call_ext(c, hle_game_01181dd0, 0x01181dd0ull, 0x011633acull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }

    const uint32_t offs[4] = { 0x28u, 0x18u, 0x10u, 0x08u };
    uint32_t res = 0u;
    for (uint32_t i = 0u; i < 4u; ++i) {
        uint32_t bit = m_ld32(m, sp_va + offs[i]);
        if (bit <= 0x3eu) {
            uint32_t w = m_ld32(m, x19 + ((bit >> 5) << 2));
            if ((w & (1u << (bit & 31u))) != 0u) {
                res = 1u;
                break;
            }
        }
    }
    c->x[0] = (uint64_t)res;
    c->sp = saved_sp;
}

// ============================================================================
// Group 3 — Fish/Equip P1 & Player P2/P3 (5 PCs)
//   0x015aa2b0, 0x01c62cb0, 0x017f2c00, 0x017d7330, 0x02f64410
// ============================================================================

// G3.1: 0x015aa2b0 (25i): FishActor::calcPhase1
ACNH_HOT void hle_game_015aa2b0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
    // Wave N Cut 5: Safe 10 Hz (1-in-3) off-camera >30u single-player idle Fish P1 gate.
    // Verified guards: ([fish+0x274] & 0x60) == 0 (bite/despawn timers inactive), spawn fade-in
    // complete ([fish+0x2ac] == 1.0f), bobber inactive, Fish SM cur_st <= 1 with no pending
    // transition (bit 7 of [sm+0x300] == 0), single-player, !ev, !cam_cut, off_cam && dist > 30u.
    // Lockstepped with hle_game_01586800 using the same actor_va (x19) and position!
    if (acnh_perf_cpu_gov_level() >= 2u &&
        acnh_perf_dense_island_active() &&
        t44_va_ok((uint64_t)x19, 0x2c0u) &&
        (m_ld32(m, x19 + 0x274u) & 0x60u) == 0u &&
        m_ld32(m, x19 + 0x2acu) == 0x3f800000u) {
        uint64_t p2b8 = m_ld64(m, x19 + 0x2b8u);
        bool bobber_idle = (p2b8 == 0ull) ||
                           (t44_va_ok(p2b8, 0x298u) &&
                            m_ld8(m, (uint32_t)p2b8 + 0x293u) == 0u);
        uint64_t sm64 = m_ld64(m, x19 + 0x70u);
        uint64_t xf64 = m_ld64(m, x19 + 0x68u);
        if (bobber_idle &&
            t44_va_ok(sm64, 0x304u) &&
            m_ld32(m, (uint32_t)sm64 + 0x280u) <= 1u &&
            (m_ld8(m, (uint32_t)sm64 + 0x300u) & 0x80u) == 0u &&
            t44_va_ok(xf64, 0x284u)) {
            uint32_t xf = (uint32_t)xf64;
            float fx = m_ldf32(m, xf + 0x278u);
            float fz = m_ldf32(m, xf + 0x280u);
            if (acnh_perf_should_throttle_distant_fish_p1(m, x19, fx, fz)) {
                m_st32(m, x19 + 0x284u, m_ld32(m, xf + 0x278u));
                m_st32(m, x19 + 0x288u, m_ld32(m, xf + 0x27cu));
                m_st32(m, x19 + 0x28cu, m_ld32(m, xf + 0x280u));
                return;
            }
        }
    }
#endif

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    c->x[0] = (uint64_t)x19;
    t44_call(c, 0x015aa320ull, 0x015aa2c4ull);

    c->x[0] = (uint64_t)x19;
    t44_call(c, 0x015aa490ull, 0x015aa2ccull);

    uint32_t xf = m_ldp32(m, x19 + 0x68u);
    m_st32(m, x19 + 0x284u, m_ld32(m, xf + 0x278u));
    m_st32(m, x19 + 0x288u, m_ld32(m, xf + 0x27cu));
    m_st32(m, x19 + 0x28cu, m_ld32(m, xf + 0x280u));

    uint32_t g_ptr = m_ldp32(m, 0x042d3e80u);
    c->x[0] = m_ld64(m, g_ptr);
    t44_call(c, 0x0119da30ull, 0x015aa2f8ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)x19;
        t44_call(c, 0x015aa650ull, 0x015aa304ull);
    }

    c->sp = saved_sp;
    c->x[0] = (uint64_t)x19;
    t44_tailcall(c, 0x015aa7e0ull);
}

// G3.2: 0x01c62cb0 (83i): Player::getEquipMtx (explicit fmaf() for ARM64 fmla!)
ACNH_HOT void hle_game_01c62cb0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)sp_va;

    c->x[0] = (uint64_t)x21;
    c->x[1] = 6ull;
    c->x[2] = (uint64_t)sp_va;
    t44_call(c, 0x017cf890ull, 0x01c62cd8ull);
    uint32_t w20 = (uint32_t)c->x[0];

    float r0[4], r1[4], r2[4], m0[4], m1[4], m2[4];
    for (uint32_t j = 0u; j < 4u; ++j) {
        r0[j] = m_ldf32(m, sp_va + 0x00u + j * 4u);
        r1[j] = m_ldf32(m, sp_va + 0x10u + j * 4u);
        r2[j] = m_ldf32(m, sp_va + 0x20u + j * 4u);
        m0[j] = m_ldf32(m, x21 + 0x4a34u + j * 4u);
        m1[j] = m_ldf32(m, x21 + 0x4a44u + j * 4u);
        m2[j] = m_ldf32(m, x21 + 0x4a54u + j * 4u);
    }

    float zero = 0.0f;
    for (uint32_t j = 0u; j < 4u; ++j) {
        float acc0 = fmaf(m2[j], r0[2], fmaf(m1[j], r0[1], m0[j] * r0[0]));
        float acc1 = fmaf(m2[j], r1[2], fmaf(m1[j], r1[1], m0[j] * r1[0]));
        float acc2 = fmaf(m2[j], r2[2], fmaf(m1[j], r2[1], m0[j] * r2[0]));
        m_stf32(m, sp_va + 0x00u + j * 4u, ((j == 3u) ? r0[3] : zero) + acc0);
        m_stf32(m, sp_va + 0x10u + j * 4u, ((j == 3u) ? r1[3] : zero) + acc1);
        m_stf32(m, sp_va + 0x20u + j * 4u, ((j == 3u) ? r2[3] : zero) + acc2);
    }

    c->x[0] = (uint64_t)x21;
    t44_call(c, 0x017d7810ull, 0x01c62d60ull);
    float s0 = v_get_f32(c, 0u);

    m_stf32(m, x19 + 0x00u, s0 * m_ldf32(m, sp_va + 0x00u));
    m_stf32(m, x19 + 0x10u, s0 * m_ldf32(m, sp_va + 0x10u));
    m_stf32(m, x19 + 0x20u, s0 * m_ldf32(m, sp_va + 0x20u));
    m_stf32(m, x19 + 0x04u, s0 * m_ldf32(m, sp_va + 0x04u));
    m_stf32(m, x19 + 0x14u, s0 * m_ldf32(m, sp_va + 0x14u));
    m_stf32(m, x19 + 0x24u, s0 * m_ldf32(m, sp_va + 0x24u));
    m_stf32(m, x19 + 0x08u, s0 * m_ldf32(m, sp_va + 0x08u));
    m_stf32(m, x19 + 0x18u, s0 * m_ldf32(m, sp_va + 0x18u));
    m_stf32(m, x19 + 0x28u, s0 * m_ldf32(m, sp_va + 0x28u));
    m_st32(m, x19 + 0x0cu, m_ld32(m, sp_va + 0x0cu));
    m_st32(m, x19 + 0x1cu, m_ld32(m, sp_va + 0x1cu));
    m_st32(m, x19 + 0x2cu, m_ld32(m, sp_va + 0x2cu));

    c->x[0] = (uint64_t)(w20 & 1u);
    c->sp = saved_sp;
}

// G3.3: 0x017f2c00 (184i): LookAtTarget::calcLookAtAngle
ACNH_HOT void hle_game_017f2c00(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[8]; // AArch64 indirect return ptr
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x70ull);
    c->sp = (uint64_t)sp_va;

    if ((t44_ldarb(m, 0x044ca348u) & 1u) == 0u) {
        c->x[0] = 0x044ca348ull;
        t44_call(c, 0x0320e3e0ull, 0x017f2eb4ull);
        if ((uint32_t)c->x[0] != 0u) {
            c->x[0] = 0x044ca35cull;
            c->x[1] = 0ull;
            c->x[2] = 0ull;
            c->x[3] = 0ull;
            t44_call(c, 0x0101ce20ull, 0x017f2eccull);
            c->x[0] = 0x044ca348ull;
            t44_call(c, 0x0320e3f0ull, 0x017f2ed4ull);
        }
    }

    uint32_t p0 = m_ldp32(m, x21);
    if (p0 == 0u) goto ret_zero_angle;
    uint32_t x20 = m_ldp32(m, p0 + 0x280u);
    if (x20 == 0u) goto ret_zero_angle;

    c->x[0] = (uint64_t)x21;
    t44_call(c, 0x017f2970ull, 0x017f2c4cull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = (uint64_t)x20;
        t44_call(c, 0x02f51c20ull, 0x017f2e1cull);
        goto ret_zero_angle;
    }

    uint32_t w9_158 = m_ld32(m, x21 + 0x158u);
    uint32_t w8_14  = m_ld32(m, x21 + 0x14u);
    if (w9_158 == 0u && w8_14 == 0u) {
        c->x[0] = (uint64_t)x20;
        t44_call(c, 0x02f51c20ull, 0x017f2e1cull);
        goto ret_zero_angle;
    }

    uint32_t x22 = x21 + 0x94u;
    m_st32(m, x21 + 0x9cu, m_ld32(m, x21 + 0x84u));
    m_st64(m, x21 + 0x94u, m_ld64(m, x21 + 0x7cu));

    uint32_t w23 = 0u;
    uint32_t hdl_id;
    if (w9_158 != 0u && w8_14 == 0u) {
        w23 = 0u;
        hdl_id = m_ld32(m, x21 + 0x10u);
    } else {
        uint8_t b15c = m_ld8(m, x21 + 0x15cu);
        w23 = (b15c != 0u) ? 1u : 0u;
        hdl_id = m_ld32(m, (b15c != 0u) ? (x21 + 0x14u) : (x21 + 0x10u));
    }
    m_st32(m, sp_va + 0x38u, hdl_id);

    if (hdl_id != 0u) {
        c->x[0] = (uint64_t)(sp_va + 0x10u);
        c->x[1] = (uint64_t)(sp_va + 0x38u);
        c->x[2] = 0ull;
        t44_call_ext(c, hle_game_0103fe00, 0x0103fe00ull, 0x017f2cd8ull);
        uint32_t hobj = m_ldp32(m, sp_va + 0x10u);
        uint32_t cond = w23 | ((hobj != 0u) ? 1u : 0u);
        if ((cond & 1u) == 0u) {
            m_st32(m, x21 + 0x10u, 0u);
            m_st8(m, m_ldp32(m, x21 + 0x20u), m_ld8(m, m_ldp32(m, 0x042d0660u)));
            m_st32(m, x21 + 0x70u, 0xffffffffu);
            m_st32(m, x21 + 0x158u, 0u);
            goto bail_with_handle;
        }
        if (hobj == 0u || m_ld8(m, sp_va + 0x18u) == 0u || m_ld8(m, sp_va + 0x1au) == 0u) {
            goto bail_with_handle;
        }
        c->x[0] = (uint64_t)x21;
        c->x[1] = (uint64_t)x22;
        c->x[2] = (uint64_t)(sp_va + 0x10u);
        t44_call(c, 0x017f2610ull, 0x017f2d10ull);
        if ((c->x[0] & 1ull) == 0ull) goto bail_with_handle;
#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = (uint64_t)(sp_va + 0x10u);
        t44_call(c, 0x01040040ull, 0x017f2d1cull);
#endif
    }

    {
        uint32_t xf = m_ldp32(m, m_ldp32(m, m_ldp32(m, x21) + 0x48u) + 0x68u);
        if (xf != 0u) {
            m_st64(m, sp_va + 0x10u, m_ld64(m, x22));
            m_st32(m, sp_va + 0x18u, m_ld32(m, x22 + 8u));
            float px = m_ldf32(m, xf + 0x278u);
            float pz = m_ldf32(m, xf + 0x280u);
            float dx = m_ldf32(m, x22) - px;
            float dz = m_ldf32(m, x21 + 0x9cu) - pz;
            float d2 = (dx * dx) + (dz * dz);
            if (d2 < u32_to_f32(0x41290000u)) {
                c->x[0] = (uint64_t)(xf + 0x2b4u);
                c->x[1] = (uint64_t)(sp_va + 0x3cu);
                c->x[2] = (uint64_t)(sp_va + 0x0cu);
                t44_call(c, 0x0101c8f0ull, 0x017f2d80ull);
                float fx = px + (m_ldf32(m, sp_va + 0x3cu) * 3.25f);
                float fz = pz + (m_ldf32(m, sp_va + 0x0cu) * 3.25f);
                m_stf32(m, sp_va + 0x10u, fx);
                m_stf32(m, sp_va + 0x18u, fz);
            }
#ifndef GAME_HOT_HLE_STANDALONE
            // 0x02f51c00 (6i) + 0x02f51be0 (7i): exact 0-ULP leaf inlines
            if (m_ld32(m, x20 + 0x64u) != 0u) {
                m_st32(m, x20 + 0x64u, 0u);
                m_st32(m, x20 + 0x38u, 2u);
            }
            m_st32(m, x20 + 0x50u, m_ld32(m, sp_va + 0x10u));
            m_st32(m, x20 + 0x54u, m_ld32(m, sp_va + 0x14u));
            m_st32(m, x20 + 0x58u, m_ld32(m, sp_va + 0x18u));
#else
            c->x[0] = (uint64_t)x20;
            t44_call(c, 0x02f51c00ull, 0x017f2dacull);
            c->x[0] = (uint64_t)x20;
            c->x[1] = (uint64_t)(sp_va + 0x10u);
            t44_call(c, 0x02f51be0ull, 0x017f2db8ull);
#endif
        }
#ifndef GAME_HOT_HLE_STANDALONE
        // 0x0101cde0 (7i): exact 12-byte copy inline
        m_st32(m, sp_va + 0x10u, m_ld32(m, 0x044ca35cu));
        m_st32(m, sp_va + 0x14u, m_ld32(m, 0x044ca360u));
        m_st32(m, sp_va + 0x18u, m_ld32(m, 0x044ca364u));
#else
        c->x[0] = (uint64_t)(sp_va + 0x10u);
        c->x[1] = 0x044ca35cull;
        t44_call(c, 0x0101cde0ull, 0x017f2dc8ull);
#endif

        c->x[0] = (uint64_t)x20;
        c->x[1] = (uint64_t)(sp_va + 0x3cu);
        c->x[2] = (uint64_t)(sp_va + 0x0cu);
        c->x[3] = 0ull;
        t44_call_ext(c, hle_game_02f51df0, 0x02f51df0ull, 0x017f2ddcull);
        if ((c->x[0] & 1ull) != 0ull) {
            float k = u32_to_f32(0x4e22f983u);
            uint32_t a0 = (uint32_t)arm_fcvtzs_i64(m_ldf32(m, sp_va + 0x0cu) * k);
            uint32_t a1 = (uint32_t)arm_fcvtzs_i64(m_ldf32(m, sp_va + 0x3cu) * k);
            m_st32(m, sp_va + 0x10u, a0);
            m_st32(m, sp_va + 0x14u, a1);
        }
#ifndef GAME_HOT_HLE_STANDALONE
        m_st32(m, x19 + 0u, m_ld32(m, sp_va + 0x10u));
        m_st32(m, x19 + 4u, m_ld32(m, sp_va + 0x14u));
        m_st32(m, x19 + 8u, m_ld32(m, sp_va + 0x18u));
        c->x[0] = (uint64_t)x19;
#else
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(sp_va + 0x10u);
        t44_call(c, 0x0101cde0ull, 0x017f2e10ull);
#endif
        c->sp = saved_sp;
        return;
    }

bail_with_handle:
    c->x[0] = (uint64_t)x20;
    t44_call(c, 0x02f51c20ull, 0x017f2e70ull);
#ifndef GAME_HOT_HLE_STANDALONE
    m_st32(m, x19 + 0u, m_ld32(m, 0x044ca35cu));
    m_st32(m, x19 + 4u, m_ld32(m, 0x044ca360u));
    m_st32(m, x19 + 8u, m_ld32(m, 0x044ca364u));
    c->x[0] = (uint64_t)(sp_va + 0x10u);
#else
    c->x[0] = (uint64_t)x19;
    c->x[1] = 0x044ca35cull;
    t44_call(c, 0x0101cde0ull, 0x017f2e80ull);
    c->x[0] = (uint64_t)(sp_va + 0x10u);
    t44_call(c, 0x01040040ull, 0x017f2e88ull);
#endif
    c->sp = saved_sp;
    return;

ret_zero_angle:
    c->sp = saved_sp;
#ifndef GAME_HOT_HLE_STANDALONE
    m_st32(m, x19 + 0u, m_ld32(m, 0x044ca35cu));
    m_st32(m, x19 + 4u, m_ld32(m, 0x044ca360u));
    m_st32(m, x19 + 8u, m_ld32(m, 0x044ca364u));
    c->x[0] = (uint64_t)x19;
#else
    c->x[0] = (uint64_t)x19;
    c->x[1] = 0x044ca35cull;
    t44_tailcall(c, 0x0101cde0ull);
#endif
}

// Helper for 0x017d7330: update one equip slot (0xbb0, 0xbb8, or 0xbc0)
static void t44_update_equip_slot_017d7330(
    Cpu *c, uint32_t sp_va, uint32_t x19, uint32_t slot_off, uint32_t id_va,
    uint32_t vec_va, float scl_val, uint32_t w20_flags, uint32_t w21_vis,
    uint64_t lr_lk, uint64_t lr_ga, uint64_t lr_gr, uint64_t lr_rtti,
    uint64_t lr_set, uint64_t lr_hide, uint64_t lr_show, uint64_t lr_rel) {
    uint8_t *m = c->mem;
    uint32_t slot = m_ldp32(m, x19 + slot_off);
    if (slot == 0u) return;
    uint32_t idx = m_ld32(m, slot + 0x10u) & 1u;
    uint32_t hdl = m_ld32(m, slot + (idx << 5) + 0x28u);
    m_st32(m, sp_va + 0x38u, hdl);
    if (hdl == 0u) return;

    m_st32(m, id_va, m_ld32(m, m_ldp32(m, x19 + 0x48u) + 0x230u));
    c->x[0] = (uint64_t)(sp_va + 0x28u);
    c->x[1] = (uint64_t)(sp_va + 0x38u);
    c->x[2] = (uint64_t)id_va;
    c->x[3] = 0ull;
    t44_call_ext(c, hle_game_0103fb30, 0x0103fb30ull, lr_lk);

    uint32_t eq = m_ldp32(m, sp_va + 0x28u);
    if (eq != 0u) {
        uint32_t guard_va = m_ldp32(m, 0x042e8f50u);
        if ((t44_ldarb(m, guard_va) & 1u) == 0u) {
            c->x[0] = (uint64_t)guard_va;
            t44_call(c, 0x0320e3e0ull, lr_ga);
            if ((uint32_t)c->x[0] != 0u) {
                m_st64(m, m_ldp32(m, 0x042e8f58u), m_ld64(m, 0x042e8f60u) + 0x10ull);
                c->x[0] = (uint64_t)m_ldp32(m, 0x042e8f50u);
                t44_call(c, 0x0320e3f0ull, lr_gr);
            }
        }
#ifndef GAME_HOT_HLE_STANDALONE
        if (t44_rtti_vcall_cached(c, eq, 0x20u, (uint64_t)m_ldp32(m, 0x042e8f58u), lr_rtti) == 0u) {
            m_st8(m, sp_va + 0x31u, 0u);
        }
#else
        uint64_t fn = m_ld64(m, m_ldp32(m, eq) + 0x20u);
        c->x[0] = (uint64_t)eq;
        c->x[1] = (uint64_t)m_ldp32(m, 0x042e8f58u);
        t44_call(c, fn, lr_rtti);
        if ((c->x[0] & 1ull) == 0ull) m_st8(m, sp_va + 0x31u, 0u);
#endif

        uint32_t eq2 = m_ldp32(m, sp_va + 0x28u);
        if (eq2 != 0u && m_ld8(m, sp_va + 0x30u) != 0u && m_ld8(m, sp_va + 0x31u) != 0u) {
            c->x[0] = (uint64_t)eq2;
            c->x[1] = (uint64_t)vec_va;
            t44_call_ext(c, hle_game_017fabb0, 0x017fabb0ull, lr_set);
            if ((w20_flags & 2u) == 0u) {
                uint32_t eq3 = m_ldp32(m, sp_va + 0x28u);
                if ((m_ld32(m, eq3 + 0x248u) & 2u) == 0u) {
                    uint32_t ef = m_ld32(m, eq3 + 0x248u);
                    float eps = u32_to_f32(0x3a83126fu);
                    // ARM64: fcmp scl, eps; b.hi show (true for scl > eps OR NaN!)
                    if (!(scl_val <= eps) || (w21_vis & 1u) != 0u) {
                        if ((ef & 0x400u) == 0u) {
                            c->x[0] = (uint64_t)eq3;
                            t44_call(c, 0x01029750ull, lr_show);
                        }
                    } else {
                        if ((ef & 0x100u) == 0u) {
                            c->x[0] = (uint64_t)eq3;
                            t44_call(c, 0x01029960ull, lr_hide);
                        }
                    }
                }
            }
        }
    }

#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = (uint64_t)(sp_va + 0x28u);
    t44_call_ext(c, hle_game_0103fcc0, 0x0103fcc0ull, lr_rel);
#else
    (void)lr_rel;
#endif
}

// G3.4: 0x017d7330 (309i): PlayerModel::updateItemEquipScales
ACNH_HOT void hle_game_017d7330(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    float s0_in = v_get_f32(c, 0u);
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0xa0ull);
    c->sp = (uint64_t)sp_va;

    uint32_t actor = m_ldp32(m, x19 + 0x48u);
    uint32_t xf = m_ldp32(m, actor + 0x68u);
    if (xf != 0u) {
        float clamped = arm_fmax_f32(s0_in, u32_to_f32(0x3a83126fu));
        m_stf32(m, x19 + 0xd30u, clamped);
        uint64_t fn = m_ld64(m, m_ldp32(m, xf) + 0x170u);
        v_setf32_zero_hi(c, 0u, clamped);
        c->x[0] = (uint64_t)xf;
        t44_call(c, fn, 0x017d7374ull);
        actor = m_ldp32(m, x19 + 0x48u);
    }

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave R3: 0-ULP empty-slots fast-exit (when bc8==0, all 3 equip slots have slot==0 or hdl==0,
    // and BCSV col cache is already initialized -> 0x01046e10 + BCSV lookup have zero side effects!).
    uint32_t bc8_fast = m_ldp32(m, x19 + 0xbc8u);
    if (bc8_fast == 0u && t44_va_ok(0x042e8d60ull, 16ull)) {
        uint32_t init_va = m_ldp32(m, 0x042e8d60u);
        uint32_t tbl_va  = m_ldp32(m, 0x042e8d68u);
        if (t44_va_ok((uint64_t)init_va, 1ull) && m_ld8(m, init_va) != 0u &&
            t44_va_ok((uint64_t)tbl_va, 0x30ull) && (int32_t)m_ld32(m, tbl_va + 0x2cu) != -1) {
            int any_eq = 0;
            static const uint32_t k_eq_offs[3] = { 0xbb0u, 0xbb8u, 0xbc0u };
            for (uint32_t i = 0u; i < 3u; ++i) {
                uint32_t sl = m_ldp32(m, x19 + k_eq_offs[i]);
                if (sl != 0u) {
                    if (!t44_va_ok((uint64_t)sl, 0x4cu)) { any_eq = 1; break; }
                    uint32_t idx = m_ld32(m, sl + 0x10u) & 1u;
                    if (m_ld32(m, sl + (idx << 5) + 0x28u) != 0u) { any_eq = 1; break; }
                }
            }
            if (!any_eq) {
                c->sp = saved_sp;
                return;
            }
        }
    }
#endif

    uint32_t w20 = m_ld32(m, actor + 0x248u);
    float f_d40 = m_ldf32(m, x19 + 0xd40u);
    float s8_sc = m_ldf32(m, x19 + 0xd38u) * f_d40;
    m_stf32(m, sp_va + 0x50u, s8_sc);
    m_stf32(m, sp_va + 0x54u, s8_sc);
    m_stf32(m, sp_va + 0x58u, s8_sc);
    float s9_sc = f_d40 * m_ldf32(m, x19 + 0xd34u);
    m_stf32(m, sp_va + 0x40u, s9_sc);
    m_stf32(m, sp_va + 0x44u, s9_sc);
    m_stf32(m, sp_va + 0x48u, s9_sc);

    uint32_t bit1 = 0u;
    if (m_ldp32(m, x19 + 0x890u) != 0u) {
        bit1 = ((m_ld32(m, x19 + 0xdc0u) & 2u) != 0u) ? 1u : 0u;
    }
    m_st32(m, sp_va + 0x28u, bit1);

    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)bit1;
    t44_call_ext(c, hle_game_01046e10, 0x01046e10ull, 0x017d73f0ull);
    uint32_t w58 = m_ld32(m, (uint32_t)c->x[0] + 0x58u);
    uint32_t w21 = 0u;
#ifndef GAME_HOT_HLE_STANDALONE
    {
        int bcsv_hit = 0;
        T44BcsvW21Entry *bc = NULL;
        uint32_t bcsv_mgr32 = 0u;
        uint32_t bcsv_ep    = t44_heap_epoch();
        if (t44_va_ok(0x042d3df8ull, 8ull) && t44_va_ok(0x042e8d60ull, 16ull)) {
            uint32_t mgr_slot = m_ldp32(m, 0x042d3df8u);
            uint32_t init_va  = m_ldp32(m, 0x042e8d60u);
            uint32_t tbl_va   = m_ldp32(m, 0x042e8d68u);
            if (t44_va_ok((uint64_t)mgr_slot, 8ull) &&
                t44_va_ok((uint64_t)init_va, 1ull) && m_ld8(m, init_va) != 0u &&
                t44_va_ok((uint64_t)tbl_va, 0x30ull) &&
                (int32_t)m_ld32(m, tbl_va + 0x2cu) != -1) {
                uint64_t mgr64 = m_ld64(m, mgr_slot);
                if (mgr64 != 0ull && t44_va_ok(mgr64, 0x200ull)) {
                    bcsv_mgr32 = (uint32_t)mgr64;
                    uint32_t ci    = t44_core_idx();
                    uint32_t bslot = ((w58 * 2654435761u) >> 29) & 7u;
                    bc = &s_t44_bcsv_w21_cache[ci][bslot];
                    if (__builtin_expect(bc->valid != 0u && bc->heap_epoch == bcsv_ep &&
                                         bc->mem == m && bc->bcsv_mgr == bcsv_mgr32 &&
                                         bc->w58 == w58, 1)) {
                        w21      = (uint32_t)bc->w21;
                        bcsv_hit = 1;
                    }
                }
            }
        }
        if (!bcsv_hit) {
            m_st32(m, sp_va + 0x78u, w58);
            c->x[0] = (uint64_t)(sp_va + 0x78u);
            t44_call_ext(c, hle_game_017e58c0, 0x017e58c0ull, 0x017d7400ull);
            if (c->x[0] != 0ull) {
                m_st32(m, sp_va + 0x28u, 0x13u);
                t44_call_ext(c, hle_game_017caf10, 0x017caf10ull, 0x017d7410ull);
                if (c->x[0] != 0ull) {
                    uint8_t b = m_ld8(m, (uint32_t)c->x[0] + 2u);
                    w21 = ((b & 8u) != 0u) ? 1u : 0u;
                }
            }
            if (bc != NULL && t44_heap_epoch() == bcsv_ep) {
                bc->mem        = m;
                bc->heap_epoch = bcsv_ep;
                bc->bcsv_mgr   = bcsv_mgr32;
                bc->w58        = w58;
                bc->w21        = (uint8_t)w21;
                bc->valid      = 1u;
            }
        }
    }
#else
    m_st32(m, sp_va + 0x78u, w58);

    c->x[0] = (uint64_t)(sp_va + 0x78u);
    t44_call_ext(c, hle_game_017e58c0, 0x017e58c0ull, 0x017d7400ull);
    if (c->x[0] != 0ull) {
        m_st32(m, sp_va + 0x28u, 0x13u);
        t44_call_ext(c, hle_game_017caf10, 0x017caf10ull, 0x017d7410ull);
        if (c->x[0] != 0ull) {
            uint8_t b = m_ld8(m, (uint32_t)c->x[0] + 2u);
            w21 = ((b & 8u) != 0u) ? 1u : 0u;
        }
    }
#endif

    uint32_t bc8 = m_ldp32(m, x19 + 0xbc8u);
    if (bc8 != 0u) {
        uint64_t fn = m_ld64(m, m_ldp32(m, bc8) + 0x198u);
        c->x[0] = (uint64_t)bc8;
        t44_call(c, fn, 0x017d7468ull);
        w21 |= (uint32_t)c->x[0];
    }

    m_st32(m, sp_va + 0x38u, 0u);
    t44_update_equip_slot_017d7330(
        c, sp_va, x19, 0xbb0u, sp_va + 0x18u, sp_va + 0x40u, s9_sc, w20, w21,
        0x017d74b0ull, 0x017d7748ull, 0x017d7778ull, 0x017d74dcull,
        0x017d7504ull, 0x017d7538ull, 0x017d7544ull, 0x017d754cull);
    t44_update_equip_slot_017d7330(
        c, sp_va, x19, 0xbb8u, sp_va + 0x18u, sp_va + 0x50u, s8_sc, w20, w21,
        0x017d758cull, 0x017d7794ull, 0x017d77c4ull, 0x017d75b8ull,
        0x017d75e0ull, 0x017d7614ull, 0x017d7620ull, 0x017d7628ull);

    float s8_c = m_ldf32(m, x19 + 0xd3cu) * m_ldf32(m, x19 + 0xd44u);
    m_stf32(m, sp_va + 0x18u, s8_c);
    m_stf32(m, sp_va + 0x1cu, s8_c);
    m_stf32(m, sp_va + 0x20u, s8_c);
    t44_update_equip_slot_017d7330(
        c, sp_va, x19, 0xbc0u, sp_va + 0x10u, sp_va + 0x18u, s8_c, w20, w21,
        0x017d767cull, 0x017d77d8ull, 0x017d7800ull, 0x017d76acull,
        0x017d76d4ull, 0x017d7708ull, 0x017d7714ull, 0x017d771cull);

    c->sp = saved_sp;
}

// G3.5: 0x02f64410 (116i): PhiveBoneSync::syncBoneToParent (explicit fmaf() for ARM64 fmla!)
ACNH_HOT void hle_game_02f64410(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x100ull);
    c->sp = (uint64_t)sp_va;

    int32_t bone_idx = (int16_t)m_ld16(m, x19 + 2u);
    if (bone_idx < 0) {
        c->sp = saved_sp;
        return;
    }

    int32_t unit_idx = (int16_t)m_ld16(m, x19);
    uint32_t arr = m_ldp32(m, m_ldp32(m, x20 + 0x28u) + 0x38u);
    uint32_t slot = m_ldp32(m, (uint32_t)((int64_t)arr + (int64_t)unit_idx * 8));
    uint32_t x21 = m_ldp32(m, slot);

    uint32_t guard_va = m_ldp32(m, 0x042e8440u);
    if ((t44_ldarb(m, guard_va) & 1u) == 0u) {
        c->x[0] = (uint64_t)guard_va;
        t44_call(c, 0x0320e3e0ull, 0x02f645b0ull);
        if ((uint32_t)c->x[0] != 0u) {
            m_st64(m, m_ldp32(m, 0x042e8448u), m_ld64(m, 0x042e8450u) + 0x10ull);
            c->x[0] = (uint64_t)m_ldp32(m, 0x042e8440u);
            t44_call(c, 0x0320e3f0ull, 0x02f645d8ull);
        }
    }
    if (x21 == 0u) { c->sp = saved_sp; return; }

#ifndef GAME_HOT_HLE_STANDALONE
    if (t44_rtti_vcall_cached(c, x21, 0x00u, (uint64_t)m_ldp32(m, 0x042e8448u), 0x02f64478ull) == 0u) {
        c->sp = saved_sp;
        return;
    }
#else
    uint64_t rtti_fn = m_ld64(m, m_ldp32(m, x21));
    c->x[0] = (uint64_t)x21;
    c->x[1] = (uint64_t)m_ldp32(m, 0x042e8448u);
    t44_call(c, rtti_fn, 0x02f64478ull);
    if ((c->x[0] & 1ull) == 0ull) { c->sp = saved_sp; return; }
#endif

    uint32_t skel = m_ldp32(m, x21 + 0x110u);
    if (skel == 0u) { c->sp = saved_sp; return; }
    uint32_t res_skel = m_ldp32(m, skel);
    if (res_skel == 0u) { c->sp = saved_sp; return; }
    uint32_t bones = m_ldp32(m, res_skel + 0x10u);
    uint32_t bone_va = (uint32_t)((int64_t)bone_idx * 0x60 + (int64_t)bones);
    if (bone_va == 0u || unit_idx == -1) { c->sp = saved_sp; return; }
    uint16_t par_u16 = m_ld16(m, bone_va + 0x2au);
    if (par_u16 == 0xffffu) { c->sp = saved_sp; return; }

    int32_t par_idx = (int16_t)par_u16;
    uint32_t u0 = m_ldp32(m, m_ldp32(m, (uint32_t)((int64_t)m_ldp32(m, m_ldp32(m, x20 + 0x28u) + 0x38u) + (int64_t)unit_idx * 8)));
    uint64_t fn70 = m_ld64(m, m_ldp32(m, u0) + 0x70u);
    c->x[0] = (uint64_t)u0;
    c->x[1] = (uint64_t)(sp_va + 0x90u);
    c->x[2] = (uint64_t)(uint32_t)par_idx;
    t44_call(c, fn70, 0x02f644e0ull);

    int32_t unit_idx2 = (int16_t)m_ld16(m, x19);
    uint32_t u1 = m_ldp32(m, m_ldp32(m, (uint32_t)((int64_t)m_ldp32(m, m_ldp32(m, x20 + 0x28u) + 0x38u) + (int64_t)unit_idx2 * 8)));
    uint64_t fn70b = m_ld64(m, m_ldp32(m, u1) + 0x70u);
    c->x[0] = (uint64_t)u1;
    c->x[1] = (uint64_t)(sp_va + 0x60u);
    c->x[2] = (uint64_t)(uint32_t)(int32_t)(int16_t)m_ld16(m, x19 + 2u);
    t44_call(c, fn70b, 0x02f64508ull);

    c->x[0] = (uint64_t)(sp_va + 0x30u);
    c->x[1] = (uint64_t)(sp_va + 0x90u);
    t44_call_ext(c, hle_game_01058f00, 0x01058f00ull, 0x02f64514ull);

    float a0[4], a1[4], a2[4], b0[4], b1[4], b2[4];
    for (uint32_t j = 0u; j < 4u; ++j) {
        a0[j] = m_ldf32(m, sp_va + 0x30u + j * 4u);
        a1[j] = m_ldf32(m, sp_va + 0x40u + j * 4u);
        a2[j] = m_ldf32(m, sp_va + 0x50u + j * 4u);
        b0[j] = m_ldf32(m, sp_va + 0x60u + j * 4u);
        b1[j] = m_ldf32(m, sp_va + 0x70u + j * 4u);
        b2[j] = m_ldf32(m, sp_va + 0x80u + j * 4u);
    }

    float zero = 0.0f;
    for (uint32_t j = 0u; j < 4u; ++j) {
        float c0 = fmaf(b2[j], a0[2], fmaf(b1[j], a0[1], b0[j] * a0[0]));
        float c1 = fmaf(b2[j], a1[2], fmaf(b1[j], a1[1], b0[j] * a1[0]));
        float c2 = fmaf(b2[j], a2[2], fmaf(b1[j], a2[1], b0[j] * a2[0]));
        m_stf32(m, sp_va + 0x00u + j * 4u, ((j == 3u) ? a0[3] : zero) + c0);
        m_stf32(m, sp_va + 0x10u + j * 4u, ((j == 3u) ? a1[3] : zero) + c1);
        m_stf32(m, sp_va + 0x20u + j * 4u, ((j == 3u) ? a2[3] : zero) + c2);
    }

    c->x[0] = m_ld64(m, x20 + 0x28u);
    c->x[1] = (uint64_t)x19;
    c->x[2] = (uint64_t)sp_va;
    t44_call(c, 0x02ab6b80ull, 0x02f6458cull);
    c->sp = saved_sp;
}

// ============================================================================
// Group 5 — PutItem P3 Tiny Callees (9 PCs)
//   0x0152ba70, 0x01aaf8b0, 0x0163d140, 0x0165d910, 0x0163e940,
//   0x0152c0e0, 0x0161cbf0, 0x01aa9310, 0x01880cb0
// ============================================================================

// G5.1: 0x0152ba70 (14i): UnitBox::UnitBox (default ctor)
ACNH_HOT void hle_game_0152ba70(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    m_st64(m, self, m_ld64(m, 0x042e4378u) + 0x10ull);
    c->x[0] = (uint64_t)(self + 8u);
    t44_call_ext(c, hle_game_0152b260, 0x0152b260ull, 0x0152ba98ull);

    c->sp = saved_sp;
    c->x[0] = (uint64_t)(self + 0x18u);
    t44_tailcall_ext(c, hle_game_0152b260, 0x0152b260ull);
}

// Helper for 0x01aaf8b0: BPRM u8 field lookup with cached offset slot
static uint32_t t44_bprm_u8_01aaf8b0(
    Cpu *c, uint32_t x20, uint32_t x23_init, uint32_t x24_cache,
    uint32_t slot_off, uint32_t hash_key,
    uint64_t lr_e80a, uint64_t lr_e80b, uint64_t lr_e60, uint64_t lr_e50) {
    uint8_t *m = c->mem;
    while (m_ld32(m, x20) != 0u) {
        uint32_t hdr = 0u;
        if (m_ld8(m, x23_init) == 0u) {
            m_st8(m, x23_init, 1u);
            m_st64(m, x24_cache + 0x10u, ~0ull);
            m_st64(m, x24_cache + 0x18u, ~0ull);
            m_st64(m, x24_cache + 0x00u, ~0ull);
            m_st64(m, x24_cache + 0x08u, ~0ull);
            c->x[0] = (uint64_t)x20;
            t44_call(c, 0x02665e80ull, lr_e80b);
            hdr = (uint32_t)c->x[0];
            if (hdr == 0u) return 0u;
        } else {
            int32_t off = (int32_t)m_ld32(m, x24_cache + slot_off);
            if (off >= 0) {
                uint32_t addr = x20 + (uint32_t)off;
                return (addr != 0u) ? (uint32_t)m_ld8(m, addr) : 0u;
            }
            if (off != -1) return 0u;
            c->x[0] = (uint64_t)x20;
            t44_call(c, 0x02665e80ull, lr_e80a);
            hdr = (uint32_t)c->x[0];
            if (hdr == 0u) return 0u;
        }
        c->x[0] = (uint64_t)hdr;
        t44_call(c, 0x02665e60ull, lr_e60);
        uint32_t entries = (uint32_t)c->x[0];
        if (entries == 0u) return 0u;
        c->x[0] = (uint64_t)hdr;
        t44_call(c, 0x02665e50ull, lr_e50);
        uint32_t cnt = (uint32_t)c->x[0];
        m_st32(m, x24_cache + slot_off, 0xfffffffeu);
        if (cnt == 0u) return 0u;
        int found = 0;
        for (uint32_t i = 0u; i < cnt; ++i) {
            if (m_ld32(m, entries + i * 8u) == hash_key) {
                uint32_t val = m_ld32(m, entries + i * 8u + 4u);
                m_st32(m, x24_cache + slot_off, (val == 0xffffffffu) ? 0u : val);
                found = 1;
                break;
            }
        }
        if (!found) return 0u;
    }
    return 0u;
}

// G5.2: 0x01aaf8b0 (171i): ItemParam::getUnitFootprint
ACNH_HOT void hle_game_01aaf8b0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x70ull);
    c->sp = (uint64_t)sp_va;

    if ((t44_ldarb(m, 0x0454d010u) & 1u) == 0u) {
        c->x[0] = 0x0454d010ull;
        t44_call(c, 0x0320e3e0ull, 0x01aafb38ull);
        if ((uint32_t)c->x[0] != 0u) {
            m_st64(m, 0x0454d1a0u, m_ld64(m, 0x042d1598u) + 0x10ull);
            m_st64(m, 0x0454d1a8u, 0x0000000200000002ull);
            c->x[0] = 0x0454d010ull;
            t44_call(c, 0x0320e3f0ull, 0x01aafb58ull);
        }
    }

    c->x[0] = (uint64_t)x21;
    t44_call(c, 0x01aab060ull, 0x01aaf8f0ull);
    uint32_t item_id = (uint32_t)c->x[0];
    m_st32(m, sp_va + 0x0cu, item_id);

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042f3f48u));
    c->x[1] = (uint64_t)item_id;
    t44_call(c, 0x01a652c0ull, 0x01aaf908ull);
    uint32_t x20 = (uint32_t)c->x[0];
    if (x20 == 0u) {
        c->sp = saved_sp;
        return;
    }

    if (m_ld64(m, x21 + 0x10u) == 0ull) {
        m_st32(m, x19 + 8u, m_ld32(m, 0x0454d1a8u));
        m_st32(m, x19 + 0xcu, m_ld32(m, 0x0454d1acu));
        c->sp = saved_sp;
        return;
    }

    uint32_t w26 = 0u;
    uint32_t w8  = 0u;
    if (m_ld32(m, x20) != 0u) {
        uint32_t x23 = m_ldp32(m, 0x042f03e0u);
        uint32_t x24 = m_ldp32(m, 0x042f03e8u);
        w26 = t44_bprm_u8_01aaf8b0(
            c, x20, x23, x24, 0x10u, 0x16b8f524u,
            0x01aaf964ull, 0x01aaf9e8ull, 0x01aaf970ull, 0x01aaf980ull);
        if (m_ld32(m, x20) != 0u) {
            w8 = t44_bprm_u8_01aaf8b0(
                c, x20, x23, x24, 0x1cu, 0xbcb13dafu,
                0x01aafa60ull, 0x01aafae8ull, 0x01aafa6cull, 0x01aafa7cull);
        }
    }
    m_st32(m, x19 + 8u, w26);
    m_st32(m, x19 + 0xcu, w8);
    c->sp = saved_sp;
}

// G5.3: 0x0163d140 (8i): FieldLayer::isIndoorOrSpecialLayer
ACNH_HOT void hle_game_0163d140(Cpu *c) {
    uint32_t w0 = (uint32_t)c->x[0];
    c->x[0] = ((w0 - 2u) < 4u) ? 1ull : 0ull;
}

// G5.4: 0x0165d910 (15i): PutItem::makeUnitBox
ACNH_HOT void hle_game_0165d910(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x1 = (uint32_t)c->x[1];
    uint32_t x2 = (uint32_t)c->x[2];
    uint64_t x3 = c->x[3];
    uint32_t w4 = (uint32_t)c->x[4];

    uint32_t w2 = m_ld32(m, x1 + 8u);
    uint32_t w3 = m_ld32(m, x1 + 0xcu);
    if ((w4 & 1u) == 0u) {
        int32_t r = (int32_t)m_ld32(m, x2);
        if ((r % 2) == 1) {
            uint32_t tmp = w2;
            w2 = w3;
            w3 = tmp;
        }
    }
    c->x[1] = x3;
    c->x[2] = (uint64_t)w2;
    c->x[3] = (uint64_t)w3;
    t44_tailcall(c, 0x0152bcf0ull);
}

// G5.5: 0x0163e940 (5i): FieldUnitGrid::markPutItemBox
ACNH_HOT void hle_game_0163e940(Cpu *c) {
    uint8_t *m = c->mem;
    c->x[1] = c->x[0];
    c->x[0] = m_ld64(m, 0x042e6d48u);
    c->x[2] = 0ull;
    t44_tailcall_ext(c, hle_game_014ddf40, 0x014ddf40ull);
}

// G5.6: 0x0152c0e0 (14i): UnitBox::~UnitBox
ACNH_HOT void hle_game_0152c0e0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    m_st64(m, self, m_ld64(m, 0x042e4378u) + 0x10ull);
    c->x[0] = (uint64_t)(self + 0x18u);
    t44_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x0152c108ull);

    c->sp = saved_sp;
    c->x[0] = (uint64_t)(self + 8u);
    t44_tailcall_ext(c, hle_game_0152b3e0, 0x0152b3e0ull);
}

// G5.7: 0x0161cbf0 (7i): PutItem::getStateMachineState
ACNH_HOT void hle_game_0161cbf0(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x10ull;

    t44_call(c, 0x01029ae0ull, 0x0161cbfcull);
    if (c->x[0] != 0ull) {
        c->x[0] = (uint64_t)m_ld32(m, (uint32_t)c->x[0] + 8u);
    }
    c->sp = saved_sp;
}

// G5.8: 0x01aa9310 (37i): ItemParam::isWallOrCeilingKind
ACNH_HOT void hle_game_01aa9310(Cpu *c) {
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    c->x[0] = (uint64_t)x19;
    t44_call(c, 0x01aa8ce0ull, 0x01aa932cull);
    if ((uint32_t)c->x[0] == 9u) { c->x[0] = 1ull; c->sp = saved_sp; return; }

    c->x[0] = (uint64_t)x19;
    t44_call(c, 0x01aa8ce0ull, 0x01aa9350ull);
    if ((uint32_t)c->x[0] == 0xau) { c->x[0] = 1ull; c->sp = saved_sp; return; }

    c->x[0] = (uint64_t)x19;
    t44_call(c, 0x01aa8ce0ull, 0x01aa9384ull);
    c->x[0] = ((uint32_t)c->x[0] == 0xbu) ? 1ull : 0ull;
    c->sp = saved_sp;
}

// G5.9: 0x01880cb0 (9i): FgHideManager::isVisible
ACNH_HOT void hle_game_01880cb0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d71a0u));
    if (mgr == 0u) {
        c->x[0] = 1ull;
        return;
    }
    c->x[1] = (uint64_t)(uint32_t)c->x[0];
    c->x[0] = (uint64_t)mgr;
    t44_tailcall(c, 0x01851fc0ull);
}

// ============================================================================
// Group 4 — Top Un-HLE'd AMC P2/P3 Actors (8 PCs)
//   0x01070170, 0x0179cf30, 0x01198cd0, 0x026598a0,
//   0x0265c4b0, 0x02663040, 0x010aab90, 0x01a9c3a0
// ============================================================================

// Helper for 0x01070170: RTTI check for *(x19+0x80) against 0x042d2b58 / 0x042d2b60
static uint32_t t44_check_rtti_01070170(
    Cpu *c, uint32_t obj, uint64_t vtbl_val,
    uint64_t lr_ga, uint64_t lr_gr, uint64_t lr_rtti) {
    uint8_t *m = c->mem;
    uint32_t guard_va = m_ldp32(m, 0x042d2b58u);
    if ((t44_ldarb(m, guard_va) & 1u) == 0u) {
        c->x[0] = (uint64_t)guard_va;
        t44_call(c, 0x0320e3e0ull, lr_ga);
        if ((uint32_t)c->x[0] != 0u) {
            m_st64(m, m_ldp32(m, 0x042d2b60u), vtbl_val);
            c->x[0] = (uint64_t)m_ldp32(m, 0x042d2b58u);
            t44_call(c, 0x0320e3f0ull, lr_gr);
        }
    }
    uint64_t fn = m_ld64(m, m_ldp32(m, obj) + 0x10u);
    c->x[0] = (uint64_t)obj;
    c->x[1] = (uint64_t)m_ldp32(m, 0x042d2b60u);
    t44_call(c, fn, lr_rtti);
    return (uint32_t)(c->x[0] & 1ull);
}

// G4.1: 0x01070170 (618i): FieldGridRipple::calcPhase3
ACNH_HOT void hle_game_01070170(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x1d0ull);
    c->sp = (uint64_t)sp_va;

    if (m_ld64(m, x19 + 0x280u) == 0ull) { c->sp = saved_sp; return; }
    uint32_t x21 = m_ldp32(m, x19 + 0x258u);
    if ((t44_ldarb(m, 0x04348bf8u) & 1u) == 0u) {
        c->x[0] = 0x04348bf8ull;
        t44_call(c, 0x0320e3e0ull, 0x01070ac0ull);
        if ((uint32_t)c->x[0] != 0u) {
            m_st64(m, 0x04348bf0u, m_ld64(m, 0x042d23f8u) + 0x10ull);
            c->x[0] = 0x04348bf8ull;
            t44_call(c, 0x0320e3f0ull, 0x01070ae0ull);
        }
    }
    if (x21 == 0u) { c->sp = saved_sp; return; }
    {
        uint64_t fn = m_ld64(m, m_ldp32(m, x21) + 0x10u);
        c->x[0] = (uint64_t)x21;
        c->x[1] = 0x04348bf0ull;
        t44_call(c, fn, 0x010701d4ull);
        if ((c->x[0] & 1ull) == 0ull) { c->sp = saved_sp; return; }
    }

    uint32_t x29_m_c0 = sp_va + 0x100u;
    uint32_t x29_m_b0 = sp_va + 0x110u;
    uint32_t x29_m_98 = sp_va + 0x128u;
    uint32_t x29_m_68 = sp_va + 0x158u;
    uint32_t x29_m_64 = sp_va + 0x15cu;

    uint32_t cam_at = m_ldp32(m, 0x042d2b50u);
    float s9 = m_ldf32(m, cam_at + 0u);
    float s8 = m_ldf32(m, cam_at + 8u);

    uint32_t x20 = x19 + 0x288u;
    c->x[0] = (uint64_t)x20;
    t44_call(c, 0x0266a0a0ull, 0x010701f4ull);

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d1ba8u));
    c->x[1] = 0ull;
    t44_call_ext(c, hle_game_01565070, 0x01565070ull, 0x01070208ull);
    c->x[1] = c->x[0] + 0x10ull;
    c->x[0] = (uint64_t)x29_m_c0;
    t44_call(c, 0x0156be40ull, 0x01070214ull);

    c->x[0] = (uint64_t)(x21 + 0x1b0u);
    t44_call(c, m_ld64(m, m_ldp32(m, x21 + 0x1b0u) + 0xf0u), 0x0107022cull);
    float s10 = s9 - m_ldf32(m, (uint32_t)c->x[0]);

    c->x[0] = (uint64_t)(x21 + 0x180u);
    t44_call(c, m_ld64(m, m_ldp32(m, x21 + 0x180u) + 0xf0u), 0x01070244ull);
    float min_z = s8 - m_ldf32(m, (uint32_t)c->x[0]);
    m_stf32(m, sp_va + 0xb8u, s10);
    m_st32(m,  sp_va + 0xbcu, 0u);
    m_stf32(m, sp_va + 0xc0u, min_z);
    c->x[0] = (uint64_t)(sp_va + 0x70u);
    c->x[1] = (uint64_t)(sp_va + 0xb8u);
    t44_call(c, 0x01567f90ull, 0x01070268ull);

    c->x[0] = (uint64_t)(x21 + 0x1b0u);
    t44_call(c, m_ld64(m, m_ldp32(m, x21 + 0x1b0u) + 0xf0u), 0x01070278ull);
    float max_x = s9 + m_ldf32(m, (uint32_t)c->x[0]);

    c->x[0] = (uint64_t)(x21 + 0x150u);
    t44_call(c, m_ld64(m, m_ldp32(m, x21 + 0x150u) + 0xf0u), 0x01070290ull);
    float max_z = s8 + m_ldf32(m, (uint32_t)c->x[0]);
    m_stf32(m, sp_va + 0x50u, max_x);
    m_st32(m,  sp_va + 0x54u, 0u);
    m_stf32(m, sp_va + 0x58u, max_z);
    c->x[0] = (uint64_t)x29_m_98;
    c->x[1] = (uint64_t)(sp_va + 0x50u);
    t44_call(c, 0x01567f90ull, 0x010702b0ull);

    c->x[0] = (uint64_t)(sp_va + 0xd8u);
    c->x[1] = (uint64_t)(sp_va + 0x70u);
    c->x[2] = (uint64_t)x29_m_98;
    t44_call(c, 0x0156bb40ull, 0x010702c4ull);

    c->x[0] = (uint64_t)x29_m_98;
    t44_call(c, 0x015681d0ull, 0x010702ccull);
    c->x[0] = (uint64_t)(sp_va + 0x70u);
    t44_call(c, 0x015681d0ull, 0x010702d4ull);

    uint32_t bmin = sp_va + 0xe0u;
    uint32_t bmax = sp_va + 0xf0u;
    c->x[0] = (uint64_t)x29_m_98;
    c->x[1] = (uint64_t)bmin;
    c->x[2] = (uint64_t)bmax;
    c->x[3] = (uint64_t)bmin;
    t44_call(c, 0x0156c480ull, 0x010702f0ull);

    c->x[0] = (uint64_t)(sp_va + 0x70u);
    c->x[1] = (uint64_t)bmin;
    c->x[2] = (uint64_t)bmax;
    c->x[3] = (uint64_t)bmax;
    t44_call(c, 0x0156c480ull, 0x01070304ull);

    c->x[0] = (uint64_t)(sp_va + 0x70u);
    t44_call(c, 0x0156c4a0ull, 0x0107030cull);
    {
        uint32_t r = (uint32_t)c->x[0];
        m_st64(m, sp_va + 0xb8u, m_ld64(m, r + 0u));
        m_st64(m, sp_va + 0xc0u, m_ld64(m, r + 8u));
        c->x[0] = (uint64_t)(sp_va + 0xc8u);
        c->x[1] = (uint64_t)(r + 0x10u);
        t44_call(c, 0x01568190ull, 0x01070324ull);
    }
    c->x[0] = (uint64_t)(sp_va + 0x70u);
    t44_call(c, 0x0156c490ull, 0x0107032cull);

    int32_t w23_cand = 0;
    uint32_t w24_tot = 0u;
    c->x[0] = (uint64_t)x29_m_98;
    c->x[1] = (uint64_t)(sp_va + 0xb8u);
    t44_call(c, 0x0156c520ull, 0x01070338ull);
    while ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)x29_m_98;
        t44_call(c, 0x0156c530ull, 0x01070354ull);
        uint32_t cell_it = (uint32_t)c->x[0];

        c->x[0] = (uint64_t)x29_m_c0;
        c->x[1] = (uint64_t)cell_it;
        t44_call(c, 0x0156c270ull, 0x01070364ull);
        if ((c->x[0] & 1ull) != 0ull) {
            uint32_t cx = m_ld32(m, cell_it + 8u);
            uint32_t cz = m_ld32(m, cell_it + 0xcu);
            uint32_t dx = cx - m_ld32(m, x29_m_b0 + 0u);
            uint32_t gw = m_ld32(m, x19 + 0x278u);
            uint32_t cell_p = m_ldp32(m, x19 + 0x280u);
            if (gw > dx) {
                uint32_t dz = cz - m_ld32(m, x29_m_b0 + 4u);
                if (m_ld32(m, x19 + 0x27cu) > dz) {
                    int32_t idx = (int32_t)(gw * dz + dx);
                    cell_p = (uint32_t)((int64_t)cell_p + (int64_t)idx * 2);
                }
            }
            if (m_ld8(m, cell_p) != 0u) {
                int8_t cd = (int8_t)m_ld8(m, cell_p + 1u);
                if (cd > 0) {
                    w24_tot += 1u;
                } else {
                    c->x[0] = (uint64_t)x20;
                    c->x[1] = (uint64_t)(gw * cz + cx);
                    t44_call(c, 0x0266a0e0ull, 0x010703dcull);
                    w23_cand += 1;
                    w24_tot += m_ld8(m, cell_p);
                }
            }
        }
        c->x[0] = (uint64_t)x29_m_98;
        t44_call(c, 0x0156c4a0ull, 0x010703f0ull);
        c->x[0] = (uint64_t)x29_m_98;
        c->x[1] = (uint64_t)(sp_va + 0xb8u);
        t44_call(c, 0x0156c520ull, 0x010703fcull);
    }

    c->x[0] = (uint64_t)(sp_va + 0xb8u);
    t44_call(c, 0x0156c490ull, 0x01070408ull);
    c->x[0] = (uint64_t)x29_m_98;
    t44_call(c, 0x0156c490ull, 0x01070410ull);

    uint64_t rtti_vtbl = m_ld64(m, 0x042d17e8u) + 0x10ull;
    uint32_t x22_o = m_ldp32(m, x19 + 0x80u);
    if (x22_o != 0u) {
        if (t44_check_rtti_01070170(c, x22_o, rtti_vtbl, 0x01070af4ull, 0x01070b1cull, 0x01070440ull)) {
            m_st32(m, x22_o + 0x720u, w24_tot);
        }
    }

    uint32_t g7d0 = m_ldp32(m, m_ldp32(m, 0x042d27d0u));
    uint32_t hidden = (g7d0 != 0u && m_ld8(m, g7d0 + 0xb4u) != 0u) ? 1u : 0u;
    if (w23_cand < 1) goto cleanup_boxes;

    uint32_t x25_arr = x19 + 0x398u;
    if (hidden != 0u) {
        c->x[0] = (uint64_t)(x19 + 0x298u);
        c->x[1] = 0ull;
        c->x[2] = 0x104ull;
        t44_call(c, 0x0320e440ull, 0x01070484ull);
    } else {
        c->x[0] = (uint64_t)(x21 + 0x120u);
        t44_call(c, m_ld64(m, m_ldp32(m, x21 + 0x120u) + 0xf0u), 0x0107049cull);
        float prod = m_ldf32(m, (uint32_t)c->x[0]) * (float)(int32_t)w24_tot;
        int32_t tr = arm_fcvtzs_i32(prod);
        int32_t w24_n = tr + ((prod != (float)tr && prod >= 0.0f) ? 1 : 0);

        c->x[0] = (uint64_t)(x19 + 0x298u);
        c->x[1] = 0ull;
        c->x[2] = 0x104ull;
        if (w24_n >= 0x40) {
            t44_call(c, 0x0320e440ull, 0x010704f8ull);
            w24_n = 0x40;
        } else {
            t44_call(c, 0x0320e440ull, 0x010704e4ull);
            if (w24_n < 1) goto do_sort;
        }

        if (w23_cand < w24_n) {
            for (int32_t i = 1; i <= w23_cand && i <= w24_n; ++i) {
                uint32_t slot = x19 + 0x298u + (uint32_t)(i - 1) * 4u;
                m_st32(m, slot, (uint32_t)i);
                int32_t cnt = (int32_t)m_ld32(m, x19 + 0x398u);
                if (cnt < (int32_t)m_ld32(m, x19 + 0x39cu)) {
                    uint32_t pbuf = m_ldp32(m, x19 + 0x3a0u);
                    m_st64(m, pbuf + (uint32_t)cnt * 8u, (uint64_t)slot);
                    m_st32(m, x19 + 0x398u, (uint32_t)(cnt + 1));
                }
            }
        } else {
            uint32_t tls_key_va = m_ldp32(m, 0x042d2b68u);
            int32_t w25 = 0;
            while (w25 < w24_n && w25 < w23_cand) {
                c->x[0] = (uint64_t)m_ld32(m, tls_key_va);
                t44_call_ext(c, hle_game_0320e5c0, 0x0320e5c0ull, 0x01070574ull);
                t44_call_ext(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x01070578ull);
                uint32_t pick = (uint32_t)(((uint64_t)(uint32_t)c->x[0] * (uint64_t)(uint32_t)w23_cand) >> 32) + 1u;
                int dup = 0;
                for (uint32_t k = 0u; k < 0x40u; ++k) {
                    if (m_ld32(m, x19 + 0x298u + k * 4u) == pick) { dup = 1; break; }
                }
                if (!dup) {
                    uint32_t dst = ((uint32_t)w25 < 0x40u) ? (x19 + 0x298u + (uint32_t)w25 * 4u) : (x19 + 0x298u);
                    m_st32(m, dst, pick);
                    int32_t cnt = (int32_t)m_ld32(m, x19 + 0x398u);
                    if (cnt < (int32_t)m_ld32(m, x19 + 0x39cu)) {
                        uint32_t pbuf = m_ldp32(m, x19 + 0x3a0u);
                        m_st64(m, pbuf + (uint32_t)cnt * 8u, (uint64_t)dst);
                        m_st32(m, x19 + 0x398u, (uint32_t)(cnt + 1));
                    }
                    w25 += 1;
                }
            }
        }
    }

do_sort:
    c->x[0] = (uint64_t)x25_arr;
    t44_call(c, 0x01070b20ull, 0x01070620ull);

    {
        int32_t w28 = 0;
        if ((int32_t)m_ld32(m, x19 + 0x290u) >= 1) {
            c->x[0] = (uint64_t)x20;
            c->x[1] = 0ull;
            t44_call(c, 0x0266a210ull, 0x01070638ull);
            if ((c->x[0] & 1ull) != 0ull) {
                w28 = 1;
                while (w28 < (int32_t)m_ld32(m, x19 + 0x290u)) {
                    c->x[0] = (uint64_t)x20;
                    c->x[1] = (uint64_t)(uint32_t)w28;
                    t44_call(c, 0x0266a260ull, 0x0107065cull);
                    if ((c->x[0] & 1ull) != 0ull) break;
                    w28 += 1;
                }
            }
        }
        uint32_t w24_lim = m_ld32(m, x19 + 0x290u);
        if ((uint32_t)w28 == w24_lim) goto cleanup_boxes;

        uint32_t out_idx = 0u;
        uint32_t w23_ord = 0u;
        uint32_t w22_cur = (uint32_t)w28;
        while (m_ld32(m, x25_arr) != 0u) {
            uint32_t target_ord = m_ld32(m, m_ldp32(m, m_ldp32(m, x19 + 0x3a0u)));
            w23_ord += 1u;
            if (w23_ord == target_ord) {
                int32_t gw = (int32_t)m_ld32(m, x19 + 0x278u);
                int32_t q  = (int32_t)w28 / gw;
                int32_t r  = (int32_t)w28 - q * gw;
                c->x[0] = (uint64_t)(sp_va + 0xa8u);
                c->x[1] = (uint64_t)(m_ld32(m, x29_m_b0 + 0u) + (uint32_t)r);
                c->x[2] = (uint64_t)(m_ld32(m, x29_m_b0 + 4u) + (uint32_t)q);
                t44_call(c, 0x01568050ull, 0x0107071cull);

                uint32_t sx = m_ld32(m, sp_va + 0xb0u);
                uint32_t sz = m_ld32(m, sp_va + 0xb4u);
                uint32_t gw2 = m_ld32(m, x19 + 0x278u);
                uint32_t x27_cell = m_ldp32(m, x19 + 0x280u);
                if (gw2 > sx && m_ld32(m, x19 + 0x27cu) > sz) {
                    int32_t idx = (int32_t)(gw2 * sz + sx);
                    x27_cell = (uint32_t)((int64_t)x27_cell + (int64_t)idx * 2);
                }

                uint32_t x28_o = m_ldp32(m, x19 + 0x80u);
                if (x28_o != 0u &&
                    t44_check_rtti_01070170(c, x28_o, rtti_vtbl, 0x01070a58ull, 0x01070a78ull, 0x01070788ull)) {
                    c->x[0] = (uint64_t)(sp_va + 0xa8u);
                    c->x[1] = (uint64_t)(sp_va + 0x98u);
                    t44_call_ext(c, hle_game_01568360, 0x01568360ull, 0x01070798ull);

                    c->x[0] = (uint64_t)(sp_va + 0x70u);
                    t44_call_ext(c, hle_game_0152ba70, 0x0152ba70ull, 0x010707a0ull);

                    c->x[0] = (uint64_t)(sp_va + 0xa8u);
                    c->x[1] = (uint64_t)(sp_va + 0x70u);
                    t44_call_ext(c, hle_game_015685d0, 0x015685d0ull, 0x010707acull);

                    m_st32(m, x29_m_64, 0u);
                    uint32_t umin = sp_va + 0x78u;
                    uint32_t umax = sp_va + 0x88u;
                    c->x[0] = (uint64_t)(sp_va + 0xb8u);
                    c->x[1] = (uint64_t)umin;
                    c->x[2] = (uint64_t)umax;
                    c->x[3] = (uint64_t)umin;
                    t44_call_ext(c, hle_game_0152c950, 0x0152c950ull, 0x010707c8ull);

                    c->x[0] = (uint64_t)x29_m_98;
                    c->x[1] = (uint64_t)umin;
                    c->x[2] = (uint64_t)umax;
                    c->x[3] = (uint64_t)umax;
                    t44_call_ext(c, hle_game_0152c950, 0x0152c950ull, 0x010707dcull);

                    c->x[0] = (uint64_t)x29_m_98;
                    t44_call_ext(c, hle_game_0152c970, 0x0152c970ull, 0x010707e4ull);
                    {
                        uint32_t rr = (uint32_t)c->x[0];
                        m_st64(m, sp_va + 0x50u, m_ld64(m, rr + 0u));
                        m_st64(m, sp_va + 0x58u, m_ld64(m, rr + 8u));
                        c->x[0] = (uint64_t)(sp_va + 0x60u);
                        c->x[1] = (uint64_t)(rr + 0x10u);
                        t44_call_ext(c, hle_game_0152b3a0, 0x0152b3a0ull, 0x010707f8ull);
                    }
                    c->x[0] = (uint64_t)x29_m_98;
                    t44_call_ext(c, hle_game_0152c960, 0x0152c960ull, 0x01070800ull);

                    int32_t hit_cnt = 0;
                    c->x[0] = (uint64_t)(sp_va + 0xb8u);
                    c->x[1] = (uint64_t)(sp_va + 0x50u);
                    t44_call_ext(c, hle_game_0152c9b0, 0x0152c9b0ull, 0x0107080cull);
                    while ((c->x[0] & 1ull) != 0ull) {
                        c->x[0] = (uint64_t)(sp_va + 0xb8u);
                        t44_call_ext(c, hle_game_0152c9e0, 0x0152c9e0ull, 0x01070820ull);
                        uint32_t u_ptr = (uint32_t)c->x[0];
                        m_st32(m, x29_m_68, 0u);
                        c->x[0] = (uint64_t)u_ptr;
                        c->x[1] = (uint64_t)x29_m_68;
                        t44_call(c, 0x01187700ull, 0x01070830ull);
                        if ((c->x[0] & 1ull) != 0ull) {
                            c->x[0] = (uint64_t)u_ptr;
                            c->x[1] = (uint64_t)(sp_va + 0x40u);
                            t44_call(c, 0x0152b5a0ull, 0x01070840ull);
                            c->x[0] = (uint64_t)(sp_va + 0x40u);
                            c->x[1] = 0ull;
                            t44_call(c, 0x017263f0ull, 0x0107084cull);
                            float wy = v_get_f32(c, 0u);
                            m_stf32(m, sp_va + 0x44u, wy);
                            uint32_t dst_p = ((uint32_t)hit_cnt < 2u) ? (x29_m_98 + (uint32_t)hit_cnt * 12u) : x29_m_98;
                            m_st32(m,  dst_p + 0u, m_ld32(m, sp_va + 0x40u));
                            m_stf32(m, dst_p + 4u, wy);
                            m_st32(m,  dst_p + 8u, m_ld32(m, sp_va + 0x48u));
                            int32_t prev = hit_cnt;
                            hit_cnt += 1;
                            if (prev > 0) break;
                            m_st32(m, x29_m_64, m_ld32(m, x29_m_68));
                        }
                        c->x[0] = (uint64_t)(sp_va + 0xb8u);
                        t44_call_ext(c, hle_game_0152c970, 0x0152c970ull, 0x010708a0ull);
                        c->x[0] = (uint64_t)(sp_va + 0xb8u);
                        c->x[1] = (uint64_t)(sp_va + 0x50u);
                        t44_call_ext(c, hle_game_0152c9b0, 0x0152c9b0ull, 0x010708acull);
                    }

                    c->x[0] = (uint64_t)(sp_va + 0x50u);
                    t44_call_ext(c, hle_game_0152c960, 0x0152c960ull, 0x010708b8ull);
                    c->x[0] = (uint64_t)(sp_va + 0xb8u);
                    t44_call_ext(c, hle_game_0152c960, 0x0152c960ull, 0x010708c0ull);

                    uint32_t px_u, py_u, pz_u;
                    if (hit_cnt <= 1) {
                        px_u = m_ld32(m, x29_m_98 + 0u);
                        py_u = m_ld32(m, x29_m_98 + 4u);
                        pz_u = m_ld32(m, x29_m_98 + 8u);
                    } else {
                        px_u = f32_to_u32((m_ldf32(m, x29_m_98 + 0u) + m_ldf32(m, x29_m_98 + 12u)) * 0.5f);
                        py_u = f32_to_u32((m_ldf32(m, x29_m_98 + 4u) + m_ldf32(m, x29_m_98 + 16u)) * 0.5f);
                        pz_u = f32_to_u32((m_ldf32(m, x29_m_98 + 8u) + m_ldf32(m, x29_m_98 + 20u)) * 0.5f);
                    }
                    int32_t dir = (int32_t)m_ld32(m, x29_m_64);
                    float ang = ((uint32_t)dir <= 3u) ? m_ldf32(m, 0x039d5aa0u + (uint32_t)dir * 4u) : 0.0f;

                    uint32_t p_pos = (out_idx < 0x40u) ? (x28_o + 0x2e0u + out_idx * 12u) : (x28_o + 0x2e0u);
                    uint32_t p_ang = (out_idx < 0x40u) ? (x28_o + 0x5e0u + out_idx * 4u)  : (x28_o + 0x5e0u);
                    uint32_t p_flg = (out_idx < 0x40u) ? (x28_o + 0x6e0u + out_idx)       : (x28_o + 0x6e0u);
                    m_st32(m, p_pos + 0u, px_u);
                    m_st32(m, p_pos + 4u, py_u);
                    m_st32(m, p_pos + 8u, pz_u);
                    m_stf32(m, p_ang, ang);
                    m_st8(m, p_flg, 1u);
                    out_idx += 1u;

                    c->x[0] = (uint64_t)(sp_va + 0x70u);
                    t44_call_ext(c, hle_game_0152c0e0, 0x0152c0e0ull, 0x01070984ull);
                }

                c->x[0] = (uint64_t)(x21 + 0xc0u);
                t44_call(c, m_ld64(m, m_ldp32(m, x21 + 0xc0u) + 0xf0u), 0x01070994ull);
                uint32_t cd_min = m_ld32(m, (uint32_t)c->x[0]);

                c->x[0] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d2b68u));
                t44_call_ext(c, hle_game_0320e5c0, 0x0320e5c0ull, 0x010709a8ull);
                uint64_t rng_ptr = c->x[0];

                c->x[0] = (uint64_t)(x21 + 0xf0u);
                t44_call(c, m_ld64(m, m_ldp32(m, x21 + 0xf0u) + 0xf0u), 0x010709bcull);
                uint32_t cd_rng = m_ld32(m, (uint32_t)c->x[0]);

                c->x[0] = rng_ptr;
                t44_call_ext(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x010709c8ull);
                uint32_t cd_add = (uint32_t)(((uint64_t)(uint32_t)c->x[0] * (uint64_t)cd_rng) >> 32);
                m_st8(m, x27_cell + 1u, (uint8_t)(cd_min + cd_add));

                int32_t cnt = (int32_t)m_ld32(m, x25_arr);
                if (cnt >= 1) {
                    uint32_t pbuf = m_ldp32(m, x19 + 0x3a0u);
                    c->x[0] = (uint64_t)pbuf;
                    c->x[1] = (uint64_t)(pbuf + 8u);
                    c->x[2] = (uint64_t)(int64_t)((cnt << 3) - 8);
                    t44_call(c, 0x0320e600ull, 0x01070a04ull);
                    m_st32(m, x19 + 0x398u, m_ld32(m, x19 + 0x398u) - 1u);
                }
                c->x[0] = (uint64_t)(sp_va + 0xa8u);
                t44_call(c, 0x015681d0ull, 0x01070a18ull);
            }

            // Advance w28 to next set bit
            uint32_t next_bit = w22_cur + 1u;
            while ((int32_t)next_bit < (int32_t)m_ld32(m, x19 + 0x290u)) {
                c->x[0] = (uint64_t)x20;
                c->x[1] = (uint64_t)next_bit;
                w22_cur = next_bit;
                t44_call(c, 0x0266a260ull, 0x01070a38ull);
                if ((c->x[0] & 1ull) != 0ull) break;
                next_bit = w22_cur + 1u;
            }
            w22_cur = next_bit;
            w28 = (int32_t)next_bit;
            if (w24_lim == next_bit) break;
        }
    }

cleanup_boxes:
    c->x[0] = (uint64_t)(sp_va + 0xd8u);
    t44_call_ext(c, hle_game_0156bf80, 0x0156bf80ull, 0x01070a84ull);
    c->x[0] = (uint64_t)x29_m_c0;
    t44_call_ext(c, hle_game_0156bf80, 0x0156bf80ull, 0x01070a8cull);
    c->sp = saved_sp;
}

// Helper for 0x0179cf30: set UBO field (double vfn_20 + 0x029daa30)
static void t44_ubo_set_0179cf30(
    Cpu *c, uint32_t x19, uint32_t x20, uint32_t slot_idx, uint32_t data_va,
    uint64_t lr_v1, uint64_t lr_v2, uint64_t lr_set) {
    uint8_t *m = c->mem;
    uint32_t dst = m_ldp32(m, x19 + 0x2a8u);
    c->x[0] = (uint64_t)x20;
    t44_call(c, m_ld64(m, m_ldp32(m, x19 + 0x298u) + 0x20u), lr_v1);
    c->x[0] = (uint64_t)x20;
    t44_call(c, m_ld64(m, m_ldp32(m, x19 + 0x298u) + 0x20u), lr_v2);
    c->x[0] = (uint64_t)x20;
    c->x[1] = (uint64_t)dst;
    c->x[2] = (uint64_t)slot_idx;
    c->x[3] = (uint64_t)data_va;
    c->x[4] = 0ull;
    c->x[5] = 1ull;
    t44_call_ext(c, hle_game_029daa30, 0x029daa30ull, lr_set);
}

// G4.2: 0x0179cf30 (634i): EnvFogActor::calc
ACNH_HOT void hle_game_0179cf30(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w1  = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0xb0ull);
    c->sp = (uint64_t)sp_va;

    if (w1 == 0xdu) {
        uint32_t x24 = m_ldp32(m, m_ldp32(m, x19 + 0x280u) + 8u);
        uint8_t  w23 = m_ld8(m, x19 + 0x2d1u);
        uint32_t x20 = x19 + 0x298u;

        // Slot 0
        c->x[0] = (uint64_t)(x24 + 0x1e8u);
        t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x1e8u) + 0xf0u), 0x0179d1b0ull);
        uint32_t p0 = (uint32_t)c->x[0];
        t44_ubo_set_0179cf30(c, x19, x20, 0u, p0, 0x0179d1c8ull, 0x0179d1d8ull, 0x0179d1f4ull);

        // Slot 1
        c->x[0] = (uint64_t)(x24 + 0x220u);
        t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x220u) + 0xf0u), 0x0179d204ull);
        float f1 = (float)m_ld32(m, (uint32_t)c->x[0]);
        m_stf32(m, sp_va + 0x10u, f1);
        t44_ubo_set_0179cf30(c, x19, x20, 1u, sp_va + 0x10u, 0x0179d220ull, 0x0179d230ull, 0x0179d250ull);

        // Slot 2
        c->x[0] = (uint64_t)(x24 + 0x2f0u);
        t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x2f0u) + 0xf0u), 0x0179d260ull);
        uint32_t v2 = m_ld32(m, (uint32_t)c->x[0]);
        m_st32(m, sp_va + 0x10u, v2);
        t44_ubo_set_0179cf30(c, x19, x20, 2u, sp_va + 0x10u, 0x0179d278ull, 0x0179d288ull, 0x0179d2a8ull);

        // Slot 3
        uint32_t x22_mgr = m_ldp32(m, 0x042d0780u);
        c->x[0] = m_ld64(m, m_ldp32(m, x22_mgr) + 0x70u);
        c->x[1] = 0ull;
        t44_call(c, 0x0177aa90ull, 0x0179d2c0ull);
        m_st32(m, sp_va + 0x10u, v_get_u32(c, 0u));
        m_st32(m, sp_va + 0x14u, v_get_u32(c, 1u));
        m_st32(m, sp_va + 0x18u, v_get_u32(c, 2u));
        t44_ubo_set_0179cf30(c, x19, x20, 3u, sp_va + 0x10u, 0x0179d2dcull, 0x0179d2ecull, 0x0179d308ull);

        // Slot 4
        c->x[0] = m_ld64(m, m_ldp32(m, x22_mgr) + 0x70u);
        c->x[1] = 0ull;
        t44_call(c, 0x0177a0e0ull, 0x0179d318ull);
        uint32_t v_ptr = (uint32_t)c->x[0];
        float vx = m_ldf32(m, v_ptr + 0u);
        float vy = m_ldf32(m, v_ptr + 4u);
        float vz = m_ldf32(m, v_ptr + 8u);
        float ox = m_ldf32(m, x19 + 0x34cu) + (((vx * m_ldf32(m, x19 + 0x340u)) + (vy * m_ldf32(m, x19 + 0x344u))) + (vz * m_ldf32(m, x19 + 0x348u)));
        float oy = m_ldf32(m, x19 + 0x35cu) + (((vx * m_ldf32(m, x19 + 0x350u)) + (vy * m_ldf32(m, x19 + 0x354u))) + (vz * m_ldf32(m, x19 + 0x358u)));
        float oz = m_ldf32(m, x19 + 0x36cu) + (((vx * m_ldf32(m, x19 + 0x360u)) + (vy * m_ldf32(m, x19 + 0x364u))) + (vz * m_ldf32(m, x19 + 0x368u)));
        m_stf32(m, sp_va + 0u, ox);
        m_stf32(m, sp_va + 4u, oy);
        m_stf32(m, sp_va + 8u, oz);
        t44_ubo_set_0179cf30(c, x19, x20, 4u, sp_va, 0x0179d3b8ull, 0x0179d3c8ull, 0x0179d3e4ull);

        // Slot 5
        m_st64(m, sp_va + 0x10u, m_ld64(m, x19 + 0x378u));
        m_st32(m, sp_va + 0x18u, m_ld32(m, x19 + 0x370u));
        m_st32(m, sp_va + 0x1cu, m_ld32(m, x19 + 0x374u));
        t44_ubo_set_0179cf30(c, x19, x20, 5u, sp_va + 0x10u, 0x0179d40cull, 0x0179d41cull, 0x0179d438ull);

        // Slot 6
        c->x[0] = (uint64_t)(x24 + 0x250u);
        t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x250u) + 0xf0u), 0x0179d448ull);
        m_st32(m, sp_va + 0x10u, m_ld32(m, (uint32_t)c->x[0]));
        t44_ubo_set_0179cf30(c, x19, x20, 6u, sp_va + 0x10u, 0x0179d460ull, 0x0179d470ull, 0x0179d490ull);

        // Slot 7
        c->x[0] = (uint64_t)(x24 + 0x280u);
        t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x280u) + 0xf0u), 0x0179d4a0ull);
        m_st32(m, sp_va + 0x10u, m_ld32(m, (uint32_t)c->x[0]));
        t44_ubo_set_0179cf30(c, x19, x20, 7u, sp_va + 0x10u, 0x0179d4b8ull, 0x0179d4c8ull, 0x0179d4e8ull);

        // Flush + ping-pong advance
        uint32_t mul_a = (uint32_t)m_ld16(m, x19 + 0x2d2u) * (uint32_t)m_ld8(m, x19 + 0x2d1u);
        uint32_t sz_a  = m_ld32(m, x19 + 0x2c8u);
        c->x[0] = (uint64_t)x20;
        t44_call(c, m_ld64(m, m_ldp32(m, x19 + 0x298u) + 0x20u), 0x0179d508ull);
        uint32_t a1 = sz_a + (uint32_t)c->x[0] - 1u;
        c->x[0] = (uint64_t)x20;
        t44_call(c, m_ld64(m, m_ldp32(m, x19 + 0x298u) + 0x20u), 0x0179d520ull);
        uint32_t aligned1 = a1 & (0u - (uint32_t)c->x[0]);
        uint32_t off1 = mul_a * aligned1 + m_ld32(m, x19 + 0x2b0u);
        m_st32(m, sp_va + 0x10u, off1);
        m_st32(m, sp_va + 0x14u, m_ld32(m, x19 + 0x2b4u));
        m_st64(m, sp_va + 0x18u, m_ld64(m, x19 + 0x2b8u));
        m_st64(m, sp_va + 0x20u, m_ld64(m, x19 + 0x2c0u));
        c->x[0] = (uint64_t)(sp_va + 0x10u);
        c->x[1] = (uint64_t)m_ld32(m, x19 + 0x2c8u);
        t44_call_ext(c, hle_game_029c3a70, 0x029c3a70ull, 0x0179d550ull);

        m_st8(m, x19 + 0x2d1u, (w23 == 0u) ? 1u : 0u);
        uint32_t mul_b = (w23 == 0u) ? (uint32_t)m_ld16(m, x19 + 0x2d2u) : 0u;
        uint32_t sz_b  = m_ld32(m, x19 + 0x2c8u);
        c->x[0] = (uint64_t)x20;
        t44_call(c, m_ld64(m, m_ldp32(m, x19 + 0x298u) + 0x20u), 0x0179d578ull);
        uint32_t a2 = sz_b + (uint32_t)c->x[0] - 1u;
        c->x[0] = (uint64_t)x20;
        t44_call(c, m_ld64(m, m_ldp32(m, x19 + 0x298u) + 0x20u), 0x0179d590ull);
        uint32_t aligned2 = a2 & (0u - (uint32_t)c->x[0]);
        uint32_t off2 = aligned2 * mul_b + m_ld32(m, x19 + 0x2b0u);
        uint64_t buf_ptr = m_ld64(m, x19 + 0x2b8u);
        uint64_t gpu_base = buf_ptr;
        if (buf_ptr != 0ull) {
            uint64_t fn_addr = m_ld64(m, m_ldp32(m, 0x042e7060u));
            c->x[0] = buf_ptr;
            t44_call(c, fn_addr, 0x0179d5b8ull);
            gpu_base = c->x[0];
        }
        m_st64(m, x19 + 0x2a8u, gpu_base + (uint64_t)off2);
        c->sp = saved_sp;
        return;
    }

    if (w1 != 0u) { c->sp = saved_sp; return; }

    uint32_t x23_mgr = m_ldp32(m, 0x042d0780u);
    c->x[0] = m_ld64(m, x23_mgr);
    c->x[1] = 0ull;
    t44_call_ext(c, hle_game_01794f70, 0x01794f70ull, 0x0179cf78ull);
    uint32_t x20_ctx = (uint32_t)c->x[0];
    if (x20_ctx == 0u || m_ld8(m, x19 + 0x38u) == 0u) { c->sp = saved_sp; return; }

    c->x[0] = (uint64_t)x19;
    t44_call(c, m_ld64(m, m_ldp32(m, x19) + 0xc0u), 0x0179cf98ull);
    if ((c->x[0] & 1ull) == 0ull) { c->sp = saved_sp; return; }

    c->x[0] = (uint64_t)x20_ctx;
    t44_call_ext(c, hle_game_02a25050, 0x02a25050ull, 0x0179cfa4ull);
    c->x[1] = c->x[0] + 8ull;
    c->x[0] = (uint64_t)(sp_va + 0x10u);
    t44_call_ext(c, hle_game_01058f00, 0x01058f00ull, 0x0179cfb0ull);

    uint32_t x24 = m_ldp32(m, m_ldp32(m, x19 + 0x280u) + 8u);
    c->x[0] = (uint64_t)x20_ctx;
    t44_call_ext(c, hle_game_02a25050, 0x02a25050ull, 0x0179cfc0ull);
    uint32_t cam = (uint32_t)c->x[0];

    uint32_t g_ac0 = m_ldp32(m, 0x042e8ac0u);
    if ((t44_ldarb(m, g_ac0) & 1u) == 0u) {
        c->x[0] = (uint64_t)g_ac0;
        t44_call(c, 0x0320e3e0ull, 0x0179d8acull);
        if ((uint32_t)c->x[0] != 0u) {
            m_st64(m, m_ldp32(m, 0x042e8ac8u), m_ld64(m, 0x042e8ad0u) + 0x10ull);
            c->x[0] = (uint64_t)m_ldp32(m, 0x042e8ac0u);
            t44_call(c, 0x0320e3f0ull, 0x0179d8d4ull);
        }
    }

    if (cam != 0u) {
        c->x[0] = (uint64_t)cam;
        c->x[1] = (uint64_t)m_ldp32(m, 0x042e8ac8u);
        t44_call(c, m_ld64(m, m_ldp32(m, cam)), 0x0179cff0ull);
        if ((c->x[0] & 1ull) != 0ull &&
            m_ld8(m, m_ldp32(m, m_ldp32(m, x23_mgr) + 0x70u) + 0xc8u) == 0u) {
            c->x[0] = (uint64_t)(x24 + 0x518u);
            t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x518u) + 0xf0u), 0x0179d018ull);
            uint32_t p1 = (uint32_t)c->x[0];
            c->x[0] = (uint64_t)(x24 + 0x4e0u);
            t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x4e0u) + 0xf0u), 0x0179d02cull);
            c->x[2] = c->x[0];
            c->x[0] = (uint64_t)(x19 + 0x310u);
            c->x[1] = (uint64_t)p1;
            c->x[3] = (uint64_t)cam;
            c->x[4] = (uint64_t)m_ld8(m, m_ldp32(m, m_ldp32(m, x23_mgr) + 0x70u) + 0xc8u);
            t44_call_ext(c, hle_game_0179d920, 0x0179d920ull, 0x0179d04cull);
            uint32_t u8 = v_get_u32(c, 0u);
            uint32_t u9 = v_get_u32(c, 1u);

            c->x[0] = (uint64_t)(x24 + 0x588u);
            t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x588u) + 0xf0u), 0x0179d068ull);
            uint32_t p2 = (uint32_t)c->x[0];
            c->x[0] = (uint64_t)(x24 + 0x550u);
            t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x550u) + 0xf0u), 0x0179d07cull);
            c->x[2] = c->x[0];
            c->x[0] = (uint64_t)(x19 + 0x328u);
            c->x[1] = (uint64_t)p2;
            c->x[3] = (uint64_t)cam;
            c->x[4] = (uint64_t)m_ld8(m, m_ldp32(m, m_ldp32(m, x23_mgr) + 0x70u) + 0xc8u);
            t44_call_ext(c, hle_game_0179d920, 0x0179d920ull, 0x0179d09cull);
            uint32_t u10 = v_get_u32(c, 0u);
            uint32_t u11 = v_get_u32(c, 1u);

            c->x[0] = (uint64_t)(x24 + 0x250u);
            t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x250u) + 0xf0u), 0x0179d0b4ull);
            m_st32(m, (uint32_t)c->x[0], u8);
            m_st32(m, x24 + 0x270u, m_ld32(m, x24 + 0x270u) | 0x01000000u);

            c->x[0] = (uint64_t)(x24 + 0x280u);
            t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x280u) + 0xf0u), 0x0179d0d4ull);
            m_st32(m, (uint32_t)c->x[0], u9);
            m_st32(m, x24 + 0x2a0u, m_ld32(m, x24 + 0x2a0u) | 0x01000000u);

            c->x[0] = (uint64_t)(x24 + 0x320u);
            t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x320u) + 0xf0u), 0x0179d0f4ull);
            m_st32(m, (uint32_t)c->x[0], u10);
            m_st32(m, x24 + 0x340u, m_ld32(m, x24 + 0x340u) | 0x01000000u);

            c->x[0] = (uint64_t)(x24 + 0x350u);
            t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x350u) + 0xf0u), 0x0179d114ull);
            m_st32(m, (uint32_t)c->x[0], u11);
            m_st32(m, x24 + 0x370u, m_ld32(m, x24 + 0x370u) | 0x01000000u);
        }
    }

    uint64_t mgr_o = m_ld64(m, x23_mgr);
    c->x[0] = (uint64_t)x19;
    t44_call(c, 0x0176bf10ull, 0x0179d130ull);
    c->x[1] = (uint64_t)(uint32_t)c->x[0];
    c->x[0] = mgr_o;
    t44_call(c, 0x01794f30ull, 0x0179d13cull);
    uint32_t env_o = (uint32_t)c->x[0];
    if (env_o != 0u) {
        int32_t key = (int16_t)m_ld16(m, m_ldp32(m, m_ldp32(m, 0x042e7de0u)));
        uint32_t cnt = m_ld32(m, env_o + 0x4f68u);
        uint32_t arr = m_ldp32(m, env_o + 0x4f70u);
        uint32_t ent = (cnt > (uint32_t)key) ? (uint32_t)((int64_t)arr + (int64_t)key * 4) : arr;
        uint32_t target = 0u;
        if (m_ld16(m, ent + 2u) != 0u) {
            uint32_t idx = m_ld16(m, ent);
            target = m_ldp32(m, m_ldp32(m, env_o + 0x4f80u) + idx * 8u);
        }
        uint32_t g_de8 = m_ldp32(m, 0x042e7de8u);
        if ((t44_ldarb(m, g_de8) & 1u) == 0u) {
            c->x[0] = (uint64_t)g_de8;
            t44_call(c, 0x0320e3e0ull, 0x0179d8e8ull);
            if ((uint32_t)c->x[0] != 0u) {
                m_st64(m, m_ldp32(m, 0x042e7df0u), m_ld64(m, 0x042e7dd8u) + 0x10ull);
                c->x[0] = (uint64_t)m_ldp32(m, 0x042e7de8u);
                t44_call(c, 0x0320e3f0ull, 0x0179d910ull);
            }
        }
        if (target != 0u) {
            c->x[0] = (uint64_t)target;
            c->x[1] = (uint64_t)m_ldp32(m, 0x042e7df0u);
            t44_call(c, m_ld64(m, m_ldp32(m, target) + 0x48u), 0x0179d614ull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = (uint64_t)(x24 + 0x320u);
                t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x320u) + 0xf0u), 0x0179d628ull);
                m_st32(m, target + 0x128u, m_ld32(m, (uint32_t)c->x[0]));

                c->x[0] = (uint64_t)(x24 + 0x350u);
                t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x350u) + 0xf0u), 0x0179d640ull);
                m_st32(m, target + 0x148u, m_ld32(m, (uint32_t)c->x[0]));

                c->x[0] = (uint64_t)(x24 + 0x380u);
                t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x380u) + 0xf0u), 0x0179d658ull);
                uint32_t col_p = (uint32_t)c->x[0];
                uint64_t c01 = m_ld64(m, col_p);
                uint32_t c2  = m_ld32(m, col_p + 8u);
                float    ca  = m_ldf32(m, col_p + 12u);

                c->x[0] = (uint64_t)(x24 + 0x3c0u);
                t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x3c0u) + 0xf0u), 0x0179d67cull);
                float a_out = ca * m_ldf32(m, (uint32_t)c->x[0]);
                m_st32(m, target + 0x190u, c2);
                m_st64(m, target + 0x188u, c01);
                m_stf32(m, target + 0x194u, a_out);
            }
        }
    }

    c->x[0] = (uint64_t)(x24 + 0x2f0u);
    t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x2f0u) + 0xf0u), 0x0179d6a8ull);
    float s8_f = m_ldf32(m, (uint32_t)c->x[0]);

    c->x[0] = (uint64_t)(x24 + 0x450u);
    t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x450u) + 0xf0u), 0x0179d6c0ull);
    float s9_f = m_ldf32(m, (uint32_t)c->x[0]);

    c->x[0] = (uint64_t)(x24 + 0x188u);
    t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x188u) + 0xf0u), 0x0179d6d4ull);
    uint8_t en = m_ld8(m, (uint32_t)c->x[0]);

    if (en != 0u) {
        float dens = s8_f * s9_f;

        c->x[0] = m_ld64(m, x23_mgr); c->x[1] = 0ull;
        t44_call(c, 0x01795ae0ull, 0x0179d6ecull);
        uint32_t dst = (uint32_t)c->x[0];
        c->x[0] = (uint64_t)(x24 + 0x280u);
        t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x280u) + 0xf0u), 0x0179d700ull);
        float far_v = m_ldf32(m, (uint32_t)c->x[0]);
        c->x[0] = (uint64_t)(x24 + 0x250u);
        t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x250u) + 0xf0u), 0x0179d718ull);
        m_stf32(m, dst + 0x3a0u, far_v - m_ldf32(m, (uint32_t)c->x[0]));

        c->x[0] = m_ld64(m, x23_mgr); c->x[1] = 0ull;
        t44_call(c, 0x01795ae0ull, 0x0179d730ull);
        dst = (uint32_t)c->x[0];
        c->x[0] = (uint64_t)(x24 + 0x250u);
        t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x250u) + 0xf0u), 0x0179d744ull);
        m_st32(m, dst + 0x3a4u, m_ld32(m, (uint32_t)c->x[0]));

        c->x[0] = m_ld64(m, x23_mgr); c->x[1] = 0ull;
        t44_call(c, 0x01795ae0ull, 0x0179d758ull);
        dst = (uint32_t)c->x[0];
        c->x[0] = (uint64_t)(x24 + 0x3f0u);
        t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x3f0u) + 0xf0u), 0x0179d76cull);
        m_st32(m, dst + 0x3b4u, m_ld32(m, (uint32_t)c->x[0]));

        c->x[0] = m_ld64(m, x23_mgr); c->x[1] = 0ull;
        t44_call(c, 0x01795ae0ull, 0x0179d780ull);
        dst = (uint32_t)c->x[0];
        c->x[0] = (uint64_t)(x24 + 0x420u);
        t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x420u) + 0xf0u), 0x0179d794ull);
        m_st32(m, dst + 0x3b8u, m_ld32(m, (uint32_t)c->x[0]));

        c->x[0] = m_ld64(m, x23_mgr); c->x[1] = 0ull;
        t44_call(c, 0x01795ae0ull, 0x0179d7a8ull);
        dst = (uint32_t)c->x[0];
        c->x[0] = (uint64_t)(x24 + 0x2b0u);
        t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x2b0u) + 0xf0u), 0x0179d7c0ull);
        uint32_t cr = m_ld32(m, (uint32_t)c->x[0]);
        c->x[0] = (uint64_t)(x24 + 0x2b0u);
        t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x2b0u) + 0xf0u), 0x0179d7d4ull);
        uint32_t cg = m_ld32(m, (uint32_t)c->x[0] + 4u);
        c->x[0] = (uint64_t)(x24 + 0x2b0u);
        t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x2b0u) + 0xf0u), 0x0179d7e8ull);
        uint32_t cb = m_ld32(m, (uint32_t)c->x[0] + 8u);
        m_st32(m, dst + 0x3a8u, cr);
        m_st32(m, dst + 0x3acu, cg);
        m_st32(m, dst + 0x3b0u, cb);

        c->x[0] = m_ld64(m, x23_mgr); c->x[1] = 0ull;
        t44_call(c, 0x01795ae0ull, 0x0179d804ull);
        dst = (uint32_t)c->x[0];
        c->x[0] = (uint64_t)(x24 + 0x450u);
        t44_call(c, m_ld64(m, m_ldp32(m, x24 + 0x450u) + 0xf0u), 0x0179d818ull);
        m_st32(m, dst + 0x3bcu, m_ld32(m, (uint32_t)c->x[0]));
        m_stf32(m, dst + 0x3c0u, dens);
        m_st32(m, dst + 0x3c4u, 0x3f800000u);
    } else {
        c->x[0] = m_ld64(m, x23_mgr); c->x[1] = 0ull;
        t44_call(c, 0x01795ae0ull, 0x0179d838ull);
        m_st32(m, (uint32_t)c->x[0] + 0x3a0u, 0x3f800000u);

        c->x[0] = m_ld64(m, x23_mgr); c->x[1] = 0ull;
        t44_call(c, 0x01795ae0ull, 0x0179d84cull);
        m_st32(m, (uint32_t)c->x[0] + 0x3a4u, 0u);

        c->x[0] = m_ld64(m, x23_mgr); c->x[1] = 0ull;
        t44_call(c, 0x01795ae0ull, 0x0179d85cull);
        m_st32(m, (uint32_t)c->x[0] + 0x3b4u, 0u);

        c->x[0] = m_ld64(m, x23_mgr); c->x[1] = 0ull;
        t44_call(c, 0x01795ae0ull, 0x0179d86cull);
        m_st32(m, (uint32_t)c->x[0] + 0x3b8u, 0u);

        c->x[0] = m_ld64(m, x23_mgr); c->x[1] = 0ull;
        t44_call(c, 0x01795ae0ull, 0x0179d87cull);
        m_st64(m, (uint32_t)c->x[0] + 0x3a8u, 0ull);
        m_st32(m, (uint32_t)c->x[0] + 0x3b0u, 0u);

        c->x[0] = m_ld64(m, x23_mgr); c->x[1] = 0ull;
        t44_call(c, 0x01795ae0ull, 0x0179d890ull);
        m_st64(m, (uint32_t)c->x[0] + 0x3bcu, 0ull);
        m_st32(m, (uint32_t)c->x[0] + 0x3c4u, 0u);
    }

    c->sp = saved_sp;
}

// G4.3: 0x01198cd0 (381i): InsectAlertSensor::calc
ACNH_HOT void hle_game_01198cd0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0xe0ull);
    c->sp = (uint64_t)sp_va;

    m_st16(m, x19 + 0x291u, 0u);
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0df0u));
    t44_call_ext(c, hle_game_01bc8790, 0x01bc8790ull, 0x01198d18ull);
    if ((c->x[0] & 1ull) == 0ull) { c->sp = saved_sp; return; }

    m_st32(m, x19 + 0x2c8u, 0x7f7fffffu);
    m_st32(m, sp_va + 0x58u, 0x7fc00000u);

    c->x[8] = (uint64_t)(sp_va + 0x20u);
    t44_call_ext(c, hle_game_01e669c0, 0x01e669c0ull, 0x01198d34ull);
    c->x[8] = (uint64_t)(sp_va + 0x10u);
    t44_call_ext(c, hle_game_01e669e0, 0x01e669e0ull, 0x01198d3cull);

    c->x[0] = (uint64_t)sp_va;
    c->x[1] = (uint64_t)(sp_va + 0x20u);
    t44_call_ext(c, hle_game_01da3fc0, 0x01da3fc0ull, 0x01198d48ull);
    m_st8(m, sp_va + 8u, m_ld8(m, sp_va + 0x28u));
    m_st32(m, sp_va + 4u, m_ld32(m, sp_va + 0x24u));

    uint32_t w25_hit = 0u;
    c->x[0] = (uint64_t)sp_va;
    c->x[1] = (uint64_t)(sp_va + 0x10u);
    t44_call_ext(c, hle_game_01e66950, 0x01e66950ull, 0x01198d64ull);
    if ((c->x[0] & 1ull) != 0ull) {
        uint32_t x26_fld = m_ldp32(m, 0x042d1ba8u);
        uint32_t x27_z   = m_ldp32(m, 0x042d06b0u);
        uint32_t x21_net = m_ldp32(m, 0x042d7420u);
        float s10_01 = u32_to_f32(0x3dcccccdU);

        do {
            c->x[0] = (uint64_t)sp_va;
            c->x[1] = 0ull;
            t44_call(c, 0x01e66710ull, 0x01198da4ull);
            uint32_t x22_pos = (uint32_t)c->x[0];
            if (x22_pos != 0u) {
                c->x[0] = (uint64_t)sp_va;
                c->x[1] = 0ull;
                t44_call_ext(c, hle_game_01e6fbf0, 0x01e6fbf0ull, 0x01198db8ull);
                c->x[0] = (uint64_t)x19;
                t44_call(c, m_ld64(m, m_ldp32(m, x19) + 0x108u), 0x01198dc8ull);
                float s8_spd = v_get_f32(c, 0u);

                c->x[0] = (uint64_t)sp_va;
                t44_call(c, 0x01e838c0ull, 0x01198dd4ull);
                uint32_t w23_act = (uint32_t)c->x[0];

                if (m_ld8(m, x19 + 0x294u) == 0u) {
                    c->x[0] = (uint64_t)sp_va;
                    t44_call_ext(c, hle_game_01e669b0, 0x01e669b0ull, 0x01198eecull);
                    uint64_t pl = c->x[0];
                    uint32_t xf = m_ldp32(m, m_ldp32(m, x19 + 0x48u) + 0x68u);
                    float dx = m_ldf32(m, x22_pos) - m_ldf32(m, xf + 0x278u);
                    float dz = m_ldf32(m, x22_pos + 8u) - m_ldf32(m, xf + 0x280u);
                    float d = t44_fsqrt_checked(c, (dx * dx) + (dz * dz), 0x01198f30ull);
                    v_setf32_zero_hi(c, 0u, d);
                    c->x[0] = (uint64_t)x19;
                    c->x[1] = (uint64_t)(sp_va + 0x58u);
                    c->x[2] = pl;
                    t44_call(c, m_ld64(m, m_ldp32(m, x19) + 0xf8u), 0x011990a4ull);
                } else {
                    uint8_t f2d8 = m_ld8(m, x19 + 0x2d8u);
                    if ((f2d8 & 1u) != 0u && (w23_act & 1u) == 0u) {
                        uint32_t xf = m_ldp32(m, m_ldp32(m, x19 + 0x48u) + 0x68u);
                        float dx = m_ldf32(m, xf + 0x278u) - m_ldf32(m, x22_pos);
                        float dz = m_ldf32(m, xf + 0x280u) - m_ldf32(m, x22_pos + 8u);
                        float d = t44_fsqrt_checked(c, (dx * dx) + (dz * dz), 0x01198e34ull);
                        uint32_t add_hit = 0u;
                        if (s8_spd > 0.0f) {
                            float rad = m_ldf32(m, x19 + 0x298u);
                            if (!(d > rad)) {
                                float g = ((s8_spd * rad) / arm_fmaxnm_f32(d, s10_01)) * m_ldf32(m, x19 + 0x2a0u);
                                float nv = m_ldf32(m, x19 + 0x2b0u) + g;
                                float mx = m_ldf32(m, x19 + 0x2bcu);
                                float c1 = (nv > mx) ? mx : nv;
                                float c2 = (nv < 0.0f) ? 0.0f : c1;
                                m_stf32(m, x19 + 0x2b0u, c2);
                                add_hit = 1u;
                            }
                        }
                        w25_hit |= add_hit;
                        f2d8 = m_ld8(m, x19 + 0x2d8u);
                    }
                    if ((f2d8 & 2u) != 0u) {
                        uint32_t base_scan = m_ldp32(m, 0x042d7428u) + 8u;
                        int any_nz = 0;
                        for (uint32_t k = 0u; k < 0x900u; ++k) {
                            if (m_ld32(m, base_scan + k * 4u) != 0u) { any_nz = 1; break; }
                        }
                        if (any_nz) {
                            c->x[0] = (uint64_t)(sp_va + 0x40u);
                            c->x[1] = (uint64_t)x22_pos;
                            t44_call(c, 0x01567f90ull, 0x01198f54ull);
                            c->x[0] = (uint64_t)(sp_va + 0x30u);
                            c->x[1] = (uint64_t)(x19 + 0x2dcu);
                            t44_call(c, 0x01567f90ull, 0x01198f60ull);
                            c->x[0] = (uint64_t)(sp_va + 0x40u);
                            c->x[1] = (uint64_t)(sp_va + 0x30u);
                            t44_call(c, 0x01568240ull, 0x01198f6cull);
                            uint32_t same_blk = (uint32_t)c->x[0];
                            c->x[0] = (uint64_t)(sp_va + 0x30u);
                            t44_call(c, 0x015681d0ull, 0x01198f78ull);
                            c->x[0] = (uint64_t)(sp_va + 0x40u);
                            t44_call(c, 0x015681d0ull, 0x01198f80ull);
                            if ((same_blk & 1u) == 0u) {
                                m_st32(m, x19 + 0x2b0u, m_ld32(m, x19 + 0x2bcu));
                            }
                        }
                    }

                    uint32_t xf = m_ldp32(m, m_ldp32(m, x19 + 0x48u) + 0x68u);
                    m_st64(m, sp_va + 0x40u, m_ld64(m, xf + 0x278u));
                    m_st32(m, sp_va + 0x48u, m_ld32(m, xf + 0x280u));
                    float s11_x = m_ldf32(m, x22_pos);
                    uint32_t w24_y = m_ld32(m, x22_pos + 4u);
                    float s12_z = m_ldf32(m, x22_pos + 8u);
                    float dx = m_ldf32(m, sp_va + 0x40u) - s11_x;
                    float dz = m_ldf32(m, sp_va + 0x48u) - s12_z;
                    float d = t44_fsqrt_checked(c, (dx * dx) + (dz * dz), 0x01199054ull);
                    float rad = m_ldf32(m, x19 + 0x298u);
                    // b.hi => !(d <= rad)
                    if (d <= rad) {
                        if ((w23_act & 1u) != 0u) {
                            float cur_d = m_ldf32(m, x19 + 0x2c8u);
                            m_st32(m, x19 + 0x2b0u, m_ld32(m, x19 + 0x2bcu));
                            if (cur_d > 0.0f) {
                                m_st32(m, x19 + 0x2c8u, 0u);
                                m_stf32(m, x19 + 0x2ccu, s11_x);
                                m_st32(m, x19 + 0x2d0u, w24_y);
                                m_stf32(m, x19 + 0x2d4u, s12_z);
                            }
                        }
                        v_setf32_zero_hi(c, 0u, rad);
                        c->x[0] = (uint64_t)x21_net;
                        c->x[1] = (uint64_t)(sp_va + 0x40u);
                        t44_call(c, 0x014de150ull, 0x01199018ull);
                        if ((c->x[0] & 1ull) != 0ull) {
                            float cur_d = m_ldf32(m, x19 + 0x2c8u);
                            m_st32(m, x19 + 0x2b0u, m_ld32(m, x19 + 0x2bcu));
                            if (cur_d > 0.0f) {
                                m_st32(m, x19 + 0x2c8u, 0u);
                                m_stf32(m, x19 + 0x2ccu, s11_x);
                                m_st32(m, x19 + 0x2d0u, w24_y);
                                m_stf32(m, x19 + 0x2d4u, s12_z);
                            }
                        }
                    }
                    if (m_ldf32(m, x19 + 0x2c8u) > d) {
                        m_stf32(m, x19 + 0x2c8u, d);
                        m_stf32(m, x19 + 0x2ccu, s11_x);
                        m_st32(m, x19 + 0x2d0u, w24_y);
                        m_stf32(m, x19 + 0x2d4u, s12_z);
                    }

                    c->x[0] = (uint64_t)sp_va;
                    t44_call_ext(c, hle_game_01e669b0, 0x01e669b0ull, 0x01199088ull);
                    uint64_t pl = c->x[0];
                    v_setf32_zero_hi(c, 0u, d);
                    c->x[0] = (uint64_t)x19;
                    c->x[1] = (uint64_t)(sp_va + 0x58u);
                    c->x[2] = pl;
                    t44_call(c, m_ld64(m, m_ldp32(m, x19) + 0xf8u), 0x011990a4ull);
                }

                c->x[0] = m_ld64(m, x26_fld);
                c->x[1] = 0ull;
                t44_call_ext(c, hle_game_01565070, 0x01565070ull, 0x011990b0ull);
                uint32_t fld = (uint32_t)c->x[0];
                if (fld == 0u) {
                    m_st8(m, x19 + 0x293u, 1u);
                } else {
                    m_st64(m, sp_va + 0x40u, m_ld64(m, x27_z));
                    m_st32(m, sp_va + 0x48u, m_ld32(m, x27_z + 8u));
                    m_st64(m, sp_va + 0x30u, m_ld64(m, x27_z));
                    m_st32(m, sp_va + 0x38u, m_ld32(m, x27_z + 8u));
                    c->x[0] = (uint64_t)fld;
                    c->x[1] = (uint64_t)(sp_va + 0x40u);
                    t44_call(c, 0x014db0a0ull, 0x011990e0ull);
                    c->x[0] = (uint64_t)fld;
                    c->x[1] = (uint64_t)(sp_va + 0x30u);
                    t44_call(c, 0x014db0b0ull, 0x011990ecull);

                    uint32_t xf = m_ldp32(m, m_ldp32(m, x19 + 0x48u) + 0x68u);
                    float x0 = m_ldf32(m, sp_va + 0x40u), x1 = m_ldf32(m, sp_va + 0x30u);
                    float z0 = m_ldf32(m, sp_va + 0x48u), z1 = m_ldf32(m, sp_va + 0x38u);
                    float px = m_ldf32(m, xf + 0x278u);
                    float pz = m_ldf32(m, xf + 0x280u);
                    float xmin = (x0 < x1) ? x0 : x1;
                    float xmax = (x0 < x1) ? x1 : x0;
                    float zmin = (z0 < z1) ? z0 : z1;
                    float zmax = (z0 < z1) ? z1 : z0;
                    if (!(xmin <= px) || !(px <= xmax) || !(zmin <= pz) || !(pz <= zmax)) {
                        m_st8(m, x19 + 0x293u, 1u);
                    }
                }
            }

            c->x[0] = (uint64_t)sp_va;
            t44_call_ext(c, hle_game_01e66810, 0x01e66810ull, 0x01199154ull);
            c->x[0] = (uint64_t)sp_va;
            c->x[1] = (uint64_t)(sp_va + 0x10u);
            t44_call_ext(c, hle_game_01e66950, 0x01e66950ull, 0x01199160ull);
        } while ((c->x[0] & 1ull) != 0ull);
    }

    if ((w25_hit & 1u) == 0u) {
        float v = m_ldf32(m, x19 + 0x2b0u) + u32_to_f32(0xbecccccdU);
        m_stf32(m, x19 + 0x2b0u, arm_fmax_f32(v, 0.0f));
    }

    if (m_ld8(m, x19 + 0x295u) != 0u) {
        uint32_t xf = m_ldp32(m, m_ldp32(m, x19 + 0x48u) + 0x68u);
        c->x[0] = (uint64_t)(xf + 0x278u);
        t44_call(c, 0x025bb7b0ull, 0x0119919cull);
        if ((c->x[0] & 1ull) != 0ull) {
            float f_lim = (float)(int32_t)m_ld32(m, x19 + 0x288u);
            float f_2c0 = m_ldf32(m, x19 + 0x2c0u);
            if (f_2c0 < f_lim) {
                c->x[0] = (uint64_t)(x19 + 0x278u);
                c->x[1] = 0ull;
                c->x[2] = 0ull;
                c->x[3] = (uint64_t)(uint32_t)arm_fcvtzs_i32(f_2c0);
                t44_call(c, 0x0266a3c0ull, 0x011991c8ull);
            } else {
                m_st32(m, x19 + 0x280u, m_ld32(m, x19 + 0x284u));
            }
            m_st8(m, x19 + 0x291u, 1u);
        }
    }

    m_st8(m, x19 + 0x292u, 1u);
    {
        uint32_t pos_va = m_ldp32(m, m_ldp32(m, x19 + 0x48u) + 0x68u) + 0x278u;
        int scared = 0;
        v_setf32_zero_hi(c, 0u, m_ldf32(m, x19 + 0x298u));
        c->x[0] = (uint64_t)m_ldp32(m, 0x042d6cd0u);
        c->x[1] = (uint64_t)pos_va;
        t44_call(c, 0x014de150ull, 0x01199204ull);
        if ((c->x[0] & 1ull) != 0ull) {
            scared = 1;
        } else {
            v_setf32_zero_hi(c, 0u, m_ldf32(m, x19 + 0x298u));
            c->x[0] = (uint64_t)m_ldp32(m, 0x042d7430u);
            c->x[1] = (uint64_t)pos_va;
            t44_call(c, 0x014de150ull, 0x0119921cull);
            if ((c->x[0] & 1ull) != 0ull) {
                scared = 1;
            } else {
                v_setf32_zero_hi(c, 0u, m_ldf32(m, x19 + 0x298u));
                c->x[0] = (uint64_t)m_ldp32(m, 0x042d7438u);
                c->x[1] = (uint64_t)pos_va;
                t44_call(c, 0x014de150ull, 0x01199234ull);
                if ((c->x[0] & 1ull) != 0ull) scared = 1;
            }
        }
        if (scared) m_st32(m, x19 + 0x2b0u, m_ld32(m, x19 + 0x2bcu));
    }

    float f58 = m_ldf32(m, sp_va + 0x58u);
    if (f58 == f58) {
        v_setf32_zero_hi(c, 0u, f58);
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(x19 + 0x278u);
        t44_call(c, m_ld64(m, m_ldp32(m, x19) + 0x100u), 0x01199260ull);
    }

    {
        uint32_t vtbl = m_ldp32(m, x19 + 0x278u);
        uint64_t fn = m_ld64(m, vtbl + ((m_ld8(m, x19 + 0x28cu) != 0u) ? 8u : 0u));
        c->x[0] = (uint64_t)(x19 + 0x278u);
        t44_call(c, fn, 0x01199280ull);
        uint32_t cur_t = (uint32_t)c->x[0];
        m_st32(m, x19 + 0x280u, cur_t);
        if (cur_t == m_ld32(m, x19 + 0x288u)) {
            m_st8(m, x19 + 0x293u, 1u);
        }
    }

    c->sp = saved_sp;
}

// G4.4: 0x026598a0 (381i): SoundManager::updateGlobalParams
ACNH_HOT void hle_game_026598a0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x70ull);
    c->sp = (uint64_t)sp_va;

    uint32_t x20 = m_ldp32(m, m_ldp32(m, 0x042d3c98u));
    uint32_t x19 = m_ldp32(m, m_ldp32(m, 0x042d0f60u));

    c->x[0] = (uint64_t)(sp_va + 0x18u);
    t44_call(c, 0x011fb9a0ull, 0x026598e0ull);

    uint32_t clk = m_ldp32(m, m_ldp32(m, 0x042d1cd0u));
    if (clk != 0u) {
        c->x[0] = (uint64_t)clk;
        t44_call(c, 0x011fcac0ull, 0x026598f4ull);
        uint64_t dt = c->x[0];
        m_st64(m, sp_va + 0x18u, dt);
        if ((int8_t)m_ld8(m, x21 + 0xau) < 0) m_st8(m, x21 + 0xau, (uint8_t)(dt >> 32));
        if ((int8_t)m_ld8(m, x21 + 0xbu) < 0) m_st8(m, x21 + 0xbu, (uint8_t)(dt >> 40));
        if ((int8_t)m_ld8(m, x21 + 0xcu) < 0) m_st8(m, x21 + 0xcu, (uint8_t)(dt >> 48));

        c->x[0] = (uint64_t)x20; c->x[1] = 0ull; c->x[2] = (uint64_t)(uint32_t)(int32_t)(int8_t)(dt >> 16);
        t44_call(c, 0x02c50080ull, 0x02659924ull);
        c->x[0] = (uint64_t)x20; c->x[1] = 1ull; c->x[2] = (uint64_t)(uint32_t)(int32_t)(int8_t)m_ld8(m, sp_va + 0x1bu);
        t44_call(c, 0x02c50080ull, 0x02659934ull);
        c->x[0] = (uint64_t)x20; c->x[1] = 2ull; c->x[2] = (uint64_t)(uint32_t)(int32_t)(int8_t)m_ld8(m, sp_va + 0x1cu);
        t44_call(c, 0x02c50080ull, 0x02659944ull);
        c->x[0] = (uint64_t)x20; c->x[1] = 3ull; c->x[2] = (uint64_t)(uint32_t)(int32_t)(int8_t)m_ld8(m, sp_va + 0x1du);
        t44_call(c, 0x02c50080ull, 0x02659954ull);
        c->x[0] = (uint64_t)x20; c->x[1] = 4ull; c->x[2] = (uint64_t)(uint32_t)(int32_t)(int8_t)m_ld8(m, sp_va + 0x1eu);
        t44_call(c, 0x02c50080ull, 0x02659964ull);

        c->x[0] = (uint64_t)x20; c->x[1] = 5ull; c->x[2] = (m_ld8(m, x21 + 0xau) != m_ld8(m, sp_va + 0x1cu)) ? 1ull : 0ull;
        t44_call(c, 0x02c50080ull, 0x02659980ull);
        c->x[0] = (uint64_t)x20; c->x[1] = 6ull; c->x[2] = (m_ld8(m, x21 + 0xbu) != m_ld8(m, sp_va + 0x1du)) ? 1ull : 0ull;
        t44_call(c, 0x02c50080ull, 0x0265999cull);
        c->x[0] = (uint64_t)x20; c->x[1] = 7ull; c->x[2] = (m_ld8(m, x21 + 0xcu) != m_ld8(m, sp_va + 0x1eu)) ? 1ull : 0ull;
        t44_call(c, 0x02c50080ull, 0x026599b8ull);

        c->x[0] = (uint64_t)x19; c->x[1] = 0ull; c->x[2] = (uint64_t)(uint32_t)(int32_t)(int8_t)m_ld8(m, sp_va + 0x1au);
        t44_call(c, 0x02c50080ull, 0x026599c8ull);
        c->x[0] = (uint64_t)x19; c->x[1] = 1ull; c->x[2] = (uint64_t)(uint32_t)(int32_t)(int8_t)m_ld8(m, sp_va + 0x1bu);
        t44_call(c, 0x02c50080ull, 0x026599d8ull);

        float fh = (float)(int32_t)(int8_t)m_ld8(m, sp_va + 0x1cu);
        float fm = (float)(int32_t)(int8_t)m_ld8(m, sp_va + 0x1du);
        float fs = (float)(int32_t)(int8_t)m_ld8(m, sp_va + 0x1eu);
        float ft = ((fm / 100.0f) + fh) + (fs / 10000.0f);
        v_setf32_zero_hi(c, 0u, ft);
        c->x[0] = (uint64_t)x19; c->x[1] = 0x17ull;
        t44_call(c, 0x02c50100ull, 0x02659a1cull);

        m_st8(m, x21 + 0xau, m_ld8(m, sp_va + 0x1cu));
        m_st8(m, x21 + 0xbu, m_ld8(m, sp_va + 0x1du));
        m_st8(m, x21 + 0xcu, m_ld8(m, sp_va + 0x1eu));
    }

    uint32_t env = m_ldp32(m, m_ldp32(m, 0x042d0780u));
    if (env != 0u) {
        uint32_t x22 = m_ldp32(m, env + 0x70u);
        if (x22 != 0u) {
            c->x[0] = (uint64_t)x22;
            t44_call(c, 0x0177b4c0ull, 0x02659a54ull);
            int32_t v100 = arm_fcvtzs_i32(v_get_f32(c, 0u) * 100.0f);
            int64_t mul  = (int64_t)v100 * (int64_t)(int32_t)0x51eb851fu;
            int32_t q    = (int32_t)(mul >> 37) + (int32_t)((uint64_t)mul >> 63);
            int32_t r    = v100 - q * 100;
            float   t_f  = ((float)(r * 60) / 10000.0f) + (float)q;
            v_setf32_zero_hi(c, 0u, t_f);
            c->x[0] = (uint64_t)x19; c->x[1] = 2ull;
            t44_call(c, 0x02c50100ull, 0x02659ab0ull);

            c->x[0] = (uint64_t)x22;
            t44_call(c, 0x0177b670ull, 0x02659ab8ull);
            uint32_t f_u = v_get_u32(c, 0u);
            v_set_u32_zero_hi(c, 0u, f_u);
            c->x[0] = (uint64_t)x20; c->x[1] = 0x14ull;
            t44_call(c, 0x02c50100ull, 0x02659accull);
            v_set_u32_zero_hi(c, 0u, f_u);
            c->x[0] = (uint64_t)x19; c->x[1] = 0x14ull;
            t44_call(c, 0x02c50100ull, 0x02659adcull);

            c->x[0] = (uint64_t)x19; c->x[1] = 0x15ull; c->x[2] = (uint64_t)m_ld8(m, x22 + 0xc8u);
            t44_call(c, 0x02c50080ull, 0x02659af4ull);
        }
    }

    t44_call(c, 0x020704e0ull, 0x02659af8ull);
    int32_t rm = (c->x[0] != 0ull) ? (int32_t)m_ld32(m, (uint32_t)c->x[0]) : 0;
    c->x[0] = (uint64_t)x20; c->x[1] = 0x16ull; c->x[2] = (uint64_t)(uint32_t)rm;
    t44_call(c, 0x02c50080ull, 0x02659b18ull);

    uint32_t sh  = (rm > 0x1f) ? (uint32_t)(rm - 0x20) : (uint32_t)rm;
    uint32_t msk = (rm > 0x1f) ? 0x1fu : 0xfffffff8u;
    uint32_t is_in = (((1u << (sh & 31u)) & msk) != 0u) ? 1u : 0u;
    c->x[0] = (uint64_t)x20; c->x[1] = 0x15ull; c->x[2] = (uint64_t)is_in;
    t44_call(c, 0x02c50080ull, 0x02659b64ull);

    uint32_t wthr = m_ldp32(m, m_ldp32(m, 0x042d1a38u));
    if (wthr != 0u) {
        c->x[0] = (uint64_t)wthr; c->x[1] = (uint64_t)(sp_va + 0x18u);
        t44_call(c, 0x01203e40ull, 0x02659b80ull);
        uint32_t p8 = (uint32_t)c->x[0];

        c->x[0] = (uint64_t)x21; c->x[1] = (uint64_t)wthr;
        t44_call(c, 0x02659ea0ull, 0x02659b90ull);
        uint32_t p9_u = v_get_u32(c, 0u);
        uint32_t p10  = m_ld32(m, wthr + 0x65350u);

        c->x[0] = (uint64_t)wthr; c->x[1] = (uint64_t)(sp_va + 0x18u);
        t44_call(c, 0x01203570ull, 0x02659bacull);
        uint32_t p11 = (uint32_t)c->x[0];

        c->x[0] = (uint64_t)wthr;
        t44_call(c, 0x01203c40ull, 0x02659bb8ull);
        uint32_t p12 = (uint32_t)(c->x[0] & 1ull);
        uint32_t p14_u = m_ld32(m, wthr + 0x65354u);
        uint32_t hemi  = m_ld32(m, wthr + 0x651fcu);
        if (hemi >= 2u) hemi = 0u;

        c->x[0] = (uint64_t)x20; c->x[1] = 8ull; c->x[2] = (uint64_t)p8;
        t44_call(c, 0x02c50080ull, 0x02659bf4ull);
        c->x[0] = (uint64_t)x19; c->x[1] = 8ull; c->x[2] = (uint64_t)p8;
        t44_call(c, 0x02c50080ull, 0x02659c04ull);

        v_set_u32_zero_hi(c, 0u, p9_u);
        c->x[0] = (uint64_t)x20; c->x[1] = 9ull;
        t44_call(c, 0x02c50100ull, 0x02659c18ull);
        v_set_u32_zero_hi(c, 0u, p9_u);
        c->x[0] = (uint64_t)x19; c->x[1] = 9ull;
        t44_call(c, 0x02c50100ull, 0x02659c28ull);

        c->x[0] = (uint64_t)x20; c->x[1] = 0xaull; c->x[2] = (uint64_t)p10;
        t44_call(c, 0x02c50080ull, 0x02659c3cull);
        c->x[0] = (uint64_t)x19; c->x[1] = 0xaull; c->x[2] = (uint64_t)p10;
        t44_call(c, 0x02c50080ull, 0x02659c4cull);

        c->x[0] = (uint64_t)x20; c->x[1] = 0xbull; c->x[2] = (uint64_t)p11;
        t44_call(c, 0x02c50080ull, 0x02659c60ull);
        c->x[0] = (uint64_t)x19; c->x[1] = 0xbull; c->x[2] = (uint64_t)p11;
        t44_call(c, 0x02c50080ull, 0x02659c70ull);

        c->x[0] = (uint64_t)x20; c->x[1] = 0xcull; c->x[2] = (uint64_t)p12;
        t44_call(c, 0x02c50080ull, 0x02659c80ull);
        c->x[0] = (uint64_t)x19; c->x[1] = 0xcull; c->x[2] = (uint64_t)p12;
        t44_call(c, 0x02c50080ull, 0x02659c90ull);

        uint32_t p13 = 0u;
        if (hemi == 0u) {
            p13 = (((int8_t)m_ld8(m, sp_va + 0x1au) > 10) ? 1u : 0u) | ((p12 == 1u) ? 1u : 0u);
        } else if (hemi == 1u) {
            p13 = ((((uint32_t)m_ld8(m, sp_va + 0x1au) - 5u) < 2u) ? 1u : 0u) | ((p12 == 1u) ? 1u : 0u);
        }
        c->x[0] = (uint64_t)x20; c->x[1] = 0xdull; c->x[2] = (uint64_t)p13;
        t44_call(c, 0x02c50080ull, 0x02659d1cull);
        c->x[0] = (uint64_t)x19; c->x[1] = 0xdull; c->x[2] = (uint64_t)p13;
        t44_call(c, 0x02c50080ull, 0x02659d2cull);

        m_st8(m, x21 + 9u, (p13 == 1u) ? 1u : 0u);
        v_set_u32_zero_hi(c, 0u, p14_u);
        c->x[0] = (uint64_t)x20; c->x[1] = 0xeull;
        t44_call(c, 0x02c50100ull, 0x02659d4cull);
        v_set_u32_zero_hi(c, 0u, p14_u);
        c->x[0] = (uint64_t)x19; c->x[1] = 0xeull;
        t44_call(c, 0x02c50100ull, 0x02659d5cull);
    }

    uint32_t x23_g = m_ldp32(m, 0x042d0e18u);
    uint32_t wnd_mgr = m_ldp32(m, x23_g);
    if (wnd_mgr != 0u) {
        uint32_t wnd = wnd_mgr + 0x1a7d90u;
        float s9_off = m_ldf32(m, wnd_mgr + 0x1a7da8u);

        c->x[0] = (uint64_t)wnd; t44_call(c, 0x02045210ull, 0x02659d8cull);
        v_setf32_zero_hi(c, 0u, s9_off + v_get_f32(c, 0u));
        c->x[0] = (uint64_t)x20; c->x[1] = 0xfull; t44_call(c, 0x02c50100ull, 0x02659d9cull);
        c->x[0] = (uint64_t)wnd; t44_call(c, 0x02045210ull, 0x02659da4ull);
        c->x[0] = (uint64_t)x19; c->x[1] = 0xfull; t44_call(c, 0x02c50100ull, 0x02659db0ull);

        c->x[0] = (uint64_t)wnd; t44_call(c, 0x02045230ull, 0x02659db8ull);
        c->x[0] = (uint64_t)x20; c->x[1] = 0x10ull; t44_call(c, 0x02c50100ull, 0x02659dc4ull);
        c->x[0] = (uint64_t)wnd; t44_call(c, 0x02045230ull, 0x02659dccull);
        c->x[0] = (uint64_t)x19; c->x[1] = 0x10ull; t44_call(c, 0x02c50100ull, 0x02659dd8ull);

        c->x[0] = (uint64_t)wnd; t44_call(c, 0x02045220ull, 0x02659de0ull);
        float wv = v_get_f32(c, 0u);
        float aw = (wv < 0.0f) ? arm_fneg_f32(wv) : wv;
        v_setf32_zero_hi(c, 0u, s9_off + aw);
        c->x[0] = (uint64_t)x20; c->x[1] = 0x11ull; t44_call(c, 0x02c50100ull, 0x02659e00ull);
        v_setf32_zero_hi(c, 0u, aw);
        c->x[0] = (uint64_t)x19; c->x[1] = 0x11ull; t44_call(c, 0x02c50100ull, 0x02659e10ull);

        c->x[0] = (uint64_t)wnd; t44_call(c, 0x02045240ull, 0x02659e18ull);
        float w4 = v_get_f32(c, 0u);
        v_setf32_zero_hi(c, 0u, s9_off + w4);
        c->x[0] = (uint64_t)x20; c->x[1] = 0x12ull; t44_call(c, 0x02c50100ull, 0x02659e30ull);
        v_setf32_zero_hi(c, 0u, w4);
        c->x[0] = (uint64_t)x19; c->x[1] = 0x12ull; t44_call(c, 0x02c50100ull, 0x02659e40ull);

        uint32_t wnd_mgr2 = m_ldp32(m, x23_g);
        if (wnd_mgr2 != 0u) {
            uint32_t u19 = m_ld32(m, wnd_mgr2 + 0x156610u);
            v_set_u32_zero_hi(c, 0u, u19);
            c->x[0] = (uint64_t)x20; c->x[1] = 0x13ull; t44_call(c, 0x02c50100ull, 0x02659e68ull);
            v_set_u32_zero_hi(c, 0u, u19);
            c->x[0] = (uint64_t)x19; c->x[1] = 0x13ull; t44_call(c, 0x02c50100ull, 0x02659e78ull);
        }
    }

    c->sp = saved_sp;
}

// Helper for 0x0265c4b0: exact bounded C-string equality matching SafeString::isEqual
static uint32_t t44_safestr_eq(const uint8_t *m, uint32_t a, uint32_t b, uint8_t nul) {
    if (a == b) return 1u;
    for (uint32_t i = 0u; i < 0x80001u; ++i) {
        uint8_t ca = m_ld8(m, a + i);
        uint8_t cb = m_ld8(m, b + i);
        if (ca != cb) return 0u;
        if (ca == nul) return 1u;
    }
    return 0u;
}

// Helper for 0x0265c4b0: lookup room sound-bus index in lazy table 0x04312c70 / 0x04312c78
static uint32_t t44_find_bus_idx_0265c4b0(
    Cpu *c, uint32_t target_val, uint64_t lr_ga, uint64_t lr_init, uint64_t lr_gr) {
    uint8_t *m = c->mem;
    uint32_t g_c70 = m_ldp32(m, 0x04312c70u);
    if ((t44_ldarb(m, g_c70) & 1u) == 0u) {
        c->x[0] = (uint64_t)g_c70;
        t44_call(c, 0x0320e3e0ull, lr_ga);
        if ((uint32_t)c->x[0] != 0u) {
            c->x[0] = (uint64_t)m_ldp32(m, 0x04312c78u);
            t44_call(c, 0x02626aa0ull, lr_init);
            c->x[0] = (uint64_t)m_ldp32(m, 0x04312c70u);
            t44_call(c, 0x0320e3f0ull, lr_gr);
        }
    }
    uint32_t tbl = m_ldp32(m, 0x04312c78u);
    int32_t cnt = (int32_t)m_ld32(m, tbl);
    if (cnt >= 1) {
        uint32_t arr = m_ldp32(m, tbl + 8u);
        for (int32_t i = 0; i < cnt; ++i) {
            if (m_ld32(m, arr + (uint32_t)i * 4u) == target_val) {
                return (i != -1) ? (uint32_t)i : 0u;
            }
        }
    }
    return 0u;
}

// G4.5: 0x0265c4b0 (447i): SoundXLink::updateHandleParams
ACNH_HOT void hle_game_0265c4b0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x22 = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0xd0ull);
    c->sp = (uint64_t)sp_va;

    uint32_t x21 = m_ldp32(m, x22 + 0u);
    if (x21 == 0u) { c->sp = saved_sp; return; }
    uint32_t x19 = m_ldp32(m, x22 + 8u);
    if (x19 == 0u) { c->sp = saved_sp; return; }

    c->x[0] = (uint64_t)x19;
    t44_call(c, 0x02b846e0ull, 0x0265c4f8ull);
    uint32_t x23 = (uint32_t)c->x[0];
    if (x23 == 0u) { c->sp = saved_sp; return; }

    uint32_t x25 = m_ldp32(m, x22 + 0x10u);
    if (x25 == 0u) { c->sp = saved_sp; return; }
    uint32_t x24_p = m_ldp32(m, x22 + 0x20u);

    uint64_t str_key;
    {
        uint64_t w8  = (uint64_t)m_ld32(m, x25);
        uint64_t x9  = m_ld64(m, m_ldp32(m, 0x04300218u));
        uint64_t x10 = m_ld64(m, m_ldp32(m, 0x04300220u)) | w8;
        str_key = (x9 > w8) ? (x10 + 0x100000000ull) : x10;
    }

    c->x[0] = (uint64_t)x21;
    t44_call(c, 0x02c45980ull, 0x0265c548ull);
    uint32_t x26 = (uint32_t)c->x[0];

    float s9_v = 1.0f, s8_v = 1.0f;
    int32_t idx24 = (int32_t)m_ld32(m, x20 + 0x24u);
    if (idx24 >= 0) {
        c->x[0] = (uint64_t)x26;
        c->x[1] = (uint64_t)(uint32_t)idx24;
        c->x[2] = (uint64_t)x25;
        c->x[3] = (uint64_t)x21;
        t44_call(c, 0x02c4cf60ull, 0x0265c56cull);
        s9_v = v_get_f32(c, 0u);
    }
    int32_t idx28 = (int32_t)m_ld32(m, x20 + 0x28u);
    if (idx28 >= 0) {
        c->x[0] = (uint64_t)x26;
        c->x[1] = (uint64_t)(uint32_t)idx28;
        c->x[2] = (uint64_t)x25;
        c->x[3] = (uint64_t)x21;
        t44_call(c, 0x02c4cf60ull, 0x0265c588ull);
        s8_v = v_get_f32(c, 0u);
    }

    uint32_t w24;
    if (x24_p != 0u && m_ld8(m, x24_p + 0xe1u) != 0u) {
        w24 = 1u;
    } else {
        c->x[0] = (uint64_t)x26;
        c->x[1] = (uint64_t)x25;
        t44_call(c, 0x02c41f00ull, 0x0265c5b4ull);
        w24 = (uint32_t)c->x[0];
    }

    float s10_v = 1.0f;
    int32_t idx2c = (int32_t)m_ld32(m, x20 + 0x2cu);
    int do_ring_search = 0;
    if (idx2c < 0) {
        do_ring_search = 1;
    } else {
        uint64_t ss_vtbl = m_ld64(m, 0x042d0668u) + 0x10ull;
        uint32_t empty_s = m_ldp32(m, 0x042d0660u);
        m_st64(m, sp_va + 0x40u, ss_vtbl);
        m_st64(m, sp_va + 0x48u, (uint64_t)empty_s);
        uint32_t r30 = m_ldp32(m, x21 + 0x30u);
        uint32_t s_ptr = empty_s;
        if (r30 != 0u) {
            m_st64(m, sp_va + 0x30u, ss_vtbl);
            m_st64(m, sp_va + 0x38u, m_ld64(m, r30 + 0x10u));
            c->x[0] = (uint64_t)(sp_va + 0x40u);
            c->x[1] = (uint64_t)(sp_va + 0x30u);
            t44_call(c, 0x029904f0ull, 0x0265c5f4ull);
            s_ptr = m_ldp32(m, sp_va + 0x48u);
        }
        uint8_t nul = m_ld8(m, empty_s);
        uint32_t is_ui = 1u;
        if (nul != 0x55u) {
            uint8_t want = 0x55u; // 'U'
            uint32_t p_pat = 0x039bd9a0u; // "I_"
            uint32_t p_cur = s_ptr;
            for (;;) {
                if (m_ld8(m, p_cur) != want) { is_ui = 0u; break; }
                want = m_ld8(m, p_pat++);
                p_cur += 1u;
                if (want == nul) { is_ui = 1u; break; }
            }
        }
        m_st64(m, sp_va + 0x30u, m_ld64(m, 0x042d0668u) + 0x10ull);
        m_st64(m, sp_va + 0x38u, 0x039713e9ull);
        c->x[0] = (uint64_t)(sp_va + 0x40u);
        t44_call(c, m_ld64(m, m_ldp32(m, sp_va + 0x40u) + 0x18u), 0x0265c680ull);
        c->x[0] = (uint64_t)(sp_va + 0x40u);
        t44_call(c, m_ld64(m, m_ldp32(m, sp_va + 0x40u) + 0x18u), 0x0265c690ull);
        uint32_t p48_a = m_ldp32(m, sp_va + 0x48u);
        c->x[0] = (uint64_t)(sp_va + 0x30u);
        t44_call(c, m_ld64(m, m_ldp32(m, sp_va + 0x30u) + 0x18u), 0x0265c6a4ull);
        uint32_t p38 = m_ldp32(m, sp_va + 0x38u);
        uint32_t is_melody = (p48_a == p38) ? 1u : t44_safestr_eq(m, m_ldp32(m, sp_va + 0x48u), p38, nul);

        c->x[0] = (uint64_t)x26;
        c->x[1] = (uint64_t)m_ld32(m, x20 + 0x2cu);
        c->x[2] = (uint64_t)x25;
        t44_call(c, 0x02c4cc20ull, 0x0265c744ull);
        if ((is_ui & (uint32_t)c->x[0]) == 1u) {
            if (is_melody == 0u) {
                do_ring_search = 1;
            } else {
                m_st32(m, sp_va + 0x40u, 0u);
                m_st32(m, sp_va + 0x30u, 0u);
                m_st64(m, sp_va + 0x20u, m_ld64(m, 0x042d0668u) + 0x10ull);
                m_st64(m, sp_va + 0x28u, str_key);
                c->x[1] = (uint64_t)(sp_va + 0x40u);
                c->x[2] = (uint64_t)(sp_va + 0x30u);
                c->x[3] = (uint64_t)(sp_va + 0x20u);
                t44_call(c, 0x0265c330ull, 0x0265c784ull);
                v_setf32_zero_hi(c, 0u, m_ldf32(m, sp_va + 0x40u));
                c->x[0] = (uint64_t)x19;
                t44_call(c, 0x02b84380ull, 0x0265c790ull);
                s10_v = m_ldf32(m, sp_va + 0x30u);
            }
        }
    }

    if (do_ring_search) {
        int32_t idx = (int32_t)m_ld32(m, x20 + 0x48u) - 1;
        while (idx != -1) {
            int32_t cap  = (int32_t)m_ld32(m, x20 + 0x40u);
            int32_t head = (int32_t)m_ld32(m, x20 + 0x44u);
            uint32_t buf = m_ldp32(m, x20 + 0x38u);
            int32_t pos  = idx + head - ((idx + head < cap) ? 0 : cap);
            uint32_t ep  = (uint32_t)((int64_t)buf + (int64_t)pos * 16);
            if (m_ld64(m, ep) == (uint64_t)x23) {
                s10_v = m_ldf32(m, ep + 8u);
                break;
            }
            idx -= 1;
        }
    }

    if ((w24 & 1u) != 0u) {
        c->x[0] = (uint64_t)x19;
        c->x[1] = 0ull;
        t44_call(c, 0x02b843b0ull, 0x0265c808ull);
    }

    uint32_t bus_idx = 0u;
    int use_48 = 0;
    c->x[0] = (uint64_t)x19;
    t44_call(c, 0x02b84620ull, 0x0265c810ull);
    if (c->x[0] != 0ull) {
        c->x[0] = (uint64_t)x19;
        t44_call(c, 0x02b84620ull, 0x0265c81cull);
        uint32_t k2c = m_ld32(m, m_ldp32(m, (uint32_t)c->x[0] + 0x138u) + 0x2cu);
        if ((w24 & 1u) == 0u && k2c == 0x47u) {
            t44_call(c, 0x020705a0ull, 0x0265c838ull);
            if ((c->x[0] & 1ull) != 0ull) use_48 = 1;
        }
    }
    if (use_48) {
        bus_idx = t44_find_bus_idx_0265c4b0(c, 0x48u, 0x0265cb8cull, 0x0265cb9cull, 0x0265cba8ull);
    } else {
        bus_idx = t44_find_bus_idx_0265c4b0(c, 0u, 0x0265cb60ull, 0x0265cb70ull, 0x0265cb7cull);
    }

    m_st32(m, x23 + 0x200u, bus_idx);
    v_setf32_zero_hi(c, 0u, (s9_v * s8_v) * s10_v);
    c->x[0] = (uint64_t)x19;
    t44_call(c, 0x02b841d0ull, 0x0265c8e8ull);

    if ((w24 & 1u) == 0u && m_ld8(m, x23 + 0x1a4u) != 0u) {
        m_st64(m, sp_va + 0x58u, 0ull);
        m_st8(m, sp_va + 0x1cu, 0u);
        c->x[0] = (uint64_t)x20;
        c->x[1] = (uint64_t)(sp_va + 0x5cu);
        c->x[2] = (uint64_t)(sp_va + 0x58u);
        c->x[3] = (uint64_t)(sp_va + 0x1cu);
        c->x[4] = (uint64_t)x23;
        c->x[5] = (uint64_t)x21;
        c->x[6] = m_ld64(m, x22 + 0x20u);
        t44_call(c, 0x0265cbb0ull, 0x0265c91cull);
        if ((c->x[0] & 1ull) != 0ull) {
            uint64_t ss_v = m_ld64(m, 0x042d0668u) + 0x10ull;
            v_setf32_zero_hi(c, 0u, m_ldf32(m, sp_va + 0x5cu));
            m_st64(m, sp_va + 0x40u, ss_v);
            m_st64(m, sp_va + 0x48u, 0x0392b82aull);
            c->x[0] = (uint64_t)x19; c->x[1] = (uint64_t)(sp_va + 0x40u);
            t44_call(c, 0x02b84230ull, 0x0265c948ull);

            float f_far = m_ldf32(m, sp_va + 0x58u);
            v_setf32_zero_hi(c, 0u, f_far);
            m_st64(m, sp_va + 0x40u, ss_v);
            m_st64(m, sp_va + 0x48u, 0x0398a625ull);
            c->x[0] = (uint64_t)x19; c->x[1] = (uint64_t)(sp_va + 0x40u);
            t44_call(c, 0x02b84230ull, 0x0265c968ull);

            if (m_ld8(m, sp_va + 0x1cu) != 0u) {
                c->x[0] = (uint64_t)(sp_va + 0x30u);
                c->x[1] = m_ld64(m, x22 + 0x20u);
                c->x[2] = (uint64_t)x21;
                t44_call(c, 0x0265eb90ull, 0x0265c980ull);
                t44_call(c, 0x02b90c60ull, 0x0265c984ull);
                c->x[1] = 0ull;
                t44_call(c, 0x02bd6c10ull, 0x0265c98cull);
                if (c->x[0] == 0ull) { c->sp = saved_sp; return; }
                c->x[1] = (uint64_t)(sp_va + 0x40u);
                c->x[2] = (uint64_t)(sp_va + 0x30u);
                t44_call(c, 0x02bd60f0ull, 0x0265c99cull);
                v_setf32_zero_hi(c, 0u, m_ldf32(m, sp_va + 0x48u));
                v_setf32_zero_hi(c, 1u, m_ldf32(m, sp_va + 0x40u));
                t44_call_ext(c, hle_game_0101c520, 0x0101c520ull, 0x0265c9a8ull);
                uint32_t ang = (uint32_t)c->x[0] + 0x40000000u;
                v_setf32_zero_hi(c, 0u, 0.0f);
                c->x[0] = (uint64_t)(sp_va + 0x10u);
                c->x[1] = (uint64_t)ang;
                c->x[2] = 0ull;
                c->x[3] = 0ull;
                t44_call(c, 0x02b91000ull, 0x0265c9c4ull);
                v_setf32_zero_hi(c, 0u, m_ldf32(m, sp_va + 0x10u));
                v_setf32_zero_hi(c, 1u, f_far);
                c->x[0] = (uint64_t)m_ld8(m, x20 + 0x34u);
                t44_call(c, 0x02070af0ull, 0x0265c9d4ull);
            } else {
                v_setf32_zero_hi(c, 0u, 0.0f);
            }
            m_st64(m, sp_va + 0x40u, ss_v);
            m_st64(m, sp_va + 0x48u, 0x03970ee7ull);
            c->x[0] = (uint64_t)x19; c->x[1] = (uint64_t)(sp_va + 0x40u);
            t44_call(c, 0x02b84230ull, 0x0265ca04ull);
        }
    }

    c->x[0] = (uint64_t)x19;
    t44_call(c, 0x02b84620ull, 0x0265ca0cull);
    uint32_t snd = (uint32_t)c->x[0];
    if (snd != 0u) {
        uint32_t str_obj = snd + 8u;
        c->x[0] = (uint64_t)str_obj;
        t44_call(c, m_ld64(m, m_ldp32(m, str_obj) + 0x18u), 0x0265ca24ull);
        c->x[0] = (uint64_t)str_obj;
        t44_call(c, m_ld64(m, m_ldp32(m, str_obj) + 0x18u), 0x0265ca34ull);
        uint32_t s_name = m_ldp32(m, str_obj + 8u);
        uint8_t nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
        if (t44_safestr_eq(m, s_name, 0x0394c8f5u, nul) && m_ld8(m, x20 + 0x34u) != 0u) {
            uint64_t ss_v = m_ld64(m, 0x042d0668u) + 0x10ull;
            const uint64_t names[5] = { 0x03948639ull, 0x03970ee7ull, 0x0392b82aull, 0x0398a625ull, 0x039c821cull };
            const uint64_t lrs[5]   = { 0x0265cabcu,   0x0265cad8u,   0x0265caf4u,   0x0265cb10u,   0x0265cb2cu   };
            const float    vals[5]  = { 0.0f, 0.0f, 0.0f, 0.0f, 1.0f };
            for (uint32_t i = 0u; i < 5u; ++i) {
                v_setf32_zero_hi(c, 0u, vals[i]);
                m_st64(m, sp_va + 0x40u, ss_v);
                m_st64(m, sp_va + 0x48u, names[i]);
                c->x[0] = (uint64_t)x19;
                c->x[1] = (uint64_t)(sp_va + 0x40u);
                t44_call(c, 0x02b84230ull, lrs[i]);
            }
        }
    }

    c->sp = saved_sp;
}

// Helper for 0x02663040: format missing ".as" warning string into sp
static void t44_fmt_as_err_02663040(
    Cpu *c, uint32_t sp_va, uint32_t as_ctrl, uint8_t nul,
    uint64_t lr_780, uint64_t lr_820) {
    uint8_t *m = c->mem;
    m_st64(m, sp_va + 0u, m_ld64(m, 0x042d0670u) + 0x10ull);
    m_st64(m, sp_va + 8u, (uint64_t)(sp_va + 0x14u));
    m_st32(m, sp_va + 0x10u, 0x100u);
    c->x[0] = (uint64_t)sp_va;
    t44_call_ext(c, hle_game_02990780, 0x02990780ull, lr_780);
    m_st8(m, m_ldp32(m, sp_va + 8u), nul);
    m_st64(m, sp_va + 0u, m_ld64(m, 0x042d07a0u) + 0x10ull);
    uint32_t hdr = m_ldp32(m, m_ldp32(m, m_ldp32(m, as_ctrl + 0x50u) + 0x10u) + 8u);
    uint32_t nm  = (uint32_t)((int64_t)hdr + (int64_t)(int32_t)m_ld32(m, hdr + 0x24u) + (int64_t)(int32_t)m_ld32(m, hdr + 8u));
    c->x[0] = (uint64_t)sp_va;
    c->x[1] = 0x039b23d4ull;
    c->x[2] = (uint64_t)nm;
    t44_call(c, 0x02990820ull, lr_820);
}

// G4.6: 0x02663040 (255i): ASResource::getSlotAnimInfo
ACNH_HOT void hle_game_02663040(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    int32_t  w20 = (int32_t)(uint32_t)c->x[2];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x180ull);
    c->sp = (uint64_t)sp_va;

    if (x19 == 0u) { c->x[0] = 0ull; c->sp = saved_sp; return; }
    uint32_t p98 = m_ldp32(m, x21 + 0x98u);
    if (p98 == 0u) { c->x[0] = 0ull; c->sp = saved_sp; return; }
    uint32_t x26 = m_ldp32(m, p98 + 0x50u);
    if (x26 == 0u) { c->x[0] = 0ull; c->sp = saved_sp; return; }

    c->x[0] = (uint64_t)x21;
    c->x[1] = (uint64_t)(uint32_t)w20;
    t44_call(c, 0x026619a0ull, 0x0266308cull);
    uint32_t x22 = (uint32_t)c->x[0];
    if (x22 == 0u) { c->x[0] = 0ull; c->sp = saved_sp; return; }

    uint8_t nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
    int32_t w27 = -1;
    if (m_ld8(m, x22) != nul) {
        uint32_t x23 = m_ldp32(m, x21 + 0x70u);
        if (x23 == 0u) {
            w27 = 0;
        } else if (w20 < 0 || (int32_t)m_ld32(m, x23 + 0x18u) <= w20) {
            t44_fmt_as_err_02663040(c, sp_va, x23, nul, 0x0266312cull, 0x02663170ull);
            w27 = -1;
        } else {
            uint32_t arr = m_ldp32(m, x23 + 0x20u);
            uint32_t ent = (uint32_t)((int64_t)arr + (int64_t)w20 * 16);
            int32_t idx = (int16_t)m_ld16(m, m_ldp32(m, ent) + 0xb0u);
            w27 = (idx < 0) ? -1 : idx;
        }
    }

    {
        uint32_t arr80 = m_ldp32(m, x21 + 0x80u);
        uint32_t x23_s = (m_ld32(m, x21 + 0x78u) > (uint32_t)w20)
            ? (uint32_t)((int64_t)arr80 + (int64_t)w20 * 0xe8) : arr80;
        c->x[0] = (uint64_t)x23_s;
        t44_call(c, m_ld64(m, m_ldp32(m, x23_s) + 0x18u), 0x026631a8ull);
        m_st64(m, x19 + 0u, m_ld64(m, x23_s + 8u));
        m_st64(m, x19 + 8u, (uint64_t)x22);

        uint32_t arr80b = m_ldp32(m, x21 + 0x80u);
        uint32_t slot_p = (m_ld32(m, x21 + 0x78u) > (uint32_t)w20)
            ? (uint32_t)((int64_t)arr80b + (int64_t)w20 * 0xe8) : arr80b;
        m_st64(m, x19 + 0x18u, m_ld64(m, slot_p + 0xd0u));
    }

    int have_anim = 0;
    if (w27 >= 0) {
        uint32_t s50 = m_ldp32(m, m_ldp32(m, x21 + 0x98u) + 0x50u);
        uint32_t a40 = m_ldp32(m, s50 + 0x40u);
        uint32_t e40 = (m_ld32(m, s50 + 0x38u) > (uint32_t)w27)
            ? (uint32_t)((int64_t)a40 + (int64_t)w27 * 0xb8) : a40;
        uint32_t w9 = m_ld32(m, e40);
        if ((w9 >> 16) != 0xffffu && (w9 & 0xffffu) != 0xffffu) {
            int32_t ai = (int32_t)w9 >> 16;
            uint32_t a88 = m_ldp32(m, s50 + 0x88u);
            uint32_t e88 = (m_ld32(m, s50 + 0x80u) > (uint32_t)ai)
                ? (uint32_t)((int64_t)a88 + (int64_t)ai * 0x28) : a88;
            uint32_t anim_p = m_ldp32(m, m_ldp32(m, e88));
            if (anim_p != 0u) {
                have_anim = 1;
                m_st64(m, x19 + 0x20u, m_ld64(m, anim_p + 8u) + 2ull);

                uint32_t a40b = m_ldp32(m, x26 + 0x40u);
                uint32_t e40b = (m_ld32(m, x26 + 0x38u) > (uint32_t)w27)
                    ? (uint32_t)((int64_t)a40b + (int64_t)w27 * 0xb8) : a40b;
                m_st32(m, x19 + 0x28u, m_ld32(m, m_ldp32(m, e40b + 0x20u)));

                uint32_t a40c = m_ldp32(m, x26 + 0x40u);
                uint32_t e40c = (m_ld32(m, x26 + 0x38u) > (uint32_t)w27)
                    ? (uint32_t)((int64_t)a40c + (int64_t)w27 * 0xb8) : a40c;
                int32_t ai2 = (int32_t)m_ld32(m, e40c) >> 16;
                uint32_t a88b = m_ldp32(m, x26 + 0x88u);
                uint32_t e88b = (m_ld32(m, x26 + 0x80u) > (uint32_t)ai2)
                    ? (uint32_t)((int64_t)a88b + (int64_t)ai2 * 0x28) : a88b;
                m_st32(m, x19 + 0x2cu, m_ld32(m, m_ldp32(m, m_ldp32(m, e88b)) + 0x40u));

                uint32_t ctrl = m_ldp32(m, x21 + 0x70u);
                if (ctrl == 0u) {
                    m_st32(m, x19 + 0x30u, 0u);
                } else if (w20 < 0 || (int32_t)m_ld32(m, ctrl + 0x18u) <= w20) {
                    t44_fmt_as_err_02663040(c, sp_va, ctrl, nul, 0x02663398ull, 0x026633dcull);
                    m_stf32(m, x19 + 0x30u, -1.0f);
                } else {
                    uint32_t arr2 = m_ldp32(m, ctrl + 0x20u);
                    uint32_t ent2 = (uint32_t)((int64_t)arr2 + (int64_t)w20 * 16);
                    m_st32(m, x19 + 0x30u, m_ld32(m, m_ldp32(m, ent2) + 0xb4u));
                }

                uint32_t vec_p = m_ldp32(m, 0x042d06b0u);
                uint32_t ctrl2 = m_ldp32(m, x21 + 0x70u);
                if (ctrl2 != 0u) {
                    c->x[0] = (uint64_t)ctrl2;
                    c->x[1] = (uint64_t)(uint32_t)w20;
                    t44_call(c, 0x02f280c0ull, 0x02663408ull);
                    if ((c->x[0] & 1ull) != 0ull) {
                        c->x[0] = m_ld64(m, x21 + 0x70u);
                        c->x[1] = (uint64_t)(uint32_t)w20;
                        t44_call(c, 0x02f27e80ull, 0x02663418ull);
                        vec_p = (uint32_t)c->x[0];
                    }
                }
                m_st32(m, x19 + 0x34u, m_ld32(m, vec_p + 0u));
                m_st32(m, x19 + 0x38u, m_ld32(m, vec_p + 4u));
                m_st32(m, x19 + 0x3cu, m_ld32(m, vec_p + 8u));
            }
        }
    }

    if (!have_anim) {
        uint32_t s_p;
        if (w20 == 0 && m_ld8(m, x21 + 0xadu) != 0u) {
            s_p = m_ldp32(m, x21 + 0x80u) + 0xe0u;
        } else {
            uint32_t def_s = m_ldp32(m, 0x042d07a8u);
            c->x[0] = (uint64_t)def_s;
            t44_call(c, m_ld64(m, m_ldp32(m, def_s) + 0x18u), 0x02663304ull);
            s_p = def_s + 8u;
        }
        m_st64(m, x19 + 0x20u, m_ld64(m, s_p));
        m_st64(m, x19 + 0x28u, 0ull);
        uint32_t zv = m_ldp32(m, 0x042d06b0u);
        m_st32(m, x19 + 0x30u, 0u);
        m_st32(m, x19 + 0x34u, m_ld32(m, zv + 0u));
        m_st32(m, x19 + 0x38u, m_ld32(m, zv + 4u));
        m_st32(m, x19 + 0x3cu, m_ld32(m, zv + 8u));
    }

    {
        uint32_t arr80 = m_ldp32(m, x21 + 0x80u);
        uint32_t slot_p = (m_ld32(m, x21 + 0x78u) > (uint32_t)w20)
            ? (uint32_t)((int64_t)arr80 + (int64_t)w20 * 0xe8) : arr80;
        m_st32(m, x19 + 0x10u, m_ld32(m, slot_p + 0xc8u));
    }

    c->x[0] = 1ull;
    c->sp = saved_sp;
}

// G4.7: 0x010aab90 (67i): ActorHandle::checkSubState
ACNH_HOT void hle_game_010aab90(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x30ull);
    c->sp = (uint64_t)sp_va;

    c->x[0] = (uint64_t)(x19 + 4u);
    t44_call_ext(c, hle_game_01da4020, 0x01da4020ull, 0x010aabacull);
    uint32_t res = 0u;
    if ((c->x[0] & 1ull) != 0ull && m_ld32(m, x19 + 8u) != 0u) {
        c->x[0] = (uint64_t)sp_va;
        c->x[1] = (uint64_t)(x19 + 8u);
        c->x[2] = 0ull;
        t44_call_ext(c, hle_game_0103fa40, 0x0103fa40ull, 0x010aabc8ull);

        uint32_t obj = m_ldp32(m, sp_va);
        if (obj != 0u) {
            uint32_t g_900 = m_ldp32(m, 0x042d4900u);
            if ((t44_ldarb(m, g_900) & 1u) == 0u) {
                c->x[0] = (uint64_t)g_900;
                t44_call(c, 0x0320e3e0ull, 0x010aac64ull);
                if ((uint32_t)c->x[0] != 0u) {
                    m_st64(m, m_ldp32(m, 0x042d4908u), m_ld64(m, 0x042d1620u) + 0x10ull);
                    c->x[0] = (uint64_t)m_ldp32(m, 0x042d4900u);
                    t44_call(c, 0x0320e3f0ull, 0x010aac94ull);
                }
            }
            c->x[0] = (uint64_t)obj;
            c->x[1] = (uint64_t)m_ldp32(m, 0x042d4908u);
            t44_call(c, m_ld64(m, m_ldp32(m, obj) + 0x20u), 0x010aabf4ull);
            if ((c->x[0] & 1ull) == 0ull) m_st8(m, sp_va + 9u, 0u);
        }

        uint32_t obj2 = m_ldp32(m, sp_va);
        if (m_ld8(m, sp_va + 9u) != 0u && obj2 != 0u &&
            m_ld8(m, sp_va + 8u) != 0u && m_ld8(m, sp_va + 0xau) != 0u) {
            c->x[0] = (uint64_t)obj2;
            t44_call(c, 0x017fb7e0ull, 0x010aac20ull);
            res = (uint32_t)(c->x[0] & 1ull);
        }
        c->x[0] = (uint64_t)sp_va;
        t44_call_ext(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x010aac2cull);
    }

    c->x[0] = (uint64_t)(res & 1u);
    c->sp = saved_sp;
}

// G4.8: 0x01a9c3a0 (51i): ItemParam::hasSpecialPlacementFlag
ACNH_HOT void hle_game_01a9c3a0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    c->x[0] = (uint64_t)x19;
    t44_call(c, 0x01ab0c30ull, 0x01a9c3b4ull);
    if ((uint32_t)c->x[0] != 0u) {
        c->x[0] = (uint64_t)x19;
        t44_call(c, 0x01ab0f50ull, 0x01a9c3c0ull);
        if (c->x[0] != 0ull && (m_ld16(m, (uint32_t)c->x[0]) & 0x18u) == 0x10u) {
            c->x[0] = 0ull;
            c->sp = saved_sp;
            return;
        }
    }

    c->x[0] = (uint64_t)x19;
    t44_call(c, 0x01ab4a80ull, 0x01a9c3ecull);
    if ((c->x[0] & 1ull) == 0ull) { c->x[0] = 0ull; c->sp = saved_sp; return; }

    c->x[0] = (uint64_t)x19;
    t44_call(c, 0x01ab0c30ull, 0x01a9c3f8ull);
    if ((uint32_t)c->x[0] != 0u) {
        c->x[0] = (uint64_t)x19;
        t44_call(c, 0x01ab0f50ull, 0x01a9c404ull);
        if (c->x[0] != 0ull && (m_ld16(m, (uint32_t)c->x[0]) & 0x18u) == 0x10u) {
            c->x[0] = 0ull;
            c->sp = saved_sp;
            return;
        }
    }

    c->x[0] = (uint64_t)x19;
    t44_call(c, 0x01ab4a80ull, 0x01a9c440ull);
    if ((c->x[0] & 1ull) == 0ull) { c->x[0] = 0ull; c->sp = saved_sp; return; }

    c->x[0] = ((m_ld8(m, x19 + 0xbu) & 3u) != 0u) ? 1ull : 0ull;
    c->sp = saved_sp;
}

// ============================================================================
// Registration table (33 pure-replacement 0-ULP C HLE PCs)
// ============================================================================

static const GameHotHleEntry g_game_hot_hle_t44_amc_hot_table[] = {
    // Group 1 — Camera P2 (5 PCs)
    { 0x01102450u, hle_game_01102450, "game_01102450_FieldCamera_applyToScene" },
    { 0x0173c5c0u, hle_game_0173c5c0, "game_0173c5c0_RollingFieldCurvature_calcHorizon" },
    { 0x011343d0u, hle_game_011343d0, "game_011343d0_FieldCamera_copySharedCameraParams" },
    { 0x01134440u, hle_game_01134440, "game_01134440_FieldCamera_isActiveCamera" },
    { 0x01794f70u, hle_game_01794f70, "game_01794f70_SceneEnvMgr_getTypedSceneByIndex" },
    // Group 2 — Player P1 Walking & FieldCol (8 PCs)
    { 0x017c2d00u, hle_game_017c2d00, "game_017c2d00_PlayerMove_checkLandingObstacle" },
    { 0x0115bbf0u, hle_game_0115bbf0, "game_0115bbf0_FieldCollision_buildLocalBoxCollider" },
    { 0x01174fd0u, hle_game_01174fd0, "game_01174fd0_FieldCol_addEdgeWallNorth" },
    { 0x01174070u, hle_game_01174070, "game_01174070_FieldCol_classifyEdgeSouth" },
    { 0x01178690u, hle_game_01178690, "game_01178690_FieldCol_classifyInternalEdgeNW" },
    { 0x01179950u, hle_game_01179950, "game_01179950_FieldCol_classifyInternalEdgeSE" },
    { 0x01182290u, hle_game_01182290, "game_01182290_FieldCol_hasCliffInUnitBox" },
    { 0x01163370u, hle_game_01163370, "game_01163370_FieldCol_testAnyQuadrantAttrBit" },
    // Group 3 — Fish/Equip P1 & Player P2/P3 (5 PCs)
    { 0x015aa2b0u, hle_game_015aa2b0, "game_015aa2b0_FishActor_calcPhase1" },
    { 0x01c62cb0u, hle_game_01c62cb0, "game_01c62cb0_Player_getEquipMtx" },
    { 0x017f2c00u, hle_game_017f2c00, "game_017f2c00_LookAtTarget_calcLookAtAngle" },
    { 0x017d7330u, hle_game_017d7330, "game_017d7330_PlayerModel_updateItemEquipScales" },
    { 0x02f64410u, hle_game_02f64410, "game_02f64410_PhiveBoneSync_syncBoneToParent" },
    // Group 4 — Top Un-HLE'd AMC P2/P3 Actors (8 PCs)
    { 0x01070170u, hle_game_01070170, "game_01070170_FieldGridRipple_calcPhase3" },
    { 0x0179cf30u, hle_game_0179cf30, "game_0179cf30_EnvFogActor_calc" },
    { 0x01198cd0u, hle_game_01198cd0, "game_01198cd0_InsectAlertSensor_calc" },
    { 0x026598a0u, hle_game_026598a0, "game_026598a0_SoundManager_updateGlobalParams" },
    { 0x0265c4b0u, hle_game_0265c4b0, "game_0265c4b0_SoundXLink_updateHandleParams" },
    { 0x02663040u, hle_game_02663040, "game_02663040_ASResource_getSlotAnimInfo" },
    { 0x010aab90u, hle_game_010aab90, "game_010aab90_ActorHandle_checkSubState" },
    { 0x01a9c3a0u, hle_game_01a9c3a0, "game_01a9c3a0_ItemParam_hasSpecialPlacementFlag" },
    // Group 5 — PutItem P3 Tiny Callees (9 PCs)
    { 0x0152ba70u, hle_game_0152ba70, "game_0152ba70_UnitBox_ctor" },
    { 0x01aaf8b0u, hle_game_01aaf8b0, "game_01aaf8b0_ItemParam_getUnitFootprint" },
    { 0x0163d140u, hle_game_0163d140, "game_0163d140_FieldLayer_isIndoorOrSpecialLayer" },
    { 0x0165d910u, hle_game_0165d910, "game_0165d910_PutItem_makeUnitBox" },
    { 0x0163e940u, hle_game_0163e940, "game_0163e940_FieldUnitGrid_markPutItemBox" },
    { 0x0152c0e0u, hle_game_0152c0e0, "game_0152c0e0_UnitBox_dtor" },
    { 0x0161cbf0u, hle_game_0161cbf0, "game_0161cbf0_PutItem_getStateMachineState" },
    { 0x01aa9310u, hle_game_01aa9310, "game_01aa9310_ItemParam_isWallOrCeilingKind" },
    { 0x01880cb0u, hle_game_01880cb0, "game_01880cb0_FgHideManager_isVisible" },
};

const GameHotHleEntry *game_hot_hle_t44_amc_hot_entries(uint32_t *out_count) {
    if (out_count != NULL) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t44_amc_hot_table) /
                                sizeof(g_game_hot_hle_t44_amc_hot_table[0]));
    }
    return g_game_hot_hle_t44_amc_hot_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t44_amc_hot_register(void) {
    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t44_amc_hot_entries(&n);
    for (uint32_t i = 0u; i < n; ++i) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
