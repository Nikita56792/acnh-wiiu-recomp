// Native C HLE implementations of Tier-15 (Wave 20) ACNH v1.0.0 gsys::ModelScene::draw
// + Unified 32-Kernel Draw Dispatch + Render/Material/Occlusion State Update hotspots:
//   1. 0x02adbfb0: gsys::ModelDrawContext::setOcclusionQuery (COLD -Os -> native C + direct NVN)
//   2. 0x02adc100: gsys::ModelDrawContext::applyRenderMode   (COLD -Os -> native C + direct hle_game_029a6380)
//   3. 0x02adc220: gsys::ModelDrawContext::applyMaterialState(COLD -Os -> native C + direct hle_game_029a6380)
//   4. 0x02adea80: gsys::ModelScene::draw + unified 5-bit parameterized C kernel replacing ALL 32
//                  template kernels at 0x041affc0 [0x02ae1140..0x02ae39e0, 30/32 COLD -Os]
//                  + inlined ModelDrawContext ctor/setup/teardown + direct hle_game_02adba50!
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// ZERO lwarx/stwcx. or 64-bit atomics emitted in this TU.
// All callee-saved guest registers (x[19]..x[29], x[30], sp) are strictly preserved across every call.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle_t15_draw.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "game_hot_hle_t12_nvn.h"
#include "game_hot_hle_t14_gfx.h"
#include "nvn.h"
#include "rt.h"
#include "simd.h"
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Common endian-safe memory & dispatch helpers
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

static __attribute__((noinline)) void t15_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

// Wave L: Fast-path verified 2-insn `mov w0, #0; ret` callback check (0x02ae3c20, 2.2% PC!)
ACNH_ALWAYS_INLINE void t15_call_cb_active(Cpu *c, uint32_t obj, uint64_t fn, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(fn == 0x02ae3c20ull, 1)) {
        c->x[0] = 0ull;
        return;
    }
#endif
    c->x[0] = (uint64_t)obj;
    t15_call(c, fn, ret_lr);
}

// ============================================================================
// Direct NVN C bridge dispatch (cached expected HLE_BASE VAs & HostFns)
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE

static uint32_t s_va_nvnSetRenderEnable = 0u;
static uint32_t s_va_nvnSetRenderEnableCond = 0u;
static HostFn   s_fn_nvnSetRenderEnableCond = NULL;
static uint32_t s_va_nvnSetLineWidth = 0u;
static HostFn   s_fn_nvnSetLineWidth = NULL;
static uint32_t s_va_nvnSetPointSize = 0u;
static HostFn   s_fn_nvnSetPointSize = NULL;
static uint32_t s_va_nvnBufferGetAddress = 0u;
static HostFn   s_fn_nvnBufferGetAddress = NULL;
static uint32_t s_t15_lw_ps_direct = 0u;

static __attribute__((noinline)) int t15_lw_ps_check_direct_slow(const uint8_t *m) {
    if (s_va_nvnSetLineWidth == 0u || s_va_nvnSetPointSize == 0u) return 0;
    uint32_t lw_slot = m_ldp32(m, 0x04318850u);
    uint32_t ps_slot = m_ldp32(m, 0x04318848u);
    if (m_ld64(m, lw_slot) == (uint64_t)s_va_nvnSetLineWidth &&
        m_ld64(m, ps_slot) == (uint64_t)s_va_nvnSetPointSize) {
#ifdef __WIIU__
        s_t15_lw_ps_direct = 1u;
#else
        __atomic_store_n(&s_t15_lw_ps_direct, 1u, __ATOMIC_RELAXED);
#endif
        return 1;
    }
    return 0;
}

ACNH_ALWAYS_INLINE int t15_lw_ps_is_direct(const uint8_t *m) {
#ifdef __WIIU__
    if (__builtin_expect(s_t15_lw_ps_direct != 0u, 1)) return 1;
#else
    if (__builtin_expect(__atomic_load_n(&s_t15_lw_ps_direct, __ATOMIC_RELAXED) != 0u, 1)) return 1;
#endif
    return t15_lw_ps_check_direct_slow(m);
}

static __attribute__((noinline)) void t15_call_nvn_direct(Cpu *c, uint32_t got_va,
                                                          uint32_t expected_va,
                                                          HostFn direct_fn,
                                                          uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t slot_va = m_ldp32(m, got_va);
    uint64_t fn_va   = m_ld64(m, slot_va);
    if (__builtin_expect(fn_va == (uint64_t)expected_va && direct_fn != NULL && expected_va != 0u, 1)) {
        direct_fn(c);
        return;
    }
    t15_call(c, fn_va, ret_lr);
}

#define T15_CALL_NVN_REN_EN(c, ret_lr) \
    t15_call_nvn_direct((c), 0x043188b8u, s_va_nvnSetRenderEnable, hle_nvnCommandBufferSetRenderEnable, (ret_lr))
#define T15_CALL_NVN_REN_COND(c, ret_lr) \
    t15_call_nvn_direct((c), 0x043188c0u, s_va_nvnSetRenderEnableCond, s_fn_nvnSetRenderEnableCond, (ret_lr))
#define T15_CALL_NVN_LINE_W(c, ret_lr) \
    t15_call_nvn_direct((c), 0x04318850u, s_va_nvnSetLineWidth, s_fn_nvnSetLineWidth, (ret_lr))
#define T15_CALL_NVN_POINT_SZ(c, ret_lr) \
    t15_call_nvn_direct((c), 0x04318848u, s_va_nvnSetPointSize, s_fn_nvnSetPointSize, (ret_lr))
#define T15_CALL_NVN_BUF_ADDR(c, ret_lr) \
    t15_call_nvn_direct((c), 0x042e7890u, s_va_nvnBufferGetAddress, s_fn_nvnBufferGetAddress, (ret_lr))

ACNH_ALWAYS_INLINE void t15_call_gfx_apply(Cpu *c, uint64_t ret_lr) {
    (void)ret_lr;
    hle_game_029a6380(c);
}

// Weak fallbacks for cross-TU direct calls (0 undefined weak relocs in RPX & standalone tests).
// Strongly overridden by game_hot_hle_t22_render_smp.c and game_hot_hle_t27_cold_leaves.c.
__attribute__((weak)) int t22_try_parallel_model_draw(Cpu *c, uint32_t scene,
                                                      uint32_t draw_ctx, uint32_t arg_va) {
    (void)c;
    (void)scene;
    (void)draw_ctx;
    (void)arg_va;
    return 0;
}

