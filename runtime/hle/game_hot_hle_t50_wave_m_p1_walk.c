// Native C HLE implementations of Tier-50 (Wave M Eng 4 — Walking p1 & Bonus p23)
// ACNH v1.0.0 — 18 PCs:
//
//   Group 1 — FieldItemAccessor / Item / FieldGrid10 Leaves (4 PCs):
//     0x01a14d00 (34i, 172 callers, pc=0.73%): FieldItemAccessor::getItemAt (0 calls, col-major!)
//     0x01f58f20 (16i -> 0x014c6110):          Item::hasParam (0 calls, inlined 0x01f58a90+LUT)
//     0x0156bf80 (14i):                        UnitPos10Box dtor (elides 2x 1-insn ret 0x015681d0)
//     0x0154cbb0 (18i -> 0x0154ca70):          FieldGrid10::isGroundType3 (inlines 6 callees)
//
//   Group 2 — Camera P2 & FieldGridCull Bounds (3 PCs):
//     0x01795300 (57i):  WorldMgr::getCamera (hoisted/guard-fast RTTI lookup)
//     0x01a0eb70 (55i):  FieldGridCull::setTrapezoidBounds (0 calls, exact fdiv)
//     0x0152c330 (50i):  UnitBox::setFromCenter (0 calls, inlined 0x0152b5a0/b420/b430/b2f0)
//
//   Group 3 — Player Walk / Stick / Speed / Tree-Shake HLEs (5 PCs):
//     0x01e9ec80 (52i):  Stick::getAdjustedMag (direct 0x01e6fb50 + 0x01037a50 fast-path)
//     0x01e9eff0 (7i -> 0x01e9e5d0): Stick::getAdjustedAngle (inlined 0x0101c510 -> 0x0298b400)
//     0x01dacb10 (74i, COLD main_p3): Player action-state sync (direct 0x01da3fc0/4020/7bc0b0)
//     0x01e2c510 (295i): Player hold/put state update (direct t47/t12/t19/t32/t34/t35 HLEs)
//     0x01e1a4d0 (289i): Player walk target speed (direct 0x017c5740/01e6fb50/0101c3a0)
//     0x01ea7780 (332i): Player push-item 3x3 scan (inline 3x3 loop + 0xfffe + direct 01a14d00/01f58f20)
//
//   Group 4 — FieldCol Edge & Tile Classification (3 PCs):
//     0x01179f90 (393i): FieldCol::checkEdgeSE (inline 6x 0x01186* + direct t39 0x01177e50/7410)
//     0x0117a5c0 (393i): FieldCol::checkEdgeNE (inline 6x 0x01186* + direct t39 0x01177e50/6fd0)
//     0x01180d20 (752i): FieldCol::classifyTileFlags (direct calls to ALL 12 FieldCol HLEs!)
//
//   Group 5 — Bonus Walking p23 FieldCollisionComp (2 PCs):
//     0x0115cde0 (101i): FieldCollisionComp::addBridgeBoxes (inlined 0x023474d0 + scene list)
//     0x011714b0 (27i):  FieldCollisionComp::addItemBoxClamped (y>=10 clamp -> 0x01159e40)
//
// Hardware & contract invariants:
//   - Real retail Wii U (PPC32 big-endian Espresso) primary target.
//   - #pragma STDC FP_CONTRACT OFF (ZERO unintended FMA; explicit fmaf() ONLY for ARM64 fmla).
//   - All guest memory accesses use endian-safe le_ld*/le_st* helpers via c->mem.
//   - ZERO lwarx/stwcx., ZERO 64-bit atomics, ZERO __thread/TLS, ZERO reads < GUEST_LO (0x03200000).
//   - ZERO undefined weak relocations (every cross-TU weak import carries a fallback body).
//   - All callee-saved guest registers (x[19]..x[29], x[30], d[8]..d[15], sp) strictly preserved.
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
#include "rt.h"
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Forward declarations for all 18 exported T50 HLE functions & registration
// ============================================================================
void hle_game_01a14d00(Cpu *c);
void hle_game_01f58f20(Cpu *c);
void hle_game_0156bf80(Cpu *c);
void hle_game_0154cbb0(Cpu *c);
void hle_game_01795300(Cpu *c);
void hle_game_01a0eb70(Cpu *c);
void hle_game_0152c330(Cpu *c);
void hle_game_01e9ec80(Cpu *c);
void hle_game_01e9eff0(Cpu *c);
void hle_game_01dacb10(Cpu *c);
void hle_game_01e2c510(Cpu *c);
void hle_game_01e1a4d0(Cpu *c);
void hle_game_01ea7780(Cpu *c);
void hle_game_01179f90(Cpu *c);
void hle_game_0117a5c0(Cpu *c);
void hle_game_01180d20(Cpu *c);
void hle_game_0115cde0(Cpu *c);
void hle_game_011714b0(Cpu *c);

const GameHotHleEntry *game_hot_hle_t50_wave_m_p1_walk_entries(uint32_t *out_count);
const GameHotHleEntry *game_hot_hle_t50_entries(uint32_t *out_count);
#ifndef GAME_HOT_HLE_STANDALONE
void register_game_hot_hle_t50_wave_m_p1_walk(void);
void game_hot_hle_t50_register(void);
void hle_t50_register(void);
#endif

// ============================================================================
// Weak fallback definitions for cross-TU HLE direct calls (0 undef weak relocs!)
// ============================================================================
#ifndef GAME_HOT_HLE_STANDALONE
#define T50_WEAK_FALLBACK(sym, pc_u64) \
    __attribute__((weak)) void sym(Cpu *c) { \
        c->pc = (pc_u64); \
        rt_dispatch(c); \
    }

T50_WEAK_FALLBACK(hle_game_01001bf0, 0x01001bf0ull)
T50_WEAK_FALLBACK(hle_game_0101c3a0, 0x0101c3a0ull)
T50_WEAK_FALLBACK(hle_game_0101cbd0, 0x0101cbd0ull)
T50_WEAK_FALLBACK(hle_game_01174070, 0x01174070ull)
T50_WEAK_FALLBACK(hle_game_01174680, 0x01174680ull)
T50_WEAK_FALLBACK(hle_game_01174c90, 0x01174c90ull)
T50_WEAK_FALLBACK(hle_game_011752c0, 0x011752c0ull)
T50_WEAK_FALLBACK(hle_game_01176fd0, 0x01176fd0ull)
T50_WEAK_FALLBACK(hle_game_01177410, 0x01177410ull)
T50_WEAK_FALLBACK(hle_game_01177e50, 0x01177e50ull)
T50_WEAK_FALLBACK(hle_game_01178050, 0x01178050ull)
T50_WEAK_FALLBACK(hle_game_01178690, 0x01178690ull)
T50_WEAK_FALLBACK(hle_game_01178cd0, 0x01178cd0ull)
T50_WEAK_FALLBACK(hle_game_01179310, 0x01179310ull)
T50_WEAK_FALLBACK(hle_game_01179950, 0x01179950ull)
T50_WEAK_FALLBACK(hle_game_0117abf0, 0x0117abf0ull)
T50_WEAK_FALLBACK(hle_game_017bc0b0, 0x017bc0b0ull)
T50_WEAK_FALLBACK(hle_game_017c5740, 0x017c5740ull)
T50_WEAK_FALLBACK(hle_game_017cf9a0, 0x017cf9a0ull)
T50_WEAK_FALLBACK(hle_game_01a9c290, 0x01a9c290ull)
T50_WEAK_FALLBACK(hle_game_01da3fc0, 0x01da3fc0ull)
T50_WEAK_FALLBACK(hle_game_01da4020, 0x01da4020ull)
T50_WEAK_FALLBACK(hle_game_01da7b10, 0x01da7b10ull)
T50_WEAK_FALLBACK(hle_game_01dc80a0, 0x01dc80a0ull)
T50_WEAK_FALLBACK(hle_game_01e6fb50, 0x01e6fb50ull)
T50_WEAK_FALLBACK(hle_game_01e70590, 0x01e70590ull)
T50_WEAK_FALLBACK(hle_game_01f589e0, 0x01f589e0ull)
T50_WEAK_FALLBACK(hle_game_01f58d00, 0x01f58d00ull)
T50_WEAK_FALLBACK(hle_game_0298b400, 0x0298b400ull)
#undef T50_WEAK_FALLBACK
#endif

// ============================================================================
// Common endian-safe memory, exact ARM64 float, and dispatch helpers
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

ACNH_ALWAYS_INLINE uint32_t t50_f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof(u));
    return u;
}

ACNH_ALWAYS_INLINE float t50_u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

ACNH_ALWAYS_INLINE float t50_fneg_s(float f) {
    return t50_u32_to_f32(t50_f32_to_u32(f) ^ 0x80000000u);
}

// Exact AArch64 FMIN (IEEE-754-2008 minNum with NaN propagation, -0.0 < +0.0)
ACNH_ALWAYS_INLINE float t50_fmin_s(float a, float b) {
    if (isnan(a)) return a;
    if (isnan(b)) return b;
    if (a == 0.0f && b == 0.0f) {
        return ((t50_f32_to_u32(a) | t50_f32_to_u32(b)) & 0x80000000u) ? -0.0f : 0.0f;
    }
    return (a < b) ? a : b;
}

ACNH_ALWAYS_INLINE void t50_v_set_u32_zero_hi(Cpu *c, uint32_t reg, uint32_t bits) {
    uint8_t *dst = c->v[reg].b;
    le_st32(dst, bits);
    *(acnh_u32u *)(dst + 4) = 0u;
    *(acnh_u64u *)(dst + 8) = 0ull;
}

ACNH_ALWAYS_INLINE void t50_v_set_f32_zero_hi(Cpu *c, uint32_t reg, float v) {
    t50_v_set_u32_zero_hi(c, reg, t50_f32_to_u32(v));
}

ACNH_ALWAYS_INLINE float t50_v_get_f32(const Cpu *c, uint32_t reg) {
    return t50_u32_to_f32(le_ld32(c->v[reg].b));
}

// Exact AArch64 FCVTZS (32-bit signed int, round toward zero, saturate, NaN -> 0)
ACNH_ALWAYS_INLINE int32_t t50_fcvtzs_i32_f32(float f) {
    if (isnan(f)) return 0;
    if (f >= 2147483648.0f) return INT32_MAX;
    if (f <= -2147483648.0f) return INT32_MIN;
    return (int32_t)f;
}

// Exact AArch64 FCVTZS (64-bit signed int from float)
ACNH_ALWAYS_INLINE int64_t t50_fcvtzs_i64_f32(float f) {
    if (isnan(f)) return 0;
    if (f >= 9223372036854775808.0f) return INT64_MAX;
    if (f <= -9223372036854775808.0f) return INT64_MIN;
    return (int64_t)f;
}

// Exact AArch64 UnitPos world float -> 5-unit grid coord (matches 0x0152b280 / 0x0152b2f0)
ACNH_ALWAYS_INLINE int32_t t50_f_to_grid5(float f) {
    int32_t  t   = t50_fcvtzs_i32_f32(f);
    int32_t  q   = t50_fcvtzs_i32_f32((float)t / 5.0f);
    uint32_t sub = (f < 0.0f) ? 1u : 0u;
    return (int32_t)((uint32_t)q - sub);
}

// Exact AArch64 UnitPos10 world float -> 10-unit grid coord (matches 0x01567f90)
ACNH_ALWAYS_INLINE int32_t t50_f_to_grid10(float f) {
    int32_t  t   = t50_fcvtzs_i32_f32(f);
    int32_t  q   = t50_fcvtzs_i32_f32((float)t / 10.0f);
    uint32_t sub = (f < 0.0f) ? 1u : 0u;
    return (int32_t)((uint32_t)q - sub);
}

static __attribute__((noinline)) void t50_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t50_call_hle(Cpu *c, void (*fn)(Cpu *), uint64_t pc, uint64_t ret_lr) {
    (void)pc;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}
#else
#define t50_call_hle(c, fn, pc, ret_lr) t50_call((c), (pc), (ret_lr))
#endif

// Exact AArch64 `fsqrt sD, sN; fcmp sD, sD; b.vc ok; bl sqrtf(0x0320e570)`
ACNH_ALWAYS_INLINE float t50_sqrtf_exact(Cpu *c, float x, uint64_t ret_lr) {
    float r = sqrtf(x);
    if (__builtin_expect(!isnan(r), 1)) {
        return r;
    }
    t50_v_set_f32_zero_hi(c, 0u, x);
    t50_call(c, 0x0320e570ull, ret_lr);
    return t50_v_get_f32(c, 0u);
}

// Fast-path reader for PlayerParam float field at `cfg + off` via `vfn+0xf0` (usually 0x01037a50 = +0x24)
ACNH_ALWAYS_INLINE float t50_read_param_f32(Cpu *c, uint32_t cfg, uint32_t off, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t field_va = cfg + off;
    uint32_t vt       = m_ldp32(m, field_va);
    uint64_t vfn      = m_ld64(m, vt + 0xf0u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(vfn == 0x01037a50ull, 1)) {
        return m_ldf32(m, field_va + 0x24u);
    }
#endif
    c->x[0] = (uint64_t)field_va;
    t50_call(c, vfn, ret_lr);
    return m_ldf32(m, (uint32_t)c->x[0]);
}

// ============================================================================
// Group 1 — FieldItemAccessor / Item / FieldGrid10 Leaves (4 PCs)
// ============================================================================

