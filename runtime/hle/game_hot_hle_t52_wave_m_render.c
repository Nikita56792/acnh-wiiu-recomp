// Native C HLE implementations of Tier-52 (Wave M Engineer 2) ACNH v1.0.0
// Render Framework & Layer3D/ShadowMask Leaf Hotspots (6 registered guest PCs,
// 0 duplicates across all runtime/hle/*.c):
//
//   1. 0x02977960: sead::Framework::procDraw_ (direct NVN C bridges + inlined ring resets)
//   2. 0x02b08d40: gsys::ModelSceneView::drawEffectPass (Layer3D Step 5/7 bucket pass;
//                  direct weak calls to hle_game_02b52f80 & hle_game_02b52790)
//   3. 0x02adf330: gsys::ModelSceneView::applyRenderBuffer (11i RT bind + hle_game_029a9960 tailcall)
//   4. 0x02b265b0: gsys::ModelSceneShadow::drawShadowMask (3-cascade shadow mask prep & bind)
//   5. 0x02ab6b80: gsys::ModelUnit virtual dispatch thunk (17L)
//   6. 0x02ae3bf0: gsys::ModelScene empty predicate leaf (2i `return 0`)
//
// Real Wii U (Espresso PPC32-BE) safety contracts:
//   - All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian safe).
//   - Compact 32-bit guest VAs (upper32 == 0 per rt.h) minimize register pressure on PPC32.
//   - FP contraction is disabled (-ffp-contract=off + pragma FP_CONTRACT OFF) for 0-ULP parity.
//   - ZERO lwarx/stwcx., ZERO 64-bit atomics, ZERO __thread/TLS, ZERO undefined weak relocs.
//   - All callee-saved guest registers (x[19]..x[29], x[30], q[8]..q[15], sp) strictly preserved.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "nvn.h"
#include "rt.h"

// Sibling HLE weak fallback bodies (0 undefined weak relocs in RPX; overridden by strong defs at link time)
#define T52_WEAK_FALLBACK(sym, pc_u64) \
    __attribute__((weak)) void sym(Cpu *c) { \
        c->pc = (pc_u64); \
        rt_dispatch(c); \
    }

T52_WEAK_FALLBACK(hle_game_029a9960, 0x029a9960ull)
T52_WEAK_FALLBACK(hle_game_02b52f80, 0x02b52f80ull)
T52_WEAK_FALLBACK(hle_game_02b52790, 0x02b52790ull)
#undef T52_WEAK_FALLBACK

// Direct NVN C bridges are strongly defined in runtime/nvn/{cmdbuf,objects}.c
// and declared in runtime/nvn/nvn.h.
#define T52_NVN_PROCS(X) \
    X(nvnCommandBufferAddCommandMemory) \
    X(nvnCommandBufferAddControlMemory) \
    X(nvnCommandBufferBeginRecording) \
    X(nvnCommandBufferEndRecording) \
    X(nvnCommandBufferReportCounter) \
    X(nvnCommandBufferSetTexturePool) \
    X(nvnCommandBufferSetSamplerPool) \
    X(nvnCommandBufferSetShaderScratchMemory) \
    X(nvnBufferGetAddress)

#define T52_DECL_VA(name) static uint32_t s_t52_va_##name = 0u;
T52_NVN_PROCS(T52_DECL_VA)
#undef T52_DECL_VA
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
ACNH_ALWAYS_INLINE void m_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32(m + a, v); }
ACNH_ALWAYS_INLINE void m_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64(m + a, v); }
ACNH_ALWAYS_INLINE void m_stf32(uint8_t *m, uint32_t a, float v)   { le_stf32(m + a, v); }

ACNH_ALWAYS_INLINE float t52_fneg_s(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof(u));
    u ^= 0x80000000u;
    memcpy(&f, &u, sizeof(f));
    return f;
}

static __attribute__((noinline)) void t52_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

