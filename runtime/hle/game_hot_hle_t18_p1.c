// Native C HLE implementations of Tier-18 (Wave 24) ACNH v1.0.0 Phase-1 & Dense Island hotspots
// (100% disjoint from t17_cloth, t18_phive, and t19_p1 — ZERO duplicate overrides or symbols!):
//
//   1. 0x0101cbd0: Angle32::rotateVec3Y(angle_ptr, inout_vec3)              [COLD main_p0, 62 insns, pure leaf]
//   2. 0x0101c9d0: Angle32::chase(angle_ptr, target, max_step, min_step, r) [24 insns, pure leaf, callee of 01bf66a0]
//   3. 0x010582a0: ActorBase::checkDerivedRuntimeTypeInfo(rtti)             [COLD main_p0, 104 insns, 3x ldarb/isync]
//   4. 0x0118b470: FieldMap::getHeightWrapper(pos, out_attr)                [16 insns, direct C -> hle_game_01157270]
//   5. 0x01158620: FieldCollisionCtx::initAndSampleHeight(ctx, pos)         [2.2-5.3% WAIT, COLD main_p0, 24 insns]
//   6. 0x0115e120: FieldCollisionMgr::checkCollision(mgr, ctx)              [0.5% self + 5-9% WAIT, COLD main_p0, 56 insns]
//   7. 0x017bd740: FieldUtl::snapPosToGround(pos)                           [0.7% self, COLD main_p2, 44 insns, direct 017bccf0]
//   8. 0x017c1d20: FieldUtl::checkCircleWaterOrCliff(pos, flag, radius)     [0.6% self, COLD main_p2, 88 insns, 8-dir leaf]
//   9. 0x015425f0: FieldUnit::updateRenderCache(this)                       [1.5% self, 24 insns, direct hle_game_015397c0]
//  10. 0x01bf66a0: NpcActionComp::calcPhase1(this)                          [0.71 ms/f #4 [p1prof], COLD main_p3, 104 insns]
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// FP contraction is disabled so separate ARM64 fmul+fadd/fsub stay 0-ULP bit-exact.
// ZERO lwarx/stwcx. or __thread emitted in this TU.
// All callee-saved guest registers (x[19]..x[29], x[30], d[8]..d[15], sp) are strictly preserved.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "game_hot_hle_t14_wait.h"
#include "rt.h"
extern void hle_sead_cs_lock(Cpu *c);
extern void hle_sead_cs_unlock(Cpu *c);
extern int  t19_field_rw_read_lock(Cpu *c, uint32_t cs_va);
extern void t19_field_rw_read_unlock(Cpu *c, uint32_t cs_va, int mode);
extern void hle_game_01157270(Cpu *c);
extern void hle_game_017bccf0(Cpu *c);
extern void hle_game_01069670(Cpu *c);
// Wave J T44 direct C call target (weak fallback guarantees zero undefined weak relocs if linked alone).
__attribute__((weak)) void hle_game_0115bbf0(Cpu *c) {
    c->pc = 0x0115bbf0ull;
    rt_dispatch(c);
}
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
#ifndef ACNH_ALWAYS_INLINE
#define ACNH_ALWAYS_INLINE static inline __attribute__((always_inline))
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Common endian-safe memory, float, vector, and dispatch helpers
// ============================================================================

