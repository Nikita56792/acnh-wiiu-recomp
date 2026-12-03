// Native C HLE implementations of Tier-23 ACNH v1.0.0 gsys::Model & ModelScene
// Hotspots (strictly complementary to loader.c and t1..t22 — ZERO duplicate
// symbols and ZERO duplicate guest PCs across all runtime/):
//
//   1. 0x02ab78e0: gsys::Model::calcMtxUnitOnly (43 insns; direct-calls hle_game_02ab7990)
//   2. 0x02ab7990: gsys::Model::calcMtxUnit_ (175 insns; inner loop body of 02ab78e0 & 02ab7c60)
//   3. 0x02ab7c60: gsys::Model::calcMtx (201 insns; direct-calls hle_game_02abd050 & hle_game_02ab7990)
//   4. 0x02b4e5c0: ModelScene::invokeCalcFrame_ Stage-0 prep (248 insns;
//                  inlines 0x02a20f60 & 0x02b3c880, fast-paths profiler 0x02b44a80/0x02b44b00)
//   5. 0x02af2670: gsys::ModelScene::drawModelMaterialPrep (224 insns; inlines 0x02b009d0)
//   6. 0x02aef0e0: gsys::ModelScene::calcVisibilityAndPrep (496 insns;
//                  inlines 0x02af9a70, 0x02a25050, 0x02a25090, 0x02ade850, 0x02b1b130,
//                  0x02b1ac00, 0x02b27be0; direct-calls hle_game_02ab8640)
//   7. 0x02af1670: gsys::ModelScene::drawViewPasses (712 insns;
//                  inlines 0x02b08c60, 0x02b1d4b0, 0x02b26e90, 0x02adcf00;
//                  direct-calls hle_game_02adea80, hle_game_02b52cd0)
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso.
// ZERO lwarx/stwcx. or 64-bit atomics or __thread TLS emitted in this TU.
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
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "rt.h"
extern void hle_game_02ab8640(Cpu *c);
extern void hle_game_02abd050(Cpu *c);
extern void hle_game_02adea80(Cpu *c);
extern void hle_game_02b52cd0(Cpu *c);
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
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
    memcpy(&u, &f, sizeof u);
    return u;
}

ACNH_ALWAYS_INLINE float u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

ACNH_ALWAYS_INLINE float v_get_f32(const Cpu *c, uint32_t reg) {
    return u32_to_f32(le_ld32(c->v[reg].b));
}

ACNH_ALWAYS_INLINE void v_set_f32_zero_hi(Cpu *c, uint32_t reg, float f) {
    uint8_t *dst = c->v[reg].b;
    le_st32(dst, f32_to_u32(f));
    *(acnh_u32u *)(dst + 4) = 0u;
    *(acnh_u64u *)(dst + 8) = 0ull;
}

static __attribute__((noinline)) void t23_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

ACNH_HOT void hle_game_02ab7990(Cpu *c);

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t23_call_02ab7990(Cpu *c, uint64_t ret_lr) {
    (void)ret_lr;
    hle_game_02ab7990(c);
}
ACNH_ALWAYS_INLINE void t23_call_02ab8640(Cpu *c, uint64_t ret_lr) {
    (void)ret_lr;
    hle_game_02ab8640(c);
}
ACNH_ALWAYS_INLINE void t23_call_02abd050(Cpu *c, uint64_t ret_lr) {
    (void)ret_lr;
    hle_game_02abd050(c);
}
ACNH_ALWAYS_INLINE void t23_call_02adea80(Cpu *c, uint64_t ret_lr) {
    (void)ret_lr;
    hle_game_02adea80(c);
}
ACNH_ALWAYS_INLINE void t23_call_02b52cd0(Cpu *c, uint64_t ret_lr) {
    (void)ret_lr;
    hle_game_02b52cd0(c);
}
#else
ACNH_ALWAYS_INLINE void t23_call_02ab7990(Cpu *c, uint64_t ret_lr) {
    t23_call(c, 0x02ab7990ull, ret_lr);
}
ACNH_ALWAYS_INLINE void t23_call_02ab8640(Cpu *c, uint64_t ret_lr) {
    t23_call(c, 0x02ab8640ull, ret_lr);
}
ACNH_ALWAYS_INLINE void t23_call_02abd050(Cpu *c, uint64_t ret_lr) {
    t23_call(c, 0x02abd050ull, ret_lr);
}
ACNH_ALWAYS_INLINE void t23_call_02adea80(Cpu *c, uint64_t ret_lr) {
    t23_call(c, 0x02adea80ull, ret_lr);
}
ACNH_ALWAYS_INLINE void t23_call_02b52cd0(Cpu *c, uint64_t ret_lr) {
    t23_call(c, 0x02b52cd0ull, ret_lr);
}
#endif

// ============================================================================
// Inlined tiny pure-leaf gsys helpers (unpatched in Unicorn differential tests)
// ============================================================================

// 0x02a20f60 (9 insns, 0 BLs)
ACNH_ALWAYS_INLINE void t23_inline_02a20f60(uint8_t *m, uint32_t obj) {
    uint8_t b10 = m_ld8(m, obj + 0x10u);
    m_st8(m, obj + 0x12u, 0u);
    if (b10 == 0u && m_ld8(m, obj + 0x11u) == 0u) {
        if (m_ld64(m, obj + 0x648u) != 0ull) {
            m_st64(m, obj + 0x648u, 0ull);
        }
    }
}

// 0x02a25050 (15 insns, 0 BLs)
ACNH_ALWAYS_INLINE uint64_t t23_inline_02a25050(const uint8_t *m, uint32_t cam) {
    uint16_t h = m_ld16(m, cam + 0x8au);
    if ((h & 2u) != 0u && (h & 0x21u) != 0u) {
        uint64_t p = m_ld64(m, cam + 0x1f8u);
        if (p != 0ull) {
            return p + 8ull;
        }
    }
    uint64_t f78 = m_ld64(m, cam + 0x78u);
    return (f78 != 0ull) ? f78 : m_ld64(m, 0x0431a0c0u);
}

// 0x02a25090 (15 insns, 0 BLs)
ACNH_ALWAYS_INLINE uint64_t t23_inline_02a25090(const uint8_t *m, uint32_t cam) {
    uint16_t h = m_ld16(m, cam + 0x8au);
    if ((h & 2u) != 0u && (h & 0x21u) != 0u) {
        uint64_t p = m_ld64(m, cam + 0x1f8u);
        if (p != 0ull) {
            return m_ld64(m, (uint32_t)p + 0x100u);
        }
    }
    uint64_t f80 = m_ld64(m, cam + 0x80u);
    return (f80 != 0ull) ? f80 : m_ld64(m, 0x0431a0c8u);
}

// 0x02af9a70 (8 insns, 0 BLs)
ACNH_ALWAYS_INLINE void t23_inline_02af9a70(uint8_t *m, uint32_t obj, uint32_t flag) {
    uint32_t v = m_ld32(m, obj + 0xf4u);
    v = ((flag & 1u) != 0u) ? (v | 2u) : (v & ~2u);
    m_st16(m, obj + 0x144u, 0u);
    m_st32(m, obj + 0xf4u, v);
}

// 0x02b1b130 (9 insns, 0 BLs)
ACNH_ALWAYS_INLINE uint32_t t23_inline_02b1b130(const uint8_t *m, uint32_t obj) {
    if (m_ld64(m, obj + 0x418u) == 0ull) {
        return 0u;
    }
    return (m_ld8(m, m_ldp32(m, obj + 8u) + 0x530u) != 0u) ? 1u : 0u;
}

// 0x02b1d4b0 (9 insns, 0 BLs)
ACNH_ALWAYS_INLINE uint32_t t23_inline_02b1d4b0(const uint8_t *m, uint32_t obj) {
    if (m_ld64(m, obj + 0x440u) == 0ull) {
        return 0u;
    }
    return (m_ld8(m, m_ldp32(m, obj + 8u) + 0x5d0u) != 0u) ? 1u : 0u;
}

// 0x02b26e90 (14 insns, 0 BLs)
ACNH_ALWAYS_INLINE uint32_t t23_inline_02b26e90(const uint8_t *m, uint32_t obj) {
    uint32_t p8 = m_ldp32(m, obj + 8u);
    if (m_ld8(m, p8 + 0xa10u) == 0u) {
        return 0u;
    }
    if (m_ld8(m, p8 + 0x4d0u) == 0u) {
        return 0u;
    }
    return (m_ld8(m, p8 + 0x1660u) == 0u) ? 1u : 0u;
}

// 0x02b009d0 (25 insns, 0 BLs)
ACNH_ALWAYS_INLINE uint64_t t23_inline_02b009d0(const uint8_t *m, uint32_t obj, uint32_t vid) {
    uint32_t p248 = m_ldp32(m, obj + 0x248u);
    uint32_t arr  = m_ldp32(m, p248 + 0x10u);
    uint32_t cap  = m_ld32(m, p248 + 8u);
    uint32_t ent  = (cap > vid)
        ? (uint32_t)((int64_t)arr + (int64_t)(int32_t)vid * 0x2558LL)
        : arr;
    if ((m_ld8(m, obj + 0x14c0u) & 8u) == 0u) {
        return (uint64_t)(ent + 0x860u);
    }
    uint32_t flg = m_ld32(m, ent + 8u);
    if ((flg & 0x800u) != 0u) {
        return (uint64_t)(ent + 0x1160u);
    }
    if ((flg & 1u) != 0u) {
        return (uint64_t)(ent + 0x940u);
    }
    return (uint64_t)(ent + (((flg & 0x1000u) != 0u) ? 0x1080u : 0x860u));
}

// 0x02b1ac00 (35 insns, 0 BLs)
ACNH_ALWAYS_INLINE void t23_inline_02b1ac00(uint8_t *m, uint32_t obj, uint32_t flag) {
    uint8_t b = m_ld8(m, obj + 0x324u);
    b = ((flag & 1u) != 0u) ? (uint8_t)(b | 2u) : (uint8_t)(b & ~2u);
    m_st8(m, obj + 0x324u, b);
    if ((b & 7u) != 7u) {
        return;
    }
    uint32_t frame = m_ld32(m, m_ldp32(m, m_ldp32(m, 0x04319b70u)) + 0xcu);
    m_st32(m, obj + 0x320u, frame);
    uint32_t v314 = m_ld32(m, obj + 0x314u);
    uint32_t v310 = m_ld32(m, obj + 0x310u);
    if (v314 < v310) {
        m_st32(m, obj + 0x314u, v310);
    }
    uint32_t cnt = m_ld32(m, obj + 0x248u);
    if (cnt != 0u) {
        uint32_t p    = m_ldp32(m, obj + 0x250u) + 0x80u;
        uint32_t best = m_ld32(m, obj + 0x318u);
        for (uint32_t i = 0u; i < cnt; i++, p += 0x88u) {
            uint32_t cur = m_ld32(m, p);
            if (best < cur) {
                best = cur;
                m_st32(m, obj + 0x318u, best);
            }
        }
    }
    m_st32(m, obj + 0x310u, 0u);
}

