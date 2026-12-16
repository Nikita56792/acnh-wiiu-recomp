// Native C HLE implementations of Tier-25 ACNH v1.0.0 Core 1 Havok/Phive & grp hotspots:
//   Cluster 1 — Havok / Phive (DAY1_FREE_ROAM top remaining un-HLE'd hotspots):
//     1.  0x03085a30: hclCollider::setTransformAndVelocity (133 insns, 1.92% self — #1 un-HLE'd!)
//         - Inlines 0x02f833d0 (48-byte mat33 copy), 0x02f831a0 (mat33->quat), 0x02f82b30/0x02f820e0
//         - Exact AArch64 frsqrte/frsqrts 2-step NR for optional quat normalization & axis normalization
//     2.  0x02a10870: sead::Quatf::slerpTo (88 insns, 0.50% pc, pure FP math + acosf/sinf)
//     3.  0x02f51670: Phive skeleton bone SLERP/damping loop (142 insns, 0.40% peak self)
//         - Inlines 0x0298b440 (sead::Mathf::exp), 0x0298b4b0 (sead::Mathf::log), and 0x02a10870
//         - ZERO guest calls!
//     4.  0x02f59220: Phive LookAt/Aim swing-twist decomposition (194 insns, 0.27-0.40% self)
//         - Pure FP math + sqrtf/atan2f/acosf, ZERO guest calls!
//     5.  0x02f4a330: Phive Aim-constraint wrapper (80 insns, 0.11-0.30% self)
//         - Inlines 0x02a3bbb0 (sead::Quatf::fromMatrix, 84 insns) + calls 0x02f59220 in C
//     6.  0x02f2f640 (+ 2-insn thunk 0x02f2bb50): Phive anim table SafeString lookup (+0x10/+0x12)
//         - 90 insns (0.13% self + 0.19% pc); fast-paths 0x010019c0/0x02990780 to ZERO guest calls
//     7.  0x02f2f4d0 (+ 2-insn thunk 0x02f2bb40): Phive anim table SafeString lookup (+0x08/+0x0a)
//         - 90 insns (0.14% pc); shares exact inline template with 0x02f2f640
//     8.  0x02f46fa0: Phive bone world-space point transform q*v*conj(q)+pos (77 insns, 0.11% self)
//     9.  0x02f57a20: Phive skeleton bone reset loop (39 insns, direct-calls hle_game_02f57270)
//   Cluster 2 — grp (Player / NPC / Actor / Component buckets, 6.08 ms):
//     10. 0x0102e470: grp Actor movement/velocity/heading step (62 insns, 0.30% self)
//         - Inlines 0x01047130, 0x0101c780/0x0101c520/0x0298b400, 0x0101d7b0/0x0101c640 -> ZERO calls!
//     11. 0x017d8270: grp Player/NPC ground-aligned attach matrix solver (260 insns, 0.34% self)
//         - Inlines 0x0101c780/0x0298b400, direct-calls hle_game_017bccf0 (t19_p1), exact fmaf() for fmla
//
// All 13 registered addresses are 100% disjoint from t1..t24, acnh_perf_hooks.c, and loader.c.
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// FP contraction is disabled so separate ARM64 fmul+fadd/fsub stay 0-ULP bit-exact.
// ZERO lwarx/stwcx. and ZERO __thread emitted in this TU.
// All callee-saved guest registers (x[19]..x[29], x[30], v[8]..v[15], sp) are strictly preserved.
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
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "rt.h"
extern void hle_game_02f57270(Cpu *c);
extern void hle_game_017bccf0(Cpu *c);
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

#ifdef __WIIU__
extern float __ieee754_sqrtf(float);
static inline float t25_sqrtf_hw(float x) { return __ieee754_sqrtf(x); }
#else
static inline float t25_sqrtf_hw(float x) { return sqrtf(x); }
#endif

// ============================================================================
// Common endian-safe memory, FP bitcast, AArch64 FP, and dispatch helpers
// ============================================================================

