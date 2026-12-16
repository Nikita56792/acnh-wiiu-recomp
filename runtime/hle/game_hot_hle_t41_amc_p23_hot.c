// Native C HLE implementations of Tier-41 (Wave H Eng 5) ACNH v1.0.0:
//   Priority 1 — AS (AnimationSequence) Engine (9 PCs):
//     0x02f27c00, 0x02f27850, 0x02f23cd0, 0x02f23f80, 0x02f24910, 0x02f2ac70,
//     0x02f34220, 0x02f44020, 0x02f43e20
//   Priority 2 — NpcAI / Move / Behave (13 PCs):
//     0x01c87090, 0x0152b340, 0x0152b4c0, 0x01c87ce0, 0x01c87ea0, 0x01c86650,
//     0x02f067b0, 0x01c2d1e0, 0x01cb5370, 0x01c1e2c0, 0x01c88310, 0x0102a940,
//     0x025bda30
//   Priority 3 — Player P2/P3 & Camera Focus (10 PCs):
//     0x01e99b10, 0x017c6a90, 0x017c6ab0, 0x01dfdf20, 0x01dfd2f0, 0x01dd7d50,
//     0x01dd7040, 0x0101c6a0, 0x0265f8d0, 0x01e70300
//   Priority 4 — FieldCol & NonGrp High-Frequency Leaves (7 PCs):
//     0x01044c50, 0x01a1e8c0, 0x01176df0, 0x0101aee0, 0x011749c0, 0x0115e690,
//     0x0118d8f0
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso.
// ZERO unintended FMA (-ffp-contract=off + pragma FP_CONTRACT OFF); explicit fmaf() used ONLY
// in 0x0102a940 matching ARM64 fused fmla for 0-ULP IEEE single-precision parity.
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

#ifndef ACNH_HOT_O3
#if defined(__GNUC__) && !defined(__clang__)
#define ACNH_HOT_O3 __attribute__((optimize("O3", "fp-contract=off", "no-jump-tables")))
#else
#define ACNH_HOT_O3
#endif
#endif

#ifndef GAME_HOT_HLE_STANDALONE
#include "rt.h"
#include "wiiu_platform.h"
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

#ifdef __WIIU__
extern float __ieee754_sqrtf(float);
static inline float t41_sqrtf(float x) { return __ieee754_sqrtf(x); }
#else
static inline float t41_sqrtf(float x) { return sqrtf(x); }
#endif

// ============================================================================
// Forward declarations for exported T41 HLE functions & registration
// ============================================================================
// Priority 1 — AS Engine (9 PCs)
void hle_game_02f27c00(Cpu *c);
void hle_game_02f27850(Cpu *c);
void hle_game_02f23cd0(Cpu *c);
void hle_game_02f23f80(Cpu *c);
void hle_game_02f24910(Cpu *c);
void hle_game_02f2ac70(Cpu *c);
void hle_game_02f34220(Cpu *c);
void hle_game_02f44020(Cpu *c);
void hle_game_02f43e20(Cpu *c);
// Priority 2 — NpcAI / Move / Behave (13 PCs)
void hle_game_01c87090(Cpu *c);
void hle_game_0152b340(Cpu *c);
void hle_game_0152b4c0(Cpu *c);
void hle_game_01c87ce0(Cpu *c);
void hle_game_01c87ea0(Cpu *c);
void hle_game_01c86650(Cpu *c);
void hle_game_02f067b0(Cpu *c);
void hle_game_01c2d1e0(Cpu *c);
void hle_game_01cb5370(Cpu *c);
void hle_game_01c1e2c0(Cpu *c);
void hle_game_01c88310(Cpu *c);
void hle_game_0102a940(Cpu *c);
void hle_game_025bda30(Cpu *c);
// Priority 3 — Player P2/P3 & Camera Focus (10 PCs)
void hle_game_01e99b10(Cpu *c);
void hle_game_017c6a90(Cpu *c);
void hle_game_017c6ab0(Cpu *c);
void hle_game_01dfdf20(Cpu *c);
void hle_game_01dfd2f0(Cpu *c);
void hle_game_01dd7d50(Cpu *c);
void hle_game_01dd7040(Cpu *c);
void hle_game_0101c6a0(Cpu *c);
void hle_game_0265f8d0(Cpu *c);
void hle_game_01e70300(Cpu *c);
// Priority 4 — FieldCol & NonGrp High-Frequency Leaves (7 PCs)
void hle_game_01044c50(Cpu *c);
void hle_game_01a1e8c0(Cpu *c);
void hle_game_01176df0(Cpu *c);
void hle_game_0101aee0(Cpu *c);
void hle_game_011749c0(Cpu *c);
void hle_game_0115e690(Cpu *c);
void hle_game_0118d8f0(Cpu *c);

const GameHotHleEntry *game_hot_hle_t41_amc_p23_hot_entries(uint32_t *out_count);
#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t41_amc_p23_hot_register(void);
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

// Exact AArch64 FCVTZS (32-bit signed int, round toward zero, saturate, NaN -> 0).
ACNH_ALWAYS_INLINE int32_t arm_fcvtzs_i32(float f) {
    if (f != f) return 0;
    if (f >= 2147483648.0f) return INT32_MAX;
    if (f <= -2147483648.0f) return INT32_MIN;
    return (int32_t)f;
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
ACNH_ALWAYS_INLINE uint8_t t41_ldarb(const uint8_t *m, uint32_t a) {
    uint8_t v = m_ld8(m, a);
#if defined(__PPC__) && !defined(__PPC64__)
    __asm__ volatile("isync" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
    return v;
}

static __attribute__((noinline)) void t41_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

static __attribute__((noinline)) void t41_tailcall(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

// Weak fallback definitions for cross-TU HLEs (0 undefined weak relocations on Wii U!)
#ifndef GAME_HOT_HLE_STANDALONE
#define T41_WEAK_EXT(hex, addr)                                         \
    __attribute__((weak)) void hle_game_##hex(Cpu *c) {                 \
        t41_call(c, (addr), c->x[30]);                                  \
    }
T41_WEAK_EXT(01176b10, 0x01176b10ull)
T41_WEAK_EXT(01c87710, 0x01c87710ull)
T41_WEAK_EXT(0152b3e0, 0x0152b3e0ull)
T41_WEAK_EXT(0101c780, 0x0101c780ull)
T41_WEAK_EXT(0101c640, 0x0101c640ull)
T41_WEAK_EXT(029aa0e0, 0x029aa0e0ull)
T41_WEAK_EXT(01da4020, 0x01da4020ull)
T41_WEAK_EXT(01e6f860, 0x01e6f860ull)
T41_WEAK_EXT(0101cbd0, 0x0101cbd0ull)
T41_WEAK_EXT(02f06900, 0x02f06900ull)
T41_WEAK_EXT(01e6fb50, 0x01e6fb50ull)
T41_WEAK_EXT(01da3fc0, 0x01da3fc0ull)
T41_WEAK_EXT(017c1d20, 0x017c1d20ull)
T41_WEAK_EXT(0103fef0, 0x0103fef0ull)
T41_WEAK_EXT(01dd5bf0, 0x01dd5bf0ull)
T41_WEAK_EXT(017bc0b0, 0x017bc0b0ull)
T41_WEAK_EXT(02665ea0, 0x02665ea0ull)
// Wave I T43 ASController + NPC/Player hot callees & T34 A2 callees
T41_WEAK_EXT(02f3e380, 0x02f3e380ull)
T41_WEAK_EXT(02f3ecc0, 0x02f3ecc0ull)
T41_WEAK_EXT(02f40d80, 0x02f40d80ull)
T41_WEAK_EXT(02f246a0, 0x02f246a0ull)
T41_WEAK_EXT(02f25630, 0x02f25630ull)
T41_WEAK_EXT(02f32f50, 0x02f32f50ull)
T41_WEAK_EXT(02f236a0, 0x02f236a0ull)
T41_WEAK_EXT(02f37c50, 0x02f37c50ull)
T41_WEAK_EXT(02f34b80, 0x02f34b80ull)
T41_WEAK_EXT(02f38790, 0x02f38790ull)
T41_WEAK_EXT(01e6f120, 0x01e6f120ull)
T41_WEAK_EXT(0103fa40, 0x0103fa40ull)
T41_WEAK_EXT(0103fcc0, 0x0103fcc0ull)
T41_WEAK_EXT(017d1e60, 0x017d1e60ull)
// Wave J T44 AMC/Walk/PutItem hot callees
T41_WEAK_EXT(017c2d00, 0x017c2d00ull)
T41_WEAK_EXT(0152ba70, 0x0152ba70ull)
T41_WEAK_EXT(0152c0e0, 0x0152c0e0ull)
#undef T41_WEAK_EXT

ACNH_ALWAYS_INLINE void t41_call_ext(Cpu *c, void (*fn)(Cpu *), uint64_t addr, uint64_t ret_lr) {
    (void)addr;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}
#else
#define t41_call_ext(c, fn, addr, ret_lr) t41_call((c), (addr), (ret_lr))
#endif

// Wave I W2: Weak fallback for conserved-dt off-screen Villager ASController throttle
// (strong definition in acnh_perf_hooks.c; zero undefined weak relocations on Wii U!).
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_I_HOOKS)
__attribute__((weak)) bool acnh_perf_villager_as_conserved_dt(
    const uint8_t *mem, uint64_t actor_va, uint32_t mc_flags,
    float incoming_dt, float *out_dt) {
    (void)mem;
    (void)actor_va;
    (void)mc_flags;
    if (out_dt != NULL) *out_dt = incoming_dt;
    return false;
}
__attribute__((weak)) bool acnh_perf_villager_bg_15hz_skip(
    const uint8_t *mem, uint64_t actor_va, uint32_t mc_flags, bool allow_moving) {
    (void)mem; (void)actor_va; (void)mc_flags; (void)allow_moving;
    return false;
}
__attribute__((weak)) uint32_t acnh_perf_get_frame_count32(void) { return 0u; }
__attribute__((weak)) uint32_t acnh_perf_cpu_gov_level(void) { return 0u; }
__attribute__((weak)) bool acnh_perf_dense_island_active(void) { return false; }
__attribute__((weak)) bool acnh_perf_is_offscreen_cosmetic_skip(
    const uint8_t *mem, uint64_t actor_va, uint32_t mc_flags) {
    (void)mem; (void)actor_va; (void)mc_flags;
    return false;
}

// Bucket-locked tracker for Mode A stationary Villagers whose odd frame was skipped in
// msync+calcMtx (never entering 0x02f27c00), so the even run frame still conserves exact 2*dt!
typedef struct {
    uint32_t actor_va;
    uint32_t last_frame;
} T41AsLastFrameEntry;
static T41AsLastFrameEntry s_t41_as_last_frame[64];

// Wave Q8 Rank 8: Bucket-locked 64-slot conserved-dt bank for ALL off-screen non-Player
// animated actors (trees, furniture, fish, insects, props) at 6 Hz (5*dt, instant flush on entry)!
typedef struct {
    uint32_t actor_va;
    uint32_t last_frame;
    float    pending_dt;
} T41OtherAsBankEntry;
static T41OtherAsBankEntry s_t41_other_as_bank[64];
// Wave E6: Per-slot 64-bit banked bitmask (2x u32, written strictly under t41_as_lock(),
// read relaxed before locking) so unbanked/on-screen actors skip both isync and t41_as_lock()
// while preserving 100% cross-core lock safety for shared s_t41_as_last_frame / s_t41_other_as_bank!
static volatile uint32_t   s_t41_other_slot_has_dt[2] = { 0u, 0u };
#if !defined(__WIIU__)
static volatile uint32_t s_t41_as_lock = 0u;
#endif
static inline void t41_as_lock(void) {
#if defined(__WIIU__) && !defined(GAME_HOT_HLE_STANDALONE)
    wiiu_atomic_lock(61u);
#elif !defined(__WIIU__)
    while (__atomic_exchange_n(&s_t41_as_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {}
#endif
}
static inline void t41_as_unlock(void) {
#if defined(__WIIU__) && !defined(GAME_HOT_HLE_STANDALONE)
    wiiu_atomic_unlock(61u);
#elif !defined(__WIIU__)
    __atomic_store_n(&s_t41_as_lock, 0u, __ATOMIC_RELEASE);
#endif
}

ACNH_ALWAYS_INLINE int t41_va_ok(uint64_t va, uint64_t len) {
#if !defined(GAME_HOT_HLE_STANDALONE) && defined(GUEST_LO) && defined(GUEST_HI)
    return (va >= GUEST_LO && len <= GUEST_HI && va <= GUEST_HI - len &&
            (g_guest_arena_size == 0u || (va - GUEST_LO) + len <= (uint64_t)g_guest_arena_size));
#else
    return (va >= 0x03200000ull && len <= 0x37800000ull && va <= 0x37800000ull - len);
#endif
}
#endif

static __attribute__((noinline)) float arm_fsqrt_nan_slow(Cpu *c, float x) {
    v_setf32_zero_hi(c, 0u, x);
    t41_call(c, 0x0320e570ull, c->x[30]);
    return v_get_f32(c, 0u);
}

// Exact AArch64 FSQRT with cold NaN fallback to PLT sqrtf (0x0320e570).
ACNH_ALWAYS_INLINE float arm_fsqrt_f32(Cpu *c, float x) {
    float r = t41_sqrtf(x);
    if (__builtin_expect(r == r, 1)) return r;
    return arm_fsqrt_nan_slow(c, x);
}

// Helper for C++ static guard-variable one-time RTTI pointer initialization
static void t41_init_rtti_guard(Cpu *c, uint32_t guard_got, uint32_t src_got,
                                uint32_t dst_got, uint64_t acq_lr, uint64_t rel_lr) {
    uint8_t *m = c->mem;
    uint32_t guard_va = m_ldp32(m, guard_got);
    if (__builtin_expect((t41_ldarb(m, guard_va) & 1u) != 0u, 1)) {
        return;
    }
    c->x[0] = (uint64_t)guard_va;
    t41_call(c, 0x0320e3e0ull, acq_lr);
    if ((uint32_t)c->x[0] != 0u) {
        uint64_t v = m_ld64(m, src_got) + 0x10ull;
        m_st64(m, m_ldp32(m, dst_got), v);
        c->x[0] = m_ld64(m, guard_got);
        t41_call(c, 0x0320e3f0ull, rel_lr);
    }
}

// Exact 0x02a3bbb0 (135 insns): 3x4 row-major matrix -> Quat (qx, qy, qz, qw)
static void t41_mat34_to_quat_02a3bbb0(Cpu *c, const float m34[12], float q[4]) {
    float m00 = m34[0], m01 = m34[1], m02 = m34[2];
    float m10 = m34[4], m11 = m34[5], m12 = m34[6];
    float m20 = m34[8], m21 = m34[9], m22 = m34[10];

    float s4 = m00 + m11;
    float s2 = ((s4 + m22) + 1.0f) * 0.25f;
    float s3 = s2 - ((m11 + m22) * 0.5f);
    float s1 = s2 - ((m00 + m22) * 0.5f);
    float s0 = s2 - (s4 * 0.5f);

    if (s2 > s3) {
        if (s2 > s1) {
            if (s2 > s0) {
                float r = arm_fsqrt_f32(c, s2);
                float k = 0.25f / r;
                q[3] = r;
                q[0] = k * (m21 - m12);
                q[1] = k * (m02 - m20);
                q[2] = k * (m10 - m01);
                return;
            }
            goto case_z;
        }
        goto case_y;
    }
    if (s3 > s1) {
        if (s3 > s0) {
            float r = arm_fsqrt_f32(c, s3);
            float k = 0.25f / r;
            q[0] = r;
            q[3] = k * (m21 - m12);
            q[1] = k * (m01 + m10);
            q[2] = k * (m02 + m20);
            return;
        }
        goto case_z;
    }
case_y:
    if (s1 > s0) {
        float r = arm_fsqrt_f32(c, s1);
        float k = 0.25f / r;
        q[1] = r;
        q[3] = k * (m02 - m20);
        q[2] = k * (m12 + m21);
        q[0] = k * (m10 + m01);
        return;
    }
case_z: {
        float r = arm_fsqrt_f32(c, s0);
        float k = 0.25f / r;
        q[2] = r;
        q[3] = k * (m10 - m01);
        q[0] = k * (m20 + m02);
        q[1] = k * (m21 + m12);
    }
}

// ============================================================================
// Priority 4 — FieldCol & NonGrp High-Frequency Leaves (7 PCs)
// ============================================================================

// P4.1: 0x01044c50 (6i): ModelComp::getModelHandle
ACNH_HOT void hle_game_01044c50(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint64_t x8 = m_ld64(m, self + 0x890u);
    c->x[0] = (x8 != 0ull) ? (x8 + 0xb8ull) : m_ld64(m, self + 0x8a0u);
}

// P4.2: 0x01a1e8c0 (22i): ItemData::isValidItemId
ACNH_HOT ACNH_HOT_O3 void hle_game_01a1e8c0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t mgr = m_ld64(m, m_ldp32(m, 0x042d3b88u));
    if (mgr == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t tbl = m_ldp32(m, (uint32_t)c->x[0] + 0x57e58u);
    uint32_t idx = ((uint32_t)c->x[1] & 0xffffu) - (uint32_t)m_ld16(m, tbl + 0x1f8u);
    uint32_t cap = m_ld32(m, tbl + 0x1d8u);
    if (idx >= cap) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t arr = m_ldp32(m, tbl + 0x1e0u);
    uint64_t ent = m_ld64(m, arr + (idx << 3));
    c->x[0] = (ent != 0ull) ? 1ull : 0ull;
}

// P4.3: 0x01176df0 (119i): FieldCol::checkTriValidAndHeight
ACNH_HOT void hle_game_01176df0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t x1 = (uint32_t)c->x[1];
    uint32_t x2 = (uint32_t)c->x[2];
    uint32_t x3 = (uint32_t)c->x[3];

    float y0 = m_ldf32(m, x1 + 4u);
    float y2 = m_ldf32(m, x3 + 4u);
    float y1 = m_ldf32(m, x2 + 4u);

    float min02 = (y0 < y2) ? y0 : y2;
    float max02 = (y0 > y2) ? y0 : y2;
    float min12 = (y1 < y2) ? y1 : y2;
    float max12 = (y1 > y2) ? y1 : y2;
    float ymin  = (y0 < y1) ? min02 : min12;
    float ymax  = (y0 > y1) ? max02 : max12;

    uint8_t flag = m_ld8(m, x0 + 0x4cc2u);
    float f4 = m_ldf32(m, x0 + 0x0cu);
    float f5 = m_ldf32(m, x0 + 0x38u);
    float f6 = m_ldf32(m, 0x039d62f0u); // 0.01f
    float hlim = (flag == 0u) ? (f5 + f4) : (f4 + f6);

    // fcmp ymin, hlim; fccmp ymax, hlim, #8, le; b.mi ret0
    if ((ymin > hlim) || (ymax < hlim)) {
        c->x[0] = 0ull;
        return;
    }

    float eps_p = m_ldf32(m, 0x039d5ed8u); // +3.8146973e-6f
    float eps_n = m_ldf32(m, 0x039d5edcu); // -3.8146973e-6f

    // Edge 1: v0 - v1 (order: (dy*dy + dx*dx) + dz*dz)
    {
        float dx = m_ldf32(m, x1 + 0u) - m_ldf32(m, x2 + 0u);
        float dy = y0 - y1;
        float dz = m_ldf32(m, x1 + 8u) - m_ldf32(m, x2 + 8u);
        float d2 = ((dy * dy) + (dx * dx)) + (dz * dz);
        float len = arm_fsqrt_f32(c, d2);
        if ((len <= eps_p) && !(len < eps_n)) {
            c->x[0] = 0ull;
            return;
        }
    }
    // Edge 2: v1 - v2 (order: (dx*dx + dy*dy) + dz*dz)
    {
        float dx = m_ldf32(m, x2 + 0u) - m_ldf32(m, x3 + 0u);
        float dy = m_ldf32(m, x2 + 4u) - m_ldf32(m, x3 + 4u);
        float dz = m_ldf32(m, x2 + 8u) - m_ldf32(m, x3 + 8u);
        float d2 = ((dx * dx) + (dy * dy)) + (dz * dz);
        float len = arm_fsqrt_f32(c, d2);
        if ((len <= eps_p) && !(len < eps_n)) {
            c->x[0] = 0ull;
            return;
        }
    }
    // Edge 3: v2 - v0 (order: (dx*dx + dy*dy) + dz*dz)
    {
        float dx = m_ldf32(m, x3 + 0u) - m_ldf32(m, x1 + 0u);
        float dy = m_ldf32(m, x3 + 4u) - m_ldf32(m, x1 + 4u);
        float dz = m_ldf32(m, x3 + 8u) - m_ldf32(m, x1 + 8u);
        float d2 = ((dx * dx) + (dy * dy)) + (dz * dz);
        float len = arm_fsqrt_f32(c, d2);
        uint32_t ok = ((len < eps_n) || !(len <= eps_p)) ? 1u : 0u;
        c->x[0] = (uint64_t)ok;
    }
}

// P4.4: 0x0101aee0 (73i): FieldCol::setTrianglePlane
ACNH_HOT void hle_game_0101aee0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t dst = (uint32_t)c->x[0];
    uint32_t v0  = (uint32_t)c->x[1];
    uint32_t v1  = (uint32_t)c->x[2];
    uint32_t v2  = (uint32_t)c->x[3];

    m_st32(m, dst + 0x10u, m_ld32(m, v0 + 8u));
    m_st64(m, dst + 0x08u, m_ld64(m, v0 + 0u));
    m_st32(m, dst + 0x1cu, m_ld32(m, v1 + 8u));
    m_st64(m, dst + 0x14u, m_ld64(m, v1 + 0u));
    m_st64(m, dst + 0x20u, m_ld64(m, v2 + 0u));
    m_st32(m, dst + 0x28u, m_ld32(m, v2 + 8u));

    float p0x = m_ldf32(m, dst + 0x08u);
    float p0y = m_ldf32(m, dst + 0x0cu);
    float p0z = m_ldf32(m, dst + 0x10u);
    float p1x = m_ldf32(m, dst + 0x14u);
    float p1y = m_ldf32(m, dst + 0x18u);
    float p1z = m_ldf32(m, dst + 0x1cu);
    float p2x = m_ldf32(m, dst + 0x20u);
    float p2y = m_ldf32(m, dst + 0x24u);
    float p2z = m_ldf32(m, dst + 0x28u);

    float e1x = p1x - p0x;
    float e1y = p1y - p0y;
    float e1z = p1z - p0z;
    float e2x = p2x - p0x;
    float e2y = p2y - p0y;
    float e2z = p2z - p0z;

    float nx = (e1y * e2z) - (e1z * e2y);
    float ny = (e1z * e2x) - (e1x * e2z);
    float nz = (e1x * e2y) - (e1y * e2x);

    float d2  = (nz * nz) + ((nx * nx) + (ny * ny));
    float len = arm_fsqrt_f32(c, d2);
    if (len > 0.0f) {
        float inv = 1.0f / len;
        nx = inv * nx;
        ny = inv * ny;
        nz = inv * nz;
    }

    float q0x = m_ldf32(m, dst + 0x08u);
    float q0y = m_ldf32(m, dst + 0x0cu);
    float q0z = m_ldf32(m, dst + 0x10u);
    float d   = arm_fneg_f32(((nx * q0x) + (ny * q0y)) + (nz * q0z));

    m_stf32(m, dst + 0x38u, nx);
    m_stf32(m, dst + 0x3cu, ny);
    m_stf32(m, dst + 0x40u, nz);
    m_stf32(m, dst + 0x44u, d);
}

// P4.5: 0x011749c0 (180i): FieldCol::buildEdgeWallWest
ACNH_HOT void hle_game_011749c0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t x20 = (uint32_t)c->x[2];
    uint32_t x22 = (uint32_t)c->x[3];
    uint32_t x4  = (uint32_t)c->x[4];
    uint32_t w5  = (uint32_t)c->x[5];
    uint32_t w6  = (uint32_t)c->x[6];

    uint32_t w23 = 3u;
    uint32_t path_b = 0u;

    if (w5 == 1u) {
        w23 = 3u;
    } else if (w5 == 2u) {
        w23 = 2u;
    } else if (w5 == 3u) {
        w23 = 5u;
    } else if (w5 == 4u) {
        float s2 = m_ldf32(m, x20 + 4u);
        float s3 = m_ldf32(m, x20 + 8u);
        float s1 = m_ldf32(m, x22 + 4u);
        float s0 = m_ldf32(m, x22 + 8u);
        float d0 = s0 - s2;
        float d1 = s1 - s3;
        if ((d0 > 1.25f) || (d1 > 1.25f)) {
            path_b = 1u;
        } else {
            float s4 = m_ldf32(m, x20 + 0u);
            float min43 = (s4 < s3) ? s4 : s3;
            float max43 = (s4 > s3) ? s4 : s3;
            float min23 = (s2 < s3) ? s2 : s3;
            float max23 = (s2 > s3) ? s2 : s3;
            float mn    = (s4 < s2) ? min43 : min23;
            float mx    = (s4 > s2) ? max43 : max23;
            float span  = mx - mn;
            float thr   = m_ldf32(m, x21 + 0x28u);
            if (span < thr) {
                w23 = (!(d1 < -1.25f) && !(d0 < -1.25f)) ? 2u : 1u;
            } else {
                w23 = 2u;
            }
        }
    } else {
        float s4 = m_ldf32(m, x20 + 4u);
        float s5 = m_ldf32(m, x20 + 8u);
        float s0 = m_ldf32(m, x22 + 4u);
        float s1 = m_ldf32(m, x22 + 8u);
        float s3 = s1 - s4;
        float s2 = s0 - s5;
        if ((s3 > 1.25f) || (s2 > 1.25f)) {
            path_b = 1u;
        } else {
            float h00 = m_ldf32(m, x20 + 0u);
            float min05 = (h00 < s5) ? h00 : s5;
            float max05 = (h00 > s5) ? h00 : s5;
            float min45 = (s4  < s5) ? s4  : s5;
            float max45 = (s4  > s5) ? s4  : s5;
            float mn    = (h00 < s4) ? min05 : min45;
            float mx    = (h00 > s4) ? max05 : max45;
            float thr   = m_ldf32(m, x21 + 0x28u);
            if (!((mx - mn) < thr)) {
                return;
            }
            if ((s3 < -1.25f) || (s2 < -1.25f)) {
                w23 = 1u;
            } else {
                float h10 = m_ldf32(m, x22 + 0u);
                float mn21 = (h10 < s1) ? h10 : s1;
                float mx21 = (h10 > s1) ? h10 : s1;
                float mn01 = (s0  < s1) ? s0  : s1;
                float mx01 = (s0  > s1) ? s0  : s1;
                float mn2  = (h10 < s0) ? mn21 : mn01;
                float mx2  = (h10 > s0) ? mx21 : mx01;
                if ((mx2 - mn2) < thr) {
                    return;
                }
                w23 = 2u;
            }
        }
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0xa0ull);
    c->sp             = (uint64_t)sp_va;

    // Inlined 0x0152b4c0(x4, sp + 0x50)
    float wx = (float)(int32_t)m_ld32(m, x4 + 8u) * 5.0f;
    float wz = (float)(int32_t)m_ld32(m, x4 + 0xcu) * 5.0f;
    uint32_t wx_u = f32_to_u32(wx);
    float s1_off  = m_ldf32(m, x21 + 0x20u);
    float z_hi    = wz + s1_off;
    float z_lo    = z_hi - s1_off;

    if (!path_b) {
        uint32_t mode = (w23 == 3u) ? 0x10u : ((w23 == 5u) ? 0x400u : 8u);
        uint32_t y_hi = m_ld32(m, x20 + 8u);
        uint32_t y_lo = m_ld32(m, x20 + 4u);

        m_st32(m, sp_va + 0x40u, wx_u);
        m_st32(m, sp_va + 0x44u, y_hi);
        m_stf32(m, sp_va + 0x48u, z_hi);

        m_st32(m, sp_va + 0x30u, wx_u);
        m_st32(m, sp_va + 0x34u, y_lo);
        m_stf32(m, sp_va + 0x38u, z_lo);

        m_st32(m, sp_va + 0x20u, wx_u);
        m_st32(m, sp_va + 0x24u, y_lo);
        m_stf32(m, sp_va + 0x28u, z_lo);

        m_st32(m, sp_va + 0x10u, wx_u);
        m_st32(m, sp_va + 0x14u, y_hi);
        m_stf32(m, sp_va + 0x18u, z_hi);

        uint32_t tag = m_ld32(m, m_ldp32(m, 0x042d1c88u));
        m_st8(m, sp_va + 0u, 0u);
        m_st8(m, sp_va + 8u, 0u);

        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(sp_va + 0x40u);
        c->x[2] = (uint64_t)(sp_va + 0x30u);
        c->x[3] = (uint64_t)(sp_va + 0x20u);
        c->x[4] = (uint64_t)(sp_va + 0x10u);
        c->x[5] = (uint64_t)mode;
        c->x[6] = (uint64_t)tag;
        c->x[7] = 0ull;
        t41_call_ext(c, hle_game_01176b10, 0x01176b10ull, 0x01174c28ull);
    } else {
        m_st32(m, sp_va + 0x40u, wx_u);
        m_st32(m, sp_va + 0x44u, m_ld32(m, x20 + 8u));
        m_stf32(m, sp_va + 0x48u, z_hi);

        m_st32(m, sp_va + 0x30u, wx_u);
        m_st32(m, sp_va + 0x34u, m_ld32(m, x20 + 4u));
        m_stf32(m, sp_va + 0x38u, z_lo);

        m_st32(m, sp_va + 0x20u, wx_u);
        m_st32(m, sp_va + 0x24u, m_ld32(m, x22 + 8u));
        m_stf32(m, sp_va + 0x28u, z_lo);

        m_st32(m, sp_va + 0x10u, wx_u);
        m_st32(m, sp_va + 0x14u, m_ld32(m, x22 + 4u));
        m_stf32(m, sp_va + 0x18u, z_hi);

        uint8_t fl8 = 0u;
        if (m_ld8(m, x19 + 0x4c99u) != 0u) {
            // Inlined 0x01186c60: (w6 == 8 || w6 == 0x1c)
            fl8 = ((w6 == 8u) || (w6 == 0x1cu)) ? 1u : 0u;
        }
        uint32_t tag = m_ld32(m, m_ldp32(m, 0x042d1c88u));
        m_st8(m, sp_va + 0u, 0u);
        m_st8(m, sp_va + 8u, fl8);

        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(sp_va + 0x40u);
        c->x[2] = (uint64_t)(sp_va + 0x30u);
        c->x[3] = (uint64_t)(sp_va + 0x20u);
        c->x[4] = (uint64_t)(sp_va + 0x10u);
        c->x[5] = 4ull;
        c->x[6] = (uint64_t)tag;
        c->x[7] = 0ull;
        t41_call_ext(c, hle_game_01176b10, 0x01176b10ull, 0x01174c28ull);
    }

    c->sp = saved_sp;
}