// Shared zero-call core for 0x01a14d00 (column-major `stride * dx + dz`, full `-3` proxy support)
ACNH_ALWAYS_INLINE uint64_t t50_helper_01a14d00(
    uint8_t *m, uint32_t stage_idx, uint32_t layer_u32,
    int32_t px, int32_t pz, uint32_t out_origin_pos) {
    uint32_t fm = m_ldp32(m, m_ldp32(m, 0x042d1ba8u));
    uint32_t stage;
    if (stage_idx == 0u) {
        stage = m_ldp32(m, fm + 0x1c0u);
    } else {
        uint32_t off = (stage_idx < 0x32u) ? (stage_idx << 3) : 0u;
        stage = m_ldp32(m, fm + 0x30u + off);
    }
    if (__builtin_expect(stage == 0u, 0)) {
        return m_ld64(m, 0x042d25e0u);
    }

    uint32_t lay = (layer_u32 < 8u) ? layer_u32 : 0u;
    if (__builtin_expect(m_ld64(m, stage + 0x60u + (lay << 3)) == 0ull, 0)) {
        return m_ld64(m, 0x042d25e0u);
    }

    // Rect check at stage + 0x38 (min at +0x10/+0x14, max at +0x20/+0x24)
    int32_t r_min_x = (int32_t)m_ld32(m, stage + 0x48u);
    int32_t r_min_z = (int32_t)m_ld32(m, stage + 0x4cu);
    int32_t r_max_x = (int32_t)m_ld32(m, stage + 0x58u);
    int32_t r_max_z = (int32_t)m_ld32(m, stage + 0x5cu);
    if (__builtin_expect(px < r_min_x || px > r_max_x || pz < r_min_z || pz > r_max_z, 0)) {
        return m_ld64(m, 0x042d25e0u);
    }

    uint32_t tbl = m_ldp32(m, stage + 0xc8u + (lay << 4) + 8u);
    if (__builtin_expect(tbl == 0u, 0)) {
        return m_ld64(m, 0x042d25e0u);
    }

    uint32_t tidx   = m_ld32(m, tbl + 0x198u);
    uint32_t grid   = tbl + 0x130u + ((tidx < 2u) ? (tidx * 0x30u) : 0u);
    int32_t  org_x  = (int32_t)m_ld32(m, grid + 0x28u);
    int32_t  org_z  = (int32_t)m_ld32(m, grid + 0x2cu);
    int32_t  stride = (int32_t)m_ld32(m, grid + 0xcu);
    uint32_t dx     = (uint32_t)px - (uint32_t)org_x;
    uint32_t dz     = (uint32_t)pz - (uint32_t)org_z;
    // Column-major index: stride * dx + dz (verified from 0x0153079c `madd w22, w10, w9, w8`)
    uint32_t cell   = (uint32_t)stride * dx + dz;
    uint32_t cap    = m_ld32(m, grid + 0x10u);
    if (__builtin_expect(cell >= cap, 0)) {
        return m_ld64(m, 0x042d25e0u);
    }

    uint64_t arr = m_ld64(m, grid + 0x18u);
    uint64_t p   = arr + (uint64_t)((int64_t)(int32_t)cell << 3);
    int16_t  id  = (int16_t)m_ld16(m, (uint32_t)p);
    if (__builtin_expect(id != (int16_t)-3, 1)) {
        if (out_origin_pos != 0u) {
            m_st32(m, out_origin_pos + 8u,  (uint32_t)px);
            m_st32(m, out_origin_pos + 0xcu, (uint32_t)pz);
        }
        return p;
    }

    // Multi-tile proxy (id == -3): offset stored as unsigned bytes at [p+6], [p+7]
    uint32_t rx    = (uint32_t)px - (uint32_t)m_ld8(m, (uint32_t)p + 6u);
    uint32_t rz    = (uint32_t)pz - (uint32_t)m_ld8(m, (uint32_t)p + 7u);
    uint32_t cell2 = (uint32_t)stride * (rx - (uint32_t)org_x) + (rz - (uint32_t)org_z);
    if (__builtin_expect(cell2 >= cap, 0)) {
        return m_ld64(m, 0x042d25e0u);
    }
    if (out_origin_pos != 0u) {
        m_st32(m, out_origin_pos + 8u,  rx);
        m_st32(m, out_origin_pos + 0xcu, rz);
        cap = m_ld32(m, grid + 0x10u);
    }
    uint64_t arr2 = m_ld64(m, grid + 0x18u);
    return (cell2 < cap) ? (arr2 + (uint64_t)((int64_t)(int32_t)cell2 << 3)) : arr2;
}

// 1. 0x01a14d00 (34 insns + 7 callees, 172 callers, pc=0.73%): FieldItemAccessor::getItemAt
ACNH_HOT void hle_game_01a14d00(Cpu *c) {
    uint8_t *m         = c->mem;
    uint32_t acc       = (uint32_t)c->x[0];
    uint32_t layer_u32 = (uint32_t)c->x[1];
    uint32_t unit_pos  = (uint32_t)c->x[2];
    uint32_t out_org   = (uint32_t)c->x[3];

    uint32_t stage_idx = m_ld32(m, acc + 8u);
    int32_t  px        = (int32_t)m_ld32(m, unit_pos + 8u);
    int32_t  pz        = (int32_t)m_ld32(m, unit_pos + 0xcu);

    c->x[0] = t50_helper_01a14d00(m, stage_idx, layer_u32, px, pz, out_org);
}

// Shared zero-call core for 0x01f58f20 (-> 0x014c6110)
ACNH_ALWAYS_INLINE uint32_t t50_helper_01f58f20(const uint8_t *m, uint32_t item_va) {
    uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042e2648u));
    if (__builtin_expect(mgr == 0u, 0)) return 0u;

    uint32_t p1 = m_ldp32(m, mgr + 0xb0u);
    if (__builtin_expect(p1 == 0u || m_ld64(m, p1 + 8u) == 0ull, 0)) return 0u;

    uint32_t p2 = m_ldp32(m, mgr + 0x2b0u);
    if (__builtin_expect(p2 == 0u || m_ld64(m, p2 + 8u) == 0ull, 0)) return 0u;

    // Inlined 0x01f58a90 + 0x01ab4420
    uint8_t  b3     = m_ld8(m, item_va + 3u);
    uint16_t raw_id = m_ld16(m, item_va);
    uint32_t kind   = (uint32_t)(b3 & 3u);
    uint32_t eff_id;
    if (kind == 0u) {
        eff_id = (uint32_t)raw_id;
    } else if (raw_id == 0x16a1u) {
        eff_id = 0x16a1u;
    } else if (kind == 3u) {
        eff_id = 0x1225u;
    } else if (kind == 2u) {
        eff_id = 0x1180u;
    } else {
        uint32_t sub = (uint32_t)((b3 >> 2) & 0xfu);
        eff_id = m_ld32(m, 0x039f859cu + (sub << 2));
    }

    uint32_t base_id = (uint32_t)m_ld16(m, mgr + 0x1f8u);
    uint32_t idx     = (eff_id & 0xffffu) - base_id;
    if (__builtin_expect(idx >= m_ld32(m, mgr + 0x1d8u), 0)) return 0u;

    uint32_t arr = m_ldp32(m, mgr + 0x1e0u);
    uint64_t ent = m_ld64(m, (uint32_t)((int64_t)arr + ((int64_t)(int32_t)idx << 3)));
    return (ent != 0ull) ? 1u : 0u;
}

// 2. 0x01f58f20 (16 insns -> 0x014c6110): Item::hasParam (0 subcalls!)
ACNH_HOT void hle_game_01f58f20(Cpu *c) {
    c->x[0] = (uint64_t)t50_helper_01f58f20(c->mem, (uint32_t)c->x[0]);
}

// 3. 0x0156bf80 (14 insns): UnitPos10Box::~UnitPos10Box (0x015681d0 is verified 1-insn ret)
ACNH_HOT void hle_game_0156bf80(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint64_t vtbl = m_ld64(m, 0x042e4a20u) + 0x10ull;
    m_st64(m, self, vtbl);
}

// Inlined 0x02665ea0 (34 insns): BCSV row index from row pointer
ACNH_ALWAYS_INLINE uint32_t t50_helper_02665ea0(const uint8_t *m, uint32_t row_va) {
    uint32_t w8 = m_ld32(m, row_va);
    if (w8 == 0u) return 0xffffffffu;
    uint64_t hdr64 = (uint64_t)row_va - (uint64_t)w8;
    if (hdr64 == 0ull) return 0xffffffffu;
    uint32_t hdr = (uint32_t)hdr64;

    uint32_t cnt = m_ld32(m, hdr + 0u);
    if (cnt == 0u) return 0xffffffffu;
    uint32_t stride = m_ld32(m, hdr + 4u);
    if (stride == 0u) return 0xffffffffu;
    uint32_t ncols = (uint32_t)m_ld16(m, hdr + 8u);
    if (ncols == 0u) return 0xffffffffu;

    uint8_t  ver  = m_ld8(m, hdr + 0xau);
    uint64_t base = hdr64 + ((uint64_t)ncols << 3) + ((ver == 0u) ? 0xcull : 0x1cull);
    if (base == 0ull) return 0xffffffffu;

    uint64_t idx = ((uint64_t)row_va - base) / (uint64_t)stride;
    return ((uint32_t)cnt > (uint32_t)idx) ? (uint32_t)idx : 0xffffffffu;
}

// 4. 0x0154cbb0 (18 insns -> 0x0154ca70): FieldGrid10::isGroundType3(pos)
ACNH_HOT void hle_game_0154cbb0(Cpu *c) {
    uint8_t *m      = c->mem;
    uint32_t pos_va = (uint32_t)c->x[0];

    // Inlined 0x01567f90: world pos -> 10-unit grid (gx, gz)
    int32_t gx = t50_f_to_grid10(m_ldf32(m, pos_va + 0u));
    int32_t gz = t50_f_to_grid10(m_ldf32(m, pos_va + 8u));

    // Inlined 0x0154ca70(gpos, 3)
    uint32_t fm     = m_ldp32(m, m_ldp32(m, 0x042d1ba8u));
    uint32_t stage0 = m_ldp32(m, fm + 0x1c0u);
    if (__builtin_expect(stage0 == 0u, 0)) { c->x[0] = 0ull; return; }

    uint32_t obj_a8 = m_ldp32(m, stage0 + 0xa8u);
    if (__builtin_expect(obj_a8 == 0u, 0)) { c->x[0] = 0ull; return; }

    // Inlined 0x01541110 -> 0x0156c270(obj_a8 + 8, gpos)
    int32_t r_min_x = (int32_t)m_ld32(m, obj_a8 + 0x18u);
    int32_t r_min_z = (int32_t)m_ld32(m, obj_a8 + 0x1cu);
    int32_t r_max_x = (int32_t)m_ld32(m, obj_a8 + 0x28u);
    int32_t r_max_z = (int32_t)m_ld32(m, obj_a8 + 0x2cu);
    if (__builtin_expect(gx < r_min_x || gx > r_max_x || gz < r_min_z || gz > r_max_z, 0)) {
        c->x[0] = 0ull;
        return;
    }

    uint32_t tbl_b0 = m_ldp32(m, stage0 + 0xb0u);
    if (tbl_b0 != 0u) {
        // Inlined 0x0156b100(tbl_b0, gpos)
        uint32_t dx = (uint32_t)gx - m_ld32(m, tbl_b0 + 0x28u);
        uint32_t dz = (uint32_t)gz - m_ld32(m, tbl_b0 + 0x2cu);
        uint32_t gw = m_ld32(m, tbl_b0 + 0x18u);
        uint32_t gh = m_ld32(m, tbl_b0 + 0x1cu);
        uint32_t cell;
        if (dx < gw && dz < gh) {
            uint32_t cidx = gw * dz + dx;
            uint32_t arr  = m_ldp32(m, tbl_b0 + 0x38u);
            cell = (cidx < m_ld32(m, tbl_b0 + 0x30u))
                       ? (uint32_t)((int64_t)arr + (int64_t)(int32_t)cidx * 0x68ll)
                       : arr;
        } else {
            cell = 0x04460d30u;
        }
        if ((m_ld8(m, cell + 0xdu) & 1u) == 0u) {
            c->x[0] = 0ull;
            return;
        }
    }

    // Call 0x01541120(x0=obj_a8, x1=gpos_va, x8=out_va)
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp32;

    uint32_t gpos_va = sp32 + 0x00u;
    uint32_t out_va  = sp32 + 0x20u;
    m_st64(m, gpos_va + 0u, m_ld64(m, 0x042e49e8u) + 0x10ull);
    m_st32(m, gpos_va + 8u, (uint32_t)gx);
    m_st32(m, gpos_va + 12u, (uint32_t)gz);

    c->x[0] = (uint64_t)obj_a8;
    c->x[1] = (uint64_t)gpos_va;
    c->x[8] = (uint64_t)out_va;
    t50_call(c, 0x01541120ull, 0x0154cb08ull);

    // Inlined 0x01543320 -> 0x015471d0 -> 0x01547680 -> 0x02665ea0
    uint32_t id     = (uint32_t)m_ld16(m, out_va);
    uint32_t fm2    = m_ldp32(m, m_ldp32(m, 0x042d1ba8u));
    uint32_t b_idx  = id - (uint32_t)m_ld16(m, fm2 + 0x3c8u);
    uint32_t row_va = 0u;
    if (b_idx < m_ld32(m, fm2 + 0x3a8u)) {
        uint32_t arr = m_ldp32(m, fm2 + 0x3b0u);
        row_va = m_ldp32(m, (uint32_t)((int64_t)arr + ((int64_t)(int32_t)b_idx << 3)));
    }

    uint32_t type = 0u;
    if (row_va != 0u) {
        uint32_t ridx = t50_helper_02665ea0(m, row_va);
        uint32_t lut  = m_ldp32(m, 0x042e2c58u);
        if (ridx < m_ld32(m, lut)) {
            uint32_t larr = m_ldp32(m, lut + 8u);
            uint32_t v    = (uint32_t)m_ld16(m, (uint32_t)((int64_t)larr + ((int64_t)(int32_t)ridx << 1)));
            type = (v <= 4u) ? v : 0u;
        }
    }

    // 0x01547220, 0x01542fd0 (-> 2x 0x01543250), and 0x015681d0 are verified 1-insn ret no-ops
    c->sp   = saved_sp;
    c->x[0] = (type == 3u) ? 1ull : 0ull;
}

