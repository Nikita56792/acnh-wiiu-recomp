// Native C HLE implementations of Tier-2 ACNH v1.0.0 gameplay hotspots.
// All guest memory accesses use c->mem + Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// FP contraction is disabled so separate ARM64 fmul+fadd/fsub stay 0-ULP bit-exact;
// ARM64 fmla instructions explicitly use fmaf().
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle_t2.h"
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
// Common endian-safe & ARM64-exact scalar helpers (32-bit compact guest VA)
// ============================================================================

static inline uint8_t  m_ld8(const uint8_t *m, uint32_t a)  { return le_ld8(m + a); }
static inline uint16_t m_ld16(const uint8_t *m, uint32_t a) { return le_ld16(m + a); }
static inline uint32_t m_ld32(const uint8_t *m, uint32_t a) { return le_ld32(m + a); }
static inline uint64_t m_ld64(const uint8_t *m, uint32_t a) { return le_ld64(m + a); }
static inline uint32_t m_ldp32(const uint8_t *m, uint32_t a){ return le_ld32(m + a); }
static inline float    m_ldf32(const uint8_t *m, uint32_t a){ return le_ldf32(m + a); }

static inline void m_st8(uint8_t *m, uint32_t a, uint8_t v)   { le_st8(m + a, v); }
static inline void m_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32(m + a, v); }
static inline void m_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64(m + a, v); }
static inline void m_stf32(uint8_t *m, uint32_t a, float v)   { le_stf32(m + a, v); }

// Fast guest call preserving caller's LR while setting exact AArch64 return address.
static inline void t2_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

// Out-of-line ldx32/stx32 atomic OR (ZERO raw lwarx/stwcx. emitted in this TU).
static inline uint32_t t2_atomic_or32(Cpu *c, uint32_t a, uint32_t bits) {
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

// ============================================================================
// Direct NVN C bridge dispatch (Wave J P2.4: 0x029a9960, 0x029ca240, 0x029ca4a0)
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE

#define T2_NVN_PROCS(X) \
    X(nvnCommandBufferSetScissor) \
    X(nvnCommandBufferSetViewport) \
    X(nvnCommandBufferSetDepthRange) \
    X(nvnCommandBufferSetRenderEnableConditional) \
    X(nvnCommandBufferSetRenderEnable) \
    X(nvnCommandBufferClearBuffer) \
    X(nvnCommandBufferReportValue) \
    X(nvnCommandBufferReportCounter) \
    X(nvnCommandBufferClearColor) \
    X(nvnCommandBufferClearDepthStencil)

#define T2_DECL_NVN(name) \
    static HostFn   s_t2_fn_##name   = NULL; \
    static uint32_t s_t2_va_##name   = 0u; \
    static uint32_t s_t2_slot_##name = 0u;
T2_NVN_PROCS(T2_DECL_NVN)
#undef T2_DECL_NVN

static inline uint32_t t2_ld32_relaxed(const uint32_t *p) {
#ifdef __WIIU__
    return *p;
#else
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#endif
}

static inline void t2_st32_relaxed(uint32_t *p, uint32_t v) {
#ifdef __WIIU__
    *p = v;
#else
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
#endif
}

static inline uint32_t t2_nvn_resolve_slot(const uint8_t *m, uint32_t got_va,
                                           uint32_t *slot_cache) {
    uint32_t slot = t2_ld32_relaxed(slot_cache);
    if (__builtin_expect(slot == 0u, 0)) {
        slot = m_ldp32(m, got_va);
        t2_st32_relaxed(slot_cache, slot);
    }
    return slot;
}

static inline void t2_call_nvn_direct(Cpu *c, uint32_t got_va, uint32_t *slot_cache,
                                      uint32_t expected_va, HostFn direct_fn,
                                      uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t slot = t2_nvn_resolve_slot(m, got_va, slot_cache);
    uint32_t lo   = m_ld32(m, slot);
    uint32_t hi   = m_ld32(m, slot + 4u);
    if (__builtin_expect(direct_fn != NULL && expected_va != 0u &&
                         lo == expected_va && hi == 0u, 1)) {
        direct_fn(c);
        return;
    }
    t2_call(c, ((uint64_t)hi << 32) | (uint64_t)lo, ret_lr);
}

#define T2_CALL_NVN(c, got_va, proc_name, ret_lr) \
    t2_call_nvn_direct((c), (got_va), &s_t2_slot_##proc_name, s_t2_va_##proc_name, s_t2_fn_##proc_name, (ret_lr))

#else

#define T2_CALL_NVN(c, got_va, proc_name, ret_lr) \
    do { \
        uint32_t _sl = m_ldp32((c)->mem, (got_va)); \
        t2_call((c), m_ld64((c)->mem, _sl), (ret_lr)); \
    } while (0)

#endif

static inline float u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

static inline uint32_t f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

// Exact AArch64 FCVTZS (32-bit signed int, round toward zero, saturate, NaN -> 0)
static inline int32_t arm_fcvtzs_f32(float f) {
    if (isnan(f)) return 0;
    if (f >= 2147483648.0f) return INT32_MAX;
    if (f <= -2147483648.0f) return INT32_MIN;
    return (int32_t)f;
}

// Exact AArch64 FCVTZU (32-bit unsigned int, round toward zero, saturate, NaN/neg -> 0)
static inline uint32_t arm_fcvtzu_f32(float f) {
    if (isnan(f) || f <= 0.0f) return 0u;
    if (f >= 4294967296.0f) return UINT32_MAX;
    return (uint32_t)f;
}

// Exact AArch64 ASR w, w, #imm (arithmetic shift right)
static inline int32_t arm_asr32(int32_t v, uint32_t sh) {
    uint32_t s = sh & 31u;
    if (s == 0u) return v;
    if (v < 0) return (int32_t)(~((~(uint32_t)v) >> s));
    return (int32_t)((uint32_t)v >> s);
}

// Exact AArch64 floor pattern used in 0x02aa3570: fcvtzs -> scvtf -> subtract 1 if (x != trunc && x < 0)
static inline int32_t arm_floor_i32(float x) {
    int32_t w8 = arm_fcvtzs_f32(x);
    float s17  = (float)w8;
    uint32_t adj = ((x != s17) && (x < 0.0f)) ? 1u : 0u;
    return (int32_t)((uint32_t)w8 - adj);
}

// ============================================================================
// Cluster 1: Trivial / Ultra-Hot Leaf Functions (0x0102cfd0, 0x0266a2c0)
// ============================================================================

void hle_game_0102cfd0(Cpu *c) {
    c->x[0] = c->x[0] + 0x24ull;
}

void hle_game_0266a2c0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0      = (uint32_t)c->x[0];
    uint64_t words64 = m_ld64(m, x0);
    if (words64 == 0ull) {
        c->x[0] = 1ull;
        return;
    }
    uint32_t words = (uint32_t)words64;
    uint32_t w10   = m_ld32(m, x0 + 8u) - 1u;
    uint32_t last  = (uint32_t)arm_asr32((int32_t)w10, 5u);
    uint32_t w9    = 0u;
    for (;;) {
        if (m_ld32(m, words + (w9 << 2)) != 0u) {
            c->x[0] = 0ull;
            return;
        }
        w9++;
        if (w9 > last) {
            c->x[0] = 1ull;
            return;
        }
    }
}

// ============================================================================
// Cluster 2: Field Bounds & Bitset Query (0x017b0230)
//   Inlines all 6 callees (0x01a137b0/01852360 pure no-side-effect hash switch,
//   0x01a13a80/01565080/0154f3b0, 0x0152c090, 0x01a13820, 0x0152c770, 0x0152c0e0).
// ============================================================================

void hle_game_017b0230(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x20     = (uint32_t)c->x[0];
    uint32_t x21     = (uint32_t)c->x[1];
    uint32_t w19     = (uint32_t)c->x[2];

    // 0x01a13a80 with field_id = 1:
    //   slot = *(0x042d1ba8); mgr = *slot; entry = *(mgr + 0x28 + 8 + (1 << 3)) = *(mgr + 0x38)
    uint32_t slot  = m_ldp32(m, 0x042d1ba8u);
    uint32_t mgr   = m_ldp32(m, slot);
    uint32_t entry = m_ldp32(m, mgr + 0x38u);
    uint32_t rect  = entry ? (entry + 0x38u) : m_ldp32(m, 0x042e6d40u);

    // 0x0152c090 + 0x0152c770: rect containment test
    int32_t px    = (int32_t)m_ld32(m, x21 + 8u);
    int32_t min_x = (int32_t)m_ld32(m, rect + 0x10u);
    int32_t max_x = (int32_t)m_ld32(m, rect + 0x20u);
    int32_t py    = (int32_t)m_ld32(m, x21 + 0xcu);
    int32_t min_y = (int32_t)m_ld32(m, rect + 0x14u);
    int32_t max_y = (int32_t)m_ld32(m, rect + 0x24u);

    if (min_x <= px && px <= max_x && min_y <= py && py <= max_y) {
        uint32_t w9 = ((uint32_t)py << 7) & 0xffffff00u;
        uint32_t w8 = w9 + (uint32_t)arm_asr32(px, 1u);
        if ((w8 >> 15) != 0u) {
            w19 = 0u;
        } else {
            uint32_t word = m_ld32(m, x20 + ((w8 >> 5) << 2) + 8u);
            uint32_t mask = 1u << (w8 & 31u);
            w19 = (word & mask) ? 1u : 0u;
        }
    }

    c->x[0] = (uint64_t)(w19 & 1u);
}

// ============================================================================
// Cluster 3: Matrix34 & Matrix44 Inverse Core (0x01058f00, 0x029a8a10)
// ============================================================================

__attribute__((noinline))
static uint32_t helper_01058f00_arr(float out[12], const float in[12]) {
    float s5  = in[0];  // [x1 + 0x00]
    float s3  = in[1];  // [x1 + 0x04]
    float s18 = in[2];  // [x1 + 0x08]
    float s5t = in[3];  // [x1 + 0x0c]
    float s1  = in[4];  // [x1 + 0x10]
    float s4  = in[5];  // [x1 + 0x14]
    float s16 = in[6];  // [x1 + 0x18]
    float s3t = in[7];  // [x1 + 0x1c]
    float s6  = in[8];  // [x1 + 0x20]
    float s7  = in[9];  // [x1 + 0x24]
    float s17 = in[10]; // [x1 + 0x28]
    float s17t= in[11]; // [x1 + 0x2c]

    float s0  = (s4 * s17) - (s7 * s16);
    float s19 = s16 * s6;
    float s20 = s17 * s1;
    float s18_c = s19 - s20;

    float s21 = (s5 * s0) + (s3 * s18_c);
    float s2  = (s7 * s1) - (s4 * s6);
    s21       = (s18 * s2) + s21;

    if (s21 == 0.0f) return 0u;

    float inv = 1.0f / s21;

    float s23 = (s17 * s3) - (s7 * s18);
    float s25 = s16 * s3;
    float s19_2 = s20 - s19;
    float s20_2 = s4 * s18;
    float s17_2 = s5 * s17;
    float s22   = s6 * s18;
    float s16_2 = (s5 * s16) - (s1 * s18);
    float s6_2  = (s5 * s7) - (s3 * s6);
    float s7_2  = s17_2 - s22;
    float s18_2 = s25 - s20_2;
    float s1_2  = (s5 * s4) - (s3 * s1);

    float o0  = s0 * inv;
    float s4_2 = s23 * inv;
    float o1  = -(s23 * inv);    // fnmul s20, s23, s21
    float s22_2 = s19_2 * inv;
    float o4  = -(s19_2 * inv);  // fnmul s19, s19, s21
    float s23_2 = s16_2 * inv;
    float o6  = -(s16_2 * inv);  // fnmul s16, s16, s21
    float o8  = s2 * inv;
    float s24_2 = s6_2 * inv;
    float o5  = s7_2 * inv;
    float o2  = s18_2 * inv;
    float o9  = -(s6_2 * inv);   // fnmul s6, s6, s21
    float o10 = s1_2 * inv;

    float o3  = ((s3t * s4_2) - (o0 * s5t)) - (o2 * s17t);
    float o7  = ((s22_2 * s5t) - (o5 * s3t)) + (s17t * s23_2);
    float o11 = ((s3t * s24_2) - (o8 * s5t)) - (o10 * s17t);

    out[0]  = o0;
    out[1]  = o1;
    out[2]  = o2;
    out[3]  = o3;
    out[4]  = o4;
    out[5]  = o5;
    out[6]  = o6;
    out[7]  = o7;
    out[8]  = o8;
    out[9]  = o9;
    out[10] = o10;
    out[11] = o11;
    return 1u;
}

static uint32_t helper_01058f00(uint8_t *m, uint32_t dst, uint32_t src) {
    float in[12], out[12];
    for (uint32_t i = 0u; i < 12u; i++) in[i] = m_ldf32(m, src + (i << 2));
    uint32_t ok = helper_01058f00_arr(out, in);
    if (ok) {
        for (uint32_t i = 0u; i < 12u; i++) m_stf32(m, dst + (i << 2), out[i]);
    }
    return ok;
}

void hle_game_01058f00(Cpu *c) {
    c->x[0] = (uint64_t)helper_01058f00(c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1]);
}

