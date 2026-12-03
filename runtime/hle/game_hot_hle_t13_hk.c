// Native C HLE implementations of Tier-13 ACNH v1.0.0 Havok Cloth & hkMonitorStream hotspots:
//   - 0x02fb7d70: hkMonitorStream::timerBegin  (2-insn early-out when disabled/full, zero rt_ticks())
//   - 0x02fb7de0: hkMonitorStream::timerEnd    (2-insn early-out when disabled/full, zero rt_ticks())
//   - 0x02f56d70: Havok Quat->3x4 Matrix + Bone Transform
//   - 0x0318a380: hclMeshBoneDeformOperator    (triangle-basis bone deform + exact ARM64 frsqrte/frsqrts)
//   - 0x030a3dd0: hclBoneSpaceSkinPOperator    (1..4-bone bone-space skinning, vec4 & vec3)
//   - 0x030b2120: hclObjectSpaceSkinPOperator  (1..8-bone object-space skinning, packed & unpacked, vec4 & vec3)
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// FP contraction is disabled so separate ARM64 fmul+fadd stay 0-ULP bit-exact.
// ZERO lwarx/stwcx. emitted in this TU.
// All callee-saved guest registers (x[19]..x[29], x[30], sp) are strictly preserved across every call.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle_t13_hk.h"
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
// Common endian-safe, raw-word, FP bitcast, and dispatch helpers
// ============================================================================

