// Native C HLE implementations of Tier-17 (Wave 24) ACNH v1.0.0 Core 1 hotspots:
//   - 0x03139f40: hclCapsuleShape::collideParticles (6,157 insns -> batch-16 + remainder, inlined 0x030828a0)
//   - 0x0311eda0: hclSimulateOperator::operate      (683 insns + inlined 0x03085a30, 0x02f831a0, 0x02f833f0,
//                                                    0x02f82b30, 0x03084260, TLS 0x02f86e40, full 30 Hz dt)
//   - 0x030c35e0: hclStandardLinkConstraintSet::solve (81 insns, Havok cloth distance constraint leaf)
//   - 0x03097330: hclWorld::step                    (260 insns, inlined 14x TLS + 9x monitor + empty-listener fast-out)
//   - 0x01c8e620: Actor 2D/3D Sight/Range Sensor      (85 insns + inlined 0x017d6d40, 0x0101c780/c520/298b400, 0x0101c640)
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// FP contraction is disabled so separate ARM64 fmul+fadd stay 0-ULP bit-exact.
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
#include "guest_mem.h"

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(CLOTH_CHAIN_TEST)
#include "game_hot_hle_t20_cloth2.h"
#endif

#ifndef GAME_HOT_HLE_STANDALONE
#include "acnh_perf_hooks.h"
#include "game_hot_hle_t13_hk.h"
#include "game_hot_hle_t15_ui_hk.h"
#include "rt.h"
extern void hle_nn_os_lock_mutex(Cpu *c);
extern void hle_nn_os_unlock_mutex(Cpu *c);
extern uint32_t rt_current_core(const Cpu *c);
#if !defined(__WIIU__)
// Wave Q5 + Wave T: Weak fallback stubs for host tests (strong definitions in acnh_perf_hooks.c).
__attribute__((weak)) uint32_t acnh_perf_get_cloth_lod(uint32_t core_idx) {
    (void)core_idx;
    return 0u;
}
__attribute__((weak)) void acnh_perf_set_cloth_lod(uint32_t core_idx, uint32_t lod) {
    (void)core_idx;
    (void)lod;
}
// W28: Weak stubs overridden by strong exports in game_hot_hle_t12_sys.c for Core-2 cloth fan-out.
__attribute__((weak)) uint32_t t12_amc_can_fanout_cloth(const Cpu *c) {
    (void)c;
    return 0u;
}
__attribute__((weak)) uint32_t t12_amc_try_fanout_cloth_insts(
    Cpu *c,
    uint32_t count,
    void (*fn)(Cpu *c, uint32_t idx, void *user),
    void *user) {
    (void)c;
    (void)count;
    (void)fn;
    (void)user;
    return 0u;
}
#else
extern uint32_t t12_amc_can_fanout_cloth(const Cpu *c);
extern uint32_t t12_amc_try_fanout_cloth_insts(
    Cpu *c,
    uint32_t count,
    void (*fn)(Cpu *c, uint32_t idx, void *user),
    void *user);
#endif
#else
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Common endian-safe memory, FP bitcast, vector, and dispatch helpers
// ============================================================================

typedef ClothVec4 T17Vec4;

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

ACNH_ALWAYS_INLINE T17Vec4 m_ldv4(const uint8_t *m, uint32_t a) {
    T17Vec4 v;
    v.x = le_ldf32(m + a);
    v.y = le_ldf32(m + a + 4u);
    v.z = le_ldf32(m + a + 8u);
    v.w = le_ldf32(m + a + 12u);
    return v;
}

ACNH_ALWAYS_INLINE void m_stv4(uint8_t *m, uint32_t a, T17Vec4 v) {
    le_stf32(m + a,       v.x);
    le_stf32(m + a + 4u,  v.y);
    le_stf32(m + a + 8u,  v.z);
    le_stf32(m + a + 12u, v.w);
}

ACNH_ALWAYS_INLINE uint32_t t17_f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

ACNH_ALWAYS_INLINE float t17_u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

ACNH_ALWAYS_INLINE float t17_fneg(float f) {
#ifdef __WIIU__
    float r;
    __asm__("fneg %0, %1" : "=f"(r) : "f"(f));
    return r;
#else
    return t17_u32_to_f32(t17_f32_to_u32(f) ^ 0x80000000u);
#endif
}

ACNH_ALWAYS_INLINE float t17_fabs(float f) {
#ifdef __WIIU__
    float r;
    __asm__("fabs %0, %1" : "=f"(r) : "f"(f));
    return r;
#else
    return t17_u32_to_f32(t17_f32_to_u32(f) & 0x7fffffffu);
#endif
}

// ARM64 fmin/fmax semantics (0-ULP bit-exact including NaN propagation and -0.0/+0.0).
ACNH_ALWAYS_INLINE float t17_fmin(float a, float b) {
    if (__builtin_expect(a < b, 1)) return a;
    if (__builtin_expect(b < a, 1)) return b;
    if (__builtin_expect(a == b, 1)) {
        if (a != 0.0f) return a;
        return (t17_f32_to_u32(a) & 0x80000000u) ? a : b;
    }
    return (a != a) ? a : b;
}

ACNH_ALWAYS_INLINE float t17_fmax(float a, float b) {
    if (__builtin_expect(a > b, 1)) return a;
    if (__builtin_expect(b > a, 1)) return b;
    if (__builtin_expect(a == b, 1)) {
        if (a != 0.0f) return a;
        return (t17_f32_to_u32(a) & 0x80000000u) ? b : a;
    }
    return (a != a) ? a : b;
}

// 0-ULP exact t17_fmin(t17_fmax(s, 0.0f), 1.0f): -0.0f -> +0.0f, NaN preserved.
ACNH_ALWAYS_INLINE float t17_clamp01(float s) {
    if (s <= 0.0f) return 0.0f;
    if (s >= 1.0f) return 1.0f;
    return s;
}

ACNH_ALWAYS_INLINE float v_get_f32(const Cpu *c, uint32_t reg) {
    return le_ldf32(c->v[reg].b);
}

ACNH_ALWAYS_INLINE void v_set_f32_zero_hi(Cpu *c, uint32_t reg, float val) {
    uint8_t *dst = c->v[reg].b;
    le_stf32(dst, val);
    *(acnh_u32u *)(dst + 4) = 0u;
    *(acnh_u64u *)(dst + 8) = 0ull;
}

// Fast guest call preserving caller's LR (c->x[30]) while setting the exact AArch64 return address.
ACNH_ALWAYS_INLINE void t17_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

// Havok TLS lookup: direct guest TLS read on Wii U, calls 0x02f86e40(key) in standalone Unicorn tests.
ACNH_ALWAYS_INLINE uint64_t t17_tls_get(Cpu *c, uint16_t key, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = (uint64_t)key;
    t17_call(c, 0x02f86e40ull, ret_lr);
    return c->x[0];
#else
    (void)ret_lr;
    if (__builtin_expect(c->tpidrro == 0ull, 0)) {
        return 0ull;
    }
    const uint8_t *m = c->mem;
    uint32_t tp  = (uint32_t)le_ld64(m + (uint32_t)c->tpidrro + 0x1f8u);
    if (__builtin_expect(tp == 0u, 0)) {
        return 0ull;
    }
    uint32_t arr = (uint32_t)le_ld64(m + tp + 0x80u + (le_ld32(m + 0x04aa4094u) << 3));
    if (__builtin_expect(arr == 0u, 0)) {
        return 0ull;
    }
    return le_ld64(m + arr + (((uint32_t)key & 0xffffu) << 3));
#endif
}

// Havok monitor stream timerBegin/timerEnd helpers (early-out when NULL).
static __attribute__((noinline)) void t17_monitor_begin(Cpu *c, uint64_t ms, uint64_t name, uint64_t ret_lr) {
    c->x[0] = ms;
    c->x[1] = name;
#ifdef GAME_HOT_HLE_STANDALONE
    t17_call(c, 0x02fb7d70ull, ret_lr);
#else
    (void)ret_lr;
    hle_game_02fb7d70(c);
#endif
}

static __attribute__((noinline)) void t17_monitor_end(Cpu *c, uint64_t ms, uint64_t name, uint64_t ret_lr) {
    c->x[0] = ms;
    c->x[1] = name;
#ifdef GAME_HOT_HLE_STANDALONE
    t17_call(c, 0x02fb7de0ull, ret_lr);
#else
    (void)ret_lr;
    hle_game_02fb7de0(c);
#endif
}

// ============================================================================
// Exact AArch64 FRSQRTE / FRSQRTS (float32, RN default)
// ============================================================================

