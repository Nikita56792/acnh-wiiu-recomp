// Native C HLE implementations of Tier-57 Wave W.4 (Eng W4.10) ACNH v1.0.0 — 18 Verified 0-ULP HLEs:
//
//  1. 0x02960960 (180i): nn::g3d::SkeletonObj::CalculateWorldMtx (0 calls; NEON fmla 4x3 bone loop)
//  2. 0x02f63040 (396i): PhiveCloth::calcScaleInvMtx (3 checked fsqrt; scale/orthonormalize + fmla)
//  3. 0x02aa7160 (100i): agl::sdw::calcDepthBoundLeaf (0 calls; 180 FP ops, returns s0/s1/s2)
//  4. 0x02aa2630 (128i): agl::sdw::LightCam::setup (2 checked fsqrt + 0x02a9fda0)
//  5. 0x02aa32e0 (164i): agl::sdw::DepthShadow::calcFrustum (direct t2/t4/t9; preserves 0x02aa3570 hook)
//  6. 0x020422e0 (308i): MultiPosSound::calc (WK 1.25% avg / 2.1% peak; direct 0101c520 + 4 leaves)
//  7. 0x0102e570 (  4i): Actor::getScaleX (COLD main_p0 leaf; ldr s0, [x0, #0x2a0]; ret)
//  8. 0x02669a90 ( 24i): BcsvLock::acquire (3-insn fast exit + 0x02669af0 + direct 029a3520)
//  9. 0x0118ef20 ( 84i): FieldAttr::checkFlag (inlines 0x0118f070 fast path + direct 02665e80/60/50)
// 10. 0x01719620 (140i): WaterModel::drawPass3 (direct 01661000 + direct NVN bridge)
// 11. 0x02a3aea0 ( 80i): agl::Camera::updateProj (direct 029a6c70 + 02a3a3f0)
// 12. 0x02956970 ( 80i): nn::g3d::MaterialAnimObj::ApplyTo (material visibility bitset loop)
// 13. 0x028d1440 ( 60i): nn::vfx::System::DrawEmitterWrapper (direct 028fa680)
// 14. 0x01d6cdf0 (608i): SnowBall::calcRollMtx (COLD main_p3; x8 sret; inlines 0102e570 + NEON fmla)
// 15. 0x01d6dd70 (252i): SnowBall::canPlaceAt (COLD main_p3; 15 direct C HLEs + elides 0152b3e0)
// 16. 0x01049bc0 (  8i): ActorMultiCalc::runWrapper (3.02% WK; direct 01049f90)
// 17. 0x01165030 ( 76i): FieldGround::getMaxHeightInBox (3.60% WK; 9 direct C HLEs + elides 0152b3e0)
// 18. 0x029c7700 (124i): agl::MemoryPool::freeBlock (1.77% WK; direct 029a25a0/c0 + inlines 2 leaves)
// 19. 0x02aa1380 ( 96i): agl::sdw::DepthShadow::calc (Wave W.6; direct hle_game_02aa32e0 + mode table)
// 20. 0x0297f1c0 ( 22i): sead::GraphicsNvn::swapBuffers (Wave W.6; #4 hot_main, 2 NVN frame-boundary calls)
// 21. 0x029c3740 ( 64i): agl::*::checkDerivedRuntimeTypeInfo (Wave W.8.2; COLD_MAIN, write-once RTTI latch)
// 22. 0x02b44b00 ( 12i): gsys::Profiler::end (Wave W.8.2; HOT_0, 2-load fast return + vtable[+0x18] tail)
// 23. 0x02669af0 ( 56i): BcsvLock::getOrAllocThreadSlot (Wave W.8.2; inline TLS scan + direct CS alloc)
// 24. 0x02c4de10 ( 22i): xlink2::isTriggerActive (Wave W.8.2; globally registers t56_wave_w hle_game_02c4de10)
//
// Hardware & contract invariants:
//   - Real retail Wii U (PPC32 big-endian Espresso) primary target.
//   - #pragma STDC FP_CONTRACT OFF (ZERO unintended FMA; explicit fmaf() ONLY for ARM64 fmla).
//   - All guest memory accesses use endian-safe le_ld*/le_st* helpers via c->mem with va_ok guards.
//   - Compact 32-bit guest VAs (upper32 == 0) for guest RAM offsets.
//   - ZERO lwarx/stwcx. (and ZERO 64-bit atomics), ZERO eieio/dcbt/dcbtst/dcbi/stwux, ZERO __thread/TLS.
//   - ZERO undefined weak relocations (every cross-TU weak import carries a fallback body).
//   - All callee-saved guest registers (x[19]..x[30], v[8]..v[15], sp) strictly preserved.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle_t57_wave_w4.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "acnh_perf_hooks.h"
#include "nvn.h"
#include "rt.h"
#ifndef __WIIU__
__attribute__((weak)) AcnhC1Tel g_acnh_c1_tel = { { 0 }, NULL, 0u };
__attribute__((weak)) uint64_t  wiiu_time_ns(void) { return 0ull; }
#endif
#if defined(__APPLE__)
#undef ACNH_HOT
#define ACNH_HOT
#endif
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

#ifdef __WIIU__
extern float __ieee754_sqrtf(float);
ACNH_ALWAYS_INLINE float t57_raw_sqrtf(float x) { return __ieee754_sqrtf(x); }
#else
ACNH_ALWAYS_INLINE float t57_raw_sqrtf(float x) { return sqrtf(x); }
#endif

// ============================================================================
// Weak cross-TU direct C HLE imports (ZERO undefined weak relocs!)
// NOTE: 0x02aa3570 is intentionally NOT direct-called because acnh_perf_hooks.c
//       wraps it with acnh_perf_gate_shadow_crop; it always dispatches via rt_dispatch.
// ============================================================================
#ifndef GAME_HOT_HLE_STANDALONE
#define T57_WEAK_FALLBACK(sym, pc_u64) \
    __attribute__((weak)) void sym(Cpu *c) { c->pc = (pc_u64); rt_dispatch(c); }

T57_WEAK_FALLBACK(hle_game_0101c520, 0x0101c520ull) // t39_field_jq_hot.c
T57_WEAK_FALLBACK(hle_game_01049f90, 0x01049f90ull) // t12_sys.c
T57_WEAK_FALLBACK(hle_game_011577a0, 0x011577a0ull) // t19_p1.c
T57_WEAK_FALLBACK(hle_game_0152b340, 0x0152b340ull) // t41_amc_p23_hot.c
T57_WEAK_FALLBACK(hle_game_0152b3a0, 0x0152b3a0ull) // t46_p1_walk_k.c
T57_WEAK_FALLBACK(hle_game_0152ba70, 0x0152ba70ull) // t44_amc_hot.c
T57_WEAK_FALLBACK(hle_game_0152c0e0, 0x0152c0e0ull) // t44_amc_hot.c
T57_WEAK_FALLBACK(hle_game_0152c950, 0x0152c950ull) // t46_p1_walk_k.c
T57_WEAK_FALLBACK(hle_game_0152c960, 0x0152c960ull) // t46_p1_walk_k.c
T57_WEAK_FALLBACK(hle_game_0152c970, 0x0152c970ull) // t46_p1_walk_k.c
T57_WEAK_FALLBACK(hle_game_0152c9b0, 0x0152c9b0ull) // t46_p1_walk_k.c
T57_WEAK_FALLBACK(hle_game_0152c9e0, 0x0152c9e0ull) // t26_island_hot.c
T57_WEAK_FALLBACK(hle_game_015685d0, 0x015685d0ull) // t7.c
T57_WEAK_FALLBACK(hle_game_01661000, 0x01661000ull) // t12_nvn.c
T57_WEAK_FALLBACK(hle_game_01a13760, 0x01a13760ull) // t46_p1_walk_k.c
T57_WEAK_FALLBACK(hle_game_01a13820, 0x01a13820ull) // t46_p1_walk_k.c
T57_WEAK_FALLBACK(hle_game_01a14d00, 0x01a14d00ull) // t50_wave_m_p1_walk.c
T57_WEAK_FALLBACK(hle_game_01f589b0, 0x01f589b0ull) // t34_p1_serial.c
T57_WEAK_FALLBACK(hle_game_01f589e0, 0x01f589e0ull) // t34_p1_serial.c
T57_WEAK_FALLBACK(hle_game_01f58f20, 0x01f58f20ull) // t50_wave_m_p1_walk.c
T57_WEAK_FALLBACK(hle_game_02665e50, 0x02665e50ull) // t48_wave_l_nonamc.c
T57_WEAK_FALLBACK(hle_game_02665e60, 0x02665e60ull) // t48_wave_l_nonamc.c
T57_WEAK_FALLBACK(hle_game_02665e80, 0x02665e80ull) // t48_wave_l_nonamc.c
T57_WEAK_FALLBACK(hle_game_028fa680, 0x028fa680ull) // t45_render_eui_k.c
T57_WEAK_FALLBACK(hle_game_029a25a0, 0x029a25a0ull) // t36_jq_nngfx.c -> hle_sead_cs_lock
T57_WEAK_FALLBACK(hle_game_029a25c0, 0x029a25c0ull) // t36_jq_nngfx.c -> hle_sead_cs_unlock
T57_WEAK_FALLBACK(hle_game_029a3520, 0x029a3520ull) // t30_ui_draw.c
T57_WEAK_FALLBACK(hle_game_029a6c70, 0x029a6c70ull) // t9.c
T57_WEAK_FALLBACK(hle_game_02a3a3f0, 0x02a3a3f0ull) // t2.c
T57_WEAK_FALLBACK(hle_game_02aa3890, 0x02aa3890ull) // t2.c
T57_WEAK_FALLBACK(hle_game_02aa3e80, 0x02aa3e80ull) // t4.c
T57_WEAK_FALLBACK(hle_game_02aa8250, 0x02aa8250ull) // t9.c
#undef T57_WEAK_FALLBACK

// Direct NVN C bridge dispatch (2 NVN procs cached at registration for 0x01719620)
#define T57_NVN_PROCS(X) \
    X(nvnBufferGetAddress) \
    X(nvnCommandBufferDrawElements)

#define T57_DECL_NVN(name) \
    static HostFn   s_t57_fn_##name   = NULL; \
    static uint32_t s_t57_va_##name   = 0u; \
    static uint32_t s_t57_slot_##name = 0u;
T57_NVN_PROCS(T57_DECL_NVN)
#undef T57_DECL_NVN

ACNH_ALWAYS_INLINE uint32_t t57_ld32_relaxed(const uint32_t *p) {
#ifdef __WIIU__
    return *p;
#else
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#endif
}

ACNH_ALWAYS_INLINE void t57_st32_relaxed(uint32_t *p, uint32_t v) {
#ifdef __WIIU__
    *p = v;
#else
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
#endif
}
#endif

// ============================================================================
// Guest arena bounds check (clamped to g_guest_arena_size), endian-safe I/O,
// FP/V128 bit-exact helpers, and dispatch helpers
// ============================================================================
ACNH_ALWAYS_INLINE bool t57_va_ok(uint64_t va, uint64_t len) {
#if !defined(GAME_HOT_HLE_STANDALONE) && defined(ACNH_RT_HAS_GUEST_VA_OK)
    return (len <= 0xffffffffull) && guest_va_ok(va, (uint32_t)len);
#elif !defined(GAME_HOT_HLE_STANDALONE) && defined(GUEST_LO) && defined(GUEST_HI)
    uint64_t hi = (g_guest_arena_size > 0u &&
                   (uint64_t)GUEST_LO + (uint64_t)g_guest_arena_size < (uint64_t)GUEST_HI)
                      ? ((uint64_t)GUEST_LO + (uint64_t)g_guest_arena_size)
                      : (uint64_t)GUEST_HI;
    return (va >= (uint64_t)GUEST_LO && len <= hi && va <= hi - len);
#else
    uint64_t hi = (g_guest_arena_size > 0u) ? (uint64_t)g_guest_arena_size : 0x37800000ull;
    return (va >= 0x00800000ull && len <= hi && va <= hi - len);
#endif
}

