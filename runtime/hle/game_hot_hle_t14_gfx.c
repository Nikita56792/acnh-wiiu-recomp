// Native C HLE implementations of Tier-14 (Wave 19) ACNH v1.0.0 ResDic, nn::vfx,
// and gsys Graphics hotspots:
//   1. 0x029598d0: nn::g3d::SkeletalAnimObj::Bind (ResDic Patricia-trie lookup #1 + inlined 0x02955860)
//   2. 0x02959cc0: nn::g3d::SkeletalAnimObj::Bind retarget (ResDic Patricia-trie lookup #2)
//   3. 0x028d7a50: nn::vfx::Emitter matrix / particle transform math (+ inlined tail-call 0x028cd8f0)
//   4. 0x028f5c30: nn::vfx::Emitter 4x4 matrix transform + NEON-exact 4x4 inverse + UBO draw loop
//   5. 0x02adba50: gsys bone/model callback dispatch (direct C call to Wave 18 hle_game_02adc4e0 + vcall)
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// FP contraction is disabled so separate ARM64 fmul+fadd/fsub stay 0-ULP bit-exact;
// ARM64 fmla/fmls instructions explicitly use fmaf().
// ZERO lwarx/stwcx. instructions emitted in this TU.
// All callee-saved guest registers (x[19]..x[29], x[30], sp, v[8]..v[15]) are strictly preserved.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle_t14_gfx.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "game_hot_hle_t13_fld.h"
#include "rt.h"
__attribute__((weak)) extern void hle_game_01667700(Cpu *c);
__attribute__((weak)) void hle_game_01760550(Cpu *c) { c->pc = 0x01760550ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_028fa680(Cpu *c) { c->pc = 0x028fa680ull; rt_dispatch(c); }
// Wave O Eng 4 direct weak call into t51_wave_m_nonamc_other.c (pure bone retarget quat leaf)
__attribute__((weak)) void hle_game_02957250(Cpu *c) { c->pc = 0x02957250ull; rt_dispatch(c); }
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Common endian-safe, raw-word, FP, and dispatch helpers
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

// Raw host-endian 32-bit word load/store (zero endian swaps on Big-Endian PPC32 for opaque LE guest lanes).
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

ACNH_ALWAYS_INLINE void m_ld_f4(const uint8_t *m, uint32_t a, float out[4]) {
    out[0] = m_ldf32(m, a + 0u);
    out[1] = m_ldf32(m, a + 4u);
    out[2] = m_ldf32(m, a + 8u);
    out[3] = m_ldf32(m, a + 12u);
}

ACNH_ALWAYS_INLINE void m_st_f4(uint8_t *m, uint32_t a, const float v[4]) {
    m_stf32(m, a + 0u,  v[0]);
    m_stf32(m, a + 4u,  v[1]);
    m_stf32(m, a + 8u,  v[2]);
    m_stf32(m, a + 12u, v[3]);
}

// Exact AArch64 FCVTZS (32-bit signed int, round toward zero, saturate, NaN -> 0)
ACNH_ALWAYS_INLINE int32_t arm_fcvtzs_f32(float f) {
    if (isnan(f)) return 0;
    if (f >= 2147483648.0f) return INT32_MAX;
    if (f <= -2147483648.0f) return INT32_MIN;
    return (int32_t)f;
}

// Exact 1-cycle IEEE-754 multiply-by-(-1.0f) barrier matching ARM64 `fmul v, v, (-1.0)`:
// - Preserves NaN sign bit (unlike bitwise `fneg`)
// - Prevents Clang/GCC from mis-folding `fmaf(a,b,c) * -1.0f` into ARM64 `fnmadd` (which gets opposite-zero signs wrong!)
ACNH_ALWAYS_INLINE float exact_fmul_neg1_f32(float a) {
    float neg1 = -1.0f;
#if defined(__PPC__) && !defined(__PPC64__)
    float r;
    __asm__("fmuls %0, %1, %2" : "=f"(r) : "f"(a), "f"(neg1));
    return r;
#elif defined(__aarch64__)
    float r;
    __asm__("fmul %s0, %s1, %s2" : "=w"(r) : "w"(a), "w"(neg1));
    return r;
#else
    volatile float v = neg1;
    return a * v;
#endif
}

// Exact AArch64 FRECPE (float32, RN default) + FRECPS (2.0 - a*b with inf*0 -> 2.0)
static const uint8_t t14_recip_tab[256] = {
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

static inline float arm_frecpe_f32(float a) {
    uint32_t x   = f32_to_u32(a);
    uint32_t s   = x & 0x80000000u;
    uint32_t mag = x & 0x7fffffffu;
    if (mag > 0x7f800000u) return u32_to_f32(x | 0x00400000u); // NaN -> quiet NaN
    if (mag == 0x7f800000u) return u32_to_f32(s);              // Inf -> signed 0
    if (mag == 0u) return u32_to_f32(s | 0x7f800000u);         // 0 -> signed Inf
    if (mag < (1u << 21)) return u32_to_f32(s | 0x7f800000u);  // overflow to Inf (RN)
    int32_t  e    = (int32_t)(mag >> 23);
    uint32_t frac = mag & 0x7fffffu;
    if (e == 0) {
        if (!(frac >> 22)) { e = -1; frac = (frac << 2) & 0x7fffffu; }
        else               {         frac = (frac << 1) & 0x7fffffu; }
    }
    int32_t  re  = 253 - e;
    uint32_t est = (uint32_t)t14_recip_tab[frac >> 15];
    uint32_t f   = est << 15;
    if (re == 0)       { f = (f >> 1) | (1u << 22); }
    else if (re == -1) { f = (f >> 2) | (1u << 21); re = 0; }
    return u32_to_f32(s | ((uint32_t)re << 23) | f);
}

static inline float arm_frecps_f32(float a, float b) {
    uint32_t xa = f32_to_u32(a);
    uint32_t ua = xa & 0x7fffffffu;
    uint32_t ub = f32_to_u32(b) & 0x7fffffffu;
    if (ua > 0x7f800000u) return u32_to_f32(xa | 0x00400000u);
    if ((ua == 0x7f800000u && ub == 0u) || (ua == 0u && ub == 0x7f800000u)) {
        return 2.0f;
    }
    return fmaf(-a, b, 2.0f);
}

// Fast guest call preserving caller's LR (c->x[30]) while setting the exact AArch64 return address.
ACNH_ALWAYS_INLINE void gfx_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

#ifndef GAME_HOT_HLE_STANDALONE
#define GFX_CALL_HLE(c, direct_fn, target_va, ret_lr) \
    do {                                              \
        uint64_t _saved_lr = (c)->x[30];              \
        (c)->x[30] = (ret_lr);                        \
        direct_fn((c));                               \
        (c)->x[30] = _saved_lr;                       \
    } while (0)
#else
#define GFX_CALL_HLE(c, direct_fn, target_va, ret_lr) \
    gfx_call((c), (target_va), (ret_lr))
#endif

// ============================================================================
// Shared nn::util::ResDic Patricia-trie lookup (100% ARM64 bit-exact)
// ============================================================================

// Walks the bit-indexed Patricia trie at `dic` (root node at dic + 8, stride 16B,
// ref_bit at +0, child[0]/child[1] uint16 at +4/+6, ResString* at +8).
// Returns entry index (cur_idx - 1 >= 0) on exact match, or -1 on miss / root hit.
ACNH_ALWAYS_INLINE int32_t resdic_find_index(const uint8_t *m, uint32_t dic,
                                             const char *key, uint32_t key_len) {
    uint32_t nodes    = dic + 8u;
    int32_t  prev_bit = (int32_t)m_ld32(m, nodes);
    uint32_t cur_idx  = m_ld16(m, nodes + 4u);
    uint32_t cur_node = nodes + (cur_idx << 4);
    int32_t  cur_bit  = (int32_t)m_ld32(m, cur_node);

    while (prev_bit < cur_bit) {
        uint32_t bit = 0u;
        if (cur_bit >= 0) {
            uint32_t byte_off = (uint32_t)cur_bit >> 3;
            if (byte_off < key_len) {
                uint8_t ch = (uint8_t)key[key_len - 1u - byte_off];
                bit = (ch >> ((uint32_t)cur_bit & 7u)) & 1u;
            }
        }
        prev_bit = cur_bit;
        cur_idx  = m_ld16(m, cur_node + 4u + (bit << 1));
        cur_node = nodes + (cur_idx << 4);
        cur_bit  = (int32_t)m_ld32(m, cur_node);
    }

    if (cur_idx == 0u) return -1;

    uint32_t node_str_obj = m_ldp32(m, cur_node + 8u);
    uint32_t node_len     = m_ld16(m, node_str_obj);
    if (key_len != node_len) return -1;
    if (key_len != 0u && memcmp(m + node_str_obj + 2u, key, (size_t)key_len) != 0) {
        return -1;
    }
    return (int32_t)(cur_idx - 1u);
}

// ============================================================================
// 1. 0x029598d0: nn::g3d::SkeletalAnimObj::Bind (ResDic Patricia-trie #1)
//    Pure native C (inlines 0x02955860 + native strlen/memcmp, ZERO guest_calls).
// ============================================================================

ACNH_HOT void hle_game_029598d0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0]; // x19
    uint32_t skel = (uint32_t)c->x[1]; // x20

    // Inlined 0x02955860(self + 0x58, *(uint16_t *)(skel + 0x38))
    uint32_t tbl_hdr  = self + 0x58u;
    uint16_t tgt_cnt  = m_ld16(m, skel + 0x38u);
    uint16_t old_cnt  = m_ld16(m, tbl_hdr + 0xcu);
    uint32_t fill_cnt = (old_cnt < tgt_cnt) ? (uint32_t)tgt_cnt : (uint32_t)old_cnt;
    m_st16(m, tbl_hdr + 0xeu, tgt_cnt);
    if (fill_cnt != 0u) {
        uint32_t tbl_arr = m_ldp32(m, tbl_hdr);
        memset(m + tbl_arr, 0xff, (size_t)fill_cnt << 2);
    }

    uint32_t n_anim   = m_ld16(m, self + 0x64u);
    uint32_t res_mask = 0u;

    if (n_anim != 0u) {
        uint32_t dic      = m_ldp32(m, skel + 8u);
        uint32_t anim_arr = m_ldp32(m, self + 0x70u);
        uint32_t tbl_arr  = m_ldp32(m, tbl_hdr);

        if (dic == 0u) {
            res_mask = 0x10000u;
        } else {
            for (uint32_t i = 0u; i < n_anim; i++) {
                uint32_t    name_obj = m_ldp32(m, anim_arr + i * 0x38u);
                const char *key      = (const char *)(m + name_obj + 2u);
                uint32_t    key_len  = (uint32_t)strlen(key);
                int32_t     idx      = resdic_find_index(m, dic, key, key_len);
                if (idx < 0) {
                    res_mask |= 0x10000u;
                    continue;
                }
                uint32_t slot_i = tbl_arr + (i << 2);
                uint32_t v1     = (m_ld32(m, slot_i) & 0x3fff8000u) | ((uint32_t)idx & 0x7fffu);
                m_st32(m, slot_i, v1);

                uint32_t slot_e = tbl_arr + ((uint32_t)idx << 2);
                uint32_t v2     = (m_ld32(m, slot_e) & 0xc0007fffu) | ((i & 0x7fffu) << 15);
                m_st32(m, slot_e, v2);

                res_mask |= 1u;
            }
        }
    }

    m_st16(m, self + 0x60u, (uint16_t)(m_ld16(m, self + 0x60u) | 1u));
    uint32_t g_ptr_va = m_ldp32(m, 0x04318f58u);
    m_st32(m, self + 0x40u, m_ld32(m, g_ptr_va));

    int32_t cnt3c = (int32_t)m_ld32(m, self + 0x3cu);
    if (cnt3c >= 1 && cnt3c <= (int32_t)m_ld32(m, self + 0x38u)) {
        int32_t  k   = 0;
        uint32_t off = 0u;
        do {
            uint32_t arr30 = m_ldp32(m, self + 0x30u);
            m_st32(m, arr30 + off, 0x7f800000u);
            cnt3c = (int32_t)m_ld32(m, self + 0x3cu);
            k++;
            off += 0xcu;
        } while (k < cnt3c);
    }

    c->x[0] = (uint64_t)res_mask;
}