static const uint8_t t17_rsqrt_tab[384] = {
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

static inline float t17_arm_frsqrte_f32(float a) {
    uint32_t x   = t17_f32_to_u32(a);
    uint32_t s   = x & 0x80000000u;
    uint32_t mag = x & 0x7fffffffu;
    if (mag > 0x7f800000u) return t17_u32_to_f32(x | 0x00400000u);
    if (mag == 0u)         return t17_u32_to_f32(s | 0x7f800000u);
    if (s)                 return t17_u32_to_f32(0x7fc00000u);
    if (mag == 0x7f800000u) return 0.0f;
    int32_t  e    = (int32_t)(x >> 23);
    uint32_t frac = x & 0x7fffffu;
    if (e == 0) {
        while (!(frac >> 22)) { frac <<= 1; e--; }
        frac = (frac << 1) & 0x7fffffu;
    }
    int      scaled = (e & 1) ? (128 | (int)(frac >> 16)) : (256 | (int)(frac >> 15));
    int32_t  re     = (380 - e) / 2;
    uint32_t est    = (uint32_t)t17_rsqrt_tab[scaled - 128];
    return t17_u32_to_f32(((uint32_t)re << 23) | (est << 15));
}

static inline float t17_arm_frsqrts_f32(float a, float b) {
    uint32_t ua = t17_f32_to_u32(a) & 0x7fffffffu;
    uint32_t ub = t17_f32_to_u32(b) & 0x7fffffffu;
    if ((ua == 0x7f800000u && ub == 0u) || (ua == 0u && ub == 0x7f800000u)) {
        return 1.5f;
    }
    if (ua >= 0x01000000u) return fmaf(t17_fneg(a) * 0.5f, b, 1.5f);
    if (ub >= 0x01000000u) return fmaf(t17_fneg(a), b * 0.5f, 1.5f);
    return fmaf(t17_fneg(a), b, 3.0f) * 0.5f;
}

static __attribute__((noinline)) float t17_arm_rsqrt1_safe_slow(float d) {
    float r = t17_arm_frsqrte_f32(d);
    float s = t17_arm_frsqrts_f32(d, r * r);
    float out = r * s;
    if (d <= 0.0f) return 0.0f;
    return out;
}

// 1-step NR with fcmle<=0 zero-mask (fast path for normal positive d >= 2^-125)
ACNH_ALWAYS_INLINE float t17_arm_rsqrt1_safe(float d) {
    uint32_t x = t17_f32_to_u32(d);
    if (__builtin_expect((x - 0x01000000u) < 0x7e800000u, 1)) {
        uint32_t e   = x >> 23;
        uint32_t odd = e & 1u;
        uint32_t idx = ((1u - odd) << 7) + ((x & 0x7fffffu) >> (15u + odd));
        uint32_t re  = (380u - e) >> 1;
        float    r   = t17_u32_to_f32((re << 23) | ((uint32_t)t17_rsqrt_tab[idx] << 15));
        float    s   = fmaf(t17_fneg(d) * 0.5f, r * r, 1.5f);
        return r * s;
    }
    return t17_arm_rsqrt1_safe_slow(d);
}

// 2-step NR without zero-mask
static inline float t17_arm_rsqrt2_raw(float d) {
    uint32_t x = t17_f32_to_u32(d);
    if (__builtin_expect((x - 0x01000000u) < 0x7e800000u, 1)) {
        uint32_t e   = x >> 23;
        uint32_t odd = e & 1u;
        uint32_t idx = ((1u - odd) << 7) + ((x & 0x7fffffu) >> (15u + odd));
        uint32_t re  = (380u - e) >> 1;
        float    r   = t17_u32_to_f32((re << 23) | ((uint32_t)t17_rsqrt_tab[idx] << 15));
        float    ndh = t17_fneg(d) * 0.5f;
        r = r * fmaf(ndh, r * r, 1.5f);
        r = fmaf(ndh, r * r, 1.5f) * r;
        return r;
    }
    float r = t17_arm_frsqrte_f32(d);
    r = r * t17_arm_frsqrts_f32(d, r * r);
    r = t17_arm_frsqrts_f32(d, r * r) * r;
    return r;
}

static __attribute__((noinline)) float t17_arm_rsqrt2_safe_slow(float d) {
    float r = t17_arm_frsqrte_f32(d);
    r = r * t17_arm_frsqrts_f32(d, r * r);
    r = t17_arm_frsqrts_f32(d, r * r) * r;
    if (d <= 0.0f) return 0.0f;
    return r;
}

// 2-step NR with fcmle<=0 zero-mask (fast path for normal positive d >= 2^-125)
ACNH_ALWAYS_INLINE float t17_arm_rsqrt2_safe(float d) {
    uint32_t x = t17_f32_to_u32(d);
    if (__builtin_expect((x - 0x01000000u) < 0x7e800000u, 1)) {
        uint32_t e   = x >> 23;
        uint32_t odd = e & 1u;
        uint32_t idx = ((1u - odd) << 7) + ((x & 0x7fffffu) >> (15u + odd));
        uint32_t re  = (380u - e) >> 1;
        float    r   = t17_u32_to_f32((re << 23) | ((uint32_t)t17_rsqrt_tab[idx] << 15));
        float    ndh = t17_fneg(d) * 0.5f;
        r = r * fmaf(ndh, r * r, 1.5f);
        r = fmaf(ndh, r * r, 1.5f) * r;
        return r;
    }
    return t17_arm_rsqrt2_safe_slow(d);
}

// ============================================================================
// Vector math helpers matching exact Havok NEON operand orders
// ============================================================================

ACNH_ALWAYS_INLINE T17Vec4 v4_add(T17Vec4 a, T17Vec4 b) {
    T17Vec4 r = { a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w };
    return r;
}

ACNH_ALWAYS_INLINE T17Vec4 v4_sub(T17Vec4 a, T17Vec4 b) {
    T17Vec4 r = { a.x - b.x, a.y - b.y, a.z - b.z, a.w - b.w };
    return r;
}

ACNH_ALWAYS_INLINE T17Vec4 v4_scale(T17Vec4 a, float s) {
    T17Vec4 r = { a.x * s, a.y * s, a.z * s, a.w * s };
    return r;
}

// Exact NEON dot3 order: (a.x*b.x + a.y*b.y) + a.z*b.z
ACNH_ALWAYS_INLINE float v4_dot3(T17Vec4 a, T17Vec4 b) {
    float px = a.x * b.x;
    float py = a.y * b.y;
    float pz = a.z * b.z;
    return (px + py) + pz;
}

// Exact NEON dot4 order: (a.x*b.x + a.y*b.y) + (a.z*b.z + a.w*b.w)
ACNH_ALWAYS_INLINE float v4_dot4(T17Vec4 a, T17Vec4 b) {
    float px = a.x * b.x;
    float py = a.y * b.y;
    float pz = a.z * b.z;
    float pw = a.w * b.w;
    return (px + py) + (pz + pw);
}

// Exact NEON cross(a, b) with Havok's lane-3 replication (w = cross.x):
//   v2 = b * a.yzxw, v3 = a * b.yzxw, d = v3 - v2 = (cz, cx, cy, 0),
//   res = (d.y, d.z, d.x, d.y) = (cx, cy, cz, cx)
ACNH_ALWAYS_INLINE T17Vec4 v4_cross_hk(T17Vec4 a, T17Vec4 b) {
    float cz = a.x * b.y - b.x * a.y;
    float cx = a.y * b.z - b.y * a.z;
    float cy = a.z * b.x - b.z * a.x;
    T17Vec4 r = { cx, cy, cz, cx };
    return r;
}

// Transform point by 3x4/4x4 column-major Havok matrix: c3 + (c2*p.z + (c0*p.x + c1*p.y))
ACNH_ALWAYS_INLINE T17Vec4 mat4_xform_pt(T17Vec4 c0, T17Vec4 c1, T17Vec4 c2, T17Vec4 c3, T17Vec4 p) {
    T17Vec4 t0 = v4_scale(c0, p.x);
    T17Vec4 t1 = v4_scale(c1, p.y);
    T17Vec4 t2 = v4_scale(c2, p.z);
    return v4_add(c3, v4_add(t2, v4_add(t0, t1)));
}

#ifdef __WIIU__
typedef uint32_t __attribute__((may_alias)) t17_u32a;

// 0-ULP bit-exact Paired-Singles capsule broadphase helpers (self-contained __asm__ blocks:
// ZERO paired-single values carried in C `double` variables across C code/calls/branches).
ACNH_ALWAYS_INLINE float t17_cap_proj_ps(
    const T17Vec4 *p_in, const T17Vec4 *cap_start, const T17Vec4 *cap_axis) {
    double a0, a1, b0, b1;
    float proj;
    __asm__ volatile(
        "psq_l   %[a0],   0(%[pin]), 0, 0\n\t"
        "psq_l   %[a1],   8(%[pin]), 0, 0\n\t"
        "psq_l   %[b0],   0(%[cs]),  0, 0\n\t"
        "psq_l   %[b1],   8(%[cs]),  0, 0\n\t"
        "ps_sub  %[a0],   %[a0],     %[b0]\n\t"
        "ps_sub  %[a1],   %[a1],     %[b1]\n\t"
        "psq_l   %[b0],   0(%[ca]),  0, 0\n\t"
        "psq_l   %[b1],   8(%[ca]),  0, 0\n\t"
        "ps_mul  %[a0],   %[b0],     %[a0]\n\t"
        "ps_mul  %[a1],   %[b1],     %[a1]\n\t"
        "ps_sum0 %[a0],   %[a0],     %[a0], %[a0]\n\t"
        "ps_add  %[proj], %[a0],     %[a1]\n\t"
        : [a0] "=&f"(a0), [a1] "=&f"(a1),
          [b0] "=&f"(b0), [b1] "=&f"(b1),
          [proj] "=&f"(proj)
        : [pin] "b"(p_in), [cs] "b"(cap_start), [ca] "b"(cap_axis),
          "m"(*p_in), "m"(*cap_start), "m"(*cap_axis)
    );
    return proj;
}

ACNH_ALWAYS_INLINE float t17_cap_dist2_ps(
    const T17Vec4 *p_in, const T17Vec4 *cap_start, const T17Vec4 *cap_axis, float t) {
    double a0, a1, b0, b1;
    float dot3;
    __asm__ volatile(
        "psq_l    %[a0],   0(%[ca]),  0, 0\n\t"
        "psq_l    %[a1],   8(%[ca]),  0, 0\n\t"
        "ps_muls0 %[a0],   %[a0],     %[tv]\n\t"
        "ps_muls0 %[a1],   %[a1],     %[tv]\n\t"
        "psq_l    %[b0],   0(%[cs]),  0, 0\n\t"
        "psq_l    %[b1],   8(%[cs]),  0, 0\n\t"
        "ps_add   %[a0],   %[b0],     %[a0]\n\t"
        "ps_add   %[a1],   %[b1],     %[a1]\n\t"
        "psq_l    %[b0],   0(%[pin]), 0, 0\n\t"
        "psq_l    %[b1],   8(%[pin]), 0, 0\n\t"
        "ps_sub   %[a0],   %[b0],     %[a0]\n\t"
        "ps_sub   %[a1],   %[b1],     %[a1]\n\t"
        "ps_mul   %[a0],   %[a0],     %[a0]\n\t"
        "ps_mul   %[a1],   %[a1],     %[a1]\n\t"
        "ps_sum0  %[a0],   %[a0],     %[a0], %[a0]\n\t"
        "ps_add   %[dot3], %[a0],     %[a1]\n\t"
        : [a0] "=&f"(a0), [a1] "=&f"(a1),
          [b0] "=&f"(b0), [b1] "=&f"(b1),
          [dot3] "=&f"(dot3)
        : [pin] "b"(p_in), [cs] "b"(cap_start), [ca] "b"(cap_axis),
          [tv] "f"(t),
          "m"(*p_in), "m"(*cap_start), "m"(*cap_axis)
    );
    return dot3;
}

ACNH_ALWAYS_INLINE void t17_cap_hit_vectors_ps(
    const T17Vec4 *p_in, const T17Vec4 *cap_start, const T17Vec4 *cap_axis, float t,
    T17Vec4 *p_out, T17Vec4 *cp_out, T17Vec4 *df_out) {
    double a0, a1, b0, b1;
    __asm__ volatile(
        "psq_l    %[a0], 0(%[ca]),  0, 0\n\t"
        "psq_l    %[a1], 8(%[ca]),  0, 0\n\t"
        "ps_muls0 %[a0], %[a0],     %[tv]\n\t"
        "ps_muls0 %[a1], %[a1],     %[tv]\n\t"
        "psq_l    %[b0], 0(%[cs]),  0, 0\n\t"
        "psq_l    %[b1], 8(%[cs]),  0, 0\n\t"
        "ps_add   %[a0], %[b0],     %[a0]\n\t"
        "ps_add   %[a1], %[b1],     %[a1]\n\t"
        "psq_st   %[a0], 0(%[cp]),  0, 0\n\t"
        "psq_st   %[a1], 8(%[cp]),  0, 0\n\t"
        "psq_l    %[b0], 0(%[pin]), 0, 0\n\t"
        "psq_l    %[b1], 8(%[pin]), 0, 0\n\t"
        "psq_st   %[b0], 0(%[po]),  0, 0\n\t"
        "psq_st   %[b1], 8(%[po]),  0, 0\n\t"
        "ps_sub   %[a0], %[b0],     %[a0]\n\t"
        "ps_sub   %[a1], %[b1],     %[a1]\n\t"
        "psq_st   %[a0], 0(%[df]),  0, 0\n\t"
        "psq_st   %[a1], 8(%[df]),  0, 0\n\t"
        : [a0] "=&f"(a0), [a1] "=&f"(a1),
          [b0] "=&f"(b0), [b1] "=&f"(b1),
          "=m"(*p_out), "=m"(*cp_out), "=m"(*df_out)
        : [pin] "b"(p_in), [cs] "b"(cap_start), [ca] "b"(cap_axis),
          [po] "b"(p_out), [cp] "b"(cp_out), [df] "b"(df_out),
          [tv] "f"(t),
          "m"(*p_in), "m"(*cap_start), "m"(*cap_axis)
    );
}

// 0-ULP bit-exact Paired-Singles distance link solver for native-buffer particle pair (ia, ib).
// Self-contained __asm__ blocks: df is staged via psq_st into aligned(16) df_buf[4] so ZERO
// paired-single values survive across t17_arm_rsqrt1_safe(d2) or C scalar math.
static inline void t17_link_solve_nb_ps(
    T17Vec4 *pa_ptr, T17Vec4 *pb_ptr,
    float wa, float wb, float rest, float stiff, float stiffness_scale) {
    float __attribute__((aligned(16))) df_buf[4];
    float d2;
    {
        double a0, a1, b0, b1;
        __asm__ volatile(
            "psq_l   %[a0], 0(%[pa]), 0, 0\n\t"
            "psq_l   %[a1], 8(%[pa]), 0, 0\n\t"
            "psq_l   %[b0], 0(%[pb]), 0, 0\n\t"
            "psq_l   %[b1], 8(%[pb]), 0, 0\n\t"
            "ps_sub  %[b0], %[b0],    %[a0]\n\t"
            "ps_sub  %[b1], %[b1],    %[a1]\n\t"
            "psq_st  %[b0], 0(%[df]), 0, 0\n\t"
            "psq_st  %[b1], 8(%[df]), 0, 0\n\t"
            "ps_mul  %[a0], %[b0],    %[b0]\n\t"
            "ps_mul  %[a1], %[b1],    %[b1]\n\t"
            "ps_sum0 %[a0], %[a0],    %[a0], %[a0]\n\t"
            "ps_add  %[d2], %[a0],    %[a1]\n\t"
            : [d2] "=&f"(d2),
              [a0] "=&f"(a0), [a1] "=&f"(a1),
              [b0] "=&f"(b0), [b1] "=&f"(b1),
              "=m"(df_buf)
            : [pa] "b"(pa_ptr), [pb] "b"(pb_ptr), [df] "b"(df_buf),
              "m"(*pa_ptr), "m"(*pb_ptr)
        );
    }
    float invd = t17_arm_rsqrt1_safe(d2);
    float dist = d2 * invd;
    float corr = stiffness_scale * ((dist - rest) * stiff);
    {
        double df_xy, df_zw, p_xy, p_zw, t0, t1;
        __asm__ volatile(
            "psq_l    %[df_xy], 0(%[df]), 0, 0\n\t"
            "psq_l    %[df_zw], 8(%[df]), 0, 0\n\t"
            "ps_muls0 %[df_xy], %[df_xy], %[invd]\n\t"
            "ps_muls0 %[df_zw], %[df_zw], %[invd]\n\t"
            "ps_muls0 %[df_xy], %[df_xy], %[corr]\n\t"
            "ps_muls0 %[df_zw], %[df_zw], %[corr]\n\t"
            "psq_l    %[p_xy],  0(%[pa]), 0, 0\n\t"
            "psq_l    %[p_zw],  8(%[pa]), 0, 0\n\t"
            "ps_muls0 %[t0],    %[df_xy], %[wa]\n\t"
            "ps_muls0 %[t1],    %[df_zw], %[wa]\n\t"
            "ps_add   %[p_xy],  %[p_xy],  %[t0]\n\t"
            "ps_add   %[p_zw],  %[p_zw],  %[t1]\n\t"
            "psq_st   %[p_xy],  0(%[pa]), 0, 0\n\t"
            "psq_st   %[p_zw],  8(%[pa]), 0, 0\n\t"
            // Reload pb AFTER storing pa so pa_ptr == pb_ptr matches scalar semantics
            "psq_l    %[p_xy],  0(%[pb]), 0, 0\n\t"
            "psq_l    %[p_zw],  8(%[pb]), 0, 0\n\t"
            "ps_muls0 %[t0],    %[df_xy], %[wb]\n\t"
            "ps_muls0 %[t1],    %[df_zw], %[wb]\n\t"
            "ps_sub   %[p_xy],  %[p_xy],  %[t0]\n\t"
            "ps_sub   %[p_zw],  %[p_zw],  %[t1]\n\t"
            "psq_st   %[p_xy],  0(%[pb]), 0, 0\n\t"
            "psq_st   %[p_zw],  8(%[pb]), 0, 0\n\t"
            : [df_xy] "=&f"(df_xy), [df_zw] "=&f"(df_zw),
              [p_xy]  "=&f"(p_xy),  [p_zw]  "=&f"(p_zw),
              [t0]    "=&f"(t0),    [t1]    "=&f"(t1),
              "+m"(*pa_ptr), "+m"(*pb_ptr)
            : [df]   "b"(df_buf), [pa] "b"(pa_ptr), [pb] "b"(pb_ptr),
              [invd] "f"(invd),   [corr] "f"(corr), [wa] "f"(wa), [wb] "f"(wb),
              "m"(df_buf)
        );
    }
}

// 0-ULP bit-exact Paired-Singles 4x4 collider transform multiply (batched LE->BE stage, NO FMA).
static inline void t17_collider_mul_4x4_ps(
    const uint8_t *m, uint32_t off_tf, uint32_t bone_tf, T17Vec4 out[4]) {
    float __attribute__((aligned(16))) o[16];
    float __attribute__((aligned(16))) b[16];
    t17_u32a *ou = (t17_u32a *)o;
    t17_u32a *bu = (t17_u32a *)b;
    const uint8_t *os = m + off_tf;
    const uint8_t *bs = m + bone_tf;
    for (uint32_t j = 0u; j < 16u; j++) ou[j] = le_ld32(os + (j << 2));
    for (uint32_t j = 0u; j < 16u; j++) bu[j] = le_ld32(bs + (j << 2));

    double b0a, b0b, b1a, b1b, b2a, b2b, oxy, oz, t0a, t0b, t1a, t1b;
    __asm__ volatile(
        "psq_l    %[b0a],  0(%[bp]), 0, 0\n\t"
        "psq_l    %[b0b],  8(%[bp]), 0, 0\n\t"
        "psq_l    %[b1a], 16(%[bp]), 0, 0\n\t"
        "psq_l    %[b1b], 24(%[bp]), 0, 0\n\t"
        "psq_l    %[b2a], 32(%[bp]), 0, 0\n\t"
        "psq_l    %[b2b], 40(%[bp]), 0, 0\n\t"
        // n0 = ((b0*o0.x) + (b1*o0.y)) + (b2*o0.z)
        "psq_l    %[oxy],  0(%[op]), 0, 0\n\t"
        "psq_l    %[oz],   8(%[op]), 1, 0\n\t"
        "ps_muls0 %[t0a], %[b0a], %[oxy]\n\t"
        "ps_muls0 %[t0b], %[b0b], %[oxy]\n\t"
        "ps_muls1 %[t1a], %[b1a], %[oxy]\n\t"
        "ps_muls1 %[t1b], %[b1b], %[oxy]\n\t"
        "ps_add   %[t0a], %[t0a], %[t1a]\n\t"
        "ps_add   %[t0b], %[t0b], %[t1b]\n\t"
        "ps_muls0 %[t1a], %[b2a], %[oz]\n\t"
        "ps_muls0 %[t1b], %[b2b], %[oz]\n\t"
        "ps_add   %[t0a], %[t0a], %[t1a]\n\t"
        "ps_add   %[t0b], %[t0b], %[t1b]\n\t"
        "psq_st   %[t0a],  0(%[dp]), 0, 0\n\t"
        "psq_st   %[t0b],  8(%[dp]), 0, 0\n\t"
        // n1 = (b2*o1.z) + ((b0*o1.x) + (b1*o1.y))
        "psq_l    %[oxy], 16(%[op]), 0, 0\n\t"
        "psq_l    %[oz],  24(%[op]), 1, 0\n\t"
        "ps_muls0 %[t0a], %[b0a], %[oxy]\n\t"
        "ps_muls0 %[t0b], %[b0b], %[oxy]\n\t"
        "ps_muls1 %[t1a], %[b1a], %[oxy]\n\t"
        "ps_muls1 %[t1b], %[b1b], %[oxy]\n\t"
        "ps_add   %[t0a], %[t0a], %[t1a]\n\t"
        "ps_add   %[t0b], %[t0b], %[t1b]\n\t"
        "ps_muls0 %[t1a], %[b2a], %[oz]\n\t"
        "ps_muls0 %[t1b], %[b2b], %[oz]\n\t"
        "ps_add   %[t0a], %[t1a], %[t0a]\n\t"
        "ps_add   %[t0b], %[t1b], %[t0b]\n\t"
        "psq_st   %[t0a], 16(%[dp]), 0, 0\n\t"
        "psq_st   %[t0b], 24(%[dp]), 0, 0\n\t"
        // n2 = (b2*o2.z) + ((b0*o2.x) + (b1*o2.y))
        "psq_l    %[oxy], 32(%[op]), 0, 0\n\t"
        "psq_l    %[oz],  40(%[op]), 1, 0\n\t"
        "ps_muls0 %[t0a], %[b0a], %[oxy]\n\t"
        "ps_muls0 %[t0b], %[b0b], %[oxy]\n\t"
        "ps_muls1 %[t1a], %[b1a], %[oxy]\n\t"
        "ps_muls1 %[t1b], %[b1b], %[oxy]\n\t"
        "ps_add   %[t0a], %[t0a], %[t1a]\n\t"
        "ps_add   %[t0b], %[t0b], %[t1b]\n\t"
        "ps_muls0 %[t1a], %[b2a], %[oz]\n\t"
        "ps_muls0 %[t1b], %[b2b], %[oz]\n\t"
        "ps_add   %[t0a], %[t1a], %[t0a]\n\t"
        "ps_add   %[t0b], %[t1b], %[t0b]\n\t"
        "psq_st   %[t0a], 32(%[dp]), 0, 0\n\t"
        "psq_st   %[t0b], 40(%[dp]), 0, 0\n\t"
        // n3 = (b2*o3.z) + ((b1*o3.y) + (b3 + (b0*o3.x)))
        "psq_l    %[oxy], 48(%[op]), 0, 0\n\t"
        "psq_l    %[oz],  56(%[op]), 1, 0\n\t"
        "ps_muls0 %[t0a], %[b0a], %[oxy]\n\t"
        "ps_muls0 %[t0b], %[b0b], %[oxy]\n\t"
        "psq_l    %[b0a], 48(%[bp]), 0, 0\n\t"
        "psq_l    %[b0b], 56(%[bp]), 0, 0\n\t"
        "ps_add   %[t0a], %[b0a], %[t0a]\n\t"
        "ps_add   %[t0b], %[b0b], %[t0b]\n\t"
        "ps_muls1 %[t1a], %[b1a], %[oxy]\n\t"
        "ps_muls1 %[t1b], %[b1b], %[oxy]\n\t"
        "ps_add   %[t0a], %[t1a], %[t0a]\n\t"
        "ps_add   %[t0b], %[t1b], %[t0b]\n\t"
        "ps_muls0 %[t1a], %[b2a], %[oz]\n\t"
        "ps_muls0 %[t1b], %[b2b], %[oz]\n\t"
        "ps_add   %[t0a], %[t1a], %[t0a]\n\t"
        "ps_add   %[t0b], %[t1b], %[t0b]\n\t"
        "psq_st   %[t0a], 48(%[dp]), 0, 0\n\t"
        "psq_st   %[t0b], 56(%[dp]), 0, 0\n\t"
        : [b0a] "=&f"(b0a), [b0b] "=&f"(b0b), [b1a] "=&f"(b1a), [b1b] "=&f"(b1b),
          [b2a] "=&f"(b2a), [b2b] "=&f"(b2b), [oxy] "=&f"(oxy), [oz] "=&f"(oz),
          [t0a] "=&f"(t0a), [t0b] "=&f"(t0b), [t1a] "=&f"(t1a), [t1b] "=&f"(t1b),
          "=m"(*(T17Vec4 (*)[4])out)
        : [op] "b"(o), [bp] "b"(b), [dp] "b"(out), "m"(o), "m"(b)
    );
}

// 0-ULP bit-exact Paired-Singles fixed-particle lerp from LE (prev, cur) pair at `src`.
static inline void t17_lerp_v4_le_ps(
    const uint8_t *m, uint32_t src, float t0, float t1, T17Vec4 *out) {
    float __attribute__((aligned(16))) buf[8];
    t17_u32a *bu = (t17_u32a *)buf;
    const uint8_t *sp = m + src;
    for (uint32_t j = 0u; j < 8u; j++) bu[j] = le_ld32(sp + (j << 2));
    double a0, a1, b0, b1;
    __asm__ volatile(
        "psq_l    %[a0],  0(%[sp]), 0, 0\n\t"
        "psq_l    %[a1],  8(%[sp]), 0, 0\n\t"
        "psq_l    %[b0], 16(%[sp]), 0, 0\n\t"
        "psq_l    %[b1], 24(%[sp]), 0, 0\n\t"
        "ps_muls0 %[a0], %[a0], %[t0]\n\t"
        "ps_muls0 %[a1], %[a1], %[t0]\n\t"
        "ps_muls0 %[b0], %[b0], %[t1]\n\t"
        "ps_muls0 %[b1], %[b1], %[t1]\n\t"
        "ps_add   %[a0], %[a0], %[b0]\n\t"
        "ps_add   %[a1], %[a1], %[b1]\n\t"
        "psq_st   %[a0],  0(%[dp]), 0, 0\n\t"
        "psq_st   %[a1],  8(%[dp]), 0, 0\n\t"
        : [a0] "=&f"(a0), [a1] "=&f"(a1), [b0] "=&f"(b0), [b1] "=&f"(b1),
          "=m"(*out)
        : [sp] "b"(buf), [dp] "b"(out), [t0] "f"(t0), [t1] "f"(t1), "m"(buf)
    );
}
#endif

// ============================================================================
// 1. 0x03139f40: hclCapsuleShape::collideParticles (6,157 insns -> batch-16 + remainder)
//    Inlines 0x030828a0 (hclCapsuleShape world-space setup, 36 insns).
// ============================================================================

void hle_game_03139f40(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t collider    = (uint32_t)c->x[0];
    uint32_t indices_arr = (uint32_t)c->x[1];
    uint32_t radii_arr   = (uint32_t)c->x[2];
    uint32_t fric_arr    = (uint32_t)c->x[3];
    uint32_t sim_data    = (uint32_t)c->x[4];
    float    dt          = v_get_f32(c, 0);

    // Transform capsule start/end by collider's 4x4 transform at collider+0x20..0x5F
    uint32_t shape = m_ldp32(m, collider + 0x88u);
    T17Vec4 col0 = m_ldv4(m, collider + 0x20u);
    T17Vec4 col1 = m_ldv4(m, collider + 0x30u);
    T17Vec4 col2 = m_ldv4(m, collider + 0x40u);
    T17Vec4 col3 = m_ldv4(m, collider + 0x50u);

    T17Vec4 local_start = m_ldv4(m, shape + 0x20u);
    T17Vec4 local_end   = m_ldv4(m, shape + 0x30u);
    float   cap_radius  = m_ldf32(m, shape + 0x50u);

    T17Vec4 cap_start = mat4_xform_pt(col0, col1, col2, col3, local_start);
    T17Vec4 cap_end   = mat4_xform_pt(col0, col1, col2, col3, local_end);

    // Inline 0x030828a0: compute invLenSq = 1.0f / (len * len) where len = d2 * rsqrt2_safe(d2)
    T17Vec4 cap_axis = v4_sub(cap_end, cap_start);
    float   axis_d2  = v4_dot3(cap_axis, cap_axis);
    float   axis_inv = t17_arm_rsqrt2_safe(axis_d2);
    float   axis_len = axis_d2 * axis_inv;
    float   inv_sq   = 1.0f / (axis_len * axis_len);

    int32_t  num_particles = (int32_t)m_ld32(m, indices_arr + 0x08u);
    uint32_t idx_ptr       = m_ldp32(m, indices_arr);

    // num_batches = ((num_particles < 0) ? (num_particles + 15) : num_particles) >> 4 (u16)
    uint32_t adj         = (num_particles < 0) ? (uint32_t)(num_particles + 15) : (uint32_t)num_particles;
    uint32_t num_batches = (adj >> 4) & 0xffffu;

    if (num_batches != 0u) {
        uint32_t pos_base   = m_ldp32(m, sim_data + 0x20u);
        uint32_t prev_base  = m_ldp32(m, sim_data + 0x30u);
        T17Vec4  lin_vel    = m_ldv4(m, collider + 0x60u);
        T17Vec4  ang_vel    = m_ldv4(m, collider + 0x70u);
        // Constant 0x34000000 (FLT_EPSILON = 1.1920929e-7f) from [0x0432cc78]
        const float eps     = t17_u32_to_f32(0x34000000u);

        for (uint32_t b = 0u; b < num_batches; b++) {
            uint32_t base_idx  = b << 4;
            uint32_t rad_ptr   = m_ldp32(m, radii_arr) + (base_idx << 2);
            uint32_t fric_ptr  = m_ldp32(m, fric_arr)  + (base_idx << 2);

            uint16_t pidx[16];
            float    prad[16];
            T17Vec4  ppos[16];
            T17Vec4  closest[16];
            T17Vec4  diff[16];
            float    inv_dist[16];
            uint32_t hit_mask[4] = { 0u, 0u, 0u, 0u };

            for (uint32_t i = 0u; i < 16u; i++) {
                pidx[i] = m_ld16(m, idx_ptr + (i << 1));
                prad[i] = m_ldf32(m, rad_ptr + (i << 2));
            }
            idx_ptr += 0x20u;

            // Load all 16 particle positions before any writes (preserves exact aliasing semantics)
            const int cap_r_ok = (cap_radius >= 0.0f && cap_radius < 1e17f);
            uint32_t any_hit = 0u;
            for (uint32_t g = 0u; g < 4u; g++) {
                uint32_t gmask = 0u;
                for (uint32_t lane = 0u; lane < 4u; lane++) {
                    uint32_t i = (g << 2) + lane;
                    T17Vec4 p  = m_ldv4(m, pos_base + ((uint32_t)pidx[i] << 4));
                    float   rd = prad[i];

                    float proj = v4_dot3(cap_axis, v4_sub(p, cap_start));
                    float t    = t17_clamp01(proj * inv_sq);
                    T17Vec4 cp = v4_add(cap_start, v4_scale(cap_axis, t));
                    T17Vec4 df = v4_sub(p, cp);
                    float d2   = eps + v4_dot3(df, df);
                    if (__builtin_expect(cap_r_ok && rd >= 0.0f && rd < 1e17f, 1)) {
                        float sum_r = cap_radius + rd;
                        if (__builtin_expect(d2 > (sum_r * sum_r) * 1.01f + 1e-4f, 1)) {
                            continue;
                        }
                    }
                    float invd = t17_arm_rsqrt2_safe(d2);
                    float dist = d2 * invd;
                    float pen  = (dist - cap_radius) - rd;
                    if (pen < 0.0f) {
                        ppos[i]     = p;
                        closest[i]  = cp;
                        diff[i]     = df;
                        inv_dist[i] = invd;
                        gmask |= (1u << lane);
                    }
                }
                hit_mask[g] = gmask;
                any_hit |= gmask;
            }

            if (any_hit == 0u) {
                continue;
            }

            for (uint32_t g = 0u; g < 4u; g++) {
                uint32_t mask = hit_mask[g];
                if (mask == 0u) continue;

                // Gather hit lanes in ascending order
                uint32_t hit_i[4];
                uint32_t hit_off[4];
                T17Vec4  new_pos[4];
                T17Vec4  old_prev[4];
                T17Vec4  fric_delta[4];
                uint32_t k = 0u;

                for (uint32_t lane = 0u; lane < 4u; lane++) {
                    if (!(mask & (1u << lane))) continue;
                    uint32_t i    = (g << 2) + lane;
                    uint32_t poff = (uint32_t)pidx[i] << 4;
                    float    fric = m_ldf32(m, fric_ptr + (i << 2));

                    T17Vec4 normal    = v4_scale(diff[i], inv_dist[i]);
                    T17Vec4 contact   = v4_add(closest[i], v4_scale(normal, cap_radius));
                    float   dn        = v4_dot3(normal, v4_sub(ppos[i], contact));
                    float   push      = prad[i] - dn;
                    T17Vec4 np        = v4_add(ppos[i], v4_scale(normal, push));
                    T17Vec4 prev      = m_ldv4(m, prev_base + poff);

                    T17Vec4 r         = v4_sub(contact, col3);
                    T17Vec4 surf_vel  = v4_add(lin_vel, v4_cross_hk(ang_vel, r));
                    T17Vec4 rel_disp  = v4_sub(v4_sub(np, prev), v4_scale(surf_vel, dt));
                    float   vn        = v4_dot3(normal, rel_disp);
                    T17Vec4 vt        = v4_sub(rel_disp, v4_scale(normal, vn));
                    T17Vec4 delta     = v4_scale(vt, fric);

                    hit_i[k]      = i;
                    hit_off[k]    = poff;
                    new_pos[k]    = np;
                    old_prev[k]   = prev;
                    fric_delta[k] = delta;
                    k++;
                }

                // Store all hit positions
                for (uint32_t m_idx = 0u; m_idx < k; m_idx++) {
                    m_stv4(m, pos_base + hit_off[m_idx], new_pos[m_idx]);
                }

                // Store prevPositions matching exact ACNH/Havok 4-wide switch behavior:
                // When k >= 2, lane h[1]'s friction delta is folded into h[0]'s prevPos and h[1]'s prevPos is untouched!
                if (k == 1u) {
                    m_stv4(m, prev_base + hit_off[0], v4_add(old_prev[0], fric_delta[0]));
                } else {
                    T17Vec4 p0 = v4_add(fric_delta[1], v4_add(old_prev[0], fric_delta[0]));
                    m_stv4(m, prev_base + hit_off[0], p0);
                    for (uint32_t m_idx = 2u; m_idx < k; m_idx++) {
                        m_stv4(m, prev_base + hit_off[m_idx], v4_add(old_prev[m_idx], fric_delta[m_idx]));
                    }
                }
                (void)hit_i;
            }
        }
    }

    // Remainder loop: num_particles & 15
    uint32_t rem = (uint32_t)m_ld32(m, indices_arr + 0x08u) & 0xfu;
    if (rem != 0u) {
        for (uint32_t r_idx = 0u; r_idx < rem; r_idx++) {
            uint32_t pidx      = (uint32_t)m_ld16(m, idx_ptr);
            idx_ptr += 2u;
            uint32_t poff      = pidx << 4;

            uint32_t setup_ptr = m_ldp32(m, sim_data + 0x18u);
            uint32_t pos_base  = m_ldp32(m, sim_data + 0x20u);
            uint32_t pdata_arr = m_ldp32(m, setup_ptr + 0x40u);
            uint32_t pdata     = pdata_arr + poff;

            T17Vec4 p    = m_ldv4(m, pos_base + poff);
            float   proj = v4_dot3(cap_axis, v4_sub(p, cap_start));
            float   rawt = inv_sq * proj;
            float   t    = (rawt < 0.0f) ? 0.0f : t17_fmin(rawt, 1.0f);
            T17Vec4 cp   = v4_add(cap_start, v4_scale(cap_axis, t));
            float   prad = m_ldf32(m, pdata + 0x08u);

            T17Vec4 df   = v4_sub(p, cp);
            float   d2   = v4_dot3(df, df);
            if (__builtin_expect(cap_radius >= 0.0f && cap_radius < 1e17f &&
                                 prad >= 0.0f && prad < 1e17f, 1)) {
                float sum_r = cap_radius + prad;
                if (__builtin_expect(d2 > (sum_r * sum_r) * 1.01f + 1e-4f, 1)) {
                    continue;
                }
            }
            float   invd = t17_arm_rsqrt2_safe(d2);
            float   dist = d2 * invd;
            float   pen  = (dist - cap_radius) - prad;
            if (!(pen < 0.0f)) {
                continue;
            }

            T17Vec4 normal    = v4_scale(df, invd);
            uint32_t prev_base = m_ldp32(m, sim_data + 0x30u);
            T17Vec4 contact   = v4_add(cp, v4_scale(normal, cap_radius));
            T17Vec4 prev      = m_ldv4(m, prev_base + poff);
            float   dn        = v4_dot3(normal, v4_sub(p, contact));
            float   push      = prad - dn;
            T17Vec4 np        = v4_add(p, v4_scale(normal, push));

            T17Vec4 col_pos   = m_ldv4(m, collider + 0x50u);
            T17Vec4 lin_vel   = m_ldv4(m, collider + 0x60u);
            T17Vec4 ang_vel   = m_ldv4(m, collider + 0x70u);

            T17Vec4 r_vec     = v4_sub(contact, col_pos);
            T17Vec4 surf_vel  = v4_add(lin_vel, v4_cross_hk(ang_vel, r_vec));
            T17Vec4 rel_disp  = v4_sub(v4_sub(np, prev), v4_scale(surf_vel, dt));
            float   vn        = v4_dot3(normal, rel_disp);
            T17Vec4 vt        = v4_sub(rel_disp, v4_scale(normal, vn));
            float   fric      = m_ldf32(m, pdata + 0x0cu);

            m_stv4(m, pos_base + poff, np);
            m_stv4(m, prev_base + poff, v4_add(prev, v4_scale(vt, fric)));
        }
    }
}

// Native-endian stack-buffer fast path for hclCapsuleShape::collideParticles (0x03139f40):
// Operates directly on nb->pos[], nb->prev[], nb->pdata[] (ZERO per-particle LE loads/stores,
// ZERO guest LIFO rad/fric array copies!). 100% 0-ULP identical to hle_game_03139f40.
void hle_game_03139f40_direct_nb(
    const uint8_t *m,
    uint32_t collider,
    const uint16_t *pidx_list,
    uint32_t num_particles,
    ClothNativeBuf *nb,
    float dt)
{
    if (num_particles == 0u) return;

    cloth_nbuf_ensure_valid(m, nb);

    uint32_t shape = m_ldp32(m, collider + 0x88u);
    T17Vec4 col0 = m_ldv4(m, collider + 0x20u);
    T17Vec4 col1 = m_ldv4(m, collider + 0x30u);
    T17Vec4 col2 = m_ldv4(m, collider + 0x40u);
    T17Vec4 col3 = m_ldv4(m, collider + 0x50u);

    T17Vec4 local_start = m_ldv4(m, shape + 0x20u);
    T17Vec4 local_end   = m_ldv4(m, shape + 0x30u);
    float   cap_radius  = m_ldf32(m, shape + 0x50u);

    T17Vec4 __attribute__((aligned(16))) cap_start = mat4_xform_pt(col0, col1, col2, col3, local_start);
    T17Vec4 cap_end   = mat4_xform_pt(col0, col1, col2, col3, local_end);

    T17Vec4 __attribute__((aligned(16))) cap_axis = v4_sub(cap_end, cap_start);
    float   axis_d2  = v4_dot3(cap_axis, cap_axis);
    float   axis_inv = t17_arm_rsqrt2_safe(axis_d2);
    float   axis_len = axis_d2 * axis_inv;
    float   inv_sq   = 1.0f / (axis_len * axis_len);

    T17Vec4    *pos_nb   = nb->pos;
    T17Vec4    *prev_nb  = nb->prev;
    ClothPData *pdata_nb = nb->pdata;
    uint32_t    n_nb     = nb->num_parts;

    uint32_t num_batches = (num_particles >> 4) & 0xffffu;
    uint32_t cursor = 0u;
    uint8_t  wrote_any = 0u;
    const int cap_r_ok = (cap_radius >= 0.0f && cap_radius < 1e17f);
#ifdef __WIIU__
    const int ps_aligned = (((uintptr_t)pos_nb) & 7u) == 0u;
#endif

    if (num_batches != 0u) {
        T17Vec4 lin_vel = m_ldv4(m, collider + 0x60u);
        T17Vec4 ang_vel = m_ldv4(m, collider + 0x70u);
        const float eps = t17_u32_to_f32(0x34000000u);

        for (uint32_t b = 0u; b < num_batches; b++) {
            uint16_t pidx[16];
            float    prad[16];
            T17Vec4  ppos[16]    __attribute__((aligned(16)));
            T17Vec4  closest[16] __attribute__((aligned(16)));
            T17Vec4  diff[16]    __attribute__((aligned(16)));
            float    inv_dist[16];
            uint32_t hit_mask[4] = { 0u, 0u, 0u, 0u };

            uint32_t any_hit = 0u;
            for (uint32_t g = 0u; g < 4u; g++) {
                uint32_t gmask = 0u;
                for (uint32_t lane = 0u; lane < 4u; lane++) {
                    uint32_t i  = (g << 2) + lane;
                    uint16_t id = pidx_list[cursor + i];
                    float   rd  = pdata_nb[id].rad;
#ifdef __WIIU__
                    if (__builtin_expect(ps_aligned, 1)) {
                        float proj = t17_cap_proj_ps(&pos_nb[id], &cap_start, &cap_axis);
                        float t    = t17_clamp01(proj * inv_sq);
                        float d2   = eps + t17_cap_dist2_ps(&pos_nb[id], &cap_start, &cap_axis, t);
                        if (__builtin_expect(cap_r_ok && rd >= 0.0f && rd < 1e17f, 1)) {
                            float sum_r = cap_radius + rd;
                            if (__builtin_expect(d2 > (sum_r * sum_r) * 1.01f + 1e-4f, 1)) {
                                continue;
                            }
                        }
                        float invd = t17_arm_rsqrt2_safe(d2);
                        float dist = d2 * invd;
                        float pen  = (dist - cap_radius) - rd;
                        if (pen < 0.0f) {
                            pidx[i]     = id;
                            prad[i]     = rd;
                            inv_dist[i] = invd;
                            t17_cap_hit_vectors_ps(&pos_nb[id], &cap_start, &cap_axis, t,
                                                   &ppos[i], &closest[i], &diff[i]);
                            gmask |= (1u << lane);
                        }
                        continue;
                    }
#endif
                    {
                        T17Vec4 p  = pos_nb[id];
                        float proj = v4_dot3(cap_axis, v4_sub(p, cap_start));
                        float t    = t17_clamp01(proj * inv_sq);
                        T17Vec4 cp = v4_add(cap_start, v4_scale(cap_axis, t));
                        T17Vec4 df = v4_sub(p, cp);
                        float d2   = eps + v4_dot3(df, df);
                        if (__builtin_expect(cap_r_ok && rd >= 0.0f && rd < 1e17f, 1)) {
                            float sum_r = cap_radius + rd;
                            if (__builtin_expect(d2 > (sum_r * sum_r) * 1.01f + 1e-4f, 1)) {
                                continue;
                            }
                        }
                        float invd = t17_arm_rsqrt2_safe(d2);
                        float dist = d2 * invd;
                        float pen  = (dist - cap_radius) - rd;
                        if (pen < 0.0f) {
                            pidx[i]     = id;
                            prad[i]     = rd;
                            ppos[i]     = p;
                            closest[i]  = cp;
                            diff[i]     = df;
                            inv_dist[i] = invd;
                            gmask |= (1u << lane);
                        }
                    }
                }
                hit_mask[g] = gmask;
                any_hit |= gmask;
            }
            cursor += 16u;

            if (any_hit == 0u) {
                continue;
            }
            wrote_any = 1u;

            for (uint32_t g = 0u; g < 4u; g++) {
                uint32_t mask = hit_mask[g];
                if (mask == 0u) continue;

                uint16_t hit_id[4];
                T17Vec4  new_pos[4];
                T17Vec4  old_prev[4];
                T17Vec4  fric_delta[4];
                uint32_t k = 0u;

                for (uint32_t lane = 0u; lane < 4u; lane++) {
                    if (!(mask & (1u << lane))) continue;
                    uint32_t i    = (g << 2) + lane;
                    uint16_t id   = pidx[i];
                    float    fric = pdata_nb[id].fric;

                    T17Vec4 normal    = v4_scale(diff[i], inv_dist[i]);
                    T17Vec4 contact   = v4_add(closest[i], v4_scale(normal, cap_radius));
                    float   dn        = v4_dot3(normal, v4_sub(ppos[i], contact));
                    float   push      = prad[i] - dn;
                    T17Vec4 np        = v4_add(ppos[i], v4_scale(normal, push));
                    T17Vec4 prev      = prev_nb[id];

                    T17Vec4 r         = v4_sub(contact, col3);
                    T17Vec4 surf_vel  = v4_add(lin_vel, v4_cross_hk(ang_vel, r));
                    T17Vec4 rel_disp  = v4_sub(v4_sub(np, prev), v4_scale(surf_vel, dt));
                    float   vn        = v4_dot3(normal, rel_disp);
                    T17Vec4 vt        = v4_sub(rel_disp, v4_scale(normal, vn));
                    T17Vec4 delta     = v4_scale(vt, fric);

                    hit_id[k]     = id;
                    new_pos[k]    = np;
                    old_prev[k]   = prev;
                    fric_delta[k] = delta;
                    k++;
                }

                for (uint32_t m_idx = 0u; m_idx < k; m_idx++) {
                    pos_nb[hit_id[m_idx]] = new_pos[m_idx];
                }

                if (k == 1u) {
                    prev_nb[hit_id[0]] = v4_add(old_prev[0], fric_delta[0]);
                } else {
                    prev_nb[hit_id[0]] = v4_add(fric_delta[1], v4_add(old_prev[0], fric_delta[0]));
                    for (uint32_t m_idx = 2u; m_idx < k; m_idx++) {
                        prev_nb[hit_id[m_idx]] = v4_add(old_prev[m_idx], fric_delta[m_idx]);
                    }
                }
            }
        }
    }

    uint32_t rem = num_particles & 0xfu;
    if (rem != 0u) {
        T17Vec4 lin_vel = m_ldv4(m, collider + 0x60u);
        T17Vec4 ang_vel = m_ldv4(m, collider + 0x70u);
        for (uint32_t r_idx = 0u; r_idx < rem; r_idx++) {
            uint32_t id = (uint32_t)pidx_list[cursor + r_idx];
            if (__builtin_expect(id >= n_nb, 0)) continue;

            T17Vec4 p;
            float   prad = pdata_nb[id].rad;
            T17Vec4 cp, df;
            float   d2;
#ifdef __WIIU__
            if (__builtin_expect(ps_aligned, 1)) {
                float proj = t17_cap_proj_ps(&pos_nb[id], &cap_start, &cap_axis);
                float rawt = inv_sq * proj;
                float t    = (rawt < 0.0f) ? 0.0f : t17_fmin(rawt, 1.0f);
                d2         = t17_cap_dist2_ps(&pos_nb[id], &cap_start, &cap_axis, t);
                if (__builtin_expect(cap_r_ok && prad >= 0.0f && prad < 1e17f, 1)) {
                    float sum_r = cap_radius + prad;
                    if (__builtin_expect(d2 > (sum_r * sum_r) * 1.01f + 1e-4f, 1)) {
                        continue;
                    }
                }
                t17_cap_hit_vectors_ps(&pos_nb[id], &cap_start, &cap_axis, t, &p, &cp, &df);
            } else
#endif
            {
                p          = pos_nb[id];
                float proj = v4_dot3(cap_axis, v4_sub(p, cap_start));
                float rawt = inv_sq * proj;
                float t    = (rawt < 0.0f) ? 0.0f : t17_fmin(rawt, 1.0f);
                cp         = v4_add(cap_start, v4_scale(cap_axis, t));
                df         = v4_sub(p, cp);
                d2         = v4_dot3(df, df);
                if (__builtin_expect(cap_r_ok && prad >= 0.0f && prad < 1e17f, 1)) {
                    float sum_r = cap_radius + prad;
                    if (__builtin_expect(d2 > (sum_r * sum_r) * 1.01f + 1e-4f, 1)) {
                        continue;
                    }
                }
            }
            float   invd = t17_arm_rsqrt2_safe(d2);
            float   dist = d2 * invd;
            float   pen  = (dist - cap_radius) - prad;
            if (!(pen < 0.0f)) {
                continue;
            }

            T17Vec4 normal   = v4_scale(df, invd);
            T17Vec4 contact  = v4_add(cp, v4_scale(normal, cap_radius));
            T17Vec4 prev     = prev_nb[id];
            float   dn       = v4_dot3(normal, v4_sub(p, contact));
            float   push     = prad - dn;
            T17Vec4 np       = v4_add(p, v4_scale(normal, push));

            T17Vec4 r_vec    = v4_sub(contact, col3);
            T17Vec4 surf_vel = v4_add(lin_vel, v4_cross_hk(ang_vel, r_vec));
            T17Vec4 rel_disp = v4_sub(v4_sub(np, prev), v4_scale(surf_vel, dt));
            float   vn       = v4_dot3(normal, rel_disp);
            T17Vec4 vt       = v4_sub(rel_disp, v4_scale(normal, vn));
            float   fric     = pdata_nb[id].fric;

            pos_nb[id]  = np;
            prev_nb[id] = v4_add(prev, v4_scale(vt, fric));
            wrote_any   = 1u;
        }
    }

    if (wrote_any) {
        nb->pos_dirty  = 1u;
        nb->prev_dirty = 1u;
    }
}

// ============================================================================
// 2. 0x030c35e0: hclStandardLinkConstraintSet::solve (81 insns, pure cloth leaf)
// ============================================================================

void hle_game_030c35e0_nb(Cpu *c, ClothNativeBuf *nb) {
    float stiffness_scale = v_get_f32(c, 0);
    if (stiffness_scale <= 0.0f) {
        return;
    }

    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t ctx  = (uint32_t)c->x[1];

    uint32_t setup_ptr = m_ldp32(m, ctx + 0x18u);
    uint32_t pos_base  = m_ldp32(m, ctx + 0x20u);
    uint32_t pdata_arr = m_ldp32(m, setup_ptr + 0x40u);

    uint32_t tls_key_ptr = m_ldp32(m, 0x0432a848u);
    uint16_t tls_key     = m_ld16(m, tls_key_ptr);
    uint64_t ms          = t17_tls_get(c, tls_key, 0x030c361cull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t17_monitor_begin(c, ms, 0x0395534dull, 0x030c3634ull);
    }

    int32_t count = (int32_t)m_ld32(m, self + 0x30u);
    if (count >= 1) {
        uint32_t link_ptr = m_ldp32(m, self + 0x28u);
        if (cloth_nbuf_matches(m, nb, ctx)) {
            cloth_nbuf_ensure_valid(m, nb);
            T17Vec4    *pos_nb   = nb->pos;
            ClothPData *pdata_nb = nb->pdata;
            uint32_t    n_nb     = nb->num_parts;
#ifdef __WIIU__
            if (__builtin_expect((((uintptr_t)pos_nb) & 7u) == 0u, 1)) {
                for (int32_t i = 0; i < count; i++, link_ptr += 0x0cu) {
                    uint32_t ia    = (uint32_t)m_ld16(m, link_ptr + 0x00u);
                    uint32_t ib    = (uint32_t)m_ld16(m, link_ptr + 0x02u);
                    float    rest  = m_ldf32(m, link_ptr + 0x04u);
                    float    stiff = m_ldf32(m, link_ptr + 0x08u);

                    if (__builtin_expect(ia < n_nb && ib < n_nb, 1)) {
                        t17_link_solve_nb_ps(&pos_nb[ia], &pos_nb[ib],
                                             pdata_nb[ia].inv_mass, pdata_nb[ib].inv_mass,
                                             rest, stiff, stiffness_scale);
                    } else {
                        cloth_nbuf_flush(m, nb);
                        uint32_t idx_a = ia << 4;
                        uint32_t idx_b = ib << 4;
                        T17Vec4 pa = m_ldv4(m, pos_base + idx_a);
                        T17Vec4 pb = m_ldv4(m, pos_base + idx_b);
                        float   wa = m_ldf32(m, pdata_arr + idx_a + 0x04u);
                        float   wb = m_ldf32(m, pdata_arr + idx_b + 0x04u);

                        T17Vec4 diff = v4_sub(pb, pa);
                        float   d2   = v4_dot3(diff, diff);
                        float   invd = t17_arm_rsqrt1_safe(d2);
                        float   dist = d2 * invd;

                        float   corr = stiffness_scale * ((dist - rest) * stiff);
                        T17Vec4 dir  = v4_scale(diff, invd);
                        T17Vec4 disp = v4_scale(dir, corr);

                        m_stv4(m, pos_base + idx_a, v4_add(pa, v4_scale(disp, wa)));
                        T17Vec4 pb_cur = m_ldv4(m, pos_base + idx_b);
                        m_stv4(m, pos_base + idx_b, v4_sub(pb_cur, v4_scale(disp, wb)));
                        nb->valid = 0u;
                        cloth_nbuf_ensure_valid(m, nb);
                    }
                }
            } else
#endif
            for (int32_t i = 0; i < count; i++, link_ptr += 0x0cu) {
                uint32_t ia    = (uint32_t)m_ld16(m, link_ptr + 0x00u);
                uint32_t ib    = (uint32_t)m_ld16(m, link_ptr + 0x02u);
                float    rest  = m_ldf32(m, link_ptr + 0x04u);
                float    stiff = m_ldf32(m, link_ptr + 0x08u);

                if (__builtin_expect(ia < n_nb && ib < n_nb, 1)) {
                    float wa = pdata_nb[ia].inv_mass;
                    float wb = pdata_nb[ib].inv_mass;
                    T17Vec4 pa = pos_nb[ia];
                    T17Vec4 pb = pos_nb[ib];

                    T17Vec4 diff = v4_sub(pb, pa);
                    float   d2   = v4_dot3(diff, diff);
                    float   invd = t17_arm_rsqrt1_safe(d2);
                    float   dist = d2 * invd;

                    float   corr = stiffness_scale * ((dist - rest) * stiff);
                    T17Vec4 dir  = v4_scale(diff, invd);
                    T17Vec4 disp = v4_scale(dir, corr);

                    pos_nb[ia] = v4_add(pa, v4_scale(disp, wa));
                    T17Vec4 pb_cur = pos_nb[ib];
                    pos_nb[ib] = v4_sub(pb_cur, v4_scale(disp, wb));
                } else {
                    cloth_nbuf_flush(m, nb);
                    uint32_t idx_a = ia << 4;
                    uint32_t idx_b = ib << 4;
                    T17Vec4 pa = m_ldv4(m, pos_base + idx_a);
                    T17Vec4 pb = m_ldv4(m, pos_base + idx_b);
                    float   wa = m_ldf32(m, pdata_arr + idx_a + 0x04u);
                    float   wb = m_ldf32(m, pdata_arr + idx_b + 0x04u);

                    T17Vec4 diff = v4_sub(pb, pa);
                    float   d2   = v4_dot3(diff, diff);
                    float   invd = t17_arm_rsqrt1_safe(d2);
                    float   dist = d2 * invd;

                    float   corr = stiffness_scale * ((dist - rest) * stiff);
                    T17Vec4 dir  = v4_scale(diff, invd);
                    T17Vec4 disp = v4_scale(dir, corr);

                    m_stv4(m, pos_base + idx_a, v4_add(pa, v4_scale(disp, wa)));
                    T17Vec4 pb_cur = m_ldv4(m, pos_base + idx_b);
                    m_stv4(m, pos_base + idx_b, v4_sub(pb_cur, v4_scale(disp, wb)));
                    nb->valid = 0u;
                    cloth_nbuf_ensure_valid(m, nb);
                }
            }
            nb->pos_dirty = 1u;
        } else {
            for (int32_t i = 0; i < count; i++, link_ptr += 0x0cu) {
                uint32_t idx_a = (uint32_t)m_ld16(m, link_ptr + 0x00u) << 4;
                uint32_t idx_b = (uint32_t)m_ld16(m, link_ptr + 0x02u) << 4;
                float    rest  = m_ldf32(m, link_ptr + 0x04u);
                float    stiff = m_ldf32(m, link_ptr + 0x08u);

                T17Vec4 pa = m_ldv4(m, pos_base + idx_a);
                T17Vec4 pb = m_ldv4(m, pos_base + idx_b);
                float   wa = m_ldf32(m, pdata_arr + idx_a + 0x04u);
                float   wb = m_ldf32(m, pdata_arr + idx_b + 0x04u);

                T17Vec4 diff = v4_sub(pb, pa);
                float   d2   = v4_dot3(diff, diff);
                float   invd = t17_arm_rsqrt1_safe(d2);
                float   dist = d2 * invd;

                float   corr = stiffness_scale * ((dist - rest) * stiff);
                T17Vec4 dir  = v4_scale(diff, invd);
                T17Vec4 disp = v4_scale(dir, corr);

                T17Vec4 new_pa = v4_add(pa, v4_scale(disp, wa));
                m_stv4(m, pos_base + idx_a, new_pa);

                // Reload pb after storing pa in case idx_a == idx_b!
                T17Vec4 pb_cur = m_ldv4(m, pos_base + idx_b);
                T17Vec4 new_pb = v4_sub(pb_cur, v4_scale(disp, wb));
                m_stv4(m, pos_base + idx_b, new_pb);
            }
        }
    }

    if (__builtin_expect(ms != 0ull, 0)) {
        t17_monitor_end(c, ms, 0x0396dc87ull, 0x030c3710ull);
    }
}

void hle_game_030c35e0(Cpu *c) {
    hle_game_030c35e0_nb(c, NULL);
}

// ============================================================================
// 3. 0x01c8e620: Actor 2D/3D Sight/Range Sensor (85 insns)
//    Inlines 0x017d6d40, 0x0101c780 -> 0x0101c520 -> 0x0298b400, and 0x0101c640.
// ============================================================================

static inline uint32_t t17_atan_lut(const uint8_t *m, float x) {
    // Exact 0x0298b400: fcvtzs w9, s0, #7; tbl = [0x04319678]
    float    scaled = x * 128.0f;
    int32_t  idx    = (int32_t)scaled;
    uint32_t tbl    = m_ldp32(m, 0x04319678u);
    uint32_t ent    = tbl + (uint32_t)(idx << 3);
    uint32_t base   = m_ld32(m, ent);
    float    slope  = m_ldf32(m, ent + 4u);
    float    frac   = scaled - (float)idx;
    return base + (uint32_t)(frac * slope);
}

// Exact 0x0101c520(s0 = dx, s1 = dz) -> uint32_t angle
static inline uint32_t t17_atan2_idx(const uint8_t *m, float dx, float dz) {
    if (dx == 0.0f && dz == 0.0f) {
        return 0u;
    }
    if (dz < 0.0f) {
        if (dx < 0.0f) {
            if (dz <= dx) {
                return t17_atan_lut(m, dx / dz) ^ 0x80000000u;
            }
            return 0xc0000000u - t17_atan_lut(m, dz / dx);
        } else {
            float ndz = t17_fneg(dz);
            if (ndz >= dx) {
                return 0x80000000u - t17_atan_lut(m, dx / ndz);
            }
            return t17_atan_lut(m, ndz / dx) + 0x40000000u;
        }
    } else {
        if (dx < 0.0f) {
            float ndx = t17_fneg(dx);
            if (ndx <= dz) {
                return (uint32_t)(-(int32_t)t17_atan_lut(m, ndx / dz));
            }
            return t17_atan_lut(m, dz / ndx) + 0xc0000000u;
        } else {
            if (dz >= dx) {
                return t17_atan_lut(m, dx / dz);
            }
            return 0x40000000u - t17_atan_lut(m, dz / dx);
        }
    }
}

static void hle_game_01c8e620(Cpu *c) {
    uint8_t *m      = c->mem;
    uint32_t self   = (uint32_t)c->x[0];
    uint32_t target = (uint32_t)c->x[1];
    uint32_t out_d  = (uint32_t)c->x[2];

    uint32_t actor = m_ldp32(m, self + 0x08u);
    uint32_t comp  = m_ldp32(m, actor + 0x48u);
    if (comp == 0u) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t x22 = m_ldp32(m, comp + 0x68u);
    if (x22 == 0u) {
        c->x[0] = 0ull;
        return;
    }

    // Inline 0x017d6d40(actor, 10, 1):
    // Since idx=10 < 20, flag=1, comp!=0, x22!=0: actor[0xc20 + 10*12] * x22[0x2a0..0x2a8]
    uint32_t off10 = actor + 0xc20u + 10u * 12u;
    float ox = m_ldf32(m, off10 + 0u) * m_ldf32(m, x22 + 0x2a0u);
    float oy = m_ldf32(m, off10 + 4u) * m_ldf32(m, x22 + 0x2a4u);
    float oz = m_ldf32(m, off10 + 8u) * m_ldf32(m, x22 + 0x2a8u);

    float ex = ox + m_ldf32(m, x22 + 0x278u);
    float ey = oy + m_ldf32(m, x22 + 0x27cu);
    float ez = oz + m_ldf32(m, x22 + 0x280u);

    float tx = m_ldf32(m, target + 0x00u);
    float ty = m_ldf32(m, target + 0x04u);
    float tz = m_ldf32(m, target + 0x08u);

    float dx = tx - ex;
    float dz = tz - ez;
    float dist = sqrtf(dx * dx + dz * dz);
    if (__builtin_expect(dist != dist, 0)) {
        v_set_f32_zero_hi(c, 0, dx * dx + dz * dz);
        t17_call(c, 0x0320e570ull, 0x01c8e6b4ull);
        dist = v_get_f32(c, 0);
    }

    if (out_d != 0u) {
        m_stf32(m, out_d, dist);
    }

    // Virtual check 1: ((*(u64*)(*(u64*)(self+0x2a0) + 0x10)))(self+0x2a0)
    uint32_t sub  = self + 0x2a0u;
    uint32_t vtbl = m_ldp32(m, sub);
    uint64_t fn1  = m_ld64(m, vtbl + 0x10u);
    uint64_t saved_sp = c->sp;
    c->sp   = saved_sp - 0x70ull;
    c->x[0] = (uint64_t)sub;
    t17_call(c, fn1, 0x01c8e6d4ull);
    if ((c->x[0] & 1ull) != 0ull) {
        uint32_t vtbl2 = m_ldp32(m, sub);
        uint64_t fn2   = m_ld64(m, vtbl2);
        c->x[0] = (uint64_t)sub;
        c->x[1] = (uint64_t)target;
        t17_call(c, fn2, 0x01c8e6ecull);
        if ((c->x[0] & 1ull) == 0ull) {
            c->sp   = saved_sp;
            c->x[0] = 0ull;
            return;
        }
    }
    c->sp = saved_sp;

    float max_dist = m_ldf32(m, self + 0x29cu);
    float dy       = ty - ey;
    if (!(dist < max_dist && dy >= -15.0f && dy <= 40.0f)) {
        c->x[0] = 0ull;
        return;
    }

    // Inline 0x0101c780(&eye, target) -> 0x0101c520(tx-ex, tz-ez) and 0x0101c640
    uint32_t angle = t17_atan2_idx(m, dx, dz);
    uint32_t yaw   = m_ld32(m, x22 + 0x2b4u);
    uint32_t diff;
    if (angle == yaw) {
        diff = 0u;
    } else {
        diff = (yaw < angle) ? (angle - yaw) : (yaw - angle);
        if (diff >= 0x80000001u) {
            diff = (uint32_t)(-(int32_t)diff);
        }
    }

    uint32_t max_ang = m_ld32(m, self + 0x298u);
    c->x[0] = (diff < max_ang) ? 1ull : 0ull;
}

// ============================================================================
// 4. 0x0311eda0: hclSimulateOperator::operate (683 insns)
//    Inlines:
//      - 0x03085a30 (collider linVel & angVel update, 133 insns)
//      - 0x02f831a0 (mat33 -> quat, 98 insns)
//      - 0x02f833f0 (quat -> mat33, 45 insns)
//      - 0x02f82b30 (quat -> angle = 2*acosf_clamped(|q.w|), 10 insns)
//      - 0x02f833d0 (48-byte mat33 copy)
//      - 0x030840a0 / 0x030840e0 / 0x03084260 / 0x03084cf0
//      - 0x0311eb80 fast-out when *(u8*)(simData + 0x268) == 0
//      - 0x02f86e40 (Havok TLS)
//    Keeps 100% full-rate 30 Hz dt!
// ============================================================================

// Exact 0x02f831a0: Havok 3x3 column-major rotation matrix -> quaternion (x,y,z,w)
static T17Vec4 hk_mat33_to_quat(Cpu *c, const float col[3][3]) {
    float trace = (col[0][0] + col[1][1]) + col[2][2];
    T17Vec4 q;
    if (trace > 0.0f) {
        float arg = trace + 1.0f;
        float s   = sqrtf(arg);
        if (__builtin_expect(s != s, 0)) {
            v_set_f32_zero_hi(c, 0, arg);
            t17_call(c, 0x02f82050ull, 0x02f831f0ull);
            s = v_get_f32(c, 0);
        }
        float inv = 0.5f / s;
        q.x = inv * (col[1][2] - col[2][1]);
        q.y = inv * (col[2][0] - col[0][2]);
        q.z = inv * (col[0][1] - col[1][0]);
        q.w = s * 0.5f;
        return q;
    }

    int i = (col[1][1] > col[0][0]) ? 1 : 0;
    if (col[2][2] > col[i][i]) i = 2;
    static const int nxt[3] = { 1, 2, 0 };
    int j = nxt[i];
    int k = nxt[j];

    float arg = (col[i][i] - (col[j][j] + col[k][k])) + 1.0f;
    float s   = sqrtf(arg);
    if (__builtin_expect(s != s, 0)) {
        v_set_f32_zero_hi(c, 0, arg);
        t17_call(c, 0x02f82050ull, 0x02f832a4ull);
        s = v_get_f32(c, 0);
    }
    float inv = 0.5f / s;
    float out[4];
    out[i] = s * 0.5f;
    out[3] = inv * (col[j][k] - col[k][j]);
    out[j] = inv * (col[i][j] + col[j][i]);
    out[k] = inv * (col[i][k] + col[k][i]);
    q.x = out[0];
    q.y = out[1];
    q.z = out[2];
    q.w = out[3];
    return q;
}

static T17Vec4 hk_mat33_mem_to_quat(Cpu *c, const uint8_t *m, uint32_t addr) {
    float col[3][3];
    col[0][0] = m_ldf32(m, addr + 0x00u);
    col[0][1] = m_ldf32(m, addr + 0x04u);
    col[0][2] = m_ldf32(m, addr + 0x08u);
    col[1][0] = m_ldf32(m, addr + 0x10u);
    col[1][1] = m_ldf32(m, addr + 0x14u);
    col[1][2] = m_ldf32(m, addr + 0x18u);
    col[2][0] = m_ldf32(m, addr + 0x20u);
    col[2][1] = m_ldf32(m, addr + 0x24u);
    col[2][2] = m_ldf32(m, addr + 0x28u);
    return hk_mat33_to_quat(c, col);
}

// Exact 0x02f833f0: Havok quaternion -> 3x3 column-major rotation matrix (48 bytes, lane 3 = 0.0f)
static inline void hk_quat_to_mat33_mem(uint8_t *m, uint32_t dst, T17Vec4 q) {
    float x2 = q.x + q.x;
    float y2 = q.y + q.y;
    float z2 = q.z + q.z;

    float xx = x2 * q.x;
    float xy = y2 * q.x;
    float xz = z2 * q.x;
    float yy = y2 * q.y;
    float yz = z2 * q.y;
    float zz = z2 * q.z;
    float wx = x2 * q.w;
    float wy = y2 * q.w;
    float wz = z2 * q.w;

    m_stf32(m, dst + 0x00u, 1.0f - (yy + zz));
    m_stf32(m, dst + 0x04u, xy + wz);
    m_stf32(m, dst + 0x08u, xz - wy);
    m_stf32(m, dst + 0x0cu, 0.0f);

    m_stf32(m, dst + 0x10u, xy - wz);
    m_stf32(m, dst + 0x14u, 1.0f - (xx + zz));
    m_stf32(m, dst + 0x18u, yz + wx);
    m_stf32(m, dst + 0x1cu, 0.0f);

    m_stf32(m, dst + 0x20u, xz + wy);
    m_stf32(m, dst + 0x24u, yz - wx);
    m_stf32(m, dst + 0x28u, 1.0f - (xx + yy));
    m_stf32(m, dst + 0x2cu, 0.0f);
}

// Exact 0x02f82b30 -> 0x02f820e0: angle = 2.0f * acosf_clamped(|q.w|)
static inline float hk_quat_get_angle(Cpu *c, float qw) {
    float a = t17_fabs(qw);
    float ac;
    if (a >= 1.0f) {
        ac = (a > 0.0f) ? 0.0f : t17_u32_to_f32(0x40490fdbu);
    } else {
#ifdef GAME_HOT_HLE_STANDALONE
        v_set_f32_zero_hi(c, 0, a);
        t17_call(c, 0x0320e8a0ull, 0x02f82b48ull);
        ac = v_get_f32(c, 0);
#else
        (void)c;
        ac = acosf(a);
#endif
    }
    return ac + ac;
}

// Inline 0x03085a30(collider, newTf, oldTf = collider+0x20, normalize=0, dt)
static void hk_update_collider_vel(Cpu *c, uint8_t *m, uint32_t collider,
                                   const T17Vec4 new_tf[4], float dt) {
    // When oldTf == collider + 0x20, copying oldTf -> collider+0x20..0x5F is a no-op.
    T17Vec4 old_pos = m_ldv4(m, collider + 0x50u);
    T17Vec4 dpos    = v4_sub(new_tf[3], old_pos);

    // Exact 0-ULP identity fast-path: if 3x3 rotation is bit-identical and finite,
    // q0 == q1 => cross(q1, q0) == (0,0,0) => qd.xyz == (0,0,0) => im2 == 0 <= eps => angVel = 0!
    uint32_t u00 = t17_f32_to_u32(new_tf[0].x);
    uint32_t u01 = t17_f32_to_u32(new_tf[0].y);
    uint32_t u02 = t17_f32_to_u32(new_tf[0].z);
    uint32_t u10 = t17_f32_to_u32(new_tf[1].x);
    uint32_t u11 = t17_f32_to_u32(new_tf[1].y);
    uint32_t u12 = t17_f32_to_u32(new_tf[1].z);
    uint32_t u20 = t17_f32_to_u32(new_tf[2].x);
    uint32_t u21 = t17_f32_to_u32(new_tf[2].y);
    uint32_t u22 = t17_f32_to_u32(new_tf[2].z);

    uint32_t rot_diff =
        (u00 ^ m_ld32(m, collider + 0x20u)) | (u01 ^ m_ld32(m, collider + 0x24u)) |
        (u02 ^ m_ld32(m, collider + 0x28u)) | (u10 ^ m_ld32(m, collider + 0x30u)) |
        (u11 ^ m_ld32(m, collider + 0x34u)) | (u12 ^ m_ld32(m, collider + 0x38u)) |
        (u20 ^ m_ld32(m, collider + 0x40u)) | (u21 ^ m_ld32(m, collider + 0x44u)) |
        (u22 ^ m_ld32(m, collider + 0x48u));

    if (__builtin_expect(rot_diff == 0u, 1)) {
        const uint32_t exp_mask = 0x7f800000u;
        if ((u00 & exp_mask) != exp_mask && (u01 & exp_mask) != exp_mask && (u02 & exp_mask) != exp_mask &&
            (u10 & exp_mask) != exp_mask && (u11 & exp_mask) != exp_mask && (u12 & exp_mask) != exp_mask &&
            (u20 & exp_mask) != exp_mask && (u21 & exp_mask) != exp_mask && (u22 & exp_mask) != exp_mask) {
            m_st64(m, collider + 0x70u, 0ull);
            m_st64(m, collider + 0x78u, 0ull);
            float inv_dt = 1.0f / dt;
            m_stv4(m, collider + 0x60u, v4_scale(dpos, inv_dt));
            return;
        }
    }

    float new_m[3][3] = {
        { new_tf[0].x, new_tf[0].y, new_tf[0].z },
        { new_tf[1].x, new_tf[1].y, new_tf[1].z },
        { new_tf[2].x, new_tf[2].y, new_tf[2].z },
    };
    T17Vec4 q0 = hk_mat33_to_quat(c, new_m);
    T17Vec4 q1 = hk_mat33_mem_to_quat(c, m, collider + 0x20u);

    // qdiff = q0 * conj(q1):
    //   xyz = q0 * q1.w + (cross(q1, q0) - q1 * q0.w)
    //   w   = dot4(q0, q1)
    T17Vec4 cr  = v4_cross_hk(q1, q0);
    T17Vec4 qd  = v4_add(v4_scale(q0, q1.w), v4_sub(cr, v4_scale(q1, q0.w)));
    qd.w = v4_dot4(q0, q1);

    float angle = hk_quat_get_angle(c, qd.w);
    const float eps = t17_u32_to_f32(0x34000000u); // 1.1920929e-7f
    if (angle > 0.0f) {
        float im2 = v4_dot3(qd, qd);
        if (im2 > eps) {
            float   inv   = t17_arm_rsqrt2_safe(im2);
            T17Vec4 axis  = v4_scale(qd, inv);
            if (qd.w < 0.0f) {
                axis.x = t17_fneg(axis.x);
                axis.y = t17_fneg(axis.y);
                axis.z = t17_fneg(axis.z);
                axis.w = t17_fneg(axis.w);
            }
            float scale = angle / dt;
            m_stv4(m, collider + 0x70u, v4_scale(axis, scale));
        } else {
            m_st64(m, collider + 0x70u, 0ull);
            m_st64(m, collider + 0x78u, 0ull);
        }
    } else {
        m_st64(m, collider + 0x70u, 0ull);
        m_st64(m, collider + 0x78u, 0ull);
    }

    float inv_dt = 1.0f / dt;
    m_stv4(m, collider + 0x60u, v4_scale(dpos, inv_dt));
}

// Inline 0x03084260: compute particle AABB into simData+0x60..0x7F
static void hk_compute_sim_aabb(Cpu *c, uint8_t *m, uint32_t sim_data, uint16_t ms_key,
                                ClothNativeBuf *nb) {
    uint64_t ms = t17_tls_get(c, ms_key, 0x03084284ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t17_monitor_begin(c, ms, 0x0392933bull, 0x0308429cull);
    }
    float big = t17_u32_to_f32(0x7f7fffeeu); // [0x043275e0]+0x240 = 3.4028200e+38f
    T17Vec4 bmin = { big, big, big, big };
    T17Vec4 bmax = { -big, -big, -big, -big };

    int32_t count = (int32_t)m_ld32(m, sim_data + 0x28u);
    if (count >= 1) {
        if (nb != NULL && nb->valid && cloth_nbuf_matches(m, nb, sim_data)) {
            const T17Vec4 *pos_nb = nb->pos;
            for (int32_t i = 0; i < count; i++) {
                T17Vec4 v = pos_nb[i];
                bmin.x = t17_fmin(bmin.x, v.x);
                bmin.y = t17_fmin(bmin.y, v.y);
                bmin.z = t17_fmin(bmin.z, v.z);
                bmin.w = t17_fmin(bmin.w, v.w);
                bmax.x = t17_fmax(bmax.x, v.x);
                bmax.y = t17_fmax(bmax.y, v.y);
                bmax.z = t17_fmax(bmax.z, v.z);
                bmax.w = t17_fmax(bmax.w, v.w);
            }
        } else {
            uint32_t p = m_ldp32(m, sim_data + 0x20u);
            for (int32_t i = 0; i < count; i++, p += 0x10u) {
                T17Vec4 v = m_ldv4(m, p);
                bmin.x = t17_fmin(bmin.x, v.x);
                bmin.y = t17_fmin(bmin.y, v.y);
                bmin.z = t17_fmin(bmin.z, v.z);
                bmin.w = t17_fmin(bmin.w, v.w);
                bmax.x = t17_fmax(bmax.x, v.x);
                bmax.y = t17_fmax(bmax.y, v.y);
                bmax.z = t17_fmax(bmax.z, v.z);
                bmax.w = t17_fmax(bmax.w, v.w);
            }
        }
    }
    m_stv4(m, sim_data + 0x60u, bmin);
    m_stv4(m, sim_data + 0x70u, bmax);

    if (__builtin_expect(ms != 0ull, 0)) {
        t17_monitor_end(c, ms, 0x0396dc87ull, 0x03084314ull);
    }
}

// Forward declarations for Bomb #4 helpers wired inside 0x0311eda0 and 0x03097330
void hle_game_0311f850(Cpu *c);
static void hle_game_0311f850_nb(Cpu *c, ClothNativeBuf *nb);
void hle_game_0305cf70(Cpu *c);
void hle_game_0305d5e0(Cpu *c);

void hle_game_0311eda0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t op       = (uint32_t)c->x[0];
    uint32_t ctx      = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    // Reserve guest stack frame matching 0x0311eda0 (0x210 bytes) for any guest sub-calls
    uint32_t frame    = (uint32_t)(saved_sp - 0x210ull);
    c->sp = (uint64_t)frame;

    uint32_t ms_key_ptr  = m_ldp32(m, 0x0432a848u);
    uint16_t ms_key      = m_ld16(m, ms_key_ptr);
    uint32_t mem_key_ptr = m_ldp32(m, 0x043276f8u);
    uint16_t mem_key     = m_ld16(m, mem_key_ptr);

    // 1. Monitor stream setup check (0x030966a0)
    uint64_t ms = t17_tls_get(c, ms_key, 0x0311ede8ull);
    uint32_t dbg_flag = 0u;
    {
        uint64_t ctx8 = m_ld64(m, ctx + 0x08u);
#ifndef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect(m_ld32(m, (uint32_t)ctx8 + 0x50u + 0x10u + 0x08u) != 0u, 0)) {
            c->x[0] = ctx8 + 0x50ull;
            c->x[1] = ms;
            c->x[2] = 1ull;
            t17_call(c, 0x030966a0ull, 0x0311edfcull);
            dbg_flag = (uint32_t)c->x[0];
        }
#else
        c->x[0] = ctx8 + 0x50ull;
        c->x[1] = ms;
        c->x[2] = 1ull;
        t17_call(c, 0x030966a0ull, 0x0311edfcull);
        dbg_flag = (uint32_t)c->x[0];
#endif
    }

    ms = t17_tls_get(c, ms_key, 0x0311ee08ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t17_monitor_begin(c, ms, 0x039d0012ull, 0x0311ee18ull);
    }

    uint32_t cloth_inst = m_ldp32(m, ctx + 0x10u);
    int32_t  sim_idx    = (int32_t)m_ld32(m, op + 0x48u);
    uint32_t sim_arr    = m_ldp32(m, cloth_inst + 0x40u);
    uint32_t sim_data   = m_ldp32(m, sim_arr + (uint32_t)(sim_idx << 3));

    // Full-rate 30 Hz dt: dt = ctx->deltaTime / simData->timeStepScale
    float dt = m_ldf32(m, ctx + 0x00u) / m_ldf32(m, sim_data + 0x144u);
    uint32_t setup_data = m_ldp32(m, sim_data + 0x18u);

    // 2. Optional world-space transfer (sim_data->bTransferMotion at +0x248)
    if (m_ld8(m, sim_data + 0x248u) != 0u) {
        // Inline 0x030840a0
        uint32_t tm_desc = m_ldp32(m, sim_data + 0x250u);
        if (tm_desc == 0u) tm_desc = setup_data + 0x10cu;
        int32_t  ts_idx  = (int32_t)m_ld32(m, tm_desc + 0x00u);
        int32_t  tf_idx  = (int32_t)m_ld32(m, tm_desc + 0x04u);
        uint32_t ts_arr  = m_ldp32(m, cloth_inst + 0x30u);
        uint32_t ts_obj  = m_ldp32(m, ts_arr + (uint32_t)(ts_idx << 3));
        uint32_t tf_base = m_ldp32(m, ts_obj + 0x18u);
        uint32_t bone_tf = tf_base + (uint32_t)(tf_idx << 6);

        uint32_t sp_f0 = frame + 0xf0u;
        uint32_t sp_c0 = frame + 0xc0u;
        uint32_t sp_90 = frame + 0x90u;
        // Prologue: sp -= 0xa0; x29 = sp + 0x90; sp -= 0x170 => x29 = frame + 0x200
        uint32_t sp_88 = frame + 0x200u - 0x88u; // x29 - 0x88 = frame + 0x178
        uint32_t sp_84 = frame + 0x200u - 0x84u; // x29 - 0x84 = frame + 0x17c
        uint32_t sp_d0 = frame + 0x200u - 0xd0u; // x29 - 0xd0 = frame + 0x130

        c->x[0] = (uint64_t)bone_tf;
        c->x[1] = (uint64_t)sp_f0;
        t17_call(c, 0x0301acc0ull, 0x0311ee6cull);

        ms = t17_tls_get(c, ms_key, 0x0311ee74ull);
        if (__builtin_expect(ms != 0ull, 0)) {
            t17_monitor_begin(c, ms, 0x0399124eull, 0x0311ee84ull);
        }

        c->x[0] = (uint64_t)sp_c0;
        c->x[1] = (uint64_t)bone_tf;
        t17_call(c, 0x0301b0c0ull, 0x0311ee90ull);

        uint32_t prev_tf = sim_data + 0x100u;
        c->x[0] = (uint64_t)sp_90;
        c->x[1] = (uint64_t)prev_tf;
        t17_call(c, 0x0301b140ull, 0x0311eea0ull);

        m_st64(m, sp_88, 0ull);
        v_set_f32_zero_hi(c, 0, dt);
        c->x[0] = (uint64_t)sim_data;
        c->x[1] = (uint64_t)sp_90;
        c->x[2] = (uint64_t)sp_c0;
        c->x[3] = (uint64_t)sp_84;
        c->x[4] = (uint64_t)sp_88;
        t17_call(c, 0x03093350ull, 0x0311eec0ull);

        float s1 = m_ldf32(m, sp_88);
        float s0 = m_ldf32(m, sp_84);
        if (s0 > 0.0f || s1 > 0.0f) {
            c->x[0] = (uint64_t)sp_90;
            c->x[1] = (uint64_t)sp_c0;
            c->x[2] = (uint64_t)sp_d0;
            t17_call(c, 0x03092f40ull, 0x0311eee4ull);

            c->x[0] = (uint64_t)sim_data;
            c->x[1] = (uint64_t)sp_d0;
            t17_call(c, 0x03094040ull, 0x0311eef0ull);

            c->x[0] = (uint64_t)sim_data;
            c->x[1] = (uint64_t)sp_d0;
            t17_call(c, 0x03093670ull, 0x0311eefcull);
        }

        c->x[0] = (uint64_t)prev_tf;
        c->x[1] = (uint64_t)sp_f0;
        t17_call(c, 0x02fcbf90ull, 0x0311ef08ull);

        ms = t17_tls_get(c, ms_key, 0x0311ef10ull);
        if (__builtin_expect(ms != 0ull, 0)) {
            t17_monitor_end(c, ms, 0x0396dc87ull, 0x0311ef20ull);
        }
    }

    // 3. Collider transform & velocity update (inlining 0x03084cf0 + 0x03085a30)
    uint32_t col_desc = m_ldp32(m, sim_data + 0x260u);
    if (col_desc == 0u) col_desc = setup_data + 0xa8u;
    int32_t col_ts_idx = (int32_t)m_ld32(m, col_desc + 0x00u);

    if (col_ts_idx >= 0) {
        ms = t17_tls_get(c, ms_key, 0x0311ef3cull);
        if (__builtin_expect(ms != 0ull, 0)) {
            t17_monitor_begin(c, ms, 0x0395f166ull, 0x0311ef4cull);
        }

        int32_t num_cols = (int32_t)m_ld32(m, sim_data + 0x170u);
        if (num_cols >= 1) {
            uint32_t ts_arr  = m_ldp32(m, cloth_inst + 0x30u);
            uint32_t ts_obj  = m_ldp32(m, ts_arr + (uint32_t)(col_ts_idx << 3));
            uint32_t idx_arr = m_ldp32(m, col_desc + 0x08u);
            uint32_t tf_base = m_ldp32(m, ts_obj + 0x18u);
            uint32_t off_arr = m_ldp32(m, col_desc + 0x18u);
            uint32_t col_arr = m_ldp32(m, sim_data + 0x168u);
            for (int32_t i = 0; i < num_cols; i++) {
                int32_t  bidx     = (int32_t)m_ld32(m, idx_arr + (uint32_t)(i << 2));
                uint32_t off_tf   = off_arr + (uint32_t)(i << 6);
                uint32_t bone_tf  = tf_base + (uint32_t)(bidx << 6);

                T17Vec4 __attribute__((aligned(16))) new_tf[4];
#ifdef __WIIU__
                t17_collider_mul_4x4_ps(m, off_tf, bone_tf, new_tf);
#else
                T17Vec4 o0 = m_ldv4(m, off_tf + 0x00u);
                T17Vec4 o1 = m_ldv4(m, off_tf + 0x10u);
                T17Vec4 o2 = m_ldv4(m, off_tf + 0x20u);
                T17Vec4 o3 = m_ldv4(m, off_tf + 0x30u);

                T17Vec4 b0 = m_ldv4(m, bone_tf + 0x00u);
                T17Vec4 b1 = m_ldv4(m, bone_tf + 0x10u);
                T17Vec4 b2 = m_ldv4(m, bone_tf + 0x20u);
                T17Vec4 b3 = m_ldv4(m, bone_tf + 0x30u);

                // Exact matrix mul order from 0x0311ef98..0x0311eff8
                new_tf[0] = v4_add(v4_add(v4_scale(b0, o0.x), v4_scale(b1, o0.y)), v4_scale(b2, o0.z));
                new_tf[1] = v4_add(v4_scale(b2, o1.z), v4_add(v4_scale(b0, o1.x), v4_scale(b1, o1.y)));
                new_tf[2] = v4_add(v4_scale(b2, o2.z), v4_add(v4_scale(b0, o2.x), v4_scale(b1, o2.y)));
                new_tf[3] = v4_add(v4_scale(b2, o3.z), v4_add(v4_scale(b1, o3.y), v4_add(b3, v4_scale(b0, o3.x))));
#endif
                uint32_t collider = m_ldp32(m, col_arr + (uint32_t)(i << 3));

                hk_update_collider_vel(c, m, collider, new_tf, dt);
            }
        }

        ms = t17_tls_get(c, ms_key, 0x0311f028ull);
        if (__builtin_expect(ms != 0ull, 0)) {
            t17_monitor_end(c, ms, 0x0396dc87ull, 0x0311f038ull);
        }
    }

    // 4. Lookup active config & subSteps
    uint32_t cfg_entry;
    {
        uint32_t arr1 = m_ldp32(m, cloth_inst + 0x88u);
        uint32_t key1 = m_ld32(m, cloth_inst + 0x134u);
        uint32_t p    = arr1;
        while (m_ld32(m, p) != key1) p += 0x10u;
        uint32_t mid  = m_ldp32(m, p + 0x08u);

        uint32_t arr2 = m_ldp32(m, mid + 0x20u);
        uint32_t key2 = m_ld32(m, op + 0x20u);
        p = arr2;
        while (m_ld32(m, p) != key2) p += 0x10u;
        cfg_entry = m_ldp32(m, p + 0x08u);
    }

    uint32_t configs_base = m_ldp32(m, op + 0x50u);
    int32_t  cfg_idx      = (int32_t)m_ld32(m, cfg_entry + 0x24u);
    uint32_t num_substeps = m_ld32(m, cfg_entry + 0x28u);
    if (num_substeps == 0u) {
        uint32_t op_ptr = m_ldp32(m, cfg_entry + 0x18u);
        uint32_t cfgs   = m_ldp32(m, op_ptr + 0x50u);
        num_substeps    = (uint32_t)m_ld8(m, cfgs + (uint32_t)(cfg_idx * 0x30) + 0x28u);
    }
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q5 + Wave Q8 Rank 2.3: Cloth Sub-Step LOD (lod >= 1 -> 1 substep strictly at exact 1/30s dt;
    // preserves 30 Hz fixed particles with zero detachment and zero Verlet dt^2 collapse).
    {
        uint32_t cloth_lod = acnh_perf_get_cloth_lod(rt_current_core(c));
        if (__builtin_expect(cloth_lod >= 1u && num_substeps > 1u && dt <= (1.0f / 30.0f + 1e-4f), 0)) {
            num_substeps = 1u;
        }
    }
#endif

    // 5. Build activeColliders array (simData+0x190)
    int32_t  num_per_inst = (int32_t)m_ld32(m, sim_data + 0x170u);
    int32_t  num_extra    = (int32_t)m_ld32(m, sim_data + 0x180u);
    uint32_t has_landscape = 0u;
    if (m_ld8(m, sim_data + 0x268u) != 0u) {
        uint32_t c1 = m_ldp32(m, sim_data + 0x1a0u);
        int ok = (c1 != 0u && m_ld32(m, c1 + 0x20u) != 0u);
        if (!ok) {
            uint32_t c2 = m_ldp32(m, sim_data + 0x1a8u);
            ok = (c2 != 0u && m_ld32(m, c2 + 0x20u) != 0u);
        }
        if (ok) {
            uint32_t sd = m_ldp32(m, sim_data + 0x18u);
            if (m_ld32(m, sd + 0x158u) != 0u) {
                has_landscape = (m_ld64(m, sim_data + 0x198u) != 0ull) ? 1u : 0u;
            }
        }
    }

    int32_t base_cols  = num_extra + num_per_inst;
    int32_t total_cols = base_cols + (int32_t)has_landscape;
    int32_t cap_cols   = (int32_t)m_ld32(m, sim_data + 0x18cu);

    if (cap_cols < total_cols) {
        uint64_t old_buf = m_ld64(m, sim_data + 0x190u);
        uint64_t router  = t17_tls_get(c, mem_key, 0x0311f140ull);
        if (router == 0ull) router = m_ld64(m, m_ldp32(m, 0x04329f00u));
        c->x[0] = m_ld64(m, (uint32_t)router + 0x58u);
        c->x[1] = old_buf;
        t17_call(c, 0x02f83830ull, 0x0311f160ull);

        router = t17_tls_get(c, mem_key, 0x0311f168ull);
        if (router == 0ull) router = m_ld64(m, m_ldp32(m, 0x04329f00u));
        c->x[0] = m_ld64(m, (uint32_t)router + 0x58u);
        c->x[1] = (uint64_t)((uint32_t)total_cols * 0xa0u);
        t17_call(c, 0x02f837d0ull, 0x0311f184ull);

        m_st64(m, sim_data + 0x190u, c->x[0]);
        m_st32(m, sim_data + 0x18cu, (uint32_t)total_cols);
    }
    m_st32(m, sim_data + 0x188u, (uint32_t)total_cols);

    uint32_t cfg_struct = configs_base + (uint32_t)(cfg_idx * 0x30);
    if (base_cols >= 1) {
        uint32_t dst_base = m_ldp32(m, sim_data + 0x190u);
        uint32_t col_arr  = m_ldp32(m, sim_data + 0x168u);
        uint32_t ext_arr  = m_ldp32(m, sim_data + 0x178u);
        uint32_t en_arr   = m_ldp32(m, cfg_struct + 0x18u);
        uint8_t  all_en   = m_ld8(m, cfg_struct + 0x2au);
        for (int32_t i = 0; i < base_cols; i++) {
            uint32_t dst = dst_base + (uint32_t)(i * 0xa0);
            if (i < num_per_inst) {
                uint32_t src = m_ldp32(m, col_arr + (uint32_t)(i << 3));
                memcpy(m + dst, m + src, 0xa0u);
                if (m_ld8(m, dst + 0x9fu) != 0u && all_en == 0u) {
                    m_st8(m, dst + 0x9fu, m_ld8(m, en_arr + (uint32_t)i));
                }
            } else {
                uint32_t src = m_ldp32(m, ext_arr + (uint32_t)((i - num_per_inst) << 3));
                memcpy(m + dst, m + src, 0xa0u);
            }
        }
    }
    if (has_landscape != 0u) {
        uint32_t dst_base = m_ldp32(m, sim_data + 0x190u);
        uint32_t src      = m_ldp32(m, sim_data + 0x198u);
        memcpy(m + dst_base + (uint32_t)(base_cols * 0xa0), m + src, 0xa0u);
    }

    // 6. LIFO temp allocation for fixed particles (32 bytes each, rounded up to 128 bytes)
    uint32_t pos_base  = m_ldp32(m, sim_data + 0x20u);
    uint32_t prev_base = m_ldp32(m, sim_data + 0x30u);
    int32_t  num_fixed = (int32_t)m_ld32(m, setup_data + 0x58u);
    uint64_t lifo_size = (uint64_t)(int64_t)(int32_t)((((uint32_t)num_fixed << 5) + 0x7fu) & ~0x7fu);

    uint64_t lifo_buf;
    {
        uint64_t router = t17_tls_get(c, mem_key, 0x0311f298ull);
        if (router == 0ull) router = m_ld64(m, m_ldp32(m, 0x04329f00u));
        uint32_t r32 = (uint32_t)router;
        uint64_t max_sz = m_ld64(m, r32 + 0x10u);
        uint64_t cur    = m_ld64(m, r32 + 0x18u);
        uint64_t end    = m_ld64(m, r32 + 0x20u);
        if (max_sz >= lifo_size && end >= cur + lifo_size) {
            lifo_buf = cur;
            m_st64(m, r32 + 0x18u, cur + lifo_size);
        } else {
            c->x[0] = router;
            c->x[1] = lifo_size;
            t17_call(c, 0x02f84270ull, 0x0311f2ecull);
            lifo_buf = c->x[0];
        }
    }

    // Snapshot fixed particles (prev, cur) into lifo_buf
    num_fixed = (int32_t)m_ld32(m, setup_data + 0x58u);
    if (num_fixed >= 1) {
        uint32_t fixed_arr = m_ldp32(m, setup_data + 0x50u);
        uint32_t dst       = (uint32_t)lifo_buf;
        for (int32_t i = 0; i < num_fixed; i++, dst += 0x20u) {
            uint32_t poff = (uint32_t)m_ld16(m, fixed_arr + (uint32_t)(i << 1)) << 4;
            memcpy(m + dst,         m + prev_base + poff, 16u);
            memcpy(m + dst + 0x10u, m + pos_base  + poff, 16u);
        }
    }

    // 7. Sub-step simulation loop (with 16-byte aligned pos/prev/pdata native-endian stack buffer)
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(CLOTH_CHAIN_TEST)
    ClothNativeBuf nb;
    ClothNativeBuf *nb_ptr = NULL;
    if (num_substeps != 0u) {
        uint32_t nb_n_sim   = m_ld32(m, sim_data + 0x28u);
        uint32_t nb_n_setup = m_ld32(m, setup_data + 0x48u);
        uint32_t pdata_base = m_ldp32(m, setup_data + 0x40u);
        uint32_t nb_bytes   = nb_n_sim << 4;
        if (nb_n_sim >= 1u && nb_n_sim <= CLOTH_NBUF_MAX &&
            nb_n_setup == nb_n_sim &&
            pos_base != 0u && prev_base != 0u && pdata_base != 0u &&
            (pos_base + nb_bytes <= prev_base || prev_base + nb_bytes <= pos_base) &&
            (pos_base + nb_bytes <= pdata_base || pdata_base + nb_bytes <= pos_base) &&
            (prev_base + nb_bytes <= pdata_base || pdata_base + nb_bytes <= prev_base)) {
            cloth_nbuf_load_all(m, &nb, sim_data, setup_data,
                                pos_base, prev_base, pdata_base, nb_n_sim);
            nb_ptr = &nb;
        }
    }
#else
    ClothNativeBuf *nb_ptr = NULL;
#endif

    if (num_substeps != 0u) {
        float sub_dt      = dt / (float)num_substeps;
        float half_sub_dt = sub_dt * 0.5f;
        const float c_k0  = t17_u32_to_f32(0x3ecf817au); //  0.40528470277786255f
        const float c_k1  = t17_u32_to_f32(0xbf52acb8u); // -0.8229479789733887f
        const float c_k2  = t17_u32_to_f32(0xbe05a965u); // -0.1305290013551712f
        const float c_k3  = t17_u32_to_f32(0xbd35e52au); // -0.04440800100564957f

        for (uint32_t step = 0u; step < num_substeps; step++) {
            ms = t17_tls_get(c, ms_key, 0x0311f3dcull);
            if (__builtin_expect(ms != 0ull, 0)) {
                t17_monitor_begin(c, ms, 0x039697f5ull, 0x0311f3ecull);
            }

            // Integrate all active colliders forward by sub_dt
            if (total_cols >= 1) {
                uint32_t act_cols_base = m_ldp32(m, sim_data + 0x190u);
                for (int32_t ci = 0; ci < total_cols; ci++) {
                    uint32_t col_base = act_cols_base + (uint32_t)(ci * 0xa0);
                    T17Vec4 lvel = m_ldv4(m, col_base + 0x60u);
                    T17Vec4 cpos = m_ldv4(m, col_base + 0x50u);
                    m_stv4(m, col_base + 0x50u, v4_add(cpos, v4_scale(lvel, sub_dt)));

                    uint32_t u_ax = m_ld32(m, col_base + 0x70u);
                    uint32_t u_ay = m_ld32(m, col_base + 0x74u);
                    uint32_t u_az = m_ld32(m, col_base + 0x78u);
                    if (__builtin_expect((u_ax | u_ay | u_az) == 0u, 1)) {
                        // Exact 0-ULP skip when angVel == (+0,+0,+0) and rotation is exact identity!
                        uint32_t id_diff =
                            (m_ld32(m, col_base + 0x20u) ^ 0x3f800000u) | m_ld32(m, col_base + 0x24u) |
                            m_ld32(m, col_base + 0x28u) | m_ld32(m, col_base + 0x2cu) |
                            m_ld32(m, col_base + 0x30u) | (m_ld32(m, col_base + 0x34u) ^ 0x3f800000u) |
                            m_ld32(m, col_base + 0x38u) | m_ld32(m, col_base + 0x3cu) |
                            m_ld32(m, col_base + 0x40u) | m_ld32(m, col_base + 0x44u) |
                            (m_ld32(m, col_base + 0x48u) ^ 0x3f800000u) | m_ld32(m, col_base + 0x4cu);
                        if (id_diff != 0u) {
                            T17Vec4 q = hk_mat33_mem_to_quat(c, m, col_base + 0x20u);
                            T17Vec4 dq = { 0.0f, 0.0f, 0.0f, 1.0f };
                            T17Vec4 cr = v4_cross_hk(dq, q);
                            T17Vec4 qn = v4_add(v4_scale(dq, q.w), v4_add(q, cr));
                            qn.w       = q.w - v4_dot3(q, dq);
                            float inv_q = t17_arm_rsqrt2_raw(v4_dot4(qn, qn));
                            qn = v4_scale(qn, inv_q);
                            hk_quat_to_mat33_mem(m, col_base + 0x20u, qn);
                        }
                    } else {
                        T17Vec4 q = hk_mat33_mem_to_quat(c, m, col_base + 0x20u);
                        T17Vec4 avel = {
                            t17_u32_to_f32(u_ax), t17_u32_to_f32(u_ay),
                            t17_u32_to_f32(u_az), m_ldf32(m, col_base + 0x7cu)
                        };
                        T17Vec4 hv   = v4_scale(avel, half_sub_dt);
                        float   hdot = v4_dot3(hv, hv);
                        float   u    = c_k0 * hdot;
                        float   u2   = u * u;
                        float   w    = ((u * c_k1 + 1.0f) + u2 * c_k2) + (u * c_k3) * u2;
                        T17Vec4 dq   = { hv.x, hv.y, hv.z, w };

                        // Exact dq * q order from 0x0311f488..0x0311f4e4:
                        //   v0 = (q.y*dq.x - q.x*dq.y, ...) -> v3 = cross(dq, q)
                        //   xyz = dq * q.w + (q * dq.w + cross(dq, q))
                        //   w   = dq.w * q.w - dot3(q, dq)
                        T17Vec4 cr = v4_cross_hk(dq, q);
                        T17Vec4 qn = v4_add(v4_scale(dq, q.w), v4_add(v4_scale(q, dq.w), cr));
                        qn.w       = (q.w * dq.w) - v4_dot3(q, dq);

                        float inv_q = t17_arm_rsqrt2_raw(v4_dot4(qn, qn));
                        qn = v4_scale(qn, inv_q);
                        hk_quat_to_mat33_mem(m, col_base + 0x20u, qn);
                    }
                }
            }

            ms = t17_tls_get(c, ms_key, 0x0311f544ull);
            if (__builtin_expect(ms != 0ull, 0)) {
                t17_monitor_end(c, ms, 0x0396dc87ull, 0x0311f554ull);
            }

            // Landscape collision prep: 0x0311eb80 (fast-out when *(u8*)(sim_data+0x268)==0)
            if (m_ld8(m, sim_data + 0x268u) != 0u) {
                if (nb_ptr != NULL) {
                    cloth_nbuf_flush(m, nb_ptr);
                    nb_ptr->valid = 0u;
                }
                c->x[0] = (uint64_t)op;
                c->x[1] = (uint64_t)ctx;
                c->x[2] = (uint64_t)sim_data;
                c->x[3] = (uint64_t)(sim_data + 0x280u);
                t17_call(c, 0x0311eb80ull, 0x0311f570ull);
            }

            // Inline 0x030840e0(sim_data, *(u64*)(sim_data+0x280))
            if (m_ld8(m, sim_data + 0x268u) != 0u) {
                uint32_t c1 = m_ldp32(m, sim_data + 0x1a0u);
                int ok = (c1 != 0u && m_ld32(m, c1 + 0x20u) != 0u);
                if (!ok) {
                    uint32_t c2 = m_ldp32(m, sim_data + 0x1a8u);
                    ok = (c2 != 0u && m_ld32(m, c2 + 0x20u) != 0u);
                }
                if (ok && m_ld32(m, m_ldp32(m, sim_data + 0x18u) + 0x158u) != 0u) {
                    uint32_t lc = m_ldp32(m, sim_data + 0x198u);
                    if (lc != 0u) {
                        uint32_t sh = m_ldp32(m, lc + 0x88u);
                        m_st64(m, sh + 0x20u, m_ld64(m, sim_data + 0x280u));
                    }
                }
            }

            // Interpolate fixed particles for (step + 1) / num_substeps
            uint32_t next_step = step + 1u;
            int32_t  nf        = (int32_t)m_ld32(m, setup_data + 0x58u);
            if (nf >= 1) {
                float t1 = (float)next_step / (float)num_substeps;
                float t0 = 1.0f - t1;
                uint32_t src = (uint32_t)lifo_buf;
                uint32_t fixed_arr = m_ldp32(m, setup_data + 0x50u);
                if (nb_ptr != NULL) {
                    cloth_nbuf_ensure_valid(m, nb_ptr);
                    uint32_t n_nb = nb_ptr->num_parts;
                    for (int32_t i = 0; i < nf; i++, src += 0x20u) {
                        T17Vec4 __attribute__((aligned(16))) p_lerp;
#ifdef __WIIU__
                        t17_lerp_v4_le_ps(m, src, t0, t1, &p_lerp);
#else
                        T17Vec4 p_prev = m_ldv4(m, src);
                        T17Vec4 p_cur  = m_ldv4(m, src + 0x10u);
                        p_lerp = v4_add(v4_scale(p_prev, t0), v4_scale(p_cur, t1));
#endif
                        uint32_t pid   = (uint32_t)m_ld16(m, fixed_arr + (uint32_t)(i << 1));
                        if (__builtin_expect(pid < n_nb, 1)) {
                            nb_ptr->prev[pid] = p_lerp;
                            nb_ptr->pos[pid]  = p_lerp;
                            nb_ptr->prev_dirty = 1u;
                            nb_ptr->pos_dirty  = 1u;
                        } else {
                            uint32_t poff = pid << 4;
                            m_stv4(m, prev_base + poff, p_lerp);
                            m_stv4(m, pos_base  + poff, p_lerp);
                        }
                    }
                } else {
                    for (int32_t i = 0; i < nf; i++, src += 0x20u) {
                        T17Vec4 __attribute__((aligned(16))) p_lerp;
#ifdef __WIIU__
                        t17_lerp_v4_le_ps(m, src, t0, t1, &p_lerp);
#else
                        T17Vec4 p_prev = m_ldv4(m, src);
                        T17Vec4 p_cur  = m_ldv4(m, src + 0x10u);
                        p_lerp = v4_add(v4_scale(p_prev, t0), v4_scale(p_cur, t1));
#endif
                        uint32_t poff  = (uint32_t)m_ld16(m, fixed_arr + (uint32_t)(i << 1)) << 4;
                        m_stv4(m, prev_base + poff, p_lerp);
                        m_stv4(m, pos_base  + poff, p_lerp);
                    }
                }
            }

            // Integrate particles: 0x031877e0(op, sim_data, sub_dt)
            m_st32(m, sim_data + 0x238u, 0u);
            c->x[0] = (uint64_t)op;
            c->x[1] = (uint64_t)sim_data;
            v_set_f32_zero_hi(c, 0, sub_dt);
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(CLOTH_CHAIN_TEST)
            hle_game_031877e0_nb(c, nb_ptr);
#else
            t17_call(c, 0x031877e0ull, 0x0311f5f4ull);
#endif

            // Solve constraints + collisions: 0x03124910 (if *(i32*)(cfg_struct+0x10) > 0) else 0x03124620
            int32_t mode = (int32_t)m_ld32(m, cfg_struct + 0x10u);
            c->x[0] = (uint64_t)op;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)sim_data;
            c->x[3] = (uint64_t)step;
            v_set_f32_zero_hi(c, 0, sub_dt);
            if (mode > 0) {
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(CLOTH_CHAIN_TEST)
                hle_game_03124910_nb(c, nb_ptr);
#else
                t17_call(c, 0x03124910ull, 0x0311f618ull);
#endif
            } else {
                if (nb_ptr != NULL) {
                    cloth_nbuf_flush(m, nb_ptr);
                    nb_ptr->valid = 0u;
                }
                t17_call(c, 0x03124620ull, 0x0311f638ull);
            }
        }
    }

    // 8. AABB update (computed directly from native stack buffer before final flush!)
    if (m_ld8(m, sim_data + 0xa0u) != 0u) {
        cloth_nbuf_flush(m, nb_ptr);
        c->x[0] = (uint64_t)sim_data;
        t17_call(c, 0x03084330ull, 0x0311f658ull);
    } else {
        hk_compute_sim_aabb(c, m, sim_data, ms_key, nb_ptr);
        cloth_nbuf_flush(m, nb_ptr);
        float big = t17_u32_to_f32(0x7f7fffeeu);
        T17Vec4 vpos = { big, big, big, big };
        T17Vec4 vneg = { -big, -big, -big, -big };
        m_stv4(m, sim_data + 0x80u, vpos);
        m_stv4(m, sim_data + 0x90u, vneg);
        m_stv4(m, sim_data + 0xb0u, vpos);
        m_stv4(m, sim_data + 0xc0u, vneg);
    }

    // 9. Copy updated collider transforms back from activeColliders -> colliders
    if ((int32_t)m_ld32(m, col_desc + 0x00u) >= 0) {
        int32_t num_cols = (int32_t)m_ld32(m, sim_data + 0x170u);
        if (num_cols >= 1) {
            uint32_t col_arr = m_ldp32(m, sim_data + 0x168u);
            uint32_t act_arr = m_ldp32(m, sim_data + 0x190u);
            for (int32_t i = 0; i < num_cols; i++) {
                uint32_t dst_col = m_ldp32(m, col_arr + (uint32_t)(i << 3));
                uint32_t src_col = act_arr + (uint32_t)(i * 0xa0);
                memcpy(m + dst_col + 0x20u, m + src_col + 0x20u, 0x40u);
            }
        }
    }

    // 10. Optional monitor debug AABB dump
    if ((dbg_flag & 1u) != 0u) {
        ms = t17_tls_get(c, ms_key, 0x0311f7ecull);
        uint32_t sp_f0 = frame + 0xf0u;
        m_st64(m, sp_f0, 0ull);
        if (ms != 0ull) {
            c->x[0] = ms;
            c->x[1] = 0x0395f146ull;
            c->x[2] = (uint64_t)sp_f0;
            c->x[3] = m_ld64(m, 0x04328fa8u);
            c->x[4] = 0x18ull;
            c->x[5] = 4ull;
            t17_call(c, 0x02fb80c0ull, 0x0311f814ull);
            uint64_t out_ptr = m_ld64(m, sp_f0);
            if (out_ptr != 0ull) {
                uint32_t o32 = (uint32_t)out_ptr;
                memcpy(m + o32,         m + sim_data + 0x60u, 12u);
                memcpy(m + o32 + 0x0cu, m + sim_data + 0x70u, 12u);
            }
        }
    }

    ms = t17_tls_get(c, ms_key, 0x0311f6f4ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t17_monitor_end(c, ms, 0x0396dc87ull, 0x0311f704ull);
    }

    // 11. Optional vertex normal recomputation (0x0311f850) — reuses native nb_ptr->pos & dead nb_ptr->prev!
    if (m_ld8(m, m_ldp32(m, sim_data + 0x18u) + 0x60u) != 0u) {
        c->x[1] = (uint64_t)sim_data;
#ifndef GAME_HOT_HLE_STANDALONE
        hle_game_0311f850_nb(c, nb_ptr);
#else
        t17_call(c, 0x0311f850ull, 0x0311f718ull);
#endif
    }

    // 12. Optional debug/stats callback (0x031201d0, with fast-out for empty listener list)
    if (m_ld64(m, ctx + 0x08u) != 0ull) {
        ms = t17_tls_get(c, ms_key, 0x0311f728ull);
        if (__builtin_expect(ms != 0ull, 0)) {
            t17_monitor_begin(c, ms, 0x039c5ef1ull, 0x0311f738ull);
        }
        uint32_t list_va = cloth_inst + 0xb8u;
        if (__builtin_expect((m_ld64(m, list_va) & ~3ull) == 0ull, 1)) {
            m_st64(m, list_va, 0ull);
        } else {
            v_set_f32_zero_hi(c, 0, dt);
            c->x[0] = (uint64_t)list_va;
            c->x[1] = (uint64_t)sim_data;
            t17_call(c, 0x031201d0ull, 0x0311f74cull);
        }
        ms = t17_tls_get(c, ms_key, 0x0311f754ull);
        if (__builtin_expect(ms != 0ull, 0)) {
            t17_monitor_end(c, ms, 0x0396dc87ull, 0x0311f764ull);
        }
    }

    // 13. LIFO temp free
    {
        uint64_t router = t17_tls_get(c, mem_key, 0x0311f76cull);
        if (router == 0ull) router = m_ld64(m, m_ldp32(m, 0x04329f00u));
        uint32_t r32    = (uint32_t)router;
        uint64_t max_sz = m_ld64(m, r32 + 0x10u);
        uint64_t cur    = m_ld64(m, r32 + 0x18u);
        if (max_sz >= lifo_size && cur == lifo_buf + lifo_size && m_ld64(m, r32 + 0x28u) != lifo_buf) {
            m_st64(m, r32 + 0x18u, lifo_buf);
        } else {
            c->x[0] = router;
            c->x[1] = lifo_buf;
            c->x[2] = lifo_size;
            t17_call(c, 0x02f846e0ull, 0x0311f79cull);
        }
    }

    c->sp   = saved_sp;
    c->x[0] = 0ull;
}