__attribute__((weak)) void hle_game_02ae7b10(Cpu *c) {
    c->pc = 0x02ae7b10ull;
    rt_dispatch(c);
}

#else

static void t15_call_nvn_standalone(Cpu *c, uint32_t got_va, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t slot_va = m_ldp32(m, got_va);
    uint64_t fn_va   = m_ld64(m, slot_va);
    t15_call(c, fn_va, ret_lr);
}

#define T15_CALL_NVN_REN_EN(c, ret_lr)   t15_call_nvn_standalone((c), 0x043188b8u, (ret_lr))
#define T15_CALL_NVN_REN_COND(c, ret_lr) t15_call_nvn_standalone((c), 0x043188c0u, (ret_lr))
#define T15_CALL_NVN_LINE_W(c, ret_lr)   t15_call_nvn_standalone((c), 0x04318850u, (ret_lr))
#define T15_CALL_NVN_POINT_SZ(c, ret_lr) t15_call_nvn_standalone((c), 0x04318848u, (ret_lr))
#define T15_CALL_NVN_BUF_ADDR(c, ret_lr) t15_call_nvn_standalone((c), 0x042e7890u, (ret_lr))

ACNH_ALWAYS_INLINE void t15_call_gfx_apply(Cpu *c, uint64_t ret_lr) {
    t15_call(c, 0x029a6380ull, ret_lr);
}

#endif

// ============================================================================
// 1. 0x02adbfb0: gsys::ModelDrawContext::setOcclusionQuery (46 insns, COLD -Os)
// ============================================================================

static __attribute__((noinline)) void t15_02adbfb0_impl(Cpu *c, uint32_t ctx, uint64_t query_obj) {
    uint8_t *m = c->mem;
    uint64_t cur_query = m_ld64(m, ctx + 0x1b8u);
    if (__builtin_expect(cur_query == query_obj, 1)) {
        return;
    }

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    if (cur_query != 0ull) {
        uint32_t draw_ctx = m_ldp32(m, ctx + 0x18u);
        c->x[0] = m_ld64(m, draw_ctx + 0xc0u);
        c->x[1] = 1ull;
        T15_CALL_NVN_REN_EN(c, 0x02adbff4ull);
    }

    if (query_obj != 0ull) {
        uint32_t qva      = (uint32_t)query_obj;
        uint32_t shift    = (uint32_t)m_ld8(m, ctx + 0x20u) & 31u;
        uint32_t bit_mask = 1u << shift;
        uint32_t q_flags  = (uint32_t)m_ld16(m, qva + 0x0au);
        if ((q_flags & bit_mask) != 0u) {
            uint32_t draw_ctx = m_ldp32(m, ctx + 0x18u);
            uint64_t cmdbuf   = m_ld64(m, draw_ctx + 0xc0u);
            c->x[0] = query_obj + 0x10ull;
            T15_CALL_NVN_BUF_ADDR(c, 0x02adc02cull);
            uint64_t buf_addr = c->x[0];
            uint64_t slot_off = (uint64_t)m_ld8(m, qva + 0x08u) << 5;
            c->x[0] = cmdbuf;
            c->x[1] = 1ull;
            c->x[2] = buf_addr + slot_off;
            T15_CALL_NVN_REN_COND(c, 0x02adc04cull);
        } else {
            query_obj = 0ull;
        }
    }

    m_st64(m, ctx + 0x1b8u, query_obj);
    c->sp = saved_sp;
}

ACNH_HOT void hle_game_02adbfb0(Cpu *c) {
    t15_02adbfb0_impl(c, (uint32_t)c->x[0], c->x[1]);
}

// ============================================================================
// 2. 0x02adc100: gsys::ModelDrawContext::applyRenderMode (72 insns, COLD -Os)
// ============================================================================

static void t15_02adc100_impl(Cpu *c, uint32_t ctx, uint32_t skip_apply) {
    uint8_t *m = c->mem;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    if (m_ld64(m, ctx + 0x1b8u) != 0ull) {
        uint32_t draw_ctx = m_ldp32(m, ctx + 0x18u);
        c->x[0] = m_ld64(m, draw_ctx + 0xc0u);
        c->x[1] = 1ull;
        T15_CALL_NVN_REN_EN(c, 0x02adc134ull);
        m_st64(m, ctx + 0x1b8u, 0ull);
    }

    uint32_t flags = (uint32_t)m_ld8(m, ctx + 0x22u) | (uint32_t)m_ld8(m, ctx + 0x31u);
    uint8_t  b24d  = m_ld8(m, ctx + 0x24du);
    b24d = ((flags & 4u) == 0u) ? (uint8_t)(b24d & 0xfeu) : (uint8_t)(b24d | 1u);
    m_st8(m, ctx + 0x24du, b24d);

    uint32_t cull_sel = flags & 3u;
    uint8_t  cull_mode;
    if (cull_sel == 0u) {
        cull_mode = ((flags & 8u) != 0u) ? 2u : 1u;
    } else if (cull_sel == 1u) {
        cull_mode = ((flags & 8u) == 0u) ? 2u : 1u;
    } else if (cull_sel == 2u) {
        cull_mode = 0u;
    } else {
        cull_mode = 3u;
    }
    if ((m_ld8(m, ctx + 0x37u) & 4u) != 0u) {
        cull_mode = 0u;
    }
    m_st8(m, ctx + 0x245u, cull_mode);

    uint32_t poly_idx = (flags >> 4) & 3u;
    uint8_t  poly_val = (uint8_t)(0x02000102u >> (poly_idx << 3));
    m_st8(m, ctx + 0x24bu, poly_val);
    m_st8(m, ctx + 0x24cu, poly_val);

    if (skip_apply == 0u && (m_ld8(m, ctx + 0x02u) & 1u) == 0u) {
        c->x[0] = (uint64_t)ctx + 0x1e0ull;
        c->x[1] = m_ld64(m, ctx + 0x18u);
        t15_call_gfx_apply(c, 0x02adc1d8ull);
    }

    m_st8(m,  ctx + 0x32u,  0xffu);
    m_st8(m,  ctx + 0x34u,  0xffu);
    m_st8(m,  ctx + 0x30u,  8u);
    m_st32(m, ctx + 0x40u,  0xffffffffu);
    m_st64(m, ctx + 0x1c0u, 0ull);
    m_st64(m, ctx + 0x1c8u, 0ull);
    m_st64(m, ctx + 0x1d0u, 0ull);
    memset(m + ctx + 0x148u, 0xff, 0x48u);

    c->sp = saved_sp;
}