static __attribute__((noinline)) void t52_tailcall(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t52_call_weak(Cpu *c, void (*fn)(Cpu *), uint64_t pc, uint64_t ret_lr) {
    (void)pc;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}

ACNH_ALWAYS_INLINE void t52_tailcall_weak(Cpu *c, void (*fn)(Cpu *), uint64_t pc) {
    (void)pc;
    fn(c);
}

ACNH_ALWAYS_INLINE void t52_call_nvn(Cpu *c, uint32_t got_va, uint32_t expected_va,
                                     HostFn direct_fn, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t slot = m_ldp32(m, got_va);
    uint64_t fn   = m_ld64(m, slot);
    if (__builtin_expect(expected_va != 0u && fn == (uint64_t)expected_va, 1)) {
        direct_fn(c);
        return;
    }
    t52_call(c, fn, ret_lr);
}

#define T52_CALL_WEAK(c, fn, pc, lr)  t52_call_weak((c), (fn), (pc), (lr))
#define T52_TAIL_WEAK(c, fn, pc)      t52_tailcall_weak((c), (fn), (pc))
#define T52_CALL_NVN(c, got, proc, lr) \
    t52_call_nvn((c), (got), s_t52_va_##proc, hle_##proc, (lr))
#else
#define T52_CALL_WEAK(c, fn, pc, lr)  t52_call((c), (pc), (lr))
#define T52_TAIL_WEAK(c, fn, pc)      t52_tailcall((c), (pc))
#define T52_CALL_NVN(c, got, proc, lr) \
    t52_call((c), m_ld64((c)->mem, m_ldp32((c)->mem, (got))), (lr))
#endif

// ============================================================================
// 1. 0x02977960: sead::Framework::procDraw_
//    - Direct NVN C calls for AddCommandMemory, AddControlMemory, BeginRecording,
//      BufferGetAddress, ReportCounter, SetSamplerPool, SetTexturePool,
//      SetShaderScratchMemory, EndRecording.
//    - Inlines the 3 ring-buffer end-of-frame resets (0x029815b0, 0x0297ebb0, 0x0297e740).
// ============================================================================

ACNH_ALWAYS_INLINE void t52_inline_ring_reset(uint8_t *m, uint32_t obj, uint32_t base_off) {
    uint32_t w8 = m_ld32(m, obj + base_off + 0x10u);
    m_st32(m, obj + base_off + 0x0cu, w8);
    uint32_t wa = m_ld32(m, obj + base_off + 0x04u);
    m_st32(m, obj + base_off + 0x10u, wa);
    uint32_t wcap = m_ld32(m, obj + base_off + 0x08u);
    if (wcap > ~w8) {
        uint32_t rem = w8 % wcap;
        m_st32(m, obj + base_off + 0x0cu, rem);
        m_st32(m, obj + base_off + 0x04u, rem);
    }
    m_st8(m, obj + base_off + 0x00u, 0u);
}

ACNH_HOT void hle_game_02977960(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];

    if ((m_ld8(m, self + 0x242u) & 3u) == 1u) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x130ull);
    c->sp = (uint64_t)sp32;

    m_st8(m, self + 0x241u, 0u);
    uint64_t hook_fn = m_ld64(m, self + 0x98u);
    if (hook_fn != 0ull) {
        c->x[0] = 1ull;
        t52_call(c, hook_fn, 0x029779a0ull);
    }

    c->x[0] = (uint64_t)sp32;
    t52_call(c, 0x029820a0ull, 0x029779a8ull);

    uint64_t cb = m_ld64(m, self + 0x188u);
    m_st64(m, sp32 + 0xc0u, cb);

    // nvnCommandBufferAddCommandMemory(cb, pool, 0, cmd_sz)
    c->x[0] = cb;
    c->x[1] = m_ld64(m, self + 0x178u);
    c->x[2] = 0ull;
    c->x[3] = (uint64_t)m_ld32(m, self + 0xc4u);
    T52_CALL_NVN(c, 0x043186e8u, nvnCommandBufferAddCommandMemory, 0x029779ccull);

    // nvnCommandBufferAddControlMemory(cb, ctrl_ptr, ctrl_sz)
    c->x[0] = m_ld64(m, self + 0x188u);
    c->x[1] = m_ld64(m, self + 0x180u);
    c->x[2] = (uint64_t)m_ld32(m, self + 0xc8u);
    T52_CALL_NVN(c, 0x043186f0u, nvnCommandBufferAddControlMemory, 0x029779e4ull);

    // nvnCommandBufferBeginRecording(cb)
    c->x[0] = m_ld64(m, self + 0x188u);
    T52_CALL_NVN(c, 0x04318728u, nvnCommandBufferBeginRecording, 0x029779f8ull);

    uint32_t dev_mgr_slot = m_ldp32(m, 0x042e7ad8u);
    m_st8(m, m_ldp32(m, dev_mgr_slot) + 0x200u, 1u);

    // nvnBufferGetAddress(buf) -> nvnCommandBufferReportCounter(cb, 0x10, addr)
    uint64_t cb2 = m_ld64(m, self + 0x188u);
    c->x[0] = m_ld64(m, self + 0x190u);
    T52_CALL_NVN(c, 0x042e7890u, nvnBufferGetAddress, 0x02977a20ull);
    c->x[2] = c->x[0];
    c->x[0] = cb2;
    c->x[1] = 0x10ull;
    T52_CALL_NVN(c, 0x043188a0u, nvnCommandBufferReportCounter, 0x02977a3cull);

    // nvnCommandBufferSetSamplerPool(cb, dev_mgr + 0x78)
    c->x[0] = m_ld64(m, self + 0x188u);
    c->x[1] = m_ld64(m, dev_mgr_slot) + 0x78ull;
    T52_CALL_NVN(c, 0x04318908u, nvnCommandBufferSetSamplerPool, 0x02977a58ull);

    // nvnCommandBufferSetTexturePool(cb, dev_mgr + 0x58)
    c->x[0] = m_ld64(m, self + 0x188u);
    c->x[1] = m_ld64(m, dev_mgr_slot) + 0x58ull;
    T52_CALL_NVN(c, 0x04318900u, nvnCommandBufferSetTexturePool, 0x02977a74ull);

    // nvnCommandBufferSetShaderScratchMemory(cb, pool, 0, scratch_sz)
    c->x[0] = m_ld64(m, self + 0x188u);
    c->x[1] = m_ld64(m, self + 0x1a0u);
    c->x[2] = 0ull;
    c->x[3] = (uint64_t)m_ld32(m, self + 0x1a8u);
    T52_CALL_NVN(c, 0x04318910u, nvnCommandBufferSetShaderScratchMemory, 0x02977a94ull);

    uint64_t p100 = m_ld64(m, self + 0x100u);
    if (p100 != 0ull) {
        c->x[0] = p100;
        c->x[1] = (uint64_t)sp32;
        t52_call(c, 0x029a6140ull, 0x02977aa4ull);

        uint64_t vt_fn = m_ld64(m, m_ldp32(m, self) + 0x108u);
        c->x[0] = (uint64_t)self;
        c->x[1] = 3ull;
        t52_call(c, vt_fn, 0x02977ab8ull);
    }

    uint64_t x20_obj  = m_ld64(m, self + 0x40u);
    uint32_t guard_va = m_ldp32(m, 0x043192c0u);
    if ((m_ld8(m, guard_va) & 1u) == 0u) {
        c->x[0] = (uint64_t)guard_va;
        t52_call(c, 0x0320e3e0ull, 0x02977b14ull);
        if ((uint32_t)c->x[0] != 0u) {
            uint64_t rtti_vt = m_ld64(m, 0x043192d0u) + 0x10ull;
            m_st64(m, m_ldp32(m, 0x043192c8u), rtti_vt);
            c->x[0] = (uint64_t)guard_va;
            t52_call(c, 0x0320e3f0ull, 0x02977b3cull);
        }
    }

    if (x20_obj != 0ull) {
        uint64_t rtti_fn = m_ld64(m, m_ldp32(m, (uint32_t)x20_obj));
        c->x[0] = x20_obj;
        c->x[1] = (uint64_t)m_ldp32(m, 0x043192c8u);
        t52_call(c, rtti_fn, 0x02977ae8ull);
        c->x[0] = ((c->x[0] & 1ull) != 0ull) ? x20_obj : 0ull;
        t52_call(c, 0x0297abf0ull, 0x02977af4ull);
    } else {
        c->x[0] = 0ull;
        t52_call(c, 0x0297abf0ull, 0x02977b48ull);
    }

    uint64_t draw_target = m_ld64(m, self + 0x1d0u);
    if (draw_target == 0ull) {
        draw_target = m_ld64(m, self + 0x100u);
    }
    if (draw_target != 0ull) {
        uint64_t dt_fn = m_ld64(m, m_ldp32(m, (uint32_t)draw_target) + 0x20u);
        c->x[0] = draw_target;
        c->x[1] = (uint64_t)sp32;
        c->x[2] = m_ld64(m, self + 0x158u);
        t52_call(c, dt_fn, 0x02977b64ull);
    }

    // nvnBufferGetAddress(buf) -> nvnCommandBufferReportCounter(cb, 0, addr + 0x10)
    uint64_t cb3 = m_ld64(m, self + 0x188u);
    c->x[0] = m_ld64(m, self + 0x190u);
    T52_CALL_NVN(c, 0x042e7890u, nvnBufferGetAddress, 0x02977b70ull);
    c->x[2] = c->x[0] + 0x10ull;
    c->x[0] = cb3;
    c->x[1] = 0ull;
    T52_CALL_NVN(c, 0x043188a0u, nvnCommandBufferReportCounter, 0x02977b84ull);

    m_st8(m, m_ldp32(m, dev_mgr_slot) + 0x200u, 0u);

    // nvnCommandBufferEndRecording(cb)
    c->x[0] = m_ld64(m, self + 0x188u);
    T52_CALL_NVN(c, 0x04318730u, nvnCommandBufferEndRecording, 0x02977ba0ull);
    m_st64(m, self + 0x208u, c->x[0]);

    if (m_ld8(m, self + 0x240u) == 0u) {
        uint64_t fn_f8 = m_ld64(m, m_ldp32(m, self) + 0xf8u);
        c->x[0] = (uint64_t)self;
        t52_call(c, fn_f8, 0x02977bbcull);
    }

    c->x[0] = (uint64_t)sp32;
    t52_call(c, 0x029820f0ull, 0x02977bc4ull);

    if (m_ld8(m, self + 0x240u) != 0u) {
        uint64_t obj_e8 = m_ld64(m, self + 0x1e8u);
        uint64_t fn_18  = m_ld64(m, m_ldp32(m, (uint32_t)obj_e8) + 0x18u);
        c->x[0] = obj_e8;
        c->x[1] = 1ull;
        c->x[2] = 0ull;
        t52_call(c, fn_18, 0x02977be4ull);
    }

    // Inlined end-of-frame ring resets: 0x029815b0, 0x0297ebb0, 0x0297e740
    uint32_t r0 = m_ldp32(m, m_ldp32(m, 0x043192d8u));
    if (r0 != 0u) t52_inline_ring_reset(m, r0, 0x798u);
    uint32_t r1 = m_ldp32(m, m_ldp32(m, 0x043192e0u));
    if (r1 != 0u) t52_inline_ring_reset(m, r1, 0x4f8u);
    uint32_t r2 = m_ldp32(m, m_ldp32(m, 0x043192e8u));
    if (r2 != 0u) t52_inline_ring_reset(m, r2, 0x500u);

    uint64_t hook_end = m_ld64(m, self + 0x98u);
    if (hook_end != 0ull) {
        c->x[0] = 0ull;
        t52_call(c, hook_end, 0x02977c30ull);
    }

    c->sp = saved_sp;
}

