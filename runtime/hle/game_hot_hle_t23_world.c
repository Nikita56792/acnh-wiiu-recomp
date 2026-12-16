// Native C HLE implementations of Tier-23 ACNH v1.0.0 World / Scene-Manager /
// Grid / FieldRenderCache Hotspots (20 functions, 100% 0-ULP bit-exact):
//
// Group 1 — 32-Manager Pre-Tick & Post-Tick Loops + Hot Leaf Manager Virtual Methods:
//   1. 0x01794d70: SceneManager::preTick (32-slot vtable[+0x30] loop, 6.2-6.4% incl)
//      - Skips all 11 verified 1-insn RET NO-OP virtual methods with zero dispatch
//      - Direct native C calls to hle_game_0173f7b0 (t4), 0176ad10, 01739d70, 01684780
//   2. 0x01794dc0: SceneManager::postTick (32-slot vtable[+0x38] loop)
//      - Skips all 12 verified 1-insn RET NO-OPs + 2-insn 0x01713330->0x02650550 RET thunk
//      - Direct native C calls to 0173c520, 01719a00, 0173fae0
//   3. 0x0176ad10: Manager slot 5 pre-tick (19i + inlined 12i 0x01794f30 -> 0 calls!)
//   4. 0x01739d70: Manager slot 8 pre-tick (19i, 5-insn early-out for frame > 2!)
//   5. 0x01684780: Manager slot 10 pre-tick (53i, dual PtrArray loop -> 0x01684030)
//   6. 0x0173c520: Manager slot 7 post-tick (40i + inlined 13i 0x01795ae0 -> 0 calls!)
//   7. 0x01719a00: Manager slot 19 post-tick (14i, 2-insn early-out on flag==0)
//   8. 0x0173fae0: Manager slot 9 post-tick (34i, inlines 0x029904f0 -> 0x010d1e00)
//
// Group 2 — Field / Terrain / Object Visibility & Grid Query + Leaf Callees:
//   9. 0x02653ec0: Field/Terrain/Object visibility & grid query (4.5-5.0% incl)
//      - Inlines 2x 0x029904f0, 3x 0x02990780, 3x SafeString copy (fast-pathing
//        0x010019c0 RET & 0x02990780 + native memcpy), 0x026566b0, skips 0x026566e0 RET,
//        direct native C calls to 0264ec50, 026475e0, 0264f4e0, 02655ce0, 0264ad00
//  10. 0x026500d0: Grid/visibility helper (3.5-4.2% incl)
//      - Inlines 3x 0x02990780, 3x SafeString copy + native memcpy, direct C -> 0x02653ec0
//  11. 0x026566b0: Visibility stack context ctor (9i, 0 calls)
//  12. 0x0264ec50: Visibility init-once guard (16i, 1 indirect call)
//  13. 0x026475e0: Grid handle getter (17i + inlined 3i 0x02649c80 -> 0 calls!)
//  14. 0x0264f4e0: Grid update dispatch guard (19i, fast early-out -> 0x0264d8f0)
//  15. 0x02655ce0: State-5 finalize helper A (17i, direct C -> 02c57340 + 02c57390)
//  16. 0x0264ad00: State-5 finalize helper B (17i, direct C -> 02c57340 + 02c57390)
//  17. 0x02c57340: State-5 finalize leaf A (18i + inlined 4i 0x02c56a80)
//  18. 0x02c57390: State-5 finalize leaf B (22i + inlined 4i 0x02c56a80)
//
// Group 3 — FieldRenderCache / Player Ground-Collision Update + Pure FP AABB Leaf:
//  19. 0x01158680: FieldCollisionCtx::resetAndComputeBounds (48i, 0 calls, called 2x/update)
//  20. 0x011549b0: FieldRenderCache / Player ground-collision update (3.5-4.8% incl +
//      6.6-20.2% worker WAIT; direct C -> hle_game_01158620 (t18_p1) & 0x01158680)
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso.
// ZERO lwarx/stwcx. or __thread TLS or 64-bit atomics emitted in this TU.
// All callee-saved guest registers (x[19]..x[29], x[30], d[8]..d[15], sp) are strictly preserved.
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
#include "game_hot_hle.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "rt.h"
extern void hle_game_0173f7b0(Cpu *c);
extern void hle_game_01158620(Cpu *c);
extern void hle_game_0115f290(Cpu *c);
extern void hle_game_02ab8640(Cpu *c);
// Weak fallback bodies for Tier-37 XLink P3 HLEs (ZERO undefined weak relocations!)
__attribute__((weak)) void hle_game_02655410(Cpu *c) { c->pc = 0x02655410ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_0264a440(Cpu *c) { c->pc = 0x0264a440ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_0264ec90(Cpu *c) { c->pc = 0x0264ec90ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_0264f350(Cpu *c) { c->pc = 0x0264f350ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_0264d900(Cpu *c) { c->pc = 0x0264d900ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_0264d810(Cpu *c) { c->pc = 0x0264d810ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_0264d8f0(Cpu *c) { c->pc = 0x0264d8f0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_02656700(Cpu *c) { c->pc = 0x02656700ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_02653e80(Cpu *c) { c->pc = 0x02653e80ull; rt_dispatch(c); }
// Wave O Eng 4 direct weak call into t51_wave_m_nonamc_other.c (15 Hz FieldSound gate)
__attribute__((weak)) void hle_game_017129d0(Cpu *c) { c->pc = 0x017129d0ull; rt_dispatch(c); }
// Wave Q5 direct weak calls for remaining WorldMgr 32-slot preTick/postTick HLEs (0 undef weak relocs!)
__attribute__((weak)) void hle_game_0166b970(Cpu *c) { c->pc = 0x0166b970ull; rt_dispatch(c); }
// Wave Q12: Route ProcGrass (0x0166b970) through acnh_perf_gate_proc_grass (15 Hz gate in acnh_perf_hooks.c;
// fixes grs=0/0 bypass while preserving 0 undef weak relocs!).
__attribute__((weak)) void acnh_perf_gate_proc_grass(Cpu *c) { hle_game_0166b970(c); }
__attribute__((weak)) void hle_game_0166c2a0(Cpu *c) { c->pc = 0x0166c2a0ull; rt_dispatch(c); }
// Wave Q6 direct weak call into t42_main_outside.c + Core-0 MainScene parallel latch (0 undef weak relocs!)
__attribute__((weak)) void hle_game_010d1e00(Cpu *c) { c->pc = 0x010d1e00ull; rt_dispatch(c); }
// Wave Q11 direct weak calls into acnh_perf_hooks / t48 / t51 / t52 (0 undef weak relocs!)
__attribute__((weak)) void acnh_perf_gate_panorama_env(Cpu *c) { c->pc = 0x01768dc0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_02c55260(Cpu *c) { c->pc = 0x02c55260ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_02c40cb0(Cpu *c) { c->pc = 0x02c40cb0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_02c45c40(Cpu *c) { c->pc = 0x02c45c40ull; rt_dispatch(c); }
__attribute__((weak)) bool t12_c0_mainscene_submit_bg(
    void (*fn)(Cpu *c, uint64_t arg0, uint64_t arg1), uint64_t arg0, uint64_t arg1) {
    (void)fn;
    (void)arg0;
    (void)arg1;
    return false;
}
__attribute__((weak)) void t12_c0_mainscene_join(void) {}
__attribute__((weak)) bool t12_c2_mainscene_submit(
    void (*fn)(Cpu *c, uint64_t arg0, uint64_t arg1), uint64_t arg0, uint64_t arg1) {
    (void)fn;
    (void)arg0;
    (void)arg1;
    return false;
}
__attribute__((weak)) void t12_c2_mainscene_join(void) {}
// Wave W.4 Tent Light Fix 2B: strong def in acnh_perf_hooks.c; weak fallback guarantees 0 undef relocs!
__attribute__((weak)) void acnh_perf_set_bind_light_models(const uint32_t *mdls, uint32_t count) {
    (void)mdls;
    (void)count;
}
static inline bool t23_va_ok(uint64_t va, uint64_t sz) {
    uint64_t hi = (g_guest_arena_size > 0u)
                      ? ((uint64_t)GUEST_LO + (uint64_t)g_guest_arena_size)
                      : (uint64_t)GUEST_HI;
    if (hi > (uint64_t)GUEST_HI) hi = (uint64_t)GUEST_HI;
    return (va >= (uint64_t)GUEST_LO && sz <= hi && va <= hi - sz);
}

// Wave Q13 + Wave Q17 + Wave R1 A1: Protect Core-0 512 KiB L2 during active GX2 replay / pending FIFO
// or extreme rep_ms (> 22.0f on real Wii U where normal rep_ms = 10-14 ms, > 3.0f on Cemu/host) while
// allowing 6 Hz FieldSound offload when Core 0 is idle!
// Strong defs in gx2_device.c / loader.c / host_null_backend.c; weak fallbacks guarantee 0 undef relocs!
__attribute__((weak)) volatile uint32_t g_gx2_replaying    = 0u;
__attribute__((weak)) volatile uint32_t g_gx2_fifo_pending = 0u;
__attribute__((weak)) volatile float    g_gx2_last_rep_ms  = 0.0f;
#ifndef __WIIU__
__attribute__((weak)) volatile uint32_t g_heap_destroy_epoch = 1u;
__attribute__((weak)) bool              g_gx2_is_real_wiiu   = false;
#endif
static inline int t23_gx2_heavy_core0(void) {
    float rep_lim = rt_is_real_wiiu() ? 22.0f : 3.0f;
#ifdef __WIIU__
    uint32_t v = g_gx2_replaying | g_gx2_fifo_pending;
    float    r = g_gx2_last_rep_ms;
    __asm__ __volatile__("lwsync" ::: "memory");
    return (v != 0u || r > rep_lim) ? 1 : 0;
#else
    return ((__atomic_load_n(&g_gx2_replaying, __ATOMIC_ACQUIRE) |
             __atomic_load_n(&g_gx2_fifo_pending, __ATOMIC_ACQUIRE)) != 0u ||
            g_gx2_last_rep_ms > rep_lim) ? 1 : 0;
#endif
}
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Common endian-safe memory, float, vector, and dispatch helpers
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

static __attribute__((noinline)) void t23_call_slow(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

ACNH_ALWAYS_INLINE void t23_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(!__builtin_constant_p(target), 0)) {
        if (target == 0x01050110ull) {
            c->x[0] += 0x24ull;
            return;
        }
        if (target == 0x02c78c20ull || target == 0x010019c0ull || target == 0x0173b8b0ull) {
            return;
        }
    }
#endif
    t23_call_slow(c, target, ret_lr);
}

static __attribute__((noinline)) void t23_tail_slow(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

ACNH_ALWAYS_INLINE void t23_tail(Cpu *c, uint64_t target) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(!__builtin_constant_p(target), 0)) {
        if (target == 0x01050110ull) {
            c->x[0] += 0x24ull;
            return;
        }
        if (target == 0x02c78c20ull || target == 0x010019c0ull || target == 0x0173b8b0ull) {
            return;
        }
    }
#endif
    t23_tail_slow(c, target);
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t23_direct_call(Cpu *c, void (*fn)(Cpu *), uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}
#endif

// Forward declarations for direct internal calls
void hle_game_0176ad10(Cpu *c);
void hle_game_01739d70(Cpu *c);
void hle_game_01684780(Cpu *c);
void hle_game_01684030(Cpu *c);
void hle_game_0177ac10(Cpu *c);
void hle_game_02ab8440(Cpu *c);
void hle_game_0173c520(Cpu *c);
void hle_game_01719a00(Cpu *c);
void hle_game_0173fae0(Cpu *c);
void hle_game_02653ec0(Cpu *c);
void hle_game_026566b0(Cpu *c);
void hle_game_0264ec50(Cpu *c);
void hle_game_026475e0(Cpu *c);
void hle_game_0264f4e0(Cpu *c);
void hle_game_02655ce0(Cpu *c);
void hle_game_0264ad00(Cpu *c);
void hle_game_02c57340(Cpu *c);
void hle_game_02c57390(Cpu *c);
void hle_game_01158680(Cpu *c);

// ============================================================================
// Shared sead::SafeString helpers (inlines 0x02990780 + 0x010019c0 RET + memcpy)
// ============================================================================

// Exact inlined 0x02990780: *(buf + (int32_t)cap - 1) = 0
ACNH_ALWAYS_INLINE void t23_assure_term_02990780(uint8_t *m, uint32_t s_va) {
    uint32_t buf = m_ldp32(m, s_va + 8u);
    int32_t  cap = (int32_t)m_ld32(m, s_va + 0x10u);
    m_st8(m, (uint32_t)((int64_t)buf + (int64_t)cap - 1ll), 0u);
}

// Fast-path virtual call s->vtable[+0x18](s):
//   - 0x010019c0 (sead::SafeStringBase::assureTerminationImpl_): 1-insn `ret`
//   - 0x02990780 (sead::BufferedSafeStringBase::assureTerminationImpl_): 5-insn leaf
//   - Any custom override: fallback via t23_call
ACNH_ALWAYS_INLINE void t23_safestr_v18(Cpu *c, uint32_t s_va, uint64_t ret_lr) {
    uint8_t *m = c->mem;
    uint32_t vt = m_ldp32(m, s_va);
    uint64_t fn = m_ld64(m, vt + 0x18u);
    if (__builtin_expect(fn == 0x010019c0ull, 1)) {
        return;
    }
    if (__builtin_expect(fn == 0x02990780ull, 1)) {
        t23_assure_term_02990780(m, s_va);
        return;
    }
    c->x[0] = (uint64_t)s_va;
    t23_call(c, fn, ret_lr);
}

// Exact sead::BufferedSafeStringBase::copy(dst, src) matching ARM64 3-byte unrolled
// scan with 0x80000 cap (lsr (len+2), #19) + native memcpy + terminator byte.
ACNH_ALWAYS_INLINE void t23_safestr_copy(Cpu *c, uint32_t dst_str_va, uint32_t src_str_va,
                                         uint8_t term, uint64_t lr1, uint64_t lr2) {
    uint8_t *m = c->mem;
    uint32_t dst_buf = m_ldp32(m, dst_str_va + 8u);
    t23_safestr_v18(c, src_str_va, lr1);
    uint32_t src_buf1 = m_ldp32(m, src_str_va + 8u);
    if (__builtin_expect(dst_buf == src_buf1, 0)) {
        return;
    }
    t23_safestr_v18(c, src_str_va, lr2);
    uint32_t src_buf2 = m_ldp32(m, src_str_va + 8u);
    const uint8_t *scan = m + src_buf2;
    uint32_t len = 0u;
    for (;;) {
        if (scan[len] == term) {
            break;
        }
        if (scan[len + 1u] == term) {
            len += 1u;
            break;
        }
        if (scan[len + 2u] == term) {
            len += 2u;
            break;
        }
        uint32_t check = len + 2u;
        len += 3u;
        if ((check >> 19) != 0u) {
            len = 0u;
            break;
        }
    }
    int32_t cap = (int32_t)m_ld32(m, dst_str_va + 0x10u);
    int32_t n   = ((int32_t)len < cap) ? (int32_t)len : (cap - 1);
    if (n > 0) {
        memcpy(m + dst_buf, m + src_buf1, (size_t)n);
    }
    m_st8(m, (uint32_t)((int64_t)dst_buf + (int64_t)n), term);
}

// ============================================================================
// Group 1 — 32-Manager Pre-Tick & Post-Tick Loops + Hot Leaf Virtual Methods
// ============================================================================

// Returns 1 iff `fn` is an empty 1-insn ARM64 `ret` (0xD65F03C0) virtual stub in `main` .text.
// On Wii U (`!GAME_HOT_HLE_STANDALONE`), `main` .text (< GUEST_LO = 0x03200000) is reclaimed,
// so use the complete NSO-verified static whitelist across all 56 WorldMgr sub-manager vtables!
ACNH_ALWAYS_INLINE int t23_is_pretick_noop(const uint8_t *m, uint64_t fn) {
#ifdef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(fn >= 0x01000000ull && fn < 0x03211a60ull && ((fn & 3ull) == 0ull), 1)) {
        return (m_ld32(m, (uint32_t)fn) == 0xd65f03c0u) ? 1 : 0;
    }
    return 0;
#else
    (void)m;
    switch (fn) {
    case 0x010019c0ull:
    case 0x01661880ull:
    case 0x01663650ull:
    case 0x0167f060ull:
    case 0x016805c0ull:
    case 0x0168e5d0ull:
    case 0x017199f0ull:
    case 0x0171bc20ull:
    case 0x0173a1b0ull:
    case 0x0173b310ull:
    case 0x0173b850ull:
    case 0x0173b8b0ull:
    case 0x01764aa0ull:
    case 0x0176a640ull:
    case 0x01793750ull:
        return 1;
    default:
        return 0;
    }
#endif
}

// Returns 1 iff `fn` is an empty 1-insn `ret` stub OR the verified 2-insn 0x01713330->0x02650550
// RET thunk (NSO-verified static whitelist on Wii U -> zero guest reads < GUEST_LO!).
ACNH_ALWAYS_INLINE int t23_is_posttick_noop(const uint8_t *m, uint64_t fn) {
#ifdef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(fn == 0x01713330ull, 0)) {
        return 1;
    }
    if (__builtin_expect(fn >= 0x01000000ull && fn < 0x03211a60ull && ((fn & 3ull) == 0ull), 1)) {
        return (m_ld32(m, (uint32_t)fn) == 0xd65f03c0u) ? 1 : 0;
    }
    return 0;
#else
    (void)m;
    switch (fn) {
    case 0x010019c0ull:
    case 0x01661890ull:
    case 0x01663660ull:
    case 0x0166dbd0ull:
    case 0x01672450ull:
    case 0x0167d190ull:
    case 0x0167f070ull:
    case 0x016805d0ull:
    case 0x01684860ull:
    case 0x016909a0ull:
    case 0x01713330ull:
    case 0x0171bc30ull:
    case 0x017348c0ull:
    case 0x0173b0e0ull:
    case 0x0173b860ull:
    case 0x0173b8b0ull:
    case 0x0173f2f0ull:
    case 0x01764ab0ull:
    case 0x0176a650ull:
    case 0x0176ad60ull:
        return 1;
    default:
        return 0;
    }
#endif
}

#ifndef GAME_HOT_HLE_STANDALONE
// Wave O Arch 4 Cut C6: Cached active non-noop slot bitmask for SceneMgr::preTick32 (Core-1-only
// Step #2 of MainScene::calc). Invalidates immediately whenever self or any of the 32 slot
// pointers changes, avoiding ~22 remote vtable dereferences per frame on null/noop slots!
typedef struct T23PreTickSlotCache {
    uint32_t self_va;
    uint32_t heap_epoch;
    uint32_t active_mask;
    uint32_t slot_objs[32];
    uint32_t slot_vtbls[32];
    uint64_t slot_fns[32];
    uint8_t  field_sound_slot;
    uint8_t  valid;
} T23PreTickSlotCache;

static T23PreTickSlotCache s_t23_pretick_cache;

// Wave Q6: Core-0 offload callback for FieldSound (0x017129d0) during Step #2 (0x01794d70).
// NSO audit confirmed FieldSound is 100% data-disjoint from 0x0166b970 (mProcGrass),
// 0x0173f7b0 (GridAABB), 0x01684780/0x01777c20 (WorldEnv/PanoramaEnv — which share unlocked
// s_st.pan_cache so 0x01684780 stays strictly on Core 1!), and Window C Core-2 (#6+#7).
static void t23_c0_field_sound(Cpu *c, uint64_t fs_obj, uint64_t unused) {
    (void)unused;
    c->x[0] = fs_obj;
    t23_direct_call(c, hle_game_017129d0, 0x01794da4ull);
}
#endif

// 1. 0x01794d70: 32-manager pre-tick loop (vtable[+0x30])
ACNH_HOT void hle_game_01794d70(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t cnt = m_ld32(m, self + 0x140u) + 1u;
    m_st32(m, self + 0x140u, cnt);

    uint32_t slots = self + 0x40u;
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t heap_ep = rt_heap_destroy_epoch();
    int cache_hit = (s_t23_pretick_cache.valid != 0u &&
                     s_t23_pretick_cache.heap_epoch == heap_ep &&
                     s_t23_pretick_cache.self_va == self);
    if (__builtin_expect(cache_hit, 1)) {
        uint32_t diff = 0u;
        const uint32_t *cached = s_t23_pretick_cache.slot_objs;
        for (uint32_t i = 0u; i < 32u; i += 4u) {
            uint32_t off = slots + (i << 3);
            diff |= (m_ldp32(m, off + 0x00u) ^ cached[i + 0u]) |
                    (m_ldp32(m, off + 0x08u) ^ cached[i + 1u]) |
                    (m_ldp32(m, off + 0x10u) ^ cached[i + 2u]) |
                    (m_ldp32(m, off + 0x18u) ^ cached[i + 3u]);
        }
        if (__builtin_expect(diff != 0u, 0)) {
            cache_hit = 0;
        }
    }
    if (__builtin_expect(!cache_hit, 0)) {
        uint32_t mask = 0u;
        uint8_t  fs_slot = 0xffu;
        for (uint32_t i = 0u; i < 32u; i++) {
            uint32_t obj = m_ldp32(m, slots + (i << 3));
            s_t23_pretick_cache.slot_objs[i] = obj;
            if (obj == 0u) {
                s_t23_pretick_cache.slot_vtbls[i] = 0u;
                s_t23_pretick_cache.slot_fns[i]   = 0ull;
                continue;
            }
            uint32_t vt = m_ldp32(m, obj);
            uint64_t fn = m_ld64(m, vt + 0x30u);
            s_t23_pretick_cache.slot_vtbls[i] = vt;
            s_t23_pretick_cache.slot_fns[i]   = fn;
            if (!t23_is_pretick_noop(m, fn)) {
                mask |= (1u << i);
                if (fn == 0x017129d0ull) {
                    fs_slot = (uint8_t)i;
                }
            }
        }
        s_t23_pretick_cache.self_va          = self;
        s_t23_pretick_cache.heap_epoch       = heap_ep;
        s_t23_pretick_cache.active_mask      = mask;
        s_t23_pretick_cache.field_sound_slot = fs_slot;
        s_t23_pretick_cache.valid            = 1u;
    }

    uint32_t rem = s_t23_pretick_cache.active_mask;
    uint32_t fs_offload_core = 0u; // 0 = Core 1 inline, 1 = AcnhMsC0, 2 = AcnhMsC2
    uint8_t fs_i = s_t23_pretick_cache.field_sound_slot;
    if (__builtin_expect(cnt > 2u && fs_i < 32u &&
                         (rem & (1u << fs_i)) != 0u &&
                         (rem & ~(1u << fs_i)) != 0u, 1)) {
        uint32_t fs_obj = m_ldp32(m, slots + ((uint32_t)fs_i << 3));
        if (__builtin_expect(fs_obj != 0u &&
                             fs_obj == s_t23_pretick_cache.slot_objs[fs_i] &&
                             m_ldp32(m, fs_obj) == s_t23_pretick_cache.slot_vtbls[fs_i], 1)) {
            // Wave Q13 + Wave Q17: Never steal Core-0 L2 during active GX2 replay / pending FIFO
            // or extreme rep_ms > 3.0f; route cleanly to Core 2 (if AcnhMsC2 is free) or Core 1 fallback!
            if (!t23_gx2_heavy_core0() &&
                t12_c0_mainscene_submit_bg(t23_c0_field_sound, (uint64_t)fs_obj, 0ull)) {
                fs_offload_core = 1u;
            } else if (t12_c2_mainscene_submit(t23_c0_field_sound, (uint64_t)fs_obj, 0ull)) {
                fs_offload_core = 2u;
            }
            if (fs_offload_core != 0u) {
                rem &= ~(1u << fs_i);
            }
        }
    }

    while (rem != 0u) {
        uint32_t i = (uint32_t)__builtin_ctz(rem);
        rem &= rem - 1u;
        uint32_t obj = m_ldp32(m, slots + (i << 3));
        if (__builtin_expect(obj == 0u, 0)) {
            s_t23_pretick_cache.valid = 0u;
            continue;
        }
        uint32_t vt = m_ldp32(m, obj);
        uint64_t fn;
        if (__builtin_expect(obj == s_t23_pretick_cache.slot_objs[i] &&
                             vt == s_t23_pretick_cache.slot_vtbls[i], 1)) {
            fn = s_t23_pretick_cache.slot_fns[i];
        } else {
            s_t23_pretick_cache.valid = 0u;
            fn = m_ld64(m, vt + 0x30u);
            if (t23_is_pretick_noop(m, fn)) {
                continue;
            }
        }
        c->x[0] = (uint64_t)obj;
        if (fn == 0x0173f7b0ull) {
            t23_direct_call(c, hle_game_0173f7b0, 0x01794da4ull);
        } else if (fn == 0x0176ad10ull) {
            t23_direct_call(c, hle_game_0176ad10, 0x01794da4ull);
        } else if (fn == 0x01739d70ull) {
            t23_direct_call(c, hle_game_01739d70, 0x01794da4ull);
        } else if (fn == 0x01684780ull) {
            t23_direct_call(c, hle_game_01684780, 0x01794da4ull);
        } else if (fn == 0x017129d0ull) {
            t23_direct_call(c, hle_game_017129d0, 0x01794da4ull);
        } else if (fn == 0x0166b970ull) {
            t23_direct_call(c, acnh_perf_gate_proc_grass, 0x01794da4ull);
        } else {
            t23_call(c, fn, 0x01794da4ull);
        }
    }
    if (fs_offload_core == 1u) {
        t12_c0_mainscene_join();
    } else if (fs_offload_core == 2u) {
        t12_c2_mainscene_join();
    }
#else
    for (uint32_t off = 0u; off < 0x100u; off += 8u) {
        uint32_t obj = m_ldp32(m, slots + off);
        if (obj == 0u) {
            continue;
        }
        uint32_t vt = m_ldp32(m, obj);
        uint64_t fn = m_ld64(m, vt + 0x30u);
        if (t23_is_pretick_noop(m, fn)) {
            continue;
        }
        c->x[0] = (uint64_t)obj;
        t23_call(c, fn, 0x01794da4ull);
    }
#endif
}

#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q8 Rank 5.3: Cached active non-noop slot bitmask for SceneMgr::postTick32 (Step #20).
// Single-writer per frame (runs on Core 2 Window A or Core 1 fallback, joined before next frame).
// Validates self_va + all 32 slot pointers and skips ~28 null/no-op slots in O(1) via __builtin_ctz!
typedef struct T23PostTickSlotCache {
    uint32_t self_va;
    uint32_t heap_epoch;
    uint32_t active_mask;
    uint32_t slot_objs[32];
    uint32_t slot_vtbls[32];
    uint64_t slot_fns[32];
    uint8_t  valid;
} T23PostTickSlotCache;

static T23PostTickSlotCache s_t23_posttick_cache;
#endif

// 2. 0x01794dc0: 32-manager post-tick loop (vtable[+0x38])
ACNH_HOT void hle_game_01794dc0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self  = (uint32_t)c->x[0];
    uint32_t slots = self + 0x40u;
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t heap_ep = rt_heap_destroy_epoch();
    int cache_hit = (s_t23_posttick_cache.valid != 0u &&
                     s_t23_posttick_cache.heap_epoch == heap_ep &&
                     s_t23_posttick_cache.self_va == self);
    if (__builtin_expect(cache_hit, 1)) {
        uint32_t diff = 0u;
        const uint32_t *cached = s_t23_posttick_cache.slot_objs;
        for (uint32_t i = 0u; i < 32u; i += 4u) {
            uint32_t off = slots + (i << 3);
            diff |= (m_ldp32(m, off + 0x00u) ^ cached[i + 0u]) |
                    (m_ldp32(m, off + 0x08u) ^ cached[i + 1u]) |
                    (m_ldp32(m, off + 0x10u) ^ cached[i + 2u]) |
                    (m_ldp32(m, off + 0x18u) ^ cached[i + 3u]);
        }
        if (__builtin_expect(diff != 0u, 0)) {
            cache_hit = 0;
        }
    }
    if (__builtin_expect(!cache_hit, 0)) {
        uint32_t mask = 0u;
        for (uint32_t i = 0u; i < 32u; i++) {
            uint32_t obj = m_ldp32(m, slots + (i << 3));
            s_t23_posttick_cache.slot_objs[i] = obj;
            if (obj == 0u) {
                s_t23_posttick_cache.slot_vtbls[i] = 0u;
                s_t23_posttick_cache.slot_fns[i]   = 0ull;
                continue;
            }
            uint32_t vt = m_ldp32(m, obj);
            uint64_t fn = m_ld64(m, vt + 0x38u);
            s_t23_posttick_cache.slot_vtbls[i] = vt;
            s_t23_posttick_cache.slot_fns[i]   = fn;
            if (!t23_is_posttick_noop(m, fn)) {
                mask |= (1u << i);
            }
        }
        s_t23_posttick_cache.self_va     = self;
        s_t23_posttick_cache.heap_epoch  = heap_ep;
        s_t23_posttick_cache.active_mask = mask;
        s_t23_posttick_cache.valid       = 1u;
    }

    uint32_t rem = s_t23_posttick_cache.active_mask;
    while (rem != 0u) {
        uint32_t i = (uint32_t)__builtin_ctz(rem);
        rem &= rem - 1u;
        uint32_t obj = m_ldp32(m, slots + (i << 3));
        if (__builtin_expect(obj == 0u, 0)) {
            s_t23_posttick_cache.valid = 0u;
            continue;
        }
        uint32_t vt = m_ldp32(m, obj);
        uint64_t fn;
        if (__builtin_expect(obj == s_t23_posttick_cache.slot_objs[i] &&
                             vt == s_t23_posttick_cache.slot_vtbls[i], 1)) {
            fn = s_t23_posttick_cache.slot_fns[i];
        } else {
            s_t23_posttick_cache.valid = 0u;
            fn = m_ld64(m, vt + 0x38u);
            if (t23_is_posttick_noop(m, fn)) {
                continue;
            }
        }
        c->x[0] = (uint64_t)obj;
        if (fn == 0x0173c520ull) {
            t23_direct_call(c, hle_game_0173c520, 0x01794de8ull);
        } else if (fn == 0x01719a00ull) {
            t23_direct_call(c, hle_game_01719a00, 0x01794de8ull);
        } else if (fn == 0x0173fae0ull) {
            t23_direct_call(c, hle_game_0173fae0, 0x01794de8ull);
        } else if (fn == 0x0166c2a0ull) {
            t23_direct_call(c, hle_game_0166c2a0, 0x01794de8ull);
        } else {
            t23_call(c, fn, 0x01794de8ull);
        }
    }
#else
    for (uint32_t off = 0u; off < 0x100u; off += 8u) {
        uint32_t obj = m_ldp32(m, slots + off);
        if (obj == 0u) {
            continue;
        }
        uint32_t vt = m_ldp32(m, obj);
        uint64_t fn = m_ld64(m, vt + 0x38u);
        if (t23_is_posttick_noop(m, fn)) {
            continue;
        }
        c->x[0] = (uint64_t)obj;
        t23_call(c, fn, 0x01794de8ull);
    }
#endif
}

// 3. 0x0176ad10: Manager slot 5 pre-tick (19i + inlined 12i 0x01794f30 -> 0 calls!)
ACNH_HOT void hle_game_0176ad10(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t mgr_slot = m_ldp32(m, 0x042d0780u);
    uint32_t mgr = m_ldp32(m, mgr_slot);
    // Inlined 0x01794f30(mgr, 0)
    uint32_t p58 = m_ldp32(m, mgr + 0x58u);
    if (p58 == 0u) {
        return;
    }
    uint32_t res = m_ldp32(m, p58 + 0xe88u);
    if (res == 0u) {
        return;
    }
    uint32_t mode = m_ld32(m, 0x04498fdcu);
    uint32_t dst  = m_ldp32(m, res + 0x118u);
    uint32_t val  = (mode == 3u) ? 0x800u : 0x600u;
    m_st32(m, dst + 0x17c0u, val);
    m_st32(m, dst + 0x17e0u, val);
}

// 4. 0x01739d70: Manager slot 8 pre-tick (19i, 5-insn early-out for frame > 2!)
ACNH_HOT void hle_game_01739d70(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t mgr  = m_ldp32(m, m_ldp32(m, 0x042d0780u));
    int32_t  cnt  = (int32_t)m_ld32(m, mgr + 0x140u);
    if (__builtin_expect(cnt > 2, 1)) {
        return;
    }
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x20ull);
    c->sp = (uint64_t)sp_va;
    uint64_t vt = m_ld64(m, 0x042d3fa8u) + 0x10ull;
    m_st64(m, sp_va + 8u, vt);
    c->x[0] = (uint64_t)(self + 0x58u);
    c->x[1] = (uint64_t)(sp_va + 8u);
    t23_call(c, 0x017998d0ull, 0x01739db0ull);
    c->sp = saved_sp;
}

// 5. 0x01684780: Manager slot 10 pre-tick (53i, dual PtrArray loop -> 0x01684030)
ACNH_HOT void hle_game_01684780(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];

    int32_t n0 = (int32_t)m_ld32(m, self + 0x38u);
    if (n0 >= 1) {
        uint64_t last = (uint64_t)(uint32_t)n0 - 1ull;
        uint64_t i    = 0ull;
        uint32_t cur_n = (uint32_t)n0;
        for (;;) {
            if (i < (uint64_t)cur_n) {
                uint32_t arr = m_ldp32(m, self + 0x40u);
                c->x[0] = m_ld64(m, arr + (uint32_t)(i << 3));
#ifndef GAME_HOT_HLE_STANDALONE
                t23_direct_call(c, hle_game_01684030, 0x016847d0ull);
#else
                t23_call(c, 0x01684030ull, 0x016847d0ull);
#endif
            } else {
                c->x[0] = 0ull;
#ifndef GAME_HOT_HLE_STANDALONE
                t23_direct_call(c, hle_game_01684030, 0x016847e4ull);
#else
                t23_call(c, 0x01684030ull, 0x016847e4ull);
#endif
            }
            if (i == last) {
                break;
            }
            cur_n = m_ld32(m, self + 0x38u);
            i += 1ull;
        }
    }

    int32_t n1 = (int32_t)m_ld32(m, self + 0x448u);
    if (n1 >= 1) {
        uint64_t last = (uint64_t)(uint32_t)n1 - 1ull;
        uint64_t i    = 0ull;
        uint32_t cur_n = (uint32_t)n1;
        for (;;) {
            if (i < (uint64_t)cur_n) {
                uint32_t arr = m_ldp32(m, self + 0x450u);
                c->x[0] = m_ld64(m, arr + (uint32_t)(i << 3));
#ifndef GAME_HOT_HLE_STANDALONE
                t23_direct_call(c, hle_game_01684030, 0x01684828ull);
#else
                t23_call(c, 0x01684030ull, 0x01684828ull);
#endif
            } else {
                c->x[0] = 0ull;
#ifndef GAME_HOT_HLE_STANDALONE
                t23_direct_call(c, hle_game_01684030, 0x0168483cull);
#else
                t23_call(c, 0x01684030ull, 0x0168483cull);
#endif
            }
            if (i == last) {
                break;
            }
            cur_n = m_ld32(m, self + 0x448u);
            i += 1ull;
        }
    }
}

// 5b. 0x0177ac10: PanoramaEnv blend factor (12i pure FP leaf, called 4x/f from 0x01684030)
ACNH_HOT void hle_game_0177ac10(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0      = (uint32_t)c->x[0];
    float    s0      = m_ldf32(m, x0 + 0xf4u);
    float    s1      = m_ldf32(m, x0 + 0xf8u);
    s1 = s1 + (-0.5f);
    // Exact ARM64 fmax s1, s1, #0.0 (propagates NaN; fmax(-0.0, +0.0) = +0.0)
    if (s1 == s1) {
        s1 = (s1 > 0.0f) ? s1 : 0.0f;
    }
    s1 = s1 + s1;
    s0 = s0 + s1;
    // Exact ARM64 fmin s1, s0, #1.0 (propagates NaN)
    float s_min = s0;
    if (s0 == s0) {
        s_min = (s0 < 1.0f) ? s0 : 1.0f;
    }
    // Exact ARM64 fcmp s0, #0.0; fcsel s0, +0.0, s_min, mi (mi => s0 < 0.0)
    float res = (s0 < 0.0f) ? 0.0f : s_min;
    v_set_f32_zero_hi(c, 0u, res);
}

// 5c. 0x01684030: PanoramaEnv::calc (100i, called 4x/f from 0x01684780; Wave Q8 Rank 5.2)
// Preserves exact ret_lr=0x016840b0 on 0x01768dc0 so acnh_perf_hooks 5M PanoramaEnv hook matches!
ACNH_HOT void hle_game_01684030(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t sp       = saved_sp - 0x40ull;
    c->sp             = sp;

    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t p210 = m_ld64(m, x19 + 0x210u);
    if (p210 != 0ull && m_ld8(m, x19 + 0x218u) == 0u) {
        uint64_t x20   = m_ld64(m, (uint32_t)p210 + 0x10u);
        uint64_t fn158 = m_ld64(m, m_ldp32(m, x19) + 0x158u);
        c->x[0] = (uint64_t)x19;
        c->x[1] = 0ull;
        t23_call(c, fn158, 0x01684070ull);
        uint64_t x21 = c->x[0];

        fn158   = m_ld64(m, m_ldp32(m, x19) + 0x158u);
        c->x[0] = (uint64_t)x19;
        c->x[1] = 1ull;
        t23_call(c, fn158, 0x01684088ull);
        uint64_t x22 = c->x[0];

        uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d0780u));
        c->x[0] = m_ld64(m, mgr + 0x70u);
#ifndef GAME_HOT_HLE_STANDALONE
        hle_game_0177ac10(c);
#else
        t23_call(c, 0x0177ac10ull, 0x016840a0ull);
#endif
        c->x[0] = x20;
        c->x[1] = x21;
        c->x[2] = x22;
#ifndef GAME_HOT_HLE_STANDALONE
        t23_direct_call(c, acnh_perf_gate_panorama_env, 0x016840b0ull);
#else
        t23_call(c, 0x01768dc0ull, 0x016840b0ull);
#endif
    }

    uint32_t g1_va = m_ldp32(m, 0x042e7538u);
    if ((m_ld8(m, g1_va) & 1u) == 0u) {
        c->x[0] = (uint64_t)g1_va;
        t23_call(c, 0x0320e3e0ull, 0x0168413cull);
        if ((uint32_t)c->x[0] != 0u) {
            uint32_t x21_t = m_ldp32(m, 0x042e7540u);
            m_st32(m, x21_t, 0u);
            m_st64(m, x21_t + 8u, 0ull);
            t23_call(c, 0x0298b8f0ull, 0x01684154ull);
            uint64_t x20_cs = c->x[0];
            t23_call(c, 0x029a25a0ull, 0x0168415cull);
            if (m_ld64(m, x21_t + 8u) == 0ull) {
                uint32_t g2_va = m_ldp32(m, 0x042e7548u);
                if ((m_ld8(m, g2_va) & 1u) == 0u) {
                    c->x[0] = (uint64_t)g2_va;
                    t23_call(c, 0x0320e3e0ull, 0x016841acull);
                    if ((uint32_t)c->x[0] != 0u) {
                        uint32_t tbl_va = m_ldp32(m, 0x042e7550u);
                        m_st64(m, tbl_va + 0x00u, 0x0000000200000001ull);
                        m_st64(m, tbl_va + 0x08u, 0x0000000800000004ull);
                        m_st64(m, tbl_va + 0x10u, 0x0000002000000010ull);
                        m_st64(m, tbl_va + 0x18u, 0x4000000020000000ull);
                        c->x[0] = (uint64_t)m_ldp32(m, 0x042e7548u);
                        t23_call(c, 0x0320e3f0ull, 0x016841ecull);
                    }
                }
                m_st32(m, x21_t, 8u);
                m_st64(m, x21_t + 8u, m_ld64(m, 0x042e7550u));
            }
            c->x[0] = x20_cs;
            t23_call(c, 0x029a25c0ull, 0x01684190ull);
            c->x[0] = (uint64_t)m_ldp32(m, 0x042e7538u);
            t23_call(c, 0x0320e3f0ull, 0x0168419cull);
        }
    }

    uint32_t x10 = m_ldp32(m, 0x042e7540u);
    int64_t  x9  = (int64_t)(int32_t)m_ld32(m, x10);
    uint32_t w8  = 0u;
    if (x9 >= 1) {
        uint32_t arr = m_ldp32(m, x10 + 8u);
        for (int64_t i = 0; i < x9; i++) {
            if (m_ld32(m, arr + (uint32_t)(i << 2)) == 1u) {
                w8 = ((uint32_t)i == 0xffffffffu) ? 0u : (uint32_t)i;
                break;
            }
        }
    }
    m_st32(m, (uint32_t)sp + 8u, w8);

    uint64_t fn168 = m_ld64(m, m_ldp32(m, x19) + 0x168u);
    c->x[0] = (uint64_t)x19;
    c->x[1] = sp + 8ull;
    t23_call(c, fn168, 0x0168411cull);

    c->sp = saved_sp;
}

// 5d. 0x02ab8440: gsys::Model::setFlag281_283 (5i pure leaf, called by 0x01719a00/t53/t36)
ACNH_HOT void hle_game_02ab8440(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint8_t  w8  = m_ld8(m, x0 + 0x281u) | 4u;
    m_st8(m, x0 + 0x283u, (uint8_t)c->x[1]);
    m_st8(m, x0 + 0x281u, w8);
}

// Inlined 0x01795ae0(mgr, idx) helper for 0x0173c520
ACNH_ALWAYS_INLINE uint32_t helper_01795ae0(const uint8_t *m, uint32_t mgr, uint32_t idx) {
    uint32_t p50 = m_ldp32(m, mgr + 0x50u);
    if (p50 == 0u) {
        return 0u;
    }
    uint32_t base_e = p50 + 0x38u;
    uint32_t elem   = (idx < 2u) ? (base_e + idx * 0x348u) : base_e;
    return m_ldp32(m, elem + 0x50u);
}

// 6. 0x0173c520: Manager slot 7 post-tick (40i + inlined 13i 0x01795ae0 -> 0 calls!)
ACNH_HOT void hle_game_0173c520(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self     = (uint32_t)c->x[0];
    uint32_t mgr_slot = m_ldp32(m, 0x042d0780u);

    uint32_t r0 = helper_01795ae0(m, m_ldp32(m, mgr_slot), 0u);
    if (r0 != 0u) {
        m_st32(m, r0 + 0x514u, m_ld32(m, self + 0x40u));
        m_st32(m, r0 + 0x51cu, m_ld32(m, self + 0x3cu));
        m_st32(m, r0 + 0x518u, m_ld32(m, self + 0x38u));
        m_st32(m, r0 + 0x6f8u, m_ld32(m, self + 0x50u));
        m_st32(m, r0 + 0x6fcu, m_ld32(m, self + 0x54u));
        m_st32(m, r0 + 0x700u, m_ld32(m, self + 0x58u));
    }

    uint32_t r1 = helper_01795ae0(m, m_ldp32(m, mgr_slot), 1u);
    if (r1 != 0u) {
        m_st32(m, r1 + 0x514u, m_ld32(m, self + 0x40u));
        m_st32(m, r1 + 0x51cu, 0u);
        m_st32(m, r1 + 0x518u, m_ld32(m, self + 0x38u));
        m_st32(m, r1 + 0x6f8u, m_ld32(m, self + 0x50u));
        m_st32(m, r1 + 0x6fcu, m_ld32(m, self + 0x54u));
        m_st32(m, r1 + 0x700u, m_ld32(m, self + 0x58u));
    }
}

// 7. 0x01719a00: Manager slot 19 post-tick (14i, 2-insn early-out on flag==0)
ACNH_HOT void hle_game_01719a00(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    if (m_ld8(m, self + 0x770u) == 0u) {
        return;
    }
    uint32_t x19 = m_ldp32(m, self + 0x80u);
#ifndef GAME_HOT_HLE_STANDALONE
    // Inlined 0x02ab8440(x19, 3) -> 0 COLD RPL dispatch!
    m_st8(m, x19 + 0x283u, 3u);
    m_st8(m, x19 + 0x281u, m_ld8(m, x19 + 0x281u) | 4u);
    c->x[0] = (uint64_t)x19;
    hle_game_02ab8640(c);
#else
    c->x[0] = (uint64_t)x19;
    c->x[1] = 3ull;
    t23_call(c, 0x02ab8440ull, 0x01719a24ull);
    c->x[0] = (uint64_t)x19;
    t23_tail(c, 0x02ab8640ull);
#endif
}

// 8. 0x0173fae0: Manager slot 9 post-tick (34i, inlines 0x029904f0 -> 0x010d1e00)
ACNH_HOT void hle_game_0173fae0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self     = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x70ull);
    c->sp = (uint64_t)sp_va;

    uint64_t vtbl_ss = m_ld64(m, 0x042d0668u) + 0x10ull;

    m_st16(m, sp_va + 0x18u, 0u);
    m_st64(m, sp_va + 0x20u, (uint64_t)(self + 0x7a8570u));
    m_st64(m, sp_va + 0x28u, 0ull);
    m_st64(m, sp_va + 0x30u, 0ull);
    m_st64(m, sp_va + 0x38u, 0ull);
    m_st64(m, sp_va + 0x40u, (uint64_t)(self + 0x7a84d8u));
    m_st64(m, sp_va + 0x48u, 0ull);
    m_st64(m, sp_va + 0x50u, vtbl_ss);
    // Inlined 0x029904f0(sp_va + 0x50, sp_va + 0x08): copies 0x0396a3d7 into [sp_va + 0x58]
    m_st64(m, sp_va + 0x08u, vtbl_ss);
    m_st64(m, sp_va + 0x10u, 0x0396a3d7ull);
    m_st64(m, sp_va + 0x58u, 0x0396a3d7ull);

    uint32_t job_mgr = m_ldp32(m, m_ldp32(m, 0x042d3c90u));
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave W.4 Tent Light Fix 2B: Snapshot active ModelBindLight owner gsys::Model* VAs.
    // Verified directly from f_173d820 (hot_0_t2_065.c:1717-1739) & f_173fb70 (main_p1_050.c:30927-30975):
    //   count = [self + 0x7a6498], arr = [self + 0x7a64a0], mbl = [arr + i*8], model = [mbl + 0x28]
    //   (whereas [mbl + 0x10] is the EnvObj/PointLight; [mbl + 0x28] is gsys::Model* with +0x281/+0x283).
    {
        uint32_t mbl_buf[64];
        uint32_t mbl_n  = 0u;
        uint64_t self64 = (uint64_t)self;
        if (t23_va_ok(self64 + 0x7a6498ull, 0x10ull)) {
            int32_t raw_cnt = (int32_t)m_ld32(m, self + 0x7a6498u);
            if (raw_cnt > 0) {
                uint32_t cnt = ((uint32_t)raw_cnt > 64u) ? 64u : (uint32_t)raw_cnt;
                uint64_t arr = m_ld64(m, self + 0x7a64a0u);
                if (arr != 0ull && t23_va_ok(arr, (uint64_t)cnt * 8ull)) {
                    uint32_t arr32 = (uint32_t)arr;
                    for (uint32_t i = 0u; i < cnt; i++) {
                        uint64_t mbl = m_ld64(m, arr32 + (i << 3));
                        if (mbl == 0ull || !t23_va_ok(mbl, 0x30ull)) {
                            continue;
                        }
                        uint64_t mdl = m_ld64(m, (uint32_t)mbl + 0x28u);
                        if (mdl == 0ull || !t23_va_ok(mdl, 0x284ull)) {
                            continue;
                        }
                        uint32_t mdl32 = (uint32_t)mdl;
                        bool     dup   = false;
                        for (uint32_t j = 0u; j < mbl_n; j++) {
                            if (mbl_buf[j] == mdl32) {
                                dup = true;
                                break;
                            }
                        }
                        if (!dup) {
                            mbl_buf[mbl_n++] = mdl32;
                        }
                    }
                }
            }
        }
        acnh_perf_set_bind_light_models(mbl_buf, mbl_n);
    }
#endif
    c->x[0] = (uint64_t)job_mgr;
    c->x[1] = (uint64_t)(sp_va + 0x18u);
#ifndef GAME_HOT_HLE_STANDALONE
    t23_direct_call(c, hle_game_010d1e00, 0x0173fb5cull);
#else
    t23_call(c, 0x010d1e00ull, 0x0173fb5cull);
#endif
    c->sp = saved_sp;
}

// ============================================================================
// Group 2 — Field/Terrain/Object Visibility & Grid Query + Leaf Callees
// ============================================================================

// 11. 0x026566b0: Visibility stack context ctor (9i, 0 calls)
ACNH_ALWAYS_INLINE void helper_026566b0(uint8_t *m, uint32_t obj) {
    uint64_t vt = m_ld64(m, 0x04313578u) + 0x10ull;
    m_st64(m, obj + 0x20u, 0ull);
    m_st64(m, obj + 0x08u, 0ull);
    m_st64(m, obj + 0x10u, 0ull);
    m_st64(m, obj + 0x00u, vt);
    m_st16(m, obj + 0x18u, 0x0101u);
}

ACNH_HOT void hle_game_026566b0(Cpu *c) {
    helper_026566b0(c->mem, (uint32_t)c->x[0]);
}

// 12. 0x0264ec50: Visibility init-once guard (16i, 1 indirect call)
ACNH_ALWAYS_INLINE void helper_0264ec50(Cpu *c, uint32_t obj) {
    uint8_t *m = c->mem;
    if (m_ld8(m, obj + 9u) != 0u) {
        return;
    }
    uint32_t inner = m_ldp32(m, obj + 0x10u);
    if (inner == 0u) {
        return;
    }
    uint32_t vt = m_ldp32(m, inner);
    uint64_t fn = m_ld64(m, vt + 0x28u);
    c->x[0] = (uint64_t)inner;
    t23_call(c, fn, 0x0264ec7cull);
    m_st8(m, obj + 9u, 1u);
}

ACNH_HOT void hle_game_0264ec50(Cpu *c) {
    helper_0264ec50(c, (uint32_t)c->x[0]);
}

// 13. 0x026475e0: Grid handle getter (17i + inlined 3i 0x02649c80 -> 0 calls!)
ACNH_ALWAYS_INLINE uint64_t helper_026475e0(const uint8_t *m, uint32_t obj) {
    uint32_t p10 = m_ldp32(m, obj + 0x10u);
    if (p10 == 0u) {
        return 0ull;
    }
    // Inlined 0x02649c80(p10): ubfx w0, [p10 + 8], #1, #1
    if (((m_ld8(m, p10 + 8u) >> 1) & 1u) == 0u) {
        return 0ull;
    }
    return (uint64_t)(m_ldp32(m, obj + 0x10u) + 0x18u);
}

ACNH_HOT void hle_game_026475e0(Cpu *c) {
    c->x[0] = helper_026475e0(c->mem, (uint32_t)c->x[0]);
}

// 14. 0x0264f4e0: Grid update dispatch guard (19i, fast early-out -> 0x0264d8f0)
ACNH_ALWAYS_INLINE void helper_0264f4e0(Cpu *c, uint32_t obj, uint64_t arg1,
                                        uint64_t arg2, uint32_t arg3) {
    uint8_t *m = c->mem;
    if (m_ld32(m, obj + 0x0cu) != 5u) {
        return;
    }
    uint32_t p18 = m_ldp32(m, obj + 0x18u);
    if (p18 == 0u) {
        return;
    }
    if ((m_ld8(m, obj + 8u) & 8u) != 0u) {
        return;
    }
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x30ull);
    c->sp = (uint64_t)sp_va;

    m_st64(m, arg3 + 0x20u, (uint64_t)p18);
    m_st64(m, sp_va + 0x08u, arg1);
    m_st64(m, sp_va + 0x10u, (uint64_t)arg3);
    m_st64(m, sp_va + 0x18u, arg2);
    c->x[0] = (uint64_t)m_ldp32(m, obj + 0x18u);
    c->x[1] = (uint64_t)(sp_va + 8u);
#ifndef GAME_HOT_HLE_STANDALONE
    t23_direct_call(c, hle_game_0264d8f0, 0x0264f520ull);
#else
    t23_call(c, 0x0264d8f0ull, 0x0264f520ull);
#endif
    c->sp = saved_sp;
}