ACNH_HOT void hle_game_02adc100(Cpu *c) {
    t15_02adc100_impl(c, (uint32_t)c->x[0], 0u);
}

// ============================================================================
// 3. 0x02adc220: gsys::ModelDrawContext::applyMaterialState (176 insns, COLD -Os)
// ============================================================================

static void t15_02adc220_impl(Cpu *c, uint32_t ctx, uint32_t flags_ptr) {
    uint8_t *m = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sp_va;

    uint8_t  b         = m_ld8(m, flags_ptr);
    m_st8(m, ctx + 0x32u, b);
    uint32_t mode      = (uint32_t)b & 7u;
    uint32_t ctx_flags = m_ld32(m, ctx);
    uint32_t bit7      = (uint32_t)b >> 7;
    uint32_t no_f1     = ((ctx_flags & 2u) == 0u) ? 1u : 0u;
    uint32_t eq_depth  = bit7 & no_f1;

    uint32_t is_mid_mode = ((uint32_t)(mode - 2u) < 4u) ? 1u : 0u; // mode in {2,3,4,5}
    uint32_t w9_blend    = is_mid_mode;
    uint32_t w14_zwrite  = is_mid_mode ^ 1u;

    uint16_t h36 = m_ld16(m, ctx + 0x36u);
    if (mode >= 2u && (ctx_flags & 0x20000u) == 0u) {
        h36 |= 0x0002u;
    } else {
        h36 &= (uint16_t)~0x0002u;
    }
    if ((ctx_flags & 0x41000u) == 0u) {
        h36 |= 0x0010u;
    } else {
        h36 &= (uint16_t)~0x0010u;
    }
    m_st16(m, ctx + 0x36u, h36);

    uint32_t depth_func  = (eq_depth == 0u) ? 4u : 3u;
    uint32_t depth_write = bit7 ^ 1u;
    uint8_t  pass_type   = m_ld8(m, ctx + 0x21u);

    if (pass_type == 4u) {
        depth_write = 0u;
        depth_func  = 6u;
        w9_blend    = 1u;
    } else if (pass_type == 5u) {
        w9_blend    = 0u;
        depth_write = 1u;
        depth_func  = 4u;
    } else {
        depth_write = w14_zwrite & (depth_write | ((ctx_flags & 2u) >> 1));
    }

    if (m_ld32(m, ctx + 0x1fcu) == 0u) {
        depth_func = 2u;
    }
    depth_write |= (ctx_flags & 0x1000u) >> 12;
    if ((ctx_flags & 0x40000u) != 0u) {
        depth_write = 0u;
    }

    m_st8(m, ctx + 0x1e0u, 1u);
    m_st8(m, ctx + 0x244u, (uint8_t)depth_func);
    m_st8(m, ctx + 0x1e1u, (uint8_t)depth_write);

    uint32_t blend_mask = 0u;
    if (((h36 & 0x40u) != 0u) || ((ctx_flags & 0xc00u) != 0u) || (w9_blend != 0u)) {
        blend_mask = (uint32_t)m_ld8(m, ctx + 0x35u);
    }
    m_st32(m, ctx + 0x1e4u, blend_mask);

    memcpy(m + ctx + 0x1e8u, m + ctx + 0x1a4u, 16u);
    m_st8(m,  ctx + 0x24eu, (uint8_t)((ctx_flags >> 22) & 1u));
    m_st32(m, ctx + 0x1fcu, m_ld32(m, ctx + 0x3cu));
    m_st8(m,  ctx + 0x246u, 5u);
    m_st8(m,  ctx + 0x1e2u, 0u);
    m_st32(m, ctx + 0x1f8u, 0x3f000000u);

    uint32_t scene = m_ldp32(m, ctx + 0x10u);
    uint32_t cb    = scene + 0x360u;
    uint32_t vt    = m_ldp32(m, cb);
    t15_call_cb_active(c, cb, m_ld64(m, vt + 0x10u), 0x02adc3e8ull);
    if ((c->x[0] & 1ull) != 0ull) {
        // Inlined 0x02adcfb0(sp+8, 1) + field stores
        m_st32(m, sp_va + 0x08u, 1u);
        m_st32(m, sp_va + 0x0cu, m_ld32(m, ctx + 0x1a0u));
        m_st64(m, sp_va + 0x10u, (uint64_t)ctx);
        m_st64(m, sp_va + 0x18u, (uint64_t)ctx + 0x1e0ull);

        uint32_t scene2 = m_ldp32(m, ctx + 0x10u);
        uint32_t cb2    = scene2 + 0x360u;
        uint32_t vt2    = m_ldp32(m, cb2);
        c->x[0] = (uint64_t)cb2;
        c->x[1] = (uint64_t)(sp_va + 0x08u);
        t15_call(c, m_ld64(m, vt2), 0x02adc41cull);
    }

    uint32_t poly_idx;
    if (m_ld8(m, ctx + 0x21u) == 9u) {
        uint32_t sc = m_ldp32(m, ctx + 0x10u);
        poly_idx = (uint32_t)m_ld8(m, sc + 0x0bu) + 4u;
    } else if (m_ld8(m, ctx + 0x33u) == 1u) {
        poly_idx = 0u;
    } else {
        uint8_t b_cur = m_ld8(m, flags_ptr);
        if ((b_cur & 0x40u) != 0u) {
            poly_idx = 3u;
        } else if ((b_cur & 0x06u) != 0u) {
            poly_idx = 2u;
        } else {
            poly_idx = 1u;
        }
    }

    if (poly_idx != (uint32_t)m_ld8(m, ctx + 0x30u)) {
        uint32_t sc    = m_ldp32(m, ctx + 0x10u);
        uint32_t entry = sc + (poly_idx << 3);
        m_st32(m, ctx + 0x238u, m_ld32(m, entry + 0x2d4u));
        m_st32(m, ctx + 0x23cu, m_ld32(m, entry + 0x2d0u));
        m_st32(m, ctx + 0x240u, 0u);
        m_st8(m,  ctx + 0x30u,  (uint8_t)poly_idx);
    }

    if ((m_ld8(m, ctx + 0x02u) & 1u) == 0u) {
        c->x[0] = (uint64_t)ctx + 0x1e0ull;
        c->x[1] = m_ld64(m, ctx + 0x18u);
        t15_call_gfx_apply(c, 0x02adc474ull);
    }

    c->sp = saved_sp;
}