ACNH_ALWAYS_INLINE uint8_t  m_ld8(const uint8_t *m, uint32_t a)   { return le_ld8(m + a); }
ACNH_ALWAYS_INLINE uint16_t m_ld16(const uint8_t *m, uint32_t a)  { return le_ld16(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ld32(const uint8_t *m, uint32_t a)  { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE uint64_t m_ld64(const uint8_t *m, uint32_t a)  { return le_ld64(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ldp32(const uint8_t *m, uint32_t a) { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE float    m_ldf32(const uint8_t *m, uint32_t a) { return le_ldf32(m + a); }

ACNH_ALWAYS_INLINE void m_st16(uint8_t *m, uint32_t a, uint16_t v) { le_st16(m + a, v); }
ACNH_ALWAYS_INLINE void m_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64(m + a, v); }
ACNH_ALWAYS_INLINE void m_stf32(uint8_t *m, uint32_t a, float v)   { le_stf32(m + a, v); }

// Raw host-endian 32-bit word copy (zero endian swaps on Big-Endian PPC32 for opaque 32-bit words).
ACNH_ALWAYS_INLINE uint32_t m_ldraw32(const uint8_t *m, uint32_t a) {
    return *(const acnh_u32u *)(m + a);
}
ACNH_ALWAYS_INLINE void m_straw32(uint8_t *m, uint32_t a, uint32_t v) {
    *(acnh_u32u *)(m + a) = v;
}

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
ACNH_ALWAYS_INLINE float hk_fneg_f32(float f) {
    return u32_to_f32(f32_to_u32(f) ^ 0x80000000u);
}

// Fast guest call preserving caller's LR (c->x[30]) while setting the exact AArch64 return address.
ACNH_ALWAYS_INLINE void hk_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

// Fast guest tail-call preserving caller's LR (c->x[30]).
ACNH_ALWAYS_INLINE void hk_tail_call(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

// Direct system tick getter: zero-hop rt_ticks() on Wii U, PLT 0x0320e420 in standalone Unicorn tests.
ACNH_ALWAYS_INLINE uint64_t hk_get_system_tick(Cpu *c, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    hk_call(c, 0x0320e420ull, ret_lr);
    return c->x[0];
#else
    (void)c;
    (void)ret_lr;
    return rt_ticks();
#endif
}

// Havok TLS lookup: direct guest TLS read on Wii U, calls 0x02f86e40(uint16_t key) in standalone Unicorn tests.
ACNH_ALWAYS_INLINE uint64_t hk_tls_get(Cpu *c, uint16_t key, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = (uint64_t)key;
    hk_call(c, 0x02f86e40ull, ret_lr);
    return c->x[0];
#else
    (void)ret_lr;
    const uint8_t *m = c->mem;
    uint32_t tp = (uint32_t)le_ld64(m + (uint32_t)c->tpidrro + 0x1f8u);
    uint32_t arr = (uint32_t)le_ld64(m + tp + 0x80u + (le_ld32(m + 0x04aa4094u) << 3));
    return le_ld64(m + arr + (((uint32_t)key & 0xffffu) << 3));
#endif
}

// ============================================================================
// Exact AArch64 FRSQRTE / FRSQRTS (float32, RN default) for 0x0318a380
// ============================================================================

static const uint8_t hk_rsqrt_tab[384] = {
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

static inline float hk_arm_frsqrte_f32(float a) {
    uint32_t x   = f32_to_u32(a);
    uint32_t s   = x & 0x80000000u;
    uint32_t mag = x & 0x7fffffffu;
    if (mag > 0x7f800000u) return u32_to_f32(x | 0x00400000u);
    if (mag == 0u)         return u32_to_f32(s | 0x7f800000u);
    if (s)                 return u32_to_f32(0x7fc00000u);
    if (mag == 0x7f800000u) return 0.0f;
    int32_t  e    = (int32_t)(x >> 23);
    uint32_t frac = x & 0x7fffffu;
    if (e == 0) {
        while (!(frac >> 22)) { frac <<= 1; e--; }
        frac = (frac << 1) & 0x7fffffu;
    }
    int      scaled = (e & 1) ? (128 | (int)(frac >> 16)) : (256 | (int)(frac >> 15));
    int32_t  re     = (380 - e) / 2;
    uint32_t est    = (uint32_t)hk_rsqrt_tab[scaled - 128];
    return u32_to_f32(((uint32_t)re << 23) | (est << 15));
}

static inline float hk_arm_frsqrts_f32(float a, float b) {
    uint32_t ua = f32_to_u32(a) & 0x7fffffffu;
    uint32_t ub = f32_to_u32(b) & 0x7fffffffu;
    if ((ua == 0x7f800000u && ub == 0u) || (ua == 0u && ub == 0x7f800000u)) {
        return 1.5f;
    }
    if (ua >= 0x01000000u) return fmaf(hk_fneg_f32(a) * 0.5f, b, 1.5f);
    if (ub >= 0x01000000u) return fmaf(hk_fneg_f32(a), b * 0.5f, 1.5f);
    return fmaf(hk_fneg_f32(a), b, 3.0f) * 0.5f;
}

// Single Newton-Raphson step matching ARM64:
//   frsqrte r, d; fmul r2, r, r; frsqrts s, d, r2; fcmle mask, d, #0.0; fmul r, r, s; bic r, r, mask
static inline float hk_arm_rsqrt1_safe_f32(float d) {
    float r = hk_arm_frsqrte_f32(d);
    float s = hk_arm_frsqrts_f32(d, r * r);
    float out = r * s;
    if (d <= 0.0f) return 0.0f;
    return out;
}

// ============================================================================
// 1 & 2. hkMonitorStream::timerBegin (0x02fb7d70) & timerEnd (0x02fb7de0)
// ============================================================================

static __attribute__((noinline)) void hk_timer_begin_slow(Cpu *c, uint64_t self, uint64_t name) {
    uint8_t *m = c->mem;

    uint64_t hook = m_ld64(m, 0x04aa4f98u);
    if (hook != 0ull) {
        uint64_t saved_sp = c->sp;
        c->sp   = saved_sp - 0x30ull;
        c->x[0] = name + 2ull;
        c->x[1] = m_ld64(m, 0x04aa4fa8u);
        hk_call(c, hook, 0x02fb7da4ull);
        c->sp   = saved_sp;
    }

    uint32_t self32 = (uint32_t)self;
    uint64_t cur    = m_ld64(m, self32 + 0x08u);
    uint64_t end    = m_ld64(m, self32 + 0x10u);
    uint64_t next   = (cur + 0x17ull) & ~7ull;
    if (end < next) {
        return;
    }

    m_st64(m, self32 + 0x08u, next);
    if (cur != 0ull) {
        uint32_t cur32 = (uint32_t)cur;
        m_st64(m, cur32 + 0x00u, name);
        uint64_t saved_sp = c->sp;
        c->sp = saved_sp - 0x30ull;
        uint64_t ticks = hk_get_system_tick(c, 0x02fb7dc8ull);
        c->sp = saved_sp;
        m_st64(m, cur32 + 0x08u, ticks);
    }
}

static __attribute__((noinline)) void hk_timer_end_slow(Cpu *c, uint64_t self, uint64_t name, int allow_tail) {
    uint8_t *m = c->mem;

    uint32_t self32 = (uint32_t)self;
    uint64_t cur    = m_ld64(m, self32 + 0x08u);
    uint64_t end    = m_ld64(m, self32 + 0x10u);
    uint64_t next   = (cur + 0x17ull) & ~7ull;
    if (end >= next) {
        m_st64(m, self32 + 0x08u, next);
        if (cur != 0ull) {
            uint32_t cur32 = (uint32_t)cur;
            m_st64(m, cur32 + 0x00u, name);
            uint64_t saved_sp = c->sp;
            c->sp = saved_sp - 0x20ull;
            uint64_t ticks = hk_get_system_tick(c, 0x02fb7e10ull);
            c->sp = saved_sp;
            m_st64(m, cur32 + 0x08u, ticks);
        }
    }

    uint64_t hook = m_ld64(m, 0x04aa4fa0u);
    if (hook != 0ull) {
        c->x[0] = m_ld64(m, 0x04aa4fa8u);
        c->x[1] = hook;
        if (allow_tail) {
            hk_tail_call(c, hook);
        } else {
            hk_call(c, hook, 0x02fb7e34ull);
        }
    }
}

// Leaf fast-path: zero stack frame, zero mflr/mtlr, zero rt_ticks() when disabled/full!
ACNH_ALWAYS_INLINE void hk_timer_begin_impl(Cpu *c, uint64_t self, uint64_t name) {
    const uint8_t *m = c->mem;
    uint32_t hook_or = m_ldraw32(m, 0x04aa4f98u) | m_ldraw32(m, 0x04aa4f9cu);
    uint32_t self32  = (uint32_t)self;
    uint64_t cur     = m_ld64(m, self32 + 0x08u);
    uint64_t end     = m_ld64(m, self32 + 0x10u);
    uint64_t next    = (cur + 0x17ull) & ~7ull;
    if (__builtin_expect(hook_or == 0u && end < next, 1)) {
        return;
    }
    hk_timer_begin_slow(c, self, name);
}

ACNH_ALWAYS_INLINE void hk_timer_end_impl(Cpu *c, uint64_t self, uint64_t name, int allow_tail) {
    const uint8_t *m = c->mem;
    uint32_t self32  = (uint32_t)self;
    uint64_t cur     = m_ld64(m, self32 + 0x08u);
    uint64_t end     = m_ld64(m, self32 + 0x10u);
    uint64_t next    = (cur + 0x17ull) & ~7ull;
    uint32_t hook_or = m_ldraw32(m, 0x04aa4fa0u) | m_ldraw32(m, 0x04aa4fa4u);
    if (__builtin_expect(hook_or == 0u && end < next, 1)) {
        return;
    }
    hk_timer_end_slow(c, self, name, allow_tail);
}

ACNH_HOT void hle_game_02fb7d70(Cpu *c) {
    hk_timer_begin_impl(c, c->x[0], c->x[1]);
}

ACNH_HOT void hle_game_02fb7de0(Cpu *c) {
    hk_timer_end_impl(c, c->x[0], c->x[1], 1);
}

// ============================================================================
// 3. Havok Quat->3x4 Matrix + Bone Transform (0x02f56d70, 137 insns)
// ============================================================================

ACNH_ALWAYS_INLINE void hk_quat_to_mat3x3_rows(uint8_t *m, uint32_t src_va, uint32_t dst_mat_va) {
    float qx = m_ldf32(m, src_va + 0x00u);
    float qy = m_ldf32(m, src_va + 0x04u);
    float qz = m_ldf32(m, src_va + 0x08u);
    float qw = m_ldf32(m, src_va + 0x0cu);

    float y2 = qy + qy;
    float w2 = qw + qw;
    float z2 = qz + qz;
    float x2 = qx + qx;

    float yy = qy * y2;
    float yz = y2 * qz;
    float zz = qz * z2;
    float xx = qx * x2;
    float xy = qy * x2;
    float xz = qz * x2;
    float zw = qz * w2;
    float xw = qx * w2;
    float yw = qy * w2;

    float one_m_yy = 1.0f - yy;
    float one_m_xx = 1.0f - xx;

    // Row 0: [sp+0x10..0x18]
    m_stf32(m, dst_mat_va + 0x00u, one_m_yy - zz);
    m_stf32(m, dst_mat_va + 0x04u, xy - zw);
    m_stf32(m, dst_mat_va + 0x08u, xz + yw);

    // Row 1: [sp+0x20..0x28]
    m_stf32(m, dst_mat_va + 0x10u, xy + zw);
    m_stf32(m, dst_mat_va + 0x14u, one_m_xx - zz);
    m_stf32(m, dst_mat_va + 0x18u, yz - xw);

    // Row 2: [sp+0x30..0x38]
    m_stf32(m, dst_mat_va + 0x20u, xz - yw);
    m_stf32(m, dst_mat_va + 0x24u, yz + xw);
    m_stf32(m, dst_mat_va + 0x28u, one_m_xx - yy);
}

ACNH_HOT void hle_game_02f56d70(Cpu *c) {
    uint8_t *m = c->mem;

    uint32_t self_va     = (uint32_t)c->x[0];
    uint32_t src_va      = (uint32_t)c->x[1];
    uint32_t bone_idx_u  = (uint32_t)c->x[2];
    int64_t  bone_idx_s  = (int64_t)(int32_t)bone_idx_u;
    uint32_t write_rot   = (uint32_t)c->x[3] & 1u;
    uint32_t write_trans = (uint32_t)c->x[4] & 1u;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x80ull);
    c->sp = (uint64_t)sp_va;

    if (write_rot && write_trans) {
        hk_quat_to_mat3x3_rows(m, src_va, sp_va + 0x10u);
        m_straw32(m, sp_va + 0x1cu, m_ldraw32(m, src_va + 0x10u));
        m_straw32(m, sp_va + 0x2cu, m_ldraw32(m, src_va + 0x14u));
        m_straw32(m, sp_va + 0x3cu, m_ldraw32(m, src_va + 0x18u));
    } else {
        uint32_t x8   = m_ldp32(m, self_va + 0x28u);
        int64_t  skel = (int64_t)(int16_t)m_ld16(m, self_va + 0x30u);
        uint32_t cnt  = m_ld32(m, self_va + 0x08u);
        uint32_t arr  = m_ldp32(m, x8 + 0x38u);
        uint32_t slot = m_ldp32(m, arr + (uint32_t)(skel << 3));
        uint32_t obj  = m_ldp32(m, slot);
        uint32_t vtbl = m_ldp32(m, obj);
        uint64_t vfn  = m_ld64(m, vtbl + 0x60u);

        uint32_t map_va = m_ldp32(m, self_va + 0x10u);
        int64_t  idx    = (cnt > bone_idx_u) ? bone_idx_s : 0;
        int32_t  mapped = (int32_t)(int16_t)m_ld16(m, map_va + (uint32_t)(idx << 1));

        c->x[0] = (uint64_t)obj;
        c->x[1] = (uint64_t)(sp_va + 0x10u);
        c->x[2] = (uint64_t)sp_va;
        c->x[3] = (uint64_t)(uint32_t)mapped;
        hk_call(c, vfn, 0x02f56e88ull);

        if (write_rot) {
            // Exact stack scratch copy from 0x02f56e8c..0x02f56e9c
            m_straw32(m, sp_va + 0x00u, m_ldraw32(m, sp_va + 0x1cu));
            m_straw32(m, sp_va + 0x04u, m_ldraw32(m, sp_va + 0x2cu));
            m_straw32(m, sp_va + 0x08u, m_ldraw32(m, sp_va + 0x3cu));
            hk_quat_to_mat3x3_rows(m, src_va, sp_va + 0x10u);
        } else if (write_trans) {
            m_straw32(m, sp_va + 0x1cu, m_ldraw32(m, src_va + 0x10u));
            m_straw32(m, sp_va + 0x2cu, m_ldraw32(m, src_va + 0x14u));
            m_straw32(m, sp_va + 0x3cu, m_ldraw32(m, src_va + 0x18u));
        }
    }

    // Tail call to 0x02ab6b50(self->0x28, sp, sp+0x10, [0x042d17a8])
    uint32_t cnt2   = m_ld32(m, self_va + 0x08u);
    uint32_t map2   = m_ldp32(m, self_va + 0x10u);
    int64_t  idx2   = (cnt2 > bone_idx_u) ? bone_idx_s : 0;
    uint16_t bone_h = m_ld16(m, map2 + (uint32_t)(idx2 << 1));
    uint16_t skel_h = m_ld16(m, self_va + 0x30u);

    m_st16(m, sp_va + 0x00u, skel_h);
    m_st16(m, sp_va + 0x02u, bone_h);

    c->x[0] = m_ld64(m, self_va + 0x28u);
    c->x[1] = (uint64_t)sp_va;
    c->x[2] = (uint64_t)(sp_va + 0x10u);
    c->x[3] = m_ld64(m, 0x042d17a8u);
    hk_call(c, 0x02ab6b50ull, 0x02f56f7cull);

    c->sp = saved_sp;
}

// ============================================================================
// 4. hclMeshBoneDeformOperator (0x0318a380, 165 insns)
// ============================================================================

ACNH_HOT void hle_game_0318a380(Cpu *c) {
    uint8_t *m = c->mem;

    uint32_t self_va  = (uint32_t)c->x[0];
    uint32_t mesh_va  = (uint32_t)c->x[1];
    uint32_t xform_va = (uint32_t)c->x[2];

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    uint32_t ms_key_va = m_ldp32(m, 0x0432a848u);
    uint64_t ms = hk_tls_get(c, m_ld16(m, ms_key_va), 0x0318a3acull);
    if (__builtin_expect(ms != 0ull, 0)) {
        hk_timer_begin_impl(c, ms, 0x039553cdull); // "TtMesh Bone Deform"
    }

    if (m_ld32(m, mesh_va + 0x38u) == 0u) {
        c->sp = saved_sp;
        return; // Exact match: 0x0318a3c0 cbz w8, #0x318a604 skips timerEnd
    }

    int32_t count = (int32_t)m_ld32(m, self_va + 0x58u);
    if (count >= 1) {
        uint32_t tri_base  = m_ldp32(m, mesh_va + 0x30u);
        uint32_t pos_base  = m_ldp32(m, mesh_va + 0x18u);
        uint32_t out_base  = m_ldp32(m, xform_va + 0x18u);
        uint32_t rest_p    = m_ldp32(m, self_va + 0x60u);
        uint32_t pair_p    = m_ldp32(m, self_va + 0x50u);
        uint32_t const_va  = m_ldp32(m, 0x043275e0u);
        float    k_third_x = m_ldf32(m, const_va + 0x160u);
        float    k_third_y = m_ldf32(m, const_va + 0x164u);
        float    k_third_z = m_ldf32(m, const_va + 0x168u);
        float    k_one     = m_ldf32(m, const_va + 0x60u);

        do {
            uint32_t bone_off = (uint32_t)m_ld16(m, pair_p + 0x00u);
            uint32_t tri_off  = (uint32_t)m_ld16(m, pair_p + 0x02u);
            pair_p += 4u;

            uint32_t tri_p = tri_base + tri_off;
            uint32_t i0 = (uint32_t)m_ld16(m, tri_p + 0x00u);
            uint32_t i1 = (uint32_t)m_ld16(m, tri_p + 0x02u);
            uint32_t i2 = (uint32_t)m_ld16(m, tri_p + 0x04u);

            uint32_t p0_va = pos_base + (i0 << 4);
            uint32_t p1_va = pos_base + (i1 << 4);
            uint32_t p2_va = pos_base + (i2 << 4);

            float p0x = m_ldf32(m, p0_va + 0x00u), p0y = m_ldf32(m, p0_va + 0x04u), p0z = m_ldf32(m, p0_va + 0x08u);
            float p1x = m_ldf32(m, p1_va + 0x00u), p1y = m_ldf32(m, p1_va + 0x04u), p1z = m_ldf32(m, p1_va + 0x08u);
            float p2x = m_ldf32(m, p2_va + 0x00u), p2y = m_ldf32(m, p2_va + 0x04u), p2z = m_ldf32(m, p2_va + 0x08u);

            // Local rest vectors: q19 = [rest+0x00], q20 = [rest+0x20], q7 = [rest+0x30]
            float r0x = m_ldf32(m, rest_p + 0x00u), r0y = m_ldf32(m, rest_p + 0x04u), r0z = m_ldf32(m, rest_p + 0x08u), r0w = m_ldf32(m, rest_p + 0x0cu);
            float r2x = m_ldf32(m, rest_p + 0x20u), r2y = m_ldf32(m, rest_p + 0x24u), r2z = m_ldf32(m, rest_p + 0x28u), r2w = m_ldf32(m, rest_p + 0x2cu);
            float r3x = m_ldf32(m, rest_p + 0x30u), r3y = m_ldf32(m, rest_p + 0x34u), r3z = m_ldf32(m, rest_p + 0x38u), r3w = m_ldf32(m, rest_p + 0x3cu);
            rest_p += 0x40u;

            // Centroid C = ((P0 + P1) + P2) * (1/3)
            float cx = ((p0x + p1x) + p2x) * k_third_x;
            float cy = ((p0y + p1y) + p2y) * k_third_y;
            float cz = ((p0z + p1z) + p2z) * k_third_z;

            // Edges e0 = P0 - C, e1 = P1 - C
            float e0x = p0x - cx, e0y = p0y - cy, e0z = p0z - cz;
            float e1x = p1x - cx, e1y = p1y - cy, e1z = p1z - cz;

            // Triangle normal n = e0 x e1
            float nx = e0y * e1z - e1y * e0z;
            float ny = e0z * e1x - e1z * e0x;
            float nz = e0x * e1y - e1x * e0y;

            // Transform r0 -> A, r2 -> Z_raw, r3 -> T (exact ARM64 addition order!)
            float ax = (cx * r0w) + (((e0x * r0x) + (e1x * r0y)) + (nx * r0z));
            float ay = (cy * r0w) + (((e0y * r0x) + (e1y * r0y)) + (ny * r0z));
            float az = (cz * r0w) + (((e0z * r0x) + (e1z * r0y)) + (nz * r0z));

            float zx = (cx * r2w) + (((e0x * r2x) + (e1x * r2y)) + (nx * r2z));
            float zy = (cy * r2w) + (((e0y * r2x) + (e1y * r2y)) + (ny * r2z));
            float zz = (cz * r2w) + (((e0z * r2x) + (e1z * r2y)) + (nz * r2z));

            float tx = (cx * r3w) + (((e0x * r3x) + (e1x * r3y)) + (nx * r3z));
            float ty = (cy * r3w) + (((e0y * r3x) + (e1y * r3y)) + (ny * r3z));
            float tz = (cz * r3w) + (((e0z * r3x) + (e1z * r3y)) + (nz * r3z));

            // Y_raw = Z_raw x A
            float yx = zy * az - ay * zz;
            float yy = zz * ax - az * zx;
            float yz = zx * ay - ax * zy;

            // X_raw = Y_raw x Z_raw (ARM64: v16 = Z.yzx * Y.xyz - Z.xyz * Y.yzx)
            float xx = zz * yy - zy * yz;
            float xy = zx * yz - zz * yx;
            float xz = zy * yx - zx * yy;

            // Normalize Z, Y, X using exact 1-step ARM64 frsqrte + frsqrts
            float inv_z = hk_arm_rsqrt1_safe_f32((zx * zx + zy * zy) + zz * zz);
            float inv_y = hk_arm_rsqrt1_safe_f32((yx * yx + yy * yy) + yz * yz);
            float inv_x = hk_arm_rsqrt1_safe_f32((xx * xx + xy * xy) + xz * xz);

            uint32_t dst = out_base + bone_off;
            m_stf32(m, dst + 0x00u, xx * inv_x);
            m_stf32(m, dst + 0x04u, xy * inv_x);
            m_stf32(m, dst + 0x08u, xz * inv_x);
            m_stf32(m, dst + 0x0cu, 0.0f);

            m_stf32(m, dst + 0x10u, yx * inv_y);
            m_stf32(m, dst + 0x14u, yy * inv_y);
            m_stf32(m, dst + 0x18u, yz * inv_y);
            m_stf32(m, dst + 0x1cu, 0.0f);

            m_stf32(m, dst + 0x20u, zx * inv_z);
            m_stf32(m, dst + 0x24u, zy * inv_z);
            m_stf32(m, dst + 0x28u, zz * inv_z);
            m_stf32(m, dst + 0x2cu, 0.0f);

            m_stf32(m, dst + 0x30u, tx);
            m_stf32(m, dst + 0x34u, ty);
            m_stf32(m, dst + 0x38u, tz);
            m_stf32(m, dst + 0x3cu, k_one);
        } while (--count != 0);
    }

    uint64_t ms_end = hk_tls_get(c, m_ld16(m, ms_key_va), 0x0318a5e8ull);
    c->sp = saved_sp;
    if (__builtin_expect(ms_end != 0ull, 0)) {
        hk_timer_end_impl(c, ms_end, 0x0396dc87ull, 1); // "Et"
    }
}

// ============================================================================
// Shared Havok hkLifoAllocator inline bump alloc/free helpers
// ============================================================================

ACNH_ALWAYS_INLINE uint32_t hk_lifo_get_alloc(Cpu *c, uint64_t ret_lr) {
    uint8_t *m = c->mem;
    uint32_t key_va = m_ldp32(m, 0x043276f8u);
    uint64_t alloc  = hk_tls_get(c, m_ld16(m, key_va), ret_lr);
    if (alloc == 0ull) {
        uint32_t fb_va = m_ldp32(m, 0x04329f00u);
        alloc = m_ld64(m, fb_va);
    }
    return (uint32_t)alloc;
}

static uint32_t hk_lifo_alloc_matrices(Cpu *c, uint32_t num_bones, uint64_t tls_lr, uint64_t slow_lr) {
    if (num_bones == 0u) return 0u;
    uint8_t *m = c->mem;
    uint32_t alloc = hk_lifo_get_alloc(c, tls_lr);
    uint64_t sz = (uint64_t)(int64_t)(int32_t)(((num_bones << 6) + 0x7fu) & ~0x7fu);
    uint64_t slab_max = m_ld64(m, alloc + 0x10u);
    if (__builtin_expect(slab_max >= sz, 1)) {
        uint64_t cur = m_ld64(m, alloc + 0x18u);
        uint64_t end = m_ld64(m, alloc + 0x20u);
        uint64_t nxt = cur + sz;
        if (__builtin_expect(end >= nxt, 1)) {
            m_st64(m, alloc + 0x18u, nxt);
            return (uint32_t)cur;
        }
    }
    c->x[0] = (uint64_t)alloc;
    c->x[1] = sz;
    hk_call(c, 0x02f84270ull, slow_lr);
    return (uint32_t)c->x[0];
}

static void hk_lifo_free_matrices(Cpu *c, uint32_t scratch, uint32_t num_bones, uint64_t tls_lr, uint64_t slow_lr) {
    uint8_t *m = c->mem;
    uint32_t alloc = hk_lifo_get_alloc(c, tls_lr);
    uint64_t sz = (uint64_t)(int64_t)(int32_t)(((num_bones << 6) + 0x7fu) & ~0x7fu);
    uint64_t slab_max = m_ld64(m, alloc + 0x10u);
    if (__builtin_expect(slab_max >= sz, 1)) {
        uint64_t cur = m_ld64(m, alloc + 0x18u);
        if (__builtin_expect(cur == (uint64_t)scratch + sz, 1)) {
            uint64_t first = m_ld64(m, alloc + 0x28u);
            if (__builtin_expect(first != (uint64_t)scratch, 1)) {
                m_st64(m, alloc + 0x18u, (uint64_t)scratch);
                return;
            }
        }
    }
    c->x[0] = (uint64_t)alloc;
    c->x[1] = (uint64_t)scratch;
    c->x[2] = sz;
    hk_call(c, 0x02f846e0ull, slow_lr);
}

// ============================================================================
// 5. hclBoneSpaceSkinPOperator (0x030a3dd0, 1586 insns)
// ============================================================================

// Multiply 4x4 worldFromMesh matrix W (4 columns w0..w3) by bone matrix M (m0..m3)
// Exact ARM64 evaluation order from 0x030a3ef0..0x030a3f6c.
ACNH_ALWAYS_INLINE void hk_skinp_mul_bone(uint8_t *m, uint32_t dst_va, uint32_t src_va,
                                                 const float w0[4], const float w1[4],
                                                 const float w2[4], const float w3[4]) {
    float m0x = m_ldf32(m, src_va + 0x00u), m0y = m_ldf32(m, src_va + 0x04u), m0z = m_ldf32(m, src_va + 0x08u);
    float m1x = m_ldf32(m, src_va + 0x10u), m1y = m_ldf32(m, src_va + 0x14u), m1z = m_ldf32(m, src_va + 0x18u);
    float m2x = m_ldf32(m, src_va + 0x20u), m2y = m_ldf32(m, src_va + 0x24u), m2z = m_ldf32(m, src_va + 0x28u);
    float m3x = m_ldf32(m, src_va + 0x30u), m3y = m_ldf32(m, src_va + 0x34u), m3z = m_ldf32(m, src_va + 0x38u);

    for (int lane = 0; lane < 4; lane++) {
        float c0 = (w0[lane] * m0x + w1[lane] * m0y) + w2[lane] * m0z;
        float c1 = (w0[lane] * m1x + w1[lane] * m1y) + w2[lane] * m1z;
        float c2 = (w0[lane] * m2x + w1[lane] * m2y) + w2[lane] * m2z;
        // Exact order from 0x030a3f40..0x030a3f60: t2 + (t1 + (w3 + t0))
        float c3 = ((w3[lane] + w0[lane] * m3x) + w1[lane] * m3y) + w2[lane] * m3z;
        m_stf32(m, dst_va + 0x00u + (uint32_t)(lane << 2), c0);
        m_stf32(m, dst_va + 0x10u + (uint32_t)(lane << 2), c1);
        m_stf32(m, dst_va + 0x20u + (uint32_t)(lane << 2), c2);
        m_stf32(m, dst_va + 0x30u + (uint32_t)(lane << 2), c3);
    }
}

// Transform one bone-space localP (x, y, z, w) by 4x4 bone matrix M at mat_va (3 or 4 lanes).
#define SKINP_XFORM_BONE_4(m, mat_va, lx, ly, lz, lw, ox, oy, oz, ow) do { \
    float _m0x = m_ldf32(m, (mat_va) + 0x00u), _m0y = m_ldf32(m, (mat_va) + 0x04u), \
          _m0z = m_ldf32(m, (mat_va) + 0x08u), _m0w = m_ldf32(m, (mat_va) + 0x0cu); \
    float _m1x = m_ldf32(m, (mat_va) + 0x10u), _m1y = m_ldf32(m, (mat_va) + 0x14u), \
          _m1z = m_ldf32(m, (mat_va) + 0x18u), _m1w = m_ldf32(m, (mat_va) + 0x1cu); \
    float _m2x = m_ldf32(m, (mat_va) + 0x20u), _m2y = m_ldf32(m, (mat_va) + 0x24u), \
          _m2z = m_ldf32(m, (mat_va) + 0x28u), _m2w = m_ldf32(m, (mat_va) + 0x2cu); \
    float _m3x = m_ldf32(m, (mat_va) + 0x30u), _m3y = m_ldf32(m, (mat_va) + 0x34u), \
          _m3z = m_ldf32(m, (mat_va) + 0x38u), _m3w = m_ldf32(m, (mat_va) + 0x3cu); \
    (ox) = (((_m0x * (lx)) + (_m1x * (ly))) + (_m2x * (lz))) + (_m3x * (lw)); \
    (oy) = (((_m0y * (lx)) + (_m1y * (ly))) + (_m2y * (lz))) + (_m3y * (lw)); \
    (oz) = (((_m0z * (lx)) + (_m1z * (ly))) + (_m2z * (lz))) + (_m3z * (lw)); \
    (ow) = (((_m0w * (lx)) + (_m1w * (ly))) + (_m2w * (lz))) + (_m3w * (lw)); \
} while (0)

#define SKINP_XFORM_BONE_3(m, mat_va, lx, ly, lz, lw, ox, oy, oz) do { \
    float _m0x = m_ldf32(m, (mat_va) + 0x00u), _m0y = m_ldf32(m, (mat_va) + 0x04u), _m0z = m_ldf32(m, (mat_va) + 0x08u); \
    float _m1x = m_ldf32(m, (mat_va) + 0x10u), _m1y = m_ldf32(m, (mat_va) + 0x14u), _m1z = m_ldf32(m, (mat_va) + 0x18u); \
    float _m2x = m_ldf32(m, (mat_va) + 0x20u), _m2y = m_ldf32(m, (mat_va) + 0x24u), _m2z = m_ldf32(m, (mat_va) + 0x28u); \
    float _m3x = m_ldf32(m, (mat_va) + 0x30u), _m3y = m_ldf32(m, (mat_va) + 0x34u), _m3z = m_ldf32(m, (mat_va) + 0x38u); \
    (ox) = (((_m0x * (lx)) + (_m1x * (ly))) + (_m2x * (lz))) + (_m3x * (lw)); \
    (oy) = (((_m0y * (lx)) + (_m1y * (ly))) + (_m2y * (lz))) + (_m3y * (lw)); \
    (oz) = (((_m0z * (lx)) + (_m1z * (ly))) + (_m2z * (lz))) + (_m3z * (lw)); \
} while (0)

static ACNH_HOT void hk_skinp_run_chunks_vec4(uint8_t *m, uint32_t self_va, uint32_t mesh_va,
                                              uint32_t scratch, uint32_t local_p) {
    int32_t num_chunks = (int32_t)m_ld32(m, self_va + 0xa8u);
    if (num_chunks < 1) return;

    uint32_t c1_p    = m_ldp32(m, self_va + 0x90u);
    uint32_t c2_p    = m_ldp32(m, self_va + 0x80u);
    uint32_t c3_p    = m_ldp32(m, self_va + 0x70u);
    uint32_t c4_p    = m_ldp32(m, self_va + 0x60u);
    uint32_t types_p = m_ldp32(m, self_va + 0xa0u);

    uint32_t dst_base   = m_ldp32(m, mesh_va + 0x18u);
    uint32_t dst_stride = (uint32_t)m_ld8(m, mesh_va + 0x24u);

    for (int32_t ci = 0; ci < num_chunks; ci++) {
        uint32_t ctype = (uint32_t)m_ld8(m, types_p + (uint32_t)ci);
        if (ctype == 0u) {
            // 4 vertices x 4 bones
            uint32_t lp = local_p;
            for (uint32_t v = 0u; v < 4u; v++) {
                uint32_t vidx = (uint32_t)m_ld16(m, c4_p + (v << 1));
                uint32_t bp   = c4_p + 0x08u + (v << 3);
                uint32_t m0   = scratch + ((uint32_t)m_ld16(m, bp + 0u) << 6);
                uint32_t m1   = scratch + ((uint32_t)m_ld16(m, bp + 2u) << 6);
                uint32_t m2   = scratch + ((uint32_t)m_ld16(m, bp + 4u) << 6);
                uint32_t m3   = scratch + ((uint32_t)m_ld16(m, bp + 6u) << 6);
                float ax, ay, az, aw, bx, by, bz, bw, cx, cy, cz, cw, dx, dy, dz, dw;
                SKINP_XFORM_BONE_4(m, m0, m_ldf32(m, lp+0x00u), m_ldf32(m, lp+0x04u), m_ldf32(m, lp+0x08u), m_ldf32(m, lp+0x0cu), ax, ay, az, aw);
                SKINP_XFORM_BONE_4(m, m1, m_ldf32(m, lp+0x10u), m_ldf32(m, lp+0x14u), m_ldf32(m, lp+0x18u), m_ldf32(m, lp+0x1cu), bx, by, bz, bw);
                SKINP_XFORM_BONE_4(m, m2, m_ldf32(m, lp+0x20u), m_ldf32(m, lp+0x24u), m_ldf32(m, lp+0x28u), m_ldf32(m, lp+0x2cu), cx, cy, cz, cw);
                SKINP_XFORM_BONE_4(m, m3, m_ldf32(m, lp+0x30u), m_ldf32(m, lp+0x34u), m_ldf32(m, lp+0x38u), m_ldf32(m, lp+0x3cu), dx, dy, dz, dw);
                lp += 0x40u;
                uint32_t dst = dst_base + vidx * dst_stride;
                m_stf32(m, dst + 0x00u, (((ax + 0.0f) + bx) + cx) + dx);
                m_stf32(m, dst + 0x04u, (((ay + 0.0f) + by) + cy) + dy);
                m_stf32(m, dst + 0x08u, (((az + 0.0f) + bz) + cz) + dz);
                m_stf32(m, dst + 0x0cu, (((aw + 0.0f) + bw) + cw) + dw);
            }
            c4_p += 0x30u;
            local_p += 0x100u;
        } else if (ctype == 1u) {
            // 5 vertices x 3 bones
            uint32_t lp = local_p;
            for (uint32_t v = 0u; v < 5u; v++) {
                uint32_t vidx = (uint32_t)m_ld16(m, c3_p + (v << 1));
                uint32_t bp   = c3_p + 0x0au + v * 6u;
                uint32_t m0   = scratch + ((uint32_t)m_ld16(m, bp + 0u) << 6);
                uint32_t m1   = scratch + ((uint32_t)m_ld16(m, bp + 2u) << 6);
                uint32_t m2   = scratch + ((uint32_t)m_ld16(m, bp + 4u) << 6);
                float ax, ay, az, aw, bx, by, bz, bw, cx, cy, cz, cw;
                SKINP_XFORM_BONE_4(m, m0, m_ldf32(m, lp+0x00u), m_ldf32(m, lp+0x04u), m_ldf32(m, lp+0x08u), m_ldf32(m, lp+0x0cu), ax, ay, az, aw);
                SKINP_XFORM_BONE_4(m, m1, m_ldf32(m, lp+0x10u), m_ldf32(m, lp+0x14u), m_ldf32(m, lp+0x18u), m_ldf32(m, lp+0x1cu), bx, by, bz, bw);
                SKINP_XFORM_BONE_4(m, m2, m_ldf32(m, lp+0x20u), m_ldf32(m, lp+0x24u), m_ldf32(m, lp+0x28u), m_ldf32(m, lp+0x2cu), cx, cy, cz, cw);
                lp += 0x30u;
                uint32_t dst = dst_base + vidx * dst_stride;
                m_stf32(m, dst + 0x00u, ((ax + 0.0f) + bx) + cx);
                m_stf32(m, dst + 0x04u, ((ay + 0.0f) + by) + cy);
                m_stf32(m, dst + 0x08u, ((az + 0.0f) + bz) + cz);
                m_stf32(m, dst + 0x0cu, ((aw + 0.0f) + bw) + cw);
            }
            c3_p += 0x30u;
            local_p += 0x100u;
        } else if (ctype == 2u) {
            // 8 vertices x 2 bones
            uint32_t lp = local_p;
            for (uint32_t v = 0u; v < 8u; v++) {
                uint32_t vidx = (uint32_t)m_ld16(m, c2_p + (v << 1));
                uint32_t bp   = c2_p + 0x10u + (v << 2);
                uint32_t m0   = scratch + ((uint32_t)m_ld16(m, bp + 0u) << 6);
                uint32_t m1   = scratch + ((uint32_t)m_ld16(m, bp + 2u) << 6);
                float ax, ay, az, aw, bx, by, bz, bw;
                SKINP_XFORM_BONE_4(m, m0, m_ldf32(m, lp+0x00u), m_ldf32(m, lp+0x04u), m_ldf32(m, lp+0x08u), m_ldf32(m, lp+0x0cu), ax, ay, az, aw);
                SKINP_XFORM_BONE_4(m, m1, m_ldf32(m, lp+0x10u), m_ldf32(m, lp+0x14u), m_ldf32(m, lp+0x18u), m_ldf32(m, lp+0x1cu), bx, by, bz, bw);
                lp += 0x20u;
                uint32_t dst = dst_base + vidx * dst_stride;
                m_stf32(m, dst + 0x00u, (ax + 0.0f) + bx);
                m_stf32(m, dst + 0x04u, (ay + 0.0f) + by);
                m_stf32(m, dst + 0x08u, (az + 0.0f) + bz);
                m_stf32(m, dst + 0x0cu, (aw + 0.0f) + bw);
            }
            c2_p += 0x30u;
            local_p += 0x100u;
        } else if (ctype == 3u) {
            // 16 vertices x 1 bone (NO +0.0f!)
            uint32_t lp = local_p;
            for (uint32_t v = 0u; v < 16u; v++) {
                uint32_t vidx = (uint32_t)m_ld16(m, c1_p + (v << 1));
                uint32_t m0   = scratch + ((uint32_t)m_ld16(m, c1_p + 0x20u + (v << 1)) << 6);
                float ax, ay, az, aw;
                SKINP_XFORM_BONE_4(m, m0, m_ldf32(m, lp+0x00u), m_ldf32(m, lp+0x04u), m_ldf32(m, lp+0x08u), m_ldf32(m, lp+0x0cu), ax, ay, az, aw);
                lp += 0x10u;
                uint32_t dst = dst_base + vidx * dst_stride;
                m_stf32(m, dst + 0x00u, ax);
                m_stf32(m, dst + 0x04u, ay);
                m_stf32(m, dst + 0x08u, az);
                m_stf32(m, dst + 0x0cu, aw);
            }
            c1_p += 0x40u;
            local_p += 0x100u;
        }
    }
}

static ACNH_HOT void hk_skinp_run_chunks_vec3(uint8_t *m, uint32_t self_va, uint32_t mesh_va,
                                              uint32_t scratch, uint32_t local_p) {
    int32_t num_chunks = (int32_t)m_ld32(m, self_va + 0xa8u);
    if (num_chunks < 1) return;

    uint32_t c1_p    = m_ldp32(m, self_va + 0x90u);
    uint32_t c2_p    = m_ldp32(m, self_va + 0x80u);
    uint32_t c3_p    = m_ldp32(m, self_va + 0x70u);
    uint32_t c4_p    = m_ldp32(m, self_va + 0x60u);
    uint32_t types_p = m_ldp32(m, self_va + 0xa0u);

    uint32_t dst_base   = m_ldp32(m, mesh_va + 0x18u);
    uint32_t dst_stride = (uint32_t)m_ld8(m, mesh_va + 0x24u);

    for (int32_t ci = 0; ci < num_chunks; ci++) {
        uint32_t ctype = (uint32_t)m_ld8(m, types_p + (uint32_t)ci);
        if (ctype == 0u) {
            uint32_t lp = local_p;
            for (uint32_t v = 0u; v < 4u; v++) {
                uint32_t vidx = (uint32_t)m_ld16(m, c4_p + (v << 1));
                uint32_t bp   = c4_p + 0x08u + (v << 3);
                uint32_t m0   = scratch + ((uint32_t)m_ld16(m, bp + 0u) << 6);
                uint32_t m1   = scratch + ((uint32_t)m_ld16(m, bp + 2u) << 6);
                uint32_t m2   = scratch + ((uint32_t)m_ld16(m, bp + 4u) << 6);
                uint32_t m3   = scratch + ((uint32_t)m_ld16(m, bp + 6u) << 6);
                float ax, ay, az, bx, by, bz, cx, cy, cz, dx, dy, dz;
                SKINP_XFORM_BONE_3(m, m0, m_ldf32(m, lp+0x00u), m_ldf32(m, lp+0x04u), m_ldf32(m, lp+0x08u), m_ldf32(m, lp+0x0cu), ax, ay, az);
                SKINP_XFORM_BONE_3(m, m1, m_ldf32(m, lp+0x10u), m_ldf32(m, lp+0x14u), m_ldf32(m, lp+0x18u), m_ldf32(m, lp+0x1cu), bx, by, bz);
                SKINP_XFORM_BONE_3(m, m2, m_ldf32(m, lp+0x20u), m_ldf32(m, lp+0x24u), m_ldf32(m, lp+0x28u), m_ldf32(m, lp+0x2cu), cx, cy, cz);
                SKINP_XFORM_BONE_3(m, m3, m_ldf32(m, lp+0x30u), m_ldf32(m, lp+0x34u), m_ldf32(m, lp+0x38u), m_ldf32(m, lp+0x3cu), dx, dy, dz);
                lp += 0x40u;
                uint32_t dst = dst_base + vidx * dst_stride;
                m_stf32(m, dst + 0x00u, (((ax + 0.0f) + bx) + cx) + dx);
                m_stf32(m, dst + 0x04u, (((ay + 0.0f) + by) + cy) + dy);
                m_stf32(m, dst + 0x08u, (((az + 0.0f) + bz) + cz) + dz);
            }
            c4_p += 0x30u;
            local_p += 0x100u;
        } else if (ctype == 1u) {
            uint32_t lp = local_p;
            for (uint32_t v = 0u; v < 5u; v++) {
                uint32_t vidx = (uint32_t)m_ld16(m, c3_p + (v << 1));
                uint32_t bp   = c3_p + 0x0au + v * 6u;
                uint32_t m0   = scratch + ((uint32_t)m_ld16(m, bp + 0u) << 6);
                uint32_t m1   = scratch + ((uint32_t)m_ld16(m, bp + 2u) << 6);
                uint32_t m2   = scratch + ((uint32_t)m_ld16(m, bp + 4u) << 6);
                float ax, ay, az, bx, by, bz, cx, cy, cz;
                SKINP_XFORM_BONE_3(m, m0, m_ldf32(m, lp+0x00u), m_ldf32(m, lp+0x04u), m_ldf32(m, lp+0x08u), m_ldf32(m, lp+0x0cu), ax, ay, az);
                SKINP_XFORM_BONE_3(m, m1, m_ldf32(m, lp+0x10u), m_ldf32(m, lp+0x14u), m_ldf32(m, lp+0x18u), m_ldf32(m, lp+0x1cu), bx, by, bz);
                SKINP_XFORM_BONE_3(m, m2, m_ldf32(m, lp+0x20u), m_ldf32(m, lp+0x24u), m_ldf32(m, lp+0x28u), m_ldf32(m, lp+0x2cu), cx, cy, cz);
                lp += 0x30u;
                uint32_t dst = dst_base + vidx * dst_stride;
                m_stf32(m, dst + 0x00u, ((ax + 0.0f) + bx) + cx);
                m_stf32(m, dst + 0x04u, ((ay + 0.0f) + by) + cy);
                m_stf32(m, dst + 0x08u, ((az + 0.0f) + bz) + cz);
            }
            c3_p += 0x30u;
            local_p += 0x100u;
        } else if (ctype == 2u) {
            uint32_t lp = local_p;
            for (uint32_t v = 0u; v < 8u; v++) {
                uint32_t vidx = (uint32_t)m_ld16(m, c2_p + (v << 1));
                uint32_t bp   = c2_p + 0x10u + (v << 2);
                uint32_t m0   = scratch + ((uint32_t)m_ld16(m, bp + 0u) << 6);
                uint32_t m1   = scratch + ((uint32_t)m_ld16(m, bp + 2u) << 6);
                float ax, ay, az, bx, by, bz;
                SKINP_XFORM_BONE_3(m, m0, m_ldf32(m, lp+0x00u), m_ldf32(m, lp+0x04u), m_ldf32(m, lp+0x08u), m_ldf32(m, lp+0x0cu), ax, ay, az);
                SKINP_XFORM_BONE_3(m, m1, m_ldf32(m, lp+0x10u), m_ldf32(m, lp+0x14u), m_ldf32(m, lp+0x18u), m_ldf32(m, lp+0x1cu), bx, by, bz);
                lp += 0x20u;
                uint32_t dst = dst_base + vidx * dst_stride;
                m_stf32(m, dst + 0x00u, (ax + 0.0f) + bx);
                m_stf32(m, dst + 0x04u, (ay + 0.0f) + by);
                m_stf32(m, dst + 0x08u, (az + 0.0f) + bz);
            }
            c2_p += 0x30u;
            local_p += 0x100u;
        } else if (ctype == 3u) {
            uint32_t lp = local_p;
            for (uint32_t v = 0u; v < 16u; v++) {
                uint32_t vidx = (uint32_t)m_ld16(m, c1_p + (v << 1));
                uint32_t m0   = scratch + ((uint32_t)m_ld16(m, c1_p + 0x20u + (v << 1)) << 6);
                float ax, ay, az;
                SKINP_XFORM_BONE_3(m, m0, m_ldf32(m, lp+0x00u), m_ldf32(m, lp+0x04u), m_ldf32(m, lp+0x08u), m_ldf32(m, lp+0x0cu), ax, ay, az);
                lp += 0x10u;
                uint32_t dst = dst_base + vidx * dst_stride;
                m_stf32(m, dst + 0x00u, ax);
                m_stf32(m, dst + 0x04u, ay);
                m_stf32(m, dst + 0x08u, az);
            }
            c1_p += 0x40u;
            local_p += 0x100u;
        }
    }
}

ACNH_HOT void hle_game_030a3dd0(Cpu *c) {
    uint8_t *m = c->mem;

    uint32_t self_va  = (uint32_t)c->x[0];
    uint32_t xform_va = (uint32_t)c->x[1];
    uint32_t mesh_va  = (uint32_t)c->x[2];

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x70ull;

    uint32_t ms_key_va = m_ldp32(m, 0x0432a848u);
    uint64_t ms_outer = hk_tls_get(c, m_ld16(m, ms_key_va), 0x030a3e0cull);
    if (__builtin_expect(ms_outer != 0ull, 0)) {
        hk_timer_begin_impl(c, ms_outer, 0x039c070cull); // "TtBone-Space Skin (P)"
    }

    int32_t  has_primary = (int32_t)m_ld32(m, self_va + 0xc0u);
    uint32_t write_vec4  = m_ld32(m, mesh_va + 0x28u) & 1u;
    uint32_t local_p     = (has_primary >= 1) ? m_ldp32(m, self_va + 0xb8u)
                                              : m_ldp32(m, self_va + 0xc8u);

    int32_t  used_bones = (int32_t)m_ld32(m, self_va + 0x50u);
    uint32_t num_bones  = (used_bones > 0) ? (uint32_t)used_bones : m_ld32(m, xform_va + 0x20u);

    uint32_t scratch = hk_lifo_alloc_matrices(c, num_bones, 0x030a3e68ull, 0x030a3eacull);

    uint64_t ms_prep = hk_tls_get(c, m_ld16(m, ms_key_va), 0x030a3eb8ull);
    if (__builtin_expect(ms_prep != 0ull, 0)) {
        hk_timer_begin_impl(c, ms_prep, 0x039c0722ull); // "TtPrepare Matrices"
    }

    // Prepare bone matrices: W * Bone[i]
    if (num_bones != 0u) {
        uint32_t src_bones = m_ldp32(m, xform_va + 0x18u);
        float w0[4], w1[4], w2[4], w3[4];
        for (int i = 0; i < 4; i++) {
            w0[i] = m_ldf32(m, mesh_va + 0xd0u + (uint32_t)(i << 2));
            w1[i] = m_ldf32(m, mesh_va + 0xe0u + (uint32_t)(i << 2));
            w2[i] = m_ldf32(m, mesh_va + 0xf0u + (uint32_t)(i << 2));
            w3[i] = m_ldf32(m, mesh_va + 0x100u + (uint32_t)(i << 2));
        }
        if (used_bones > 0) {
            uint32_t idx_p = m_ldp32(m, self_va + 0x48u);
            uint32_t dst_p = scratch;
            for (uint32_t bi = 0u; bi < num_bones; bi++) {
                uint32_t bidx = (uint32_t)m_ld16(m, idx_p + (bi << 1));
                hk_skinp_mul_bone(m, dst_p, src_bones + (bidx << 6), w0, w1, w2, w3);
                dst_p += 0x40u;
            }
        } else {
            uint32_t dst_p = scratch;
            uint32_t src_p = src_bones;
            for (uint32_t bi = 0u; bi < num_bones; bi++) {
                hk_skinp_mul_bone(m, dst_p, src_p, w0, w1, w2, w3);
                dst_p += 0x40u;
                src_p += 0x40u;
            }
        }
    }

    if (__builtin_expect(ms_prep != 0ull, 0)) {
        hk_timer_end_impl(c, ms_prep, 0x0396dc87ull, 0); // "Et"
    }

    uint64_t ms_skin = hk_tls_get(c, m_ld16(m, ms_key_va), 0x030a43d8ull);
    if (__builtin_expect(ms_skin != 0ull, 0)) {
        hk_timer_begin_impl(c, ms_skin, 0x039cff86ull); // "TtBone Space Deformer"
    }

    if (write_vec4) {
        hk_skinp_run_chunks_vec4(m, self_va, mesh_va, scratch, local_p);
    } else {
        hk_skinp_run_chunks_vec3(m, self_va, mesh_va, scratch, local_p);
    }

    if (__builtin_expect(ms_skin != 0ull, 0)) {
        hk_timer_end_impl(c, ms_skin, 0x0396dc87ull, 0); // "Et"
    }

    hk_lifo_free_matrices(c, scratch, num_bones, 0x030a5540ull, 0x030a5588ull);

    if (__builtin_expect(ms_outer != 0ull, 0)) {
        hk_timer_end_impl(c, ms_outer, 0x0396dc87ull, 0); // "Et"
    }

    c->sp = saved_sp;
}

// ============================================================================
// 6. hclObjectSpaceSkinPOperator (0x030b2120, 3591 insns)
// ============================================================================

ACNH_ALWAYS_INLINE void hk_oskin_load_pos(const uint8_t *m, uint32_t local_p, uint32_t v,
                                                 int is_packed, float *px, float *py, float *pz) {
    if (is_packed) {
        uint32_t a = local_p + (v << 3);
        int32_t  i0 = (int32_t)((uint32_t)m_ld16(m, a + 0u) << 16);
        int32_t  i1 = (int32_t)((uint32_t)m_ld16(m, a + 2u) << 16);
        int32_t  i2 = (int32_t)((uint32_t)m_ld16(m, a + 4u) << 16);
        float    sc = u32_to_f32((uint32_t)m_ld16(m, a + 6u) << 16);
        *px = (float)i0 * sc;
        *py = (float)i1 * sc;
        *pz = (float)i2 * sc;
    } else {
        uint32_t a = local_p + (v << 4);
        *px = m_ldf32(m, a + 0x00u);
        *py = m_ldf32(m, a + 0x04u);
        *pz = m_ldf32(m, a + 0x08u);
    }
}

// Blend N bone matrices (N in 2..8) in exact left-to-right order and transform (px, py, pz).
// Exact ARM64 evaluation order:
//   c_j = (((M[b0].c_j * w0) + M[b1].c_j * w1) + ... + M[b_{N-1}].c_j * w_{N-1})
//   out = ((c3 + c0 * px) + c1 * py) + c2 * pz
// Kept noinline so GCC does not duplicate 7 fully-unrolled 8-bone bodies (~22 KiB L1I savings on PPC32!).
#if defined(__GNUC__) && !defined(__clang__)
#define HK_NOINLINE_NOCLONE __attribute__((noinline, noclone))
#else
#define HK_NOINLINE_NOCLONE __attribute__((noinline))
#endif

static HK_NOINLINE_NOCLONE ACNH_HOT void hk_oskin_blend_and_store(
    uint8_t *m, uint32_t scratch,
    uint32_t bone_va, uint32_t w_va,
    int n_bones, int w16,
    float px, float py, float pz,
    uint32_t dst_va, int write_vec4) {
    const float k_inv255   = u32_to_f32(0x3b808081u);
    const float k_inv65535 = u32_to_f32(0x37800080u);

    uint32_t m0 = scratch + ((uint32_t)m_ld16(m, bone_va) << 6);
    float w0 = w16 ? ((float)(uint32_t)m_ld16(m, w_va) * k_inv65535)
                   : ((float)(uint32_t)m_ld8(m, w_va)  * k_inv255);

    if (write_vec4) {
        float c0x = m_ldf32(m, m0 + 0x00u) * w0, c0y = m_ldf32(m, m0 + 0x04u) * w0, c0z = m_ldf32(m, m0 + 0x08u) * w0, c0w = m_ldf32(m, m0 + 0x0cu) * w0;
        float c1x = m_ldf32(m, m0 + 0x10u) * w0, c1y = m_ldf32(m, m0 + 0x14u) * w0, c1z = m_ldf32(m, m0 + 0x18u) * w0, c1w = m_ldf32(m, m0 + 0x1cu) * w0;
        float c2x = m_ldf32(m, m0 + 0x20u) * w0, c2y = m_ldf32(m, m0 + 0x24u) * w0, c2z = m_ldf32(m, m0 + 0x28u) * w0, c2w = m_ldf32(m, m0 + 0x2cu) * w0;
        float c3x = m_ldf32(m, m0 + 0x30u) * w0, c3y = m_ldf32(m, m0 + 0x34u) * w0, c3z = m_ldf32(m, m0 + 0x38u) * w0, c3w = m_ldf32(m, m0 + 0x3cu) * w0;

        for (int k = 1; k < n_bones; k++) {
            uint32_t mk = scratch + ((uint32_t)m_ld16(m, bone_va + (uint32_t)(k << 1)) << 6);
            float wk = w16 ? ((float)(uint32_t)m_ld16(m, w_va + (uint32_t)(k << 1)) * k_inv65535)
                           : ((float)(uint32_t)m_ld8(m, w_va + (uint32_t)k)         * k_inv255);
            c0x += m_ldf32(m, mk + 0x00u) * wk; c0y += m_ldf32(m, mk + 0x04u) * wk; c0z += m_ldf32(m, mk + 0x08u) * wk; c0w += m_ldf32(m, mk + 0x0cu) * wk;
            c1x += m_ldf32(m, mk + 0x10u) * wk; c1y += m_ldf32(m, mk + 0x14u) * wk; c1z += m_ldf32(m, mk + 0x18u) * wk; c1w += m_ldf32(m, mk + 0x1cu) * wk;
            c2x += m_ldf32(m, mk + 0x20u) * wk; c2y += m_ldf32(m, mk + 0x24u) * wk; c2z += m_ldf32(m, mk + 0x28u) * wk; c2w += m_ldf32(m, mk + 0x2cu) * wk;
            c3x += m_ldf32(m, mk + 0x30u) * wk; c3y += m_ldf32(m, mk + 0x34u) * wk; c3z += m_ldf32(m, mk + 0x38u) * wk; c3w += m_ldf32(m, mk + 0x3cu) * wk;
        }

        m_stf32(m, dst_va + 0x00u, ((c3x + c0x * px) + c1x * py) + c2x * pz);
        m_stf32(m, dst_va + 0x04u, ((c3y + c0y * px) + c1y * py) + c2y * pz);
        m_stf32(m, dst_va + 0x08u, ((c3z + c0z * px) + c1z * py) + c2z * pz);
        m_stf32(m, dst_va + 0x0cu, ((c3w + c0w * px) + c1w * py) + c2w * pz);
    } else {
        float c0x = m_ldf32(m, m0 + 0x00u) * w0, c0y = m_ldf32(m, m0 + 0x04u) * w0, c0z = m_ldf32(m, m0 + 0x08u) * w0;
        float c1x = m_ldf32(m, m0 + 0x10u) * w0, c1y = m_ldf32(m, m0 + 0x14u) * w0, c1z = m_ldf32(m, m0 + 0x18u) * w0;
        float c2x = m_ldf32(m, m0 + 0x20u) * w0, c2y = m_ldf32(m, m0 + 0x24u) * w0, c2z = m_ldf32(m, m0 + 0x28u) * w0;
        float c3x = m_ldf32(m, m0 + 0x30u) * w0, c3y = m_ldf32(m, m0 + 0x34u) * w0, c3z = m_ldf32(m, m0 + 0x38u) * w0;

        for (int k = 1; k < n_bones; k++) {
            uint32_t mk = scratch + ((uint32_t)m_ld16(m, bone_va + (uint32_t)(k << 1)) << 6);
            float wk = w16 ? ((float)(uint32_t)m_ld16(m, w_va + (uint32_t)(k << 1)) * k_inv65535)
                           : ((float)(uint32_t)m_ld8(m, w_va + (uint32_t)k)         * k_inv255);
            c0x += m_ldf32(m, mk + 0x00u) * wk; c0y += m_ldf32(m, mk + 0x04u) * wk; c0z += m_ldf32(m, mk + 0x08u) * wk;
            c1x += m_ldf32(m, mk + 0x10u) * wk; c1y += m_ldf32(m, mk + 0x14u) * wk; c1z += m_ldf32(m, mk + 0x18u) * wk;
            c2x += m_ldf32(m, mk + 0x20u) * wk; c2y += m_ldf32(m, mk + 0x24u) * wk; c2z += m_ldf32(m, mk + 0x28u) * wk;
            c3x += m_ldf32(m, mk + 0x30u) * wk; c3y += m_ldf32(m, mk + 0x34u) * wk; c3z += m_ldf32(m, mk + 0x38u) * wk;
        }

        m_stf32(m, dst_va + 0x00u, ((c3x + c0x * px) + c1x * py) + c2x * pz);
        m_stf32(m, dst_va + 0x04u, ((c3y + c0y * px) + c1y * py) + c2y * pz);
        m_stf32(m, dst_va + 0x08u, ((c3z + c0z * px) + c1z * py) + c2z * pz);
    }
}

ACNH_ALWAYS_INLINE void hk_oskin_single_and_store(uint8_t *m, uint32_t scratch,
                                                         uint32_t bone_idx,
                                                         float px, float py, float pz,
                                                         uint32_t dst_va, int write_vec4) {
    uint32_t m0 = scratch + (bone_idx << 6);
    float ox = ((m_ldf32(m, m0 + 0x30u) + m_ldf32(m, m0 + 0x00u) * px) + m_ldf32(m, m0 + 0x10u) * py) + m_ldf32(m, m0 + 0x20u) * pz;
    float oy = ((m_ldf32(m, m0 + 0x34u) + m_ldf32(m, m0 + 0x04u) * px) + m_ldf32(m, m0 + 0x14u) * py) + m_ldf32(m, m0 + 0x24u) * pz;
    float oz = ((m_ldf32(m, m0 + 0x38u) + m_ldf32(m, m0 + 0x08u) * px) + m_ldf32(m, m0 + 0x18u) * py) + m_ldf32(m, m0 + 0x28u) * pz;
    m_stf32(m, dst_va + 0x00u, ox);
    m_stf32(m, dst_va + 0x04u, oy);
    m_stf32(m, dst_va + 0x08u, oz);
    if (write_vec4) {
        float ow = ((m_ldf32(m, m0 + 0x3cu) + m_ldf32(m, m0 + 0x0cu) * px) + m_ldf32(m, m0 + 0x1cu) * py) + m_ldf32(m, m0 + 0x2cu) * pz;
        m_stf32(m, dst_va + 0x0cu, ow);
    }
}

static ACNH_HOT void hk_oskin_run_chunks(uint8_t *m, uint32_t self_va, uint32_t mesh_va,
                                         uint32_t scratch, uint32_t local_p,
                                         int is_packed, int write_vec4) {
    int32_t num_chunks = (int32_t)m_ld32(m, self_va + 0xf8u);
    if (num_chunks < 1) return;

    uint32_t c8_p    = m_ldp32(m, self_va + 0x70u); // case 5: 8 bones, u16 w, stride 0x220
    uint32_t c7_p    = m_ldp32(m, self_va + 0x80u); // case 6: 7 bones, u16 w, stride 0x1e0
    uint32_t c6_p    = m_ldp32(m, self_va + 0x90u); // case 7: 6 bones, u16 w, stride 0x1a0
    uint32_t c5_p    = m_ldp32(m, self_va + 0xa0u); // case 8: 5 bones, u16 w, stride 0x160
    uint32_t c4_p    = m_ldp32(m, self_va + 0xb0u); // case 0: 4 bones, u8  w, stride 0xe0
    uint32_t c3_p    = m_ldp32(m, self_va + 0xc0u); // case 1: 3 bones, u8  w, stride 0xb0
    uint32_t c2_p    = m_ldp32(m, self_va + 0xd0u); // case 2: 2 bones, u8  w, stride 0x80
    uint32_t c1_p    = m_ldp32(m, self_va + 0xe0u); // case 3: 1 bone,  no  w, stride 0x40
    uint32_t types_p = m_ldp32(m, self_va + 0xf0u);

    uint32_t dst_base   = m_ldp32(m, mesh_va + 0x18u);
    uint32_t dst_stride = (uint32_t)m_ld8(m, mesh_va + 0x24u);
    uint32_t lp_step    = is_packed ? 0x80u : 0x100u;

    for (int32_t ci = 0; ci < num_chunks; ci++) {
        uint32_t ctype = (uint32_t)m_ld8(m, types_p + (uint32_t)ci);
        if (ctype == 0u) {
            for (uint32_t v = 0u; v < 16u; v++) {
                float px, py, pz;
                hk_oskin_load_pos(m, local_p, v, is_packed, &px, &py, &pz);
                uint32_t vidx = (uint32_t)m_ld16(m, c4_p + (v << 1));
                hk_oskin_blend_and_store(m, scratch, c4_p + 0x20u + (v << 3), c4_p + 0xa0u + (v << 2),
                                         4, 0, px, py, pz, dst_base + vidx * dst_stride, write_vec4);
            }
            c4_p += 0xe0u;
            local_p += lp_step;
        } else if (ctype == 1u) {
            for (uint32_t v = 0u; v < 16u; v++) {
                float px, py, pz;
                hk_oskin_load_pos(m, local_p, v, is_packed, &px, &py, &pz);
                uint32_t vidx = (uint32_t)m_ld16(m, c3_p + (v << 1));
                hk_oskin_blend_and_store(m, scratch, c3_p + 0x20u + v * 6u, c3_p + 0x80u + v * 3u,
                                         3, 0, px, py, pz, dst_base + vidx * dst_stride, write_vec4);
            }
            c3_p += 0xb0u;
            local_p += lp_step;
        } else if (ctype == 2u) {
            for (uint32_t v = 0u; v < 16u; v++) {
                float px, py, pz;
                hk_oskin_load_pos(m, local_p, v, is_packed, &px, &py, &pz);
                uint32_t vidx = (uint32_t)m_ld16(m, c2_p + (v << 1));
                hk_oskin_blend_and_store(m, scratch, c2_p + 0x20u + (v << 2), c2_p + 0x60u + (v << 1),
                                         2, 0, px, py, pz, dst_base + vidx * dst_stride, write_vec4);
            }
            c2_p += 0x80u;
            local_p += lp_step;
        } else if (ctype == 3u) {
            for (uint32_t v = 0u; v < 16u; v++) {
                float px, py, pz;
                hk_oskin_load_pos(m, local_p, v, is_packed, &px, &py, &pz);
                uint32_t vidx = (uint32_t)m_ld16(m, c1_p + (v << 1));
                uint32_t bidx = (uint32_t)m_ld16(m, c1_p + 0x20u + (v << 1));
                hk_oskin_single_and_store(m, scratch, bidx, px, py, pz,
                                          dst_base + vidx * dst_stride, write_vec4);
            }
            c1_p += 0x40u;
            local_p += lp_step;
        } else if (ctype == 5u) {
            for (uint32_t v = 0u; v < 16u; v++) {
                float px, py, pz;
                hk_oskin_load_pos(m, local_p, v, is_packed, &px, &py, &pz);
                uint32_t vidx = (uint32_t)m_ld16(m, c8_p + (v << 1));
                hk_oskin_blend_and_store(m, scratch, c8_p + 0x20u + (v << 4), c8_p + 0x120u + (v << 4),
                                         8, 1, px, py, pz, dst_base + vidx * dst_stride, write_vec4);
            }
            c8_p += 0x220u;
            local_p += lp_step;
        } else if (ctype == 6u) {
            for (uint32_t v = 0u; v < 16u; v++) {
                float px, py, pz;
                hk_oskin_load_pos(m, local_p, v, is_packed, &px, &py, &pz);
                uint32_t vidx = (uint32_t)m_ld16(m, c7_p + (v << 1));
                hk_oskin_blend_and_store(m, scratch, c7_p + 0x20u + v * 14u, c7_p + 0x100u + v * 14u,
                                         7, 1, px, py, pz, dst_base + vidx * dst_stride, write_vec4);
            }
            c7_p += 0x1e0u;
            local_p += lp_step;
        } else if (ctype == 7u) {
            for (uint32_t v = 0u; v < 16u; v++) {
                float px, py, pz;
                hk_oskin_load_pos(m, local_p, v, is_packed, &px, &py, &pz);
                uint32_t vidx = (uint32_t)m_ld16(m, c6_p + (v << 1));
                hk_oskin_blend_and_store(m, scratch, c6_p + 0x20u + v * 12u, c6_p + 0x0e0u + v * 12u,
                                         6, 1, px, py, pz, dst_base + vidx * dst_stride, write_vec4);
            }
            c6_p += 0x1a0u;
            local_p += lp_step;
        } else if (ctype == 8u) {
            for (uint32_t v = 0u; v < 16u; v++) {
                float px, py, pz;
                hk_oskin_load_pos(m, local_p, v, is_packed, &px, &py, &pz);
                uint32_t vidx = (uint32_t)m_ld16(m, c5_p + (v << 1));
                hk_oskin_blend_and_store(m, scratch, c5_p + 0x20u + v * 10u, c5_p + 0x0c0u + v * 10u,
                                         5, 1, px, py, pz, dst_base + vidx * dst_stride, write_vec4);
            }
            c5_p += 0x160u;
            local_p += lp_step;
        }
        // case 4 or > 8: skip without advancing local_p!
    }
}

ACNH_HOT void hle_game_030b2120(Cpu *c) {
    uint8_t *m = c->mem;

    uint32_t self_va  = (uint32_t)c->x[0];
    uint32_t xform_va = (uint32_t)c->x[1];
    uint32_t mesh_va  = (uint32_t)c->x[2];

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x130ull;

    uint32_t ms_key_va = m_ldp32(m, 0x0432a848u);
    uint64_t ms_outer = hk_tls_get(c, m_ld16(m, ms_key_va), 0x030b216cull);
    if (__builtin_expect(ms_outer != 0ull, 0)) {
        hk_timer_begin_impl(c, ms_outer, 0x03996bfaull); // "TtObject-Space Skin (P)"
    }

    int      is_packed  = ((int32_t)m_ld32(m, self_va + 0x110u) >= 1) ? 1 : 0;
    int      write_vec4 = ((m_ld32(m, mesh_va + 0x28u) & 1u) != 0u) ? 1 : 0;
    uint32_t local_p    = is_packed ? m_ldp32(m, self_va + 0x108u)
                                    : m_ldp32(m, self_va + 0x118u);

    int32_t  used_bones = (int32_t)m_ld32(m, self_va + 0x60u);
    uint32_t num_bones  = (used_bones > 0) ? (uint32_t)used_bones : m_ld32(m, xform_va + 0x20u);

    uint32_t scratch = hk_lifo_alloc_matrices(c, num_bones, 0x030b21c8ull, 0x030b2210ull);

    uint64_t ms_prep = hk_tls_get(c, m_ld16(m, ms_key_va), 0x030b221cull);
    if (__builtin_expect(ms_prep != 0ull, 0)) {
        hk_timer_begin_impl(c, ms_prep, 0x039c0722ull); // "TtPrepare Matrices"
    }

    // Call Havok's pure-leaf matrix prep helpers:
    //   used_bones >= 1 -> 0x030a0a50(mesh+0xd0, xform->0x18, self->0x58, self->0x48, num_bones, scratch)
    //   used_bones <  1 -> 0x0309fa40(mesh+0xd0, xform->0x18, self->0x48, num_bones, scratch)
    uint64_t inv_bind = m_ld64(m, self_va + 0x48u);
    uint64_t bone_arr = m_ld64(m, xform_va + 0x18u);
    c->x[0] = (uint64_t)(mesh_va + 0xd0u);
    c->x[1] = bone_arr;
    if (used_bones >= 1) {
        c->x[2] = m_ld64(m, self_va + 0x58u);
        c->x[3] = inv_bind;
        c->x[4] = (uint64_t)num_bones;
        c->x[5] = (uint64_t)scratch;
        hk_call(c, 0x030a0a50ull, 0x030b225cull);
    } else {
        c->x[2] = inv_bind;
        c->x[3] = (uint64_t)num_bones;
        c->x[4] = (uint64_t)scratch;
        hk_call(c, 0x0309fa40ull, 0x030b3ed8ull);
    }

    if (__builtin_expect(ms_prep != 0ull, 0)) {
        hk_timer_end_impl(c, ms_prep, 0x0396dc87ull, 0); // "Et"
    }

    uint64_t ms_skin = hk_tls_get(c, m_ld16(m, ms_key_va), 0x030b2278ull);
    if (__builtin_expect(ms_skin != 0ull, 0)) {
        hk_timer_begin_impl(c, ms_skin, 0x03929374ull); // "TtObject Space Deform"
    }

    if (is_packed) {
        if (write_vec4) {
            hk_oskin_run_chunks(m, self_va, mesh_va, scratch, local_p, 1, 1);
        } else {
            hk_oskin_run_chunks(m, self_va, mesh_va, scratch, local_p, 1, 0);
        }
    } else {
        if (write_vec4) {
            hk_oskin_run_chunks(m, self_va, mesh_va, scratch, local_p, 0, 1);
        } else {
            hk_oskin_run_chunks(m, self_va, mesh_va, scratch, local_p, 0, 0);
        }
    }

    if (__builtin_expect(ms_skin != 0ull, 0)) {
        hk_timer_end_impl(c, ms_skin, 0x0396dc87ull, 0); // "Et"
    }

    hk_lifo_free_matrices(c, scratch, num_bones, 0x030b57c0ull, 0x030b580cull);

    if (__builtin_expect(ms_outer != 0ull, 0)) {
        hk_timer_end_impl(c, ms_outer, 0x0396dc87ull, 0); // "Et"
    }

    c->sp = saved_sp;
}

// ============================================================================
// Registration table
// ============================================================================

static const GameHotHleEntry g_game_hot_hle_t13_hk_table[] = {
    { 0x02fb7d70u, hle_game_02fb7d70, "game_02fb7d70" }, // hkMonitorStream::timerBegin
    { 0x02fb7de0u, hle_game_02fb7de0, "game_02fb7de0" }, // hkMonitorStream::timerEnd
    { 0x02f56d70u, hle_game_02f56d70, "game_02f56d70" }, // Havok Quat->3x4 Matrix + Bone Transform
    { 0x0318a380u, hle_game_0318a380, "game_0318a380" }, // hclMeshBoneDeformOperator
    { 0x030a3dd0u, hle_game_030a3dd0, "game_030a3dd0" }, // hclBoneSpaceSkinPOperator
    { 0x030b2120u, hle_game_030b2120, "game_030b2120" }, // hclObjectSpaceSkinPOperator
};

const GameHotHleEntry *game_hot_hle_t13_hk_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t13_hk_table) / sizeof(g_game_hot_hle_t13_hk_table[0]));
    }
    return g_game_hot_hle_t13_hk_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t13_hk_register(void) {
    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t13_hk_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
