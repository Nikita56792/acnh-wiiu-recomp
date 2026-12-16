// Native C HLE implementations of Tier-39 (Wave G Eng 6):
//   - Section A: FieldCol P2 Inner Kernels (26 PCs)
//   - Section B: Human/Npc P2 State & vfn_250 + Day-1 Npc State Handlers (11 PCs)
//   - Section C: Top Live-X-Ray JQ/Render Hot Callees + Direct NVN C Bridge (13 PCs)
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) minimize register pressure on Espresso PPC32.
// FP contraction is disabled (-ffp-contract=off + pragma FP_CONTRACT OFF); explicit fmaf() used
// ONLY where ARM64 guest emits fused fmla/fmadd (0x02adedf0 4x4*3x4 matmul) for 0-ULP parity.
// ZERO lwarx/stwcx. or 64-bit atomics emitted in this TU.
// ZERO __thread / TLS variables.
// ZERO eieio / dcbt / dcbtst / dcbi instructions.
// ZERO undefined weak relocations (every cross-TU weak import has a weak fallback body).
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

#ifndef ACNH_HOT_O3
#if defined(__GNUC__) && !defined(__clang__)
#define ACNH_HOT_O3 __attribute__((optimize("O3", "fp-contract=off", "no-jump-tables")))
#else
#define ACNH_HOT_O3
#endif
#endif

#ifndef GAME_HOT_HLE_STANDALONE
#include "acnh_perf_hooks.h"
#include "nvn.h"
#include "rt.h"
#include "wiiu_platform.h"
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
#ifndef ACNH_COLD
#define ACNH_COLD
#endif
void guest_call(Cpu *c, uint64_t addr);
#ifdef GAME_HOT_HLE_TEST_WAVE_J_HOOKS
uint32_t acnh_perf_cpu_gov_level(void);
bool     acnh_perf_dense_island_active(void);
bool     acnh_perf_should_throttle_onscreen_npc_secondary(uint64_t actor_va, uint32_t cadence);
#endif
#endif

// Wave M OTH-1: Weak import for inline NVN pool CPU-cached fast-path (strong def in cmdbuf.c)
extern int nvn_pool_is_cpu_cached(const uint8_t *mem, uint32_t pool_va) __attribute__((weak));

// ============================================================================
// Common endian-safe memory, float, acquire-load, and dispatch helpers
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

ACNH_ALWAYS_INLINE uint32_t t39_f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof(u));
    return u;
}

ACNH_ALWAYS_INLINE float t39_u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

ACNH_ALWAYS_INLINE float t39_fneg_s(float x) {
    return t39_u32_to_f32(t39_f32_to_u32(x) ^ 0x80000000u);
}

// Exact ARM64 FMIN Sd, Sn, Sm (propagates quieted NaN, -0.0 < +0.0)
ACNH_ALWAYS_INLINE float t39_fmin_s(float a, float b) {
    if (a != a) return t39_u32_to_f32(t39_f32_to_u32(a) | 0x00400000u);
    if (b != b) return t39_u32_to_f32(t39_f32_to_u32(b) | 0x00400000u);
    if (a == 0.0f && b == 0.0f) {
        return ((t39_f32_to_u32(a) | t39_f32_to_u32(b)) & 0x80000000u) ? -0.0f : 0.0f;
    }
    return (a < b) ? a : b;
}

// Exact ARM64 `fcvtzs w, s` (NaN -> 0, saturate to [INT32_MIN, INT32_MAX]).
ACNH_ALWAYS_INLINE int32_t t39_fcvtzs_f32(float x) {
    if (x != x) return 0;
    if (x >= 2147483648.0f) return INT32_MAX;
    if (x <= -2147483648.0f) return INT32_MIN;
    return (int32_t)x;
}

ACNH_ALWAYS_INLINE void t39_v_set_u32_zero_hi(Cpu *c, unsigned reg, uint32_t bits) {
    uint8_t *dst = c->v[reg].b;
    le_st32(dst, bits);
    *(acnh_u32u *)(dst + 4) = 0u;
    *(acnh_u64u *)(dst + 8) = 0ull;
}

ACNH_ALWAYS_INLINE void t39_v_setf32_zero_hi(Cpu *c, unsigned reg, float val) {
    t39_v_set_u32_zero_hi(c, reg, t39_f32_to_u32(val));
}

ACNH_ALWAYS_INLINE float t39_v_get_f32(const Cpu *c, unsigned reg) {
    return t39_u32_to_f32(le_ld32(c->v[reg].b));
}

// Exact ARM64 acquire-load byte without lwarx/stwcx.
ACNH_ALWAYS_INLINE uint8_t t39_ldarb(const uint8_t *m, uint32_t a) {
    uint8_t v = m_ld8(m, a);
#if defined(__PPC__) && !defined(__PPC64__)
    __asm__ volatile("isync" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
    return v;
}

ACNH_ALWAYS_INLINE void t39_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

ACNH_ALWAYS_INLINE void t39_tailcall(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

// Exact AArch64 `fsqrt s_out, x; fcmp s_out, s_out; b.vs call_0320e570(x)`
ACNH_ALWAYS_INLINE float t39_sqrtf_exact(Cpu *c, float x, uint64_t fallback_lr) {
    float r = sqrtf(x);
    if (__builtin_expect(r != r, 0)) {
        t39_v_setf32_zero_hi(c, 0u, x);
        t39_call(c, 0x0320e570ull, fallback_lr);
        return t39_v_get_f32(c, 0u);
    }
    return r;
}

// Exact sead::SafeString::calcLength unrolled-by-3 scan (limit 0x80000)
static uint32_t t39_sead_strlen3(const uint8_t *m, uint32_t s, uint8_t nul_ch) {
    uint32_t i = 0u;
    for (;;) {
        if (m_ld8(m, s + i) == nul_ch) return i;
        if (m_ld8(m, s + i + 1u) == nul_ch) return i + 1u;
        if (m_ld8(m, s + i + 2u) == nul_ch) return i + 2u;
        uint32_t chk = i + 2u;
        i += 3u;
        if ((chk >> 19) != 0u) return 0u;
    }
}

// ============================================================================
// Weak fallback definitions for cross-TU HLE direct calls (0 undef weak relocs!)
// Overridden automatically at link time by strong definitions in sibling HLE TUs.
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE

#define T39_WEAK_FALLBACK(sym, pc_u64) \
    __attribute__((weak)) void sym(Cpu *c) { \
        c->pc = (pc_u64); \
        rt_dispatch(c); \
    }

T39_WEAK_FALLBACK(hle_game_0101adc0, 0x0101adc0ull)
T39_WEAK_FALLBACK(hle_game_0101ae40, 0x0101ae40ull)
T39_WEAK_FALLBACK(hle_game_0101c640, 0x0101c640ull)
T39_WEAK_FALLBACK(hle_game_0101c780, 0x0101c780ull)
T39_WEAK_FALLBACK(hle_game_0103fe00, 0x0103fe00ull)
T39_WEAK_FALLBACK(hle_game_01058f00, 0x01058f00ull)
T39_WEAK_FALLBACK(hle_game_01176b10, 0x01176b10ull)
T39_WEAK_FALLBACK(hle_game_0152b340, 0x0152b340ull)
T39_WEAK_FALLBACK(hle_game_0152b3e0, 0x0152b3e0ull)
T39_WEAK_FALLBACK(hle_game_0152b4c0, 0x0152b4c0ull)
T39_WEAK_FALLBACK(hle_game_0152d260, 0x0152d260ull)
T39_WEAK_FALLBACK(hle_game_017bc0b0, 0x017bc0b0ull)
T39_WEAK_FALLBACK(hle_game_01c88310, 0x01c88310ull)
T39_WEAK_FALLBACK(hle_game_01c8e460, 0x01c8e460ull)
T39_WEAK_FALLBACK(hle_game_0298b400, 0x0298b400ull)
T39_WEAK_FALLBACK(hle_game_02990780, 0x02990780ull)
T39_WEAK_FALLBACK(hle_game_029aa0e0, 0x029aa0e0ull)
T39_WEAK_FALLBACK(hle_game_029da6e0, 0x029da6e0ull)
T39_WEAK_FALLBACK(hle_game_029daa30, 0x029daa30ull)
T39_WEAK_FALLBACK(hle_game_02adbfb0, 0x02adbfb0ull)
T39_WEAK_FALLBACK(hle_game_02adc100, 0x02adc100ull)
T39_WEAK_FALLBACK(hle_game_02adc220, 0x02adc220ull)
T39_WEAK_FALLBACK(hle_game_02af14d0, 0x02af14d0ull)
T39_WEAK_FALLBACK(hle_game_02af1670, 0x02af1670ull)
T39_WEAK_FALLBACK(hle_game_02af2580, 0x02af2580ull)
T39_WEAK_FALLBACK(hle_game_02af2670, 0x02af2670ull)
T39_WEAK_FALLBACK(hle_game_02b08c70, 0x02b08c70ull)
T39_WEAK_FALLBACK(hle_game_02b25110, 0x02b25110ull)
T39_WEAK_FALLBACK(hle_game_02f06750, 0x02f06750ull)
T39_WEAK_FALLBACK(hle_game_0320e5c0, 0x0320e5c0ull)
T39_WEAK_FALLBACK(hle_game_0320e5e0, 0x0320e5e0ull)
T39_WEAK_FALLBACK(hle_sead_cs_lock,  0x029a25a0ull)
T39_WEAK_FALLBACK(hle_sead_cs_unlock, 0x029a25c0ull)
// Wave K Eng 4: direct weak calls into t45_render_eui_k.c
T39_WEAK_FALLBACK(hle_game_029cae80, 0x029cae80ull)
T39_WEAK_FALLBACK(hle_game_029d8af0, 0x029d8af0ull)
T39_WEAK_FALLBACK(hle_game_02a09130, 0x02a09130ull)
#undef T39_WEAK_FALLBACK

__attribute__((weak)) uint32_t acnh_perf_cpu_gov_level(void) { return 0u; }
__attribute__((weak)) bool acnh_perf_dense_island_active(void) { return false; }
__attribute__((weak)) bool acnh_perf_should_throttle_onscreen_npc_secondary(
    uint64_t actor_va, uint32_t cadence) {
    (void)actor_va;
    (void)cadence;
    return false;
}

ACNH_ALWAYS_INLINE void t39_call_hle(Cpu *c, void (*fn)(Cpu *), uint64_t pc, uint64_t ret_lr) {
    (void)pc;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}

ACNH_ALWAYS_INLINE void t39_tailcall_hle(Cpu *c, void (*fn)(Cpu *), uint64_t pc) {
    (void)pc;
    fn(c);
}

#else
#define t39_call_hle(c, fn, pc, ret_lr) t39_call((c), (pc), (ret_lr))
#define t39_tailcall_hle(c, fn, pc)     t39_tailcall((c), (pc))
#endif

// ============================================================================
// Direct NVN C bridge dispatch for 0x029cdee0, 0x029c3a70, and 0x029d9eb0
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE

#define T39_NVN_PROCS(X) \
    X(nvnCommandBufferFinalize) \
    X(nvnCommandBufferEndRecording) \
    X(nvnCommandBufferGetControlMemoryUsed) \
    X(nvnCommandBufferGetCommandMemoryUsed) \
    X(nvnMemoryPoolGetFlags) \
    X(nvnMemoryPoolFlushMappedRange) \
    X(nvnTextureViewSetDefaults) \
    X(nvnTextureViewSetSwizzle) \
    X(nvnCommandBufferBarrier)

#define T39_DECL_NVN(name) \
    static HostFn   s_t39_fn_##name   = NULL; \
    static uint32_t s_t39_va_##name   = 0u; \
    static uint32_t s_t39_slot_##name = 0u;
T39_NVN_PROCS(T39_DECL_NVN)
#undef T39_DECL_NVN

ACNH_ALWAYS_INLINE uint32_t t39_ld32_relaxed(const uint32_t *p) {
#ifdef __WIIU__
    return *p;
#else
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#endif
}

ACNH_ALWAYS_INLINE void t39_st32_relaxed(uint32_t *p, uint32_t v) {
#ifdef __WIIU__
    *p = v;
#else
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
#endif
}

ACNH_ALWAYS_INLINE uint32_t t39_nvn_resolve_slot(const uint8_t *m, uint32_t got_va,
                                                 uint32_t *slot_cache) {
    uint32_t slot = t39_ld32_relaxed(slot_cache);
    if (__builtin_expect(slot == 0u, 0)) {
        slot = m_ldp32(m, got_va);
        t39_st32_relaxed(slot_cache, slot);
    }
    return slot;
}

ACNH_ALWAYS_INLINE void t39_call_nvn_direct(Cpu *c, uint32_t got_va, uint32_t *slot_cache,
                                            uint32_t expected_va, HostFn direct_fn,
                                            uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t slot = t39_nvn_resolve_slot(m, got_va, slot_cache);
    uint32_t lo   = m_ld32(m, slot);
    uint32_t hi   = m_ld32(m, slot + 4u);
    if (__builtin_expect(direct_fn != NULL && expected_va != 0u &&
                         lo == expected_va && hi == 0u, 1)) {
        direct_fn(c);
        return;
    }
    t39_call(c, ((uint64_t)hi << 32) | (uint64_t)lo, ret_lr);
}

#define T39_CALL_NVN(c, got_va, proc_name, ret_lr) \
    t39_call_nvn_direct((c), (got_va), &s_t39_slot_##proc_name, s_t39_va_##proc_name, s_t39_fn_##proc_name, (ret_lr))

#define T39_TAIL_NVN(c, got_va, proc_name) \
    t39_call_nvn_direct((c), (got_va), &s_t39_slot_##proc_name, s_t39_va_##proc_name, s_t39_fn_##proc_name, (c)->x[30])

#else

#define T39_CALL_NVN(c, got_va, proc_name, ret_lr) \
    do { \
        uint32_t _sl = m_ldp32((c)->mem, (got_va)); \
        t39_call((c), m_ld64((c)->mem, _sl), (ret_lr)); \
    } while (0)

#define T39_TAIL_NVN(c, got_va, proc_name) \
    do { \
        uint32_t _sl = m_ldp32((c)->mem, (got_va)); \
        t39_tailcall((c), m_ld64((c)->mem, _sl)); \
    } while (0)

#endif

// Forward declarations for intra-TU direct HLE calls and registration table
void hle_game_01186a40(Cpu *c);
void hle_game_01186a50(Cpu *c);
void hle_game_01186b00(Cpu *c);
void hle_game_01186c30(Cpu *c);
void hle_game_01186c40(Cpu *c);
void hle_game_01186c50(Cpu *c);
void hle_game_01186d10(Cpu *c);
void hle_game_01176fd0(Cpu *c);
void hle_game_011771f0(Cpu *c);
void hle_game_01177410(Cpu *c);
void hle_game_01177630(Cpu *c);
void hle_game_01177850(Cpu *c);
void hle_game_01177a50(Cpu *c);
void hle_game_01177c50(Cpu *c);
void hle_game_01177e50(Cpu *c);
void hle_game_01174680(Cpu *c);
void hle_game_011752c0(Cpu *c);
void hle_game_0101c510(Cpu *c);
void hle_game_0101c520(Cpu *c);
void hle_game_011587d0(Cpu *c);
void hle_game_0115cf80(Cpu *c);
void hle_game_010192e0(Cpu *c);
void hle_game_01197130(Cpu *c);
void hle_game_0115eb10(Cpu *c);
void hle_game_0115e200(Cpu *c);
void hle_game_0118ba40(Cpu *c);
void hle_game_01747fc0(Cpu *c);
void hle_game_0152e910(Cpu *c);
void hle_game_0152e960(Cpu *c);
void hle_game_014db950(Cpu *c);
void hle_game_014db9d0(Cpu *c);
void hle_game_01b12d20(Cpu *c);
void hle_game_01b26270(Cpu *c);

void hle_game_017c83d0(Cpu *c);
void hle_game_01dad780(Cpu *c);
void hle_game_01e2ce20(Cpu *c);
void hle_game_01c87710(Cpu *c);
void hle_game_01c8d770(Cpu *c);
void hle_game_01c8cd10(Cpu *c);
void hle_game_01c8e3b0(Cpu *c);
void hle_game_01c8a750(Cpu *c);
void hle_game_01c8a760(Cpu *c);
void hle_game_01c8a880(Cpu *c);
void hle_game_01c8b1f0(Cpu *c);

void hle_game_02ab4980(Cpu *c);
void hle_game_02af1420(Cpu *c);
void hle_game_02af13a0(Cpu *c);
void hle_game_02af2190(Cpu *c);
void hle_game_02af2bb0(Cpu *c);
void hle_game_029cdee0(Cpu *c);
void hle_game_029c4910(Cpu *c);
void hle_game_029a30d0(Cpu *c);
void hle_game_02adedf0(Cpu *c);
void hle_game_029d9eb0(Cpu *c);
void hle_game_02ae39e0(Cpu *c);
void hle_game_02b34f80(Cpu *c);
void hle_game_029c3a70(Cpu *c);

// Wave J P2.3 / P2.5 / P2.6 forward declarations
void hle_game_029cb4e0(Cpu *c);
void hle_game_029cc690(Cpu *c);
void hle_game_029a4530(Cpu *c);
void hle_game_029a4300(Cpu *c);
void hle_game_029a3da0(Cpu *c);
void hle_game_029d10f0(Cpu *c);
void hle_game_0292e900(Cpu *c);
void hle_game_02d5ded0(Cpu *c);
void hle_game_02a08280(Cpu *c);
void hle_game_02a08370(Cpu *c);

const GameHotHleEntry *game_hot_hle_t39_field_jq_hot_entries(uint32_t *out_count);
#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t39_field_jq_hot_register(void);
#endif

// ============================================================================
// SECTION A: FieldCol P2 Inner Kernels (26 PCs)
// ============================================================================

// 1-6. FieldCol 4-insn attribute comparison leaves
ACNH_HOT void hle_game_01186a40(Cpu *c) { c->x[0] = (m_ld32(c->mem, (uint32_t)c->x[0]) == 0x1du) ? 1ull : 0ull; }
ACNH_HOT void hle_game_01186a50(Cpu *c) { c->x[0] = (m_ld32(c->mem, (uint32_t)c->x[0]) == 0x2eu) ? 1ull : 0ull; }
ACNH_HOT void hle_game_01186b00(Cpu *c) { c->x[0] = (m_ld32(c->mem, (uint32_t)c->x[0]) == 0x25u) ? 1ull : 0ull; }
ACNH_HOT void hle_game_01186c30(Cpu *c) { c->x[0] = (m_ld32(c->mem, (uint32_t)c->x[0]) == 0x08u) ? 1ull : 0ull; }
ACNH_HOT void hle_game_01186c40(Cpu *c) { c->x[0] = (m_ld32(c->mem, (uint32_t)c->x[0]) == 0x2bu) ? 1ull : 0ull; }
ACNH_HOT void hle_game_01186c50(Cpu *c) { c->x[0] = (m_ld32(c->mem, (uint32_t)c->x[0]) == 0x29u) ? 1ull : 0ull; }

// 7. 0x01186d10 (10 insns): FieldMgr grid query wrapper -> 0x01163710
ACNH_HOT void hle_game_01186d10(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t mgr_slot = m_ldp32(m, 0x042d0de8u);
    uint64_t mgr = m_ld64(m, mgr_slot);
    if (mgr == 0ull || m_ld64(m, (uint32_t)mgr + 0xa0u) == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    c->x[1] = c->x[0];
    c->x[0] = mgr + 0x28ull;
    t39_tailcall(c, 0x01163710ull);
}

// Parameterized helper for the 4 FieldCol flat-cliff quadrant leaves (126-128 insns each):
//   0x01177850 (attr 0x30, h 0x00), 0x01177a50 (0x31, 0x0c),
//   0x01177c50 (attr 0x32, h 0x18), 0x01177e50 (0x33, 0x24)
static inline uint32_t t39_fc_flat_cliff_quad(const uint8_t *m, uint32_t x19, uint32_t x20,
                                              uint32_t attr_off, uint32_t h_off) {
    int32_t w8 = (int32_t)m_ld32(m, x20 + 8u);
    int32_t w9 = (int32_t)m_ld32(m, x20 + 0xcu);

    uint32_t w10 = 7u;
    if (w8 >= 0 && w9 >= 0) {
        uint32_t w11 = m_ld32(m, x19 + 0x30u);
        if (w11 > (uint32_t)w8) {
            uint32_t h = m_ld32(m, x19 + 0x34u);
            if (h > (uint32_t)w9) {
                uint32_t arr58 = m_ldp32(m, x19 + 0x58u);
                if (arr58 != 0u) {
                    uint32_t cap50 = m_ld32(m, x19 + 0x50u);
                    uint32_t idx   = w11 * (uint32_t)w9 + (uint32_t)w8;
                    if (cap50 > idx) {
                        uint32_t elem = (uint32_t)((int64_t)arr58 + (int64_t)(int32_t)idx * 0x34LL);
                        w10 = (uint32_t)m_ld8(m, elem + attr_off);
                    }
                }
            }
        }
    }
    if (w10 != 7u) return 0u;

    uint32_t attr = 0u;
    if (w8 >= 0 && w9 >= 0) {
        uint32_t w11 = m_ld32(m, x19 + 0x30u);
        if (w11 > (uint32_t)w8) {
            uint32_t h = m_ld32(m, x19 + 0x34u);
            if (h > (uint32_t)w9) {
                uint32_t idx   = w11 * (uint32_t)w9 + (uint32_t)w8;
                uint32_t cap40 = m_ld32(m, x19 + 0x40u);
                if (cap40 > idx) {
                    uint64_t arr48 = m_ld64(m, x19 + 0x48u);
                    uint64_t elem  = (uint64_t)((int64_t)arr48 + (int64_t)(int32_t)idx * 0x34LL);
                    if (elem != 0ull) {
                        attr = (uint32_t)m_ld8(m, (uint32_t)elem + attr_off);
                    }
                }
            }
        }
    }
    // 0x01186a30: *(uint32_t*)x0 == 5
    if (attr != 5u) return 0u;

    int32_t x2 = (int32_t)m_ld32(m, x20 + 8u);
    if (x2 < 0) return 1u;
    int32_t z2 = (int32_t)m_ld32(m, x20 + 0xcu);
    if (z2 < 0) return 1u;
    uint32_t w10b = m_ld32(m, x19 + 0x30u);
    if (w10b <= (uint32_t)x2) return 1u;
    uint32_t w11b = m_ld32(m, x19 + 0x34u);
    if (w11b <= (uint32_t)z2) return 1u;
    uint32_t idx2 = w10b * (uint32_t)z2 + (uint32_t)x2;
    if (m_ld32(m, x19 + 0x40u) <= idx2) return 1u;
    uint64_t arr48 = m_ld64(m, x19 + 0x48u);
    uint64_t elem2 = (uint64_t)((int64_t)arr48 + (int64_t)(int32_t)idx2 * 0x34LL);
    if (elem2 == 0ull) return 1u;

    uint32_t e32 = (uint32_t)elem2;
    float s0 = m_ldf32(m, e32 + h_off);
    float s3 = m_ldf32(m, e32 + h_off + 4u);
    float s1 = m_ldf32(m, 0x039d5ed8u);
    float d0 = s0 - s3;
    if (!(d0 <= s1)) return 0u;
    float s2 = m_ldf32(m, 0x039d5edcu);
    if (d0 < s2) return 0u;

    float s4 = m_ldf32(m, e32 + h_off + 8u);
    float d1 = s3 - s4;
    if (!(d1 <= s1)) return 0u;
    if (d1 < s2) return 0u;

    float d2 = s4 - s0;
    if (!(d2 <= s1)) return 0u;
    if (d2 < s2) return 0u;
    return 1u;
}

// Parameterized helper for the 4 FieldCol slope-cliff quadrant leaves (135-136 insns each):
//   0x01176fd0 (attr 0x30, h 0x00), 0x011771f0 (0x31, 0x0c),
//   0x01177410 (attr 0x32, h 0x18), 0x01177630 (0x33, 0x24)
static inline uint32_t t39_fc_slope_cliff_quad(const uint8_t *m, uint32_t x19, uint32_t x20,
                                               uint32_t attr_off, uint32_t h_off) {
    int32_t w8 = (int32_t)m_ld32(m, x20 + 8u);
    int32_t w9 = (int32_t)m_ld32(m, x20 + 0xcu);

    uint32_t w10_res = 7u;
    if (w8 >= 0 && w9 >= 0) {
        uint32_t w10 = m_ld32(m, x19 + 0x30u);
        if (w10 > (uint32_t)w8) {
            uint32_t w11 = m_ld32(m, x19 + 0x34u);
            if (w11 > (uint32_t)w9) {
                uint32_t cap60 = m_ld32(m, x19 + 0x60u);
                uint32_t idx   = w10 * (uint32_t)w9 + (uint32_t)w8;
                if (cap60 > idx) {
                    uint64_t arr68 = m_ld64(m, x19 + 0x68u);
                    uint64_t p = (uint64_t)((int64_t)arr68 + ((int64_t)(int32_t)idx << 2));
                    if (p != 0ull) {
                        if ((m_ld32(m, (uint32_t)p) & 1u) != 0u) {
                            return 0u;
                        }
                    }
                }
            }
            uint32_t w11b = m_ld32(m, x19 + 0x34u);
            if (w11b > (uint32_t)w9) {
                uint32_t arr58 = m_ldp32(m, x19 + 0x58u);
                if (arr58 != 0u) {
                    uint32_t cap50 = m_ld32(m, x19 + 0x50u);
                    uint32_t idx   = w10 * (uint32_t)w9 + (uint32_t)w8;
                    if (cap50 > idx) {
                        uint32_t elem = (uint32_t)((int64_t)arr58 + (int64_t)(int32_t)idx * 0x34LL);
                        w10_res = (uint32_t)m_ld8(m, elem + attr_off);
                    }
                }
            }
        }
    }
    if (w10_res != 7u) return 0u;

    uint32_t attr = 0u;
    if (w8 >= 0 && w9 >= 0) {
        uint32_t w11 = m_ld32(m, x19 + 0x30u);
        if (w11 > (uint32_t)w8) {
            uint32_t h = m_ld32(m, x19 + 0x34u);
            if (h > (uint32_t)w9) {
                uint32_t idx   = w11 * (uint32_t)w9 + (uint32_t)w8;
                uint32_t cap40 = m_ld32(m, x19 + 0x40u);
                if (cap40 > idx) {
                    uint64_t arr48 = m_ld64(m, x19 + 0x48u);
                    uint64_t elem  = (uint64_t)((int64_t)arr48 + (int64_t)(int32_t)idx * 0x34LL);
                    if (elem != 0ull) {
                        attr = (uint32_t)m_ld8(m, (uint32_t)elem + attr_off);
                    }
                }
            }
        }
    }
    if (attr != 5u) return 0u;

    int32_t x2 = (int32_t)m_ld32(m, x20 + 8u);
    if (x2 < 0) return 0u;
    int32_t z2 = (int32_t)m_ld32(m, x20 + 0xcu);
    if (z2 < 0) return 0u;
    uint32_t w10b = m_ld32(m, x19 + 0x30u);
    if (w10b <= (uint32_t)x2) return 0u;
    uint32_t w11b = m_ld32(m, x19 + 0x34u);
    if (w11b <= (uint32_t)z2) return 0u;
    uint32_t idx2 = w10b * (uint32_t)z2 + (uint32_t)x2;
    if (m_ld32(m, x19 + 0x40u) <= idx2) return 0u;
    uint64_t arr48 = m_ld64(m, x19 + 0x48u);
    uint64_t elem2 = (uint64_t)((int64_t)arr48 + (int64_t)(int32_t)idx2 * 0x34LL);
    if (elem2 == 0ull) return 0u;

    uint32_t e32 = (uint32_t)elem2;
    float s0 = m_ldf32(m, e32 + h_off);
    float s3 = m_ldf32(m, e32 + h_off + 4u);
    float s1 = m_ldf32(m, 0x039d5ed8u);
    float d0 = s0 - s3;
    if (!(d0 <= s1)) return 1u;
    float s2 = m_ldf32(m, 0x039d5edcu);
    if (d0 < s2) return 1u;

    float s4 = m_ldf32(m, e32 + h_off + 8u);
    float d1 = s3 - s4;
    if (!(d1 <= s1)) return 1u;
    if (d1 < s2) return 1u;

    float d2 = s4 - s0;
    if (!(d2 <= s1)) return 1u;
    if (d2 >= s2) return 0u;
    return 1u;
}

// W2.5: All 4 FieldCol flat-cliff quadrant leaves
ACNH_HOT void hle_game_01177850(Cpu *c) {
    c->x[0] = (uint64_t)t39_fc_flat_cliff_quad(c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1], 0x30u, 0x00u);
}
ACNH_HOT void hle_game_01177a50(Cpu *c) {
    c->x[0] = (uint64_t)t39_fc_flat_cliff_quad(c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1], 0x31u, 0x0cu);
}
ACNH_HOT void hle_game_01177c50(Cpu *c) {
    c->x[0] = (uint64_t)t39_fc_flat_cliff_quad(c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1], 0x32u, 0x18u);
}
// 8. 0x01177e50 (126 insns): FieldCol flat-cliff check A (quadrant 3)
ACNH_HOT void hle_game_01177e50(Cpu *c) {
    c->x[0] = (uint64_t)t39_fc_flat_cliff_quad(c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1], 0x33u, 0x24u);
}

// W2.5: All 4 FieldCol slope-cliff quadrant leaves
ACNH_HOT void hle_game_01176fd0(Cpu *c) {
    c->x[0] = (uint64_t)t39_fc_slope_cliff_quad(c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1], 0x30u, 0x00u);
}
// 9. 0x011771f0 (135 insns): FieldCol slope-cliff check B (quadrant 1)
ACNH_HOT void hle_game_011771f0(Cpu *c) {
    c->x[0] = (uint64_t)t39_fc_slope_cliff_quad(c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1], 0x31u, 0x0cu);
}
ACNH_HOT void hle_game_01177410(Cpu *c) {
    c->x[0] = (uint64_t)t39_fc_slope_cliff_quad(c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1], 0x32u, 0x18u);
}
ACNH_HOT void hle_game_01177630(Cpu *c) {
    c->x[0] = (uint64_t)t39_fc_slope_cliff_quad(c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1], 0x33u, 0x24u);
}

// Helper: resolve cell attr byte [+attr_off] preferring [x22+0x58] unless == 7, falling back to [x22+0x48]
static inline uint32_t t39_fc_cell_attr(const uint8_t *m, uint32_t x22, uint32_t x19, uint32_t attr_off) {
    int32_t w9 = (int32_t)m_ld32(m, x19 + 8u);
    if (w9 < 0) return 0u;
    int32_t w10 = (int32_t)m_ld32(m, x19 + 0xcu);
    if (w10 < 0) return 0u;
    uint32_t w11 = m_ld32(m, x22 + 0x30u);
    if (w11 <= (uint32_t)w9) return 0u;
    if (m_ld32(m, x22 + 0x34u) <= (uint32_t)w10) return 0u;

    uint32_t idx   = w11 * (uint32_t)w10 + (uint32_t)w9;
    uint64_t arr58 = m_ld64(m, x22 + 0x58u);
    uint64_t p58   = 0ull;
    if (arr58 != 0ull && m_ld32(m, x22 + 0x50u) > idx) {
        p58 = (uint64_t)((int64_t)arr58 + (int64_t)(int32_t)idx * 0x34LL);
    }
    uint64_t p48 = 0ull;
    if (m_ld32(m, x22 + 0x40u) > idx) {
        p48 = (uint64_t)((int64_t)m_ld64(m, x22 + 0x48u) + (int64_t)(int32_t)idx * 0x34LL);
    }
    if (p58 != 0ull) {
        uint8_t b58 = m_ld8(m, (uint32_t)p58 + attr_off);
        if (b58 != 7u) return (uint32_t)b58;
    }
    return (p48 != 0ull) ? (uint32_t)m_ld8(m, (uint32_t)p48 + attr_off) : 0u;
}