// ============================================================================
// 2. 0x02b08d40: gsys::ModelSceneView::drawEffectPass
//    - Direct weak calls to hle_game_02b52f80 (hasGroupMaskA) & hle_game_02b52790
//    - 0-ULP bit-exact camera world-position extraction (fnmul + fmul + fsub)
// ============================================================================

ACNH_HOT void hle_game_02b08d40(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t view = (uint32_t)c->x[0];
    uint64_t ctx  = c->x[1];
    uint32_t rbm  = (uint32_t)c->x[2];
    uint32_t pass = (uint32_t)c->x[3];
    uint32_t a4   = (uint32_t)c->x[4];
    uint32_t a6   = (uint32_t)c->x[6];

    if ((m_ld8(m, view + 0x3c9u) & 3u) != 3u) {
        return;
    }

    uint32_t p_db8   = m_ldp32(m, 0x042e7db8u);
    uint64_t obj_db8 = m_ld64(m, p_db8);
    if (obj_db8 == 0ull) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x150ull);
    c->sp = (uint64_t)sp32;

    uint32_t fx_info = m_ldp32(m, view + 0x3e0u);
    uint32_t mask    = 1u << (pass & 31u);

    c->x[0] = obj_db8;
    c->x[1] = (uint64_t)(fx_info + 0x88u);
    c->x[2] = (uint64_t)m_ld32(m, fx_info + 0x108u);
    c->x[3] = (uint64_t)mask;
    T52_CALL_WEAK(c, hle_game_02b52f80, 0x02b52f80ull, 0x02b08db4ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->sp = saved_sp;
        return;
    }

    fx_info          = m_ldp32(m, view + 0x3e0u);
    uint32_t vid     = (uint32_t)m_ld8(m, view + 8u);
    uint32_t grp_arr = fx_info + 0x88u;
    uint32_t n_grps  = m_ld32(m, fx_info + 0x108u);

    uint32_t db8_now = m_ldp32(m, p_db8);
    if (db8_now != 0u) {
        m_st32(m, sp32 + 0x0cu, n_grps);
        uint32_t r_cap = m_ld32(m, rbm + 8u);
        uint32_t r_arr = m_ldp32(m, rbm + 0x10u);
        uint32_t r_ent = (r_cap > vid) ? (r_arr + vid * 0x2558u) : r_arr;
        uint64_t x9_col;
        if ((m_ld8(m, db8_now + 0x39cu) & 1u) == 0u) {
            x9_col = (uint64_t)(r_ent + 0x860u);
        } else {
            uint32_t sel = (pass == 0x17u)
                         ? 2u
                         : (((uint32_t)(m_ld8(m, view + 0x3c9u) >> 3) & 1u) |
                            ((pass == 8u) ? 1u : 0u));
            x9_col = (uint64_t)(r_ent + sel * 0x820u + 0x940u);
        }
        m_st64(m, fx_info + 0x00u, (uint64_t)(r_ent + 0xfa0u));
        m_st64(m, fx_info + 0x08u, x9_col);

        c->x[0] = (uint64_t)fx_info;
        c->x[1] = m_ld64(m, db8_now + 0x18u);
        t52_call(c, 0x02b4fce0ull, 0x02b08e54ull);

        fx_info = m_ldp32(m, view + 0x3e0u);
        n_grps  = m_ld32(m, sp32 + 0x0cu);
    }

    m_st64(m, sp32 + 0xb8u, 0ull);
    m_st64(m, sp32 + 0x8cu, 0x3f8000003dcccccdull);
    m_st64(m, sp32 + 0x94u, 0x3f8000003f800000ull);
    m_st32(m, sp32 + 0x9cu, 0x3f800000u);
    m_st64(m, sp32 + 0xa0u, 0ull);
    m_st64(m, sp32 + 0xa8u, 0ull);
    m_st32(m, sp32 + 0xb0u, 0xffffffffu);
    m_st32(m, sp32 + 0xc0u, vid);
    m_st32(m, sp32 + 0xc4u, pass);
    m_st32(m, sp32 + 0xc8u, a4);
    m_st32(m, sp32 + 0xccu, 0u);
    m_st32(m, sp32 + 0xd0u, (pass == 8u) ? 3u : 0u);
    m_st64(m, sp32 + 0xd8u, (uint64_t)fx_info);

    uint32_t cam_idx = (a6 != 0u) ? (uint32_t)m_ld8(m, a6 + 0x39u) : 0u;
    uint32_t cam     = m_ldp32(m, view + 0x18u) + cam_idx * 0x410u;

    // Copy 3x4 view matrix (48 B) & 4x4 projection matrix (64 B)
    memcpy(m + sp32 + 0x10u, m + cam + 0x00u, 0x30u);
    memcpy(m + sp32 + 0x40u, m + cam + 0xc0u, 0x40u);

    // Exact 0-ULP camera position extraction: -(R^T * t) matching ARM64 fnmul + fmul + fsub
    float r00 = m_ldf32(m, cam + 0x00u), r01 = m_ldf32(m, cam + 0x04u);
    float r02 = m_ldf32(m, cam + 0x08u), t0  = m_ldf32(m, cam + 0x0cu);
    float r10 = m_ldf32(m, cam + 0x10u), r11 = m_ldf32(m, cam + 0x14u);
    float r12 = m_ldf32(m, cam + 0x18u), t1  = m_ldf32(m, cam + 0x1cu);
    float r20 = m_ldf32(m, cam + 0x20u), r21 = m_ldf32(m, cam + 0x24u);
    float r22 = m_ldf32(m, cam + 0x28u), t2  = m_ldf32(m, cam + 0x2cu);

    float cx = (t52_fneg_s(r00 * t0) - (r10 * t1)) - (r20 * t2);
    float cy = (t52_fneg_s(t0 * r01) - (t1 * r11)) - (t2 * r21);
    float cz = (t52_fneg_s(t0 * r02) - (t1 * r12)) - (t2 * r22);

    m_stf32(m, sp32 + 0x80u, cx);
    m_stf32(m, sp32 + 0x84u, cy);
    m_stf32(m, sp32 + 0x88u, cz);
    m_st64(m, sp32 + 0xa8u, (uint64_t)(cam + 0x60u));

    m_st32(m, sp32 + 0x8cu, m_ld32(m, cam + 0x140u));
    m_st32(m, sp32 + 0x90u, m_ld32(m, cam + 0x144u));
    m_st32(m, sp32 + 0x94u, m_ld32(m, cam + 0x14cu));
    m_st32(m, sp32 + 0x98u, m_ld32(m, cam + 0x148u));
    m_st32(m, sp32 + 0x9cu, m_ld32(m, cam + 0x154u));
    m_st32(m, sp32 + 0xa0u, m_ld32(m, cam + 0x15cu));
    m_st32(m, sp32 + 0xa4u, m_ld32(m, cam + 0x160u));
    m_st64(m, sp32 + 0xb8u, ctx);

    c->x[0] = m_ld64(m, p_db8);
    c->x[1] = ctx;
    c->x[2] = (uint64_t)grp_arr;
    c->x[3] = (uint64_t)n_grps;
    c->x[4] = (uint64_t)mask;
    c->x[5] = (uint64_t)(sp32 + 0x10u);
    c->x[6] = (uint64_t)((m_ld8(m, view + 0x3c9u) >> 2) & 1u);
    T52_CALL_WEAK(c, hle_game_02b52790, 0x02b52790ull, 0x02b08fb4ull);

    c->sp = saved_sp;
}