ACNH_ALWAYS_INLINE uint8_t  t57_ld8(const uint8_t *m, uint32_t a)   { return m[a]; }
ACNH_ALWAYS_INLINE uint16_t t57_ld16(const uint8_t *m, uint32_t a)  { return le_ld16(m + a); }
ACNH_ALWAYS_INLINE uint32_t t57_ld32(const uint8_t *m, uint32_t a)  { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE uint64_t t57_ld64(const uint8_t *m, uint32_t a)  { return le_ld64_off(m, a); }
ACNH_ALWAYS_INLINE uint32_t t57_ldp32(const uint8_t *m, uint32_t a) { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE float    t57_ldf32(const uint8_t *m, uint32_t a) { return le_ldf32(m + a); }

ACNH_ALWAYS_INLINE void t57_st8(uint8_t *m, uint32_t a, uint8_t v)   { m[a] = v; }
ACNH_ALWAYS_INLINE void t57_st16(uint8_t *m, uint32_t a, uint16_t v) { le_st16(m + a, v); }
ACNH_ALWAYS_INLINE void t57_st32(uint8_t *m, uint32_t a, uint32_t v) {
#if defined(__PPC__) && !defined(__PPC64__) && ACNH_HOST_BE
    __asm__ (
        "stwbrx %[val], %[mem], %[ea]"
        : "+m"(*(char (*)[])m)
        : [mem]"b"(m), [ea]"r"(a), [val]"r"(v)
    );
#else
    le_st32(m + a, v);
#endif
}
ACNH_ALWAYS_INLINE void t57_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64_off(m, a, v); }
ACNH_ALWAYS_INLINE void t57_stf32(uint8_t *m, uint32_t a, float v) {
    uint32_t u;
    memcpy(&u, &v, sizeof u);
    t57_st32(m, a, u);
}

ACNH_ALWAYS_INLINE uint8_t t57_ldarb(const uint8_t *m, uint32_t a) {
    return __atomic_load_n(m + a, __ATOMIC_ACQUIRE);
}

ACNH_ALWAYS_INLINE float t57_u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

ACNH_ALWAYS_INLINE uint32_t t57_f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

ACNH_ALWAYS_INLINE float t57_v_getf32(const V128 *v) {
    return le_ldf32(v->b);
}

ACNH_ALWAYS_INLINE void t57_v_setf32_zero_hi(Cpu *c, unsigned reg, float val) {
    memset(c->v[reg].b, 0, 16u);
    le_stf32(c->v[reg].b, val);
}

// Exact ARM64 fmaxnm (IEEE-754 maxNum: returns non-NaN if one is NaN, +0.0 over -0.0)
ACNH_ALWAYS_INLINE float t57_fmaxnmf(float a, float b) {
    if (a != a) return b;
    if (b != b) return a;
    if (a > b) return a;
    if (b > a) return b;
    // Equal (handles +0.0 vs -0.0)
    return ((t57_f32_to_u32(a) & 0x80000000u) != 0u) ? b : a;
}

// Exact ARM64 fmin (propagates NaN; chooses -0.0 over +0.0)
ACNH_ALWAYS_INLINE float t57_fminf(float a, float b) {
    if (a != a) return a;
    if (b != b) return b;
    if (a < b) return a;
    if (b < a) return b;
    // Equal (handles +0.0 vs -0.0)
    return ((t57_f32_to_u32(a) & 0x80000000u) != 0u) ? a : b;
}

ACNH_ALWAYS_INLINE void t57_ld4f(const uint8_t *m, uint32_t a, float out[4]) {
    out[0] = t57_ldf32(m, a + 0u);
    out[1] = t57_ldf32(m, a + 4u);
    out[2] = t57_ldf32(m, a + 8u);
    out[3] = t57_ldf32(m, a + 12u);
}

ACNH_ALWAYS_INLINE void t57_st4f(uint8_t *m, uint32_t a, const float in[4]) {
    t57_stf32(m, a + 0u,  in[0]);
    t57_stf32(m, a + 4u,  in[1]);
    t57_stf32(m, a + 8u,  in[2]);
    t57_stf32(m, a + 12u, in[3]);
}

ACNH_ALWAYS_INLINE void t57_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

ACNH_ALWAYS_INLINE void t57_tailcall(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t57_call_hle(Cpu *c, void (*fn)(Cpu *), uint64_t target, uint64_t ret_lr) {
    (void)target;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}

ACNH_ALWAYS_INLINE void t57_tailcall_hle(Cpu *c, void (*fn)(Cpu *), uint64_t target) {
    (void)target;
    fn(c);
}

ACNH_ALWAYS_INLINE uint32_t t57_nvn_resolve_slot(const uint8_t *m, uint32_t got_va,
                                                 uint32_t *slot_cache) {
    uint32_t slot = t57_ld32_relaxed(slot_cache);
    if (__builtin_expect(slot == 0u, 0)) {
        slot = t57_ldp32(m, got_va);
        t57_st32_relaxed(slot_cache, slot);
    }
    return slot;
}

ACNH_ALWAYS_INLINE void t57_call_nvn_direct(Cpu *c, uint32_t got_va, uint32_t *slot_cache,
                                            uint32_t expected_va, HostFn direct_fn,
                                            uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t slot = t57_nvn_resolve_slot(m, got_va, slot_cache);
    uint32_t lo   = t57_ld32(m, slot);
    uint32_t hi   = t57_ld32(m, slot + 4u);
    if (__builtin_expect(direct_fn != NULL && expected_va != 0u &&
                         lo == expected_va && hi == 0u, 1)) {
        direct_fn(c);
        return;
    }
    t57_call(c, ((uint64_t)hi << 32) | (uint64_t)lo, ret_lr);
}

#define T57_CALL_NVN(c, got_va, proc_name, ret_lr) \
    t57_call_nvn_direct((c), (got_va), &s_t57_slot_##proc_name, s_t57_va_##proc_name, \
                        s_t57_fn_##proc_name, (ret_lr))
#else
#define t57_call_hle(c, fn, target, ret_lr) t57_call((c), (target), (ret_lr))
#define t57_tailcall_hle(c, fn, target)     t57_tailcall((c), (target))
#define T57_CALL_NVN(c, got_va, proc_name, ret_lr) \
    do { \
        const uint8_t *_m = (c)->mem; \
        uint64_t _fn = t57_ld64(_m, t57_ldp32(_m, (got_va))); \
        t57_call((c), _fn, (ret_lr)); \
    } while (0)
#endif

// Exact ARM64 `fsqrt sD, sN; fcmp sD, sD; b.vs bl 0x0320e570`
ACNH_ALWAYS_INLINE float t57_fsqrt_checked(Cpu *c, float x, uint64_t ret_lr) {
    float r = t57_raw_sqrtf(x);
    if (__builtin_expect(r != r, 0)) {
        t57_v_setf32_zero_hi(c, 0u, x);
        t57_call(c, 0x0320e570ull, ret_lr);
        r = t57_v_getf32(&c->v[0]);
    }
    return r;
}

// Direct C libm trig on Wii U; PLT stubs in standalone for 0-ULP Unicorn differential parity.
ACNH_ALWAYS_INLINE float t57_sinf(Cpu *c, float x, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    t57_v_setf32_zero_hi(c, 0u, x);
    t57_call(c, 0x0320e580ull, ret_lr);
    return t57_v_getf32(&c->v[0]);
#else
    (void)c;
    (void)ret_lr;
    return sinf(x);
#endif
}

ACNH_ALWAYS_INLINE float t57_cosf(Cpu *c, float x, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    t57_v_setf32_zero_hi(c, 0u, x);
    t57_call(c, 0x0320e590ull, ret_lr);
    return t57_v_getf32(&c->v[0]);
#else
    (void)c;
    (void)ret_lr;
    return cosf(x);
#endif
}

// ============================================================================
// Verified pure-leaf inline helpers (non-standalone fast-paths, 0-ULP exact)
// ============================================================================
#ifndef GAME_HOT_HLE_STANDALONE
// 0x02bdb0b0 (5i pure leaf): [x0 + 0x50] * rodata[0x039d5ecc]
ACNH_ALWAYS_INLINE float t57_inline_02bdb0b0(const uint8_t *m, uint32_t x0) {
    return t57_ldf32(m, x0 + 0x50u) * t57_ldf32(m, 0x039d5eccu);
}

// 0x02bdb0d0 (5i pure leaf): [x0 + 0x54] * rodata[0x039d5ecc]
ACNH_ALWAYS_INLINE float t57_inline_02bdb0d0(const uint8_t *m, uint32_t x0) {
    return t57_ldf32(m, x0 + 0x54u) * t57_ldf32(m, 0x039d5eccu);
}

// 0x02bdaf90 (12i pure leaf): occlusion volume factor
ACNH_ALWAYS_INLINE float t57_inline_02bdaf90(const uint8_t *m, uint32_t x0, float s0) {
    if (!(s0 > 0.0f)) return 1.0f;
    float s1 = s0;
    float v  = t57_ldf32(m, x0 + 0x58u);
    if (s1 >= 1.0f) return v;
    return 1.0f - ((1.0f - v) * s1);
}

// 0x02bdafd0 (11i pure leaf): occlusion LPF factor
ACNH_ALWAYS_INLINE float t57_inline_02bdafd0(const uint8_t *m, uint32_t x0, float s0) {
    if (!(s0 > 0.0f)) return 0.0f;
    float s1 = s0;
    float v  = t57_ldf32(m, x0 + 0x5cu);
    if (s1 >= 1.0f) return v;
    return v * s1;
}

// 0x029c3f70 (6i pure leaf): memory block offset in pool
ACNH_ALWAYS_INLINE uint64_t t57_inline_029c3f70(const uint8_t *m, uint32_t x0) {
    uint64_t x8 = t57_ld64(m, x0 + 0x20u);
    if (x8 == 0ull || !t57_va_ok(x8, 0x18u)) return 0ull;
    uint64_t x9 = t57_ld64(m, x0 + 8u);
    uint64_t p10 = t57_ld64(m, (uint32_t)x8 + 0x10u);
    return x9 - p10;
}

// 0x029c3b60 (8i pure leaf): clear memory block node
ACNH_ALWAYS_INLINE void t57_inline_029c3b60(uint8_t *m, uint32_t x0) {
    uint8_t b = t57_ld8(m, x0 + 0x28u) & 0xfeu;
    t57_st64(m, x0 + 0x30u, 0ull);
    t57_st64(m, x0 + 0x18u, 0ull);
    t57_st64(m, x0 + 0x20u, 0ull);
    t57_st8(m, x0 + 0x28u, b);
    t57_st64(m, x0 + 0x08u, 0ull);
    t57_st64(m, x0 + 0x10u, 0ull);
    t57_st16(m, x0 + 0x2au, 0u);
}
#endif

// ============================================================================
// 1. 0x02960960 (180i, 0 calls): nn::g3d::SkeletonObj::CalculateWorldMtx
//    Exact 0-ULP NEON fmul/fmla/fadd 4x3 bone hierarchy world matrix builder.
// ============================================================================
ACNH_ALWAYS_INLINE void t57_copy_mtx44(uint8_t *m, uint32_t dst_va, uint32_t src_va) {
    uint64_t tmp[8];
    for (uint32_t i = 0u; i < 8u; i++) {
        tmp[i] = t57_ld64(m, src_va + i * 8u);
    }
    for (uint32_t i = 0u; i < 8u; i++) {
        t57_st64(m, dst_va + i * 8u, tmp[i]);
    }
}

ACNH_ALWAYS_INLINE void t57_skel_mul_col43(uint8_t *m, uint32_t dst_va,
                                           uint32_t parent_va, uint32_t local_va) {
    float q0[4], q1[4], q2[4], q3[4];
    float q4[4], q5[4], q6[4], q7[4];
    t57_ld4f(m, local_va  + 0x00u, q0);
    t57_ld4f(m, local_va  + 0x10u, q1);
    t57_ld4f(m, local_va  + 0x20u, q2);
    t57_ld4f(m, local_va  + 0x30u, q3);
    t57_ld4f(m, parent_va + 0x00u, q4);
    t57_ld4f(m, parent_va + 0x10u, q5);
    t57_ld4f(m, parent_va + 0x20u, q6);
    t57_ld4f(m, parent_va + 0x30u, q7);

    for (uint32_t j = 0u; j < 4u; j++) {
        uint32_t j4 = j * 4u;
        float c0 = q4[j] * q0[0];
        c0 = fmaf(q5[j], q0[1], c0);
        c0 = fmaf(q6[j], q0[2], c0);
        t57_stf32(m, dst_va + 0x00u + j4, c0);

        float c1 = q4[j] * q1[0];
        c1 = fmaf(q5[j], q1[1], c1);
        c1 = fmaf(q6[j], q1[2], c1);
        t57_stf32(m, dst_va + 0x10u + j4, c1);

        float c2 = q4[j] * q2[0];
        c2 = fmaf(q5[j], q2[1], c2);
        c2 = fmaf(q6[j], q2[2], c2);
        t57_stf32(m, dst_va + 0x20u + j4, c2);

        float c3 = q4[j] * q3[0];
        c3 = fmaf(q5[j], q3[1], c3);
        c3 = fmaf(q6[j], q3[2], c3);
        t57_stf32(m, dst_va + 0x30u + j4, q7[j] + c3);
    }
}

ACNH_HOT void hle_game_02960960(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x0 = c->x[0];
    uint64_t x1 = c->x[1];
    if (__builtin_expect(!t57_va_ok(x0, 0x52u) || !t57_va_ok(x1, 0x40u), 0)) return;

    uint32_t x0_32 = (uint32_t)x0;
    uint32_t x1_32 = (uint32_t)x1;
    uint64_t x9    = t57_ld64(m, x0_32 + 0x18u);
    uint64_t x10   = t57_ld64(m, x0_32 + 0x20u);
    uint32_t w8    = (uint32_t)t57_ld16(m, x0_32 + 0x50u);
    if (__builtin_expect(!t57_va_ok(x9, 0x60u) || !t57_va_ok(x10, 0x40u), 0)) return;

    uint32_t x9_32  = (uint32_t)x9;
    uint32_t x10_32 = (uint32_t)x10;
    uint32_t w11    = t57_ld32(m, x9_32);

    // Root bone 0
    if (((~w11) & 0x0c000000u) == 0u) {
        t57_copy_mtx44(m, x10_32, x1_32);
    } else {
        t57_skel_mul_col43(m, x10_32, x1_32, x9_32 + 0x20u);
    }

    w11 = t57_ld32(m, x9_32);
    uint32_t w12 = w11 >> 24;
    w11 = (w11 & 0x0fffffffu) | ((w12 & 3u) << 28);
    t57_st32(m, x9_32, w11);

    // Child bones 1 .. w8-1
    if (w8 >= 2u) {
        uint64_t x11_off = 0ull;
        uint32_t rem     = w8 - 1u;
        for (uint32_t iter = 0u; iter < rem; iter++, x11_off += 0x60ull) {
            uint64_t x14_base = t57_ld64(m, x0_32 + 0x10u);
            uint64_t x14_ent  = x14_base + x11_off;
            if (__builtin_expect(!t57_va_ok(x14_ent, 0x8cu), 0)) return;
            uint32_t w15 = (uint32_t)t57_ld16(m, (uint32_t)x14_ent + 0x88u);
            uint32_t w17 = (uint32_t)t57_ld16(m, (uint32_t)x14_ent + 0x8au);

            uint64_t child_loc  = x9 + (uint64_t)w15 * 0x60ull;
            uint64_t parent_loc = x9 + (uint64_t)w17 * 0x60ull;
            uint64_t child_wld  = x10 + ((uint64_t)w15 << 6);
            uint64_t parent_wld = x10 + ((uint64_t)w17 << 6);
            if (__builtin_expect(!t57_va_ok(child_loc, 0x60u) || !t57_va_ok(parent_loc, 0x60u) ||
                                 !t57_va_ok(child_wld, 0x40u) || !t57_va_ok(parent_wld, 0x40u), 0)) {
                return;
            }
            uint32_t cl32 = (uint32_t)child_loc;
            uint32_t pl32 = (uint32_t)parent_loc;
            uint32_t cw32 = (uint32_t)child_wld;
            uint32_t pw32 = (uint32_t)parent_wld;

            uint32_t w2  = t57_ld32(m, pl32);
            uint32_t w18 = t57_ld32(m, cl32);
            uint32_t nf  = ((w2 & (w18 << 4)) & 0xf0000000u) | (w18 & 0x0fffffffu);
            t57_st32(m, cl32, nf);

            w2 = t57_ld32(m, pl32);
            if (((~w2) & 0x03000000u) != 0u) {
                // Parent has non-identity segment scale: scale parent world into child world first
                float ps[4], pq0[4], pq1[4], pq2[4], pq3[4];
                t57_ld4f(m, pl32 + 0x10u, ps);
                t57_ld4f(m, pw32 + 0x00u, pq0);
                t57_ld4f(m, pw32 + 0x10u, pq1);
                t57_ld4f(m, pw32 + 0x20u, pq2);
                t57_ld4f(m, pw32 + 0x30u, pq3);

                float v3[4], v2[4], v1[4];
                for (int j = 0; j < 4; j++) {
                    v3[j] = pq0[j] * ps[0];
                    v2[j] = pq1[j] * ps[1];
                    v1[j] = pq2[j] * ps[2];
                }
                t57_st4f(m, cw32 + 0x00u, v3);
                t57_st4f(m, cw32 + 0x30u, pq3);
                t57_st4f(m, cw32 + 0x10u, v2);
                t57_st4f(m, cw32 + 0x20u, v1);

                uint32_t cf = t57_ld32(m, cl32);
                if (((~cf) & 0x0c000000u) != 0u) {
                    float l4[4], l5[4], l6[4], l7[4];
                    t57_ld4f(m, cl32 + 0x20u, l4);
                    t57_ld4f(m, cl32 + 0x30u, l5);
                    t57_ld4f(m, cl32 + 0x40u, l6);
                    t57_ld4f(m, cl32 + 0x50u, l7);

                    for (uint32_t j = 0u; j < 4u; j++) {
                        uint32_t j4 = j * 4u;
                        float r0 = v3[j] * l4[0];
                        r0 = fmaf(v2[j], l4[1], r0);
                        r0 = fmaf(v1[j], l4[2], r0);
                        t57_stf32(m, cw32 + 0x00u + j4, r0);

                        float r1 = v3[j] * l5[0];
                        r1 = fmaf(v2[j], l5[1], r1);
                        r1 = fmaf(v1[j], l5[2], r1);
                        t57_stf32(m, cw32 + 0x10u + j4, r1);

                        float r2 = v3[j] * l6[0];
                        r2 = fmaf(v2[j], l6[1], r2);
                        r2 = fmaf(v1[j], l6[2], r2);
                        t57_stf32(m, cw32 + 0x20u + j4, r2);

                        float r3 = v3[j] * l7[0];
                        r3 = fmaf(v2[j], l7[1], r3);
                        r3 = fmaf(v1[j], l7[2], r3);
                        t57_stf32(m, cw32 + 0x30u + j4, pq3[j] + r3);
                    }
                }
            } else {
                if (((~w18) & 0x0c000000u) == 0u) {
                    t57_copy_mtx44(m, cw32, pw32);
                } else {
                    t57_skel_mul_col43(m, cw32, pw32, cl32 + 0x20u);
                }
            }
        }
    }

    // Final per-bone local scale pass
    if (w8 != 0u) {
        if (__builtin_expect(!t57_va_ok(x9, (uint64_t)w8 * 0x60ull) ||
                             !t57_va_ok(x10, (uint64_t)w8 * 0x40ull), 0)) {
            return;
        }
        uint32_t loc_p = x9_32;
        uint32_t wld_p = x10_32;
        for (uint32_t k = 0u; k < w8; k++, loc_p += 0x60u, wld_p += 0x40u) {
            uint32_t f = t57_ld32(m, loc_p);
            if (((~f) & 0x03000000u) != 0u) {
                float sc[4], c0[4], c1[4], c2[4];
                t57_ld4f(m, loc_p + 0x10u, sc);
                t57_ld4f(m, wld_p + 0x00u, c0);
                t57_ld4f(m, wld_p + 0x10u, c1);
                t57_ld4f(m, wld_p + 0x20u, c2);
                for (int j = 0; j < 4; j++) {
                    c0[j] = c0[j] * sc[0];
                    c1[j] = c1[j] * sc[1];
                    c2[j] = c2[j] * sc[2];
                }
                t57_st4f(m, wld_p + 0x00u, c0);
                t57_st4f(m, wld_p + 0x10u, c1);
                t57_st4f(m, wld_p + 0x20u, c2);
            }
        }
    }
}

// ============================================================================
// 2. 0x02f63040 (396i, 3 checked fsqrt): PhiveCloth::calcScaleInvMtx
//    Extracts column scales, checks unity threshold, builds R * S * R^-1 * T^-1.
// ============================================================================
ACNH_HOT void hle_game_02f63040(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x1 = c->x[1];
    uint64_t x2 = c->x[2];
    uint32_t w3 = (uint32_t)c->x[3];
    if (__builtin_expect(!t57_va_ok(x1, 0x30u) || !t57_va_ok(x2, 0x30u), 0)) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t x1_32 = (uint32_t)x1;
    uint32_t x2_32 = (uint32_t)x2;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0xc0ull;

    uint32_t w22 = t57_ld32(m, x2_32 + 0x00u);
    uint32_t w21 = t57_ld32(m, x2_32 + 0x04u);
    uint32_t w27 = t57_ld32(m, x2_32 + 0x08u);
    uint32_t w26 = t57_ld32(m, x2_32 + 0x0cu);
    uint32_t w28 = t57_ld32(m, x2_32 + 0x10u);
    uint32_t w18 = t57_ld32(m, x2_32 + 0x14u);
    uint32_t w19 = t57_ld32(m, x2_32 + 0x18u);
    uint32_t w25 = t57_ld32(m, x2_32 + 0x1cu);
    uint32_t w23 = t57_ld32(m, x2_32 + 0x20u);
    uint32_t w1  = t57_ld32(m, x2_32 + 0x24u);
    uint32_t w20 = t57_ld32(m, x2_32 + 0x28u);
    uint32_t w24 = t57_ld32(m, x2_32 + 0x2cu);

    // Column 0 normalize
    float s11 = t57_u32_to_f32(w22);
    float s9  = t57_u32_to_f32(w28);
    float s10 = t57_u32_to_f32(w23);
    float sq0 = ((s11 * s11) + (s9 * s9)) + (s10 * s10);
    float s8  = t57_fsqrt_checked(c, sq0, 0x02f632c4ull);
    if (s8 > 0.0f) {
        float inv = 1.0f / s8;
        w22 = t57_f32_to_u32(inv * s11);
        w28 = t57_f32_to_u32(inv * s9);
        w23 = t57_f32_to_u32(inv * s10);
    } else if (s8 == 0.0f) {
        uint32_t p = t57_ldp32(m, 0x042d5cb8u);
        if (t57_va_ok((uint64_t)p, 12u)) {
            w22 = t57_ld32(m, p + 0u);
            w28 = t57_ld32(m, p + 4u);
            w23 = t57_ld32(m, p + 8u);
        }
    }

    // Column 1 normalize
    float c1_0 = t57_u32_to_f32(w21);
    float c1_1 = t57_u32_to_f32(w18);
    float c1_2 = t57_u32_to_f32(w1);
    float sq1  = ((c1_0 * c1_0) + (c1_1 * c1_1)) + (c1_2 * c1_2);
    float len1 = t57_fsqrt_checked(c, sq1, 0x02f63308ull);
    if (len1 > 0.0f) {
        float inv = 1.0f / len1;
        w21 = t57_f32_to_u32(inv * c1_0);
        w18 = t57_f32_to_u32(inv * c1_1);
        w1  = t57_f32_to_u32(inv * c1_2);
    } else if (len1 == 0.0f) {
        uint32_t p = t57_ldp32(m, 0x042e5f18u);
        if (t57_va_ok((uint64_t)p, 12u)) {
            w21 = t57_ld32(m, p + 0u);
            w18 = t57_ld32(m, p + 4u);
            w1  = t57_ld32(m, p + 8u);
        }
    }

    // Column 2 normalize
    float c2_0 = t57_u32_to_f32(w27);
    float c2_1 = t57_u32_to_f32(w19);
    float c2_2 = t57_u32_to_f32(w20);
    float sq2  = ((c2_0 * c2_0) + (c2_1 * c2_1)) + (c2_2 * c2_2);
    float len2 = t57_fsqrt_checked(c, sq2, 0x02f63350ull);
    if (len2 > 0.0f) {
        float inv = 1.0f / len2;
        w27 = t57_f32_to_u32(inv * c2_0);
        w19 = t57_f32_to_u32(inv * c2_1);
        w20 = t57_f32_to_u32(inv * c2_2);
    } else if (len2 == 0.0f) {
        uint32_t p = t57_ldp32(m, 0x042d4a50u);
        if (t57_va_ok((uint64_t)p, 12u)) {
            w27 = t57_ld32(m, p + 0u);
            w19 = t57_ld32(m, p + 4u);
            w20 = t57_ld32(m, p + 8u);
        }
    }

    // Unity-scale early out
    float min_sc = t57_ldf32(m, 0x039d6404u);
    uint32_t one_va = t57_ldp32(m, 0x042d17a8u);
    float s5 = t57_fmaxnmf(s8,   min_sc);
    float s3 = t57_fmaxnmf(len2, min_sc);
    float s4 = t57_fmaxnmf(len1, min_sc);

    float eps_hi = t57_ldf32(m, 0x039d6484u);
    float eps_lo = t57_ldf32(m, 0x039d6400u);
    if (t57_va_ok((uint64_t)one_va, 12u)) {
        float d0 = s5 - t57_ldf32(m, one_va + 0u);
        if (d0 <= eps_hi && d0 >= eps_lo) {
            float d1 = s4 - t57_ldf32(m, one_va + 4u);
            if (d1 <= eps_hi && d1 >= eps_lo) {
                float d2 = s3 - t57_ldf32(m, one_va + 8u);
                if (d2 <= eps_hi && d2 >= eps_lo) {
                    c->x[0] = 0ull;
                    c->sp   = saved_sp;
                    return;
                }
            }
        }
    }

    // Non-unity scale: compute R * S * R^-1 * T^-1 (exact ARM64 instruction order)
    float s6 = 0.0f;
    float s7 = 1.0f;
    float v1[4] = { 1.0f, 0.0f, 0.0f, t57_u32_to_f32(w26 ^ 0x80000000u) };
    float v2[4] = { 0.0f, 1.0f, 0.0f, t57_u32_to_f32(w25 ^ 0x80000000u) };
    float v0[4] = { 0.0f, 0.0f, 1.0f, t57_u32_to_f32(w24 ^ 0x80000000u) };

    if ((w3 & 1u) != 0u) {
        s5 = s7 / s5;
        s4 = s7 / s4;
        s3 = s7 / s3;
    }

    float s26 = t57_u32_to_f32(w18);
    float s24 = t57_u32_to_f32(w20);
    float s25 = t57_u32_to_f32(w1);
    float s27 = t57_u32_to_f32(w19);
    float s28 = t57_u32_to_f32(w23);
    float s8m = t57_u32_to_f32(w28);
    float s29 = t57_u32_to_f32(w22);
    float s30 = t57_u32_to_f32(w21);
    float s31 = t57_u32_to_f32(w27);

    float s16 = (s26 * s24) - (s25 * s27);
    float s22 = s28 * s26;
    float s17 = s28 * s27;
    float s18 = s8m * s24;
    float s20 = (s16 * s29) + ((s17 - s18) * s30);
    float s19 = (s8m * s25) - s22;
    float s21 = s19 * s31;
    s20 = s21 + s20;

    float inv00, inv01, inv02, inv10, inv11, inv12, inv20, inv21, inv22;
    if (s20 != 0.0f) {
        float inv_det = s7 / s20;
        float t_s21   = s30 * s24;
        float t_s22   = s25 * s31;
        float t_s7a   = s18 - s17;
        float t_s18a  = s29 * s24;
        float t_s12a  = s28 * s31;
        float t_s23a  = s30 * s27;
        float t_s9a   = s26 * s31;
        float t_s17a  = t_s21 - t_s22;
        inv01 = -(t_s17a * inv_det);       // s22
        inv10 = -(t_s7a  * inv_det);       // s17
        float t_s7b   = t_s18a - t_s12a;
        float t_s20a  = t_s23a - t_s9a;
        inv00 = s16 * inv_det;             // s23
        inv11 = t_s7b * inv_det;           // s16
        float t_s7c   = (s29 * s27) - (s8m * s31);
        inv12 = -(t_s7c * inv_det);        // s18
        inv20 = s19 * inv_det;             // s7
        float t_s19a  = (s29 * s25) - (s28 * s30);
        float t_s21a  = (s29 * s26) - (s8m * s30);
        inv02 = t_s20a * inv_det;          // s20
        inv21 = -(t_s19a * inv_det);       // s19
        inv22 = t_s21a * inv_det;          // s21
    } else {
        // Exact register state if det == 0.0f skips 0x2f63388..0x2f633f8
        inv00 = t57_v_getf32(&c->v[23]); // s23
        inv10 = s17;
        inv01 = s22;
        inv11 = s16;
        inv02 = s20;
        inv12 = s18;
        inv20 = s7;
        inv21 = s19;
        inv22 = s21;
    }

    // 0x2f633fc .. 0x2f63508: exact scalar ops with s6 = 0.0f
    float r9  = s8m * s6;
    float r13 = s29 * s6;
    float r14 = s30 * s6;
    float r29 = r9 + s29;
    float r8  = r13 + s8m;
    r9        = r13 + r9;
    r13       = s26 * s6;
    float r10 = s28 * s6;
    float r11 = s25 * s6;
    float r12 = s27 * s6;
    float r30 = r13 + s30;
    float r26 = r14 + s26;
    r13       = r14 + r13;
    r14       = s31 * s6;
    float r31 = r12 + s31;
    float r27 = r14 + s27;
    r12       = r14 + r12;
    r14       = s24 * s6;

    r29       = r29 + r10;
    r30       = r30 + r11;
    r8        = r8  + r10;
    r26       = r26 + r11;
    float r25 = r13 + s25;
    float r28 = r9  + s28;

    float a9  = r29 * s5;
    float a29 = r29 * s6;
    r31       = r31 + r14;
    r27       = r27 + r14;
    float r24 = r12 + s24;

    float a10 = r30 * s6;
    float a30 = r30 * s4;
    float a12 = r8  * s5;
    float a13 = r26 * s6;
    float a8  = r8  * s6;
    float a26 = r26 * s4;
    float a5  = r28 * s5;
    float a4  = r25 * s4;
    float a25 = r25 * s6;
    float a28 = r28 * s6;
    float a11 = r31 * s6;
    float a31 = r31 * s3;
    float a14 = r27 * s6;
    float a27 = r27 * s3;
    float a6  = r24 * s6;
    float a3  = r24 * s3;

    float b24 = a10 + a9;
    float b30 = a29 + a30;
    float b9  = a13 + a12;
    float b26 = a8  + a26;
    float b5  = a25 + a5;
    float b4  = a28 + a4;
    float b29 = a29 + a10;
    float b8  = a8  + a13;
    float b25 = a28 + a25;

    float m00 = a11 + b24; // s24
    float m01 = a11 + b30; // s28
    float m10 = a14 + b9;  // s30
    float m11 = a14 + b26; // s26
    float m20 = a6  + b5;  // s5
    float m21 = a6  + b4;  // s4
    float m02 = b29 + a31; // s6
    float m12 = b8  + a27; // s27
    float m22 = b25 + a3;  // s3

    // 0x2f6350c .. 0x2f635d4: M = [m] * [inv] (exact add order!)
    float q3[4], q5[4], q7[4];
    q3[0] = (m02 * inv20) + ((m01 * inv10) + (m00 * inv00));
    q3[1] = (m02 * inv21) + ((m01 * inv11) + (m00 * inv01));
    q3[2] = (m02 * inv22) + ((m01 * inv12) + (m00 * inv02));
    q3[3] = t57_u32_to_f32(w26);

    q5[0] = (m12 * inv20) + ((m11 * inv10) + (m10 * inv00));
    q5[1] = (m12 * inv21) + ((m11 * inv11) + (m10 * inv01));
    q5[2] = (m12 * inv22) + ((m11 * inv12) + (m10 * inv02));
    q5[3] = t57_u32_to_f32(w25);

    q7[0] = (m22 * inv20) + ((m21 * inv10) + (m20 * inv00));
    q7[1] = (m22 * inv21) + ((m21 * inv11) + (m20 * inv01));
    q7[2] = (m22 * inv22) + ((m21 * inv12) + (m20 * inv02));
    q7[3] = t57_u32_to_f32(w24);

    // 0x2f635e0 .. 0x2f63638: exact NEON fmul/fmla/fadd with T^-1 rows (v1, v2, v0)
    float out0[4], out1[4], out2[4];
    for (int k = 0; k < 4; k++) {
        float acc0 = v1[k] * q3[0];
        acc0 = fmaf(v2[k], q3[1], acc0);
        acc0 = fmaf(v0[k], q3[2], acc0);
        out0[k] = ((k == 3) ? q3[3] : 0.0f) + acc0;

        float acc1 = v1[k] * q5[0];
        acc1 = fmaf(v2[k], q5[1], acc1);
        acc1 = fmaf(v0[k], q5[2], acc1);
        out1[k] = ((k == 3) ? q5[3] : 0.0f) + acc1;

        float acc2 = v1[k] * q7[0];
        acc2 = fmaf(v2[k], q7[1], acc2);
        acc2 = fmaf(v0[k], q7[2], acc2);
        out2[k] = ((k == 3) ? q7[3] : 0.0f) + acc2;
    }
    t57_st4f(m, x1_32 + 0x00u, out0);
    t57_st4f(m, x1_32 + 0x10u, out1);
    t57_st4f(m, x1_32 + 0x20u, out2);

    c->x[0] = 1ull;
    c->sp   = saved_sp;
}

// ============================================================================
// 3. 0x02aa7160 (100i, 0 calls): agl::sdw::calcDepthBoundLeaf
//    Pure f32 nested vertex-array projection returning (s0, s1, s2).
// ============================================================================
ACNH_HOT void hle_game_02aa7160(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x0 = c->x[0];
    uint64_t x1 = c->x[1];
    if (__builtin_expect(!t57_va_ok(x0, 0xb4u) || !t57_va_ok(x1, 0x30u), 0)) {
        float flt_min = t57_u32_to_f32(0xff7fffffu);
        t57_v_setf32_zero_hi(c, 0u, flt_min);
        t57_v_setf32_zero_hi(c, 1u, flt_min);
        t57_v_setf32_zero_hi(c, 2u, flt_min);
        return;
    }
    uint32_t x0_32 = (uint32_t)x0;
    uint32_t x1_32 = (uint32_t)x1;

    int32_t  w8_idx = (int32_t)t57_ld32(m, x0_32 + 0x48u);
    uint64_t x10    = x0 + 0x18ull;
    uint64_t x11    = ((uint32_t)w8_idx < 2u) ? (x10 + (uint64_t)(int64_t)w8_idx * 0x18ull) : x10;
    int32_t  outer_n = (int32_t)t57_ld32(m, (uint32_t)x11 + 0x10u);
    float    init_f  = t57_ldf32(m, 0x039d6394u);

    if (outer_n < 1) {
        t57_v_setf32_zero_hi(c, 0u, init_f);
        t57_v_setf32_zero_hi(c, 1u, init_f);
        t57_v_setf32_zero_hi(c, 2u, init_f);
        return;
    }

    uint32_t cap_outer = t57_ld32(m, (uint32_t)x11);
    uint64_t arr_outer = t57_ld64(m, (uint32_t)x11 + 8u);
    float s0 = init_f;
    float s1 = init_f;
    float s2 = init_f;
    float s4 = 0.0f;

    for (int64_t x9 = 0; x9 < (int64_t)outer_n; x9++) {
        uint64_t oi = ((uint64_t)x9 < (uint64_t)cap_outer) ? (uint64_t)x9 : 0ull;
        if (__builtin_expect(!t57_va_ok(arr_outer + (oi << 3), 8u), 0)) break;
        uint64_t x15 = t57_ld64(m, (uint32_t)(arr_outer + (oi << 3)));
        if (__builtin_expect(!t57_va_ok(x15, 0x14u), 0)) continue;
        int32_t inner_n = (int32_t)t57_ld32(m, (uint32_t)x15 + 0x10u);
        if (inner_n < 1) continue;

        float    s23 = t57_ldf32(m, x0_32 + 0xb0u);
        float    s24 = -s23;
        uint32_t cap_in = t57_ld32(m, (uint32_t)x15);
        uint64_t arr_in = t57_ld64(m, (uint32_t)x15 + 8u);

        float m00 = t57_ldf32(m, x1_32 + 0x00u);
        float m01 = t57_ldf32(m, x1_32 + 0x04u);
        float m02 = t57_ldf32(m, x1_32 + 0x08u);
        float m03 = t57_ldf32(m, x1_32 + 0x0cu);
        float m10 = t57_ldf32(m, x1_32 + 0x10u);
        float m11 = t57_ldf32(m, x1_32 + 0x14u);
        float m12 = t57_ldf32(m, x1_32 + 0x18u);
        float m13 = t57_ldf32(m, x1_32 + 0x1cu);
        float m20 = t57_ldf32(m, x1_32 + 0x20u);
        float m21 = t57_ldf32(m, x1_32 + 0x24u);
        float m22 = t57_ldf32(m, x1_32 + 0x28u);
        float m23 = t57_ldf32(m, x1_32 + 0x2cu);

        uint64_t x16 = arr_in;
        for (int64_t x13 = 0; x13 < (int64_t)inner_n; x13++, x16 += 0xcull) {
            uint64_t x17 = ((uint64_t)x13 < (uint64_t)cap_in) ? x16 : arr_in;
            if (__builtin_expect(!t57_va_ok(x17, 12u), 0)) break;
            float vx = t57_ldf32(m, (uint32_t)x17 + 0u);
            float vy = t57_ldf32(m, (uint32_t)x17 + 4u);
            float vz = t57_ldf32(m, (uint32_t)x17 + 8u);

            float px = m03 + (((vx * m00) + (vy * m01)) + (vz * m02));
            float py = m13 + (((vx * m10) + (vy * m11)) + (vz * m12));
            float pz = m23 + (((vx * m20) + (vy * m21)) + (vz * m22));
            float diff = s2 - pz;

            if (diff <= s23 && diff >= s24) {
                float a0 = s0 * s4;
                float a1 = s1 * s4;
                float a2 = s2 * s4;
                s4 = s4 + 1.0f;
                float inv = 1.0f / s4;
                s0 = inv * (a0 + px);
                s1 = inv * (a1 + py);
                s2 = inv * (a2 + pz);
            } else if (pz > s2) {
                s0 = px;
                s1 = py;
                s2 = pz;
                s4 = 1.0f;
            }
        }
    }

    t57_v_setf32_zero_hi(c, 0u, s0);
    t57_v_setf32_zero_hi(c, 1u, s1);
    t57_v_setf32_zero_hi(c, 2u, s2);
}

// ============================================================================
// 4. 0x02aa2630 (128i): agl::sdw::LightCam::setup
//    Normalizes direction vector, computes safe up axis, calls 0x02a9fda0,
//    and initializes [x0 + 0x30..0x70] projection matrix + flag.
// ============================================================================
ACNH_HOT void hle_game_02aa2630(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x19 = c->x[0];
    uint64_t x20 = c->x[1];
    if (__builtin_expect(!t57_va_ok(x19, 0x71u) || !t57_va_ok(x20, 12u), 0)) return;

    uint64_t saved_sp = c->sp;
    uint64_t sp = saved_sp - 0x60ull;
    c->sp = sp;
    uint32_t sp32  = (uint32_t)sp;
    uint32_t x19_32 = (uint32_t)x19;
    uint32_t x20_32 = (uint32_t)x20;
    if (__builtin_expect(!t57_va_ok(sp, 0x60u), 0)) {
        c->sp = saved_sp;
        return;
    }

    float s8  = t57_ldf32(m, x20_32 + 0u);
    float s9  = t57_ldf32(m, x20_32 + 4u);
    float s10 = t57_ldf32(m, x20_32 + 8u);
    float sq  = ((s8 * s8) + (s9 * s9)) + (s10 * s10);
    float len = t57_fsqrt_checked(c, sq, 0x02aa2718ull);
    if (len > 0.0f) {
        float inv = 1.0f / len;
        s8  = s8  * inv;
        s9  = s9  * inv;
        s10 = s10 * inv;
    }

    uint32_t ax_x = t57_ldp32(m, 0x042d5cb8u);
    float rx = 0.0f, ry = 0.0f, rz = 0.0f;
    if (t57_va_ok((uint64_t)ax_x, 12u)) {
        rx = t57_ldf32(m, ax_x + 0u);
        ry = t57_ldf32(m, ax_x + 4u);
        rz = t57_ldf32(m, ax_x + 8u);
    }
    float s11 = (s9 * rz) - (s10 * ry);
    float s12 = (s10 * rx) - (s8 * rz);
    float s13 = (s8 * ry) - (s9 * rx);
    // Exact order: fadd s0, s11*s11, s12*s12; fadd s1, s13*s13, s0
    float csq = (s13 * s13) + ((s11 * s11) + (s12 * s12));
    t57_stf32(m, sp32 + 0u, s11);
    t57_stf32(m, sp32 + 4u, s12);
    t57_stf32(m, sp32 + 8u, s13);

    float clen = t57_fsqrt_checked(c, csq, 0x02aa272cull);
    if (clen > 0.0f) {
        float inv = 1.0f / clen;
        s11 = inv * s11;
        s12 = inv * s12;
        s13 = inv * s13;
        t57_stf32(m, sp32 + 0u, s11);
        t57_stf32(m, sp32 + 4u, s12);
        t57_stf32(m, sp32 + 8u, s13);
    }

    float eps = t57_ldf32(m, 0x039d6484u);
    bool use_z_axis = false;
    if (clen < eps) {
        use_z_axis = true;
    } else {
        float dot = ((s8 * s11) + (s9 * s12)) + (s10 * s13);
        // Exact ARM64 `fcmp s0, #0.0; fcsel s0, -s0, s0, lt` (lt includes NaN)
        float adot = (!(dot >= 0.0f)) ? (-dot) : dot;
        float lim  = t57_ldf32(m, 0x039d5e4cu);
        if (adot > lim) {
            use_z_axis = true;
        }
    }

    if (use_z_axis) {
        uint32_t ax_z = t57_ldp32(m, 0x042d4a50u);
        float zx = 0.0f, zy = 0.0f, zz = 0.0f;
        if (t57_va_ok((uint64_t)ax_z, 12u)) {
            zx = t57_ldf32(m, ax_z + 0u);
            zy = t57_ldf32(m, ax_z + 4u);
            zz = t57_ldf32(m, ax_z + 8u);
        }
        float cx = (s9 * zz) - (s10 * zy);
        float cy = (s10 * zx) - (s8 * zz);
        float cz = (s8 * zy) - (s9 * zx);
        t57_stf32(m, sp32 + 0u, cx);
        t57_stf32(m, sp32 + 4u, cy);
        t57_stf32(m, sp32 + 8u, cz);
    }

    uint64_t zero_vec = t57_ld64(m, 0x042d06b0u);
    c->x[0] = x19;
    c->x[1] = zero_vec;
    c->x[2] = x20;
    c->x[3] = sp;
    t57_call(c, 0x02a9fda0ull, 0x02aa27e4ull);

    t57_st64(m, x19_32 + 0x30u, 0x000000003f800000ull);
    t57_st64(m, x19_32 + 0x38u, 0ull);
    t57_st64(m, x19_32 + 0x40u, 0x3f80000000000000ull);
    t57_st64(m, x19_32 + 0x48u, 0ull);
    t57_st64(m, x19_32 + 0x50u, 0ull);
    t57_st32(m, x19_32 + 0x58u, 0xbf800000u);
    t57_st64(m, x19_32 + 0x5cu, 0ull);
    t57_st64(m, x19_32 + 0x64u, 0ull);
    t57_st32(m, x19_32 + 0x6cu, 0x3f800000u);
    t57_st8(m,  x19_32 + 0x70u, 1u);

    c->sp = saved_sp;
}

// ============================================================================
// 5. 0x02aa32e0 (164i): agl::sdw::DepthShadow::calcFrustum
//    Direct calls t2/t4/t9 HLEs; keeps 0x02aa3570 via rt_dispatch so
//    acnh_perf_gate_shadow_crop hook stays 100% intact.
// ============================================================================
ACNH_HOT void hle_game_02aa32e0(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x19 = c->x[0];
    uint64_t x21 = c->x[1];
    uint64_t x23 = c->x[2];
    uint64_t x22 = c->x[3];
    V128 v9  = c->v[0];
    V128 v8  = c->v[1];
    V128 v10 = c->v[2];
    if (__builtin_expect(!t57_va_ok(x19, 0x5c0u) || !t57_va_ok(x21, 0x74u) ||
                         !t57_va_ok(x23, 0x30u) || !t57_va_ok(x22, 0x40u), 0)) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint64_t sp = saved_sp - 0x90ull;
    c->sp = sp;
    uint32_t sp32   = (uint32_t)sp;
    uint32_t x19_32 = (uint32_t)x19;
    uint32_t x21_32 = (uint32_t)x21;
    uint32_t x23_32 = (uint32_t)x23;
    uint32_t x22_32 = (uint32_t)x22;
    if (__builtin_expect(!t57_va_ok(sp, 0x90u), 0)) {
        c->sp = saved_sp;
        return;
    }

    uint32_t mode = t57_ld32(m, x19_32 + 0x68u);
    uint64_t x20  = x19 + 0x150ull;
    t57_stf32(m, x19_32 + 0x13cu, t57_v_getf32(&v9));
    t57_stf32(m, x19_32 + 0x14cu, t57_v_getf32(&v8));

    if (mode == 2u) {
        c->x[0] = x21;
        c->x[1] = x20;
        c->x[2] = x19 + 0x180ull;
        c->x[3] = t57_ld64(m, 0x042d4a50u);
        t57_call(c, 0x02aa29b0ull, 0x02aa334cull);
    } else {
        c->x[0] = x21;
        c->x[1] = x20;
        c->x[2] = x19 + 0x180ull;
        c->x[3] = x23;
        t57_call(c, 0x02aa2870ull, 0x02aa3360ull);
    }

    c->v[0] = v9;
    c->v[1] = v8;
    c->x[0] = x19 + 0x78ull;
    c->x[1] = x23;
    c->x[2] = x22;
    t57_stf32(m, x19_32 + 0x128u, t57_v_getf32(&v10));
    t57_call_hle(c, hle_game_02aa8250, 0x02aa8250ull, 0x02aa337cull);

    memcpy(m + x19_32 + 0x320u, m + x23_32, 0x30u);
    memcpy(m + x19_32 + 0x350u, m + x22_32, 0x40u);

    uint8_t flag70 = t57_ld8(m, x21_32 + 0x70u);
    t57_st8(m,  x19_32 + 0x5bcu, flag70);
    t57_st32(m, x19_32 + 0x438u, 0u);

    if (flag70 != 0u) {
        t57_st64(m, x19_32 + 0x40u, t57_ld64(m, 0x0431a658u));
        t57_st64(m, x19_32 + 0x48u, 0ull);
        t57_st64(m, x19_32 + 0x30u, t57_ld64(m, 0x0431a650u));
        t57_st64(m, x19_32 + 0x38u, 0ull);

        t57_v_setf32_zero_hi(c, 0u, 0.0f);
        t57_v_setf32_zero_hi(c, 1u, 0.0f);
        c->x[0] = x19;
        c->x[1] = x19 + 0x320ull;
        c->x[2] = 1ull;
        c->x[3] = t57_ld64(m, 0x0431a0e8u);
        // MUST use rt_dispatch so acnh_perf_gate_shadow_crop hook executes!
        t57_call(c, 0x02aa3570ull, 0x02aa3404ull);

        memcpy(m + sp32, m + x19_32 + 0x150u, 0x30u);
        c->x[0] = sp + 0x30ull;
        c->x[1] = sp;
        t57_call(c, 0x02a9fca0ull, 0x02aa3428ull);

        t57_st64(m, sp32 + 0u, t57_ld64(m, sp32 + 0x30u));
        t57_st32(m, sp32 + 8u, t57_ld32(m, sp32 + 0x38u));

        float p378 = t57_ldf32(m, x19_32 + 0x378u);
        float p13c = t57_ldf32(m, x19_32 + 0x13cu);
        float p388 = t57_ldf32(m, x19_32 + 0x388u);
        float p37c = t57_ldf32(m, x19_32 + 0x37cu);
        float p38c = t57_ldf32(m, x19_32 + 0x38cu);
        float s0   = (p37c - (p378 * p13c)) / (p38c - (p13c * p388));

        float p14c = t57_ldf32(m, x19_32 + 0x14cu);
        float s1   = (p37c - (p378 * p14c)) / (p38c - (p388 * p14c));

        t57_v_setf32_zero_hi(c, 0u, s0);
        t57_v_setf32_zero_hi(c, 1u, s1);
        c->x[0] = x19;
        c->x[1] = x19 + 0x320ull;
        c->x[2] = x19 + 0x350ull;
        c->x[3] = sp;
        c->x[4] = 1ull;
        t57_call_hle(c, hle_game_02aa3890, 0x02aa3890ull, 0x02aa3490ull);

        c->x[0] = x19;
        t57_call_hle(c, hle_game_02aa3e80, 0x02aa3e80ull, 0x02aa3498ull);
    } else {
        memcpy(m + x19_32 + 0x270u, m + x19_32 + 0x150u, 0x70u);
        t57_st64(m, x19_32 + 0x40u, t57_ld64(m, 0x0431a660u));
        t57_st64(m, x19_32 + 0x48u, 0ull);
        t57_st64(m, x19_32 + 0x30u, t57_ld64(m, 0x0431a668u));
        t57_st64(m, x19_32 + 0x38u, 0ull);

        t57_v_setf32_zero_hi(c, 0u, -1.0f);
        t57_v_setf32_zero_hi(c, 1u,  1.0f);
        c->x[0] = x19;
        c->x[1] = x19 + 0x270ull;
        c->x[2] = x19 + 0x2a0ull;
        c->x[3] = 0ull;
        c->x[4] = 0ull;
        t57_call_hle(c, hle_game_02aa3890, 0x02aa3890ull, 0x02aa34f4ull);
    }

    // Reset 6 bounding boxes (+FLT_MAX,+FLT_MAX,+FLT_MAX / -FLT_MAX,-FLT_MAX,-FLT_MAX)
    static const uint32_t k_aabb_offs[6] = {
        0x390u, 0x3a8u, 0x3c0u, 0x3d8u, 0x3f0u, 0x408u
    };
    const uint64_t k_hi  = 0x7f7fffff7f7fffffull;
    const uint64_t k_mid = 0xff7fffff7f7fffffull;
    const uint64_t k_lo  = 0xff7fffffff7fffffull;
    for (int i = 0; i < 6; i++) {
        uint32_t o = x19_32 + k_aabb_offs[i];
        t57_st64(m, o + 0x00u, k_hi);
        t57_st64(m, o + 0x08u, k_mid);
        t57_st64(m, o + 0x10u, k_lo);
    }

    c->sp = saved_sp;
}

// ============================================================================
// 6. 0x020422e0 (308i): MultiPosSound::calc (Worker Core 3D Audio Spatializer)
//    Direct calls 0x0101c520; inlines 4 pure occlusion leaves in non-standalone.
// ============================================================================
ACNH_HOT void hle_game_020422e0(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x19 = c->x[0];
    uint64_t x21 = c->x[1];
    uint64_t x20 = c->x[2];
    uint64_t x23 = c->x[3];
    uint64_t x22 = c->x[4];
    float    s8  = t57_v_getf32(&c->v[0]);

    if (__builtin_expect(!t57_va_ok(x19, 0x1290u) || !t57_va_ok(x21, 12u) ||
                         !t57_va_ok(x20, 12u) || !t57_va_ok(x23, 0xa0u), 0)) {
        c->x[0] = 0ull;
        return;
    }

    uint64_t saved_sp = c->sp;
    uint64_t sp = saved_sp - 0xc0ull;
    c->sp = sp;
    uint32_t sp32   = (uint32_t)sp;
    uint32_t x19_32 = (uint32_t)x19;
    uint32_t x21_32 = (uint32_t)x21;
    uint32_t x20_32 = (uint32_t)x20;
    uint32_t x23_32 = (uint32_t)x23;
    if (__builtin_expect(!t57_va_ok(sp, 0xc0u), 0)) {
        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }

    t57_st64(m, sp32 + 0x28u, 0ull);
    t57_st64(m, sp32 + 0x30u, 0ull);
    t57_st64(m, sp32 + 0x38u, 0ull);
    c->x[0] = sp + 0x28ull;
    c->x[1] = x20;
    t57_call(c, 0x020702f0ull, 0x02042334ull);

    t57_st32(m, sp32 + 8u, 0u);
    int32_t idx0 = (int32_t)t57_ld32(m, sp32 + 8u);
    uint64_t x25_base = x23 + 0x60ull;
    uint64_t curve_slot = ((uint32_t)idx0 < 5u) ? (x25_base + ((uint64_t)(int64_t)idx0 << 3)) : x25_base;
    float    s10 = t57_ldf32(m, sp32 + 0x2cu);
    uint64_t x24 = t57_ld64(m, (uint32_t)curve_slot);

    if (t57_ld8(m, x19_32 + 9u) != 0u) {
        float dist2 = s10 * s10;
        float maxd2 = t57_ldf32(m, x19_32 + 0x126cu);
        if (dist2 >= maxd2) {
            c->x[0] = 0ull;
            c->sp   = saved_sp;
            return;
        }
    }

    float s9 = 1.0f;
    if (t57_ld8(m, x23_32 + 0x98u) != 0u || t57_ld8(m, x19_32 + 0x28u) != 0u) {
        uint64_t p10 = t57_ld64(m, x19_32 + 0x10u);
        if (p10 != 0ull) {
            c->x[0] = p10 + 0x60ull;
            c->x[1] = x21;
            t57_call(c, 0x02bd6500ull, 0x02042390ull);
            s9 = t57_v_getf32(&c->v[0]);
        }
    }

    float s12 = s10 * s9;
    const float s13 = 10.0f;
    s10 = s12 / s13;

    float s11;
    if (x24 == 0ull) {
        uint64_t p90 = t57_ld64(m, x23_32 + 0x90u);
        s11 = 0.0f;
        if (p90 == 0ull) {
            s10 = 1.0f;
        } else {
            t57_v_setf32_zero_hi(c, 0u, s10);
            c->x[0] = p90;
            c->x[1] = 0ull;
            t57_call(c, 0x02bda9f0ull, 0x020423bcull);
            s10 = t57_v_getf32(&c->v[0]);
        }
    } else {
        if (__builtin_expect(!t57_va_ok(x24, 8u), 0)) {
            c->x[0] = 0ull;
            c->sp   = saved_sp;
            return;
        }
        uint64_t vt = t57_ld64(m, (uint32_t)x24);
        if (__builtin_expect(!t57_va_ok(vt, 0x30u), 0)) {
            c->x[0] = 0ull;
            c->sp   = saved_sp;
            return;
        }
        uint64_t fn = t57_ld64(m, (uint32_t)vt + 0x28u);
        t57_v_setf32_zero_hi(c, 0u, s10);
        c->x[0] = x24;
        t57_call(c, fn, 0x020423e8ull);
        s11 = t57_v_getf32(&c->v[0]);

        uint64_t p90 = t57_ld64(m, x23_32 + 0x90u);
        if (p90 != 0ull) {
            t57_v_setf32_zero_hi(c, 0u, s10);
            c->x[0] = p90;
            c->x[1] = x24;
            t57_call(c, 0x02bda9f0ull, 0x02042400ull);
            s10 = t57_v_getf32(&c->v[0]);
        } else {
            t57_v_setf32_zero_hi(c, 0u, s10);
            c->x[0] = x24;
            t57_call(c, 0x02bdab10ull, 0x02042418ull);
            s10 = t57_v_getf32(&c->v[0]);
        }
    }

    t57_st32(m, sp32 + 0x20u, 0u);
    t57_st32(m, sp32 + 0x24u, 0xbf800000u); // -1.0f
    s11 = s11 * s8;
    t57_st32(m, sp32 + 0x18u, 0x3f000000u); // 0.5f
    t57_st32(m, sp32 + 0x1cu, 0u);

    uint32_t w25;
    if (t57_ld8(m, x19_32 + 0xau) != 0u) {
        c->x[0] = x19;
        c->x[1] = sp + 0x20ull;
        c->x[2] = sp + 0x24ull;
        c->x[3] = sp + 0x1cull;
        c->x[4] = sp + 0x18ull;
        c->x[5] = x23;
        c->x[6] = sp + 0x28ull;
        t57_call(c, 0x02042060ull, 0x02042458ull);
        w25 = t57_ld32(m, sp32 + 0x24u);
    } else {
        t57_st32(m, sp32 + 8u, 2u);
        int32_t idx2 = (int32_t)t57_ld32(m, sp32 + 8u);
        uint64_t slot2 = ((uint32_t)idx2 < 5u) ? (x25_base + ((uint64_t)(int64_t)idx2 << 3)) : x25_base;
        uint64_t obj2 = t57_ld64(m, (uint32_t)slot2);
        float lpf_v;
        if (obj2 != 0ull) {
            if (__builtin_expect(!t57_va_ok(obj2, 8u), 0)) {
                c->x[0] = 0ull;
                c->sp   = saved_sp;
                return;
            }
            uint64_t vt = t57_ld64(m, (uint32_t)obj2);
            if (__builtin_expect(!t57_va_ok(vt, 0x30u), 0)) {
                c->x[0] = 0ull;
                c->sp   = saved_sp;
                return;
            }
            uint64_t fn = t57_ld64(m, (uint32_t)vt + 0x28u);
            t57_v_setf32_zero_hi(c, 0u, t57_ldf32(m, sp32 + 0x30u) / s13);
            c->x[0] = obj2;
            t57_call(c, fn, 0x0204260cull);
            lpf_v = t57_v_getf32(&c->v[0]);
        } else {
            lpf_v = 0.0f;
        }
        w25 = t57_f32_to_u32(lpf_v);
        t57_stf32(m, sp32 + 0x24u, lpf_v);
    }

    s11 = s10 * s11;

    if (x22 != 0ull) {
        uint64_t occ = t57_ld64(m, x23_32 + 0x88u);
        if (occ != 0ull && t57_va_ok(occ, 0x60u)) {
            float a0, a1;
#ifndef GAME_HOT_HLE_STANDALONE
            a0 = t57_inline_02bdb0b0(m, (uint32_t)occ);
            a1 = t57_inline_02bdb0d0(m, (uint32_t)occ);
#else
            c->x[0] = occ;
            t57_call(c, 0x02bdb0b0ull, 0x02042474ull);
            a0 = t57_v_getf32(&c->v[0]);
            c->x[0] = occ;
            t57_call(c, 0x02bdb0d0ull, 0x02042480ull);
            a1 = t57_v_getf32(&c->v[0]);
#endif
            uint64_t x24_occ = x19 + 0x1288ull;
            t57_v_setf32_zero_hi(c, 0u, a0);
            t57_v_setf32_zero_hi(c, 1u, a1);
            c->x[0] = x24_occ;
            t57_call(c, 0x02bef260ull, 0x02042498ull);

            c->x[0] = x24_occ;
            c->x[1] = x22;
            t57_call(c, 0x02bef1b0ull, 0x020424a4ull);

            uint32_t z_va = t57_ldp32(m, 0x042d06b0u);
            if (t57_va_ok((uint64_t)z_va, 12u)) {
                t57_st64(m, sp32 + 8u,    t57_ld64(m, z_va));
                t57_st32(m, sp32 + 0x10u, t57_ld32(m, z_va + 8u));
            }
            uint64_t p10 = t57_ld64(m, x19_32 + 0x10u);
            if (p10 != 0ull) {
                c->x[0] = p10;
                c->x[1] = sp + 8ull;
                t57_call(c, 0x02bd5b70ull, 0x020424ccull);
            }
            c->x[0] = x24_occ;
            c->x[1] = sp + 8ull;
            t57_call(c, 0x02bef3c0ull, 0x020424d8ull);
            float occ_t = t57_v_getf32(&c->v[0]);

            float vol_f, lpf_f;
#ifndef GAME_HOT_HLE_STANDALONE
            vol_f = t57_inline_02bdaf90(m, (uint32_t)occ, occ_t);
            lpf_f = t57_inline_02bdafd0(m, (uint32_t)occ, occ_t);
#else
            c->x[0] = occ;
            t57_v_setf32_zero_hi(c, 0u, occ_t);
            t57_call(c, 0x02bdaf90ull, 0x020424e4ull);
            vol_f = t57_v_getf32(&c->v[0]);

            c->x[0] = occ;
            t57_v_setf32_zero_hi(c, 0u, occ_t);
            t57_call(c, 0x02bdafd0ull, 0x020424f4ull);
            lpf_f = t57_v_getf32(&c->v[0]);
#endif
            s11 = s11 * vol_f;

            float c1 = t57_fminf(lpf_f, 1.0f);
            float s2 = (lpf_f < 0.0f) ? 0.0f : c1;
            float s3 = t57_ldf32(m, sp32 + 0x24u);
            float bl = s2 + (s3 * (1.0f - s2));
            float c2 = t57_fminf(bl, 1.0f);
            float s0 = (bl < 0.0f) ? 0.0f : c2;
            t57_stf32(m, sp32 + 0x24u, s0);
        }
    }

    t57_stf32(m, x19_32 + 0x30u, s11 + t57_ldf32(m, x19_32 + 0x30u));

    t57_v_setf32_zero_hi(c, 0u, t57_ldf32(m, x21_32 + 8u));
    t57_v_setf32_zero_hi(c, 1u, t57_ldf32(m, x21_32 + 0u));
    t57_call_hle(c, hle_game_0101c520, 0x0101c520ull, 0x02042540ull);

    uint32_t w0_ang = (uint32_t)c->x[0];
    uint32_t mask   = t57_ld32(m, x19_32 + 0x1278u);
    uint32_t sh     = t57_ld32(m, x19_32 + 0x127cu);
    uint64_t bin    = (uint64_t)((w0_ang + 0x40000000u) & mask) >> (sh & 63u);

    uint64_t x24_ent = ((uint32_t)bin < 0x80u)
                           ? (x19 + 0x68ull + (uint64_t)((int64_t)(int32_t)bin * 0x24ll))
                           : (x19 + 0x68ull);
    uint64_t x22_msk = ((uint32_t)bin < 0x80u)
                           ? (x19 + 0x58ull + ((bin >> 3) & ~3ull))
                           : (x19 + 0x58ull);
    uint32_t bit = 1u << ((uint32_t)bin & 31u);
    uint32_t w26 = bit & t57_ld32(m, (uint32_t)x22_msk);

    bool update_bin = true;
    if (w26 != 0u) {
        float cur_v = t57_ldf32(m, (uint32_t)x24_ent);
        if (s11 > cur_v) {
            update_bin = true;
        } else if (s11 == cur_v) {
            float cur_d = t57_ldf32(m, (uint32_t)x24_ent + 4u);
            update_bin = (cur_d > s12);
        } else {
            update_bin = false;
        }
    }

    if (update_bin) {
        float px = t57_ldf32(m, x21_32 + 0u);
        float pz = t57_ldf32(m, x21_32 + 8u);
        float h2 = (px * px) + (pz * pz);
        float hdist;
        if (h2 != 0.0f) {
            t57_v_setf32_zero_hi(c, 0u, h2);
            t57_call(c, 0x0298b4b0ull, 0x02042624ull);
            float lg = t57_v_getf32(&c->v[0]) * 0.5f;
            t57_v_setf32_zero_hi(c, 0u, lg);
            t57_call(c, 0x0298b440ull, 0x02042630ull);
            hdist = t57_v_getf32(&c->v[0]);
        } else {
            hdist = 0.0f;
        }

        uint32_t e32 = (uint32_t)x24_ent;
        float sp38 = t57_ldf32(m, sp32 + 0x38u);
        t57_stf32(m, e32 + 0x00u, s11);
        t57_stf32(m, e32 + 0x04u, s12);
        t57_st32(m,  e32 + 0x08u, t57_ld32(m, sp32 + 0x24u));
        t57_st32(m,  e32 + 0x0cu, w25);
        if (t57_ld8(m, x19_32 + 0xau) != 0u) {
            t57_st32(m, e32 + 0x10u, t57_ld32(m, sp32 + 0x20u));
            t57_st32(m, e32 + 0x14u, t57_ld32(m, sp32 + 0x1cu));
            t57_st32(m, e32 + 0x18u, t57_ld32(m, sp32 + 0x18u));
        }
        t57_stf32(m, e32 + 0x1cu, s9 * sp38);
        t57_stf32(m, e32 + 0x20u, hdist);

        if (w26 == 0u) {
            t57_st32(m, x19_32 + 0x1270u, t57_ld32(m, x19_32 + 0x1270u) + 1u);
            t57_st32(m, (uint32_t)x22_msk, t57_ld32(m, (uint32_t)x22_msk) | bit);
        }
    }

    // Track max-gain source across all positions
    float best_v = t57_ldf32(m, x19_32 + 0x2cu);
    if (best_v < s11) {
        t57_stf32(m, x19_32 + 0x2cu, s11);
        t57_st32(m,  x19_32 + 0x4cu, t57_ld32(m, x20_32 + 0u));
        t57_st32(m,  x19_32 + 0x50u, t57_ld32(m, x20_32 + 4u));
        t57_st32(m,  x19_32 + 0x54u, t57_ld32(m, x20_32 + 8u));
        t57_stf32(m, x19_32 + 0x48u, s8);
        t57_stf32(m, x19_32 + 0x34u, s12);
        t57_st32(m,  x19_32 + 0x38u, t57_ld32(m, sp32 + 0x30u));
        t57_st32(m,  x19_32 + 0x3cu, t57_ld32(m, sp32 + 0x34u));
        t57_st32(m,  x19_32 + 0x40u, t57_ld32(m, sp32 + 0x38u));
        t57_st32(m,  x19_32 + 0x44u, t57_ld32(m, sp32 + 0x3cu));
    } else if (best_v == s11) {
        float best_d = t57_ldf32(m, x19_32 + 0x34u);
        if (best_d > s12) {
            t57_stf32(m, x19_32 + 0x2cu, s11);
            t57_st32(m,  x19_32 + 0x4cu, t57_ld32(m, x20_32 + 0u));
            t57_st32(m,  x19_32 + 0x50u, t57_ld32(m, x20_32 + 4u));
            t57_st32(m,  x19_32 + 0x54u, t57_ld32(m, x20_32 + 8u));
            t57_stf32(m, x19_32 + 0x48u, s8);
            t57_stf32(m, x19_32 + 0x34u, s12);
        }
        float v30 = t57_ldf32(m, sp32 + 0x30u);
        float c38 = t57_ldf32(m, x19_32 + 0x38u);
        float c3c = t57_ldf32(m, x19_32 + 0x3cu);
        t57_stf32(m, x19_32 + 0x38u, (c38 < v30) ? c38 : v30);
        float v34 = t57_ldf32(m, sp32 + 0x34u);
        t57_stf32(m, x19_32 + 0x3cu, (c3c < v34) ? c3c : v34);
        float c40 = t57_ldf32(m, x19_32 + 0x40u);
        float c44 = t57_ldf32(m, x19_32 + 0x44u);
        float v38 = t57_ldf32(m, sp32 + 0x38u);
        t57_stf32(m, x19_32 + 0x40u, (c40 < v38) ? c40 : v38);
        float v3c = t57_ldf32(m, sp32 + 0x3cu);
        t57_stf32(m, x19_32 + 0x44u, (c44 < v3c) ? c44 : v3c);
    }

    c->x[0] = 1ull;
    c->sp   = saved_sp;
}

// ============================================================================
// 7. 0x0102e570 (4i, 0 calls): Actor::getScaleX (COLD main_p0 leaf)
//    ldr s0, [x0, #0x2a0]; ret
// ============================================================================
ACNH_HOT void hle_game_0102e570(Cpu *c) {
    uint64_t x0 = c->x[0];
    if (__builtin_expect(!t57_va_ok(x0, 0x2a4u), 0)) {
        t57_v_setf32_zero_hi(c, 0u, 0.0f);
        return;
    }
    t57_v_setf32_zero_hi(c, 0u, t57_ldf32(c->mem, (uint32_t)x0 + 0x2a0u));
}

// Cross-TU global HLE from game_hot_hle_t56_wave_w.c & intra-TU forward decl
extern void hle_game_02c4de10(Cpu *c);
void hle_game_02669af0(Cpu *c);

// ============================================================================
// 8. 0x02669a90 (24i): BcsvLock::acquire
//    3-insn fast exit when (int32_t)[x0] < 2; else direct 0x02669af0 + direct 0x029a3520.
// ============================================================================
ACNH_HOT void hle_game_02669a90(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x20 = c->x[0];
    if (__builtin_expect(!t57_va_ok(x20, 4u), 0)) return;

    int32_t mode = (int32_t)t57_ld32(m, (uint32_t)x20);
    if (__builtin_expect(mode < 2, 1)) {
        return;
    }

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;
    c->x[0] = x20;
    c->x[1] = 1ull;
    t57_call_hle(c, hle_game_02669af0, 0x02669af0ull, 0x02669ab4ull);

    uint64_t x19 = c->x[0];
    if (__builtin_expect(!t57_va_ok(x19, 0x10u), 0)) {
        c->sp = saved_sp;
        return;
    }
    uint32_t x19_32 = (uint32_t)x19;
    int32_t cnt = (int32_t)t57_ld32(m, x19_32 + 0xcu);
    if (cnt <= 0) {
        c->x[0] = x20 + 0x58ull;
        t57_call_hle(c, hle_game_029a3520, 0x029a3520ull, 0x02669accull);
        cnt = 0;
        t57_st32(m, x19_32 + 0xcu, 0u);
    }
    t57_st32(m, x19_32 + 0xcu, (uint32_t)(cnt + 1));
    c->sp = saved_sp;
}

// ============================================================================
// 9. 0x0118ef20 (84i): FieldAttr::checkFlag
//    Inlines 0x0118f070 fast path and direct-calls 0x02665e80/02665e60/02665e50.
// ============================================================================
ACNH_HOT void hle_game_0118ef20(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x0_in = c->x[0];
    uint32_t w1_in = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint64_t sp = saved_sp - 0x60ull;
    c->sp = sp;

    uint64_t x19 = 0ull;
#ifndef GAME_HOT_HLE_STANDALONE
    // Inline 0x0118f070 fast path: when [x0+8+0x1c0] >= 1 and w1 < [x0+8+0x1c0]
    uint64_t tbl_obj = x0_in + 8ull;
    if (t57_va_ok(tbl_obj, 0x1c4u)) {
        uint32_t t32 = (uint32_t)tbl_obj;
        int32_t  cnt = (int32_t)t57_ld32(m, t32 + 0x1c0u);
        if (__builtin_expect(cnt >= 1 && w1_in < (uint32_t)cnt, 1)) {
            uint32_t cap = t57_ld32(m, t32 + 0x1b0u);
            uint64_t arr = t57_ld64(m, t32 + 0x1b8u);
            int64_t  idx = (w1_in < cap) ? (int64_t)(int32_t)w1_in : 0ll;
            uint64_t ea  = arr + ((uint64_t)idx << 3);
            if (__builtin_expect(t57_va_ok(ea, 8u), 1)) {
                x19 = t57_ld64(m, (uint32_t)ea);
                goto have_row;
            }
        }
    }
#endif
    if (t57_va_ok(sp, 0x10u)) {
        t57_st32(m, (uint32_t)sp + 0xcu, w1_in);
    }
    c->x[0] = x0_in + 8ull;
    c->x[1] = (uint64_t)w1_in;
    t57_call(c, 0x0118f070ull, 0x0118ef4cull);
    x19 = c->x[0];

#ifndef GAME_HOT_HLE_STANDALONE
have_row:
#endif
    if (x19 == 0ull || !t57_va_ok(x19, 4u)) {
        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }
    uint32_t x19_32 = (uint32_t)x19;
    if (t57_ld32(m, x19_32) == 0u) {
        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }

    uint32_t x22 = t57_ldp32(m, 0x042d7210u);
    uint32_t x24 = t57_ldp32(m, 0x042d7220u);
    if (__builtin_expect(!t57_va_ok((uint64_t)x22, 1u) || !t57_va_ok((uint64_t)x24, 0x38u), 0)) {
        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }

    for (;;) {
        if (t57_ld8(m, x22) == 0u) {
            t57_st8(m, x22, 1u);
            for (uint32_t o = 0u; o < 0x38u; o += 8u) {
                t57_st64(m, x24 + o, ~0ull);
            }
            c->x[0] = x19;
            t57_call_hle(c, hle_game_02665e80, 0x02665e80ull, 0x0118f02cull);
            if (c->x[0] == 0ull) {
                c->x[0] = 0ull;
                c->sp   = saved_sp;
                return;
            }
        } else {
            int32_t off = (int32_t)t57_ld32(m, x24 + 0x10u);
            if (off >= 0) {
                uint64_t fld_va = x19 + (uint64_t)(int64_t)off;
                if (fld_va == 0ull || !t57_va_ok(fld_va, 1u)) {
                    c->x[0] = 0ull;
                } else {
                    c->x[0] = (t57_ld8(m, (uint32_t)fld_va) != 0u) ? 1ull : 0ull;
                }
                c->sp = saved_sp;
                return;
            }
            if (off != -1) {
                c->x[0] = 0ull;
                c->sp   = saved_sp;
                return;
            }
            c->x[0] = x19;
            t57_call_hle(c, hle_game_02665e80, 0x02665e80ull, 0x0118efa0ull);
            if (c->x[0] == 0ull) {
                c->x[0] = 0ull;
                c->sp   = saved_sp;
                return;
            }
        }

        uint64_t x21 = c->x[0];
        c->x[0] = x21;
        t57_call_hle(c, hle_game_02665e60, 0x02665e60ull, 0x0118efacull);
        uint64_t x20 = c->x[0];
        if (x20 == 0ull) {
            c->x[0] = 0ull;
            c->sp   = saved_sp;
            return;
        }
        c->x[0] = x21;
        t57_call_hle(c, hle_game_02665e50, 0x02665e50ull, 0x0118efbcull);
        uint32_t col_cnt = (uint32_t)c->x[0];
        t57_st32(m, x24 + 0x10u, (uint32_t)-2);
        if (col_cnt == 0u || !t57_va_ok(x20, (uint64_t)col_cnt * 8ull)) {
            c->x[0] = 0ull;
            c->sp   = saved_sp;
            return;
        }
        uint32_t x20_32 = (uint32_t)x20;
        bool found = false;
        for (uint32_t i = 0u; i < col_cnt; i++) {
            uint32_t h = t57_ld32(m, x20_32 + (i << 3));
            if (h == 0x58da05edu) {
                uint32_t v = t57_ld32(m, x20_32 + (i << 3) + 4u);
                t57_st32(m, x24 + 0x10u, (v == 0xffffffffu) ? 0u : v);
                found = true;
                break;
            }
        }
        if (!found || t57_ld32(m, x19_32) == 0u) {
            c->x[0] = 0ull;
            c->sp   = saved_sp;
            return;
        }
    }
}

// ============================================================================
// 10. 0x01719620 (140i): WaterModel::drawPass3
//     Direct calls 0x01661000 + direct NVN bridge (nvnBufferGetAddress +
//     nvnCommandBufferDrawElements).
// ============================================================================
ACNH_HOT void hle_game_01719620(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x19 = c->x[0];
    uint64_t x1  = c->x[1];
    if (__builtin_expect(!t57_va_ok(x19, 0x768u) || !t57_va_ok(x1, 0x18u), 0)) return;

    uint64_t saved_sp = c->sp;
    uint64_t sp = saved_sp - 0x80ull;
    c->sp = sp;
    uint32_t sp32   = (uint32_t)sp;
    uint32_t x19_32 = (uint32_t)x19;
    uint32_t x1_32  = (uint32_t)x1;
    if (__builtin_expect(!t57_va_ok(sp, 0x80u), 0)) {
        c->sp = saved_sp;
        return;
    }

    uint64_t p10  = t57_ld64(m, x1_32 + 0x10u);
    uint64_t p0   = t57_ld64(m, x1_32);
    if (__builtin_expect(!t57_va_ok(p10, 0x10u) || !t57_va_ok(p0, 0x20u), 0)) {
        c->sp = saved_sp;
        return;
    }
    uint64_t x21_ctx = t57_ld64(m, (uint32_t)p10 + 8u);
    uint64_t draw_ctx = t57_ld64(m, (uint32_t)p0 + 0x18u);
    t57_st64(m, sp32 + 0x10u, draw_ctx);

    // One-time __cxa_guard init
    uint32_t guard_va = t57_ldp32(m, 0x042e78c8u);
    if (__builtin_expect((t57_ldarb(m, guard_va) & 1u) == 0u, 0)) {
        c->x[0] = (uint64_t)guard_va;
        t57_call(c, 0x0320e3e0ull, 0x0171981cull);
        if ((uint32_t)c->x[0] != 0u) {
            t57_call(c, 0x01719f10ull, 0x01719824ull);
            uint64_t r0 = c->x[0];
            uint64_t p18 = t57_va_ok(r0, 0x20u) ? t57_ld64(m, (uint32_t)r0 + 0x18u) : 0ull;
            c->x[0] = t57_ld64(m, 0x042e78d0u);
            c->x[1] = 0x039758ccull;
            c->x[2] = p18;
            t57_call(c, 0x010568c0ull, 0x0171983cull);
            c->x[0] = (uint64_t)t57_ldp32(m, 0x042e78c8u);
            t57_call(c, 0x0320e3f0ull, 0x01719848ull);
        }
    }

    c->x[0] = t57_ld64(m, x19_32 + 0x760u);
    t57_call(c, 0x032022c0ull, 0x01719670ull);

    int32_t outer_cnt = (int32_t)t57_ld32(m, x19_32 + 0x650u);
    if (outer_cnt >= 1) {
        uint64_t x22 = x19 + 0x660ull;
        t57_st64(m, sp32 + 8u, x21_ctx + 0xa0ull);

        for (int64_t x26 = 0; x26 < (int64_t)outer_cnt; x26++) {
            uint32_t n0 = t57_ld32(m, x19_32 + 0x700u);
            uint32_t n1 = t57_ld32(m, x19_32 + 0x6f0u);
            uint32_t n  = (n1 < n0) ? n1 : n0;
            if (n != 0u) {
                uint64_t arr = t57_ld64(m, x19_32 + 0x6f8u);
                if (__builtin_expect(!t57_va_ok(arr, (uint64_t)n * 0x28ull), 0)) break;
                uint32_t first_mat = 1u;
                uint64_t ent = arr + 0x1cull;
                for (uint64_t x28 = 0ull; x28 < (uint64_t)n; x28++, ent += 0x28ull) {
                    uint32_t ent32 = (uint32_t)ent;
                    if (t57_ld32(m, ent32 - 4u) != 3u) continue;
                    if ((uint64_t)t57_ld32(m, ent32) != (uint64_t)x26) continue;

                    uint32_t b699 = (uint32_t)t57_ld8(m,  x19_32 + 0x699u);
                    uint32_t h69a = (uint32_t)t57_ld16(m, x19_32 + 0x69au);
                    uint32_t w24  = h69a * b699 + (uint32_t)x28;

                    uint64_t x20_buf = t57_ld64(m, x19_32 + 0x6d0u);
                    uint32_t w25_sz  = t57_ld32(m, x19_32 + 0x690u);

                    uint64_t vt1 = t57_ld64(m, x19_32 + 0x660u);
                    if (__builtin_expect(!t57_va_ok(vt1, 0x28u), 0)) break;
                    uint64_t fn1 = t57_ld64(m, (uint32_t)vt1 + 0x20u);
                    c->x[0] = x22;
                    t57_call(c, fn1, 0x017196f0ull);
                    uint32_t w25_al = w25_sz + (uint32_t)c->x[0] - 1u;

                    uint64_t vt2 = t57_ld64(m, x19_32 + 0x660u);
                    if (__builtin_expect(!t57_va_ok(vt2, 0x28u), 0)) break;
                    uint64_t fn2 = t57_ld64(m, (uint32_t)vt2 + 0x20u);
                    c->x[0] = x22;
                    t57_call(c, fn2, 0x01719708ull);
                    uint32_t stride = w25_al & (0u - (uint32_t)c->x[0]);
                    uint64_t ubo_va = x20_buf + (uint64_t)w24 * (uint64_t)stride;
                    t57_st64(m, sp32 + 0x18u, ubo_va);

                    c->x[0] = x22;
                    c->x[1] = t57_ld64(m, sp32 + 0x10u);
                    c->x[2] = sp + 0x18ull;
                    c->x[3] = t57_ld64(m, sp32 + 8u);
                    c->x[4] = 0ull;
                    c->x[5] = (uint64_t)t57_ld32(m, x19_32 + 0x690u);
                    t57_call_hle(c, hle_game_01661000, 0x01661000ull, 0x01719730ull);

                    if ((first_mat & 1u) != 0u) {
                        uint64_t base658 = t57_ld64(m, x19_32 + 0x658u);
                        uint32_t cnt650  = t57_ld32(m, x19_32 + 0x650u);
                        uint64_t item    = ((uint64_t)x26 < (uint64_t)cnt650)
                                               ? (base658 + (uint64_t)x26 * 0x418ull)
                                               : base658;
                        if (t57_va_ok(item, 0x418u)) {
                            uint32_t sub = t57_ld32(m, (uint32_t)item + 0x404u);
                            c->x[0] = item + (uint64_t)sub * 0x1e0ull + 0x20ull;
                            c->x[1] = t57_ld64(m, sp32 + 0x10u);
                            t57_call(c, 0x029db560ull, 0x01719764ull);
                        }
                    }

                    uint64_t base658 = t57_ld64(m, x19_32 + 0x658u);
                    uint32_t cnt650  = t57_ld32(m, x19_32 + 0x650u);
                    uint64_t item    = ((uint64_t)x26 < (uint64_t)cnt650)
                                           ? (base658 + (uint64_t)x26 * 0x418ull)
                                           : base658;
                    if (__builtin_expect(!t57_va_ok(item, 0x400u), 0)) break;
                    uint64_t mesh = t57_ld64(m, (uint32_t)item + 0x3f8u);
                    if (__builtin_expect(!t57_va_ok(mesh, 0x38u), 0)) continue;
                    uint32_t idx_cnt = t57_ld32(m, (uint32_t)mesh + 0x28u);
                    if (idx_cnt == 0u) continue;

                    uint64_t dctx = t57_ld64(m, sp32 + 0x10u);
                    if (__builtin_expect(!t57_va_ok(dctx, 0xc8u), 0)) break;
                    uint64_t nvn_cb = t57_ld64(m, (uint32_t)dctx + 0xc0u);
                    uint32_t prim   = t57_ld32(m, (uint32_t)mesh + 0xcu);

                    c->x[0] = mesh + 0x30ull;
                    T57_CALL_NVN(c, 0x042e7890u, nvnBufferGetAddress, 0x017197a8ull);
                    uint64_t idx_gpu = c->x[0];

                    uint32_t idx_type = t57_ld32(m, (uint32_t)mesh + 8u);
                    c->x[0] = nvn_cb;
                    c->x[1] = (uint64_t)prim;
                    c->x[2] = (uint64_t)idx_type;
                    c->x[3] = (uint64_t)idx_cnt;
                    c->x[4] = idx_gpu;
                    T57_CALL_NVN(c, 0x042e7898u, nvnCommandBufferDrawElements, 0x017197ccull);
                    first_mat = 0u;
                }
                outer_cnt = (int32_t)t57_ld32(m, x19_32 + 0x650u);
            }
        }
    }

    c->sp = saved_sp;
}

// ============================================================================
// 11. 0x02a3aea0 (80i): agl::Camera::updateProj
//     Direct calls 0x029a6c70 and 0x02a3a3f0.
// ============================================================================
ACNH_HOT void hle_game_02a3aea0(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x19 = c->x[0];
    uint64_t x20 = c->x[1];
    if (__builtin_expect(!t57_va_ok(x20, 8u), 0)) return;

    uint64_t saved_sp = c->sp;
    uint64_t sp = saved_sp - 0x50ull;
    c->sp = sp;

    uint32_t guard_va = t57_ldp32(m, 0x043198c0u);
    if (__builtin_expect((t57_ldarb(m, guard_va) & 1u) == 0u, 0)) {
        c->x[0] = (uint64_t)guard_va;
        t57_call(c, 0x0320e3e0ull, 0x02a3afb4ull);
        if ((uint32_t)c->x[0] != 0u) {
            uint64_t rtti = t57_ld64(m, 0x042e8ae8u) + 0x10ull;
            uint32_t dst  = t57_ldp32(m, 0x043198c8u);
            if (t57_va_ok((uint64_t)dst, 8u)) {
                t57_st64(m, dst, rtti);
            }
            c->x[0] = (uint64_t)t57_ldp32(m, 0x043198c0u);
            t57_call(c, 0x0320e3f0ull, 0x02a3afdcull);
        }
    }

    uint64_t vt = t57_ld64(m, (uint32_t)x20);
    if (__builtin_expect(!t57_va_ok(vt, 0x50u), 0)) {
        c->sp = saved_sp;
        return;
    }
    c->x[0] = x20;
    c->x[1] = t57_ld64(m, 0x043198c8u);
    t57_call(c, t57_ld64(m, (uint32_t)vt), 0x02a3aeecull);

    if ((c->x[0] & 1ull) != 0ull) {
        vt = t57_ld64(m, (uint32_t)x20);
        if (t57_va_ok(vt, 0x50u)) {
            c->x[0] = x20;
            t57_call(c, t57_ld64(m, (uint32_t)vt + 0x48u), 0x02a3af00ull);
        }
    }

    vt = t57_ld64(m, (uint32_t)x20);
    if (__builtin_expect(!t57_va_ok(vt, 0x50u), 0)) {
        c->sp = saved_sp;
        return;
    }
    c->x[0] = x20;
    c->x[1] = sp + 8ull;
    t57_call(c, t57_ld64(m, (uint32_t)vt + 0x40u), 0x02a3af14ull);

    c->x[0] = x20;
    t57_call_hle(c, hle_game_029a6c70, 0x029a6c70ull, 0x02a3af1cull);
    uint64_t x21 = c->x[0];

    vt = t57_ld64(m, (uint32_t)x20);
    c->x[0] = x20;
    t57_call(c, t57_ld64(m, (uint32_t)vt + 0x20u), 0x02a3af30ull);
    V128 v8 = c->v[0];

    vt = t57_ld64(m, (uint32_t)x20);
    c->x[0] = x20;
    t57_call(c, t57_ld64(m, (uint32_t)vt + 0x28u), 0x02a3af44ull);
    V128 v9 = c->v[0];

    vt = t57_ld64(m, (uint32_t)x20);
    c->x[0] = x20;
    t57_call(c, t57_ld64(m, (uint32_t)vt + 0x30u), 0x02a3af58ull);
    V128 v10 = c->v[0];

    vt = t57_ld64(m, (uint32_t)x20);
    c->x[0] = x20;
    t57_call(c, t57_ld64(m, (uint32_t)vt + 0x38u), 0x02a3af6cull);
    V128 v3 = c->v[0];

    c->v[0] = v8;
    c->v[1] = v9;
    c->v[2] = v10;
    c->v[3] = v3;
    c->x[0] = x19;
    c->x[1] = x21;
    c->x[2] = sp + 8ull;
    t57_call_hle(c, hle_game_02a3a3f0, 0x02a3a3f0ull, 0x02a3af8cull);

    c->sp = saved_sp;
}

// ============================================================================
// 12. 0x02956970 (80i): nn::g3d::MaterialAnimObj::ApplyTo
//     Iterates bound materials, calls 0x02956ab0, updates visibility bitset + callback.
// ============================================================================
ACNH_HOT void hle_game_02956970(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x20 = c->x[0];
    uint64_t x19 = c->x[1];
    if (__builtin_expect(!t57_va_ok(x20, 0x78u) || !t57_va_ok(x19, 0x88u), 0)) return;

    uint32_t x20_32 = (uint32_t)x20;
    uint32_t x19_32 = (uint32_t)x19;
    uint32_t cnt    = (uint32_t)t57_ld16(m, x20_32 + 0x64u);
    if (cnt == 0u) return;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x60ull;

    uint32_t w21    = 0u;
    uint64_t x24    = (uint64_t)cnt << 2;
    uint64_t x25    = 0x20ull;
    for (uint64_t x23 = 0ull; x23 != x24; x23 += 4ull, x25 += 0x40ull) {
        uint64_t bind_arr = t57_ld64(m, x20_32 + 0x58u);
        if (__builtin_expect(!t57_va_ok(bind_arr + x23, 4u), 0)) break;
        uint32_t w28 = t57_ld32(m, (uint32_t)(bind_arr + x23));
        if ((w28 & 0x80000000u) != 0u) continue;

        uint64_t mat_arr = t57_ld64(m, x19_32 + 0x48u);
        uint64_t x26     = t57_ld64(m, x20_32 + 0x70u);
        uint64_t x22     = (uint64_t)(w28 & 0x7fffu);
        uint64_t x27     = x26 + x25;

        c->x[0] = x20;
        c->x[1] = mat_arr + (x22 << 7);
        c->x[2] = x27 - 0x20ull;
        c->x[3] = (uint64_t)w21;
        t57_call(c, 0x02956ab0ull, 0x029569dcull);

        if (__builtin_expect(!t57_va_ok(x27, 0x16u), 0)) break;
        uint32_t x27_32 = (uint32_t)x27;
        uint32_t h12 = (uint32_t)t57_ld16(m, x27_32 + 0x12u);
        uint32_t h14 = (uint32_t)t57_ld16(m, x27_32 + 0x14u);
        w21 = w21 + h12 + h14;

        int16_t  s0e = (int16_t)t57_ld16(m, x27_32 + 0x0eu);
        uint64_t val_va;
        if (s0e != -1) {
            uint32_t h0c = (uint32_t)t57_ld16(m, x27_32 + 0x0cu);
            uint64_t p48 = t57_ld64(m, x20_32 + 0x48u);
            val_va = p48 + ((uint64_t)h0c << 2);
        } else {
            uint32_t h10 = (uint32_t)t57_ld16(m, x27_32 + 0x10u);
            if (h10 == 0xffffu) continue;
            uint64_t p_sub = t57_ld64(m, x27_32);
            val_va = p_sub + ((uint64_t)h10 << 3) + 4ull;
        }

        uint64_t bit_base = t57_ld64(m, x19_32 + 0x10u);
        uint64_t word_off = (uint64_t)(((uint32_t)x22) >> 5) << 2;
        if (__builtin_expect(!t57_va_ok(val_va, 4u) || !t57_va_ok(bit_base + word_off, 4u), 0)) {
            continue;
        }
        uint32_t w8_val  = (t57_ld32(m, (uint32_t)val_va) != 0u) ? 1u : 0u;
        uint32_t bit_msk = 1u << (w28 & 31u);
        uint32_t w12     = t57_ld32(m, (uint32_t)(bit_base + word_off));
        uint32_t old_bit = ((w12 & bit_msk) != 0u) ? 1u : 0u;
        w12 = (w12 & ~bit_msk) | (w8_val << (w28 & 31u));
        t57_st32(m, (uint32_t)(bit_base + word_off), w12);

        uint64_t cb = t57_ld64(m, x19_32 + 0x80u);
        if (cb != 0ull && (w8_val ^ old_bit) != 0u) {
            c->x[0] = x19;
            c->x[1] = x22;
            t57_call(c, cb, 0x02956a7cull);
        }
    }

    c->sp = saved_sp;
}

// ============================================================================
// 13. 0x028d1440 (60i): nn::vfx::System::DrawEmitterWrapper
//     Direct calls 0x028fa680 (nngfx SetShader).
// ============================================================================
ACNH_HOT void hle_game_028d1440(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x23 = c->x[0];
    uint64_t x22 = c->x[1];
    uint64_t x19 = c->x[2];
    uint64_t x21 = c->x[3];
    uint64_t x20 = c->x[4];
    if (__builtin_expect(!t57_va_ok(x19, 0x4d8u) || !t57_va_ok(x20, 0x18u), 0)) {
        c->x[0] = 0ull;
        return;
    }

    uint64_t saved_sp = c->sp;
    uint64_t sp = saved_sp - 0x70ull;
    c->sp = sp;
    uint32_t sp32   = (uint32_t)sp;
    uint32_t x19_32 = (uint32_t)x19;
    uint32_t x20_32 = (uint32_t)x20;
    if (__builtin_expect(!t57_va_ok(sp, 0x70u), 0)) {
        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }

    uint64_t p240 = t57_ld64(m, x19_32 + 0x240u);
    if (__builtin_expect(!t57_va_ok(p240, 0x241u), 0)) {
        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }
    if (t57_ld8(m, (uint32_t)p240 + 0x240u) == 0u && t57_ld32(m, x19_32 + 0x10u) == 0x3fu) {
        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }

    t57_st64(m, sp32 + 0x08u, x22);
    t57_st64(m, sp32 + 0x10u, x19);
    t57_st32(m, sp32 + 0x18u, t57_ld32(m, x20_32 + 0x14u));
    t57_st64(m, sp32 + 0x20u, x21);
    t57_st64(m, sp32 + 0x28u, x20);
    c->x[0] = sp + 8ull;
    t57_call(c, 0x028cda30ull, 0x028d149cull);
    if ((c->x[0] & 1ull) != 0ull) {
        t57_st8(m, x19_32 + 9u, 1u);
        c->x[0] = 1ull;
        c->sp   = saved_sp;
        return;
    }

    uint32_t sh_idx = t57_ld32(m, x20_32 + 0x14u);
    uint64_t x24    = 0ull;
    if (sh_idx != 3u) {
        uint64_t res = t57_ld64(m, x19_32 + 0x240u);
        uint64_t slot = res + ((uint64_t)sh_idx << 3) + 0x350ull;
        if (t57_va_ok(slot, 8u)) {
            x24 = t57_ld64(m, (uint32_t)slot);
        }
    }

    if (x24 != 0ull && t57_va_ok(x24, 0x10u)) {
        c->x[0] = x22;
        c->x[1] = t57_ld64(m, (uint32_t)x24 + 8u);
        c->x[2] = 0x3full;
        t57_call_hle(c, hle_game_028fa680, 0x028fa680ull, 0x028d14d8ull);

        c->x[0] = x23;
        c->x[1] = x22;
        c->x[2] = x19;
        c->x[3] = x24;
        c->x[4] = x21;
        c->x[5] = x20;
        t57_call(c, 0x028d1530ull, 0x028d14f4ull);
        if ((c->x[0] & 1ull) != 0ull) {
            t57_st8(m, x19_32 + 9u, 1u);
            c->x[0] = 1ull;
            c->sp   = saved_sp;
            return;
        }
        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }

    uint64_t p4d0 = t57_ld64(m, x19_32 + 0x4d0u);
    if (t57_va_ok(p4d0, 8u)) {
        c->x[0] = t57_ld64(m, (uint32_t)p4d0) + 0x14ull;
        c->x[1] = x19;
        c->x[2] = 0x80ull;
        t57_call(c, 0x028de0c0ull, 0x028d1514ull);
    }
    c->x[0] = 0ull;
    c->sp   = saved_sp;
}

// ============================================================================
// 14. 0x01d6cdf0 (608i, COLD main_p3): SnowBall::calcRollMtx
//     AAPCS64 indirect result in c->x[8] (3x4 matrix).
//     Inlines 0x0102e570 + direct sinf/cosf/sqrtf + exact NEON fmla 3x4 mtxmul.
// ============================================================================
ACNH_ALWAYS_INLINE void t57_sincos_tbl(const uint8_t *m, uint32_t tbl_va,
                                       uint32_t ang, float k_scale,
                                       float *out_s, float *out_c) {
    uint32_t off  = (ang >> 20) & 0xff0u;
    float    frac = (float)(ang & 0xffffffu) * k_scale;
    float    sb   = t57_ldf32(m, tbl_va + off + 0u);
    float    sd   = t57_ldf32(m, tbl_va + off + 4u);
    float    cb   = t57_ldf32(m, tbl_va + off + 8u);
    float    cd   = t57_ldf32(m, tbl_va + off + 12u);
    *out_s = sb + (frac * sd);
    *out_c = cb + (frac * cd);
}

ACNH_ALWAYS_INLINE void t57_mtx34_mul_rows(const float a[3][4], const float b[3][4],
                                           float out[3][4]) {
    for (int r = 0; r < 3; r++) {
        for (int k = 0; k < 4; k++) {
            float acc = b[0][k] * a[r][0];
            acc = fmaf(b[1][k], a[r][1], acc);
            acc = fmaf(b[2][k], a[r][2], acc);
            out[r][k] = ((k == 3) ? a[r][3] : 0.0f) + acc;
        }
    }
}

ACNH_HOT void hle_game_01d6cdf0(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x19 = c->x[0];
    uint64_t x20 = c->x[8]; // AAPCS64 indirect return buffer (3x4 matrix)
    if (__builtin_expect(!t57_va_ok(x19, 0x328u) || !t57_va_ok(x20, 0x30u), 0)) return;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x70ull;
    uint32_t x19_32 = (uint32_t)x19;
    uint32_t x20_32 = (uint32_t)x20;

    uint32_t w9  = t57_ld32(m, x19_32 + 0x2bcu);
    uint32_t w13 = t57_ld32(m, x19_32 + 0x2c0u);
    uint32_t w12 = t57_ld32(m, x19_32 + 0x2c4u);
    uint32_t tbl = t57_ldp32(m, 0x042d1428u);
    if (__builtin_expect(!t57_va_ok((uint64_t)tbl, 0x1000u), 0)) {
        c->sp = saved_sp;
        return;
    }
    float k_scale = t57_ldf32(m, 0x039d5c7cu);

    if (w9 != 0u || w13 != 0u || w12 != 0u) {
        uint32_t w10 = t57_ld32(m, x19_32 + 0x2b0u);
        uint32_t w11 = t57_ld32(m, x19_32 + 0x2b4u);
        uint32_t w8  = t57_ld32(m, x19_32 + 0x2b8u);

        float s24 = t57_ldf32(m, tbl + 0u) + (t57_ldf32(m, tbl + 4u) * 0.0f);
        float s22 = t57_ldf32(m, tbl + 8u) + (t57_ldf32(m, tbl + 12u) * 0.0f);

        float s16, s6, s17, s26, s18, s7, s21, s5, s23, s19, s25, s4;
        t57_sincos_tbl(m, tbl, w11, k_scale, &s16, &s6);
        t57_sincos_tbl(m, tbl, w12, k_scale, &s17, &s26);
        t57_sincos_tbl(m, tbl, w9,  k_scale, &s18, &s7);
        t57_sincos_tbl(m, tbl, w10, k_scale, &s21, &s5);
        t57_sincos_tbl(m, tbl, w13, k_scale, &s23, &s19);
        t57_sincos_tbl(m, tbl, w8,  k_scale, &s25, &s4);

        float m1[3][4], m2[3][4], m3[3][4], p[3][4], q[3][4];
        // M1 (v28, v10, v3)
        float t31   = s22 * s19;
        float t8    = s22 * s23;
        float t19m  = s24 * s19;
        float t23m  = s24 * s23;
        m1[0][0] = (s24 * t23m) + t31;
        m1[0][1] = (s24 * t8) - t19m;
        m1[0][2] = t8;
        m1[0][3] = 0.0f;
        m1[1][0] = s24 * s22;
        m1[1][1] = s22 * s22;
        m1[1][2] = -s24;
        m1[1][3] = 0.0f;
        m1[2][0] = (s24 * t19m) - t8;
        m1[2][1] = t23m + (s24 * t31);
        m1[2][2] = t31;
        m1[2][3] = 0.0f;

        // M2 (v26, v2, v11)
        float t9m  = s22 * s17;
        float t30m = s24 * s17;
        float t11m = s24 * s26;
        float t29m = s22 * s26;
        m2[0][0] = (s18 * t30m) + t29m;
        m2[0][1] = (s18 * t11m) - t9m;
        m2[0][2] = s7 * s24;
        m2[0][3] = 0.0f;
        m2[1][0] = s7 * s17;
        m2[1][1] = s7 * s26;
        m2[1][2] = -s18;
        m2[1][3] = 0.0f;
        m2[2][0] = (s18 * t9m) - t11m;
        m2[2][1] = t30m + (s18 * t29m);
        m2[2][2] = s7 * s22;
        m2[2][3] = 0.0f;

        // P = M2 * M1
        t57_mtx34_mul_rows(m2, m1, p);

        // M3 (v17, v1, v22)
        float t27m = s16 * s25;
        float t20m = s6  * s4;
        float t4m  = s16 * s4;
        float t22m = s6  * s25;
        m3[0][0] = (s21 * t27m) + t20m;
        m3[0][1] = (s21 * t4m) - t22m;
        m3[0][2] = s5 * s16;
        m3[0][3] = 0.0f;
        m3[1][0] = s5 * s25;
        m3[1][1] = s5 * s4;
        m3[1][2] = -s21;
        m3[1][3] = 0.0f;
        m3[2][0] = (s21 * t22m) - t4m;
        m3[2][1] = t27m + (s21 * t20m);
        m3[2][2] = s5 * s6;
        m3[2][3] = 0.0f;

        // Q = P * M3
        t57_mtx34_mul_rows(p, m3, q);
        t57_st4f(m, x20_32 + 0x00u, q[0]);
        t57_st4f(m, x20_32 + 0x10u, q[1]);
        t57_st4f(m, x20_32 + 0x20u, q[2]);
    } else {
        // 0x01d6d64c fast Euler path
        uint32_t w10 = t57_ld32(m, x19_32 + 0x2b0u);
        uint32_t w8  = t57_ld32(m, x19_32 + 0x2b4u);
        uint32_t w9b = t57_ld32(m, x19_32 + 0x2b8u);

        float s0, s17, s4, s1, s5, s2;
        t57_sincos_tbl(m, tbl, w10, k_scale, &s0, &s17);
        t57_sincos_tbl(m, tbl, w8,  k_scale, &s4, &s1);
        t57_sincos_tbl(m, tbl, w9b, k_scale, &s5, &s2);

        float p3  = s1 * s2;
        float p6  = s1 * s5;
        float p7  = s4 * s2;
        float p16 = s4 * s5;

        t57_st32(m,  x20_32 + 0x0cu, 0u);
        t57_st32(m,  x20_32 + 0x1cu, 0u);
        t57_st32(m,  x20_32 + 0x2cu, 0u);
        t57_stf32(m, x20_32 + 0x18u, -s0);
        t57_stf32(m, x20_32 + 0x10u, s17 * s5);
        t57_stf32(m, x20_32 + 0x14u, s17 * s2);
        t57_stf32(m, x20_32 + 0x28u, s17 * s1);
        t57_stf32(m, x20_32 + 0x08u, s17 * s4);
        t57_stf32(m, x20_32 + 0x00u, (s0 * p16) + p3);
        t57_stf32(m, x20_32 + 0x20u, (s0 * p6)  - p7);
        t57_stf32(m, x20_32 + 0x04u, (s0 * p7)  - p6);
        t57_stf32(m, x20_32 + 0x24u, p16 + (s0 * p3));
    }

    // 0x01d6d198: position + radius scale + rolling quaternion
    uint32_t px_u = t57_ld32(m, x19_32 + 0x278u);
    uint32_t py_u = t57_ld32(m, x19_32 + 0x27cu);
    uint32_t pz_u = t57_ld32(m, x19_32 + 0x280u);
    t57_st32(m, x20_32 + 0x0cu, px_u);
    t57_st32(m, x20_32 + 0x1cu, py_u);
    t57_st32(m, x20_32 + 0x2cu, pz_u);

    float scx = t57_ldf32(m, x19_32 + 0x2a0u);
    float scy = t57_ldf32(m, x19_32 + 0x2a4u);
    float s10 = t57_ldf32(m, x19_32 + 0x324u);
    if (scx == scy && scx == t57_ldf32(m, x19_32 + 0x2a8u)) {
#ifndef GAME_HOT_HLE_STANDALONE
        float rx = t57_ldf32(m, x19_32 + 0x2a0u);
#else
        c->x[0] = x19;
        t57_call(c, 0x0102e570ull, 0x01d6d1dcull);
        float rx = t57_v_getf32(&c->v[0]);
#endif
        s10  = rx * 5.0f;
        px_u = t57_ld32(m, x19_32 + 0x278u);
        py_u = t57_ld32(m, x19_32 + 0x27cu);
        pz_u = t57_ld32(m, x19_32 + 0x280u);
    }

    float px = t57_u32_to_f32(px_u);
    float py = t57_u32_to_f32(py_u);
    float pz = t57_u32_to_f32(pz_u);
    t57_st32(m, x19_32 + 0x2e4u, px_u);
    t57_st32(m, x19_32 + 0x2e8u, py_u);
    t57_st32(m, x19_32 + 0x2ecu, pz_u);
    if (t57_ld8(m, x19_32 + 0x320u) != 0u) {
        py   = (s10 + py) - t57_ldf32(m, x19_32 + 0x31cu);
        py_u = t57_f32_to_u32(py);
        t57_stf32(m, x19_32 + 0x2e8u, py);
    }
    t57_st32(m, x20_32 + 0x0cu, px_u);
    t57_st32(m, x20_32 + 0x1cu, py_u);
    t57_st32(m, x20_32 + 0x2cu, pz_u);

    float dx = px - t57_ldf32(m, x19_32 + 0x2f0u);
    float dy = py - t57_ldf32(m, x19_32 + 0x2f4u);
    float dz = pz - t57_ldf32(m, x19_32 + 0x2f8u);

    // Up / ground normal vector
    uint32_t nux = 0u, nuy = 0u, nuz = 0u;
    uint64_t p48 = t57_ld64(m, x19_32 + 0x48u);
    uint64_t p_gnd = (t57_va_ok(p48, 0xa8u)) ? t57_ld64(m, (uint32_t)p48 + 0xa0u) : 0ull;
    if (p_gnd != 0ull && t57_va_ok(p_gnd, 0x4fecull)) {
        uint32_t g32 = (uint32_t)p_gnd;
        nux = t57_ld32(m, g32 + 0x4fe0u);
        nuy = t57_ld32(m, g32 + 0x4fe4u);
        nuz = t57_ld32(m, g32 + 0x4fe8u);
        float gx = t57_u32_to_f32(nux);
        float gy = t57_u32_to_f32(nuy);
        float gz = t57_u32_to_f32(nuz);
        float gsq = ((gx * gx) + (gy * gy)) + (gz * gz);
        float glen = t57_fsqrt_checked(c, gsq, 0x01d6d2c0ull);
        if (glen > 0.0f) {
            float inv = 1.0f / glen;
            nux = t57_f32_to_u32(inv * gx);
            nuy = t57_f32_to_u32(inv * gy);
            nuz = t57_f32_to_u32(inv * gz);
        }
    } else {
        uint32_t uy = t57_ldp32(m, 0x042e5f18u);
        if (t57_va_ok((uint64_t)uy, 12u)) {
            nux = t57_ld32(m, uy + 0u);
            nuy = t57_ld32(m, uy + 4u);
            nuz = t57_ld32(m, uy + 8u);
        }
    }

    float dsq  = ((dx * dx) + (dy * dy)) + (dz * dz);
    float dlen = t57_fsqrt_checked(c, dsq, 0x01d6d3b0ull);
    float qw, qx, qy, qz;
    if (dlen > 0.0f) {
        float ux = t57_u32_to_f32(nux);
        float uy = t57_u32_to_f32(nuy);
        float uz = t57_u32_to_f32(nuz);
        float ax = (dz * uy) - (dy * uz);
        float ay = (dx * uz) - (dz * ux);
        float az = (dy * ux) - (dx * uy);
        // Exact order: (az*az) + ((ax*ax) + (ay*ay))
        float asq  = (az * az) + ((ax * ax) + (ay * ay));
        float alen = t57_fsqrt_checked(c, asq, 0x01d6d63cull);
        float ang  = dlen / s10;
        if (alen > 0.0f) {
            float inv = 1.0f / alen;
            ax = ax * inv;
            ay = ay * inv;
            az = az * inv;
        }
        float half = ang * 0.5f;
        qw = t57_cosf(c, half, 0x01d6d390ull);
        float sn = t57_sinf(c, half, 0x01d6d39cull);
        qx = ax * sn;
        qy = ay * sn;
        qz = az * sn;
    } else {
        qw = 1.0f;
        qx = 0.0f;
        qy = 0.0f;
        qz = 0.0f;
    }

    t57_stf32(m, x19_32 + 0x318u, qw);
    t57_stf32(m, x19_32 + 0x30cu, qx);
    t57_stf32(m, x19_32 + 0x310u, qy);
    t57_stf32(m, x19_32 + 0x314u, qz);

    if (t57_ld8(m, x19_32 + 0x321u) != 0u) {
        float ow = t57_ldf32(m, x19_32 + 0x308u);
        float ox = t57_ldf32(m, x19_32 + 0x2fcu);
        float oy = t57_ldf32(m, x19_32 + 0x300u);
        float oz = t57_ldf32(m, x19_32 + 0x304u);

        float nw = (((qw * ow) - (qx * ox)) - (qy * oy)) - (qz * oz);
        float nx = (((ow * qx) + (qw * ox)) + (qy * oz)) - (oy * qz);
        float ny = (ox * qz) + ((ow * qy) + ((qw * oy) - (qx * oz)));
        float nz = (ow * qz) + (((qx * oy) + (qw * oz)) - (ox * qy));

        t57_stf32(m, x19_32 + 0x300u, ny);
        t57_stf32(m, x19_32 + 0x304u, nz);
        t57_stf32(m, x19_32 + 0x2fcu, nx);
        t57_stf32(m, x19_32 + 0x308u, nw);

        float qsq  = (((nw * nw) + (nx * nx)) + (ny * ny)) + (nz * nz);
        float qlen = t57_fsqrt_checked(c, qsq, 0x01d6d628ull);
        if (qlen > 0.0f) {
            float inv = 1.0f / qlen;
            t57_stf32(m, x19_32 + 0x308u, inv * t57_ldf32(m, x19_32 + 0x308u));
            t57_stf32(m, x19_32 + 0x2fcu, inv * t57_ldf32(m, x19_32 + 0x2fcu));
            t57_stf32(m, x19_32 + 0x300u, inv * t57_ldf32(m, x19_32 + 0x300u));
            t57_stf32(m, x19_32 + 0x304u, inv * t57_ldf32(m, x19_32 + 0x304u));
        }
    }

    // Quaternion -> 3x3 rotation matrix, then [x20] = [x20] * Q_rot
    float qy_f = t57_ldf32(m, x19_32 + 0x300u);
    float qz_f = t57_ldf32(m, x19_32 + 0x304u);
    float qx_f = t57_ldf32(m, x19_32 + 0x2fcu);
    float qw_f = t57_ldf32(m, x19_32 + 0x308u);

    float zz2 = qz_f + qz_f;
    float yy2 = qy_f + qy_f;
    float xx2 = qx_f + qx_f;
    float ww2 = qw_f + qw_f;

    float xy = qy_f * xx2;
    float yy = qy_f * yy2;
    float zz = qz_f * zz2;
    float yz = yy2  * qz_f;
    float zw = qz_f * ww2;
    float xz = qz_f * xx2;
    float yw = qy_f * ww2;
    float xx = qx_f * xx2;
    float xw = qx_f * ww2;

    float qm[3][4];
    qm[0][0] = (1.0f - yy) - zz;
    qm[0][1] = xy - zw;
    qm[0][2] = xz + yw;
    qm[0][3] = 0.0f;
    qm[1][0] = xy + zw;
    qm[1][1] = (1.0f - xx) - zz;
    qm[1][2] = yz - xw;
    qm[1][3] = 0.0f;
    qm[2][0] = xz - yw;
    qm[2][1] = yz + xw;
    qm[2][2] = (1.0f - xx) - yy;
    qm[2][3] = 0.0f;

    float cur[3][4], res[3][4];
    t57_ld4f(m, x20_32 + 0x00u, cur[0]);
    t57_ld4f(m, x20_32 + 0x10u, cur[1]);
    t57_ld4f(m, x20_32 + 0x20u, cur[2]);
    t57_mtx34_mul_rows(cur, qm, res);
    t57_st4f(m, x20_32 + 0x00u, res[0]);
    t57_st4f(m, x20_32 + 0x10u, res[1]);
    t57_st4f(m, x20_32 + 0x20u, res[2]);

    t57_st64(m,  x19_32 + 0x2f0u, t57_ld64(m, x19_32 + 0x2e4u));
    t57_st32(m,  x19_32 + 0x2f8u, t57_ld32(m, x19_32 + 0x2ecu));
    t57_stf32(m, x19_32 + 0x324u, s10);
    c->sp = saved_sp;
}

// ============================================================================
// 15. 0x01d6dd70 (252i, COLD main_p3): SnowBall::canPlaceAt
//     Direct calls 15 existing C HLEs + elides 1-insn noop 0x0152b3e0.
// ============================================================================
ACNH_HOT void hle_game_01d6dd70(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t w0_in = (uint32_t)c->x[0];
    uint32_t w1_in = (uint32_t)c->x[1];
    V128     v8    = c->v[0];

    uint64_t saved_sp = c->sp;
    uint64_t sp = saved_sp - 0x150ull;
    uint64_t fp = sp + 0x140ull;
    c->sp = sp;
    uint32_t sp32 = (uint32_t)sp;
    uint32_t fp32 = (uint32_t)fp;
    if (__builtin_expect(!t57_va_ok(sp, 0x150u), 0)) {
        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }

    c->x[0] = fp - 0x40ull;
    c->x[1] = (uint64_t)w0_in;
    c->x[2] = (uint64_t)w1_in;
    t57_call_hle(c, hle_game_0152b340, 0x0152b340ull, 0x01d6dd9cull);

    c->x[0] = fp - 0x40ull;
    c->x[1] = fp - 0x50ull;
    t57_call(c, 0x0152b5a0ull, 0x01d6dda8ull);

    uint32_t gnd_slot = t57_ldp32(m, 0x042d0de8u);
    uint64_t x19 = (t57_va_ok((uint64_t)gnd_slot, 8u) ? t57_ld64(m, gnd_slot) : 0ull) + 0x28ull;
    t57_st32(m, fp32 - 0x28u, 0u);

    c->x[0] = fp - 0x68ull;
    t57_call_hle(c, hle_game_01a13760, 0x01a13760ull, 0x01d6ddc4ull);

    uint64_t vt_q = t57_ld64(m, 0x042d6df8u) + 0x10ull;
    t57_st64(m, fp32 - 0x68u, vt_q);

    c->x[0] = fp - 0x70ull;
    c->x[1] = 0xfffeull;
    t57_call(c, 0x01f588a0ull, 0x01d6dde0ull);

    c->v[0] = v8;
    c->x[0] = fp - 0x98ull;
    c->x[1] = fp - 0x50ull;
    t57_call(c, 0x0152bef0ull, 0x01d6ddf4ull);

    uint64_t box_lo = (fp - 0x98ull) + 8ull;
    uint64_t box_hi = (fp - 0x98ull) + 0x18ull;

    c->x[0] = sp;
    c->x[1] = box_lo;
    c->x[2] = box_hi;
    c->x[3] = box_lo;
    t57_call_hle(c, hle_game_0152c950, 0x0152c950ull, 0x01d6de10ull);

    c->x[0] = sp + 0x50ull;
    c->x[1] = box_lo;
    c->x[2] = box_hi;
    c->x[3] = box_hi;
    t57_call_hle(c, hle_game_0152c950, 0x0152c950ull, 0x01d6de24ull);

    c->x[0] = sp + 0x50ull;
    t57_call_hle(c, hle_game_0152c970, 0x0152c970ull, 0x01d6de2cull);
    uint64_t it0 = c->x[0];
    if (t57_va_ok(it0, 0x10u)) {
        t57_st64(m, sp32 + 0x88u, t57_ld64(m, (uint32_t)it0 + 0u));
        t57_st64(m, sp32 + 0x90u, t57_ld64(m, (uint32_t)it0 + 8u));
    }
    c->x[0] = sp + 0x98ull;
    c->x[1] = it0 + 0x10ull;
    t57_call_hle(c, hle_game_0152b3a0, 0x0152b3a0ull, 0x01d6de48ull);

    c->x[0] = sp + 0x50ull;
    t57_call_hle(c, hle_game_0152c960, 0x0152c960ull, 0x01d6de50ull);

    c->x[0] = sp;
    c->x[1] = sp + 0x88ull;
    t57_call_hle(c, hle_game_0152c9b0, 0x0152c9b0ull, 0x01d6de5cull);

    uint32_t res = 0u;
    bool rejected = false;
    while ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = sp;
        t57_call_hle(c, hle_game_0152c9e0, 0x0152c9e0ull, 0x01d6de84ull);
        uint64_t cur = c->x[0];

        c->x[0] = cur;
        t57_call(c, 0x01186da0ull, 0x01d6de8cull);
        if ((c->x[0] & 1ull) == 0ull) {
            rejected = true;
            break;
        }

        c->x[0] = fp - 0x68ull;
        c->x[1] = 0ull;
        c->x[2] = cur;
        c->x[3] = 0ull;
        t57_call_hle(c, hle_game_01a14d00, 0x01a14d00ull, 0x01d6dea4ull);

        c->x[1] = c->x[0];
        c->x[0] = fp - 0x70ull;
        t57_call_hle(c, hle_game_01f589e0, 0x01f589e0ull, 0x01d6deb0ull);

        c->x[0] = fp - 0x70ull;
        t57_call(c, 0x01f59aa0ull, 0x01d6deb8ull);
        uint32_t item_k = (uint32_t)c->x[0];
        t57_st32(m, sp32 + 0x50u, item_k);
        if (item_k != 0u) {
            rejected = true;
            break;
        }

        c->x[0] = sp + 0x78ull;
        c->x[1] = cur;
        t57_call_hle(c, hle_game_0152b3a0, 0x0152b3a0ull, 0x01d6ded0ull);

        c->x[0] = sp + 0x78ull;
        t57_call(c, 0x017ad180ull, 0x01d6ded8ull);
        uint32_t w21 = (uint32_t)c->x[0];

#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = sp + 0x78ull;
        t57_call(c, 0x0152b3e0ull, 0x01d6dee4ull);
#endif
        if ((w21 & 1u) != 0u) {
            rejected = true;
            break;
        }

        c->x[0] = cur;
        c->x[1] = sp + 0x50ull;
        t57_call(c, 0x0152b5a0ull, 0x01d6def4ull);

        c->x[0] = x19;
        c->x[1] = sp + 0x50ull;
        c->x[2] = fp - 0x28ull;
        t57_call_hle(c, hle_game_011577a0, 0x011577a0ull, 0x01d6df04ull);

        uint32_t attr = t57_ld32(m, fp32 - 0x28u);
        bool attr_ok = (attr == 0u || attr == 2u || attr == 3u || attr == 0x1au ||
                        (attr >= 0x1fu && attr <= 0x24u));
        if (!attr_ok) {
            rejected = true;
            break;
        }

        c->x[0] = sp;
        t57_call_hle(c, hle_game_0152c970, 0x0152c970ull, 0x01d6de6cull);

        c->x[0] = sp;
        c->x[1] = sp + 0x88ull;
        t57_call_hle(c, hle_game_0152c9b0, 0x0152c9b0ull, 0x01d6de78ull);
    }

    c->x[0] = sp + 0x88ull;
    t57_call_hle(c, hle_game_0152c960, 0x0152c960ull, rejected ? 0x01d6df80ull : 0x01d6df98ull);
    c->x[0] = sp;
    t57_call_hle(c, hle_game_0152c960, 0x0152c960ull, rejected ? 0x01d6df88ull : 0x01d6dfa0ull);

    if (rejected) {
        res = 1u;
        goto cleanup_outer;
    }

    c->x[0] = x19;
    c->x[1] = fp - 0x50ull;
    c->x[2] = fp - 0x28ull;
    t57_call_hle(c, hle_game_011577a0, 0x011577a0ull, 0x01d6dfb0ull);
    float h_base = t57_v_getf32(&c->v[0]);
    t57_stf32(m, fp32 - 0x4cu, h_base);
    if (h_base > 30.0f) {
        res = 1u;
        goto cleanup_outer;
    }

    // Second pass: 8x8 surrounding check
    c->x[0] = sp + 0x50ull;
    c->x[1] = fp - 0x50ull;
    c->x[2] = 8ull;
    c->x[3] = 8ull;
    t57_call(c, 0x0152bd40ull, 0x01d6dfe0ull);

    uint64_t b2_lo = sp + 0x58ull;
    uint64_t b2_hi = sp + 0x68ull;

    c->x[0] = sp + 0x88ull;
    c->x[1] = b2_lo;
    c->x[2] = b2_hi;
    c->x[3] = b2_lo;
    t57_call_hle(c, hle_game_0152c950, 0x0152c950ull, 0x01d6dffcull);

    c->x[0] = sp;
    c->x[1] = b2_lo;
    c->x[2] = b2_hi;
    c->x[3] = b2_hi;
    t57_call_hle(c, hle_game_0152c950, 0x0152c950ull, 0x01d6e010ull);

    c->x[0] = sp;
    t57_call_hle(c, hle_game_0152c970, 0x0152c970ull, 0x01d6e018ull);
    uint64_t it2 = c->x[0];
    if (t57_va_ok(it2, 0x10u)) {
        t57_st64(m, sp32 + 0x30u, t57_ld64(m, (uint32_t)it2 + 0u));
        t57_st64(m, sp32 + 0x38u, t57_ld64(m, (uint32_t)it2 + 8u));
    }
    c->x[0] = sp + 0x40ull;
    c->x[1] = it2 + 0x10ull;
    t57_call_hle(c, hle_game_0152b3a0, 0x0152b3a0ull, 0x01d6e034ull);

    c->x[0] = sp;
    t57_call_hle(c, hle_game_0152c960, 0x0152c960ull, 0x01d6e03cull);

    c->x[0] = sp + 0x88ull;
    c->x[1] = sp + 0x30ull;
    t57_call_hle(c, hle_game_0152c9b0, 0x0152c9b0ull, 0x01d6e048ull);

    bool rej2 = false;
    while ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = sp + 0x88ull;
        t57_call_hle(c, hle_game_0152c9e0, 0x0152c9e0ull, 0x01d6e070ull);
        uint64_t cur2 = c->x[0];

        c->x[0] = fp - 0x68ull;
        c->x[1] = 0ull;
        c->x[2] = cur2;
        c->x[3] = 0ull;
        t57_call_hle(c, hle_game_01a14d00, 0x01a14d00ull, 0x01d6e084ull);

        c->x[1] = c->x[0];
        c->x[0] = sp + 0x28ull;
        t57_call_hle(c, hle_game_01f589b0, 0x01f589b0ull, 0x01d6e090ull);

        c->x[0] = sp + 0x28ull;
        t57_call_hle(c, hle_game_01f58f20, 0x01f58f20ull, 0x01d6e098ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = sp;
            c->x[1] = sp + 0x28ull;
            t57_call(c, 0x014d4a90ull, 0x01d6e0a8ull);

            c->x[0] = sp;
            c->x[1] = 1ull;
            t57_call(c, 0x014d5430ull, 0x01d6e0b4ull);
            if ((c->x[0] & 1ull) != 0ull) { rej2 = true; break; }

            c->x[0] = sp;
            t57_call(c, 0x014d5e10ull, 0x01d6e0c0ull);
            if ((c->x[0] & 1ull) != 0ull) { rej2 = true; break; }

            c->x[0] = sp;
            t57_call(c, 0x014d7160ull, 0x01d6e0ccull);
            if ((c->x[0] & 1ull) != 0ull) { rej2 = true; break; }
        }

        c->x[0] = sp + 0x88ull;
        t57_call_hle(c, hle_game_0152c970, 0x0152c970ull, 0x01d6e058ull);

        c->x[0] = sp + 0x88ull;
        c->x[1] = sp + 0x30ull;
        t57_call_hle(c, hle_game_0152c9b0, 0x0152c9b0ull, 0x01d6e064ull);
    }

    c->x[0] = sp + 0x30ull;
    t57_call_hle(c, hle_game_0152c960, 0x0152c960ull, rej2 ? 0x01d6e0d8ull : 0x01d6e0f0ull);
    c->x[0] = sp + 0x88ull;
    t57_call_hle(c, hle_game_0152c960, 0x0152c960ull, rej2 ? 0x01d6e0e0ull : 0x01d6e0f8ull);

    if (rej2) {
        res = 1u;
    } else {
        c->x[0] = sp;
        c->x[1] = fp - 0x50ull;
        c->x[2] = 6ull;
        c->x[3] = 6ull;
        t57_call(c, 0x0152bd40ull, 0x01d6e10cull);

        c->x[0] = sp;
        c->x[1] = 0ull;
        t57_call(c, 0x01186e30ull, 0x01d6e118ull);
        res = ((uint32_t)c->x[0] ^ 1u) & 1u;

        c->x[0] = sp;
        t57_call_hle(c, hle_game_0152c0e0, 0x0152c0e0ull, 0x01d6e124ull);
    }

    c->x[0] = sp + 0x50ull;
    t57_call_hle(c, hle_game_0152c0e0, 0x0152c0e0ull, 0x01d6e12cull);

cleanup_outer:
    c->x[0] = fp - 0x98ull;
    t57_call_hle(c, hle_game_0152c0e0, 0x0152c0e0ull, 0x01d6e134ull);

    c->x[0] = fp - 0x68ull;
    t57_call_hle(c, hle_game_01a13820, 0x01a13820ull, 0x01d6e13cull);

#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = fp - 0x40ull;
    t57_call(c, 0x0152b3e0ull, 0x01d6e144ull);
#endif

    c->x[0] = (uint64_t)(res & 1u);
    c->sp   = saved_sp;
}

// ============================================================================
// 16. 0x01049bc0 (8i, 3.02% WK): ActorMultiCalc::runWrapper
//     Direct calls hle_game_01049f90, returns 1.
// ============================================================================
ACNH_HOT void hle_game_01049bc0(Cpu *c) {
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x10ull;
    t57_call_hle(c, hle_game_01049f90, 0x01049f90ull, 0x01049bccull);
    c->x[0] = 1ull;
    c->sp   = saved_sp;
}

// ============================================================================
// 17. 0x01165030 (76i, 3.60% WK): FieldGround::getMaxHeightInBox
//     Direct calls 9 existing C HLEs + elides 1-insn noop 0x0152b3e0.
// ============================================================================
ACNH_HOT void hle_game_01165030(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x19 = c->x[0];
    uint64_t x20 = c->x[1];
    uint64_t saved_sp = c->sp;
    uint64_t sp = saved_sp - 0xc0ull;
    uint64_t fp = sp + 0xb0ull;
    c->sp = sp;
    uint32_t sp32 = (uint32_t)sp;
    if (__builtin_expect(!t57_va_ok(sp, 0xc0u) || !t57_va_ok(x19, 0x68u), 0)) {
        t57_v_setf32_zero_hi(c, 0u, -500.0f);
        c->sp = saved_sp;
        return;
    }

    uint64_t box_va = sp + 0x48ull;
    c->x[0] = box_va;
    t57_call_hle(c, hle_game_0152ba70, 0x0152ba70ull, 0x0116505cull);

    c->x[0] = x20;
    c->x[1] = box_va;
    t57_call_hle(c, hle_game_015685d0, 0x015685d0ull, 0x01165068ull);

    uint64_t b_lo = box_va + 8ull;
    uint64_t b_hi = box_va + 0x18ull;

    c->x[0] = sp + 0x28ull;
    c->x[1] = b_lo;
    c->x[2] = b_hi;
    c->x[3] = b_lo;
    t57_call_hle(c, hle_game_0152c950, 0x0152c950ull, 0x01165084ull);

    c->x[0] = fp - 0x40ull;
    c->x[1] = b_lo;
    c->x[2] = b_hi;
    c->x[3] = b_hi;
    t57_call_hle(c, hle_game_0152c950, 0x0152c950ull, 0x01165098ull);

    c->x[0] = fp - 0x40ull;
    t57_call_hle(c, hle_game_0152c970, 0x0152c970ull, 0x011650a0ull);
    uint64_t it = c->x[0];
    if (t57_va_ok(it, 0x10u)) {
        t57_st64(m, sp32 + 0x08u, t57_ld64(m, (uint32_t)it + 0u));
        t57_st64(m, sp32 + 0x10u, t57_ld64(m, (uint32_t)it + 8u));
    }

    c->x[0] = sp + 0x18ull;
    c->x[1] = it + 0x10ull;
    t57_call_hle(c, hle_game_0152b3a0, 0x0152b3a0ull, 0x011650bcull);

    c->x[0] = fp - 0x40ull;
    t57_call_hle(c, hle_game_0152c960, 0x0152c960ull, 0x011650c4ull);

    c->x[0] = sp + 0x28ull;
    c->x[1] = sp + 0x08ull;
    t57_call_hle(c, hle_game_0152c9b0, 0x0152c9b0ull, 0x011650d0ull);

    float s8 = t57_ldf32(m, 0x039d5cd4u); // -500.0f
    uint32_t x19_32 = (uint32_t)x19;
    while ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = sp + 0x28ull;
        t57_call_hle(c, hle_game_0152c9e0, 0x0152c9e0ull, 0x011650e4ull);

        c->x[1] = c->x[0];
        c->x[0] = fp - 0x40ull;
        t57_call_hle(c, hle_game_0152b3a0, 0x0152b3a0ull, 0x011650f0ull);

        c->x[0] = t57_ld64(m, x19_32 + 0x60u);
        c->x[1] = fp - 0x40ull;
        t57_call(c, 0x01173470ull, 0x011650fcull);
        float h = t57_v_getf32(&c->v[0]);
        if (s8 < h) s8 = h;

#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = fp - 0x40ull;
        t57_call(c, 0x0152b3e0ull, 0x0116510cull);
#endif

        c->x[0] = sp + 0x28ull;
        t57_call_hle(c, hle_game_0152c970, 0x0152c970ull, 0x01165114ull);

        c->x[0] = sp + 0x28ull;
        c->x[1] = sp + 0x08ull;
        t57_call_hle(c, hle_game_0152c9b0, 0x0152c9b0ull, 0x01165120ull);
    }

    c->x[0] = sp + 0x08ull;
    t57_call_hle(c, hle_game_0152c960, 0x0152c960ull, 0x0116512cull);

    c->x[0] = sp + 0x28ull;
    t57_call_hle(c, hle_game_0152c960, 0x0152c960ull, 0x01165134ull);

    c->x[0] = box_va;
    t57_call_hle(c, hle_game_0152c0e0, 0x0152c0e0ull, 0x0116513cull);

    t57_v_setf32_zero_hi(c, 0u, s8);
    c->sp = saved_sp;
}