ACNH_HOT void hle_game_0264f4e0(Cpu *c) {
    helper_0264f4e0(c, (uint32_t)c->x[0], c->x[1], c->x[2], (uint32_t)c->x[3]);
}

// Shared inlined 0x02c56a80(x0): tail-calls [[x0 + 0x18]]->vtable[+0x20]([x0 + 0x18])
ACNH_ALWAYS_INLINE uint32_t helper_02c56a80(Cpu *c, uint32_t p30, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t inner = m_ldp32(m, p30 + 0x18u);
    uint32_t vt    = m_ldp32(m, inner);
    uint64_t fn    = m_ld64(m, vt + 0x20u);
    c->x[0] = (uint64_t)inner;
    t23_call(c, fn, ret_lr);
    return (uint32_t)c->x[0];
}

// 17. 0x02c57340: State-5 finalize leaf A (18i + inlined 4i 0x02c56a80)
ACNH_ALWAYS_INLINE void helper_02c57340(Cpu *c, uint32_t obj) {
    const uint8_t *m = c->mem;
    if ((m_ld8(m, obj + 0xd8u) & 2u) != 0u) {
        return;
    }
    uint32_t res = helper_02c56a80(c, m_ldp32(m, obj + 0x30u), 0x02c57360ull);
    if (res == 0u || m_ld8(m, res + 0x78u) == 0u) {
        return;
    }
    c->x[0] = (uint64_t)(obj + 0x80u);
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_02c55260(c);
#else
    t23_tail(c, 0x02c55260ull);
#endif
}