// P4.6: 0x0115e690 (166i, pure leaf): FieldCol::sliceTriAtY
ACNH_HOT void hle_game_0115e690(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x1 = (uint32_t)c->x[1];
    uint32_t x2 = (uint32_t)c->x[2];
    uint32_t x3 = (uint32_t)c->x[3];
    uint32_t x4 = (uint32_t)c->x[4];
    uint32_t x5 = (uint32_t)c->x[5];
    float    y0 = v_get_f32(c, 0u);

    float d[3];
    d[0] = m_ldf32(m, x1 + 0x0cu) - y0;
    d[1] = m_ldf32(m, x1 + 0x18u) - y0;
    d[2] = m_ldf32(m, x1 + 0x24u) - y0;

    // Note ARM64 b.lt: taken if (a < 0) OR unordered (NaN)!
    // So all >= 0 (ordered): !(d[0] < 0) && !(d[1] < 0) && !(d[2] < 0) && ordered
    if ((d[0] >= 0.0f) && (d[1] >= 0.0f) && (d[2] >= 0.0f)) {
        c->x[0] = 1ull;
        return;
    }
    // b.hi: taken if !(a <= 0) (i.e. a > 0 OR NaN)
    if ((d[0] <= 0.0f) && (d[1] <= 0.0f) && (d[2] <= 0.0f)) {
        c->x[0] = 1ull;
        return;
    }

    uint32_t w8, w9, w10;
    if (((d[0] > 0.0f) && (d[1] <= 0.0f) && (d[2] <= 0.0f)) ||
        ((d[0] < 0.0f) && (d[1] >= 0.0f) && (d[2] >= 0.0f))) {
        w8  = 0u;
        w9  = 1u;
        w10 = 2u;
    } else if ((d[0] <= 0.0f) && (d[1] > 0.0f) && (d[2] <= 0.0f)) {
        w8  = 1u;
        w9  = 0u;
        w10 = 2u;
    } else {
        // 0x0115e838: check if (d[2] < 0 || NaN) || (d[0] < 0 || NaN) || !(d[1] < 0)
        uint32_t c0 = (!(d[2] >= 0.0f)) ? 1u : 0u;
        uint32_t c1 = (!(d[0] >= 0.0f)) ? 1u : 0u;
        uint32_t c2 = (!(d[1] < 0.0f))  ? 1u : 0u;
        w9 = 0u;
        if ((c0 | c1 | c2) == 0u) {
            w8  = 1u;
            w10 = 2u;
        } else {
            w8  = 2u;
            w10 = 1u;
        }
    }

    float da    = d[w8];
    float db    = d[w9];
    float eps_p = m_ldf32(m, 0x039d6484u); // +1.1920929e-7f
    float eps_n = m_ldf32(m, 0x039d6400u); // -1.1920929e-7f
    float diff1 = da - db;
    // b.hi -> !(diff1 <= eps_p); b.lt -> !(diff1 >= eps_n)
    if ((diff1 <= eps_p) && (diff1 >= eps_n)) {
        c->x[0] = 1ull;
        return;
    }
    float dc    = d[w10];
    float diff2 = da - dc;
    if ((diff2 <= eps_p) && (diff2 >= eps_n)) {
        c->x[0] = 1ull;
        return;
    }

    float t1 = arm_fneg_f32(db) / diff1;
    float t2 = arm_fneg_f32(dc) / diff2;

    float ax, az, bx, bz, cx, cz;
    if (w8 == 1u) {
        ax = m_ldf32(m, x1 + 0x14u); az = m_ldf32(m, x1 + 0x1cu);
        bx = m_ldf32(m, x1 + 0x08u); bz = m_ldf32(m, x1 + 0x10u);
        cx = m_ldf32(m, x1 + 0x20u); cz = m_ldf32(m, x1 + 0x28u);
    } else if (w8 == 0u) {
        ax = m_ldf32(m, x1 + 0x08u); az = m_ldf32(m, x1 + 0x10u);
        bx = m_ldf32(m, x1 + 0x14u); bz = m_ldf32(m, x1 + 0x1cu);
        cx = m_ldf32(m, x1 + 0x20u); cz = m_ldf32(m, x1 + 0x28u);
    } else {
        ax = m_ldf32(m, x1 + 0x20u); az = m_ldf32(m, x1 + 0x28u);
        bx = m_ldf32(m, x1 + 0x08u); bz = m_ldf32(m, x1 + 0x10u);
        cx = m_ldf32(m, x1 + 0x14u); cz = m_ldf32(m, x1 + 0x1cu);
    }

    m_stf32(m, x2, bx + (t1 * (ax - bx)));
    m_stf32(m, x3, bz + (t1 * (az - bz)));
    m_stf32(m, x4, cx + (t2 * (ax - cx)));
    m_stf32(m, x5, cz + (t2 * (az - cz)));
    c->x[0] = 0ull;
}

// Inline helper for 0x01196940 (7i)
ACNH_ALWAYS_INLINE uint32_t t41_col_is_active_01196940(const uint8_t *m, uint32_t col) {
    uint64_t p = m_ld64(m, col + 0xb0u);
    if (p == 0ull) return 1u;
    return (uint32_t)(m_ld8(m, (uint32_t)p + 0x178u) & 1u);
}

// Inline helper for 0x011969e0 (45i)
static uint32_t t41_col_filter_011969e0(Cpu *c, uint32_t a, uint32_t b) {
    const uint8_t *m = c->mem;
    if ((m_ld8(m, a + 0x18u) & 8u) != 0u && (m_ld8(m, b + 0x18u) & 0x10u) != 0u) {
        return 0u;
    }
    uint32_t grp_a = m_ld32(m, a + 0x60u);
    if (grp_a != 0u && grp_a == m_ld32(m, b + 0x58u)) {
        return 0u;
    }
    uint32_t cb = a + 0x90u;
    uint64_t vfn10 = m_ld64(m, m_ldp32(m, cb) + 0x10u);
    c->x[0] = (uint64_t)cb;
    t41_call(c, vfn10, 0x01196a44ull);
    if ((c->x[0] & 1ull) == 0ull) {
        return 1u;
    }
    uint64_t vfn00 = m_ld64(m, m_ldp32(m, cb));
    c->x[0] = (uint64_t)cb;
    c->x[1] = (uint64_t)a;
    c->x[2] = (uint64_t)b;
    t41_call(c, vfn00, 0x0118d9ccull);
    return (uint32_t)(c->x[0] & 1ull);
}

// P4.7: 0x0118d8f0 (144i): ActorColMgr::solvePushback
ACNH_HOT void hle_game_0118d8f0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t mgr = (uint32_t)c->x[0];
    uint32_t a   = (uint32_t)c->x[1];
    if (a == 0u) return;
    if (t41_col_is_active_01196940(m, a) == 0u) return;
    if ((m_ld8(m, a + 0x18u) & 1u) != 0u) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x90ull);
    c->sp             = (uint64_t)sp_va;

    uint32_t head = mgr + 8u;
    uint32_t cur_node = m_ldp32(m, mgr + 0x10u);
    if (cur_node != head) {
        int32_t  off      = (int32_t)m_ld32(m, mgr + 0x1cu);
        uint32_t end_obj  = (uint32_t)(head - (uint32_t)off);
        uint32_t zero_va  = m_ldp32(m, 0x042d06b0u);
        float    eps_p    = m_ldf32(m, 0x039d6484u);
        float    eps_n    = m_ldf32(m, 0x039d6400u);
        uint32_t cb_a     = a + 0x70u;
        uint32_t b        = (uint32_t)(cur_node - (uint32_t)off);

        do {
            if ((m_ld8(m, b + 0x18u) & 1u) == 0u) {
                uint32_t b_act = t41_col_is_active_01196940(m, b);
                if (b != a && b_act != 0u) {
                    m_st32(m, sp_va + 0x18u, m_ld32(m, zero_va + 8u));
                    m_st64(m, sp_va + 0x10u, m_ld64(m, zero_va + 0u));

                    uint64_t vfn30 = m_ld64(m, m_ldp32(m, a) + 0x30u);
                    c->x[0] = (uint64_t)a;
                    c->x[1] = (uint64_t)b;
                    c->x[2] = (uint64_t)sp_va;
                    c->x[3] = (uint64_t)(sp_va + 0x10u);
                    t41_call(c, vfn30, 0x0118d9bcull);

                    if ((c->x[0] & 1ull) != 0u &&
                        t41_col_filter_011969e0(c, a, b) != 0u &&
                        t41_col_filter_011969e0(c, b, a) != 0u) {
                        uint32_t w8 = m_ld32(m, a + 0x40u);
                        if (w8 != 0u && w8 != 0x201u) {
                            uint32_t w9 = m_ld32(m, b + 0x40u);
                            if (w9 == 0x201u) {
                                m_st8(m, a + 0xc4u, 1u);
                                w9 = m_ld32(m, b + 0x40u);
                                w8 = 0u;
                            }
                            float f0 = (float)w9;
                            float f1 = (float)w8 + f0;
                            if (!(f1 <= eps_p) || (f1 < eps_n)) {
                                float k  = f0 / f1;
                                float vx = k * m_ldf32(m, sp_va + 0x10u);
                                float vy = k * m_ldf32(m, sp_va + 0x14u);
                                float vz = k * m_ldf32(m, sp_va + 0x18u);
                                m_stf32(m, sp_va + 0x10u, vx);
                                m_stf32(m, sp_va + 0x14u, vy);
                                m_stf32(m, sp_va + 0x18u, vz);

                                // Inlined 0x01196960(a, sp+0x10)
                                float mn_x = m_ldf32(m, a + 0x28u);
                                float mn_z = m_ldf32(m, a + 0x30u);
                                float mx_x = m_ldf32(m, a + 0x34u);
                                float mx_z = m_ldf32(m, a + 0x3cu);
                                m_stf32(m, a + 0x28u, (mn_x < vx) ? mn_x : vx);
                                m_stf32(m, a + 0x30u, (mn_z < vz) ? mn_z : vz);
                                m_stf32(m, a + 0x34u, (mx_x > vx) ? mx_x : vx);
                                m_stf32(m, a + 0x3cu, (mx_z > vz) ? mx_z : vz);
                            }
                        }

                        m_st8(m, a + 0x18u, m_ld8(m, a + 0x18u) | 2u);
                        m_st32(m, a + 0x5cu, m_ld32(m, b + 0x58u));
                        m_st32(m, a + 0x6cu, m_ld32(m, a + 0x6cu) | m_ld32(m, b + 0x64u));
                        m_st32(m, a + 0xb8u, m_ld32(m, sp_va + 0u));
                        m_st32(m, a + 0xbcu, m_ld32(m, sp_va + 4u));
                        m_st32(m, a + 0xc0u, m_ld32(m, sp_va + 8u));

                        uint64_t vfn50 = m_ld64(m, m_ldp32(m, b) + 0x50u);
                        c->x[0] = (uint64_t)b;
                        t41_call(c, vfn50, 0x0118da9cull);
                        uint32_t pos_va = (uint32_t)c->x[0];
                        m_st32(m, a + 0xc8u, m_ld32(m, pos_va + 0u));
                        m_st32(m, a + 0xccu, m_ld32(m, pos_va + 4u));
                        m_st32(m, a + 0xd0u, m_ld32(m, pos_va + 8u));

                        uint32_t saved_6c = m_ld32(m, a + 0x6cu);
                        m_st32(m, a + 0x6cu, 0u);
                        m_st32(m, a + 0x6cu, m_ld32(m, b + 0x64u));

                        uint64_t cb_vfn10 = m_ld64(m, m_ldp32(m, cb_a) + 0x10u);
                        c->x[0] = (uint64_t)cb_a;
                        t41_call(c, cb_vfn10, 0x0118dad4ull);
                        if ((c->x[0] & 1ull) != 0ull) {
                            uint64_t cb_vfn00 = m_ld64(m, m_ldp32(m, cb_a));
                            c->x[0] = (uint64_t)cb_a;
                            c->x[1] = (uint64_t)a;
                            t41_call(c, cb_vfn00, 0x0118daecull);
                        }
                        m_st32(m, a + 0x6cu, saved_6c);
                    }
                }
            }
            uint32_t next_node = m_ldp32(m, (uint32_t)(b + (uint32_t)off) + 8u);
            b = (uint32_t)(next_node - (uint32_t)off);
        } while (b != end_obj);
    }

    // Inlined 0x011969b0(a)
    {
        float s0 = m_ldf32(m, a + 0x28u);
        float s1 = m_ldf32(m, a + 0x30u);
        float s2 = m_ldf32(m, a + 0x34u);
        float s3 = m_ldf32(m, a + 0x3cu);
        m_stf32(m, a + 0x1cu, s0 + s2);
        m_st32(m, a + 0x20u, 0u);
        m_stf32(m, a + 0x24u, s1 + s3);
    }

    c->sp = saved_sp;
}

// ============================================================================
// Priority 1 — AS (AnimationSequence) Engine (9 PCs)
// ============================================================================

// Inlined 0x02f2bf10 (11i): get root ASNode from ASLayer->x18
ACNH_ALWAYS_INLINE uint64_t t41_as_get_root_02f2bf10(const uint8_t *m, uint32_t obj) {
    uint32_t x8  = m_ldp32(m, obj + 0x10u);
    int32_t  idx = (int32_t)m_ld32(m, m_ldp32(m, x8 + 8u) + 0x10u);
    uint32_t cap = m_ld32(m, x8 + 0x38u);
    if (cap <= (uint32_t)idx) return 0ull;
    return m_ld64(m, m_ldp32(m, x8 + 0x40u) + (uint32_t)((int64_t)idx << 3));
}

// Format error "%s.as" helper used in 0x02f24910 & 0x02f44020 (cold error path)
static void t41_as_format_name_cold(Cpu *c, uint32_t buf_ss, uint32_t res_holder, uint64_t ret_lr) {
    uint8_t *m = c->mem;
    uint64_t vtbl_b = m_ld64(m, 0x042d0670u) + 0x10ull;
    uint64_t vtbl_f = m_ld64(m, 0x042d07a0u) + 0x10ull;
    uint8_t  nul_ch = m_ld8(m, m_ldp32(m, 0x042d0660u));
    uint32_t sbuf   = buf_ss + 0x14u;
    m_st64(m, buf_ss + 0x00u, vtbl_b);
    m_st64(m, buf_ss + 0x08u, (uint64_t)sbuf);
    m_st32(m, buf_ss + 0x10u, 0x100u);
    // Inlined 0x02990780
    m_st8(m, sbuf + 0xffu, 0u);
    m_st8(m, sbuf, nul_ch);
    m_st64(m, buf_ss + 0x00u, vtbl_f);
    uint32_t r = m_ldp32(m, m_ldp32(m, res_holder + 0x10u) + 8u);
    uint64_t name_va = (uint64_t)r + (int64_t)(int32_t)m_ld32(m, r + 0x24u)
                                   + (int64_t)(int32_t)m_ld32(m, r + 8u);
    c->x[0] = (uint64_t)buf_ss;
    c->x[1] = 0x039b23d4ull;
    c->x[2] = name_va;
    t41_call(c, 0x02990820ull, ret_lr);
}

// P1.9: 0x02f43e20 (70i): ASDebugger::syncActiveAnims
ACNH_HOT void hle_game_02f43e20(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    if (m_ld64(m, x19 + 0x110u) == 0ull) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x80ull);
    c->sp             = (uint64_t)sp_va;

    uint32_t x20 = m_ldp32(m, m_ldp32(m, x19 + 0xb8u) + 0x28u);
    uint64_t vfn_a0 = m_ld64(m, m_ldp32(m, x20) + 0xa0u);
    c->x[0] = (uint64_t)x20;
    c->x[1] = 0ull;
    t41_call(c, vfn_a0, 0x02f43e64ull);

    int32_t cnt = (int32_t)(uint32_t)c->x[0];
    if (cnt >= 1) {
        uint64_t str_vtbl = m_ld64(m, 0x042d0668u) + 0x10ull;
        uint32_t n = (uint32_t)cnt;
        for (uint32_t i = 0u; i < n; i++) {
            uint32_t cap = m_ld32(m, x19 + 0x118u);
            uint32_t arr = m_ldp32(m, x19 + 0x120u);
            uint32_t x26 = (i < cap) ? (arr + (i << 5)) : arr;

            uint64_t vfn_a8 = m_ld64(m, m_ldp32(m, x20) + 0xa8u);
            c->x[0] = (uint64_t)x20;
            c->x[1] = 0ull;
            c->x[2] = (uint64_t)i;
            c->x[3] = (uint64_t)(sp_va + 0x20u);
            t41_call(c, vfn_a8, 0x02f43ebcu);

            uint64_t name_p = m_ld64(m, sp_va + 0x20u);
            m_st32(m, sp_va + 0x08u, 0xff2800ffu);
            m_st64(m, sp_va + 0x10u, str_vtbl);
            m_st64(m, sp_va + 0x18u, name_p);

            uint32_t o18 = m_ldp32(m, x26 + 0x18u);
            c->x[0] = (uint64_t)o18;
            c->x[1] = 0x100ull;
            c->x[2] = (uint64_t)(sp_va + 0x10u);
            c->x[3] = (uint64_t)(sp_va + 0x08u);
            t41_call(c, m_ld64(m, m_ldp32(m, o18) + 0x48u), 0x02f43ee4ull);

            uint32_t o08 = m_ldp32(m, x26 + 0x08u);
            v_set_u32_zero_hi(c, 0u, m_ld32(m, sp_va + 0x2cu));
            c->x[0] = (uint64_t)o08;
            t41_call(c, m_ld64(m, m_ldp32(m, o08) + 0x50u), 0x02f43ef8ull);

            uint32_t o10 = m_ldp32(m, x26 + 0x10u);
            v_set_u32_zero_hi(c, 0u, m_ld32(m, sp_va + 0x28u));
            c->x[0] = (uint64_t)o10;
            t41_call(c, m_ld64(m, m_ldp32(m, o10) + 0x50u), 0x02f43f0cull);
        }
    }

    c->sp = saved_sp;
}

// P1.8: 0x02f44020 (146i): ASDebugger::preUpdate
ACNH_HOT void hle_game_02f44020(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    int32_t  cnt = (int32_t)m_ld32(m, x19 + 0xe0u);
    if (cnt < 1) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x190ull);
    c->sp             = (uint64_t)sp_va;

    uint64_t str_vtbl = m_ld64(m, 0x042d0668u) + 0x10ull;

    for (int64_t i = 0; i < (int64_t)cnt; ) {
        uint32_t cur_cap = (uint32_t)cnt;
        uint32_t arr_e8  = m_ldp32(m, x19 + 0xe8u);
        uint32_t x22     = m_ldp32(m, x19 + 0xb8u);
        uint32_t x28     = ((uint64_t)i < (uint64_t)cur_cap) ? (arr_e8 + (uint32_t)i * 0x78u) : arr_e8;

        int32_t  n_lay   = (int32_t)m_ld32(m, x22 + 0x18u);
        uint32_t larr    = m_ldp32(m, x22 + 0x20u);
        uint32_t lslot   = ((uint64_t)i < (uint64_t)(uint32_t)n_lay) ? (larr + ((uint32_t)i << 4)) : larr;
        uint32_t lay     = m_ldp32(m, lslot);

        if ((m_ld8(m, lay + 0x68u) & 1u) != 0u) {
            uint32_t do_dbg = 0u;
            if (i >= (int64_t)n_lay) {
                t41_as_format_name_cold(c, sp_va + 0x10u, m_ldp32(m, x22 + 0x50u), 0x02f440e8ull);
                do_dbg = 1u;
            } else {
                c->x[0] = (uint64_t)lay;
                t41_call(c, 0x02f243b0ull, 0x02f441dcull);
                if ((c->x[0] & 1ull) != 0u) {
                    do_dbg = 1u;
                }
            }

            if (do_dbg != 0u) {
                if ((m_ld8(m, x28 + 0x18u) & 1u) != 0u) {
                    uint32_t c_cap  = m_ld32(m, x19 + 0xe0u);
                    uint32_t c_arr  = m_ldp32(m, x19 + 0xe8u);
                    uint32_t ctrl   = m_ldp32(m, x19 + 0xb8u);
                    uint32_t cent   = ((uint64_t)i < (uint64_t)c_cap) ? (c_arr + (uint32_t)i * 0x78u) : c_arr;
                    int32_t  w1     = (int32_t)m_ld32(m, cent);
                    uint32_t nl2    = m_ld32(m, ctrl + 0x18u);
                    uint32_t la2    = m_ldp32(m, ctrl + 0x20u);
                    uint32_t ls2    = ((uint64_t)i < (uint64_t)nl2) ? (la2 + ((uint32_t)i << 4)) : la2;

                    if (w1 >= 100000) {
                        uint32_t obj = m_ldp32(m, ctrl + 0x28u);
                        c->x[0] = (uint64_t)obj;
                        c->x[1] = 0ull;
                        c->x[2] = (uint64_t)(uint32_t)((uint32_t)w1 + 0x7960u);
                        t41_call(c, m_ld64(m, m_ldp32(m, obj) + 0x98u), 0x02f4414cull);
                    } else {
                        uint32_t obj = m_ldp32(m, m_ldp32(m, ls2) + 0x18u);
                        c->x[0] = (uint64_t)obj;
                        c->x[1] = (uint64_t)(uint32_t)w1;
                        t41_call(c, m_ld64(m, m_ldp32(m, obj) + 0x38u), 0x02f44164ull);
                    }
                    uint64_t name_p = c->x[0];
                    m_st64(m, sp_va + 0x10u, str_vtbl);
                    m_st64(m, sp_va + 0x18u, name_p);
                    c->x[0] = (uint64_t)ctrl;
                    c->x[1] = (uint64_t)(sp_va + 0x10u);
                    c->x[2] = (uint64_t)(uint32_t)i;
                    c->x[3] = 0ull;
                    c->x[4] = 0ull;
                    t41_call(c, 0x02f276c0ull, 0x02f4418cull);
                }
                uint64_t pend = m_ld64(m, x28 + 8u);
                if (pend != 0ull) {
                    uint32_t r = m_ldp32(m, m_ldp32(m, x28 + 0x10u) + 8u);
                    uint64_t sptr = (uint64_t)r + (int64_t)(int32_t)m_ld32(m, r + 0x24u)
                                                + (int64_t)(int32_t)m_ld32(m, (uint32_t)pend);
                    m_st64(m, sp_va + 0x10u, str_vtbl);
                    m_st64(m, sp_va + 0x18u, sptr);
                    c->x[0] = m_ld64(m, x19 + 0xb8u);
                    c->x[1] = (uint64_t)(sp_va + 0x10u);
                    c->x[2] = (uint64_t)(uint32_t)i;
                    c->x[3] = 0ull;
                    c->x[4] = 0ull;
                    t41_call(c, 0x02f276c0ull, 0x02f4422cull);
                    m_st64(m, x28 + 8u, 0ull);
                }
            }
        }
        cnt = (int32_t)m_ld32(m, x19 + 0xe0u);
        i++;
    }

    c->sp = saved_sp;
}

// P1.6: 0x02f2ac70 (73i): ASSkelBlender::capturePose
ACNH_HOT void hle_game_02f2ac70(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t x20_64 = c->x[1];
    if (x20_64 == 0ull) return;
    uint32_t x20 = (uint32_t)x20_64;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x90ull);
    c->sp             = (uint64_t)sp_va;

    c->x[0] = x20_64;
    t41_call(c, m_ld64(m, m_ldp32(m, x20) + 0x58u), 0x02f2acacull);
    int32_t n_mdl = (int32_t)(uint32_t)c->x[0];
    if (n_mdl >= 1) {
        for (uint32_t i = 0u; i < (uint32_t)n_mdl; i++) {
            uint32_t cap = m_ld32(m, x19 + 8u);
            uint32_t arr = m_ldp32(m, x19 + 0x10u);
            uint32_t x24 = (i < cap) ? (arr + (i << 4)) : arr;

            c->x[0] = x20_64;
            c->x[1] = (uint64_t)i;
            t41_call(c, m_ld64(m, m_ldp32(m, x20) + 0x60u), 0x02f2ace4ull);
            int32_t n_bone = (int32_t)(uint32_t)c->x[0];
            if (n_bone >= 1) {
                for (uint32_t j = 0u; j < (uint32_t)n_bone; j++) {
                    uint32_t bcap = m_ld32(m, x24);
                    uint32_t barr = m_ldp32(m, x24 + 8u);
                    uint32_t x27  = (j < bcap) ? (barr + j * 0x28u) : barr;

                    c->x[0] = x20_64;
                    c->x[1] = (uint64_t)sp_va;
                    c->x[2] = (uint64_t)(x27 + 0x1cu);
                    c->x[3] = (uint64_t)i;
                    c->x[4] = (uint64_t)j;
                    t41_call(c, m_ld64(m, m_ldp32(m, x20) + 0x78u), 0x02f2ad2cull);

                    m_st32(m, x27 + 0u, m_ld32(m, sp_va + 0x0cu));
                    m_st32(m, x27 + 4u, m_ld32(m, sp_va + 0x1cu));
                    m_st32(m, x27 + 8u, m_ld32(m, sp_va + 0x2cu));

                    float m34[12];
                    for (uint32_t k = 0u; k < 12u; k++) {
                        m34[k] = m_ldf32(m, sp_va + (k << 2));
                    }
                    float q[4];
                    t41_mat34_to_quat_02a3bbb0(c, m34, q);
                    m_stf32(m, x27 + 0x0cu, q[0]);
                    m_stf32(m, x27 + 0x10u, q[1]);
                    m_stf32(m, x27 + 0x14u, q[2]);
                    m_stf32(m, x27 + 0x18u, q[3]);
                }
            }
        }
    }
    m_st8(m, x19 + 0x18u, 1u);
    c->sp = saved_sp;
}

// P1.4: 0x02f23f80 (55i): ASLayer::calcPoseOnly
ACNH_HOT void hle_game_02f23f80(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint64_t x22 = c->x[2];
    uint32_t w21 = (uint32_t)c->x[3];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x60ull);
    c->sp             = (uint64_t)sp_va;

    uint64_t p18 = m_ld64(m, x20 + 0x18u);
    m_st64(m, sp_va + 0x00u, p18);
    m_st64(m, sp_va + 0x08u, (uint64_t)x20);
    m_st32(m, sp_va + 0x10u, 0u);
    m_st64(m, sp_va + 0x18u, (uint64_t)x19); // 0x02f23f84: stp x1, x23, [sp, #0x18] (ASCalcCtx+0x18)

    m_st32(m, x19 + 0x18u, 0u);
    m_st32(m, x19 + 0x30u, 0u);
    m_st64(m, x19 + 0x48u, 0ull);
    m_st32(m, x19 + 0xa0u, 0u);
    m_st64(m, x19 + 0xa8u, m_ld64(m, x20 + 0x90u));
    m_st32(m, x19 + 0x54u, 0u);
    m_st32(m, x19 + 0xb0u, 0u);
    m_st8(m,  x19 + 0x58u, 0u);
    m_st16(m, x19 + 0x50u, 0xffffu);

    uint64_t root = t41_as_get_root_02f2bf10(m, (uint32_t)p18);
    c->x[0] = root;
    c->x[1] = (uint64_t)sp_va;
    c->x[2] = m_ld64(m, x20 + 0x70u);
    t41_call(c, 0x02f3e6b0ull, 0x02f23ff4ull);

    m_st16(m, x20 + 0xb0u, 0xffffu);
    m_st32(m, x20 + 0xb4u, 0u);

    c->x[0] = x22;
    c->x[1] = (uint64_t)x19;
    c->x[2] = (uint64_t)m_ld8(m, x20 + 0xacu);
    t41_call_ext(c, hle_game_02f246a0, 0x02f246a0ull, 0x02f2400cull);

    uint64_t p28 = m_ld64(m, x20 + 0x28u);
    if (p28 != 0ull && (w21 & 1u) != 0u) {
        uint64_t p38 = m_ld64(m, x20 + 0x38u);
        if (p38 == 0ull || (m_ld8(m, (uint32_t)p38 + 0xf0u) & 1u) == 0u) {
            c->x[0] = p28;
            c->x[1] = m_ld64(m, x20 + 0x30u);
            c->x[2] = (uint64_t)x19;
            c->x[3] = m_ld64(m, x20 + 0x40u);
            t41_call_ext(c, hle_game_02f25630, 0x02f25630ull, 0x02f24038ull);
        }
    }

    c->x[0] = m_ld64(m, x20 + 0x40u);
    c->x[1] = (uint64_t)x19;
    t41_call_ext(c, hle_game_02f32f50, 0x02f32f50ull, 0x02f24044ull);

    c->sp = saved_sp;
}

// P1.3: 0x02f23cd0 (169i): ASLayer::update
ACNH_HOT void hle_game_02f23cd0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint64_t x21 = c->x[2];
    uint32_t dt_bits = f32_to_u32(v_get_f32(c, 0u));

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x70ull);
    c->sp             = (uint64_t)sp_va;

    uint64_t p18 = m_ld64(m, x19 + 0x18u);
    m_st64(m, sp_va + 0x10u, p18);
    m_st64(m, sp_va + 0x18u, (uint64_t)x19);
    m_st32(m, sp_va + 0x20u, dt_bits);
    m_st64(m, sp_va + 0x28u, (uint64_t)x20); // 0x02f23cd4: stp x1, x23, [sp, #0x28] (ASCalcCtx+0x18)

    uint32_t w9 = m_ld32(m, x19 + 0xf0u);
    uint32_t w8 = m_ld32(m, x19 + 0xf4u);
    m_st32(m, x19 + 0xf8u, w9);
    if (w9 != 0u && w8 != 0u) {
        m_st32(m, x19 + 0xf0u, 0u);
    } else if (w9 != 1u && w8 != 1u) {
        m_st32(m, x19 + 0xf0u, 1u);
    } else if (w9 != 2u && w8 != 2u) {
        m_st32(m, x19 + 0xf0u, 2u);
    }

    m_st64(m, x20 + 0xa8u, m_ld64(m, x19 + 0x90u));
    m_st32(m, x20 + 0x18u, 0u);
    m_st32(m, x20 + 0x30u, 0u);
    m_st64(m, x20 + 0x48u, 0ull);
    m_st32(m, x20 + 0xa0u, 0u);
    m_st32(m, x20 + 0x54u, 0u);
    m_st32(m, x20 + 0xb0u, 0u);
    m_st8(m,  x20 + 0x58u, 0u);
    m_st16(m, x20 + 0x50u, 0xffffu);

    uint32_t p98 = m_ldp32(m, x19 + 0x98u);
    m_st32(m, p98 + 0xb0u, 0u);
    m_st64(m, p98 + 0x40u, 0ull);
    m_st64(m, p98 + 0x48u, 0ull);
    m_st64(m, p98 + 0x98u, 0ull);
    m_st64(m, p98 + 0x30u, 0ull);
    m_st64(m, p98 + 0x38u, 0ull);
    m_st64(m, p98 + 0xa0u, 0ull);
    m_st64(m, p98 + 0xa8u, 0ull);

    int32_t f0 = (int32_t)m_ld32(m, x19 + 0xf0u);
    m_st32(m, (uint32_t)(x19 + (uint32_t)(f0 << 4) + 0xc0u), 0u);
    m_st16(m, x19 + 0xb0u, 0xffffu);
    m_st32(m, x19 + 0xb4u, 0u);

    uint64_t root = t41_as_get_root_02f2bf10(m, m_ldp32(m, x19 + 0x18u));
    c->x[0] = root;
    c->x[1] = (uint64_t)(sp_va + 0x10u);
    c->x[2] = m_ld64(m, x19 + 0x70u);
    t41_call_ext(c, hle_game_02f3e380, 0x02f3e380ull, 0x02f23db4ull);

    c->x[0] = x21;
    c->x[1] = (uint64_t)x20;
    c->x[2] = (uint64_t)m_ld8(m, x19 + 0xacu);
    t41_call_ext(c, hle_game_02f246a0, 0x02f246a0ull, 0x02f23dc4ull);

    uint64_t p28 = m_ld64(m, x19 + 0x28u);
    if (p28 != 0ull) {
        uint64_t p38 = m_ld64(m, x19 + 0x38u);
        if (p38 == 0ull || (m_ld8(m, (uint32_t)p38 + 0xf0u) & 1u) == 0u) {
            c->x[0] = p28;
            c->x[1] = m_ld64(m, x19 + 0x30u);
            c->x[2] = (uint64_t)x20;
            c->x[3] = m_ld64(m, x19 + 0x40u);
            t41_call_ext(c, hle_game_02f25630, 0x02f25630ull, 0x02f23decull);
        }
    }

    c->x[0] = m_ld64(m, x19 + 0x40u);
    c->x[1] = (uint64_t)x20;
    t41_call_ext(c, hle_game_02f32f50, 0x02f32f50ull, 0x02f23df8ull);

    v_set_u32_zero_hi(c, 0u, m_ld32(m, sp_va + 0x20u));
    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)x20;
    t41_call_ext(c, hle_game_02f236a0, 0x02f236a0ull, 0x02f23e08ull);

    f0 = (int32_t)m_ld32(m, x19 + 0xf0u);
    m_st32(m, (uint32_t)(x19 + (uint32_t)(f0 << 4) + 0xc0u), 0u);

    uint32_t w23 = 0u;
    int32_t  n_act = (int32_t)m_ld32(m, x19 + 0x138u);
    if (n_act >= 1) {
        for (int64_t idx = 0; idx < (int64_t)n_act; ) {
            uint32_t cap = m_ld32(m, x19 + 0x48u);
            uint32_t arr = m_ldp32(m, x19 + 0x50u);
            uint32_t ent = ((uint64_t)idx < (uint64_t)cap) ? (arr + (uint32_t)idx * 0x98u) : arr;
            uint64_t obj = m_ld64(m, ent + 0x70u);
            if (obj != 0ull) {
                if (m_ld32(m, ent + 0x7cu) == m_ld32(m, x19 + 0x78u)) {
                    if ((m_ld8(m, ent + 0x7au) & 8u) == 0u) {
                        int32_t cur_f0 = (int32_t)m_ld32(m, x19 + 0xf0u);
                        c->x[0] = obj;
                        c->x[1] = (uint64_t)(x19 + (uint32_t)(cur_f0 << 4) + 0xc0u);
                        t41_call_ext(c, hle_game_02f37c50, 0x02f37c50ull, 0x02f23e70ull);
                    }
                    w23 = (uint32_t)idx;
                } else {
                    c->x[0] = obj;
                    c->x[1] = (uint64_t)(sp_va + 0x10u);
                    c->x[2] = (uint64_t)ent;
                    t41_call_ext(c, hle_game_02f34b80, 0x02f34b80ull, 0x02f23e84ull);
                    c->x[0] = (uint64_t)ent;
                    c->x[1] = 0ull;
                    c->x[2] = 0ull;
                    t41_call_ext(c, hle_game_02f38790, 0x02f38790ull, 0x02f23e94ull);
                }
            }
            n_act = (int32_t)m_ld32(m, x19 + 0x138u);
            idx++;
        }
    }

    m_st32(m, x19 + 0x138u, w23 + 1u);
    uint64_t dbg = m_ld64(m, x19 + 0x38u);
    if (dbg != 0ull && (m_ld8(m, (uint32_t)dbg + 0xdcu) & 1u) != 0u) {
        c->x[0] = m_ld64(m, x19 + 0x98u);
        c->x[1] = dbg;
        c->x[2] = (uint64_t)m_ld8(m, x19 + 0xacu);
        t41_call(c, 0x02f2a0c0ull, 0x02f23eccull);

        uint64_t name_p = m_ld64(m, x19 + 0x10u);
        uint8_t  nul_ch = m_ld8(m, m_ldp32(m, 0x042d0660u));
        if (m_ld8(m, (uint32_t)name_p) != nul_ch) {
            uint64_t str_vtbl = m_ld64(m, 0x042d0668u) + 0x10ull;
            m_st64(m, sp_va + 0x00u, str_vtbl);
            m_st64(m, sp_va + 0x08u, name_p);
            c->x[0] = m_ld64(m, x19 + 0x38u);
            c->x[1] = (uint64_t)m_ld8(m, x19 + 0xacu);
            c->x[2] = (uint64_t)sp_va;
            t41_call(c, 0x02f442c0ull, 0x02f23f08ull);
        }

        uint64_t p28_2 = m_ld64(m, x19 + 0x28u);
        if (p28_2 != 0ull) {
            c->x[0] = m_ld64(m, x19 + 0x38u);
            c->x[1] = (uint64_t)m_ld8(m, x19 + 0xacu);
            c->x[2] = p28_2 + 0x0cull;
            c->x[3] = p28_2 + 0x18ull;
            t41_call(c, 0x02f43f40ull, 0x02f23f24ull);
        }
    }

    uint32_t gen = m_ld32(m, x19 + 0x78u);
    m_st32(m, x19 + 0x78u, (gen == 0xffffffffu) ? 1u : (gen + 1u));
    m_st32(m, x19 + 0x68u, m_ld32(m, x19 + 0x68u) | 4u);

    c->sp = saved_sp;
}

