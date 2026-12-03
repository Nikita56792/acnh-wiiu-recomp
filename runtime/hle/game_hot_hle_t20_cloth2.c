// Native C HLE implementations of Tier-20 (Wave 25) ACNH v1.0.0 Core 1 Havok Cloth & Phive leaves:
//   1. 0x0311ed90: hclSimulateOperator::operate thunk (1 insn `b 0x0311eda0` -> tail-call hle_game_0311eda0)
//   2. 0x02f86e40: Havok TLS getter (12 insns -> direct guest TLS read for all indirect/cold callers)
//   3. 0x03124910: hclSimulateOperator::solve (202 insns + inlined 0x0311e6d0, 0x0311e6e0, 0x03085de0, 0x03124e70)
//   4. 0x031877e0: hclSimulateOperator::integrate (273 insns + inlined 0x030840c0, LIFO scratch, Verlet SIMD loop)
//   5. 0x03126500: hclSimulateOperator capsule & tri/edge-sample collider (1,915 insns -> inlined 0x030828a0,
//                  LIFO scratch, unified tri/edge sample loops, direct call to hle_game_03139f40)
//   6. 0x02f5fa00: PhiveCloth update wrapper (94 insns -> direct call to hle_game_02f61700)
//   7. 0x02f61700: PhiveCloth bone transform output / aim / blend / twist leaf (1,614 insns + inlined 0x02ab6bb0)
//   8. 0x02f49e80: Phive bone constraint driver cache leaf (198 insns + inlined 0x02f4a330 & 0x02a3bbb0)
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// FP contraction is disabled so separate ARM64 fmul+fadd/fsub stay 0-ULP bit-exact; explicit fmaf() is used
// ONLY where AArch64 emits fmla/fmadd.
// ZERO lwarx/stwcx. and ZERO __thread emitted in this TU.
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
#include "game_hot_hle_t17_cloth.h"
#include "game_hot_hle_t20_cloth2.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "game_hot_hle_t13_hk.h"
#include "game_hot_hle_t15_ui_hk.h"
#include "rt.h"
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

#ifdef __WIIU__
extern float __ieee754_sqrtf(float);
static inline float t20_sqrtf(float x) { return __ieee754_sqrtf(x); }
#else
static inline float t20_sqrtf(float x) { return sqrtf(x); }
#endif

// ============================================================================
// Common endian-safe memory, FP bitcast, vector, and dispatch helpers
// ============================================================================

typedef ClothVec4 T20Vec4;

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

ACNH_ALWAYS_INLINE T20Vec4 m_ldv4(const uint8_t *m, uint32_t a) {
    T20Vec4 v;
    v.x = le_ldf32(m + a);
    v.y = le_ldf32(m + a + 4u);
    v.z = le_ldf32(m + a + 8u);
    v.w = le_ldf32(m + a + 12u);
    return v;
}

ACNH_ALWAYS_INLINE void m_stv4(uint8_t *m, uint32_t a, T20Vec4 v) {
    le_stf32(m + a,       v.x);
    le_stf32(m + a + 4u,  v.y);
    le_stf32(m + a + 8u,  v.z);
    le_stf32(m + a + 12u, v.w);
}

ACNH_ALWAYS_INLINE uint32_t t20_f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

ACNH_ALWAYS_INLINE float t20_u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

ACNH_ALWAYS_INLINE float t20_fneg(float f) {
    return t20_u32_to_f32(t20_f32_to_u32(f) ^ 0x80000000u);
}

// Exact ARM64 fmin(a, b) semantics (including signed zero and NaN).
ACNH_ALWAYS_INLINE float t20_fmin(float a, float b) {
    if (a != a || b != b) return (a != a) ? a : b;
    if (a == 0.0f && b == 0.0f) {
        return (t20_f32_to_u32(a) & 0x80000000u) ? a : b;
    }
    return (a < b) ? a : b;
}

ACNH_ALWAYS_INLINE float t20_v_get_f32(const Cpu *c, uint32_t reg) {
    return le_ldf32(c->v[reg].b);
}

ACNH_ALWAYS_INLINE void t20_v_set_f32_zero_hi(Cpu *c, uint32_t reg, float val) {
    uint8_t *dst = c->v[reg].b;
    le_stf32(dst, val);
    *(acnh_u32u *)(dst + 4) = 0u;
    *(acnh_u64u *)(dst + 8) = 0ull;
}

// Fast guest call preserving caller's LR (c->x[30]) while setting the exact AArch64 return address.
static __attribute__((noinline)) void t20_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

static __attribute__((noinline)) float t20_fsqrt_nan_slow(Cpu *c, float x, uint64_t ret_lr) {
    t20_v_set_f32_zero_hi(c, 0u, x);
    t20_call(c, 0x0320e570ull, ret_lr);
    return t20_v_get_f32(c, 0u);
}

ACNH_ALWAYS_INLINE float t20_arm_fsqrt_f32(Cpu *c, float x, uint64_t ret_lr) {
    float r = t20_sqrtf(x);
    if (__builtin_expect(r == r, 1)) return r;
    return t20_fsqrt_nan_slow(c, x, ret_lr);
}

ACNH_ALWAYS_INLINE float t20_sin_f32(Cpu *c, float v, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    t20_v_set_f32_zero_hi(c, 0u, v);
    t20_call(c, 0x0320e580ull, ret_lr);
    return t20_v_get_f32(c, 0u);
#else
    (void)c;
    (void)ret_lr;
    return sinf(v);
#endif
}

ACNH_ALWAYS_INLINE float t20_cos_f32(Cpu *c, float v, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    t20_v_set_f32_zero_hi(c, 0u, v);
    t20_call(c, 0x0320e590ull, ret_lr);
    return t20_v_get_f32(c, 0u);
#else
    (void)c;
    (void)ret_lr;
    return cosf(v);
#endif
}

// ============================================================================
// Havok TLS, MonitorStream, and LIFO Scratch Allocator helpers
// ============================================================================

ACNH_ALWAYS_INLINE uint64_t t20_tls_get(Cpu *c, uint16_t key, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = (uint64_t)key;
    t20_call(c, 0x02f86e40ull, ret_lr);
    return c->x[0];
#else
    (void)ret_lr;
    const uint8_t *m = c->mem;
    uint32_t tp  = (uint32_t)le_ld64(m + (uint32_t)c->tpidrro + 0x1f8u);
    uint32_t arr = (uint32_t)le_ld64(m + tp + 0x80u + (le_ld32(m + 0x04aa4094u) << 3));
    return le_ld64(m + arr + (((uint32_t)key & 0xffffu) << 3));
#endif
}

static __attribute__((noinline)) void t20_monitor_begin(Cpu *c, uint64_t ms, uint64_t name, uint64_t ret_lr) {
    c->x[0] = ms;
    c->x[1] = name;
#ifdef GAME_HOT_HLE_STANDALONE
    t20_call(c, 0x02fb7d70ull, ret_lr);
#else
    (void)ret_lr;
    hle_game_02fb7d70(c);
#endif
}

static __attribute__((noinline)) void t20_monitor_end(Cpu *c, uint64_t ms, uint64_t name, uint64_t ret_lr) {
    c->x[0] = ms;
    c->x[1] = name;
#ifdef GAME_HOT_HLE_STANDALONE
    t20_call(c, 0x02fb7de0ull, ret_lr);
#else
    (void)ret_lr;
    hle_game_02fb7de0(c);
#endif
}

ACNH_ALWAYS_INLINE uint32_t t20_lifo_get_alloc(Cpu *c, uint64_t tls_ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t key_va  = m_ldp32(m, 0x043276f8u);
    uint16_t key     = m_ld16(m, key_va);
    uint64_t alloc   = t20_tls_get(c, key, tls_ret_lr);
    if (alloc == 0ull) {
        uint32_t def_ptr = m_ldp32(m, 0x04329f00u);
        alloc = m_ld64(m, def_ptr);
    }
    return (uint32_t)alloc;
}

static __attribute__((noinline)) uint32_t t20_lifo_alloc(
    Cpu *c, int32_t aligned_sz, uint64_t tls_ret_lr, uint64_t slow_ret_lr)
{
    uint8_t *m = c->mem;
    uint32_t alloc = t20_lifo_get_alloc(c, tls_ret_lr);
    uint64_t sz64  = (uint64_t)(int64_t)aligned_sz;
    uint64_t cap   = m_ld64(m, alloc + 16u);
    if (cap >= sz64) {
        uint64_t cur  = m_ld64(m, alloc + 24u);
        uint64_t end  = m_ld64(m, alloc + 32u);
        uint64_t next = cur + sz64;
        if (end >= next) {
            m_st64(m, alloc + 24u, next);
            return (uint32_t)cur;
        }
    }
    c->x[0] = (uint64_t)alloc;
    c->x[1] = sz64;
    t20_call(c, 0x02f84270ull, slow_ret_lr);
    return (uint32_t)c->x[0];
}

static __attribute__((noinline)) void t20_lifo_free(
    Cpu *c, uint32_t ptr, int32_t aligned_sz, uint64_t tls_ret_lr, uint64_t slow_ret_lr)
{
    uint8_t *m = c->mem;
    uint32_t alloc = t20_lifo_get_alloc(c, tls_ret_lr);
    uint64_t sz64  = (uint64_t)(int64_t)aligned_sz;
    uint64_t cap   = m_ld64(m, alloc + 16u);
    if (cap >= sz64) {
        uint64_t cur = m_ld64(m, alloc + 24u);
        if (cur == (uint64_t)ptr + sz64) {
            uint64_t base = m_ld64(m, alloc + 40u);
            if (base != (uint64_t)ptr) {
                m_st64(m, alloc + 24u, (uint64_t)ptr);
                return;
            }
        }
    }
    c->x[0] = (uint64_t)alloc;
    c->x[1] = (uint64_t)ptr;
    c->x[2] = sz64;
    t20_call(c, 0x02f846e0ull, slow_ret_lr);
}

// ============================================================================
// Exact AArch64 FRSQRTE / FRSQRTS (float32, RN default) for 0x03126500
// ============================================================================