ACNH_HOT void hle_game_02c57340(Cpu *c) {
    helper_02c57340(c, (uint32_t)c->x[0]);
}

// 18. 0x02c57390: State-5 finalize leaf B (22i + inlined 4i 0x02c56a80)
ACNH_ALWAYS_INLINE void helper_02c57390(Cpu *c, uint32_t obj) {
    uint8_t *m = c->mem;
    if ((m_ld8(m, obj + 0xd8u) & 2u) != 0u) {
        return;
    }
    uint32_t res = helper_02c56a80(c, m_ldp32(m, obj + 0x30u), 0x02c573b0ull);
    if (res == 0u || m_ld8(m, res + 0x78u) == 0u) {
        return;
    }
    uint32_t vt = m_ldp32(m, obj);
    uint64_t fn = m_ld64(m, vt + 0x28u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (fn == 0x02c40cb0ull) {
        if (m_ldp32(m, obj + 0x10u) != obj + 8u) {
            c->x[0] = (uint64_t)obj;
            t23_direct_call(c, hle_game_02c40cb0, 0x02c573ccull);
        }
    } else if (fn == 0x02c45c40ull) {
        c->x[0] = (uint64_t)obj;
        t23_direct_call(c, hle_game_02c45c40, 0x02c573ccull);
    } else {
        c->x[0] = (uint64_t)obj;
        t23_call(c, fn, 0x02c573ccull);
    }
    uint8_t flg = m_ld8(m, obj + 0xd8u);
    if ((flg & 4u) != 0u) {
        m_st8(m, obj + 0xd8u, (uint8_t)(flg & 0xfbu));
    }
    if (m_ld64(m, obj + 0x68u) != 0ull) {
        m_st64(m, obj + 0x68u, 0ull);
    }
    if (m_ld64(m, obj + 0x70u) != 0ull) {
        m_st64(m, obj + 0x70u, 0ull);
    }
#else
    c->x[0] = (uint64_t)obj;
    t23_call(c, fn, 0x02c573ccull);
    m_st8(m, obj + 0xd8u, (uint8_t)(m_ld8(m, obj + 0xd8u) & 0xfbu));
    m_st64(m, obj + 0x68u, 0ull);
    m_st64(m, obj + 0x70u, 0ull);
#endif
}

ACNH_HOT void hle_game_02c57390(Cpu *c) {
    helper_02c57390(c, (uint32_t)c->x[0]);
}

// 15. 0x02655ce0 & 16. 0x0264ad00: Identical state-5 finalize helpers (17i each)
ACNH_ALWAYS_INLINE void helper_state5_finalize(Cpu *c, uint32_t obj) {
    uint8_t *m = c->mem;
    if (m_ld32(m, obj + 0x10u) != 5u) {
        return;
    }
    uint32_t p20 = m_ldp32(m, obj + 0x20u);
    if (p20 == 0u) {
        return;
    }
#ifndef GAME_HOT_HLE_STANDALONE
    if ((m_ld8(m, p20 + 0xd8u) & 2u) != 0u) {
        return;
    }
    uint32_t res = helper_02c56a80(c, m_ldp32(m, p20 + 0x30u), 0x02c57360ull);
    if (res == 0u || m_ld8(m, res + 0x78u) == 0u) {
        return;
    }
    c->x[0] = (uint64_t)(p20 + 0x80u);
    t23_direct_call(c, hle_game_02c55260, 0x02c57380ull);
    if ((m_ld8(m, p20 + 0xd8u) & 2u) != 0u) {
        return;
    }
    uint64_t fn = m_ld64(m, m_ldp32(m, p20) + 0x28u);
    if (fn == 0x02c40cb0ull) {
        if (m_ldp32(m, p20 + 0x10u) != p20 + 8u) {
            c->x[0] = (uint64_t)p20;
            t23_direct_call(c, hle_game_02c40cb0, 0x02c573ccull);
        }
    } else if (fn == 0x02c45c40ull) {
        c->x[0] = (uint64_t)p20;
        t23_direct_call(c, hle_game_02c45c40, 0x02c573ccull);
    } else {
        c->x[0] = (uint64_t)p20;
        t23_call(c, fn, 0x02c573ccull);
    }
    uint8_t flg = m_ld8(m, p20 + 0xd8u);
    if ((flg & 4u) != 0u) {
        m_st8(m, p20 + 0xd8u, (uint8_t)(flg & 0xfbu));
    }
    if (m_ld64(m, p20 + 0x68u) != 0ull) {
        m_st64(m, p20 + 0x68u, 0ull);
    }
    if (m_ld64(m, p20 + 0x70u) != 0ull) {
        m_st64(m, p20 + 0x70u, 0ull);
    }
#else
    helper_02c57340(c, p20);
    helper_02c57390(c, p20);
#endif
}

ACNH_HOT void hle_game_02655ce0(Cpu *c) {
    helper_state5_finalize(c, (uint32_t)c->x[0]);
}

ACNH_HOT void hle_game_0264ad00(Cpu *c) {
    helper_state5_finalize(c, (uint32_t)c->x[0]);
}

// 9. 0x02653ec0: Field/Terrain/Object visibility & grid query (4.5-5.0% incl)
ACNH_HOT void hle_game_02653ec0(Cpu *c) {
    uint8_t *m = c->mem;

    // Early-out flag check: (*(*0x042d0e18) + 0x215e8) & 0x10
    uint32_t g_obj = m_ldp32(m, m_ldp32(m, 0x042d0e18u));
    if (__builtin_expect((m_ld8(m, g_obj + 0x215e8u) & 0x10u) != 0u, 0)) {
        return;
    }

    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t x23 = (uint32_t)c->x[2];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x200ull);
    c->sp = (uint64_t)sp_va;
    // x29 = saved_sp - 0x10 = sp_va + 0x1f0; x29 - 0x68 = sp_va + 0x188
    uint32_t arg1_va = sp_va + 0x188u;

    uint32_t p1 = m_ldp32(m, x19);
    uint8_t  w25;
    uint64_t x24;
    uint8_t  w28;
    if (p1 != 0u) {
        w25 = m_ld8(m, p1 + 8u);
        x24 = m_ld64(m, p1 + 0x10u);
        w28 = m_ld8(m, p1 + 0x18u);
    } else {
        w25 = 0u;
        x24 = 0ull;
        w28 = 1u;
    }

    uint64_t vtbl_ss  = m_ld64(m, 0x042d0668u) + 0x10ull;
    uint32_t empty_va = m_ldp32(m, 0x042d0660u);

    // ---- Phase 1: call 0x02655410(x20 + 0x1498, arg1_va, x22) ----
    m_st8 (m, arg1_va + 0u, w25);
    m_st64(m, arg1_va + 8u, x24);

    uint32_t arg2_1 = 0u;
#ifdef GAME_HOT_HLE_STANDALONE
    m_st16(m, sp_va + 0x08u, 0u);
    m_st64(m, sp_va + 0x10u, 0ull);
    m_st64(m, sp_va + 0x18u, 0ull);
    m_st64(m, sp_va + 0x20u, 0ull);
    m_st64(m, sp_va + 0x28u, vtbl_ss);
    m_st64(m, sp_va + 0x30u, (uint64_t)empty_va);
#endif
    if (x23 != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
        m_st16(m, sp_va + 0x08u, 0u);
        m_st64(m, sp_va + 0x28u, vtbl_ss);
#endif
        m_st64(m, sp_va + 0x18u, m_ld64(m, x20 + 0x20u));
        m_st8 (m, sp_va + 0x09u, m_ld8(m, x23 + 1u));
        uint64_t p10 = ((m_ld8(m, x20 + 0x18u) & 0xau) == 2u) ? m_ld64(m, x20 + 0x28u) : 0ull;
        m_st64(m, sp_va + 0x20u, (uint64_t)x20);
        m_st64(m, sp_va + 0x10u, p10);
        // Inlined 0x029904f0(sp_va + 0x28, x23 + 0x10)
        m_st64(m, sp_va + 0x30u, m_ld64(m, x23 + 0x18u));
        arg2_1 = sp_va + 8u;
    }

    uint32_t sub1 = x20 + 0x1498u;
    m_st64(m, sp_va, (uint64_t)sub1);
    c->x[0] = (uint64_t)sub1;
    c->x[1] = (uint64_t)arg1_va;
    c->x[2] = (uint64_t)arg2_1;
#ifndef GAME_HOT_HLE_STANDALONE
    t23_direct_call(c, hle_game_02655410, 0x02653fc8ull);
#else
    t23_call(c, 0x02655410ull, 0x02653fc8ull);
#endif

    // ---- Phase 2: call 0x0264a440(x20 + 0x1548, arg1_va, arg2_2) ----
    m_st8 (m, arg1_va + 0u, w25);
    m_st8 (m, arg1_va + 1u, w28);
    m_st64(m, arg1_va + 8u, x24);

    uint32_t arg2_2 = 0u;
#ifdef GAME_HOT_HLE_STANDALONE
    m_st16(m, sp_va + 0x08u, 0u);
    m_st64(m, sp_va + 0x10u, 0ull);
    m_st64(m, sp_va + 0x18u, 0ull);
    m_st64(m, sp_va + 0x20u, 0ull);
    m_st64(m, sp_va + 0x28u, vtbl_ss);
    m_st64(m, sp_va + 0x30u, (uint64_t)empty_va);
#endif
    if (x23 != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
        m_st16(m, sp_va + 0x08u, 0u);
        m_st64(m, sp_va + 0x28u, vtbl_ss);
#endif
        m_st64(m, sp_va + 0x18u, m_ld64(m, x20 + 0x20u));
        m_st8 (m, sp_va + 0x09u, m_ld8(m, x23 + 1u));
        uint64_t p10 = ((m_ld8(m, x20 + 0x18u) & 0xau) == 2u) ? m_ld64(m, x20 + 0x28u) : 0ull;
        m_st64(m, sp_va + 0x20u, (uint64_t)x20);
        m_st64(m, sp_va + 0x10u, p10);
        // Inlined 0x029904f0(sp_va + 0x28, x23 + 0xa8)
        m_st64(m, sp_va + 0x30u, m_ld64(m, x23 + 0xb0u));
        arg2_2 = sp_va + 8u;
    }

    uint32_t sub2 = x20 + 0x1548u;
    c->x[0] = (uint64_t)sub2;
    c->x[1] = (uint64_t)arg1_va;
    c->x[2] = (uint64_t)arg2_2;
#ifndef GAME_HOT_HLE_STANDALONE
    t23_direct_call(c, hle_game_0264a440, 0x02654050ull);
#else
    t23_call(c, 0x0264a440ull, 0x02654050ull);
#endif

    // ---- Phase 3: call 0x0264ec90(x20 + 0x10, arg1_va, arg2_3) ----
    uint8_t has_any = (m_ld32(m, x20 + 0x14a8u) != 0u || m_ld32(m, x20 + 0x1558u) != 0u) ? 1u : 0u;
    m_st8 (m, arg1_va + 0u, has_any);
    m_st8 (m, arg1_va + 1u, w25);
    m_st64(m, arg1_va + 8u, m_ld64(m, x19));

    uint32_t arg2_3 = 0u;
#ifdef GAME_HOT_HLE_STANDALONE
    {
        uint8_t  term      = m_ld8(m, empty_va);
        uint64_t vtbl_f128 = m_ld64(m, 0x042d1698u) + 0x10ull;
        uint64_t vtbl_f32  = m_ld64(m, 0x042d0680u) + 0x10ull;

        m_st8 (m, sp_va + 0x08u, 0u);
        m_st64(m, sp_va + 0x10u, 0ull);
        m_st64(m, sp_va + 0x18u, 0ull);

        // FixedSafeString<128> A at sp_va + 0x20 (buf = sp_va + 0x34, cap = 0x80)
        m_st64(m, sp_va + 0x20u, vtbl_f128);
        m_st64(m, sp_va + 0x28u, (uint64_t)(sp_va + 0x34u));
        m_st32(m, sp_va + 0x30u, 0x80u);
        m_st8 (m, sp_va + 0x34u + 0x7fu, 0u);
        m_st8 (m, sp_va + 0x34u, term);

        // FixedSafeString<128> B at sp_va + 0xb8 (buf = sp_va + 0xcc, cap = 0x80)
        m_st64(m, sp_va + 0xb8u, vtbl_f128);
        m_st64(m, sp_va + 0xc0u, (uint64_t)(sp_va + 0xccu));
        m_st32(m, sp_va + 0xc8u, 0x80u);
        m_st8 (m, sp_va + 0xccu + 0x7fu, 0u);
        m_st8 (m, sp_va + 0xccu, term);

        // FixedSafeString<32> C at sp_va + 0x150 (buf = sp_va + 0x164, cap = 0x20)
        m_st64(m, sp_va + 0x150u, vtbl_f32);
        m_st64(m, sp_va + 0x158u, (uint64_t)(sp_va + 0x164u));
        m_st32(m, sp_va + 0x160u, 0x20u);
        m_st8 (m, sp_va + 0x164u + 0x1fu, 0u);
        m_st8 (m, sp_va + 0x164u, term);

        if (x23 != 0u) {
            m_st64(m, sp_va + 0x10u, (uint64_t)x20);
            m_st64(m, sp_va + 0x18u, m_ld64(m, x23 + 8u));
            m_st8 (m, sp_va + 0x08u, m_ld8(m, x23 + 1u));
            t23_safestr_copy(c, sp_va + 0x150u, x23 + 0x140u, term, 0x02654148ull, 0x02654164ull);
            t23_safestr_copy(c, sp_va + 0x0b8u, x23 + 0x0a8u, term, 0x02654200ull, 0x0265421cull);
            t23_safestr_copy(c, sp_va + 0x020u, x23 + 0x010u, term, 0x026542b0ull, 0x026542ccull);
            arg2_3 = sp_va + 8u;
        }
    }
#else
    if (x23 != 0u) {
        uint8_t  term      = m_ld8(m, empty_va);
        uint64_t vtbl_f128 = m_ld64(m, 0x042d1698u) + 0x10ull;
        uint64_t vtbl_f32  = m_ld64(m, 0x042d0680u) + 0x10ull;

        m_st8 (m, sp_va + 0x08u, m_ld8(m, x23 + 1u));
        m_st64(m, sp_va + 0x10u, (uint64_t)x20);
        m_st64(m, sp_va + 0x18u, m_ld64(m, x23 + 8u));

        // FixedSafeString<128> A at sp_va + 0x20 (buf = sp_va + 0x34, cap = 0x80)
        m_st64(m, sp_va + 0x20u, vtbl_f128);
        m_st64(m, sp_va + 0x28u, (uint64_t)(sp_va + 0x34u));
        m_st32(m, sp_va + 0x30u, 0x80u);
        m_st8 (m, sp_va + 0x34u + 0x7fu, 0u);
        m_st8 (m, sp_va + 0x34u, term);

        // FixedSafeString<128> B at sp_va + 0xb8 (buf = sp_va + 0xcc, cap = 0x80)
        m_st64(m, sp_va + 0xb8u, vtbl_f128);
        m_st64(m, sp_va + 0xc0u, (uint64_t)(sp_va + 0xccu));
        m_st32(m, sp_va + 0xc8u, 0x80u);
        m_st8 (m, sp_va + 0xccu + 0x7fu, 0u);
        m_st8 (m, sp_va + 0xccu, term);

        // FixedSafeString<32> C at sp_va + 0x150 (buf = sp_va + 0x164, cap = 0x20)
        m_st64(m, sp_va + 0x150u, vtbl_f32);
        m_st64(m, sp_va + 0x158u, (uint64_t)(sp_va + 0x164u));
        m_st32(m, sp_va + 0x160u, 0x20u);
        m_st8 (m, sp_va + 0x164u + 0x1fu, 0u);
        m_st8 (m, sp_va + 0x164u, term);

        t23_safestr_copy(c, sp_va + 0x150u, x23 + 0x140u, term, 0x02654148ull, 0x02654164ull);
        t23_safestr_copy(c, sp_va + 0x0b8u, x23 + 0x0a8u, term, 0x02654200ull, 0x0265421cull);
        t23_safestr_copy(c, sp_va + 0x020u, x23 + 0x010u, term, 0x026542b0ull, 0x026542ccull);
        arg2_3 = sp_va + 8u;
    }
#endif

    uint32_t obj10 = x20 + 0x10u;
    c->x[0] = (uint64_t)obj10;
    c->x[1] = (uint64_t)arg1_va;
    c->x[2] = (uint64_t)arg2_3;
#ifndef GAME_HOT_HLE_STANDALONE
    t23_direct_call(c, hle_game_0264ec90, 0x0265435cull);
#else
    t23_call(c, 0x0264ec90ull, 0x0265435cull);
#endif

    // ---- Phase 4: conditional 0x0264ec50 + post-update ----
    if (m_ld8(m, x20 + 0x19u) == 0u &&
        (m_ld8(m, x20 + 0x18u) & 2u) != 0u &&
        (m_ld8(m, x20 + 0x14a0u) & 2u) != 0u &&
        (m_ld8(m, x20 + 0x1550u) & 2u) != 0u) {
        helper_0264ec50(c, obj10);
    }

    helper_026566b0(m, sp_va + 8u);

    uint64_t p18 = ((m_ld8(m, x20 + 0x14a0u) & 2u) != 0u) ? m_ld64(m, x20 + 0x14b8u) : 0ull;
    uint64_t p10 = ((m_ld8(m, x20 + 0x1550u) & 2u) != 0u) ? m_ld64(m, x20 + 0x1568u) : 0ull;
    m_st64(m, sp_va + 0x18u, p18);
    m_st64(m, sp_va + 0x10u, p10);

    uint64_t h75e0 = helper_026475e0(m, x20 + 0x14d0u);
    helper_0264f4e0(c, obj10, h75e0, m_ld64(m, x19), sp_va + 8u);

    uint32_t b1 = (uint32_t)((m_ld8(m, x20 + 0x14a0u) >> 6) & 1u);
    uint32_t b2 = (uint32_t)((m_ld8(m, x20 + 0x1550u) >> 6) & 1u);
    c->x[0] = (uint64_t)(sp_va + 8u);
    c->x[1] = (uint64_t)b1;
    c->x[2] = (uint64_t)b2;
#ifndef GAME_HOT_HLE_STANDALONE
    t23_direct_call(c, hle_game_02656700, 0x02654404ull);
#else
    t23_call(c, 0x02656700ull, 0x02654404ull);
#endif

    helper_state5_finalize(c, m_ldp32(m, sp_va));
    helper_state5_finalize(c, sub2);
    // 0x026566e0 is a 1-insn `ret` — skipped!

    c->sp = saved_sp;
}

