// Native C HLE implementations of Tier-56 Wave W (Eng W8 + Eng W1.5 + Eng W3.6) ACNH v1.0.0 — 20 Verified HLEs:
//
//  1. 0x020410c0 (81i):  MultiPosSound::addPosition (236.5 calls/f; NO_DIRECT_CALL)
//  2. 0x01c20df0 (5i):   NpcAct::vt250_thunk (0.51% leaf PC, 0 BLs)
//  3. 0x02ad8350 (10i):  ModelUnitNW::calcIfDirty (0.47% leaf PC; fast-paths hle_game_02ad9310)
//  4. 0x029a73d0 (50i):  sead::PerspectiveProjection::doUpdateMatrixImpl (0.41% leaf PC, pure f32)
//  5. 0x02c4edc0 (95i):  xlink2::Trigger::calc (1.41% incl; inlines 22i leaf 0x02c4de10)
//  6. 0x02c3d310 (163i): xlink2::AssetExecutor::calc (1.16% incl; direct 02c56a80 + inlines 02c40c90/028d4370)
//  7. 0x02f5fc50 (134i): PhiveCloth::calcRelativeMtx (0.37% self; 0-ULP fmaf NEON 3x4 mtxmul)
//  8. 0x01718f90 (138i): WaterModel::draw (0.25% self; NO_DIRECT_CALL; direct 01661000 + NVN bridge)
//  9. 0x01805be0 (142i): NpcActor::updateStopAnimFlag (p1prof 4/f; direct 01046e10 + inlines 0102e570/elides 010019c0)
// 10. 0x029d0770 (39i):  agl::RenderBuffer::bindWrapper (0.54% leaf; direct tail hle_game_029d03f0)
// 11. 0x028d3ad0 (126i): nn::vfx::System::DrawEmitter (1.24% incl; 9-arg ABI)
// 12. 0x028d3cd0 (112i): nn::vfx::System::DrawEmitterSet (1.14% incl; 3x direct C hle_game_028d3ad0)
// 13. 0x028f0a60 (101i): nn::vfx::System::DrawSortBuffer (zero intra-RPL callers; direct C hle_game_028d3cd0)
// 14. 0x0166d490 (40i):  FieldUnitModelMgr::addUITileById (direct tail hle_game_0166d220)
// 15. 0x0166d220 (156i): FieldUnitModelMgr::addTileModel (w3==0 & w3==1; out-of-line ldx32/stx32; direct 029daa30/029c3a70)
// 16. 0x01667850 (64i):  FieldUnitModelMgr::clearFrameLists (out-of-line ldx32/stx32; inlines 02967dd0/02b2b540)
// 17. 0x0166a190 (556i): FieldUnitModelMgr::setupOutsideModelMaterials (COLD main_p1; 21 loops; direct 01001bf0)
// 18. 0x014dc950 (16i):  FieldActor::onEnter (zero intra-RPL callers; direct tail hle_game_0166a190)
// 19. 0x0147b2d0 (28i):  EventPlazaGroundActor::onEnter (zero intra-RPL callers; direct hle_game_0166a190 + tail 01045ad0)
// 20. 0x028ef280 (14i):  nn::vfx::System::EntryResource (sole cross-RPL caller 0x02c7f468; demotes Mnp_* GPU-SO mode792=2->0)
//
// Hardware & contract invariants:
//   - Real retail Wii U (PPC32 big-endian Espresso) primary target.
//   - #pragma STDC FP_CONTRACT OFF (ZERO unintended FMA; explicit fmaf() ONLY for ARM64 fmla).
//   - All guest memory accesses use endian-safe le_ld*/le_st* helpers via c->mem.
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
#include "game_hot_hle_t56_wave_w.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "nvn.h"
#include "rt.h"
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

// ============================================================================
// Weak cross-TU direct C HLE imports (ZERO undefined weak relocs!)
// ============================================================================
#ifndef GAME_HOT_HLE_STANDALONE
#define T56_WEAK_FALLBACK(sym, pc_u64) \
    __attribute__((weak)) void sym(Cpu *c) { c->pc = (pc_u64); rt_dispatch(c); }

T56_WEAK_FALLBACK(hle_game_02ad9310, 0x02ad9310ull) // t1 (game_hot_hle.c)
T56_WEAK_FALLBACK(hle_game_02c56a80, 0x02c56a80ull) // t47_p23_as_k.c
T56_WEAK_FALLBACK(hle_game_01661000, 0x01661000ull) // t12_nvn.c
T56_WEAK_FALLBACK(hle_game_01046e10, 0x01046e10ull) // t32_player_p23.c
T56_WEAK_FALLBACK(hle_game_029d03f0, 0x029d03f0ull) // t12_nvn.c
T56_WEAK_FALLBACK(hle_game_029daa30, 0x029daa30ull) // t24_p1_hot.c
T56_WEAK_FALLBACK(hle_game_029c3a70, 0x029c3a70ull) // t39_field_jq_hot.c
T56_WEAK_FALLBACK(hle_game_01001bf0, 0x01001bf0ull) // t21_island.c
T56_WEAK_FALLBACK(hle_game_01045ad0, 0x01045ad0ull) // t12_sys.c / t29_final_hot.c
#undef T56_WEAK_FALLBACK

// Direct NVN C bridge dispatch (2 NVN procs cached at registration for 0x01718f90)
#define T56_NVN_PROCS(X) \
    X(nvnBufferGetAddress) \
    X(nvnCommandBufferDrawElements)

#define T56_DECL_NVN(name) \
    static HostFn   s_t56_fn_##name   = NULL; \
    static uint32_t s_t56_va_##name   = 0u; \
    static uint32_t s_t56_slot_##name = 0u;
T56_NVN_PROCS(T56_DECL_NVN)
#undef T56_DECL_NVN

ACNH_ALWAYS_INLINE uint32_t t56_ld32_relaxed(const uint32_t *p) {
#ifdef __WIIU__
    return *p;
#else
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#endif
}

ACNH_ALWAYS_INLINE void t56_st32_relaxed(uint32_t *p, uint32_t v) {
#ifdef __WIIU__
    *p = v;
#else
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
#endif
}
#endif

// ============================================================================
// Endian-safe guest memory, FP/V128, and dispatch helpers
// ============================================================================
ACNH_ALWAYS_INLINE uint8_t  t56_ld8(const uint8_t *m, uint32_t a)   { return m[a]; }
ACNH_ALWAYS_INLINE uint16_t t56_ld16(const uint8_t *m, uint32_t a)  { return le_ld16(m + a); }
ACNH_ALWAYS_INLINE uint32_t t56_ld32(const uint8_t *m, uint32_t a)  { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE uint64_t t56_ld64(const uint8_t *m, uint32_t a)  { return le_ld64_off(m, a); }
ACNH_ALWAYS_INLINE uint32_t t56_ldp32(const uint8_t *m, uint32_t a) { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE float    t56_ldf32(const uint8_t *m, uint32_t a) { return le_ldf32(m + a); }

ACNH_ALWAYS_INLINE void t56_st8(uint8_t *m, uint32_t a, uint8_t v)   { m[a] = v; }
ACNH_ALWAYS_INLINE void t56_st16(uint8_t *m, uint32_t a, uint16_t v) { le_st16(m + a, v); }
ACNH_ALWAYS_INLINE void t56_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32(m + a, v); }
ACNH_ALWAYS_INLINE void t56_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64_off(m, a, v); }
ACNH_ALWAYS_INLINE void t56_stf32(uint8_t *m, uint32_t a, float v)   { le_stf32(m + a, v); }

ACNH_ALWAYS_INLINE uint8_t t56_ldarb(const uint8_t *m, uint32_t a) {
    return __atomic_load_n(m + a, __ATOMIC_ACQUIRE);
}

ACNH_ALWAYS_INLINE float t56_v_getf32(const V128 *v) {
    return le_ldf32(v->b);
}

ACNH_ALWAYS_INLINE uint32_t t56_v_getu32(const V128 *v) {
    return le_ld32(v->b);
}

ACNH_ALWAYS_INLINE int64_t t56_asr64(uint64_t v, unsigned shift) {
    if ((v & (1ull << 63)) != 0ull) {
        return (int64_t)((v >> shift) | (~0ull << (64u - shift)));
    }
    return (int64_t)(v >> shift);
}

ACNH_ALWAYS_INLINE void t56_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