// ============================================================================
// Group 2 — Camera P2 & FieldGridCull Bounds (3 PCs)
// ============================================================================

// 5. 0x01795300 (57 insns): WorldMgr::getCamera (Camera P2)
ACNH_HOT void hle_game_01795300(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t w1   = (uint32_t)c->x[1];

    uint64_t x19 = 0ull;
    if (__builtin_expect(m_ld64(m, self + 0x58u) != 0ull, 1)) {
        uint32_t arr = m_ldp32(m, m_ldp32(m, 0x042e8158u));
        uint32_t cnt = m_ld32(m, arr + 0x20u);
        uint32_t buf = m_ldp32(m, arr + 0x28u);
        int64_t  idx = (cnt > w1) ? (int64_t)(int32_t)w1 : 0ll;
        uint32_t ent = m_ldp32(m, (uint32_t)((int64_t)buf + (idx << 3)));
        if (ent != 0u) {
            x19 = m_ld64(m, ent + 0x78u);
        }
    }

    uint32_t guard_va = m_ldp32(m, 0x042e8ac0u);
    if (__builtin_expect((m_ld8(m, guard_va) & 1u) == 0u, 0)) {
        c->x[0] = (uint64_t)guard_va;
        t50_call(c, 0x0320e3e0ull, 0x017953a8ull);
        if ((uint32_t)c->x[0] != 0u) {
            uint64_t rtti_vt = m_ld64(m, 0x042e8ad0u) + 0x10ull;
            m_st64(m, m_ldp32(m, 0x042e8ac8u), rtti_vt);
            c->x[0] = (uint64_t)guard_va;
            t50_call(c, 0x0320e3f0ull, 0x017953d0ull);
        }
    }

    if (__builtin_expect(x19 == 0ull, 0)) {
        c->x[0] = 0ull;
        return;
    }

    uint32_t vt  = m_ldp32(m, (uint32_t)x19);
    uint64_t rfn = m_ld64(m, vt);
    c->x[0] = x19;
    c->x[1] = m_ld64(m, 0x042e8ac8u);
    t50_call(c, rfn, 0x01795388ull);
    c->x[0] = ((c->x[0] & 1ull) != 0ull) ? x19 : 0ull;
}

// 6. 0x01a0eb70 (55 insns): FieldGridCull::setTrapezoidBounds (0 subcalls!)
ACNH_HOT void hle_game_01a0eb70(Cpu *c) {
    uint8_t *m      = c->mem;
    uint32_t dst_va = (uint32_t)c->x[0];
    uint32_t pos_va = (uint32_t)c->x[1];
    float s0 = t50_v_get_f32(c, 0u);
    float s1 = t50_v_get_f32(c, 1u);
    float s2 = t50_v_get_f32(c, 2u);
    float s3 = t50_v_get_f32(c, 3u);
    float s4 = t50_v_get_f32(c, 4u);

    float px = m_ldf32(m, pos_va + 0u);
    float pz = m_ldf32(m, pos_va + 8u);

    float x_lo = px - s0;
    float z_lo = pz - s2;
    float x_hi = px + s1;
    float z_hi = pz + s3;

    int32_t gx0 = t50_f_to_grid5(x_lo);
    int32_t gz0 = t50_f_to_grid5(z_lo);
    int32_t gx1 = t50_f_to_grid5(x_hi);
    int32_t gz1 = t50_f_to_grid5(z_hi);

    int32_t min_x = (gx0 < gx1) ? gx0 : gx1;
    int32_t max_x = (gx0 < gx1) ? gx1 : gx0;
    int32_t min_z = (gz0 < gz1) ? gz0 : gz1;
    int32_t max_z = (gz0 < gz1) ? gz1 : gz0;

    m_st32(m, dst_va + 0x10u, (uint32_t)min_x);
    m_st32(m, dst_va + 0x14u, (uint32_t)min_z);
    m_st32(m, dst_va + 0x20u, (uint32_t)max_x);
    m_st32(m, dst_va + 0x24u, (uint32_t)max_z);

    // Exact match to `fcmp z_lo, z_hi; b.ne div` (NaN takes div branch!)
    float slope = (z_lo == z_hi) ? 0.0f : (s4 / (z_hi - z_lo));
    m_stf32(m, dst_va + 0x28u, slope);
}

// 7. 0x0152c330 (50 insns): UnitBox::setFromCenter (0 subcalls!)
ACNH_HOT void hle_game_0152c330(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t dst_va  = (uint32_t)c->x[0];
    uint32_t upos_va = (uint32_t)c->x[1];
    int32_t  w       = (int32_t)(uint32_t)c->x[2];
    int32_t  h       = (int32_t)(uint32_t)c->x[3];

    float cx = (float)(int32_t)m_ld32(m, upos_va + 8u) * 5.0f + 2.5f;
    float cz = (float)(int32_t)m_ld32(m, upos_va + 0xcu) * 5.0f + 2.5f;

    float half_w = ((float)w * 0.5f) * 5.0f - (5.0f * 0.5f);
    float half_h = ((float)h * 0.5f) * 5.0f - (5.0f * 0.5f);
    float lx     = cx - half_w;
    float lz     = cz - half_h;

    if (__builtin_expect((dst_va + 8u) != 0u, 1)) {
        m_st32(m, dst_va + 0x10u, (uint32_t)t50_f_to_grid5(lx));
        m_st32(m, dst_va + 0x14u, (uint32_t)t50_f_to_grid5(lz));
    }

    uint32_t bx = m_ld32(m, dst_va + 0x10u);
    uint32_t bz = m_ld32(m, dst_va + 0x14u);
    m_st32(m, dst_va + 0x20u, bx + (uint32_t)w - 1u);
    m_st32(m, dst_va + 0x24u, bz + (uint32_t)h - 1u);
}

// ============================================================================
// Group 3 — Player Walk / Stick / Speed / Push-Item HLEs (6 PCs)
// ============================================================================

// Shared helper for 0x01e9ec80 and 0x01e9eff0: fetch stick deadzone from 0x01e6fb50 + 0x120
ACNH_ALWAYS_INLINE float t50_get_stick_deadzone(Cpu *c, uint64_t lr_fb50, uint64_t lr_vfn) {
    t50_call_hle(c, hle_game_01e6fb50, 0x01e6fb50ull, lr_fb50);
    return t50_read_param_f32(c, (uint32_t)c->x[0], 0x120u, lr_vfn);
}

// 8. 0x01e9ec80 (52 insns): Stick::getAdjustedMag(vec2)
ACNH_HOT void hle_game_01e9ec80(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t vec_va  = (uint32_t)c->x[0];

    float vx   = m_ldf32(m, vec_va + 0u);
    float vy   = m_ldf32(m, vec_va + 4u);
    float len2 = (vx * vx) + (vy * vy);
    float s8   = t50_sqrtf_exact(c, len2, 0x01e9ecacull);

    float dz1 = t50_get_stick_deadzone(c, 0x01e9ecb4ull, 0x01e9ecc8ull);
    // `fcmp s8, s0; b.pl cont` -> return 0 only when ordered s8 < dz1
    if (s8 < dz1) {
        t50_v_set_u32_zero_hi(c, 0u, 0u);
        return;
    }

#ifndef GAME_HOT_HLE_STANDALONE
    float dz2 = dz1;
    float dz3 = dz1;
#else
    float dz2 = t50_get_stick_deadzone(c, 0x01e9ece8ull, 0x01e9ecfcull);
    float dz3 = t50_get_stick_deadzone(c, 0x01e9ed0cull, 0x01e9ed20ull);
#endif
    float s9  = 1.0f - dz2;
    float s0  = (s8 - dz3) / s9;
    float lim = m_ldf32(m, 0x039d6208u); // 0.9999f
    float s1  = t50_fmin_s(s0, lim);
    float res = (s0 < 0.0f) ? 0.0f : s1;
    t50_v_set_f32_zero_hi(c, 0u, res);
}

// Inlined 0x0101c510 -> 0x0101c520: sead::Mathf::atan2Idx(s0_y, s1_x) -> direct hle_game_0298b400
static uint32_t t50_helper_0101c510(Cpu *c, float in_s0, float in_s1) {
    // 0x0101c510 swaps s0 and s1 before entering 0x0101c520
    float s0 = in_s1;
    float s1 = in_s0;

    if (s0 == 0.0f && s1 == 0.0f) {
        return 0u;
    }

    // `fcmp s1, #0.0; b.ge L_s1_ge` -> ordered >= 0 takes ge; < 0 or NaN takes lt
    if (!(s1 >= 0.0f)) {
        // `fcmp s0, #0.0; b.lt L_both_neg` -> ordered < 0 takes lt
        if (!(s0 < 0.0f)) {
            float ns1 = t50_fneg_s(s1);
            if (ns1 >= s0) {
                t50_v_set_f32_zero_hi(c, 0u, s0 / ns1);
                t50_call_hle(c, hle_game_0298b400, 0x0298b400ull, 0x0101c5ecull);
                return 0x80000000u - (uint32_t)c->x[0];
            } else {
                t50_v_set_f32_zero_hi(c, 0u, ns1 / s0);
                t50_call_hle(c, hle_game_0298b400, 0x0298b400ull, 0x0101c568ull);
                return (uint32_t)c->x[0] + 0x40000000u;
            }
        } else {
            // `fcmp s1, s0; b.ls L_608` -> ls is (C==0 || Z==1) = ordered <= 0 (s1 <= s0)
            if (s1 <= s0) {
                t50_v_set_f32_zero_hi(c, 0u, s0 / s1);
                t50_call_hle(c, hle_game_0298b400, 0x0298b400ull, 0x0101c610ull);
                return (uint32_t)c->x[0] ^ 0x80000000u;
            } else {
                t50_v_set_f32_zero_hi(c, 0u, s1 / s0);
                t50_call_hle(c, hle_game_0298b400, 0x0298b400ull, 0x0101c5b0ull);
                return 0xc0000000u - (uint32_t)c->x[0];
            }
        }
    } else {
        if (!(s0 < 0.0f)) {
            if (s1 >= s0) {
                t50_v_set_f32_zero_hi(c, 0u, s0 / s1);
                t50_call_hle(c, hle_game_0298b400, 0x0298b400ull, 0x0101c608ull);
                return (uint32_t)c->x[0];
            } else {
                t50_v_set_f32_zero_hi(c, 0u, s1 / s0);
                t50_call_hle(c, hle_game_0298b400, 0x0298b400ull, 0x0101c590ull);
                return 0x40000000u - (uint32_t)c->x[0];
            }
        } else {
            float ns0 = t50_fneg_s(s0);
            if (ns0 <= s1) {
                t50_v_set_f32_zero_hi(c, 0u, ns0 / s1);
                t50_call_hle(c, hle_game_0298b400, 0x0298b400ull, 0x0101c624ull);
                return (uint32_t)(-(int32_t)(uint32_t)c->x[0]);
            } else {
                t50_v_set_f32_zero_hi(c, 0u, s1 / ns0);
                t50_call_hle(c, hle_game_0298b400, 0x0298b400ull, 0x0101c5d4ull);
                return (uint32_t)c->x[0] + 0xc0000000u;
            }
        }
    }
}

// 9. 0x01e9eff0 (7 insns -> 0x01e9e5d0): Stick::getAdjustedAngle(self, out_x8)
ACNH_HOT void hle_game_01e9eff0(Cpu *c) {
    uint8_t *m      = c->mem;
    uint32_t self   = (uint32_t)c->x[0];
    uint32_t out_va = (uint32_t)c->x[8];

    uint32_t vec_va = (m_ld8(m, self + 0x80u) == 0u) ? m_ldp32(m, 0x042fbb78u) : (self + 0x24u);
    float vx   = m_ldf32(m, vec_va + 0u);
    float vy   = m_ldf32(m, vec_va + 4u);
    float len2 = (vx * vx) + (vy * vy);
    float s8   = t50_sqrtf_exact(c, len2, 0x01e9e608ull);

    float dz1 = t50_get_stick_deadzone(c, 0x01e9e610ull, 0x01e9e624ull);
    if (s8 < dz1) {
        m_st32(m, out_va, m_ld32(m, m_ldp32(m, 0x042d73f0u)));
        return;
    }

#ifndef GAME_HOT_HLE_STANDALONE
    float dz2 = dz1;
    float dz3 = dz1;
#else
    float dz2 = t50_get_stick_deadzone(c, 0x01e9e634ull, 0x01e9e648ull);
    float dz3 = t50_get_stick_deadzone(c, 0x01e9e658ull, 0x01e9e66cull);
#endif
    float s9 = 1.0f - dz2;
    float s0 = (s8 - dz3) / s9;
    if (s0 < 0.0f) {
        m_st32(m, out_va, m_ld32(m, m_ldp32(m, 0x042d73f0u)));
        return;
    }
    float lim = m_ldf32(m, 0x039d6208u); // 0.9999f
    float clamped = t50_fmin_s(s0, lim);
    if (clamped == 0.0f) {
        m_st32(m, out_va, m_ld32(m, m_ldp32(m, 0x042d73f0u)));
        return;
    }

    float s1_x = m_ldf32(m, vec_va + 0u);
    float s0_y = t50_fneg_s(m_ldf32(m, vec_va + 4u));
    uint32_t ang = t50_helper_0101c510(c, s0_y, s1_x);
    m_st32(m, out_va, ang);
}