static inline void t39_fc_classify_boundary(Cpu *c, uint32_t attr_off,
                                            uint32_t flat_attr_off, uint32_t flat_h_off,
                                            uint32_t slope_attr_off, uint32_t slope_h_off,
                                            uint64_t lr_d10_1, uint64_t lr_d10_2) {
    const uint8_t *m = c->mem;
    uint32_t x22 = (uint32_t)c->x[0];
    uint32_t w1  = (uint32_t)c->x[1];
    uint32_t w2  = (uint32_t)c->x[2];
    uint32_t x20 = (uint32_t)c->x[3];
    uint32_t x19 = (uint32_t)c->x[4];
    uint32_t w21 = (uint32_t)c->x[5];

    uint32_t w23 = 0u;
    int hit_case1 = 0;

    // 0x01186a40(&w1) -> w1 == 0x1d
    if (w1 == 0x1du) {
        uint32_t attr48 = 0u;
        int32_t gx = (int32_t)m_ld32(m, x19 + 8u);
        int32_t gz = (int32_t)m_ld32(m, x19 + 0xcu);
        if (gx >= 0 && gz >= 0) {
            uint32_t w11 = m_ld32(m, x22 + 0x30u);
            if (w11 > (uint32_t)gx && m_ld32(m, x22 + 0x34u) > (uint32_t)gz) {
                uint32_t idx = w11 * (uint32_t)gz + (uint32_t)gx;
                if (m_ld32(m, x22 + 0x40u) > idx) {
                    uint64_t elem = (uint64_t)((int64_t)m_ld64(m, x22 + 0x48u) +
                                               (int64_t)(int32_t)idx * 0x34LL);
                    if (elem != 0ull) {
                        attr48 = (uint32_t)m_ld8(m, (uint32_t)elem + attr_off);
                    }
                }
            }
        }
        // 0x01186a50(&attr48) -> attr48 == 0x2e
        if (attr48 == 0x2eu) {
            hit_case1 = 1;
        }
    }

    if (!hit_case1) {
        if (t39_fc_flat_cliff_quad(m, x22, x20, flat_attr_off, flat_h_off) != 0u) {
            if (t39_fc_slope_cliff_quad(m, x22, x19, slope_attr_off, slope_h_off) != 0u) {
                hit_case1 = 1;
            }
        }
    }
    if (hit_case1) {
        w23 = 1u;
    }

    // Check 2: 0x01186b00(attr) -> 0x25; 0x01186b00(w1) -> 0x25
    uint32_t a1 = t39_fc_cell_attr(m, x22, x19, attr_off);
    if (a1 == 0x25u && w1 != 0x25u) {
        w23 = 2u;
    }

    // Check 3: 0x01186c50(w1) -> 0x29; 0x01186c40(w2) -> 0x2b
    if (w1 == 0x29u && w2 == 0x2bu) {
        w23 = 2u;
    }

    // Check 4: 0x01186c30(attr) -> 0x08; 0x01186c30(w1) -> 0x08
    if (a1 == 0x08u && w1 != 0x08u) {
        w23 = 4u;
    }

    // Check 5: if (w21 & 1): !0x01186d10(x20) && 0x01186d10(x19) -> w23 = 3
    if ((w21 & 1u) != 0u) {
        c->x[0] = (uint64_t)x20;
        t39_call_hle(c, hle_game_01186d10, 0x01186d10ull, lr_d10_1);
        if ((c->x[0] & 1ull) == 0ull) {
            c->x[0] = (uint64_t)x19;
            t39_call_hle(c, hle_game_01186d10, 0x01186d10ull, lr_d10_2);
            if ((c->x[0] & 1ull) != 0ull) {
                w23 = 3u;
            }
        }
    }

    c->x[0] = (uint64_t)w23;
}

// 10. 0x011752c0 (207 insns, HOT 1.13% self): FieldCol boundary transition classifier (quad 1)
ACNH_HOT void hle_game_011752c0(Cpu *c) {
    t39_fc_classify_boundary(c, 0x31u, 0x33u, 0x24u, 0x31u, 0x0cu,
                             0x01175548ull, 0x01175554ull);
}

// W2.5: 0x01174680 (207 insns, HOT0): FieldCol boundary transition classifier (quad 3)
ACNH_HOT void hle_game_01174680(Cpu *c) {
    t39_fc_classify_boundary(c, 0x33u, 0x31u, 0x0cu, 0x33u, 0x24u,
                             0x011748f8ull, 0x01174904ull);
}

// 11 & 12. 0x0101c510 (4i) & 0x0101c520 (68i): sead::Mathf::atan2Idx
static uint32_t t39_atan_idx_call(Cpu *c, float ratio, uint64_t ret_lr) {
    t39_v_setf32_zero_hi(c, 0u, ratio);
    t39_call_hle(c, hle_game_0298b400, 0x0298b400ull, ret_lr);
    return (uint32_t)c->x[0];
}

ACNH_HOT void hle_game_0101c520(Cpu *c) {
    float s0 = t39_v_get_f32(c, 0u);
    float s1 = t39_v_get_f32(c, 1u);

    if (s0 == 0.0f && s1 == 0.0f) {
        c->x[0] = 0ull;
        return;
    }
    if (!(s1 >= 0.0f)) {
        if (!(s0 >= 0.0f)) {
            if (s1 <= s0) {
                uint32_t a = t39_atan_idx_call(c, s0 / s1, 0x0101c610ull);
                c->x[0] = (uint64_t)(a ^ 0x80000000u);
            } else {
                uint32_t a = t39_atan_idx_call(c, s1 / s0, 0x0101c5b0ull);
                c->x[0] = (uint64_t)(0xc0000000u - a);
            }
            return;
        }
        float ns1 = t39_fneg_s(s1);
        if (ns1 >= s0) {
            uint32_t a = t39_atan_idx_call(c, s0 / ns1, 0x0101c5ecull);
            c->x[0] = (uint64_t)(0x80000000u - a);
        } else {
            uint32_t a = t39_atan_idx_call(c, ns1 / s0, 0x0101c568ull);
            c->x[0] = (uint64_t)(a + 0x40000000u);
        }
        return;
    }
    // s1 >= 0.0f
    if (!(s0 >= 0.0f)) {
        float ns0 = t39_fneg_s(s0);
        if (ns0 <= s1) {
            uint32_t a = t39_atan_idx_call(c, ns0 / s1, 0x0101c624ull);
            c->x[0] = (uint64_t)(uint32_t)(-(int32_t)a);
        } else {
            uint32_t a = t39_atan_idx_call(c, s1 / ns0, 0x0101c5d4ull);
            c->x[0] = (uint64_t)(a + 0xc0000000u);
        }
        return;
    }
    if (s1 >= s0) {
        t39_v_setf32_zero_hi(c, 0u, s0 / s1);
        t39_tailcall_hle(c, hle_game_0298b400, 0x0298b400ull);
        return;
    }
    uint32_t a = t39_atan_idx_call(c, s1 / s0, 0x0101c590ull);
    c->x[0] = (uint64_t)(0x40000000u - a);
}

ACNH_HOT void hle_game_0101c510(Cpu *c) {
    V128 v0 = c->v[0];
    c->v[0] = c->v[1];
    c->v[1] = v0;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_0101c520(c);
#else
    t39_tailcall(c, 0x0101c520ull);
#endif
}

// Helper for 0x011587d0 / 0x0115cf80: exact ARM64 `fcmp d, hi; b.hi fail; fcmp d, lo; b.lt fail`
ACNH_ALWAYS_INLINE int t39_in_band(float d, float lo, float hi) {
    return (d <= hi) && (d >= lo);
}

// Helper for 0x011587d0: search vertex array [0..cnt-1] for (px, pz, angle) within (s8, s9, 0x071c71c8u)
static int32_t t39_011587d0_find_pos_ang(Cpu *c, uint32_t x24, uint32_t p_va, uint32_t angle,
                                         uint32_t tmp_sp, uint64_t ret_lr) {
    uint8_t *m    = c->mem;
    uint32_t x28  = x24 + 0x2670u;
    uint32_t cnt  = m_ld32(m, x28);
    if (cnt == 0u) return -1;
    uint32_t base = x24 + 0x2674u;
    float    s8   = m_ldf32(m, 0x039d605cu);
    float    s9   = m_ldf32(m, 0x039d5f24u);

    for (uint32_t i = 0u; i < cnt; i++) {
        uint32_t elem = (i < 0x40u) ? (base + i * 0x18u) : base;
        float dx = m_ldf32(m, p_va) - m_ldf32(m, elem);
        if (!t39_in_band(dx, s9, s8)) continue;
        float dz = m_ldf32(m, p_va + 8u) - m_ldf32(m, elem + 8u);
        if (!t39_in_band(dz, s9, s8)) continue;

        c->x[0] = (uint64_t)tmp_sp;
        c->x[1] = (uint64_t)angle;
        c->x[2] = (uint64_t)m_ld32(m, elem + 0x10u);
        t39_call_hle(c, hle_game_0101c640, 0x0101c640ull, ret_lr);
        if (m_ld32(m, tmp_sp) <= 0x071c71c8u) {
            return (int32_t)i;
        }
        cnt = m_ld32(m, x28);
    }
    return -1;
}

static int32_t t39_011587d0_find_pos_only(const uint8_t *m, uint32_t x24, uint32_t p_va, uint32_t cnt) {
    if (cnt == 0u) return -1;
    uint32_t base = x24 + 0x2674u;
    float    s8   = m_ldf32(m, 0x039d605cu);
    float    s9   = m_ldf32(m, 0x039d5f24u);
    float    px   = m_ldf32(m, p_va);
    float    pz   = m_ldf32(m, p_va + 8u);
    for (uint32_t i = 0u; i < cnt; i++) {
        uint32_t elem = (i < 0x40u) ? (base + i * 0x18u) : base;
        if (!t39_in_band(px - m_ldf32(m, elem), s9, s8)) continue;
        if (!t39_in_band(pz - m_ldf32(m, elem + 8u), s9, s8)) continue;
        return (int32_t)i;
    }
    return -1;
}

static void t39_011587d0_append_vtx(uint8_t *m, uint32_t x24, uint32_t cnt, uint32_t p_va,
                                    uint32_t angle, uint32_t cluster) {
    uint32_t base = x24 + 0x2674u;
    uint32_t dst  = base + cnt * 0x18u;
    m_st32(m, dst,      m_ld32(m, p_va));
    m_st32(m, dst + 4u, m_ld32(m, p_va + 4u));
    m_st32(m, dst + 8u, m_ld32(m, p_va + 8u));
    uint32_t cur = m_ld32(m, x24 + 0x2670u);
    uint32_t e   = (cur < 0x40u) ? (base + cur * 0x18u) : base;
    m_st32(m, e + 0x10u, angle);
    m_st32(m, e + 0x0cu, cluster);
    m_st8(m,  e + 0x14u, 0u);
    m_st8(m,  e + 0x15u, 0u);
    m_st32(m, x24 + 0x2670u, cur + 1u);
}

static void t39_011587d0_min_y(uint8_t *m, uint32_t x24, int32_t idx, uint32_t p_va) {
    uint32_t base = x24 + 0x2674u;
    uint32_t e    = ((uint32_t)idx < 0x40u) ? (base + (uint32_t)idx * 0x18u) : base;
    float    cur  = m_ldf32(m, e + 4u);
    float    ny   = m_ldf32(m, p_va + 4u);
    if (cur > ny) {
        m_stf32(m, e + 4u, ny);
    }
}

static void t39_011587d0_relabel_cluster(uint8_t *m, uint32_t x24, int32_t idx, uint32_t target_c) {
    uint32_t base  = x24 + 0x2674u;
    uint32_t e     = ((uint32_t)idx < 0x40u) ? (base + (uint32_t)idx * 0x18u) : base;
    uint32_t old_c = m_ld32(m, e + 0x0cu);
    if (old_c == target_c) return;
    uint32_t cnt = m_ld32(m, x24 + 0x2670u);
    for (uint32_t i = 0u; i < cnt; i++) {
        uint32_t cur = (i < 0x40u) ? (base + i * 0x18u) : base;
        if (m_ld32(m, cur + 0x0cu) == old_c) {
            m_st32(m, cur + 0x0cu, target_c);
        }
    }
}

// 13. 0x011587d0 (988 insns, HOT 0.38% self): FieldCol vertex/cluster builder
ACNH_HOT void hle_game_011587d0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t x24      = (uint32_t)c->x[0];
    uint32_t w20      = (uint32_t)c->x[1];
    uint32_t p0       = (uint32_t)c->x[2];
    uint32_t p1       = (uint32_t)c->x[3];
    uint32_t p2       = (uint32_t)c->x[4];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0xa0ull);
    uint32_t tmp_sp   = sp32 + 0x2cu;
    c->sp = (uint64_t)sp32;

    uint32_t x28  = x24 + 0x2670u;
    uint32_t base = x24 + 0x2674u;

    int32_t idx0 = -1, idx1 = -1, idx2 = -1;
    int need0 = 1, need1 = 1, need2 = 1;
    int32_t w9 = -1, w10 = -1, w11 = -1;

    if (m_ld32(m, x28) != 0u) {
        idx0 = t39_011587d0_find_pos_ang(c, x24, p0, w20, tmp_sp, 0x01158898ull);
        if (idx0 != -1) {
            t39_011587d0_min_y(m, x24, idx0, p0);
            need0 = 0;
        }
        if (m_ld32(m, x28) != 0u) {
            idx1 = t39_011587d0_find_pos_ang(c, x24, p1, w20, tmp_sp, 0x01158944ull);
            if (idx1 != -1) {
                t39_011587d0_min_y(m, x24, idx1, p1);
                need1 = 0;
            }
            if (m_ld32(m, x28) != 0u) {
                idx2 = t39_011587d0_find_pos_ang(c, x24, p2, w20, tmp_sp, 0x011589fcull);
                if (idx2 != -1) {
                    t39_011587d0_min_y(m, x24, idx2, p2);
                    need2 = 0;
                }
                uint32_t cnt2 = m_ld32(m, x28);
                if (cnt2 != 0u) {
                    w9  = t39_011587d0_find_pos_only(m, x24, p0, cnt2);
                    w10 = t39_011587d0_find_pos_only(m, x24, p1, cnt2);
                    w11 = t39_011587d0_find_pos_only(m, x24, p2, cnt2);
                }
            }
        }
    }

    uint32_t cnt = m_ld32(m, x28);
    if (w9 == -1 && w10 == -1 && w11 == -1) {
        // Brand-new cluster
        if (cnt > 0x3fu) {
            c->sp = saved_sp;
            return;
        }
        uint32_t new_c = m_ld32(m, x24 + 0x266cu) + 1u;
        m_st32(m, x24 + 0x266cu, new_c);
        t39_011587d0_append_vtx(m, x24, cnt, p0, w20, new_c);

        // p1
        int32_t f1 = t39_011587d0_find_pos_ang(c, x24, p1, w20, tmp_sp, 0x01158bf8ull);
        if (f1 != -1) {
            t39_011587d0_min_y(m, x24, f1, p1);
        } else {
            uint32_t c1 = m_ld32(m, x28);
            if (c1 > 0x3fu) {
                c->sp = saved_sp;
                return;
            }
            t39_011587d0_append_vtx(m, x24, c1, p1, w20, m_ld32(m, x24 + 0x266cu));
        }

        // p2
        int32_t f2 = t39_011587d0_find_pos_ang(c, x24, p2, w20, tmp_sp, 0x01158d30ull);
        if (f2 != -1) {
            t39_011587d0_min_y(m, x24, f2, p2);
        } else {
            uint32_t c2 = m_ld32(m, x28);
            if (c2 > 0x3fu) {
                c->sp = saved_sp;
                return;
            }
            t39_011587d0_append_vtx(m, x24, c2, p2, w20, m_ld32(m, x24 + 0x266cu));
        }
        c->sp = saved_sp;
        return;
    }

    // Merge into minimum cluster ID across matched w9/w10/w11
    uint32_t w26 = 0x40u;
    if (w9 != -1) {
        uint32_t e = ((uint32_t)w9 < 0x40u) ? (base + (uint32_t)w9 * 0x18u) : base;
        w26 = m_ld32(m, e + 0x0cu);
    }
    if (w10 != -1) {
        uint32_t e = ((uint32_t)w10 < 0x40u) ? (base + (uint32_t)w10 * 0x18u) : base;
        uint32_t cv = m_ld32(m, e + 0x0cu);
        if (w26 > cv) w26 = cv;
    }
    if (w11 != -1) {
        uint32_t e = ((uint32_t)w11 < 0x40u) ? (base + (uint32_t)w11 * 0x18u) : base;
        uint32_t cv = m_ld32(m, e + 0x0cu);
        if (w26 > cv) w26 = cv;
    }

    // Insert or update p0
    if (need0) {
        if (cnt > 0x3fu) {
            c->sp = saved_sp;
            return;
        }
        t39_011587d0_append_vtx(m, x24, cnt, p0, w20, w26);
        idx0 = (int32_t)cnt;
    } else {
        t39_011587d0_min_y(m, x24, idx0, p0);
    }

    // Insert or update p1
    if (need1) {
        int32_t f1 = t39_011587d0_find_pos_ang(c, x24, p1, w20, tmp_sp, 0x01159210ull);
        if (f1 != -1) {
            t39_011587d0_min_y(m, x24, f1, p1);
            idx1 = f1;
        } else {
            uint32_t c1 = m_ld32(m, x28);
            if (c1 > 0x3fu) {
                c->sp = saved_sp;
                return;
            }
            t39_011587d0_append_vtx(m, x24, c1, p1, w20, w26);
            idx1 = (int32_t)c1;
        }
    } else {
        t39_011587d0_min_y(m, x24, idx1, p1);
    }

    // Insert or update p2
    if (need2) {
        int32_t f2 = t39_011587d0_find_pos_ang(c, x24, p2, w20, tmp_sp, 0x01159094ull);
        if (f2 != -1) {
            t39_011587d0_min_y(m, x24, f2, p2);
            idx2 = f2;
        } else {
            uint32_t c2 = m_ld32(m, x28);
            if (c2 > 0x3fu) {
                c->sp = saved_sp;
                return;
            }
            t39_011587d0_append_vtx(m, x24, c2, p2, w20, w26);
            idx2 = (int32_t)c2;
        }
    } else {
        t39_011587d0_min_y(m, x24, idx2, p2);
    }

    // Relabel clusters for idx0, idx1, idx2
    t39_011587d0_relabel_cluster(m, x24, idx0, w26);
    t39_011587d0_relabel_cluster(m, x24, idx1, w26);
    t39_011587d0_relabel_cluster(m, x24, idx2, w26);

    c->sp = saved_sp;
}

// Helper for 0x0115cf80: check if any triangle in [x19+0xe8] contains BOTH (ax, az) and (bx, bz)
static int t39_0115cf80_tri_shares_edge(const uint8_t *m, uint32_t x19,
                                        float ax, float az, float bx, float bz) {
    int32_t n = (int32_t)m_ld32(m, x19 + 0xe4u);
    if (n < 1) return 0;
    uint32_t base = x19 + 0xe8u;
    for (uint32_t k = 0u; k < (uint32_t)n; k++) {
        uint32_t tri = (k < 0x40u) ? (base + k * 0x90u) : base;
        float v0x = m_ldf32(m, tri + 0x10u);
        float v1x = m_ldf32(m, tri + 0x1cu);
        float v2x = m_ldf32(m, tri + 0x28u);
        int has_a = 0;
        if (v0x == ax && m_ldf32(m, tri + 0x18u) == az) has_a = 1;
        if (v1x == ax && m_ldf32(m, tri + 0x24u) == az) has_a = 1;
        if (v2x == ax && m_ldf32(m, tri + 0x30u) == az) has_a = 1;
        int has_b = 0;
        if (v0x == bx && m_ldf32(m, tri + 0x18u) == bz) has_b = 1;
        if (v1x == bx && m_ldf32(m, tri + 0x24u) == bz) has_b = 1;
        if (v2x == bx && m_ldf32(m, tri + 0x30u) == bz) has_b = 1;
        if ((has_a & has_b) != 0) return 1;
    }
    return 0;
}

static void t39_0115cf80_emit_quad(Cpu *c, uint32_t x19, uint32_t sp32, uint64_t ret_lr) {
    uint8_t *m = c->mem;
    uint32_t g_va = m_ldp32(m, 0x042d1c88u);
    uint32_t w6   = m_ld32(m, g_va);
    m_st8(m, sp32 + 0u, 0u);
    m_st8(m, sp32 + 8u, 0u);
    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)(sp32 + 0x78u);
    c->x[2] = (uint64_t)(sp32 + 0x68u);
    c->x[3] = (uint64_t)(sp32 + 0x58u);
    c->x[4] = (uint64_t)(sp32 + 0x48u);
    c->x[5] = 0x44ull;
    c->x[6] = (uint64_t)w6;
    c->x[7] = 0ull;
    t39_call_hle(c, hle_game_01176b10, 0x01176b10ull, ret_lr);
}

// 14. 0x0115cf80 (1127 insns, HOT 1.00% self): FieldCol wall/edge builder
ACNH_HOT void hle_game_0115cf80(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[1];
    int32_t  w8  = (int32_t)m_ld32(m, x19 + 0xe4u);
    if (w8 == 0) return;

    float s0  = m_ldf32(m, x19 + 0x2cu);
    float s10 = m_ldf32(m, 0x039d6484u);
    float s11 = m_ldf32(m, 0x039d6400u);
    if (t39_in_band(s0, s11, s10)) return;
    if (m_ld8(m, x19 + 0x4cc8u) == 0u) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x130ull);
    c->sp = (uint64_t)sp32;

    // Phase 1: ingest triangles from [x19 + 0xe8] into vertex clusters via 0x011587d0
    if (w8 >= 1) {
        uint32_t base21 = x19 + 0xe8u;
        for (int64_t i = 0; i < (int64_t)w8; i++) {
            uint32_t tri = ((uint64_t)i < 0x40ull) ? (base21 + (uint32_t)i * 0x90u) : base21;
            float nx = m_ldf32(m, tri + 0x40u);
            float nz = m_ldf32(m, tri + 0x48u);
            if (!(t39_in_band(nx, s11, s10) && t39_in_band(nz, s11, s10)) &&
                m_ld8(m, tri + 0x68u) == 0u) {
                float sq  = ((nx * nx) + 0.0f) + (nz * nz);
                float len = t39_sqrtf_exact(c, sq, 0x0115d088ull);
                if (len > 0.0f) {
                    float inv = 1.0f / len;
                    nx = nx * inv;
                    nz = nz * inv;
                }
                t39_v_setf32_zero_hi(c, 0u, nx);
                t39_v_setf32_zero_hi(c, 1u, nz);
                t39_call_hle(c, hle_game_0101c510, 0x0101c510ull, 0x0115d050ull);
                uint32_t ang = (uint32_t)c->x[0];

                c->x[0] = (uint64_t)x19;
                c->x[1] = (uint64_t)ang;
                c->x[2] = (uint64_t)(tri + 0x10u);
                c->x[3] = (uint64_t)(tri + 0x1cu);
                c->x[4] = (uint64_t)(tri + 0x28u);
                t39_call_hle(c, hle_game_011587d0, 0x011587d0ull, 0x0115d068ull);
                w8 = (int32_t)m_ld32(m, x19 + 0xe4u);
            }
        }
    }

    // Phase 2: ingest extra items from [x19 + 0x24ec] via 0x01159740
    uint32_t n2 = m_ld32(m, x19 + 0x24e8u);
    if (n2 != 0u) {
        uint32_t base2 = x19 + 0x24ecu;
        for (uint32_t i = 0u; i < n2; i++) {
            uint32_t elem = (i < 0x20u) ? (base2 + i * 0xcu) : base2;
            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)elem;
            t39_call(c, 0x01159740ull, 0x0115d104ull);
            n2 = m_ld32(m, x19 + 0x24e8u);
        }
    }

    // Phase 3: pairwise wall generation across [x19 + 0x2674]
    uint32_t n_vtx = m_ld32(m, x19 + 0x2670u);
    if (n_vtx < 2u) {
        c->sp = saved_sp;
        return;
    }

    float    max_d  = m_ldf32(m, x19 + 0x2cu) * 1.5f;
    float    s12    = m_ldf32(m, 0x039d6400u);
    float    s15    = m_ldf32(m, 0x039d6488u);
    uint32_t base_v = x19 + 0x2674u;

    for (uint32_t i = 0u; i + 1u < n_vtx; i++) {
        uint32_t vA = (i < 0x40u) ? (base_v + i * 0x18u) : base_v;
        for (uint32_t j = i + 1u; j < n_vtx; j++) {
            uint32_t vB = (j < 0x40u) ? (base_v + j * 0x18u) : base_v;

            // Sub-check 3.1: angle check when both vA.b14 == 0 && vB.b14 == 0
            if (m_ld8(m, vA + 0x14u) == 0u && m_ld8(m, vB + 0x14u) == 0u) {
                float dx = m_ldf32(m, vB) - m_ldf32(m, vA);
                float dz = m_ldf32(m, vB + 8u) - m_ldf32(m, vA + 8u);
                float dy = 0.0f;
                if (!(t39_in_band(dx, s12, s10) && t39_in_band(dz, s12, s10))) {
                    float sq  = ((dx * dx) + 0.0f) + (dz * dz);
                    float len = t39_sqrtf_exact(c, sq, 0x0115d80cull);
                    if (len > 0.0f) {
                        float inv = 1.0f / len;
                        dx = dx * inv;
                        dy = inv * 0.0f;
                        dz = dz * inv;
                    } else {
                        dy = 0.0f;
                    }
                    t39_v_setf32_zero_hi(c, 0u, dx);
                    t39_v_setf32_zero_hi(c, 1u, dz);
                    t39_call_hle(c, hle_game_0101c510, 0x0101c510ull, 0x0115d824ull);
                    c->x[2] = (uint64_t)(uint32_t)c->x[0];
                    c->x[1] = (uint64_t)m_ld32(m, vA + 0x10u);
                    c->x[0] = (uint64_t)(sp32 + 0x78u);
                    t39_call_hle(c, hle_game_0101c640, 0x0101c640ull, 0x0115d834ull);
                    if (m_ld32(m, sp32 + 0x78u) >= 0x40b60b80u) {
                        n_vtx = m_ld32(m, x19 + 0x2670u);
                        continue;
                    }
                }
                if (!(t39_in_band(dx, s12, s10) && t39_in_band(dy, s12, s10) && t39_in_band(dz, s12, s10))) {
                    float sq2  = ((dx * dx) + (dy * dy)) + (dz * dz);
                    float len2 = t39_sqrtf_exact(c, sq2, 0x0115de10ull);
                    float ndx  = t39_fneg_s(dx);
                    float ndz  = t39_fneg_s(dz);
                    if (len2 > 0.0f) {
                        float inv2 = 1.0f / len2;
                        ndx = inv2 * ndx;
                        ndz = inv2 * ndz;
                    }
                    t39_v_setf32_zero_hi(c, 0u, ndx);
                    t39_v_setf32_zero_hi(c, 1u, ndz);
                    t39_call_hle(c, hle_game_0101c510, 0x0101c510ull, 0x0115d89cull);
                    c->x[2] = (uint64_t)(uint32_t)c->x[0];
                    c->x[1] = (uint64_t)m_ld32(m, vB + 0x10u);
                    c->x[0] = (uint64_t)(sp32 + 0x78u);
                    t39_call_hle(c, hle_game_0101c640, 0x0101c640ull, 0x0115d8acull);
                    if (m_ld32(m, sp32 + 0x78u) >= 0x40b60b80u) {
                        n_vtx = m_ld32(m, x19 + 0x2670u);
                        continue;
                    }
                }
            }

            // Sub-check 3.2: flag compatibility
            uint8_t a14 = m_ld8(m, vA + 0x14u);
            uint8_t b14 = m_ld8(m, vB + 0x14u);
            if (((a14 != 0u) ^ (b14 != 0u)) != 0u) {
                n_vtx = m_ld32(m, x19 + 0x2670u);
                continue;
            }
            uint8_t a15 = m_ld8(m, vA + 0x15u);
            uint8_t b15 = m_ld8(m, vB + 0x15u);
            if (a14 != 0u) {
                if (a15 != 0u || b15 != 0u) {
                    n_vtx = m_ld32(m, x19 + 0x2670u);
                    continue;
                }
            } else {
                if (a15 != 0u && b15 != 0u) {
                    n_vtx = m_ld32(m, x19 + 0x2670u);
                    continue;
                }
            }

            // Sub-check 3.3: 2D distance >= s15
            float abx  = m_ldf32(m, vA) - m_ldf32(m, vB);
            float abz  = m_ldf32(m, vA + 8u) - m_ldf32(m, vB + 8u);
            float dist = t39_sqrtf_exact(c, (abx * abx) + (abz * abz), 0x0115d7c8ull);
            if (dist < s15) {
                n_vtx = m_ld32(m, x19 + 0x2670u);
                continue;
            }

            // Sub-check 3.4: cluster / triangle edge occlusion test
            uint32_t clA = m_ld32(m, vA + 0x0cu);
            uint32_t clB = m_ld32(m, vB + 0x0cu);
            int blocked = 0;

            if (clA == clB) {
                c->x[0] = (uint64_t)(sp32 + 0x78u);
                c->x[1] = (uint64_t)m_ld32(m, vA + 0x10u);
                c->x[2] = (uint64_t)m_ld32(m, vB + 0x10u);
                t39_call_hle(c, hle_game_0101c640, 0x0101c640ull, 0x0115d26cull);
                if (m_ld32(m, sp32 + 0x78u) < 0x40b60b80u) {
                    blocked = 1;
                } else if (t39_0115cf80_tri_shares_edge(m, x19,
                               m_ldf32(m, vA), m_ldf32(m, vA + 8u),
                               m_ldf32(m, vB), m_ldf32(m, vB + 8u))) {
                    blocked = 1;
                } else if (!(dist > 0.0f) || !(dist < max_d)) {
                    blocked = 1;
                } else {
                    uint32_t nv_cur = m_ld32(m, x19 + 0x2670u);
                    for (uint32_t k = 0u; k < nv_cur; k++) {
                        if (k == i || k == j) continue;
                        uint32_t vC = (k < 0x40u) ? (base_v + k * 0x18u) : base_v;
                        if (t39_0115cf80_tri_shares_edge(m, x19,
                                m_ldf32(m, vA), m_ldf32(m, vA + 8u),
                                m_ldf32(m, vC), m_ldf32(m, vC + 8u))) {
                            float dx2 = m_ldf32(m, vB) - m_ldf32(m, vC);
                            float dz2 = m_ldf32(m, vB + 8u) - m_ldf32(m, vC + 8u);
                            float d2  = t39_sqrtf_exact(c, (dx2 * dx2) + (dz2 * dz2), 0x0115d56cull);
                            if (d2 >= s15 && dist > d2) { blocked = 1; break; }
                        }
                        if (t39_0115cf80_tri_shares_edge(m, x19,
                                m_ldf32(m, vB), m_ldf32(m, vB + 8u),
                                m_ldf32(m, vC), m_ldf32(m, vC + 8u))) {
                            float dx2 = m_ldf32(m, vA) - m_ldf32(m, vC);
                            float dz2 = m_ldf32(m, vA + 8u) - m_ldf32(m, vC + 8u);
                            float d2  = t39_sqrtf_exact(c, (dx2 * dx2) + (dz2 * dz2), 0x0115d6ecull);
                            if (d2 >= s15 && dist > d2) { blocked = 1; break; }
                        }
                        nv_cur = m_ld32(m, x19 + 0x2670u);
                    }
                }
            } else {
                if (m_ld8(m, vA + 0x14u) != 0u && m_ld8(m, vB + 0x14u) != 0u) {
                    if (!(dist > 0.0f && dist < 15.0f)) {
                        blocked = 1;
                    }
                } else {
                    if (t39_0115cf80_tri_shares_edge(m, x19,
                            m_ldf32(m, vA), m_ldf32(m, vA + 8u),
                            m_ldf32(m, vB), m_ldf32(m, vB + 8u))) {
                        blocked = 1;
                    } else if (!(dist > 0.0f) || !(dist < max_d)) {
                        blocked = 1;
                    } else {
                        uint32_t nv_cur = m_ld32(m, x19 + 0x2670u);
                        for (uint32_t k = 0u; k < nv_cur; k++) {
                            if (k == i || k == j) continue;
                            uint32_t vC = (k < 0x40u) ? (base_v + k * 0x18u) : base_v;
                            int relA = t39_0115cf80_tri_shares_edge(m, x19,
                                           m_ldf32(m, vA), m_ldf32(m, vA + 8u),
                                           m_ldf32(m, vC), m_ldf32(m, vC + 8u));
                            if (relA || m_ld32(m, vA + 0x0cu) == m_ld32(m, vC + 0x0cu)) {
                                float dx2 = m_ldf32(m, vB) - m_ldf32(m, vC);
                                float dz2 = m_ldf32(m, vB + 8u) - m_ldf32(m, vC + 8u);
                                float d2  = t39_sqrtf_exact(c, (dx2 * dx2) + (dz2 * dz2), 0x0115dbb0ull);
                                if (d2 >= s15 && dist > d2) { blocked = 1; break; }
                            }
                            int relB = t39_0115cf80_tri_shares_edge(m, x19,
                                           m_ldf32(m, vB), m_ldf32(m, vB + 8u),
                                           m_ldf32(m, vC), m_ldf32(m, vC + 8u));
                            if (relB || m_ld32(m, vB + 0x0cu) == m_ld32(m, vC + 0x0cu)) {
                                float dx2 = m_ldf32(m, vA) - m_ldf32(m, vC);
                                float dz2 = m_ldf32(m, vA + 8u) - m_ldf32(m, vC + 8u);
                                float d2  = t39_sqrtf_exact(c, (dx2 * dx2) + (dz2 * dz2), 0x0115dd38ull);
                                if (d2 >= s15 && dist > d2) { blocked = 1; break; }
                            }
                            nv_cur = m_ld32(m, x19 + 0x2670u);
                        }
                    }
                }
            }

            if (blocked) {
                n_vtx = m_ld32(m, x19 + 0x2670u);
                continue;
            }

            // Emit wall quad(s) at 0x0115dd5c
            float cx = m_ldf32(m, x19 + 8u);
            float cz = m_ldf32(m, x19 + 0x10u);
            float ax = m_ldf32(m, vA), az = m_ldf32(m, vA + 8u);
            float bx = m_ldf32(m, vB), bz = m_ldf32(m, vB + 8u);
            float cross = ((ax - cx) * (bz - cz)) - ((az - cz) * (bx - cx));
            // fcmp s0, #0.0; csel x8(Q), x21(vA), x28(vB), lt; csel x10(P), x28(vB), x21(vA), lt
            uint32_t q_va = (cross < 0.0f) ? vA : vB;
            uint32_t p_va = (cross < 0.0f) ? vB : vA;

            uint32_t px_u = m_ld32(m, p_va), py_u = m_ld32(m, p_va + 4u), pz_u = m_ld32(m, p_va + 8u);
            uint32_t qx_u = m_ld32(m, q_va), qy_u = m_ld32(m, q_va + 4u), qz_u = m_ld32(m, q_va + 8u);
            float    px   = t39_u32_to_f32(px_u), pz = t39_u32_to_f32(pz_u);
            float    qx   = t39_u32_to_f32(qx_u), qz = t39_u32_to_f32(qz_u);
            float    s14  = qx - px;
            float    s9   = qz - pz;
            float    el   = t39_sqrtf_exact(c, (s9 * s9) + (s14 * s14), 0x0115de40ull);
            if (t39_in_band(el, s12, s10)) {
                n_vtx = m_ld32(m, x19 + 0x2670u);
                continue;
            }

            if (t39_in_band(s14, s12, s10) || t39_in_band(s9, s12, s10) ||
                m_ld8(m, vA + 0x14u) != 0u || m_ld8(m, vB + 0x14u) != 0u) {
                // Single quad
                float py20 = t39_u32_to_f32(py_u) + 20.0f;
                float qy20 = t39_u32_to_f32(qy_u) + 20.0f;
                m_st32(m,  sp32 + 0x78u, px_u);
                m_st32(m,  sp32 + 0x7cu, py_u);
                m_st32(m,  sp32 + 0x80u, pz_u);
                m_st32(m,  sp32 + 0x68u, qx_u);
                m_st32(m,  sp32 + 0x6cu, qy_u);
                m_st32(m,  sp32 + 0x70u, qz_u);
                m_st32(m,  sp32 + 0x58u, qx_u);
                m_stf32(m, sp32 + 0x5cu, qy20);
                m_st32(m,  sp32 + 0x60u, qz_u);
                m_st32(m,  sp32 + 0x48u, px_u);
                m_stf32(m, sp32 + 0x4cu, py20);
                m_st32(m,  sp32 + 0x50u, pz_u);
                t39_0115cf80_emit_quad(c, x19, sp32, 0x0115df00ull);
            } else {
                // Two L-shaped quads
                float x_mid = s14 + px;
                float det   = ((pz - pz) * s14) - (s9 * (x_mid - px));
                if (det > 0.0f) {
                    float z_mid = s9 + pz;
                    float py20  = t39_u32_to_f32(py_u) + 20.0f;
                    m_st32(m,  sp32 + 0x78u, px_u);
                    m_st32(m,  sp32 + 0x7cu, py_u);
                    m_st32(m,  sp32 + 0x80u, pz_u);
                    m_st32(m,  sp32 + 0x68u, px_u);
                    m_st32(m,  sp32 + 0x6cu, py_u);
                    m_stf32(m, sp32 + 0x70u, z_mid);
                    m_st32(m,  sp32 + 0x58u, px_u);
                    m_stf32(m, sp32 + 0x5cu, py20);
                    m_stf32(m, sp32 + 0x60u, z_mid);
                    m_st32(m,  sp32 + 0x48u, px_u);
                    m_stf32(m, sp32 + 0x4cu, py20);
                    m_st32(m,  sp32 + 0x50u, pz_u);
                    t39_0115cf80_emit_quad(c, x19, sp32, 0x0115dfb8ull);

                    float qy20 = t39_u32_to_f32(qy_u) + 20.0f;
                    m_st32(m,  sp32 + 0x78u, px_u);
                    m_st32(m,  sp32 + 0x7cu, py_u);
                    m_stf32(m, sp32 + 0x80u, z_mid);
                    m_st32(m,  sp32 + 0x68u, qx_u);
                    m_st32(m,  sp32 + 0x6cu, qy_u);
                    m_st32(m,  sp32 + 0x70u, qz_u);
                    m_st32(m,  sp32 + 0x58u, qx_u);
                    m_stf32(m, sp32 + 0x5cu, qy20);
                    m_st32(m,  sp32 + 0x60u, qz_u);
                    m_st32(m,  sp32 + 0x48u, px_u);
                    m_stf32(m, sp32 + 0x4cu, py20);
                    m_stf32(m, sp32 + 0x50u, z_mid);
                    t39_0115cf80_emit_quad(c, x19, sp32, 0x0115e0bcull);
                } else {
                    float py20 = t39_u32_to_f32(py_u) + 20.0f;
                    m_st32(m,  sp32 + 0x78u, px_u);
                    m_st32(m,  sp32 + 0x7cu, py_u);
                    m_st32(m,  sp32 + 0x80u, pz_u);
                    m_stf32(m, sp32 + 0x68u, x_mid);
                    m_st32(m,  sp32 + 0x6cu, py_u);
                    m_st32(m,  sp32 + 0x70u, pz_u);
                    m_stf32(m, sp32 + 0x58u, x_mid);
                    m_stf32(m, sp32 + 0x5cu, py20);
                    m_st32(m,  sp32 + 0x60u, pz_u);
                    m_st32(m,  sp32 + 0x48u, px_u);
                    m_stf32(m, sp32 + 0x4cu, py20);
                    m_st32(m,  sp32 + 0x50u, pz_u);
                    t39_0115cf80_emit_quad(c, x19, sp32, 0x0115e058ull);

                    float qy20 = t39_u32_to_f32(qy_u) + 20.0f;
                    m_stf32(m, sp32 + 0x78u, x_mid);
                    m_st32(m,  sp32 + 0x7cu, py_u);
                    m_st32(m,  sp32 + 0x80u, pz_u);
                    m_st32(m,  sp32 + 0x68u, qx_u);
                    m_st32(m,  sp32 + 0x6cu, qy_u);
                    m_st32(m,  sp32 + 0x70u, qz_u);
                    m_st32(m,  sp32 + 0x58u, qx_u);
                    m_stf32(m, sp32 + 0x5cu, qy20);
                    m_st32(m,  sp32 + 0x60u, qz_u);
                    m_stf32(m, sp32 + 0x48u, x_mid);
                    m_stf32(m, sp32 + 0x4cu, py20);
                    m_st32(m,  sp32 + 0x50u, pz_u);
                    t39_0115cf80_emit_quad(c, x19, sp32, 0x0115e0bcull);
                }
            }

            n_vtx = m_ld32(m, x19 + 0x2670u);
        }
    }

    c->sp = saved_sp;
}