// 0x02b27be0 (18 insns, 0 BLs)
ACNH_ALWAYS_INLINE void t23_inline_02b27be0(uint8_t *m, uint32_t obj) {
    memset(m + obj + 0xcu, 0, 0x44u);
}

// 0x02adcf00 (21 insns, 0 BLs)
ACNH_ALWAYS_INLINE void t23_inline_02adcf00(uint8_t *m, uint32_t dst, uint64_t str_ptr,
                                            uint64_t x2_res, uint32_t mask_val,
                                            uint32_t w4, uint32_t w5, uint32_t w6,
                                            uint32_t w7, uint32_t sp0_w8) {
    m_st64(m, dst + 0x00u, m_ld64(m, 0x042d0668u) + 0x10ull);
    m_st64(m, dst + 0x08u, str_ptr);
    m_st64(m, dst + 0x10u, x2_res);
    m_st32(m, dst + 0x18u, mask_val);
    m_st32(m, dst + 0x1cu, w4);
    m_st32(m, dst + 0x20u, w5);
    m_st32(m, dst + 0x24u, w6);
    m_st32(m, dst + 0x28u, w7);
    m_st32(m, dst + 0x2cu, sp0_w8);
    m_st64(m, dst + 0x30u, 0x000000010000000full);
    m_st64(m, dst + 0x38u, 0xffffffff00000000ull);
    m_st64(m, dst + 0x40u, 0x00000000ffffffffull);
    m_st64(m, dst + 0x48u, m_ld64(m, 0x0431a9e0u) + 0x10ull);
}

// Fast-path profiler begin (0x02b44a80) / end (0x02b44b00):
// When [prof+0x94] == 0 || [prof+0x90] == 0 (retail default), both are no-ops.
ACNH_ALWAYS_INLINE void t23_prof_begin(Cpu *c, uint32_t prof, uint32_t sp32,
                                       uint64_t str_vt, uint64_t str_ptr,
                                       uint64_t ret_lr) {
    uint8_t *m = c->mem;
    m_st64(m, sp32, str_vt);
    m_st64(m, sp32 + 8u, str_ptr);
    if (m_ld8(m, prof + 0x94u) != 0u && m_ld32(m, prof + 0x90u) != 0u) {
        c->x[0] = (uint64_t)prof;
        c->x[1] = (uint64_t)sp32;
        c->x[2] = 3ull;
        t23_call(c, 0x02b44a80ull, ret_lr);
    }
}

ACNH_ALWAYS_INLINE void t23_prof_end(Cpu *c, uint32_t prof, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    if (m_ld8(m, prof + 0x94u) != 0u && m_ld32(m, prof + 0x90u) != 0u) {
        c->x[0] = (uint64_t)prof;
        t23_call(c, 0x02b44b00ull, ret_lr);
    }
}

// Shared helper for the [scene+0x55d8] render-stage callback used in 0x02af1670 & 0x02af2670.
static void t23_cb55d8(Cpu *c, uint32_t scene, uint32_t ctx, uint32_t view,
                       uint32_t vtbl_off, uint32_t stage, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t cb = m_ldp32(m, scene + 0x55d8u);
    if (cb == 0u) {
        return;
    }
    uint32_t vid = (uint32_t)m_ld8(m, view + 8u);
    uint32_t cap = m_ld32(m, scene + 0x108u);
    uint32_t arr = m_ldp32(m, scene + 0x110u);
    uint32_t x4  = (cap > vid) ? (arr + vid * 0x430u) : arr;
    uint64_t fn  = m_ld64(m, m_ldp32(m, cb) + vtbl_off);
    c->x[0] = (uint64_t)cb;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)stage;
    c->x[3] = (uint64_t)scene;
    c->x[4] = (uint64_t)x4;
    t23_call(c, fn, ret_lr);
}

// Shared helper for ModelUnit calcMtx loop (0x02ab7990).
static void t23_run_model_units(Cpu *c, uint32_t model, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t count = m_ld32(m, model + 0x40u);
    if (count == 0u) {
        return;
    }
    uint32_t arr = m_ldp32(m, model + 0x48u);
    for (uint32_t i = 0u; i < count; i++) {
        c->x[0] = (uint64_t)model;
        c->x[1] = m_ld64(m, arr + (i << 3));
        t23_call_02ab7990(c, ret_lr);
    }
}

// ============================================================================
// 1. 0x02ab78e0: gsys::Model::calcMtxUnitOnly (43 insns)
// ============================================================================

ACNH_HOT void hle_game_02ab78e0(Cpu *c) {
    uint8_t *m     = c->mem;
    uint32_t model = (uint32_t)c->x[0];
    uint32_t cb    = m_ldp32(m, model + 0x58u);

    if (cb != 0u) {
        uint64_t fn_pre = m_ld64(m, m_ldp32(m, cb) + 8u);
        c->x[0] = (uint64_t)cb;
        c->x[1] = (uint64_t)model;
        t23_call(c, fn_pre, 0x02ab7910ull);

        t23_run_model_units(c, model, 0x02ab792cull);

        uint64_t fn_post = m_ld64(m, m_ldp32(m, cb) + 0x10u);
        c->x[0] = (uint64_t)cb;
        c->x[1] = (uint64_t)model;
        t23_call(c, fn_post, 0x02ab7948ull);
    } else {
        t23_run_model_units(c, model, 0x02ab7968ull);
    }

    m_st8(m, model + 0x280u, (uint8_t)(m_ld8(m, model + 0x280u) & 0xfeu));
}

// ============================================================================
// 2. 0x02ab7990: gsys::Model::calcMtxUnit_ (175 insns)
// ============================================================================

ACNH_ALWAYS_INLINE void t23_norm_col(Cpu *c, uint32_t *a_u, uint32_t *b_u, uint32_t *d_u,
                                     uint64_t sqrt_ret_lr) {
    float fa = u32_to_f32(*a_u);
    float fb = u32_to_f32(*b_u);
    float fd = u32_to_f32(*d_u);
    float s0 = fa * fa;
    float s1 = fb * fb;
    s0 = s0 + s1;
    s1 = fd * fd;
    s1 = s0 + s1;
    float len = sqrtf(s1);
    if (__builtin_expect(!(len == len), 0)) {
        v_set_f32_zero_hi(c, 0u, s1);
        t23_call(c, 0x0320e570ull, sqrt_ret_lr);
        len = v_get_f32(c, 0u);
    }
    if (len > 0.0f) {
        float inv = 1.0f / len;
        *a_u = f32_to_u32(inv * fa);
        *b_u = f32_to_u32(inv * fb);
        *d_u = f32_to_u32(inv * fd);
    }
}

ACNH_HOT void hle_game_02ab7990(Cpu *c) {
    uint8_t *m     = c->mem;
    uint32_t model = (uint32_t)c->x[0];
    uint32_t unit  = (uint32_t)c->x[1];

    uint32_t idx1c = (uint32_t)m_ld16(m, unit + 0x1cu);
    uint32_t arr38 = m_ldp32(m, model + 0x38u);
    uint32_t slot  = m_ldp32(m, arr38 + (idx1c << 3));
    if ((m_ld8(m, slot + 0x1eu) & 0x10u) == 0u) {
        c->x[0] = (uint64_t)idx1c;
        return;
    }

    uint64_t orig_sp = c->sp;
    uint32_t sp32    = (uint32_t)(orig_sp - 0xb0ull);
    c->sp = (uint64_t)sp32;

    int16_t  parent_unit = (int16_t)m_ld16(m, unit + 0x18u);
    uint32_t unit_obj    = m_ldp32(m, unit);
    int16_t  parent_bone = -1;
    if (parent_unit != -1) {
        parent_bone = (int16_t)m_ld16(m, unit + 0x1au);
    }

    if (parent_unit == -1 || parent_bone == -1) {
        if ((m_ld8(m, model + 0x280u) & 1u) == 0u) {
            uint64_t fn258 = m_ld64(m, m_ldp32(m, unit_obj) + 0x258u);
            c->x[0] = (uint64_t)unit_obj;
            c->x[1] = 0ull;
            t23_call(c, fn258, 0x02ab7bd8ull);
            if ((c->x[0] & 1ull) == 0ull) {
                c->x[0] = (uint64_t)m_ld16(m, unit + 0x1cu);
                c->sp = orig_sp;
                return;
            }
        }
        float sx = m_ldf32(m, model + 0x268u) * m_ldf32(m, model + 0x274u);
        float sy = m_ldf32(m, model + 0x26cu) * m_ldf32(m, model + 0x278u);
        float sz = m_ldf32(m, model + 0x270u) * m_ldf32(m, model + 0x27cu);
        m_stf32(m, sp32 + 0u, sx);
        m_stf32(m, sp32 + 4u, sy);
        m_stf32(m, sp32 + 8u, sz);

        uint64_t fn288 = m_ld64(m, m_ldp32(m, unit_obj) + 0x288u);
        c->x[0] = (uint64_t)unit_obj;
        c->x[1] = (uint64_t)(model + 0x238u);
        c->x[2] = (uint64_t)sp32;
        t23_call(c, fn288, 0x02ab7c20ull);
        c->x[0] = (uint64_t)m_ld16(m, unit + 0x1cu);
        c->sp = orig_sp;
        return;
    }

    uint32_t parent_ent = m_ldp32(m, (uint32_t)((int64_t)arr38 + (int64_t)parent_unit * 8LL));
    uint32_t parent_obj = m_ldp32(m, parent_ent);
    {
        uint64_t fn258 = m_ld64(m, m_ldp32(m, parent_obj) + 0x258u);
        c->x[0] = (uint64_t)parent_obj;
        c->x[1] = 1ull;
        t23_call(c, fn258, 0x02ab7a0cull);
    }
    if ((c->x[0] & 1ull) == 0ull) {
        uint64_t fn258 = m_ld64(m, m_ldp32(m, unit_obj) + 0x258u);
        c->x[0] = (uint64_t)unit_obj;
        c->x[1] = 0ull;
        t23_call(c, fn258, 0x02ab7a24ull);
        if ((c->x[0] & 1ull) == 0ull) {
            c->x[0] = (uint64_t)m_ld16(m, unit + 0x1cu);
            c->sp = orig_sp;
            return;
        }
    }

    {
        uint64_t fn70 = m_ld64(m, m_ldp32(m, parent_obj) + 0x70u);
        c->x[0] = (uint64_t)parent_obj;
        c->x[1] = (uint64_t)sp32;
        c->x[2] = (uint64_t)(uint32_t)(int32_t)(int16_t)m_ld16(m, unit + 0x1au);
        t23_call(c, fn70, 0x02ab7a40ull);
    }

    if ((m_ld8(m, unit + 0x1eu) & 1u) != 0u) {
        uint32_t w22 = m_ld32(m, sp32 + 0x00u);
        uint32_t w23 = m_ld32(m, sp32 + 0x04u);
        uint32_t w24 = m_ld32(m, sp32 + 0x08u);
        uint32_t w25 = m_ld32(m, sp32 + 0x10u);
        uint32_t w26 = m_ld32(m, sp32 + 0x14u);
        uint32_t w21 = m_ld32(m, sp32 + 0x18u);
        uint32_t w28 = m_ld32(m, sp32 + 0x20u);
        uint32_t w16 = m_ld32(m, sp32 + 0x24u);
        uint32_t w27 = m_ld32(m, sp32 + 0x28u);

        t23_norm_col(c, &w22, &w25, &w28, 0x02ab7a98ull);
        t23_norm_col(c, &w23, &w26, &w16, 0x02ab7afcull);
        t23_norm_col(c, &w24, &w21, &w27, 0x02ab7b60ull);

        m_st32(m, sp32 + 0x00u, w22);
        m_st32(m, sp32 + 0x04u, w23);
        m_st32(m, sp32 + 0x08u, w24);
        m_st32(m, sp32 + 0x10u, w25);
        m_st32(m, sp32 + 0x14u, w26);
        m_st32(m, sp32 + 0x18u, w21);
        m_st32(m, sp32 + 0x20u, w28);
        m_st32(m, sp32 + 0x24u, w16);
        m_st32(m, sp32 + 0x28u, w27);
    }

    {
        uint64_t fn288 = m_ld64(m, m_ldp32(m, unit_obj) + 0x288u);
        c->x[0] = (uint64_t)unit_obj;
        c->x[1] = (uint64_t)sp32;
        c->x[2] = m_ld64(m, 0x042d17a8u);
        t23_call(c, fn288, 0x02ab7c20ull);
    }

    c->x[0] = (uint64_t)m_ld16(m, unit + 0x1cu);
    c->sp = orig_sp;
}