static const uint8_t t20_rsqrt_tab[384] = {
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

static inline float t20_arm_frsqrte_f32(float a) {
    uint32_t x   = t20_f32_to_u32(a);
    uint32_t s   = x & 0x80000000u;
    uint32_t mag = x & 0x7fffffffu;
    if (mag > 0x7f800000u) return t20_u32_to_f32(x | 0x00400000u);
    if (mag == 0u)         return t20_u32_to_f32(s | 0x7f800000u);
    if (s)                 return t20_u32_to_f32(0x7fc00000u);
    if (mag == 0x7f800000u) return 0.0f;
    int32_t  e    = (int32_t)(x >> 23);
    uint32_t frac = x & 0x7fffffu;
    if (e == 0) {
        while (!(frac >> 22)) { frac <<= 1; e--; }
        frac = (frac << 1) & 0x7fffffu;
    }
    int      scaled = (e & 1) ? (128 | (int)(frac >> 16)) : (256 | (int)(frac >> 15));
    int32_t  re     = (380 - e) / 2;
    uint32_t est    = (uint32_t)t20_rsqrt_tab[scaled - 128];
    return t20_u32_to_f32(((uint32_t)re << 23) | (est << 15));
}

static inline float t20_arm_frsqrts_f32(float a, float b) {
    uint32_t ua = t20_f32_to_u32(a) & 0x7fffffffu;
    uint32_t ub = t20_f32_to_u32(b) & 0x7fffffffu;
    if ((ua == 0x7f800000u && ub == 0u) || (ua == 0u && ub == 0x7f800000u)) {
        return 1.5f;
    }
    if (ua >= 0x01000000u) return fmaf(t20_fneg(a) * 0.5f, b, 1.5f);
    if (ub >= 0x01000000u) return fmaf(t20_fneg(a), b * 0.5f, 1.5f);
    return fmaf(t20_fneg(a), b, 3.0f) * 0.5f;
}

// Exact 1-step NR rsqrt with ARM64 fcmle <= 0.0f zero-mask (matches 0x030a94a0 & 0x030a9d20).
static inline float t20_arm_rsqrt1_safe(float d) {
    float r = t20_arm_frsqrte_f32(d);
    float s = t20_arm_frsqrts_f32(d, r * r);
    float out = r * s;
    if (d <= 0.0f) return 0.0f;
    return out;
}

// Exact 2-step NR rsqrt with ARM64 fcmle <= 0.0f zero-mask (matches 0x030828a0 & 0x03126500).
static __attribute__((noinline)) float t20_arm_rsqrt2_safe(float d) {
    float r = t20_arm_frsqrte_f32(d);
    r = r * t20_arm_frsqrts_f32(d, r * r);
    r = t20_arm_frsqrts_f32(d, r * r) * r;
    if (d <= 0.0f) return 0.0f;
    return r;
}

// Returns 1 if a matched LIFO alloc+free of total_sz would take the fast-path bump-pointer
// round-trip with zero net state change on the LIFO allocator header (allowing native-buffer
// fast paths to elide scratch alloc/memset/free completely!).
static inline int t20_lifo_fast_noop_ok(Cpu *c, int32_t total_sz) {
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(CLOTH_CHAIN_TEST)
    if (total_sz <= 0) return 1;
    const uint8_t *m = c->mem;
    uint32_t alloc = t20_lifo_get_alloc(c, 0x03187868ull);
    uint64_t sz64  = (uint64_t)(int64_t)total_sz;
    uint64_t cap   = m_ld64(m, alloc + 16u);
    if (cap >= sz64) {
        uint64_t cur  = m_ld64(m, alloc + 24u);
        uint64_t end  = m_ld64(m, alloc + 32u);
        uint64_t base = m_ld64(m, alloc + 40u);
        if (end >= cur + sz64 && base != cur) {
            return 1;
        }
    }
    return 0;
#else
    (void)c;
    (void)total_sz;
    return 0;
#endif
}

// ============================================================================
// 1. 0x0311ed90: hclSimulateOperator::operate thunk (1 insn `b 0x0311eda0`)
// ============================================================================

ACNH_HOT void hle_game_0311ed90(Cpu *c) {
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(CLOTH_CHAIN_TEST)
    hle_game_0311eda0(c);
#else
    guest_call(c, 0x0311eda0ull);
#endif
}

// ============================================================================
// 2. 0x02f86e40: Havok TLS getter (12 insns)
//    tp = le_ld64(tpidrro+0x1f8); arr = le_ld64(tp+0x80+(le_ld32(0x04aa4094)<<3));
//    x0 = le_ld64(arr + ((w0 & 0xffff) << 3));
// ============================================================================

ACNH_HOT void hle_game_02f86e40(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t tp  = (uint32_t)le_ld64(m + (uint32_t)c->tpidrro + 0x1f8u);
    uint32_t arr = (uint32_t)le_ld64(m + tp + 0x80u + (le_ld32(m + 0x04aa4094u) << 3));
    c->x[0] = le_ld64(m + arr + (((uint32_t)c->x[0] & 0xffffu) << 3));
}

// ============================================================================
// 3. 0x03124910: hclSimulateOperator::solve (202 insns)
//    Inlines 0x0311e6d0 (2 insns), 0x0311e6e0 (11 insns), 0x03085de0 (7 insns),
//    and 0x03124e70 (45 insns).
// ============================================================================

// Inline 0x03085d30 / 0x03085d40 / 0x03085d50 constraint stiffness-scale prep helpers.
static inline void t20_exec_prep_fn(
    Cpu *c, uint64_t prep_fn, uint32_t inst, uint32_t cs, uint32_t step, int32_t substep_n,
    ClothNativeBuf *nb)
{
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(CLOTH_CHAIN_TEST)
    if (prep_fn == 0x03085d30ull || prep_fn == 0x03085d40ull) {
        t20_v_set_f32_zero_hi(c, 0u, 1.0f);
        return;
    }
    if (prep_fn == 0x03085d50ull) {
        const uint8_t *m = c->mem;
        if (substep_n == 1 && m_ldf32(m, inst + 0x144u) == 1.0f && m_ldf32(m, inst + 0x148u) == 1.0f) {
            t20_v_set_f32_zero_hi(c, 0u, 1.0f);
            return;
        }
        uint32_t cs_type = m_ld32(m, cs + 0x24u);
        if (cs_type == 10u || cs_type == 5u) {
            t20_v_set_f32_zero_hi(c, 0u, ((uint32_t)(substep_n - 1) == step) ? 1.0f : 0.0f);
            return;
        }
        if (cs_type == 8u) {
            t20_v_set_f32_zero_hi(c, 0u, (float)(int32_t)(step + 1u) / (float)substep_n);
            return;
        }
        float base = (m_ldf32(m, inst + 0x144u) * (float)substep_n) * m_ldf32(m, inst + 0x148u);
        float expv = m_ldf32(m, 0x039d5e7cu); // -1.725f
        t20_v_set_f32_zero_hi(c, 0u, base);
        t20_v_set_f32_zero_hi(c, 1u, expv);
        t20_call(c, 0x02f82090ull, 0x03124ad0ull);
        return;
    }
#endif
    if (nb != NULL) {
        cloth_nbuf_flush(c->mem, nb);
        nb->valid = 0u;
    }
    c->x[0] = (uint64_t)inst;
    c->x[1] = (uint64_t)cs;
    c->x[2] = (uint64_t)step;
    c->x[3] = (uint64_t)(uint32_t)substep_n;
    t20_call(c, prep_fn, 0x03124ad0ull);
}

// Direct-C dispatch for hot Havok constraint solvers (zero rt_dispatch, stays in native buffer!)
static inline void t20_exec_constraint_solve(
    Cpu *c, uint64_t solve_fn, uint32_t cs, uint32_t inst, uint32_t w25, uint64_t ret_lr,
    ClothNativeBuf *nb)
{
    c->x[0] = (uint64_t)cs;
    c->x[1] = (uint64_t)inst;
    c->x[2] = (uint64_t)w25;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(CLOTH_CHAIN_TEST)
    if (solve_fn == 0x030c35e0ull) {
        hle_game_030c35e0_nb(c, nb);
        return;
    }
    if (solve_fn == 0x030a94a0ull) {
        hle_game_030a94a0_nb(c, nb);
        return;
    }
#endif
    if (nb != NULL) {
        cloth_nbuf_flush(c->mem, nb);
        nb->valid = 0u;
    }
    t20_call(c, solve_fn, ret_lr);
}

ACNH_HOT void hle_game_03124910_nb(Cpu *c, ClothNativeBuf *nb) {
    uint8_t *m       = c->mem;
    uint32_t arg_op  = (uint32_t)c->x[0];
    uint32_t arg_ctx = (uint32_t)c->x[1];
    uint32_t inst    = (uint32_t)c->x[2];
    uint32_t arg_w3  = (uint32_t)c->x[3];
    float    dt      = t20_v_get_f32(c, 0u);

    uint32_t ms_key_va = m_ldp32(m, 0x0432a848u);
    uint64_t ms = t20_tls_get(c, m_ld16(m, ms_key_va), 0x03124954ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t20_monitor_begin(c, ms, 0x0398cd45ull, 0x03124964ull); // "TtSolve"
    }

    uint32_t sim_data = m_ldp32(m, inst + 24u);
    uint32_t cfg_obj  = m_ldp32(m, inst + 624u);
    int32_t  cfg_cnt  = (int32_t)m_ld32(m, cfg_obj + 144u);
    uint32_t cfg_val  = 0u;
    if (cfg_cnt >= 1) {
        uint32_t target_key = m_ld32(m, cfg_obj + 308u);
        uint32_t map_arr    = m_ldp32(m, cfg_obj + 136u);
        for (int32_t i = 0; i < cfg_cnt; i++) {
            uint32_t ent = map_arr + ((uint32_t)i << 4);
            if (m_ld32(m, ent) == target_key) {
                cfg_val = m_ldp32(m, ent + 8u);
                break;
            }
        }
    }

    uint32_t op_id  = m_ld32(m, arg_op + 32u);
    uint32_t op_cfg = 0u;
    if (op_id != 0x7fffffffu) {
        int32_t cnt2 = (int32_t)m_ld32(m, cfg_val + 40u);
        if (cnt2 >= 1) {
            uint32_t arr2 = m_ldp32(m, cfg_val + 32u);
            for (int32_t i = 0; i < cnt2; i++) {
                uint32_t ent = arr2 + ((uint32_t)i << 4);
                if (m_ld32(m, ent) == op_id) {
                    op_cfg = m_ldp32(m, ent + 8u);
                    break;
                }
            }
        }
    }

    // Inline 0x0311e6d0(op_cfg) and 0x0311e6e0(op_cfg)
    int32_t  cfg_idx    = (int32_t)m_ld32(m, op_cfg + 36u);
    uint32_t cfg_arr    = m_ldp32(m, arg_op + 80u);
    int32_t  substep_n  = (int32_t)m_ld32(m, op_cfg + 40u);
    if (substep_n == 0) {
        uint32_t p_op  = m_ldp32(m, op_cfg + 24u);
        uint32_t p_arr = m_ldp32(m, p_op + 80u);
        substep_n = (int32_t)m_ld8(m, p_arr + (uint32_t)(cfg_idx * 48) + 40u);
    }

    uint32_t w24   = m_ld32(m, inst + 320u);
    float    s1    = m_ldf32(m, inst + 324u);
    float    s0    = m_ldf32(m, inst + 328u);
    uint32_t entry = cfg_arr + (uint32_t)(cfg_idx * 48);
    uint32_t w25;
    if (w24 == 1u) {
        if (m_ld8(m, entry + 43u) == 0u) {
            w25 = 0u;
            w24 = 1u;
        } else {
            w24 = 2u;
            w25 = (uint32_t)(substep_n != 1) | (uint32_t)(s1 != 1.0f) | (uint32_t)(s0 != 1.0f);
        }
    } else {
        w25 = (uint32_t)(substep_n != 1) | (uint32_t)(s1 != 1.0f) | (uint32_t)(s0 != 1.0f);
    }

    uint32_t iter_ptr = entry + 41u;
    uint32_t iter_cnt = m_ld8(m, iter_ptr);
    if (iter_cnt != 0u) {
        uint32_t list_arr_ptr = entry + 8u;
        uint32_t list_cnt_ptr = entry + 16u;
        int32_t  list_cnt     = (int32_t)m_ld32(m, list_cnt_ptr);
        uint32_t cur_iters    = iter_cnt;
        uint32_t it           = 0u;
        do {
            if (list_cnt >= 1) {
                int64_t j = 0;
                do {
                    uint32_t list_arr = m_ldp32(m, list_arr_ptr);
                    int32_t  cs_idx   = (int32_t)m_ld32(m, list_arr + ((uint32_t)j << 2));
                    if (cs_idx == -1) {
                        c->x[0] = (uint64_t)arg_op;
                        c->x[1] = (uint64_t)arg_ctx;
                        c->x[2] = (uint64_t)inst;
                        t20_v_set_f32_zero_hi(c, 0u, dt);
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(CLOTH_CHAIN_TEST)
                        hle_game_03126070_nb(c, nb);
#else
                        t20_call(c, 0x03126070ull, 0x03124b0cull);
#endif
                    } else {
                        uint32_t cs_arr = m_ldp32(m, sim_data + 136u);
                        uint32_t cs     = m_ldp32(m, cs_arr + ((uint32_t)cs_idx << 3));

                        // Inline 0x03085de0(inst->0x278, inst, w24, cs, arg_w3, substep_n)
                        uint32_t disp_obj = m_ldp32(m, inst + 632u);
                        uint32_t fn_tbl   = m_ldp32(m, disp_obj + 24u);
                        uint64_t prep_fn  = m_ld64(m, fn_tbl + (uint32_t)((int64_t)(int32_t)w24 << 3));
                        t20_exec_prep_fn(c, prep_fn, inst, cs, arg_w3, substep_n, nb);

                        // Virtual call cs->vtable[7](cs, inst, w25) (direct-C for 0x030c35e0 & 0x030a94a0!)
                        uint32_t vtbl     = m_ldp32(m, cs);
                        uint64_t solve_fn = m_ld64(m, vtbl + 56u);
                        t20_exec_constraint_solve(c, solve_fn, cs, inst, w25, 0x03124ae8ull, nb);
                    }
                    list_cnt = (int32_t)m_ld32(m, list_cnt_ptr);
                    j++;
                } while (j < (int64_t)list_cnt);
                cur_iters = m_ld8(m, iter_ptr);
            }
            it++;
        } while (it < cur_iters);
    }

    if (m_ld8(m, inst + 617u) != 0u) {
        uint32_t sd = m_ldp32(m, inst + 24u);
        int32_t  n  = (int32_t)m_ld32(m, sd + 160u);
        for (int32_t i = 0; i < n; i++) {
            uint32_t arr = m_ldp32(m, sd + 152u);
            uint32_t obj = m_ldp32(m, arr + ((uint32_t)i << 3));
            if (m_ld32(m, obj + 36u) == 19u) {
                int32_t  m_cnt = (int32_t)m_ld32(m, inst + 520u);
                uint32_t found = 0u;
                if (m_cnt >= 1) {
                    uint32_t m_arr = m_ldp32(m, inst + 512u);
                    uint32_t key   = m_ld32(m, obj + 32u);
                    for (int32_t k = 0; k < m_cnt; k++) {
                        uint32_t ent = m_arr + ((uint32_t)k << 4);
                        if (m_ld32(m, ent) == key) {
                            found = m_ldp32(m, ent + 8u);
                            break;
                        }
                    }
                }
                // Inline 0x03124e70(found, dt) (45 insns)
                uint32_t info = m_ldp32(m, found + 72u);
                int32_t  ecnt = (int32_t)m_ld32(m, info + 48u);
                for (int32_t k = 0; k < ecnt; k++) {
                    uint32_t states = m_ldp32(m, found + 56u);
                    uint8_t  st     = m_ld8(m, states + (uint32_t)k);
                    if (st == 2u) {
                        uint32_t timers = m_ldp32(m, found + 40u);
                        float    tv     = m_ldf32(m, timers + ((uint32_t)k << 2)) + dt;
                        m_stf32(m, timers + ((uint32_t)k << 2), tv);
                        float    tv2    = m_ldf32(m, m_ldp32(m, found + 40u) + ((uint32_t)k << 2));
                        float    lim    = m_ldf32(m, m_ldp32(m, found + 72u) + 56u);
                        if (tv2 > lim) {
                            m_st8(m, m_ldp32(m, found + 56u) + (uint32_t)k, 1u);
                        }
                    } else if (st == 3u) {
                        uint32_t timers = m_ldp32(m, found + 40u);
                        float    tv     = m_ldf32(m, timers + ((uint32_t)k << 2)) + dt;
                        m_stf32(m, timers + ((uint32_t)k << 2), tv);
                        float    tv2    = m_ldf32(m, m_ldp32(m, found + 40u) + ((uint32_t)k << 2));
                        float    lim    = m_ldf32(m, m_ldp32(m, found + 72u) + 60u);
                        if (tv2 > lim) {
                            m_st8(m, m_ldp32(m, found + 56u) + (uint32_t)k, 0u);
                        }
                    }
                    ecnt = (int32_t)m_ld32(m, m_ldp32(m, found + 72u) + 48u);
                }
                sd = m_ldp32(m, inst + 24u);
            }
            n = (int32_t)m_ld32(m, sd + 160u);
        }
    }

    uint64_t ms_end = t20_tls_get(c, m_ld16(m, m_ldp32(m, 0x0432a848u)), 0x03124bd0ull);
    if (__builtin_expect(ms_end != 0ull, 0)) {
        t20_monitor_end(c, ms_end, 0x0396dc87ull, c->x[30]); // "Et"
    }
}

ACNH_HOT void hle_game_03124910(Cpu *c) {
    hle_game_03124910_nb(c, NULL);
}

// ============================================================================
// 4. 0x031877e0: hclSimulateOperator::integrate (273 insns)
//    Inlines 0x030840c0 (7 insns), LIFO scratch alloc/free, monitor begin/end,
//    and the 4-lane Verlet particle integration loop (0-ULP bit-exact).
// ============================================================================

ACNH_HOT void hle_game_031877e0_nb(Cpu *c, ClothNativeBuf *nb) {
    uint8_t *m    = c->mem;
    uint32_t inst = (uint32_t)c->x[1];
    float    dt   = t20_v_get_f32(c, 0u);

    // 0x03187810 calls nn::util::ReferSymbol("SDK MW+Microsoft+Havok_Cloth-2019_1"), which is a no-op.
    uint32_t ms_key_va = m_ldp32(m, 0x0432a848u);
    uint64_t ms = t20_tls_get(c, m_ld16(m, ms_key_va), 0x03187824ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t20_monitor_begin(c, ms, 0x039c5f06ull, 0x03187834ull); // "TtIntegrate"
    }

    uint32_t sim_data = m_ldp32(m, inst + 24u);
    // Inline 0x030840c0(inst): gravity vec4 pointer
    uint32_t grav_ptr = m_ldp32(m, inst + 576u);
    if (grav_ptr == 0u) {
        grav_ptr = sim_data + 32u;
    }
    float   damp      = m_ldf32(m, inst + 84u);
    int32_t num_parts = (int32_t)m_ld32(m, inst + 40u);
    int32_t act_cnt   = (int32_t)m_ld32(m, inst + 240u);
    int     use_nb    = cloth_nbuf_matches(m, nb, inst);

    int32_t  alloc_sz      = (int32_t)((((uint32_t)num_parts << 4) + 127u) & 0xffffff80u);
    int      skip_lifo     = (use_nb && act_cnt < 1 && num_parts > 0 && t20_lifo_fast_noop_ok(c, alloc_sz));
    uint32_t forces_ptr    = 0u;

    if (!skip_lifo && num_parts != 0) {
        forces_ptr = t20_lifo_alloc(c, alloc_sz, 0x03187868ull, 0x031878acull);
        if (num_parts >= 1) {
            memset(m + forces_ptr, 0, (size_t)((uint32_t)num_parts << 4));
        }
    }

    uint64_t ms_act = t20_tls_get(c, m_ld16(m, ms_key_va), 0x031878d4ull);
    if (__builtin_expect(ms_act != 0ull, 0)) {
        t20_monitor_begin(c, ms_act, 0x039aa5f6ull, 0x031878e4ull); // "TtActions"
    }

    float dt2 = dt * dt;
    if (act_cnt >= 1) {
        int flushed = 0;
        for (int64_t i = 0; i < (int64_t)act_cnt; i++) {
            uint32_t act_arr = m_ldp32(m, inst + 232u);
            uint32_t act     = m_ldp32(m, act_arr + ((uint32_t)i << 3));
            if (act != 0u) {
                uint32_t vtbl = m_ldp32(m, act);
                uint64_t fn   = m_ld64(m, vtbl + 32u);
                if (use_nb && !flushed) {
                    cloth_nbuf_flush(m, nb);
                    flushed = 1;
                }
                c->x[0] = (uint64_t)act;
                c->x[1] = (uint64_t)inst;
                c->x[2] = (uint64_t)forces_ptr;
                t20_v_set_f32_zero_hi(c, 0u, dt);
                t20_call(c, fn, 0x03187920ull);
                // 0x02f69ee0 (Phive cloth wind action) only reads pos/prev and writes forces_ptr!
                if (use_nb && fn != 0x02f69ee0ull) {
                    nb->valid = 0u;
                }
                act_cnt = (int32_t)m_ld32(m, inst + 240u);
            }
        }
    }

    uint64_t ms_act_end = t20_tls_get(c, m_ld16(m, ms_key_va), 0x03187938ull);
    if (__builtin_expect(ms_act_end != 0ull, 0)) {
        t20_monitor_end(c, ms_act_end, 0x0396dc87ull, 0x03187948ull); // "Et"
    }

    // Verlet integration loop (exact 4-lane IEEE-754 op order)
    if (use_nb && num_parts >= 1) {
        cloth_nbuf_ensure_valid(m, nb);
        T20Vec4    g        = m_ldv4(m, grav_ptr);
        T20Vec4    *pos_nb  = nb->pos;
        T20Vec4    *prev_nb = nb->prev;
        ClothPData *pd_nb   = nb->pdata;
        uint32_t    n       = nb->num_parts;

        if (skip_lifo) {
            for (uint32_t i = 0u; i < n; i++) {
                float   mass     = pd_nb[i].mass;
                float   inv_mass = pd_nb[i].inv_mass;
                T20Vec4 p_cur    = pos_nb[i];
                T20Vec4 p_prev   = prev_nb[i];

                T20Vec4 p_new;
                p_new.x = (p_cur.x + (damp * (p_cur.x - p_prev.x))) + (dt2 * ((0.0f + (mass * g.x)) * inv_mass));
                p_new.y = (p_cur.y + (damp * (p_cur.y - p_prev.y))) + (dt2 * ((0.0f + (mass * g.y)) * inv_mass));
                p_new.z = (p_cur.z + (damp * (p_cur.z - p_prev.z))) + (dt2 * ((0.0f + (mass * g.z)) * inv_mass));
                p_new.w = (p_cur.w + (damp * (p_cur.w - p_prev.w))) + (dt2 * ((0.0f + (mass * g.w)) * inv_mass));

                pos_nb[i]  = p_new;
                prev_nb[i] = p_cur;
            }
        } else {
            uint32_t f_ptr = forces_ptr;
            for (uint32_t i = 0u; i < n; i++) {
                uint32_t off      = i << 4;
                float    mass     = pd_nb[i].mass;
                float    inv_mass = pd_nb[i].inv_mass;
                T20Vec4  f        = m_ldv4(m, f_ptr + off);
                T20Vec4  p_cur    = pos_nb[i];
                T20Vec4  p_prev   = prev_nb[i];

                T20Vec4 p_new;
                p_new.x = (p_cur.x + (damp * (p_cur.x - p_prev.x))) + (dt2 * ((f.x + (mass * g.x)) * inv_mass));
                p_new.y = (p_cur.y + (damp * (p_cur.y - p_prev.y))) + (dt2 * ((f.y + (mass * g.y)) * inv_mass));
                p_new.z = (p_cur.z + (damp * (p_cur.z - p_prev.z))) + (dt2 * ((f.z + (mass * g.z)) * inv_mass));
                p_new.w = (p_cur.w + (damp * (p_cur.w - p_prev.w))) + (dt2 * ((f.w + (mass * g.w)) * inv_mass));

                pos_nb[i]  = p_new;
                prev_nb[i] = p_cur;
            }
        }
        nb->pos_dirty  = 1u;
        nb->prev_dirty = 1u;
    } else {
        uint32_t pdata_ptr = m_ldp32(m, sim_data + 64u);
        uint32_t cur_ptr   = m_ldp32(m, inst + 32u);
        uint32_t prev_ptr  = m_ldp32(m, inst + 48u);
        uint32_t f_ptr     = forces_ptr;

        int32_t total_iters = (num_parts >= 0) ? num_parts : (num_parts & 3);
        for (int32_t i = 0; i < total_iters; i++) {
            uint32_t off      = (uint32_t)i << 4;
            float    mass     = m_ldf32(m, pdata_ptr + off);
            float    inv_mass = m_ldf32(m, pdata_ptr + off + 4u);
            T20Vec4  g        = m_ldv4(m, grav_ptr);
            T20Vec4  f        = m_ldv4(m, f_ptr + off);
            T20Vec4  p_cur    = m_ldv4(m, cur_ptr + off);
            T20Vec4  p_prev   = m_ldv4(m, prev_ptr + off);

            T20Vec4 p_new;
            p_new.x = (p_cur.x + (damp * (p_cur.x - p_prev.x))) + (dt2 * ((f.x + (mass * g.x)) * inv_mass));
            p_new.y = (p_cur.y + (damp * (p_cur.y - p_prev.y))) + (dt2 * ((f.y + (mass * g.y)) * inv_mass));
            p_new.z = (p_cur.z + (damp * (p_cur.z - p_prev.z))) + (dt2 * ((f.z + (mass * g.z)) * inv_mass));
            p_new.w = (p_cur.w + (damp * (p_cur.w - p_prev.w))) + (dt2 * ((f.w + (mass * g.w)) * inv_mass));

            m_stv4(m, cur_ptr + off, p_new);
            m_stv4(m, prev_ptr + off, p_cur);
        }
    }

    uint64_t ms_end = t20_tls_get(c, m_ld16(m, ms_key_va), 0x03187b48ull);
    if (__builtin_expect(ms_end != 0ull, 0)) {
        t20_monitor_end(c, ms_end, 0x0396dc87ull, 0x03187b58ull); // "Et"
    }

    if (!skip_lifo) {
        t20_lifo_free(c, forces_ptr, alloc_sz, 0x03187b68ull, c->x[30]);
    }
}

ACNH_HOT void hle_game_031877e0(Cpu *c) {
    hle_game_031877e0_nb(c, NULL);
}

// ============================================================================
// 5. 0x03126500: hclSimulateOperator capsule & tri/edge-sample collider (1,915 insns)
//    Inlines 0x030828a0, LIFO scratch alloc/free, unified tri/edge sample collision
//    loops (mode==2 vs mode!=2, unfiltered vs layered), and calls hle_game_03139f40
//    directly on Wii U when mode==0.
// ============================================================================

typedef struct {
    T20Vec4 start;
    T20Vec4 end;
    float   radius;
    float   inv_len_sq;
} T20Capsule;

static __attribute__((noinline)) void t20_build_world_capsule(
    const uint8_t *m, uint32_t collidable, T20Capsule *out)
{
    uint32_t shape = m_ldp32(m, collidable + 136u);
    T20Vec4 c0 = m_ldv4(m, collidable + 32u);
    T20Vec4 c1 = m_ldv4(m, collidable + 48u);
    T20Vec4 c2 = m_ldv4(m, collidable + 64u);
    T20Vec4 tr = m_ldv4(m, collidable + 80u);

    T20Vec4 ls = m_ldv4(m, shape + 32u);
    T20Vec4 le = m_ldv4(m, shape + 48u);

    T20Vec4 ws, we;
    ws.x = tr.x + ((c2.x * ls.z) + ((c0.x * ls.x) + (c1.x * ls.y)));
    ws.y = tr.y + ((c2.y * ls.z) + ((c0.y * ls.x) + (c1.y * ls.y)));
    ws.z = tr.z + ((c2.z * ls.z) + ((c0.z * ls.x) + (c1.z * ls.y)));
    ws.w = tr.w + ((c2.w * ls.z) + ((c0.w * ls.x) + (c1.w * ls.y)));

    we.x = tr.x + ((c2.x * le.z) + ((c0.x * le.x) + (c1.x * le.y)));
    we.y = tr.y + ((c2.y * le.z) + ((c0.y * le.x) + (c1.y * le.y)));
    we.z = tr.z + ((c2.z * le.z) + ((c0.z * le.x) + (c1.z * le.y)));
    we.w = tr.w + ((c2.w * le.z) + ((c0.w * le.x) + (c1.w * le.y)));

    float dx = we.x - ws.x;
    float dy = we.y - ws.y;
    float dz = we.z - ws.z;
    float d2 = ((dx * dx) + (dy * dy)) + (dz * dz);
    float r  = t20_arm_rsqrt2_safe(d2);
    float len = d2 * r;

    out->start      = ws;
    out->end        = we;
    out->radius     = m_ldf32(m, shape + 80u);
    out->inv_len_sq = 1.0f / (len * len);
}

// Unified triangle-sample & edge-sample capsule collision pass (covers all 4 code copies in 0x03126500).
static __attribute__((noinline)) void t20_collide_tri_edge_samples(
    uint8_t *m,
    uint32_t inst,
    uint32_t idx_arr,
    int32_t  count,
    const T20Capsule *cap,
    int      is_mode2,
    int      use_layer_filter,
    uint32_t collidable,
    uint16_t layer_base_idx,
    uint32_t layer_skip_ptr,
    uint32_t layer_val_ptr)
{
    if (count < 1) return;
    uint32_t sd = m_ldp32(m, inst + 24u);

    uint32_t tri_idx_off   = is_mode2 ? 720u : 688u;
    uint32_t tri_hdr_off   = is_mode2 ? 656u : 592u;
    uint32_t tri_hdr_str   = is_mode2 ? 8u   : 6u;
    uint32_t tri_hdr_cnt   = is_mode2 ? 6u   : 4u;
    uint32_t tri_list_off  = is_mode2 ? 640u : 576u;

    // 1. Triangle samples loop
    for (int32_t i = 0; i < count; i++) {
        uint32_t p = (uint32_t)m_ld16(m, idx_arr + ((uint32_t)i << 1));
        if (use_layer_filter) {
            uint32_t rel = p - (uint32_t)layer_base_idx;
            int8_t   col_l = (int8_t)m_ld8(m, collidable + 156u);
            int8_t   prt_l = (int8_t)m_ld8(m, layer_val_ptr + rel);
            if (col_l < prt_l) continue;
            if (m_ld8(m, layer_skip_ptr + rel) != 0u) continue;
        }

        uint32_t t_idx = (uint32_t)m_ld16(m, m_ldp32(m, sd + tri_idx_off) + (p << 1));
        if (t_idx == 0xffffu) continue;

        float    p_rad   = m_ldf32(m, m_ldp32(m, sd + 64u) + (p << 4) + 8u);
        uint32_t thdr    = m_ldp32(m, sd + tri_hdr_off) + t_idx * tri_hdr_str;
        uint32_t t_cnt   = (uint32_t)m_ld8(m, thdr + tri_hdr_cnt);
        if (t_cnt == 0u) continue;

        uint32_t pos_arr = m_ldp32(m, inst + 32u);
        T20Vec4  v3      = m_ldv4(m, pos_arr + (p << 4));
        uint32_t t_iter  = 0u;
        do {
            uint32_t pos_cur = (t_iter == 0u) ? pos_arr : m_ldp32(m, inst + 32u);
            uint32_t t_id    = ((uint32_t)m_ld16(m, thdr + 2u) + (t_iter & 0xffu)) & 0xffffu;
            uint32_t tri_ent = m_ldp32(m, sd + tri_list_off) + t_id * 6u;
            uint32_t v1_i    = (uint32_t)m_ld16(m, tri_ent);
            uint32_t v2_i    = (uint32_t)m_ld16(m, tri_ent + 2u);
            uint32_t s_idx   = (uint32_t)m_ld16(m, tri_ent + 4u);

            T20Vec4 v4 = m_ldv4(m, pos_cur + (v1_i << 4));
            T20Vec4 v5 = m_ldv4(m, pos_cur + (v2_i << 4));
            uint32_t shdr  = m_ldp32(m, sd + 528u) + (s_idx << 2);
            uint32_t s_cnt = (uint32_t)m_ld8(m, shdr + 2u);
            if (s_cnt != 0u) {
                T20Vec4 e1 = { v4.x - v3.x, v4.y - v3.y, v4.z - v3.z, v4.w - v3.w };
                T20Vec4 e2 = { v5.x - v3.x, v5.y - v3.y, v5.z - v3.z, v5.w - v3.w };
                // Exact ARM64 cross product (lane 3 = n.x per ext+mov v6.d[1], v7.d[0]!)
                float nx = (e1.y * e2.z) - (e2.y * e1.z);
                float ny = (e1.z * e2.x) - (e2.z * e1.x);
                float nz = (e1.x * e2.y) - (e2.x * e1.y);
                T20Vec4 n = { nx, ny, nz, nx };
                float n_len2 = (nz * nz) + ((nx * nx) + (ny * ny));

                uint32_t s_iter = 0u;
                do {
                    uint32_t b_id  = ((uint32_t)m_ld16(m, shdr) + (s_iter & 0xffu)) & 0xffffu;
                    uint32_t b_ptr = m_ldp32(m, sd + 512u) + (b_id << 3);
                    float    bu    = m_ldf32(m, b_ptr);
                    float    bv    = m_ldf32(m, b_ptr + 4u);

                    T20Vec4 sp;
                    sp.x = (v3.x + (e1.x * bu)) + (e2.x * bv);
                    sp.y = (v3.y + (e1.y * bu)) + (e2.y * bv);
                    sp.z = (v3.z + (e1.z * bu)) + (e2.z * bv);
                    sp.w = (v3.w + (e1.w * bu)) + (e2.w * bv);

                    T20Vec4 ab = {
                        cap->end.x - cap->start.x,
                        cap->end.y - cap->start.y,
                        cap->end.z - cap->start.z,
                        cap->end.w - cap->start.w,
                    };
                    T20Vec4 ap = {
                        sp.x - cap->start.x,
                        sp.y - cap->start.y,
                        sp.z - cap->start.z,
                        sp.w - cap->start.w,
                    };
                    float dot = ((ab.x * ap.x) + (ab.y * ap.y)) + (ab.z * ap.z);
                    float t   = cap->inv_len_sq * dot;
                    float tm  = t20_fmin(t, 1.0f);
                    t = (t < 0.0f) ? 0.0f : tm;

                    T20Vec4 diff = {
                        sp.x - (cap->start.x + (ab.x * t)),
                        sp.y - (cap->start.y + (ab.y * t)),
                        sp.z - (cap->start.z + (ab.z * t)),
                        sp.w - (cap->start.w + (ab.w * t)),
                    };
                    float dist2    = ((diff.x * diff.x) + (diff.y * diff.y)) + (diff.z * diff.z);
                    float inv_dist = t20_arm_rsqrt2_safe(dist2);
                    float dist     = dist2 * inv_dist;
                    float pen      = (dist - cap->radius) - p_rad;

                    if (pen < 0.0f) {
                        T20Vec4 dir = {
                            diff.x * inv_dist,
                            diff.y * inv_dist,
                            diff.z * inv_dist,
                            diff.w * inv_dist,
                        };
                        float   inv_n = t20_arm_rsqrt2_safe(n_len2);
                        T20Vec4 un    = { n.x * inv_n, n.y * inv_n, n.z * inv_n, n.w * inv_n };
                        float   dp    = ((dir.x * un.x) + (dir.y * un.y)) + (dir.z * un.z);
                        if (dp < 0.0f) {
                            un.x = t20_fneg(un.x);
                            un.y = t20_fneg(un.y);
                            un.z = t20_fneg(un.z);
                            // lane 3 (un.w) is explicitly preserved by ARM64 mov v18.s[3], v19.s[1]
                        }
                        v3.x = v3.x - (pen * un.x);
                        v3.y = v3.y - (pen * un.y);
                        v3.z = v3.z - (pen * un.z);
                        v3.w = v3.w - (pen * un.w);
                        m_stv4(m, pos_arr + (p << 4), v3);
                        s_cnt = (uint32_t)m_ld8(m, shdr + 2u);
                    }
                    s_iter++;
                } while ((s_iter & 0xffu) < s_cnt);
                t_cnt = (uint32_t)m_ld8(m, thdr + tri_hdr_cnt);
            }
            t_iter++;
        } while ((t_iter & 0xffu) < t_cnt);
    }

    // 2. Edge samples loop
    uint32_t edge_cnt_off = is_mode2 ? 632u : 568u;
    if (m_ld32(m, sd + edge_cnt_off) == 0u) return;

    uint32_t edge_idx_off  = is_mode2 ? 704u : 672u;
    uint32_t edge_hdr_off  = is_mode2 ? 624u : 560u;
    uint32_t edge_hdr_str  = is_mode2 ? 8u   : 6u;
    uint32_t edge_hdr_cnt  = is_mode2 ? 6u   : 4u;
    uint32_t edge_list_off = is_mode2 ? 608u : 544u;

    for (int32_t i = 0; i < count; i++) {
        uint32_t p = (uint32_t)m_ld16(m, idx_arr + ((uint32_t)i << 1));
        if (use_layer_filter) {
            uint32_t rel = p - (uint32_t)layer_base_idx;
            int8_t   col_l = (int8_t)m_ld8(m, collidable + 156u);
            int8_t   prt_l = (int8_t)m_ld8(m, layer_val_ptr + rel);
            if (col_l < prt_l) continue;
            if (m_ld8(m, layer_skip_ptr + rel) != 0u) continue;
        }

        uint32_t e_idx = (uint32_t)m_ld16(m, m_ldp32(m, sd + edge_idx_off) + (p << 1));
        if (e_idx == 0xffffu) continue;

        float    p_rad   = m_ldf32(m, m_ldp32(m, sd + 64u) + (p << 4) + 8u);
        uint32_t ehdr    = m_ldp32(m, sd + edge_hdr_off) + e_idx * edge_hdr_str;
        uint32_t e_cnt   = (uint32_t)m_ld8(m, ehdr + edge_hdr_cnt);
        if (e_cnt == 0u) continue;

        uint32_t pos_arr = m_ldp32(m, inst + 32u);
        T20Vec4  v3      = m_ldv4(m, pos_arr + (p << 4));
        uint32_t e_iter  = 0u;
        do {
            uint32_t pos_cur  = (e_iter == 0u) ? pos_arr : m_ldp32(m, inst + 32u);
            uint32_t e_id     = ((uint32_t)m_ld16(m, ehdr + 2u) + (e_iter & 0xffu)) & 0xffffu;
            uint32_t edge_ent = m_ldp32(m, sd + edge_list_off) + (e_id << 2);
            uint32_t v1_i     = (uint32_t)m_ld16(m, edge_ent);
            uint32_t s_idx    = (uint32_t)m_ld16(m, edge_ent + 2u);

            T20Vec4  v4    = m_ldv4(m, pos_cur + (v1_i << 4));
            uint32_t shdr  = m_ldp32(m, sd + 496u) + (s_idx << 2);
            uint32_t s_cnt = (uint32_t)m_ld8(m, shdr + 2u);
            if (s_cnt != 0u) {
                T20Vec4 e1 = { v4.x - v3.x, v4.y - v3.y, v4.z - v3.z, v4.w - v3.w };
                uint32_t s_iter = 0u;
                do {
                    uint32_t b_id = ((uint32_t)m_ld16(m, shdr) + (s_iter & 0xffu)) & 0xffffu;
                    float    bu   = m_ldf32(m, m_ldp32(m, sd + 480u) + (b_id << 2));

                    T20Vec4 sp = {
                        v3.x + (e1.x * bu),
                        v3.y + (e1.y * bu),
                        v3.z + (e1.z * bu),
                        v3.w + (e1.w * bu),
                    };
                    T20Vec4 ab = {
                        cap->end.x - cap->start.x,
                        cap->end.y - cap->start.y,
                        cap->end.z - cap->start.z,
                        cap->end.w - cap->start.w,
                    };
                    T20Vec4 ap = {
                        sp.x - cap->start.x,
                        sp.y - cap->start.y,
                        sp.z - cap->start.z,
                        sp.w - cap->start.w,
                    };
                    float dot = ((ab.x * ap.x) + (ab.y * ap.y)) + (ab.z * ap.z);
                    float t   = cap->inv_len_sq * dot;
                    float tm  = t20_fmin(t, 1.0f);
                    t = (t < 0.0f) ? 0.0f : tm;

                    T20Vec4 diff = {
                        sp.x - (cap->start.x + (ab.x * t)),
                        sp.y - (cap->start.y + (ab.y * t)),
                        sp.z - (cap->start.z + (ab.z * t)),
                        sp.w - (cap->start.w + (ab.w * t)),
                    };
                    float dist2    = ((diff.x * diff.x) + (diff.y * diff.y)) + (diff.z * diff.z);
                    float inv_dist = t20_arm_rsqrt2_safe(dist2);
                    float dist     = dist2 * inv_dist;
                    float pen      = (dist - cap->radius) - p_rad;

                    if (pen < 0.0f) {
                        v3.x = v3.x - ((diff.x * inv_dist) * pen);
                        v3.y = v3.y - ((diff.y * inv_dist) * pen);
                        v3.z = v3.z - ((diff.z * inv_dist) * pen);
                        v3.w = v3.w - ((diff.w * inv_dist) * pen);
                        m_stv4(m, pos_arr + (p << 4), v3);
                        s_cnt = (uint32_t)m_ld8(m, shdr + 2u);
                    }
                    s_iter++;
                } while ((s_iter & 0xffu) < s_cnt);
                e_cnt = (uint32_t)m_ld8(m, ehdr + edge_hdr_cnt);
            }
            e_iter++;
        } while ((e_iter & 0xffu) < e_cnt);
    }
}

static __attribute__((noinline)) void t20_fill_rad_fric(
    uint8_t *m, uint32_t sd, uint32_t idx_arr, int32_t cnt, uint32_t rad_arr, uint32_t fric_arr)
{
    for (int32_t i = 0; i < cnt; i++) {
        uint32_t p     = (uint32_t)m_ld16(m, idx_arr + ((uint32_t)i << 1));
        uint32_t pdata = m_ldp32(m, sd + 64u) + (p << 4);
        m_st32(m, rad_arr  + ((uint32_t)i << 2), m_ld32(m, pdata + 8u));
        m_st32(m, fric_arr + ((uint32_t)i << 2), m_ld32(m, pdata + 12u));
    }
}

ACNH_HOT void hle_game_03126500_nb(Cpu *c, ClothNativeBuf *nb) {
    uint8_t *m          = c->mem;
    int32_t  col_idx    = (int32_t)c->x[0];
    uint32_t ign_mask   = (uint32_t)c->x[1];
    uint32_t inst       = (uint32_t)c->x[2];
    uint32_t flag_w3    = (uint32_t)c->x[3];
    uint32_t flag_w4    = (uint32_t)c->x[4];
    uint32_t col_mode   = (uint32_t)c->x[5];
    float    dt         = t20_v_get_f32(c, 0u);

    uint32_t sd         = m_ldp32(m, inst + 24u);
    int32_t  num_parts  = (int32_t)m_ld32(m, sd + 72u);
    uint32_t cols_base  = m_ldp32(m, inst + 400u);
    uint32_t collidable = cols_base + (uint32_t)(col_idx * 160);

    uint32_t bit_mask = 0u;
    if ((ign_mask & 1u) == 0u) {
        int32_t sh = (col_idx < 30) ? col_idx : 30;
        bit_mask = 1u << ((uint32_t)sh & 31u);
    }

    int32_t idx_alloc_sz = (int32_t)((((uint32_t)num_parts << 1) + 127u) & 0xffffff80u);

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(CLOTH_CHAIN_TEST)
    // Native-endian stack fast path for unlayered particle-capsule collision (col_mode == 0):
    // Eliminates 3x guest LIFO alloc/free, rad/fric buffer copy, guest stack headers, and all
    // per-particle LE byte-swaps inside 0x03139f40!
    if (col_mode == 0u && !((flag_w3 & 1u) && (flag_w4 & 1u)) &&
        num_parts >= 1 && cloth_nbuf_matches(m, nb, inst)) {
        uint16_t pidx_stack[CLOTH_NBUF_MAX];
        uint32_t cnt1 = 0u;
        if (ign_mask & 1u) {
            const ClothPData *pd_nb = nb->pdata;
            for (int32_t i = 0; i < num_parts; i++) {
                if (pd_nb[i].inv_mass != 0.0f) {
                    pidx_stack[cnt1++] = (uint16_t)i;
                }
            }
        } else {
            uint32_t masks = m_ldp32(m, sd + 232u);
            for (int32_t i = 0; i < num_parts; i++) {
                if ((m_ld32(m, masks + ((uint32_t)i << 2)) & bit_mask) != 0u) {
                    pidx_stack[cnt1++] = (uint16_t)i;
                }
            }
        }
        int32_t f4_sz = (cnt1 != 0u) ? (int32_t)(((cnt1 << 2) + 127u) & 0xffffff80u) : 0;
        if (t20_lifo_fast_noop_ok(c, idx_alloc_sz + 2 * f4_sz)) {
            if (cnt1 != 0u) {
                hle_game_03139f40_direct_nb(m, collidable, pidx_stack, cnt1, nb, dt);
            }
            return;
        }
    }
#endif

    // Guest-RAM fallback (layered, tri/edge sample mode, standalone, or LIFO slow path)
    if (nb != NULL) {
        cloth_nbuf_flush(m, nb);
        nb->valid = 0u;
    }

    uint32_t arr1 = 0u;
    if (num_parts != 0) {
        arr1 = t20_lifo_alloc(c, idx_alloc_sz, 0x03126598ull, 0x031265dcull);
    }

    int32_t cnt1 = 0;
    if ((flag_w3 & 1u) && (flag_w4 & 1u)) {
        // Layered 2-list split: arr1 (unlayered) + arr2 (layered)
        uint32_t arr2 = 0u;
        if (num_parts != 0) {
            arr2 = t20_lifo_alloc(c, idx_alloc_sz, 0x03126654ull, 0x03126698ull);
        }

        int32_t cnt2 = 0;
        if (num_parts >= 1) {
            uint32_t lflags = m_ldp32(m, sd + 392u);
            if (ign_mask & 1u) {
                uint32_t pdata = m_ldp32(m, sd + 64u);
                for (int32_t i = 0; i < num_parts; i++) {
                    if (m_ldf32(m, pdata + ((uint32_t)i << 4) + 4u) != 0.0f) {
                        if (m_ld8(m, lflags + (uint32_t)i) == 0u) {
                            m_st16(m, arr1 + ((uint32_t)cnt1 << 1), (uint16_t)i);
                            cnt1++;
                        } else {
                            m_st16(m, arr2 + ((uint32_t)cnt2 << 1), (uint16_t)i);
                            cnt2++;
                        }
                    }
                }
            } else {
                uint32_t masks = m_ldp32(m, sd + 232u);
                for (int32_t i = 0; i < num_parts; i++) {
                    if ((m_ld32(m, masks + ((uint32_t)i << 2)) & bit_mask) != 0u) {
                        if (m_ld8(m, lflags + (uint32_t)i) == 0u) {
                            m_st16(m, arr1 + ((uint32_t)cnt1 << 1), (uint16_t)i);
                            cnt1++;
                        } else {
                            m_st16(m, arr2 + ((uint32_t)cnt2 << 1), (uint16_t)i);
                            cnt2++;
                        }
                    }
                }
            }
        }

        if (cnt2 != 0) {
            uint32_t l_f0   = m_ldp32(m, inst + 544u);
            uint32_t l_skip = m_ldp32(m, inst + 552u);
            uint32_t l_val  = m_ldp32(m, inst + 560u);
            uint32_t l_f3   = m_ldp32(m, inst + 528u);
            uint16_t l_base = m_ld16(m, sd + 424u);

            int32_t  f4_sz = (int32_t)((((uint32_t)cnt2 << 2) + 127u) & 0xffffff80u);
            uint32_t rad2  = t20_lifo_alloc(c, f4_sz, 0x03127300ull, 0x03127348ull);
            uint32_t fric2 = t20_lifo_alloc(c, f4_sz, 0x03127568ull, 0x031275a4ull);
            t20_fill_rad_fric(m, sd, arr2, cnt2, rad2, fric2);

            if (col_mode != 0u) {
                T20Capsule cap;
                t20_build_world_capsule(m, collidable, &cap);
                t20_collide_tri_edge_samples(
                    m, inst, arr2, cnt2, &cap, (col_mode == 2u), 1,
                    collidable, l_base, l_skip, l_val);
            } else {
                uint64_t saved_sp = c->sp;
                uint32_t sp_frame = (uint32_t)(saved_sp - 128ull);
                c->sp = (uint64_t)sp_frame;
                uint32_t sp_arr2 = sp_frame + 0u;
                uint32_t sp_rad2 = sp_frame + 32u;
                uint32_t sp_lctx = sp_frame + 64u;

                m_st64(m, sp_arr2 + 0u,  (uint64_t)arr2);
                m_st32(m, sp_arr2 + 8u,  (uint32_t)cnt2);
                m_st32(m, sp_arr2 + 12u, (uint32_t)num_parts | 0x80000000u);
                m_st64(m, sp_arr2 + 16u, (uint64_t)arr2);
                m_st32(m, sp_arr2 + 24u, (uint32_t)num_parts);

                m_st64(m, sp_rad2 + 0u,  (uint64_t)rad2);
                m_st32(m, sp_rad2 + 8u,  (uint32_t)cnt2);
                m_st32(m, sp_rad2 + 12u, (uint32_t)cnt2 | 0x80000000u);
                m_st64(m, sp_rad2 + 16u, (uint64_t)rad2);
                m_st32(m, sp_rad2 + 24u, (uint32_t)cnt2);

                m_st64(m, sp_lctx + 0u,  (uint64_t)l_f0);
                m_st64(m, sp_lctx + 8u,  (uint64_t)l_skip);
                m_st64(m, sp_lctx + 16u, (uint64_t)l_val);
                m_st64(m, sp_lctx + 24u, (uint64_t)l_f3);
                m_st16(m, sp_lctx + 32u, l_base);

                c->x[0] = (uint64_t)collidable;
                c->x[1] = (uint64_t)sp_arr2;
                c->x[2] = (uint64_t)sp_rad2;
                c->x[3] = (uint64_t)inst;
                c->x[4] = (uint64_t)sp_lctx;
                t20_v_set_f32_zero_hi(c, 0u, dt);
                t20_call(c, 0x03134a10ull, 0x031280fcull);
                c->sp = saved_sp;
            }

            t20_lifo_free(c, fric2, f4_sz, 0x03127f4cull, 0x03127f8cull);
            t20_lifo_free(c, rad2,  f4_sz, 0x03127f94ull, 0x03127fd0ull);
        }

        t20_lifo_free(c, arr2, idx_alloc_sz, 0x031281bcull, 0x03128204ull);
    } else {
        // Non-layered single particle list: arr1
        if (num_parts >= 1) {
            if (ign_mask & 1u) {
                uint32_t pdata = m_ldp32(m, sd + 64u);
                for (int32_t i = 0; i < num_parts; i++) {
                    if (m_ldf32(m, pdata + ((uint32_t)i << 4) + 4u) != 0.0f) {
                        m_st16(m, arr1 + ((uint32_t)cnt1 << 1), (uint16_t)i);
                        cnt1++;
                    }
                }
            } else {
                uint32_t masks = m_ldp32(m, sd + 232u);
                for (int32_t i = 0; i < num_parts; i++) {
                    if ((m_ld32(m, masks + ((uint32_t)i << 2)) & bit_mask) != 0u) {
                        m_st16(m, arr1 + ((uint32_t)cnt1 << 1), (uint16_t)i);
                        cnt1++;
                    }
                }
            }
        }
    }

    if (cnt1 != 0) {
        int32_t  f4_sz = (int32_t)((((uint32_t)cnt1 << 2) + 127u) & 0xffffff80u);
        uint32_t rad1  = t20_lifo_alloc(c, f4_sz, 0x03126774ull, 0x031267bcull);
        uint32_t fric1 = t20_lifo_alloc(c, f4_sz, 0x0312683cull, 0x0312686cull);
        t20_fill_rad_fric(m, sd, arr1, cnt1, rad1, fric1);

        if (col_mode != 0u) {
            T20Capsule cap;
            t20_build_world_capsule(m, collidable, &cap);
            t20_collide_tri_edge_samples(
                m, inst, arr1, cnt1, &cap, (col_mode == 2u), 0,
                collidable, 0u, 0u, 0u);
        } else {
            uint64_t saved_sp = c->sp;
            uint32_t sp_frame = (uint32_t)(saved_sp - 128ull);
            c->sp = (uint64_t)sp_frame;
            uint32_t sp_arr1  = sp_frame + 0u;
            uint32_t sp_rad1  = sp_frame + 32u;
            uint32_t sp_fric1 = sp_frame + 64u;

            m_st64(m, sp_arr1 + 0u,  (uint64_t)arr1);
            m_st32(m, sp_arr1 + 8u,  (uint32_t)cnt1);
            m_st32(m, sp_arr1 + 12u, (uint32_t)num_parts | 0x80000000u);
            m_st64(m, sp_arr1 + 16u, (uint64_t)arr1);
            m_st32(m, sp_arr1 + 24u, (uint32_t)num_parts);

            m_st64(m, sp_rad1 + 0u,  (uint64_t)rad1);
            m_st32(m, sp_rad1 + 8u,  (uint32_t)cnt1);
            m_st32(m, sp_rad1 + 12u, (uint32_t)cnt1 | 0x80000000u);
            m_st64(m, sp_rad1 + 16u, (uint64_t)rad1);
            m_st32(m, sp_rad1 + 24u, (uint32_t)cnt1);

            m_st64(m, sp_fric1 + 0u,  (uint64_t)fric1);
            m_st32(m, sp_fric1 + 8u,  (uint32_t)cnt1);
            m_st32(m, sp_fric1 + 12u, (uint32_t)cnt1 | 0x80000000u);
            m_st64(m, sp_fric1 + 16u, (uint64_t)fric1);
            m_st32(m, sp_fric1 + 24u, (uint32_t)cnt1);

            c->x[0] = (uint64_t)collidable;
            c->x[1] = (uint64_t)sp_arr1;
            c->x[2] = (uint64_t)sp_rad1;
            c->x[3] = (uint64_t)sp_fric1;
            c->x[4] = (uint64_t)inst;
            t20_v_set_f32_zero_hi(c, 0u, dt);
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(CLOTH_CHAIN_TEST)
            hle_game_03139f40(c);
#else
            t20_call(c, 0x03139f40ull, 0x031274b4ull);
#endif
            c->sp = saved_sp;
        }

        t20_lifo_free(c, fric1, f4_sz, 0x03127124ull, 0x03127158ull);
        t20_lifo_free(c, rad1,  f4_sz, 0x03127160ull, 0x03127554ull);
    }

    t20_lifo_free(c, arr1, idx_alloc_sz, 0x03128220ull, 0x03128268ull);
}

ACNH_HOT void hle_game_03126500(Cpu *c) {
    hle_game_03126500_nb(c, NULL);
}

// ============================================================================
// 5b. 0x030a94a0: hclLocalRangeConstraintSet::solve (530 insns + 8 inlined normal
//                 helpers 0x030a9d20..0x030ac4a0, native-buffer fast path, 0-ULP!)
// ============================================================================

ACNH_ALWAYS_INLINE T20Vec4 t20_lr_xform_pt(
    T20Vec4 c0, T20Vec4 c1, T20Vec4 c2, T20Vec4 c3, T20Vec4 r)
{
    // Exact order from 0x030a95c4..0x030a95f4: ((c3 + c0*r.x) + c1*r.y) + c2*r.z
    T20Vec4 o;
    o.x = (((c3.x + (c0.x * r.x)) + (c1.x * r.y)) + (c2.x * r.z));
    o.y = (((c3.y + (c0.y * r.x)) + (c1.y * r.y)) + (c2.y * r.z));
    o.z = (((c3.z + (c0.z * r.x)) + (c1.z * r.y)) + (c2.z * r.z));
    o.w = (((c3.w + (c0.w * r.x)) + (c1.w * r.y)) + (c2.w * r.z));
    return o;
}

ACNH_ALWAYS_INLINE T20Vec4 t20_lr_xform_dir(
    T20Vec4 c0, T20Vec4 c1, T20Vec4 c2, T20Vec4 rn)
{
    // Exact order from 0x030a9dd0..0x030a9de8: ((c0*rn.x) + (c1*rn.y)) + (c2*rn.z)
    T20Vec4 o;
    o.x = (((c0.x * rn.x) + (c1.x * rn.y)) + (c2.x * rn.z));
    o.y = (((c0.y * rn.x) + (c1.y * rn.y)) + (c2.y * rn.z));
    o.z = (((c0.z * rn.x) + (c1.z * rn.y)) + (c2.z * rn.z));
    o.w = (((c0.w * rn.x) + (c1.w * rn.y)) + (c2.w * rn.z));
    return o;
}

ACNH_HOT void hle_game_030a94a0_nb(Cpu *c, ClothNativeBuf *nb) {
    float stiffness_scale = t20_v_get_f32(c, 0u);
    if (stiffness_scale <= 0.0f) {
        return;
    }

    uint8_t *m          = c->mem;
    uint32_t self       = (uint32_t)c->x[0];
    uint32_t sim_data   = (uint32_t)c->x[1];
    uint32_t upd_prev   = (uint32_t)c->x[2] & 1u;

    uint32_t pos_base   = m_ldp32(m, sim_data + 0x20u);
    uint32_t prev_base  = m_ldp32(m, sim_data + 0x30u);
    uint32_t cloth_inst = m_ldp32(m, sim_data + 0x270u);
    uint32_t bufs       = m_ldp32(m, cloth_inst + 0x20u);
    int32_t  ref_idx    = (int32_t)m_ld32(m, self + 0x48u);
    uint32_t ref_obj    = m_ldp32(m, bufs + (uint32_t)(ref_idx << 3));
    int32_t  buf_idx    = (int32_t)m_ld32(m, ref_obj + 0x110u);
    uint32_t ref_buf    = m_ldp32(m, bufs + (uint32_t)(buf_idx << 3));

    uint32_t ms_key_va  = m_ldp32(m, 0x0432a848u);
    uint64_t ms         = t20_tls_get(c, m_ld16(m, ms_key_va), 0x030a94fcull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t20_monitor_begin(c, ms, 0x03973b35ull, 0x030a9514ull); // "TtLocal Range Constraints"
    }

    uint8_t  apply_norm = m_ld8(m, self + 0x54u);
    uint32_t norm_arr   = m_ldp32(m, ref_buf + 0x40u);
    int      do_normal  = (apply_norm != 0u && norm_arr != 0u);
    uint32_t shape_mode = do_normal ? m_ld32(m, self + 0x50u) : 0u;

    if (!do_normal || shape_mode == 0u || shape_mode == 1u) {
        int32_t  count      = (int32_t)m_ld32(m, self + 0x30u);
        uint32_t ent_arr    = 0u;
        uint32_t ent_stride = 0x10u;
        int      per_stiff  = 0;
        if (count != 0) {
            ent_arr = m_ldp32(m, self + 0x28u);
        } else {
            count = (int32_t)m_ld32(m, self + 0x40u);
            if (count != 0) {
                ent_arr    = m_ldp32(m, self + 0x38u);
                ent_stride = 0x14u;
                per_stiff  = 1;
            }
        }

        if (count > 0) {
            float    base_stiff  = m_ldf32(m, self + 0x4cu) * stiffness_scale;
            float    eps         = t20_u32_to_f32(0x34000000u); // [0x043275e0]+0x260
            uint32_t rpos_arr    = m_ldp32(m, ref_buf + 0x18u);
            uint32_t rpos_stride = (uint32_t)m_ld8(m, ref_buf + 0x24u);
            uint32_t rnorm_str   = (uint32_t)m_ld8(m, ref_buf + 0x4cu);
            T20Vec4  col0        = m_ldv4(m, ref_buf + 0x90u);
            T20Vec4  col1        = m_ldv4(m, ref_buf + 0xa0u);
            T20Vec4  col2        = m_ldv4(m, ref_buf + 0xb0u);
            T20Vec4  col3        = m_ldv4(m, ref_buf + 0xc0u);

            int use_nb = cloth_nbuf_matches(m, nb, sim_data);
            if (use_nb) {
                cloth_nbuf_ensure_valid(m, nb);
            }
            T20Vec4 *pos_nb  = use_nb ? nb->pos  : NULL;
            T20Vec4 *prev_nb = use_nb ? nb->prev : NULL;
            uint32_t n_nb    = use_nb ? nb->num_parts : 0u;

            uint32_t ent = ent_arr;
            for (int32_t i = 0; i < count; i++, ent += ent_stride) {
                uint32_t p_idx = (uint32_t)m_ld16(m, ent + 0x00u);
                uint32_t r_idx = (uint32_t)m_ld16(m, ent + 0x02u);
                float    max_d = m_ldf32(m, ent + 0x04u);
                float    eff_s = per_stiff ? (base_stiff * m_ldf32(m, ent + 0x10u)) : base_stiff;

                T20Vec4 r_raw  = m_ldv4(m, rpos_arr + rpos_stride * r_idx);
                T20Vec4 ref_p  = t20_lr_xform_pt(col0, col1, col2, col3, r_raw);

                int in_nb = (use_nb && p_idx < n_nb);
                T20Vec4 p = in_nb ? pos_nb[p_idx] : m_ldv4(m, pos_base + (p_idx << 4));
                T20Vec4 new_p;

                if (!do_normal) {
                    T20Vec4 diff = {
                        eps + (p.x - ref_p.x), eps + (p.y - ref_p.y),
                        eps + (p.z - ref_p.z), eps + (p.w - ref_p.w)
                    };
                    float d2    = ((diff.x * diff.x) + (diff.y * diff.y)) + (diff.z * diff.z);
                    float invd  = t20_arm_rsqrt1_safe(d2);
                    float dist  = d2 * invd;
                    float delta = t20_fmin(eff_s * (max_d - dist), 0.0f);
                    new_p.x = p.x + (delta * (diff.x * invd));
                    new_p.y = p.y + (delta * (diff.y * invd));
                    new_p.z = p.z + (delta * (diff.z * invd));
                    new_p.w = p.w + (delta * (diff.w * invd));
                } else if (shape_mode == 0u) {
                    float   max_n  = m_ldf32(m, ent + 0x08u);
                    float   min_n  = m_ldf32(m, ent + 0x0cu);
                    T20Vec4 rn_raw = m_ldv4(m, norm_arr + rnorm_str * r_idx);
                    T20Vec4 ref_n  = t20_lr_xform_dir(col0, col1, col2, rn_raw);

                    T20Vec4 diff = {
                        (p.x - ref_p.x) + eps, (p.y - ref_p.y) + eps,
                        (p.z - ref_p.z) + eps, (p.w - ref_p.w) + eps
                    };
                    float d2    = ((diff.x * diff.x) + (diff.y * diff.y)) + (diff.z * diff.z);
                    float invd  = t20_arm_rsqrt1_safe(d2);
                    float dist  = d2 * invd;
                    T20Vec4 dir = { diff.x * invd, diff.y * invd, diff.z * invd, diff.w * invd };
                    float c_sph = t20_fmin(eff_s * (max_d - dist), 0.0f);
                    float ndist = c_sph + dist;
                    float ndot  = ((ref_n.x * dir.x) + (ref_n.y * dir.y)) + (ref_n.z * dir.z);
                    float proj  = ndist * ndot;
                    float c_min = t20_fmin(proj - min_n, 0.0f);
                    float c_max = t20_fmin(max_n - proj, 0.0f);

                    new_p.x = (ref_n.x * c_max) + ((p.x + (c_sph * dir.x)) - (ref_n.x * c_min));
                    new_p.y = (ref_n.y * c_max) + ((p.y + (c_sph * dir.y)) - (ref_n.y * c_min));
                    new_p.z = (ref_n.z * c_max) + ((p.z + (c_sph * dir.z)) - (ref_n.z * c_min));
                    new_p.w = (ref_n.w * c_max) + ((p.w + (c_sph * dir.w)) - (ref_n.w * c_min));
                } else {
                    float   max_n  = m_ldf32(m, ent + 0x08u);
                    float   min_n  = m_ldf32(m, ent + 0x0cu);
                    T20Vec4 rn_raw = m_ldv4(m, norm_arr + rnorm_str * r_idx);
                    T20Vec4 ref_n  = t20_lr_xform_dir(col0, col1, col2, rn_raw);

                    T20Vec4 rel  = { p.x - ref_p.x, p.y - ref_p.y, p.z - ref_p.z, p.w - ref_p.w };
                    float   ndot = ((ref_n.x * rel.x) + (ref_n.y * rel.y)) + (ref_n.z * rel.z);
                    float   c_min = t20_fmin(eff_s * (ndot - min_n), 0.0f);
                    float   c_max = t20_fmin(eff_s * (max_n - ndot), 0.0f);

                    T20Vec4 tang = {
                        eps + (p.x - (ref_p.x + (ref_n.x * ndot))),
                        eps + (p.y - (ref_p.y + (ref_n.y * ndot))),
                        eps + (p.z - (ref_p.z + (ref_n.z * ndot))),
                        eps + (p.w - (ref_p.w + (ref_n.w * ndot)))
                    };
                    float   t2     = ((tang.x * tang.x) + (tang.y * tang.y)) + (tang.z * tang.z);
                    float   invt   = t20_arm_rsqrt1_safe(t2);
                    float   tdist  = t2 * invt;
                    float   c_tang = t20_fmin(eff_s * (max_d - tdist), 0.0f);

                    new_p.x = (ref_n.x * c_max) + ((p.x + (c_tang * (tang.x * invt))) - (ref_n.x * c_min));
                    new_p.y = (ref_n.y * c_max) + ((p.y + (c_tang * (tang.y * invt))) - (ref_n.y * c_min));
                    new_p.z = (ref_n.z * c_max) + ((p.z + (c_tang * (tang.z * invt))) - (ref_n.z * c_min));
                    new_p.w = (ref_n.w * c_max) + ((p.w + (c_tang * (tang.w * invt))) - (ref_n.w * c_min));
                }

                if (in_nb) {
                    pos_nb[p_idx] = new_p;
                    if (upd_prev) {
                        T20Vec4 prev = prev_nb[p_idx];
                        T20Vec4 new_prev = {
                            new_p.x - (p.x - prev.x), new_p.y - (p.y - prev.y),
                            new_p.z - (p.z - prev.z), new_p.w - (p.w - prev.w)
                        };
                        prev_nb[p_idx] = new_prev;
                    }
                } else {
                    uint32_t poff = p_idx << 4;
                    m_stv4(m, pos_base + poff, new_p);
                    if (upd_prev) {
                        T20Vec4 prev = m_ldv4(m, prev_base + poff);
                        T20Vec4 new_prev = {
                            new_p.x - (p.x - prev.x), new_p.y - (p.y - prev.y),
                            new_p.z - (p.z - prev.z), new_p.w - (p.w - prev.w)
                        };
                        m_stv4(m, prev_base + poff, new_prev);
                    }
                }
            }

            if (use_nb) {
                nb->pos_dirty = 1u;
                if (upd_prev) nb->prev_dirty = 1u;
            }
        }
    }

    if (__builtin_expect(ms != 0ull, 0)) {
        t20_monitor_end(c, ms, 0x0396dc87ull, 0x030a9d08ull); // "Et"
    }
}

ACNH_HOT void hle_game_030a94a0(Cpu *c) {
    hle_game_030a94a0_nb(c, NULL);
}

// ============================================================================
// 5c. 0x03125c50: hclSimulateOperator::collideCollidables (197 insns)
//     Direct-C bridge from 0x03126070 -> 0x03126500_nb (zero rt_dispatch / zero flush!)
// ============================================================================

ACNH_HOT void hle_game_03125c50_nb(Cpu *c, ClothNativeBuf *nb) {
    uint8_t *m        = c->mem;
    uint32_t sim_data = (uint32_t)c->x[0];
    uint32_t flag1    = (uint32_t)c->x[1];
    uint32_t flag2    = (uint32_t)c->x[2];
    uint32_t flag3    = (uint32_t)c->x[3];
    float    dt       = t20_v_get_f32(c, 0u);

    uint32_t ms_key_va = m_ldp32(m, 0x0432a848u);
    uint64_t ms        = t20_tls_get(c, m_ld16(m, ms_key_va), 0x03125c98ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t20_monitor_begin(c, ms, 0x0399b681ull, 0x03125ca8ull);
    }

    int32_t num_cols = (int32_t)m_ld32(m, sim_data + 0x188u);
    if (num_cols >= 1) {
        uint32_t w_sp4      = ((flag2 ^ 1u) & flag1) & 1u;
        uint32_t setup      = m_ldp32(m, sim_data + 0x18u);
        int64_t  per_inst_n = (int64_t)(int32_t)m_ld32(m, setup + 0xd8u);

        for (int32_t ci = 0; ci < num_cols; ci++) {
            uint32_t col = m_ldp32(m, sim_data + 0x190u) + (uint32_t)(ci * 0xa0);
            if (m_ld8(m, col + 0x9fu) == 0u) {
                num_cols = (int32_t)m_ld32(m, sim_data + 0x188u);
                continue;
            }
            uint8_t  is_layered = m_ld8(m, col + 0x9du);
            uint32_t sel        = (is_layered == 0u) ? flag2 : flag1;
            if ((sel & 1u) == 0u) {
                num_cols = (int32_t)m_ld32(m, sim_data + 0x188u);
                continue;
            }

            uint32_t col_mode = 0u;
            if ((flag3 & 1u) != 0u) {
                uint32_t sh    = m_ldp32(m, col + 0x88u);
                uint32_t stype = m_ld32(m, sh + 0x18u);
                if (stype == 10u) {
                    if ((m_ld8(m, sim_data + 0x26cu) & 4u) == 0u) {
                        num_cols = (int32_t)m_ld32(m, sim_data + 0x188u);
                        continue;
                    }
                    col_mode = 2u;
                } else {
                    if (m_ld8(m, col + 0x9eu) == 0u) {
                        num_cols = (int32_t)m_ld32(m, sim_data + 0x188u);
                        continue;
                    }
                    uint32_t flags26c = m_ld32(m, sim_data + 0x26cu);
                    if ((int64_t)ci < per_inst_n) {
                        if ((flags26c & 1u) == 0u) {
                            num_cols = (int32_t)m_ld32(m, sim_data + 0x188u);
                            continue;
                        }
                    } else {
                        if ((flags26c & 2u) == 0u) {
                            num_cols = (int32_t)m_ld32(m, sim_data + 0x188u);
                            continue;
                        }
                    }
                    col_mode = 1u;
                }
            }

            uint64_t ms_c = t20_tls_get(c, m_ld16(m, ms_key_va), 0x03125f10ull);
            if (__builtin_expect(ms_c != 0ull, 0)) {
                uint32_t ms32 = (uint32_t)ms_c;
                if (m_ld64(m, ms32 + 0x08u) < m_ld64(m, ms32 + 0x18u)) {
                    uint64_t saved_sp = c->sp;
                    uint32_t sp_str   = (uint32_t)(saved_sp - 0x20ull);
                    c->sp = (uint64_t)sp_str;
                    if (m_ld64(m, col + 0x90u) < 2ull) {
                        c->x[0] = (uint64_t)sp_str;
                        c->x[1] = 0x0399b697ull;
                        c->x[2] = 0xffffffffull;
                        t20_call(c, 0x02f86640ull, 0x03125f4cull);
                    } else {
                        c->x[0] = (uint64_t)sp_str;
                        c->x[1] = (uint64_t)(col + 0x90u);
                        t20_call(c, 0x02f866b0ull, 0x03125f84ull);
                    }
                    c->x[0] = ms_c;
                    c->x[1] = m_ld64(m, sp_str) & ~1ull;
                    c->x[2] = 0x0394f8a5ull;
                    t20_call(c, 0x02fb7e40ull, 0x03125f9cull);
                    c->x[0] = (uint64_t)sp_str;
                    t20_call(c, 0x02f86770ull, 0x03125fa4ull);
                    c->sp = saved_sp;
                }
            }

            uint32_t sh    = m_ldp32(m, col + 0x88u);
            uint32_t stype = m_ld32(m, sh + 0x18u);
            uint32_t w1    = ((int64_t)ci >= per_inst_n) ? 1u : 0u;
            uint32_t w3    = (m_ld8(m, col + 0x9du) != 0u) ? 1u : 0u;

            if (stype == 2u) {
                c->x[0] = (uint64_t)(uint32_t)ci;
                c->x[1] = (uint64_t)w1;
                c->x[2] = (uint64_t)sim_data;
                c->x[3] = (uint64_t)w3;
                c->x[4] = (uint64_t)w_sp4;
                c->x[5] = (uint64_t)col_mode;
                t20_v_set_f32_zero_hi(c, 0u, dt);
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(CLOTH_CHAIN_TEST)
                hle_game_03126500_nb(c, nb);
#else
                t20_call(c, 0x03126500ull, 0x03125d58ull);
#endif
            } else {
                uint64_t target = 0ull;
                uint64_t ret_lr = 0ull;
                switch (stype) {
                    case 0u:  target = 0x0312f6a0ull; ret_lr = 0x03126000ull; break;
                    case 1u:  target = 0x0312dc90ull; ret_lr = 0x03125d14ull; break;
                    case 3u:  target = 0x031282f0ull; ret_lr = 0x03125d9cull; break;
                    case 5u:  target = 0x0312a120ull; ret_lr = 0x03125de0ull; break;
                    case 9u:  target = 0x0312bf40ull; ret_lr = 0x03125e24ull; break;
                    case 10u: target = 0x031312a0ull; ret_lr = 0x03125e60ull; w1 = 0u; break;
                    case 11u: target = 0x03132cc0ull; ret_lr = 0x03125ea4ull; break;
                    default:  break;
                }
                if (target != 0ull) {
                    if (nb != NULL) {
                        cloth_nbuf_flush(m, nb);
                        nb->valid = 0u;
                    }
                    c->x[0] = (uint64_t)(uint32_t)ci;
                    c->x[1] = (uint64_t)w1;
                    c->x[2] = (uint64_t)sim_data;
                    c->x[3] = (uint64_t)w3;
                    c->x[4] = (uint64_t)w_sp4;
                    c->x[5] = (uint64_t)col_mode;
                    t20_v_set_f32_zero_hi(c, 0u, dt);
                    t20_call(c, target, ret_lr);
                }
            }

            uint64_t ms_ce = t20_tls_get(c, m_ld16(m, ms_key_va), 0x03126008ull);
            if (__builtin_expect(ms_ce != 0ull, 0)) {
                t20_monitor_end(c, ms_ce, 0x0396dc87ull, 0x03126018ull);
            }
            num_cols = (int32_t)m_ld32(m, sim_data + 0x188u);
        }
    }

    uint64_t ms_end = t20_tls_get(c, m_ld16(m, ms_key_va), 0x03126034ull);
    if (__builtin_expect(ms_end != 0ull, 0)) {
        t20_monitor_end(c, ms_end, 0x0396dc87ull, 0x03126044ull);
    }
}

ACNH_HOT void hle_game_03125c50(Cpu *c) {
    hle_game_03125c50_nb(c, NULL);
}

// ============================================================================
// 5d. 0x03126070: hclSimulateOperator::collide (245 insns)
//     Direct-C bridge from 0x03124910_nb -> 0x03125c50_nb (zero rt_dispatch / zero flush!)
// ============================================================================

static inline void t20_call_03125c50(
    Cpu *c, uint32_t sim_data, uint32_t f1, uint32_t f2, uint32_t f3, float dt,
    uint64_t ret_lr, ClothNativeBuf *nb)
{
    c->x[0] = (uint64_t)sim_data;
    c->x[1] = (uint64_t)f1;
    c->x[2] = (uint64_t)f2;
    c->x[3] = (uint64_t)f3;
    t20_v_set_f32_zero_hi(c, 0u, dt);
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(CLOTH_CHAIN_TEST)
    (void)ret_lr;
    hle_game_03125c50_nb(c, nb);
#else
    (void)nb;
    t20_call(c, 0x03125c50ull, ret_lr);
#endif
}

ACNH_HOT void hle_game_03126070_nb(Cpu *c, ClothNativeBuf *nb) {
    uint8_t *m        = c->mem;
    uint32_t op       = (uint32_t)c->x[0];
    uint32_t ctx      = (uint32_t)c->x[1];
    uint32_t sim_data = (uint32_t)c->x[2];
    float    dt       = t20_v_get_f32(c, 0u);

    uint32_t ms_key_va = m_ldp32(m, 0x0432a848u);
    uint64_t ms        = t20_tls_get(c, m_ld16(m, ms_key_va), 0x031260b0ull);
    uint32_t dbg_flag  = 0u;
    {
        uint64_t world = m_ld64(m, ctx + 0x08u);
#ifndef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect(m_ld32(m, (uint32_t)world + 0x50u + 0x20u + 0x08u) != 0u, 0)) {
            c->x[0] = world + 0x50ull;
            c->x[1] = ms;
            c->x[2] = 2ull;
            t20_call(c, 0x030966a0ull, 0x031260c4ull);
            dbg_flag = (uint32_t)c->x[0];
        }
#else
        c->x[0] = world + 0x50ull;
        c->x[1] = ms;
        c->x[2] = 2ull;
        t20_call(c, 0x030966a0ull, 0x031260c4ull);
        dbg_flag = (uint32_t)c->x[0];
#endif
    }

    ms = t20_tls_get(c, m_ld16(m, ms_key_va), 0x031260d0ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t20_monitor_begin(c, ms, 0x039b9be9ull, 0x031260e0ull);
    }

    uint32_t layered_cnt = 0u;
    if (m_ld8(m, sim_data + 0x269u) != 0u) {
        int32_t num_cols = (int32_t)m_ld32(m, sim_data + 0x188u);
        if (num_cols >= 1) {
            uint32_t cols = m_ldp32(m, sim_data + 0x190u);
            for (int32_t i = 0; i < num_cols; i++) {
                if (m_ld8(m, cols + (uint32_t)(i * 0xa0) + 0x9du) != 0u) {
                    layered_cnt++;
                }
            }
        }
    }

    if (layered_cnt <= 1u) {
        // Unlayered fast path (99% of ACNH cloth!)
        t20_call_03125c50(c, sim_data, 1u, 1u, 0u, dt, 0x0312641cull, nb);
        if (m_ld32(m, sim_data + 0x26cu) != 0u) {
            if (nb != NULL) {
                cloth_nbuf_flush(m, nb);
                nb->valid = 0u;
            }
            c->x[0] = (uint64_t)op;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)sim_data;
            c->x[3] = 1ull;
            c->x[4] = 1ull;
            c->x[5] = 1ull;
            t20_v_set_f32_zero_hi(c, 0u, dt);
            t20_call(c, 0x03125b10ull, 0x03126444ull);
        }
    } else {
        // Multi-layered collision resolution path (0x03126170..0x03126404)
        ms = t20_tls_get(c, m_ld16(m, ms_key_va), 0x03126178ull);
        if (__builtin_expect(ms != 0ull, 0)) {
            t20_monitor_begin(c, ms, 0x03932d60ull, 0x03126188ull);
        }

        uint32_t sd    = m_ldp32(m, sim_data + 0x18u);
        uint32_t lo_p  = (uint32_t)m_ld16(m, sd + 0x1a8u);
        uint32_t hi_p  = (uint32_t)m_ld16(m, sd + 0x1aau);
        uint32_t span  = ((hi_p + 1u) - lo_p) & 0xffffu;
        uint32_t w25   = span + 15u;
        uint32_t w23   = w25 & 0x1fff0u;
        if (w23 != 0u) {
            memset(m + m_ldp32(m, sim_data + 0x220u), 0, (size_t)w23);
            memset(m + m_ldp32(m, sim_data + 0x228u), 0, (size_t)w23);
        }
        uint32_t fill_u32 = (w25 >> 2) & 0x7ffcu;
        if (fill_u32 != 0u) {
            memset(m + m_ldp32(m, sim_data + 0x230u), 0xff, (size_t)(fill_u32 << 2));
        }

        ms = t20_tls_get(c, m_ld16(m, ms_key_va), 0x031261e8ull);
        if (__builtin_expect(ms != 0ull, 0)) {
            t20_monitor_end(c, ms, 0x0396dc87ull, 0x031261f8ull);
        }

        ms = t20_tls_get(c, m_ld16(m, ms_key_va), 0x03126200ull);
        if (__builtin_expect(ms != 0ull, 0)) {
            t20_monitor_begin(c, ms, 0x0399b65eull, 0x03126210ull);
        }

        t20_call_03125c50(c, sim_data, 1u, 0u, 0u, dt, 0x03126228ull, nb);

        ms = t20_tls_get(c, m_ld16(m, ms_key_va), 0x03126230ull);
        if (__builtin_expect(ms != 0ull, 0)) {
            t20_monitor_end(c, ms, 0x0396dc87ull, 0x03126240ull);
        }

        ms = t20_tls_get(c, m_ld16(m, ms_key_va), 0x03126248ull);
        if (__builtin_expect(ms != 0ull, 0)) {
            t20_monitor_begin(c, ms, 0x0397f7a9ull, 0x03126258ull);
        }

        // Apply recorded layered contacts (0x03126258..0x03126330)
        sd   = m_ldp32(m, sim_data + 0x18u);
        lo_p = (uint32_t)m_ld16(m, sd + 0x1a8u);
        hi_p = (uint32_t)m_ld16(m, sd + 0x1aau);
        if (lo_p <= hi_p) {
            if (nb != NULL) {
                cloth_nbuf_flush(m, nb);
                nb->valid = 0u;
            }
            uint32_t cur_p = lo_p;
            do {
                uint32_t rel = (cur_p - lo_p) & 0xffffu;
                uint32_t hit_arr = m_ldp32(m, sim_data + 0x220u);
                if (m_ld8(m, hit_arr + rel) != 0u) {
                    uint32_t p_u16     = cur_p & 0xffffu;
                    uint32_t poff      = p_u16 << 4;
                    uint32_t pdata_ent = m_ldp32(m, sd + 0x40u) + poff;
                    uint32_t rec       = m_ldp32(m, sim_data + 0x210u) + rel * 0x30u;
                    uint32_t pos_arr   = m_ldp32(m, sim_data + 0x20u);
                    uint32_t prev_arr  = m_ldp32(m, sim_data + 0x30u);

                    float   prad = m_ldf32(m, pdata_ent + 0x08u);
                    float   fric = m_ldf32(m, pdata_ent + 0x0cu);
                    T20Vec4 p    = m_ldv4(m, pos_arr + poff);
                    T20Vec4 prev = m_ldv4(m, prev_arr + poff);
                    T20Vec4 c_pt = m_ldv4(m, rec + 0x00u);
                    T20Vec4 c_n  = m_ldv4(m, rec + 0x10u);
                    T20Vec4 c_v  = m_ldv4(m, rec + 0x20u);

                    float dx = p.x - c_pt.x, dy = p.y - c_pt.y, dz = p.z - c_pt.z;
                    float dn = ((dx * c_n.x) + (dy * c_n.y)) + (dz * c_n.z);
                    float push = prad - dn;

                    T20Vec4 np = {
                        p.x + (c_n.x * push), p.y + (c_n.y * push),
                        p.z + (c_n.z * push), p.w + (c_n.w * push)
                    };
                    T20Vec4 rdisp = {
                        (np.x - prev.x) - (dt * c_v.x),
                        (np.y - prev.y) - (dt * c_v.y),
                        (np.z - prev.z) - (dt * c_v.z),
                        (np.w - prev.w) - (dt * c_v.w)
                    };
                    float vn = ((c_n.x * rdisp.x) + (c_n.y * rdisp.y)) + (c_n.z * rdisp.z);
                    T20Vec4 new_prev = {
                        prev.x + ((rdisp.x - (c_n.x * vn)) * fric),
                        prev.y + ((rdisp.y - (c_n.y * vn)) * fric),
                        prev.z + ((rdisp.z - (c_n.z * vn)) * fric),
                        prev.w + ((rdisp.w - (c_n.w * vn)) * fric)
                    };
                    m_stv4(m, pos_arr + poff, np);
                    m_stv4(m, prev_arr + poff, new_prev);
                }
                cur_p = (cur_p + 1u) & 0xffffu;
            } while (cur_p <= hi_p && cur_p != 0u);
        }

        ms = t20_tls_get(c, m_ld16(m, ms_key_va), 0x0312633cull);
        if (__builtin_expect(ms != 0ull, 0)) {
            t20_monitor_end(c, ms, 0x0396dc87ull, 0x0312634cull);
        }

        if (m_ld32(m, sim_data + 0x26cu) != 0u) {
            if (nb != NULL) {
                cloth_nbuf_flush(m, nb);
                nb->valid = 0u;
            }
            c->x[0] = (uint64_t)op;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)sim_data;
            c->x[3] = 1ull;
            c->x[4] = 0ull;
            c->x[5] = 1ull;
            t20_v_set_f32_zero_hi(c, 0u, dt);
            t20_call(c, 0x03125b10ull, 0x03126378ull);
        }

        t20_call_03125c50(c, sim_data, 0u, 1u, 0u, dt, 0x03126390ull, nb);

        if (m_ld32(m, sim_data + 0x26cu) != 0u) {
            if (nb != NULL) {
                cloth_nbuf_flush(m, nb);
                nb->valid = 0u;
            }
            c->x[0] = (uint64_t)op;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)sim_data;
            c->x[3] = 0ull;
            c->x[4] = 1ull;
            c->x[5] = 0ull;
            t20_v_set_f32_zero_hi(c, 0u, dt);
            t20_call(c, 0x03125b10ull, 0x031263b8ull);
        }

        // Post-collision constraint loop
        sd = m_ldp32(m, sim_data + 0x18u);
        int32_t post_n = (int32_t)m_ld32(m, sd + 0xa0u);
        for (int32_t i = 0; i < post_n; i++) {
            uint32_t arr      = m_ldp32(m, sd + 0x98u);
            uint32_t cs       = m_ldp32(m, arr + ((uint32_t)i << 3));
            uint32_t vtbl     = m_ldp32(m, cs);
            uint64_t solve_fn = m_ld64(m, vtbl + 0x38u);
            t20_v_set_f32_zero_hi(c, 0u, 1.0f);
            t20_exec_constraint_solve(c, solve_fn, cs, sim_data, 0u, 0x031263f0ull, nb);
            sd     = m_ldp32(m, sim_data + 0x18u);
            post_n = (int32_t)m_ld32(m, sd + 0xa0u);
        }
    }

    // Optional debug AABB dump
    if (__builtin_expect((dbg_flag & 1u) != 0u, 0)) {
        if (nb != NULL) {
            cloth_nbuf_flush(m, nb);
        }
        c->x[0] = (uint64_t)(sim_data + 0x80u);
        t20_call(c, 0x0301ba40ull, 0x03126488ull);
        if ((c->x[0] & 1ull) == 0ull) {
            c->x[0] = (uint64_t)sim_data;
            t20_call(c, 0x03084330ull, 0x03126494ull);
        }
        ms = t20_tls_get(c, m_ld16(m, ms_key_va), 0x0312649cull);
        if (ms != 0ull) {
            uint64_t saved_sp = c->sp;
            uint32_t sp_out   = (uint32_t)(saved_sp - 0x20ull);
            c->sp = (uint64_t)sp_out;
            m_st64(m, sp_out, 0ull);
            c->x[0] = ms;
            c->x[1] = 0x0395f146ull;
            c->x[2] = (uint64_t)sp_out;
            c->x[3] = m_ld64(m, 0x04328fa8u);
            c->x[4] = 0x18ull;
            c->x[5] = 4ull;
            t20_call(c, 0x02fb80c0ull, 0x031264c4ull);
            uint64_t out_ptr = m_ld64(m, sp_out);
            if (out_ptr != 0ull) {
                uint32_t o32 = (uint32_t)out_ptr;
                memcpy(m + o32,         m + sim_data + 0x80u, 12u);
                memcpy(m + o32 + 0x0cu, m + sim_data + 0x90u, 12u);
            }
            c->sp = saved_sp;
        }
    }

    uint64_t ms_end = t20_tls_get(c, m_ld16(m, ms_key_va), 0x03126450ull);
    if (__builtin_expect(ms_end != 0ull, 0)) {
        t20_monitor_end(c, ms_end, 0x0396dc87ull, 0x03126460ull);
    }
}