// ============================================================================
// 3. 0x02adf330: gsys::ModelSceneView::applyRenderBuffer (11 insns)
//    - Binds view+0x318 RenderBuffer and tail-calls hle_game_029a9960 (Viewport)
// ============================================================================

ACNH_HOT void hle_game_02adf330(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t view = (uint32_t)c->x[0];
    uint64_t ctx  = c->x[1];
    uint64_t rb   = m_ld64(m, view + 0x318u);
    if (rb == 0ull) {
        c->x[0] = 0ull;
        return;
    }

    c->x[0] = rb;
    c->x[1] = ctx;
    t52_call(c, 0x029a6140ull, 0x02adf350ull);

    c->x[0] = m_ld64(m, view + 0x320u);
    c->x[1] = ctx;
    c->x[2] = m_ld64(m, view + 0x318u);
    T52_TAIL_WEAK(c, hle_game_029a9960, 0x029a9960ull);
}

// ============================================================================
// 4. 0x02b265b0: gsys::ModelSceneShadow::drawShadowMask
// ============================================================================

ACNH_HOT void hle_game_02b265b0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint64_t ctx  = c->x[1];
    uint32_t view = (uint32_t)c->x[2];
    uint32_t rbm  = (uint32_t)c->x[3];

    if (m_ld8(m, m_ldp32(m, self + 8u) + 0x5f0u) == 0u) {
        return;
    }
    uint32_t sm = m_ldp32(m, self + 0x430u);
    if (sm == 0u || m_ld8(m, sm + 0x468u) == 0u) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x110ull);
    c->sp = (uint64_t)sp32;

    uint32_t vid    = (uint32_t)m_ld8(m, view + 8u);
    uint8_t  b558   = m_ld8(m, self + 0x558u);
    uint32_t cap478 = m_ld32(m, self + 0x478u);
    uint32_t arr480 = m_ldp32(m, self + 0x480u);
    uint32_t sv;
    float    bias_s0;

    if ((b558 & 1u) != 0u &&
        (uint32_t)(int32_t)(int8_t)m_ld8(m, self + 0x55au) == vid) {
        int64_t sidx = (int64_t)(int8_t)m_ld8(m, self + 0x559u);
        sv      = (cap478 > (uint32_t)sidx)
                ? (uint32_t)((int64_t)arr480 + sidx * 0x1010LL)
                : arr480;
        bias_s0 = m_ldf32(m, self + 0x55cu);
    } else {
        sv      = (cap478 > vid) ? (arr480 + vid * 0x1010u) : arr480;
        bias_s0 = ((b558 & 1u) != 0u) ? m_ldf32(m, self + 0x55cu) : 0.0f;
    }

    uint32_t x23_sv = sv;
    if (sv != 0u) {
        int32_t  nc     = (int32_t)m_ld32(m, sv + 0x238u);
        uint32_t c_cap  = m_ld32(m, sv + 0x370u);
        uint32_t c_arr  = m_ldp32(m, sv + 0x378u);
        uint32_t d_ptr  = m_ldp32(m, sv + 0x318u);

        if (nc > 0) {
            memcpy(m + sp32 + 0x10u, m + c_arr + 0x2e0u, 0x40u);
            m_stf32(m, sp32 + 0x04u, m_ldf32(m, d_ptr + 0x04u) - bias_s0);
        } else {
            memset(m + sp32 + 0x10u, 0, 0x40u);
            m_st32(m, sp32 + 0x04u, 0u);
        }

        if (nc > 1) {
            uint32_t c1 = (c_cap > 1u) ? (c_arr + 0x5d0u) : c_arr;
            memcpy(m + sp32 + 0x50u, m + c1 + 0x2e0u, 0x40u);
            m_stf32(m, sp32 + 0x08u, m_ldf32(m, d_ptr + 0x08u) - bias_s0);
        } else {
            memset(m + sp32 + 0x50u, 0, 0x40u);
            m_st32(m, sp32 + 0x08u, 0u);
        }

        if (nc > 2) {
            uint32_t c2 = (c_cap > 2u) ? (c_arr + 0xba0u) : c_arr;
            memcpy(m + sp32 + 0x90u, m + c2 + 0x2e0u, 0x40u);
            m_stf32(m, sp32 + 0x0cu, m_ldf32(m, d_ptr + 0x0cu) - bias_s0);
        } else {
            memset(m + sp32 + 0x90u, 0, 0x40u);
            m_st32(m, sp32 + 0x0cu, 0u);
        }
    }

    m_st64(m, sm + 0x814u, 0x3f8000003f800000ull);
    m_st64(m, sm + 0x81cu, 0x3f80000000000000ull);

    c->x[0] = m_ld64(m, self + 0x430u);
    c->x[1] = (uint64_t)m_ld8(m, view + 8u);
    c->x[2] = (uint64_t)(sp32 + 0x10u);
    c->x[3] = (uint64_t)(sp32 + 0x04u);
    c->x[4] = m_ld64(m, sv + 0x550u);
    t52_call(c, 0x02aaa960ull, 0x02b26800ull);

    sm = m_ldp32(m, self + 0x430u);
    if (m_ld8(m, sm + 0x528u) != 0u && m_ld8(m, sm + 0x548u) == 0u) {
        bool use_custom = ((m_ld8(m, self + 0x43cu) & 1u) != 0u &&
                           m_ld8(m, m_ldp32(m, self + 8u) + 0x510u) != 0u &&
                           !(m_ldf32(m, self + 0x1340u) > m_ldf32(m, self + 0x134cu)) &&
                           !(m_ldf32(m, self + 0x1344u) > m_ldf32(m, self + 0x1350u)) &&
                           !(m_ldf32(m, self + 0x1348u) > m_ldf32(m, self + 0x1354u)));
        c->x[0] = (uint64_t)sm;
        c->x[1] = (uint64_t)m_ld8(m, view + 8u);
        if (use_custom) {
            c->x[2] = (uint64_t)(self + 0x1060u);
            c->x[3] = m_ld64(m, self + 0x1330u);
        } else {
            uint32_t g_b78 = m_ldp32(m, m_ldp32(m, 0x042d1b78u));
            c->x[2] = 0x041b3ff8ull;
            c->x[3] = m_ld64(m, g_b78 + 0xc0u);
        }
        t52_call(c, 0x02aaa890ull, 0x02b26878ull);
    }

    sm  = m_ldp32(m, self + 0x430u);
    vid = (uint32_t)m_ld8(m, view + 8u);
    {
        uint32_t sm_cap = m_ld32(m, sm + 0x1d0u);
        uint32_t sm_arr = m_ldp32(m, sm + 0x1d8u);
        uint32_t sm_ent = (sm_cap > vid) ? (sm_arr + vid * 0x13e8u) : sm_arr;
        m_st64(m, sm_ent + 0x10a0u, 0ull);
    }

    uint32_t p8   = m_ldp32(m, self + 8u);
    uint32_t p420 = m_ldp32(m, self + 0x420u);
    if (m_ld8(m, p8 + 0xb90u) != 0u &&
        m_ld8(m, p8 + 0x650u) != 0u &&
        p420 != 0u &&
        m_ld8(m, p420 + 0x6c8u) != 0u) {
        sm = m_ldp32(m, self + 0x430u);
        m_st32(m, sm + 0x1e0u, m_ld32(m, sm + 0x1e0u) | 1u);

        vid = (uint32_t)m_ld8(m, view + 8u);
        uint32_t ao_cap = m_ld32(m, p420 + 0x1d0u);
        uint32_t ao_arr = m_ldp32(m, p420 + 0x1d8u);
        uint32_t ao_ent = (ao_cap > vid) ? (ao_arr + vid * 0x678u) : ao_arr;

        uint32_t sm_cap = m_ld32(m, sm + 0x1d0u);
        uint32_t sm_arr = m_ldp32(m, sm + 0x1d8u);
        uint32_t sm_ent = (sm_cap > vid) ? (sm_arr + vid * 0x13e8u) : sm_arr;
        m_st64(m, sm_ent + 0x1098u, (uint64_t)(ao_ent + 0x178u));

        uint32_t r_cap = m_ld32(m, rbm + 8u);
        uint32_t r_arr = m_ldp32(m, rbm + 0x10u);
        uint32_t r_ent = (r_cap > vid) ? (r_arr + vid * 0x2558u) : r_arr;
        if ((m_ld8(m, r_ent + 9u) & 0x20u) != 0u) {
            m_st64(m, sm_ent + 0x10a0u, (uint64_t)(r_ent + 0x2290u));
        }
    } else {
        sm = m_ldp32(m, self + 0x430u);
        m_st32(m, sm + 0x1e0u, m_ld32(m, sm + 0x1e0u) & 0xfffffffeu);
    }

    // Inlined 0x02aa9370: zero 48-byte ShadowMask draw param struct at sp32 + 0x10
    memset(m + sp32 + 0x10u, 0, 0x30u);
    m_st64(m, sp32 + 0x10u, ctx);
    vid = (uint32_t)m_ld8(m, view + 8u);
    m_st32(m, sp32 + 0x18u, vid);
    m_st32(m, sp32 + 0x1cu, m_ld32(m, x23_sv + 0x238u));

    {
        uint32_t r_cap = m_ld32(m, rbm + 8u);
        uint32_t r_arr = m_ldp32(m, rbm + 0x10u);
        uint32_t r_ent = (r_cap > vid) ? (r_arr + vid * 0x2558u) : r_arr;
        m_st64(m, sp32 + 0x20u, (uint64_t)(r_ent + 0x670u));
        m_st64(m, sp32 + 0x28u, (uint64_t)(r_ent + 0xe90u));
        m_st64(m, sp32 + 0x38u, (uint64_t)(r_ent + 0x678u));
        if ((m_ld8(m, r_ent + 8u) & 1u) != 0u) {
            m_st64(m, sp32 + 0x30u, (uint64_t)(r_ent + 0x940u));
        }
    }

    c->x[0] = m_ld64(m, self + 0x430u);
    c->x[1] = (uint64_t)(sp32 + 0x10u);
    t52_call(c, 0x02aab370ull, 0x02b269d8ull);

    // Inlined 0x02ade800(view, 4, sm_ent + 0xfa8u): bind shadow mask texture slot 4
    sm  = m_ldp32(m, self + 0x430u);
    vid = (uint32_t)m_ld8(m, view + 8u);
    {
        uint32_t sm_cap = m_ld32(m, sm + 0x1d0u);
        uint32_t sm_arr = m_ldp32(m, sm + 0x1d8u);
        uint32_t sm_ent = (sm_cap > vid) ? (sm_arr + vid * 0x13e8u) : sm_arr;
        uint32_t slot_p = view + (4u << 3);
        uint64_t prev_t = m_ld64(m, slot_p + 0x20u);
        m_st64(m, slot_p + 0x20u,  (uint64_t)(sm_ent + 0xfa8u));
        m_st64(m, slot_p + 0x178u, prev_t);
    }

    c->sp = saved_sp;
}