// Exact ARM64 1-based min-heap heapsort (descending order) for 0x02f24910
static float t41_skel_key(const uint8_t *m, uint32_t ptr, float c100) {
    return (m_ld8(m, ptr + 0x1au) != 0u) ? c100 : m_ldf32(m, ptr + 0x14u);
}

static void t41_heapsort_skel(uint8_t *m, uint32_t arr_va, int32_t n, float c100) {
    if (n <= 1) return;
    // Build min-heap
    for (int32_t start = n >> 1; start > 0; start--) {
        int32_t cur = start;
        uint64_t val = m_ld64(m, arr_va + (uint32_t)((start - 1) << 3));
        int32_t child = cur << 1;
        while (child <= n) {
            if (child < n) {
                uint32_t p_l = m_ldp32(m, arr_va + (uint32_t)((child - 1) << 3));
                uint32_t p_r = m_ldp32(m, arr_va + (uint32_t)(child << 3));
                if (t41_skel_key(m, p_l, c100) > t41_skel_key(m, p_r, c100)) {
                    child |= 1;
                }
            }
            uint64_t ch_val = m_ld64(m, arr_va + (uint32_t)((child - 1) << 3));
            if (!(t41_skel_key(m, (uint32_t)val, c100) > t41_skel_key(m, (uint32_t)ch_val, c100))) {
                break;
            }
            m_st64(m, arr_va + (uint32_t)((cur - 1) << 3), ch_val);
            cur = child;
            child = cur << 1;
        }
        m_st64(m, arr_va + (uint32_t)((cur - 1) << 3), val);
    }
    // Extract elements
    for (int32_t sz = n; sz >= 2; sz--) {
        int32_t last = sz - 1;
        uint64_t top = m_ld64(m, arr_va);
        uint64_t val = m_ld64(m, arr_va + (uint32_t)(last << 3));
        m_st64(m, arr_va + (uint32_t)(last << 3), top);
        int32_t cur = 1;
        if (sz > 2) {
            int32_t child = 2;
            while (child < sz) {
                if (child < last) {
                    uint32_t p_l = m_ldp32(m, arr_va + (uint32_t)((child - 1) << 3));
                    uint32_t p_r = m_ldp32(m, arr_va + (uint32_t)(child << 3));
                    if (t41_skel_key(m, p_l, c100) > t41_skel_key(m, p_r, c100)) {
                        child |= 1;
                    }
                }
                uint64_t ch_val = m_ld64(m, arr_va + (uint32_t)((child - 1) << 3));
                if (!(t41_skel_key(m, (uint32_t)val, c100) > t41_skel_key(m, (uint32_t)ch_val, c100))) {
                    break;
                }
                m_st64(m, arr_va + (uint32_t)((cur - 1) << 3), ch_val);
                cur = child;
                child = cur << 1;
            }
        }
        m_st64(m, arr_va + (uint32_t)((cur - 1) << 3), val);
    }
}

static void t41_heapsort_mat(uint8_t *m, uint32_t arr_va, int32_t n) {
    if (n <= 1) return;
    for (int32_t start = n >> 1; start > 0; start--) {
        int32_t cur = start;
        uint64_t val = m_ld64(m, arr_va + (uint32_t)((start - 1) << 3));
        int32_t child = cur << 1;
        while (child <= n) {
            if (child < n) {
                uint32_t p_l = m_ldp32(m, arr_va + (uint32_t)((child - 1) << 3));
                uint32_t p_r = m_ldp32(m, arr_va + (uint32_t)(child << 3));
                if (m_ldf32(m, p_l + 0x0cu) > m_ldf32(m, p_r + 0x0cu)) {
                    child |= 1;
                }
            }
            uint64_t ch_val = m_ld64(m, arr_va + (uint32_t)((child - 1) << 3));
            if (!(m_ldf32(m, (uint32_t)val + 0x0cu) > m_ldf32(m, (uint32_t)ch_val + 0x0cu))) {
                break;
            }
            m_st64(m, arr_va + (uint32_t)((cur - 1) << 3), ch_val);
            cur = child;
            child = cur << 1;
        }
        m_st64(m, arr_va + (uint32_t)((cur - 1) << 3), val);
    }
    for (int32_t sz = n; sz >= 2; sz--) {
        int32_t last = sz - 1;
        uint64_t top = m_ld64(m, arr_va);
        uint64_t val = m_ld64(m, arr_va + (uint32_t)(last << 3));
        m_st64(m, arr_va + (uint32_t)(last << 3), top);
        int32_t cur = 1;
        if (sz > 2) {
            int32_t child = 2;
            while (child < sz) {
                if (child < last) {
                    uint32_t p_l = m_ldp32(m, arr_va + (uint32_t)((child - 1) << 3));
                    uint32_t p_r = m_ldp32(m, arr_va + (uint32_t)(child << 3));
                    if (m_ldf32(m, p_l + 0x0cu) > m_ldf32(m, p_r + 0x0cu)) {
                        child |= 1;
                    }
                }
                uint64_t ch_val = m_ld64(m, arr_va + (uint32_t)((child - 1) << 3));
                if (!(m_ldf32(m, (uint32_t)val + 0x0cu) > m_ldf32(m, (uint32_t)ch_val + 0x0cu))) {
                    break;
                }
                m_st64(m, arr_va + (uint32_t)((cur - 1) << 3), ch_val);
                cur = child;
                child = cur << 1;
            }
        }
        m_st64(m, arr_va + (uint32_t)((cur - 1) << 3), val);
    }
}

// P1.5: 0x02f24910 (766i): ASClipList::applyToBlender
ACNH_HOT void hle_game_02f24910(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint32_t x26 = (uint32_t)c->x[2];
    uint32_t out_skel = (uint32_t)c->x[3];
    uint32_t out_vis  = (uint32_t)c->x[4];
    uint32_t out_mat  = (uint32_t)c->x[5];
    uint32_t x25      = (uint32_t)c->x[6];
    uint32_t res_h    = (uint32_t)c->x[7];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x1c0ull);
    c->sp             = (uint64_t)sp_va;

    // 1) Reset skeletal mode on blender & event list
    c->x[0] = (uint64_t)x20;
    c->x[1] = 0ull;
    t41_call(c, m_ld64(m, m_ldp32(m, x20) + 0xe0u), 0x02f24968ull);
    if (x25 != 0u) {
        m_st32(m, x25 + 0x90u, 0u);
    }

    // 2) Query max skeletal slots
    c->x[0] = (uint64_t)x20;
    c->x[1] = 0ull;
    t41_call(c, m_ld64(m, m_ldp32(m, x20) + 0xa0u), 0x02f24984ull);
    int32_t max_skel = (int32_t)(uint32_t)c->x[0];
    int32_t cnt_skel = (int32_t)m_ld32(m, x21);

    if (cnt_skel > max_skel) {
        if (m_ld32(m, m_ldp32(m, m_ldp32(m, 0x042d4110u)) + 0xccu) == 1u) {
            t41_as_format_name_cold(c, sp_va + 0x30u, res_h, 0x02f24a38ull);
        }
        int32_t cur_cnt = (int32_t)m_ld32(m, x21);
        float c100 = m_ldf32(m, 0x039d6408u); // 100.0f
        if (cur_cnt > 1) {
            t41_heapsort_skel(m, m_ldp32(m, x21 + 8u), cur_cnt, c100);
        }

        float layer_w[32];
        memset(layer_w, 0, sizeof(layer_w));
        if (max_skel >= 1) {
            for (uint32_t i = 0u; i < (uint32_t)max_skel; i++) {
                uint32_t c_n = m_ld32(m, x21);
                uint32_t ent = (i < c_n) ? m_ldp32(m, m_ldp32(m, x21 + 8u) + (i << 3)) : 0u;
                uint32_t lid = (uint32_t)m_ld8(m, ent);
                uint32_t slot = (lid < 32u) ? lid : 0u;
                layer_w[slot] = m_ldf32(m, ent + 0x14u) + layer_w[slot];
                m_st16(m, ent + 6u, (uint16_t)i);
                m_st8(m,  ent + 0x1bu, 1u);
            }
        }
        for (int32_t i = max_skel; i < cnt_skel; i++) {
            uint32_t ent = m_ldp32(m, m_ldp32(m, x21 + 8u) + (uint32_t)(i << 3));
            m_st8(m, ent + 0x1bu, 0u);
        }
        if (max_skel >= 1) {
            for (uint32_t i = 0u; i < (uint32_t)max_skel; i++) {
                uint32_t c_n = m_ld32(m, x21);
                uint32_t ent = (i < c_n) ? m_ldp32(m, m_ldp32(m, x21 + 8u) + (i << 3)) : 0u;
                uint32_t lid = (uint32_t)m_ld8(m, ent);
                uint32_t n_lay = m_ld32(m, x26 + 0x18u);
                uint32_t larr  = m_ldp32(m, x26 + 0x20u);
                uint32_t lay   = m_ldp32(m, (n_lay > lid) ? (larr + (lid << 4)) : larr);
                uint32_t slot  = (lid < 32u) ? lid : 0u;
                float    s1    = m_ldf32(m, ent + 0x10u);
                float    s0    = m_ldf32(m, ent + 0x14u);
                float    w_nrm = s0 / layer_w[slot];

                uint64_t p_lnk = m_ld64(m, ent + 8u);
                uint32_t w5    = (p_lnk != 0ull) ? (uint32_t)m_ld16(m, (uint32_t)p_lnk + 6u) : 0xffffu;
                uint32_t w4    = (m_ld8(m, ent + 0x18u) != 0u) ? 1u : 0u;

                v_setf32_zero_hi(c, 0u, w_nrm);
                v_setf32_zero_hi(c, 1u, s1);
                c->x[0] = (uint64_t)x20;
                c->x[1] = (uint64_t)i;
                c->x[2] = (uint64_t)m_ld16(m, ent + 2u);
                c->x[3] = m_ld64(m, m_ldp32(m, lay + 0x90u) + 0x18u);
                c->x[4] = (uint64_t)w4;
                c->x[5] = (uint64_t)w5;
                t41_call(c, m_ld64(m, m_ldp32(m, x20) + 0x30u), 0x02f24df8ull);

                int16_t s4 = (int16_t)m_ld16(m, ent + 4u);
                if (s4 >= 0) {
                    c->x[0] = (uint64_t)x20;
                    c->x[1] = 1ull;
                    t41_call(c, m_ld64(m, m_ldp32(m, x20) + 0xe0u), 0x02f24e14ull);
                    int32_t ec = (int32_t)m_ld32(m, x25 + 0x90u);
                    if (ec <= 0x17) {
                        uint8_t  b19 = m_ld8(m, ent + 0x19u);
                        uint16_t h04 = m_ld16(m, ent + 4u);
                        m_st32(m, x25 + 0x90u, (uint32_t)(ec + 1));
                        uint32_t dst = ((uint32_t)ec < 0x18u) ? (x25 + (uint32_t)ec * 6u) : x25;
                        m_st16(m, dst + 0u, (uint16_t)i);
                        m_st16(m, dst + 2u, h04);
                        m_st8(m,  dst + 4u, b19);
                    }
                }
                // fcmp [lay+0xb4], w_nrm; b.hi skip -> update if !(cur > w_nrm) && [ent+1] == 0
                if (m_ldf32(m, lay + 0xb4u) <= w_nrm && m_ld8(m, ent + 1u) == 0u) {
                    m_st16(m, lay + 0xb0u, (uint16_t)i);
                    m_stf32(m, lay + 0xb4u, w_nrm);
                }
            }
        }
    } else if (cnt_skel >= 1) {
        uint32_t c_n = (uint32_t)cnt_skel;
        for (uint32_t i = 0u; i < (uint32_t)cnt_skel; i++) {
            if (i != 0u) c_n = m_ld32(m, x21);
            uint32_t ent = (i < c_n) ? m_ldp32(m, m_ldp32(m, x21 + 8u) + (i << 3)) : 0u;
            uint32_t lid = (uint32_t)m_ld8(m, ent);
            uint32_t n_lay = m_ld32(m, x26 + 0x18u);
            uint32_t larr  = m_ldp32(m, x26 + 0x20u);
            uint32_t lay   = m_ldp32(m, (n_lay > lid) ? (larr + (lid << 4)) : larr);

            float    s1    = m_ldf32(m, ent + 0x10u);
            float    s0    = m_ldf32(m, ent + 0x14u);
            uint64_t p_lnk = m_ld64(m, ent + 8u);
            uint32_t w5    = (p_lnk != 0ull) ? (uint32_t)m_ld16(m, (uint32_t)p_lnk + 6u) : 0xffffu;
            uint32_t w4    = (m_ld8(m, ent + 0x18u) != 0u) ? 1u : 0u;

            v_setf32_zero_hi(c, 0u, s0);
            v_setf32_zero_hi(c, 1u, s1);
            c->x[0] = (uint64_t)x20;
            c->x[1] = (uint64_t)i;
            c->x[2] = (uint64_t)m_ld16(m, ent + 2u);
            c->x[3] = m_ld64(m, m_ldp32(m, lay + 0x90u) + 0x18u);
            c->x[4] = (uint64_t)w4;
            c->x[5] = (uint64_t)w5;
            t41_call(c, m_ld64(m, m_ldp32(m, x20) + 0x30u), 0x02f24f2cull);

            int16_t s4 = (int16_t)m_ld16(m, ent + 4u);
            if (s4 >= 0) {
                c->x[0] = (uint64_t)x20;
                c->x[1] = 1ull;
                t41_call(c, m_ld64(m, m_ldp32(m, x20) + 0xe0u), 0x02f24f48ull);
                int32_t ec = (int32_t)m_ld32(m, x25 + 0x90u);
                if (ec <= 0x17) {
                    uint8_t  b19 = m_ld8(m, ent + 0x19u);
                    uint16_t h04 = m_ld16(m, ent + 4u);
                    m_st32(m, x25 + 0x90u, (uint32_t)(ec + 1));
                    uint32_t dst = ((uint32_t)ec < 0x18u) ? (x25 + (uint32_t)ec * 6u) : x25;
                    m_st16(m, dst + 0u, (uint16_t)i);
                    m_st16(m, dst + 2u, h04);
                    m_st8(m,  dst + 4u, b19);
                }
            }
            float w_cur = m_ldf32(m, ent + 0x14u);
            if (m_ldf32(m, lay + 0xb4u) <= w_cur && m_ld8(m, ent + 1u) == 0u) {
                m_st16(m, lay + 0xb0u, (uint16_t)i);
                m_st32(m, lay + 0xb4u, m_ld32(m, ent + 0x14u));
            }
            m_st8(m, ent + 0x1bu, 1u);
        }
    }
    m_st32(m, out_skel, (uint32_t)((cnt_skel < max_skel) ? cnt_skel : max_skel));

    // 3) Visibility / parameter animations at [x21 + 0x1420]
    int32_t cnt_vis = (int32_t)m_ld32(m, x21 + 0x1420u);
    int32_t out_vis_v = cnt_vis;
    if (cnt_vis >= 1) {
        uint32_t c_n = (uint32_t)cnt_vis;
        for (int64_t i = 0; i < (int64_t)cnt_vis; i++) {
            if (i != 0) c_n = m_ld32(m, x21 + 0x1420u);
            uint32_t ent = ((uint64_t)i < (uint64_t)c_n)
                               ? m_ldp32(m, m_ldp32(m, x21 + 0x1428u) + ((uint32_t)i << 3))
                               : 0u;
            uint32_t kind = (uint32_t)m_ld8(m, ent + 1u);
            c->x[0] = (uint64_t)x20;
            c->x[1] = (uint64_t)kind;
            t41_call(c, m_ld64(m, m_ldp32(m, x20) + 0xa0u), 0x02f25030ull);
            int32_t lim = (int32_t)(uint32_t)c->x[0];
            if (i >= (int64_t)lim) {
                t41_as_format_name_cold(c, sp_va + 0x30u, res_h, 0x02f250e8ull);
                c->x[0] = (uint64_t)x20;
                c->x[1] = (uint64_t)kind;
                t41_call(c, m_ld64(m, m_ldp32(m, x20) + 0xa0u), 0x02f250fcull);
                out_vis_v = (int32_t)(uint32_t)c->x[0];
                break;
            }
            v_set_u32_zero_hi(c, 0u, m_ld32(m, ent + 4u));
            c->x[0] = (uint64_t)x20;
            c->x[1] = (uint64_t)kind;
            c->x[2] = (uint64_t)(uint32_t)i;
            c->x[3] = (uint64_t)m_ld16(m, ent + 2u);
            t41_call(c, m_ld64(m, m_ldp32(m, x20) + 0x38u), 0x02f25058ull);
        }
    }
    m_st32(m, out_vis, (uint32_t)out_vis_v);

    // 4) Material / type-3 animations at [x21 + 0x1840]
    c->x[0] = (uint64_t)x20;
    c->x[1] = 3ull;
    t41_call(c, m_ld64(m, m_ldp32(m, x20) + 0xa0u), 0x02f25118ull);
    int32_t max_mat = (int32_t)(uint32_t)c->x[0];
    int32_t cnt_mat = (int32_t)m_ld32(m, x21 + 0x1840u);

    if (cnt_mat > max_mat) {
        if (m_ld32(m, m_ldp32(m, m_ldp32(m, 0x042d4110u)) + 0xd0u) == 1u) {
            t41_as_format_name_cold(c, sp_va + 0x30u, res_h, 0x02f251bcull);
        }
        int32_t cur_cnt = (int32_t)m_ld32(m, x21 + 0x1840u);
        if (cur_cnt > 1) {
            t41_heapsort_mat(m, m_ldp32(m, x21 + 0x1848u), cur_cnt);
        }
        float layer_w[32];
        memset(layer_w, 0, sizeof(layer_w));
        if (max_mat >= 1) {
            for (uint32_t i = 0u; i < (uint32_t)max_mat; i++) {
                uint32_t c_n = m_ld32(m, x21 + 0x1840u);
                uint32_t ent = (i < c_n) ? m_ldp32(m, m_ldp32(m, x21 + 0x1848u) + (i << 3)) : 0u;
                uint32_t lid = (uint32_t)m_ld8(m, ent);
                uint32_t slot = (lid < 32u) ? lid : 0u;
                layer_w[slot] = m_ldf32(m, ent + 0x0cu) + layer_w[slot];
                m_st16(m, ent + 4u, (uint16_t)i);
                m_st8(m,  ent + 0x10u, 1u);
            }
        }
        for (int32_t i = max_mat; i < cnt_mat; i++) {
            uint32_t ent = m_ldp32(m, m_ldp32(m, x21 + 0x1848u) + (uint32_t)(i << 3));
            m_st8(m, ent + 0x10u, 0u);
        }
        if (max_mat >= 1) {
            for (uint32_t i = 0u; i < (uint32_t)max_mat; i++) {
                uint32_t ent = m_ldp32(m, m_ldp32(m, x21 + 0x1848u) + (i << 3));
                uint32_t lid = (uint32_t)m_ld8(m, ent);
                uint32_t slot = (lid < 32u) ? lid : 0u;
                float s1 = m_ldf32(m, ent + 8u);
                float s0 = m_ldf32(m, ent + 0x0cu) / layer_w[slot];
                v_setf32_zero_hi(c, 0u, s0);
                v_setf32_zero_hi(c, 1u, s1);
                c->x[0] = (uint64_t)x20;
                c->x[1] = (uint64_t)i;
                c->x[2] = (uint64_t)m_ld16(m, ent + 2u);
                t41_call(c, m_ld64(m, m_ldp32(m, x20) + 0x40u), 0x02f2545cull);
            }
        }
    } else if (cnt_mat >= 1) {
        uint32_t c_n = (uint32_t)cnt_mat;
        for (uint32_t i = 0u; i < (uint32_t)cnt_mat; i++) {
            if (i != 0u) c_n = m_ld32(m, x21 + 0x1840u);
            uint32_t ent = (i < c_n) ? m_ldp32(m, m_ldp32(m, x21 + 0x1848u) + (i << 3)) : 0u;
            v_set_u32_zero_hi(c, 0u, m_ld32(m, ent + 0x0cu));
            v_set_u32_zero_hi(c, 1u, m_ld32(m, ent + 8u));
            c->x[0] = (uint64_t)x20;
            c->x[1] = (uint64_t)i;
            c->x[2] = (uint64_t)m_ld16(m, ent + 2u);
            t41_call(c, m_ld64(m, m_ldp32(m, x20) + 0x40u), 0x02f254ccull);
            m_st8(m, ent + 0x10u, 1u);
        }
    }
    m_st32(m, out_mat, (uint32_t)((cnt_mat < max_mat) ? cnt_mat : max_mat));

    c->sp = saved_sp;
}

// P1.2: 0x02f27850 (173i): ASController::calcImpl
ACNH_HOT void hle_game_02f27850(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w1  = (uint32_t)c->x[1];
    int32_t  w2  = (int32_t)(uint32_t)c->x[2];
    uint32_t dt_bits = f32_to_u32(v_get_f32(c, 0u));

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x60ull);
    c->sp             = (uint64_t)sp_va;

    uint32_t x20 = x19 + 0x88u;
    uint32_t w21 = 0u;
    int32_t  n_lay = (int32_t)m_ld32(m, x19 + 0x18u);

    if (n_lay >= 1) {
        if ((w1 & 1u) != 0u) {
            uint32_t neg_flag = (w2 < 0) ? 1u : 0u;
            for (int64_t i = 0; i < (int64_t)n_lay; ) {
                uint32_t larr = m_ldp32(m, x19 + 0x20u);
                uint32_t lsl  = ((uint64_t)i < (uint64_t)(uint32_t)n_lay) ? (larr + ((uint32_t)i << 4)) : larr;
                uint32_t eq_f = ((uint64_t)(uint32_t)w2 == (uint64_t)i) ? 1u : 0u;
                c->x[0] = m_ld64(m, lsl);
                c->x[1] = m_ld64(m, x19 + 0x38u);
                c->x[2] = (uint64_t)x20;
                c->x[3] = (uint64_t)(neg_flag | eq_f);
                hle_game_02f23f80(c);
                n_lay = (int32_t)m_ld32(m, x19 + 0x18u);
                i++;
            }
        } else {
            uint64_t x1_cur = m_ld64(m, x19 + 0x38u);
            for (int64_t i = 0; i < (int64_t)n_lay; ) {
                uint32_t larr = m_ldp32(m, x19 + 0x20u);
                uint32_t lsl  = ((uint64_t)i < (uint64_t)(uint32_t)n_lay) ? (larr + ((uint32_t)i << 4)) : larr;
                v_set_u32_zero_hi(c, 0u, dt_bits);
                c->x[0] = m_ld64(m, lsl);
                c->x[1] = x1_cur;
                c->x[2] = (uint64_t)x20;
                hle_game_02f23cd0(c);
                x1_cur = m_ld64(m, x19 + 0x38u);
                w21 |= (uint32_t)(m_ld8(m, (uint32_t)x1_cur + 0xb0u) & 1u);
                n_lay = (int32_t)m_ld32(m, x19 + 0x18u);
                i++;
            }
        }
    }

    m_st64(m, sp_va + 0x18u, 0ull);
    m_st32(m, sp_va + 0x0cu, 0u);

    c->x[0] = (uint64_t)x20;
    c->x[1] = m_ld64(m, x19 + 0x28u);
    c->x[2] = (uint64_t)x19;
    c->x[3] = (uint64_t)(sp_va + 0x1cu);
    c->x[4] = (uint64_t)(sp_va + 0x18u);
    c->x[5] = (uint64_t)(sp_va + 0x0cu);
    c->x[6] = m_ld64(m, x19 + 0x68u);
    c->x[7] = m_ld64(m, x19 + 0x50u);
    hle_game_02f24910(c);

    uint64_t cb = m_ld64(m, x19 + 0x1cf0u);
    if (cb != 0ull) {
        c->x[0] = cb;
        c->x[1] = (uint64_t)(sp_va + 0x1cu);
        c->x[2] = (uint64_t)(sp_va + 0x18u);
        t41_call(c, m_ld64(m, m_ldp32(m, (uint32_t)cb)), 0x02f27988ull);
    }

    // Clear excess blender slots for channels 0, 1, 3
    uint32_t c0 = m_ld32(m, sp_va + 0x1cu);
    uint32_t p0 = m_ld32(m, x19 + 0x58u);
    if ((int32_t)c0 < (int32_t)p0) {
        uint32_t bld = m_ldp32(m, x19 + 0x28u);
        c->x[0] = (uint64_t)bld;
        c->x[1] = 0ull;
        c->x[2] = (uint64_t)c0;
        c->x[3] = (uint64_t)p0;
        t41_call(c, m_ld64(m, m_ldp32(m, bld) + 0x48u), 0x02f279acull);
        c0 = m_ld32(m, sp_va + 0x1cu);
    }
    m_st32(m, x19 + 0x58u, c0);

    uint32_t c1 = m_ld32(m, sp_va + 0x18u);
    uint32_t p1 = m_ld32(m, x19 + 0x5cu);
    if ((int32_t)c1 < (int32_t)p1) {
        uint32_t bld = m_ldp32(m, x19 + 0x28u);
        c->x[0] = (uint64_t)bld;
        c->x[1] = 1ull;
        c->x[2] = (uint64_t)c1;
        c->x[3] = (uint64_t)p1;
        t41_call(c, m_ld64(m, m_ldp32(m, bld) + 0x48u), 0x02f279d8ull);
        c1 = m_ld32(m, sp_va + 0x18u);
    }
    m_st32(m, x19 + 0x5cu, c1);

    uint32_t c3 = m_ld32(m, sp_va + 0x0cu);
    uint32_t p3 = m_ld32(m, x19 + 0x60u);
    if ((int32_t)c3 < (int32_t)p3) {
        uint32_t bld = m_ldp32(m, x19 + 0x28u);
        c->x[0] = (uint64_t)bld;
        c->x[1] = 3ull;
        c->x[2] = (uint64_t)c3;
        c->x[3] = (uint64_t)p3;
        t41_call(c, m_ld64(m, m_ldp32(m, bld) + 0x48u), 0x02f27a1cull);
        c3 = m_ld32(m, sp_va + 0x0cu);
    }
    m_st32(m, x19 + 0x60u, c3);

    if ((w21 & 1u) != 0u) {
        c->x[1] = m_ld64(m, x19 + 0x28u);
        c->x[0] = m_ld64(m, x19 + 0x30u);
        hle_game_02f2ac70(c);
    }

    // Return nodes to 3 intrusive free lists
    static const uint32_t kPoolOff[3] = { 0x88u, 0x14a8u, 0x18c8u };
    for (uint32_t p = 0u; p < 3u; p++) {
        uint32_t base = x19 + kPoolOff[p];
        int32_t  cnt  = (int32_t)m_ld32(m, base);
        if (cnt >= 1) {
            uint64_t head = m_ld64(m, base + 0x10u);
            for (int64_t i = 0; i < (int64_t)cnt; ) {
                uint32_t arr  = m_ldp32(m, base + 0x08u);
                uint64_t node = m_ld64(m, arr + ((uint32_t)i << 3));
                m_st64(m, (uint32_t)node, head);
                cnt = (int32_t)m_ld32(m, base);
                head = node;
                m_st64(m, base + 0x10u, node);
                i++;
            }
        }
        m_st32(m, base, 0u);
    }
    m_st16(m, x19 + 0x1ce8u, 0u);

    c->sp = saved_sp;
}