ACNH_HOT void hle_game_03126070(Cpu *c) {
    hle_game_03126070_nb(c, NULL);
}

// ============================================================================
// 7. 0x02f61700: PhiveCloth bone transform output / aim / blend / twist leaf (1,614 insns)
//    Declared before 0x02f5fa00 so 0x02f5fa00 can direct-call it on Wii U.
// ============================================================================

// Exact 3x4 * 3x4 matrix multiply using explicit fmaf() to match ARM64 fmul + 2x fmla + fadd.
static __attribute__((noinline)) void t20_mat34_mul_fmla(
    float out[12], const float a[12], const float b[12])
{
    for (int r = 0; r < 3; r++) {
        float a0 = a[r * 4 + 0];
        float a1 = a[r * 4 + 1];
        float a2 = a[r * 4 + 2];
        float a3 = a[r * 4 + 3];
        for (int col = 0; col < 4; col++) {
            float v = b[0 * 4 + col] * a0;
            v = fmaf(b[1 * 4 + col], a1, v);
            v = fmaf(b[2 * 4 + col], a2, v);
            float add = (col == 3) ? a3 : 0.0f;
            out[r * 4 + col] = add + v;
        }
    }
}

static inline int t20_is_nan_u32(uint32_t bits) {
    return (bits & 0x7fffffffu) > 0x7f800000u;
}

