// Native C HLE implementations of Tier-3 ACNH v1.0.0 gameplay hotspots.
// All guest memory accesses use c->mem + Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// FP contraction is disabled so separate ARM64 fmul+fadd/fsub stay 0-ULP bit-exact;
// ARM64 fmla/fmls instructions explicitly use fmaf().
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
#include "game_hot_hle_t3.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "acnh_perf_hooks.h"
#include "rt.h"
extern bool acnh_perf_is_shadow_skipped(void);
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

#ifdef __WIIU__
extern float __ieee754_sqrtf(float);
static inline float t3_sqrtf(float x) { return __ieee754_sqrtf(x); }
#else
static inline float t3_sqrtf(float x) { return sqrtf(x); }
#endif

// ============================================================================
// Common endian-safe & ARM64-exact scalar helpers (32-bit compact guest VA)
// ============================================================================

static inline uint8_t  m_ld8(const uint8_t *m, uint32_t a)  { return le_ld8(m + a); }
static inline uint16_t m_ld16(const uint8_t *m, uint32_t a) { return le_ld16(m + a); }
static inline uint32_t m_ld32(const uint8_t *m, uint32_t a) { return le_ld32(m + a); }
static inline uint64_t m_ld64(const uint8_t *m, uint32_t a) { return le_ld64(m + a); }
static inline uint32_t m_ldp32(const uint8_t *m, uint32_t a){ return le_ld32(m + a); }
static inline float    m_ldf32(const uint8_t *m, uint32_t a){ return le_ldf32(m + a); }
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_INLINE_TEST)
static inline double   m_ldf64(const uint8_t *m, uint32_t a){ return le_ldf64(m + a); }
#endif

static inline void m_st8(uint8_t *m, uint32_t a, uint8_t v)   { le_st8(m + a, v); }
static inline void m_st16(uint8_t *m, uint32_t a, uint16_t v) { le_st16(m + a, v); }
static inline void m_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32(m + a, v); }
static inline void m_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64(m + a, v); }
static inline void m_stf32(uint8_t *m, uint32_t a, float v)   { le_stf32(m + a, v); }

static inline uint32_t f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

// Exact AArch64 FCVTZS (32-bit signed int, round toward zero, saturate, NaN -> 0)
__attribute__((noinline))
static int32_t arm_fcvtzs_f32(float f) {
    if (isnan(f)) return 0;
    if (f >= 2147483648.0f) return INT32_MAX;
    if (f <= -2147483648.0f) return INT32_MIN;
    return (int32_t)f;
}

// Exact AArch64 ASR w, w, #imm (arithmetic shift right)
static inline int32_t arm_asr32(int32_t v, uint32_t sh) {
    uint32_t s = sh & 31u;
    if (s == 0u) return v;
    if (v < 0) return (int32_t)(~((~(uint32_t)v) >> s));
    return (int32_t)((uint32_t)v >> s);
}

// Exact AArch64 FMIN (propagates NaN, -0.0 < +0.0)
static inline float arm_fmin_f32(float a, float b) {
    if (isnan(a)) return a;
    if (isnan(b)) return b;
    if (a < b) return a;
    if (b < a) return b;
    return (f32_to_u32(a) == 0x80000000u) ? a : b;
}

__attribute__((noinline))
static int32_t half_floor_arm64(int32_t raw) {
    float s0 = (float)raw * 0.5f;
    int32_t w8 = arm_fcvtzs_f32(s0);
    float s3 = (float)w8;
    uint32_t adj = ((s0 != s3) && (s0 < 0.0f)) ? 1u : 0u;
    return (int32_t)((uint32_t)w8 - adj);
}

static inline void copy_u64s(uint8_t *m, uint32_t dst, uint32_t src, uint32_t count) {
    for (uint32_t i = 0u; i < count; i++) {
        m_st64(m, dst + (i << 3), m_ld64(m, src + (i << 3)));
    }
}

// ============================================================================
// Cluster 1: Ultra-hot pure leaf utilities
//   0x02990780, 0x01568070, 0x01568360, 0x02ad78f0, 0x0171d660
// ============================================================================

// 0x02990780 (5 insns): string buffer null terminator
void hle_game_02990780(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t ptr = m_ldp32(m, x0 + 8u);
    uint32_t len = m_ld32(m, x0 + 0x10u);
    m_st8(m, ptr + len - 1u, 0u);
}

// 0x01568070 (13 insns): GridCoord copy constructor
void hle_game_01568070(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t x1 = (uint32_t)c->x[1];
    m_st64(m, x0, m_ld64(m, 0x042d1598u) + 0x10ull);
    m_st32(m, x0 + 8u,  m_ld32(m, x1 + 8u));
    m_st32(m, x0 + 12u, m_ld32(m, x1 + 12u));
    m_st64(m, x0, m_ld64(m, 0x042e49e8u) + 0x10ull);
}

// 0x01568360 (14 insns): gridToWorld (10-unit grid -> world X, Z center)
void hle_game_01568360(Cpu *c) {
    uint8_t *m     = c->mem;
    uint32_t x0    = (uint32_t)c->x[0];
    uint64_t x1_64 = c->x[1];
    if (x1_64 == 0ull) return;
    uint32_t x1 = (uint32_t)x1_64;
    float fx = (float)(int32_t)m_ld32(m, x0 + 8u);
    m_stf32(m, x1,      (fx * 10.0f) + 5.0f);
    float fz = (float)(int32_t)m_ld32(m, x0 + 12u);
    m_stf32(m, x1 + 8u, (fz * 10.0f) + 5.0f);
}

// 0x02ad78f0 (17 insns): bone 4x4 column-major -> 3x4 row-major transpose
void hle_game_02ad78f0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t x1 = (uint32_t)c->x[1];
    int32_t  w2 = (int32_t)c->x[2];

    uint32_t skel = m_ldp32(m, x0 + 0x110u);
    uint32_t mtx  = m_ldp32(m, skel + 0x20u) + (uint32_t)(w2 << 6);

    uint32_t r0c0 = m_ld32(m, mtx + 0x00u), r1c0 = m_ld32(m, mtx + 0x04u), r2c0 = m_ld32(m, mtx + 0x08u);
    uint32_t r0c1 = m_ld32(m, mtx + 0x10u), r1c1 = m_ld32(m, mtx + 0x14u), r2c1 = m_ld32(m, mtx + 0x18u);
    uint32_t r0c2 = m_ld32(m, mtx + 0x20u), r1c2 = m_ld32(m, mtx + 0x24u), r2c2 = m_ld32(m, mtx + 0x28u);
    uint32_t r0c3 = m_ld32(m, mtx + 0x30u), r1c3 = m_ld32(m, mtx + 0x34u), r2c3 = m_ld32(m, mtx + 0x38u);

    m_st32(m, x1 + 0x00u, r0c0); m_st32(m, x1 + 0x04u, r0c1); m_st32(m, x1 + 0x08u, r0c2); m_st32(m, x1 + 0x0cu, r0c3);
    m_st32(m, x1 + 0x10u, r1c0); m_st32(m, x1 + 0x14u, r1c1); m_st32(m, x1 + 0x18u, r1c2); m_st32(m, x1 + 0x1cu, r1c3);
    m_st32(m, x1 + 0x20u, r2c0); m_st32(m, x1 + 0x24u, r2c1); m_st32(m, x1 + 0x28u, r2c2); m_st32(m, x1 + 0x2cu, r2c3);
}

// 0x0171d660 (43 insns -> pure leaf): field grid clamped cell lookup
void hle_game_0171d660(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19     = (uint32_t)c->x[0];
    uint32_t x20     = (uint32_t)c->x[1];

    uint32_t rect  = m_ldp32(m, x19 + 0xb40u);
    int32_t  min_x = (int32_t)m_ld32(m, rect + 0x10u);
    int32_t  min_y = (int32_t)m_ld32(m, rect + 0x14u);
    int32_t  max_x = (int32_t)m_ld32(m, rect + 0x20u);
    int32_t  max_y = (int32_t)m_ld32(m, rect + 0x24u);

    int32_t  px = (int32_t)m_ld32(m, x20 + 8u);
    int32_t  py = (int32_t)m_ld32(m, x20 + 12u);

    int32_t  tx = (px > max_x) ? max_x : px;
    int32_t  cx = (px < min_x) ? min_x : tx;
    int32_t  ty = (py > max_y) ? max_y : py;
    int32_t  cy = (py < min_y) ? min_y : ty;

    uint32_t w10 = m_ld32(m, x19 + 0xb08u);
    uint32_t dx  = ((uint32_t)cx - (uint32_t)min_x) - (uint32_t)min_x;
    uint64_t buf = m_ld64(m, x19 + 0xb10u);
    if (w10 <= dx) {
        c->x[0] = buf;
        return;
    }
    uint32_t dy  = ((uint32_t)cy - (uint32_t)min_y) - (uint32_t)min_y;
    uint32_t w11 = m_ld32(m, x19 + 0xb0cu);
    if (w11 <= dy) {
        c->x[0] = buf;
        return;
    }
    int32_t idx = (int32_t)(dy * w10 + dx);
    c->x[0] = buf + (uint64_t)((int64_t)idx * 0x1cLL);
}

// ============================================================================
// Cluster 2: RTTI dispatch & compact loops
//   0x0175cdb0, 0x02ad8170, 0x0295a1d0, 0x02abd050
// ============================================================================

__attribute__((noinline))
static int rtti_check_slot(Cpu *c, uint64_t target,
                           uint32_t guard_got, uint32_t type_got, uint32_t vtbl_got) {
    uint8_t *m          = c->mem;
    uint32_t guard_addr = m_ldp32(m, guard_got);
    if ((m_ld8(m, guard_addr) & 1u) == 0u) {
        c->x[0] = (uint64_t)guard_addr;
        guest_call(c, 0x0320e3e0ull); // __cxa_guard_acquire
        if ((uint32_t)c->x[0] != 0u) {
            uint64_t v      = m_ld64(m, vtbl_got) + 0x10ull;
            uint32_t t_addr = m_ldp32(m, type_got);
            m_st64(m, t_addr, v);
            c->x[0] = (uint64_t)guard_addr;
            guest_call(c, 0x0320e3f0ull); // __cxa_guard_release
        }
    }
    return (target == m_ld64(m, type_got)) ? 1 : 0;
}

// 0x0175cdb0 (40 + 134 insns): 5-type RTTI isDerivedFrom chain (with tail 0x0175cf50)
void hle_game_0175cdb0(Cpu *c) {
    uint64_t target = c->x[1];
    if (rtti_check_slot(c, target, 0x042e8180u, 0x042e8188u, 0x042e8190u) ||
        rtti_check_slot(c, target, 0x042e8220u, 0x042e8228u, 0x042e8240u) ||
        rtti_check_slot(c, target, 0x042e8230u, 0x042e8238u, 0x042e8248u) ||
        rtti_check_slot(c, target, 0x042e8160u, 0x042e8168u, 0x042e8170u) ||
        rtti_check_slot(c, target, 0x042e8210u, 0x042e8218u, 0x042d0520u)) {
        c->x[0] = 1ull;
    } else {
        c->x[0] = 0ull;
    }
}

// 0x02ad8170 (65 insns, 1 call 0x0295f880): scale 3x4 mtx -> 4x4 transposed & apply
void hle_game_02ad8170(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x1  = (uint32_t)c->x[1];
    uint32_t x2  = (uint32_t)c->x[2];

    float sx = m_ldf32(m, x2 + 0u);
    float sy = m_ldf32(m, x2 + 4u);
    float sz = m_ldf32(m, x2 + 8u);

    float r0c0 = m_ldf32(m, x1 + 0x00u) * sx;
    float r0c1 = m_ldf32(m, x1 + 0x04u) * sy;
    float r0c2 = m_ldf32(m, x1 + 0x08u) * sz;
    uint32_t r0c3 = m_ld32(m, x1 + 0x0cu);

    float r1c0 = sx * m_ldf32(m, x1 + 0x10u);
    float r1c1 = sy * m_ldf32(m, x1 + 0x14u);
    float r1c2 = sz * m_ldf32(m, x1 + 0x18u);
    uint32_t r1c3 = m_ld32(m, x1 + 0x1cu);

    float r2c0 = sx * m_ldf32(m, x1 + 0x20u);
    float r2c1 = sy * m_ldf32(m, x1 + 0x24u);
    float r2c2 = sz * m_ldf32(m, x1 + 0x28u);
    uint32_t r2c3 = m_ld32(m, x1 + 0x2cu);

    m_st8(m, x19 + 0x2e0u, (uint8_t)(m_ld8(m, x19 + 0x2e0u) & 0xdfu));

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x60ull);
    c->sp             = (uint64_t)sp_va;

    // 4x4 column-major matrix on stack: col0..col3, 4th component = 0
    m_stf32(m, sp_va + 0x00u, r0c0); m_stf32(m, sp_va + 0x04u, r1c0); m_stf32(m, sp_va + 0x08u, r2c0); m_st32(m, sp_va + 0x0cu, 0u);
    m_stf32(m, sp_va + 0x10u, r0c1); m_stf32(m, sp_va + 0x14u, r1c1); m_stf32(m, sp_va + 0x18u, r2c1); m_st32(m, sp_va + 0x1cu, 0u);
    m_stf32(m, sp_va + 0x20u, r0c2); m_stf32(m, sp_va + 0x24u, r1c2); m_stf32(m, sp_va + 0x28u, r2c2); m_st32(m, sp_va + 0x2cu, 0u);
    m_st32(m,  sp_va + 0x30u, r0c3); m_st32(m,  sp_va + 0x34u, r1c3); m_st32(m,  sp_va + 0x38u, r2c3); m_st32(m, sp_va + 0x3cu, 0u);

    c->x[0] = (uint64_t)(x19 + 0xd8u);
    c->x[1] = (uint64_t)sp_va;
    guest_call(c, 0x0295f880ull);
    c->sp = saved_sp;

    m_st8(m, x19 + 0x2e0u, (uint8_t)(m_ld8(m, x19 + 0x2e0u) | 0x12u));
}