// 10. 0x026500d0: Grid/visibility helper (3.5-4.2% incl)
ACNH_HOT void hle_game_026500d0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    if ((m_ld8(m, x19 + 8u) & 1u) == 0u) {
        return;
    }
    if (m_ldp32(m, x19 + 0x10u) == 0u) {
        return;
    }

    uint32_t x20      = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x1e0ull);
    c->sp = (uint64_t)sp_va;
    // x29 = sp_va + 0x1d0; x29 - 0x50 = sp_va + 0x180
    uint32_t arg1_va = sp_va + 0x180u;

    m_st64(m, arg1_va + 0u, m_ld64(m, x20 + 8u));
    m_st64(m, arg1_va + 8u, (uint64_t)(x19 + 0x18u));

    uint32_t x25  = m_ldp32(m, x20);
    uint32_t arg2 = 0u;
#ifdef GAME_HOT_HLE_STANDALONE
    {
        m_st16(m, sp_va + 0x08u, 0u);
        m_st64(m, sp_va + 0x10u, 0ull);

        uint32_t empty_va  = m_ldp32(m, 0x042d0660u);
        uint8_t  term      = m_ld8(m, empty_va);
        uint64_t vtbl_f128 = m_ld64(m, 0x042d1698u) + 0x10ull;
        uint64_t vtbl_f32  = m_ld64(m, 0x042d0680u) + 0x10ull;

        // FixedSafeString<128> 1 at sp_va + 0x18 (buf = sp_va + 0x2c, cap = 0x80)
        m_st64(m, sp_va + 0x18u, vtbl_f128);
        m_st64(m, sp_va + 0x20u, (uint64_t)(sp_va + 0x2cu));
        m_st32(m, sp_va + 0x28u, 0x80u);
        m_st8 (m, sp_va + 0x2cu + 0x7fu, 0u);
        m_st8 (m, sp_va + 0x2cu, term);

        // FixedSafeString<128> 2 at sp_va + 0xb0 (buf = sp_va + 0xc4, cap = 0x80)
        m_st64(m, sp_va + 0xb0u, vtbl_f128);
        m_st64(m, sp_va + 0xb8u, (uint64_t)(sp_va + 0xc4u));
        m_st32(m, sp_va + 0xc0u, 0x80u);
        m_st8 (m, sp_va + 0xc4u + 0x7fu, 0u);
        m_st8 (m, sp_va + 0xc4u, term);

        // FixedSafeString<32> 3 at sp_va + 0x148 (buf = sp_va + 0x15c, cap = 0x20)
        m_st64(m, sp_va + 0x148u, vtbl_f32);
        m_st64(m, sp_va + 0x150u, (uint64_t)(sp_va + 0x15cu));
        m_st32(m, sp_va + 0x158u, 0x20u);
        m_st8 (m, sp_va + 0x15cu + 0x1fu, 0u);
        m_st8 (m, sp_va + 0x15cu, term);

        if (x25 != 0u) {
            m_st64(m, sp_va + 0x10u, m_ld64(m, x25 + 8u));
            t23_safestr_copy(c, sp_va + 0x148u, x25 + 0x40u, term, 0x026501dcull, 0x026501f8ull);

            x25 = m_ldp32(m, x20);
            uint32_t s10_buf = m_ldp32(m, x25 + 0x18u);
            if (m_ld8(m, s10_buf) == term) {
                t23_safestr_copy(c, sp_va + 0x18u, x25 + 0x20u, term, 0x026502a8ull, 0x026502c4ull);
                uint32_t x23 = m_ldp32(m, x20);
                t23_safestr_copy(c, sp_va + 0xb0u, x23 + 0x30u, term, 0x026503d8ull, 0x026503f4ull);
            } else {
                t23_safestr_copy(c, sp_va + 0x18u, x25 + 0x10u, term, 0x02650324ull, 0x02650340ull);
                uint32_t x23 = m_ldp32(m, x20);
                t23_safestr_copy(c, sp_va + 0xb0u, x23 + 0x10u, term, 0x02650488ull, 0x026504a4ull);
            }
            arg2 = sp_va + 8u;
        }
    }
