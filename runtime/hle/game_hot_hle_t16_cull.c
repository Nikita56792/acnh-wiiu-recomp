// Native C HLE implementations of Tier-16 (Wave 21) ACNH v1.0.0 ModelComponent cull,
// visibility mask, gsys::Model::submitDraw, SysWorldAoSphere, and top tiny COLD leaves:
//   1. 0x01045300: ModelComponent::setVisibilityMask (COLD 183L)
//   2. 0x02ab8640: gsys::Model::submitDraw           (HOT 28L, 2.46% pc)
//   3. 0x017a0f10: SysWorldAoSphere                  (COLD 58L)
//   4. 0x010455a0: ModelComponent::calcCull          (COLD 131L)
//   5. 0x01619530: Pure no-op leaf                   (COLD 17L)
//   6. 0x02650550: Single-insn ret leaf              (COLD 8L)
//   7. 0x01050110: x0 += 0x24 leaf                   (COLD 8L)
//   8. 0x01186a30: (*(u32*)x0 == 5) ? 1 : 0 leaf     (COLD 8L)
//   9. 0x0102e380: BodyComponent::calcPhase2         (COLD 51L)
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// HARD INVARIANT: rA == 0 on EVERY lwarx/stwcx. (Cemu 2.6 JIT miscompiles rA != 0).
// ZERO 64-bit atomics (__atomic_*_8) emitted in this TU.
// FP contraction is disabled so separate ARM64 fmul+fadd/fsub stay 0-ULP bit-exact.
// All callee-saved guest registers (x[19]..x[29], x[30], sp, v[8]..v[15]) are strictly preserved.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle_t16_cull.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "game_hot_hle_t3.h"
#include "rt.h"
#include "simd.h"

// Provided by acnh_perf_hooks.c (Wave 21 upstream shadow/WorldAO skip state)
extern bool acnh_perf_is_shadow_skipped(void);
extern bool acnh_perf_is_worldao_skipped(void);
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

#ifdef __WIIU__
extern float __ieee754_sqrtf(float);
static inline float t16_sqrtf(float x) { return __ieee754_sqrtf(x); }
#else
static inline float t16_sqrtf(float x) { return sqrtf(x); }
#endif

// ============================================================================
// Common endian-safe memory, FP, atomic, and dispatch helpers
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

ACNH_ALWAYS_INLINE uint32_t t16_f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

ACNH_ALWAYS_INLINE float t16_v_getf32(const V128 *v) {
    float f;
    memcpy(&f, &v->b[0], sizeof f);
    return f;
}

ACNH_ALWAYS_INLINE void t16_v_setf32(V128 *v, float f) {
    memset(v->b, 0, 16u);
    memcpy(&v->b[0], &f, sizeof f);
}

static __attribute__((noinline)) void t16_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

// Lock-free 32-bit LE fetch-add (+1) for gsys::Model::submitDraw [scene + 0x4ea0].
// HARD INVARIANT: rA == 0 on EVERY lwarx/stwcx. (Cemu 2.6 x64 JIT miscompiles rA != 0).
static inline uint32_t t16_atomic_fetch_inc32_le(Cpu *c, uint8_t *m, uint32_t va) {
#ifdef GAME_HOT_HLE_STANDALONE
    (void)c;
    uint32_t old = m_ld32(m, va);
    m_st32(m, va, old + 1u);
    return old;
#elif defined(__WIIU__)
    uint8_t *p = m + va;
    if (__builtin_expect(((uintptr_t)p & 3u) == 0u, 1)) {
        volatile uint32_t *wptr = (volatile uint32_t *)p;
        uint32_t old_be = *wptr;
        for (;;) {
            uint32_t old_le = __builtin_bswap32(old_be);
            uint32_t new_be = __builtin_bswap32(old_le + 1u);
            uint32_t got, ok;
            __asm__ __volatile__(
                "1: lwarx  %0, 0, %3\n\t"
                "   cmpw   %0, %4\n\t"
                "   bne-   2f\n\t"
                "   stwcx. %5, 0, %3\n\t"
                "   bne-   1b\n\t"
                "   li     %1, 1\n\t"
                "   b      3f\n\t"
                "2: li     %1, 0\n\t"
                "3:"
                : "=&r"(got), "=&r"(ok), "+m"(*wptr)
                : "r"(wptr), "r"(old_be), "r"(new_be)
                : "cc", "memory"
            );
            if (__builtin_expect(ok != 0u, 1)) {
                return old_le;
            }
            old_be = got;
        }
    }
    uint32_t old;
    do {
        old = (uint32_t)ldx32(c, (uint64_t)va);
    } while (stx32(c, (uint64_t)va, (uint64_t)(old + 1u)) != 0u);
    return old;
#else
    uint32_t old;
    do {
        old = (uint32_t)ldx32(c, (uint64_t)va);
    } while (stx32(c, (uint64_t)va, (uint64_t)(old + 1u)) != 0u);
    return old;
#endif
}