// 15. 0x010192e0 (135 insns, COLD 0.79% pc): Cylinder-cylinder intersection test
ACNH_HOT void hle_game_010192e0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x21 = (uint32_t)c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];

    float y0 = m_ldf32(m, x20 + 0xcu);
    float h0 = m_ldf32(m, x20 + 0x18u);
    float y1 = m_ldf32(m, x21 + 0xcu);
    if ((y0 + h0) < y1) {
        c->x[0] = 0ull;
        return;
    }
    float h1 = m_ldf32(m, x21 + 0x18u);
    if (y0 > (y1 + h1)) {
        c->x[0] = 0ull;
        return;
    }

    float dx = m_ldf32(m, x20 + 8u) - m_ldf32(m, x21 + 8u);
    float dz = m_ldf32(m, x20 + 0x10u) - m_ldf32(m, x21 + 0x10u);
    float s8 = t39_sqrtf_exact(c, (dx * dx) + (dz * dz), 0x01019360ull);
    float rsum = m_ldf32(m, x20 + 0x14u) + m_ldf32(m, x21 + 0x14u);
    if (s8 > rsum) {
        c->x[0] = 0ull;
        return;
    }

    float s10 = m_ldf32(m, x21 + 8u) - m_ldf32(m, x20 + 8u);
    float s9  = m_ldf32(m, x21 + 0x10u) - m_ldf32(m, x20 + 0x10u);
    float sq2 = ((s10 * s10) + 0.0f) + (s9 * s9);
    float d2  = t39_sqrtf_exact(c, sq2, 0x01019404ull);
    uint32_t w8;
    if (d2 > 0.0f) {
        float inv = 1.0f / d2;
        float s1  = inv * 0.0f;
        s10 = s10 * inv;
        s9  = s9 * inv;
        w8  = (s1 == 0.0f) ? 1u : 0u;
    } else {
        w8 = 1u;
    }

    int use_center = 0;
    if (s10 == 0.0f && w8 != 0u && s9 == 0.0f) {
        use_center = 1;
    } else if (t39_in_band(s8, m_ldf32(m, 0x039d6400u), m_ldf32(m, 0x039d6484u))) {
        use_center = 1;
    }

    if (use_center) {
        if (x19 != 0u) {
            uint32_t cx_u = m_ld32(m, x20 + 8u);
            uint32_t cy_u = m_ld32(m, x20 + 0xcu);
            uint32_t cz_u = m_ld32(m, x20 + 0x10u);
            m_st32(m, x19,      cx_u);
            m_st32(m, x19 + 4u, cy_u);
            m_st32(m, x19 + 8u, cz_u);
            float mid_y = (m_ldf32(m, x20 + 0x18u) * 0.5f) + t39_u32_to_f32(cy_u);
            m_stf32(m, x19 + 4u, mid_y);
        }
        c->x[0] = 1ull;
        return;
    }

    if (x19 != 0u) {
        float s6 = m_ldf32(m, x20 + 0x18u);
        float s7 = m_ldf32(m, x21 + 0x18u);
        float s2 = m_ldf32(m, x20 + 8u);
        float s3 = m_ldf32(m, x20 + 0xcu);
        s6 = s3 + s6;
        float s4 = m_ldf32(m, x21 + 8u);
        float s5 = m_ldf32(m, x21 + 0xcu);
        s7 = s5 + s7;
        float s0 = m_ldf32(m, x21 + 0x10u);
        float s1 = m_ldf32(m, x21 + 0x14u);
        s1 = s1 / s8;
        s2 = s2 - s4;
        s3 = (s3 < s5) ? s5 : s3;
        s5 = (s6 > s7) ? s7 : s6;
        s6 = m_ldf32(m, x20 + 0x10u);
        s3 = (s3 + s5) * 0.5f;
        s6 = s6 - s0;
        s1 = t39_fmin_s(s1, 1.0f);
        s5 = s3 - s3;
        s2 = s4 + (s1 * s2);
        s0 = s0 + (s1 * s6);
        s1 = s3 + (s1 * s5);
        m_stf32(m, x19 + 8u, s0);
        m_stf32(m, x19,      s2);
        m_stf32(m, x19 + 4u, s1);
    }
    c->x[0] = 1ull;
}

// 16. 0x01197130 (133 insns, HOT 0.62% self): FieldCol actor push-out solver
ACNH_HOT void hle_game_01197130(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint64_t x2  = c->x[2];
    uint32_t x19 = (uint32_t)c->x[3];

    if (x20 == 0u) {
        c->x[0] = 0ull;
        return;
    }
    if ((m_ld32(m, x21 + 0x64u) & m_ld32(m, x20 + 0x68u)) == 0u) {
        c->x[0] = 0ull;
        return;
    }

    c->x[0] = (uint64_t)(x21 + 0xd8u);
    c->x[1] = (uint64_t)(x20 + 0xd8u);
    c->x[2] = x2;
    t39_call_hle(c, hle_game_010192e0, 0x010192e0ull, 0x0119717cull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = 0ull;
        return;
    }

    float s12 = m_ldf32(m, x20 + 0xe0u) - m_ldf32(m, x21 + 0xe0u);
    float s13 = m_ldf32(m, x20 + 0xe8u) - m_ldf32(m, x21 + 0xe8u);
    float s11 = 0.0f;
    float s10 = ((s12 * s12) + s11) + (s13 * s13);
    float s9  = sqrtf(s10);
    float s8  = s9;
    if (__builtin_expect(s9 != s9, 0)) {
        t39_v_setf32_zero_hi(c, 0u, s10);
        t39_call(c, 0x0320e570ull, 0x011972dcull);
        s8 = t39_v_get_f32(c, 0u);
    }
    float s14 = m_ldf32(m, x21 + 0xecu);
    float s15 = m_ldf32(m, x20 + 0xecu);
    if (__builtin_expect(s9 != s9, 0)) {
        t39_v_setf32_zero_hi(c, 0u, s10);
        t39_call(c, 0x0320e570ull, 0x011972f8ull);
        s9 = t39_v_get_f32(c, 0u);
    }

    uint32_t w8;
    if (s9 > 0.0f) {
        float inv = 1.0f / s9;
        float s1  = inv * s11;
        s12 = s12 * inv;
        s13 = s13 * inv;
        w8  = (s1 == 0.0f) ? 1u : 0u;
    } else {
        w8 = 1u;
    }
    float rsum = s14 + s15;

    int degenerate = 0;
    if (s12 == 0.0f && w8 != 0u && s13 == 0.0f) {
        degenerate = 1;
    } else if (t39_in_band(s8, m_ldf32(m, 0x039d6400u), m_ldf32(m, 0x039d6484u))) {
        degenerate = 1;
    }

    if (!degenerate) {
        float d  = rsum - s8;
        float ox = m_ldf32(m, x19);
        float oz = m_ldf32(m, x19 + 8u);
        m_stf32(m, x19,      (d * s12) + ox);
        m_stf32(m, x19 + 8u, (d * s13) + oz);
        c->x[0] = 1ull;
        return;
    }

    float ang = (float)m_ld32(m, x20 + 0x54u) * m_ldf32(m, 0x039d63ccu);
    t39_v_setf32_zero_hi(c, 0u, ang);
    t39_call(c, 0x0320e580ull, 0x01197244ull);
    float s9_t = t39_v_get_f32(c, 0u);

    t39_v_setf32_zero_hi(c, 0u, ang);
    t39_call(c, 0x0320e590ull, 0x01197250ull);
    float s0_t = t39_v_get_f32(c, 0u);

    float f1 = s9_t * s11;
    float f3 = f1 * s11;
    float f4 = f3 + 1.0f;
    float f2 = s0_t * s11;
    float f7 = f1 * rsum;
    float f0 = s0_t * rsum;
    float f5 = s9_t + s11;
    f3 = f2 + f3;
    f2 = f2 * s11;
    f4 = f4 * s11;
    f5 = f5 * rsum;
    f1 = f2 - f1;
    f2 = f2 + f4;
    f3 = f3 - f5;
    float ox = m_ldf32(m, x19);
    float oy = m_ldf32(m, x19 + 4u);
    f0 = f1 - f0;
    float oz = m_ldf32(m, x19 + 8u);
    f3 = ox + f3;
    f2 = f2 - f7;
    f2 = oy + f2;
    m_stf32(m, x19,      f3);
    m_stf32(m, x19 + 4u, f2);
    f0 = f0 + oz;
    m_stf32(m, x19 + 8u, f0);
    c->x[0] = 1ull;
}

// 17. 0x0115eb10 (1 insn, COLD 0.47% self): Empty ret stub
ACNH_HOT void hle_game_0115eb10(Cpu *c) {
    (void)c;
}

// Helpers for 0x0115e200 quicksort (Wave L W2.4: precomputed dots[64] + idx[64] + cycle permutation)
ACNH_ALWAYS_INLINE uint32_t t39_0115e200_elem(uint32_t x24, int32_t idx) {
    uint32_t base = x24 + 0xe8u;
    if ((uint32_t)idx < 0x40u) {
        return (uint32_t)((int64_t)base + (int64_t)idx * 0x90LL);
    }
    return base;
}

static float t39_0115e200_dot(Cpu *c, uint32_t elem, uint32_t x20, uint64_t sqrt_lr) {
    const uint8_t *m = c->mem;
    float nx  = m_ldf32(m, elem + 0x40u);
    float nz  = m_ldf32(m, elem + 0x48u);
    float len = t39_sqrtf_exact(c, (nx * nx) + (nz * nz), sqrt_lr);
    float inv = 1.0f / len;
    float vx  = m_ldf32(m, x20);
    float vz  = m_ldf32(m, x20 + 4u);
    return ((nx * inv) * vx) + ((nz * inv) * vz);
}

// Exact POD payload copied by 0x0101ae40 + fields + 0x0152b400 (leaves vtables & padding untouched!)
typedef struct {
    uint8_t s10[0x24]; // +0x10..+0x33 (Triangle vertices v0,v1,v2; skips vtable at +0x08)
    uint8_t s40[0x29]; // +0x40..+0x68 (Plane nx,ny,nz,d + 0x50..0x68; skips vtable at +0x38)
    uint8_t s78[0x0c]; // +0x78..+0x83 (UnitPos gx,gz + u32 at +0x80; skips vtable at +0x70)
    uint8_t s88[0x08]; // +0x88..+0x8f (u64 at +0x88)
} T39QsortElemBuf;

ACNH_ALWAYS_INLINE void t39_qsort_save(const uint8_t *m, uint32_t src, T39QsortElemBuf *buf) {
    memcpy(buf->s10, m + src + 0x10u, 0x24u);
    memcpy(buf->s40, m + src + 0x40u, 0x29u);
    memcpy(buf->s78, m + src + 0x78u, 0x0cu);
    memcpy(buf->s88, m + src + 0x88u, 0x08u);
}

ACNH_ALWAYS_INLINE void t39_qsort_restore(uint8_t *m, uint32_t dst, const T39QsortElemBuf *buf) {
    memcpy(m + dst + 0x10u, buf->s10, 0x24u);
    memcpy(m + dst + 0x40u, buf->s40, 0x29u);
    memcpy(m + dst + 0x78u, buf->s78, 0x0cu);
    memcpy(m + dst + 0x88u, buf->s88, 0x08u);
}

ACNH_ALWAYS_INLINE void t39_qsort_copy(uint8_t *m, uint32_t dst, uint32_t src) {
    memcpy(m + dst + 0x10u, m + src + 0x10u, 0x24u);
    memcpy(m + dst + 0x40u, m + src + 0x40u, 0x29u);
    memcpy(m + dst + 0x78u, m + src + 0x78u, 0x0cu);
    memcpy(m + dst + 0x88u, m + src + 0x88u, 0x08u);
}

// Exact same Hoare quicksort partition & recursion order as ARM64 0x0115e200 on uint8_t idx[64]
static void t39_0115e200_sort_idx(const float *dots, uint8_t *idx, int32_t lo, int32_t hi) {
    int32_t mid = (lo + hi) >> 1;
    float   piv = dots[idx[mid]];
    int32_t w21 = lo;
    int32_t w23 = hi;

    for (;;) {
        while (dots[idx[w21]] > piv) {
            w21++;
        }
        while (dots[idx[w23]] < piv) {
            w23--;
        }
        if (w21 >= w23) {
            break;
        }
        uint8_t tmp = idx[w21];
        idx[w21]    = idx[w23];
        idx[w23]    = tmp;
        w21++;
        w23--;
    }

    if (w21 - 1 > lo) {
        t39_0115e200_sort_idx(dots, idx, lo, w21 - 1);
    }
    if (w23 + 1 < hi) {
        t39_0115e200_sort_idx(dots, idx, w23 + 1, hi);
    }
}

// 18. 0x0115e200 (275 insns, HOT): FieldCol triangle normal-dot quicksort
//     Wave L W2.4: Precomputes dots[lo..hi] ONCE (10x fewer sqrtf+fdiv), sorts idx[64] in
//     bit-exact Hoare partition order, and applies permutation cycles in-place (0 guest calls!).
ACNH_HOT void hle_game_0115e200(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t x24     = (uint32_t)c->x[1];
    uint32_t x20     = (uint32_t)c->x[2];
    int32_t  orig_lo = (int32_t)c->x[3];
    int32_t  orig_hi = (int32_t)c->x[4];

    if (__builtin_expect(orig_lo >= 0 && orig_hi >= orig_lo && orig_hi < 64, 1)) {
        if (orig_lo == orig_hi) {
            return;
        }
        float    dots[64];
        uint8_t  idx[64];
        float    vx = m_ldf32(m, x20);
        float    vz = m_ldf32(m, x20 + 4u);
        uint32_t base = x24 + 0xe8u;

        for (int32_t i = orig_lo; i <= orig_hi; ++i) {
            uint32_t elem = base + (uint32_t)i * 0x90u;
            float nx  = m_ldf32(m, elem + 0x40u);
            float nz  = m_ldf32(m, elem + 0x48u);
            float len = t39_sqrtf_exact(c, (nx * nx) + (nz * nz), 0x0115e288ull);
            float inv = 1.0f / len;
            dots[i]   = ((nx * inv) * vx) + ((nz * inv) * vz);
            idx[i]    = (uint8_t)i;
        }

        t39_0115e200_sort_idx(dots, idx, orig_lo, orig_hi);

        // Apply permutation in-place via cycles (0 guest calls, minimal writes)
        uint8_t done[64];
        memset(done + orig_lo, 0, (size_t)(orig_hi - orig_lo + 1));
        T39QsortElemBuf saved;

        for (int32_t i = orig_lo; i <= orig_hi; ++i) {
            if (done[i] || idx[i] == (uint8_t)i) {
                done[i] = 1u;
                continue;
            }
            t39_qsort_save(m, base + (uint32_t)i * 0x90u, &saved);
            int32_t cur = i;
            for (;;) {
                done[cur] = 1u;
                int32_t src = (int32_t)idx[cur];
                if (src == i) {
                    t39_qsort_restore(m, base + (uint32_t)cur * 0x90u, &saved);
                    break;
                }
                t39_qsort_copy(m, base + (uint32_t)cur * 0x90u, base + (uint32_t)src * 0x90u);
                cur = src;
            }
        }
        return;
    }

    // Out-of-bounds safety fallback (never reached for capacity-64 FieldCol arrays)
    uint64_t orig_x0  = c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x160ull);
    c->sp = (uint64_t)sp32;

    int32_t sum = (int32_t)((uint32_t)orig_hi + (uint32_t)orig_lo);
    int32_t mid = (sum < 0 ? (int32_t)((uint32_t)sum + 1u) : sum) >> 1;
    uint32_t piv_e = t39_0115e200_elem(x24, mid);
    float piv = t39_0115e200_dot(c, piv_e, x20, 0x0115e288ull);

    int32_t w21 = orig_lo;
    int32_t w23 = orig_hi;
    T39QsortElemBuf tmp_buf;

    for (;;) {
        while (t39_0115e200_dot(c, t39_0115e200_elem(x24, w21), x20, 0x0115e48cull) > piv) {
            w21 = (int32_t)((uint32_t)w21 + 1u);
        }
        while (t39_0115e200_dot(c, t39_0115e200_elem(x24, w23), x20, 0x0115e550ull) < piv) {
            w23 = (int32_t)((uint32_t)w23 - 1u);
        }
        if (w21 >= w23) {
            break;
        }
        uint32_t eL = t39_0115e200_elem(x24, w21);
        uint32_t eR = t39_0115e200_elem(x24, w23);
        t39_qsort_save(m, eL, &tmp_buf);
        t39_qsort_copy(m, eL, eR);
        t39_qsort_restore(m, eR, &tmp_buf);
        w21 = (int32_t)((uint32_t)w21 + 1u);
        w23 = (int32_t)((uint32_t)w23 - 1u);
    }

    int32_t left_hi = (int32_t)((uint32_t)w21 - 1u);
    if (left_hi > orig_lo) {
        uint64_t saved_lr = c->x[30];
        c->x[0]  = orig_x0;
        c->x[1]  = (uint64_t)x24;
        c->x[2]  = (uint64_t)x20;
        c->x[3]  = (uint64_t)(uint32_t)orig_lo;
        c->x[4]  = (uint64_t)(uint32_t)left_hi;
        c->x[30] = 0x0115e604ull;
        hle_game_0115e200(c);
        c->x[30] = saved_lr;
    }
    int32_t right_lo = (int32_t)((uint32_t)w23 + 1u);
    if (right_lo < orig_hi) {
        uint64_t saved_lr = c->x[30];
        c->x[0]  = orig_x0;
        c->x[1]  = (uint64_t)x24;
        c->x[2]  = (uint64_t)x20;
        c->x[3]  = (uint64_t)(uint32_t)right_lo;
        c->x[4]  = (uint64_t)(uint32_t)orig_hi;
        c->x[30] = 0x0115e624ull;
        hle_game_0115e200(c);
        c->x[30] = saved_lr;
    }

    c->sp = saved_sp;
}

// 19. 0x0118ba40 (14 insns, COLD): FieldMgr active flag query
ACNH_HOT void hle_game_0118ba40(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t slot = m_ldp32(m, 0x042d0de8u);
    uint64_t mgr  = m_ld64(m, slot);
    if (mgr == 0ull || m_ld64(m, (uint32_t)mgr + 0xa0u) == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    c->x[0] = (m_ld8(m, (uint32_t)mgr + 0xf10u) != 0u) ? 1ull : 0ull;
}

// 20. 0x01747fc0 (88 insns, HOT 0.40% self, 0-call leaf): Field light/cluster cell inserter
ACNH_HOT void hle_game_01747fc0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t x1 = (uint32_t)c->x[1];
    uint32_t w2 = (uint32_t)c->x[2];

    uint32_t p0  = m_ldp32(m, 0x042d0780u);
    uint32_t p1  = m_ldp32(m, p0);
    uint32_t p2  = m_ldp32(m, p1 + 0x88u);
    uint32_t w9  = m_ld32(m, p2 + 0x7a129cu);
    uint32_t w8  = m_ld32(m, p2 + 0x7a12a4u);
    uint32_t w10 = m_ld32(m, x1);
    uint32_t w11 = m_ld32(m, x1 + 4u);
    uint32_t w12 = m_ld32(m, x1 + 8u);
    w8 = w8 * w11 + w12;
    w8 = w8 * w9 + w10;

    int64_t  idx  = (int64_t)(int32_t)w8;
    uint32_t arr0 = m_ldp32(m, x0 + 0x290u);
    uint32_t cell = (uint32_t)((int64_t)arr0 + (idx << 5));
    int32_t  cnt  = (int32_t)m_ld32(m, cell);

    if (cnt <= 6) {
        m_st32(m, cell, (uint32_t)(cnt + 1));
        uint32_t arr0b = m_ldp32(m, x0 + 0x290u);
        uint32_t dst   = (uint32_t)((int64_t)arr0b + (idx << 5) + ((int64_t)cnt << 2));
        m_st32(m, dst + 4u, w2);
        return;
    }

    uint32_t arr2b0   = m_ldp32(m, x0 + 0x2b0u);
    float    best_val = m_ldf32(m, (uint32_t)((int64_t)arr2b0 + ((int64_t)(int32_t)w2 << 4)) + 0xcu);
    int32_t  best_idx = -1;
    for (int32_t i = 0; i < 7; i++) {
        int32_t slot_id = (int32_t)m_ld32(m, cell + 4u + (uint32_t)i * 4u);
        float   v       = m_ldf32(m, (uint32_t)((int64_t)arr2b0 + ((int64_t)slot_id << 4)) + 0xcu);
        if (best_val > v) {
            best_val = v;
            best_idx = i;
        }
    }

    int64_t evicted;
    if (best_idx >= 1) {
        uint32_t slot_va = cell + 4u + (uint32_t)best_idx * 4u;
        evicted = (int64_t)(int32_t)m_ld32(m, slot_va);
        m_st32(m, slot_va, w2);
    } else {
        evicted = (int64_t)(int32_t)w2;
    }

    uint32_t arr298 = m_ldp32(m, x0 + 0x298u);
    uint32_t w9_val = m_ld32(m, (uint32_t)((int64_t)arr298 + ((int64_t)(int32_t)w2 << 4)) + 0xcu);
    uint32_t dst_va = (uint32_t)((int64_t)arr298 + (evicted << 4));
    m_st64(m, dst_va, 0ull);
    m_st32(m, dst_va + 8u, 0u);
    m_st32(m, dst_va + 0xcu, w9_val);
}

// 21. 0x0152e910 (17 insns): Field tree slot update -> 0x0152d260
ACNH_HOT void hle_game_0152e910(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t vfn = m_ld64(m, m_ldp32(m, x19 + 0x190u) + 8u);
    c->x[0] = (uint64_t)(x19 + 0x190u);
    t39_call(c, vfn, 0x0152e930ull);

    uint32_t idx  = (uint32_t)c->x[0];
    uint32_t base = x19 + 0x130u;
    uint32_t p1   = (idx < 2u) ? (base + idx * 0x30u) : base;
    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)p1;
    t39_tailcall_hle(c, hle_game_0152d260, 0x0152d260ull);
}

// 22. 0x0152e960 (16 insns): Field tree slot state refresh
ACNH_HOT void hle_game_0152e960(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t vt  = m_ldp32(m, x19 + 0x190u);
    uint8_t  flg = m_ld8(m, x19 + 0x1a4u);
    uint64_t vfn = m_ld64(m, vt + (flg ? 8u : 0u));
    c->x[0] = (uint64_t)(x19 + 0x190u);
    t39_call(c, vfn, 0x0152e990ull);
    m_st32(m, x19 + 0x198u, (uint32_t)c->x[0]);
}

// 23. 0x014db950 (32 insns, HOT 1.04% worker): 8-slot tree/field update loop
ACNH_HOT void hle_game_014db950(Cpu *c) {
    static const uint64_t k_lr[8] = {
        0x014db96cull, 0x014db978ull, 0x014db984ull, 0x014db990ull,
        0x014db99cull, 0x014db9a8ull, 0x014db9b4ull, 0x014db9c0ull,
    };
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    for (uint32_t i = 0u; i < 8u; i++) {
        uint64_t p = m_ld64(m, x19 + 0x60u + i * 8u);
        if (p != 0ull) {
            c->x[0] = p;
            t39_call_hle(c, hle_game_0152e910, 0x0152e910ull, k_lr[i]);
        }
    }
    c->x[0] = 1ull;
}

// 24. 0x014db9d0 (33 insns): 8-slot tree/field refresh loop
ACNH_HOT void hle_game_014db9d0(Cpu *c) {
    static const uint64_t k_lr[7] = {
        0x014db9ecull, 0x014db9f8ull, 0x014dba04ull, 0x014dba10ull,
        0x014dba1cull, 0x014dba28ull, 0x014dba34ull,
    };
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    for (uint32_t i = 0u; i < 7u; i++) {
        uint64_t p = m_ld64(m, x19 + 0x60u + i * 8u);
        if (p != 0ull) {
            c->x[0] = p;
            t39_call_hle(c, hle_game_0152e960, 0x0152e960ull, k_lr[i]);
        }
    }
    uint64_t p7 = m_ld64(m, x19 + 0x98u);
    if (p7 != 0ull) {
        c->x[0] = p7;
        t39_tailcall_hle(c, hle_game_0152e960, 0x0152e960ull);
    }
}

// 25. 0x01b12d20 (2 insns, COLD): Thunk x0 += 8 -> 0x01b26270
ACNH_HOT void hle_game_01b12d20(Cpu *c) {
    c->x[0] += 8ull;
    t39_tailcall_hle(c, hle_game_01b26270, 0x01b26270ull);
}

// 26. 0x01b26270 (12 insns, COLD): Reset handles + call 0x02f06750 + tailcall 0x01b2b070
ACNH_HOT void hle_game_01b26270(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    // mov w8, #-1 zero-extends to 0x00000000ffffffff in x8; stp x8, x8, [x19, #0x48]
    m_st64(m, x19 + 0x48u, 0xffffffffull);
    m_st64(m, x19 + 0x50u, 0xffffffffull);
    c->x[0] = (uint64_t)(x19 + 0x40u);
    t39_call_hle(c, hle_game_02f06750, 0x02f06750ull, 0x01b26290ull);
    c->x[0] = m_ld64(m, x19);
    t39_tailcall(c, 0x01b2b070ull);
}

// ============================================================================
// SECTION B: Human/Npc P2 State & vfn_250 + Day-1 Npc Handlers (11 PCs)
// ============================================================================