#else
    if (x25 != 0u) {
        m_st16(m, sp_va + 0x08u, 0u);
        m_st64(m, sp_va + 0x10u, m_ld64(m, x25 + 8u));

        uint32_t empty_va  = m_ldp32(m, 0x042d0660u);
        uint8_t  term      = m_ld8(m, empty_va);
        uint64_t vtbl_f128 = m_ld64(m, 0x042d1698u) + 0x10ull;
        uint64_t vtbl_f32  = m_ld64(m, 0x042d0680u) + 0x10ull;

        // FixedSafeString<128> 1 at sp_va + 0x18 (buf = sp_va + 0x2c, cap = 0x80)
        m_st64(m, sp_va + 0x18u, vtbl_f128);
        m_st64(m, sp_va + 0x20u, (uint64_t)(sp_va + 0x2cu));
        m_st32(m, sp_va + 0x28u, 0x80u);
        m_st8 (m, sp_va + 0x2cu + 0x7fu, 0u);
        m_st8 (m, sp_va + 0x2cu, term);

        // FixedSafeString<128> 2 at sp_va + 0xb0 (buf = sp_va + 0xc4, cap = 0x80)
        m_st64(m, sp_va + 0xb0u, vtbl_f128);
        m_st64(m, sp_va + 0xb8u, (uint64_t)(sp_va + 0xc4u));
        m_st32(m, sp_va + 0xc0u, 0x80u);
        m_st8 (m, sp_va + 0xc4u + 0x7fu, 0u);
        m_st8 (m, sp_va + 0xc4u, term);

        // FixedSafeString<32> 3 at sp_va + 0x148 (buf = sp_va + 0x15c, cap = 0x20)
        m_st64(m, sp_va + 0x148u, vtbl_f32);
        m_st64(m, sp_va + 0x150u, (uint64_t)(sp_va + 0x15cu));
        m_st32(m, sp_va + 0x158u, 0x20u);
        m_st8 (m, sp_va + 0x15cu + 0x1fu, 0u);
        m_st8 (m, sp_va + 0x15cu, term);

        t23_safestr_copy(c, sp_va + 0x148u, x25 + 0x40u, term, 0x026501dcull, 0x026501f8ull);

        x25 = m_ldp32(m, x20);
        uint32_t s10_buf = m_ldp32(m, x25 + 0x18u);
        if (m_ld8(m, s10_buf) == term) {
            t23_safestr_copy(c, sp_va + 0x18u, x25 + 0x20u, term, 0x026502a8ull, 0x026502c4ull);
            uint32_t x23 = m_ldp32(m, x20);
            t23_safestr_copy(c, sp_va + 0xb0u, x23 + 0x30u, term, 0x026503d8ull, 0x026503f4ull);
        } else {
            t23_safestr_copy(c, sp_va + 0x18u, x25 + 0x10u, term, 0x02650324ull, 0x02650340ull);
            uint32_t x23 = m_ldp32(m, x20);
            t23_safestr_copy(c, sp_va + 0xb0u, x23 + 0x10u, term, 0x02650488ull, 0x026504a4ull);
        }
        arg2 = sp_va + 8u;
    }