// ============================================================================
// 5. 0x03097330: hclWorld::step (260 insns)
//    Eliminates 14x TLS 0x02f86e40, 9x monitor calls, and 2x empty listener calls.
// ============================================================================

// ============================================================================
// 5a. Vtable [+0x28] 9-insn operator entry-point wrappers (Wave F Bug #1):
//     - 0x0318a350: hclSimpleMeshBoneDeformOperator::operate -> 0x0318a380
//     - 0x030a3da0: hclBoneSpaceSkinPOperator::operate       -> 0x030a3dd0
//     - 0x030b20f0: hclObjectSpaceSkinPOperator::operate     -> 0x030b2120
// ============================================================================

void hle_game_0318a350(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t op   = (uint32_t)c->x[0];
    uint32_t ctx  = (uint32_t)c->x[1];
    uint32_t inst = m_ldp32(m, ctx + 0x10u);
    uint32_t bufs = m_ldp32(m, inst + 0x20u);
    uint32_t xfs  = m_ldp32(m, inst + 0x30u);
    int32_t  i0   = (int32_t)m_ld32(m, op + 0x48u);
    int32_t  i1   = (int32_t)m_ld32(m, op + 0x4cu);
    uint32_t b0   = m_ldp32(m, bufs + ((uint32_t)i0 << 3));
    int32_t  bidx = (int32_t)m_ld32(m, b0 + 0x110u);
    c->x[1] = m_ld64(m, bufs + ((uint32_t)bidx << 3));
    c->x[2] = m_ld64(m, xfs  + ((uint32_t)i1 << 3));
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_0318a380(c);
#else
    t17_call(c, 0x0318a380ull, c->x[30]);
#endif
}