static inline void t20_norm3(Cpu *c, float *x, float *y, float *z, uint64_t ret_lr) {
    float s0 = (*x) * (*x);
    float s1 = (*y) * (*y);
    float s2 = (*z) * (*z);
    float l2 = (s0 + s1) + s2;
    float len = t20_arm_fsqrt_f32(c, l2, ret_lr);
    if (len > 0.0f) {
        float inv = 1.0f / len;
        *x = inv * (*x);
        *y = inv * (*y);
        *z = inv * (*z);
    }
}

static inline uint32_t t20_cloth_elem(const uint8_t *m, uint32_t self, int32_t idx) {
    uint32_t cnt = m_ld32(m, self + 16u);
    uint32_t arr = m_ldp32(m, self + 24u);
    return (cnt > (uint32_t)idx) ? (arr + (uint32_t)(idx * 72)) : arr;
}

ACNH_HOT void hle_game_02f61700(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t self    = (uint32_t)c->x[0];
    int32_t  c_idx   = (int32_t)c->x[1];
    uint32_t p_mat34 = (uint32_t)c->x[2];
    uint32_t ctx_x3  = (uint32_t)c->x[3];
    uint32_t err_buf = (uint32_t)c->x[4];
    uint32_t flag_w5 = (uint32_t)c->x[5];
    float    dt      = t20_v_get_f32(c, 0u);

    uint32_t x22 = m_ldp32(m, self + 80u);
    if (x22 == 0u) { c->x[0] = 0ull; return; }
    uint32_t x8_40 = m_ldp32(m, x22 + 40u);
    if (x8_40 == 0u) { c->x[0] = 0ull; return; }

    uint32_t elem = t20_cloth_elem(m, self, c_idx);
    uint32_t out_obj = m_ldp32(m, elem);
    if (out_obj == 0u) { c->x[0] = 0ull; return; }

    float blend;
    if (flag_w5 & 1u) {
        blend = 1.0f;
    } else {
        blend = m_ldf32(m, elem + 28u);
        if (blend == 0.0f) { c->x[0] = 1ull; return; }
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp_frame = (uint32_t)(saved_sp - 192ull);
    c->sp = (uint64_t)sp_frame;
    uint32_t sp_mat   = sp_frame + 0u;   // 48 bytes (mirrors [x29-208])
    uint32_t sp_tmp1  = sp_frame + 64u;  // 48 bytes (mirrors [sp+368])
    uint32_t sp_tmp2  = sp_frame + 128u; // 48 bytes (mirrors [sp+320])

    float off_x, off_y, off_z;
    if ((m_ld8(m, elem + 27u) & 0x10u) == 0u) {
        uint32_t zptr = m_ldp32(m, 0x042d06b0u);
        off_x = m_ldf32(m, zptr + 0u);
        off_y = m_ldf32(m, zptr + 4u);
        off_z = m_ldf32(m, zptr + 8u);
    } else {
        uint32_t obj = x8_40;
        int ok = 1;
        if (ctx_x3 != 0u) {
            uint32_t t = m_ldp32(m, ctx_x3 + 80u);
            if (t == 0u || (obj = m_ldp32(m, t + 40u)) == 0u) {
                ok = 0;
            }
        }
        if (ok) {
            uint32_t p0   = m_ldp32(m, obj + 56u);
            uint32_t p1   = m_ldp32(m, p0);
            uint32_t vobj = m_ldp32(m, p1);
            uint32_t vtbl = m_ldp32(m, vobj);
            uint64_t fn   = m_ld64(m, vtbl + 112u);
            c->x[0] = (uint64_t)vobj;
            c->x[1] = (uint64_t)sp_mat;
            c->x[2] = 0ull;
            t20_call(c, fn, 0x02f617f4ull);
            off_x = m_ldf32(m, sp_mat + 12u);
            off_y = m_ldf32(m, sp_mat + 28u);
            off_z = m_ldf32(m, sp_mat + 44u);
        } else {
            off_x = 0.0f;
            off_y = 0.0f;
            off_z = 0.0f;
        }
    }

    int32_t mesh_cnt = (int32_t)m_ld32(m, out_obj + 56u);
    if (mesh_cnt < 1) {
        c->sp = saved_sp;
        c->x[0] = 1ull;
        return;
    }

    // Persistent 3x3 inverse cache slots (matches stack slots [sp+0..28] & [sp+92] when det==0)
    float inv_m[9] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };

    for (int32_t mi = 0; mi < mesh_cnt; mi++) {
        uint32_t mesh = m_ldp32(m, m_ldp32(m, out_obj + 48u) + ((uint32_t)mi << 3));
        if (mesh == 0u) continue;
        int32_t bone_cnt = (int32_t)m_ld32(m, mesh + 32u);
        if (bone_cnt < 1) continue;

        for (int32_t bi = 0; bi < bone_cnt; bi++) {
            // 3-level sead::Buffer lookup for bone info x27
            uint32_t c_cnt = m_ld32(m, x22 + 8u);
            uint32_t c_arr = m_ldp32(m, x22 + 16u);
            uint32_t lvl1  = (c_cnt > (uint32_t)c_idx) ? (c_arr + ((uint32_t)c_idx << 4)) : c_arr;

            uint32_t m_cnt = m_ld32(m, lvl1);
            uint32_t m_arr = m_ldp32(m, lvl1 + 8u);
            uint32_t lvl2  = ((uint32_t)mi < m_cnt) ? (m_arr + ((uint32_t)mi << 4)) : m_arr;

            uint32_t b_cnt = m_ld32(m, lvl2);
            uint32_t b_arr = m_ldp32(m, lvl2 + 8u);
            uint32_t binfo = ((uint32_t)bi < b_cnt) ? (b_arr + (uint32_t)(bi * 168)) : b_arr;

            int16_t b0 = (int16_t)m_ld16(m, binfo + 112u);
            if (b0 == -1) continue;
            int16_t  b1     = (int16_t)m_ld16(m, binfo + 114u);
            uint32_t bflags = m_ld32(m, binfo + 132u);
            if (b1 == -1 || (bflags & 1u) == 0u) continue;

            uint32_t xf_va = m_ldp32(m, mesh + 24u) + ((uint32_t)bi << 6);
            uint32_t u_c0x = m_ld32(m, xf_va + 0u);
            uint32_t u_c0y = m_ld32(m, xf_va + 4u);
            uint32_t u_c0z = m_ld32(m, xf_va + 8u);
            uint32_t u_c1x = m_ld32(m, xf_va + 16u);
            uint32_t u_c1y = m_ld32(m, xf_va + 20u);
            uint32_t u_c1z = m_ld32(m, xf_va + 24u);
            uint32_t u_c2x = m_ld32(m, xf_va + 32u);
            uint32_t u_c2y = m_ld32(m, xf_va + 36u);
            uint32_t u_c2z = m_ld32(m, xf_va + 40u);
            uint32_t u_px  = m_ld32(m, xf_va + 48u);
            uint32_t u_py  = m_ld32(m, xf_va + 52u);
            uint32_t u_pz  = m_ld32(m, xf_va + 56u);

            uint32_t cur_elem = t20_cloth_elem(m, self, c_idx);
            if (m_ld8(m, cur_elem + 25u) & 0x20u) {
                c->sp = saved_sp;
                c->x[0] = 0ull;
                return;
            }

            // NaN check on all 12 floats
            if (t20_is_nan_u32(u_c0z) || t20_is_nan_u32(u_c0x) || t20_is_nan_u32(u_c0y) ||
                t20_is_nan_u32(u_c1x) || t20_is_nan_u32(u_c1y) || t20_is_nan_u32(u_c1z) ||
                t20_is_nan_u32(u_c2x) || t20_is_nan_u32(u_c2y) || t20_is_nan_u32(u_pz)  ||
                t20_is_nan_u32(u_py)  || t20_is_nan_u32(u_px)  || t20_is_nan_u32(u_c2z)) {
                if (err_buf != 0u) {
                    uint64_t cname = m_ld64(m, m_ldp32(m, out_obj + 24u) + 24u) & ~1ull;
                    c->x[0] = (uint64_t)x22;
                    c->x[1] = (uint64_t)(uint32_t)c_idx;
                    c->x[2] = (uint64_t)(uint32_t)mi;
                    c->x[3] = (uint64_t)(uint32_t)bi;
                    c->x[8] = (uint64_t)sp_mat;
                    t20_call(c, 0x02f64280ull, 0x02f62fb4ull);

                    uint32_t s_vtbl = m_ldp32(m, sp_mat);
                    uint64_t s_fn   = m_ld64(m, s_vtbl + 24u);
                    c->x[0] = (uint64_t)sp_mat;
                    t20_call(c, s_fn, 0x02f62fc4ull);

                    c->x[0] = (uint64_t)err_buf;
                    c->x[1] = 0x03953f25ull;
                    c->x[2] = cname;
                    c->x[3] = (uint64_t)(uint32_t)bi;
                    c->x[4] = m_ld64(m, sp_mat + 8u);
                    t20_call(c, 0x02990820ull, 0x02f62fe0ull);
                }
                uint32_t ee = t20_cloth_elem(m, self, c_idx);
                m_st32(m, ee + 24u, m_ld32(m, ee + 24u) | 0x2000u);
                c->sp = saved_sp;
                c->x[0] = 0ull;
                return;
            }

            float c0x = t20_u32_to_f32(u_c0x), c0y = t20_u32_to_f32(u_c0y), c0z = t20_u32_to_f32(u_c0z);
            float c1x = t20_u32_to_f32(u_c1x), c1y = t20_u32_to_f32(u_c1y), c1z = t20_u32_to_f32(u_c1z);
            float c2x = t20_u32_to_f32(u_c2x), c2y = t20_u32_to_f32(u_c2y), c2z = t20_u32_to_f32(u_c2z);
            float px  = t20_u32_to_f32(u_px),  py  = t20_u32_to_f32(u_py),  pz  = t20_u32_to_f32(u_pz);

            // Normalize basis columns
            t20_norm3(c, &c0x, &c0y, &c0z, 0x02f62be8ull);
            t20_norm3(c, &c1x, &c1y, &c1z, 0x02f62c0cull);
            t20_norm3(c, &c2x, &c2y, &c2z, 0x02f62c30ull);

            // Optional aim-to-child-bone adjustment
            cur_elem = t20_cloth_elem(m, self, c_idx);
            int32_t child_idx = (int32_t)m_ld32(m, binfo + 120u);
            if ((m_ld8(m, cur_elem + 25u) & 8u) && child_idx >= 0) {
                uint32_t cp_va = m_ldp32(m, mesh + 24u) + ((uint32_t)child_idx << 6) + 48u;
                float dx = m_ldf32(m, cp_va + 0u) - px;
                float dy = m_ldf32(m, cp_va + 4u) - py;
                float dz = m_ldf32(m, cp_va + 8u) - pz;
                t20_norm3(c, &dx, &dy, &dz, 0x02f618ecull);

                uint32_t bf = m_ld32(m, binfo + 132u);
                if (bf & 2u) {
                    if (bf & 4u) {
                        c0x = t20_fneg(dx);
                        c0y = t20_fneg(dy);
                        c0z = t20_fneg(dz);
                    } else {
                        c0x = dx;
                        c0y = dy;
                        c0z = dz;
                    }
                } else {
                    // Invert 3x3 [col0, col1, col2] (exact op order)
                    float s17 = c0y * c2z;
                    float s6  = (c1y * c2z) - (c1z * c2y);
                    float s16 = c0z * c2y;
                    float s18 = (c0x * s6) + (c1x * (s16 - s17));
                    float s7  = (c0y * c1z) - (c0z * c1y);
                    float det = (c2x * s7) + s18;

                    if (det != 0.0f) {
                        float id  = 1.0f / det;
                        float t19 = (c1x * c2z) - (c1z * c2x);
                        float t16 = s17 - s16;
                        float t20 = (c1x * c2y) - (c1y * c2x);
                        inv_m[0]  = s6 * id;                                    // [sp+8]
                        inv_m[1]  = t20_fneg(t19 * id);                         // [sp+20]
                        inv_m[2]  = t20 * id;                                   // [sp+24]
                        inv_m[3]  = t20_fneg(t16 * id);                         // [sp+28]
                        inv_m[4]  = ((c0x * c2z) - (c0z * c2x)) * id;           // [sp+92]
                        inv_m[5]  = t20_fneg(((c0x * c2y) - (c0y * c2x)) * id); // [sp+12]
                        inv_m[6]  = s7 * id;                                    // [sp+16]
                        inv_m[7]  = t20_fneg(((c0x * c1z) - (c0z * c1x)) * id); // [sp+4]
                        inv_m[8]  = ((c0x * c1y) - (c0y * c1x)) * id;           // [sp+0]
                    }

                    float lx = ((inv_m[0] * dx) + (inv_m[1] * dy)) + (dz * inv_m[2]);
                    float ly = ((inv_m[3] * dx) + (inv_m[4] * dy)) + (dz * inv_m[5]);
                    float lz = ((inv_m[6] * dx) + (inv_m[7] * dy)) + (dz * inv_m[8]);

                    float qx = m_ldf32(m, binfo + 136u);
                    float qy = m_ldf32(m, binfo + 140u);
                    float qz = m_ldf32(m, binfo + 144u);
                    float qw = m_ldf32(m, binfo + 148u);
                    float p_x, p_y, p_z, p_w;
                    if ((bf & 4u) == 0u) {
                        p_x = ((lz * qy) - (ly * qz)) + (lx * qw);
                        p_y = (ly * qw) + ((lx * qz) - (lz * qx));
                        p_z = (lz * qw) + ((ly * qx) - (lx * qy));
                        p_w = (t20_fneg(lx * qx) - (ly * qy)) - (lz * qz);
                    } else {
                        p_x = ((qz * ly) - (qy * lz)) - (qw * lx);
                        p_y = ((qx * lz) - (qz * lx)) - (qw * ly);
                        p_z = ((qy * lx) - (qx * ly)) - (qw * lz);
                        p_w = ((qy * ly) + (qx * lx)) + (qz * lz);
                    }
                    float vx = ((qy * p_z) + ((qw * p_x) - (qz * p_y))) - (qx * p_w);
                    float vy = (((qz * p_x) + (qw * p_y)) - (qx * p_z)) - (qy * p_w);
                    float vz = ((qw * p_z) + ((qx * p_y) - (qy * p_x))) - (qz * p_w);

                    int32_t axis = ((int32_t)m_ld32(m, t20_cloth_elem(m, self, c_idx) + 52u)) / 2;
                    if (axis == 0 || axis == 1 || axis == 2) {
                        float rx = ((c0x * vx) + (c1x * vy)) + (c2x * vz);
                        float ry = ((c0y * vx) + (c1y * vy)) + (c2y * vz);
                        float rz = ((c0z * vx) + (c1z * vy)) + (c2z * vz);
                        if (axis == 0)      { c0x = rx; c0y = ry; c0z = rz; }
                        else if (axis == 1) { c1x = rx; c1y = ry; c1z = rz; }
                        else                { c2x = rx; c2y = ry; c2z = rz; }
                    }
                }

                // Re-orthogonalize basis (6 exact cases)
                int32_t mode = (int32_t)m_ld32(m, t20_cloth_elem(m, self, c_idx) + 52u);
                int32_t axis = mode / 2;
                int32_t odd  = mode & 1;
                if (axis == 0) {
                    if (!odd) {
                        c1x = (c0z * c2y) - (c0y * c2z);
                        c1y = (c0x * c2z) - (c0z * c2x);
                        c1z = (c0y * c2x) - (c0x * c2y);
                        t20_norm3(c, &c1x, &c1y, &c1z, 0x02f61d38ull);
                        c2x = (c0y * c1z) - (c0z * c1y);
                        c2y = (c0z * c1x) - (c0x * c1z);
                        c2z = (c0x * c1y) - (c0y * c1x);
                    } else {
                        c2x = (c0y * c1z) - (c0z * c1y);
                        c2y = (c0z * c1x) - (c0x * c1z);
                        c2z = (c0x * c1y) - (c0y * c1x);
                        t20_norm3(c, &c2x, &c2y, &c2z, 0x02f61f80ull);
                        c1x = (c0z * c2y) - (c0y * c2z);
                        c1y = (c0x * c2z) - (c0z * c2x);
                        c1z = (c0y * c2x) - (c0x * c2y);
                    }
                } else if (axis == 1) {
                    if (!odd) {
                        c0x = (c1y * c2z) - (c1z * c2y);
                        c0y = (c1z * c2x) - (c1x * c2z);
                        c0z = (c1x * c2y) - (c1y * c2x);
                        t20_norm3(c, &c0x, &c0y, &c0z, 0x02f61eb0ull);
                        c2x = (c0y * c1z) - (c0z * c1y);
                        c2y = (c0z * c1x) - (c0x * c1z);
                        c2z = (c0x * c1y) - (c0y * c1x);
                    } else {
                        c2x = (c0y * c1z) - (c0z * c1y);
                        c2y = (c0z * c1x) - (c0x * c1z);
                        c2z = (c0x * c1y) - (c0y * c1x);
                        t20_norm3(c, &c2x, &c2y, &c2z, 0x02f620a8ull);
                        c0x = (c1y * c2z) - (c1z * c2y);
                        c0y = (c1z * c2x) - (c1x * c2z);
                        c0z = (c1x * c2y) - (c1y * c2x);
                    }
                } else if (axis == 2) {
                    if (!odd) {
                        c0x = (c1y * c2z) - (c1z * c2y);
                        c0y = (c1z * c2x) - (c1x * c2z);
                        c0z = (c1x * c2y) - (c1y * c2x);
                        t20_norm3(c, &c0x, &c0y, &c0z, 0x02f61ddcull);
                        c1x = (c0z * c2y) - (c0y * c2z);
                        c1y = (c0x * c2z) - (c0z * c2x);
                        c1z = (c0y * c2x) - (c0x * c2y);
                    } else {
                        c1x = (c0z * c2y) - (c0y * c2z);
                        c1y = (c0x * c2z) - (c0z * c2x);
                        c1z = (c0y * c2x) - (c0x * c2y);
                        t20_norm3(c, &c1x, &c1y, &c1z, 0x02f62018ull);
                        c0x = (c1y * c2z) - (c1z * c2y);
                        c0y = (c1z * c2x) - (c1x * c2z);
                        c0z = (c1x * c2y) - (c1y * c2x);
                    }
                }
            }

            float tx = off_x + px;
            float ty = off_y + py;
            float tz = off_z + pz;

            // Optional parent 3x4 transform (uses exact ARM64 fmla!)
            if ((m_ld32(m, self + 72u) & (1u << 17)) && !(flag_w5 & 1u)) {
                float pm[12], bm[12], om[12];
                for (int k = 0; k < 12; k++) pm[k] = m_ldf32(m, p_mat34 + ((uint32_t)k << 2));
                bm[0] = c0x; bm[1] = c1x; bm[2] = c2x; bm[3]  = tx;
                bm[4] = c0y; bm[5] = c1y; bm[6] = c2y; bm[7]  = ty;
                bm[8] = c0z; bm[9] = c1z; bm[10] = c2z; bm[11] = tz;
                t20_mat34_mul_fmla(om, pm, bm);
                c0x = om[0]; c1x = om[1]; c2x = om[2]; tx = om[3];
                c0y = om[4]; c1y = om[5]; c2y = om[6]; ty = om[7];
                c0z = om[8]; c1z = om[9]; c2z = om[10]; tz = om[11];
            }

            // Optional angular twist / wind lag (bit 3 of elem+27)
            cur_elem = t20_cloth_elem(m, self, c_idx);
            if (m_ld8(m, cur_elem + 27u) & 8u) {
                uint32_t r_cnt = m_ld32(m, x22 + 24u);
                uint32_t r_arr = m_ldp32(m, x22 + 32u);
                uint32_t r_ent = (r_cnt > (uint32_t)c_idx) ? (r_arr + (uint32_t)(c_idx * 56)) : r_arr;
                int32_t  r_mi  = (int32_t)m_ld32(m, r_ent + 48u);
                int32_t  r_bi  = (int32_t)m_ld32(m, r_ent + 52u);

                uint32_t l1_cnt = m_ld32(m, x22 + 8u);
                uint32_t l1_arr = m_ldp32(m, x22 + 16u);
                uint32_t l1     = (l1_cnt > (uint32_t)c_idx) ? (l1_arr + ((uint32_t)c_idx << 4)) : l1_arr;
                uint32_t l2_cnt = m_ld32(m, l1);
                uint32_t l2_arr = m_ldp32(m, l1 + 8u);
                uint32_t l2     = (l2_cnt > (uint32_t)r_mi) ? (l2_arr + ((uint32_t)r_mi << 4)) : l2_arr;
                uint32_t l3_cnt = m_ld32(m, l2);
                uint32_t l3_arr = m_ldp32(m, l2 + 8u);
                uint32_t rb_inf = (l3_cnt > (uint32_t)r_bi) ? (l3_arr + (uint32_t)(r_bi * 168)) : l3_arr;

                int16_t  rb0  = (int16_t)m_ld16(m, rb_inf + 112u);
                int16_t  rb1  = (int16_t)m_ld16(m, rb_inf + 114u);
                uint32_t skel = m_ldp32(m, x22 + 40u);
                uint32_t vobj = m_ldp32(m, m_ldp32(m, m_ldp32(m, skel + 56u) + ((uint32_t)(int32_t)rb0 << 3)));
                uint64_t vfn  = m_ld64(m, m_ldp32(m, vobj) + 112u);
                c->x[0] = (uint64_t)vobj;
                c->x[1] = (uint64_t)sp_mat;
                c->x[2] = (uint64_t)(int64_t)rb1;
                t20_call(c, vfn, 0x02f626d0ull);

                c->x[0] = (uint64_t)sp_tmp1;
                c->x[1] = (uint64_t)sp_mat;
                t20_call(c, 0x01058f00ull, 0x02f626dcull);

                float im[12];
                for (int k = 0; k < 12; k++) im[k] = m_ldf32(m, sp_tmp1 + ((uint32_t)k << 2));

                float lpx = im[3]  + (((im[0] * tx) + (im[1] * ty)) + (im[2]  * tz));
                float lpy = im[7]  + (((im[4] * tx) + (im[5] * ty)) + (im[6]  * tz));
                float lpz = im[11] + (((im[8] * tx) + (im[9] * ty)) + (im[10] * tz));

                uint32_t zptr = m_ldp32(m, 0x042d06b0u);
                float zx = m_ldf32(m, zptr + 0u), zy = m_ldf32(m, zptr + 4u), zz = m_ldf32(m, zptr + 8u);
                float oldx = m_ldf32(m, binfo + 152u);
                float oldy = m_ldf32(m, binfo + 156u);
                float oldz = m_ldf32(m, binfo + 160u);
                float dpx, dpy, dpz;
                if (oldx == zx && oldy == zy && oldz == zz) {
                    dpx = zx; dpy = zy; dpz = zz;
                } else {
                    dpx = lpx - oldx;
                    dpy = lpy - oldy;
                    dpz = lpz - oldz;
                }
                m_stf32(m, binfo + 152u, lpx);
                m_stf32(m, binfo + 156u, lpy);
                m_stf32(m, binfo + 160u, lpz);

                uint32_t te = t20_cloth_elem(m, self, c_idx);
                float ax, ay, az;
                if (m_ld32(m, te + 64u) == 1u) {
                    ax = c2x; ay = c2y; az = c2z;
                } else {
                    ax = c1x; ay = c1y; az = c1z;
                }
                float tax = ((im[0] * ax) + (im[1] * ay)) + (im[2]  * az);
                float tay = ((im[4] * ax) + (im[5] * ay)) + (im[6]  * az);
                float taz = ((im[8] * ax) + (im[9] * ay)) + (im[10] * az);

                float dot_d = (dpz * taz) + ((dpx * tax) + (dpy * tay));
                float k_ang = m_ldf32(m, te + 56u);
                float lim   = m_ldf32(m, te + 60u);
                float nlim  = t20_fneg(lim);
                float s11   = (k_ang * dot_d) * m_ldf32(m, 0x039d6280u); // -100.0f

                t20_v_set_f32_zero_hi(c, 0u, 1.0f);
                t20_call(c, 0x02a01070ull, 0x02f6285cull);
                float denom = t20_v_get_f32(c, 0u);

                float ang = ((s11 / denom) / dt) / m_ldf32(m, 0x039d6108u); // 60.0f
                float c1  = (ang > lim) ? lim : ang;
                ang = (ang < nlim) ? nlim : c1;
                float prev_ang = m_ldf32(m, binfo + 164u);
                ang = prev_ang + ((ang - prev_ang) * 0.5f);
                m_stf32(m, binfo + 164u, ang);

                float rad = ang * m_ldf32(m, 0x039d5eccu); // pi/180
                float sn  = t20_sin_f32(c, rad, 0x02f628acull);
                float cs  = t20_cos_f32(c, rad, 0x02f628b8ull);

                // Exact rotation matrix application (0x02f628b8..0x02f629bc)
                float z0  = 0.0f;
                float f1  = sn * z0;
                float f2  = cs * z0;
                float f4  = f2 * z0;
                float f3  = f1 * z0;
                float m22 = f1 - f2;
                float m1  = f1 + f2;
                float m2  = cs + f3;
                float m3  = f4 - sn;

                float nc0x = ((c1x * z0) + c0x) - (c2x * z0);
                float nc0y = ((c1y * z0) + c0y) - (c2y * z0);
                float nc0z = ((c1z * z0) + c0z) - (c2z * z0);

                float nc1x = ((m22 * c0x) + (c1x * m2)) + (sn * c2x);
                float nc1y = ((m22 * c0y) + (m2 * c1y)) + (sn * c2y);
                float nc1z = ((m22 * c0z) + (m2 * c1z)) + (sn * c2z);

                float nc2x = ((m1 * c0x) + (c1x * m3)) + (cs * c2x);
                float nc2y = ((m1 * c0y) + (c1y * m3)) + (cs * c2y);
                float nc2z = ((m1 * c0z) + (m3 * c1z)) + (cs * c2z);

                c0x = nc0x; c0y = nc0y; c0z = nc0z;
                c1x = nc1x; c1y = nc1y; c1z = nc1z;
                c2x = nc2x; c2y = nc2y; c2z = nc2z;
            }

            // Optional pose blend when blend != 1.0f
            if (blend != 1.0f) {
                uint32_t skel = m_ldp32(m, x22 + 40u);
                uint32_t vobj = m_ldp32(m, m_ldp32(m, m_ldp32(m, skel + 56u) + ((uint32_t)(int32_t)b0 << 3)));
                uint64_t vfn  = m_ld64(m, m_ldp32(m, vobj) + 112u);
                c->x[0] = (uint64_t)vobj;
                c->x[1] = (uint64_t)sp_mat;
                c->x[2] = (uint64_t)(int64_t)b1;
                t20_call(c, vfn, 0x02f629fcull);

                float a00 = m_ldf32(m, sp_mat + 0u),  a01 = m_ldf32(m, sp_mat + 4u);
                float a02 = m_ldf32(m, sp_mat + 8u),  a03 = m_ldf32(m, sp_mat + 12u);
                float a10 = m_ldf32(m, sp_mat + 16u), a11 = m_ldf32(m, sp_mat + 20u);
                float a12 = m_ldf32(m, sp_mat + 24u), a13 = m_ldf32(m, sp_mat + 28u);
                float a20 = m_ldf32(m, sp_mat + 32u), a21 = m_ldf32(m, sp_mat + 36u);
                float a22 = m_ldf32(m, sp_mat + 40u), a23 = m_ldf32(m, sp_mat + 44u);

                float b0x = a00 + (blend * (c0x - a00));
                float b0y = a10 + (blend * (c0y - a10));
                float b0z = a20 + (blend * (c0z - a20));
                c1x = a01 + (blend * (c1x - a01));
                c1y = a11 + (blend * (c1y - a11));
                c1z = a21 + (blend * (c1z - a21));
                c2x = a02 + (blend * (c2x - a02));
                c2y = a12 + (blend * (c2y - a12));
                c2z = a22 + (blend * (c2z - a22));

                t20_norm3(c, &b0x, &b0y, &b0z, 0x02f62ad8ull);
                float sc0 = m_ldf32(m, binfo + 48u);
                b0x = b0x * sc0;
                b0y = b0y * sc0;
                b0z = b0z * sc0;

                float dtx = tx - a03, dty = ty - a13, dtz = tz - a23;

                c2x = (b0y * c1z) - (b0z * c1y);
                c2y = (b0z * c1x) - (c1z * b0x);
                c2z = (b0x * c1y) - (b0y * c1x);
                t20_norm3(c, &c2x, &c2y, &c2z, 0x02f62b8cull);

                tx = a03 + (blend * dtx);
                ty = a13 + (blend * dty);
                tz = a23 + (blend * dtz);

                float sc2 = m_ldf32(m, binfo + 56u);
                c2x = sc2 * c2x;
                c2y = sc2 * c2y;
                c2z = sc2 * c2z;

                c1x = (b0z * c2y) - (b0y * c2z);
                c1y = (b0x * c2z) - (b0z * c2x);
                c1z = (b0y * c2x) - (b0x * c2y);
                t20_norm3(c, &c1x, &c1y, &c1z, 0x02f62cc8ull);

                float sc1 = m_ldf32(m, binfo + 52u);
                c1x = sc1 * c1x;
                c1y = sc1 * c1y;
                c1z = sc1 * c1z;

                c0x = b0x; c0y = b0y; c0z = b0z;
            }

            // Pack 3x4 result into sp_mat
            m_stf32(m, sp_mat + 0u,  c0x); m_stf32(m, sp_mat + 4u,  c1x);
            m_stf32(m, sp_mat + 8u,  c2x); m_stf32(m, sp_mat + 12u, tx);
            m_stf32(m, sp_mat + 16u, c0y); m_stf32(m, sp_mat + 20u, c1y);
            m_stf32(m, sp_mat + 24u, c2y); m_stf32(m, sp_mat + 28u, ty);
            m_stf32(m, sp_mat + 32u, c0z); m_stf32(m, sp_mat + 36u, c1z);
            m_stf32(m, sp_mat + 40u, c2z); m_stf32(m, sp_mat + 44u, tz);

            // Optional root-inverse transform when (flag_w5 & 1)
            if (flag_w5 & 1u) {
                uint32_t r_cnt = m_ld32(m, x22 + 24u);
                uint32_t r_arr = m_ldp32(m, x22 + 32u);
                uint32_t r_ent = (r_cnt > (uint32_t)c_idx) ? (r_arr + (uint32_t)(c_idx * 56)) : r_arr;
                int32_t  r_mi  = (int32_t)m_ld32(m, r_ent + 48u);
                int32_t  r_bi  = (int32_t)m_ld32(m, r_ent + 52u);

                uint32_t l1_cnt = m_ld32(m, x22 + 8u);
                uint32_t l1_arr = m_ldp32(m, x22 + 16u);
                uint32_t l1     = (l1_cnt > (uint32_t)c_idx) ? (l1_arr + ((uint32_t)c_idx << 4)) : l1_arr;
                uint32_t l2_cnt = m_ld32(m, l1);
                uint32_t l2_arr = m_ldp32(m, l1 + 8u);
                uint32_t l2     = (l2_cnt > (uint32_t)r_mi) ? (l2_arr + ((uint32_t)r_mi << 4)) : l2_arr;
                uint32_t l3_cnt = m_ld32(m, l2);
                uint32_t l3_arr = m_ldp32(m, l2 + 8u);
                uint32_t rb_inf = (l3_cnt > (uint32_t)r_bi) ? (l3_arr + (uint32_t)(r_bi * 168)) : l3_arr;

                int16_t  rb0  = (int16_t)m_ld16(m, rb_inf + 112u);
                int16_t  rb1  = (int16_t)m_ld16(m, rb_inf + 114u);
                uint32_t skel = m_ldp32(m, x22 + 40u);
                uint32_t vobj = m_ldp32(m, m_ldp32(m, m_ldp32(m, skel + 56u) + ((uint32_t)(int32_t)rb0 << 3)));
                uint64_t vfn  = m_ld64(m, m_ldp32(m, vobj) + 112u);
                c->x[0] = (uint64_t)vobj;
                c->x[1] = (uint64_t)sp_tmp1;
                c->x[2] = (uint64_t)(int64_t)rb1;
                t20_call(c, vfn, 0x02f62df8ull);

                uint32_t r_cnt2 = m_ld32(m, x22 + 24u);
                uint32_t r_arr2 = m_ldp32(m, x22 + 32u);
                uint32_t r_ent2 = (r_cnt2 > (uint32_t)c_idx) ? (r_arr2 + (uint32_t)(c_idx * 56)) : r_arr2;
                c->x[0] = (uint64_t)sp_tmp2;
                c->x[1] = (uint64_t)r_ent2;
                t20_call(c, 0x01058f00ull, 0x02f62e14ull);

                float rm[12], im[12], curm[12], tm[12], om[12];
                for (int k = 0; k < 12; k++) {
                    rm[k]   = m_ldf32(m, sp_tmp1 + ((uint32_t)k << 2));
                    im[k]   = m_ldf32(m, sp_tmp2 + ((uint32_t)k << 2));
                    curm[k] = m_ldf32(m, sp_mat  + ((uint32_t)k << 2));
                }
                t20_mat34_mul_fmla(tm, rm, im);
                t20_mat34_mul_fmla(om, tm, curm);
                for (int k = 0; k < 12; k++) {
                    m_stf32(m, sp_mat + ((uint32_t)k << 2), om[k]);
                }
            }

            // Write bone matrix: inline 0x02ab6bb0(x22->+40, binfo+112, sp_mat)
            {
                uint32_t skel = m_ldp32(m, x22 + 40u);
                int16_t  wb0  = (int16_t)m_ld16(m, binfo + 112u);
                int16_t  wb1  = (int16_t)m_ld16(m, binfo + 114u);
                uint32_t vobj = m_ldp32(m, m_ldp32(m, m_ldp32(m, skel + 56u) + ((uint32_t)(int32_t)wb0 << 3)));
                uint64_t wfn  = m_ld64(m, m_ldp32(m, vobj) + 104u);
                c->x[0] = (uint64_t)vobj;
                c->x[1] = (uint64_t)sp_mat;
                c->x[2] = (uint64_t)(int64_t)wb1;
                t20_call(c, wfn, 0x02f62ef0ull);
            }

            // Optional debug hook when bit 5 of elem+24 is set
            cur_elem = t20_cloth_elem(m, self, c_idx);
            if (m_ld8(m, cur_elem + 24u) & 0x20u) {
                uint32_t s80 = m_ldp32(m, self + 80u);
                if (s80 != 0u) {
                    uint32_t s40 = m_ldp32(m, s80 + 40u);
                    if (s40 != 0u) {
                        uint32_t vobj = m_ldp32(m, m_ldp32(m, m_ldp32(m, s40 + 56u)));
                        c->x[0] = (uint64_t)vobj;
                        c->x[1] = (uint64_t)sp_mat;
                        c->x[2] = 0ull;
                        t20_call(c, 0x02b2c160ull, 0x02f62f40ull);
                    }
                }
                t20_v_set_f32_zero_hi(c, 0u, m_ldf32(m, 0x039d5e88u)); // 0.1f
                t20_call(c, 0x02a01070ull, 0x02f62f4cull);
            }
        }
    }

    c->sp = saved_sp;
    c->x[0] = 1ull;
}

