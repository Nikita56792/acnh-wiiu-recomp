// Native C HLE implementations of Tier-23 ACNH v1.0.0 Core 1 Havok/Phive hotspots:
//   1. 0x02f5ec70: PhiveCloth step wrapper (80 insns, 12.4-13.3% incl in DAY1_FREE_ROAM)
//      - Direct-calls hle_game_02f5edb0, hle_game_02f5f360, hle_game_02f5f500, and hle_game_02f5fa00
//      - Inlines 0x02990780 (FixedSafeString<1024> terminator)
//   2. 0x02f5edb0: PhiveCloth pre-step / transition state machine (361 insns)
//      - Inlines 0x030986c0 (state ptr) and 0x03098960 (timer advance + state expiry fast path)
//   3. 0x02f5f360: PhiveCloth coupled-cloth transform copy (102 insns, pure leaf, 0 calls)
//   4. 0x02f5f500: PhiveCloth simulation step (319 insns)
//      - Inlines 0x02f5a290, 0x02a01060, 0x02f67c60 (step-length clamp), 0x02f67c50, 0x03097320
//      - Fast cached sead TLS/core lookup; direct-calls hle_game_03097330 (hclWorld::step)
//        and hle_game_02f5edb0 (settle loop)
//   5. 0x02f41180: Phive/Anim event track trigger processor (579 insns)
//      - Fast-paths sead::SafeString vtable[+0x18] (0x010019c0 no-op / 0x02990780 terminator)
//      - Inlines 0x02990780, 0x010019c0, memcpy (0x0320e430), 0x02f384e0 (bitmask test)
//   6. 0x02f25930: Phive/Anim root-motion delta evaluator (815 insns)
//      - Inlines 0x02b7ba10, 0x02b7b990, 0x029537c0 (ResBoneAnim init), 0x02953880 (curve loop ->
//        direct-calls hle_game_0294fa50)
//      - Fast-paths SafeString vtable[+0x18]; native sinf/cosf Euler XYZ inverse rotation
//   7. 0x02f831a0: Havok hkQuaternion::set(hkRotation) (98 insns, inlines 0x02f82050 sqrtf)
//   8. 0x02f518b0: Phive skeleton bone quaternion apply loop (204 insns)
//      - Inlines all 5 callees (0x02f46990, 0x02f57ac0, 0x02f577f0, 0x02f46b30, 0x02f57fe0)
//      - ZERO guest calls, 0-ULP bit-exact IEEE-754 float math
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// FP contraction is disabled so separate ARM64 fmul+fadd/fsub stay 0-ULP bit-exact.
// ZERO lwarx/stwcx. and ZERO __thread emitted in this TU.
// All callee-saved guest registers (x[19]..x[29], x[30], d[8]..d[15], sp) are strictly preserved.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "rt.h"
extern uint32_t rt_current_core(const Cpu *c);
extern void hle_game_03097330(Cpu *c);
extern void hle_game_02f5fa00(Cpu *c);
extern void hle_game_0294fa50(Cpu *c);
// W28: Weak stubs overridden by strong exports in t12_sys.c & t17_cloth.c for Core-2 cloth fan-out.
__attribute__((weak)) uint32_t t12_amc_can_fanout_cloth(const Cpu *c) {
    (void)c;
    return 0u;
}
__attribute__((weak)) void hle_game_03097330_ex(Cpu *c, uint32_t alt_hcl_ctx) {
    (void)alt_hcl_ctx;
    hle_game_03097330(c);
}
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

#ifdef __WIIU__
extern float __ieee754_sqrtf(float);
static inline float t23_sqrtf(float x) { return __ieee754_sqrtf(x); }
#else
static inline float t23_sqrtf(float x) { return sqrtf(x); }
#endif

// ============================================================================
// Common endian-safe memory, FP bitcast, ARM64 FP, and dispatch helpers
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

ACNH_ALWAYS_INLINE uint32_t m_ldraw32(const uint8_t *m, uint32_t a) {
    return *(const acnh_u32u *)(m + a);
}
ACNH_ALWAYS_INLINE void m_straw32(uint8_t *m, uint32_t a, uint32_t v) {
    *(acnh_u32u *)(m + a) = v;
}

ACNH_ALWAYS_INLINE void copy_u32s(uint8_t *m, uint32_t dst, uint32_t src, uint32_t n) {
    for (uint32_t i = 0u; i < n; i++) {
        m_straw32(m, dst + (i << 2), m_ldraw32(m, src + (i << 2)));
    }
}

ACNH_ALWAYS_INLINE uint32_t t23_f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

ACNH_ALWAYS_INLINE float t23_u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

ACNH_ALWAYS_INLINE float t23_fneg(float f) {
    return t23_u32_to_f32(t23_f32_to_u32(f) ^ 0x80000000u);
}

// Exact ARM64 FNMUL: -(a * b), preserving signed-zero bit.
ACNH_ALWAYS_INLINE float t23_fnmul(float a, float b) {
    return t23_fneg(a * b);
}

// Exact ARM64 fmin(a, b) semantics (including signed zero and NaN propagation).
ACNH_ALWAYS_INLINE float t23_fmin(float a, float b) {
    if (a != a || b != b) return (a != a) ? a : b;
    if (a == 0.0f && b == 0.0f) {
        return (t23_f32_to_u32(a) & 0x80000000u) ? a : b;
    }
    return (a < b) ? a : b;
}

ACNH_ALWAYS_INLINE float t23_v_get_f32(const Cpu *c, uint32_t reg) {
    return le_ldf32(c->v[reg].b);
}

ACNH_ALWAYS_INLINE void t23_v_set_f32_zero_hi(Cpu *c, uint32_t reg, float val) {
    uint8_t *dst = c->v[reg].b;
    le_stf32(dst, val);
    *(acnh_u32u *)(dst + 4) = 0u;
    *(acnh_u64u *)(dst + 8) = 0ull;
}

ACNH_ALWAYS_INLINE void t23_v_set_f64_zero_hi(Cpu *c, uint32_t reg, double val) {
    uint8_t *dst = c->v[reg].b;
    uint64_t u;
    memcpy(&u, &val, sizeof u);
    le_st64(dst, u);
    *(acnh_u64u *)(dst + 8) = 0ull;
}

// Fast guest call preserving caller's LR (c->x[30]) while setting the exact AArch64 return address.
static __attribute__((noinline)) void t23_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

static __attribute__((noinline)) float t23_fsqrt_nan_slow(Cpu *c, float x, uint64_t ret_lr) {
    t23_v_set_f32_zero_hi(c, 0u, x);
    t23_call(c, 0x0320e570ull, ret_lr);
    return t23_v_get_f32(c, 0u);
}

ACNH_ALWAYS_INLINE float t23_arm_fsqrt_f32(Cpu *c, float x, uint64_t ret_lr) {
    float r = t23_sqrtf(x);
    if (__builtin_expect(r == r, 1)) return r;
    return t23_fsqrt_nan_slow(c, x, ret_lr);
}

ACNH_ALWAYS_INLINE float t23_sin_f32(Cpu *c, float v, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    t23_v_set_f32_zero_hi(c, 0u, v);
    t23_call(c, 0x0320e580ull, ret_lr);
    return t23_v_get_f32(c, 0u);
#else
    (void)c;
    (void)ret_lr;
    return sinf(v);
#endif
}

ACNH_ALWAYS_INLINE float t23_cos_f32(Cpu *c, float v, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    t23_v_set_f32_zero_hi(c, 0u, v);
    t23_call(c, 0x0320e590ull, ret_lr);
    return t23_v_get_f32(c, 0u);
#else
    (void)c;
    (void)ret_lr;
    return cosf(v);
#endif
}

// Exact ARM64 fmax(a, b) semantics (including signed zero and NaN propagation).
ACNH_ALWAYS_INLINE float t23_fmax(float a, float b) {
    if (a != a || b != b) return (a != a) ? a : b;
    if (a == 0.0f && b == 0.0f) {
        return (t23_f32_to_u32(a) & 0x80000000u) ? b : a;
    }
    return (a > b) ? a : b;
}

// Exact ARM64 fcvtzu w, s, #32: trunc(x * 2^32) clamped to [0, 0xffffffff].
ACNH_ALWAYS_INLINE uint32_t t23_arm_fcvtzu_frac32(float x) {
    if (!(x > 0.0f)) return 0u;
    if (x >= 1.0f)   return 0xffffffffu;
    return (uint32_t)((double)x * 4294967296.0);
}

// Exact powf(a, b): calls guest 0x0320ec70 in standalone Unicorn tests, native powf on Wii U.
ACNH_ALWAYS_INLINE float t23_pow_f32(Cpu *c, float a, float b, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    t23_v_set_f32_zero_hi(c, 0u, a);
    t23_v_set_f32_zero_hi(c, 1u, b);
    t23_call(c, 0x0320ec70ull, ret_lr);
    return t23_v_get_f32(c, 0u);
#else
    (void)c;
    (void)ret_lr;
    return powf(a, b);
#endif
}

// Forward declaration for Bomb #4 wind update wired inside 0x02f5f500
ACNH_HOT void hle_game_02f69bf0(Cpu *c);

// Fast cached sead core-number lookup (GOT 0x042d2198 -> GetTlsValue / GetCurrentCoreNumber).
static inline int32_t t23_get_sead_core_id(Cpu *c, uint64_t lr_tls, uint64_t lr_core) {
    const uint8_t *m = c->mem;
    uint32_t slot_ptr = m_ldp32(m, 0x042d2198u);
    uint32_t slot     = m_ld32(m, slot_ptr);
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = (uint64_t)slot;
    t23_call(c, 0x0320e5c0ull, lr_tls);
    if (c->x[0] != 0ull) {
        return (int32_t)((uint32_t)c->x[0] - 1u);
    }
    t23_call(c, 0x0320e5e0ull, lr_core);
    return (int32_t)(uint32_t)c->x[0];
#else
    (void)lr_tls;
    (void)lr_core;
    uint32_t tp      = m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u);
    uint64_t tls_val = m_ld64(m, tp + 0x80u + (slot << 3));
    if (tls_val != 0ull) {
        return (int32_t)((uint32_t)tls_val - 1u);
    }
    return (int32_t)rt_current_core(c);
#endif
}

// Fast-path sead::SafeString::assureTerminationImpl_ (vtable[+0x18]).
// Handles 0x010019c0 (SafeString no-op) and 0x02990780 (Buffered/FixedSafeString null-term) inline.
ACNH_ALWAYS_INLINE void t23_assure_termination(Cpu *c, uint32_t str_va, uint64_t ret_lr) {
    uint8_t *m  = c->mem;
    uint32_t vt = m_ldp32(m, str_va);
    uint64_t fn = m_ld64(m, vt + 0x18u);
    if (__builtin_expect(fn == 0x010019c0ull, 1)) {
        return;
    }
    if (__builtin_expect(fn == 0x02990780ull, 1)) {
        uint32_t buf = m_ldp32(m, str_va + 8u);
        int32_t  cap = (int32_t)m_ld32(m, str_va + 0x10u);
        m_st8(m, (uint32_t)((int64_t)buf + (int64_t)cap - 1), 0u);
        return;
    }
    c->x[0] = (uint64_t)str_va;
    t23_call(c, fn, ret_lr);
}

// Exact sead::SafeString::calcLength matching ARM64 3-byte unrolled loop (cap 0x80000).
// Returns 0 if terminator `nul` is not found within the exact ARM64 scan limit (0x80001 bytes).
static inline uint32_t t23_sead_strlen(const uint8_t *m, uint32_t str_va, uint8_t nul) {
    uint32_t idx = 0u;
    for (;;) {
        if (m_ld8(m, str_va + idx) == nul)      return idx;
        if (m_ld8(m, str_va + idx + 1u) == nul) return idx + 1u;
        if (m_ld8(m, str_va + idx + 2u) == nul) return idx + 2u;
        uint32_t next = idx + 3u;
        if (((idx + 2u) >> 19) != 0u) return 0u;
        idx = next;
    }
}

// Exact sead::SafeString::isEqual matching ARM64 3-byte unrolled loop (cap 0x80000).
static inline int t23_sead_streq(const uint8_t *m, uint32_t a_va, uint32_t b_va, uint8_t nul) {
    if (a_va == b_va) return 1;
    uint32_t idx = 0u;
    for (;;) {
        uint8_t ca = m_ld8(m, a_va + idx);
        uint8_t cb = m_ld8(m, b_va + idx);
        if (ca != cb) return 0;
        if (ca == nul) return 1;

        ca = m_ld8(m, a_va + idx + 1u);
        cb = m_ld8(m, b_va + idx + 1u);
        if (ca != cb) return 0;
        if (ca == nul) return 1;

        ca = m_ld8(m, a_va + idx + 2u);
        cb = m_ld8(m, b_va + idx + 2u);
        if (ca != cb) return 0;
        if (ca == nul) return 1;

        idx += 3u;
        if (idx > 0x80000u) return 0;
    }
}

// Forward declarations for intra-TU direct calls
void hle_game_02f5edb0(Cpu *c);
void hle_game_02f5f360(Cpu *c);
void hle_game_02f5f500(Cpu *c);

// ============================================================================
// 1. 0x02f5ec70: PhiveCloth Step Wrapper (80 insns)
// ============================================================================

ACNH_HOT void hle_game_02f5ec70(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t self    = (uint32_t)c->x[0];
    uint32_t parent  = (uint32_t)c->x[2];
    V128     saved_v0 = c->v[0];
    uint64_t saved_sp = c->sp;

    // Reserve exact ARM64 stack frame (0x30 + 0x420 = 0x450) so all sub-calls see matching VAs.
    c->sp = saved_sp - 0x450ull;
    uint32_t sp32 = (uint32_t)c->sp;

    // 1. Pre-step: 0x02f5edb0(self, 0, parent, dt)
    c->x[0] = (uint64_t)self;
    c->x[1] = 0ull;
    c->x[2] = (uint64_t)parent;
    c->v[0] = saved_v0;
    hle_game_02f5edb0(c);

    // 2. Coupled-cloth copy when parent != NULL: 0x02f5f360(self, parent)
    if (parent != 0u) {
        c->x[0] = (uint64_t)self;
        c->x[1] = (uint64_t)parent;
        hle_game_02f5f360(c);
    }

    // 3. Simulation step: 0x02f5f500(self, 0, parent, dt)
    c->x[0] = (uint64_t)self;
    c->x[1] = 0ull;
    c->x[2] = (uint64_t)parent;
    c->v[0] = saved_v0;
    hle_game_02f5f500(c);

    // 4. Construct sead::FixedSafeString<1024> at sp + 8 (inline 0x02990780)
    uint32_t str_va = sp32 + 8u;
    uint32_t buf_va = str_va + 0x14u;
    uint64_t vt_buf = m_ld64(m, 0x042d0670u) + 0x10ull;
    m_st64(m, str_va + 0x00u, vt_buf);
    m_st64(m, str_va + 0x08u, (uint64_t)buf_va);
    m_st32(m, str_va + 0x10u, 0x400u);
    m_st8(m, buf_va + 0x3ffu, 0u);

    uint8_t  nul    = m_ld8(m, m_ldp32(m, 0x042d0660u));
    uint64_t vt_fix = m_ld64(m, 0x042d1740u) + 0x10ull;
    m_st8(m, buf_va, nul);
    m_st64(m, str_va + 0x00u, vt_fix);

    // 5. Final bone/cloth output update: 0x02f5fa00(self, str_va, 0, parent, dt)
    c->x[0] = (uint64_t)self;
    c->x[1] = (uint64_t)str_va;
    c->x[2] = 0ull;
    c->x[3] = (uint64_t)parent;
    c->v[0] = saved_v0;
#ifdef GAME_HOT_HLE_STANDALONE
    t23_call(c, 0x02f5fa00ull, 0x02f5ed98ull);
#else
    hle_game_02f5fa00(c);
#endif

    c->sp = saved_sp;
}

// ============================================================================
// 2. 0x02f5f360: PhiveCloth Coupled-Cloth Transform Copy (102 insns, pure leaf)
// ============================================================================