// 0x0295a1d0 (39 insns, inlines verified native C 0x0295a910 per bone): skeletal anim dispatch loop
void hle_game_0295a1d0(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t x20     = (uint32_t)c->x[0];
    uint32_t x19     = (uint32_t)c->x[1];
    uint32_t cnt     = m_ld16(m, x19 + 0x64u);
    if (cnt == 0u) return;

    V128     v8  = c->v[0];
    uint32_t x21 = m_ldp32(m, x19 + 0x48u);
    uint64_t x22 = m_ld64(m, x20);

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_INLINE_TEST)
    float    w          = v_getf32(&v8, 0);
    uint32_t half_round = m_ld32(m, m_ldp32(m, 0x043179e0u));
    float    float_pi   = m_ldf32(m, m_ldp32(m, 0x04317890u));
    float    scale      = (float)half_round / float_pi;
    float    k_frac     = m_ldf32(m, 0x039d5c7cu);
    uint32_t tbl        = m_ldp32(m, 0x043179e8u);
    uint32_t pow_mode   = (uint32_t)(m_ld8(m, x20 + 0xcu) & 1u);
    uint32_t dst_base   = (uint32_t)x22;

    for (uint32_t i = 0u; i < cnt; i++) {
        uint32_t arr = m_ldp32(m, x19 + 0x58u);
        uint32_t w8  = m_ld32(m, arr + (i << 2));
        if ((w8 & 0x80000000u) == 0u) {
            uint32_t w3 = w8 & 0x7fffu;
            if (w3 != 0x7fffu) {
                if (__builtin_expect(pow_mode != 0u, 0)) {
                    c->v[0] = v8;
                    c->x[0] = (uint64_t)x20;
                    c->x[1] = x22;
                    c->x[2] = (uint64_t)x21;
                    c->x[3] = (uint64_t)w3;
                    hle_game_0295a910(c);
                } else {
                    float ax = m_ldf32(m, x21 + 0x20u);
                    float ay = m_ldf32(m, x21 + 0x24u);
                    float az = m_ldf32(m, x21 + 0x28u);

                    float fa0 = ax * scale;
                    int64_t ix0 = isnan(fa0) ? 0 : (fa0 >= 9223372036854775808.0f ? INT64_MAX : (fa0 <= -9223372036854775808.0f ? INT64_MIN : (int64_t)fa0));
                    uint32_t e0 = tbl + (((uint32_t)((uint64_t)ix0 >> 24) & 0xffu) << 4);
                    float    f0 = (float)((uint32_t)ix0 & 0xffffffu) * k_frac;
                    float    sx = m_ldf32(m, e0 + 0x0u) + (f0 * m_ldf32(m, e0 + 0x8u));
                    float    cx = m_ldf32(m, e0 + 0x4u) + (m_ldf32(m, e0 + 0xcu) * f0);

                    float fa1 = ay * scale;
                    int64_t ix1 = isnan(fa1) ? 0 : (fa1 >= 9223372036854775808.0f ? INT64_MAX : (fa1 <= -9223372036854775808.0f ? INT64_MIN : (int64_t)fa1));
                    uint32_t e1 = tbl + (((uint32_t)((uint64_t)ix1 >> 24) & 0xffu) << 4);
                    float    f1 = (float)((uint32_t)ix1 & 0xffffffu) * k_frac;
                    float    sy = m_ldf32(m, e1 + 0x0u) + (f1 * m_ldf32(m, e1 + 0x8u));
                    float    cy = m_ldf32(m, e1 + 0x4u) + (m_ldf32(m, e1 + 0xcu) * f1);

                    float fa2 = az * scale;
                    int64_t ix2 = isnan(fa2) ? 0 : (fa2 >= 9223372036854775808.0f ? INT64_MAX : (fa2 <= -9223372036854775808.0f ? INT64_MIN : (int64_t)fa2));
                    uint32_t e2 = tbl + (((uint32_t)((uint64_t)ix2 >> 24) & 0xffu) << 4);
                    float    f2 = (float)((uint32_t)ix2 & 0xffffffu) * k_frac;
                    float    sz = m_ldf32(m, e2 + 0x0u) + (f2 * m_ldf32(m, e2 + 0x8u));
                    float    cz = m_ldf32(m, e2 + 0x4u) + (m_ldf32(m, e2 + 0xcu) * f2);

                    float s5   = cx * cy;
                    float s3_t = sx * sz;
                    float s0_t = cz * sx;
                    float v7_0 = sy * sz;
                    float v7_1 = (s5 * sz) - s0_t;
                    float v7_2 = (cx * cz) + (cy * s3_t);
                    float v1_0 = cz * sy;
                    float v1_1 = (cz * s5) + s3_t;
                    float v1_2 = (cy * s0_t) - (cx * sz);

                    uint32_t dst = dst_base + w3 * 0x50u;
                    m_stf32(m, dst + 0x20u, m_ldf32(m, dst + 0x20u) + (v7_0 * w));
                    m_stf32(m, dst + 0x24u, m_ldf32(m, dst + 0x24u) + (v7_1 * w));
                    m_stf32(m, dst + 0x28u, m_ldf32(m, dst + 0x28u) + (v7_2 * w));
                    m_stf32(m, dst + 0x2cu, m_ldf32(m, dst + 0x2cu) + (0.0f * w));

                    m_stf32(m, dst + 0x30u, m_ldf32(m, dst + 0x30u) + (v1_0 * w));
                    m_stf32(m, dst + 0x34u, m_ldf32(m, dst + 0x34u) + (v1_1 * w));
                    m_stf32(m, dst + 0x38u, m_ldf32(m, dst + 0x38u) + (v1_2 * w));
                    m_stf32(m, dst + 0x3cu, m_ldf32(m, dst + 0x3cu) + (0.0f * w));

                    m_stf32(m, dst + 0x00u, m_ldf32(m, dst + 0x00u) + (w * m_ldf32(m, x21 + 0x04u)));
                    m_stf32(m, dst + 0x04u, m_ldf32(m, dst + 0x04u) + (w * m_ldf32(m, x21 + 0x08u)));
                    m_stf32(m, dst + 0x08u, m_ldf32(m, dst + 0x08u) + (w * m_ldf32(m, x21 + 0x0cu)));
                    m_stf32(m, dst + 0x0cu, m_ldf32(m, dst + 0x0cu) + (w * 0.0f));

                    m_stf32(m, dst + 0x10u, m_ldf32(m, dst + 0x10u) + (w * m_ldf32(m, x21 + 0x10u)));
                    m_stf32(m, dst + 0x14u, m_ldf32(m, dst + 0x14u) + (w * m_ldf32(m, x21 + 0x14u)));
                    m_stf32(m, dst + 0x18u, m_ldf32(m, dst + 0x18u) + (w * m_ldf32(m, x21 + 0x18u)));
                    m_stf32(m, dst + 0x1cu, m_ldf32(m, dst + 0x1cu) + (w * 0.0f));

                    float prev_w = m_ldf32(m, dst + 0x44u);
                    m_st32(m, dst + 0x40u, m_ld32(m, dst + 0x40u) | ~m_ld32(m, x21));
                    m_stf32(m, dst + 0x44u, prev_w + w);
                }
            }
        }
        x21 += 0x30u;
    }
#else
    for (uint32_t i = 0u; i < cnt; i++) {
        uint32_t arr = m_ldp32(m, x19 + 0x58u);
        uint32_t w8  = m_ld32(m, arr + (i << 2));
        if ((w8 & 0x80000000u) == 0u) {
            uint32_t w3 = w8 & 0x7fffu;
            if (w3 != 0x7fffu) {
                c->v[0] = v8;
                c->x[0] = (uint64_t)x20;
                c->x[1] = x22;
                c->x[2] = (uint64_t)x21;
                c->x[3] = (uint64_t)w3;
                guest_call(c, 0x0295a910ull);
            }
        }
        x21 += 0x30u;
    }
#endif
}

// 0x02abd050 (65 insns): scene object RTTI filter & update loop
void hle_game_02abd050(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];

    if ((int32_t)m_ld32(m, x20 + 0x80u) < 1) return;
    uint32_t cnt = m_ld32(m, x20 + 8u);
    if (cnt == 0u) return;

    uint32_t x26 = m_ldp32(m, x20 + 0x10u) + 0x10u;
    uint32_t x22 = m_ldp32(m, 0x042e8440u);
    uint32_t x23 = m_ldp32(m, 0x042e8448u);
    uint64_t x27 = m_ld64(m, 0x042e8450u) + 0x10ull;

    for (uint32_t i = 0u; i < cnt; i++, x26 += 0x18u) {
        if (m_ld16(m, x26) == 0u) continue;
        uint32_t list   = m_ldp32(m, x19 + 0x38u);
        uint32_t slot   = m_ldp32(m, list + (i << 3));
        uint64_t x24_64 = m_ld64(m, slot);
        if ((m_ld8(m, x22) & 1u) == 0u) {
            c->x[0] = (uint64_t)x22;
            guest_call(c, 0x0320e3e0ull);
            if ((uint32_t)c->x[0] != 0u) {
                m_st64(m, x23, x27);
                c->x[0] = (uint64_t)x22;
                guest_call(c, 0x0320e3f0ull);
            }
        }
        if (x24_64 == 0ull) continue;
        uint32_t x24  = (uint32_t)x24_64;
        uint32_t vtbl = m_ldp32(m, x24);
        uint64_t vfn  = m_ld64(m, vtbl);
        c->x[0] = x24_64;
        c->x[1] = (uint64_t)x23;
        guest_call(c, vfn);
        if ((c->x[0] & 1ull) == 0ull) continue;
        m_st8(m, x24 + 0x2e0u, (uint8_t)(m_ld8(m, x24 + 0x2e0u) | 0x20u));
        c->x[0] = (uint64_t)x20;
        c->x[1] = (uint64_t)i;
        c->x[2] = x24_64;
        guest_call(c, 0x02abd170ull);
    }
}

// ============================================================================
// Cluster 3: g3d Skeleton world matrix & skeletal anim Euler->Mat34 (pure leaf)
//   0x02960c30, 0x02959320
// ============================================================================

__attribute__((noinline))
static void g3d_affine_mul_4x4(uint8_t *m, uint32_t dst,
                               const float p[16], const float l[16]) {
    for (uint32_t col = 0u; col < 3u; col++) {
        float lx = l[col * 4u + 0u];
        float ly = l[col * 4u + 1u];
        float lz = l[col * 4u + 2u];
        for (uint32_t r = 0u; r < 4u; r++) {
            float v = fmaf(p[8u + r], lz, fmaf(p[4u + r], ly, p[r] * lx));
            m_stf32(m, dst + (col << 4) + (r << 2), v);
        }
    }
    float tx = l[12], ty = l[13], tz = l[14];
    for (uint32_t r = 0u; r < 4u; r++) {
        float v = fmaf(p[8u + r], tz, fmaf(p[4u + r], ty, p[r] * tx));
        m_stf32(m, dst + 0x30u + (r << 2), p[12u + r] + v);
    }
}

static inline void load_f16(const uint8_t *m, uint32_t va, float out[16]) {
    for (uint32_t i = 0u; i < 16u; i++) out[i] = m_ldf32(m, va + (i << 2));
}

#ifndef GAME_HOT_HLE_STANDALONE
typedef struct SkelPrevX1Entry {
    uint32_t skel_va;
    uint32_t seen_runs;
    float    px, py, pz;
    float    rx, ry, rz;
} SkelPrevX1Entry;

static SkelPrevX1Entry s_skel_prev_x1[256];
#endif