// ============================================================================
// 2. 0x02959cc0: nn::g3d::SkeletalAnimObj::Bind retarget (ResDic Patricia-trie #2)
//    Native Patricia-trie lookup + strlen/memcmp; calls 0x02957250 on matched bones.
// ============================================================================

ACNH_HOT void hle_game_02959cc0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t self     = (uint32_t)c->x[0]; // x21
    uint32_t src_skel = (uint32_t)c->x[1];
    uint32_t dst_skel = (uint32_t)c->x[2];

    uint32_t n_anim = m_ld16(m, self + 0x64u);
    if (n_anim == 0u) {
        c->x[0] = 0ull;
        return;
    }

    uint32_t res_mask = 0u;

    for (uint32_t i = 0u; i < n_anim; i++) {
        uint32_t out_q = m_ldp32(m, self + 0x80u) + (i << 4);
        // Identity quaternion {0.0f, 0.0f, 0.0f, 1.0f} from 0x039d5a00
        m_st64(m, out_q + 0u, 0ull);
        m_st32(m, out_q + 8u, 0u);
        m_st32(m, out_q + 12u, 0x3f800000u);

        uint32_t dic = m_ldp32(m, dst_skel + 8u);
        if (dic == 0u) {
            res_mask |= 0x10000u;
            continue;
        }

        uint32_t    name_obj   = m_ldp32(m, m_ldp32(m, self + 0x70u) + i * 0x38u);
        uint32_t    bind_entry = m_ld32(m, m_ldp32(m, self + 0x58u) + (i << 2));
        const char *key        = (const char *)(m + name_obj + 2u);
        uint32_t    key_len    = (uint32_t)strlen(key);
        int32_t     idx        = resdic_find_index(m, dic, key, key_len);
        if (idx < 0) {
            res_mask |= 0x10000u;
            continue;
        }

        uint32_t src_idx = bind_entry & 0x7fffu;
        if (src_idx == 0x7fffu) {
            res_mask |= 0x10000u;
            continue;
        }

        uint32_t src_bone = m_ldp32(m, src_skel + 0x10u) + src_idx * 0x60u;
        uint32_t dst_bone = m_ldp32(m, dst_skel + 0x10u) + (uint32_t)idx * 0x60u;
        res_mask |= 1u;

        c->x[0] = (uint64_t)out_q;
        c->x[1] = (uint64_t)src_bone;
        c->x[2] = (uint64_t)dst_bone;
        GFX_CALL_HLE(c, hle_game_02957250, 0x02957250ull, 0x02959e44ull);
    }

    c->x[0] = (uint64_t)res_mask;
}

// ============================================================================
// Shared native float 4x4 & 3x4 affine matrix helpers (0-ULP ARM64 NEON exact;
// Espresso Paired-Singles SIMD under __WIIU__, GQR0 = 0, <= 12 FPRs/block)
// ============================================================================

#ifdef __WIIU__
typedef union __attribute__((aligned(16))) {
    float    f[4];
    uint32_t u[4];
} T14PsVec4;

ACNH_ALWAYS_INLINE void t14_ps_stage_in4(const uint8_t *m, uint32_t va, T14PsVec4 *dst) {
    const uint8_t *p = m + va;
    dst->u[0] = le_ld32(p + 0u);
    dst->u[1] = le_ld32(p + 4u);
    dst->u[2] = le_ld32(p + 8u);
    dst->u[3] = le_ld32(p + 12u);
}

ACNH_ALWAYS_INLINE void t14_ps_stage_out4(uint8_t *m, uint32_t va, const T14PsVec4 *src) {
    uint8_t *p = m + va;
    le_st32(p + 0u,  src->u[0]);
    le_st32(p + 4u,  src->u[1]);
    le_st32(p + 8u,  src->u[2]);
    le_st32(p + 12u, src->u[3]);
}
#endif