void hle_game_030a3da0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t op   = (uint32_t)c->x[0];
    uint32_t ctx  = (uint32_t)c->x[1];
    uint32_t inst = m_ldp32(m, ctx + 0x10u);
    uint32_t bufs = m_ldp32(m, inst + 0x20u);
    uint32_t xfs  = m_ldp32(m, inst + 0x30u);
    int32_t  i0   = (int32_t)m_ld32(m, op + 0x58u);
    int32_t  i1   = (int32_t)m_ld32(m, op + 0x5cu);
    uint32_t b0   = m_ldp32(m, bufs + ((uint32_t)i0 << 3));
    int32_t  bidx = (int32_t)m_ld32(m, b0 + 0x110u);
    c->x[2] = m_ld64(m, bufs + ((uint32_t)bidx << 3));
    c->x[1] = m_ld64(m, xfs  + ((uint32_t)i1 << 3));
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_030a3dd0(c);
#else
    t17_call(c, 0x030a3dd0ull, c->x[30]);
#endif
}

void hle_game_030b20f0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t op   = (uint32_t)c->x[0];
    uint32_t ctx  = (uint32_t)c->x[1];
    uint32_t inst = m_ldp32(m, ctx + 0x10u);
    uint32_t bufs = m_ldp32(m, inst + 0x20u);
    uint32_t xfs  = m_ldp32(m, inst + 0x30u);
    int32_t  i0   = (int32_t)m_ld32(m, op + 0x68u);
    int32_t  i1   = (int32_t)m_ld32(m, op + 0x6cu);
    uint32_t b0   = m_ldp32(m, bufs + ((uint32_t)i0 << 3));
    int32_t  bidx = (int32_t)m_ld32(m, b0 + 0x110u);
    c->x[2] = m_ld64(m, bufs + ((uint32_t)bidx << 3));
    c->x[1] = m_ld64(m, xfs  + ((uint32_t)i1 << 3));
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_030b2120(c);
#else
    t17_call(c, 0x030b2120ull, c->x[30]);
#endif
}

// Direct-C dispatch for hot Havok cloth operators from hclWorld::step (zero rt_dispatch!)
ACNH_ALWAYS_INLINE void t17_call_cloth_op(Cpu *c, uint64_t fn, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (fn == 0x0311ed90ull || fn == 0x0311eda0ull) {
        hle_game_0311eda0(c);
        return;
    }
    if (fn == 0x0318a350ull) {
        hle_game_0318a350(c);
        return;
    }
    if (fn == 0x0318a370ull || fn == 0x0318a380ull) {
        hle_game_0318a380(c);
        return;
    }
    if (fn == 0x030a3da0ull) {
        hle_game_030a3da0(c);
        return;
    }
    if (fn == 0x030a3dc0ull || fn == 0x030a3dd0ull) {
        hle_game_030a3dd0(c);
        return;
    }
    if (fn == 0x030b20f0ull) {
        hle_game_030b20f0(c);
        return;
    }
    if (fn == 0x030b2110ull || fn == 0x030b2120ull) {
        hle_game_030b2120(c);
        return;
    }
    if (fn == 0x0311cc80ull) {
        hle_game_0311cc80(c);
        return;
    }
#endif
    t17_call(c, fn, ret_lr);
}

ACNH_ALWAYS_INLINE void t17_lock_mutex(Cpu *c, uint32_t mtx_va, uint64_t ret_lr) {
    c->x[0] = (uint64_t)mtx_va;
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    hle_nn_os_lock_mutex(c);
#else
    t17_call(c, 0x0320e990ull, ret_lr);
#endif
}

ACNH_ALWAYS_INLINE void t17_unlock_mutex(Cpu *c, uint32_t mtx_va, uint64_t ret_lr) {
    c->x[0] = (uint64_t)mtx_va;
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    hle_nn_os_unlock_mutex(c);
#else
    t17_call(c, 0x0320e9d0ull, ret_lr);
#endif
}