// ============================================================================
// 18. 0x029c7700 (124i, 1.77% WK): agl::MemoryPool::freeBlock
//     Direct calls hle_game_029a25a0/029a25c0 + inlines 0x029c3f70/0x029c3b60.
// ============================================================================
ACNH_HOT void hle_game_029c7700(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x20 = c->x[0];
    uint64_t x22 = c->x[1];
    if (__builtin_expect(!t57_va_ok(x20, 0x40u) || !t57_va_ok(x22, 0x38u), 0)) return;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;
    uint32_t x20_32 = (uint32_t)x20;
    uint32_t x22_32 = (uint32_t)x22;

    uint64_t p8 = t57_ld64(m, x20_32 + 8u);
    if (__builtin_expect(!t57_va_ok(p8, 0xd4u), 0)) {
        c->sp = saved_sp;
        return;
    }

    uint64_t x19 = 0ull;
    if ((t57_ld32(m, (uint32_t)p8 + 0xd0u) & 1u) != 0u) {
        x19 = x20 + 0x38ull;
        c->x[0] = x19;
        t57_call_hle(c, hle_game_029a25a0, 0x029a25a0ull, 0x029c7768ull);
    }

    uint64_t x21 = t57_ld64(m, x22_32 + 0x20u);
    if (__builtin_expect(!t57_va_ok(x21, 0x131u), 0)) {
        goto done_unlock;
    }
    uint32_t x21_32 = (uint32_t)x21;

    // Unlink x22 from x21's intrusive singly-linked list (head = [x21+0x18], next = [node+0x30])
    uint64_t cur = t57_ld64(m, x21_32 + 0x18u);
    if (cur != 0ull) {
        if (cur == x22) {
            t57_st64(m, x21_32 + 0x18u, t57_ld64(m, x22_32 + 0x30u));
        } else {
            uint64_t prev = cur;
            while (t57_va_ok(prev, 0x38u)) {
                cur = t57_ld64(m, (uint32_t)prev + 0x30u);
                if (cur == 0ull) break;
                if (cur == x22) {
                    t57_st64(m, (uint32_t)prev + 0x30u, t57_ld64(m, x22_32 + 0x30u));
                    break;
                }
                prev = cur;
            }
        }
    }

    uint64_t blk_off;
#ifndef GAME_HOT_HLE_STANDALONE
    blk_off = t57_inline_029c3f70(m, x22_32);
#else
    c->x[0] = x22;
    t57_call(c, 0x029c3f70ull, 0x029c7788ull);
    blk_off = c->x[0];
#endif

    uint64_t heap_obj = t57_ld64(m, x21_32 + 8u);
    if (__builtin_expect(!t57_va_ok(heap_obj, 8u), 0)) goto done_unlock;
    uint64_t hvt = t57_ld64(m, (uint32_t)heap_obj);
    if (__builtin_expect(!t57_va_ok(hvt, 0x98u), 0)) goto done_unlock;

    c->x[0] = heap_obj;
    c->x[1] = blk_off + 0x100000ull;
    t57_call(c, t57_ld64(m, (uint32_t)hvt + 0x38u), 0x029c779cull);

    heap_obj = t57_ld64(m, x21_32 + 8u);
    if (__builtin_expect(!t57_va_ok(heap_obj, 8u), 0)) goto done_unlock;
    hvt = t57_ld64(m, (uint32_t)heap_obj);
    if (__builtin_expect(!t57_va_ok(hvt, 0x98u), 0)) goto done_unlock;

    c->x[0] = heap_obj;
    t57_call(c, t57_ld64(m, (uint32_t)hvt + 0x90u), 0x029c77acull);
    if ((c->x[0] & 1ull) != 0ull && (t57_ld8(m, x21_32 + 0x130u) & 1u) == 0u) {
        // Pool is now empty & non-persistent: unlink x21 from [x20+0x28..0x30] and destroy
        uint64_t head = t57_ld64(m, x20_32 + 0x28u);
        uint64_t prev = 0ull;
        bool found = false;
        if (head != 0ull) {
            if (head == x21) {
                found = true;
            } else {
                uint64_t node = head;
                while (t57_va_ok(node, 0x28u)) {
                    prev = node;
                    node = t57_ld64(m, (uint32_t)node + 0x20u);
                    if (node == 0ull) break;
                    if (node == x21) {
                        found = true;
                        break;
                    }
                }
            }
        }

        if (found) {
            uint64_t next = t57_ld64(m, x21_32 + 0x20u);
            if (prev == 0ull) {
                t57_st64(m, x20_32 + 0x28u, next);
            } else {
                t57_st64(m, (uint32_t)prev + 0x20u, next);
            }
            if (x21 == t57_ld64(m, x20_32 + 0x30u)) {
                t57_st64(m, x20_32 + 0x30u, (prev != 0ull) ? prev : t57_ld64(m, x20_32 + 0x28u));
            }
        } else {
            // Exact ARM64 sets x21 = 0; guard against null deref
            goto done_unlock;
        }

        uint64_t n = t57_ld64(m, x21_32 + 0x18u);
        while (n != 0ull && t57_va_ok(n, 0x38u)) {
            uint64_t nxt = t57_ld64(m, (uint32_t)n + 0x30u);
#ifndef GAME_HOT_HLE_STANDALONE
            t57_inline_029c3b60(m, (uint32_t)n);
#else
            c->x[0] = n;
            t57_call(c, 0x029c3b60ull, 0x029c783cull);
#endif
            n = nxt;
        }
        t57_st64(m, x21_32 + 0x18u, 0ull);

        if ((t57_ld32(m, x21_32 + 0x128u) & 0x80000000u) != 0u) {
            uint32_t fn_slot = t57_ldp32(m, 0x04317cb0u);
            if (t57_va_ok((uint64_t)fn_slot, 8u)) {
                c->x[0] = x21 + 0x28ull;
                t57_call(c, t57_ld64(m, fn_slot), 0x029c7864ull);
            }
            uint32_t flg = t57_ld32(m, x21_32 + 0x128u) & 0x7fffffffu;
            t57_st32(m, x21_32 + 0x128u, flg);
            t57_st32(m, x21_32 + 0x12cu, 0u);
        }

        uint64_t p_sub8 = t57_ld64(m, x21_32 + 8u);
        if (p_sub8 != 0ull && t57_va_ok(p_sub8, 8u)) {
            uint64_t svt = t57_ld64(m, (uint32_t)p_sub8);
            if (t57_va_ok(svt, 0x28u)) {
                c->x[0] = p_sub8;
                t57_call(c, t57_ld64(m, (uint32_t)svt + 0x20u), 0x029c7888ull);
            }
            t57_st64(m, x21_32 + 8u, 0ull);
        }

        uint64_t p_sub10 = t57_ld64(m, x21_32 + 0x10u);
        if (p_sub10 != 0ull) {
            uint64_t owner = t57_ld64(m, x21_32);
            if (t57_va_ok(owner, 0x10u)) {
                uint64_t alloc_o = t57_ld64(m, (uint32_t)owner + 8u);
                if (t57_va_ok(alloc_o, 8u)) {
                    uint64_t avt = t57_ld64(m, (uint32_t)alloc_o);
                    if (t57_va_ok(avt, 0x40u)) {
                        c->x[0] = alloc_o;
                        c->x[1] = p_sub10;
                        t57_call(c, t57_ld64(m, (uint32_t)avt + 0x38u), 0x029c78a8ull);
                    }
                }
            }
            t57_st64(m, x21_32 + 0x10u, 0ull);
        }

        uint64_t mgr_heap = t57_ld64(m, x20_32 + 8u);
        if (t57_va_ok(mgr_heap, 8u)) {
            uint64_t mvt = t57_ld64(m, (uint32_t)mgr_heap);
            if (t57_va_ok(mvt, 0x40u)) {
                c->x[0] = mgr_heap;
                c->x[1] = x21;
                t57_call(c, t57_ld64(m, (uint32_t)mvt + 0x38u), 0x029c78c0ull);
            }
        }
    }

done_unlock:
    c->sp = saved_sp;
    if (x19 != 0ull) {
        c->x[0] = x19;
        t57_tailcall_hle(c, hle_game_029a25c0, 0x029a25c0ull);
    }
}