ACNH_ALWAYS_INLINE void t56_tailcall(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t56_call_hle(Cpu *c, void (*fn)(Cpu *), uint64_t target, uint64_t ret_lr) {
    (void)target;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}

ACNH_ALWAYS_INLINE void t56_tailcall_hle(Cpu *c, void (*fn)(Cpu *), uint64_t target) {
    (void)target;
    fn(c);
}

ACNH_ALWAYS_INLINE uint32_t t56_nvn_resolve_slot(const uint8_t *m, uint32_t got_va,
                                                 uint32_t *slot_cache) {
    uint32_t slot = t56_ld32_relaxed(slot_cache);
    if (__builtin_expect(slot == 0u, 0)) {
        slot = t56_ldp32(m, got_va);
        t56_st32_relaxed(slot_cache, slot);
    }
    return slot;
}

ACNH_ALWAYS_INLINE void t56_call_nvn_direct(Cpu *c, uint32_t got_va, uint32_t *slot_cache,
                                            uint32_t expected_va, HostFn direct_fn,
                                            uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t slot = t56_nvn_resolve_slot(m, got_va, slot_cache);
    uint32_t lo   = t56_ld32(m, slot);
    uint32_t hi   = t56_ld32(m, slot + 4u);
    if (__builtin_expect(direct_fn != NULL && expected_va != 0u &&
                         lo == expected_va && hi == 0u, 1)) {
        direct_fn(c);
        return;
    }
    t56_call(c, ((uint64_t)hi << 32) | (uint64_t)lo, ret_lr);
}

#define T56_CALL_NVN(c, got_va, proc_name, ret_lr) \
    t56_call_nvn_direct((c), (got_va), &s_t56_slot_##proc_name, s_t56_va_##proc_name, \
                        s_t56_fn_##proc_name, (ret_lr))
#else
#define t56_call_hle(c, fn, target, ret_lr) t56_call((c), (target), (ret_lr))
#define t56_tailcall_hle(c, fn, target)     t56_tailcall((c), (target))
#define T56_CALL_NVN(c, got_va, proc_name, ret_lr) \
    do { \
        const uint8_t *_m = (c)->mem; \
        uint64_t _fn = t56_ld64(_m, t56_ldp32(_m, (got_va))); \
        t56_call((c), _fn, (ret_lr)); \
    } while (0)
#endif

// Out-of-line 32-bit guest atomic fetch-add via cpu_atomics.c (ZERO lwarx/stwcx. in this TU!)
ACNH_ALWAYS_INLINE uint32_t t56_atomic_fetch_add32(Cpu *c, uint32_t a, uint32_t add) {
#ifdef GAME_HOT_HLE_STANDALONE
    uint32_t old = t56_ld32(c->mem, a);
    t56_st32(c->mem, a, old + add);
    return old;
#else
    uint32_t old;
    do {
        old = (uint32_t)ldx32(c, (uint64_t)a);
    } while (stx32(c, (uint64_t)a, (uint64_t)(old + add)) != 0u);
    return old;
#endif
}

// Exact 3-way unrolled sead::SafeString length scan up to 0x80000
ACNH_ALWAYS_INLINE uint32_t t56_strnlen_3way(const uint8_t *m, uint64_t str_va, uint8_t nul_ch) {
    uint64_t x8 = 0ull;
    for (;;) {
        uint32_t p = (uint32_t)(str_va + x8);
        if (m[p]      == nul_ch) return (uint32_t)x8;
        if (m[p + 1u] == nul_ch) return (uint32_t)(x8 + 1ull);
        if (m[p + 2u] == nul_ch) return (uint32_t)(x8 + 2ull);
        uint64_t done = (x8 + 2ull) >> 19;
        x8 += 3ull;
        if (done != 0ull) return 0u;
    }
}

// SafeString::assureTerminationImpl virtual dispatch (vt[+0x18]):
// In non-standalone mode, elides verified 1-insn ret (0x010019c0) and inlines
// verified 5-insn FixedSafeString termination (0x02990780); falls back for any other vtable.
ACNH_ALWAYS_INLINE void t56_call_str_assure(Cpu *c, uint64_t str_obj, uint64_t ret_lr) {
    uint8_t *m  = c->mem;
    uint64_t fn = t56_ld64(m, t56_ldp32(m, (uint32_t)str_obj) + 0x18u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(fn == 0x010019c0ull, 1)) {
        return;
    }
    if (__builtin_expect(fn == 0x02990780ull, 1)) {
        uint64_t buf = t56_ld64(m, (uint32_t)str_obj + 8u);
        int64_t  sz  = (int64_t)(int32_t)t56_ld32(m, (uint32_t)str_obj + 0x10u);
        t56_st8(m, (uint32_t)(buf + (uint64_t)sz - 1ull), 0u);
        return;
    }
#endif
    c->x[0] = str_obj;
    t56_call(c, fn, ret_lr);
}

// ============================================================================
// Verified pure-leaf inline helpers (0-ULP exact)
// ============================================================================
// 0x02c4de10 (22i pure leaf — globally registered in Wave W.8.2 via hle_game_02c4de10)
ACNH_ALWAYS_INLINE uint32_t t56_inline_02c4de10(const uint8_t *m, uint64_t x0, uint64_t x1) {
    uint64_t x8 = t56_ld64(m, (uint32_t)x0 + 0x10u);
    if (x8 == 0ull) return 0u;
    int64_t  x9   = (int64_t)(int32_t)t56_ld32(m, (uint32_t)x8 + 0x10u);
    uint64_t base = x8 + 0x18ull;
    uint64_t slot = ((uint32_t)x9 < 2u) ? (base + ((uint64_t)x9 << 3)) : base;
    uint32_t obj  = t56_ldp32(m, (uint32_t)slot);
    uint64_t p28  = t56_ld64(m, obj + 0x28u);
    uint32_t w11  = t56_ld32(m, obj + 0x78u);
    uint64_t p80  = t56_ld64(m, obj + 0x80u);
    uint64_t diff = x1 - p28;
    uint32_t w10  = (uint32_t)(diff >> 5);
    int64_t  sh   = t56_asr64(diff << 27, 29u);
    uint64_t elem = (w11 > w10) ? (p80 + (uint64_t)sh) : p80;
    uint8_t  b    = t56_ld8(m, (uint32_t)elem + 2u);
    return (uint32_t)((b >> 1) & 1u);
}

ACNH_HOT void hle_game_02c4de10(Cpu *c) {
    c->x[0] = (uint64_t)t56_inline_02c4de10(c->mem, c->x[0], c->x[1]);
}

#ifndef GAME_HOT_HLE_STANDALONE
// 0x02c40c90 (4i pure leaf)
ACNH_ALWAYS_INLINE uint64_t t56_inline_02c40c90(const uint8_t *m, uint64_t x0) {
    uint32_t p30 = t56_ldp32(m, (uint32_t)x0 + 0x30u);
    uint64_t p18 = t56_ld64(m, p30 + 0x18u);
    return p18 + 0x28ull;
}

// 0x028d4370 (9i pure leaf)
ACNH_ALWAYS_INLINE uint64_t t56_inline_028d4370(const uint8_t *m, uint64_t x0) {
    uint64_t p = t56_ld64(m, (uint32_t)x0);
    if (p == 0ull) return 0ull;
    uint32_t id1 = t56_ld32(m, (uint32_t)x0 + 8u);
    uint32_t id2 = t56_ld32(m, (uint32_t)p + 0x34u);
    return (id1 == id2) ? p : 0ull;
}

// 0x02967c40 (6i pure leaf: sead::ListImpl::pushFront)
ACNH_ALWAYS_INLINE void t56_inline_02967c40(uint8_t *m, uint64_t x0, uint64_t x1) {
    uint64_t x8 = t56_ld64(m, (uint32_t)x0);
    t56_st64(m, (uint32_t)x0, x1);
    t56_st64(m, (uint32_t)x1, x8);
    t56_st64(m, (uint32_t)x1 + 8u, x0);
    if (x8 != 0ull) {
        t56_st64(m, (uint32_t)x8 + 8u, x1);
    }
}

// 0x02967dd0 (11i pure leaf: sead::ListImpl::clear)
ACNH_ALWAYS_INLINE void t56_inline_02967dd0(uint8_t *m, uint64_t x0) {
    uint64_t x8 = t56_ld64(m, (uint32_t)x0 + 8u);
    while (x8 != x0) {
        uint64_t x9 = t56_ld64(m, (uint32_t)x8 + 8u);
        t56_st64(m, (uint32_t)x8, 0ull);
        t56_st64(m, (uint32_t)x8 + 8u, 0ull);
        x8 = x9;
    }
    t56_st32(m, (uint32_t)x0 + 0x10u, 0u);
    t56_st64(m, (uint32_t)x0, x0);
    t56_st64(m, (uint32_t)x0 + 8u, x0);
}

// 0x029cd810 (5i pure leaf: agl::MaterialObj::getSamplerName)
ACNH_ALWAYS_INLINE uint64_t t56_inline_029cd810(const uint8_t *m, uint64_t x0, uint32_t w1) {
    uint32_t r0  = t56_ldp32(m, (uint32_t)x0);
    uint32_t r30 = t56_ldp32(m, r0 + 0x30u);
    uint64_t s   = t56_ld64(m, (uint32_t)((int64_t)r30 + ((int64_t)(int32_t)w1 << 3)));
    return s + 2ull;
}

// 0x02990780 (5i pure leaf: sead::FixedSafeString::assureTerminationImpl)
ACNH_ALWAYS_INLINE void t56_inline_02990780(uint8_t *m, uint64_t x0) {
    uint64_t x8 = t56_ld64(m, (uint32_t)x0 + 8u);
    int64_t  x9 = (int64_t)(int32_t)t56_ld32(m, (uint32_t)x0 + 0x10u);
    t56_st8(m, (uint32_t)(x8 + (uint64_t)x9 - 1ull), 0u);
}

// 0x029cd830 (20i leaf-or-tailcall: agl::MaterialObj::bindTexture)
ACNH_ALWAYS_INLINE void t56_inline_029cd830(Cpu *c, uint64_t x0, uint32_t w1,
                                            uint64_t x2_in, uint64_t ret_lr) {
    uint8_t *m     = c->mem;
    uint32_t x0_32 = (uint32_t)x0;
    uint32_t x2_32 = (uint32_t)x2_in;
    uint64_t x10   = t56_ld64(m, x2_32 + 0x88u);
    uint64_t x12   = t56_ld64(m, x2_32 + 0x90u);
    int64_t  off   = (int64_t)(int32_t)w1 << 3;
    uint64_t x13   = t56_ld64(m, x0_32 + 0x50u);
    uint64_t x9    = t56_ld64(m, x0_32 + 0x58u);
    uint64_t x11   = t56_ld64(m, (uint32_t)(x13 + (uint64_t)off));
    t56_st64(m, (uint32_t)(x13 + (uint64_t)off), x10);
    uint64_t x13_b = t56_ld64(m, x0_32 + 0x58u);
    t56_st64(m, (uint32_t)(x13_b + (uint64_t)off), x12);
    uint64_t cb    = t56_ld64(m, x0_32 + 0x78u);
    if (__builtin_expect(cb != 0ull, 0)) {
        bool fire = (x11 != x10);
        if (!fire) {
            uint64_t x11_b = t56_ld64(m, x0_32 + 0x58u);
            uint64_t v_new = t56_ld64(m, (uint32_t)(x11_b + (uint64_t)off));
            uint64_t v_old = t56_ld64(m, (uint32_t)(x9 + (uint64_t)off));
            fire = (v_old != v_new);
        }
        if (fire) {
            c->x[0] = x0;
            c->x[1] = (uint64_t)w1;
            c->x[2] = cb;
            t56_call(c, cb, ret_lr);
        }
    }
}

// 0x02b2b540 (53i: ModelUnitNW::setMaterialVisibleFlag)
ACNH_ALWAYS_INLINE void t56_inline_02b2b540(Cpu *c, uint64_t x0, uint32_t w1, uint32_t w2) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    c->sp             = saved_sp - 0x30ull;
    uint32_t x19_32   = (uint32_t)x0;
    uint64_t fn_b8    = t56_ld64(m, t56_ldp32(m, x19_32) + 0xb8u);
    c->x[0]           = x0;
    t56_call(c, fn_b8, 0x02b2b568ull);
    int32_t n = (int32_t)(uint32_t)c->x[0];
    if (n >= 1) {
        uint32_t bit = 1u << ((w1 + 5u) & 31u);
        uint32_t off = 6u;
        if ((w2 & 1u) != 0u) {
            for (int32_t k = 0; k < n; k++, off += 0xcu) {
                uint32_t p50 = t56_ldp32(m, x19_32 + 0x50u);
                t56_st16(m, p50 + off, (uint16_t)(t56_ld16(m, p50 + off) | bit));
                t56_st8(m, x19_32 + 0xaeu, (uint8_t)(t56_ld8(m, x19_32 + 0xaeu) | 1u));
                uint32_t p50_2 = t56_ldp32(m, x19_32 + 0x50u);
                t56_st16(m, p50_2 + off, (uint16_t)(t56_ld16(m, p50_2 + off) | 2u));
            }
        } else {
            uint32_t mask = ~bit;
            for (int32_t k = 0; k < n; k++, off += 0xcu) {
                uint32_t p50 = t56_ldp32(m, x19_32 + 0x50u);
                t56_st16(m, p50 + off, (uint16_t)(t56_ld16(m, p50 + off) & mask));
                t56_st8(m, x19_32 + 0xaeu, (uint8_t)(t56_ld8(m, x19_32 + 0xaeu) | 1u));
                uint32_t p50_2 = t56_ldp32(m, x19_32 + 0x50u);
                t56_st16(m, p50_2 + off, (uint16_t)(t56_ld16(m, p50_2 + off) | 2u));
            }
        }
    }
    c->sp = saved_sp;
}
#endif

// ============================================================================
// 1. 0x020410c0 (81i): MultiPosSound::addPosition (236.5 calls/f; NO_DIRECT_CALL)
// ============================================================================
ACNH_HOT void hle_game_020410c0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t sp       = saved_sp - 0xf0ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint64_t x19    = c->x[0];
    uint32_t x19_32 = (uint32_t)x19;
    uint32_t pos32  = (uint32_t)c->x[1];
    uint64_t x20    = c->x[2];
    uint64_t x21    = c->x[3];
    uint32_t s8_u32 = t56_v_getu32(&c->v[0]);

    // Copy input vec3 (12 bytes) to both [sp+0x70] and [sp+0x60]
    uint64_t pos_lo = t56_ld64(m, pos32);
    uint32_t pos_hi = t56_ld32(m, pos32 + 8u);
    t56_st64(m, sp32 + 0x70u, pos_lo);
    t56_st32(m, sp32 + 0x78u, pos_hi);
    t56_st64(m, sp32 + 0x60u, pos_lo);
    t56_st32(m, sp32 + 0x68u, pos_hi);

    // Transform/clamp position via 0x02070320(sp + 0x60, sp + 0x70)
    c->x[0] = sp + 0x60ull;
    c->x[1] = sp + 0x70ull;
    t56_call(c, 0x02070320ull, 0x02041120ull);

    if (x21 != 0ull) {
        uint32_t m32 = (uint32_t)x21;
        // Copy 48-byte Matrix34 to [sp + 0x30 .. 0x60)
        memcpy(m + sp32 + 0x30u, m + m32, 48u);
        // Patch translation column from transformed [sp + 0x60 .. 0x6c)
        uint32_t tx = t56_ld32(m, sp32 + 0x60u);
        uint32_t ty = t56_ld32(m, sp32 + 0x64u);
        uint32_t tz = t56_ld32(m, sp32 + 0x68u);
        t56_st32(m, sp32 + 0x3cu, tx);
        t56_st32(m, sp32 + 0x4cu, ty);
        t56_st32(m, sp32 + 0x5cu, tz);
        x21 = sp + 0x30ull;
    }

    int32_t n_listen = (int32_t)t56_ld32(m, x19_32 + 0x18u);
    if (n_listen >= 1) {
        uint64_t x26 = x19 + 0x20ull;
        uint32_t w22 = 0u;
        int64_t  x23 = 0;
        do {
            // Assemble arg struct at [sp + 0x00 .. 0x30)
            uint64_t p60_lo = t56_ld64(m, sp32 + 0x60u);
            uint32_t p60_hi = t56_ld32(m, sp32 + 0x68u);
            uint64_t p70_lo = t56_ld64(m, sp32 + 0x70u);
            uint32_t p70_hi = t56_ld32(m, sp32 + 0x78u);
            t56_st32(m, sp32 + 0x00u, s8_u32);
            t56_st64(m, sp32 + 0x08u, x20);
            t56_st64(m, sp32 + 0x10u, x21);
            t56_st64(m, sp32 + 0x18u, p60_lo);
            t56_st32(m, sp32 + 0x20u, p60_hi);
            t56_st64(m, sp32 + 0x24u, p70_lo);
            t56_st32(m, sp32 + 0x2cu, p70_hi);

            // Exact ARM64 0x0204119c: cmp x23, #0; csel x0, x28, x26, eq -> ALWAYS x26 (= x19 + 0x20)!
            c->x[0] = x26;
            c->x[1] = sp;
            t56_call(c, 0x02042240ull, 0x020411b8ull);

            w22 |= (uint32_t)c->x[0];
            int64_t lim = (int64_t)(int32_t)t56_ld32(m, x19_32 + 0x18u);
            x23++;
            if (x23 >= lim) break;
        } while (1);

        if ((w22 & 1u) != 0u) {
            uint32_t cnt = t56_ld32(m, x19_32 + 0x14ccu);
            t56_st32(m, x19_32 + 0x14ccu, cnt + 1u);
        }
    }

    c->sp = saved_sp;
}

// ============================================================================
// 2. 0x01c20df0 (5i): NpcAct::vt250_thunk (0.51% leaf PC, 0 BLs)
// ============================================================================
ACNH_HOT void hle_game_01c20df0(Cpu *c) {
    const uint8_t *m   = c->mem;
    uint64_t       ptr = t56_ld64(m, (uint32_t)c->x[0] + 0xa8e8u);
    c->x[0]            = ptr;
    if (ptr != 0ull) {
        t56_tailcall(c, 0x01cfa8d0ull);
    }
}

// ============================================================================
// 3. 0x02ad8350 (10i): ModelUnitNW::calcIfDirty (0.47% leaf PC)
// ============================================================================
ACNH_HOT void hle_game_02ad8350(Cpu *c) {
    const uint8_t *m    = c->mem;
    uint64_t       self = c->x[0];
    uint32_t       s32  = (uint32_t)self;

    if ((t56_ld8(m, s32 + 0x2e0u) & 2u) == 0u) {
        return;
    }
    if (t56_ld64(m, s32 + 0x38u) != self + 0x28ull) {
        return;
    }
    uint32_t vt = t56_ldp32(m, s32);
    uint64_t fn = t56_ld64(m, vt + 0x2c0u);
    c->x[1]     = fn;
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(fn == 0x02ad9310ull, 1)) {
        t56_tailcall_hle(c, hle_game_02ad9310, 0x02ad9310ull);
        return;
    }
#endif
    t56_tailcall(c, fn);
}

// ============================================================================
// 4. 0x029a73d0 (50i): sead::PerspectiveProjection::doUpdateMatrixImpl (pure f32)
// ============================================================================
ACNH_HOT void hle_game_029a73d0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t p0 = (uint32_t)c->x[0];
    uint32_t p1 = (uint32_t)c->x[1];

    float s1 = t56_ldf32(m, p0 + 0x98u);
    s1       = s1 + s1;
    float s0 = 0.5f;
    float s2 = t56_ldf32(m, p0 + 0xacu);
    float s3 = t56_ldf32(m, p0 + 0xb0u);
    s2       = s1 * s2;
    float s4 = t56_ldf32(m, p0 + 0xb4u);
    float s5 = t56_ldf32(m, p0 + 0xb8u);

    t56_st32(m, p1 + 0x04u, 0u);
    t56_st64(m, p1 + 0x0cu, 0ull);

    s3       = s2 * s3;
    s4       = s3 * s4;
    s3       = s3 * s0;
    s0       = s2 * s0;
    float s6 = s4 - s3;
    s3       = s3 + s4;
    s4       = s3 - s6;
    s3       = s3 + s6;
    s6       = 1.0f;
    s4       = s6 / s4;
    s5       = s2 * s5;
    s2       = s0 + s5;
    s0       = s5 - s0;
    s5       = s2 - s0;
    s5       = s6 / s5;
    s0       = s2 + s0;
    s2       = s3 * s4;
    s1       = s1 * s4;
    t56_stf32(m, p1 + 0x00u, s1);
    t56_stf32(m, p1 + 0x08u, s2);

    s1 = t56_ldf32(m, p0 + 0x98u);
    t56_st32(m, p1 + 0x1cu, 0u);
    s1 = s1 + s1;
    s0 = s0 * s5;
    s1 = s5 * s1;
    t56_stf32(m, p1 + 0x14u, s1);
    t56_stf32(m, p1 + 0x18u, s0);

    s0 = t56_ldf32(m, p0 + 0x98u);
    s1 = t56_ldf32(m, p0 + 0x9cu);
    t56_st64(m, p1 + 0x20u, 0ull);
    s0 = s1 - s0;
    s1 = t56_ldf32(m, p0 + 0x98u);
    s2 = t56_ldf32(m, p0 + 0x9cu);
    s0 = s6 / s0;
    s1 = s2 + s1;
    s1 = -(s0 * s1);
    t56_stf32(m, p1 + 0x28u, s1);

    s1 = t56_ldf32(m, p0 + 0x98u);
    s2 = t56_ldf32(m, p0 + 0x9cu);
    s2 = s2 + s2;
    s1 = s2 * s1;
    s0 = -(s0 * s1);
    t56_st64(m, p1 + 0x30u, 0ull);
    t56_st64(m, p1 + 0x38u, 0x00000000bf800000ull);
    t56_stf32(m, p1 + 0x2cu, s0);
}