ACNH_ALWAYS_INLINE uint8_t  m_ld8(const uint8_t *m, uint32_t a)   { return le_ld8(m + a); }
ACNH_ALWAYS_INLINE uint16_t m_ld16(const uint8_t *m, uint32_t a)  { return le_ld16(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ld32(const uint8_t *m, uint32_t a)  { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE uint64_t m_ld64(const uint8_t *m, uint32_t a)  { return le_ld64(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ldp32(const uint8_t *m, uint32_t a) { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE float    m_ldf32(const uint8_t *m, uint32_t a) { return le_ldf32(m + a); }

ACNH_ALWAYS_INLINE void m_st8(uint8_t *m, uint32_t a, uint8_t v)   { le_st8(m + a, v); }
ACNH_ALWAYS_INLINE void m_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32(m + a, v); }
ACNH_ALWAYS_INLINE void m_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64(m + a, v); }
ACNH_ALWAYS_INLINE void m_stf32(uint8_t *m, uint32_t a, float v)   { le_stf32(m + a, v); }

ACNH_ALWAYS_INLINE uint32_t m_ldraw32(const uint8_t *m, uint32_t a) {
    return *(const acnh_u32u *)(m + a);
}
ACNH_ALWAYS_INLINE void m_straw32(uint8_t *m, uint32_t a, uint32_t v) {
    *(acnh_u32u *)(m + a) = v;
}

ACNH_ALWAYS_INLINE uint32_t t25_f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

ACNH_ALWAYS_INLINE float t25_u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

ACNH_ALWAYS_INLINE float t25_fneg(float x) {
    return t25_u32_to_f32(t25_f32_to_u32(x) ^ 0x80000000u);
}

ACNH_ALWAYS_INLINE float t25_fabs(float x) {
    return t25_u32_to_f32(t25_f32_to_u32(x) & 0x7fffffffu);
}

// Exact AArch64 FMIN (scalar): propagates NaN; -0.0 < +0.0.
ACNH_ALWAYS_INLINE float t25_arm_fmin(float a, float b) {
    if (a != a) return t25_u32_to_f32(t25_f32_to_u32(a) | 0x00400000u);
    if (b != b) return t25_u32_to_f32(t25_f32_to_u32(b) | 0x00400000u);
    if (a == 0.0f && b == 0.0f) {
        return ((t25_f32_to_u32(a) | t25_f32_to_u32(b)) & 0x80000000u) ? -0.0f : 0.0f;
    }
    return (a < b) ? a : b;
}

// Exact AArch64 FCVTZS (float -> int32_t, truncate toward zero, saturate, NaN -> 0)
ACNH_ALWAYS_INLINE int32_t t25_arm_fcvtzs_i32(float x) {
    if (x != x) return 0;
    if (x >= 2147483648.0f) return INT32_MAX;
    if (x <= -2147483648.0f) return INT32_MIN;
    return (int32_t)x;
}

// Exact AArch64 FCVTZU (float -> uint32_t, truncate toward zero, saturate, NaN / <=0 -> 0)
ACNH_ALWAYS_INLINE uint32_t t25_arm_fcvtzu_u32(float x) {
    if (!(x > 0.0f)) return 0u;
    if (x >= 4294967296.0f) return UINT32_MAX;
    return (uint32_t)x;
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

ACNH_ALWAYS_INLINE void t25_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

ACNH_ALWAYS_INLINE void t25_call_02f57270(Cpu *c, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    t25_call(c, 0x02f57270ull, ret_lr);
#else
    (void)ret_lr;
    hle_game_02f57270(c);
#endif
}

ACNH_ALWAYS_INLINE void t25_call_017bccf0(Cpu *c, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    t25_call(c, 0x017bccf0ull, ret_lr);
#else
    (void)ret_lr;
    hle_game_017bccf0(c);
#endif
}

ACNH_ALWAYS_INLINE float t25_sqrtf_checked(Cpu *c, float x, uint64_t ret_lr) {
    float s = t25_sqrtf_hw(x);
    if (__builtin_expect(s != s, 0)) {
#ifdef GAME_HOT_HLE_STANDALONE
        v_set_f32_zero_hi(c, 0, x);
        t25_call(c, 0x0320e570ull, ret_lr);
        s = v_get_f32(c, 0);
#else
        (void)c; (void)ret_lr;
        s = sqrtf(x);
#endif
    }
    return s;
}

ACNH_ALWAYS_INLINE float t25_acosf(Cpu *c, float x, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    v_set_f32_zero_hi(c, 0, x);
    t25_call(c, 0x0320e8a0ull, ret_lr);
    return v_get_f32(c, 0);
#else
    (void)c; (void)ret_lr;
    return acosf(x);
#endif
}

ACNH_ALWAYS_INLINE float t25_sinf(Cpu *c, float x, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    v_set_f32_zero_hi(c, 0, x);
    t25_call(c, 0x0320e580ull, ret_lr);
    return v_get_f32(c, 0);
#else
    (void)c; (void)ret_lr;
    return sinf(x);
#endif
}

ACNH_ALWAYS_INLINE float t25_atan2f(Cpu *c, float y, float x, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    v_set_f32_zero_hi(c, 0, y);
    v_set_f32_zero_hi(c, 1, x);
    t25_call(c, 0x0320e5a0ull, ret_lr);
    return v_get_f32(c, 0);
#else
    (void)c; (void)ret_lr;
    return atan2f(y, x);
#endif
}

// ============================================================================
// Exact AArch64 FRSQRTE / FRSQRTS (float32, RN default) for 0x03085a30
// ============================================================================

static const uint8_t t25_rsqrt_tab[384] = {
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

static inline float t25_arm_frsqrte_f32(float a) {
    uint32_t x   = t25_f32_to_u32(a);
    uint32_t s   = x & 0x80000000u;
    uint32_t mag = x & 0x7fffffffu;
    if (mag > 0x7f800000u) return t25_u32_to_f32(x | 0x00400000u);
    if (mag == 0u)         return t25_u32_to_f32(s | 0x7f800000u);
    if (s)                 return t25_u32_to_f32(0x7fc00000u);
    if (mag == 0x7f800000u) return 0.0f;
    int32_t  e    = (int32_t)(x >> 23);
    uint32_t frac = x & 0x7fffffu;
    if (e == 0) {
        while (!(frac >> 22)) { frac <<= 1; e--; }
        frac = (frac << 1) & 0x7fffffu;
    }
    int      scaled = (e & 1) ? (128 | (int)(frac >> 16)) : (256 | (int)(frac >> 15));
    int32_t  re     = (380 - e) / 2;
    uint32_t est    = (uint32_t)t25_rsqrt_tab[scaled - 128];
    return t25_u32_to_f32(((uint32_t)re << 23) | (est << 15));
}

static inline float t25_arm_frsqrts_f32(float a, float b) {
    uint32_t ua = t25_f32_to_u32(a) & 0x7fffffffu;
    uint32_t ub = t25_f32_to_u32(b) & 0x7fffffffu;
    if ((ua == 0x7f800000u && ub == 0u) || (ua == 0u && ub == 0x7f800000u)) {
        return 1.5f;
    }
    if (ua >= 0x01000000u) return fmaf(t25_fneg(a) * 0.5f, b, 1.5f);
    if (ub >= 0x01000000u) return fmaf(t25_fneg(a), b * 0.5f, 1.5f);
    return fmaf(t25_fneg(a), b, 3.0f) * 0.5f;
}

static inline float t25_arm_rsqrt2_raw(float d) {
    float r = t25_arm_frsqrte_f32(d);
    r = r * t25_arm_frsqrts_f32(d, r * r);
    r = t25_arm_frsqrts_f32(d, r * r) * r;
    return r;
}

static inline float t25_arm_rsqrt2_safe(float d) {
    float r = t25_arm_rsqrt2_raw(d);
    if (d <= 0.0f) return 0.0f;
    return r;
}

typedef struct {
    float x, y, z, w;
} T25Vec4;

ACNH_ALWAYS_INLINE T25Vec4 m_ldv4(const uint8_t *m, uint32_t a) {
    T25Vec4 v;
    v.x = m_ldf32(m, a + 0x0u);
    v.y = m_ldf32(m, a + 0x4u);
    v.z = m_ldf32(m, a + 0x8u);
    v.w = m_ldf32(m, a + 0xcu);
    return v;
}

ACNH_ALWAYS_INLINE void m_stv4(uint8_t *m, uint32_t a, T25Vec4 v) {
    m_stf32(m, a + 0x0u, v.x);
    m_stf32(m, a + 0x4u, v.y);
    m_stf32(m, a + 0x8u, v.z);
    m_stf32(m, a + 0xcu, v.w);
}

// ============================================================================
// 1. 0x03085a30: hclCollider::setTransformAndVelocity (133 insns, 1.92% self!)
//    void f(x0=collider, x1=newTf, x2=oldTf, w3=normalizeQuats, s0=dt)
// ============================================================================

static T25Vec4 t25_hk_mat33_to_quat(Cpu *c, const uint8_t *m, uint32_t addr) {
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

    float trace = (col[0][0] + col[1][1]) + col[2][2];
    T25Vec4 q;
    if (trace > 0.0f) {
        float arg = trace + 1.0f;
        float s = t25_sqrtf_hw(arg);
        if (__builtin_expect(s != s, 0)) {
            v_set_f32_zero_hi(c, 0, arg);
            t25_call(c, 0x02f82050ull, 0x02f831f0ull);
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
    float s = t25_sqrtf_hw(arg);
    if (__builtin_expect(s != s, 0)) {
        v_set_f32_zero_hi(c, 0, arg);
        t25_call(c, 0x02f82050ull, 0x02f832a4ull);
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

static inline float t25_hk_quat_get_angle(Cpu *c, float qw) {
    float a = t25_fabs(qw);
    float ac;
    if (a >= 1.0f) {
        ac = (a > 0.0f) ? 0.0f : t25_u32_to_f32(0x40490fdbu);
    } else {
        ac = t25_acosf(c, a, 0x02f82b48ull);
    }
    return ac + ac;
}

ACNH_HOT void hle_game_03085a30(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t collider = (uint32_t)c->x[0];
    uint32_t new_tf   = (uint32_t)c->x[1];
    uint32_t old_tf   = (uint32_t)c->x[2];
    uint32_t norm_flg = (uint32_t)c->x[3];
    float dt = v_get_f32(c, 0);

    uint32_t dst_rot = collider + 0x20u;
    for (uint32_t i = 0u; i < 12u; i++) {
        m_straw32(m, dst_rot + (i << 2), m_ldraw32(m, old_tf + (i << 2)));
    }
    for (uint32_t i = 0u; i < 4u; i++) {
        m_straw32(m, collider + 0x50u + (i << 2), m_ldraw32(m, old_tf + 0x30u + (i << 2)));
    }
    T25Vec4 new_pos = m_ldv4(m, new_tf + 0x30u);
    T25Vec4 old_pos = m_ldv4(m, old_tf + 0x30u);
    T25Vec4 dpos = {
        new_pos.x - old_pos.x,
        new_pos.y - old_pos.y,
        new_pos.z - old_pos.z,
        new_pos.w - old_pos.w
    };
    m_stv4(m, collider + 0x60u, dpos);

    T25Vec4 q0 = t25_hk_mat33_to_quat(c, m, new_tf);
    T25Vec4 q1 = t25_hk_mat33_to_quat(c, m, dst_rot);

    if (norm_flg & 1u) {
        float d0 = (q0.x * q0.x + q0.y * q0.y) + (q0.z * q0.z + q0.w * q0.w);
        float inv0 = t25_arm_rsqrt2_raw(d0);
        q0.x *= inv0;
        q0.y *= inv0;
        q0.z *= inv0;
        q0.w *= inv0;

        float d1 = (q1.x * q1.x + q1.y * q1.y) + (q1.z * q1.z + q1.w * q1.w);
        float inv1 = t25_arm_rsqrt2_raw(d1);
        q1.x *= inv1;
        q1.y *= inv1;
        q1.z *= inv1;
        q1.w *= inv1;
    }

    float cr_x = q1.y * q0.z - q0.y * q1.z;
    float cr_y = q1.z * q0.x - q0.z * q1.x;
    float cr_z = q1.x * q0.y - q0.x * q1.y;
    T25Vec4 qd;
    qd.x = (q0.x * q1.w) + (cr_x - q1.x * q0.w);
    qd.y = (q0.y * q1.w) + (cr_y - q1.y * q0.w);
    qd.z = (q0.z * q1.w) + (cr_z - q1.z * q0.w);
    qd.w = (q0.x * q1.x + q0.y * q1.y) + (q0.z * q1.z + q0.w * q1.w);

    float angle = t25_hk_quat_get_angle(c, qd.w);
    if (angle > 0.0f) {
        float im2 = (qd.x * qd.x + qd.y * qd.y) + (qd.z * qd.z);
        uint32_t hk_consts = m_ldp32(m, 0x043275e0u);
        float eps = m_ldf32(m, hk_consts + 0x260u);
        if (im2 > eps) {
            float inv = t25_arm_rsqrt2_safe(im2);
            T25Vec4 axis = { qd.x * inv, qd.y * inv, qd.z * inv, qd.w * inv };
            if (qd.w < 0.0f) {
                axis.x = t25_fneg(axis.x);
                axis.y = t25_fneg(axis.y);
                axis.z = t25_fneg(axis.z);
                axis.w = t25_fneg(axis.w);
            }
            float scale = angle / dt;
            T25Vec4 ang_vel = { axis.x * scale, axis.y * scale, axis.z * scale, axis.w * scale };
            m_stv4(m, collider + 0x70u, ang_vel);
        } else {
            m_st64(m, collider + 0x70u, 0ull);
            m_st64(m, collider + 0x78u, 0ull);
        }
    } else {
        m_st64(m, collider + 0x70u, 0ull);
        m_st64(m, collider + 0x78u, 0ull);
    }

    float inv_dt = 1.0f / dt;
    T25Vec4 cur_dpos = m_ldv4(m, collider + 0x60u);
    T25Vec4 lin_vel = {
        cur_dpos.x * inv_dt,
        cur_dpos.y * inv_dt,
        cur_dpos.z * inv_dt,
        cur_dpos.w * inv_dt
    };
    m_stv4(m, collider + 0x60u, lin_vel);
}

// ============================================================================
// 2. 0x02a10870: sead::Quatf::slerpTo (88 insns, 0.50% pc!)
//    void slerpTo(x0=out, x1=q1, x2=q2, s0=t)
// ============================================================================

static void t25_quat_slerp_impl(Cpu *c, uint8_t *m, uint32_t out, uint32_t pq1, uint32_t pq2, float t) {
    float q1x = m_ldf32(m, pq1 + 0x0u);
    float q1y = m_ldf32(m, pq1 + 0x4u);
    float q2x = m_ldf32(m, pq2 + 0x0u);
    float q2y = m_ldf32(m, pq2 + 0x4u);
    float q2z = m_ldf32(m, pq2 + 0x8u);
    float q2w = m_ldf32(m, pq2 + 0xcu);
    float q1z = m_ldf32(m, pq1 + 0x8u);
    float q1w = m_ldf32(m, pq1 + 0xcu);

    float dot = ((q1x * q2x + q1y * q2y) + q1z * q2z) + q1w * q2w;
    float s10;
    if (dot > 1.0f) {
        s10 = 1.0f;
    } else if (dot >= -1.0f) {
        s10 = dot;
    } else {
        s10 = -1.0f;
    }
    float abs_dot = (s10 < 0.0f) ? t25_fneg(s10) : s10;
    float theta = t25_acosf(c, abs_dot, 0x02a108f4ull);
    float sin_th = t25_sinf(c, theta, 0x02a108fcull);
    float abs_sin = (sin_th < 0.0f) ? t25_fneg(sin_th) : sin_th;

    float eps = t25_u32_to_f32(0x34000000u);
    float w1, w2;
    if (abs_sin < eps) {
        w1 = 1.0f - t;
        w2 = t;
    } else {
        float th_t = theta * t;
        float th_1mt = theta - th_t;
        float inv_sin = 1.0f / sin_th;
        w1 = inv_sin * t25_sinf(c, th_1mt, 0x02a1093cull);
        w2 = inv_sin * t25_sinf(c, th_t,   0x02a10948ull);
    }
    float s2_coef = (s10 < 0.0f) ? t25_fneg(w2) : w2;

    float a0 = m_ldf32(m, pq1 + 0x0u), b0 = m_ldf32(m, pq2 + 0x0u);
    m_stf32(m, out + 0x0u, w1 * a0 + s2_coef * b0);
    float a1 = m_ldf32(m, pq1 + 0x4u), b1 = m_ldf32(m, pq2 + 0x4u);
    m_stf32(m, out + 0x4u, w1 * a1 + s2_coef * b1);
    float a2 = m_ldf32(m, pq1 + 0x8u), b2 = m_ldf32(m, pq2 + 0x8u);
    m_stf32(m, out + 0x8u, w1 * a2 + s2_coef * b2);
    float a3 = m_ldf32(m, pq1 + 0xcu), b3 = m_ldf32(m, pq2 + 0xcu);
    m_stf32(m, out + 0xcu, w1 * a3 + s2_coef * b3);
}

ACNH_HOT void hle_game_02a10870(Cpu *c) {
    t25_quat_slerp_impl(c, c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1],
                        (uint32_t)c->x[2], v_get_f32(c, 0));
}

// ============================================================================
// 3. 0x02f51670: Phive skeleton bone SLERP/damping loop (142 insns, 0.40% self)
//    Inlines 0x0298b440 (sead::Mathf::exp), 0x0298b4b0 (sead::Mathf::log),
//    and 0x02a10870 (sead::Quatf::slerpTo) — ZERO guest calls!
// ============================================================================

static inline float t25_sead_expf(const uint8_t *m, float x) {
    float c_log2e = t25_u32_to_f32(0x3fb8aa3bu);
    float c_ln2   = t25_u32_to_f32(0x3f317218u);
    float c_scale = t25_u32_to_f32(0x41b8aa3bu);
    int32_t k = t25_arm_fcvtzs_i32(x * c_log2e);
    float rem = (x - ((float)k * c_ln2)) + c_ln2;
    float idx_f = rem * c_scale;
    int32_t idx = t25_arm_fcvtzs_i32(idx_f);
    float frac = idx_f - (float)(uint32_t)idx;
    uint32_t tbl = m_ldp32(m, 0x04319680u);
    uint32_t ent = tbl + ((uint32_t)idx << 3);
    float base = m_ldf32(m, ent);
    float diff = m_ldf32(m, ent + 4u);
    float res  = base + frac * diff;
    uint32_t bits = (t25_f32_to_u32(res) + ((uint32_t)k << 23)) & 0x7fffffffu;
    return t25_u32_to_f32(bits);
}

static inline float t25_sead_logf(const uint8_t *m, float x) {
    uint32_t u = t25_f32_to_u32(x);
    uint32_t mant_bits = 0x3f800000u | (u & 0x007fffffu);
    float mant = t25_u32_to_f32(mant_bits) + (-1.0f);
    int32_t exp_unbiased = (int32_t)((u >> 23) & 0xffu) - 0x7f;
    float c_256 = t25_u32_to_f32(0x43800000u);
    float c_ln2 = t25_u32_to_f32(0x3f317218u);
    int32_t idx = t25_arm_fcvtzs_i32(mant * 256.0f);
    float frac = (mant * c_256) - (float)(uint32_t)idx;
    uint32_t tbl = m_ldp32(m, 0x04319688u);
    uint32_t ent = tbl + ((uint32_t)idx << 3);
    float base = m_ldf32(m, ent);
    float diff = m_ldf32(m, ent + 4u);
    float lut_val = base + frac * diff;
    return ((float)exp_unbiased * c_ln2) + lut_val;
}

ACNH_HOT void hle_game_02f51670(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self  = (uint32_t)c->x[0];
    uint32_t count = m_ld32(m, self + 0x70u);
    if (count == 0u) return;

    float s9 = v_get_f32(c, 0);
    float s8 = v_get_f32(c, 1);
    const float eps_pos = t25_u32_to_f32(0x34000000u);
    const float eps_neg = t25_u32_to_f32(0xb4000000u);
    const float inf_val = t25_u32_to_f32(0x7f800000u);

    float s12;
    if (s9 >= 0.0f) {
        s12 = (s9 > 0.0f) ? 0.0f : 1.0f;
    } else {
        s12 = inf_val;
    }

    uint32_t cur = m_ldp32(m, self + 0x78u);
    do {
        float qx = m_ldf32(m, cur + 0x10u);
        float qy = m_ldf32(m, cur + 0x14u);
        float qz = m_ldf32(m, cur + 0x18u);
        float qw = m_ldf32(m, cur + 0x1cu);
        float n2 = ((qw * qw + qx * qx) + qy * qy) + qz * qz;
        if (n2 > eps_pos) {
            float inv = 1.0f / n2;
            qw *= inv;
            qx *= inv;
            qy *= inv;
            qz *= inv;
        }

        float tz = m_ldf32(m, cur + 0x08u);
        float tw = m_ldf32(m, cur + 0x0cu);
        float tx = m_ldf32(m, cur + 0x00u);
        float ty = m_ldf32(m, cur + 0x04u);
        float dot = ((qw * tw + qx * tx) + qy * ty) + qz * tz;
        float abs_dot = (dot < 0.0f) ? t25_fneg(dot) : dot;
        float clamped = (abs_dot < 0.0f) ? 0.0f : t25_arm_fmin(abs_dot, 1.0f);
        float ang = t25_acosf(c, clamped, 0x02f5174cu);
        float s15 = ang + ang;

        uint32_t cfg = m_ldp32(m, cur + 0x38u);
        float damp = 1.0f - (m_ldf32(m, cfg + 0xd0u) * s8);
        float s0 = (damp < 0.0f) ? 0.0f : t25_arm_fmin(damp, 1.0f);

        float s1;
        if (s0 <= eps_pos && s0 >= eps_neg) {
            s1 = 1.0f;
        } else {
            float decay;
            if (s0 == 0.0f) {
                decay = s12;
            } else {
                decay = t25_sead_expf(m, t25_sead_logf(m, s0) * s9);
            }
            s1 = 1.0f - decay;
        }

        float t_slerp;
        if (s15 <= eps_pos && s15 >= eps_neg) {
            t_slerp = 1.0f;
        } else {
            uint32_t cfg2 = m_ldp32(m, cur + 0x38u);
            float max_step = (m_ldf32(m, cfg2 + 0xf0u) * s8) * s9;
            float min_step = (m_ldf32(m, cfg2 + 0x110u) * s8) * s9;
            float step = s15 * s1;
            float hi_clamped = (step > max_step) ? max_step : step;
            float clamped_step = (step < min_step) ? min_step : hi_clamped;
            float ratio = clamped_step / s15;
            t_slerp = (ratio < 0.0f) ? 0.0f : t25_arm_fmin(ratio, 1.0f);
        }

        t25_quat_slerp_impl(c, m, cur + 0x10u, cur + 0x10u, cur, t_slerp);

        float rx = m_ldf32(m, cur + 0x10u);
        float ry = m_ldf32(m, cur + 0x14u);
        float rz = m_ldf32(m, cur + 0x18u);
        float rw = m_ldf32(m, cur + 0x1cu);
        float len2 = ((rw * rw + rx * rx) + ry * ry) + rz * rz;
        float len = t25_sqrtf_checked(c, len2, 0x02f51854ull);
        if (len > 0.0f) {
            float inv = 1.0f / len;
            float nx = m_ldf32(m, cur + 0x10u);
            float ny = m_ldf32(m, cur + 0x14u);
            float nz = m_ldf32(m, cur + 0x18u);
            float nw = m_ldf32(m, cur + 0x1cu);
            m_stf32(m, cur + 0x10u, inv * nx);
            m_stf32(m, cur + 0x14u, inv * ny);
            m_stf32(m, cur + 0x18u, inv * nz);
            m_stf32(m, cur + 0x1cu, inv * nw);
        }

        cur += 0x40u;
    } while (--count != 0u);
}

// ============================================================================
// 4. 0x02f59220: Phive LookAt/Aim swing-twist decomposition (194 insns, 0.27-0.40% self)
// ============================================================================

static uint32_t t25_phive_aim_swing_twist_impl(
    Cpu *c, uint8_t *m,
    uint32_t out_xy, uint32_t out_twist, uint32_t in_quat,
    uint32_t p_cur, uint32_t p_ref, uint32_t p_ax1, uint32_t p_ax2)
{
    float s14 = m_ldf32(m, p_ref + 0x0u);
    float s11 = m_ldf32(m, p_ref + 0x4u);
    float s12 = m_ldf32(m, p_ref + 0x8u);
    float s10 = m_ldf32(m, p_cur + 0x0u);
    float s15 = m_ldf32(m, p_cur + 0x4u);
    float s13 = m_ldf32(m, p_cur + 0x8u);

    float dot_plus1 = (((s11 * s15) + (s10 * s14)) + (s13 * s12)) + 1.0f;
    const float eps_sing = t25_u32_to_f32(0x35a00000u);
    if (!(dot_plus1 > eps_sing)) {
        m_st64(m, out_xy, 0ull);
        if (out_twist != 0u) {
            m_st32(m, out_twist, 0u);
        }
        return 0u;
    }

    float s8 = t25_sqrtf_checked(c, dot_plus1 + dot_plus1, 0x02f592b8ull);

    float r0 = m_ldf32(m, p_ref + 0x0u);
    float r1 = m_ldf32(m, p_ref + 0x4u);
    float r2 = m_ldf32(m, p_ref + 0x8u);
    float c0 = m_ldf32(m, p_cur + 0x0u);
    float c1 = m_ldf32(m, p_cur + 0x4u);
    float c2 = m_ldf32(m, p_cur + 0x8u);
    float s9 = (((r0 * c0) + (r1 * c1)) + (r2 * c2)) + 1.0f;

    float a20 = m_ldf32(m, p_ax2 + 0x0u);
    float a21 = m_ldf32(m, p_ax2 + 0x4u);
    float a22 = m_ldf32(m, p_ax2 + 0x8u);
    float dot_ax2 = ((c0 * a20) + (c1 * a21)) + (c2 * a22);
    float ang0 = t25_atan2f(c, t25_fneg(dot_ax2), s9, 0x02f59310ull);
    m_stf32(m, out_xy + 0x0u, ang0 + ang0);

    float a10 = m_ldf32(m, p_ax1 + 0x0u);
    float a11 = m_ldf32(m, p_ax1 + 0x4u);
    float a12 = m_ldf32(m, p_ax1 + 0x8u);
    float c0b = m_ldf32(m, p_cur + 0x0u);
    float c1b = m_ldf32(m, p_cur + 0x4u);
    float c2b = m_ldf32(m, p_cur + 0x8u);
    float dot_ax1 = ((a10 * c0b) + (a11 * c1b)) + (a12 * c2b);
    float ang1 = t25_atan2f(c, dot_ax1, s9, 0x02f59344ull);
    m_stf32(m, out_xy + 0x4u, ang1 + ang1);

    if (out_twist != 0u) {
        float cz = (s15 * s14) - (s11 * s10);
        float cy = (s12 * s10) - (s13 * s14);
        float cx = (s11 * s13) - (s12 * s15);
        float inv_s8 = 1.0f / s8;
        float sw = s8 * 0.5f;
        float sx = cx * inv_s8;
        float sy = cy * inv_s8;
        float sz = cz * inv_s8;

        float n2 = (sz * sz) + ((sy * sy) + ((sw * sw) + (sx * sx)));
        const float eps_n2 = t25_u32_to_f32(0x34000000u);
        if (n2 > eps_n2) {
            float inv_n2 = 1.0f / n2;
            sw *= inv_n2;
            sx *= inv_n2;
            sy *= inv_n2;
            sz *= inv_n2;
        }

        float qx = m_ldf32(m, in_quat + 0x0u);
        float qy = m_ldf32(m, in_quat + 0x4u);
        float qz = m_ldf32(m, in_quat + 0x8u);
        float qw = m_ldf32(m, in_quat + 0xcu);

        float tw_w = (((sw * qw) + (qx * sx)) + (qy * sy)) + (qz * sz);
        float tw_x = (((sw * qx) - (qw * sx)) - (qz * sy)) + (qy * sz);
        float tw_y = (((sw * qy) + (qz * sx)) - (qw * sy)) - (qx * sz);
        float tw_z = (((sw * qz) - (qy * sx)) + (qx * sy)) - (qw * sz);

        float clamped_w = (tw_w < -1.0f) ? -1.0f : t25_arm_fmin(tw_w, 1.0f);
        float raw_ang = t25_acosf(c, clamped_w, 0x02f5945cull);
        float twist = raw_ang + raw_ang;
        m_stf32(m, out_twist, twist);

        float rr0 = m_ldf32(m, p_ref + 0x0u);
        float rr1 = m_ldf32(m, p_ref + 0x4u);
        float rr2 = m_ldf32(m, p_ref + 0x8u);
        float sign_dot = ((rr0 * tw_x) + (rr1 * tw_y)) + (tw_z * rr2);

        float signed_tw = (sign_dot < 0.0f) ? t25_fneg(twist) : twist;
        const float two_pi     = t25_u32_to_f32(0x40c90fdbu);
        const float neg_pi     = t25_u32_to_f32(0xc0490fdbu);
        const float pos_pi     = t25_u32_to_f32(0x40490fdbu);
        const float neg_two_pi = t25_u32_to_f32(0xc0c90fdbu);

        float wrapped = (signed_tw < neg_pi) ? (signed_tw + two_pi) : signed_tw;
        if (sign_dot < 0.0f || signed_tw < neg_pi || wrapped > pos_pi) {
            float final_tw = (wrapped > pos_pi) ? (wrapped + neg_two_pi) : wrapped;
            m_stf32(m, out_twist, final_tw);
        }
    }
    return 1u;
}

ACNH_HOT void hle_game_02f59220(Cpu *c) {
    uint32_t ret = t25_phive_aim_swing_twist_impl(
        c, c->mem,
        (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2],
        (uint32_t)c->x[3], (uint32_t)c->x[4], (uint32_t)c->x[5], (uint32_t)c->x[6]);
    c->x[0] = (uint64_t)ret;
}

// ============================================================================
// 5. 0x02f4a330: Phive Aim-constraint wrapper (80 insns, 0.11-0.30% self)
// ============================================================================

static void t25_sead_quat_from_mat34(Cpu *c, uint8_t *m, uint32_t out_q, uint32_t mat) {
    float m00 = m_ldf32(m, mat + 0x00u);
    float m11 = m_ldf32(m, mat + 0x14u);
    float m22 = m_ldf32(m, mat + 0x28u);
    float s4  = m00 + m11;
    float s2  = ((s4 + m22) + 1.0f) * 0.25f;
    float s3  = s2 - ((m11 + m22) * 0.5f);
    float s1  = s2 - ((m00 + m22) * 0.5f);
    float s0  = s2 - (s4 * 0.5f);

    if (s2 > s3 && s2 > s1 && s2 > s0) {
        float r = t25_sqrtf_checked(c, s2, 0x02a3bc3cull);
        m_stf32(m, out_q + 0x0cu, r);
        float inv = 0.25f / r;
        m_stf32(m, out_q + 0x00u, inv * (m_ldf32(m, mat + 0x24u) - m_ldf32(m, mat + 0x18u)));
        m_stf32(m, out_q + 0x04u, inv * (m_ldf32(m, mat + 0x08u) - m_ldf32(m, mat + 0x20u)));
        m_stf32(m, out_q + 0x08u, inv * (m_ldf32(m, mat + 0x10u) - m_ldf32(m, mat + 0x04u)));
    } else if (s3 > s1 && s3 > s0) {
        float r = t25_sqrtf_checked(c, s3, 0x02a3bca0ull);
        m_stf32(m, out_q + 0x00u, r);
        float inv = 0.25f / r;
        m_stf32(m, out_q + 0x0cu, inv * (m_ldf32(m, mat + 0x24u) - m_ldf32(m, mat + 0x18u)));
        m_stf32(m, out_q + 0x04u, inv * (m_ldf32(m, mat + 0x04u) + m_ldf32(m, mat + 0x10u)));
        m_stf32(m, out_q + 0x08u, inv * (m_ldf32(m, mat + 0x08u) + m_ldf32(m, mat + 0x20u)));
    } else if (s1 > s0) {
        float r = t25_sqrtf_checked(c, s1, 0x02a3bd10ull);
        m_stf32(m, out_q + 0x04u, r);
        float inv = 0.25f / r;
        m_stf32(m, out_q + 0x0cu, inv * (m_ldf32(m, mat + 0x08u) - m_ldf32(m, mat + 0x20u)));
        m_stf32(m, out_q + 0x08u, inv * (m_ldf32(m, mat + 0x18u) + m_ldf32(m, mat + 0x24u)));
        m_stf32(m, out_q + 0x00u, inv * (m_ldf32(m, mat + 0x10u) + m_ldf32(m, mat + 0x04u)));
    } else {
        float r = t25_sqrtf_checked(c, s0, 0x02a3bd74ull);
        float inv = 0.25f / r;
        m_stf32(m, out_q + 0x08u, r);
        m_stf32(m, out_q + 0x0cu, inv * (m_ldf32(m, mat + 0x10u) - m_ldf32(m, mat + 0x04u)));
        m_stf32(m, out_q + 0x00u, inv * (m_ldf32(m, mat + 0x20u) + m_ldf32(m, mat + 0x08u)));
        m_stf32(m, out_q + 0x04u, inv * (m_ldf32(m, mat + 0x24u) + m_ldf32(m, mat + 0x18u)));
    }
}

ACNH_HOT void hle_game_02f4a330(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t out_buf = (uint32_t)c->x[0];
    uint32_t mat     = (uint32_t)c->x[1];
    uint32_t ref_dir = (uint32_t)c->x[2];
    uint32_t ax1     = (uint32_t)c->x[3];
    uint32_t ax2     = (uint32_t)c->x[4];

    uint64_t saved_sp = c->sp;
    uint32_t frame = (uint32_t)(saved_sp - 0x70ull);
    c->sp = (uint64_t)frame;

    float v0 = m_ldf32(m, ref_dir + 0x0u);
    float v1 = m_ldf32(m, ref_dir + 0x4u);
    float v2 = m_ldf32(m, ref_dir + 0x8u);

    float tx = (v0 * m_ldf32(m, mat + 0x00u) + v1 * m_ldf32(m, mat + 0x04u)) + v2 * m_ldf32(m, mat + 0x08u);
    float ty = (v0 * m_ldf32(m, mat + 0x10u) + v1 * m_ldf32(m, mat + 0x14u)) + v2 * m_ldf32(m, mat + 0x18u);
    float tz = (v0 * m_ldf32(m, mat + 0x20u) + v1 * m_ldf32(m, mat + 0x24u)) + v2 * m_ldf32(m, mat + 0x28u);

    m_stf32(m, frame + 0x10u, tx);
    m_stf32(m, frame + 0x14u, ty);
    m_stf32(m, frame + 0x18u, tz);

    float len2 = (tx * tx + ty * ty) + tz * tz;
    float len = t25_sqrtf_checked(c, len2, 0x02f4a464ull);
    if (len > 0.0f) {
        float inv = 1.0f / len;
        m_stf32(m, frame + 0x10u, inv * tx);
        m_stf32(m, frame + 0x14u, inv * ty);
        m_stf32(m, frame + 0x18u, inv * tz);
    }

    t25_sead_quat_from_mat34(c, m, frame + 0x00u, mat);
    uint32_t ret = t25_phive_aim_swing_twist_impl(
        c, m, out_buf, out_buf + 0x8u, frame + 0x00u, frame + 0x10u, ref_dir, ax1, ax2);

    c->sp = saved_sp;
    c->x[0] = (uint64_t)(ret & 1u);
}

// ============================================================================
// 6 & 7. 0x02f2f640 (+ 0x02f2bb50) & 0x02f2f4d0 (+ 0x02f2bb40):
//        Phive anim resource table SafeString linear lookup (90 insns each)
// ============================================================================

ACNH_ALWAYS_INLINE void t25_safestring_assure_term(Cpu *c, uint8_t *m, uint32_t ss_ptr, uint64_t ret_lr) {
    uint32_t vtbl = m_ldp32(m, ss_ptr);
    uint32_t fn   = m_ldp32(m, vtbl + 0x18u);
    if (__builtin_expect(fn == 0x010019c0u, 1)) {
        return;
    }
    if (fn == 0x02990780u) {
        int32_t cap = (int32_t)m_ld32(m, ss_ptr + 0x10u);
        uint32_t buf = m_ldp32(m, ss_ptr + 0x08u);
        uint32_t empty_ptr = m_ldp32(m, 0x042d0660u);
        m_st8(m, buf + (uint32_t)(cap - 1), m_ld8(m, empty_ptr));
        return;
    }
    c->x[0] = (uint64_t)ss_ptr;
    t25_call(c, (uint64_t)fn, ret_lr);
}

static uint32_t t25_phive_find_name_impl(
    Cpu *c, uint8_t *m, uint32_t self, uint32_t query_ss,
    uint32_t count_off, uint32_t base_off,
    uint64_t lr1, uint64_t lr2, uint64_t lr3)
{
    uint32_t hdr = m_ldp32(m, self + 0x20u);
    uint32_t count = (uint32_t)m_ld16(m, hdr + count_off);
    if (count == 0u) return 0xffffffffu;

    uint64_t saved_sp = c->sp;
    uint32_t frame = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)frame;

    uint8_t nul_ch = m_ld8(m, m_ldp32(m, 0x042d0660u));
    uint32_t ss_vtbl = m_ldp32(m, 0x042d0668u) + 0x10u;

    uint32_t idx = 0u;
    uint32_t cur_hdr = hdr;
    uint32_t result = 0xffffffffu;
    for (;;) {
        uint32_t base_idx = (uint32_t)m_ld16(m, hdr + base_off);
        uint32_t entry_off = cur_hdr + ((base_idx + idx) << 2);
        uint32_t res_base = m_ldp32(m, self + 0x08u);
        uint32_t str_off = m_ld32(m, entry_off + 0x30u) & 0x00ffffffu;
        int32_t  str_tbl_rel = (int32_t)m_ld32(m, res_base + 0x24u);
        uint32_t cand_str = (uint32_t)((int64_t)res_base + (int64_t)str_tbl_rel) + str_off;

        m_st64(m, frame + 0x00u, (uint64_t)ss_vtbl);
        m_st64(m, frame + 0x08u, (uint64_t)cand_str);

        t25_safestring_assure_term(c, m, query_ss, lr1);
        t25_safestring_assure_term(c, m, query_ss, lr2);
        uint32_t q_ptr = m_ldp32(m, query_ss + 0x08u);
        t25_safestring_assure_term(c, m, frame, lr3);
        uint32_t c_ptr = m_ldp32(m, frame + 0x08u);

        if (q_ptr == c_ptr) {
            result = idx;
            break;
        }
        uint32_t q_ptr2 = m_ldp32(m, query_ss + 0x08u);
        uint32_t off = 0u;
        int matched = 0;
        for (;;) {
            uint8_t a0 = m_ld8(m, q_ptr2 + off);
            uint8_t b0 = m_ld8(m, c_ptr  + off);
            if (a0 != b0) break;
            if (a0 == nul_ch) { matched = 1; break; }

            uint8_t a1 = m_ld8(m, q_ptr2 + off + 1u);
            uint8_t b1 = m_ld8(m, c_ptr  + off + 1u);
            if (a1 != b1) break;
            if (a1 == nul_ch) { matched = 1; break; }

            uint8_t a2 = m_ld8(m, q_ptr2 + off + 2u);
            uint8_t b2 = m_ld8(m, c_ptr  + off + 2u);
            if (a2 != b2) break;
            if (a2 == nul_ch) { matched = 1; break; }

            off += 3u;
            if (off > 0x80000u) break;
        }
        if (matched) {
            result = idx;
            break;
        }
        uint32_t cur_cnt = (uint32_t)m_ld16(m, hdr + count_off);
        idx++;
        if (idx >= cur_cnt) break;
        cur_hdr = m_ldp32(m, self + 0x20u);
    }

    c->sp = saved_sp;
    return result;
}

ACNH_HOT void hle_game_02f2f640(Cpu *c) {
    uint32_t r = t25_phive_find_name_impl(
        c, c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1],
        0x10u, 0x12u, 0x02f2f6d4ull, 0x02f2f6e4ull, 0x02f2f6f8ull);
    c->x[0] = (uint64_t)r;
}

ACNH_HOT void hle_game_02f2bb50(Cpu *c) {
    c->x[0] = m_ld64(c->mem, (uint32_t)c->x[0] + 0x10u);
    hle_game_02f2f640(c);
}

ACNH_HOT void hle_game_02f2f4d0(Cpu *c) {
    uint32_t r = t25_phive_find_name_impl(
        c, c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1],
        0x08u, 0x0au, 0x02f2f564ull, 0x02f2f574ull, 0x02f2f588ull);
    c->x[0] = (uint64_t)r;
}

ACNH_HOT void hle_game_02f2bb40(Cpu *c) {
    c->x[0] = m_ld64(c->mem, (uint32_t)c->x[0] + 0x10u);
    hle_game_02f2f4d0(c);
}

// ============================================================================
// 8. 0x02f46fa0: Phive bone world-space point transform q*v*conj(q)+pos (77 insns, 0.11% self)
//    void f(x0=boneObj, x1=outVec3, x2=inVec3)
// ============================================================================

ACNH_HOT void hle_game_02f46fa0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t bone    = (uint32_t)c->x[0];
    uint32_t out_vec = (uint32_t)c->x[1];
    uint32_t in_vec  = (uint32_t)c->x[2];

    uint64_t saved_sp = c->sp;
    uint32_t frame = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)frame;

    uint32_t q_id  = m_ldp32(m, 0x04326b10u);
    uint32_t v_zer = m_ldp32(m, 0x042d06b0u);
    m_st64(m, frame + 0x00u, m_ld64(m, q_id + 0x00u));
    m_st64(m, frame + 0x08u, m_ld64(m, q_id + 0x08u));
    m_st64(m, frame + 0x10u, m_ld64(m, v_zer + 0x00u));
    m_st32(m, frame + 0x18u, m_ld32(m, v_zer + 0x08u));

    c->x[0] = (uint64_t)frame;
    c->x[1] = (uint64_t)bone;
    t25_call(c, 0x02f46bc0ull, 0x02f46fecull);

    // Exact register-for-register order from 0x02f46fec..0x02f470c0:
    // quat at [frame+0x00..0x0f] = (s16=x, s1=y, s0=z, s7=w), pos = (s6=px, py, pz)
    float s1  = m_ldf32(m, frame + 0x04u); // qy
    float s0  = m_ldf32(m, frame + 0x08u); // qz
    float s4  = m_ldf32(m, in_vec + 0x00u); // vx
    float s5  = m_ldf32(m, in_vec + 0x04u); // vy
    float s2  = m_ldf32(m, in_vec + 0x08u); // vz
    float s7  = m_ldf32(m, frame + 0x0cu); // qw
    float s6  = m_ldf32(m, frame + 0x10u); // px
    float s16 = m_ldf32(m, frame + 0x00u); // qx

    float s3  = ((s1 * s2) - (s0 * s5)) + (s7 * s4);
    float s17 = (s5 * s7) + ((s0 * s4) - (s2 * s16));
    float s18 = (s2 * s7) + ((s5 * s16) - (s1 * s4));
    float s2_q = (t25_fneg(s4 * s16) - (s1 * s5)) - (s2 * s0);

    float rx = ((s1 * s18) + ((s7 * s3) - (s0 * s17))) - (s16 * s2_q);
    float ry = ((((s0 * s3) + (s7 * s17)) - (s16 * s18)) - (s1 * s2_q));
    float rz = ((s7 * s18) + ((s16 * s17) - (s1 * s3))) - (s0 * s2_q);

    m_stf32(m, out_vec + 0x00u, s6 + rx);
    m_stf32(m, out_vec + 0x04u, m_ldf32(m, frame + 0x14u) + ry);
    m_stf32(m, out_vec + 0x08u, m_ldf32(m, frame + 0x18u) + rz);

    c->sp = saved_sp;
}

// ============================================================================
// 9. 0x02f57a20: Phive skeleton bone reset loop (39 insns, direct-calls hle_game_02f57270)
// ============================================================================

ACNH_HOT void hle_game_02f57a20(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t skel = m_ldp32(m, self + 0x08u);
    int32_t  cnt  = (int32_t)m_ld32(m, skel + 0x08u);

    if (cnt >= 1) {
        uint32_t idx = 0u;
        uint32_t off = 0u;
        uint32_t last = (uint32_t)(cnt - 1);
        for (;;) {
            uint32_t cur_skel = (idx == 0u) ? skel : m_ldp32(m, self + 0x08u);
            uint32_t arr_n    = m_ld32(m, self + 0x10u);
            uint32_t arr_base = m_ldp32(m, self + 0x18u);
            uint32_t bone_ptr = (idx < arr_n) ? (arr_base + off) : arr_base;

            c->x[0] = (uint64_t)cur_skel;
            c->x[1] = (uint64_t)bone_ptr;
            c->x[2] = (uint64_t)idx;
            t25_call_02f57270(c, 0x02f57a84ull);

            uint32_t flg_n    = m_ld32(m, self + 0x30u);
            uint32_t flg_base = m_ldp32(m, self + 0x38u);
            uint32_t flg_ptr  = (idx < flg_n) ? (flg_base + idx) : flg_base;
            m_st8(m, flg_ptr, 2u);

            if (idx == last) break;
            idx++;
            off += 0x1cu;
        }
    }
    m_st8(m, self + 0x40u, 0u);
}

// ============================================================================
// Inline sead::Mathf::atanIdx helper (used by 0x0102e470 & 0x017d8270;
// 0x0298b400 itself is registered in game_hot_hle_t24_p1_hot.c)
// ============================================================================

ACNH_ALWAYS_INLINE uint32_t t25_sead_atan_idx(const uint8_t *m, float x) {
    int32_t idx = t25_arm_fcvtzs_i32(x * 128.0f);
    float c_128 = t25_u32_to_f32(0x43000000u);
    uint32_t tbl = m_ldp32(m, 0x04319678u);
    uint32_t ent = (uint32_t)((int64_t)tbl + ((int64_t)idx << 3));
    float slope  = m_ldf32(m, ent + 4u);
    uint32_t base = m_ld32(m, ent);
    float frac = (x * c_128) - (float)idx;
    uint32_t delta = t25_arm_fcvtzu_u32(frac * slope);
    return base + delta;
}

// ============================================================================
// 9. 0x0102e470: grp Actor movement/velocity/heading step (62 insns, 0.30% self)
// ============================================================================

static inline uint32_t t25_atan2_idx(const uint8_t *m, float s0, float s1) {
    if (s0 == 0.0f && s1 == 0.0f) return 0u;
    if (s1 < 0.0f) {
        if (s0 < 0.0f) {
            if (s1 <= s0) {
                return t25_sead_atan_idx(m, s0 / s1) ^ 0x80000000u;
            }
            return 0xc0000000u - t25_sead_atan_idx(m, s1 / s0);
        } else {
            float ns1 = t25_fneg(s1);
            if (ns1 >= s0) {
                return 0x80000000u - t25_sead_atan_idx(m, s0 / ns1);
            }
            return t25_sead_atan_idx(m, ns1 / s0) + 0x40000000u;
        }
    } else {
        if (s0 < 0.0f) {
            float ns0 = t25_fneg(s0);
            if (ns0 <= s1) {
                return (uint32_t)(-(int32_t)t25_sead_atan_idx(m, ns0 / s1));
            }
            return t25_sead_atan_idx(m, s1 / ns0) + 0xc0000000u;
        } else {
            if (s1 >= s0) {
                return t25_sead_atan_idx(m, s0 / s1);
            }
            return 0x40000000u - t25_sead_atan_idx(m, s1 / s0);
        }
    }
}

static inline uint32_t t25_calc_xz_angle(const uint8_t *m, uint32_t p0, uint32_t p1) {
    float dz = m_ldf32(m, p1 + 8u) - m_ldf32(m, p0 + 8u);
    float dx = m_ldf32(m, p1 + 0u) - m_ldf32(m, p0 + 0u);
    return t25_atan2_idx(m, dx, dz);
}

static inline float t25_angle_diff_deg(uint32_t a, uint32_t b) {
    uint32_t diff_mag;
    int32_t  sign;
    if (a == b) {
        diff_mag = 0u;
        sign = 0;
    } else {
        uint32_t ab = a - b;
        uint32_t ba = b - a;
        uint32_t d = (b < a) ? ab : ba;
        if (d >= 0x80000001u) {
            diff_mag = (uint32_t)(-(int32_t)d);
            sign = (b >= a) ? -1 : 1;
        } else {
            diff_mag = d;
            sign = (b >= a) ? 1 : -1;
        }
    }
    float fmag = (float)diff_mag;
    float scale = t25_u32_to_f32(0x33b40000u);
    float pos = fmag * scale;
    float neg = t25_fneg(pos);
    return (sign > 0) ? pos : neg;
}

ACNH_HOT void hle_game_0102e470(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t owner = m_ldp32(m, self + 0x48u);
    if (owner == 0u) return;

    uint32_t obj60 = m_ldp32(m, owner + 0x60u);
    if (obj60 != 0u) {
        uint32_t sub = m_ldp32(m, obj60 + 0x890u);
        if (sub != 0u) {
            uint8_t f_a6 = m_ld8(m, sub + 0xa6u);
            uint32_t skip = (f_a6 == 0u) ? 1u : (m_ld8(m, sub + 0xacu) != 0u ? 1u : 0u);
            if (skip) return;
        }
    }

    // Wave M5: 0-ULP bit-exact stationary fast-exit before FP subtract / sqrtf(0.0f).
    // When pos == prev_pos (all finite, so x - x == +0.0f) and ang == prev_ang
    // (t25_angle_diff_deg(a, a) == -0.0f == 0x80000000u), skip all FP math and avoid
    // dirtying the cache line when [self+0x2cc..0x2e0] is already canonical.
    {
        uint32_t px_u  = m_ld32(m, self + 0x278u);
        uint32_t py_u  = m_ld32(m, self + 0x27cu);
        uint32_t pz_u  = m_ld32(m, self + 0x280u);
        uint32_t ang_c = m_ld32(m, self + 0x2b4u);
        if (px_u  == m_ld32(m, self + 0x284u) &&
            py_u  == m_ld32(m, self + 0x288u) &&
            pz_u  == m_ld32(m, self + 0x28cu) &&
            ang_c == m_ld32(m, self + 0x2acu) &&
            (px_u & 0x7f800000u) != 0x7f800000u &&
            (py_u & 0x7f800000u) != 0x7f800000u &&
            (pz_u & 0x7f800000u) != 0x7f800000u) {
            uint32_t def_ang = m_ld32(m, m_ldp32(m, 0x042d1430u));
            if (m_ld32(m, self + 0x2ccu) == def_ang &&
                m_ld32(m, self + 0x2d0u) == 0u &&
                m_ld32(m, self + 0x2d4u) == 0u &&
                m_ld32(m, self + 0x2d8u) == 0u &&
                m_ld32(m, self + 0x2dcu) == 0u &&
                m_ld32(m, self + 0x2e0u) == 0x80000000u) {
                return;
            }
            m_st32(m, self + 0x2ccu, def_ang);
            m_st32(m, self + 0x2d0u, 0u);
            m_st32(m, self + 0x2d4u, 0u);
            m_st32(m, self + 0x2d8u, 0u);
            m_st32(m, self + 0x2dcu, 0u);
            m_st32(m, self + 0x2e0u, 0x80000000u);
            return;
        }
    }

    float dx = m_ldf32(m, self + 0x278u) - m_ldf32(m, self + 0x284u);
    float dy = m_ldf32(m, self + 0x27cu) - m_ldf32(m, self + 0x288u);
    float dz = m_ldf32(m, self + 0x280u) - m_ldf32(m, self + 0x28cu);
    m_stf32(m, self + 0x2d0u, dx);
    m_stf32(m, self + 0x2d4u, dy);
    m_stf32(m, self + 0x2d8u, dz);

    float hlen2 = (dx * dx) + (dz * dz);
    float hspeed = t25_sqrtf_checked(c, hlen2, 0x0102e4e8ull);
    m_stf32(m, self + 0x2dcu, hspeed);

    uint32_t def_ang = m_ld32(m, m_ldp32(m, 0x042d1430u));
    m_st32(m, self + 0x2ccu, def_ang);

    float abs_spd = (hspeed < 0.0f) ? t25_fneg(hspeed) : hspeed;
    const float eps = t25_u32_to_f32(0x34000000u);
    if (abs_spd > eps) {
        uint32_t heading = t25_calc_xz_angle(m, self + 0x284u, self + 0x278u);
        m_st32(m, self + 0x2ccu, heading);
    }

    uint32_t ang_prev = m_ld32(m, self + 0x2acu);
    uint32_t ang_cur  = m_ld32(m, self + 0x2b4u);
    float ang_delta = t25_angle_diff_deg(ang_prev, ang_cur);
    m_stf32(m, self + 0x2e0u, ang_delta);

    m_st64(m, self + 0x284u, m_ld64(m, self + 0x278u));
    m_st32(m, self + 0x28cu, m_ld32(m, self + 0x280u));
    m_st32(m, self + 0x2acu, m_ld32(m, self + 0x2b4u));
}

// ============================================================================
// 11. 0x017d8270: grp Player/NPC ground-aligned attach matrix solver (260 insns, 0.34% self)
// ============================================================================

ACNH_HOT void hle_game_017d8270(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self     = (uint32_t)c->x[0];
    uint32_t slot_idx = (uint32_t)c->x[1];
    uint32_t out_mat  = (uint32_t)c->x[2];

    uint64_t saved_sp = c->sp;
    uint32_t frame = (uint32_t)(saved_sp - 0xf0ull);
    c->sp = (uint64_t)frame;

    uint32_t packed_id;
    uint32_t hi_bits;
    if (slot_idx > 0x13u) {
        hi_bits = 0xffff0000u;
        packed_id = 0x0000ffffu;
    } else {
        int32_t s_slot = (int32_t)slot_idx;
        packed_id = m_ld32(m, (uint32_t)((int64_t)self + ((int64_t)s_slot << 2)) + 0xbd0u);
        if (packed_id <= 0xfffeffffu && ((~packed_id) & 0xffffu) != 0u) {
            hi_bits = packed_id & 0xffff0000u;
        } else {
            uint32_t mdl = m_ldp32(m, self + 0x8a8u);
            if (mdl == 0u) {
                hi_bits = 0xffff0000u;
                packed_id = 0x0000ffffu;
            } else {
                t25_call(c, 0x017cc070ull, 0x017d82d4ull);
                uint32_t name_tbl = (uint32_t)c->x[0];
                uint64_t name_str = m_ld64(m, (uint32_t)((int64_t)name_tbl + ((int64_t)s_slot << 3)));
                uint32_t ss_vtbl  = m_ldp32(m, 0x042d0668u) + 0x10u;
                m_st64(m, frame + 0x60u, (uint64_t)ss_vtbl);
                m_st64(m, frame + 0x68u, name_str);
                c->x[0] = (uint64_t)mdl;
                c->x[1] = (uint64_t)(frame + 0x60u);
                t25_call(c, 0x02ab6ad0ull, 0x017d82f4ull);
                packed_id = (uint32_t)c->x[0];
                hi_bits = packed_id & 0xffff0000u;
            }
        }
    }

    T25Vec4 row0_id = { 1.0f, 0.0f, 0.0f, 0.0f };
    T25Vec4 row1_id = { 0.0f, 1.0f, 0.0f, 0.0f };
    T25Vec4 row2_id = { 0.0f, 0.0f, 1.0f, 0.0f };
    m_stv4(m, frame + 0x60u, row0_id);
    m_stv4(m, frame + 0x70u, row1_id);
    m_stv4(m, frame + 0x80u, row2_id);

    if (((~packed_id) & 0xffffu) == 0u || (hi_bits + 0x00010000u) == 0u) {
        c->sp = saved_sp;
        c->x[0] = 0ull;
        return;
    }

    uint32_t mdl = m_ldp32(m, self + 0x8a8u);
    int32_t  lo16 = (int16_t)(packed_id & 0xffffu);
    int32_t  hi16 = (int32_t)hi_bits >> 16;
    uint32_t arr38 = m_ldp32(m, mdl + 0x38u);
    uint32_t holder = m_ldp32(m, (uint32_t)((int64_t)arr38 + ((int64_t)lo16 << 3)));
    uint32_t obj = m_ldp32(m, holder);
    uint32_t vtbl = m_ldp32(m, obj);
    uint32_t fn70 = m_ldp32(m, vtbl + 0x70u);

    m_stv4(m, frame + 0x00u, row1_id);
    m_stv4(m, frame + 0x10u, row0_id);
    m_stv4(m, frame + 0x20u, row2_id);

    c->x[0] = (uint64_t)obj;
    c->x[1] = (uint64_t)(frame + 0x60u);
    c->x[2] = (uint64_t)(uint32_t)hi16;
    t25_call(c, (uint64_t)fn70, 0x017d836cull);

    float m00 = m_ldf32(m, frame + 0x60u);
    float m01 = m_ldf32(m, frame + 0x64u);
    float m02 = m_ldf32(m, frame + 0x68u);
    uint32_t w03 = m_ld32(m, frame + 0x6cu);
    float m10 = m_ldf32(m, frame + 0x70u);
    float m11 = m_ldf32(m, frame + 0x74u);
    float m12 = m_ldf32(m, frame + 0x78u);
    uint32_t w13 = m_ld32(m, frame + 0x7cu);
    float m20 = m_ldf32(m, frame + 0x80u);
    float m21 = m_ldf32(m, frame + 0x84u);
    float m22 = m_ldf32(m, frame + 0x88u);
    uint32_t w23 = m_ld32(m, frame + 0x8cu);

    m_st32(m, frame + 0x50u, w03);
    m_st32(m, frame + 0x54u, w13);
    m_st32(m, frame + 0x58u, w23);
    m_st32(m, frame + 0x6cu, 0u);
    m_st32(m, frame + 0x7cu, 0u);
    m_st32(m, frame + 0x8cu, 0u);

    float fx = (m02 + (m00 * 0.0f + m01 * 0.0f)) + 0.0f;
    float fy = (m12 + (m10 * 0.0f + m11 * 0.0f)) + 0.0f;
    float fz = (m22 + (m20 * 0.0f + m21 * 0.0f)) + 0.0f;
    m_stf32(m, frame + 0x40u, fx);
    m_stf32(m, frame + 0x44u, fy);
    m_stf32(m, frame + 0x48u, fz);

    uint32_t zero_vec = m_ldp32(m, 0x042d06b0u);
    uint32_t heading = t25_calc_xz_angle(m, zero_vec, frame + 0x40u);
    m_st32(m, frame + 0x38u, heading);

    c->x[0] = (uint64_t)(frame + 0x50u);
    c->x[1] = 0ull;
    c->x[2] = 0ull;
    v_set_f32_zero_hi(c, 0, 0.0f);
    t25_call_017bccf0(c, 0x017d8414ull);
    float ground_y = v_get_f32(c, 0);

    c->x[0] = (uint64_t)(frame + 0x50u);
    t25_call(c, 0x017bd5d0ull, 0x017d8420ull);
    float nx = v_get_f32(c, 0);
    float ny = v_get_f32(c, 1);
    float nz = v_get_f32(c, 2);

    T25Vec4 v21 = m_ldv4(m, frame + 0x00u);
    T25Vec4 v20 = m_ldv4(m, frame + 0x10u);
    T25Vec4 v19 = m_ldv4(m, frame + 0x20u);

    float n0 = nx * 0.0f;
    float n2 = nz * 0.0f;
    float s5 = ((n2 + (ny + n0)) + 1.0f);
    const float eps_sing = t25_u32_to_f32(0x35a00000u);
    if (s5 > eps_sing) {
        float ny0 = ny * 0.0f;
        float s11 = ny0 - nx;
        float s13 = nz - ny0;
        float s12 = n0 - n2;
        float s0 = t25_sqrtf_checked(c, s5 + s5, 0x017d8478ull);
        float inv = 1.0f / s0;
        float qz = s11 * inv;
        float qx = s13 * inv;
        float qy = s12 * inv;
        float qw = s0 * 0.5f;

        float qz2 = qz + qz;
        float qy2 = qy + qy;
        float qx2 = qx + qx;
        float qw2 = qw + qw;

        float yy = qy * qy2;
        float zz = qz * qz2;
        float xx = qx * qx2;
        float xy = qy * qx2;
        float xz = qz * qx2;
        float yz = qz * qy2;
        float wz = qz * qw2;
        float wx = qx * qw2;
        float wy = qy * qw2;

        float one_m_xx = 1.0f - xx;
        v20.x = (1.0f - yy) - zz;
        v20.y = xy - wz;
        v20.z = wy + xz;
        v20.w = 0.0f;

        v21.x = wz + xy;
        v21.y = one_m_xx - zz;
        v21.z = yz - wx;
        v21.w = 0.0f;

        v19.x = xz - wy;
        v19.y = wx + yz;
        v19.z = one_m_xx - yy;
        v19.w = 0.0f;
    }

    uint32_t h = m_ld32(m, frame + 0x38u);
    float frac = (float)(h & 0x00ffffffu) * t25_u32_to_f32(0x33800000u);
    uint32_t sc_tbl = m_ldp32(m, 0x042d1428u);
    uint32_t sc_ent = sc_tbl + ((h >> 20) & 0xff0u);

    float s0_sin = m_ldf32(m, sc_tbl + 0x0u) + m_ldf32(m, sc_tbl + 0x4u) * 0.0f;
    float s0_cos = m_ldf32(m, sc_tbl + 0x8u) + m_ldf32(m, sc_tbl + 0xcu) * 0.0f;
    float hy_sin = m_ldf32(m, sc_ent + 0x0u) + frac * m_ldf32(m, sc_ent + 0x4u);
    float hy_cos = m_ldf32(m, sc_ent + 0x8u) + frac * m_ldf32(m, sc_ent + 0xcu);

    float s4_cs = s0_sin * s0_cos;
    float v3_0  = s0_cos * hy_cos;
    float v16_0 = s0_sin * hy_cos;
    float v17_0 = t25_fneg(hy_sin);

    float s6_sh = s0_sin * hy_sin;
    float v3_1  = (s0_cos * s6_sh) - s4_cs;
    float v16_1 = (s0_cos * s0_cos) + (s0_sin * s6_sh);
    float v17_1 = v16_0;

    float v3_2  = (s0_sin * s0_sin) + ((s0_cos * s0_cos) * hy_sin);
    float v16_2 = (s4_cs * hy_sin) - s4_cs;
    float v17_2 = v3_0;

    float r0x = 0.0f + fmaf(v17_0, v20.z, fmaf(v16_0, v20.y, v3_0 * v20.x));
    float r0y = 0.0f + fmaf(v17_1, v20.z, fmaf(v16_1, v20.y, v3_1 * v20.x));
    float r0z = 0.0f + fmaf(v17_2, v20.z, fmaf(v16_2, v20.y, v3_2 * v20.x));

    float r1x = 0.0f + fmaf(v17_0, v21.z, fmaf(v16_0, v21.y, v3_0 * v21.x));
    float r1y = 0.0f + fmaf(v17_1, v21.z, fmaf(v16_1, v21.y, v3_1 * v21.x));
    float r1z = 0.0f + fmaf(v17_2, v21.z, fmaf(v16_2, v21.y, v3_2 * v21.x));

    float r2x = 0.0f + fmaf(v17_0, v19.z, fmaf(v16_0, v19.y, v3_0 * v19.x));
    float r2y = 0.0f + fmaf(v17_1, v19.z, fmaf(v16_1, v19.y, v3_1 * v19.x));
    float r2z = 0.0f + fmaf(v17_2, v19.z, fmaf(v16_2, v19.y, v3_2 * v19.x));

    m_stf32(m, out_mat + 0x00u, r0x);
    m_stf32(m, out_mat + 0x04u, r0y);
    m_stf32(m, out_mat + 0x08u, r0z);
    m_st32 (m, out_mat + 0x0cu, m_ld32(m, frame + 0x50u));

    m_stf32(m, out_mat + 0x10u, r1x);
    m_stf32(m, out_mat + 0x14u, r1y);
    m_stf32(m, out_mat + 0x18u, r1z);
    m_stf32(m, out_mat + 0x1cu, ground_y);

    m_stf32(m, out_mat + 0x20u, r2x);
    m_stf32(m, out_mat + 0x24u, r2y);
    m_stf32(m, out_mat + 0x28u, r2z);
    m_st32 (m, out_mat + 0x2cu, m_ld32(m, frame + 0x58u));

    c->sp = saved_sp;
    c->x[0] = 1ull;
}

// ============================================================================
// Registration table
// ============================================================================

static const GameHotHleEntry g_game_hot_hle_t25_phive_grp_table[] = {
    { 0x03085a30u, hle_game_03085a30, "game_03085a30_hk_collider_set_tf_vel" },
    { 0x02a10870u, hle_game_02a10870, "game_02a10870_sead_quat_slerp" },
    { 0x02f51670u, hle_game_02f51670, "game_02f51670_phive_bone_slerp_loop" },
    { 0x02f59220u, hle_game_02f59220, "game_02f59220_phive_aim_swing_twist" },
    { 0x02f4a330u, hle_game_02f4a330, "game_02f4a330_phive_aim_constraint_eval" },
    { 0x02f2f640u, hle_game_02f2f640, "game_02f2f640_phive_anim_find_10" },
    { 0x02f2bb50u, hle_game_02f2bb50, "game_02f2bb50_phive_anim_find_10_thunk" },
    { 0x02f2f4d0u, hle_game_02f2f4d0, "game_02f2f4d0_phive_anim_find_08" },
    { 0x02f2bb40u, hle_game_02f2bb40, "game_02f2bb40_phive_anim_find_08_thunk" },
    { 0x02f46fa0u, hle_game_02f46fa0, "game_02f46fa0_phive_bone_xform_pt" },
    { 0x02f57a20u, hle_game_02f57a20, "game_02f57a20_phive_skel_reset_loop" },
    { 0x0102e470u, hle_game_0102e470, "game_0102e470_grp_actor_move_step" },
    { 0x017d8270u, hle_game_017d8270, "game_017d8270_grp_ground_align_mtx" },
};

const GameHotHleEntry *game_hot_hle_t25_phive_grp_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t25_phive_grp_table) /
                                sizeof(g_game_hot_hle_t25_phive_grp_table[0]));
    }
    return g_game_hot_hle_t25_phive_grp_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t25_phive_grp_register(void) {
    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t25_phive_grp_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