// 0x02960c30 (227 insns, pure leaf): g3d::SkeletonObj::CalculateWorldMatrix
void hle_game_02960c30(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t x1  = (uint32_t)c->x[1];
    uint32_t x9  = m_ldp32(m, x0 + 0x18u);
    uint32_t x10 = m_ldp32(m, x0 + 0x20u);
    uint32_t w8  = m_ld16(m, x0 + 0x50u);

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave 20 skeleton stagger fix: compare incoming root matrix x1 against cached previous x1
    // (NOT x10, which equals x1 * bone0_local and never matches when bone 0 has non-identity local!).
    // 256-entry direct-mapped cache keyed by skel_va with 4-frame warmup allows strictly
    // off-screen rigs to stagger at 15 Hz. A static root alone never gates visible bones.
    if (w8 >= 2u) {
        float px = m_ldf32(m, x1 + 0x30u);
        float py = m_ldf32(m, x1 + 0x34u);
        float pz = m_ldf32(m, x1 + 0x38u);
        float rx = m_ldf32(m, x1 + 0x00u);
        float ry = m_ldf32(m, x1 + 0x04u);
        float rz = m_ldf32(m, x1 + 0x08u);
        if (isfinite(px) && isfinite(py) && isfinite(pz) &&
            isfinite(rx) && isfinite(ry) && isfinite(rz)) {
            SkelPrevX1Entry *e = &s_skel_prev_x1[((x0 >> 6) ^ (x0 >> 14)) & 255u];
            if (e->skel_va != x0) {
                e->skel_va   = x0;
                e->seen_runs = 1u;
                e->px = px; e->py = py; e->pz = pz;
                e->rx = rx; e->ry = ry; e->rz = rz;
            } else {
                float dx  = fabsf(px - e->px);
                float dy  = fabsf(py - e->py);
                float dz  = fabsf(pz - e->pz);
                float drx = fabsf(rx - e->rx);
                float dry = fabsf(ry - e->ry);
                float drz = fabsf(rz - e->rz);
                bool stationary = (dx < 0.005f && dy < 0.005f && dz < 0.005f &&
                                   drx < 0.005f && dry < 0.005f && drz < 0.005f);
                // A stationary root does not imply stationary bones: NPC parts and animated
                // props can have <=24 bones and change their local pose every frame. Preserve
                // full-rate world-matrix evaluation for every visible skeleton; only the
                // strictly behind-camera rig predicate can suppress an evaluation.
                if (e->seen_runs >= 4u &&
                    acnh_perf_should_stagger_skel_distant_rig((uint64_t)x0, px, py, pz, stationary)) {
                    return;
                }
                e->px = px; e->py = py; e->pz = pz;
                e->rx = rx; e->ry = ry; e->rz = rz;
                if (dx > 5.0f || dy > 5.0f || dz > 5.0f) {
                    e->seen_runs = 1u;
                } else if (e->seen_runs < 4u) {
                    e->seen_runs++;
                }
            }
        }
    }
#endif

    uint32_t f0 = m_ld32(m, x9);
    if ((~f0 & 0x0c000000u) == 0u) {
        copy_u64s(m, x10, x1, 8u);
    } else {
        float p[16], l[16];
        load_f16(m, x1, p);
        load_f16(m, x9 + 0x20u, l);
        g3d_affine_mul_4x4(m, x10, p, l);
    }

    f0 = m_ld32(m, x9);
    uint32_t f0_new = (f0 & 0x0fffffffu) | (((f0 >> 24) & 3u) << 28);
    m_st32(m, x9, f0_new);

    if (w8 >= 2u) {
        uint32_t res_base = m_ldp32(m, x0 + 0x10u);
        uint32_t rem = w8 - 1u;
        for (uint32_t k = 0u; k < rem; k++) {
            uint32_t res   = res_base + k * 0x60u;
            uint32_t child = m_ld16(m, res + 0x88u);
            uint32_t par   = m_ld16(m, res + 0x8au);

            uint32_t c_loc = x9  + child * 0x60u;
            uint32_t p_loc = x9  + par   * 0x60u;
            uint32_t c_wld = x10 + child * 0x40u;
            uint32_t p_wld = x10 + par   * 0x40u;

            uint32_t pf = m_ld32(m, p_loc);
            uint32_t cf = m_ld32(m, c_loc);
            uint32_t nf = ((pf & (cf << 4)) & 0xf0000000u) | (cf & 0x0fffffffu);
            m_st32(m, c_loc, nf);

            uint32_t pf2 = m_ld32(m, p_loc);
            if ((~cf & 0x0c000000u) == 0u) {
                if ((cf & 0x00800000u) != 0u || (~pf2 & 0x03000000u) == 0u) {
                    copy_u64s(m, c_wld, p_wld, 8u);
                } else {
                    float sx = m_ldf32(m, p_loc + 0x10u);
                    float sy = m_ldf32(m, p_loc + 0x14u);
                    float sz = m_ldf32(m, p_loc + 0x18u);
                    float p[16];
                    load_f16(m, p_wld, p);
                    for (uint32_t r = 0u; r < 4u; r++) {
                        m_stf32(m, c_wld + 0x00u + (r << 2), p[0u  + r] * sx);
                        m_stf32(m, c_wld + 0x10u + (r << 2), p[4u  + r] * sy);
                        m_stf32(m, c_wld + 0x20u + (r << 2), p[8u  + r] * sz);
                        m_stf32(m, c_wld + 0x30u + (r << 2), p[12u + r]);
                    }
                }
            } else if ((~pf2 & 0x03000000u) == 0u) {
                float p[16], l[16];
                load_f16(m, p_wld, p);
                load_f16(m, c_loc + 0x20u, l);
                g3d_affine_mul_4x4(m, c_wld, p, l);
            } else if ((cf & 0x00800000u) == 0u) {
                float sx = m_ldf32(m, p_loc + 0x10u);
                float sy = m_ldf32(m, p_loc + 0x14u);
                float sz = m_ldf32(m, p_loc + 0x18u);
                float p[16], l[16];
                load_f16(m, p_wld, p);
                for (uint32_t r = 0u; r < 4u; r++) {
                    p[0u + r] *= sx;
                    p[4u + r] *= sy;
                    p[8u + r] *= sz;
                }
                load_f16(m, c_loc + 0x20u, l);
                g3d_affine_mul_4x4(m, c_wld, p, l);
            } else {
                // Segment scale compensate: scale child local translation by parent scale
                float p[16], l[16];
                load_f16(m, c_loc + 0x20u, l);
                for (uint32_t r = 0u; r < 4u; r++) {
                    l[12u + r] *= m_ldf32(m, p_loc + 0x10u + (r << 2));
                }
                load_f16(m, p_wld, p);
                g3d_affine_mul_4x4(m, c_wld, p, l);
            }
        }
    }

    // Apply per-bone local scale to world matrices
    for (uint32_t i = 0u; i < w8; i++) {
        uint32_t loc = x9  + i * 0x60u;
        uint32_t wld = x10 + i * 0x40u;
        if ((~m_ld32(m, loc) & 0x03000000u) != 0u) {
            float sx = m_ldf32(m, loc + 0x10u);
            float sy = m_ldf32(m, loc + 0x14u);
            float sz = m_ldf32(m, loc + 0x18u);
            for (uint32_t r = 0u; r < 4u; r++) {
                m_stf32(m, wld + 0x00u + (r << 2), m_ldf32(m, wld + 0x00u + (r << 2)) * sx);
                m_stf32(m, wld + 0x10u + (r << 2), m_ldf32(m, wld + 0x10u + (r << 2)) * sy);
                m_stf32(m, wld + 0x20u + (r << 2), m_ldf32(m, wld + 0x20u + (r << 2)) * sz);
            }
        }
    }
}

// 0x02959320 (178 insns, pure leaf): g3d::SkeletalAnimObj Euler->Mat34 SIMD sin/cos polynomial
void hle_game_02959320(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t x1 = (uint32_t)c->x[1];
    uint32_t cnt = m_ld16(m, x0 + 0x64u);
    if (cnt == 0u) return;

    float c_inv2pi = m_ldf32(m, m_ldp32(m, 0x04317868u));
    float c_2pi    = m_ldf32(m, m_ldp32(m, 0x04317870u));
    float c_halfpi = m_ldf32(m, m_ldp32(m, 0x04317878u));
    float c_pi     = m_ldf32(m, m_ldp32(m, 0x04317890u));
    float neg_hpi  = -c_halfpi;
    float neg_pi   = -c_pi;

    uint32_t p_sin = m_ldp32(m, 0x04317880u);
    float s_c0 = -m_ldf32(m, p_sin + 0x00u);
    float s_c1 =  m_ldf32(m, p_sin + 0x04u);
    float s_c2 = -m_ldf32(m, p_sin + 0x08u);
    float s_c3 =  m_ldf32(m, p_sin + 0x0cu);
    float s_c4 = -m_ldf32(m, p_sin + 0x10u);

    uint32_t p_cos = m_ldp32(m, 0x04317888u);
    float c_c0 = -m_ldf32(m, p_cos + 0x00u);
    float c_c1 =  m_ldf32(m, p_cos + 0x04u);
    float c_c2 = -m_ldf32(m, p_cos + 0x08u);
    float c_c3 =  m_ldf32(m, p_cos + 0x0cu);
    float c_c4 = -m_ldf32(m, p_cos + 0x10u);

    uint32_t src_base = m_ldp32(m, x0 + 0x48u);
    uint32_t dst_base = m_ldp32(m, x1 + 0x18u);

    for (uint32_t i = 0u; i < cnt; i++) {
        uint32_t idx_arr = m_ldp32(m, x0 + 0x58u);
        uint32_t w14     = m_ld32(m, idx_arr + (i << 2));
        if ((w14 & 0x80000000u) != 0u) continue;
        uint32_t bidx = w14 & 0x7fffu;
        if (bidx == 0x7fffu) continue;

        uint32_t src = src_base + i * 0x30u;
        uint32_t dst = dst_base + bidx * 0x60u;

        // Copy flag bits [27:23]
        uint32_t df = m_ld32(m, dst);
        uint32_t sf = m_ld32(m, src);
        df = (df & ~0x0f800000u) | (sf & 0x0f800000u);
        m_st32(m, dst, df);

        // Scale -> dst + 0x10 (3 floats + 0)
        m_st32(m, dst + 0x10u, m_ld32(m, src + 0x04u));
        m_st32(m, dst + 0x14u, m_ld32(m, src + 0x08u));
        m_st32(m, dst + 0x18u, m_ld32(m, src + 0x0cu));
        m_st32(m, dst + 0x1cu, 0u);

        // Translation -> dst + 0x50 (3 floats + 0)
        m_st32(m, dst + 0x50u, m_ld32(m, src + 0x10u));
        m_st32(m, dst + 0x54u, m_ld32(m, src + 0x14u));
        m_st32(m, dst + 0x58u, m_ld32(m, src + 0x18u));
        m_st32(m, dst + 0x5cu, 0u);

        // Euler angles (x, y, z) -> sin & cos via exact Horner FMA polynomial
        float sn[3], cs[3];
        for (uint32_t k = 0u; k < 3u; k++) {
            float a  = m_ldf32(m, src + 0x20u + (k << 2));
            float t  = a * c_inv2pi;
            float h  = (t >= 0.0f) ? 0.5f : -0.5f;
            float n  = (float)arm_fcvtzs_f32(t + h);
            float r  = fmaf(-n, c_2pi, a);
            int   gt = (r > c_halfpi);
            float r1 = gt ? (c_pi - r) : r;
            int   lt = (neg_hpi > r1);
            float r2 = lt ? (neg_pi - r1) : r1;
            float csign = (gt || lt) ? -1.0f : 1.0f;

            float r2sq = r2 * r2;
            float ps = fmaf(r2sq, s_c0, s_c1);
            ps = fmaf(r2sq, ps, s_c2);
            ps = fmaf(r2sq, ps, s_c3);
            ps = fmaf(r2sq, ps, s_c4);
            ps = fmaf(r2sq, ps, 1.0f);
            sn[k] = r2 * ps;

            float pc = fmaf(r2sq, c_c0, c_c1);
            pc = fmaf(r2sq, pc, c_c2);
            pc = fmaf(r2sq, pc, c_c3);
            pc = fmaf(r2sq, pc, c_c4);
            pc = fmaf(r2sq, pc, 1.0f);
            cs[k] = csign * pc;
        }

        float sx = sn[0], sy = sn[1], sz = sn[2];
        float cx = cs[0], cy = cs[1], cz = cs[2];

        // Column 0 -> dst + 0x20
        m_stf32(m, dst + 0x20u, cz * cy);
        m_stf32(m, dst + 0x24u, sz * cy);
        m_stf32(m, dst + 0x28u, sy * (-1.0f));
        m_stf32(m, dst + 0x2cu, 0.0f * 0.0f);

        float v11_0 = cz * sy;
        float v11_1 = sz * sy;
        float v11_2 = cy * 1.0f;
        float v11_3 = 0.0f * 0.0f;

        // Column 1 -> dst + 0x30
        m_stf32(m, dst + 0x30u, ((sz * cx) * (-1.0f)) + (v11_0 * sx));
        m_stf32(m, dst + 0x34u, ((cz * cx) * 1.0f)    + (v11_1 * sx));
        m_stf32(m, dst + 0x38u, ((0.0f * cx) * 0.0f)  + (v11_2 * sx));
        m_stf32(m, dst + 0x3cu, ((0.0f * cx) * 0.0f)  + (v11_3 * sx));

        // Column 2 -> dst + 0x40
        m_stf32(m, dst + 0x40u, ((sz * sx) * 1.0f)    + (v11_0 * cx));
        m_stf32(m, dst + 0x44u, ((cz * sx) * (-1.0f)) + (v11_1 * cx));
        m_stf32(m, dst + 0x48u, ((0.0f * sx) * 0.0f)  + (v11_2 * cx));
        m_stf32(m, dst + 0x4cu, ((0.0f * sx) * 0.0f)  + (v11_3 * cx));
    }
}

// ============================================================================
// Cluster 4: Field wind/flow query body (0x0171dd40)
// ============================================================================