// 10. 0x01dacb10 (74 insns, COLD main_p3): Player action-state sync
ACNH_HOT void hle_game_01dacb10(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = x19 + 0x15e8u;

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sp32;

    c->x[0] = (uint64_t)x20;
    t50_call(c, 0x01e70e10ull, 0x01dacb3cull);
    uint32_t w22 = ((uint32_t)c->x[0] != 0u) ? 1u : 0u;

    t50_call(c, 0x01e869d0ull, 0x01dacb48ull);
    uint32_t w21 = 1u;
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = (uint64_t)x20;
        t50_call(c, 0x01e86a60ull, 0x01dacb58ull);
        w21 = (uint32_t)c->x[0];
    }

    uint32_t zero_vec = m_ldp32(m, 0x042d06b0u);
    m_st64(m, sp32 + 0u, m_ld64(m, zero_vec));
    m_st32(m, sp32 + 8u, m_ld32(m, zero_vec + 8u));
    m_st8(m, sp32 + 0xcu, 0u);

    c->x[0] = (uint64_t)(sp32 + 0xdu);
    c->x[1] = m_ld64(m, 0x042d1d60u);
    t50_call_hle(c, hle_game_01da3fc0, 0x01da3fc0ull, 0x01dacb94ull);
    m_st8(m, sp32 + 0xeu, 1u);

    uint32_t comp = m_ldp32(m, x19 + 0x68u);
    m_st32(m, sp32 + 0u, m_ld32(m, comp + 0x278u));
    m_stf32(m, sp32 + 4u, m_ldf32(m, comp + 0x27cu) + 18.0f);
    m_st32(m, sp32 + 8u, m_ld32(m, comp + 0x280u));

    c->x[0] = (uint64_t)(x19 + 0xc30u);
    t50_call(c, 0x01e9e8f0ull, 0x01dacbc4ull);
    uint8_t flag_c = (uint8_t)((w22 | w21 | (uint32_t)c->x[0]) & 1u);
    m_st8(m, sp32 + 0xcu, flag_c);

    c->x[0] = (uint64_t)x20;
    t50_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x01dacbdcull);
    uint8_t b_x20 = m_ld8(m, x20);
    m_st8(m, sp32 + 0xdu, ((c->x[0] & 1ull) != 0ull) ? b_x20 : 0xffu);

    c->x[0] = (uint64_t)x19;
    t50_call_hle(c, hle_game_017bc0b0, 0x017bc0b0ull, 0x01dacbf4ull);
    uint64_t comp_20 = c->x[0];
    t50_call(c, 0x017d4ff0ull, 0x01dacbfcull);
    uint32_t arg1 = (uint32_t)c->x[0];

    c->x[0] = comp_20;
    c->x[1] = (uint64_t)arg1;
    t50_call(c, 0x017d6970ull, 0x01dacc08ull);
    m_st8(m, sp32 + 0xeu, (uint8_t)(c->x[0] & 1u));

    c->x[0] = (uint64_t)(x19 + 0x15c8u);
    c->x[1] = (uint64_t)sp32;
    t50_call(c, 0x01ea65b0ull, 0x01dacc20ull);

    c->sp = saved_sp;
}

// 11. 0x01e2c510 (295 insns): Player hold/put state update
ACNH_HOT void hle_game_01e2c510(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)sp32;

    c->x[0] = (uint64_t)x19;
    t50_call_hle(c, hle_game_01dc80a0, 0x01dc80a0ull, 0x01e2c530ull);
    if ((c->x[0] & 1ull) == 0ull) {
        uint8_t b14 = m_ld8(m, x19 + 0x1014u);
        uint32_t w1 = ((b14 & (1u << 2)) != 0u) ? 1u : 0u;
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)w1;
        c->x[2] = 0ull;
        t50_call(c, 0x01e2bed0ull, 0x01e2c65cull);

        uint8_t b10 = m_ld8(m, x19 + 0x1010u);
        if ((b10 & ((1u << 4) | (1u << 5))) != 0u) {
            uint32_t zero_vec = m_ldp32(m, 0x042d06b0u);
            m_st64(m, sp32 + 8u, m_ld64(m, zero_vec));
            m_st32(m, sp32 + 0x10u, m_ld32(m, zero_vec + 8u));

            c->x[0] = (uint64_t)x19;
            t50_call_hle(c, hle_game_017bc0b0, 0x017bc0b0ull, 0x01e2c734ull);
            c->x[1] = 8ull;
            c->x[2] = (uint64_t)(sp32 + 8u);
            t50_call_hle(c, hle_game_017cf9a0, 0x017cf9a0ull, 0x01e2c740ull);

            uint32_t comp = m_ldp32(m, x19 + 0x68u);
            float    s8   = m_ldf32(m, comp + 0x27cu);
            t50_call_hle(c, hle_game_01e6fb50, 0x01e6fb50ull, 0x01e2c74cull);
            float    off_y = t50_read_param_f32(c, (uint32_t)c->x[0], 0x2620u, 0x01e2c764ull);
            m_stf32(m, sp32 + 0xcu, s8 + off_y);

            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)(sp32 + 8u);
            t50_call(c, 0x017c9420ull, 0x01e2c77cull);
        } else {
            c->x[0] = (uint64_t)x19;
            c->x[1] = m_ld64(m, 0x042e8f20u);
            c->x[2] = m_ld64(m, 0x042e8f28u);
            c->x[3] = m_ld64(m, 0x042d9328u);
            t50_call(c, 0x017c9400ull, 0x01e2c950ull);

            c->x[0] = (uint64_t)x19;
            t50_call(c, 0x017c9430ull, 0x01e2c958ull);
        }
    } else {
        c->x[0] = (uint64_t)x19;
        t50_call_hle(c, hle_game_01da7b10, 0x01da7b10ull, 0x01e2c53cull);
        uint32_t x20 = (uint32_t)c->x[0];

        t50_call(c, 0x011f2800ull, 0x01e2c544ull);
        uint32_t w21 = (uint32_t)c->x[0];

        c->x[0] = (uint64_t)x20;
        t50_call_hle(c, hle_game_01e70590, 0x01e70590ull, 0x01e2c550ull);
        uint32_t bits0 = m_ld32(m, (uint32_t)c->x[0]);

        if ((bits0 & (1u << 8)) != 0u || (m_ld8(m, x19 + 0x1010u) & (1u << 5)) != 0u) {
            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)(x19 + 0xffcu);
            t50_call(c, 0x01e2c9b0ull, 0x01e2c5e8ull);
        } else if (w21 == 0x11u || w21 == 3u) {
            int do_clear = 1;
            if (w21 == 3u) {
                c->x[0] = (uint64_t)x20;
                t50_call_hle(c, hle_game_01e70590, 0x01e70590ull, 0x01e2c798ull);
                uint32_t b6 = m_ld32(m, (uint32_t)c->x[0]);
                int has67 = ((b6 & (1u << 6)) != 0u);
                if (!has67) {
                    c->x[0] = (uint64_t)x20;
                    t50_call_hle(c, hle_game_01e70590, 0x01e70590ull, 0x01e2c7d0ull);
                    uint32_t b7 = m_ld32(m, (uint32_t)c->x[0]);
                    has67 = ((b7 & (1u << 7)) != 0u);
                }
                if (has67) {
                    c->x[0] = (uint64_t)x19;
                    t50_call_hle(c, hle_game_017bc0b0, 0x017bc0b0ull, 0x01e2c808ull);
                    t50_call(c, 0x017d79c0ull, 0x01e2c80cull);
                    if ((c->x[0] & 1ull) == 0ull) {
                        c->x[0] = (uint64_t)x19;
                        t50_call(c, 0x01e2caa0ull, 0x01e2c9a8ull);
                        do_clear = 0;
                    }
                }
                if (do_clear) {
                    uint32_t item_va = x19 + 0x179cu;
                    c->x[0] = (uint64_t)item_va;
                    t50_call_hle(c, hle_game_01f58d00, 0x01f58d00ull, 0x01e2c820ull);
                    if ((c->x[0] & 1ull) != 0ull) {
                        c->x[0] = (uint64_t)(sp32 + 8u);
                        c->x[1] = (uint64_t)item_va;
                        t50_call_hle(c, hle_game_01a9c290, 0x01a9c290ull, 0x01e2c830ull);
                        c->x[0] = (uint64_t)(sp32 + 8u);
                        t50_call(c, 0x01aa7f80ull, 0x01e2c838ull);
                        if ((c->x[0] & 1ull) != 0ull) {
                            c->x[0] = (uint64_t)x19;
                            t50_call(c, 0x017be330ull, 0x01e2c844ull);
                            c->x[1] = (uint64_t)(x19 + 0x17a4u);
                            t50_call(c, 0x017d6c60ull, 0x01e2c850ull);
                            do_clear = 0;
                        }
                    }
                }
            }
            if (do_clear) {
                // Clear bit 4 of [x19+0x1010]
                m_st8(m, x19 + 0x1010u, (uint8_t)(m_ld8(m, x19 + 0x1010u) & ~(1u << 4)));
                c->x[0] = (uint64_t)x19;
                c->x[1] = m_ld64(m, 0x042e8f20u);
                c->x[2] = m_ld64(m, 0x042e8f28u);
                c->x[3] = m_ld64(m, 0x042d9328u);
                t50_call(c, 0x017c9400ull, 0x01e2c8d0ull);
                c->x[0] = (uint64_t)x19;
                t50_call(c, 0x017c9430ull, 0x01e2c8d8ull);

                // Clear bit 5 of [x19+0x1010]
                m_st8(m, x19 + 0x1010u, (uint8_t)(m_ld8(m, x19 + 0x1010u) & ~(1u << 5)));
                c->x[0] = (uint64_t)x19;
                c->x[1] = m_ld64(m, 0x042e8f20u);
                c->x[2] = m_ld64(m, 0x042e8f28u);
                c->x[3] = m_ld64(m, 0x042d9328u);
                t50_call(c, 0x017c9400ull, 0x01e2c950ull);
                c->x[0] = (uint64_t)x19;
                t50_call(c, 0x017c9430ull, 0x01e2c958ull);
            }
        }
    }

    // Reset item at [x19+0x179c] and vec3 at [x19+0x17a4..0x17ac]
    c->x[0] = (uint64_t)(x19 + 0x179cu);
    c->x[1] = m_ld64(m, 0x042d25e0u);
    t50_call_hle(c, hle_game_01f589e0, 0x01f589e0ull, 0x01e2c96cull);

    uint32_t zero_vec = m_ldp32(m, 0x042d06b0u);
    m_st32(m, x19 + 0x17a4u, m_ld32(m, zero_vec + 0u));
    m_st32(m, x19 + 0x17a8u, m_ld32(m, zero_vec + 4u));
    m_st32(m, x19 + 0x17acu, m_ld32(m, zero_vec + 8u));

    c->sp = saved_sp;
}

// 12. 0x01e1a4d0 (289 insns): Player walk target speed (direct 0x017c5740/01e6fb50/0101c3a0)
ACNH_HOT void hle_game_01e1a4d0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0xb0ull);
    c->sp = (uint64_t)sp32;

    float tbl_spd[5];
    float tbl_acc[5];

#ifndef GAME_HOT_HLE_STANDALONE
    // 0x01db15e0/15b0/1610 & 0x01da7550 all fetch the same 0x01e6fb50 singleton!
    t50_call_hle(c, hle_game_01e6fb50, 0x01e6fb50ull, 0x01e1a4f4ull);
    uint32_t cfg = (uint32_t)c->x[0];
    float p_720  = t50_read_param_f32(c, cfg, 0x720u, 0x01e1a4f4ull);
    float p_6f0  = t50_read_param_f32(c, cfg, 0x6f0u, 0x01e1a520ull);
    float p_750  = t50_read_param_f32(c, cfg, 0x750u, 0x01e1a584ull);
    float p_840  = t50_read_param_f32(c, cfg, 0x840u, 0x01e1a510ull);
    float p_870  = t50_read_param_f32(c, cfg, 0x870u, 0x01e1a5a0ull);
    tbl_spd[0] = p_720;
    tbl_acc[0] = p_840;
    tbl_spd[1] = p_6f0 * 0.5f;
    tbl_acc[1] = p_840 * 0.5f;
    tbl_spd[2] = p_6f0;
    tbl_acc[2] = p_840;
    tbl_spd[3] = p_750;
    tbl_acc[3] = p_870;
    tbl_spd[4] = p_750 * m_ldf32(m, 0x039d5ee4u); // 1.2f
    tbl_acc[4] = p_870 * 1.5f;
