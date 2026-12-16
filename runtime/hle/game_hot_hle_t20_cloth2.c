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
extern uint32_t rt_current_core(const Cpu *c);
// Wave Q5: Weak fallback stub (strong definition in acnh_perf_hooks.c; 0 = full solver).
__attribute__((weak)) uint32_t acnh_perf_get_cloth_lod(uint32_t core) {
    (void)core;
    return 0u;
}

__attribute__((weak)) void hle_game_01058f00(Cpu *c) {
    c->pc = 0x01058f00ull;
    rt_dispatch(c);
}
#else
void guest_call(Cpu *c, uint64_t addr);
#endif

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(T20_CLOTH_SMP_TEST)
// Weak hooks strongly overridden by game_hot_hle_t12_sys.c (or SMP unit test harness)
// to fan out cloth work across Core 1 + idle Core 2 during Phase-2/3 grp (sz<=1) actors.
__attribute__((weak)) uint32_t t12_amc_can_fanout_cloth(const Cpu *c) {
    (void)c;
    return 0u;
}
__attribute__((weak)) uint32_t t12_amc_try_fanout_cloth_insts(
    Cpu *c,
    uint32_t count,
    void (*fn)(Cpu *c, uint32_t idx, void *user),
    void *user)
{
    (void)c; (void)count; (void)fn; (void)user;
    return 0u;
}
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
#ifdef __WIIU__
    float r;
    __asm__("fneg %0, %1" : "=f"(r) : "f"(f));
    return r;
#else
    return t20_u32_to_f32(t20_f32_to_u32(f) ^ 0x80000000u);
#endif
}

// Exact ARM64 fmin(a, b) semantics (including signed zero and NaN).
ACNH_ALWAYS_INLINE float t20_fmin(float a, float b) {
    if (__builtin_expect(a < b, 1)) return a;
    if (__builtin_expect(a > b, 1)) return b;
    if (a != a) return a;
    if (b != b) return b;
    if (a == 0.0f) return (t20_f32_to_u32(a) & 0x80000000u) ? a : b;
    return a;
}

// Exact ARM64 fmax(a, b) semantics (including signed zero and NaN).
ACNH_ALWAYS_INLINE float t20_fmax(float a, float b) {
    if (__builtin_expect(a > b, 1)) return a;
    if (__builtin_expect(a < b, 1)) return b;
    if (a != a) return a;
    if (b != b) return b;
    if (a == 0.0f) return (t20_f32_to_u32(a) & 0x80000000u) ? b : a;
    return a;
}