// ============================================================================
// 19. 0x02aa1380 (96i, Wave W.6): agl::sdw::DepthShadow::calc
//     Clamps cascade count, loops cascades directly calling hle_game_02aa32e0
//     (eliminating live hot_0 direct-call bypass to lifted f_2aa32e0), and
//     installs the mode-selected depth-shadow draw/callback pointers.
// ============================================================================
ACNH_HOT void hle_game_02aa1380(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x19 = c->x[0];
    if (__builtin_expect(!t57_va_ok(x19, 0x380u), 0)) return;

    uint32_t x19_32   = (uint32_t)x19;
    uint64_t x21      = c->x[1];
    uint64_t x20      = c->x[2];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x60ull;

    int32_t w8  = (int32_t)t57_ld32(m, x19_32 + 0x238u);
    int32_t w9  = (int32_t)t57_ld32(m, x19_32 + 0x370u);
    int32_t c8  = (w8 > 1) ? w8 : 1;
    int32_t w10 = (c8 < w9) ? c8 : w9;
    t57_st32(m, x19_32 + 0x238u, (uint32_t)w10);

    if (w10 >= 1) {
        uint64_t x23 = (uint64_t)((uint32_t)w10 - 1u);
        uint64_t x22 = x19 + 0xf6cull;
        uint64_t x24 = 0ull;
        uint32_t cur_w9 = (uint32_t)w9;
        for (uint64_t x8 = 0ull; x8 < (uint64_t)(uint32_t)w10; x8++, x24 += 0x5d0ull) {
            if (x8 != 0ull) {
                cur_w9 = t57_ld32(m, x19_32 + 0x370u);
            }
            uint64_t split_arr = t57_ld64(m, x19_32 + 0x318u);
            uint64_t casc_arr  = t57_ld64(m, x19_32 + 0x378u);
            uint64_t split_ea  = split_arr + (x8 << 2);
            if (__builtin_expect(!t57_va_ok(split_ea, 8u), 0)) break;

            float s0 = t57_ldf32(m, (uint32_t)split_ea);
            float s1_sub = 0.0f;
            if (x8 != 0ull) {
                uint64_t ov_arr = t57_ld64(m, x19_32 + 0x360u);
                uint64_t ov_ea  = ov_arr + (x8 << 2);
                if (__builtin_expect(!t57_va_ok(ov_ea, 4u), 0)) break;
                s1_sub = t57_ldf32(m, (uint32_t)ov_ea);
            }
            s0 = s0 - s1_sub;

            float s1 = t57_ldf32(m, (uint32_t)split_ea + 4u);
            float s2_add = 0.0f;
            if (x8 != x23) {
                uint64_t ov_arr = t57_ld64(m, x19_32 + 0x360u);
                uint64_t ov_ea  = ov_arr + (x8 << 2);
                if (__builtin_expect(!t57_va_ok(ov_ea, 4u), 0)) break;
                s2_add = t57_ldf32(m, (uint32_t)ov_ea);
            }
            s1 = s1 + s2_add;

            float s2 = t57_ldf32(m, x19_32 + 0x340u);
            uint64_t arg0 = (x8 < (uint64_t)cur_w9) ? (casc_arr + x24) : casc_arr;

            c->x[0] = arg0;
            c->x[1] = x22;
            c->x[2] = x21;
            c->x[3] = x20;
            t57_v_setf32_zero_hi(c, 0u, s0);
            t57_v_setf32_zero_hi(c, 1u, s1);
            t57_v_setf32_zero_hi(c, 2u, s2);
            t57_call_hle(c, hle_game_02aa32e0, 0x02aa32e0ull, 0x02aa1454ull);
        }
    }

    uint32_t mode = t57_ld32(m, x19_32 + 0x298u);
    uint64_t fn0, fn1;
    if (mode == 0u) {
        fn0 = t57_ld64(m, 0x0431a618u);
        fn1 = t57_ld64(m, 0x0431a620u);
    } else if (mode == 1u) {
        if (t57_va_ok(x19, 0xf69u) && t57_ld8(m, x19_32 + 0xf68u) != 0u) {
            fn0 = t57_ld64(m, 0x0431a5f8u);
            fn1 = t57_ld64(m, 0x0431a600u);
        } else {
            fn0 = t57_ld64(m, 0x0431a638u);
            fn1 = t57_ld64(m, 0x0431a640u);
        }
    } else if (mode == 2u) {
        fn0 = t57_ld64(m, 0x0431a608u);
        fn1 = t57_ld64(m, 0x0431a610u);
    } else {
        fn0 = t57_ld64(m, 0x0431a628u);
        fn1 = t57_ld64(m, 0x0431a630u);
    }
    t57_st64(m, x19_32 + 0x1d0u, fn0);
    t57_st64(m, x19_32 + 0x1d8u, 0ull);
    t57_st64(m, x19_32 + 0x1e0u, fn1);
    t57_st64(m, x19_32 + 0x1e8u, 0ull);

    c->sp = saved_sp;
}