// ============================================================================
// 5. 0x02ab6b80: gsys::ModelUnit virtual dispatch thunk (11 insns)
// ============================================================================

ACNH_HOT void hle_game_02ab6b80(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t self    = (uint32_t)c->x[0];
    uint32_t idx_ptr = (uint32_t)c->x[1];
    uint64_t x2_in   = c->x[2];

    int64_t  i0   = (int64_t)(int16_t)m_ld16(m, idx_ptr + 0u);
    uint32_t arr  = m_ldp32(m, self + 0x38u);
    uint32_t node = m_ldp32(m, (uint32_t)((int64_t)arr + (i0 << 3)));
    uint32_t obj  = m_ldp32(m, node);
    uint32_t vt   = m_ldp32(m, obj);
    uint64_t fn   = m_ld64(m, vt + 0x50u);

    c->x[0] = (uint64_t)obj;
    c->x[1] = x2_in;
    c->x[2] = (uint64_t)(uint32_t)(int32_t)(int16_t)m_ld16(m, idx_ptr + 2u);
    t52_tailcall(c, fn);
}

// ============================================================================
// 6. 0x02ae3bf0: gsys::ModelScene empty predicate leaf (2 insns: mov w0,#0; ret)
// ============================================================================

ACNH_HOT void hle_game_02ae3bf0(Cpu *c) {
    c->x[0] = 0ull;
}