void hle_game_0171dd40(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t x23 = (uint32_t)c->x[2];
    uint64_t x20 = c->x[3];
    uint8_t  b4  = (uint8_t)(c->x[4] & 1ull);
    uint8_t  b5  = (uint8_t)(c->x[5] & 1ull);

    m_st64(m, x19, 0ull);
    m_st32(m, x19 + 8u, 0u);

    if (m_ld8(m, x21 + 0x38u) == 0u) return;

    // Virtual check [*(x21) + 0xc0]
    uint32_t vtbl0 = m_ldp32(m, x21);
    c->x[0] = (uint64_t)x21;
    guest_call(c, m_ld64(m, vtbl0 + 0xc0u));
    if ((c->x[0] & 1ull) == 0ull) return;

    uint32_t x24 = m_ldp32(m, m_ldp32(m, x21 + 0x280u) + 8u);
    if (!x24) return;
    uint32_t rect5 = m_ldp32(m, x21 + 0xd98u);
    if (!rect5) return;

    // Check active entry enabled byte
    int32_t  idx0 = (int32_t)m_ld32(m, x21 + 0xb88u);
    uint32_t arr0 = m_ldp32(m, x21 + 0xb60u);
    uint32_t cap0 = m_ld32(m, x21 + 0xb58u);
    uint32_t ent0 = (cap0 > (uint32_t)idx0) ? (arr0 + (uint32_t)(idx0 * 0x18)) : arr0;
    if (m_ld8(m, ent0 + 0x10u) == 0u) return;

    // Inlined 0x0152b280 + 0x0152c770: 5-unit grid containment check
    float px = m_ldf32(m, x23);
    float pz = m_ldf32(m, x23 + 8u);
    int32_t g5x = arm_fcvtzs_f32((float)arm_fcvtzs_f32(px) / 5.0f) - ((px < 0.0f) ? 1 : 0);
    int32_t g5z = arm_fcvtzs_f32((float)arm_fcvtzs_f32(pz) / 5.0f) - ((pz < 0.0f) ? 1 : 0);
    if ((int32_t)m_ld32(m, rect5 + 0x10u) > g5x || g5x > (int32_t)m_ld32(m, rect5 + 0x20u) ||
        (int32_t)m_ld32(m, rect5 + 0x14u) > g5z || g5z > (int32_t)m_ld32(m, rect5 + 0x24u)) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0xf0ull);
    // Preserve exact uninitialized stack slot [sp+0x24] read by original binary at 0x0171de48
    float uninit_y = m_ldf32(m, sp_va + 0x24u);

    // Inlined 0x0156be40: convert 5-unit rect to 10-unit rect min_x, min_y
    uint32_t rsrc = m_ldp32(m, x21 + 0xd98u);
    int32_t  a0   = half_floor_arm64((int32_t)m_ld32(m, rsrc + 0x10u));
    int32_t  a1   = half_floor_arm64((int32_t)m_ld32(m, rsrc + 0x14u));
    int32_t  b0   = half_floor_arm64((int32_t)m_ld32(m, rsrc + 0x20u));
    int32_t  b1   = half_floor_arm64((int32_t)m_ld32(m, rsrc + 0x24u));
    int32_t  rmin_x = (a0 < b0) ? a0 : b0;
    int32_t  rmin_y = (a1 < b1) ? a1 : b1;

    // Inlined 0x01567f90 + 0x01568360: 10-unit grid coord + world center
    int32_t g10x = arm_fcvtzs_f32((float)arm_fcvtzs_f32(px) / 10.0f) - ((px < 0.0f) ? 1 : 0);
    int32_t g10z = arm_fcvtzs_f32((float)arm_fcvtzs_f32(pz) / 10.0f) - ((pz < 0.0f) ? 1 : 0);
    float   wx   = ((float)g10x * 10.0f) + 5.0f;
    float   wz   = ((float)g10z * 10.0f) + 5.0f;

    float p0x = m_ldf32(m, x23 + 0u);
    float p0y = m_ldf32(m, x23 + 4u);
    float p0z = m_ldf32(m, x23 + 8u);
    float k01 = m_ldf32(m, 0x039d5e88u); // 0.1f

    float s0 = (((p0x - wx) * k01) * 5.0f) * 0.25f;
    float s1 = (((p0z - wz) * k01) * 5.0f) * 0.25f;
    float s2 = p0y - uninit_y;

    float s0_cl = arm_fmin_f32(s0, 0.5f);
    s0 = (s0 < -0.5f) ? -0.5f : s0_cl;
    float s1_cl = arm_fmin_f32(s1, 0.5f);
    s1 = (s1 < -0.5f) ? -0.5f : s1_cl;

    // Populate stack arg block for 0x0172c120
    c->sp = (uint64_t)sp_va;
    m_st32(m,  sp_va + 0x08u, (uint32_t)g10z - (uint32_t)rmin_y);
    m_st32(m,  sp_va + 0x0cu, (uint32_t)g10x - (uint32_t)rmin_x);
    m_stf32(m, sp_va + 0x10u, s0);
    m_stf32(m, sp_va + 0x14u, s2);
    m_stf32(m, sp_va + 0x18u, s1);
    m_st8(m,   sp_va + 0x88u, b5);
    m_st8(m,   sp_va + 0x8cu, b4);

    m_st64(m, sp_va + 0x60u, (uint64_t)(sp_va + 0x0cu));
    m_st64(m, sp_va + 0x68u, (uint64_t)(sp_va + 0x08u));
    m_st64(m, sp_va + 0x70u, (uint64_t)(sp_va + 0x8cu));
    m_st64(m, sp_va + 0x78u, (uint64_t)(sp_va + 0x88u));
    m_st64(m, sp_va + 0x80u, (uint64_t)(sp_va + 0x10u));

    int32_t  idx1 = (int32_t)m_ld32(m, x21 + 0xb88u);
    uint32_t arr1 = m_ldp32(m, x21 + 0xb60u);
    uint32_t cap1 = m_ld32(m, x21 + 0xb58u);
    uint32_t ent1 = (cap1 > (uint32_t)idx1) ? (arr1 + (uint32_t)(idx1 * 0x18)) : arr1;

    c->x[0] = (uint64_t)(sp_va + 0x60u);
    c->x[1] = (uint64_t)ent1;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_0172c120(c);
#else
    guest_call(c, 0x0172c120ull);
#endif
    float s9  = v_getf32(&c->v[0], 0);
    float s10 = v_getf32(&c->v[1], 0);
    float s8  = v_getf32(&c->v[2], 0);

    // Virtual call [*(x24 + 0xb20) + 0xf0]
    uint32_t sub_b20 = x24 + 0xb20u;
    c->x[0] = (uint64_t)sub_b20;
    guest_call(c, m_ld64(m, m_ldp32(m, sub_b20) + 0xf0u));

    // Normalize [x19] if length > 0
    float nx = m_ldf32(m, x19 + 0u);
    float ny = m_ldf32(m, x19 + 4u);
    float nz = m_ldf32(m, x19 + 8u);
    float len2 = ((nx * nx) + (ny * ny)) + (nz * nz);
    float len  = t3_sqrtf(len2);
    if (isnan(len)) {
        v_set32(&c->v[0], f32_to_u32(len2));
        guest_call(c, 0x0320e570ull); // sqrtf PLT
        len = v_getf32(&c->v[0], 0);
    }
    if (len > 0.0f) {
        float inv = 1.0f / len;
        m_stf32(m, x19 + 0u, inv * m_ldf32(m, x19 + 0u));
        m_stf32(m, x19 + 4u, inv * m_ldf32(m, x19 + 4u));
        m_stf32(m, x19 + 8u, inv * m_ldf32(m, x19 + 8u));
    }

    // Virtual call [*(x21 + 0xb80) + 8] -> secondary wind layer index
    uint32_t x22 = x21 + 0xb80u;
    c->x[0] = (uint64_t)x22;
    guest_call(c, m_ld64(m, m_ldp32(m, x22) + 8u));
    int32_t  pidx = (int32_t)c->x[0];
    uint32_t arr2 = m_ldp32(m, x21 + 0xb60u);
    uint32_t cap2 = m_ld32(m, x21 + 0xb58u);
    uint32_t ent2 = (cap2 > (uint32_t)pidx) ? (arr2 + (uint32_t)(pidx * 0x18)) : arr2;

    if (m_ld8(m, ent2 + 0x10u) != 0u) {
        float s11_num = (float)(int32_t)m_ld32(m, x21 + 0xba0u);
        uint32_t sub_c40 = x24 + 0xc40u;
        c->x[0] = (uint64_t)sub_c40;
        guest_call(c, m_ld64(m, m_ldp32(m, sub_c40) + 0xf0u));
        float denom = (float)m_ld32(m, (uint32_t)c->x[0]);
        float s11   = 1.0f - (s11_num / denom);

        c->x[0] = (uint64_t)x22;
        guest_call(c, m_ld64(m, m_ldp32(m, x22) + 8u));
        int32_t  pidx2 = (int32_t)c->x[0];
        uint32_t arr3  = m_ldp32(m, x21 + 0xb60u);
        uint32_t cap3  = m_ld32(m, x21 + 0xb58u);
        uint32_t ent3  = (cap3 > (uint32_t)pidx2) ? (arr3 + (uint32_t)(pidx2 * 0x18)) : arr3;

        c->x[0] = (uint64_t)(sp_va + 0x60u);
        c->x[1] = (uint64_t)ent3;
#ifndef GAME_HOT_HLE_STANDALONE
        hle_game_0172c120(c);
#else
        guest_call(c, 0x0172c120ull);
#endif
        float b0f = v_getf32(&c->v[0], 0);
        float b1f = v_getf32(&c->v[1], 0);
        float b2f = v_getf32(&c->v[2], 0);

        s9 = b0f + (s11 * (s9 - b0f));
        float y_out = b1f + (s11 * (s10 - b1f));
        s8 = b2f + (s11 * (s8 - b2f));
        m_stf32(m, x19 + 0u, s9);
        m_stf32(m, x19 + 4u, y_out);
        m_stf32(m, x19 + 8u, s8);
    } else {
        m_stf32(m, x19 + 0u, s9);
        m_stf32(m, x19 + 4u, s10);
        m_stf32(m, x19 + 8u, s8);
    }

    if (x20 != 0ull) {
        uint32_t ang;
        if (s9 == 0.0f && s8 == 0.0f) {
            ang = m_ld32(m, m_ldp32(m, 0x042d73f0u));
        } else {
            v_set32(&c->v[0], f32_to_u32(s9));
            v_set32(&c->v[1], f32_to_u32(s8));
            guest_call(c, 0x0101c510ull);
            ang = (uint32_t)c->x[0];
        }
        m_st32(m, (uint32_t)x20, ang);
    }

    uint32_t sub_bb0 = x24 + 0xbb0u;
    c->x[0] = (uint64_t)sub_bb0;
    guest_call(c, m_ld64(m, m_ldp32(m, sub_bb0) + 0xf0u));
    float mul_x = m_ldf32(m, (uint32_t)c->x[0]);

    c->x[0] = (uint64_t)sub_bb0;
    guest_call(c, m_ld64(m, m_ldp32(m, sub_bb0) + 0xf0u));
    float mul_z = m_ldf32(m, (uint32_t)c->x[0]);

    m_stf32(m, x19 + 0u, mul_x * m_ldf32(m, x19 + 0u));
    m_stf32(m, x19 + 4u, m_ldf32(m, x19 + 4u) * 0.0f);
    m_stf32(m, x19 + 8u, mul_z * m_ldf32(m, x19 + 8u));

    c->sp = saved_sp;
}

// ============================================================================
// Cluster 5: Frustum/sphere/horizon culling & draw submission
//   Shared helpers + 0x01761420 (Main #1) + 0x0166cf30 (Worker #3)
// ============================================================================

// 0x01001bf0: Murmur3_32 on null-terminated C string (seed w1)
__attribute__((noinline))
static uint32_t helper_01001bf0(const uint8_t *m, uint32_t str_va, uint32_t h) {
    uint32_t c0 = m_ld8(m, str_va);
    uint32_t len = 0u;
    if (c0 != 0u) {
        for (;;) {
            uint32_t c1 = m_ld8(m, str_va + len + 1u);
            if (c1 == 0u) {
                uint32_t k = c0;
                k *= 0xcc9e2d51u;
                k  = (k << 15) | (k >> 17);
                k *= 0x1b873593u;
                h ^= k;
                len += 1u;
                break;
            }
            uint32_t c2 = m_ld8(m, str_va + len + 2u);
            if (c2 == 0u) {
                uint32_t k = c0 | (c1 << 8);
                k *= 0xcc9e2d51u;
                k  = (k << 15) | (k >> 17);
                k *= 0x1b873593u;
                h ^= k;
                len += 2u;
                break;
            }
            uint32_t c3 = m_ld8(m, str_va + len + 3u);
            if (c3 == 0u) {
                uint32_t k = c0 | (c1 << 8) | (c2 << 16);
                k *= 0xcc9e2d51u;
                k  = (k << 15) | (k >> 17);
                k *= 0x1b873593u;
                h ^= k;
                len += 3u;
                break;
            }
            uint32_t k = c0 | (c1 << 8) | (c2 << 16) | (c3 << 24);
            k *= 0xcc9e2d51u;
            k  = (k << 15) | (k >> 17);
            k *= 0x1b873593u;
            h ^= k;
            h  = (h << 13) | (h >> 19);
            h  = h * 5u + 0xe6546b64u;
            len += 4u;
            c0 = m_ld8(m, str_va + len);
            if (c0 == 0u) break;
        }
    }
    h ^= len;
    h ^= h >> 16;
    h *= 0x85ebca6bu;
    h ^= h >> 13;
    h *= 0xc2b2ae35u;
    h ^= h >> 16;
    return h;
}

// 0x017956e0 -> 0x0175c4c0: 3D AABB containment test
__attribute__((noinline))
static uint32_t helper_017956e0(const uint8_t *m, uint32_t mgr, uint32_t idx,
                                float px, float py, float pz) {
    uint32_t p = m_ldp32(m, mgr + 0x58u);
    if (!p) return 1u;
    uint32_t slot = (idx < 6u) ? (p + 0xea8u + (idx << 3)) : (p + 0xea8u);
    uint32_t box  = m_ldp32(m, slot);
    if (!box) return 1u;
    if (!(m_ldf32(m, box + 0x00u) <= px)) return 0u;
    if (!(px <= m_ldf32(m, box + 0x0cu))) return 0u;
    if (!(m_ldf32(m, box + 0x04u) <= py)) return 0u;
    if (!(py <= m_ldf32(m, box + 0x10u))) return 0u;
    if (!(m_ldf32(m, box + 0x08u) <= pz)) return 0u;
    return (pz <= m_ldf32(m, box + 0x14u)) ? 1u : 0u;
}