// ============================================================================
// 5. 0x02c4edc0 (95i): xlink2::Trigger::calc (1.41% incl)
// ============================================================================
ACNH_HOT void hle_game_02c4edc0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    c->sp             = saved_sp - 0x20ull;

    uint64_t x19    = c->x[0];
    uint32_t x19_32 = (uint32_t)x19;
    uint32_t p10    = t56_ldp32(m, x19_32 + 0x10u);
    uint8_t  fl     = t56_ld8(m, p10 + 8u);
    uint32_t w20    = 1u;

    if ((fl & 0x10u) == 0u) {
        uint32_t p28 = t56_ldp32(m, p10 + 0x28u);
        uint32_t p30 = t56_ldp32(m, p28 + 0x30u);
        uint64_t obj = t56_ld64(m, p30 + 0x18u);
        uint64_t fn  = t56_ld64(m, t56_ldp32(m, (uint32_t)obj) + 0x10u);
        c->x[0] = obj;
        t56_call(c, fn, 0x02c4edf4ull);

        uint64_t a0 = c->x[0];
        uint64_t a1 = t56_ld64(m, x19_32 + 8u);
        uint32_t hit;
#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = a0;
        c->x[1] = a1;
        t56_call(c, 0x02c4de10ull, 0x02c4edfcull);
        hit = (uint32_t)c->x[0];
#else
        hit = t56_inline_02c4de10(m, a0, a1);
#endif
        if ((hit & 1u) != 0u) {
            uint32_t p10_2 = t56_ldp32(m, x19_32 + 0x10u);
            uint32_t fl32  = t56_ld32(m, p10_2 + 8u);
            if ((fl32 & 8u) == 0u) {
                c->x[0] = x19;
                t56_call(c, 0x02c4ef40ull, 0x02c4ee18ull);
                uint64_t x20_res = c->x[0];

                uint64_t cur18 = t56_ld64(m, x19_32 + 0x18u);
                if (cur18 != 0ull) {
                    if (t56_ld64(m, (uint32_t)cur18 + 8u) == x20_res) {
                        w20 = 0u;
                        goto L_after_inner;
                    }
                    uint64_t fn30 = t56_ld64(m, t56_ldp32(m, (uint32_t)cur18) + 0x30u);
                    c->x[0] = cur18;
                    t56_call(c, fn30, 0x02c4ee3cull);

                    uint64_t cur18_b = t56_ld64(m, x19_32 + 0x18u);
                    uint64_t fn18    = t56_ld64(m, t56_ldp32(m, (uint32_t)cur18_b) + 0x18u);
                    c->x[0] = cur18_b;
                    t56_call(c, fn18, 0x02c4ee4cull);

                    t56_st64(m, x19_32 + 0x18u, 0ull);
                }
                if (x20_res != 0ull) {
                    c->x[0] = x19;
                    c->x[1] = x20_res;
                    c->x[2] = 0ull;
                    t56_call(c, 0x02c49b90ull, 0x02c4ee64ull);
                }
                w20 = 0u;
            }
        }
    }

L_after_inner:;
    uint64_t cur = t56_ld64(m, x19_32 + 0x18u);
    if (cur == 0ull) {
        c->x[0] = (uint64_t)(1u & w20);
        c->sp   = saved_sp;
        return;
    }

    uint64_t fn28 = t56_ld64(m, t56_ldp32(m, (uint32_t)cur) + 0x28u);
    c->x[0] = cur;
    t56_call(c, fn28, 0x02c4ee7cull);
    if ((c->x[0] & 1u) == 0u) {
        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }

    uint64_t cur2 = t56_ld64(m, x19_32 + 0x18u);
    uint64_t fn18 = t56_ld64(m, t56_ldp32(m, (uint32_t)cur2) + 0x18u);
    c->x[0] = cur2;
    t56_call(c, fn18, 0x02c4ee90ull);

    int32_t w8 = (int32_t)t56_ld32(m, x19_32 + 0x28u);
    t56_st64(m, x19_32 + 0x18u, 0ull);
    if (w8 >= 1) {
        w8 -= 1;
        t56_st32(m, x19_32 + 0x28u, (uint32_t)w8);
    }
    if (w8 == 0) {
        c->x[0] = (uint64_t)(1u & w20);
        c->sp   = saved_sp;
        return;
    }

    uint64_t fn20 = t56_ld64(m, t56_ldp32(m, x19_32) + 0x20u);
    c->x[0] = x19;
    t56_call(c, fn20, 0x02c4eebcull);
    if ((c->x[0] & 1u) == 0u) {
        c->x[0] = (uint64_t)(1u & w20);
        c->sp   = saved_sp;
        return;
    }

    uint64_t cur3   = t56_ld64(m, x19_32 + 0x18u);
    uint64_t fn28_2 = t56_ld64(m, t56_ldp32(m, (uint32_t)cur3) + 0x28u);
    c->x[0] = cur3;
    t56_call(c, fn28_2, 0x02c4eed0ull);
    c->x[0] = (uint64_t)((uint32_t)c->x[0] & w20);
    c->sp   = saved_sp;
}

// ============================================================================
// 6. 0x02c3d310 (163i): xlink2::AssetExecutor::calc (1.16% incl)
// ============================================================================
ACNH_HOT void hle_game_02c3d310(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t sp       = saved_sp - 0x80ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint64_t x19    = c->x[0];
    uint32_t x19_32 = (uint32_t)x19;
    int32_t  st     = (int32_t)t56_ld32(m, x19_32 + 0x30u);

    // 0x02c3d32c: cmp w8, #2; ccmp w8, #5, #4, ge; b.ne #0x2c3d340
    if (st < 2 || st == 5) {
        c->x[0] = 1ull;
        c->sp   = saved_sp;
        return;
    }

    uint32_t w8 = (uint32_t)st;
    if (w8 == 2u) {
        uint32_t p18 = t56_ldp32(m, x19_32 + 0x18u);
        float    s8  = t56_ldf32(m, p18 + 0x90u);
        uint32_t p28 = t56_ldp32(m, p18 + 0x28u);
        c->x[0]      = t56_ld64(m, p28 + 0x30u);
        t56_call_hle(c, hle_game_02c56a80, 0x02c56a80ull, 0x02c3d360ull);

        float s0 = t56_ldf32(m, x19_32 + 0x34u);
        float s9 = t56_ldf32(m, (uint32_t)c->x[0] + 0x88u);
        if (s0 <= 0.0f) {
            c->x[0] = x19;
            t56_call(c, 0x02c3d5a0ull, 0x02c3d380ull);
            if ((c->x[0] & 1u) == 0u) {
                c->x[0] = 2ull;
                c->sp   = saved_sp;
                return;
            }
            s0 = t56_ldf32(m, x19_32 + 0x34u);
            w8 = 3u;
            t56_st32(m, x19_32 + 0x30u, 3u);
        } else {
            w8 = t56_ld32(m, x19_32 + 0x30u);
        }
        float s1 = s8 * s9;
        s0       = s0 - s1;
        t56_stf32(m, x19_32 + 0x34u, s0);
    }

    if ((uint32_t)(w8 - 3u) <= 1u) {
        uint64_t p20 = t56_ld64(m, x19_32 + 0x20u);
        uint64_t res_c90;
#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = p20;
        t56_call(c, 0x02c40c90ull, 0x02c3d3b0ull);
        res_c90 = c->x[0];
#else
        res_c90 = t56_inline_02c40c90(m, p20);
#endif
        uint64_t x21 = t56_ld64(m, x19_32 + 0x20u);
        uint64_t x1  = t56_ld64(m, x19_32 + 0x28u);
        c->x[0] = res_c90;
        c->x[1] = x1;
        t56_call(c, 0x02c3baa0ull, 0x02c3d3b8ull);
        uint32_t w0_ret = (uint32_t)c->x[0];

        int8_t   b_d8 = (int8_t)t56_ld8(m, (uint32_t)x21 + 0xd8u);
        uint32_t w8_9c;
        if (b_d8 < 0) {
            uint32_t w20 = w0_ret;
            if (w20 == 1u) {
                uint64_t fn28 = t56_ld64(m, t56_ldp32(m, x19_32) + 0x28u);
                c->x[0] = x19;
                t56_call(c, fn28, 0x02c3d404ull);
                t56_st32(m, x19_32 + 0x30u, 5u);
            }
            w8_9c = t56_ld32(m, x19_32 + 0x9cu);
            if (w8_9c == 0u) {
                if (w20 == 3u) {
                    uint64_t fn18 = t56_ld64(m, t56_ldp32(m, x19_32) + 0x18u);
                    c->x[0] = x19;
                    t56_call(c, fn18, 0x02c3d560ull);
                    if ((c->x[0] & 1u) != 0u) {
                        uint64_t h;
#ifdef GAME_HOT_HLE_STANDALONE
                        c->x[0] = x19 + 0xa8ull;
                        t56_call(c, 0x028d4370ull, 0x02c3d56cull);
                        h = c->x[0];
#else
                        h = t56_inline_028d4370(m, x19 + 0xa8ull);
#endif
                        t56_st16(m, (uint32_t)h + 0x1au, 0u);
                    }
                    w8_9c = 2u;
                    t56_st32(m, x19_32 + 0x9cu, 2u);
                } else if (w20 == 2u) {
                    uint64_t fn28   = t56_ld64(m, t56_ldp32(m, x19_32) + 0x28u);
                    uint32_t old_30 = t56_ld32(m, x19_32 + 0x30u);
                    c->x[0] = x19;
                    t56_call(c, fn28, 0x02c3d438ull);
                    t56_st32(m, x19_32 + 0x30u, (old_30 == 4u) ? 5u : 3u);
                    t56_st32(m, x19_32 + 0x9cu, 1u);
                    goto L_after_4b0;
                } else {
                    w8_9c = 0u;
                }
            }
        } else {
            w8_9c = t56_ld32(m, x19_32 + 0x9cu);
            if (w8_9c == 2u) {
                uint64_t fn18 = t56_ld64(m, t56_ldp32(m, x19_32) + 0x18u);
                c->x[0] = x19;
                t56_call(c, fn18, 0x02c3d468ull);
                if ((c->x[0] & 1u) != 0u) {
                    uint64_t h;
#ifdef GAME_HOT_HLE_STANDALONE
                    c->x[0] = x19 + 0xa8ull;
                    t56_call(c, 0x028d4370ull, 0x02c3d474ull);
                    h = c->x[0];
#else
                    h = t56_inline_028d4370(m, x19 + 0xa8ull);
#endif
                    t56_st16(m, (uint32_t)h + 0x1au, 0x0101u);
                }
                w8_9c = 0u;
                t56_st32(m, x19_32 + 0x9cu, 0u);
            } else if (w8_9c == 1u) {
                c->x[0] = x19;
                t56_call(c, 0x02c3d5a0ull, 0x02c3d3dcull);
                if ((c->x[0] & 1u) == 0u) {
                    c->x[0] = 2ull;
                    c->sp   = saved_sp;
                    return;
                }
                w8_9c = 0u;
                t56_st32(m, x19_32 + 0x9cu, 0u);
            }
        }

        uint32_t cur_30 = t56_ld32(m, x19_32 + 0x30u);
        if (cur_30 == 4u || w8_9c == 0u) {
            uint64_t fn18 = t56_ld64(m, t56_ldp32(m, x19_32) + 0x18u);
            c->x[0] = x19;
            t56_call(c, fn18, 0x02c3d4a4ull);
            if ((c->x[0] & 1u) == 0u) {
                t56_st32(m, x19_32 + 0x30u, 5u);
            }
        }
    }

L_after_4b0:
    c->x[0] = x19;
    t56_call(c, 0x02c3dac0ull, 0x02c3d4b8ull);

    uint32_t g_ptr = t56_ldp32(m, 0x042d0f60u);
    uint32_t g_obj = t56_ldp32(m, g_ptr);
    uint64_t cb1   = t56_ld64(m, g_obj + 0x9a0u);
    uint64_t x20   = t56_ld64(m, x19_32 + 0x20u);

    if (cb1 != 0ull) {
        t56_st64(m, sp32 + 0x18u, t56_ld64(m, x19_32 + 0x28u));
        t56_st64(m, sp32 + 0x20u, x20);
        t56_st64(m, sp32 + 0x28u, x19 + 0xa8ull);
        t56_st64(m, sp32 + 0x30u, x19);
        t56_st64(m, sp32 + 0x38u, t56_ld64(m, x19_32 + 0x18u));
        uint64_t fn48 = t56_ld64(m, t56_ldp32(m, (uint32_t)cb1) + 0x48u);
        c->x[0] = cb1;
        c->x[1] = sp + 8ull;
        t56_call(c, fn48, 0x02c3d4f8ull);
    }

    uint64_t cb2 = t56_ld64(m, (uint32_t)x20 + 0xf8u);
    if (cb2 != 0ull) {
        t56_st64(m, sp32 + 0x18u, t56_ld64(m, x19_32 + 0x28u));
        t56_st64(m, sp32 + 0x20u, x20);
        t56_st64(m, sp32 + 0x28u, x19 + 0xa8ull);
        t56_st64(m, sp32 + 0x30u, x19);
        t56_st64(m, sp32 + 0x38u, t56_ld64(m, x19_32 + 0x18u));
        uint64_t fn48 = t56_ld64(m, t56_ldp32(m, (uint32_t)cb2) + 0x48u);
        c->x[0] = cb2;
        c->x[1] = sp + 8ull;
        t56_call(c, fn48, 0x02c3d528ull);
    }

    uint32_t final_st = t56_ld32(m, x19_32 + 0x30u);
    t56_st8(m, x19_32 + 0xa0u, 0u);
    c->x[0] = (final_st == 5u) ? 1ull : 0ull;
    c->sp   = saved_sp;
}

// ============================================================================
// 7. 0x02f5fc50 (134i): PhiveCloth::calcRelativeMtx (0.37% self; 0-ULP fmaf)
// ============================================================================
ACNH_ALWAYS_INLINE void t56_mtx34_mul_exact(uint8_t *m, uint32_t dst_va,
                                            uint32_t a_va, uint32_t b_va) {
    float a[3][4];
    float b[3][4];
    for (int r = 0; r < 3; r++) {
        for (int k = 0; k < 4; k++) {
            a[r][k] = t56_ldf32(m, a_va + (uint32_t)((r * 4 + k) * 4));
            b[r][k] = t56_ldf32(m, b_va + (uint32_t)((r * 4 + k) * 4));
        }
    }
    // Exact ARM64 NEON sequence: fmul -> fmla -> fmla -> fadd({0,0,0,a[r][3]}, acc)
    for (int r = 0; r < 3; r++) {
        float a0 = a[r][0];
        float a1 = a[r][1];
        float a2 = a[r][2];
        float a3 = a[r][3];
        for (int k = 0; k < 4; k++) {
            float acc = b[0][k] * a0;
            acc       = fmaf(b[1][k], a1, acc);
            acc       = fmaf(b[2][k], a2, acc);
            float t   = (k == 3) ? a3 : 0.0f;
            t56_stf32(m, dst_va + (uint32_t)((r * 4 + k) * 4), t + acc);
        }
    }
}

ACNH_HOT void hle_game_02f5fc50(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t sp       = saved_sp - 0x90ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint64_t x20    = c->x[0];
    uint64_t x19    = c->x[1];
    uint32_t x19_32 = (uint32_t)x19;
    uint64_t x2     = c->x[2];
    uint32_t id_va  = t56_ldp32(m, 0x042d17b0u);

    // [sp + 0x30 .. 0x60) = identity matrix from *[0x042d17b0]
    memcpy(m + sp32 + 0x30u, m + id_va, 48u);

    if (x2 != 0ull) {
        uint64_t p50 = t56_ld64(m, (uint32_t)x2 + 0x50u);
        if (p50 == 0ull) {
            c->x[0] = 0ull;
            c->sp   = saved_sp;
            return;
        }
        uint64_t p28 = t56_ld64(m, (uint32_t)p50 + 0x28u);
        if (p28 == 0ull) {
            c->x[0] = 0ull;
            c->sp   = saved_sp;
            return;
        }
        uint32_t p38 = t56_ldp32(m, (uint32_t)p28 + 0x38u);
        uint32_t p00 = t56_ldp32(m, p38);
        uint64_t obj = t56_ld64(m, p00);
        uint64_t fn  = t56_ld64(m, t56_ldp32(m, (uint32_t)obj) + 0x70u);
        c->x[0] = obj;
        c->x[1] = sp;
        c->x[2] = 0ull;
        t56_call(c, fn, 0x02f5fcc0ull);

        // Pass return x0 directly into 0x02f63040(ret_x0, sp + 0x30, sp, 1)
        c->x[1] = sp + 0x30ull;
        c->x[2] = sp;
        c->x[3] = 1ull;
        t56_call(c, 0x02f63040ull, 0x02f5fcd0ull);
    }

    // [sp + 0x00 .. 0x30) = identity matrix from *[0x042d17b0]
    memcpy(m + sp32, m + id_va, 48u);

    uint64_t s50 = t56_ld64(m, (uint32_t)x20 + 0x50u);
    if (s50 == 0ull) {
        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }
    uint64_t s28 = t56_ld64(m, (uint32_t)s50 + 0x28u);
    if (s28 == 0ull) {
        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }

    uint32_t s38 = t56_ldp32(m, (uint32_t)s28 + 0x38u);
    uint32_t s00 = t56_ldp32(m, s38);
    uint64_t obj = t56_ld64(m, s00);
    uint64_t fn  = t56_ld64(m, t56_ldp32(m, (uint32_t)obj) + 0x70u);
    c->x[0] = obj;
    c->x[1] = sp;
    c->x[2] = 0ull;
    t56_call(c, fn, 0x02f5fd18ull);

    // First 3x4 affine multiply: [sp] = [sp + 0x30] * [sp]
    t56_mtx34_mul_exact(m, sp32, sp32 + 0x30u, sp32);

    // Pass return x0 from vt[+0x70] directly into 0x02f63040(ret_x0, x19, sp, 1)
    c->x[1] = x19;
    c->x[2] = sp;
    c->x[3] = 1ull;
    t56_call(c, 0x02f63040ull, 0x02f5fd94ull);

    if ((c->x[0] & 1u) != 0u) {
        // Second 3x4 affine multiply: [x19] = [x19] * [sp + 0x30]
        t56_mtx34_mul_exact(m, x19_32, x19_32, sp32 + 0x30u);
    } else {
        memcpy(m + x19_32, m + sp32 + 0x30u, 48u);
    }

    c->x[0] = 1ull;
    c->sp   = saved_sp;
}