__attribute__((noinline))
static uint32_t helper_029a8a10_arr(float out[16], const float in[16]) {
    float s1  = in[0];  // [x1 + 0x00]
    float s0  = in[1];  // [x1 + 0x04]
    float s2  = in[2];  // [x1 + 0x08]
    float s6  = in[3];  // [x1 + 0x0c]
    float s4  = in[4];  // [x1 + 0x10]
    float s5  = in[5];  // [x1 + 0x14]
    float s3  = in[6];  // [x1 + 0x18]
    float s7  = in[7];  // [x1 + 0x1c]
    float s20 = in[8];  // [x1 + 0x20]
    float s23 = in[9];  // [x1 + 0x24]
    float s25 = in[10]; // [x1 + 0x28]
    float s24 = in[11]; // [x1 + 0x2c]
    float s17 = in[12]; // [x1 + 0x30]
    float s18 = in[13]; // [x1 + 0x34]
    float s19 = in[14]; // [x1 + 0x38]
    float s21 = in[15]; // [x1 + 0x3c]

    float s31 = s3 * s24;
    float s16 = s5 * s25;
    float s29 = s7 * s23;

    float s22 = (s29 * s19) + ((s31 * s18) + (s16 * s21));

    float s26 = s4 * s24;
    float s27 = s3 * s20;
    float s10 = s7 * s25;
    float s28_t = (s10 * s17) + ((s26 * s19) + (s27 * s21));

    s22 = (s1 * s22) + (s0 * s28_t);

    float s28 = s4 * s23;
    float s11 = s5 * s24;
    float s30 = s7 * s20;
    float s8_t = (s30 * s18) + ((s11 * s17) + (s28 * s21));

    float s9 = s5 * s20;
    s22 = (s2 * s8_t) + s22;

    float s8  = s4 * s25;
    float s12 = s3 * s23;
    float s13 = (s12 * s17) + ((s8 * s18) + (s9 * s19));
    s22 = (s6 * s13) + s22;

    s13 = (s10 * s18) + ((s11 * s19) + (s12 * s21));
    s22 = s22 - (s1 * s13);

    s13 = (s30 * s19) + ((s31 * s17) + (s8 * s21));
    s22 = s22 - (s0 * s13);

    s13 = (s29 * s17) + ((s26 * s18) + (s9 * s21));
    s22 = s22 - (s2 * s13);

    s13 = (s27 * s18) + ((s16 * s17) + (s28 * s19));
    s22 = s22 - (s6 * s13);

    if (s22 == 0.0f) return 0u;

    float det = s22;
    float sp_0c = s10 - s31; // [sp+0x0c] (stored as s31 at stp s29, s31, [sp+8])
    float sp_08 = s11 - s29; // [sp+0x08]
    float sp_1c = s12 - s16; // [sp+0x1c]

    float d12 = (s25 * s21) - (s24 * s19); // s12
    float d22 = (s23 * s21) - (s24 * s18); // s22
    float d10 = (s25 * s18) - (s23 * s19); // s10
    float d24 = (s20 * s21) - (s24 * s17); // s24
    float d14 = (s25 * s17) - (s20 * s19); // s14
    float d25 = (s23 * s17) - (s20 * s18); // s25

    float c13 = (s3 * s21) - (s7 * s19);   // s13
    float c15 = (s7 * s18) - (s5 * s21);   // s15
    float c23 = (s5 * s19) - (s3 * s18);   // s23
    float c20 = (s4 * s21) - (s7 * s17);   // s20
    float c16 = (s3 * s17) - (s4 * s19);   // s16 (copied to v26 later)

    float b11 = s30 - s26;                 // s11
    float b19 = s8 - s27;                  // s19
    float c21 = (s4 * s18) - (s5 * s17);   // s21
    float b30 = s9 - s28;                  // s30

    float sp_14 = ((s5 * d12) - (s3 * d22)) - (s7 * d10);
    float sp_10 = ((s6 * d10) + (s2 * d22)) - (s0 * d12);

    float o2_raw = (s6 * c23) + ((s0 * c13) + (s2 * c15));
    float o3_raw = (s6 * sp_1c) + ((s0 * sp_0c) + (s2 * sp_08));

    float o4_raw = ((s7 * d14) + (s3 * d24)) - (s4 * d12);
    float o5_raw = ((s1 * d12) - (s2 * d24)) - (s6 * d14);
    float o6_raw = ((s6 * c16) + (s2 * c20)) - (s1 * c13);
    float o7_raw = ((s6 * b19) + (s2 * b11)) - (s1 * sp_0c);

    float o12_raw = (s3 * d25) + ((s4 * d10) - (s5 * d14));
    float o8_raw  = ((s4 * d22) - (s5 * d24)) - (s7 * d25);

    float inv = 1.0f / det;

    float o9_raw  = ((s6 * d25) + (s0 * d24)) - (s1 * d22);
    float o10_raw = ((s6 * c21) - (s1 * c15)) - (s0 * c20);
    float o11_raw = ((s6 * b30) - (s1 * sp_08)) - (s0 * b11);

    float neg_s2 = -s2;
    float o13_raw = ((s0 * d14) - (s2 * d25)) - (s1 * d10);
    float o14_raw = ((c21 * neg_s2) - (s1 * c23)) - (s0 * c16);
    float o15_raw = ((b30 * neg_s2) - (s1 * sp_1c)) - (s0 * b19);

    out[0]  = sp_14 * inv;
    out[1]  = sp_10 * inv;
    out[2]  = o2_raw * inv;
    out[3]  = o3_raw * inv;
    out[4]  = o4_raw * inv;
    out[5]  = o5_raw * inv;
    out[6]  = o6_raw * inv;
    out[7]  = o7_raw * inv;
    out[8]  = o8_raw * inv;
    out[9]  = o9_raw * inv;
    out[10] = o10_raw * inv;
    out[11] = o11_raw * inv;
    out[12] = o12_raw * inv;
    out[13] = o13_raw * inv;
    out[14] = o14_raw * inv;
    out[15] = o15_raw * inv;
    return 1u;
}