// 0x01047660: view-frustum sphere test
__attribute__((noinline))
static uint32_t helper_01047660(const uint8_t *m, uint32_t fr,
                                float px, float py, float pz, float rad) {
    float z = m_ldf32(m, fr + 0x2cu) +
              (((m_ldf32(m, fr + 0x20u) * px) + (m_ldf32(m, fr + 0x24u) * py)) +
               (m_ldf32(m, fr + 0x28u) * pz));
    float nz = -z;
    if ((m_ldf32(m, fr + 0xe0u) - rad) > nz) return 0u;
    if (m_ldf32(m, fr + 0xe4u) < (nz - rad)) return 0u;

    float x = m_ldf32(m, fr + 0x0cu) +
              (((px * m_ldf32(m, fr + 0x00u)) + (py * m_ldf32(m, fr + 0x04u))) +
               (pz * m_ldf32(m, fr + 0x08u)));
    float y = m_ldf32(m, fr + 0x1cu) +
              (((px * m_ldf32(m, fr + 0x10u)) + (py * m_ldf32(m, fr + 0x14u))) +
               (pz * m_ldf32(m, fr + 0x18u)));

    float d0 = (((x * m_ldf32(m, fr + 0x104u)) + (y * m_ldf32(m, fr + 0x108u))) +
                (z * m_ldf32(m, fr + 0x10cu))) - m_ldf32(m, fr + 0x134u);
    if (!(d0 < rad)) return 0u;

    float d1 = (((x * m_ldf32(m, fr + 0x110u)) + (y * m_ldf32(m, fr + 0x114u))) +
                (z * m_ldf32(m, fr + 0x118u))) - m_ldf32(m, fr + 0x138u);
    if (!(d1 < rad)) return 0u;

    float d2 = (((x * m_ldf32(m, fr + 0x11cu)) + (y * m_ldf32(m, fr + 0x120u))) +
                (z * m_ldf32(m, fr + 0x124u))) - m_ldf32(m, fr + 0x13cu);
    if (!(d2 < rad)) return 0u;

    float d3 = (((x * m_ldf32(m, fr + 0x128u)) + (y * m_ldf32(m, fr + 0x12cu))) +
                (z * m_ldf32(m, fr + 0x130u))) - m_ldf32(m, fr + 0x140u);
    return (d3 < rad) ? 1u : 0u;
}

// 0x0173ca00: horizon/curve plane-sphere visibility test
__attribute__((noinline))
static uint32_t helper_0173ca00(const uint8_t *m, uint32_t obj,
                                float sx, float sy, float sz, float sr) {
    if (!(m_ldf32(m, obj + 0x3cu) > 0.0f)) return 1u;
    if (!(sz < m_ldf32(m, obj + 0x58u))) return 1u;
    float d = (((m_ldf32(m, obj + 0x60u) * sx) + (m_ldf32(m, obj + 0x64u) * sy)) +
               (sz * m_ldf32(m, obj + 0x68u))) - m_ldf32(m, obj + 0x6cu);
    if (!(d < 0.0f)) return 1u;
    if (!(sr < -d)) return 1u;
    return 0u;
}

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_INLINE_TEST)
// 0x0173ca90 inlined with single cosf() call (bit-exact: original called cosf twice on identical angle)
static inline void helper_0173ca90_inline(const uint8_t *m,
                                          float s8, float s10, float s9,
                                          float *out_x, float *out_y, float *out_z) {
    uint32_t x19 = m_ldp32(m, 0x042d0780u);
    uint32_t x8  = m_ldp32(m, m_ldp32(m, x19) + 0x78u);
    if (x8 != 0u) {
        float  s2  = m_ldf32(m, x8 + 0x38u);
        float  s0  = m_ldf32(m, x8 + 0x40u);
        float  s3  = m_ldf32(m, 0x039d5bb4u); // 160.0f
        float  s1  = m_ldf32(m, 0x039d5eccu); // pi / 180
        double d12 = m_ldf64(m, 0x039d4fa8u); // 2 * pi (f64)
        double d2  = m_ldf64(m, 0x039d4eb0u); // 57600.0

        float s2_div = (s9 + s2) / s3;
        float s4     = s0 * s1;
        float ang    = s4 * s2_div;
        float s13    = (float)((d2 / ((double)s0 * d12)) + (double)s10);

        float cs = cosf(ang);
        if (cs == 0.0f) {
            cs = m_ldf32(m, 0x039d6404u); // 0.001f
        }
        float s14 = cs * s13;
        float sn  = sinf(ang);

        x8 = m_ldp32(m, m_ldp32(m, x19) + 0x78u);
        float  blend = m_ldf32(m, x8 + 0x3cu);
        float  curv  = m_ldf32(m, x8 + 0x40u);
        double d6    = m_ldf64(m, 0x039d50b0u); // -57600.0

        float  inv_b = 1.0f - blend;
        float  s5    = s10 * inv_b;
        float  s1_z  = s9  * inv_b;
        double d3    = (double)s14 + (d6 / ((double)curv * d12));

        s9  = ((sn * s13) * blend) + s1_z;
        s10 = (float)((d3 * (double)blend) + (double)s5);
    }
    *out_x = s8;
    *out_y = s10;
    *out_z = s9;
}

// 0x0166d220 inlined for w3 == 0 fast path (direct 0x100 alignment, memcpy uniform copy,
// out-of-line ldx32/stx32 atomic slot alloc, inline 0x029c3a70 flush & 0x02967c40 list push).
// Falls back to guest_call(0x0166d220) if UniformBlock vtable differs from standard.
static inline int helper_0166d220_inline_w3_0(Cpu *c,
                                              uint32_t x25, uint32_t x20, uint32_t x23,
                                              uint32_t vis_main, uint32_t vis_shadow,
                                              uint32_t core_idx, uint64_t userdata,
                                              uint32_t flag_w7) {
    uint8_t *m = c->mem;

    // Verify standard agl::UniformBlock vtable BEFORE mutating atomic slot counter [x25 + 0x4e0]
    uint32_t x26       = x25 + 0x4e8u;
    uint32_t ubo_vtbl  = m_ldp32(m, x26);
    uint64_t align_fn  = m_ld64(m, ubo_vtbl + 0x20u);
    uint64_t stride_fn = m_ld64(m, ubo_vtbl + 0x18u);
    if (__builtin_expect(align_fn != 0x029dad00ull || stride_fn != 0x029da180ull, 0)) {
        return 0; // caller falls back to guest_call(0x0166d220)
    }

    // Per-core intrusive list pointer (w3 == 0 -> [x20 + 0x20 + core_idx * 0x18])
    uint32_t list_va = (core_idx < 3u)
        ? (x20 + 0x20u + (uint32_t)((int32_t)core_idx * 0x18))
        : (x20 + 0x20u);

    // Atomic slot claim on [x25 + 0x4e0] via out-of-line ldx32/stx32 (zero raw lwarx/stwcx. here)
    uint32_t idx;
#ifdef GAME_HOT_HLE_STANDALONE
    idx = m_ld32(m, x25 + 0x4e0u);
    m_st32(m, x25 + 0x4e0u, idx + 1u);
#else
    do {
        idx = (uint32_t)ldx32(c, (uint64_t)(x25 + 0x4e0u));
    } while (stx32(c, (uint64_t)(x25 + 0x4e0u), (uint64_t)(idx + 1u)) != 0u);
#endif

    uint64_t arr_ptr64 = m_ld64(m, x25 + 0x4a0u);
    uint32_t arr_cap   = m_ld32(m, x25 + 0x498u);
    uint64_t x27_64    = (arr_cap > idx)
        ? (arr_ptr64 + (uint64_t)((int64_t)(int32_t)idx * 0x38LL))
        : arr_ptr64;
    if (x27_64 == 0ull) return 1;
    uint32_t x27 = (uint32_t)x27_64;

    // 0x029dad00 returns 0x100; aligned block stride = (blk_sz + 0xff) & ~0xff
    int32_t  slot_id    = (int32_t)m_ld32(m, x27);
    uint32_t ubo_base   = m_ldp32(m, x25 + 0x4f8u);
    uint32_t blk_sz     = m_ld32(m, x25 + 0x518u);
    uint32_t aligned_sz = (blk_sz + 0xffu) & ~0xffu;
    uint32_t dst_base   = ubo_base + (uint32_t)((int64_t)(uint64_t)aligned_sz * (int64_t)slot_id);

    // Inlined 0x029daa30(x26, dst_base, midx=0, src=x23, eoff=0, cnt=3) with direct memcpy
    uint32_t u_arr_ptr = m_ldp32(m, x26 + 8u);
    uint32_t u_arr     = m_ldp32(m, u_arr_ptr); // midx == 0
    uint32_t u_type    = m_ld8(m, u_arr + 8u);
    uint32_t byte_off  = m_ld16(m, u_arr + 4u);
    uint32_t t_entry   = 0x03a57180u + (u_type << 2);
    uint32_t elem_b    = (uint32_t)m_ld8(m, t_entry + 0u) << 2;
    uint32_t stride_b  = (uint32_t)m_ld8(m, t_entry + 2u) << 2;
    uint8_t       *dst = m + dst_base + byte_off;
    const uint8_t *src = m + x23;
    if (elem_b == stride_b) {
        memcpy(dst, src, (size_t)elem_b * 3u);
    } else {
        memcpy(dst,                src,                elem_b);
        memcpy(dst + stride_b,     src + elem_b,       elem_b);
        memcpy(dst + stride_b * 2, src + elem_b * 2,   elem_b);
    }

    // Inlined 0x029c3a70: NVN memory pool flush when pool != NULL and CPU_CACHED (bit 2)
    uint64_t mem_pool = m_ld64(m, x25 + 0x508u);
    if (mem_pool != 0ull) {
        uint32_t w8_slot  = m_ld32(m, x27);
        uint32_t b_idx    = m_ld8(m, x25 + 0x521u);
        uint32_t b_cnt    = m_ld16(m, x25 + 0x522u);
        uint32_t w21_idx  = b_cnt * b_idx + w8_slot;
        uint32_t blk_sz2  = m_ld32(m, x25 + 0x518u);
        uint32_t aligned2 = (blk_sz2 + 0xffu) & ~0xffu;
        uint32_t pool_off = aligned2 * w21_idx + m_ld32(m, x25 + 0x500u);

        uint64_t fn_get_flags = m_ld64(m, m_ldp32(m, 0x04317b00u));
        c->x[0] = mem_pool;
        guest_call(c, fn_get_flags);
        if ((c->x[0] & 4ull) != 0ull) {
            uint64_t fn_flush = m_ld64(m, m_ldp32(m, 0x04317fc8u));
            c->x[0] = mem_pool;
            c->x[1] = (uint64_t)pool_off;
            c->x[2] = (uint64_t)blk_sz2;
            guest_call(c, fn_flush);
        }
    }

    // Visibility flags at [x27 + 0x18]
    uint32_t fl = m_ld32(m, x27 + 0x18u);
    fl = ((vis_main & 0xffu) != 0u) ? (fl | 0x40u) : (fl & ~0x40u);
    fl = ((vis_shadow & 1u) != 0u)  ? (fl | 0x80u) : (fl & ~0x80u);
    m_st32(m, x27 + 0x18u, fl);

    // Bounding sphere world-offset + flag
    uint32_t m18    = m_ldp32(m, x20 + 0x18u);
    uint32_t sp_src = m_ldp32(m, m18 + 0x38u);
    float bsx = m_ldf32(m, sp_src + 0x0u);
    float bsy = m_ldf32(m, sp_src + 0x4u);
    float bsz = m_ldf32(m, sp_src + 0x8u);
    m_st32(m,  x27 + 0x28u, m_ld32(m, sp_src + 0xcu));
    m_st8(m,   x27 + 0x2cu, (uint8_t)(flag_w7 & 1u));
    m_stf32(m, x27 + 0x1cu, m_ldf32(m, x23 + 0x0cu) + bsx);
    m_stf32(m, x27 + 0x20u, m_ldf32(m, x23 + 0x1cu) + bsy);
    m_stf32(m, x27 + 0x24u, m_ldf32(m, x23 + 0x2cu) + bsz);

    // Userdata pointer at [x27 + 0x30]
    uint64_t ud = userdata;
    if (ud == 0ull) {
        uint32_t g_ptr = m_ldp32(m, m_ldp32(m, 0x042d1b78u));
        ud = m_ld64(m, g_ptr + 0x58u);
    }
    m_st64(m, x27 + 0x30u, ud);

    // Mark mesh dirty tag
    m_st32(m, m_ldp32(m, x20 + 0x18u) + 0xa4u, 0xffffu);

    // Inlined 0x02967c40: doubly-linked list push-front onto per-core list
    int32_t  node_off = (int32_t)m_ld32(m, list_va + 0x14u);
    uint32_t node_va  = (uint32_t)((int64_t)(uint64_t)x27 + (int64_t)node_off);
    uint64_t old_head = m_ld64(m, list_va);
    m_st64(m, list_va, (uint64_t)node_va);
    m_st64(m, node_va, old_head);
    m_st64(m, node_va + 8u, (uint64_t)list_va);
    if (old_head != 0ull) {
        m_st64(m, (uint32_t)old_head + 8u, (uint64_t)node_va);
    }
    m_st32(m, list_va + 0x10u, m_ld32(m, list_va + 0x10u) + 1u);
    return 1;
}
#endif

// 0x0173cd10 + 0x01794f30 + 0x01795740 + shadow-cascade plane loop (shared by 0x01761420 & 0x0166cf30)
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_SHADOW_CASCADE_TEST)
static inline bool t3_shadow_va_ok(uint32_t va, uint32_t len) {
#ifndef GAME_HOT_HLE_STANDALONE
    return va >= (uint32_t)GUEST_LO && len <= (uint32_t)GUEST_HI && va <= (uint32_t)GUEST_HI - len;
#else
    return va != 0u && len <= 0x06600000u && va <= 0x06600000u - len;
#endif
}

// Single-word PPC32-atomic RTTI cache for 0x01795740's pure virtual checkDerivedRuntimeTypeInfo
// ([vtbl + 0x10]). Keyed solely on vtbl (process-constant C++ class metadata); [obj + 0xd48]
// is always re-read live so view/cascade index changes are never stale.
static volatile uint32_t s_shadow_rtti_ok_vtbl = 0u;
static volatile uint32_t s_shadow_rtti_no_vtbl = 0u;

