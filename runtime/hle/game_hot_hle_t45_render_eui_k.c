// Native C HLE implementations of Tier-45 (Wave K Eng 4) ACNH v1.0.0:
//   Group 1 — nn::gfx::CommandBuffer Direct-NVN Bridge Pack (8 PCs):
//     0x028fee10, 0x028fa680, 0x028fa620, 0x028fa0e0,
//     0x028fa790, 0x028fa2f0, 0x028fb0e0, 0x028fee70
//   Group 2 — agl::DisplayList + ModelSceneShadow + agl/g3d Hot Leaves (22 PCs):
//     0x029cc9c0, 0x029cddb0, 0x02b08c60, 0x02adcf60, 0x02b23970,
//     0x029d92b0, 0x029d8af0, 0x029d8ba0, 0x029904f0, 0x029d8c60, 0x02a09130,
//     0x029b5df0, 0x029c8860, 0x029a60e0, 0x029c8870, 0x029cae80,
//     0x029503d0, 0x02960600, 0x02963cf0, 0x02965ca0, 0x02953b80, 0x02abf9b0
//   Group 3 — Stage-0 / Stage-2 / Stage-8 JQ Hot Leaves (17 PCs):
//     0x02b53b70, 0x02af2f70, 0x02b0a630, 0x02aeefe0, 0x02a29a70,
//     0x029b6380, 0x029b6290, 0x029b62c0, 0x029b6340, 0x02ac4220,
//     0x02b55a10, 0x02b52030, 0x02bb2040, 0x02c9ed60, 0x02b90c00,
//     0x02bb0900, 0x02b8f090
//   Group 4 — EUI Layout & Draw Hot Leaves (17 PCs):
//     0x02d97520, 0x029306c0, 0x02916e80, 0x0292e990, 0x0292fe30,
//     0x029021d0, 0x02902200, 0x02909490, 0x02909e00, 0x02909d70,
//     0x02cb0900, 0x02930710, 0x02924130, 0x02924da0, 0x029236a0,
//     0x029242e0, 0x029324a0
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) minimize register pressure on Espresso PPC32.
// FP contraction is strictly disabled (#pragma STDC FP_CONTRACT OFF + GCC optimize fp-contract=off).
// All guest atomics delegate to out-of-line ldx32/stx32 in cpu_atomics.c -> ZERO inline lwarx/stwcx.
// ZERO 64-bit atomics on PPC32, ZERO __thread / TLS variables, ZERO undefined weak relocations.
// All callee-saved guest registers (x[19]..x[29], x[30], d[8]..d[15], sp) are strictly preserved.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <limits.h>
#include <math.h>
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
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
#ifndef ACNH_COLD
#define ACNH_COLD
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

#ifdef __WIIU__
extern float __ieee754_sqrtf(float);
static inline float t45_sqrtf(float x) { return __ieee754_sqrtf(x); }
#else
static inline float t45_sqrtf(float x) { return sqrtf(x); }
#endif

// ============================================================================
// Forward declarations for all 64 exported T45 HLE functions & registration
// ============================================================================
// Group 1 — nn::gfx::CommandBuffer Direct-NVN Bridge Pack (8 PCs)
void hle_game_028fee10(Cpu *c);
void hle_game_028fa680(Cpu *c);
void hle_game_028fa620(Cpu *c);
void hle_game_028fa0e0(Cpu *c);
void hle_game_028fa790(Cpu *c);
void hle_game_028fa2f0(Cpu *c);
void hle_game_028fb0e0(Cpu *c);
void hle_game_028fee70(Cpu *c);
// Group 2 — agl::DisplayList + ModelSceneShadow + agl/g3d Hot Leaves (22 PCs)
void hle_game_029cc9c0(Cpu *c);
void hle_game_029cddb0(Cpu *c);
void hle_game_02b08c60(Cpu *c);
void hle_game_02adcf60(Cpu *c);
void hle_game_02b23970(Cpu *c);
void hle_game_029d92b0(Cpu *c);
void hle_game_029d8af0(Cpu *c);
void hle_game_029d8ba0(Cpu *c);
void hle_game_029904f0(Cpu *c);
void hle_game_029d8c60(Cpu *c);
void hle_game_02a09130(Cpu *c);
void hle_game_029b5df0(Cpu *c);
void hle_game_029c8860(Cpu *c);
void hle_game_029a60e0(Cpu *c);
void hle_game_029c8870(Cpu *c);
void hle_game_029cae80(Cpu *c);
void hle_game_029503d0(Cpu *c);
void hle_game_02960600(Cpu *c);
void hle_game_02963cf0(Cpu *c);
void hle_game_02965ca0(Cpu *c);
void hle_game_02953b80(Cpu *c);
void hle_game_02abf9b0(Cpu *c);
// Group 3 — Stage-0 / Stage-2 / Stage-8 JQ Hot Leaves (17 PCs)
void hle_game_02b53b70(Cpu *c);
void hle_game_02af2f70(Cpu *c);
void hle_game_02b0a630(Cpu *c);
void hle_game_02aeefe0(Cpu *c);
void hle_game_02a29a70(Cpu *c);
void hle_game_029b6380(Cpu *c);
void hle_game_029b6290(Cpu *c);
void hle_game_029b62c0(Cpu *c);
void hle_game_029b6340(Cpu *c);
void hle_game_02ac4220(Cpu *c);
void hle_game_02b55a10(Cpu *c);
void hle_game_02b52030(Cpu *c);
void hle_game_02bb2040(Cpu *c);
void hle_game_02c9ed60(Cpu *c);
void hle_game_02bb0900(Cpu *c);
void hle_game_02b8f090(Cpu *c);
// Group 4 — EUI Layout & Draw Hot Leaves (17 PCs)
void hle_game_02d97520(Cpu *c);
void hle_game_029306c0(Cpu *c);
void hle_game_02916e80(Cpu *c);
void hle_game_0292e990(Cpu *c);
void hle_game_0292fe30(Cpu *c);
void hle_game_029021d0(Cpu *c);
void hle_game_02902200(Cpu *c);
void hle_game_02909490(Cpu *c);
void hle_game_02909e00(Cpu *c);
void hle_game_02909d70(Cpu *c);
void hle_game_02cb0900(Cpu *c);
void hle_game_02930710(Cpu *c);
void hle_game_02924130(Cpu *c);
void hle_game_02924da0(Cpu *c);
void hle_game_029236a0(Cpu *c);
void hle_game_029242e0(Cpu *c);
void hle_game_029324a0(Cpu *c);

const GameHotHleEntry *game_hot_hle_t45_render_eui_k_entries(uint32_t *out_count);
#ifndef GAME_HOT_HLE_STANDALONE
void register_game_hot_hle_t45_render_eui_k(void);
void game_hot_hle_t45_render_eui_k_register(void);
#endif

// ============================================================================
// Common endian-safe memory, float, atomic, and dispatch helpers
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

ACNH_ALWAYS_INLINE uint32_t t45_f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof(u));
    return u;
}

ACNH_ALWAYS_INLINE float t45_u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

ACNH_ALWAYS_INLINE float t45_fneg_f32(float f) {
    return t45_u32_to_f32(t45_f32_to_u32(f) ^ 0x80000000u);
}

// Exact ARM64 FMIN Sd, Sn, Sm (propagates quieted NaN, -0.0 < +0.0)
ACNH_ALWAYS_INLINE float t45_fmin_f32(float a, float b) {
    if (a != a) return t45_u32_to_f32(t45_f32_to_u32(a) | 0x00400000u);
    if (b != b) return t45_u32_to_f32(t45_f32_to_u32(b) | 0x00400000u);
    if (a == 0.0f && b == 0.0f) {
        return ((t45_f32_to_u32(a) | t45_f32_to_u32(b)) & 0x80000000u) ? -0.0f : 0.0f;
    }
    return (a < b) ? a : b;
}

ACNH_ALWAYS_INLINE void t45_v_set_u32_zero_hi(Cpu *c, unsigned reg, uint32_t bits) {
    uint8_t *dst = c->v[reg].b;
    le_st32(dst, bits);
    memset(dst + 4, 0, 12);
}

ACNH_ALWAYS_INLINE void t45_v_setf32_zero_hi(Cpu *c, unsigned reg, float val) {
    t45_v_set_u32_zero_hi(c, reg, t45_f32_to_u32(val));
}

ACNH_ALWAYS_INLINE float t45_v_get_f32(const Cpu *c, unsigned reg) {
    return t45_u32_to_f32(le_ld32(c->v[reg].b));
}

// Exact ARM64 acquire-load byte without lwarx/stwcx. (canonical PPC32 load-acquire: lbz+cmpw+bne-+isync).
ACNH_ALWAYS_INLINE uint8_t t45_ldarb(const uint8_t *m, uint32_t a) {
#if defined(__PPC__) && !defined(__PPC64__)
    uint32_t v;
    const uint8_t *p = m + a;
    __asm__ __volatile__(
        "lbz %0, 0(%1)\n\t"
        "cmpw 0, %0, %0\n\t"
        "bne- $+4\n\t"
        "isync"
        : "=r"(v)
        : "b"(p)
        : "cr0", "memory"
    );
    return (uint8_t)v;
#else
    uint8_t v = m_ld8(m, a);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return v;
#endif
}

ACNH_ALWAYS_INLINE uint32_t t45_atomic_fetch_add32(Cpu *c, uint32_t a, uint32_t add) {
#ifdef GAME_HOT_HLE_STANDALONE
    uint32_t old = m_ld32(c->mem, a);
    m_st32(c->mem, a, old + add);
    return old;
#else
    uint32_t old;
    do {
        old = (uint32_t)ldx32(c, (uint64_t)a);
    } while (stx32(c, (uint64_t)a, (uint64_t)(old + add)) != 0u);
    return old;
#endif
}

ACNH_ALWAYS_INLINE void t45_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

ACNH_ALWAYS_INLINE void t45_tailcall(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

ACNH_ALWAYS_INLINE void t45_call_self(Cpu *c, void (*fn)(Cpu *), uint64_t pc, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    (void)pc;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
#else
    (void)fn;
    t45_call(c, pc, ret_lr);
#endif
}

ACNH_ALWAYS_INLINE void t45_tail_self(Cpu *c, void (*fn)(Cpu *), uint64_t pc) {
#ifndef GAME_HOT_HLE_STANDALONE
    (void)pc;
    fn(c);
#else
    (void)fn;
    t45_tailcall(c, pc);
#endif
}

// Sibling HLE weak fallbacks (ZERO undefined weak relocations in RPX!)
#ifndef GAME_HOT_HLE_STANDALONE
extern void     hle_sead_cs_lock(Cpu *c);
extern void     hle_sead_cs_unlock(Cpu *c);
extern uint32_t rt_current_core(const Cpu *c);

#define T45_WEAK_FALLBACK(sym, pc_u64) \
    __attribute__((weak)) void sym(Cpu *c) { \
        c->pc = (pc_u64); \
        rt_dispatch(c); \
    }

T45_WEAK_FALLBACK(hle_game_02adea80, 0x02adea80ull)
T45_WEAK_FALLBACK(hle_game_029b6b90, 0x029b6b90ull)
T45_WEAK_FALLBACK(hle_game_02b520d0, 0x02b520d0ull)
T45_WEAK_FALLBACK(hle_game_0292f060, 0x0292f060ull)
T45_WEAK_FALLBACK(hle_game_02909e90, 0x02909e90ull)
T45_WEAK_FALLBACK(hle_game_028faff0, 0x028faff0ull)
T45_WEAK_FALLBACK(hle_game_028fb070, 0x028fb070ull)
T45_WEAK_FALLBACK(hle_game_028fa270, 0x028fa270ull)
T45_WEAK_FALLBACK(hle_game_02b90c00, 0x02b90c00ull)
T45_WEAK_FALLBACK(hle_game_029cc2d0, 0x029cc2d0ull)
#undef T45_WEAK_FALLBACK

ACNH_ALWAYS_INLINE void t45_call_weak(Cpu *c, void (*fn)(Cpu *), uint64_t pc, uint64_t ret_lr) {
    (void)pc;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}
#else
#define t45_call_weak(c, fn, pc, ret_lr) t45_call((c), (pc), (ret_lr))
#endif

ACNH_ALWAYS_INLINE void t45_cs_lock(Cpu *c, uint32_t cs_va, uint64_t ret_lr) {
    c->x[0] = (uint64_t)cs_va;
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    hle_sead_cs_lock(c);
#else
    t45_call(c, 0x029a25a0ull, ret_lr);
#endif
}

ACNH_ALWAYS_INLINE void t45_cs_unlock(Cpu *c, uint32_t cs_va, uint64_t ret_lr) {
    c->x[0] = (uint64_t)cs_va;
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    hle_sead_cs_unlock(c);
#else
    t45_call(c, 0x029a25c0ull, ret_lr);
#endif
}

// Inline sead core-number lookup (GOT 0x042d2198 -> ThreadType* at tpidrro+0x1f8 -> tls[slot]).
ACNH_ALWAYS_INLINE int32_t t45_get_sead_core_id(Cpu *c, uint64_t tls_lr, uint64_t core_lr) {
    const uint8_t *m = c->mem;
#ifdef GAME_HOT_HLE_STANDALONE
    uint32_t slot = m_ld32(m, m_ldp32(m, 0x042d2198u));
    c->x[0] = (uint64_t)slot;
    t45_call(c, 0x0320e5c0ull, tls_lr);
    if (c->x[0] != 0ull) {
        return (int32_t)((uint32_t)c->x[0] - 1u);
    }
    t45_call(c, 0x0320e5e0ull, core_lr);
    return (int32_t)(uint32_t)c->x[0];
#else
    (void)tls_lr;
    (void)core_lr;
    uint32_t slot_ptr = m_ldp32(m, 0x042d2198u);
    if (__builtin_expect(slot_ptr != 0u && c->tpidrro != 0ull, 1)) {
        uint32_t slot = m_ld32(m, slot_ptr);
        uint32_t tp   = m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u);
        if (__builtin_expect(tp != 0u, 1)) {
            uint64_t tls_val = m_ld64(m, tp + 0x80u + (slot << 3));
            if (__builtin_expect(tls_val != 0ull, 1)) {
                return (int32_t)((uint32_t)tls_val - 1u);
            }
        }
    }
    return (int32_t)rt_current_core(c);
#endif
}

// Direct memcpy in RPX (zero PLT/dispatch hop); delegates to 0x0320e430 in standalone Unicorn tests.
ACNH_ALWAYS_INLINE void t45_memcpy_guest(Cpu *c, uint32_t dst, uint32_t src, uint64_t n, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    if (n != 0ull) {
        memcpy(c->mem + dst, c->mem + src, (size_t)n);
    }
    c->x[0] = (uint64_t)dst;
#else
    c->x[0] = (uint64_t)dst;
    c->x[1] = (uint64_t)src;
    c->x[2] = n;
    t45_call(c, 0x0320e430ull, ret_lr);
#endif
}

ACNH_ALWAYS_INLINE void t45_memcpy_guest_tail(Cpu *c, uint32_t dst, uint32_t src, uint64_t n) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (n != 0ull) {
        memcpy(c->mem + dst, c->mem + src, (size_t)n);
    }
    c->x[0] = (uint64_t)dst;
#else
    c->x[0] = (uint64_t)dst;
    c->x[1] = (uint64_t)src;
    c->x[2] = n;
    t45_tailcall(c, 0x0320e430ull);
#endif
}

// ============================================================================
// Direct NVN C bridge dispatch (13 NVN procs cached at registration)
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE

#define T45_NVN_PROCS(X) \
    X(nvnCommandBufferBindProgram) \
    X(nvnCommandBufferBindVertexAttribState) \
    X(nvnCommandBufferBindVertexStreamState) \
    X(nvnBufferGetAddress) \
    X(nvnCommandBufferBindVertexBuffer) \
    X(nvnCommandBufferDrawElementsInstanced) \
    X(nvnCommandBufferBindStorageBuffer) \
    X(nvnCommandBufferInitialize) \
    X(nvnCommandBufferSetMemoryCallback) \
    X(nvnCommandBufferSetMemoryCallbackData) \
    X(nvnCommandBufferAddControlMemory) \
    X(nvnCommandBufferAddCommandMemory) \
    X(nvnCommandBufferBeginRecording)

#define T45_DECL_NVN(name) \
    static HostFn   s_t45_fn_##name     = NULL; \
    static uint32_t s_t45_va_##name     = 0u; \
    static uint32_t s_t45_slot_##name   = 0u; \
    static uint32_t s_t45_direct_##name = 0u;
T45_NVN_PROCS(T45_DECL_NVN)
#undef T45_DECL_NVN

ACNH_ALWAYS_INLINE uint32_t t45_ld32_relaxed(const uint32_t *p) {
#ifdef __WIIU__
    return *p;
#else
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#endif
}

ACNH_ALWAYS_INLINE void t45_st32_relaxed(uint32_t *p, uint32_t v) {
#ifdef __WIIU__
    *p = v;
#else
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
#endif
}

ACNH_ALWAYS_INLINE uint32_t t45_nvn_resolve_slot(const uint8_t *m, uint32_t got_va,
                                                 uint32_t *slot_cache) {
    uint32_t slot = t45_ld32_relaxed(slot_cache);
    if (__builtin_expect(slot == 0u, 0)) {
        slot = m_ldp32(m, got_va);
        t45_st32_relaxed(slot_cache, slot);
    }
    return slot;
}

ACNH_ALWAYS_INLINE void t45_call_nvn_direct(Cpu *c, uint32_t got_va, uint32_t *slot_cache,
                                            uint32_t *direct_latch, uint32_t expected_va,
                                            HostFn direct_fn, uint64_t ret_lr) {
    if (__builtin_expect(t45_ld32_relaxed(direct_latch) != 0u, 1)) {
        direct_fn(c);
        return;
    }
    const uint8_t *m = c->mem;
    uint32_t slot = t45_nvn_resolve_slot(m, got_va, slot_cache);
    uint32_t lo   = m_ld32(m, slot);
    uint32_t hi   = m_ld32(m, slot + 4u);
    if (__builtin_expect(direct_fn != NULL && expected_va != 0u &&
                         lo == expected_va && hi == 0u, 1)) {
        t45_st32_relaxed(direct_latch, 1u);
        direct_fn(c);
        return;
    }
    t45_call(c, ((uint64_t)hi << 32) | (uint64_t)lo, ret_lr);
}