// Computes dst = P * dst for 3x4 column-major affine matrices stored as 4 vec4 columns:
//   dst_c[j] = P_c[0]*dst_c[j][0] + P_c[1]*dst_c[j][1] + P_c[2]*dst_c[j][2]   (j = 0,1,2)
//   dst_c[3] = P_c[3] + (P_c[0]*dst_c[3][0] + P_c[1]*dst_c[3][1] + P_c[2]*dst_c[3][2])
// Exact ARM64 fmul + fmla + fmla + fadd operation order (0-ULP bit-exact).
static __attribute__((noinline)) void vfx_mul_affine34_inplace(uint8_t *m, uint32_t dst_va, uint32_t p_va) {
#ifdef __WIIU__
    T14PsVec4 p[4], c[4], o[4];
    t14_ps_stage_in4(m, p_va   + 0x00u, &p[0]);
    t14_ps_stage_in4(m, p_va   + 0x10u, &p[1]);
    t14_ps_stage_in4(m, p_va   + 0x20u, &p[2]);
    t14_ps_stage_in4(m, p_va   + 0x30u, &p[3]);
    t14_ps_stage_in4(m, dst_va + 0x00u, &c[0]);
    t14_ps_stage_in4(m, dst_va + 0x10u, &c[1]);
    t14_ps_stage_in4(m, dst_va + 0x20u, &c[2]);
    t14_ps_stage_in4(m, dst_va + 0x30u, &c[3]);

    double m00, m01, m10, m11, m20, m21, s01, s23, t0, t1;
    __asm__ volatile(
        "psq_l     %[m00],  0(%[p]), 0, 0\n\t"
        "psq_l     %[m01],  8(%[p]), 0, 0\n\t"
        "psq_l     %[m10], 16(%[p]), 0, 0\n\t"
        "psq_l     %[m11], 24(%[p]), 0, 0\n\t"
        "psq_l     %[m20], 32(%[p]), 0, 0\n\t"
        "psq_l     %[m21], 40(%[p]), 0, 0\n\t"
        // Column 0
        "psq_l     %[s01],  0(%[c]), 0, 0\n\t"
        "psq_l     %[s23],  8(%[c]), 0, 0\n\t"
        "ps_muls0  %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0  %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1 %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1 %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0 %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0 %[t1],  %[m21], %[s23], %[t1]\n\t"
        "psq_st    %[t0],   0(%[o]), 0, 0\n\t"
        "psq_st    %[t1],   8(%[o]), 0, 0\n\t"
        // Column 1
        "psq_l     %[s01], 16(%[c]), 0, 0\n\t"
        "psq_l     %[s23], 24(%[c]), 0, 0\n\t"
        "ps_muls0  %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0  %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1 %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1 %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0 %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0 %[t1],  %[m21], %[s23], %[t1]\n\t"
        "psq_st    %[t0],  16(%[o]), 0, 0\n\t"
        "psq_st    %[t1],  24(%[o]), 0, 0\n\t"
        // Column 2
        "psq_l     %[s01], 32(%[c]), 0, 0\n\t"
        "psq_l     %[s23], 40(%[c]), 0, 0\n\t"
        "ps_muls0  %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0  %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1 %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1 %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0 %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0 %[t1],  %[m21], %[s23], %[t1]\n\t"
        "psq_st    %[t0],  32(%[o]), 0, 0\n\t"
        "psq_st    %[t1],  40(%[o]), 0, 0\n\t"
        // Column 3: p[3] + (p[0..2] * c[3][0..2])
        "psq_l     %[s01], 48(%[c]), 0, 0\n\t"
        "psq_l     %[s23], 56(%[c]), 0, 0\n\t"
        "ps_muls0  %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0  %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1 %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1 %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0 %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0 %[t1],  %[m21], %[s23], %[t1]\n\t"
        "psq_l     %[s01], 48(%[p]), 0, 0\n\t"
        "psq_l     %[s23], 56(%[p]), 0, 0\n\t"
        "ps_add    %[t0],  %[s01], %[t0]\n\t"
        "ps_add    %[t1],  %[s23], %[t1]\n\t"
        "psq_st    %[t0],  48(%[o]), 0, 0\n\t"
        "psq_st    %[t1],  56(%[o]), 0, 0"
        : [m00] "=&f"(m00), [m01] "=&f"(m01), [m10] "=&f"(m10), [m11] "=&f"(m11),
          [m20] "=&f"(m20), [m21] "=&f"(m21), [s01] "=&f"(s01), [s23] "=&f"(s23),
          [t0]  "=&f"(t0),  [t1]  "=&f"(t1),
          "=m"(o)
        : [p] "b"(p), [c] "b"(c), [o] "b"(o),
          "m"(p), "m"(c));

    t14_ps_stage_out4(m, dst_va + 0x00u, &o[0]);
    t14_ps_stage_out4(m, dst_va + 0x10u, &o[1]);
    t14_ps_stage_out4(m, dst_va + 0x20u, &o[2]);
    t14_ps_stage_out4(m, dst_va + 0x30u, &o[3]);
#else
    float p0[4], p1[4], p2[4], p3[4];
    float c0[4], c1[4], c2[4], c3[4];
    m_ld_f4(m, p_va + 0x00u, p0);
    m_ld_f4(m, p_va + 0x10u, p1);
    m_ld_f4(m, p_va + 0x20u, p2);
    m_ld_f4(m, p_va + 0x30u, p3);

    m_ld_f4(m, dst_va + 0x00u, c0);
    m_ld_f4(m, dst_va + 0x10u, c1);
    m_ld_f4(m, dst_va + 0x20u, c2);
    m_ld_f4(m, dst_va + 0x30u, c3);

    float o0[4], o1[4], o2[4], o3[4];
    for (int k = 0; k < 4; k++) {
        o0[k] = fmaf(p2[k], c0[2], fmaf(p1[k], c0[1], p0[k] * c0[0]));
        o1[k] = fmaf(p2[k], c1[2], fmaf(p1[k], c1[1], p0[k] * c1[0]));
        o2[k] = fmaf(p2[k], c2[2], fmaf(p1[k], c2[1], p0[k] * c2[0]));
        float t3 = fmaf(p2[k], c3[2], fmaf(p1[k], c3[1], p0[k] * c3[0]));
        o3[k] = p3[k] + t3;
    }

    m_st_f4(m, dst_va + 0x00u, o0);
    m_st_f4(m, dst_va + 0x10u, o1);
    m_st_f4(m, dst_va + 0x20u, o2);
    m_st_f4(m, dst_va + 0x30u, o3);
#endif
}

// ============================================================================
// 3. 0x028d7a50: nn::vfx::Emitter matrix / particle transform math
//    Native float 3x4 affine transforms + raw memcpy + inlined tail-call 0x028cd8f0.
// ============================================================================

ACNH_HOT void hle_game_028d7a50(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t em      = (uint32_t)c->x[1]; // x19
    uint32_t em_set  = m_ldp32(m, em + 0x78u); // x20
    uint32_t res_p   = m_ldp32(m, em + 0x240u);

    if (m_ld8(m, res_p + 2u) != 0u) {
        c->x[1] = (uint64_t)(em + 0x350u);
        c->x[2] = (uint64_t)(em + 0x390u);
        c->x[3] = (uint64_t)em;
        gfx_call(c, 0x028d7340ull, 0x028d7a80ull);
        memcpy(m + em + 0x3d0u, m + em + 0x350u, 0x80u);
    } else {
        memcpy(m + em + 0x350u, m + em + 0x2d0u, 0x80u);
        memcpy(m + em + 0x3d0u, m + em + 0x2d0u, 0x80u);
    }

    uint32_t parent_mat1 = 0u;
    uint32_t parent_mat2 = 0u;
    int      do_mul      = 1;

    if (m_ld8(m, em) != 0u) {
        uint32_t data_a0 = m_ldp32(m, em + 0xa0u);
        if (m_ld8(m, data_a0 + 0x82cu) != 0u) {
            float a[4], b[4], r[4];
            m_ld_f4(m, em + 0x400u, a);
            m_ld_f4(m, em + 0x650u, b);
            r[0] = a[0] + b[0];
            r[1] = a[1] + b[1];
            r[2] = a[2] + b[2];
            r[3] = a[3] + b[3];
            m_st_f4(m, em + 0x400u, r);
            m_st_f4(m, em + 0x440u, r);
        }
        uint32_t parent    = m_ldp32(m, em + 0x5e0u);
        uint32_t parent_a0 = m_ldp32(m, parent + 0xa0u);
        if (m_ld8(m, parent_a0 + 0x793u) == 1u) {
            do_mul = 0;
        } else {
            parent_mat1 = parent + 0x3d0u;
            parent_mat2 = parent + 0x410u;
        }
    } else {
        parent_mat1 = em_set + 0x70u;
        parent_mat2 = em_set + 0xb0u;
    }

    if (do_mul) {
        vfx_mul_affine34_inplace(m, em + 0x3d0u, parent_mat1);
        vfx_mul_affine34_inplace(m, em + 0x410u, parent_mat2);
    }

    // Inlined tail-call 0x028cd8f0(em)
    c->x[0] = (uint64_t)em;

    uint32_t cb_res = m_ldp32(m, em + 0x240u);
    uint32_t cb_480 = m_ldp32(m, em + 0x480u);
    uint32_t cb_470 = m_ldp32(m, em + 0x470u);
    uint32_t cb_478 = m_ldp32(m, em + 0x478u);

    uint64_t fn0 = 0ull;
    if (m_ldp32(m, cb_res + 0x290u) != 0u) {
        uint32_t p = m_ldp32(m, m_ldp32(m, m_ldp32(m, em + 0x4d0u)) + 0x28u);
        fn0 = m_ld64(m, p + 0x18u);
    }

    if (fn0 != 0ull || cb_480 != 0u || cb_470 != 0u || cb_478 != 0u) {
        uint64_t saved_sp = c->sp;
        uint32_t sp_va    = (uint32_t)(saved_sp - 0x30ull);
        uint32_t arg_va   = sp_va + 8u;
        c->sp = (uint64_t)sp_va;
        m_st64(m, arg_va, (uint64_t)em);

        if (fn0 != 0ull) {
            c->x[0] = (uint64_t)arg_va;
            gfx_call(c, fn0, 0x028cd938ull);
        }
        if (cb_480 != 0u) {
            uint64_t fn = m_ld64(m, cb_480 + 0x18u);
            if (fn != 0ull) {
                c->x[0] = (uint64_t)arg_va;
                gfx_call(c, fn, 0x028cd94cull);
            }
        }
        if (cb_470 != 0u) {
            uint64_t fn = m_ld64(m, cb_470 + 0x18u);
            if (fn != 0ull) {
                c->x[0] = (uint64_t)arg_va;
                gfx_call(c, fn, 0x028cd960ull);
            }
        }
        if (cb_478 != 0u) {
            uint64_t fn = m_ld64(m, cb_478 + 0x18u);
            if (fn != 0ull) {
                c->x[0] = (uint64_t)arg_va;
                gfx_call(c, fn, 0x028cd974ull);
            }
        }
        c->sp = saved_sp;
    }
}

