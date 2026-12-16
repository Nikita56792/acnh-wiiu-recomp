// Native C HLE implementations of Tier-54 Wave Q11 (Eng 5) ACNH v1.0.0 — 8 Hot Leaves:
//   1. 0x029a6140 (3i,   1.10% pc):  sead::RenderBuffer::bindImpl_ vtable[+0x38] thunk
//   2. 0x02a2b7d0 (25i,  0.98% pc):  gsys::RenderBuffer::apply (calls 0x029a6140, tailcalls 0x029a9960)
//   3. 0x011fd800 (25i,  0.53% pc):  ClockMgr::getDayStartDateTime (inlines 0x011fb970 & 0x011fbc00 >4 fast path)
//   4. 0x01660e80 (1i,   0.45% pc):  pure 1-insn `ret` no-op
//   5. 0x01040900 (1i,   0.42% pc):  pure 1-insn `ret` no-op
//   6. 0x01f41b20 (16i,  0.39% pc):  dual lock/guard acquire (inlines 0x02669a90 <2 fast exit)
//   7. 0x02c94520 (54i,  0.34% self): Scene/Task calc wrapper (vt[+0x50/+0x58/+0x28], heap swap 0x029892c0)
//   8. 0x02b246f0 (151i, 0.30% pc):  gsys::Layer3D shadow/projection matrix loop (0-ULP fmaf NEON -> scalar C)
//
// Hardware & contract invariants:
//   - Real retail Wii U (PPC32 big-endian Espresso) primary target.
//   - #pragma STDC FP_CONTRACT OFF (ZERO unintended FMA; explicit fmaf() ONLY for ARM64 fmla).
//   - All guest memory accesses use endian-safe le_ld*/le_st* helpers via c->mem.
//   - ZERO lwarx/stwcx., ZERO eieio/dcbt/dcbtst/dcbi, ZERO __thread/TLS.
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
#include "game_hot_hle.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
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
// Forward declarations for all 8 exported Wave Q11 HLE functions & registration
// ============================================================================
void hle_game_029a6140(Cpu *c);
void hle_game_02a2b7d0(Cpu *c);
void hle_game_011fd800(Cpu *c);
void hle_game_01660e80(Cpu *c);
void hle_game_01040900(Cpu *c);
void hle_game_01f41b20(Cpu *c);
void hle_game_02c94520(Cpu *c);
void hle_game_02b246f0(Cpu *c);

const GameHotHleEntry *game_hot_hle_t54_wave_q11_entries(uint32_t *out_count);
#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t54_wave_q11_register(void);
#endif

// ============================================================================
// Weak cross-TU direct C HLE imports (ZERO undefined weak relocs!)
// ============================================================================
#ifndef GAME_HOT_HLE_STANDALONE
#define T54_WEAK_FALLBACK(sym, pc_u64) \
    __attribute__((weak)) void sym(Cpu *c) { c->pc = (pc_u64); rt_dispatch(c); }

T54_WEAK_FALLBACK(hle_game_029a9960, 0x029a9960ull) // game_hot_hle_t2.c
#undef T54_WEAK_FALLBACK
#endif

// ============================================================================
// Endian-safe guest memory, FP/V128 & dispatch helpers
// ============================================================================
ACNH_ALWAYS_INLINE uint8_t  t54_ld8(const uint8_t *m, uint32_t a)   { return m[a]; }
ACNH_ALWAYS_INLINE uint16_t t54_ld16(const uint8_t *m, uint32_t a)  { return le_ld16(m + a); }
ACNH_ALWAYS_INLINE uint32_t t54_ld32(const uint8_t *m, uint32_t a)  { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE uint64_t t54_ld64(const uint8_t *m, uint32_t a)  { return le_ld64_off(m, a); }
ACNH_ALWAYS_INLINE uint32_t t54_ldp32(const uint8_t *m, uint32_t a) { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE float    t54_ldf32(const uint8_t *m, uint32_t a) { return le_ldf32(m + a); }

ACNH_ALWAYS_INLINE void t54_st8(uint8_t *m, uint32_t a, uint8_t v)   { m[a] = v; }
ACNH_ALWAYS_INLINE void t54_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32(m + a, v); }
ACNH_ALWAYS_INLINE void t54_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64_off(m, a, v); }
ACNH_ALWAYS_INLINE void t54_stf32(uint8_t *m, uint32_t a, float v)   { le_stf32(m + a, v); }