// ============================================================================
// 1. 0x01045300: ModelComponent::setVisibilityMask (COLD 183L)
//    x0 = this (ModelComponent*)
//    w1 = main_vis (bit 0)
//    w2 = shadow_vis (bit 0)
//    w3 = ao_vis (bit 0; Wave W-E #1: sentinel 2u = WorldAO skipped, preserve cached bit 0!)
//    Returns w0 = (main_vis & 1) ? 1 : ((any_always_vis_bit19 | shadow_vis) & 1)
// ============================================================================

#ifdef GAME_HOT_HLE_STANDALONE
// Inlined 0x02b2ae80(x23, s, bit_idx, val, w4=0): single-view shape visibility bit update.
static inline void t16_set_shape_vis_w4_0(Cpu *c, uint8_t *m,
                                          uint64_t x23_64, uint32_t x23,
                                          uint32_t s, uint32_t bit_idx, uint32_t val) {
    uint32_t mask  = 1u << (bit_idx & 31u);
    uint32_t vtbl  = m_ldp32(m, x23);
    uint64_t fn218 = m_ld64(m, vtbl + 0x218u);
    uint32_t p40   = m_ldp32(m, x23 + 0x40u);

    uint64_t cur_sp = c->sp;
    c->sp   = cur_sp - 0x50ull;
    c->x[0] = x23_64;
    t16_call(c, fn218, 0x02b2aeccull);
    c->sp   = cur_sp;

    int32_t  w9   = (int32_t)((uint32_t)c->x[0] * s);
    uint32_t slot = (uint32_t)((int32_t)p40 + w9 * 12 + 2);
    uint32_t w10  = (uint32_t)m_ld16(m, slot);
    uint32_t cur  = ((w10 & mask) != 0u) ? 1u : 0u;
    if (((cur ^ val) & 1u) == 0u) {
        return;
    }
    w10 = ((val & 1u) != 0u) ? (w10 | mask) : (w10 & ~mask);
    m_st16(m, slot, (uint16_t)w10);
    m_st8(m, x23 + 0xaeu, (uint8_t)(m_ld8(m, x23 + 0xaeu) | 1u));
    uint32_t p50 = (uint32_t)((int32_t)m_ldp32(m, x23 + 0x50u) + (int32_t)s * 12);
    m_st16(m, p50 + 6u, (uint16_t)(m_ld16(m, p50 + 6u) | 2u));
}
#endif