// ============================================================================
// 8. 0x01718f90 (138i): WaterModel::draw (0.25% self; NO_DIRECT_CALL)
// ============================================================================
ACNH_HOT void hle_game_01718f90(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t sp       = saved_sp - 0x80ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint64_t x19    = c->x[0];
    uint32_t x19_32 = (uint32_t)x19;
    uint32_t x1_32  = (uint32_t)c->x[1];

    uint32_t p10 = t56_ldp32(m, x1_32 + 0x10u);
    uint64_t x21 = t56_ld64(m, p10 + 8u);
    uint32_t p00 = t56_ldp32(m, x1_32);
    uint64_t ctx = t56_ld64(m, p00 + 0x18u);
    t56_st64(m, sp32 + 0x10u, ctx);

    uint32_t guard_va = t56_ldp32(m, 0x042e7888u);
    if ((t56_ldarb(m, guard_va) & 1u) == 0u) {
        c->x[0] = t56_ld64(m, 0x042e7888u);
        t56_call(c, 0x0320e3e0ull, 0x01719188ull);
        if ((uint32_t)c->x[0] != 0u) {
            t56_call(c, 0x01719f10ull, 0x01719190ull);
            uint64_t name_arg = t56_ld64(m, (uint32_t)c->x[0]);
            c->x[0] = t56_ld64(m, 0x042e78a0u);
            c->x[1] = 0x039758ccull;
            c->x[2] = name_arg;
            t56_call(c, 0x010568c0ull, 0x017191a8ull);
            c->x[0] = t56_ld64(m, 0x042e7888u);
            t56_call(c, 0x0320e3f0ull, 0x017191b4ull);
        }
    }

    c->x[0] = t56_ld64(m, x19_32 + 0x760u);
    t56_call(c, 0x032022c0ull, 0x01718fe0ull);

    int32_t n_outer = (int32_t)t56_ld32(m, x19_32 + 0x650u);
    if (n_outer >= 1) {
        uint64_t x22 = x19 + 0x660ull;
        t56_st64(m, sp32 + 8u, x21 + 0xa0ull);
        int64_t x26 = 0;
        do {
            uint32_t w9  = t56_ld32(m, x19_32 + 0x700u);
            uint32_t w10 = t56_ld32(m, x19_32 + 0x6f0u);
            uint32_t n_in = (w10 < w9) ? w10 : w9;
            if (n_in != 0u) {
                uint64_t arr = t56_ld64(m, x19_32 + 0x6f8u);
                uint64_t cur = arr + 0x1cull;
                uint32_t w23 = 1u;
                for (uint64_t x28 = 0ull; x28 != (uint64_t)n_in; x28++, cur += 0x28ull) {
                    if (t56_ld32(m, (uint32_t)cur - 4u) != 0u) continue;
                    if ((uint64_t)x26 != (uint64_t)t56_ld32(m, (uint32_t)cur)) continue;

                    uint32_t w8_b = (uint32_t)t56_ld8(m, x19_32 + 0x699u);
                    uint32_t w9_h = (uint32_t)t56_ld16(m, x19_32 + 0x69au);
                    uint32_t w24  = w9_h * w8_b + (uint32_t)x28;

                    uint64_t fn1      = t56_ld64(m, t56_ldp32(m, x19_32 + 0x660u) + 0x20u);
                    uint64_t x20_base = t56_ld64(m, x19_32 + 0x6d0u);
                    uint32_t w25_sz   = t56_ld32(m, x19_32 + 0x690u);
                    c->x[0] = x22;
                    t56_call(c, fn1, 0x0171905cull);
                    uint32_t w25_up = (w25_sz + (uint32_t)c->x[0]) - 1u;

                    uint64_t fn2 = t56_ld64(m, t56_ldp32(m, x19_32 + 0x660u) + 0x20u);
                    c->x[0] = x22;
                    t56_call(c, fn2, 0x01719074ull);
                    uint32_t stride = w25_up & (0u - (uint32_t)c->x[0]);

                    uint64_t gpu_va = (uint64_t)w24 * (uint64_t)stride + x20_base;
                    t56_st64(m, sp32 + 0x18u, gpu_va);

                    c->x[0] = x22;
                    c->x[1] = t56_ld64(m, sp32 + 0x10u);
                    c->x[2] = sp + 0x18ull;
                    c->x[3] = t56_ld64(m, sp32 + 8u);
                    c->x[4] = 0ull;
                    c->x[5] = (uint64_t)t56_ld32(m, x19_32 + 0x690u);
                    t56_call_hle(c, hle_game_01661000, 0x01661000ull, 0x0171909cull);

                    if ((w23 & 1u) != 0u) {
                        uint64_t base9 = t56_ld64(m, x19_32 + 0x658u);
                        uint32_t cnt8  = t56_ld32(m, x19_32 + 0x650u);
                        uint64_t elem  = ((uint64_t)x26 < (uint64_t)cnt8)
                                         ? (base9 + (uint64_t)x26 * 0x418ull)
                                         : base9;
                        uint32_t idx9  = t56_ld32(m, (uint32_t)elem + 0x404u);
                        c->x[0] = elem + (uint64_t)idx9 * 0x1e0ull + 0x20ull;
                        c->x[1] = t56_ld64(m, sp32 + 0x10u);
                        t56_call(c, 0x029db560ull, 0x017190d0ull);
                    }

                    uint64_t base9 = t56_ld64(m, x19_32 + 0x658u);
                    uint32_t cnt8  = t56_ld32(m, x19_32 + 0x650u);
                    uint64_t elem  = ((uint64_t)x26 < (uint64_t)cnt8)
                                     ? (base9 + (uint64_t)x26 * 0x418ull)
                                     : base9;
                    uint64_t x20_m = t56_ld64(m, (uint32_t)elem + 0x3f8u);
                    uint32_t cnt   = t56_ld32(m, (uint32_t)x20_m + 0x28u);
                    if (cnt == 0u) {
                        w23 = 0u;
                        continue;
                    }
                    uint32_t ctx32    = t56_ldp32(m, sp32 + 0x10u);
                    uint64_t x25_cb   = t56_ld64(m, ctx32 + 0xc0u);
                    uint32_t w24_prim = t56_ld32(m, (uint32_t)x20_m + 0x0cu);

                    c->x[0] = x20_m + 0x30ull;
                    T56_CALL_NVN(c, 0x042e7890u, nvnBufferGetAddress, 0x01719114ull);
                    uint64_t ib_addr = c->x[0];

                    uint32_t idx_ty = t56_ld32(m, (uint32_t)x20_m + 8u);
                    c->x[0] = x25_cb;
                    c->x[1] = (uint64_t)w24_prim;
                    c->x[2] = (uint64_t)idx_ty;
                    c->x[3] = (uint64_t)cnt;
                    c->x[4] = ib_addr;
                    T56_CALL_NVN(c, 0x042e7898u, nvnCommandBufferDrawElements, 0x01719138ull);
                    w23 = 0u;
                }
                n_outer = (int32_t)t56_ld32(m, x19_32 + 0x650u);
            }
            x26++;
        } while (x26 < (int64_t)n_outer);
    }

    c->sp = saved_sp;
}

// ============================================================================
// 9. 0x01805be0 (142i): NpcActor::updateStopAnimFlag (p1prof 4/f)
// ============================================================================
ACNH_HOT void hle_game_01805be0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t sp       = saved_sp - 0x60ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint64_t x19    = c->x[0];
    uint32_t x19_32 = (uint32_t)x19;

    c->x[0] = x19;
    t56_call(c, 0x01805e20ull, 0x01805c04ull);

    uint32_t w20 = 0u;
    if ((t56_ld8(m, x19_32 + 0x8f8u) & 1u) != 0u) {
        t56_call(c, 0x017c9ac0ull, 0x01805c18ull);
        w20 = (uint32_t)c->x[0];
    }

    uint32_t p48 = t56_ldp32(m, x19_32 + 0x48u);
    uint64_t p68 = t56_ld64(m, p48 + 0x68u);
    float    s0;
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = p68;
    t56_call(c, 0x0102e570ull, 0x01805c28ull);
    s0 = t56_v_getf32(&c->v[0]);
#else
    // Verified 2-insn pure leaf: 0x0102e570 = ldr s0, [x0, #0x2a0]; ret
    s0 = t56_ldf32(m, (uint32_t)p68 + 0x2a0u);
#endif

    float s1 = t56_ldf32(m, x19_32 + 0x9f8u) * t56_ldf32(m, 0x039d5ed0u);
    if (!(s0 > s1)) {
        w20 = 0u;
    } else {
        w20 &= 1u;
    }

    c->x[0] = x19;
    c->x[1] = 0ull;
    t56_call_hle(c, hle_game_01046e10, 0x01046e10ull, 0x01805c50ull);
    uint64_t x21 = c->x[0];

    uint64_t vt_ss   = t56_ld64(m, 0x042d0668u) + 0x10ull;
    uint64_t x24_str = 0x03992105ull; // "_Stop"
    t56_st64(m, sp32 + 0u, vt_ss);
    t56_st64(m, sp32 + 8u, x24_str);

    uint64_t fn_term = t56_ld64(m, t56_ldp32(m, (uint32_t)x21) + 0x18u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(fn_term != 0x010019c0ull, 0)) {
        c->x[0] = x21;
        t56_call(c, fn_term, 0x01805c78ull);
    }
#else
    c->x[0] = x21;
    t56_call(c, fn_term, 0x01805c78ull);
#endif

    uint8_t  w22 = t56_ld8(m, t56_ldp32(m, 0x042d0660u));
    uint64_t x23 = t56_ld64(m, (uint32_t)x21 + 8u);

    // Exact 3-way unrolled length scan of x23 up to 0x80000
    uint32_t len1 = 0u;
    {
        uint64_t x8 = 0ull;
        uint64_t x9 = 2ull;
        for (;;) {
            uint32_t p = (uint32_t)(x23 + x9);
            if (m[p - 2u] == w22) { len1 = (uint32_t)x8;        break; }
            if (m[p - 1u] == w22) { len1 = (uint32_t)(x8 + 1u); break; }
            if (m[p]      == w22) { len1 = (uint32_t)x9;        break; }
            x8 += 3ull;
            uint64_t done = x9 >> 19;
            x9 += 3ull;
            if (done != 0ull) {
                len1 = 0u;
                break;
            }
        }
    }

    // Exact 2-way unrolled length scan of x24_str up to 0x80000
    uint32_t len2 = 0u;
    {
        uint64_t x9 = 0ull;
        if (m[(uint32_t)x24_str] != w22) {
            for (;;) {
                if ((x9 >> 19) != 0ull) {
                    len2 = 0u;
                    break;
                }
                if (m[(uint32_t)(x24_str + x9 + 1ull)] == w22) {
                    len2 = (uint32_t)(x9 + 1ull);
                    break;
                }
                x9 += 2ull;
                if (m[(uint32_t)(x24_str + x9)] == w22) {
                    len2 = (uint32_t)x9;
                    break;
                }
            }
        }
    }

    int32_t w26 = (int32_t)(len1 - len2);
    if (w26 >= 0) {
        int32_t w25 = ((int32_t)len2 < 0x80000) ? (int32_t)len2 : 0x80000;
        bool call_5b10 = false;
        if ((int32_t)len2 < 1) {
            call_5b10 = true;
        } else {
#ifdef GAME_HOT_HLE_STANDALONE
            c->x[0] = sp;
            t56_call(c, 0x010019c0ull, 0x01805d70ull);
#endif
            uint64_t needle = t56_ld64(m, sp32 + 8u);
            if (x23 == needle) {
                call_5b10 = true;
            } else {
                int64_t x24_idx = 0;
                int64_t x25_lim = (int64_t)w25;
                int64_t x26_max = (int64_t)w26;
                for (;;) {
                    uint64_t k = 0ull;
                    bool matched = true;
                    for (;;) {
                        uint8_t c1 = m[(uint32_t)(x23 + k)];
                        uint8_t c2 = m[(uint32_t)(needle + k)];
                        if (c1 != c2) {
                            matched = false;
                            break;
                        }
                        if (c1 == w22) break;
                        k++;
                        if (k >= (uint64_t)x25_lim) break;
                    }
                    if (matched) {
                        if ((uint32_t)x24_idx != 0xffffffffu) {
                            call_5b10 = true;
                        }
                        break;
                    }
                    if (x24_idx >= x26_max) {
                        break;
                    }
                    uint64_t base_s = t56_ld64(m, (uint32_t)x21 + 8u);
                    uint32_t sp_vt  = t56_ldp32(m, sp32);
                    x24_idx++;
                    x23 = base_s + (uint64_t)x24_idx;
                    uint64_t sp_fn = t56_ld64(m, sp_vt + 0x18u);
#ifndef GAME_HOT_HLE_STANDALONE
                    if (__builtin_expect(sp_fn != 0x010019c0ull, 0)) {
                        c->x[0] = sp;
                        t56_call(c, sp_fn, 0x01805dd8ull);
                    }
#else
                    c->x[0] = sp;
                    t56_call(c, sp_fn, 0x01805dd8ull);
#endif
                    needle = t56_ld64(m, sp32 + 8u);
                    if (x23 == needle) {
                        if ((uint32_t)x24_idx != 0xffffffffu) {
                            call_5b10 = true;
                        }
                        break;
                    }
                }
            }
        }
        if (call_5b10) {
            c->x[0] = x19;
            c->x[1] = (uint64_t)w20;
            t56_call(c, 0x01805b10ull, 0x01805df8ull);
        }
    }

    t56_st8(m, x19_32 + 0x9e8u, (uint8_t)w20);
    c->sp = saved_sp;
}