// ============================================================================
// 4. 0x028f5c30: nn::vfx::Emitter 4x4 matrix transform + 4x4 inverse + draw loop
//    All 117 vector ops replaced with native float registers (0-ULP ARM64 exact).
// ============================================================================

static __attribute__((noinline)) void vfx_mat4_mul_mat4(const float A[4][4], const float B[4][4], float out[4][4]) {
#ifdef __WIIU__
    double a00, a01, a10, a11, a20, a21, a30, a31, s01, s23, t0, t1;
    __asm__ volatile(
        "psq_l     %[a00],  0(%[A]), 0, 0\n\t"
        "psq_l     %[a01],  8(%[A]), 0, 0\n\t"
        "psq_l     %[a10], 16(%[A]), 0, 0\n\t"
        "psq_l     %[a11], 24(%[A]), 0, 0\n\t"
        "psq_l     %[a20], 32(%[A]), 0, 0\n\t"
        "psq_l     %[a21], 40(%[A]), 0, 0\n\t"
        "psq_l     %[a30], 48(%[A]), 0, 0\n\t"
        "psq_l     %[a31], 56(%[A]), 0, 0\n\t"
        // Column 0
        "psq_l     %[s01],  0(%[B]), 0, 0\n\t"
        "psq_l     %[s23],  8(%[B]), 0, 0\n\t"
        "ps_muls0  %[t0],  %[a00], %[s01]\n\t"
        "ps_muls0  %[t1],  %[a01], %[s01]\n\t"
        "ps_madds1 %[t0],  %[a10], %[s01], %[t0]\n\t"
        "ps_madds1 %[t1],  %[a11], %[s01], %[t1]\n\t"
        "ps_madds0 %[t0],  %[a20], %[s23], %[t0]\n\t"
        "ps_madds0 %[t1],  %[a21], %[s23], %[t1]\n\t"
        "ps_madds1 %[t0],  %[a30], %[s23], %[t0]\n\t"
        "ps_madds1 %[t1],  %[a31], %[s23], %[t1]\n\t"
        "psq_st    %[t0],   0(%[O]), 0, 0\n\t"
        "psq_st    %[t1],   8(%[O]), 0, 0\n\t"
        // Column 1
        "psq_l     %[s01], 16(%[B]), 0, 0\n\t"
        "psq_l     %[s23], 24(%[B]), 0, 0\n\t"
        "ps_muls0  %[t0],  %[a00], %[s01]\n\t"
        "ps_muls0  %[t1],  %[a01], %[s01]\n\t"
        "ps_madds1 %[t0],  %[a10], %[s01], %[t0]\n\t"
        "ps_madds1 %[t1],  %[a11], %[s01], %[t1]\n\t"
        "ps_madds0 %[t0],  %[a20], %[s23], %[t0]\n\t"
        "ps_madds0 %[t1],  %[a21], %[s23], %[t1]\n\t"
        "ps_madds1 %[t0],  %[a30], %[s23], %[t0]\n\t"
        "ps_madds1 %[t1],  %[a31], %[s23], %[t1]\n\t"
        "psq_st    %[t0],  16(%[O]), 0, 0\n\t"
        "psq_st    %[t1],  24(%[O]), 0, 0\n\t"
        // Column 2
        "psq_l     %[s01], 32(%[B]), 0, 0\n\t"
        "psq_l     %[s23], 40(%[B]), 0, 0\n\t"
        "ps_muls0  %[t0],  %[a00], %[s01]\n\t"
        "ps_muls0  %[t1],  %[a01], %[s01]\n\t"
        "ps_madds1 %[t0],  %[a10], %[s01], %[t0]\n\t"
        "ps_madds1 %[t1],  %[a11], %[s01], %[t1]\n\t"
        "ps_madds0 %[t0],  %[a20], %[s23], %[t0]\n\t"
        "ps_madds0 %[t1],  %[a21], %[s23], %[t1]\n\t"
        "ps_madds1 %[t0],  %[a30], %[s23], %[t0]\n\t"
        "ps_madds1 %[t1],  %[a31], %[s23], %[t1]\n\t"
        "psq_st    %[t0],  32(%[O]), 0, 0\n\t"
        "psq_st    %[t1],  40(%[O]), 0, 0\n\t"
        // Column 3
        "psq_l     %[s01], 48(%[B]), 0, 0\n\t"
        "psq_l     %[s23], 56(%[B]), 0, 0\n\t"
        "ps_muls0  %[t0],  %[a00], %[s01]\n\t"
        "ps_muls0  %[t1],  %[a01], %[s01]\n\t"
        "ps_madds1 %[t0],  %[a10], %[s01], %[t0]\n\t"
        "ps_madds1 %[t1],  %[a11], %[s01], %[t1]\n\t"
        "ps_madds0 %[t0],  %[a20], %[s23], %[t0]\n\t"
        "ps_madds0 %[t1],  %[a21], %[s23], %[t1]\n\t"
        "ps_madds1 %[t0],  %[a30], %[s23], %[t0]\n\t"
        "ps_madds1 %[t1],  %[a31], %[s23], %[t1]\n\t"
        "psq_st    %[t0],  48(%[O]), 0, 0\n\t"
        "psq_st    %[t1],  56(%[O]), 0, 0"
        : [a00] "=&f"(a00), [a01] "=&f"(a01), [a10] "=&f"(a10), [a11] "=&f"(a11),
          [a20] "=&f"(a20), [a21] "=&f"(a21), [a30] "=&f"(a30), [a31] "=&f"(a31),
          [s01] "=&f"(s01), [s23] "=&f"(s23), [t0]  "=&f"(t0),  [t1]  "=&f"(t1),
          "=m"(*(float (*)[4][4])out)
        : [A] "b"(A), [B] "b"(B), [O] "b"(out),
          "m"(*(const float (*)[4][4])A), "m"(*(const float (*)[4][4])B));
#else
    for (int j = 0; j < 4; j++) {
        float b0 = B[j][0], b1 = B[j][1], b2 = B[j][2], b3 = B[j][3];
        for (int k = 0; k < 4; k++) {
            float acc = A[0][k] * b0;
            acc = fmaf(A[1][k], b1, acc);
            acc = fmaf(A[2][k], b2, acc);
            acc = fmaf(A[3][k], b3, acc);
            out[j][k] = acc;
        }
    }
#endif
}

