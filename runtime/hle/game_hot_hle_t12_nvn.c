// Native C HLE implementations of Tier-12 (Wave 17) ACNH v1.0.0 NVN Draw/State/RT/UBO/Tex Bridge hotspots.
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// All guest atomics delegate to out-of-line ldx32/stx32 in cpu_atomics.c -> ZERO lwarx/stwcx. emitted in this TU.
// All hot NVN calls bypass indirect rt_dispatch and call internal runtime/nvn C functions directly after a
// 1-instruction expected-VA verification (falling back cleanly to rt_dispatch/guest_call if hooked or overridden).
// All callee-saved guest registers (x[19]..x[29], x[30], sp) are strictly preserved across every call.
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
#include "game_hot_hle_t12_nvn.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "nvn.h"
#include "rt.h"
// Wave L: Defined weak fallback (0 undefined weak relocs in RPX; strongly overridden by
// game_hot_hle_t39_field_jq_hot.c hle_game_029d9eb0, 2.0% PC!)
__attribute__((weak)) void hle_game_029d9eb0(Cpu *c) {
    c->pc = 0x029d9eb0ull;
    rt_dispatch(c);
}
// Wave Q4 (J4): Defined weak fallback (0 undefined weak relocs in RPX; strongly overridden by
// game_hot_hle_t2.c hle_game_029ca4a0!).
__attribute__((weak)) void hle_game_029ca4a0(Cpu *c) {
    c->pc = 0x029ca4a0ull;
    rt_dispatch(c);
}
// Wave Q5 (A4): Defined weak fallback (0 undefined weak relocs in RPX; strongly overridden by
// game_hot_hle_t2.c hle_game_029ca240!).
__attribute__((weak)) void hle_game_029ca240(Cpu *c) {
    c->pc = 0x029ca240ull;
    rt_dispatch(c);
}
// Wave Q9 + Q14 weak fallbacks (strong defs in acnh_perf_hooks.c; 0 undef weak relocs!)
__attribute__((weak)) uint32_t acnh_perf_prop_gov_level(void) {
    return 0u;
}
__attribute__((weak)) uint32_t acnh_perf_cpu_gov_level(void) {
    return 0u;
}
__attribute__((weak)) bool acnh_perf_dense_island_active(void) {
    return false;
}
#ifdef __WIIU__
#include "wiiu_platform.h"
static inline uint32_t t12_active_buf_core_idx(const Cpu *c) {
    (void)c;
    uint32_t cid = (uint32_t)wiiu_current_core();
    return (cid < 3u) ? cid : 0u;
}
extern int t22_try_active_list_smp(
    Cpu *c, uint32_t self_va, uint32_t draw_ctx_va,
    const uint32_t *nodes, uint32_t n_active, uint32_t pass_idx,
    void (*exec_slice_fn)(Cpu *c, uint32_t self_va, uint32_t draw_ctx_va,
                          const uint32_t *nodes, uint32_t lo, uint32_t hi,
                          uint32_t pass_idx));
#else
// Weak fallbacks so standalone direct-C host tests (without cmdbuf.c / t22_render_smp.c / wiiu_platform.c)
// link cleanly; strongly overridden by cmdbuf.c, t22_render_smp.c, and wiiu_platform.c in full runtime builds.
__attribute__((weak)) size_t g_guest_arena_size = 0;
__attribute__((weak)) bool g_gx2_is_real_wiiu = false;
__attribute__((weak)) int wiiu_current_core(void) {
    return -1;
}
static inline uint32_t t12_active_buf_core_idx(const Cpu *c) {
    int cid = wiiu_current_core();
    if (cid >= 0 && cid < 3) return (uint32_t)cid;
    uintptr_t idx = ((uintptr_t)c / sizeof(Cpu)) % 3u;
    return (uint32_t)idx;
}
__attribute__((weak)) NvnCmdBufEx *nvn_resolve_cbx(const uint8_t *mem, uint32_t cmdbuf_va) {
    (void)mem;
    (void)cmdbuf_va;
    return NULL;
}
__attribute__((weak)) void nvn_cbx_bind_ubo4(NvnCmdBufEx *cbx, uint32_t slot,
                                             uint64_t gpu_addr, uint64_t size) {
    (void)cbx; (void)slot; (void)gpu_addr; (void)size;
}
__attribute__((weak)) void nvn_cbx_bind_tex(NvnCmdBufEx *cbx, uint32_t stage,
                                            uint32_t slot, uint64_t handle) {
    (void)cbx; (void)stage; (void)slot; (void)handle;
}
__attribute__((weak)) void nvn_cbx_call_cmd1(NvnCmdBufEx *cbx, uint64_t handle) {
    (void)cbx; (void)handle;
}
__attribute__((weak)) void nvn_cbx_bind_program(NvnCmdBufEx *cbx, uint64_t prog_va, uint32_t stages) {
    (void)cbx; (void)prog_va; (void)stages;
}
__attribute__((weak)) void nvn_cbx_apply_gfx_ctx(NvnCmdBufEx *cbx, const uint8_t *ctx_ptr) {
    (void)cbx; (void)ctx_ptr;
}
__attribute__((weak)) void hle_nvnCommandBufferBindProgram(Cpu * __restrict c) {
    (void)c;
}
__attribute__((weak)) void nvn_cbx_call_ubo_batch(NvnCmdBufEx *cbx, uint64_t handle,
                                                  uint32_t ubo_slot, uint32_t ubo_size,
                                                  const uint64_t *gpu_addrs, uint32_t count) {
    for (uint32_t i = 0u; i < count; i++) {
        if (ubo_slot != 0xFFFFFFFFu) {
            nvn_cbx_bind_ubo4(cbx, ubo_slot, gpu_addrs[i], (uint64_t)ubo_size);
        }
        nvn_cbx_call_cmd1(cbx, handle);
    }
}
__attribute__((weak)) int t22_try_active_list_smp(
    Cpu *c, uint32_t self_va, uint32_t draw_ctx_va,
    const uint32_t *nodes, uint32_t n_active, uint32_t pass_idx,
    void (*exec_slice_fn)(Cpu *c, uint32_t self_va, uint32_t draw_ctx_va,
                          const uint32_t *nodes, uint32_t lo, uint32_t hi,
                          uint32_t pass_idx)) {
    (void)c; (void)self_va; (void)draw_ctx_va; (void)nodes;
    (void)n_active; (void)pass_idx; (void)exec_slice_fn;
    return 0;
}
#endif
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
ACNH_ALWAYS_INLINE float    m_ldf32(const uint8_t *m, uint32_t a) { return le_ldf32(m + a); }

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
// Wave N: Acquire-load helper for race-free zero-dirty fast-path check in 0x029d9dc0
// (0u is byte-order invariant on BE PPC32 & LE host; compiles to lwz + lwsync, zero lwarx/stwcx.).
static inline uint32_t t12_load_acq_raw32(const uint8_t *m, uint32_t a) {
    const uint8_t *p = m + a;
    if (__builtin_expect(((uintptr_t)p & 3u) == 0u, 1)) {
#ifdef __WIIU__
        uint32_t v;
        __asm__ __volatile__(
            "lwz %0, 0(%1)\n"
            "cmpw 0, %0, %0\n"
            "bne- $+4\n"
            "isync\n"
            : "=r"(v)
            : "b"(p)
            : "cr0", "memory");
        return v;
#else
        return __atomic_load_n((const volatile uint32_t *)p, __ATOMIC_ACQUIRE);
#endif
    }
    uint32_t v = m_ld32(m, a);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return v;
}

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
    X(nvnCommandBufferDrawElementsInstanced) \
    X(nvnCommandBufferCallCommands) \
    X(nvnCommandBufferBindProgram) \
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
    X(nvnBufferGetAddress) \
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

#ifdef __WIIU__
#define T12_DECL_VA(name) \
    static uint32_t s_va_##name = 0u; \
    static uint32_t s_slot_##name = 0u; \
    static uint32_t s_direct_##name = 0u;
#else
#define T12_DECL_VA(name) static uint32_t s_va_##name = 0u; static uint32_t s_slot_##name = 0u;
#endif
T12_NVN_PROCS(T12_DECL_VA)
#undef T12_DECL_VA

// Relaxed 32-bit load/store for idempotent GOT->BSS slot caches (single lwz/stw on PPC32, TSan-clean on host).
ACNH_ALWAYS_INLINE uint32_t t12_nvn_ld32_relaxed(const uint32_t *p) {
#ifdef __WIIU__
    return *p;
#else
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#endif
}

ACNH_ALWAYS_INLINE void t12_nvn_st32_relaxed(uint32_t *p, uint32_t v) {
#ifdef __WIIU__
    *p = v;
#else
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
#endif
}

ACNH_ALWAYS_INLINE uint32_t t12_nvn_resolve_slot(const uint8_t *m, uint32_t got_va,
                                                 uint32_t *slot_cache) {
    uint32_t slot = t12_nvn_ld32_relaxed(slot_cache);
    if (__builtin_expect(slot == 0u, 0)) {
        slot = m_ldp32(m, got_va);
        t12_nvn_st32_relaxed(slot_cache, slot);
    }
    return slot;
}

#ifdef __WIIU__
ACNH_ALWAYS_INLINE int t12_nvn_is_direct(const uint8_t *m, uint32_t got_va,
                                         uint32_t *slot_cache, uint32_t *direct_latch,
                                         uint32_t expected_va) {
    if (__builtin_expect(t12_nvn_ld32_relaxed(direct_latch) != 0u, 1)) {
        return 1;
    }
    uint32_t slot = t12_nvn_resolve_slot(m, got_va, slot_cache);
    if (__builtin_expect(expected_va != 0u &&
                         m_ld32(m, slot) == expected_va &&
                         m_ld32(m, slot + 4u) == 0u, 1)) {
        t12_nvn_st32_relaxed(direct_latch, 1u);
        return 1;
    }
    return 0;
}