ACNH_HOT void hle_game_02f5f360(Cpu *c) {
    uint8_t *m     = c->mem;
    uint32_t self  = (uint32_t)c->x[0];
    uint32_t other = (uint32_t)c->x[1];

    int32_t count = (int32_t)m_ld32(m, self + 0x58u);
    if (count < 1) return;

    uint32_t n = (uint32_t)count;
    for (uint32_t i = 0u, off = 0u; i < n; i++, off += 0x28u) {
        uint32_t cur_cnt = m_ld32(m, self + 0x58u);
        uint32_t cur_arr = m_ldp32(m, self + 0x60u);
        uint32_t ent     = (i < cur_cnt) ? (cur_arr + off) : cur_arr;

        uint32_t o_arr18 = m_ldp32(m, other + 0x18u);
        uint32_t o_cnt10 = m_ld32(m, other + 0x10u);
        int32_t  o_idx0  = (int32_t)m_ld32(m, ent + 0x0cu);
        int32_t  o_idx1  = (int32_t)m_ld32(m, ent + 0x10u);
        uint32_t o_inst  = (o_cnt10 > (uint32_t)o_idx0) ? (o_arr18 + (uint32_t)(o_idx0 * 0x48)) : o_arr18;
        uint32_t o_arr10 = m_ldp32(m, o_inst + 0x10u);
        uint32_t o_cnt8  = m_ld32(m, o_inst + 0x08u);
        uint32_t o_obj0  = m_ldp32(m, o_inst + 0x00u);
        uint32_t o_sub   = (o_cnt8 > (uint32_t)o_idx1) ? (o_arr10 + ((uint32_t)o_idx1 << 5)) : o_arr10;

        uint32_t s_arr18 = m_ldp32(m, self + 0x18u);
        uint32_t s_cnt10 = m_ld32(m, self + 0x10u);
        int32_t  s_idx0  = (int32_t)m_ld32(m, ent + 0x00u);
        int32_t  s_idx1  = (int32_t)m_ld32(m, ent + 0x04u);
        uint32_t s_inst  = (s_cnt10 > (uint32_t)s_idx0) ? (s_arr18 + (uint32_t)(s_idx0 * 0x48)) : s_arr18;
        uint32_t s_arr10 = m_ldp32(m, s_inst + 0x10u);
        uint32_t s_cnt8  = m_ld32(m, s_inst + 0x08u);
        uint32_t s_sub   = (s_cnt8 > (uint32_t)s_idx1) ? (s_arr10 + ((uint32_t)s_idx1 << 5)) : s_arr10;

        if (o_obj0 == 0u) continue;
        uint32_t s_obj0 = m_ldp32(m, s_inst + 0x00u);
        if (s_obj0 == 0u) continue;

        uint32_t o_map = m_ldp32(m, o_sub + 0x10u);
        int32_t  o_ts_i = (int32_t)m_ld32(m, o_map + 0x00u);
        if (o_ts_i < 0 || (int32_t)m_ld32(m, o_obj0 + 0x38u) <= o_ts_i) continue;

        uint32_t s_map = m_ldp32(m, s_sub + 0x10u);
        int32_t  s_ts_i = (int32_t)m_ld32(m, s_map + 0x00u);
        if (s_ts_i < 0 || (int32_t)m_ld32(m, s_obj0 + 0x38u) <= s_ts_i) continue;

        uint32_t o_ts = m_ldp32(m, m_ldp32(m, o_obj0 + 0x30u) + ((uint32_t)o_ts_i << 3));
        if (o_ts == 0u) continue;
        uint32_t s_ts = m_ldp32(m, m_ldp32(m, s_obj0 + 0x30u) + ((uint32_t)s_ts_i << 3));
        if (s_ts == 0u) continue;

        int32_t o_b = (int32_t)m_ld32(m, ent + 0x14u);
        if (o_b < 0 || (int32_t)m_ld32(m, o_map + 0x20u) <= o_b ||
            (int32_t)m_ld32(m, o_map + 0x10u) <= o_b) continue;

        int32_t s_b = (int32_t)m_ld32(m, ent + 0x08u);
        if (s_b < 0 || (int32_t)m_ld32(m, s_map + 0x20u) <= s_b ||
            (int32_t)m_ld32(m, s_map + 0x10u) <= s_b) continue;

        int32_t s_tidx = (int32_t)m_ld32(m, m_ldp32(m, s_map + 0x08u) + ((uint32_t)s_b << 2));
        if (s_tidx < 0 || (int32_t)m_ld32(m, s_ts + 0x20u) <= s_tidx) continue;

        int32_t o_tidx = (int32_t)m_ld32(m, m_ldp32(m, o_map + 0x08u) + ((uint32_t)o_b << 2));
        if (o_tidx < 0 || (int32_t)m_ld32(m, o_ts + 0x20u) <= o_tidx) continue;

        uint32_t src_va = m_ldp32(m, o_ts + 0x18u) + ((uint32_t)o_tidx << 6);
        uint32_t dst_va = m_ldp32(m, s_ts + 0x18u) + ((uint32_t)s_tidx << 6);
        memcpy(m + dst_va, m + src_va, 64u);
    }
}

// ============================================================================
// 3. 0x02f5edb0: PhiveCloth Pre-Step / Transition State Machine (361 insns)
// ============================================================================

// Inlined 0x03098960 (39 insns): advance transition timer; notify 0x03098600 only on expiry.
static inline void t23_inline_03098960(Cpu *c, uint32_t state_obj, float dt) {
    uint8_t *m  = c->mem;
    uint32_t st = m_ld32(m, state_obj + 0x40u);
    if (__builtin_expect(st != 2u && st != 3u, 1)) return;

    float t = m_ldf32(m, state_obj + 0x28u) + dt;
    uint32_t owner = m_ldp32(m, state_obj + 0x30u);
    m_stf32(m, state_obj + 0x28u, t);

    uint32_t new_st;
    uint64_t pair;
    if (st == 2u) {
        float lim = m_ldf32(m, owner + 0x3cu);
        if (!(t > lim)) return;
        pair   = 0x0000000100000002ull; // old=2, new=1
        new_st = 1u;
    } else {
        float lim = m_ldf32(m, owner + 0x44u);
        if (!(t > lim)) return;
        pair   = 0x0000000000000003ull; // old=3, new=0
        new_st = 0u;
    }

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;
    uint32_t sp32 = (uint32_t)c->sp;
    m_st64(m, sp32 + 0x00u, (uint64_t)owner);
    m_st64(m, sp32 + 0x08u, pair);
    m_st32(m, state_obj + 0x40u, new_st);

    uint32_t world = m_ldp32(m, state_obj + 0x38u);
    uint32_t mgr   = m_ldp32(m, world + 0x270u);
    c->x[0] = (uint64_t)(mgr + 0x128u);
    c->x[1] = (uint64_t)world;
    c->x[2] = (uint64_t)sp32;
    t23_call(c, 0x03098600ull, 0x030989f0ull);
    c->sp = saved_sp;
}

static inline uint32_t t23_cloth_inst_va(const uint8_t *m, uint32_t self, uint32_t idx) {
    uint32_t cnt = m_ld32(m, self + 0x10u);
    uint32_t arr = m_ldp32(m, self + 0x18u);
    return (idx < cnt) ? (arr + idx * 0x48u) : arr;
}

static inline uint32_t t23_cloth_sub_va(const uint8_t *m, uint32_t inst, uint32_t j) {
    uint32_t cnt = m_ld32(m, inst + 0x08u);
    uint32_t arr = m_ldp32(m, inst + 0x10u);
    return (j < cnt) ? (arr + (j << 5)) : arr;
}

ACNH_HOT void hle_game_02f5edb0(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t self    = (uint32_t)c->x[0];
    uint32_t w1_flag = (uint32_t)c->x[1];
    uint32_t parent  = (uint32_t)c->x[2];
    float    dt      = t23_v_get_f32(c, 0u);

    uint32_t flags48 = m_ld32(m, self + 0x48u);
    if (((flags48 & 0x4000u) == 0u) && ((w1_flag & 1u) != 0u)) {
        return;
    }

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x110ull;
    uint32_t sp32 = (uint32_t)c->sp;

    int32_t count10 = (int32_t)m_ld32(m, self + 0x10u);
    m_st64(m, self + 0x40u, 0x3f80000000000000ull); // [self+0x40]=0.0f, [self+0x44]=1.0f

    // Copy 48-byte identity 3x4 matrix from GOT 0x042d17b0 to sp + 0x58
    uint32_t id_src = m_ldp32(m, 0x042d17b0u);
    uint32_t mat_va = sp32 + 0x58u;
    memcpy(m + mat_va, m + id_src, 48u);

    if ((flags48 & 0x20000u) != 0u) {
        c->x[0] = (uint64_t)self;
        c->x[1] = (uint64_t)mat_va;
        c->x[2] = (uint64_t)parent;
        t23_call(c, 0x02f5fc50ull, 0x02f5ee38ull);
        flags48 = m_ld32(m, self + 0x48u);
        if ((c->x[0] & 1ull) != 0ull) {
            flags48 |= 0x40000u;
        } else {
            flags48 &= ~0x40000u;
        }
    } else {
        flags48 &= ~0x40000u;
    }
    m_st32(m, self + 0x48u, flags48);

    if (count10 < 1) {
        c->sp = saved_sp;
        return;
    }

    uint32_t n = (uint32_t)count10;
    for (uint32_t i = 0u; i < n; i++) {
        uint32_t inst = t23_cloth_inst_va(m, self, i);
        if ((m_ld8(m, inst + 0x18u) & 3u) == 0u) continue;

        int32_t sub_cnt = (int32_t)m_ld32(m, inst + 0x08u);
        if (sub_cnt >= 1) {
            uint32_t sn = (uint32_t)sub_cnt;
            for (uint32_t j = 0u; j < sn; j++) {
                uint32_t ic = t23_cloth_inst_va(m, self, i);
                uint32_t sb = t23_cloth_sub_va(m, ic, j);
                uint32_t state_obj = m_ldp32(m, sb + 0x08u);
                if (state_obj == 0u) continue;

                uint32_t st = m_ld32(m, state_obj + 0x40u); // inlined 0x030986c0

                int force_case1 = 0;
                if ((w1_flag & 1u) != 0u && (m_ld8(m, self + 0x49u) & 0x40u) != 0u) {
                    uint32_t ic2 = t23_cloth_inst_va(m, self, i);
                    uint32_t f18 = m_ld32(m, ic2 + 0x18u);
                    if (st != 1u && (f18 & 8u) != 0u) {
                        m_st32(m, ic2 + 0x18u, f18 & ~1u);
                        uint32_t ic3 = t23_cloth_inst_va(m, self, i);
                        uint32_t sb3 = t23_cloth_sub_va(m, ic3, j);
                        c->x[0] = (uint64_t)m_ldp32(m, sb3 + 0x08u);
                        t23_call(c, 0x03098840ull, 0x02f5f0ecull);
                        uint32_t ic4 = t23_cloth_inst_va(m, self, i);
                        m_st32(m, ic4 + 0x1cu, 0u);
                        force_case1 = 1;
                    }
                }

                if (force_case1 || st == 1u) {
                    uint32_t ic2 = t23_cloth_inst_va(m, self, i);
                    m_st32(m, ic2 + 0x1cu, 0u);
                    uint32_t ic3 = t23_cloth_inst_va(m, self, i);
                    uint32_t f18 = m_ld32(m, ic3 + 0x18u);
                    if ((f18 & 1u) == 0u) {
                        m_st32(m, ic3 + 0x18u, f18 & ~2u);
                        uint32_t ic4 = t23_cloth_inst_va(m, self, i);
                        m_st32(m, ic4 + 0x18u, m_ld32(m, ic4 + 0x18u) | 4u);
                    } else {
                        uint32_t sb3 = t23_cloth_sub_va(m, ic3, j);
                        c->x[0] = (uint64_t)m_ldp32(m, sb3 + 0x08u);
                        t23_call(c, 0x030986d0ull, 0x02f5f174ull);
                        uint32_t ic4 = t23_cloth_inst_va(m, self, i);
                        m_st32(m, ic4 + 0x18u, m_ld32(m, ic4 + 0x18u) | 2u);
                        uint32_t ic5 = t23_cloth_inst_va(m, self, i);
                        m_st32(m, ic5 + 0x18u, m_ld32(m, ic5 + 0x18u) | 4u);
                    }
                } else if (st == 0u) {
                    uint32_t ic2 = t23_cloth_inst_va(m, self, i);
                    m_st32(m, ic2 + 0x1cu, 0x3f800000u);
                    uint32_t ic3 = t23_cloth_inst_va(m, self, i);
                    uint32_t f18 = m_ld32(m, ic3 + 0x18u);
                    if ((f18 & 1u) != 0u) {
                        m_st32(m, ic3 + 0x18u, f18 | 2u);
                        uint32_t ic4 = t23_cloth_inst_va(m, self, i);
                        m_st32(m, ic4 + 0x18u, m_ld32(m, ic4 + 0x18u) & ~4u);
                    } else {
                        uint32_t sb3 = t23_cloth_sub_va(m, ic3, j);
                        c->x[0] = (uint64_t)m_ldp32(m, sb3 + 0x08u);
                        t23_call(c, 0x03098720ull, 0x02f5eff0ull);
                        uint32_t ic4 = t23_cloth_inst_va(m, self, i);
                        m_st32(m, ic4 + 0x18u, m_ld32(m, ic4 + 0x18u) | 2u);
                        uint32_t ic5 = t23_cloth_inst_va(m, self, i);
                        m_st32(m, ic5 + 0x18u, m_ld32(m, ic5 + 0x18u) | 4u);
                    }
                } else if (st == 2u || st == 3u) {
                    uint32_t ic2 = t23_cloth_inst_va(m, self, i);
                    uint32_t sb2 = t23_cloth_sub_va(m, ic2, j);
                    uint32_t so2 = m_ldp32(m, sb2 + 0x08u);
                    float raw = m_ldf32(m, so2 + 0x28u);
                    float s0  = (st == 2u) ? (1.0f - raw) : raw;
                    float s1  = t23_fmin(s0, 1.0f);
                    float res = (s0 < 0.0f) ? 0.0f : s1;
                    m_stf32(m, ic2 + 0x1cu, res);
                    uint32_t ic3 = t23_cloth_inst_va(m, self, i);
                    m_st32(m, ic3 + 0x18u, m_ld32(m, ic3 + 0x18u) | 2u);
                    uint32_t ic4 = t23_cloth_inst_va(m, self, i);
                    m_st32(m, ic4 + 0x18u, m_ld32(m, ic4 + 0x18u) | 4u);
                }

                // 0x03098960(sub->state_obj, dt)
                uint32_t ic_end = t23_cloth_inst_va(m, self, i);
                uint32_t sb_end = t23_cloth_sub_va(m, ic_end, j);
                t23_inline_03098960(c, m_ldp32(m, sb_end + 0x08u), dt);
            }
        }

        // Update [self+0x40] (max) and [self+0x44] (min)
        uint32_t ic_post = t23_cloth_inst_va(m, self, i);
        float cur_max = m_ldf32(m, self + 0x40u);
        float cur_min = m_ldf32(m, self + 0x44u);
        float blend_v = m_ldf32(m, ic_post + 0x1cu);
        m_stf32(m, self + 0x40u, (cur_max > blend_v) ? cur_max : blend_v);
        float blend_v2 = m_ldf32(m, ic_post + 0x1cu);
        m_stf32(m, self + 0x44u, (cur_min < blend_v2) ? cur_min : blend_v2);

        // 0x02f5fe70(self, i, sp+0x58, parent)
        c->x[0] = (uint64_t)self;
        c->x[1] = (uint64_t)i;
        c->x[2] = (uint64_t)mat_va;
        c->x[3] = (uint64_t)parent;
        t23_call(c, 0x02f5fe70ull, 0x02f5f24cull);

        uint32_t step_cnt = m_ld32(m, inst + 0x20u);
        if (step_cnt == 0u) {
            c->x[0] = (uint64_t)m_ldp32(m, inst + 0x00u);
            t23_call(c, 0x03092cd0ull, 0x02f5f2a4ull);

            uint32_t p50 = m_ldp32(m, self + 0x50u);
            uint32_t p28 = (p50 != 0u) ? m_ldp32(m, p50 + 0x28u) : 0u;
            if (p28 != 0u) {
                uint32_t obj = m_ldp32(m, m_ldp32(m, m_ldp32(m, p28 + 0x38u)));
                uint64_t fn  = m_ld64(m, m_ldp32(m, obj) + 0x70u);
                c->x[0] = (uint64_t)obj;
                c->x[1] = (uint64_t)(self + 0x68u);
                c->x[2] = 0ull;
                t23_call(c, fn, 0x02f5f2d4ull);
            } else {
                memcpy(m + self + 0x68u, m + 0x039d5680u, 16u);
                memcpy(m + self + 0x78u, m + 0x039d59a0u, 16u);
                memcpy(m + self + 0x88u, m + 0x039d50f0u, 16u);
            }
            m_st64(m, self + 0x98u, 0ull);
            m_st32(m, self + 0xa0u, 0u);

            uint32_t cloth0 = m_ldp32(m, inst + 0x00u);
            if (m_ld32(m, m_ldp32(m, cloth0 + 0x18u) + 0x68u) == 3u) {
                c->x[0] = (uint64_t)cloth0;
                c->x[1] = 2ull;
                t23_call(c, 0x0305c9a0ull, 0x02f5f314ull);
            }
        } else if (step_cnt == 1u) {
            uint32_t cloth0 = m_ldp32(m, inst + 0x00u);
            if (m_ld32(m, m_ldp32(m, cloth0 + 0x18u) + 0x68u) == 3u) {
                c->x[0] = (uint64_t)cloth0;
                c->x[1] = 1ull;
                t23_call(c, 0x0305c9a0ull, 0x02f5f314ull);
            }
        } else if (step_cnt == 2u) {
            uint32_t cloth0 = m_ldp32(m, inst + 0x00u);
            if (m_ld32(m, m_ldp32(m, cloth0 + 0x18u) + 0x68u) == 3u) {
                c->x[0] = (uint64_t)cloth0;
                c->x[1] = 0ull;
                t23_call(c, 0x0305c9a0ull, 0x02f5f314ull);
            }
        }

        m_st32(m, inst + 0x20u, m_ld32(m, inst + 0x20u) + 1u);
    }

    c->sp = saved_sp;
}