static void t17_hcl_step_one_instance(Cpu *c,
                                      uint32_t world,
                                      uint32_t inst,
                                      float dt,
                                      uint32_t dbg_flag,
                                      uint16_t ms_key,
                                      uint32_t frame) {
    uint8_t *m      = c->mem;
    uint32_t mtx_va = world + 0x100u;
    uint32_t ctx_va = frame + 0x48u;

    if (m_ld8(m, inst + 0x130u) == 0u) {
        return;
    }
    uint32_t cloth_data = m_ldp32(m, inst + 0x18u);
    int32_t  state_idx  = (int32_t)m_ld32(m, inst + 0x134u);
    uint32_t states_arr = m_ldp32(m, cloth_data + 0x60u);
    uint32_t state      = m_ldp32(m, states_arr + ((uint32_t)state_idx << 3));
    if (m_ld32(m, state + 0x28u) == 0u) {
        return;
    }

    // Populate step context on guest stack at frame+0x48
    m_st32(m, frame + 0x6cu, 0u);
    m_stf32(m, frame + 0x48u, dt);
    m_st64(m, frame + 0x50u, (uint64_t)world);
    m_st64(m, frame + 0x58u, (uint64_t)inst);

    // Acquire scratch buffer slot under mutex world+0x100 (direct native C mutex HLE!)
    t17_lock_mutex(c, mtx_va, 0x030974b4ull);

    int32_t nslots = (int32_t)m_ld32(m, world + 0xe8u);
    int32_t found  = -1;
    if (nslots >= 1) {
        uint32_t used_arr = m_ldp32(m, world + 0xf0u);
        for (int32_t s = 0; s < nslots; s++) {
            if (m_ld8(m, used_arr + (uint32_t)s) == 0u) {
                m_st8(m, used_arr + (uint32_t)s, 1u);
                found = s;
                break;
            }
        }
    }

    uint64_t scratch = 0ull;
    if (found >= 0) {
        t17_unlock_mutex(c, mtx_va, 0x030974fcull);
        uint32_t buf_arr = m_ldp32(m, world + 0xe0u);
        scratch = m_ld64(m, buf_arr + ((uint32_t)found << 3));
    } else {
        t17_unlock_mutex(c, mtx_va, 0x030974e4ull);
    }
    m_st64(m, frame + 0x60u, scratch);
    m_st8(m, frame + 0x68u, m_ld8(m, world + 0x120u));

    // Lookup optional per-state execution override
    uint32_t override_exec = 0u;
    int32_t  num_ov        = (int32_t)m_ld32(m, inst + 0x90u);
    if (num_ov >= 1) {
        uint32_t ov_arr = m_ldp32(m, inst + 0x88u);
        for (int32_t j = 0; j < num_ov; j++) {
            if ((int32_t)m_ld32(m, ov_arr + ((uint32_t)j << 4)) == state_idx) {
                uint32_t ov_ptr = m_ldp32(m, ov_arr + ((uint32_t)j << 4) + 0x08u);
                if (ov_ptr != 0u) {
                    override_exec = m_ldp32(m, ov_ptr + 0x18u);
                }
                break;
            }
        }
    }

    // Optional monitor instance name push (0x02fb7e40)
    uint64_t ms = t17_tls_get(c, ms_key, (override_exec != 0u) ? 0x03097560ull : 0x030975a0ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        uint32_t ms32 = (uint32_t)ms;
        if (m_ld64(m, ms32 + 0x08u) < m_ld64(m, ms32 + 0x18u)) {
            uint32_t cd_cur = m_ldp32(m, inst + 0x18u);
            uint64_t cname  = m_ld64(m, cd_cur + 0x18u) & ~1ull;
            c->x[0] = ms;
            c->x[1] = cname;
            c->x[2] = 0x0394f8a5ull;
            t17_call(c, 0x02fb7e40ull, 0x0309758cull);
        }
    }

    // Pre-operator pass: 0x0305cf70(inst, ctx_va)
    c->x[0] = (uint64_t)inst;
    c->x[1] = (uint64_t)ctx_va;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_0305cf70(c);
#else
    t17_call(c, 0x0305cf70ull, 0x030975b0ull);
#endif

    ms = t17_tls_get(c, ms_key, 0x030975bcull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t17_monitor_begin(c, ms, 0x03929353ull, 0x030975ccull);
    }

    // Execute state operators
    int32_t num_ops = (int32_t)m_ld32(m, state + 0x28u);
    if (num_ops >= 1) {
        if (override_exec != 0u) {
            for (int32_t oi = 0; oi < num_ops; oi++) {
                uint32_t rep_arr = m_ldp32(m, override_exec + 0x18u);
                int32_t  rep     = (int32_t)m_ld32(m, rep_arr + ((uint32_t)oi << 2));
                if (rep >= 1) {
                    uint32_t op_idx_arr = m_ldp32(m, state + 0x20u);
                    int32_t  op_idx     = (int32_t)m_ld32(m, op_idx_arr + ((uint32_t)oi << 2));
                    uint32_t ops_arr    = m_ldp32(m, cloth_data + 0x50u);
                    uint32_t op_obj     = m_ldp32(m, ops_arr + ((uint32_t)op_idx << 3));
                    for (int32_t r = 0; r < rep; r++) {
                        uint32_t vtbl = m_ldp32(m, op_obj);
                        uint64_t fn   = m_ld64(m, vtbl + 0x28u);
                        c->x[0] = (uint64_t)op_obj;
                        c->x[1] = (uint64_t)ctx_va;
                        t17_call_cloth_op(c, fn, 0x03097618ull);
                    }
                    num_ops = (int32_t)m_ld32(m, state + 0x28u);
                }
            }
        } else {
            for (int32_t oi = 0; oi < num_ops; oi++) {
                uint32_t op_idx_arr = m_ldp32(m, state + 0x20u);
                int32_t  op_idx     = (int32_t)m_ld32(m, op_idx_arr + ((uint32_t)oi << 2));
                uint32_t ops_arr    = m_ldp32(m, cloth_data + 0x50u);
                uint32_t op_obj     = m_ldp32(m, ops_arr + ((uint32_t)op_idx << 3));
                uint32_t vtbl       = m_ldp32(m, op_obj);
                uint64_t fn         = m_ld64(m, vtbl + 0x28u);
                c->x[0] = (uint64_t)op_obj;
                c->x[1] = (uint64_t)ctx_va;
                t17_call_cloth_op(c, fn, 0x03097654ull);
                num_ops = (int32_t)m_ld32(m, state + 0x28u);
            }
        }
    }

    // Optional debug AABB dump
    if ((dbg_flag & 1u) != 0u) {
        c->x[0] = (uint64_t)inst;
        c->x[1] = (uint64_t)(frame + 0x20u);
        t17_call(c, 0x03093c50ull, 0x03097410ull);

        ms = t17_tls_get(c, ms_key, 0x03097418ull);
        uint32_t sp_out = frame + 0x78u; // x29 - 0x58 (x29 = frame + 0xd0)
        m_st64(m, sp_out, 0ull);
        if (ms != 0ull) {
            c->x[0] = ms;
            c->x[1] = 0x0395f146ull;
            c->x[2] = (uint64_t)sp_out;
            c->x[3] = m_ld64(m, 0x04328fa8u);
            c->x[4] = 0x18ull;
            c->x[5] = 4ull;
            t17_call(c, 0x02fb80c0ull, 0x03097440ull);
            uint64_t out_ptr = m_ld64(m, sp_out);
            if (out_ptr != 0ull) {
                uint32_t o32 = (uint32_t)out_ptr;
                memcpy(m + o32,         m + frame + 0x20u, 12u);
                memcpy(m + o32 + 0x0cu, m + frame + 0x30u, 12u);
            }
        }
    }

    ms = t17_tls_get(c, ms_key, 0x03097680ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t17_monitor_end(c, ms, 0x0396dc87ull, 0x03097690ull);
    }

    // Post-operator pass: 0x0305d5e0(inst, ctx_va)
    c->x[0] = (uint64_t)inst;
    c->x[1] = (uint64_t)ctx_va;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_0305d5e0(c);
#else
    t17_call(c, 0x0305d5e0ull, 0x0309769cull);
#endif

    ms = t17_tls_get(c, ms_key, 0x030976a4ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t17_monitor_end(c, ms, 0x0396dc87ull, 0x030976b4ull);
    }
}

#ifndef GAME_HOT_HLE_STANDALONE
typedef struct T17HclBatch {
    uint32_t world;
    float    dt;
    uint16_t ms_key;
    uint32_t cloth_lod;
    uint32_t insts[16];
} T17HclBatch;

static void t17_hcl_c2_worker(Cpu *c, uint32_t idx, void *user) {
    const T17HclBatch *b = (const T17HclBatch *)user;
    // Wave T: Synchronize Core-1 actor cloth_lod onto whichever core claims this cloth instance
    // (specifically Core 2, which otherwise reads stale s_cloth_lod_core[2] and randomly toggles
    // BendLink/substep LOD across frames depending on work-stealing).
    uint32_t cur_core = rt_current_core(c);
    uint32_t prev_lod = acnh_perf_get_cloth_lod(cur_core);
    if (prev_lod != b->cloth_lod) {
        acnh_perf_set_cloth_lod(cur_core, b->cloth_lod);
    }
    uint64_t saved_sp = c->sp;
    uint32_t frame    = (uint32_t)(saved_sp - 0xe0ull);
    c->sp             = (uint64_t)frame;
    t17_hcl_step_one_instance(c, b->world, b->insts[idx], b->dt, 0u, b->ms_key, frame);
    c->sp             = saved_sp;
    if (prev_lod != b->cloth_lod) {
        acnh_perf_set_cloth_lod(cur_core, prev_lod);
    }
}

static int t17_hcl_insts_disjoint(const uint8_t *m, uint32_t world,
                                  const uint32_t *insts, uint32_t n) {
    uint32_t check_ts = (uint32_t)m_ld8(m, world + 0x120u);
    uint32_t seen_buf[128];
    uint32_t n_buf = 0u;
    uint32_t seen_ts[64];
    uint32_t n_ts = 0u;

    for (uint32_t i = 0u; i < n; i++) {
        uint32_t inst = insts[i];
        for (uint32_t j = 0u; j < i; j++) {
            if (insts[j] == inst) {
                return 0;
            }
        }
        uint32_t bc = m_ld32(m, inst + 0x28u);
        if (bc > 32u) {
            return 0;
        }
        if (bc != 0u) {
            uint32_t ba = m_ldp32(m, inst + 0x20u);
            for (uint32_t k = 0u; k < bc; k++) {
                uint32_t bp = m_ldp32(m, ba + (k << 3));
                if (bp == 0u) {
                    continue;
                }
                for (uint32_t s = 0u; s < n_buf; s++) {
                    if (seen_buf[s] == bp) {
                        return 0;
                    }
                }
                if (n_buf >= 128u) {
                    return 0;
                }
                seen_buf[n_buf++] = bp;
            }
        }
        if (check_ts != 0u) {
            uint32_t tc = m_ld32(m, inst + 0x38u);
            if (tc > 16u) {
                return 0;
            }
            if (tc != 0u) {
                uint32_t ta = m_ldp32(m, inst + 0x30u);
                for (uint32_t k = 0u; k < tc; k++) {
                    uint32_t tp = m_ldp32(m, ta + (k << 3));
                    if (tp == 0u) {
                        continue;
                    }
                    for (uint32_t s = 0u; s < n_ts; s++) {
                        if (seen_ts[s] == tp) {
                            return 0;
                        }
                    }
                    if (n_ts >= 64u) {
                        return 0;
                    }
                    seen_ts[n_ts++] = tp;
                }
            }
        }
    }
    return 1;
}

static uint32_t t17_find_alt_hcl_ctx(const uint8_t *m, uint32_t hcl_ctx_a, uint32_t hint_b) {
    if (hint_b != 0u && hint_b != hcl_ctx_a) {
        return hint_b;
    }
    uint32_t mgr_slot = m_ldp32(m, 0x042d3ca0u);
    if (mgr_slot == 0u) {
        return 0u;
    }
    uint32_t mgr = m_ldp32(m, mgr_slot);
    if (mgr == 0u) {
        return 0u;
    }
    uint32_t p8 = m_ldp32(m, mgr + 8u);
    if (p8 == 0u) {
        return 0u;
    }
    uint32_t ctx = m_ldp32(m, p8 + 8u);
    if (ctx == 0u) {
        return 0u;
    }
    for (uint32_t k = 0u; k < 3u; k++) {
        uint32_t cand = m_ldp32(m, ctx + 0x38u + (k << 3));
        if (cand != 0u && cand != hcl_ctx_a) {
            return cand;
        }
    }
    return 0u;
}
#endif

void hle_game_03097330_ex(Cpu *c, uint32_t alt_hcl_ctx) {
    uint8_t *m        = c->mem;
    uint32_t world    = (uint32_t)c->x[0];
    uint64_t arg1     = c->x[1];
    uint32_t inst_arr = (uint32_t)c->x[2];
    float    dt       = v_get_f32(c, 0);

    uint64_t saved_sp = c->sp;
    uint32_t frame    = (uint32_t)(saved_sp - 0xe0ull);
    c->sp             = (uint64_t)frame;

    uint32_t ms_key_ptr = m_ldp32(m, 0x0432a848u);
    uint16_t ms_key     = (ms_key_ptr != 0u) ? m_ld16(m, ms_key_ptr) : 0u;

#ifndef GAME_HOT_HLE_STANDALONE
    // W28: Intra-hclWorld::step Core-2 fan-out when Core 1 is inside a Phase-2 grp (sz<=1)
    // actor while Core 2 is idling in t12_amc_c2_service_until, with >= 2 active disjoint
    // hclClothInstances and 2 full-size independent per-core hclClothContext scratch buffers.
    // Forensically verified on 0x03097000 / 0x0305cf70 / 0x0305d5e0 / 0x030971d0 / 0x03097240:
    //   - world+0xe8 = 2 -> 0x03097240 returns 1 -> each core claims its own scratch buffer
    //     slot under mutex world+0x100, binds it via 0x0305d310, runs operators on its own
    //     Cpu + C-stack ClothNativeBuf + Havok TLS LIFO router, and releases via 0x030971d0.
    //   - world+0xe0..0xfc are saved/restored around the join barrier so world state is unchanged.
    int32_t num_insts_p = (inst_arr != 0u) ? (int32_t)m_ld32(m, inst_arr + 0x08u) : 0;
    if (__builtin_expect(num_insts_p >= 2 && num_insts_p <= 16 && arg1 != 0ull &&
                         (m_ld64(m, world + 0xc0u) & ~3ull) == 0ull &&
                         m_ld32(m, world + 0x58u) == 0u &&
                         t12_amc_can_fanout_cloth(c) != 0u, 0)) {
        uint32_t hcl_ctx_b = t17_find_alt_hcl_ctx(m, (uint32_t)arg1, alt_hcl_ctx);
        if (hcl_ctx_b != 0u && hcl_ctx_b != (uint32_t)arg1) {
            T17HclBatch batch;
            batch.world     = world;
            batch.dt        = dt;
            batch.ms_key    = ms_key;
            batch.cloth_lod = acnh_perf_get_cloth_lod(rt_current_core(c));
            uint32_t n_act = 0u;
            uint32_t arr_ptr = m_ldp32(m, inst_arr);
            for (int32_t i = 0; i < num_insts_p; i++) {
                uint32_t inst = m_ldp32(m, arr_ptr + ((uint32_t)i << 3));
                if (inst == 0u || m_ld8(m, inst + 0x130u) == 0u) {
                    continue;
                }
                uint32_t cd = m_ldp32(m, inst + 0x18u);
                int32_t  si = (int32_t)m_ld32(m, inst + 0x134u);
                uint32_t sa = m_ldp32(m, cd + 0x60u);
                uint32_t st = m_ldp32(m, sa + ((uint32_t)si << 3));
                if (m_ld32(m, st + 0x28u) == 0u) {
                    continue;
                }
                batch.insts[n_act++] = inst;
            }
            if (n_act >= 2u && t17_hcl_insts_disjoint(m, world, batch.insts, n_act)) {
                // Empty pre-step list normalization (matches 0x0309739c fast-out)
                m_st64(m, world + 0xc0u, 0ull);

                uint64_t old_bufs = m_ld64(m, world + 0xe0u);
                uint64_t old_bn_c = m_ld64(m, world + 0xe8u);
                uint64_t old_used = m_ld64(m, world + 0xf0u);
                uint64_t old_un_c = m_ld64(m, world + 0xf8u);

                uint32_t scratch_arr_va = frame + 0x00u; // uint64_t[2]
                uint32_t used_arr_va    = frame + 0x10u; // uint8_t[2]
                m_st64(m, scratch_arr_va + 0u, arg1);
                m_st64(m, scratch_arr_va + 8u, (uint64_t)hcl_ctx_b);
                m_st8(m, used_arr_va + 0u, 0u);
                m_st8(m, used_arr_va + 1u, 0u);

                m_st64(m, world + 0xe0u, (uint64_t)scratch_arr_va);
                m_st32(m, world + 0xe8u, 2u);
                m_st32(m, world + 0xecu, 0x80000002u);
                m_st64(m, world + 0xf0u, (uint64_t)used_arr_va);
                m_st32(m, world + 0xf8u, 2u);
                m_st32(m, world + 0xfcu, 0x80000002u);

                uint32_t fanned = t12_amc_try_fanout_cloth_insts(
                    c, n_act, t17_hcl_c2_worker, &batch);

                m_st64(m, world + 0xe0u, old_bufs);
                m_st64(m, world + 0xe8u, old_bn_c);
                m_st64(m, world + 0xf0u, old_used);
                m_st64(m, world + 0xf8u, old_un_c);

                if (fanned != 0u) {
                    uint32_t post_va = world + 0xc8u;
                    if (__builtin_expect((m_ld64(m, post_va) & ~3ull) == 0ull, 1)) {
                        m_st64(m, post_va, 0ull);
                    } else {
                        v_set_f32_zero_hi(c, 0, dt);
                        c->x[0] = (uint64_t)post_va;
                        c->x[1] = (uint64_t)world;
                        t17_call(c, 0x03097250ull, 0x03097704ull);
                    }
                    c->sp = saved_sp;
                    return;
                }
            }
        }
    }
#else
    (void)alt_hcl_ctx;
#endif

    // 1. Setup cloth step state: 0x03097000(world, arg1, 1, inst_arr)
    c->x[0] = (uint64_t)world;
    c->x[1] = arg1;
    c->x[2] = 1ull;
    c->x[3] = (uint64_t)inst_arr;
    t17_call(c, 0x03097000ull, 0x0309736cull);

    // 2. Pre-step listeners (0x03097250 with empty-list fast-out)
    uint64_t ms = t17_tls_get(c, ms_key, 0x0309737cull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t17_monitor_begin(c, ms, 0x039697c8ull, 0x0309738cull);
    }
    {
        uint32_t list_va = world + 0xc0u;
        if (__builtin_expect((m_ld64(m, list_va) & ~3ull) == 0ull, 1)) {
            m_st64(m, list_va, 0ull);
        } else {
            v_set_f32_zero_hi(c, 0, dt);
            c->x[0] = (uint64_t)list_va;
            c->x[1] = (uint64_t)world;
            t17_call(c, 0x03097250ull, 0x0309739cull);
        }
    }
    ms = t17_tls_get(c, ms_key, 0x030973a4ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t17_monitor_end(c, ms, 0x0396dc87ull, 0x030973b4ull);
    }

    // 3. Debug/monitor flag check (0x030966a0)
    ms = t17_tls_get(c, ms_key, 0x030973bcull);
    uint32_t dbg_flag = 0u;
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(m_ld32(m, world + 0x50u + 0x08u) != 0u, 0)) {
        c->x[0] = (uint64_t)(world + 0x50u);
        c->x[1] = ms;
        c->x[2] = 0ull;
        t17_call(c, 0x030966a0ull, 0x030973ccull);
        dbg_flag = (uint32_t)c->x[0];
    }
#else
    c->x[0] = (uint64_t)(world + 0x50u);
    c->x[1] = ms;
    c->x[2] = 0ull;
    t17_call(c, 0x030966a0ull, 0x030973ccull);
    dbg_flag = (uint32_t)c->x[0];
#endif

    ms = t17_tls_get(c, ms_key, 0x030973d8ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t17_monitor_begin(c, ms, 0x0397f71cull, 0x030973e8ull);
    }

    // 4. Step each active cloth instance
    int32_t num_insts = (int32_t)m_ld32(m, inst_arr + 0x08u);

    for (int32_t i = 0; i < num_insts; i++) {
        uint32_t arr_ptr = m_ldp32(m, inst_arr);
        uint32_t inst    = m_ldp32(m, arr_ptr + ((uint32_t)i << 3));
        t17_hcl_step_one_instance(c, world, inst, dt, dbg_flag, ms_key, frame);
        num_insts = (int32_t)m_ld32(m, inst_arr + 0x08u);
    }

    // 5. Post-step listeners (0x03097250 with empty-list fast-out)
    ms = t17_tls_get(c, ms_key, 0x030976ccull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t17_monitor_end(c, ms, 0x0396dc87ull, 0x030976dcull);
    }

    ms = t17_tls_get(c, ms_key, 0x030976e4ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t17_monitor_begin(c, ms, 0x039c5ea6ull, 0x030976f4ull);
    }
    {
        uint32_t list_va = world + 0xc8u;
        if (__builtin_expect((m_ld64(m, list_va) & ~3ull) == 0ull, 1)) {
            m_st64(m, list_va, 0ull);
        } else {
            v_set_f32_zero_hi(c, 0, dt);
            c->x[0] = (uint64_t)list_va;
            c->x[1] = (uint64_t)world;
            t17_call(c, 0x03097250ull, 0x03097704ull);
        }
    }
    ms = t17_tls_get(c, ms_key, 0x0309770cull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t17_monitor_end(c, ms, 0x0396dc87ull, 0x0309771cull);
    }

    c->sp = saved_sp;
}

void hle_game_03097330(Cpu *c) {
    hle_game_03097330_ex(c, 0u);
}

// ============================================================================
// Phive QuatPos / Quaternion / sead Math Helpers for 0x02f449b0 & 0x02f49150
// ============================================================================

typedef struct {
    float qx, qy, qz, qw;
    float px, py, pz;
} T17QuatPos;

typedef struct {
    float x, y, z;
} T17Vec3;

ACNH_ALWAYS_INLINE float t17_sqrt_f32(Cpu *c, float v, uint64_t ret_lr) {
    float r = sqrtf(v);
    if (__builtin_expect(r != r, 0)) {
        v_set_f32_zero_hi(c, 0, v);
        t17_call(c, 0x0320e570ull, ret_lr);
        r = v_get_f32(c, 0);
    }
    return r;
}

ACNH_ALWAYS_INLINE float t17_acos_f32(Cpu *c, float v, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    v_set_f32_zero_hi(c, 0, v);
    t17_call(c, 0x0320e8a0ull, ret_lr);
    return v_get_f32(c, 0);
#else
    (void)c;
    (void)ret_lr;
    return acosf(v);
#endif
}

ACNH_ALWAYS_INLINE float t17_sin_f32(Cpu *c, float v, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    v_set_f32_zero_hi(c, 0, v);
    t17_call(c, 0x0320e580ull, ret_lr);
    return v_get_f32(c, 0);
#else
    (void)c;
    (void)ret_lr;
    return sinf(v);
#endif
}

ACNH_ALWAYS_INLINE T17QuatPos t17_qp_ident(void) {
    T17QuatPos r = { 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f };
    return r;
}

ACNH_ALWAYS_INLINE T17QuatPos m_ldqp(const uint8_t *m, uint32_t a) {
    T17QuatPos r;
    r.qx = m_ldf32(m, a + 0x00u);
    r.qy = m_ldf32(m, a + 0x04u);
    r.qz = m_ldf32(m, a + 0x08u);
    r.qw = m_ldf32(m, a + 0x0cu);
    r.px = m_ldf32(m, a + 0x10u);
    r.py = m_ldf32(m, a + 0x14u);
    r.pz = m_ldf32(m, a + 0x18u);
    return r;
}

ACNH_ALWAYS_INLINE void m_stqp(uint8_t *m, uint32_t a, T17QuatPos r) {
    m_stf32(m, a + 0x00u, r.qx);
    m_stf32(m, a + 0x04u, r.qy);
    m_stf32(m, a + 0x08u, r.qz);
    m_stf32(m, a + 0x0cu, r.qw);
    m_stf32(m, a + 0x10u, r.px);
    m_stf32(m, a + 0x14u, r.py);
    m_stf32(m, a + 0x18u, r.pz);
}

// Exact 0x02f46b30: quaternion multiplication out = a * b
static inline void t17_qmul(const float a[4], const float b[4], float out[4]) {
    float s6 = a[0], s7 = a[1], s0 = a[2], s1 = a[3];
    float s4 = b[0], s5 = b[1], s2 = b[2], s3 = b[3];

    float s16 = s1 * s3;
    float s24 = s1 * s5;
    float s18 = s7 * s5;
    float s17 = s6 * s4;
    float s20 = s1 * s4;
    float s23 = s5 * s0;
    float p1  = s1 * s2;
    float p5  = s6 * s5;
    float s19 = s0 * s2;
    float s21 = s3 * s6;
    float s22 = s7 * s2;
    float p2  = s6 * s2;
    float p6  = s3 * s7;
    float p7  = s4 * s7;
    float s25 = s3 * s0;

    float rw = ((s16 - s17) - s18) - s19;
    float t1 = (p5 + p1) - p7;
    float rx = (s21 + s20 + s22) - s23;
    float t2 = p6 + (s24 - p2);
    float ry = (s4 * s0) + t2;
    float rz = s25 + t1;

    out[0] = rx;
    out[1] = ry;
    out[2] = rz;
    out[3] = rw;
}

// Exact 0x02f46ec0: transform point by QuatPos: out = qp.pos + rotate(qp.q, v)
static inline T17Vec3 t17_qp_xform_pt(T17QuatPos qp, T17Vec3 v) {
    float s0 = qp.qx, s1 = qp.qy, s6 = qp.qz, s7 = qp.qw;
    float s4 = v.x, s5 = v.y, s2 = v.z;

    float s16 = s6 * s5;
    float s3  = (s1 * s2 - s16) + (s7 * s4);
    float t16 = (s5 * s7) + (s6 * s4 - s2 * s0);
    float t17 = (s2 * s7) + (s5 * s0 - s1 * s4);
    float t2  = (t17_fneg(s4 * s0) - s1 * s5) - s2 * s6;

    float rx = ((s1 * t17) + (s7 * s3 - s6 * t16)) - (s0 * t2);
    float ry = ((s6 * s3 + s7 * t16) - (s0 * t17)) - (s1 * t2);
    float rz = ((s7 * t17) + (s0 * t16 - s1 * s3)) - (s6 * t2);

    T17Vec3 out = { qp.px + rx, qp.py + ry, qp.pz + rz };
    return out;
}

// Exact 0x02f469c0: QuatPos multiplication out = p * c
static inline T17QuatPos t17_qp_mul(T17QuatPos p, T17QuatPos c) {
    T17Vec3 cv = { c.px, c.py, c.pz };
    T17Vec3 pos = t17_qp_xform_pt(p, cv);
    float qa[4] = { p.qx, p.qy, p.qz, p.qw };
    float qb[4] = { c.qx, c.qy, c.qz, c.qw };
    float qr[4];
    t17_qmul(qa, qb, qr);
    T17QuatPos out = { qr[0], qr[1], qr[2], qr[3], pos.x, pos.y, pos.z };
    return out;
}

// Exact 0x02f47170 -> 0x02a3bbb0: 3x4 row-major matrix -> QuatPos
static inline T17QuatPos t17_qp_from_mat34(Cpu *c, const uint8_t *m, uint32_t m34) {
    float m00 = m_ldf32(m, m34 + 0x00u), m01 = m_ldf32(m, m34 + 0x04u), m02 = m_ldf32(m, m34 + 0x08u);
    float m10 = m_ldf32(m, m34 + 0x10u), m11 = m_ldf32(m, m34 + 0x14u), m12 = m_ldf32(m, m34 + 0x18u);
    float m20 = m_ldf32(m, m34 + 0x20u), m21 = m_ldf32(m, m34 + 0x24u), m22 = m_ldf32(m, m34 + 0x28u);

    float s4 = m00 + m11;
    float s2 = ((s4 + m22) + 1.0f) * 0.25f;
    float s3 = s2 - ((m11 + m22) * 0.5f);
    float s1 = s2 - ((m00 + m22) * 0.5f);
    float s0 = s2 - (s4 * 0.5f);

    T17QuatPos out;
    out.px = m_ldf32(m, m34 + 0x0cu);
    out.py = m_ldf32(m, m34 + 0x1cu);
    out.pz = m_ldf32(m, m34 + 0x2cu);

    if (!(s2 <= s3)) {
        if (!(s2 <= s1)) {
            if (!(s2 <= s0)) {
                float r = t17_sqrt_f32(c, s2, 0x02a3bc18ull);
                float k = 0.25f / r;
                out.qw = r;
                out.qx = k * (m21 - m12);
                out.qy = k * (m02 - m20);
                out.qz = k * (m10 - m01);
                return out;
            }
            goto case_z;
        }
        goto case_y;
    }
    if (!(s3 <= s1)) {
        if (!(s3 <= s0)) {
            float r = t17_sqrt_f32(c, s3, 0x02a3bc58ull);
            float k = 0.25f / r;
            out.qx = r;
            out.qw = k * (m21 - m12);
            out.qy = k * (m01 + m10);
            out.qz = k * (m02 + m20);
            return out;
        }
        goto case_z;
    }
case_y:
    if (!(s1 <= s0)) {
        float r = t17_sqrt_f32(c, s1, 0x02a3bc98ull);
        float k = 0.25f / r;
        out.qy = r;
        out.qw = k * (m02 - m20);
        out.qz = k * (m12 + m21);
        out.qx = k * (m10 + m01);
        return out;
    }
case_z: {
        float r = t17_sqrt_f32(c, s0, 0x02a3bcd8ull);
        float k = 0.25f / r;
        out.qz = r;
        out.qw = k * (m10 - m01);
        out.qx = k * (m20 + m02);
        out.qy = k * (m21 + m12);
        return out;
    }
}

// Exact 0x02a10870: sead::Quatf::slerpTo
static inline void t17_quat_slerp(Cpu *c, const float qa[4], const float qb[4], float t, float out[4]) {
    float dot = ((qa[0] * qb[0] + qa[1] * qb[1]) + qa[2] * qb[2]) + qa[3] * qb[3];
    float s10 = 1.0f;
    if (!(dot > 1.0f)) {
        s10 = (dot >= -1.0f) ? dot : -1.0f;
    }
    float ac_arg = (s10 < 0.0f) ? t17_fneg(s10) : s10;
    float omega  = t17_acos_f32(c, ac_arg, 0x02a108f4ull);
    float sin_om = t17_sin_f32(c, omega, 0x02a108fcull);
    float abs_sn = (sin_om < 0.0f) ? t17_fneg(sin_om) : sin_om;
    const float eps = t17_u32_to_f32(0x34000000u); // 1.1920929e-7f

    float w0, w1;
    if (abs_sn < eps) {
        w0 = 1.0f - t;
        w1 = t;
    } else {
        float to     = omega * t;
        float inv_sn = 1.0f / sin_om;
        w0 = inv_sn * t17_sin_f32(c, omega - to, 0x02a1093cull);
        w1 = inv_sn * t17_sin_f32(c, to, 0x02a10948ull);
    }
    float s0 = (s10 < 0.0f) ? t17_fneg(w1) : w1;
    out[0] = w0 * qa[0] + s0 * qb[0];
    out[1] = w0 * qa[1] + s0 * qb[1];
    out[2] = w0 * qa[2] + s0 * qb[2];
    out[3] = w0 * qa[3] + s0 * qb[3];
}

// Exact 0x0298b440: sead::Mathf::exp LUT
static inline float t17_sead_expf(const uint8_t *m, float x) {
    const float k_inv_ln2 = t17_u32_to_f32(0x3fb8aa3bu); // 1.44269502f
    const float k_ln2     = t17_u32_to_f32(0x3f317218u); // 0.69314718f
    const float k_scale   = t17_u32_to_f32(0x41b8aa3bu); // 23.0831203f

    int32_t  n    = (int32_t)(x * k_inv_ln2);
    float    rem  = ((x - (float)n * k_ln2) + k_ln2) * k_scale;
    int32_t  idx  = (int32_t)rem;
    uint32_t tbl  = m_ldp32(m, 0x04319680u);
    uint32_t ent  = tbl + ((uint32_t)idx << 3);
    float    base = m_ldf32(m, ent + 0u);
    float    slp  = m_ldf32(m, ent + 4u);
    float    val  = base + (rem - (float)(uint32_t)idx) * slp;
    uint32_t bits = (t17_f32_to_u32(val) + ((uint32_t)n << 23)) & 0x7fffffffu;
    return t17_u32_to_f32(bits);
}