// Shared helper for RTTI guard *(0x042e8d38) / *(0x042e8d40) / *(0x042d1620)+0x10
static void t39_ensure_rtti_042e8d38(Cpu *c, uint64_t acq_lr, uint64_t rel_lr) {
    uint8_t *m   = c->mem;
    uint32_t gva = m_ldp32(m, 0x042e8d38u);
    if (__builtin_expect((t39_ldarb(m, gva) & 1u) == 0u, 0)) {
        c->x[0] = (uint64_t)gva;
        t39_call(c, 0x0320e3e0ull, acq_lr);
        if ((uint32_t)c->x[0] != 0u) {
            uint64_t vt = m_ld64(m, 0x042d1620u) + 0x10ull;
            m_st64(m, m_ldp32(m, 0x042e8d40u), vt);
            c->x[0] = m_ld64(m, 0x042e8d38u);
            t39_call(c, 0x0320e3f0ull, rel_lr);
        }
    }
}

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
// Wave M V3+G2: 32-entry 2-way (16 sets x 2 ways) per-core Fade-Equip memoization
// (ZERO locks, ZERO __thread, ZERO 64-bit atomics; 30-frame refresh TTL; 0-ULP exact!)
typedef struct {
    uint32_t actor_va;
    uint32_t fade_u32;
    uint32_t owner_id;
    uint32_t eq_ids[11];
    uint16_t age;
    uint8_t  valid;
    uint8_t  _pad;
} T39FadeEquipMemo;

#if !defined(GAME_HOT_HLE_STANDALONE) && defined(__WIIU__)
#define T39_FADE_CORES 4u
ACNH_ALWAYS_INLINE uint32_t t39_fade_core_idx(void) {
    return (uint32_t)(wiiu_current_core() & 3u);
}
#else
#define T39_FADE_CORES 1u
ACNH_ALWAYS_INLINE uint32_t t39_fade_core_idx(void) {
    return 0u;
}
#endif

static T39FadeEquipMemo s_t39_fade_memo[T39_FADE_CORES][16][2];
static uint8_t          s_t39_fade_lru[T39_FADE_CORES][16];
#endif

// 27. 0x017c83d0 (965 insns, HOT Npc vt[+0x250]): Fade/alpha propagation across 11 equip slots
ACNH_HOT void hle_game_017c83d0(Cpu *c) {
    static const uint32_t k_vt_off[11] = {
        0x368u, 0x370u, 0x378u, 0x380u, 0x388u, 0x390u, 0x398u, 0x3a0u,
        0x228u, 0x230u, 0x238u,
    };
    uint8_t *m        = c->mem;
    uint32_t x19      = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sp32;

    uint32_t w8  = (m_ld8(m, x19 + 0x2e1u) == 0u) ? 1u : 0u;
    float    s0  = m_ldf32(m, x19 + 0x2e4u) + m_ldf32(m, 0x039d4eb8u + w8 * 4u);
    float    s1  = t39_fmin_s(s0, 1.0f);
    float    res = (s0 < 0.0f) ? 0.0f : s1;
    m_stf32(m, x19 + 0x2e4u, res);

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
    // Gather all 11 current equip slot IDs first so any equip/fade/owner change misses immediately.
    uint32_t ids[11];
    uint32_t any_id = 0u;
    for (uint32_t i = 0u; i < 11u; i++) {
        uint64_t obj = m_ld64(m, x19 + 0x60u);
        if (obj == 0ull) {
            if (__builtin_expect((t39_ldarb(m, 0x044a2cb0u) & 1u) == 0u, 0)) {
                c->x[0] = 0x044a2cb0ull;
                t39_call(c, 0x0320e3e0ull, 0x017c8c7cull + i * 0x4cull);
                if ((uint32_t)c->x[0] != 0u) {
                    c->x[0] = 0x0449e370ull;
                    t39_call(c, 0x017cd010ull, 0x017c8c90ull + i * 0x4cull);
                    c->x[0] = m_ld64(m, 0x042e8d28u);
                    c->x[1] = 0x0449e370ull;
                    c->x[2] = 0x0401c000ull;
                    t39_call(c, 0x010001c0ull, 0x017c8ca8ull + i * 0x4cull);
                    c->x[0] = 0x044a2cb0ull;
                    t39_call(c, 0x0320e3f0ull, 0x017c8cb4ull + i * 0x4cull);
                }
            }
            obj = 0x0449e370ull;
        }
        uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)obj) + k_vt_off[i]);
        c->x[0] = obj;
        t39_call(c, vfn, 0x017c8448ull + i * 0xc0ull);

        uint64_t eq = c->x[0];
        uint32_t id = 0u;
        if (eq != 0ull) {
            uint32_t bit = m_ld32(m, (uint32_t)eq + 0x10u) & 1u;
            id = m_ld32(m, (uint32_t)eq + (bit << 5) + 0x28u);
        }
        ids[i] = id;
        any_id |= id;
    }

    if (any_id == 0u) {
        c->sp = saved_sp;
        return;
    }

    uint32_t w20      = m_ld32(m, x19 + 0x2e4u);
    uint32_t owner_id = m_ld32(m, x19 + 0x230u);
    uint32_t core     = t39_fade_core_idx();
    uint32_t set      = ((x19 >> 6) ^ (x19 >> 11)) & 15u;
    int      hit_way  = -1;

    for (uint32_t w = 0u; w < 2u; w++) {
        T39FadeEquipMemo *e = &s_t39_fade_memo[core][set][w];
        if (e->valid != 0u && e->actor_va == x19) {
            hit_way = (int)w;
            if (e->fade_u32 == w20 &&
                e->owner_id == owner_id &&
                e->age < 30u &&
                memcmp(e->eq_ids, ids, sizeof(ids)) == 0) {
                e->age++;
                s_t39_fade_lru[core][set] = (uint8_t)(w ^ 1u);
                c->sp = saved_sp;
                return;
            }
            break;
        }
    }

    for (uint32_t i = 0u; i < 11u; i++) {
        uint32_t id = ids[i];
        if (id == 0u) continue;
        m_st32(m, sp32 + 0x10u, owner_id);
        m_st32(m, sp32 + 0x28u, id);
        c->x[0] = (uint64_t)(sp32 + 0x18u);
        c->x[1] = (uint64_t)(sp32 + 0x28u);
        c->x[2] = (uint64_t)(sp32 + 0x10u);
        c->x[3] = 0ull;
        t39_call(c, 0x0103fb30ull, 0x017c8484ull + i * 0xc0ull);

        uint64_t act = m_ld64(m, sp32 + 0x18u);
        if (act != 0ull) {
            t39_ensure_rtti_042e8d38(c, 0x017c8fc8ull + i * 0x4cull,
                                     0x017c8ff8ull + i * 0x4cull);
            uint64_t rfn = m_ld64(m, m_ldp32(m, (uint32_t)act) + 0x20u);
            c->x[0] = act;
            c->x[1] = m_ld64(m, 0x042e8d40u);
            t39_call(c, rfn, 0x017c84b0ull + i * 0xc0ull);
            if ((c->x[0] & 1ull) == 0ull) {
                m_st8(m, sp32 + 0x21u, 0u);
            }
            uint64_t act2 = m_ld64(m, sp32 + 0x18u);
            if (act2 != 0ull && m_ld8(m, sp32 + 0x20u) != 0u && m_ld8(m, sp32 + 0x21u) != 0u) {
                m_st32(m, (uint32_t)act2 + 0x284u, w20);
            }
        }
        // 0x0103fcc0 is verified 1-insn `ret` — eliminated (11x)!
    }

    uint32_t dst_way = (hit_way >= 0) ? (uint32_t)hit_way : (uint32_t)(s_t39_fade_lru[core][set] & 1u);
    T39FadeEquipMemo *dst = &s_t39_fade_memo[core][set][dst_way];
    dst->actor_va = x19;
    dst->fade_u32 = w20;
    dst->owner_id = owner_id;
    memcpy(dst->eq_ids, ids, sizeof(ids));
    dst->age   = 0u;
    dst->valid = 1u;
    s_t39_fade_lru[core][set] = (uint8_t)(dst_way ^ 1u);
#else
    for (uint32_t i = 0u; i < 11u; i++) {
        uint64_t obj = m_ld64(m, x19 + 0x60u);
        if (obj == 0ull) {
            if (__builtin_expect((t39_ldarb(m, 0x044a2cb0u) & 1u) == 0u, 0)) {
                c->x[0] = 0x044a2cb0ull;
                t39_call(c, 0x0320e3e0ull, 0x017c8c7cull + i * 0x4cull);
                if ((uint32_t)c->x[0] != 0u) {
                    c->x[0] = 0x0449e370ull;
                    t39_call(c, 0x017cd010ull, 0x017c8c90ull + i * 0x4cull);
                    c->x[0] = m_ld64(m, 0x042e8d28u);
                    c->x[1] = 0x0449e370ull;
                    c->x[2] = 0x0401c000ull;
                    t39_call(c, 0x010001c0ull, 0x017c8ca8ull + i * 0x4cull);
                    c->x[0] = 0x044a2cb0ull;
                    t39_call(c, 0x0320e3f0ull, 0x017c8cb4ull + i * 0x4cull);
                }
            }
            obj = 0x0449e370ull;
        }
        uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)obj) + k_vt_off[i]);
        c->x[0] = obj;
        t39_call(c, vfn, 0x017c8448ull + i * 0xc0ull);

        uint64_t eq  = c->x[0];
        uint32_t w20 = m_ld32(m, x19 + 0x2e4u);
        m_st32(m, sp32 + 0x10u, m_ld32(m, x19 + 0x230u));
        if (eq != 0ull) {
            uint32_t bit = m_ld32(m, (uint32_t)eq + 0x10u) & 1u;
            uint32_t id  = m_ld32(m, (uint32_t)eq + (bit << 5) + 0x28u);
            m_st32(m, sp32 + 0x28u, id);
            if (id != 0u) {
                c->x[0] = (uint64_t)(sp32 + 0x18u);
                c->x[1] = (uint64_t)(sp32 + 0x28u);
                c->x[2] = (uint64_t)(sp32 + 0x10u);
                c->x[3] = 0ull;
                t39_call(c, 0x0103fb30ull, 0x017c8484ull + i * 0xc0ull);

                uint64_t act = m_ld64(m, sp32 + 0x18u);
                if (act != 0ull) {
                    t39_ensure_rtti_042e8d38(c, 0x017c8fc8ull + i * 0x4cull,
                                             0x017c8ff8ull + i * 0x4cull);
                    uint64_t rfn = m_ld64(m, m_ldp32(m, (uint32_t)act) + 0x20u);
                    c->x[0] = act;
                    c->x[1] = m_ld64(m, 0x042e8d40u);
                    t39_call(c, rfn, 0x017c84b0ull + i * 0xc0ull);
                    if ((c->x[0] & 1ull) == 0ull) {
                        m_st8(m, sp32 + 0x21u, 0u);
                    }
                    uint64_t act2 = m_ld64(m, sp32 + 0x18u);
                    if (act2 != 0ull && m_ld8(m, sp32 + 0x20u) != 0u && m_ld8(m, sp32 + 0x21u) != 0u) {
                        m_st32(m, (uint32_t)act2 + 0x284u, w20);
                    }
                }
                c->x[0] = (uint64_t)(sp32 + 0x18u);
                t39_call(c, 0x0103fcc0ull, 0x017c84dcull + i * 0xc0ull);
            }
        }
    }
#endif

    c->sp = saved_sp;
}

// 28. 0x01dad780 (67 insns, COLD Player vt[+0x250]): Calls 0x017c83d0 + player tool slot
ACNH_HOT void hle_game_01dad780(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t x19      = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp32;

    t39_call_hle(c, hle_game_017c83d0, 0x017c83d0ull, 0x01dad798ull);

    uint64_t p298 = m_ld64(m, x19 + 0x298u);
    if (p298 != 0ull) {
        m_st32(m, sp32 + 0x28u, 0u);
        uint32_t pa8 = m_ldp32(m, (uint32_t)p298 + 0xa800u);
        uint32_t bit = m_ld32(m, pa8 + 0x10u) & 1u;
        uint32_t id  = m_ld32(m, pa8 + bit * 0x14u + 0x1cu);
        m_st32(m, sp32 + 0x28u, id);

        c->x[0] = (uint64_t)(sp32 + 0x10u);
        c->x[1] = (uint64_t)(sp32 + 0x28u);
        c->x[2] = 0ull;
        t39_call(c, 0x0103fa40ull, 0x01dad7d4ull);

        uint64_t act = m_ld64(m, sp32 + 0x10u);
        if (act != 0ull) {
            t39_ensure_rtti_042e8d38(c, 0x01dad854ull, 0x01dad884ull);
            uint64_t rfn = m_ld64(m, m_ldp32(m, (uint32_t)act) + 0x20u);
            c->x[0] = act;
            c->x[1] = m_ld64(m, 0x042e8d40u);
            t39_call(c, rfn, 0x01dad800ull);
            if ((c->x[0] & 1ull) == 0ull) {
                m_st8(m, sp32 + 0x19u, 0u);
            }
            uint64_t act2 = m_ld64(m, sp32 + 0x10u);
            if (act2 != 0ull && m_ld8(m, sp32 + 0x18u) != 0u && m_ld8(m, sp32 + 0x19u) != 0u) {
                m_st32(m, (uint32_t)act2 + 0x284u, m_ld32(m, x19 + 0x2e4u));
            }
        }
#if defined(GAME_HOT_HLE_STANDALONE) && !defined(WAVE_M_TEST_OPT)
        c->x[0] = (uint64_t)(sp32 + 0x10u);
        t39_call(c, 0x0103fcc0ull, 0x01dad830ull);
#endif
    }

    c->sp = saved_sp;
}

// 29. 0x01e2ce20 (75 insns, HOT Player vt[+0x258]): Player flag sync
ACNH_HOT void hle_game_01e2ce20(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    t39_call(c, 0x017c9340ull, 0x01e2ce38ull);
    uint32_t w19 = (uint32_t)c->x[0];

    c->x[0] = (uint64_t)x20;
    t39_call(c, 0x01dc80a0ull, 0x01e2ce44ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)x20;
        t39_call_hle(c, hle_game_017bc0b0, 0x017bc0b0ull, 0x01e2ce50ull);
        uint32_t res = (uint32_t)c->x[0];
        uint32_t flg = m_ld32(m, res + 0xd1cu);
        uint8_t  cur = m_ld8(m, x20 + 0x1010u);
        if ((flg & 0x10u) != 0u) {
            cur = (uint8_t)(cur | 0x02u);
        } else {
            cur = (uint8_t)(cur & ~0x02u);
        }
        m_st8(m, x20 + 0x1010u, cur);
    }

    c->x[0] = (uint64_t)(w19 & 1u);
}

// 30. 0x01c87710 (372 insns, COLD 0.54% avg / 4.0% peak): Npc pathfinding step state machine
ACNH_HOT void hle_game_01c87710(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t x19      = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0xb0ull);
    c->sp = (uint64_t)sp32;

    m_st32(m, sp32 + 0x48u, 0u);
    uint64_t x21_raw = m_ld64(m, x19 + 0xd0u);
    uint64_t x8_it   = m_ld64(m, (uint32_t)x21_raw) - 0x10ull;
    uint64_t x21     = x21_raw - 0x10ull;
    m_st64(m, sp32 + 0x40u, x8_it);

    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)(sp32 + 0x40u);
    c->x[2] = 0x0aull;
    c->x[3] = 0ull;
    t39_call(c, 0x01c86970ull, 0x01c8775cull);

    float s8  = t39_v_get_f32(c, 0u);
    float s9  = t39_v_get_f32(c, 1u);
    float s10 = t39_v_get_f32(c, 2u);
    m_stf32(m, sp32 + 0x30u, s8);
    m_stf32(m, sp32 + 0x34u, s9);
    m_stf32(m, sp32 + 0x38u, s10);

    if (s10 == 0.0f && s8 == 0.0f && s9 == 0.0f) {
        m_st32(m, x19 + 0x9cu, 3u);
        c->x[0] = 1ull;
        c->sp   = saved_sp;
        return;
    }

    uint32_t owner = m_ldp32(m, x19);
    uint32_t x20   = m_ldp32(m, owner + 0x2f0u);
    uint32_t p68   = m_ldp32(m, owner + 0x68u);
    m_st64(m, sp32 + 0x20u, m_ld64(m, p68 + 0x278u));
    m_st32(m, sp32 + 0x28u, m_ld32(m, p68 + 0x280u));

    if (m_ld8(m, x19 + 0x121u) != 0u) {
        float dx = m_ldf32(m, x19 + 0xecu) - m_ldf32(m, sp32 + 0x20u);
        float dz = m_ldf32(m, x19 + 0xf4u) - m_ldf32(m, sp32 + 0x28u);
        float d  = t39_sqrtf_exact(c, (dx * dx) + (dz * dz), 0x01c87800ull);
        if (d < m_ldf32(m, x19 + 0x18u)) {
            m_stf32(m, x19 + 0x110u, d);
            m_st32(m, x19 + 0x9cu, 4u);
            c->x[0] = 1ull;
            c->sp   = saved_sp;
            return;
        }
    }

    uint32_t w22 = m_ld32(m, x19 + 0x58u);
    if (w22 == 4u) {
        if (m_ld8(m, x19 + 0x127u) == 0u) {
            int32_t cnt = (int32_t)m_ld32(m, x19 + 0x104u) + 1;
            int32_t lim = (int32_t)m_ld32(m, x19 + 0x108u);
            m_st32(m, x19 + 0x104u, (uint32_t)cnt);
            if (cnt >= lim) {
                m_st32(m, x19 + 0x9cu, 2u);
                m_st32(m, x19 + 0x104u, 0u);
                c->x[0] = m_ld64(m, x19) + 0x288ull;
                t39_call_hle(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x01c879e4ull);
                uint32_t r = (uint32_t)c->x[0];
                uint32_t q = (uint32_t)((((uint64_t)r) + ((uint64_t)r << 2)) >> 32);
                m_st32(m, x19 + 0x10cu, q * 0x1eu + 0x5au);
                m_st32(m, x19 + 0xe0u, m_ld32(m, sp32 + 0x20u));
                m_st32(m, x19 + 0xe4u, m_ld32(m, sp32 + 0x24u));
                m_st32(m, x19 + 0xe8u, m_ld32(m, sp32 + 0x28u));
                if (m_ld8(m, x19 + 0x122u) != 0u) {
                    m_st8(m, x19 + 0x122u, 0u);
                }
                c->x[0] = 3ull;
                c->sp   = saved_sp;
                return;
            }
        }
        c->x[0] = m_ld64(m, m_ldp32(m, x19) + 0x2f8u);
        c->x[1] = 0x96ull;
        t39_call(c, 0x01c21310ull, 0x01c87848ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = m_ld64(m, x19) + 0x288ull;
            t39_call_hle(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x01c87858ull);
            uint32_t r = (uint32_t)c->x[0];
            uint32_t q = (uint32_t)((((uint64_t)r) + ((uint64_t)r << 2)) >> 32);
            m_st32(m, x19 + 0x10cu, q * 0x1eu + 0x5au);
            m_st32(m, x19 + 0x9cu, 2u);
            m_st32(m, x19 + 0xe0u, m_ld32(m, sp32 + 0x20u));
            m_st32(m, x19 + 0xe4u, m_ld32(m, sp32 + 0x24u));
            m_st32(m, x19 + 0xe8u, m_ld32(m, sp32 + 0x28u));
            if (m_ld8(m, x19 + 0x122u) != 0u) {
                m_st8(m, x19 + 0x122u, 0u);
            }
            c->x[0] = 3ull;
            c->sp   = saved_sp;
            return;
        }
    } else {
        if (m_ld8(m, x19 + 0x122u) == 0u) {
            m_st32(m, x19 + 0xe0u, m_ld32(m, sp32 + 0x20u));
            m_st32(m, x19 + 0xe4u, m_ld32(m, sp32 + 0x24u));
            m_st32(m, x19 + 0xe8u, m_ld32(m, sp32 + 0x28u));
        }
    }

    float s11 = m_ldf32(m, sp32 + 0x28u);
    float s12 = m_ldf32(m, sp32 + 0x20u);
    float d2  = t39_sqrtf_exact(c, ((s8 - s12) * (s8 - s12)) + ((s10 - s11) * (s10 - s11)), 0x01c878d0ull);
    m_stf32(m, x19 + 0x110u, d2);
    if (d2 < m_ldf32(m, x19 + 0x18u) && m_ld8(m, x19 + 0x122u) != 0u) {
        m_st32(m, x19 + 0x9cu, 4u);
        c->x[0] = 1ull;
        c->sp   = saved_sp;
        return;
    }

    if (m_ld8(m, x19 + 0x121u) != 0u && m_ld8(m, x19 + 0x122u) != 0u) {
        m_st32(m, x19 + 0x9cu, 1u);
        m_st64(m, x19 + 0xe0u, m_ld64(m, x19 + 0xecu));
        m_st32(m, x19 + 0xe8u, m_ld32(m, x19 + 0xf4u));
        c->x[0] = 4ull;
        c->sp   = saved_sp;
        return;
    }

    uint64_t pd0 = m_ld64(m, x19 + 0xd0u);
    if (pd0 != 0ull && (int32_t)m_ld32(m, (uint32_t)pd0 + 0x10u) <= 1 &&
        m_ld64(m, m_ldp32(m, x19 + 0x10u) + 0x38u) == 0ull) {
        c->x[0] = pd0;
        c->x[1] = 0ull;
        t39_call(c, 0x02967d30ull, 0x01c87c08ull);
        uint64_t r = c->x[0];
        if (r == 0ull || (r - 0x10ull) == 0ull) {
            m_st32(m, x19 + 0x9cu, 3u);
            c->x[0] = 1ull;
            c->sp   = saved_sp;
            return;
        }
        uint32_t node = (uint32_t)(r - 0x10ull);
        c->x[0] = (uint64_t)(sp32 + 0x10u);
        c->x[1] = (uint64_t)m_ld32(m, node + 8u);
        c->x[2] = (uint64_t)m_ld32(m, node + 0xcu);
        t39_call_hle(c, hle_game_0152b340, 0x0152b340ull, 0x01c87c20ull);
        c->x[0] = (uint64_t)(sp32 + 0x10u);
        c->x[1] = (uint64_t)(x19 + 0xe0u);
        t39_call_hle(c, hle_game_0152b4c0, 0x0152b4c0ull, 0x01c87c2cull);
        m_st32(m, x19 + 0x9cu, 1u);
        m_st16(m, x19 + 0x121u, 0x0101u);
        c->x[0] = (uint64_t)(sp32 + 0x10u);
        t39_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01c87c48ull);
        c->x[0] = 4ull;
        c->sp   = saved_sp;
        return;
    }

    uint32_t thresh_off = 0x18u;
    if (w22 == 4u) {
        float ex = m_ldf32(m, x19 + 0xe0u) - s12;
        float ez = m_ldf32(m, x19 + 0xe8u) - s11;
        float d3 = t39_sqrtf_exact(c, (ex * ex) + (ez * ez), 0x01c879a8ull);
        if (d3 > 4.5f) {
            m_stf32(m, x19 + 0xf8u,  s8);
            m_stf32(m, x19 + 0xfcu,  s9);
            m_stf32(m, x19 + 0x100u, s10);
            m_st32(m, x19 + 0x9cu, 1u);
            c->x[0] = 4ull;
            c->sp   = saved_sp;
            return;
        }
        d2 = m_ldf32(m, x19 + 0x110u);
    } else {
        thresh_off = 0x1cu;
    }

    m_st32(m, x19 + 0x9cu, 2u);
    if (d2 < m_ldf32(m, x19 + thresh_off) && m_ld8(m, x19 + 0x122u) != 0u) {
        c->x[0] = 1ull;
        c->sp   = saved_sp;
        return;
    }

    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)(sp32 + 0x20u);
    c->x[2] = (uint64_t)(sp32 + 0x30u);
    c->x[3] = (uint64_t)(sp32 + 0x48u);
    t39_call_hle(c, hle_game_01c88310, 0x01c88310ull, 0x01c87a68ull);
    if ((c->x[0] & 1ull) == 0ull) {
        goto fail_state3;
    }

    uint64_t it = m_ld64(m, sp32 + 0x40u);
    while (it != x21) {
        uint32_t x8  = m_ldp32(m, x19 + 0x10u);
        uint32_t w9  = m_ld32(m, (uint32_t)it + 8u);
        uint16_t w10 = m_ld16(m, x8);
        uint16_t hix = (uint16_t)(w10 + m_ld16(m, x8 + 0xcu) - 1u);
        if ((uint16_t)w9 >= w10 && (uint16_t)w9 <= hix) {
            uint32_t w11 = m_ld32(m, (uint32_t)it + 0xcu);
            uint16_t w12 = m_ld16(m, x8 + 2u);
            uint16_t hiz = (uint16_t)(w12 + m_ld16(m, x8 + 0x10u) - 1u);
            if ((uint16_t)w11 >= w12 && (uint16_t)w11 <= hiz) {
                uint32_t p40 = m_ldp32(m, x8 + 0x40u);
                uint32_t str = m_ld32(m, p40 + 0x1cu);
                uint32_t idx = str * (w11 - (uint32_t)w12) + (w9 - (uint32_t)w10);
                c->x[0] = (uint64_t)p40;
                c->x[1] = (uint64_t)idx;
                t39_call(c, 0x0266ab50ull, 0x01c87ae4ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    c->x[0] = (uint64_t)(sp32 + 0x10u);
                    c->x[1] = (uint64_t)m_ld32(m, (uint32_t)it + 8u);
                    c->x[2] = (uint64_t)m_ld32(m, (uint32_t)it + 0xcu);
                    t39_call_hle(c, hle_game_0152b340, 0x0152b340ull, 0x01c87cc8ull);
                    c->x[0] = (uint64_t)(sp32 + 0x10u);
                    c->x[1] = (uint64_t)(sp32 + 0x30u);
                    t39_call_hle(c, hle_game_0152b4c0, 0x0152b4c0ull, 0x01c87cd4ull);
                    c->x[0] = (uint64_t)(sp32 + 0x10u);
                    t39_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01c87cdcull);
                    break;
                }
            }
        }
        it = m_ld64(m, (uint32_t)it + 0x10u) - 0x10ull;
        m_st64(m, sp32 + 0x40u, it);
    }

    uint32_t g0  = m_ldp32(m, 0x042d06b0u);
    uint32_t src = x19 + 0xe0u;
    if (m_ldf32(m, x19 + 0xe0u) == m_ldf32(m, g0) &&
        m_ldf32(m, x19 + 0xe4u) == m_ldf32(m, g0 + 4u) &&
        m_ldf32(m, x19 + 0xe8u) == m_ldf32(m, g0 + 8u)) {
        src = sp32 + 0x20u;
    }
    m_st64(m, sp32 + 0x10u, m_ld64(m, src));
    m_st32(m, sp32 + 0x18u, m_ld32(m, src + 8u));

    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)(sp32 + 0x10u);
    c->x[2] = (uint64_t)(sp32 + 0x30u);
    c->x[3] = (uint64_t)(sp32 + 0x48u);
    c->x[4] = 0ull;
    t39_call(c, 0x01c88660ull, 0x01c87b64ull);
    if ((c->x[0] & 1ull) == 0ull) {
        goto fail_state3;
    }

    {
        float dx4 = m_ldf32(m, x19 + 0xe0u) - m_ldf32(m, sp32 + 0x20u);
        float dz4 = m_ldf32(m, x19 + 0xe8u) - m_ldf32(m, sp32 + 0x28u);
        float d4  = t39_sqrtf_exact(c, (dx4 * dx4) + (dz4 * dz4), 0x01c87ba0ull);
        if (d4 > 4.5f) {
            m_st32(m, x19 + 0xf8u,  m_ld32(m, sp32 + 0x30u));
            m_st32(m, x19 + 0xfcu,  m_ld32(m, sp32 + 0x34u));
            m_st32(m, x19 + 0x100u, m_ld32(m, sp32 + 0x38u));
            m_st32(m, x19 + 0x9cu, 1u);
            c->x[0] = 4ull;
            c->sp   = saved_sp;
            return;
        }
    }

    m_st32(m, sp32 + 0x10u, 0u);
    c->x[0] = (uint64_t)(sp32 + 0x20u);
    c->x[1] = (uint64_t)(sp32 + 0x30u);
    c->x[8] = (uint64_t)(sp32 + 8u);
    t39_call_hle(c, hle_game_0101c780, 0x0101c780ull, 0x01c87c64ull);

    {
        uint32_t p68b = m_ldp32(m, m_ldp32(m, x19) + 0x68u);
        c->x[0] = (uint64_t)(sp32 + 0x10u);
        c->x[1] = (uint64_t)m_ld32(m, sp32 + 8u);
        c->x[2] = (uint64_t)m_ld32(m, p68b + 0x2b4u);
        t39_call_hle(c, hle_game_0101c640, 0x0101c640ull, 0x01c87c7cull);
    }

    if (m_ld32(m, sp32 + 0x10u) < m_ld32(m, x19 + 0x118u)) {
        uint32_t st = m_ld32(m, x20 + 0x358u);
        if (st != 4u || (m_ld32(m, x20 + 0x4b0u) != 0u && m_ld32(m, x20 + 0x370u) == 0x1fu)) {
            c->x[0] = 1ull;
            c->sp   = saved_sp;
            return;
        }
    }
    c->x[0] = 2ull;
    c->sp   = saved_sp;
    return;

fail_state3:
    m_st32(m, x19 + 0x9cu, 3u);
    c->x[0] = m_ld64(m, x19) + 0x288ull;
    t39_call_hle(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x01c87be0ull);
    {
        uint32_t r = (uint32_t)c->x[0];
        uint32_t q = (uint32_t)((((uint64_t)r) + ((uint64_t)r << 2)) >> 32);
        m_st32(m, x19 + 0x10cu, q * 0x1eu + 0x5au);
    }
    c->x[0] = 3ull;
    c->sp   = saved_sp;
}

// Helper for 0x01c8d770 guard *(0x042f9858) / *(0x042f9860) -> 0x01c8f8d0
static void t39_ensure_guard_042f9858(Cpu *c, uint64_t acq_lr, uint64_t init_lr, uint64_t rel_lr) {
    const uint8_t *m = c->mem;
    uint32_t gd = m_ldp32(m, 0x042f9858u);
    if (__builtin_expect((t39_ldarb(m, gd) & 1u) == 0u, 0)) {
        c->x[0] = (uint64_t)gd;
        t39_call(c, 0x0320e3e0ull, acq_lr);
        if ((uint32_t)c->x[0] != 0u) {
            c->x[0] = m_ld64(m, 0x042f9860u);
            t39_call(c, 0x01c8f8d0ull, init_lr);
            c->x[0] = m_ld64(m, 0x042f9858u);
            t39_call(c, 0x0320e3f0ull, rel_lr);
        }
    }
}

// Helper for 0x01c8d770 / 0x01c8cd10: call g_mgr + off -> vfn[+0xf0]
static uint32_t t39_call_gmgr_f0(Cpu *c, uint32_t off, uint64_t lr) {
    const uint8_t *m = c->mem;
    uint32_t gmgr = m_ldp32(m, m_ldp32(m, 0x042d3e18u));
    uint32_t sub  = gmgr + off;
    uint64_t vfn  = m_ld64(m, m_ldp32(m, sub) + 0xf0u);
    c->x[0] = (uint64_t)sub;
    t39_call(c, vfn, lr);
    return (uint32_t)c->x[0];
}