// ============================================================================
// 20. 0x0297f1c0 (22i, Wave W.6, #4 hot_main): sead::GraphicsNvn::swapBuffers
//     Presents current swapchain texture via nvnQueuePresentTexture and
//     tail-calls nvnWindowAcquireTexture (both routed through rt_dispatch to
//     preserve frame-boundary unwind/ProcUI sched points!).
// ============================================================================
ACNH_HOT void hle_game_0297f1c0(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x19 = c->x[0];
    if (__builtin_expect(!t57_va_ok(x19, 0x24u), 0)) return;

    uint64_t g_dev_slot = t57_ld64(m, 0x042e7ad8u);
    if (__builtin_expect(!t57_va_ok(g_dev_slot, 8u), 0)) return;
    uint64_t dev_mgr = t57_ld64(m, (uint32_t)g_dev_slot);
    if (__builtin_expect(!t57_va_ok(dev_mgr, 0x40u), 0)) return;

    uint64_t slot_present = t57_ld64(m, 0x04317e90u);
    if (__builtin_expect(!t57_va_ok(slot_present, 8u), 0)) return;

    uint32_t x19_32     = (uint32_t)x19;
    uint64_t queue      = t57_ld64(m, (uint32_t)dev_mgr + 0x38u);
    uint64_t win        = t57_ld64(m, x19_32 + 0x10u);
    uint32_t tex_idx    = t57_ld32(m, x19_32 + 0x20u);
    uint64_t fn_present = t57_ld64(m, (uint32_t)slot_present);

    uint64_t saved_sp = c->sp;
    c->sp   = saved_sp - 0x20ull;
    c->x[0] = queue;
    c->x[1] = win;
    c->x[2] = (uint64_t)tex_idx;
    t57_call(c, fn_present, 0x0297f1f8ull);

    uint64_t slot_acquire = t57_ld64(m, 0x04317f18u);
    if (__builtin_expect(!t57_va_ok(slot_acquire, 8u), 0)) {
        c->sp = saved_sp;
        return;
    }
    uint64_t fn_acquire = t57_ld64(m, (uint32_t)slot_acquire);
    c->x[0] = t57_ld64(m, x19_32 + 0x10u);
    c->x[1] = t57_ld64(m, x19_32 + 0x18u);
    c->x[2] = x19 + 0x20ull;
    c->x[3] = fn_acquire;
    c->sp   = saved_sp;
    t57_tailcall(c, fn_acquire);
}