// P1.1: 0x02f27c00 (31i): ASController::calc
ACNH_HOT void hle_game_02f27c00(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19     = (uint32_t)c->x[0];
    uint32_t dt_bits = f32_to_u32(v_get_f32(c, 0u));

    uint64_t dbg = m_ld64(m, x19 + 0x40u);
    if (dbg != 0ull) {
        c->x[0] = dbg;
        hle_game_02f44020(c);
        uint32_t dbg2 = m_ldp32(m, x19 + 0x40u);
        float ovr = m_ldf32(m, dbg2 + 0xc8u);
        if (ovr > 0.0f) {
            dt_bits = f32_to_u32(ovr);
        }
    }
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_I_HOOKS)
    else if (t41_va_ok((uint64_t)x19, 0x48u)) {
        // Wave I W2: Conserved-dt off-screen Villager ASController throttle.
        // Binary-proven pointer chain:
        //   ASController[+0x28] -> blender (vtbl 0x0415a2d0) [+0x08] -> gsys::Model
        //   [+0x50] -> anim_mgr [+0xc0] -> mc_cb (vtbl 0x04022558) [+0x08] -> ModelComponent
        //   (verified [mc+0x8a8] == model) -> actor_va = [mc+0x48], mc_flags = [mc+0x8f8].
        // STRICT Player shield: never throttle/bank Player (pid == 1).
        // Always invoke even when visible so banked_dt flushes immediately on frustum entry.
        uint64_t blender = m_ld64(m, x19 + 0x28u);
        if (t41_va_ok(blender, 0x10u) && m_ld64(m, (uint32_t)blender) == 0x0415a2d0ull) {
            uint64_t model = m_ld64(m, (uint32_t)blender + 0x08u);
            if (t41_va_ok(model, 0x58u)) {
                uint64_t anim_mgr = m_ld64(m, (uint32_t)model + 0x50u);
                if (t41_va_ok(anim_mgr, 0xc8u)) {
                    uint64_t mc_cb = m_ld64(m, (uint32_t)anim_mgr + 0xc0u);
                    if (t41_va_ok(mc_cb, 0x10u) && m_ld64(m, (uint32_t)mc_cb) == 0x04022558ull) {
                        uint64_t mc = m_ld64(m, (uint32_t)mc_cb + 0x08u);
                        if (t41_va_ok(mc, 0x900u) && m_ld64(m, (uint32_t)mc + 0x8a8u) == model) {
                            uint64_t actor_va = m_ld64(m, (uint32_t)mc + 0x48u);
                            if (t41_va_ok(actor_va, 0x160u) &&
                                m_ld32(m, (uint32_t)actor_va + 0x15cu) != 1u &&
                                m_ld64(m, (uint32_t)actor_va) != 0x040e3578ull) {
                                uint32_t a32 = (uint32_t)actor_va;
                                uint32_t pid = m_ld32(m, a32 + 0x15cu);
                                uint32_t mc_flags = m_ld32(m, (uint32_t)mc + 0x8f8u);
                                float in_dt = u32_to_f32(dt_bits);
                                float out_dt = in_dt;
                                bool as_skipped = false;
                                uint32_t cur_frame = 0u;
                                uint32_t prev_frame = 0u;
                                if (pid == 5u || pid == 6u || pid == 25u) {
                                    as_skipped = acnh_perf_villager_as_conserved_dt(
                                        m, actor_va, mc_flags, in_dt, &out_dt);
                                    if (acnh_perf_dense_island_active()) {
                                        cur_frame = acnh_perf_get_frame_count32();
                                        if (cur_frame != 0u) {
                                            uint32_t slot = ((a32 >> 6) ^ (a32 >> 12)) & 63u;
                                            t41_as_lock();
                                            T41AsLastFrameEntry *e = &s_t41_as_last_frame[slot];
                                            if (e->actor_va == a32) {
                                                prev_frame = e->last_frame;
                                            }
                                            e->actor_va   = a32;
                                            e->last_frame = cur_frame;
                                            t41_as_unlock();
                                        }
                                    }
                                    if (as_skipped) {
                                        return;
                                    }
                                    // Wave N N2 + Q10.5 Mode A dt-conservation: handles both frame-unit dt=1.0f
                                    // (real ACNH ASController) and seconds-unit dt=1/30f (unit tests).
                                    bool in_dt_frame = (isfinite(in_dt) && in_dt >= 0.99f && in_dt <= 1.01f);
                                    bool in_dt_sec   = (isfinite(in_dt) && in_dt > 0.0f && in_dt <= (1.0f / 30.0f + 1e-6f));
                                    if (out_dt == in_dt &&
                                        cur_frame != 0u &&
                                        prev_frame != 0u &&
                                        (cur_frame - prev_frame) == 2u &&
                                        (((a32 >> 6) + (cur_frame - 1u)) & 1u) != 0u &&
                                        acnh_perf_cpu_gov_level() >= 2u &&
                                        (in_dt_frame || in_dt_sec)) {
                                        float cap = in_dt_frame ? 6.0f : 0.25f;
                                        float doubled = in_dt * 2.0f;
                                        out_dt = (doubled > cap) ? cap : doubled;
                                    }
                                } else if (pid != 1u && (pid < 101u || pid > 125u) && pid != 157u &&
                                           pid != 84u && pid != 134u &&
                                           m_ld64(m, a32) != 0x040313d0ull &&
                                           !(m_ld64(m, a32) == 0x04060418ull &&
                                             t41_va_ok((uint64_t)a32, 0x29cu) &&
                                             (m_ld32(m, a32 + 0x294u) != 0u ||
                                              (m_ld8(m, a32 + 0x29bu) & 0x0bu) != 0u))) {
                                    // Wave Q8 Rank 8 + Q10.5: Off-screen conserved-dt ASController (6 Hz / 5*dt)
                                    // for ALL non-Player, non-Insect animated actors (trees, furniture, fish, props).
                                    // Handles both ACNH frame-unit dt=1.0f (data[0x0415a580]) and seconds-unit 1/30f!
                                    bool in_dt_frame = (isfinite(in_dt) && in_dt >= 0.99f && in_dt <= 1.01f);
                                    bool in_dt_sec   = (isfinite(in_dt) && in_dt > 0.0f && in_dt <= (1.0f / 30.0f + 1e-6f));
                                    bool offscreen_elig =
                                        ((mc_flags & 0x600u) == 0u &&
                                         (in_dt_frame || in_dt_sec) &&
                                         acnh_perf_is_offscreen_cosmetic_skip(m, actor_va, mc_flags));
                                    uint32_t slot     = ((a32 >> 6) ^ (a32 >> 13)) & 63u;
                                    uint32_t slot_w   = slot >> 5;
                                    uint32_t slot_bit = 1u << (slot & 31u);
                                    if (offscreen_elig ||
                                        (__atomic_load_n(&s_t41_other_slot_has_dt[slot_w], __ATOMIC_RELAXED) & slot_bit) != 0u) {
                                        uint32_t fnow = acnh_perf_get_frame_count32();
                                        float    consumed_dt = 0.0f;
                                        t41_as_lock();
                                        T41OtherAsBankEntry *oe = &s_t41_other_as_bank[slot];
                                        if (!offscreen_elig) {
                                            // Instant banked-dt flush on frustum re-entry, approach, cutscene, or cam cut!
                                            if (oe->actor_va == a32 && oe->pending_dt > 0.0f) {
                                                consumed_dt    = oe->pending_dt;
                                                oe->pending_dt = 0.0f;
                                                oe->last_frame = fnow;
                                                __atomic_store_n(&s_t41_other_slot_has_dt[slot_w],
                                                                 s_t41_other_slot_has_dt[slot_w] & ~slot_bit,
                                                                 __ATOMIC_RELAXED);
                                            }
                                        } else {
                                            bool same_frame = false;
                                            if (oe->actor_va != a32) {
                                                oe->actor_va   = a32;
                                                oe->last_frame = fnow;
                                                oe->pending_dt = 0.0f;
                                            } else {
                                                same_frame     = (fnow != 0u && oe->last_frame == fnow);
                                                oe->last_frame = fnow;
                                            }
                                            float step_u      = in_dt_frame ? in_dt : (1.0f / 30.0f);
                                            float flush_cap   = in_dt_frame ? 6.0f : 0.25f;
                                            float max_pending = 4.0f * step_u + (in_dt_frame ? 1e-3f : 1e-5f);
                                            if (!same_frame &&
                                                (oe->pending_dt + in_dt) <= max_pending &&
                                                (oe->pending_dt + in_dt) <= flush_cap &&
                                                (((a32 >> 6) + fnow) % 5u) != 0u) {
                                                oe->pending_dt += in_dt;
                                                __atomic_store_n(&s_t41_other_slot_has_dt[slot_w],
                                                                 s_t41_other_slot_has_dt[slot_w] | slot_bit,
                                                                 __ATOMIC_RELAXED);
                                                as_skipped = true;
                                            } else {
                                                if (oe->pending_dt > 0.0f) {
                                                    consumed_dt    = oe->pending_dt;
                                                    oe->pending_dt = 0.0f;
                                                }
                                                __atomic_store_n(&s_t41_other_slot_has_dt[slot_w],
                                                                 s_t41_other_slot_has_dt[slot_w] & ~slot_bit,
                                                                 __ATOMIC_RELAXED);
                                            }
                                        }
                                        t41_as_unlock();
                                        if (as_skipped) {
                                            return;
                                        }
                                        if (consumed_dt > 0.0f && isfinite(in_dt) && in_dt > 0.0f) {
                                            float cap = (consumed_dt > 0.5f || in_dt > 0.5f) ? 6.0f : 0.25f;
                                            float tot = in_dt + consumed_dt;
                                            out_dt = (tot > cap) ? cap : tot;
                                        }
                                    }
                                }
                                if (out_dt != in_dt) {
                                    dt_bits = f32_to_u32(out_dt);
                                }
                            }
                        }
                    }
                }
            }
        }
    }
#endif

    v_set_u32_zero_hi(c, 0u, dt_bits);
    c->x[0] = (uint64_t)x19;
    c->x[1] = 0ull;
    c->x[2] = 0xffffffffull;
    hle_game_02f27850(c);

    uint64_t dbg3 = m_ld64(m, x19 + 0x40u);
    if (dbg3 != 0ull && (m_ld8(m, (uint32_t)dbg3 + 0xdcu) & 1u) != 0u) {
        c->x[0] = dbg3;
        hle_game_02f43e20(c);
    }
}

// P1.7: 0x02f34220 (530i): ASStateNode::evalChildren
ACNH_HOT void hle_game_02f34220(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t x22  = (uint32_t)c->x[0];
    uint32_t x20  = (uint32_t)c->x[1];
    uint32_t x23  = (uint32_t)c->x[2];
    uint32_t copy_48 = (uint32_t)c->x[3] & 1u;
    uint64_t x19  = c->x[4];

    uint64_t res = 0ull;
    for (uint32_t slot = 0u; slot < 4u; slot++) {
        uint64_t node64 = m_ld64(m, x23 + (slot << 3));
        if (node64 == 0ull) continue;
        uint32_t node = (uint32_t)node64;

        // Inlined 0x02f38880(x23, [x20+8], slot)
        uint32_t lay = m_ldp32(m, x20 + 8u);
        uint64_t ctx64 = m_ld64(m, x23 + 0x28u + (slot << 3));
        uint32_t ctx   = (uint32_t)ctx64;
        m_st32(m, ctx + 0x7cu, m_ld32(m, lay + 0x78u));

        if (copy_48 != 0u) {
            m_st32(m, ctx + 0x48u, m_ld32(m, x23 + 0x48u));
        }
        if ((m_ld8(m, x23 + 0x7au) & 8u) != 0u) {
            m_st16(m, ctx + 0x7au, m_ld16(m, ctx + 0x7au) | 8u);
        }
        m_st64(m, ctx + 0x68u, m_ld64(m, x23 + 0x68u));

        // Optional bone-group override from resource table
        uint32_t x11    = m_ldp32(m, x22 + 0x10u);
        int32_t  w9_max = (int32_t)(m_ld32(m, x11 + 0x38u) - 1u);
        uint32_t x8_hdr = m_ldp32(m, x11 + 8u);
        int32_t  w10    = (int32_t)m_ld32(m, x8_hdr + 0x10u);
        uint32_t w12    = (uint32_t)m_ld16(m, node + 0x0au);
        if (!(w9_max > w10 && (uint32_t)(w10 + 1) == w12)) {
            uint32_t ntbl = m_ldp32(m, x11 + 0x18u);
            uint32_t nent = ntbl + w12 * 0x24u;
            uint32_t pcnt = (uint32_t)m_ld8(m, nent + 2u);
            if (pcnt != 0u) {
                uint32_t idx_arr = m_ldp32(m, x11 + 0x48u);
                uint32_t prm_arr = m_ldp32(m, x11 + 0x50u);
                uint32_t base_i  = m_ld32(m, nent + 0x10u);
                for (uint32_t k = 0u; k < pcnt; k++) {
                    int32_t pidx = (int32_t)m_ld32(m, idx_arr + (uint32_t)((int32_t)(base_i + k) << 2));
                    uint32_t pva = prm_arr + (uint32_t)(pidx * 0x18);
                    if (m_ld16(m, pva) == 1u) {
                        uint64_t ovr = (uint64_t)x8_hdr + (int64_t)(int32_t)m_ld32(m, pva + 4u);
                        m_st64(m, ctx + 0x68u, ovr);
                        break;
                    }
                }
            }
        }

        c->x[0] = node64;
        c->x[1] = (uint64_t)x20;
        c->x[2] = ctx64;
        uint64_t vfn_a8 = m_ld64(m, m_ldp32(m, node) + 0xa8u);
#ifndef GAME_HOT_HLE_STANDALONE
        if (vfn_a8 == 0x02f38760ull) {
            // 1-insn `ret` no-op (ASNode::updateNop)
        } else if (vfn_a8 == 0x02f3ecc0ull) {
            t41_call_ext(c, hle_game_02f3ecc0, 0x02f3ecc0ull, 0x02f34a34ull);
        } else if (vfn_a8 == 0x02f40d80ull) {
            t41_call_ext(c, hle_game_02f40d80, 0x02f40d80ull, 0x02f34a34ull);
        } else {
            t41_call(c, vfn_a8, 0x02f34a34ull);
        }
#else
        t41_call(c, vfn_a8, 0x02f34a34ull);
#endif

        uint16_t fl = m_ld16(m, ctx + 0x7au);
        if ((fl & 0x20u) == 0u) {
            if (x19 != 0ull && (fl & 1u) == 0u) {
                m_st8(m, (uint32_t)x19, 0u);
            }
            res = ctx64;
        }
    }
    c->x[0] = res;
}

// ============================================================================
// Priority 2 — NpcAI / Move / Behave (13 PCs)
// ============================================================================

// P2.2: 0x0152b340 (6i): GridPos::ctor
ACNH_HOT void hle_game_0152b340(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t dst = (uint32_t)c->x[0];
    m_st32(m, dst + 8u,   (uint32_t)c->x[1]);
    m_st32(m, dst + 0xcu, (uint32_t)c->x[2]);
    m_st64(m, dst + 0u,   m_ld64(m, 0x042e4368u) + 0x10ull);
}

// P2.3: 0x0152b4c0 (11i): GridPos::toWorldXZ
ACNH_HOT void hle_game_0152b4c0(Cpu *c) {
    uint8_t *m = c->mem;
    if (c->x[1] == 0ull) return;
    uint32_t src = (uint32_t)c->x[0];
    uint32_t dst = (uint32_t)c->x[1];
    m_stf32(m, dst + 0u, (float)(int32_t)m_ld32(m, src + 8u) * 5.0f);
    m_stf32(m, dst + 8u, (float)(int32_t)m_ld32(m, src + 0xcu) * 5.0f);
}

// P2.7: 0x02f067b0 (72i): StateMachine::changeState
ACNH_HOT void hle_game_02f067b0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    int32_t  w19 = (int32_t)(uint32_t)c->x[1];
    int32_t  w8  = (int32_t)m_ld32(m, x20 + 8u);

    if (w8 == -1) {
        uint32_t w9 = m_ld32(m, x20 + 0x0cu);
        w8 = (int32_t)m_ld32(m, x20 + 0x18u);
        m_st32(m, x20 + 0x14u, w9);
        m_st32(m, x20 + 0x0cu, 0u);
        m_st32(m, x20 + 0x10u, 0xffffffffu);
        m_st32(m, x20 + 0x08u, (uint32_t)w8);
        m_st8(m,  x20 + 0x21u, 1u);
        if (w8 != -1) {
            uint32_t cap  = m_ld32(m, x20 + 0x28u);
            uint32_t arr  = m_ldp32(m, x20 + 0x30u);
            uint32_t slot = (cap > (uint32_t)w8) ? (arr + (uint32_t)((int64_t)w8 << 6)) : arr;
            if (slot != 0u) {
                uint64_t vtbl = m_ld64(m, slot);
                if (vtbl != 0ull) {
                    c->x[0] = (uint64_t)slot;
                    t41_call(c, m_ld64(m, (uint32_t)vtbl), 0x02f06864ull);
                    w8 = (int32_t)m_ld32(m, x20 + 8u);
                }
            }
        }
    }

    if (w8 != -1) {
        uint32_t cap  = m_ld32(m, x20 + 0x28u);
        uint32_t arr  = m_ldp32(m, x20 + 0x30u);
        uint32_t slot = (cap > (uint32_t)w8) ? (arr + (uint32_t)((int64_t)w8 << 6)) : arr;
        if (slot != 0u) {
            uint64_t vtbl = m_ld64(m, slot);
            if (vtbl != 0ull) {
                c->x[0] = (uint64_t)slot;
                c->x[1] = (uint64_t)(uint32_t)w19;
                t41_call(c, m_ld64(m, (uint32_t)vtbl + 0x10u), 0x02f06804ull);
                w8 = (int32_t)m_ld32(m, x20 + 8u);
            }
        }
    }

    uint32_t prev_t = m_ld32(m, x20 + 0x0cu);
    m_st32(m, x20 + 0x08u, (uint32_t)w19);
    m_st32(m, x20 + 0x0cu, 0u);
    m_st32(m, x20 + 0x10u, (uint32_t)w8);
    m_st32(m, x20 + 0x14u, prev_t);
    m_st8(m,  x20 + 0x21u, 1u);

    if (w19 != -1) {
        uint32_t cap  = m_ld32(m, x20 + 0x28u);
        uint32_t arr  = m_ldp32(m, x20 + 0x30u);
        uint32_t slot = (cap > (uint32_t)w19) ? (arr + (uint32_t)((int64_t)w19 << 6)) : arr;
        if (slot != 0u) {
            uint64_t vtbl = m_ld64(m, slot);
            if (vtbl != 0ull) {
                uint64_t fn = m_ld64(m, (uint32_t)vtbl);
                c->x[0] = (uint64_t)slot;
                c->x[1] = fn;
                t41_tailcall(c, fn);
            }
        }
    }
}

// P2.6: 0x01c86650 (200i): NpcMove::getTargetPos -> returns (s0, s1, s2)
ACNH_HOT void hle_game_01c86650(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t x20 = c->x[1];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x90ull);
    c->sp             = (uint64_t)sp_va;

    uint32_t zero_va = m_ldp32(m, 0x042d06b0u);
    m_st32(m, sp_va + 0x28u, m_ld32(m, zero_va + 8u));
    m_st64(m, sp_va + 0x20u, m_ld64(m, zero_va + 0u));

    if (m_ld8(m, x19 + 0x121u) != 0u) {
        m_st32(m, sp_va + 0x20u, m_ld32(m, x19 + 0xecu));
        m_st32(m, sp_va + 0x24u, m_ld32(m, x19 + 0xf0u));
        m_st32(m, sp_va + 0x28u, m_ld32(m, x19 + 0xf4u));
        goto store_default_id_and_ret;
    }

    uint32_t x21 = x19 + 0xa0u;
    c->x[0] = (uint64_t)x21;
    t41_call_ext(c, hle_game_01da4020, 0x01da4020ull, 0x01c8670cull);
    uint32_t w24 = ((c->x[0] & 1ull) != 0ull) ? (uint32_t)m_ld8(m, x21) : 0xffu;

    uint32_t x22 = m_ldp32(m, 0x042d1d60u);
    c->x[0] = (uint64_t)x22;
    t41_call_ext(c, hle_game_01da4020, 0x01da4020ull, 0x01c8672cull);
    uint32_t w8_inv = ((c->x[0] & 1ull) != 0ull) ? (uint32_t)m_ld8(m, x22) : 0xffu;

    if (w24 != w8_inv) {
        c->x[0] = (uint64_t)x21;
        c->x[1] = 0ull;
        t41_call_ext(c, hle_game_01e6f860, 0x01e6f860ull, 0x01c867c8ull);
        uint64_t pos64 = c->x[0];
        if (pos64 == 0ull) goto store_default_id_and_ret;
        uint32_t pos_va = (uint32_t)pos64;
        if (x20 != 0ull) {
            c->x[0] = (uint64_t)x21;
            t41_call_ext(c, hle_game_01e6f120, 0x01e6f120ull, 0x01c867dcull);
            m_st32(m, (uint32_t)x20, (uint32_t)c->x[0]);
        }
        float s8  = m_ldf32(m, pos_va + 0u);
        float s9  = m_ldf32(m, pos_va + 4u);
        float s10 = m_ldf32(m, pos_va + 8u);
        c->x[0] = (uint64_t)x21;
        c->x[1] = 0ull;
        t41_call(c, 0x01e6fb60ull, 0x01c867f4ull);
        if (c->x[0] != 0ull) {
            m_st32(m, sp_va + 0x18u, m_ld32(m, x19 + 0x48u));
            m_st64(m, sp_va + 0x10u, m_ld64(m, x19 + 0x40u));
            c->x[0] = c->x[0] + 4ull;
            c->x[1] = (uint64_t)(sp_va + 0x10u);
            t41_call_ext(c, hle_game_0101cbd0, 0x0101cbd0ull, 0x01c86814ull);
            s9  = s9  + m_ldf32(m, sp_va + 0x14u);
            s8  = s8  + m_ldf32(m, sp_va + 0x10u);
            s10 = s10 + m_ldf32(m, sp_va + 0x18u);
        }
        v_setf32_zero_hi(c, 0u, s8);
        v_setf32_zero_hi(c, 1u, s9);
        v_setf32_zero_hi(c, 2u, s10);
        c->sp = saved_sp;
        return;
    }

    uint32_t a4_va  = x19 + 0xa4u;
    uint32_t def_id = m_ld32(m, m_ldp32(m, 0x042d1c88u));
    if (m_ld32(m, a4_va) != def_id) {
        c->x[0] = (uint64_t)(sp_va + 0x10u);
        c->x[1] = (uint64_t)a4_va;
        c->x[2] = 0ull;
        t41_call_ext(c, hle_game_0103fa40, 0x0103fa40ull, 0x01c86838ull);
        uint64_t obj = m_ld64(m, sp_va + 0x10u);
        if (obj != 0ull) {
            t41_init_rtti_guard(c, 0x042d1610u, 0x042d0520u, 0x042d1618u,
                                0x01c86944ull, 0x01c8696cull);
            c->x[0] = obj;
            c->x[1] = m_ld64(m, 0x042d1618u);
            t41_call(c, m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x20u), 0x01c86868ull);
            if ((c->x[0] & 1ull) == 0ull) {
                m_st8(m, sp_va + 0x19u, 0u);
            }
        }
        uint64_t obj2 = m_ld64(m, sp_va + 0x10u);
        if (m_ld8(m, sp_va + 0x19u) != 0u && obj2 != 0ull) {
            uint64_t p68 = m_ld64(m, (uint32_t)obj2 + 0x68u);
            if (p68 != 0ull) {
                if (x20 != 0ull) {
                    m_st32(m, (uint32_t)x20, m_ld32(m, x19 + 0xa4u));
                }
                uint32_t p68_va = (uint32_t)p68;
                float s8  = m_ldf32(m, p68_va + 0x278u);
                float s9  = m_ldf32(m, p68_va + 0x27cu);
                float s10 = m_ldf32(m, p68_va + 0x280u);
                m_st32(m, sp_va + 8u, m_ld32(m, x19 + 0x48u));
                m_st64(m, sp_va + 0u, m_ld64(m, x19 + 0x40u));
                c->x[0] = p68 + 0x2b4ull;
                c->x[1] = (uint64_t)sp_va;
                t41_call_ext(c, hle_game_0101cbd0, 0x0101cbd0ull, 0x01c868bcull);
                s9  = s9  + m_ldf32(m, sp_va + 4u);
                s8  = s8  + m_ldf32(m, sp_va + 0u);
                s10 = s10 + m_ldf32(m, sp_va + 8u);
                c->x[0] = (uint64_t)(sp_va + 0x10u);
                t41_call_ext(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x01c868d8ull);
                v_setf32_zero_hi(c, 0u, s8);
                v_setf32_zero_hi(c, 1u, s9);
                v_setf32_zero_hi(c, 2u, s10);
                c->sp = saved_sp;
                return;
            }
        }
        c->x[0] = (uint64_t)(sp_va + 0x10u);
        t41_call_ext(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x01c868e4ull);
        goto store_default_id_and_ret;
    }

    uint64_t head64 = m_ld64(m, x19 + 0xd0u);
    if (head64 != 0ull) {
        uint64_t end_node = head64 - 0x10ull;
        uint64_t cur      = m_ld64(m, (uint32_t)head64);
        int check_ec      = 1;
        if (cur != head64) {
            uint64_t x25 = cur - 0x10ull;
            uint32_t cnt = 0xbu;
            for (;;) {
                c->x[0] = (uint64_t)(sp_va + 0x10u);
                c->x[1] = (uint64_t)m_ld32(m, (uint32_t)x25 + 8u);
                c->x[2] = (uint64_t)m_ld32(m, (uint32_t)x25 + 0xcu);
                hle_game_0152b340(c);
                c->x[0] = (uint64_t)(sp_va + 0x10u);
                c->x[1] = (uint64_t)(sp_va + 0x20u);
                hle_game_0152b4c0(c);
                c->x[0] = (uint64_t)(sp_va + 0x10u);
                t41_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01c8679cull);
                cnt--;
                if (cnt < 2u) {
                    if (x25 != end_node) {
                        check_ec = 0;
                    }
                    break;
                }
                cur = m_ld64(m, (uint32_t)cur);
                x25 = cur - 0x10ull;
                if (x25 == end_node) break;
            }
        }
        if (check_ec) {
            float fx = m_ldf32(m, x19 + 0xecu);
            float fy = m_ldf32(m, x19 + 0xf0u);
            float fz = m_ldf32(m, x19 + 0xf4u);
            if (fx != m_ldf32(m, zero_va + 0u) ||
                fy != m_ldf32(m, zero_va + 4u) ||
                fz != m_ldf32(m, zero_va + 8u)) {
                m_stf32(m, sp_va + 0x20u, fx);
                m_st32(m,  sp_va + 0x24u, m_ld32(m, x19 + 0xf0u));
                m_st32(m,  sp_va + 0x28u, m_ld32(m, x19 + 0xf4u));
            }
        }
    }

store_default_id_and_ret:
    if (x20 != 0ull) {
        m_st32(m, (uint32_t)x20, m_ld32(m, m_ldp32(m, 0x042d1c88u)));
    }
    v_set_u32_zero_hi(c, 0u, m_ld32(m, sp_va + 0x20u));
    v_set_u32_zero_hi(c, 1u, m_ld32(m, sp_va + 0x24u));
    v_set_u32_zero_hi(c, 2u, m_ld32(m, sp_va + 0x28u));
    c->sp = saved_sp;
}

// P2.4: 0x01c87ce0 (110i): NpcMove::calcFollowMode1
ACNH_HOT void hle_game_01c87ce0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x50ull);
    c->sp             = (uint64_t)sp_va;

    c->x[0] = (uint64_t)x19;
    c->x[1] = 0ull;
    hle_game_01c86650(c);
    float tx = v_get_f32(c, 0u);
    float ty = v_get_f32(c, 1u);
    float tz = v_get_f32(c, 2u);
    m_stf32(m, sp_va + 0x10u, tx);
    m_stf32(m, sp_va + 0x14u, ty);
    m_stf32(m, sp_va + 0x18u, tz);

    if (tz == 0.0f && tx == 0.0f && ty == 0.0f) {
        m_st32(m, x19 + 0x9cu, 3u);
        c->x[0] = 1ull;
        c->sp   = saved_sp;
        return;
    }

    uint32_t p68 = m_ldp32(m, m_ldp32(m, x19) + 0x68u);
    m_st64(m, sp_va + 0u, m_ld64(m, p68 + 0x278u));
    m_st32(m, sp_va + 8u, m_ld32(m, p68 + 0x280u));
    float cx = m_ldf32(m, sp_va + 0u);
    float cz = m_ldf32(m, sp_va + 8u);

    float dx = tx - cx;
    float dz = tz - cz;
    float dist = arm_fsqrt_f32(c, (dx * dx) + (dz * dz));
    float lim0 = m_ldf32(m, x19 + 0x18u);
    m_stf32(m, x19 + 0x110u, dist);
    if (dist > lim0) {
        m_st32(m, x19 + 0x9cu, 2u);
        c->x[0] = 2ull;
        c->sp   = saved_sp;
        return;
    }

    uint32_t lim_off = 0x1cu;
    float cur_dist   = dist;
    if (m_ld32(m, x19 + 0x58u) == 5u) {
        float ex = m_ldf32(m, x19 + 0xe0u) - cx;
        float ez = m_ldf32(m, x19 + 0xe8u) - cz;
        float ed = arm_fsqrt_f32(c, (ex * ex) + (ez * ez));
        if (ed > 4.5f) {
            m_st32(m, x19 + 0x9cu, 1u);
            c->x[0] = 5ull;
            c->sp   = saved_sp;
            return;
        }
        cur_dist = m_ldf32(m, x19 + 0x110u);
        lim_off  = 0x18u;
    }

    float lim1 = m_ldf32(m, x19 + lim_off);
    m_st32(m, x19 + 0x9cu, 2u);
    if (cur_dist > lim1) {
        m_st32(m, x19 + 0x9cu, 1u);
        c->x[0] = 5ull;
        c->sp   = saved_sp;
        return;
    }

    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)sp_va;
    c->x[2] = (uint64_t)(sp_va + 0x10u);
    t41_call(c, 0x01c88790ull, 0x01c87e20ull);
    if ((c->x[0] & 1ull) == 0ull) {
        m_st32(m, x19 + 0x9cu, 3u);
        m_st32(m, x19 + 0x9cu, 1u);
        c->x[0] = 5ull;
        c->sp   = saved_sp;
        return;
    }

    float ex2 = m_ldf32(m, x19 + 0xe0u) - m_ldf32(m, sp_va + 0u);
    float ez2 = m_ldf32(m, x19 + 0xe8u) - m_ldf32(m, sp_va + 8u);
    float ed2 = arm_fsqrt_f32(c, (ex2 * ex2) + (ez2 * ez2));
    if (ed2 > 4.5f) {
        m_st32(m, x19 + 0x9cu, 1u);
        c->x[0] = 5ull;
    } else {
        c->x[0] = 2ull;
    }
    c->sp = saved_sp;
}