#ifdef __WIIU__
// Unfused 2x2 sub-determinants (8 FPRs, GQR0 = 0, ZERO ps_msub/ps_madd for 0-ULP parity):
//   fac_out[0] = B2[0]*C2[1] - C2[0]*B2[1]
//   fac_out[1] = A2[0]*C2[1] - A2[1]*C2[0]
//   fac_out[2] = A2[0]*B2[1] - A2[1]*B2[0]
static inline void t14_ps_fac3(float (*fac_out)[4],
                               const float (*A2)[4], const float (*B2)[4], const float (*C2)[4]) {
    double ai, bi, ci, aj, bj, cj, t0, t1;
    __asm__ volatile(
        // Lanes 0..1
        "psq_l  %[ai],  0(%[A]), 0, 0\n\t"
        "psq_l  %[bi],  0(%[B]), 0, 0\n\t"
        "psq_l  %[ci],  0(%[C]), 0, 0\n\t"
        "psq_l  %[aj], 16(%[A]), 0, 0\n\t"
        "psq_l  %[bj], 16(%[B]), 0, 0\n\t"
        "psq_l  %[cj], 16(%[C]), 0, 0\n\t"
        "ps_mul %[t0], %[bi], %[cj]\n\t"
        "ps_mul %[t1], %[ci], %[bj]\n\t"
        "ps_sub %[t0], %[t0], %[t1]\n\t"
        "psq_st %[t0],  0(%[F]), 0, 0\n\t"
        "ps_mul %[t0], %[ai], %[cj]\n\t"
        "ps_mul %[t1], %[aj], %[ci]\n\t"
        "ps_sub %[t0], %[t0], %[t1]\n\t"
        "psq_st %[t0], 16(%[F]), 0, 0\n\t"
        "ps_mul %[t0], %[ai], %[bj]\n\t"
        "ps_mul %[t1], %[aj], %[bi]\n\t"
        "ps_sub %[t0], %[t0], %[t1]\n\t"
        "psq_st %[t0], 32(%[F]), 0, 0\n\t"
        // Lanes 2..3
        "psq_l  %[ai],  8(%[A]), 0, 0\n\t"
        "psq_l  %[bi],  8(%[B]), 0, 0\n\t"
        "psq_l  %[ci],  8(%[C]), 0, 0\n\t"
        "psq_l  %[aj], 24(%[A]), 0, 0\n\t"
        "psq_l  %[bj], 24(%[B]), 0, 0\n\t"
        "psq_l  %[cj], 24(%[C]), 0, 0\n\t"
        "ps_mul %[t0], %[bi], %[cj]\n\t"
        "ps_mul %[t1], %[ci], %[bj]\n\t"
        "ps_sub %[t0], %[t0], %[t1]\n\t"
        "psq_st %[t0],  8(%[F]), 0, 0\n\t"
        "ps_mul %[t0], %[ai], %[cj]\n\t"
        "ps_mul %[t1], %[aj], %[ci]\n\t"
        "ps_sub %[t0], %[t0], %[t1]\n\t"
        "psq_st %[t0], 24(%[F]), 0, 0\n\t"
        "ps_mul %[t0], %[ai], %[bj]\n\t"
        "ps_mul %[t1], %[aj], %[bi]\n\t"
        "ps_sub %[t0], %[t0], %[t1]\n\t"
        "psq_st %[t0], 40(%[F]), 0, 0"
        : [ai] "=&f"(ai), [bi] "=&f"(bi), [ci] "=&f"(ci),
          [aj] "=&f"(aj), [bj] "=&f"(bj), [cj] "=&f"(cj),
          [t0] "=&f"(t0), [t1] "=&f"(t1),
          "=m"(*(float (*)[3][4])fac_out)
        : [A] "b"(A2), [B] "b"(B2), [C] "b"(C2), [F] "b"(fac_out),
          "m"(*(const float (*)[2][4])A2), "m"(*(const float (*)[2][4])B2),
          "m"(*(const float (*)[2][4])C2));
}

// Fused cofactor pair (10 FPRs, GQR0 = 0; explicit ps_neg+ps_madd+ps_mul sign for exact -0.0 parity):
//   c_out[0] = fma(f3[2], C2[1], fma(-B2[1], f3[1], A2[1]*f3[0])) * (+1, -1, +1, -1)
//   c_out[1] = fma(f3[2], C2[0], fma(-B2[0], f3[1], A2[0]*f3[0])) * (-1, +1, -1, +1)
static inline void t14_ps_cofactor_pair(float (*c_out)[4],
                                        const float (*A2)[4], const float (*B2)[4],
                                        const float (*C2)[4], const float (*f3)[4]) {
    static const float __attribute__((aligned(16))) k_signs[4] = { 1.0f, -1.0f, -1.0f, 1.0f };
    double spn, snp, p0, p1, p2, a, b, c, t, nb;
    __asm__ volatile(
        "psq_l   %[spn],  0(%[S]), 0, 0\n\t"
        "psq_l   %[snp],  8(%[S]), 0, 0\n\t"
        // Lanes 0..1
        "psq_l   %[p0],   0(%[F]), 0, 0\n\t"
        "psq_l   %[p1],  16(%[F]), 0, 0\n\t"
        "psq_l   %[p2],  32(%[F]), 0, 0\n\t"
        "psq_l   %[a],   16(%[A]), 0, 0\n\t"
        "psq_l   %[b],   16(%[B]), 0, 0\n\t"
        "psq_l   %[c],   16(%[C]), 0, 0\n\t"
        "ps_mul  %[t],   %[a],  %[p0]\n\t"
        "ps_neg  %[nb],  %[b]\n\t"
        "ps_madd %[t],   %[nb], %[p1], %[t]\n\t"
        "ps_madd %[t],   %[p2], %[c],  %[t]\n\t"
        "ps_mul  %[t],   %[t],  %[spn]\n\t"
        "psq_st  %[t],    0(%[O]), 0, 0\n\t"
        "psq_l   %[a],    0(%[A]), 0, 0\n\t"
        "psq_l   %[b],    0(%[B]), 0, 0\n\t"
        "psq_l   %[c],    0(%[C]), 0, 0\n\t"
        "ps_mul  %[t],   %[a],  %[p0]\n\t"
        "ps_neg  %[nb],  %[b]\n\t"
        "ps_madd %[t],   %[nb], %[p1], %[t]\n\t"
        "ps_madd %[t],   %[p2], %[c],  %[t]\n\t"
        "ps_mul  %[t],   %[t],  %[snp]\n\t"
        "psq_st  %[t],   16(%[O]), 0, 0\n\t"
        // Lanes 2..3
        "psq_l   %[p0],   8(%[F]), 0, 0\n\t"
        "psq_l   %[p1],  24(%[F]), 0, 0\n\t"
        "psq_l   %[p2],  40(%[F]), 0, 0\n\t"
        "psq_l   %[a],   24(%[A]), 0, 0\n\t"
        "psq_l   %[b],   24(%[B]), 0, 0\n\t"
        "psq_l   %[c],   24(%[C]), 0, 0\n\t"
        "ps_mul  %[t],   %[a],  %[p0]\n\t"
        "ps_neg  %[nb],  %[b]\n\t"
        "ps_madd %[t],   %[nb], %[p1], %[t]\n\t"
        "ps_madd %[t],   %[p2], %[c],  %[t]\n\t"
        "ps_mul  %[t],   %[t],  %[spn]\n\t"
        "psq_st  %[t],    8(%[O]), 0, 0\n\t"
        "psq_l   %[a],    8(%[A]), 0, 0\n\t"
        "psq_l   %[b],    8(%[B]), 0, 0\n\t"
        "psq_l   %[c],    8(%[C]), 0, 0\n\t"
        "ps_mul  %[t],   %[a],  %[p0]\n\t"
        "ps_neg  %[nb],  %[b]\n\t"
        "ps_madd %[t],   %[nb], %[p1], %[t]\n\t"
        "ps_madd %[t],   %[p2], %[c],  %[t]\n\t"
        "ps_mul  %[t],   %[t],  %[snp]\n\t"
        "psq_st  %[t],   24(%[O]), 0, 0"
        : [spn] "=&f"(spn), [snp] "=&f"(snp),
          [p0] "=&f"(p0), [p1] "=&f"(p1), [p2] "=&f"(p2),
          [a] "=&f"(a), [b] "=&f"(b), [c] "=&f"(c), [t] "=&f"(t), [nb] "=&f"(nb),
          "=m"(*(float (*)[2][4])c_out)
        : [A] "b"(A2), [B] "b"(B2), [C] "b"(C2), [F] "b"(f3), [O] "b"(c_out), [S] "b"(k_signs),
          "m"(*(const float (*)[2][4])A2), "m"(*(const float (*)[2][4])B2),
          "m"(*(const float (*)[2][4])C2), "m"(*(const float (*)[3][4])f3), "m"(k_signs));
}
#endif