ACNH_HOT void hle_game_01045300(Cpu *c) {
    uint8_t *m          = c->mem;
    uint32_t self       = (uint32_t)c->x[0];
    uint32_t main_vis   = (uint32_t)c->x[1];
    uint32_t shadow_vis = (uint32_t)c->x[2];
    uint32_t ao_vis     = (uint32_t)c->x[3];
    // W24: Removed stale acnh_perf_is_shadow_skipped() clearing (GPU DepthShadow runs every frame!).

    // Update [self + 0x8f8] bit 9 (main_vis) and bit 10 (shadow_vis)
    uint32_t f = m_ld32(m, self + 0x8f8u);
    f = ((main_vis & 1u) != 0u)   ? (f | 0x200u) : (f & ~0x200u);
    f = ((shadow_vis & 1u) != 0u) ? (f | 0x400u) : (f & ~0x400u);
    m_st32(m, self + 0x8f8u, f);

    uint64_t mdl_list64 = m_ld64(m, self + 0x8a8u);
    uint32_t w27        = 0u;

    if (mdl_list64 != 0ull) {
        uint32_t mdl_list = (uint32_t)mdl_list64;
        int32_t  count    = (int32_t)m_ld32(m, mdl_list + 0x30u);
        if (count >= 1) {
            uint64_t saved_sp = c->sp;
            c->sp             = saved_sp - 0x80ull;
            uint32_t ucount   = (uint32_t)count;

            for (uint32_t i = 0u; i < ucount; i++) {
                uint32_t ml    = (i == 0u) ? mdl_list : m_ldp32(m, self + 0x8a8u);
                uint32_t arr   = m_ldp32(m, ml + 0x38u);
                uint32_t entry = m_ldp32(m, arr + (i << 3));
                uint64_t x23_64 = m_ld64(m, entry);

                // Inlined 0x0175e230(x23): returns (x23 != 0) ? *(u64*)(x23 + 0x70) : 0
                uint64_t x24_64 = (x23_64 != 0ull)
                    ? m_ld64(m, (uint32_t)x23_64 + 0x70u)
                    : 0ull;
                if (x24_64 == 0ull) {
                    continue;
                }
                uint32_t x23 = (uint32_t)x23_64;
                uint32_t x24 = (uint32_t)x24_64;

                // Update [x24 + 0] bit 0 from ao_vis & 1.
                // Wave W-E #1: ao_vis == 2u sentinel (from hle_game_01044e20 when WorldAO is
                // skipped this frame) leaves [x24 + 0] bit 0 untouched so the valid cached
                // WorldAO visibility bit is preserved for the next refresh frame.
#ifndef GAME_HOT_HLE_STANDALONE
                if (ao_vis != 2u)
#endif
                {
                    uint32_t u0 = m_ld32(m, x24);
                    u0 = ((ao_vis & 1u) != 0u) ? (u0 | 1u) : (u0 & ~1u);
                    m_st32(m, x24, u0);
                }

                // Virtual call: nshapes = [*(x23) + 0xb8](x23)
                uint32_t vtbl = m_ldp32(m, x23);
                c->x[0] = x23_64;
                t16_call(c, m_ld64(m, vtbl + 0xb8u), 0x010453ccull);
                int32_t nshapes = (int32_t)(uint32_t)c->x[0];
                if (nshapes < 1) {
                    continue;
                }

                uint32_t unshapes = (uint32_t)nshapes;
                uint32_t off12    = 0u;
#ifndef GAME_HOT_HLE_STANDALONE
                // Wave W.6 Rank #5 (0-ULP hoist): Hoist vtbl[+0x218] (getViewCount; inline concrete
                // gsys::ModelUnit::getFlagF0 0x02adaa40 == ldrb [x0+0xf0]), fl_arr, p40, and p50_base
                // out of the per-shape loop, and combine the 3 bit updates (bits 4, 0, 1 = mask 0x13)
                // on [p40 + s*view_cnt*12 + 2] into 1 RMW. Dirty flags [x23+0xae]|=1 and
                // [p50+off12+6]|=2 are preserved 100% bit-identically!
                uint64_t fn218 = m_ld64(m, vtbl + 0x218u);
                uint32_t view_cnt;
                if (__builtin_expect(fn218 == 0x02adaa40ull, 1)) {
                    view_cnt = (uint32_t)m_ld8(m, x23 + 0xf0u);
                } else {
                    uint64_t cur_sp = c->sp;
                    c->sp   = cur_sp - 0x50ull;
                    c->x[0] = x23_64;
                    t16_call(c, fn218, 0x02b2aeccull);
                    c->sp    = cur_sp;
                    view_cnt = (uint32_t)c->x[0];
                }
                uint32_t p40      = m_ldp32(m, x23 + 0x40u);
                uint32_t p50_base = m_ldp32(m, x23 + 0x50u);
                uint32_t fl_arr   = m_ldp32(m, x24 + 0x10u);
                uint32_t shd1     = shadow_vis & 1u;
                if ((main_vis & 1u) != 0u) {
                    for (uint32_t s = 0u; s < unshapes; s++, off12 += 0xcu) {
                        uint32_t fl   = m_ld32(m, fl_arr + (s << 2));
                        uint32_t b6   = (fl >> 6) & 1u;
                        uint32_t b7   = (fl >> 7) & 1u;
                        uint32_t b8   = (fl >> 8) & 1u;
                        // Wave W.3 Bug A defense-in-depth: never leak gsys_dynamic_depth_shadow_only
                        // proxy (b8 != 0) into Main Color / GBuffer if shadow_vis == 0!
                        uint32_t vis4 = (b8 != 0u && shd1 == 0u) ? 0u : b6;
                        uint32_t want = (vis4 << 4) | ((shd1 & b8) << 1) | (shd1 & b7);

                        uint32_t slot     = (uint32_t)((int32_t)p40 + (int32_t)(view_cnt * s) * 12 + 2);
                        uint32_t w10      = (uint32_t)m_ld16(m, slot);
                        uint32_t next_w10 = (w10 & ~0x13u) | want;
                        if (next_w10 != w10) {
                            m_st16(m, slot, (uint16_t)next_w10);
                        }

                        uint32_t p50s = p50_base + off12;
                        uint32_t w9   = m_ld32(m, p50s);
                        w9 = ((fl & 0x8000u) != 0u) ? (w9 | 0x80u) : (w9 & ~0x80u);
                        m_st32(m, p50s, w9);
                        m_st16(m, p50s + 6u, (uint16_t)(m_ld16(m, p50s + 6u) | 2u));

                        if ((fl & 0x80000u) != 0u) {
                            w27 = 1u;
                        }
                    }
                } else {
                    for (uint32_t s = 0u; s < unshapes; s++, off12 += 0xcu) {
                        uint32_t fl   = m_ld32(m, fl_arr + (s << 2));
                        uint32_t b7   = (fl >> 7) & 1u;
                        uint32_t b8   = (fl >> 8) & 1u;
                        uint32_t want = ((shd1 & b8) << 1) | (shd1 & b7);

                        uint32_t slot     = (uint32_t)((int32_t)p40 + (int32_t)(view_cnt * s) * 12 + 2);
                        uint32_t w10      = (uint32_t)m_ld16(m, slot);
                        uint32_t next_w10 = (w10 & ~0x13u) | want;
                        if (next_w10 != w10) {
                            m_st16(m, slot, (uint16_t)next_w10);
                        }

                        uint32_t p50s = p50_base + off12;
                        uint32_t w9   = m_ld32(m, p50s) & ~0x80u;
                        m_st32(m, p50s, w9);
                        m_st16(m, p50s + 6u, (uint16_t)(m_ld16(m, p50s + 6u) | 2u));

                        if ((fl & 0x80000u) != 0u) {
                            w27 = 1u;
                        }
                    }
                }
                m_st8(m, x23 + 0xaeu, (uint8_t)(m_ld8(m, x23 + 0xaeu) | 1u));
#else
                if ((main_vis & 1u) != 0u) {
                    for (uint32_t s = 0u; s < unshapes; s++, off12 += 0xcu) {
                        uint32_t fl_arr = m_ldp32(m, x24 + 0x10u);
                        uint32_t fl     = m_ld32(m, fl_arr + (s << 2));
                        uint32_t b6     = (fl >> 6) & 1u;
                        uint32_t b7     = (fl >> 7) & 1u;
                        uint32_t b8     = (fl >> 8) & 1u;
                        uint32_t vis4   = b6;

                        t16_set_shape_vis_w4_0(c, m, x23_64, x23, s, 4u, vis4);

                        uint32_t p50 = m_ldp32(m, x23 + 0x50u);
                        uint32_t w9  = m_ld32(m, p50 + off12);
                        w9 = ((fl & 0x8000u) != 0u) ? (w9 | 0x80u) : (w9 & ~0x80u);
                        m_st32(m, p50 + off12, w9);

                        m_st8(m, x23 + 0xaeu, (uint8_t)(m_ld8(m, x23 + 0xaeu) | 1u));

                        uint32_t p50b = m_ldp32(m, x23 + 0x50u) + off12;
                        m_st16(m, p50b + 6u, (uint16_t)(m_ld16(m, p50b + 6u) | 2u));

                        t16_set_shape_vis_w4_0(c, m, x23_64, x23, s, 0u, shadow_vis & b7);
                        t16_set_shape_vis_w4_0(c, m, x23_64, x23, s, 1u, shadow_vis & b8);

                        if ((fl & 0x80000u) != 0u) {
                            w27 = 1u;
                        }
                    }
                } else {
                    for (uint32_t s = 0u; s < unshapes; s++, off12 += 0xcu) {
                        uint32_t fl_arr = m_ldp32(m, x24 + 0x10u);
                        uint32_t fl     = m_ld32(m, fl_arr + (s << 2));
                        uint32_t b7     = (fl >> 7) & 1u;
                        uint32_t b8     = (fl >> 8) & 1u;

                        t16_set_shape_vis_w4_0(c, m, x23_64, x23, s, 4u, 0u);

                        uint32_t p50 = m_ldp32(m, x23 + 0x50u);
                        uint32_t w9  = m_ld32(m, p50 + off12) & ~0x80u;
                        m_st32(m, p50 + off12, w9);

                        m_st8(m, x23 + 0xaeu, (uint8_t)(m_ld8(m, x23 + 0xaeu) | 1u));

                        uint32_t p50b = m_ldp32(m, x23 + 0x50u) + off12;
                        m_st16(m, p50b + 6u, (uint16_t)(m_ld16(m, p50b + 6u) | 2u));

                        t16_set_shape_vis_w4_0(c, m, x23_64, x23, s, 0u, shadow_vis & b7);
                        t16_set_shape_vis_w4_0(c, m, x23_64, x23, s, 1u, shadow_vis & b8);

                        if ((fl & 0x80000u) != 0u) {
                            w27 = 1u;
                        }
                    }
                }
#endif
            }
            c->sp = saved_sp;
        }
    }

    uint32_t ret = ((main_vis & 1u) != 0u) ? 1u : ((w27 | shadow_vis) & 1u);
    c->x[0] = (uint64_t)ret;
}