// 31. 0x01c8d770 (652 insns): Npc look-at target candidate list refresh
ACNH_HOT void hle_game_01c8d770(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t x19      = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0xb0ull);
    c->sp = (uint64_t)sp32;

    uint64_t gmgr_top = m_ld64(m, m_ldp32(m, 0x042d3e18u));
    if (m_ld8(m, x19 + 0x781u) != 0u) {
        c->x[0] = (uint64_t)x19;
        t39_call(c, 0x01c8e7e0ull, 0x01c8d7bcull);
        m_st16(m, x19 + 0x780u, 0u);
    }

    float s8 = m_ldf32(m, 0x039d63f0u);

    // Phase 1: update/prune active candidates in [x19 + 0x4e8][0 .. [x19+0x4e0]-1]
    int32_t w8_cnt = (int32_t)m_ld32(m, x19 + 0x4e0u);
    if (w8_cnt >= 1) {
        int32_t  w21 = 0;
        uint32_t x27 = x19 + 0x2b8u;
        while (w21 < w8_cnt) {
            uint32_t arr  = m_ldp32(m, x19 + 0x4e8u);
            uint32_t elem = m_ldp32(m, arr + (uint32_t)w21 * 8u);
            m_st32(m, sp32 + 8u, m_ld32(m, elem));

            t39_ensure_guard_042f9858(c, 0x01c8dd1cull, 0x01c8dd28ull, 0x01c8dd30ull);
            uint32_t tbl  = m_ldp32(m, 0x042f9860u);
            uint32_t kind = m_ld32(m, elem + 4u);
            uint32_t tcnt = m_ld32(m, tbl);
            uint32_t tidx = (tcnt > kind) ? kind : 0u;
            uint32_t flag = m_ld32(m, m_ldp32(m, tbl + 8u) + tidx * 4u);

            if (flag == 0u) {
                t39_call(c, 0x01e76f50ull, 0x01c8d83cull);
                uint32_t arr2  = m_ldp32(m, x19 + 0x4e8u);
                uint32_t elem2 = m_ldp32(m, arr2 + (uint32_t)w21 * 8u);
                if (m_ld32(m, elem2) != (uint32_t)c->x[0]) {
                    if ((int32_t)m_ld32(m, x19 + 0x4e0u) > w21) {
                        m_st64(m, elem2, m_ld64(m, x19 + 0x4f0u));
                        m_st64(m, x19 + 0x4f0u, (uint64_t)elem2);
                    }
                    c->x[0] = (uint64_t)(x19 + 0x4e0u);
                    c->x[1] = (uint64_t)(uint32_t)w21;
                    c->x[2] = 1ull;
                    t39_call(c, 0x02968180ull, 0x01c8dbacull);
                    w8_cnt = (int32_t)m_ld32(m, x19 + 0x4e0u);
                    continue;
                }
            }

            m_st32(m, sp32 + 0x28u, 0u);
            uint32_t elem3 = 0u;
            if (m_ld32(m, x19 + 0x4e0u) > (uint32_t)w21) {
                elem3 = m_ldp32(m, m_ldp32(m, x19 + 0x4e8u) + (uint32_t)w21 * 8u);
            }
            t39_ensure_guard_042f9858(c, 0x01c8dd3cull, 0x01c8dd48ull, 0x01c8dd50ull);
            uint32_t tbl2  = m_ldp32(m, 0x042f9860u);
            uint32_t kind2 = m_ld32(m, elem3 + 4u);
            uint32_t tidx2 = (m_ld32(m, tbl2) > kind2) ? kind2 : 0u;
            uint32_t flag2 = m_ld32(m, m_ldp32(m, tbl2 + 8u) + tidx2 * 4u);

            uint32_t w25 = 0u;
            if (flag2 != 0u) {
                uint32_t cur = m_ldp32(m, x19 + 0x2d0u);
                uint32_t nd  = cur - 0x10u;
                uint32_t key = m_ld32(m, sp32 + 8u);
                while (nd != x27) {
                    if (m_ld32(m, nd) == key) {
                        w25 = (m_ld8(m, nd + 8u) != 0u) ? 1u : 0u;
                        m_st32(m, sp32 + 0x28u, m_ld32(m, nd + 4u));
                        break;
                    }
                    cur = m_ldp32(m, cur + 8u);
                    nd  = cur - 0x10u;
                }
            } else {
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
                // Wave J J2-B.4b: Npc_checkLookTarget (0x01c8e460) 10 Hz gov>=2 cadence.
                // Drives a 90-frame (0x5a, 3.0s) glance-interest timer (e_d + 8).
                // NEVER throttle active dialogue / event look-at states (st == 3 || st == 4).
                // On skipped frames, reuse cached (elem3+0x14 & 1, elem3+0x18).
                bool throttled_look = false;
                if (acnh_perf_cpu_gov_level() >= 2u && acnh_perf_dense_island_active()) {
                    uint32_t st = m_ld32(m, x19 + 0x294u);
                    if (st != 3u && st != 4u && elem3 != 0u) {
                        uint32_t p8_lk    = m_ldp32(m, x19 + 8u);
                        uint64_t actor_va = (uint64_t)x19;
#ifndef GAME_HOT_HLE_STANDALONE
                        if (p8_lk >= (uint32_t)GUEST_LO && p8_lk + 0x50u <= (uint32_t)GUEST_HI) {
                            uint64_t a = m_ld64(m, p8_lk + 0x48u);
                            if (a != 0ull) actor_va = a;
                        }
#else
                        if (p8_lk != 0u) {
                            uint64_t a = m_ld64(m, p8_lk + 0x48u);
                            if (a != 0ull) actor_va = a;
                        }
#endif
                        if (acnh_perf_should_throttle_onscreen_npc_secondary(actor_va, 3u)) {
                            w25 = (uint32_t)(m_ld8(m, elem3 + 0x14u) & 1u);
                            m_st32(m, sp32 + 0x28u, m_ld32(m, elem3 + 0x18u));
                            throttled_look = true;
                        }
                    }
                }
                if (!throttled_look) {
                    c->x[0] = (uint64_t)x19;
                    c->x[1] = (uint64_t)(sp32 + 8u);
                    c->x[2] = (uint64_t)(sp32 + 0x28u);
                    t39_call_hle(c, hle_game_01c8e460, 0x01c8e460ull, 0x01c8d8e8ull);
                    w25 = (uint32_t)c->x[0];
                }
#else
                c->x[0] = (uint64_t)x19;
                c->x[1] = (uint64_t)(sp32 + 8u);
                c->x[2] = (uint64_t)(sp32 + 0x28u);
                t39_call_hle(c, hle_game_01c8e460, 0x01c8e460ull, 0x01c8d8e8ull);
                w25 = (uint32_t)c->x[0];
#endif
            }

            float    s9   = m_ldf32(m, sp32 + 0x28u);
            uint32_t pf0  = t39_call_gmgr_f0(c, 0x1b20u, 0x01c8da04ull);
            float    s10  = m_ldf32(m, pf0);
            uint32_t off8 = (uint32_t)w21 * 8u;
            uint32_t e_a  = m_ldp32(m, m_ldp32(m, x19 + 0x4e8u) + off8);
            m_st32(m, e_a + 0x18u, m_ld32(m, sp32 + 0x28u));

            uint32_t e_b  = m_ldp32(m, m_ldp32(m, x19 + 0x4e8u) + off8);
            uint8_t  f14  = m_ld8(m, e_b + 0x14u);
            f14 = ((w25 & 1u) != 0u) ? (uint8_t)(f14 | 1u) : (uint8_t)(f14 & 0xfeu);
            m_st8(m, e_b + 0x14u, f14);

            uint32_t gt_flag = (s10 > s9) ? 1u : 0u;
            uint32_t e_c     = m_ldp32(m, m_ldp32(m, x19 + 0x4e8u) + off8);
            uint8_t  f14b    = m_ld8(m, e_c + 0x14u);
            f14b = gt_flag ? (uint8_t)(f14b | 2u) : (uint8_t)(f14b & 0xfdu);
            m_st8(m, e_c + 0x14u, f14b);

            uint32_t active = (w25 | gt_flag) & 1u;
            uint32_t e_d    = (m_ld32(m, x19 + 0x4e0u) > (uint32_t)w21)
                              ? m_ldp32(m, m_ldp32(m, x19 + 0x4e8u) + off8) : 0u;

            if (active != 0u) {
                m_st32(m, e_d + 8u, 0x5au);
                c->x[0] = gmgr_top;
                c->x[1] = (uint64_t)(sp32 + 8u);
                t39_call(c, 0x01ca6670ull, 0x01c8dbd4ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    uint32_t e_e = m_ldp32(m, m_ldp32(m, x19 + 0x4e8u) + off8);
                    uint8_t  nf  = (uint8_t)((w25 & 1u) | (gt_flag ? 2u : 0u));
                    int32_t  w28 = (int32_t)m_ld32(m, x19 + 0x4dcu);
                    m_st32(m, e_e + 8u, 0x5au);
                    m_st8(m, e_e + 0x14u, nf);

                    c->x[0] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d2b68u));
                    t39_call_hle(c, hle_game_0320e5c0, 0x0320e5c0ull, 0x01c8dc10ull);
                    t39_call_hle(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x01c8dc14ull);
                    uint32_t rnd_q = (uint32_t)(((uint64_t)(uint32_t)c->x[0] * 0x3cull) >> 32);

                    uint32_t plim = t39_call_gmgr_f0(c, 0x1b50u, 0x01c8dc40ull);
                    uint32_t w8_l = m_ld32(m, plim);

                    float sc;
                    if ((w25 & 1u) != 0u) {
                        sc = (float)(int32_t)rnd_q + s8;
                    } else {
                        int32_t t = (int32_t)m_ld32(m, e_e + 0xcu) - 1;
                        if (t < 0) t = 0;
                        sc = (float)t;
                    }
                    m_st32(m, e_e + 0xcu, (uint32_t)t39_fcvtzs_f32(sc));

                    float s10_val;
                    if (s10 > s9) {
                        int32_t c28 = (w28 < 0) ? 0 : w28;
                        float   f1  = (float)(int32_t)(w8_l - (uint32_t)c28);
                        s10_val = ((float)(int32_t)rnd_q + s8) + f1;
                    } else {
                        int32_t t = (int32_t)m_ld32(m, e_e + 0x10u) - 1;
                        if (t < 0) t = 0;
                        s10_val = (float)t;
                    }
                    m_st32(m, e_e + 0x10u, (uint32_t)t39_fcvtzs_f32(s10_val));
                } else {
                    uint32_t e_e = m_ldp32(m, m_ldp32(m, x19 + 0x4e8u) + off8);
                    int32_t  t1  = (int32_t)m_ld32(m, e_e + 0xcu) - 1;
                    if (t1 < 0) t1 = 0;
                    m_st32(m, e_e + 0xcu, (uint32_t)t1);
                    uint32_t e_f = m_ldp32(m, m_ldp32(m, x19 + 0x4e8u) + off8);
                    int32_t  t2  = (int32_t)m_ld32(m, e_f + 0x10u) - 1;
                    if (t2 < 0) t2 = 0;
                    m_st32(m, e_f + 0x10u, (uint32_t)t2);
                }
                w21++;
                w8_cnt = (int32_t)m_ld32(m, x19 + 0x4e0u);
            } else {
                m_st32(m, e_d + 0xcu, m_ld32(m, e_d + 0xcu) - 1u);
                uint32_t e_e = m_ldp32(m, m_ldp32(m, x19 + 0x4e8u) + off8);
                m_st32(m, e_e + 0x10u, m_ld32(m, e_e + 0x10u) - 1u);
                uint32_t e_f = m_ldp32(m, m_ldp32(m, x19 + 0x4e8u) + off8);
                m_st32(m, e_f + 8u, m_ld32(m, e_f + 8u) - 1u);
                uint32_t e_g = m_ldp32(m, m_ldp32(m, x19 + 0x4e8u) + off8);
                if ((int32_t)m_ld32(m, e_g + 8u) <= 0) {
                    if ((int32_t)m_ld32(m, x19 + 0x4e0u) > w21) {
                        m_st64(m, e_g, m_ld64(m, x19 + 0x4f0u));
                        m_st64(m, x19 + 0x4f0u, (uint64_t)e_g);
                    }
                    c->x[0] = (uint64_t)(x19 + 0x4e0u);
                    c->x[1] = (uint64_t)(uint32_t)w21;
                    c->x[2] = 1ull;
                    t39_call(c, 0x02968180ull, 0x01c8dbacull);
                    w8_cnt = (int32_t)m_ld32(m, x19 + 0x4e0u);
                } else {
                    w21++;
                    w8_cnt = (int32_t)m_ld32(m, x19 + 0x4e0u);
                }
            }
        }
    }

    // Phase 2: try adding special candidate from 0x01e76f50()
    t39_call(c, 0x01e76f50ull, 0x01c8dd58ull);
    uint32_t sp_id = (uint32_t)c->x[0];
    m_st32(m, sp32 + 0x28u, sp_id);
    if (sp_id != 0u) {
        uint32_t self_id = m_ld32(m, m_ldp32(m, m_ldp32(m, x19 + 8u) + 0x48u) + 0x230u);
        int32_t  cnt2    = (int32_t)m_ld32(m, x19 + 0x4e0u);
        int32_t  cap2    = (int32_t)m_ld32(m, x19 + 0x4e4u);
        if (self_id != sp_id && cnt2 < cap2) {
            int exists = 0;
            if (cnt2 >= 1) {
                uint32_t arr2 = m_ldp32(m, x19 + 0x4e8u);
                for (int32_t k = 0; k < cnt2; k++) {
                    if (m_ld32(m, m_ldp32(m, arr2 + (uint32_t)k * 8u)) == sp_id) {
                        exists = 1;
                        break;
                    }
                }
            }
            if (!exists) {
                m_st32(m, sp32 + 8u, m_ld32(m, m_ldp32(m, 0x042d1c88u)));
                t39_ensure_guard_042f9858(c, 0x01c8e17cull, 0x01c8e18cull, 0x01c8e198ull);
                uint32_t tbl3  = m_ldp32(m, 0x042f9860u);
                int32_t  tcnt3 = (int32_t)m_ld32(m, tbl3);
                uint32_t kind3 = 0u;
                if (tcnt3 >= 1) {
                    uint32_t tarr3 = m_ldp32(m, tbl3 + 8u);
                    for (int32_t k = 0; k < tcnt3; k++) {
                        if (m_ld32(m, tarr3 + (uint32_t)k * 4u) == 2u) {
                            kind3 = (uint32_t)k;
                            break;
                        }
                    }
                }
                m_st32(m, sp32 + 0x0cu, kind3);
                m_st32(m, sp32 + 0x10u, 0x5au);
                m_st64(m, sp32 + 0x14u, 0ull);
                m_st8(m,  sp32 + 0x1cu, 0u);
                m_st32(m, sp32 + 0x20u, 0x7f7fffffu);

                c->x[0] = (uint64_t)x19;
                c->x[1] = (uint64_t)(sp32 + 8u);
                c->x[2] = (uint64_t)(sp32 + 0x28u);
                t39_call(c, 0x01c8ed40ull, 0x01c8de48ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    int32_t c_now = (int32_t)m_ld32(m, x19 + 0x4e0u);
                    int32_t c_cap = (int32_t)m_ld32(m, x19 + 0x4e4u);
                    if (c_now < c_cap) {
                        uint32_t node = m_ldp32(m, x19 + 0x4f0u);
                        if (node != 0u) {
                            m_st64(m, x19 + 0x4f0u, m_ld64(m, node));
                        }
                        m_st32(m, node,        m_ld32(m, sp32 + 8u));
                        m_st32(m, node + 4u,   m_ld32(m, sp32 + 0x0cu));
                        m_st64(m, node + 8u,   m_ld64(m, sp32 + 0x10u));
                        m_st64(m, node + 0x10u, m_ld64(m, sp32 + 0x18u));
                        m_st32(m, node + 0x18u, m_ld32(m, sp32 + 0x20u));
                        int32_t c_ins = (int32_t)m_ld32(m, x19 + 0x4e0u);
                        if (c_ins < (int32_t)m_ld32(m, x19 + 0x4e4u)) {
                            uint32_t arr_ins = m_ldp32(m, x19 + 0x4e8u);
                            m_st64(m, arr_ins + (uint32_t)c_ins * 8u, (uint64_t)node);
                            m_st32(m, x19 + 0x4e0u, (uint32_t)(c_ins + 1));
                        }
                    }
                }
            }
        }
    }

    // Phase 3: scan intrusive list at [x19 + 0x2d0] (sentinel x19 + 0x2c8 / node x19 + 0x2b8)
    uint32_t cur = m_ldp32(m, x19 + 0x2d0u);
    if (cur != x19 + 0x2c8u) {
        uint32_t x23 = x19 + 0x2b8u;
        uint32_t x28 = cur - 0x10u;
        for (;;) {
            int32_t cnt3 = (int32_t)m_ld32(m, x19 + 0x4e0u);
            int32_t cap3 = (int32_t)m_ld32(m, x19 + 0x4e4u);
            if (cnt3 >= cap3) break;

            uint32_t nid = m_ld32(m, x28);
            if (nid != 0u) {
                uint32_t self_id = m_ld32(m, m_ldp32(m, m_ldp32(m, x19 + 8u) + 0x48u) + 0x230u);
                if (nid != self_id) {
                    int exists = 0;
                    if (cnt3 >= 1) {
                        uint32_t arr3 = m_ldp32(m, x19 + 0x4e8u);
                        for (int32_t k = 0; k < cnt3; k++) {
                            if (m_ld32(m, m_ldp32(m, arr3 + (uint32_t)k * 8u)) == nid) {
                                exists = 1;
                                break;
                            }
                        }
                    }
                    if (!exists) {
                        float    s10_n = m_ldf32(m, x28 + 4u);
                        uint32_t pf0   = t39_call_gmgr_f0(c, 0x1b20u, 0x01c8df70ull);
                        float    s11_n = m_ldf32(m, pf0);
                        uint8_t  b8_n  = m_ld8(m, x28 + 8u);
                        if (s11_n > s10_n || b8_n != 0u) {
                            t39_ensure_guard_042f9858(c, 0x01c8e0fcull, 0x01c8e108ull, 0x01c8e110ull);
                            uint32_t w25_n = m_ld32(m, x28);
                            t39_ensure_guard_042f9858(c, 0x01c8e124ull, 0x01c8e130ull, 0x01c8e138ull);
                            uint32_t tbl4  = m_ldp32(m, 0x042f9860u);
                            int32_t  tcnt4 = (int32_t)m_ld32(m, tbl4);
                            uint32_t w26_n = 0u;
                            if (tcnt4 >= 1) {
                                uint32_t tarr4 = m_ldp32(m, tbl4 + 8u);
                                for (int32_t k = 0; k < tcnt4; k++) {
                                    if (m_ld32(m, tarr4 + (uint32_t)k * 4u) == 1u) {
                                        w26_n = (uint32_t)k;
                                        break;
                                    }
                                }
                            }
                            uint32_t w27_n = m_ld32(m, x28 + 4u);
                            uint8_t  w21_n = m_ld8(m, x28 + 8u);
                            int32_t  w28_n = (int32_t)m_ld32(m, x19 + 0x4dcu);

                            c->x[0] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d2b68u));
                            t39_call_hle(c, hle_game_0320e5c0, 0x0320e5c0ull, 0x01c8dff4ull);
                            t39_call_hle(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x01c8dff8ull);
                            uint32_t rnd_q = (uint32_t)(((uint64_t)(uint32_t)c->x[0] * 0x3cull) >> 32);

                            uint32_t plim  = t39_call_gmgr_f0(c, 0x1b50u, 0x01c8e024ull);
                            float    s0_n  = (float)(int32_t)rnd_q + s8;
                            uint32_t w8_c  = (w21_n != 0u) ? (uint32_t)t39_fcvtzs_f32(s0_n) : 0u;
                            uint8_t  w9_f  = (s11_n > s10_n) ? (uint8_t)(w21_n | 2u) : w21_n;
                            float    s1_n  = 0.0f;
                            if (s11_n > s10_n) {
                                int32_t c28 = (w28_n < 0) ? 0 : w28_n;
                                float   f1  = (float)(int32_t)(m_ld32(m, plim) - (uint32_t)c28);
                                s1_n = s0_n + f1;
                            }
                            if ((int32_t)m_ld32(m, x19 + 0x4e0u) < (int32_t)m_ld32(m, x19 + 0x4e4u)) {
                                uint32_t w11_n = (uint32_t)t39_fcvtzs_f32(s1_n);
                                uint32_t node  = m_ldp32(m, x19 + 0x4f0u);
                                if (node != 0u) {
                                    m_st64(m, x19 + 0x4f0u, m_ld64(m, node));
                                }
                                m_st32(m, node,       w25_n);
                                m_st32(m, node + 4u,  w26_n);
                                m_st32(m, node + 8u,  0x5au);
                                m_st32(m, node + 0xcu, w8_c);
                                m_st32(m, node + 0x10u, w11_n);
                                m_st8(m,  node + 0x14u, w9_f);
                                m_st16(m, node + 0x15u, m_ld16(m, sp32 + 8u));
                                m_st8(m,  node + 0x17u, m_ld8(m, sp32 + 0xau));
                                m_st32(m, node + 0x18u, w27_n);
                                int32_t c_ins = (int32_t)m_ld32(m, x19 + 0x4e0u);
                                if (c_ins < (int32_t)m_ld32(m, x19 + 0x4e4u)) {
                                    uint32_t arr_ins = m_ldp32(m, x19 + 0x4e8u);
                                    m_st64(m, arr_ins + (uint32_t)c_ins * 8u, (uint64_t)node);
                                    m_st32(m, x19 + 0x4e0u, (uint32_t)(c_ins + 1));
                                }
                            }
                        }
                    }
                }
            }
            cur = m_ldp32(m, cur + 8u);
            x28 = cur - 0x10u;
            if (x28 == x23) break;
        }
    }

    c->sp = saved_sp;
}

// Helper for 0x01c8cd10: exact sead::BufferedSafeString::copy sequence
static void t39_safestr_copy(Cpu *c, uint32_t dst_buf, uint32_t dst_cap, uint32_t src_obj,
                             uint64_t lr_vt1, uint64_t lr_vt2, uint64_t lr_mcpy) {
    uint8_t *m = c->mem;
    c->x[0] = (uint64_t)src_obj;
    t39_call(c, m_ld64(m, m_ldp32(m, src_obj) + 0x18u), lr_vt1);
    uint32_t src_buf = m_ldp32(m, src_obj + 8u);
    if (dst_buf == src_buf) return;

    c->x[0] = (uint64_t)src_obj;
    t39_call(c, m_ld64(m, m_ldp32(m, src_obj) + 0x18u), lr_vt2);
    uint32_t src_buf2 = m_ldp32(m, src_obj + 8u);
    uint8_t  nul_ch   = m_ld8(m, m_ldp32(m, 0x042d0660u));
    uint32_t len      = t39_sead_strlen3(m, src_buf2, nul_ch);
    int32_t  cap_s    = (int32_t)dst_cap;
    int32_t  clamped  = ((int32_t)len < cap_s) ? (int32_t)len : (cap_s - 1);
    uint64_t nbytes   = (uint64_t)(int64_t)clamped;

    c->x[0] = (uint64_t)dst_buf;
    c->x[1] = (uint64_t)src_buf;
    c->x[2] = nbytes;
    t39_call(c, 0x0320e430ull, lr_mcpy);
    m_st8(m, (uint32_t)((uint64_t)dst_buf + nbytes), nul_ch);
}

static void t39_safestr_copy_via_tmp(Cpu *c, uint32_t tmp_obj, uint32_t src_obj, uint32_t x24,
                                     uint64_t lr_init, uint64_t lr_vt1, uint64_t lr_vt2,
                                     uint64_t lr_mcpy1, uint64_t lr_init2,
                                     uint64_t lr_vt3, uint64_t lr_mcpy2) {
    uint8_t *m     = c->mem;
    uint64_t vt670 = m_ld64(m, 0x042d0670u) + 0x10ull;
    uint64_t vt7a0 = m_ld64(m, 0x042d17a0u) + 0x10ull;
    uint64_t vt298 = m_ld64(m, 0x042d1298u) + 0x10ull;

    m_st64(m, tmp_obj,       vt670);
    m_st64(m, tmp_obj + 8u,  (uint64_t)(tmp_obj + 0x14u));
    m_st32(m, tmp_obj + 0x10u, 0x40u);
    c->x[0] = (uint64_t)tmp_obj;
    t39_call_hle(c, hle_game_02990780, 0x02990780ull, lr_init);
    m_st64(m, tmp_obj, vt7a0);

    uint32_t tmp_buf = m_ldp32(m, tmp_obj + 8u);
    t39_safestr_copy(c, tmp_buf, m_ld32(m, tmp_obj + 0x10u), src_obj, lr_vt1, lr_vt2, lr_mcpy1);

    m_st64(m, tmp_obj, vt298);
    uint32_t dst_buf = m_ldp32(m, x24 + 0x20u);
    c->x[0] = (uint64_t)tmp_obj;
    t39_call_hle(c, hle_game_02990780, 0x02990780ull, lr_init2);
    uint32_t tmp_buf2 = m_ldp32(m, tmp_obj + 8u);
    if (dst_buf == tmp_buf2) return;

    c->x[0] = (uint64_t)tmp_obj;
    t39_call(c, m_ld64(m, m_ldp32(m, tmp_obj) + 0x18u), lr_vt3);
    uint32_t src_b3  = m_ldp32(m, tmp_obj + 8u);
    uint8_t  nul_ch  = m_ld8(m, m_ldp32(m, 0x042d0660u));
    uint32_t len     = t39_sead_strlen3(m, src_b3, nul_ch);
    int32_t  cap_s   = (int32_t)m_ld32(m, x24 + 0x28u);
    int32_t  clamped = ((int32_t)len < cap_s) ? (int32_t)len : (cap_s - 1);
    uint64_t nbytes  = (uint64_t)(int64_t)clamped;

    c->x[0] = (uint64_t)dst_buf;
    c->x[1] = (uint64_t)tmp_buf2;
    c->x[2] = nbytes;
    t39_call(c, 0x0320e430ull, lr_mcpy2);
    m_st8(m, (uint32_t)((uint64_t)dst_buf + nbytes), nul_ch);
}

// 32. 0x01c8cd10 (662 insns): Npc look-at target selector + SafeString updater
ACNH_HOT void hle_game_01c8cd10(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t x19      = (uint32_t)c->x[0];
    uint32_t w1_arg   = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x1f0ull);
    c->sp = (uint64_t)sp32;

    uint32_t str1_obj = sp32 + 0x120u; // [x29, #-0xc0]
    uint32_t id_va    = sp32 + 0x188u; // [x29, #-0x58]
    uint32_t act_ref  = sp32 + 0x110u; // [x29, #-0xd0]

    m_st32(m, sp32 + 0x18cu, w1_arg);
    t39_call_hle(c, hle_game_01c8d770, 0x01c8d770ull, 0x01c8cd40ull);

    uint32_t slot = m_ld32(m, x19 + 0x294u);
    uint32_t x24  = (slot < 5u) ? (x19 + 0x10u + slot * 0x80u) : (x19 + 0x10u);
    m_st32(m, id_va, 0u);

    uint64_t vt670 = m_ld64(m, 0x042d0670u) + 0x10ull;
    uint64_t vt7a0 = m_ld64(m, 0x042d17a0u) + 0x10ull;
    uint64_t vt298 = m_ld64(m, 0x042d1298u) + 0x10ull;

    m_st64(m, str1_obj,       vt670);
    m_st64(m, str1_obj + 8u,  (uint64_t)(str1_obj + 0x14u));
    m_st32(m, str1_obj + 0x10u, 0x40u);
    c->x[0] = (uint64_t)str1_obj;
    t39_call_hle(c, hle_game_02990780, 0x02990780ull, 0x01c8cd80ull);
    m_st64(m, str1_obj, vt7a0);

    uint32_t src_glob = m_ldp32(m, 0x042d9328u);
    t39_safestr_copy(c, m_ldp32(m, str1_obj + 8u), m_ld32(m, str1_obj + 0x10u), src_glob,
                     0x01c8cdacull, 0x01c8cdc8ull, 0x01c8ce4cull);
    m_st64(m, str1_obj, vt298);

    uint32_t pf0 = t39_call_gmgr_f0(c, 0x1b20u, 0x01c8ce80ull);
    int32_t  n   = (int32_t)m_ld32(m, x19 + 0x4e0u);
    uint32_t w25 = 0u;
    uint32_t w22 = 0u;
    uint32_t w8_chk = 0u;
    float    s8  = m_ldf32(m, 0x039d60c8u);
    int      skip_to_pos = 0;

    if (n != 0) {
        float    s0_lim = m_ldf32(m, pf0);
        uint32_t arr    = m_ldp32(m, x19 + 0x4e8u);
        uint32_t un     = (uint32_t)n;
        for (uint32_t i = 0u; i < un; i++) {
            uint32_t e = m_ldp32(m, arr + i * 8u);
            if ((m_ld8(m, e + 0x14u) & 1u) != 0u && (int32_t)m_ld32(m, e + 0xcu) >= 1) {
                float d = m_ldf32(m, e + 0x18u);
                if (s8 > d) {
                    s8  = d;
                    w25 = 1u;
                    m_st32(m, id_va, m_ld32(m, e));
                }
            }
        }
        uint32_t w21 = 0u;
        for (uint32_t i = 0u; i < un; i++) {
            uint32_t e = m_ldp32(m, arr + i * 8u);
            if ((m_ld8(m, e + 0x14u) & 3u) == 2u && (int32_t)m_ld32(m, e + 0x10u) >= 1) {
                float d = m_ldf32(m, e + 0x18u);
                if (s0_lim > d) {
                    s0_lim = d;
                    w21    = m_ld32(m, e);
                }
            }
        }

        if (w21 != 0u) {
            int32_t  w20_cnt = (int32_t)m_ld32(m, x19 + 0x4dcu);
            uint32_t plim    = t39_call_gmgr_f0(c, 0x1b50u, 0x01c8cf54ull);
            int32_t  lim     = (int32_t)m_ld32(m, plim);
            if (w20_cnt >= lim) {
                m_st32(m, id_va, w21);
                w8_chk = 0u;
                w25    = 1u;
                w22    = 1u;
                skip_to_pos = 1;
            } else {
                uint32_t act = m_ldp32(m, m_ldp32(m, x19 + 8u) + 0x48u);
                uint32_t nd  = m_ldp32(m, act + 0xb0u);
                uint32_t end = act + 0xa8u;
                uint32_t inc = 1u;
                if (nd != end) {
                    uint32_t gd_va  = m_ldp32(m, 0x042d6d90u);
                    uint32_t rti_va = m_ldp32(m, 0x042d6d98u);
                    uint64_t rti_vt = m_ld64(m, 0x042d6da0u) + 0x10ull;
                    int32_t  off_bc = (int32_t)m_ld32(m, act + 0xbcu);
                    uint32_t sent   = (uint32_t)((int64_t)end - (int64_t)off_bc);
                    uint32_t comp   = (uint32_t)((int64_t)nd  - (int64_t)off_bc);
                    do {
                        if (__builtin_expect((t39_ldarb(m, gd_va) & 1u) == 0u, 0)) {
                            c->x[0] = (uint64_t)gd_va;
                            t39_call(c, 0x0320e3e0ull, 0x01c8cfecull);
                            if ((uint32_t)c->x[0] != 0u) {
                                m_st64(m, rti_va, rti_vt);
                                c->x[0] = (uint64_t)gd_va;
                                t39_call(c, 0x0320e3f0ull, 0x01c8d000ull);
                            }
                        }
                        uint64_t vfn = m_ld64(m, m_ldp32(m, comp) + 0x10u);
                        c->x[0] = (uint64_t)comp;
                        c->x[1] = (uint64_t)rti_va;
                        t39_call(c, vfn, 0x01c8cfc4ull);
                        if (comp != 0u && (c->x[0] & 1ull) != 0ull) {
                            c->x[0] = (uint64_t)comp;
                            t39_call(c, 0x01033e30ull, 0x01c8d42cull);
                            int hit = ((c->x[0] & 1ull) != 0ull);
                            if (!hit) {
                                c->x[0] = (uint64_t)comp;
                                t39_call(c, 0x01033e40ull, 0x01c8d450ull);
                                hit = ((c->x[0] & 1ull) != 0ull);
                            }
                            if (hit) {
                                uint32_t pinc = t39_call_gmgr_f0(c, 0x1b80u, 0x01c8d46cull);
                                inc = m_ld32(m, pinc);
                            }
                            break;
                        }
                        uint32_t link = (uint32_t)((int64_t)comp + (int64_t)off_bc);
                        uint32_t nxt  = m_ldp32(m, link + 8u);
                        comp = (uint32_t)((int64_t)nxt - (int64_t)off_bc);
                    } while (comp != sent);
                }
                m_st32(m, x19 + 0x4dcu, m_ld32(m, x19 + 0x4dcu) + inc);
            }
        } else {
            int any_pos = 0;
            for (uint32_t i = 0u; i < un; i++) {
                uint32_t e = m_ldp32(m, arr + i * 8u);
                if ((m_ld8(m, e + 0x14u) & 1u) != 0u && (int32_t)m_ld32(m, e + 0x10u) > 0) {
                    any_pos = 1;
                    break;
                }
            }
            if (!any_pos) {
                m_st32(m, x19 + 0x4dcu, 0u);
            }
        }
    } else {
        m_st32(m, x19 + 0x4dcu, 0u);
    }

    if (!skip_to_pos) {
        if (m_ld32(m, id_va) != 0u) {
            w22    = 0u;
            w8_chk = 0u;
        } else {
            uint32_t fallback_id = m_ld32(m, x19 + 0x4d8u);
            if (fallback_id != 0u) {
                m_st32(m, id_va, fallback_id);
                uint8_t nul_ch = m_ld8(m, m_ldp32(m, 0x042d0660u));
                m_st8(m, m_ldp32(m, str1_obj + 8u), nul_ch);
                w22    = 0u;
                w8_chk = 1u;
            } else {
                w22    = 0u;
                w8_chk = 0u;
            }
        }
    }

    uint32_t w10_flag = m_ld32(m, sp32 + 0x18cu);
    if ((w10_flag & 1u) != 0u) {
        float px = m_ldf32(m, x24 + 0xcu);
        float py = m_ldf32(m, x24 + 0x10u);
        float pz = m_ldf32(m, x24 + 0x14u);
        if (!(px == 0.0f && py == 0.0f && pz == 0.0f)) {
            uint32_t p68 = m_ldp32(m, m_ldp32(m, m_ldp32(m, x19 + 8u) + 0x48u) + 0x68u);
            if (w8_chk != 0u) {
                c->x[0] = (uint64_t)act_ref;
                c->x[1] = (uint64_t)id_va;
                c->x[2] = 0ull;
                t39_call_hle(c, hle_game_0103fe00, 0x0103fe00ull, 0x01c8d084ull);
                uint64_t aptr = m_ld64(m, act_ref);
                if (aptr != 0ull && m_ld8(m, act_ref + 8u) != 0u && m_ld8(m, act_ref + 0xau) != 0u) {
                    uint64_t a68 = m_ld64(m, (uint32_t)aptr + 0x68u);
                    if (a68 != 0ull) {
                        float dx = m_ldf32(m, p68 + 0x278u) - m_ldf32(m, (uint32_t)a68 + 0x278u);
                        float dz = m_ldf32(m, p68 + 0x280u) - m_ldf32(m, (uint32_t)a68 + 0x280u);
                        s8 = t39_sqrtf_exact(c, (dx * dx) + (dz * dz), 0x01c8d0d8ull);
                    }
                }
                c->x[0] = (uint64_t)act_ref;
                t39_call(c, 0x01040040ull, 0x01c8d0e4ull);
                px = m_ldf32(m, x24 + 0xcu);
            }
            float dx2 = m_ldf32(m, p68 + 0x278u) - px;
            float dz2 = m_ldf32(m, p68 + 0x280u) - m_ldf32(m, x24 + 0x14u);
            float d2  = t39_sqrtf_exact(c, (dx2 * dx2) + (dz2 * dz2), 0x01c8d18cull);
            if (d2 < s8) {
                m_st32(m, id_va, m_ld32(m, m_ldp32(m, 0x042d1c88u)));
            }
        }
    }

    uint32_t final_id = m_ld32(m, id_va);
    if (final_id == 0u) {
        int32_t timer = (int32_t)m_ld32(m, x24 + 0x78u) - 1;
        if (timer >= 0) {
            m_st32(m, x24 + 0x78u, (uint32_t)timer);
            if (timer != 0) {
                c->sp = saved_sp;
                return;
            }
        }
        m_st32(m, x24 + 8u, 0u);
        uint32_t empty_str = m_ldp32(m, 0x042d07a8u);
        t39_safestr_copy_via_tmp(c, sp32 + 8u, empty_str, x24,
                                 0x01c8d1e0ull, 0x01c8d204ull, 0x01c8d220ull,
                                 0x01c8d58cull, 0x01c8d5a4ull, 0x01c8d5c0ull, 0x01c8d644ull);
        c->sp = saved_sp;
        return;
    }

    uint32_t cur_id = m_ld32(m, x24 + 8u);
    if (cur_id == 0u || cur_id == final_id) {
        m_st32(m, x24 + 8u, final_id);
        m_st32(m, x24 + 0x78u, 0x1eu);
        t39_safestr_copy_via_tmp(c, sp32 + 0xb8u, str1_obj, x24,
                                 0x01c8d384ull, 0x01c8d3a0ull, 0x01c8d3bcull,
                                 0x01c8d4d8ull, 0x01c8d4f0ull, 0x01c8d50cull, 0x01c8d734ull);
    } else {
        int32_t timer = (int32_t)m_ld32(m, x24 + 0x78u) - 1;
        if (timer >= 0) {
            m_st32(m, x24 + 0x78u, (uint32_t)timer);
            if (timer != 0) {
                c->sp = saved_sp;
                return;
            }
        }
        m_st32(m, x24 + 8u, final_id);
        t39_safestr_copy_via_tmp(c, sp32 + 0x60u, str1_obj, x24,
                                 0x01c8d2ccull, 0x01c8d2e8ull, 0x01c8d304ull,
                                 0x01c8d67cull, 0x01c8d694ull, 0x01c8d6b0ull, 0x01c8d734ull);
    }

    m_st8(m, x24 + 0x7du, (uint8_t)w22);
    m_st8(m, x24 + 0x7cu, (uint8_t)(w25 & 1u));
    c->sp = saved_sp;
}