#define T45_CALL_NVN(c, got_va, proc_name, ret_lr) \
    t45_call_nvn_direct((c), (got_va), &s_t45_slot_##proc_name, &s_t45_direct_##proc_name, \
                        s_t45_va_##proc_name, s_t45_fn_##proc_name, (ret_lr))

#define T45_TAIL_NVN(c, got_va, proc_name) \
    t45_call_nvn_direct((c), (got_va), &s_t45_slot_##proc_name, &s_t45_direct_##proc_name, \
                        s_t45_va_##proc_name, s_t45_fn_##proc_name, (c)->x[30])

#else

#define T45_CALL_NVN(c, got_va, proc_name, ret_lr) \
    do { \
        uint32_t _sl = m_ldp32((c)->mem, (got_va)); \
        t45_call((c), m_ld64((c)->mem, _sl), (ret_lr)); \
    } while (0)

#define T45_TAIL_NVN(c, got_va, proc_name) \
    do { \
        uint32_t _sl = m_ldp32((c)->mem, (got_va)); \
        t45_tailcall((c), m_ld64((c)->mem, _sl)); \
    } while (0)

#endif

// ============================================================================
// GROUP 1: nn::gfx::CommandBuffer Direct-NVN Bridge Pack (8 PCs)
// ============================================================================

ACNH_ALWAYS_INLINE uint32_t t45_remap_shader_stage_bits(uint32_t w0) {
    uint32_t b0 = w0 & 1u;
    uint32_t b3 = ((w0 >> 1) & 1u) << 3;
    uint32_t b4 = ((w0 >> 2) & 1u) << 4;
    uint32_t b2 = (w0 >> 1) & 4u;
    uint32_t b1 = (w0 >> 3) & 2u;
    uint32_t b5 = w0 & 0x20u;
    return b0 | b1 | b2 | b3 | b4 | b5;
}

// 1. 0x028fee10 (13i pure leaf): nn::gfx::detail::ShaderStageBitRemap
ACNH_HOT void hle_game_028fee10(Cpu *c) {
    c->x[0] = (uint64_t)t45_remap_shader_stage_bits((uint32_t)c->x[0]);
}

// 2. 0x028fa680 (22i): nn::gfx::CommandBuffer::SetShader
ACNH_HOT void hle_game_028fa680(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t this_p  = (uint32_t)c->x[0];
    uint64_t sh_va   = c->x[1];
    uint32_t bits    = (uint32_t)c->x[2];
    uint64_t prog    = 0ull;

    if (sh_va != 0ull) {
        uint32_t sh = (uint32_t)sh_va;
        prog = m_ld64(m, sh + 8u);
        if ((m_ld8(m, sh + 1u) & 1u) != 0u) {
            bits = t45_remap_shader_stage_bits(bits);
        } else {
            bits = m_ld32(m, sh + 4u);
        }
    } else {
        bits = t45_remap_shader_stage_bits(bits);
    }

    c->x[0] = m_ld64(m, this_p + 0xb8u);
    c->x[1] = prog;
    c->x[2] = (uint64_t)bits;
    T45_TAIL_NVN(c, 0x04317bd0u, nvnCommandBufferBindProgram);
}

// 3. 0x028fa620 (21i): nn::gfx::CommandBuffer::SetVertexState
ACNH_HOT void hle_game_028fa620(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t this_p  = (uint32_t)c->x[0];
    uint32_t state_p = (uint32_t)c->x[1];

    c->x[0] = m_ld64(m, this_p + 0xb8u);
    c->x[1] = (uint64_t)m_ld32(m, state_p + 8u);
    c->x[2] = m_ld64(m, state_p + 0x18u);
    T45_CALL_NVN(c, 0x04317bc0u, nvnCommandBufferBindVertexAttribState, 0x028fa650ull);

    c->x[0] = m_ld64(m, this_p + 0xb8u);
    c->x[1] = (uint64_t)m_ld32(m, state_p + 4u);
    c->x[2] = m_ld64(m, state_p + 0x10u);
    T45_TAIL_NVN(c, 0x04317bc8u, nvnCommandBufferBindVertexStreamState);
}

// 4. 0x028fa0e0 (13i): nn::gfx::Buffer::GetGpuAddress
ACNH_HOT void hle_game_028fa0e0(Cpu *c) {
    uint8_t *m      = c->mem;
    uint32_t buf_p  = (uint32_t)c->x[0];
    uint32_t out_p  = (uint32_t)c->x[1];

    c->x[0] = m_ld64(m, buf_p + 8u);
    T45_CALL_NVN(c, 0x042e7890u, nvnBufferGetAddress, 0x028fa104ull);
    m_st64(m, out_p + 0u, c->x[0]);
    m_st64(m, out_p + 8u, 0ull);
}

// 5. 0x028fa790 (20i): nn::gfx::CommandBuffer::SetVertexBuffer
ACNH_HOT void hle_game_028fa790(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t this_p  = (uint32_t)c->x[0];
    uint32_t slot    = (uint32_t)c->x[1];
    uint32_t addr_p  = (uint32_t)c->x[2];
    uint64_t size    = c->x[4];

    uint64_t cmdbuf   = m_ld64(m, this_p + 0xb8u);
    uint64_t gpu_addr = m_ld64(m, addr_p); // 0x028fee70 is pure ret

    c->x[0] = cmdbuf;
    c->x[1] = (uint64_t)slot;
    c->x[2] = gpu_addr;
    c->x[3] = size;
    T45_TAIL_NVN(c, 0x04317be0u, nvnCommandBufferBindVertexBuffer);
}

// 6. 0x028fa2f0 (38i): nn::gfx::CommandBuffer::DrawIndexed (instanced)
ACNH_HOT void hle_game_028fa2f0(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint32_t this_p   = (uint32_t)c->x[0];
    uint32_t prim_i   = (uint32_t)c->x[1];
    uint32_t idx_i    = (uint32_t)c->x[2];
    uint32_t addr_p   = (uint32_t)c->x[3];
    uint32_t count    = (uint32_t)c->x[4];
    uint32_t base_v   = (uint32_t)c->x[5];
    uint32_t inst_cnt = (uint32_t)c->x[6];
    uint32_t base_i   = (uint32_t)c->x[7];

    uint64_t cmdbuf   = m_ld64(m, this_p + 0xb8u);
    uint32_t nvn_prim = m_ld32(m, 0x03a37830u + (prim_i << 2)); // 0x028fedf0
    uint32_t nvn_idx  = m_ld32(m, 0x03a37884u + (idx_i  << 2)); // 0x028fee50
    uint64_t idx_addr = m_ld64(m, addr_p);                      // 0x028fee70

    c->x[0] = cmdbuf;
    c->x[1] = (uint64_t)nvn_prim;
    c->x[2] = (uint64_t)nvn_idx;
    c->x[3] = (uint64_t)count;
    c->x[4] = idx_addr;
    c->x[5] = (uint64_t)base_v;
    c->x[6] = (uint64_t)base_i;
    c->x[7] = (uint64_t)inst_cnt;
    T45_TAIL_NVN(c, 0x04317b50u, nvnCommandBufferDrawElementsInstanced);
}

// 7. 0x028fb0e0 (27i): nn::gfx::CommandBuffer::SetUnorderedAccessBuffer
ACNH_HOT void hle_game_028fb0e0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t this_p  = (uint32_t)c->x[0];
    uint32_t slot    = (uint32_t)c->x[1];
    uint32_t stage_i = (uint32_t)c->x[2];
    uint32_t addr_p  = (uint32_t)c->x[3];
    uint64_t size    = c->x[4];

    uint64_t cmdbuf    = m_ld64(m, this_p + 0xb8u);
    uint32_t nvn_stage = m_ld32(m, 0x03a3786cu + (stage_i << 2)); // 0x028fee00
    uint64_t gpu_addr  = m_ld64(m, addr_p);                       // 0x028fee70

    c->x[0] = cmdbuf;
    c->x[1] = (uint64_t)nvn_stage;
    c->x[2] = (uint64_t)slot;
    c->x[3] = gpu_addr;
    c->x[4] = size;
    T45_TAIL_NVN(c, 0x04317c98u, nvnCommandBufferBindStorageBuffer);
}

// 8. 0x028fee70 (1i pure ret): nn::gfx::GpuAddress::ToData no-op
ACNH_HOT void hle_game_028fee70(Cpu *c) {
    (void)c;
}

// ============================================================================
// GROUP 2: agl::DisplayList + ModelSceneShadow + agl/g3d Hot Leaves (22 PCs)
// ============================================================================

// 9. 0x029cc9c0 (18i ATOMIC): agl::DisplayList::acquireCmdBuf
ACNH_HOT void hle_game_029cc9c0(Cpu *c) {
    uint32_t mgr = (uint32_t)c->x[0];
    uint64_t cb  = c->x[1];
    uint64_t dev = c->x[2];

    c->x[0] = cb;
    c->x[1] = dev;
    T45_CALL_NVN(c, 0x043186b8u, nvnCommandBufferInitialize, 0x029cc9e8ull);
    (void)t45_atomic_fetch_add32(c, mgr + 0x644u, 1u);
}

// 10. 0x029cddb0 (69i): agl::DisplayList::beginDisplayList
#ifndef GAME_HOT_HLE_STANDALONE
static uint32_t s_t45_dlmgr_got_slot = 0u;
static uint32_t s_t45_dev_got_slot   = 0u;
#ifdef __WIIU__
extern void nvn_cmdbuf_begin_dl_fast(Cpu * __restrict c, uint64_t cb_guest,
                                     uint64_t callback_va, uint64_t callback_data,
                                     uint64_t pool_guest, uint64_t pool_off, uint32_t cmd_size);
static uint32_t s_t45_begin_dl_fast_ok = 0u;

ACNH_ALWAYS_INLINE uint32_t t45_check_got_va(const uint8_t *m, uint32_t got_va,
                                             uint32_t *slot_cache, uint32_t expected_va) {
    if (expected_va == 0u) return 0u;
    uint32_t slot = t45_nvn_resolve_slot(m, got_va, slot_cache);
    return (m_ld32(m, slot) == expected_va && m_ld32(m, slot + 4u) == 0u) ? 1u : 0u;
}
#endif
#endif

ACNH_HOT void hle_game_029cddb0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint32_t w24c = m_ld32(m, x19 + 0x24cu);
    uint8_t  b258 = m_ld8(m, x19 + 0x258u);
    m_st8(m, x19 + 0x258u, (w24c == 0u) ? (uint8_t)(b258 & 0xfeu) : (uint8_t)(b258 | 1u));

    uint64_t p30 = m_ld64(m, x19 + 0x30u);
    m_st32(m, x19 + 0x24u, 0u);
    uint64_t x20 = p30 + 0x110ull;
    m_st64(m, (uint32_t)p30 + 0xc0u, x20);

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q8 (Cut A1): Fused Initialize + SetMemoryCallback + SetMemoryCallbackData +
    // AddCommandMemory + BeginRecording into a single nvn_cmdbuf_begin_dl_fast() call on Wii U
    // (eliminating 4 GOT validations + 3 redundant cbx_of_c lookups per beginDL).
    uint32_t g_dlmgr_slot = t45_nvn_resolve_slot(m, 0x0430dda0u, &s_t45_dlmgr_got_slot);
    uint32_t g_dlmgr      = m_ldp32(m, g_dlmgr_slot);
#ifdef __WIIU__
    uint32_t fast_ok = t45_ld32_relaxed(&s_t45_begin_dl_fast_ok);
    if (__builtin_expect(fast_ok == 0u, 0)) {
        if (t45_check_got_va(m, 0x043186b8u, &s_t45_slot_nvnCommandBufferInitialize,            s_t45_va_nvnCommandBufferInitialize) &&
            t45_check_got_va(m, 0x043186d0u, &s_t45_slot_nvnCommandBufferSetMemoryCallback,     s_t45_va_nvnCommandBufferSetMemoryCallback) &&
            t45_check_got_va(m, 0x043186d8u, &s_t45_slot_nvnCommandBufferSetMemoryCallbackData, s_t45_va_nvnCommandBufferSetMemoryCallbackData) &&
            t45_check_got_va(m, 0x043186f0u, &s_t45_slot_nvnCommandBufferAddControlMemory,      s_t45_va_nvnCommandBufferAddControlMemory) &&
            t45_check_got_va(m, 0x043186e8u, &s_t45_slot_nvnCommandBufferAddCommandMemory,      s_t45_va_nvnCommandBufferAddCommandMemory) &&
            t45_check_got_va(m, 0x04318728u, &s_t45_slot_nvnCommandBufferBeginRecording,        s_t45_va_nvnCommandBufferBeginRecording)) {
            t45_st32_relaxed(&s_t45_begin_dl_fast_ok, 1u);
            fast_ok = 1u;
        }
    }
    if (__builtin_expect(fast_ok != 0u, 1)) {
        (void)t45_atomic_fetch_add32(c, g_dlmgr + 0x644u, 1u);
        uint32_t cmd_sz = m_ld32(m, x19 + 0x20u);
        uint32_t w3     = (cmd_sz > 0x200u) ? cmd_sz : 0x200u;
        nvn_cmdbuf_begin_dl_fast(c, x20,
                                 m_ld64(m, 0x04319bb0u), (uint64_t)x19,
                                 m_ld64(m, x19 + 0x10u), (uint64_t)m_ld32(m, x19 + 8u), w3);
        m_st8(m, x19 + 0x258u, (uint8_t)(m_ld8(m, x19 + 0x258u) | 4u));
        c->x[0] = 1ull;
        return;
    }
#endif
    uint32_t g_dev_slot   = t45_nvn_resolve_slot(m, 0x042e7ad8u, &s_t45_dev_got_slot);
    uint32_t g_dev_holder = m_ldp32(m, g_dev_slot);

    c->x[0] = x20;
    c->x[1] = m_ld64(m, g_dev_holder + 0x30u);
    T45_CALL_NVN(c, 0x043186b8u, nvnCommandBufferInitialize, 0x029cc9e8ull);
    (void)t45_atomic_fetch_add32(c, g_dlmgr + 0x644u, 1u);
#else
    uint64_t p30_b = m_ld64(m, x19 + 0x30u);
    x20 = m_ld64(m, (uint32_t)p30_b + 0xc0u);

    uint32_t g_dlmgr_slot = m_ldp32(m, 0x0430dda0u);
    uint32_t g_dev_holder = m_ldp32(m, m_ldp32(m, 0x042e7ad8u));

    c->x[0] = m_ld64(m, g_dlmgr_slot);
    c->x[1] = x20;
    c->x[2] = m_ld64(m, g_dev_holder + 0x30u);
    t45_call_self(c, hle_game_029cc9c0, 0x029cc9c0ull, 0x029cde18ull);
#endif

    c->x[0] = x20;
    c->x[1] = m_ld64(m, 0x04319bb0u);
    T45_CALL_NVN(c, 0x043186d0u, nvnCommandBufferSetMemoryCallback, 0x029cde34ull);

    c->x[0] = x20;
    c->x[1] = (uint64_t)x19;
    T45_CALL_NVN(c, 0x043186d8u, nvnCommandBufferSetMemoryCallbackData, 0x029cde4cull);

    c->x[0] = x20;
    c->x[1] = m_ld64(m, x19 + 0x38u);
    c->x[2] = (uint64_t)m_ld32(m, x19 + 0x248u);
#if !defined(GAME_HOT_HLE_STANDALONE) && defined(__WIIU__)
    {
        uint32_t slot = t45_nvn_resolve_slot(m, 0x043186f0u, &s_t45_slot_nvnCommandBufferAddControlMemory);
        uint32_t lo   = m_ld32(m, slot);
        uint32_t hi   = m_ld32(m, slot + 4u);
        if (__builtin_expect(!(s_t45_va_nvnCommandBufferAddControlMemory != 0u &&
                               lo == s_t45_va_nvnCommandBufferAddControlMemory && hi == 0u), 0)) {
            t45_call(c, ((uint64_t)hi << 32) | (uint64_t)lo, 0x029cde68ull);
        }
    }
#else
    T45_CALL_NVN(c, 0x043186f0u, nvnCommandBufferAddControlMemory, 0x029cde68ull);
#endif

    uint32_t cmd_sz = m_ld32(m, x19 + 0x20u);
    uint32_t w3     = (cmd_sz > 0x200u) ? cmd_sz : 0x200u;
    c->x[0] = x20;
    c->x[1] = m_ld64(m, x19 + 0x10u);
    c->x[2] = (uint64_t)m_ld32(m, x19 + 8u);
    c->x[3] = (uint64_t)w3;
#if !defined(GAME_HOT_HLE_STANDALONE) && defined(__WIIU__)
    {
        uint32_t slot = t45_nvn_resolve_slot(m, 0x043186e8u, &s_t45_slot_nvnCommandBufferAddCommandMemory);
        uint32_t lo   = m_ld32(m, slot);
        uint32_t hi   = m_ld32(m, slot + 4u);
        if (__builtin_expect(s_t45_va_nvnCommandBufferAddCommandMemory != 0u &&
                             lo == s_t45_va_nvnCommandBufferAddCommandMemory && hi == 0u, 1)) {
            hle_nvnCommandBufferAddCommandMemory(c);
        } else {
            t45_call(c, ((uint64_t)hi << 32) | (uint64_t)lo, 0x029cde94ull);
        }
    }
#else
    T45_CALL_NVN(c, 0x043186e8u, nvnCommandBufferAddCommandMemory, 0x029cde94ull);
#endif

    c->x[0] = x20;
#if !defined(GAME_HOT_HLE_STANDALONE) && defined(__WIIU__)
    {
        uint32_t slot = t45_nvn_resolve_slot(m, 0x04318728u, &s_t45_slot_nvnCommandBufferBeginRecording);
        uint32_t lo   = m_ld32(m, slot);
        uint32_t hi   = m_ld32(m, slot + 4u);
        if (__builtin_expect(s_t45_va_nvnCommandBufferBeginRecording != 0u &&
                             lo == s_t45_va_nvnCommandBufferBeginRecording && hi == 0u, 1)) {
            hle_nvnCommandBufferBeginRecording(c);
        } else {
            t45_call(c, ((uint64_t)hi << 32) | (uint64_t)lo, 0x029cdea8ull);
        }
    }
#else
    T45_CALL_NVN(c, 0x04318728u, nvnCommandBufferBeginRecording, 0x029cdea8ull);
#endif

    m_st8(m, x19 + 0x258u, (uint8_t)(m_ld8(m, x19 + 0x258u) | 4u));
    c->x[0] = 1ull;
}

// 11. 0x02b08c60 (4i pure leaf): gsys::ModelSceneShadow::getRenderView
ACNH_HOT void hle_game_02b08c60(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t base = m_ld64(m, (uint32_t)c->x[0] + 0x3e8u);
    int64_t  idx  = (int64_t)(int32_t)(uint32_t)c->x[1];
    c->x[0] = base + (uint64_t)(idx << 6);
}