// P2.5: 0x01c87ea0 (281i): NpcMove::calcFollowMode0
ACNH_HOT void hle_game_01c87ea0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x90ull);
    c->sp             = (uint64_t)sp_va;

    m_st32(m, sp_va + 0x48u, 0u);
    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)(sp_va + 0x48u);
    hle_game_01c86650(c);
    float tx = v_get_f32(c, 0u);
    float ty = v_get_f32(c, 1u);
    float tz = v_get_f32(c, 2u);
    m_stf32(m, sp_va + 0x38u, tx);
    m_stf32(m, sp_va + 0x3cu, ty);
    m_stf32(m, sp_va + 0x40u, tz);

    if (tz == 0.0f && tx == 0.0f && ty == 0.0f) {
        m_st32(m, x19 + 0x9cu, 3u);
        c->x[0] = 1ull;
        c->sp   = saved_sp;
        return;
    }

    uint32_t npc = m_ldp32(m, x19);
    uint32_t x20 = m_ldp32(m, npc + 0x2f0u);
    uint32_t p68 = m_ldp32(m, npc + 0x68u);
    m_st32(m, sp_va + 0x30u, m_ld32(m, p68 + 0x280u));
    m_st64(m, sp_va + 0x28u, m_ld64(m, p68 + 0x278u));

    if (m_ld8(m, x19 + 0x121u) != 0u) {
        float dx = m_ldf32(m, x19 + 0xecu) - m_ldf32(m, sp_va + 0x28u);
        float dz = m_ldf32(m, x19 + 0xf4u) - m_ldf32(m, sp_va + 0x30u);
        float d  = arm_fsqrt_f32(c, (dx * dx) + (dz * dz));
        if (d < m_ldf32(m, x19 + 0x18u)) {
            m_stf32(m, x19 + 0x110u, d);
            m_st32(m, x19 + 0x9cu, 4u);
            c->x[0] = 1ull;
            c->sp   = saved_sp;
            return;
        }
        tx = m_ldf32(m, sp_va + 0x38u);
        tz = m_ldf32(m, sp_va + 0x40u);
    }

    float s9 = m_ldf32(m, sp_va + 0x28u);
    float s8 = m_ldf32(m, sp_va + 0x30u);
    float dx = tx - s9;
    float dz = tz - s8;
    float dist = arm_fsqrt_f32(c, (dx * dx) + (dz * dz));
    float lim0 = m_ldf32(m, x19 + 0x18u);
    m_stf32(m, x19 + 0x110u, dist);

    if (dist < lim0) {
        m_st32(m, x19 + 0x9cu, (m_ld8(m, x19 + 0x122u) == 0u) ? 2u : 4u);
        m_st32(m, sp_va + 0x10u, 0u);
        c->x[0] = (uint64_t)(sp_va + 0x28u);
        c->x[1] = (uint64_t)(sp_va + 0x38u);
        c->x[8] = (uint64_t)(sp_va + 0x20u);
        t41_call_ext(c, hle_game_0101c780, 0x0101c780ull, 0x01c88008ull);

        uint32_t p68_2 = m_ldp32(m, m_ldp32(m, x19) + 0x68u);
        c->x[0] = (uint64_t)(sp_va + 0x10u);
        c->x[1] = (uint64_t)m_ld32(m, sp_va + 0x20u);
        c->x[2] = (uint64_t)m_ld32(m, p68_2 + 0x2b4u);
        t41_call_ext(c, hle_game_0101c640, 0x0101c640ull, 0x01c88020ull);

        if (m_ld32(m, sp_va + 0x10u) >= m_ld32(m, x19 + 0x118u)) {
            c->x[0] = 2ull;
        } else {
            uint32_t st = m_ld32(m, x20 + 0x358u);
            if (st != 4u) {
                c->x[0] = 1ull;
            } else if (m_ld32(m, x20 + 0x4b0u) != 0u && m_ld32(m, x20 + 0x370u) == 0x1fu) {
                c->x[0] = 1ull;
            } else {
                c->x[0] = 2ull;
            }
        }
        c->sp = saved_sp;
        return;
    }

    uint32_t w22 = m_ld32(m, x19 + 0x58u);
    if (w22 == 4u) {
        if (m_ld8(m, x19 + 0x127u) == 0u) {
            int32_t cnt = (int32_t)m_ld32(m, x19 + 0x104u) + 1;
            int32_t lim = (int32_t)m_ld32(m, x19 + 0x108u);
            m_st32(m, x19 + 0x104u, (uint32_t)cnt);
            if (cnt >= lim) {
                m_st32(m, x19 + 0x9cu, 2u);
                m_st32(m, x19 + 0x104u, 0u);
                c->x[0] = m_ld64(m, x19) + 0x288ull;
                t41_call_ext(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x01c88298ull);
                uint64_t r = (uint64_t)(uint32_t)c->x[0];
                uint32_t t = (uint32_t)((r + (r << 2)) >> 32);
                m_st32(m, x19 + 0x10cu, t * 0x1eu + 0x5au);
                if (m_ld8(m, x19 + 0x122u) != 0u) {
                    m_st8(m, x19 + 0x122u, 0u);
                }
                c->x[0] = 3ull;
                c->sp   = saved_sp;
                return;
            }
        }
        c->x[0] = m_ld64(m, m_ldp32(m, x19) + 0x2f8u);
        c->x[1] = 0x96ull;
        t41_call(c, 0x01c21310ull, 0x01c88098ull);
        if ((c->x[0] & 1ull) != 0ull) {
            m_st32(m, x19 + 0x9cu, 2u);
            c->x[0] = m_ld64(m, x19) + 0x288ull;
            t41_call_ext(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x01c88298ull);
            uint64_t r = (uint64_t)(uint32_t)c->x[0];
            uint32_t t = (uint32_t)((r + (r << 2)) >> 32);
            m_st32(m, x19 + 0x10cu, t * 0x1eu + 0x5au);
            if (m_ld8(m, x19 + 0x122u) != 0u) {
                m_st8(m, x19 + 0x122u, 0u);
            }
            c->x[0] = 3ull;
            c->sp   = saved_sp;
            return;
        }
    } else if (m_ld8(m, x19 + 0x122u) == 0u) {
        m_stf32(m, x19 + 0xe0u, s9);
        m_st32(m,  x19 + 0xe4u, m_ld32(m, sp_va + 0x2cu));
        m_stf32(m, x19 + 0xe8u, s8);
    }

    if (m_ld8(m, x19 + 0x121u) != 0u && m_ld8(m, x19 + 0x122u) != 0u) {
        m_st32(m, x19 + 0x9cu, 1u);
        m_st64(m, x19 + 0xe0u, m_ld64(m, x19 + 0xecu));
        m_st32(m, x19 + 0xe8u, m_ld32(m, x19 + 0xf4u));
        c->x[0] = 4ull;
        c->sp   = saved_sp;
        return;
    }

    uint32_t lim_off = 0x1cu;
    if (w22 == 4u) {
        float ex = m_ldf32(m, x19 + 0xe0u) - m_ldf32(m, sp_va + 0x28u);
        float ez = m_ldf32(m, x19 + 0xe8u) - m_ldf32(m, sp_va + 0x30u);
        float ed = arm_fsqrt_f32(c, (ex * ex) + (ez * ez));
        if (ed > 4.5f) {
            m_st32(m, x19 + 0x9cu, 1u);
            c->x[0] = 4ull;
            c->sp   = saved_sp;
            return;
        }
        lim_off = 0x18u;
    }

    m_st32(m, x19 + 0x9cu, 2u);
    float s0_lim = m_ldf32(m, x19 + lim_off);
    float s1_cur = m_ldf32(m, x19 + 0x110u);
    uint32_t zero_va = m_ldp32(m, 0x042d06b0u);
    uint32_t src_v   = x19 + 0xe0u;
    if (m_ldf32(m, x19 + 0xe0u) == m_ldf32(m, zero_va + 0u) &&
        m_ldf32(m, x19 + 0xe4u) == m_ldf32(m, zero_va + 4u) &&
        m_ldf32(m, x19 + 0xe8u) == m_ldf32(m, zero_va + 8u)) {
        src_v = sp_va + 0x28u;
    }
    m_st64(m, sp_va + 0x10u, m_ld64(m, src_v + 0u));
    m_st32(m, sp_va + 0x18u, m_ld32(m, src_v + 8u));

    if (!(s1_cur < s0_lim)) {
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(sp_va + 0x10u);
        c->x[2] = (uint64_t)(sp_va + 0x38u);
        c->x[3] = (uint64_t)(sp_va + 0x48u);
        c->x[4] = 1ull;
        t41_call(c, 0x01c88660ull, 0x01c881ccull);
        if ((c->x[0] & 1ull) == 0ull) {
            m_st32(m, x19 + 0x9cu, 3u);
            c->x[0] = m_ld64(m, x19) + 0x288ull;
            t41_call_ext(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x01c882e4ull);
            uint64_t r = (uint64_t)(uint32_t)c->x[0];
            uint32_t t = (uint32_t)((r + (r << 2)) >> 32);
            m_st32(m, x19 + 0x10cu, t * 0x1eu + 0x5au);
            c->x[0] = 3ull;
            c->sp   = saved_sp;
            return;
        }
        float ex2 = m_ldf32(m, x19 + 0xe0u) - m_ldf32(m, sp_va + 0x28u);
        float ez2 = m_ldf32(m, x19 + 0xe8u) - m_ldf32(m, sp_va + 0x30u);
        float ed2 = arm_fsqrt_f32(c, (ex2 * ex2) + (ez2 * ez2));
        if (ed2 > 4.5f) {
            m_st32(m, x19 + 0x9cu, 1u);
            c->x[0] = 4ull;
            c->sp   = saved_sp;
            return;
        }
    }

    m_st32(m, sp_va + 0x20u, 0u);
    c->x[0] = (uint64_t)(sp_va + 0x28u);
    c->x[1] = (uint64_t)(sp_va + 0x38u);
    c->x[8] = (uint64_t)(sp_va + 8u);
    t41_call_ext(c, hle_game_0101c780, 0x0101c780ull, 0x01c88238ull);

    uint32_t p68_3 = m_ldp32(m, m_ldp32(m, x19) + 0x68u);
    c->x[0] = (uint64_t)(sp_va + 0x20u);
    c->x[1] = (uint64_t)m_ld32(m, sp_va + 8u);
    c->x[2] = (uint64_t)m_ld32(m, p68_3 + 0x2b4u);
    t41_call_ext(c, hle_game_0101c640, 0x0101c640ull, 0x01c88250ull);

    if (m_ld32(m, sp_va + 0x20u) >= m_ld32(m, x19 + 0x118u)) {
        c->x[0] = 2ull;
    } else {
        uint32_t st = m_ld32(m, x20 + 0x358u);
        if (st != 4u) {
            c->x[0] = 1ull;
        } else if (m_ld32(m, x20 + 0x4b0u) != 0u && m_ld32(m, x20 + 0x370u) == 0x1fu) {
            c->x[0] = 1ull;
        } else {
            c->x[0] = 2ull;
        }
    }
    c->sp = saved_sp;
}

// P2.1: 0x01c87090 (233i): NpcMove::calcMove
ACNH_HOT void hle_game_01c87090(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x70ull);
    c->sp             = (uint64_t)sp_va;

    if (m_ld8(m, x19 + 0x11eu) == 0u) {
        if (m_ld8(m, x19 + 0x120u) != 0u) {
            m_st32(m, x19 + 0x18u, m_ld32(m, x19 + 0x2cu));
            m_st32(m, x19 + 0x1cu, m_ld32(m, x19 + 0x30u));
            m_st64(m, x19 + 0x20u, m_ld64(m, x19 + 0x34u));
            m_st32(m, x19 + 0x28u, m_ld32(m, x19 + 0x3cu));
        } else {
            m_st64(m, x19 + 0x18u, 0x41c8000041800000ull);
            m_st64(m, x19 + 0x20u, 0xbf800000bf800000ull);
            m_st32(m, x19 + 0x28u, 0xbf800000u);
        }
        m_st16(m, x19 + 0x11eu, 1u);
    }

    uint32_t next_st;
    if (m_ld64(m, x19 + 0xd0u) != 0ull) {
        c->x[0] = (uint64_t)x19;
        t41_call_ext(c, hle_game_01c87710, 0x01c87710ull, 0x01c870c8ull);
        next_st = (uint32_t)c->x[0];
    } else if (m_ld8(m, x19 + 0x11fu) != 0u) {
        c->x[0] = (uint64_t)x19;
        hle_game_01c87ce0(c);
        next_st = (uint32_t)c->x[0];
    } else {
        c->x[0] = (uint64_t)x19;
        hle_game_01c87ea0(c);
        next_st = (uint32_t)c->x[0];
    }

    if (next_st != 4u) {
        c->x[0] = (uint64_t)(x19 + 0x50u);
        c->x[1] = (uint64_t)next_st;
        hle_game_02f067b0(c);
        c->sp = saved_sp;
        return;
    }

    float s8 = 0.0f;
    if (m_ld64(m, x19 + 0xd0u) != 0ull) {
        uint32_t p68 = m_ldp32(m, m_ldp32(m, x19) + 0x68u);
        float dx = m_ldf32(m, p68 + 0x278u) - m_ldf32(m, x19 + 0xecu);
        float dz = m_ldf32(m, p68 + 0x280u) - m_ldf32(m, x19 + 0xf4u);
        s8 = arm_fsqrt_f32(c, (dx * dx) + (dz * dz));
    } else if (m_ld8(m, x19 + 0x11cu) != 0u) {
        uint64_t head = m_ld64(m, m_ldp32(m, x19 + 0x10u) + 0x38u);
        if (head != 0ull) {
            uint32_t n_nodes = 0u;
            uint64_t cur = head;
            do {
                cur = m_ld64(m, (uint32_t)cur + 0x18u);
                n_nodes++;
            } while (cur != 0ull);

            uint32_t p68 = m_ldp32(m, m_ldp32(m, x19) + 0x68u);
            float prev_z = m_ldf32(m, p68 + 0x280u);
            float prev_x = m_ldf32(m, p68 + 0x278u);
            s8 = 0.0f;
            for (uint32_t idx = 0u; idx < n_nodes; idx++) {
                uint64_t nd = (idx == 0u) ? head : m_ld64(m, m_ldp32(m, x19 + 0x10u) + 0x38u);
                if (idx != 0u && nd != 0ull) {
                    for (uint32_t step = 0u; step < idx && nd != 0ull; step++) {
                        nd = m_ld64(m, (uint32_t)nd + 0x18u);
                    }
                }
                if (nd != 0ull) {
                    c->x[0] = (uint64_t)(sp_va + 0x10u);
                    c->x[1] = (uint64_t)m_ld16(m, (uint32_t)nd + 0u);
                    c->x[2] = (uint64_t)m_ld16(m, (uint32_t)nd + 2u);
                    hle_game_0152b340(c);
                    c->x[0] = (uint64_t)(sp_va + 0x10u);
                    c->x[1] = (uint64_t)sp_va;
                    hle_game_0152b4c0(c);
                    float wx = m_ldf32(m, sp_va + 0u);
                    float wz = m_ldf32(m, sp_va + 8u);
                    float dx = prev_x - wx;
                    float dz = prev_z - wz;
                    float seg = arm_fsqrt_f32(c, (dx * dx) + (dz * dz));
                    prev_z = wz;
                    prev_x = wx;
                    s8 = s8 + seg;
                    c->x[0] = (uint64_t)(sp_va + 0x10u);
                    t41_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01c8721cull);
                }
            }
        }
    } else if (m_ld8(m, x19 + 0x11du) != 0u || m_ld8(m, x19 + 0x122u) != 0u) {
        c->x[0] = (uint64_t)x19;
        c->x[1] = 0ull;
        hle_game_01c86650(c);
        float tx = v_get_f32(c, 0u);
        float ty = v_get_f32(c, 1u);
        float tz = v_get_f32(c, 2u);
        if (tz != 0.0f || tx != 0.0f || ty != 0.0f) {
            float ex = m_ldf32(m, x19 + 0xe0u) - tx;
            float ez = m_ldf32(m, x19 + 0xe8u) - tz;
            float d0 = arm_fsqrt_f32(c, (ex * ex) + (ez * ez));
            uint32_t p68 = m_ldp32(m, m_ldp32(m, x19) + 0x68u);
            float cx = m_ldf32(m, p68 + 0x278u) - m_ldf32(m, x19 + 0xe0u);
            float cz = m_ldf32(m, p68 + 0x280u) - m_ldf32(m, x19 + 0xe8u);
            float d1 = arm_fsqrt_f32(c, (cx * cx) + (cz * cz));
            s8 = d0 + d1;
        }
    }

    uint32_t w9_spd = m_ld32(m, m_ldp32(m, 0x042f9808u));
    uint32_t w8_rot = m_ld32(m, m_ldp32(m, 0x042d8da0u));
    float s1_lo = m_ldf32(m, x19 + 0x20u);
    float s0_out = 0.0f;

    if (!(s1_lo < 0.0f) && !(s8 <= s1_lo)) {
        if (s8 > s1_lo) {
            float s0_mid = m_ldf32(m, x19 + 0x24u);
            if (s8 <= s0_mid) {
                s0_out = ((s8 - s1_lo) * 0.5f) / (s0_mid - s1_lo);
                goto write_move_cmd;
            }
        }
        float s1_hi = m_ldf32(m, x19 + 0x28u);
        if (s1_hi < 0.0f) {
            s0_out = 0.5f;
        } else {
            s0_out = 1.0f;
            if (s8 <= s1_hi) {
                float s2_mid = m_ldf32(m, x19 + 0x24u);
                if (s8 > s2_mid) {
                    s0_out = (((s8 - s2_mid) * 0.5f) / (s1_hi - s2_mid)) + 0.5f;
                }
            }
        }
    }

write_move_cmd: {
        uint32_t dst = m_ldp32(m, x19 + 8u);
        m_st32(m,  dst + 0x4b8u, w9_spd);
        m_stf32(m, dst + 0x4bcu, s0_out);
        m_st32(m,  dst + 0x4c0u, 0xbf800000u);
        uint32_t dst2 = m_ldp32(m, x19 + 8u);
        m_st32(m,  dst2 + 0x4c4u, w8_rot);
        c->x[0] = m_ld64(m, x19 + 8u);
        c->x[1] = (uint64_t)(x19 + 0xe0u);
        t41_call(c, 0x01bf98f0ull, 0x01c87418ull);
    }
    c->sp = saved_sp;
}

// P2.10: 0x01c1e2c0 (7i): NpcBehave::startActionThunk
ACNH_HOT void hle_game_01c1e2c0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x2_in = c->x[2];
    uint64_t w4    = c->x[1] & 1ull;
    uint64_t empty = m_ld64(m, 0x042d07a8u);
    c->x[1] = empty;
    c->x[2] = empty;
    c->x[3] = 1ull;
    c->x[4] = w4;
    c->x[5] = x2_in;
    t41_tailcall(c, 0x01c1ef60ull);
}

// P2.9: 0x01cb5370 (64i): NpcMoveCtrl::update
ACNH_HOT void hle_game_01cb5370(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w8  = m_ld32(m, x19 + 0x2068u);

    if (w8 == 0u) {
        c->x[0] = (uint64_t)x19;
        t41_tailcall(c, 0x01cb5470ull);
        return;
    }

    uint32_t x20 = x19 + 0x20acu;
    if (w8 == 2u) {
        uint8_t fl = m_ld8(m, x20);
        if ((fl & 2u) != 0u) return;
        if ((fl & 1u) == 0u) {
            m_st8(m, x20, fl | 1u);
            c->x[0] = m_ld64(m, x19 + 0x20u);
            c->x[1] = (uint64_t)(x19 + 0x2064u);
            c->x[2] = (uint64_t)(x19 + 0x206cu);
            t41_call(c, 0x01c86110ull, 0x01cb53dcull);
            if ((c->x[0] & 1ull) == 0ull) {
                m_st8(m, x20, m_ld8(m, x20) | 2u);
                return;
            }
        }
        // Inlined 0x01c86cb0 -> direct weak 0x02f06900
        c->x[0] = m_ld64(m, x19 + 0x20u) + 0x50ull;
        t41_call_ext(c, hle_game_02f06900, 0x02f06900ull, 0x01cb53e8ull);
        // Inlined 0x01c86d00
        if (m_ld32(m, m_ldp32(m, x19 + 0x20u) + 0x9cu) == 3u) {
            m_st8(m, x20, m_ld8(m, x20) | 2u);
        }
    } else if (w8 == 1u) {
        uint8_t fl = m_ld8(m, x20);
        if ((fl & 0x12u) != 0u) return;
        if ((fl & 1u) == 0u) {
            m_st8(m, x20, fl | 1u);
            c->x[0] = m_ld64(m, x19 + 0x20u);
            c->x[1] = (uint64_t)(x19 + 0x2058u);
            c->x[2] = (uint64_t)(x19 + 0x206cu);
            t41_call(c, 0x01c86440ull, 0x01cb5428ull);
            if ((c->x[0] & 1ull) == 0ull) {
                m_st8(m, x20, m_ld8(m, x20) | 2u);
                return;
            }
        }
        c->x[0] = m_ld64(m, x19 + 0x20u) + 0x50ull;
        t41_call_ext(c, hle_game_02f06900, 0x02f06900ull, 0x01cb5434ull);
        // Inlined 0x01c86cc0
        uint32_t mv = m_ldp32(m, x19 + 0x20u);
        uint32_t done1;
        if (m_ld8(m, mv + 0x121u) == 0u) {
            done1 = 1u;
        } else if (m_ld32(m, mv + 0x58u) != 1u) {
            done1 = 0u;
        } else {
            done1 = (m_ld32(m, mv + 0x9cu) == 4u) ? 1u : 0u;
        }
        if (done1 != 0u) {
            m_st8(m, x20, m_ld8(m, x20) | 0x10u);
            return;
        }
        if (m_ld32(m, m_ldp32(m, x19 + 0x20u) + 0x9cu) == 3u) {
            m_st8(m, x20, m_ld8(m, x20) | 2u);
        }
    }
}

// P2.8: 0x01c2d1e0 (51i): NpcAI::updateMoveAndBehave
ACNH_HOT void hle_game_01c2d1e0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = x19 + 0xab40u;

    c->x[0] = (uint64_t)(x19 + 0x8838u);
    hle_game_01cb5370(c);

    uint8_t fl = m_ld8(m, x19 + 0xa8e4u);
    if ((fl & 0x10u) != 0u) {
        uint64_t bits = m_ld64(m, x20);
        if ((bits & (1ull << 42)) != 0ull) return;
        m_st64(m, x20, bits | (1ull << 42));
        m_st8(m,  x19 + 0x7830u, 1u);
        m_st32(m, x19 + 0xac3cu, 0u);
        if ((int32_t)m_ld32(m, x19 + 0x7834u) < 1) return;
        c->x[0] = (uint64_t)x19;
        c->x[1] = 1ull;
        c->x[2] = m_ld64(m, 0x042d1d60u);
        hle_game_01c1e2c0(c);
        return;
    }

    if ((fl & 2u) == 0u) return;
    int32_t timer = (int32_t)m_ld32(m, x20 + 0xfcu) - 1;
    if (timer >= 0) {
        m_st32(m, x20 + 0xfcu, (uint32_t)timer);
        if (timer != 0) return;
    }
    c->x[0] = (uint64_t)x19;
    t41_call(c, m_ld64(m, m_ldp32(m, x19) + 0x158u), 0x01c2d238ull);
    m_st8(m,  x19 + 0x7830u, 1u);
    m_st32(m, x20 + 0xfcu,   0x1eu);
}

// P2.11: 0x01c88310 (212i): NpcMove::setupAStarPath
ACNH_HOT void hle_game_01c88310(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t x25 = c->x[1];
    uint64_t x24 = c->x[2];
    uint32_t x20 = (uint32_t)c->x[3];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0xd0ull);
    c->sp             = (uint64_t)sp_va;

    m_st16(m, x19 + 0x11cu, 0u);
    c->x[0] = x25;
    t41_call(c, 0x025c0a60ull, 0x01c88348ull);
    uint32_t w23 = (uint32_t)c->x[0];
    m_st32(m, sp_va + 0x8cu, w23); // x29 - 0x34

    c->x[0] = x24;
    t41_call(c, 0x025c0a60ull, 0x01c88358ull);
    uint32_t w22 = (uint32_t)c->x[0];
    uint32_t w21 = (w22 >> 16) & 0xffffu;

    uint32_t start_x, start_y;
    if (m_ld8(m, x19 + 0x125u) != 0u) {
        uint32_t g = m_ldp32(m, x19 + 0x10u);
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)m_ld16(m, g + 0u);
        c->x[2] = (uint64_t)m_ld16(m, g + 2u);
        t41_call(c, 0x01c88b80ull, 0x01c88380ull);
        start_x = w23 & 0xffffu;
        start_y = w23 >> 16;
    } else {
        float mx = (m_ldf32(m, (uint32_t)x25 + 0u) + m_ldf32(m, (uint32_t)x24 + 0u)) * 0.5f;
        float my = (m_ldf32(m, (uint32_t)x25 + 4u) + m_ldf32(m, (uint32_t)x24 + 4u)) * 0.5f;
        float mz = (m_ldf32(m, (uint32_t)x25 + 8u) + m_ldf32(m, (uint32_t)x24 + 8u)) * 0.5f;
        m_stf32(m, sp_va + 0x28u, mx);
        m_stf32(m, sp_va + 0x2cu, my);
        m_stf32(m, sp_va + 0x30u, mz);
        c->x[0] = (uint64_t)(sp_va + 0x28u);
        t41_call(c, 0x025c0a60ull, 0x01c883c0ull);
        uint32_t mid = (uint32_t)c->x[0];

        uint32_t g   = m_ldp32(m, x19 + 0x10u);
        uint32_t sx0 = (uint32_t)m_ld16(m, sp_va + 0x8cu);
        uint32_t gx0 = w22 & 0xffffu;
        int32_t  dx  = (int32_t)(sx0 - gx0);
        uint32_t adx = (uint32_t)((dx < 0) ? -dx : dx);
        uint32_t org_x;
        if (adx == m_ld32(m, g + 0x0cu)) {
            org_x = (gx0 > sx0) ? sx0 : gx0;
        } else {
            org_x = (uint32_t)arm_fcvtzs_i32((float)(int32_t)(mid & 0xffffu) + -12.5f);
        }

        uint32_t sy0 = (uint32_t)m_ld16(m, sp_va + 0x8eu);
        int32_t  dy  = (int32_t)(sy0 - w21);
        uint32_t ady = (uint32_t)((dy < 0) ? -dy : dy);
        uint32_t org_y;
        if (ady == m_ld32(m, g + 0x10u)) {
            org_y = (w21 > sy0) ? sy0 : w21;
        } else {
            org_y = (uint32_t)arm_fcvtzs_i32((float)(int32_t)((mid >> 16) & 0xffffu) + -10.5f);
        }

        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)org_x;
        c->x[2] = (uint64_t)org_y;
        t41_call(c, 0x01c88b80ull, 0x01c88440ull);
        start_x = (uint32_t)m_ld16(m, sp_va + 0x8cu);
        start_y = (uint32_t)m_ld16(m, sp_va + 0x8eu);
    }

    uint32_t g   = m_ldp32(m, x19 + 0x10u);
    uint32_t ox  = (uint32_t)m_ld16(m, g + 0u);
    uint32_t oy  = (uint32_t)m_ld16(m, g + 2u);
    int32_t  gw  = (int32_t)m_ld32(m, g + 0x0cu);
    int32_t  gh  = (int32_t)m_ld32(m, g + 0x10u);
    int32_t  rsx = (int32_t)(start_x - ox);
    int32_t  rsy = (int32_t)(start_y - oy);
    if (rsx < 0 || rsx >= gw || rsy < 0 || rsy >= gh) {
        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }
    uint32_t goal_x = w22 & 0xffffu;
    int32_t  rgx    = (int32_t)(goal_x - ox);
    int32_t  rgy    = (int32_t)(w21 - oy);
    if (rgx < 0 || rgx >= gw || rgy < 0 || rgy >= gh) {
        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }

    memset(m + g + 0x52e8u, 2, 0x20du);

    c->x[0] = (uint64_t)(g + 0x54f8u);
    t41_call(c, 0x0266aad0ull, 0x01c884e8ull);

    c->x[0] = (uint64_t)g;
    t41_call(c, 0x025bc0c0ull, 0x01c884f0ull);

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d1ba8u));
    c->x[1] = 0ull;
    t41_call(c, 0x01565070ull, 0x01c88504ull);
    uint64_t fld_p  = c->x[0];
    uint64_t fld_vt = m_ld64(m, m_ldp32(m, 0x042d0de8u)) + 0x28ull;
    m_st64(m, sp_va + 0x70u, fld_p);  // x29 - 0x50
    m_st64(m, sp_va + 0x78u, fld_vt);

    uint64_t vt_base = m_ld64(m, 0x042f84d8u) + 0x10ull;
    m_st64(m, sp_va + 0x28u, vt_base);
    m_st64(m, sp_va + 0x30u, m_ld64(m, x19 + 0x10u));
    m_st64(m, sp_va + 0x38u, (uint64_t)(sp_va + 0x70u));

    uint32_t x22_obj = sp_va + 0x40u;
    c->x[0] = (uint64_t)x22_obj;
    t41_call_ext(c, hle_game_0152ba70, 0x0152ba70ull, 0x01c88544ull);
    m_st8(m,  sp_va + 0x68u, 0u);
    m_st64(m, sp_va + 0x28u, m_ld64(m, 0x042f84e0u) + 0x10ull);

    if (m_ld32(m, x20) != 0u) {
        c->x[0] = (uint64_t)(sp_va + 0x18u);
        c->x[1] = (uint64_t)goal_x;
        c->x[2] = (uint64_t)w21;
        hle_game_0152b340(c);
        c->x[0] = (uint64_t)(sp_va + 0x28u);
        c->x[1] = (uint64_t)(sp_va + 0x18u);
        t41_call(c, 0x01cf0a50ull, 0x01c8857cull);
        c->x[0] = (uint64_t)(sp_va + 0x18u);
        t41_call_ext(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01c88584ull);
    }

    c->x[0] = m_ld64(m, x19 + 0x10u);
    c->x[1] = (uint64_t)(sp_va + 0x28u);
    t41_call(c, 0x025bc200ull, 0x01c88590ull);

    c->x[0] = m_ld64(m, x19 + 0x10u);
    c->x[1] = 0ull;
    t41_call(c, 0x025bcfc0ull, 0x01c8859cull);

    uint32_t g2 = m_ldp32(m, x19 + 0x10u);
    m_st32(m, sp_va + 0u, 0x19u);
    m_st32(m, sp_va + 8u, 0x15u);
    c->x[0] = (uint64_t)g2;
    c->x[1] = (uint64_t)(g2 + 0x52e8u);
    c->x[2] = (uint64_t)(g2 + 0x54f8u);
    c->x[3] = (uint64_t)g2;
    c->x[4] = 0ull;
    c->x[5] = 0ull;
    c->x[6] = (uint64_t)m_ld16(m, g2 + 0u);
    c->x[7] = (uint64_t)m_ld16(m, g2 + 2u);
    t41_call(c, 0x025c1690ull, 0x01c885d8ull);

    uint32_t id230 = m_ld32(m, m_ldp32(m, x19) + 0x230u);
    m_st32(m, sp_va + 0x18u, id230);
    c->x[0] = m_ld64(m, x19 + 0x10u);
    c->x[1] = (uint64_t)(sp_va + 0x18u);
    c->x[2] = (m_ld8(m, x19 + 0x124u) == 0u) ? (uint64_t)x20 : m_ld64(m, 0x042d1c88u);
    c->x[3] = (uint64_t)(sp_va + 0x8cu);
    t41_call(c, 0x01cf1760ull, 0x01c88608ull);

    c->x[0] = m_ld64(m, x19 + 0x10u);
    c->x[1] = (uint64_t)m_ld16(m, sp_va + 0x8cu);
    c->x[2] = (uint64_t)m_ld16(m, sp_va + 0x8eu);
    c->x[3] = m_ld64(m, x19 + 0xd8u);
    t41_call(c, 0x025bf840ull, 0x01c8861cull);

    m_st64(m, sp_va + 0x28u, vt_base);
    c->x[0] = (uint64_t)x22_obj;
    t41_call_ext(c, hle_game_0152c0e0, 0x0152c0e0ull, 0x01c88628ull);

    c->x[0] = 1ull;
    c->sp   = saved_sp;
}