// 33. 0x01c8e3b0 (41 insns): Clear Npc look-at priority bit + recompute active slot
ACNH_HOT void hle_game_01c8e3b0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t w1 = (uint32_t)c->x[1];
    uint8_t  b  = (uint8_t)(m_ld8(m, x0 + 0x290u) & ~(1u << (w1 & 31u)));
    m_st8(m, x0 + 0x290u, b);

    uint32_t p = 0u;
    if ((b & 0x10u) != 0u)      p = 4u;
    else if ((b & 0x08u) != 0u) p = 3u;
    else if ((b & 0x04u) != 0u) p = 2u;
    else if ((b & 0x02u) != 0u) p = 1u;
    m_st32(m, x0 + 0x294u, p);
}

// 34. 0x01c8a750 (2 insns): Npc look-at state 0 handler -> 0x017d6c90
ACNH_HOT void hle_game_01c8a750(Cpu *c) {
    c->x[0] = m_ld64(c->mem, (uint32_t)c->x[0] + 8u);
    t39_tailcall(c, 0x017d6c90ull);
}

// Shared helper for Npc look-at state 1 (0x01c8a760, w1=1) and state 2 (0x01c8a880, w1=0)
static void t39_npc_look_state12(Cpu *c, uint32_t w1_arg, uint64_t lr_cd10,
                                 uint64_t lr_c20, uint64_t lr_c30a, uint64_t lr_c50,
                                 uint64_t lr_c40, uint64_t lr_c30b) {
    uint8_t *m        = c->mem;
    uint32_t x19      = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp32;

    uint32_t slot = m_ld32(m, x19 + 0x294u);
    uint32_t x21  = (slot < 5u) ? (x19 + 0x10u + slot * 0x80u) : (x19 + 0x10u);

    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)w1_arg;
    t39_call_hle(c, hle_game_01c8cd10, 0x01c8cd10ull, lr_cd10);

    uint32_t id = m_ld32(m, x21 + 8u);
    if (id != 0u) {
        if (m_ld8(m, x21 + 0x7du) != 0u) {
            m_st64(m, sp32,      m_ld64(m, 0x042d0668u) + 0x10ull);
            m_st64(m, sp32 + 8u, 0x039762e6ull);
            c->x[0] = m_ld64(m, x19 + 8u);
            c->x[1] = (uint64_t)sp32;
            t39_call(c, 0x017d6c20ull, lr_c20);
        } else {
            c->x[0] = m_ld64(m, x19 + 8u);
            t39_call(c, 0x017d6c30ull, lr_c30a);
        }
        c->x[0] = m_ld64(m, x19 + 8u);
        c->x[1] = (uint64_t)m_ld32(m, x21 + 8u);
        if (m_ld8(m, x21 + 0x7cu) != 0u) {
            t39_call(c, 0x017d6c50ull, lr_c50);
        } else {
            c->x[2] = (uint64_t)(x21 + 0x18u);
            t39_call(c, 0x017d6c40ull, lr_c40);
        }
        c->sp = saved_sp;
        return;
    }

    float px = m_ldf32(m, x21 + 0xcu);
    float py = m_ldf32(m, x21 + 0x10u);
    float pz = m_ldf32(m, x21 + 0x14u);
    if (px == 0.0f && py == 0.0f && pz == 0.0f) {
        c->x[0] = m_ld64(m, x19 + 8u);
        c->sp   = saved_sp;
        t39_tailcall(c, 0x017d6c90ull);
        return;
    }

    c->x[0] = m_ld64(m, x19 + 8u);
    t39_call(c, 0x017d6c30ull, lr_c30b);
    c->x[0] = m_ld64(m, x19 + 8u);
    c->x[1] = (uint64_t)(x21 + 0xcu);
    c->sp   = saved_sp;
    t39_tailcall(c, 0x017d6c60ull);
}

// 35. 0x01c8a760 (69 insns): Npc look-at state 1 handler
ACNH_HOT void hle_game_01c8a760(Cpu *c) {
    t39_npc_look_state12(c, 1u, 0x01c8a794ull, 0x01c8a7c8ull, 0x01c8a824ull,
                         0x01c8a7dcull, 0x01c8a83cull, 0x01c8a858ull);
}

// 36. 0x01c8a880 (69 insns): Npc look-at state 2 handler
ACNH_HOT void hle_game_01c8a880(Cpu *c) {
    t39_npc_look_state12(c, 0u, 0x01c8a8b4ull, 0x01c8a8e8ull, 0x01c8a944ull,
                         0x01c8a8fcull, 0x01c8a95cull, 0x01c8a978ull);
}

// 37. 0x01c8b1f0 (15 insns): Npc look-at state 4 handler
ACNH_HOT void hle_game_01c8b1f0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0   = (uint32_t)c->x[0];
    uint32_t slot = m_ld32(m, x0 + 0x294u);
    uint32_t x8   = (slot < 5u) ? (x0 + 0x10u + slot * 0x80u) : (x0 + 0x10u);
    uint32_t w1   = m_ld32(m, x8 + 8u);
    c->x[0] = m_ld64(m, x0 + 8u);
    if (w1 == 0u) {
        t39_tailcall(c, 0x017d6c90ull);
        return;
    }
    c->x[1] = (uint64_t)w1;
    if (m_ld8(m, x8 + 0x7cu) != 0u) {
        t39_tailcall(c, 0x017d6c50ull);
    } else {
        c->x[2] = (uint64_t)(x8 + 0x18u);
        t39_tailcall(c, 0x017d6c40ull);
    }
}


// ============================================================================
// SECTION C: Top Live-X-Ray JQ/Render Hot Callees + Direct NVN Bridge (13 PCs)
// ============================================================================

// 38. 0x02ab4980 (85 insns, HOT 0.72% pc): ModelScene::applyRenderBuffer switch dispatcher
ACNH_HOT void hle_game_02ab4980(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];

    if ((m_ld8(m, x0 + 0xaa4u) & 0x10u) != 0u && m_ld64(m, x0 + 0x230u) != 0ull) {
        return;
    }
    if (m_ld32(m, x19 + 4u) != 0u) {
        return;
    }
    uint64_t x8 = m_ld64(m, x0 + 0xce0u);
    if (x8 == 0ull) {
        return;
    }

    uint8_t  w10 = m_ld8(m, x0 + 0xd49u);
    uint32_t w9  = m_ld32(m, x19);
    uint64_t d48 = (uint64_t)(uint32_t)(int32_t)(int8_t)m_ld8(m, x0 + 0xd48u);

    if ((w10 & 8u) != 0u) {
        if (w9 != 2u) return;
        c->x[0] = x8;
        c->x[1] = m_ld64(m, x19 + 0x50u);
        c->x[2] = d48;
        t39_call_hle(c, hle_game_02af14d0, 0x02af14d0ull, 0x02ab4a14ull);
        c->x[0] = (uint64_t)x19;
        c->x[1] = m_ld64(m, x19 + 0x50u);
        t39_tailcall(c, 0x02a2b7d0ull);
        return;
    }

    switch (w9) {
    case 0u: {
        uint64_t x3;
        if (m_ld8(m, x0 + 0x202u) != 0u) {
            x3 = (uint64_t)(x0 + 0x380u);
        } else {
            x3 = m_ld64(m, x19 + 0x18u);
            if (x3 == 0ull) {
                x3 = m_ld64(m, x19 + 0x10u);
            }
        }
        c->x[0] = x8;
        c->x[1] = m_ld64(m, x19 + 0x50u);
        c->x[2] = d48;
        c->x[3] = x3;
        t39_tailcall_hle(c, hle_game_02af13a0, 0x02af13a0ull);
        return;
    }
    case 1u:
        c->x[0] = x8;
        c->x[1] = d48;
        t39_tailcall_hle(c, hle_game_02af1420, 0x02af1420ull);
        return;
    case 2u:
        c->x[0] = x8;
        c->x[1] = m_ld64(m, x19 + 0x50u);
        c->x[2] = d48;
        t39_tailcall_hle(c, hle_game_02af14d0, 0x02af14d0ull);
        return;
    case 4u:
        c->x[0] = x8;
        c->x[1] = m_ld64(m, x19 + 0x50u);
        c->x[2] = d48;
        t39_tailcall_hle(c, hle_game_02af1670, 0x02af1670ull);
        return;
    case 5u:
        c->x[0] = x8;
        c->x[1] = m_ld64(m, x19 + 0x50u);
        c->x[2] = d48;
        t39_tailcall_hle(c, hle_game_02af2190, 0x02af2190ull);
        return;
    case 7u:
        c->x[0] = x8;
        c->x[1] = m_ld64(m, x19 + 0x50u);
        c->x[2] = d48;
        t39_tailcall_hle(c, hle_game_02af2670, 0x02af2670ull);
        return;
    case 9u:
        c->x[0] = x8;
        c->x[1] = m_ld64(m, x19 + 0x50u);
        c->x[2] = d48;
        t39_call_hle(c, hle_game_02af2bb0, 0x02af2bb0ull, 0x02ab4aacull);
        c->x[0] = (uint64_t)x19;
        c->x[1] = m_ld64(m, x19 + 0x50u);
        t39_tailcall(c, 0x02a2b7d0ull);
        return;
    default:
        return;
    }
}

// 39. 0x02af1420 (43 insns, HOT 1.26% incl): ModelSceneEnv pass 1 view prepare
ACNH_HOT void hle_game_02af1420(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w1  = (uint32_t)c->x[1];

    uint32_t base = m_ldp32(m, x19 + 0x110u);
    uint32_t cnt  = m_ld32(m, x19 + 0x108u);
    uint32_t x20  = (cnt > w1) ? (uint32_t)((int64_t)base + (int64_t)(int32_t)w1 * 0x430LL) : base;
    if ((m_ld8(m, x20 + 0x3c8u) & 1u) == 0u) return;

    int32_t n = (int32_t)m_ld32(m, x19 + 0x120u);
    if (n != 0) {
        uint32_t arr = m_ldp32(m, x19 + 0x128u);
        uint32_t un  = (uint32_t)n;
        for (uint32_t i = 0u; i < un; i++) {
            uint64_t obj = m_ld64(m, arr + i * 8u);
            uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x28u);
            c->x[0] = obj;
            c->x[1] = (uint64_t)x20;
            t39_call(c, vfn, 0x02af1478ull);
        }
    }

    c->x[0] = (uint64_t)x20;
    c->x[1] = (uint64_t)((m_ld32(m, x19 + 0x55e0u) >> 2) & 1u);
    t39_call(c, 0x02aded70ull, 0x02af1494ull);

    uint64_t cb = m_ld64(m, x19 + 0x55d8u);
    if (cb != 0ull) {
        uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)cb) + 0x70u);
        c->x[0] = cb;
        c->x[1] = (uint64_t)x20;
        c->x[2] = (uint64_t)x19;
        t39_tailcall(c, vfn);
    }
}

// 40. 0x02af13a0 (30 insns): ModelSceneEnv pass 0 view begin
ACNH_HOT void hle_game_02af13a0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint64_t x1  = c->x[1];
    uint32_t w2  = (uint32_t)c->x[2];
    uint64_t x3  = c->x[3];

    uint32_t base = m_ldp32(m, x20 + 0x110u);
    uint32_t cnt  = m_ld32(m, x20 + 0x108u);
    uint32_t x19  = (cnt > w2) ? (uint32_t)((int64_t)base + (int64_t)(int32_t)w2 * 0x430LL) : base;
    if ((m_ld8(m, x19 + 0x3c8u) & 2u) == 0u) return;

    uint32_t x21 = x20 + 0x3220u;
    c->x[0] = (uint64_t)x21;
    c->x[1] = x1;
    c->x[2] = (uint64_t)x19;
    c->x[3] = x3;
    t39_call(c, 0x02afeb80ull, 0x02af13e8ull);

    uint64_t p = m_ld64(m, x20 + 0x4f30u);
    if (p != 0ull) {
        c->x[0] = p;
        c->x[1] = (uint64_t)x19;
        c->x[2] = (uint64_t)x21;
        t39_tailcall(c, 0x02b09c50ull);
    }
}

// Helper for 0x02af2190: draw bucket call to 0x02b08c70
static void t39_02af2190_draw_bucket(Cpu *c, uint32_t sp32, uint32_t x20, uint64_t x19,
                                     uint64_t str_va, uint32_t w3, uint32_t mask, uint64_t lr) {
    uint8_t *m = c->mem;
    m_st64(m, sp32 + 0x20u, m_ld64(m, 0x042d0668u) + 0x10ull);
    m_st64(m, sp32 + 0x28u, str_va);
    m_st32(m, sp32 + 0x18u, mask);
    m_st32(m, sp32 + 0x00u, 0x40u);
    m_st32(m, sp32 + 0x08u, 0xffffu);

    c->x[0] = (uint64_t)x20;
    c->x[1] = x19;
    c->x[2] = (uint64_t)(sp32 + 0x20u);
    c->x[3] = (uint64_t)w3;
    c->x[4] = (uint64_t)(sp32 + 0x18u);
    c->x[5] = 0ull;
    c->x[6] = 0ull;
    c->x[7] = 0ull;
    t39_call_hle(c, hle_game_02b08c70, 0x02b08c70ull, lr);
}

static uint32_t t39_02af2190_entry2558(const uint8_t *m, uint32_t x23, uint32_t idx) {
    uint32_t arr = m_ldp32(m, x23 + 0x10u);
    uint32_t cnt = m_ld32(m, x23 + 8u);
    return (cnt > idx) ? (arr + idx * 0x2558u) : arr;
}

// 41. 0x02af2190 (252 insns): ModelSceneEnv pass 5 transparent/shadow draw
ACNH_HOT void hle_game_02af2190(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t x21      = (uint32_t)c->x[0];
    uint64_t x19      = c->x[1];
    uint32_t w22      = (uint32_t)c->x[2];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x90ull);
    c->sp = (uint64_t)sp32;

    uint32_t base = m_ldp32(m, x21 + 0x110u);
    uint32_t cnt  = m_ld32(m, x21 + 0x108u);
    uint32_t x20  = (cnt > w22) ? (uint32_t)((int64_t)base + (int64_t)(int32_t)w22 * 0x430LL) : base;
    if ((m_ld8(m, x20 + 0x3c8u) & 1u) == 0u) {
        c->sp = saved_sp;
        return;
    }

    uint32_t x23 = m_ldp32(m, x21 + 0x3468u);
    uint32_t x24 = x21 + 0x3220u;

    c->x[0] = (uint64_t)x20;
    c->x[1] = x19;
    t39_call(c, 0x02adf330ull, 0x02af21f0ull);

    uint32_t b8 = m_ld8(m, x20 + 8u);
    if ((m_ld8(m, t39_02af2190_entry2558(m, x23, b8) + 6u) & 0x10u) != 0u) {
        m_st64(m, sp32 + 0x20u, m_ld64(m, 0x042d0668u) + 0x10ull);
        m_st64(m, sp32 + 0x28u, 0x03931805ull);
        c->x[0] = (uint64_t)x24;
        c->x[1] = x19;
        c->x[2] = (uint64_t)x20;
        c->x[3] = (uint64_t)(sp32 + 0x20u);
        t39_call(c, 0x02b00460ull, 0x02af2240ull);
        b8 = m_ld8(m, x20 + 8u);
    }

    uint64_t cb0 = m_ld64(m, x21 + 0x55d8u);
    if (cb0 != 0ull) {
        uint32_t arr  = m_ldp32(m, x21 + 0x110u);
        uint32_t x4   = (m_ld32(m, x21 + 0x108u) > b8) ? (arr + b8 * 0x430u) : arr;
        uint64_t vfn  = m_ld64(m, m_ldp32(m, (uint32_t)cb0) + 0x48u);
        c->x[0] = cb0;
        c->x[1] = x19;
        c->x[2] = 0ull;
        c->x[3] = (uint64_t)x21;
        c->x[4] = (uint64_t)x4;
        t39_call(c, vfn, 0x02af2278ull);
        b8 = m_ld8(m, x20 + 8u);
    }

    if ((m_ld8(m, t39_02af2190_entry2558(m, x23, b8) + 6u) & 0x10u) != 0u) {
        uint32_t p118 = m_ldp32(m, x21 + 0x118u);
        if (m_ld8(m, p118 + 0x630u) != 0u) {
            c->x[0] = (uint64_t)(x21 + 0x2f30u);
            c->x[1] = x19;
            c->x[2] = (uint64_t)x20;
            c->x[3] = (uint64_t)x23;
            t39_call(c, 0x02b198d0ull, 0x02af22bcull);
            p118 = m_ldp32(m, x21 + 0x118u);
        }
        if (m_ld8(m, p118 + 0x7b0u) != 0u) {
            t39_02af2190_draw_bucket(c, sp32, x20, x19, 0x0393cea6ull, 0u, 0x100u, 0x02af231cull);
            t39_02af2190_draw_bucket(c, sp32, x20, x19, 0x039a3f32ull, 1u, 0x400u, 0x02af235cull);
        }
        c->x[0] = (uint64_t)x20;
        c->x[1] = x19;
        c->x[2] = (uint64_t)x23;
        c->x[3] = 4ull;
        c->x[4] = 0ull;
        c->x[5] = 0ull;
        c->x[6] = 0ull;
        t39_call(c, 0x02b08d40ull, 0x02af237cull);

        if (m_ld8(m, m_ldp32(m, x21 + 0x118u) + 0x630u) != 0u) {
            c->x[0] = (uint64_t)(x21 + 0x2f30u);
            c->x[1] = (uint64_t)m_ld8(m, x20 + 8u);
            t39_call(c, 0x02b199f0ull, 0x02af2398ull);
        }
    }

    uint64_t cb1 = m_ld64(m, x21 + 0x55d8u);
    if (cb1 != 0ull) {
        uint32_t b8b  = m_ld8(m, x20 + 8u);
        uint32_t arr  = m_ldp32(m, x21 + 0x110u);
        uint32_t x4   = (m_ld32(m, x21 + 0x108u) > b8b) ? (arr + b8b * 0x430u) : arr;
        uint64_t vfn  = m_ld64(m, m_ldp32(m, (uint32_t)cb1) + 0x48u);
        c->x[0] = cb1;
        c->x[1] = x19;
        c->x[2] = 1ull;
        c->x[3] = (uint64_t)x21;
        c->x[4] = (uint64_t)x4;
        t39_call(c, vfn, 0x02af23d0ull);
    }

    if (m_ld8(m, m_ldp32(m, x21 + 0x118u) + 0x7d0u) != 0u) {
        t39_02af2190_draw_bucket(c, sp32, x20, x19, 0x0395398eull, 1u, 0x20000000u, 0x02af2430ull);
    }

    uint32_t b8c = m_ld8(m, x20 + 8u);
    if ((m_ld8(m, t39_02af2190_entry2558(m, x23, b8c) + 6u) & 8u) != 0u) {
        m_st64(m, sp32 + 0x20u, m_ld64(m, 0x042d0668u) + 0x10ull);
        m_st64(m, sp32 + 0x28u, 0x039b83deull);
        c->x[0] = (uint64_t)x24;
        c->x[1] = x19;
        c->x[2] = (uint64_t)x20;
        c->x[3] = (uint64_t)(sp32 + 0x20u);
        t39_call(c, 0x02b00460ull, 0x02af2480ull);
    }

    uint32_t p118b = m_ldp32(m, x21 + 0x118u);
    if (m_ld8(m, p118b + 0x7f0u) != 0u) {
        t39_02af2190_draw_bucket(c, sp32, x20, x19, 0x039a3f42ull, 0u, 8u, 0x02af24e0ull);
        t39_02af2190_draw_bucket(c, sp32, x20, x19, 0x0397de98ull, 1u, 3u, 0x02af2520ull);
        p118b = m_ldp32(m, x21 + 0x118u);
    }
    if (m_ld32(m, p118b + 0x11e0u) == 0u) {
        c->x[0] = (uint64_t)x21;
        c->x[1] = x19;
        c->x[2] = (uint64_t)w22;
        t39_call_hle(c, hle_game_02af2580, 0x02af2580ull, 0x02af253cull);
    }

    c->x[0] = (uint64_t)(x21 + 0x15f8u);
    c->x[1] = x19;
    c->x[2] = (uint64_t)x20;
    c->x[3] = (uint64_t)x23;
    t39_call(c, 0x02b26530ull, 0x02af2554ull);

    c->x[0] = (uint64_t)x20;
    c->x[1] = x19;
    t39_call(c, 0x02adf330ull, 0x02af2560ull);
    c->sp = saved_sp;
}

// 42. 0x02af2bb0 (123 insns): ModelSceneEnv pass 9 view finalize
ACNH_HOT void hle_game_02af2bb0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t x20 = c->x[1];
    uint32_t w22 = (uint32_t)c->x[2];

    uint32_t base = m_ldp32(m, x19 + 0x110u);
    uint32_t cnt  = m_ld32(m, x19 + 0x108u);
    uint32_t x21  = (cnt > w22) ? (uint32_t)((int64_t)base + (int64_t)(int32_t)w22 * 0x430LL) : base;
    if ((m_ld8(m, x21 + 0x3c8u) & 1u) == 0u) return;

    uint64_t cb0 = m_ld64(m, x19 + 0x55d8u);
    if (cb0 != 0ull) {
        uint32_t b8  = m_ld8(m, x21 + 8u);
        uint32_t x4  = (cnt > b8) ? (base + b8 * 0x430u) : base;
        uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)cb0) + 0x58u);
        c->x[0] = cb0;
        c->x[1] = x20;
        c->x[2] = 0ull;
        c->x[3] = (uint64_t)x19;
        c->x[4] = (uint64_t)x4;
        t39_call(c, vfn, 0x02af2c24ull);
    }

    uint64_t p4f30 = m_ld64(m, x19 + 0x4f30u);
    if (p4f30 != 0ull) {
        c->x[0] = p4f30;
        c->x[1] = x20;
        c->x[2] = (uint64_t)x21;
        c->x[3] = m_ld64(m, x19 + 0x3468u);
        t39_call(c, 0x02b0a570ull, 0x02af2c3cull);

        c->x[0] = m_ld64(m, x19 + 0x4f30u);
        c->x[1] = x20;
        c->x[2] = (uint64_t)x21;
        c->x[3] = m_ld64(m, x19 + 0x3468u);
        t39_call(c, 0x02b0a5c0ull, 0x02af2c50ull);
    }

    uint32_t b8  = m_ld8(m, x21 + 8u);
    uint32_t arr = m_ldp32(m, x19 + 0x110u);
    uint32_t x23 = (m_ld32(m, x19 + 0x108u) > b8) ? (arr + b8 * 0x430u) : arr;
    if ((m_ld8(m, x23 + 0x3c8u) & 8u) != 0u) {
        c->x[0] = (uint64_t)(x19 + 0x15f8u);
        c->x[1] = x20;
        c->x[2] = (uint64_t)x23;
        c->x[3] = 1ull;
        t39_call(c, 0x02b26d20ull, 0x02af2c8cull);

        uint32_t x24 = x19 + 0x46f8u;
        c->x[0] = (uint64_t)x24;
        c->x[1] = (uint64_t)x23;
        t39_call(c, 0x02b1dba0ull, 0x02af2ca0ull);
        c->x[0] = (uint64_t)x24;
        c->x[1] = (uint64_t)x23;
        t39_call(c, 0x02b1dc80ull, 0x02af2cacull);
        c->x[0] = (uint64_t)x24;
        c->x[1] = (uint64_t)x23;
        t39_call(c, 0x02b1eb80ull, 0x02af2cb8ull);

        c->x[0] = (uint64_t)(x19 + 0x2f30u);
        c->x[1] = (uint64_t)m_ld8(m, x23 + 8u);
        t39_call(c, 0x02b19c30ull, 0x02af2cc8ull);
        m_st8(m, x23 + 0x3c8u, (uint8_t)(m_ld8(m, x23 + 0x3c8u) & ~8u));
    }

    c->x[0] = (uint64_t)(x19 + 0x3220u);
    c->x[1] = x20;
    c->x[2] = (uint64_t)x21;
    c->x[3] = (uint64_t)(x19 + 0x2c48u);
    c->x[4] = (uint64_t)((m_ld32(m, x19 + 0x55e4u) >> 3) & 1u);
    t39_call(c, 0x02b00510ull, 0x02af2cfcull);

    c->x[0] = m_ld64(m, x19 + 0x3468u);
    c->x[1] = (uint64_t)w22;
    c->x[2] = 0xffffffffull;
    t39_call(c, 0x02b47050ull, 0x02af2d0cull);

    uint32_t x8 = m_ldp32(m, x21 + 0x3d8u);
    m_st64(m, x8 + 0x12cu, m_ld64(m, x8 + 0x120u));
    m_st32(m, x8 + 0x134u, m_ld32(m, x8 + 0x128u));
    uint32_t x8b = m_ldp32(m, x21 + 0x3d8u);
    for (uint32_t off = 0u; off < 0x30u; off += 8u) {
        m_st64(m, x8b + 0xb0u + off, m_ld64(m, x8b + 0x80u + off));
    }

    uint64_t cb1 = m_ld64(m, x19 + 0x55d8u);
    if (cb1 != 0ull) {
        uint32_t b8b  = m_ld8(m, x21 + 8u);
        uint32_t arr2 = m_ldp32(m, x19 + 0x110u);
        uint32_t x4   = (m_ld32(m, x19 + 0x108u) > b8b) ? (arr2 + b8b * 0x430u) : arr2;
        uint64_t vfn  = m_ld64(m, m_ldp32(m, (uint32_t)cb1) + 0x58u);
        c->x[0] = cb1;
        c->x[1] = x20;
        c->x[2] = 1ull;
        c->x[3] = (uint64_t)x19;
        c->x[4] = (uint64_t)x4;
        t39_tailcall(c, vfn);
    }
}

// 42b. 0x029cca10 (17 insns): DisplayList::releaseCmdBuf (direct NVN Finalize + safe atomic sub 1)
ACNH_HOT void hle_game_029cca10(Cpu *c) {
    uint32_t x19 = (uint32_t)c->x[0];
    c->x[0] = c->x[1];
    T39_CALL_NVN(c, 0x043186c0u, nvnCommandBufferFinalize, 0x029cca34ull);
    uint32_t addr = x19 + 0x644u;
#ifdef GAME_HOT_HLE_STANDALONE
    uint32_t v = m_ld32(c->mem, addr) - 1u;
    m_st32(c->mem, addr, v);
#else
    // Out-of-line ldx32/stx32 from runtime/core/cpu_atomics.c (ZERO inline lwarx/stwcx. in this TU).
    uint32_t val;
    do {
        val = (uint32_t)ldx32(c, (uint64_t)addr) - 1u;
    } while (stx32(c, (uint64_t)addr, (uint64_t)val) != 0u);
#endif
}

// 43. 0x029cdee0 (46 insns, HOT 0.60% self): DisplayList::endDisplayList (3x direct NVN C calls)
#ifndef GAME_HOT_HLE_STANDALONE
static uint32_t s_t39_dlmgr_got_slot = 0u;
#endif

ACNH_HOT void hle_game_029cdee0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t x20 = m_ld64(m, m_ldp32(m, x19 + 0x30u) + 0xc0u);

    c->x[0] = x20;
#if !defined(GAME_HOT_HLE_STANDALONE) && defined(__WIIU__)
    {
        uint32_t slot = t39_nvn_resolve_slot(m, 0x04318730u, &s_t39_slot_nvnCommandBufferEndRecording);
        uint32_t lo   = m_ld32(m, slot);
        uint32_t hi   = m_ld32(m, slot + 4u);
        if (__builtin_expect(s_t39_va_nvnCommandBufferEndRecording != 0u &&
                             lo == s_t39_va_nvnCommandBufferEndRecording && hi == 0u, 1)) {
            hle_nvnCommandBufferEndRecording(c);
        } else {
            t39_call(c, ((uint64_t)hi << 32) | (uint64_t)lo, 0x029cdf0cull);
        }
    }
#else
    T39_CALL_NVN(c, 0x04318730u, nvnCommandBufferEndRecording, 0x029cdf0cull);
#endif
    m_st64(m, x19 + 0x250u, c->x[0]);

    c->x[0] = x20;
#if !defined(GAME_HOT_HLE_STANDALONE) && defined(__WIIU__)
    {
        uint32_t slot = t39_nvn_resolve_slot(m, 0x04318718u, &s_t39_slot_nvnCommandBufferGetControlMemoryUsed);
        uint32_t lo   = m_ld32(m, slot);
        uint32_t hi   = m_ld32(m, slot + 4u);
        if (__builtin_expect(s_t39_va_nvnCommandBufferGetControlMemoryUsed != 0u &&
                             lo == s_t39_va_nvnCommandBufferGetControlMemoryUsed && hi == 0u, 1)) {
            c->x[0] = 0ull; // cmdbuf.c:2757 always returns 0 when unhooked!
        } else {
            t39_call(c, ((uint64_t)hi << 32) | (uint64_t)lo, 0x029cdf24ull);
        }
    }
#else
    T39_CALL_NVN(c, 0x04318718u, nvnCommandBufferGetControlMemoryUsed, 0x029cdf24ull);