// ============================================================================
// 4. 0x02f5f500: PhiveCloth Simulation Step (319 insns)
// ============================================================================

ACNH_HOT void hle_game_02f5f500(Cpu *c) {
    uint8_t *m           = c->mem;
    uint32_t self        = (uint32_t)c->x[0];
    uint32_t settle_flag = (uint32_t)c->x[1];
    uint32_t parent      = (uint32_t)c->x[2];
    V128     saved_v0    = c->v[0];
    float    dt          = t23_v_get_f32(c, 0u);

    if ((settle_flag & 1u) != 0u && (m_ld8(m, self + 0x49u) & 0x40u) == 0u) {
        return;
    }

    // Inlined 0x02f5a290(mgr)
    uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d3ca0u));
    uint32_t p8  = m_ldp32(m, mgr + 8u);
    uint32_t ctx = (p8 != 0u) ? m_ldp32(m, p8 + 8u) : 0u;

    if (m_ld32(m, self + 0x20u) > 0x5000u) {
        return;
    }

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x130ull;
    uint32_t sp32 = (uint32_t)c->sp;

    int32_t core = t23_get_sead_core_id(c, 0x02f5f57cull, 0x02f5f58cull);
    uint32_t slot_base = ctx + 0x38u;
    uint32_t slot_va   = ((uint32_t)core < 3u)
                       ? (slot_base + (uint32_t)((int64_t)core << 3))
                       : slot_base;
    uint32_t hcl_ctx = m_ldp32(m, slot_va);
    if (hcl_ctx == 0u) {
        c->sp = saved_sp;
        return;
    }

    float old_x = m_ldf32(m, self + 0x74u);
    float old_y = m_ldf32(m, self + 0x84u);
    float old_z = m_ldf32(m, self + 0x94u);

    float new_x, new_y, new_z;
    uint32_t p50 = m_ldp32(m, self + 0x50u);
    uint32_t p28 = (p50 != 0u) ? m_ldp32(m, p50 + 0x28u) : 0u;
    if (p28 != 0u) {
        uint32_t obj = m_ldp32(m, m_ldp32(m, m_ldp32(m, p28 + 0x38u)));
        uint64_t fn  = m_ld64(m, m_ldp32(m, obj) + 0x70u);
        c->x[0] = (uint64_t)obj;
        c->x[1] = (uint64_t)(self + 0x68u);
        c->x[2] = 0ull;
        t23_call(c, fn, 0x02f5f5e8ull);
        new_x = m_ldf32(m, self + 0x74u);
        new_y = m_ldf32(m, self + 0x84u);
        new_z = m_ldf32(m, self + 0x94u);
    } else {
        memcpy(m + self + 0x68u, m + 0x039d5680u, 16u);
        memcpy(m + self + 0x78u, m + 0x039d59a0u, 16u);
        memcpy(m + self + 0x88u, m + 0x039d50f0u, 16u);
        new_x = 0.0f;
        new_y = 0.0f;
        new_z = 0.0f;
    }

    float inv_dt = 1.0f / dt;
    float vx = inv_dt * (new_x - old_x);
    float vy = inv_dt * (new_y - old_y);
    float vz = inv_dt * (new_z - old_z);
    m_stf32(m, self + 0x98u, vx);
    m_stf32(m, self + 0x9cu, vy);
    m_stf32(m, self + 0xa0u, vz);

    // Wind / external force update (when [self + 0xc0] != NULL)
    if (m_ldp32(m, self + 0xc0u) != 0u) {
        float tgt_x, tgt_y, tgt_z;
        if ((m_ld8(m, self + 0x4au) & 0x10u) != 0u) {
            tgt_x = 0.0f;
            tgt_y = 0.0f;
            tgt_z = 0.0f;
            m_st64(m, sp32 + 0x78u, 0ull);
            m_st32(m, sp32 + 0x80u, 0u);
        } else {
            // Inlined 0x02a01060: returns float at 0x041a9980
            float inv_s = 1.0f / m_ldf32(m, 0x041a9980u);
            if (parent != 0u) {
                float px = m_ldf32(m, parent + 0x98u);
                float py = m_ldf32(m, parent + 0x9cu);
                float pz = m_ldf32(m, parent + 0xa0u);
                tgt_x = t23_fnmul(px, inv_s);
                tgt_y = t23_fnmul(py, inv_s);
                tgt_z = t23_fnmul(pz, inv_s);
            } else {
                tgt_x = t23_fnmul(vx, inv_s);
                tgt_y = t23_fnmul(vy, inv_s);
                tgt_z = t23_fnmul(vz, inv_s);
            }
            m_stf32(m, sp32 + 0x78u, tgt_x);
            m_stf32(m, sp32 + 0x7cu, tgt_y);
            m_stf32(m, sp32 + 0x80u, tgt_z);
        }

        // Inlined 0x02f67c60: clamp velocity step |tgt - prev| <= (dt * 60.0f) * 0.1f
        {
            float max_step = (dt * m_ldf32(m, 0x039d6108u)) * m_ldf32(m, 0x039d5e88u);
            float bx = m_ldf32(m, self + 0xb0u);
            float by = m_ldf32(m, self + 0xb4u);
            float bz = m_ldf32(m, self + 0xb8u);
            float dx = tgt_x - bx;
            float dy = tgt_y - by;
            float dz = tgt_z - bz;
            float d2 = ((dx * dx) + (dy * dy)) + (dz * dz);
            float dist = t23_arm_fsqrt_f32(c, d2, 0x02f67d14ull);
            float rx, ry, rz;
            if (dist > max_step) {
                float inv = 1.0f / dist;
                rx = bx + (max_step * (dx * inv));
                ry = by + (max_step * (dy * inv));
                rz = bz + (max_step * (dz * inv));
            } else {
                rx = tgt_x;
                ry = tgt_y;
                rz = tgt_z;
            }
            m_stf32(m, self + 0xb0u, rx);
            m_stf32(m, self + 0xb4u, ry);
            m_stf32(m, self + 0xb8u, rz);
        }

        // Inlined 0x02f67c50: copy [self+0xa4..+0xac] to [sp+0x68..+0x70]
        copy_u32s(m, sp32 + 0x68u, self + 0xa4u, 3u);

        int32_t wloop_cnt = (int32_t)m_ld32(m, self + 0x10u);
        if (wloop_cnt >= 1) {
            uint32_t owner_for_wind = (parent == 0u) ? self : parent;
            uint32_t wn = (uint32_t)wloop_cnt;
            for (uint32_t i = 0u; i < wn; i++) {
                uint32_t cur_cnt = m_ld32(m, self + 0x10u);
                uint32_t cur_arr = m_ldp32(m, self + 0x18u);
                uint32_t inst    = (i < cur_cnt) ? (cur_arr + i * 0x48u) : cur_arr;
                if (m_ldp32(m, inst + 0x28u) == 0u) continue;
                int32_t widx = (int32_t)m_ld32(m, inst + 0x30u);
                if (widx < 0) continue;
                uint32_t f18 = m_ld32(m, inst + 0x18u);
                if ((f18 & 0x02000000u) != 0u) continue;

                uint32_t wind_mgr = m_ldp32(m, self + 0xc0u);
                int32_t  wcnt     = (int32_t)m_ld32(m, wind_mgr + 0x20u);
                uint32_t wind_ent = 0u;
                if (wcnt > widx) {
                    uint32_t warr = m_ldp32(m, wind_mgr + 0x28u);
                    wind_ent = ((uint32_t)wcnt > (uint32_t)widx)
                             ? (warr + (uint32_t)widx * 0x228u)
                             : warr;
                }

                uint32_t wflags = m_ld32(m, wind_mgr + 0x2214u);
                if (__builtin_expect(((wflags & 0x01000000u) != 0u) ||
                                     (((m_ld32(m, self + 0x48u) | f18) & 0x01000000u) != 0u), 0)) {
                    m_stf32(m, sp32 + 0x58u, new_x);
                    m_stf32(m, sp32 + 0x5cu, new_y);
                    m_stf32(m, sp32 + 0x60u, new_z);
                    uint32_t dp50 = m_ldp32(m, self + 0x50u);
                    uint32_t dp28 = (dp50 != 0u) ? m_ldp32(m, dp50 + 0x28u) : 0u;
                    if (dp28 != 0u) {
                        uint32_t dobj = m_ldp32(m, m_ldp32(m, m_ldp32(m, dp28 + 0x38u)));
                        c->x[0] = (uint64_t)dobj;
                        c->x[1] = (uint64_t)(sp32 + 0x58u);
                        c->x[2] = 0ull;
                        t23_call(c, 0x02b2c1e0ull, 0x02f5f7b8ull);
                    }
                    float ax = m_ldf32(m, sp32 + 0x68u);
                    float ay = m_ldf32(m, sp32 + 0x6cu);
                    float az = m_ldf32(m, sp32 + 0x70u);
                    float alen = t23_arm_fsqrt_f32(c, ((ax * ax) + (ay * ay)) + (az * az), 0x02f5f7e8ull);
                    float bx = m_ldf32(m, self + 0xb0u);
                    float by = m_ldf32(m, self + 0xb4u);
                    float bz = m_ldf32(m, self + 0xb8u);
                    float blen = t23_arm_fsqrt_f32(c, ((bx * bx) + (by * by)) + (bz * bz), 0x02f5f81cull);
                    c->x[0] = (uint64_t)sp32;
                    c->x[1] = 0x039c476eull;
                    t23_v_set_f64_zero_hi(c, 0u, (double)alen);
                    t23_v_set_f64_zero_hi(c, 1u, (double)blen);
                    t23_call(c, 0x0103f520ull, 0x02f5f834ull);

                    wind_mgr = m_ldp32(m, self + 0xc0u);
                    cur_cnt  = m_ld32(m, self + 0x10u);
                    cur_arr  = m_ldp32(m, self + 0x18u);
                    wflags   = m_ld32(m, wind_mgr + 0x2214u);
                }

                uint32_t inst2 = (cur_cnt > i) ? (cur_arr + i * 0x48u) : cur_arr;
                uint32_t w5;
                if ((wflags & 0x00200000u) != 0u || (m_ld8(m, inst2 + 0x1au) & 0x20u) != 0u) {
                    w5 = 1u;
                } else {
                    w5 = ((uint32_t)m_ld8(m, self + 0x4au) >> 5) & 1u;
                }

                c->x[0] = (uint64_t)m_ldp32(m, inst2 + 0x28u);
                c->x[1] = (uint64_t)wind_ent;
                c->x[2] = (uint64_t)(sp32 + 0x68u);
                c->x[3] = (uint64_t)(self + 0xb0u);
                c->x[4] = (uint64_t)owner_for_wind;
                c->x[5] = (uint64_t)w5;
                c->v[0] = saved_v0;
#ifndef GAME_HOT_HLE_STANDALONE
                hle_game_02f69bf0(c);
#else
                t23_call(c, 0x02f69bf0ull, 0x02f5f888ull);
#endif
            }
        }
    }

    // Normal per-instance hclWorld::step vs 30-step settle loop
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t alt_hcl_ctx = 0u;
    if (ctx != 0u) {
        for (uint32_t k = 0u; k < 3u; k++) {
            uint32_t cand = m_ldp32(m, ctx + 0x38u + (k << 3));
            if (cand != 0u && cand != hcl_ctx) {
                alt_hcl_ctx = cand;
                break;
            }
        }
    }