// P2.12: 0x0102a940 (185i): ActorTransform::calcBoneAttachMtx (uses explicit fmaf matching ARM64 fmla!)
ACNH_HOT void hle_game_0102a940(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x21 = (uint32_t)c->x[1];
    uint32_t x19 = (uint32_t)c->x[8];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0xf0ull);
    c->sp             = (uint64_t)sp_va;

    float s8 = 1.0f;
    if (m_ld8(m, x20 + 0x42du) != 0u) {
        c->x[0] = (uint64_t)(x20 + 0x418u);
        t41_call(c, 0x018050a0ull, 0x0102a980ull);
        s8 = v_get_f32(c, 0u);
    }

    int16_t  mdl_i = (int16_t)m_ld16(m, x20 + 0x340u);
    uint32_t arr38 = m_ldp32(m, x21 + 0x38u);
    uint32_t ent   = m_ldp32(m, arr38 + (uint32_t)((int64_t)mdl_i << 3));
    uint64_t obj   = m_ld64(m, ent);
    int16_t  bon_i = (int16_t)m_ld16(m, x20 + 0x342u);
    c->x[0] = obj;
    c->x[1] = (uint64_t)sp_va;
    c->x[2] = (uint64_t)(uint32_t)(int32_t)bon_i;
    t41_call(c, m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x70u), 0x0102a9b0ull);

    memcpy(m + x19, m + sp_va, 48u);
    uint8_t fl3b1 = m_ld8(m, x20 + 0x3b1u);
    if (fl3b1 == 0u) {
        m_st32(m, x20 + 0x278u, m_ld32(m, x19 + 0x0cu));
        m_st32(m, x20 + 0x27cu, m_ld32(m, x19 + 0x1cu));
        m_st32(m, x20 + 0x280u, m_ld32(m, x19 + 0x2cu));
    }

    // Exact ARM64 3x4 * 3x4 using fused fmaf() matching fmla v5/v7/v3.4s
    float a[3][4], b[3][4], r[3][4];
    for (uint32_t row = 0u; row < 3u; row++) {
        for (uint32_t col = 0u; col < 4u; col++) {
            a[row][col] = m_ldf32(m, x19 + (row << 4) + (col << 2));
            b[row][col] = m_ldf32(m, x20 + 0x344u + (row << 4) + (col << 2));
        }
    }
    for (uint32_t row = 0u; row < 3u; row++) {
        for (uint32_t col = 0u; col < 4u; col++) {
            float acc = b[0][col] * a[row][0];
            acc = fmaf(b[1][col], a[row][1], acc);
            acc = fmaf(b[2][col], a[row][2], acc);
            float add_t = (col == 3u) ? a[row][3] : 0.0f;
            r[row][col] = add_t + acc;
        }
    }
    for (uint32_t row = 0u; row < 3u; row++) {
        for (uint32_t col = 0u; col < 4u; col++) {
            m_stf32(m, x19 + (row << 4) + (col << 2), r[row][col]);
        }
    }
    if (fl3b1 != 0u) {
        m_stf32(m, x20 + 0x278u, r[0][3]);
        m_stf32(m, x20 + 0x27cu, r[1][3]);
        m_stf32(m, x20 + 0x280u, r[2][3]);
    }

    float sx = m_ldf32(m, x21 + 0x268u);
    float sy = m_ldf32(m, x21 + 0x26cu);
    float sz = m_ldf32(m, x21 + 0x270u);
    m_stf32(m, x20 + 0x2a0u, sx * m_ldf32(m, x20 + 0x3a4u));
    m_stf32(m, x20 + 0x2a4u, sz * m_ldf32(m, x20 + 0x3a8u));
    m_stf32(m, x20 + 0x2a8u, sx * m_ldf32(m, x20 + 0x3acu));

    float inv_x = 1.0f / sx;
    float inv_y = 1.0f / sy;
    float inv_z = 1.0f / sz;
    m_stf32(m, x19 + 0x00u, inv_x * r[0][0]);
    m_stf32(m, x19 + 0x04u, inv_y * r[0][1]);
    m_stf32(m, x19 + 0x08u, inv_z * r[0][2]);
    m_stf32(m, x19 + 0x10u, inv_x * r[1][0]);
    m_stf32(m, x19 + 0x14u, inv_y * r[1][1]);
    m_stf32(m, x19 + 0x18u, inv_z * r[1][2]);
    m_stf32(m, x19 + 0x20u, inv_x * r[2][0]);
    m_stf32(m, x19 + 0x24u, inv_y * r[2][1]);
    m_stf32(m, x19 + 0x28u, inv_z * r[2][2]);

    if (s8 != 1.0f) {
        uint32_t zero_va = m_ldp32(m, 0x042d06b0u);
        memcpy(m + sp_va + 0x60u, m + x20 + 0x3e4u, 48u);
        memcpy(m + sp_va + 0x30u, m + x19, 48u);

        float t0 = arm_fmin_f32(s8, 1.0f);
        float t  = (s8 < 0.0f) ? 0.0f : t0;

        float s9  = m_ldf32(m, sp_va + 0x6cu);
        float s10 = m_ldf32(m, sp_va + 0x7cu);
        float s11 = m_ldf32(m, sp_va + 0x8cu);
        float s12 = m_ldf32(m, sp_va + 0x3cu);
        float s13 = m_ldf32(m, sp_va + 0x4cu);
        float s14 = m_ldf32(m, sp_va + 0x5cu);

        uint32_t z0 = m_ld32(m, zero_va + 0u);
        uint32_t z1 = m_ld32(m, zero_va + 4u);
        uint32_t z2 = m_ld32(m, zero_va + 8u);
        m_st32(m, sp_va + 0x6cu, z0);
        m_st32(m, sp_va + 0x7cu, z1);
        m_st32(m, sp_va + 0x8cu, z2);
        m_st32(m, sp_va + 0x3cu, z0);
        m_st32(m, sp_va + 0x4cu, z1);
        m_st32(m, sp_va + 0x5cu, z2);

        v_setf32_zero_hi(c, 0u, t);
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(sp_va + 0x60u);
        c->x[2] = (uint64_t)(sp_va + 0x30u);
        t41_call(c, 0x02effbc0ull, 0x0102abd0ull);

        m_stf32(m, x19 + 0x0cu, s9  + (t * (s12 - s9)));
        m_stf32(m, x19 + 0x1cu, s10 + (t * (s13 - s10)));
        m_stf32(m, x19 + 0x2cu, s11 + (t * (s14 - s11)));
    }

    c->sp = saved_sp;
}

// P2.13: 0x025bda30 (239i): AStarGrid::expandNeighbors
ACNH_HOT void hle_game_025bda30(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x22 = (uint32_t)c->x[0];
    uint32_t x21 = (uint32_t)c->x[1];
    uint32_t eval_obj = (uint32_t)c->x[2];
    uint32_t n_dirs   = ((uint32_t)c->x[3] & 1u) ? 4u : 8u;
    uint64_t goal64   = c->x[4];

    static const int32_t kDx[8] = { -1,  1,  0,  0, -1,  1,  1, -1 };
    static const int32_t kDy[8] = {  0,  0, -1,  1, -1,  1, -1,  1 };

    uint32_t open_head_va = x22 + 0x28u;
    for (uint32_t dir = 0u; dir < n_dirs; dir++) {
        if ((m_ld8(m, x21 + 4u) & (1u << dir)) == 0u) continue;
        uint32_t gx = ((uint32_t)m_ld16(m, x21 + 0u) + (uint32_t)kDx[dir]) & 0xffffu;
        uint32_t gy = ((uint32_t)m_ld16(m, x21 + 2u) + (uint32_t)kDy[dir]) & 0xffffu;
        int32_t  rx = (int32_t)(gx - (uint32_t)m_ld16(m, x22 + 0u));
        if (rx < 0) continue;
        int32_t  ry = (int32_t)(gy - (uint32_t)m_ld16(m, x22 + 2u));
        if (ry < 0) continue;
        int32_t  gw = (int32_t)m_ld32(m, x22 + 0x0cu);
        if (rx >= gw) continue;
        int32_t  gh = (int32_t)m_ld32(m, x22 + 0x10u);
        if (ry >= gh) continue;

        uint32_t base  = m_ldp32(m, x22 + 0x20u);
        int32_t  nidx  = gw * ry + rx;
        uint64_t nb64  = (uint64_t)base + (int64_t)nidx * 0x28LL;
        if (nb64 == 0ull) continue;
        uint32_t nb    = (uint32_t)nb64;
        uint8_t  st    = m_ld8(m, nb + 6u);

        if (nb64 != goal64) {
            if (st == 3u) continue;
            if ((m_ld8(m, nb + 5u) & 0xf5u) != 0u) continue;
        }

        float base_g = m_ldf32(m, x21 + 8u);
        c->x[0] = (uint64_t)eval_obj;
        c->x[1] = (uint64_t)x21;
        c->x[2] = nb64;
        t41_call(c, m_ld64(m, m_ldp32(m, eval_obj)), 0x025bdbdcull);
        float new_g = base_g + v_get_f32(c, 0u);

        uint8_t cur_st = m_ld8(m, nb + 6u);
        if ((uint32_t)(cur_st - 1u) <= 1u) {
            if (!(new_g < m_ldf32(m, nb + 8u))) continue;
        }

        m_stf32(m, nb + 8u, new_g);
        m_st64(m,  nb + 0x10u, (uint64_t)x21);

        c->x[0] = (uint64_t)eval_obj;
        c->x[1] = nb64;
        c->x[2] = goal64;
        t41_call(c, m_ld64(m, m_ldp32(m, eval_obj) + 8u), 0x025bdc3cull);
        float new_f = new_g + v_get_f32(c, 0u);
        m_stf32(m, nb + 0x0cu, new_f);

        uint8_t st2 = m_ld8(m, nb + 6u);
        if (st2 == 2u) {
            m_st8(m, nb + 6u, 0u);
        } else if (st2 == 1u) {
            // Unlink nb from open list first
            uint64_t head = m_ld64(m, open_head_va);
            if (head != 0ull) {
                uint32_t prev_ptr_va = open_head_va;
                uint64_t cur = head;
                if (cur != nb64) {
                    for (;;) {
                        uint64_t nxt = m_ld64(m, (uint32_t)cur + 0x18u);
                        if (nxt == 0ull) {
                            prev_ptr_va = 0u;
                            break;
                        }
                        if (nxt == nb64) {
                            prev_ptr_va = (uint32_t)cur + 0x18u;
                            break;
                        }
                        cur = nxt;
                    }
                }
                if (prev_ptr_va != 0u) {
                    m_st64(m, prev_ptr_va, m_ld64(m, nb + 0x18u));
                }
            }
            // Re-insert into sorted open list (note: preserves exact state==1 branch)
            uint64_t cur = m_ld64(m, open_head_va);
            uint32_t ins_va = open_head_va;
            if (cur != 0ull) {
                float f_key = m_ldf32(m, nb + 0x0cu);
                while (cur != 0ull && !(m_ldf32(m, (uint32_t)cur + 0x0cu) > f_key)) {
                    ins_va = (uint32_t)cur + 0x18u;
                    cur = m_ld64(m, ins_va);
                }
            }
            m_st64(m, nb + 0x18u, cur);
            if (cur != 0ull) {
                m_st8(m, nb + 6u, 1u);
            }
            m_st64(m, ins_va, nb64);
            continue;
        }

        // Insert into sorted open list (st2 != 1)
        {
            uint64_t cur = m_ld64(m, open_head_va);
            uint32_t ins_va = open_head_va;
            while (cur != 0ull && !(m_ldf32(m, (uint32_t)cur + 0x0cu) > new_f)) {
                ins_va = (uint32_t)cur + 0x18u;
                cur = m_ld64(m, ins_va);
            }
            m_st64(m, nb + 0x18u, cur);
            m_st64(m, ins_va, nb64);
            m_st8(m,  nb + 6u, 1u);
        }
    }
}

// ============================================================================
// Priority 3 — Player P2/P3 & Camera Focus (10 PCs)
// ============================================================================

// Shared exact inline for 0x01e6a8b0 / 0x020630c0 (82i): BCSV::getRowPtr
static uint64_t t41_bcsv_get_row_01e6a8b0(const uint8_t *m, uint32_t tbl, uint32_t idx) {
    int32_t cnt = (int32_t)m_ld32(m, tbl + 0x1c0u);
    if (cnt >= 1) {
        if ((uint32_t)cnt <= idx) return 0ull;
        uint32_t cap  = m_ld32(m, tbl + 0x1b0u);
        uint32_t arr  = m_ldp32(m, tbl + 0x1b8u);
        uint32_t slot = (cap > idx) ? (uint32_t)((int64_t)(int32_t)idx << 3) : 0u;
        return m_ld64(m, arr + slot);
    }
    // Inlined 0x02666670
    uint64_t p_b0 = m_ld64(m, tbl + 0xb0u);
    if (p_b0 == 0ull) return 0ull;
    uint64_t hdr64 = m_ld64(m, (uint32_t)p_b0 + 8u);
    if (hdr64 == 0ull) return 0ull;
    uint32_t hdr = (uint32_t)hdr64;
    if (m_ld32(m, tbl + 0xc8u) > idx) {
        uint32_t flags = m_ldp32(m, tbl + 0xd0u);
        if (m_ld8(m, (uint32_t)(flags + (int32_t)idx)) == 0u) return 0ull;
    }
    uint32_t row_cnt = m_ld32(m, hdr + 0u);
    if (row_cnt <= idx) return 0ull;
    uint32_t row_sz  = m_ld32(m, hdr + 4u);
    if (row_sz == 0u) return 0ull;
    uint32_t col_cnt = (uint32_t)m_ld16(m, hdr + 8u);
    if (col_cnt == 0u) return 0ull;
    uint32_t hdr_sz  = (m_ld8(m, hdr + 0xau) != 0u) ? 0x1cu : 0x0cu;
    uint32_t off     = row_sz * idx + (col_cnt << 3) + hdr_sz;
    return hdr64 + (uint64_t)off;
}

// Shared exact inline for 0x01e70930 (43i): getActionParamRow(idx)
static uint64_t t41_get_action_row_01e70930(Cpu *c, uint32_t idx) {
    uint8_t *m = c->mem;
    if (__builtin_expect((t41_ldarb(m, 0x045cca70u) & 1u) == 0u, 0)) {
        c->x[0] = 0x045cca70ull;
        t41_call(c, 0x0320e3e0ull, 0x01e709bcull);
        if ((uint32_t)c->x[0] != 0u) {
            m_st32(m, 0x045cc9f8u, 0u);
            c->x[0] = 0x045cca70ull;
            t41_call(c, 0x0320e3f0ull, 0x01e709d4ull);
        }
    }
    uint64_t mgr = m_ld64(m, m_ldp32(m, 0x042d3e00u));
    if (mgr == 0ull) return 0x045cc9f8ull;
    uint32_t tbl = (uint32_t)mgr + 0x20u;
    uint64_t row = t41_bcsv_get_row_01e6a8b0(m, tbl, idx);
    if (row != 0ull) return row;
    row = t41_bcsv_get_row_01e6a8b0(m, tbl, 0u);
    return (row != 0ull) ? row : 0x045cc9f8ull;
}

// P3.6: 0x01dd7d50 (5i -> 0x01e70930): Player::getActionParamRowById
ACNH_HOT void hle_game_01dd7d50(Cpu *c) {
    c->x[0] = t41_get_action_row_01e70930(c, (uint32_t)c->x[0]);
}

// P3.7: 0x01dd7040 (18i -> 0x01e70930): Player::getCurrentActionParamRow
ACNH_HOT void hle_game_01dd7040(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t p70 = m_ld64(m, (uint32_t)c->x[0] + 0x70u);
    uint32_t idx = 0u;
    if (p70 != 0ull) {
        uint32_t v = m_ld32(m, (uint32_t)p70 + 0x280u);
        if (v <= 0xeau) idx = v;
    }
    c->x[0] = t41_get_action_row_01e70930(c, idx);
}

// P3.8: 0x0101c6a0 (54i, pure leaf): Angle::diffDeg(out_abs, a, b) -> {-1, 0, +1}
ACNH_HOT void hle_game_0101c6a0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t dst = (uint32_t)c->x[0];
    float    s0  = v_get_f32(c, 0u);
    float    s1  = v_get_f32(c, 1u);
    float    s2  = m_ldf32(m, 0x039d5e80u); // 360.0f

    if (s0 > s2) {
        float q = (float)arm_fcvtzs_i32(s0 / s2);
        s0 = s0 - (q * s2);
    } else if (s0 < 0.0f) {
        float q = (float)arm_fcvtzs_i32((s0 / s2) + -1.0f);
        s0 = s0 - (q * s2);
    }

    if (s1 > s2) {
        float q = (float)arm_fcvtzs_i32(s1 / s2);
        s1 = s1 - (q * s2);
    } else if (s1 < 0.0f) {
        float q = (float)arm_fcvtzs_i32((s1 / s2) + -1.0f);
        s1 = s1 - (q * s2);
    }

    if (s0 == s1) {
        m_st32(m, dst, 0u);
        c->x[0] = 0ull;
        return;
    }

    float d_ab = s0 - s1;
    float d_ba = s1 - s0;
    float s3   = (s1 < s0) ? d_ab : d_ba;
    float c180 = m_ldf32(m, 0x039d6180u); // 180.0f

    if (s3 > c180) {
        m_stf32(m, dst, s2 - s3);
        c->x[0] = (s1 < s0) ? 1ull : 0xffffffffull;
    } else {
        m_stf32(m, dst, s3);
        c->x[0] = (s1 < s0) ? 0xffffffffull : 1ull;
    }
}

// P3.10: 0x01e70300 (35i): Camera::getPlayerFocusPos
ACNH_HOT void hle_game_01e70300(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x20     = (uint32_t)c->x[0];
    uint64_t def_p   = m_ld64(m, 0x042d06b0u);

    c->x[0] = (uint64_t)x20;
    t41_call_ext(c, hle_game_01da4020, 0x01da4020ull, 0x01e70318ull);
    if ((c->x[0] & 1ull) == 0ull || m_ld8(m, x20) > 7u) {
        c->x[0] = def_p;
        return;
    }
    uint64_t mgr = m_ld64(m, m_ldp32(m, 0x042d3e00u));
    uint64_t base = mgr + 0xc04ull;
    c->x[0] = (uint64_t)x20;
    t41_call_ext(c, hle_game_01da4020, 0x01da4020ull, 0x01e70348ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = base;
        return;
    }
    int8_t id_s = (int8_t)m_ld8(m, x20);
    uint8_t id_u = (uint8_t)id_s;
    c->x[0] = (id_u < 8u) ? (base + (uint64_t)((int64_t)id_s * 12LL)) : base;
}

// Fast-path SafeString::assureTerminationImpl_ (vtable[+0x18])
ACNH_ALWAYS_INLINE void t41_ss_assure_term(Cpu *c, uint64_t ss64, uint64_t ret_lr) {
    uint8_t *m   = c->mem;
    uint32_t ss  = (uint32_t)ss64;
    uint64_t vfn = m_ld64(m, m_ldp32(m, ss) + 0x18u);
    if (__builtin_expect(vfn == 0x010019c0ull, 1)) return;
    if (vfn == 0x02990780ull) {
        uint32_t buf = m_ldp32(m, ss + 0x08u);
        int32_t  cap = (int32_t)m_ld32(m, ss + 0x10u);
        m_st8(m, (uint32_t)(buf + cap - 1), 0u);
        return;
    }
    c->x[0] = ss64;
    t41_call(c, vfn, ret_lr);
}

// Inlined 0x0265faf0 (75i): BCSV row string column lookup for hash 0x85cf1615
static uint64_t t41_bcsv_get_str_0265faf0(uint8_t *m, uint64_t row64) {
    uint32_t row = (uint32_t)row64;
    uint64_t res = 0ull;
    if (m_ld32(m, row) != 0u) {
        uint32_t init_va = m_ldp32(m, 0x04300c50u);
        uint32_t tbl_va  = m_ldp32(m, 0x04300c58u);
        for (;;) {
            if (m_ld8(m, init_va) == 0u) {
                m_st8(m, init_va, 1u);
                m_st64(m, tbl_va + 0u, 0xffffffffffffffffull);
                m_st64(m, tbl_va + 8u, 0xffffffffffffffffull);
                uint32_t rel = m_ld32(m, row);
                if (rel == 0u) break;
                uint32_t hdr = row - rel;
                if (hdr == 0u) break;
                uint32_t cols = hdr + ((m_ld8(m, hdr + 0xau) == 0u) ? 0x0cu : 0x1cu);
                if (cols == 0u) break;
                uint32_t cnt = (uint32_t)m_ld16(m, hdr + 8u);
                m_st32(m, tbl_va + 0x0cu, 0xfffffffeu);
                if (cnt == 0u) break;
                int found = 0;
                for (uint32_t k = 0u; k < cnt; k++) {
                    if (m_ld32(m, cols + (k << 3)) == 0x85cf1615u) {
                        uint32_t off = m_ld32(m, cols + (k << 3) + 4u);
                        if (off == 0xffffffffu) off = 0u;
                        m_st32(m, tbl_va + 0x0cu, off);
                        found = 1;
                        break;
                    }
                }
                if (!found || m_ld32(m, row) == 0u) break;
                continue;
            }
            int32_t off = (int32_t)m_ld32(m, tbl_va + 0x0cu);
            if (off >= 0) {
                res = row64 + (int64_t)off;
                break;
            }
            if (off != -1) break;
            uint32_t rel = m_ld32(m, row);
            if (rel == 0u) break;
            uint32_t hdr = row - rel;
            if (hdr == 0u) break;
            uint32_t cols = hdr + ((m_ld8(m, hdr + 0xau) == 0u) ? 0x0cu : 0x1cu);
            if (cols == 0u) break;
            uint32_t cnt = (uint32_t)m_ld16(m, hdr + 8u);
            m_st32(m, tbl_va + 0x0cu, 0xfffffffeu);
            if (cnt == 0u) break;
            int found = 0;
            for (uint32_t k = 0u; k < cnt; k++) {
                if (m_ld32(m, cols + (k << 3)) == 0x85cf1615u) {
                    uint32_t c_off = m_ld32(m, cols + (k << 3) + 4u);
                    if (c_off == 0xffffffffu) c_off = 0u;
                    m_st32(m, tbl_va + 0x0cu, c_off);
                    found = 1;
                    break;
                }
            }
            if (!found || m_ld32(m, row) == 0u) break;
        }
    }
    uint64_t fallback = m_ld64(m, m_ldp32(m, 0x043136b0u));
    return (res == 0ull) ? fallback : res;
}

// P3.9: 0x0265f8d0 (135i): SoundParam::findByKind
ACNH_HOT void hle_game_0265f8d0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x20 = c->x[0];
    uint64_t x1_out = c->x[1];
    uint32_t x21 = (uint32_t)c->x[2];

    uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d0e18u));
    uint32_t x22 = m_ldp32(m, mgr + 0x1a9608u);
    int32_t  w24 = (int32_t)m_ld32(m, x22 + 0x1c0u);

    if (w24 <= 0) {
        uint64_t p_b0 = m_ld64(m, x22 + 0xb0u);
        if (p_b0 == 0ull) return;
        uint64_t hdr = m_ld64(m, (uint32_t)p_b0 + 8u);
        if (hdr == 0ull) return;
        w24 = (int32_t)m_ld32(m, (uint32_t)hdr);
        if (w24 == 0) return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x90ull);
    c->sp             = (uint64_t)sp_va;

    uint8_t  nul_ch   = m_ld8(m, m_ldp32(m, 0x042d0660u));
    uint64_t str_vtbl = m_ld64(m, 0x042d0668u) + 0x10ull;

    uint64_t matched_row = 0ull;
    for (uint32_t idx = 0u; idx < (uint32_t)w24; idx++) {
        uint64_t row64 = t41_bcsv_get_row_01e6a8b0(m, x22, idx);
        uint64_t s_row = t41_bcsv_get_str_0265faf0(m, row64);
        m_st64(m, sp_va + 0x20u, str_vtbl);
        m_st64(m, sp_va + 0x28u, s_row);

        int32_t kind = (int32_t)m_ld32(m, x21);
        uint64_t s_tgt;
        if ((uint32_t)kind <= 0xdu) {
            t41_call(c, 0x026600d0ull, 0x0265f974ull);
            s_tgt = m_ld64(m, (uint32_t)c->x[0] + (uint32_t)((int64_t)kind << 3));
        } else {
            s_tgt = 0x039b9d8full;
        }
        m_st64(m, sp_va + 0x10u, str_vtbl);
        m_st64(m, sp_va + 0x18u, s_tgt);

        t41_ss_assure_term(c, (uint64_t)(sp_va + 0x20u), 0x0265f98cull);
        t41_ss_assure_term(c, (uint64_t)(sp_va + 0x20u), 0x0265f99cull);
        uint64_t p_a = m_ld64(m, sp_va + 0x28u);
        t41_ss_assure_term(c, (uint64_t)(sp_va + 0x10u), 0x0265f9b0ull);
        uint64_t p_b = m_ld64(m, sp_va + 0x18u);

        int eq = 0;
        if (p_a == p_b) {
            eq = 1;
        } else {
            uint32_t sa = (uint32_t)p_a;
            uint32_t sb = (uint32_t)p_b;
            for (uint32_t k = 0u; k <= 0x80000u; k += 3u) {
                uint8_t c0 = m_ld8(m, sa + k);
                if (c0 != m_ld8(m, sb + k)) break;
                if (c0 == nul_ch) { eq = 1; break; }
                uint8_t c1 = m_ld8(m, sa + k + 1u);
                if (c1 != m_ld8(m, sb + k + 1u)) break;
                if (c1 == nul_ch) { eq = 1; break; }
                uint8_t c2 = m_ld8(m, sa + k + 2u);
                if (c2 != m_ld8(m, sb + k + 2u)) break;
                if (c2 == nul_ch) { eq = 1; break; }
            }
        }
        if (eq) {
            matched_row = row64;
            break;
        }
    }

    if (matched_row != 0ull) {
        if (x20 != 0ull) {
            c->x[0] = matched_row;
            t41_call_ext(c, hle_game_02665ea0, 0x02665ea0ull, 0x0265fa44ull);
            uint32_t rid = (uint32_t)c->x[0];
            uint32_t tbl = m_ldp32(m, 0x04300e90u);
            uint32_t val = 0u;
            if (rid < m_ld32(m, tbl)) {
                uint32_t v = (uint32_t)m_ld16(m, m_ldp32(m, tbl + 8u) + (uint32_t)((int32_t)rid << 1));
                if (v <= 8u) val = v;
            }
            m_st32(m, (uint32_t)x20, val);
        }
        if (x1_out != 0ull) {
            c->x[0] = matched_row;
            t41_call_ext(c, hle_game_02665ea0, 0x02665ea0ull, 0x0265fa80ull);
            uint32_t rid = (uint32_t)c->x[0];
            uint32_t tbl = m_ldp32(m, 0x04300e98u);
            uint32_t val = 0u;
            if (rid < m_ld32(m, tbl)) {
                uint32_t v = (uint32_t)m_ld16(m, m_ldp32(m, tbl + 8u) + (uint32_t)((int32_t)rid << 1));
                if (v <= 8u) val = v;
            }
            m_st32(m, (uint32_t)x1_out, val);
        }
    }

    c->sp = saved_sp;
}

// P3.5: 0x01dfd2f0 (165i): Player::calcDemoReadyTargetPos -> returns (s0, s1, s2)
ACNH_HOT void hle_game_01dfd2f0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint64_t x22 = c->x[1];
    uint64_t x21 = c->x[2];
    uint64_t x19 = c->x[3];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x90ull);
    c->sp             = (uint64_t)sp_va;

    if (x22 != 0ull) {
        uint32_t p68 = m_ldp32(m, x20 + 0x68u);
        m_st32(m, (uint32_t)x22 + 0u, m_ld32(m, p68 + 0x278u));
        m_st32(m, (uint32_t)x22 + 4u, m_ld32(m, p68 + 0x27cu));
        m_st32(m, (uint32_t)x22 + 8u, m_ld32(m, p68 + 0x280u));
    }
    if (x21 != 0ull) {
        m_st8(m, (uint32_t)x21, 0u);
    }

    // Inlined 0x01da7b10 (x20 + 0x15e8) -> 0x011f5cb0
    c->x[0] = (uint64_t)(x20 + 0x15e8u);
    t41_call(c, 0x011f5cb0ull, 0x01dfd358ull);
    m_st32(m, sp_va + 0x58u, (uint32_t)c->x[0]); // x29 - 0x28
    m_st32(m, sp_va + 0u, m_ld32(m, x20 + 0x230u));

    c->x[0] = (uint64_t)(sp_va + 0x10u);
    c->x[1] = (uint64_t)(sp_va + 0x58u);
    c->x[2] = (uint64_t)sp_va;
    c->x[3] = 0ull;
    t41_call_ext(c, hle_game_0103fef0, 0x0103fef0ull, 0x01dfd378ull);

    uint64_t obj = m_ld64(m, sp_va + 0x10u);
    if (obj != 0ull) {
        t41_init_rtti_guard(c, 0x042d1dc0u, 0x042d1620u, 0x042d1dc8u,
                            0x01dfd558ull, 0x01dfd580ull);
        c->x[0] = obj;
        c->x[1] = m_ld64(m, 0x042d1dc8u);
        t41_call(c, m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x20u), 0x01dfd3a8ull);
        if ((c->x[0] & 1ull) == 0ull) {
            m_st8(m, sp_va + 0x1au, 0u);
        }
    }

    float rx, ry, rz;
    uint64_t obj2 = m_ld64(m, sp_va + 0x10u);
    uint64_t tgt_pos = 0ull;
    if (obj2 != 0ull && m_ld8(m, sp_va + 0x18u) != 0u && m_ld8(m, sp_va + 0x1au) != 0u) {
        c->x[0] = obj2;
        t41_call(c, m_ld64(m, m_ldp32(m, (uint32_t)obj2) + 0x108u), 0x01dfd3d4ull);
        tgt_pos = c->x[0];
    }

    if (tgt_pos != 0ull) {
        uint32_t x23 = (uint32_t)tgt_pos;
        if (x22 != 0ull) {
            m_st32(m, (uint32_t)x22 + 0u, m_ld32(m, x23 + 0u));
            m_st32(m, (uint32_t)x22 + 4u, m_ld32(m, x23 + 4u));
            m_st32(m, (uint32_t)x22 + 8u, m_ld32(m, x23 + 8u));
        }
        if (x21 != 0ull) {
            m_st8(m, (uint32_t)x21, 1u);
        }
        uint32_t p68 = m_ldp32(m, x20 + 0x68u);
        float s9  = m_ldf32(m, p68 + 0x278u) - m_ldf32(m, x23 + 0u);
        float s10 = m_ldf32(m, p68 + 0x280u) - m_ldf32(m, x23 + 8u);
        float s12_sq = s9 * s9;
        float s13_sq = s10 * s10;
        float s8 = arm_fsqrt_f32(c, s12_sq + s13_sq);

        float s11 = 0.0f;
        float len = arm_fsqrt_f32(c, (s12_sq + s11) + s13_sq);
        if (len > 0.0f) {
            float inv = 1.0f / len;
            s9  = s9  * inv;
            s11 = inv * 0.0f;
            s10 = s10 * inv;
        }

        t41_call_ext(c, hle_game_01e6fb50, 0x01e6fb50ull, 0x01dfd484ull);
        uint32_t p360 = (uint32_t)c->x[0] + 0x360u;
        c->x[0] = (uint64_t)p360;
        t41_call(c, m_ld64(m, m_ldp32(m, p360) + 0xf0u), 0x01dfd498ull);
        float s12 = m_ldf32(m, (uint32_t)c->x[0]);

        float px = (s9  * s12) + m_ldf32(m, x23 + 0u);
        float py = (s11 * s12) + m_ldf32(m, x23 + 4u);
        float pz = (s10 * s12) + m_ldf32(m, x23 + 8u);
        m_stf32(m, sp_va + 0u, px);
        m_stf32(m, sp_va + 4u, py);
        m_stf32(m, sp_va + 8u, pz);

        c->x[0] = (uint64_t)x20;
        c->x[1] = (uint64_t)sp_va;
        c->x[2] = 0ull;
        t41_call(c, 0x01dad150ull, 0x01dfd4d4ull);
        ry = v_get_f32(c, 0u) + m_ldf32(m, sp_va + 4u);
        m_stf32(m, sp_va + 4u, ry);

        if (x19 != 0ull) {
            uint8_t flag = ((s12 - s8) > 0.25f) ? 1u : 0u;
            m_st8(m, (uint32_t)x19, flag);
        }
        rx = m_ldf32(m, sp_va + 0u);
        rz = m_ldf32(m, sp_va + 8u);
    } else {
        uint32_t p68 = m_ldp32(m, x20 + 0x68u);
        rx = m_ldf32(m, p68 + 0x278u);
        ry = m_ldf32(m, p68 + 0x27cu);
        rz = m_ldf32(m, p68 + 0x280u);
    }

    // 0x01040040 is 1-insn ret
    v_setf32_zero_hi(c, 0u, rx);
    v_setf32_zero_hi(c, 1u, ry);
    v_setf32_zero_hi(c, 2u, rz);
    c->sp = saved_sp;
}

// Inlined 0x01e99510 (14i): unpack fixed-point vec3 (i32*0.001, i16*0.25, i32*0.001)
ACNH_ALWAYS_INLINE void t41_unpack_pos_01e99510(const uint8_t *m, uint32_t src, float out[3]) {
    float c_001 = m_ldf32(m, 0x039d6404u); // 0.001f
    out[0] = (float)(int32_t)m_ld32(m, src + 0u) * c_001;
    out[1] = (float)(int32_t)(int16_t)m_ld16(m, src + 4u) * 0.25f;
    out[2] = (float)(int32_t)m_ld32(m, src + 6u) * c_001;
}

// Inlined 0x01e99550 (20i): pack fixed-point vec3
ACNH_ALWAYS_INLINE void t41_pack_pos_01e99550(uint8_t *m, uint32_t dst, uint32_t src) {
    float c_1000 = m_ldf32(m, 0x039d5df8u); // 999.99994f
    int32_t vx = arm_fcvtzs_i32(m_ldf32(m, src + 0u) * c_1000);
    int32_t vy = arm_fcvtzs_i32(m_ldf32(m, src + 4u) * 4.0f);
    if (vy >= 0x7fff) vy = 0x7fff;
    if (vy <= -0x8000) vy = -0x8000;
    int32_t vz = arm_fcvtzs_i32(m_ldf32(m, src + 8u) * c_1000);
    m_st32(m, dst + 0u, (uint32_t)vx);
    m_st16(m, dst + 4u, (uint16_t)(int16_t)vy);
    m_st32(m, dst + 6u, (uint32_t)vz);
}