// 12. 0x02adcf60 (20i pure leaf): gsys::ModelDrawArg::ctor
ACNH_HOT void hle_game_02adcf60(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t dst  = (uint32_t)c->x[0];
    uint32_t s_p  = (uint32_t)c->x[1];
    uint64_t x2   = c->x[2];
    uint32_t m_p  = (uint32_t)c->x[3];
    uint32_t w4   = (uint32_t)c->x[4];
    uint32_t w5   = (uint32_t)c->x[5];
    uint32_t w6   = (uint32_t)c->x[6];
    uint32_t w7   = (uint32_t)c->x[7];

    uint64_t vt0 = m_ld64(m, 0x042d0668u) + 0x10ull;
    uint64_t vt1 = m_ld64(m, 0x0431a9e0u) + 0x10ull;
    uint64_t str = m_ld64(m, s_p + 8u);
    uint32_t msk = m_ld32(m, m_p);

    m_st64(m, dst + 0x00u, vt0);
    m_st64(m, dst + 0x08u, str);
    m_st64(m, dst + 0x10u, x2);
    m_st32(m, dst + 0x18u, msk);
    m_st32(m, dst + 0x1cu, 0u);
    m_st32(m, dst + 0x20u, w4);
    m_st32(m, dst + 0x24u, w5);
    m_st32(m, dst + 0x28u, w6);
    m_st32(m, dst + 0x2cu, w7);
    m_st64(m, dst + 0x30u, 0x000000010000000full);
    m_st64(m, dst + 0x38u, 0xffffffff00000000ull);
    m_st64(m, dst + 0x40u, 0x00000000ffffffffull);
    m_st64(m, dst + 0x48u, vt1);
}

// 13. 0x02b23970 (84i): ModelSceneShadow::drawDepthShadow
ACNH_HOT void hle_game_02b23970(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0xb0ull);
    c->sp = (uint64_t)sp;

    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];

    int32_t core = t45_get_sead_core_id(c, 0x02b2399cull, 0x02b239acull);
    m_st32(m, sp + 0x10u, (uint32_t)core);

    uint32_t cnt = m_ld32(m, x20 + 0x7a8u);
    uint64_t arr = m_ld64(m, x20 + 0x7b0u);
    if (__builtin_expect(arr == 0ull, 0)) {
        c->sp = saved_sp;
        return;
    }
    uint64_t ent = (cnt > (uint32_t)core)
                 ? (arr + (uint64_t)((int64_t)core * 0x28ll))
                 : arr;

    uint32_t w8_arg  = m_ld32(m, x19);
    uint32_t w10_off = m_ld32(m, (uint32_t)ent);
    uint32_t x21     = m_ldp32(m, (uint32_t)ent + 0x10u);
    uint8_t  b20     = m_ld8(m, (uint32_t)ent + 0x20u);
    if (__builtin_expect(x21 == 0u, 0)) {
        if (ent != arr) {
            ent     = arr;
            w10_off = m_ld32(m, (uint32_t)ent);
            x21     = m_ldp32(m, (uint32_t)ent + 0x10u);
            b20     = m_ld8(m, (uint32_t)ent + 0x20u);
        }
        if (x21 == 0u) {
            c->sp = saved_sp;
            return;
        }
    }
    uint32_t w22     = w8_arg + w10_off;

    uint32_t mask = 0x20u;
    if (b20 == 0u) {
        uint32_t b8 = (uint32_t)m_ld8(m, x21 + 8u);
        uint32_t fl = m_ld32(m, x20 + 0x554u);
        if (((1u << (b8 & 31u)) & fl) == 0u) {
            mask = 0xfu;
        } else {
            mask = ((m_ld8(m, x20 + 0x43du) & 2u) == 0u)
                 ? (1u << (w8_arg & 31u))
                 : 0xfu;
        }
    }
    m_st32(m, sp + 0x78u, mask); // x29 - 0x28

    uint16_t h43c = m_ld16(m, x20 + 0x43cu);
    m_st8(m, x21 + 0xbu, (uint8_t)w8_arg);
    uint32_t w9_fl  = ((h43c & 0x4000u) == 0u) ? 0x00400020u : 0x20u;
    uint32_t w20_fl = w9_fl | (((uint32_t)h43c >> 10) & 4u);

    m_st64(m, sp + 0x00u, m_ld64(m, 0x042d0668u) + 0x10ull);
    m_st64(m, sp + 0x08u, 0x039a90beull);

    c->x[0] = (uint64_t)x21;
    c->x[1] = 2ull;
    t45_call_self(c, hle_game_02b08c60, 0x02b08c60ull, 0x02b23a68ull);
    uint64_t rv = c->x[0];

    c->x[0] = (uint64_t)(sp + 0x10u);
    c->x[1] = (uint64_t)sp;
    c->x[2] = rv;
    c->x[3] = (uint64_t)(sp + 0x78u);
    c->x[4] = 9ull;
    c->x[5] = (uint64_t)w22;
    c->x[6] = (uint64_t)w20_fl;
    c->x[7] = 0xffffull;
    t45_call_self(c, hle_game_02adcf60, 0x02adcf60ull, 0x02b23a8cull);

    m_st32(m, sp + 0x50u, m_ld32(m, x19) + 9u);
    m_st32(m, sp + 0x54u, 3u);

    c->x[0] = (uint64_t)x21;
    c->x[1] = m_ld64(m, x19 + 0x10u);
    c->x[2] = (uint64_t)(sp + 0x10u);
    t45_call_weak(c, hle_game_02adea80, 0x02adea80ull, 0x02b23aacull);

    c->sp = saved_sp;
}

// 14. 0x029d92b0 (7i pure leaf): agl::TextureFormat::isSpecial
ACNH_HOT void hle_game_029d92b0(Cpu *c) {
    uint32_t w0 = (uint32_t)c->x[0];
    uint32_t r  = ((w0 > 0x11u) && ((uint32_t)(w0 - 0x2fu) > 0x29u)) ? 1u : 0u;
    c->x[0] = (uint64_t)r;
}

// 15. 0x029d8af0 (44i): agl::TextureSampler::applyTextureData
ACNH_HOT void hle_game_029d8af0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x1  = (uint32_t)c->x[1];
    uint32_t w20 = (uint32_t)c->x[2];

    uint32_t w9  = m_ld32(m, x1 + 0x00u);
    uint32_t w10 = m_ld32(m, x1 + 0x04u);
    uint64_t x11 = m_ld64(m, x1 + 0x08u);
    uint64_t x12 = m_ld64(m, x1 + 0x10u);

    m_st32(m, x19 + 0x00u, w9);
    m_st32(m, x19 + 0x04u, w10);
    m_st64(m, x19 + 0x08u, x11);
    m_st64(m, x19 + 0x10u, x12);

    if ((w20 & 1u) != 0u) {
        c->x[0] = (uint64_t)(x19 + 0x50u);
        t45_tailcall(c, 0x029cc190ull);
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp;

    uint32_t w0_sp = 0u;
    if ((m_ld8(m, x19 + 0x4eu) & 2u) != 0u) {
        c->x[0] = (uint64_t)m_ld16(m, x19 + 0x98u);
        t45_call_self(c, hle_game_029d92b0, 0x029d92b0ull, 0x029d8b58ull);
        w0_sp = (uint32_t)c->x[0];
        w9  = m_ld32(m, x19 + 0x00u);
        w10 = m_ld32(m, x19 + 0x04u);
        x11 = m_ld64(m, x19 + 0x08u);
        x12 = m_ld64(m, x19 + 0x10u);
    }

    m_st32(m, sp + 0x08u, w9);
    m_st32(m, sp + 0x0cu, w10);
    m_st64(m, sp + 0x10u, x11);
    m_st64(m, sp + 0x18u, x12);

    c->x[0] = (uint64_t)(x19 + 0x50u);
    c->x[1] = (uint64_t)(sp + 0x08u);
    c->x[2] = (uint64_t)(x19 + 0x30u);
    c->x[3] = 0ull;
    c->x[4] = m_ld64(m, x19 + 0x90u);
    c->x[5] = (uint64_t)(w0_sp & 1u);
    c->x[6] = ((w20 & 2u) == 0u) ? 1ull : 0ull;
    t45_call_weak(c, hle_game_029cc2d0, 0x029cc2d0ull, 0x029d8b90ull);

    c->sp = saved_sp;
}

// 16. 0x029d8ba0 (9i pure leaf): agl::TextureSampler::setCompSel
ACNH_HOT void hle_game_029d8ba0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t dst = (uint32_t)c->x[0];
    uint32_t src = (uint32_t)c->x[1];
    m_st32(m, dst + 0x18u, m_ld32(m, src + 0x00u));
    m_st32(m, dst + 0x1cu, m_ld32(m, src + 0x04u));
    m_st64(m, dst + 0x20u, m_ld64(m, src + 0x08u));
    m_st64(m, dst + 0x28u, m_ld64(m, src + 0x10u));
}

// 17. 0x029904f0 (3i pure leaf): sead::SafeString::copyPtr
ACNH_HOT void hle_game_029904f0(Cpu *c) {
    uint8_t *m = c->mem;
    m_st64(m, (uint32_t)c->x[0] + 8u, m_ld64(m, (uint32_t)c->x[1] + 8u));
}

// 18. 0x029d8c60 (34i): agl::TextureSampler::updateTextureView
ACNH_HOT void hle_game_029d8c60(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp;

    uint32_t x20 = (uint32_t)c->x[0];

    c->x[0] = (uint64_t)(sp + 8u);
    c->x[1] = (uint64_t)m_ld16(m, x20 + 0x98u);
    t45_call(c, 0x029c8330ull, 0x029d8c84ull);

    m_st32(m, x20 + 0x4au, m_ld32(m, sp + 8u));

    uint32_t w0_sp = 0u;
    if ((m_ld8(m, x20 + 0x4eu) & 2u) != 0u) {
        c->x[0] = (uint64_t)m_ld16(m, x20 + 0x98u);
        t45_call_self(c, hle_game_029d92b0, 0x029d92b0ull, 0x029d8ca4ull);
        w0_sp = (uint32_t)c->x[0];
    }

    m_st32(m, sp + 0x08u, m_ld32(m, x20 + 0x00u));
    m_st32(m, sp + 0x0cu, m_ld32(m, x20 + 0x04u));
    m_st64(m, sp + 0x10u, m_ld64(m, x20 + 0x08u));
    m_st64(m, sp + 0x18u, m_ld64(m, x20 + 0x10u));

    c->x[0] = (uint64_t)(x20 + 0x50u);
    c->x[1] = (uint64_t)(sp + 0x08u);
    c->x[2] = (uint64_t)(x20 + 0x30u);
    c->x[3] = 0ull;
    c->x[4] = m_ld64(m, x20 + 0x90u);
    c->x[5] = (uint64_t)(w0_sp & 1u);
    c->x[6] = 0ull;
    t45_call_weak(c, hle_game_029cc2d0, 0x029cc2d0ull, 0x029d8cd8ull);

    c->sp = saved_sp;
}

// 19. 0x02a09130 (53i): agl::RenderBuffer/TextureSampler::setup
ACNH_HOT void hle_game_02a09130(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sp;

    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t x20 = c->x[1];
    uint32_t w2  = (uint32_t)c->x[2];

    if ((w2 & 1u) != 0u) {
        uint32_t x8 = m_ldp32(m, x19 + 0xa0u);
        uint32_t w2_arg = (m_ld8(m, x8 + 0x84u) == 0u) ? 2u : 0u;
        m_st32(m, sp + 0x18u, m_ld32(m, x8 + 0x20u));
        m_st32(m, sp + 0x1cu, m_ld32(m, x8 + 0x24u));
        m_st64(m, sp + 0x20u, m_ld64(m, x8 + 0x28u));
        m_st64(m, sp + 0x28u, m_ld64(m, x8 + 0x30u));

        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(sp + 0x18u);
        c->x[2] = (uint64_t)w2_arg;
        t45_call_self(c, hle_game_029d8af0, 0x029d8af0ull, 0x02a09184ull);

        uint32_t x8b = m_ldp32(m, x19 + 0xa0u);
        uint64_t x9b = m_ld64(m, x8b + 0x40u);
        if (x9b != 0ull) {
            m_st32(m, sp + 0x00u, m_ld32(m, x8b + 0x38u));
            m_st32(m, sp + 0x04u, m_ld32(m, x8b + 0x3cu));
            m_st64(m, sp + 0x08u, x9b);
            m_st64(m, sp + 0x10u, m_ld64(m, x8b + 0x48u));

            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)sp;
            t45_call_self(c, hle_game_029d8ba0, 0x029d8ba0ull, 0x02a091b4ull);
        }
    }

    uint32_t x8_d0 = m_ldp32(m, x19 + 0xd0u);
    uint32_t w9_idx = (uint32_t)m_ld8(m, x19 + 0x10au);
    uint32_t w10_cnt = m_ld32(m, x8_d0);
    uint64_t arr     = m_ld64(m, x8_d0 + 8u);
    uint64_t ent     = (w10_cnt > w9_idx) ? (arr + (uint64_t)w9_idx * 0xe0ull) : arr;
    uint32_t w8_val  = (uint32_t)m_ld64(m, (uint32_t)ent + 0x28u);
    m_st32(m, x19 + 0xe8u, w8_val);

    c->x[0] = (uint64_t)(x19 + 0xd8u);
    c->x[1] = x20;
    t45_call_self(c, hle_game_029904f0, 0x029904f0ull, 0x02a091e8ull);

    m_st16(m, x19 + 0x10eu, 0u);
    c->x[0] = (uint64_t)x19;
    t45_call_self(c, hle_game_029d8c60, 0x029d8c60ull, 0x02a091f4ull);

    c->sp = saved_sp;
}

// 20. 0x029b5df0 (15i pure leaf): agl::utl::CRC16
ACNH_HOT void hle_game_029b5df0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t p   = (uint32_t)c->x[0];
    uint32_t len = (uint32_t)c->x[1];
    if (len == 0u) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t tbl = m_ldp32(m, 0x04319978u);
    uint32_t crc = 0u;
    for (uint32_t i = 0u; i < len; i++) {
        uint32_t idx = (crc & 0xffu) ^ (uint32_t)m_ld8(m, p + i);
        crc = (uint32_t)m_ld16(m, tbl + (idx << 1)) ^ (crc >> 8);
    }
    c->x[0] = (uint64_t)crc;
}

// 21. 0x029c8860 (2i): agl::detail::SamplerObject::calcHash
ACNH_HOT void hle_game_029c8860(Cpu *c) {
    c->x[1] = 0x26ull;
    t45_tail_self(c, hle_game_029b5df0, 0x029b5df0ull);
}

// 22. 0x029a60e0 (23i pure leaf): sead::Color4f::operator==
ACNH_HOT void hle_game_029a60e0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t a = (uint32_t)c->x[0];
    uint32_t b = (uint32_t)c->x[1];
    uint32_t eq = (m_ldf32(m, a + 0x0u) == m_ldf32(m, b + 0x0u) &&
                   m_ldf32(m, a + 0x4u) == m_ldf32(m, b + 0x4u) &&
                   m_ldf32(m, a + 0x8u) == m_ldf32(m, b + 0x8u) &&
                   m_ldf32(m, a + 0xcu) == m_ldf32(m, b + 0xcu)) ? 1u : 0u;
    c->x[0] = (uint64_t)eq;
}

// 23. 0x029c8870 (55i pure leaf): agl::detail::SamplerObject::operator==
ACNH_HOT void hle_game_029c8870(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t a = (uint32_t)c->x[0];
    uint32_t b = (uint32_t)c->x[1];

    if (m_ld16(m, a + 0x26u) != m_ld16(m, b + 0x26u) ||
        m_ld8(m, a + 0x1cu)  != m_ld8(m, b + 0x1cu)  ||
        m_ld8(m, a + 0x1du)  != m_ld8(m, b + 0x1du)  ||
        m_ld8(m, a + 0x1eu)  != m_ld8(m, b + 0x1eu)  ||
        m_ld8(m, a + 0x1fu)  != m_ld8(m, b + 0x1fu)  ||
        m_ld8(m, a + 0x20u)  != m_ld8(m, b + 0x20u)  ||
        m_ld8(m, a + 0x21u)  != m_ld8(m, b + 0x21u)  ||
        !(m_ldf32(m, a + 0x10u) == m_ldf32(m, b + 0x10u)) ||
        !(m_ldf32(m, a + 0x14u) == m_ldf32(m, b + 0x14u)) ||
        !(m_ldf32(m, a + 0x18u) == m_ldf32(m, b + 0x18u)) ||
        m_ld8(m, a + 0x22u)  != m_ld8(m, b + 0x22u)  ||
        m_ld8(m, a + 0x23u)  != m_ld8(m, b + 0x23u)  ||
        m_ld8(m, a + 0x24u)  != m_ld8(m, b + 0x24u)) {
        c->x[0] = 0ull;
        return;
    }
    t45_tail_self(c, hle_game_029a60e0, 0x029a60e0ull);
}

