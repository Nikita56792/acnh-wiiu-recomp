// Native C HLE implementations of Tier-12 (Wave 17) ACNH v1.0.0 NVN Draw/State/RT/UBO/Tex Bridge hotspots.
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// All guest atomics delegate to out-of-line ldx32/stx32 in cpu_atomics.c -> ZERO lwarx/stwcx. emitted in this TU.
// All hot NVN calls bypass indirect rt_dispatch and call internal runtime/nvn C functions directly after a
// 1-instruction expected-VA verification (falling back cleanly to rt_dispatch/guest_call if hooked or overridden).
// All callee-saved guest registers (x[19]..x[29], x[30], sp) are strictly preserved across every call.
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle_t12_nvn.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "nvn.h"
#include "rt.h"
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Common endian-safe memory, atomic, and direct-NVN bridge helpers
// ============================================================================

ACNH_ALWAYS_INLINE uint8_t  m_ld8(const uint8_t *m, uint32_t a)   { return le_ld8(m + a); }
ACNH_ALWAYS_INLINE uint16_t m_ld16(const uint8_t *m, uint32_t a)  { return le_ld16(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ld32(const uint8_t *m, uint32_t a)  { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE uint64_t m_ld64(const uint8_t *m, uint32_t a)  { return le_ld64(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ldp32(const uint8_t *m, uint32_t a) { return le_ld32(m + a); }

ACNH_ALWAYS_INLINE void m_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32(m + a, v); }
ACNH_ALWAYS_INLINE void m_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64(m + a, v); }

// Fast guest call preserving caller's LR (c->x[30]) while setting the exact AArch64 return address.
ACNH_ALWAYS_INLINE void t12_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

// Out-of-line ldx32/stx32 atomic RMWs (ZERO raw lwarx/stwcx. emitted in this TU).
static inline uint32_t t12_atomic_or32(Cpu *c, uint32_t a, uint32_t bits) {
#ifdef GAME_HOT_HLE_STANDALONE
    uint32_t old = m_ld32(c->mem, a);
    m_st32(c->mem, a, old | bits);
    return old;
#else
    uint32_t old;
    do {
        old = (uint32_t)ldx32(c, (uint64_t)a);
    } while (stx32(c, (uint64_t)a, (uint64_t)(old | bits)) != 0u);
    return old;
#endif
}

static inline void t12_atomic_store0_32(Cpu *c, uint32_t a) {
#ifdef GAME_HOT_HLE_STANDALONE
    m_st32(c->mem, a, 0u);
#else
    do {
        (void)ldx32(c, (uint64_t)a);
    } while (stx32(c, (uint64_t)a, 0ull) != 0u);
#endif
}

// Exact signed division by 1,000,000 matching ARM64 smulh(..., 0x431bde82d7b634db) >> 18 + signbit.
static uint64_t t12_compute_sleep_ticks(const uint8_t *m) {
    uint32_t slot = m_ldp32(m, 0x042d1150u);
    int64_t  val  = (int64_t)m_ld64(m, slot);
    return (uint64_t)(val / 1000000ll);
}

// Inlined agl::driver::NVNtexture_ slot address lookup (shared by 0x029cc5a0, 0x029ca240, 0x029ca4a0).
ACNH_ALWAYS_INLINE uint32_t t12_driver_slot_addr(const uint8_t *m, uint32_t drv, int32_t slot_id) {
    int64_t  idx   = (int64_t)slot_id - (int64_t)(uint64_t)m_ld16(m, drv + 0x3dau);
    uint32_t count = m_ld32(m, drv + 0x368u);
    uint64_t arr   = m_ld64(m, drv + 0x370u);
    uint64_t elem  = (count > (uint32_t)idx) ? (arr + ((uint64_t)idx << 5)) : arr;
    return (uint32_t)elem;
}

// Inlined 0x029cc5a0: lookup NVNtexture* from agl driver texture slot table.
ACNH_ALWAYS_INLINE uint64_t t12_driver_lookup_tex(const uint8_t *m, int32_t slot_id) {
    uint32_t drv_slot = m_ldp32(m, 0x0430dda0u);
    uint32_t drv      = m_ldp32(m, drv_slot);
    uint32_t elem     = t12_driver_slot_addr(m, drv, slot_id);
    return m_ld64(m, elem + 0x18u);
}

// ============================================================================
// Direct NVN C bridge dispatch (cached expected HLE_BASE VAs from hle_register)
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE

#define T12_NVN_PROCS(X) \
    X(nvnCommandBufferSetRenderTargets) \
    X(nvnCommandBufferSetRenderEnable) \
    X(nvnCommandBufferBindTexture) \
    X(nvnCommandBufferBarrier) \
    X(nvnCommandBufferBindUniformBuffer) \
    X(nvnCommandBufferCallCommands) \
    X(nvnCommandBufferBindBlendState) \
    X(nvnCommandBufferBindColorState) \
    X(nvnCommandBufferSetBlendColor) \
    X(nvnCommandBufferBindChannelMaskState) \
    X(nvnCommandBufferBindDepthStencilState) \
    X(nvnCommandBufferSetStencilValueMask) \
    X(nvnCommandBufferSetStencilMask) \
    X(nvnCommandBufferSetStencilRef) \
    X(nvnCommandBufferBindPolygonState) \
    X(nvnCommandBufferSetPolygonOffsetClamp) \
    X(nvnCommandBufferSetDepthClamp) \
    X(nvnDeviceGetTextureHandle) \
    X(nvnTextureViewSetFormat) \
    X(nvnBlendStateSetDefaults) \
    X(nvnBlendStateSetBlendTarget) \
    X(nvnBlendStateSetBlendFunc) \
    X(nvnBlendStateSetBlendEquation) \
    X(nvnColorStateSetDefaults) \
    X(nvnColorStateSetBlendEnable) \
    X(nvnColorStateSetLogicOp) \
    X(nvnChannelMaskStateSetChannelMask) \
    X(nvnDepthStencilStateSetDepthTestEnable) \
    X(nvnDepthStencilStateSetDepthWriteEnable) \
    X(nvnDepthStencilStateSetDepthFunc) \
    X(nvnDepthStencilStateSetStencilTestEnable) \
    X(nvnDepthStencilStateSetStencilFunc) \
    X(nvnDepthStencilStateSetStencilOp) \
    X(nvnPolygonStateSetCullFace) \
    X(nvnPolygonStateSetFrontFace) \
    X(nvnPolygonStateSetPolygonMode) \
    X(nvnPolygonStateSetPolygonOffsetEnables)

#define T12_DECL_VA(name) static uint32_t s_va_##name = 0u;
T12_NVN_PROCS(T12_DECL_VA)
#undef T12_DECL_VA

ACNH_ALWAYS_INLINE void t12_call_nvn_direct(Cpu *c, uint32_t got_va, uint32_t expected_va,
                                            HostFn direct_fn, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t slot_va = m_ldp32(m, got_va);
    uint64_t fn_va   = m_ld64(m, slot_va);
    if (__builtin_expect(fn_va == (uint64_t)expected_va && expected_va != 0u, 1)) {
        direct_fn(c);
        return;
    }
    t12_call(c, fn_va, ret_lr);
}

#define T12_CALL_NVN(c, got_va, proc_name, ret_lr) \
    t12_call_nvn_direct((c), (got_va), s_va_##proc_name, hle_##proc_name, (ret_lr))

#else

ACNH_ALWAYS_INLINE void t12_call_nvn_standalone(Cpu *c, uint32_t got_va, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t slot_va = m_ldp32(m, got_va);
    uint64_t fn_va   = m_ld64(m, slot_va);
    t12_call(c, fn_va, ret_lr);
}

#define T12_CALL_NVN(c, got_va, proc_name, ret_lr) \
    t12_call_nvn_standalone((c), (got_va), (ret_lr))

#endif

// ============================================================================
// 1. 0x029d03f0: agl::RenderBuffer::bind (222 insns)
//    - Inlines 0x029c3560, 0x029cc5a0, skips 0x029ca200 (1-insn ret)
//    - Fast-paths 0x029ca240 / 0x029ca4a0 when retail debug bits 6/7 == 0
//    - Inlines 0x029ca210 + direct C hle_nvnCommandBufferSetRenderTargets
// ============================================================================

static void t12_rt_sync_dirty_cold(Cpu *c, uint64_t rt, uint32_t flag_va, uint32_t old_w1,
                                   uint64_t vtbl_ret_lr, uint64_t sleep_ret_lr) {
    const uint8_t *m = c->mem;
    if ((old_w1 & 0x80000000u) == 0u) {
        uint32_t vt = m_ldp32(m, (uint32_t)rt);
        uint64_t fn = m_ld64(m, vt + 0x18u);
        c->x[0] = rt;
        c->x[1] = (uint64_t)old_w1;
        t12_call(c, fn, vtbl_ret_lr);
    } else {
        uint64_t ticks = t12_compute_sleep_ticks(m);
        while ((m_ld32(m, flag_va) & 0x80000000u) != 0u) {
            c->x[0] = ticks;
            t12_call(c, 0x029a2f90ull, sleep_ret_lr);
        }
    }
}

ACNH_HOT void hle_game_029d03f0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t rb_u64   = c->x[0];
    uint32_t rb       = (uint32_t)rb_u64;
    uint32_t draw_ctx = (uint32_t)c->x[1];
    uint32_t flags16  = (uint32_t)c->x[2] & 0xffffu;

    // Inlined 0x029c3560(draw_ctx, rb): store current RenderBuffer* at [draw_ctx + 0xf8]
    m_st64(m, draw_ctx + 0xf8u, rb_u64);

    // Exact guest stack frame matching 0x029d03f0 (0x60 + 0x1e0 = 0x240 bytes)
    uint64_t sp_orig = c->sp;
    uint32_t x29     = (uint32_t)(sp_orig - 0x10ull);
    uint32_t sp_cur  = (uint32_t)(sp_orig - 0x240ull);
    c->sp = (uint64_t)sp_cur;

    // Zero [x29 - 0xe8 .. x29 - 0x58) (color_views[8], depth_view, colors[8], depth_tex)
    memset(m + (x29 - 0xe8u), 0, 0x90u);

    uint32_t colors_ga = x29 - 0xa0u;
    uint32_t views_ga  = x29 - 0xe8u;
    uint32_t tmp_views = sp_cur + 8u;
    uint32_t num_colors = 0u;

    for (uint32_t i = 0u; i < 8u; i++) {
        uint64_t rt = m_ld64(m, rb + 0x20u + i * 8u);
        if (rt == 0ull) continue;

        uint32_t rt32 = (uint32_t)rt;
        uint64_t tex  = t12_driver_lookup_tex(m, (int32_t)m_ld32(m, rt32 + 0x58u));
        m_st64(m, colors_ga + i * 8u, tex);

        uint32_t flag_va = rt32 + 0xd0u;
        uint32_t old_w1  = t12_atomic_or32(c, flag_va, 0x80000000u);
        if (__builtin_expect((old_w1 & 0x7fffffffu) != 0u, 0)) {
            t12_rt_sync_dirty_cold(c, rt, flag_va, old_w1, 0x029d04e0ull, 0x029d04ecull);
        }
        t12_atomic_store0_32(c, flag_va);

        uint64_t view_va = rt + 0xa8ull;
        m_st64(m, views_ga + i * 8u, view_va);

        if (__builtin_expect((flags16 & (1u << i)) != 0u, 0)) {
            uint32_t tv = tmp_views + i * 0x28u;
            memcpy(m + tv, m + (rt32 + 0xa8u), 0x28u);
            if (m_ld16(m, rt32 + 0xa0u) == 0x1du) {
                c->x[0] = (uint64_t)tv;
                c->x[1] = 0x38ull;
                T12_CALL_NVN(c, 0x04318210u, nvnTextureViewSetFormat, 0x029d055cull);
            }
            m_st64(m, views_ga + i * 8u, (uint64_t)tv);
        }
        num_colors = i + 1u;
    }

    uint64_t drt = m_ld64(m, rb + 0x60u);
    if (drt != 0ull) {
        uint32_t drt32 = (uint32_t)drt;
        uint64_t dtex  = t12_driver_lookup_tex(m, (int32_t)m_ld32(m, drt32 + 0x58u));
        m_st64(m, x29 - 0x60u, dtex);

        drt   = m_ld64(m, rb + 0x60u);
        drt32 = (uint32_t)drt;
        uint32_t flag_va = drt32 + 0xd0u;
        uint32_t old_w1  = t12_atomic_or32(c, flag_va, 0x80000000u);
        if (__builtin_expect((old_w1 & 0x7fffffffu) != 0u, 0)) {
            t12_rt_sync_dirty_cold(c, drt, flag_va, old_w1, 0x029d05c4ull, 0x029d05d0ull);
        }
        t12_atomic_store0_32(c, flag_va);
        m_st64(m, x29 - 0xa8u, drt + 0xa8ull);
    }

    // Direct C call to nvnCommandBufferSetRenderTargets
    c->x[0] = m_ld64(m, draw_ctx + 0xc0u);
    c->x[1] = (uint64_t)num_colors;
    c->x[2] = (uint64_t)colors_ga;
    c->x[3] = (uint64_t)views_ga;
    c->x[4] = m_ld64(m, x29 - 0x60u);
    c->x[5] = m_ld64(m, x29 - 0xa8u);
    T12_CALL_NVN(c, 0x04317bd8u, nvnCommandBufferSetRenderTargets, 0x029d061cull);

    // 0x029ca200 is a 1-instruction `ret` (no-op) — skipped.

    // Post-bind slot marking: fast-path 0x029ca240 (color 0..7) & 0x029ca4a0 (depth)
    // when retail debug bits 6/7 of [driver + 0x5c8] == 0; exact fallback otherwise.
    static const uint32_t k_color_ret_lrs[8] = {
        0x029d0648u, 0x029d0664u, 0x029d0680u, 0x029d069cu,
        0x029d06b8u, 0x029d06d4u, 0x029d06f0u, 0x029d070cu
    };
    uint32_t drv_slot = m_ldp32(m, 0x0430dda0u);
    uint32_t w21_or   = 0u;

    for (uint32_t i = 0u; i < 8u; i++) {
        uint64_t crt = m_ld64(m, rb + 0x20u + i * 8u);
        if (crt == 0ull) continue;
        uint64_t drv = m_ld64(m, drv_slot);
        if (__builtin_expect((m_ld32(m, (uint32_t)drv + 0x5c8u) & (1u << 6)) == 0u, 1)) {
            uint32_t elem = t12_driver_slot_addr(m, (uint32_t)drv, (int32_t)m_ld32(m, (uint32_t)crt + 0x58u));
            (void)t12_atomic_or32(c, elem + 4u, 2u);
        } else {
            c->x[0] = drv;
            c->x[1] = (uint64_t)draw_ctx;
            c->x[2] = (uint64_t)i;
            c->x[3] = crt;
            t12_call(c, 0x029ca240ull, (uint64_t)k_color_ret_lrs[i]);
            w21_or |= (uint32_t)c->x[0];
        }
    }

    drt = m_ld64(m, rb + 0x60u);
    if (drt != 0ull) {
        uint64_t drv = m_ld64(m, drv_slot);
        if (__builtin_expect((m_ld32(m, (uint32_t)drv + 0x5c8u) & (1u << 7)) == 0u, 1)) {
            uint32_t elem = t12_driver_slot_addr(m, (uint32_t)drv, (int32_t)m_ld32(m, (uint32_t)drt + 0x58u));
            (void)t12_atomic_or32(c, elem + 4u, 2u);
        } else {
            c->x[0] = drv;
            c->x[1] = (uint64_t)draw_ctx;
            c->x[2] = drt;
            t12_call(c, 0x029ca4a0ull, 0x029d0724ull);
            w21_or |= (uint32_t)c->x[0];
        }
    }

    // Inlined 0x029ca210(drv, draw_ctx, w21_or & 1)
    if (__builtin_expect((w21_or & 1u) != 0u, 0)) {
        uint32_t drv = m_ldp32(m, drv_slot);
        if ((m_ld32(m, drv + 0x5c8u) & 0x300000u) == 0x100000u) {
            c->x[0] = m_ld64(m, draw_ctx + 0xc0u);
            c->x[1] = 1ull;
            T12_CALL_NVN(c, 0x043188b8u, nvnCommandBufferSetRenderEnable, 0x029d0738ull);
        }
    }

    c->sp = sp_orig;
}

// ============================================================================
// 2 & 3. 0x029ca700 + 0x029d9dc0 (agl::TextureSampler::activate)
//    - Direct C hle_nvnDeviceGetTextureHandle + hle_nvnCommandBufferBindTexture
//    - Inlines 0x029c3690 + 0x029c35e0 (with direct C hle_nvnCommandBufferBarrier)
// ============================================================================

ACNH_ALWAYS_INLINE void t12_activate_tex_impl(Cpu *c, uint32_t driver, uint32_t draw_ctx,
                                              uint32_t loc, uint32_t tex_slot_ptr,
                                              uint32_t smp_slot_ptr) {
    uint8_t *m = c->mem;

    uint32_t tex_id = m_ld32(m, tex_slot_ptr);
    if (__builtin_expect(tex_id == 0xffffffffu, 0)) return;

    int32_t smp_id_s = (int32_t)(int16_t)m_ld16(m, smp_slot_ptr);
    if (__builtin_expect(smp_id_s == -1, 0)) return;

    // nvnDeviceGetTextureHandle(dev, tex_id, smp_id)
    uint32_t dev_mgr_slot = m_ldp32(m, 0x042e7ad8u);
    uint32_t dev_mgr      = m_ldp32(m, dev_mgr_slot);
    c->x[0] = m_ld64(m, dev_mgr + 0x30u);
    c->x[1] = (uint64_t)tex_id;
    c->x[2] = (uint64_t)(uint32_t)smp_id_s;
    T12_CALL_NVN(c, 0x04317c80u, nvnDeviceGetTextureHandle, 0x029ca760ull);
    uint64_t handle = c->x[0];

    uint64_t cmdbuf     = m_ld64(m, draw_ctx + 0xc0u);
    uint32_t stage_mask = 0u;

    int32_t s0 = (int32_t)(int8_t)m_ld8(m, loc + 0u);
    if (s0 != -1) {
        c->x[0] = cmdbuf;
        c->x[1] = 0ull;
        c->x[2] = (uint64_t)(uint32_t)s0;
        c->x[3] = handle;
        T12_CALL_NVN(c, 0x04317c88u, nvnCommandBufferBindTexture, 0x029ca790ull);
        stage_mask = 1u;
    }

    int32_t s1 = (int32_t)(int8_t)m_ld8(m, loc + 1u);
    if (s1 != -1) {
        c->x[0] = cmdbuf;
        c->x[1] = 1ull;
        c->x[2] = (uint64_t)(uint32_t)s1;
        c->x[3] = handle;
        T12_CALL_NVN(c, 0x04317c88u, nvnCommandBufferBindTexture, 0x029ca7bcull);
        stage_mask |= 2u;
    }

    int32_t s2 = (int32_t)(int8_t)m_ld8(m, loc + 2u);
    if (s2 != -1) {
        c->x[0] = cmdbuf;
        c->x[1] = 2ull;
        c->x[2] = (uint64_t)(uint32_t)s2;
        c->x[3] = handle;
        T12_CALL_NVN(c, 0x04317c88u, nvnCommandBufferBindTexture, 0x029ca7e8ull);
        stage_mask |= 4u;
    }

    int32_t s3 = (int32_t)(int8_t)m_ld8(m, loc + 3u);
    if (s3 != -1) {
        c->x[0] = cmdbuf;
        c->x[1] = 5ull;
        c->x[2] = (uint64_t)(uint32_t)s3;
        c->x[3] = handle;
        T12_CALL_NVN(c, 0x04317c88u, nvnCommandBufferBindTexture, 0x029ca814ull);
        stage_mask |= 8u;
    }

    if (stage_mask != 0u && (m_ld8(m, driver + 0x5c8u) & (1u << 3)) == 0u) {
        // Inlined 0x029c3690(draw_ctx, stage_mask, tex_slot_ptr)
        uint32_t cur_tex_id = m_ld32(m, tex_slot_ptr);
        uint64_t dirty_bits = m_ld64(m, draw_ctx + 0x108u);
        if (__builtin_expect((dirty_bits & (1ull << (cur_tex_id & 63u))) != 0ull, 0)) {
            // Inlined 0x029c35e0(draw_ctx, stage_mask) + 0x029ca6e0
            uint32_t w8  = ((stage_mask & 5u) != 0u ? 1u : 0u) | (stage_mask & 2u);
            uint32_t w9  = (stage_mask >> 1) & 4u;
            if ((w8 | w9) != 0u) {
                uint32_t w21      = w8 | (w9 << 1);
                uint32_t drv_slot = m_ldp32(m, 0x0430dda0u);
                uint32_t drv2     = m_ldp32(m, drv_slot);
                uint32_t b_extra  = (m_ld8(m, drv2 + 0x320u) & 2u) ? 0x110u : 0x10u;
                c->x[0] = m_ld64(m, draw_ctx + 0xc0u);
                c->x[1] = (uint64_t)(w21 | b_extra);
                T12_CALL_NVN(c, 0x04317c78u, nvnCommandBufferBarrier, 0x029c3648ull);
                m_st64(m, draw_ctx + 0x108u, 0ull);
            }
        }
    }
}

ACNH_HOT void hle_game_029ca700(Cpu *c) {
    uint32_t driver       = (uint32_t)c->x[0];
    uint32_t draw_ctx     = (uint32_t)c->x[1];
    uint32_t loc          = (uint32_t)c->x[2];
    uint32_t tex_slot_ptr = (uint32_t)c->x[3];
    uint32_t smp_slot_ptr = (uint32_t)c->x[4];
    t12_activate_tex_impl(c, driver, draw_ctx, loc, tex_slot_ptr, smp_slot_ptr);
}

static void t12_tex_sync_dirty_cold(Cpu *c, uint64_t sampler, uint32_t flag_va, uint32_t old_w1) {
    const uint8_t *m = c->mem;
    if ((old_w1 & 0x80000000u) == 0u) {
        c->x[0] = sampler;
        c->x[1] = (uint64_t)old_w1;
        t12_call(c, 0x029d9eb0ull, 0x029d9e14ull);
    } else if ((m_ld32(m, flag_va) & 0x80000000u) != 0u) {
        uint64_t ticks = t12_compute_sleep_ticks(m);
        do {
            c->x[0] = ticks;
            t12_call(c, 0x029a2f90ull, 0x029d9e58ull);
        } while ((m_ld32(m, flag_va) & 0x80000000u) != 0u);
    }
}

ACNH_HOT void hle_game_029d9dc0(Cpu *c) {
    const uint8_t *m   = c->mem;
    uint64_t sampler   = c->x[0];
    uint32_t draw_ctx  = (uint32_t)c->x[1];
    uint32_t loc       = (uint32_t)c->x[2];

    if (m_ld32(m, loc) == 0xffffffffu) {
        c->x[0] = 0ull;
        return;
    }

    uint32_t smp32   = (uint32_t)sampler;
    uint32_t flag_va = smp32 + 0xd4u;
    uint32_t old_w1  = t12_atomic_or32(c, flag_va, 0x80000000u);
    if (__builtin_expect((old_w1 & 0x7fffffffu) != 0u, 0)) {
        t12_tex_sync_dirty_cold(c, sampler, flag_va, old_w1);
    }
    t12_atomic_store0_32(c, flag_va);

    uint32_t drv_slot = m_ldp32(m, 0x0430dda0u);
    uint32_t driver   = m_ldp32(m, drv_slot);
    t12_activate_tex_impl(c, driver, draw_ctx, loc, smp32 + 0x50u, smp32 + 0xdau);
    c->x[0] = 1ull;
}

// ============================================================================
// 4. 0x01661000: 4-stage UBO binder (78 insns, 73 call sites)
//    - Inlines stage LUT 0x029ca890 ({0, 1, 2, 5})
//    - Fast-paths standard agl::UniformBlock::bindBuffer (0x029dad40) directly
//      to internal C hle_nvnCommandBufferBindUniformBuffer(c), falling back to
//      t12_call for any custom subclass vtable[+0x40].
// ============================================================================

ACNH_HOT void hle_game_01661000(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t ubo_u64  = c->x[0];
    uint32_t ubo      = (uint32_t)ubo_u64;
    uint32_t draw_ctx = (uint32_t)c->x[1];
    uint32_t gpu_ptr  = (uint32_t)c->x[2];
    uint32_t loc      = (uint32_t)c->x[3];
    uint32_t offset   = (uint32_t)c->x[4];
    uint64_t size     = c->x[5];

    uint32_t loc32 = m_ld32(m, loc);
    if (loc32 == 0xffffffffu) {
        c->x[0] = 0ull;
        return;
    }

    uint64_t gpu_addr = m_ld64(m, gpu_ptr) + (uint64_t)offset;
    uint64_t cmdbuf   = m_ld64(m, draw_ctx + 0xc0u);

    static const uint32_t k_stage_lut[4] = { 0u, 1u, 2u, 5u };
    static const uint32_t k_ret_lrs[4]   = {
        0x01661070u, 0x016610a8u, 0x016610e0u, 0x01661118u
    };

    for (uint32_t i = 0u; i < 4u; i++) {
        uint8_t raw = (i == 0u) ? (uint8_t)loc32 : m_ld8(m, loc + i);
        if (raw == 0xffu) continue;

        int32_t  slot  = (int32_t)(int8_t)raw;
        uint32_t stage = k_stage_lut[i];
        uint32_t vt    = m_ldp32(m, ubo);
        uint64_t fn_va = m_ld64(m, vt + 0x40u);

        if (__builtin_expect(fn_va == 0x029dad40ull, 1)) {
            // Inlined 0x029dad40: tail-call nvnCommandBufferBindUniformBuffer
            c->x[0] = cmdbuf;
            c->x[1] = (uint64_t)stage;
            c->x[2] = (uint64_t)(uint32_t)slot;
            c->x[3] = gpu_addr;
            c->x[4] = size;
            T12_CALL_NVN(c, 0x04317c90u, nvnCommandBufferBindUniformBuffer, (uint64_t)k_ret_lrs[i]);
        } else {
            c->x[0] = ubo_u64;
            c->x[1] = cmdbuf;
            c->x[2] = (uint64_t)stage;
            c->x[3] = (uint64_t)(uint32_t)slot;
            c->x[4] = gpu_addr;
            c->x[5] = size;
            t12_call(c, fn_va, (uint64_t)k_ret_lrs[i]);
        }
    }

    c->x[0] = 1ull;
}

// ============================================================================
// 5. 0x0166d670: Field prop/model draw-list submission loop (160 insns)
//    - Hoists constant UBO alignment vtable[+0x20] (0x029dad00 -> 0x100) out of loop
//    - Calls hle_game_029d9dc0, hle_game_01661000, and direct C CallCommands
// ============================================================================

ACNH_HOT void hle_game_0166d670(Cpu *c) {
    uint8_t *m       = c->mem;
    uint64_t self_u  = c->x[0];
    uint32_t self    = (uint32_t)self_u;
    uint32_t arg     = (uint32_t)c->x[1];
    uint64_t list_u  = c->x[2];
    uint32_t list    = (uint32_t)list_u;
    uint32_t mat_mgr = (uint32_t)c->x[3];
    uint32_t last_sp = (uint32_t)c->x[4];

    uint32_t arg0     = m_ldp32(m, arg + 0u);
    uint32_t arg1     = m_ldp32(m, arg + 8u);
    uint32_t pass_idx = (uint32_t)m_ld8(m, arg0 + 0x21u);
    uint32_t mat_idx  = (uint32_t)m_ld16(m, arg1 + 0x16u);

    uint32_t arr_cnt   = m_ld32(m, mat_mgr + 0x498u);
    uint64_t arr_ptr   = m_ld64(m, mat_mgr + 0x4a0u);
    uint32_t mat_entry = (uint32_t)((arr_cnt > mat_idx)
        ? (arr_ptr + (uint64_t)mat_idx * 0x108ull)
        : arr_ptr);

    uint32_t sub_base  = mat_entry + 8u;
    uint32_t sub_entry = (pass_idx < 0x10u) ? (sub_base + (pass_idx << 4)) : sub_base;

    uint64_t first_node = m_ld64(m, list + 8u);
    if (first_node == list_u) return;

    // Reserve exact 0xb0-byte frame on guest stack so [sp + 0x48] is valid for 0x01661000 / nested calls
    uint64_t sp_orig  = c->sp;
    uint32_t sp_cur   = (uint32_t)(sp_orig - 0xb0ull);
    c->sp = (uint64_t)sp_cur;

    uint64_t tex_locs_ptr = m_ld64(m, sub_entry + 8u);
    int64_t  list_off     = (int64_t)(int32_t)m_ld32(m, list + 0x14u);
    uint64_t ubo_obj      = self_u + 0x4e8ull;
    uint64_t end_elem     = list_u - (uint64_t)list_off;
    uint64_t cur_elem     = first_node - (uint64_t)list_off;

    // Hoisted constant UBO alignment cache (re-validated if vtable changes)
    uint64_t cached_vt   = 0ull;
    bool     cached_0100 = false;

    do {
        uint32_t cur32 = (uint32_t)cur_elem;

        if (pass_idx < 3u) {
            if ((m_ld8(m, cur32 + 0x18u) & (1u << 6)) == 0u) goto next_elem;
        } else if (pass_idx == 9u) {
            if ((m_ld8(m, cur32 + 0x18u) & (1u << 7)) == 0u) goto next_elem;
        }

        if (m_ld8(m, mat_entry + 4u) != 0u) {
            if (m_ld8(m, cur32 + 0x2cu) == 0u) goto next_elem;
        }

        if (tex_locs_ptr != 0ull) {
            uint64_t sampler = m_ld64(m, cur32 + 0x30u);
            if (m_ld64(m, last_sp) != sampler) {
                m_st64(m, last_sp, sampler);
                uint32_t n_locs = m_ld32(m, sub_entry);
                if (n_locs != 0u) {
                    uint32_t loc_p = m_ldp32(m, sub_entry + 8u);
                    for (uint32_t k = 0u; k < n_locs; k++, loc_p += 4u) {
                        if (m_ld32(m, loc_p) != 0xffffffffu) {
                            uint32_t d0 = m_ldp32(m, arg);
                            c->x[0] = sampler;
                            c->x[1] = m_ld64(m, d0 + 0x18u);
                            c->x[2] = (uint64_t)loc_p;
                            c->x[3] = 0xffffffffull;
                            c->x[4] = 0ull;
                            hle_game_029d9dc0(c);
                        }
                    }
                }
            }
        }

        // UBO offset calculation + 4-stage UBO bind (hle_game_01661000)
        {
            uint32_t p10          = m_ldp32(m, arg + 0x10u);
            uint64_t ubo_loc      = m_ld64(m, p10 + 8u) + 0xa0ull;
            uint64_t vt           = m_ld64(m, self + 0x4e8u);
            uint32_t d0           = m_ldp32(m, arg);
            int64_t  node_idx     = (int64_t)(int32_t)m_ld32(m, cur32);
            uint32_t b521         = (uint32_t)m_ld8(m, self + 0x521u);
            uint32_t h522         = (uint32_t)m_ld16(m, self + 0x522u);
            uint64_t ubo_base_gpu = m_ld64(m, self + 0x558u);
            uint32_t ubo_size     = m_ld32(m, self + 0x518u);
            uint64_t draw_ctx     = m_ld64(m, d0 + 0x18u);
            uint64_t x28          = (uint64_t)h522 * (uint64_t)b521 + (uint64_t)node_idx;

            if (__builtin_expect(vt != cached_vt, 0)) {
                cached_vt   = vt;
                cached_0100 = (m_ld64(m, (uint32_t)vt + 0x20u) == 0x029dad00ull);
            }

            uint32_t stride;
            if (__builtin_expect(cached_0100, 1)) {
                stride = (ubo_size + 0xffu) & ~0xffu;
            } else {
                c->x[0] = ubo_obj;
                t12_call(c, m_ld64(m, (uint32_t)vt + 0x20u), 0x0166d7f0ull);
                uint32_t w23 = ubo_size + (uint32_t)c->x[0] - 1u;
                uint64_t vt2 = m_ld64(m, self + 0x4e8u);
                c->x[0] = ubo_obj;
                t12_call(c, m_ld64(m, (uint32_t)vt2 + 0x20u), 0x0166d808ull);
                stride = w23 & (0u - (uint32_t)c->x[0]);
            }

            uint64_t gpu_addr = (uint64_t)stride * x28 + ubo_base_gpu;
            m_st64(m, sp_cur + 0x48u, gpu_addr);

            uint32_t ubo_size2 = m_ld32(m, self + 0x518u);
            c->x[0] = ubo_obj;
            c->x[1] = draw_ctx;
            c->x[2] = (uint64_t)(sp_cur + 0x48u);
            c->x[3] = ubo_loc;
            c->x[4] = 0ull;
            c->x[5] = (uint64_t)ubo_size2;
            hle_game_01661000(c);
        }

        // Draw submission: fast path nvnCommandBufferCallCommands vs slow path 0x02953320
        {
            uint32_t x9        = m_ldp32(m, arg + 0u);
            uint32_t x8        = m_ldp32(m, arg + 8u);
            uint32_t shape_mgr = m_ldp32(m, x8 + 0x20u);
            int64_t  shape_idx = (int64_t)(int32_t)m_ld32(m, arg + 0x18u);

            bool use_call_cmd = false;
            uint64_t dl_entry = 0ull;
            if ((m_ld8(m, x9 + 0x36u) & (1u << 5)) != 0u) {
                uint64_t dl_arr = m_ld64(m, shape_mgr + 0xe10u);
                dl_entry = dl_arr + (uint64_t)shape_idx * 0x260ull;
                if ((m_ld8(m, (uint32_t)dl_entry + 0x258u) & 1u) != 0u) {
                    use_call_cmd = true;
                }
            }

            if (__builtin_expect(use_call_cmd, 1)) {
                uint32_t dctx = m_ldp32(m, x9 + 0x18u);
                c->x[0] = m_ld64(m, dctx + 0xc0u);
                c->x[1] = 1ull;
                c->x[2] = dl_entry + 0x250ull;
                T12_CALL_NVN(c, 0x042e71c8u, nvnCommandBufferCallCommands, 0x0166d8b0ull);
            } else {
                uint32_t s8   = m_ldp32(m, shape_mgr + 8u);
                uint64_t s18  = m_ld64(m, s8 + 0x18u);
                uint64_t mesh = s18 + (uint64_t)shape_idx * 0x38ull;
                uint64_t dctx = m_ld64(m, x9 + 0x18u);
                c->x[0] = mesh;
                c->x[1] = dctx + 8ull;
                c->x[2] = 0ull;
                c->x[3] = (uint64_t)m_ld16(m, (uint32_t)mesh + 0x34u);
                c->x[4] = 1ull;
                t12_call(c, 0x02953320ull, 0x0166d884ull);
            }
        }

    next_elem:;
        uint64_t next_link = m_ld64(m, (uint32_t)(cur_elem + (uint64_t)list_off) + 8u);
        cur_elem = next_link - (uint64_t)list_off;
    } while (cur_elem != end_elem);

    c->sp = sp_orig;
}

// ============================================================================
// 6. 0x029a6380: sead::GraphicsContext::apply (294 insns, 240 call sites)
//    All 36 blr NVN state & command-buffer calls go directly to internal C
//    helpers in runtime/nvn/{objects,cmdbuf}.c (with exact fallback if hooked).
// ============================================================================

ACNH_HOT void hle_game_029a6380(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint32_t ctx      = (uint32_t)c->x[0];
    uint32_t draw_ctx = (uint32_t)c->x[1];
    uint64_t cmdbuf   = m_ld64(m, draw_ctx + 0xc0u);

    // Reserve exact 0x90-byte guest stack frame for the 5 NVN state objects:
    //   sp+0x28: NVNblendState        sp+0x18: NVNcolorState
    //   sp+0x20: NVNchannelMaskState  sp+0x10: NVNdepthStencilState
    //   sp+0x08: NVNpolygonState
    uint64_t sp_orig = c->sp;
    uint32_t sp_cur  = (uint32_t)(sp_orig - 0x90ull);
    c->sp = (uint64_t)sp_cur;

    uint64_t st_blend = (uint64_t)(sp_cur + 0x28u);
    uint64_t st_color = (uint64_t)(sp_cur + 0x18u);
    uint64_t st_cmask = (uint64_t)(sp_cur + 0x20u);
    uint64_t st_ds    = (uint64_t)(sp_cur + 0x10u);
    uint64_t st_poly  = (uint64_t)(sp_cur + 0x08u);

    // 1. Blend & Color defaults
    c->x[0] = st_blend;
    T12_CALL_NVN(c, 0x04318458u, nvnBlendStateSetDefaults, 0x029a63bcull);

    c->x[0] = st_color;
    T12_CALL_NVN(c, 0x043184d0u, nvnColorStateSetDefaults, 0x029a63d0ull);

    // 2. Per-target blend states (targets 0..7 enabled in [ctx + 4])
    uint32_t blend_mask = m_ld32(m, ctx + 4u);
    if (blend_mask != 0u) {
        for (uint32_t t = 0u; t < 8u; t++) {
            uint32_t cur_mask = (t == 0u) ? blend_mask : m_ld32(m, ctx + 4u);
            if ((cur_mask & (1u << t)) == 0u) continue;

            c->x[0] = st_color;
            c->x[1] = (uint64_t)t;
            c->x[2] = 1ull;
            T12_CALL_NVN(c, 0x043184d8u, nvnColorStateSetBlendEnable, 0x029a6448ull);

            c->x[0] = st_blend;
            c->x[1] = (uint64_t)t;
            T12_CALL_NVN(c, 0x04318460u, nvnBlendStateSetBlendTarget, 0x029a6458ull);

            uint32_t b = ctx + t * 6u;
            c->x[0] = st_blend;
            c->x[1] = (uint64_t)m_ld8(m, b + 0x28u);
            c->x[2] = (uint64_t)m_ld8(m, b + 0x2au);
            c->x[3] = (uint64_t)m_ld8(m, b + 0x29u);
            c->x[4] = (uint64_t)m_ld8(m, b + 0x2bu);
            T12_CALL_NVN(c, 0x04318468u, nvnBlendStateSetBlendFunc, 0x029a6478ull);

            c->x[0] = st_blend;
            c->x[1] = (uint64_t)m_ld8(m, b + 0x2cu);
            c->x[2] = (uint64_t)m_ld8(m, b + 0x2du);
            T12_CALL_NVN(c, 0x04318470u, nvnBlendStateSetBlendEquation, 0x029a648cull);

            c->x[0] = cmdbuf;
            c->x[1] = st_blend;
            T12_CALL_NVN(c, 0x04317b78u, nvnCommandBufferBindBlendState, 0x029a649cull);
        }
    }

    // 3. Color state + blend color
    c->x[0] = st_color;
    c->x[1] = 3ull;
    T12_CALL_NVN(c, 0x043184e0u, nvnColorStateSetLogicOp, 0x029a64c0ull);

    c->x[0] = cmdbuf;
    c->x[1] = st_color;
    T12_CALL_NVN(c, 0x04317b88u, nvnCommandBufferBindColorState, 0x029a64d8ull);

    c->x[0] = cmdbuf;
    c->x[1] = (uint64_t)(ctx + 8u);
    T12_CALL_NVN(c, 0x04317b90u, nvnCommandBufferSetBlendColor, 0x029a64f0ull);

    // 4. Channel masks for targets 0..7
    static const uint32_t k_cmask_ret_lrs[8] = {
        0x029a651cu, 0x029a6540u, 0x029a6564u, 0x029a6588u,
        0x029a65acu, 0x029a65d0u, 0x029a65f4u, 0x029a6618u
    };
    for (uint32_t t = 0u; t < 8u; t++) {
        uint32_t nib = (m_ld32(m, ctx + 0x1cu) >> (t * 4u)) & 0xfu;
        c->x[0] = st_cmask;
        c->x[1] = (uint64_t)t;
        c->x[2] = (uint64_t)((nib >> 0) & 1u);
        c->x[3] = (uint64_t)((nib >> 1) & 1u);
        c->x[4] = (uint64_t)((nib >> 2) & 1u);
        c->x[5] = (uint64_t)((nib >> 3) & 1u);
        T12_CALL_NVN(c, 0x04318510u, nvnChannelMaskStateSetChannelMask, (uint64_t)k_cmask_ret_lrs[t]);
    }

    c->x[0] = cmdbuf;
    c->x[1] = st_cmask;
    T12_CALL_NVN(c, 0x04317b80u, nvnCommandBufferBindChannelMaskState, 0x029a6630ull);

    // 5. Depth-stencil state
    c->x[0] = st_ds;
    c->x[1] = (uint64_t)m_ld8(m, ctx + 0x00u);
    T12_CALL_NVN(c, 0x04318608u, nvnDepthStencilStateSetDepthTestEnable, 0x029a6648ull);

    c->x[0] = st_ds;
    c->x[1] = (uint64_t)m_ld8(m, ctx + 0x01u);
    T12_CALL_NVN(c, 0x04318610u, nvnDepthStencilStateSetDepthWriteEnable, 0x029a6660ull);

    c->x[0] = st_ds;
    c->x[1] = (uint64_t)m_ld8(m, ctx + 0x64u);
    T12_CALL_NVN(c, 0x04318618u, nvnDepthStencilStateSetDepthFunc, 0x029a6678ull);

    c->x[0] = st_ds;
    c->x[1] = (uint64_t)m_ld8(m, ctx + 0x03u);
    T12_CALL_NVN(c, 0x04318620u, nvnDepthStencilStateSetStencilTestEnable, 0x029a6690ull);

    c->x[0] = st_ds;
    c->x[1] = 3ull;
    c->x[2] = (uint64_t)m_ld8(m, ctx + 0x6au);
    T12_CALL_NVN(c, 0x04318628u, nvnDepthStencilStateSetStencilFunc, 0x029a66acull);

    c->x[0] = st_ds;
    c->x[1] = 3ull;
    c->x[2] = (uint64_t)m_ld8(m, ctx + 0x67u);
    c->x[3] = (uint64_t)m_ld8(m, ctx + 0x68u);
    c->x[4] = (uint64_t)m_ld8(m, ctx + 0x69u);
    T12_CALL_NVN(c, 0x04318630u, nvnDepthStencilStateSetStencilOp, 0x029a66d0ull);

    c->x[0] = cmdbuf;
    c->x[1] = st_ds;
    T12_CALL_NVN(c, 0x04317b98u, nvnCommandBufferBindDepthStencilState, 0x029a66e8ull);

    // 6. Stencil dynamic masks/ref (when stencil enabled)
    if (m_ld8(m, ctx + 0x03u) != 0u) {
        c->x[0] = cmdbuf;
        c->x[1] = 3ull;
        c->x[2] = (uint64_t)m_ld32(m, ctx + 0x24u);
        T12_CALL_NVN(c, 0x04317ba0u, nvnCommandBufferSetStencilValueMask, 0x029a670cull);

        c->x[0] = cmdbuf;
        c->x[1] = 3ull;
        c->x[2] = 0xffull;
        T12_CALL_NVN(c, 0x04317ba8u, nvnCommandBufferSetStencilMask, 0x029a6728ull);

        c->x[0] = cmdbuf;
        c->x[1] = 3ull;
        c->x[2] = (uint64_t)m_ld32(m, ctx + 0x20u);
        T12_CALL_NVN(c, 0x04317bb0u, nvnCommandBufferSetStencilRef, 0x029a6744ull);
    }

    // 7. Polygon state + offset clamp + depth clamp
    c->x[0] = st_poly;
    c->x[1] = (uint64_t)m_ld8(m, ctx + 0x65u);
    T12_CALL_NVN(c, 0x042e7df8u, nvnPolygonStateSetCullFace, 0x029a675cull);

    c->x[0] = st_poly;
    c->x[1] = 1ull;
    T12_CALL_NVN(c, 0x042e7e00u, nvnPolygonStateSetFrontFace, 0x029a6774ull);

    c->x[0] = st_poly;
    c->x[1] = (uint64_t)m_ld8(m, ctx + 0x6bu);
    T12_CALL_NVN(c, 0x042e7e08u, nvnPolygonStateSetPolygonMode, 0x029a678cull);

    c->x[0] = st_poly;
    c->x[1] = (m_ld8(m, ctx + 0x6du) & 1u) ? 7ull : 0ull;
    T12_CALL_NVN(c, 0x042e7e10u, nvnPolygonStateSetPolygonOffsetEnables, 0x029a67acull);

    c->x[0] = cmdbuf;
    c->x[1] = st_poly;
    T12_CALL_NVN(c, 0x042e7e18u, nvnCommandBufferBindPolygonState, 0x029a67c4ull);

    v_set32(&c->v[0], m_ld32(m, ctx + 0x58u));
    v_set32(&c->v[1], m_ld32(m, ctx + 0x5cu));
    v_set32(&c->v[2], m_ld32(m, ctx + 0x60u));
    c->x[0] = cmdbuf;
    T12_CALL_NVN(c, 0x042e7e20u, nvnCommandBufferSetPolygonOffsetClamp, 0x029a67e0ull);

    c->x[0] = cmdbuf;
    c->x[1] = (uint64_t)m_ld8(m, ctx + 0x6eu);
    T12_CALL_NVN(c, 0x04317b68u, nvnCommandBufferSetDepthClamp, 0x029a67f8ull);

    c->sp = sp_orig;
}

// ============================================================================
// Registration table
// ============================================================================

static const GameHotHleEntry g_game_hot_hle_t12_nvn_table[] = {
    { 0x029d03f0u, hle_game_029d03f0, "game_029d03f0_agl_RenderBuffer_bind" },
    { 0x029d9dc0u, hle_game_029d9dc0, "game_029d9dc0_agl_TextureSampler_activate" },
    { 0x029ca700u, hle_game_029ca700, "game_029ca700_agl_NVNtexture_activate" },
    { 0x01661000u, hle_game_01661000, "game_01661000_agl_UniformBlock_bind4" },
    { 0x0166d670u, hle_game_0166d670, "game_0166d670_field_draw_list_submit" },
    { 0x029a6380u, hle_game_029a6380, "game_029a6380_sead_GraphicsContext_apply" },
};

const GameHotHleEntry *game_hot_hle_t12_nvn_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t12_nvn_table) / sizeof(g_game_hot_hle_t12_nvn_table[0]));
    }
    return g_game_hot_hle_t12_nvn_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t12_nvn_register(void) {
    // Cache deterministic HLE_BASE guest VAs for all 37 direct-bridged NVN procedures
#define T12_CACHE_VA(name) s_va_##name = (uint32_t)hle_register(#name, hle_##name);
    T12_NVN_PROCS(T12_CACHE_VA)
#undef T12_CACHE_VA

    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t12_nvn_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