// Direct C helpers for already-HLE'd Phive skeleton functions
ACNH_ALWAYS_INLINE uint32_t t17_skel_get_local(Cpu *c, uint32_t skel, int16_t bone, uint64_t ret_lr) {
    c->x[0] = (uint64_t)skel;
    c->x[1] = (uint64_t)(int64_t)bone;
#ifdef GAME_HOT_HLE_STANDALONE
    t17_call(c, 0x02f577f0ull, ret_lr);
#else
    (void)ret_lr;
    hle_game_02f577f0(c);
#endif
    return (uint32_t)c->x[0];
}

ACNH_ALWAYS_INLINE uint32_t t17_skel_get_world(Cpu *c, uint32_t skel, int16_t bone, uint64_t ret_lr) {
    c->x[0] = (uint64_t)skel;
    c->x[1] = (uint64_t)(int64_t)bone;
#ifdef GAME_HOT_HLE_STANDALONE
    t17_call(c, 0x02f57ac0ull, ret_lr);
#else
    (void)ret_lr;
    hle_game_02f57ac0(c);
#endif
    return (uint32_t)c->x[0];
}

ACNH_ALWAYS_INLINE void t17_skel_set_local(Cpu *c, uint32_t skel, int16_t bone, uint32_t qp_va, uint64_t ret_lr) {
    c->x[0] = (uint64_t)skel;
    c->x[1] = (uint64_t)(int64_t)bone;
    c->x[2] = (uint64_t)qp_va;
#ifdef GAME_HOT_HLE_STANDALONE
    t17_call(c, 0x02f57fe0ull, ret_lr);
#else
    (void)ret_lr;
    hle_game_02f57fe0(c);
#endif
}

ACNH_ALWAYS_INLINE void t17_qp_inv_mul(Cpu *c, uint32_t out_va, uint32_t a_va, uint32_t b_va, uint64_t ret_lr) {
    c->x[0] = (uint64_t)out_va;
    c->x[1] = (uint64_t)a_va;
    c->x[2] = (uint64_t)b_va;
#ifdef GAME_HOT_HLE_STANDALONE
    t17_call(c, 0x02f46d20ull, ret_lr);
#else
    (void)ret_lr;
    hle_game_02f46d20(c);
#endif
}

// ============================================================================
// 6. 0x02f449b0: Phive Skeleton Chain/IK/Spring Solver (1,813 insns)
//    Inlines 0x02f46990, 0x02f469c0, 0x02f46b30, 0x02f46ec0, 0x02f470e0/02a10870,
//    0x02f47170/02a3bbb0, 0x0298b440, 0x02f46610 fast-out, and direct calls to
//    HLE'd 0x02f577f0 / 0x02f57ac0 / 0x02f57fe0.
// ============================================================================

static void hle_game_02f449b0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t m34  = (uint32_t)c->x[1];

    uint16_t flags = m_ld16(m, self + 0x18u);
    if ((flags & 1u) != 0u) return;

    int16_t root_a = (int16_t)m_ld16(m, self + 0x30u);
    if (root_a == -1) return;
    int16_t root_b = (int16_t)m_ld16(m, self + 0x32u);
    if (root_b == -1) return;

    uint32_t param = m_ldp32(m, self + 0x28u);
    if (param == 0u) return;
    uint32_t skel = m_ldp32(m, self + 0x20u);
    if (skel == 0u || m_ld64(m, skel + 0x08u) == 0ull) return;

    uint64_t saved_sp = c->sp;
    uint32_t frame    = (uint32_t)(saved_sp - 0x190ull);
    c->sp = (uint64_t)frame;
    uint32_t scratch_qp = frame + 0x88u; // 28-byte scratch QuatPos on guest stack for 0x02f57fe0 / 0x02f46610

    // Stage 1: rootWorld = QuatPos(m34), offset rootBoneB local pose
    T17QuatPos root_w = t17_qp_from_mat34(c, m, m34);
    float off_x = m_ldf32(m, self + 0x34u);
    float off_y = m_ldf32(m, self + 0x38u);
    float off_z = m_ldf32(m, self + 0x3cu);

    {
        uint32_t bp = t17_skel_get_local(c, skel, root_b, 0x02f44a90ull);
        T17QuatPos tmp = m_ldqp(m, bp);
        tmp.px = off_x + tmp.px;
        tmp.py = off_y + tmp.py;
        tmp.pz = off_z + tmp.pz;
        m_stqp(m, scratch_qp, tmp);
        t17_skel_set_local(c, skel, root_b, scratch_qp, 0x02f44ae4ull);
    }

    T17QuatPos base_loc = m_ldqp(m, self + 0x5cu);
    base_loc.px = base_loc.px + off_x;
    base_loc.py = base_loc.py + off_y;
    base_loc.pz = base_loc.pz + off_z;
    T17Vec3 base_pos = { base_loc.px, base_loc.py, base_loc.pz };

    // Stage 2: optional reset when (flags & 2) != 0
    float prev_rx, prev_ry, prev_rz;
    float prev_dx, prev_dy, prev_dz;
    int32_t num_nodes;

    if ((flags & 2u) != 0u) {
        m_st16(m, self + 0x18u, (uint16_t)(flags & ~2u));
        T17QuatPos acc1 = t17_qp_ident();
        T17QuatPos acc2 = t17_qp_ident();
        num_nodes = (int32_t)m_ld32(m, self + 0x98u);
        for (int32_t i = 0; i < num_nodes; i++) {
            uint32_t arr  = m_ldp32(m, self + 0xa0u);
            uint32_t node = arr + (uint32_t)i * 0xe0u;
            if (i == 0) {
                acc1 = t17_qp_mul(root_w, base_loc);
                int16_t nb = (int16_t)m_ld16(m, node + 0x1eu);
                uint32_t bxf = t17_skel_get_world(c, skel, nb, 0x02f44c00ull);
                acc2 = t17_qp_mul(root_w, m_ldqp(m, bxf));
            } else {
                int16_t na = (int16_t)m_ld16(m, node + 0x1cu);
                int16_t nb = (int16_t)m_ld16(m, node + 0x1eu);
                if (na != -1 && nb != -1) {
                    acc1 = t17_qp_mul(acc1, m_ldqp(m, node));
                    uint32_t bxf = t17_skel_get_local(c, skel, nb, 0x02f44c24ull);
                    acc2 = t17_qp_mul(acc2, m_ldqp(m, bxf));
                }
            }
            m_stf32(m, node + 0x68u, acc1.px);
            m_stf32(m, node + 0x6cu, acc1.py);
            m_stf32(m, node + 0x70u, acc1.pz);
            m_st32(m,  node + 0x74u, 0u);
            m_st32(m,  node + 0x78u, 0u);
            m_st32(m,  node + 0x7cu, 0u);
            m_stf32(m, node + 0xa4u, acc2.px);
            m_stf32(m, node + 0xa8u, acc2.py);
            m_stf32(m, node + 0xacu, acc2.pz);
            m_st32(m,  node + 0xb0u, 0u);
            m_st32(m,  node + 0xb4u, 0u);
            m_st32(m,  node + 0xb8u, 0u);
            num_nodes = (int32_t)m_ld32(m, self + 0x98u);
        }
        m_st32(m, self + 0x7cu, 0u);
        m_stqp(m, self + 0x40u, root_w);
        m_st64(m, self + 0x80u, 0ull);
        m_st32(m, self + 0x88u, 0u);
        prev_rx = root_w.px; prev_ry = root_w.py; prev_rz = root_w.pz;
        prev_dx = 0.0f;      prev_dy = 0.0f;      prev_dz = 0.0f;
    } else {
        prev_rx = m_ldf32(m, self + 0x50u);
        prev_ry = m_ldf32(m, self + 0x54u);
        prev_rz = m_ldf32(m, self + 0x58u);
        prev_dx = m_ldf32(m, self + 0x80u);
        prev_dy = m_ldf32(m, self + 0x84u);
        prev_dz = m_ldf32(m, self + 0x88u);
        num_nodes = (int32_t)m_ld32(m, self + 0x98u);
    }

    // Stage 3: Root velocity & forward/backward impulse projection
    float fx = m_ldf32(m, m34 + 0x08u), wx = m_ldf32(m, m34 + 0x0cu);
    float fy = m_ldf32(m, m34 + 0x18u), wy = m_ldf32(m, m34 + 0x1cu);
    float fz = m_ldf32(m, m34 + 0x28u), wz = m_ldf32(m, m34 + 0x2cu);
    float nfx = t17_fneg(fx), nfy = t17_fneg(fy), nfz = t17_fneg(fz);

    float ext_x = m_ldf32(m, self + 0x8cu);
    float ext_y = m_ldf32(m, self + 0x90u);
    float ext_z = m_ldf32(m, self + 0x94u);

    float dx = (wx - prev_rx) - ext_x;
    float dy = (wy - prev_ry) - ext_y;
    float dz = (wz - prev_rz) - ext_z;

    float pdot = t17_fmax((fx * prev_dx + fy * prev_dy) + fz * prev_dz, 0.0f);
    float fx_dx = fx * dx, fy_dy = fy * dy, fz_dz = fz * dz;
    float cdot = t17_fmax((fx_dx + fy_dy) + fz_dz, 0.0f);
    float decel = t17_fmax(pdot - cdot, 0.0f);
    float back  = t17_fmax((dx * nfx - fy_dy) - fz_dz, 0.0f);

    m_stf32(m, self + 0x80u, dx);
    m_stf32(m, self + 0x84u, dy);
    m_stf32(m, self + 0x88u, dz);

    // Stage 4: Pass 1 spring simulation on simPos1 / simVel1
    uint32_t z_axis_va = m_ldp32(m, 0x042d4a50u); // (0, 0, 1)
    uint32_t x_axis_va = m_ldp32(m, 0x042d5cb8u); // (1, 0, 0)

    if (num_nodes >= 1) {
        float impA_x = decel * nfx, impA_y = decel * nfy, impA_z = decel * nfz;
        float impB_x = back  * nfx, impB_y = back  * nfy, impB_z = back  * nfz;

        for (int32_t i = 0; i < num_nodes; i++) {
            uint32_t arr  = m_ldp32(m, self + 0xa0u);
            uint32_t node = arr + (uint32_t)i * 0xe0u;
            uint32_t par  = m_ldp32(m, node + 0x20u);

            float tx, ty, tz;
            if (par == 0u) {
                T17Vec3 t = t17_qp_xform_pt(root_w, base_pos);
                tx = t.x; ty = t.y; tz = t.z;
            } else {
                float lx = m_ldf32(m, node + 0x10u);
                float ly = m_ldf32(m, node + 0x14u);
                float lz = m_ldf32(m, node + 0x18u);
                float rlen = t17_sqrt_f32(c, (lx * lx + ly * ly) + lz * lz, 0x02f44e70ull);
                uint32_t gpar = m_ldp32(m, par + 0x20u);
                float ox, oy, oz;
                if (gpar != 0u) {
                    ox = m_ldf32(m, par + 0x68u) - m_ldf32(m, gpar + 0x68u);
                    oy = m_ldf32(m, par + 0x6cu) - m_ldf32(m, gpar + 0x6cu);
                    oz = m_ldf32(m, par + 0x70u) - m_ldf32(m, gpar + 0x70u);
                    float dl = t17_sqrt_f32(c, (ox * ox + oy * oy) + oz * oz, 0x02f44ec0ull);
                    if (dl > 0.0f) {
                        float sc = rlen / dl;
                        ox *= sc; oy *= sc; oz *= sc;
                    }
                } else {
                    float gx = m_ldf32(m, z_axis_va + 0u);
                    float gy = m_ldf32(m, z_axis_va + 4u);
                    float gz = m_ldf32(m, z_axis_va + 8u);
                    float gl = t17_sqrt_f32(c, (gx * gx + gy * gy) + gz * gz, 0x02f44f60ull);
                    float vx = t17_fneg(gx), vy = t17_fneg(gy), vz = t17_fneg(gz);
                    if (gl > 0.0f) {
                        float sc = rlen / gl;
                        vx = sc * vx; vy = sc * vy; vz = sc * vz;
                    }
                    // Exact quat_rot(root_w.q, v) from lines 375-417
                    float qx = root_w.qx, qy = root_w.qy, qz = root_w.qz, qw = root_w.qw;
                    float t5  = (vz * qy - vy * qz) + vx * qw;
                    float t16 = (vy * qw) + (vx * qz - vz * qx);
                    float t17 = (vz * qw) + (vy * qx - vx * qy);
                    float t1  = (t17_fneg(vx * qx) - vy * qy) - vz * qz;
                    ox = (qy * t17 + (qw * t5 - qz * t16)) - qx * t1;
                    oy = ((qz * t5 + qw * t16) - qx * t17) - qy * t1;
                    oz = (qw * t17 + (qx * t16 - qy * t5)) - qz * t1;
                }
                tx = ox + m_ldf32(m, par + 0x68u);
                ty = oy + m_ldf32(m, par + 0x6cu);
                tz = oz + m_ldf32(m, par + 0x70u);
            }

            float px = m_ldf32(m, node + 0x68u);
            float py = m_ldf32(m, node + 0x6cu);
            float pz = m_ldf32(m, node + 0x70u);
            float vx = m_ldf32(m, node + 0x74u);
            float vy = m_ldf32(m, node + 0x78u);
            float vz = m_ldf32(m, node + 0x7cu);
            float spr = m_ldf32(m, node + 0x80u);
            float dmp = 1.0f - m_ldf32(m, node + 0x84u);

            float ex = m_ldf32(m, self + 0x8cu);
            float ey = m_ldf32(m, self + 0x90u);
            float ez = m_ldf32(m, self + 0x94u);

            float nvx = (impA_x + (tx - px) * spr) + (ex + (vx - ex) * dmp);
            float nvy = (impA_y + (ty - py) * spr) + (ey + (vy - ey) * dmp);
            float nvz = (impA_z + (tz - pz) * spr) + (ez + (vz - ez) * dmp);
            m_stf32(m, node + 0x74u, nvx);
            m_stf32(m, node + 0x78u, nvy);
            m_stf32(m, node + 0x7cu, nvz);

            if (par == 0u) {
                m_stf32(m, node + 0x68u, tx);
                m_stf32(m, node + 0x6cu, ty);
                m_stf32(m, node + 0x70u, tz);
            } else {
                float npx = px + ((impB_x + nvx) + ex);
                float npy = py + ((impB_y + nvy) + ey);
                float npz = pz + ((impB_z + nvz) + ez);
                m_stf32(m, node + 0x68u, npx);
                m_stf32(m, node + 0x6cu, npy);
                m_stf32(m, node + 0x70u, npz);

                float ppx = m_ldf32(m, par + 0x68u);
                float ppy = m_ldf32(m, par + 0x6cu);
                float ppz = m_ldf32(m, par + 0x70u);
                float ux = npx - ppx, uy = npy - ppy, uz = npz - ppz;
                float ul = t17_sqrt_f32(c, (ux * ux + uy * uy) + uz * uz, 0x02f44dfcu);
                if (ul > 0.0f) {
                    float inv = 1.0f / ul;
                    ux *= inv; uy *= inv; uz *= inv;
                }
                float lx = m_ldf32(m, node + 0x10u);
                float ly = m_ldf32(m, node + 0x14u);
                float lz = m_ldf32(m, node + 0x18u);
                float rlen = t17_sqrt_f32(c, (lx * lx + ly * ly) + lz * lz, 0x02f45190ull);
                m_stf32(m, node + 0x68u, ppx + ux * rlen);
                m_stf32(m, node + 0x6cu, uy * rlen + ppy);
                m_stf32(m, node + 0x70u, uz * rlen + ppz);
            }
            num_nodes = (int32_t)m_ld32(m, self + 0x98u);
        }
    }

    // Stage 5: Pass 1 IK rotation solve & total bend angle
    T17QuatPos acc = t17_qp_ident();
    int16_t par_a = (int16_t)m_ld16(m, self + 0x78u);
    int16_t par_b = (int16_t)m_ld16(m, self + 0x7au);
    if (par_a != -1 && par_b != -1) {
        uint32_t bxf = t17_skel_get_world(c, skel, par_b, 0x02f45200ull);
        acc = m_ldqp(m, bxf);
    }

    float angle_sum = 0.0f;
    num_nodes = (int32_t)m_ld32(m, self + 0x98u);
    if (num_nodes != 0) {
        const float eps_hi  = t17_u32_to_f32(0x35a00000u); //  1.1920929e-6f
        const float eps_neg = t17_u32_to_f32(0xb5a00000u); // -1.1920929e-6f
        const float eps_lo  = t17_u32_to_f32(0x34000000u); //  1.1920929e-7f

        float cur_qx = root_w.qx, cur_qy = root_w.qy, cur_qz = root_w.qz, cur_qw = root_w.qw;
        uint32_t nodes_base = m_ldp32(m, self + 0xa0u);

        for (int32_t i = 0; i < num_nodes; i++) {
            uint32_t node  = nodes_base + (uint32_t)i * 0xe0u;
            uint32_t child = m_ldp32(m, node + 0x28u);
            float sx, sy, sz, cx, cy, cz;
            cx = m_ldf32(m, node + 0x68u);
            cy = m_ldf32(m, node + 0x6cu);
            cz = m_ldf32(m, node + 0x70u);
            if (child != 0u) {
                sx = m_ldf32(m, child + 0x68u);
                sy = m_ldf32(m, child + 0x6cu);
                sz = m_ldf32(m, child + 0x70u);
            } else {
                uint32_t par = m_ldp32(m, node + 0x20u);
                sx = cx - (m_ldf32(m, par + 0x68u) - cx);
                sy = cy - (m_ldf32(m, par + 0x6cu) - cy);
                sz = cz - (m_ldf32(m, par + 0x70u) - cz);
            }
            float dir_x = sx - cx, dir_y = sy - cy, dir_z = sz - cz;
            float dl = t17_sqrt_f32(c, (dir_x * dir_x + dir_y * dir_y) + dir_z * dir_z, 0x02f455b8ull);
            if (dl > 0.0f) {
                float inv = 1.0f / dl;
                dir_x *= inv; dir_y *= inv; dir_z *= inv;
            }

            // ref = quat_rot(curQ, -z_axis) (lines 613-656)
            float ax = m_ldf32(m, z_axis_va + 0u);
            float ay = m_ldf32(m, z_axis_va + 4u);
            float az = m_ldf32(m, z_axis_va + 8u);
            float t3 = (cur_qz * ay - cur_qy * az) - cur_qw * ax;
            float t4 = (cur_qx * az - cur_qz * ax) - cur_qw * ay;
            float t5 = (cur_qy * ax - cur_qx * ay) - cur_qw * az;
            float t2 = (cur_qy * ay + cur_qx * ax) + cur_qz * az;
            float ref_x = (cur_qy * t5 + (cur_qw * t3 - cur_qz * t4)) - cur_qx * t2;
            float ref_y = ((cur_qz * t3 + cur_qw * t4) - cur_qx * t5) - cur_qy * t2;
            float ref_z = (cur_qw * t5 + (cur_qx * t4 - cur_qy * t3)) - cur_qz * t2;

            // Shortest-arc quat dq from ref -> dir (lines 657-718)
            float dp1 = ((dir_y * ref_y + dir_x * ref_x) + dir_z * ref_z) + 1.0f;
            float dqx, dqy, dqz, dqw;
            if (dp1 > eps_hi) {
                float k   = t17_sqrt_f32(c, dp1 + dp1, 0x02f45450ull);
                float inv = 1.0f / k;
                dqw = k * 0.5f;
                dqx = (dir_z * ref_y - dir_y * ref_z) * inv;
                dqy = (dir_x * ref_z - dir_z * ref_x) * inv;
                dqz = (dir_y * ref_x - dir_x * ref_y) * inv;
            } else if (ref_y > eps_hi || ref_y < eps_neg) {
                float r  = (ref_x * ref_x) / (ref_y * ref_y);
                float s8 = 1.0f / (r + 1.0f);
                dqx = t17_fneg(t17_sqrt_f32(c, s8, 0x02f454c0ull));
                dqy = t17_sqrt_f32(c, r * s8, 0x02f454d8ull);
                dqz = 0.0f;
                dqw = 0.0f;
            } else {
                dqx = 0.0f; dqy = 1.0f; dqz = 0.0f; dqw = 0.0f;
            }

            // curQ = normalize(dq * curQ) (lines 719-780)
            {
                float nqw = (((cur_qw * dqw - cur_qx * dqx) - cur_qy * dqy) - cur_qz * dqz);
                float nqx = ((cur_qz * dqy + (cur_qw * dqx + cur_qx * dqw)) - cur_qy * dqz);
                float nqy = (cur_qx * dqz + (cur_qw * dqy + (cur_qy * dqw - cur_qz * dqx)));
                float nqz = (cur_qw * dqz + ((cur_qy * dqx + cur_qz * dqw) - cur_qx * dqy));
                float nl  = t17_sqrt_f32(c, nqz * nqz + (nqy * nqy + (nqw * nqw + nqx * nqx)), 0x02f455ccull);
                if (nl > 0.0f) {
                    float inv = 1.0f / nl;
                    cur_qw = inv * nqw;
                    cur_qx = inv * nqx;
                    cur_qy = inv * nqy;
                    cur_qz = inv * nqz;
                } else {
                    cur_qw = nqw; cur_qx = nqx; cur_qy = nqy; cur_qz = nqz;
                }
            }

            // localDQ = worldAccQ * (dq * (inv(worldAccQ) * identity)) (lines 781-923)
            float local_dq[4];
            {
                float rqx = root_w.qx, rqy = root_w.qy, rqz = root_w.qz, rqw = root_w.qw;
                float aqx = acc.qx, aqy = acc.qy, aqz = acc.qz, aqw = acc.qw;

                float w0 = (((rqw * aqw - rqx * aqx) - rqy * aqy) - rqz * aqz);
                float w1 = ((rqx * aqw + rqw * aqx) + rqy * aqz) - rqz * aqy;
                float w2 = (rqz * aqx) + ((rqy * aqw) + (rqw * aqy - rqx * aqz));
                float w3 = (rqz * aqw) + ((rqx * aqy + rqw * aqz) - rqy * aqx);

                float l2 = (w3 * w3) + ((w0 * w0 + w1 * w1) + w2 * w2);
                float i0 = w0, i1 = w1, i2 = w2, i3 = w3;
                if (l2 > eps_lo) {
                    float inv = 1.0f / l2;
                    i0 = w0 * inv; i1 = w1 * inv; i2 = w2 * inv; i3 = w3 * inv;
                }
                // Multiply conj(i) with identity (0,0,0,1) (lines 835-865)
                float m_w = (((i0 * 1.0f + 0.0f * i1) + 0.0f * i2) + 0.0f * i3);
                float m_x = (((i0 * 0.0f - 1.0f * i1) - 0.0f * i3) + 0.0f * i2);
                float m_y = ((i0 * 0.0f + (0.0f * i3 - 1.0f * i2)) - 0.0f * i1);
                float m_z = (i0 * 0.0f + ((1.0f * t17_fneg(i3) - 0.0f * i2) + 0.0f * i1));
                // dq * m (lines 866-895)
                float u_w = (((dqw * m_w - dqx * m_x) - dqy * m_y) - dqz * m_z);
                float u_x = ((dqz * m_y + (dqw * m_x + dqx * m_w)) - dqy * m_z);
                float u_y = (dqx * m_z + (dqw * m_y + (dqy * m_w - dqz * m_x)));
                float u_z = (dqw * m_z + ((dqy * m_x + dqz * m_w) - dqx * m_y));
                // w * u (lines 896-923)
                float f_w = (((w0 * u_w - w1 * u_x) - w2 * u_y) - w3 * u_z);
                float f_x = ((w3 * u_y + (w0 * u_x + w1 * u_w)) - w2 * u_z);
                float f_y = (w1 * u_z + (w0 * u_y + (w2 * u_w - w3 * u_x)));
                float f_z = (w0 * u_z + ((w2 * u_x + w3 * u_w) - w1 * u_y));
                local_dq[0] = f_x; local_dq[1] = f_y; local_dq[2] = f_z; local_dq[3] = f_w;
            }

            // Get local bone pose, multiply local_dq * bone.q -> node->pose1
            int16_t bidx;
            if ((int16_t)m_ld16(m, node + 0x1cu) == -1 || (int16_t)m_ld16(m, node + 0x1eu) == -1) {
                bidx = (int16_t)m_ld16(m, m_ldp32(m, node + 0x20u) + 0x1eu);
            } else {
                bidx = (int16_t)m_ld16(m, node + 0x1eu);
            }
            uint32_t bp = t17_skel_get_local(c, skel, bidx, 0x02f45854ull);
            T17QuatPos pose1 = m_ldqp(m, bp);
            float bq[4] = { pose1.qx, pose1.qy, pose1.qz, pose1.qw };
            float pq[4];
            t17_qmul(local_dq, bq, pq);
            pose1.qx = pq[0]; pose1.qy = pq[1]; pose1.qz = pq[2]; pose1.qw = pq[3];
            m_stqp(m, node + 0x88u, pose1);

            acc = t17_qp_mul(acc, pose1);
            // node->prevWorld = node->curWorld; node->curWorld = acc
            T17QuatPos old_cur = m_ldqp(m, node + 0x30u);
            m_stqp(m, node + 0x4cu, old_cur);
            m_stqp(m, node + 0x30u, acc);

            // angle_sum += 2.0f * acosf(clamp(|dqw|, 0.0f, 1.0f))
            float aw = (dqw < 0.0f) ? t17_fneg(dqw) : dqw;
            float ac_in = (aw < 0.0f) ? 0.0f : t17_fmin(aw, 1.0f);
            float ang = t17_acos_f32(c, ac_in, 0x02f45944ull);
            angle_sum = angle_sum + (ang + ang);
        }

        // Stage 6: Pass 2 spring simulation on simPos2 / simVel2
        num_nodes = (int32_t)m_ld32(m, self + 0x98u);
        if (num_nodes >= 1) {
            float impA_x = decel * nfx, impA_y = decel * nfy, impA_z = decel * nfz;
            float impB_x = back  * nfx, impB_y = back  * nfy, impB_z = back  * nfz;

            for (int32_t i = 0; i < num_nodes; i++) {
                uint32_t arr  = m_ldp32(m, self + 0xa0u);
                uint32_t node = arr + (uint32_t)i * 0xe0u;
                uint32_t par  = m_ldp32(m, node + 0x20u);

                float tx, ty, tz;
                if (par == 0u) {
                    T17Vec3 t = t17_qp_xform_pt(root_w, base_pos);
                    tx = t.x; ty = t.y; tz = t.z;
                } else {
                    float lx = m_ldf32(m, node + 0x10u);
                    float ly = m_ldf32(m, node + 0x14u);
                    float lz = m_ldf32(m, node + 0x18u);
                    uint32_t gpar = m_ldp32(m, par + 0x20u);
                    float ox, oy, oz;
                    if (gpar != 0u) {
                        float rlen = t17_sqrt_f32(c, (lx * lx + ly * ly) + lz * lz, 0x02f45a2cull);
                        ox = m_ldf32(m, par + 0xa4u) - m_ldf32(m, gpar + 0xa4u);
                        oy = m_ldf32(m, par + 0xa8u) - m_ldf32(m, gpar + 0xa8u);
                        oz = m_ldf32(m, par + 0xacu) - m_ldf32(m, gpar + 0xacu);
                        float dl = t17_sqrt_f32(c, (ox * ox + oy * oy) + oz * oz, 0x02f45a7cull);
                        if (dl > 0.0f) {
                            float sc = rlen / dl;
                            ox *= sc; oy *= sc; oz *= sc;
                        }
                    } else {
                        // q = root_w.q * self.baseLocal.q; d = quat_rot(q, (lx, ly, lz)) (lines 1092-1167)
                        float rqx = root_w.qx, rqy = root_w.qy, rqz = root_w.qz, rqw = root_w.qw;
                        float bqx = m_ldf32(m, self + 0x5cu), bqy = m_ldf32(m, self + 0x60u);
                        float bqz = m_ldf32(m, self + 0x64u), bqw = m_ldf32(m, self + 0x68u);

                        float qw = (((rqw * bqw - rqx * bqx) - rqy * bqy) - rqz * bqz);
                        float qx = ((bqw * rqx + rqw * bqx) + rqy * bqz) - bqy * rqz;
                        float qy = (bqx * rqz) + ((bqw * rqy) + (rqw * bqy - rqx * bqz));
                        float qz = (bqw * rqz) + ((rqx * bqy + rqw * bqz) - bqx * rqy);

                        float t2  = (qw * lx) + (qy * lz - qz * ly);
                        float t6  = (qw * ly) + (qz * lx - qx * lz);
                        float t7  = (qw * lz) + (qx * ly - qy * lx);
                        float t1  = (t17_fneg(qx * lx) - qy * ly) - qz * lz;
                        ox = (qy * t7 + (qw * t2 - qz * t6)) - qx * t1;
                        oy = ((qz * t2 + qw * t6) - qx * t7) - qy * t1;
                        oz = (qw * t7 + (qx * t6 - qy * t2)) - qz * t1;
                    }
                    tx = ox + m_ldf32(m, par + 0xa4u);
                    ty = oy + m_ldf32(m, par + 0xa8u);
                    tz = oz + m_ldf32(m, par + 0xacu);
                }

                float px = m_ldf32(m, node + 0xa4u);
                float py = m_ldf32(m, node + 0xa8u);
                float pz = m_ldf32(m, node + 0xacu);
                float vx = m_ldf32(m, node + 0xb0u);
                float vy = m_ldf32(m, node + 0xb4u);
                float vz = m_ldf32(m, node + 0xb8u);
                float spr = m_ldf32(m, node + 0xbcu);
                float dmp = 1.0f - m_ldf32(m, node + 0xc0u);

                float ex = m_ldf32(m, self + 0x8cu);
                float ey = m_ldf32(m, self + 0x90u);
                float ez = m_ldf32(m, self + 0x94u);

                float nvx = (impA_x + (tx - px) * spr) + (ex + (vx - ex) * dmp);
                float nvy = (impA_y + (ty - py) * spr) + (ey + (vy - ey) * dmp);
                float nvz = (impA_z + (tz - pz) * spr) + (ez + (vz - ez) * dmp);
                m_stf32(m, node + 0xb0u, nvx);
                m_stf32(m, node + 0xb4u, nvy);
                m_stf32(m, node + 0xb8u, nvz);

                float npx, npy, npz;
                if (par == 0u) {
                    int16_t pb = (int16_t)m_ld16(m, self + 0x7au);
                    uint32_t bxf = t17_skel_get_world(c, skel, pb, 0x02f45cdcull);
                    T17QuatPos w = t17_qp_mul(root_w, m_ldqp(m, bxf));
                    T17Vec3 p1pos = { m_ldf32(m, node + 0x98u), m_ldf32(m, node + 0x9cu), m_ldf32(m, node + 0xa0u) };
                    T17Vec3 p = t17_qp_xform_pt(w, p1pos);
                    npx = p.x; npy = p.y; npz = p.z;
                    m_stf32(m, node + 0xa4u, npx);
                    m_stf32(m, node + 0xa8u, npy);
                    m_stf32(m, node + 0xacu, npz);
                    par = m_ldp32(m, node + 0x20u);
                    if (par == 0u) {
                        num_nodes = (int32_t)m_ld32(m, self + 0x98u);
                        continue;
                    }
                } else {
                    npx = px + ((impB_x + nvx) + ex);
                    npy = py + ((impB_y + nvy) + ey);
                    npz = pz + ((impB_z + nvz) + ez);
                    m_stf32(m, node + 0xa4u, npx);
                    m_stf32(m, node + 0xa8u, npy);
                    m_stf32(m, node + 0xacu, npz);
                }

                float ppx = m_ldf32(m, par + 0xa4u);
                float ppy = m_ldf32(m, par + 0xa8u);
                float ppz = m_ldf32(m, par + 0xacu);
                float ux = npx - ppx, uy = npy - ppy, uz = npz - ppz;
                float ul = t17_sqrt_f32(c, (ux * ux + uy * uy) + uz * uz, 0x02f459b8ull);
                if (ul > 0.0f) {
                    float inv = 1.0f / ul;
                    ux *= inv; uy *= inv; uz *= inv;
                }
                float lx = m_ldf32(m, node + 0x10u);
                float ly = m_ldf32(m, node + 0x14u);
                float lz = m_ldf32(m, node + 0x18u);
                float rlen = t17_sqrt_f32(c, (lx * lx + ly * ly) + lz * lz, 0x02f45db8ull);
                m_stf32(m, node + 0xa4u, ppx + ux * rlen);
                m_stf32(m, node + 0xa8u, uy * rlen + ppy);
                m_stf32(m, node + 0xacu, uz * rlen + ppz);
                num_nodes = (int32_t)m_ld32(m, self + 0x98u);
            }
        }
    }

    // Stage 7: Pass 2 IK rotation solve -> node->pose2
    T17QuatPos acc2 = root_w;
    par_a = (int16_t)m_ld16(m, self + 0x78u);
    par_b = (int16_t)m_ld16(m, self + 0x7au);
    if (par_a != -1 && par_b != -1) {
        uint32_t bxf = t17_skel_get_world(c, skel, par_b, 0x02f45e38ull);
        acc2 = t17_qp_mul(root_w, m_ldqp(m, bxf));
    }

    num_nodes = (int32_t)m_ld32(m, self + 0x98u);
    if (num_nodes != 0) {
        const float eps_hi  = t17_u32_to_f32(0x35a00000u);
        const float eps_neg = t17_u32_to_f32(0xb5a00000u);
        uint32_t nodes_base = m_ldp32(m, self + 0xa0u);

        for (int32_t i = 0; i < num_nodes; i++) {
            uint32_t node  = nodes_base + (uint32_t)i * 0xe0u;
            uint32_t child = m_ldp32(m, node + 0x28u);

            float ref_x = m_ldf32(m, x_axis_va + 0u);
            float ref_y = m_ldf32(m, x_axis_va + 4u);
            float ref_z = m_ldf32(m, x_axis_va + 8u);
            float tx, ty, tz;

            if (child != 0u) {
                float clx = m_ldf32(m, child + 0x10u);
                float cly = m_ldf32(m, child + 0x14u);
                float clz = m_ldf32(m, child + 0x18u);
                tx = m_ldf32(m, child + 0xa4u);
                ty = m_ldf32(m, child + 0xa8u);
                tz = m_ldf32(m, child + 0xacu);
                float cl = t17_sqrt_f32(c, (clx * clx + cly * cly) + clz * clz, 0x02f45f2cull);
                if (cl > 0.0f) {
                    float inv = 1.0f / cl;
                    ref_x = inv * clx; ref_y = inv * cly; ref_z = inv * clz;
                }
            } else {
                uint32_t par = m_ldp32(m, node + 0x20u);
                float cx = m_ldf32(m, node + 0xa4u);
                float cy = m_ldf32(m, node + 0xa8u);
                float cz = m_ldf32(m, node + 0xacu);
                tx = cx - (m_ldf32(m, par + 0xa4u) - cx);
                ty = cy - (m_ldf32(m, par + 0xa8u) - cy);
                tz = cz - (m_ldf32(m, par + 0xacu) - cz);
            }

            // Transform (target - node->simPos2) by conj(acc2.q) then conj(node->restLocal.q) (lines 1385-1492)
            float dx0 = tx - m_ldf32(m, node + 0xa4u);
            float dy0 = ty - m_ldf32(m, node + 0xa8u);
            float dz0 = tz - m_ldf32(m, node + 0xacu);

            float aqx = acc2.qx, aqy = acc2.qy, aqz = acc2.qz, aqw = acc2.qw;
            float u5  = (dy0 * aqz - aqy * dz0) + dx0 * aqw;
            float u16 = (dy0 * aqw) + (dz0 * aqx - dx0 * aqz);
            float u17 = (dz0 * aqw) + (dx0 * aqy - dy0 * aqx);
            float u0  = (dy0 * aqy + dx0 * aqx) + dz0 * aqz;
            float v1  = (aqx * u0) + ((aqw * u5 + aqz * u16) - aqy * u17);
            float v2  = (aqy * u0) + ((aqx * u17) + (aqw * u16 - aqz * u5));
            float v0  = (aqz * u0) + ((aqw * u17) + (aqy * u5 - aqx * u16));

            float nqx = m_ldf32(m, node + 0x00u), nqy = m_ldf32(m, node + 0x04u);
            float nqz = m_ldf32(m, node + 0x08u), nqw = m_ldf32(m, node + 0x0cu);
            float w5  = (nqw * v1) + (nqz * v2 - nqy * v0);
            float w16 = (nqw * v2) + (nqx * v0 - nqz * v1);
            float w17 = (nqw * v0) + (nqy * v1 - nqx * v2);
            float w0  = (nqz * v0) + (nqy * v2 + nqx * v1);
            float lx  = (nqx * w0) + ((nqw * w5 + nqz * w16) - nqy * w17);
            float ly  = (nqy * w0) + ((nqx * w17) + (nqw * w16 - nqz * w5));
            float lz  = (nqz * w0) + ((nqw * w17) + (nqy * w5 - nqx * w16));

            float ll = t17_sqrt_f32(c, lz * lz + (lx * lx + ly * ly), 0x02f4625cull);
            if (ll > 0.0f) {
                float inv = 1.0f / ll;
                lx = inv * lx; ly = inv * ly; lz = inv * lz;
            }

            // Shortest-arc quat dq from ref -> localDir (lines 1493-1604)
            float dp1 = ((ref_y * ly + ref_x * lx) + ref_z * lz) + 1.0f;
            float dq[4];
            if (dp1 > eps_hi) {
                float k   = t17_sqrt_f32(c, dp1 + dp1, 0x02f46170ull);
                float inv = 1.0f / k;
                dq[0] = (ref_y * lz - ref_z * ly) * inv;
                dq[1] = (ref_z * lx - ref_x * lz) * inv;
                dq[2] = (ref_x * ly - ref_y * lx) * inv;
                dq[3] = k * 0.5f;
            } else if (ref_y > eps_hi || ref_y < eps_neg) {
                float r  = (ref_x * ref_x) / (ref_y * ref_y);
                float s8 = 1.0f / (r + 1.0f);
                dq[0] = t17_fneg(t17_sqrt_f32(c, s8, 0x02f461dcull));
                dq[1] = t17_sqrt_f32(c, r * s8, 0x02f461f8ull);
                dq[2] = 0.0f;
                dq[3] = 0.0f;
            } else {
                dq[0] = 0.0f; dq[1] = 1.0f; dq[2] = 0.0f; dq[3] = 0.0f;
            }

            T17QuatPos pose2 = (m_ldp32(m, node + 0x20u) != 0u) ? m_ldqp(m, node) : m_ldqp(m, node + 0x88u);
            float rq[4] = { nqx, nqy, nqz, nqw };
            float pq[4];
            t17_qmul(rq, dq, pq);
            pose2.qx = pq[0]; pose2.qy = pq[1]; pose2.qz = pq[2]; pose2.qw = pq[3];
            m_stqp(m, node + 0xc4u, pose2);

            acc2 = t17_qp_mul(acc2, pose2);
            float al = t17_sqrt_f32(c, ((acc2.qw * acc2.qw + acc2.qx * acc2.qx) + acc2.qy * acc2.qy) + acc2.qz * acc2.qz, 0x02f45e8cull);
            if (al > 0.0f) {
                float inv = 1.0f / al;
                acc2.qx = inv * acc2.qx;
                acc2.qy = inv * acc2.qy;
                acc2.qz = inv * acc2.qz;
                acc2.qw = inv * acc2.qw;
            }
        }
    }

    // Stage 8: Blend weight decay + slerp/lerp + skeleton writeback + simPos2/simVel2 update
    param = m_ldp32(m, self + 0x28u);
    float min_ang = m_ldf32(m, param + 0x310u);
    float max_ang = m_ldf32(m, param + 0x330u);
    float raw_w   = (angle_sum - min_ang) / (max_ang - min_ang);
    float w       = (raw_w < 0.0f) ? 0.0f : t17_fmin(raw_w, 1.0f);
    float prev_w  = m_ldf32(m, self + 0x7cu);
    if (prev_w > w) {
        float decay = prev_w + (-1.0f / (float)(int32_t)m_ld32(m, param + 0x2f0u));
        w = (decay < w) ? w : decay;
    }
    m_stf32(m, self + 0x7cu, w);

    float blend;
    if (w >= 1.0f) {
        blend = 1.0f;
    } else if (w <= 0.0f) {
        blend = 0.0f;
    } else {
        float ex = 1.0f - t17_sead_expf(m, w * -7.0f);
        blend = (ex < 0.0f) ? 0.0f : t17_fmin(ex, 1.0f);
    }

    num_nodes = (int32_t)m_ld32(m, self + 0x98u);
    if (num_nodes != 0) {
        uint32_t nodes_base = m_ldp32(m, self + 0xa0u);
        T17QuatPos prev_root_w = m_ldqp(m, self + 0x40u);

        for (int32_t i = 0; i < num_nodes; i++) {
            uint32_t node = nodes_base + (uint32_t)i * 0xe0u;
            int16_t na = (int16_t)m_ld16(m, node + 0x1cu);
            int16_t nb = (int16_t)m_ld16(m, node + 0x1eu);
            if (na != -1 && nb != -1) {
                T17QuatPos p1 = m_ldqp(m, node + 0x88u);
                T17QuatPos p2 = m_ldqp(m, node + 0xc4u);
                float q1[4] = { p1.qx, p1.qy, p1.qz, p1.qw };
                float q2[4] = { p2.qx, p2.qy, p2.qz, p2.qw };
                float qb[4];
                t17_quat_slerp(c, q1, q2, blend, qb);
                T17QuatPos blended = {
                    qb[0], qb[1], qb[2], qb[3],
                    p1.px + (p2.px - p1.px) * blend,
                    p1.py + (p2.py - p1.py) * blend,
                    p1.pz + (p2.pz - p1.pz) * blend,
                };
                m_stqp(m, scratch_qp, blended);
                t17_skel_set_local(c, skel, nb, scratch_qp, 0x02f46478ull);
            }

            T17Vec3 p_new;
            na = (int16_t)m_ld16(m, node + 0x1cu);
            nb = (int16_t)m_ld16(m, node + 0x1eu);
            if (na != -1 && nb != -1) {
                uint32_t bxf = t17_skel_get_world(c, skel, nb, 0x02f464a8ull);
                T17Vec3 bp = { m_ldf32(m, bxf + 0x10u), m_ldf32(m, bxf + 0x14u), m_ldf32(m, bxf + 0x18u) };
                p_new = t17_qp_xform_pt(root_w, bp);
            } else {
                int16_t pnb = (int16_t)m_ld16(m, m_ldp32(m, node + 0x20u) + 0x1eu);
                uint32_t pw_va = t17_skel_get_world(c, skel, pnb, 0x02f464c8ull);
                T17QuatPos pw = m_ldqp(m, pw_va);
                uint32_t pl_va = t17_skel_get_local(c, skel, pnb, 0x02f46500ull);
                T17Vec3 pl_pos = { m_ldf32(m, pl_va + 0x10u), m_ldf32(m, pl_va + 0x14u), m_ldf32(m, pl_va + 0x18u) };
                T17Vec3 tmp_p = t17_qp_xform_pt(pw, pl_pos);
                p_new = t17_qp_xform_pt(root_w, tmp_p);
            }

            T17Vec3 cur_p  = { m_ldf32(m, node + 0x40u), m_ldf32(m, node + 0x44u), m_ldf32(m, node + 0x48u) };
            T17Vec3 prv_p  = { m_ldf32(m, node + 0x5cu), m_ldf32(m, node + 0x60u), m_ldf32(m, node + 0x64u) };
            T17Vec3 wc     = t17_qp_xform_pt(root_w, cur_p);
            T17Vec3 wp     = t17_qp_xform_pt(prev_root_w, prv_p);
            float dvx = wc.x - wp.x, dvy = wc.y - wp.y, dvz = wc.z - wp.z;
            float bw  = m_ldf32(m, self + 0x7cu);

            m_stf32(m, node + 0xb0u, dvx + bw * (m_ldf32(m, node + 0xb0u) - dvx));
            m_stf32(m, node + 0xb4u, dvy + bw * (m_ldf32(m, node + 0xb4u) - dvy));
            m_stf32(m, node + 0xb8u, dvz + bw * (m_ldf32(m, node + 0xb8u) - dvz));
            m_stf32(m, node + 0xa4u, p_new.x);
            m_stf32(m, node + 0xa8u, p_new.y);
            m_stf32(m, node + 0xacu, p_new.z);
        }
    }

    // Debug draw 0x02f46610 fast-out: only call if debug ptr != 0 && (flags & 4) != 0
    if (__builtin_expect(m_ld64(m, self + 0x10u) != 0ull && (m_ld16(m, self + 0x18u) & 4u) != 0u, 0)) {
        m_stqp(m, scratch_qp, root_w);
        c->x[0] = (uint64_t)self;
        c->x[1] = (uint64_t)scratch_qp;
        t17_call(c, 0x02f46610ull, 0x02f465c8ull);
    }

    m_stqp(m, self + 0x40u, root_w);
    c->sp = saved_sp;
}