// ============================================================================
// 6. 0x02f5fa00: PhiveCloth update wrapper (94 insns)
//    Direct-calls hle_game_02f61700 on Wii U.
// ============================================================================

ACNH_HOT void hle_game_02f5fa00(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t self    = (uint32_t)c->x[0];
    uint32_t err_buf = (uint32_t)c->x[1];
    uint32_t flag_w2 = (uint32_t)c->x[2];
    uint32_t ctx_x3  = (uint32_t)c->x[3];
    float    dt      = t20_v_get_f32(c, 0u);

    uint32_t x22 = m_ldp32(m, self + 80u);
    if (x22 == 0u || m_ldp32(m, x22 + 40u) == 0u) {
        c->x[0] = 0ull;
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp_mat   = (uint32_t)(saved_sp - 64ull);
    c->sp = (uint64_t)sp_mat;

    // Initialize sp_mat (48 bytes) from identity 3x4 at *(u64*)0x042d17b0
    uint32_t id_va = m_ldp32(m, 0x042d17b0u);
    memcpy(m + sp_mat, m + id_va, 48u);

    if (m_ld8(m, self + 74u) & 2u) {
        c->x[0] = (uint64_t)self;
        c->x[1] = (uint64_t)sp_mat;
        c->x[2] = (uint64_t)ctx_x3;
        t20_call(c, 0x02f614b0ull, 0x02f5fa7cull);
    }

    int32_t cnt = (int32_t)m_ld32(m, self + 16u);
    if (cnt >= 1) {
        uint32_t w24 = flag_w2 & 1u;
        for (int32_t i = 0; i < cnt; i++) {
            uint32_t cur_cnt = m_ld32(m, self + 16u);
            uint32_t arr     = m_ldp32(m, self + 24u);
            uint32_t elem    = ((uint32_t)i < cur_cnt) ? (arr + (uint32_t)(i * 72)) : arr;
            uint32_t flags   = m_ld32(m, elem + 24u);

            if ((flags & 8u) != 0u) continue;
            if ((flags & 3u) == 0u) {
                if ((flags & (1u << 12)) == 0u) {
                    c->x[0] = (uint64_t)x22;
                    c->x[1] = (uint64_t)(uint32_t)i;
                    t20_call(c, 0x02f645e0ull, 0x02f5fb40ull);
                }
                continue;
            }
            if (m_ld32(m, elem + 32u) == 0u) continue;

            if ((flags & (1u << 10)) == 0u) {
                c->x[0] = (uint64_t)self;
                c->x[1] = (uint64_t)(uint32_t)i;
                c->x[2] = (uint64_t)sp_mat;
                c->x[3] = (uint64_t)ctx_x3;
                c->x[4] = (uint64_t)err_buf;
                c->x[5] = (uint64_t)w24;
                t20_v_set_f32_zero_hi(c, 0u, dt);
#ifndef GAME_HOT_HLE_STANDALONE
                hle_game_02f61700(c);
#else
                t20_call(c, 0x02f61700ull, 0x02f5faf4ull);
#endif
                if ((c->x[0] & 1ull) == 0ull) {
                    c->sp = saved_sp;
                    c->x[0] = 0ull;
                    return;
                }
                cur_cnt = m_ld32(m, self + 16u);
                arr     = m_ldp32(m, self + 24u);
            }
            uint32_t elem2 = (cur_cnt > (uint32_t)i) ? (arr + (uint32_t)(i * 72)) : arr;
            if (m_ld8(m, elem2 + 25u) & 0x10u) {
                c->x[0] = (uint64_t)x22;
                c->x[1] = (uint64_t)(uint32_t)i;
                t20_call(c, 0x02f64320ull, 0x02f5fb20ull);
            }
        }
    }

    c->sp = saved_sp;
    c->x[0] = 1ull;
}

// ============================================================================
// 8. 0x02f49e80: Phive bone constraint driver cache compute (198 insns)
//    Inlines 0x02f4a330 (80 insns) & 0x02a3bbb0 (sead::Quatf::makeFromMatrix),
//    and calls hle_game_02f57ac0 directly on Wii U.
// ============================================================================

static inline void t20_mat34_to_quat(Cpu *c, const float m34[12], float q[4]) {
    float m00 = m34[0], m01 = m34[1], m02 = m34[2];
    float m10 = m34[4], m11 = m34[5], m12 = m34[6];
    float m20 = m34[8], m21 = m34[9], m22 = m34[10];

    float s4 = m00 + m11;
    float s2 = ((s4 + m22) + 1.0f) * 0.25f;
    float s3 = s2 - ((m11 + m22) * 0.5f);
    float s1 = s2 - ((m00 + m22) * 0.5f);
    float s0 = s2 - (s4 * 0.5f);

    if (!(s2 <= s3)) {
        if (!(s2 <= s1)) {
            if (!(s2 <= s0)) {
                float r = t20_arm_fsqrt_f32(c, s2, 0x02a3bcb0ull);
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
    if (!(s3 <= s1)) {
        if (!(s3 <= s0)) {
            float r = t20_arm_fsqrt_f32(c, s3, 0x02a3bcb0ull);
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
    if (!(s1 <= s0)) {
        float r = t20_arm_fsqrt_f32(c, s1, 0x02a3bcb0ull);
        float k = 0.25f / r;
        q[1] = r;
        q[3] = k * (m02 - m20);
        q[2] = k * (m12 + m21);
        q[0] = k * (m10 + m01);
        return;
    }
case_z: {
        float r = t20_arm_fsqrt_f32(c, s0, 0x02a3bcb0ull);
        float k = 0.25f / r;
        q[2] = r;
        q[3] = k * (m10 - m01);
        q[0] = k * (m20 + m02);
        q[1] = k * (m21 + m12);
    }
}

static inline uint32_t t20_skel_get_world(Cpu *c, uint32_t skel, int16_t bone, uint64_t ret_lr) {
    c->x[0] = (uint64_t)skel;
    c->x[1] = (uint64_t)(int64_t)bone;
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    hle_game_02f57ac0(c);
#else
    t20_call(c, 0x02f57ac0ull, ret_lr);
#endif
    return (uint32_t)c->x[0];
}

ACNH_HOT void hle_game_02f49e80(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t self    = (uint32_t)c->x[0];
    int32_t  drv_idx = (int32_t)c->x[1];

    uint32_t res     = m_ldp32(m, self + 16u);
    uint32_t drv_cnt = m_ld32(m, res + 616u);
    uint32_t drv_arr = m_ldp32(m, res + 624u);
    uint32_t drv     = (drv_cnt > (uint32_t)drv_idx) ? (drv_arr + (uint32_t)(drv_idx * 304)) : drv_arr;

    uint32_t b_cnt = m_ld32(m, self + 32u);
    uint32_t b_arr = m_ldp32(m, self + 40u);
    int32_t  b_idx = (int32_t)m_ld32(m, drv + 72u);
    uint32_t b_ent = (b_cnt > (uint32_t)b_idx) ? (b_arr + ((uint32_t)b_idx << 2)) : b_arr;

    if ((int16_t)m_ld16(m, b_ent) == -1) return;
    int16_t bone_b = (int16_t)m_ld16(m, b_ent + 2u);
    if (bone_b == -1) return;

    int32_t mode = (int32_t)m_ld32(m, drv + 264u);
    float s0, s2, s3, s1; // (qx, qy, qz, qw)
    if (mode == -2) {
        c->x[0] = (uint64_t)m_ldp32(m, self + 8u);
        c->x[1] = (uint64_t)(int64_t)bone_b;
        t20_call(c, 0x02f577f0ull, 0x02f49f0cull);
        uint32_t qp = (uint32_t)c->x[0];
        s0 = m_ldf32(m, qp + 0u);
        s2 = m_ldf32(m, qp + 4u);
        s3 = m_ldf32(m, qp + 8u);
        s1 = m_ldf32(m, qp + 12u);
    } else if (mode == -1) {
        uint32_t qp = t20_skel_get_world(c, m_ldp32(m, self + 8u), bone_b, 0x02f49f18ull);
        s0 = m_ldf32(m, qp + 0u);
        s2 = m_ldf32(m, qp + 4u);
        s3 = m_ldf32(m, qp + 8u);
        s1 = m_ldf32(m, qp + 12u);
    } else {
        uint32_t r_ent = (b_cnt > (uint32_t)mode) ? (b_arr + ((uint32_t)mode << 2)) : b_arr;
        if ((int16_t)m_ld16(m, r_ent) == -1) return;
        int16_t rb = (int16_t)m_ld16(m, r_ent + 2u);
        if (rb == -1) return;

        uint32_t rqp = t20_skel_get_world(c, m_ldp32(m, self + 8u), rb, 0x02f4a0c4ull);
        float s10 = m_ldf32(m, rqp + 0u);
        float s9  = m_ldf32(m, rqp + 4u);
        float s8  = m_ldf32(m, rqp + 8u);
        float s11 = m_ldf32(m, rqp + 12u);
        float n2  = (((s11 * s11) + (s10 * s10)) + (s9 * s9)) + (s8 * s8);
        if (n2 > m_ldf32(m, 0x039d6484u)) { // 1.1920929e-7f
            float inv = 1.0f / n2;
            s11 = s11 * inv;
            s10 = s10 * inv;
            s9  = s9  * inv;
            s8  = s8  * inv;
        }

        uint32_t bqp = t20_skel_get_world(c, m_ldp32(m, self + 8u), (int16_t)m_ld16(m, b_ent + 2u), 0x02f4a11cull);
        float s5 = m_ldf32(m, bqp + 0u);
        float s6 = m_ldf32(m, bqp + 4u);
        float b3 = m_ldf32(m, bqp + 8u);
        float s4 = m_ldf32(m, bqp + 12u);

        // Exact conj(r) * b op order (0x02f4a120..0x02f4a194)
        float t0 = (((s11 * s4) + (s5 * s10)) + (s6 * s9)) + (b3 * s8);
        float x  = (((s11 * s5) - (s4 * s10)) - (b3 * s9)) + (s6 * s8);
        float y  = (((s11 * s6) + (b3 * s10)) - (s4 * s9)) - (s5 * s8);
        float z  = (((s11 * b3) - (s6 * s10)) + (s5 * s9)) - (s4 * s8);
        s0 = x;
        s2 = y;
        s3 = z;
        s1 = t0;
    }

    // Multiply by offset quaternion at drv+272..284 (exact 0x02f49f20..0x02f49fa4)
    float o4 = m_ldf32(m, drv + 284u);
    float o5 = m_ldf32(m, drv + 272u);
    float o6 = m_ldf32(m, drv + 276u);
    float o7 = m_ldf32(m, drv + 280u);

    float qx = (((s0 * o4) + (s1 * o5)) + (s3 * o6)) - (s2 * o7);
    float qy = (s0 * o7) + ((s1 * o6) + ((s2 * o4) - (s3 * o5)));
    float qz = (s1 * o7) + (((s3 * o4) + (s2 * o5)) - (s0 * o6));
    float qw = (((s1 * o4) - (s0 * o5)) - (s2 * o6)) - (s3 * o7);

    // Quat -> 3x4 matrix (exact 0x02f49fa8..0x02f4a024)
    float x2 = qx + qx, y2 = qy + qy, z2 = qz + qz, w2 = qw + qw;
    float yy = qy * y2, zz = qz * z2, xx = qx * x2;
    float xy = qy * x2, xz = qz * x2, yz = qz * y2;
    float zw = qz * w2, xw = qx * w2, yw = qy * w2;

    float m34[12];
    m34[0]  = (1.0f - yy) - zz;
    m34[1]  = xy - zw;
    m34[2]  = xz + yw;
    m34[3]  = 0.0f;
    m34[4]  = xy + zw;
    m34[5]  = (1.0f - xx) - zz;
    m34[6]  = yz - xw;
    m34[7]  = 0.0f;
    m34[8]  = xz - yw;
    m34[9]  = yz + xw;
    m34[10] = (1.0f - xx) - yy;
    m34[11] = 0.0f;

    uint32_t d_cnt = m_ld32(m, self + 64u);
    uint32_t d_arr = m_ldp32(m, self + 72u);
    uint32_t dst   = (d_cnt > (uint32_t)drv_idx) ? (d_arr + (uint32_t)(drv_idx * 28)) : d_arr;

    // Inline 0x02f4a330(dst, m34, drv+184, drv+224, drv+288) + 0x02a3bbb0
    float vx = m_ldf32(m, drv + 184u);
    float vy = m_ldf32(m, drv + 188u);
    float vz = m_ldf32(m, drv + 192u);
    float rx = ((vx * m34[0]) + (vy * m34[1])) + (vz * m34[2]);
    float ry = ((vx * m34[4]) + (vy * m34[5])) + (vz * m34[6]);
    float rz = ((vx * m34[8]) + (vy * m34[9])) + (vz * m34[10]);
    t20_norm3(c, &rx, &ry, &rz, 0x02f4a464ull);

    float mq[4];
    t20_mat34_to_quat(c, m34, mq);

    uint64_t saved_sp = c->sp;
    uint32_t sp_frame = (uint32_t)(saved_sp - 48ull);
    c->sp = (uint64_t)sp_frame;
    uint32_t sp_q = sp_frame + 0u;
    uint32_t sp_v = sp_frame + 16u;
    m_stf32(m, sp_q + 0u,  mq[0]);
    m_stf32(m, sp_q + 4u,  mq[1]);
    m_stf32(m, sp_q + 8u,  mq[2]);
    m_stf32(m, sp_q + 12u, mq[3]);
    m_stf32(m, sp_v + 0u,  rx);
    m_stf32(m, sp_v + 4u,  ry);
    m_stf32(m, sp_v + 8u,  rz);

    c->x[0] = (uint64_t)dst;
    c->x[1] = (uint64_t)(dst + 8u);
    c->x[2] = (uint64_t)sp_q;
    c->x[3] = (uint64_t)sp_v;
    c->x[4] = (uint64_t)(drv + 184u);
    c->x[5] = (uint64_t)(drv + 224u);
    c->x[6] = (uint64_t)(drv + 288u);
    t20_call(c, 0x02f59220ull, 0x02f4a438ull);
    c->sp = saved_sp;

    uint32_t f_cnt = m_ld32(m, self + 80u);
    uint32_t f_arr = m_ldp32(m, self + 88u);
    uint32_t f_ent = (f_cnt > (uint32_t)drv_idx) ? (f_arr + (uint32_t)drv_idx) : f_arr;
    m_st8(m, f_ent, (uint8_t)(m_ld8(m, f_ent) | 1u));
}

// ============================================================================
// Registration table
// ============================================================================

static const GameHotHleEntry g_game_hot_hle_t20_cloth2_table[] = {
    { 0x0311ed90u, hle_game_0311ed90, "game_0311ed90_hcl_simulate_op_thunk" },
    { 0x02f86e40u, hle_game_02f86e40, "game_02f86e40_hk_tls_get" },
    { 0x03124910u, hle_game_03124910, "game_03124910_hcl_solve" },
    { 0x031877e0u, hle_game_031877e0, "game_031877e0_hcl_integrate" },
    { 0x03126500u, hle_game_03126500, "game_03126500_hcl_capsule_driver" },
    { 0x030a94a0u, hle_game_030a94a0, "game_030a94a0_hcl_local_range_solve" },
    { 0x03125c50u, hle_game_03125c50, "game_03125c50_hcl_collide_collidables" },
    { 0x03126070u, hle_game_03126070, "game_03126070_hcl_collide" },
    { 0x02f5fa00u, hle_game_02f5fa00, "game_02f5fa00_phive_cloth_update" },
    { 0x02f61700u, hle_game_02f61700, "game_02f61700_phive_cloth_bones" },
    { 0x02f49e80u, hle_game_02f49e80, "game_02f49e80_phive_bone_driver" },
};

const GameHotHleEntry *game_hot_hle_t20_cloth2_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t20_cloth2_table) /
                                sizeof(g_game_hot_hle_t20_cloth2_table[0]));
    }
    return g_game_hot_hle_t20_cloth2_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t20_cloth2_register(void) {
    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t20_cloth2_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