#endif

    c->x[0] = (uint64_t)m_ldp32(m, x19 + 0x10u);
    c->x[1] = (uint64_t)arg1_va;
    c->x[2] = (uint64_t)arg2;
#ifndef GAME_HOT_HLE_STANDALONE
    t23_direct_call(c, hle_game_02653ec0, 0x02650530ull);
#else
    t23_call(c, 0x02653ec0ull, 0x02650530ull);
#endif
    c->sp = saved_sp;
}

// ============================================================================
// Group 3 — FieldRenderCache / Player Ground-Collision Update + Pure FP Leaf
// ============================================================================

// 19. 0x01158680: FieldCollisionCtx::resetAndComputeBounds (48i, 0 calls)
ACNH_ALWAYS_INLINE void helper_01158680(uint8_t *m, uint32_t obj) {
    m_st64(m, obj + 0x0020u, 0ull);
    m_st32(m, obj + 0x0028u, 0u);
    m_st8 (m, obj + 0x003cu, 0u);
    m_st64(m, obj + 0x00c0u, 0ull);
    m_st32(m, obj + 0x24e8u, 0u);
    m_st64(m, obj + 0x00c8u, 0ull);
    m_st64(m, obj + 0x00d0u, 0ull);
    m_st64(m, obj + 0x266cu, 0ull);

    float s1_in = m_ldf32(m, obj + 0x2cu);
    float s4    = m_ldf32(m, obj + 0x08u);
    float s5    = m_ldf32(m, obj + 0x0cu);
    float s2    = m_ldf32(m, obj + 0x10u);
    float s3    = m_ldf32(m, obj + 0x14u);
    float s6    = m_ldf32(m, obj + 0x18u);
    float s7    = m_ldf32(m, obj + 0x1cu);

    float s0 = s1_in + 5.0f;
    // Exact AArch64 `fmax s0, s0, 5.1f` (0x40a33333): NaN propagates, else max(s0, 5.1f)
    float c51 = u32_to_f32(0x40a33333u);
    if (!isnan(s0) && s0 < c51) {
        s0 = c51;
    }

    // Exact AArch64 `fcmp a, b; fcsel min, a, b, mi; fcsel max, b, a, mi`
    // `mi` (N==1) is strictly `a < b` (false on equal or NaN).
    int   mi_x  = (s3 < s4);
    float min_x = mi_x ? s3 : s4;
    float max_x = mi_x ? s4 : s3;

    int   mi_y  = (s6 < s5);
    float min_y = mi_y ? s6 : s5;
    float max_y = mi_y ? s5 : s6;

    int   mi_z  = (s7 < s2);
    float min_z = mi_z ? s7 : s2;
    float max_z = mi_z ? s2 : s7;

    m_st32 (m, obj + 0x2c74u, 0u);
    m_st32 (m, obj + 0x00e4u, 0u);
    m_stf32(m, obj + 0x0034u, s0);
    m_stf32(m, obj + 0x4ca8u, min_y);
    m_stf32(m, obj + 0x4cb4u, max_y);
    m_stf32(m, obj + 0x4ca4u, min_x - s0);
    m_stf32(m, obj + 0x4cacu, min_z - s0);
    m_stf32(m, obj + 0x4cb0u, s0 + max_x);
    m_stf32(m, obj + 0x4cb8u, s0 + max_z);
    m_st8  (m, obj + 0x4cf8u, 0u);
}