// ============================================================================
// 10. 0x029d0770 (39i): agl::RenderBuffer::bindWrapper (0.54% leaf)
// ============================================================================
ACNH_HOT void hle_game_029d0770(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    c->sp             = saved_sp - 0x20ull;

    uint64_t x19 = c->x[0];
    uint64_t x20 = c->x[1];

    uint32_t guard_va = t56_ldp32(m, 0x04319ad8u);
    if ((t56_ldarb(m, guard_va) & 1u) == 0u) {
        c->x[0] = t56_ld64(m, 0x04319ad8u);
        t56_call(c, 0x0320e3e0ull, 0x029d07c8ull);
        if ((uint32_t)c->x[0] != 0u) {
            uint64_t rtti_vt   = t56_ld64(m, 0x04319ae8u) + 0x10ull;
            uint32_t rtti_slot = t56_ldp32(m, 0x04319ae0u);
            t56_st64(m, rtti_slot, rtti_vt);
            c->x[0] = t56_ld64(m, 0x04319ad8u);
            t56_call(c, 0x0320e3f0ull, 0x029d07f0ull);
        }
    }

    uint64_t arg1 = 0ull;
    if (x20 != 0ull) {
        uint64_t fn0 = t56_ld64(m, t56_ldp32(m, (uint32_t)x20));
        c->x[0] = x20;
        c->x[1] = t56_ld64(m, 0x04319ae0u);
        t56_call(c, fn0, 0x029d07b0ull);
        if ((c->x[0] & 1u) != 0u) {
            arg1 = x20;
        }
    }

    c->sp   = saved_sp;
    c->x[0] = x19;
    c->x[1] = arg1;
    c->x[2] = 0ull;
    t56_tailcall_hle(c, hle_game_029d03f0, 0x029d03f0ull);
}

// ============================================================================
// 11. 0x028d3ad0 (126i): nn::vfx::System::DrawEmitter (1.24% incl; 9-arg ABI)
// ============================================================================
ACNH_HOT void hle_game_028d3ad0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t sp       = saved_sp - 0x80ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint64_t x24    = c->x[0];
    uint64_t x21    = c->x[1];
    uint64_t x22    = c->x[2];
    uint32_t x22_32 = (uint32_t)x22;
    uint32_t w3     = (uint32_t)c->x[3];
    uint32_t w23    = (uint32_t)c->x[4];
    uint64_t x20    = c->x[5];
    uint64_t x19    = c->x[6];
    uint64_t x7     = c->x[7];

    uint64_t p98 = t56_ld64(m, x22_32 + 0x98u);
    uint32_t pa0 = t56_ldp32(m, x22_32 + 0xa0u);

    uint32_t w9_skip = 1u;
    if (t56_ld8(m, pa0 + 0x790u) != 0u && t56_ld8(m, x22_32 + 2u) != 0u) {
        float s0 = t56_ldf32(m, x22_32 + 0x6cu);
        if (s0 > 0.0f) {
            int32_t cnt28 = (int32_t)t56_ld32(m, x22_32 + 0x28u);
            if (cnt28 > 0) {
                w9_skip = 0u;
            } else if (cnt28 == 0) {
                uint32_t p240 = t56_ldp32(m, x22_32 + 0x240u);
                uint32_t v340 = t56_ld32(m, p240 + 0x340u);
                if ((uint32_t)(v340 - 1u) < 3u) {
                    w9_skip = 0u;
                }
            }
        }
    }

    uint32_t sh12 = t56_ld32(m, x22_32 + 0x490u);
    uint32_t w12  = 1u << (sh12 & 31u);
    uint32_t p280 = t56_ldp32(m, (uint32_t)x24 + 0x280u);
    uint32_t tbl  = t56_ldp32(m, p280 + 0x130u);
    uint32_t w10  = t56_ld32(m, x22_32 + 0x40u);
    uint32_t w11  = t56_ld32(m, (uint32_t)x19 + 0x10u);

    uint64_t x13_res = 0ull;
    for (uint32_t idx = 0u; idx < 8u; idx++) {
        if ((t56_ld32(m, tbl + idx * 4u) & w12) != 0u) {
            x13_res = t56_ld64(m, tbl + 0x20u + idx * 8u);
            break;
        }
    }

    // Unconditionally store matched table entry to [x22 + 0x488]
    t56_st64(m, x22_32 + 0x488u, x13_res);

    if (p98 == 0ull || w9_skip != 0u || (w11 & w10) == 0u || (w12 & w3) == 0u) {
        c->sp = saved_sp;
        return;
    }

    if (x7 != 0ull) {
        t56_st64(m, sp32 + 0u, x22);
        t56_st64(m, sp32 + 8u, x20);
        c->x[0] = sp;
        t56_call(c, x7, 0x028d3c48ull);
        if ((c->x[0] & 1u) == 0u) {
            c->sp = saved_sp;
            return;
        }
    }

    // 9th arg on caller stack at [x29 + 0x10] = [saved_sp + 0x00]
    uint64_t custom_cb = t56_ld64(m, (uint32_t)saved_sp);
    if (custom_cb != 0ull) {
        uint64_t x9_28  = t56_ld64(m, (uint32_t)x24 + 0x28u);
        uint32_t w10_14 = t56_ld32(m, (uint32_t)x19 + 0x14u);
        uint32_t w11_38 = t56_ld32(m, (uint32_t)x24 + 0x38u);
        t56_st64(m, sp32 + 0x00u, x21);
        t56_st64(m, sp32 + 0x08u, x9_28);
        t56_st64(m, sp32 + 0x10u, 0ull);
        t56_st64(m, sp32 + 0x18u, x22);
        t56_st8 (m, sp32 + 0x20u, 0u);
        t56_st32(m, sp32 + 0x24u, w10_14);
        t56_st64(m, sp32 + 0x28u, x20);
        t56_st32(m, sp32 + 0x30u, w11_38);
        t56_st8 (m, sp32 + 0x34u, (uint8_t)(w23 & 1u));
        t56_st64(m, sp32 + 0x38u, x19);
        c->x[0] = sp;
        t56_call(c, custom_cb, 0x028d3c8cull);
    } else {
        c->x[0] = x22;
        c->x[1] = x21;
        c->x[2] = (uint64_t)(w23 & 1u);
        c->x[3] = x20;
        c->x[4] = x19;
        t56_call(c, 0x028cff70ull, 0x028d3ca8ull);
    }

    c->sp = saved_sp;
}

// ============================================================================
// 12. 0x028d3cd0 (112i): nn::vfx::System::DrawEmitterSet (1.14% incl; 3x direct 028d3ad0)
// ============================================================================
ACNH_HOT void hle_game_028d3cd0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t sp       = saved_sp - 0x70ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint64_t x22    = c->x[0];
    uint32_t x22_32 = (uint32_t)x22;
    uint64_t x26    = c->x[1];
    uint32_t w25    = (uint32_t)c->x[2];
    uint32_t w24    = (uint32_t)c->x[3];
    uint64_t x23    = c->x[4];
    uint64_t x21    = c->x[5];
    uint64_t x20    = c->x[6];
    uint64_t x19    = c->x[7];

    uint32_t p248 = t56_ldp32(m, x22_32 + 0x248u);
    if (t56_ld8(m, p248 + 0x28u) == 0u) {
        if (t56_ld32(m, x22_32 + 0x24u) == 0x3fu) {
            c->sp = saved_sp;
            return;
        }
    }

    uint64_t em = t56_ld64(m, x22_32 + 0x160u);
    while (em != 0ull) {
        t56_st64(m, sp32 + 8u, em);

        // Pass 1: children with [res->p10 + 0x829] == 1
        if (t56_ld8(m, (uint32_t)em + 4u) != 0u) {
            uint32_t p240 = t56_ldp32(m, (uint32_t)em + 0x240u);
            int32_t  n_ch = (int32_t)t56_ld32(m, p240 + 0x88u);
            if (n_ch >= 1) {
                int64_t x28 = 0;
                do {
                    uint32_t c_res = t56_ldp32(m, p240 + 0x90u + (uint32_t)x28 * 8u);
                    uint32_t c_p10 = t56_ldp32(m, c_res + 0x10u);
                    if (t56_ld8(m, c_p10 + 0x829u) == 1u) {
                        uint64_t sub = t56_ld64(m, (uint32_t)em + 0x4d8u + (uint32_t)x28 * 8u);
                        if (sub != 0ull) {
                            do {
                                uint64_t sub_next = t56_ld64(m, (uint32_t)sub + 0x80u);
                                t56_st64(m, sp32, x19);
                                c->x[0] = x22;
                                c->x[1] = x26;
                                c->x[2] = sub;
                                c->x[3] = (uint64_t)w25;
                                c->x[4] = (uint64_t)(w24 & 1u);
                                c->x[5] = x23;
                                c->x[6] = x21;
                                c->x[7] = x20;
                                t56_call_hle(c, hle_game_028d3ad0, 0x028d3ad0ull, 0x028d3d9cull);
                                sub = sub_next;
                            } while (sub != 0ull);
                            em   = t56_ld64(m, sp32 + 8u);
                            p240 = t56_ldp32(m, (uint32_t)em + 0x240u);
                        }
                    }
                    int64_t cnt_now = (int64_t)(int32_t)t56_ld32(m, p240 + 0x88u);
                    x28++;
                    if (x28 >= cnt_now) break;
                } while (1);
            }
        }

        // Pass 2: parent emitter itself
        t56_st64(m, sp32, x19);
        c->x[0] = x22;
        c->x[1] = x26;
        c->x[2] = em;
        c->x[3] = (uint64_t)w25;
        c->x[4] = (uint64_t)(w24 & 1u);
        c->x[5] = x23;
        c->x[6] = x21;
        c->x[7] = x20;
        t56_call_hle(c, hle_game_028d3ad0, 0x028d3ad0ull, 0x028d3de4ull);

        // Pass 3: children with [res->p10 + 0x829] == 0
        if (t56_ld8(m, (uint32_t)em + 4u) != 0u) {
            uint32_t p240 = t56_ldp32(m, (uint32_t)em + 0x240u);
            int32_t  n_ch = (int32_t)t56_ld32(m, p240 + 0x88u);
            if (n_ch >= 1) {
                int64_t x28 = 0;
                do {
                    uint32_t c_res = t56_ldp32(m, p240 + 0x90u + (uint32_t)x28 * 8u);
                    uint32_t c_p10 = t56_ldp32(m, c_res + 0x10u);
                    if (t56_ld8(m, c_p10 + 0x829u) == 0u) {
                        uint64_t sub = t56_ld64(m, (uint32_t)em + 0x4d8u + (uint32_t)x28 * 8u);
                        if (sub != 0ull) {
                            do {
                                uint64_t sub_next = t56_ld64(m, (uint32_t)sub + 0x80u);
                                t56_st64(m, sp32, x19);
                                c->x[0] = x22;
                                c->x[1] = x26;
                                c->x[2] = sub;
                                c->x[3] = (uint64_t)w25;
                                c->x[4] = (uint64_t)(w24 & 1u);
                                c->x[5] = x23;
                                c->x[6] = x21;
                                c->x[7] = x20;
                                t56_call_hle(c, hle_game_028d3ad0, 0x028d3ad0ull, 0x028d3e48ull);
                                sub = sub_next;
                            } while (sub != 0ull);
                            em   = t56_ld64(m, sp32 + 8u);
                            p240 = t56_ldp32(m, (uint32_t)em + 0x240u);
                        }
                    }
                    int64_t cnt_now = (int64_t)(int32_t)t56_ld32(m, p240 + 0x88u);
                    x28++;
                    if (x28 >= cnt_now) break;
                } while (1);
            }
        }

        em = t56_ld64(m, (uint32_t)em + 0x80u);
    }

    c->sp = saved_sp;
}

// ============================================================================
// 13. 0x028f0a60 (101i): nn::vfx::System::DrawSortBuffer (direct C hle_game_028d3cd0)
// ============================================================================
ACNH_HOT void hle_game_028f0a60(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t sp       = saved_sp - 0x80ull;
    c->sp             = sp;

    uint64_t x21      = c->x[0];
    uint32_t x21_32   = (uint32_t)x21;
    int32_t  w23      = (int32_t)(uint32_t)c->x[1];
    int64_t  x24      = (int64_t)w23;
    uint64_t x20      = c->x[2];
    uint32_t w25      = (uint32_t)c->x[3];
    uint64_t x19      = c->x[4];

    uint64_t orig_x10 = t56_ld64(m, x21_32 + 0x1c8u);
    uint64_t slot_va  = orig_x10 + (uint64_t)(x24 * 0x7d8ll);
    uint32_t slot32   = (uint32_t)slot_va;
    int64_t  cnt      = (int64_t)(int32_t)t56_ld32(m, slot32 + 0x7d0u);

    if ((uint32_t)cnt == 0u) {
        t56_st32(m, slot32 + 4u, 0u);
        c->sp = saved_sp;
        return;
    }

    uint32_t cnt_va    = slot32 + 0x7d0u;
    uint64_t arr_begin = t56_ld64(m, slot32 + 0x7c8u);
    uint64_t arr_end   = arr_begin + ((uint64_t)cnt << 4);
    c->x[0] = arr_begin;
    c->x[1] = arr_end;
    c->x[2] = sp + 0x18ull;
    t56_call(c, 0x028f1930ull, 0x028f0accull);

    int32_t  lim    = (int32_t)t56_ld32(m, x21_32 + 0x1c0u);
    uint64_t x23_vp = 0ull;
    if (lim > w23) {
        uint64_t off_slot = (uint64_t)(x24 * 0x7d8ll);
        uint64_t off_vp   = (uint64_t)(x24 * 0x30ll);

        uint32_t s0 = (uint32_t)(t56_ld64(m, x21_32 + 0x1c8u) + off_slot);
        uint32_t d0 = (uint32_t)(t56_ld64(m, x21_32 + 0x1d0u) + off_vp);
        t56_st32(m, d0 + 0x10u, t56_ld32(m, s0 + 0x000u));

        uint32_t s1 = (uint32_t)(t56_ld64(m, x21_32 + 0x1c8u) + off_slot);
        uint32_t d1 = (uint32_t)(t56_ld64(m, x21_32 + 0x1d0u) + off_vp);
        t56_st32(m, d1 + 0x14u, t56_ld32(m, s1 + 0x008u));

        uint32_t s2 = (uint32_t)(t56_ld64(m, x21_32 + 0x1c8u) + off_slot);
        uint32_t d2 = (uint32_t)(t56_ld64(m, x21_32 + 0x1d0u) + off_vp);
        t56_st64(m, d2 + 0x18u, t56_ld64(m, s2 + 0x7a8u));

        uint32_t s3 = (uint32_t)(t56_ld64(m, x21_32 + 0x1c8u) + off_slot);
        uint32_t d3 = (uint32_t)(t56_ld64(m, x21_32 + 0x1d0u) + off_vp);
        t56_st64(m, d3 + 0x20u, t56_ld64(m, s3 + 0x7b0u));

        x23_vp = t56_ld64(m, x21_32 + 0x1d0u) + off_vp;
    }

    int32_t n_draw = (int32_t)t56_ld32(m, cnt_va);
    if (n_draw >= 1) {
        uint32_t w22_fl = w25 & 1u;
        uint32_t m4_va  = slot32 + 4u;
        uint32_t ap_va  = slot32 + 0x7c8u;
        int64_t  x27    = 0;
        uint64_t x28    = 0ull;
        do {
            uint32_t arr_base = t56_ldp32(m, ap_va);
            c->x[0] = t56_ld64(m, arr_base + (uint32_t)x28);
            c->x[1] = x20;
            c->x[2] = (uint64_t)t56_ld32(m, m4_va);
            c->x[3] = (uint64_t)w22_fl;
            c->x[4] = x19;
            c->x[5] = x23_vp;
            c->x[6] = t56_ld64(m, x21_32 + 0x15d8u);
            c->x[7] = t56_ld64(m, x21_32 + 0x15c8u);
            t56_call_hle(c, hle_game_028d3cd0, 0x028d3cd0ull, 0x028f0bacull);

            int64_t cur_n = (int64_t)(int32_t)t56_ld32(m, cnt_va);
            x27++;
            x28 += 0x10ull;
            if (x27 >= cur_n) break;
        } while (1);
    }

    t56_st32(m, cnt_va, 0u);
    t56_st32(m, slot32 + 4u, 0u);
    c->sp = saved_sp;
}