#endif
    uint32_t ctrl_used = (uint32_t)c->x[0];
    m_st32(m, x19 + 0x24cu, ctrl_used);

    c->x[0] = x20;
    T39_CALL_NVN(c, 0x04318700u, nvnCommandBufferGetCommandMemoryUsed, 0x029cdf3cull);
    uint64_t cmd_used = c->x[0];

    uint8_t flg = m_ld8(m, x19 + 0x258u);
    if (cmd_used != 0ull || ctrl_used != 0u) {
        flg = (uint8_t)(flg | 1u);
    } else {
        flg = (uint8_t)(flg & 0xfeu);
    }
    m_st8(m, x19 + 0x258u, flg);
    m_st32(m, x19 + 0x24u, (uint32_t)cmd_used);

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q5 (A3): Inline 17-insn 0x029cca10 (DisplayList::releaseCmdBuf) + cached GOT slot!
    {
        uint32_t dlmgr_slot = t39_nvn_resolve_slot(m, 0x0430dda0u, &s_t39_dlmgr_got_slot);
        uint32_t mgr        = m_ldp32(m, dlmgr_slot);
        c->x[0] = x20;
        T39_CALL_NVN(c, 0x043186c0u, nvnCommandBufferFinalize, 0x029cca34ull);
        uint32_t addr = mgr + 0x644u;
        uint32_t val;
        do {
            val = (uint32_t)ldx32(c, (uint64_t)addr) - 1u;
        } while (stx32(c, (uint64_t)addr, (uint64_t)val) != 0u);
    }
#else
    c->x[0] = m_ld64(m, m_ldp32(m, 0x0430dda0u));
    c->x[1] = x20;
    t39_call_hle(c, hle_game_029cca10, 0x029cca10ull, 0x029cdf6cull);
#endif

    uint8_t flg2 = m_ld8(m, x19 + 0x258u);
    m_st8(m, x19 + 0x258u, (uint8_t)((flg2 & ~4u) | 2u));
    c->x[0] = (uint64_t)m_ld32(m, x19 + 0x24u);
}

// 44. 0x029c4910 (2 insns, HOT 0.49% pc): Getter [x0 + 0x7c]
ACNH_HOT void hle_game_029c4910(Cpu *c) {
    c->x[0] = (uint64_t)m_ld32(c->mem, (uint32_t)c->x[0] + 0x7cu);
}

// 45. 0x029a30d0 (2 insns, HOT 0.49% pc): Getter [x0 + 0x100]
ACNH_HOT ACNH_HOT_O3 void hle_game_029a30d0(Cpu *c) {
    c->x[0] = (uint64_t)m_ld32(c->mem, (uint32_t)c->x[0] + 0x100u);
}

// Fast-path agl::UniformBlock vfn+0x20 (almost always 0x029c4910: ldr w0, [x0, #0x7c]).
ACNH_ALWAYS_INLINE uint32_t t39_call_ubo_vfn20(Cpu *c, uint32_t x19, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint64_t vfn = m_ld64(m, m_ldp32(m, x19) + 0x20u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(vfn == 0x029c4910ull, 1)) {
        uint32_t v = m_ld32(m, x19 + 0x7cu);
        c->x[0] = (uint64_t)v;
        return v;
    }
#endif
    c->x[0] = (uint64_t)x19;
    t39_call(c, vfn, ret_lr);
    return (uint32_t)c->x[0];
}

// Helper for 0x02adedf0: 2x vfn_20(x19) + UBO slot write via 0x029daa30
static void t39_02adedf0_write_ubo(Cpu *c, uint32_t x27, uint32_t x19, uint32_t slot,
                                   uint32_t src_va, uint32_t count,
                                   uint64_t lr1, uint64_t lr2, uint64_t lr3) {
    const uint8_t *m = c->mem;
    uint64_t ubo_ptr = m_ld64(m, x27 + 0x3a0u);
    (void)t39_call_ubo_vfn20(c, x19, lr1);
    (void)t39_call_ubo_vfn20(c, x19, lr2);
    c->x[0] = (uint64_t)x19;
    c->x[1] = ubo_ptr;
    c->x[2] = (uint64_t)slot;
    c->x[3] = (uint64_t)src_va;
    c->x[4] = 0ull;
    c->x[5] = (uint64_t)count;
    t39_call_hle(c, hle_game_029daa30, 0x029daa30ull, lr3);
}

// 46. 0x02adedf0 (333 insns, HOT 0.36% self): ViewEnv UBO updater (exact NEON fmla -> fmaf)
ACNH_HOT void hle_game_02adedf0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t x20      = (uint32_t)c->x[0];
    uint32_t w21      = (uint32_t)c->x[1];
    uint32_t x25      = (uint32_t)c->x[2];
    uint32_t x24      = (uint32_t)c->x[3];
    uint32_t x23      = (uint32_t)c->x[4];
    uint32_t w5       = (uint32_t)c->x[5];
    uint32_t w22      = (uint32_t)c->x[6];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x100ull);
    c->sp = (uint64_t)sp32;

    uint32_t base = m_ldp32(m, x20 + 0x18u);
    uint32_t cnt  = m_ld32(m, x20 + 0x10u);
    uint32_t x27  = (cnt > w21) ? (uint32_t)((int64_t)base + (int64_t)(int32_t)w21 * 0x410LL) : base;
    if ((m_ld8(m, x27 + 0x409u) & 1u) == 0u && (w5 & 1u) == 0u) {
        c->sp = saved_sp;
        return;
    }

    uint32_t x19 = x27 + 0x390u;
    if ((w22 & 1u) == 0u) {
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)x19;
        c->x[2] = 0ull;
        c->x[3] = 3ull;
        c->x[4] = 0x0bull;
        c->x[5] = 0x0eull;
        c->x[6] = 0xffffffffull;
        c->x[7] = 0ull;
        t39_call_hle(c, hle_game_029da6e0, 0x029da6e0ull, 0x02adee80ull);
    }

    // Exact ARM64 NEON 4x4 * 3x4 matmul using explicit fmaf() matching guest fmul + 2x fmla + fadd
    float b[3][4];
    for (uint32_t k = 0u; k < 3u; k++) {
        for (uint32_t j = 0u; j < 4u; j++) {
            b[k][j] = m_ldf32(m, x25 + k * 16u + j * 4u);
        }
    }
    for (uint32_t r = 0u; r < 4u; r++) {
        float a0 = m_ldf32(m, x24 + r * 16u + 0u);
        float a1 = m_ldf32(m, x24 + r * 16u + 4u);
        float a2 = m_ldf32(m, x24 + r * 16u + 8u);
        float a3 = m_ldf32(m, x24 + r * 16u + 12u);
        for (uint32_t j = 0u; j < 4u; j++) {
            float acc  = b[0][j] * a0;
            acc        = fmaf(b[1][j], a1, acc);
            acc        = fmaf(b[2][j], a2, acc);
            float bias = (j == 3u) ? a3 : 0.0f;
            float out  = bias + acc;
            m_stf32(m, sp32 + 0x30u + r * 16u + j * 4u, out);
        }
    }

    c->x[0] = (uint64_t)sp32;
    c->x[1] = (uint64_t)x25;
    t39_call_hle(c, hle_game_01058f00, 0x01058f00ull, 0x02adef14ull);

    t39_02adedf0_write_ubo(c, x27, x19, 0u, x25,           3u, 0x02adef28ull, 0x02adef38ull, 0x02adef54ull);
    t39_02adedf0_write_ubo(c, x27, x19, 2u, x24,           4u, 0x02adef68ull, 0x02adef78ull, 0x02adef94ull);
    t39_02adedf0_write_ubo(c, x27, x19, 1u, sp32 + 0x30u,  4u, 0x02adefa8ull, 0x02adefb8ull, 0x02adefd4ull);
    t39_02adedf0_write_ubo(c, x27, x19, 3u, sp32,          3u, 0x02adefe8ull, 0x02adeff8ull, 0x02adf014ull);

    float s0  = m_ldf32(m, x23 + 0xe0u);
    float s1  = m_ldf32(m, x23 + 0xe4u);
    float s2  = s0 / s1;
    float s3  = 1.0f - s2;
    float s8  = s1 - s0;
    float s10 = 1.0f / s8;
    m_stf32(m, sp32 + 0x78u, s0);
    m_stf32(m, sp32 + 0x7cu, s1);
    m_stf32(m, sp32 + 0x80u, s2);
    m_stf32(m, sp32 + 0x84u, s3);
    t39_02adedf0_write_ubo(c, x27, x19, 4u, sp32 + 0x78u,  1u, 0x02adf048ull, 0x02adf058ull, 0x02adf074ull);

    float s1b = m_ldf32(m, x23 + 0xecu);
    float s2b = 1.0f / s1b;
    float s0b = s10 * m_ldf32(m, x23 + 0xe0u);
    m_stf32(m, sp32 + 0x78u, s10);
    m_stf32(m, sp32 + 0x7cu, s0b);
    m_stf32(m, sp32 + 0x80u, s1b);
    m_stf32(m, sp32 + 0x84u, s2b);
    t39_02adedf0_write_ubo(c, x27, x19, 5u, sp32 + 0x78u,  1u, 0x02adf0a0ull, 0x02adf0b0ull, 0x02adf0ccull);

    m_stf32(m, sp32 + 0x78u, s8);
    m_st64(m,  sp32 + 0x7cu, 0ull);
    m_st32(m,  sp32 + 0x84u, 0u);
    t39_02adedf0_write_ubo(c, x27, x19, 6u, sp32 + 0x78u,  1u, 0x02adf0ecull, 0x02adf0fcull, 0x02adf118ull);

    float    s0c = m_ldf32(m, x23 + 0xf4u);
    float    s1c = s0c * m_ldf32(m, x23 + 0xecu);
    uint32_t w8c = m_ld32(m, x23 + 0xe8u);
    m_stf32(m, sp32 + 0x78u, s1c);
    m_stf32(m, sp32 + 0x7cu, s0c);
    m_st32(m,  sp32 + 0x80u, w8c);
    m_st32(m,  sp32 + 0x84u, 0u);
    t39_02adedf0_write_ubo(c, x27, x19, 7u, sp32 + 0x78u,  1u, 0x02adf144ull, 0x02adf154ull, 0x02adf170ull);

    if ((w22 & 1u) != 0u) {
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)x19;
        c->x[2] = 0ull;
        c->x[3] = 3ull;
        c->x[4] = 0x0bull;
        c->x[5] = 0x0eull;
        c->x[6] = 0xffffffffull;
        c->x[7] = 0ull;
        t39_call_hle(c, hle_game_029da6e0, 0x029da6e0ull, 0x02adf198ull);
    }

    {
        uint32_t w23_val = m_ld32(m, x20 + 0x3c0u);
        uint64_t ubo_ptr = m_ld64(m, x27 + 0x3a0u);
        (void)t39_call_ubo_vfn20(c, x19, 0x02adf1b0ull);
        (void)t39_call_ubo_vfn20(c, x19, 0x02adf1c0ull);
        m_st32(m, sp32 + 0x78u, w23_val);
        c->x[0] = (uint64_t)x19;
        c->x[1] = ubo_ptr;
        c->x[2] = 0x21ull;
        c->x[3] = (uint64_t)(sp32 + 0x78u);
        c->x[4] = 0ull;
        c->x[5] = 1ull;
        t39_call_hle(c, hle_game_029daa30, 0x029daa30ull, 0x02adf1e0ull);
    }

    if (w21 != 0u) {
        uint32_t x22_dst = m_ldp32(m, x20 + 0x18u) + 0x390u;
        c->x[0] = (uint64_t)x22_dst;
        c->x[1] = (uint64_t)x19;
        c->x[2] = 0x0aull;
        c->x[3] = 0x0aull;
        c->x[4] = 0x0aull;
        c->x[5] = 0x0aull;
        c->x[6] = 0xffffffffull;
        c->x[7] = 0ull;
        t39_call_hle(c, hle_game_029da6e0, 0x029da6e0ull, 0x02adf214ull);

        c->x[0] = (uint64_t)x22_dst;
        c->x[1] = (uint64_t)x19;
        c->x[2] = 0x0full;
        c->x[3] = 0x19ull;
        c->x[4] = 0x0full;
        c->x[5] = 0x19ull;
        c->x[6] = 0xffffffffull;
        c->x[7] = 0ull;
        t39_call_hle(c, hle_game_029da6e0, 0x029da6e0ull, 0x02adf238ull);

        if (w21 == 4u) {
            m_st64(m, sp32 + 0x78u, m_ld64(m, x20 + 0x3b0u));
            m_st32(m, sp32 + 0x80u, m_ld32(m, x20 + 0x3b8u));
            m_st32(m, sp32 + 0x84u, m_ld32(m, x20 + 0x3bcu));
            t39_02adedf0_write_ubo(c, x27, x19, 0x16u, sp32 + 0x78u, 1u,
                                   0x02adf268ull, 0x02adf278ull, 0x02adf294ull);
        }
    }

    uint32_t mul_n = (uint32_t)m_ld16(m, x27 + 0x3cau) * (uint32_t)m_ld8(m, x27 + 0x3c9u);
    uint32_t sz0   = m_ld32(m, x27 + 0x3c0u);
    uint32_t a1    = t39_call_ubo_vfn20(c, x19, 0x02adf2b4ull);
    uint32_t pad   = sz0 + a1 - 1u;
    uint32_t a2    = t39_call_ubo_vfn20(c, x19, 0x02adf2ccull);
    uint32_t algn  = pad & (0u - a2);
    uint32_t off   = mul_n * algn + m_ld32(m, x27 + 0x3a8u);

    m_st32(m, sp32 + 0x78u, off);
    m_st32(m, sp32 + 0x7cu, m_ld32(m, x27 + 0x3acu));
    m_st64(m, sp32 + 0x80u, m_ld64(m, x27 + 0x3b0u));
    m_st64(m, sp32 + 0x88u, m_ld64(m, x27 + 0x3b8u));
    c->x[0] = (uint64_t)(sp32 + 0x78u);
    c->x[1] = (uint64_t)m_ld32(m, x27 + 0x3c0u);
    t39_call_hle(c, hle_game_029c3a70, 0x029c3a70ull, 0x02adf2fcull);

    c->sp = saved_sp;
}

// 47. 0x029d9eb0 (56 insns, HOT 0.18% pc): TextureSampler::updateTexture (2x direct NVN C calls)
ACNH_HOT void hle_game_029d9eb0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t x19      = (uint32_t)c->x[0];
    uint32_t w20      = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)sp32;

    if ((w20 & 0x3eu) != 0u) {
        c->x[0] = m_ld64(m, m_ldp32(m, 0x0430dda0u));
        c->x[1] = (uint64_t)(x19 + 0xa8u);
        c->x[2] = m_ld64(m, x19 + 0xa0u);
        t39_call_hle(c, hle_game_029cae80, 0x029cae80ull, 0x029d9eecull);
        uint16_t slot = (uint16_t)c->x[0];

        if ((int16_t)m_ld16(m, x19 + 0xdau) != -1) {
            c->x[0] = (uint64_t)(x19 + 0xdau);
            t39_call_hle(c, hle_game_029cc690, 0x029cc690ull, 0x029d9ef8ull);
        }
        m_st16(m, x19 + 0xdau, slot);
    }

    if ((w20 & 1u) != 0u) {
        uint8_t b = m_ld8(m, x19 + 0xd8u);
        if ((b & 2u) != 0u) {
            c->x[0] = (uint64_t)(sp32 + 8u);
            T39_CALL_NVN(c, 0x04317c10u, nvnTextureViewSetDefaults, 0x029d9f3cull);

            c->x[0] = (uint64_t)(sp32 + 8u);
            c->x[1] = (uint64_t)m_ld8(m, x19 + 0xd0u);
            c->x[2] = (uint64_t)m_ld8(m, x19 + 0xd1u);
            c->x[3] = (uint64_t)m_ld8(m, x19 + 0xd2u);
            c->x[4] = (uint64_t)m_ld8(m, x19 + 0xd3u);
            T39_CALL_NVN(c, 0x04318218u, nvnTextureViewSetSwizzle, 0x029d9f60ull);

            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)(sp32 + 8u);
            c->x[2] = 0ull;
            t39_call(c, 0x029d7980ull, 0x029d9f70ull);
            m_st8(m, x19 + 0xd8u, (uint8_t)(m_ld8(m, x19 + 0xd8u) | 0x40u));
        } else if ((b & 0x40u) != 0u) {
            c->x[0] = (uint64_t)x19;
            c->x[1] = 0ull;
            c->x[2] = 0ull;
            t39_call(c, 0x029d7980ull, 0x029d9f1cull);
            m_st8(m, x19 + 0xd8u, (uint8_t)(m_ld8(m, x19 + 0xd8u) & ~0x40u));
        }
    }

    c->sp = saved_sp;
}

// 48. 0x02ae39e0 (121 insns, HOT 0.18% self): ModelRenderList draw loop
ACNH_HOT void hle_game_02ae39e0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t x24      = (uint32_t)c->x[0];
    int32_t  w25      = (int32_t)c->x[1];
    uint32_t x22      = (uint32_t)c->x[2];
    uint32_t x23      = (uint32_t)c->x[3];
    uint32_t w21      = (uint32_t)c->x[4];
    uint32_t w5_flg   = (uint32_t)c->x[5];
    uint32_t x19      = (uint32_t)c->x[6];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x90ull);
    c->sp = (uint64_t)sp32;

    m_st64(m, sp32 + 0x10u, (uint64_t)x22);
    m_st64(m, sp32 + 0x18u, 0ull);
    m_st64(m, sp32 + 0x20u, 0ull);
    m_st32(m, sp32 + 0x28u, (uint32_t)w25);
    m_st32(m, sp32 + 0x2cu, 0xffffffffu);

    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)(sp32 + 0x10u);
    t39_call(c, m_ld64(m, m_ldp32(m, x19)), 0x02ae3a40ull);

    if (w25 >= 1) {
        uint32_t n = (uint32_t)w25;
        for (uint32_t i = 0u; i < n; i++) {
            uint32_t x28 = m_ldp32(m, x24 + i * 8u);
            if ((m_ld32(m, x23) & m_ld32(m, x28 + 8u)) == 0u) continue;
            if ((uint32_t)m_ld16(m, x28 + 0x16u) != w21) continue;

            uint32_t b15_2 = (m_ld8(m, x28 + 0x15u) >> 2) & 3u;
            int32_t  cur33 = (int32_t)(int8_t)m_ld8(m, x22 + 0x33u);
            if ((int32_t)b15_2 != cur33) {
                m_st8(m, x22 + 0x33u, (uint8_t)b15_2);
                c->x[0] = (uint64_t)x22;
                t39_call_hle(c, hle_game_02adc100, 0x02adc100ull, 0x02ae3a90ull);
            }

            if (m_ld8(m, x28 + 0x14u) != m_ld8(m, x22 + 0x32u)) {
                c->x[0] = (uint64_t)x22;
                c->x[1] = (uint64_t)(x28 + 0x14u);
                t39_call_hle(c, hle_game_02adc220, 0x02adc220ull, 0x02ae3ad0ull);
            }

            uint64_t x25_obj = m_ld64(m, x28);
            if ((m_ld8(m, x22 + 0x36u) & 1u) != 0u) {
                c->x[0] = (uint64_t)x22;
                c->x[1] = m_ld64(m, m_ldp32(m, (uint32_t)x25_obj + 8u) + 0x20u);
                t39_call_hle(c, hle_game_02adbfb0, 0x02adbfb0ull, 0x02ae3aecull);
            }

            uint8_t  b15 = m_ld8(m, x28 + 0x15u);
            uint32_t w20;
            if ((b15 & 0x80u) != 0u) {
                w20 = 8u;
            } else {
                m_st8(m, x28 + 0x15u, (uint8_t)(b15 | 0x80u));
                w20 = 4u;
            }

            m_st32(m, sp32 + 0x2cu, i);
            m_st64(m, sp32 + 0x18u, x25_obj);
            m_st32(m, sp32 + 0x20u, (m_ld8(m, x28 + 0x15u) >> 4) & 7u);
            m_st32(m, sp32 + 0x24u, 1u);

            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)(sp32 + 0x10u);
            t39_call(c, m_ld64(m, m_ldp32(m, x19)), 0x02ae3b24ull);

            uint32_t sub_idx = (m_ld8(m, x28 + 0x15u) >> 4) & 7u;
            c->x[0] = x25_obj;
            c->x[1] = (uint64_t)x22;
            c->x[2] = (uint64_t)sub_idx;
            c->x[3] = (uint64_t)(w20 | w5_flg);
            t39_call(c, m_ld64(m, m_ldp32(m, (uint32_t)x25_obj) + 0x68u), 0x02ae3b48ull);

            m_st32(m, sp32 + 0x24u, 2u);
            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)(sp32 + 0x10u);
            t39_call(c, m_ld64(m, m_ldp32(m, x19)), 0x02ae3b64ull);

            m_st8(m, x28 + 0x14u, (uint8_t)(m_ld8(m, x28 + 0x14u) | 0x80u));
        }
    }

    uint32_t end_n = m_ld32(m, sp32 + 0x28u);
    m_st32(m, sp32 + 0x24u, 3u);
    m_st64(m, sp32 + 0x18u, 0ull);
    m_st32(m, sp32 + 0x2cu, end_n);
    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)(sp32 + 0x10u);
    t39_call(c, m_ld64(m, m_ldp32(m, x19)), 0x02ae3ba4ull);

    c->sp = saved_sp;
}

// 49. 0x02b34f80 (86 insns, called by t12_mdl.c): ModelUnit shadow/view frustum culler
ACNH_HOT void hle_game_02b34f80(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t w22      = (uint32_t)c->x[0];
    uint32_t x24      = (uint32_t)c->x[1];
    uint32_t x21      = (uint32_t)c->x[2];
    uint32_t x23      = (uint32_t)c->x[3];
    uint32_t w20      = (uint32_t)c->x[4];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x80ull);
    c->sp = (uint64_t)sp32;

    uint32_t w19 = m_ld32(m, x23) & 0xfffffff0u;
    c->x[0] = (uint64_t)x24;
    c->x[1] = 0ull;
    t39_call(c, m_ld64(m, m_ldp32(m, x24) + 0x38u), 0x02b34fd0ull);
    int32_t n_box = (int32_t)(uint32_t)c->x[0];

    int use_sphere = 1;
    if (n_box >= 2) {
        uint32_t base = m_ldp32(m, x21 + 0x480u);
        uint32_t cnt  = m_ld32(m, x21 + 0x478u);
        uint32_t elem = (cnt > w22) ? (uint32_t)((int64_t)base + (int64_t)(int32_t)w22 * 0x1010LL) : base;
        if (m_ld32(m, elem + 0x298u) != 2u) {
            use_sphere = 0;
        }
    }

    if (use_sphere) {
        uint32_t g0 = m_ldp32(m, 0x042d06b0u);
        m_st64(m, sp32 + 0x08u, m_ld64(m, g0));
        m_st32(m, sp32 + 0x10u, m_ld32(m, g0 + 8u));
        m_st32(m, sp32 + 0x14u, 0u);
        c->x[0] = (uint64_t)x24;
        c->x[1] = (uint64_t)(sp32 + 8u);
        t39_call(c, 0x02ae68c0ull, 0x02b35020ull);

        c->x[0] = (uint64_t)x21;
        c->x[1] = (uint64_t)w22;
        c->x[2] = (uint64_t)(sp32 + 8u);
        c->x[3] = (uint64_t)w20;
        c->x[4] = (uint64_t)m_ld32(m, x23);
        t39_v_setf32_zero_hi(c, 0u, 1.0f);
        t39_call_hle(c, hle_game_02b25110, 0x02b25110ull, 0x02b3503cull);
        w19 |= (uint32_t)c->x[0];
    } else {
        m_st64(m, sp32 + 0x08u, 0x7f7fffff7f7fffffull);
        m_st64(m, sp32 + 0x10u, 0xff7fffff7f7fffffull);
        m_st64(m, sp32 + 0x18u, 0xff7fffffff7fffffull);
        uint32_t un = (uint32_t)n_box;
        for (uint32_t k = 0u; k < un; k++) {
            c->x[0] = (uint64_t)x24;
            c->x[1] = 0ull;
            c->x[2] = (uint64_t)k;
            c->x[3] = (uint64_t)(sp32 + 8u);
            t39_call(c, m_ld64(m, m_ldp32(m, x24) + 0x40u), 0x02b35088ull);

            c->x[0] = (uint64_t)x21;
            c->x[1] = (uint64_t)w22;
            c->x[2] = (uint64_t)(sp32 + 8u);
            c->x[3] = (uint64_t)w20;
            c->x[4] = (uint64_t)m_ld32(m, x23);
            t39_v_setf32_zero_hi(c, 0u, 1.0f);
            t39_call(c, 0x02b251d0ull, 0x02b350a4ull);
            w19 |= (uint32_t)c->x[0];
        }
    }

    c->x[0] = (uint64_t)w19;
    c->sp   = saved_sp;
}

// 50. 0x029c3a70 (24 insns, called 2x/submesh by t36): GPUMemAddr::flushCache (2x direct NVN C calls)
ACNH_HOT void hle_game_029c3a70(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint64_t x19 = c->x[1];
    uint64_t pool = m_ld64(m, x20 + 8u);
    if (pool == 0ull) return;

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
    int cached = (nvn_pool_is_cpu_cached != NULL)
                     ? nvn_pool_is_cpu_cached(m, (uint32_t)pool)
                     : -1;
    if (__builtin_expect(cached == 0, 1)) return;
    if (__builtin_expect(cached < 0, 0)) {
        c->x[0] = pool;
        T39_CALL_NVN(c, 0x04317b00u, nvnMemoryPoolGetFlags, 0x029c3a9cull);
        if ((c->x[0] & 4ull) == 0ull) return;
    }
#else
    c->x[0] = pool;
    T39_CALL_NVN(c, 0x04317b00u, nvnMemoryPoolGetFlags, 0x029c3a9cull);
    if ((c->x[0] & 4ull) == 0ull) return;
#endif

    c->x[0] = m_ld64(m, x20 + 8u);
    c->x[1] = (uint64_t)m_ld32(m, x20);
    c->x[2] = x19;
    T39_TAIL_NVN(c, 0x04317fc8u, nvnMemoryPoolFlushMappedRange);
}

// ============================================================================
// Section D (Wave J P2.3, P2.5, P2.6): Engine Leaves + DynTex Allocator
// ============================================================================

// 52. 0x029cb4e0 (29 insns): agl::driver::NVNtexture_::releaseSlot (direct CS lock/unlock)
ACNH_HOT void hle_game_029cb4e0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t drv  = (uint32_t)c->x[0];
    uint32_t slot = (uint32_t)c->x[1];
    uint32_t cs   = drv + 0x560u;

    c->x[0] = (uint64_t)cs;
    t39_call_hle(c, hle_sead_cs_lock, 0x029a25a0ull, 0x029cb504ull);

    int64_t  idx  = (int64_t)(int16_t)m_ld16(m, slot)
                  - (int64_t)(uint64_t)m_ld16(m, drv + 0x5c0u);
    uint32_t cnt  = m_ld32(m, drv + 0x5a0u);
    uint64_t arr  = m_ld64(m, drv + 0x5a8u);
    uint32_t elem = (uint32_t)((cnt > (uint32_t)idx) ? (arr + (uint64_t)idx * 0xa0ull) : arr);

    uint16_t rc  = (uint16_t)(m_ld16(m, elem + 0x96u) - 1u);
    m_st16(m, elem + 0x96u, rc);
    uint32_t ret = 0u;
    if (rc == 0u) {
        m_st16(m, drv + 0x5c4u, (uint16_t)(m_ld16(m, drv + 0x5c4u) - 1u));
        ret = 1u;
    }

    c->x[0] = (uint64_t)cs;
    t39_call_hle(c, hle_sead_cs_unlock, 0x029a25c0ull, 0x029cb55cull);
    c->x[0] = (uint64_t)ret;
}

// 53. 0x029cc690 (14 insns): agl::driver::NVNtexture_::releaseHandle (fast -1 early return)
ACNH_HOT void hle_game_029cc690(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t slot = (uint32_t)c->x[0];
    if ((int16_t)m_ld16(m, slot) == -1) {
        return;
    }
    c->x[0] = m_ld64(m, m_ldp32(m, 0x0430dda0u));
    c->x[1] = (uint64_t)slot;
    t39_call_hle(c, hle_game_029cb4e0, 0x029cb4e0ull, 0x029cc6c0ull);
    m_st16(m, slot, 0xffffu);
}

// 54. 0x029a4530 (69 insns): sead::Controller::calcStick (native sqrtf + direct hle_game_0101c520)
ACNH_HOT void hle_game_029a4530(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t w22  = (uint32_t)c->x[1];
    uint32_t w21  = (uint32_t)c->x[2];
    uint32_t w19  = (uint32_t)c->x[3];
    float    s8   = t39_v_get_f32(c, 0u);
    float    s9   = t39_v_get_f32(c, 1u);

    float vx   = m_ldf32(m, w21);
    float vy   = m_ldf32(m, w21 + 4u);
    float len2 = (vx * vx) + (vy * vy);
    float len  = t39_sqrtf_exact(c, len2, 0x029a458cull);

    if (len < s9) {
        c->x[0] = 0ull;
        return;
    }

    uint32_t m4 = (1u << (w19 & 31u))
                | (1u << ((w19 + 1u) & 31u))
                | (1u << ((w19 + 2u) & 31u))
                | (1u << ((w19 + 3u) & 31u));
    if ((len < s8) && ((m4 & w22) == 0u)) {
        c->x[0] = 0ull;
        return;
    }

    t39_v_setf32_zero_hi(c, 0u, m_ldf32(m, w21 + 4u));
    t39_v_setf32_zero_hi(c, 1u, m_ldf32(m, w21));
    t39_call_hle(c, hle_game_0101c520, 0x0101c520ull, 0x029a45d8ull);
    uint32_t ang = (uint32_t)c->x[0];

    uint32_t b0 = 1u << (w19 & 31u);
    uint32_t b1 = 1u << ((w19 + 1u) & 31u);
    uint32_t b2 = 1u << ((w19 + 2u) & 31u);
    uint32_t b3 = 1u << ((w19 + 3u) & 31u);
    uint32_t res;
    if ((m_ld8(m, self + 0x16u) & 1u) != 0u) {
        uint32_t d = ang >> 29;
        if (d == 0u || d > 6u)      res = b3;
        else if (d <= 2u)           res = b0;
        else if (d <= 4u)           res = b2;
        else                        res = b1;
    } else {
        uint32_t d = ang >> 28;
        if (d == 0u || d > 14u)     res = b3;
        else if (d <= 2u)           res = b3 | b0;
        else if (d <= 4u)           res = b0;
        else if (d <= 6u)           res = b2 | b0;
        else if (d <= 8u)           res = b2;
        else if (d <= 10u)          res = b2 | b1;
        else if (d <= 12u)          res = b1;
        else                        res = b3 | b1;
    }
    c->x[0] = (uint64_t)res;
}