ACNH_ALWAYS_INLINE uint8_t  m_ld8(const uint8_t *m, uint32_t a)   { return le_ld8(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ld32(const uint8_t *m, uint32_t a)  { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE uint64_t m_ld64(const uint8_t *m, uint32_t a)  { return le_ld64(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ldp32(const uint8_t *m, uint32_t a) { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE float    m_ldf32(const uint8_t *m, uint32_t a) { return le_ldf32(m + a); }

ACNH_ALWAYS_INLINE void m_st8(uint8_t *m, uint32_t a, uint8_t v)   { le_st8(m + a, v); }
ACNH_ALWAYS_INLINE void m_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32(m + a, v); }
ACNH_ALWAYS_INLINE void m_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64(m + a, v); }
ACNH_ALWAYS_INLINE void m_stf32(uint8_t *m, uint32_t a, float v)   { le_stf32(m + a, v); }

ACNH_ALWAYS_INLINE float v_get_f32(const Cpu *c, uint32_t reg) {
    return le_ldf32(c->v[reg].b);
}

ACNH_ALWAYS_INLINE void v_set_f32_zero_hi(Cpu *c, uint32_t reg, float v) {
    uint8_t *dst = c->v[reg].b;
    le_stf32(dst, v);
    *(acnh_u32u *)(dst + 4) = 0u;
    *(acnh_u64u *)(dst + 8) = 0ull;
}

// Exact ARM64 `fcvtzs wD, sN` semantics (NaN -> 0, saturate to [INT32_MIN, INT32_MAX]).
ACNH_ALWAYS_INLINE int32_t arm64_fcvtzs_s32(float x) {
    if (__builtin_expect(!(x == x), 0)) {
        return 0;
    }
    if (__builtin_expect(x >= 2147483648.0f, 0)) {
        return 2147483647;
    }
    if (__builtin_expect(x <= -2147483648.0f, 0)) {
        return (-2147483647 - 1);
    }
    return (int32_t)x;
}

static __attribute__((noinline)) void t18_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

ACNH_ALWAYS_INLINE void t18_sead_cs_lock(Cpu *c, uint32_t cs_va, uint64_t ret_lr) {
    c->x[0] = (uint64_t)cs_va;
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    hle_sead_cs_lock(c);
#else
    t18_call(c, 0x029a2a80ull, ret_lr);
#endif
}

ACNH_ALWAYS_INLINE void t18_sead_cs_unlock(Cpu *c, uint32_t cs_va, uint64_t ret_lr) {
    c->x[0] = (uint64_t)cs_va;
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    hle_sead_cs_unlock(c);
#else
    t18_call(c, 0x029a2a90ull, ret_lr);
#endif
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t18_direct_call(Cpu *c, void (*fn)(Cpu *), uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}
#endif

ACNH_ALWAYS_INLINE float t18_call_01157270(Cpu *c, uint32_t mgr, uint32_t pos,
                                           uint32_t out_attr, uint64_t ret_lr) {
    c->x[0] = (uint64_t)mgr;
    c->x[1] = (uint64_t)pos;
    c->x[2] = (uint64_t)out_attr;
#ifndef GAME_HOT_HLE_STANDALONE
    t18_direct_call(c, hle_game_01157270, ret_lr);
#else
    t18_call(c, 0x01157270ull, ret_lr);
#endif
    return v_get_f32(c, 0);
}

ACNH_ALWAYS_INLINE float t18_call_017bccf0(Cpu *c, uint32_t pos, uint32_t out_attr,
                                           uint32_t flag, float offset, uint64_t ret_lr) {
    c->x[0] = (uint64_t)pos;
    c->x[1] = (uint64_t)out_attr;
    c->x[2] = (uint64_t)flag;
    v_set_f32_zero_hi(c, 0, offset);
#ifndef GAME_HOT_HLE_STANDALONE
    t18_direct_call(c, hle_game_017bccf0, ret_lr);
#else
    t18_call(c, 0x017bccf0ull, ret_lr);
#endif
    return v_get_f32(c, 0);
}

ACNH_ALWAYS_INLINE void t18_call_015397c0(Cpu *c, uint32_t arg0, uint64_t ret_lr) {
    c->x[0] = (uint64_t)arg0;
#ifndef GAME_HOT_HLE_STANDALONE
    t18_direct_call(c, hle_game_015397c0, ret_lr);
#else
    t18_call(c, 0x015397c0ull, ret_lr);
#endif
}

ACNH_ALWAYS_INLINE void t18_call_01069670(Cpu *c, uint32_t self, uint64_t ret_lr) {
    c->x[0] = (uint64_t)self;
#ifndef GAME_HOT_HLE_STANDALONE
    t18_direct_call(c, hle_game_01069670, ret_lr);
#else
    t18_call(c, 0x01069670ull, ret_lr);
#endif
}

// ============================================================================
// Shared pure math helpers (UnitPos::fromWorldPos & Angle32::sinCos)
// ============================================================================

ACNH_ALWAYS_INLINE void helper_angle_dir_xz(const uint8_t *m, uint32_t angle_val,
                                            float scale, float *out_x, float *out_z) {
    uint32_t tbl_base = m_ldp32(m, 0x042d1428u);
    float    inv24    = m_ldf32(m, 0x039d5c7cu); // 2^-24 (0x33800000)
    float    frac     = (float)(angle_val & 0x00ffffffu) * inv24;
    uint32_t entry    = tbl_base + ((angle_val >> 20) & 0xff0u);

    float sin_b = m_ldf32(m, entry);
    float sin_d = m_ldf32(m, entry + 4u);
    float cos_b = m_ldf32(m, entry + 8u);
    float cos_d = m_ldf32(m, entry + 12u);

    float cos_v = cos_b + frac * cos_d;
    float sin_v = sin_b + sin_d * frac;

    *out_x = sin_v * scale;
    *out_z = cos_v * scale;
}

ACNH_ALWAYS_INLINE void helper_unitpos_coords(float wx, float wz, int32_t *out_gx, int32_t *out_gz) {
    int32_t ix = arm64_fcvtzs_s32(wx);
    int32_t gx = arm64_fcvtzs_s32((float)ix / 5.0f);
    if (wx < 0.0f) {
        gx -= 1;
    }
    int32_t iz = arm64_fcvtzs_s32(wz);
    int32_t gz = arm64_fcvtzs_s32((float)iz / 5.0f);
    if (wz < 0.0f) {
        gz -= 1;
    }
    *out_gx = gx;
    *out_gz = gz;
}

// ============================================================================
// 1. 0x0101cbd0: Angle32::rotateVec3Y(angle_ptr, inout_vec3) (62 insns, pure leaf)
//    Rotates inout_vec3 by Y-axis quaternion (0, sin(angle/2), 0, cos(angle/2)).
//    Exact ARM64 instruction sequence preserved for 0-ULP / signed-zero identity.
// ============================================================================

ACNH_HOT void hle_game_0101cbd0(Cpu *c) {
    uint64_t vec_va = c->x[1];
    if (__builtin_expect(vec_va == 0ull, 0)) {
        return;
    }
    uint8_t *m = c->mem;
    uint32_t w8 = m_ld32(m, (uint32_t)c->x[0]);
    uint32_t w9 = (w8 >> 1) & 0x00ffffffu;
    float s0 = (float)w9;
    float s1 = m_ldf32(m, 0x039d5c7cu); // 2^-24
    uint32_t tbl_base = m_ldp32(m, 0x042d1428u);
    uint32_t entry = tbl_base + ((w8 >> 21) & 0x7f0u);

    float s2  = 0.0f;
    float s6  = m_ldf32(m, entry);
    float s7  = m_ldf32(m, entry + 4u);
    s0        = s0 * s1;
    float s16 = m_ldf32(m, entry + 8u);
    float s17 = m_ldf32(m, entry + 12u);
    s1        = s7 * s0;
    s0        = s0 * s17;
    s0        = s16 + s0;
    s1        = s6 + s1;

    uint32_t vptr = (uint32_t)vec_va;
    float s4  = m_ldf32(m, vptr);
    float s5  = m_ldf32(m, vptr + 4u);
    s2        = s1 * s2;
    s6        = s1 + s1;
    s0        = s0 + s0;
    s7        = s1 * s6;
    s16       = s2 + s2;
    float s3  = 1.0f;
    s6        = s6 * s2;
    s17       = s2 * s16;
    s2        = s0 * s2;
    s0        = s1 * s0;
    s1        = s1 * s16;
    s16       = s3 - s7;
    float s19 = s2 + s1;
    s3        = s3 - s17;
    s16       = s16 - s17;
    s1        = s1 - s2;
    float s18 = s6 - s2;
    s6        = s2 + s6;
    s2        = s0 + s17;
    s0        = s17 - s0;
    s17       = s3 - s17;
    s3        = s3 - s7;
    s7        = m_ldf32(m, vptr + 8u);

    s16       = s4 * s16;
    s1        = s5 * s1;
    s19       = s4 * s19;
    float s25 = s5 * s17;
    float s23 = s7 * s2;
    s1        = s16 + s1;
    s18       = s7 * s18;
    float s21 = s5 * s6;
    s1        = s23 + s1;
    s2        = s19 + s25;
    s0        = s4 * s0;
    s0        = s21 + s0;
    m_stf32(m, vptr, s1);
    s1        = s18 + s2;
    m_stf32(m, vptr + 4u, s1);
    s1        = s7 * s3;
    s0        = s0 + s1;
    m_stf32(m, vptr + 8u, s0);
}

// ============================================================================
// 2. 0x0101c9d0: Angle32::chase(angle_ptr, target, max_step, min_step, rate_s0) (24 insns)
//    Pure leaf angle interpolation with min/max step clamping.
// ============================================================================

ACNH_ALWAYS_INLINE uint32_t helper_0101c9d0(uint8_t *m, uint32_t ang_ptr,
                                            uint32_t target, uint32_t max_step,
                                            uint32_t min_step, float rate) {
    uint32_t cur    = m_ld32(m, ang_ptr);
    int32_t  diff   = (int32_t)(target - cur);
    int32_t  s_min  = (int32_t)min_step;
    int32_t  neg_mn = (int32_t)(0u - min_step);

    if (diff < s_min && diff > neg_mn) {
        m_st32(m, ang_ptr, target);
        return 1u;
    }

    int32_t step = arm64_fcvtzs_s32((float)diff * rate);
    int32_t hi   = (step > 0) ? (int32_t)max_step : neg_mn;
    int32_t lo   = (step > 0) ? s_min : (int32_t)(0u - max_step);

    int32_t clamped = (hi < step) ? hi : step;
    if (lo > step) {
        clamped = lo;
    }
    uint32_t next = (uint32_t)clamped + cur;
    m_st32(m, ang_ptr, next);
    return (next == target) ? 1u : 0u;
}

ACNH_HOT void hle_game_0101c9d0(Cpu *c) {
    c->x[0] = (uint64_t)helper_0101c9d0(
        c->mem,
        (uint32_t)c->x[0],
        (uint32_t)c->x[1],
        (uint32_t)c->x[2],
        (uint32_t)c->x[3],
        v_get_f32(c, 0)
    );
}

// ============================================================================
// 3. 0x010582a0: ActorBase::checkDerivedRuntimeTypeInfo(rtti) (104 insns)
//    Eliminates 3x COLD ldarb/isync pipeline flushes on every actor RTTI check.
// ============================================================================

static __attribute__((noinline)) void t18_init_rtti_guard(
    Cpu *c, uint32_t guard_got, uint32_t obj_got, uint32_t vtbl_got,
    uint64_t acq_lr, uint64_t rel_lr)
{
    uint8_t *m = c->mem;
    c->x[0] = m_ld64(m, guard_got);
    t18_call(c, 0x0320e3e0ull, acq_lr); // __cxa_guard_acquire
    if ((uint32_t)c->x[0] != 0u) {
        uint64_t vtbl = m_ld64(m, vtbl_got) + 0x10ull;
        uint32_t obj  = m_ldp32(m, obj_got);
        m_st64(m, obj, vtbl);
        c->x[0] = m_ld64(m, guard_got);
        t18_call(c, 0x0320e3f0ull, rel_lr); // __cxa_guard_release
    }
}

ACNH_HOT void hle_game_010582a0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint64_t rtti = c->x[0];

    uint32_t g1 = m_ldp32(m, 0x042d2438u);
    if (__builtin_expect((m_ld8(m, g1) & 1u) == 0u, 0)) {
        t18_init_rtti_guard(c, 0x042d2438u, 0x042d2440u, 0x042d1860u, 0x0105832cull, 0x0105835cull);
    }
    if (rtti == m_ld64(m, 0x042d2440u)) {
        c->x[0] = 1ull;
        return;
    }

    uint32_t g2 = m_ldp32(m, 0x042d1868u);
    if (__builtin_expect((m_ld8(m, g2) & 1u) == 0u, 0)) {
        t18_init_rtti_guard(c, 0x042d1868u, 0x042d1870u, 0x042d1888u, 0x01058394ull, 0x010583c4ull);
    }
    if (rtti == m_ld64(m, 0x042d1870u)) {
        c->x[0] = 1ull;
        return;
    }

    uint32_t g3 = m_ldp32(m, 0x042d1878u);
    if (__builtin_expect((m_ld8(m, g3) & 1u) == 0u, 0)) {
        t18_init_rtti_guard(c, 0x042d1878u, 0x042d1880u, 0x042d0520u, 0x010583fcull, 0x0105842cull);
    }
    c->x[0] = (rtti == m_ld64(m, 0x042d1880u)) ? 1ull : 0ull;
}

// ============================================================================
// 4. 0x0118b470: FieldMap::getHeightWrapper(pos, out_attr) (16 insns)
//    Direct C wrapper to hle_game_01157270 (called by 0x01158620, 0x0115f290, 0x0115eb20).
// ============================================================================

ACNH_ALWAYS_INLINE float helper_0118b470(Cpu *c, uint32_t pos, uint32_t out_attr, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t fm = m_ldp32(m, m_ldp32(m, 0x042d0de8u));
    if (__builtin_expect(fm == 0u || m_ldp32(m, fm + 0xa0u) == 0u || m_ld8(m, fm + 0xf60u) != 0u, 0)) {
        return m_ldf32(m, m_ldp32(m, 0x042d6d70u));
    }
    return t18_call_01157270(c, fm + 0x28u, pos, out_attr, ret_lr);
}

ACNH_HOT void hle_game_0118b470(Cpu *c) {
    float h = helper_0118b470(c, (uint32_t)c->x[0], (uint32_t)c->x[1], c->x[30]);
    v_set_f32_zero_hi(c, 0, h);
}

// ============================================================================
// 5. 0x01158620: FieldCollisionCtx::initAndSampleHeight(ctx, pos) (24 insns)
//    2.2-5.3% worker WAIT! Copies pos into ctx+8..16, calls 0x0118b470 -> 0x01157270,
//    and clamps ctx+0xc against ctx+0x4cbc (ctx+8 + 0x4cb4).
// ============================================================================

ACNH_HOT void hle_game_01158620(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t ctx = (uint32_t)c->x[0];
    uint32_t pos = (uint32_t)c->x[1];

    uint32_t dst = ctx + 8u;
    m_st32(m, dst,      m_ld32(m, pos));
    m_st32(m, dst + 4u, m_ld32(m, pos + 4u));
    m_st32(m, dst + 8u, m_ld32(m, pos + 8u));

    float h = helper_0118b470(c, dst, 0u, 0x01158658ull);
    float s1 = m_ldf32(m, dst + 0x4cb4u);
    // ARM64 `fcmp s1, s0; b.pl skip; str s0, [ctx+0xc]`: store iff ordered `s1 < h`.
    if (s1 < h) {
        m_stf32(m, ctx + 0xcu, h);
    }
}

// ============================================================================
// 6. 0x0115e120: FieldCollisionMgr::checkCollision(mgr, ctx) (56 insns)
//    0.5% self + 5-9% worker WAIT! Direct C lock/unlock, inlines 0x01170fd0,
//    skips 0x01170fa0 no-op virtual, preserves exact x0 handoff to post-passes.
// ============================================================================

ACNH_HOT void hle_game_0115e120(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t mgr = (uint32_t)c->x[0];
    uint32_t ctx = (uint32_t)c->x[1];

    uint32_t cs_va = mgr + 8u;
#ifndef GAME_HOT_HLE_STANDALONE
    int rw_mode = t19_field_rw_read_lock(c, cs_va);
#else
    t18_sead_cs_lock(c, cs_va, 0x0115e14cull);
#endif

    uint32_t node     = m_ldp32(m, mgr + 0x50u);
    uint32_t sentinel = mgr + 0x48u;

    if (node != sentinel) {
        uint32_t list_off    = m_ld32(m, mgr + 0x5cu);
        uint32_t filter_base = ctx + 0x4c9cu;
        uint32_t end_obj     = sentinel - list_off;
        uint32_t obj         = node - list_off;

        do {
            // Inlined 0x01170fd0(obj, m_ld32(m, filter_base + 4u))
            uint32_t obj_mask = m_ld32(m, obj + 0x1cu);
            uint32_t req_mask = m_ld32(m, filter_base + 4u);
            if (obj_mask == 0u || (obj_mask & req_mask) != 0u) {
                uint32_t skip_id = m_ld32(m, filter_base);
                uint32_t obj_id  = m_ld32(m, obj + 0x18u);
                if (obj_id != skip_id) {
                    uint32_t vtbl = m_ldp32(m, obj);
                    uint64_t fn   = m_ld64(m, vtbl + 0x48u);
                    if (__builtin_expect(fn != 0x01170fa0ull, 1)) {
                        c->x[0] = (uint64_t)obj;
                        c->x[1] = (uint64_t)ctx;
                        t18_call(c, fn, 0x0115e1a8ull);
                    }
                }
            }
            uint32_t next_node = m_ldp32(m, obj + list_off + 8u);
            obj = next_node - list_off;
        } while (obj != end_obj);
    }

#ifndef GAME_HOT_HLE_STANDALONE
    t19_field_rw_read_unlock(c, cs_va, rw_mode);
#else
    t18_sead_cs_unlock(c, cs_va, 0x0115e1c4ull);
#endif

    c->x[0] = (uint64_t)mgr;
    c->x[1] = (uint64_t)ctx;
#ifndef GAME_HOT_HLE_STANDALONE
    t18_direct_call(c, hle_game_0115bbf0, 0x0115e1d0ull);
#else
    t18_call(c, 0x0115bbf0ull, 0x0115e1d0ull);
#endif

    c->x[1] = (uint64_t)ctx;
    t18_call(c, 0x0115cde0ull, 0x0115e1d8ull);

    c->x[1] = (uint64_t)ctx;
    t18_call(c, 0x0115cf80ull, c->x[30]);
}

// ============================================================================
// 7. 0x017bd740: FieldUtl::snapPosToGround(pos) (44 insns, 0.7% self, COLD main_p2)
//    Inlines UnitPos::fromWorldPos, odd-floor-to-even, UnitPos::toWorldCenter,
//    and calls hle_game_017bccf0 directly in C. Returns Vec3 in v0, v1, v2.
// ============================================================================

ACNH_HOT void hle_game_017bd740(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t pos = (uint32_t)c->x[0];

    int32_t gx, gz;
    helper_unitpos_coords(m_ldf32(m, pos), m_ldf32(m, pos + 8u), &gx, &gz);
    if ((gx & 1) != 0) {
        gx -= 1;
    }
    if ((gz & 1) != 0) {
        gz -= 1;
    }

    float out_x = (float)gx * 5.0f + 5.0f;
    float out_z = (float)gz * 5.0f + 5.0f;
    float out_y = t18_call_017bccf0(c, pos, 0u, 0u, 0.0f, 0x017bd7c4ull);

    v_set_f32_zero_hi(c, 0, out_x);
    v_set_f32_zero_hi(c, 1, out_y);
    v_set_f32_zero_hi(c, 2, out_z);
}

// ============================================================================
// 8. 0x017c1d20: FieldUtl::checkCircleWaterOrCliff(pos, flag, radius_s0) (88 insns)
//    0.6% self (COLD main_p2). 8-direction circle probe; inlines 0x0101cb70 (x8),
//    0x0152b280 (x9), 0x0118b740->0x01164b00->0x01185e70 (x9), 0x0152b3e0 (x9).
//    100% pure leaf native C — eliminates 35 COLD cross-module calls per invocation!
// ============================================================================

static __attribute__((noinline)) uint32_t helper_check_grid_water_cliff(
    const uint8_t *m, float wx, float wz, uint32_t bit_mask)
{
    uint32_t fm = m_ldp32(m, m_ldp32(m, 0x042d0de8u));
    if (__builtin_expect(fm == 0u, 0)) {
        return 0u;
    }
    uint32_t grid = m_ldp32(m, fm + 0xa0u);
    if (__builtin_expect(grid == 0u, 0)) {
        return 0u;
    }
    int32_t gx, gz;
    helper_unitpos_coords(wx, wz, &gx, &gz);
    if (gx < 0 || gz < 0) {
        return 0u;
    }
    uint32_t w = m_ld32(m, grid + 0x30u);
    uint32_t h = m_ld32(m, grid + 0x34u);
    if ((uint32_t)gx >= w || (uint32_t)gz >= h) {
        return 0u;
    }
    uint32_t idx = w * (uint32_t)gz + (uint32_t)gx;
    uint32_t cnt = m_ld32(m, grid + 0x60u);
    if (__builtin_expect(idx >= cnt, 0)) {
        return 0u;
    }
    uint32_t cell = m_ld32(m, m_ldp32(m, grid + 0x68u) + (uint32_t)((int32_t)idx * 4));
    // 0x01185e70 sets flag 0x20 from cell bit 13, flag 0x40 from cell bit 14.
    return ((cell & bit_mask) != 0u) ? 1u : 0u;
}

ACNH_HOT void hle_game_017c1d20(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t pos  = (uint32_t)c->x[0];
    uint32_t flag = (uint32_t)c->x[1];
    float    rad  = v_get_f32(c, 0);

    // (flag & 1) ? flag 0x20 (cell bit 13) : flag 0x40 (cell bit 14)
    uint32_t cell_bit = ((flag & 1u) != 0u) ? (1u << 13u) : (1u << 14u);

    float px = m_ldf32(m, pos);
    float pz = m_ldf32(m, pos + 8u);

    if (helper_check_grid_water_cliff(m, px, pz, cell_bit)) {
        c->x[0] = 1ull;
        return;
    }

    float eps   = m_ldf32(m, 0x039d6484u); // 1.1920929e-7f (FLT_EPSILON)
    float abs_r = (rad < 0.0f || !(rad == rad)) ? -rad : rad;
    if (abs_r < eps) {
        c->x[0] = 1ull;
        return;
    }

    for (uint32_t i = 0u; i < 8u; i++) {
        uint32_t step = m_ld32(m, 0x044a2d24u);
        uint32_t ang  = step * i;
        float dx, dz;
        helper_angle_dir_xz(m, ang, 1.0f, &dx, &dz);
        float sx = dx * rad + px;
        float sz = dz * rad + pz;
        if (helper_check_grid_water_cliff(m, sx, sz, cell_bit)) {
            c->x[0] = 1ull;
            return;
        }
    }

    c->x[0] = 0ull;
}

// ============================================================================
// 9. 0x015425f0: FieldUnit::updateRenderCache(this) (24 insns, 1.5% self!)
//    Calls hle_game_015397c0 directly in C (eliminating COLD trampoline overhead).
// ============================================================================

ACNH_HOT void hle_game_015425f0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];

    t18_call_015397c0(c, self + 0x10u, 0x01542608ull);

    if ((m_ld8(m, self + 8u) & 1u) != 0u) {
        c->x[0] = (uint64_t)(self + 0x128u);
        t18_call(c, 0x01545bf0ull, 0x01542618ull);
    }

    uint32_t fmgr = m_ldp32(m, m_ldp32(m, 0x042d0780u));
    uint32_t obj  = m_ldp32(m, fmgr + 0xd0u);
    if (obj != 0u && (m_ld8(m, self + 0x130u) & 2u) != 0u) {
        m_st8(m, obj + 0x5c8u, 1u);
    }
}

// ============================================================================
// 10. 0x01bf66a0: NpcActionComp::calcPhase1(this) (104 insns, 0.71 ms/f #4 [p1prof])
//     COLD main_p3 -> native PPC32; direct C hle_game_01069670 + inlined 0x0101c9d0.
// ============================================================================

ACNH_HOT void hle_game_01bf66a0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];

    // vtable[+0x170](self->+0x350) — fast-path common 0x01be9760 (matches t19_call_bec1f0_v170)
    uint32_t npc  = m_ldp32(m, self + 0x350u);
    uint32_t vtbl = m_ldp32(m, npc);
    uint64_t vfn  = m_ld64(m, vtbl + 0x170u);
    uint32_t w20;
    if (__builtin_expect(vfn == 0x01be9760ull, 1)) {
        uint32_t g = m_ldp32(m, m_ldp32(m, 0x042d0df0u));
        if (m_ld32(m, g + 0x50u) == 0u) {
            w20 = 1u;
        } else {
            uint32_t sub = m_ldp32(m, npc + 0x5a0u);
            if (sub == 0u) {
                w20 = 1u;
            } else {
                c->x[0] = (uint64_t)sub;
                t18_call(c, 0x01cc1b00ull, 0x01bf66c4ull);
                w20 = (uint32_t)c->x[0];
            }
        }
    } else {
        c->x[0] = (uint64_t)npc;
        t18_call(c, vfn, 0x01bf66c4ull);
        w20 = (uint32_t)c->x[0];
    }

    if ((w20 & 1u) == 0u) {
        uint32_t npc2 = m_ldp32(m, self + 0x350u);
        uint32_t sub  = m_ldp32(m, npc2 + 0x5a0u);
        if (sub != 0u) {
            c->x[0] = (uint64_t)self;
            c->x[1] = (uint64_t)sub;
            t18_call(c, 0x01bf6840ull, 0x01bf66e0ull);
        }
    }

    c->x[0] = (uint64_t)m_ldp32(m, self + 0x350u);
    c->x[1] = (uint64_t)(w20 & 1u);
    t18_call(c, 0x01be93e0ull, 0x01bf66ecull);

    c->x[0] = (uint64_t)self;
    t18_call(c, 0x01bf59c0ull, 0x01bf66f4ull);

    uint32_t pre_5f0 = m_ld32(m, m_ldp32(m, self + 0x350u) + 0x5f0u);
    t18_call_01069670(c, self, 0x01bf6708ull);

    if (pre_5f0 == 0u) {
        uint32_t npc3 = m_ldp32(m, self + 0x350u);
        if (m_ld32(m, npc3 + 0x5f0u) != 0u) {
            uint32_t sub2 = m_ldp32(m, npc3 + 0x2f8u);
            uint64_t bits = m_ld64(m, sub2 + 0xab40u) | 0x1000ull;
            m_st64(m, sub2 + 0xab40u, bits);
            m_st8(m, self + 0x597u, 0u);
        }
    } else {
        uint32_t npc3 = m_ldp32(m, self + 0x350u);
        if (m_ld32(m, npc3 + 0x5f0u) == 0u) {
            uint32_t sub2 = m_ldp32(m, npc3 + 0x2f8u);
            uint64_t bits = m_ld64(m, sub2 + 0xab40u) & ~0x1000ull;
            m_st64(m, sub2 + 0xab40u, bits);
            m_st8(m, self + 0x597u, 1u);
        }
    }

    uint32_t npc4 = m_ldp32(m, self + 0x350u);
    uint32_t sub4 = m_ldp32(m, npc4 + 0x2f8u);
    if ((m_ld8(m, sub4 + 0xab46u) & 1u) != 0u) {
        float s0, s1;
        if (m_ld32(m, npc4 + 0x5f0u) == 1u) {
            s0 = m_ldf32(m, 0x039d61fcu);
            s1 = 1.0f;
        } else {
            s0 = 1.0f;
            s1 = 1.0f;
        }
        c->x[0] = (uint64_t)npc4;
        v_set_f32_zero_hi(c, 0, s0);
        v_set_f32_zero_hi(c, 1, s1);
        v_set_f32_zero_hi(c, 2, -1.0f);
        t18_call(c, 0x01be6a30ull, 0x01bf67a8ull);
    }

    uint8_t  flag_328 = m_ld8(m, self + 0x328u);
    uint32_t ptr_348  = m_ldp32(m, self + 0x348u);
    uint32_t val_320  = m_ld32(m, self + 0x320u);
    m_st32(m, ptr_348, val_320);

    if (flag_328 == 0u) {
        uint32_t do_chase = 1u;
        if (m_ld8(m, self + 0x32au) != 0u) {
            uint32_t p338 = m_ldp32(m, self + 0x338u);
            c->x[0] = (uint64_t)p338;
            t18_call(c, 0x017d4ff0ull, 0x01bf67d0ull);
            uint32_t id = (uint32_t)c->x[0];
            c->x[0] = (uint64_t)p338;
            c->x[1] = (uint64_t)id;
            t18_call(c, 0x017d6900ull, 0x01bf67dcull);
            do_chase = (uint32_t)c->x[0] & 1u;
        }

        if (do_chase != 0u) {
            helper_0101c9d0(m, m_ldp32(m, self + 0x340u), m_ld32(m, self + 0x320u),
                            0x18000000u, 0x03000000u, 0.125f);
        } else {
            uint64_t saved_sp = c->sp;
            uint32_t tmp_va   = (uint32_t)(saved_sp - 16u);
            c->sp   = (uint64_t)tmp_va;
            c->x[0] = (uint64_t)m_ldp32(m, self + 0x338u);
            c->x[1] = 0ull;
            c->x[8] = (uint64_t)tmp_va; // ARM64 sret pointer!
            t18_call(c, 0x01046fa0ull, 0x01bf680cull);
            uint32_t delta = m_ld32(m, tmp_va + 4u);
            c->sp = saved_sp;
            uint32_t p340 = m_ldp32(m, self + 0x340u);
            m_st32(m, p340, m_ld32(m, p340) + delta);
        }
    }

    c->x[0] = (uint64_t)self;
    c->x[1] = (uint64_t)m_ld8(m, self + 0x597u);
    t18_call(c, 0x01bf6370ull, 0x01bf682cull);
}