#endif
    if ((m_ld8(m, self + 0x49u) & 0x40u) == 0u) {
        int32_t cnt = (int32_t)m_ld32(m, self + 0x10u);
        if (cnt >= 1) {
            int batched = 0;
#ifndef GAME_HOT_HLE_STANDALONE
            // W28: When Core 1 is inside a Phase-2 grp (sz<=1) actor while Core 2 is idling,
            // batch >= 2 active cloth instances into a single stack-resident hkArray and pass
            // alt_hcl_ctx to hle_game_03097330_ex so Core 1 + Core 2 step them concurrently
            // (eliminating both single-core serialization and per-instance hkArray alloc/free).
            if (__builtin_expect(cnt >= 2 && cnt <= 16 && alt_hcl_ctx != 0u, 0)) {
                uint32_t world   = m_ldp32(m, self + 0x28u);
                uint32_t cur_arr = m_ldp32(m, self + 0x18u);
                if (world != 0u && cur_arr != 0u &&
                    (m_ld64(m, world + 0xc0u) & ~3ull) == 0ull &&
                    (m_ld64(m, world + 0xc8u) & ~3ull) == 0ull &&
                    m_ld32(m, world + 0x58u) == 0u) {
                    uint64_t cis[16];
                    uint32_t n_u      = (uint32_t)cnt;
                    uint32_t n_active = 0u;
                    int      ok       = 1;
                    for (uint32_t i = 0u; i < n_u; i++) {
                        uint32_t ent = cur_arr + i * 0x48u;
                        if ((m_ld32(m, ent + 0x18u) & 0x3c0u) != 0u) {
                            ok = 0;
                            break;
                        }
                        uint64_t ci = m_ld64(m, ent);
                        cis[i] = ci;
                        if (ci != 0ull && (ci >> 32) == 0ull &&
                            m_ld8(m, (uint32_t)ci + 0x130u) != 0u) {
                            n_active++;
                        }
                    }
                    if (ok && n_active >= 2u && t12_amc_can_fanout_cloth(c) != 0u) {
                        uint32_t batch_sp = sp32 - 0xa0u;
                        c->sp = (uint64_t)batch_sp;
                        m_st64(m, batch_sp + 0x00u, (uint64_t)(batch_sp + 0x10u));
                        m_st32(m, batch_sp + 0x08u, n_u);
                        m_st32(m, batch_sp + 0x0cu, 0x80000000u | n_u);
                        for (uint32_t i = 0u; i < n_u; i++) {
                            m_st64(m, batch_sp + 0x10u + (i << 3), cis[i]);
                        }
                        c->x[0] = (uint64_t)world;
                        c->x[1] = (uint64_t)hcl_ctx;
                        c->x[2] = (uint64_t)batch_sp;
                        c->v[0] = saved_v0;
                        hle_game_03097330_ex(c, alt_hcl_ctx);
                        c->sp = (uint64_t)sp32;
                        batched = 1;
                    }
                }
            }
#endif
            if (!batched) {
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(T23_PHIVE_STACK_HKARRAY_TEST)
                // Wave E: Stack-allocate the 1-element hkArray<hclClothInstance*> on the guest stack
                // with DONT_DEALLOCATE_FLAG (0x80000001u), eliminating per-frame Havok heap alloc
                // (0x02f6c9c0) + free (0x02f71390) for cnt==1 Player cloth and unbatched instances!
                // Note: Inside hle_game_03097330, t20_cloth2.c performs intra-cloth Core-2 fan-out
                // (Integrate/Capsule/LocalRange) automatically whenever t12_amc_can_fanout_cloth(c) == 1.
                uint32_t arr_sp = sp32 - 0x20u;
                c->sp = (uint64_t)arr_sp;
                uint32_t n = (uint32_t)cnt;
                for (uint32_t i = 0u; i < n; i++) {
                    uint32_t cur_cnt = m_ld32(m, self + 0x10u);
                    uint32_t cur_arr = m_ldp32(m, self + 0x18u);
                    uint32_t inst    = (i < cur_cnt) ? (cur_arr + i * 0x48u) : cur_arr;

                    m_st64(m, arr_sp + 0x00u, (uint64_t)(arr_sp + 0x10u));
                    m_st32(m, arr_sp + 0x08u, 1u);
                    m_st32(m, arr_sp + 0x0cu, 0x80000001u);
                    m_st64(m, arr_sp + 0x10u, m_ld64(m, inst));

                    // hclWorld::step(world, hcl_ctx, &inst_array, dt)
                    c->x[0] = (uint64_t)m_ldp32(m, self + 0x28u);
                    c->x[1] = (uint64_t)hcl_ctx;
                    c->x[2] = (uint64_t)arr_sp;
                    c->v[0] = saved_v0;
#ifdef GAME_HOT_HLE_STANDALONE
                    t23_call(c, 0x03097330ull, 0x02f5f920ull);
#else
                    hle_game_03097330(c);
#endif

                    uint32_t cur_cnt2 = m_ld32(m, self + 0x10u);
                    uint32_t cur_arr2 = m_ldp32(m, self + 0x18u);
                    uint32_t inst2    = (i < cur_cnt2) ? (cur_arr2 + i * 0x48u) : cur_arr2;
                    uint32_t f18      = m_ld32(m, inst2 + 0x18u);
                    if ((f18 & 0x3c0u) != 0u) {
                        c->x[0] = (uint64_t)self;
                        c->x[1] = (uint64_t)i;
                        c->x[2] = (uint64_t)f18;
                        t23_call(c, 0x02f60ba0ull, 0x02f5f94cull);
                    }
                }
                c->sp = (uint64_t)sp32;
#else
                uint32_t hk_alloc = m_ldp32(m, m_ldp32(m, 0x043275e8u));
                uint32_t n = (uint32_t)cnt;
                for (uint32_t i = 0u; i < n; i++) {
                    m_st64(m, sp32 + 0x00u, 0ull);
                    m_st64(m, sp32 + 0x08u, 0x8000000000000000ull);

                    uint32_t cur_cnt = m_ld32(m, self + 0x10u);
                    uint32_t cur_arr = m_ldp32(m, self + 0x18u);
                    uint32_t inst    = (i < cur_cnt) ? (cur_arr + i * 0x48u) : cur_arr;

                    // hkArray reserve 1 element of size 8
                    c->x[0] = (uint64_t)hk_alloc;
                    c->x[1] = (uint64_t)sp32;
                    c->x[2] = 8ull;
                    t23_call(c, 0x02f6c9c0ull, 0x02f5f8f4ull);

                    int32_t  sz   = (int32_t)m_ld32(m, sp32 + 8u);
                    uint32_t data = m_ldp32(m, sp32 + 0u);
                    m_st64(m, data + (uint32_t)((int64_t)sz << 3), m_ld64(m, inst));
                    m_st32(m, sp32 + 8u, (uint32_t)(sz + 1));

                    // hclWorld::step(world, hcl_ctx, &inst_array, dt)
                    c->x[0] = (uint64_t)m_ldp32(m, self + 0x28u);
                    c->x[1] = (uint64_t)hcl_ctx;
                    c->x[2] = (uint64_t)sp32;
                    c->v[0] = saved_v0;
                    t23_call(c, 0x03097330ull, 0x02f5f920ull);

                    uint32_t cur_cnt2 = m_ld32(m, self + 0x10u);
                    uint32_t cur_arr2 = m_ldp32(m, self + 0x18u);
                    uint32_t inst2    = (i < cur_cnt2) ? (cur_arr2 + i * 0x48u) : cur_arr2;
                    uint32_t f18      = m_ld32(m, inst2 + 0x18u);
                    if ((f18 & 0x3c0u) != 0u) {
                        c->x[0] = (uint64_t)self;
                        c->x[1] = (uint64_t)i;
                        c->x[2] = (uint64_t)f18;
                        t23_call(c, 0x02f60ba0ull, 0x02f5f94cull);
                    }

                    uint32_t cap = m_ld32(m, sp32 + 0x0cu);
                    m_st32(m, sp32 + 0x08u, 0u);
                    if ((cap & 0x80000000u) == 0u) {
                        uint32_t ptr = m_ldp32(m, sp32 + 0x00u);
                        if (ptr != 0u) {
                            c->x[0] = (uint64_t)hk_alloc;
                            c->x[1] = (uint64_t)ptr;
                            c->x[2] = 8ull;
                            c->x[3] = (uint64_t)(cap & 0x3fffffffu);
                            t23_call(c, 0x02f71390ull, 0x02f5f970ull);
                        }
                    }
                }
#endif
            }
        }
    } else {
        float step_dt = m_ldf32(m, 0x039d5f20u); // 1/30 s
        uint32_t sf   = settle_flag & 1u;
        for (uint32_t step = 0u; step < 30u; step++) {
            if (step != 0u) {
                c->x[0] = (uint64_t)self;
                c->x[1] = (uint64_t)sf;
                c->x[2] = (uint64_t)parent;
                t23_v_set_f32_zero_hi(c, 0u, step_dt);
                hle_game_02f5edb0(c);
            }
            // Inlined 0x03097320 -> hclWorld::step(world, hcl_ctx, world + 0x18, step_dt)
            uint32_t world = m_ldp32(m, self + 0x28u);
            c->x[0] = (uint64_t)world;
            c->x[1] = (uint64_t)hcl_ctx;
            c->x[2] = (uint64_t)(world + 0x18u);
            t23_v_set_f32_zero_hi(c, 0u, step_dt);
#ifdef GAME_HOT_HLE_STANDALONE
            t23_call(c, 0x03097330ull, 0x02f5f9b4ull);
#else
            hle_game_03097330_ex(c, alt_hcl_ctx);
#endif
        }
        m_st32(m, self + 0x48u, m_ld32(m, self + 0x48u) & ~0x4000u);
    }

    c->sp = saved_sp;
}

// ============================================================================
// 5. 0x02f41180: Phive/Anim Event Track Trigger Processor (579 insns)
// ============================================================================

static inline int t23_starts_with_A_plus(const uint8_t *m, uint32_t name_va,
                                         uint32_t tail_va, uint8_t nul) {
    uint8_t expect = 0x41u; // 'A'
    uint32_t p_name = name_va;
    uint32_t p_tail = tail_va;
    for (;;) {
        if (m_ld8(m, p_name) != expect) return 0;
        expect = m_ld8(m, p_tail++);
        p_name++;
        if (expect == nul) return 1;
    }
}

ACNH_HOT void hle_game_02f41180(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t arg1 = (uint32_t)c->x[1];
    uint32_t arg2 = (uint32_t)c->x[2];
    uint32_t arg3 = (uint32_t)c->x[3];
    uint32_t arg4 = (uint32_t)c->x[4];

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x1d0ull;
    uint32_t sp32  = (uint32_t)c->sp;
    uint32_t fp32  = sp32 + 0x1c0u; // x29

    // 1. Query event table via vtable[+0xc8]
    uint32_t obj = m_ldp32(m, m_ldp32(m, arg1 + 8u) + 0x30u);
    uint64_t fn_c8 = m_ld64(m, m_ldp32(m, obj) + 0xc8u);
    c->x[0] = (uint64_t)obj;
    c->x[1] = (uint64_t)m_ld16(m, arg3 + 0x30u);
    t23_call(c, fn_c8, 0x02f411d0ull);
    uint32_t x27 = (uint32_t)c->x[0];
    if (m_ld16(m, x27 + 0x4eu) == 0u) {
        c->sp = saved_sp;
        return;
    }

    // 2. Acquire event recorder slot via 0x02f29500
    uint32_t x23 = m_ldp32(m, m_ldp32(m, arg1 + 8u) + 0x98u);
    c->x[0] = (uint64_t)x23;
    t23_call(c, 0x02f29500ull, 0x02f411ecull);
    uint32_t x21 = (uint32_t)c->x[0];
    if (x21 == 0u) {
        c->sp = saved_sp;
        return;
    }

    m_st64(m, x21, 0ull);
    uint32_t x21_plus4 = x21 + 4u;

    // 3. Init recorder header via 0x02f28e80
    c->x[0] = (uint64_t)x23;
    c->x[1] = (uint64_t)x21;
    t23_v_set_f32_zero_hi(c, 0u, m_ldf32(m, arg3 + 0x04u));
    t23_v_set_f32_zero_hi(c, 1u, m_ldf32(m, arg3 + 0x14u));
    t23_v_set_f32_zero_hi(c, 2u, m_ldf32(m, arg2 + 0x54u));
    t23_v_set_f32_zero_hi(c, 3u, m_ldf32(m, arg3 + 0x0cu));
    t23_call(c, 0x02f28e80ull, 0x02f4121cull);
    uint32_t rec_hdr = (uint32_t)c->x[0];
    if (rec_hdr == 0u) {
        c->sp = saved_sp;
        return;
    }

    // 4. Compute frame intervals at fp32 - 0x78 (sp + 0x148) via 0x02f3b260
    uint32_t iv_base = fp32 - 0x78u;
    c->x[0] = (uint64_t)arg3;
    c->x[1] = (uint64_t)iv_base;
    c->x[2] = (uint64_t)(arg4 & 1u);
    t23_call(c, 0x02f3b260ull, 0x02f4123cull);
    int32_t iv_cnt = (int32_t)(uint32_t)c->x[0];
    if (m_ld16(m, x27 + 0x4eu) == 0u) {
        c->sp = saved_sp;
        return;
    }

    uint8_t  nul     = m_ld8(m, m_ldp32(m, 0x042d0660u));
    uint64_t vt_safe = m_ld64(m, 0x042d0668u) + 0x10ull;
    uint64_t vt_buf  = m_ld64(m, 0x042d0670u) + 0x10ull;
    uint64_t vt_f64  = m_ld64(m, 0x042d1298u) + 0x10ull;

    uint32_t ss_name_va = fp32 - 0x88u; // sp + 0x138
    uint32_t str_e0_va  = sp32 + 0xe0u;
    uint32_t buf_e0_va  = str_e0_va + 0x14u;
    uint32_t str_88_va  = sp32 + 0x88u;
    uint32_t buf_88_va  = str_88_va + 0x14u;

    uint32_t track_idx = 0u;
    do {
        uint32_t arr30   = m_ldp32(m, x27 + 0x30u);
        uint32_t raw_str = m_ldp32(m, arr30 + (track_idx << 6));
        uint32_t name_va = raw_str + 2u;

        m_st64(m, ss_name_va + 0u, vt_safe);
        m_st64(m, ss_name_va + 8u, (uint64_t)name_va);

        // Prefix check: "AS_H_" -> is_hold=1, "AS_T_" -> is_hold=0, else skip
        uint32_t is_hold;
        if (nul == 0x41u) {
            is_hold = 1u;
        } else if (t23_starts_with_A_plus(m, name_va, 0x0399eb24u, nul)) {
            is_hold = 1u;
        } else if (t23_starts_with_A_plus(m, name_va, 0x0394e900u, nul)) {
            is_hold = 0u;
        } else {
            goto next_track;
        }

        // Find last occurrence of "_" (0x0393331e)
        m_st64(m, str_e0_va + 0u, vt_safe);
        m_st64(m, str_e0_va + 8u, 0x0393331eull);

        uint32_t len_name = t23_sead_strlen(m, name_va, nul);
        uint32_t len_sub  = t23_sead_strlen(m, 0x0393331eu, nul);
        int32_t  pos      = (int32_t)len_name - (int32_t)len_sub;
        if (pos < 0) {
            pos = -1;
        } else if ((int32_t)len_sub >= 1) {
            uint32_t cmp_len = (len_sub < 0x80000u) ? len_sub : 0x80000u;
            uint32_t cand    = (uint32_t)((int64_t)raw_str + (int64_t)pos + 2);
            // First iteration invokes 0x010019c0 (direct no-op in ARM64)
            for (;;) {
                uint32_t sub_ptr = m_ldp32(m, str_e0_va + 8u);
                if (cand == sub_ptr) break;
                int matched = 1;
                for (uint32_t ci = 0u; ci < cmp_len; ci++) {
                    uint8_t ca = m_ld8(m, cand + ci);
                    uint8_t cb = m_ld8(m, sub_ptr + ci);
                    if (ca != cb) {
                        matched = 0;
                        break;
                    }
                    if (ca == nul) break;
                }
                if (matched) break;
                pos--;
                if (pos < 0) {
                    pos = -1;
                    break;
                }
                uint32_t base_name = m_ldp32(m, ss_name_va + 8u);
                cand = (uint32_t)((int64_t)base_name + (int64_t)pos);
                t23_assure_termination(c, str_e0_va, 0x02f414ccull);
            }
        }

        // Copy suffix (after last "_") into FixedSafeString<64> at sp + 0xe0
        m_st64(m, str_e0_va + 0x00u, vt_buf);
        m_st64(m, str_e0_va + 0x08u, (uint64_t)buf_e0_va);
        m_st32(m, str_e0_va + 0x10u, 0x40u);
        m_st8(m, buf_e0_va + 0x3fu, 0u); // inline 0x02990780
        m_st8(m, buf_e0_va, nul);
        m_st64(m, str_e0_va + 0x00u, vt_f64);

        t23_assure_termination(c, ss_name_va, 0x02f41550ull);
        {
            uint32_t dst_buf = m_ldp32(m, str_e0_va + 8u);
            uint32_t src_suf = (uint32_t)((int64_t)m_ldp32(m, ss_name_va + 8u) + (int64_t)pos + 1);
            if (dst_buf != src_suf) {
                uint32_t slen = t23_sead_strlen(m, src_suf, nul);
                int32_t  cap  = (int32_t)m_ld32(m, str_e0_va + 0x10u);
                int32_t  clen = ((int32_t)slen < cap) ? (int32_t)slen : (cap - 1);
                if (clen > 0) memcpy(m + dst_buf, m + src_suf, (size_t)clen);
                m_st8(m, (uint32_t)((int64_t)dst_buf + (int64_t)clen), nul);
            }
        }

        // Compare suffix with "Frame" (0x039d05bb)
        m_st64(m, str_88_va + 0x00u, vt_safe);
        m_st64(m, str_88_va + 0x08u, 0x039d05bbull);
        t23_assure_termination(c, str_e0_va, 0x02f4160cull);
        t23_assure_termination(c, str_e0_va, 0x02f4161cull);
        uint32_t s_e0_ptr = m_ldp32(m, str_e0_va + 8u);
        t23_assure_termination(c, str_88_va, 0x02f41630ull);
        uint32_t s_88_ptr = m_ldp32(m, str_88_va + 8u);
        if (!t23_sead_streq(m, s_e0_ptr, s_88_ptr, nul)) {
            goto next_track;
        }

        // Copy event name (between prefix[5] and last "_") into FixedSafeString<64> at sp + 0x88
        m_st64(m, str_88_va + 0x00u, vt_buf);
        m_st64(m, str_88_va + 0x08u, (uint64_t)buf_88_va);
        m_st32(m, str_88_va + 0x10u, 0x40u);
        m_st8(m, buf_88_va + 0x3fu, 0u); // inline 0x02990780
        m_st8(m, buf_88_va, nul);
        m_st64(m, str_88_va + 0x00u, vt_f64);

        t23_assure_termination(c, ss_name_va, 0x02f416f4ull);
        {
            uint32_t dst_buf = m_ldp32(m, str_88_va + 8u);
            uint32_t src_mid = m_ldp32(m, ss_name_va + 8u) + 5u;
            if (dst_buf != src_mid) {
                int32_t mid_len = pos - 5;
                if (mid_len < 0) {
                    mid_len = (int32_t)t23_sead_strlen(m, src_mid, nul);
                }
                int32_t cap  = (int32_t)m_ld32(m, str_88_va + 0x10u);
                int32_t clen = (mid_len < cap) ? mid_len : (cap - 1);
                if (clen > 0) memcpy(m + dst_buf, m + src_mid, (size_t)clen);
                m_st8(m, (uint32_t)((int64_t)dst_buf + (int64_t)clen), nul);
            }
        }

        // Resolve event ID via 0x02f335d0
        uint32_t ev_mgr = m_ldp32(m, m_ldp32(m, 0x042d4110u));
        t23_assure_termination(c, str_88_va, 0x02f41750ull);
        uint32_t p8 = m_ldp32(m, m_ldp32(m, self + 0x10u) + 8u);
        uint32_t tbl_ptr = (uint32_t)((int64_t)p8 + (int64_t)(int32_t)m_ld32(m, p8 + 0x24u)
                                                  + (int64_t)(int32_t)m_ld32(m, p8 + 0x08u));
        c->x[0] = (uint64_t)ev_mgr;
        c->x[1] = (uint64_t)m_ldp32(m, str_88_va + 8u);
        c->x[2] = (uint64_t)is_hold;
        c->x[3] = (uint64_t)tbl_ptr;
        t23_call(c, 0x02f335d0ull, 0x02f41780ull);
        uint32_t ev_id = (uint32_t)c->x[0];

        // Inlined 0x02f384e0(self, arg1, arg2, ev_id): bitmask filter
        if ((m_ld8(m, arg2 + 0x7au) & 8u) != 0u) {
            uint32_t a1_8  = m_ldp32(m, arg1 + 8u);
            int32_t  widx  = ((int32_t)ev_id) >> 5;
            uint32_t word  = m_ld32(m, (uint32_t)((int64_t)a1_8 + ((int64_t)widx << 2) + 0xfc));
            if ((word & (1u << (ev_id & 31u))) == 0u) {
                goto next_track;
            }
        }

        // Process hold ("AS_H_") vs trigger ("AS_T_") track keyframes
        {
            uint32_t track_va = arr30 + (track_idx << 6);
            int32_t  key_cnt  = (int32_t)m_ld32(m, track_va + 0x10u);
            uint32_t key_arr  = m_ldp32(m, track_va + 0x08u);

            if (is_hold != 0u) {
                if (iv_cnt >= 1 && key_cnt >= 2) {
                    int32_t k = 0;
                    for (;;) {
                        float s8 = m_ldf32(m, key_arr + ((uint32_t)k << 3));
                        float s9 = m_ldf32(m, key_arr + ((uint32_t)k << 3) + 4u);
                        for (int32_t r = 0; r < iv_cnt; r++) {
                            uint32_t iv_va = ((uint32_t)r < 2u) ? (iv_base + ((uint32_t)r << 3)) : iv_base;
                            float iv_end = m_ldf32(m, iv_va + 4u);
                            uint32_t hold_flag;
                            if (iv_end >= s8 && iv_end <= s9) {
                                hold_flag = 1u;
                            } else {
                                float iv_beg = m_ldf32(m, iv_va);
                                if (iv_end > s9 && iv_beg < s8) {
                                    hold_flag = 0u;
                                } else {
                                    continue;
                                }
                            }
                            c->x[0] = (uint64_t)x23;
                            t23_call(c, 0x02f296c0ull, hold_flag ? 0x02f4183cull : 0x02f41828ull);
                            uint32_t ev = (uint32_t)c->x[0];
                            if (ev == 0u) {
                                c->sp = saved_sp;
                                return;
                            }

                            m_st32(m, ev + 0x00u, 0xffffffffu);
                            m_st32(m, ev + 0x04u, ev_id);
                            m_stf32(m, ev + 0x14u, s8);
                            m_stf32(m, ev + 0x18u, s9);
                            int32_t  sidx = (int32_t)m_ld32(m, x23 + 0xb0u);
                            m_st32(m, ev + 0x08u, (uint32_t)sidx);
                            uint32_t sarr = m_ldp32(m, x23 + 0x88u);
                            m_st32(m, x23 + 0xb0u, (uint32_t)(sidx + 1));
                            uint32_t scap = m_ld32(m, x23 + 0x80u);
                            uint32_t slot = (scap > (uint32_t)sidx)
                                          ? (uint32_t)((int64_t)sarr + (int64_t)sidx * 0x32)
                                          : sarr;
                            m_st16(m, slot + 0x30u, 0u);
                            m_st32(m, ev + 0x08u, m_ld32(m, ev + 0x08u) + 0x60000000u);

                            int32_t n_pairs = (int32_t)m_ld32(m, track_va + 0x10u) / 2;
                            c->x[0] = (uint64_t)ev;
                            c->x[1] = (uint64_t)str_88_va;
                            c->x[2] = (uint64_t)(uint32_t)k;
                            c->x[3] = (uint64_t)track_idx;
                            c->x[4] = (uint64_t)x27;
                            c->x[5] = (uint64_t)slot;
                            c->x[6] = (uint64_t)(uint32_t)n_pairs;
                            t23_call(c, 0x02f41ca0ull, 0x02f418c0ull);

                            m_st32(m, ev + 0x0cu, (uint32_t)m_ld8(m, slot + 0x30u));
                            m_st32(m, ev + 0x10u, 0u);

                            c->x[0] = (uint64_t)x23;
                            c->x[1] = (uint64_t)ev;
                            c->x[2] = (uint64_t)rec_hdr;
                            c->x[3] = (uint64_t)hold_flag;
                            c->x[4] = (uint64_t)m_ldp32(m, self + 0x10u);
                            t23_call(c, 0x02f292d0ull, 0x02f418e4ull);
                        }
                        k++;
                        int32_t lim = (int32_t)m_ld32(m, track_va + 0x10u) / 2;
                        if (k >= lim) break;
                    }
                }
                m_st32(m, x21_plus4, m_ld32(m, x21_plus4) + 1u);
            } else {
                if (iv_cnt >= 1 && key_cnt >= 1) {
                    int32_t k = 0;
                    for (;;) {
                        for (int32_t r = 0; r < iv_cnt; r++) {
                            uint32_t iv_va  = ((uint32_t)r < 2u) ? (iv_base + ((uint32_t)r << 3)) : iv_base;
                            float    iv_beg = m_ldf32(m, iv_va);
                            float    kv     = m_ldf32(m, key_arr + ((uint32_t)k << 2));
                            if (!(iv_beg < kv)) continue;
                            float    iv_end = m_ldf32(m, iv_va + 4u);
                            if (!(iv_end >= kv)) continue;

                            c->x[0] = (uint64_t)x23;
                            t23_call(c, 0x02f295e0ull, 0x02f41978ull);
                            uint32_t ev = (uint32_t)c->x[0];
                            if (ev == 0u) {
                                c->sp = saved_sp;
                                return;
                            }

                            m_st32(m, ev + 0x00u, 0xffffffffu);
                            m_st32(m, ev + 0x04u, ev_id);
                            m_st32(m, ev + 0x14u, m_ld32(m, key_arr + ((uint32_t)k << 2)));
                            int32_t  sidx = (int32_t)m_ld32(m, x23 + 0xb0u);
                            m_st32(m, ev + 0x08u, (uint32_t)sidx);
                            uint32_t sarr = m_ldp32(m, x23 + 0x88u);
                            m_st32(m, x23 + 0xb0u, (uint32_t)(sidx + 1));
                            uint32_t scap = m_ld32(m, x23 + 0x80u);
                            uint32_t slot = (scap > (uint32_t)sidx)
                                          ? (uint32_t)((int64_t)sarr + (int64_t)sidx * 0x32)
                                          : sarr;
                            m_st16(m, slot + 0x30u, 0u);
                            m_st32(m, ev + 0x08u, m_ld32(m, ev + 0x08u) + 0x60000000u);

                            c->x[0] = (uint64_t)ev;
                            c->x[1] = (uint64_t)str_88_va;
                            c->x[2] = (uint64_t)(uint32_t)k;
                            c->x[3] = (uint64_t)track_idx;
                            c->x[4] = (uint64_t)x27;
                            c->x[5] = (uint64_t)slot;
                            c->x[6] = (uint64_t)m_ld32(m, track_va + 0x10u);
                            t23_call(c, 0x02f41ca0ull, 0x02f419f4ull);

                            m_st32(m, ev + 0x0cu, (uint32_t)m_ld8(m, slot + 0x30u));
                            m_st32(m, ev + 0x10u, 0u);

                            c->x[0] = (uint64_t)x23;
                            c->x[1] = (uint64_t)ev;
                            c->x[2] = (uint64_t)rec_hdr;
                            c->x[3] = (uint64_t)m_ldp32(m, self + 0x10u);
                            t23_call(c, 0x02f28f70ull, 0x02f41a14ull);
                        }
                        k++;
                        int32_t lim = (int32_t)m_ld32(m, track_va + 0x10u);
                        if (k >= lim) break;
                    }
                }
                m_st32(m, x21, m_ld32(m, x21) + 1u);
            }
        }

    next_track:
        track_idx++;
    } while (track_idx < (uint32_t)m_ld16(m, x27 + 0x4eu));

    c->sp = saved_sp;
}