// ============================================================================
// 2. 0x02ab7c60: gsys::Model::calcMtx (201 insns)
// ============================================================================

ACNH_HOT void hle_game_02ab7c60(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t model    = (uint32_t)c->x[0];
    uint32_t flags    = (uint32_t)c->x[1];
    uint32_t anim_mgr = m_ldp32(m, model + 0x50u);
    uint32_t cb       = m_ldp32(m, model + 0x58u);

    // Path 1: animMgr == NULL
    if (anim_mgr == 0u) {
        if (cb != 0u) {
            uint64_t fn_pre = m_ld64(m, m_ldp32(m, cb) + 8u);
            c->x[0] = (uint64_t)cb;
            c->x[1] = (uint64_t)model;
            t23_call(c, fn_pre, 0x02ab7d18ull);

            t23_run_model_units(c, model, 0x02ab7d34ull);

            uint64_t fn_post = m_ld64(m, m_ldp32(m, cb) + 0x10u);
            c->x[0] = (uint64_t)cb;
            c->x[1] = (uint64_t)model;
            t23_call(c, fn_post, 0x02ab7d50ull);
        } else {
            t23_run_model_units(c, model, 0x02ab7e24ull);
        }
        m_st8(m, model + 0x280u, (uint8_t)(m_ld8(m, model + 0x280u) & 0xfeu));
        return;
    }

    // Path 2: animMgr != NULL && cb != NULL
    if (cb != 0u) {
        uint64_t fn0 = m_ld64(m, m_ldp32(m, cb));
        c->x[0] = (uint64_t)cb;
        c->x[1] = (uint64_t)model;
        t23_call(c, fn0, 0x02ab7ca4ull);

        if ((flags & 1u) != 0u) {
            c->x[0] = m_ld64(m, model + 0x50u);
            c->x[1] = (uint64_t)model;
            t23_call_02abd050(c, 0x02ab7db8ull);
        }
        if ((flags & 2u) != 0u) {
            c->x[0] = m_ld64(m, model + 0x50u);
            c->x[1] = (uint64_t)model;
            t23_call(c, 0x02abdb20ull, 0x02ab7dc8ull);
        }
        if ((flags & 4u) != 0u) {
            c->x[0] = m_ld64(m, model + 0x50u);
            c->x[1] = (uint64_t)model;
            t23_call(c, 0x02abd760ull, 0x02ab7dd8ull);
        }

        uint32_t cb2 = m_ldp32(m, model + 0x58u);
        if (cb2 != 0u) {
            uint64_t fn_pre = m_ld64(m, m_ldp32(m, cb2) + 8u);
            c->x[0] = (uint64_t)cb2;
            c->x[1] = (uint64_t)model;
            t23_call(c, fn_pre, 0x02ab7cccull);

            t23_run_model_units(c, model, 0x02ab7ce8ull);

            uint64_t fn_post = m_ld64(m, m_ldp32(m, cb2) + 0x10u);
            c->x[0] = (uint64_t)cb2;
            c->x[1] = (uint64_t)model;
            t23_call(c, fn_post, 0x02ab7d50ull);
        } else {
            t23_run_model_units(c, model, 0x02ab7dfcull);
        }
        m_st8(m, model + 0x280u, (uint8_t)(m_ld8(m, model + 0x280u) & 0xfeu));
        return;
    }

    // Path 3: animMgr != NULL && cb == NULL (leaves bit 0 of [model+0x280] intact!)
    uint32_t count = m_ld32(m, model + 0x40u);
    if (count != 0u) {
        uint32_t arr       = m_ldp32(m, model + 0x48u);
        uint32_t guard_va  = m_ldp32(m, 0x042e8440u);
        uint32_t rtti_va   = m_ldp32(m, 0x042e8448u);
        uint64_t rtti_vtbl = m_ld64(m, 0x042e8450u) + 0x10ull;

        if ((flags & 1u) == 0u) {
            for (uint32_t i = 0u; i < count; i++) {
                uint32_t unit = m_ldp32(m, arr + (i << 3));
                uint32_t obj  = m_ldp32(m, unit);
                if ((m_ld8(m, guard_va) & 1u) == 0u) {
                    c->x[0] = (uint64_t)guard_va;
                    t23_call(c, 0x0320e3e0ull, 0x02ab7e60ull);
                    if ((uint32_t)c->x[0] != 0u) {
                        m_st64(m, rtti_va, rtti_vtbl);
                        c->x[0] = (uint64_t)guard_va;
                        t23_call(c, 0x0320e3f0ull, 0x02ab7e70ull);
                    }
                }
                if (obj != 0u) {
                    uint64_t rtti_fn = m_ld64(m, m_ldp32(m, obj));
                    c->x[0] = (uint64_t)obj;
                    c->x[1] = (uint64_t)rtti_va;
                    t23_call(c, rtti_fn, 0x02ab7ea0ull);
                }
                c->x[0] = (uint64_t)model;
                c->x[1] = (uint64_t)unit;
                t23_call_02ab7990(c, 0x02ab7eacull);
            }
        } else {
            for (uint32_t i = 0u; i < count; i++) {
                uint32_t unit = m_ldp32(m, arr + (i << 3));
                uint32_t obj  = m_ldp32(m, unit);
                if ((m_ld8(m, guard_va) & 1u) == 0u) {
                    c->x[0] = (uint64_t)guard_va;
                    t23_call(c, 0x0320e3e0ull, 0x02ab7ec4ull);
                    if ((uint32_t)c->x[0] != 0u) {
                        m_st64(m, rtti_va, rtti_vtbl);
                        c->x[0] = (uint64_t)guard_va;
                        t23_call(c, 0x0320e3f0ull, 0x02ab7ed4ull);
                    }
                }
                if (obj != 0u) {
                    uint64_t rtti_fn = m_ld64(m, m_ldp32(m, obj));
                    c->x[0] = (uint64_t)obj;
                    c->x[1] = (uint64_t)rtti_va;
                    t23_call(c, rtti_fn, 0x02ab7f04ull);
                    if ((c->x[0] & 1ull) != 0ull) {
                        uint32_t am     = m_ldp32(m, model + 0x50u);
                        uint32_t idx    = (uint32_t)m_ld16(m, unit + 0x1cu);
                        uint32_t am_arr = m_ldp32(m, am + 0x10u);
                        uint32_t am_cap = m_ld32(m, am + 8u);
                        uint32_t ent    = (am_cap > idx) ? (am_arr + idx * 0x18u) : am_arr;
                        if (m_ld16(m, ent + 0x10u) != 0u) {
                            c->x[0] = (uint64_t)am;
                            c->x[1] = (uint64_t)idx;
                            c->x[2] = (uint64_t)obj;
                            t23_call(c, 0x02abd160ull, 0x02ab7f34ull);
                        }
                    }
                }
                c->x[0] = (uint64_t)model;
                c->x[1] = (uint64_t)unit;
                t23_call_02ab7990(c, 0x02ab7f40ull);
            }
        }
    }

    if ((flags & 2u) != 0u) {
        c->x[0] = m_ld64(m, model + 0x50u);
        c->x[1] = (uint64_t)model;
        t23_call(c, 0x02abdb20ull, 0x02ab7f5cull);
    }
    if ((flags & 4u) != 0u) {
        c->x[0] = m_ld64(m, model + 0x50u);
        c->x[1] = (uint64_t)model;
        t23_call(c, 0x02abd760ull, c->x[30]);
    }
}

// ============================================================================
// 3. 0x02b4e5c0: ModelScene::invokeCalcFrame_ Stage-0 prep (248 insns)
// ============================================================================