// ============================================================================
// 14. 0x0166d490 (40i): FieldUnitModelMgr::addUITileById (direct tail 0x0166d220)
// ============================================================================
ACNH_HOT void hle_game_0166d490(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t x20      = c->x[0];
    uint32_t x20_32   = (uint32_t)x20;
    uint32_t w21      = (uint32_t)c->x[1];
    uint64_t x19      = c->x[2];
    c->sp             = saved_sp - 0x30ull;

    uint32_t p8  = t56_ldp32(m, x20_32 + 8u);
    uint64_t x8  = t56_ld64(m, p8 + 8u);
    uint64_t arg = x8 + 0x158ull;
    uint64_t fn  = t56_ld64(m, t56_ldp32(m, (uint32_t)arg) + 0xf0u);
    c->x[0] = arg;
    t56_call(c, fn, 0x0166d4c4ull);

    if (t56_ld8(m, (uint32_t)c->x[0]) == 0u) {
        c->sp = saved_sp;
        return;
    }

    uint64_t x9  = t56_ld64(m, x20_32 + 0x490u);
    uint32_t w8  = t56_ld32(m, x20_32 + 0x488u);
    uint64_t x10 = x9 + (uint64_t)((int64_t)(int32_t)w21 * 0x4a8ll);
    uint64_t x1  = (w8 > w21) ? x10 : x9;
    if (x1 == 0ull) {
        c->sp = saved_sp;
        return;
    }

    c->sp   = saved_sp;
    c->x[0] = x20;
    c->x[1] = x1;
    c->x[2] = x19;
    c->x[3] = 1ull;
    c->x[4] = 0ull;
    c->x[5] = 0ull;
    c->x[6] = 0ull;
    c->x[7] = 0ull;
    t56_tailcall_hle(c, hle_game_0166d220, 0x0166d220ull);
}

// ============================================================================
// 15. 0x0166d220 (156i): FieldUnitModelMgr::addTileModel (both w3==0 & w3==1)
// ============================================================================
ACNH_HOT void hle_game_0166d220(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t sp       = saved_sp - 0x90ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint64_t x25    = c->x[0];
    uint32_t x25_32 = (uint32_t)x25;
    uint64_t x20    = c->x[1];
    uint32_t x20_32 = (uint32_t)x20;
    uint64_t x23    = c->x[2];
    uint32_t x23_32 = (uint32_t)x23;
    uint32_t w3     = (uint32_t)c->x[3];
    uint64_t x24    = c->x[4];
    uint32_t w5     = (uint32_t)c->x[5];
    uint64_t x6     = c->x[6];
    uint32_t w12    = (uint32_t)c->x[7] & 1u;

    uint64_t list0  = x20 + 0x20ull;
    uint64_t list_c = (w5 < 3u) ? (list0 + (uint64_t)((int64_t)(int32_t)w5 * 0x18ll)) : list0;
    uint64_t x19    = ((w3 & 1u) == 0u) ? list_c : (x20 + 0x68ull);
    uint32_t x19_32 = (uint32_t)x19;

    // Atomic slot claim on [x25 + 0x4e0] via out-of-line ldx32/stx32 (ZERO lwarx/stwcx.!)
    uint32_t idx = t56_atomic_fetch_add32(c, x25_32 + 0x4e0u, 1u);

    uint64_t arr_ptr = t56_ld64(m, x25_32 + 0x4a0u);
    uint32_t arr_cap = t56_ld32(m, x25_32 + 0x498u);
    uint64_t x27     = (arr_cap > idx)
                     ? (arr_ptr + (uint64_t)((int64_t)(int32_t)idx * 0x38ll))
                     : arr_ptr;
    if (x27 == 0ull) {
        c->sp = saved_sp;
        return;
    }
    uint32_t x27_32 = (uint32_t)x27;

    uint64_t x26      = x25 + 0x4e8ull;
    int64_t  x28_slot = (int64_t)(int32_t)t56_ld32(m, x27_32);
    uint64_t x22_base = t56_ld64(m, x25_32 + 0x4f8u);
    uint32_t w21_sz   = t56_ld32(m, x25_32 + 0x518u);

    // Aligned stride #1 for UBO write (fast-path standard agl::UniformBlock 0x029dad00 -> 0x100)
    uint32_t aligned1;
    uint64_t fn_al1 = t56_ld64(m, t56_ldp32(m, x25_32 + 0x4e8u) + 0x20u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(fn_al1 == 0x029dad00ull, 1)) {
        aligned1 = (w21_sz + 0xffu) & ~0xffu;
    } else
#endif
    {
        c->x[0] = x26;
        t56_call(c, fn_al1, 0x0166d2d0ull);
        uint32_t up1 = (w21_sz + (uint32_t)c->x[0]) - 1u;

        uint64_t fn_al2 = t56_ld64(m, t56_ldp32(m, x25_32 + 0x4e8u) + 0x20u);
        c->x[0] = x26;
        t56_call(c, fn_al2, 0x0166d2e8ull);
        aligned1 = up1 & (0u - (uint32_t)c->x[0]);
    }

    c->x[0] = x26;
    c->x[1] = x22_base + (uint64_t)aligned1 * (uint64_t)x28_slot;
    c->x[2] = 0ull;
    c->x[3] = x23;
    c->x[4] = 0ull;
    c->x[5] = 3ull;
    t56_call_hle(c, hle_game_029daa30, 0x029daa30ull, 0x0166d30cull);

    // Aligned stride #2 + GPUMemAddr flush via 0x029c3a70
    uint32_t slot_w8  = t56_ld32(m, x27_32);
    uint32_t b_idx    = (uint32_t)t56_ld8(m, x25_32 + 0x521u);
    uint32_t b_cnt    = (uint32_t)t56_ld16(m, x25_32 + 0x522u);
    uint32_t w21_m    = b_cnt * b_idx + slot_w8;
    uint32_t w22_sz   = t56_ld32(m, x25_32 + 0x518u);

    uint32_t aligned2;
    uint64_t fn_al3 = t56_ld64(m, t56_ldp32(m, x25_32 + 0x4e8u) + 0x20u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(fn_al3 == 0x029dad00ull, 1)) {
        aligned2 = (w22_sz + 0xffu) & ~0xffu;
    } else
#endif
    {
        c->x[0] = x26;
        t56_call(c, fn_al3, 0x0166d330ull);
        uint32_t up2 = (w22_sz + (uint32_t)c->x[0]) - 1u;

        uint64_t fn_al4 = t56_ld64(m, t56_ldp32(m, x25_32 + 0x4e8u) + 0x20u);
        c->x[0] = x26;
        t56_call(c, fn_al4, 0x0166d348ull);
        aligned2 = up2 & (0u - (uint32_t)c->x[0]);
    }

    uint32_t pool_off = aligned2 * w21_m + t56_ld32(m, x25_32 + 0x500u);
    uint32_t pool_p4  = t56_ld32(m, x25_32 + 0x504u);
    uint64_t pool_p8  = t56_ld64(m, x25_32 + 0x508u);
    uint64_t pool_p10 = t56_ld64(m, x25_32 + 0x510u);
    uint32_t flush_sz = t56_ld32(m, x25_32 + 0x518u);

    t56_st32(m, sp32 + 0x18u, pool_off);
    t56_st32(m, sp32 + 0x1cu, pool_p4);
    t56_st64(m, sp32 + 0x20u, pool_p8);
    t56_st64(m, sp32 + 0x28u, pool_p10);
    c->x[0] = sp + 0x18ull;
    c->x[1] = (uint64_t)flush_sz;
    t56_call_hle(c, hle_game_029c3a70, 0x029c3a70ull, 0x0166d378ull);

    if (x24 != 0ull) {
        uint32_t x24_32 = (uint32_t)x24;
        uint8_t  b0     = t56_ld8(m, x24_32);
        uint32_t fl     = t56_ld32(m, x27_32 + 0x18u);
        fl              = (b0 == 0u) ? (fl & 0xffffffbfu) : (fl | 0x40u);
        t56_st32(m, x27_32 + 0x18u, fl);
        uint8_t  b1     = t56_ld8(m, x24_32 + 1u);
        fl              = (b1 == 0u) ? (fl & 0xffffff7fu) : (fl | 0x80u);
        t56_st32(m, x27_32 + 0x18u, fl);
    }

    uint32_t m18    = t56_ldp32(m, x20_32 + 0x18u);
    uint32_t sp_src = t56_ldp32(m, m18 + 0x38u);
    float    bsx    = t56_ldf32(m, sp_src + 0x0u);
    float    bsy    = t56_ldf32(m, sp_src + 0x4u);
    float    bsz    = t56_ldf32(m, sp_src + 0x8u);
    t56_st32(m,  x27_32 + 0x28u, t56_ld32(m, sp_src + 0xcu));
    t56_st8(m,   x27_32 + 0x2cu, (uint8_t)w12);
    t56_stf32(m, x27_32 + 0x1cu, t56_ldf32(m, x23_32 + 0x0cu) + bsx);
    t56_stf32(m, x27_32 + 0x20u, t56_ldf32(m, x23_32 + 0x1cu) + bsy);
    t56_stf32(m, x27_32 + 0x24u, t56_ldf32(m, x23_32 + 0x2cu) + bsz);

    uint64_t ud = x6;
    if (ud == 0ull) {
        uint32_t g_ptr = t56_ldp32(m, t56_ldp32(m, 0x042d1b78u));
        ud = t56_ld64(m, g_ptr + 0x58u);
    }
    t56_st64(m, x27_32 + 0x30u, ud);

    uint64_t m18_2 = t56_ld64(m, x20_32 + 0x18u);
    t56_st32(m, (uint32_t)m18_2 + 0xa4u, 0xffffu);

    if ((w3 & 1u) != 0u) {
        uint64_t mdl = t56_ld64(m, x20_32 + 0x18u);
#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = mdl;
        c->x[1] = 0ull;
        c->x[2] = 1ull;
        t56_call(c, 0x02b2b540ull, 0x0166d450ull);
#else
        t56_inline_02b2b540(c, mdl, 0u, 1u);
#endif
    }

    int64_t  node_off = (int64_t)(int32_t)t56_ld32(m, x19_32 + 0x14u);
    uint64_t node     = x27 + (uint64_t)node_off;
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = x19;
    c->x[1] = node;
    t56_call(c, 0x02967c40ull, 0x0166d460ull);
#else
    t56_inline_02967c40(m, x19, node);
#endif

    t56_st32(m, x19_32 + 0x10u, t56_ld32(m, x19_32 + 0x10u) + 1u);
    c->sp = saved_sp;
}

// ============================================================================
// 16. 0x01667850 (64i): FieldUnitModelMgr::clearFrameLists
// ============================================================================
ACNH_HOT void hle_game_01667850(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    c->sp             = saved_sp - 0x40ull;

    uint64_t x19    = c->x[0];
    uint32_t x19_32 = (uint32_t)x19;
    uint32_t x20_32 = x19_32 + 0x9f0u;

    uint32_t w21 = t56_atomic_fetch_add32(c, x20_32, 1u);
    int32_t  w8  = (int32_t)t56_ld32(m, x19_32 + 0x488u);
    while (w8 > (int32_t)w21) {
        uint64_t x9   = t56_ld64(m, x19_32 + 0x490u);
        uint64_t x10  = x9 + (uint64_t)((int64_t)(int32_t)w21 * 0x4a8ll);
        uint64_t x23  = ((uint32_t)w8 > w21) ? x10 : x9;

#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = x23 + 0x20ull;
        t56_call(c, 0x02967dd0ull, 0x016678a4ull);
        c->x[0] = x23 + 0x38ull;
        t56_call(c, 0x02967dd0ull, 0x016678acull);
        c->x[0] = x23 + 0x50ull;
        t56_call(c, 0x02967dd0ull, 0x016678b4ull);
#else
        t56_inline_02967dd0(m, x23 + 0x20ull);
        t56_inline_02967dd0(m, x23 + 0x38ull);
        t56_inline_02967dd0(m, x23 + 0x50ull);
#endif

        uint64_t x9_b = t56_ld64(m, x19_32 + 0x490u);
        uint32_t w8_b = t56_ld32(m, x19_32 + 0x488u);
        uint64_t x8_b = (w8_b > w21) ? (x9_b + (uint64_t)((int64_t)(int32_t)w21 * 0x4a8ll)) : x9_b;
#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = x8_b + 0x68ull;
        t56_call(c, 0x02967dd0ull, 0x016678d0ull);
#else
        t56_inline_02967dd0(m, x8_b + 0x68ull);
#endif

        uint64_t x9_c = t56_ld64(m, x19_32 + 0x490u);
        uint32_t w8_c = t56_ld32(m, x19_32 + 0x488u);
        uint64_t x8_c = (w8_c > w21) ? (x9_c + (uint64_t)((int64_t)(int32_t)w21 * 0x4a8ll)) : x9_c;
        uint32_t mdl1 = t56_ldp32(m, (uint32_t)x8_c + 0x18u);
        t56_st32(m, mdl1 + 0xa4u, 0u);

        uint64_t x9_d = t56_ld64(m, x19_32 + 0x490u);
        uint32_t w8_d = t56_ld32(m, x19_32 + 0x488u);
        uint64_t x8_d = (w8_d > w21) ? (x9_d + (uint64_t)((int64_t)(int32_t)w21 * 0x4a8ll)) : x9_d;
        uint64_t mdl2 = t56_ld64(m, (uint32_t)x8_d + 0x18u);
#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = mdl2;
        c->x[1] = 0ull;
        c->x[2] = 0ull;
        t56_call(c, 0x02b2b540ull, 0x01667910ull);
#else
        t56_inline_02b2b540(c, mdl2, 0u, 0u);
#endif

        w21 = t56_atomic_fetch_add32(c, x20_32, 1u);
        w8  = (int32_t)t56_ld32(m, x19_32 + 0x488u);
    }

    c->x[0] = 1ull;
    c->sp   = saved_sp;
}