// ============================================================================
// 6. 0x02f25930: Phive/Anim Root-Motion Delta Evaluator (815 insns)
// ============================================================================

// Inlined 0x029537c0 (48 insns) + 0x02953880 (34 insns -> hle_game_0294fa50)
static void t23_eval_bone_anim(Cpu *c, uint32_t bone_anim, uint32_t dst_va,
                               uint32_t res_bone, float frame, uint32_t cache_va) {
    uint8_t *m = c->mem;

    // 0x029537c0: initialize result struct (flags, scale, translation, rotation)
    uint32_t w8 = m_ld32(m, bone_anim + 0x28u);
    uint32_t x9 = m_ldp32(m, bone_anim + 0x10u);
    if ((w8 & 8u) != 0u) {
        copy_u32s(m, dst_va + 0x04u, x9, 3u);
        x9 += 0x0cu;
    } else {
        uint32_t src = (res_bone == 0u) ? 0x03a3c018u : (res_bone + 0x38u);
        copy_u32s(m, dst_va + 0x04u, src, 3u);
    }
    if ((w8 & 0x10u) != 0u) {
        copy_u32s(m, dst_va + 0x20u, x9, 4u);
        x9 += 0x10u;
    } else {
        uint32_t src = (res_bone == 0u) ? 0x039d5a00u : (res_bone + 0x44u);
        copy_u32s(m, dst_va + 0x20u, src, 4u);
    }
    {
        uint32_t src;
        if ((w8 & 0x20u) != 0u) {
            src = x9;
        } else {
            src = (res_bone == 0u) ? 0x039d5a00u : (res_bone + 0x54u);
        }
        copy_u32s(m, dst_va + 0x10u, src, 3u);
    }
    uint32_t fl = w8 & 0x0f800000u;
    if (res_bone != 0u) {
        fl |= (m_ld32(m, res_bone + 0x34u) & 0x7000u);
    }
    m_st32(m, dst_va, fl);

    // 0x02953880: evaluate animation curves via 0x0294fa50 (ResAnimCurve::EvalFloat)
    uint32_t ncurves = m_ld8(m, bone_anim + 0x2eu);
    if (ncurves == 0u) return;

    uint32_t total_off = ncurves * 0x30u;
    for (uint32_t off = 0u; off < total_off; off += 0x30u) {
        uint32_t curve_va = m_ldp32(m, bone_anim + 8u) + off;
        uint32_t dst_off  = m_ld32(m, curve_va + 0x14u);
        m_st32(m, cache_va, 0x7f800000u);
        c->x[0] = (uint64_t)curve_va;
        c->x[1] = (uint64_t)cache_va;
        t23_v_set_f32_zero_hi(c, 0u, frame);
#ifdef GAME_HOT_HLE_STANDALONE
        t23_call(c, 0x0294fa50ull, 0x029538dcull);
#else
        hle_game_0294fa50(c);
#endif
        m_stf32(m, dst_va + dst_off, t23_v_get_f32(c, 0u));
    }
}

// Exact ARM64 Euler XYZ inverse-rotation applied to delta vector (0-ULP bit-exact).
static void t23_euler_inv_rot(Cpu *c, float rx, float ry, float rz,
                              float dx, float dy, float dz, float out[3]) {
    float sx = t23_sin_f32(c, rx, 0x02f262c8ull);
    float sy = t23_sin_f32(c, ry, 0x02f262d4ull);
    float sz = t23_sin_f32(c, rz, 0x02f262e0ull);
    float cx = t23_cos_f32(c, rx, 0x02f262ecull);
    float cy = t23_cos_f32(c, ry, 0x02f262f8ull);
    float cz = t23_cos_f32(c, rz, 0x02f26304ull);

    float s2  = sx * sy;
    float s1  = cx * cz;
    float s16 = sx * sz;
    float m00 = cy * cz;
    float m01 = sz * cy;
    float s3  = sz * cx;
    float m12 = sx * cy;
    float s6  = s2 * cz;
    float m11 = (s2 * sz) + s1;
    float m20 = s16 + (sy * s1);
    float m10 = s6 - s3;
    float m21 = (sy * s3) - (sx * cz);
    float m22 = cx * cy;

    out[0] = ((dy * m01) + (dx * m00)) - (dz * sy);
    out[1] = (dz * m12) + ((dx * m10) + (dy * m11));
    out[2] = (dz * m22) + ((dy * m21) + (dx * m20));
}