// ============================================================================
// 2. 0x02ab8640: gsys::Model::submitDraw (HOT 28L, 2.46% pc!)
//    x0 = gsys::Model*
// ============================================================================

ACNH_HOT void hle_game_02ab8640(Cpu *c) {
    uint8_t *m      = c->mem;
    uint64_t self64 = c->x[0];
    uint32_t self   = (uint32_t)self64;

    if ((m_ld8(m, self + 0x281u) & 3u) != 0u) {
        return;
    }

    uint32_t scene = m_ldp32(m, self + 0x70u);
    if ((m_ld8(m, scene + 0x55e1u) & 1u) == 0u) {
        return;
    }

    uint32_t idx  = t16_atomic_fetch_inc32_le(c, m, scene + 0x4ea0u);
    uint32_t arr  = m_ldp32(m, scene + 0x4ea8u);
    uint32_t slot = (uint32_t)((int32_t)arr + ((int32_t)idx << 3));
    m_st64(m, slot, self64);
    m_st8(m, self + 0x281u, (uint8_t)(m_ld8(m, self + 0x281u) | 2u));
}

// ============================================================================
// 3. 0x017a0f10: SysWorldAoSphere (COLD 58L)
//    x0 = WorldAoMap*
//    x1 = Sphere4f* { x, y, z, radius }
// ============================================================================