// ============================================================================
// 17. 0x0166a190 (556i): FieldUnitModelMgr::setupOutsideModelMaterials
// ============================================================================
ACNH_HOT void hle_game_0166a190(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t sp       = saved_sp - 0x250ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint64_t x0_self = c->x[0];
    uint32_t self32  = (uint32_t)x0_self;
    uint64_t x1_arg  = c->x[1];
    uint32_t w20     = (uint32_t)c->x[2];
    uint32_t w3_arg  = (uint32_t)c->x[3];

    if (x1_arg == 0ull) {
        c->sp = saved_sp;
        return;
    }
    int32_t n_models_s = (int32_t)t56_ld32(m, (uint32_t)x1_arg + 0x30u);
    if (n_models_s < 1) {
        c->sp = saved_sp;
        return;
    }

    uint64_t n_models   = (uint64_t)(uint32_t)n_models_s;
    uint64_t x0_plus_48 = x0_self + 0x48ull;
    uint8_t  w23_nul    = t56_ld8(m, t56_ldp32(m, 0x042d0660u));
    uint64_t x12_40     = t56_ld64(m, self32 + 0x40u);
    uint64_t x12_1d8    = x12_40 + 0x1d8ull;
    uint64_t x12_218    = x12_40 + 0x218ull;
    uint64_t x12_258    = x12_40 + 0x258ull;
    uint64_t x12_298    = x12_40 + 0x298ull;

    uint64_t vt_0668    = t56_ld64(m, 0x042d0668u) + 0x10ull;
    uint64_t vt_0670    = t56_ld64(m, 0x042d0670u) + 0x10ull;
    uint64_t vt_1690    = t56_ld64(m, 0x042d1690u) + 0x10ull;
    uint64_t vt_1698    = t56_ld64(m, 0x042d1698u) + 0x10ull;

    // Guest stack FixedSafeString inline buffer addresses:
    //   [sp + 0xa8]          -> buf at [sp + 0xbc], cap at [sp + 0xb8], hash at [sp + 0x140]
    //   [x29 - 0xf8] = [sp + 0x148] -> buf at [sp + 0x15c], cap at [sp + 0x158], hash at [sp + 0x1e0]
    uint64_t buf_a8     = sp + 0xbcull;
    uint64_t buf_148    = sp + 0x15cull;

    for (uint64_t x11 = 0ull; x11 != n_models; x11++) {
        uint32_t arr38 = t56_ldp32(m, (uint32_t)x1_arg + 0x38u);
        uint32_t slot  = t56_ldp32(m, arr38 + (uint32_t)(x11 << 3));
        uint64_t x19   = t56_ld64(m, slot);
        if (x19 == 0ull) {
            continue;
        }
        uint32_t x19_32 = (uint32_t)x19;
        uint64_t fn_b8  = t56_ld64(m, t56_ldp32(m, x19_32) + 0xb8u);
        c->x[0] = x19;
        t56_call(c, fn_b8, 0x0166a298ull);
        int32_t n_mats_s = (int32_t)(uint32_t)c->x[0];
        if (n_mats_s < 1) {
            continue;
        }
        uint64_t n_mats = (uint64_t)(uint32_t)n_mats_s;

        for (uint64_t x21 = 0ull; x21 != n_mats; x21++) {
            uint64_t mat_base = t56_ld64(m, x19_32 + 0x120u);
            uint64_t x24      = mat_base + (x21 << 7);
            if (x24 == 0ull) {
                continue;
            }
            uint32_t x24_32   = (uint32_t)x24;
            uint32_t mat_res  = t56_ldp32(m, x24_32);
            uint32_t w22_ntex = (uint32_t)t56_ld8(m, mat_res + 0x9du);

            // Part A: Texture sampler binding loop
            for (uint32_t w25 = 0u; w25 != w22_ntex; w25++) {
                uint64_t x26_name;
#ifdef GAME_HOT_HLE_STANDALONE
                c->x[0] = x24;
                c->x[1] = (uint64_t)w25;
                t56_call(c, 0x029cd810ull, 0x0166a2d4ull);
                x26_name = c->x[0];
#else
                x26_name = t56_inline_029cd810(m, x24, w25);
#endif
                uint64_t x2_tex = 0ull;
                if ((w20 & 1u) != 0u) {
                    // Build SafeString [sp+0x98] and FixedSafeString<128> [sp+0xa8]
                    t56_st64(m, sp32 + 0x98u, vt_0668);
                    t56_st64(m, sp32 + 0xa0u, x26_name);
                    t56_st64(m, sp32 + 0xa8u, vt_0670);
                    t56_st64(m, sp32 + 0xb0u, buf_a8);
                    t56_st32(m, sp32 + 0xb8u, 0x80u);
#ifdef GAME_HOT_HLE_STANDALONE
                    c->x[0] = sp + 0xa8ull;
                    t56_call(c, 0x02990780ull, 0x0166a308ull);
#else
                    t56_inline_02990780(m, sp + 0xa8ull);
#endif
                    t56_st64(m, sp32 + 0xa8u, vt_1690);

                    uint64_t dst1 = t56_ld64(m, sp32 + 0xb0u);
                    t56_call_str_assure(c, sp + 0x98ull, 0x0166a324ull);
                    uint64_t src1 = t56_ld64(m, sp32 + 0xa0u);
                    if (dst1 != src1) {
                        t56_call_str_assure(c, sp + 0x98ull, 0x0166a340ull);
                        uint64_t s_ptr  = t56_ld64(m, sp32 + 0xa0u);
                        uint32_t slen   = t56_strnlen_3way(m, s_ptr, w23_nul);
                        int32_t  cap    = (int32_t)t56_ld32(m, sp32 + 0xb8u);
                        int32_t  cl     = ((int32_t)slen < cap) ? (int32_t)slen : (cap - 1);
                        uint64_t n_copy = (uint64_t)(int64_t)cl;
#ifdef GAME_HOT_HLE_STANDALONE
                        c->x[0] = dst1;
                        c->x[1] = src1;
                        c->x[2] = n_copy;
                        t56_call(c, 0x0320e430ull, 0x0166a3f4ull);
#else
                        if (n_copy != 0ull) {
                            memcpy(m + (uint32_t)dst1, m + (uint32_t)src1, (size_t)n_copy);
                        }
#endif
                        t56_st8(m, (uint32_t)(dst1 + n_copy), w23_nul);
                    }

                    t56_st64(m, sp32 + 0xa8u, vt_1698);
                    t56_call_str_assure(c, sp + 0x98ull, 0x0166a410ull);
                    c->x[0] = t56_ld64(m, sp32 + 0xa0u);
                    c->x[1] = 0ull;
                    t56_call_hle(c, hle_game_01001bf0, 0x01001bf0ull, 0x0166a41cull);
                    uint32_t hash_val = (uint32_t)c->x[0];
                    t56_st32(m, sp32 + 0x140u, hash_val);

                    // Copy FixedSafeString<128> [sp+0xa8] -> [sp+0x148] ([x29 - 0xf8])
                    uint64_t vt_0670_b = t56_ld64(m, 0x042d0670u) + 0x10ull;
                    t56_st64(m, sp32 + 0x148u, vt_0670_b);
                    t56_st64(m, sp32 + 0x150u, buf_148);
                    t56_st32(m, sp32 + 0x158u, 0x80u);
#ifdef GAME_HOT_HLE_STANDALONE
                    c->x[0] = sp + 0x148ull;
                    t56_call(c, 0x02990780ull, 0x0166a444ull);
#else
                    t56_inline_02990780(m, sp + 0x148ull);
#endif
                    uint64_t dst2      = t56_ld64(m, sp32 + 0x150u);
                    uint64_t vt_1690_b = t56_ld64(m, 0x042d1690u) + 0x10ull;
                    t56_st64(m, sp32 + 0x148u, vt_1690_b);

                    t56_call_str_assure(c, sp + 0xa8ull, 0x0166a468ull);
                    uint64_t src2 = t56_ld64(m, sp32 + 0xb0u);
                    if (dst2 != src2) {
                        t56_call_str_assure(c, sp + 0xa8ull, 0x0166a484ull);
                        uint64_t s2_ptr  = t56_ld64(m, sp32 + 0xb0u);
                        uint32_t slen2   = t56_strnlen_3way(m, s2_ptr, w23_nul);
                        int32_t  cap2    = (int32_t)t56_ld32(m, sp32 + 0x158u);
                        int32_t  cl2     = ((int32_t)slen2 < cap2) ? (int32_t)slen2 : (cap2 - 1);
                        uint64_t n_copy2 = (uint64_t)(int64_t)cl2;
#ifdef GAME_HOT_HLE_STANDALONE
                        c->x[0] = dst2;
                        c->x[1] = src2;
                        c->x[2] = n_copy2;
                        t56_call(c, 0x0320e430ull, 0x0166a4fcull);
#else
                        if (n_copy2 != 0ull) {
                            memcpy(m + (uint32_t)dst2, m + (uint32_t)src2, (size_t)n_copy2);
                        }
#endif
                        t56_st8(m, (uint32_t)(dst2 + n_copy2), w23_nul);
                    }

                    uint64_t vt_1698_b = t56_ld64(m, 0x042d1698u) + 0x10ull;
                    t56_st64(m, sp32 + 0x148u, vt_1698_b);
                    uint32_t h_key = t56_ld32(m, sp32 + 0x140u);
                    t56_st32(m, sp32 + 0x1e0u, h_key);

                    // Unsigned BST lookup in [self + 0x970]
                    uint64_t node = t56_ld64(m, self32 + 0x970u);
                    while (node != 0ull) {
                        uint32_t n32  = (uint32_t)node;
                        uint32_t nkey = t56_ld32(m, n32 + 0xb8u);
                        if (h_key < nkey) {
                            node = t56_ld64(m, n32 + 8u);
                        } else if (nkey < h_key) {
                            node = t56_ld64(m, n32 + 0x10u);
                        } else {
                            uint32_t cnt = t56_ld32(m, n32 + 0xc8u);
                            x2_tex       = t56_ld64(m, n32 + 0xc0u);
                            t56_st32(m, n32 + 0xc8u, cnt + 1u);
                            break;
                        }
                    }
                } else {
                    c->x[0] = x0_plus_48;
                    t56_call(c, 0x010c69e0ull, 0x0166a390ull);
                    uint64_t tex_mgr = c->x[0];
                    t56_st64(m, sp32 + 0x148u, vt_0668);
                    t56_st64(m, sp32 + 0x150u, x26_name);
                    c->x[0] = tex_mgr;
                    c->x[1] = sp + 0x148ull;
                    t56_call(c, 0x01795ea0ull, 0x0166a3a0ull);
                    x2_tex = c->x[0];
                }

                if (x2_tex != 0ull) {
#ifdef GAME_HOT_HLE_STANDALONE
                    c->x[0] = x24;
                    c->x[1] = (uint64_t)w25;
                    c->x[2] = x2_tex;
                    t56_call(c, 0x029cd830ull, 0x0166a3b4ull);
#else
                    t56_inline_029cd830(c, x24, w25, x2_tex, 0x0166a3b4ull);
#endif
                } else if ((w3_arg & 1u) != 0u) {
#ifdef GAME_HOT_HLE_STANDALONE
                    c->x[0] = x24;
                    c->x[1] = (uint64_t)w25;
                    t56_call(c, 0x029cd790ull, 0x0166a584ull);
#endif
                }
            }

            // Part B: Material name check for "mGrass" / "ProcGrass"
            uint32_t mat_res2    = t56_ldp32(m, x24_32);
            uint64_t x22_matname = t56_ld64(m, mat_res2 + 8u) + 2ull;
            t56_st64(m, sp32 + 0x148u, vt_0668);
            t56_st64(m, sp32 + 0x150u, x22_matname);
            if (x12_40 == 0ull) {
                continue;
            }

            // Search 1: "mGrass" (0x039b5b85)
            uint64_t s_mgrass = 0x039b5b85ull;
            t56_st64(m, sp32 + 0xa8u, vt_0668);
            t56_st64(m, sp32 + 0xb0u, s_mgrass);
            uint32_t len_mat = t56_strnlen_3way(m, x22_matname, w23_nul);
            uint32_t len_mg  = t56_strnlen_3way(m, s_mgrass, w23_nul);
            int32_t  w26     = (int32_t)(len_mat - len_mg);
            bool     found_grass = false;

            if (w26 >= 0) {
                int32_t w25_lim = ((int32_t)len_mg < 0x80000) ? (int32_t)len_mg : 0x80000;
                if ((int32_t)len_mg < 1) {
                    found_grass = true;
                } else {
#ifdef GAME_HOT_HLE_STANDALONE
                    c->x[0] = sp + 0xa8ull;
                    t56_call(c, 0x010019c0ull, 0x0166a69cull);
#endif
                    uint64_t needle  = t56_ld64(m, sp32 + 0xb0u);
                    uint64_t cur_hay = x22_matname;
                    if (cur_hay == needle) {
                        found_grass = true;
                    } else {
                        int64_t idx   = 0;
                        int64_t lim   = (int64_t)w25_lim;
                        int64_t max_i = (int64_t)w26;
                        for (;;) {
                            uint64_t k = 0ull;
                            bool matched = true;
                            for (;;) {
                                uint8_t c1 = m[(uint32_t)(cur_hay + k)];
                                uint8_t c2 = m[(uint32_t)(needle + k)];
                                if (c1 != c2) {
                                    matched = false;
                                    break;
                                }
                                if (c1 == w23_nul) break;
                                k++;
                                if (k >= (uint64_t)lim) break;
                            }
                            if (matched) {
                                if ((uint32_t)idx != 0xffffffffu) {
                                    found_grass = true;
                                }
                                break;
                            }
                            if (idx >= max_i) {
                                break;
                            }
                            uint64_t base_s = t56_ld64(m, sp32 + 0x150u);
                            idx++;
                            cur_hay = base_s + (uint64_t)idx;
                            t56_call_str_assure(c, sp + 0xa8ull, 0x0166a704ull);
                            needle = t56_ld64(m, sp32 + 0xb0u);
                            if (cur_hay == needle) {
                                if ((uint32_t)idx != 0xffffffffu) {
                                    found_grass = true;
                                }
                                break;
                            }
                        }
                    }
                }
            }

            // Search 2: "ProcGrass" (0x039250a5) if "mGrass" did not match
            if (!found_grass) {
                uint64_t s_pgrass = 0x039250a5ull;
                t56_st64(m, sp32 + 0x98u, vt_0668);
                t56_st64(m, sp32 + 0xa0u, s_pgrass);
                t56_call_str_assure(c, sp + 0x148ull, 0x0166a738ull);
                uint64_t hay_pg   = t56_ld64(m, sp32 + 0x150u);
                uint32_t len_mat2 = t56_strnlen_3way(m, hay_pg, w23_nul);
                t56_call_str_assure(c, sp + 0x98ull, 0x0166a79cull);
                uint64_t ndl_pg0  = t56_ld64(m, sp32 + 0xa0u);
                uint32_t len_pg   = t56_strnlen_3way(m, ndl_pg0, w23_nul);
                int32_t  w9_diff  = (int32_t)(len_mat2 - len_pg);
                if (w9_diff < 0) {
                    continue;
                }
                int32_t w10_lim = ((int32_t)len_pg < 0x80000) ? (int32_t)len_pg : 0x80000;
                if ((int32_t)len_pg < 1) {
                    t56_call_str_assure(c, sp + 0x98ull, 0x0166a8b8ull);
                    found_grass = true;
                } else {
                    int64_t idx   = 0;
                    int64_t lim   = (int64_t)w10_lim;
                    int64_t max_i = (int64_t)w9_diff;
                    for (;;) {
                        uint64_t cur_hay = t56_ld64(m, sp32 + 0x150u) + (uint64_t)idx;
                        t56_call_str_assure(c, sp + 0x98ull, 0x0166a850ull);
                        uint64_t ndl     = t56_ld64(m, sp32 + 0xa0u);
                        bool     matched = true;
                        if (cur_hay != ndl) {
                            uint64_t k = 0ull;
                            for (;;) {
                                uint8_t c1 = m[(uint32_t)(cur_hay + k)];
                                uint8_t c2 = m[(uint32_t)(ndl + k)];
                                if (c1 != c2) {
                                    matched = false;
                                    break;
                                }
                                if (c1 == w23_nul) break;
                                k++;
                                if (k >= (uint64_t)lim) break;
                            }
                        }
                        if (matched) {
                            if ((uint32_t)idx != 0xffffffffu) {
                                found_grass = true;
                            }
                            break;
                        }
                        bool cont = (idx < max_i);
                        idx++;
                        if (!cont) break;
                    }
                }
                if (!found_grass) {
                    continue;
                }
            }

            // Part C: Grass material const_color3 & const_color4 patching
            uint32_t wm = t56_ldp32(m, t56_ldp32(m, 0x042d0780u));
            c->x[0] = t56_ld64(m, wm + 0x70u);
            t56_call(c, 0x0177b790ull, 0x0166a8d0ull);
            bool use_alt = (((uint32_t)c->x[0] & 1u) != 0u) && ((w20 & 1u) != 0u);

            uint64_t obj3, obj4;
            uint64_t lr3_f0, lr3_d0, lr3_158;
            if (use_alt) {
                obj3    = x12_258;
                obj4    = x12_298;
                lr3_f0  = 0x0166a8f8ull;
                lr3_d0  = 0x0166a914ull;
                lr3_158 = 0x0166a938ull;
            } else {
                obj3    = x12_1d8;
                obj4    = x12_218;
                lr3_f0  = 0x0166a960ull;
                lr3_d0  = 0x0166a97cull;
                lr3_158 = 0x0166a9a0ull;
            }

            // const_color3 (0x03996f02)
            t56_st64(m, sp32 + 0xa8u, vt_0668);
            t56_st64(m, sp32 + 0xb0u, 0x03996f02ull);
            uint64_t fn3_f0 = t56_ld64(m, t56_ldp32(m, (uint32_t)obj3) + 0xf0u);
            c->x[0] = obj3;
            t56_call(c, fn3_f0, lr3_f0);
            uint64_t val3 = c->x[0];

            uint64_t fn3_d0 = t56_ld64(m, t56_ldp32(m, x19_32) + 0xd0u);
            c->x[0] = x19;
            c->x[1] = (uint64_t)(uint32_t)x21;
            c->x[2] = sp + 0xa8ull;
            t56_call(c, fn3_d0, lr3_d0);
            uint32_t idx3 = (uint32_t)c->x[0];
            if (idx3 != 0xffffffffu) {
                uint64_t fn3_158 = t56_ld64(m, t56_ldp32(m, x19_32) + 0x158u);
                c->x[0] = x19;
                c->x[1] = (uint64_t)(uint32_t)x21;
                c->x[2] = (uint64_t)idx3;
                c->x[3] = val3;
                t56_call(c, fn3_158, lr3_158);
            }

            // const_color4 (0x039a5aad)
            t56_st64(m, sp32 + 0xa8u, vt_0668);
            t56_st64(m, sp32 + 0xb0u, 0x039a5aadull);
            uint64_t fn4_f0 = t56_ld64(m, t56_ldp32(m, (uint32_t)obj4) + 0xf0u);
            c->x[0] = obj4;
            t56_call(c, fn4_f0, 0x0166a9bcull);
            uint64_t val4 = c->x[0];

            uint64_t fn4_d0 = t56_ld64(m, t56_ldp32(m, x19_32) + 0xd0u);
            c->x[0] = x19;
            c->x[1] = (uint64_t)(uint32_t)x21;
            c->x[2] = sp + 0xa8ull;
            t56_call(c, fn4_d0, 0x0166a9d8ull);
            uint32_t idx4 = (uint32_t)c->x[0];
            if (idx4 != 0xffffffffu) {
                uint64_t fn4_158 = t56_ld64(m, t56_ldp32(m, x19_32) + 0x158u);
                c->x[0] = x19;
                c->x[1] = (uint64_t)(uint32_t)x21;
                c->x[2] = (uint64_t)idx4;
                c->x[3] = val4;
                t56_call(c, fn4_158, 0x0166a9fcull);
            }
        }
    }

    c->sp = saved_sp;
}