ACNH_HOT void hle_game_02b4e5c0(Cpu *c) {
    uint8_t *m      = c->mem;
    uint32_t scene  = (uint32_t)c->x[0];
    uint64_t orig_sp = c->sp;
    uint32_t sp32   = (uint32_t)(orig_sp - 0x90ull);
    c->sp = (uint64_t)sp32;

    uint32_t p_prof = m_ldp32(m, 0x0431a6e8u);
    uint64_t str_vt = m_ld64(m, 0x042d0668u) + 0x10ull;

    t23_prof_begin(c, m_ldp32(m, p_prof), sp32, str_vt, 0x039d3639ull, 0x02b4e61cull);

    uint32_t renderer = m_ldp32(m, m_ldp32(m, 0x042e8158u));
    uint32_t p_f48    = m_ldp32(m, m_ldp32(m, 0x0431af48u));
    if (p_f48 != 0u) {
        c->x[0] = (uint64_t)p_f48;
        c->x[1] = (uint64_t)m_ld8(m, scene + 0x4b8u);
        t23_call(c, 0x02b48ea0ull, 0x02b4e640ull);
    }

    if ((m_ld8(m, scene + 0x46cu) & 4u) != 0u) {
        c->x[0] = m_ld64(m, m_ldp32(m, 0x0431a230u));
        t23_call(c, 0x02a43d50ull, 0x02b4e658ull);
    }

    float    s8  = m_ldf32(m, scene + 0x4c8u);
    float    s9  = m_ldf32(m, scene + 0x4ccu);
    uint32_t w24 = m_ld32(m, scene + 0x470u);
    uint32_t w23 = (w24 >> 9) & 1u;
    uint32_t drs = m_ldp32(m, m_ldp32(m, 0x042e8a88u));

    if (drs != 0u) {
        t23_inline_02a20f60(m, drs);
        m_st8(m, drs + 0x388u, (uint8_t)(m_ld8(m, scene + 0x474u) & 1u));
        if (m_ld8(m, drs + 0x10u) != 0u || m_ld8(m, drs + 0x11u) != 0u) {
            float   s10  = 1.0f;
            int32_t mode = (int32_t)m_ld32(m, drs + 0x618u);
            if (mode <= 1) {
                s10 = m_ldf32(m, drs + 0x1cu);
            }
            uint32_t w9 = ((((uint32_t)mode | 1u) != 3u) ? 1u : 0u);
            w23 = ((w9 | ((w24 & 0x200u) >> 9)) != 0u) ? 1u : 0u;
            if (s10 < 1.0f) {
                c->x[0] = m_ld64(m, m_ldp32(m, 0x0430dda0u));
                t23_call(c, 0x029ca8a0ull, 0x02b4e6e8ull);
            }
            s8 = s8 * s10;
            s9 = s9 * s10;
            w24 = m_ld32(m, scene + 0x470u);
            if ((w24 & 0x100u) == 0u) {
                // 0x02b3c880 is a pure `ret` stub
                w24 = m_ld32(m, scene + 0x470u) | 0x10000u;
                m_st32(m, scene + 0x470u, w24);
            }
        } else {
            w24 = m_ld32(m, scene + 0x470u);
            if ((w24 & 0x10000u) != 0u) {
                m_st32(m, scene + 0x470u, w24 & ~0x10000u);
                // 0x02b3c880 is a pure `ret` stub
                w24 = m_ld32(m, scene + 0x470u);
            }
        }
    }

    int32_t  num_views = (int32_t)m_ld32(m, renderer + 0x10u);
    uint32_t w8_flag   = w23 & (((w24 & 0x100u) == 0u) ? 1u : 0u);
    if (num_views >= 1) {
        int64_t i = 0;
        do {
            uint32_t res_ptr = (i < 8) ? (scene + 0x3a8u + (uint32_t)(i << 3)) : (scene + 0x3a8u);
            uint32_t v_off   = ((uint64_t)i < (uint64_t)(uint32_t)num_views) ? (uint32_t)(i << 3) : 0u;
            float    f0      = s8 * (float)(int32_t)m_ld32(m, res_ptr);
            float    f1      = s9 * (float)(int32_t)m_ld32(m, res_ptr + 4u);
            uint32_t view    = m_ldp32(m, m_ldp32(m, renderer + 0x18u) + v_off);
            m_st32(m, view + 0x710u, m_ld32(m, view + 0x710u) | 0x200u);
            m_stf32(m, view + 0x6bcu, f1);
            m_stf32(m, view + 0x6b8u, f0);
            num_views = (int32_t)m_ld32(m, renderer + 0x10u);
            i++;
        } while (i < (int64_t)num_views);
    }

    uint32_t w468 = m_ld32(m, scene + 0x468u);
    uint32_t w474 = m_ld32(m, scene + 0x474u);
    uint8_t  b4b8 = m_ld8(m, scene + 0x4b8u);
    uint32_t w46c = m_ld32(m, scene + 0x46cu);
    uint32_t w1   = ((w468 >> 4) & 1u)
                  | ((w468 >> 6) & 2u)
                  | ((w468 >> 3) & 4u)
                  | (w8_flag ? 8u : 0u)
                  | ((w474 & 1u) << 4)
                  | (b4b8 != 0u ? 0x20u : 0u)
                  | ((w46c & 4u) != 0u ? 0x40u : 0u)
                  | ((w46c & 0x400u) != 0u ? 0x80u : 0u);
    uint32_t p_aa0 = m_ldp32(m, 0x042e8aa0u);
    c->x[0] = m_ld64(m, p_aa0);
    c->x[1] = (uint64_t)w1;
    t23_call(c, 0x02ad0630ull, 0x02b4e800ull);

    t23_prof_begin(c, m_ldp32(m, p_prof), sp32, str_vt, 0x0392c657ull, 0x02b4e820ull);

    uint32_t r190 = m_ld32(m, renderer + 0x190u);
    r190 = ((m_ld32(m, scene + 0x470u) & 2u) != 0u) ? (r190 | 2u) : (r190 & ~2u);
    m_st32(m, renderer + 0x190u, r190);

    c->x[0] = (uint64_t)renderer;
    c->x[1] = (uint64_t)((m_ld32(m, scene + 0x46cu) >> 2) & 1u);
    t23_call(c, 0x02a2a7f0ull, 0x02b4e84cull);

    t23_prof_end(c, m_ldp32(m, p_prof), 0x02b4e854ull);

    if (drs != 0u) {
        int32_t nv = (int32_t)m_ld32(m, renderer + 0x10u);
        if (nv >= 1) {
            uint32_t guard_va  = m_ldp32(m, 0x04319c68u);
            uint64_t rtti_vtbl = m_ld64(m, 0x043194c8u) + 0x10ull;
            uint32_t rtti_va   = m_ldp32(m, 0x04319c70u);
            int64_t  i         = 0;
            do {
                uint32_t v_off = ((uint64_t)i < (uint64_t)(uint32_t)nv) ? (uint32_t)(i << 3) : 0u;
                uint32_t obj24 = m_ldp32(m, m_ldp32(m, renderer + 0x18u) + v_off) + 0x10u;
                if ((m_ld8(m, guard_va) & 1u) == 0u) {
                    c->x[0] = (uint64_t)guard_va;
                    t23_call(c, 0x0320e3e0ull, 0x02b4e8bcull);
                    if ((uint32_t)c->x[0] != 0u) {
                        m_st64(m, rtti_va, rtti_vtbl);
                        c->x[0] = (uint64_t)guard_va;
                        t23_call(c, 0x0320e3f0ull, 0x02b4e8d0ull);
                    }
                }
                uint64_t rtti_fn = m_ld64(m, m_ldp32(m, obj24));
                c->x[0] = (uint64_t)obj24;
                c->x[1] = (uint64_t)rtti_va;
                t23_call(c, rtti_fn, 0x02b4e904ull);
                if (i == 0) {
                    m_st64(m, drs + 0x5d8u, (c->x[0] & 1ull) ? (uint64_t)obj24 : 0ull);
                }
                nv = (int32_t)m_ld32(m, renderer + 0x10u);
                i++;
            } while (i < (int64_t)nv);
        }
    }

    uint32_t p_db8   = m_ldp32(m, 0x042e7db8u);
    uint32_t obj_db8 = m_ldp32(m, p_db8);
    if (obj_db8 != 0u) {
        uint32_t w484 = m_ld32(m, scene + 0x484u);
        uint32_t a1   = (w484 == 2u) ? 2u : ((w484 == 1u) ? 1u : 0u);
        uint32_t a2   = (m_ld32(m, scene + 0x46cu) >> 3) & 1u;
        c->x[0] = (uint64_t)obj_db8;
        c->x[1] = (uint64_t)a1;
        c->x[2] = (uint64_t)a2;
        t23_call(c, 0x02b51fe0ull, 0x02b4e958ull);

        c->x[0] = m_ld64(m, p_db8);
        t23_call(c, 0x02b52450ull, 0x02b4e960ull);
    }

    uint32_t obj_aa0 = m_ldp32(m, p_aa0);
    if (obj_aa0 != 0u) {
        c->x[0] = (uint64_t)obj_aa0;
        v_set_f32_zero_hi(c, 0u, m_ldf32(m, scene + 0x4d0u));
        t23_call(c, 0x02ad0b70ull, 0x02b4e970ull);
    }

    t23_prof_end(c, m_ldp32(m, p_prof), 0x02b4e978ull);
    c->sp = orig_sp;
}

// ============================================================================
// 4. 0x02af2670: gsys::ModelScene::drawModelMaterialPrep (224 insns)
// ============================================================================