// P3.4: 0x01dfdf20 (299i): Player::calcDemoReadyMove
ACNH_HOT void hle_game_01dfdf20(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0xc0ull);
    c->sp             = (uint64_t)sp_va;

    // Inlined 0x01dc80a0
    uint32_t w20 = (m_ld32(m, x19 + 0x178u) == 0u) ? 1u : 0u;
    // Inlined 0x01da7b10 -> 0x011f5cb0
    c->x[0] = (uint64_t)(x19 + 0x15e8u);
    t41_call(c, 0x011f5cb0ull, 0x01dfdf50ull);
    m_st32(m, sp_va + 0x78u, (uint32_t)c->x[0]); // x29 - 0x38
    m_st32(m, sp_va + 0x30u, m_ld32(m, x19 + 0x230u));

    c->x[0] = (uint64_t)(sp_va + 0x68u); // x29 - 0x48
    c->x[1] = (uint64_t)(sp_va + 0x78u);
    c->x[2] = (uint64_t)(sp_va + 0x30u);
    c->x[3] = 0ull;
    t41_call_ext(c, hle_game_0103fef0, 0x0103fef0ull, 0x01dfdf70ull);

    uint64_t p1 = m_ld64(m, sp_va + 0x68u);
    if (p1 != 0ull) {
        t41_init_rtti_guard(c, 0x042d1dc0u, 0x042d1620u, 0x042d1dc8u,
                            0x01dfe304ull, 0x01dfe32cull);
        c->x[0] = p1;
        c->x[1] = m_ld64(m, 0x042d1dc8u);
        t41_call(c, m_ld64(m, m_ldp32(m, (uint32_t)p1) + 0x20u), 0x01dfdfa0ull);
        if ((c->x[0] & 1ull) == 0ull) {
            m_st8(m, sp_va + 0x72u, 0u); // x29 - 0x3e
        }
    }

    if (w20 != 0u) {
        if (m_ld64(m, sp_va + 0x68u) == 0ull ||
            m_ld8(m, sp_va + 0x70u) == 0u ||
            m_ld8(m, sp_va + 0x72u) == 0u) {
            c->sp = saved_sp;
            return;
        }
    }

    m_st8(m, sp_va + 0x64u, 0u); // x29 - 0x4c
    m_st8(m, sp_va + 0x60u, 0u); // x29 - 0x50
    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)(sp_va + 0x50u);
    c->x[2] = (uint64_t)(sp_va + 0x64u);
    c->x[3] = (uint64_t)(sp_va + 0x60u);
    hle_game_01dfd2f0(c);
    m_stf32(m, sp_va + 0x40u, v_get_f32(c, 0u));
    m_stf32(m, sp_va + 0x44u, v_get_f32(c, 1u));
    m_stf32(m, sp_va + 0x48u, v_get_f32(c, 2u));

    c->x[0] = (uint64_t)x19;
    t41_call(c, 0x01e2a3d0ull, 0x01dfdff0ull);

    uint64_t str_vtbl = m_ld64(m, 0x042d0668u) + 0x10ull;
    m_st32(m, x19 + 0x12ecu, 2u);
    m_st64(m, sp_va + 0x30u, str_vtbl);
    m_st64(m, sp_va + 0x38u, 0x0393b1d7ull); // "PlayerDemoReadyMove"

    if (w20 != 0u) {
        uint32_t x21 = x19 + 0x1018u;
        c->x[0] = (uint64_t)x19;
        t41_call_ext(c, hle_game_01dd5bf0, 0x01dd5bf0ull, 0x01dfe024ull);
        if ((uint32_t)c->x[0] == 0xeu &&
            m_ld8(m, x19 + 0x1024u) == 0u &&
            m_ld8(m, x19 + 0x1022u) == 0u) {
            m_st32(m, sp_va + 0x10u, m_ld32(m, x19 + 0x230u));
            c->x[0] = (uint64_t)(sp_va + 0x20u);
            c->x[1] = (uint64_t)(sp_va + 0x78u);
            c->x[2] = (uint64_t)(sp_va + 0x10u);
            c->x[3] = 0ull;
            t41_call_ext(c, hle_game_0103fef0, 0x0103fef0ull, 0x01dfe064ull);

            uint64_t q0 = m_ld64(m, sp_va + 0x20u);
            t41_init_rtti_guard(c, 0x042d2630u, 0x042d2640u, 0x042d2638u,
                                0x01dfe344ull, 0x01dfe374ull);
            if (q0 != 0ull) {
                c->x[0] = q0;
                c->x[1] = m_ld64(m, 0x042d2638u);
                t41_call(c, m_ld64(m, m_ldp32(m, (uint32_t)q0) + 0x20u), 0x01dfe090ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    m_st32(m, sp_va + 8u, m_ld32(m, x19 + 0x230u));
                    c->x[0] = (uint64_t)(sp_va + 0x10u);
                    c->x[1] = (uint64_t)(sp_va + 0x78u);
                    c->x[2] = (uint64_t)(sp_va + 8u);
                    c->x[3] = 0ull;
                    t41_call_ext(c, hle_game_0103fef0, 0x0103fef0ull, 0x01dfe0b0ull);
                    uint64_t q1 = m_ld64(m, sp_va + 0x10u);
                    if (q1 != 0ull) {
                        t41_init_rtti_guard(c, 0x042d1dc0u, 0x042d1620u, 0x042d1dc8u,
                                            0x01dfe394ull, 0x01dfe3c4ull);
                        c->x[0] = q1;
                        c->x[1] = m_ld64(m, 0x042d1dc8u);
                        t41_call(c, m_ld64(m, m_ldp32(m, (uint32_t)q1) + 0x20u), 0x01dfe0dcull);
                        if ((c->x[0] & 1ull) == 0ull) {
                            m_st8(m, sp_va + 0x1au, 0u);
                        }
                    }
                    uint64_t q2 = m_ld64(m, sp_va + 0x10u);
                    if (q2 != 0ull && m_ld8(m, sp_va + 0x18u) != 0u &&
                        m_ld8(m, sp_va + 0x1au) != 0u &&
                        (m_ld8(m, (uint32_t)q2 + 0x286u) & 0x40u) == 0u) {
                        m_st8(m, x19 + 0x1022u, 1u);
                        m_st8(m, x19 + 0x1023u, m_ld8(m, sp_va + 0x60u));
                    }
                }
            }
        }

        uint32_t w24 = (m_ld8(m, x19 + 0x1023u) != 0u) ? 1u : 0u;
        if (m_ld8(m, x19 + 0x1022u) != 0u) {
            float up[3];
            t41_unpack_pos_01e99510(m, x21, up);
            if (up[2] == 0.0f && up[0] == 0.0f && up[1] == 0.0f) {
                t41_pack_pos_01e99550(m, x21, sp_va + 0x40u);
            }
        } else {
            w24 = 0u;
        }

        c->x[0] = (uint64_t)x19;
        t41_call_ext(c, hle_game_017bc0b0, 0x017bc0b0ull, 0x01dfe180ull);
        c->x[1] = (uint64_t)(sp_va + 0x30u);
        c->x[2] = 0ull;
        t41_call_ext(c, hle_game_017d1e60, 0x017d1e60ull, 0x01dfe18cull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)x19;
            c->x[1] = 1ull;
            t41_call(c, 0x01dfd590ull, 0x01dfe19cull);
            m_st32(m, x19 + 0x12ecu, 0u);
            c->x[0] = (uint64_t)x19;
            t41_call_ext(c, hle_game_017bc0b0, 0x017bc0b0ull, 0x01dfe1a8ull);
            c->x[1] = 0ull;
            t41_call(c, 0x017d6970ull, 0x01dfe1b0ull);
            if ((c->x[0] & 1ull) != 0ull) {
                m_st32(m, x19 + 0x12ecu, 2u);
                c->x[0] = (uint64_t)x19;
                c->x[1] = 6ull;
                t41_call(c, 0x01daa970ull, 0x01dfe1c8ull);
            }
        } else if (w24 != 0u && (m_ld8(m, x19 + 0xf02u) & 4u) == 0u) {
            c->x[0] = (uint64_t)x19;
            c->x[1] = 1ull;
            t41_call(c, 0x01dfd590ull, 0x01dfe1e4ull);
            m_st32(m, x19 + 0xf00u, m_ld32(m, x19 + 0xf00u) | 0x40000u);
            c->x[0] = (uint64_t)x19;
            t41_call(c, 0x017be330ull, 0x01dfe1f8ull);
            c->x[1] = (uint64_t)(sp_va + 0x30u);
            c->x[2] = 6ull;
            c->x[3] = 0ull;
            c->x[4] = 0ull;
            t41_call(c, 0x017d4f50ull, 0x01dfe20cull);
            m_st32(m, x19 + 0x12ecu, 0u);
        } else {
            c->x[0] = (uint64_t)x19;
            c->x[1] = 0ull;
            t41_call(c, 0x01dfd590ull, 0x01dfe220ull);
        }

        c->x[0] = (uint64_t)x19;
        t41_call_ext(c, hle_game_017bc0b0, 0x017bc0b0ull, 0x01dfe228ull);
        c->x[1] = (uint64_t)(sp_va + 0x30u);
        c->x[2] = 0ull;
        t41_call_ext(c, hle_game_017d1e60, 0x017d1e60ull, 0x01dfe234ull);
        if ((c->x[0] & 1ull) != 0ull) {
            float up[3];
            t41_unpack_pos_01e99510(m, x21, up);
            m_stf32(m, sp_va + 0x20u, up[0]);
            m_stf32(m, sp_va + 0x24u, up[1]);
            m_stf32(m, sp_va + 0x28u, up[2]);
            v_setf32_zero_hi(c, 0u, m_ldf32(m, 0x039d6328u)); // 0.2f
            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)(sp_va + 0x20u);
            t41_call(c, 0x01db1030ull, 0x01dfe25cull);
        }
    }

    c->x[0] = (uint64_t)x19;
    t41_call_ext(c, hle_game_01dd5bf0, 0x01dd5bf0ull, 0x01dfe264ull);
    if ((uint32_t)c->x[0] != 0xeu) {
        c->x[0] = (uint64_t)x19;
        c->x[1] = 6ull;
        t41_call(c, 0x01daa970ull, 0x01dfe2c0ull);
    } else if (w20 == 0u) {
        v_setf32_zero_hi(c, 0u, 0.25f);
        c->x[0] = (uint64_t)x19;
        c->x[1] = 0ull;
        t41_call(c, 0x01daa320ull, 0x01dfe280ull);
        if (v_get_f32(c, 0u) > 1.0f) {
            c->x[0] = (uint64_t)x19;
            t41_call(c, 0x017be330ull, 0x01dfe294ull);
            m_st64(m, sp_va + 0x20u, str_vtbl);
            m_st64(m, sp_va + 0x28u, 0x0393b1d7ull);
            c->x[1] = (uint64_t)(sp_va + 0x20u);
            c->x[2] = 6ull;
            c->x[3] = 0ull;
            c->x[4] = 0ull;
            t41_call(c, 0x017d4f50ull, 0x01dfe2b0ull);
        } else {
            c->x[0] = (uint64_t)x19;
            c->x[1] = 6ull;
            t41_call(c, 0x01daa970ull, 0x01dfe2ccull);
        }
        c->x[0] = (uint64_t)x19;
        c->x[1] = 0ull;
        t41_call(c, 0x01daa3f0ull, 0x01dfe2d8ull);
    }

    c->sp = saved_sp;
}

// Helper for 0x017c6ab0: exact inlined 0x029aa200 (59i) 2D line intersection
static float t41_line_isect_029aa200(uint8_t *m, uint32_t l0, uint32_t l1,
                                     uint32_t out_t0, uint32_t out_t1) {
    float d1x = m_ldf32(m, l1 + 8u),  d1y = m_ldf32(m, l1 + 0xcu);
    float d0x = m_ldf32(m, l0 + 8u),  d0y = m_ldf32(m, l0 + 0xcu);
    float det = (d0x * d1y) - (d0y * d1x);
    float eps_p = m_ldf32(m, 0x039d6484u);
    float eps_n = m_ldf32(m, 0x039d6400u);

    if ((det <= eps_p) && (det >= eps_n)) {
        if (out_t0 != 0u) {
            m_st32(m, out_t0, 0u);
            d1x = m_ldf32(m, l1 + 8u);
            d1y = m_ldf32(m, l1 + 0xcu);
        }
        float p0x = m_ldf32(m, l0 + 0u), p0y = m_ldf32(m, l0 + 4u);
        float p1x = m_ldf32(m, l1 + 0u), p1y = m_ldf32(m, l1 + 4u);
        float t = ((p0x - p1x) * d1x) + ((p0y - p1y) * d1y);
        float rx = p0x - (p1x + (d1x * t));
        float ry = p0y - (p1y + (d1y * t));
        if (out_t1 != 0u) m_stf32(m, out_t1, t);
        return (rx * rx) + (ry * ry);
    }

    if (out_t0 != 0u) {
        float p1x = m_ldf32(m, l1 + 0u), p1y = m_ldf32(m, l1 + 4u);
        float p0x = m_ldf32(m, l0 + 0u), p0y = m_ldf32(m, l0 + 4u);
        float num = (d1x * (p1y - p0y)) - (d1y * (p1x - p0x));
        m_stf32(m, out_t0, num / arm_fneg_f32(det));
    }
    if (out_t1 != 0u) {
        float p1x = m_ldf32(m, l1 + 0u), p1y = m_ldf32(m, l1 + 4u);
        float p0x = m_ldf32(m, l0 + 0u), p0y = m_ldf32(m, l0 + 4u);
        float r0x = m_ldf32(m, l0 + 8u), r0y = m_ldf32(m, l0 + 0xcu);
        float num = ((p1x - p0x) * r0y) - ((p1y - p0y) * r0x);
        m_stf32(m, out_t1, num / det);
    }
    return 0.0f;
}

// Helper for 0x017c6ab0: 6-call clearance probe used in all 4 quadrants x 3 steps
static int t41_probe_17c6ab0(Cpu *c, uint32_t sp_va,
                             float tx, float ty, float tz, float r_tgt,
                             float mx, float my, float mz, float r_mid, float s8_h) {
    uint8_t *m = c->mem;
    m_stf32(m, sp_va + 0x88u, tx);
    m_stf32(m, sp_va + 0x8cu, ty);
    m_stf32(m, sp_va + 0x90u, tz);
    m_stf32(m, sp_va + 0x94u, r_tgt);

    m_stf32(m, sp_va + 0x20u, mx);
    m_stf32(m, sp_va + 0x24u, my);
    m_stf32(m, sp_va + 0x28u, mz);

    m_stf32(m, sp_va + 0x38u, tx);
    m_stf32(m, sp_va + 0x3cu, ty);
    m_stf32(m, sp_va + 0x40u, tz);
    m_stf32(m, sp_va + 0x44u, r_tgt);

    c->x[0] = (uint64_t)(sp_va + 0x88u);
    c->x[1] = 0ull; c->x[2] = 0ull; c->x[3] = 0ull;
    t41_call_ext(c, hle_game_017c2d00, 0x017c2d00ull, 0x017c7010ull);
    if ((c->x[0] & 1ull) != 0ull) return 0;

    v_set_u32_zero_hi(c, 0u, m_ld32(m, sp_va + 0x44u));
    c->x[0] = (uint64_t)(sp_va + 0x38u);
    c->x[1] = 0ull;
    c->x[2] = (uint64_t)m_ld8(m, sp_va + 0x48u);
    c->x[3] = (uint64_t)m_ld8(m, sp_va + 0x49u);
    t41_call(c, 0x017c1bb0ull, 0x017c702cull);
    if ((c->x[0] & 1ull) != 0ull) return 0;

    uint32_t m0 = m_ld32(m, sp_va + 0x20u);
    uint32_t m1 = m_ld32(m, sp_va + 0x24u);
    uint32_t m2 = m_ld32(m, sp_va + 0x28u);
    m_st32(m,  sp_va + 0x88u, m0);
    m_st32(m,  sp_va + 0x8cu, m1);
    m_st32(m,  sp_va + 0x90u, m2);
    m_stf32(m, sp_va + 0x94u, r_mid);

    m_st32(m,  sp_va + 0x38u, m0);
    m_st32(m,  sp_va + 0x3cu, m1);
    m_st32(m,  sp_va + 0x40u, m2);
    m_stf32(m, sp_va + 0x44u, r_mid);

    c->x[0] = (uint64_t)(sp_va + 0x88u);
    c->x[1] = 0ull; c->x[2] = 0ull; c->x[3] = 0ull;
    t41_call_ext(c, hle_game_017c2d00, 0x017c2d00ull, 0x017c7070ull);
    if ((c->x[0] & 1ull) != 0ull) return 0;

    v_set_u32_zero_hi(c, 0u, m_ld32(m, sp_va + 0x44u));
    c->x[0] = (uint64_t)(sp_va + 0x38u);
    c->x[1] = 0ull;
    c->x[2] = (uint64_t)m_ld8(m, sp_va + 0x48u);
    c->x[3] = (uint64_t)m_ld8(m, sp_va + 0x49u);
    t41_call(c, 0x017c1bb0ull, 0x017c708cull);
    if ((c->x[0] & 1ull) != 0ull) return 0;

    v_setf32_zero_hi(c, 0u, s8_h);
    c->x[0] = (uint64_t)(sp_va + 0x20u);
    c->x[1] = 1ull;
    t41_call_ext(c, hle_game_017c1d20, 0x017c1d20ull, 0x017c70a0ull);
    if ((c->x[0] & 1ull) != 0ull) return 0;

    v_setf32_zero_hi(c, 0u, s8_h);
    c->x[0] = (uint64_t)(sp_va + 0x20u);
    c->x[1] = 0ull;
    t41_call_ext(c, hle_game_017c1d20, 0x017c1d20ull, 0x017c70b4ull);
    return ((c->x[0] & 1ull) == 0ull) ? 1 : 0;
}