// ============================================================================
// 21. 0x029c3740 (64i, Wave W.8.2, COLD_MAIN): agl::*::checkDerivedRuntimeTypeInfo
//     Write-once latched __cxa_guard fast-path (0-byte PPC32 stack frame, ZERO
//     lda8 acquire barriers & ZERO -Os interpreter calls once initialized).
// ============================================================================
#if !defined(GAME_HOT_HLE_STANDALONE) && !defined(ACNH_SHADOW_ORACLE)
static uint32_t s_029c3740_rtti1 = 0u;
static uint32_t s_029c3740_rtti2 = 0u;
#endif

__attribute__((noinline, cold))
static void hle_029c3740_init_guard(Cpu *c, uint32_t guard_got, uint32_t rtti_got,
                                    uint32_t vtbl_got, uint64_t acq_lr, uint64_t rel_lr) {
    uint8_t *m = c->mem;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;
    c->x[0] = t57_ld64(m, guard_got);
    t57_call(c, 0x0320e3e0ull, acq_lr);
    if ((uint32_t)c->x[0] != 0u) {
        uint64_t vtbl = t57_ld64(m, vtbl_got) + 0x10ull;
        uint64_t rtti = t57_ld64(m, rtti_got);
        if (t57_va_ok(rtti, 8u)) {
            t57_st64(m, (uint32_t)rtti, vtbl);
        }
        c->x[0] = t57_ld64(m, guard_got);
        t57_call(c, 0x0320e3f0ull, rel_lr);
    }
    c->sp = saved_sp;
}