ACNH_HOT void hle_game_02af2670(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t scene    = (uint32_t)c->x[0];
    uint32_t ctx      = (uint32_t)c->x[1];
    uint32_t view_idx = (uint32_t)c->x[2];

    uint32_t arr  = m_ldp32(m, scene + 0x110u);
    uint32_t cap  = m_ld32(m, scene + 0x108u);
    uint32_t view = (cap > view_idx)
        ? (uint32_t)((int64_t)arr + (int64_t)(int32_t)view_idx * 0x430LL)
        : arr;
    if ((m_ld8(m, view + 0x3c8u) & 1u) == 0u) {
        return;
    }

    uint64_t orig_sp = c->sp;
    uint32_t sp32    = (uint32_t)(orig_sp - 0x60ull);
    c->sp = (uint64_t)sp32;

    uint32_t x24 = m_ldp32(m, scene + 0x3468u);
    uint32_t x23 = scene + 0x3220u;

    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    t23_call(c, 0x02adf330ull, 0x02af26c8ull);

    uint32_t w26 = m_ld32(m, scene + 0x55e0u);
    t23_cb55d8(c, scene, ctx, view, 0x50u, 0u, 0x02af2708ull);

    if ((w26 & 0x20u) != 0u) {
        uint32_t vid     = (uint32_t)m_ld8(m, view + 8u);
        uint32_t x24_arr = m_ldp32(m, x24 + 0x10u);
        uint32_t x24_cap = m_ld32(m, x24 + 8u);
        uint32_t ent     = (x24_cap > vid) ? (x24_arr + vid * 0x2558u) : x24_arr;
        uint32_t x3_arg  = ((m_ld32(m, ent + 8u) & 1u) != 0u) ? (ent + 0x940u) : 0u;
        uint32_t x25     = scene + 0x2c48u;

        c->x[0] = (uint64_t)x25;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        c->x[3] = (uint64_t)x3_arg;
        t23_call(c, 0x02b215c0ull, 0x02af2754ull);

        t23_cb55d8(c, scene, ctx, view, 0x50u, 2u, 0x02af278cull);

        c->x[0] = (uint64_t)x25;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        t23_call(c, 0x02b21650ull, 0x02af279cull);

        uint32_t x25_2 = scene + 0x2f30u;
        vid     = (uint32_t)m_ld8(m, view + 8u);
        x24_arr = m_ldp32(m, x24 + 0x10u);
        x24_cap = m_ld32(m, x24 + 8u);
        ent     = (x24_cap > vid) ? (x24_arr + vid * 0x2558u) : x24_arr;

        c->x[0] = (uint64_t)x25_2;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        c->x[3] = (uint64_t)(ent + 0xfa0u);
        t23_call(c, 0x02b19280ull, 0x02af27d4ull);

        vid     = (uint32_t)m_ld8(m, view + 8u);
        x24_arr = m_ldp32(m, x24 + 0x10u);
        x24_cap = m_ld32(m, x24 + 8u);
        ent     = (x24_cap > vid) ? (x24_arr + vid * 0x2558u) : x24_arr;

        c->x[0] = (uint64_t)x25_2;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        c->x[3] = (uint64_t)(ent + 0x780u);
        c->x[4] = (uint64_t)(ent + 0xfa0u);
        t23_call(c, 0x02b19310ull, 0x02af2804ull);
    }

    if (m_ld32(m, m_ldp32(m, scene + 0x118u) + 0x11e0u) == 1u) {
        c->x[0] = (uint64_t)scene;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view_idx;
        t23_call(c, 0x02af2580ull, 0x02af2824ull);
    }

    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)x24;
    c->x[3] = 7ull;
    c->x[4] = 0ull;
    c->x[5] = 0ull;
    c->x[6] = 0ull;
    t23_call(c, 0x02b08d40ull, 0x02af2844ull);

    m_st64(m, sp32 + 8u, t23_inline_02b009d0(m, x23, (uint32_t)m_ld8(m, view + 8u)));

    c->x[0] = (uint64_t)scene;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)view;
    c->x[3] = (uint64_t)(sp32 + 8u);
    t23_call(c, 0x02af29f0ull, 0x02af2868ull);

    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)x24;
    c->x[3] = 9ull;
    c->x[4] = 0ull;
    c->x[5] = 0ull;
    c->x[6] = 0ull;
    t23_call(c, 0x02b08d40ull, 0x02af2888ull);

    uint32_t obj4f30 = m_ldp32(m, scene + 0x4f30u);
    if (obj4f30 != 0u) {
        c->x[0] = (uint64_t)obj4f30;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        t23_call(c, 0x02b0a4b0ull, 0x02af289cull);
    }

    uint32_t vid2  = (uint32_t)m_ld8(m, view + 8u);
    uint32_t arr2  = m_ldp32(m, scene + 0x110u);
    uint32_t cap2  = m_ld32(m, scene + 0x108u);
    uint32_t v24   = (cap2 > vid2) ? (arr2 + vid2 * 0x430u) : arr2;
    if ((m_ld8(m, v24 + 0x3c8u) & 8u) != 0u) {
        c->x[0] = (uint64_t)(scene + 0x15f8u);
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)v24;
        c->x[3] = 1ull;
        t23_call(c, 0x02b26d20ull, 0x02af28d8ull);

        uint32_t x25_3 = scene + 0x46f8u;
        c->x[0] = (uint64_t)x25_3;
        c->x[1] = (uint64_t)v24;
        t23_call(c, 0x02b1dba0ull, 0x02af28ecull);

        c->x[0] = (uint64_t)x25_3;
        c->x[1] = (uint64_t)v24;
        t23_call(c, 0x02b1dc80ull, 0x02af28f8ull);

        c->x[0] = (uint64_t)x25_3;
        c->x[1] = (uint64_t)v24;
        t23_call(c, 0x02b1eb80ull, 0x02af2904ull);

        c->x[0] = (uint64_t)(scene + 0x2f30u);
        c->x[1] = (uint64_t)m_ld8(m, v24 + 8u);
        t23_call(c, 0x02b19c30ull, 0x02af2914ull);

        m_st8(m, v24 + 0x3c8u, (uint8_t)(m_ld8(m, v24 + 0x3c8u) & 0xf7u));
    }

    c->x[0] = (uint64_t)x23;
    c->x[1] = (uint64_t)view;
    t23_call(c, 0x02afffa0ull, 0x02af292cull);

    uint32_t x23_2 = scene + 0x2c48u;
    c->x[0] = (uint64_t)x23_2;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)view;
    t23_call(c, 0x02b21a40ull, 0x02af2944ull);

    if ((w26 & 0x20u) != 0u) {
        uint64_t x3_mat = m_ld64(m, m_ldp32(m, view + 0x318u) + 0x20u) + 8ull;
        c->x[0] = (uint64_t)x23_2;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        c->x[3] = x3_mat;
        t23_call(c, 0x02b216c0ull, 0x02af2964ull);

        c->x[0] = (uint64_t)x23_2;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        c->x[3] = m_ld64(m, sp32 + 8u);
        t23_call(c, 0x02b21740ull, 0x02af2978ull);

        c->x[0] = (uint64_t)(scene + 0x2f30u);
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        t23_call(c, 0x02b19240ull, 0x02af298cull);
    }

    t23_cb55d8(c, scene, ctx, view, 0x50u, 3u, 0x02af29c4ull);

    c->x[0] = m_ld64(m, scene + 0x3468u);
    c->x[1] = (uint64_t)view_idx;
    c->x[2] = (uint64_t)(uint32_t)(-0x1802);
    t23_call(c, 0x02b47050ull, 0x02af29d4ull);

    c->sp = orig_sp;
}

// ============================================================================
// 5. 0x02aef0e0: gsys::ModelScene::calcVisibilityAndPrep (496 insns)
// ============================================================================