ACNH_ALWAYS_INLINE float t54_v_getf32(const V128 *v) {
    return le_ldf32(v->b);
}

ACNH_ALWAYS_INLINE void t54_v_setf32(V128 *v, float f) {
    memset(v->b, 0, 16);
    le_stf32(v->b, f);
}

ACNH_ALWAYS_INLINE void t54_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

ACNH_ALWAYS_INLINE void t54_tailcall(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t54_call_hle(Cpu *c, void (*fn)(Cpu *), uint64_t target, uint64_t ret_lr) {
    (void)target;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}

ACNH_ALWAYS_INLINE void t54_tailcall_hle(Cpu *c, void (*fn)(Cpu *), uint64_t target) {
    (void)target;
    fn(c);
}
#else
#define t54_call_hle(c, fn, target, ret_lr) t54_call((c), (target), (ret_lr))
#define t54_tailcall_hle(c, fn, target)     t54_tailcall((c), (target))
#endif

// ============================================================================
// 1. 0x029a6140 (3 insns, 1.10% pc): sead::RenderBuffer::bindImpl_ thunk
//    ldr x8, [x0]; ldr x2, [x8, #0x38]; br x2
// ============================================================================
ACNH_HOT void hle_game_029a6140(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint32_t       vt = t54_ldp32(m, (uint32_t)c->x[0]);
    uint64_t       fn = t54_ld64(m, vt + 0x38u);
    c->x[2]           = fn;
    t54_tailcall(c, fn);
}

// ============================================================================
// 2. 0x02a2b7d0 (25 insns, 0.98% pc): gsys::RenderBuffer::apply
//    If [x0+0x40] == 0 -> ret.
//    Else calls 0x029a6140([x0+0x18] ?: [x0+0x10], x1) and tailcalls
//    0x029a9960([x0+0x40], x1, [x0+0x18] ?: [x0+0x10]).
// ============================================================================
ACNH_HOT void hle_game_02a2b7d0(Cpu *c) {
    const uint8_t *m   = c->mem;
    uint32_t       x20 = (uint32_t)c->x[0];
    if (t54_ld64(m, x20 + 0x40u) == 0ull) {
        return;
    }

    uint64_t x19      = c->x[1];
    uint64_t saved_sp = c->sp;
    c->sp             = saved_sp - 0x20ull;

    uint64_t rb = t54_ld64(m, x20 + 0x18u);
    if (rb == 0ull) {
        rb = t54_ld64(m, x20 + 0x10u);
    }
    c->x[0] = rb;
    c->x[1] = x19;
    t54_call_hle(c, hle_game_029a6140, 0x029a6140ull, 0x02a2b800ull);

    uint64_t vp  = t54_ld64(m, x20 + 0x40u);
    uint64_t rb2 = t54_ld64(m, x20 + 0x18u);
    if (rb2 == 0ull) {
        rb2 = t54_ld64(m, x20 + 0x10u);
    }
    c->sp   = saved_sp;
    c->x[0] = vp;
    c->x[1] = x19;
    c->x[2] = rb2;
    t54_tailcall_hle(c, hle_game_029a9960, 0x029a9960ull);
}

// ============================================================================
// 3. 0x011fd800 (25 insns, 0.53% pc): ClockMgr::getDayStartDateTime
//    - Inlines 0x011fb970 (4i: *(u16*)(x0+0x4068) != 0) -> returns [x0+0x4068].
//    - Inlines 0x011fbc00 fast path ((int8_t)hour > 4 -> hour=5, min=0, sec=0).
//    - Falls back to exact 0x011fbc00 call when (int8_t)hour <= 4 (previous day).
// ============================================================================
ACNH_HOT void hle_game_011fd800(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = x19 + 0x4068u;

    if (t54_ld16(m, x20) != 0u) {
        c->x[0] = t54_ld64(m, x20);
        return;
    }

    uint64_t dt   = t54_ld64(m, x19 + 0x4060u);
    int8_t   hour = (int8_t)((dt >> 32) & 0xffu);
    if (__builtin_expect(hour > 4, 1)) {
        // Exact match to 0x011fbc54: mov w8, #5; strh w8, [x19, #4]; strb wzr, [x19, #6]; ret
        c->x[0] = (dt & 0xff000000ffffffffull) | (5ull << 32);
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x30ull);
    c->sp             = (uint64_t)sp32;
    t54_st64(m, sp32 + 8u, dt);
    c->x[0] = (uint64_t)(sp32 + 8u);
    t54_call(c, 0x011fbc00ull, 0x011fd850ull);
    c->x[0] = t54_ld64(m, sp32 + 8u);
    c->sp   = saved_sp;
}

// ============================================================================
// 4. 0x01660e80 (1 insn, 0.45% pc): pure `ret` no-op
// ============================================================================
ACNH_HOT void hle_game_01660e80(Cpu *c) {
    (void)c;
}

// ============================================================================
// 5. 0x01040900 (1 insn, 0.42% pc): pure `ret` no-op
// ============================================================================
ACNH_HOT void hle_game_01040900(Cpu *c) {
    (void)c;
}

// ============================================================================
// 6. 0x01f41b20 (16 insns, 0.39% pc): Dual lock/guard acquire
//    If [x0] == 0 || [x0+8] == 0 -> ret.
//    Else calls 0x02669a90([x0+8]) and tailcalls 0x02669a90([x0]).
//    Inlines 0x02669a90's exact 3-insn fast exit (`ldr w8,[x0]; cmp w8,#2; b.lt ret`).
// ============================================================================
ACNH_HOT void hle_game_01f41b20(Cpu *c) {
    const uint8_t *m   = c->mem;
    uint32_t       x19 = (uint32_t)c->x[0];
    uint64_t       p0  = t54_ld64(m, x19);
    if (p0 == 0ull) {
        return;
    }
    uint64_t p8 = t54_ld64(m, x19 + 8u);
    if (p8 == 0ull) {
        return;
    }

    if ((int32_t)t54_ld32(m, (uint32_t)p8) >= 2) {
        uint64_t saved_sp = c->sp;
        c->sp             = saved_sp - 0x20ull;
        c->x[0]           = p8;
        t54_call(c, 0x02669a90ull, 0x01f41b44ull);
        c->sp             = saved_sp;
        p0                = t54_ld64(m, x19);
    }

    if ((int32_t)t54_ld32(m, (uint32_t)p0) >= 2) {
        c->x[0] = p0;
        t54_tailcall(c, 0x02669a90ull);
    }
}

// ============================================================================
// 7. 0x02c94520 (54 insns, 0.34% self): Scene/Task calc wrapper
//    Runs optional vt[+0x50] / vt[+0x58] hooks, increments [x19+0xe0], sets
//    [x19+8]=4, swaps current heap via 0x029892c0, clears/sets global flags
//    at GOT[0x0431d380]/GOT[0x0431d388], runs vt[+0x28] + optional 0x02efd880,
//    and tailcalls 0x029892c0 to restore previous heap.
// ============================================================================
ACNH_HOT void hle_game_02c94520(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t x19      = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp             = saved_sp - 0x40ull;

    if (t54_ld8(m, x19 + 0x108u) != 0u) {
        uint64_t fn50 = t54_ld64(m, t54_ldp32(m, x19) + 0x50u);
        c->x[0] = (uint64_t)x19;
        t54_call(c, fn50, 0x02c94550ull);
        t54_st8(m, x19 + 0x108u, 0u);
    }

    if (t54_ld8(m, x19 + 0x109u) != 0u) {
        uint64_t fn58 = t54_ld64(m, t54_ldp32(m, x19) + 0x58u);
        c->x[0] = (uint64_t)x19;
        t54_call(c, fn58, 0x02c9456cull);
        t54_st8(m, x19 + 0x109u, 0u);
    }

    t54_st32(m, x19 + 0xe0u, t54_ld32(m, x19 + 0xe0u) + 1u);
    t54_st32(m, x19 + 8u, 4u);

    uint32_t x21_got = t54_ldp32(m, 0x042d08a8u);
    c->x[0] = t54_ld64(m, x21_got);
    c->x[1] = 0ull;
    t54_call(c, 0x029892c0ull, 0x02c94598ull);
    uint64_t prev_heap = c->x[0];

    uint32_t x22_flag = t54_ldp32(m, 0x0431d380u);
    uint32_t x23_flag = t54_ldp32(m, 0x0431d388u);
    t54_st8(m, x22_flag, 0u);
    t54_st8(m, x23_flag, 0u);

    uint64_t fn28 = t54_ld64(m, t54_ldp32(m, x19) + 0x28u);
    c->x[0] = (uint64_t)x19;
    t54_call(c, fn28, 0x02c945c4ull);

    uint64_t p110 = t54_ld64(m, x19 + 0x110u);
    if (p110 != 0ull) {
        c->x[0] = p110;
        t54_call(c, 0x02efd880ull, 0x02c945d0ull);
    }

    t54_st8(m, x22_flag, 1u);
    t54_st8(m, x23_flag, 0u);

    c->sp   = saved_sp;
    c->x[0] = t54_ld64(m, x21_got);
    c->x[1] = prev_heap;
    t54_tailcall(c, 0x029892c0ull);
}

// ============================================================================
// 8. 0x02b246f0 (151 insns, 0.30% pc): gsys::Layer3D shadow/proj matrix calc
//    0-ULP Paired-Singles SIMD (Wii U) / scalar C (#else) replacement for
//    3x4 * 4x4 NEON fmul+3x fmla, light-dir normalize (exact sqrtf NaN fallback
//    -> 0x0320e570), 0x029d9c00 UBO update, and optional 0x02a9ed70 / 0x02aaa580.
// ============================================================================
#ifdef __WIIU__
typedef union __attribute__((aligned(16))) {
    float    f[4];
    uint32_t u[4];
} T54PsVec4;

ACNH_ALWAYS_INLINE void t54_ps_stage_in4(const uint8_t *m, uint32_t va, T54PsVec4 *dst) {
    const uint8_t *p = m + va;
    dst->u[0] = le_ld32(p + 0u);
    dst->u[1] = le_ld32(p + 4u);
    dst->u[2] = le_ld32(p + 8u);
    dst->u[3] = le_ld32(p + 12u);
}

ACNH_ALWAYS_INLINE void t54_ps_stage_out4(uint8_t *m, uint32_t va, const T54PsVec4 *src) {
    uint8_t *p = m + va;
    le_st32(p + 0u,  src->u[0]);
    le_st32(p + 4u,  src->u[1]);
    le_st32(p + 8u,  src->u[2]);
    le_st32(p + 12u, src->u[3]);
}

// dst[0..2] = src[0..2] * mat[0..3] (exact ARM64 fmul + 3x fmla; 12 volatile FPRs, GQR0 = 0)
static inline void t54_ps_mul_3x4_m4(T54PsVec4 dst[3], const T54PsVec4 src[3], const T54PsVec4 mat[4]) {
    double m00, m01, m10, m11, m20, m21, m30, m31, s01, s23, t0, t1;
    __asm__ volatile(
        "psq_l     %[m00],  0(%[m]),   0, 0\n\t"
        "psq_l     %[m01],  8(%[m]),   0, 0\n\t"
        "psq_l     %[m10], 16(%[m]),   0, 0\n\t"
        "psq_l     %[m11], 24(%[m]),   0, 0\n\t"
        "psq_l     %[m20], 32(%[m]),   0, 0\n\t"
        "psq_l     %[m21], 40(%[m]),   0, 0\n\t"
        "psq_l     %[m30], 48(%[m]),   0, 0\n\t"
        "psq_l     %[m31], 56(%[m]),   0, 0\n\t"
        // Row 0
        "psq_l     %[s01],  0(%[src]), 0, 0\n\t"
        "psq_l     %[s23],  8(%[src]), 0, 0\n\t"
        "ps_muls0  %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0  %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1 %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1 %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0 %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0 %[t1],  %[m21], %[s23], %[t1]\n\t"
        "ps_madds1 %[t0],  %[m30], %[s23], %[t0]\n\t"
        "ps_madds1 %[t1],  %[m31], %[s23], %[t1]\n\t"
        "psq_st    %[t0],   0(%[dst]), 0, 0\n\t"
        "psq_st    %[t1],   8(%[dst]), 0, 0\n\t"
        // Row 1
        "psq_l     %[s01], 16(%[src]), 0, 0\n\t"
        "psq_l     %[s23], 24(%[src]), 0, 0\n\t"
        "ps_muls0  %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0  %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1 %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1 %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0 %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0 %[t1],  %[m21], %[s23], %[t1]\n\t"
        "ps_madds1 %[t0],  %[m30], %[s23], %[t0]\n\t"
        "ps_madds1 %[t1],  %[m31], %[s23], %[t1]\n\t"
        "psq_st    %[t0],  16(%[dst]), 0, 0\n\t"
        "psq_st    %[t1],  24(%[dst]), 0, 0\n\t"
        // Row 2
        "psq_l     %[s01], 32(%[src]), 0, 0\n\t"
        "psq_l     %[s23], 40(%[src]), 0, 0\n\t"
        "ps_muls0  %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0  %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1 %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1 %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0 %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0 %[t1],  %[m21], %[s23], %[t1]\n\t"
        "ps_madds1 %[t0],  %[m30], %[s23], %[t0]\n\t"
        "ps_madds1 %[t1],  %[m31], %[s23], %[t1]\n\t"
        "psq_st    %[t0],  32(%[dst]), 0, 0\n\t"
        "psq_st    %[t1],  40(%[dst]), 0, 0"
        : [m00] "=&f"(m00), [m01] "=&f"(m01), [m10] "=&f"(m10), [m11] "=&f"(m11),
          [m20] "=&f"(m20), [m21] "=&f"(m21), [m30] "=&f"(m30), [m31] "=&f"(m31),
          [s01] "=&f"(s01), [s23] "=&f"(s23), [t0]  "=&f"(t0),  [t1]  "=&f"(t1),
          "=m"(*(T54PsVec4 (*)[3])dst)
        : [m] "b"(mat), [src] "b"(src), [dst] "b"(dst),
          "m"(*(const T54PsVec4 (*)[4])mat), "m"(*(const T54PsVec4 (*)[3])src));
}
#endif

ACNH_HOT void hle_game_02b246f0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t x19      = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp             = saved_sp - 0x50ull;

    uint32_t cnt = t54_ld32(m, x19 + 0x1618u);
    if (cnt != 0u) {
        uint64_t end_off = (uint64_t)cnt * 0x7e8ull;
        uint32_t base22  = t54_ldp32(m, x19 + 0x1620u);
        for (uint64_t off21 = 0ull; off21 != end_off; off21 += 0x7e8ull) {
            uint32_t x20  = base22 + (uint32_t)off21;
            uint64_t p468 = t54_ld64(m, x20 + 0x468u);
            if (p468 == 0ull) {
                t54_st8(m, x20 + 0x5a8u, 0u);
                continue;
            }
            uint32_t p440 = t54_ldp32(m, x19 + 0x440u);
            if (t54_ld64(m, p440 + 0x6b8u) == 0ull) {
                t54_st8(m, x20 + 0x5a8u, 0u);
                continue;
            }
            if (t54_ld8(m, x20 + 0x5a9u) != 0u) {
                float s0 = t54_ldf32(m, x20 + 0x5a4u) * t54_ldf32(m, x19 + 0x438u);
                c->x[0]  = (uint64_t)x20;
                t54_v_setf32(&c->v[0], s0);
                t54_call(c, 0x02aad5d0ull, 0x02b24760ull);
                p468 = t54_ld64(m, x20 + 0x468u);
            }

            t54_st8(m, x20 + 0x5a8u, 1u);
            uint32_t x8 = (uint32_t)p468;

#ifdef __WIIU__
            T54PsVec4 mat[4], src[3], dst[3];
            t54_ps_stage_in4(m, x8  + 0x2b8u, &mat[0]);
            t54_ps_stage_in4(m, x8  + 0x2c8u, &mat[1]);
            t54_ps_stage_in4(m, x8  + 0x2d8u, &mat[2]);
            t54_ps_stage_in4(m, x8  + 0x2e8u, &mat[3]);
            t54_ps_stage_in4(m, x20 + 0x2b0u, &src[0]);
            t54_ps_stage_in4(m, x20 + 0x2c0u, &src[1]);
            t54_ps_stage_in4(m, x20 + 0x2d0u, &src[2]);

            t54_ps_mul_3x4_m4(dst, src, mat);

            t54_ps_stage_out4(m, x20 + 0x550u, &dst[0]);
            t54_ps_stage_out4(m, x20 + 0x560u, &dst[1]);
            t54_ps_stage_out4(m, x20 + 0x570u, &dst[2]);
            t54_ps_stage_out4(m, x20 + 0x580u, &mat[3]);

            // Exact copy of rows 0 (0x550), 1 (0x560), and 3 (0x580) -> 0x520/0x530/0x540
            t54_ps_stage_out4(m, x20 + 0x520u, &dst[0]);
            t54_ps_stage_out4(m, x20 + 0x530u, &dst[1]);
            t54_ps_stage_out4(m, x20 + 0x540u, &mat[3]);
#else
            float r2[4], r3[4], r4[4], r6[4];
            float a0[4], a1[4], a2[4];
            for (uint32_t k = 0u; k < 4u; k++) {
                uint32_t ko = k << 2;
                r2[k] = t54_ldf32(m, x8 + 0x2b8u + ko);
                r3[k] = t54_ldf32(m, x8 + 0x2c8u + ko);
                r4[k] = t54_ldf32(m, x8 + 0x2d8u + ko);
                r6[k] = t54_ldf32(m, x8 + 0x2e8u + ko);
                a0[k] = t54_ldf32(m, x20 + 0x2b0u + ko);
                a1[k] = t54_ldf32(m, x20 + 0x2c0u + ko);
                a2[k] = t54_ldf32(m, x20 + 0x2d0u + ko);
            }

            // Exact ARM64 fmul + 3x fmla (0-ULP fused multiply-add)
            for (uint32_t k = 0u; k < 4u; k++) {
                uint32_t ko = k << 2;
                float v5 = r2[k] * a0[0];
                v5 = fmaf(r3[k], a0[1], v5);
                v5 = fmaf(r4[k], a0[2], v5);
                v5 = fmaf(r6[k], a0[3], v5);

                float v0 = r2[k] * a1[0];
                v0 = fmaf(r3[k], a1[1], v0);
                v0 = fmaf(r4[k], a1[2], v0);
                v0 = fmaf(r6[k], a1[3], v0);

                float v1 = r2[k] * a2[0];
                v1 = fmaf(r3[k], a2[1], v1);
                v1 = fmaf(r4[k], a2[2], v1);
                v1 = fmaf(r6[k], a2[3], v1);

                t54_stf32(m, x20 + 0x550u + ko, v5);
                t54_stf32(m, x20 + 0x560u + ko, v0);
                t54_stf32(m, x20 + 0x570u + ko, v1);
                t54_stf32(m, x20 + 0x580u + ko, r6[k]);

                // Exact copy of rows 0 (0x550), 1 (0x560), and 3 (0x580) -> 0x520/0x530/0x540
                t54_stf32(m, x20 + 0x520u + ko, v5);
                t54_stf32(m, x20 + 0x530u + ko, v0);
                t54_stf32(m, x20 + 0x540u + ko, r6[k]);
            }
#endif

            // Light direction vector [x8+0x170..178] - [x8+0x148..150] + normalize (non-FMA)
            float dx = t54_ldf32(m, x8 + 0x170u) - t54_ldf32(m, x8 + 0x148u);
            float dy = t54_ldf32(m, x8 + 0x174u) - t54_ldf32(m, x8 + 0x14cu);
            float dz = t54_ldf32(m, x8 + 0x178u) - t54_ldf32(m, x8 + 0x150u);
            t54_stf32(m, x20 + 0x590u, dx);
            t54_stf32(m, x20 + 0x594u, dy);
            t54_stf32(m, x20 + 0x598u, dz);

            float len2 = ((dx * dx) + (dy * dy)) + (dz * dz);
            float len  = sqrtf(len2);
            if (__builtin_expect(len != len, 0)) {
                t54_v_setf32(&c->v[0], len2);
                t54_call(c, 0x0320e570ull, 0x02b248e0ull);
                len = t54_v_getf32(&c->v[0]);
            }
            if (len > 0.0f) {
                float inv = 1.0f / len;
                t54_stf32(m, x20 + 0x590u, inv * t54_ldf32(m, x20 + 0x590u));
                t54_stf32(m, x20 + 0x594u, inv * t54_ldf32(m, x20 + 0x594u));
                t54_stf32(m, x20 + 0x598u, inv * t54_ldf32(m, x20 + 0x598u));
            }

            uint32_t x8_u = t54_ldp32(m, x19 + 0x440u);
            c->x[0] = (uint64_t)(x20 + 0x1d0u);
            c->x[1] = (uint64_t)(x8_u + 0x578u);
            t54_call(c, 0x029d9c00ull, 0x02b248b4ull);
        }
    }

    uint64_t p428 = t54_ld64(m, x19 + 0x428u);
    if (p428 != 0ull) {
        uint32_t p08 = t54_ldp32(m, x19 + 8u);
        if (t54_ld8(m, p08 + 0x830u) != 0u &&
            (t54_ld8(m, (uint32_t)p428 + 0x5d0u) & 1u) != 0u) {
            c->x[0] = p428;
            t54_call(c, 0x02a9ed70ull, 0x02b2490cull);
        }
    }

    uint32_t p08_2 = t54_ldp32(m, x19 + 8u);
    if (t54_ld8(m, p08_2 + 0x5f0u) != 0u) {
        uint64_t p430 = t54_ld64(m, x19 + 0x430u);
        if (p430 != 0ull && t54_ld8(m, (uint32_t)p430 + 0x468u) != 0u) {
            c->x[0] = p430;
            t54_call(c, 0x02aaa580ull, 0x02b2492cull);
        }
    }

    t54_st64(m, x19 + 0x568u, 0ull);
    t54_st64(m, x19 + 0x560u, 0ull);
    c->sp = saved_sp;
}