// 24. 0x029cae80 (160i): agl::detail::SamplerObjectMgr::findOrCreate
ACNH_HOT void hle_game_029cae80(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint64_t x22 = c->x[1];
    uint64_t x21 = c->x[2];
    uint32_t w24_en = m_ld32(m, x20 + 0x5c8u);

    c->x[0] = x22;
    t45_call_self(c, hle_game_029c8860, 0x029c8860ull, 0x029caeb4ull);
    uint32_t w23 = (uint32_t)c->x[0];

    uint32_t cs_va = x20 + 0x560u;
    t45_cs_lock(c, cs_va, 0x029caec4ull);

    uint32_t w24_ret = 0xffffu;
    int hit = 0;

    if ((w24_en & 1u) != 0u) {
        uint32_t w9_cnt = m_ld32(m, x20 + 0x5b0u);
        if (w9_cnt != 0u) {
            uint32_t x8_arr = m_ldp32(m, x20 + 0x5b8u);
            int32_t  hi     = (int32_t)w9_cnt - 1;
            int32_t  lo     = 0;
            uint32_t key16  = w23 & 0xffffu;
            int found_hash  = 0;

            if (hi >= 1) {
                while (lo < hi) {
                    int32_t sum = hi + lo;
                    int32_t mid = (sum < 0 ? (sum + 1) : sum) >> 1;
                    uint32_t ent = m_ldp32(m, (uint32_t)((int64_t)x8_arr + (int64_t)mid * 8ll));
                    int32_t diff = (int32_t)(uint32_t)m_ld16(m, ent + 0x94u) - (int32_t)key16;
                    if (diff == 0) {
                        lo = mid;
                        found_hash = (lo >= 0);
                        goto hash_done;
                    }
                    if (diff < 0) {
                        lo = mid + 1;
                    } else {
                        hi = mid - 1;
                    }
                }
                {
                    uint32_t ent = m_ldp32(m, (uint32_t)((int64_t)x8_arr + (int64_t)lo * 8ll));
                    if ((uint32_t)m_ld16(m, ent + 0x94u) == key16 && lo >= 0) {
                        found_hash = 1;
                    }
                }
            } else {
                uint32_t ent = m_ldp32(m, x8_arr);
                if ((uint32_t)m_ld16(m, ent + 0x94u) == key16) {
                    found_hash = 1;
                }
            }

hash_done:
            if (found_hash) {
                int64_t x25_end = (int64_t)(int32_t)w9_cnt;
                int64_t x27_idx = (int64_t)lo;
                uint32_t cur_cnt = w9_cnt;
                uint32_t cur_arr = x8_arr;

                for (;;) {
                    uint64_t cand;
                    uint64_t lr_eq;
                    if (cur_cnt > (uint32_t)x27_idx) {
                        cand  = m_ld64(m, (uint32_t)((int64_t)cur_arr + (x27_idx << 3)));
                        lr_eq = 0x029cafc4ull;
                    } else {
                        cand  = 0ull;
                        lr_eq = 0x029caf7cull;
                    }
                    c->x[0] = x22;
                    c->x[1] = cand;
                    t45_call_self(c, hle_game_029c8870, 0x029c8870ull, lr_eq);
                    if ((c->x[0] & 1ull) != 0ull) {
                        uint32_t cnt2 = m_ld32(m, x20 + 0x5b0u);
                        uint32_t arr2 = m_ldp32(m, x20 + 0x5b8u);
                        int64_t  idx8 = (int64_t)(int32_t)x27_idx;
                        uint64_t elem = (cnt2 > (uint32_t)x27_idx)
                                      ? m_ld64(m, (uint32_t)((int64_t)arr2 + (idx8 << 3)))
                                      : 0ull;
                        uint64_t base5a8 = m_ld64(m, x20 + 0x5a8u);
                        uint32_t w12_off = (uint32_t)m_ld16(m, x20 + 0x5c0u);
                        uint32_t diff_sh = (uint32_t)((elem - base5a8) >> 5);
                        w24_ret = diff_sh * 0xcccccccdU + w12_off;

                        uint32_t ref_ent = m_ldp32(m, (uint32_t)((int64_t)arr2 + (idx8 << 3)));
                        uint16_t rc      = m_ld16(m, ref_ent + 0x96u);
                        m_st16(m, ref_ent + 0x96u, (uint16_t)(rc + 1u));
                        if (rc == 0u) {
                            uint32_t g_ctx = m_ldp32(m, m_ldp32(m, 0x04319b70u));
                            uint32_t frame = m_ld32(m, g_ctx + 0xcu);
                            uint32_t arr3  = m_ldp32(m, x20 + 0x5b8u);
                            uint32_t ent3  = m_ldp32(m, (uint32_t)((int64_t)arr3 + (idx8 << 3)));
                            m_st32(m, ent3 + 0x90u, frame);
                            m_st16(m, x20 + 0x5c4u, (uint16_t)(m_ld16(m, x20 + 0x5c4u) + 1u));
                        }
                        hit = 1;
                        break;
                    }

                    int64_t next_idx = x27_idx + 1;
                    if (next_idx >= x25_end) break;
                    cur_arr = m_ldp32(m, x20 + 0x5b8u);
                    uint32_t next_ent = m_ldp32(m, (uint32_t)((int64_t)cur_arr + (x27_idx << 3) + 8ll));
                    if ((uint32_t)m_ld16(m, next_ent + 0x94u) != key16) break;
                    cur_cnt = m_ld32(m, x20 + 0x5b0u);
                    x27_idx = next_idx;
                }
            }
        }
    }

    if (!hit) {
        uint32_t w25_start = (uint32_t)m_ld16(m, x20 + 0x5c2u);
        uint32_t w8 = w25_start + 1u;
        int found_slot = 0;

        for (;;) {
            m_st16(m, x20 + 0x5c2u, (uint16_t)w8);
            uint32_t slot = w8 & 0xffffu;
            int32_t  cap  = (int32_t)m_ld32(m, x20 + 0x5a0u);
            if (cap <= (int32_t)slot) break;
            c->x[0] = (uint64_t)x20;
            c->x[1] = (uint64_t)slot;
            c->x[2] = x22;
            c->x[3] = (uint64_t)w23;
            c->x[4] = x21;
            t45_call(c, 0x029cb100ull, 0x029cb020ull);
            if ((uint32_t)c->x[0] != 0xffffffffu) {
                w24_ret = (uint32_t)c->x[0];
                found_slot = 1;
                break;
            }
            w8 = (uint32_t)m_ld16(m, x20 + 0x5c2u) + 1u;
        }

        if (!found_slot) {
            m_st16(m, x20 + 0x5c2u, 0u);
            if (w25_start != 0u) {
                uint32_t w8b = 0u;
                for (;;) {
                    c->x[0] = (uint64_t)x20;
                    c->x[1] = (uint64_t)(w8b & 0xffffu);
                    c->x[2] = x22;
                    c->x[3] = (uint64_t)w23;
                    c->x[4] = x21;
                    t45_call(c, 0x029cb100ull, 0x029cb050ull);
                    if ((uint32_t)c->x[0] != 0xffffffffu) {
                        w24_ret = (uint32_t)c->x[0];
                        break;
                    }
                    w8b = (uint32_t)m_ld16(m, x20 + 0x5c2u) + 1u;
                    m_st16(m, x20 + 0x5c2u, (uint16_t)w8b);
                    if (w25_start <= (w8b & 0xffffu)) {
                        w24_ret = 0xffffu;
                        break;
                    }
                }
            } else {
                w24_ret = 0xffffu;
            }
        }
    }

    t45_cs_unlock(c, cs_va, 0x029cb080ull);
    c->x[0] = (uint64_t)(w24_ret & 0xffffu);
}

// 25. 0x029503d0 (72i): nn::g3d::ResShaderParam::CopyUniform
ACNH_HOT void hle_game_029503d0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t param = (uint32_t)c->x[0];
    uint32_t dst   = (uint32_t)c->x[1];
    uint32_t src   = (uint32_t)c->x[2];
    uint32_t typ   = (uint32_t)m_ld8(m, param + 0x10u);

    if (typ <= 0xfu) {
        uint64_t sz = (uint64_t)(((typ & 3u) << 2) + 4u);
        t45_memcpy_guest_tail(c, dst, src, sz);
        return;
    }
    if (typ <= 0x1bu) {
        int32_t  w9   = (int32_t)(typ - 0x10u) >> 2;
        int32_t  rows = w9 + 2;
        if (rows < 1) return;
        uint32_t rsz  = ((typ & 3u) << 2) + 4u;
        int32_t  rem  = rows & 3;
        int32_t  n4   = rows - rem;
        static const uint64_t k_lr4[4] = {
            0x02950468ull, 0x0295047cull, 0x02950490ull, 0x029504a4ull
        };
        for (int32_t r = 0; r < n4; r += 4) {
            for (int32_t j = 0; j < 4; j++) {
                t45_memcpy_guest(c, dst + ((uint32_t)j << 4), src, (uint64_t)rsz, k_lr4[j]);
                src += rsz;
            }
            dst += 0x40u;
        }
        for (int32_t r = 0; r < rem; r++) {
            t45_memcpy_guest(c, dst, src, (uint64_t)rsz, 0x029504ccull);
            dst += 0x10u;
            src += rsz;
        }
    }
}

// 26. 0x02960600 (104i): nn::g3d::MaterialObj::CalculateMaterial dirty-bit iterator
ACNH_HOT void hle_game_02960600(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint32_t x2_mask_arr = (uint32_t)c->x[2];

    uint32_t res_mat = m_ldp32(m, x21);
    uint32_t n_words = ((uint32_t)m_ld16(m, res_mat + 0x9eu) + 0x1fu) >> 5;
    if (n_words == 0u) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0xc0ull);
    c->sp = (uint64_t)sp;

    uint32_t static_mask_arr = m_ldp32(m, res_mat + 0x78u);

    for (uint32_t wi = 0u; wi < n_words; wi++) {
        uint32_t off = wi << 2;
        uint32_t w23 = m_ld32(m, static_mask_arr + off) | m_ld32(m, x2_mask_arr + off);
        if (w23 == 0u) continue;

        uint32_t w24_base = wi << 5;
        do {
            // Exact equivalent of the 25-insn SWAR highest-set-bit scan: 31 - clz(w23).
            uint32_t w26 = 31u - (uint32_t)__builtin_clz(w23);
            int32_t  idx = (int32_t)(w26 + w24_base);
            uint32_t p_arr = m_ldp32(m, m_ldp32(m, x21) + 0x50u);
            uint32_t x2_param = (uint32_t)((int64_t)p_arr + ((int64_t)idx << 5));
            uint32_t x22_dst  = (uint32_t)((int64_t)x20 + (int64_t)(int32_t)m_ld32(m, x2_param + 0x14u));
            uint32_t x8_src   = m_ldp32(m, x21 + 0x48u) + (uint32_t)m_ld16(m, x2_param + 0x12u);
            uint64_t cb_fn    = m_ld64(m, x2_param);

            if (cb_fn != 0ull) {
                c->x[0] = (uint64_t)(sp + 0x20u);
                c->x[1] = (uint64_t)x8_src;
                c->x[2] = (uint64_t)x2_param;
                c->x[3] = m_ld64(m, x21 + 0x68u);
                t45_call(c, cb_fn, 0x0296071cull);

                int64_t  rnd = (int64_t)(0x00000000c0000000ull + (c->x[0] << 30)) >> 32;
                uint64_t len = (uint64_t)rnd << 2;
                t45_memcpy_guest(c, x22_dst, sp + 0x20u, len, 0x02960738ull);
            } else {
                c->x[0] = (uint64_t)x2_param;
                c->x[1] = (uint64_t)x22_dst;
                c->x[2] = (uint64_t)x8_src;
                t45_call_self(c, hle_game_029503d0, 0x029503d0ull, 0x0296075cull);
            }
            w23 ^= (1u << w26);
        } while (w23 != 0u);
    }

    c->sp = saved_sp;
}

// 27. 0x02963cf0 (67i pure leaf): nn::g3d::SubMeshRange::Intersect
ACNH_HOT void hle_game_02963cf0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t dst = (uint32_t)c->x[0];
    uint32_t p1  = (uint32_t)c->x[1];
    uint32_t p2  = (uint32_t)c->x[2];

    uint32_t s1 = (uint32_t)m_ld16(m, p1);
    uint32_t s2 = (uint32_t)m_ld16(m, p2);
    uint32_t a  = (s1 > s2) ? p2 : p1;
    uint32_t b  = (s1 > s2) ? p1 : p2;
    uint32_t ca = (uint32_t)m_ld16(m, a + 2u);
    uint32_t out_cnt = 0u;

    if (ca != 0u) {
        for (;;) {
            uint32_t cb = (uint32_t)m_ld16(m, b + 2u);
            if (cb == 0u) break;

            uint32_t a_end = (uint32_t)m_ld16(m, a) + ca;
            uint32_t b_beg = (uint32_t)m_ld16(m, b);
            if (a_end <= b_beg) {
                a += 6u;
                uint32_t na_beg = (uint32_t)m_ld16(m, a);
                if (na_beg > b_beg) {
                    uint32_t tmp = a;
                    a = b;
                    b = tmp;
                }
                ca = (uint32_t)m_ld16(m, a + 2u);
                if (ca == 0u) break;
                continue;
            }

            uint32_t b_end = b_beg + cb;
            if (a_end < b_end) {
                m_st16(m, dst + 0u, (uint16_t)b_beg);
                uint32_t b_beg2 = (uint32_t)m_ld16(m, b);
                m_st16(m, dst + 2u, (uint16_t)(a_end - b_beg2));
                uint32_t fa = (uint32_t)m_ld16(m, a + 4u);
                uint32_t fb = (uint32_t)m_ld16(m, b + 4u);
                m_st16(m, dst + 4u, (uint16_t)((fa < fb) ? fb : fa));
                uint32_t next_a = a + 6u;
                out_cnt++;
                dst += 6u;
                a = b;
                b = next_a;
            } else {
                uint32_t b_word = m_ld32(m, b);
                uint32_t b_f    = (uint32_t)m_ld16(m, b + 4u);
                m_st16(m, dst + 4u, (uint16_t)b_f);
                m_st32(m, dst + 0u, b_word);
                uint32_t fa = (uint32_t)m_ld16(m, a + 4u);
                uint32_t fb = (uint32_t)m_ld16(m, b + 4u);
                b += 6u;
                m_st16(m, dst + 4u, (uint16_t)((fa < fb) ? fb : fa));
                dst += 6u;
                out_cnt++;
            }
            ca = (uint32_t)m_ld16(m, a + 2u);
            if (ca == 0u) break;
        }
    }

    m_st16(m, dst + 4u, 0u);
    m_st32(m, dst + 0u, 0u);
    c->x[0] = (uint64_t)out_cnt;
}

// Helper for 0x02965ca0: exact ARM64 frustum vs AABB visibility test (0-ULP + NaN exact)
ACNH_ALWAYS_INLINE int t45_aabb_in_frustum(const uint8_t *m, uint32_t frust, uint32_t box_va) {
    if (m_ld32(m, frust + 0xe4u) != 0u) {
        float fmin0 = m_ldf32(m, frust + 0x00u);
        float bmax0 = m_ldf32(m, box_va + 0x10u);
        if (fmin0 > bmax0) return 0;
        float bmin0 = m_ldf32(m, box_va + 0x00u);
        float fmax0 = m_ldf32(m, frust + 0x10u);
        float fmin1 = m_ldf32(m, frust + 0x04u);
        float bmax1 = m_ldf32(m, box_va + 0x14u);
        float bmin1 = m_ldf32(m, box_va + 0x04u);
        float fmax1 = m_ldf32(m, frust + 0x14u);
        float fmin2 = m_ldf32(m, frust + 0x08u);
        float bmax2 = m_ldf32(m, box_va + 0x18u);
        float bmin2 = m_ldf32(m, box_va + 0x08u);
        float fmax2 = m_ldf32(m, frust + 0x18u);
        if (bmin0 > fmax0 || fmin1 > bmax1 || bmin1 > fmax1 || fmin2 > bmax2 || bmin2 > fmax2) {
            return 0;
        }
    }

    int32_t n_planes = (int32_t)m_ld32(m, frust + 0xe0u);
    if (n_planes < 1) return 1;

    float bmin0 = m_ldf32(m, box_va + 0x00u);
    float bmin1 = m_ldf32(m, box_va + 0x04u);
    float bmin2 = m_ldf32(m, box_va + 0x08u);
    float bmax0 = m_ldf32(m, box_va + 0x10u);
    float bmax1 = m_ldf32(m, box_va + 0x14u);
    float bmax2 = m_ldf32(m, box_va + 0x18u);

    uint32_t p = frust + 0x30u;
    for (int32_t i = 0; i < n_planes; i++, p += 0x20u) {
        float nx = m_ldf32(m, p - 0x10u);
        float ny = m_ldf32(m, p - 0x0cu);
        float nz = m_ldf32(m, p - 0x08u);
        float nw = m_ldf32(m, p - 0x04u);
        // ARM64 `fcmp sn, #0.0; fcsel d, bmax, bmin, lt` -> lt is true when < 0.0f OR NaN.
        float vx = !(nx >= 0.0f) ? bmax0 : bmin0;
        float vy = !(ny >= 0.0f) ? bmax1 : bmin1;
        float vz = !(nz >= 0.0f) ? bmax2 : bmin2;
        float p0 = nx * vx;
        float p1 = ny * vy;
        float p2 = nz * vz;
        float p3 = nw * 0.0f;
        // Exact ARM64 NEON reduction: ext(8) + fadd.2s + faddp.2s + fadd d
        float sum = ((p2 + p0) + (p3 + p1)) + m_ldf32(m, p);
        if (sum > 0.0f) return 0;
    }
    return 1;
}

// 28. 0x02965ca0 (190i pure leaf): nn::g3d::ShapeObj::TestSubMeshFrustum
ACNH_HOT void hle_game_02965ca0(Cpu *c) {
    uint8_t *m     = c->mem;
    uint32_t self  = (uint32_t)c->x[0];
    uint32_t state = (uint32_t)c->x[1];
    uint32_t frust = (uint32_t)c->x[2];
    int32_t  w3    = (int32_t)(uint32_t)c->x[3];

    uint32_t res_shp = m_ldp32(m, self);
    int32_t  n_mesh  = (int32_t)(uint32_t)m_ld8(m, res_shp + 0x5bu);
    if (n_mesh <= w3) {
        c->x[0] = 0ull;
        return;
    }

    uint32_t mesh_arr = m_ldp32(m, res_shp + 0x18u);
    uint32_t base_sm  = 0u;
    if (w3 >= 1) {
        for (int32_t i = 0; i < w3; i++) {
            base_sm += (uint32_t)m_ld16(m, mesh_arr + (uint32_t)i * 0x38u + 0x34u);
        }
    }

    uint32_t box_base = m_ldp32(m, self + 0x40u) + (base_sm << 5);
    int32_t  w10_end  = (int32_t)(uint32_t)m_ld16(m, (uint32_t)((int64_t)mesh_arr + (int64_t)w3 * 0x38ll) + 0x34u);
    int32_t  w8       = (int32_t)m_ld32(m, state);
    m_st32(m, state + 8u, (uint32_t)w8);

    uint32_t ret_val = 0u;
    while (w8 < w10_end) {
        uint32_t box_va = (uint32_t)((int64_t)box_base + ((int64_t)w8 << 5));
        if (t45_aabb_in_frustum(m, frust, box_va)) {
            ret_val = 1u;
            break;
        }
        w8++;
        m_st32(m, state + 8u, (uint32_t)w8);
    }

    int32_t w11 = w8 + 1;
    m_st32(m, state, (uint32_t)w11);
    while (w11 < w10_end) {
        uint32_t box_va = (uint32_t)((int64_t)box_base + ((int64_t)w11 << 5));
        if (!t45_aabb_in_frustum(m, frust, box_va)) break;
        w11++;
        m_st32(m, state, (uint32_t)w11);
    }

    m_st32(m, state + 0xcu, (uint32_t)(w11 - w8));
    c->x[0] = (uint64_t)ret_val;
}

// 29. 0x02953b80 (18i pure leaf): nn::g3d::ResSkeleton::GetBranchEnd
ACNH_HOT void hle_game_02953b80(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t skel = (uint32_t)c->x[0];
    int32_t  idx  = (int32_t)(uint32_t)c->x[1];

    uint32_t arr   = m_ldp32(m, skel + 0x10u);
    uint32_t bone  = (uint32_t)((int64_t)arr + (int64_t)idx * 0x60ll);
    int32_t  w9    = (idx != 0) ? (int32_t)(uint32_t)m_ld16(m, bone + 0x2au) : -1;
    int64_t  n_bon = (int64_t)(uint32_t)m_ld16(m, skel + 0x38u);

    int64_t  cur   = (int64_t)idx + 1;
    uint32_t p     = bone + 0x8au;
    while (cur < n_bon) {
        int32_t par = (int32_t)(uint32_t)m_ld16(m, p);
        p += 0x60u;
        if (w9 >= par) break;
        cur++;
    }
    c->x[0] = (uint64_t)cur;
}