#else
    c->x[0] = (uint64_t)x19;
    t50_call(c, 0x01db15e0ull, 0x01e1a4f4ull);
    tbl_spd[0] = t50_v_get_f32(c, 0u);
    t50_call(c, 0x01da7550ull, 0x01e1a4fcull);
    tbl_acc[0] = t50_read_param_f32(c, (uint32_t)c->x[0], 0x840u, 0x01e1a510ull);

    c->x[0] = (uint64_t)x19;
    t50_call(c, 0x01db15b0ull, 0x01e1a520ull);
    tbl_spd[1] = t50_v_get_f32(c, 0u) * 0.5f;
    t50_call(c, 0x01da7550ull, 0x01e1a530ull);
    tbl_acc[1] = t50_read_param_f32(c, (uint32_t)c->x[0], 0x840u, 0x01e1a544ull) * 0.5f;

    c->x[0] = (uint64_t)x19;
    t50_call(c, 0x01db15b0ull, 0x01e1a558ull);
    tbl_spd[2] = t50_v_get_f32(c, 0u);
    t50_call(c, 0x01da7550ull, 0x01e1a560ull);
    tbl_acc[2] = t50_read_param_f32(c, (uint32_t)c->x[0], 0x840u, 0x01e1a574ull);

    c->x[0] = (uint64_t)x19;
    t50_call(c, 0x01db1610ull, 0x01e1a584ull);
    tbl_spd[3] = t50_v_get_f32(c, 0u);
    t50_call(c, 0x01da7550ull, 0x01e1a58cull);
    tbl_acc[3] = t50_read_param_f32(c, (uint32_t)c->x[0], 0x870u, 0x01e1a5a0ull);

    c->x[0] = (uint64_t)x19;
    t50_call(c, 0x01db1610ull, 0x01e1a5b0ull);
    tbl_spd[4] = t50_v_get_f32(c, 0u) * m_ldf32(m, 0x039d5ee4u); // 1.2f
    t50_call(c, 0x01da7550ull, 0x01e1a5c4ull);
    tbl_acc[4] = t50_read_param_f32(c, (uint32_t)c->x[0], 0x870u, 0x01e1a5d8ull) * 1.5f;
#endif

    uint32_t mode = m_ld32(m, x20 + 0x18u);
    if (__builtin_expect(mode > 4u, 0)) {
        t50_v_set_u32_zero_hi(c, 0u, 0u);
        c->sp = saved_sp;
        return;
    }

    float s10 = tbl_spd[mode];
    float s8  = tbl_acc[mode];

#ifndef GAME_HOT_HLE_STANDALONE
    float s9 = t50_read_param_f32(c, cfg, 0x8a0u, 0x01e1a62cull);
#else
    t50_call(c, 0x01da7550ull, 0x01e1a618ull);
    float s9 = t50_read_param_f32(c, (uint32_t)c->x[0], 0x8a0u, 0x01e1a62cull);
#endif

    s10 = (s10 * m_ldf32(m, x20 + 0xcu)) * m_ldf32(m, x20 + 0x14u);

    // Wall-collision slowdown check ([x20 + 0x20])
    if (m_ld8(m, x20 + 0x20u) != 0u) {
        uint32_t zero_vec = m_ldp32(m, 0x042d06b0u);
        uint64_t z01      = m_ld64(m, zero_vec);
        uint32_t z2       = m_ld32(m, zero_vec + 8u);
        m_st64(m, sp32 + 0x10u, z01);
        m_st32(m, sp32 + 0x18u, z2);
        m_st64(m, sp32 + 0x1cu, z01);
        m_st32(m, sp32 + 0x24u, z2);
        m_st64(m, sp32 + 0x28u, 0ull);
        m_st32(m, sp32 + 0x30u, 3u);
        m_st64(m, sp32 + 0x38u, (uint64_t)(m_ldp32(m, x19 + 0x68u) + 0x2b4u));

        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(sp32 + 0x10u);
        t50_call_hle(c, hle_game_017c5740, 0x017c5740ull, 0x01e1a68cull);

        float mul = 1.0f;
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)(sp32 + 0x10u);
            c->x[8] = (uint64_t)(sp32 + 8u);
            t50_call(c, 0x0101d530ull, 0x01e1a69cull);

            uint32_t ang_off = m_ld32(m, m_ldp32(m, 0x042d6180u));
            m_st32(m, sp32 + 0u, ang_off + m_ld32(m, sp32 + 8u));

            c->x[0] = (uint64_t)(m_ldp32(m, x19 + 0x68u) + 0x2b4u);
            c->x[1] = (uint64_t)sp32;
            t50_call(c, 0x0101d710ull, 0x01e1a6c4ull);

            float deg  = t50_v_get_f32(c, 0u);
            float adeg = (deg < 0.0f) ? t50_fneg_s(deg) : deg;
            float lim90 = m_ldf32(m, 0x039d6384u); // 90.0f
            // `fcmp s1, s2; b.pl skip` -> take body only when ordered adeg < 90.0f
            if (adeg < lim90) {
                int64_t a_idx = t50_fcvtzs_i64_f32(deg * m_ldf32(m, 0x039d6388u));
                c->x[0] = (uint64_t)a_idx;
                t50_call_hle(c, hle_game_0101c3a0, 0x0101c3a0ull, 0x01e1a6f4ull);
                float cosv = t50_v_get_f32(c, 0u);
                float t    = 1.0f - cosv;
                float c04  = m_ldf32(m, 0x039d62b0u); // 0.4f
                float c06  = m_ldf32(m, 0x039d5e28u); // 0.6f
                float f1   = (t50_fmin_s(t, 1.0f) * c04) + c06;
                mul = (t < 0.0f) ? c06 : f1;
            }
        }
        s10 = s10 * mul;
    }

    // Slope slowdown check ([x20 + 0x21])
    if (m_ld8(m, x20 + 0x21u) != 0u) {
        c->x[0] = (uint64_t)(m_ldp32(m, x19 + 0x68u) + 0x278u);
        t50_call(c, 0x017bd5d0ull, 0x01e1a740ull);
        float nx = t50_v_get_f32(c, 0u);
        float ny = t50_v_get_f32(c, 1u);
        float nz = t50_v_get_f32(c, 2u);
        m_stf32(m, sp32 + 0x10u, nx);
        m_stf32(m, sp32 + 0x14u, ny);
        m_stf32(m, sp32 + 0x18u, nz);

        float lim98 = m_ldf32(m, 0x039d5fb8u); // 0.98f
        if (ny < lim98) {
            c->x[0] = (uint64_t)(sp32 + 0x10u);
            c->x[8] = (uint64_t)(sp32 + 8u);
            t50_call(c, 0x0101d530ull, 0x01e1a764ull);

            uint32_t ang_off = m_ld32(m, m_ldp32(m, 0x042d6180u));
            m_st32(m, sp32 + 0u, ang_off + m_ld32(m, sp32 + 8u));

            c->x[0] = (uint64_t)(m_ldp32(m, x19 + 0x68u) + 0x2b4u);
            c->x[1] = (uint64_t)sp32;
            t50_call(c, 0x0101d710ull, 0x01e1a78cull);

            float deg   = t50_v_get_f32(c, 0u);
            float adeg  = (deg < 0.0f) ? t50_fneg_s(deg) : deg;
            float lim90 = m_ldf32(m, 0x039d6384u);
            if (adeg < lim90) {
                int64_t a_idx = t50_fcvtzs_i64_f32(deg * m_ldf32(m, 0x039d6388u));
                c->x[0] = (uint64_t)a_idx;
                t50_call_hle(c, hle_game_0101c3a0, 0x0101c3a0ull, 0x01e1a7bcull);
                float s11  = t50_v_get_f32(c, 0u);
                float r_nx = m_ldf32(m, sp32 + 0x10u);
                float r_nz = m_ldf32(m, sp32 + 0x18u);
                float hlen = t50_sqrtf_exact(c, (r_nx * r_nx) + (r_nz * r_nz), 0x01e1a7e8ull);
                float diff = 1.0f - hlen;
                float prod = s11 * diff;
                float ap   = (prod < 0.0f) ? t50_fneg_s(prod) : prod;
                float fac  = (ap * m_ldf32(m, 0x039d6328u)) + m_ldf32(m, 0x039d5dbcu); // *0.2f + 0.8f
                s10 = s10 * fac;
            }
        }
    }

    // Secondary angle clamp ([x20 + 0x20])
    if (m_ld8(m, x20 + 0x20u) != 0u) {
        c->x[0] = (uint64_t)m_ld32(m, x19 + 0x1100u);
        c->x[1] = (uint64_t)m_ld32(m, x19 + 0x230u);
        t50_call(c, 0x017ccbc0ull, 0x01e1a830ull);
        if ((c->x[0] & 1ull) != 0ull) {
            float d0 = m_ldf32(m, x20 + 0x10u);
            float ad = (d0 < 0.0f) ? t50_fneg_s(d0) : d0;
            if (ad < m_ldf32(m, 0x039d6148u)) { // 45.0f
#ifndef GAME_HOT_HLE_STANDALONE
                float cap_spd = p_720;
#else
                c->x[0] = (uint64_t)x19;
                t50_call(c, 0x01db15e0ull, 0x01e1a85cull);
                float cap_spd = t50_v_get_f32(c, 0u);
#endif
                if (s10 > cap_spd) {
                    s10 = cap_spd;
                }
            }
        }
    }

    // Minimum speed clamp ([x20 + 4] != 0 && [x20 + 0x24] >= 5)
    if (m_ld8(m, x20 + 4u) != 0u && (int32_t)m_ld32(m, x20 + 0x24u) >= 5) {
#ifndef GAME_HOT_HLE_STANDALONE
        float min_spd = t50_read_param_f32(c, cfg, 0x690u, 0x01e1a890ull);
#else
        t50_call(c, 0x01da7550ull, 0x01e1a87cull);
        float min_spd = t50_read_param_f32(c, (uint32_t)c->x[0], 0x690u, 0x01e1a890ull);
#endif
        if (s10 < min_spd) {
            s10 = min_spd;
        }
    }

    uint32_t cnt_ef8 = m_ld32(m, x19 + 0xef8u);
    if (cnt_ef8 != 0u) {
        m_st32(m, x19 + 0xef8u, cnt_ef8 - 1u);
    }

    float stick_mag = m_ldf32(m, x20 + 8u);
    float abs_s10   = (s10 < 0.0f) ? t50_fneg_s(s10) : s10;
    // `fcmp stick_mag, 0.1f; b.le clear` -> only enter if ordered stick_mag > 0.1f
    // `fcmp abs_s10, 1.19209e-7f; b.ls inc` -> enter inc if ordered abs_s10 <= eps
    if (stick_mag > m_ldf32(m, 0x039d5e88u) && abs_s10 <= m_ldf32(m, 0x039d6484u)) {
        uint32_t c_ef4 = m_ld32(m, x19 + 0xef4u) + 1u;
        m_st32(m, x19 + 0xef4u, c_ef4);
        if (c_ef4 >= 6u) {
            m_st32(m, x19 + 0xef8u, c_ef4);
        }
    } else {
        m_st32(m, x19 + 0xef4u, 0u);
    }

    float cur_spd = m_ldf32(m, x20 + 0u);
    float acc     = (s10 > cur_spd) ? s8 : s9;

    c->x[0] = (uint64_t)x19;
    t50_v_set_f32_zero_hi(c, 0u, s10);
    t50_v_set_f32_zero_hi(c, 1u, acc);
    t50_call(c, 0x01db0e90ull, 0x01e1a930ull);

    c->x[0] = (uint64_t)x19;
    t50_call(c, 0x01dac360ull, 0x01e1a938ull);

    t50_v_set_u32_zero_hi(c, 0u, m_ld32(m, x19 + 0xf50u));
    c->sp = saved_sp;
}