// ============================================================================
// Registration table
// ============================================================================

static const GameHotHleEntry g_game_hot_hle_t18_p1_table[] = {
    { 0x0101cbd0u, hle_game_0101cbd0, "game_0101cbd0_Angle32_rotateVec3Y" },
    { 0x0101c9d0u, hle_game_0101c9d0, "game_0101c9d0_Angle32_chase" },
    { 0x010582a0u, hle_game_010582a0, "game_010582a0_ActorBase_checkRtti" },
    { 0x0118b470u, hle_game_0118b470, "game_0118b470_FieldMap_getHeightWrap" },
    { 0x01158620u, hle_game_01158620, "game_01158620_FieldColCtx_initSampleH" },
    { 0x0115e120u, hle_game_0115e120, "game_0115e120_FieldCol_checkCollision" },
    { 0x017bd740u, hle_game_017bd740, "game_017bd740_FieldUtl_snapPosToGround" },
    { 0x017c1d20u, hle_game_017c1d20, "game_017c1d20_FieldUtl_checkCircleWater" },
    { 0x015425f0u, hle_game_015425f0, "game_015425f0_FieldUnit_updateRenderCache" },
    { 0x01bf66a0u, hle_game_01bf66a0, "game_01bf66a0_NpcActionComp_calcPhase1" },
};

const GameHotHleEntry *game_hot_hle_t18_p1_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t18_p1_table) /
                                sizeof(g_game_hot_hle_t18_p1_table[0]));
    }
    return g_game_hot_hle_t18_p1_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t18_p1_register(void) {
    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t18_p1_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