// 30. 0x02abf9b0 (138i): gsys::Model::buildBoneVisibilityMask
ACNH_HOT void hle_game_02abf9b0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x1  = (uint32_t)c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];

    if ((int32_t)m_ld32(m, x1 + 0x30u) < 1) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x70ull);
    c->sp = (uint64_t)sp;

    uint64_t vt_init = m_ld64(m, 0x042e8450u) + 0x10ull;
    uint64_t x26     = 0ull;
    int      guard_done = 0;

    for (;;) {
        uint32_t cap = m_ld32(m, x19);
        uint32_t row = (x26 < (uint64_t)cap)
                     ? (m_ldp32(m, x19 + 8u) + ((uint32_t)x26 << 7))
                     : 0u;
        memset(m + row, 0xff, 0x80u);

        uint32_t arr38 = m_ldp32(m, x1 + 0x38u);
        uint32_t ent   = m_ldp32(m, arr38 + ((uint32_t)x26 << 3));
        uint32_t x25   = m_ldp32(m, ent);

        if (__builtin_expect(!guard_done, 0)) {
            uint32_t guard_va = m_ldp32(m, 0x042e8440u);
            if ((t45_ldarb(m, guard_va) & 1u) != 0u) {
                guard_done = 1;
            } else {
                c->x[0] = (uint64_t)guard_va;
                t45_call(c, 0x0320e3e0ull, 0x02abfa10ull);
                if ((uint32_t)c->x[0] != 0u) {
                    m_st64(m, m_ldp32(m, 0x042e8448u), vt_init);
                    c->x[0] = m_ld64(m, 0x042e8440u);
                    t45_call(c, 0x0320e3f0ull, 0x02abfa30ull);
                    guard_done = 1;
                }
            }
        }

        c->x[0] = (uint64_t)x25;
        c->x[1] = m_ld64(m, 0x042e8448u);
        t45_call(c, m_ld64(m, m_ldp32(m, x25)), 0x02abfaa4ull);
        uint32_t is_match = (uint32_t)c->x[0];

        uint32_t h1c = (uint32_t)m_ld16(m, x21 + 0x1cu);
        uint32_t w8  = m_ld32(m, x21 + 8u);
        uint32_t cnt = (w8 < h1c) ? w8 : h1c;
        if (cnt != 0u) {
            uint32_t x9_obj  = ((is_match & 1u) != 0u) ? x25 : 0u;
            uint32_t x22_fl  = m_ldp32(m, x21 + 0x10u);
            uint32_t x23_sk  = m_ldp32(m, x9_obj + 0x110u);
            for (uint32_t x24 = 0u; x24 < cnt; x24++) {
                c->x[0] = (uint64_t)x21;
                c->x[1] = (uint64_t)x24;
                t45_call(c, m_ld64(m, m_ldp32(m, x21) + 0x20u), 0x02abfae4ull);
                uint32_t res_p = (uint32_t)c->x[0];
                int32_t  s0    = (int32_t)(int16_t)m_ld16(m, res_p);
                if (x26 == (uint64_t)(uint32_t)s0) {
                    int32_t w25 = (int32_t)(int16_t)m_ld16(m, res_p + 2u);
                    int8_t  sb  = (int8_t)m_ld8(m, x22_fl + x24);
                    int32_t w0_end;
                    if (sb < 0) {
                        c->x[0] = m_ld64(m, x23_sk);
                        c->x[1] = (uint64_t)(uint32_t)w25;
                        t45_call_self(c, hle_game_02953b80, 0x02953b80ull, 0x02abfb20ull);
                        w0_end = (int32_t)(uint32_t)c->x[0];
                        if (w0_end <= w25) continue;
                    } else {
                        w0_end = w25 + 1;
                    }
                    do {
                        uint32_t cap2 = m_ld32(m, x19);
                        uint8_t  fl   = m_ld8(m, x22_fl + x24);
                        uint32_t r2   = (x26 < (uint64_t)cap2)
                                      ? (m_ldp32(m, x19 + 8u) + ((uint32_t)x26 << 7))
                                      : 0u;
                        if ((uint32_t)w25 <= 0x3ffu) {
                            uint32_t woff = ((uint32_t)w25 >> 5) << 2;
                            uint32_t bit  = 1u << ((uint32_t)w25 & 31u);
                            uint32_t val  = m_ld32(m, r2 + woff);
                            if ((fl & 2u) != 0u) {
                                val &= ~bit;
                            } else {
                                val |= bit;
                            }
                            m_st32(m, r2 + woff, val);
                        }
                        w25++;
                    } while (w25 != w0_end);
                }
            }
        }

        int64_t n_mdl = (int64_t)(int32_t)m_ld32(m, x1 + 0x30u);
        x26++;
        if ((int64_t)x26 >= n_mdl) break;
    }

    c->sp = saved_sp;
}

// ============================================================================
// GROUP 3: Stage-0 / Stage-2 / Stage-8 JQ Hot Leaves (17 PCs)
// ============================================================================

// 31. 0x02b53b70 (24i pure leaf): gsys::ModelPassMgr::registerScene
ACNH_HOT void hle_game_02b53b70(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    int32_t  w1  = (int32_t)(uint32_t)c->x[1];
    uint64_t x2  = c->x[2];

    uint32_t slot = (uint32_t)((int64_t)x0 + (int64_t)w1 * 0x50ll);
    int32_t  cnt  = (int32_t)m_ld32(m, slot + 0x538u);
    if (cnt >= 1) {
        uint32_t arr = slot + 0x4f8u;
        for (int32_t i = 0; i < cnt; i++) {
            if (m_ld64(m, arr + ((uint32_t)i << 3)) == x2) return;
        }
    }
    m_st32(m, slot + 0x538u, (uint32_t)(cnt + 1));
    m_st64(m, (uint32_t)((int64_t)slot + ((int64_t)cnt << 3)) + 0x4f8u, x2);
}

// 32. 0x02af2f70 (120i): gsys::ModelScene::calcPassTable
ACNH_HOT void hle_game_02af2f70(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint32_t x20   = m_ldp32(m, m_ldp32(m, 0x042e7db8u));
    uint32_t p5620 = m_ldp32(m, x19 + 0x5620u);
    m_st64(m, p5620 + 0x358u, (uint64_t)x19);
    memset(m + p5620 + 0x23cu, 0, 0x100u);

    uint32_t w22 = m_ld32(m, x19 + 0x108u);
    if (w22 == 0u) return;

    uint32_t x24 = m_ldp32(m, x19 + 0x110u);
    for (uint32_t x23 = 0u; x23 < w22; x23++) {
        uint32_t x28 = x24 + x23 * 0x430u + 0x3e0u;
        uint32_t x8  = m_ldp32(m, x28);
        if ((int32_t)m_ld32(m, x8 + 0x108u) < 0) continue;

        uint32_t w26 = 1u << (x23 & 31u);
        uint32_t x27 = 0x21u;
        for (;;) {
            uint32_t x25 = x27 - 0x21u;
            uint32_t w21 = (x25 == 0u) ? 0x3fu : m_ld32(m, x8 + (x27 << 2));

            c->x[0] = (uint64_t)x20;
            c->x[1] = (uint64_t)w21;
            c->x[2] = m_ld64(m, x19 + 0x5620u);
            t45_call_self(c, hle_game_02b53b70, 0x02b53b70ull, 0x02af3100ull);

            uint32_t tbl_base = m_ldp32(m, x19 + 0x5620u) + 0x23cu;
            uint32_t rd_va    = (uint32_t)((int64_t)tbl_base + ((int64_t)(int32_t)w21 << 2));
            uint32_t wr_va    = tbl_base + (w21 << 2);
            m_st32(m, wr_va, m_ld32(m, rd_va) | w26);

            x27++;
            x8 = m_ldp32(m, x28);
            if ((int64_t)(uint64_t)x25 >= (int64_t)(int32_t)m_ld32(m, x8 + 0x108u)) break;
        }
    }
}

// 33. 0x02b0a630 (11i pure leaf): gsys::ModelSceneEnv::isEnvDirty
ACNH_HOT void hle_game_02b0a630(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    if ((m_ld16(m, x0 + 0x10u) & 0x108u) != 0u) {
        c->x[0] = 1ull;
        return;
    }
    uint32_t v = m_ld32(m, x0 + 0x20u) - 1u;
    c->x[0] = (v < 2u) ? 1ull : 0ull;
}

// 34. 0x02aeefe0 (64i): gsys::ModelScene::calcFlagMask
ACNH_HOT void hle_game_02aeefe0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w1  = (uint32_t)c->x[1];

    uint32_t p55e4 = x19 + 0x55e4u;
    uint32_t p55e0 = x19 + 0x55e0u;
    m_st32(m, p55e4, w1);
    uint32_t w9 = m_ld32(m, p55e0) | 0x38u;
    m_st32(m, p55e0, w9);

    uint64_t p4f30 = m_ld64(m, x19 + 0x4f30u);
    uint32_t w8_env = 0u;
    if (p4f30 != 0ull) {
        c->x[0] = p4f30;
        t45_call_self(c, hle_game_02b0a630, 0x02b0a630ull, 0x02aef020ull);
        w9 = m_ld32(m, p55e0);
        if ((c->x[0] & 1ull) != 0ull) {
            w9 &= 0xffffffcfu;
            m_st32(m, p55e0, w9);
            w8_env = ((m_ld8(m, x19 + 0x55eeu) & 4u) == 0u) ? 1u : 0u;
        } else {
            w9 |= 0x30u;
            m_st32(m, p55e0, w9);
            w8_env = 0u;
        }
    }

    uint8_t b55e4 = m_ld8(m, p55e4);
    if ((w9 & 8u) != 0u && (b55e4 & 1u) != 0u) {
        w9 |= 8u;
    } else {
        w9 &= ~8u;
    }
    m_st32(m, p55e0, w9);

    if ((w9 & 0x10u) != 0u && (b55e4 & 2u) != 0u) {
        w9 |= 0x10u;
    } else {
        w9 &= ~0x10u;
    }
    m_st32(m, p55e0, w9);

    if ((w9 & 0x20u) != 0u && (b55e4 & 4u) != 0u) {
        w9 |= 0x20u;
    } else {
        w9 &= ~0x20u;
    }
    m_st32(m, p55e0, w9);

    uint32_t v2ec8 = m_ld32(m, x19 + 0x2ec8u);
    m_st32(m, x19 + 0x2ec8u, (w8_env != 0u) ? (v2ec8 | 1u) : (v2ec8 & ~1u));
}

// 35. 0x02a29a70 (65i pure leaf): agl::lyr::RenderDLManager::swapBuffer
ACNH_HOT void hle_game_02a29a70(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t w1 = (uint32_t)c->x[1];

    uint64_t v98  = (uint64_t)m_ld32(m, x0 + 0x98u);
    uint64_t m118 = m_ld64(m, x0 + 0x118u);
    if (m118 < v98) { m118 = v98; m_st64(m, x0 + 0x118u, m118); }
    m_st32(m, x0 + 0x98u, 0u);

    uint64_t m120 = m_ld64(m, x0 + 0x120u);
    uint64_t va8  = (uint64_t)m_ld32(m, x0 + 0xa8u);
    if (m120 < va8) { m120 = va8; m_st64(m, x0 + 0x120u, m120); }
    m_st32(m, x0 + 0xa8u, 0u);

    uint64_t vc0 = (uint64_t)m_ld32(m, x0 + 0xc0u);
    if (m118 < vc0) { m118 = vc0; m_st64(m, x0 + 0x118u, m118); }
    m_st32(m, x0 + 0xc0u, 0u);

    uint64_t vd0 = (uint64_t)m_ld32(m, x0 + 0xd0u);
    if (m120 < vd0) { m120 = vd0; m_st64(m, x0 + 0x120u, m120); }
    m_st32(m, x0 + 0xd0u, 0u);

    uint64_t ve8 = (uint64_t)m_ld32(m, x0 + 0xe8u);
    if (m118 < ve8) { m118 = ve8; m_st64(m, x0 + 0x118u, m118); }
    m_st32(m, x0 + 0xe8u, 0u);

    uint64_t vf8 = (uint64_t)m_ld32(m, x0 + 0xf8u);
    if (m120 < vf8) { m120 = vf8; m_st64(m, x0 + 0x120u, m120); }
    m_st32(m, x0 + 0xf8u, 0u);

    m_st32(m, x0 + 0x80u, 0u);
    if ((w1 & 1u) != 0u) {
        uint32_t cur = (uint32_t)m_ld8(m, x0 + 0x111u) + 1u;
        uint32_t mod = (uint32_t)m_ld8(m, x0 + 0x110u);
        uint32_t q   = (mod != 0u) ? (cur / mod) : 0u;
        m_st8(m, x0 + 0x111u, (uint8_t)(cur - q * mod));
    }
}

// 36. 0x029b6380 (21i pure leaf): sead::JobQueue::clear
ACNH_HOT void hle_game_029b6380(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    m_st32(m, x0 + 0x74u, 5u);
    int32_t cnt = (int32_t)m_ld32(m, x0 + 0x90u);
    if (cnt >= 1) {
        int32_t i = 0;
        do {
            uint32_t arr = m_ldp32(m, x0 + 0x98u);
            uint32_t idx = ((uint32_t)cnt > (uint32_t)i) ? (uint32_t)i : 0u;
            m_st32(m, arr + (idx << 2), 0u);
            i++;
            cnt = (int32_t)m_ld32(m, x0 + 0x90u);
        } while (i < cnt);
    }
    m_st64(m, x0 + 0xc0u, 0ull);
    m_st32(m, x0 + 0x18u, 0u);
}

// 37. 0x029b6290 (12i pure leaf): sead::JobQueue::setCoreMask
ACNH_HOT void hle_game_029b6290(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t w1 = (uint32_t)c->x[1];
    uint32_t w2 = (uint32_t)c->x[2];
    uint32_t v  = (w2 != 0u) ? w2 : 1u;
    uint32_t dst = (w1 < 3u) ? (x0 + 0x58u + (w1 << 2)) : (x0 + 0x58u);
    m_st32(m, dst, v);
}

// 38. 0x029b62c0 (26i pure leaf): sead::JobQueue::setAllCoreMasks
ACNH_HOT void hle_game_029b62c0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t w1 = (uint32_t)c->x[1];
    uint32_t v  = (w1 != 0u) ? w1 : 1u;
    m_st32(m, x0 + 0x58u, v);
    m_st32(m, x0 + 0x5cu, v);
    m_st32(m, x0 + 0x60u, v);
}

// 39. 0x029b6340 (14i pure leaf): sead::JobQueue::pushJob
ACNH_HOT void hle_game_029b6340(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint64_t x1 = c->x[1];
    m_st32(m, x0 + 0x74u, 3u);
    int32_t  cnt = (int32_t)m_ld32(m, x0 + 0xc0u);
    uint32_t cap = m_ld32(m, x0 + 0xb0u);
    if ((uint32_t)cnt >= cap) {
        c->x[0] = 0ull;
        return;
    }
    m_st32(m, x0 + 0xc0u, (uint32_t)(cnt + 1));
    uint32_t arr = m_ldp32(m, x0 + 0xb8u);
    m_st64(m, (uint32_t)((int64_t)arr + ((int64_t)cnt << 3)), x1);
    c->x[0] = 1ull;
}

// 40. 0x02ac4220 (30i pure leaf): gsys::ModelBufferPool::flip
ACNH_HOT void hle_game_02ac4220(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint64_t x1 = c->x[1];

    uint8_t  b    = (uint8_t)(1u - (uint32_t)m_ld8(m, x0 + 0xa8u));
    uint32_t sz   = m_ld32(m, x0 + 0x10u);
    uint64_t base = m_ld64(m, x0 + 8u);
    m_st8(m, x0 + 0xa8u, b);

    if (x1 != 0ull) {
        uint32_t part = (uint32_t)(((uint64_t)sz * 0xaaaaaaabull) >> 33) & 0x7fffffc0u;
        m_st64(m, x0 + 0x18u, base);
        m_st64(m, x0 + 0x20u, base);
        m_st32(m, x0 + 0x28u, part);
        uint64_t b1 = base + (uint64_t)part;
        m_st64(m, x0 + 0x48u, b1);
        m_st64(m, x0 + 0x50u, b1);
        m_st32(m, x0 + 0x58u, part);
        uint64_t b2 = base + (uint64_t)(part << 1);
        m_st64(m, x0 + 0x78u, b2);
        m_st64(m, x0 + 0x80u, b2);
        m_st32(m, x0 + 0x88u, part);
    } else {
        m_st32(m, x0 + 0x28u, sz);
        m_st32(m, x0 + 0x58u, sz);
        m_st32(m, x0 + 0x88u, sz);
        m_st64(m, x0 + 0x18u, base);
        m_st64(m, x0 + 0x20u, base);
        m_st64(m, x0 + 0x48u, base);
        m_st64(m, x0 + 0x50u, base);
        m_st64(m, x0 + 0x78u, base);
        m_st64(m, x0 + 0x80u, base);
    }
}

// 41. 0x02b55a10 (1i pure ret): gsys::SystemTask::postPushNoop
ACNH_HOT void hle_game_02b55a10(Cpu *c) {
    (void)c;
}

// 42. 0x02b52030 (39i): gsys::SystemTask::pushModelJob
ACNH_HOT void hle_game_02b52030(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t x20 = c->x[1];
    if (m_ld32(m, x19 + 0x398u) == 2u) return;

    if (x20 != 0ull) {
        uint32_t x21 = x19 + 0x2a8u;
        c->x[0] = (uint64_t)x21;
        t45_call_self(c, hle_game_029b6380, 0x029b6380ull, 0x02b52068ull);

        c->x[0] = (uint64_t)x21;
        c->x[1] = 1ull;
        t45_call_self(c, hle_game_029b62c0, 0x029b62c0ull, 0x02b52074ull);

        m_st32(m, x19 + 0x390u, 0u);
        c->x[0] = (uint64_t)x21;
        c->x[1] = (uint64_t)(x19 + 0x370u);
        t45_call_self(c, hle_game_029b6340, 0x029b6340ull, 0x02b52084ull);

        uint32_t w3 = m_ld32(m, m_ldp32(m, 0x04319908u));
        c->x[0] = x20;
        c->x[1] = 0x0399586eull;
        c->x[2] = (uint64_t)x21;
        c->x[3] = (uint64_t)w3;
        c->x[4] = 0ull;
        c->x[5] = 0ull;
        t45_call_weak(c, hle_game_029b6b90, 0x029b6b90ull, 0x02b520acull);
    } else {
        c->x[0] = (uint64_t)(x19 + 0x370u);
        t45_call_weak(c, hle_game_02b520d0, 0x02b520d0ull, 0x02b520b8ull);
    }

    c->x[0] = (uint64_t)(x19 + 0x50u);
    t45_tail_self(c, hle_game_02b55a10, 0x02b55a10ull);
}