// ============================================================================
// 7. 0x02f49150: Phive Bone Position/Rotation Constraint Solver (646 insns)
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE
#if !defined(__WIIU__)
// Weak fallback overridden by strong hle_game_02f49c30 in game_hot_hle_t18_phive.c
__attribute__((weak)) void hle_game_02f49c30(Cpu *c) {
    t17_call(c, 0x02f49c30ull, c->x[30]);
}
#else
extern void hle_game_02f49c30(Cpu *c);
#endif
#endif

static inline float t17_02f49150_eval_chan(Cpu *c, uint8_t *m, uint32_t self, int32_t cidx) {
    uint32_t cfg = m_ldp32(m, self + 0x10u);
    uint32_t cnt = m_ld32(m, cfg + 0x1f0u);
    uint32_t arr = m_ldp32(m, cfg + 0x1f8u);
    uint32_t ent = (cnt > (uint32_t)cidx) ? (arr + (uint32_t)cidx * 0xb0u) : arr;
    int32_t  s1  = (int32_t)m_ld32(m, ent + 0x48u);
    int32_t  s2  = (int32_t)m_ld32(m, ent + 0x68u);

    float acc = 0.0f;
    if (s1 >= 0) {
        c->x[0] = (uint64_t)self;
        c->x[1] = (uint64_t)(uint32_t)s1;
#ifndef GAME_HOT_HLE_STANDALONE
        hle_game_02f49c30(c);
#else
        t17_call(c, 0x02f49c30ull, 0x02f492a0ull);
#endif
        acc = v_get_f32(c, 0) + 0.0f;
    }
    if (s2 >= 0) {
        c->x[0] = (uint64_t)self;
        c->x[1] = (uint64_t)(uint32_t)s2;
#ifndef GAME_HOT_HLE_STANDALONE
        hle_game_02f49c30(c);
#else
        t17_call(c, 0x02f49c30ull, 0x02f492b8ull);
#endif
        acc = acc + v_get_f32(c, 0);
    }

    cfg = m_ldp32(m, self + 0x10u);
    cnt = m_ld32(m, cfg + 0x1f0u);
    arr = m_ldp32(m, cfg + 0x1f8u);
    ent = (cnt > (uint32_t)cidx) ? (arr + (uint32_t)cidx * 0xb0u) : arr;
    float hi = m_ldf32(m, ent + 0xa8u);
    float lo = m_ldf32(m, ent + 0x88u);
    float cl = (acc > hi) ? hi : acc;
    return (acc < lo) ? lo : cl;
}

static void hle_game_02f49150(Cpu *c) {
    uint8_t *m      = c->mem;
    uint32_t self   = (uint32_t)c->x[0];
    uint32_t param  = (uint32_t)c->x[1];
    uint32_t flgptr = (uint32_t)c->x[2];
    float    weight = v_get_f32(c, 0);

    int32_t  bmap_idx = (int32_t)m_ld32(m, param + 0x48u);
    uint32_t bmap_cnt = m_ld32(m, self + 0x20u);
    uint32_t bmap_arr = m_ldp32(m, self + 0x28u);
    uint32_t bmap_ent = (bmap_cnt > (uint32_t)bmap_idx) ? (bmap_arr + ((uint32_t)bmap_idx << 2)) : bmap_arr;

    int16_t bone_a = (int16_t)m_ld16(m, bmap_ent + 0u);
    if (bone_a == -1) return;
    int16_t bone_b = (int16_t)m_ld16(m, bmap_ent + 2u);
    if (bone_b == -1) return;

    uint64_t saved_sp = c->sp;
    uint32_t frame    = (uint32_t)(saved_sp - 0xd0ull);
    c->sp = (uint64_t)frame;
    uint32_t sp_q     = frame + 0x00u;
    uint32_t sp_eul   = frame + 0x10u;
    uint32_t sp_qp    = frame + 0x20u;

    // 1. Position constraint (param+0x88 >= 0 && (*flgptr & 4))
    int32_t pos_idx = (int32_t)m_ld32(m, param + 0x88u);
    if (pos_idx >= 0 && (m_ld8(m, flgptr) & 4u) != 0u) {
        uint32_t cfg   = m_ldp32(m, self + 0x10u);
        uint32_t cnt   = m_ld32(m, cfg + 0x358u);
        uint32_t arr   = m_ldp32(m, cfg + 0x360u);
        uint32_t pdesc = (cnt > (uint32_t)pos_idx) ? (arr + (uint32_t)pos_idx * 0x290u) : arr;
        int32_t  mode  = (int32_t)m_ld32(m, pdesc + 0xe8u);
        uint32_t skel  = m_ldp32(m, self + 0x08u);

        T17QuatPos qp;
        if (mode == -2) {
            qp = m_ldqp(m, t17_skel_get_local(c, skel, bone_b, 0x02f49214ull));
        } else if (mode == -1) {
            qp = m_ldqp(m, t17_skel_get_world(c, skel, bone_b, 0x02f49224ull));
        } else {
            uint32_t rcnt = m_ld32(m, self + 0x20u);
            uint32_t rarr = m_ldp32(m, self + 0x28u);
            uint32_t rent = (rcnt > (uint32_t)mode) ? (rarr + ((uint32_t)mode << 2)) : rarr;
            int16_t  ra   = (int16_t)m_ld16(m, rent + 0u);
            int16_t  rb   = (int16_t)m_ld16(m, rent + 2u);
            if (ra == -1 || rb == -1) {
                c->sp = saved_sp;
                return;
            }
            uint32_t rxf = t17_skel_get_world(c, skel, rb, 0x02f49440ull);
            uint32_t bxf = t17_skel_get_world(c, skel, bone_b, 0x02f49450ull);
            t17_qp_inv_mul(c, sp_qp, rxf, bxf, 0x02f49460ull);
            qp = m_ldqp(m, sp_qp);
        }

        float bx = m_ldf32(m, pdesc + 0x48u);
        float by = m_ldf32(m, pdesc + 0x4cu);
        float bz = m_ldf32(m, pdesc + 0x50u);

        int32_t cx = (int32_t)m_ld32(m, pdesc + 0x228u);
        float   vx = (cx == -1) ? m_ldf32(m, pdesc + 0x168u) : t17_02f49150_eval_chan(c, m, self, cx);
        int32_t cy = (int32_t)m_ld32(m, pdesc + 0x248u);
        float   vy = (cy == -1) ? m_ldf32(m, pdesc + 0x188u) : t17_02f49150_eval_chan(c, m, self, cy);
        int32_t cz = (int32_t)m_ld32(m, pdesc + 0x268u);
        float   vz = (cz == -1) ? m_ldf32(m, pdesc + 0x1a8u) : t17_02f49150_eval_chan(c, m, self, cz);

        float tx = vx + bx, ty = vy + by, tz = vz + bz;
        if (weight == 1.0f) {
            qp.px = tx; qp.py = ty; qp.pz = tz;
        } else {
            qp.px = qp.px + (tx - qp.px) * weight;
            qp.py = qp.py + (ty - qp.py) * weight;
            qp.pz = qp.pz + (tz - qp.pz) * weight;
        }

        skel = m_ldp32(m, self + 0x08u);
        if (mode == -2) {
            m_stqp(m, sp_qp, qp);
            t17_skel_set_local(c, skel, bone_b, sp_qp, 0x02f494c8ull);
        } else {
            if (mode != -1) {
                uint32_t rcnt = m_ld32(m, self + 0x20u);
                uint32_t rarr = m_ldp32(m, self + 0x28u);
                uint32_t rent = (rcnt > (uint32_t)mode) ? (rarr + ((uint32_t)mode << 2)) : rarr;
                int16_t  rb   = (int16_t)m_ld16(m, rent + 2u);
                uint32_t rxf  = t17_skel_get_world(c, skel, rb, 0x02f4953cull);
                qp = t17_qp_mul(m_ldqp(m, rxf), qp);
            }
            m_stqp(m, sp_qp, qp);
            c->x[0] = (uint64_t)skel;
            c->x[1] = (uint64_t)(int64_t)bone_b;
            c->x[2] = (uint64_t)sp_qp;
            c->x[3] = 1ull;
            t17_call(c, 0x02f57d60ull, 0x02f49560ull);
        }
    }

    // 2. Rotation constraint (param+0xc8 >= 0 && (*flgptr & 8))
    int32_t rot_idx = (int32_t)m_ld32(m, param + 0xc8u);
    if (rot_idx >= 0 && (m_ld8(m, flgptr) & 8u) != 0u) {
        uint32_t cfg   = m_ldp32(m, self + 0x10u);
        uint32_t cnt   = m_ld32(m, cfg + 0x358u);
        uint32_t arr   = m_ldp32(m, cfg + 0x360u);
        uint32_t rdesc = (cnt > (uint32_t)rot_idx) ? (arr + (uint32_t)rot_idx * 0x290u) : arr;
        int32_t  mode  = (int32_t)m_ld32(m, rdesc + 0xe8u);
        uint32_t skel  = m_ldp32(m, self + 0x08u);

        T17QuatPos qp;
        if (mode == -2) {
            qp = m_ldqp(m, t17_skel_get_local(c, skel, bone_b, 0x02f495b8ull));
        } else if (mode == -1) {
            qp = m_ldqp(m, t17_skel_get_world(c, skel, bone_b, 0x02f495c8ull));
        } else {
            uint32_t rcnt = m_ld32(m, self + 0x20u);
            uint32_t rarr = m_ldp32(m, self + 0x28u);
            uint32_t rent = (rcnt > (uint32_t)mode) ? (rarr + ((uint32_t)mode << 2)) : rarr;
            int16_t  ra   = (int16_t)m_ld16(m, rent + 0u);
            int16_t  rb   = (int16_t)m_ld16(m, rent + 2u);
            if (ra == -1 || rb == -1) {
                c->sp = saved_sp;
                return;
            }
            uint32_t rxf = t17_skel_get_world(c, skel, rb, 0x02f497ecull);
            uint32_t bxf = t17_skel_get_world(c, skel, bone_b, 0x02f497fcull);
            t17_qp_inv_mul(c, sp_qp, rxf, bxf, 0x02f4980cull);
            qp = m_ldqp(m, sp_qp);
        }

        // Evaluate channels -> sp_eul: [0]=e1(y?), [4]=e2(z?), [8]=e0(x?) (exact offsets sp+0x18, sp+0x10, sp+0x14)
        int32_t c0 = (int32_t)m_ld32(m, rdesc + 0x1c8u);
        float   e0 = (c0 == -1) ? m_ldf32(m, rdesc + 0x108u) : t17_02f49150_eval_chan(c, m, self, c0);
        int32_t c1 = (int32_t)m_ld32(m, rdesc + 0x1e8u);
        float   e1 = (c1 == -1) ? m_ldf32(m, rdesc + 0x128u) : t17_02f49150_eval_chan(c, m, self, c1);
        int32_t c2 = (int32_t)m_ld32(m, rdesc + 0x208u);
        float   e2 = (c2 == -1) ? m_ldf32(m, rdesc + 0x148u) : t17_02f49150_eval_chan(c, m, self, c2);

        m_stf32(m, sp_eul + 0u, e1);
        m_stf32(m, sp_eul + 4u, e2);
        m_stf32(m, sp_eul + 8u, e0);

        c->x[0] = (uint64_t)sp_q;
        c->x[1] = (uint64_t)sp_eul;
        c->x[2] = (uint64_t)(rdesc + 0x98u);
        c->x[3] = (uint64_t)(rdesc + 0xc0u);
        c->x[4] = (uint64_t)(rdesc + 0x280u);
        t17_call(c, 0x02f59530ull, 0x02f49858ull);

        if ((c->x[0] & 1ull) != 0ull) {
            float s6  = m_ldf32(m, sp_q + 0u),  s5  = m_ldf32(m, sp_q + 4u);
            float s3  = m_ldf32(m, sp_q + 8u),  s2  = m_ldf32(m, sp_q + 12u);
            float s7  = m_ldf32(m, rdesc + 0x70u), s16 = m_ldf32(m, rdesc + 0x74u);
            float s0  = m_ldf32(m, rdesc + 0x78u), s1  = m_ldf32(m, rdesc + 0x7cu);

            // Exact quat mul rdesc.baseQ * sp_q (lines 453-492)
            float qw = (((s1 * s2 - s7 * s6) - s16 * s5) - s0 * s3);
            float qx = ((s2 * s7 + s1 * s6) + s16 * s3) - s5 * s0;
            float qy = (s6 * s0) + ((s2 * s16) + (s1 * s5 - s7 * s3));
            float qz = (s2 * s0) + ((s7 * s5 + s1 * s3) - s6 * s16);

            float len = t17_sqrt_f32(c, qz * qz + ((qw * qw + qx * qx) + qy * qy), 0x02f49a1cull);
            if (len > 0.0f) {
                float inv = 1.0f / len;
                qx = inv * qx; qy = inv * qy; qz = inv * qz; qw = inv * qw;
            }
            if (weight == 1.0f) {
                qp.qx = qx; qp.qy = qy; qp.qz = qz; qp.qw = qw;
            } else {
                float qa[4] = { qp.qx, qp.qy, qp.qz, qp.qw };
                float qb[4] = { qx, qy, qz, qw };
                float qr[4];
                t17_quat_slerp(c, qa, qb, weight, qr);
                qp.qx = qr[0]; qp.qy = qr[1]; qp.qz = qr[2]; qp.qw = qr[3];
            }
        }

        skel = m_ldp32(m, self + 0x08u);
        if (mode == -2) {
            m_stqp(m, sp_qp, qp);
            t17_skel_set_local(c, skel, bone_b, sp_qp, 0x02f49958ull);
        } else {
            if (mode != -1) {
                uint32_t rcnt = m_ld32(m, self + 0x20u);
                uint32_t rarr = m_ldp32(m, self + 0x28u);
                uint32_t rent = (rcnt > (uint32_t)mode) ? (rarr + ((uint32_t)mode << 2)) : rarr;
                int16_t  rb   = (int16_t)m_ld16(m, rent + 2u);
                uint32_t rxf  = t17_skel_get_world(c, skel, rb, 0x02f4997cull);
                qp = t17_qp_mul(m_ldqp(m, rxf), qp);
            }
            m_stqp(m, sp_qp, qp);
            c->x[0] = (uint64_t)skel;
            c->x[1] = (uint64_t)(int64_t)bone_b;
            c->x[2] = (uint64_t)sp_qp;
            c->x[3] = 1ull;
            t17_call(c, 0x02f57d60ull, 0x02f499a0ull);
        }
    }

    c->sp = saved_sp;
}

// ============================================================================
// 5b. 0x0305cf70: hclClothInstance pre-operator pass (230 insns + inlined 0x0305d310 & 0x03097240)
// 5c. 0x0305d5e0: hclClothInstance post-operator pass (155 insns + inlined 0x03097240 & 0x030971d0)
// 5d. 0x0311f850: hclSimulateOperator vertex normal recomputation (607 insns, 0-ULP)
// ============================================================================

static uint64_t t17_setup_scratch_0305d310(Cpu *c, uint32_t cloth_inst, uint32_t world, uint64_t scratch_ptr) {
    uint8_t *m = c->mem;
    uint32_t ms_key_va = m_ldp32(m, 0x0432a848u);
    uint64_t ms = t17_tls_get(c, m_ld16(m, ms_key_va), 0x0305d348ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t17_monitor_begin(c, ms, 0x039c05fbull, 0x0305d358ull);
    }

    int32_t  t_cnt = (int32_t)m_ld32(m, cloth_inst + 0x90u);
    int32_t  st_i  = (int32_t)m_ld32(m, cloth_inst + 0x134u);
    uint32_t ov_exec = 0u;
    if (t_cnt >= 1) {
        uint32_t t_arr = m_ldp32(m, cloth_inst + 0x88u);
        for (int32_t k = 0; k < t_cnt; k++) {
            uint32_t ent = t_arr + ((uint32_t)k << 4);
            if ((int32_t)m_ld32(m, ent) == st_i) {
                uint32_t tp = m_ldp32(m, ent + 8u);
                if (tp != 0u) {
                    ov_exec = m_ldp32(m, tp + 0x18u);
                }
                break;
            }
        }
    }

    uint32_t cd    = m_ldp32(m, cloth_inst + 0x18u);
    uint32_t state = m_ldp32(m, m_ldp32(m, cd + 0x60u) + ((uint32_t)(int64_t)st_i << 3));
    int32_t  n_ops = (int32_t)m_ld32(m, state + 0x28u);
    uint32_t max_temp = 0u;

    if (n_ops >= 1) {
        for (int32_t idx = 0; idx < n_ops; idx++) {
            if (ov_exec != 0u) {
                int32_t rep = (int32_t)m_ld32(m, m_ldp32(m, ov_exec + 0x18u) + ((uint32_t)idx << 2));
                if (rep < 1) {
                    continue;
                }
            }
            uint32_t cd_cur = m_ldp32(m, cloth_inst + 0x18u);
            int32_t  op_i   = (int32_t)m_ld32(m, m_ldp32(m, state + 0x20u) + ((uint32_t)idx << 2));
            uint32_t op     = m_ldp32(m, m_ldp32(m, cd_cur + 0x50u) + ((uint32_t)(int64_t)op_i << 3));
            uint64_t fn48   = m_ld64(m, m_ldp32(m, op) + 0x48u);
            uint32_t add0;
            if (__builtin_expect(fn48 == 0x0311c7b0ull || fn48 == 0x03120e40ull, 1)) {
                add0 = 0u;
            } else {
                c->x[0] = (uint64_t)op;
                c->x[1] = (uint64_t)world;
                c->x[2] = (uint64_t)cloth_inst;
                c->x[3] = scratch_ptr;
                t17_call(c, fn48, (ov_exec != 0u) ? 0x0305d40cull : 0x0305d470ull);
                add0 = (uint32_t)c->x[0];
            }
            scratch_ptr += (uint64_t)add0;

            uint64_t fn50 = m_ld64(m, m_ldp32(m, op) + 0x50u);
            uint32_t req1;
            if (__builtin_expect(fn50 == 0x0311c7c0ull, 1)) {
                req1 = 0u;
            } else {
                c->x[0] = (uint64_t)op;
                c->x[1] = (uint64_t)cloth_inst;
                t17_call(c, fn50, (ov_exec != 0u) ? 0x0305d424ull : 0x0305d488ull);
                req1 = (uint32_t)c->x[0];
            }
            if (req1 > max_temp) max_temp = req1;
            n_ops = (int32_t)m_ld32(m, state + 0x28u);
        }

        if (n_ops >= 1) {
            for (int32_t idx = 0; idx < n_ops; idx++) {
                if (ov_exec != 0u) {
                    int32_t rep = (int32_t)m_ld32(m, m_ldp32(m, ov_exec + 0x18u) + ((uint32_t)idx << 2));
                    if (rep < 1) {
                        continue;
                    }
                }
                uint32_t cd_cur = m_ldp32(m, cloth_inst + 0x18u);
                int32_t  op_i   = (int32_t)m_ld32(m, m_ldp32(m, state + 0x20u) + ((uint32_t)idx << 2));
                uint32_t op     = m_ldp32(m, m_ldp32(m, cd_cur + 0x50u) + ((uint32_t)(int64_t)op_i << 3));
                uint64_t fn58   = m_ld64(m, m_ldp32(m, op) + 0x58u);
                if (__builtin_expect(fn58 != 0x0311c7d0ull, 0)) {
                    c->x[0] = (uint64_t)op;
                    c->x[1] = (uint64_t)cloth_inst;
                    c->x[2] = scratch_ptr;
                    t17_call(c, fn58, (ov_exec != 0u) ? 0x0305d4e8ull : 0x0305d524ull);
                }
                n_ops = (int32_t)m_ld32(m, state + 0x28u);
            }
        }
    }

    uint32_t buf_list = (ov_exec == 0u) ? (state + 0x30u) : (ov_exec + 0x28u);
    scratch_ptr += (uint64_t)max_temp;
    int32_t n_bufs = (int32_t)m_ld32(m, buf_list + 8u);
    for (int32_t idx = 0; idx < n_bufs; idx++) {
        int32_t  b_idx = (int32_t)m_ld32(m, m_ldp32(m, buf_list) + ((uint32_t)idx << 4));
        uint32_t buf   = m_ldp32(m, m_ldp32(m, cloth_inst + 0x20u) + ((uint32_t)(int64_t)b_idx << 3));
        if (buf != 0u) {
            uint64_t fn28 = m_ld64(m, m_ldp32(m, buf) + 0x28u);
            c->x[0] = (uint64_t)buf;
            c->x[1] = scratch_ptr;
            t17_call(c, fn28, 0x0305d588ull);
            scratch_ptr = c->x[0];
            n_bufs = (int32_t)m_ld32(m, buf_list + 8u);
        }
    }

    ms = t17_tls_get(c, m_ld16(m, ms_key_va), 0x0305d5a8ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t17_monitor_end(c, ms, 0x0396dc87ull, 0x0305d5b8ull);
    }
    return scratch_ptr;
}

