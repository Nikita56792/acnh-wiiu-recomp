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
// Wave Q5: Weak stubs overridden by strong exports in game_hot_hle_t12_sys.c for
// lock-free Core 1 + Core 2 parallel vertex skinning fan-out.
__attribute__((weak)) uint32_t t12_amc_can_fanout_cloth(const Cpu *c) {
    (void)c;
    return 0u;
}
__attribute__((weak)) uint32_t t12_amc_try_fanout_cloth_insts(
    Cpu *c,
    uint32_t count,
    void (*fn)(Cpu *c, uint32_t idx, void *user),
    void *user) {
    (void)c; (void)count; (void)fn; (void)user;
    return 0u;
}
#else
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

void hle_game_02fb7d70(Cpu *c) {
    hk_timer_begin_impl(c, c->x[0], c->x[1]);
}

void hle_game_02fb7de0(Cpu *c) {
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

void hle_game_02f56d70(Cpu *c) {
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

void hle_game_0318a380(Cpu *c) {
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

static void hk_skinp_run_chunks_vec4(uint8_t *m, uint32_t self_va, uint32_t mesh_va,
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

static void hk_skinp_run_chunks_vec3(uint8_t *m, uint32_t self_va, uint32_t mesh_va,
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

void hle_game_030a3dd0(Cpu *c) {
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

#ifdef __WIIU__
typedef union __attribute__((aligned(16))) {
    float    f[16];
    uint32_t u[16];
} HkPsMat4;

typedef union __attribute__((aligned(16))) {
    float    f[4];
    uint32_t u[4];
} HkPsVec4;

// Non-FMA PPC32 Paired-Singles affine 4x4 matmul: out = lhs * rhs (ZERO ps_madd, 0-ULP bit-exact!)
//   out.c0 = (lhs.c0 * rhs.c0.x + lhs.c1 * rhs.c0.y) + lhs.c2 * rhs.c0.z
//   out.c1 = lhs.c2 * rhs.c1.z + (lhs.c0 * rhs.c1.x + lhs.c1 * rhs.c1.y)
//   out.c2 = lhs.c2 * rhs.c2.z + (lhs.c0 * rhs.c2.x + lhs.c1 * rhs.c2.y)
//   out.c3 = lhs.c2 * rhs.c3.z + (lhs.c1 * rhs.c3.y + (lhs.c3 + lhs.c0 * rhs.c3.x))
static inline void hk_ps_affine_mul_4x4(HkPsMat4 *out, const HkPsMat4 *lhs, const HkPsMat4 *rhs) {
    double b0a, b0b, b1a, b1b, b2a, b2b, oxy, oz, t0a, t0b, t1a, t1b;
    __asm__ volatile(
        "psq_l    %[b0a],  0(%[bp]), 0, 0\n\t"
        "psq_l    %[b0b],  8(%[bp]), 0, 0\n\t"
        "psq_l    %[b1a], 16(%[bp]), 0, 0\n\t"
        "psq_l    %[b1b], 24(%[bp]), 0, 0\n\t"
        "psq_l    %[b2a], 32(%[bp]), 0, 0\n\t"
        "psq_l    %[b2b], 40(%[bp]), 0, 0\n\t"
        // Col 0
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
        // Col 1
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
        // Col 2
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
        // Col 3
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
        "psq_st   %[t0b], 56(%[dp]), 0, 0"
        : [b0a] "=&f"(b0a), [b0b] "=&f"(b0b), [b1a] "=&f"(b1a), [b1b] "=&f"(b1b),
          [b2a] "=&f"(b2a), [b2b] "=&f"(b2b), [oxy] "=&f"(oxy), [oz]  "=&f"(oz),
          [t0a] "=&f"(t0a), [t0b] "=&f"(t0b), [t1a] "=&f"(t1a), [t1b] "=&f"(t1b),
          "=m"(*out)
        : [bp] "b"(lhs), [op] "b"(rhs), [dp] "b"(out),
          "m"(*lhs), "m"(*rhs)
    );
}
#endif

// Wave Q4 R1: Native C lift of 0x030a0a50 (indexed) & 0x0309fa40 (linear)
// Havok Object-Space Skin Prepare Matrices: out[i] = (*mesh_inv) * (bone_arr[bidx] * inv_bind[i])
// Eliminates 2.5 KiB guest stack frame spills & hundreds of hot_v_fidx_s per 16-bone cloth solve!
static HK_NOINLINE_NOCLONE void hk_oskin_prep_matrices_impl(
    uint8_t *m, uint32_t mesh_inv_va, uint32_t bone_arr_va,
    uint32_t idx_arr_va, uint32_t inv_bind_va,
    uint32_t num_bones, uint32_t out_va, int indexed) {
    uint32_t n = num_bones & 0xfffffu;
    if (n == 0u) return;

#ifdef __WIIU__
    HkPsMat4 A, B, C, T, O;
    {
        const uint8_t *ap = m + mesh_inv_va;
        for (uint32_t j = 0u; j < 16u; j++) {
            A.u[j] = le_ld32(ap + (j << 2));
        }
    }
    for (uint32_t i = 0u; i < n; i++) {
        uint32_t bidx = indexed ? (uint32_t)m_ld16(m, idx_arr_va + (i << 1)) : i;
        const uint8_t *bp = m + bone_arr_va + (bidx << 6);
        const uint8_t *cp = m + inv_bind_va + (i << 6);
        for (uint32_t j = 0u; j < 16u; j++) B.u[j] = le_ld32(bp + (j << 2));
        for (uint32_t j = 0u; j < 16u; j++) C.u[j] = le_ld32(cp + (j << 2));
        hk_ps_affine_mul_4x4(&T, &B, &C);
        hk_ps_affine_mul_4x4(&O, &A, &T);
        uint8_t *op = m + out_va + (i << 6);
        for (uint32_t j = 0u; j < 16u; j++) le_st32(op + (j << 2), O.u[j]);
    }
#else
    float a[16];
    for (uint32_t j = 0u; j < 16u; j++) {
        a[j] = m_ldf32(m, mesh_inv_va + (j << 2));
    }
    for (uint32_t i = 0u; i < n; i++) {
        uint32_t bidx = indexed ? (uint32_t)m_ld16(m, idx_arr_va + (i << 1)) : i;
        uint32_t b_va = bone_arr_va + (bidx << 6);
        uint32_t c_va = inv_bind_va + (i << 6);
        uint32_t o_va = out_va + (i << 6);

        float b[16], c[16], t[16];
        for (uint32_t j = 0u; j < 16u; j++) b[j] = m_ldf32(m, b_va + (j << 2));
        for (uint32_t j = 0u; j < 16u; j++) c[j] = m_ldf32(m, c_va + (j << 2));

        // T = B * C (exact non-FMA affine 4x4 matmul)
        for (uint32_t r = 0u; r < 4u; r++) {
            float b0 = b[r], b1 = b[4u + r], b2 = b[8u + r], b3 = b[12u + r];
            t[0u + r]  = (b0 * c[0u]  + b1 * c[1u])  + b2 * c[2u];
            t[4u + r]  = b2 * c[6u]   + (b0 * c[4u]  + b1 * c[5u]);
            t[8u + r]  = b2 * c[10u]  + (b0 * c[8u]  + b1 * c[9u]);
            t[12u + r] = b2 * c[14u]  + (b1 * c[13u] + (b3 + b0 * c[12u]));
        }

        // O = A * T (exact non-FMA affine 4x4 matmul)
        for (uint32_t r = 0u; r < 4u; r++) {
            float a0 = a[r], a1 = a[4u + r], a2 = a[8u + r], a3 = a[12u + r];
            m_stf32(m, o_va + ((0u  + r) << 2), (a0 * t[0u]  + a1 * t[1u])  + a2 * t[2u]);
            m_stf32(m, o_va + ((4u  + r) << 2), a2 * t[6u]   + (a0 * t[4u]  + a1 * t[5u]));
            m_stf32(m, o_va + ((8u  + r) << 2), a2 * t[10u]  + (a0 * t[8u]  + a1 * t[9u]));
            m_stf32(m, o_va + ((12u + r) << 2), a2 * t[14u]  + (a1 * t[13u] + (a3 + a0 * t[12u])));
        }
    }
#endif
}

static inline void hk_oskin_prep_matrices_030a0a50(
    uint8_t *m, uint32_t mesh_inv_va, uint32_t bone_arr_va,
    uint32_t idx_arr_va, uint32_t inv_bind_va,
    uint32_t num_bones, uint32_t out_va) {
    hk_oskin_prep_matrices_impl(m, mesh_inv_va, bone_arr_va, idx_arr_va,
                                inv_bind_va, num_bones, out_va, 1);
}

static inline void hk_oskin_prep_matrices_0309fa40(
    uint8_t *m, uint32_t mesh_inv_va, uint32_t bone_arr_va,
    uint32_t inv_bind_va, uint32_t num_bones, uint32_t out_va) {
    hk_oskin_prep_matrices_impl(m, mesh_inv_va, bone_arr_va, 0u,
                                inv_bind_va, num_bones, out_va, 0);
}

static HK_NOINLINE_NOCLONE void hk_oskin_blend_and_store(
    uint8_t *m, uint32_t scratch,
    uint32_t bone_va, uint32_t w_va,
    int n_bones, int w16,
    float px, float py, float pz,
    uint32_t dst_va, int write_vec4) {
    const float k_inv255   = u32_to_f32(0x3b808081u);
    const float k_inv65535 = u32_to_f32(0x37800080u);

#ifdef __WIIU__
    if (__builtin_expect(n_bones < 2 || n_bones > 8, 0)) {
        goto scalar_fallback;
    }
    // Wave Q4 R1: Non-FMA PPC32 Paired-Singles bone-matrix blend + transform (11 volatile FPRs,
    // ZERO ps_madd, 0-ULP IEEE-754 single-precision bit-exact with scalar ARM64 fmul+fadd!).
    HkPsMat4 mats[8];
    float __attribute__((aligned(16))) ws[8];
    HkPsVec4 pos;
    HkPsVec4 out;
    pos.f[0] = px;
    pos.f[1] = py;
    pos.f[2] = pz;
    pos.f[3] = 0.0f;

    for (int k = 0; k < n_bones; k++) {
        uint32_t mk = scratch + ((uint32_t)m_ld16(m, bone_va + (uint32_t)(k << 1)) << 6);
        ws[k] = w16 ? ((float)(uint32_t)m_ld16(m, w_va + (uint32_t)(k << 1)) * k_inv65535)
                    : ((float)(uint32_t)m_ld8(m, w_va + (uint32_t)k)         * k_inv255);
        const uint8_t *ms = m + mk;
        for (uint32_t j = 0u; j < 16u; j++) {
            mats[k].u[j] = le_ld32(ms + (j << 2));
        }
    }

    const float *mp  = mats[0].f;
    const float *wp  = ws;
    const float *pp  = pos.f;
    float       *op  = out.f;
    uint32_t     rem = (uint32_t)(n_bones - 1);
    double c0a, c0b, c1a, c1b, c2a, c2b, c3a, c3b, wk, ma, mb;
    __asm__ volatile(
        "psq_l    %[wk],   0(%[wp]), 1, 0\n\t"
        "psq_l    %[c0a],  0(%[mp]), 0, 0\n\t"
        "psq_l    %[c0b],  8(%[mp]), 0, 0\n\t"
        "psq_l    %[c1a], 16(%[mp]), 0, 0\n\t"
        "psq_l    %[c1b], 24(%[mp]), 0, 0\n\t"
        "psq_l    %[c2a], 32(%[mp]), 0, 0\n\t"
        "psq_l    %[c2b], 40(%[mp]), 0, 0\n\t"
        "psq_l    %[c3a], 48(%[mp]), 0, 0\n\t"
        "psq_l    %[c3b], 56(%[mp]), 0, 0\n\t"
        "ps_muls0 %[c0a], %[c0a], %[wk]\n\t"
        "ps_muls0 %[c0b], %[c0b], %[wk]\n\t"
        "ps_muls0 %[c1a], %[c1a], %[wk]\n\t"
        "ps_muls0 %[c1b], %[c1b], %[wk]\n\t"
        "ps_muls0 %[c2a], %[c2a], %[wk]\n\t"
        "ps_muls0 %[c2b], %[c2b], %[wk]\n\t"
        "ps_muls0 %[c3a], %[c3a], %[wk]\n\t"
        "ps_muls0 %[c3b], %[c3b], %[wk]\n\t"
        "mtctr    %[rem]\n\t"
        "1:\n\t"
        "addi     %[wp],  %[wp],  4\n\t"
        "addi     %[mp],  %[mp],  64\n\t"
        "psq_l    %[wk],   0(%[wp]), 1, 0\n\t"
        "psq_l    %[ma],   0(%[mp]), 0, 0\n\t"
        "psq_l    %[mb],   8(%[mp]), 0, 0\n\t"
        "ps_muls0 %[ma],  %[ma],  %[wk]\n\t"
        "ps_muls0 %[mb],  %[mb],  %[wk]\n\t"
        "ps_add   %[c0a], %[c0a], %[ma]\n\t"
        "ps_add   %[c0b], %[c0b], %[mb]\n\t"
        "psq_l    %[ma],  16(%[mp]), 0, 0\n\t"
        "psq_l    %[mb],  24(%[mp]), 0, 0\n\t"
        "ps_muls0 %[ma],  %[ma],  %[wk]\n\t"
        "ps_muls0 %[mb],  %[mb],  %[wk]\n\t"
        "ps_add   %[c1a], %[c1a], %[ma]\n\t"
        "ps_add   %[c1b], %[c1b], %[mb]\n\t"
        "psq_l    %[ma],  32(%[mp]), 0, 0\n\t"
        "psq_l    %[mb],  40(%[mp]), 0, 0\n\t"
        "ps_muls0 %[ma],  %[ma],  %[wk]\n\t"
        "ps_muls0 %[mb],  %[mb],  %[wk]\n\t"
        "ps_add   %[c2a], %[c2a], %[ma]\n\t"
        "ps_add   %[c2b], %[c2b], %[mb]\n\t"
        "psq_l    %[ma],  48(%[mp]), 0, 0\n\t"
        "psq_l    %[mb],  56(%[mp]), 0, 0\n\t"
        "ps_muls0 %[ma],  %[ma],  %[wk]\n\t"
        "ps_muls0 %[mb],  %[mb],  %[wk]\n\t"
        "ps_add   %[c3a], %[c3a], %[ma]\n\t"
        "ps_add   %[c3b], %[c3b], %[mb]\n\t"
        "bdnz     1b\n\t"
        // out = ((c3 + c0 * px) + c1 * py) + c2 * pz (non-FMA!)
        "psq_l    %[ma],   0(%[pp]), 0, 0\n\t"
        "psq_l    %[mb],   8(%[pp]), 1, 0\n\t"
        "ps_muls0 %[c0a], %[c0a], %[ma]\n\t"
        "ps_muls0 %[c0b], %[c0b], %[ma]\n\t"
        "ps_muls1 %[c1a], %[c1a], %[ma]\n\t"
        "ps_muls1 %[c1b], %[c1b], %[ma]\n\t"
        "ps_muls0 %[c2a], %[c2a], %[mb]\n\t"
        "ps_muls0 %[c2b], %[c2b], %[mb]\n\t"
        "ps_add   %[c3a], %[c3a], %[c0a]\n\t"
        "ps_add   %[c3b], %[c3b], %[c0b]\n\t"
        "ps_add   %[c3a], %[c3a], %[c1a]\n\t"
        "ps_add   %[c3b], %[c3b], %[c1b]\n\t"
        "ps_add   %[c3a], %[c3a], %[c2a]\n\t"
        "ps_add   %[c3b], %[c3b], %[c2b]\n\t"
        "psq_st   %[c3a],  0(%[op]), 0, 0\n\t"
        "psq_st   %[c3b],  8(%[op]), 0, 0"
        : [c0a] "=&f"(c0a), [c0b] "=&f"(c0b), [c1a] "=&f"(c1a), [c1b] "=&f"(c1b),
          [c2a] "=&f"(c2a), [c2b] "=&f"(c2b), [c3a] "=&f"(c3a), [c3b] "=&f"(c3b),
          [wk]  "=&f"(wk),  [ma]  "=&f"(ma),  [mb]  "=&f"(mb),
          [mp]  "+&b"(mp),  [wp]  "+&b"(wp),
          "=m"(out)
        : [rem] "r"(rem), [pp] "b"(pp), [op] "b"(op),
          "m"(mats), "m"(ws), "m"(pos)
        : "ctr"
    );
    le_st32(m + dst_va + 0x00u, out.u[0]);
    le_st32(m + dst_va + 0x04u, out.u[1]);
    le_st32(m + dst_va + 0x08u, out.u[2]);
    if (write_vec4) {
        le_st32(m + dst_va + 0x0cu, out.u[3]);
    }
    return;
scalar_fallback:
#endif
    {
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

static void hk_oskin_run_chunks_range(
    uint8_t *m, uint32_t types_p,
    uint32_t c8_p, uint32_t c7_p, uint32_t c6_p, uint32_t c5_p,
    uint32_t c4_p, uint32_t c3_p, uint32_t c2_p, uint32_t c1_p,
    uint32_t dst_base, uint32_t dst_stride,
    uint32_t scratch, uint32_t local_p,
    int32_t ci_lo, int32_t ci_hi,
    int is_packed, int write_vec4) {
    uint32_t lp_step = is_packed ? 0x80u : 0x100u;

    for (int32_t ci = ci_lo; ci < ci_hi; ci++) {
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

static void hk_oskin_run_chunks(uint8_t *m, uint32_t self_va, uint32_t mesh_va,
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

    hk_oskin_run_chunks_range(m, types_p,
                              c8_p, c7_p, c6_p, c5_p, c4_p, c3_p, c2_p, c1_p,
                              dst_base, dst_stride, scratch, local_p,
                              0, num_chunks, is_packed, write_vec4);
}

#ifndef GAME_HOT_HLE_STANDALONE
typedef struct T13OskinSlice {
    uint32_t c8_p, c7_p, c6_p, c5_p, c4_p, c3_p, c2_p, c1_p;
    uint32_t local_p;
    int32_t  ci_lo;
    int32_t  ci_hi;
} T13OskinSlice;

typedef struct T13OskinJob {
    uint8_t      *m;
    uint32_t      types_p;
    uint32_t      dst_base;
    uint32_t      dst_stride;
    uint32_t      scratch;
    int           is_packed;
    int           write_vec4;
    T13OskinSlice slices[2];
} T13OskinJob;

static void t13_oskin_c2_worker(Cpu *c, uint32_t idx, void *user) {
    (void)c;
    const T13OskinJob   *j = (const T13OskinJob *)user;
    const T13OskinSlice *s = &j->slices[idx];
    hk_oskin_run_chunks_range(j->m, j->types_p,
                              s->c8_p, s->c7_p, s->c6_p, s->c5_p,
                              s->c4_p, s->c3_p, s->c2_p, s->c1_p,
                              j->dst_base, j->dst_stride,
                              j->scratch, s->local_p,
                              s->ci_lo, s->ci_hi,
                              j->is_packed, j->write_vec4);
}

// Wave Q5: Split hclObjectSpaceSkinPOperator vertex skinning [0..mid) / [mid..num_chunks) across
// Core 1 + Core 2 when >= 4 chunks (>= 64 vertices) and 32-byte cache-line bitmask proves 100%
// disjoint per-vertex output (zero padding-lane race, zero Espresso false sharing!).
static __attribute__((noinline)) int t13_oskin_try_fanout(
    Cpu *c, uint8_t *m, uint32_t self_va, uint32_t mesh_va,
    uint32_t scratch, uint32_t local_p, int is_packed, int write_vec4) {
    int32_t num_chunks = (int32_t)m_ld32(m, self_va + 0xf8u);
    if (num_chunks < 4 || t12_amc_can_fanout_cloth(c) == 0u) {
        return 0;
    }

    uint32_t dst_base   = m_ldp32(m, mesh_va + 0x18u);
    uint32_t dst_stride = (uint32_t)m_ld8(m, mesh_va + 0x24u);
    uint32_t elem_bytes = write_vec4 ? 16u : 12u;
    if (dst_stride < elem_bytes) {
        return 0;
    }

    uint32_t c8_p    = m_ldp32(m, self_va + 0x70u);
    uint32_t c7_p    = m_ldp32(m, self_va + 0x80u);
    uint32_t c6_p    = m_ldp32(m, self_va + 0x90u);
    uint32_t c5_p    = m_ldp32(m, self_va + 0xa0u);
    uint32_t c4_p    = m_ldp32(m, self_va + 0xb0u);
    uint32_t c3_p    = m_ldp32(m, self_va + 0xc0u);
    uint32_t c2_p    = m_ldp32(m, self_va + 0xd0u);
    uint32_t c1_p    = m_ldp32(m, self_va + 0xe0u);
    uint32_t types_p = m_ldp32(m, self_va + 0xf0u);
    uint32_t lp_step = is_packed ? 0x80u : 0x100u;

    int32_t mid = num_chunks >> 1;

    T13OskinJob job;
    job.m          = m;
    job.types_p    = types_p;
    job.dst_base   = dst_base;
    job.dst_stride = dst_stride;
    job.scratch    = scratch;
    job.is_packed  = is_packed;
    job.write_vec4 = write_vec4;

    job.slices[0].c8_p    = c8_p;
    job.slices[0].c7_p    = c7_p;
    job.slices[0].c6_p    = c6_p;
    job.slices[0].c5_p    = c5_p;
    job.slices[0].c4_p    = c4_p;
    job.slices[0].c3_p    = c3_p;
    job.slices[0].c2_p    = c2_p;
    job.slices[0].c1_p    = c1_p;
    job.slices[0].local_p = local_p;
    job.slices[0].ci_lo   = 0;
    job.slices[0].ci_hi   = mid;

    // 2048-bit (64 KiB output buffer) physical 32-byte cache-line bitmask for Half A [0..mid)
    uint64_t half_a_cl[32];
    memset(half_a_cl, 0, sizeof(half_a_cl));
    uint32_t align_off = dst_base & 31u;
    uint32_t lp_cur    = local_p;

    for (int32_t ci = 0; ci < mid; ci++) {
        uint32_t ctype = (uint32_t)m_ld8(m, types_p + (uint32_t)ci);
        uint32_t vptr  = 0u;
        switch (ctype) {
        case 0u: vptr = c4_p; c4_p += 0xe0u;  lp_cur += lp_step; break;
        case 1u: vptr = c3_p; c3_p += 0xb0u;  lp_cur += lp_step; break;
        case 2u: vptr = c2_p; c2_p += 0x80u;  lp_cur += lp_step; break;
        case 3u: vptr = c1_p; c1_p += 0x40u;  lp_cur += lp_step; break;
        case 5u: vptr = c8_p; c8_p += 0x220u; lp_cur += lp_step; break;
        case 6u: vptr = c7_p; c7_p += 0x1e0u; lp_cur += lp_step; break;
        case 7u: vptr = c6_p; c6_p += 0x1a0u; lp_cur += lp_step; break;
        case 8u: vptr = c5_p; c5_p += 0x160u; lp_cur += lp_step; break;
        default: continue;
        }
        for (uint32_t v = 0u; v < 16u; v++) {
            uint32_t vidx = (uint32_t)m_ld16(m, vptr + (v << 1));
            uint32_t b0   = align_off + vidx * dst_stride;
            uint32_t cl0  = b0 >> 5;
            uint32_t cl1  = (b0 + elem_bytes - 1u) >> 5;
            if (cl1 >= 2048u) {
                return 0;
            }
            half_a_cl[cl0 >> 6] |= (1ull << (cl0 & 63u));
            half_a_cl[cl1 >> 6] |= (1ull << (cl1 & 63u));
        }
    }

    job.slices[1].c8_p    = c8_p;
    job.slices[1].c7_p    = c7_p;
    job.slices[1].c6_p    = c6_p;
    job.slices[1].c5_p    = c5_p;
    job.slices[1].c4_p    = c4_p;
    job.slices[1].c3_p    = c3_p;
    job.slices[1].c2_p    = c2_p;
    job.slices[1].c1_p    = c1_p;
    job.slices[1].local_p = lp_cur;
    job.slices[1].ci_lo   = mid;
    job.slices[1].ci_hi   = num_chunks;

    // Verify Half B [mid..num_chunks) touches ZERO cache lines of Half A!
    for (int32_t ci = mid; ci < num_chunks; ci++) {
        uint32_t ctype = (uint32_t)m_ld8(m, types_p + (uint32_t)ci);
        uint32_t vptr  = 0u;
        switch (ctype) {
        case 0u: vptr = c4_p; c4_p += 0xe0u;  break;
        case 1u: vptr = c3_p; c3_p += 0xb0u;  break;
        case 2u: vptr = c2_p; c2_p += 0x80u;  break;
        case 3u: vptr = c1_p; c1_p += 0x40u;  break;
        case 5u: vptr = c8_p; c8_p += 0x220u; break;
        case 6u: vptr = c7_p; c7_p += 0x1e0u; break;
        case 7u: vptr = c6_p; c6_p += 0x1a0u; break;
        case 8u: vptr = c5_p; c5_p += 0x160u; break;
        default: continue;
        }
        for (uint32_t v = 0u; v < 16u; v++) {
            uint32_t vidx = (uint32_t)m_ld16(m, vptr + (v << 1));
            uint32_t b0   = align_off + vidx * dst_stride;
            uint32_t cl0  = b0 >> 5;
            uint32_t cl1  = (b0 + elem_bytes - 1u) >> 5;
            if (cl1 >= 2048u ||
                (half_a_cl[cl0 >> 6] & (1ull << (cl0 & 63u))) != 0ull ||
                (half_a_cl[cl1 >> 6] & (1ull << (cl1 & 63u))) != 0ull) {
                return 0;
            }
        }
    }

    return (t12_amc_try_fanout_cloth_insts(c, 2u, t13_oskin_c2_worker, &job) != 0u) ? 1 : 0;
}
#endif

void hle_game_030b2120(Cpu *c) {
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

    // Wave Q4 R1: Native C lifted matrix prep helpers (0x030a0a50 indexed / 0x0309fa40 linear):
    //   used_bones >= 1 -> 0x030a0a50(mesh+0xd0, xform->0x18, self->0x58, self->0x48, num_bones, scratch)
    //   used_bones <  1 -> 0x0309fa40(mesh+0xd0, xform->0x18, self->0x48, num_bones, scratch)
    uint32_t inv_bind = m_ldp32(m, self_va + 0x48u);
    uint32_t bone_arr = m_ldp32(m, xform_va + 0x18u);
    if (used_bones >= 1) {
        uint32_t idx_arr = m_ldp32(m, self_va + 0x58u);
        hk_oskin_prep_matrices_030a0a50(m, mesh_va + 0xd0u, bone_arr, idx_arr,
                                        inv_bind, num_bones, scratch);
    } else {
        hk_oskin_prep_matrices_0309fa40(m, mesh_va + 0xd0u, bone_arr,
                                        inv_bind, num_bones, scratch);
    }

    if (__builtin_expect(ms_prep != 0ull, 0)) {
        hk_timer_end_impl(c, ms_prep, 0x0396dc87ull, 0); // "Et"
    }

    uint64_t ms_skin = hk_tls_get(c, m_ld16(m, ms_key_va), 0x030b2278ull);
    if (__builtin_expect(ms_skin != 0ull, 0)) {
        hk_timer_begin_impl(c, ms_skin, 0x03929374ull); // "TtObject Space Deform"
    }

    int fanned_skin = 0;
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect((int32_t)m_ld32(m, self_va + 0xf8u) >= 4, 0)) {
        fanned_skin = t13_oskin_try_fanout(c, m, self_va, mesh_va, scratch, local_p,
                                           is_packed, write_vec4);
    }
#endif
    if (!fanned_skin) {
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