// ============================================================================
// Registration table & standard Wave M export aliases
// ============================================================================

static const GameHotHleEntry g_game_hot_hle_t52_wave_m_render_table[] = {
    { 0x02977960u, hle_game_02977960, "game_02977960_Framework_procDraw" },
    { 0x02b08d40u, hle_game_02b08d40, "game_02b08d40_ModelSceneView_drawEffectPass" },
    { 0x02adf330u, hle_game_02adf330, "game_02adf330_ModelSceneView_applyRenderBuffer" },
    { 0x02b265b0u, hle_game_02b265b0, "game_02b265b0_ModelSceneShadow_drawShadowMask" },
    { 0x02ab6b80u, hle_game_02ab6b80, "game_02ab6b80_ModelUnit_dispatchThunk" },
    { 0x02ae3bf0u, hle_game_02ae3bf0, "game_02ae3bf0_ModelScene_return0" },
};

const GameHotHleEntry *game_hot_hle_t52_wave_m_render_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t52_wave_m_render_table) /
                                sizeof(g_game_hot_hle_t52_wave_m_render_table[0]));
    }
    return g_game_hot_hle_t52_wave_m_render_table;
}

const GameHotHleEntry *game_hot_hle_t52_entries(uint32_t *out_count) {
    return game_hot_hle_t52_wave_m_render_entries(out_count);
}

#ifndef GAME_HOT_HLE_STANDALONE
void register_game_hot_hle_t52_wave_m_render(void) {
#define T52_CACHE_VA(name) \
    s_t52_va_##name = (uint32_t)hle_register(#name, hle_##name);
    T52_NVN_PROCS(T52_CACHE_VA)
#undef T52_CACHE_VA

    uint32_t count = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t52_wave_m_render_entries(&count);
    for (uint32_t i = 0u; i < count; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}

void register_game_hot_hle_t52(void) {
    register_game_hot_hle_t52_wave_m_render();
}

void game_hot_hle_t52_register(void) {
    register_game_hot_hle_t52_wave_m_render();
}

void hle_t52_register(void) {
    register_game_hot_hle_t52_wave_m_render();
}
#endif