static uint32_t helper_029a8a10(uint8_t *m, uint32_t dst, uint32_t src) {
    float in[16], out[16];
    for (uint32_t i = 0u; i < 16u; i++) in[i] = m_ldf32(m, src + (i << 2));
    uint32_t ok = helper_029a8a10_arr(out, in);
    if (ok) {
        for (uint32_t i = 0u; i < 16u; i++) m_stf32(m, dst + (i << 2), out[i]);
    }
    return ok;
}

void hle_game_029a8a10(Cpu *c) {
    c->x[0] = (uint64_t)helper_029a8a10(c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1]);
}

// ============================================================================
// Cluster 4: Shadow Frustum & Cascade Ortho Projection
//   0x02aa5890, 0x02aa3890, 0x02aa8e10, 0x02aa3570
// ============================================================================

static const int32_t k_frustum_faces[6][4] = {
    { 3, 7, 6, 2 },
    { 1, 5, 4, 0 },
    { 0, 4, 7, 3 },
    { 2, 6, 5, 1 },
    { 7, 4, 5, 6 },
    { 2, 1, 0, 3 },
};

__attribute__((noinline))
static void helper_02aa5890_core(uint8_t *m, uint32_t x19, uint32_t x22,
                                 const float corners[8][3], int32_t face_idx,
                                 float p4x, float p4y, float p4z) {
    float lx = m_ldf32(m, x22 + 0u);
    float ly = m_ldf32(m, x22 + 4u);
    float lz = m_ldf32(m, x22 + 8u);

    // Cross(lightDir, planeNormal)
    float s8  = (ly * p4z) - (lz * p4y);
    float s11 = (lz * p4x) - (p4z * lx);
    float s10 = (p4y * lx) - (ly * p4x);

    float len1 = sqrtf((s10 * s10) + ((s8 * s8) + (s11 * s11)));
    if (len1 > 0.0f) {
        float inv = 1.0f / len1;
        s8  = s8 * inv;
        s11 = inv * s11;
        s10 = inv * s10;
    }

    // Cross(s8/s11/s10, lightDir)
    float l2x = m_ldf32(m, x22 + 0u);
    float l2y = m_ldf32(m, x22 + 4u);
    float l2z = m_ldf32(m, x22 + 8u);
    float s9  = (s11 * l2z) - (s10 * l2y);
    float s10b = (s10 * l2x) - (s8 * l2z);
    float s11b = (s8 * l2y) - (s11 * l2x);

    float sq2  = (s11b * s11b) + ((s9 * s9) + (s10b * s10b));
    float len2 = sqrtf(sq2);
    if (len2 > 0.0f) {
        float inv = 1.0f / len2;
        s9   = s9 * inv;
        s10b = inv * s10b;
        s11b = inv * s11b;
        sq2  = ((s9 * s9) + (s10b * s10b)) + (s11b * s11b);
    }

    if (!(len2 > 0.0f)) return;

    float eps_lo = m_ldf32(m, 0x039d60f4u);
    float eps_hi = m_ldf32(m, 0x039d6188u);
    float diff   = sq2 + (-1.0f);
    if (!(diff >= eps_lo)) return; // b.lt
    if (!(diff <= eps_hi)) return; // b.hi

    int32_t  cnt     = (int32_t)m_ld32(m, x19 + 0x438u);
    uint32_t base_p  = x19 + 0x43cu;
    uint32_t slot_p  = ((uint32_t)cnt < 0x18u) ? (base_p + ((uint32_t)cnt << 4)) : base_p;

    const int32_t *fi = k_frustum_faces[face_idx];
    // Vertex 0 of face
    const float *v0 = corners[fi[0]];
    float s3 = ((s9 * v0[0]) + (s10b * v0[1])) + (s11b * v0[2]);
    m_stf32(m, slot_p + 0u,  s9);
    m_stf32(m, slot_p + 4u,  s10b);
    m_stf32(m, slot_p + 8u,  s11b);
    m_stf32(m, slot_p + 12u, s3);

    // Vertices 1..3 of face: keep max dot
    for (int k = 1; k < 4; k++) {
        const float *vk = corners[fi[k]];
        float d = ((s9 * vk[0]) + (s10b * vk[1])) + (s11b * vk[2]);
        if ((d - s3) > 0.0f) {
            s3 = d;
            m_stf32(m, slot_p + 0u,  s9);
            m_stf32(m, slot_p + 4u,  s10b);
            m_stf32(m, slot_p + 8u,  s11b);
            m_stf32(m, slot_p + 12u, s3);
        }
    }

    // Verify all 8 frustum corners lie behind this plane (dot - s3 <= 0)
    for (int k = 0; k < 8; k++) {
        float d = (((s9 * corners[k][0]) + (s10b * corners[k][1])) + (s11b * corners[k][2])) - s3;
        if (d > 0.0f) return;
    }

    // Dedup against existing planes
    int32_t cur_cnt = (int32_t)m_ld32(m, x19 + 0x438u);
    if (cur_cnt >= 1) {
        for (int32_t i = 0; i < cur_cnt; i++) {
            uint32_t ep = ((uint32_t)i < 0x18u) ? (base_p + ((uint32_t)i << 4)) : base_p;
            float ex = m_ldf32(m, ep + 0u);
            float ey = m_ldf32(m, ep + 4u);
            float ez = m_ldf32(m, ep + 8u);
            float dp = (((s9 * ex) + (s10b * ey)) + (s11b * ez)) + (-1.0f);
            if ((dp <= eps_hi) && (dp >= eps_lo)) {
                float old_d = m_ldf32(m, ep + 12u);
                m_stf32(m, ep + 12u, (s3 > old_d) ? s3 : old_d);
                return;
            }
        }
    }

    uint32_t dst_p = ((uint32_t)cur_cnt < 0x18u) ? (base_p + ((uint32_t)cur_cnt << 4)) : base_p;
    m_stf32(m, dst_p + 0u, s9);
    m_st32(m, dst_p + 4u,  m_ld32(m, slot_p + 4u));
    m_st32(m, dst_p + 8u,  m_ld32(m, slot_p + 8u));
    m_st32(m, dst_p + 12u, m_ld32(m, slot_p + 12u));
    m_st32(m, x19 + 0x438u, m_ld32(m, x19 + 0x438u) + 1u);
}

void hle_game_02aa5890(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t x19     = (uint32_t)c->x[0];
    uint32_t x22     = (uint32_t)c->x[1];
    uint32_t x20     = (uint32_t)c->x[2];
    int32_t  w21     = (int32_t)c->x[3];
    uint32_t x4      = (uint32_t)c->x[4];

    float corners[8][3];
    for (int k = 0; k < 8; k++) {
        corners[k][0] = m_ldf32(m, x20 + (uint32_t)(k * 12 + 0));
        corners[k][1] = m_ldf32(m, x20 + (uint32_t)(k * 12 + 4));
        corners[k][2] = m_ldf32(m, x20 + (uint32_t)(k * 12 + 8));
    }
    float p4x = m_ldf32(m, x4 + 0u);
    float p4y = m_ldf32(m, x4 + 4u);
    float p4z = m_ldf32(m, x4 + 8u);
    helper_02aa5890_core(m, x19, x22, corners, w21, p4x, p4y, p4z);
}