// Bit-exact NEON 4x4 Cramer's-rule matrix inverse matching 0x028f5ffc..0x028f624c
// Input M[col][row] (4 columns M0..M3); output inv[0..3] matching ubo+0x60..+0x90.
static __attribute__((noinline)) void vfx_mat44_invert_exact(const float M[4][4], float inv[4][4]) {
#ifdef __WIIU__
    float __attribute__((aligned(16))) r[4][4];
    float __attribute__((aligned(16))) A[4][4];
    float __attribute__((aligned(16))) B[4][4];
    float __attribute__((aligned(16))) C[4][4];
    for (int i = 0; i < 4; i++) {
        r[i][0] = M[0][i]; r[i][1] = M[1][i]; r[i][2] = M[2][i]; r[i][3] = M[3][i];
        A[i][0] = r[i][1]; A[i][1] = r[i][0]; A[i][2] = r[i][0]; A[i][3] = r[i][0];
        B[i][0] = r[i][2]; B[i][1] = r[i][2]; B[i][2] = r[i][1]; B[i][3] = r[i][1];
        C[i][0] = r[i][3]; C[i][1] = r[i][3]; C[i][2] = r[i][3]; C[i][3] = r[i][2];
    }

    float __attribute__((aligned(16))) fac[6][4];
    t14_ps_fac3(fac,     A + 2, B + 2, C + 2);
    t14_ps_fac3(fac + 3, A,     B,     C);

    float __attribute__((aligned(16))) c[4][4];
    t14_ps_cofactor_pair(c,     A,     B,     C,     fac);
    t14_ps_cofactor_pair(c + 2, A + 2, B + 2, C + 2, fac + 3);

    float __attribute__((aligned(16))) det_buf[4];
    {
        double r01, r23, c01, c23;
        __asm__ volatile(
            "psq_l      %[r01], 0(%[r]), 0, 0\n\t"
            "psq_l      %[r23], 8(%[r]), 0, 0\n\t"
            "psq_l      %[c01], 0(%[c]), 0, 0\n\t"
            "psq_l      %[c23], 8(%[c]), 0, 0\n\t"
            "ps_mul     %[r01], %[r01], %[c01]\n\t"
            "ps_mul     %[r23], %[r23], %[c23]\n\t"
            "ps_add     %[r01], %[r23], %[r01]\n\t"
            "ps_merge11 %[r23], %[r01], %[r01]\n\t"
            "ps_add     %[r01], %[r01], %[r23]\n\t"
            "psq_st     %[r01], 0(%[d]), 0, 0"
            : [r01] "=&f"(r01), [r23] "=&f"(r23), [c01] "=&f"(c01), [c23] "=&f"(c23),
              "=m"(det_buf)
            : [r] "b"(r[0]), [c] "b"(c[0]), [d] "b"(det_buf),
              "m"(r[0]), "m"(c[0]));
    }
    float det = det_buf[0];

    if (det == 0.0f) {
        memset(inv, 0, 16u * sizeof(float));
        return;
    }

    // Exact ARM64 frecpe + 2x frecps (NEVER ps_res!)
    float rc      = arm_frecpe_f32(det);
    rc            = rc * arm_frecps_f32(rc, det);
    float inv_det = rc * arm_frecps_f32(rc, det);

    {
        double v0, v1, v2, v3, v4, v5, v6, v7;
        __asm__ volatile(
            "psq_l    %[v0],  0(%[c]), 0, 0\n\t"
            "psq_l    %[v1],  8(%[c]), 0, 0\n\t"
            "psq_l    %[v2], 16(%[c]), 0, 0\n\t"
            "psq_l    %[v3], 24(%[c]), 0, 0\n\t"
            "psq_l    %[v4], 32(%[c]), 0, 0\n\t"
            "psq_l    %[v5], 40(%[c]), 0, 0\n\t"
            "psq_l    %[v6], 48(%[c]), 0, 0\n\t"
            "psq_l    %[v7], 56(%[c]), 0, 0\n\t"
            "ps_muls0 %[v0], %[v0], %[id]\n\t"
            "ps_muls0 %[v1], %[v1], %[id]\n\t"
            "ps_muls0 %[v2], %[v2], %[id]\n\t"
            "ps_muls0 %[v3], %[v3], %[id]\n\t"
            "ps_muls0 %[v4], %[v4], %[id]\n\t"
            "ps_muls0 %[v5], %[v5], %[id]\n\t"
            "ps_muls0 %[v6], %[v6], %[id]\n\t"
            "ps_muls0 %[v7], %[v7], %[id]\n\t"
            "psq_st   %[v0],  0(%[o]), 0, 0\n\t"
            "psq_st   %[v1],  8(%[o]), 0, 0\n\t"
            "psq_st   %[v2], 16(%[o]), 0, 0\n\t"
            "psq_st   %[v3], 24(%[o]), 0, 0\n\t"
            "psq_st   %[v4], 32(%[o]), 0, 0\n\t"
            "psq_st   %[v5], 40(%[o]), 0, 0\n\t"
            "psq_st   %[v6], 48(%[o]), 0, 0\n\t"
            "psq_st   %[v7], 56(%[o]), 0, 0"
            : [v0] "=&f"(v0), [v1] "=&f"(v1), [v2] "=&f"(v2), [v3] "=&f"(v3),
              [v4] "=&f"(v4), [v5] "=&f"(v5), [v6] "=&f"(v6), [v7] "=&f"(v7),
              "=m"(*(float (*)[4][4])inv)
            : [c] "b"(c), [o] "b"(inv), [id] "f"(inv_det), "m"(c));
    }
#else
    float r[4][4];
    for (int i = 0; i < 4; i++) {
        r[i][0] = M[0][i];
        r[i][1] = M[1][i];
        r[i][2] = M[2][i];
        r[i][3] = M[3][i];
    }

    float A[4][4], B[4][4], C[4][4];
    for (int i = 0; i < 4; i++) {
        A[i][0] = r[i][1]; A[i][1] = r[i][0]; A[i][2] = r[i][0]; A[i][3] = r[i][0];
        B[i][0] = r[i][2]; B[i][1] = r[i][2]; B[i][2] = r[i][1]; B[i][3] = r[i][1];
        C[i][0] = r[i][3]; C[i][1] = r[i][3]; C[i][2] = r[i][3]; C[i][3] = r[i][2];
    }

    float fac0[4], fac1[4], fac2[4], fac3[4], fac4[4], fac5[4];
    for (int k = 0; k < 4; k++) {
        fac0[k] = (B[2][k] * C[3][k]) - (C[2][k] * B[3][k]);
        fac1[k] = (A[2][k] * C[3][k]) - (A[3][k] * C[2][k]);
        fac2[k] = (A[2][k] * B[3][k]) - (A[3][k] * B[2][k]);
        fac3[k] = (B[0][k] * C[1][k]) - (C[0][k] * B[1][k]);
        fac4[k] = (A[0][k] * C[1][k]) - (C[0][k] * A[1][k]);
        fac5[k] = (A[0][k] * B[1][k]) - (A[1][k] * B[0][k]);
    }

    float c0[4], c1[4], c2[4], c3[4];
    for (int k = 0; k < 4; k++) {
        float t0 = fmaf(-B[1][k], fac1[k], A[1][k] * fac0[k]);
        float v0 = fmaf(fac2[k], C[1][k], t0);
        c0[k]    = (k & 1) ? exact_fmul_neg1_f32(v0) : v0;

        float t1 = fmaf(-B[0][k], fac1[k], A[0][k] * fac0[k]);
        float v1 = fmaf(fac2[k], C[0][k], t1);
        c1[k]    = (k & 1) ? v1 : exact_fmul_neg1_f32(v1);

        float t2 = fmaf(-B[3][k], fac4[k], A[3][k] * fac3[k]);
        float v2 = fmaf(fac5[k], C[3][k], t2);
        c2[k]    = (k & 1) ? exact_fmul_neg1_f32(v2) : v2;

        float t3 = fmaf(-B[2][k], fac4[k], A[2][k] * fac3[k]);
        float v3 = fmaf(fac5[k], C[2][k], t3);
        c3[k]    = (k & 1) ? v3 : exact_fmul_neg1_f32(v3);
    }

    float p0  = r[0][0] * c0[0];
    float p1  = r[0][1] * c0[1];
    float p2  = r[0][2] * c0[2];
    float p3  = r[0][3] * c0[3];
    float det = (p2 + p0) + (p3 + p1);

    if (det == 0.0f) {
        memset(inv, 0, 16u * sizeof(float));
        return;
    }

    float rc      = arm_frecpe_f32(det);
    rc            = rc * arm_frecps_f32(rc, det);
    float inv_det = rc * arm_frecps_f32(rc, det);

    for (int k = 0; k < 4; k++) {
        inv[0][k] = inv_det * c0[k];
        inv[1][k] = inv_det * c1[k];
        inv[2][k] = c2[k] * inv_det;
        inv[3][k] = c3[k] * inv_det;
    }
#endif
}