// 43. 0x02bb2040 (80i FP): aal::FadeValue::calc
ACNH_HOT void hle_game_02bb2040(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    float s1 = m_ldf32(m, x19 + 0x10u);
    float s0 = m_ldf32(m, x19 + 0x18u);
    if (s1 == s0) return;

    s1 = m_ldf32(m, x19 + 0x14u);
    m_stf32(m, x19 + 0x10u, s1);
    if (s1 == s0) {
        m_st32(m, x19 + 8u, m_ld32(m, x19 + 0xcu));
        return;
    }

    uint32_t mode = m_ld32(m, x19 + 0x20u);
    if (mode != 0u) {
        float s2 = m_ldf32(m, x19 + 0x24u);
        if (!(s2 == 0.0f)) {
            float s8 = (s1 >= 0.0f) ? 1.0f : -1.0f;
            float a0 = !(s1 >= 0.0f) ? t45_fneg_f32(s1) : s1;
            float t  = t45_fmin_f32(a0 / s2, 1.0f);
            uint32_t m2 = m_ld32(m, x19 + 0x20u);
            if (m2 == 1u) {
                float p1 = s8 * t;
                float p2 = t * p1;
                s1 = s2 * p2;
            } else if (m2 == 2u) {
                float sq = t45_sqrtf(t);
                if (sq != sq) {
                    t45_v_setf32_zero_hi(c, 0u, t);
                    t45_call(c, 0x0320e570ull, 0x02bb2114ull);
                    sq = t45_v_get_f32(c, 0u);
                }
                s1 = (s8 * sq) * m_ldf32(m, x19 + 0x24u);
            } else if (m2 == 3u) {
                float arg = t * m_ldf32(m, 0x039d5fbcu);
                t45_v_setf32_zero_hi(c, 0u, arg);
                t45_call(c, 0x0320e580ull, 0x02bb20fcull);
                float sv = t45_v_get_f32(c, 0u);
                s1 = (s8 * sv) * m_ldf32(m, x19 + 0x24u);
            }
        }
    }
    m_stf32(m, x19 + 8u, s1);

    uint32_t sys = m_ldp32(m, m_ldp32(m, 0x04300388u));
    uint32_t fi  = m_ldp32(m, sys + 0x10u);
    float dt     = m_ldf32(m, fi + 0x1cu);
    float cur    = m_ldf32(m, x19 + 0x10u);
    float target = m_ldf32(m, x19 + 0x18u);
    float rate   = m_ldf32(m, x19 + 0x1cu);
    float nxt    = cur + (dt * rate);
    if (rate >= 0.0f) {
        if (nxt > target) nxt = target;
    } else {
        if (nxt < target) nxt = target;
    }
    m_stf32(m, x19 + 0x14u, nxt);
}

// 44. 0x02c9ed60 (16i): SoundController::update
ACNH_HOT void hle_game_02c9ed60(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    if (m_ld8(m, x19 + 0x90u) == 0u) return;

    c->x[0] = (uint64_t)x19;
    t45_call(c, m_ld64(m, m_ldp32(m, x19) + 0x20u), 0x02c9ed84ull);

    c->x[0] = (uint64_t)x19;
    t45_tailcall(c, m_ld64(m, m_ldp32(m, x19) + 0x28u));
}

// 46. 0x02bb0900 (28i FP): aal::LinearFade::calc (0x02b90c00 defined strongly in t47_p23_as_k.c)
ACNH_HOT void hle_game_02bb0900(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    float s0 = m_ldf32(m, x19 + 0x08u);
    float s1 = m_ldf32(m, x19 + 0x10u);
    if (s0 == s1) return;

    m_st32(m, x19 + 0x08u, m_ld32(m, x19 + 0x0cu));
    t45_call_weak(c, hle_game_02b90c00, 0x02b90c00ull, 0x02bb092cull);
    uint32_t fi  = (uint32_t)c->x[0];
    float dt     = m_ldf32(m, fi + 0x1cu);
    float target = m_ldf32(m, x19 + 0x10u);
    float rate   = m_ldf32(m, x19 + 0x14u);
    float cur    = m_ldf32(m, x19 + 0x08u);
    float nxt    = cur + (dt * rate);
    if (rate >= 0.0f) {
        if (nxt > target) nxt = target;
    } else {
        if (nxt < target) nxt = target;
    }
    m_stf32(m, x19 + 0x0cu, nxt);
}

// 47. 0x02b8f090 (40i): aal::System::calcPreUpdateSub
ACNH_HOT void hle_game_02b8f090(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    if (m_ld8(m, x19) == 0u) return;

    uint64_t p;
    p = m_ld64(m, x19 + 0xf0u);
    if (p != 0ull) { c->x[0] = p; t45_call(c, 0x02bb6dd0ull, 0x02b8f0b4ull); }

    p = m_ld64(m, m_ldp32(m, 0x0431b728u));
    if (p != 0ull) { c->x[0] = p; t45_call(c, 0x02baaef0ull, 0x02b8f0c8ull); }

    p = m_ld64(m, x19 + 0x28u);
    if (p != 0ull) { c->x[0] = p; t45_call(c, 0x02bdd110ull, 0x02b8f0d4ull); }

    c->x[0] = m_ld64(m, x19 + 0x08u);
    t45_call(c, 0x02b83480ull, 0x02b8f0dcull);

    p = m_ld64(m, x19 + 0x48u);
    if (p != 0ull) { c->x[0] = p; t45_call(c, 0x02bd7d50ull, 0x02b8f0e8ull); }

    p = m_ld64(m, x19 + 0x10u);
    if (p != 0ull) { c->x[0] = p; t45_call(c, 0x02b87350ull, 0x02b8f0f4ull); }

    p = m_ld64(m, x19 + 0x118u);
    if (p != 0ull) { c->x[0] = p; t45_call(c, 0x02bb5fb0ull, 0x02b8f100ull); }

    p = m_ld64(m, x19 + 0x130u);
    if (p != 0ull) { c->x[0] = p; t45_call(c, 0x02bb3810ull, 0x02b8f10cull); }

    p = m_ld64(m, x19 + 0xd8u);
    if (p != 0ull) { c->x[0] = p; t45_call(c, 0x02bb2a90ull, 0x02b8f118ull); }

    p = m_ld64(m, x19 + 0xf8u);
    if (p != 0ull) { c->x[0] = p; t45_tailcall(c, 0x02bb34b0ull); }
}

// ============================================================================
// GROUP 4: EUI Layout & Draw Hot Leaves (17 PCs)
// ============================================================================

// 48. 0x02d97520 (120i FP): eui::Screen::calcBoundsAABB (2D AABB 4-corner transform)
ACNH_HOT void hle_game_02d97520(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x80ull);
    c->sp = (uint64_t)sp;

    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = m_ldp32(m, x19 + 0x14c0u);
    uint64_t x21 = m_ld64(m, 0x042f51d8u) + 0x10ull;

    m_st64(m, sp + 0x10u, x21);
    m_st32(m, sp + 0x18u, 0x28u);
    c->x[0] = (uint64_t)x20;
    c->x[1] = (uint64_t)(sp + 0x10u);
    t45_call(c, m_ld64(m, m_ldp32(m, x20) + 0x20u), 0x02d97568ull);

    c->x[0] = (uint64_t)(sp + 0x10u);
    c->x[1] = m_ld64(m, x20 + 8u);
    t45_call(c, m_ld64(m, m_ldp32(m, x20 + 0x18u) + 0x2a0u), 0x02d9757cull);

    m_st64(m, sp + 0x00u, 0x7f7fffff7f7fffffull);
    m_st64(m, sp + 0x08u, 0xff7fffffff7fffffull);

    x20 = m_ldp32(m, x19 + 0x14c0u);
    m_st64(m, sp + 0x40u, x21); // x29 - 0x30
    m_st32(m, sp + 0x48u, 0x12u); // x29 - 0x28
    c->x[0] = (uint64_t)x20;
    c->x[1] = (uint64_t)(sp + 0x40u);
    t45_call(c, m_ld64(m, m_ldp32(m, x20) + 0x20u), 0x02d975b0ull);

    c->x[0] = (uint64_t)sp;
    c->x[1] = m_ld64(m, x20 + 8u);
    t45_call(c, m_ld64(m, m_ldp32(m, x20 + 0x18u) + 0x140u), 0x02d975c4ull);

    // Exact 0-ULP 4-corner transform + min/max reduction matching 0x02d975c4..0x02d976ec
    float s1  = m_ldf32(m, sp + 0x00u);
    float s0  = m_ldf32(m, sp + 0x04u);
    float s3  = m_ldf32(m, sp + 0x08u);
    float s2  = m_ldf32(m, sp + 0x0cu);
    float s5  = m_ldf32(m, sp + 0x10u);
    float s4  = m_ldf32(m, sp + 0x14u);
    float s17 = m_ldf32(m, sp + 0x18u);
    float s16 = m_ldf32(m, sp + 0x1cu);
    float s7  = m_ldf32(m, sp + 0x20u);
    float s6  = m_ldf32(m, sp + 0x24u);
    float s22 = m_ldf32(m, sp + 0x28u);
    float s21 = m_ldf32(m, sp + 0x2cu);
    float z0  = 0.0f;

    float s20 = s0 * s4;
    float r0  = s0 * s6;
    float t17 = s17 * z0;
    float s19 = s1 * s5;
    float r5  = s3 * s5;
    float r1  = s1 * s7;
    float r3  = s3 * s7;
    float r4  = s2 * s4;
    float r2  = s2 * s6;

    float t7  = s19 + s20;
    float t20 = r5 + s20;
    float t18 = s22 * z0;
    float t22 = r1 + r0;
    float t0  = r3 + r0;
    float t5  = r5 + r4;
    float t4  = s19 + r4;

    float u19 = t22 + t18;
    float u6  = t7 + t17;
    float u7  = t20 + t17;
    float u0  = t0 + t18;
    float u1  = r1 + r2;
    float u3  = r3 + r2;
    float u2  = t4 + t17;

    float x_00 = s16 + u6;
    float x_10 = s16 + u7;
    float y_00 = s21 + u19;
    float y_10 = s21 + u0;
    float y_01 = s21 + (u1 + t18);
    float x_01 = s16 + u2;
    float x_11 = s16 + (t5 + t17);
    float y_11 = s21 + (u3 + t18);

    // ARM64 mi -> (a < b), gt -> (a > b)
    float xmin0 = (x_00 < x_10) ? x_00 : x_10;
    float xmax0 = (x_00 < x_10) ? x_10 : x_00;
    float ymin0 = (y_00 < y_10) ? y_00 : y_10;
    float ymax0 = (y_00 < y_10) ? y_10 : y_00;

    float xmin1 = (xmin0 > x_01) ? x_01 : xmin0;
    float ymin1 = (ymin0 > y_01) ? y_01 : ymin0;
    float xmax1 = (xmax0 < x_01) ? x_01 : xmax0;
    float ymax1 = (ymax0 < y_01) ? y_01 : ymax0;

    float xmin2 = (xmin1 > x_11) ? x_11 : xmin1;
    float ymin2 = (ymin1 > y_11) ? y_11 : ymin1;
    float xmax2 = (xmax1 < x_11) ? x_11 : xmax1;
    float ymax2 = (ymax1 < y_11) ? y_11 : ymax1;

    float cx = (xmin2 + xmax2) * 0.5f;
    float wx = xmax2 - xmin2;
    float cy = (ymin2 + ymax2) * 0.5f;
    float hy = ymax2 - ymin2;

    m_stf32(m, x19 + 0x14acu, hy);
    m_stf32(m, x19 + 0x14a0u, cx);
    m_stf32(m, x19 + 0x14a8u, wx);
    m_stf32(m, x19 + 0x14a4u, cy);

    c->sp = saved_sp;
}

// 49. 0x029306c0 (20i pure leaf): nn::ui2d::PaneCalcCtx::ctor
ACNH_HOT void hle_game_029306c0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t dst = (uint32_t)c->x[0];
    uint32_t src = (uint32_t)c->x[1];
    uint64_t x2  = c->x[2];

    uint32_t pb8 = m_ldp32(m, src + 0xb8u);
    m_st64(m, dst + 0x00u, m_ld64(m, pb8 + 0x80u));
    m_st64(m, dst + 0x08u, (uint64_t)(src + 0x50u));
    m_st64(m, dst + 0x10u, m_ld64(m, src + 0xb0u));
    m_st32(m, dst + 0x18u, 0x3f800000u);

    uint8_t b = m_ld8(m, src + 0x18eu);
    m_st8(m, dst + 0x1cu, (uint8_t)(b & 1u));
    m_st8(m, dst + 0x1du, (uint8_t)((b >> 1) & 1u));
    m_st8(m, dst + 0x1eu, (uint8_t)((b >> 2) & 1u));
    m_st8(m, dst + 0x1fu, 0u);
    m_st64(m, dst + 0x20u, x2);
}

// 50. 0x02916e80 (10i pure leaf): nn::ui2d::DrawInfo::CopyViewProjMtx
ACNH_HOT void hle_game_02916e80(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t src = (uint32_t)c->x[0];
    uint32_t dst = (uint32_t)c->x[1];
    if (m_ld8(m, src + 0x18bu) != 0u) return;

    memcpy(m + dst, m + src + 0x80u, 0x30u);
    m_st8(m, src + 0x18bu, 1u);
}

// 51. 0x0292e990 (25i pure FP leaf): nn::ui2d::Pane::GetVertexPos
ACNH_HOT void hle_game_0292e990(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint8_t  b  = m_ld8(m, x0 + 0x5bu);

    float s0 = 0.0f;
    uint32_t lo2 = (uint32_t)(b & 3u);
    if (lo2 == 2u) {
        s0 = t45_fneg_f32(m_ldf32(m, x0 + 0x50u));
    } else if (lo2 == 0u) {
        s0 = m_ldf32(m, x0 + 0x50u) * (-0.5f);
    }

    float s1 = 0.0f;
    uint32_t hi2 = (uint32_t)((b >> 2) & 3u);
    if (hi2 == 2u) {
        s1 = m_ldf32(m, x0 + 0x54u);
    } else if (hi2 == 0u) {
        s1 = m_ldf32(m, x0 + 0x54u) * 0.5f;
    }

    t45_v_setf32_zero_hi(c, 0u, s0);
    t45_v_setf32_zero_hi(c, 1u, s1);
}

// 52. 0x0292fe30 (31i): nn::ui2d::Pane::CalculateMtxTree
ACNH_HOT void hle_game_0292fe30(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint64_t x19 = c->x[1];
    uint32_t w2  = (uint32_t)c->x[2];

    uint8_t  b58 = m_ld8(m, x20 + 0x58u);
    uint32_t w21 = w2 | (((uint32_t)b58 & 0x10u) >> 4);
    if ((b58 & 0x40u) == 0u && (w21 & 1u) != 0u) {
        m_st8(m, x20 + 0x58u, (uint8_t)(b58 & 0xefu));
        c->x[0] = (uint64_t)x20;
        c->x[1] = x19;
        t45_call_weak(c, hle_game_0292f060, 0x0292f060ull, 0x0292fe70ull);
    }

    uint32_t head = x20 + 0x20u;
    uint32_t node = m_ldp32(m, x20 + 0x28u);
    while (node != head) {
        c->x[0] = (uint64_t)(node - 8u);
        c->x[1] = x19;
        c->x[2] = (uint64_t)(w21 & 1u);
        t45_call_self(c, hle_game_0292fe30, 0x0292fe30ull, 0x0292fe90ull);
        node = m_ldp32(m, node + 8u);
    }
}

// 53. 0x029021d0 (12i pure leaf): nn::font::CharWriter::ctor
ACNH_HOT void hle_game_029021d0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    m_st64(m, x0 + 0x00u, 0xffffffffffffffffull);
    m_st32(m, x0 + 0x08u, 0u);
    m_st64(m, x0 + 0x0cu, 0x3f8000003f800000ull);
    m_st64(m, x0 + 0x14u, 0ull);
    m_st32(m, x0 + 0x1cu, 0u);
    m_st64(m, x0 + 0x20u, 0ull);
    m_st64(m, x0 + 0x28u, 0ull);
    m_st64(m, x0 + 0x30u, 0ull);
    m_st16(m, x0 + 0x38u, 0xff00u);
}

// 54. 0x02902200 (1i pure ret): nn::font::CharWriter::dtor
ACNH_HOT void hle_game_02902200(Cpu *c) {
    (void)c;
}

// 55. 0x02909490 (18i): nn::font::TextWriterBase::ctor
ACNH_HOT void hle_game_02909490(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    c->x[0] = (uint64_t)x19;
    t45_call_self(c, hle_game_029021d0, 0x029021d0ull, 0x029094a4ull);

    m_st64(m, x19 + 0x3cu, 0x000000007f7fffffull);
    m_st64(m, x19 + 0x44u, 0ull);
    m_st64(m, x19 + 0x4cu, 4ull);
    m_st64(m, x19 + 0x58u, m_ld64(m, 0x04318b58u));
    m_st32(m, x19 + 0x60u, 0x01000000u);
}

// 56. 0x02909e00 (33i): nn::font::TextWriterBase::CalcStringWidth
ACNH_HOT void hle_game_02909e00(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x90ull);
    c->sp = (uint64_t)sp;

    uint32_t x19 = (uint32_t)c->x[0];
    memcpy(m + sp + 8u, m + x19, 0x68u);

    c->x[0] = (uint64_t)(sp + 8u);
    t45_call_weak(c, hle_game_02909e90, 0x02909e90ull, 0x02909e58ull);
    V128 v8_ret = c->v[0];

    m_st32(m, x19 + 0x14u, m_ld32(m, sp + 0x1cu));
    m_st32(m, x19 + 0x18u, m_ld32(m, sp + 0x20u));

    c->x[0] = (uint64_t)(sp + 8u);
    t45_call_self(c, hle_game_02902200, 0x02902200ull, 0x02909e6cull);

    c->v[0] = v8_ret;
    c->sp   = saved_sp;
}

// 57. 0x02909d70 (36i): nn::font::TextWriterBase::CalcStringWidthSimple
ACNH_HOT void hle_game_02909d70(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x90ull);
    c->sp = (uint64_t)sp;

    uint32_t x19 = (uint32_t)c->x[0];
    memcpy(m + sp + 8u, m + x19, 0x68u);

    c->x[0] = (uint64_t)(sp + 8u);
    c->x[3] = 0ull;
    c->x[4] = 0ull;
    c->x[5] = 0ull;
    t45_call_weak(c, hle_game_02909e90, 0x02909e90ull, 0x02909dd4ull);
    V128 v8_ret = c->v[0];

    m_st32(m, x19 + 0x14u, m_ld32(m, sp + 0x1cu));
    m_st32(m, x19 + 0x18u, m_ld32(m, sp + 0x20u));

    c->x[0] = (uint64_t)(sp + 8u);
    t45_call_self(c, hle_game_02902200, 0x02902200ull, 0x02909de8ull);

    c->v[0] = v8_ret;
    c->sp   = saved_sp;
}

// 58. 0x02cb0900 (34i): eui::LayoutEx::drawRecursive
ACNH_HOT void hle_game_02cb0900(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint64_t x19 = c->x[1];

    uint32_t p58 = m_ldp32(m, x20 + 0x58u);
    if (p58 != 0u) {
        c->x[0] = (uint64_t)p58;
        c->x[1] = x19;
        t45_call(c, m_ld64(m, m_ldp32(m, p58) + 0x60u), 0x02cb0934ull);
    }

    uint32_t head = x20 + 0x38u;
    uint32_t nxt  = m_ldp32(m, x20 + 0x40u);
    if (nxt != head) {
        int32_t  off = (int32_t)m_ld32(m, x20 + 0x4cu);
        uint32_t end = (uint32_t)((int32_t)head - off);
        uint32_t cur = (uint32_t)((int32_t)nxt - off);
        do {
            c->x[0] = (uint64_t)cur;
            c->x[1] = x19;
            t45_call_self(c, hle_game_02cb0900, 0x02cb0900ull, 0x02cb0960ull);
            uint32_t n2 = m_ldp32(m, (uint32_t)((int32_t)cur + off) + 8u);
            cur = (uint32_t)((int32_t)n2 - off);
        } while (cur != end);
    }
}