ACNH_HOT void hle_game_02adc220(Cpu *c) {
    t15_02adc220_impl(c, (uint32_t)c->x[0], (uint32_t)c->x[1]);
}

// ============================================================================
// Unified 5-Bit Parameterized Draw Kernel (Replaces ALL 32 Kernels at 0x041affc0)
//   bit 0 (0x01): has_cb        - invoke draw_cb vtable[0] (stages 0, 1, 2, 3)
//   bit 1 (0x02): track_first   - test/set item[0x15] bit 7 -> draw_flag |4 vs |8
//   bit 2 (0x04): filter_sub    - filter by *(u16*)(item + 0x16) == submesh_filter
//   bit 3 (0x08): mark_drawn    - set item[0x14] |= 0x80 after draw
//   bit 4 (0x10): use_occ_query - if ctx[0x36]&1 call 0x02adbfb0(ctx, model->f8->f20)
// ============================================================================

static void t15_draw_loop(Cpu *c, uint32_t k_idx, uint32_t items_ptr, int32_t count,
                          uint32_t ctx, uint32_t mask_ptr, uint32_t submesh_filter,
                          uint32_t base_draw_flag, uint32_t draw_cb) {
    uint8_t *m = c->mem;

    uint32_t has_cb        = k_idx & 1u;
    uint32_t track_first   = k_idx & 2u;
    uint32_t filter_sub    = k_idx & 4u;
    uint32_t mark_drawn    = k_idx & 8u;
    uint32_t use_occ_query = k_idx & 16u;

    uint64_t saved_sp  = c->sp;
    uint32_t cb_arg_va = 0u;
    if (has_cb != 0u) {
        uint32_t sp_loop = (uint32_t)(saved_sp - 0x90ull);
        c->sp     = (uint64_t)sp_loop;
        cb_arg_va = sp_loop + 0x10u; // == saved_sp - 0x80 (exact match to k[1..31]!)

        m_st64(m, cb_arg_va + 0x00u, (uint64_t)ctx);
        m_st64(m, cb_arg_va + 0x08u, 0ull);
        m_st64(m, cb_arg_va + 0x10u, 0ull);
        m_st32(m, cb_arg_va + 0x18u, (uint32_t)count);
        m_st32(m, cb_arg_va + 0x1cu, 0xffffffffu);

        uint32_t vt = m_ldp32(m, draw_cb);
        c->x[0] = (uint64_t)draw_cb;
        c->x[1] = (uint64_t)cb_arg_va;
        t15_call(c, m_ld64(m, vt), 0x02ae3a40ull);
    }

    if (count >= 1) {
        uint32_t ucount = (uint32_t)count;
        for (uint32_t i = 0u; i < ucount; i++) {
            uint32_t item = m_ldp32(m, items_ptr + (i << 3));

            if ((m_ld32(m, mask_ptr) & m_ld32(m, item + 0x08u)) == 0u) {
                continue;
            }
            if (filter_sub != 0u) {
                if ((uint32_t)m_ld16(m, item + 0x16u) != submesh_filter) {
                    continue;
                }
            }

            uint32_t render_mode = ((uint32_t)m_ld8(m, item + 0x15u) >> 2) & 3u;
            int32_t  cached_mode = (int32_t)(int8_t)m_ld8(m, ctx + 0x33u);
            uint8_t  item_f14    = m_ld8(m, item + 0x14u);
            if ((int32_t)render_mode != cached_mode) {
                m_st8(m, ctx + 0x33u, (uint8_t)render_mode);
#ifndef GAME_HOT_HLE_STANDALONE
                // Elide redundant first GraphicsContext::apply when applyMaterialState will
                // immediately overwrite ctx+0x1e0 and call 0x029a6380 again before any draw.
                uint32_t skip_first_apply = (item_f14 != 0xffu) ? 1u : 0u;
#else
                uint32_t skip_first_apply = 0u;
#endif
                t15_02adc100_impl(c, ctx, skip_first_apply);
            }

            if (item_f14 != m_ld8(m, ctx + 0x32u)) {
                t15_02adc220_impl(c, ctx, item + 0x14u);
            }

            uint64_t model_u64 = m_ld64(m, item);
            uint32_t model     = (uint32_t)model_u64;

            if (use_occ_query != 0u) {
                if ((m_ld8(m, ctx + 0x36u) & 1u) != 0u) {
                    uint32_t q_holder = m_ldp32(m, model + 0x08u);
                    uint64_t q_obj    = m_ld64(m, q_holder + 0x20u);
                    t15_02adbfb0_impl(c, ctx, q_obj);
                }
            }

            uint32_t draw_flag = base_draw_flag;
            if (track_first != 0u) {
                uint8_t b15 = m_ld8(m, item + 0x15u);
                if ((b15 & 0x80u) == 0u) {
                    m_st8(m, item + 0x15u, (uint8_t)(b15 | 0x80u));
                    draw_flag |= 4u;
                } else {
                    draw_flag |= 8u;
                }
            }

            if (has_cb != 0u) {
                uint32_t shape_pre = ((uint32_t)m_ld8(m, item + 0x15u) >> 4) & 7u;
                m_st32(m, cb_arg_va + 0x1cu, i);
                m_st64(m, cb_arg_va + 0x08u, model_u64);
                m_st32(m, cb_arg_va + 0x10u, shape_pre);
                m_st32(m, cb_arg_va + 0x14u, 1u);

                uint32_t vt = m_ldp32(m, draw_cb);
                c->x[0] = (uint64_t)draw_cb;
                c->x[1] = (uint64_t)cb_arg_va;
                t15_call(c, m_ld64(m, vt), 0x02ae3b24ull);
            }

            uint32_t shape_idx = ((uint32_t)m_ld8(m, item + 0x15u) >> 4) & 7u;
            uint32_t m_vtbl    = m_ldp32(m, model);
            uint64_t draw_fn   = m_ld64(m, m_vtbl + 0x68u);

            c->x[0] = model_u64;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)shape_idx;
            c->x[3] = (uint64_t)draw_flag;
#ifndef GAME_HOT_HLE_STANDALONE
            if (__builtin_expect(draw_fn == 0x02ae7b10ull, 1)) {
                uint64_t saved_lr = c->x[30];
                c->x[30] = 0x02ae3b48ull;
                hle_game_02ae7b10(c);
                c->x[30] = saved_lr;
            } else if (draw_fn == 0x02adba50ull) {
                uint64_t saved_lr = c->x[30];
                c->x[30] = 0x02ae3b48ull;
                hle_game_02adba50(c);
                c->x[30] = saved_lr;
            } else {
                t15_call(c, draw_fn, 0x02ae3b48ull);
            }
#else
            t15_call(c, draw_fn, 0x02ae3b48ull);
#endif

            if (has_cb != 0u) {
                m_st32(m, cb_arg_va + 0x14u, 2u);
                uint32_t vt = m_ldp32(m, draw_cb);
                c->x[0] = (uint64_t)draw_cb;
                c->x[1] = (uint64_t)cb_arg_va;
                t15_call(c, m_ld64(m, vt), 0x02ae3b64ull);
            }

            if (mark_drawn != 0u) {
                uint8_t b14 = m_ld8(m, item + 0x14u);
                m_st8(m, item + 0x14u, (uint8_t)(b14 | 0x80u));
            }
        }
    }

    if (has_cb != 0u) {
        uint32_t end_cnt = m_ld32(m, cb_arg_va + 0x18u);
        m_st32(m, cb_arg_va + 0x14u, 3u);
        m_st64(m, cb_arg_va + 0x08u, 0ull);
        m_st32(m, cb_arg_va + 0x1cu, end_cnt);

        uint32_t vt = m_ldp32(m, draw_cb);
        c->x[0] = (uint64_t)draw_cb;
        c->x[1] = (uint64_t)cb_arg_va;
        t15_call(c, m_ld64(m, vt), 0x02ae3ba4ull);
        c->sp = saved_sp;
    }
}