// ============================================================================
// 18. 0x014dc950 (16i): FieldActor::onEnter (direct tail hle_game_0166a190)
// ============================================================================
ACNH_HOT void hle_game_014dc950(Cpu *c) {
    if ((uint32_t)c->x[1] != 1u) {
        return;
    }
    const uint8_t *m   = c->mem;
    uint32_t world_mgr = t56_ldp32(m, t56_ldp32(m, 0x042d0780u));
    uint32_t p60       = t56_ldp32(m, (uint32_t)c->x[0] + 0x60u);
    uint64_t arg1      = t56_ld64(m, p60 + 0x8a8u);
    uint64_t arg0      = t56_ld64(m, world_mgr + 0xd0u);
    c->x[0] = arg0;
    c->x[1] = arg1;
    c->x[2] = 1ull;
    c->x[3] = 1ull;
    t56_tailcall_hle(c, hle_game_0166a190, 0x0166a190ull);
}

// ============================================================================
// 19. 0x0147b2d0 (28i): EventPlazaGroundActor::onEnter (direct 0x0166a190 + tail 0x01045ad0)
// ============================================================================
ACNH_HOT void hle_game_0147b2d0(Cpu *c) {
    if ((uint32_t)c->x[1] != 1u) {
        return;
    }
    const uint8_t *m  = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t x19      = c->x[0];
    uint32_t x19_32   = (uint32_t)x19;
    c->sp             = saved_sp - 0x20ull;

    uint32_t world_mgr = t56_ldp32(m, t56_ldp32(m, 0x042d0780u));
    uint32_t p60       = t56_ldp32(m, x19_32 + 0x60u);
    c->x[0] = t56_ld64(m, world_mgr + 0xd0u);
    c->x[1] = t56_ld64(m, p60 + 0x8a8u);
    c->x[2] = 1ull;
    c->x[3] = 1ull;
    t56_call_hle(c, hle_game_0166a190, 0x0166a190ull, 0x0147b30cull);

    if (t56_ld32(m, x19_32 + 0x174u) == 0u) {
        c->sp = saved_sp;
        return;
    }
    c->x[0] = t56_ld64(m, x19_32 + 0x60u);
    c->x[1] = 0ull;
    c->sp   = saved_sp;
    t56_tailcall_hle(c, hle_game_01045ad0, 0x01045ad0ull);
}

// ============================================================================
// 20. 0x028ef280 (14i): nn::vfx::System::EntryResource (+ Mnp_* GPU-SO demote)
// ============================================================================
// Wave W.3 Eng W3.6: Enables the 4 core GPU-SO compute (mode792 == 2) reaction
// emotions on Wii U Latte (which skips Maxwell compute shaders in gx2_compute_fb.c):
//   - Mnp_HappyRipple (Joy / Happy):      4/6 EMTRs mode=2
//   - Mnp_RacCheerful (Delight/Cheerful): 4/4 EMTRs mode=2
//   - Mnp_Think       (Curiosity/Think):  6/6 EMTRs mode=2
//   - Mnp_Blush       (Bashfulness):      1/3 EMTRs mode=2
// Demotes matching Mnp_* ResEmitter::mode792 from 2 -> 0 in the writable VFXB
// guest buffer BEFORE nn::vfx::Resource::Initialize (0x028ef070) parses it.
// Binary-verified invariants:
//   1. Shader selection (0x028d5240) & vertex state (0x028d49c0) never read mode792;
//      all 7 Mnp_* mode=2 VS+FS pairs exist in wiiu_shaders.pak with
//      uses_sysLocalVecAttr_xyz == false and uses_air_res == false.
//   2. VB layout matches CopyCpuToGpu (0x028d7950) & Draw (0x028d1530); cs_idx=9
//      (e23b358ca80edc14) with fl5c==0 writes only pos/vec/posDelta + FCOV (0x028df250).
//   3. nn::vfx::Heap CPU allocation delta across all 15 Mnp_* emitters is -1,472 B
//      (net savings: max_ptcl <= 5 -> w22=4..6 vs GPU-SO warp-pad w22=32).
//   4. Strictly scoped to ESET "Mnp_*" with mode792==2, fl5c==0, cs_idx==9 so large
//      ambient/weather/snow/fireworks mode=2 emitters remain untouched.
static uint32_t t56_vfx_demote_mnp_gpuse(uint8_t *m, uint64_t binary_va) {
    if (binary_va < 0x03200000ull || binary_va > 0x377fffc0ull) {
        return 0u;
    }
    uint32_t base = (uint32_t)binary_va;
    // Verify 8-byte "VFXB    " file header magic (matches 0x028e3cb0)
    if (t56_ld32(m, base + 0x00u) != 0x42584656u ||
        t56_ld32(m, base + 0x04u) != 0x20202020u) {
        return 0u;
    }
    uint32_t first_off = (uint32_t)t56_ld16(m, base + 0x16u);
    uint32_t file_sz   = t56_ld32(m, base + 0x1cu);
    if (file_sz < 0x60u || file_sz > 0x08000000u) {
        return 0u;
    }
    if (binary_va + (uint64_t)file_sz > 0x37800000ull) {
        return 0u;
    }
    if (first_off < 0x20u || first_off > file_sz || file_sz - first_off < 0x20u) {
        return 0u;
    }

    uint32_t demoted = 0u;
    uint32_t off     = first_off;
    for (uint32_t top_step = 0u; top_step < 64u && off <= file_sz && file_sz - off >= 0x20u; top_step++) {
        uint32_t sig       = t56_ld32(m, base + off);
        int32_t  child_rel = (int32_t)t56_ld32(m, base + off + 0x08u);
        int32_t  next_rel  = (int32_t)t56_ld32(m, base + off + 0x0cu);

        if (sig == 0x41545345u && child_rel > 0) { // "ESTA"
            uint32_t eoff = off + (uint32_t)child_rel;
            if (eoff > off && eoff < file_sz) {
                for (uint32_t eset_step = 0u; eset_step < 4096u && eoff <= file_sz && file_sz - eoff >= 0x20u; eset_step++) {
                    uint32_t esig    = t56_ld32(m, base + eoff);
                    int32_t  e_child = (int32_t)t56_ld32(m, base + eoff + 0x08u);
                    int32_t  e_next  = (int32_t)t56_ld32(m, base + eoff + 0x0cu);
                    int32_t  e_drel  = (int32_t)t56_ld32(m, base + eoff + 0x14u);

                    if (esig == 0x54455345u && e_child > 0 && e_drel >= 0) { // "ESET"
                        uint32_t ed = eoff + (uint32_t)e_drel;
                        if (ed >= eoff && ed <= file_sz && file_sz - ed >= 0x14u &&
                            t56_ld32(m, base + ed + 0x10u) == 0x5f706e4du) { // "Mnp_"
                            uint32_t moff = eoff + (uint32_t)e_child;
                            if (moff > eoff && moff < file_sz) {
                                for (uint32_t emtr_step = 0u; emtr_step < 256u && moff <= file_sz && file_sz - moff >= 0x20u; emtr_step++) {
                                    uint32_t msig   = t56_ld32(m, base + moff);
                                    int32_t  m_next = (int32_t)t56_ld32(m, base + moff + 0x0cu);
                                    uint32_t m_dsz  = t56_ld32(m, base + moff + 0x10u);
                                    int32_t  m_drel = (int32_t)t56_ld32(m, base + moff + 0x14u);

                                    if (msig == 0x52544d45u && m_drel >= 0 && m_dsz >= 0x964u) { // "EMTR"
                                        uint32_t md = moff + (uint32_t)m_drel;
                                        if (md >= moff && md <= file_sz && file_sz - md >= m_dsz) {
                                            if (t56_ld8(m, base + md + 0x792u) == 2u &&
                                                t56_ld32(m, base + md + 0x5cu) == 0u &&
                                                t56_ld32(m, base + md + 0x958u) == 9u) {
                                                t56_st8(m, base + md + 0x792u, 0u);
                                                demoted++;
                                            }
                                        }
                                    }
                                    if (m_next <= 0) break;
                                    uint32_t mnext = moff + (uint32_t)m_next;
                                    if (mnext <= moff || mnext >= file_sz) break;
                                    moff = mnext;
                                }
                            }
                        }
                    }
                    if (e_next <= 0) break;
                    uint32_t enext = eoff + (uint32_t)e_next;
                    if (enext <= eoff || enext >= file_sz) break;
                    eoff = enext;
                }
            }
        }
        if (next_rel <= 0) break;
        uint32_t next_off = off + (uint32_t)next_rel;
        if (next_off <= off || next_off >= file_sz) break;
        off = next_off;
    }
    return demoted;
}

static void hle_game_028ef280(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t new_sp   = saved_sp - 0x20ull;

    uint32_t demoted = t56_vfx_demote_mnp_gpuse(m, c->x[2]);
#if !defined(GAME_HOT_HLE_STANDALONE) && (defined(__WIIU__) || defined(ACNH_HOST_FULL_RUNTIME))
    if (demoted > 0u) {
        LOG("[vfx] EntryResource(id=%u): demoted %u Mnp_* GPU-SO (mode792=2->0) emitters to CPU sim\n",
            (unsigned)(uint32_t)c->x[3], (unsigned)demoted);
    }
#else
    (void)demoted;
#endif

    c->sp = new_sp;
    t56_st64(m, (uint32_t)new_sp, c->x[5]);
    uint64_t w6 = (uint64_t)(uint32_t)c->x[3];
    uint64_t w7 = (uint64_t)((uint32_t)c->x[4] & 1u);
    c->x[3] = 0ull;
    c->x[4] = 0ull;
    c->x[5] = 0ull;
    c->x[6] = w6;
    c->x[7] = w7;
    t56_call(c, 0x028ef070ull, 0x028ef2a8ull);
    c->x[0] = (uint64_t)((uint32_t)c->x[0] & 1u);
    c->sp   = saved_sp;
}

// ============================================================================
// Registration table (20 PCs)
// ============================================================================
static const GameHotHleEntry g_t56_wave_w_table[] = {
    { 0x020410c0u, hle_game_020410c0, "game_020410c0_MultiPosSound_addPosition" },
    { 0x01c20df0u, hle_game_01c20df0, "game_01c20df0_NpcAct_vt250_thunk" },
    { 0x02ad8350u, hle_game_02ad8350, "game_02ad8350_ModelUnitNW_calcIfDirty" },
    { 0x029a73d0u, hle_game_029a73d0, "game_029a73d0_PerspectiveProj_updateMtx" },
    { 0x02c4edc0u, hle_game_02c4edc0, "game_02c4edc0_xlink2_Trigger_calc" },
    { 0x02c3d310u, hle_game_02c3d310, "game_02c3d310_xlink2_AssetExecutor_calc" },
    { 0x02f5fc50u, hle_game_02f5fc50, "game_02f5fc50_PhiveCloth_calcRelativeMtx" },
    { 0x01718f90u, hle_game_01718f90, "game_01718f90_WaterModel_draw" },
    { 0x01805be0u, hle_game_01805be0, "game_01805be0_NpcActor_updateStopAnimFlag" },
    { 0x029d0770u, hle_game_029d0770, "game_029d0770_RenderBuffer_bindWrapper" },
    { 0x028d3ad0u, hle_game_028d3ad0, "game_028d3ad0_vfx_System_DrawEmitter" },
    { 0x028d3cd0u, hle_game_028d3cd0, "game_028d3cd0_vfx_System_DrawEmitterSet" },
    { 0x028f0a60u, hle_game_028f0a60, "game_028f0a60_vfx_System_DrawSortBuffer" },
    { 0x0166d490u, hle_game_0166d490, "game_0166d490_FieldUnitModelMgr_addUITileById" },
    { 0x0166d220u, hle_game_0166d220, "game_0166d220_FieldUnitModelMgr_addTileModel" },
    { 0x01667850u, hle_game_01667850, "game_01667850_FieldUnitModelMgr_clearFrameLists" },
    { 0x0166a190u, hle_game_0166a190, "game_0166a190_FieldUnitModelMgr_setupOutsideModelMaterials" },
    { 0x014dc950u, hle_game_014dc950, "game_014dc950_FieldActor_onEnter" },
    { 0x0147b2d0u, hle_game_0147b2d0, "game_0147b2d0_EventPlazaGroundActor_onEnter" },
    { 0x028ef280u, hle_game_028ef280, "game_028ef280_vfx_System_EntryResource" },
};

const GameHotHleEntry *game_hot_hle_t56_wave_w_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_t56_wave_w_table) / sizeof(g_t56_wave_w_table[0]));
    }
    return g_t56_wave_w_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void register_game_hot_hle_t56_wave_w(void) {
#define T56_CACHE_NVN(name) \
    do { \
        HostFn _fn        = nvn_lookup_proc(#name); \
        s_t56_fn_##name   = _fn; \
        s_t56_va_##name   = (_fn != NULL) ? (uint32_t)hle_register(#name, _fn) : 0u; \
        s_t56_slot_##name = 0u; \
    } while (0);
    T56_NVN_PROCS(T56_CACHE_NVN)
#undef T56_CACHE_NVN

    uint32_t count = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t56_wave_w_entries(&count);
    for (uint32_t i = 0u; i < count; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}

void game_hot_hle_t56_wave_w_register(void) {
    register_game_hot_hle_t56_wave_w();
}
#endif