// 55. 0x029a4300 (107 insns): sead::Controller::calcImpl (native fmodf + direct calcStick)
ACNH_HOT void hle_game_029a4300(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t x19  = (uint32_t)c->x[0];
    uint32_t w21  = (uint32_t)c->x[1];
    uint32_t w20  = (uint32_t)c->x[2];
    uint32_t w22  = 0u;

    int32_t b104 = (int32_t)m_ld32(m, x19 + 0x104u);
    if (b104 >= 0) {
        uint64_t vfn = m_ld64(m, m_ldp32(m, x19) + 0x20u);
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)w21;
        c->x[2] = (uint64_t)(x19 + 0x120u);
        c->x[3] = (uint64_t)(uint32_t)b104;
        t39_v_set_u32_zero_hi(c, 0u, m_ld32(m, x19 + 0xf0u));
        t39_v_set_u32_zero_hi(c, 1u, m_ld32(m, x19 + 0xf8u));
        if (__builtin_expect(vfn == 0x029a4530ull, 1)) {
            t39_call_hle(c, hle_game_029a4530, 0x029a4530ull, 0x029a4350ull);
        } else {
            t39_call(c, vfn, 0x029a4350ull);
        }
        w22 = (uint32_t)c->x[0];
    }

    int32_t b108 = (int32_t)m_ld32(m, x19 + 0x108u);
    if (b108 >= 0) {
        uint64_t vfn = m_ld64(m, m_ldp32(m, x19) + 0x20u);
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)w21;
        c->x[2] = (uint64_t)(x19 + 0x128u);
        c->x[3] = (uint64_t)(uint32_t)b108;
        t39_v_set_u32_zero_hi(c, 0u, m_ld32(m, x19 + 0xf4u));
        t39_v_set_u32_zero_hi(c, 1u, m_ld32(m, x19 + 0xfcu));
        if (__builtin_expect(vfn == 0x029a4530ull, 1)) {
            t39_call_hle(c, hle_game_029a4530, 0x029a4530ull, 0x029a437cull);
        } else {
            t39_call(c, vfn, 0x029a437cull);
        }
        w22 |= (uint32_t)c->x[0];
    }

    uint32_t hold = m_ld32(m, x19 + 0x114u);
    uint32_t m_clr = 0u;
    int32_t c104 = (int32_t)m_ld32(m, x19 + 0x104u);
    if (c104 >= 0) {
        uint32_t b = (uint32_t)c104;
        m_clr |= (1u << (b & 31u)) | (1u << ((b + 1u) & 31u))
               | (1u << ((b + 2u) & 31u)) | (1u << ((b + 3u) & 31u));
    }
    int32_t c108 = (int32_t)m_ld32(m, x19 + 0x108u);
    if (c108 >= 0) {
        uint32_t b = (uint32_t)c108;
        m_clr |= (1u << (b & 31u)) | (1u << ((b + 1u) & 31u))
               | (1u << ((b + 2u) & 31u)) | (1u << ((b + 3u) & 31u));
    }

    hold = (hold & ~m_clr) | w22;
    m_st32(m, x19 + 8u,   hold & ~w21);
    m_st32(m, x19 + 0xcu, w21 & ~hold);
    m_st32(m, x19 + 0x114u, hold);
    m_st32(m, x19 + 0x10u, 0u);

    int32_t n_btn = (int32_t)m_ld32(m, x19 + 0x100u);
    if (n_btn >= 1) {
        float dt = m_ldf32(m, m_ldp32(m, 0x04319808u));
        int64_t i = 0;
        do {
            uint32_t cur = m_ld32(m, x19 + 0x114u);
            uint32_t bit = 1u << ((uint32_t)i & 31u);
            uint32_t off = x19 + 0x30u + ((uint32_t)i << 2);
            if ((cur & bit) == 0u) {
                m_st32(m, off, 0u);
            } else {
                float ht = dt + m_ldf32(m, off);
                uint32_t rep = (uint32_t)m_ld8(m, x19 + 0xd0u + (uint32_t)i);
                if (rep != 0u) {
                    float dly = (float)(uint32_t)m_ld8(m, x19 + 0xb0u + (uint32_t)i);
                    float rem = ht - dly;
                    if (rem >= 0.0f) {
                        float mv = fmodf(rem, (float)rep);
                        if (mv < dt) {
                            m_st32(m, x19 + 0x10u, m_ld32(m, x19 + 0x10u) | bit);
                        }
                    }
                }
                m_stf32(m, off, ht);
            }
            i++;
        } while (i < (int64_t)(int32_t)m_ld32(m, x19 + 0x100u));
    }

    uint16_t f14 = m_ld16(m, x19 + 0x14u);
    uint16_t nf  = (uint16_t)(f14 & ~2u);
    if ((w20 & 1u) != 0u) {
        nf = ((f14 & 1u) != 0u) ? (uint16_t)(nf & ~4u) : (uint16_t)(nf | 4u);
    } else {
        if ((f14 & 1u) != 0u) nf = (uint16_t)(f14 | 2u);
        nf = (uint16_t)(nf & ~4u);
    }
    m_st16(m, x19 + 0x14u, nf);
    m_st32(m, x19 + 0x18u, (uint32_t)t39_fcvtzs_f32(m_ldf32(m, x19 + 0x118u)));
    m_st32(m, x19 + 0x1cu, (uint32_t)t39_fcvtzs_f32(m_ldf32(m, x19 + 0x11cu)));
}

// 56. 0x029a3da0 (61 insns): sead::Controller::calc (direct hle_game_029a4300)
ACNH_HOT void hle_game_029a3da0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    if ((m_ld8(m, x19 + 0x13cu) & 1u) != 0u) {
        return;
    }

    uint32_t w20 = m_ld32(m, x19 + 0x114u);
    uint16_t w22 = m_ld16(m, x19 + 0x14u);

    c->x[0] = (uint64_t)x19;
    t39_call(c, m_ld64(m, m_ldp32(m, x19) + 0x38u), 0x029a3df0ull);

    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)w20;
    c->x[2] = (uint64_t)(w22 & 1u);
    t39_call_hle(c, hle_game_029a4300, 0x029a4300ull, 0x029a3e00ull);

    uint32_t all_idle = 1u;
    uint64_t x23_1 = (uint64_t)(x19 + 0x148u);
    uint64_t nxt1  = m_ld64(m, x19 + 0x150u);
    if (nxt1 != x23_1) {
        int64_t  off1 = (int64_t)(int32_t)m_ld32(m, x19 + 0x15cu);
        uint64_t cur  = nxt1 - (uint64_t)off1;
        for (;;) {
            uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)cur) + 0x20u);
            c->x[0] = cur;
            t39_call(c, vfn, 0x029a3e30ull);
            all_idle &= ((uint32_t)c->x[0] ^ 1u);
            uint64_t nx = m_ld64(m, (uint32_t)(cur + (uint64_t)off1 + 8ull));
            cur = nx - (uint64_t)off1;
            int64_t cur_off = (int64_t)(int32_t)m_ld32(m, x19 + 0x15cu);
            if (cur == x23_1 - (uint64_t)cur_off) break;
        }
    }

    if ((all_idle & 1u) != 0u) {
        uint64_t vfn40 = m_ld64(m, m_ldp32(m, x19) + 0x40u);
        c->x[0] = (uint64_t)x19;
        t39_call(c, vfn40, 0x029a3e68ull);
        if ((c->x[0] & 1ull) != 0ull) {
            m_st32(m, x19 + 0x110u, m_ld32(m, x19 + 0x110u) + 1u);
        } else {
            m_st32(m, x19 + 0x110u, 0u);
        }
    } else {
        m_st32(m, x19 + 0x110u, 0u);
    }

    uint64_t x23_2 = (uint64_t)(x19 + 0x160u);
    uint64_t nxt2  = m_ld64(m, x19 + 0x168u);
    if (nxt2 != x23_2) {
        int64_t  off2 = (int64_t)(int32_t)m_ld32(m, x19 + 0x174u);
        uint64_t cur  = nxt2 - (uint64_t)off2;
        uint32_t f_b0 = (uint32_t)(w22 & 1u);
        for (;;) {
            uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)cur) + 0x28u);
            c->x[0] = cur;
            c->x[1] = (uint64_t)w20;
            c->x[2] = (uint64_t)f_b0;
            t39_call(c, vfn, 0x029a3ec8ull);
            uint64_t nx = m_ld64(m, (uint32_t)(cur + (uint64_t)off2 + 8ull));
            cur = nx - (uint64_t)off2;
            int64_t cur_off = (int64_t)(int32_t)m_ld32(m, x19 + 0x174u);
            if (cur == x23_2 - (uint64_t)cur_off) break;
        }
    }
}

// 57. 0x029d10f0 (6 insns, Tier-2 leaf): agl::RenderTarget::setDirty
ACNH_HOT void hle_game_029d10f0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint8_t  b  = m_ld8(m, x0 + 0xd7u);
    b = (m_ld16(m, x0 + 0x42u) == 5u) ? (uint8_t)(b | 1u) : (uint8_t)(b & 0xfeu);
    m_st8(m, x0 + 0xd7u, b);
}

// Shared pure core for 0x0292e900 and 0x02d5ded0 (0-ULP FP_CONTRACT OFF)
ACNH_ALWAYS_INLINE void t39_0292e900_core(const uint8_t *m, uint32_t pane,
                                          float *o0, float *o1, float *o2, float *o3) {
    uint8_t  b5b = m_ld8(m, pane + 0x5bu);
    uint32_t hx  = (uint32_t)(b5b & 3u);
    uint32_t hy  = (uint32_t)((b5b >> 2) & 3u);
    float w50 = m_ldf32(m, pane + 0x50u);
    float w54 = m_ldf32(m, pane + 0x54u);

    float s0;
    if (hx == 2u)      s0 = t39_fneg_s(w50);
    else if (hx == 0u) s0 = w50 * -0.5f;
    else               s0 = 0.0f;

    float s2;
    if (hy == 0u)      s2 = w54 * 0.5f;
    else if (hy == 2u) s2 = w54;
    else               s2 = 0.0f;

    *o0 = s0;
    *o1 = s2;
    *o2 = s0 + w50;
    *o3 = s2 - w54;
}

// 58. 0x0292e900 (34 insns, pure leaf): nn::ui2d::Pane::GetVertexPos (sret x8)
ACNH_HOT void hle_game_0292e900(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t pane = (uint32_t)c->x[0];
    uint32_t out  = (uint32_t)c->x[8];
    float r0, r1, r2, r3;
    t39_0292e900_core(m, pane, &r0, &r1, &r2, &r3);
    m_stf32(m, out + 0u,  r0);
    m_stf32(m, out + 4u,  r1);
    m_stf32(m, out + 8u,  r2);
    m_stf32(m, out + 12u, r3);
}

// 59. 0x02d5ded0 (19 insns, Tier-2): eui::Pane::getBoundingRect (inlines 0x0292e900!)
ACNH_HOT void hle_game_02d5ded0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t dst  = (uint32_t)c->x[0];
    uint32_t pane = (uint32_t)c->x[1];
    float s1, s0, s3, s2;
    t39_0292e900_core(m, pane, &s1, &s0, &s3, &s2);
    int lt_x = (s1 < s3);
    int lt_y = (s0 < s2);
    m_stf32(m, dst + 0u,  lt_x ? s1 : s3);
    m_stf32(m, dst + 4u,  lt_y ? s0 : s2);
    m_stf32(m, dst + 8u,  lt_x ? s3 : s1);
    m_stf32(m, dst + 12u, lt_y ? s2 : s0);
}

// ============================================================================
// Exported loader.c `s_orig` HLEs (NOT registered in table! loader.c:7082-7083
// wraps 0x02a08280 & 0x02a08370 for Wii U MEM1 dynamic-texture scaling).
// ============================================================================

ACNH_HOT void hle_game_02a08280(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp_in    = (uint32_t)saved_sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0xb0ull);
    c->sp = (uint64_t)sp32;

    uint64_t x26 = c->x[0];
    uint64_t x25 = c->x[1];
    uint64_t x22 = c->x[2];
    uint32_t w21 = (uint32_t)c->x[3];
    uint32_t w20 = (uint32_t)c->x[4];
    uint32_t w19 = (uint32_t)c->x[5];
    uint32_t w23 = (uint32_t)c->x[6];
    uint64_t x24 = c->x[7];
    uint32_t w27 = m_ld32(m, sp_in + 0x00u);
    uint8_t  w28 = m_ld8(m,  sp_in + 0x10u);

    c->x[0] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d2198u));
    t39_call_hle(c, hle_game_0320e5c0, 0x0320e5c0ull, 0x02a082d8ull);
    uint32_t core;
    if (c->x[0] != 0ull) {
        core = (uint32_t)c->x[0] - 1u;
    } else {
        t39_call_hle(c, hle_game_0320e5e0, 0x0320e5e0ull, 0x02a082e8ull);
        core = (uint32_t)c->x[0];
    }

    m_st32(m, sp32 + 0x4cu, core);
    uint64_t pool_va = x26 + (uint64_t)((int64_t)(int32_t)core * 0x290ll) + 0x10ull;

    m_st32(m, sp32 + 0x00u, w23);
    m_st32(m, sp32 + 0x08u, 0u);
    m_st32(m, sp32 + 0x10u, 1u);
    m_st64(m, sp32 + 0x18u, x24);
    m_st8(m,  sp32 + 0x20u, 1u);
    m_st32(m, sp32 + 0x28u, w27);
    m_st8(m,  sp32 + 0x30u, 0u);
    m_st8(m,  sp32 + 0x38u, (uint8_t)(w28 & 1u));

    c->x[0] = x26;
    c->x[1] = x25;
    c->x[2] = pool_va;
    c->x[3] = x22;
    c->x[4] = (uint64_t)w21;
    c->x[5] = 1ull;
    c->x[6] = (uint64_t)w20;
    c->x[7] = (uint64_t)w19;
    // Call 0x02a08370 via dispatch so loader.c's allocImpl wrap remains active!
    t39_call(c, 0x02a08370ull, 0x02a08344ull);

    c->sp = saved_sp;
}

ACNH_HOT void hle_game_02a08370(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp_in    = (uint32_t)saved_sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0xe0ull);
    c->sp = (uint64_t)sp32;

    uint32_t w21    = (uint32_t)c->x[0];
    uint64_t cmd_in = c->x[1];
    uint64_t x22    = c->x[2];
    uint64_t name3  = c->x[3];
    uint32_t w28    = (uint32_t)c->x[4];
    uint32_t w27    = (uint32_t)c->x[5];
    uint32_t w_wid  = (uint32_t)c->x[6];
    uint32_t w19    = (uint32_t)c->x[7];

    uint32_t s_44   = m_ld32(m, sp_in + 0x00u);
    uint32_t s_48   = m_ld32(m, sp_in + 0x08u);
    uint32_t w26    = m_ld32(m, sp_in + 0x10u);
    uint64_t x13    = m_ld64(m, sp_in + 0x18u);
    uint32_t s_24   = (uint32_t)m_ld8(m, sp_in + 0x20u);
    uint32_t w10_in = m_ld32(m, sp_in + 0x28u);
    uint32_t w8_in  = (uint32_t)m_ld8(m, sp_in + 0x38u);

    uint32_t w11_fl = m_ld32(m, w21 + 8u);
    uint32_t w20    = ((w8_in | (w11_fl >> 4)) & 1u)
                    | ((x13 != 0ull) ? 2u : 0u)
                    | ((w11_fl >> 7) & 4u)
                    | ((w11_fl >> 7) & 8u);
    uint32_t w24    = (w10_in < 2u) ? 0u : (w10_in - 1u);

    uint32_t depth_cmp;
    if (w27 == 8u)      depth_cmp = 6u;
    else if (w27 == 9u) depth_cmp = w26 * 6u;
    else                depth_cmp = w26;

    uint32_t cs_a60 = w21 + 0xa60u;
    c->x[0] = (uint64_t)cs_a60;
    t39_call_hle(c, hle_sead_cs_lock, 0x029a25a0ull, 0x02a08440ull);

    uint64_t x23       = 0ull;
    int      skip_init = 0;

    if ((m_ld8(m, w21 + 8u) & 0x40u) != 0u) {
        uint32_t cnt = m_ld32(m, w21 + 0xa50u);
        uint64_t arr = m_ld64(m, w21 + 0xa58u);
        int      hit = 0;
        if (cnt != 0u) {
            uint64_t cur = arr;
            for (uint32_t i = 0u; i < cnt; i++, cur += 0x150ull) {
                uint32_t p = (uint32_t)cur;
                if ((m_ld8(m, p + 0x111u) & 3u) != 2u) continue;
                if (m_ld16(m, p + 0x98u) != w28) continue;
                if (m_ld16(m, p + 0x3au) != w27) continue;
                uint32_t tw = m_ld16(m, p + 0x30u);
                if (((tw > 1u) ? tw : 1u) != w_wid) continue;
                uint32_t h_a = (m_ld16(m, p + 0x3au) == 3u) ? (uint32_t)m_ld16(m, p + 0x32u) : 1u;
                uint32_t h_b = (uint32_t)m_ld16(m, p + 0x32u);
                uint32_t th  = ((int32_t)h_a > (int32_t)h_b) ? h_a : h_b;
                if (th != w19) continue;
                if ((uint32_t)m_ld8(m, p + 0x38u) != s_48) continue;
                uint32_t tp  = (uint32_t)m_ld16(m, p + 0x3au);
                uint32_t d_a = (tp <= 9u && (((1u << tp) & 0x350u) != 0u))
                               ? (uint32_t)m_ld16(m, p + 0x34u) : 1u;
                uint32_t d_b = (uint32_t)m_ld16(m, p + 0x34u);
                uint32_t td  = ((int32_t)d_a > (int32_t)d_b) ? d_a : d_b;
                if (td != depth_cmp) continue;
                if ((uint32_t)m_ld8(m, p + 0x10bu) != s_44) continue;
                if ((uint32_t)m_ld8(m, p + 0x110u) != w20) continue;

                x23 = cur;
                hit = 1;
                break;
            }
        }
        if (hit) {
            uint32_t p = (uint32_t)x23;
            m_st8(m, p + 0x111u, (uint8_t)(m_ld8(m, p + 0x111u) | 1u));
            c->x[0] = (uint64_t)cs_a60;
            t39_call_hle(c, hle_sead_cs_unlock, 0x029a25c0ull, 0x02a087b4ull);
            if ((m_ld8(m, p + 0x10cu) & 1u) == 0u && (m_ld8(m, w21 + 9u) & 0x80u) == 0u) {
                skip_init = 1;
            }
        } else {
            uint32_t cnt2 = m_ld32(m, w21 + 0xa50u);
            if (cnt2 != 0u) {
                uint64_t cur = m_ld64(m, w21 + 0xa58u);
                int32_t  best_age = 0;
                for (uint32_t i = 0u; i < cnt2; i++, cur += 0x150ull) {
                    uint32_t p = (uint32_t)cur;
                    if ((m_ld8(m, p + 0x111u) & 1u) == 0u) {
                        uint16_t age = (uint16_t)(m_ld16(m, p + 0x10eu) + 1u);
                        m_st16(m, p + 0x10eu, age);
                        if (best_age < (int32_t)(uint32_t)age) {
                            best_age = (int32_t)(uint32_t)age;
                            x23 = cur;
                        }
                    }
                }
            }
            uint32_t p = (uint32_t)x23;
            m_st8(m, p + 0x111u, (uint8_t)(m_ld8(m, p + 0x111u) | 3u));
            c->x[0] = (uint64_t)cs_a60;
            t39_call_hle(c, hle_sead_cs_unlock, 0x029a25c0ull, 0x02a08600ull);
        }
    } else {
        uint32_t idx = m_ld32(m, w21 + 0xb08u);
        uint32_t cnt = m_ld32(m, w21 + 0xa50u);
        uint64_t arr = m_ld64(m, w21 + 0xa58u);
        if (cnt > idx) {
            uint64_t cur = arr + (uint64_t)(int64_t)(int32_t)idx * 0x150ull;
            for (; idx != cnt; idx++, cur += 0x150ull) {
                if ((m_ld8(m, (uint32_t)cur + 0x111u) & 1u) == 0u) {
                    x23 = cur;
                    m_st32(m, w21 + 0xb08u, idx);
                    break;
                }
            }
        }
        if (x23 == 0ull) {
            uint32_t scan = 0u;
            uint64_t cur  = arr;
            while ((m_ld8(m, (uint32_t)cur + 0x111u) & 1u) != 0u) {
                scan++;
                cur += 0x150ull;
            }
            x23 = arr + (uint64_t)scan * 0x150ull;
            m_st32(m, w21 + 0xb08u, scan);
        }
        uint32_t p = (uint32_t)x23;
        m_st8(m, p + 0x111u, (uint8_t)((m_ld8(m, p + 0x111u) & 0xfcu) | 1u));
        c->x[0] = (uint64_t)cs_a60;
        t39_call_hle(c, hle_sead_cs_unlock, 0x029a25c0ull, 0x02a08600ull);
    }

    if (!skip_init) {
        m_st32(m, sp32 + 8u, w20);
        c->x[0] = x23;
        c->x[1] = (uint64_t)w28;
        c->x[2] = (uint64_t)w27;
        c->x[3] = (uint64_t)w_wid;
        c->x[4] = (uint64_t)w19;
        c->x[5] = (uint64_t)s_44;
        c->x[6] = (uint64_t)s_48;
        c->x[7] = (uint64_t)w26;
        t39_call(c, 0x02a08cb0ull, 0x02a08624ull);

        if ((m_ld8(m, w21 + 9u) & 0x80u) != 0u) {
            m_st32(m, sp32 + 0x50u, 0u);
            m_st64(m, sp32 + 0x58u, 0ull);
            m_st64(m, sp32 + 0x60u, 0ull);
            // Inlined 0x029c39e0(sp32 + 0x50): since [sp32+0x60] == 0, stores 0 to [sp32+0x54]
            m_st32(m, sp32 + 0x54u, 0u);
            m_st64(m, sp32 + 0x68u, 0ull);
            m_st64(m, sp32 + 0x70u, 0ull);
            m_st64(m, sp32 + 0x78u, 0ull);
            c->x[0] = x23;
            c->x[1] = (uint64_t)(sp32 + 0x68u);
            c->x[2] = 0ull;
            t39_call_hle(c, hle_game_029d8af0, 0x029d8af0ull, 0x02a0865cull);
        }
    }

    uint32_t cs_aa0 = w21 + 0xaa0u;
    uint32_t p23    = (uint32_t)x23;
    m_st64(m, p23 + 0xd0u, x22);
    m_st8(m,  p23 + 0x109u, (uint8_t)w24);
    c->x[0] = (uint64_t)cs_aa0;
    t39_call_hle(c, hle_sead_cs_lock, 0x029a25a0ull, 0x02a08670ull);

    uint32_t mcnt = m_ld32(m, (uint32_t)x22);
    uint64_t marr = m_ld64(m, (uint32_t)x22 + 8u);
    uint64_t pool = (mcnt > w24)
                  ? (marr + (uint64_t)((int64_t)(int32_t)w24 * 0xe0ll))
                  : marr;
    m_st8(m, p23 + 0x10au, (uint8_t)w24);

    c->x[0] = pool;
    c->x[1] = x23 + 0xa8ull;
    c->x[2] = x13;
    c->x[3] = (uint64_t)(s_24 & 1u);
    t39_call(c, 0x02a22bb0ull, 0x02a086a4ull);
    uint64_t blk = c->x[0];
    m_st64(m, p23 + 0xa0u, blk);

    int need_oom_log = (blk == 0ull);
    if (blk != 0ull) {
        c->x[0] = (uint64_t)w21;
        c->x[1] = ((s_24 & 1u) != 0u) ? x22 : 0ull;
        t39_call(c, 0x02a08f60ull, 0x02a086bcull);
        uint64_t blk2 = m_ld64(m, p23 + 0xa0u);
        if ((c->x[0] & 1ull) == 0ull) {
            c->x[0] = pool;
            c->x[1] = blk2;
            c->x[2] = 1ull;
            // Keep loader.c's MemoryPool::free guard active via dispatch!
            t39_call(c, 0x02a23130ull, 0x02a086e8ull);
            m_st64(m, p23 + 0xa0u, 0ull);
            need_oom_log = 1;
        } else if (blk2 == 0ull) {
            need_oom_log = 1;
        }
    }

    if (need_oom_log) {
        static const uint64_t k_oom_lr[4] = {
            0x02a086f8ull, 0x02a08704ull, 0x02a08710ull, 0x02a0871cull
        };
        for (uint32_t k = 0u; k < 4u; k++) {
            c->x[0] = (uint64_t)w21;
            c->x[1] = (uint64_t)k;
            t39_call(c, 0x02a09210ull, k_oom_lr[k]);
        }
    }

    uint32_t fl_post = m_ld32(m, w21 + 8u);
    if ((fl_post & (1u << 13)) != 0u) {
        m_st8(m, m_ldp32(m, p23 + 0xa0u) + 0x84u, 1u);
    } else if ((fl_post & (1u << 14)) != 0u) {
        m_st8(m, m_ldp32(m, p23 + 0xa0u) + 0x84u, 0u);
    }

    c->x[0] = (uint64_t)cs_aa0;
    t39_call_hle(c, hle_sead_cs_unlock, 0x029a25c0ull, 0x02a08738ull);

    if (cmd_in != 0ull && (m_ld8(m, w21 + 9u) & 8u) != 0u) {
        uint32_t blk_va = m_ldp32(m, p23 + 0xa0u);
        if (m_ld8(m, blk_va + 0x85u) != 0u) {
            c->x[0] = m_ld64(m, (uint32_t)cmd_in + 0xc0u);
            c->x[1] = 0x101ull;
            T39_CALL_NVN(c, 0x04317c78u, nvnCommandBufferBarrier, 0x02a0876cull);
        }
    }

    c->x[0] = x23;
    c->x[1] = name3;
    c->x[2] = 1ull;
    t39_call_hle(c, hle_game_02a09130, 0x02a09130ull, 0x02a0877cull);

    c->x[0] = x23;
    c->sp   = saved_sp;
}

// ============================================================================
// Registration table & exports (50 newly registered PCs, ZERO duplicates)
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t39_field_jq_hot_table[] = {
    // Section A: FieldCol P2 Inner Kernels (26 PCs)
    { 0x01186a40u, hle_game_01186a40, "game_01186a40_FieldCol_isAttr1d" },
    { 0x01186a50u, hle_game_01186a50, "game_01186a50_FieldCol_isAttr2e" },
    { 0x01186b00u, hle_game_01186b00, "game_01186b00_FieldCol_isAttr25" },
    { 0x01186c30u, hle_game_01186c30, "game_01186c30_FieldCol_isAttr08" },
    { 0x01186c40u, hle_game_01186c40, "game_01186c40_FieldCol_isAttr2b" },
    { 0x01186c50u, hle_game_01186c50, "game_01186c50_FieldCol_isAttr29" },
    { 0x01186d10u, hle_game_01186d10, "game_01186d10_FieldMgr_queryGrid" },
    { 0x01176fd0u, hle_game_01176fd0, "game_01176fd0_FieldCol_isSlopeCliffQ0" },
    { 0x011771f0u, hle_game_011771f0, "game_011771f0_FieldCol_isSlopeCliffB" },
    { 0x01177410u, hle_game_01177410, "game_01177410_FieldCol_isSlopeCliffQ2" },
    { 0x01177630u, hle_game_01177630, "game_01177630_FieldCol_isSlopeCliffQ3" },
    { 0x01177850u, hle_game_01177850, "game_01177850_FieldCol_isFlatCliffQ0" },
    { 0x01177a50u, hle_game_01177a50, "game_01177a50_FieldCol_isFlatCliffQ1" },
    { 0x01177c50u, hle_game_01177c50, "game_01177c50_FieldCol_isFlatCliffQ2" },
    { 0x01177e50u, hle_game_01177e50, "game_01177e50_FieldCol_isFlatCliffA" },
    { 0x01174680u, hle_game_01174680, "game_01174680_FieldCol_classifyStepQ3" },
    { 0x011752c0u, hle_game_011752c0, "game_011752c0_FieldCol_classifyStep" },
    { 0x0101c510u, hle_game_0101c510, "game_0101c510_Mathf_atan2IdxSwap" },
    { 0x0101c520u, hle_game_0101c520, "game_0101c520_Mathf_atan2Idx" },
    { 0x011587d0u, hle_game_011587d0, "game_011587d0_FieldCol_addClusterVtx" },
    { 0x0115cf80u, hle_game_0115cf80, "game_0115cf80_FieldCol_buildWallQuads" },
    { 0x010192e0u, hle_game_010192e0, "game_010192e0_Col_intersectCylinder" },
    { 0x01197130u, hle_game_01197130, "game_01197130_FieldCol_solvePushOut" },
    { 0x0115eb10u, hle_game_0115eb10, "game_0115eb10_FieldCol_noopRet" },
    { 0x0115e200u, hle_game_0115e200, "game_0115e200_FieldCol_qsortTris" },
    { 0x0118ba40u, hle_game_0118ba40, "game_0118ba40_FieldMgr_isActive" },
    { 0x01747fc0u, hle_game_01747fc0, "game_01747fc0_FieldLight_insertCell" },
    { 0x0152e910u, hle_game_0152e910, "game_0152e910_FieldTree_updateSlot" },
    { 0x0152e960u, hle_game_0152e960, "game_0152e960_FieldTree_refreshSlot" },
    { 0x014db950u, hle_game_014db950, "game_014db950_FieldTree_update8Slots" },
    { 0x014db9d0u, hle_game_014db9d0, "game_014db9d0_FieldTree_refresh8Slots" },
    { 0x01b12d20u, hle_game_01b12d20, "game_01b12d20_FieldOuter_thunk8" },
    { 0x01b26270u, hle_game_01b26270, "game_01b26270_FieldOuter_reset" },

    // Section B: Human/Npc P2 State & vfn_250 + Day-1 Handlers (11 PCs)
    { 0x017c83d0u, hle_game_017c83d0, "game_017c83d0_Npc_vfn250_fadeEquip" },
    { 0x01dad780u, hle_game_01dad780, "game_01dad780_Player_vfn250_fadeEquip" },
    { 0x01e2ce20u, hle_game_01e2ce20, "game_01e2ce20_Player_vfn258_flagSync" },
    { 0x01c87710u, hle_game_01c87710, "game_01c87710_NpcPath_stepState" },
    { 0x01c8d770u, hle_game_01c8d770, "game_01c8d770_NpcLook_refreshList" },
    { 0x01c8cd10u, hle_game_01c8cd10, "game_01c8cd10_NpcLook_selectTarget" },
    { 0x01c8e3b0u, hle_game_01c8e3b0, "game_01c8e3b0_NpcLook_clearPrioBit" },
    { 0x01c8a750u, hle_game_01c8a750, "game_01c8a750_NpcLook_state0" },
    { 0x01c8a760u, hle_game_01c8a760, "game_01c8a760_NpcLook_state1" },
    { 0x01c8a880u, hle_game_01c8a880, "game_01c8a880_NpcLook_state2" },
    { 0x01c8b1f0u, hle_game_01c8b1f0, "game_01c8b1f0_NpcLook_state4" },

    // Section C: Top Live-X-Ray JQ/Render Hot Callees + Direct NVN Bridge (13 PCs)
    { 0x02ab4980u, hle_game_02ab4980, "game_02ab4980_ModelScene_applyRenderBuf" },
    { 0x02af1420u, hle_game_02af1420, "game_02af1420_ModelSceneEnv_pass1" },
    { 0x02af13a0u, hle_game_02af13a0, "game_02af13a0_ModelSceneEnv_pass0" },
    { 0x02af2190u, hle_game_02af2190, "game_02af2190_ModelSceneEnv_pass5" },
    { 0x02af2bb0u, hle_game_02af2bb0, "game_02af2bb0_ModelSceneEnv_pass9" },
    { 0x029cca10u, hle_game_029cca10, "game_029cca10_DisplayList_releaseCmdBuf" },
    { 0x029cdee0u, hle_game_029cdee0, "game_029cdee0_DisplayList_end" },
    { 0x029c4910u, hle_game_029c4910, "game_029c4910_getField7c" },
    { 0x029a30d0u, hle_game_029a30d0, "game_029a30d0_getField100" },
    { 0x02adedf0u, hle_game_02adedf0, "game_02adedf0_ViewEnv_updateUBO" },
    { 0x029d9eb0u, hle_game_029d9eb0, "game_029d9eb0_TexSampler_updateTex" },
    { 0x02ae39e0u, hle_game_02ae39e0, "game_02ae39e0_ModelRenderList_draw" },
    { 0x02b34f80u, hle_game_02b34f80, "game_02b34f80_ModelUnit_cullFrustum" },
    { 0x029c3a70u, hle_game_029c3a70, "game_029c3a70_GPUMemAddr_flushCache" },

    // Section D (Wave J P2.3, P2.5, P2.6): Engine Leaves (8 PCs; 0x02a08280/8370 exported only!)
    { 0x029cb4e0u, hle_game_029cb4e0, "game_029cb4e0_NVNtex_releaseSlot" },
    { 0x029cc690u, hle_game_029cc690, "game_029cc690_NVNtex_releaseHandle" },
    { 0x029a4530u, hle_game_029a4530, "game_029a4530_Controller_calcStick" },
    { 0x029a4300u, hle_game_029a4300, "game_029a4300_Controller_calcImpl" },
    { 0x029a3da0u, hle_game_029a3da0, "game_029a3da0_Controller_calc" },
    { 0x029d10f0u, hle_game_029d10f0, "game_029d10f0_RenderTarget_setDirty" },
    { 0x0292e900u, hle_game_0292e900, "game_0292e900_ui2dPane_getVertexPos" },
    { 0x02d5ded0u, hle_game_02d5ded0, "game_02d5ded0_euiPane_getBoundRect" },
};

const uint32_t g_game_hot_hle_t39_field_jq_hot_count =
    (uint32_t)(sizeof(g_game_hot_hle_t39_field_jq_hot_table) /
               sizeof(g_game_hot_hle_t39_field_jq_hot_table[0]));

const GameHotHleEntry *game_hot_hle_t39_field_jq_hot_entries(uint32_t *out_count) {
    if (out_count) *out_count = g_game_hot_hle_t39_field_jq_hot_count;
    return g_game_hot_hle_t39_field_jq_hot_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t39_field_jq_hot_register(void) {
#define T39_CACHE_NVN(name) \
    s_t39_fn_##name   = nvn_lookup_proc(#name); \
    s_t39_va_##name   = (s_t39_fn_##name != NULL) ? (uint32_t)hle_register(#name, s_t39_fn_##name) : 0u; \
    s_t39_slot_##name = 0u;
    T39_NVN_PROCS(T39_CACHE_NVN)
#undef T39_CACHE_NVN

    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t39_field_jq_hot_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