// ============================================================================
// Inlined ModelDrawContext ctor (0x02adbc10 + 0x02b48af0 + 0x029a62e0)
// ============================================================================

// Pre-baked Little-Endian byte templates for sead::GraphicsContext (0x6f bytes at ctx+0x1e0..+0x24e;
// +0x6f is untouched padding, +0x70 is 0xffffffff) and the 2 alt blend-factor presets (48 bytes).
// Cuts PPC32 codegen by ~2 KiB and replaces ~60 scalar stores with aligned memcpy calls.
static const uint8_t s_gc_template[0x6f] = {
    // +0x00: 0x00000101, +0x04: 0x00000000, +0x08..+0x14: 1.0f x 4 (0x3f800000)
    0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x80, 0x3f, 0x00, 0x00, 0x80, 0x3f,
    0x00, 0x00, 0x80, 0x3f, 0x00, 0x00, 0x80, 0x3f,
    // +0x18: 0.5f (0x3f000000), +0x1c: 0xffffffff
    0x00, 0x00, 0x00, 0x3f, 0xff, 0xff, 0xff, 0xff,
    // +0x20: 0x00000000, +0x24: 0xffffffff
    0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff,
    // +0x28..+0x57: default blend preset {5,5,6,6,1,1} x 8 (overwritten if preset != 0)
    5, 5, 6, 6, 1, 1, 5, 5, 6, 6, 1, 1, 5, 5, 6, 6,
    1, 1, 5, 5, 6, 6, 1, 1, 5, 5, 6, 6, 1, 1, 5, 5,
    6, 6, 1, 1, 5, 5, 6, 6, 1, 1, 5, 5, 6, 6, 1, 1,
    // +0x58..+0x63: 12 zero bytes
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    // +0x64: 0x04,0x02, +0x66: 0x05, +0x67..+0x6a: 1,1,1,1, +0x6b..+0x6c: 2,2, +0x6d..+0x6e: 0,0
    0x04, 0x02, 0x05, 0x01, 0x01, 0x01, 0x01, 0x02,
    0x02, 0x00, 0x00,
};

#define T15_BP8(s, d) \
    s, s, d, d, 1, 1, s, s, d, d, 1, 1, s, s, d, d, 1, 1, s, s, d, d, 1, 1, \
    s, s, d, d, 1, 1, s, s, d, d, 1, 1, s, s, d, d, 1, 1, s, s, d, d, 1, 1

static const uint8_t s_blend_alt[2][48] = {
    { T15_BP8(0x61u, 0x64u) },
    { T15_BP8(0x09u, 0x01u) },
};
#undef T15_BP8