// 13. 0x01ea7780 (332 insns): Player push-item 3x3 scan
ACNH_HOT void hle_game_01ea7780(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x21 = (uint32_t)c->x[1];
    uint32_t x20 = (uint32_t)c->x[2];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x1a0ull);
    c->sp = (uint64_t)sp32;

    float sx = m_ldf32(m, x20 + 0u);
    float sy = m_ldf32(m, x20 + 4u);
    float sl = t50_sqrtf_exact(c, (sx * sx) + (sy * sy), 0x01ea7bfcull);

    // `fcmp sl, 0.2f; b.le reset` -> enter scan only when ordered sl > 0.2f
    if (!(sl > m_ldf32(m, 0x039d6328u))) {
        m_st64(m, x19 + 8u, 0xffffffffffffffffull);
        // Inlined 0x01804f80(x19 + 0x18)
        m_st32(m, x19 + 0x20u, m_ld32(m, x19 + 0x24u));
        m_st8(m, x19 + 0x2du, 0u);
        m_st32(m, x19 + 0x10u, m_ld32(m, m_ldp32(m, 0x042d1430u)));
        c->sp = saved_sp;
        return;
    }

    uint32_t comp = m_ldp32(m, x21 + 0x68u);
    float px = m_ldf32(m, comp + 0x278u);
    float py = m_ldf32(m, comp + 0x27cu);
    float pz = m_ldf32(m, comp + 0x280u);
    m_stf32(m, sp32 + 0xa0u, px);
    m_stf32(m, sp32 + 0xa4u, py);
    m_stf32(m, sp32 + 0xa8u, pz);

    // Inlined 0x0152bd40(sp+0x78, pos, 3, 3): half = (3*0.5*5.0) - (5.0*0.5) = 5.0f exact!
    int32_t min_x = t50_f_to_grid5(px - 5.0f);
    int32_t min_z = t50_f_to_grid5(pz - 5.0f);
    int32_t max_x = (int32_t)((uint32_t)min_x + 2u);
    int32_t max_z = (int32_t)((uint32_t)min_z + 2u);

    float lim_dist = m_ldf32(m, 0x039d5c34u); // 10.2f
    float lim_dot  = m_ldf32(m, 0x039d5f30u); // 0.95f
    uint32_t found = 0u;

    // Exact forward UnitBoxIterator order: Z outer [min_z..max_z], X inner [min_x..max_x]
    for (int32_t tz = min_z; tz <= max_z && !found; tz++) {
        for (int32_t tx = min_x; tx <= max_x && !found; tx++) {
            // Inlined 0x01a13860(stage_idx = 0) + 0x01a14d00(stage_idx = 0, layer = 0)
            uint32_t fm     = m_ldp32(m, m_ldp32(m, 0x042d1ba8u));
            uint32_t stage0 = m_ldp32(m, fm + 0x1c0u);
            if (__builtin_expect(stage0 == 0u, 0)) continue;

            uint32_t org_va = sp32 + 0xe8u; // x29 - 0xa8
            m_st64(m, org_va + 0u, m_ld64(m, 0x042e4368u) + 0x10ull);
            m_st64(m, org_va + 8u, 0ull);

            uint64_t item_ptr = t50_helper_01a14d00(m, 0u, 0u, tx, tz, org_va);
            int16_t  item_id  = (int16_t)m_ld16(m, (uint32_t)item_ptr);
            if (__builtin_expect(item_id == (int16_t)-2, 1)) continue; // 0xfffe empty tile!

            if (t50_helper_01f58f20(m, (uint32_t)item_ptr) == 0u) continue;

            c->x[0] = item_ptr;
            t50_call(c, 0x017ba460ull, 0x01ea794cull);
            if ((c->x[0] & 1ull) == 0ull) continue;

            // Save item copy at [x29 - 0xb0] (sp32 + 0xe0)
            uint32_t it_copy = sp32 + 0xe0u;
            m_st16(m, it_copy + 0u, m_ld16(m, (uint32_t)item_ptr + 0u));
            m_st8(m,  it_copy + 2u, m_ld8(m,  (uint32_t)item_ptr + 2u));
            m_st8(m,  it_copy + 3u, m_ld8(m,  (uint32_t)item_ptr + 3u));
            m_st32(m, it_copy + 4u, m_ld32(m, (uint32_t)item_ptr + 4u));

            // Center of origin tile: (org_x * 5 + 2.5) + 2.5, (org_z * 5 + 2.5) + 2.5
            int32_t ox = (int32_t)m_ld32(m, org_va + 8u);
            int32_t oz = (int32_t)m_ld32(m, org_va + 0xcu);
            float cx = ((float)ox * 5.0f + 2.5f) + 2.5f;
            float cz = ((float)oz * 5.0f + 2.5f) + 2.5f;

            float ddx = cx - px;
            float ddz = cz - pz;
            float dist = t50_sqrtf_exact(c, (ddx * ddx) + (ddz * ddz), 0x01ea7a20ull);
            // `fcmp dist, 10.2f; b.pl continue` -> enter only when ordered dist < 10.2f
            if (!(dist < lim_dist)) continue;

            // Copy item to [x19 + 0x38]
            m_st16(m, x19 + 0x38u, m_ld16(m, it_copy + 0u));
            m_st8(m,  x19 + 0x3au, m_ld8(m,  it_copy + 2u));
            m_st8(m,  x19 + 0x3bu, m_ld8(m,  it_copy + 3u));
            m_st32(m, x19 + 0x3cu, m_ld32(m, it_copy + 4u));

            // Write target center at [sp + 0xb0..0xb8] (needed by 0x0101cf00 below!)
            m_stf32(m, sp32 + 0xb0u, cx);
            m_stf32(m, sp32 + 0xb8u, cz);

            // Normalize (ddx, 0, ddz)
            float n14 = ddx, n15 = 0.0f, n13 = ddz;
            float l1  = t50_sqrtf_exact(c, ((ddx * ddx) + 0.0f) + (ddz * ddz), 0x01ea7ad4ull);
            if (l1 > 0.0f) {
                float inv = 1.0f / l1;
                n14 = ddx * inv;
                n15 = inv * 0.0f;
                n13 = ddz * inv;
            }

            // Normalize stick (stx, 0, -sty)
            float stx = m_ldf32(m, x20 + 0u);
            float sty = m_ldf32(m, x20 + 4u);
            float l2  = t50_sqrtf_exact(c, ((stx * stx) + 0.0f) + (sty * sty), 0x01ea7b38ull);
            float s10 = stx, s0_y = 0.0f, s1_z = t50_fneg_s(sty);
            if (l2 > 0.0f) {
                float inv = 1.0f / l2;
                s10  = stx * inv;
                s0_y = inv * 0.0f;
                s1_z = inv * s1_z;
            }

            float dot = (n13 * s1_z) + ((n15 * s0_y) + (n14 * s10));
            // `fcmp dot, 0.95f; b.le continue` -> enter only when ordered dot > 0.95f
            if (!(dot > lim_dot)) continue;

            if ((int32_t)m_ld32(m, x19 + 8u) == ox && (int32_t)m_ld32(m, x19 + 0xcu) == oz) {
                // Inlined 0x01804fd0(x19 + 0x18)
                uint32_t tmr = x19 + 0x18u;
                if (m_ld8(m, tmr + 0x15u) != 0u) {
                    uint32_t tvt = m_ldp32(m, tmr);
                    uint64_t tfn = m_ld64(m, tvt + ((m_ld8(m, tmr + 0x14u) != 0u) ? 8u : 0u));
                    c->x[0] = (uint64_t)tmr;
                    t50_call(c, tfn, 0x01805018ull);
                    m_st32(m, tmr + 8u, (uint32_t)c->x[0]);
                }
                c->x[0] = (uint64_t)(sp32 + 0xa0u);
                c->x[1] = (uint64_t)(sp32 + 0xb0u);
                t50_call(c, 0x0101cf00ull, 0x01ea7ba4ull);
                c->x[0] = (uint64_t)(uint32_t)c->x[0];
                c->x[8] = (uint64_t)org_va;
                t50_call(c, 0x0101cf80ull, 0x01ea7bb0ull);
                uint32_t ang_base = m_ld32(m, m_ldp32(m, 0x042d6180u));
                m_st32(m, x19 + 0x10u, ang_base + m_ld32(m, org_va));
            } else {
                m_st32(m, x19 + 8u,  (uint32_t)ox);
                m_st32(m, x19 + 0xcu, (uint32_t)oz);
                // Inlined 0x01804f90(x19 + 0x18, 10)
                uint32_t tmr = x19 + 0x18u;
                m_st8(m, tmr + 0x15u, 0u);
                m_st32(m, tmr + 8u, m_ld32(m, tmr + 0xcu));
                c->x[0] = (uint64_t)tmr;
                c->x[1] = 0ull;
                c->x[2] = 0ull;
                c->x[3] = 0xaull;
                t50_call(c, 0x0266a3c0ull, 0x01804fbcull);
                m_st8(m, tmr + 0x15u, 1u);
            }
            found = 1u;
        }
    }

    if (!found) {
        m_st64(m, x19 + 8u, 0xffffffffffffffffull);
        m_st32(m, x19 + 0x20u, m_ld32(m, x19 + 0x24u));
        m_st8(m, x19 + 0x2du, 0u);
        m_st32(m, x19 + 0x10u, m_ld32(m, m_ldp32(m, 0x042d1430u)));
    }

    c->sp = saved_sp;
}

// ============================================================================
// Group 4 — FieldCol Edge & Tile Classification (3 PCs)
// ============================================================================

// Helper: base-only attribute byte at (gx, gz, off), 0 on OOB / null cell
ACNH_ALWAYS_INLINE uint32_t t50_fc_base_attr(const uint8_t *m, uint32_t col,
                                              int32_t gx, int32_t gz, uint32_t off) {
    if (gx < 0 || gz < 0) return 0u;
    uint32_t gw = m_ld32(m, col + 0x30u);
    if (gw <= (uint32_t)gx) return 0u;
    uint32_t gh = m_ld32(m, col + 0x34u);
    if (gh <= (uint32_t)gz) return 0u;
    uint32_t idx = gw * (uint32_t)gz + (uint32_t)gx;
    if (m_ld32(m, col + 0x40u) <= idx) return 0u;
    uint64_t base_arr = m_ld64(m, col + 0x48u);
    uint64_t cell     = base_arr + (uint64_t)((int64_t)(int32_t)idx * 0x34ll);
    if (cell == 0ull) return 0u;
    return (uint32_t)m_ld8(m, (uint32_t)cell + off);
}

// Helper: overlay-else-base attribute byte at (gx, gz, off), 0 on OOB
ACNH_ALWAYS_INLINE uint32_t t50_fc_ov_attr(const uint8_t *m, uint32_t col,
                                            int32_t gx, int32_t gz, uint32_t off) {
    if (gx < 0 || gz < 0) return 0u;
    uint32_t gw = m_ld32(m, col + 0x30u);
    if (gw <= (uint32_t)gx) return 0u;
    uint32_t gh = m_ld32(m, col + 0x34u);
    if (gh <= (uint32_t)gz) return 0u;
    uint32_t idx    = gw * (uint32_t)gz + (uint32_t)gx;
    uint64_t ov_arr = m_ld64(m, col + 0x58u);
    if (ov_arr != 0ull && m_ld32(m, col + 0x50u) > idx) {
        uint32_t ov_cell = (uint32_t)(ov_arr + (uint64_t)((int64_t)(int32_t)idx * 0x34ll));
        uint32_t b       = (uint32_t)m_ld8(m, ov_cell + off);
        if (b != 7u) return b;
    }
    if (m_ld32(m, col + 0x40u) > idx) {
        uint32_t b_cell = (uint32_t)(m_ld64(m, col + 0x48u) + (uint64_t)((int64_t)(int32_t)idx * 0x34ll));
        return (uint32_t)m_ld8(m, b_cell + off);
    }
    return 0u;
}

// Shared implementation for 0x01179f90 (qA=0x32, fn=0x01177410) & 0x0117a5c0 (qA=0x30, fn=0x01176fd0)
static uint32_t t50_helper_fc_check_edge(
    Cpu *c, uint32_t col, uint32_t pos_va, uint32_t qA_off,
    void (*fn_edge)(Cpu *), uint64_t edge_pc, uint64_t lr_7e50, uint64_t lr_edge) {
    const uint8_t *m = c->mem;
    int32_t gx = (int32_t)m_ld32(m, pos_va + 8u);
    int32_t gz = (int32_t)m_ld32(m, pos_va + 0xcu);

    uint32_t w21 = 0u;
    // Step 1: (base[0x33]==0x1d && base[qA]==0x2e) || (0x01177e50 && fn_edge)
    if (t50_fc_base_attr(m, col, gx, gz, 0x33u) == 0x1du &&
        t50_fc_base_attr(m, col, gx, gz, qA_off) == 0x2eu) {
        w21 = 1u;
    } else {
        c->x[0] = (uint64_t)col;
        c->x[1] = (uint64_t)pos_va;
        t50_call_hle(c, hle_game_01177e50, 0x01177e50ull, lr_7e50);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)col;
            c->x[1] = (uint64_t)pos_va;
#ifndef GAME_HOT_HLE_STANDALONE
            t50_call_hle(c, fn_edge, edge_pc, lr_edge);
#else
            (void)fn_edge;
            t50_call(c, edge_pc, lr_edge);
#endif
            if ((c->x[0] & 1ull) != 0ull) {
                w21 = 1u;
            }
        }
    }

    // Re-read gx, gz after calls (in case pos_va aliases anything)
    gx = (int32_t)m_ld32(m, pos_va + 8u);
    gz = (int32_t)m_ld32(m, pos_va + 0xcu);

    // Step 2: ov[qA] == 0x25 && ov[0x33] != 0x25 -> w21 = 2
    uint32_t aA = t50_fc_ov_attr(m, col, gx, gz, qA_off);
    uint32_t aB = t50_fc_ov_attr(m, col, gx, gz, 0x33u);
    if (aA == 0x25u && aB != 0x25u) {
        w21 = 2u;
    }
    // Step 3: ov[qA] == 0x2b && ov[0x33] == 0x29 -> w21 = 2
    if (aA == 0x2bu && aB == 0x29u) {
        w21 = 2u;
    }
    // Step 4: ov[qA] == 0x08 && ov[0x33] != 0x08 -> w21 = 4
    if (aA == 0x08u && aB != 0x08u) {
        w21 = 4u;
    }
    return w21;
}

// 14. 0x01179f90 (393 insns): FieldCol::checkEdgeSE
ACNH_HOT void hle_game_01179f90(Cpu *c) {
#ifndef GAME_HOT_HLE_STANDALONE
    void (*fn)(Cpu *) = hle_game_01177410;
#else
    void (*fn)(Cpu *) = NULL;
#endif
    c->x[0] = (uint64_t)t50_helper_fc_check_edge(
        c, (uint32_t)c->x[0], (uint32_t)c->x[1], 0x32u,
        fn, 0x01177410ull, 0x0117a0c0ull, 0x0117a0d0ull);
}