ACNH_HOT void hle_game_017a0f10(Cpu *c) {
    uint8_t *m         = c->mem;
    uint32_t ao_map    = (uint32_t)c->x[0];
    uint32_t sphere_va = (uint32_t)c->x[1];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x80ull);
    c->sp             = (uint64_t)sp_va;

    // Copy base 3x4 matrix from *(u64*)0x042d17b0 into [sp + 0x20..0x4b]
    uint32_t base_mtx = m_ldp32(m, 0x042d17b0u);
    m_st64(m, sp_va + 0x20u, m_ld64(m, base_mtx + 0x00u));
    m_st64(m, sp_va + 0x28u, m_ld64(m, base_mtx + 0x08u));
    m_st64(m, sp_va + 0x30u, m_ld64(m, base_mtx + 0x10u));
    m_st64(m, sp_va + 0x38u, m_ld64(m, base_mtx + 0x18u));
    m_st64(m, sp_va + 0x40u, m_ld64(m, base_mtx + 0x20u));
    m_st32(m, sp_va + 0x48u, m_ld32(m, base_mtx + 0x28u));

    // Overwrite translation column with sphere.xyz
    m_st32(m, sp_va + 0x2cu, m_ld32(m, sphere_va + 0u));
    m_st32(m, sp_va + 0x3cu, m_ld32(m, sphere_va + 4u));
    m_st32(m, sp_va + 0x4cu, m_ld32(m, sphere_va + 8u));

    // Construct sead::FixedSafeString / SafeString("SysWorldAoSphere") at [sp + 0x10]
    uint64_t str_vtbl = m_ld64(m, 0x042d0668u) + 0x10ull;
    m_st64(m, sp_va + 0x10u, str_vtbl);
    m_st64(m, sp_va + 0x18u, 0x039c1867ull);

    // Load sphere radius BEFORE virtual call [*(sub) + 0xf0](sub)
    float    rad = m_ldf32(m, sphere_va + 0xcu);
    uint32_t p8  = m_ldp32(m, m_ldp32(m, ao_map + 0x280u) + 8u);
    uint32_t sub = p8 + 0x3e0u;
    uint32_t svt = m_ldp32(m, sub);
    c->x[0] = (uint64_t)sub;
    t16_call(c, m_ld64(m, svt + 0xf0u), 0x017a0f9cull);

    float scale = rad * m_ldf32(m, (uint32_t)c->x[0]);

    // Color4f = (0, 0, 0, 1.0f) at [sp + 0x00..0x0f]; scale vec3 at [sp + 0x50..0x5b]
    m_st64(m, sp_va + 0x00u, 0ull);
    m_st64(m, sp_va + 0x08u, 0x3f80000000000000ull);
    m_stf32(m, sp_va + 0x50u, scale);
    m_stf32(m, sp_va + 0x54u, scale);
    m_stf32(m, sp_va + 0x58u, scale);

    c->x[0] = (uint64_t)(ao_map + 0x758u);
    c->x[1] = (uint64_t)(sp_va + 0x10u);
    c->x[2] = (uint64_t)(sp_va + 0x20u);
    c->x[3] = (uint64_t)(sp_va + 0x50u);
    c->x[4] = (uint64_t)sp_va;
    c->x[5] = 0ull;
    c->x[6] = 0ull;