static __attribute__((noinline)) void t15_init_draw_ctx(
    uint8_t *m, uint32_t ctx, uint64_t draw_ctx, uint64_t scene_u64,
    uint32_t w3, uint32_t w4, uint32_t w5, uint32_t w6, uint32_t w7,
    uint32_t sp0_colmask, uint32_t sp8_val, uint64_t sp10_ptr) {
    uint32_t scene = (uint32_t)scene_u64;

    m_st32(m, ctx + 0x00u, w6);
    m_st32(m, ctx + 0x04u, w3);
    m_st32(m, ctx + 0x08u, w4);
    m_st32(m, ctx + 0x0cu, sp8_val);
    m_st64(m, ctx + 0x10u, scene_u64);
    m_st64(m, ctx + 0x18u, draw_ctx);

    m_st8(m,  ctx + 0x20u, m_ld8(m, scene + 0x08u));
    m_st8(m,  ctx + 0x21u, (uint8_t)w5);
    m_st8(m,  ctx + 0x22u, (uint8_t)w7);
    m_st8(m,  ctx + 0x23u, 0u);
    m_st64(m, ctx + 0x28u, 0ull);
    m_st16(m, ctx + 0x30u, 0u);
    m_st16(m, ctx + 0x33u, 0xffffu);
    m_st32(m, ctx + 0x36u, 0xffff0000u);
    m_st64(m, ctx + 0x3cu, 0ull);
    m_st32(m, ctx + 0x148u, 0u);
    m_st32(m, ctx + 0x1a0u, 0xffffffffu);
    memset(m + ctx + 0x14cu, 0xff, 0x44u);
    memset(m + ctx + 0x1a4u, 0x00, 0x10u);
    m_st64(m, ctx + 0x1b8u, 0ull);
    memset(m + ctx + 0x1c0u, 0x00, 0x20u);

    // Inlined sead::GraphicsContext::GraphicsContext (0x029a62e0) at ctx + 0x1e0
    memcpy(m + ctx + 0x1e0u, s_gc_template, sizeof(s_gc_template));
    m_st32(m, ctx + 0x250u, 0xffffffffu);

    m_st64(m, ctx + 0x258u, 0ull);
    m_st64(m, ctx + 0x260u, 0xffffffff00000000ull);
    m_st64(m, ctx + 0x268u, sp10_ptr);
    m_st8(m,  ctx + 0x35u,  0u);

    uint16_t flags36 = 0u;
    if (((w7 & 0x30u) | (w6 & 0x2000u)) != 0u) {
        flags36 = 0x0040u;
        memcpy(m + ctx + 0x208u, s_blend_alt[0], 48u);
    } else if ((w6 & 0x800u) != 0u) {
        memcpy(m + ctx + 0x208u, s_blend_alt[1], 48u);
    }

    uint32_t w9_rgb = ((w6 & 0x200u) == 0u) ? 1u : 0u;
    uint32_t w11_a;
    uint32_t pass_b = w5 & 0xffu;
    if (((uint32_t)(pass_b - 1u) < 2u) || (pass_b == 9u)) {
        w9_rgb = 0u;
        w11_a  = 0u;
    } else if (pass_b == 4u) {
        w11_a = 0u;
    } else {
        w11_a = 1u;
    }
    w9_rgb |= (w6 & 0x4000u) >> 14;
    w11_a  |= (w6 & 0x8000u) >> 15;
    uint32_t nib = (w9_rgb != 0u ? 7u : 0u) | (w11_a != 0u ? 8u : 0u);
    m_st32(m, ctx + 0x3cu, (nib * 0x11111111u) & sp0_colmask);

    if ((w6 & 0x100000u) == 0u) {
        flags36 |= 0x0020u;
    }
    uint8_t s_a = m_ld8(m, scene + 0x0au);
    if ((s_a & 1u) != 0u) flags36 |= 0x0001u;
    if ((s_a & 8u) != 0u) flags36 |= 0x0400u;
    if ((s_a & 4u) != 0u) flags36 |= 0x0100u;
    m_st16(m, ctx + 0x36u, flags36);

    memcpy(m + ctx + 0x48u, m + scene + 0x20u, 0xe8u);
    m_st8(m, ctx + 0x32u, 0xffu);
}

// sead core-index helper matching 0x02adeb68..0x02adeb7c
static inline uint32_t t15_get_sead_core_id(Cpu *c, uint64_t tls_ret_lr, uint64_t core_ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t slot_ptr = m_ldp32(m, 0x042d2198u);
    uint32_t slot     = m_ld32(m, slot_ptr);
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = (uint64_t)slot;
    t15_call(c, 0x0320e5c0ull, tls_ret_lr);
    if (c->x[0] != 0ull) {
        return (uint32_t)c->x[0] - 1u;
    }
    t15_call(c, 0x0320e5e0ull, core_ret_lr);
    return (uint32_t)c->x[0];
#else
    (void)tls_ret_lr;
    (void)core_ret_lr;
    uint32_t tp      = m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u);
    uint64_t tls_val = m_ld64(m, tp + 0x80u + (slot << 3));
    if (tls_val != 0ull) {
        return (uint32_t)tls_val - 1u;
    }
    return rt_current_core(c);
#endif
}

// ============================================================================
// 4. 0x02adea80: gsys::ModelScene::draw (186 insns + 32 COLD dispatch kernels)
// ============================================================================

ACNH_HOT void hle_game_02adea80(Cpu *c) {
    uint8_t *m         = c->mem;
    uint64_t scene_u64 = c->x[0];
    uint64_t dctx_u64  = c->x[1];
    uint32_t scene     = (uint32_t)scene_u64;
    uint32_t draw_ctx  = (uint32_t)dctx_u64;
    uint32_t arg       = (uint32_t)c->x[2];

    // Fast early-outs (bit-exact with 0x02adea9c..0x02adeac4, zero stack touched!)
    uint32_t list = m_ldp32(m, arg + 0x10u);
    uint32_t w3   = m_ld32(m, arg + 0x18u);
    if ((int32_t)m_ld32(m, list + 0x3cu) < 1) {
        return;
    }
    if ((m_ld32(m, list + 0x1cu) & w3) == 0u) {
        return;
    }
    if ((m_ld8(m, scene + 0x0au) & 2u) != 0u) {
        return;
    }

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave I (R2): Hook t22_try_parallel_model_draw() right inside hle_game_02adea80 so ALL
    // callers (0x02b08c70 in t40, t23 passes, Shadow/Xlu/ReducedBufferXlu/Outline, rt_dispatch)
    // automatically unlock parallel model draw (t22_try_parallel_model_draw itself rejects
    // non-coarse/re-entrant callers via active_coarse[cid].owner_cpu in ~4 insns!).
    if (__builtin_expect(t22_try_parallel_model_draw(c, scene, draw_ctx, arg) != 0, 0)) {
        return;
    }
#endif

    // Exact guest stack frame matching 0x02adea80 (0x50 + 0x2a0 = 0x2f0 bytes)
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x2f0ull);
    uint32_t ctx      = sp_va + 0x30u;
    c->sp = (uint64_t)sp_va;

    uint32_t w6 = m_ld32(m, arg + 0x28u);
    uint32_t w8 = m_ld32(m, arg + 0x30u);
    uint32_t w4 = m_ld32(m, arg + 0x1cu);
    uint32_t w5 = m_ld32(m, arg + 0x20u);
    uint32_t w11 = ((w6 >> 3) & 4u) | ((w6 << 1) & 8u);
    uint8_t  scene_mode = m_ld8(m, scene + 0x09u);
    if (w5 == 7u) {
        w8 |= 0xf0u;
    }
    uint32_t w9_base = w11 | (w6 & 0x10u);
    uint32_t w7;
    if (scene_mode == 2u) {
        w7 = w9_base | 0x20u;
    } else if (scene_mode == 1u) {
        w7 = w11 | 0x10u;
    } else {
        w7 = w9_base;
    }
    uint32_t arg38 = m_ld32(m, arg + 0x38u);

    // 1. Inlined ModelDrawContext ctor (0x02adbc10)
    t15_init_draw_ctx(m, ctx, dctx_u64, scene_u64, w3, w4, w5, w6, w7,
                      w8, arg38, scene_u64 + 0x328ull);

    // 2. Inlined view setup (0x02adc070 + 0x02ade760)
    uint32_t view_idx = m_ld32(m, arg + 0x24u);
    if ((uint32_t)m_ld8(m, ctx + 0x39u) != view_idx) {
        m_st8(m, ctx + 0x39u, (uint8_t)view_idx);
        uint32_t v    = view_idx & 0xffu;
        uint32_t arr  = m_ldp32(m, scene + 0x18u);
        uint32_t cnt  = m_ld32(m, scene + 0x10u);
        uint32_t elem = (cnt > v) ? (arr + v * 0x410u) : arr;
        m_st8(m,  elem + 0x409u, (uint8_t)(m_ld8(m, elem + 0x409u) | 1u));
        m_st64(m, ctx + 0x28u,   (uint64_t)elem + 0x390ull);
        m_st32(m, ctx + 0x148u,  0xffffffffu);
    }

    // 3. Inlined premultiplied scene color setup (0x02adc0c0)
    float alpha = m_ldf32(m, scene + 0x350u);
    m_stf32(m, ctx + 0x1a4u, m_ldf32(m, scene + 0x344u) * alpha);
    m_stf32(m, ctx + 0x1a8u, m_ldf32(m, scene + 0x348u) * alpha);
    m_stf32(m, ctx + 0x1acu, m_ldf32(m, scene + 0x34cu) * alpha);
    m_st32(m,  ctx + 0x1b0u, m_ld32(m, scene + 0x350u));

    // 4. Inlined per-core dynamic UBO ring lookup (0x02ac4330 + 0x02ac43e0)
    uint32_t ring_got = m_ldp32(m, 0x0431a7b0u);
    uint32_t ring_obj = m_ldp32(m, ring_got);
    uint32_t core1    = t15_get_sead_core_id(c, 0x02adeb70ull, 0x02adeb80ull);
    uint64_t ring_ptr = m_ld64(m, ring_obj + (uint32_t)((int32_t)core1 * 0x30) + 0x20u);