// 59. 0x02930710 (24i pure leaf): nn::ui2d::Pane::IsAlignmentSkipped
ACNH_HOT void hle_game_02930710(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    if ((m_ld8(m, x0 + 0x60u) & 4u) == 0u) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t x9  = m_ldp32(m, x0 + 0xa8u);
    uint32_t x8  = x9 + 0xcu;
    uint32_t w9  = m_ld32(m, x9 + 0x10u);
    uint32_t x10 = w9 + 4u;
    uint32_t w11 = m_ld32(m, x8 + x10) + w9;
    uint32_t p11 = x8 + w11;
    if (m_ld32(m, p11) != 0x15u) {
        c->x[0] = 0ull;
        return;
    }
    int8_t sb = (int8_t)m_ld8(m, p11 + 6u);
    if (sb < 0) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t off2 = m_ld32(m, x8 + x10 + ((uint32_t)(uint8_t)sb << 2)) + w9;
    c->x[0] = ((m_ld8(m, x8 + off2 + 4u) & 2u) != 0u) ? 1ull : 0ull;
}

// 60. 0x02924130 (106i FP): nn::ui2d::Alignment::CalcHorizontalRev
ACNH_HOT void hle_game_02924130(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x80ull);
    c->sp = (uint64_t)sp;

    uint32_t x19  = (uint32_t)c->x[0];
    uint32_t x20  = x19 + 0x20u;
    uint32_t x21  = m_ldp32(m, x19 + 0x28u);
    float    s8   = 0.0f;
    uint32_t x24  = 0u;

    if (x21 != x20) {
        float    s9  = m_ldf32(m, x19 + 0x50u) * 0.5f;
        uint32_t w22 = 0u;
        uint32_t x23 = x20;

        do {
            m_st64(m, sp + 0x08u, 0ull);
            m_st32(m, sp + 0x10u, 0u);
            m_st64(m, sp + 0x18u, 0ull);

            uint32_t node = m_ldp32(m, x23);
            c->x[0] = (uint64_t)(node - 8u);
            c->x[1] = (uint64_t)(sp + 8u);
            t45_call(c, 0x02923950ull, 0x029241a0ull);

            if ((c->x[0] & 1ull) != 0ull) {
                if (m_ld8(m, x19 + 0xdcu) != 0u) {
                    uint32_t first = m_ldp32(m, x19 + 0x28u);
                    if (first != x20) {
                        uint32_t mode = m_ld32(m, x19 + 0xd4u);
                        uint32_t cur  = m_ldp32(m, x23);
                        int do_zero = 0;
                        if (mode == 2u) {
                            if (first == cur) do_zero = 1;
                        } else if (mode == 1u) {
                            if (first == cur || m_ldp32(m, x20) == cur) do_zero = 1;
                        } else if (mode == 0u) {
                            if (m_ldp32(m, x20) == cur) do_zero = 1;
                        }
                        if (do_zero) {
                            m_st32(m, sp + 0x10u, 0u);
                            m_st32(m, sp + 0x08u, 0u);
                        }
                    }
                }
                float f1 = m_ldf32(m, sp + 0x0cu);
                float f0 = m_ldf32(m, sp + 0x10u);
                float f4 = m_ldf32(m, sp + 0x08u);
                float f2 = (w22 != 0u) ? (s9 - f1) : s9;
                float f5 = (f2 + (f4 * (-0.5f))) - f0;
                float f3 = (w22 != 0u) ? s8 : (s8 - f1);
                w22 = 1u;

                uint32_t cur = m_ldp32(m, x23);
                m_st8(m, cur + 0x50u, (uint8_t)(m_ld8(m, cur + 0x50u) | 0x10u));
                m_stf32(m, cur + 0x28u, f5);
                s8  = f3 + (f1 + f4);
                s9  = f2 - f4;
                x24 = m_ldp32(m, sp + 0x18u);
            }

            x23 = m_ldp32(m, x23);
        } while (x21 != x23);
    }

    if (m_ld8(m, x19 + 0xdcu) != 0u) {
        float   f1 = m_ldf32(m, x19 + 0x50u) - s8;
        uint8_t b5b = m_ld8(m, x24 + 0x5bu) & 3u;
        uint8_t b58 = (uint8_t)(m_ld8(m, x24 + 0x58u) | 0x10u);
        float   f0  = m_ldf32(m, x24 + 0x30u);
        m_st8(m, x24 + 0x58u, b58);
        m_stf32(m, x24 + 0x50u, f1);
        if (b5b == 1u) {
            m_stf32(m, x24 + 0x30u, f0 - f1);
            m_st8(m, x24 + 0x58u, b58);
        } else if (b5b == 0u) {
            m_stf32(m, x24 + 0x30u, f0 + (f1 * (-0.5f)));
            m_st8(m, x24 + 0x58u, b58);
        }
    }

    c->sp = saved_sp;
}

// 61. 0x02924da0 (104i FP): nn::ui2d::Alignment::CalcVerticalRev
ACNH_HOT void hle_game_02924da0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x80ull);
    c->sp = (uint64_t)sp;

    uint32_t x19  = (uint32_t)c->x[0];
    uint32_t x20  = x19 + 0x20u;
    uint32_t x21  = m_ldp32(m, x19 + 0x28u);
    float    s8   = 0.0f;
    uint32_t x24  = 0u;

    if (x21 != x20) {
        float    s9  = m_ldf32(m, x19 + 0x54u) * (-0.5f);
        uint32_t w22 = 0u;
        uint32_t x23 = x20;

        do {
            m_st64(m, sp + 0x08u, 0ull);
            m_st32(m, sp + 0x10u, 0u);
            m_st64(m, sp + 0x18u, 0ull);

            uint32_t node = m_ldp32(m, x23);
            c->x[0] = (uint64_t)(node - 8u);
            c->x[1] = (uint64_t)(sp + 8u);
            t45_call(c, 0x029245a0ull, 0x02924e10ull);

            if ((c->x[0] & 1ull) != 0ull) {
                if (m_ld8(m, x19 + 0xdcu) != 0u) {
                    uint32_t first = m_ldp32(m, x19 + 0x28u);
                    if (first != x20) {
                        uint32_t mode = m_ld32(m, x19 + 0xd4u);
                        uint32_t cur  = m_ldp32(m, x23);
                        int do_zero = 0;
                        if (mode == 2u) {
                            if (first == cur) do_zero = 1;
                        } else if (mode == 1u) {
                            if (first == cur || m_ldp32(m, x20) == cur) do_zero = 1;
                        } else if (mode == 0u) {
                            if (m_ldp32(m, x20) == cur) do_zero = 1;
                        }
                        if (do_zero) {
                            m_st32(m, sp + 0x10u, 0u);
                            m_st32(m, sp + 0x08u, 0u);
                        }
                    }
                }
                float f1 = m_ldf32(m, sp + 0x0cu);
                float f0 = m_ldf32(m, sp + 0x10u);
                float f4 = m_ldf32(m, sp + 0x08u);
                float f2 = (w22 != 0u) ? (s9 + f1) : s9;
                float f5 = (f2 + (f4 * 0.5f)) - f0;
                float f3 = (w22 != 0u) ? s8 : (s8 - f1);
                w22 = 1u;

                uint32_t cur = m_ldp32(m, x23);
                m_st8(m, cur + 0x50u, (uint8_t)(m_ld8(m, cur + 0x50u) | 0x10u));
                m_stf32(m, cur + 0x2cu, f5);
                s8  = f3 + (f1 + f4);
                s9  = f4 + f2;
                x24 = m_ldp32(m, sp + 0x18u);
            }

            x23 = m_ldp32(m, x23);
        } while (x21 != x23);
    }

    if (m_ld8(m, x19 + 0xdcu) != 0u) {
        float   f0  = m_ldf32(m, x19 + 0x54u) - s8;
        uint8_t b5b = (m_ld8(m, x24 + 0x5bu) >> 2) & 3u;
        uint8_t b58 = (uint8_t)(m_ld8(m, x24 + 0x58u) | 0x10u);
        float   f1  = m_ldf32(m, x24 + 0x34u);
        m_st8(m, x24 + 0x58u, b58);
        m_stf32(m, x24 + 0x54u, f0);
        if (b5b == 1u) {
            m_stf32(m, x24 + 0x34u, f0 + f1);
            m_st8(m, x24 + 0x58u, b58);
        } else if (b5b == 0u) {
            m_stf32(m, x24 + 0x34u, (f0 * 0.5f) + f1);
            m_st8(m, x24 + 0x58u, b58);
        }
    }

    c->sp = saved_sp;
}

// 62. 0x029236a0 (172i FP): nn::ui2d::Alignment::CalcHorizontal
ACNH_HOT void hle_game_029236a0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x80ull);
    c->sp = (uint64_t)sp;

    uint32_t x19   = (uint32_t)c->x[0];
    uint32_t mode0 = m_ld32(m, x19 + 0xd4u);
    float    s8    = 0.0f;
    float    s9    = (mode0 == 1u) ? 0.0f : (m_ldf32(m, x19 + 0x50u) * (-0.5f));
    uint32_t x22   = m_ldp32(m, x19 + 0x28u);
    uint32_t x21   = x19 + 0x20u;
    uint32_t x20   = 0u;
    uint32_t x23   = 0u;

    if (x21 != x22) {
        uint32_t w25 = 0u;
        uint32_t x24 = x22;
        do {
            m_st64(m, sp + 0x08u, 0ull);
            m_st32(m, sp + 0x10u, 0u);
            m_st64(m, sp + 0x18u, 0ull);
            c->x[0] = (uint64_t)(x24 - 8u);
            c->x[1] = (uint64_t)(sp + 8u);
            t45_call(c, 0x02923950ull, 0x02923728ull);

            if ((c->x[0] & 1ull) != 0ull) {
                if (m_ld8(m, x19 + 0xdcu) != 0u) {
                    uint32_t first = m_ldp32(m, x19 + 0x28u);
                    if (first != x21) {
                        uint32_t md = m_ld32(m, x19 + 0xd4u);
                        int do_zero = 0;
                        if (md == 2u) {
                            if (first == x24) do_zero = 1;
                        } else if (md == 1u) {
                            if (first == x24 || m_ldp32(m, x21) == x24) do_zero = 1;
                        } else if (md == 0u) {
                            if (m_ldp32(m, x21) == x24) do_zero = 1;
                        }
                        if (do_zero) {
                            m_st32(m, sp + 0x10u, 0u);
                            m_st32(m, sp + 0x08u, 0u);
                        }
                    }
                }
                float f1 = m_ldf32(m, sp + 0x0cu);
                float f0 = m_ldf32(m, sp + 0x10u);
                float f2 = m_ldf32(m, sp + 0x08u);
                float f5 = f2 * 0.5f;
                float f3 = (w25 != 0u) ? (s9 + f1) : s9;
                float f4 = (w25 != 0u) ? s8 : (s8 - f1);
                x23 = m_ldp32(m, sp + 0x18u);
                if (w25 == 0u) x20 = x23;
                w25 = 1u;

                s8 = f4 + (f1 + f2);
                m_st8(m, x24 + 0x50u, (uint8_t)(m_ld8(m, x24 + 0x50u) | 0x10u));
                m_stf32(m, x24 + 0x28u, (f3 + f5) - f0);
                s9 = f3 + f2;
            }
            x24 = m_ldp32(m, x24 + 8u);
        } while (x21 != x24);

        if (m_ld32(m, x19 + 0xd4u) == 1u && x21 != x22) {
            float half = s8 * 0.5f;
            uint32_t cur = x22;
            do {
                if ((m_ld8(m, cur + 0x50u) & 1u) != 0u) {
                    c->x[0] = (uint64_t)(cur - 8u);
                    t45_call_self(c, hle_game_02930710, 0x02930710ull, 0x02923800ull);
                    if ((c->x[0] & 1ull) == 0ull) {
                        float v = m_ldf32(m, cur + 0x28u) - half;
                        m_st8(m, cur + 0x50u, (uint8_t)(m_ld8(m, cur + 0x50u) | 0x10u));
                        m_stf32(m, cur + 0x28u, v);
                    }
                }
                cur = m_ldp32(m, cur + 8u);
            } while (x21 != cur);
        }
    }

    if (m_ld8(m, x19 + 0xdcu) != 0u) {
        uint32_t md = m_ld32(m, x19 + 0xd4u);
        if (md == 0u) {
            float   f1  = m_ldf32(m, x19 + 0x50u) - s8;
            uint8_t b5b = m_ld8(m, x23 + 0x5bu) & 3u;
            uint8_t b58 = (uint8_t)(m_ld8(m, x23 + 0x58u) | 0x10u);
            float   f0  = m_ldf32(m, x23 + 0x30u);
            m_st8(m, x23 + 0x58u, b58);
            m_stf32(m, x23 + 0x50u, f1);
            if (b5b == 2u) {
                m_stf32(m, x23 + 0x30u, f1 + f0);
                m_st8(m, x23 + 0x58u, b58);
            } else if (b5b == 0u) {
                m_stf32(m, x23 + 0x30u, (f1 * 0.5f) + f0);
                m_st8(m, x23 + 0x58u, b58);
            }
        } else if (md == 1u) {
            float f0 = (m_ldf32(m, x19 + 0x50u) - s8) * 0.5f;
            {
                uint8_t b5b = m_ld8(m, x23 + 0x5bu) & 3u;
                float   f2  = m_ldf32(m, x23 + 0x30u);
                uint8_t b58 = (uint8_t)(m_ld8(m, x23 + 0x58u) | 0x10u);
                m_st8(m, x23 + 0x58u, b58);
                m_stf32(m, x23 + 0x50u, f0);
                if (b5b == 2u) {
                    m_stf32(m, x23 + 0x30u, f0 + f2);
                    m_st8(m, x23 + 0x58u, b58);
                } else if (b5b == 0u) {
                    m_stf32(m, x23 + 0x30u, (f0 * 0.5f) + f2);
                    m_st8(m, x23 + 0x58u, b58);
                }
            }
            {
                uint8_t b5b = m_ld8(m, x20 + 0x5bu) & 3u;
                uint8_t b58 = (uint8_t)(m_ld8(m, x20 + 0x58u) | 0x10u);
                float   f1  = m_ldf32(m, x20 + 0x30u);
                m_stf32(m, x20 + 0x50u, f0);
                m_st8(m, x20 + 0x58u, b58);
                if (b5b == 1u) {
                    m_stf32(m, x20 + 0x30u, f1 - f0);
                    m_st8(m, x20 + 0x58u, b58);
                } else if (b5b == 0u) {
                    m_stf32(m, x20 + 0x30u, f1 + (f0 * (-0.5f)));
                    m_st8(m, x20 + 0x58u, b58);
                }
            }
        }
    }

    c->sp = saved_sp;
}

// 63. 0x029242e0 (173i FP): nn::ui2d::Alignment::CalcVertical
ACNH_HOT void hle_game_029242e0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x80ull);
    c->sp = (uint64_t)sp;

    uint32_t x19   = (uint32_t)c->x[0];
    uint32_t mode0 = m_ld32(m, x19 + 0xd4u);
    float    s8    = 0.0f;
    float    s9    = (mode0 == 1u) ? 0.0f : (m_ldf32(m, x19 + 0x54u) * 0.5f);
    uint32_t x22   = m_ldp32(m, x19 + 0x28u);
    uint32_t x21   = x19 + 0x20u;
    uint32_t x20   = 0u;
    uint32_t x23   = 0u;

    if (x21 != x22) {
        uint32_t w25 = 0u;
        uint32_t x24 = x22;
        do {
            m_st64(m, sp + 0x08u, 0ull);
            m_st32(m, sp + 0x10u, 0u);
            m_st64(m, sp + 0x18u, 0ull);
            c->x[0] = (uint64_t)(x24 - 8u);
            c->x[1] = (uint64_t)(sp + 8u);
            t45_call(c, 0x029245a0ull, 0x02924368ull);

            if ((c->x[0] & 1ull) != 0ull) {
                if (m_ld8(m, x19 + 0xdcu) != 0u) {
                    uint32_t first = m_ldp32(m, x19 + 0x28u);
                    if (first != x21) {
                        uint32_t md = m_ld32(m, x19 + 0xd4u);
                        int do_zero = 0;
                        if (md == 2u) {
                            if (first == x24) do_zero = 1;
                        } else if (md == 1u) {
                            if (first == x24 || m_ldp32(m, x21) == x24) do_zero = 1;
                        } else if (md == 0u) {
                            if (m_ldp32(m, x21) == x24) do_zero = 1;
                        }
                        if (do_zero) {
                            m_st32(m, sp + 0x10u, 0u);
                            m_st32(m, sp + 0x08u, 0u);
                        }
                    }
                }
                float f1 = m_ldf32(m, sp + 0x0cu);
                float f0 = m_ldf32(m, sp + 0x10u);
                float f2 = m_ldf32(m, sp + 0x08u);
                float f5 = f2 * (-0.5f);
                float f3 = (w25 != 0u) ? (s9 - f1) : s9;
                float f4 = (w25 != 0u) ? s8 : (s8 - f1);
                x23 = m_ldp32(m, sp + 0x18u);
                if (w25 == 0u) x20 = x23;
                w25 = 1u;

                s8 = f4 + (f1 + f2);
                m_st8(m, x24 + 0x50u, (uint8_t)(m_ld8(m, x24 + 0x50u) | 0x10u));
                m_stf32(m, x24 + 0x2cu, (f3 + f5) - f0);
                s9 = f3 - f2;
            }
            x24 = m_ldp32(m, x24 + 8u);
        } while (x21 != x24);

        if (m_ld32(m, x19 + 0xd4u) == 1u && x21 != x22) {
            float half = s8 * 0.5f;
            uint32_t cur = x22;
            do {
                if ((m_ld8(m, cur + 0x50u) & 1u) != 0u) {
                    c->x[0] = (uint64_t)(cur - 8u);
                    t45_call_self(c, hle_game_02930710, 0x02930710ull, 0x02924440ull);
                    if ((c->x[0] & 1ull) == 0ull) {
                        float v = half + m_ldf32(m, cur + 0x2cu);
                        m_st8(m, cur + 0x50u, (uint8_t)(m_ld8(m, cur + 0x50u) | 0x10u));
                        m_stf32(m, cur + 0x2cu, v);
                    }
                }
                cur = m_ldp32(m, cur + 8u);
            } while (x21 != cur);
        }
    }

    if (m_ld8(m, x19 + 0xdcu) != 0u) {
        uint32_t md = m_ld32(m, x19 + 0xd4u);
        if (md == 0u) {
            float   f0  = m_ldf32(m, x19 + 0x54u) - s8;
            uint8_t b5b = (m_ld8(m, x23 + 0x5bu) >> 2) & 3u;
            uint8_t b58 = (uint8_t)(m_ld8(m, x23 + 0x58u) | 0x10u);
            float   f1  = m_ldf32(m, x23 + 0x34u);
            m_st8(m, x23 + 0x58u, b58);
            m_stf32(m, x23 + 0x54u, f0);
            if (b5b == 2u) {
                m_stf32(m, x23 + 0x34u, f1 - f0);
                m_st8(m, x23 + 0x58u, b58);
            } else if (b5b == 0u) {
                m_stf32(m, x23 + 0x34u, f1 + (f0 * (-0.5f)));
                m_st8(m, x23 + 0x58u, b58);
            }
        } else if (md == 1u) {
            float f1 = (m_ldf32(m, x19 + 0x54u) - s8) * 0.5f;
            {
                uint8_t b5b = (m_ld8(m, x23 + 0x5bu) >> 2) & 3u;
                float   f2  = m_ldf32(m, x23 + 0x34u);
                uint8_t b58 = (uint8_t)(m_ld8(m, x23 + 0x58u) | 0x10u);
                m_st8(m, x23 + 0x58u, b58);
                m_stf32(m, x23 + 0x54u, f1);
                if (b5b == 2u) {
                    m_stf32(m, x23 + 0x34u, f2 - f1);
                    m_st8(m, x23 + 0x58u, b58);
                } else if (b5b == 0u) {
                    m_stf32(m, x23 + 0x34u, f2 - (f1 * 0.5f));
                    m_st8(m, x23 + 0x58u, b58);
                }
            }
            {
                uint8_t b5b = (m_ld8(m, x20 + 0x5bu) >> 2) & 3u;
                uint8_t b58 = (uint8_t)(m_ld8(m, x20 + 0x58u) | 0x10u);
                float   f2  = m_ldf32(m, x20 + 0x34u);
                m_stf32(m, x20 + 0x54u, f1);
                m_st8(m, x20 + 0x58u, b58);
                if (b5b == 1u) {
                    m_stf32(m, x20 + 0x34u, f1 + f2);
                    m_st8(m, x20 + 0x58u, b58);
                } else if (b5b == 0u) {
                    m_stf32(m, x20 + 0x34u, (f1 * 0.5f) + f2);
                    m_st8(m, x20 + 0x58u, b58);
                }
            }
        }
    }

    c->sp = saved_sp;
}