#ifdef GAME_HOT_HLE_T3_SHADOW_CASCADE_TEST
void game_hot_hle_t3_reset_shadow_rtti_cache(void) {
    s_shadow_rtti_ok_vtbl = 0u;
    s_shadow_rtti_no_vtbl = 0u;
}
#endif
#endif

// 0x01795740(mgr, 0): resolve directional DepthShadow index in a_arr ([x25 + 0x1a78])
static inline int32_t helper_shadow_get_c_idx(Cpu *c, uint32_t mgr) {
    uint8_t *m = c->mem;
    int32_t c_idx = -1;
    if (m_ldp32(m, mgr + 0x58u) != 0u) {
        uint32_t g158_slot = m_ldp32(m, 0x042e8158u);
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_SHADOW_CASCADE_TEST)
        if (!t3_shadow_va_ok(g158_slot, 8u)) return -1;
#endif
        uint32_t g158 = m_ldp32(m, g158_slot);
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_SHADOW_CASCADE_TEST)
        if (!t3_shadow_va_ok(g158, 0x30u)) return -1;
#endif
        uint32_t cnt  = m_ld32(m, g158 + 0x20u);
        uint32_t arr  = m_ldp32(m, g158 + 0x28u);
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_SHADOW_CASCADE_TEST)
        if (!t3_shadow_va_ok(arr, 8u)) return -1;
#endif
        uint32_t slot = (cnt > 0u) ? 0u : 0u;
        uint64_t obj64 = m_ld64(m, arr + (slot << 3));

        uint32_t guard_addr = m_ldp32(m, 0x042e8180u);
        if ((m_ld8(m, guard_addr) & 1u) == 0u) {
            c->x[0] = (uint64_t)guard_addr;
            guest_call(c, 0x0320e3e0ull);
            if ((uint32_t)c->x[0] != 0u) {
                uint64_t v      = m_ld64(m, 0x042e8190u) + 0x10ull;
                uint32_t t_addr = m_ldp32(m, 0x042e8188u);
                m_st64(m, t_addr, v);
                c->x[0] = (uint64_t)guard_addr;
                guest_call(c, 0x0320e3f0ull);
            }
        }
        if (obj64 != 0ull) {
            uint32_t obj  = (uint32_t)obj64;
            uint32_t vtbl = m_ldp32(m, obj);
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_SHADOW_CASCADE_TEST)
            if (vtbl != 0u) {
                if (vtbl == s_shadow_rtti_ok_vtbl) {
                    return (int32_t)(int8_t)m_ld8(m, obj + 0xd48u);
                }
                if (vtbl == s_shadow_rtti_no_vtbl) {
                    return -1;
                }
            }
#endif
            c->x[0] = obj64;
            c->x[1] = m_ld64(m, 0x042e8188u);
            guest_call(c, m_ld64(m, vtbl + 0x10u));
            if ((c->x[0] & 1ull) != 0ull) {
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_SHADOW_CASCADE_TEST)
                if (vtbl != 0u) {
                    if (s_shadow_rtti_no_vtbl == vtbl) s_shadow_rtti_no_vtbl = 0u;
                    s_shadow_rtti_ok_vtbl = vtbl;
                }
#endif
                c_idx = (int32_t)(int8_t)m_ld8(m, obj + 0xd48u);
            } else {
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_SHADOW_CASCADE_TEST)
                if (vtbl != 0u) {
                    if (s_shadow_rtti_ok_vtbl == vtbl) s_shadow_rtti_ok_vtbl = 0u;
                    s_shadow_rtti_no_vtbl = vtbl;
                }
#endif
            }
        }
    }
    return c_idx;
}

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_SHADOW_CASCADE_TEST)
// Wave 24: Lossless union-of-cascades shadow frustum test for main-camera-visible objects.
// Returns 1 if the conservatively padded sphere (spx, spy, spz, spr + 2.0f) intersects ANY
// active cascade (k = 0 .. min(max([elem+0x238], 1), [elem+0x370]) - 1, stride 0x5d0) of the
// directional DepthShadow (or if any pointer/count cannot be verified); returns 0 ONLY when
// strictly outside EVERY active cascade's [casc+0x438..0x5bc] hull (0 visual diff!).
__attribute__((noinline))
static uint32_t helper_shadow_in_any_cascade(Cpu *c, uint32_t mgr_slot_va,
                                             float spx, float spy, float spz, float spr) {
    if (!isfinite(spx) || !isfinite(spy) || !isfinite(spz) || !isfinite(spr) || !(spr > 0.0f)) {
        return 1u;
    }
    uint8_t *m = c->mem;
    if (!t3_shadow_va_ok(mgr_slot_va, 8u)) return 1u;
    uint32_t mgr = m_ldp32(m, mgr_slot_va);
    if (!t3_shadow_va_ok(mgr, 0x80u)) return 1u;

    uint32_t p58 = m_ldp32(m, mgr + 0x58u);
    if (!t3_shadow_va_ok(p58, 0xe90u)) return 1u;
    uint32_t x25 = m_ldp32(m, p58 + 0xe88u);
    if (!t3_shadow_va_ok(x25, 0x1a80u)) return 1u;

    int32_t c_idx = helper_shadow_get_c_idx(c, mgr);
    if (c_idx < 0) return 1u;

    uint32_t a_arr = m_ldp32(m, x25 + 0x1a78u);
    uint32_t a_cnt = m_ld32(m, x25 + 0x1a70u);
    if (a_cnt == 0u || (uint32_t)c_idx >= a_cnt) return 1u;
    uint32_t elem = a_arr + (uint32_t)c_idx * 0x1010u;
    if (!t3_shadow_va_ok(elem, 0x380u)) return 1u;

    // Exact active cascade count from agl::DepthShadow::calc (0x02aa139c..0x02aa13b0):
    //   n_casc = min(max([elem + 0x238], 1), [elem + 0x370])
    int32_t c_num = (int32_t)m_ld32(m, elem + 0x238u);
    int32_t c_cap = (int32_t)m_ld32(m, elem + 0x370u);
    if (c_num < 1) c_num = 1;
    int32_t n_casc = (c_num < c_cap) ? c_num : c_cap;
    uint32_t casc_arr = m_ldp32(m, elem + 0x378u);
    if (n_casc <= 0 || n_casc > 8 || !t3_shadow_va_ok(casc_arr, (uint32_t)n_casc * 0x5d0u)) {
        return 1u;
    }

    // Apply exact 0x0173cd10 shadow Z-lerp (identical to helper_shadow_cull)
    uint32_t h78 = m_ldp32(m, mgr + 0x78u);
    float s8 = spx, s9 = spy, s10 = spz;
    if (t3_shadow_va_ok(h78, 0x40u)) {
        float off = m_ldf32(m, h78 + 0x38u);
        float t   = m_ldf32(m, h78 + 0x3cu);
        s10 = (s10 * (1.0f - t)) + (t * (s10 + off));
    }

    // Conservative +2.0f margin absorbs curved-world vs world-space displacement
    float eff_r = spr + 2.0f;

    for (int32_t ci = 0; ci < n_casc; ci++) {
        uint32_t casc = casc_arr + (uint32_t)ci * 0x5d0u;
        int32_t nplanes = (int32_t)m_ld32(m, casc + 0x438u);
        if (nplanes < 1 || nplanes > 0x18) {
            return 1u; // Unpopulated or invalid hull -> conservatively keep shadow
        }
        uint32_t pbase = casc + 0x43cu;
        bool outside_ci = false;
        for (int32_t k = 0; k < nplanes; k++) {
            uint32_t pl = pbase + ((uint32_t)k << 4);
            float d = (((s8 * m_ldf32(m, pl + 0u)) + (s9 * m_ldf32(m, pl + 4u))) +
                       (s10 * m_ldf32(m, pl + 8u))) - m_ldf32(m, pl + 12u);
            if (eff_r < d) {
                outside_ci = true;
                break;
            }
        }
        if (!outside_ci) {
            return 1u; // Intersects active cascade ci -> keep shadow!
        }
    }
    return 0u; // Strictly outside EVERY active shadow cascade -> 0 visual diff!
}
#endif

__attribute__((noinline))
static uint32_t helper_shadow_cull(Cpu *c, uint32_t mgr_slot_va,
                                   float spx, float spy, float spz, float spr,
                                   float curve_x, float curve_y, float curve_z, float curve_r,
                                   int32_t w_flag) {
    uint8_t *m = c->mem;
    // 0x0173cd10: lerp z
    uint32_t mgr = m_ldp32(m, mgr_slot_va);
    uint32_t h78 = m_ldp32(m, mgr + 0x78u);
    float    s8  = spx, s9 = spy, s10 = spz;
    if (h78) {
        float off = m_ldf32(m, h78 + 0x38u);
        float t   = m_ldf32(m, h78 + 0x3cu);
        s10 = (s10 * (1.0f - t)) + (t * (s10 + off));
    }

    // 0x01794f30(mgr, 0)
    uint32_t p58 = m_ldp32(m, mgr + 0x58u);
    uint32_t x25 = p58 ? m_ldp32(m, p58 + 0xe88u) : 0u;

    // 0x01795740(mgr, 0)
    int32_t c_idx = helper_shadow_get_c_idx(c, mgr);

    uint32_t a_arr = m_ldp32(m, x25 + 0x1a78u);
    uint32_t a_cnt = m_ld32(m, x25 + 0x1a70u);
    uint32_t elem  = (a_cnt > (uint32_t)c_idx) ? (a_arr + (uint32_t)(c_idx * 0x1010)) : a_arr;

    if (!(spr > 0.0f)) return 0u;

    uint32_t planes_obj = m_ldp32(m, elem + 0x378u);
    int32_t  nplanes    = (int32_t)m_ld32(m, planes_obj + 0x438u);
    if (nplanes >= 1) {
        uint32_t pbase = planes_obj + 0x43cu;
        for (int32_t k = 0; k < nplanes; k++) {
            uint32_t pl = ((uint32_t)k < 0x18u) ? (pbase + ((uint32_t)k << 4)) : pbase;
            float d = (((s8 * m_ldf32(m, pl + 0u)) + (s9 * m_ldf32(m, pl + 4u))) +
                       (s10 * m_ldf32(m, pl + 8u))) - m_ldf32(m, pl + 12u);
            if (spr < d) return 0u;
        }
    }

    if (w_flag < 0) {
        uint32_t mgr2 = m_ldp32(m, mgr_slot_va);
        w_flag = (int32_t)(helper_0173ca00(m, m_ldp32(m, mgr2 + 0x78u), curve_x, curve_y, curve_z, curve_r) & 1u);
    }
    return (w_flag != 0) ? 1u : 0u;
}

// 0x01761420 (261 insns, Main #1 hotspot 3.6-4.4%): actor/model culling & draw submit
void hle_game_01761420(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x24_in = (uint32_t)c->x[1];
    uint32_t x22 = (uint32_t)c->x[2];
    uint32_t x23 = (uint32_t)c->x[3];
    uint64_t x20 = c->x[4];
    uint64_t x25_64 = c->x[5];
    uint32_t w19 = (uint32_t)c->x[6];

    // Virtual call [*(x24_in) + 0x18]
    c->x[0] = (uint64_t)x24_in;
    guest_call(c, m_ld64(m, m_ldp32(m, x24_in) + 0x18u));

    // Murmur3 hash of name string at [x24_in + 8]
    uint32_t hash = helper_01001bf0(m, m_ldp32(m, x24_in + 8u), 0u);

    // BST lookup rooted at [x21 + 0x30]
    uint32_t node = m_ldp32(m, x21 + 0x30u);
    while (node != 0u) {
        uint32_t key = m_ld32(m, node + 0x30u);
        if (hash < key) {
            node = m_ldp32(m, node + 8u);
        } else if (key < hash) {
            node = m_ldp32(m, node + 0x10u);
        } else {
            break;
        }
    }
    if (node == 0u) {
        c->x[0] = 0ull;
        return;
    }

    uint32_t x24 = m_ldp32(m, node + 0x38u);
    if (x24 == 0u) {
        c->x[0] = 0ull;
        return;
    }

    uint32_t sp_src = m_ldp32(m, m_ldp32(m, x24 + 0x18u) + 0x38u);
    float spx = m_ldf32(m, sp_src + 0x0u);
    float spy = m_ldf32(m, sp_src + 0x4u);
    float spz = m_ldf32(m, sp_src + 0x8u);
    float spr = m_ldf32(m, sp_src + 0xcu);

    uint32_t w25 = 1u;
    uint32_t w8_vis = 1u;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0xd0ull);

    if (x25_64 != 0ull) {
        uint32_t x25 = (uint32_t)x25_64;
        spx = m_ldf32(m, x22 + 0x0cu) + spx;
        spy = m_ldf32(m, x22 + 0x1cu) + spy;
        spz = m_ldf32(m, x22 + 0x2cu) + spz;
        uint32_t flag_ne = (m_ld32(m, x21 + 0x194u) != 0u) ? 1u : 0u;

        uint32_t w26, w27_u;
        int skip_aabb = 0;
        if (m_ld8(m, m_ldp32(m, 0x042d2098u)) != 0u && spr > 11.0f) {
            uint32_t pl = m_ldp32(m, 0x042d20a0u);
            float d = (((m_ldf32(m, pl + 0u) * spx) + (m_ldf32(m, pl + 4u) * spy)) +
                       (m_ldf32(m, pl + 8u) * spz)) - m_ldf32(m, pl + 12u);
            float thr = m_ldf32(m, 0x040313b8u); // 0x011037a0
            if (d < thr) {
                w26 = 1u;
                w27_u = 0u;
                skip_aabb = 1;
            }
        }
        if (!skip_aabb) {
            uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d0780u));
            uint32_t aabb_ok = helper_017956e0(m, mgr, flag_ne << 1, spx, spy, spz);
            w26 = aabb_ok;
            w27_u = aabb_ok;
        }

        // Max scale component * spr
        float sc0 = m_ldf32(m, x23 + 0u);
        float sc1 = m_ldf32(m, x23 + 4u);
        float sc2 = m_ldf32(m, x23 + 8u);
        float m02 = (sc0 > sc2) ? sc0 : sc2;
        float m12 = (sc1 > sc2) ? sc1 : sc2;
        float smax = (sc0 > sc1) ? m02 : m12;
        spr = spr * smax;

        // Call 0x0173ca90(sp_va + 0x40) for curved-world position
        float cx, cy, cz;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_INLINE_TEST)
        helper_0173ca90_inline(m, spx, spy, spz, &cx, &cy, &cz);