ACNH_HOT void hle_game_02aef0e0(Cpu *c) {
    uint8_t *m      = c->mem;
    uint32_t scene  = (uint32_t)c->x[0];
    float    in_dt  = v_get_f32(c, 0u);
    uint32_t x26    = scene + 0x4eb8u;
    uint32_t x20    = scene + 0x55e4u;
    uint32_t w9     = m_ld32(m, x20);

    if ((w9 & 0x40u) != 0u) {
        m_st8(m, scene + 0x55fcu, (uint8_t)(1u - (uint32_t)m_ld8(m, scene + 0x55fcu)));
    }

    uint32_t frame_cnt = m_ld32(m, m_ldp32(m, m_ldp32(m, 0x04319b70u)) + 0xcu);
    m_st32(m, scene + 0x57b0u, frame_cnt);

    uint32_t w8 = m_ld32(m, x26 + 0x728u);
    float    s1 = ((w9 & 0x20u) == 0u && (w8 & 1u) != 0u) ? 0.0f : m_ldf32(m, scene + 0x5600u);
    float    dt = s1 * in_dt;
    w8 = ((w8 & 2u) != 0u) ? (w8 | 4u) : (w8 & ~4u);
    m_st32(m, x26 + 0x728u, w8);
    m_stf32(m, x26 + 0x74cu, dt);

    uint32_t cb0 = m_ldp32(m, scene + 0x55d8u);
    if (cb0 != 0u) {
        uint64_t fn = m_ld64(m, m_ldp32(m, cb0) + 0x28u);
        c->x[0] = (uint64_t)cb0;
        c->x[1] = 0ull;
        c->x[2] = (uint64_t)scene;
        t23_call(c, fn, 0x02aef19cull);
    }

    uint32_t p118 = m_ldp32(m, scene + 0x118u);
    uint32_t a1   = (m_ld8(m, p118 + 0x5b0u) != 0u)
                  ? 1u
                  : ((m_ld8(m, p118 + 0x6f0u) != 0u) ? 1u : 0u);
    t23_inline_02b1ac00(m, m_ldp32(m, scene + 0x5618u), a1);

    c->x[0] = (uint64_t)(scene + 0x130u);
    t23_call(c, 0x02b13230ull, 0x02aef1ccull);

    float dt_s = m_ldf32(m, x26 + 0x74cu);
    static const uint32_t k_timer_offs[4] = { 0x8d8u, 0x8e0u, 0x8e8u, 0x8f0u };
    for (uint32_t t = 0u; t < 4u; t++) {
        uint32_t toff   = k_timer_offs[t];
        float    v      = dt_s + m_ldf32(m, x26 + toff + 4u);
        float    period = m_ldf32(m, x26 + toff);
        m_stf32(m, x26 + toff + 4u, v);
        if (period <= v) {
            do {
                v = v - period;
            } while (period <= v);
            m_stf32(m, x26 + toff + 4u, v);
        }
    }

    m_stf32(m, scene + 0x51d8u, dt_s);
    m_stf32(m, scene + 0x1a30u, dt_s);
    m_stf32(m, scene + 0x31f8u, dt_s);

    uint32_t w8_20  = m_ld32(m, x20);
    uint64_t x2_arg = m_ld64(m, scene + 0x5708u);
    if (x2_arg != 0ull) {
        if ((m_ld8(m, (uint32_t)x2_arg + 0x1cu) & 1u) == 0u ||
            m_ld8(m, m_ldp32(m, scene + 0x118u) + 0x1320u) == 0u) {
            x2_arg = 0ull;
        } else {
            uint32_t p4f30 = m_ldp32(m, scene + 0x4f30u);
            if (p4f30 != 0u && (m_ld8(m, p4f30 + 0x11u) & 1u) != 0u) {
                x2_arg = 0ull;
            }
        }
    }
    c->x[0] = (uint64_t)(scene + 0x3220u);
    c->x[1] = (uint64_t)((w8_20 >> 3) & 1u);
    c->x[2] = x2_arg;
    t23_call(c, 0x02afe9a0ull, 0x02aef2c8ull);

    uint32_t obj46f8 = scene + 0x46f8u;
    c->x[0] = (uint64_t)obj46f8;
    c->x[1] = (uint64_t)m_ld8(m, x26 + 0x744u);
    t23_call(c, 0x02b1ccd0ull, 0x02aef2dcull);

    uint32_t p4f38 = m_ldp32(m, scene + 0x4f38u);
    if (p4f38 != 0u) {
        t23_inline_02b27be0(m, p4f38);
    }

    uint32_t p5608 = m_ldp32(m, scene + 0x5608u);
    if (p5608 != 0u && m_ld8(m, m_ldp32(m, scene + 0x118u) + 0x4b0u) != 0u) {
        c->x[0] = (uint64_t)p5608;
        t23_call(c, 0x02b49a60ull, 0x02aef300ull);
    }

    uint32_t w2_v = (m_ldp32(m, scene + 0x5610u) != 0u &&
                     m_ld8(m, m_ldp32(m, scene + 0x118u) + 0x6b0u) != 0u) ? 1u : 0u;
    {
        uint64_t vfn = m_ld64(m, m_ldp32(m, scene) + 0x1c8u);
        c->x[0] = (uint64_t)scene;
        c->x[1] = 0ull;
        c->x[2] = (uint64_t)w2_v;
        t23_call(c, vfn, 0x02aef334ull);
    }

    c->x[0] = m_ld64(m, scene + 0x4f40u);
    t23_call_02ab8640(c, 0x02aef33cull);

    c->x[0] = m_ld64(m, scene + 0x5620u);
    t23_call(c, 0x02b420b0ull, 0x02aef344ull);

    m_st32(m, x26 + 0x728u, m_ld32(m, x26 + 0x728u) & ~0x100u);

    uint32_t w734    = m_ld32(m, x26 + 0x734u);
    uint32_t obj4d98 = scene + 0x4d98u;
    m_st32(m, x26 + 0x73cu, 0u);
    m_st8(m, x26 + 0x745u, 0xffu);
    t23_inline_02af9a70(m, obj4d98, ((w734 & 0x1000u) == 0u) ? 1u : 0u);

    uint32_t w27 = m_ld32(m, scene + 0x108u);
    if (w27 != 0u) {
        uint64_t x21_def   = m_ld64(m, 0x0431a0c0u);
        uint32_t view      = m_ldp32(m, scene + 0x110u);
        uint32_t obj15f8   = scene + 0x15f8u;
        int32_t  best_prio = 0x7fffffff;

        for (uint32_t rem = w27; rem != 0u; rem--, view += 0x430u) {
            uint32_t vid     = (uint32_t)m_ld8(m, view + 8u);
            uint32_t arr3480 = m_ldp32(m, scene + 0x3480u);
            uint32_t cap3478 = m_ld32(m, scene + 0x3478u);
            uint32_t ent3480 = (cap3478 > vid) ? (arr3480 + vid * 0x250u) : arr3480;

            c->x[0] = (uint64_t)view;
            c->x[1] = (m_ld8(m, ent3480 + 0x248u) != 1u) ? 1ull : 0ull;
            c->x[2] = (uint64_t)((m_ld32(m, x26 + 0x728u) >> 13) & 1u);
            c->x[3] = (uint64_t)m_ld8(m, x26 + 0x744u);
            t23_call(c, 0x02b08b10ull, 0x02aef3d4ull);

            if ((m_ld8(m, view + 0x3c8u) & 1u) == 0u) {
                continue;
            }

            uint32_t vid1 = (uint32_t)m_ld8(m, view + 8u);
            m_st32(m, x26 + 0x73cu, m_ld32(m, x26 + 0x73cu) | (1u << (vid1 & 31u)));

            uint32_t cam = m_ldp32(m, view + 0x3d0u);
            int32_t  prio = ((m_ld8(m, cam + 0xd49u) & 1u) != 0u)
                ? (int32_t)0x80000000u
                : (int32_t)m_ld32(m, cam + 0x94u);
            if (prio < best_prio) {
                m_st8(m, x26 + 0x745u, m_ld8(m, view + 8u));
                best_prio = prio;
            }

            static const uint64_t k_pass_lrs[3] = {
                0x02aef478ull, 0x02aef4c8ull, 0x02aef518ull
            };
            for (uint32_t pass = 0u; pass < 3u; pass++) {
                uint32_t cam_p = m_ldp32(m, view + 0x3d0u);
                uint64_t r050  = t23_inline_02a25050(m, cam_p);
                uint64_t r090  = t23_inline_02a25090(m, cam_p);
                uint64_t r3;
                if ((m_ld8(m, x26 + 0x735u) & 8u) != 0u) {
                    uint64_t f78 = m_ld64(m, cam_p + 0x78u);
                    r3 = (f78 != 0ull) ? f78 : x21_def;
                } else {
                    r3 = t23_inline_02a25050(m, cam_p);
                }
                c->x[0] = (uint64_t)view;
                c->x[1] = (uint64_t)pass;
                c->x[2] = r050 + 8ull;
                c->x[3] = r090;
                c->x[4] = r3 + 8ull;
                t23_call(c, 0x02ade860ull, k_pass_lrs[pass]);
            }

            uint32_t p5608_2 = m_ldp32(m, scene + 0x5608u);
            if (p5608_2 != 0u && m_ld8(m, m_ldp32(m, scene + 0x118u) + 0x4b0u) != 0u) {
                c->x[0] = (uint64_t)view;
                c->x[1] = 4ull;
                c->x[2] = (uint64_t)(p5608_2 + 0x68u);
                c->x[3] = (uint64_t)(p5608_2 + 0xc8u);
                c->x[4] = (uint64_t)(p5608_2 + 0x68u);
                t23_call(c, 0x02ade860ull, 0x02aef544ull);
            }

            uint32_t p3468   = m_ldp32(m, scene + 0x3468u);
            uint32_t vid2    = (uint32_t)m_ld8(m, view + 8u);
            uint32_t cap3468 = m_ld32(m, p3468 + 8u);
            uint32_t arr3468 = m_ldp32(m, p3468 + 0x10u);
            uint32_t ent3468 = (cap3468 > vid2) ? (arr3468 + vid2 * 0x2558u) : arr3468;
            c->x[0] = (uint64_t)obj15f8;
            c->x[1] = (uint64_t)view;
            c->x[2] = (uint64_t)(ent3468 + 0x320u);
            t23_call(c, 0x02b23d80ull, 0x02aef574ull);
        }

        uint32_t nviews2 = m_ld32(m, scene + 0x108u);
        if (nviews2 != 0u) {
            uint32_t base24 = m_ldp32(m, scene + 0x110u);
            for (uint32_t i = 0u; i < nviews2; i++) {
                uint32_t v = base24 + i * 0x430u;
                if ((m_ld8(m, v + 0x3c8u) & 1u) == 0u) {
                    continue;
                }

                c->x[0] = (uint64_t)v;
                v_set_f32_zero_hi(c, 0u, m_ldf32(m, x26 + 0x8dcu) / m_ldf32(m, x26 + 0x8d8u));
                v_set_f32_zero_hi(c, 1u, m_ldf32(m, x26 + 0x8e4u) / m_ldf32(m, x26 + 0x8e0u));
                v_set_f32_zero_hi(c, 2u, m_ldf32(m, x26 + 0x8ecu) / m_ldf32(m, x26 + 0x8e8u));
                v_set_f32_zero_hi(c, 3u, m_ldf32(m, x26 + 0x8f4u) / m_ldf32(m, x26 + 0x8f0u));
                t23_call(c, 0x02ae0df0ull, 0x02aef5dcull);

                uint32_t f728 = m_ld32(m, x26 + 0x728u);
                uint8_t  b3c9 = m_ld8(m, v + 0x3c9u);
                b3c9 = ((f728 & 0x10u) != 0u) ? (uint8_t)(b3c9 | 2u) : (uint8_t)(b3c9 & ~2u);
                m_st8(m, v + 0x3c9u, b3c9);

                f728 = m_ld32(m, x26 + 0x728u);
                b3c9 = ((f728 & 0x800u) != 0u) ? (uint8_t)(b3c9 | 4u) : (uint8_t)(b3c9 & ~4u);
                m_st8(m, v + 0x3c9u, b3c9);

                uint8_t ba = m_ld8(m, v + 0xau);
                f728 = m_ld32(m, x26 + 0x728u);
                ba = ((f728 & 8u) == 0u) ? (uint8_t)(ba | 2u) : (uint8_t)(ba & ~2u);
                m_st8(m, v + 0xau, ba);

                uint32_t p4f30 = m_ldp32(m, scene + 0x4f30u);
                if (p4f30 != 0u) {
                    ba = ((m_ld32(m, p4f30 + 0x10u) & 0x800u) != 0u)
                        ? (uint8_t)(ba | 8u)
                        : (uint8_t)(ba & ~8u);
                    m_st8(m, v + 0xau, ba);
                }

                // 7 inlined calls to 0x02ade850 (stores s0 at [v+idx*8+0x2d4], s1 at [v+idx*8+0x2d0])
                uint32_t cfg = m_ldp32(m, scene + 0x118u);
                m_st32(m, v + 0x2dcu, m_ld32(m, cfg + 0xfa0u));
                m_st32(m, v + 0x2d8u, m_ld32(m, cfg + 0xf80u));
                m_st32(m, v + 0x2e4u, m_ld32(m, cfg + 0xfe0u));
                m_st32(m, v + 0x2e0u, m_ld32(m, cfg + 0xfc0u));
                m_st32(m, v + 0x2ecu, m_ld32(m, cfg + 0x1020u));
                m_st32(m, v + 0x2e8u, m_ld32(m, cfg + 0x1000u));
                uint32_t s0_tail = m_ld32(m, cfg + 0x18c0u);
                uint32_t s1_tail = m_ld32(m, cfg + 0x18a0u);
                for (uint32_t idx = 4u; idx <= 7u; idx++) {
                    m_st32(m, v + (idx << 3) + 0x2d4u, s0_tail);
                    m_st32(m, v + (idx << 3) + 0x2d0u, s1_tail);
                }

                if (t23_inline_02b1b130(m, obj46f8) != 0u) {
                    m_st64(m, v + 0xc8u, m_ld64(m, scene + 0x388u));
                }

                uint32_t p4f30_2 = m_ldp32(m, scene + 0x4f30u);
                if (p4f30_2 != 0u) {
                    c->x[0] = (uint64_t)p4f30_2;
                    c->x[1] = (uint64_t)v;
                    t23_call(c, 0x02b09700ull, 0x02aef728ull);
                }

                c->x[0] = (uint64_t)obj4d98;
                c->x[1] = (uint64_t)scene;
                c->x[2] = (uint64_t)v;
                t23_call(c, 0x02af9a90ull, 0x02aef738ull);
                uint32_t w0_res = (uint32_t)c->x[0];

                uint32_t arr4ec0 = m_ldp32(m, scene + 0x4ec0u);
                uint32_t cap4eb8 = m_ld32(m, x26);
                uint32_t ent4ec0 = (cap4eb8 > w0_res)
                    ? (uint32_t)((int64_t)arr4ec0 + (int64_t)(int32_t)w0_res * 0x3d8LL)
                    : arr4ec0;
                m_st64(m, v + 0x3e8u, (uint64_t)(ent4ec0 + 0x1d8u));
                m_st8(m, v + 0x3cau, (uint8_t)w0_res);

                uint32_t ncb = m_ld32(m, scene + 0x120u);
                if (ncb != 0u) {
                    uint32_t cbs = m_ldp32(m, scene + 0x128u);
                    for (uint32_t k = 0u; k < ncb; k++) {
                        uint32_t cb_k = m_ldp32(m, cbs + (k << 3));
                        uint64_t fn   = m_ld64(m, m_ldp32(m, cb_k) + 0x20u);
                        c->x[0] = (uint64_t)cb_k;
                        c->x[1] = (uint64_t)v;
                        t23_call(c, fn, 0x02aef780ull);
                    }
                }

                uint32_t cb_v = m_ldp32(m, scene + 0x55d8u);
                if (cb_v != 0u) {
                    uint64_t fn = m_ld64(m, m_ldp32(m, cb_v) + 0x30u);
                    c->x[0] = (uint64_t)cb_v;
                    c->x[1] = 0ull;
                    c->x[2] = (uint64_t)scene;
                    c->x[3] = (uint64_t)v;
                    t23_call(c, fn, 0x02aef7a8ull);
                }

                c->x[0] = m_ld64(m, scene + 0x5618u);
                c->x[1] = (uint64_t)v;
                t23_call(c, 0x02b1ac90ull, 0x02aef7b4ull);
            }
        }
    }

    int32_t main_vid = (int32_t)(int8_t)m_ld8(m, x26 + 0x745u);
    if (main_vid != -1) {
        uint32_t arr110 = m_ldp32(m, scene + 0x110u);
        uint32_t cap108 = m_ld32(m, scene + 0x108u);
        uint32_t mv     = (cap108 > (uint32_t)main_vid)
            ? (uint32_t)((int64_t)arr110 + (int64_t)main_vid * 0x430LL)
            : arr110;
        m_st8(m, mv + 0x3c8u, (uint8_t)(m_ld8(m, mv + 0x3c8u) | 4u));
    }

    if ((m_ld8(m, x26 + 0x729u) & 2u) != 0u) {
        uint32_t ncb = m_ld32(m, scene + 0x120u);
        if (ncb != 0u) {
            uint32_t cbs = m_ldp32(m, scene + 0x128u);
            for (uint32_t k = 0u; k < ncb; k++) {
                uint32_t cb_k = m_ldp32(m, cbs + (k << 3));
                uint64_t fn   = m_ld64(m, m_ldp32(m, cb_k) + 0x38u);
                c->x[0] = (uint64_t)cb_k;
                c->x[1] = (uint64_t)scene;
                t23_call(c, fn, 0x02aef81cull);
            }
        }
        uint32_t cb_end = m_ldp32(m, scene + 0x55d8u);
        if (cb_end != 0u) {
            uint64_t fn = m_ld64(m, m_ldp32(m, cb_end) + 0x78u);
            c->x[0] = (uint64_t)cb_end;
            c->x[1] = (uint64_t)scene;
            t23_call(c, fn, 0x02aef83cull);
        }
        m_st32(m, x26 + 0x728u, m_ld32(m, x26 + 0x728u) & ~0x200u);
    }

    uint32_t cb_tail = m_ldp32(m, scene + 0x55d8u);
    if (cb_tail != 0u) {
        uint64_t fn = m_ld64(m, m_ldp32(m, cb_tail) + 0x28u);
        c->x[0] = (uint64_t)cb_tail;
        c->x[1] = 1ull;
        c->x[2] = (uint64_t)scene;
        t23_call(c, fn, c->x[30]);
    }
}