// 15. 0x0117a5c0 (393 insns): FieldCol::checkEdgeNE
ACNH_HOT void hle_game_0117a5c0(Cpu *c) {
#ifndef GAME_HOT_HLE_STANDALONE
    void (*fn)(Cpu *) = hle_game_01176fd0;
#else
    void (*fn)(Cpu *) = NULL;
#endif
    c->x[0] = (uint64_t)t50_helper_fc_check_edge(
        c, (uint32_t)c->x[0], (uint32_t)c->x[1], 0x30u,
        fn, 0x01176fd0ull, 0x0117a6f0ull, 0x0117a700ull);
}

// Helper for 0x01180d20: exact 3-float span matching `fcsel mi/gt` sequence (NaN-exact!)
ACNH_ALWAYS_INLINE float t50_tri_span3(float a, float b, float d) {
    // Matches: s6=a, s4=b, s5=d (or s2=a, s1=b, s0=d)
    float s7  = (a < d) ? a : d;
    float s16 = (a > d) ? a : d;
    float s17 = (b < d) ? b : d;
    float s5  = (b > d) ? b : d;
    float mn  = (a < b) ? s7  : s17;
    float mx  = (a > b) ? s16 : s5;
    return mx - mn;
}

// Helper for 0x01180d20: neighbor edge cliff/step bit (bits 8, 9, 10, 11)
static void t50_fc_neighbor_bit(
    Cpu *c, uint32_t col, uint32_t flags_va, uint32_t pos_va, uint32_t cell_va,
    uint32_t sp32, int32_t nx, int32_t nz, uint32_t bit_idx,
    uint32_t nbr_mat_off, uint32_t nbr_tri_off,
    uint32_t cur_mat_off, uint32_t cur_tri_off,
    void (*fn_chk)(Cpu *), uint64_t chk_pc, uint64_t lr_chk) {
    uint8_t *m = c->mem;

    // Clear bit_idx in [flags_va]
    m_st32(m, flags_va, m_ld32(m, flags_va) & ~(1u << bit_idx));

    // Construct neighbor UnitPos at [sp32] (inlined 0x0152b340)
    m_st64(m, sp32 + 0u, m_ld64(m, 0x042e4368u) + 0x10ull);
    m_st32(m, sp32 + 8u, (uint32_t)nx);
    m_st32(m, sp32 + 0xcu, (uint32_t)nz);

    if (nx < 0 || nz < 0) return;
    uint32_t gw = m_ld32(m, col + 0x30u);
    if (gw <= (uint32_t)nx) return;
    uint32_t gh = m_ld32(m, col + 0x34u);
    if (gh <= (uint32_t)nz) return;

    uint32_t idx    = gw * (uint32_t)nz + (uint32_t)nx;
    uint64_t ov_arr = m_ld64(m, col + 0x58u);
    uint32_t nbr_tri_va = 0u;
    uint32_t nbr_mat    = 0u;
    int      used_ov    = 0;
    if (ov_arr != 0ull && m_ld32(m, col + 0x50u) > idx) {
        uint32_t ov_c = (uint32_t)(ov_arr + (uint64_t)((int64_t)(int32_t)idx * 0x34ll));
        uint32_t om   = (uint32_t)m_ld8(m, ov_c + nbr_mat_off);
        if (om != 7u) {
            nbr_mat    = om;
            nbr_tri_va = ov_c + nbr_tri_off;
            used_ov    = 1;
        }
    }
    if (!used_ov) {
        uint32_t b_c = (uint32_t)(m_ld64(m, col + 0x48u) + (uint64_t)((int64_t)(int32_t)idx * 0x34ll));
        nbr_mat    = (uint32_t)m_ld8(m, b_c + nbr_mat_off);
        nbr_tri_va = b_c + nbr_tri_off;
    }

    c->x[0] = (uint64_t)col;
    c->x[1] = (uint64_t)m_ld8(m, cell_va + cur_mat_off);
    c->x[2] = (uint64_t)nbr_mat;
    c->x[3] = (uint64_t)pos_va;
    c->x[4] = (uint64_t)sp32;
    c->x[5] = 0ull;
#ifndef GAME_HOT_HLE_STANDALONE
    t50_call_hle(c, fn_chk, chk_pc, lr_chk);
#else
    (void)fn_chk;
    t50_call(c, chk_pc, lr_chk);
#endif
    if ((uint32_t)c->x[0] != 0u) return;

    float s0 = m_ldf32(m, nbr_tri_va + 8u);
    float s4 = m_ldf32(m, cell_va + cur_tri_off + 4u);
    float s2 = s0 - s4;
    if (s2 > 1.25f) return;

    float s1 = m_ldf32(m, nbr_tri_va + 4u);
    float s5 = m_ldf32(m, cell_va + cur_tri_off + 8u);
    float s3 = s1 - s5;
    if (s3 > 1.25f) return;

    float s6    = m_ldf32(m, cell_va + cur_tri_off + 0u);
    float span1 = t50_tri_span3(s6, s4, s5);
    float thr   = m_ldf32(m, col + 0x28u);
    if (span1 < thr) {
        if (s2 < -1.25f || s3 < -1.25f) return;
        float n0    = m_ldf32(m, nbr_tri_va + 0u);
        float span2 = t50_tri_span3(n0, s1, s0);
        // `fcmp span2, thr; b.pl return` -> only continue when ordered span2 < thr
        if (!(span2 < thr)) return;
    }

    // Check bit 6 of neighbor tile flags array at [col + 0x60 / +0x68]
    int32_t rx = (int32_t)m_ld32(m, sp32 + 8u);
    int32_t rz = (int32_t)m_ld32(m, sp32 + 0xcu);
    if (rx >= 0 && rz >= 0) {
        uint32_t gw2 = m_ld32(m, col + 0x30u);
        uint32_t gh2 = m_ld32(m, col + 0x34u);
        if (gw2 > (uint32_t)rx && gh2 > (uint32_t)rz) {
            uint32_t idx2 = gw2 * (uint32_t)rz + (uint32_t)rx;
            if (m_ld32(m, col + 0x60u) > idx2) {
                uint64_t f_arr = m_ld64(m, col + 0x68u);
                uint64_t f_ptr = f_arr + (uint64_t)((int64_t)(int32_t)idx2 << 2);
                if (f_ptr != 0ull && (m_ld32(m, (uint32_t)f_ptr) & (1u << 6)) != 0u) {
                    return;
                }
            }
        }
    }

    m_st32(m, flags_va, m_ld32(m, flags_va) | (1u << bit_idx));
}

// 16. 0x01180d20 (752 insns): FieldCol::classifyTileFlags (direct calls to ALL 12 FieldCol HLEs!)
ACNH_HOT void hle_game_01180d20(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t col      = (uint32_t)c->x[0];
    uint32_t pos_va   = (uint32_t)c->x[1];
    uint32_t flags_va = (uint32_t)c->x[2];
    uint32_t cell_va  = (uint32_t)c->x[3];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x70ull);
    c->sp = (uint64_t)sp32;

    uint32_t e0 = 0u, e1 = 0u, e2 = 0u, e3 = 0u, all_flat = 1u;
    if ((m_ld32(m, flags_va) & 1u) == 0u) {
        float y0  = m_ldf32(m, cell_va + 0x00u);
        float y8  = m_ldf32(m, cell_va + 0x08u);
        float yc  = m_ldf32(m, cell_va + 0x0cu);
        float y10 = m_ldf32(m, cell_va + 0x10u);
        float d0a = yc - y0;
        float d0b = y10 - y8;
        // `fcmp d0a, 1.25; fccmp d0b, 1.25, #0, le; b.le chk_neg`
        // Note: `le` is true iff ordered <=; NaN does NOT take `le` (sets e0=1!)
        if (!(d0a <= 1.25f) || !(d0b <= 1.25f)) {
            e0 = 1u;
        } else {
            e0 = ((d0a < -1.25f) || (d0b < -1.25f)) ? 1u : 0u;
        }

        float y14 = m_ldf32(m, cell_va + 0x14u);
        float y18 = m_ldf32(m, cell_va + 0x18u);
        float y1c = m_ldf32(m, cell_va + 0x1cu);
        float d1a = y18 - yc;
        float d1b = y1c - y14;
        if (!(d1a <= 1.25f) || !(d1b <= 1.25f)) {
            e1 = 1u;
        } else {
            e1 = ((d1a < -1.25f) || (d1b < -1.25f)) ? 1u : 0u;
        }

        float y24 = m_ldf32(m, cell_va + 0x24u);
        float d2a = y24 - y18;
        if (d2a > 1.25f) {
            e2 = 1u;
        } else {
            float d2b = m_ldf32(m, cell_va + 0x28u) - m_ldf32(m, cell_va + 0x20u);
            if (d2b > 1.25f) {
                e2 = 1u;
            } else {
                e2 = ((d2a < -1.25f) || (d2b < -1.25f)) ? 1u : 0u;
            }
        }

        float d3a = y0 - y24;
        if (d3a > 1.25f) {
            e3 = 1u;
        } else {
            float d3b = m_ldf32(m, cell_va + 0x04u) - m_ldf32(m, cell_va + 0x2cu);
            if (d3b > 1.25f) {
                e3 = 1u;
            } else {
                e3 = ((d3a < -1.25f) || (d3b < -1.25f)) ? 1u : 0u;
            }
        }

        all_flat = ((e0 | e1 | e2 | e3) ^ 1u) & 1u;
    }

    uint32_t w23 = 1u;
    if (e0 == 0u) {
        c->x[0] = (uint64_t)col;
        c->x[1] = (uint64_t)pos_va;
        t50_call_hle(c, hle_game_01178050, 0x01178050ull, 0x01180e9cull);
        if ((uint32_t)c->x[0] == 0u) {
            c->x[0] = (uint64_t)col;
            c->x[1] = (uint64_t)pos_va;
            t50_call_hle(c, hle_game_01178690, 0x01178690ull, 0x01180ed0ull);
            w23 = ((uint32_t)c->x[0] != 0u) ? 1u : 0u;
        }
    }

    uint32_t w27 = 1u;
    if (e1 == 0u) {
        c->x[0] = (uint64_t)col;
        c->x[1] = (uint64_t)pos_va;
        t50_call_hle(c, hle_game_01178cd0, 0x01178cd0ull, 0x01180ef0ull);
        if ((uint32_t)c->x[0] == 0u) {
            c->x[0] = (uint64_t)col;
            c->x[1] = (uint64_t)pos_va;
            t50_call_hle(c, hle_game_01179310, 0x01179310ull, 0x01180f34ull);
            w27 = ((uint32_t)c->x[0] != 0u) ? 1u : 0u;
        }
    }

    uint32_t w26 = 1u;
    if (e2 == 0u) {
        c->x[0] = (uint64_t)col;
        c->x[1] = (uint64_t)pos_va;
        t50_call_hle(c, hle_game_01179950, 0x01179950ull, 0x01180f10ull);
        if ((uint32_t)c->x[0] == 0u) {
            c->x[0] = (uint64_t)col;
            c->x[1] = (uint64_t)pos_va;
            t50_call_hle(c, hle_game_01179f90, 0x01179f90ull, 0x01180f58ull);
            w26 = ((uint32_t)c->x[0] != 0u) ? 1u : 0u;
        }
    }

    uint32_t w8 = 1u;
    if (e3 == 0u) {
        c->x[0] = (uint64_t)col;
        c->x[1] = (uint64_t)pos_va;
        t50_call_hle(c, hle_game_0117a5c0, 0x0117a5c0ull, 0x01180f78ull);
        if ((uint32_t)c->x[0] == 0u) {
            c->x[0] = (uint64_t)col;
            c->x[1] = (uint64_t)pos_va;
            t50_call_hle(c, hle_game_0117abf0, 0x0117abf0ull, 0x01180fc8ull);
            w8 = ((uint32_t)c->x[0] != 0u) ? 1u : 0u;
        }
    }

    uint32_t fl = m_ld32(m, flags_va);
    // Bit 12: all_flat && !(w23 | w27 | w26 | w8)
    if (all_flat != 0u && ((w23 | w27 | w26 | w8) & 1u) == 0u) {
        fl |= (1u << 12);
    } else {
        fl &= ~(1u << 12);
    }
    // Bit 13: w23 && !w27 && w26 && !w8
    if ((((w23 ^ 1u) | w27 | (w26 ^ 1u) | w8) & 1u) == 0u) {
        fl |= (1u << 13);
    } else {
        fl &= ~(1u << 13);
    }
    // Bit 14: !w23 && w27 && !w26 && w8
    if (((w23 | (w27 ^ 1u) | w26 | (w8 ^ 1u)) & 1u) == 0u) {
        fl |= (1u << 14);
    } else {
        fl &= ~(1u << 14);
    }
    m_st32(m, flags_va, fl);

    int32_t px = (int32_t)m_ld32(m, pos_va + 8u);
    int32_t pz = (int32_t)m_ld32(m, pos_va + 0xcu);

#ifndef GAME_HOT_HLE_STANDALONE
    void (*fn_4070)(Cpu *) = hle_game_01174070;
    void (*fn_4680)(Cpu *) = hle_game_01174680;
    void (*fn_4c90)(Cpu *) = hle_game_01174c90;
    void (*fn_52c0)(Cpu *) = hle_game_011752c0;
#else
    void (*fn_4070)(Cpu *) = NULL;
    void (*fn_4680)(Cpu *) = NULL;
    void (*fn_4c90)(Cpu *) = NULL;
    void (*fn_52c0)(Cpu *) = NULL;