ACNH_HOT void hle_game_01158680(Cpu *c) {
    helper_01158680(c->mem, (uint32_t)c->x[0]);
}

// Exact AArch64 `fsqrt s0, x; fcmp s0, s0; b.vs call_0320e570`
ACNH_ALWAYS_INLINE float t23_fsqrt_or_libm(Cpu *c, float x, uint64_t ret_lr) {
    float r = sqrtf(x);
    if (__builtin_expect(r != r, 0)) {
        v_set_f32_zero_hi(c, 0u, x);
        t23_call(c, 0x0320e570ull, ret_lr);
        r = v_get_f32(c, 0u);
    }
    return r;
}

// Wave 27C: Devirtualization fast-paths for 0x011549b0 (eliminates 20+ rt_dispatch/actor/frame!)
ACNH_ALWAYS_INLINE uint32_t t23_call_p68_e8(Cpu *c, uint32_t p68, uint32_t idx, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint64_t fne8 = m_ld64(m, m_ldp32(m, p68) + 0xe8u);
    if (__builtin_expect(fne8 == 0x010261e0ull, 1)) {
        // Base MoverComponent::vtable[+0xe8] is 1-insn `ret` (returns x0 = p68)
        return p68;
    }
    if (fne8 == 0x010589e0ull) {
        if (m_ld32(m, p68 + 0x578u) <= idx) return 0u;
        uint32_t arr = m_ldp32(m, p68 + 0x580u);
        return m_ldp32(m, (uint32_t)((int64_t)arr + ((int64_t)(int32_t)idx << 3)));
    }
    if (fne8 == 0x0105a080ull) {
        if (m_ld32(m, p68 + 0x588u) <= idx) return 0u;
        uint32_t arr = m_ldp32(m, p68 + 0x590u);
        return m_ldp32(m, (uint32_t)((int64_t)arr + ((int64_t)(int32_t)idx << 3)));
    }
    c->x[0] = (uint64_t)p68;
    c->x[1] = (uint64_t)idx;
    t23_call(c, fne8, ret_lr);
    return (uint32_t)c->x[0];
}

ACNH_ALWAYS_INLINE void t23_run_delegate(Cpu *c, uint32_t dlg_va,
                                         uint64_t lr_isbound, uint64_t lr_invoke) {
    const uint8_t *m = c->mem;
    uint32_t vt = m_ldp32(m, dlg_va);
    uint64_t fn10 = m_ld64(m, vt + 0x10u);
    uint32_t bound;
    if (__builtin_expect(fn10 == 0x010219e0ull, 1)) {
        return; // Unbound sead::Delegate::isBound -> 0
    } else if (fn10 == 0x0100a7c0ull) {
        bound = 1u; // Bound sead::Delegate::isBound -> 1
    } else {
        c->x[0] = (uint64_t)dlg_va;
        t23_call(c, fn10, lr_isbound);
        bound = (uint32_t)c->x[0] & 1u;
    }
    if (bound == 0u) return;

    vt = m_ldp32(m, dlg_va);
    uint64_t fn00 = m_ld64(m, vt);
    if (__builtin_expect(fn00 == 0x01032490ull, 1)) {
        uint64_t obj = m_ld64(m, dlg_va + 8u);
        if (obj != 0ull) {
            uint64_t mptr    = m_ld64(m, dlg_va + 0x10u);
            uint64_t madj    = m_ld64(m, dlg_va + 0x18u);
            uint64_t is_virt = madj & 1ull;
            if ((is_virt | mptr) != 0ull) {
                uint64_t this_ptr = obj + (uint64_t)((int64_t)madj >> 1);
                uint64_t target   = is_virt
                    ? m_ld64(m, (uint32_t)(m_ld64(m, (uint32_t)this_ptr) + mptr))
                    : mptr;
                if (target != 0x010019c0ull && target != 0x010219d0ull) {
                    c->x[0] = this_ptr;
                    t23_call(c, target, lr_invoke);
                }
            }
        }
    } else if (fn00 != 0x010219d0ull && fn00 != 0x010019c0ull) {
        c->x[0] = (uint64_t)dlg_va;
        t23_call(c, fn00, lr_invoke);
    }
}

ACNH_ALWAYS_INLINE uint32_t t23_mover_get_pos_130(Cpu *c, uint32_t x20, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint64_t fn130 = m_ld64(m, m_ldp32(m, x20) + 0x130u);
    if (__builtin_expect(fn130 == 0x01026230ull, 1)) {
        return x20 + 0x278u; // All 21 MoverComponent vtables: `add x0, x0, #0x278; ret`
    }
    c->x[0] = (uint64_t)x20;
    t23_call(c, fn130, ret_lr);
    return (uint32_t)c->x[0];
}

ACNH_ALWAYS_INLINE uint32_t t23_mover_get_prev_138(Cpu *c, uint32_t x20, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint64_t fn138 = m_ld64(m, m_ldp32(m, x20) + 0x138u);
    if (__builtin_expect(fn138 == 0x01026240ull, 1)) {
        return x20 + 0x284u; // All 21 MoverComponent vtables: `add x0, x0, #0x284; ret`
    }
    c->x[0] = (uint64_t)x20;
    t23_call(c, fn138, ret_lr);
    return (uint32_t)c->x[0];
}

ACNH_ALWAYS_INLINE void t23_mover_set_pos_128(Cpu *c, uint32_t x20, uint32_t vec_va, uint64_t ret_lr) {
    uint8_t *m = c->mem;
    uint32_t vt = m_ldp32(m, x20);
    uint64_t fn128 = m_ld64(m, vt + 0x128u);
    if (__builtin_expect(fn128 == 0x01026220ull &&
                         m_ld64(m, vt + 0x100u) == 0x0102ea50ull &&
                         m_ld64(m, vt + 0x108u) == 0x0102eab0ull &&
                         m_ld64(m, vt + 0x110u) == 0x0102eac0ull &&
                         m_ld64(m, vt + 0x118u) == 0x0102ead0ull, 1)) {
        // Exact 5-hop MoverComponent::setPos chain collapsed to 3 inline 32-bit stores!
        m_st32(m, x20 + 0x278u, m_ld32(m, vec_va + 0u));
        m_st32(m, x20 + 0x27cu, m_ld32(m, vec_va + 4u));
        m_st32(m, x20 + 0x280u, m_ld32(m, vec_va + 8u));
        return;
    }
    c->x[0] = (uint64_t)x20;
    c->x[1] = (uint64_t)vec_va;
    t23_call(c, fn128, ret_lr);
}