void hle_game_02aa3890(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t x20  = (uint32_t)c->x[0];
    uint32_t x21  = (uint32_t)c->x[1];
    uint32_t x2   = (uint32_t)c->x[2];
    uint32_t x19  = (uint32_t)c->x[3];
    uint32_t w22  = (uint32_t)c->x[4];
    float    s9   = v_getf32(&c->v[0], 0);
    float    s8   = v_getf32(&c->v[1], 0);

    float proj_in[16], inv_p[16] = {0};
    for (uint32_t i = 0u; i < 16u; i++) proj_in[i] = m_ldf32(m, x2 + (i << 2));
    (void)helper_029a8a10_arr(inv_p, proj_in);

    float view_in[12], inv_v[12] = {0};
    for (uint32_t i = 0u; i < 12u; i++) view_in[i] = m_ldf32(m, x21 + (i << 2));
    (void)helper_01058f00_arr(inv_v, view_in);

    float corners[8][3] = {
        { -1.0f, -1.0f, s8 },
        {  1.0f, -1.0f, s8 },
        {  1.0f, -1.0f, s9 },
        { -1.0f, -1.0f, s9 },
        { -1.0f,  1.0f, s8 },
        {  1.0f,  1.0f, s8 },
        {  1.0f,  1.0f, s9 },
        { -1.0f,  1.0f, s9 },
    };

    for (int i = 0; i < 8; i++) {
        float x = corners[i][0];
        float y = corners[i][1];
        float z = corners[i][2];

        float w = inv_p[15] + (((x * inv_p[12]) + (y * inv_p[13])) + (z * inv_p[14]));

        float vx = (inv_p[3] / w) + (((x * (inv_p[0] / w)) + (y * (inv_p[1] / w))) + (z * (inv_p[2] / w)));
        float vy = (inv_p[7] / w) + (((x * (inv_p[4] / w)) + (y * (inv_p[5] / w))) + (z * (inv_p[6] / w)));
        float vz = (inv_p[11] / w) + (((x * (inv_p[8] / w)) + (y * (inv_p[9] / w))) + (z * (inv_p[10] / w)));

        corners[i][0] = inv_v[3]  + (((vx * inv_v[0]) + (vy * inv_v[1])) + (vz * inv_v[2]));
        corners[i][1] = inv_v[7]  + (((vx * inv_v[4]) + (vy * inv_v[5])) + (vz * inv_v[6]));
        corners[i][2] = inv_v[11] + (((vx * inv_v[8]) + (vy * inv_v[9])) + (vz * inv_v[10]));
    }

    float cx = (corners[0][0] + corners[6][0]) * 0.5f;
    float cy = (corners[0][1] + corners[6][1]) * 0.5f;
    float cz = (corners[0][2] + corners[6][2]) * 0.5f;

    uint32_t do_sil = (x19 != 0u) ? (w22 & 1u) : 0u;
    uint32_t base_p = x20 + 0x43cu;
    float    eps_lo = m_ldf32(m, 0x039d60f4u);
    float    eps_hi = m_ldf32(m, 0x039d6188u);
    float    l_thr  = m_ldf32(m, 0x039d5bb8u);

    for (int f = 0; f < 6; f++) {
        const float *p0 = corners[k_frustum_faces[f][0]];
        const float *p1 = corners[k_frustum_faces[f][1]];
        const float *p2 = corners[k_frustum_faces[f][2]];

        float e1x = p2[0] - p0[0];
        float e1y = p2[1] - p0[1];
        float e1z = p2[2] - p0[2];
        float l1  = sqrtf(((e1x * e1x) + (e1y * e1y)) + (e1z * e1z));
        if (l1 > 0.0f) {
            float inv = 1.0f / l1;
            e1x = e1x * inv;
            e1y = e1y * inv;
            e1z = e1z * inv;
        }

        float e2x = p1[0] - p0[0];
        float e2y = p1[1] - p0[1];
        float e2z = p1[2] - p0[2];
        float l2  = sqrtf(((e2x * e2x) + (e2y * e2y)) + (e2z * e2z));
        if (l2 > 0.0f) {
            float inv = 1.0f / l2;
            e2x = e2x * inv;
            e2y = e2y * inv;
            e2z = e2z * inv;
        }

        float nx  = (e1y * e2z) - (e1z * e2y);
        float ny  = (e1z * e2x) - (e1x * e2z);
        float nz  = (e1x * e2y) - (e1y * e2x);
        float nsq = (nz * nz) + ((nx * nx) + (ny * ny));
        float nl  = sqrtf(nsq);
        if (nl > 0.0f) {
            float inv = 1.0f / nl;
            nx  = inv * nx;
            ny  = inv * ny;
            nz  = nz * inv;
            nsq = ((nx * nx) + (ny * ny)) + (nz * nz);
        }

        if (!(nl > 0.0f)) continue;
        float ndiff = nsq + (-1.0f);
        if (!(ndiff >= eps_lo)) continue;
        if (!(ndiff <= eps_hi)) continue;

        float d = ((p0[0] * nx) + (p0[1] * ny)) + (p0[2] * nz);

        int32_t  cnt    = (int32_t)m_ld32(m, x20 + 0x438u);
        uint32_t slot_p = ((uint32_t)cnt < 0x18u) ? (base_p + ((uint32_t)cnt << 4)) : base_p;
        m_stf32(m, slot_p + 0u,  nx);
        m_stf32(m, slot_p + 4u,  ny);
        m_stf32(m, slot_p + 8u,  nz);
        m_stf32(m, slot_p + 12u, d);

        float cd = (((cx * nx) + (cy * ny)) + (cz * nz)) - d;
        if (cd > 0.0f) {
            nx = -nx;
            ny = -ny;
            nz = -nz;
            d  = -d;
            m_stf32(m, slot_p + 0u,  nx);
            m_stf32(m, slot_p + 4u,  ny);
            m_stf32(m, slot_p + 8u,  nz);
            m_stf32(m, slot_p + 12u, d);
        }

        int skip_add = 0;
        if (x19 != 0u) {
            float ldot = ((m_ldf32(m, x19 + 0u) * nx) + (m_ldf32(m, x19 + 4u) * ny)) +
                         (m_ldf32(m, x19 + 8u) * nz);
            if (!(ldot > l_thr)) {
                skip_add = 1;
            }
        }

        if (!skip_add) {
            int32_t cur_cnt = (int32_t)m_ld32(m, x20 + 0x438u);
            int     merged  = 0;
            if (cur_cnt >= 1) {
                for (int32_t i = 0; i < cur_cnt; i++) {
                    uint32_t ep = ((uint32_t)i < 0x18u) ? (base_p + ((uint32_t)i << 4)) : base_p;
                    float ex = m_ldf32(m, ep + 0u);
                    float ey = m_ldf32(m, ep + 4u);
                    float ez = m_ldf32(m, ep + 8u);
                    float dp = (((nx * ex) + (ny * ey)) + (nz * ez)) + (-1.0f);
                    if ((dp <= eps_hi) && (dp >= eps_lo)) {
                        float old_d = m_ldf32(m, ep + 12u);
                        m_stf32(m, ep + 12u, (d > old_d) ? d : old_d);
                        merged = 1;
                        break;
                    }
                }
            }
            if (!merged) {
                uint32_t dst_p = ((uint32_t)cur_cnt < 0x18u) ? (base_p + ((uint32_t)cur_cnt << 4)) : base_p;
                m_stf32(m, dst_p + 0u, nx);
                m_st32(m, dst_p + 4u,  m_ld32(m, slot_p + 4u));
                m_st32(m, dst_p + 8u,  m_ld32(m, slot_p + 8u));
                m_st32(m, dst_p + 12u, m_ld32(m, slot_p + 12u));
                m_st32(m, x20 + 0x438u, m_ld32(m, x20 + 0x438u) + 1u);
            }
        }

        if (do_sil) {
            float p4x = m_ldf32(m, slot_p + 0u);
            float p4y = m_ldf32(m, slot_p + 4u);
            float p4z = m_ldf32(m, slot_p + 8u);
            helper_02aa5890_core(m, x20, x19, corners, f, p4x, p4y, p4z);
        }
    }
}

__attribute__((noinline))
static void helper_02aa8e10_core(const uint8_t *m, uint32_t x0,
                                 float aabb[6], const float mtx2[16], uint32_t x3) {
    uint32_t base = x0 + 0x18u;
    int32_t  sel  = (int32_t)m_ld32(m, x0 + 0x48u);
    uint32_t list = ((uint32_t)sel < 2u) ? (base + (uint32_t)(sel * 0x18)) : base;
    int32_t  poly_cnt = (int32_t)m_ld32(m, list + 0x10u);
    if (poly_cnt < 1) return;

    float m3[12];
    for (uint32_t i = 0u; i < 12u; i++) m3[i] = m_ldf32(m, x3 + (i << 2));

    for (int32_t pi = 0; ; ) {
        uint32_t p_cap = m_ld32(m, list);
        uint32_t p_arr = m_ldp32(m, list + 8u);
        uint32_t p_idx = ((uint32_t)pi < p_cap) ? (uint32_t)pi : 0u;
        uint32_t poly  = m_ldp32(m, p_arr + (p_idx << 3));
        int32_t  vcnt  = (int32_t)m_ld32(m, poly + 0x10u);

        if (vcnt >= 1) {
            float min_x = aabb[0];
            for (int32_t vi = 0; ; ) {
                uint32_t v_cap = m_ld32(m, poly);
                uint32_t v_arr = m_ldp32(m, poly + 8u);
                uint32_t vp    = ((uint32_t)vi < v_cap) ? (v_arr + (uint32_t)(vi * 12)) : v_arr;

                float vx = m_ldf32(m, vp + 0u);
                float vy = m_ldf32(m, vp + 4u);
                float vz = m_ldf32(m, vp + 8u);

                float tx = m3[3]  + (((vx * m3[0]) + (vy * m3[1])) + (vz * m3[2]));
                float ty = m3[7]  + (((vx * m3[4]) + (vy * m3[5])) + (vz * m3[6]));
                float tz = m3[11] + (((vx * m3[8]) + (vy * m3[9])) + (vz * m3[10]));

                float w  = mtx2[15] + (((tx * mtx2[12]) + (ty * mtx2[13])) + (tz * mtx2[14]));

                float px = (mtx2[3] / w) + (((tx * (mtx2[0] / w)) + (ty * (mtx2[1] / w))) + (tz * (mtx2[2] / w)));
                float py = (mtx2[7] / w) + (((tx * (mtx2[4] / w)) + (ty * (mtx2[5] / w))) + (tz * (mtx2[6] / w)));
                float pz = (mtx2[11] / w) + (((tx * (mtx2[8] / w)) + (ty * (mtx2[9] / w))) + (tz * (mtx2[10] / w)));

                if (min_x > px) {
                    min_x = px;
                    aabb[0] = px;
                }
                if (aabb[1] > py) aabb[1] = py;
                if (aabb[2] > pz) aabb[2] = pz;
                if (aabb[3] < px) aabb[3] = px;
                if (aabb[4] < py) aabb[4] = py;
                if (aabb[5] < pz) aabb[5] = pz;

                vi++;
                int32_t cur_vcnt = (int32_t)m_ld32(m, poly + 0x10u);
                if (vi >= cur_vcnt) break;
            }
        }

        int32_t cur_sel = (int32_t)m_ld32(m, x0 + 0x48u);
        list = ((uint32_t)cur_sel < 2u) ? (base + (uint32_t)(cur_sel * 0x18)) : base;
        pi++;
        int32_t cur_pcnt = (int32_t)m_ld32(m, list + 0x10u);
        if (pi >= cur_pcnt) break;
    }
}