__attribute__((noinline, cold))
static void hle_029c3740_slow(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x1 = c->x[1];

    uint64_t g1_va = t57_ld64(m, 0x04319ad8u);
    if (__builtin_expect(!t57_va_ok(g1_va, 1u), 0)) {
        c->x[0] = 0ull;
        return;
    }
    if (__builtin_expect((t57_ldarb(m, (uint32_t)g1_va) & 1u) == 0u, 0)) {
        hle_029c3740_init_guard(c, 0x04319ad8u, 0x04319ae0u, 0x04319ae8u,
                                0x029c37a8ull, 0x029c37d4ull);
    }
    uint64_t rtti1 = t57_ld64(m, 0x04319ae0u);
#if !defined(GAME_HOT_HLE_STANDALONE) && !defined(ACNH_SHADOW_ORACLE)
    if (__builtin_expect((rtti1 >> 32) == 0ull && (uint32_t)rtti1 != 0u &&
                         (t57_ldarb(m, (uint32_t)g1_va) & 1u) != 0u, 1)) {
        t57_st32_relaxed(&s_029c3740_rtti1, (uint32_t)rtti1);
    }
#endif
    if (x1 == rtti1) {
        c->x[0] = 1ull;
        return;
    }

    uint64_t g2_va = t57_ld64(m, 0x04319578u);
    if (__builtin_expect(!t57_va_ok(g2_va, 1u), 0)) {
        c->x[0] = 0ull;
        return;
    }
    if (__builtin_expect((t57_ldarb(m, (uint32_t)g2_va) & 1u) == 0u, 0)) {
        hle_029c3740_init_guard(c, 0x04319578u, 0x04319580u, 0x042d0520u,
                                0x029c3808ull, 0x029c3834ull);
    }
    uint64_t rtti2 = t57_ld64(m, 0x04319580u);
#if !defined(GAME_HOT_HLE_STANDALONE) && !defined(ACNH_SHADOW_ORACLE)
    if (__builtin_expect((rtti2 >> 32) == 0ull && (uint32_t)rtti2 != 0u &&
                         (t57_ldarb(m, (uint32_t)g2_va) & 1u) != 0u, 1)) {
        t57_st32_relaxed(&s_029c3740_rtti2, (uint32_t)rtti2);
    }
#endif
    c->x[0] = (x1 == rtti2) ? 1ull : 0ull;
}