// 20. 0x011549b0: FieldRenderCache / Player ground-collision update
ACNH_HOT void hle_game_011549b0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint32_t p48 = m_ldp32(m, x19 + 0x48u);
    if (p48 == 0u) {
        goto early_out;
    }
    uint32_t p68 = m_ldp32(m, p48 + 0x68u);
    uint32_t x20 = t23_call_p68_e8(c, p68, m_ld32(m, x19 + 0x278u), 0x011549fcull);
    if (x20 == 0u) {
        goto early_out;
    }
    if ((m_ld8(m, x19 + 0x178u) & 1u) == 0u) {
        goto early_out;
    }
    uint32_t x22 = m_ldp32(m, m_ldp32(m, 0x042d0de8u));
    if (x22 == 0u) {
        goto early_out;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0xc0ull);
    c->sp = (uint64_t)sp_va;

    uint32_t x24 = x19 + 0x4f3cu;

    // Pre-delegate at x19 + 0x5030
    t23_run_delegate(c, x19 + 0x5030u, 0x01154a3cull, 0x01154a50ull);

    uint32_t x21 = x19 + 0x280u;
    helper_01158680(m, x21);

    // Sync pending delta [x19 + 0x5078..0x5083] into mover position
    {
        uint32_t pos_p = t23_mover_get_pos_130(c, x20, 0x01154a6cull);
        float px = m_ldf32(m, pos_p + 0u) + m_ldf32(m, x19 + 0x5078u);
        float py = m_ldf32(m, pos_p + 4u) + m_ldf32(m, x19 + 0x507cu);
        float pz = m_ldf32(m, pos_p + 8u) + m_ldf32(m, x19 + 0x5080u);
        m_stf32(m, sp_va + 0x20u, px);
        m_stf32(m, sp_va + 0x24u, py);
        m_stf32(m, sp_va + 0x28u, pz);
        m_st64(m, x19 + 0x5078u, 0ull);
        m_st32(m, x19 + 0x5080u, 0u);

        t23_mover_set_pos_128(c, x20, sp_va + 0x20u, 0x01154ad0ull);
    }

    if (m_ld8(m, x19 + 0x5074u) == 0u) {
        m_st8(m, x24 + 0x149u, 0u);
        goto post_delegate;
    }

    x22 += 0x28u;
    uint32_t w26 = (m_ld8(m, x24 + 0x149u) == 0u || m_ld8(m, x19 + 0x5084u) != 0u) ? 1u : 0u;
    m_st8(m, x19 + 0x5084u, 0u);

    // Fetch current & previous mover positions
    uint32_t p_cur  = t23_mover_get_pos_130(c, x20, 0x01154b60ull);
    uint32_t p_prev = t23_mover_get_prev_138(c, x20, 0x01154b74ull);

    float s13 = m_ldf32(m, p_cur + 0u) - m_ldf32(m, p_prev + 0u);
    float dy0 = m_ldf32(m, p_cur + 4u) - m_ldf32(m, p_prev + 4u);
    float s11 = m_ldf32(m, p_cur + 8u) - m_ldf32(m, p_prev + 8u);
    m_stf32(m, sp_va + 0x0cu, dy0);

    m_st32(m, x19 + 0x0358u, m_ld32(m, x20 + 0x294u));
    m_st32(m, x19 + 0x035cu, m_ld32(m, x20 + 0x298u));
    m_st32(m, x19 + 0x0360u, m_ld32(m, x20 + 0x29cu));
    m_st32(m, x19 + 0x4f1cu, m_ld32(m, m_ldp32(m, x19 + 0x48u) + 0x230u));
    m_st32(m, x19 + 0x4f20u, m_ld32(m, x19 + 0x5070u));
    m_st8 (m, x19 + 0x4f42u, m_ld8 (m, x19 + 0x5086u));
    m_st32(m, x19 + 0x4f44u, m_ld32(m, x24 + 0xf0u));
    m_st32(m, x24 + 0x0000u, m_ld32(m, sp_va + 0x24u));

    float s9, s15, s14;
    {
        uint32_t p_prev2 = t23_mover_get_prev_138(c, x20, 0x01154c00ull);
        s9  = m_ldf32(m, p_prev2 + 0u);
        s15 = m_ldf32(m, p_prev2 + 4u);
        s14 = m_ldf32(m, p_prev2 + 8u);
    }

    float step_max = m_ldf32(m, x19 + 0x2acu) * u32_to_f32(0x3ebae148u); // * 0.365f
    float eps_neg  = u32_to_f32(0xb4000000u); // -1.1920929e-7f
    float eps_pos  = u32_to_f32(0x34000000u); // +1.1920929e-7f
    m_stf32(m, sp_va + 8u, step_max);
    m_stf32(m, sp_va + 4u, eps_neg);
    m_stf32(m, sp_va + 0u, eps_pos);
    uint32_t zero_vec = m_ldp32(m, 0x042d06b0u);

    // Sub-stepping collision loop
    for (;;) {
        float s10, s8, s12;
        if ((w26 & 1u) != 0u) {
            s10 = m_ldf32(m, zero_vec + 0u);
            s8  = m_ldf32(m, zero_vec + 4u);
            s12 = m_ldf32(m, zero_vec + 8u);
            float sq  = (s13 * s13) + (s11 * s11);
            float len = t23_fsqrt_or_libm(c, sq, 0x01154c94ull);
            // Exact AArch64: cset w8, lt (len < eps_neg); cset w9, hi (!(len <= eps_pos))
            uint32_t w8_lt = (len < eps_neg) ? 1u : 0u;
            uint32_t w9_hi = (!(len <= eps_pos)) ? 1u : 0u;
            w26 = w8_lt | w9_hi;
        } else {
            float sq  = (s13 * s13) + (s11 * s11);
            float len = t23_fsqrt_or_libm(c, sq, 0x01154d14ull);
            if (len > step_max) {
                float len2  = t23_fsqrt_or_libm(c, sq, 0x01154cecull);
                float scale = step_max / len2;
                float dy_c  = m_ldf32(m, sp_va + 0x0cu);
                s10 = s13 * scale;
                s8  = dy_c * scale;
                s12 = s11 * scale;
                w26 = 1u;
            } else {
                s8  = m_ldf32(m, sp_va + 0x0cu);
                w26 = 0u;
                s12 = s11;
                s10 = s13;
            }
        }

        m_stf32(m, sp_va + 0x10u, s9  + s10);
        m_stf32(m, sp_va + 0x14u, s15 + s8);
        m_stf32(m, sp_va + 0x18u, s14 + s12);

        c->x[0] = (uint64_t)x21;
        c->x[1] = (uint64_t)(sp_va + 0x10u);
#ifndef GAME_HOT_HLE_STANDALONE
        t23_direct_call(c, hle_game_01158620, 0x01154d50ull);
#else
        t23_call(c, 0x01158620ull, 0x01154d50ull);
#endif

        m_stf32(m, x19 + 0x294u, s9);
        m_stf32(m, x19 + 0x298u, s15);
        m_stf32(m, x19 + 0x29cu, s14);
        helper_01158680(m, x21);

        if (m_ld8(m, x24 + 0x139u) != 0u) {
            c->x[0] = (uint64_t)x22;
            c->x[1] = (uint64_t)x21;
#ifndef GAME_HOT_HLE_STANDALONE
            t23_direct_call(c, hle_game_0115f290, 0x01154d78ull);
#else
            t23_call(c, 0x0115f290ull, 0x01154d78ull);
#endif
            m_st32(m, sp_va + 0x10u, m_ld32(m, x19 + 0x288u));
            m_st32(m, sp_va + 0x14u, m_ld32(m, x19 + 0x28cu));
            m_st32(m, sp_va + 0x18u, m_ld32(m, x19 + 0x290u));
            if (m_ld8(m, x24 + 0x13au) != 0u) {
                t23_mover_set_pos_128(c, x20, sp_va + 0x10u, 0x01154dacull);
            }
            m_st8(m, x24 + 0x149u, 1u);
        }

        if (w26 == 0u) {
            break;
        }

        float sq_rem = (s13 * s13) + (s11 * s11);
        float l_rem  = t23_fsqrt_or_libm(c, sq_rem, 0x01154dd4ull);
        float sq_stp = (s12 * s12) + (s10 * s10);
        float l_stp  = t23_fsqrt_or_libm(c, sq_stp, 0x01154e0cull);
        float diff   = l_rem - l_stp;
        float denom  = t23_fsqrt_or_libm(c, sq_rem, 0x01154e24ull);
        float ratio  = diff / denom;

        float dy_old = m_ldf32(m, sp_va + 0x0cu);
        s9  = m_ldf32(m, sp_va + 0x10u);
        s15 = m_ldf32(m, sp_va + 0x14u);
        s14 = m_ldf32(m, sp_va + 0x18u);
        m_stf32(m, sp_va + 0x0cu, dy_old * ratio);
        s13 = s13 * ratio;
        s11 = s11 * ratio;
        w26 = 0u;
    }

    // Final ground height snap
    {
        uint32_t p_end = t23_mover_get_pos_130(c, x20, 0x01154e38ull);
        m_st64(m, sp_va + 0x10u, m_ld64(m, p_end));
        m_st32(m, sp_va + 0x18u, m_ld32(m, p_end + 8u));

        c->x[0] = (uint64_t)x22;
        c->x[1] = (uint64_t)(sp_va + 0x10u);
        c->x[2] = (uint64_t)(x19 + 0x4fa8u);
        t23_call(c, 0x011573e0ull, 0x01154e5cull);
        float ground_y = v_get_f32(c, 0u);
        m_stf32(m, x19 + 0x5028u, ground_y);

        float prev_y = m_ldf32(m, x24);
        // fcmp prev_y, ground_y; b.pl skip -> store iff prev_y < ground_y
        if (prev_y < ground_y) {
            m_stf32(m, sp_va + 0x14u, ground_y);
            m_stf32(m, x24 + 0xf0u, ground_y);
        }

        t23_mover_set_pos_128(c, x20, sp_va + 0x10u, 0x01154e8cull);
    }

post_delegate:
    t23_run_delegate(c, x19 + 0x5050u, 0x01154ea4ull, 0x01154eb8ull);

    c->sp = saved_sp;
    return;

early_out:
    m_st64(m, x19 + 0x5078u, 0ull);
    m_st32(m, x19 + 0x5080u, 0u);
    m_st8 (m, x19 + 0x5085u, 0u);
}

// ============================================================================
// Registration table
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t23_world_table[] = {
    // Group 1 — 32-manager pre/post tick loops & hot leaf manager virtual methods
    { 0x01794d70u, hle_game_01794d70, "game_01794d70_SceneMgr_preTick32" },
    { 0x01794dc0u, hle_game_01794dc0, "game_01794dc0_SceneMgr_postTick32" },
    { 0x0176ad10u, hle_game_0176ad10, "game_0176ad10_MgrSlot5_preTick" },
    { 0x01739d70u, hle_game_01739d70, "game_01739d70_MgrSlot8_preTick" },
    { 0x01684780u, hle_game_01684780, "game_01684780_MgrSlot10_preTick" },
    { 0x01684030u, hle_game_01684030, "game_01684030_PanoramaEnv_calc" },
    { 0x0177ac10u, hle_game_0177ac10, "game_0177ac10_PanoramaEnv_blendFactor" },
    { 0x02ab8440u, hle_game_02ab8440, "game_02ab8440_gsys_Model_setFlag281" },
    { 0x0173c520u, hle_game_0173c520, "game_0173c520_MgrSlot7_postTick" },
    { 0x01719a00u, hle_game_01719a00, "game_01719a00_MgrSlot19_postTick" },
    { 0x0173fae0u, hle_game_0173fae0, "game_0173fae0_MgrSlot9_postTick" },
    // Group 2 — Field/Terrain/Object visibility & grid query + leaf callees
    { 0x02653ec0u, hle_game_02653ec0, "game_02653ec0_FieldGrid_visQuery" },
    { 0x026500d0u, hle_game_026500d0, "game_026500d0_FieldGrid_visHelper" },
    { 0x026566b0u, hle_game_026566b0, "game_026566b0_FieldGrid_ctxCtor" },
    { 0x0264ec50u, hle_game_0264ec50, "game_0264ec50_FieldGrid_initOnce" },
    { 0x026475e0u, hle_game_026475e0, "game_026475e0_FieldGrid_getHandle" },
    { 0x0264f4e0u, hle_game_0264f4e0, "game_0264f4e0_FieldGrid_dispatchGuard" },
    { 0x02655ce0u, hle_game_02655ce0, "game_02655ce0_FieldGrid_finalizeA" },
    { 0x0264ad00u, hle_game_0264ad00, "game_0264ad00_FieldGrid_finalizeB" },
    { 0x02c57340u, hle_game_02c57340, "game_02c57340_State5_finalizeLeafA" },
    { 0x02c57390u, hle_game_02c57390, "game_02c57390_State5_finalizeLeafB" },
    // Group 3 — FieldRenderCache / Player ground-collision update + pure FP leaf
    { 0x01158680u, hle_game_01158680, "game_01158680_FieldColCtx_resetBounds" },
    { 0x011549b0u, hle_game_011549b0, "game_011549b0_FieldCol_playerGroundUpd" },
};

const uint32_t g_game_hot_hle_t23_world_count = (uint32_t)(
    sizeof(g_game_hot_hle_t23_world_table) / sizeof(g_game_hot_hle_t23_world_table[0]));

const GameHotHleEntry *game_hot_hle_t23_world_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = g_game_hot_hle_t23_world_count;
    }
    return g_game_hot_hle_t23_world_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t23_world_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t23_world_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t23_world_table[i].guest_pc,
                     g_game_hot_hle_t23_world_table[i].fn,
                     g_game_hot_hle_t23_world_table[i].name);
    }
}
#endif