// ============================================================================
// Registration table
// ============================================================================
static const GameHotHleEntry g_t54_wave_q11_table[] = {
    { 0x029a6140u, hle_game_029a6140, "game_029a6140_RenderBuffer_bindImpl" },
    { 0x02a2b7d0u, hle_game_02a2b7d0, "game_02a2b7d0_gsys_applyRenderBuffer" },
    { 0x011fd800u, hle_game_011fd800, "game_011fd800_ClockMgr_getDayStartDateTime" },
    { 0x01660e80u, hle_game_01660e80, "game_01660e80_cold_ret_noop" },
    { 0x01040900u, hle_game_01040900, "game_01040900_cold_ret_noop" },
    { 0x01f41b20u, hle_game_01f41b20, "game_01f41b20_dualGuardAcquire" },
    { 0x02c94520u, hle_game_02c94520, "game_02c94520_SceneTask_calcWrap" },
    { 0x02b246f0u, hle_game_02b246f0, "game_02b246f0_Layer3D_calcShadowView" },
};

const GameHotHleEntry *game_hot_hle_t54_wave_q11_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_t54_wave_q11_table) / sizeof(g_t54_wave_q11_table[0]));
    }
    return g_t54_wave_q11_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t54_wave_q11_register(void) {
    uint32_t count = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t54_wave_q11_entries(&count);
    for (uint32_t i = 0u; i < count; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