ACNH_HOT void hle_game_029c3740(Cpu *c) {
#if !defined(GAME_HOT_HLE_STANDALONE) && !defined(ACNH_SHADOW_ORACLE)
    uint32_t r1 = t57_ld32_relaxed(&s_029c3740_rtti1);
    if (__builtin_expect(r1 != 0u, 1)) {
        uint64_t x1 = c->x[1];
        if (x1 == (uint64_t)r1) {
            c->x[0] = 1ull;
            return;
        }
        uint32_t r2 = t57_ld32_relaxed(&s_029c3740_rtti2);
        if (__builtin_expect(r2 != 0u, 1)) {
            c->x[0] = (x1 == (uint64_t)r2) ? 1ull : 0ull;
            return;
        }
    }
#endif
    hle_029c3740_slow(c);
}

// ============================================================================
// 22. 0x02b44b00 (12i, Wave W.8.2, HOT_0): gsys::Profiler::end
//     Fast 2-load check ([x0+0x94] == 0 || [x0+0x90] == 0 -> immediate return);
//     else tail-calls vt[+0x18] preserving exact x0, x1, x8, sp, lr.
// ============================================================================
ACNH_HOT void hle_game_02b44b00(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x0 = c->x[0];
    if (__builtin_expect(!t57_va_ok(x0, 0x95u), 0)) return;
    uint32_t x0_32 = (uint32_t)x0;
    if (__builtin_expect(t57_ld8(m, x0_32 + 0x94u) == 0u, 1)) return;
    if (__builtin_expect(t57_ld32(m, x0_32 + 0x90u) == 0u, 1)) return;
    if (__builtin_expect(!t57_va_ok(x0, 0xa0u), 0)) return;
    uint64_t obj = t57_ld64(m, x0_32 + 0x98u);
    if (__builtin_expect(!t57_va_ok(obj, 8u), 0)) return;
    uint64_t vt = t57_ld64(m, (uint32_t)obj);
    if (__builtin_expect(!t57_va_ok(vt, 0x20u), 0)) return;
    uint64_t fn = t57_ld64(m, (uint32_t)vt + 0x18u);
    c->x[0] = obj;
    c->x[1] = fn;
    c->x[8] = vt;
    t57_tailcall(c, fn);
}

// ============================================================================
// 23. 0x02669af0 (56i, Wave W.8.2, HOT_0): BcsvLock::getOrAllocThreadSlot
//     Pure integer TLS (tpidrro+0x1f8) linear scan of [x0+0x10] (16-byte stride);
//     on miss, tail-calls cold mutex-locked alloc path via direct 0x029a25a0/c0.
// ============================================================================
__attribute__((noinline, cold))
static void hle_02669af0_alloc_slow(Cpu *c, uint32_t self32, uint32_t is_write,
                                    uint64_t thr_store) {
    uint8_t *m = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t cs_va = (uint64_t)self32 + 0x18ull;
    c->sp   = saved_sp - 0x40ull;
    c->x[0] = cs_va;
    t57_call_hle(c, hle_game_029a25a0, 0x029a25a0ull, 0x02669b68ull);

    uint32_t cap = t57_ld32(m, self32 + 8u);
    uint64_t found = 0ull;
    if (cap != 0u) {
        uint64_t slot = t57_ld64(m, self32 + 0x10u);
        if (slot != 0ull && t57_va_ok(slot, (uint64_t)cap * 0x10ull)) {
            uint8_t flag = (uint8_t)(is_write & 1u);
            for (uint32_t n = cap; n != 0u; n--, slot += 0x10ull) {
                uint32_t s32 = (uint32_t)slot;
                if (t57_ld64(m, s32) == 0ull) {
                    t57_st64(m, s32, thr_store);
                    t57_st32(m, s32 + 0xcu, 0u);
                    t57_st8(m, s32 + 8u, flag);
                    found = slot;
                    break;
                }
            }
        }
    }

    c->x[0] = cs_va;
    t57_call_hle(c, hle_game_029a25c0, 0x029a25c0ull,
                 (found != 0ull) ? 0x02669bb0ull : 0x02669b94ull);
    c->sp   = saved_sp;
    c->x[0] = found;
}

ACNH_HOT void hle_game_02669af0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t self     = c->x[0];
    uint32_t is_write = (uint32_t)c->x[1];
    if (__builtin_expect(!t57_va_ok(self, 0x20u), 0)) {
        c->x[0] = 0ull;
        return;
    }

    uint64_t thr_store, thr_scan;
#ifdef GAME_HOT_HLE_STANDALONE
    uint64_t saved_sp = c->sp;
    uint64_t mgr_slot = t57_ld64(m, 0x042d1f90u);
    if (__builtin_expect(!t57_va_ok(mgr_slot, 8u), 0)) { c->x[0] = 0ull; return; }
    uint64_t tmgr1 = t57_ld64(m, (uint32_t)mgr_slot);
    if (__builtin_expect(!t57_va_ok(tmgr1, 0x6cu), 0)) { c->x[0] = 0ull; return; }
    c->sp   = saved_sp - 0x40ull;
    c->x[0] = (uint64_t)t57_ld32(m, (uint32_t)tmgr1 + 0x68u);
    t57_call(c, 0x0320e5c0ull, 0x02669b20ull);
    thr_store = c->x[0];
    uint64_t tmgr2 = t57_ld64(m, (uint32_t)mgr_slot);
    if (__builtin_expect(!t57_va_ok(tmgr2, 0x6cu), 0)) { c->sp = saved_sp; c->x[0] = 0ull; return; }
    c->x[0] = (uint64_t)t57_ld32(m, (uint32_t)tmgr2 + 0x68u);
    t57_call(c, 0x0320e5c0ull, 0x02669b30ull);
    thr_scan = c->x[0];
    c->sp = saved_sp;
#else
    uint32_t mgr_slot = t57_ldp32(m, 0x042d1f90u);
    if (__builtin_expect(!t57_va_ok((uint64_t)mgr_slot, 8u), 0)) { c->x[0] = 0ull; return; }
    uint32_t tmgr = t57_ldp32(m, mgr_slot);
    if (__builtin_expect(!t57_va_ok((uint64_t)tmgr, 0x6cu), 0)) { c->x[0] = 0ull; return; }
    uint32_t tls_slot = t57_ld32(m, tmgr + 0x68u);
    uint32_t tp_va = (uint32_t)c->tpidrro + 0x1f8u;
    if (__builtin_expect(!t57_va_ok((uint64_t)tp_va, 4u), 0)) { c->x[0] = 0ull; return; }
    uint32_t ttype = t57_ldp32(m, tp_va);
    uint64_t tls_ea = (uint64_t)ttype + 0x80ull + ((uint64_t)tls_slot << 3);
    if (__builtin_expect(!t57_va_ok(tls_ea, 8u), 0)) { c->x[0] = 0ull; return; }
    thr_scan  = t57_ld64(m, (uint32_t)tls_ea);
    thr_store = thr_scan;
#endif

    uint32_t self32 = (uint32_t)self;
    uint32_t cap = t57_ld32(m, self32 + 8u);
    if (__builtin_expect(cap != 0u, 1)) {
        uint64_t slot = t57_ld64(m, self32 + 0x10u);
        if (__builtin_expect(slot != 0ull && t57_va_ok(slot, (uint64_t)cap * 0x10ull), 1)) {
            for (uint32_t n = cap; n != 0u; n--, slot += 0x10ull) {
                if (t57_ld64(m, (uint32_t)slot) == thr_scan) {
                    c->x[0] = slot;
                    return;
                }
            }
        }
    }

    hle_02669af0_alloc_slow(c, self32, is_write, thr_store);
}

// ============================================================================
// Registration table (24 PCs: 18 Wave W.4 + 2 Wave W.6 + 4 Wave W.8.2)
// ============================================================================
static const GameHotHleEntry g_t57_wave_w4_table[] = {
    { 0x02960960u, hle_game_02960960, "game_02960960_g3d_SkeletonObj_CalculateWorldMtx" },
    { 0x02f63040u, hle_game_02f63040, "game_02f63040_PhiveCloth_calcScaleInvMtx" },
    { 0x02aa7160u, hle_game_02aa7160, "game_02aa7160_agl_sdw_calcDepthBoundLeaf" },
    { 0x02aa2630u, hle_game_02aa2630, "game_02aa2630_agl_sdw_LightCam_setup" },
    { 0x02aa32e0u, hle_game_02aa32e0, "game_02aa32e0_agl_sdw_DepthShadow_calcFrustum" },
    { 0x020422e0u, hle_game_020422e0, "game_020422e0_MultiPosSound_calc" },
    { 0x0102e570u, hle_game_0102e570, "game_0102e570_Actor_getScaleX" },
    { 0x02669a90u, hle_game_02669a90, "game_02669a90_BcsvLock_acquire" },
    { 0x0118ef20u, hle_game_0118ef20, "game_0118ef20_FieldAttr_checkFlag" },
    { 0x01719620u, hle_game_01719620, "game_01719620_WaterModel_drawPass3" },
    { 0x02a3aea0u, hle_game_02a3aea0, "game_02a3aea0_agl_Camera_updateProj" },
    { 0x02956970u, hle_game_02956970, "game_02956970_g3d_MaterialAnimObj_ApplyTo" },
    { 0x028d1440u, hle_game_028d1440, "game_028d1440_vfx_System_DrawEmitterWrapper" },
    { 0x01d6cdf0u, hle_game_01d6cdf0, "game_01d6cdf0_SnowBall_calcRollMtx" },
    { 0x01d6dd70u, hle_game_01d6dd70, "game_01d6dd70_SnowBall_canPlaceAt" },
    { 0x01049bc0u, hle_game_01049bc0, "game_01049bc0_ActorMultiCalc_runWrapper" },
    { 0x01165030u, hle_game_01165030, "game_01165030_FieldGround_getMaxHeightInBox" },
    { 0x029c7700u, hle_game_029c7700, "game_029c7700_agl_MemoryPool_freeBlock" },
    { 0x02aa1380u, hle_game_02aa1380, "game_02aa1380_agl_sdw_DepthShadow_calc" },
    { 0x0297f1c0u, hle_game_0297f1c0, "game_0297f1c0_sead_GraphicsNvn_swapBuffers" },
    { 0x029c3740u, hle_game_029c3740, "game_029c3740_agl_checkDerivedRuntimeTypeInfo" },
    { 0x02b44b00u, hle_game_02b44b00, "game_02b44b00_gsys_Profiler_end" },
    { 0x02669af0u, hle_game_02669af0, "game_02669af0_BcsvLock_getOrAllocThreadSlot" },
    { 0x02c4de10u, hle_game_02c4de10, "game_02c4de10_xlink2_isTriggerActive" },
};

const GameHotHleEntry *game_hot_hle_t57_wave_w4_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_t57_wave_w4_table) / sizeof(g_t57_wave_w4_table[0]));
    }
    return g_t57_wave_w4_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void register_game_hot_hle_t57_wave_w4(void) {
#ifndef ACNH_SHADOW_ORACLE
    t57_st32_relaxed(&s_029c3740_rtti1, 0u);
    t57_st32_relaxed(&s_029c3740_rtti2, 0u);
#endif
#define T57_CACHE_NVN(name) \
    do { \
        HostFn _fn        = nvn_lookup_proc(#name); \
        s_t57_fn_##name   = _fn; \
        s_t57_va_##name   = (_fn != NULL) ? (uint32_t)hle_register(#name, _fn) : 0u; \
        s_t57_slot_##name = 0u; \
    } while (0);
    T57_NVN_PROCS(T57_CACHE_NVN)
#undef T57_CACHE_NVN

    uint32_t count = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t57_wave_w4_entries(&count);
    for (uint32_t i = 0u; i < count; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}

void game_hot_hle_t57_wave_w4_register(void) {
    register_game_hot_hle_t57_wave_w4();
}
#endif