#ifdef GAME_HOT_HLE_STANDALONE
    uint32_t ring_obj2 = m_ldp32(m, ring_got);
    uint32_t core2     = t15_get_sead_core_id(c, 0x02adeba0ull, 0x02adebb0ull);
#else
    uint32_t ring_obj2 = ring_obj;
    uint32_t core2     = core1;
#endif
    uint32_t rbase   = ring_obj2 + (uint32_t)((int32_t)core2 * 0x30);
    uint32_t ring_sz = m_ld32(m, rbase + 0x28u) + (m_ld32(m, rbase + 0x18u) - m_ld32(m, rbase + 0x20u));
    m_st64(m, ctx + 0x258u, ring_ptr);
    m_st32(m, ctx + 0x260u, ring_sz);

    // 5. Inlined 0x02adbf40 + pass fields
    m_st8(m,  ctx + 0x35u,  (uint8_t)m_ld32(m, arg + 0x34u));
    m_st8(m,  ctx + 0x38u,  (uint8_t)m_ld32(m, arg + 0x3cu));
    m_st32(m, ctx + 0x1a0u, m_ld32(m, arg + 0x40u));
    m_st8(m,  ctx + 0x23u,  (uint8_t)m_ld32(m, arg + 0x44u));

    // 6. Pre-draw scene callback (scene + 0x360)
    uint32_t sc_cb = scene + 0x360u;
    uint32_t sc_vt = m_ldp32(m, sc_cb);
    t15_call_cb_active(c, sc_cb, m_ld64(m, sc_vt + 0x10u), 0x02adec04ull);
    if ((c->x[0] & 1ull) != 0ull) {
        m_st32(m, sp_va + 0x18u, 0u);
        m_st32(m, sp_va + 0x1cu, m_ld32(m, arg + 0x40u));
        m_st64(m, sp_va + 0x20u, (uint64_t)ctx);
        m_st64(m, sp_va + 0x28u, 0ull);
        uint32_t sc_vt2 = m_ldp32(m, sc_cb);
        c->x[0] = (uint64_t)sc_cb;
        c->x[1] = (uint64_t)(sp_va + 0x18u);
        t15_call(c, m_ld64(m, sc_vt2), 0x02adec2cull);
    }

    // 7. Inlined 0x029ca990 (nvnCommandBufferSetLineWidth) & 0x029ca970 (SetPointSize)
#ifndef GAME_HOT_HLE_STANDALONE
    {
        uint64_t cb_va = m_ld64(m, draw_ctx + 0xc0u);
        NvnCmdBufEx *cbx = nvn_resolve_cbx(m, (uint32_t)cb_va);
        if (__builtin_expect(cbx != NULL && t15_lw_ps_is_direct(m), 1)) {
            nvn_cbx_set_line_width(cbx, m_ldf32(m, scene + 0x354u));
            nvn_cbx_set_point_size(cbx, m_ldf32(m, scene + 0x358u));
        } else {
            c->x[0] = cb_va;
            v_set32(&c->v[0], m_ld32(m, scene + 0x354u));
            T15_CALL_NVN_LINE_W(c, 0x02adec44ull);

            c->x[0] = cb_va;
            v_set32(&c->v[0], m_ld32(m, scene + 0x358u));
            T15_CALL_NVN_POINT_SZ(c, 0x02adec54ull);
        }
    }
#else
    c->x[0] = m_ld64(m, draw_ctx + 0xc0u);
    v_set32(&c->v[0], m_ld32(m, scene + 0x354u));
    T15_CALL_NVN_LINE_W(c, 0x02adec44ull);

    c->x[0] = m_ld64(m, draw_ctx + 0xc0u);
    v_set32(&c->v[0], m_ld32(m, scene + 0x358u));
    T15_CALL_NVN_POINT_SZ(c, 0x02adec54ull);