#ifndef GAME_HOT_HLE_STANDALONE
    {
        uint64_t saved_lr = c->x[30];
        c->x[30] = 0x017a0fd4ull;
        hle_game_01761420(c);
        c->x[30] = saved_lr;
    }
#else
    t16_call(c, 0x01761420ull, 0x017a0fd4ull);
#endif

    c->sp = saved_sp;
}

// ============================================================================
// 4. 0x010455a0: ModelComponent::calcCull (COLD 131L)
//    x0 = ModelComponent*
// ============================================================================

ACNH_HOT void hle_game_010455a0(Cpu *c) {
    uint8_t *m      = c->mem;
    uint64_t self64 = c->x[0];
    uint32_t self   = (uint32_t)self64;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x40ull);
    c->sp             = (uint64_t)sp_va;

    uint64_t mdl64 = m_ld64(m, self + 0x8a8u);
    bool     active = false;
    uint32_t flags  = 0u;

    if (mdl64 != 0ull) {
        uint32_t vtbl = m_ldp32(m, self);
        c->x[0] = self64;
        t16_call(c, m_ld64(m, vtbl + 0xf8u), 0x010455ccull);
        if ((c->x[0] & 1ull) != 0ull) {
            flags = m_ld32(m, self + 0x8f8u);
            if ((flags & 0x100u) != 0u) {
                active = true;
            }
        }
    }

    if (!active) {
        c->x[0] = self64;
        c->x[1] = 0ull;
        c->x[2] = 0ull;
        c->x[3] = 0ull;
        hle_game_01045300(c);
        m_st32(m, self + 0x8f8u, m_ld32(m, self + 0x8f8u) & ~2u);
        c->sp = saved_sp;
        return;
    }

    if ((flags & 4u) == 0u) {
        // Unculled model: set visibility directly (W24: always sv=1 since GPU DepthShadow runs every frame!)
        c->x[0] = self64;
        c->x[1] = 1ull;
        c->x[2] = 1ull;
        c->x[3] = 1ull;
        hle_game_01045300(c);
    } else {
        // Frustum-culled model: call vtable[0x1c8] via t16_call so acnh_perf_gate_model_cull
        // (hooked on 0x01044e20) remains 100% active!
        uint32_t vtbl = m_ldp32(m, self);
        c->x[0] = self64;
        t16_call(c, m_ld64(m, vtbl + 0x1c8u), 0x01045634ull);
        if ((c->x[0] & 1ull) == 0ull) {
            m_st32(m, self + 0x8f8u, m_ld32(m, self + 0x8f8u) & ~2u);
            c->sp = saved_sp;
            return;
        }
    }

    // Submit draw directly via HLE 0x02ab8640 and mark prev_vis (bit 1)
    c->x[0] = m_ld64(m, self + 0x8a8u);
    hle_game_02ab8640(c);
    m_st32(m, self + 0x8f8u, m_ld32(m, self + 0x8f8u) | 2u);