ACNH_HOT void hle_game_028f5c30(Cpu *c) {
    uint8_t *m          = c->mem;
    uint32_t cmd_buf    = (uint32_t)c->x[0]; // x22
    uint32_t em         = (uint32_t)c->x[1]; // x19
    uint32_t shader_idx = (uint32_t)c->x[2];
    uint32_t arg3       = (uint32_t)c->x[3]; // x21
    uint32_t draw_param = (uint32_t)c->x[4]; // x20

    if (shader_idx == 3u) {
        // 0x028de0c0 is a 1-instruction `ret` no-op
        c->x[0] = 0ull;
        return;
    }

    uint32_t res_p  = m_ldp32(m, em + 0x240u);
    uint32_t shader = m_ldp32(m, res_p + (shader_idx << 3) + 0x350u); // x23
    if (shader == 0u) {
        c->x[0] = 0ull;
        return;
    }

    uint32_t res_348 = m_ldp32(m, res_p + 0x348u); // x25

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x180ull);
    c->sp = (uint64_t)sp_va;

    c->x[0] = (uint64_t)cmd_buf;
    c->x[1] = (uint64_t)m_ldp32(m, shader + 8u);
    c->x[2] = 0x3full;
    GFX_CALL_HLE(c, hle_game_028fa680, 0x028fa680ull, 0x028f5c90ull);

    uint32_t w_5c = m_ldraw32(m, res_348 + 0x30u);
    uint32_t w_58 = m_ldraw32(m, res_348 + 0x34u);
    uint32_t w_54 = m_ldraw32(m, res_348 + 0x38u);
    uint32_t w_50 = m_ldraw32(m, m_ldp32(m, em + 0x4a8u));
    int32_t  i_2c = (int32_t)m_ld32(m, res_348 + 0x2cu);
    uint32_t w_4c = m_ldraw32(m, res_348 + 0x10u);
    uint32_t w_48 = m_ldraw32(m, res_348 + 0x14u);
    uint32_t w_26 = m_ldraw32(m, res_348 + 0x18u);
    float    f_3c = m_ldf32(m, res_348 + 0x3cu);

    static const float __attribute__((aligned(16))) kIdent[4][4] = {
        { 1.0f, 0.0f, 0.0f, 0.0f },
        { 0.0f, 1.0f, 0.0f, 0.0f },
        { 0.0f, 0.0f, 1.0f, 0.0f },
        { 0.0f, 0.0f, 0.0f, 1.0f },
    };

    float __attribute__((aligned(16))) M[4][4];

    if (f_3c == 0.0f) {
        // Branch A: Emitter-space transform (0x028f5cd0..0x028f5e18)
        m_straw32(m, sp_va + 0xa0u, m_ldraw32(m, res_348 + 0x40u));
        m_straw32(m, sp_va + 0xa4u, m_ldraw32(m, res_348 + 0x44u));
        m_straw32(m, sp_va + 0xa8u, m_ldraw32(m, res_348 + 0x48u));
        m_st32(m, sp_va + 0xacu, 0u);

        c->x[0] = (uint64_t)(sp_va + 0xb0u);
        c->x[1] = (uint64_t)(sp_va + 0xa0u);
        gfx_call(c, 0x028e20d0ull, 0x028f5cfcull);

        float __attribute__((aligned(16))) R[4][4];
        float __attribute__((aligned(16))) T[4][4];
        m_ld_f4(m, sp_va + 0xb0u, R[0]);
        m_ld_f4(m, sp_va + 0xc0u, R[1]);
        m_ld_f4(m, sp_va + 0xd0u, R[2]);
        m_ld_f4(m, sp_va + 0xe0u, R[3]);

        vfx_mat4_mul_mat4(kIdent, R, T);

        float pos[4] = {
            m_ldf32(m, res_348 + 0x20u),
            m_ldf32(m, res_348 + 0x24u),
            m_ldf32(m, res_348 + 0x28u),
            0.0f
        };
        for (int k = 0; k < 4; k++) {
            T[0][k] = T[0][k] + 0.0f;
            T[1][k] = T[1][k] + 0.0f;
            T[2][k] = T[2][k] + 0.0f;
            T[3][k] = pos[k] + T[3][k];
        }

        float __attribute__((aligned(16))) E[4][4];
        E[0][0] = m_ldf32(m, em + 0x3d0u); E[0][1] = m_ldf32(m, em + 0x3d4u); E[0][2] = m_ldf32(m, em + 0x3d8u); E[0][3] = 0.0f;
        E[1][0] = m_ldf32(m, em + 0x3e0u); E[1][1] = m_ldf32(m, em + 0x3e4u); E[1][2] = m_ldf32(m, em + 0x3e8u); E[1][3] = 0.0f;
        E[2][0] = m_ldf32(m, em + 0x3f0u); E[2][1] = m_ldf32(m, em + 0x3f4u); E[2][2] = m_ldf32(m, em + 0x3f8u); E[2][3] = 0.0f;
        E[3][0] = m_ldf32(m, em + 0x400u); E[3][1] = m_ldf32(m, em + 0x404u); E[3][2] = m_ldf32(m, em + 0x408u); E[3][3] = 1.0f;

        vfx_mat4_mul_mat4(E, T, M);
    } else {
        // Branch B: Camera-space transform (0x028f5e3c..0x028f5fe0)
        uint32_t cam = m_ldp32(m, draw_param + 8u); // x24

        float cam_pos_w1[4] = {
            m_ldf32(m, cam + 0x1d0u) + 0.0f,
            m_ldf32(m, cam + 0x1d4u) + 0.0f,
            m_ldf32(m, cam + 0x1d8u) + 0.0f,
            1.0f
        };

        m_straw32(m, sp_va + 0xa0u, m_ldraw32(m, res_348 + 0x40u));
        m_straw32(m, sp_va + 0xa4u, m_ldraw32(m, res_348 + 0x44u));
        m_straw32(m, sp_va + 0xa8u, m_ldraw32(m, res_348 + 0x48u));
        m_st32(m, sp_va + 0xacu, 0u);

        c->x[0] = (uint64_t)(sp_va + 0xb0u);
        c->x[1] = (uint64_t)(sp_va + 0xa0u);
        gfx_call(c, 0x028e20d0ull, 0x028f5e9cull);

        float __attribute__((aligned(16))) R[4][4];
        float __attribute__((aligned(16))) T[4][4];
        m_ld_f4(m, sp_va + 0xb0u, R[0]);
        m_ld_f4(m, sp_va + 0xc0u, R[1]);
        m_ld_f4(m, sp_va + 0xd0u, R[2]);
        m_ld_f4(m, sp_va + 0xe0u, R[3]);

        vfx_mat4_mul_mat4(kIdent, R, T);

        float px = m_ldf32(m, res_348 + 0x20u);
        float py = m_ldf32(m, res_348 + 0x24u);
        float pz = m_ldf32(m, res_348 + 0x28u);

        float v20[4];
        v20[0] = ((px * m_ldf32(m, cam + 0x180u)) + (py * m_ldf32(m, cam + 0x184u))) + (pz * m_ldf32(m, cam + 0x188u));
        v20[1] = ((px * m_ldf32(m, cam + 0x190u)) + (py * m_ldf32(m, cam + 0x194u))) + (pz * m_ldf32(m, cam + 0x198u));
        v20[2] = ((px * m_ldf32(m, cam + 0x1a0u)) + (py * m_ldf32(m, cam + 0x1a4u))) + (pz * m_ldf32(m, cam + 0x1a8u));
        v20[3] = 0.0f;

        for (int k = 0; k < 4; k++) {
            T[0][k] = T[0][k] + 0.0f;
            T[1][k] = T[1][k] + 0.0f;
            T[2][k] = T[2][k] + 0.0f;
            T[3][k] = T[3][k] + v20[k];
        }

        float __attribute__((aligned(16))) C[4][4] = {
            { 1.0f, 0.0f, 0.0f, 0.0f },
            { 0.0f, 1.0f, 0.0f, 0.0f },
            { 0.0f, 0.0f, 1.0f, 0.0f },
            { cam_pos_w1[0], cam_pos_w1[1], cam_pos_w1[2], cam_pos_w1[3] },
        };

        vfx_mat4_mul_mat4(C, T, M);
    }

    int32_t count = arm_fcvtzs_f32(m_ldf32(m, res_348 + 0xcu) + 1.0f);
    if (count < 1) {
        c->sp   = saved_sp;
        c->x[0] = 1ull;
        return;
    }

    float __attribute__((aligned(16))) inv[4][4];
    vfx_mat44_invert_exact(M, inv);

    // Pre-pack loop-invariant M[0..3] + inv[0..3] (128 bytes) into LE guest layout ONCE
    uint8_t le_mats[128];
    for (int col = 0; col < 4; col++) {
        for (int k = 0; k < 4; k++) {
            le_stf32(le_mats + (col * 16 + k * 4),        M[col][k]);
            le_stf32(le_mats + (64 + col * 16 + k * 4), inv[col][k]);
        }
    }

    float s8_f = (float)i_2c;
    float s9   = 0.0f;
    float s10  = 0.0f;
    float s11  = 0.0f;

    for (int32_t iter = 0; iter < count; iter++) {
        m_st64(m, sp_va + 0xb0u, 0ull);
        m_st64(m, sp_va + 0xb8u, 0ull);

        c->x[0] = (uint64_t)m_ldp32(m, draw_param + 0x28u);
        c->x[1] = (uint64_t)(sp_va + 0xb0u);
        c->x[2] = 0xc0ull;
        gfx_call(c, 0x028f9170ull, 0x028f6264ull);

        uint32_t ubo = (uint32_t)c->x[0];
        if (ubo == 0u) break;

        m_stf32(m,   ubo + 0x00u, s9);
        m_stf32(m,   ubo + 0x04u, s10);
        m_stf32(m,   ubo + 0x08u, s11);
        m_straw32(m, ubo + 0x0cu, m_ldraw32(m, res_348 + 0x3cu));
        m_straw32(m, ubo + 0x10u, w_5c);
        m_straw32(m, ubo + 0x14u, w_58);
        m_straw32(m, ubo + 0x18u, w_54);
        m_st32(m,    ubo + 0x1cu, 0u);
        memcpy(m + ubo + 0x20u, le_mats, 128u);
        m_stf32(m,   ubo + 0xa0u, s8_f);
        m_straw32(m, ubo + 0xa4u, w_50);
        m_st64(m,    ubo + 0xa8u, 0ull);
        m_straw32(m, ubo + 0xb0u, w_4c);
        m_straw32(m, ubo + 0xb4u, w_48);
        m_straw32(m, ubo + 0xb8u, w_26);
        m_st32(m,    ubo + 0xbcu, 0u);

        int32_t slot_vs = (int32_t)(int8_t)m_ld8(m, shader + 0x42u);
        int32_t slot_fs = (int32_t)(int8_t)m_ld8(m, shader + 0x7fu);

        if (slot_vs != -1) {
            c->x[0] = (uint64_t)cmd_buf;
            c->x[1] = (uint64_t)(uint32_t)slot_vs;
            c->x[2] = 0ull;
            c->x[3] = (uint64_t)(sp_va + 0xb0u);
            c->x[4] = 0xc0ull;
            gfx_call(c, 0x028fb070ull, 0x028f631cull);
        }
        if (slot_fs != -1) {
            c->x[0] = (uint64_t)cmd_buf;
            c->x[1] = (uint64_t)(uint32_t)slot_fs;
            c->x[2] = 4ull;
            c->x[3] = (uint64_t)(sp_va + 0xb0u);
            c->x[4] = 0xc0ull;
            gfx_call(c, 0x028fb070ull, 0x028f633cull);
        }

        c->x[0] = (uint64_t)m_ldp32(m, em + 0x98u);
        c->x[1] = (uint64_t)cmd_buf;
        c->x[2] = (uint64_t)em;
        c->x[3] = (uint64_t)shader;
        c->x[4] = (uint64_t)arg3;
        c->x[5] = (uint64_t)draw_param;
        gfx_call(c, 0x028d1530ull, 0x028f6358ull);

        s9  = s9  + m_ldf32(m, res_348 + 0u);
        s10 = s10 + m_ldf32(m, res_348 + 4u);
        s11 = s11 + m_ldf32(m, res_348 + 8u);
    }

    c->sp   = saved_sp;
    c->x[0] = 1ull;
}