// ============================================================================
// 6. 0x02af1670: gsys::ModelScene::drawViewPasses (712 insns)
// ============================================================================

static void t23_call_02b08c70(Cpu *c, uint32_t sp32, uint32_t view, uint32_t ctx,
                              uint64_t str_ptr, uint32_t arg3, uint32_t sp20_val,
                              uint32_t arg6, uint32_t sp0_val, uint64_t ret_lr) {
    uint8_t *m      = c->mem;
    uint64_t str_vt = m_ld64(m, 0x042d0668u) + 0x10ull;
    m_st64(m, sp32 + 0x30u, str_vt);
    m_st64(m, sp32 + 0x38u, str_ptr);
    m_st32(m, sp32 + 0x20u, sp20_val);
    m_st32(m, sp32, sp0_val);
    m_st32(m, sp32 + 8u, 0xffffu);

    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)(sp32 + 0x30u);
    c->x[3] = (uint64_t)arg3;
    c->x[4] = (uint64_t)(sp32 + 0x20u);
    c->x[5] = 0ull;
    c->x[6] = (uint64_t)arg6;
    c->x[7] = 0ull;
    t23_call(c, 0x02b08c70ull, ret_lr);
}

ACNH_HOT void hle_game_02af1670(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t scene    = (uint32_t)c->x[0];
    uint32_t ctx      = (uint32_t)c->x[1];
    uint32_t view_idx = (uint32_t)c->x[2];

    uint32_t arr  = m_ldp32(m, scene + 0x110u);
    uint32_t cap  = m_ld32(m, scene + 0x108u);
    uint32_t view = (cap > view_idx)
        ? (uint32_t)((int64_t)arr + (int64_t)(int32_t)view_idx * 0x430LL)
        : arr;
    if ((m_ld8(m, view + 0x3c8u) & 1u) == 0u) {
        return;
    }

    uint64_t orig_sp = c->sp;
    uint32_t sp32    = (uint32_t)(orig_sp - 0x100ull);
    c->sp = (uint64_t)sp32;

    uint32_t x24     = scene + 0x3220u;
    uint32_t obj46f8 = scene + 0x46f8u;
    uint32_t obj15f8 = scene + 0x15f8u;

    c->x[0] = (uint64_t)x24;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)view;
    c->x[3] = m_ld64(m, scene + 0x4f30u);
    t23_call(c, 0x02b001d0ull, 0x02af16d4ull);

    uint32_t x27 = m_ldp32(m, scene + 0x3468u);
    m_st32(m, sp32 + 0x98u, 0x20000000u);

    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    t23_call(c, 0x02adf330ull, 0x02af16ecull);

    uint32_t p_db8 = m_ldp32(m, 0x042e7db8u);
    {
        uint32_t db8 = m_ldp32(m, p_db8);
        if (m_ld8(m, m_ldp32(m, db8 + 0x18u) + 0x59u) != 0u &&
            (m_ld8(m, db8 + 0x39cu) & 0x80u) != 0u &&
            (m_ld8(m, view + 0x3c9u) & 2u) != 0u &&
            (m_ld8(m, m_ldp32(m, view + 0x3d0u) + 0xd49u) & 1u) != 0u) {
            c->x[0] = (uint64_t)db8;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            c->x[3] = (uint64_t)x27;
            c->x[4] = 1ull;
            t23_call_02b52cd0(c, 0x02af1734ull);
        }
    }

    c->x[0] = (uint64_t)x24;
    c->x[1] = (uint64_t)view;
    t23_call(c, 0x02affd70ull, 0x02af1740ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = (uint64_t)obj15f8;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        t23_call(c, 0x02b26150ull, 0x02af1758ull);
    }

    c->x[0] = (uint64_t)obj46f8;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)view;
    t23_call(c, 0x02b1eb10ull, 0x02af1770ull);

    t23_cb55d8(c, scene, ctx, view, 0x40u, 0u, 0x02af17a8ull);

    c->x[0] = (uint64_t)x24;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)view;
    t23_call(c, 0x02afee50ull, 0x02af17b8ull);
    uint32_t w26 = (uint32_t)c->x[0];

    c->x[0] = (uint64_t)x24;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)view;
    t23_call(c, 0x02afef70ull, 0x02af17ccull);
    uint32_t w0_ef = (uint32_t)c->x[0];

    uint32_t w21 = 0u;
    uint32_t run_post_gbuf = 0u;

    if ((w26 & 1u) != 0u) {
        c->x[0] = (uint64_t)x24;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        t23_call(c, 0x02aff120ull, 0x02af17e0ull);

        t23_cb55d8(c, scene, ctx, view, 0x40u, 2u, 0x02af1818ull);

        if (m_ld8(m, m_ldp32(m, scene + 0x118u) + 0x770u) != 0u) {
            c->x[0] = (uint64_t)x24;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            t23_call(c, 0x02aff240ull, 0x02af1834ull);
        }

        c->x[0] = (uint64_t)x24;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        t23_call(c, 0x02aff320ull, 0x02af1844ull);

        t23_cb55d8(c, scene, ctx, view, 0x40u, 3u, 0x02af187cull);

        c->x[0] = (uint64_t)x24;
        c->x[1] = (uint64_t)view;
        t23_call(c, 0x02affd70ull, 0x02af1888ull);

        if ((c->x[0] & 1ull) != 0ull) {
            if (m_ld8(m, m_ldp32(m, scene + 0x118u) + 0x7d0u) != 0u) {
                c->x[0] = (uint64_t)x24;
                c->x[1] = (uint64_t)ctx;
                c->x[2] = (uint64_t)view;
                t23_call(c, 0x02aff540ull, 0x02af18a8ull);
            }

            c->x[0] = (uint64_t)x24;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            c->x[3] = (uint64_t)obj46f8;
            t23_call(c, 0x02aff650ull, 0x02af18bcull);

            t23_cb55d8(c, scene, ctx, view, 0x40u, 4u, 0x02af18f4ull);

            c->x[0] = (uint64_t)obj15f8;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            t23_call(c, 0x02b26150ull, 0x02af190cull);

            c->x[0] = (uint64_t)obj15f8;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            c->x[3] = (uint64_t)x27;
            t23_call(c, 0x02b26ad0ull, 0x02af1920ull);

            c->x[0] = (uint64_t)x24;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            c->x[3] = (uint64_t)obj15f8;
            t23_call(c, 0x02aff870ull, 0x02af1934ull);

            c->x[0] = (uint64_t)obj15f8;
            c->x[1] = (uint64_t)view;
            t23_call(c, 0x02b26ca0ull, 0x02af1940ull);

            t23_cb55d8(c, scene, ctx, view, 0x40u, 6u, 0x02af1978ull);

            c->x[0] = (uint64_t)x24;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            t23_call(c, 0x02aff9b0ull, 0x02af1988ull);

            uint32_t db8 = m_ldp32(m, p_db8);
            if (m_ld8(m, m_ldp32(m, db8 + 0x18u) + 0x59u) != 0u &&
                (m_ld8(m, view + 0x3c9u) & 2u) != 0u &&
                (m_ld8(m, m_ldp32(m, view + 0x3d0u) + 0xd49u) & 1u) != 0u) {
                c->x[0] = (uint64_t)db8;
                c->x[1] = (uint64_t)ctx;
                c->x[2] = (uint64_t)view;
                c->x[3] = (uint64_t)x27;
                c->x[4] = 2ull;
                t23_call_02b52cd0(c, 0x02af217cull);
            }

            w21 = 1u;
            run_post_gbuf = 1u;
        } else {
            t23_cb55d8(c, scene, ctx, view, 0x40u, 1u, 0x02af1a10ull);

            if (m_ld8(m, m_ldp32(m, scene + 0x118u) + 0x7d0u) != 0u) {
                c->x[0] = (uint64_t)x24;
                c->x[1] = (uint64_t)ctx;
                c->x[2] = (uint64_t)view;
                c->x[3] = 0ull;
                t23_call(c, 0x02affa20ull, 0x02af1a30ull);
            }

            t23_cb55d8(c, scene, ctx, view, 0x40u, 7u, 0x02af1a68ull);

            c->x[0] = (uint64_t)x24;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            t23_call(c, 0x02affb30ull, 0x02af1a78ull);

            w21 = 0u;
            run_post_gbuf = 1u;
        }
    } else if ((w0_ef & 1u) != 0u) {
        t23_cb55d8(c, scene, ctx, view, 0x40u, 7u, 0x02af1a68ull);

        c->x[0] = (uint64_t)x24;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        t23_call(c, 0x02affb30ull, 0x02af1a78ull);

        w21 = 0u;
        run_post_gbuf = 1u;
    } else {
        w21 = 0u;
        run_post_gbuf = 0u;
    }

    t23_cb55d8(c, scene, ctx, view, 0x40u, 8u, 0x02af1ab8ull);

    if (run_post_gbuf != 0u) {
        if ((w21 & 1u) == 0u) {
            c->x[0] = (uint64_t)(scene + 0x2f30u);
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            c->x[3] = (uint64_t)x27;
            c->x[4] = (uint64_t)obj15f8;
            t23_call(c, 0x02b19a00ull, 0x02af1ae4ull);
        }

        uint32_t vid_b = (uint32_t)m_ld8(m, view + 8u);
        if (t23_inline_02b26e90(m, obj15f8) != 0u &&
            (m_ld32(m, scene + 0x1b48u) & (1u << (vid_b & 31u))) != 0u) {
            uint32_t vid2    = (uint32_t)m_ld8(m, view + 8u);
            uint32_t arr_a78 = m_ldp32(m, scene + 0x1a78u);
            uint32_t cap_a70 = m_ld32(m, scene + 0x1a70u);
            uint32_t ent     = (cap_a70 > vid2) ? (arr_a78 + vid2 * 0x1010u) : arr_a78;
            c->x[0] = (uint64_t)(ent + 0x380u);
            t23_call(c, 0x02a6ddc0ull, 0x02af1b38ull);
        }

        t23_cb55d8(c, scene, ctx, view, 0x40u, 9u, 0x02af1b70ull);

        c->x[0] = (uint64_t)obj46f8;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        c->x[3] = (uint64_t)x27;
        t23_call(c, 0x02b1da80ull, 0x02af1b88ull);

        c->x[0] = (uint64_t)x27;
        c->x[1] = (uint64_t)m_ld8(m, view + 8u);
        c->x[2] = 0x20000ull;
        t23_call(c, 0x02b47050ull, 0x02af1b98ull);

        t23_cb55d8(c, scene, ctx, view, 0x40u, 0xau, 0x02af1bd0ull);

        if (t23_inline_02b1d4b0(m, obj46f8) != 0u) {
            uint32_t p4b38 = m_ldp32(m, scene + 0x4b38u);
            uint32_t vid3  = (uint32_t)m_ld8(m, view + 8u);
            uint32_t cap18 = m_ld32(m, p4b38 + 0x18u);
            uint32_t arr20 = m_ldp32(m, p4b38 + 0x20u);
            uint32_t ent   = (cap18 > vid3) ? (arr20 + vid3 * 0x9b8u) : arr20;
            c->x[0] = (uint64_t)obj46f8;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            c->x[3] = (uint64_t)x27;
            c->x[4] = (uint64_t)(ent + 0x2b0u);
            t23_call(c, 0x02b1ebb0ull, 0x02af2148ull);
        }

        if ((m_ld8(m, view + 0x401u) & 2u) == 0u) {
            c->x[0] = (uint64_t)x27;
            c->x[1] = (uint64_t)m_ld8(m, view + 8u);
            c->x[2] = 4ull;
            t23_call(c, 0x02b47050ull, 0x02af2160ull);
        }

        if ((w21 & 1u) == 0u) {
            c->x[0] = (uint64_t)obj15f8;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            c->x[3] = (uint64_t)x27;
            t23_call(c, 0x02b26ad0ull, 0x02af1bfcull);
        }

        c->x[0] = (uint64_t)obj15f8;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        c->x[3] = (uint64_t)x27;
        t23_call(c, 0x02b265b0ull, 0x02af1c10ull);

        if (m_ld8(m, m_ldp32(m, scene + 0x118u) + 0x610u) != 0u) {
            uint32_t obj2f30 = scene + 0x2f30u;
            c->x[0] = (uint64_t)obj2f30;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            c->x[3] = (uint64_t)x27;
            c->x[4] = (uint64_t)obj15f8;
            t23_call(c, 0x02b193f0ull, 0x02af1c3cull);

            if (m_ld8(m, m_ldp32(m, scene + 0x2f38u) + 0x5f0u) != 0u) {
                uint32_t p1a28  = m_ldp32(m, scene + 0x1a28u);
                uint32_t vid4   = (uint32_t)m_ld8(m, view + 8u);
                uint32_t arr1d8 = m_ldp32(m, p1a28 + 0x1d8u);
                uint32_t cap1d0 = m_ld32(m, p1a28 + 0x1d0u);
                uint32_t ent    = (cap1d0 > vid4) ? (arr1d8 + vid4 * 0x13e8u) : arr1d8;
                c->x[0] = (uint64_t)obj2f30;
                c->x[1] = (uint64_t)ctx;
                c->x[2] = (uint64_t)vid4;
                c->x[3] = (uint64_t)x27;
                c->x[4] = (uint64_t)p1a28;
                c->x[5] = (uint64_t)(ent + 0xfa8u);
                t23_call(c, 0x02b19750ull, 0x02af1c7cull);
            }
        }

        c->x[0] = (uint64_t)obj46f8;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        t23_call(c, 0x02b1dbd0ull, 0x02af1c8cull);

        t23_cb55d8(c, scene, ctx, view, 0x40u, 0xbu, 0x02af1cc8ull);

        c->x[0] = (uint64_t)x24;
        c->x[1] = (uint64_t)view;
        t23_call(c, 0x02affd10ull, 0x02af1cd4ull);

        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)x24;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            t23_call(c, 0x02affcb0ull, 0x02af1cf8ull);

            t23_cb55d8(c, scene, ctx, view, 0x40u, 0xcu, 0x02af1d30ull);

            c->x[0] = (uint64_t)x24;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            t23_call(c, 0x02affdd0ull, 0x02af1d40ull);

            t23_cb55d8(c, scene, ctx, view, 0x40u, 0xdu, 0x02af1d78ull);

            c->x[0] = (uint64_t)x24;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            t23_call(c, 0x02affe40ull, 0x02af1d88ull);
        }
    }

    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    t23_call(c, 0x02adf330ull, 0x02af1d94ull);

    if (m_ld8(m, m_ldp32(m, scene + 0x118u) + 0x710u) != 0u) {
        if ((m_ld8(m, scene + 0x55eeu) & 1u) != 0u) {
            m_st32(m, sp32 + 0x98u, 0x20000200u);
        }
        uint64_t str_vt = m_ld64(m, 0x042d0668u) + 0x10ull;
        m_st64(m, sp32 + 0x20u, str_vt);
        m_st64(m, sp32 + 0x28u, 0x039b83c9ull);

        // Inlined 0x02b08c60(view, 0) + 0x02adcf00(...)
        uint64_t x2_res = m_ld64(m, view + 0x3e8u);
        m_st32(m, sp32, 0xffffu);
        t23_inline_02adcf00(m, sp32 + 0x30u, 0x039b83c9ull, x2_res,
                            m_ld32(m, sp32 + 0x98u), 0u, 0u, 0u, 0x01000040u, 0xffffu);

        m_st32(m, sp32 + 0x70u, 1u);
        c->x[0] = (uint64_t)view;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)(sp32 + 0x30u);
        t23_call_02adea80(c, 0x02af1e24ull);
    }

    if (w21 != 0u) {
        c->x[0] = (uint64_t)x24;
        c->x[1] = (uint64_t)view;
        c->x[2] = (uint64_t)obj46f8;
        t23_call(c, 0x02affec0ull, 0x02af1e38ull);
    }

    c->x[0] = (uint64_t)x24;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)view;
    t23_call(c, 0x02b00000ull, 0x02af1e48ull);

    if (m_ld8(m, m_ldp32(m, scene + 0x118u) + 0x750u) != 0u) {
        t23_call_02b08c70(c, sp32, view, ctx, 0x039a3f15ull, 0u, 1u, 4u, 2u, 0x02af1ea8ull);
    }
    if (m_ld8(m, m_ldp32(m, scene + 0x118u) + 0x710u) != 0u) {
        t23_call_02b08c70(c, sp32, view, ctx, 0x0398b6beull, 0u, 3u, 0u, 0x40u, 0x02af1f08ull);
    }
    if (m_ld8(m, m_ldp32(m, scene + 0x118u) + 0x7d0u) != 0u) {
        t23_call_02b08c70(c, sp32, view, ctx, 0x0394b92aull, 1u, 0x10u, 0u, 0x40u, 0x02af1f68ull);
    }

    if ((run_post_gbuf & 1u) == 0u) {
        c->x[0] = (uint64_t)x24;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        t23_call(c, 0x02affbc0ull, 0x02af1f7cull);
    }

    if (m_ld8(m, m_ldp32(m, scene + 0x118u) + 0x770u) != 0u) {
        t23_call_02b08c70(c, sp32, view, ctx, 0x039ad5d2ull, 1u, 0x100u, 0u, 0x60u, 0x02af1fdcull);
    }

    uint32_t obj4f30 = m_ldp32(m, scene + 0x4f30u);
    if (obj4f30 != 0u) {
        c->x[0] = (uint64_t)obj4f30;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        t23_call(c, 0x02b0a3f0ull, 0x02af1ff0ull);
    }

    uint32_t cb60 = m_ldp32(m, scene + 0x55d8u);
    if (cb60 != 0u) {
        uint32_t arr110 = m_ldp32(m, scene + 0x110u);
        uint32_t cap108 = m_ld32(m, scene + 0x108u);
        uint32_t x4     = (cap108 > view_idx)
            ? (uint32_t)((int64_t)arr110 + (int64_t)(int32_t)view_idx * 0x430LL)
            : arr110;
        uint64_t fn = m_ld64(m, m_ldp32(m, cb60) + 0x60u);
        c->x[0] = (uint64_t)cb60;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = 0ull;
        c->x[3] = (uint64_t)scene;
        c->x[4] = (uint64_t)x4;
        t23_call(c, fn, 0x02af202cull);
    }

    c->x[0] = (uint64_t)x24;
    c->x[1] = (uint64_t)view;
    t23_call(c, 0x02afff80ull, 0x02af2038ull);

    c->x[0] = (uint64_t)obj15f8;
    c->x[1] = (uint64_t)view;
    t23_call(c, 0x02b26a80ull, 0x02af204cull);

    c->x[0] = (uint64_t)obj15f8;
    c->x[1] = (uint64_t)view;
    t23_call(c, 0x02b26ca0ull, 0x02af2058ull);

    t23_cb55d8(c, scene, ctx, view, 0x40u, 0xeu, 0x02af2090ull);

    c->x[0] = (uint64_t)obj46f8;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)view;
    c->x[3] = (uint64_t)x27;
    t23_call(c, 0x02b1eef0ull, 0x02af20a4ull);

    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    t23_call(c, 0x02adf330ull, 0x02af20b0ull);

    {
        uint32_t db8 = m_ldp32(m, p_db8);
        if (m_ld8(m, m_ldp32(m, db8 + 0x18u) + 0x59u) != 0u &&
            (m_ld8(m, db8 + 0x39cu) & 0x80u) == 0u &&
            (m_ld8(m, view + 0x3c9u) & 2u) != 0u &&
            (m_ld8(m, m_ldp32(m, view + 0x3d0u) + 0xd49u) & 1u) != 0u) {
            c->x[0] = (uint64_t)db8;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            c->x[3] = (uint64_t)x27;
            c->x[4] = 1ull;
            t23_call_02b52cd0(c, 0x02af20f0ull);
        }
    }

    c->sp = orig_sp;
}