#endif

    // 8. Compute 5-bit template kernel index k_idx (0..31)
    uint32_t f28_1 = m_ld32(m, arg + 0x28u);
    uint32_t s0d   = (uint32_t)m_ld8(m, scene + 0x0du);
    if (((f28_1 & 0x800000u) != 0u) && (s0d == 0xffu)) {
        s0d = m_ld32(m, arg + 0x24u);
        m_st8(m, scene + 0x0du, (uint8_t)s0d);
    }

    uint32_t draw_cb = arg + 0x48u;
    uint32_t cb_vt   = m_ldp32(m, draw_cb);
    uint32_t arg24   = m_ld32(m, arg + 0x24u);
    uint32_t f28_2   = m_ld32(m, arg + 0x28u);
    uint32_t submesh = m_ld32(m, arg + 0x2cu);

    uint32_t eq_view = (arg24 == (uint32_t)(int32_t)(int8_t)(s0d & 0xffu)) ? 1u : 0u;
    uint32_t b1_cond = (eq_view & ((f28_2 >> 24) & 1u)) | ((f28_1 >> 23) & 1u);
    uint32_t b2_cond = (submesh != 0xffffu) ? 1u : 0u;

    t15_call_cb_active(c, draw_cb, m_ld64(m, cb_vt + 0x10u), 0x02adecb0ull);
    uint32_t b0_cond = (uint32_t)c->x[0] & 1u;

    uint32_t k_idx = b0_cond
                   | (b1_cond != 0u ? 2u : 0u)
                   | (b2_cond << 2)
                   | ((f28_2 & 1u) << 3)
                   | ((f28_2 >> 2) & 0x10u);

    // 9. Unified 32-kernel draw loop
    uint32_t list2     = m_ldp32(m, arg + 0x10u);
    uint32_t items_ptr = m_ldp32(m, list2 + 0x28u);
    int32_t  count     = (int32_t)m_ld32(m, list2 + 0x3cu);
    m_st32(m, sp_va + 0x18u, m_ld32(m, arg + 0x18u));
    uint32_t submesh2  = m_ld32(m, arg + 0x2cu);

    t15_draw_loop(c, k_idx, items_ptr, count, ctx, sp_va + 0x18u, submesh2, 1u, draw_cb);

    // 10. Post-draw scene callback (scene + 0x360)
    uint32_t sc_vt3 = m_ldp32(m, sc_cb);
    t15_call_cb_active(c, sc_cb, m_ld64(m, sc_vt3 + 0x10u), 0x02aded20ull);
    if ((c->x[0] & 1ull) != 0ull) {
        m_st32(m, sp_va + 0x18u, 2u);
        m_st32(m, sp_va + 0x1cu, m_ld32(m, arg + 0x40u));
        m_st64(m, sp_va + 0x20u, (uint64_t)ctx);
        m_st64(m, sp_va + 0x28u, 0ull);
        uint32_t sc_vt4 = m_ldp32(m, sc_cb);
        c->x[0] = (uint64_t)sc_cb;
        c->x[1] = (uint64_t)(sp_va + 0x18u);
        t15_call(c, m_ld64(m, sc_vt4), 0x02aded44ull);
    }

    // 11. Inlined 0x02adbf60(ctx): close active occlusion query if open
    if (m_ld64(m, ctx + 0x1b8u) != 0ull) {
        uint32_t dctx_end = m_ldp32(m, ctx + 0x18u);
        c->x[0] = m_ld64(m, dctx_end + 0xc0u);
        c->x[1] = 1ull;
        T15_CALL_NVN_REN_EN(c, 0x02adbf94ull);
        m_st64(m, ctx + 0x1b8u, 0ull);
    }

    c->sp = saved_sp;
}

// ============================================================================
// Registration table
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t15_draw_table[] = {
    { 0x02adea80u, hle_game_02adea80, "game_02adea80_gsys_ModelScene_draw" },
    { 0x02adbfb0u, hle_game_02adbfb0, "game_02adbfb0_gsys_ModelDrawContext_setOcclusionQuery" },
    { 0x02adc100u, hle_game_02adc100, "game_02adc100_gsys_ModelDrawContext_applyRenderMode" },
    { 0x02adc220u, hle_game_02adc220, "game_02adc220_gsys_ModelDrawContext_applyMaterialState" },
};

const uint32_t g_game_hot_hle_t15_draw_count = (uint32_t)(
    sizeof(g_game_hot_hle_t15_draw_table) / sizeof(g_game_hot_hle_t15_draw_table[0]));

const GameHotHleEntry *game_hot_hle_t15_draw_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = g_game_hot_hle_t15_draw_count;
    }
    return g_game_hot_hle_t15_draw_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t15_draw_register(void) {
    s_va_nvnSetRenderEnable = (uint32_t)hle_register(
        "nvnCommandBufferSetRenderEnable", hle_nvnCommandBufferSetRenderEnable);

    s_fn_nvnSetRenderEnableCond = nvn_lookup_proc("nvnCommandBufferSetRenderEnableConditional");
    if (s_fn_nvnSetRenderEnableCond) {
        s_va_nvnSetRenderEnableCond = (uint32_t)hle_register(
            "nvnCommandBufferSetRenderEnableConditional", s_fn_nvnSetRenderEnableCond);
    }

    s_fn_nvnSetLineWidth = nvn_lookup_proc("nvnCommandBufferSetLineWidth");
    if (s_fn_nvnSetLineWidth) {
        s_va_nvnSetLineWidth = (uint32_t)hle_register(
            "nvnCommandBufferSetLineWidth", s_fn_nvnSetLineWidth);
    }

    s_fn_nvnSetPointSize = nvn_lookup_proc("nvnCommandBufferSetPointSize");
    if (s_fn_nvnSetPointSize) {
        s_va_nvnSetPointSize = (uint32_t)hle_register(
            "nvnCommandBufferSetPointSize", s_fn_nvnSetPointSize);
    }

    s_fn_nvnBufferGetAddress = nvn_lookup_proc("nvnBufferGetAddress");
    if (s_fn_nvnBufferGetAddress) {
        s_va_nvnBufferGetAddress = (uint32_t)hle_register(
            "nvnBufferGetAddress", s_fn_nvnBufferGetAddress);
    }
    s_t15_lw_ps_direct = 0u;

    for (uint32_t i = 0u; i < g_game_hot_hle_t15_draw_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t15_draw_table[i].guest_pc,
                     g_game_hot_hle_t15_draw_table[i].fn,
                     g_game_hot_hle_t15_draw_table[i].name);
    }
}
#endif