// Exact ARM64 NEON 3D cross product (lane 3 = cx per `ext #4; mov d[1], d[0]`).
ACNH_ALWAYS_INLINE T20Vec4 t20_arm_cross(T20Vec4 a, T20Vec4 b) {
    float cx = (a.y * b.z) - (b.y * a.z);
    float cy = (a.z * b.x) - (b.z * a.x);
    float cz = (a.x * b.y) - (b.x * a.y);
    T20Vec4 r = { cx, cy, cz, cx };
    return r;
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
static __attribute__((noinline)) float t20_arm_rsqrt1_safe_slow(float d) {
    float r = t20_arm_frsqrte_f32(d);
    float s = t20_arm_frsqrts_f32(d, r * r);
    float out = r * s;
    if (d <= 0.0f) return 0.0f;
    return out;
}

ACNH_ALWAYS_INLINE float t20_arm_rsqrt1_safe(float d) {
    uint32_t x = t20_f32_to_u32(d);
    if (__builtin_expect((x - 0x01000000u) < 0x7e800000u, 1)) {
        uint32_t e   = x >> 23;
        uint32_t odd = e & 1u;
        uint32_t idx = ((1u - odd) << 7) + ((x & 0x7fffffu) >> (15u + odd));
        uint32_t re  = (380u - e) >> 1;
        float    r   = t20_u32_to_f32((re << 23) | ((uint32_t)t20_rsqrt_tab[idx] << 15));
        float    s   = fmaf(t20_fneg(d) * 0.5f, r * r, 1.5f);
        return r * s;
    }
    return t20_arm_rsqrt1_safe_slow(d);
}

// Exact 2-step NR rsqrt with ARM64 fcmle <= 0.0f zero-mask (matches 0x030828a0 & 0x03126500).
static __attribute__((noinline)) float t20_arm_rsqrt2_safe_slow(float d) {
    float r = t20_arm_frsqrte_f32(d);
    r = r * t20_arm_frsqrts_f32(d, r * r);
    r = t20_arm_frsqrts_f32(d, r * r) * r;
    if (d <= 0.0f) return 0.0f;
    return r;
}

ACNH_ALWAYS_INLINE float t20_arm_rsqrt2_safe(float d) {
    uint32_t x = t20_f32_to_u32(d);
    if (__builtin_expect((x - 0x01000000u) < 0x7e800000u, 1)) {
        uint32_t e   = x >> 23;
        uint32_t odd = e & 1u;
        uint32_t idx = ((1u - odd) << 7) + ((x & 0x7fffffu) >> (15u + odd));
        uint32_t re  = (380u - e) >> 1;
        float    r   = t20_u32_to_f32((re << 23) | ((uint32_t)t20_rsqrt_tab[idx] << 15));
        float    ndh = t20_fneg(d) * 0.5f;
        r = r * fmaf(ndh, r * r, 1.5f);
        r = fmaf(ndh, r * r, 1.5f) * r;
        return r;
    }
    return t20_arm_rsqrt2_safe_slow(d);
}

// Exact AArch64 FRECPE (float32, RN default) + FRECPS (2.0 - a*b with inf*0 -> 2.0).
static const uint8_t t20_recip_tab[256] = {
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

static inline float t20_arm_frecpe_f32(float a) {
    uint32_t x   = t20_f32_to_u32(a);
    uint32_t s   = x & 0x80000000u;
    uint32_t mag = x & 0x7fffffffu;
    if (mag > 0x7f800000u) return t20_u32_to_f32(x | 0x00400000u);
    if (mag == 0x7f800000u) return t20_u32_to_f32(s);
    if (mag == 0u) return t20_u32_to_f32(s | 0x7f800000u);
    if (mag < (1u << 21)) return t20_u32_to_f32(s | 0x7f800000u);
    int32_t  e    = (int32_t)(mag >> 23);
    uint32_t frac = mag & 0x7fffffu;
    if (e == 0) {
        if (!(frac >> 22)) { e = -1; frac = (frac << 2) & 0x7fffffu; }
        else               {         frac = (frac << 1) & 0x7fffffu; }
    }
    int32_t  re  = 253 - e;
    uint32_t est = (uint32_t)t20_recip_tab[frac >> 15];
    uint32_t f   = est << 15;
    if (re == 0)       { f = (f >> 1) | (1u << 22); }
    else if (re == -1) { f = (f >> 2) | (1u << 21); re = 0; }
    return t20_u32_to_f32(s | ((uint32_t)re << 23) | f);
}

static inline float t20_arm_frecps_f32(float a, float b) {
    uint32_t xa = t20_f32_to_u32(a);
    uint32_t ua = xa & 0x7fffffffu;
    uint32_t ub = t20_f32_to_u32(b) & 0x7fffffffu;
    if (ua > 0x7f800000u) return t20_u32_to_f32(xa | 0x00400000u);
    if ((ua == 0x7f800000u && ub == 0u) || (ua == 0u && ub == 0x7f800000u)) {
        return 2.0f;
    }
    return fmaf(t20_fneg(a), b, 2.0f);
}

static __attribute__((noinline)) float t20_arm_recp2_slow(float d) {
    float r = t20_arm_frecpe_f32(d);
    r = r * t20_arm_frecps_f32(d, r);
    r = r * t20_arm_frecps_f32(d, r);
    return r;
}

ACNH_ALWAYS_INLINE float t20_arm_recp2(float d) {
    uint32_t x   = t20_f32_to_u32(d);
    uint32_t mag = x & 0x7fffffffu;
    if (__builtin_expect((mag - 0x00800000u) < 0x7e000000u, 1)) {
        uint32_t s   = x & 0x80000000u;
        uint32_t e   = mag >> 23;
        uint32_t re  = 253u - e;
        uint32_t est = (uint32_t)t20_recip_tab[(mag & 0x7fffffu) >> 15];
        float    r   = t20_u32_to_f32(s | (re << 23) | (est << 15));
        float    nd  = t20_fneg(d);
        r = r * fmaf(nd, r, 2.0f);
        r = r * fmaf(nd, r, 2.0f);
        return r;
    }
    return t20_arm_recp2_slow(d);
}

static inline float t20_arm_recp2_nz(float d) {
    float r = t20_arm_recp2(d);
    return (d == 0.0f) ? 0.0f : r;
}

// Forward declarations for Wave F native-buffer constraint solvers (defined below)
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(CLOTH_CHAIN_TEST)
static void t20_solve_030b59a0_nb(Cpu *c, ClothNativeBuf *nb);
#endif
static void hle_game_03098c50_nb(Cpu *c, ClothNativeBuf *nb);
static void hle_game_030c37a0_nb(Cpu *c, ClothNativeBuf *nb);
static void hle_game_030a2d30_nb(Cpu *c, ClothNativeBuf *nb);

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

void hle_game_0311ed90(Cpu *c) {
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

void hle_game_02f86e40(Cpu *c) {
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
    if (solve_fn == 0x030b59a0ull) {
        t20_solve_030b59a0_nb(c, nb);
        return;
    }
    if (solve_fn == 0x03098c50ull) {
        hle_game_03098c50_nb(c, nb);
        return;
    }
    if (solve_fn == 0x030c37a0ull) {
        hle_game_030c37a0_nb(c, nb);
        return;
    }
    if (solve_fn == 0x030a2d30ull) {
        hle_game_030a2d30_nb(c, nb);
        return;
    }
#endif
    if (nb != NULL) {
        cloth_nbuf_flush(c->mem, nb);
        nb->valid = 0u;
    }
    t20_call(c, solve_fn, ret_lr);
}

void hle_game_03124910_nb(Cpu *c, ClothNativeBuf *nb) {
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
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q5 + Wave Q8 Rank 2.3: Cloth Sub-Step & Iteration LOD strictly at exact 1/30s dt
    // (0 = full solver; 1 = 1 substep, max 2 iters; 2 = 1 substep, 1 iter, keeping Capsule +
    // LocalRange + 1 Stretch pass and skipping BendLink).
    uint32_t cloth_lod = acnh_perf_get_cloth_lod(rt_current_core(c));
    if (__builtin_expect(dt > (1.0f / 30.0f + 1e-4f), 0)) {
        cloth_lod = 0u;
    }
    if (__builtin_expect(cloth_lod >= 1u && substep_n > 1, 0)) {
        substep_n = 1;
    }
#endif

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
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t lod_max_iters = (cloth_lod >= 2u) ? 1u : ((cloth_lod == 1u) ? 2u : 0xffffffffu);
    if (__builtin_expect(iter_cnt > lod_max_iters, 0)) {
        iter_cnt = lod_max_iters;
    }
#endif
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

#ifndef GAME_HOT_HLE_STANDALONE
                        // LOD 2: skip secondary BendLink (0x030a2d30) & BendStiffness (0x030c37a0),
                        // keeping Capsule (-1) + LocalRange (0x030a94a0) + Stretch/StandardLink intact.
                        uint32_t vtbl     = m_ldp32(m, cs);
                        uint64_t solve_fn = m_ld64(m, vtbl + 56u);
                        if (__builtin_expect(
                                cloth_lod >= 2u &&
                                (solve_fn == 0x030a2d30ull || solve_fn == 0x030c37a0ull), 0)) {
                            list_cnt = (int32_t)m_ld32(m, list_cnt_ptr);
                            j++;
                            continue;
                        }
#endif

                        // Inline 0x03085de0(inst->0x278, inst, w24, cs, arg_w3, substep_n)
                        uint32_t disp_obj = m_ldp32(m, inst + 632u);
                        uint32_t fn_tbl   = m_ldp32(m, disp_obj + 24u);
                        uint64_t prep_fn  = m_ld64(m, fn_tbl + (uint32_t)((int64_t)(int32_t)w24 << 3));
                        t20_exec_prep_fn(c, prep_fn, inst, cs, arg_w3, substep_n, nb);

                        // Virtual call cs->vtable[7](cs, inst, w25) (direct-C for 0x030c35e0 & 0x030a94a0!)
#ifdef GAME_HOT_HLE_STANDALONE
                        uint32_t vtbl     = m_ldp32(m, cs);
                        uint64_t solve_fn = m_ld64(m, vtbl + 56u);
#endif
                        t20_exec_constraint_solve(c, solve_fn, cs, inst, w25, 0x03124ae8ull, nb);
                    }
                    list_cnt = (int32_t)m_ld32(m, list_cnt_ptr);
                    j++;
                } while (j < (int64_t)list_cnt);
                cur_iters = m_ld8(m, iter_ptr);
#ifndef GAME_HOT_HLE_STANDALONE
                if (__builtin_expect(cur_iters > lod_max_iters, 0)) {
                    cur_iters = lod_max_iters;
                }
#endif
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

void hle_game_03124910(Cpu *c) {
    hle_game_03124910_nb(c, NULL);
}

// ============================================================================
// 4. 0x031877e0: hclSimulateOperator::integrate (273 insns)
//    Inlines 0x030840c0 (7 insns), LIFO scratch alloc/free, monitor begin/end,
//    and the 4-lane Verlet particle integration loop (0-ULP bit-exact).
// ============================================================================

#ifdef __WIIU__
typedef uint32_t __attribute__((may_alias)) t20_u32a;

// 0-ULP bit-exact Paired-Singles Verlet integration loop over native-buffer particles [lo, hi).
// Matches exact non-fused IEEE-754 order:
//   p_new = (p_cur + (damp * (p_cur - p_prev))) + (dt2 * ((f + (mass * g)) * inv_mass))
static void t20_verlet_step_nb_ps(
    T20Vec4 *pos_nb, T20Vec4 *prev_nb, const ClothPData *pd_nb,
    T20Vec4 g, float damp, float dt2,
    const uint8_t *m, uint32_t forces_ptr, uint32_t skip_lifo,
    uint32_t lo, uint32_t hi) {
    if (lo >= hi) return;
    if ((((uintptr_t)pos_nb | (uintptr_t)prev_nb | (uintptr_t)pd_nb) & 7u) != 0u) {
        if (skip_lifo) {
            for (uint32_t i = lo; i < hi; i++) {
                float mass = pd_nb[i].mass, inv_mass = pd_nb[i].inv_mass;
                T20Vec4 p_cur = pos_nb[i], p_prev = prev_nb[i], p_new;
                p_new.x = (p_cur.x + (damp * (p_cur.x - p_prev.x))) + (dt2 * ((0.0f + (mass * g.x)) * inv_mass));
                p_new.y = (p_cur.y + (damp * (p_cur.y - p_prev.y))) + (dt2 * ((0.0f + (mass * g.y)) * inv_mass));
                p_new.z = (p_cur.z + (damp * (p_cur.z - p_prev.z))) + (dt2 * ((0.0f + (mass * g.z)) * inv_mass));
                p_new.w = (p_cur.w + (damp * (p_cur.w - p_prev.w))) + (dt2 * ((0.0f + (mass * g.w)) * inv_mass));
                pos_nb[i] = p_new;
                prev_nb[i] = p_cur;
            }
        } else {
            for (uint32_t i = lo; i < hi; i++) {
                uint32_t off = i << 4;
                float mass = pd_nb[i].mass, inv_mass = pd_nb[i].inv_mass;
                T20Vec4 f = m_ldv4(m, forces_ptr + off);
                T20Vec4 p_cur = pos_nb[i], p_prev = prev_nb[i], p_new;
                p_new.x = (p_cur.x + (damp * (p_cur.x - p_prev.x))) + (dt2 * ((f.x + (mass * g.x)) * inv_mass));
                p_new.y = (p_cur.y + (damp * (p_cur.y - p_prev.y))) + (dt2 * ((f.y + (mass * g.y)) * inv_mass));
                p_new.z = (p_cur.z + (damp * (p_cur.z - p_prev.z))) + (dt2 * ((f.z + (mass * g.z)) * inv_mass));
                p_new.w = (p_cur.w + (damp * (p_cur.w - p_prev.w))) + (dt2 * ((f.w + (mass * g.w)) * inv_mass));
                pos_nb[i] = p_new;
                prev_nb[i] = p_cur;
            }
        }
        return;
    }

    float __attribute__((aligned(16))) gbuf[6] = { g.x, g.y, g.z, g.w, 0.0f, 0.0f };
    if (skip_lifo) {
        T20Vec4 *pos = pos_nb + lo;
        T20Vec4 *prv = prev_nb + lo;
        const ClothPData *pd = pd_nb + lo;
        uint32_t cnt = hi - lo;
        double g0, g1, vz, pm, pc0, pc1, pp0, pp1, t0, t1;
        __asm__ volatile(
            "psq_l    %[g0],  0(%[gp]), 0, 0\n\t"
            "psq_l    %[g1],  8(%[gp]), 0, 0\n\t"
            "psq_l    %[vz], 16(%[gp]), 0, 0\n\t"
            "mtctr    %[cnt]\n\t"
            "1:\n\t"
            "psq_l    %[pm],  0(%[pd]),  0, 0\n\t"
            "psq_l    %[pc0], 0(%[pos]), 0, 0\n\t"
            "psq_l    %[pc1], 8(%[pos]), 0, 0\n\t"
            "psq_l    %[pp0], 0(%[prv]), 0, 0\n\t"
            "psq_l    %[pp1], 8(%[prv]), 0, 0\n\t"
            "psq_st   %[pc0], 0(%[prv]), 0, 0\n\t"
            "psq_st   %[pc1], 8(%[prv]), 0, 0\n\t"
            "ps_sub   %[t0],  %[pc0], %[pp0]\n\t"
            "ps_sub   %[t1],  %[pc1], %[pp1]\n\t"
            "ps_muls0 %[t0],  %[t0],  %[damp]\n\t"
            "ps_muls0 %[t1],  %[t1],  %[damp]\n\t"
            "ps_add   %[pc0], %[pc0], %[t0]\n\t"
            "ps_add   %[pc1], %[pc1], %[t1]\n\t"
            "ps_muls0 %[t0],  %[g0],  %[pm]\n\t"
            "ps_muls0 %[t1],  %[g1],  %[pm]\n\t"
            "ps_add   %[t0],  %[vz],  %[t0]\n\t"
            "ps_add   %[t1],  %[vz],  %[t1]\n\t"
            "ps_muls1 %[t0],  %[t0],  %[pm]\n\t"
            "ps_muls1 %[t1],  %[t1],  %[pm]\n\t"
            "ps_muls0 %[t0],  %[t0],  %[dt2]\n\t"
            "ps_muls0 %[t1],  %[t1],  %[dt2]\n\t"
            "ps_add   %[pc0], %[pc0], %[t0]\n\t"
            "ps_add   %[pc1], %[pc1], %[t1]\n\t"
            "psq_st   %[pc0], 0(%[pos]), 0, 0\n\t"
            "psq_st   %[pc1], 8(%[pos]), 0, 0\n\t"
            "addi     %[pos], %[pos], 16\n\t"
            "addi     %[prv], %[prv], 16\n\t"
            "addi     %[pd],  %[pd],  16\n\t"
            "bdnz     1b\n\t"
            : [pos] "+b"(pos), [prv] "+b"(prv), [pd] "+b"(pd),
              [g0] "=&f"(g0), [g1] "=&f"(g1), [vz] "=&f"(vz), [pm] "=&f"(pm),
              [pc0] "=&f"(pc0), [pc1] "=&f"(pc1), [pp0] "=&f"(pp0), [pp1] "=&f"(pp1),
              [t0] "=&f"(t0), [t1] "=&f"(t1)
            : [cnt] "r"(cnt), [gp] "b"(gbuf), [damp] "f"(damp), [dt2] "f"(dt2),
              "m"(gbuf)
            : "ctr", "memory"
        );
    } else {
        // Hoisted g0/g1 + interleaved LE->BE forces staging to hide stw->psq_l latency!
        float __attribute__((aligned(16))) fbuf[4];
        T20Vec4          *pos = &pos_nb[lo];
        T20Vec4          *prv = &prev_nb[lo];
        const ClothPData *pd  = &pd_nb[lo];
        const uint8_t    *fs  = m + forces_ptr + (lo << 4);
        uint32_t          cnt = hi - lo;
        uint32_t       w0, w1;
        double g0, g1, pm, pc0, pc1, pp0, pp1, f0, f1, t0, t1;
        __asm__ volatile(
            "psq_l    %[g0],  0(%[gp]),  0, 0\n\t"
            "psq_l    %[g1],  8(%[gp]),  0, 0\n\t"
            "mtctr    %[cnt]\n\t"
            "1:\n\t"
            "lwbrx    %[w0],  0, %[fs]\n\t"
            "lwbrx    %[w1],  %[fs], %[o4]\n\t"
            "stw      %[w0],  0(%[fp])\n\t"
            "stw      %[w1],  4(%[fp])\n\t"
            "lwbrx    %[w0],  %[fs], %[o8]\n\t"
            "lwbrx    %[w1],  %[fs], %[o12]\n\t"
            "stw      %[w0],  8(%[fp])\n\t"
            "stw      %[w1],  12(%[fp])\n\t"
            "addi     %[fs],  %[fs], 16\n\t"
            "psq_l    %[pm],  0(%[pd]),  0, 0\n\t"
            "psq_l    %[pc0], 0(%[pos]), 0, 0\n\t"
            "psq_l    %[pc1], 8(%[pos]), 0, 0\n\t"
            "psq_l    %[pp0], 0(%[prv]), 0, 0\n\t"
            "psq_l    %[pp1], 8(%[prv]), 0, 0\n\t"
            "psq_st   %[pc0], 0(%[prv]), 0, 0\n\t"
            "psq_st   %[pc1], 8(%[prv]), 0, 0\n\t"
            "ps_sub   %[pp0], %[pc0], %[pp0]\n\t"
            "ps_sub   %[pp1], %[pc1], %[pp1]\n\t"
            "ps_muls0 %[pp0], %[pp0], %[damp]\n\t"
            "ps_muls0 %[pp1], %[pp1], %[damp]\n\t"
            "ps_add   %[pc0], %[pc0], %[pp0]\n\t"
            "ps_add   %[pc1], %[pc1], %[pp1]\n\t"
            "ps_muls0 %[t0],  %[g0],  %[pm]\n\t"
            "ps_muls0 %[t1],  %[g1],  %[pm]\n\t"
            "psq_l    %[f0],  0(%[fp]),  0, 0\n\t"
            "psq_l    %[f1],  8(%[fp]),  0, 0\n\t"
            "ps_add   %[f0],  %[f0],  %[t0]\n\t"
            "ps_add   %[f1],  %[f1],  %[t1]\n\t"
            "ps_muls1 %[f0],  %[f0],  %[pm]\n\t"
            "ps_muls1 %[f1],  %[f1],  %[pm]\n\t"
            "ps_muls0 %[f0],  %[f0],  %[dt2]\n\t"
            "ps_muls0 %[f1],  %[f1],  %[dt2]\n\t"
            "ps_add   %[pc0], %[pc0], %[f0]\n\t"
            "ps_add   %[pc1], %[pc1], %[f1]\n\t"
            "psq_st   %[pc0], 0(%[pos]), 0, 0\n\t"
            "psq_st   %[pc1], 8(%[pos]), 0, 0\n\t"
            "addi     %[pos], %[pos], 16\n\t"
            "addi     %[prv], %[prv], 16\n\t"
            "addi     %[pd],  %[pd],  16\n\t"
            "bdnz     1b\n\t"
            : [pos] "+b"(pos), [prv] "+b"(prv), [pd] "+b"(pd), [fs] "+b"(fs),
              [w0] "=&r"(w0), [w1] "=&r"(w1),
              [g0] "=&f"(g0), [g1] "=&f"(g1), [pm] "=&f"(pm),
              [pc0] "=&f"(pc0), [pc1] "=&f"(pc1),
              [pp0] "=&f"(pp0), [pp1] "=&f"(pp1),
              [f0] "=&f"(f0), [f1] "=&f"(f1),
              [t0] "=&f"(t0), [t1] "=&f"(t1)
            : [cnt] "r"(cnt), [gp] "b"(gbuf), [fp] "b"(fbuf),
              [o4] "r"(4u), [o8] "r"(8u), [o12] "r"(12u),
              [damp] "f"(damp), [dt2] "f"(dt2), "m"(gbuf)
            : "ctr", "memory"
        );
    }
}
#endif

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(T20_CLOTH_SMP_TEST)
typedef struct {
    const uint8_t    *m;
    T20Vec4          *pos_nb;
    T20Vec4          *prev_nb;
    const ClothPData *pd_nb;
    T20Vec4           g;
    float             damp;
    float             dt2;
    uint32_t          forces_ptr;
    uint32_t          skip_lifo;
    uint32_t          bounds[3]; // [0]=0, [1]=mid (cache-line aligned), [2]=n
} T20IntegrateJob;

static void t20_integrate_c2_worker(Cpu *c, uint32_t slice_idx, void *user) {
    (void)c;
    const T20IntegrateJob *j = (const T20IntegrateJob *)user;
    uint32_t lo       = j->bounds[slice_idx];
    uint32_t hi       = j->bounds[slice_idx + 1u];
    T20Vec4 *pos_nb   = j->pos_nb;
    T20Vec4 *prev_nb  = j->prev_nb;
    const ClothPData *pd_nb = j->pd_nb;
    T20Vec4  g        = j->g;
    float    damp     = j->damp;
    float    dt2      = j->dt2;

#ifdef __WIIU__
    t20_verlet_step_nb_ps(pos_nb, prev_nb, pd_nb, g, damp, dt2,
                          j->m, j->forces_ptr, j->skip_lifo, lo, hi);
#else
    if (j->skip_lifo) {
        for (uint32_t i = lo; i < hi; i++) {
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
        const uint8_t *m = j->m;
        uint32_t f_ptr   = j->forces_ptr;
        for (uint32_t i = lo; i < hi; i++) {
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
#endif
}
#endif

void hle_game_031877e0_nb(Cpu *c, ClothNativeBuf *nb) {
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

        int fanned_int = 0;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(T20_CLOTH_SMP_TEST)
        if (__builtin_expect(n >= 24u && t12_amc_can_fanout_cloth(c) != 0u, 0)) {
            uint32_t mid = (n >> 1) & ~1u; // 32-byte PPC cache-line boundary (zero false sharing!)
            if (mid >= 12u && (n - mid) >= 12u) {
                T20IntegrateJob ijob;
                ijob.m          = m;
                ijob.pos_nb     = pos_nb;
                ijob.prev_nb    = prev_nb;
                ijob.pd_nb      = pd_nb;
                ijob.g          = g;
                ijob.damp       = damp;
                ijob.dt2        = dt2;
                ijob.forces_ptr = forces_ptr;
                ijob.skip_lifo  = (uint32_t)skip_lifo;
                ijob.bounds[0]  = 0u;
                ijob.bounds[1]  = mid;
                ijob.bounds[2]  = n;
                if (t12_amc_try_fanout_cloth_insts(c, 2u, t20_integrate_c2_worker, &ijob) != 0u) {
                    fanned_int = 1;
                }
            }
        }
#endif
        if (!fanned_int) {
#ifdef __WIIU__
            t20_verlet_step_nb_ps(pos_nb, prev_nb, pd_nb, g, damp, dt2,
                                  m, forces_ptr, (uint32_t)skip_lifo, 0u, n);
#else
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
#endif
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

void hle_game_031877e0(Cpu *c) {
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

    uint32_t edge_idx_arr  = m_ldp32(m, sd + edge_idx_off);
    uint32_t pdata_arr     = m_ldp32(m, sd + 64u);
    uint32_t edge_hdr_arr  = m_ldp32(m, sd + edge_hdr_off);
    uint32_t edge_list_arr = m_ldp32(m, sd + edge_list_off);
    uint32_t shdr_arr      = m_ldp32(m, sd + 496u);
    uint32_t bary_arr      = m_ldp32(m, sd + 480u);
    uint32_t pos_arr       = m_ldp32(m, inst + 32u);
    int8_t   col_l         = use_layer_filter ? (int8_t)m_ld8(m, collidable + 156u) : 0;

    T20Vec4  ab = {
        cap->end.x - cap->start.x,
        cap->end.y - cap->start.y,
        cap->end.z - cap->start.z,
        cap->end.w - cap->start.w,
    };
    float cap_rad  = cap->radius;
    float inv_lsq  = cap->inv_len_sq;
    int   cap_r_ok = (cap_rad >= 0.0f && cap_rad < 1e18f);

    for (int32_t i = 0; i < count; i++) {
        uint32_t p = (uint32_t)m_ld16(m, idx_arr + ((uint32_t)i << 1));
        if (use_layer_filter) {
            uint32_t rel = p - (uint32_t)layer_base_idx;
            int8_t   prt_l = (int8_t)m_ld8(m, layer_val_ptr + rel);
            if (col_l < prt_l) continue;
            if (m_ld8(m, layer_skip_ptr + rel) != 0u) continue;
        }

        uint32_t e_idx = (uint32_t)m_ld16(m, edge_idx_arr + (p << 1));
        if (e_idx == 0xffffu) continue;

        float    p_rad = m_ldf32(m, pdata_arr + (p << 4) + 8u);
        uint32_t ehdr  = edge_hdr_arr + e_idx * edge_hdr_str;
        uint32_t e_cnt = (uint32_t)m_ld8(m, ehdr + edge_hdr_cnt);
        if (e_cnt == 0u) continue;

        int   r_ok   = cap_r_ok && (p_rad >= 0.0f && p_rad < 1e18f);
        float sum_r  = cap_rad + p_rad;
        float thresh = r_ok ? ((sum_r * sum_r) * 1.01f + 1e-4f) : -1.0f;

        T20Vec4  v3     = m_ldv4(m, pos_arr + (p << 4));
        uint32_t e_base = (uint32_t)m_ld16(m, ehdr + 2u);
        uint32_t e_iter = 0u;
        do {
            uint32_t e_id     = (e_base + (e_iter & 0xffu)) & 0xffffu;
            uint32_t edge_ent = edge_list_arr + (e_id << 2);
            uint32_t v1_i     = (uint32_t)m_ld16(m, edge_ent);
            uint32_t s_idx    = (uint32_t)m_ld16(m, edge_ent + 2u);

            T20Vec4  v4    = m_ldv4(m, pos_arr + (v1_i << 4));
            uint32_t shdr  = shdr_arr + (s_idx << 2);
            uint32_t s_cnt = (uint32_t)m_ld8(m, shdr + 2u);
            if (s_cnt != 0u) {
                T20Vec4  e1     = { v4.x - v3.x, v4.y - v3.y, v4.z - v3.z, v4.w - v3.w };
                uint32_t b_base = (uint32_t)m_ld16(m, shdr);
                uint32_t s_iter = 0u;
                do {
                    uint32_t b_id = (b_base + (s_iter & 0xffu)) & 0xffffu;
                    float    bu   = m_ldf32(m, bary_arr + (b_id << 2));

                    T20Vec4 sp = {
                        v3.x + (e1.x * bu),
                        v3.y + (e1.y * bu),
                        v3.z + (e1.z * bu),
                        v3.w + (e1.w * bu),
                    };
                    T20Vec4 ap = {
                        sp.x - cap->start.x,
                        sp.y - cap->start.y,
                        sp.z - cap->start.z,
                        sp.w - cap->start.w,
                    };
                    float dot = ((ab.x * ap.x) + (ab.y * ap.y)) + (ab.z * ap.z);
                    float t   = inv_lsq * dot;
                    float tm  = t20_fmin(t, 1.0f);
                    t = (t < 0.0f) ? 0.0f : tm;

                    T20Vec4 diff = {
                        sp.x - (cap->start.x + (ab.x * t)),
                        sp.y - (cap->start.y + (ab.y * t)),
                        sp.z - (cap->start.z + (ab.z * t)),
                        sp.w - (cap->start.w + (ab.w * t)),
                    };
                    float dist2 = ((diff.x * diff.x) + (diff.y * diff.y)) + (diff.z * diff.z);
                    if (__builtin_expect(!(r_ok && dist2 > thresh), 0)) {
                        float inv_dist = t20_arm_rsqrt2_safe(dist2);
                        float dist     = dist2 * inv_dist;
                        float pen      = (dist - cap_rad) - p_rad;

                        if (pen < 0.0f) {
                            v3.x = v3.x - ((diff.x * inv_dist) * pen);
                            v3.y = v3.y - ((diff.y * inv_dist) * pen);
                            v3.z = v3.z - ((diff.z * inv_dist) * pen);
                            v3.w = v3.w - ((diff.w * inv_dist) * pen);
                            m_stv4(m, pos_arr + (p << 4), v3);
                        }
                    }
                    s_iter++;
                } while ((s_iter & 0xffu) < s_cnt);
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

#if (!defined(GAME_HOT_HLE_STANDALONE) || defined(CLOTH_CHAIN_TEST)) && \
    (!defined(GAME_HOT_HLE_STANDALONE) || defined(T20_CLOTH_SMP_TEST))
typedef struct {
    const uint8_t  *m;
    uint32_t        collidable;
    const uint16_t *pidx_list;
    ClothNativeBuf *nb;
    float           dt;
    uint32_t        bounds[3];
} T20CapsuleJob;

static void t20_capsule_c2_worker(Cpu *c, uint32_t slice_idx, void *user) {
    (void)c;
    const T20CapsuleJob *j = (const T20CapsuleJob *)user;
    uint32_t lo = j->bounds[slice_idx];
    uint32_t hi = j->bounds[slice_idx + 1u];
    if (hi > lo) {
        hle_game_03139f40_direct_nb(j->m, j->collidable, j->pidx_list + lo, hi - lo, j->nb, j->dt);
    }
}
#endif

void hle_game_03126500_nb(Cpu *c, ClothNativeBuf *nb) {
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
                int fanned_cap = 0;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(T20_CLOTH_SMP_TEST)
                if (__builtin_expect(cnt1 >= 16u && t12_amc_can_fanout_cloth(c) != 0u, 0)) {
                    uint32_t mid;
                    if (cnt1 >= 32u) {
                        mid = ((cnt1 >> 1) + 8u) & ~15u;
                        if (mid < 16u) mid = 16u;
                        if (mid > cnt1 - 16u) mid = cnt1 - 16u;
                    } else {
                        mid = cnt1 >> 1;
                    }
                    // Guarantee zero 32-byte PPC cache-line false sharing across nb->pos/prev[pidx]
                    if ((pidx_stack[mid] >> 1) == (pidx_stack[mid - 1u] >> 1)) {
                        mid++;
                    }
                    if (mid >= 8u && (cnt1 - mid) >= 7u) {
                        cloth_nbuf_ensure_valid(m, nb);
                        T20CapsuleJob cjob;
                        cjob.m          = m;
                        cjob.collidable = collidable;
                        cjob.pidx_list  = pidx_stack;
                        cjob.nb         = nb;
                        cjob.dt         = dt;
                        cjob.bounds[0]  = 0u;
                        cjob.bounds[1]  = mid;
                        cjob.bounds[2]  = cnt1;
                        if (t12_amc_try_fanout_cloth_insts(c, 2u, t20_capsule_c2_worker, &cjob) != 0u) {
                            fanned_cap = 1;
                        }
                    }
                }
#endif
                if (!fanned_cap) {
                    hle_game_03139f40_direct_nb(m, collidable, pidx_stack, cnt1, nb, dt);
                }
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

void hle_game_03126500(Cpu *c) {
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

static void t20_local_range_slice_nb(
    const uint8_t *m, T20Vec4 *pos_nb, T20Vec4 *prev_nb,
    uint32_t ent, uint32_t stride, uint32_t lo, uint32_t hi,
    uint32_t rpos_arr, uint32_t rpos_str, uint32_t norm_arr, uint32_t rnorm_str,
    uint32_t smode, int do_normal, int per_stiff, uint32_t upd_prev,
    float base_s, float eps,
    T20Vec4 col0, T20Vec4 col1, T20Vec4 col2, T20Vec4 col3)
{
#ifdef __WIIU__
    if (__builtin_expect((((uintptr_t)pos_nb) & 7u) == 0u &&
                         (!upd_prev || (((uintptr_t)prev_nb) & 7u) == 0u), 1)) {
        float __attribute__((aligned(16))) cols[16] = {
            col0.x, col0.y, col0.z, col0.w,
            col1.x, col1.y, col1.z, col1.w,
            col2.x, col2.y, col2.z, col2.w,
            col3.x, col3.y, col3.z, col3.w
        };
        float __attribute__((aligned(16))) eps2[2] = { eps, eps };
        float __attribute__((aligned(16))) rbuf[4], rnbuf[4], dbuf[4], refnbuf[4], refpbuf[4];
        t20_u32a *ru  = (t20_u32a *)rbuf;
        t20_u32a *rnu = (t20_u32a *)rnbuf;

        for (uint32_t i = lo; i < hi; i++, ent += stride) {
            uint32_t p_idx = (uint32_t)m_ld16(m, ent + 0x00u);
            uint32_t r_idx = (uint32_t)m_ld16(m, ent + 0x02u);
            float    max_d = m_ldf32(m, ent + 0x04u);
            float    eff_s = per_stiff ? (base_s * m_ldf32(m, ent + 0x10u)) : base_s;

            const uint8_t *rp_src = m + rpos_arr + rpos_str * r_idx;
            ru[0] = le_ld32(rp_src + 0u);
            ru[1] = le_ld32(rp_src + 4u);
            ru[2] = le_ld32(rp_src + 8u);
            ru[3] = le_ld32(rp_src + 12u);

            if (!do_normal) {
                float d2;
                double r0, r1, c0, c1, rp0, rp1, t0, t1, d0, d1;
                __asm__ volatile(
                    "psq_l    %[r0],  0(%[rb]), 0, 0\n\t"
                    "psq_l    %[r1],  8(%[rb]), 0, 0\n\t"
                    "psq_l    %[rp0], 48(%[cs]), 0, 0\n\t"
                    "psq_l    %[rp1], 56(%[cs]), 0, 0\n\t"
                    "psq_l    %[c0],  0(%[cs]),  0, 0\n\t"
                    "psq_l    %[c1],  8(%[cs]),  0, 0\n\t"
                    "ps_muls0 %[t0],  %[c0], %[r0]\n\t"
                    "ps_muls0 %[t1],  %[c1], %[r0]\n\t"
                    "ps_add   %[rp0], %[rp0], %[t0]\n\t"
                    "ps_add   %[rp1], %[rp1], %[t1]\n\t"
                    "psq_l    %[c0],  16(%[cs]), 0, 0\n\t"
                    "psq_l    %[c1],  24(%[cs]), 0, 0\n\t"
                    "ps_muls1 %[t0],  %[c0], %[r0]\n\t"
                    "ps_muls1 %[t1],  %[c1], %[r0]\n\t"
                    "ps_add   %[rp0], %[rp0], %[t0]\n\t"
                    "ps_add   %[rp1], %[rp1], %[t1]\n\t"
                    "psq_l    %[c0],  32(%[cs]), 0, 0\n\t"
                    "psq_l    %[c1],  40(%[cs]), 0, 0\n\t"
                    "ps_muls0 %[t0],  %[c0], %[r1]\n\t"
                    "ps_muls0 %[t1],  %[c1], %[r1]\n\t"
                    "ps_add   %[rp0], %[rp0], %[t0]\n\t"
                    "ps_add   %[rp1], %[rp1], %[t1]\n\t"
                    "psq_l    %[c0],  0(%[pp]), 0, 0\n\t"
                    "psq_l    %[c1],  8(%[pp]), 0, 0\n\t"
                    "psq_l    %[r0],  0(%[ep]), 0, 0\n\t"
                    "ps_sub   %[d0],  %[c0], %[rp0]\n\t"
                    "ps_sub   %[d1],  %[c1], %[rp1]\n\t"
                    "ps_add   %[d0],  %[r0], %[d0]\n\t"
                    "ps_add   %[d1],  %[r0], %[d1]\n\t"
                    "psq_st   %[d0],  0(%[db]), 0, 0\n\t"
                    "psq_st   %[d1],  8(%[db]), 0, 0\n\t"
                    "ps_mul   %[t0],  %[d0], %[d0]\n\t"
                    "ps_mul   %[t1],  %[d1], %[d1]\n\t"
                    "ps_sum0  %[t0],  %[t0], %[t0], %[t0]\n\t"
                    "ps_add   %[d2],  %[t0], %[t1]\n\t"
                    : [d2] "=&f"(d2), [r0] "=&f"(r0), [r1] "=&f"(r1),
                      [c0] "=&f"(c0), [c1] "=&f"(c1), [rp0] "=&f"(rp0), [rp1] "=&f"(rp1),
                      [t0] "=&f"(t0), [t1] "=&f"(t1), [d0] "=&f"(d0), [d1] "=&f"(d1)
                    : [rb] "b"(rbuf), [cs] "b"(cols), [pp] "b"(&pos_nb[p_idx]),
                      [ep] "b"(eps2), [db] "b"(dbuf)
                    : "memory"
                );
                float invd  = t20_arm_rsqrt1_safe(d2);
                float dist  = d2 * invd;
                float delta = t20_fmin(eff_s * (max_d - dist), 0.0f);
                if (!upd_prev) {
                    double p0, p1;
                    __asm__ volatile(
                        "psq_l    %[d0], 0(%[db]), 0, 0\n\t"
                        "psq_l    %[d1], 8(%[db]), 0, 0\n\t"
                        "psq_l    %[p0], 0(%[pp]), 0, 0\n\t"
                        "psq_l    %[p1], 8(%[pp]), 0, 0\n\t"
                        "ps_muls0 %[d0], %[d0], %[iv]\n\t"
                        "ps_muls0 %[d1], %[d1], %[iv]\n\t"
                        "ps_muls0 %[d0], %[d0], %[dl]\n\t"
                        "ps_muls0 %[d1], %[d1], %[dl]\n\t"
                        "ps_add   %[p0], %[p0], %[d0]\n\t"
                        "ps_add   %[p1], %[p1], %[d1]\n\t"
                        "psq_st   %[p0], 0(%[pp]), 0, 0\n\t"
                        "psq_st   %[p1], 8(%[pp]), 0, 0\n\t"
                        : [d0] "=&f"(d0), [d1] "=&f"(d1), [p0] "=&f"(p0), [p1] "=&f"(p1)
                        : [db] "b"(dbuf), [pp] "b"(&pos_nb[p_idx]),
                          [iv] "f"(invd), [dl] "f"(delta)
                        : "memory"
                    );
                } else {
                    double p0, p1, n0, n1, pr0, pr1;
                    __asm__ volatile(
                        "psq_l    %[d0],  0(%[db]),  0, 0\n\t"
                        "psq_l    %[d1],  8(%[db]),  0, 0\n\t"
                        "psq_l    %[p0],  0(%[pp]),  0, 0\n\t"
                        "psq_l    %[p1],  8(%[pp]),  0, 0\n\t"
                        "psq_l    %[pr0], 0(%[prp]), 0, 0\n\t"
                        "psq_l    %[pr1], 8(%[prp]), 0, 0\n\t"
                        "ps_muls0 %[d0],  %[d0], %[iv]\n\t"
                        "ps_muls0 %[d1],  %[d1], %[iv]\n\t"
                        "ps_muls0 %[d0],  %[d0], %[dl]\n\t"
                        "ps_muls0 %[d1],  %[d1], %[dl]\n\t"
                        "ps_add   %[n0],  %[p0], %[d0]\n\t"
                        "ps_add   %[n1],  %[p1], %[d1]\n\t"
                        "psq_st   %[n0],  0(%[pp]), 0, 0\n\t"
                        "psq_st   %[n1],  8(%[pp]), 0, 0\n\t"
                        "ps_sub   %[p0],  %[p0], %[pr0]\n\t"
                        "ps_sub   %[p1],  %[p1], %[pr1]\n\t"
                        "ps_sub   %[pr0], %[n0], %[p0]\n\t"
                        "ps_sub   %[pr1], %[n1], %[p1]\n\t"
                        "psq_st   %[pr0], 0(%[prp]), 0, 0\n\t"
                        "psq_st   %[pr1], 8(%[prp]), 0, 0\n\t"
                        : [d0] "=&f"(d0), [d1] "=&f"(d1), [p0] "=&f"(p0), [p1] "=&f"(p1),
                          [n0] "=&f"(n0), [n1] "=&f"(n1), [pr0] "=&f"(pr0), [pr1] "=&f"(pr1)
                        : [db] "b"(dbuf), [pp] "b"(&pos_nb[p_idx]), [prp] "b"(&prev_nb[p_idx]),
                          [iv] "f"(invd), [dl] "f"(delta)
                        : "memory"
                    );
                }
            } else if (smode == 0u) {
                float max_n = m_ldf32(m, ent + 0x08u);
                float min_n = m_ldf32(m, ent + 0x0cu);
                const uint8_t *rn_src = m + norm_arr + rnorm_str * r_idx;
                rnu[0] = le_ld32(rn_src + 0u);
                rnu[1] = le_ld32(rn_src + 4u);
                rnu[2] = le_ld32(rn_src + 8u);
                rnu[3] = le_ld32(rn_src + 12u);

                float d2;
                double r0, r1, c0, c1, rp0, rp1, t0, t1, d0, d1;
                __asm__ volatile(
                    "psq_l    %[r0],  0(%[rb]), 0, 0\n\t"
                    "psq_l    %[r1],  8(%[rb]), 0, 0\n\t"
                    "psq_l    %[rp0], 48(%[cs]), 0, 0\n\t"
                    "psq_l    %[rp1], 56(%[cs]), 0, 0\n\t"
                    "psq_l    %[c0],  0(%[cs]),  0, 0\n\t"
                    "psq_l    %[c1],  8(%[cs]),  0, 0\n\t"
                    "ps_muls0 %[t0],  %[c0], %[r0]\n\t"
                    "ps_muls0 %[t1],  %[c1], %[r0]\n\t"
                    "ps_add   %[rp0], %[rp0], %[t0]\n\t"
                    "ps_add   %[rp1], %[rp1], %[t1]\n\t"
                    "psq_l    %[c0],  16(%[cs]), 0, 0\n\t"
                    "psq_l    %[c1],  24(%[cs]), 0, 0\n\t"
                    "ps_muls1 %[t0],  %[c0], %[r0]\n\t"
                    "ps_muls1 %[t1],  %[c1], %[r0]\n\t"
                    "ps_add   %[rp0], %[rp0], %[t0]\n\t"
                    "ps_add   %[rp1], %[rp1], %[t1]\n\t"
                    "psq_l    %[c0],  32(%[cs]), 0, 0\n\t"
                    "psq_l    %[c1],  40(%[cs]), 0, 0\n\t"
                    "ps_muls0 %[t0],  %[c0], %[r1]\n\t"
                    "ps_muls0 %[t1],  %[c1], %[r1]\n\t"
                    "ps_add   %[rp0], %[rp0], %[t0]\n\t"
                    "ps_add   %[rp1], %[rp1], %[t1]\n\t"
                    "psq_l    %[c0],  0(%[pp]), 0, 0\n\t"
                    "psq_l    %[c1],  8(%[pp]), 0, 0\n\t"
                    "psq_l    %[r0],  0(%[ep]), 0, 0\n\t"
                    "ps_sub   %[d0],  %[c0], %[rp0]\n\t"
                    "ps_sub   %[d1],  %[c1], %[rp1]\n\t"
                    "ps_add   %[d0],  %[d0], %[r0]\n\t"
                    "ps_add   %[d1],  %[d1], %[r0]\n\t"
                    "psq_st   %[d0],  0(%[db]), 0, 0\n\t"
                    "psq_st   %[d1],  8(%[db]), 0, 0\n\t"
                    "ps_mul   %[t0],  %[d0], %[d0]\n\t"
                    "ps_mul   %[t1],  %[d1], %[d1]\n\t"
                    "ps_sum0  %[t0],  %[t0], %[t0], %[t0]\n\t"
                    "ps_add   %[d2],  %[t0], %[t1]\n\t"
                    // ref_n = ((c0*rn.x) + (c1*rn.y)) + (c2*rn.z)
                    "psq_l    %[r0],  0(%[rnb]), 0, 0\n\t"
                    "psq_l    %[r1],  8(%[rnb]), 0, 0\n\t"
                    "psq_l    %[c0],  0(%[cs]),  0, 0\n\t"
                    "psq_l    %[c1],  8(%[cs]),  0, 0\n\t"
                    "ps_muls0 %[rp0], %[c0], %[r0]\n\t"
                    "ps_muls0 %[rp1], %[c1], %[r0]\n\t"
                    "psq_l    %[c0],  16(%[cs]), 0, 0\n\t"
                    "psq_l    %[c1],  24(%[cs]), 0, 0\n\t"
                    "ps_muls1 %[t0],  %[c0], %[r0]\n\t"
                    "ps_muls1 %[t1],  %[c1], %[r0]\n\t"
                    "ps_add   %[rp0], %[rp0], %[t0]\n\t"
                    "ps_add   %[rp1], %[rp1], %[t1]\n\t"
                    "psq_l    %[c0],  32(%[cs]), 0, 0\n\t"
                    "psq_l    %[c1],  40(%[cs]), 0, 0\n\t"
                    "ps_muls0 %[t0],  %[c0], %[r1]\n\t"
                    "ps_muls0 %[t1],  %[c1], %[r1]\n\t"
                    "ps_add   %[rp0], %[rp0], %[t0]\n\t"
                    "ps_add   %[rp1], %[rp1], %[t1]\n\t"
                    "psq_st   %[rp0], 0(%[rfnb]), 0, 0\n\t"
                    "psq_st   %[rp1], 8(%[rfnb]), 0, 0\n\t"
                    : [d2] "=&f"(d2), [r0] "=&f"(r0), [r1] "=&f"(r1),
                      [c0] "=&f"(c0), [c1] "=&f"(c1), [rp0] "=&f"(rp0), [rp1] "=&f"(rp1),
                      [t0] "=&f"(t0), [t1] "=&f"(t1), [d0] "=&f"(d0), [d1] "=&f"(d1)
                    : [rb] "b"(rbuf), [rnb] "b"(rnbuf), [cs] "b"(cols),
                      [pp] "b"(&pos_nb[p_idx]), [ep] "b"(eps2),
                      [db] "b"(dbuf), [rfnb] "b"(refnbuf)
                    : "memory"
                );
                float invd  = t20_arm_rsqrt1_safe(d2);
                float dist  = d2 * invd;
                float c_sph = t20_fmin(eff_s * (max_d - dist), 0.0f);
                float ndist = c_sph + dist;
                float ndot;
                __asm__ volatile(
                    "psq_l    %[d0],  0(%[db]),   0, 0\n\t"
                    "psq_l    %[d1],  8(%[db]),   0, 0\n\t"
                    "ps_muls0 %[d0],  %[d0], %[iv]\n\t"
                    "ps_muls0 %[d1],  %[d1], %[iv]\n\t"
                    "psq_st   %[d0],  0(%[db]),   0, 0\n\t"
                    "psq_st   %[d1],  8(%[db]),   0, 0\n\t"
                    "psq_l    %[c0],  0(%[rfnb]), 0, 0\n\t"
                    "psq_l    %[c1],  8(%[rfnb]), 0, 0\n\t"
                    "ps_mul   %[t0],  %[c0], %[d0]\n\t"
                    "ps_mul   %[t1],  %[c1], %[d1]\n\t"
                    "ps_sum0  %[t0],  %[t0], %[t0], %[t0]\n\t"
                    "ps_add   %[nd],  %[t0], %[t1]\n\t"
                    : [nd] "=&f"(ndot), [d0] "=&f"(d0), [d1] "=&f"(d1),
                      [c0] "=&f"(c0), [c1] "=&f"(c1), [t0] "=&f"(t0), [t1] "=&f"(t1)
                    : [db] "b"(dbuf), [rfnb] "b"(refnbuf), [iv] "f"(invd)
                    : "memory"
                );
                float proj  = ndist * ndot;
                float c_min = t20_fmin(proj - min_n, 0.0f);
                float c_max = t20_fmin(max_n - proj, 0.0f);
                if (!upd_prev) {
                    double p0, p1, n0, n1;
                    __asm__ volatile(
                        "psq_l    %[p0], 0(%[pp]),   0, 0\n\t"
                        "psq_l    %[p1], 8(%[pp]),   0, 0\n\t"
                        "psq_l    %[d0], 0(%[db]),   0, 0\n\t"
                        "psq_l    %[d1], 8(%[db]),   0, 0\n\t"
                        "psq_l    %[c0], 0(%[rfnb]), 0, 0\n\t"
                        "psq_l    %[c1], 8(%[rfnb]), 0, 0\n\t"
                        "ps_muls0 %[d0], %[d0], %[csph]\n\t"
                        "ps_muls0 %[d1], %[d1], %[csph]\n\t"
                        "ps_add   %[n0], %[p0], %[d0]\n\t"
                        "ps_add   %[n1], %[p1], %[d1]\n\t"
                        "ps_muls0 %[t0], %[c0], %[cmin]\n\t"
                        "ps_muls0 %[t1], %[c1], %[cmin]\n\t"
                        "ps_sub   %[n0], %[n0], %[t0]\n\t"
                        "ps_sub   %[n1], %[n1], %[t1]\n\t"
                        "ps_muls0 %[t0], %[c0], %[cmax]\n\t"
                        "ps_muls0 %[t1], %[c1], %[cmax]\n\t"
                        "ps_add   %[n0], %[t0], %[n0]\n\t"
                        "ps_add   %[n1], %[t1], %[n1]\n\t"
                        "psq_st   %[n0], 0(%[pp]),   0, 0\n\t"
                        "psq_st   %[n1], 8(%[pp]),   0, 0\n\t"
                        : [p0] "=&f"(p0), [p1] "=&f"(p1), [d0] "=&f"(d0), [d1] "=&f"(d1),
                          [c0] "=&f"(c0), [c1] "=&f"(c1), [t0] "=&f"(t0), [t1] "=&f"(t1),
                          [n0] "=&f"(n0), [n1] "=&f"(n1)
                        : [pp] "b"(&pos_nb[p_idx]), [db] "b"(dbuf), [rfnb] "b"(refnbuf),
                          [csph] "f"(c_sph), [cmin] "f"(c_min), [cmax] "f"(c_max)
                        : "memory"
                    );
                } else {
                    double p0, p1, n0, n1, pr0, pr1;
                    __asm__ volatile(
                        "psq_l    %[p0],  0(%[pp]),   0, 0\n\t"
                        "psq_l    %[p1],  8(%[pp]),   0, 0\n\t"
                        "psq_l    %[pr0], 0(%[prp]),  0, 0\n\t"
                        "psq_l    %[pr1], 8(%[prp]),  0, 0\n\t"
                        "psq_l    %[d0],  0(%[db]),   0, 0\n\t"
                        "psq_l    %[d1],  8(%[db]),   0, 0\n\t"
                        "psq_l    %[c0],  0(%[rfnb]), 0, 0\n\t"
                        "psq_l    %[c1],  8(%[rfnb]), 0, 0\n\t"
                        "ps_muls0 %[d0],  %[d0], %[csph]\n\t"
                        "ps_muls0 %[d1],  %[d1], %[csph]\n\t"
                        "ps_add   %[n0],  %[p0], %[d0]\n\t"
                        "ps_add   %[n1],  %[p1], %[d1]\n\t"
                        "ps_muls0 %[t0],  %[c0], %[cmin]\n\t"
                        "ps_muls0 %[t1],  %[c1], %[cmin]\n\t"
                        "ps_sub   %[n0],  %[n0], %[t0]\n\t"
                        "ps_sub   %[n1],  %[n1], %[t1]\n\t"
                        "ps_muls0 %[t0],  %[c0], %[cmax]\n\t"
                        "ps_muls0 %[t1],  %[c1], %[cmax]\n\t"
                        "ps_add   %[n0],  %[t0], %[n0]\n\t"
                        "ps_add   %[n1],  %[t1], %[n1]\n\t"
                        "psq_st   %[n0],  0(%[pp]),   0, 0\n\t"
                        "psq_st   %[n1],  8(%[pp]),   0, 0\n\t"
                        "ps_sub   %[p0],  %[p0], %[pr0]\n\t"
                        "ps_sub   %[p1],  %[p1], %[pr1]\n\t"
                        "ps_sub   %[pr0], %[n0], %[p0]\n\t"
                        "ps_sub   %[pr1], %[n1], %[p1]\n\t"
                        "psq_st   %[pr0], 0(%[prp]),  0, 0\n\t"
                        "psq_st   %[pr1], 8(%[prp]),  0, 0\n\t"
                        : [p0] "=&f"(p0), [p1] "=&f"(p1), [d0] "=&f"(d0), [d1] "=&f"(d1),
                          [c0] "=&f"(c0), [c1] "=&f"(c1), [t0] "=&f"(t0), [t1] "=&f"(t1),
                          [n0] "=&f"(n0), [n1] "=&f"(n1), [pr0] "=&f"(pr0), [pr1] "=&f"(pr1)
                        : [pp] "b"(&pos_nb[p_idx]), [prp] "b"(&prev_nb[p_idx]),
                          [db] "b"(dbuf), [rfnb] "b"(refnbuf),
                          [csph] "f"(c_sph), [cmin] "f"(c_min), [cmax] "f"(c_max)
                        : "memory"
                    );
                }
            } else {
                // smode == 1u
                float max_n = m_ldf32(m, ent + 0x08u);
                float min_n = m_ldf32(m, ent + 0x0cu);
                const uint8_t *rn_src = m + norm_arr + rnorm_str * r_idx;
                rnu[0] = le_ld32(rn_src + 0u);
                rnu[1] = le_ld32(rn_src + 4u);
                rnu[2] = le_ld32(rn_src + 8u);
                rnu[3] = le_ld32(rn_src + 12u);

                float ndot;
                double r0, r1, c0, c1, rp0, rp1, rn0, rn1, t0, t1;
                __asm__ volatile(
                    "psq_l    %[r0],  0(%[rb]), 0, 0\n\t"
                    "psq_l    %[r1],  8(%[rb]), 0, 0\n\t"
                    "psq_l    %[rp0], 48(%[cs]), 0, 0\n\t"
                    "psq_l    %[rp1], 56(%[cs]), 0, 0\n\t"
                    "psq_l    %[c0],  0(%[cs]),  0, 0\n\t"
                    "psq_l    %[c1],  8(%[cs]),  0, 0\n\t"
                    "ps_muls0 %[t0],  %[c0], %[r0]\n\t"
                    "ps_muls0 %[t1],  %[c1], %[r0]\n\t"
                    "ps_add   %[rp0], %[rp0], %[t0]\n\t"
                    "ps_add   %[rp1], %[rp1], %[t1]\n\t"
                    "psq_l    %[c0],  16(%[cs]), 0, 0\n\t"
                    "psq_l    %[c1],  24(%[cs]), 0, 0\n\t"
                    "ps_muls1 %[t0],  %[c0], %[r0]\n\t"
                    "ps_muls1 %[t1],  %[c1], %[r0]\n\t"
                    "ps_add   %[rp0], %[rp0], %[t0]\n\t"
                    "ps_add   %[rp1], %[rp1], %[t1]\n\t"
                    "psq_l    %[c0],  32(%[cs]), 0, 0\n\t"
                    "psq_l    %[c1],  40(%[cs]), 0, 0\n\t"
                    "ps_muls0 %[t0],  %[c0], %[r1]\n\t"
                    "ps_muls0 %[t1],  %[c1], %[r1]\n\t"
                    "ps_add   %[rp0], %[rp0], %[t0]\n\t"
                    "ps_add   %[rp1], %[rp1], %[t1]\n\t"
                    "psq_st   %[rp0], 0(%[rfpb]), 0, 0\n\t"
                    "psq_st   %[rp1], 8(%[rfpb]), 0, 0\n\t"
                    "psq_l    %[r0],  0(%[rnb]), 0, 0\n\t"
                    "psq_l    %[r1],  8(%[rnb]), 0, 0\n\t"
                    "psq_l    %[c0],  0(%[cs]),  0, 0\n\t"
                    "psq_l    %[c1],  8(%[cs]),  0, 0\n\t"
                    "ps_muls0 %[rn0], %[c0], %[r0]\n\t"
                    "ps_muls0 %[rn1], %[c1], %[r0]\n\t"
                    "psq_l    %[c0],  16(%[cs]), 0, 0\n\t"
                    "psq_l    %[c1],  24(%[cs]), 0, 0\n\t"
                    "ps_muls1 %[t0],  %[c0], %[r0]\n\t"
                    "ps_muls1 %[t1],  %[c1], %[r0]\n\t"
                    "ps_add   %[rn0], %[rn0], %[t0]\n\t"
                    "ps_add   %[rn1], %[rn1], %[t1]\n\t"
                    "psq_l    %[c0],  32(%[cs]), 0, 0\n\t"
                    "psq_l    %[c1],  40(%[cs]), 0, 0\n\t"
                    "ps_muls0 %[t0],  %[c0], %[r1]\n\t"
                    "ps_muls0 %[t1],  %[c1], %[r1]\n\t"
                    "ps_add   %[rn0], %[rn0], %[t0]\n\t"
                    "ps_add   %[rn1], %[rn1], %[t1]\n\t"
                    "psq_st   %[rn0], 0(%[rfnb]), 0, 0\n\t"
                    "psq_st   %[rn1], 8(%[rfnb]), 0, 0\n\t"
                    "psq_l    %[c0],  0(%[pp]), 0, 0\n\t"
                    "psq_l    %[c1],  8(%[pp]), 0, 0\n\t"
                    "ps_sub   %[t0],  %[c0], %[rp0]\n\t"
                    "ps_sub   %[t1],  %[c1], %[rp1]\n\t"
                    "ps_mul   %[t0],  %[rn0], %[t0]\n\t"
                    "ps_mul   %[t1],  %[rn1], %[t1]\n\t"
                    "ps_sum0  %[t0],  %[t0], %[t0], %[t0]\n\t"
                    "ps_add   %[nd],  %[t0], %[t1]\n\t"
                    : [nd] "=&f"(ndot), [r0] "=&f"(r0), [r1] "=&f"(r1),
                      [c0] "=&f"(c0), [c1] "=&f"(c1), [rp0] "=&f"(rp0), [rp1] "=&f"(rp1),
                      [rn0] "=&f"(rn0), [rn1] "=&f"(rn1), [t0] "=&f"(t0), [t1] "=&f"(t1)
                    : [rb] "b"(rbuf), [rnb] "b"(rnbuf), [cs] "b"(cols),
                      [pp] "b"(&pos_nb[p_idx]), [rfpb] "b"(refpbuf), [rfnb] "b"(refnbuf)
                    : "memory"
                );
                float c_min = t20_fmin(eff_s * (ndot - min_n), 0.0f);
                float c_max = t20_fmin(eff_s * (max_n - ndot), 0.0f);
                float t2;
                double d0, d1;
                __asm__ volatile(
                    "psq_l    %[rp0], 0(%[rfpb]), 0, 0\n\t"
                    "psq_l    %[rp1], 8(%[rfpb]), 0, 0\n\t"
                    "psq_l    %[rn0], 0(%[rfnb]), 0, 0\n\t"
                    "psq_l    %[rn1], 8(%[rfnb]), 0, 0\n\t"
                    "psq_l    %[c0],  0(%[pp]),   0, 0\n\t"
                    "psq_l    %[c1],  8(%[pp]),   0, 0\n\t"
                    "psq_l    %[r0],  0(%[ep]),   0, 0\n\t"
                    "ps_muls0 %[t0],  %[rn0], %[nd]\n\t"
                    "ps_muls0 %[t1],  %[rn1], %[nd]\n\t"
                    "ps_add   %[t0],  %[rp0], %[t0]\n\t"
                    "ps_add   %[t1],  %[rp1], %[t1]\n\t"
                    "ps_sub   %[d0],  %[c0],  %[t0]\n\t"
                    "ps_sub   %[d1],  %[c1],  %[t1]\n\t"
                    "ps_add   %[d0],  %[r0],  %[d0]\n\t"
                    "ps_add   %[d1],  %[r0],  %[d1]\n\t"
                    "psq_st   %[d0],  0(%[db]), 0, 0\n\t"
                    "psq_st   %[d1],  8(%[db]), 0, 0\n\t"
                    "ps_mul   %[t0],  %[d0], %[d0]\n\t"
                    "ps_mul   %[t1],  %[d1], %[d1]\n\t"
                    "ps_sum0  %[t0],  %[t0], %[t0], %[t0]\n\t"
                    "ps_add   %[t2],  %[t0], %[t1]\n\t"
                    : [t2] "=&f"(t2), [rp0] "=&f"(rp0), [rp1] "=&f"(rp1),
                      [rn0] "=&f"(rn0), [rn1] "=&f"(rn1), [c0] "=&f"(c0), [c1] "=&f"(c1),
                      [r0] "=&f"(r0), [t0] "=&f"(t0), [t1] "=&f"(t1), [d0] "=&f"(d0), [d1] "=&f"(d1)
                    : [rfpb] "b"(refpbuf), [rfnb] "b"(refnbuf), [pp] "b"(&pos_nb[p_idx]),
                      [ep] "b"(eps2), [db] "b"(dbuf), [nd] "f"(ndot)
                    : "memory"
                );
                float invt   = t20_arm_rsqrt1_safe(t2);
                float tdist  = t2 * invt;
                float c_tang = t20_fmin(eff_s * (max_d - tdist), 0.0f);
                if (!upd_prev) {
                    double n0, n1;
                    __asm__ volatile(
                        "psq_l    %[c0],  0(%[pp]),   0, 0\n\t"
                        "psq_l    %[c1],  8(%[pp]),   0, 0\n\t"
                        "psq_l    %[d0],  0(%[db]),   0, 0\n\t"
                        "psq_l    %[d1],  8(%[db]),   0, 0\n\t"
                        "psq_l    %[rn0], 0(%[rfnb]), 0, 0\n\t"
                        "psq_l    %[rn1], 8(%[rfnb]), 0, 0\n\t"
                        "ps_muls0 %[d0],  %[d0], %[ivt]\n\t"
                        "ps_muls0 %[d1],  %[d1], %[ivt]\n\t"
                        "ps_muls0 %[d0],  %[d0], %[ctg]\n\t"
                        "ps_muls0 %[d1],  %[d1], %[ctg]\n\t"
                        "ps_add   %[n0],  %[c0], %[d0]\n\t"
                        "ps_add   %[n1],  %[c1], %[d1]\n\t"
                        "ps_muls0 %[t0],  %[rn0], %[cmin]\n\t"
                        "ps_muls0 %[t1],  %[rn1], %[cmin]\n\t"
                        "ps_sub   %[n0],  %[n0], %[t0]\n\t"
                        "ps_sub   %[n1],  %[n1], %[t1]\n\t"
                        "ps_muls0 %[t0],  %[rn0], %[cmax]\n\t"
                        "ps_muls0 %[t1],  %[rn1], %[cmax]\n\t"
                        "ps_add   %[n0],  %[t0], %[n0]\n\t"
                        "ps_add   %[n1],  %[t1], %[n1]\n\t"
                        "psq_st   %[n0],  0(%[pp]),   0, 0\n\t"
                        "psq_st   %[n1],  8(%[pp]),   0, 0\n\t"
                        : [c0] "=&f"(c0), [c1] "=&f"(c1), [d0] "=&f"(d0), [d1] "=&f"(d1),
                          [rn0] "=&f"(rn0), [rn1] "=&f"(rn1), [t0] "=&f"(t0), [t1] "=&f"(t1),
                          [n0] "=&f"(n0), [n1] "=&f"(n1)
                        : [pp] "b"(&pos_nb[p_idx]), [db] "b"(dbuf), [rfnb] "b"(refnbuf),
                          [ivt] "f"(invt), [ctg] "f"(c_tang), [cmin] "f"(c_min), [cmax] "f"(c_max)
                        : "memory"
                    );
                } else {
                    double n0, n1, pr0, pr1;
                    __asm__ volatile(
                        "psq_l    %[c0],  0(%[pp]),   0, 0\n\t"
                        "psq_l    %[c1],  8(%[pp]),   0, 0\n\t"
                        "psq_l    %[pr0], 0(%[prp]),  0, 0\n\t"
                        "psq_l    %[pr1], 8(%[prp]),  0, 0\n\t"
                        "psq_l    %[d0],  0(%[db]),   0, 0\n\t"
                        "psq_l    %[d1],  8(%[db]),   0, 0\n\t"
                        "psq_l    %[rn0], 0(%[rfnb]), 0, 0\n\t"
                        "psq_l    %[rn1], 8(%[rfnb]), 0, 0\n\t"
                        "ps_muls0 %[d0],  %[d0], %[ivt]\n\t"
                        "ps_muls0 %[d1],  %[d1], %[ivt]\n\t"
                        "ps_muls0 %[d0],  %[d0], %[ctg]\n\t"
                        "ps_muls0 %[d1],  %[d1], %[ctg]\n\t"
                        "ps_add   %[n0],  %[c0], %[d0]\n\t"
                        "ps_add   %[n1],  %[c1], %[d1]\n\t"
                        "ps_muls0 %[t0],  %[rn0], %[cmin]\n\t"
                        "ps_muls0 %[t1],  %[rn1], %[cmin]\n\t"
                        "ps_sub   %[n0],  %[n0], %[t0]\n\t"
                        "ps_sub   %[n1],  %[n1], %[t1]\n\t"
                        "ps_muls0 %[t0],  %[rn0], %[cmax]\n\t"
                        "ps_muls0 %[t1],  %[rn1], %[cmax]\n\t"
                        "ps_add   %[n0],  %[t0], %[n0]\n\t"
                        "ps_add   %[n1],  %[t1], %[n1]\n\t"
                        "psq_st   %[n0],  0(%[pp]),   0, 0\n\t"
                        "psq_st   %[n1],  8(%[pp]),   0, 0\n\t"
                        "ps_sub   %[c0],  %[c0], %[pr0]\n\t"
                        "ps_sub   %[c1],  %[c1], %[pr1]\n\t"
                        "ps_sub   %[pr0], %[n0], %[c0]\n\t"
                        "ps_sub   %[pr1], %[n1], %[c1]\n\t"
                        "psq_st   %[pr0], 0(%[prp]),  0, 0\n\t"
                        "psq_st   %[pr1], 8(%[prp]),  0, 0\n\t"
                        : [c0] "=&f"(c0), [c1] "=&f"(c1), [d0] "=&f"(d0), [d1] "=&f"(d1),
                          [rn0] "=&f"(rn0), [rn1] "=&f"(rn1), [t0] "=&f"(t0), [t1] "=&f"(t1),
                          [n0] "=&f"(n0), [n1] "=&f"(n1), [pr0] "=&f"(pr0), [pr1] "=&f"(pr1)
                        : [pp] "b"(&pos_nb[p_idx]), [prp] "b"(&prev_nb[p_idx]),
                          [db] "b"(dbuf), [rfnb] "b"(refnbuf),
                          [ivt] "f"(invt), [ctg] "f"(c_tang), [cmin] "f"(c_min), [cmax] "f"(c_max)
                        : "memory"
                    );
                }
            }
        }
        return;
    }
#endif

    for (uint32_t i = lo; i < hi; i++, ent += stride) {
        uint32_t p_idx = (uint32_t)m_ld16(m, ent + 0x00u);
        uint32_t r_idx = (uint32_t)m_ld16(m, ent + 0x02u);
        float    max_d = m_ldf32(m, ent + 0x04u);
        float    eff_s = per_stiff ? (base_s * m_ldf32(m, ent + 0x10u)) : base_s;

        T20Vec4 r_raw  = m_ldv4(m, rpos_arr + rpos_str * r_idx);
        T20Vec4 ref_p  = t20_lr_xform_pt(col0, col1, col2, col3, r_raw);

        T20Vec4 p = pos_nb[p_idx];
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
        } else if (smode == 0u) {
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

        pos_nb[p_idx] = new_p;
        if (upd_prev) {
            T20Vec4 prev = prev_nb[p_idx];
            T20Vec4 new_prev = {
                new_p.x - (p.x - prev.x), new_p.y - (p.y - prev.y),
                new_p.z - (p.z - prev.z), new_p.w - (p.w - prev.w)
            };
            prev_nb[p_idx] = new_prev;
        }
    }
}

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(T20_CLOTH_SMP_TEST)
typedef struct {
    const uint8_t *m;
    T20Vec4       *pos_nb;
    T20Vec4       *prev_nb;
    uint32_t       ent_arr;
    uint32_t       ent_stride;
    uint32_t       rpos_arr;
    uint32_t       rpos_stride;
    uint32_t       norm_arr;
    uint32_t       rnorm_str;
    uint32_t       shape_mode;
    int            do_normal;
    int            per_stiff;
    uint32_t       upd_prev;
    float          base_stiff;
    float          eps;
    T20Vec4        col0, col1, col2, col3;
    uint32_t       bounds[3];
} T20LocalRangeJob;

static void t20_local_range_c2_worker(Cpu *c, uint32_t slice_idx, void *user) {
    (void)c;
    const T20LocalRangeJob *j = (const T20LocalRangeJob *)user;
    uint32_t lo = j->bounds[slice_idx];
    uint32_t hi = j->bounds[slice_idx + 1u];
    t20_local_range_slice_nb(
        j->m, j->pos_nb, j->prev_nb,
        j->ent_arr + lo * j->ent_stride, j->ent_stride, lo, hi,
        j->rpos_arr, j->rpos_stride, j->norm_arr, j->rnorm_str,
        j->shape_mode, j->do_normal, j->per_stiff, j->upd_prev,
        j->base_stiff, j->eps, j->col0, j->col1, j->col2, j->col3);
}
#endif

void hle_game_030a94a0_nb(Cpu *c, ClothNativeBuf *nb) {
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

            int fanned_lr = 0;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(T20_CLOTH_SMP_TEST)
            if (__builtin_expect(use_nb && count >= 16 && n_nb <= CLOTH_NBUF_MAX &&
                                 t12_amc_can_fanout_cloth(c) != 0u, 0)) {
                uint32_t ucnt = (uint32_t)count;
                uint32_t mid  = (ucnt >> 1) & ~1u;
                // 128-bit 32-byte cache-line bitmask across [0..CLOTH_NBUF_MAX) proves zero
                // particle overlap AND zero false sharing between Half A [0..mid) and Half B [mid..ucnt)!
                uint64_t lo_cl[2] = { 0ull, 0ull };
                int disjoint = 1;
                uint32_t e_scan = ent_arr;
                for (uint32_t i = 0u; i < mid; i++, e_scan += ent_stride) {
                    uint32_t pi = (uint32_t)m_ld16(m, e_scan);
                    if (pi >= n_nb) { disjoint = 0; break; }
                    uint32_t cl = pi >> 1;
                    lo_cl[cl >> 6] |= (1ull << (cl & 63u));
                }
                if (disjoint) {
                    for (uint32_t i = mid; i < ucnt; i++, e_scan += ent_stride) {
                        uint32_t pi = (uint32_t)m_ld16(m, e_scan);
                        if (pi >= n_nb) { disjoint = 0; break; }
                        uint32_t cl = pi >> 1;
                        if ((lo_cl[cl >> 6] & (1ull << (cl & 63u))) != 0ull) {
                            disjoint = 0;
                            break;
                        }
                    }
                }
                if (disjoint) {
                    T20LocalRangeJob ljob;
                    ljob.m           = m;
                    ljob.pos_nb      = pos_nb;
                    ljob.prev_nb     = prev_nb;
                    ljob.ent_arr     = ent_arr;
                    ljob.ent_stride  = ent_stride;
                    ljob.rpos_arr    = rpos_arr;
                    ljob.rpos_stride = rpos_stride;
                    ljob.norm_arr    = norm_arr;
                    ljob.rnorm_str   = rnorm_str;
                    ljob.shape_mode  = shape_mode;
                    ljob.do_normal   = do_normal;
                    ljob.per_stiff   = per_stiff;
                    ljob.upd_prev    = upd_prev;
                    ljob.base_stiff  = base_stiff;
                    ljob.eps         = eps;
                    ljob.col0        = col0;
                    ljob.col1        = col1;
                    ljob.col2        = col2;
                    ljob.col3        = col3;
                    ljob.bounds[0]   = 0u;
                    ljob.bounds[1]   = mid;
                    ljob.bounds[2]   = ucnt;
                    if (t12_amc_try_fanout_cloth_insts(c, 2u, t20_local_range_c2_worker, &ljob) != 0u) {
                        fanned_lr = 1;
                    }
                }
            }
#endif
            if (!fanned_lr) {
                int all_in_nb = 0;
                if (use_nb) {
                    all_in_nb = 1;
                    uint32_t e_chk = ent_arr;
                    for (int32_t i = 0; i < count; i++, e_chk += ent_stride) {
                        if ((uint32_t)m_ld16(m, e_chk) >= n_nb) {
                            all_in_nb = 0;
                            break;
                        }
                    }
                }
                if (all_in_nb) {
                    t20_local_range_slice_nb(
                        m, pos_nb, prev_nb, ent_arr, ent_stride, 0u, (uint32_t)count,
                        rpos_arr, rpos_stride, norm_arr, rnorm_str,
                        shape_mode, do_normal, per_stiff, upd_prev,
                        base_stiff, eps, col0, col1, col2, col3);
                } else {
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

void hle_game_030a94a0(Cpu *c) {
    hle_game_030a94a0_nb(c, NULL);
}

// ============================================================================
// 5b2. Wave F Bug #2 — Native-Buffer Solvers for Non-Standard Constraints:
//      - 0x030b59a0: hclStretchLinkConstraintSet::solve (91 insns, _nb direct-C)
//      - 0x03098c50: hclTransitionConstraintSet::solve (33 insns) +
//                    0x03099110/0x03098ce0/0x03099510/0x03099940 (253/265 insns)
//      - 0x030c37a0: hclBendStiffnessConstraintSet::solve (133i + 0x030c39c0/0x030c3c40)
//      - 0x030a2d30: hclBendLinkConstraintSet::solve (117 insns)
// ============================================================================

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(CLOTH_CHAIN_TEST)
static void t20_solve_030b59a0_nb(Cpu *c, ClothNativeBuf *nb) {
    float stiff_scale = t20_v_get_f32(c, 0u);
    if (stiff_scale <= 0.0f) {
        return;
    }

    uint8_t *m        = c->mem;
    uint32_t cs       = (uint32_t)c->x[0];
    uint32_t sim_data = (uint32_t)c->x[1];
    uint32_t pos_base = m_ldp32(m, sim_data + 0x20u);

    uint32_t ms_key_va = m_ldp32(m, 0x0432a848u);
    uint64_t ms        = t20_tls_get(c, m_ld16(m, ms_key_va), 0x030b59d8ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t20_monitor_begin(c, ms, 0x03955332ull, 0x030b59f0ull);
    }

    int32_t cnt = (int32_t)m_ld32(m, cs + 0x30u);
    if (cnt >= 1) {
        int      use_nb = cloth_nbuf_matches(m, nb, sim_data);
        T20Vec4 *pos_nb = NULL;
        uint32_t n_nb   = 0u;
        if (use_nb) {
            cloth_nbuf_ensure_valid(m, nb);
            pos_nb = nb->pos;
            n_nb   = nb->num_parts;
        }

        uint32_t ent = m_ldp32(m, cs + 0x28u);
#ifdef __WIIU__
        int ps_ok = use_nb && ((((uintptr_t)pos_nb) & 7u) == 0u);
        float __attribute__((aligned(16))) dbuf[4];
#endif
        for (int32_t i = 0; i < cnt; i++, ent += 0x0cu) {
            uint32_t idx0     = (uint32_t)m_ld16(m, ent + 0u);
            uint32_t idx1     = (uint32_t)m_ld16(m, ent + 2u);
            float    rest_len = m_ldf32(m, ent + 4u);
            float    stiff    = m_ldf32(m, ent + 8u);

            int in_nb0 = use_nb && (idx0 < n_nb);
            int in_nb1 = use_nb && (idx1 < n_nb);
#ifdef __WIIU__
            if (__builtin_expect(ps_ok && in_nb0 && in_nb1, 1)) {
                float d2;
                double a0, a1, b0, b1, d0, d1, t0, t1;
                __asm__ volatile(
                    "psq_l   %[a0], 0(%[pa]), 0, 0\n\t"
                    "psq_l   %[a1], 8(%[pa]), 0, 0\n\t"
                    "psq_l   %[b0], 0(%[pb]), 0, 0\n\t"
                    "psq_l   %[b1], 8(%[pb]), 0, 0\n\t"
                    "ps_sub  %[d0], %[b0], %[a0]\n\t"
                    "ps_sub  %[d1], %[b1], %[a1]\n\t"
                    "psq_st  %[d0], 0(%[db]), 0, 0\n\t"
                    "psq_st  %[d1], 8(%[db]), 0, 0\n\t"
                    "ps_mul  %[t0], %[d0], %[d0]\n\t"
                    "ps_mul  %[t1], %[d1], %[d1]\n\t"
                    "ps_sum0 %[t0], %[t0], %[t0], %[t0]\n\t"
                    "ps_add  %[d2], %[t0], %[t1]\n\t"
                    : [d2] "=&f"(d2), [a0] "=&f"(a0), [a1] "=&f"(a1),
                      [b0] "=&f"(b0), [b1] "=&f"(b1), [d0] "=&f"(d0), [d1] "=&f"(d1),
                      [t0] "=&f"(t0), [t1] "=&f"(t1)
                    : [pa] "b"(&pos_nb[idx0]), [pb] "b"(&pos_nb[idx1]), [db] "b"(dbuf)
                    : "memory"
                );
                float inv = t20_arm_rsqrt1_safe(d2);
                float len = d2 * inv;
                float df  = t20_fmin(rest_len - len, 0.0f);
                float sc  = stiff_scale * (df * stiff);
                __asm__ volatile(
                    "psq_l    %[d0], 0(%[db]), 0, 0\n\t"
                    "psq_l    %[d1], 8(%[db]), 0, 0\n\t"
                    "psq_l    %[b0], 0(%[pb]), 0, 0\n\t"
                    "psq_l    %[b1], 8(%[pb]), 0, 0\n\t"
                    "ps_muls0 %[d0], %[d0], %[iv]\n\t"
                    "ps_muls0 %[d1], %[d1], %[iv]\n\t"
                    "ps_muls0 %[d0], %[d0], %[sc]\n\t"
                    "ps_muls0 %[d1], %[d1], %[sc]\n\t"
                    "ps_add   %[b0], %[b0], %[d0]\n\t"
                    "ps_add   %[b1], %[b1], %[d1]\n\t"
                    "psq_st   %[b0], 0(%[pb]), 0, 0\n\t"
                    "psq_st   %[b1], 8(%[pb]), 0, 0\n\t"
                    : [d0] "=&f"(d0), [d1] "=&f"(d1), [b0] "=&f"(b0), [b1] "=&f"(b1)
                    : [db] "b"(dbuf), [pb] "b"(&pos_nb[idx1]), [iv] "f"(inv), [sc] "f"(sc)
                    : "memory"
                );
                continue;
            }
#endif
            T20Vec4 a = in_nb0 ? pos_nb[idx0] : m_ldv4(m, pos_base + (idx0 << 4));
            T20Vec4 b = in_nb1 ? pos_nb[idx1] : m_ldv4(m, pos_base + (idx1 << 4));

            T20Vec4 d = { b.x - a.x, b.y - a.y, b.z - a.z, b.w - a.w };
            float d2  = ((d.x * d.x) + (d.y * d.y)) + (d.z * d.z);
            float inv = t20_arm_rsqrt1_safe(d2);
            float len = d2 * inv;
            float df  = t20_fmin(rest_len - len, 0.0f);
            float sc  = stiff_scale * (df * stiff);

            T20Vec4 out = {
                b.x + (sc * (d.x * inv)),
                b.y + (sc * (d.y * inv)),
                b.z + (sc * (d.z * inv)),
                b.w + (sc * (d.w * inv))
            };
            if (in_nb1) {
                pos_nb[idx1] = out;
            } else {
                m_stv4(m, pos_base + (idx1 << 4), out);
            }
        }
        if (use_nb) {
            nb->pos_dirty = 1u;
        }
    }

    if (__builtin_expect(ms != 0ull, 0)) {
        t20_monitor_end(c, ms, 0x0396dc87ull, 0x030b5aacull);
    }
}
#endif

static void t20_transition_solve_core(
    Cpu *c, uint32_t cs, uint32_t sim_data, uint32_t ref_buf, uint32_t tr_state,
    int upd_prev, ClothNativeBuf *nb)
{
    uint8_t *m          = c->mem;
    float    stiff_scale = t20_v_get_f32(c, 0u);
    uint32_t mode        = m_ld32(m, tr_state + 0x40u);
    if (mode == 0u) {
        return;
    }
    if (!(stiff_scale > 0.0f) && ((mode | 1u) == 3u)) {
        return;
    }

    uint32_t ms_key_va = m_ldp32(m, 0x0432a848u);
    uint64_t ms        = t20_tls_get(c, m_ld16(m, ms_key_va), 0x03099168ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t20_monitor_begin(c, ms, 0x0399b62cull, 0x03099180ull); // "TtTransition Constraints"
    }

    float   inv_stiff = t20_arm_recp2(stiff_scale);
    float   cur_time  = m_ldf32(m, tr_state + 0x28u);
    int32_t cnt       = (int32_t)m_ld32(m, cs + 0x30u);

    if (cnt >= 1 && mode >= 1u && mode <= 3u) {
        int      use_nb    = cloth_nbuf_matches(m, nb, sim_data);
        T20Vec4 *pos_nb    = NULL;
        T20Vec4 *prev_nb   = NULL;
        uint32_t n_nb      = 0u;
        uint32_t pos_base  = m_ldp32(m, sim_data + 0x20u);
        uint32_t prev_base = m_ldp32(m, sim_data + 0x30u);
        if (use_nb) {
            cloth_nbuf_ensure_valid(m, nb);
            pos_nb  = nb->pos;
            prev_nb = nb->prev;
            n_nb    = nb->num_parts;
        }

        uint32_t ent_base    = m_ldp32(m, cs + 0x28u);
        uint32_t rpos_base   = m_ldp32(m, ref_buf + 0x18u);
        uint32_t rpos_stride = (uint32_t)m_ld8(m, ref_buf + 0x24u);
        T20Vec4  col0        = m_ldv4(m, ref_buf + 0x90u);
        T20Vec4  col1        = m_ldv4(m, ref_buf + 0xa0u);
        T20Vec4  col2        = m_ldv4(m, ref_buf + 0xb0u);
        T20Vec4  col3        = m_ldv4(m, ref_buf + 0xc0u);

        if (mode == 1u) {
            for (int32_t i = 0; i < cnt; i++) {
                uint32_t ent   = ent_base + ((uint32_t)i << 4);
                uint32_t p_idx = (uint32_t)m_ld16(m, ent + 0u);
                uint32_t r_idx = (uint32_t)m_ld16(m, ent + 2u);
                T20Vec4  r_raw = m_ldv4(m, rpos_base + rpos_stride * r_idx);
                T20Vec4  tgt   = t20_lr_xform_pt(col0, col1, col2, col3, r_raw);
                if (use_nb && p_idx < n_nb) {
                    pos_nb[p_idx] = tgt;
                } else {
                    m_stv4(m, pos_base + (p_idx << 4), tgt);
                }
            }
            if (use_nb) nb->pos_dirty = 1u;
        } else if (mode == 3u) {
            float dur     = m_ldf32(m, cs + 0x40u);
            float inv_dur = t20_arm_recp2(dur);
            float scale_t = inv_stiff * inv_dur;
            float zero_c  = m_ldf32(m, m_ldp32(m, 0x043275e0u) + 0x50u);
            int   wrote_prev = 0;

            for (int32_t i = 0; i < cnt; i++) {
                uint32_t ent   = ent_base + ((uint32_t)i << 4);
                uint32_t p_idx = (uint32_t)m_ld16(m, ent + 0u);
                uint32_t r_idx = (uint32_t)m_ld16(m, ent + 2u);
                T20Vec4  r_raw = m_ldv4(m, rpos_base + rpos_stride * r_idx);
                T20Vec4  tgt   = t20_lr_xform_pt(col0, col1, col2, col3, r_raw);
                float    elap  = cur_time - m_ldf32(m, ent + 8u);

                if (elap <= zero_c) {
                    if (use_nb && p_idx < n_nb) {
                        pos_nb[p_idx] = tgt;
                    } else {
                        m_stv4(m, pos_base + (p_idx << 4), tgt);
                    }
                    continue;
                }
                if (elap >= dur) {
                    break;
                }

                int     in_nb = use_nb && (p_idx < n_nb);
                T20Vec4 p     = in_nb ? pos_nb[p_idx] : m_ldv4(m, pos_base + (p_idx << 4));
                T20Vec4 diff  = { p.x - tgt.x, p.y - tgt.y, p.z - tgt.z, p.w - tgt.w };
                float   d2    = ((diff.x * diff.x) + (diff.y * diff.y)) + (diff.z * diff.z);
                float   invd  = t20_arm_rsqrt2_safe(d2);
                float   dist  = (d2 <= 0.0f) ? 0.0f : (d2 * invd);
                float   lim   = scale_t * (elap * m_ldf32(m, ent + 0x0cu));

                if (dist > lim) {
                    float inv_dist = t20_arm_recp2(dist);
                    float fac      = (lim - dist) * inv_dist;
                    T20Vec4 new_p  = {
                        p.x + (diff.x * fac), p.y + (diff.y * fac),
                        p.z + (diff.z * fac), p.w + (diff.w * fac)
                    };
                    if (in_nb) {
                        pos_nb[p_idx] = new_p;
                        if (upd_prev) {
                            T20Vec4 pv = prev_nb[p_idx];
                            T20Vec4 np = {
                                new_p.x - (p.x - pv.x), new_p.y - (p.y - pv.y),
                                new_p.z - (p.z - pv.z), new_p.w - (p.w - pv.w)
                            };
                            prev_nb[p_idx] = np;
                            wrote_prev = 1;
                        }
                    } else {
                        uint32_t poff = p_idx << 4;
                        m_stv4(m, pos_base + poff, new_p);
                        if (upd_prev) {
                            T20Vec4 pv = m_ldv4(m, prev_base + poff);
                            T20Vec4 np = {
                                new_p.x - (p.x - pv.x), new_p.y - (p.y - pv.y),
                                new_p.z - (p.z - pv.z), new_p.w - (p.w - pv.w)
                            };
                            m_stv4(m, prev_base + poff, np);
                        }
                    }
                }
            }
            if (use_nb) {
                nb->pos_dirty = 1u;
                if (wrote_prev) nb->prev_dirty = 1u;
            }
        } else {
            // mode == 2u
            float    dur        = m_ldf32(m, cs + 0x38u);
            float    inv_dur    = t20_arm_recp2(dur);
            float    scale_t    = inv_stiff * inv_dur;
            float    zero_c     = m_ldf32(m, m_ldp32(m, 0x043275e0u) + 0x50u);
            uint32_t init_d_arr = m_ldp32(m, tr_state + 0x18u);
            int      wrote_prev = 0;

            for (int32_t i = 0; i < cnt; i++) {
                uint32_t ent   = ent_base + ((uint32_t)i << 4);
                uint32_t p_idx = (uint32_t)m_ld16(m, ent + 0u);
                uint32_t r_idx = (uint32_t)m_ld16(m, ent + 2u);
                T20Vec4  r_raw = m_ldv4(m, rpos_base + rpos_stride * r_idx);
                T20Vec4  tgt   = t20_lr_xform_pt(col0, col1, col2, col3, r_raw);
                int      in_nb = use_nb && (p_idx < n_nb);
                T20Vec4  p     = in_nb ? pos_nb[p_idx] : m_ldv4(m, pos_base + (p_idx << 4));
                T20Vec4  diff  = { p.x - tgt.x, p.y - tgt.y, p.z - tgt.z, p.w - tgt.w };
                float    d2    = ((diff.x * diff.x) + (diff.y * diff.y)) + (diff.z * diff.z);
                float    invd  = t20_arm_rsqrt2_safe(d2);
                float    dist  = (d2 <= 0.0f) ? 0.0f : (d2 * invd);
                float    elap  = cur_time - m_ldf32(m, ent + 4u);

                if (elap <= zero_c) {
                    m_stf32(m, init_d_arr + (p_idx << 2), dist);
                    continue;
                }
                if (elap >= dur) {
                    if (in_nb) {
                        pos_nb[p_idx] = tgt;
                    } else {
                        m_stv4(m, pos_base + (p_idx << 4), tgt);
                    }
                    continue;
                }

                float init_d = m_ldf32(m, init_d_arr + (p_idx << 2));
                float t_rem  = inv_stiff - (scale_t * elap);
                float lim    = init_d * t_rem;
                if (dist > lim) {
                    float inv_dist = t20_arm_recp2(dist);
                    float fac      = (lim - dist) * inv_dist;
                    T20Vec4 new_p  = {
                        p.x + (diff.x * fac), p.y + (diff.y * fac),
                        p.z + (diff.z * fac), p.w + (diff.w * fac)
                    };
                    if (in_nb) {
                        pos_nb[p_idx] = new_p;
                        if (upd_prev) {
                            T20Vec4 pv = prev_nb[p_idx];
                            T20Vec4 np = {
                                new_p.x - (p.x - pv.x), new_p.y - (p.y - pv.y),
                                new_p.z - (p.z - pv.z), new_p.w - (p.w - pv.w)
                            };
                            prev_nb[p_idx] = np;
                            wrote_prev = 1;
                        }
                    } else {
                        uint32_t poff = p_idx << 4;
                        m_stv4(m, pos_base + poff, new_p);
                        if (upd_prev) {
                            T20Vec4 pv = m_ldv4(m, prev_base + poff);
                            T20Vec4 np = {
                                new_p.x - (p.x - pv.x), new_p.y - (p.y - pv.y),
                                new_p.z - (p.z - pv.z), new_p.w - (p.w - pv.w)
                            };
                            m_stv4(m, prev_base + poff, np);
                        }
                    }
                }
            }
            if (use_nb) {
                nb->pos_dirty = 1u;
                if (wrote_prev) nb->prev_dirty = 1u;
            }
        }
    }

    if (__builtin_expect(ms != 0ull, 0)) {
        t20_monitor_end(c, ms, 0x0396dc87ull, 0x030994ecull); // "Et"
    }
}

static void hle_game_03098c50_nb(Cpu *c, ClothNativeBuf *nb) {
    const uint8_t *m  = c->mem;
    uint32_t cs       = (uint32_t)c->x[0];
    uint32_t sim_data = (uint32_t)c->x[1];
    uint32_t upd_prev = (uint32_t)c->x[2] & 1u;

    uint32_t cloth_inst = m_ldp32(m, sim_data + 0x270u);
    uint32_t bufs       = m_ldp32(m, cloth_inst + 0x20u);
    int32_t  ref_idx    = (int32_t)m_ld32(m, cs + 0x48u);
    uint32_t ref_obj    = m_ldp32(m, bufs + ((uint32_t)ref_idx << 3));
    int32_t  buf_idx    = (int32_t)m_ld32(m, ref_obj + 0x110u);
    uint32_t ref_buf    = m_ldp32(m, bufs + ((uint32_t)buf_idx << 3));

    uint32_t tr_state = 0u;
    int32_t  n_states = (int32_t)m_ld32(m, sim_data + 0x160u);
    if (n_states >= 1) {
        uint32_t arr = m_ldp32(m, sim_data + 0x158u);
        uint32_t key = m_ld32(m, cs + 0x20u);
        for (int32_t i = 0; i < n_states; i++) {
            uint32_t ent = arr + ((uint32_t)i << 4);
            if (m_ld32(m, ent) == key) {
                tr_state = m_ldp32(m, ent + 8u);
                break;
            }
        }
    }

    t20_transition_solve_core(c, cs, sim_data, ref_buf, tr_state, (int)upd_prev, nb);
}

void hle_game_03098c50(Cpu *c) {
    hle_game_03098c50_nb(c, NULL);
}

void hle_game_03099110(Cpu *c) {
    t20_transition_solve_core(
        c, (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2], (uint32_t)c->x[3], 0, NULL);
}

void hle_game_03098ce0(Cpu *c) {
    t20_transition_solve_core(
        c, (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2], (uint32_t)c->x[3], 1, NULL);
}

void hle_game_03099510(Cpu *c) {
    t20_transition_solve_core(
        c, (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2], (uint32_t)c->x[3], 1, NULL);
}

void hle_game_03099940(Cpu *c) {
    t20_transition_solve_core(
        c, (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2], (uint32_t)c->x[3], 0, NULL);
}

static void hle_game_030c37a0_nb(Cpu *c, ClothNativeBuf *nb) {
    float stiff_scale = t20_v_get_f32(c, 0u);
    if (stiff_scale <= 0.0f) {
        return;
    }

    uint8_t *m            = c->mem;
    uint32_t cs           = (uint32_t)c->x[0];
    uint32_t sim_data     = (uint32_t)c->x[1];
    uint32_t sd           = m_ldp32(m, sim_data + 0x18u);
    uint32_t pos_base     = m_ldp32(m, sim_data + 0x20u);
    uint32_t pdata_base   = m_ldp32(m, sd + 0x40u);
    uint8_t  use_rest     = m_ld8(m, cs + 0x3du);

    uint32_t ms_key_va = m_ldp32(m, 0x0432a848u);
    uint64_t ms        = t20_tls_get(c, m_ld16(m, ms_key_va), 0x030c37e4ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        if (use_rest != 0u) {
            t20_monitor_begin(c, ms, 0x0394f96full, 0x030c3800ull);
        } else {
            t20_monitor_begin(c, ms, 0x0395f149ull, 0x030c3880ull);
        }
    }

    int32_t cnt = (int32_t)m_ld32(m, cs + 0x30u);
    if (cnt >= 1) {
        int         use_nb   = cloth_nbuf_matches(m, nb, sim_data);
        T20Vec4    *pos_nb   = NULL;
        ClothPData *pd_nb    = NULL;
        uint32_t    n_nb     = 0u;
        if (use_nb) {
            cloth_nbuf_ensure_valid(m, nb);
            pos_nb = nb->pos;
            pd_nb  = nb->pdata;
            n_nb   = nb->num_parts;
        }

        uint32_t ent = m_ldp32(m, cs + 0x28u);
#ifdef __WIIU__
        int ps_ok = use_nb && ((((uintptr_t)pos_nb) & 7u) == 0u);
#endif
        if (use_rest == 0u) {
            for (int32_t k = 0; k < cnt; k++, ent += 0x20u) {
                uint32_t i0 = (uint32_t)m_ld16(m, ent + 0x18u);
                uint32_t i1 = (uint32_t)m_ld16(m, ent + 0x1au);
                uint32_t i2 = (uint32_t)m_ld16(m, ent + 0x1cu);
                uint32_t i3 = (uint32_t)m_ld16(m, ent + 0x1eu);

                float w0 = m_ldf32(m, ent + 0x00u);
                float w1 = m_ldf32(m, ent + 0x04u);
                float w2 = m_ldf32(m, ent + 0x08u);
                float w3 = m_ldf32(m, ent + 0x0cu);
                float bs = m_ldf32(m, ent + 0x10u);

                int nb0 = use_nb && (i0 < n_nb);
                int nb1 = use_nb && (i1 < n_nb);
                int nb2 = use_nb && (i2 < n_nb);
                int nb3 = use_nb && (i3 < n_nb);

#ifdef __WIIU__
                if (__builtin_expect(ps_ok && nb0 && nb1 && nb2 && nb3, 1)) {
                    float eff = stiff_scale * bs;
                    float c0  = pd_nb[i0].inv_mass * (w0 * eff);
                    float c1  = pd_nb[i1].inv_mass * (w1 * eff);
                    float c2  = (w2 * eff) * pd_nb[i2].inv_mass;
                    float c3  = (w3 * eff) * pd_nb[i3].inv_mass;
                    double s0, s1, t0, t1, q0, q1;
                    __asm__ volatile(
                        // sum = (((p0*w0) + (p1*w1)) + (p2*w2)) + (p3*w3)
                        "psq_l    %[q0], 0(%[p0]), 0, 0\n\t"
                        "psq_l    %[q1], 8(%[p0]), 0, 0\n\t"
                        "ps_muls0 %[s0], %[q0], %[w0]\n\t"
                        "ps_muls0 %[s1], %[q1], %[w0]\n\t"
                        "psq_l    %[t0], 0(%[p1]), 0, 0\n\t"
                        "psq_l    %[t1], 8(%[p1]), 0, 0\n\t"
                        "ps_muls0 %[t0], %[t0], %[w1]\n\t"
                        "ps_muls0 %[t1], %[t1], %[w1]\n\t"
                        "ps_add   %[s0], %[s0], %[t0]\n\t"
                        "ps_add   %[s1], %[s1], %[t1]\n\t"
                        "psq_l    %[t0], 0(%[p2]), 0, 0\n\t"
                        "psq_l    %[t1], 8(%[p2]), 0, 0\n\t"
                        "ps_muls0 %[t0], %[t0], %[w2]\n\t"
                        "ps_muls0 %[t1], %[t1], %[w2]\n\t"
                        "ps_add   %[s0], %[s0], %[t0]\n\t"
                        "ps_add   %[s1], %[s1], %[t1]\n\t"
                        "psq_l    %[t0], 0(%[p3]), 0, 0\n\t"
                        "psq_l    %[t1], 8(%[p3]), 0, 0\n\t"
                        "ps_muls0 %[t0], %[t0], %[w3]\n\t"
                        "ps_muls0 %[t1], %[t1], %[w3]\n\t"
                        "ps_add   %[s0], %[s0], %[t0]\n\t"
                        "ps_add   %[s1], %[s1], %[t1]\n\t"
                        // p0 += sum * c0
                        "ps_muls0 %[t0], %[s0], %[c0]\n\t"
                        "ps_muls0 %[t1], %[s1], %[c0]\n\t"
                        "ps_add   %[q0], %[q0], %[t0]\n\t"
                        "ps_add   %[q1], %[q1], %[t1]\n\t"
                        "psq_st   %[q0], 0(%[p0]), 0, 0\n\t"
                        "psq_st   %[q1], 8(%[p0]), 0, 0\n\t"
                        // p1 += sum * c1 (reload p1 in case i1 == i0)
                        "psq_l    %[q0], 0(%[p1]), 0, 0\n\t"
                        "psq_l    %[q1], 8(%[p1]), 0, 0\n\t"
                        "ps_muls0 %[t0], %[s0], %[c1]\n\t"
                        "ps_muls0 %[t1], %[s1], %[c1]\n\t"
                        "ps_add   %[q0], %[q0], %[t0]\n\t"
                        "ps_add   %[q1], %[q1], %[t1]\n\t"
                        "psq_st   %[q0], 0(%[p1]), 0, 0\n\t"
                        "psq_st   %[q1], 8(%[p1]), 0, 0\n\t"
                        // p2 = (sum * c2) + p2
                        "psq_l    %[q0], 0(%[p2]), 0, 0\n\t"
                        "psq_l    %[q1], 8(%[p2]), 0, 0\n\t"
                        "ps_muls0 %[t0], %[s0], %[c2]\n\t"
                        "ps_muls0 %[t1], %[s1], %[c2]\n\t"
                        "ps_add   %[q0], %[t0], %[q0]\n\t"
                        "ps_add   %[q1], %[t1], %[q1]\n\t"
                        "psq_st   %[q0], 0(%[p2]), 0, 0\n\t"
                        "psq_st   %[q1], 8(%[p2]), 0, 0\n\t"
                        // p3 = (sum * c3) + p3
                        "psq_l    %[q0], 0(%[p3]), 0, 0\n\t"
                        "psq_l    %[q1], 8(%[p3]), 0, 0\n\t"
                        "ps_muls0 %[t0], %[s0], %[c3]\n\t"
                        "ps_muls0 %[t1], %[s1], %[c3]\n\t"
                        "ps_add   %[q0], %[t0], %[q0]\n\t"
                        "ps_add   %[q1], %[t1], %[q1]\n\t"
                        "psq_st   %[q0], 0(%[p3]), 0, 0\n\t"
                        "psq_st   %[q1], 8(%[p3]), 0, 0\n\t"
                        : [s0] "=&f"(s0), [s1] "=&f"(s1),
                          [t0] "=&f"(t0), [t1] "=&f"(t1),
                          [q0] "=&f"(q0), [q1] "=&f"(q1)
                        : [p0] "b"(&pos_nb[i0]), [p1] "b"(&pos_nb[i1]),
                          [p2] "b"(&pos_nb[i2]), [p3] "b"(&pos_nb[i3]),
                          [w0] "f"(w0), [w1] "f"(w1), [w2] "f"(w2), [w3] "f"(w3),
                          [c0] "f"(c0), [c1] "f"(c1), [c2] "f"(c2), [c3] "f"(c3)
                        : "memory"
                    );
                    continue;
                }
#endif

                T20Vec4 p0 = nb0 ? pos_nb[i0] : m_ldv4(m, pos_base + (i0 << 4));
                T20Vec4 p1 = nb1 ? pos_nb[i1] : m_ldv4(m, pos_base + (i1 << 4));
                T20Vec4 p2 = nb2 ? pos_nb[i2] : m_ldv4(m, pos_base + (i2 << 4));
                T20Vec4 p3 = nb3 ? pos_nb[i3] : m_ldv4(m, pos_base + (i3 << 4));

                float im0 = nb0 ? pd_nb[i0].inv_mass : m_ldf32(m, pdata_base + (i0 << 4) + 4u);
                float im1 = nb1 ? pd_nb[i1].inv_mass : m_ldf32(m, pdata_base + (i1 << 4) + 4u);
                float im2 = nb2 ? pd_nb[i2].inv_mass : m_ldf32(m, pdata_base + (i2 << 4) + 4u);
                float im3 = nb3 ? pd_nb[i3].inv_mass : m_ldf32(m, pdata_base + (i3 << 4) + 4u);

                float eff = stiff_scale * bs;
                T20Vec4 sum = {
                    (((p0.x * w0) + (p1.x * w1)) + (p2.x * w2)) + (p3.x * w3),
                    (((p0.y * w0) + (p1.y * w1)) + (p2.y * w2)) + (p3.y * w3),
                    (((p0.z * w0) + (p1.z * w1)) + (p2.z * w2)) + (p3.z * w3),
                    (((p0.w * w0) + (p1.w * w1)) + (p2.w * w2)) + (p3.w * w3)
                };

                float c0 = im0 * (w0 * eff);
                T20Vec4 o0 = { p0.x + (sum.x * c0), p0.y + (sum.y * c0), p0.z + (sum.z * c0), p0.w + (sum.w * c0) };
                if (nb0) pos_nb[i0] = o0; else m_stv4(m, pos_base + (i0 << 4), o0);

                float c1 = im1 * (w1 * eff);
                T20Vec4 q1 = nb1 ? pos_nb[i1] : m_ldv4(m, pos_base + (i1 << 4));
                T20Vec4 o1 = { q1.x + (sum.x * c1), q1.y + (sum.y * c1), q1.z + (sum.z * c1), q1.w + (sum.w * c1) };
                if (nb1) pos_nb[i1] = o1; else m_stv4(m, pos_base + (i1 << 4), o1);

                float c2 = (w2 * eff) * im2;
                T20Vec4 q2 = nb2 ? pos_nb[i2] : m_ldv4(m, pos_base + (i2 << 4));
                T20Vec4 o2 = { (sum.x * c2) + q2.x, (sum.y * c2) + q2.y, (sum.z * c2) + q2.z, (sum.w * c2) + q2.w };
                if (nb2) pos_nb[i2] = o2; else m_stv4(m, pos_base + (i2 << 4), o2);

                float c3 = (w3 * eff) * im3;
                T20Vec4 q3 = nb3 ? pos_nb[i3] : m_ldv4(m, pos_base + (i3 << 4));
                T20Vec4 o3 = { (sum.x * c3) + q3.x, (sum.y * c3) + q3.y, (sum.z * c3) + q3.z, (sum.w * c3) + q3.w };
                if (nb3) pos_nb[i3] = o3; else m_stv4(m, pos_base + (i3 << 4), o3);
            }
        } else {
            uint8_t clamp_curv  = m_ld8(m, cs + 0x3cu);
            float   max_curv_sq = m_ldf32(m, cs + 0x38u);
            float   zero_c      = m_ldf32(m, m_ldp32(m, 0x043275e0u) + 0x50u);
#ifdef __WIIU__
            float __attribute__((aligned(16))) n0buf[4], n1buf[4], navgbuf[4];
#endif

            for (int32_t k = 0; k < cnt; k++, ent += 0x20u) {
                uint32_t i0 = (uint32_t)m_ld16(m, ent + 0x18u);
                uint32_t i1 = (uint32_t)m_ld16(m, ent + 0x1au);
                uint32_t i2 = (uint32_t)m_ld16(m, ent + 0x1cu);
                uint32_t i3 = (uint32_t)m_ld16(m, ent + 0x1eu);

                int nb0 = use_nb && (i0 < n_nb);
                int nb1 = use_nb && (i1 < n_nb);
                int nb2 = use_nb && (i2 < n_nb);
                int nb3 = use_nb && (i3 < n_nb);

#ifdef __WIIU__
                if (__builtin_expect(ps_ok && nb0 && nb1 && nb2 && nb3, 1)) {
                    float n0_sq, n1_sq, e32_sq;
                    double p2a, p2b, e32a, e32b, eb0, eb1, c0, c1, t0, t1;
                    __asm__ volatile(
                        "psq_l      %[p2a],  0(%[p2]), 0, 0\n\t"
                        "psq_l      %[p2b],  8(%[p2]), 0, 0\n\t"
                        "psq_l      %[t0],   0(%[p3]), 0, 0\n\t"
                        "psq_l      %[t1],   8(%[p3]), 0, 0\n\t"
                        "ps_sub     %[e32a], %[t0], %[p2a]\n\t"
                        "ps_sub     %[e32b], %[t1], %[p2b]\n\t"
                        // e32_sq = (e32.z*e32.z) + ((e32.x*e32.x) + (e32.y*e32.y))
                        "ps_mul     %[t0],   %[e32a], %[e32a]\n\t"
                        "ps_mul     %[t1],   %[e32b], %[e32b]\n\t"
                        "ps_sum0    %[t0],   %[t0], %[t0], %[t0]\n\t"
                        "ps_add     %[es],   %[t1], %[t0]\n\t"
                        // e02 = p0 - p2, n0 = cross(e32, e02)
                        "psq_l      %[t0],   0(%[p0]), 0, 0\n\t"
                        "psq_l      %[t1],   8(%[p0]), 0, 0\n\t"
                        "ps_sub     %[eb0],  %[t0], %[p2a]\n\t"
                        "ps_sub     %[eb1],  %[t1], %[p2b]\n\t"
                        "ps_merge10 %[t0],   %[e32a], %[e32b]\n\t"
                        "ps_merge00 %[t1],   %[eb1],  %[eb0]\n\t"
                        "ps_mul     %[c0],   %[t0],   %[t1]\n\t"
                        "ps_merge10 %[t0],   %[eb0],  %[eb1]\n\t"
                        "ps_merge00 %[t1],   %[e32b], %[e32a]\n\t"
                        "ps_mul     %[t0],   %[t0],   %[t1]\n\t"
                        "ps_sub     %[c0],   %[c0],   %[t0]\n\t"
                        "ps_merge10 %[t0],   %[eb0],  %[eb0]\n\t"
                        "ps_mul     %[t0],   %[e32a], %[t0]\n\t"
                        "ps_merge10 %[t1],   %[t0],   %[t0]\n\t"
                        "ps_sub     %[t0],   %[t0],   %[t1]\n\t"
                        "ps_merge00 %[c1],   %[t0],   %[c0]\n\t"
                        "psq_st     %[c0],   0(%[n0b]), 0, 0\n\t"
                        "psq_st     %[c1],   8(%[n0b]), 0, 0\n\t"
                        "ps_mul     %[t0],   %[c0], %[c0]\n\t"
                        "ps_mul     %[t1],   %[c1], %[c1]\n\t"
                        "ps_sum0    %[t0],   %[t0], %[t0], %[t0]\n\t"
                        "ps_add     %[n0s],  %[t0], %[t1]\n\t"
                        // e12 = p1 - p2, n1 = cross(e12, e32)
                        "psq_l      %[t0],   0(%[p1]), 0, 0\n\t"
                        "psq_l      %[t1],   8(%[p1]), 0, 0\n\t"
                        "ps_sub     %[eb0],  %[t0], %[p2a]\n\t"
                        "ps_sub     %[eb1],  %[t1], %[p2b]\n\t"
                        "ps_merge10 %[t0],   %[eb0],  %[eb1]\n\t"
                        "ps_merge00 %[t1],   %[e32b], %[e32a]\n\t"
                        "ps_mul     %[c0],   %[t0],   %[t1]\n\t"
                        "ps_merge10 %[t0],   %[e32a], %[e32b]\n\t"
                        "ps_merge00 %[t1],   %[eb1],  %[eb0]\n\t"
                        "ps_mul     %[t0],   %[t0],   %[t1]\n\t"
                        "ps_sub     %[c0],   %[c0],   %[t0]\n\t"
                        "ps_merge10 %[t0],   %[e32a], %[e32a]\n\t"
                        "ps_mul     %[t0],   %[eb0],  %[t0]\n\t"
                        "ps_merge10 %[t1],   %[t0],   %[t0]\n\t"
                        "ps_sub     %[t0],   %[t0],   %[t1]\n\t"
                        "ps_merge00 %[c1],   %[t0],   %[c0]\n\t"
                        "psq_st     %[c0],   0(%[n1b]), 0, 0\n\t"
                        "psq_st     %[c1],   8(%[n1b]), 0, 0\n\t"
                        "ps_mul     %[t0],   %[c0], %[c0]\n\t"
                        "ps_mul     %[t1],   %[c1], %[c1]\n\t"
                        "ps_sum0    %[t0],   %[t0], %[t0], %[t0]\n\t"
                        "ps_add     %[n1s],  %[t0], %[t1]\n\t"
                        : [es] "=&f"(e32_sq), [n0s] "=&f"(n0_sq), [n1s] "=&f"(n1_sq),
                          [p2a] "=&f"(p2a), [p2b] "=&f"(p2b), [e32a] "=&f"(e32a), [e32b] "=&f"(e32b),
                          [eb0] "=&f"(eb0), [eb1] "=&f"(eb1), [c0] "=&f"(c0), [c1] "=&f"(c1),
                          [t0] "=&f"(t0), [t1] "=&f"(t1)
                        : [p0] "b"(&pos_nb[i0]), [p1] "b"(&pos_nb[i1]),
                          [p2] "b"(&pos_nb[i2]), [p3] "b"(&pos_nb[i3]),
                          [n0b] "b"(n0buf), [n1b] "b"(n1buf)
                        : "memory"
                    );
                    float inv0 = t20_arm_rsqrt1_safe(n0_sq);
                    float len0 = n0_sq * inv0;
                    float inv1 = t20_arm_rsqrt1_safe(n1_sq);
                    float len1 = n1_sq * inv1;

                    float navg_sq;
                    __asm__ volatile(
                        "psq_l    %[c0],  0(%[n0b]), 0, 0\n\t"
                        "psq_l    %[c1],  8(%[n0b]), 0, 0\n\t"
                        "psq_l    %[t0],  0(%[n1b]), 0, 0\n\t"
                        "psq_l    %[t1],  8(%[n1b]), 0, 0\n\t"
                        "ps_muls0 %[c0],  %[c0], %[iv0]\n\t"
                        "ps_muls0 %[c1],  %[c1], %[iv0]\n\t"
                        "ps_muls0 %[t0],  %[t0], %[iv1]\n\t"
                        "ps_muls0 %[t1],  %[t1], %[iv1]\n\t"
                        "ps_add   %[c0],  %[c0], %[t0]\n\t"
                        "ps_add   %[c1],  %[c1], %[t1]\n\t"
                        "psq_st   %[c0],  0(%[nab]), 0, 0\n\t"
                        "psq_st   %[c1],  8(%[nab]), 0, 0\n\t"
                        "ps_mul   %[t0],  %[c0], %[c0]\n\t"
                        "ps_mul   %[t1],  %[c1], %[c1]\n\t"
                        "ps_sum0  %[t0],  %[t0], %[t0], %[t0]\n\t"
                        "ps_add   %[nas], %[t0], %[t1]\n\t"
                        : [nas] "=&f"(navg_sq), [c0] "=&f"(c0), [c1] "=&f"(c1),
                          [t0] "=&f"(t0), [t1] "=&f"(t1)
                        : [n0b] "b"(n0buf), [n1b] "b"(n1buf), [nab] "b"(navgbuf),
                          [iv0] "f"(inv0), [iv1] "f"(inv1)
                        : "memory"
                    );
                    float inv_navg   = t20_arm_rsqrt1_safe(navg_sq);
                    float inv_e32_sq = t20_arm_recp2_nz(e32_sq);
                    float area_fac   = inv_e32_sq * (len0 * len1);

                    float w0 = m_ldf32(m, ent + 0x00u);
                    float w1 = m_ldf32(m, ent + 0x04u);
                    float w2 = m_ldf32(m, ent + 0x08u);
                    float w3 = m_ldf32(m, ent + 0x0cu);
                    float bs = m_ldf32(m, ent + 0x10u);
                    float rc = m_ldf32(m, ent + 0x14u);

                    float eff = bs * stiff_scale;
                    if (clamp_curv != 0u) {
                        float a_rc = area_fac * rc;
                        if ((a_rc * a_rc) > max_curv_sq) {
                            eff = zero_c;
                        }
                    }

                    float k0 = (eff * w0) * pd_nb[i0].inv_mass;
                    float k1 = (eff * w1) * pd_nb[i1].inv_mass;
                    float k2 = (eff * w2) * pd_nb[i2].inv_mass;
                    float k3 = (eff * w3) * pd_nb[i3].inv_mass;
                    double s0, s1, q0, q1;
                    __asm__ volatile(
                        "psq_l    %[q0], 0(%[p0]),  0, 0\n\t"
                        "psq_l    %[q1], 8(%[p0]),  0, 0\n\t"
                        "ps_muls0 %[s0], %[q0], %[w0]\n\t"
                        "ps_muls0 %[s1], %[q1], %[w0]\n\t"
                        "psq_l    %[t0], 0(%[p1]),  0, 0\n\t"
                        "psq_l    %[t1], 8(%[p1]),  0, 0\n\t"
                        "ps_muls0 %[t0], %[t0], %[w1]\n\t"
                        "ps_muls0 %[t1], %[t1], %[w1]\n\t"
                        "ps_add   %[s0], %[s0], %[t0]\n\t"
                        "ps_add   %[s1], %[s1], %[t1]\n\t"
                        "psq_l    %[t0], 0(%[p2]),  0, 0\n\t"
                        "psq_l    %[t1], 8(%[p2]),  0, 0\n\t"
                        "ps_muls0 %[t0], %[t0], %[w2]\n\t"
                        "ps_muls0 %[t1], %[t1], %[w2]\n\t"
                        "ps_add   %[s0], %[s0], %[t0]\n\t"
                        "ps_add   %[s1], %[s1], %[t1]\n\t"
                        "psq_l    %[t0], 0(%[p3]),  0, 0\n\t"
                        "psq_l    %[t1], 8(%[p3]),  0, 0\n\t"
                        "ps_muls0 %[t0], %[t0], %[w3]\n\t"
                        "ps_muls0 %[t1], %[t1], %[w3]\n\t"
                        "ps_add   %[s0], %[s0], %[t0]\n\t"
                        "ps_add   %[s1], %[s1], %[t1]\n\t"
                        // rest_v = ((navg * inv_navg) * area_fac) * rc
                        "psq_l    %[t0], 0(%[nab]), 0, 0\n\t"
                        "psq_l    %[t1], 8(%[nab]), 0, 0\n\t"
                        "ps_muls0 %[t0], %[t0], %[inav]\n\t"
                        "ps_muls0 %[t1], %[t1], %[inav]\n\t"
                        "ps_muls0 %[t0], %[t0], %[af]\n\t"
                        "ps_muls0 %[t1], %[t1], %[af]\n\t"
                        "ps_muls0 %[t0], %[t0], %[rc]\n\t"
                        "ps_muls0 %[t1], %[t1], %[rc]\n\t"
                        "ps_add   %[s0], %[s0], %[t0]\n\t"
                        "ps_add   %[s1], %[s1], %[t1]\n\t"
                        // p0 += k0 * sum
                        "ps_muls0 %[t0], %[s0], %[k0]\n\t"
                        "ps_muls0 %[t1], %[s1], %[k0]\n\t"
                        "ps_add   %[q0], %[q0], %[t0]\n\t"
                        "ps_add   %[q1], %[q1], %[t1]\n\t"
                        "psq_st   %[q0], 0(%[p0]), 0, 0\n\t"
                        "psq_st   %[q1], 8(%[p0]), 0, 0\n\t"
                        // p1 += k1 * sum (reload in case i1 == i0)
                        "psq_l    %[q0], 0(%[p1]), 0, 0\n\t"
                        "psq_l    %[q1], 8(%[p1]), 0, 0\n\t"
                        "ps_muls0 %[t0], %[s0], %[k1]\n\t"
                        "ps_muls0 %[t1], %[s1], %[k1]\n\t"
                        "ps_add   %[q0], %[q0], %[t0]\n\t"
                        "ps_add   %[q1], %[q1], %[t1]\n\t"
                        "psq_st   %[q0], 0(%[p1]), 0, 0\n\t"
                        "psq_st   %[q1], 8(%[p1]), 0, 0\n\t"
                        // p2 += sum * k2
                        "psq_l    %[q0], 0(%[p2]), 0, 0\n\t"
                        "psq_l    %[q1], 8(%[p2]), 0, 0\n\t"
                        "ps_muls0 %[t0], %[s0], %[k2]\n\t"
                        "ps_muls0 %[t1], %[s1], %[k2]\n\t"
                        "ps_add   %[q0], %[q0], %[t0]\n\t"
                        "ps_add   %[q1], %[q1], %[t1]\n\t"
                        "psq_st   %[q0], 0(%[p2]), 0, 0\n\t"
                        "psq_st   %[q1], 8(%[p2]), 0, 0\n\t"
                        // p3 = (sum * k3) + p3
                        "psq_l    %[q0], 0(%[p3]), 0, 0\n\t"
                        "psq_l    %[q1], 8(%[p3]), 0, 0\n\t"
                        "ps_muls0 %[t0], %[s0], %[k3]\n\t"
                        "ps_muls0 %[t1], %[s1], %[k3]\n\t"
                        "ps_add   %[q0], %[t0], %[q0]\n\t"
                        "ps_add   %[q1], %[t1], %[q1]\n\t"
                        "psq_st   %[q0], 0(%[p3]), 0, 0\n\t"
                        "psq_st   %[q1], 8(%[p3]), 0, 0\n\t"
                        : [s0] "=&f"(s0), [s1] "=&f"(s1), [t0] "=&f"(t0), [t1] "=&f"(t1),
                          [q0] "=&f"(q0), [q1] "=&f"(q1)
                        : [p0] "b"(&pos_nb[i0]), [p1] "b"(&pos_nb[i1]),
                          [p2] "b"(&pos_nb[i2]), [p3] "b"(&pos_nb[i3]),
                          [nab] "b"(navgbuf),
                          [w0] "f"(w0), [w1] "f"(w1), [w2] "f"(w2), [w3] "f"(w3),
                          [inav] "f"(inv_navg), [af] "f"(area_fac), [rc] "f"(rc),
                          [k0] "f"(k0), [k1] "f"(k1), [k2] "f"(k2), [k3] "f"(k3)
                        : "memory"
                    );
                    continue;
                }
#endif

                T20Vec4 p0 = nb0 ? pos_nb[i0] : m_ldv4(m, pos_base + (i0 << 4));
                T20Vec4 p1 = nb1 ? pos_nb[i1] : m_ldv4(m, pos_base + (i1 << 4));
                T20Vec4 p2 = nb2 ? pos_nb[i2] : m_ldv4(m, pos_base + (i2 << 4));
                T20Vec4 p3 = nb3 ? pos_nb[i3] : m_ldv4(m, pos_base + (i3 << 4));

                T20Vec4 e32 = { p3.x - p2.x, p3.y - p2.y, p3.z - p2.z, p3.w - p2.w };
                T20Vec4 e02 = { p0.x - p2.x, p0.y - p2.y, p0.z - p2.z, p0.w - p2.w };
                T20Vec4 e12 = { p1.x - p2.x, p1.y - p2.y, p1.z - p2.z, p1.w - p2.w };

                T20Vec4 n0 = t20_arm_cross(e32, e02);
                T20Vec4 n1 = t20_arm_cross(e12, e32);

                float n0_sq = ((n0.x * n0.x) + (n0.y * n0.y)) + (n0.z * n0.z);
                float inv0  = t20_arm_rsqrt1_safe(n0_sq);
                float len0  = n0_sq * inv0;

                float n1_sq = ((n1.x * n1.x) + (n1.y * n1.y)) + (n1.z * n1.z);
                float inv1  = t20_arm_rsqrt1_safe(n1_sq);
                float len1  = n1_sq * inv1;

                T20Vec4 navg = {
                    (n0.x * inv0) + (n1.x * inv1),
                    (n0.y * inv0) + (n1.y * inv1),
                    (n0.z * inv0) + (n1.z * inv1),
                    (n0.w * inv0) + (n1.w * inv1)
                };
                float navg_sq  = ((navg.x * navg.x) + (navg.y * navg.y)) + (navg.z * navg.z);
                float inv_navg = t20_arm_rsqrt1_safe(navg_sq);

                float e32_sq     = (e32.z * e32.z) + ((e32.x * e32.x) + (e32.y * e32.y));
                float inv_e32_sq = t20_arm_recp2_nz(e32_sq);
                float area_fac   = inv_e32_sq * (len0 * len1);

                float w0 = m_ldf32(m, ent + 0x00u);
                float w1 = m_ldf32(m, ent + 0x04u);
                float w2 = m_ldf32(m, ent + 0x08u);
                float w3 = m_ldf32(m, ent + 0x0cu);
                float bs = m_ldf32(m, ent + 0x10u);
                float rc = m_ldf32(m, ent + 0x14u);

                float eff = bs * stiff_scale;
                if (clamp_curv != 0u) {
                    float a_rc = area_fac * rc;
                    if ((a_rc * a_rc) > max_curv_sq) {
                        eff = zero_c;
                    }
                }

                T20Vec4 n_dir = {
                    navg.x * inv_navg, navg.y * inv_navg,
                    navg.z * inv_navg, navg.w * inv_navg
                };
                T20Vec4 rest_v = {
                    (area_fac * n_dir.x) * rc, (area_fac * n_dir.y) * rc,
                    (area_fac * n_dir.z) * rc, (area_fac * n_dir.w) * rc
                };
                T20Vec4 sum = {
                    ((((p0.x * w0) + (p1.x * w1)) + (p2.x * w2)) + (p3.x * w3)) + rest_v.x,
                    ((((p0.y * w0) + (p1.y * w1)) + (p2.y * w2)) + (p3.y * w3)) + rest_v.y,
                    ((((p0.z * w0) + (p1.z * w1)) + (p2.z * w2)) + (p3.z * w3)) + rest_v.z,
                    ((((p0.w * w0) + (p1.w * w1)) + (p2.w * w2)) + (p3.w * w3)) + rest_v.w
                };

                float im0 = nb0 ? pd_nb[i0].inv_mass : m_ldf32(m, pdata_base + (i0 << 4) + 4u);
                float im1 = nb1 ? pd_nb[i1].inv_mass : m_ldf32(m, pdata_base + (i1 << 4) + 4u);
                float im2 = nb2 ? pd_nb[i2].inv_mass : m_ldf32(m, pdata_base + (i2 << 4) + 4u);
                float im3 = nb3 ? pd_nb[i3].inv_mass : m_ldf32(m, pdata_base + (i3 << 4) + 4u);

                float c0 = (eff * w0) * im0;
                T20Vec4 o0 = { p0.x + (c0 * sum.x), p0.y + (c0 * sum.y), p0.z + (c0 * sum.z), p0.w + (c0 * sum.w) };
                if (nb0) pos_nb[i0] = o0; else m_stv4(m, pos_base + (i0 << 4), o0);

                float c1 = (eff * w1) * im1;
                T20Vec4 q1 = nb1 ? pos_nb[i1] : m_ldv4(m, pos_base + (i1 << 4));
                T20Vec4 o1 = { q1.x + (c1 * sum.x), q1.y + (c1 * sum.y), q1.z + (c1 * sum.z), q1.w + (c1 * sum.w) };
                if (nb1) pos_nb[i1] = o1; else m_stv4(m, pos_base + (i1 << 4), o1);

                float c2 = (eff * w2) * im2;
                T20Vec4 q2 = nb2 ? pos_nb[i2] : m_ldv4(m, pos_base + (i2 << 4));
                T20Vec4 o2 = { q2.x + (sum.x * c2), q2.y + (sum.y * c2), q2.z + (sum.z * c2), q2.w + (sum.w * c2) };
                if (nb2) pos_nb[i2] = o2; else m_stv4(m, pos_base + (i2 << 4), o2);

                float c3 = (eff * w3) * im3;
                T20Vec4 q3 = nb3 ? pos_nb[i3] : m_ldv4(m, pos_base + (i3 << 4));
                T20Vec4 o3 = { (sum.x * c3) + q3.x, (sum.y * c3) + q3.y, (sum.z * c3) + q3.z, (sum.w * c3) + q3.w };
                if (nb3) pos_nb[i3] = o3; else m_stv4(m, pos_base + (i3 << 4), o3);
            }
        }
        if (use_nb) {
            nb->pos_dirty = 1u;
        }
    }

    if (__builtin_expect(ms != 0ull, 0)) {
        t20_monitor_end(c, ms, 0x0396dc87ull, 0x030c3854ull);
    }
}

void hle_game_030c37a0(Cpu *c) {
    hle_game_030c37a0_nb(c, NULL);
}

static void hle_game_030a2d30_nb(Cpu *c, ClothNativeBuf *nb) {
    float stiff_scale = t20_v_get_f32(c, 0u);
    if (stiff_scale <= 0.0f) {
        return;
    }

    uint8_t *m          = c->mem;
    uint32_t cs         = (uint32_t)c->x[0];
    uint32_t sim_data   = (uint32_t)c->x[1];
    uint32_t sd         = m_ldp32(m, sim_data + 0x18u);
    uint32_t pos_base   = m_ldp32(m, sim_data + 0x20u);
    uint32_t pdata_base = m_ldp32(m, sd + 0x40u);

    uint32_t ms_key_va = m_ldp32(m, 0x0432a848u);
    uint64_t ms        = t20_tls_get(c, m_ld16(m, ms_key_va), 0x030a2d6cull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t20_monitor_begin(c, ms, 0x039ca7bfull, 0x030a2d84ull);
    }

    int32_t cnt = (int32_t)m_ld32(m, cs + 0x30u);
    if (cnt >= 1) {
        int         use_nb = cloth_nbuf_matches(m, nb, sim_data);
        T20Vec4    *pos_nb = NULL;
        ClothPData *pd_nb  = NULL;
        uint32_t    n_nb   = 0u;
        if (use_nb) {
            cloth_nbuf_ensure_valid(m, nb);
            pos_nb = nb->pos;
            pd_nb  = nb->pdata;
            n_nb   = nb->num_parts;
        }

        float    zero_c = m_ldf32(m, m_ldp32(m, 0x043275e0u) + 0x50u);
        uint32_t ent    = m_ldp32(m, cs + 0x28u);
#ifdef __WIIU__
        int ps_ok = use_nb && ((((uintptr_t)pos_nb) & 7u) == 0u);
        float __attribute__((aligned(16))) dbuf[4];
#endif
        for (int32_t i = 0; i < cnt; i++, ent += 0x14u) {
            uint32_t idx0    = (uint32_t)m_ld16(m, ent + 0x00u);
            uint32_t idx1    = (uint32_t)m_ld16(m, ent + 0x02u);
            float    min_len = m_ldf32(m, ent + 0x04u);
            float    max_len = m_ldf32(m, ent + 0x08u);
            float    s_min   = m_ldf32(m, ent + 0x0cu);
            float    s_max   = m_ldf32(m, ent + 0x10u);

            int nb0 = use_nb && (idx0 < n_nb);
            int nb1 = use_nb && (idx1 < n_nb);
#ifdef __WIIU__
            if (__builtin_expect(ps_ok && nb0 && nb1, 1)) {
                float d2;
                double a0, a1, b0, b1, d0, d1, t0, t1;
                __asm__ volatile(
                    "psq_l   %[a0], 0(%[pa]), 0, 0\n\t"
                    "psq_l   %[a1], 8(%[pa]), 0, 0\n\t"
                    "psq_l   %[b0], 0(%[pb]), 0, 0\n\t"
                    "psq_l   %[b1], 8(%[pb]), 0, 0\n\t"
                    "ps_sub  %[d0], %[b0], %[a0]\n\t"
                    "ps_sub  %[d1], %[b1], %[a1]\n\t"
                    "psq_st  %[d0], 0(%[db]), 0, 0\n\t"
                    "psq_st  %[d1], 8(%[db]), 0, 0\n\t"
                    "ps_mul  %[t0], %[d0], %[d0]\n\t"
                    "ps_mul  %[t1], %[d1], %[d1]\n\t"
                    "ps_sum0 %[t0], %[t0], %[t0], %[t0]\n\t"
                    "ps_add  %[d2], %[t0], %[t1]\n\t"
                    : [d2] "=&f"(d2), [a0] "=&f"(a0), [a1] "=&f"(a1),
                      [b0] "=&f"(b0), [b1] "=&f"(b1), [d0] "=&f"(d0), [d1] "=&f"(d1),
                      [t0] "=&f"(t0), [t1] "=&f"(t1)
                    : [pa] "b"(&pos_nb[idx0]), [pb] "b"(&pos_nb[idx1]), [db] "b"(dbuf)
                    : "memory"
                );
                float inv   = t20_arm_rsqrt1_safe(d2);
                float len   = d2 * inv;
                float p_min = t20_fmax(zero_c, min_len - len);
                float p_max = t20_fmax(zero_c, len - max_len);
                float sc    = stiff_scale * ((p_max * s_max) - (p_min * s_min));
                float im0   = pd_nb[idx0].inv_mass;
                float im1   = pd_nb[idx1].inv_mass;
                __asm__ volatile(
                    "psq_l    %[d0], 0(%[db]), 0, 0\n\t"
                    "psq_l    %[d1], 8(%[db]), 0, 0\n\t"
                    "ps_muls0 %[d0], %[d0], %[iv]\n\t"
                    "ps_muls0 %[d1], %[d1], %[iv]\n\t"
                    "ps_muls0 %[d0], %[d0], %[sc]\n\t"
                    "ps_muls0 %[d1], %[d1], %[sc]\n\t"
                    "psq_l    %[a0], 0(%[pa]), 0, 0\n\t"
                    "psq_l    %[a1], 8(%[pa]), 0, 0\n\t"
                    "ps_muls0 %[t0], %[d0], %[im0]\n\t"
                    "ps_muls0 %[t1], %[d1], %[im0]\n\t"
                    "ps_add   %[a0], %[a0], %[t0]\n\t"
                    "ps_add   %[a1], %[a1], %[t1]\n\t"
                    "psq_st   %[a0], 0(%[pa]), 0, 0\n\t"
                    "psq_st   %[a1], 8(%[pa]), 0, 0\n\t"
                    // Reload p1 after storing p0 in case idx1 == idx0
                    "psq_l    %[b0], 0(%[pb]), 0, 0\n\t"
                    "psq_l    %[b1], 8(%[pb]), 0, 0\n\t"
                    "ps_muls0 %[t0], %[d0], %[im1]\n\t"
                    "ps_muls0 %[t1], %[d1], %[im1]\n\t"
                    "ps_sub   %[b0], %[b0], %[t0]\n\t"
                    "ps_sub   %[b1], %[b1], %[t1]\n\t"
                    "psq_st   %[b0], 0(%[pb]), 0, 0\n\t"
                    "psq_st   %[b1], 8(%[pb]), 0, 0\n\t"
                    : [d0] "=&f"(d0), [d1] "=&f"(d1), [a0] "=&f"(a0), [a1] "=&f"(a1),
                      [b0] "=&f"(b0), [b1] "=&f"(b1), [t0] "=&f"(t0), [t1] "=&f"(t1)
                    : [db] "b"(dbuf), [pa] "b"(&pos_nb[idx0]), [pb] "b"(&pos_nb[idx1]),
                      [iv] "f"(inv), [sc] "f"(sc), [im0] "f"(im0), [im1] "f"(im1)
                    : "memory"
                );
                continue;
            }
#endif
            T20Vec4 p0 = nb0 ? pos_nb[idx0] : m_ldv4(m, pos_base + (idx0 << 4));
            T20Vec4 p1 = nb1 ? pos_nb[idx1] : m_ldv4(m, pos_base + (idx1 << 4));

            T20Vec4 d   = { p1.x - p0.x, p1.y - p0.y, p1.z - p0.z, p1.w - p0.w };
            float   d2  = ((d.x * d.x) + (d.y * d.y)) + (d.z * d.z);
            float   inv = t20_arm_rsqrt1_safe(d2);
            float   len = d2 * inv;

            float p_min = t20_fmax(zero_c, min_len - len);
            float p_max = t20_fmax(zero_c, len - max_len);
            float sc    = stiff_scale * ((p_max * s_max) - (p_min * s_min));

            T20Vec4 corr = {
                (d.x * inv) * sc, (d.y * inv) * sc,
                (d.z * inv) * sc, (d.w * inv) * sc
            };

            float im0 = nb0 ? pd_nb[idx0].inv_mass : m_ldf32(m, pdata_base + (idx0 << 4) + 4u);
            float im1 = nb1 ? pd_nb[idx1].inv_mass : m_ldf32(m, pdata_base + (idx1 << 4) + 4u);

            T20Vec4 o0 = {
                p0.x + (corr.x * im0), p0.y + (corr.y * im0),
                p0.z + (corr.z * im0), p0.w + (corr.w * im0)
            };
            if (nb0) pos_nb[idx0] = o0; else m_stv4(m, pos_base + (idx0 << 4), o0);

            T20Vec4 p1_cur = nb1 ? pos_nb[idx1] : m_ldv4(m, pos_base + (idx1 << 4));
            T20Vec4 o1 = {
                p1_cur.x - (corr.x * im1), p1_cur.y - (corr.y * im1),
                p1_cur.z - (corr.z * im1), p1_cur.w - (corr.w * im1)
            };
            if (nb1) pos_nb[idx1] = o1; else m_stv4(m, pos_base + (idx1 << 4), o1);
        }
        if (use_nb) {
            nb->pos_dirty = 1u;
        }
    }

    if (__builtin_expect(ms != 0ull, 0)) {
        t20_monitor_end(c, ms, 0x0396dc87ull, 0x030a2e8cull);
    }
}

void hle_game_030a2d30(Cpu *c) {
    hle_game_030a2d30_nb(c, NULL);
}

// ============================================================================
// 5c0. Wave F Bomb #3: Native-buffer unlayered (col_mode == 0) fast paths for
//      non-capsule Havok cloth colliders:
//        - stype == 0: hclSphereShape         (0x0312f6a0 -> 0x0316d2f0)
//        - stype == 1: hclPlaneShape          (0x0312dc90 -> 0x031636f0)
//        - stype == 3: hclTaperedCapsuleShape (0x031282f0 -> 0x03144270)
//      Returns 1 if solved directly in ClothNativeBuf (zero flush / zero LIFO),
//      or 0 to safely fall back to cloth_nbuf_flush + guest t20_call.
// ============================================================================

ACNH_ALWAYS_INLINE void t20_compute_collision_contact(
    T20Vec4 p, T20Vec4 prev,
    T20Vec4 normal, T20Vec4 contact,
    T20Vec4 col_trans, T20Vec4 col_lin_vel, T20Vec4 col_ang_vel,
    float part_rad, float fric, float dt,
    T20Vec4 *new_pos_out, T20Vec4 *fric_delta_out)
{
    T20Vec4 dp = { p.x - contact.x, p.y - contact.y, p.z - contact.z, p.w - contact.w };
    float dot_n = (normal.z * dp.z) + ((normal.x * dp.x) + (normal.y * dp.y));
    float pen   = part_rad - dot_n;
    T20Vec4 p_new = {
        p.x + (normal.x * pen), p.y + (normal.y * pen),
        p.z + (normal.z * pen), p.w + (normal.w * pen)
    };
    *new_pos_out = p_new;

    T20Vec4 r_vec = {
        contact.x - col_trans.x, contact.y - col_trans.y,
        contact.z - col_trans.z, contact.w - col_trans.w
    };
    T20Vec4 ang_v  = t20_arm_cross(col_ang_vel, r_vec);
    T20Vec4 surf_v = {
        col_lin_vel.x + ang_v.x, col_lin_vel.y + ang_v.y,
        col_lin_vel.z + ang_v.z, col_lin_vel.w + ang_v.w
    };
    T20Vec4 rel = {
        (p_new.x - prev.x) - (dt * surf_v.x),
        (p_new.y - prev.y) - (dt * surf_v.y),
        (p_new.z - prev.z) - (dt * surf_v.z),
        (p_new.w - prev.w) - (dt * surf_v.w)
    };
    float rn = ((normal.x * rel.x) + (normal.y * rel.y)) + (normal.z * rel.z);
    T20Vec4 tang = {
        rel.x - (normal.x * rn), rel.y - (normal.y * rn),
        rel.z - (normal.z * rn), rel.w - (normal.w * rn)
    };
    fric_delta_out->x = tang.x * fric;
    fric_delta_out->y = tang.y * fric;
    fric_delta_out->z = tang.z * fric;
    fric_delta_out->w = tang.w * fric;
}

ACNH_ALWAYS_INLINE void t20_commit_collision_group4(
    T20Vec4 *pos_nb, T20Vec4 *prev_nb, uint32_t k,
    const uint32_t *hit_pidx, const T20Vec4 *new_pos,
    const T20Vec4 *old_prev, const T20Vec4 *fric_delta)
{
    for (uint32_t j = 0u; j < k; j++) {
        pos_nb[hit_pidx[j]] = new_pos[j];
    }
    // Exact Havok 4-wide switch behavior (identical across Capsule, Sphere, Plane, TaperedCapsule):
    // When k >= 2 hits occur in a 4-wide group, h[1]'s friction delta is folded into h[0]'s prevPos
    // (`fric_delta[1] + (old_prev[0] + fric_delta[0])`), h[1]'s prevPos is untouched, and h[2..k-1]
    // update normally!
    if (k == 1u) {
        T20Vec4 p0 = {
            old_prev[0].x + fric_delta[0].x, old_prev[0].y + fric_delta[0].y,
            old_prev[0].z + fric_delta[0].z, old_prev[0].w + fric_delta[0].w
        };
        prev_nb[hit_pidx[0]] = p0;
    } else if (k >= 2u) {
        T20Vec4 p0 = {
            fric_delta[1].x + (old_prev[0].x + fric_delta[0].x),
            fric_delta[1].y + (old_prev[0].y + fric_delta[0].y),
            fric_delta[1].z + (old_prev[0].z + fric_delta[0].z),
            fric_delta[1].w + (old_prev[0].w + fric_delta[0].w)
        };
        prev_nb[hit_pidx[0]] = p0;
        for (uint32_t j = 2u; j < k; j++) {
            T20Vec4 pj = {
                old_prev[j].x + fric_delta[j].x, old_prev[j].y + fric_delta[j].y,
                old_prev[j].z + fric_delta[j].z, old_prev[j].w + fric_delta[j].w
            };
            prev_nb[hit_pidx[j]] = pj;
        }
    }
}

ACNH_ALWAYS_INLINE void t20_apply_collision_contact(
    T20Vec4 *pos_io, T20Vec4 *prev_io,
    T20Vec4 normal, T20Vec4 contact,
    T20Vec4 col_trans, T20Vec4 col_lin_vel, T20Vec4 col_ang_vel,
    float part_rad, float fric, float dt)
{
    T20Vec4 prev = *prev_io;
    T20Vec4 np, fd;
    t20_compute_collision_contact(
        *pos_io, prev, normal, contact, col_trans, col_lin_vel, col_ang_vel,
        part_rad, fric, dt, &np, &fd);
    *pos_io = np;
    prev_io->x = prev.x + fd.x;
    prev_io->y = prev.y + fd.y;
    prev_io->z = prev.z + fd.z;
    prev_io->w = prev.w + fd.w;
}

static uint32_t t20_collect_col_particles_nb(
    const uint8_t *m, const ClothNativeBuf *nb, uint32_t sd,
    int32_t num_parts, int32_t col_idx, uint32_t ign_mask, uint16_t *pidx_out)
{
    uint32_t cnt1 = 0u;
    if (ign_mask & 1u) {
        const ClothPData *pd = nb->pdata;
        for (int32_t i = 0; i < num_parts; i++) {
            if (pd[i].inv_mass != 0.0f) {
                pidx_out[cnt1++] = (uint16_t)i;
            }
        }
    } else {
        int32_t  sh       = (col_idx < 30) ? col_idx : 30;
        uint32_t bit_mask = 1u << ((uint32_t)sh & 31u);
        uint32_t masks    = m_ldp32(m, sd + 232u);
        for (int32_t i = 0; i < num_parts; i++) {
            if ((m_ld32(m, masks + ((uint32_t)i << 2)) & bit_mask) != 0u) {
                pidx_out[cnt1++] = (uint16_t)i;
            }
        }
    }
    return cnt1;
}

int t20_try_collide_sphere_nb(
    Cpu *c, ClothNativeBuf *nb, int32_t col_idx, uint32_t ign_mask,
    uint32_t sim_data, uint32_t flag_w3, uint32_t flag_w4, uint32_t col_mode, float dt)
{
    const uint8_t *m = c->mem;
    if (col_mode != 0u || ((flag_w3 & 1u) && (flag_w4 & 1u))) return 0;
    uint32_t sd        = m_ldp32(m, sim_data + 24u);
    int32_t  num_parts = (int32_t)m_ld32(m, sd + 72u);
    if (num_parts < 1 || !cloth_nbuf_matches(m, nb, sim_data)) return 0;

    uint16_t pidx_stack[CLOTH_NBUF_MAX];
    uint32_t cnt1 = t20_collect_col_particles_nb(m, nb, sd, num_parts, col_idx, ign_mask, pidx_stack);
    int32_t idx_alloc_sz = (int32_t)((((uint32_t)num_parts << 1) + 127u) & 0xffffff80u);
    int32_t f4_sz        = (cnt1 != 0u) ? (int32_t)(((cnt1 << 2) + 127u) & 0xffffff80u) : 0;
    if (!t20_lifo_fast_noop_ok(c, idx_alloc_sz + 2 * f4_sz)) return 0;
    if (cnt1 == 0u) return 1;

    cloth_nbuf_ensure_valid(m, nb);

    uint32_t cols_base  = m_ldp32(m, sim_data + 400u);
    uint32_t collidable = cols_base + (uint32_t)(col_idx * 160);
    uint32_t shape      = m_ldp32(m, collidable + 0x88u);

    T20Vec4 c0        = m_ldv4(m, collidable + 0x20u);
    T20Vec4 c1        = m_ldv4(m, collidable + 0x30u);
    T20Vec4 c2        = m_ldv4(m, collidable + 0x40u);
    T20Vec4 col_trans = m_ldv4(m, collidable + 0x50u);
    T20Vec4 col_lvel  = m_ldv4(m, collidable + 0x60u);
    T20Vec4 col_avel  = m_ldv4(m, collidable + 0x70u);

    T20Vec4 local_s   = m_ldv4(m, shape + 0x20u);
    float   s_rad     = m_ldf32(m, shape + 0x2cu);
    // Exact order from 0x0316d358..0x0316d378:
    // center = col_trans + (c2*local.z + (c0*local.x + c1*local.y)), center.w = s_rad
    T20Vec4 center = {
        col_trans.x + ((c2.x * local_s.z) + ((c0.x * local_s.x) + (c1.x * local_s.y))),
        col_trans.y + ((c2.y * local_s.z) + ((c0.y * local_s.x) + (c1.y * local_s.y))),
        col_trans.z + ((c2.z * local_s.z) + ((c0.z * local_s.x) + (c1.z * local_s.y))),
        s_rad
    };

    float    eps       = m_ldf32(m, m_ldp32(m, 0x0432cc78u)); // 0x34000000
    uint32_t batch_end = cnt1 & ~15u;
    T20Vec4 *pos_nb    = nb->pos;
    T20Vec4 *prev_nb   = nb->prev;
    const ClothPData *pd = nb->pdata;
    int      r_s_ok    = (s_rad >= 0.0f && s_rad < 1e18f);
    int      any_hit   = 0;
#ifdef __WIIU__
    int      ps_ok     = ((((uintptr_t)pos_nb) & 7u) == 0u);
    float __attribute__((aligned(16))) cbuf[4] = { center.x, center.y, center.z, center.w };
#endif

    for (uint32_t g = 0u; g < batch_end; g += 4u) {
        uint32_t hit_pidx[4];
        T20Vec4  new_pos[4], old_prev[4], fric_delta[4];
        uint32_t nh = 0u;
        for (uint32_t lane = 0u; lane < 4u; lane++) {
            uint32_t pidx = (uint32_t)pidx_stack[g + lane];
            float    prad = pd[pidx].rad;
            float    d2;
            T20Vec4  p, d;
#ifdef __WIIU__
            if (__builtin_expect(ps_ok, 1)) {
                double p0, p1, c0v, c1v, d0, d1, t0, t1;
                __asm__ volatile(
                    "psq_l   %[p0],  0(%[pp]), 0, 0\n\t"
                    "psq_l   %[p1],  8(%[pp]), 0, 0\n\t"
                    "psq_l   %[c0v], 0(%[cb]), 0, 0\n\t"
                    "psq_l   %[c1v], 8(%[cb]), 0, 0\n\t"
                    "ps_sub  %[d0],  %[p0], %[c0v]\n\t"
                    "ps_sub  %[d1],  %[p1], %[c1v]\n\t"
                    "ps_mul  %[t0],  %[d0], %[d0]\n\t"
                    "ps_mul  %[t1],  %[d1], %[d1]\n\t"
                    "ps_sum0 %[t0],  %[t0], %[t0], %[t0]\n\t"
                    "ps_add  %[t1],  %[t1], %[t0]\n\t"
                    "ps_add  %[d2],  %[ep], %[t1]\n\t"
                    : [d2] "=&f"(d2), [p0] "=&f"(p0), [p1] "=&f"(p1),
                      [c0v] "=&f"(c0v), [c1v] "=&f"(c1v), [d0] "=&f"(d0), [d1] "=&f"(d1),
                      [t0] "=&f"(t0), [t1] "=&f"(t1)
                    : [pp] "b"(&pos_nb[pidx]), [cb] "b"(cbuf), [ep] "f"(eps)
                    : "memory"
                );
                if (__builtin_expect(r_s_ok && prad >= 0.0f && prad < 1e18f, 1)) {
                    float sr = s_rad + prad;
                    if (__builtin_expect(d2 > (sr * sr) * 1.01f + 1e-4f, 1)) {
                        continue;
                    }
                }
                p = pos_nb[pidx];
                d.x = p.x - center.x; d.y = p.y - center.y;
                d.z = p.z - center.z; d.w = p.w - center.w;
            } else
#endif
            {
                p   = pos_nb[pidx];
                d.x = p.x - center.x; d.y = p.y - center.y;
                d.z = p.z - center.z; d.w = p.w - center.w;
                d2  = eps + ((d.z * d.z) + ((d.x * d.x) + (d.y * d.y)));
                if (__builtin_expect(r_s_ok && prad >= 0.0f && prad < 1e18f, 1)) {
                    float sr = s_rad + prad;
                    if (__builtin_expect(d2 > (sr * sr) * 1.01f + 1e-4f, 1)) {
                        continue;
                    }
                }
            }
            float inv_d = t20_arm_rsqrt2_safe(d2);
            float dist  = d2 * inv_d;
            float sdist = dist - s_rad;
            if ((sdist - prad) < 0.0f) {
                T20Vec4 normal = { d.x * inv_d, d.y * inv_d, d.z * inv_d, d.w * inv_d };
                T20Vec4 contact = {
                    center.x + (normal.x * s_rad), center.y + (normal.y * s_rad),
                    center.z + (normal.z * s_rad), center.w + (normal.w * s_rad)
                };
                T20Vec4 prev = prev_nb[pidx];
                hit_pidx[nh] = pidx;
                old_prev[nh] = prev;
                t20_compute_collision_contact(
                    p, prev, normal, contact, col_trans, col_lvel, col_avel,
                    prad, pd[pidx].fric, dt, &new_pos[nh], &fric_delta[nh]);
                nh++;
            }
        }
        if (nh != 0u) {
            t20_commit_collision_group4(pos_nb, prev_nb, nh, hit_pidx, new_pos, old_prev, fric_delta);
            any_hit = 1;
        }
    }
    for (uint32_t k = batch_end; k < cnt1; k++) {
        uint32_t pidx = (uint32_t)pidx_stack[k];
        float    prad = pd[pidx].rad;
        float    d2;
        T20Vec4  p, d;
#ifdef __WIIU__
        if (__builtin_expect(ps_ok, 1)) {
            double p0, p1, c0v, c1v, d0, d1, t0, t1;
            __asm__ volatile(
                "psq_l   %[p0],  0(%[pp]), 0, 0\n\t"
                "psq_l   %[p1],  8(%[pp]), 0, 0\n\t"
                "psq_l   %[c0v], 0(%[cb]), 0, 0\n\t"
                "psq_l   %[c1v], 8(%[cb]), 0, 0\n\t"
                "ps_sub  %[d0],  %[p0], %[c0v]\n\t"
                "ps_sub  %[d1],  %[p1], %[c1v]\n\t"
                "ps_mul  %[t0],  %[d0], %[d0]\n\t"
                "ps_mul  %[t1],  %[d1], %[d1]\n\t"
                "ps_sum0 %[t0],  %[t0], %[t0], %[t0]\n\t"
                "ps_add  %[d2],  %[t0], %[t1]\n\t"
                : [d2] "=&f"(d2), [p0] "=&f"(p0), [p1] "=&f"(p1),
                  [c0v] "=&f"(c0v), [c1v] "=&f"(c1v), [d0] "=&f"(d0), [d1] "=&f"(d1),
                  [t0] "=&f"(t0), [t1] "=&f"(t1)
                : [pp] "b"(&pos_nb[pidx]), [cb] "b"(cbuf)
                : "memory"
            );
            if (__builtin_expect(r_s_ok && prad >= 0.0f && prad < 1e18f, 1)) {
                float sr = s_rad + prad;
                if (__builtin_expect(d2 > (sr * sr) * 1.01f + 1e-4f, 1)) {
                    continue;
                }
            }
            p = pos_nb[pidx];
            d.x = p.x - center.x; d.y = p.y - center.y;
            d.z = p.z - center.z; d.w = p.w - center.w;
        } else
#endif
        {
            p   = pos_nb[pidx];
            d.x = p.x - center.x; d.y = p.y - center.y;
            d.z = p.z - center.z; d.w = p.w - center.w;
            d2  = ((d.x * d.x) + (d.y * d.y)) + (d.z * d.z);
            if (__builtin_expect(r_s_ok && prad >= 0.0f && prad < 1e18f, 1)) {
                float sr = s_rad + prad;
                if (__builtin_expect(d2 > (sr * sr) * 1.01f + 1e-4f, 1)) {
                    continue;
                }
            }
        }
        float inv_d = t20_arm_rsqrt2_safe(d2);
        float dist  = d2 * inv_d;
        float sdist = dist - s_rad;
        if ((sdist - prad) < 0.0f) {
            T20Vec4 normal = { d.x * inv_d, d.y * inv_d, d.z * inv_d, d.w * inv_d };
            T20Vec4 contact = {
                center.x + (normal.x * s_rad), center.y + (normal.y * s_rad),
                center.z + (normal.z * s_rad), center.w + (normal.w * s_rad)
            };
            t20_apply_collision_contact(
                &pos_nb[pidx], &prev_nb[pidx],
                normal, contact, col_trans, col_lvel, col_avel,
                prad, pd[pidx].fric, dt);
            any_hit = 1;
        }
    }

    if (any_hit) {
        nb->pos_dirty  = 1u;
        nb->prev_dirty = 1u;
    }
    return 1;
}

int t20_try_collide_plane_nb(
    Cpu *c, ClothNativeBuf *nb, int32_t col_idx, uint32_t ign_mask,
    uint32_t sim_data, uint32_t flag_w3, uint32_t flag_w4, uint32_t col_mode, float dt)
{
    const uint8_t *m = c->mem;
    if (col_mode != 0u || ((flag_w3 & 1u) && (flag_w4 & 1u))) return 0;
    uint32_t sd        = m_ldp32(m, sim_data + 24u);
    int32_t  num_parts = (int32_t)m_ld32(m, sd + 72u);
    if (num_parts < 1 || !cloth_nbuf_matches(m, nb, sim_data)) return 0;

    uint16_t pidx_stack[CLOTH_NBUF_MAX];
    uint32_t cnt1 = t20_collect_col_particles_nb(m, nb, sd, num_parts, col_idx, ign_mask, pidx_stack);
    int32_t idx_alloc_sz = (int32_t)((((uint32_t)num_parts << 1) + 127u) & 0xffffff80u);
    int32_t f4_sz        = (cnt1 != 0u) ? (int32_t)(((cnt1 << 2) + 127u) & 0xffffff80u) : 0;
    if (!t20_lifo_fast_noop_ok(c, idx_alloc_sz + 2 * f4_sz)) return 0;
    if (cnt1 == 0u) return 1;

    cloth_nbuf_ensure_valid(m, nb);

    uint32_t cols_base  = m_ldp32(m, sim_data + 400u);
    uint32_t collidable = cols_base + (uint32_t)(col_idx * 160);
    uint32_t shape      = m_ldp32(m, collidable + 0x88u);

    T20Vec4 c0        = m_ldv4(m, collidable + 0x20u);
    T20Vec4 c1        = m_ldv4(m, collidable + 0x30u);
    T20Vec4 c2        = m_ldv4(m, collidable + 0x40u);
    T20Vec4 col_trans = m_ldv4(m, collidable + 0x50u);
    T20Vec4 col_lvel  = m_ldv4(m, collidable + 0x60u);
    T20Vec4 col_avel  = m_ldv4(m, collidable + 0x70u);

    T20Vec4 local_pl  = m_ldv4(m, shape + 0x20u);
    // Exact order from 0x03163744..0x03163780:
    T20Vec4 n_w = {
        (c2.x * local_pl.z) + ((c0.x * local_pl.x) + (c1.x * local_pl.y)),
        (c2.y * local_pl.z) + ((c0.y * local_pl.x) + (c1.y * local_pl.y)),
        (c2.z * local_pl.z) + ((c0.z * local_pl.x) + (c1.z * local_pl.y)),
        0.0f
    };
    float dot_t = ((col_trans.x * n_w.x) + (col_trans.y * n_w.y)) + (col_trans.z * n_w.z);
    n_w.w = local_pl.w - dot_t;

    uint32_t batch_end = cnt1 & ~15u;
    T20Vec4 *pos_nb    = nb->pos;
    T20Vec4 *prev_nb   = nb->prev;
    const ClothPData *pd = nb->pdata;
    int any_hit = 0;
#ifdef __WIIU__
    int ps_ok = ((((uintptr_t)pos_nb) & 7u) == 0u);
    float __attribute__((aligned(16))) nwbuf[4] = { n_w.x, n_w.y, n_w.z, n_w.w };
#endif

    for (uint32_t g = 0u; g < batch_end; g += 4u) {
        uint32_t hit_pidx[4];
        T20Vec4  new_pos[4], old_prev[4], fric_delta[4];
        uint32_t nh = 0u;
        for (uint32_t lane = 0u; lane < 4u; lane++) {
            uint32_t pidx = (uint32_t)pidx_stack[g + lane];
            float    pdist;
#ifdef __WIIU__
            if (__builtin_expect(ps_ok, 1)) {
                double p0, p1, n0, n1, t0, t1, wv;
                __asm__ volatile(
                    "psq_l      %[p0], 0(%[pp]), 0, 0\n\t"
                    "psq_l      %[p1], 8(%[pp]), 0, 0\n\t"
                    "psq_l      %[n0], 0(%[nb]), 0, 0\n\t"
                    "psq_l      %[n1], 8(%[nb]), 0, 0\n\t"
                    "ps_mul     %[t0], %[p0], %[n0]\n\t"
                    "ps_mul     %[t1], %[p1], %[n1]\n\t"
                    "ps_sum0    %[t0], %[t0], %[t0], %[t0]\n\t"
                    "ps_add     %[t1], %[t1], %[t0]\n\t"
                    "ps_merge11 %[wv], %[n1], %[n1]\n\t"
                    "ps_add     %[pd], %[wv], %[t1]\n\t"
                    : [pd] "=&f"(pdist), [p0] "=&f"(p0), [p1] "=&f"(p1),
                      [n0] "=&f"(n0), [n1] "=&f"(n1), [t0] "=&f"(t0), [t1] "=&f"(t1),
                      [wv] "=&f"(wv)
                    : [pp] "b"(&pos_nb[pidx]), [nb] "b"(nwbuf)
                    : "memory"
                );
            } else
#endif
            {
                T20Vec4 p = pos_nb[pidx];
                pdist = n_w.w + ((p.z * n_w.z) + ((p.x * n_w.x) + (p.y * n_w.y)));
            }
            float prad = pd[pidx].rad;
            if ((pdist - prad) < 0.0f) {
                T20Vec4 p = pos_nb[pidx];
                T20Vec4 contact = {
                    p.x - (n_w.x * pdist), p.y - (n_w.y * pdist),
                    p.z - (n_w.z * pdist), p.w - (n_w.w * pdist)
                };
                T20Vec4 prev = prev_nb[pidx];
                hit_pidx[nh] = pidx;
                old_prev[nh] = prev;
                t20_compute_collision_contact(
                    p, prev, n_w, contact, col_trans, col_lvel, col_avel,
                    prad, pd[pidx].fric, dt, &new_pos[nh], &fric_delta[nh]);
                nh++;
            }
        }
        if (nh != 0u) {
            t20_commit_collision_group4(pos_nb, prev_nb, nh, hit_pidx, new_pos, old_prev, fric_delta);
            any_hit = 1;
        }
    }
    for (uint32_t k = batch_end; k < cnt1; k++) {
        uint32_t pidx = (uint32_t)pidx_stack[k];
        float    pdist;
#ifdef __WIIU__
        if (__builtin_expect(ps_ok, 1)) {
            double p0, p1, n0, n1, t0, t1;
            __asm__ volatile(
                "psq_l   %[p0], 0(%[pp]), 0, 0\n\t"
                "psq_l   %[p1], 8(%[pp]), 0, 0\n\t"
                "psq_l   %[n0], 0(%[nb]), 0, 0\n\t"
                "psq_l   %[n1], 8(%[nb]), 0, 0\n\t"
                "ps_mul  %[t0], %[n0], %[p0]\n\t"
                "ps_mul  %[t1], %[n1], %[p1]\n\t"
                "ps_sum0 %[t0], %[t0], %[t0], %[t0]\n\t"
                "ps_sum0 %[t1], %[t1], %[t1], %[n1]\n\t"
                "ps_add  %[pd], %[t0], %[t1]\n\t"
                : [pd] "=&f"(pdist), [p0] "=&f"(p0), [p1] "=&f"(p1),
                  [n0] "=&f"(n0), [n1] "=&f"(n1), [t0] "=&f"(t0), [t1] "=&f"(t1)
                : [pp] "b"(&pos_nb[pidx]), [nb] "b"(nwbuf)
                : "memory"
            );
        } else
#endif
        {
            T20Vec4 p = pos_nb[pidx];
            pdist = ((n_w.x * p.x) + (n_w.y * p.y)) + ((n_w.z * p.z) + n_w.w);
        }
        float prad = pd[pidx].rad;
        if ((pdist - prad) < 0.0f) {
            T20Vec4 p  = pos_nb[pidx];
            float   nd = t20_fneg(pdist);
            T20Vec4 contact = {
                p.x + (n_w.x * nd), p.y + (n_w.y * nd),
                p.z + (n_w.z * nd), p.w + (n_w.w * nd)
            };
            t20_apply_collision_contact(
                &pos_nb[pidx], &prev_nb[pidx],
                n_w, contact, col_trans, col_lvel, col_avel,
                prad, pd[pidx].fric, dt);
            any_hit = 1;
        }
    }

    if (any_hit) {
        nb->pos_dirty  = 1u;
        nb->prev_dirty = 1u;
    }
    return 1;
}

int t20_try_collide_tapered_nb(
    Cpu *c, ClothNativeBuf *nb, int32_t col_idx, uint32_t ign_mask,
    uint32_t sim_data, uint32_t flag_w3, uint32_t flag_w4, uint32_t col_mode, float dt)
{
    const uint8_t *m = c->mem;
    if (col_mode != 0u || ((flag_w3 & 1u) && (flag_w4 & 1u))) return 0;
    uint32_t sd        = m_ldp32(m, sim_data + 24u);
    int32_t  num_parts = (int32_t)m_ld32(m, sd + 72u);
    if (num_parts < 1 || !cloth_nbuf_matches(m, nb, sim_data)) return 0;

    uint32_t cols_base  = m_ldp32(m, sim_data + 400u);
    uint32_t collidable = cols_base + (uint32_t)(col_idx * 160);
    uint32_t shape      = m_ldp32(m, collidable + 0x88u);

    T20Vec4 c0        = m_ldv4(m, collidable + 0x20u);
    T20Vec4 c1        = m_ldv4(m, collidable + 0x30u);
    T20Vec4 c2        = m_ldv4(m, collidable + 0x40u);
    T20Vec4 col_trans = m_ldv4(m, collidable + 0x50u);
    T20Vec4 col_lvel  = m_ldv4(m, collidable + 0x60u);
    T20Vec4 col_avel  = m_ldv4(m, collidable + 0x70u);

    T20Vec4 lp0 = m_ldv4(m, shape + 0x20u);
    T20Vec4 lp1 = m_ldv4(m, shape + 0x30u);
    float   r0  = m_ldf32(m, shape + 0x90u);
    float   r1  = m_ldf32(m, shape + 0x94u);

    // Transform both endpoints (exact order of 0x030950e0 & 0x03095050)
    T20Vec4 wp0 = {
        col_trans.x + ((c2.x * lp0.z) + ((c0.x * lp0.x) + (c1.x * lp0.y))),
        col_trans.y + ((c2.y * lp0.z) + ((c0.y * lp0.x) + (c1.y * lp0.y))),
        col_trans.z + ((c2.z * lp0.z) + ((c0.z * lp0.x) + (c1.z * lp0.y))),
        col_trans.w + ((c2.w * lp0.z) + ((c0.w * lp0.x) + (c1.w * lp0.y)))
    };
    T20Vec4 wp1 = {
        col_trans.x + ((c2.x * lp1.z) + ((c0.x * lp1.x) + (c1.x * lp1.y))),
        col_trans.y + ((c2.y * lp1.z) + ((c0.y * lp1.x) + (c1.y * lp1.y))),
        col_trans.z + ((c2.z * lp1.z) + ((c0.z * lp1.x) + (c1.z * lp1.y))),
        col_trans.w + ((c2.w * lp1.z) + ((c0.w * lp1.x) + (c1.w * lp1.y)))
    };

    // Exact 0x030950e0 world AABB expanded by max particle radius ([sd + 0xe0])
    float big     = m_ldf32(m, m_ldp32(m, 0x043275e0u) + 0x240u); // 0x7f7fffee
    float neg_big = t20_fneg(big);
    float mprad   = m_ldf32(m, sd + 0xe0u);
    float aabb_min_x = t20_fmin(t20_fmin(big, t20_fmin(big, wp0.x) - r0), t20_fmin(big, wp1.x) - r1) - mprad;
    float aabb_min_y = t20_fmin(t20_fmin(big, t20_fmin(big, wp0.y) - r0), t20_fmin(big, wp1.y) - r1) - mprad;
    float aabb_min_z = t20_fmin(t20_fmin(big, t20_fmin(big, wp0.z) - r0), t20_fmin(big, wp1.z) - r1) - mprad;
    float aabb_max_x = t20_fmax(t20_fmax(neg_big, t20_fmax(neg_big, wp0.x) + r0), t20_fmax(neg_big, wp1.x) + r1) + mprad;
    float aabb_max_y = t20_fmax(t20_fmax(neg_big, t20_fmax(neg_big, wp0.y) + r0), t20_fmax(neg_big, wp1.y) + r1) + mprad;
    float aabb_max_z = t20_fmax(t20_fmax(neg_big, t20_fmax(neg_big, wp0.z) + r0), t20_fmax(neg_big, wp1.z) + r1) + mprad;

    // Must ensure nb->pos is synced before broadphase AABB culling
    cloth_nbuf_ensure_valid(m, nb);

    T20Vec4 *pos_nb      = nb->pos;
    T20Vec4 *prev_nb     = nb->prev;
    const ClothPData *pd = nb->pdata;

    uint16_t pidx_stack[CLOTH_NBUF_MAX];
    uint32_t cnt1 = 0u;
    if (ign_mask & 1u) {
        for (int32_t i = 0; i < num_parts; i++) {
            T20Vec4 p = pos_nb[i];
            if (p.x >= aabb_min_x && p.y >= aabb_min_y && p.z >= aabb_min_z &&
                aabb_max_x >= p.x && aabb_max_y >= p.y && aabb_max_z >= p.z &&
                pd[i].inv_mass != 0.0f) {
                pidx_stack[cnt1++] = (uint16_t)i;
            }
        }
    } else {
        int32_t  sh       = (col_idx < 30) ? col_idx : 30;
        uint32_t bit_mask = 1u << ((uint32_t)sh & 31u);
        uint32_t masks    = m_ldp32(m, sd + 232u);
        for (int32_t i = 0; i < num_parts; i++) {
            if ((m_ld32(m, masks + ((uint32_t)i << 2)) & bit_mask) != 0u) {
                T20Vec4 p = pos_nb[i];
                if (p.x >= aabb_min_x && p.y >= aabb_min_y && p.z >= aabb_min_z &&
                    aabb_max_x >= p.x && aabb_max_y >= p.y && aabb_max_z >= p.z) {
                    pidx_stack[cnt1++] = (uint16_t)i;
                }
            }
        }
    }

    int32_t idx_alloc_sz = (int32_t)((((uint32_t)num_parts << 1) + 127u) & 0xffffff80u);
    int32_t f4_sz        = (cnt1 != 0u) ? (int32_t)(((cnt1 << 2) + 127u) & 0xffffff80u) : 0;
    if (!t20_lifo_fast_noop_ok(c, idx_alloc_sz + 2 * f4_sz)) return 0;
    if (cnt1 == 0u) return 1;

    // Exact 0x03094e40 tapered capsule world constructor (guards fall back to guest if warning would fire)
    int     r0_gt  = (r0 > r1);
    float   bigR   = r0_gt ? r0 : r1;
    float   smallR = r0_gt ? r1 : r0;
    T20Vec4 bigP   = r0_gt ? wp0 : wp1;
    T20Vec4 smallP = r0_gt ? wp1 : wp0;
    float   dR     = bigR - smallR;
    if (!((dR / bigR) >= m_ldf32(m, 0x039d6068u))) return 0; // < 0.02f warning fallback

    T20Vec4 v      = { bigP.x - smallP.x, bigP.y - smallP.y, bigP.z - smallP.z, bigP.w - smallP.w };
    float   v_sq   = ((v.x * v.x) + (v.y * v.y)) + (v.z * v.z);
    float   inv_l  = t20_arm_rsqrt2_safe(v_sq);
    float   len    = v_sq * inv_l;
    T20Vec4 axis   = { v.x * inv_l, v.y * inv_l, v.z * inv_l, v.w * inv_l };
    float   sin_th = dR / len;
    if (!(sin_th <= 1.0f)) return 0; // > 1.0f warning fallback

    float s4       = (len * len) - (dR * dR);
    float s5       = dR * len;
    float s10      = (bigR * s4) / s5;
    float apex_d   = smallR / sin_th;
    T20Vec4 apex   = {
        smallP.x - (axis.x * apex_d), smallP.y - (axis.y * apex_d),
        smallP.z - (axis.z * apex_d), smallP.w - (axis.w * apex_d)
    };
    float rad_sq   = (bigR * s10) * sin_th;
    if (!(rad_sq >= 0.0f)) return 0;
    float h_rad    = t20_sqrtf(rad_sq);
    float tan_th   = h_rad / s10;
    float neg_tan  = t20_fneg(tan_th);
    float hyp_sq   = (s10 * s10) + (h_rad * h_rad);
    if (!(hyp_sq >= 0.0f)) return 0;
    float cos_th   = s10 / t20_sqrtf(hyp_sq);

    float    eps       = m_ldf32(m, m_ldp32(m, 0x0432cc78u)); // 0x34000000
    uint32_t batch_end = cnt1 & ~15u;
    int      any_hit   = 0;
    int      sr_ok     = (smallR >= 0.0f && smallR < 1e18f);
    int      br_ok     = (bigR   >= 0.0f && bigR   < 1e18f);

    for (uint32_t g = 0u; g < batch_end; g += 4u) {
        uint32_t hit_pidx[4];
        T20Vec4  new_pos[4], old_prev[4], fric_delta[4];
        uint32_t nh = 0u;
        for (uint32_t lane = 0u; lane < 4u; lane++) {
            uint32_t pidx     = (uint32_t)pidx_stack[g + lane];
            float    prad     = pd[pidx].rad;
            T20Vec4  p        = pos_nb[pidx];
            T20Vec4  rel      = { p.x - apex.x, p.y - apex.y, p.z - apex.z, p.w - apex.w };
            float    proj     = (rel.z * axis.z) + ((rel.x * axis.x) + (rel.y * axis.y));
            T20Vec4  c1v      = t20_arm_cross(rel, axis);
            T20Vec4  perp     = t20_arm_cross(axis, c1v);
            float    perp_sq  = eps + ((perp.z * perp.z) + ((perp.x * perp.x) + (perp.y * perp.y)));
            float    inv_perp = t20_arm_rsqrt2_safe(perp_sq);
            float    perp_len = perp_sq * inv_perp;

            T20Vec4 normal, contact;
            float   t_small = apex_d + (neg_tan * perp_len);
            float   t_big   = len + t_small;
            if (t_small > proj) {
                T20Vec4 d = { p.x - smallP.x, p.y - smallP.y, p.z - smallP.z, p.w - smallP.w };
                float d2  = ((d.x * d.x) + (d.y * d.y)) + (d.z * d.z);
                if (__builtin_expect(sr_ok && prad >= 0.0f && prad < 1e18f, 1)) {
                    float sr = smallR + prad;
                    if (__builtin_expect(d2 > (sr * sr) * 1.01f + 1e-4f, 1)) continue;
                }
                float id   = t20_arm_rsqrt2_safe(d2);
                float dist = (d2 * id) - smallR;
                if (!((dist - prad) < 0.0f)) continue;
                normal.x  = d.x * id; normal.y = d.y * id; normal.z = d.z * id; normal.w = d.w * id;
                contact.x = smallP.x + (normal.x * smallR);
                contact.y = smallP.y + (normal.y * smallR);
                contact.z = smallP.z + (normal.z * smallR);
                contact.w = smallP.w + (normal.w * smallR);
            } else if (proj > t_big) {
                T20Vec4 d = { p.x - bigP.x, p.y - bigP.y, p.z - bigP.z, p.w - bigP.w };
                float d2  = ((d.x * d.x) + (d.y * d.y)) + (d.z * d.z);
                if (__builtin_expect(br_ok && prad >= 0.0f && prad < 1e18f, 1)) {
                    float sr = bigR + prad;
                    if (__builtin_expect(d2 > (sr * sr) * 1.01f + 1e-4f, 1)) continue;
                }
                float id   = t20_arm_rsqrt2_safe(d2);
                float dist = (d2 * id) - bigR;
                if (!((dist - prad) < 0.0f)) continue;
                normal.x  = d.x * id; normal.y = d.y * id; normal.z = d.z * id; normal.w = d.w * id;
                contact.x = bigP.x + (normal.x * bigR);
                contact.y = bigP.y + (normal.y * bigR);
                contact.z = bigP.z + (normal.z * bigR);
                contact.w = bigP.w + (normal.w * bigR);
            } else {
                float dist = (perp_len - (proj * tan_th)) * cos_th;
                if (!((dist - prad) < 0.0f)) continue;
                T20Vec4 nr = {
                    (cos_th * (perp.x * inv_perp)) - (axis.x * sin_th),
                    (cos_th * (perp.y * inv_perp)) - (axis.y * sin_th),
                    (cos_th * (perp.z * inv_perp)) - (axis.z * sin_th),
                    (cos_th * (perp.w * inv_perp)) - (axis.w * sin_th)
                };
                float n2 = ((nr.x * nr.x) + (nr.y * nr.y)) + (nr.z * nr.z);
                float in = t20_arm_rsqrt1_safe(n2); // 1 NR step in 0x030953b0!
                normal.x  = nr.x * in; normal.y = nr.y * in; normal.z = nr.z * in; normal.w = nr.w * in;
                contact.x = p.x - (normal.x * dist);
                contact.y = p.y - (normal.y * dist);
                contact.z = p.z - (normal.z * dist);
                contact.w = p.w - (normal.w * dist);
            }

            T20Vec4 prev = prev_nb[pidx];
            hit_pidx[nh] = pidx;
            old_prev[nh] = prev;
            t20_compute_collision_contact(
                p, prev, normal, contact, col_trans, col_lvel, col_avel,
                prad, pd[pidx].fric, dt, &new_pos[nh], &fric_delta[nh]);
            nh++;
        }
        if (nh != 0u) {
            t20_commit_collision_group4(pos_nb, prev_nb, nh, hit_pidx, new_pos, old_prev, fric_delta);
            any_hit = 1;
        }
    }
    for (uint32_t k = batch_end; k < cnt1; k++) {
        uint32_t pidx     = (uint32_t)pidx_stack[k];
        float    prad     = pd[pidx].rad;
        T20Vec4  p        = pos_nb[pidx];
        T20Vec4  rel      = { p.x - apex.x, p.y - apex.y, p.z - apex.z, p.w - apex.w };
        float    proj     = ((rel.x * axis.x) + (rel.y * axis.y)) + (rel.z * axis.z);
        T20Vec4  c1v      = t20_arm_cross(rel, axis);
        T20Vec4  perp     = t20_arm_cross(axis, c1v);
        float    perp_sq  = ((perp.x * perp.x) + (perp.y * perp.y)) + (perp.z * perp.z);
        float    inv_perp = t20_arm_rsqrt2_safe(perp_sq);
        float    perp_len = perp_sq * inv_perp;

        T20Vec4 normal, contact;
        float   t_small = apex_d - (perp_len * tan_th);
        if (proj <= t_small) {
            T20Vec4 d = { p.x - smallP.x, p.y - smallP.y, p.z - smallP.z, p.w - smallP.w };
            float d2  = ((d.x * d.x) + (d.y * d.y)) + (d.z * d.z);
            if (__builtin_expect(sr_ok && prad >= 0.0f && prad < 1e18f, 1)) {
                float sr = smallR + prad;
                if (__builtin_expect(d2 > (sr * sr) * 1.01f + 1e-4f, 1)) continue;
            }
            float id   = t20_arm_rsqrt2_safe(d2);
            float dist = (d2 * id) - smallR;
            if (!((dist - prad) < 0.0f)) continue;
            normal.x  = d.x * id; normal.y = d.y * id; normal.z = d.z * id; normal.w = d.w * id;
            contact.x = smallP.x + (normal.x * smallR);
            contact.y = smallP.y + (normal.y * smallR);
            contact.z = smallP.z + (normal.z * smallR);
            contact.w = smallP.w + (normal.w * smallR);
        } else if (proj >= (t_small + len)) {
            T20Vec4 d = { p.x - bigP.x, p.y - bigP.y, p.z - bigP.z, p.w - bigP.w };
            float d2  = ((d.x * d.x) + (d.y * d.y)) + (d.z * d.z);
            if (__builtin_expect(br_ok && prad >= 0.0f && prad < 1e18f, 1)) {
                float sr = bigR + prad;
                if (__builtin_expect(d2 > (sr * sr) * 1.01f + 1e-4f, 1)) continue;
            }
            float id   = t20_arm_rsqrt2_safe(d2);
            float dist = (d2 * id) - bigR;
            if (!((dist - prad) < 0.0f)) continue;
            normal.x  = d.x * id; normal.y = d.y * id; normal.z = d.z * id; normal.w = d.w * id;
            contact.x = bigP.x + (normal.x * bigR);
            contact.y = bigP.y + (normal.y * bigR);
            contact.z = bigP.z + (normal.z * bigR);
            contact.w = bigP.w + (normal.w * bigR);
        } else {
            float neg_d = ((proj * tan_th) - perp_len) * cos_th;
            float dist  = t20_fneg(neg_d);
            if (!((dist - prad) < 0.0f)) continue;
            T20Vec4 nr = {
                ((perp.x * inv_perp) * cos_th) - (axis.x * sin_th),
                ((perp.y * inv_perp) * cos_th) - (axis.y * sin_th),
                ((perp.z * inv_perp) * cos_th) - (axis.z * sin_th),
                ((perp.w * inv_perp) * cos_th) - (axis.w * sin_th)
            };
            float n2 = ((nr.x * nr.x) + (nr.y * nr.y)) + (nr.z * nr.z);
            float in = t20_arm_rsqrt2_safe(n2); // 2 NR steps in 0x03095190!
            normal.x  = nr.x * in; normal.y = nr.y * in; normal.z = nr.z * in; normal.w = nr.w * in;
            contact.x = p.x + (neg_d * normal.x);
            contact.y = p.y + (neg_d * normal.y);
            contact.z = p.z + (neg_d * normal.z);
            contact.w = p.w + (neg_d * normal.w);
        }

        t20_apply_collision_contact(
            &pos_nb[pidx], &prev_nb[pidx],
            normal, contact, col_trans, col_lvel, col_avel,
            prad, pd[pidx].fric, dt);
        any_hit = 1;
    }

    if (any_hit) {
        nb->pos_dirty  = 1u;
        nb->prev_dirty = 1u;
    }
    return 1;
}

// ============================================================================
// 5c. 0x03125c50: hclSimulateOperator::collideCollidables (197 insns)
//     Direct-C bridge from 0x03126070 -> 0x03126500_nb (zero rt_dispatch / zero flush!)
// ============================================================================

void hle_game_03125c50_nb(Cpu *c, ClothNativeBuf *nb) {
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
                int handled_nb = 0;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(CLOTH_CHAIN_TEST)
                if (stype == 0u) {
                    handled_nb = t20_try_collide_sphere_nb(
                        c, nb, ci, w1, sim_data, w3, w_sp4, col_mode, dt);
                } else if (stype == 1u) {
                    handled_nb = t20_try_collide_plane_nb(
                        c, nb, ci, w1, sim_data, w3, w_sp4, col_mode, dt);
                } else if (stype == 3u) {
                    handled_nb = t20_try_collide_tapered_nb(
                        c, nb, ci, w1, sim_data, w3, w_sp4, col_mode, dt);
                }
#endif
                if (!handled_nb) {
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

void hle_game_03125c50(Cpu *c) {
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

void hle_game_03126070_nb(Cpu *c, ClothNativeBuf *nb) {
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

void hle_game_03126070(Cpu *c) {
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
#ifdef __WIIU__
    float __attribute__((aligned(16))) aa[12];
    float __attribute__((aligned(16))) bb[12];
    float __attribute__((aligned(16))) oo[12];
    const float *ap = a;
    const float *bp = b;
    float *op = out;
    if ((((uintptr_t)a) & 7u) != 0u)   { memcpy(aa, a, sizeof(aa)); ap = aa; }
    if ((((uintptr_t)b) & 7u) != 0u)   { memcpy(bb, b, sizeof(bb)); bp = bb; }
    if ((((uintptr_t)out) & 7u) != 0u) { op = oo; }

    static const float __attribute__((aligned(8))) k_zero2[2] = { 0.0f, 0.0f };
    double b0a, b0b, b1a, b1b, b2a, b2b, vz, a01, a23, oa, ob;
    __asm__ volatile(
        "psq_l      %[b0a],  0(%[b]), 0, 0\n\t"
        "psq_l      %[b0b],  8(%[b]), 0, 0\n\t"
        "psq_l      %[b1a], 16(%[b]), 0, 0\n\t"
        "psq_l      %[b1b], 24(%[b]), 0, 0\n\t"
        "psq_l      %[b2a], 32(%[b]), 0, 0\n\t"
        "psq_l      %[b2b], 40(%[b]), 0, 0\n\t"
        "psq_l      %[vz],   0(%[z]), 0, 0\n\t"
        // Row 0
        "psq_l      %[a01],  0(%[a]), 0, 0\n\t"
        "psq_l      %[a23],  8(%[a]), 0, 0\n\t"
        "ps_muls0   %[oa],  %[b0a], %[a01]\n\t"
        "ps_muls0   %[ob],  %[b0b], %[a01]\n\t"
        "ps_madds1  %[oa],  %[b1a], %[a01], %[oa]\n\t"
        "ps_madds1  %[ob],  %[b1b], %[a01], %[ob]\n\t"
        "ps_madds0  %[oa],  %[b2a], %[a23], %[oa]\n\t"
        "ps_madds0  %[ob],  %[b2b], %[a23], %[ob]\n\t"
        "ps_add     %[oa],  %[vz],  %[oa]\n\t"
        "ps_merge01 %[a01], %[vz],  %[a23]\n\t"
        "ps_add     %[ob],  %[a01], %[ob]\n\t"
        "psq_st     %[oa],   0(%[o]), 0, 0\n\t"
        "psq_st     %[ob],   8(%[o]), 0, 0\n\t"
        // Row 1
        "psq_l      %[a01], 16(%[a]), 0, 0\n\t"
        "psq_l      %[a23], 24(%[a]), 0, 0\n\t"
        "ps_muls0   %[oa],  %[b0a], %[a01]\n\t"
        "ps_muls0   %[ob],  %[b0b], %[a01]\n\t"
        "ps_madds1  %[oa],  %[b1a], %[a01], %[oa]\n\t"
        "ps_madds1  %[ob],  %[b1b], %[a01], %[ob]\n\t"
        "ps_madds0  %[oa],  %[b2a], %[a23], %[oa]\n\t"
        "ps_madds0  %[ob],  %[b2b], %[a23], %[ob]\n\t"
        "ps_add     %[oa],  %[vz],  %[oa]\n\t"
        "ps_merge01 %[a01], %[vz],  %[a23]\n\t"
        "ps_add     %[ob],  %[a01], %[ob]\n\t"
        "psq_st     %[oa],  16(%[o]), 0, 0\n\t"
        "psq_st     %[ob],  24(%[o]), 0, 0\n\t"
        // Row 2
        "psq_l      %[a01], 32(%[a]), 0, 0\n\t"
        "psq_l      %[a23], 40(%[a]), 0, 0\n\t"
        "ps_muls0   %[oa],  %[b0a], %[a01]\n\t"
        "ps_muls0   %[ob],  %[b0b], %[a01]\n\t"
        "ps_madds1  %[oa],  %[b1a], %[a01], %[oa]\n\t"
        "ps_madds1  %[ob],  %[b1b], %[a01], %[ob]\n\t"
        "ps_madds0  %[oa],  %[b2a], %[a23], %[oa]\n\t"
        "ps_madds0  %[ob],  %[b2b], %[a23], %[ob]\n\t"
        "ps_add     %[oa],  %[vz],  %[oa]\n\t"
        "ps_merge01 %[a01], %[vz],  %[a23]\n\t"
        "ps_add     %[ob],  %[a01], %[ob]\n\t"
        "psq_st     %[oa],  32(%[o]), 0, 0\n\t"
        "psq_st     %[ob],  40(%[o]), 0, 0\n\t"
        : [b0a] "=&f"(b0a), [b0b] "=&f"(b0b), [b1a] "=&f"(b1a), [b1b] "=&f"(b1b),
          [b2a] "=&f"(b2a), [b2b] "=&f"(b2b), [vz] "=&f"(vz),
          [a01] "=&f"(a01), [a23] "=&f"(a23), [oa] "=&f"(oa), [ob] "=&f"(ob)
        : [a] "b"(ap), [b] "b"(bp), [o] "b"(op), [z] "b"(k_zero2), "m"(k_zero2)
        : "memory"
    );
    if (op == oo) memcpy(out, oo, sizeof(oo));
#else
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
#endif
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

void hle_game_02f61700(Cpu *c) {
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

    uint32_t out_meshes = m_ldp32(m, out_obj + 48u);
    int      do_pmat    = ((m_ld32(m, self + 72u) & (1u << 17)) != 0u) && !(flag_w5 & 1u);
    float __attribute__((aligned(16))) pm_hoisted[12];
    if (do_pmat) {
        for (int k = 0; k < 12; k++) pm_hoisted[k] = m_ldf32(m, p_mat34 + ((uint32_t)k << 2));
    }
    uint32_t c_cnt_h = m_ld32(m, x22 + 8u);
    uint32_t c_arr_h = m_ldp32(m, x22 + 16u);
    uint32_t lvl1_h  = (c_cnt_h > (uint32_t)c_idx) ? (c_arr_h + ((uint32_t)c_idx << 4)) : c_arr_h;
    uint32_t m_cnt_h = m_ld32(m, lvl1_h);
    uint32_t m_arr_h = m_ldp32(m, lvl1_h + 8u);

    for (int32_t mi = 0; mi < mesh_cnt; mi++) {
        uint32_t mesh = m_ldp32(m, out_meshes + ((uint32_t)mi << 3));
        if (mesh == 0u) continue;
        int32_t bone_cnt = (int32_t)m_ld32(m, mesh + 32u);
        if (bone_cnt < 1) continue;

        uint32_t lvl2_h      = ((uint32_t)mi < m_cnt_h) ? (m_arr_h + ((uint32_t)mi << 4)) : m_arr_h;
        uint32_t b_cnt_h     = m_ld32(m, lvl2_h);
        uint32_t b_arr_h     = m_ldp32(m, lvl2_h + 8u);
        uint32_t mesh_xf_arr = m_ldp32(m, mesh + 24u);

        for (int32_t bi = 0; bi < bone_cnt; bi++) {
            uint32_t binfo = ((uint32_t)bi < b_cnt_h) ? (b_arr_h + (uint32_t)(bi * 168)) : b_arr_h;

            int16_t b0 = (int16_t)m_ld16(m, binfo + 112u);
            if (b0 == -1) continue;
            int16_t  b1     = (int16_t)m_ld16(m, binfo + 114u);
            uint32_t bflags = m_ld32(m, binfo + 132u);
            if (b1 == -1 || (bflags & 1u) == 0u) continue;

            uint32_t xf_va = mesh_xf_arr + ((uint32_t)bi << 6);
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
            if (do_pmat) {
                float __attribute__((aligned(16))) bm[12], om[12];
                bm[0] = c0x; bm[1] = c1x; bm[2] = c2x; bm[3]  = tx;
                bm[4] = c0y; bm[5] = c1y; bm[6] = c2y; bm[7]  = ty;
                bm[8] = c0z; bm[9] = c1z; bm[10] = c2z; bm[11] = tz;
                t20_mat34_mul_fmla(om, pm_hoisted, bm);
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
#ifdef GAME_HOT_HLE_STANDALONE
                t20_call(c, 0x01058f00ull, 0x02f626dcull);
#else
                {
                    uint64_t saved_lr = c->x[30];
                    c->x[30] = 0x02f626dcull;
                    hle_game_01058f00(c);
                    c->x[30] = saved_lr;
                }
#endif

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
#ifdef GAME_HOT_HLE_STANDALONE
                t20_call(c, 0x02a01070ull, 0x02f6285cull);
#else
                {
                    uint64_t saved_lr = c->x[30];
                    c->x[30] = 0x02f6285cull;
                    hle_game_02a01070(c);
                    c->x[30] = saved_lr;
                }
#endif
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
#ifdef GAME_HOT_HLE_STANDALONE
                t20_call(c, 0x01058f00ull, 0x02f62e14ull);
#else
                {
                    uint64_t saved_lr = c->x[30];
                    c->x[30] = 0x02f62e14ull;
                    hle_game_01058f00(c);
                    c->x[30] = saved_lr;
                }
#endif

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

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(T20_CLOTH_SMP_TEST)
typedef struct {
    uint32_t self;
    uint32_t sp_mat;
    uint32_t ctx_x3;
    uint32_t err_buf;
    uint32_t w24;
    float    dt;
    uint32_t inst_indices[16];
} T20F5fa00Batch;

// Verify >= 2 active PhiveCloth bone-output instances in 0x02f5fa00 are 100% disjoint and
// free of NaNs / error-returns / side-effect callbacks before fanning out across Core 1 + Core 2.
static __attribute__((noinline)) uint32_t t20_f5fa00_prepare_batch(
    const uint8_t *m, uint32_t self, uint32_t x22, int32_t cnt, uint32_t w24,
    T20F5fa00Batch *out)
{
    if (cnt < 2 || cnt > 16) return 0u;
    uint32_t cur_cnt = m_ld32(m, self + 16u);
    uint32_t arr     = m_ldp32(m, self + 24u);
    if (cur_cnt < (uint32_t)cnt || arr == 0u) return 0u;

    uint32_t bone_keys[256];
    uint32_t n_keys = 0u;
    uint32_t n_elig = 0u;

    for (int32_t i = 0; i < cnt; i++) {
        uint32_t elem  = arr + (uint32_t)(i * 72);
        uint32_t flags = m_ld32(m, elem + 24u);
        if ((flags & 8u) != 0u) continue;
        if ((flags & 3u) == 0u) {
            if ((flags & (1u << 12)) == 0u) return 0u; // Would call 0x02f645e0
            continue;
        }
        if (m_ld32(m, elem + 32u) == 0u) continue;
        if ((flags & (1u << 10)) != 0u) {
            if (m_ld8(m, elem + 25u) & 0x10u) return 0u; // Would call 0x02f64320
            continue;
        }
        // Reject post-call 0x02f64320, early-abort bit 0x20, or debug hook bit 0x20 in elem+24
        if ((m_ld8(m, elem + 25u) & 0x30u) != 0u || (m_ld8(m, elem + 24u) & 0x20u) != 0u) {
            return 0u;
        }
        uint32_t out_obj = m_ldp32(m, elem);
        if (out_obj == 0u) return 0u;
        if ((w24 & 1u) == 0u && m_ldf32(m, elem + 28u) == 0.0f) continue;

        int32_t mesh_cnt = (int32_t)m_ld32(m, out_obj + 56u);
        if (mesh_cnt < 1) continue;
        uint32_t c_cnt = m_ld32(m, x22 + 8u);
        uint32_t c_arr = m_ldp32(m, x22 + 16u);
        uint32_t lvl1  = (c_cnt > (uint32_t)i) ? (c_arr + ((uint32_t)i << 4)) : c_arr;
        uint32_t m_cnt = m_ld32(m, lvl1);
        uint32_t m_arr = m_ldp32(m, lvl1 + 8u);

        uint32_t inst_key_start = n_keys;
        for (int32_t mi = 0; mi < mesh_cnt; mi++) {
            uint32_t mesh = m_ldp32(m, m_ldp32(m, out_obj + 48u) + ((uint32_t)mi << 3));
            if (mesh == 0u) continue;
            int32_t bone_cnt = (int32_t)m_ld32(m, mesh + 32u);
            if (bone_cnt < 1) continue;
            uint32_t lvl2  = ((uint32_t)mi < m_cnt) ? (m_arr + ((uint32_t)mi << 4)) : m_arr;
            uint32_t b_cnt = m_ld32(m, lvl2);
            uint32_t b_arr = m_ldp32(m, lvl2 + 8u);
            uint32_t xf_b  = m_ldp32(m, mesh + 24u);

            for (int32_t bi = 0; bi < bone_cnt; bi++) {
                uint32_t binfo = ((uint32_t)bi < b_cnt) ? (b_arr + (uint32_t)(bi * 168)) : b_arr;
                int16_t b0 = (int16_t)m_ld16(m, binfo + 112u);
                if (b0 == -1) continue;
                int16_t b1 = (int16_t)m_ld16(m, binfo + 114u);
                if (b1 == -1 || (m_ld32(m, binfo + 132u) & 1u) == 0u) continue;

                // Bail to serial if any input float is NaN (preserves exact err_buf ordering)
                uint32_t xf_va = xf_b + ((uint32_t)bi << 6);
                if (t20_is_nan_u32(m_ld32(m, xf_va + 0u))  || t20_is_nan_u32(m_ld32(m, xf_va + 4u))  ||
                    t20_is_nan_u32(m_ld32(m, xf_va + 8u))  || t20_is_nan_u32(m_ld32(m, xf_va + 16u)) ||
                    t20_is_nan_u32(m_ld32(m, xf_va + 20u)) || t20_is_nan_u32(m_ld32(m, xf_va + 24u)) ||
                    t20_is_nan_u32(m_ld32(m, xf_va + 32u)) || t20_is_nan_u32(m_ld32(m, xf_va + 36u)) ||
                    t20_is_nan_u32(m_ld32(m, xf_va + 40u)) || t20_is_nan_u32(m_ld32(m, xf_va + 48u)) ||
                    t20_is_nan_u32(m_ld32(m, xf_va + 52u)) || t20_is_nan_u32(m_ld32(m, xf_va + 56u))) {
                    return 0u;
                }
                uint32_t key = (((uint32_t)(uint16_t)b0) << 16) | (uint32_t)(uint16_t)b1;
                // Check against all prior instances' output bones (disjointness proof!)
                for (uint32_t k = 0u; k < inst_key_start; k++) {
                    if (bone_keys[k] == key) return 0u;
                }
                if (n_keys >= 256u) return 0u;
                bone_keys[n_keys++] = key;
            }
        }
        out->inst_indices[n_elig++] = (uint32_t)i;
    }
    return (n_elig >= 2u) ? n_elig : 0u;
}

static void t20_f5fa00_c2_worker(Cpu *c, uint32_t idx, void *user) {
    const T20F5fa00Batch *b = (const T20F5fa00Batch *)user;
    c->x[0] = (uint64_t)b->self;
    c->x[1] = (uint64_t)b->inst_indices[idx];
    c->x[2] = (uint64_t)b->sp_mat;
    c->x[3] = (uint64_t)b->ctx_x3;
    c->x[4] = (uint64_t)b->err_buf;
    c->x[5] = (uint64_t)b->w24;
    t20_v_set_f32_zero_hi(c, 0u, b->dt);
    hle_game_02f61700(c);
}
#endif

// ============================================================================
// 6b. 0x02f614b0: PhiveCloth coupled-cloth scale/matrix update (145 insns, 0-ULP)
//     Inlines unit-scale early-out of 0x02f63040 (99.9% PlayerHair path) + exact fmla matmul.
// ============================================================================

static uint32_t t20_call_02f63040(Cpu *c, uint32_t dst_va, uint32_t src_va,
                                  uint32_t inv_flag, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    float m00 = m_ldf32(m, src_va + 0x00u), m10 = m_ldf32(m, src_va + 0x10u), m20 = m_ldf32(m, src_va + 0x20u);
    float m01 = m_ldf32(m, src_va + 0x04u), m11 = m_ldf32(m, src_va + 0x14u), m21 = m_ldf32(m, src_va + 0x24u);
    float m02 = m_ldf32(m, src_va + 0x08u), m12 = m_ldf32(m, src_va + 0x18u), m22 = m_ldf32(m, src_va + 0x28u);

    float l0 = t20_sqrtf(((m00 * m00) + (m10 * m10)) + (m20 * m20));
    float l1 = t20_sqrtf(((m01 * m01) + (m11 * m11)) + (m21 * m21));
    float l2 = t20_sqrtf(((m02 * m02) + (m12 * m12)) + (m22 * m22));

    if (__builtin_expect(l0 == l0 && l1 == l1 && l2 == l2, 1)) {
        float min_s = m_ldf32(m, 0x039d6404u); // 0.001f
        float s0 = (l0 > min_s) ? l0 : min_s;
        float s1 = (l1 > min_s) ? l1 : min_s;
        float s2 = (l2 > min_s) ? l2 : min_s;

        uint32_t ref_va = m_ldp32(m, 0x042d17a8u);
        float hi = m_ldf32(m, 0x039d6484u);
        float lo = m_ldf32(m, 0x039d6400u);
        float d0 = s0 - m_ldf32(m, ref_va + 0u);
        float d1 = s1 - m_ldf32(m, ref_va + 4u);
        float d2 = s2 - m_ldf32(m, ref_va + 8u);
        if (__builtin_expect(d0 <= hi && d0 >= lo &&
                             d1 <= hi && d1 >= lo &&
                             d2 <= hi && d2 >= lo, 1)) {
            return 0u;
        }
    }

    c->x[1] = (uint64_t)dst_va;
    c->x[2] = (uint64_t)src_va;
    c->x[3] = (uint64_t)inv_flag;
    t20_call(c, 0x02f63040ull, ret_lr);
    return (uint32_t)c->x[0];
}

void hle_game_02f614b0(Cpu *c) {
    uint8_t *m      = c->mem;
    uint32_t self   = (uint32_t)c->x[0];
    uint32_t out_va = (uint32_t)c->x[1];
    uint32_t owner  = (uint32_t)c->x[2];

    uint64_t saved_sp = c->sp;
    uint32_t sp_base  = (uint32_t)(saved_sp - 0xc0ull);
    c->sp             = (uint64_t)sp_base;
    uint32_t sp_mat   = sp_base + 0x00u; // sp
    uint32_t sp_mat_b = sp_base + 0x30u; // sp + 0x30
    uint32_t sp_mat_a = sp_base + 0x60u; // x29 - 0x50

    uint32_t id_va = m_ldp32(m, 0x042d17b0u);
    memcpy(m + sp_mat_a, m + id_va, 48u);
    memcpy(m + sp_mat_b, m + id_va, 48u);

    if (owner != 0u) {
        uint32_t p50 = m_ldp32(m, owner + 0x50u);
        if (p50 == 0u) {
            c->sp   = saved_sp;
            c->x[0] = 0ull;
            return;
        }
        uint32_t p28 = m_ldp32(m, p50 + 0x28u);
        if (p28 == 0u) {
            c->sp   = saved_sp;
            c->x[0] = 0ull;
            return;
        }
        uint32_t vobj = m_ldp32(m, m_ldp32(m, m_ldp32(m, p28 + 0x38u)));
        uint64_t vfn  = m_ld64(m, m_ldp32(m, vobj) + 0x70u);
        c->x[0] = (uint64_t)vobj;
        c->x[1] = (uint64_t)sp_mat;
        c->x[2] = 0ull;
        t20_call(c, vfn, 0x02f6153cull);

        (void)t20_call_02f63040(c, sp_mat_a, sp_mat, 1u, 0x02f6154cull);
        (void)t20_call_02f63040(c, sp_mat_b, sp_mat, 0u, 0x02f6155cull);
    }

    memcpy(m + sp_mat, m + id_va, 48u);
    uint32_t s50 = m_ldp32(m, self + 0x50u);
    if (s50 == 0u) {
        c->sp   = saved_sp;
        c->x[0] = 0ull;
        return;
    }
    uint32_t s28 = m_ldp32(m, s50 + 0x28u);
    if (s28 == 0u) {
        c->sp   = saved_sp;
        c->x[0] = 0ull;
        return;
    }

    uint32_t sobj = m_ldp32(m, m_ldp32(m, m_ldp32(m, s28 + 0x38u)));
    uint64_t sfn  = m_ld64(m, m_ldp32(m, sobj) + 0x70u);
    c->x[0] = (uint64_t)sobj;
    c->x[1] = (uint64_t)sp_mat;
    c->x[2] = 0ull;
    t20_call(c, sfn, 0x02f615a4ull);

    float m_sp[12], m_a[12], m_prod[12];
    for (int k = 0; k < 12; k++) {
        m_sp[k] = m_ldf32(m, sp_mat   + ((uint32_t)k << 2));
        m_a[k]  = m_ldf32(m, sp_mat_a + ((uint32_t)k << 2));
    }
    t20_mat34_mul_fmla(m_prod, m_sp, m_a);
    for (int k = 0; k < 12; k++) {
        m_stf32(m, sp_mat + ((uint32_t)k << 2), m_prod[k]);
    }

    uint32_t has_scale = t20_call_02f63040(c, out_va, sp_mat, 0u, 0x02f61620ull);
    if ((has_scale & 1u) == 0u) {
        memcpy(m + out_va, m + sp_mat_b, 48u);
    } else {
        float m_out[12], m_b[12], m_res[12];
        for (int k = 0; k < 12; k++) {
            m_out[k] = m_ldf32(m, out_va   + ((uint32_t)k << 2));
            m_b[k]   = m_ldf32(m, sp_mat_b + ((uint32_t)k << 2));
        }
        t20_mat34_mul_fmla(m_res, m_out, m_b);
        for (int k = 0; k < 12; k++) {
            m_stf32(m, out_va + ((uint32_t)k << 2), m_res[k]);
        }
    }

    c->sp   = saved_sp;
    c->x[0] = 1ull;
}

void hle_game_02f5fa00(Cpu *c) {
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
#ifndef GAME_HOT_HLE_STANDALONE
        hle_game_02f614b0(c);
#else
        t20_call(c, 0x02f614b0ull, 0x02f5fa7cull);
#endif
    }

    int32_t cnt = (int32_t)m_ld32(m, self + 16u);
    if (cnt >= 1) {
        uint32_t w24 = flag_w2 & 1u;
        int fanned_out = 0;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(T20_CLOTH_SMP_TEST)
        if (__builtin_expect(cnt >= 2 && cnt <= 16 && t12_amc_can_fanout_cloth(c) != 0u, 0)) {
            T20F5fa00Batch batch;
            uint32_t n_elig = t20_f5fa00_prepare_batch(m, self, x22, cnt, w24, &batch);
            if (n_elig >= 2u) {
                batch.self    = self;
                batch.sp_mat  = sp_mat;
                batch.ctx_x3  = ctx_x3;
                batch.err_buf = err_buf;
                batch.w24     = w24;
                batch.dt      = dt;
                if (t12_amc_try_fanout_cloth_insts(c, n_elig, t20_f5fa00_c2_worker, &batch) != 0u) {
                    fanned_out = 1;
                }
            }
        }
#endif
        if (!fanned_out) {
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
    }

    c->sp = saved_sp;
    c->x[0] = 1ull;
}

#ifndef GAME_HOT_HLE_STANDALONE
void hle_game_02f5fa00_reproject(Cpu *c);

// Wave Q15: Rigid 30 Hz root-bone reprojection wrapper (flag_w2 = 1) called by acnh_perf_hooks.c.
// Strictly preserves stock 0x02f5fa00/0x02f61700 0-ULP behavior while:
//   1. Skipping 0x02f614b0 (do_pmat is always 0 in 0x02f61700 when flag_w5 == 1, so sp_mat is unused),
//   2. Skipping active elements with blend == 0.0f (elem+28 == 0.0f -> normal 0x02f61700 writes 0 bones;
//      stock flag_w5==1 forces blend=1.0f and would overwrite animation-only bones!).
void hle_game_02f5fa00_reproject(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t self    = (uint32_t)c->x[0];
    uint32_t err_buf = (uint32_t)c->x[1];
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

    uint32_t id_va = m_ldp32(m, 0x042d17b0u);
    memcpy(m + sp_mat, m + id_va, 48u);

    int32_t cnt = (int32_t)m_ld32(m, self + 16u);
    if (cnt >= 1) {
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
                uint32_t blend_u = m_ld32(m, elem + 28u);
                if ((blend_u & 0x7fffffffu) != 0u) {
                    c->x[0] = (uint64_t)self;
                    c->x[1] = (uint64_t)(uint32_t)i;
                    c->x[2] = (uint64_t)sp_mat;
                    c->x[3] = (uint64_t)ctx_x3;
                    c->x[4] = (uint64_t)err_buf;
                    c->x[5] = 1ull; // flag_w5 = 1 -> rigid root-bone reprojection
                    t20_v_set_f32_zero_hi(c, 0u, dt);
                    hle_game_02f61700(c);
                    if ((c->x[0] & 1ull) == 0ull) {
                        c->sp = saved_sp;
                        c->x[0] = 0ull;
                        return;
                    }
                    cur_cnt = m_ld32(m, self + 16u);
                    arr     = m_ldp32(m, self + 24u);
                }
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
#endif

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

void hle_game_02f49e80(Cpu *c) {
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
    { 0x03098c50u, hle_game_03098c50, "game_03098c50_hcl_transition_solve" },
    { 0x03098ce0u, hle_game_03098ce0, "game_03098ce0_hcl_transition_updprev_a" },
    { 0x03099110u, hle_game_03099110, "game_03099110_hcl_transition_noprev_a" },
    { 0x03099510u, hle_game_03099510, "game_03099510_hcl_transition_updprev_b" },
    { 0x03099940u, hle_game_03099940, "game_03099940_hcl_transition_noprev_b" },
    { 0x030c37a0u, hle_game_030c37a0, "game_030c37a0_hcl_bend_stiffness_solve" },
    { 0x030a2d30u, hle_game_030a2d30, "game_030a2d30_hcl_bend_link_solve" },
    { 0x03125c50u, hle_game_03125c50, "game_03125c50_hcl_collide_collidables" },
    { 0x03126070u, hle_game_03126070, "game_03126070_hcl_collide" },
    { 0x02f5fa00u, hle_game_02f5fa00, "game_02f5fa00_phive_cloth_update" },
    { 0x02f614b0u, hle_game_02f614b0, "game_02f614b0_phive_cloth_couple_mtx" },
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