// ============================================================================
// Registration table
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t23_gsys_table[] = {
    { 0x02ab78e0u, hle_game_02ab78e0, "game_02ab78e0_gsys_Model_calcMtxUnitOnly" },
    { 0x02ab7990u, hle_game_02ab7990, "game_02ab7990_gsys_Model_calcMtxUnit_" },
    { 0x02ab7c60u, hle_game_02ab7c60, "game_02ab7c60_gsys_Model_calcMtx" },
    { 0x02b4e5c0u, hle_game_02b4e5c0, "game_02b4e5c0_ModelScene_invokeCalcFrame" },
    { 0x02af2670u, hle_game_02af2670, "game_02af2670_gsys_ModelScene_matPrep" },
    { 0x02aef0e0u, hle_game_02aef0e0, "game_02aef0e0_gsys_ModelScene_visPrep" },
    { 0x02af1670u, hle_game_02af1670, "game_02af1670_gsys_ModelScene_drawView" },
};

const uint32_t g_game_hot_hle_t23_gsys_count = (uint32_t)(
    sizeof(g_game_hot_hle_t23_gsys_table) / sizeof(g_game_hot_hle_t23_gsys_table[0]));

const GameHotHleEntry *game_hot_hle_t23_gsys_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = g_game_hot_hle_t23_gsys_count;
    }
    return g_game_hot_hle_t23_gsys_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t23_gsys_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t23_gsys_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t23_gsys_table[i].guest_pc,
                     g_game_hot_hle_t23_gsys_table[i].fn,
                     g_game_hot_hle_t23_gsys_table[i].name);
    }
}
#endif