void hle_game_0305cf70(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t cloth_inst = (uint32_t)c->x[0];
    uint32_t ctx        = (uint32_t)c->x[1];

    uint32_t inst  = m_ldp32(m, ctx + 0x10u);
    int32_t  t_cnt = (int32_t)m_ld32(m, cloth_inst + 0x90u);
    uint32_t cd    = m_ldp32(m, inst + 0x18u);
    int32_t  st_i  = (int32_t)m_ld32(m, inst + 0x134u);

    uint32_t ov_exec = 0u;
    if (t_cnt >= 1) {
        uint32_t t_arr = m_ldp32(m, cloth_inst + 0x88u);
        for (int32_t k = 0; k < t_cnt; k++) {
            uint32_t ent = t_arr + ((uint32_t)k << 4);
            if ((int32_t)m_ld32(m, ent) == st_i) {
                uint32_t tp = m_ldp32(m, ent + 8u);
                if (tp != 0u) {
                    ov_exec = m_ldp32(m, tp + 0x18u);
                }
                break;
            }
        }
    }

    uint32_t state = m_ldp32(m, m_ldp32(m, cd + 0x60u) + ((uint32_t)(int64_t)st_i << 3));
    uint32_t ms_key_va = m_ldp32(m, 0x0432a848u);

    if (__builtin_expect(m_ld8(m, cd + 0x90u) != 0u, 0)) {
        uint64_t ms0 = t17_tls_get(c, m_ld16(m, ms_key_va), 0x0305d01cull);
        if (ms0 != 0ull) {
            c->x[0] = ms0;
            c->x[1] = 0x0394a930ull;
            t17_call(c, 0x02fb8100ull, 0x0305d02cull);
        }
        uint64_t ms1 = t17_tls_get(c, m_ld16(m, ms_key_va), 0x0305d034ull);
        if (ms1 != 0ull) {
            c->x[0] = ms1;
            t17_call(c, 0x02fb8130ull, 0x0305d03cull);
        }
    }

    m_st32(m, ctx + 0x24u, 0u);
    uint32_t buf_list = (ov_exec == 0u) ? (state + 0x30u) : (ov_exec + 0x28u);

    uint64_t ms = t17_tls_get(c, m_ld16(m, ms_key_va), 0x0305d060ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t17_monitor_begin(c, ms, 0x039b4944ull, 0x0305d070ull);
    }

    int32_t n_bufs = (int32_t)m_ld32(m, buf_list + 8u);
    for (int32_t idx = 0; idx < n_bufs; idx++) {
        uint32_t ent        = m_ldp32(m, buf_list) + ((uint32_t)idx << 4);
        int32_t  b_idx      = (int32_t)m_ld32(m, ent);
        int32_t  shadow_idx = (int32_t)m_ld32(m, ent + 0xcu);
        uint32_t bufs_arr   = m_ldp32(m, m_ldp32(m, ctx + 0x10u) + 0x20u);
        uint32_t buf        = m_ldp32(m, bufs_arr + ((uint32_t)(int64_t)b_idx << 3));

        if (m_ld8(m, ctx + 0x20u) != 0u) {
            uint64_t fn30 = m_ld64(m, m_ldp32(m, buf) + 0x30u);
            c->x[0] = (uint64_t)buf;
            c->x[1] = (uint64_t)(ent + 4u);
            t17_call(c, fn30, 0x0305d134ull);
        }

        if (shadow_idx != b_idx) {
            uint32_t bufs_arr2 = m_ldp32(m, m_ldp32(m, ctx + 0x10u) + 0x20u);
            uint32_t sbuf      = m_ldp32(m, bufs_arr2 + ((uint32_t)(int64_t)shadow_idx << 3));
            m_st32(m, buf + 0x110u, (uint32_t)shadow_idx);

            // Copy [0xd0..0x10f] then [0x90..0xcf] (matches exact ARM64 q0 loads/stores)
            memcpy(m + sbuf + 0xd0u, m + buf + 0xd0u, 0x40u);
            memcpy(m + sbuf + 0x90u, m + buf + 0x90u, 0x40u);

            if (m_ld32(m, sbuf + 0x38u) == 0u) {
                uint64_t v0 = m_ld64(m, buf + 0x30u);
                uint64_t v1 = m_ld64(m, buf + 0x36u);
                m_st64(m, sbuf + 0x36u, v1);
                m_st64(m, sbuf + 0x30u, v0);
            }
            if (m_ld32(m, sbuf + 0x20u) == 0u) {
                memcpy(m + sbuf + 0x18u, m + buf + 0x18u, 20u);
            }
            if (m_ld32(m, sbuf + 0x48u) == 0u) {
                memcpy(m + sbuf + 0x40u, m + buf + 0x40u, 20u);
            }
            if (m_ld32(m, sbuf + 0x60u) == 0u) {
                memcpy(m + sbuf + 0x58u, m + buf + 0x58u, 20u);
            }
            if (m_ld32(m, sbuf + 0x78u) == 0u) {
                memcpy(m + sbuf + 0x70u, m + buf + 0x70u, 20u);
            }
        }
        n_bufs = (int32_t)m_ld32(m, buf_list + 8u);
    }

    ms = t17_tls_get(c, m_ld16(m, ms_key_va), 0x0305d1d4ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t17_monitor_end(c, ms, 0x0396dc87ull, 0x0305d1e4ull);
    }

    int32_t n_xfs = (int32_t)m_ld32(m, state + 0x48u);
    for (int32_t idx = 0; idx < n_xfs; idx++) {
        if (m_ld8(m, ctx + 0x20u) != 0u) {
            uint32_t ent    = m_ldp32(m, state + 0x40u) + ((uint32_t)idx << 5);
            int32_t  xf_idx = (int32_t)m_ld32(m, ent);
            uint32_t xf     = m_ldp32(m, m_ldp32(m, m_ldp32(m, ctx + 0x10u) + 0x30u) + ((uint32_t)(int64_t)xf_idx << 3));
            uint64_t fn20   = m_ld64(m, m_ldp32(m, xf) + 0x20u);
            c->x[0] = (uint64_t)xf;
            c->x[1] = (uint64_t)(ent + 8u);
            t17_call(c, fn20, 0x0305d228ull);
            n_xfs = (int32_t)m_ld32(m, state + 0x48u);
        }
    }

    uint32_t world = m_ldp32(m, ctx + 8u);
    if ((int32_t)m_ld32(m, world + 0xe8u) > 0) {
        (void)t17_setup_scratch_0305d310(c, cloth_inst, world, m_ld64(m, ctx + 0x18u));
    }

    ms = t17_tls_get(c, m_ld16(m, ms_key_va), 0x0305d264ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t17_monitor_begin(c, ms, 0x0396e8e7ull, 0x0305d274ull);
    }

    int32_t n_ops = (int32_t)m_ld32(m, state + 0x28u);
    for (int32_t idx = 0; idx < n_ops; idx++) {
        int32_t  op_i  = (int32_t)m_ld32(m, m_ldp32(m, state + 0x20u) + ((uint32_t)idx << 2));
        uint32_t op    = m_ldp32(m, m_ldp32(m, m_ldp32(m, m_ldp32(m, ctx + 0x10u) + 0x18u) + 0x50u) + ((uint32_t)(int64_t)op_i << 3));
        uint64_t fn20  = m_ld64(m, m_ldp32(m, op) + 0x20u);
        if (__builtin_expect(fn20 != 0x0311c790ull, 0)) {
            c->x[0] = (uint64_t)op;
            c->x[1] = (uint64_t)ctx;
            t17_call(c, fn20, 0x0305d2acull);
        }
        n_ops = (int32_t)m_ld32(m, state + 0x28u);
    }

    ms = t17_tls_get(c, m_ld16(m, ms_key_va), 0x0305d2c4ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t17_monitor_end(c, ms, 0x0396dc87ull, c->x[30]);
    }
}

void hle_game_0305d5e0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t ctx = (uint32_t)c->x[1];

    uint32_t inst  = m_ldp32(m, ctx + 0x10u);
    uint32_t cd    = m_ldp32(m, inst + 0x18u);
    int32_t  st_i  = (int32_t)m_ld32(m, inst + 0x134u);
    uint32_t state = m_ldp32(m, m_ldp32(m, cd + 0x60u) + ((uint32_t)(int64_t)st_i << 3));
    m_st32(m, inst + 0x60u, m_ld32(m, ctx + 0x24u));

    uint32_t ms_key_va = m_ldp32(m, 0x0432a848u);
    uint64_t ms = t17_tls_get(c, m_ld16(m, ms_key_va), 0x0305d628ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t17_monitor_begin(c, ms, 0x039a551cull, 0x0305d638ull);
    }

    int32_t n_bufs = (int32_t)m_ld32(m, state + 0x38u);
    for (int32_t idx = 0; idx < n_bufs; idx++) {
        uint32_t ent        = m_ldp32(m, state + 0x30u) + ((uint32_t)idx << 4);
        int32_t  b_idx      = (int32_t)m_ld32(m, ent);
        int32_t  shadow_idx = (int32_t)m_ld32(m, ent + 0xcu);

        if (m_ld8(m, ctx + 0x20u) != 0u) {
            uint32_t buf  = m_ldp32(m, m_ldp32(m, m_ldp32(m, ctx + 0x10u) + 0x20u) + ((uint32_t)(int64_t)b_idx << 3));
            uint64_t fn38 = m_ld64(m, m_ldp32(m, buf) + 0x38u);
            c->x[0] = (uint64_t)buf;
            t17_call(c, fn38, 0x0305d6dcull);
        }

        uint32_t bufs_arr = m_ldp32(m, m_ldp32(m, ctx + 0x10u) + 0x20u);
        uint32_t buf      = m_ldp32(m, bufs_arr + ((uint32_t)(int64_t)b_idx << 3));
        m_st32(m, buf + 0x110u, (uint32_t)b_idx);

        if (b_idx != shadow_idx) {
            uint32_t sbuf = m_ldp32(m, bufs_arr + ((uint32_t)(int64_t)shadow_idx << 3));
            if (m_ld64(m, sbuf + 0x30u) == m_ld64(m, buf + 0x30u)) m_st32(m, sbuf + 0x38u, 0u);
            if (m_ld64(m, sbuf + 0x18u) == m_ld64(m, buf + 0x18u)) m_st32(m, sbuf + 0x20u, 0u);
            if (m_ld64(m, sbuf + 0x40u) == m_ld64(m, buf + 0x40u)) m_st32(m, sbuf + 0x48u, 0u);
            if (m_ld64(m, sbuf + 0x58u) == m_ld64(m, buf + 0x58u)) m_st32(m, sbuf + 0x60u, 0u);
            if (m_ld64(m, sbuf + 0x70u) == m_ld64(m, buf + 0x70u)) m_st32(m, sbuf + 0x78u, 0u);
        }
        n_bufs = (int32_t)m_ld32(m, state + 0x38u);
    }

    ms = t17_tls_get(c, m_ld16(m, ms_key_va), 0x0305d770ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t17_monitor_end(c, ms, 0x0396dc87ull, 0x0305d780ull);
    }

    if (m_ld8(m, ctx + 0x20u) != 0u) {
        int32_t n_xfs = (int32_t)m_ld32(m, state + 0x48u);
        for (int32_t idx = 0; idx < n_xfs; idx++) {
            int32_t  xf_idx = (int32_t)m_ld32(m, m_ldp32(m, state + 0x40u) + ((uint32_t)idx << 5));
            uint32_t xf     = m_ldp32(m, m_ldp32(m, m_ldp32(m, ctx + 0x10u) + 0x30u) + ((uint32_t)(int64_t)xf_idx << 3));
            uint64_t fn28   = m_ld64(m, m_ldp32(m, xf) + 0x28u);
            c->x[0] = (uint64_t)xf;
            t17_call(c, fn28, 0x0305d7bcull);
            n_xfs = (int32_t)m_ld32(m, state + 0x48u);
        }
    }

    uint32_t world = m_ldp32(m, ctx + 8u);
    if ((int32_t)m_ld32(m, world + 0xe8u) > 0) {
        ms = t17_tls_get(c, m_ld16(m, ms_key_va), 0x0305d7e8ull);
        if (__builtin_expect(ms != 0ull, 0)) {
            t17_monitor_begin(c, ms, 0x03955123ull, 0x0305d7f8ull);
        }
        uint64_t scr_ptr = m_ld64(m, ctx + 0x18u);
        uint32_t mtx_va  = world + 0x100u;
        t17_lock_mutex(c, mtx_va, 0x030971f4ull);
        int32_t n_scr = (int32_t)m_ld32(m, world + 0xe8u);
        if (n_scr >= 1) {
            uint32_t scr_arr = m_ldp32(m, world + 0xe0u);
            for (int32_t k = 0; k < n_scr; k++) {
                if (m_ld64(m, scr_arr + ((uint32_t)k << 3)) == scr_ptr) {
                    m_st8(m, m_ldp32(m, world + 0xf0u) + (uint32_t)k, 0u);
                    break;
                }
            }
        }
        t17_unlock_mutex(c, mtx_va, 0x0305d804ull);
        m_st64(m, ctx + 0x18u, 0ull);

        ms = t17_tls_get(c, m_ld16(m, ms_key_va), 0x0305d810ull);
        if (__builtin_expect(ms != 0ull, 0)) {
            t17_monitor_end(c, ms, 0x0396dc87ull, c->x[30]);
        }
    }
}

static void hle_game_0311f850_nb(Cpu *c, ClothNativeBuf *nb) {
    uint8_t *m = c->mem;
    uint32_t sim_data  = (uint32_t)c->x[1];
    uint32_t ms_key_va = m_ldp32(m, 0x0432a848u);

    uint64_t ms = t17_tls_get(c, m_ld16(m, ms_key_va), 0x0311f894ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t17_monitor_begin(c, ms, 0x03963bdeull, 0x0311f8a4ull);
    }

    uint32_t setup   = m_ldp32(m, sim_data + 0x18u);
    uint32_t pos_va  = m_ldp32(m, sim_data + 0x20u);
    uint32_t norm_va = m_ldp32(m, sim_data + 0x40u);
    int32_t  n_idx   = (int32_t)m_ld32(m, setup + 0x168u);
    int32_t  n_tris  = n_idx / 3;
    int32_t  n_verts = (int32_t)m_ld32(m, setup + 0x48u);

    uint32_t idx_va   = m_ldp32(m, setup + 0x160u);
    uint32_t flips_va = m_ldp32(m, setup + 0x170u);
    int32_t  n_blocks = (n_idx >= 24) ? (n_tris >> 3) : 0;
    int32_t  rem      = n_tris & 7;
    int32_t  total    = (n_blocks << 3) + rem;

    // Native-endian + Paired-Singles fast path reusing nb->pos[] and dead nb->prev[] (zero extra stack!)
    if (nb != NULL && nb->valid &&
        nb->pos_base == pos_va &&
        n_verts >= 1 && (uint32_t)n_verts == nb->num_parts &&
        (uint32_t)n_verts <= CLOTH_NBUF_MAX &&
        pos_va != norm_va) {
        const uint32_t u_verts = (uint32_t)n_verts;
        int all_in_bounds = 1;
        uint32_t chk_idx = idx_va;
        for (int32_t t = 0; t < total; t++, chk_idx += 6u) {
            uint32_t a = (uint32_t)m_ld16(m, chk_idx + 0u);
            uint32_t b = (uint32_t)m_ld16(m, chk_idx + 2u);
            uint32_t d = (uint32_t)m_ld16(m, chk_idx + 4u);
            if (__builtin_expect(a >= u_verts || b >= u_verts || d >= u_verts, 0)) {
                all_in_bounds = 0;
                break;
            }
        }
        if (__builtin_expect(all_in_bounds, 1)) {
            nb->valid = 0u; // nb->prev[] is repurposed as native normal accumulator after final flush
            const T17Vec4 *pos_nb  = nb->pos;
            T17Vec4       *norm_nb = nb->prev;
            memset(norm_nb, 0, (size_t)u_verts * sizeof(T17Vec4));

            uint32_t cur_idx = idx_va;
#ifdef __WIIU__
            if (__builtin_expect((((uintptr_t)pos_nb) & 7u) == 0u &&
                                 (((uintptr_t)norm_nb) & 7u) == 0u, 1)) {
                for (int32_t t = 0; t < total; t++, cur_idx += 6u) {
                    uint32_t i0 = (uint32_t)m_ld16(m, cur_idx + 0u);
                    uint32_t i1 = (uint32_t)m_ld16(m, cur_idx + 2u);
                    uint32_t i2 = (uint32_t)m_ld16(m, cur_idx + 4u);

                    uint32_t fbyte = (uint32_t)m_ld8(m, flips_va + (uint32_t)(t >> 3));
                    uint32_t fbit  = (fbyte >> (7u - ((uint32_t)t & 7u))) & 1u;
                    float    scale = (fbit != 0u) ? -6.0f : 1.0f;

                    double p0a, p0b, p1a, p1b, p2a, p2b, e1a, e1b, e2a, e2b, t0, t1, cxy, czw;
                    __asm__ volatile(
                        "psq_l      %[p0a],  0(%[p0]), 0, 0\n\t"
                        "psq_l      %[p0b],  8(%[p0]), 0, 0\n\t"
                        "psq_l      %[p1a],  0(%[p1]), 0, 0\n\t"
                        "psq_l      %[p1b],  8(%[p1]), 0, 0\n\t"
                        "psq_l      %[p2a],  0(%[p2]), 0, 0\n\t"
                        "psq_l      %[p2b],  8(%[p2]), 0, 0\n\t"
                        "ps_sub     %[e1a],  %[p1a],  %[p0a]\n\t"
                        "ps_sub     %[e1b],  %[p1b],  %[p0b]\n\t"
                        "ps_sub     %[e2a],  %[p2a],  %[p0a]\n\t"
                        "ps_sub     %[e2b],  %[p2b],  %[p0b]\n\t"
                        // cxy = { e1y*e2z - e1z*e2y, e1z*e2x - e1x*e2z }
                        "ps_merge10 %[t0],   %[e1a],  %[e1b]\n\t"
                        "ps_merge00 %[t1],   %[e2b],  %[e2a]\n\t"
                        "ps_mul     %[cxy],  %[t0],   %[t1]\n\t"
                        "ps_merge00 %[t0],   %[e1b],  %[e1a]\n\t"
                        "ps_merge10 %[t1],   %[e2a],  %[e2b]\n\t"
                        "ps_mul     %[t0],   %[t0],   %[t1]\n\t"
                        "ps_sub     %[cxy],  %[cxy],  %[t0]\n\t"
                        // czw = { e1x*e2y - e1y*e2x, cx }
                        "ps_merge10 %[t0],   %[e2a],  %[e2a]\n\t"
                        "ps_mul     %[t0],   %[e1a],  %[t0]\n\t"
                        "ps_merge11 %[t1],   %[t0],   %[t0]\n\t"
                        "ps_sub     %[t0],   %[t0],   %[t1]\n\t"
                        "ps_merge00 %[czw],  %[t0],   %[cxy]\n\t"
                        // Scale by 1.0f or -6.0f
                        "ps_muls0   %[cxy],  %[cxy],  %[sc]\n\t"
                        "ps_muls0   %[czw],  %[czw],  %[sc]\n\t"
                        // Accumulate into norm_nb[i0], norm_nb[i1], norm_nb[i2]
                        "psq_l      %[t0],   0(%[n0]), 0, 0\n\t"
                        "psq_l      %[t1],   8(%[n0]), 0, 0\n\t"
                        "ps_add     %[t0],   %[t0],   %[cxy]\n\t"
                        "ps_add     %[t1],   %[t1],   %[czw]\n\t"
                        "psq_st     %[t0],   0(%[n0]), 0, 0\n\t"
                        "psq_st     %[t1],   8(%[n0]), 0, 0\n\t"
                        "psq_l      %[t0],   0(%[n1]), 0, 0\n\t"
                        "psq_l      %[t1],   8(%[n1]), 0, 0\n\t"
                        "ps_add     %[t0],   %[t0],   %[cxy]\n\t"
                        "ps_add     %[t1],   %[t1],   %[czw]\n\t"
                        "psq_st     %[t0],   0(%[n1]), 0, 0\n\t"
                        "psq_st     %[t1],   8(%[n1]), 0, 0\n\t"
                        "psq_l      %[t0],   0(%[n2]), 0, 0\n\t"
                        "psq_l      %[t1],   8(%[n2]), 0, 0\n\t"
                        "ps_add     %[t0],   %[t0],   %[cxy]\n\t"
                        "ps_add     %[t1],   %[t1],   %[czw]\n\t"
                        "psq_st     %[t0],   0(%[n2]), 0, 0\n\t"
                        "psq_st     %[t1],   8(%[n2]), 0, 0\n\t"
                        : [p0a] "=&f"(p0a), [p0b] "=&f"(p0b),
                          [p1a] "=&f"(p1a), [p1b] "=&f"(p1b),
                          [p2a] "=&f"(p2a), [p2b] "=&f"(p2b),
                          [e1a] "=&f"(e1a), [e1b] "=&f"(e1b),
                          [e2a] "=&f"(e2a), [e2b] "=&f"(e2b),
                          [t0] "=&f"(t0), [t1] "=&f"(t1),
                          [cxy] "=&f"(cxy), [czw] "=&f"(czw)
                        : [p0] "b"(&pos_nb[i0]), [p1] "b"(&pos_nb[i1]), [p2] "b"(&pos_nb[i2]),
                          [n0] "b"(&norm_nb[i0]), [n1] "b"(&norm_nb[i1]), [n2] "b"(&norm_nb[i2]),
                          [sc] "f"(scale)
                        : "memory"
                    );
                }

                for (uint32_t vi = 0u; vi < u_verts; vi++) {
                    float d2;
                    {
                        double nxy, nzw;
                        __asm__ volatile(
                            "psq_l   %[nxy], 0(%[np]), 0, 0\n\t"
                            "psq_l   %[nzw], 8(%[np]), 0, 0\n\t"
                            "ps_mul  %[nxy], %[nxy],   %[nxy]\n\t"
                            "ps_mul  %[nzw], %[nzw],   %[nzw]\n\t"
                            "ps_sum0 %[nxy], %[nxy],   %[nxy], %[nxy]\n\t"
                            "ps_add  %[d2],  %[nxy],   %[nzw]\n\t"
                            : [nxy] "=&f"(nxy), [nzw] "=&f"(nzw),
                              [d2]  "=&f"(d2)
                            : [np] "b"(&norm_nb[vi]), "m"(norm_nb[vi])
                        );
                    }
                    float inv = t17_arm_rsqrt1_safe(d2);
                    {
                        double nxy, nzw;
                        __asm__ volatile(
                            "psq_l    %[nxy], 0(%[np]), 0, 0\n\t"
                            "psq_l    %[nzw], 8(%[np]), 0, 0\n\t"
                            "ps_muls0 %[nxy], %[nxy], %[iv]\n\t"
                            "ps_muls0 %[nzw], %[nzw], %[iv]\n\t"
                            "psq_st   %[nxy], 0(%[np]), 0, 0\n\t"
                            "psq_st   %[nzw], 8(%[np]), 0, 0\n\t"
                            : [nxy] "=&f"(nxy), [nzw] "=&f"(nzw), "+m"(norm_nb[vi])
                            : [iv] "f"(inv), [np] "b"(&norm_nb[vi])
                        );
                    }
                }
                const t17_u32a *nu = (const t17_u32a *)norm_nb;
                uint8_t *dst = m + norm_va;
                for (uint32_t k = 0u; k < (u_verts << 2); k++) {
                    le_st32(dst + (k << 2), nu[k]);
                }
            } else
#endif
            {
                for (int32_t t = 0; t < total; t++, cur_idx += 6u) {
                    uint32_t i0 = (uint32_t)m_ld16(m, cur_idx + 0u);
                    uint32_t i1 = (uint32_t)m_ld16(m, cur_idx + 2u);
                    uint32_t i2 = (uint32_t)m_ld16(m, cur_idx + 4u);

                    T17Vec4 p0 = pos_nb[i0];
                    T17Vec4 p1 = pos_nb[i1];
                    T17Vec4 p2 = pos_nb[i2];

                    float e1x = p1.x - p0.x, e1y = p1.y - p0.y, e1z = p1.z - p0.z;
                    float e2x = p2.x - p0.x, e2y = p2.y - p0.y, e2z = p2.z - p0.z;

                    float cx = (e1y * e2z) - (e1z * e2y);
                    float cy = (e1z * e2x) - (e1x * e2z);
                    float cz = (e1x * e2y) - (e1y * e2x);

                    uint32_t fbyte = (uint32_t)m_ld8(m, flips_va + (uint32_t)(t >> 3));
                    uint32_t fbit  = (fbyte >> (7u - ((uint32_t)t & 7u))) & 1u;
                    float    scale = (fbit != 0u) ? -6.0f : 1.0f;

                    T17Vec4 fn = { cx * scale, cy * scale, cz * scale, cx * scale };
                    norm_nb[i0] = v4_add(norm_nb[i0], fn);
                    norm_nb[i1] = v4_add(norm_nb[i1], fn);
                    norm_nb[i2] = v4_add(norm_nb[i2], fn);
                }
                for (uint32_t vi = 0u; vi < u_verts; vi++) {
                    T17Vec4 n   = norm_nb[vi];
                    float   d2  = ((n.x * n.x) + (n.y * n.y)) + (n.z * n.z);
                    float   inv = t17_arm_rsqrt1_safe(d2);
                    T17Vec4 out = { n.x * inv, n.y * inv, n.z * inv, n.w * inv };
                    m_stv4(m, norm_va + (vi << 4), out);
                }
            }

            ms = t17_tls_get(c, m_ld16(m, ms_key_va), 0x03120160ull);
            if (__builtin_expect(ms != 0ull, 0)) {
                t17_monitor_end(c, ms, 0x0396dc87ull, c->x[30]);
            }
            return;
        }
    }

    if (n_verts >= 1) {
        memset(m + norm_va, 0, (size_t)(uint32_t)n_verts << 4);
    }

    uint32_t cur_idx = idx_va;
    for (int32_t t = 0; t < total; t++, cur_idx += 6u) {
        uint32_t i0 = (uint32_t)m_ld16(m, cur_idx + 0u) << 4;
        uint32_t i1 = (uint32_t)m_ld16(m, cur_idx + 2u) << 4;
        uint32_t i2 = (uint32_t)m_ld16(m, cur_idx + 4u) << 4;

        T17Vec4 p0 = m_ldv4(m, pos_va + i0);
        T17Vec4 p1 = m_ldv4(m, pos_va + i1);
        T17Vec4 p2 = m_ldv4(m, pos_va + i2);

        float e1x = p1.x - p0.x, e1y = p1.y - p0.y, e1z = p1.z - p0.z;
        float e2x = p2.x - p0.x, e2y = p2.y - p0.y, e2z = p2.z - p0.z;

        // Exact NEON cross product with w = cross.x (ext #4 + mov d[1], v0.d[0])
        float cx = (e1y * e2z) - (e1z * e2y);
        float cy = (e1z * e2x) - (e1x * e2z);
        float cz = (e1x * e2y) - (e1y * e2x);

        uint32_t fbyte = (uint32_t)m_ld8(m, flips_va + (uint32_t)(t >> 3));
        uint32_t fbit  = (fbyte >> (7u - ((uint32_t)t & 7u))) & 1u;
        float    scale = (fbit != 0u) ? -6.0f : 1.0f;

        T17Vec4 fn = { cx * scale, cy * scale, cz * scale, cx * scale };

        T17Vec4 n0 = m_ldv4(m, norm_va + i0);
        m_stv4(m, norm_va + i0, v4_add(n0, fn));
        T17Vec4 n1 = m_ldv4(m, norm_va + i1);
        m_stv4(m, norm_va + i1, v4_add(n1, fn));
        T17Vec4 n2 = m_ldv4(m, norm_va + i2);
        m_stv4(m, norm_va + i2, v4_add(n2, fn));
    }

    for (int32_t vi = 0; vi < n_verts; vi++) {
        uint32_t off = norm_va + ((uint32_t)vi << 4);
        T17Vec4  n   = m_ldv4(m, off);
        float    d2  = ((n.x * n.x) + (n.y * n.y)) + (n.z * n.z);
        float    inv = t17_arm_rsqrt1_safe(d2);
        T17Vec4  out = { n.x * inv, n.y * inv, n.z * inv, n.w * inv };
        m_stv4(m, off, out);
    }

    ms = t17_tls_get(c, m_ld16(m, ms_key_va), 0x03120160ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t17_monitor_end(c, ms, 0x0396dc87ull, c->x[30]);
    }
}

void hle_game_0311f850(Cpu *c) {
    hle_game_0311f850_nb(c, NULL);
}

// ============================================================================
// Registration table
// ============================================================================

static const GameHotHleEntry g_game_hot_hle_t17_cloth_table[] = {
    { 0x03139f40u, hle_game_03139f40, "game_03139f40_hcl_capsule_collide" },
    { 0x0311eda0u, hle_game_0311eda0, "game_0311eda0_hcl_simulate_op" },
    { 0x030c35e0u, hle_game_030c35e0, "game_030c35e0_hcl_link_solve" },
    { 0x03097330u, hle_game_03097330, "game_03097330_hcl_world_step" },
    { 0x0318a350u, hle_game_0318a350, "game_0318a350_hcl_mesh_deform_wrap" },
    { 0x030a3da0u, hle_game_030a3da0, "game_030a3da0_hcl_bone_skin_wrap" },
    { 0x030b20f0u, hle_game_030b20f0, "game_030b20f0_hcl_obj_skin_wrap" },
    { 0x0305cf70u, hle_game_0305cf70, "game_0305cf70_hcl_inst_pre_op" },
    { 0x0305d5e0u, hle_game_0305d5e0, "game_0305d5e0_hcl_inst_post_op" },
    { 0x0311f850u, hle_game_0311f850, "game_0311f850_hcl_recompute_normals" },
#ifdef GAME_HOT_HLE_STANDALONE
    { 0x01c8e620u, hle_game_01c8e620, "game_01c8e620_actor_sight_sensor" },
    { 0x02f449b0u, hle_game_02f449b0, "game_02f449b0_phive_ik_spring" },
    { 0x02f49150u, hle_game_02f49150, "game_02f49150_phive_constraint" },
#endif
};

const GameHotHleEntry *game_hot_hle_t17_cloth_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t17_cloth_table) /
                                sizeof(g_game_hot_hle_t17_cloth_table[0]));
    }
    return g_game_hot_hle_t17_cloth_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t17_cloth_register(void) {
    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t17_cloth_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