#endif

    // Neighbor North (px, pz-1): bit 8, nbr mat 0x32 / tri 0x18, cur mat 0x30 / tri 0x00, 0x01174070
    t50_fc_neighbor_bit(c, col, flags_va, pos_va, cell_va, sp32,
                        px, (int32_t)((uint32_t)pz - 1u), 8u,
                        0x32u, 0x18u, 0x30u, 0x00u,
                        fn_4070, 0x01174070ull, 0x0118114cull);

    // Re-read pos_va (matches NSO `ldp w8, w2, [x22, #8]`)
    px = (int32_t)m_ld32(m, pos_va + 8u);
    pz = (int32_t)m_ld32(m, pos_va + 0xcu);
    // Neighbor West (px-1, pz): bit 9, nbr mat 0x33 / tri 0x24, cur mat 0x31 / tri 0x0c, 0x01174680
    t50_fc_neighbor_bit(c, col, flags_va, pos_va, cell_va, sp32,
                        (int32_t)((uint32_t)px - 1u), pz, 9u,
                        0x33u, 0x24u, 0x31u, 0x0cu,
                        fn_4680, 0x01174680ull, 0x01181210ull);

    px = (int32_t)m_ld32(m, pos_va + 8u);
    pz = (int32_t)m_ld32(m, pos_va + 0xcu);
    // Neighbor South (px, pz+1): bit 10, nbr mat 0x30 / tri 0x00, cur mat 0x32 / tri 0x18, 0x01174c90
    t50_fc_neighbor_bit(c, col, flags_va, pos_va, cell_va, sp32,
                        px, (int32_t)((uint32_t)pz + 1u), 10u,
                        0x30u, 0x00u, 0x32u, 0x18u,
                        fn_4c90, 0x01174c90ull, 0x011812d4ull);

    px = (int32_t)m_ld32(m, pos_va + 8u);
    pz = (int32_t)m_ld32(m, pos_va + 0xcu);
    // Neighbor East (px+1, pz): bit 11, nbr mat 0x31 / tri 0x0c, cur mat 0x33 / tri 0x24, 0x011752c0
    t50_fc_neighbor_bit(c, col, flags_va, pos_va, cell_va, sp32,
                        (int32_t)((uint32_t)px + 1u), pz, 11u,
                        0x31u, 0x0cu, 0x33u, 0x24u,
                        fn_52c0, 0x011752c0ull, 0x01181398ull);

    c->sp = saved_sp;
}

// ============================================================================
// Group 5 — Bonus Walking p23 FieldCollisionComp (2 PCs)
// ============================================================================

// Inlined 0x01fe8270: get active scene iff its CRC32 == 0x758f7eaf
static uint32_t t50_helper_01fe8270(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t g = m_ldp32(m, m_ldp32(m, 0x042d0c88u));
    if (g == 0u) return 0u;
    uint32_t scene = m_ldp32(m, g + 0x330u);
    if (scene == 0u) return 0u;

    // Inlined 0x02f02870
    uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d08d8u));
    uint32_t idx = m_ld32(m, g + 0x338u);
    uint64_t vfn = m_ld64(m, m_ldp32(m, mgr) + 0x18u);
    c->x[0] = (uint64_t)mgr;
    c->x[1] = (uint64_t)idx;
    t50_call(c, vfn, 0x02f028a0ull);
    uint64_t str_ptr = m_ld64(m, (uint32_t)c->x[0]);

    c->x[0] = str_ptr;
    c->x[1] = 0ull;
    t50_call_hle(c, hle_game_01001bf0, 0x01001bf0ull, 0x01fe828cull);
    if ((uint32_t)c->x[0] != 0x758f7eafu) return 0u;

    uint32_t g2 = m_ldp32(m, m_ldp32(m, 0x042d0c88u));
    return (g2 != 0u) ? m_ldp32(m, g2 + 0x330u) : 0u;
}

// 17. 0x0115cde0 (101 insns, Bonus p23): FieldCollisionComp::addBridgeBoxes
ACNH_HOT void hle_game_0115cde0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[1];

    // Inlined 0x023474d0
    uint32_t g_234 = m_ldp32(m, m_ldp32(m, 0x042e1610u));
    uint32_t ok_234 = (g_234 != 0u && m_ld32(m, g_234 + 0x590u) != 0u) ? 1u : 0u;
    if (ok_234 == 0u && m_ld8(m, x19 + 0x4cc1u) == 0u) {
        return;
    }

    uint32_t scene = t50_helper_01fe8270(c);
    if (scene == 0u) return;

    uint32_t cnt = m_ld32(m, scene + 0x260u);
    if (cnt == 0u) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x90ull);
    c->sp = (uint64_t)sp32;

    float deg_to_rad = m_ldf32(m, 0x039d5eccu); // 0.017453292f
    float deg_to_idx = m_ldf32(m, 0x039d6388u); // 11930465.0f
    uint32_t x23     = m_ldp32(m, 0x042d1c88u);

    uint32_t i = 0u;
    do {
        // Inlined 0x01fec4a0(i) -> 0x02967d30(scene + 0x250, i)
        uint32_t obj = 0u;
        uint32_t list_cnt = m_ld32(m, scene + 0x260u);
        if (i < list_cnt) {
            uint32_t node = m_ldp32(m, scene + 0x258u);
            for (uint32_t k = 0u; k < i; k++) {
                node = m_ldp32(m, node + 8u);
            }
            if (node != 0u) {
                obj = node - 0x40u;
            }
        }

        if (obj != 0u) {
            int skip = 0;
            if ((m_ld32(m, x19 + 0x4ca0u) & (1u << 12)) != 0u) {
                uint32_t kind = m_ld32(m, obj + 0x34u);
                if (kind != 2u && kind != 1u && kind != 4u && kind != 3u) {
                    skip = 1;
                }
            }
            if (!skip) {
                // Copy pos [obj+0xc..+0x14] to [sp+0x30..+0x38]
                m_st32(m, sp32 + 0x30u, m_ld32(m, obj + 0xcu));
                m_st32(m, sp32 + 0x34u, m_ld32(m, obj + 0x10u));
                m_st32(m, sp32 + 0x38u, m_ld32(m, obj + 0x14u));

                // Box extents [sp+0x20..+0x28] = (obj+0x18, 20.0f, obj+0x1c)
                m_st32(m, sp32 + 0x20u, m_ld32(m, obj + 0x18u));
                m_st32(m, sp32 + 0x24u, 0x41a00000u); // 20.0f
                m_st32(m, sp32 + 0x28u, m_ld32(m, obj + 0x1cu));

                float yaw_f = (float)m_ld32(m, obj + 0x20u); // ucvtf s0, s0
                float rad_y = yaw_f * deg_to_rad;
                int64_t ang = t50_fcvtzs_i64_f32(yaw_f * deg_to_idx);

                m_st32(m, sp32 + 0x10u, 0u);
                m_stf32(m, sp32 + 0x14u, rad_y);
                m_st32(m, sp32 + 0x18u, 0u);

                // sp+0x58 = x29 - 0x28 (sp32 + 0x80 - 0x28 = sp32 + 0x58)
                uint32_t ang_va = sp32 + 0x58u;
                m_st32(m, ang_va, (uint32_t)ang);
                m_st64(m, sp32 + 0u, 0ull);
                m_st32(m, sp32 + 8u, 0u);

                c->x[0] = (uint64_t)ang_va;
                c->x[1] = (uint64_t)sp32;
                t50_call_hle(c, hle_game_0101cbd0, 0x0101cbd0ull, 0x0115cf00ull);

                float px = m_ldf32(m, sp32 + 0x30u) + m_ldf32(m, sp32 + 0x00u);
                float py = m_ldf32(m, sp32 + 0x34u) + m_ldf32(m, sp32 + 0x04u);
                float pz = m_ldf32(m, sp32 + 0x38u) + m_ldf32(m, sp32 + 0x08u);
                m_stf32(m, sp32 + 0x30u, px);
                m_stf32(m, sp32 + 0x34u, py);
                m_stf32(m, sp32 + 0x38u, pz);

                c->x[0] = (uint64_t)x19;
                c->x[1] = (uint64_t)(sp32 + 0x20u);
                c->x[2] = (uint64_t)(sp32 + 0x10u);
                c->x[3] = (uint64_t)(sp32 + 0x30u);
                c->x[4] = 0x80ull;
                c->x[5] = (uint64_t)m_ld32(m, x23);
                c->x[6] = 0ull;
                t50_call(c, 0x01159e40ull, 0x0115cf44ull);
            }
        }
        i++;
        cnt = m_ld32(m, scene + 0x260u);
    } while (i < cnt);

    c->sp = saved_sp;
}

// 18. 0x011714b0 (27 insns, Bonus p23): FieldCollisionComp::addItemBoxClamped
ACNH_HOT void hle_game_011714b0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t x8  = (uint32_t)c->x[1];
    uint32_t x2  = (uint32_t)c->x[2];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x20ull);
    c->sp = (uint64_t)sp32;

    m_st64(m, sp32 + 0u, m_ld64(m, x0 + 0x20u));
    m_st32(m, sp32 + 8u, m_ld32(m, x0 + 0x28u));
    // `fcmp y, 10.0f; b.pl skip` -> clamp only when ordered y < 10.0f
    if (m_ldf32(m, sp32 + 4u) < 10.0f) {
        m_st32(m, sp32 + 4u, 0x41200000u); // 10.0f
    }

    c->x[0] = (uint64_t)x8;
    c->x[1] = (uint64_t)sp32;
    c->x[2] = (uint64_t)(x0 + 0x2cu);
    c->x[3] = (uint64_t)(x0 + 0x38u);
    c->x[4] = (uint64_t)m_ld32(m, x0 + 0x44u) | 0x80ull;
    c->x[5] = (uint64_t)m_ld32(m, x2);
    c->x[6] = (uint64_t)(x0 + 0x48u);
    t50_call(c, 0x01159e40ull, 0x01171510ull);

    c->sp = saved_sp;
}

// ============================================================================
// Registration table (18 PCs)
// ============================================================================

static const GameHotHleEntry g_game_hot_hle_t50_table[] = {
    // Group 1 — FieldItemAccessor / Item / FieldGrid10 Leaves (4 PCs)
    { 0x01a14d00u, hle_game_01a14d00, "game_01a14d00_FieldItemAccessor_getItemAt" },
    { 0x01f58f20u, hle_game_01f58f20, "game_01f58f20_Item_hasParam" },
    { 0x0156bf80u, hle_game_0156bf80, "game_0156bf80_UnitPos10Box_dtor" },
    { 0x0154cbb0u, hle_game_0154cbb0, "game_0154cbb0_FieldGrid10_isGroundType3" },
    // Group 2 — Camera P2 & FieldGridCull Bounds (3 PCs)
    { 0x01795300u, hle_game_01795300, "game_01795300_WorldMgr_getCamera" },
    { 0x01a0eb70u, hle_game_01a0eb70, "game_01a0eb70_FieldGridCull_setTrapezoidBounds" },
    { 0x0152c330u, hle_game_0152c330, "game_0152c330_UnitBox_setFromCenter" },
    // Group 3 — Player Walk / Stick / Speed / Push-Item HLEs (6 PCs)
    { 0x01e9ec80u, hle_game_01e9ec80, "game_01e9ec80_Stick_getAdjustedMag" },
    { 0x01e9eff0u, hle_game_01e9eff0, "game_01e9eff0_Stick_getAdjustedAngle" },
    { 0x01dacb10u, hle_game_01dacb10, "game_01dacb10_Player_syncActionState" },
    { 0x01e2c510u, hle_game_01e2c510, "game_01e2c510_Player_updateHoldPutState" },
    { 0x01e1a4d0u, hle_game_01e1a4d0, "game_01e1a4d0_Player_calcWalkSpeed" },
    { 0x01ea7780u, hle_game_01ea7780, "game_01ea7780_Player_scanPushItems" },
    // Group 4 — FieldCol Edge & Tile Classification (3 PCs)
    { 0x01179f90u, hle_game_01179f90, "game_01179f90_FieldCol_checkEdgeSE" },
    { 0x0117a5c0u, hle_game_0117a5c0, "game_0117a5c0_FieldCol_checkEdgeNE" },
    { 0x01180d20u, hle_game_01180d20, "game_01180d20_FieldCol_classifyTileFlags" },
    // Group 5 — Bonus Walking p23 FieldCollisionComp (2 PCs)
    { 0x0115cde0u, hle_game_0115cde0, "game_0115cde0_FieldColComp_addBridgeBoxes" },
    { 0x011714b0u, hle_game_011714b0, "game_011714b0_FieldColComp_addItemBoxClamped" },
};

const GameHotHleEntry *game_hot_hle_t50_wave_m_p1_walk_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t50_table) /
                                sizeof(g_game_hot_hle_t50_table[0]));
    }
    return g_game_hot_hle_t50_table;
}

const GameHotHleEntry *game_hot_hle_t50_entries(uint32_t *out_count) {
    return game_hot_hle_t50_wave_m_p1_walk_entries(out_count);
}

#ifndef GAME_HOT_HLE_STANDALONE
void register_game_hot_hle_t50_wave_m_p1_walk(void) {
    uint32_t count = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t50_wave_m_p1_walk_entries(&count);
    for (uint32_t i = 0u; i < count; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}

void game_hot_hle_t50_register(void) {
    register_game_hot_hle_t50_wave_m_p1_walk();
}

void hle_t50_register(void) {
    register_game_hot_hle_t50_wave_m_p1_walk();
}
#endif