// ============================================================================
// 5. 0x02adba50: gsys bone/model callback dispatch (43L)
//    Direct C call to Wave 18 hle_game_02adc4e0 + 1 virtual callback dispatch.
// ============================================================================

ACNH_HOT void hle_game_02adba50(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x22 = (uint32_t)c->x[1];
    uint32_t w20 = (uint32_t)c->x[2];
    uint32_t w19 = (uint32_t)c->x[3];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sp_va;

    c->x[0] = (uint64_t)x22;
    c->x[1] = (uint64_t)x21;
    GFX_CALL_HLE(c, hle_game_02adc4e0, 0x02adc4e0ull, 0x02adba80ull);

    if (((uint32_t)c->x[0] & 1u) != 0u) {
        uint32_t pass  = m_ld8(m, x22 + 0x21u);
        uint32_t word  = m_ld32(m, x21 + 0x230u + ((pass >> 1) & 0x7cu));
        uint32_t lod   = (word >> ((pass & 7u) << 1)) & 3u;
        uint32_t idx   = (pass << 2) | lod;
        uint32_t elem  = m_ldp32(m, x21 + 0x20u) + idx * 0x38u + 0x18u;

        m_st64(m, sp_va + 0x00u, (uint64_t)x22);
        m_st64(m, sp_va + 0x08u, (uint64_t)x21);
        m_st64(m, sp_va + 0x10u, (uint64_t)elem);
        m_st32(m, sp_va + 0x18u, w20);
        m_st32(m, sp_va + 0x1cu, w19);

        uint32_t cb_obj = m_ldp32(m, x21 + 0x278u) + 8u;
        uint32_t vtbl   = m_ldp32(m, cb_obj);
        uint64_t fn     = m_ld64(m, vtbl);

        c->x[0] = (uint64_t)cb_obj;
        c->x[1] = (uint64_t)sp_va;
#ifndef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect(fn == 0x01667700ull && hle_game_01667700 != NULL, 1)) {
            GFX_CALL_HLE(c, hle_game_01667700, 0x01667700ull, 0x02adbad8ull);
        } else if (fn == 0x01760550ull) {
            GFX_CALL_HLE(c, hle_game_01760550, 0x01760550ull, 0x02adbad8ull);
        } else {
            gfx_call(c, fn, 0x02adbad8ull);
        }
#else
        gfx_call(c, fn, 0x02adbad8ull);
#endif
    }

    c->sp = saved_sp;
}

// ============================================================================
// Registration table
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t14_gfx_table[] = {
    { 0x029598d0u, hle_game_029598d0, "game_029598d0_resdic_skel_anim_bind" },
    { 0x02959cc0u, hle_game_02959cc0, "game_02959cc0_resdic_skel_retarget_bind" },
    { 0x028d7a50u, hle_game_028d7a50, "game_028d7a50_vfx_emitter_matrix_calc" },
    { 0x028f5c30u, hle_game_028f5c30, "game_028f5c30_vfx_emitter_mat44_inv_draw" },
    { 0x02adba50u, hle_game_02adba50, "game_02adba50_gsys_model_callback_dispatch" },
};

const uint32_t g_game_hot_hle_t14_gfx_count = (uint32_t)(
    sizeof(g_game_hot_hle_t14_gfx_table) / sizeof(g_game_hot_hle_t14_gfx_table[0]));

const GameHotHleEntry *game_hot_hle_t14_gfx_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = g_game_hot_hle_t14_gfx_count;
    }
    return g_game_hot_hle_t14_gfx_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t14_gfx_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t14_gfx_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t14_gfx_table[i].guest_pc,
                     g_game_hot_hle_t14_gfx_table[i].fn,
                     g_game_hot_hle_t14_gfx_table[i].name);
    }
}
#endif