ACNH_HOT void hle_game_02f25930(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t self    = (uint32_t)c->x[0];
    uint32_t arg1    = (uint32_t)c->x[1];
    uint32_t arg2    = (uint32_t)c->x[2];
    uint32_t arg3    = (uint32_t)c->x[3];
    uint32_t out_vel = (uint32_t)c->x[4];
    uint32_t out_ang = (uint32_t)c->x[5];
    uint32_t flags   = (uint32_t)c->x[6];
    float    dt_scl  = t23_v_get_f32(c, 0u);
    float    ang_scl = t23_v_get_f32(c, 1u);

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x1d0ull;
    uint32_t sp32 = (uint32_t)c->sp;
    uint32_t fp32 = sp32 + 0x1c0u; // x29

    // 1. Query ResSkeletalAnim via arg1->vtable[+0xc8]
    uint64_t fn_c8 = m_ld64(m, m_ldp32(m, arg1) + 0xc8u);
    c->x[0] = (uint64_t)arg1;
    c->x[1] = (uint64_t)m_ld16(m, arg2 + 0x18u);
    t23_call(c, fn_c8, 0x02f25998ull);
    uint32_t res_anim = (uint32_t)c->x[0];

    // 2. Default scale = [GOT 0x042d17a8] (1, 1, 1) at fp32 - 0xa8 (sp + 0x118)
    uint32_t scale_va = fp32 - 0xa8u;
    copy_u32s(m, scale_va, m_ldp32(m, 0x042d17a8u), 3u);

    // Optional BYAML scale override (inlined 0x02b7ba10 & 0x02b7b990)
    uint32_t byaml_va = self + 0x28u;
    if (m_ld64(m, byaml_va) != 0ull) {
        uint32_t iter1_va = fp32 - 0xd8u; // sp + 0xe8
        m_st64(m, iter1_va + 0u, 0ull);
        m_st64(m, iter1_va + 8u, 0ull);
        c->x[0] = (uint64_t)byaml_va;
        c->x[1] = (uint64_t)iter1_va;
        c->x[2] = (uint64_t)(m_ldp32(m, res_anim + 8u) + 2u);
        t23_call(c, 0x02b7bf60ull, 0x02f259e0ull);
        if ((c->x[0] & 1ull) != 0ull) {
            uint32_t iter2_va = sp32 + 0xb8u;
            m_st64(m, iter2_va + 0u, 0ull);
            m_st64(m, iter2_va + 8u, 0ull);
            c->x[0] = (uint64_t)iter1_va;
            c->x[1] = (uint64_t)iter2_va;
            c->x[2] = 0x039253cfull; // "scale"
            t23_call(c, 0x02b7bf60ull, 0x02f25a00ull);
            if ((c->x[0] & 1ull) != 0ull) {
                for (uint32_t ci = 0u; ci < 3u; ci++) {
                    c->x[0] = (uint64_t)iter2_va;
                    c->x[1] = (uint64_t)(scale_va + (ci << 2));
                    c->x[2] = (uint64_t)ci;
                    t23_call(c, 0x02b7c6e0ull, 0x02f25a18ull + (uint64_t)ci * 0x10ull);
                }
            }
        }
    }

    // 3. Look up target bone name via arg1->vtable[+0x70] and find matching ResBoneAnim
    uint64_t fn_70 = m_ld64(m, m_ldp32(m, arg1) + 0x70u);
    c->x[0] = (uint64_t)arg1;
    c->x[1] = (uint64_t)(int64_t)(int16_t)m_ld16(m, self + 0x08u);
    c->x[2] = (uint64_t)(int64_t)(int16_t)m_ld16(m, self + 0x0au);
    t23_call(c, fn_70, 0x02f25a58ull);
    uint32_t target_name = (uint32_t)c->x[0];

    uint64_t vt_safe   = m_ld64(m, 0x042d0668u) + 0x10ull;
    uint32_t ss_tgt_va = sp32 + 0xb8u;
    uint32_t ss_cur_va = fp32 - 0xd8u; // sp + 0xe8
    m_st64(m, ss_tgt_va + 0u, vt_safe);
    m_st64(m, ss_tgt_va + 8u, (uint64_t)target_name);

    uint32_t bone_cnt  = m_ld16(m, res_anim + 0x4cu);
    uint32_t bone_anim = 0u;
    if (bone_cnt != 0u) {
        uint8_t nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
        for (uint32_t bi = 0u; bi < bone_cnt; bi++) {
            uint32_t ba_arr = m_ldp32(m, res_anim + 0x28u);
            uint32_t bname  = m_ldp32(m, ba_arr + bi * 0x38u) + 2u;
            m_st64(m, ss_cur_va + 0u, vt_safe);
            m_st64(m, ss_cur_va + 8u, (uint64_t)bname);
            t23_assure_termination(c, ss_tgt_va, 0x02f25ab0ull);
            t23_assure_termination(c, ss_tgt_va, 0x02f25ac0ull);
            uint32_t p_tgt = m_ldp32(m, ss_tgt_va + 8u);
            t23_assure_termination(c, ss_cur_va, 0x02f25ad4ull);
            uint32_t p_cur = m_ldp32(m, ss_cur_va + 8u);
            if (t23_sead_streq(m, p_tgt, p_cur, nul)) {
                bone_anim = m_ldp32(m, res_anim + 0x28u) + bi * 0x38u;
                break;
            }
        }
    }

    if (bone_anim == 0u) {
        uint32_t zero_va = m_ldp32(m, 0x042d06b0u);
        copy_u32s(m, out_vel, zero_va, 3u);
        copy_u32s(m, out_ang, zero_va, 3u);
        c->sp = saved_sp;
        return;
    }

    // 4. Select frameA (s10), frameB (s11), wrapped (w20), zero_b (w27)
    float    frameA, frameB;
    uint32_t wrapped = 0u;
    uint32_t zero_b  = 0u;
    if (arg3 != 0u) {
        frameA = m_ldf32(m, arg2 + 4u);
        frameB = m_ldf32(m, arg3 + 4u);
        if ((flags & 0x400u) != 0u) {
            wrapped = (frameB < frameA) ? 1u : 0u;
        } else {
            wrapped = (frameB > frameA) ? 1u : 0u;
        }
    } else if ((flags & 4u) != 0u) {
        if ((flags & 0x400u) != 0u) {
            frameB = 1.0f;
            frameA = 0.0f;
        } else {
            frameA = m_ldf32(m, arg2 + 0x2cu);
            frameB = frameA + (-1.0f);
        }
    } else if ((flags & 0x200u) != 0u) {
        frameB = ((flags & 0x400u) != 0u) ? m_ldf32(m, arg2 + 0x2cu) : 0.0f;
        frameA = m_ldf32(m, arg2 + 4u);
    } else {
        frameA = m_ldf32(m, arg2 + 4u);
        if ((flags & 0x400u) != 0u) {
            float lim = m_ldf32(m, arg2 + 0x2cu) + (-1.0f);
            if (frameA < lim) {
                frameB = frameA + 1.0f;
            } else if ((flags & 0x80u) != 0u) {
                frameA = m_ldf32(m, arg2 + 0x2cu);
                frameB = frameA;
                zero_b = 1u;
            } else if ((flags & 0x100u) != 0u) {
                uint32_t zero_va = m_ldp32(m, 0x042d06b0u);
                copy_u32s(m, out_vel, zero_va, 3u);
                copy_u32s(m, out_ang, zero_va, 3u);
                c->sp = saved_sp;
                return;
            } else {
                frameB = m_ldf32(m, arg2 + 0x2cu);
                frameA = frameB + (-1.0f);
            }
        } else {
            if (frameA >= 1.0f) {
                frameB = frameA + (-1.0f);
            } else if ((flags & 0x80u) != 0u) {
                frameA = 0.0f;
                frameB = 0.0f;
                zero_b = 1u;
            } else if ((flags & 0x100u) != 0u) {
                uint32_t zero_va = m_ldp32(m, 0x042d06b0u);
                copy_u32s(m, out_vel, zero_va, 3u);
                copy_u32s(m, out_ang, zero_va, 3u);
                c->sp = saved_sp;
                return;
            } else {
                frameB = 0.0f;
                frameA = 1.0f;
            }
        }
    }

    // 5. Query ResBone via arg1->vtable[+0xd0] and evaluate curves
    uint64_t fn_d0 = m_ld64(m, m_ldp32(m, arg1) + 0xd0u);
    c->x[0] = (uint64_t)arg1;
    c->x[1] = (uint64_t)(int64_t)(int16_t)m_ld16(m, self + 0x08u);
    c->x[2] = (uint64_t)(int64_t)(int16_t)m_ld16(m, self + 0x0au);
    t23_call(c, fn_d0, 0x02f25c30ull);
    uint32_t res_bone = (uint32_t)c->x[0];

    uint32_t resA_va   = fp32 - 0xd8u; // sp + 0xe8 (pos +0x10 = sp+0xf8, rot +0x20 = sp+0x108)
    uint32_t resB_va   = sp32 + 0xb8u; //           (pos +0x10 = sp+0xc8, rot +0x20 = sp+0xd8)
    uint32_t res0_va   = sp32 + 0x88u; //           (pos +0x10 = sp+0x98, rot +0x20 = sp+0xa8)
    uint32_t resEnd_va = sp32 + 0x58u; //           (pos +0x10 = sp+0x68, rot +0x20 = sp+0x78)
    uint32_t cache_va  = sp32 + 0x00u; // scratch cache slot for 0x0294fa50

    t23_eval_bone_anim(c, bone_anim, resA_va, res_bone, frameA, cache_va);
    if (zero_b != 0u) {
        m_st64(m, resB_va + 0x10u, 0ull);
        m_st32(m, resB_va + 0x18u, 0u);
        m_st32(m, resB_va + 0x20u, 0u);
        m_st64(m, resB_va + 0x24u, 0ull);
    } else {
        t23_eval_bone_anim(c, bone_anim, resB_va, res_bone, frameB, cache_va);
    }

    if ((flags & 0x10u) != 0u) {
        m_stf32(m, resA_va + 0x10u, t23_fneg(m_ldf32(m, resA_va + 0x10u)));
        m_stf32(m, resA_va + 0x24u, t23_fneg(m_ldf32(m, resA_va + 0x24u)));
        m_stf32(m, resB_va + 0x10u, t23_fneg(m_ldf32(m, resB_va + 0x10u)));
        m_stf32(m, resB_va + 0x24u, t23_fneg(m_ldf32(m, resB_va + 0x24u)));
    }

    if (wrapped != 0u) {
        t23_eval_bone_anim(c, bone_anim, res0_va,   res_bone, 0.0f, cache_va);
        t23_eval_bone_anim(c, bone_anim, resEnd_va, res_bone, m_ldf32(m, arg2 + 0x2cu), cache_va);
        if ((flags & 0x10u) != 0u) {
            m_stf32(m, res0_va + 0x10u,   t23_fneg(m_ldf32(m, res0_va + 0x10u)));
            m_stf32(m, res0_va + 0x24u,   t23_fneg(m_ldf32(m, res0_va + 0x24u)));
            m_stf32(m, resEnd_va + 0x10u, t23_fneg(m_ldf32(m, resEnd_va + 0x10u)));
            m_stf32(m, resEnd_va + 0x24u, t23_fneg(m_ldf32(m, resEnd_va + 0x24u)));
        }
    }

    // 6. Compute out_vel (bit 0) and out_ang (bit 1)
    float weight = m_ldf32(m, arg2 + 0x1cu);
    float sx = m_ldf32(m, scale_va + 0u);
    float sy = m_ldf32(m, scale_va + 4u);
    float sz = m_ldf32(m, scale_va + 8u);

    if ((flags & 1u) != 0u) {
        float vx, vy, vz;
        if (wrapped == 0u) {
            float v[3];
            t23_euler_inv_rot(c,
                m_ldf32(m, resB_va + 0x20u), m_ldf32(m, resB_va + 0x24u), m_ldf32(m, resB_va + 0x28u),
                m_ldf32(m, resA_va + 0x10u) - m_ldf32(m, resB_va + 0x10u),
                m_ldf32(m, resA_va + 0x14u) - m_ldf32(m, resB_va + 0x14u),
                m_ldf32(m, resA_va + 0x18u) - m_ldf32(m, resB_va + 0x18u),
                v);
            vx = v[0]; vy = v[1]; vz = v[2];
        } else if ((flags & 0x400u) == 0u) {
            float v1[3], v2[3];
            t23_euler_inv_rot(c,
                m_ldf32(m, resB_va + 0x20u), m_ldf32(m, resB_va + 0x24u), m_ldf32(m, resB_va + 0x28u),
                m_ldf32(m, resEnd_va + 0x10u) - m_ldf32(m, resB_va + 0x10u),
                m_ldf32(m, resEnd_va + 0x14u) - m_ldf32(m, resB_va + 0x14u),
                m_ldf32(m, resEnd_va + 0x18u) - m_ldf32(m, resB_va + 0x18u),
                v1);
            t23_euler_inv_rot(c,
                m_ldf32(m, res0_va + 0x20u), m_ldf32(m, res0_va + 0x24u), m_ldf32(m, res0_va + 0x28u),
                m_ldf32(m, resA_va + 0x10u) - m_ldf32(m, res0_va + 0x10u),
                m_ldf32(m, resA_va + 0x14u) - m_ldf32(m, res0_va + 0x14u),
                m_ldf32(m, resA_va + 0x18u) - m_ldf32(m, res0_va + 0x18u),
                v2);
            vx = v1[0] + v2[0];
            vy = v1[1] + v2[1];
            vz = v1[2] + v2[2];
        } else {
            float v1[3], v2[3];
            t23_euler_inv_rot(c,
                m_ldf32(m, resB_va + 0x20u), m_ldf32(m, resB_va + 0x24u), m_ldf32(m, resB_va + 0x28u),
                m_ldf32(m, res0_va + 0x10u) - m_ldf32(m, resB_va + 0x10u),
                m_ldf32(m, res0_va + 0x14u) - m_ldf32(m, resB_va + 0x14u),
                m_ldf32(m, res0_va + 0x18u) - m_ldf32(m, resB_va + 0x18u),
                v1);
            t23_euler_inv_rot(c,
                m_ldf32(m, resEnd_va + 0x20u), m_ldf32(m, resEnd_va + 0x24u), m_ldf32(m, resEnd_va + 0x28u),
                m_ldf32(m, resA_va + 0x10u) - m_ldf32(m, resEnd_va + 0x10u),
                m_ldf32(m, resA_va + 0x14u) - m_ldf32(m, resEnd_va + 0x14u),
                m_ldf32(m, resA_va + 0x18u) - m_ldf32(m, resEnd_va + 0x18u),
                v2);
            vx = v1[0] + v2[0];
            vy = v1[1] + v2[1];
            vz = v1[2] + v2[2];
        }
        m_stf32(m, out_vel + 0u, sx * ((weight * vx) * dt_scl));
        m_stf32(m, out_vel + 4u, sy * ((weight * vy) * dt_scl));
        m_stf32(m, out_vel + 8u, sz * ((weight * vz) * dt_scl));
    } else {
        copy_u32s(m, out_vel, m_ldp32(m, 0x042d06b0u), 3u);
    }

    if ((flags & 2u) != 0u) {
        float ax, ay, az;
        if (wrapped == 0u) {
            ax = m_ldf32(m, resA_va + 0x20u) - m_ldf32(m, resB_va + 0x20u);
            ay = m_ldf32(m, resA_va + 0x24u) - m_ldf32(m, resB_va + 0x24u);
            az = m_ldf32(m, resA_va + 0x28u) - m_ldf32(m, resB_va + 0x28u);
        } else if ((flags & 0x400u) == 0u) {
            ax = (m_ldf32(m, resEnd_va + 0x20u) - m_ldf32(m, resB_va + 0x20u))
               + (m_ldf32(m, resA_va + 0x20u)   - m_ldf32(m, res0_va + 0x20u));
            ay = (m_ldf32(m, resEnd_va + 0x24u) - m_ldf32(m, resB_va + 0x24u))
               + (m_ldf32(m, resA_va + 0x24u)   - m_ldf32(m, res0_va + 0x24u));
            az = (m_ldf32(m, resEnd_va + 0x28u) - m_ldf32(m, resB_va + 0x28u))
               + (m_ldf32(m, resA_va + 0x28u)   - m_ldf32(m, res0_va + 0x28u));
        } else {
            ax = (m_ldf32(m, res0_va + 0x20u) - m_ldf32(m, resB_va + 0x20u))
               + (m_ldf32(m, resA_va + 0x20u) - m_ldf32(m, resEnd_va + 0x20u));
            ay = (m_ldf32(m, res0_va + 0x24u) - m_ldf32(m, resB_va + 0x24u))
               + (m_ldf32(m, resA_va + 0x24u) - m_ldf32(m, resEnd_va + 0x24u));
            az = (m_ldf32(m, res0_va + 0x28u) - m_ldf32(m, resB_va + 0x28u))
               + (m_ldf32(m, resA_va + 0x28u) - m_ldf32(m, resEnd_va + 0x28u));
        }
        m_stf32(m, out_ang + 0u, (ax * weight) * ang_scl);
        m_stf32(m, out_ang + 4u, (ay * weight) * ang_scl);
        m_stf32(m, out_ang + 8u, (az * weight) * ang_scl);
    } else {
        copy_u32s(m, out_ang, m_ldp32(m, 0x042d06b0u), 3u);
    }

    c->sp = saved_sp;
}

// ============================================================================
// 7. 0x02f831a0: Havok hkQuaternion::set(hkRotation) (98 insns)
// ============================================================================

ACNH_HOT void hle_game_02f831a0(Cpu *c) {
    uint8_t *m      = c->mem;
    uint32_t dst_va = (uint32_t)c->x[0];
    uint32_t mat_va = (uint32_t)c->x[1];

    float m00 = m_ldf32(m, mat_va + 0x00u);
    float m11 = m_ldf32(m, mat_va + 0x14u);
    float m22 = m_ldf32(m, mat_va + 0x28u);
    float trace = (m00 + m11) + m22;

    float out[4];
    if (trace > 0.0f) {
        float s   = t23_arm_fsqrt_f32(c, trace + 1.0f, 0x02f831f0ull);
        float inv = 0.5f / s;
        out[0] = inv * (m_ldf32(m, mat_va + 0x18u) - m_ldf32(m, mat_va + 0x24u));
        out[1] = inv * (m_ldf32(m, mat_va + 0x20u) - m_ldf32(m, mat_va + 0x08u));
        out[2] = inv * (m_ldf32(m, mat_va + 0x04u) - m_ldf32(m, mat_va + 0x10u));
        out[3] = s * 0.5f;
    } else {
        int i = (m11 > m00) ? 1 : 0;
        float di = m_ldf32(m, mat_va + ((uint32_t)i << 4) + ((uint32_t)i << 2));
        if (m22 > di) i = 2;

        static const int nxt[3] = { 1, 2, 0 };
        int j = nxt[i];
        int k = nxt[j];

        uint32_t col_i = mat_va + ((uint32_t)i << 4);
        uint32_t col_j = mat_va + ((uint32_t)j << 4);
        uint32_t col_k = mat_va + ((uint32_t)k << 4);

        float d_i = m_ldf32(m, col_i + ((uint32_t)i << 2));
        float d_j = m_ldf32(m, col_j + ((uint32_t)j << 2));
        float d_k = m_ldf32(m, col_k + ((uint32_t)k << 2));

        float arg = (d_i - (d_j + d_k)) + 1.0f;
        float s   = t23_arm_fsqrt_f32(c, arg, 0x02f832a4ull);
        float inv = 0.5f / s;

        out[i] = s * 0.5f;
        out[3] = inv * (m_ldf32(m, col_j + ((uint32_t)k << 2)) - m_ldf32(m, col_k + ((uint32_t)j << 2)));
        out[j] = inv * (m_ldf32(m, col_i + ((uint32_t)j << 2)) + m_ldf32(m, col_j + ((uint32_t)i << 2)));
        out[k] = inv * (m_ldf32(m, col_i + ((uint32_t)k << 2)) + m_ldf32(m, col_k + ((uint32_t)i << 2)));
    }

    m_stf32(m, dst_va + 0x00u, out[0]);
    m_stf32(m, dst_va + 0x04u, out[1]);
    m_stf32(m, dst_va + 0x08u, out[2]);
    m_stf32(m, dst_va + 0x0cu, out[3]);
}