void hle_game_02aa8e10(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t x1  = (uint32_t)c->x[1];
    uint32_t x2  = (uint32_t)c->x[2];
    uint32_t x3  = (uint32_t)c->x[3];

    float aabb[6], mtx2[16];
    for (uint32_t i = 0u; i < 6u; i++)  aabb[i] = m_ldf32(m, x1 + (i << 2));
    for (uint32_t i = 0u; i < 16u; i++) mtx2[i] = m_ldf32(m, x2 + (i << 2));
    helper_02aa8e10_core(m, x0, aabb, mtx2, x3);
    for (uint32_t i = 0u; i < 6u; i++)  m_stf32(m, x1 + (i << 2), aabb[i]);
}

void hle_game_02aa3570(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t x19  = (uint32_t)c->x[0];
    uint32_t x1   = (uint32_t)c->x[1];
    uint32_t w20  = (uint32_t)c->x[2];
    uint32_t x21  = (uint32_t)c->x[3];
    uint32_t x22  = x19 + 0x150u;

    float b[16];
    for (uint32_t i = 0u; i < 16u; i++) b[i] = m_ldf32(m, x19 + 0x180u + (i << 2));

    if (w20 == 0u) {
        uint64_t orig_sp = c->sp;
        uint32_t frame   = (uint32_t)(orig_sp - 0x80ull);
        c->sp = (uint64_t)frame;
        for (uint32_t i = 0u; i < 16u; i++) {
            m_st32(m, frame + 0x40u + (i << 2), f32_to_u32(b[i]));
        }

        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)frame;
        c->x[2] = (uint64_t)(frame + 0x40u);
        c->x[3] = (uint64_t)x22;
        c->x[4] = (uint64_t)x1;
        guest_call(c, 0x02aa4a40ull);
        uint32_t ok = (uint32_t)c->x[0];

        // Read back B (in case 0x02aa4a40 modified it)
        for (uint32_t i = 0u; i < 16u; i++) b[i] = m_ldf32(m, frame + 0x40u + (i << 2));

        if (ok & 1u) {
            float a[16];
            for (uint32_t i = 0u; i < 16u; i++) a[i] = m_ldf32(m, frame + (i << 2));
            float res[16];
            for (int r = 0; r < 4; r++) {
                float a0 = a[r * 4 + 0], a1 = a[r * 4 + 1], a2 = a[r * 4 + 2], a3 = a[r * 4 + 3];
                for (int k = 0; k < 4; k++) {
                    float acc = b[0 + k] * a0;
                    acc = fmaf(b[4 + k], a1, acc);
                    acc = fmaf(b[8 + k], a2, acc);
                    acc = fmaf(b[12 + k], a3, acc);
                    res[r * 4 + k] = acc;
                }
            }
            for (int i = 0; i < 16; i++) b[i] = res[i];
        }
        c->sp = orig_sp;
    }

    float aabb[6] = {
        u32_to_f32(0x7f7fffffu), u32_to_f32(0x7f7fffffu), u32_to_f32(0x7f7fffffu),
        u32_to_f32(0xff7fffffu), u32_to_f32(0xff7fffffu), u32_to_f32(0xff7fffffu),
    };
    helper_02aa8e10_core(m, x19 + 0x78u, aabb, b, x22);

    float s2  = aabb[0]; // min_x
    float s16 = aabb[1]; // min_y
    float s6  = aabb[2]; // min_z
    float s0  = aabb[3]; // max_x
    float s5  = aabb[4]; // max_y
    float s7  = aabb[5]; // max_z

    if (s2 > s0 || s16 > s5 || s6 > s7) return;

    int32_t raw_w = (int32_t)m_ld32(m, x21 + 0u);
    int32_t raw_h = (int32_t)m_ld32(m, x21 + 4u);

    float s18, s17;
    if (w20 == 2u && m_ld8(m, x19 + 0x5bcu) != 0u) {
        float s19 = s0 - s2;
        float cx  = (s0 + s2) * 0.5f;
        float hs  = m_ldf32(m, x19 + 0x124u) * 0.5f;
        float s21 = cx - hs;
        s0        = cx + hs;
        s2        = s2 - s21;
        s18       = s0 - s21;

        float s20 = s5 - s16;
        float cy  = (s5 + s16) * 0.5f;
        float s22 = cy - hs;
        s5        = cy + hs;
        s16       = s16 - s22;
        s17       = s5 - s22;

        m_stf32(m, x19 + 0x5c0u, s2 / s18);
        m_stf32(m, x19 + 0x5c4u, s16 / s17);
        m_stf32(m, x19 + 0x5c8u, s19 / s18);
        m_stf32(m, x19 + 0x5ccu, s20 / s17);
        s16 = s22;
        s2  = s21;
    } else {
        s18 = s0 - s2;
        s17 = s5 - s16;
        m_st64(m, x19 + 0x5c0u, 0ull);
        m_st64(m, x19 + 0x5c8u, 0x3f8000003f800000ull);
    }

    float v2_0 = 2.0f / s18;
    float v2_3 = (-s0 / s18) - (s2 / s18);
    float v5_1 = 2.0f / s17;
    float v5_3 = (-s5 / s17) - (s16 / s17);
    float dz   = s7 - s6;
    float v6_2 = 2.0f / dz;
    float v6_3 = (-s7 / dz) - (s6 / dz);

    if (w20 == 2u && m_ld8(m, x19 + 0x5bcu) != 0u) {
        float hw = (float)raw_w * 0.5f;
        float hh = (float)raw_h * 0.5f;
        v2_3 = (float)arm_floor_i32(hw * v2_3) / hw;
        v5_3 = (float)arm_floor_i32(hh * v5_3) / hh;
    }

    float r0[4] = { v2_0, 0.0f, 0.0f, v2_3 };
    float r1[4] = { 0.0f, v5_1, 0.0f, v5_3 };
    float r2[4] = { 0.0f, 0.0f, v6_2, v6_3 };

    float q3[4], q4[4], q7[4], q0[4];
    for (int k = 0; k < 4; k++) {
        float b0 = b[0 + k], b1 = b[4 + k], b2 = b[8 + k], b3 = b[12 + k];
        q3[k] = fmaf(b3, r0[3], fmaf(b2, r0[2], fmaf(b1, r0[1], b0 * r0[0])));
        q4[k] = fmaf(b3, r1[3], fmaf(b2, r1[2], fmaf(b1, r1[1], b0 * r1[0])));
        q7[k] = fmaf(b3, r2[3], fmaf(b2, r2[2], fmaf(b1, r2[1], b0 * r2[0])));
        float z = fmaf(0.0f, b2, fmaf(0.0f, b1, b0 * 0.0f));
        q0[k] = b3 + z;
    }

    // Store view matrix [x19+0x150..+0x17f] -> [x19+0x270..+0x29f], and proj [q3,q4,q7,q0] -> [x19+0x2a0..+0x2df]
    for (uint32_t i = 0u; i < 12u; i++) {
        m_st32(m, x19 + 0x270u + (i << 2), m_ld32(m, x19 + 0x150u + (i << 2)));
    }
    for (uint32_t k = 0u; k < 4u; k++) {
        m_stf32(m, x19 + 0x2a0u + (k << 2), q3[k]);
        m_stf32(m, x19 + 0x2b0u + (k << 2), q4[k]);
        m_stf32(m, x19 + 0x2c0u + (k << 2), q7[k]);
        m_stf32(m, x19 + 0x2d0u + (k << 2), q0[k]);
    }
}

// ============================================================================
// Cluster 5: View Frustum Culling Plane & AABB Builder (0x02a3a3f0)
// ============================================================================

static inline void frustum_plane_normal(uint8_t *m, uint32_t base,
                                        uint32_t a_off, uint32_t b_off, uint32_t c_off,
                                        uint32_t out_off) {
    float ax = m_ldf32(m, base + a_off + 0u);
    float ay = m_ldf32(m, base + a_off + 4u);
    float az = m_ldf32(m, base + a_off + 8u);
    float bx = m_ldf32(m, base + b_off + 0u);
    float by = m_ldf32(m, base + b_off + 4u);
    float bz = m_ldf32(m, base + b_off + 8u);
    float cx = m_ldf32(m, base + c_off + 0u);
    float cy = m_ldf32(m, base + c_off + 4u);
    float cz = m_ldf32(m, base + c_off + 8u);

    float e1x = ax - bx, e1y = ay - by, e1z = az - bz;
    float e2x = cx - bx, e2y = cy - by, e2z = cz - bz;

    float nx = (e1y * e2z) - (e1z * e2y);
    float ny = (e1z * e2x) - (e1x * e2z);
    float nz = (e1x * e2y) - (e1y * e2x);

    m_stf32(m, base + out_off + 0u, nx);
    m_stf32(m, base + out_off + 4u, ny);
    m_stf32(m, base + out_off + 8u, nz);

    float len = sqrtf((nz * nz) + ((nx * nx) + (ny * ny)));
    if (len > 0.0f) {
        float inv = 1.0f / len;
        m_stf32(m, base + out_off + 0u, inv * nx);
        m_stf32(m, base + out_off + 4u, inv * ny);
        m_stf32(m, base + out_off + 8u, inv * nz);
    }
}