#ifndef GAME_HOT_HLE_STANDALONE
    // Upstream WorldAO-skip cull: on skipped WorldAoMap frames (94% of frames!),
    // skip the entire SysWorldAoSphere (0x017a0f10) tail cleanly!
    if (acnh_perf_is_worldao_skipped()) {
        c->sp = saved_sp;
        return;
    }
#endif

    // WorldAO sphere tail (0x0104564c..0x0104576c)
    uint32_t mgr   = m_ldp32(m, m_ldp32(m, 0x042d0780u));
    uint32_t p50   = m_ldp32(m, mgr + 0x50u);
    uint64_t ao64  = m_ld64(m, p50 + 0xa8u); // (p50 + 0x38 + 0*0x348) + 0x70
    uint8_t  ao_en = m_ld8(m, self + 0x918u);
    if (ao64 == 0ull || ao_en == 0u) {
        c->sp = saved_sp;
        return;
    }

    uint32_t cx_u, cy_u, cz_u;
    if (m_ld8(m, self + 0x91au) != 0u) {
        uint32_t def_v = m_ldp32(m, 0x042d06b0u);
        uint64_t v01   = m_ld64(m, def_v);
        uint32_t v2    = m_ld32(m, def_v + 8u);
        m_st64(m, sp_va + 0x10u, v01);
        m_st32(m, sp_va + 0x18u, v2);
        m_st32(m, sp_va + 0x1cu, 0u);
        m_st64(m, sp_va + 0x00u, v01);
        m_st32(m, sp_va + 0x08u, v2);
        m_st32(m, sp_va + 0x0cu, 0u);

        c->x[0] = m_ld64(m, self + 0x8a8u);
        c->x[1] = (uint64_t)sp_va;
        t16_call(c, 0x02ab81e0ull, 0x010456c8ull);
        cx_u = m_ld32(m, sp_va + 0u);
        cy_u = m_ld32(m, sp_va + 4u);
        cz_u = m_ld32(m, sp_va + 8u);
    } else {
        float    min_y = m_ldf32(m, self + 0x920u);
        float    max_y = m_ldf32(m, self + 0x92cu);
        uint32_t mdl   = m_ldp32(m, self + 0x8a8u);
        float    mid_y = (min_y + max_y) * 0.5f;
        float    cy    = m_ldf32(m, mdl + 0x254u) + mid_y;
        cx_u = m_ld32(m, mdl + 0x244u);
        cy_u = t16_f32_to_u32(cy);
        cz_u = m_ld32(m, mdl + 0x264u);
    }

    m_st32(m, sp_va + 0x10u, cx_u);
    m_st32(m, sp_va + 0x14u, cy_u);
    m_st32(m, sp_va + 0x18u, cz_u);

    float min_x = m_ldf32(m, self + 0x91cu);
    float max_x = m_ldf32(m, self + 0x928u);
    float min_z = m_ldf32(m, self + 0x924u);
    float max_z = m_ldf32(m, self + 0x930u);
    float dx    = ((min_x + max_x) * 0.5f) - max_x;
    float dz    = ((min_z + max_z) * 0.5f) - max_z;
    float r2    = (dx * dx) + (dz * dz);
    float r     = (r2 == 0.0f) ? 0.0f : t16_sqrtf(r2);
    if (__builtin_expect(r != r, 0)) {
        t16_v_setf32(&c->v[0], r2);
        t16_call(c, 0x0320e570ull, 0x01045754ull);
        r = t16_v_getf32(&c->v[0]);
    }
    float radius = r * m_ldf32(m, 0x039d5ed0u);
    m_stf32(m, sp_va + 0x1cu, radius);

    c->x[0] = ao64;
    c->x[1] = (uint64_t)(sp_va + 0x10u);
    hle_game_017a0f10(c);

    c->sp = saved_sp;
}