// ============================================================================
// 8. 0x02f518b0: Phive Skeleton Bone Quaternion Apply Loop (204 insns, 0 calls)
// ============================================================================

typedef struct T23PhiveXf {
    float qx, qy, qz, qw;
    float tx, ty, tz;
} T23PhiveXf;

ACNH_ALWAYS_INLINE void t23_xf_load(const uint8_t *m, uint32_t va, T23PhiveXf *out) {
    out->qx = m_ldf32(m, va + 0x00u);
    out->qy = m_ldf32(m, va + 0x04u);
    out->qz = m_ldf32(m, va + 0x08u);
    out->qw = m_ldf32(m, va + 0x0cu);
    out->tx = m_ldf32(m, va + 0x10u);
    out->ty = m_ldf32(m, va + 0x14u);
    out->tz = m_ldf32(m, va + 0x18u);
}

ACNH_ALWAYS_INLINE void t23_xf_store(uint8_t *m, uint32_t va, const T23PhiveXf *in) {
    m_stf32(m, va + 0x00u, in->qx);
    m_stf32(m, va + 0x04u, in->qy);
    m_stf32(m, va + 0x08u, in->qz);
    m_stf32(m, va + 0x0cu, in->qw);
    m_stf32(m, va + 0x10u, in->tx);
    m_stf32(m, va + 0x14u, in->ty);
    m_stf32(m, va + 0x18u, in->tz);
}

// Inlined 0x02f46b30: Quaternion multiply out = a * b (exact ARM64 op order).
static void t23_quat_mul(float out[4], const float a[4], const float b[4]) {
    float s6  = a[0], s7 = a[1], s0 = a[2], s1 = a[3];
    float s4  = b[0], s5 = b[1], s2 = b[2], s3 = b[3];
    float s16 = s1 * s3;
    float s24 = s1 * s5;
    float s18 = s7 * s5;
    float s17 = s6 * s4;
    float s20 = s1 * s4;
    float s23 = s5 * s0;
    float t1  = s1 * s2;
    float t5  = s6 * s5;
    float s19 = s0 * s2;
    float s21 = s3 * s6;
    float s22 = s7 * s2;
    float t2  = s6 * s2;
    float t6  = s3 * s7;
    float t7  = s4 * s7;
    float s25 = s3 * s0;

    float ow  = ((s16 - s17) - s18) - s19;
    float tz  = (t5 + t1) - t7;
    float tx  = ((s21 + s20) + s22) - s23;
    float ty  = (s4 * s0) + (t6 + (s24 - t2));
    float oz  = s25 + tz;

    out[0] = tx;
    out[1] = ty;
    out[2] = oz;
    out[3] = ow;
}

// Inlined 0x02f469c0: Compose transform out = p * c.
static void t23_xf_compose(T23PhiveXf *out, const T23PhiveXf *p, const T23PhiveXf *ch) {
    T23PhiveXf pa = *p;
    T23PhiveXf cb = *ch;

    float s0  = pa.qx, s1 = pa.qy, s5 = pa.qz, s6 = pa.qw;
    float s3  = cb.tx, s4 = cb.ty, s2 = cb.tz;
    float s16 = s1 * s2;
    float s18 = s6 * s3;
    float s17 = s5 * s4;
    float s19 = s2 * s0;
    float s20 = s5 * s3;
    float s21 = s4 * s6;
    float s22 = s4 * s0;
    float s23 = s1 * s3;
    float ns3 = t23_fneg(s3 * s0);
    float ms4 = s1 * s4;
    float s24 = s2 * s6;
    s16 = (s16 - s17) + s18;
    s17 = s21 + (s20 - s19);
    float s25 = s2 * s5;
    s18 = s22 - s23;
    float t4  = s24 + s18;
    float t2  = (ns3 - ms4) - s25;

    float rx = ((s1 * t4) + ((s6 * s16) - (s5 * s17))) - (s0 * t2);
    float ry = (((s5 * s16) + (s6 * s17)) - (s0 * t4)) - (s1 * t2);
    float rz = ((s6 * t4) + ((s0 * s17) - (s1 * s16))) - (s5 * t2);

    out->tx = pa.tx + rx;
    out->ty = pa.ty + ry;
    out->tz = pa.tz + rz;

    float qa[4] = { pa.qx, pa.qy, pa.qz, pa.qw };
    float qb[4] = { cb.qx, cb.qy, cb.qz, cb.qw };
    float qo[4];
    t23_quat_mul(qo, qa, qb);
    out->qx = qo[0];
    out->qy = qo[1];
    out->qz = qo[2];
    out->qw = qo[3];
}

// Inlined 0x02f46d20: Relative transform out = inv(p) * c.
static void t23_xf_inv_compose(const uint8_t *m, T23PhiveXf *out,
                               const T23PhiveXf *p, const T23PhiveXf *ch) {
    T23PhiveXf pa = *p;
    T23PhiveXf cb = *ch;

    float s2 = pa.qx, s1 = pa.qy, s0 = pa.qz, s3 = pa.qw;
    float s4 = (((s3 * s3) + (s2 * s2)) + (s1 * s1)) + (s0 * s0);
    float eps = m_ldf32(m, 0x039d6484u);
    if (s4 > eps) {
        float inv = 1.0f / s4;
        s3 = s3 * inv;
        s2 = s2 * inv;
        s1 = s1 * inv;
        s0 = s0 * inv;
    }

    float s6  = cb.qx, s7 = cb.qy;
    float s20 = s3 * s7;
    float c4  = cb.qz, s5 = cb.qw;
    float s16 = (s3 * s5) + (s6 * s2);
    float s17 = (s20 + (c4 * s2)) - (s5 * s1);
    float s18 = ((s3 * s6) - (s5 * s2)) - (c4 * s1);
    float s19 = ((s3 * c4) - (s7 * s2)) + (s6 * s1);
    s16 = s16 + (s7 * s1);
    float ow  = s16 + (c4 * s0);
    float ox  = s18 + (s7 * s0);
    float oy  = s17 - (s6 * s0);
    float oz  = s19 - (s5 * s0);

    float d4 = cb.tx - pa.tx;
    float d5 = cb.ty - pa.ty;
    float d6 = cb.tz - pa.tz;

    float t7  = (s3 * d4) + ((d5 * s0) - (d6 * s1));
    float t16 = (s3 * d5) + ((d6 * s2) - (d4 * s0));
    float t5  = ((d4 * s1) - (d5 * s2)) + (s3 * d6);
    float t4  = ((d5 * s1) + (d4 * s2)) + (d6 * s0);

    out->qx = ox;
    out->qy = oy;
    out->qz = oz;
    out->qw = ow;
    out->tx = (((s3 * t7) + (t16 * s0)) - (t5 * s1)) + (t4 * s2);
    out->ty = (((s3 * t16) - (t7 * s0)) + (t5 * s2)) + (t4 * s1);
    out->tz = ((s3 * t5) + ((t7 * s1) - (t16 * s2))) + (t4 * s0);
}

ACNH_ALWAYS_INLINE uint32_t t23_phive_flag_ptr(const uint8_t *m, uint32_t skel, int32_t idx) {
    uint32_t cap = m_ld32(m, skel + 0x30u);
    uint32_t ptr = m_ldp32(m, skel + 0x38u);
    return (cap > (uint32_t)idx) ? (ptr + (uint32_t)idx) : ptr;
}

ACNH_ALWAYS_INLINE uint32_t t23_phive_local_ptr(const uint8_t *m, uint32_t skel, int32_t idx) {
    uint32_t cap = m_ld32(m, skel + 0x10u);
    uint32_t ptr = m_ldp32(m, skel + 0x18u);
    return (cap > (uint32_t)idx) ? (ptr + (uint32_t)(idx * 0x1c)) : ptr;
}

ACNH_ALWAYS_INLINE uint32_t t23_phive_model_ptr(const uint8_t *m, uint32_t skel, int32_t idx) {
    uint32_t cap = m_ld32(m, skel + 0x20u);
    uint32_t ptr = m_ldp32(m, skel + 0x28u);
    return (cap > (uint32_t)idx) ? (ptr + (uint32_t)(idx * 0x1c)) : ptr;
}

ACNH_ALWAYS_INLINE int32_t t23_phive_parent_idx(const uint8_t *m, uint32_t skel_def, int32_t bone_idx) {
    uint32_t cap = m_ld32(m, skel_def + 0x18u);
    uint32_t ptr = m_ldp32(m, skel_def + 0x20u);
    uint32_t off = (cap > (uint32_t)bone_idx) ? ((uint32_t)bone_idx << 1) : 0u;
    return (int32_t)(int16_t)m_ld16(m, ptr + off);
}

static __attribute__((noinline)) uint32_t t23_phive_get_model_xf_slow(uint8_t *m, uint32_t skel, int32_t bone_idx) {
    int32_t cur = bone_idx;
    int32_t last;
    for (;;) {
        uint32_t sdef = m_ldp32(m, skel + 8u);
        int32_t  par  = t23_phive_parent_idx(m, sdef, cur);
        if (par == -1) {
            copy_u32s(m, t23_phive_model_ptr(m, skel, cur), t23_phive_local_ptr(m, skel, cur), 7u);
            uint32_t fp = t23_phive_flag_ptr(m, skel, cur);
            m_st8(m, fp, (uint8_t)(m_ld8(m, fp) & ~2u));
            last = cur;
            break;
        }
        uint32_t fp = t23_phive_flag_ptr(m, skel, cur);
        m_st8(m, fp, (uint8_t)(m_ld8(m, fp) | 8u));
        cur = par;
        if ((m_ld8(m, t23_phive_flag_ptr(m, skel, par)) & 2u) == 0u) {
            last = par;
            break;
        }
    }

    if (last < bone_idx) {
        for (int32_t bi = last + 1; ; bi++) {
            uint32_t fp = t23_phive_flag_ptr(m, skel, bi);
            if ((m_ld8(m, fp) & 8u) != 0u) {
                int32_t par = t23_phive_parent_idx(m, m_ldp32(m, skel + 8u), bi);
                T23PhiveXf pm, bl, out;
                t23_xf_load(m, t23_phive_model_ptr(m, skel, par), &pm);
                t23_xf_load(m, t23_phive_local_ptr(m, skel, bi),  &bl);
                t23_xf_compose(&out, &pm, &bl);
                t23_xf_store(m, t23_phive_model_ptr(m, skel, bi), &out);
                fp = t23_phive_flag_ptr(m, skel, bi);
                m_st8(m, fp, (uint8_t)(m_ld8(m, fp) & ~8u & ~2u));
            }
            if (bi == bone_idx) break;
        }
    }
    return t23_phive_model_ptr(m, skel, bone_idx);
}

ACNH_ALWAYS_INLINE uint32_t t23_phive_get_model_xf(uint8_t *m, uint32_t skel, int32_t bone_idx) {
    if (__builtin_expect((m_ld8(m, t23_phive_flag_ptr(m, skel, bone_idx)) & 2u) == 0u, 1)) {
        return t23_phive_model_ptr(m, skel, bone_idx);
    }
    return t23_phive_get_model_xf_slow(m, skel, bone_idx);
}

static __attribute__((noinline)) uint32_t t23_phive_get_local_xf_slow(uint8_t *m, uint32_t skel, int32_t bone_idx) {
    uint32_t mp  = t23_phive_model_ptr(m, skel, bone_idx);
    int32_t  par = t23_phive_parent_idx(m, m_ldp32(m, skel + 8u), bone_idx);
    uint32_t lp  = t23_phive_local_ptr(m, skel, bone_idx);

    if (par == -1) {
        copy_u32s(m, lp, mp, 7u);
    } else {
        uint32_t old_tx = m_ld32(m, lp + 16u);
        uint32_t old_ty = m_ld32(m, lp + 20u);
        uint32_t old_tz = m_ld32(m, lp + 24u);

        uint32_t par_m = t23_phive_get_model_xf(m, skel, par);
        T23PhiveXf pm, cm, out;
        t23_xf_load(m, par_m, &pm);
        t23_xf_load(m, mp,    &cm);
        t23_xf_inv_compose(m, &out, &pm, &cm);

        uint32_t dst_l = t23_phive_local_ptr(m, skel, bone_idx);
        t23_xf_store(m, dst_l, &out);

        float fx  = out.tx - t23_u32_to_f32(old_tx);
        float sum = ((fx < 0.0f) ? -fx : fx) + 0.0f;
        float fy  = out.ty - t23_u32_to_f32(old_ty);
        sum = sum + ((fy < 0.0f) ? -fy : fy);
        float fz  = out.tz - t23_u32_to_f32(old_tz);
        float l1  = sum + ((fz < 0.0f) ? -fz : fz);
        float thr = m_ldf32(m, 0x041a9980u) * m_ldf32(m, 0x039d6404u);
        if (l1 < thr) {
            uint32_t lp2 = t23_phive_local_ptr(m, skel, bone_idx);
            m_st32(m, lp2 + 16u, old_tx);
            m_st32(m, lp2 + 20u, old_ty);
            m_st32(m, lp2 + 24u, old_tz);
        }
    }

    uint32_t fp = t23_phive_flag_ptr(m, skel, bone_idx);
    m_st8(m, fp, (uint8_t)(m_ld8(m, fp) & ~1u));
    return t23_phive_local_ptr(m, skel, bone_idx);
}

ACNH_ALWAYS_INLINE uint32_t t23_phive_get_local_xf(uint8_t *m, uint32_t skel, int32_t bone_idx) {
    if (__builtin_expect((m_ld8(m, t23_phive_flag_ptr(m, skel, bone_idx)) & 1u) == 0u, 1)) {
        return t23_phive_local_ptr(m, skel, bone_idx);
    }
    return t23_phive_get_local_xf_slow(m, skel, bone_idx);
}

static __attribute__((noinline)) void t23_phive_mark_descendants_dirty(uint8_t *m, uint32_t skel, int32_t bone_idx) {
    int32_t  bone_count = (int32_t)m_ld32(m, m_ldp32(m, skel + 8u) + 8u);
    uint32_t fp0        = t23_phive_flag_ptr(m, skel, bone_idx);
    m_st8(m, fp0, (uint8_t)(m_ld8(m, fp0) | 4u));

    int32_t start = (int32_t)((uint32_t)bone_idx + 1u);
    if (start >= bone_count) return;

    for (int32_t bi = start; bi != bone_count; bi++) {
        int32_t par = t23_phive_parent_idx(m, m_ldp32(m, skel + 8u), bi);
        if (par != -1 && (m_ld8(m, t23_phive_flag_ptr(m, skel, par)) & 4u) != 0u) {
            t23_phive_get_local_xf(m, skel, bi);
            uint32_t fp = t23_phive_flag_ptr(m, skel, bi);
            m_st8(m, fp, (uint8_t)(m_ld8(m, fp) | 4u));
        }
    }

    for (int32_t bi = start; bi != bone_count; bi++) {
        uint32_t fp = t23_phive_flag_ptr(m, skel, bi);
        if ((m_ld8(m, fp) & 4u) != 0u) {
            m_st8(m, fp, 2u);
            m_st8(m, skel + 0x40u, 0u);
        }
    }
}

static inline void t23_phive_set_local_xf(uint8_t *m, uint32_t skel, int32_t bone_idx, const T23PhiveXf *xf) {
    t23_phive_mark_descendants_dirty(m, skel, bone_idx);
    t23_xf_store(m, t23_phive_local_ptr(m, skel, bone_idx), xf);
    m_st8(m, t23_phive_flag_ptr(m, skel, bone_idx), 2u);
    m_st8(m, skel + 0x40u, 0u);
}