void hle_game_02a3a3f0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x1  = (uint32_t)c->x[1];
    uint32_t x2  = (uint32_t)c->x[2];
    float    s0  = v_getf32(&c->v[0], 0);
    float    s1  = v_getf32(&c->v[1], 0);
    float    s2  = v_getf32(&c->v[2], 0);
    float    s3  = v_getf32(&c->v[3], 0);

    float proj[16];
    for (uint32_t i = 0u; i < 16u; i++) {
        uint32_t bits = m_ld32(m, x1 + (i << 2));
        m_st32(m, x19 + 0x60u + (i << 2), bits);
        proj[i] = u32_to_f32(bits);
    }
    m_stf32(m, x19 + 0xe0u, s0);
    m_stf32(m, x19 + 0xe4u, s1);
    m_stf32(m, x19 + 0xe8u, s2);
    m_stf32(m, x19 + 0xecu, s3);
    m_st32(m,  x19 + 0xfcu,  m_ld32(m, x2 + 0u));
    m_st32(m,  x19 + 0x100u, m_ld32(m, x2 + 4u));
    uint8_t is_persp = (s2 > 0.0f) ? 1u : 0u;
    m_st8(m, x19 + 0x234u, is_persp);

    float inv_p[16];
    if (helper_029a8a10_arr(inv_p, proj)) {
        for (uint32_t i = 0u; i < 16u; i++) m_stf32(m, x19 + 0xa0u + (i << 2), inv_p[i]);
    } else {
        for (uint32_t i = 0u; i < 16u; i++) inv_p[i] = m_ldf32(m, x19 + 0xa0u + (i << 2));
    }

    // Transform 8 NDC corners from static table 0x03a577a0 into [x19+0x144 .. x19+0x1a3]
    for (uint32_t i = 0u; i < 8u; i++) {
        uint32_t tp = 0x03a577a0u + (i << 4);
        float c0 = m_ldf32(m, tp + 0u);
        float c1 = m_ldf32(m, tp + 4u);
        float c2 = m_ldf32(m, tp + 8u);
        float c3 = m_ldf32(m, tp + 12u);

        float x = (((c0 * inv_p[0])  + (c1 * inv_p[1]))  + (c2 * inv_p[2]))  + (c3 * inv_p[3]);
        float y = (((c0 * inv_p[4])  + (c1 * inv_p[5]))  + (c2 * inv_p[6]))  + (c3 * inv_p[7]);
        float z = (((c0 * inv_p[8])  + (c1 * inv_p[9]))  + (c2 * inv_p[10])) + (c3 * inv_p[11]);
        float w = (((c0 * inv_p[12]) + (c1 * inv_p[13])) + (c2 * inv_p[14])) + (c3 * inv_p[15]);
        float inv_w = 1.0f / w;

        uint32_t dst = x19 + 0x144u + (i * 12u);
        m_stf32(m, dst + 0u, x * inv_w);
        m_stf32(m, dst + 4u, y * inv_w);
        m_stf32(m, dst + 8u, z * inv_w);
    }

    if (m_ld8(m, x19 + 0x234u) != 0u) {
        v_set32(&c->v[0], m_ld32(m, x19 + 0xe8u));
        guest_call(c, 0x0320ec50ull); // tanf
        m_stf32(m, x19 + 0xf0u, v_getf32(&c->v[0], 0));

        float half_fov = m_ldf32(m, x19 + 0xe8u) * 0.5f;
        v_set32(&c->v[0], f32_to_u32(half_fov));
        guest_call(c, 0x0320ec50ull); // tanf
        float t_half = v_getf32(&c->v[0], 0);
        m_stf32(m, x19 + 0xf4u, t_half);
        m_stf32(m, x19 + 0xf8u, 1.0f / t_half);
    } else {
        float h = m_ldf32(m, x19 + 0x154u) - m_ldf32(m, x19 + 0x148u);
        m_stf32(m, x19 + 0xf0u, h);
        m_stf32(m, x19 + 0xf4u, h);
        m_stf32(m, x19 + 0xf8u, 1.0f);
    }

    // 4 side frustum plane normals:
    //   Left   [0x104]: (v0 - v4) x (v1 - v4)  (0x144, 0x174, 0x150)
    //   Top    [0x11c]: (v1 - v5) x (v2 - v5)  (0x150, 0x180, 0x15c)
    //   Right  [0x110]: (v2 - v6) x (v3 - v6)  (0x15c, 0x18c, 0x168)
    //   Bottom [0x128]: (v3 - v7) x (v0 - v7)  (0x168, 0x198, 0x144)
    frustum_plane_normal(m, x19, 0x144u, 0x174u, 0x150u, 0x104u);
    frustum_plane_normal(m, x19, 0x150u, 0x180u, 0x15cu, 0x11cu);
    frustum_plane_normal(m, x19, 0x15cu, 0x18cu, 0x168u, 0x110u);
    frustum_plane_normal(m, x19, 0x168u, 0x198u, 0x144u, 0x128u);

    // 4 plane distances
    float d_left = ((m_ldf32(m, x19 + 0x144u) * m_ldf32(m, x19 + 0x104u)) +
                    (m_ldf32(m, x19 + 0x148u) * m_ldf32(m, x19 + 0x108u))) +
                   (m_ldf32(m, x19 + 0x14cu) * m_ldf32(m, x19 + 0x10cu));
    float d_right = ((m_ldf32(m, x19 + 0x15cu) * m_ldf32(m, x19 + 0x110u)) +
                     (m_ldf32(m, x19 + 0x160u) * m_ldf32(m, x19 + 0x114u))) +
                    (m_ldf32(m, x19 + 0x164u) * m_ldf32(m, x19 + 0x118u));
    float d_top = ((m_ldf32(m, x19 + 0x150u) * m_ldf32(m, x19 + 0x11cu)) +
                   (m_ldf32(m, x19 + 0x154u) * m_ldf32(m, x19 + 0x120u))) +
                  (m_ldf32(m, x19 + 0x158u) * m_ldf32(m, x19 + 0x124u));
    float d_bot = ((m_ldf32(m, x19 + 0x168u) * m_ldf32(m, x19 + 0x128u)) +
                   (m_ldf32(m, x19 + 0x16cu) * m_ldf32(m, x19 + 0x12cu))) +
                  (m_ldf32(m, x19 + 0x170u) * m_ldf32(m, x19 + 0x130u));
    m_stf32(m, x19 + 0x134u, d_left);
    m_stf32(m, x19 + 0x138u, d_right);
    m_stf32(m, x19 + 0x13cu, d_top);
    m_stf32(m, x19 + 0x140u, d_bot);

    // Local-space AABB [x19+0x204..+0x218] initialized to (+FLT_MAX, -FLT_MAX) and expanded across 8 corners
    float min_x = u32_to_f32(0x7f7fffffu);
    float min_y = u32_to_f32(0x7f7fffffu);
    float min_z = u32_to_f32(0x7f7fffffu);
    float max_x = u32_to_f32(0xff7fffffu);
    float max_y = u32_to_f32(0xff7fffffu);
    float max_z = u32_to_f32(0xff7fffffu);

    for (uint32_t i = 0u; i < 8u; i++) {
        uint32_t vp = x19 + 0x144u + (i * 12u);
        float vx = m_ldf32(m, vp + 0u);
        float vy = m_ldf32(m, vp + 4u);
        float vz = m_ldf32(m, vp + 8u);
        if (vx < min_x) min_x = vx;
        if (vy < min_y) min_y = vy;
        if (vz < min_z) min_z = vz;
        if (vx > max_x) max_x = vx;
        if (vy > max_y) max_y = vy;
        if (vz > max_z) max_z = vz;
    }
    m_stf32(m, x19 + 0x204u, min_x);
    m_stf32(m, x19 + 0x208u, min_y);
    m_stf32(m, x19 + 0x20cu, min_z);
    m_stf32(m, x19 + 0x210u, max_x);
    m_stf32(m, x19 + 0x214u, max_y);
    m_stf32(m, x19 + 0x218u, max_z);

    // Tail call 0x02a39990(x19)
    c->x[0] = (uint64_t)x19;
    guest_call(c, 0x02a39990ull);
}

// ============================================================================
// Cluster 6: Viewport Orientation Transform & Apply (0x029a9a80, 0x029a9960)
// ============================================================================