#else
        c->sp = (uint64_t)sp_va;
        m_stf32(m, sp_va + 0x40u, spx);
        m_stf32(m, sp_va + 0x44u, spy);
        m_stf32(m, sp_va + 0x48u, spz);
        m_stf32(m, sp_va + 0x4cu, spr);
        c->x[0] = (uint64_t)(sp_va + 0x40u);
        guest_call(c, 0x0173ca90ull);
        cx = v_getf32(&c->v[0], 0);
        cy = v_getf32(&c->v[1], 0);
        cz = v_getf32(&c->v[2], 0);
#endif

        int32_t w27;
        bool main_in = ((w27_u & 1u) != 0u && helper_01047660(m, x25, cx, cy, cz, spr) != 0u);
        bool small_prop_culled = false;
#ifndef GAME_HOT_HLE_STANDALONE
        if (main_in && acnh_perf_should_cull_small_prop(m, x25, cx, cy, cz, spr)) {
            main_in = false;
            small_prop_culled = true;
        }
#endif
        if (small_prop_culled) {
            // Already culled tiny distant prop: IMMEDIATELY drop shadow too (skip helper_shadow_cull
            // & 0x01761840 so zero phantom shadow draws are emitted!).
            w25 = 0u;
            w8_vis = 0u;
#ifndef GAME_HOT_HLE_STANDALONE
            acnh_perf_note_shadow_prop_culled();
#endif
        } else {
            if (main_in) {
                uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d0780u));
                uint32_t hv  = helper_0173ca00(m, m_ldp32(m, mgr + 0x78u), cx, cy, cz, spr);
                w25 = hv;
                w27 = (int32_t)(hv & 1u);
            } else {
                w25 = 0u;
                w27 = -1;
            }

            uint32_t cond = w26 & ((w27 != 0) ? 1u : 0u);
            if (cond == 1u && (w25 & 1u) == 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
                // Upstream shadow-skip cull: DepthShadow::draw is skipped this frame, so drop
                // shadow-only behind-camera submissions (main_vis == 0) before helper_shadow_cull
                // & 0x01761840 — 100% ZERO visual diff!
                if (acnh_perf_is_shadow_skipped() ||
                    acnh_perf_should_cull_small_shadow(m, x25, cx, cy, cz, spr)) {
                    w8_vis = 0u;
                } else
#endif
                w8_vis = helper_shadow_cull(c, m_ldp32(m, 0x042d0780u),
                                            spx, spy, spz, spr, cx, cy, cz, spr, w27);
            } else {
                w8_vis = w25;
#ifndef GAME_HOT_HLE_STANDALONE
                // Main-pass visible object on shadow-skipped frame, or tiny distant flower/weed:
                // drop shadow flag while keeping main-pass draw 100% visible!
                if ((w8_vis & 1u) != 0u &&
                    (acnh_perf_is_shadow_skipped() ||
                     (spr < 7.5f && acnh_perf_should_cull_small_shadow(m, x25, cx, cy, cz, spr)))) {
                    w8_vis = 0u;
                }
#endif
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_SHADOW_CASCADE_TEST)
                // Wave 24: Lossless union-of-cascades shadow frustum cull for main-visible objects.
                // Clears shadow bit ONLY when strictly outside EVERY active DepthShadow cascade
                // (keeps main-pass draw w25 100% untouched!).
                if ((w8_vis & 1u) != 0u &&
                    helper_shadow_in_any_cascade(c, m_ldp32(m, 0x042d0780u), spx, spy, spz, spr) == 0u) {
                    w8_vis = 0u;
                }
#endif
            }
        }

        if (((w25 | w8_vis) & 1u) == 0u) {
            c->sp   = saved_sp;
            c->x[0] = 0ull;
            return;
        }
    }

    // Build scaled 3x4 matrix on stack [sp_va+0x10..0x3f], sphere at [sp_va+0x40..0x4f], flags at [sp_va+8..9]
    c->sp = (uint64_t)sp_va;
    float sc0 = m_ldf32(m, x23 + 0u);
    float sc1 = m_ldf32(m, x23 + 4u);
    float sc2 = m_ldf32(m, x23 + 8u);
    m_stf32(m, sp_va + 0x10u, m_ldf32(m, x22 + 0x00u) * sc0);
    m_stf32(m, sp_va + 0x20u, sc0 * m_ldf32(m, x22 + 0x10u));
    m_stf32(m, sp_va + 0x30u, sc0 * m_ldf32(m, x22 + 0x20u));
    m_stf32(m, sp_va + 0x14u, m_ldf32(m, x22 + 0x04u) * sc1);
    m_stf32(m, sp_va + 0x24u, sc1 * m_ldf32(m, x22 + 0x14u));
    m_stf32(m, sp_va + 0x34u, sc1 * m_ldf32(m, x22 + 0x24u));
    m_stf32(m, sp_va + 0x18u, m_ldf32(m, x22 + 0x08u) * sc2);
    m_stf32(m, sp_va + 0x28u, sc2 * m_ldf32(m, x22 + 0x18u));
    m_stf32(m, sp_va + 0x38u, sc2 * m_ldf32(m, x22 + 0x28u));
    m_st32(m,  sp_va + 0x1cu, m_ld32(m, x22 + 0x0cu));
    m_st32(m,  sp_va + 0x2cu, m_ld32(m, x22 + 0x1cu));
    m_st32(m,  sp_va + 0x3cu, m_ld32(m, x22 + 0x2cu));

    m_stf32(m, sp_va + 0x40u, spx);
    m_stf32(m, sp_va + 0x44u, spy);
    m_stf32(m, sp_va + 0x48u, spz);
    m_stf32(m, sp_va + 0x4cu, spr);
    m_st8(m, sp_va + 8u, (uint8_t)(w25 & 1u));
    m_st8(m, sp_va + 9u, (uint8_t)(w8_vis & 1u));

    c->x[0] = (uint64_t)x21;
    c->x[1] = (uint64_t)x24;
    c->x[2] = (uint64_t)(sp_va + 0x10u);
    c->x[3] = x20;
    c->x[4] = (uint64_t)(sp_va + 8u);
    c->x[5] = (uint64_t)(sp_va + 0x40u);
    guest_call(c, 0x01761840ull);

    c->sp   = saved_sp;
    c->x[0] = (uint64_t)((w25 | (w19 ^ 1u)) & 1u);
}

// 0x0166cf30 (152 insns, Worker #3 hotspot 3.0-3.7%): worker culling & draw submit
ACNH_HOT void hle_game_0166cf30(Cpu *c) {
    uint8_t *m      = c->mem;
    uint32_t x21    = (uint32_t)c->x[0];
    uint64_t x23_64 = c->x[1];
    uint32_t x22    = (uint32_t)c->x[2];
    uint64_t x25_64 = c->x[3];
    uint32_t w20    = (uint32_t)c->x[4];
    uint64_t x19    = c->x[5];
    uint32_t w24    = (uint32_t)c->x[6];

    uint32_t s8  = m_ldp32(m, m_ldp32(m, x21 + 8u) + 8u);
    uint32_t sub = s8 + 0x158u;
    c->x[0] = (uint64_t)sub;
    guest_call(c, m_ld64(m, m_ldp32(m, sub) + 0xf0u));

    if (x23_64 == 0ull || m_ld8(m, (uint32_t)c->x[0]) == 0u) return;

    uint32_t x23 = (uint32_t)x23_64;
    uint32_t w26 = 1u;
    uint32_t w0_vis = 1u;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0xa0ull);

    if (x25_64 != 0ull) {
        uint32_t x25    = (uint32_t)x25_64;
        uint32_t sp_src = m_ldp32(m, m_ldp32(m, x23 + 0x18u) + 0x38u);
        float spx = m_ldf32(m, x22 + 0x0cu) + m_ldf32(m, sp_src + 0x0u);
        float spy = m_ldf32(m, x22 + 0x1cu) + m_ldf32(m, sp_src + 0x4u);
        float spz = m_ldf32(m, x22 + 0x2cu) + m_ldf32(m, sp_src + 0x8u);
        float spr = m_ldf32(m, sp_src + 0xcu);

        float cx, cy, cz;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_INLINE_TEST)
        helper_0173ca90_inline(m, spx, spy, spz, &cx, &cy, &cz);
#else
        c->sp = (uint64_t)sp_va;
        m_stf32(m, sp_va + 0x10u, spx);
        m_stf32(m, sp_va + 0x14u, spy);
        m_stf32(m, sp_va + 0x18u, spz);
        m_stf32(m, sp_va + 0x1cu, spr);
        c->x[0] = (uint64_t)(sp_va + 0x10u);
        guest_call(c, 0x0173ca90ull);
        cx = v_getf32(&c->v[0], 0);
        cy = v_getf32(&c->v[1], 0);
        cz = v_getf32(&c->v[2], 0);
#endif

        uint32_t mgr_slot = m_ldp32(m, 0x042d0780u);
        uint32_t mgr      = m_ldp32(m, mgr_slot);
        if (helper_017956e0(m, mgr, 0u, spx, spy, spz) == 0u) {
            w26 = 0u;
            w0_vis = 0u;
        } else if (helper_01047660(m, x25, cx, cy, cz, spr) == 0u) {
            w26 = 0u;
#ifndef GAME_HOT_HLE_STANDALONE
            // Upstream shadow-skip cull: skip helper_shadow_cull on skipped DepthShadow frames
            // (never small-prop cull FieldUnit terrain/road/river/cliff meshes!).
            if (acnh_perf_is_shadow_skipped()) {
                w0_vis = 0u;
            } else
#endif
            w0_vis = helper_shadow_cull(c, mgr_slot, spx, spy, spz, spr, cx, cy, cz, spr, -1);
        } else {
            // W23: NEVER small-prop cull inside 0x0166cf30 (FieldUnitModelMgr)!
            // 10x10 FldUnit grass tiles have spr=7.071 (< 7.5f), causing missing rectangular terrain patches.
            uint32_t hv = helper_0173ca00(m, m_ldp32(m, m_ldp32(m, mgr_slot) + 0x78u), cx, cy, cz, spr);
            w26 = hv & 1u;
            w0_vis = hv;
#ifndef GAME_HOT_HLE_STANDALONE
            if ((w0_vis & 1u) != 0u && acnh_perf_is_shadow_skipped()) {
                w0_vis = 0u;
            }
#endif
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_SHADOW_CASCADE_TEST)
            // Wave 24: Lossless union-of-cascades shadow frustum cull for main-visible FieldUnit meshes.
            // Clears shadow bit ONLY when strictly outside EVERY active DepthShadow cascade
            // (keeps main-pass draw w26 100% untouched!).
            if ((w0_vis & 1u) != 0u &&
                helper_shadow_in_any_cascade(c, mgr_slot, spx, spy, spz, spr) == 0u) {
                w0_vis = 0u;
            }
#endif
            // Notice: if hv&1 != 0, w28 != 0 and tbnz w0,#0 jumps to 0x166d050 directly;
            // if hv&1 == 0, w28 == 0 so it ALSO jumps to 0x166d050!
        }
    }

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_INLINE_TEST)
    if (__builtin_expect(
            helper_0166d220_inline_w3_0(c, x21, x23, x22, w26, w0_vis, w20, x19, w24), 1)) {
        c->sp = saved_sp;
        return;
    }
#endif

    c->sp = (uint64_t)sp_va;
    m_st8(m, sp_va + 0x10u, (uint8_t)w26);
    m_st8(m, sp_va + 0x11u, (uint8_t)(w0_vis & 1u));
    c->x[0] = (uint64_t)x21;
    c->x[1] = x23_64;
    c->x[2] = (uint64_t)x22;
    c->x[3] = 0ull;
    c->x[4] = (uint64_t)(sp_va + 0x10u);
    c->x[5] = (uint64_t)w20;
    c->x[6] = x19;
    c->x[7] = (uint64_t)(w24 & 1u);
    guest_call(c, 0x0166d220ull);
    c->sp = saved_sp;
}

// ============================================================================
// Cluster 6: Worker hotspots
//   0x0152d260 (Worker #1, 4.2-4.4% wk), 0x0292edc0 (Worker #5, 1.8-2.8% wk)
// ============================================================================