ACNH_HOT void hle_game_02f518b0(Cpu *c) {
    uint8_t *m     = c->mem;
    uint32_t self  = (uint32_t)c->x[0];
    uint32_t q1_va = (uint32_t)c->x[1];
    uint32_t q2_va = (uint32_t)c->x[2];

    if (m_ldp32(m, self + 0x18u) == 0u) return;
    uint32_t count = m_ld32(m, self + 0x70u);
    if (count == 0u) return;

    uint32_t cur = m_ldp32(m, self + 0x78u) + 0x32u;
    float    eps = m_ldf32(m, 0x039d6484u);

    do {
        uint32_t skel     = m_ldp32(m, self + 0x18u);
        int32_t  bone_idx = (int32_t)(int16_t)m_ld16(m, cur);
        uint32_t m_xf_va  = t23_phive_get_model_xf(m, skel, bone_idx);

        // Load quaternions
        float s5  = m_ldf32(m, cur - 0x22u);
        float s16 = m_ldf32(m, cur - 0x1eu);
        float s17 = m_ldf32(m, cur - 0x1au);
        float s4  = m_ldf32(m, cur - 0x16u);

        float s6  = m_ldf32(m, q1_va + 0x00u);
        float s7  = m_ldf32(m, q1_va + 0x04u);
        float s2  = m_ldf32(m, q1_va + 0x08u);
        float s3  = m_ldf32(m, q1_va + 0x0cu);

        float m0  = m_ldf32(m, m_xf_va + 0x00u); // s0
        float m1  = m_ldf32(m, m_xf_va + 0x04u); // s1
        float m2  = m_ldf32(m, m_xf_va + 0x08u); // s3 (reloaded)
        float m3  = m_ldf32(m, m_xf_va + 0x0cu); // s2 (reloaded)

        // Step 1: qa = q1 * q_ent (exact ARM64 association order)
        float qa_w = (((s3 * s4) - (s6 * s5)) - (s7 * s16)) - (s2 * s17);
        float qa_x = (((s4 * s6) + (s3 * s5)) + (s7 * s17)) - (s16 * s2);
        float qa_y = (s5 * s2) + ((s4 * s7) + ((s3 * s16) - (s6 * s17)));
        float qa_z = (s4 * s2) + (((s6 * s16) + (s3 * s17)) - (s5 * s7));

        // Norm^2 of m_q (exact ARM64 association order)
        float norm2 = (m2 * m2) + ((m1 * m1) + ((m0 * m0) + (m3 * m3)));

        // Step 2: qb = qa * q2 (exact ARM64 association order)
        float q2x = m_ldf32(m, q2_va + 0x00u); // s21
        float q2y = m_ldf32(m, q2_va + 0x04u); // s22
        float q2z = m_ldf32(m, q2_va + 0x08u); // s18
        float q2w = m_ldf32(m, q2_va + 0x0cu); // s20

        float qb_w = (((qa_w * q2w) - (qa_x * q2x)) - (qa_y * q2y)) - (qa_z * q2z);
        float qb_x = (((qa_x * q2w) + (qa_w * q2x)) + (qa_y * q2z)) - (qa_z * q2y);
        float qb_y = (qa_z * q2x) + ((qa_y * q2w) + ((qa_w * q2y) - (qa_x * q2z)));
        float qb_z = (qa_z * q2w) + (((qa_x * q2y) + (qa_w * q2z)) - (qa_y * q2x));

        // Step 3: normalize m_q if norm2 > eps
        float iw = m3, ix = m0, iy = m1, iz = m2;
        if (norm2 > eps) {
            float inv = 1.0f / norm2;
            iw = m3 * inv;
            ix = m0 * inv;
            iy = m1 * inv;
            iz = m2 * inv;
        }

        // Step 4: qc = qb * conj(inv_m_q)
        float qc_w = (((qb_w * iw) + (qb_x * ix)) + (qb_y * iy)) + (qb_z * iz);
        float qc_x = (((qb_x * iw) - (qb_w * ix)) - (qb_z * iy)) + (qb_y * iz);
        float qc_y = (((qb_y * iw) + (qb_z * ix)) - (qb_w * iy)) - (qb_x * iz);
        float qc_z = (((qb_z * iw) - (qb_y * ix)) + (qb_x * iy)) - (qb_w * iz);

        // Step 5: qd = m_q * qc
        float qd[4];
        qd[0] = ((m2 * qc_y) + ((m3 * qc_x) + (m0 * qc_w))) - (m1 * qc_z);
        qd[1] = (m0 * qc_z)  + ((m3 * qc_y) + ((m1 * qc_w) - (m2 * qc_x)));
        qd[2] = (m3 * qc_z)  + (((m1 * qc_x) + (m2 * qc_w)) - (m0 * qc_y));
        qd[3] = (((m3 * qc_w) - (m0 * qc_x)) - (m1 * qc_y)) - (m2 * qc_z);

        // Step 6: get local xf, multiply local_q *= qd (inlined 0x02f46b30), set local xf
        uint32_t l_xf_va = t23_phive_get_local_xf(m, m_ldp32(m, self + 0x18u), bone_idx);
        T23PhiveXf lxf;
        t23_xf_load(m, l_xf_va, &lxf);

        float lq[4] = { lxf.qx, lxf.qy, lxf.qz, lxf.qw };
        float oq[4];
        t23_quat_mul(oq, lq, qd);
        lxf.qx = oq[0];
        lxf.qy = oq[1];
        lxf.qz = oq[2];
        lxf.qw = oq[3];

        t23_phive_set_local_xf(m, m_ldp32(m, self + 0x18u), bone_idx, &lxf);

        cur += 0x40u;
    } while (--count != 0u);
}

// ============================================================================
// 9. 0x03097320: hclWorld::step 2-insn wrapper (add x2, x0, #0x18; b 0x03097330)
// ============================================================================

ACNH_HOT void hle_game_03097320(Cpu *c) {
    c->x[2] = c->x[0] + 0x18ull;
#ifdef GAME_HOT_HLE_STANDALONE
    t23_call(c, 0x03097330ull, c->x[30]);
#else
    hle_game_03097330(c);
#endif
}

// ============================================================================
// 10. 0x02f69bf0: PhiveCloth wind state update (188 insns, 0-ULP)
//     Inlines 0x029aa0e0 (Xorshift128), 0x02f5df70 (world matrix getter), 0x02a01070,
//     fast sead TLS lookup (0x0320e5c0), and direct powf (0x0320ec70).
// ============================================================================

ACNH_HOT void hle_game_02f69bf0(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t self    = (uint32_t)c->x[0];
    uint32_t went    = (uint32_t)c->x[1];
    uint32_t vel_a   = (uint32_t)c->x[2];
    uint32_t vel_b   = (uint32_t)c->x[3];
    uint32_t owner   = (uint32_t)c->x[4];
    uint32_t flag_w5 = (uint32_t)c->x[5];
    float    dt      = t23_v_get_f32(c, 0u);

    if (went == 0u) {
        m_st8(m, self + 0x10u, 0u);
        return;
    }

    m_st64(m, self + 0x50u, (uint64_t)owner);
    m_st64(m, self + 0x58u, (uint64_t)went);
    m_st8(m, self + 0x10u, 1u);

    float s11 = m_ldf32(m, went + 0xe0u);
    float s9  = m_ldf32(m, went + 0xc0u);

    float vx = m_ldf32(m, vel_a + 0u) + m_ldf32(m, vel_b + 0u);
    float vy = m_ldf32(m, vel_a + 4u) + m_ldf32(m, vel_b + 4u);
    float vz = m_ldf32(m, vel_a + 8u) + m_ldf32(m, vel_b + 8u);

    float vlen = t23_arm_fsqrt_f32(c, ((vx * vx) + (vy * vy)) + (vz * vz), 0x02f69c84ull);
    float vinv = 1.0f / vlen;
    float nx   = !(vlen > 0.0f) ? vx : (vx * vinv);
    float ny   = !(vlen > 0.0f) ? vy : (vy * vinv);
    float nz   = !(vlen > 0.0f) ? vz : (vz * vinv);

    m_stf32(m, self + 0x34u, nx);
    m_stf32(m, self + 0x38u, ny);
    m_stf32(m, self + 0x3cu, nz);
    m_stf32(m, self + 0x40u, vlen);

    float vd   = vlen * dt;
    float tmp  = (vd + vd) + m_ldf32(m, 0x039d5e88u); // 0.1f
    float cmin = t23_fmin(tmp, 1.0f);
    float s15  = (tmp < 0.0f) ? 0.0f : cmin;

    // Fetch thread-local sead::Random via TLS slot at *(u32*)*(u64*)0x042d2b68
    uint32_t tls_slot = m_ld32(m, m_ldp32(m, 0x042d2b68u));
    uint32_t rng_va;
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = (uint64_t)tls_slot;
    t23_call(c, 0x0320e5c0ull, 0x02f69ce8ull);
    rng_va = (uint32_t)c->x[0];
#else
    uint32_t tp = m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u);
    rng_va = (uint32_t)m_ld64(m, tp + 0x80u + (tls_slot << 3));
#endif

    // Inlined 0x029aa0e0: sead::Random::getU32 (Xorshift128)
    uint32_t r0 = m_ld32(m, rng_va + 0u);
    uint32_t r1 = m_ld32(m, rng_va + 4u);
    uint32_t r2 = m_ld32(m, rng_va + 8u);
    uint32_t r3 = m_ld32(m, rng_va + 12u);
    uint32_t rt = r0 ^ (r0 << 11);
    rt ^= (rt >> 8);
    rt ^= r3 ^ (r3 >> 19);
    m_st32(m, rng_va + 0u,  r1);
    m_st32(m, rng_va + 4u,  r2);
    m_st32(m, rng_va + 8u,  r3);
    m_st32(m, rng_va + 12u, rt);

    float rf = t23_u32_to_f32(0x3f800000u | ((rt >> 9) & 0x7fffffu));
    float u  = rf + (-1.0f);
    u = u + u;
    u = u + (-1.0f);
    u = u + 1.0f;

    uint32_t p44 = m_ld32(m, self + 0x44u);
    uint32_t p48 = m_ld32(m, self + 0x48u);
    float s12_e  = m_ldf32(m, went + 0x188u);

    uint32_t d44 = t23_arm_fcvtzu_frac32(((s11 * dt) * s15) * u);
    uint32_t d48 = t23_arm_fcvtzu_frac32((s12_e * dt) * u);
    uint32_t new_p48 = p48 + d48;
    m_st32(m, self + 0x44u, p44 + d44);
    m_st32(m, self + 0x48u, new_p48);
    m_stf32(m, self + 0x20u, s9);

    float wx   = m_ldf32(m, went + 0x140u);
    float wy   = m_ldf32(m, went + 0x144u);
    float wz   = m_ldf32(m, went + 0x148u);
    float wlen = t23_arm_fsqrt_f32(c, ((wx * wx) + (wy * wy)) + (wz * wz), 0x02f69d94ull);
    flag_w5 &= 1u;

    if (wlen > 0.0f) {
        float winv = 1.0f / wlen;
        wx *= winv;
        wy *= winv;
        wz *= winv;
    }

    float wmag = 0.0f;
    if (wlen != 0.0f) {
        float w168  = m_ldf32(m, went + 0x168u);
        float wmin  = t23_fmin(w168, 1.0f);
        float wclmp = (w168 < 0.0f) ? 0.0f : wmin;
        float blend = (1.0f - wclmp) + (s15 * wclmp);
        float base_mag = wlen * blend;

        uint32_t lut_base = m_ldp32(m, 0x042d1428u);
        uint32_t lut_off  = (new_p48 >> 20) & 0xff0u;
        uint32_t frac_u   = new_p48 & 0xffffffu;
        float    lv0      = m_ldf32(m, lut_base + lut_off + 0u);
        float    lv1      = m_ldf32(m, lut_base + lut_off + 4u);
        float    k_frac   = m_ldf32(m, 0x039d5c7cu); // 2^-24
        float    lv       = lv0 + ((lv1 * (float)frac_u) * k_frac);
        float    lv_pos   = t23_fmax(lv, 0.0f);

        float pval = t23_pow_f32(c, lv_pos, 8.0f, 0x02f69e20ull);
        wmag = pval * base_mag;

        if (wmag != 0.0f) {
            // Inlined 0x02f5df70(owner, sp_mat)
            float m00, m01, m02, m10, m11, m12, m20, m21, m22;
            uint32_t p50 = m_ldp32(m, owner + 0x50u);
            uint32_t p28 = (p50 != 0u) ? m_ldp32(m, p50 + 0x28u) : 0u;
            if (p28 != 0u) {
                uint64_t saved_sp = c->sp;
                uint32_t sp_mat   = (uint32_t)(saved_sp - 0x40ull);
                c->sp = (uint64_t)sp_mat;
                uint32_t vobj = m_ldp32(m, m_ldp32(m, m_ldp32(m, p28 + 0x38u)));
                uint64_t vfn  = m_ld64(m, m_ldp32(m, vobj) + 0x70u);
                c->x[0] = (uint64_t)vobj;
                c->x[1] = (uint64_t)sp_mat;
                c->x[2] = 0ull;
                t23_call(c, vfn, 0x02f5dfa4ull);
                m00 = m_ldf32(m, sp_mat + 0x00u); m01 = m_ldf32(m, sp_mat + 0x04u); m02 = m_ldf32(m, sp_mat + 0x08u);
                m10 = m_ldf32(m, sp_mat + 0x10u); m11 = m_ldf32(m, sp_mat + 0x14u); m12 = m_ldf32(m, sp_mat + 0x18u);
                m20 = m_ldf32(m, sp_mat + 0x20u); m21 = m_ldf32(m, sp_mat + 0x24u); m22 = m_ldf32(m, sp_mat + 0x28u);
                c->sp = saved_sp;
            } else {
                m00 = m_ldf32(m, 0x039d5680u); m01 = m_ldf32(m, 0x039d5684u); m02 = m_ldf32(m, 0x039d5688u);
                m10 = m_ldf32(m, 0x039d59a0u); m11 = m_ldf32(m, 0x039d59a4u); m12 = m_ldf32(m, 0x039d59a8u);
                m20 = m_ldf32(m, 0x039d50f0u); m21 = m_ldf32(m, 0x039d50f4u); m22 = m_ldf32(m, 0x039d50f8u);
            }
            float rwx = ((wx * m00) + (wy * m01)) + (wz * m02);
            float rwy = ((wx * m10) + (wy * m11)) + (wz * m12);
            float rwz = ((wx * m20) + (wy * m21)) + (wz * m22);
            wx = rwx; wy = rwy; wz = rwz;
        }
    }

    m_stf32(m, self + 0x24u, wx * wmag);
    m_stf32(m, self + 0x28u, wy * wmag);
    m_stf32(m, self + 0x2cu, wz * wmag);

    // Inlined 0x02a01070(1.0f): *(float*)0x041a9980 * 1.0f
    float k_glob = m_ldf32(m, 0x041a9980u) * 1.0f;
    m_stf32(m, self + 0x30u, (s9 * (wmag * dt)) * k_glob);
    m_st8(m, self + 0x11u, (uint8_t)flag_w5);
}

// ============================================================================
// Registration table
// ============================================================================

static const GameHotHleEntry g_game_hot_hle_t23_phive_table[] = {
    { 0x02f5ec70u, hle_game_02f5ec70, "game_02f5ec70_phive_cloth_step" },
    { 0x02f5edb0u, hle_game_02f5edb0, "game_02f5edb0_phive_cloth_prestep" },
    { 0x02f5f360u, hle_game_02f5f360, "game_02f5f360_phive_cloth_couple_copy" },
    { 0x02f5f500u, hle_game_02f5f500, "game_02f5f500_phive_cloth_sim_step" },
    { 0x03097320u, hle_game_03097320, "game_03097320_hcl_world_step_wrap" },
    { 0x02f41180u, hle_game_02f41180, "game_02f41180_phive_event_tracks" },
    { 0x02f25930u, hle_game_02f25930, "game_02f25930_phive_root_motion" },
    { 0x02f831a0u, hle_game_02f831a0, "game_02f831a0_hk_mat33_to_quat" },
    { 0x02f518b0u, hle_game_02f518b0, "game_02f518b0_phive_bone_quat_apply" },
    { 0x02f69bf0u, hle_game_02f69bf0, "game_02f69bf0_phive_cloth_wind_update" },
};

const GameHotHleEntry *game_hot_hle_t23_phive_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t23_phive_table) /
                                sizeof(g_game_hot_hle_t23_phive_table[0]));
    }
    return g_game_hot_hle_t23_phive_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t23_phive_register(void) {
    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t23_phive_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