__attribute__((noinline))
static void helper_029a9a80_core(const uint8_t *m, uint32_t x0, uint32_t x2,
                                 float *out_x, float *out_y) {
    float s1 = m_ldf32(m, x0 + 8u);
    float s0 = m_ldf32(m, x0 + 0xcu);
    uint32_t rot = m_ld32(m, x0 + 0x18u);

    float vx, vy;
    switch (rot) {
        case 1u: {
            float w = m_ldf32(m, x0 + 0x10u) - s1;
            vx = s0;
            vy = (m_ldf32(m, x2 + 0xcu) - w) - s1;
            break;
        }
        case 2u: {
            float h = m_ldf32(m, x0 + 0x14u) - s0;
            vx = (m_ldf32(m, x2 + 8u) - h) - s0;
            vy = s1;
            break;
        }
        case 3u: {
            float w = m_ldf32(m, x0 + 0x10u) - s1;
            float h = m_ldf32(m, x0 + 0x14u) - s0;
            vx = (m_ldf32(m, x2 + 8u) - w) - s1;
            vy = (m_ldf32(m, x2 + 0xcu) - h) - s0;
            break;
        }
        case 4u: {
            float w = m_ldf32(m, x0 + 0x10u) - s1;
            vx = (m_ldf32(m, x2 + 8u) - w) - s1;
            vy = s0;
            break;
        }
        case 5u: {
            float h = m_ldf32(m, x0 + 0x14u) - s0;
            vx = s1;
            vy = (m_ldf32(m, x2 + 0xcu) - h) - s0;
            break;
        }
        default: {
            vx = s1;
            vy = s0;
            break;
        }
    }

    vx = vx / m_ldf32(m, x2 + 8u);
    vy = vy / m_ldf32(m, x2 + 0xcu);

    float x_min = m_ldf32(m, x2 + 0x10u);
    float y_min = m_ldf32(m, x2 + 0x14u);
    vx = (vx * (m_ldf32(m, x2 + 0x18u) - x_min)) + x_min;
    vy = (vy * (m_ldf32(m, x2 + 0x1cu) - y_min)) + y_min;

    *out_x = vx;
    *out_y = vy;
}

void hle_game_029a9a80(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t x1  = (uint32_t)c->x[1];
    uint32_t x2  = (uint32_t)c->x[2];

    // Preserve exact aliasing behavior in case x1 overlaps x0 or x2
    uint32_t w8  = m_ld32(m, x0 + 8u);
    m_st32(m, x1 + 0u, w8);
    uint32_t w9  = m_ld32(m, x0 + 0xcu);
    m_st32(m, x1 + 4u, w9);
    uint32_t rot = m_ld32(m, x0 + 0x18u);
    float    s1  = u32_to_f32(w8);
    float    s0  = u32_to_f32(w9);
    float    vx, vy;

    switch (rot) {
        case 1u: {
            float w = m_ldf32(m, x0 + 0x10u) - m_ldf32(m, x0 + 8u);
            m_st32(m, x1 + 0u, w9);
            vy = (m_ldf32(m, x2 + 0xcu) - w) - s1;
            m_stf32(m, x1 + 4u, vy);
            vx = s0;
            break;
        }
        case 2u: {
            float h = m_ldf32(m, x0 + 0x14u) - m_ldf32(m, x0 + 0xcu);
            m_st32(m, x1 + 4u, w8);
            vx = (m_ldf32(m, x2 + 8u) - h) - s0;
            vy = s1;
            m_stf32(m, x1 + 0u, vx);
            break;
        }
        case 3u: {
            float w = m_ldf32(m, x0 + 0x10u) - m_ldf32(m, x0 + 8u);
            float h = m_ldf32(m, x0 + 0x14u) - m_ldf32(m, x0 + 0xcu);
            vx = (m_ldf32(m, x2 + 8u) - w) - s1;
            vy = (m_ldf32(m, x2 + 0xcu) - h) - s0;
            m_stf32(m, x1 + 0u, vx);
            m_stf32(m, x1 + 4u, vy);
            break;
        }
        case 4u: {
            float w = m_ldf32(m, x0 + 0x10u) - m_ldf32(m, x0 + 8u);
            vx = (m_ldf32(m, x2 + 8u) - w) - s1;
            vy = s0;
            m_stf32(m, x1 + 0u, vx);
            break;
        }
        case 5u: {
            float h = m_ldf32(m, x0 + 0x14u) - m_ldf32(m, x0 + 0xcu);
            vx = s1;
            vy = (m_ldf32(m, x2 + 0xcu) - h) - s0;
            m_stf32(m, x1 + 4u, vy);
            break;
        }
        default: {
            vx = s1;
            vy = s0;
            break;
        }
    }

    vx = vx / m_ldf32(m, x2 + 8u);
    m_stf32(m, x1 + 0u, vx);
    vy = vy / m_ldf32(m, x2 + 0xcu);
    m_stf32(m, x1 + 4u, vy);
    vx = vx * (m_ldf32(m, x2 + 0x18u) - m_ldf32(m, x2 + 0x10u));
    m_stf32(m, x1 + 0u, vx);
    vy = vy * (m_ldf32(m, x2 + 0x1cu) - m_ldf32(m, x2 + 0x14u));
    m_stf32(m, x1 + 4u, vy);
    vx = vx + m_ldf32(m, x2 + 0x10u);
    m_stf32(m, x1 + 0u, vx);
    vy = vy + m_ldf32(m, x2 + 0x14u);
    m_stf32(m, x1 + 4u, vy);
}

void hle_game_029a9960(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x21 = (uint32_t)c->x[1];
    uint32_t x20 = (uint32_t)c->x[2];

    float px = 0.0f, py = 0.0f;
    helper_029a9a80_core(m, x19, x20, &px, &py);

    float w_raw = m_ldf32(m, x19 + 0x10u) - m_ldf32(m, x19 + 8u);
    float h_raw = m_ldf32(m, x19 + 0x14u) - m_ldf32(m, x19 + 0xcu);
    uint32_t rot_m1 = m_ld32(m, x19 + 0x18u) - 1u;

    float s0 = (rot_m1 < 2u) ? h_raw : w_raw;
    float s2 = (rot_m1 < 2u) ? w_raw : h_raw;

    s0 = s0 / m_ldf32(m, x20 + 8u);
    float s1 = s2 / m_ldf32(m, x20 + 0xcu);

    float fb_w = m_ldf32(m, x20 + 0x18u) - m_ldf32(m, x20 + 0x10u);
    float fb_h = m_ldf32(m, x20 + 0x1cu) - m_ldf32(m, x20 + 0x14u);
    s0 = s0 * fb_w;
    s1 = s1 * fb_h;

    int32_t  w1 = arm_fcvtzs_f32(px);
    float    ny = (fb_h - s1) - py;
    int32_t  w2 = arm_fcvtzs_f32(ny);

    uint32_t w20_w = arm_fcvtzu_f32((s0 + px) - (float)w1);
    uint32_t w22_h = arm_fcvtzu_f32((s1 + ny) - (float)w2);

    uint64_t cmdbuf = m_ld64(m, x21 + 0xc0u);

    // Call 1: nvnCommandBufferSetScissor (GOT 0x04317c60 -> direct C NVN bridge)
    c->x[0] = cmdbuf;
    c->x[1] = (uint64_t)(uint32_t)w1;
    c->x[2] = (uint64_t)(uint32_t)w2;
    c->x[3] = (uint64_t)w20_w;
    c->x[4] = (uint64_t)w22_h;
    T2_CALL_NVN(c, 0x04317c60u, nvnCommandBufferSetScissor, 0x029a9a28ull);

    // Call 2: nvnCommandBufferSetViewport (GOT 0x04318808 -> direct C NVN bridge)
    c->x[0] = cmdbuf;
    c->x[1] = (uint64_t)(uint32_t)w1;
    c->x[2] = (uint64_t)(uint32_t)w2;
    c->x[3] = (uint64_t)w20_w;
    c->x[4] = (uint64_t)w22_h;
    T2_CALL_NVN(c, 0x04318808u, nvnCommandBufferSetViewport, 0x029a9a54ull);

    // Call 3: nvnCommandBufferSetDepthRange (GOT 0x04317be8 -> direct C NVN bridge)
    c->x[0] = cmdbuf;
    v_set32(&c->v[0], m_ld32(m, x19 + 0x1cu));
    v_set32(&c->v[1], m_ld32(m, x19 + 0x20u));
    T2_CALL_NVN(c, 0x04317be8u, nvnCommandBufferSetDepthRange, 0x029a9a6cull);
}

// ============================================================================
// Cluster 7 (Wave J P2.4): agl::RenderTargetColor & agl::RenderTargetDepth
// 0x029ca240 (152L) & 0x029ca4a0 (153L) — direct C NVN bridge + out-of-line atomic OR
// ============================================================================

static inline void t2_rt_report_mode(Cpu *c, uint32_t drv, uint64_t cmdbuf, uint64_t addr21,
                                     uint64_t lr_clr, uint64_t lr_rep) {
    uint8_t mode = m_ld8(c->mem, drv + 0x5ccu);
    if (mode == 1u) {
        c->x[0] = cmdbuf;
        c->x[1] = addr21;
        c->x[2] = 4ull;
        c->x[3] = 0ull;
        T2_CALL_NVN(c, 0x04318880u, nvnCommandBufferClearBuffer, lr_clr);
    } else if (mode == 2u) {
        c->x[0] = cmdbuf;
        c->x[1] = 0ull;
        c->x[2] = addr21;
        T2_CALL_NVN(c, 0x043188b0u, nvnCommandBufferReportValue, lr_rep);
    } else if (mode == 3u) {
        c->x[0] = cmdbuf;
        c->x[1] = 0ull;
        c->x[2] = addr21;
        T2_CALL_NVN(c, 0x043188a0u, nvnCommandBufferReportCounter, lr_rep);
    } else if (mode == 4u) {
        c->x[0] = cmdbuf;
        c->x[1] = 0x10ull;
        c->x[2] = addr21;
        T2_CALL_NVN(c, 0x043188a0u, nvnCommandBufferReportCounter, lr_rep);
    }
}