#define T12_NVN_IS_DIRECT(m, got_va, proc_name) \
    t12_nvn_is_direct((m), (got_va), &s_slot_##proc_name, &s_direct_##proc_name, s_va_##proc_name)

ACNH_ALWAYS_INLINE void t12_call_nvn_direct(Cpu *c, uint32_t got_va, uint32_t *slot_cache,
                                            uint32_t *direct_latch, uint32_t expected_va,
                                            HostFn direct_fn, uint64_t ret_lr) {
    if (__builtin_expect(t12_nvn_ld32_relaxed(direct_latch) != 0u, 1)) {
        direct_fn(c);
        return;
    }
    const uint8_t *m = c->mem;
    uint32_t slot = t12_nvn_resolve_slot(m, got_va, slot_cache);
    uint32_t lo   = m_ld32(m, slot);
    uint32_t hi   = m_ld32(m, slot + 4u);
    if (__builtin_expect(lo == expected_va && hi == 0u && expected_va != 0u, 1)) {
        t12_nvn_st32_relaxed(direct_latch, 1u);
        direct_fn(c);
        return;
    }
    t12_call(c, ((uint64_t)hi << 32) | (uint64_t)lo, ret_lr);
}

#define T12_CALL_NVN(c, got_va, proc_name, ret_lr) \
    t12_call_nvn_direct((c), (got_va), &s_slot_##proc_name, &s_direct_##proc_name, \
                        s_va_##proc_name, hle_##proc_name, (ret_lr))
#else
// Host builds keep live slot verification so test_game_hot_hle_t12_nvn.py runtime-hook tests observe mutations.
ACNH_ALWAYS_INLINE int t12_nvn_is_direct(const uint8_t *m, uint32_t got_va,
                                         uint32_t *slot_cache, uint32_t expected_va) {
    uint32_t slot = t12_nvn_resolve_slot(m, got_va, slot_cache);
    return (__builtin_expect(expected_va != 0u &&
                             m_ld32(m, slot) == expected_va &&
                             m_ld32(m, slot + 4u) == 0u, 1));
}

#define T12_NVN_IS_DIRECT(m, got_va, proc_name) \
    t12_nvn_is_direct((m), (got_va), &s_slot_##proc_name, s_va_##proc_name)

ACNH_ALWAYS_INLINE void t12_call_nvn_direct(Cpu *c, uint32_t got_va, uint32_t *slot_cache,
                                            uint32_t expected_va, HostFn direct_fn,
                                            uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t slot = t12_nvn_resolve_slot(m, got_va, slot_cache);
    uint32_t lo   = m_ld32(m, slot);
    uint32_t hi   = m_ld32(m, slot + 4u);
    if (__builtin_expect(lo == expected_va && hi == 0u && expected_va != 0u, 1)) {
        direct_fn(c);
        return;
    }
    t12_call(c, ((uint64_t)hi << 32) | (uint64_t)lo, ret_lr);
}

#define T12_CALL_NVN(c, got_va, proc_name, ret_lr) \
    t12_call_nvn_direct((c), (got_va), &s_slot_##proc_name, s_va_##proc_name, hle_##proc_name, (ret_lr))
#endif

// Write-once cached direct-mode checks for fused nvn_cbx fast paths (reset on register).
static uint32_t s_t12_gfx_apply_direct = 0u;
static uint32_t s_t12_prog_act_direct  = 0u;

static __attribute__((noinline)) int t12_gfx_apply_check_direct_slow(const uint8_t *m) {
    if (T12_NVN_IS_DIRECT(m, 0x04318458u, nvnBlendStateSetDefaults) &&
        T12_NVN_IS_DIRECT(m, 0x043184d0u, nvnColorStateSetDefaults) &&
        T12_NVN_IS_DIRECT(m, 0x043184d8u, nvnColorStateSetBlendEnable) &&
        T12_NVN_IS_DIRECT(m, 0x04318460u, nvnBlendStateSetBlendTarget) &&
        T12_NVN_IS_DIRECT(m, 0x04318468u, nvnBlendStateSetBlendFunc) &&
        T12_NVN_IS_DIRECT(m, 0x04318470u, nvnBlendStateSetBlendEquation) &&
        T12_NVN_IS_DIRECT(m, 0x043184e0u, nvnColorStateSetLogicOp) &&
        T12_NVN_IS_DIRECT(m, 0x04318510u, nvnChannelMaskStateSetChannelMask) &&
        T12_NVN_IS_DIRECT(m, 0x04318608u, nvnDepthStencilStateSetDepthTestEnable) &&
        T12_NVN_IS_DIRECT(m, 0x04318610u, nvnDepthStencilStateSetDepthWriteEnable) &&
        T12_NVN_IS_DIRECT(m, 0x04318618u, nvnDepthStencilStateSetDepthFunc) &&
        T12_NVN_IS_DIRECT(m, 0x04318620u, nvnDepthStencilStateSetStencilTestEnable) &&
        T12_NVN_IS_DIRECT(m, 0x04318628u, nvnDepthStencilStateSetStencilFunc) &&
        T12_NVN_IS_DIRECT(m, 0x04318630u, nvnDepthStencilStateSetStencilOp) &&
        T12_NVN_IS_DIRECT(m, 0x042e7df8u, nvnPolygonStateSetCullFace) &&
        T12_NVN_IS_DIRECT(m, 0x042e7e00u, nvnPolygonStateSetFrontFace) &&
        T12_NVN_IS_DIRECT(m, 0x042e7e08u, nvnPolygonStateSetPolygonMode) &&
        T12_NVN_IS_DIRECT(m, 0x042e7e10u, nvnPolygonStateSetPolygonOffsetEnables) &&
        T12_NVN_IS_DIRECT(m, 0x04317b78u, nvnCommandBufferBindBlendState) &&
        T12_NVN_IS_DIRECT(m, 0x04317b88u, nvnCommandBufferBindColorState) &&
        T12_NVN_IS_DIRECT(m, 0x04317b90u, nvnCommandBufferSetBlendColor) &&
        T12_NVN_IS_DIRECT(m, 0x04317b80u, nvnCommandBufferBindChannelMaskState) &&
        T12_NVN_IS_DIRECT(m, 0x04317b98u, nvnCommandBufferBindDepthStencilState) &&
        T12_NVN_IS_DIRECT(m, 0x04317ba0u, nvnCommandBufferSetStencilValueMask) &&
        T12_NVN_IS_DIRECT(m, 0x04317ba8u, nvnCommandBufferSetStencilMask) &&
        T12_NVN_IS_DIRECT(m, 0x04317bb0u, nvnCommandBufferSetStencilRef) &&
        T12_NVN_IS_DIRECT(m, 0x042e7e18u, nvnCommandBufferBindPolygonState) &&
        T12_NVN_IS_DIRECT(m, 0x042e7e20u, nvnCommandBufferSetPolygonOffsetClamp) &&
        T12_NVN_IS_DIRECT(m, 0x04317b68u, nvnCommandBufferSetDepthClamp)) {
        t12_nvn_st32_relaxed(&s_t12_gfx_apply_direct, 1u);
        return 1;
    }
    return 0;
}

ACNH_ALWAYS_INLINE int t12_gfx_apply_is_direct(const uint8_t *m) {
    if (__builtin_expect(t12_nvn_ld32_relaxed(&s_t12_gfx_apply_direct) != 0u, 1)) return 1;
    return t12_gfx_apply_check_direct_slow(m);
}

static __attribute__((noinline)) int t12_prog_act_check_direct_slow(const uint8_t *m) {
    if (T12_NVN_IS_DIRECT(m, 0x04317bd0u, nvnCommandBufferBindProgram) &&
        T12_NVN_IS_DIRECT(m, 0x04317c90u, nvnCommandBufferBindUniformBuffer)) {
        t12_nvn_st32_relaxed(&s_t12_prog_act_direct, 1u);
        return 1;
    }
    return 0;
}

ACNH_ALWAYS_INLINE int t12_prog_act_is_direct(const uint8_t *m) {
    if (__builtin_expect(t12_nvn_ld32_relaxed(&s_t12_prog_act_direct) != 0u, 1)) return 1;
    return t12_prog_act_check_direct_slow(m);
}

// Direct-C NVN fast path for 0x02953320 (nn::g3d::ResMesh::DrawSubMesh -> DrawElementsInstanced)
ACNH_ALWAYS_INLINE void t12_call_02953320(Cpu *c, uint64_t ret_lr) {
    const uint8_t *m   = c->mem;
    uint32_t mesh      = (uint32_t)c->x[0];
    uint32_t cmd_ctx   = (uint32_t)c->x[1];
    uint32_t first_sm  = (uint32_t)c->x[2];
    uint32_t cnt_sm    = (uint32_t)c->x[3];
    uint32_t inst_cnt  = (uint32_t)c->x[4];

    uint32_t sub_arr   = m_ldp32(m, mesh + 0x00u);
    int32_t  last_idx  = (int32_t)(first_sm + cnt_sm - 1u);
    uint32_t first_off = m_ld32(m, (uint32_t)((int64_t)sub_arr + (int64_t)(int32_t)first_sm * 8ll));
    uint32_t last_ent  = (uint32_t)((int64_t)sub_arr + (int64_t)last_idx * 8ll);
    uint32_t last_off  = m_ld32(m, last_ent + 0u);
    uint32_t last_cnt  = m_ld32(m, last_ent + 4u);
    uint32_t shift     = m_ld32(m, mesh + 0x28u);
    int64_t  delta     = (int64_t)((uint64_t)last_off - (uint64_t)first_off);
    uint32_t total_cnt = last_cnt + (uint32_t)(delta >> (shift & 63u));

    uint32_t ibuf_obj  = m_ldp32(m, mesh + 0x10u);
    uint64_t ibuf_nvn  = m_ld64(m, ibuf_obj + 8u);
    uint64_t idx_gpu;
    if (T12_NVN_IS_DIRECT(m, 0x042e7890u, nvnBufferGetAddress)) {
        // Inlined objects.c hle_nvnBufferGetAddress: g_ld64(buf + 0)
        idx_gpu = m_ld64(m, (uint32_t)ibuf_nvn) + (uint64_t)first_off;
    } else {
        c->x[0] = ibuf_nvn;
        T12_CALL_NVN(c, 0x042e7890u, nvnBufferGetAddress, 0x02953380ull);
        idx_gpu = c->x[0] + (uint64_t)first_off;
    }

    uint32_t prim_raw  = m_ld32(m, mesh + 0x24u);
    uint32_t idx_fmt   = m_ld32(m, mesh + 0x28u);
    uint32_t base_vtx  = m_ld32(m, mesh + 0x30u);
    uint32_t prim_nvn  = m_ld32(m, 0x03a37830u + (prim_raw << 2));
    uint32_t type_nvn  = m_ld32(m, 0x03a37884u + (idx_fmt << 2));

    c->x[0] = m_ld64(m, cmd_ctx + 0xb8u);
    c->x[1] = (uint64_t)prim_nvn;
    c->x[2] = (uint64_t)type_nvn;
    c->x[3] = (uint64_t)total_cnt;
    c->x[4] = idx_gpu;
    c->x[5] = (uint64_t)base_vtx;
    c->x[6] = 0ull;
    c->x[7] = (uint64_t)inst_cnt;
    T12_CALL_NVN(c, 0x04317b50u, nvnCommandBufferDrawElementsInstanced, ret_lr);
}

#else

ACNH_ALWAYS_INLINE void t12_call_nvn_standalone(Cpu *c, uint32_t got_va, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t slot_va = m_ldp32(m, got_va);
    uint64_t fn_va   = m_ld64(m, slot_va);
    t12_call(c, fn_va, ret_lr);
}

#define T12_CALL_NVN(c, got_va, proc_name, ret_lr) \
    t12_call_nvn_standalone((c), (got_va), (ret_lr))

ACNH_ALWAYS_INLINE void t12_call_02953320(Cpu *c, uint64_t ret_lr) {
    t12_call(c, 0x02953320ull, ret_lr);
}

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
    uint32_t drv_slot   = m_ldp32(m, 0x0430dda0u);
    uint32_t drv_cached = m_ldp32(m, drv_slot);

    for (uint32_t i = 0u; i < 8u; i++) {
        uint64_t rt = m_ld64(m, rb + 0x20u + i * 8u);
        if (rt == 0ull) continue;

        uint32_t rt32 = (uint32_t)rt;
        uint32_t elem = t12_driver_slot_addr(m, drv_cached, (int32_t)m_ld32(m, rt32 + 0x58u));
        uint64_t tex  = m_ld64(m, elem + 0x18u);
        m_st64(m, colors_ga + i * 8u, tex);

        uint32_t flag_va = rt32 + 0xd0u;
        // Lockless acquire-load zero-dirty fast path (exact same SMP proof as 0x029d9dc0)
        if (__builtin_expect(t12_load_acq_raw32(m, flag_va) != 0u, 0)) {
            uint32_t old_w1 = t12_atomic_or32(c, flag_va, 0x80000000u);
            if (__builtin_expect((old_w1 & 0x7fffffffu) != 0u, 0)) {
                t12_rt_sync_dirty_cold(c, rt, flag_va, old_w1, 0x029d04e0ull, 0x029d04ecull);
                drv_cached = m_ldp32(m, drv_slot);
            }
            t12_atomic_store0_32(c, flag_va);
        }

        uint64_t view_va = rt + 0xa8ull;
        m_st64(m, views_ga + i * 8u, view_va);

        if (__builtin_expect((flags16 & (1u << i)) != 0u, 0)) {
            uint32_t tv = tmp_views + i * 0x28u;
            memcpy(m + tv, m + (rt32 + 0xa8u), 0x28u);
            if (m_ld16(m, rt32 + 0xa0u) == 0x1du) {
#ifndef GAME_HOT_HLE_STANDALONE
                if (T12_NVN_IS_DIRECT(m, 0x04318210u, nvnTextureViewSetFormat)) {
                    m_st32(m, tv + 0x00u, m_ld32(m, tv + 0x00u) | 4u);
                    m_st32(m, tv + 0x0cu, 0x38u);
                } else
#endif
                {
                    c->x[0] = (uint64_t)tv;
                    c->x[1] = 0x38ull;
                    T12_CALL_NVN(c, 0x04318210u, nvnTextureViewSetFormat, 0x029d055cull);
                }
            }
            m_st64(m, views_ga + i * 8u, (uint64_t)tv);
        }
        num_colors = i + 1u;
    }

    uint64_t drt = m_ld64(m, rb + 0x60u);
    if (drt != 0ull) {
        uint32_t drt32 = (uint32_t)drt;
        uint32_t delem = t12_driver_slot_addr(m, drv_cached, (int32_t)m_ld32(m, drt32 + 0x58u));
        uint64_t dtex  = m_ld64(m, delem + 0x18u);
        m_st64(m, x29 - 0x60u, dtex);

        drt   = m_ld64(m, rb + 0x60u);
        drt32 = (uint32_t)drt;
        uint32_t flag_va = drt32 + 0xd0u;
        // Lockless acquire-load zero-dirty fast path (exact same SMP proof as 0x029d9dc0)
        if (__builtin_expect(t12_load_acq_raw32(m, flag_va) != 0u, 0)) {
            uint32_t old_w1 = t12_atomic_or32(c, flag_va, 0x80000000u);
            if (__builtin_expect((old_w1 & 0x7fffffffu) != 0u, 0)) {
                t12_rt_sync_dirty_cold(c, drt, flag_va, old_w1, 0x029d05c4ull, 0x029d05d0ull);
                drv_cached = m_ldp32(m, drv_slot);
            }
            t12_atomic_store0_32(c, flag_va);
        }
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
    uint32_t w21_or   = 0u;
    uint64_t drv64    = m_ld64(m, drv_slot);
    uint32_t drv_fl   = m_ld32(m, (uint32_t)drv64 + 0x5c8u);

    for (uint32_t i = 0u; i < 8u; i++) {
        uint64_t crt = m_ld64(m, rb + 0x20u + i * 8u);
        if (crt == 0ull) continue;
        if (__builtin_expect((drv_fl & (1u << 6)) == 0u, 1)) {
            uint32_t elem = t12_driver_slot_addr(m, (uint32_t)drv64, (int32_t)m_ld32(m, (uint32_t)crt + 0x58u));
            if ((m_ld32(m, elem + 4u) & 2u) == 0u) {
                (void)t12_atomic_or32(c, elem + 4u, 2u);
            }
        } else {
            c->x[0] = drv64;
            c->x[1] = (uint64_t)draw_ctx;
            c->x[2] = (uint64_t)i;
            c->x[3] = crt;
#ifndef GAME_HOT_HLE_STANDALONE
            {
                uint64_t saved_lr = c->x[30];
                c->x[30] = (uint64_t)k_color_ret_lrs[i];
                hle_game_029ca240(c);
                c->x[30] = saved_lr;
            }
#else
            t12_call(c, 0x029ca240ull, (uint64_t)k_color_ret_lrs[i]);
#endif
            w21_or |= (uint32_t)c->x[0];
            drv64   = m_ld64(m, drv_slot);
            drv_fl  = m_ld32(m, (uint32_t)drv64 + 0x5c8u);
        }
    }

    drt = m_ld64(m, rb + 0x60u);
    if (drt != 0ull) {
        if (__builtin_expect((drv_fl & (1u << 7)) == 0u, 1)) {
            uint32_t elem = t12_driver_slot_addr(m, (uint32_t)drv64, (int32_t)m_ld32(m, (uint32_t)drt + 0x58u));
            if ((m_ld32(m, elem + 4u) & 2u) == 0u) {
                (void)t12_atomic_or32(c, elem + 4u, 2u);
            }
        } else {
            c->x[0] = drv64;
            c->x[1] = (uint64_t)draw_ctx;
            c->x[2] = drt;
#ifndef GAME_HOT_HLE_STANDALONE
            {
                uint64_t saved_lr = c->x[30];
                c->x[30] = 0x029d0724ull;
                hle_game_029ca4a0(c);
                c->x[30] = saved_lr;
            }
#else
            t12_call(c, 0x029ca4a0ull, 0x029d0724ull);
#endif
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
                                              uint32_t loc, uint32_t loc32, uint32_t tex_slot_ptr,
                                              uint32_t smp_slot_ptr) {
    uint8_t *m = c->mem;

    uint32_t tex_id = m_ld32(m, tex_slot_ptr);
    if (__builtin_expect(tex_id == 0xffffffffu, 0)) return;

    int32_t smp_id_s = (int32_t)(int16_t)m_ld16(m, smp_slot_ptr);
    if (__builtin_expect(smp_id_s == -1, 0)) return;

    // nvnDeviceGetTextureHandle(dev, tex_id, smp_id)
    uint64_t handle;
#ifndef GAME_HOT_HLE_STANDALONE
    if (T12_NVN_IS_DIRECT(m, 0x04317c80u, nvnDeviceGetTextureHandle)) {
        // Inlined objects.c hle_nvnDeviceGetTextureHandle: (tex_id & 0xFFFFF) | ((smp_id & 0xFFF) << 20)
        handle = (uint64_t)(tex_id & 0xFFFFFu) | (((uint64_t)((uint32_t)smp_id_s & 0xFFFu)) << 20);
    } else
#endif
    {
        uint32_t dev_mgr_slot = m_ldp32(m, 0x042e7ad8u);
        uint32_t dev_mgr      = m_ldp32(m, dev_mgr_slot);
        c->x[0] = m_ld64(m, dev_mgr + 0x30u);
        c->x[1] = (uint64_t)tex_id;
        c->x[2] = (uint64_t)(uint32_t)smp_id_s;
        T12_CALL_NVN(c, 0x04317c80u, nvnDeviceGetTextureHandle, 0x029ca760ull);
        handle = c->x[0];
    }

    uint64_t cmdbuf     = m_ld64(m, draw_ctx + 0xc0u);
    uint32_t stage_mask = 0u;

#ifndef GAME_HOT_HLE_STANDALONE
    if (T12_NVN_IS_DIRECT(m, 0x04317c88u, nvnCommandBufferBindTexture)) {
        NvnCmdBufEx *cbx = nvn_resolve_cbx(m, (uint32_t)cmdbuf);
        if (__builtin_expect(cbx != NULL, 1)) {
            // Wave M: Direct host NvnCmdBufEx fast-path (single resolve for all 4 stages!)
            int32_t s0 = (int32_t)(int8_t)(loc32 & 0xffu);
            if (s0 != -1) {
                nvn_cbx_bind_tex(cbx, 0u, (uint32_t)s0, handle);
                stage_mask = 1u;
            }
            int32_t s1 = (int32_t)(int8_t)((loc32 >> 8) & 0xffu);
            if (s1 != -1) {
                nvn_cbx_bind_tex(cbx, 1u, (uint32_t)s1, handle);
                stage_mask |= 2u;
            }
            if (__builtin_expect((loc32 >> 16) != 0xffffu, 0)) {
                int32_t s2 = (int32_t)(int8_t)((loc32 >> 16) & 0xffu);
                if (s2 != -1) {
                    nvn_cbx_bind_tex(cbx, 2u, (uint32_t)s2, handle);
                    stage_mask |= 4u;
                }
                int32_t s3 = (int32_t)(int8_t)(loc32 >> 24);
                if (s3 != -1) {
                    nvn_cbx_bind_tex(cbx, 5u, (uint32_t)s3, handle);
                    stage_mask |= 8u;
                }
            }
        } else {
            // Fallback when cmdbuf.c is not linked (direct-C unit harness)
            c->x[0] = cmdbuf;
            c->x[3] = handle;
            int32_t s0 = (int32_t)(int8_t)(loc32 & 0xffu);
            if (s0 != -1) {
                c->x[1] = 0ull;
                c->x[2] = (uint64_t)(uint32_t)s0;
                hle_nvnCommandBufferBindTexture(c);
                stage_mask = 1u;
            }
            int32_t s1 = (int32_t)(int8_t)((loc32 >> 8) & 0xffu);
            if (s1 != -1) {
                c->x[1] = 1ull;
                c->x[2] = (uint64_t)(uint32_t)s1;
                hle_nvnCommandBufferBindTexture(c);
                stage_mask |= 2u;
            }
            if (__builtin_expect((loc32 >> 16) != 0xffffu, 0)) {
                int32_t s2 = (int32_t)(int8_t)((loc32 >> 16) & 0xffu);
                if (s2 != -1) {
                    c->x[1] = 2ull;
                    c->x[2] = (uint64_t)(uint32_t)s2;
                    hle_nvnCommandBufferBindTexture(c);
                    stage_mask |= 4u;
                }
                int32_t s3 = (int32_t)(int8_t)(loc32 >> 24);
                if (s3 != -1) {
                    c->x[1] = 5ull;
                    c->x[2] = (uint64_t)(uint32_t)s3;
                    hle_nvnCommandBufferBindTexture(c);
                    stage_mask |= 8u;
                }
            }
        }
    } else
#endif
    {
        (void)loc32;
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
    uint32_t loc32        = m_ld32(c->mem, loc);
    t12_activate_tex_impl(c, driver, draw_ctx, loc, loc32, tex_slot_ptr, smp_slot_ptr);
}

static void t12_tex_sync_dirty_cold(Cpu *c, uint64_t sampler, uint32_t flag_va, uint32_t old_w1) {
    const uint8_t *m = c->mem;
    if ((old_w1 & 0x80000000u) == 0u) {
        c->x[0] = sampler;
        c->x[1] = (uint64_t)old_w1;
#ifndef GAME_HOT_HLE_STANDALONE
        {
            uint64_t saved_lr = c->x[30];
            c->x[30] = 0x029d9e14ull;
            hle_game_029d9eb0(c);
            c->x[30] = saved_lr;
        }
#else
        t12_call(c, 0x029d9eb0ull, 0x029d9e14ull);
#endif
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

    uint32_t loc32 = m_ld32(m, loc);
    if (loc32 == 0xffffffffu) {
        c->x[0] = 0ull;
        return;
    }

    uint32_t smp32   = (uint32_t)sampler;
    uint32_t flag_va = smp32 + 0xd4u;
    // Wave N: Lockless acquire-load zero-dirty fast path!
    // During draw, [flag_va] only clears monotonically (dirty -> 0x80000000|dirty -> 0 via
    // release stx32 in t12_atomic_store0_32). When acquire-load observes 0u, any prior 0x029d9eb0
    // sync has already completed and published its descriptor updates, so skipping both ldx32/stx32
    // RMWs is 100% SMP race-free and saves 4 out-of-line atomic calls per clean texture bind!
    if (__builtin_expect(t12_load_acq_raw32(m, flag_va) != 0u, 0)) {
        uint32_t old_w1 = t12_atomic_or32(c, flag_va, 0x80000000u);
        if (__builtin_expect((old_w1 & 0x7fffffffu) != 0u, 0)) {
            t12_tex_sync_dirty_cold(c, sampler, flag_va, old_w1);
            loc32 = m_ld32(m, loc);
        }
        t12_atomic_store0_32(c, flag_va);
    }

    uint32_t drv_slot = m_ldp32(m, 0x0430dda0u);
    uint32_t driver   = m_ldp32(m, drv_slot);
    t12_activate_tex_impl(c, driver, draw_ctx, loc, loc32, smp32 + 0x50u, smp32 + 0xdau);
    c->x[0] = 1ull;
}

// ============================================================================
// 4. 0x01661000: 4-stage UBO binder (78 insns, 73 call sites)
//    - Inlines stage LUT 0x029ca890 ({0, 1, 2, 5})
//    - Fast-paths standard agl::UniformBlock::bindBuffer (0x029dad40) directly
//      to internal C hle_nvnCommandBufferBindUniformBuffer(c), hoisting vtable,
//      GOT/BSS check, cmdbuf, gpu_addr, and size out of the 4-stage loop!
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t12_bind_ubo4_direct(Cpu *c, uint64_t cmdbuf, uint32_t loc32,
                                             uint64_t gpu_addr, uint64_t size) {
    NvnCmdBufEx *cbx = nvn_resolve_cbx(c->mem, (uint32_t)cmdbuf);
    if (__builtin_expect(cbx != NULL, 1)) {
        nvn_cbx_bind_ubo4(cbx, loc32, gpu_addr, size);
        return;
    }
    c->x[0] = cmdbuf;
    c->x[3] = gpu_addr;
    c->x[4] = size;
    uint8_t b0 = (uint8_t)(loc32 & 0xffu);
    if (b0 != 0xffu) {
        c->x[1] = 0ull;
        c->x[2] = (uint64_t)(uint32_t)(int32_t)(int8_t)b0;
        hle_nvnCommandBufferBindUniformBuffer(c);
    }
    uint8_t b1 = (uint8_t)((loc32 >> 8) & 0xffu);
    if (b1 != 0xffu) {
        c->x[1] = 1ull;
        c->x[2] = (uint64_t)(uint32_t)(int32_t)(int8_t)b1;
        hle_nvnCommandBufferBindUniformBuffer(c);
    }
    if (__builtin_expect((loc32 >> 16) != 0xffffu, 0)) {
        uint8_t b2 = (uint8_t)((loc32 >> 16) & 0xffu);
        if (b2 != 0xffu) {
            c->x[1] = 2ull;
            c->x[2] = (uint64_t)(uint32_t)(int32_t)(int8_t)b2;
            hle_nvnCommandBufferBindUniformBuffer(c);
        }
        uint8_t b3 = (uint8_t)(loc32 >> 24);
        if (b3 != 0xffu) {
            c->x[1] = 5ull;
            c->x[2] = (uint64_t)(uint32_t)(int32_t)(int8_t)b3;
            hle_nvnCommandBufferBindUniformBuffer(c);
        }
    }
}
#endif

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

#ifndef GAME_HOT_HLE_STANDALONE
    {
        uint32_t vt    = m_ldp32(m, ubo);
        uint64_t fn_va = m_ld64(m, vt + 0x40u);
        if (__builtin_expect(fn_va == 0x029dad40ull, 1) &&
            T12_NVN_IS_DIRECT(m, 0x04317c90u, nvnCommandBufferBindUniformBuffer)) {
            t12_bind_ubo4_direct(c, cmdbuf, loc32, gpu_addr, size);
            c->x[0] = 1ull;
            return;
        }
    }
#endif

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
//    - Wave M: Direct host NvnCmdBufEx fast-paths (nvn_resolve_cbx + bind_ubo4 +
//      bind_tex + call_cmd1) + intra-list 2-way/3-way SMP via t22_try_active_list_smp!
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE
typedef struct T12FieldSliceCtx {
    uint64_t tex_locs_ptr;
    uint64_t ubo_base_gpu;
    uint64_t base_idx;
    uint64_t dl_handle;
    uint32_t sub_entry;
    uint32_t stride;
    uint32_t ubo_size;
    uint32_t ubo_loc32;
} T12FieldSliceCtx;

#define T12_MAX_ACTIVE_NODES 1536u
static T12FieldSliceCtx s_t12_al_ctx[4];
// Wave Q5 (A2): Per-core static [3][1536] buffer — ZERO stack bloat (saves 2 KiB stack frame on PPC32),
// ZERO __thread/TLS, unblocks Flyover >512 terrain tiles for 3-way ActiveList SMP!
static uint32_t         s_t12_active_nodes[3][T12_MAX_ACTIVE_NODES];

static ACNH_HOT void t12_0166d670_emit_nodes_batched(Cpu *c, NvnCmdBufEx *cbx, uint32_t draw_ctx_va,
                                                     const T12FieldSliceCtx *ctx, const uint32_t *nodes,
                                                     uint32_t lo, uint32_t hi, uint32_t last_sp_va) {
    uint8_t *m = c->mem;
    const uint64_t tex_locs_ptr = ctx->tex_locs_ptr;
    const uint32_t sub_entry    = ctx->sub_entry;
    const uint64_t ubo_base_gpu = ctx->ubo_base_gpu;
    const uint64_t base_idx     = ctx->base_idx;
    const uint64_t stride       = (uint64_t)ctx->stride;
    const uint32_t ubo_size     = ctx->ubo_size;
    const uint32_t ubo_loc32    = ctx->ubo_loc32;
    const uint64_t dl_handle    = ctx->dl_handle;
    uint64_t       slice_sp     = (tex_locs_ptr != 0ull && last_sp_va != 0u) ? m_ld64(m, last_sp_va) : 0ull;

    // Hoist texture-bind metadata, direct-NVN checks, and driver pointer outside the loop;
    // node scanner already verified m_ld32(m, smp + 0xd4u) == 0u + acquire fence, and `cbx`
    // is already resolved once by the caller (zero per-slot isync / nvn_resolve_cbx inside loop!).
    uint32_t tex_n_locs      = 0u;
    uint32_t tex_loc_base    = 0u;
    int      direct_tex_fast = 0;
    uint32_t driver_va       = 0u;
    int      check_dirty_tex = 0;
    if (tex_locs_ptr != 0ull) {
        tex_n_locs   = m_ld32(m, sub_entry);
        tex_loc_base = m_ldp32(m, sub_entry + 8u);
        if (tex_n_locs != 0u &&
            T12_NVN_IS_DIRECT(m, 0x04317c80u, nvnDeviceGetTextureHandle) &&
            T12_NVN_IS_DIRECT(m, 0x04317c88u, nvnCommandBufferBindTexture)) {
            direct_tex_fast = 1;
            uint32_t drv_slot = m_ldp32(m, 0x0430dda0u);
            driver_va         = m_ldp32(m, drv_slot);
            check_dirty_tex   = ((m_ld8(m, driver_va + 0x5c8u) & (1u << 3)) == 0u) ? 1 : 0;
        }
    }

    uint64_t batch_addrs[64];
    uint32_t bn = 0u;

    for (uint32_t idx = lo; idx < hi; idx++) {
        uint32_t cur32 = nodes[idx];
        if (tex_locs_ptr != 0ull) {
            uint64_t sampler = m_ld64(m, cur32 + 0x30u);
            if (slice_sp != sampler) {
                if (bn != 0u) {
                    nvn_cbx_call_ubo_batch(cbx, dl_handle, ubo_loc32, ubo_size, batch_addrs, bn);
                    bn = 0u;
                }
                slice_sp = sampler;
                if (last_sp_va != 0u) {
                    m_st64(m, last_sp_va, sampler);
                }
                if (tex_n_locs != 0u) {
                    uint32_t loc_p = tex_loc_base;
                    if (__builtin_expect(direct_tex_fast, 1)) {
                        uint32_t smp32  = (uint32_t)sampler;
                        uint32_t tex_id = m_ld32(m, smp32 + 0x50u);
                        int32_t  smp_id = (int32_t)(int16_t)m_ld16(m, smp32 + 0xdau);
                        if (__builtin_expect(tex_id != 0xffffffffu && smp_id != -1, 1)) {
                            uint64_t handle = (uint64_t)(tex_id & 0xFFFFFu) |
                                              (((uint64_t)((uint32_t)smp_id & 0xFFFu)) << 20);
                            uint64_t dirty_bit = 1ull << (tex_id & 63u);
                            for (uint32_t k = 0u; k < tex_n_locs; k++, loc_p += 4u) {
                                uint32_t loc32 = m_ld32(m, loc_p);
                                if (loc32 == 0xffffffffu) continue;
                                uint32_t stage_mask = 0u;
                                int32_t s0 = (int32_t)(int8_t)(loc32 & 0xffu);
                                if (s0 != -1) {
                                    nvn_cbx_bind_tex(cbx, 0u, (uint32_t)s0, handle);
                                    stage_mask = 1u;
                                }
                                int32_t s1 = (int32_t)(int8_t)((loc32 >> 8) & 0xffu);
                                if (s1 != -1) {
                                    nvn_cbx_bind_tex(cbx, 1u, (uint32_t)s1, handle);
                                    stage_mask |= 2u;
                                }
                                if (__builtin_expect((loc32 >> 16) != 0xffffu, 0)) {
                                    int32_t s2 = (int32_t)(int8_t)((loc32 >> 16) & 0xffu);
                                    if (s2 != -1) {
                                        nvn_cbx_bind_tex(cbx, 2u, (uint32_t)s2, handle);
                                        stage_mask |= 4u;
                                    }
                                    int32_t s3 = (int32_t)(int8_t)(loc32 >> 24);
                                    if (s3 != -1) {
                                        nvn_cbx_bind_tex(cbx, 5u, (uint32_t)s3, handle);
                                        stage_mask |= 8u;
                                    }
                                }
                                if (stage_mask != 0u && check_dirty_tex) {
                                    uint64_t dirty_bits = m_ld64(m, draw_ctx_va + 0x108u);
                                    if (__builtin_expect((dirty_bits & dirty_bit) != 0ull, 0)) {
                                        uint32_t w8 = ((stage_mask & 5u) != 0u ? 1u : 0u) | (stage_mask & 2u);
                                        uint32_t w9 = (stage_mask >> 1) & 4u;
                                        if ((w8 | w9) != 0u) {
                                            uint32_t w21     = w8 | (w9 << 1);
                                            uint32_t b_extra = (m_ld8(m, driver_va + 0x320u) & 2u) ? 0x110u : 0x10u;
                                            c->x[0] = m_ld64(m, draw_ctx_va + 0xc0u);
                                            c->x[1] = (uint64_t)(w21 | b_extra);
                                            T12_CALL_NVN(c, 0x04317c78u, nvnCommandBufferBarrier, 0x029c3648ull);
                                            m_st64(m, draw_ctx_va + 0x108u, 0ull);
                                        }
                                    }
                                }
                            }
                        }
                    } else {
                        for (uint32_t k = 0u; k < tex_n_locs; k++, loc_p += 4u) {
                            if (m_ld32(m, loc_p) != 0xffffffffu) {
                                c->x[0] = sampler;
                                c->x[1] = (uint64_t)draw_ctx_va;
                                c->x[2] = (uint64_t)loc_p;
                                c->x[3] = 0xffffffffull;
                                c->x[4] = 0ull;
                                hle_game_029d9dc0(c);
                            }
                        }
                    }
                }
            }
        }
        uint64_t gpu_addr = 0ull;
        if (__builtin_expect(ubo_loc32 != 0xffffffffu, 1)) {
            int64_t node_idx = (int64_t)(int32_t)m_ld32(m, cur32);
            gpu_addr = stride * (base_idx + (uint64_t)node_idx) + ubo_base_gpu;
        }
        batch_addrs[bn++] = gpu_addr;
        if (__builtin_expect(bn == 64u, 0)) {
            nvn_cbx_call_ubo_batch(cbx, dl_handle, ubo_loc32, ubo_size, batch_addrs, bn);
            bn = 0u;
        }
    }
    if (bn != 0u) {
        nvn_cbx_call_ubo_batch(cbx, dl_handle, ubo_loc32, ubo_size, batch_addrs, bn);
    }
}

static ACNH_HOT void t12_0166d670_exec_slice(Cpu *c, uint32_t self_va, uint32_t draw_ctx_va,
                                             const uint32_t *nodes, uint32_t lo, uint32_t hi,
                                             uint32_t pass_slot) {
    (void)self_va;
    uint8_t *m = c->mem;
    const T12FieldSliceCtx *ctx = &s_t12_al_ctx[(pass_slot >> 16) & 3u];
    NvnCmdBufEx *cbx = nvn_resolve_cbx(m, m_ldp32(m, draw_ctx_va + 0xc0u));
    if (__builtin_expect(cbx == NULL, 0)) {
        return;
    }
    t12_0166d670_emit_nodes_batched(c, cbx, draw_ctx_va, ctx, nodes, lo, hi, 0u);
}

// Wave Q17 + Wave W.8.2:
//   - Per-node texture path (tex_locs_ptr != 0): require n_active >= 64 (each node binds samplers).
//   - Pure UBO-batch fast path (tex_locs_ptr == 0): recording < 192 instances inline via
//     CMD_CALL_UBO_BATCH (~1.5-5 us) beats fork-join overhead (40-120 us); require n_active >= 192!
#define T12_AL_MIN_ACTIVE     64u
#define T12_AL_MIN_ACTIVE_UBO 192u

static inline bool t12_al_smp_eligible(uint64_t tex_locs_ptr, uint32_t n_active) {
    if (tex_locs_ptr != 0ull) {
        return n_active >= T12_AL_MIN_ACTIVE;
    }
    return n_active >= T12_AL_MIN_ACTIVE_UBO;
}

static inline bool t12_va_ok(uint64_t va, uint64_t sz) {
    uint64_t hi = (g_guest_arena_size > 0u &&
                   (uint64_t)GUEST_LO + (uint64_t)g_guest_arena_size < (uint64_t)GUEST_HI)
                      ? ((uint64_t)GUEST_LO + (uint64_t)g_guest_arena_size)
                      : (uint64_t)GUEST_HI;
    return (va >= (uint64_t)GUEST_LO && sz <= hi && va <= hi - sz);
}

// Wave Q16 A#1: For gov < 3 PlanarRefl (pass_idx == 6), keep Wave Q9 clutter cull (< 5.5f).
// Dense outdoor Island gov >= 3 early-skips ALL FieldMap draws in pass_idx == 6 (Sky-Only PlanarRefl!).
static inline bool t12_refl_clutter_cull(const uint8_t *m, uint32_t n32) {
    float spr = m_ldf32(m, n32 + 0x28u);
    return (isfinite(spr) && spr > 0.01f && spr < 5.5f);
}

// Wave Q16 B#7: Binary-verified guard for pass_idx == 2 (Z-only / water-mask passes):
//   - 0x01662e90 Pass 1 Model(ExtendsGBufferWaterDepth): arg0+0x04 (mask_val) == 0x400u -> WATER!
//   - 0x01662e90 Pass 2 Model(ExtendsGBuffer): material bit 14 ('enable_water_mask_pass') -> WATER!
//   - All other pass_idx == 2 draws (0x017a1f40 Stage-8 XluDepthFill / grass-seam overlays, ZPrePass)
//     have colorMask=0 and NEVER render water/river foam -> safe to early-skip at dense outdoor gov >= 3!
static inline bool t12_is_water_pass2(const uint8_t *m, uint32_t arg0, uint32_t arg1) {
    if (m_ld32(m, arg0 + 0x04u) == 0x400u) {
        return true;
    }
    if (t12_va_ok((uint64_t)arg1, 0x18ull)) {
        uint64_t obj = m_ld64(m, arg1 + 8u);
        if (t12_va_ok(obj, 0x78ull)) {
            uint64_t info = m_ld64(m, (uint32_t)obj + 0x70u);
            if (t12_va_ok(info, 0x18ull)) {
                uint64_t fl_arr = m_ld64(m, (uint32_t)info + 0x10u);
                uint32_t idx16  = (uint32_t)m_ld16(m, arg1 + 0x16u);
                if (t12_va_ok(fl_arr + ((uint64_t)idx16 << 2), 4ull)) {
                    uint32_t flg = m_ld32(m, (uint32_t)fl_arr + (idx16 << 2));
                    if ((flg & (1u << 14)) != 0u) {
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

// Wave O (Cut O2): Merge 0x01667700's 3 per-core buckets (x21+0x20, +0x38, +0x50) into ONE
// active_nodes[512] scan -> unblocks t22_try_active_list_smp on fragmented 30-90-tile terrain
// AND coalesces consecutive same-sampler instances into CMD_CALL_UBO_BATCH!
ACNH_HOT int t12_0166d670_draw_3lists(Cpu *c, uint64_t self_u, uint32_t arg,
                                      uint32_t list0, uint32_t list1, uint32_t list2,
                                      uint32_t mat_mgr, uint32_t last_sp) {
    uint8_t *m = c->mem;
    uint32_t lists[3] = { list0, list1, list2 };
    uint64_t firsts[3] = {
        m_ld64(m, list0 + 8u),
        m_ld64(m, list1 + 8u),
        m_ld64(m, list2 + 8u),
    };
    if (firsts[0] == (uint64_t)list0 &&
        firsts[1] == (uint64_t)list1 &&
        firsts[2] == (uint64_t)list2) {
        return 1;
    }
    uint32_t self = (uint32_t)self_u;
    uint32_t arg0 = m_ldp32(m, arg + 0u);
    uint32_t pass_idx  = (uint32_t)m_ld8(m, arg0 + 0x21u);
    uint32_t view_idx  = (uint32_t)m_ld8(m, arg0 + 0x20u);
    const uint32_t prop_gov = acnh_perf_prop_gov_level();
    const uint32_t cpu_gov  = acnh_perf_cpu_gov_level();
    const uint32_t gov      = (prop_gov > cpu_gov) ? prop_gov : cpu_gov;
    const int dense_island  = acnh_perf_dense_island_active() ? 1 : 0;
    const int dense_outdoor = (dense_island || prop_gov >= 2u);
    const int gov3_main     = (view_idx == 0u && dense_outdoor && gov >= 3u);
    // Wave Q16 A#1: Sky-Only PlanarRefl on dense outdoor Island gov >= 3 -> early-skip ALL FieldMap draws in pass 6!
    if (dense_island && gov >= 3u && pass_idx == 6u) {
        return 1;
    }
    // Wave Q14 Ranks 4 & 5 + Wave Q16 B#7: Skip Outline/ZOnly (1), non-water Stage-8/ZPrePass (2),
    // DepthSilhouette/ZOnly (4 — flat ground tiles never occlude Player!), and Outline/Color (5)
    // on main camera under dense outdoor gov >= 3.
    if (gov3_main && (pass_idx == 1u || pass_idx == 4u || pass_idx == 5u ||
                      (pass_idx == 2u && !t12_is_water_pass2(m, arg0, m_ldp32(m, arg + 8u))))) {
        return 1;
    }
    if ((m_ld8(m, arg0 + 0x36u) & (1u << 5)) == 0u) return 0;

    int direct_bind_ubo = T12_NVN_IS_DIRECT(m, 0x04317c90u, nvnCommandBufferBindUniformBuffer);
    int direct_call_cmd = T12_NVN_IS_DIRECT(m, 0x042e71c8u, nvnCommandBufferCallCommands);
    uint32_t entry_dctx = m_ldp32(m, arg0 + 0x18u);
    NvnCmdBufEx *entry_cbx = (entry_dctx != 0u && direct_bind_ubo && direct_call_cmd)
                           ? nvn_resolve_cbx(m, m_ldp32(m, entry_dctx + 0xc0u)) : NULL;
    if (!entry_cbx) return 0;

    uint32_t arg1       = m_ldp32(m, arg + 8u);
    uint32_t shape_mgr0 = m_ldp32(m, arg1 + 0x20u);
    int64_t  shape_idx0 = (int64_t)(int32_t)m_ld32(m, arg + 0x18u);
    uint64_t dl_arr0    = m_ld64(m, shape_mgr0 + 0xe10u);
    uint64_t dl_entry0  = dl_arr0 + (uint64_t)shape_idx0 * 0x260ull;
    uint64_t vt0        = m_ld64(m, self + 0x4e8u);
    if ((m_ld8(m, (uint32_t)dl_entry0 + 0x258u) & 1u) == 0u ||
        m_ld64(m, (uint32_t)vt0 + 0x20u) != 0x029dad00ull ||
        m_ld64(m, (uint32_t)vt0 + 0x40u) != 0x029dad40ull) {
        return 0;
    }

    const int req_main_vis  = (pass_idx < 3u) ||
                              (dense_outdoor && view_idx == 0u &&
                               (pass_idx == 3u || pass_idx == 4u || pass_idx == 5u ||
                                pass_idx == 7u || pass_idx == 10u));
    const int refl_clutter  = (dense_outdoor && pass_idx == 6u);
    uint32_t mat_idx   = (uint32_t)m_ld16(m, arg1 + 0x16u);
    uint32_t arr_cnt   = m_ld32(m, mat_mgr + 0x498u);
    uint64_t arr_ptr   = m_ld64(m, mat_mgr + 0x4a0u);
    uint32_t mat_entry = (uint32_t)((arr_cnt > mat_idx)
        ? (arr_ptr + (uint64_t)mat_idx * 0x108ull)
        : arr_ptr);
    uint32_t sub_base     = mat_entry + 8u;
    uint32_t sub_entry    = (pass_idx < 0x10u) ? (sub_base + (pass_idx << 4)) : sub_base;
    uint64_t tex_locs_ptr = m_ld64(m, sub_entry + 8u);
    uint8_t  chk_2c       = m_ld8(m, mat_entry + 4u);

    uint32_t  core_idx     = t12_active_buf_core_idx(c);
    uint32_t *active_nodes = s_t12_active_nodes[core_idx];
    uint32_t  n_active     = 0u;
    for (uint32_t b = 0u; b < 3u; b++) {
        uint64_t list_u = (uint64_t)lists[b];
        if (firsts[b] == list_u) continue;
        int64_t  list_off = (int64_t)(int32_t)m_ld32(m, lists[b] + 0x14u);
        uint64_t end_elem = list_u - (uint64_t)list_off;
        uint64_t scan     = firsts[b] - (uint64_t)list_off;
        uint32_t scan_guard = 0u;
        do {
            if (++scan_guard > 65536u) {
                break;
            }
            uint32_t n32 = (uint32_t)scan;
            bool keep = true;
            if (req_main_vis) {
                if ((m_ld8(m, n32 + 0x18u) & (1u << 6)) == 0u) keep = false;
            } else if (pass_idx == 9u) {
                if ((m_ld8(m, n32 + 0x18u) & (1u << 7)) == 0u) keep = false;
            } else if (refl_clutter) {
                if (t12_refl_clutter_cull(m, n32)) keep = false;
            }
            if (keep && chk_2c != 0u && m_ld8(m, n32 + 0x2cu) == 0u) {
                keep = false;
            }
            if (keep) {
                if (n_active >= T12_MAX_ACTIVE_NODES) return 0;
                if (tex_locs_ptr != 0ull) {
                    uint32_t smp = m_ldp32(m, n32 + 0x30u);
                    if (smp == 0u || m_ld32(m, smp + 0xd4u) != 0u) return 0;
                }
                active_nodes[n_active++] = n32;
            }
            uint64_t nxt = m_ld64(m, (uint32_t)(scan + (uint64_t)list_off) + 8u);
            scan = nxt - (uint64_t)list_off;
        } while (scan != end_elem);
    }

    if (n_active == 0u) return 1;
    if (tex_locs_ptr != 0ull) {
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
    }

    uint64_t sp_orig = c->sp;
    c->sp = (uint64_t)(uint32_t)(sp_orig - 0xb0ull);

    uint32_t p10     = m_ldp32(m, arg + 0x10u);
    uint32_t ubo_sz0 = m_ld32(m, self + 0x518u);
    T12FieldSliceCtx local_fc;
    local_fc.tex_locs_ptr = tex_locs_ptr;
    local_fc.sub_entry    = sub_entry;
    local_fc.ubo_base_gpu = m_ld64(m, self + 0x558u);
    local_fc.base_idx     = (uint64_t)m_ld16(m, self + 0x522u) * (uint64_t)m_ld8(m, self + 0x521u);
    local_fc.stride       = (ubo_sz0 + 0xffu) & ~0xffu;
    local_fc.ubo_size     = ubo_sz0;
    local_fc.ubo_loc32    = m_ld32(m, (uint32_t)(m_ld64(m, p10 + 8u) + 0xa0ull));
    local_fc.dl_handle    = m_ld64(m, (uint32_t)dl_entry0 + 0x250u);

    if (t12_al_smp_eligible(tex_locs_ptr, n_active)) {
        uint32_t slot = core_idx & 3u;
        s_t12_al_ctx[slot] = local_fc;
        __atomic_thread_fence(__ATOMIC_RELEASE);
        if (t22_try_active_list_smp(c, self, entry_dctx, active_nodes, n_active,
                                    (slot << 16) | (pass_idx & 0xffffu),
                                    t12_0166d670_exec_slice) != 0) {
            if (tex_locs_ptr != 0ull) {
                m_st64(m, last_sp, 0ull);
            }
            c->sp = sp_orig;
            return 1;
        }
    }

    t12_0166d670_emit_nodes_batched(c, entry_cbx, entry_dctx, &local_fc,
                                    active_nodes, 0u, n_active, last_sp);
    c->sp = sp_orig;
    return 1;
}
#endif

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
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t view_idx = (uint32_t)m_ld8(m, arg0 + 0x20u);
    const uint32_t prop_gov = acnh_perf_prop_gov_level();
    const uint32_t cpu_gov  = acnh_perf_cpu_gov_level();
    const uint32_t gov      = (prop_gov > cpu_gov) ? prop_gov : cpu_gov;
    const int dense_island  = acnh_perf_dense_island_active() ? 1 : 0;
    const int dense_outdoor = (dense_island || prop_gov >= 2u);
    const int gov3_main     = (view_idx == 0u && dense_outdoor && gov >= 3u);
    // Wave Q16 A#1: Sky-Only PlanarRefl on dense outdoor Island gov >= 3 -> early-skip ALL FieldMap draws in pass 6!
    if (dense_island && gov >= 3u && pass_idx == 6u) {
        return;
    }
    // Wave Q14 Ranks 4 & 5 + Wave Q16 B#7: Skip Outline/ZOnly (1), non-water Stage-8/ZPrePass (2),
    // DepthSilhouette/ZOnly (4), and Outline/Color (5) on main camera under dense outdoor gov >= 3.
    if (gov3_main && (pass_idx == 1u || pass_idx == 4u || pass_idx == 5u ||
                      (pass_idx == 2u && !t12_is_water_pass2(m, arg0, arg1)))) {
        return;
    }
    const int req_main_vis  = (pass_idx < 3u) ||
                              (dense_outdoor && view_idx == 0u &&
                               (pass_idx == 3u || pass_idx == 4u || pass_idx == 5u ||
                                pass_idx == 7u || pass_idx == 10u));
    const int refl_clutter  = (dense_outdoor && pass_idx == 6u);
#endif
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

    // Hoisted constant UBO alignment & direct-NVN caches (re-validated if vtable changes)
    uint64_t cached_vt       = 0ull;
    bool     cached_0100     = false;
#ifndef GAME_HOT_HLE_STANDALONE
    bool     cached_bind_std = false;
    int      direct_bind_ubo = T12_NVN_IS_DIRECT(m, 0x04317c90u, nvnCommandBufferBindUniformBuffer);
    int      direct_call_cmd = T12_NVN_IS_DIRECT(m, 0x042e71c8u, nvnCommandBufferCallCommands);

    // Wave M: Intra-list 2-way/3-way SMP fast path (active_nodes snapshot up to 512 nodes)
    // Triggers only when direct NVN host fast-paths + baked DL + standard UniformBlock + clean samplers hold.
    uint32_t     entry_dctx = m_ldp32(m, arg0 + 0x18u);
    NvnCmdBufEx *entry_cbx  = (entry_dctx != 0u && direct_bind_ubo && direct_call_cmd)
                            ? nvn_resolve_cbx(m, m_ldp32(m, entry_dctx + 0xc0u)) : NULL;
    if (__builtin_expect(entry_cbx != NULL &&
                         (m_ld8(m, arg0 + 0x36u) & (1u << 5)) != 0u, 1)) {
        uint32_t shape_mgr0 = m_ldp32(m, arg1 + 0x20u);
        int64_t  shape_idx0 = (int64_t)(int32_t)m_ld32(m, arg + 0x18u);
        uint64_t dl_arr0    = m_ld64(m, shape_mgr0 + 0xe10u);
        uint64_t dl_entry0  = dl_arr0 + (uint64_t)shape_idx0 * 0x260ull;
        uint64_t vt0        = m_ld64(m, self + 0x4e8u);
        if ((m_ld8(m, (uint32_t)dl_entry0 + 0x258u) & 1u) != 0u &&
            m_ld64(m, (uint32_t)vt0 + 0x20u) == 0x029dad00ull &&
            m_ld64(m, (uint32_t)vt0 + 0x40u) == 0x029dad40ull) {
            uint32_t  core_idx     = t12_active_buf_core_idx(c);
            uint32_t *active_nodes = s_t12_active_nodes[core_idx];
            uint32_t  n_active     = 0u;
            bool      smp_eligible = true;
            uint8_t   chk_2c       = m_ld8(m, mat_entry + 4u);
            uint64_t  scan         = cur_elem;
            uint32_t scan_guard2 = 0u;
            do {
                if (++scan_guard2 > 65536u) {
                    smp_eligible = false;
                    break;
                }
                uint32_t n32 = (uint32_t)scan;
                bool keep = true;
                if (req_main_vis) {
                    if ((m_ld8(m, n32 + 0x18u) & (1u << 6)) == 0u) keep = false;
                } else if (pass_idx == 9u) {
                    if ((m_ld8(m, n32 + 0x18u) & (1u << 7)) == 0u) keep = false;
                } else if (refl_clutter) {
                    if (t12_refl_clutter_cull(m, n32)) keep = false;
                }
                if (keep && chk_2c != 0u && m_ld8(m, n32 + 0x2cu) == 0u) {
                    keep = false;
                }
                if (keep) {
                    if (n_active >= T12_MAX_ACTIVE_NODES) {
                        smp_eligible = false;
                        break;
                    }
                    if (tex_locs_ptr != 0ull) {
                        uint32_t smp = m_ldp32(m, n32 + 0x30u);
                        if (smp == 0u || m_ld32(m, smp + 0xd4u) != 0u) {
                            smp_eligible = false;
                            break;
                        }
                    }
                    active_nodes[n_active++] = n32;
                }
                uint64_t nxt = m_ld64(m, (uint32_t)(scan + (uint64_t)list_off) + 8u);
                scan = nxt - (uint64_t)list_off;
            } while (scan != end_elem);

            if (smp_eligible && n_active == 0u) {
                c->sp = sp_orig;
                return;
            }
            if (smp_eligible) {
                if (tex_locs_ptr != 0ull) {
                    __atomic_thread_fence(__ATOMIC_ACQUIRE);
                }
                uint32_t p10     = m_ldp32(m, arg + 0x10u);
                uint32_t ubo_sz0 = m_ld32(m, self + 0x518u);
                T12FieldSliceCtx local_fc;
                local_fc.tex_locs_ptr = tex_locs_ptr;
                local_fc.sub_entry    = sub_entry;
                local_fc.ubo_base_gpu = m_ld64(m, self + 0x558u);
                local_fc.base_idx     = (uint64_t)m_ld16(m, self + 0x522u) * (uint64_t)m_ld8(m, self + 0x521u);
                local_fc.stride       = (ubo_sz0 + 0xffu) & ~0xffu;
                local_fc.ubo_size     = ubo_sz0;
                local_fc.ubo_loc32    = m_ld32(m, (uint32_t)(m_ld64(m, p10 + 8u) + 0xa0ull));
                local_fc.dl_handle    = m_ld64(m, (uint32_t)dl_entry0 + 0x250u);

                if (t12_al_smp_eligible(tex_locs_ptr, n_active)) {
                    uint32_t slot = core_idx & 3u;
                    s_t12_al_ctx[slot] = local_fc;
                    __atomic_thread_fence(__ATOMIC_RELEASE);

                    if (t22_try_active_list_smp(c, self, entry_dctx, active_nodes, n_active,
                                                (slot << 16) | (pass_idx & 0xffffu),
                                                t12_0166d670_exec_slice) != 0) {
                        // Tail DL starts with clean dedup state -> force next list to re-bind sampler
                        if (tex_locs_ptr != 0ull) {
                            m_st64(m, last_sp, 0ull);
                        }
                        c->sp = sp_orig;
                        return;
                    }
                }
                // Wave Q5 (A2): Single-core UBO-batched emit for 1..1536 nodes!
                t12_0166d670_emit_nodes_batched(c, entry_cbx, entry_dctx, &local_fc,
                                                active_nodes, 0u, n_active, last_sp);
                c->sp = sp_orig;
                return;
            }
        }
    }
#endif

    uint32_t elem_guard = 0u;
    do {
        if (++elem_guard > 65536u) {
            break;
        }
        uint32_t cur32 = (uint32_t)cur_elem;

#ifndef GAME_HOT_HLE_STANDALONE
        if (req_main_vis) {
            if ((m_ld8(m, cur32 + 0x18u) & (1u << 6)) == 0u) goto next_elem;
        } else if (pass_idx == 9u) {
            if ((m_ld8(m, cur32 + 0x18u) & (1u << 7)) == 0u) goto next_elem;
        } else if (refl_clutter) {
            if (t12_refl_clutter_cull(m, cur32)) goto next_elem;
        }
#else
        if (pass_idx < 3u) {
            if ((m_ld8(m, cur32 + 0x18u) & (1u << 6)) == 0u) goto next_elem;
        } else if (pass_idx == 9u) {
            if ((m_ld8(m, cur32 + 0x18u) & (1u << 7)) == 0u) goto next_elem;
        }
#endif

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

        // UBO offset calculation + 4-stage UBO bind (direct-C fast path when standard UniformBlock)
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
#ifndef GAME_HOT_HLE_STANDALONE
                cached_bind_std = (m_ld64(m, (uint32_t)vt + 0x40u) == 0x029dad40ull);
#endif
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
#ifndef GAME_HOT_HLE_STANDALONE
            if (__builtin_expect(cached_bind_std && direct_bind_ubo, 1)) {
                uint32_t ubo_loc32 = m_ld32(m, (uint32_t)ubo_loc);
                if (__builtin_expect(ubo_loc32 != 0xffffffffu, 1)) {
                    uint64_t cmdbuf = m_ld64(m, (uint32_t)draw_ctx + 0xc0u);
                    t12_bind_ubo4_direct(c, cmdbuf, ubo_loc32, gpu_addr, (uint64_t)ubo_size);
                }
            } else
#endif
            {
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
                uint64_t cb_va = m_ld64(m, dctx + 0xc0u);
#ifndef GAME_HOT_HLE_STANDALONE
                if (__builtin_expect(direct_call_cmd, 1)) {
                    NvnCmdBufEx *cbx = nvn_resolve_cbx(m, (uint32_t)cb_va);
                    if (__builtin_expect(cbx != NULL, 1)) {
                        nvn_cbx_call_cmd1(cbx, m_ld64(m, (uint32_t)dl_entry + 0x250u));
                    } else {
                        c->x[0] = cb_va;
                        c->x[1] = 1ull;
                        c->x[2] = dl_entry + 0x250ull;
                        hle_nvnCommandBufferCallCommands(c);
                    }
                } else
#endif
                {
                    c->x[0] = cb_va;
                    c->x[1] = 1ull;
                    c->x[2] = dl_entry + 0x250ull;
                    T12_CALL_NVN(c, 0x042e71c8u, nvnCommandBufferCallCommands, 0x0166d8b0ull);
                }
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
                t12_call_02953320(c, 0x0166d884ull);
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
    uint8_t *m        = c->mem;
    uint32_t ctx      = (uint32_t)c->x[0];
    uint32_t draw_ctx = (uint32_t)c->x[1];
    uint64_t cmdbuf   = m_ld64(m, draw_ctx + 0xc0u);

#ifndef GAME_HOT_HLE_STANDALONE
    {
        NvnCmdBufEx *cbx = nvn_resolve_cbx(m, (uint32_t)cmdbuf);
        if (__builtin_expect(cbx != NULL && t12_gfx_apply_is_direct(m), 1)) {
            nvn_cbx_apply_gfx_ctx(cbx, m + ctx);
            return;
        }
    }
#endif

    // Reserve exact 0x90-byte guest stack frame for the 5 NVN state objects:
    //   sp+0x28: NVNblendState        sp+0x18: NVNcolorState
    //   sp+0x20: NVNchannelMaskState  sp+0x10: NVNdepthStencilState
    //   sp+0x08: NVNpolygonState
    uint64_t sp_orig = c->sp;
    uint32_t sp_cur  = (uint32_t)(sp_orig - 0x90ull);
    c->sp = (uint64_t)sp_cur;

    uint32_t st_blend32 = sp_cur + 0x28u;
    uint32_t st_color32 = sp_cur + 0x18u;
    uint32_t st_cmask32 = sp_cur + 0x20u;
    uint32_t st_ds32    = sp_cur + 0x10u;
    uint32_t st_poly32  = sp_cur + 0x08u;

    uint64_t st_blend = (uint64_t)st_blend32;
    uint64_t st_color = (uint64_t)st_color32;
    uint64_t st_cmask = (uint64_t)st_cmask32;
    uint64_t st_ds    = (uint64_t)st_ds32;
    uint64_t st_poly  = (uint64_t)st_poly32;

    // 1-3. Blend defaults + per-target blend states + ColorState + SetBlendColor
    uint32_t blend_mask = m_ld32(m, ctx + 4u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (T12_NVN_IS_DIRECT(m, 0x04318458u, nvnBlendStateSetDefaults) &&
        T12_NVN_IS_DIRECT(m, 0x043184d0u, nvnColorStateSetDefaults) &&
        T12_NVN_IS_DIRECT(m, 0x043184d8u, nvnColorStateSetBlendEnable) &&
        T12_NVN_IS_DIRECT(m, 0x04318460u, nvnBlendStateSetBlendTarget) &&
        T12_NVN_IS_DIRECT(m, 0x04318468u, nvnBlendStateSetBlendFunc) &&
        T12_NVN_IS_DIRECT(m, 0x04318470u, nvnBlendStateSetBlendEquation) &&
        T12_NVN_IS_DIRECT(m, 0x043184e0u, nvnColorStateSetLogicOp) &&
        T12_NVN_IS_DIRECT(m, 0x04317b78u, nvnCommandBufferBindBlendState)) {
        // Inline all BlendState & ColorState builders directly into guest stack bytes (matching objects.c)
        uint8_t *bs = m + st_blend32;
        bs[0] = 0u; bs[1] = 2u; bs[2] = 1u; bs[3] = 2u;
        bs[4] = 1u; bs[5] = 1u; bs[6] = 1u; bs[7] = 0u;

        uint32_t bm8 = blend_mask & 0xffu;
        if (bm8 != 0u) {
            c->x[0] = cmdbuf;
            c->x[1] = st_blend;
            for (uint32_t t = 0u; t < 8u; t++) {
                if ((bm8 & (1u << t)) == 0u) continue;
                uint32_t b = ctx + t * 6u;
                bs[0] = (uint8_t)t;
                bs[1] = m_ld8(m, b + 0x28u);
                bs[2] = m_ld8(m, b + 0x2au);
                bs[3] = m_ld8(m, b + 0x29u);
                bs[4] = m_ld8(m, b + 0x2bu);
                bs[5] = m_ld8(m, b + 0x2cu);
                bs[6] = m_ld8(m, b + 0x2du);
                hle_nvnCommandBufferBindBlendState(c);
            }
        }

        uint8_t *cs = m + st_color32;
        cs[0] = (uint8_t)bm8;
        cs[1] = 3u;
        cs[2] = 8u;
        cs[3] = 0u;
    } else
#endif
    {
        c->x[0] = st_blend;
        T12_CALL_NVN(c, 0x04318458u, nvnBlendStateSetDefaults, 0x029a63bcull);

        c->x[0] = st_color;
        T12_CALL_NVN(c, 0x043184d0u, nvnColorStateSetDefaults, 0x029a63d0ull);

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

        c->x[0] = st_color;
        c->x[1] = 3ull;
        T12_CALL_NVN(c, 0x043184e0u, nvnColorStateSetLogicOp, 0x029a64c0ull);
    }

    c->x[0] = cmdbuf;
    c->x[1] = st_color;
    T12_CALL_NVN(c, 0x04317b88u, nvnCommandBufferBindColorState, 0x029a64d8ull);

    c->x[0] = cmdbuf;
    c->x[1] = (uint64_t)(ctx + 8u);
    T12_CALL_NVN(c, 0x04317b90u, nvnCommandBufferSetBlendColor, 0x029a64f0ull);

    // 4. Channel masks for targets 0..7
#ifndef GAME_HOT_HLE_STANDALONE
    if (T12_NVN_IS_DIRECT(m, 0x04318510u, nvnChannelMaskStateSetChannelMask)) {
        // All 8 4-bit nibbles of [ctx + 0x1c] pack identically into the LE u32 at st_cmask
        m_st32(m, st_cmask32, m_ld32(m, ctx + 0x1cu));
    } else
#endif
    {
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
    }

    c->x[0] = cmdbuf;
    c->x[1] = st_cmask;
    T12_CALL_NVN(c, 0x04317b80u, nvnCommandBufferBindChannelMaskState, 0x029a6630ull);

    // 5. Depth-stencil state
    uint8_t stencil_en = m_ld8(m, ctx + 0x03u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (T12_NVN_IS_DIRECT(m, 0x04318608u, nvnDepthStencilStateSetDepthTestEnable) &&
        T12_NVN_IS_DIRECT(m, 0x04318610u, nvnDepthStencilStateSetDepthWriteEnable) &&
        T12_NVN_IS_DIRECT(m, 0x04318618u, nvnDepthStencilStateSetDepthFunc) &&
        T12_NVN_IS_DIRECT(m, 0x04318620u, nvnDepthStencilStateSetStencilTestEnable) &&
        T12_NVN_IS_DIRECT(m, 0x04318628u, nvnDepthStencilStateSetStencilFunc) &&
        T12_NVN_IS_DIRECT(m, 0x04318630u, nvnDepthStencilStateSetStencilOp)) {
        uint8_t *ds = m + st_ds32;
        ds[0] = m_ld8(m, ctx + 0x00u);
        ds[1] = m_ld8(m, ctx + 0x01u);
        ds[2] = m_ld8(m, ctx + 0x64u);
        ds[3] = stencil_en;
        uint8_t sf = (uint8_t)(m_ld8(m, ctx + 0x6au) & 0x0fu);
        ds[4] = (uint8_t)(sf | (sf << 4));
        uint32_t ops = ((uint32_t)m_ld8(m, ctx + 0x67u) & 0x0fu) |
                       (((uint32_t)m_ld8(m, ctx + 0x68u) & 0x0fu) << 4) |
                       (((uint32_t)m_ld8(m, ctx + 0x69u) & 0x0fu) << 8);
        uint32_t pk = ops | (ops << 12);
        ds[5] = (uint8_t)(pk & 0xffu);
        ds[6] = (uint8_t)((pk >> 8) & 0xffu);
        ds[7] = (uint8_t)((pk >> 16) & 0xffu);
    } else
#endif
    {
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
        c->x[1] = (uint64_t)stencil_en;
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
    }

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
#ifndef GAME_HOT_HLE_STANDALONE
    if (T12_NVN_IS_DIRECT(m, 0x042e7df8u, nvnPolygonStateSetCullFace) &&
        T12_NVN_IS_DIRECT(m, 0x042e7e00u, nvnPolygonStateSetFrontFace) &&
        T12_NVN_IS_DIRECT(m, 0x042e7e08u, nvnPolygonStateSetPolygonMode) &&
        T12_NVN_IS_DIRECT(m, 0x042e7e10u, nvnPolygonStateSetPolygonOffsetEnables)) {
        uint8_t *po = m + st_poly32;
        po[0] = m_ld8(m, ctx + 0x65u);
        po[1] = 1u;
        po[2] = m_ld8(m, ctx + 0x6bu);
        po[3] = (m_ld8(m, ctx + 0x6du) & 1u) ? 7u : 0u;
    } else
#endif
    {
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
    }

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
// 7. 0x029d4d90: agl::ShaderProgram::activate (hot_0_t0_005.c:437-540)
//    - Lockless acquire-load zero-dirty fast path on [prog + 0x10]
//    - Direct nvn_cbx_bind_program(prog+0xc0, 0x3f) + nvn_cbx_bind_ubo4(0, ...)
//    - Exact fallback for dirty sync (0x029d5320), spin-sleep (0x029a2f90), and hooked NVN
// ============================================================================

static __attribute__((noinline)) void t12_shader_prog_sync_dirty_cold(
    Cpu *c, uint64_t prog, uint32_t flag_va, uint32_t old_w1) {
    const uint8_t *m = c->mem;
    if ((old_w1 & 0x80000000u) == 0u) {
        c->x[0] = prog;
        c->x[1] = (uint64_t)old_w1;
        t12_call(c, 0x029d5320ull, 0x029d4dd0ull);
    } else if ((m_ld32(m, flag_va) & 0x80000000u) != 0u) {
        uint64_t ticks = t12_compute_sleep_ticks(m);
        do {
            c->x[0] = ticks;
            t12_call(c, 0x029a2f90ull, 0x029d4e0cull);
        } while ((m_ld32(m, flag_va) & 0x80000000u) != 0u);
    }
}

ACNH_HOT void hle_game_029d4d90(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t prog     = c->x[0];
    uint32_t prog32   = (uint32_t)prog;
    uint32_t draw_ctx = (uint32_t)c->x[1];
    uint32_t flag_va  = prog32 + 0x10u;

    // Lockless acquire-load zero-dirty fast path (exact same SMP proof as 0x029d9dc0)
    if (__builtin_expect(t12_load_acq_raw32(m, flag_va) != 0u, 0)) {
        uint64_t sp_orig = c->sp;
        c->sp = sp_orig - 0x30ull;
        uint32_t old_w1 = t12_atomic_or32(c, flag_va, 0x80000000u);
        if (__builtin_expect((old_w1 & 0x7fffffffu) != 0u, 0)) {
            t12_shader_prog_sync_dirty_cold(c, prog, flag_va, old_w1);
        }
        t12_atomic_store0_32(c, flag_va);
        c->sp = sp_orig;
    }

    if (__builtin_expect((m_ld8(m, prog32 + 0x1cu) & 1u) == 0u, 0)) {
        return;
    }

    uint64_t cmdbuf = m_ld64(m, draw_ctx + 0xc0u);
#ifndef GAME_HOT_HLE_STANDALONE
    {
        NvnCmdBufEx *cbx = nvn_resolve_cbx(m, (uint32_t)cmdbuf);
        if (__builtin_expect(cbx != NULL && t12_prog_act_is_direct(m), 1)) {
            nvn_cbx_bind_program(cbx, prog + 0xc0ull, 0x3fu);
            if (__builtin_expect(m_ld32(m, prog32 + 0x18u) != 0u, 0)) {
                uint32_t ubo_slot = m_ldp32(m, 0x04319bc8u);
                uint32_t ubo_obj  = m_ldp32(m, ubo_slot);
                uint64_t gpu_addr = m_ld64(m, ubo_obj + 0x70u);
                uint64_t ubo_size = m_ld64(m, ubo_obj + 0x18u);
                nvn_cbx_bind_ubo4(cbx, 0u, gpu_addr, ubo_size);
            }
            return;
        }
    }
#endif

    uint64_t sp_orig = c->sp;
    c->sp = sp_orig - 0x30ull;

    c->x[0] = cmdbuf;
    c->x[1] = prog + 0xc0ull;
    c->x[2] = 0x3full;
    T12_CALL_NVN(c, 0x04317bd0u, nvnCommandBufferBindProgram, 0x029d4e48ull);

    if (m_ld32(m, prog32 + 0x18u) != 0u) {
        static const uint32_t k_stage_lut[4] = { 0u, 1u, 2u, 5u };
        static const uint32_t k_ret_lrs[3]   = { 0x029d4e88u, 0x029d4eb0u, 0x029d4ed8u };
        uint32_t ubo_slot = m_ldp32(m, 0x04319bc8u);
        for (uint32_t i = 0u; i < 4u; i++) {
            uint32_t ubo_obj  = m_ldp32(m, ubo_slot);
            uint64_t gpu_addr = m_ld64(m, ubo_obj + 0x70u);
            uint64_t ubo_size = m_ld64(m, ubo_obj + 0x18u);
            c->x[0] = cmdbuf;
            c->x[1] = (uint64_t)k_stage_lut[i];
            c->x[2] = 0ull;
            c->x[3] = gpu_addr;
            c->x[4] = ubo_size;
            if (i == 3u) {
                c->sp = sp_orig;
                T12_CALL_NVN(c, 0x04317c90u, nvnCommandBufferBindUniformBuffer, c->x[30]);
                return;
            }
            T12_CALL_NVN(c, 0x04317c90u, nvnCommandBufferBindUniformBuffer, (uint64_t)k_ret_lrs[i]);
        }
    }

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
    // Cache deterministic HLE_BASE guest VAs and reset GOT->BSS slot caches for all direct-bridged NVN procs
#ifdef __WIIU__
#define T12_CACHE_VA(name) \
    s_va_##name     = (uint32_t)hle_register(#name, hle_##name); \
    s_slot_##name   = 0u; \
    s_direct_##name = 0u;
#else
#define T12_CACHE_VA(name) \
    s_va_##name   = (uint32_t)hle_register(#name, hle_##name); \
    s_slot_##name = 0u;
#endif
    T12_NVN_PROCS(T12_CACHE_VA)
#undef T12_CACHE_VA
    s_t12_gfx_apply_direct = 0u;
    s_t12_prog_act_direct  = 0u;

    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t12_nvn_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
    hle_override(0x029d4d90ull, hle_game_029d4d90, "agl::ShaderProgram::activate");
}
#endif