// 64. 0x029324a0 (131i): nn::ui2d::CaptureTexture::Draw
ACNH_HOT void hle_game_029324a0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sp;

    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint64_t x19 = c->x[2];

    c->x[0] = (uint64_t)x21;
    c->x[1] = (uint64_t)x20;
    c->x[2] = x19;
    t45_call(c, 0x029326b0ull, 0x029324c8ull);

    uint64_t p58 = m_ld64(m, x21 + 0x58u);
    if (p58 != 0ull) {
        c->x[0] = (uint64_t)x21;
        c->x[1] = (uint64_t)x20;
        c->x[2] = x19;
        t45_call(c, 0x02932810ull, 0x029324e0ull);

        p58 = m_ld64(m, x21 + 0x58u);
        if (p58 != 0ull && (m_ld8(m, (uint32_t)p58 + 8u) & 0x20u) != 0u &&
            m_ld8(m, x21 + 0x98u) != 0u) {
            c->x[0] = (uint64_t)x21;
            c->x[1] = (uint64_t)x20;
            c->x[2] = x19;
            t45_call(c, 0x02932c90ull, 0x02932508ull);
            p58 = m_ld64(m, x21 + 0x58u);
        }
    }

    uint64_t p08 = m_ld64(m, x21 + 8u);
    int use_tex_path = 0;
    int64_t  x23_off = 0;
    uint64_t tex_base = 0ull;

    if (p08 != 0ull) {
        if (p58 != 0ull && (m_ld8(m, (uint32_t)p58 + 8u) & 0x10u) != 0u) {
            c->sp = saved_sp;
            return;
        }
        if ((m_ld8(m, (uint32_t)p08 + 4u) & 2u) != 0u && m_ld8(m, x21 + 0x54u) != 0u) {
            c->x[0] = m_ld64(m, x20 + 0xb8u);
            c->x[1] = 0ull;
            c->x[2] = 0ull;
            c->x[3] = 1ull;
            c->x[4] = 1ull;
            t45_call(c, 0x02919030ull, 0x02932548ull);
            m_st64(m, sp + 0x18u, m_ld64(m, (uint32_t)c->x[0]));
            x23_off  = (int64_t)(int32_t)m_ld32(m, x21 + 0x30u);
            tex_base = m_ld64(m, x21 + 0x48u);
            use_tex_path = 1;
        }
    } else {
        if (p58 == 0ull || (m_ld8(m, (uint32_t)p58 + 8u) & 0x10u) != 0u) {
            c->sp = saved_sp;
            return;
        }
        c->x[0] = m_ld64(m, x20 + 0xb8u);
        c->x[1] = 0ull;
        c->x[2] = 0ull;
        c->x[3] = 1ull;
        c->x[4] = 1ull;
        t45_call(c, 0x02919030ull, 0x02932580ull);
        m_st64(m, sp + 0x18u, m_ld64(m, (uint32_t)c->x[0]));
        x23_off  = (int64_t)(int32_t)m_ld32(m, x21 + 0xd8u);
        tex_base = m_ld64(m, x21 + 0x70u);
        use_tex_path = 1;
    }

    uint32_t slot_obj;
    int64_t  slot_idx;
    uint64_t cb_addr;

    if (use_tex_path) {
        uint64_t x22_tex = tex_base + 8ull;
        c->x[0] = (uint64_t)x20;
        c->x[1] = x19;
        c->x[2] = m_ld64(m, x21 + 0x218u);
        c->x[3] = (uint64_t)m_ld32(m, x21 + 0x220u);
        t45_call(c, 0x0293f3e0ull, 0x029325a8ull);

        c->x[0] = x19;
        c->x[1] = (uint64_t)m_ld32(m, x21 + 0x224u);
        c->x[2] = 4ull;
        c->x[3] = x22_tex;
        c->x[4] = (uint64_t)(sp + 0x18u);
        t45_call_weak(c, hle_game_028faff0, 0x028faff0ull, 0x029325c0ull);

        uint32_t p0 = m_ldp32(m, x21);
        c->x[0] = (uint64_t)p0;
        c->x[1] = x19;
        t45_call(c, m_ld64(m, m_ldp32(m, p0) + 0xb0u), 0x029325d4ull);

        uint32_t xc8 = m_ldp32(m, x20 + 0xc8u);
        uint32_t x11 = m_ldp32(m, xc8 + 0x10u);
        int64_t  idx = (int64_t)(int32_t)m_ld32(m, xc8 + 0x30u);
        uint32_t ent = (uint32_t)((int64_t)x11 + (idx << 4));
        uint64_t a0  = m_ld64(m, ent + 0u);
        uint64_t a1  = m_ld64(m, ent + 8u);
        slot_obj = m_ldp32(m, x21 + 0x218u);
        slot_idx = (int64_t)(int32_t)m_ld32(m, x21 + 0x220u);
        m_st64(m, sp + 0u, a0);
        m_st64(m, sp + 8u, a1);
        cb_addr = a0 + (uint64_t)x23_off;
    } else {
        c->x[0] = (uint64_t)x21;
        c->x[1] = (uint64_t)x20;
        c->x[2] = x19;
        t45_call(c, 0x02933440ull, 0x02932610ull);

        uint32_t p0 = m_ldp32(m, x21);
        c->x[0] = (uint64_t)p0;
        c->x[1] = x19;
        t45_call(c, m_ld64(m, m_ldp32(m, p0) + 0xb0u), 0x02932624ull);

        uint32_t xc8 = m_ldp32(m, x20 + 0xc8u);
        uint32_t x12 = m_ldp32(m, xc8 + 0x10u);
        int64_t  idx = (int64_t)(int32_t)m_ld32(m, xc8 + 0x30u);
        uint32_t ent = (uint32_t)((int64_t)x12 + (idx << 4));
        uint64_t a0  = m_ld64(m, ent + 0u);
        uint64_t a1  = m_ld64(m, ent + 8u);
        int64_t  off = (int64_t)(int32_t)m_ld32(m, x21 + 0x30u);
        slot_obj = m_ldp32(m, x21 + 0x38u);
        slot_idx = (int64_t)(int32_t)m_ld32(m, x21 + 0x40u);
        m_st64(m, sp + 0u, a0);
        m_st64(m, sp + 8u, a1);
        cb_addr = a0 + (uint64_t)off;
    }

    m_st64(m, sp + 0u, cb_addr);
    uint32_t slot_arr = m_ldp32(m, slot_obj + 0x18u);
    uint32_t cb_slot  = m_ld32(m, (uint32_t)((int64_t)slot_arr + (slot_idx << 2)));
    uint64_t idx_buf  = m_ld64(m, x20 + 0xb8u) + 0x248ull;

    c->x[0] = x19;
    c->x[1] = (uint64_t)cb_slot;
    c->x[2] = 0ull;
    c->x[3] = (uint64_t)sp;
    c->x[4] = 0x230ull;
    t45_call_weak(c, hle_game_028fb070, 0x028fb070ull, 0x02932678ull);

    c->x[0] = x19;
    c->x[1] = 3ull;
    c->x[2] = 1ull;
    c->x[3] = idx_buf;
    c->x[4] = 6ull;
    c->x[5] = 0ull;
    t45_call_weak(c, hle_game_028fa270, 0x028fa270ull, 0x02932694ull);

    c->sp = saved_sp;
}

// ============================================================================
// Registration table & entrypoints (64 newly registered PCs, ZERO duplicates)
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t45_render_eui_k_table[] = {
    // Group 1 — nn::gfx::CommandBuffer Direct-NVN Bridge Pack (8 PCs)
    { 0x028fee10u, hle_game_028fee10, "game_028fee10_nngfx_ShaderStageBitRemap" },
    { 0x028fa680u, hle_game_028fa680, "game_028fa680_nngfx_SetShader" },
    { 0x028fa620u, hle_game_028fa620, "game_028fa620_nngfx_SetVertexState" },
    { 0x028fa0e0u, hle_game_028fa0e0, "game_028fa0e0_nngfx_Buffer_GetGpuAddress" },
    { 0x028fa790u, hle_game_028fa790, "game_028fa790_nngfx_SetVertexBuffer" },
    { 0x028fa2f0u, hle_game_028fa2f0, "game_028fa2f0_nngfx_DrawIndexedInstanced" },
    { 0x028fb0e0u, hle_game_028fb0e0, "game_028fb0e0_nngfx_SetUnorderedAccessBuffer" },
    { 0x028fee70u, hle_game_028fee70, "game_028fee70_nngfx_GpuAddress_ToData" },

    // Group 2 — agl::DisplayList + ModelSceneShadow + agl/g3d Hot Leaves (22 PCs)
    { 0x029cc9c0u, hle_game_029cc9c0, "game_029cc9c0_agl_DisplayList_acquireCmdBuf" },
    { 0x029cddb0u, hle_game_029cddb0, "game_029cddb0_agl_DisplayList_beginDisplayList" },
    { 0x02b08c60u, hle_game_02b08c60, "game_02b08c60_ModelSceneShadow_getRenderView" },
    { 0x02adcf60u, hle_game_02adcf60, "game_02adcf60_gsys_ModelDrawArg_ctor" },
    { 0x02b23970u, hle_game_02b23970, "game_02b23970_ModelSceneShadow_drawDepthShadow" },
    { 0x029d92b0u, hle_game_029d92b0, "game_029d92b0_agl_TextureFormat_isSpecial" },
    { 0x029d8af0u, hle_game_029d8af0, "game_029d8af0_agl_TexSampler_applyTextureData" },
    { 0x029d8ba0u, hle_game_029d8ba0, "game_029d8ba0_agl_TexSampler_setCompSel" },
    { 0x029904f0u, hle_game_029904f0, "game_029904f0_sead_SafeString_copyPtr" },
    { 0x029d8c60u, hle_game_029d8c60, "game_029d8c60_agl_TexSampler_updateTexView" },
    { 0x02a09130u, hle_game_02a09130, "game_02a09130_agl_RenderBuffer_setupSampler" },
    { 0x029b5df0u, hle_game_029b5df0, "game_029b5df0_agl_utl_CRC16" },
    { 0x029c8860u, hle_game_029c8860, "game_029c8860_agl_SamplerObj_calcHash" },
    { 0x029a60e0u, hle_game_029a60e0, "game_029a60e0_sead_Color4f_eq" },
    { 0x029c8870u, hle_game_029c8870, "game_029c8870_agl_SamplerObj_eq" },
    { 0x029cae80u, hle_game_029cae80, "game_029cae80_agl_SamplerObjMgr_findOrCreate" },
    { 0x029503d0u, hle_game_029503d0, "game_029503d0_g3d_ResShaderParam_CopyUniform" },
    { 0x02960600u, hle_game_02960600, "game_02960600_g3d_MaterialObj_CalcDirtyBits" },
    { 0x02963cf0u, hle_game_02963cf0, "game_02963cf0_g3d_SubMeshRange_Intersect" },
    { 0x02965ca0u, hle_game_02965ca0, "game_02965ca0_g3d_ShapeObj_TestSubMeshFrustum" },
    { 0x02953b80u, hle_game_02953b80, "game_02953b80_g3d_ResSkeleton_GetBranchEnd" },
    { 0x02abf9b0u, hle_game_02abf9b0, "game_02abf9b0_gsys_Model_buildBoneVisMask" },

    // Group 3 — Stage-0 / Stage-2 / Stage-8 JQ Hot Leaves (17 PCs)
    { 0x02b53b70u, hle_game_02b53b70, "game_02b53b70_gsys_ModelPassMgr_regScene" },
    { 0x02af2f70u, hle_game_02af2f70, "game_02af2f70_gsys_ModelScene_calcPassTable" },
    { 0x02b0a630u, hle_game_02b0a630, "game_02b0a630_gsys_ModelSceneEnv_isEnvDirty" },
    { 0x02aeefe0u, hle_game_02aeefe0, "game_02aeefe0_gsys_ModelScene_calcFlagMask" },
    { 0x02a29a70u, hle_game_02a29a70, "game_02a29a70_agl_RenderDLMgr_swapBuffer" },
    { 0x029b6380u, hle_game_029b6380, "game_029b6380_sead_JobQueue_clear" },
    { 0x029b6290u, hle_game_029b6290, "game_029b6290_sead_JobQueue_setCoreMask" },
    { 0x029b62c0u, hle_game_029b62c0, "game_029b62c0_sead_JobQueue_setAllCoreMasks" },
    { 0x029b6340u, hle_game_029b6340, "game_029b6340_sead_JobQueue_pushJob" },
    { 0x02ac4220u, hle_game_02ac4220, "game_02ac4220_gsys_ModelBufferPool_flip" },
    { 0x02b55a10u, hle_game_02b55a10, "game_02b55a10_gsys_SystemTask_postPushNoop" },
    { 0x02b52030u, hle_game_02b52030, "game_02b52030_gsys_SystemTask_pushModelJob" },
    { 0x02bb2040u, hle_game_02bb2040, "game_02bb2040_aal_FadeValue_calc" },
    { 0x02c9ed60u, hle_game_02c9ed60, "game_02c9ed60_SoundController_update" },
    { 0x02bb0900u, hle_game_02bb0900, "game_02bb0900_aal_LinearFade_calc" },
    { 0x02b8f090u, hle_game_02b8f090, "game_02b8f090_aal_System_calcPreUpdateSub" },

    // Group 4 — EUI Layout & Draw Hot Leaves (17 PCs)
    { 0x02d97520u, hle_game_02d97520, "game_02d97520_eui_Screen_calcBoundsAABB" },
    { 0x029306c0u, hle_game_029306c0, "game_029306c0_ui2d_PaneCalcCtx_ctor" },
    { 0x02916e80u, hle_game_02916e80, "game_02916e80_ui2d_DrawInfo_CopyViewProjMtx" },
    { 0x0292e990u, hle_game_0292e990, "game_0292e990_ui2d_Pane_GetVertexPos" },
    { 0x0292fe30u, hle_game_0292fe30, "game_0292fe30_ui2d_Pane_CalculateMtxTree" },
    { 0x029021d0u, hle_game_029021d0, "game_029021d0_font_CharWriter_ctor" },
    { 0x02902200u, hle_game_02902200, "game_02902200_font_CharWriter_dtor" },
    { 0x02909490u, hle_game_02909490, "game_02909490_font_TextWriterBase_ctor" },
    { 0x02909e00u, hle_game_02909e00, "game_02909e00_font_TextWriterBase_CalcStrWidth" },
    { 0x02909d70u, hle_game_02909d70, "game_02909d70_font_TextWriterBase_CalcStrWidthS" },
    { 0x02cb0900u, hle_game_02cb0900, "game_02cb0900_eui_LayoutEx_drawRecursive" },
    { 0x02930710u, hle_game_02930710, "game_02930710_ui2d_Pane_IsAlignmentSkipped" },
    { 0x02924130u, hle_game_02924130, "game_02924130_ui2d_Alignment_CalcHorizRev" },
    { 0x02924da0u, hle_game_02924da0, "game_02924da0_ui2d_Alignment_CalcVertRev" },
    { 0x029236a0u, hle_game_029236a0, "game_029236a0_ui2d_Alignment_CalcHoriz" },
    { 0x029242e0u, hle_game_029242e0, "game_029242e0_ui2d_Alignment_CalcVert" },
    { 0x029324a0u, hle_game_029324a0, "game_029324a0_ui2d_CaptureTexture_Draw" },
};

const uint32_t g_game_hot_hle_t45_render_eui_k_count =
    (uint32_t)(sizeof(g_game_hot_hle_t45_render_eui_k_table) /
               sizeof(g_game_hot_hle_t45_render_eui_k_table[0]));

const GameHotHleEntry *game_hot_hle_t45_render_eui_k_entries(uint32_t *out_count) {
    if (out_count) *out_count = g_game_hot_hle_t45_render_eui_k_count;
    return g_game_hot_hle_t45_render_eui_k_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void register_game_hot_hle_t45_render_eui_k(void) {
#define T45_CACHE_NVN(name) \
    s_t45_fn_##name     = nvn_lookup_proc(#name); \
    s_t45_va_##name     = (s_t45_fn_##name != NULL) ? (uint32_t)hle_register(#name, s_t45_fn_##name) : 0u; \
    s_t45_slot_##name   = 0u; \
    s_t45_direct_##name = 0u;
    T45_NVN_PROCS(T45_CACHE_NVN)
#undef T45_CACHE_NVN
#ifdef __WIIU__
    t45_st32_relaxed(&s_t45_begin_dl_fast_ok, 0u);
#endif

    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t45_render_eui_k_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}

void game_hot_hle_t45_render_eui_k_register(void) {
    register_game_hot_hle_t45_render_eui_k();
}
#endif