ACNH_HOT void hle_game_029ca240(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t drv     = (uint32_t)c->x[0];
    uint32_t cmd_ctx = (uint32_t)c->x[1];
    uint32_t w22     = (uint32_t)c->x[2];
    uint32_t tex     = (uint32_t)c->x[3];

    int64_t  idx  = (int64_t)(int32_t)m_ld32(m, tex + 0x58u)
                  - (int64_t)(uint64_t)m_ld16(m, drv + 0x3dau);
    uint32_t cnt  = m_ld32(m, drv + 0x368u);
    uint64_t arr  = m_ld64(m, drv + 0x370u);
    uint32_t elem = (uint32_t)((cnt > (uint32_t)idx) ? (arr + ((uint64_t)idx << 5)) : arr);

    uint32_t old_fl = t2_atomic_or32(c, elem + 4u, 2u);
    uint32_t drv_fl = m_ld32(m, drv + 0x5c8u);
    if ((drv_fl & (1u << 6)) == 0u ||
        (m_ld32(m, elem + 4u) & 1u) == 0u ||
        ((old_fl & 2u) != 0u && (drv_fl & (1u << 20)) == 0u)) {
        c->x[0] = 0ull;
        return;
    }

    uint32_t p10    = m_ldp32(m, m_ldp32(m, elem + 0x10u));
    uint32_t id_c4  = (uint32_t)m_ld16(m, p10 + 0xc4u);
    uint64_t cmdbuf = m_ld64(m, cmd_ctx + 0xc0u);
    uint64_t addr21 = m_ld64(m, drv + 0x638u) + ((uint64_t)id_c4 << 5);

    if ((drv_fl & (1u << 20)) != 0u) {
        c->x[0] = cmdbuf;
        c->x[1] = 1ull;
        c->x[2] = addr21;
        T2_CALL_NVN(c, 0x043188c0u, nvnCommandBufferSetRenderEnableConditional, 0x029ca318ull);
        if ((m_ld8(m, drv + 0x5cau) & 0x80u) != 0u) {
            t2_rt_report_mode(c, drv, cmdbuf, addr21, 0x029ca368ull, 0x029ca3acull);
        }
    }

    c->x[0] = cmdbuf;
    c->x[1] = (uint64_t)w22;
    c->x[2] = 0x04a73a08ull;
    c->x[3] = 0xfull;
    T2_CALL_NVN(c, 0x043187e8u, nvnCommandBufferClearColor, 0x029ca3d0ull);

    uint32_t fl2 = m_ld32(m, drv + 0x5c8u);
    if ((fl2 & (1u << 20)) != 0u) {
        if ((fl2 & (1u << 21)) != 0u) {
            c->x[0] = cmdbuf;
            c->x[1] = 1ull;
            T2_CALL_NVN(c, 0x043188b8u, nvnCommandBufferSetRenderEnable, 0x029ca3f4ull);
            fl2 = m_ld32(m, drv + 0x5c8u);
        }
        if ((fl2 & (1u << 23)) == 0u) {
            t2_rt_report_mode(c, drv, cmdbuf, addr21, 0x029ca444ull, 0x029ca488ull);
        }
    }

    c->x[0] = 1ull;
}

ACNH_HOT void hle_game_029ca4a0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t drv     = (uint32_t)c->x[0];
    uint32_t cmd_ctx = (uint32_t)c->x[1];
    uint32_t tex     = (uint32_t)c->x[2];

    int64_t  idx  = (int64_t)(int32_t)m_ld32(m, tex + 0x58u)
                  - (int64_t)(uint64_t)m_ld16(m, drv + 0x3dau);
    uint32_t cnt  = m_ld32(m, drv + 0x368u);
    uint64_t arr  = m_ld64(m, drv + 0x370u);
    uint32_t elem = (uint32_t)((cnt > (uint32_t)idx) ? (arr + ((uint64_t)idx << 5)) : arr);

    uint32_t old_fl = t2_atomic_or32(c, elem + 4u, 2u);
    uint32_t drv_fl = m_ld32(m, drv + 0x5c8u);
    if ((drv_fl & (1u << 7)) == 0u ||
        (m_ld32(m, elem + 4u) & 1u) == 0u ||
        ((old_fl & 2u) != 0u && (drv_fl & (1u << 20)) == 0u)) {
        c->x[0] = 0ull;
        return;
    }

    uint32_t p10    = m_ldp32(m, m_ldp32(m, elem + 0x10u));
    uint32_t id_c4  = (uint32_t)m_ld16(m, p10 + 0xc4u);
    uint64_t cmdbuf = m_ld64(m, cmd_ctx + 0xc0u);
    uint64_t addr21 = m_ld64(m, drv + 0x638u) + ((uint64_t)id_c4 << 5);

    if ((drv_fl & (1u << 20)) != 0u) {
        c->x[0] = cmdbuf;
        c->x[1] = 1ull;
        c->x[2] = addr21;
        T2_CALL_NVN(c, 0x043188c0u, nvnCommandBufferSetRenderEnableConditional, 0x029ca554ull);
        if ((m_ld8(m, drv + 0x5cau) & 0x80u) != 0u) {
            t2_rt_report_mode(c, drv, cmdbuf, addr21, 0x029ca5a4ull, 0x029ca5e8ull);
        }
    }

    // Inlined 0x029d7a30(tex + 8): stencil present when format16 at +(8+0x98) in {0x5b, 0x5c}
    uint32_t fmt16   = (uint32_t)m_ld16(m, tex + 0xa0u);
    uint32_t st_mask = ((fmt16 - 0x5bu) < 2u) ? 0xffu : 0u;

    c->x[0] = cmdbuf;
    c->x[1] = 1ull;
    c->x[2] = 0ull;
    c->x[3] = (uint64_t)st_mask;
    v_set32(&c->v[0], 0x3f800000u);
    T2_CALL_NVN(c, 0x04317c68u, nvnCommandBufferClearDepthStencil, 0x029ca620ull);

    uint32_t fl2 = m_ld32(m, drv + 0x5c8u);
    if ((fl2 & (1u << 20)) != 0u) {
        if ((fl2 & (1u << 21)) != 0u) {
            c->x[0] = cmdbuf;
            c->x[1] = 1ull;
            T2_CALL_NVN(c, 0x043188b8u, nvnCommandBufferSetRenderEnable, 0x029ca644ull);
            fl2 = m_ld32(m, drv + 0x5c8u);
        }
        if ((fl2 & (1u << 23)) == 0u) {
            t2_rt_report_mode(c, drv, cmdbuf, addr21, 0x029ca694ull, 0x029ca6d8ull);
        }
    }

    c->x[0] = 1ull;
}

// ============================================================================
// Registration table
// ============================================================================

static const GameHotHleEntry g_game_hot_hle_t2_table[] = {
    // Cluster 1: 0x0102cfd0 (2 insns, pure leaf) kept out of HLE table so acnh_hot_0 inlines it in 1 cycle
    { 0x0266a2c0u, hle_game_0266a2c0, "game_0266a2c0" },
    // Cluster 2: Field bounds & bitset query
    { 0x017b0230u, hle_game_017b0230, "game_017b0230" },
    // Cluster 3: Matrix34 & Matrix44 inverse core
    { 0x01058f00u, hle_game_01058f00, "game_01058f00" },
    { 0x029a8a10u, hle_game_029a8a10, "game_029a8a10" },
    // Cluster 4: Shadow frustum & cascade ortho projection
    { 0x02aa5890u, hle_game_02aa5890, "game_02aa5890" },
    { 0x02aa3890u, hle_game_02aa3890, "game_02aa3890" },
    { 0x02aa8e10u, hle_game_02aa8e10, "game_02aa8e10" },
    { 0x02aa3570u, hle_game_02aa3570, "game_02aa3570" },
    // Cluster 5: View frustum culling plane & AABB builder
    { 0x02a3a3f0u, hle_game_02a3a3f0, "game_02a3a3f0" },
    // Cluster 6: Viewport orientation transform & apply
    { 0x029a9a80u, hle_game_029a9a80, "game_029a9a80" },
    { 0x029a9960u, hle_game_029a9960, "game_029a9960" },
    // Cluster 7 (Wave J P2.4): RenderTargetColor / RenderTargetDepth clear-on-bind
    { 0x029ca240u, hle_game_029ca240, "game_029ca240_agl_RenderTargetColor" },
    { 0x029ca4a0u, hle_game_029ca4a0, "game_029ca4a0_agl_RenderTargetDepth" },
};

const GameHotHleEntry *game_hot_hle_t2_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t2_table) / sizeof(g_game_hot_hle_t2_table[0]));
    }
    return g_game_hot_hle_t2_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t2_register(void) {
#define T2_CACHE_NVN(name) \
    s_t2_fn_##name   = nvn_lookup_proc(#name); \
    s_t2_va_##name   = (s_t2_fn_##name != NULL) ? (uint32_t)hle_register(#name, s_t2_fn_##name) : 0u; \
    s_t2_slot_##name = 0u;
    T2_NVN_PROCS(T2_CACHE_NVN)
#undef T2_CACHE_NVN

    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t2_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