// ============================================================================
// 5-9. Top 5 Tiny COLD [cpuprof/pc] Leaves
// ============================================================================

// 5. 0x01619530 (COLD 17L): pure no-op (only touches scratch w8 & local stack slot)
ACNH_HOT void hle_game_01619530(Cpu *c) {
    (void)c;
}

// 6. 0x02650550 (COLD 8L): single-insn `ret`
ACNH_HOT void hle_game_02650550(Cpu *c) {
    (void)c;
}

// 7. 0x01050110 (COLD 8L): `add x0, x0, #0x24; ret`
ACNH_HOT void hle_game_01050110(Cpu *c) {
    c->x[0] += 0x24ull;
}

// 8. 0x01186a30 (COLD 8L): `ldr w8, [x0]; cmp w8, #5; cset w0, eq; ret`
ACNH_HOT void hle_game_01186a30(Cpu *c) {
    c->x[0] = (m_ld32(c->mem, (uint32_t)c->x[0]) == 5u) ? 1ull : 0ull;
}

// 9. 0x0102e380 (COLD 51L): BodyComponent::calcPhase2
ACNH_HOT void hle_game_0102e380(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];

    float dx   = m_ldf32(m, self + 0x278u) - m_ldf32(m, self + 0x284u);
    float dz   = m_ldf32(m, self + 0x280u) - m_ldf32(m, self + 0x28cu);
    float d2   = (dx * dx) + (dz * dz);
    float dist = (d2 == 0.0f) ? 0.0f : t16_sqrtf(d2);
    if (__builtin_expect(dist != dist, 0)) {
        uint64_t saved_sp = c->sp;
        c->sp = saved_sp - 0x20ull;
        t16_v_setf32(&c->v[0], d2);
        t16_call(c, 0x0320e570ull, 0x0102e414ull);
        dist  = t16_v_getf32(&c->v[0]);
        c->sp = saved_sp;
    }

    uint8_t flag = m_ld8(m, self + 0x2c8u);
    m_stf32(m, self + 0x290u, dist);
    if (flag != 0u) {
        m_stf32(m, self + 0x278u, m_ldf32(m, self + 0x278u) + m_ldf32(m, self + 0x294u));
        m_stf32(m, self + 0x27cu, m_ldf32(m, self + 0x27cu) + m_ldf32(m, self + 0x298u));
        m_stf32(m, self + 0x280u, m_ldf32(m, self + 0x280u) + m_ldf32(m, self + 0x29cu));
    }
    m_st8(m, self + 0x2c8u, 0u);
}

// ============================================================================
// Registration table
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t16_cull_table[] = {
    { 0x010455a0u, hle_game_010455a0, "game_010455a0_ModelComponent_calcCull" },
    { 0x01045300u, hle_game_01045300, "game_01045300_ModelComponent_setVisibilityMask" },
    { 0x02ab8640u, hle_game_02ab8640, "game_02ab8640_gsys_Model_submitDraw" },
    { 0x017a0f10u, hle_game_017a0f10, "game_017a0f10_SysWorldAoSphere" },
    { 0x01619530u, hle_game_01619530, "game_01619530_cold_noop_17L" },
    { 0x02650550u, hle_game_02650550, "game_02650550_cold_ret_8L" },
    { 0x01050110u, hle_game_01050110, "game_01050110_cold_add24_8L" },
    { 0x01186a30u, hle_game_01186a30, "game_01186a30_cold_eq5_8L" },
    { 0x0102e380u, hle_game_0102e380, "game_0102e380_BodyComponent_calcPhase2" },
};

const uint32_t g_game_hot_hle_t16_cull_count = (uint32_t)(
    sizeof(g_game_hot_hle_t16_cull_table) / sizeof(g_game_hot_hle_t16_cull_table[0]));

const GameHotHleEntry *game_hot_hle_t16_cull_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = g_game_hot_hle_t16_cull_count;
    }
    return g_game_hot_hle_t16_cull_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t16_cull_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t16_cull_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t16_cull_table[i].guest_pc,
                     g_game_hot_hle_t16_cull_table[i].fn,
                     g_game_hot_hle_t16_cull_table[i].name);
    }
}
#endif