// 0x0152d260 (109 insns, Worker #1 hotspot): 2D grid copy + dirty-bitset tile reset
void hle_game_0152d260(Cpu *c) {
    uint8_t *m      = c->mem;
    uint32_t x20    = (uint32_t)c->x[0];
    uint64_t x19_64 = c->x[1];
    if (x19_64 == 0ull) { c->x[0] = 0ull; return; }
    uint32_t x19 = (uint32_t)x19_64;
    if (m_ld64(m, x19 + 0x18u) == 0ull) { c->x[0] = 0ull; return; }

    uint32_t x21 = x20 + 0x28u;
    uint32_t w22 = m_ld32(m, x19 + 8u);
    c->x[0] = (uint64_t)x21;
    guest_call(c, m_ld64(m, m_ldp32(m, x21)));
    uint32_t r0 = (uint32_t)c->x[0];
    guest_call(c, m_ld64(m, m_ldp32(m, r0) + 0x18u));
    if (w22 != (uint32_t)c->x[0]) { c->x[0] = 0ull; return; }

    w22 = m_ld32(m, x19 + 0xcu);
    c->x[0] = (uint64_t)x21;
    guest_call(c, m_ld64(m, m_ldp32(m, x21)));
    uint32_t r1 = (uint32_t)c->x[0];
    guest_call(c, m_ld64(m, m_ldp32(m, r1) + 0x20u));
    if (w22 != (uint32_t)c->x[0]) { c->x[0] = 0ull; return; }

    uint32_t dst_buf = m_ldp32(m, x19 + 0x18u);
    c->x[0] = (uint64_t)x21;
    guest_call(c, m_ld64(m, m_ldp32(m, x21)));
    uint32_t obj = (uint32_t)c->x[0];

    // Inlined 0x01ee92a0(obj): lock
    uint32_t lp = m_ldp32(m, obj + 0x28u);
    if (lp) {
        uint64_t lq = m_ld64(m, lp);
        if (lq) {
            c->x[0] = lq;
            guest_call(c, m_ld64(m, m_ldp32(m, (uint32_t)lq)));
        }
    }

    c->x[0] = (uint64_t)obj;
    guest_call(c, m_ld64(m, m_ldp32(m, obj) + 0x18u));
    int32_t bw = (int32_t)c->x[0];

    c->x[0] = (uint64_t)obj;
    guest_call(c, m_ld64(m, m_ldp32(m, obj) + 0x20u));
    int32_t bh = (int32_t)c->x[0];
    uint64_t nbytes = (uint64_t)((int64_t)bw * (int64_t)bh) << 3;

    c->x[0] = (uint64_t)obj;
    c->x[1] = 0ull;
    c->x[2] = 0ull;
    guest_call(c, m_ld64(m, m_ldp32(m, obj) + 0x28u));
    uint32_t src_buf = m_ldp32(m, obj + 8u) + (uint32_t)c->x[0];
    if (nbytes != 0ull) {
        memcpy(m + dst_buf, m + src_buf, (size_t)nbytes);
    }

    // Inlined 0x01ee92d0(obj): unlock
    uint32_t up = m_ldp32(m, obj + 0x28u);
    if (up) {
        uint64_t uq = m_ld64(m, up + 8u);
        if (uq) {
            c->x[0] = uq;
            guest_call(c, m_ld64(m, m_ldp32(m, (uint32_t)uq)));
        }
    }

    // Inlined 0x01530900 -> 0x0152b400: copy origin (x, y)
    m_st32(m, x19 + 0x28u, m_ld32(m, x20 + 0x10u));
    m_st32(m, x19 + 0x2cu, m_ld32(m, x20 + 0x14u));

    // Inlined 0x0266a2c0(x20 + 0x1b8): check if dirty bitset is completely empty
    uint64_t bs_words64 = m_ld64(m, x20 + 0x1b8u);
    if (bs_words64 == 0ull) { c->x[0] = 1ull; return; }
    uint32_t bs_words = (uint32_t)bs_words64;
    uint32_t last_w   = (uint32_t)arm_asr32((int32_t)(m_ld32(m, x20 + 0x1c0u) - 1u), 5u);
    int all_zero = 1;
    for (uint32_t wi = 0u;; wi++) {
        if (m_ld32(m, bs_words + (wi << 2)) != 0u) { all_zero = 0; break; }
        if (wi >= last_w) break;
    }
    if (all_zero) { c->x[0] = 1ull; return; }

    // Nested 2D dirty-bitset scan (inlines 0x014dddf0, 0x0266a260, 0x0152b340, 0x01530910, 0x01f589e0, 0x0152b3e0)
    uint32_t h = m_ld32(m, x20 + 0x1ccu);
    if (h == 0u) { c->x[0] = 1ull; return; }

    uint32_t def_tile_va = m_ldp32(m, 0x042d25e0u);
    for (uint32_t gy = 0u; gy < h; gy++) {
        uint32_t w = m_ld32(m, x20 + 0x1c8u);
        for (uint32_t gx = 0u; gx < w; gx++) {
            uint64_t words64 = m_ld64(m, x20 + 0x1b8u);
            if (words64 != 0ull) {
                uint32_t gw = m_ld32(m, x20 + 0x1c8u);
                uint32_t gh = m_ld32(m, x20 + 0x1ccu);
                if (gw > gx && gh > gy) {
                    int32_t bit = (int32_t)(gw * gy + gx);
                    if (bit >= 0 && (int32_t)m_ld32(m, x20 + 0x1c0u) > bit) {
                        uint32_t wval = m_ld32(m, (uint32_t)words64 + (((uint32_t)bit >> 5) << 2));
                        if ((wval & (1u << ((uint32_t)bit & 31u))) != 0u) {
                            uint32_t stride = m_ld32(m, x19 + 0x0cu);
                            uint32_t cap    = m_ld32(m, x19 + 0x10u);
                            uint32_t tidx   = stride * gx + gy;
                            uint32_t base   = m_ldp32(m, x19 + 0x18u);
                            uint32_t dst    = (cap > tidx) ? (base + (uint32_t)((int32_t)tidx << 3)) : base;
                            m_st16(m, dst + 0u, m_ld16(m, def_tile_va + 0u));
                            m_st8(m,  dst + 2u, m_ld8(m,  def_tile_va + 2u));
                            m_st8(m,  dst + 3u, m_ld8(m,  def_tile_va + 3u));
                            m_st32(m, dst + 4u, m_ld32(m, def_tile_va + 4u));
                        }
                    }
                }
            }
            w = m_ld32(m, x20 + 0x1c8u);
        }
        h = m_ld32(m, x20 + 0x1ccu);
    }

    c->x[0] = 1ull;
}

// 0x0292edc0 (166 insns, Worker #5 hotspot): ui2d::Pane::CalculateMtx
void hle_game_0292edc0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t x20 = c->x[1];
    uint32_t x21 = (uint32_t)c->x[2];
    uint32_t w3  = (uint32_t)c->x[3];

    uint8_t w9 = m_ld8(m, x19 + 0x58u);
    if ((w9 & 1u) == 0u && m_ld8(m, x21 + 0x1du) == 0u) {
        if (w3 & 1u) { w9 |= 0x10u; m_st8(m, x19 + 0x58u, w9); }
        m_st8(m, x19 + 0x58u, (uint8_t)(w9 & 0x7fu));
        return;
    }

    uint8_t alpha_out;
    if (m_ld8(m, x21 + 0x1fu) != 0u && m_ld64(m, x19 + 0x18u) != 0ull) {
        float a = m_ldf32(m, x21 + 0x18u) * (float)m_ld8(m, x19 + 0x59u);
        alpha_out = (uint8_t)arm_fcvtzs_f32(a);
    } else {
        alpha_out = m_ld8(m, x19 + 0x59u);
    }
    m_st8(m, x19 + 0x5au, alpha_out);

    if ((w9 & 2u) != 0u && alpha_out == 0u && m_ld8(m, x21 + 0x1eu) == 0u) {
        if (w3 & 1u) { w9 |= 0x10u; m_st8(m, x19 + 0x58u, w9); }
        m_st8(m, x19 + 0x58u, (uint8_t)(w9 & 0x7fu));
        return;
    }

    uint32_t w8_b1 = w9 & 2u;
    uint32_t w22;
    if ((w9 & 0x40u) != 0u) {
        w22 = 1u;
    } else if ((w9 & 0x20u) != 0u) {
        uint64_t par64 = m_ld64(m, x19 + 0x18u);
        uint32_t pmtx  = (par64 != 0ull) ? ((uint32_t)par64 + 0x70u) : m_ldp32(m, x21 + 8u);
        uint32_t lmtx  = m_ldp32(m, x19 + 0xa0u);

        float l0[4], l1[4], l2[4];
        for (uint32_t k = 0u; k < 4u; k++) {
            l0[k] = m_ldf32(m, lmtx + 0x00u + (k << 2));
            l1[k] = m_ldf32(m, lmtx + 0x10u + (k << 2));
            l2[k] = m_ldf32(m, lmtx + 0x20u + (k << 2));
        }
        for (uint32_t row = 0u; row < 3u; row++) {
            float p0 = m_ldf32(m, pmtx + (row << 4) + 0x0u);
            float p1 = m_ldf32(m, pmtx + (row << 4) + 0x4u);
            float p2 = m_ldf32(m, pmtx + (row << 4) + 0x8u);
            float p3 = m_ldf32(m, pmtx + (row << 4) + 0xcu);
            for (uint32_t k = 0u; k < 4u; k++) {
                float acc = fmaf(l2[k], p2, fmaf(l1[k], p1, l0[k] * p0));
                float bias = (k == 3u) ? p3 : 0.0f;
                m_stf32(m, x19 + 0x70u + (row << 4) + (k << 2), bias + acc);
            }
        }
        w22 = 1u;
    } else if (((w3 | ((uint32_t)w9 >> 4)) & 1u) != 0u) {
        m_st8(m, x19 + 0x58u, (uint8_t)(w9 & 0xefu));
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)x21;
        guest_call(c, 0x0292f060ull);
        w8_b1 = m_ld8(m, x19 + 0x58u) & 2u;
        w22 = 1u;
    } else {
        w22 = 0u;
    }

    uint32_t head = x19 + 0x20u;
    uint8_t  a59;
    if (w8_b1 != 0u && (a59 = m_ld8(m, x19 + 0x59u)) != 0xffu) {
        float   saved_alpha = m_ldf32(m, x21 + 0x18u);
        uint8_t saved_flag  = m_ld8(m, x21 + 0x1fu);
        m_st8(m, x21 + 0x1fu, 1u);
        float inv255 = m_ldf32(m, 0x039d5bd8u);
        m_stf32(m, x21 + 0x18u, (saved_alpha * (float)a59) * inv255);

        uint32_t cur = m_ldp32(m, x19 + 0x28u);
        while (cur != head) {
            uint32_t child = cur - 8u;
            c->x[0] = (uint64_t)child;
            c->x[1] = x20;
            c->x[2] = (uint64_t)x21;
            c->x[3] = (uint64_t)w22;
            guest_call(c, m_ld64(m, m_ldp32(m, child) + 0x98u));
            cur = m_ldp32(m, child + 0x10u);
        }

        m_stf32(m, x21 + 0x18u, saved_alpha);
        m_st8(m, x21 + 0x1fu, saved_flag);
    } else {
        uint32_t cur = m_ldp32(m, x19 + 0x28u);
        while (cur != head) {
            uint32_t child = cur - 8u;
            c->x[0] = (uint64_t)child;
            c->x[1] = x20;
            c->x[2] = (uint64_t)x21;
            c->x[3] = (uint64_t)w22;
            guest_call(c, m_ld64(m, m_ldp32(m, child) + 0x98u));
            cur = m_ldp32(m, child + 0x10u);
        }
    }

    if ((m_ld8(m, x19 + 0x62u) & 2u) != 0u) {
        uint32_t b8  = m_ldp32(m, x19 + 0xa8u);
        uint32_t b9  = b8 + 0x0cu;
        uint32_t w8  = m_ld32(m, b8 + 0x10u);
        uint32_t x10 = w8 + 4u;
        uint32_t w11 = m_ld32(m, b9 + x10) + w8;
        int32_t  sb  = (int32_t)(int8_t)m_ld8(m, b9 + w11 + 0x0cu);
        x10 += (uint32_t)(sb << 2);
        uint32_t w10 = m_ld32(m, b9 + x10) + w8;
        c->x[0] = m_ld64(m, b9 + w10 + 8u);
        c->x[1] = x20;
        guest_call(c, 0x02931f70ull);
    }

    m_st8(m, x19 + 0x58u, (uint8_t)(m_ld8(m, x19 + 0x58u) | 0x80u));
    m_st8(m, x19 + 0x5cu, (uint8_t)(m_ld8(m, x19 + 0x5cu) | 0x10u));
}

// ============================================================================
// Registration table
// ============================================================================

static const GameHotHleEntry g_game_hot_hle_t3_table[] = {
    // Cluster 1: tiny <=15 insn pure leaves (0x02990780 5i, 0x01568070 13i, 0x01568360 14i) kept out of
    // HLE table so acnh_hot_0 inlines them in 1-5 cycles; 0x02ad78f0 (17i, 9 NEON ops) and
    // 0x0171d660 (43i, 2 calls) remain registered as native C HLEs.
    { 0x02ad78f0u, hle_game_02ad78f0, "game_02ad78f0" },
    { 0x0171d660u, hle_game_0171d660, "game_0171d660" },
    // Cluster 2: RTTI dispatch & compact loops
    { 0x0175cdb0u, hle_game_0175cdb0, "game_0175cdb0" },
    { 0x02ad8170u, hle_game_02ad8170, "game_02ad8170" },
    { 0x0295a1d0u, hle_game_0295a1d0, "game_0295a1d0" },
    { 0x02abd050u, hle_game_02abd050, "game_02abd050" },
    // Cluster 3: g3d Skeleton world matrix & skeletal anim Euler->Mat34
    { 0x02960c30u, hle_game_02960c30, "game_02960c30" },
    { 0x02959320u, hle_game_02959320, "game_02959320" },
    // Cluster 4: Field wind/flow query body
    { 0x0171dd40u, hle_game_0171dd40, "game_0171dd40" },
    // Cluster 5: Frustum/sphere/horizon culling & draw submission
    { 0x01761420u, hle_game_01761420, "game_01761420" },
    { 0x0166cf30u, hle_game_0166cf30, "game_0166cf30" },
    // Cluster 6: Worker hotspots
    { 0x0152d260u, hle_game_0152d260, "game_0152d260" },
    { 0x0292edc0u, hle_game_0292edc0, "game_0292edc0" },
};

const GameHotHleEntry *game_hot_hle_t3_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t3_table) / sizeof(g_game_hot_hle_t3_table[0]));
    }
    return g_game_hot_hle_t3_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t3_register(void) {
    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t3_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