// P3.3: 0x017c6ab0 (1146i): PlayerJump::checkJumpTarget
ACNH_HOT void hle_game_017c6ab0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x150ull);
    c->sp             = (uint64_t)sp_va;

    c->x[0] = (uint64_t)x19;
    t41_call(c, 0x017c02d0ull, 0x017c6ae8ull);
    float s10 = v_get_f32(c, 0u);
    float s11 = v_get_f32(c, 1u);
    float s12 = v_get_f32(c, 2u);

    t41_call_ext(c, hle_game_01e6fb50, 0x01e6fb50ull, 0x017c6af8ull);
    uint32_t p2a0 = (uint32_t)c->x[0] + 0x2a0u;
    c->x[0] = (uint64_t)p2a0;
    t41_call(c, m_ld64(m, m_ldp32(m, p2a0) + 0xf0u), 0x017c6b0cull);
    float s8 = m_ldf32(m, (uint32_t)c->x[0]);

    m_st64(m, sp_va + 0x98u, 0x0000007f3f800000ull);
    float s13 = s10 + 5.0f;
    float s14 = s12 + 5.0f;
    float s15 = s10 + -5.0f;
    float s9  = s12 + -5.0f;
    float r06 = s8 * m_ldf32(m, 0x039d5e28u); // 0.6f
    m_st16(m, sp_va + 0xa0u, 0u);
    m_st8(m,  sp_va + 0xa2u, 0u);

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
    // Wave M M2.2 Cut A: 0x017c2d00(p, 0, 0, 0) is 100% pure read-only!
    // Decode yaw quadrant and check `blocked` BEFORE cardinal wall probes:
    //   - If blocked != 0: 0 cardinal calls (diagonal fallback never reads w20..w23).
    //   - If blocked == 0: yaw picks ONE quadrant requiring w_a==1 && w_b==1;
    //     lazily probe w_a first, and skip w_b if w_a == 0 (~99% open grass!).
    uint32_t yaw = m_ld32(m, x19 + 0x0cu);
    m_st32(m, sp_va + 0x80u, yaw);
    uint32_t w24, w25, w27, w28;
    if (yaw < m_ld32(m, m_ldp32(m, 0x042d0630u))) {
        w27 = 0u; w24 = 0u; w28 = 1u; w25 = 0x20000000u;
    } else if (yaw < m_ld32(m, m_ldp32(m, 0x042d6180u))) {
        w27 = 0u; w28 = 0u; w24 = 1u; w25 = 0x60000000u;
    } else {
        uint32_t lt = (yaw < m_ld32(m, m_ldp32(m, 0x042d7368u))) ? 1u : 0u;
        w28 = 1u; w24 = 1u;
        w27 = lt ^ 1u;
        w25 = lt ? 0xa0000000u : 0xe0000000u;
    }

    float r95 = s8 * m_ldf32(m, 0x039d5f30u); // 0.95f
    v_setf32_zero_hi(c, 0u, r95);
    c->x[0] = (uint64_t)x19; c->x[1] = 1ull;
    t41_call_ext(c, hle_game_017c1d20, 0x017c1d20ull, 0x017c6c70ull);
    uint32_t blocked = (uint32_t)(c->x[0] & 1ull);
    if (blocked == 0u) {
        v_setf32_zero_hi(c, 0u, r95);
        c->x[0] = (uint64_t)x19; c->x[1] = 0ull;
        t41_call_ext(c, hle_game_017c1d20, 0x017c1d20ull, 0x017c6c84ull);
        blocked = (uint32_t)(c->x[0] & 1ull);
    }

    if (blocked == 0u) {
        int cand_quad;
        float pa_x, pa_z, pb_x, pb_z;
        uint64_t lr_a, lr_b;
        if (w24 == 0u) {
            cand_quad = 0; // w21 (+x) && w23 (+z)
            pa_x = s13; pa_z = s12; lr_a = 0x017c6b64ull;
            pb_x = s10; pb_z = s14; lr_b = 0x017c6bc4ull;
        } else if (w28 == 0u) {
            cand_quad = 1; // w21 (+x) && w22 (-z)
            pa_x = s13; pa_z = s12; lr_a = 0x017c6b64ull;
            pb_x = s10; pb_z = s9;  lr_b = 0x017c6ba4ull;
        } else if (w27 != 0u) {
            cand_quad = 2; // w20 (-x) && w23 (+z)
            pa_x = s15; pa_z = s12; lr_a = 0x017c6b84ull;
            pb_x = s10; pb_z = s14; lr_b = 0x017c6bc4ull;
        } else {
            cand_quad = 3; // w20 (-x) && w22 (-z)
            pa_x = s15; pa_z = s12; lr_a = 0x017c6b84ull;
            pb_x = s10; pb_z = s9;  lr_b = 0x017c6ba4ull;
        }

        int quad = -1;
        m_stf32(m, sp_va + 0x88u, pa_x); m_stf32(m, sp_va + 0x8cu, s11);
        m_stf32(m, sp_va + 0x90u, pa_z); m_stf32(m, sp_va + 0x94u, r06);
        c->x[0] = (uint64_t)(sp_va + 0x88u); c->x[1] = 0ull; c->x[2] = 0ull; c->x[3] = 0ull;
        t41_call_ext(c, hle_game_017c2d00, 0x017c2d00ull, lr_a);
        if ((c->x[0] & 1ull) != 0ull) {
            m_stf32(m, sp_va + 0x88u, pb_x); m_stf32(m, sp_va + 0x8cu, s11);
            m_stf32(m, sp_va + 0x90u, pb_z); m_stf32(m, sp_va + 0x94u, r06);
            c->x[0] = (uint64_t)(sp_va + 0x88u); c->x[1] = 0ull; c->x[2] = 0ull; c->x[3] = 0ull;
            t41_call_ext(c, hle_game_017c2d00, 0x017c2d00ull, lr_b);
            if ((c->x[0] & 1ull) != 0ull) {
                quad = cand_quad;
            }
        }

        if (quad >= 0) {
            float r92 = s8 * m_ldf32(m, 0x039d6120u); // 0.92f
            float r40 = s8 * m_ldf32(m, 0x039d62b0u); // 0.40f
            float r20 = s8 * m_ldf32(m, 0x039d6328u); // 0.20f
            uint32_t zero_va = m_ldp32(m, 0x042d06b0u);
            m_st16(m, sp_va + 0x48u, 0x101u);
            m_st64(m, sp_va + 0x38u, m_ld64(m, zero_va + 0u));
            m_st32(m, sp_va + 0x40u, m_ld32(m, zero_va + 8u));
            m_stf32(m, sp_va + 0x44u, r92);
#else
    // 4 cardinal wall probes
    m_stf32(m, sp_va + 0x88u, s13); m_stf32(m, sp_va + 0x8cu, s11);
    m_stf32(m, sp_va + 0x90u, s12); m_stf32(m, sp_va + 0x94u, r06);
    c->x[0] = (uint64_t)(sp_va + 0x88u); c->x[1] = 0ull; c->x[2] = 0ull; c->x[3] = 0ull;
    t41_call_ext(c, hle_game_017c2d00, 0x017c2d00ull, 0x017c6b64ull);
    uint32_t w21 = (uint32_t)c->x[0];

    m_stf32(m, sp_va + 0x88u, s15); m_stf32(m, sp_va + 0x8cu, s11); m_stf32(m, sp_va + 0x90u, s12);
    c->x[0] = (uint64_t)(sp_va + 0x88u); c->x[1] = 0ull; c->x[2] = 0ull; c->x[3] = 0ull;
    t41_call_ext(c, hle_game_017c2d00, 0x017c2d00ull, 0x017c6b84ull);
    uint32_t w20 = (uint32_t)c->x[0];

    m_stf32(m, sp_va + 0x88u, s10); m_stf32(m, sp_va + 0x8cu, s11); m_stf32(m, sp_va + 0x90u, s9);
    c->x[0] = (uint64_t)(sp_va + 0x88u); c->x[1] = 0ull; c->x[2] = 0ull; c->x[3] = 0ull;
    t41_call_ext(c, hle_game_017c2d00, 0x017c2d00ull, 0x017c6ba4ull);
    uint32_t w22 = (uint32_t)c->x[0];

    m_stf32(m, sp_va + 0x88u, s10); m_stf32(m, sp_va + 0x8cu, s11); m_stf32(m, sp_va + 0x90u, s14);
    c->x[0] = (uint64_t)(sp_va + 0x88u); c->x[1] = 0ull; c->x[2] = 0ull; c->x[3] = 0ull;
    t41_call_ext(c, hle_game_017c2d00, 0x017c2d00ull, 0x017c6bc4ull);
    uint32_t w23 = (uint32_t)c->x[0];

    uint32_t yaw = m_ld32(m, x19 + 0x0cu);
    m_st32(m, sp_va + 0x80u, yaw);
    uint32_t w24, w25, w26, w27, w28;
    if (yaw < m_ld32(m, m_ldp32(m, 0x042d0630u))) {
        w27 = 0u; w26 = 0u; w24 = 0u; w28 = 1u; w25 = 0x20000000u;
    } else if (yaw < m_ld32(m, m_ldp32(m, 0x042d6180u))) {
        w27 = 0u; w26 = 0u; w28 = 0u; w24 = 1u; w25 = 0x60000000u;
    } else {
        uint32_t lt = (yaw < m_ld32(m, m_ldp32(m, 0x042d7368u))) ? 1u : 0u;
        w28 = 1u; w24 = 1u;
        w26 = lt;
        w27 = lt ^ 1u;
        w25 = lt ? 0xa0000000u : 0xe0000000u;
    }

    float r95 = s8 * m_ldf32(m, 0x039d5f30u); // 0.95f
    v_setf32_zero_hi(c, 0u, r95);
    c->x[0] = (uint64_t)x19; c->x[1] = 1ull;
    t41_call_ext(c, hle_game_017c1d20, 0x017c1d20ull, 0x017c6c70ull);
    uint32_t blocked = (uint32_t)(c->x[0] & 1ull);
    if (blocked == 0u) {
        v_setf32_zero_hi(c, 0u, r95);
        c->x[0] = (uint64_t)x19; c->x[1] = 0ull;
        t41_call_ext(c, hle_game_017c1d20, 0x017c1d20ull, 0x017c6c84ull);
        blocked = (uint32_t)(c->x[0] & 1ull);
    }

    if (blocked == 0u) {
        float r92 = s8 * m_ldf32(m, 0x039d6120u); // 0.92f
        float r40 = s8 * m_ldf32(m, 0x039d62b0u); // 0.40f
        float r20 = s8 * m_ldf32(m, 0x039d6328u); // 0.20f
        uint32_t zero_va = m_ldp32(m, 0x042d06b0u);
        m_st16(m, sp_va + 0x48u, 0x101u);
        m_st64(m, sp_va + 0x38u, m_ld64(m, zero_va + 0u));
        m_st32(m, sp_va + 0x40u, m_ld32(m, zero_va + 8u));
        m_stf32(m, sp_va + 0x44u, r92);

        // Select quadrant to probe (exact 4-way priority check)
        int quad = -1;
        if ((((w21 ^ 1u) | (w23 ^ 1u) | w24) & 1u) == 0u) {
            quad = 0; // (+5, +5), (+5, +10), (+10, +5)
        } else if ((((w21 ^ 1u) | (w22 ^ 1u) | w28) & 1u) == 0u) {
            quad = 1; // (+5, -5), (+5, -10), (+10, -5)
        } else if ((((w20 ^ 1u) | (w23 ^ 1u)) & 1u) == 0u && (w27 & 1u) != 0u) {
            quad = 2; // (-5, +5), (-5, +10), (-10, +5)
        } else if ((((w20 ^ 1u) | (w22 ^ 1u)) & 1u) == 0u && (w26 & 1u) != 0u) {
            quad = 3; // (-5, -5), (-5, -10), (-10, -5)
        }

        if (quad >= 0) {
#endif
            float sx1 = (quad <= 1) ? s13 : s15;       // +-5
            float sz1 = (quad == 0 || quad == 2) ? s14 : s9; // +-5
            float dx2 = (quad <= 1) ? 10.0f : -10.0f;
            float dz2 = (quad == 0 || quad == 2) ? 10.0f : -10.0f;

            float mx1 = (s10 + sx1) * 0.5f;
            float my1 = (s11 + s11) * 0.5f;
            float mz1 = (s12 + sz1) * 0.5f;
            if (t41_probe_17c6ab0(c, sp_va, sx1, s11, sz1, r92, mx1, my1, mz1, r40, s8)) {
                m_stf32(m, x19 + 0x10u, sx1);
                m_stf32(m, x19 + 0x14u, s11);
                m_stf32(m, x19 + 0x18u, sz1);
                c->x[0] = 2ull;
                c->sp   = saved_sp;
                return;
            }
            float y2  = s11 + 0.0f;
            float sz2 = s12 + dz2;
            float my2 = (s11 + y2) * 0.5f;
            float mz2 = (s12 + sz2) * 0.5f;
            if (t41_probe_17c6ab0(c, sp_va, sx1, y2, sz2, r92, mx1, my2, mz2, r20, s8)) {
                m_stf32(m, x19 + 0x10u, sx1);
                m_stf32(m, x19 + 0x14u, y2);
                m_stf32(m, x19 + 0x18u, sz2);
                c->x[0] = 3ull;
                c->sp   = saved_sp;
                return;
            }
            float sx2 = s10 + dx2;
            float mx2 = (s10 + sx2) * 0.5f;
            if (t41_probe_17c6ab0(c, sp_va, sx2, y2, sz1, r92, mx2, my2, mz1, r20, s8)) {
                m_stf32(m, x19 + 0x10u, sx2);
                m_stf32(m, x19 + 0x14u, y2);
                m_stf32(m, x19 + 0x18u, sz1);
                c->x[0] = 3ull;
                c->sp   = saved_sp;
                return;
            }
        }
    }

    // Diagonal reflection fallback (0x017c6c88)
    uint32_t oct = (w25 + 0x10000000u) >> 29; // Inlined 0x0101cf30
    uint32_t sc_base = m_ldp32(m, 0x042d1428u);
    uint32_t sc_yaw  = sc_base + ((w25 >> 24) << 4);
    float z0  = 0.0f;
    float s4  = m_ldf32(m, sc_base + 0u) + (m_ldf32(m, sc_base + 4u) * z0);
    float s5  = m_ldf32(m, sc_base + 8u) + (m_ldf32(m, sc_base + 0xcu) * z0);
    float s6  = m_ldf32(m, sc_yaw  + 0u) + (m_ldf32(m, sc_yaw  + 4u) * z0);
    float s7  = m_ldf32(m, sc_yaw  + 8u) + (m_ldf32(m, sc_yaw  + 0xcu) * z0);
    float s17 = s4 * s5;
    float s16 = s4 * s6;
    float s18 = (s17 * s6) - s17;
    s17       = (s5 * s16) - s17;
    float s19 = s5 * s5;
    s5        = s5 * s7;
    s7        = s4 * s7;
    s16       = s19 + (s4 * s16);
    float s4b = (s4 * s4) + (s19 * s6);
    float k98 = s8 * m_ldf32(m, 0x039d5fb8u); // 0.98f
    float ox  = (k98 * s4b) + ((s5 * z0) + (s17 * z0));
    float oy  = (k98 * s18) + ((s7 * z0) + (s16 * z0));
    float oz  = (k98 * s5)  + ((s7 * z0) - (s6  * z0));

    m_stf32(m, sp_va + 0x68u, m_ldf32(m, x19 + 0u) + ox);
    m_stf32(m, sp_va + 0x6cu, m_ldf32(m, x19 + 4u) + oy);
    m_stf32(m, sp_va + 0x70u, m_ldf32(m, x19 + 8u) + oz);

    c->x[0] = (uint64_t)(sp_va + 0x68u);
    t41_call(c, 0x017c02d0ull, 0x017c6d7cull);
    float p0x = v_get_f32(c, 0u);
    float p0z = v_get_f32(c, 2u);

    uint32_t w21_x = m_ld32(m, x19 + 0u);
    uint32_t w22_y = m_ld32(m, x19 + 4u);
    uint32_t w23_z = m_ld32(m, x19 + 8u);
    m_st64(m, sp_va + 0x58u, m_ld64(m, x19 + 0u));
    m_st32(m, sp_va + 0x60u, w23_z);

    const uint64_t diag_pp = 0x3f3504f33f3504f3ull;
    const uint64_t diag_pn = 0xbf3504f33f3504f3ull;
    m_stf32(m, sp_va + 0x38u, p0x);
    m_stf32(m, sp_va + 0x3cu, p0z);
    m_st32(m,  sp_va + 0x20u, w21_x);
    m_st32(m,  sp_va + 0x24u, w23_z);
    if ((oct | 4u) == 5u) {
        m_st64(m, sp_va + 0x40u, diag_pn);
        m_st64(m, sp_va + 0x28u, diag_pp);
    } else {
        m_st64(m, sp_va + 0x40u, diag_pp);
        m_st64(m, sp_va + 0x28u, diag_pn);
    }

    float isect_r = t41_line_isect_029aa200(m, sp_va + 0x38u, sp_va + 0x20u,
                                            sp_va + 0x10u, sp_va + 0x54u);
    if (isect_r == 0.0f) {
        float t = m_ldf32(m, sp_va + 0x10u);
        float ix = (t * m_ldf32(m, sp_va + 0x40u)) + m_ldf32(m, sp_va + 0x38u);
        float iz = (t * m_ldf32(m, sp_va + 0x44u)) + m_ldf32(m, sp_va + 0x3cu);
        m_stf32(m, sp_va + 0x58u, ix);
        m_st32(m,  sp_va + 0x5cu, 0u);
        m_stf32(m, sp_va + 0x60u, iz);

        float rx = m_ldf32(m, x19 + 0u);
        float ry = m_ldf32(m, x19 + 4u) + 0.0f;
        float rz = m_ldf32(m, x19 + 8u);
        float dx = ix - rx;
        float dz = iz - rz;
        w21_x = f32_to_u32(rx + (dx + dx));
        w22_y = f32_to_u32(ry);
        w23_z = f32_to_u32(rz + (dz + dz));
    }

    float r97 = s8 * m_ldf32(m, 0x039d6150u); // 0.97f
    m_st64(m, sp_va + 0x48u, 0x0000007f3f800000ull);
    m_st16(m, sp_va + 0x30u, 0x100u);
    m_st8(m,  sp_va + 0x32u, 0u);
    m_st16(m, sp_va + 0x50u, 0u);
    m_st8(m,  sp_va + 0x52u, 0u);
    m_st32(m, sp_va + 0x38u, w21_x); m_st32(m, sp_va + 0x3cu, w22_y);
    m_st32(m, sp_va + 0x40u, w23_z); m_stf32(m, sp_va + 0x44u, r97);
    m_st32(m, sp_va + 0x20u, w21_x); m_st32(m, sp_va + 0x24u, w22_y);
    m_st32(m, sp_va + 0x28u, w23_z); m_stf32(m, sp_va + 0x2cu, r97);

    c->x[0] = (uint64_t)(sp_va + 0x38u); c->x[1] = 0ull; c->x[2] = 0ull; c->x[3] = 0ull;
    t41_call_ext(c, hle_game_017c2d00, 0x017c2d00ull, 0x017c6eccull);
    if ((c->x[0] & 1ull) != 0ull) goto ret_zero;

    v_setf32_zero_hi(c, 0u, r97);
    c->x[0] = (uint64_t)(sp_va + 0x20u); c->x[1] = 0ull; c->x[2] = 1ull; c->x[3] = 0ull;
    t41_call(c, 0x017c0c50ull, 0x017c6ee8ull);
    if ((c->x[0] & 1ull) == 0ull) goto ret_zero;

    m_st32(m, sp_va + 0x20u, m_ld32(m, x19 + 0u));
    m_st32(m, sp_va + 0x24u, m_ld32(m, x19 + 4u));
    m_st32(m, sp_va + 0x28u, m_ld32(m, x19 + 8u));
    v_set_u32_zero_hi(c, 0u, m_ld32(m, sp_va + 0x2cu));
    c->x[0] = (uint64_t)(sp_va + 0x20u);
    c->x[1] = (uint64_t)m_ld8(m, sp_va + 0x30u);
    c->x[2] = (uint64_t)m_ld8(m, sp_va + 0x31u);
    c->x[3] = (uint64_t)m_ld8(m, sp_va + 0x32u);
    t41_call(c, 0x017c0c50ull, 0x017c6f1cull);
    if ((c->x[0] & 1ull) == 0ull) goto ret_zero;

    m_st64(m, sp_va + 0x10u, 0ull);
    m_st32(m, sp_va + 0x18u, 0x3f800000u);
    c->x[0] = (uint64_t)(sp_va + 0x80u);
    c->x[1] = (uint64_t)(sp_va + 0x10u);
    t41_call_ext(c, hle_game_0101cbd0, 0x0101cbd0ull, 0x017c6f38ull);
    float d_x = m_ldf32(m, sp_va + 0x10u);
    float d_z = m_ldf32(m, sp_va + 0x18u);
    if (d_x < 0.0f) {
        d_x = arm_fneg_f32(d_x);
        d_z = arm_fneg_f32(d_z);
        m_stf32(m, sp_va + 0x10u, d_x);
        m_stf32(m, sp_va + 0x18u, d_z);
    }

    m_st8(m, sp_va + 0x32u, 1u);
    uint32_t m_x = m_ld32(m, sp_va + 0x58u);
    uint32_t m_y = m_ld32(m, sp_va + 0x5cu);
    uint32_t m_z = m_ld32(m, sp_va + 0x60u);
    m_st32(m, sp_va + 0x38u, m_x); m_st32(m, sp_va + 0x3cu, m_y); m_st32(m, sp_va + 0x40u, m_z);
    m_st32(m, sp_va + 0x20u, m_x); m_st32(m, sp_va + 0x24u, m_y); m_st32(m, sp_va + 0x28u, m_z);
    m_stf32(m, sp_va + 0x2cu, r95);

    v_setf32_zero_hi(c, 0u, s8 * 0.75f);
    c->x[0] = (uint64_t)(sp_va + 0x58u);
    c->x[1] = (d_z > 0.0f) ? 1ull : 0ull;
    t41_call_ext(c, hle_game_017c1d20, 0x017c1d20ull, 0x017c78c0ull);
    if ((c->x[0] & 1ull) == 0ull) goto ret_zero;

    m_st8(m, sp_va + 0x50u, 1u);
    c->x[0] = (uint64_t)(sp_va + 0x38u); c->x[1] = 0ull; c->x[2] = 0ull; c->x[3] = 0ull;
    t41_call_ext(c, hle_game_017c2d00, 0x017c2d00ull, 0x017c78dcull);
    if ((c->x[0] & 1ull) == 0ull) goto ret_zero;

    m_st32(m, sp_va + 0x44u, 0x3f800000u);
    c->x[0] = (uint64_t)(sp_va + 0x38u); c->x[1] = 0ull; c->x[2] = 0ull; c->x[3] = 0ull;
    t41_call_ext(c, hle_game_017c2d00, 0x017c2d00ull, 0x017c7904ull);
    if ((c->x[0] & 1ull) != 0ull) goto ret_zero;

    v_set_u32_zero_hi(c, 0u, m_ld32(m, sp_va + 0x2cu));
    c->x[0] = (uint64_t)(sp_va + 0x20u);
    c->x[1] = (uint64_t)m_ld8(m, sp_va + 0x30u);
    c->x[2] = (uint64_t)m_ld8(m, sp_va + 0x31u);
    c->x[3] = (uint64_t)m_ld8(m, sp_va + 0x32u);
    t41_call(c, 0x017c0c50ull, 0x017c7928ull);
    if ((c->x[0] & 1ull) == 0ull) goto ret_zero;

    t41_call(c, 0x01e5aba0ull, 0x017c7930ull);
    m_st32(m, x19 + 0x10u, w21_x);
    m_st32(m, x19 + 0x14u, w22_y);
    m_st32(m, x19 + 0x18u, w23_z);
    c->x[0] = 1ull;
    c->sp   = saved_sp;
    return;

ret_zero:
    c->x[0] = 0ull;
    c->sp   = saved_sp;
}

// P3.2: 0x017c6a90 (6i): PlayerJump::checkJumpTargetWrap
ACNH_HOT void hle_game_017c6a90(Cpu *c) {
    hle_game_017c6ab0(c);
    c->x[0] &= 0xffffffffull;
}

// Helper for 0x01e99b10: reset stick smoothing filter & history buffer
static void t41_reset_input_filter_01e99b10(Cpu *c, uint32_t x19, uint32_t x26_zero) {
    uint8_t *m = c->mem;
    t41_call_ext(c, hle_game_01e6fb50, 0x01e6fb50ull, 0x01e99c14ull);
    uint32_t cfg = (uint32_t)c->x[0];
    c->x[0] = (uint64_t)(cfg + 0x150u);
    t41_call(c, m_ld64(m, m_ldp32(m, cfg + 0x150u) + 0xf0u), 0x01e99c28ull);
    float s8 = m_ldf32(m, (uint32_t)c->x[0]);

    c->x[0] = (uint64_t)(cfg + 0x180u);
    t41_call(c, m_ld64(m, m_ldp32(m, cfg + 0x180u) + 0xf0u), 0x01e99c3cull);
    float s9 = m_ldf32(m, (uint32_t)c->x[0]);

    c->x[0] = (uint64_t)(cfg + 0x1b0u);
    t41_call(c, m_ld64(m, m_ldp32(m, cfg + 0x1b0u) + 0xf0u), 0x01e99c50ull);
    float s3 = m_ldf32(m, (uint32_t)c->x[0]);

    float s2 = (s9 > s3) ? s9 : (s3 * 1.5f);
    v_setf32_zero_hi(c, 0u, 0.0f);
    v_setf32_zero_hi(c, 1u, s8);
    v_setf32_zero_hi(c, 2u, s2);
    c->x[0] = (uint64_t)(x19 + 0x34u);
    t41_call(c, 0x02eff3d0ull, 0x01e99c74ull);

    m_st64(m, x19 + 0x000u, 0ull);
    m_st32(m, x19 + 0x284u, 4u);
    m_st32(m, x19 + 0x27cu, m_ld32(m, x26_zero + 0u));
    m_st32(m, x19 + 0x280u, m_ld32(m, x26_zero + 4u));
    m_st32(m, x19 + 0x02cu, 0u);
    m_st32(m, x19 + 0x2a0u, 0u);
    memset(m + x19 + 0x84u, 0, 0x1f8u);
}

// P3.1: 0x01e99b10 (570i): PlayerInput::calc
ACNH_HOT void hle_game_01e99b10(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x21 = (uint32_t)c->x[1];
    uint32_t x20 = x19 + 0x290u;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0xc0ull);
    c->sp             = (uint64_t)sp_va;

    c->x[0] = (uint64_t)x20;
    t41_call(c, 0x01fedd10ull, 0x01e99b48ull);
    uint32_t w22 = (uint32_t)c->x[0];

    c->x[0] = (uint64_t)x20;
    t41_call(c, 0x01e70590ull, 0x01e99b54ull);
    uint32_t flag_va = (uint32_t)c->x[0];
    // Clear bit 0x1b (27) in bitset word 0
    m_st32(m, flag_va, m_ld32(m, flag_va) & ~(1u << 27));

    uint32_t x26 = m_ldp32(m, 0x042d1748u);
    m_st32(m, x19 + 0x29cu, m_ld32(m, x21 + 4u));
    m_st32(m, x19 + 0x2a4u, m_ld32(m, x26 + 0u));
    m_st32(m, x19 + 0x2a8u, m_ld32(m, x26 + 4u));
    m_st64(m, x19 + 0x000u, m_ld64(m, x19 + 8u));
    m_st32(m, x19 + 0x284u, m_ld32(m, x19 + 0x288u));
    m_st64(m, x19 + 0x27cu, m_ld64(m, x19 + 0x24u));
    m_st32(m, x19 + 0x02cu, m_ld32(m, x19 + 0x30u));
    memcpy(m + x19 + 0x84u, m + x19 + 0x12cu, 0xa8u);

    m_st64(m, x19 + 0x038u, 0ull);
    m_st64(m, x19 + 0x024u, 0ull);
    m_st64(m, x19 + 0x288u, 0x0000000400000004ull);
    m_st8(m,  x19 + 0x080u, 0u);
    m_st32(m, x19 + 0x030u, 0u);
    m_st64(m, x19 + 0x008u, 0ull);
    m_st64(m, x19 + 0x010u, 0ull);

    if (m_ld32(m, x19 + 0x294u) != 0u) {
        t41_reset_input_filter_01e99b10(c, x19, x26);
        m_st32(m, x19 + 0x294u, m_ld32(m, x19 + 0x294u) - 1u);
    }
    if (m_ld32(m, x19 + 0x298u) != 0u) {
        c->x[0] = (uint64_t)x20;
        t41_call(c, 0x01e70590ull, 0x01e99cc4ull);
        uint32_t f2 = (uint32_t)c->x[0];
        m_st32(m, f2, m_ld32(m, f2) | (1u << 27));
        t41_reset_input_filter_01e99b10(c, x19, x26);
        m_st32(m, x19 + 0x298u, m_ld32(m, x19 + 0x298u) - 1u);
    }

    int32_t w23 = (int32_t)m_ld32(m, x21 + 4u);
    if (w23 < 0) {
        t41_reset_input_filter_01e99b10(c, x19, x26);
        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }

    uint32_t pad_mgr_ptr = m_ldp32(m, 0x042d2910u);
    c->x[0] = m_ld64(m, pad_mgr_ptr);
    c->x[1] = (uint64_t)(uint32_t)w23;
    t41_call(c, 0x011b1890ull, 0x01e99dc4ull);
    uint32_t p_st = (uint32_t)c->x[0];
    uint32_t w27  = ((p_st | 2u) == 2u) ? 1u : 0u;
    uint32_t w28  = (p_st == 1u) ? 1u : 0u;

    c->x[0] = m_ld64(m, pad_mgr_ptr);
    c->x[1] = (uint64_t)(uint32_t)w23;
    t41_call(c, 0x011b1680ull, 0x01e99de4ull);
    uint64_t pad64 = c->x[0];
    if (pad64 == 0ull) {
        t41_reset_input_filter_01e99b10(c, x19, x26);
        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }
    uint32_t pad = (uint32_t)pad64;
    m_st32(m, x19 + 0x2a4u, m_ld32(m, pad + 0x98u));
    m_st32(m, x19 + 0x2a8u, m_ld32(m, pad + 0x9cu));

    if (m_ld8(m, x21) == 0u ||
        ((m_ld32(m, m_ldp32(m, pad_mgr_ptr) + 0x4f0dcu) & 0xfffffffeu) == 2u)) {
        t41_reset_input_filter_01e99b10(c, x19, x26);
        c->x[0] = 1ull;
        c->sp   = saved_sp;
        return;
    }

    m_st8(m, x19 + 0x80u, 1u);
    if (m_ld32(m, x19 + 0x294u) != 0u || m_ld32(m, x19 + 0x298u) != 0u) {
        c->x[0] = 1ull;
        c->sp   = saved_sp;
        return;
    }

    uint8_t  w26_b8 = m_ld8(m, x21 + 8u);
    m_st16(m, sp_va + 0x18u, 0u);
    m_st8(m,  sp_va + 0x1au, 1u);
    m_st64(m, sp_va + 0x1bu, 0ull);
    m_st8(m,  sp_va + 0x23u, 0u);
    m_st64(m, sp_va + 0x28u, 0ull);
    m_st32(m, sp_va + 0x30u, 0u);
    m_st8(m,  sp_va + 0x34u, 1u);
    m_st32(m, sp_va + 0x38u, 0u);

    c->x[0] = (uint64_t)(sp_va + 0x3cu);
    c->x[1] = m_ld64(m, 0x042d1d60u);
    t41_call_ext(c, hle_game_01da3fc0, 0x01da3fc0ull, 0x01e99fdcull);

    uint32_t x27_id = m_ldp32(m, 0x042d1c88u);
    m_st32(m, sp_va + 0x40u, m_ld32(m, x27_id));
    c->x[0] = (uint64_t)x27_id;
    t41_call(c, 0x017c97b0ull, 0x01e99ff4ull);

    m_st8(m,  sp_va + 0x18u, (uint8_t)(c->x[0] & 1ull));
    m_st8(m,  sp_va + 0x19u, w26_b8);
    m_st8(m,  sp_va + 0x1au, m_ld8(m, x21 + 9u));
    m_st8(m,  sp_va + 0x1bu, (uint8_t)(w22 & 1u));
    m_st32(m, sp_va + 0x1cu, m_ld32(m, x19 + 0x294u));
    m_st32(m, sp_va + 0x20u, m_ld32(m, x19 + 0x298u));
    m_st64(m, sp_va + 0x28u, pad64);
    m_st32(m, sp_va + 0x30u, (uint32_t)w23);
    m_st8(m,  sp_va + 0x34u, (uint8_t)(w28 | w27));
    m_st32(m, sp_va + 0x38u, m_ld32(m, x21 + 0x0cu));

    c->x[0] = (uint64_t)(x21 + 0x10u);
    t41_call_ext(c, hle_game_01da4020, 0x01da4020ull, 0x01e9a038ull);
    uint8_t id10 = ((c->x[0] & 1ull) != 0ull) ? m_ld8(m, x21 + 0x10u) : 0xffu;
    m_st8(m,  sp_va + 0x3cu, id10);
    m_st32(m, sp_va + 0x40u, m_ld32(m, x21 + 0x14u));

    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)(sp_va + 0x18u);
    t41_call(c, 0x01e9a400ull, 0x01e9a05cull);

    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)(sp_va + 0x18u);
    t41_call(c, 0x01e9b2e0ull, 0x01e9a068ull);

    if (m_ld8(m, x21 + 0x0au) == 0u) {
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(sp_va + 0x18u);
        t41_call(c, 0x01e9b560ull, 0x01e9a094ull);
    } else {
        uint64_t p_pad = m_ld64(m, sp_va + 0x28u);
        uint32_t b1 = (p_pad != 0ull) ? ((m_ld8(m, (uint32_t)p_pad + 8u) >> 1) & 1u) : 0u;
        uint32_t w_hold = m_ld32(m, x19 + 8u);
        m_st32(m, x19 + 8u, b1 ? (w_hold | 4u) : (w_hold & ~4u));

        uint32_t b2 = (p_pad != 0ull) ? ((m_ld8(m, (uint32_t)p_pad + 0x8cu) >> 1) & 1u) : 0u;
        uint32_t w_trig = m_ld32(m, x19 + 0x10u);
        m_st32(m, x19 + 0x10u, b2 ? (w_trig | 4u) : (w_trig & ~4u));
    }

    // Update 42 button hold/release frame counters
    uint32_t btn0 = m_ld32(m, x19 + 8u);
    uint32_t btn1 = m_ld32(m, x19 + 0x0cu);
    for (uint32_t bi = 0u; bi < 42u; bi++) {
        uint32_t word = (bi < 32u) ? btn0 : btn1;
        uint32_t cnt_va = x19 + 0x12cu + (bi << 2);
        if ((word & (1u << (bi & 31u))) != 0u) {
            m_st32(m, cnt_va, m_ld32(m, cnt_va) + 1u);
            m_st32(m, cnt_va + 0xa8u, 0u);
        } else {
            m_st32(m, cnt_va, 0u);
            m_st32(m, cnt_va + 0xa8u, m_ld32(m, cnt_va + 0xa8u) + 1u);
        }
    }

    c->x[0] = (uint64_t)(sp_va + 8u);
    c->x[1] = m_ld64(m, 0x042d1d60u);
    t41_call_ext(c, hle_game_01da3fc0, 0x01da3fc0ull, 0x01e9a220ull);

    m_st32(m, sp_va + 0x14u, 0x10001u);
    m_st32(m, sp_va + 0x0cu, 0u);
    m_st32(m, sp_va + 0x10u, m_ld32(m, x27_id));
    c->x[0] = (uint64_t)x20;
    t41_call_ext(c, hle_game_01da4020, 0x01da4020ull, 0x01e9a238ull);
    uint8_t id290 = ((c->x[0] & 1ull) != 0ull) ? m_ld8(m, x19 + 0x290u) : 0xffu;
    m_st8(m,  sp_va + 0x08u, id290);
    m_st32(m, sp_va + 0x0cu, 0xffffffffu);
    m_st8(m,  sp_va + 0x14u, 0u);
    m_st8(m,  sp_va + 0x16u, 0u);

    if (m_ld8(m, x19 + 0x20u) != 0u) {
        c->x[0] = (uint64_t)(sp_va + 8u);
        t41_call(c, 0x01e7acd0ull, 0x01e9a268ull);
        if ((c->x[0] & 1ull) != 0ull) {
            m_st8(m,  x19 + 0x20u, 0u);
            m_st64(m, x19 + 0x10u, m_ld64(m, x19 + 0x18u));
        }
    }

    uint32_t zero_vec2 = m_ldp32(m, 0x042fbb78u);
    uint32_t stick_va  = (m_ld8(m, x19 + 0x80u) == 0u) ? zero_vec2 : (x19 + 0x24u);
    float sx = m_ldf32(m, stick_va + 0u);
    float sy = m_ldf32(m, stick_va + 4u);
    float mag = arm_fsqrt_f32(c, (sx * sx) + (sy * sy));

    t41_call_ext(c, hle_game_01e6fb50, 0x01e6fb50ull, 0x01e9a2b4ull);
    uint32_t p120 = (uint32_t)c->x[0] + 0x120u;
    c->x[0] = (uint64_t)p120;
    t41_call(c, m_ld64(m, m_ldp32(m, p120) + 0xf0u), 0x01e9a2c8ull);
    float dead0 = m_ldf32(m, (uint32_t)c->x[0]);

    if (mag < dead0) {
        m_st32(m, x19 + 0x2a0u, 0u);
    } else {
        t41_call_ext(c, hle_game_01e6fb50, 0x01e6fb50ull, 0x01e9a2d8ull);
        p120 = (uint32_t)c->x[0] + 0x120u;
        c->x[0] = (uint64_t)p120;
        t41_call(c, m_ld64(m, m_ldp32(m, p120) + 0xf0u), 0x01e9a2ecull);
        float denom = 1.0f - m_ldf32(m, (uint32_t)c->x[0]);

        t41_call_ext(c, hle_game_01e6fb50, 0x01e6fb50ull, 0x01e9a2fcull);
        p120 = (uint32_t)c->x[0] + 0x120u;
        c->x[0] = (uint64_t)p120;
        t41_call(c, m_ld64(m, m_ldp32(m, p120) + 0xf0u), 0x01e9a310ull);
        float norm0 = (mag - m_ldf32(m, (uint32_t)c->x[0])) / denom;
        float cap99 = arm_fmin_f32(norm0, m_ldf32(m, 0x039d6208u)); // 0.9999f
        float norm  = (norm0 < 0.0f) ? 0.0f : cap99;

        if (!(norm > 0.0f)) {
            m_st32(m, x19 + 0x2a0u, 0u);
        } else {
            uint32_t p68 = m_ldp32(m, m_ldp32(m, x19 + 0x40u) + 0x68u);
            uint32_t stick_va2 = (m_ld8(m, x19 + 0x80u) == 0u) ? zero_vec2 : (x19 + 0x24u);
            c->x[0] = (uint64_t)stick_va2;
            c->x[8] = (uint64_t)(sp_va + 0x48u);
            t41_call(c, 0x01e9e5d0ull, 0x01e9a358ull);

            float scale = m_ldf32(m, 0x039d5e24u); // 360 / 2^32
            float deg_stick = (float)m_ld32(m, sp_va + 0x48u) * scale;
            float deg_actor = (float)m_ld32(m, p68 + 0x2b4u) * scale;
            m_st32(m, sp_va + 0x48u, 0u);
            v_setf32_zero_hi(c, 0u, deg_actor);
            v_setf32_zero_hi(c, 1u, deg_stick);
            c->x[0] = (uint64_t)(sp_va + 0x48u);
            hle_game_0101c6a0(c);

            float diff = m_ldf32(m, sp_va + 0x48u);
            if ((int32_t)(uint32_t)c->x[0] < 0) diff = arm_fneg_f32(diff);
            float abs_d = (diff < 0.0f) ? arm_fneg_f32(diff) : diff;

            t41_call_ext(c, hle_game_01e6fb50, 0x01e6fb50ull, 0x01e9a3a4ull);
            uint32_t p660 = (uint32_t)c->x[0] + 0x660u;
            c->x[0] = (uint64_t)p660;
            t41_call(c, m_ld64(m, m_ldp32(m, p660) + 0xf0u), 0x01e9a3b8ull);
            float lim_raw = m_ldf32(m, (uint32_t)c->x[0]);
            float abs_lim = (lim_raw < 0.0f) ? arm_fneg_f32(lim_raw) : lim_raw;

            uint32_t next_cnt = (abs_d < abs_lim) ? (m_ld32(m, x19 + 0x2a0u) + 1u) : 0u;
            m_st32(m, x19 + 0x2a0u, next_cnt);
        }
    }

    c->x[0] = (uint64_t)(x19 + 0x48u);
    c->x[1] = (uint64_t)m_ld32(m, x19 + 0x29cu);
    t41_call(c, 0x011b3510ull, 0x01e9a3f4ull);

    c->x[0] = 1ull;
    c->sp   = saved_sp;
}

// ============================================================================
// Registration table (39 PCs across Priorities 1-4)
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t41_amc_p23_hot_table[] = {
    // Priority 1 — AS (AnimationSequence) Engine (9 PCs)
    { 0x02f27c00u, hle_game_02f27c00, "game_02f27c00_ASController_calc" },
    { 0x02f27850u, hle_game_02f27850, "game_02f27850_ASController_calcImpl" },
    { 0x02f23cd0u, hle_game_02f23cd0, "game_02f23cd0_ASLayer_update" },
    { 0x02f23f80u, hle_game_02f23f80, "game_02f23f80_ASLayer_calcPoseOnly" },
    { 0x02f24910u, hle_game_02f24910, "game_02f24910_ASClipList_applyToBlender" },
    { 0x02f2ac70u, hle_game_02f2ac70, "game_02f2ac70_ASSkelBlender_capturePose" },
    { 0x02f34220u, hle_game_02f34220, "game_02f34220_ASStateNode_evalChildren" },
    { 0x02f44020u, hle_game_02f44020, "game_02f44020_ASDebugger_preUpdate" },
    { 0x02f43e20u, hle_game_02f43e20, "game_02f43e20_ASDebugger_syncActiveAnims" },
    // Priority 2 — NpcAI / Move / Behave (13 PCs)
    { 0x01c87090u, hle_game_01c87090, "game_01c87090_NpcMove_calcMove" },
    { 0x0152b340u, hle_game_0152b340, "game_0152b340_GridPos_ctor" },
    { 0x0152b4c0u, hle_game_0152b4c0, "game_0152b4c0_GridPos_toWorldXZ" },
    { 0x01c87ce0u, hle_game_01c87ce0, "game_01c87ce0_NpcMove_calcFollowMode1" },
    { 0x01c87ea0u, hle_game_01c87ea0, "game_01c87ea0_NpcMove_calcFollowMode0" },
    { 0x01c86650u, hle_game_01c86650, "game_01c86650_NpcMove_getTargetPos" },
    { 0x02f067b0u, hle_game_02f067b0, "game_02f067b0_StateMachine_changeState" },
    { 0x01c2d1e0u, hle_game_01c2d1e0, "game_01c2d1e0_NpcAI_updateMoveAndBehave" },
    { 0x01cb5370u, hle_game_01cb5370, "game_01cb5370_NpcMoveCtrl_update" },
    { 0x01c1e2c0u, hle_game_01c1e2c0, "game_01c1e2c0_NpcBehave_startActionThunk" },
    { 0x01c88310u, hle_game_01c88310, "game_01c88310_NpcMove_setupAStarPath" },
    { 0x0102a940u, hle_game_0102a940, "game_0102a940_ActorTransform_calcBoneAttachMtx" },
    { 0x025bda30u, hle_game_025bda30, "game_025bda30_AStarGrid_expandNeighbors" },
    // Priority 3 — Player P2/P3 & Camera Focus (10 PCs)
    { 0x01e99b10u, hle_game_01e99b10, "game_01e99b10_PlayerInput_calc" },
    { 0x017c6a90u, hle_game_017c6a90, "game_017c6a90_PlayerJump_checkJumpTargetWrap" },
    { 0x017c6ab0u, hle_game_017c6ab0, "game_017c6ab0_PlayerJump_checkJumpTarget" },
    { 0x01dfdf20u, hle_game_01dfdf20, "game_01dfdf20_Player_calcDemoReadyMove" },
    { 0x01dfd2f0u, hle_game_01dfd2f0, "game_01dfd2f0_Player_calcDemoReadyTargetPos" },
    { 0x01dd7d50u, hle_game_01dd7d50, "game_01dd7d50_Player_getActionParamRowById" },
    { 0x01dd7040u, hle_game_01dd7040, "game_01dd7040_Player_getCurrentActionParamRow" },
    { 0x0101c6a0u, hle_game_0101c6a0, "game_0101c6a0_Angle_diffDeg" },
    { 0x0265f8d0u, hle_game_0265f8d0, "game_0265f8d0_SoundParam_findByKind" },
    { 0x01e70300u, hle_game_01e70300, "game_01e70300_Camera_getPlayerFocusPos" },
    // Priority 4 — FieldCol & NonGrp High-Frequency Leaves (7 PCs)
    { 0x01044c50u, hle_game_01044c50, "game_01044c50_ModelComp_getModelHandle" },
    { 0x01a1e8c0u, hle_game_01a1e8c0, "game_01a1e8c0_ItemData_isValidItemId" },
    { 0x01176df0u, hle_game_01176df0, "game_01176df0_FieldCol_checkTriValidAndHeight" },
    { 0x0101aee0u, hle_game_0101aee0, "game_0101aee0_FieldCol_setTrianglePlane" },
    { 0x011749c0u, hle_game_011749c0, "game_011749c0_FieldCol_buildEdgeWallWest" },
    { 0x0115e690u, hle_game_0115e690, "game_0115e690_FieldCol_sliceTriAtY" },
    { 0x0118d8f0u, hle_game_0118d8f0, "game_0118d8f0_ActorColMgr_solvePushback" },
};

const uint32_t g_game_hot_hle_t41_amc_p23_hot_count = (uint32_t)(
    sizeof(g_game_hot_hle_t41_amc_p23_hot_table) /
    sizeof(g_game_hot_hle_t41_amc_p23_hot_table[0]));

const GameHotHleEntry *game_hot_hle_t41_amc_p23_hot_entries(uint32_t *out_count) {
    if (out_count != NULL) {
        *out_count = g_game_hot_hle_t41_amc_p23_hot_count;
    }
    return g_game_hot_hle_t41_amc_p23_hot_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t41_amc_p23_hot_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t41_amc_p23_hot_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t41_amc_p23_hot_table[i].guest_pc,
                     g_game_hot_hle_t41_amc_p23_hot_table[i].fn,
                     g_game_hot_hle_t41_amc_p23_hot_table[i].name);
    }
}
#endif
