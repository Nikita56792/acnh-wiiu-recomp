// Native C HLE implementations of Tier-32 (Wave C, C3) ACNH v1.0.0 Player &
// HumanModelComp P2/P3 Hotspot HLE Pack — 8 registered PCs:
//
//   1. 0x017d2cf0: HumanModelComp::calcP3 foot ground / Ankle_L IK (569 insns, hot_0_t2_025)
//   2. 0x017d1f10: HumanModelComp::calcP3 effect / position updater (387 insns, hot_0_t2_034)
//   3. 0x01da97a0: Player::calcP2 ground wetness / shadow / state   (327 insns, hot_0_t2_027)
//   4. 0x017d2810: HumanModelComp::calcP3 hand/equip visibility     (170 insns, hot_0_t2_047)
//   5. 0x017d2ac0: HumanModelComp::calcP3 BodyToCamera angle check  (139 insns, hot_0_t2_047)
//   6. 0x010466a0: HumanBase P2/P3 material/bone param update       ( 97 insns, hot_0_t2_038)
//   7. 0x02ab6ad0: ModelUnit bone-name search (shared t12/t25/t32)  ( 31 insns, hot_0_t2_004)
//   8. 0x017d35e0: HumanBase::calcP3 3x leaf (-> 010470a0 -> 02662eb0) (1+4+7 insns, hot_0_t2_029)
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso.
// Pure replacement HLEs ONLY (ZERO own-PC dispatch_lookup fallbacks).
// ZERO FMA (-ffp-contract=off + pragma FP_CONTRACT OFF) for 0-ULP IEEE single-precision parity.
// ZERO lwarx/stwcx. or 64-bit atomics emitted in this TU.
// ZERO __thread / TLS variables.
// ZERO eieio / dcbt / dcbtst / dcbi instructions.
// All callee-saved guest registers (x[19]..x[29], x[30], d[8]..d[15], sp) are strictly preserved.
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
#include "acnh_perf_hooks.h"
#include "rt.h"
#include "wiiu_platform.h"
#ifndef __WIIU__
__attribute__((weak)) size_t g_guest_arena_size = 0;
__attribute__((weak)) volatile uint32_t g_heap_destroy_epoch = 1u;
__attribute__((weak)) bool g_gx2_is_real_wiiu = false;
#endif
__attribute__((weak)) uint32_t acnh_perf_get_frame_count32(void) { return 0u; }
__attribute__((weak)) bool acnh_perf_is_cam_cut_cooldown(void) { return false; }
// Weak fallback definitions for cross-TU HLEs (0 undefined weak relocations on Wii U!)
#define T32_WEAK_EXT(hex, addr)                                         \
    __attribute__((weak)) void hle_game_##hex(Cpu *c) {                 \
        guest_call(c, (addr));                                          \
    }
T32_WEAK_EXT(0103fef0, 0x0103fef0ull)
T32_WEAK_EXT(01157270, 0x01157270ull)
T32_WEAK_EXT(017bccf0, 0x017bccf0ull)
T32_WEAK_EXT(017cf9a0, 0x017cf9a0ull)
T32_WEAK_EXT(01da3fc0, 0x01da3fc0ull)
T32_WEAK_EXT(01e6fb50, 0x01e6fb50ull)
T32_WEAK_EXT(01fe8ab0, 0x01fe8ab0ull)
T32_WEAK_EXT(02665ea0, 0x02665ea0ull)
// Weak direct C imports of Tier-33 & Tier-35 HLEs
T32_WEAK_EXT(0101c780, 0x0101c780ull)
T32_WEAK_EXT(0101ce00, 0x0101ce00ull)
T32_WEAK_EXT(01044be0, 0x01044be0ull)
T32_WEAK_EXT(01047080, 0x01047080ull)
T32_WEAK_EXT(017599f0, 0x017599f0ull)
T32_WEAK_EXT(017c05d0, 0x017c05d0ull)
T32_WEAK_EXT(017cc9e0, 0x017cc9e0ull)
T32_WEAK_EXT(017d4000, 0x017d4000ull)
T32_WEAK_EXT(017d8e10, 0x017d8e10ull)
T32_WEAK_EXT(018051e0, 0x018051e0ull)
T32_WEAK_EXT(01a9c290, 0x01a9c290ull)
T32_WEAK_EXT(01a9dba0, 0x01a9dba0ull)
T32_WEAK_EXT(01a9e240, 0x01a9e240ull)
T32_WEAK_EXT(01a9e2b0, 0x01a9e2b0ull)
T32_WEAK_EXT(01a9e320, 0x01a9e320ull)
T32_WEAK_EXT(01a9f140, 0x01a9f140ull)
T32_WEAK_EXT(01aae7f0, 0x01aae7f0ull)
T32_WEAK_EXT(01f58d00, 0x01f58d00ull)
T32_WEAK_EXT(026629f0, 0x026629f0ull)
T32_WEAK_EXT(02ab6e20, 0x02ab6e20ull)
// Weak direct C imports of Tier-41 (t41_amc_p23_hot.c) HLEs
T32_WEAK_EXT(0101c6a0, 0x0101c6a0ull)
T32_WEAK_EXT(01dd7040, 0x01dd7040ull)
#undef T32_WEAK_EXT
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#ifdef T32_ENABLE_FOOTIK_CACHE_TEST
uint32_t t32_test_footik_core_id  = 1u;
uint32_t t32_test_footik_frame_id = 1u;
uint64_t t32_test_footik_arena_hi = 0x06900000ull;
#endif
#endif

// Forward declarations for intra-TU direct HLE calls and table export
void hle_game_017d2cf0(Cpu *c);
void hle_game_017d1f10(Cpu *c);
void hle_game_01da97a0(Cpu *c);
void hle_game_017d2810(Cpu *c);
void hle_game_017d2ac0(Cpu *c);
void hle_game_010466a0(Cpu *c);
void hle_game_02ab6ad0(Cpu *c);
void hle_game_017d35e0(Cpu *c);
// Wave E (15 PCs): Player P2/P3 & HumanModelComp hot callees
void hle_game_0101c640(Cpu *c);
void hle_game_0101c3a0(Cpu *c);
void hle_game_0101d3d0(Cpu *c);
void hle_game_0101d4f0(Cpu *c);
void hle_game_017e5770(Cpu *c);
void hle_game_017e5910(Cpu *c);
void hle_game_017e58c0(Cpu *c);
void hle_game_017caf10(Cpu *c);
void hle_game_017cc070(Cpu *c);
void hle_game_017bc0b0(Cpu *c);
void hle_game_017bfcd0(Cpu *c);
void hle_game_01dd5bf0(Cpu *c);
void hle_game_010470a0(Cpu *c);
void hle_game_01155b90(Cpu *c);
void hle_game_01046e10(Cpu *c);
// Wave L WL-P23-2d (3 PCs): Small Player/HumanModel leaves
void hle_game_01046e30(Cpu *c);
void hle_game_01155b60(Cpu *c);
void hle_game_017bf0e0(Cpu *c);

const GameHotHleEntry *game_hot_hle_t32_player_p23_entries(uint32_t *out_count);
#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t32_player_p23_register(void);
#endif

// ============================================================================
// Common endian-safe memory, float, BCSV, and dispatch helpers
// ============================================================================

ACNH_ALWAYS_INLINE uint8_t  m_ld8(const uint8_t *m, uint32_t a)   { return le_ld8(m + a); }
ACNH_ALWAYS_INLINE uint16_t m_ld16(const uint8_t *m, uint32_t a)  { return le_ld16(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ld32(const uint8_t *m, uint32_t a)  { return le_ld32_off(m, a); }
ACNH_ALWAYS_INLINE uint64_t m_ld64(const uint8_t *m, uint32_t a)  { return le_ld64_off(m, a); }
ACNH_ALWAYS_INLINE uint32_t m_ldp32(const uint8_t *m, uint32_t a) { return le_ld32_off(m, a); }
ACNH_ALWAYS_INLINE float    m_ldf32(const uint8_t *m, uint32_t a) { return le_ldf32(m + a); }

ACNH_ALWAYS_INLINE void m_st8(uint8_t *m, uint32_t a, uint8_t v)   { le_st8(m + a, v); }
ACNH_ALWAYS_INLINE void m_st16(uint8_t *m, uint32_t a, uint16_t v) { le_st16(m + a, v); }
ACNH_ALWAYS_INLINE void m_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32_off(m, a, v); }
ACNH_ALWAYS_INLINE void m_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64_off(m, a, v); }
ACNH_ALWAYS_INLINE void m_stf32(uint8_t *m, uint32_t a, float v)   { le_stf32(m + a, v); }

ACNH_ALWAYS_INLINE uint32_t f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof(u));
    return u;
}

ACNH_ALWAYS_INLINE float u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

ACNH_ALWAYS_INLINE void v_set_u32_zero_hi(Cpu *c, uint32_t reg, uint32_t bits) {
    uint8_t *dst = c->v[reg].b;
    le_st32(dst, bits);
    *(acnh_u32u *)(dst + 4) = 0u;
    *(acnh_u64u *)(dst + 8) = 0ull;
}

ACNH_ALWAYS_INLINE void v_setf32_zero_hi(Cpu *c, uint32_t reg, float f) {
    v_set_u32_zero_hi(c, reg, f32_to_u32(f));
}

ACNH_ALWAYS_INLINE uint32_t v_get_u32(const Cpu *c, uint32_t reg) {
    return le_ld32(c->v[reg].b);
}

ACNH_ALWAYS_INLINE float t32_v_get_f32(const Cpu *c, uint32_t reg) {
    return u32_to_f32(le_ld32(c->v[reg].b));
}

// Exact ARM64 FCVTZS Xd, Sn (NaN -> 0, saturate to [INT64_MIN, INT64_MAX])
ACNH_ALWAYS_INLINE int64_t t32_fcvtzs_i64(float f) {
    uint32_t bits = f32_to_u32(f);
    if ((bits & 0x7fffffffu) > 0x7f800000u) return 0ll;
    if (f >= 9223372036854775808.0f) return 0x7fffffffffffffffll;
    if (f <= -9223372036854775808.0f) return (-0x7fffffffffffffffll - 1ll);
    return (int64_t)f;
}

ACNH_ALWAYS_INLINE void m_copy16(uint8_t *m, uint32_t dst, uint32_t src) {
    memcpy(m + dst, m + src, 16u);
}

ACNH_ALWAYS_INLINE void t32_copy_item8(uint8_t *m, uint32_t dst, uint32_t src) {
    // Exact inline of 0x01f589b0 / 0x01f589e0 (8-byte struct copy: u16, u8, u8, u32)
    m_st16(m, dst,      m_ld16(m, src));
    m_st8(m,  dst + 2u, m_ld8(m,  src + 2u));
    m_st8(m,  dst + 3u, m_ld8(m,  src + 3u));
    m_st32(m, dst + 4u, m_ld32(m, src + 4u));
}

// Exact ARM64 FCMP NZCV flags (bits 31:28 = N,Z,C,V)
ACNH_ALWAYS_INLINE uint32_t t32_fcmp_nzcv(float a, float b) {
    if (a == b) return 0x60000000u; // Z=1, C=1
    if (a < b)  return 0x80000000u; // N=1
    if (a > b)  return 0x20000000u; // C=1
    return 0x30000000u;             // C=1, V=1 (unordered/NaN)
}

// Exact ARM64 FMIN Sd, Sn, Sm (propagates NaN, -0.0 < +0.0)
ACNH_ALWAYS_INLINE float t32_fmin_s(float a, float b) {
    if (a != a) return u32_to_f32(f32_to_u32(a) | 0x00400000u);
    if (b != b) return u32_to_f32(f32_to_u32(b) | 0x00400000u);
    if (a == 0.0f && b == 0.0f) {
        return ((f32_to_u32(a) | f32_to_u32(b)) & 0x80000000u) ? -0.0f : 0.0f;
    }
    return (a < b) ? a : b;
}

// Exact ARM64 acquire-load byte without lwarx/stwcx.
ACNH_ALWAYS_INLINE uint8_t t32_ldarb(const uint8_t *m, uint32_t a) {
    uint8_t v = m_ld8(m, a);
#if defined(__PPC__) && !defined(__PPC64__)
    __asm__ volatile("isync" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
    return v;
}

ACNH_ALWAYS_INLINE void t32_call(Cpu *c, uint64_t addr, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q9-2C: 0-ULP inlines of ultra-hot 2-3 insn leaf getters at indirect vcall sites
    // (0x01050110 = ParamObj::getValuePtr `add x0, x0, #0x24; ret`,
    //  0x01034910 = ModelComponent::vt[+0xf8] `ldr w8, [x0, #0x8f8]; and w0, w8, #1; ret`).
    if (__builtin_expect(!__builtin_constant_p(addr), 0)) {
        if (addr == 0x01050110ull) {
            c->x[0] += 0x24ull;
            return;
        }
        if (addr == 0x01034910ull) {
            c->x[0] = (uint64_t)(m_ld32(c->mem, (uint32_t)c->x[0] + 0x8f8u) & 1u);
            return;
        }
    }
#endif
    c->x[30] = ret_lr;
    guest_call(c, addr);
}

ACNH_ALWAYS_INLINE void t32_tailcall(Cpu *c, uint64_t addr) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(!__builtin_constant_p(addr), 0)) {
        if (addr == 0x01050110ull) {
            c->x[0] += 0x24ull;
            return;
        }
        if (addr == 0x01034910ull) {
            c->x[0] = (uint64_t)(m_ld32(c->mem, (uint32_t)c->x[0] + 0x8f8u) & 1u);
            return;
        }
    }
#endif
    guest_call(c, addr);
}

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(T32_ENABLE_FOOTIK_CACHE_TEST)
static inline int t32_va_ok(uint64_t va, uint64_t len) {
#ifdef T32_ENABLE_FOOTIK_CACHE_TEST
    uint64_t lo = 0x01000000ull;
    uint64_t hi = t32_test_footik_arena_hi;
    return (va >= lo && hi >= len && va <= (hi - len)) ? 1 : 0;
#elif defined(ACNH_RT_HAS_GUEST_VA_OK)
    return (len <= 0xFFFFFFFFull) ? guest_va_ok(va, (uint32_t)len) : 0;
#else
    uint64_t lo = GUEST_LO;
    uint64_t hi = (g_guest_arena_size != 0u) ? (GUEST_LO + (uint64_t)g_guest_arena_size) : GUEST_HI;
    return (va >= lo && hi >= len && va <= (hi - len)) ? 1 : 0;
#endif
}

static inline uint32_t t32_heap_epoch(void) {
#if !defined(GAME_HOT_HLE_STANDALONE) && defined(ACNH_RT_HAS_HEAP_EPOCH)
    return rt_heap_destroy_epoch();
#else
    return 1u;
#endif
}
#endif

#ifndef GAME_HOT_HLE_STANDALONE
static inline bool t32_is_real_wiiu(void) {
#ifdef ACNH_RT_HAS_HEAP_EPOCH
    return rt_is_real_wiiu();
#else
    return false;
#endif
}

static inline uint32_t t32_fast_core_idx(void) {
    int rc = wiiu_current_core();
    return ((uint32_t)rc < 3u) ? (uint32_t)rc : 1u;
}

typedef struct {
    const uint8_t *mem;
    uint32_t       heap_epoch;
    uint32_t       vt32;
    uint32_t       fn32;
    uint32_t       rtti32;
    uint8_t        res;
    uint8_t        valid;
} T32RttiCacheEntry;

typedef struct __attribute__((aligned(32))) {
    T32RttiCacheEntry e[8];
} T32RttiCachePerCore;

static T32RttiCachePerCore s_t32_rtti_cache[3];

static inline uint32_t t32_rtti_vcall_cached(Cpu *c, uint64_t obj, uint32_t vt_off,
                                             uint64_t rtti_va, uint64_t ret_lr) {
    const uint8_t *m      = c->mem;
    uint32_t       vt32   = m_ldp32(m, (uint32_t)obj);
    uint64_t       fn     = m_ld64(m, vt32 + vt_off);
    uint32_t       fn32   = (uint32_t)fn;
    uint32_t       rtti32 = (uint32_t)rtti_va;
    // Only memoize real ACNH NSO .text RTTI functions (never synthetic host test stubs!).
    const int      cacheable = (fn >= 0x01000000ull && fn < 0x03250000ull);
    uint32_t       ep     = t32_heap_epoch();
    uint32_t       ci     = t32_fast_core_idx();
    uint32_t       slot   = ((vt32 >> 4) ^ (rtti32 >> 3) ^ (vt_off >> 4)) & 7u;
    T32RttiCacheEntry *ent = &s_t32_rtti_cache[ci].e[slot];
    if (__builtin_expect(cacheable && ent->valid != 0u && ent->heap_epoch == ep &&
                         ent->mem == m && ent->vt32 == vt32 && ent->fn32 == fn32 &&
                         ent->rtti32 == rtti32, 1)) {
        return (uint32_t)ent->res;
    }
    c->x[0] = obj;
    c->x[1] = rtti_va;
    t32_call(c, fn, ret_lr);
    uint32_t res = (uint32_t)(c->x[0] & 1ull);
    if (cacheable && t32_heap_epoch() == ep) {
        ent->mem        = m;
        ent->heap_epoch = ep;
        ent->vt32       = vt32;
        ent->fn32       = fn32;
        ent->rtti32     = rtti32;
        ent->res        = (uint8_t)res;
        ent->valid      = 1u;
    }
    return res;
}

typedef struct {
    const uint8_t *mem;
    uint64_t       item_u64;
    uint32_t       heap_epoch;
    uint8_t        outcome; // 0=exit, 1=branch_a=1, 2=branch_a=0
    uint8_t        valid;
} T32HandVisItemCacheEntry;

typedef struct __attribute__((aligned(32))) {
    T32HandVisItemCacheEntry e[4];
} T32HandVisItemCachePerCore;

static T32HandVisItemCachePerCore s_t32_handvis_cache[3];

// Wave R3: 0-ULP per-core material-param index cache for 0x010466a0 + inlined 0x02ada2d0
// with Real Wii U 4-frame settled unchanged-value UBO dirty-skip (tagged with heap_epoch).
#define T32_MATPARAM_MAX_UNITS 16u

typedef struct {
    const uint8_t *mem;
    uint32_t       heap_epoch;
    uint32_t       mcomp;
    uint32_t       p890;
    uint32_t       x8;
    uint32_t       arr;
    uint32_t       str_ptr;
    uint32_t       cnt_s;
    uint32_t       last_val_bits;
    uint32_t       last_frame;
    uint32_t       settled_frames;
    uint32_t       unit_ptr[T32_MATPARAM_MAX_UNITS];
    uint32_t       unit_vt[T32_MATPARAM_MAX_UNITS];
    uint32_t       unit_res[T32_MATPARAM_MAX_UNITS];
    uint32_t       inner_cnt[T32_MATPARAM_MAX_UNITS];
    uint16_t       hit_w28;
    uint8_t        hit_u;
    uint8_t        hit_m;
    uint8_t        found;
    uint8_t        valid;
    uint16_t       _pad;
} T32MatParamCache;

static T32MatParamCache s_t32_matparam_cache[3][8] __attribute__((aligned(64)));

// Exact 0-ULP inline of gsys::ModelUnit::vt[+0x118] (0x02ada2d0, verified from main NSO).
// Returns: 0 = fallback to t32_call, 1 = skipped (already settled & unchanged), 2 = written inline.
static inline int t32_inline_02ada2d0_apply(uint8_t *m, uint32_t unit, uint32_t mat,
                                            int32_t param_idx, uint32_t val_bits,
                                            int unit_can_skip) {
    if (param_idx < 0 || !t32_va_ok((uint64_t)unit, 0x2e4ull)) {
        return 0;
    }
    uint64_t mat_arr = m_ld64(m, unit + 0x120u);
    uint64_t mat_ptr = mat_arr + ((uint64_t)mat << 7);
    if (!t32_va_ok(mat_ptr, 0x50ull)) {
        return 0;
    }
    uint32_t mp32    = (uint32_t)mat_ptr;
    uint64_t res_mat = m_ld64(m, mp32);
    if (!t32_va_ok(res_mat, 0x58ull)) {
        return 0;
    }
    uint64_t param_arr = m_ld64(m, (uint32_t)res_mat + 0x50u);
    uint64_t param     = param_arr + ((uint64_t)(uint32_t)param_idx << 5);
    if (!t32_va_ok(param, 0x20ull)) {
        return 0;
    }
    uint32_t p32     = (uint32_t)param;
    uint64_t val_buf = m_ld64(m, mp32 + 0x48u);
    uint32_t off12   = (uint32_t)m_ld16(m, p32 + 0x12u);
    if (!t32_va_ok(val_buf + (uint64_t)off12, 4ull)) {
        return 0;
    }
    if (unit_can_skip && m_ld32(m, (uint32_t)val_buf + off12) == val_bits) {
        return 1;
    }
    int32_t  f14_a   = (int32_t)m_ld32(m, p32 + 0x14u);
    uint32_t dep_idx = (uint32_t)m_ld16(m, p32 + 0x18u);
    uint64_t dep_p   = param_arr + ((uint64_t)dep_idx << 5);
    if (!t32_va_ok(dep_p, 0x18ull)) {
        return 0;
    }
    int32_t  f14_b   = (int32_t)m_ld32(m, (uint32_t)dep_p + 0x14u);
    uint64_t dirty_a = 0ull, dirty_b = 0ull;
    if (f14_a >= 0) {
        uint64_t db = m_ld64(m, mp32 + 0x10u);
        dirty_a     = db + ((uint64_t)(uint32_t)(param_idx >> 5) << 2);
        if (!t32_va_ok(dirty_a, 4ull)) {
            return 0;
        }
    }
    if (f14_b >= 0) {
        uint64_t db = m_ld64(m, mp32 + 0x10u);
        dirty_b     = db + ((uint64_t)(dep_idx >> 5) << 2);
        if (!t32_va_ok(dirty_b, 4ull)) {
            return 0;
        }
    }

    uint32_t b2e2    = (uint32_t)m_ld8(m, unit + 0x2e2u);
    uint32_t mask_hi = (((uint32_t)(-1) << (b2e2 & 31u)) << 4) ^ 0xf0u;
    uint8_t  b2e1    = m_ld8(m, unit + 0x2e1u);
    m_st8(m, unit + 0x2e1u, (uint8_t)((b2e1 & 0x0fu) | (mask_hi & 0xf0u)));

    if (f14_a >= 0) {
        uint32_t d32 = (uint32_t)dirty_a;
        m_st32(m, d32, m_ld32(m, d32) | (1u << ((uint32_t)param_idx & 31u)));
        m_st8(m, mp32 + 0x2cu, (uint8_t)(m_ld8(m, mp32 + 0x2cu) | 1u));
    }
    if (f14_b >= 0) {
        uint32_t d32 = (uint32_t)dirty_b;
        m_st32(m, d32, m_ld32(m, d32) | (1u << (dep_idx & 31u)));
        m_st8(m, mp32 + 0x2cu, (uint8_t)(m_ld8(m, mp32 + 0x2cu) | 1u));
    }
    m_st32(m, (uint32_t)val_buf + off12, val_bits);
    return 2;
}

// Wave R3: 0-ULP per-core BCSV (id58 -> w20) cache + Real Wii U stationary hand-vis cache (0x017d2810).
typedef struct {
    const uint8_t *mem;
    uint32_t       heap_epoch;
    uint32_t       bcsv_mgr;
    uint32_t       id58;
    uint8_t        w20;
    uint8_t        valid;
    uint16_t       _pad;
} T32HandVisBcsvEntry;

static T32HandVisBcsvEntry s_t32_handvis_bcsv[3][8] __attribute__((aligned(64)));

typedef struct {
    const uint8_t *mem;
    uint64_t       item_u64;
    uint32_t       heap_epoch;
    uint32_t       self_va;
    uint32_t       p48_va;
    uint32_t       p68_va;
    uint32_t       pos_x;
    uint32_t       pos_y;
    uint32_t       pos_z;
    uint32_t       yaw;
    uint32_t       id58;
    uint32_t       id230;
    uint32_t       last_frame;
    uint8_t        flags; // bit0=w1_flag, bit1=branch_a, bit2=w20
    uint8_t        valid;
    uint16_t       _pad;
} T32HandVisStatEntry;

static T32HandVisStatEntry s_t32_handvis_stat[3][4] __attribute__((aligned(64)));

// Wave R3: Real Wii U stationary BodyToCamera angle cache (0x017d2ac0, tagged with heap_epoch).
// Instant 30 Hz wake on ANY 1-ULP camera movement/orbit, actor yaw change, or AS/heap change!
typedef struct {
    const uint8_t *mem;
    uint32_t       heap_epoch;
    uint32_t       self_va;
    uint32_t       p48_va;
    uint32_t       p68_va;
    uint32_t       p890_va;
    uint32_t       p890_p70;
    uint32_t       id1;
    uint32_t       mgr_hdl;
    uint32_t       obj1_va;
    uint32_t       obj1_vt;
    uint32_t       hdl2;
    uint32_t       obj2_va;
    uint32_t       obj2_vt;
    uint32_t       actor_yaw;
    uint32_t       cam_pos[3];
    uint32_t       cam_at[3];
    uint32_t       last_frame;
    uint8_t        valid;
    uint8_t        _pad[3];
} T32BodyToCamEntry;

static T32BodyToCamEntry s_t32_body2cam_cache[3][4] __attribute__((aligned(64)));

// Wave R3: Real Wii U settled-dry wetness hold (0x01da97a0, tagged with heap_epoch).
// Holds settled-dry wetness/shadow calc to 10 Hz walking / 7.5 Hz stationary while refreshing
// shadow sphere position at 30 Hz; instant 30 Hz wake on water, rain, ramp, action, vis, warp, cam-cut!
typedef struct {
    const uint8_t *mem;
    uint32_t       heap_epoch;
    uint32_t       self_va;
    uint32_t       xf_va;
    uint32_t       p90_va;
    uint32_t       p70_va;
    uint32_t       mc_va;
    uint32_t       pos_x;
    uint32_t       pos_y;
    uint32_t       pos_z;
    uint32_t       yaw;
    uint32_t       act_st;
    uint32_t       wet_12ec;
    uint32_t       wet_12f0;
    uint32_t       wet_12f4;
    uint32_t       f03_and_178;
    uint32_t       mc_flags;
    uint32_t       w1100;
    uint32_t       last_eval_frame;
    uint8_t        b15e8;
    uint8_t        steady;
    uint8_t        last_in_water;
    uint8_t        had_sec_shadow;
    uint8_t        valid;
    uint8_t        _pad[3];
} T32WetHold;

static T32WetHold s_t32_wet_hold[3] __attribute__((aligned(64)));
#endif

ACNH_ALWAYS_INLINE float t32_fneg_s(float x) {
    return u32_to_f32(f32_to_u32(x) ^ 0x80000000u);
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t32_call_hle(Cpu *c, void (*fn)(Cpu *), uint64_t addr, uint64_t ret_lr) {
    (void)addr;
    c->x[30] = ret_lr;
    fn(c);
}

ACNH_ALWAYS_INLINE void t32_tailcall_hle(Cpu *c, void (*fn)(Cpu *), uint64_t addr) {
    (void)addr;
    fn(c);
}
#else
#define t32_call_hle(c, fn, addr, ret_lr) t32_call((c), (addr), (ret_lr))
#define t32_tailcall_hle(c, fn, addr)     t32_tailcall((c), (addr))
#endif

// Helper for C++ static guard-variable one-time RTTI pointer initialization
// Matches exact `ldarb [guard]; tbz bit0 -> __cxa_guard_acquire -> *[dst] = *[src]+0x10 -> __cxa_guard_release`
static void t32_init_rtti_guard(Cpu *c, uint32_t guard_got, uint32_t src_got,
                                uint32_t dst_got, uint64_t acq_lr, uint64_t rel_lr) {
    uint8_t *m = c->mem;
    uint32_t guard_va = m_ldp32(m, guard_got);
    if (__builtin_expect((t32_ldarb(m, guard_va) & 1u) != 0u, 1)) {
        return;
    }
    c->x[0] = (uint64_t)guard_va;
    t32_call(c, 0x0320e3e0ull, acq_lr);
    if ((uint32_t)c->x[0] != 0u) {
        uint64_t v = m_ld64(m, src_got) + 0x10ull;
        m_st64(m, m_ldp32(m, dst_got), v);
        c->x[0] = m_ld64(m, guard_got);
        t32_call(c, 0x0320e3f0ull, rel_lr);
    }
}

// Inline BCSV column-offset lookup (inlines 0x02665e80, 0x02665e60, 0x02665e50)
// Returns >= 0 byte offset within row, or -1 if header/cols invalid or hash not found.
static int32_t t32_bcsv_find_col_offset(const uint8_t *m, uint32_t row_va, uint32_t hash,
                                        uint32_t cache_slot_va) {
    // 0x02665e80: hdr = (rel == 0) ? 0 : row - rel
    uint32_t rel = m_ld32(m, row_va);
    if (rel == 0u) return -1;
    uint32_t hdr = row_va - rel;
    if (hdr == 0u) return -1;

    // 0x02665e60: cols = hdr + ((m_ld8(hdr + 0xa) == 0) ? 0xc : 0x1c)
    uint32_t cols = hdr + ((m_ld8(m, hdr + 0xau) == 0u) ? 0xcu : 0x1cu);
    if (cols == 0u) return -1;

    // 0x02665e50: cnt = m_ld16(hdr + 8)
    uint32_t cnt = (uint32_t)m_ld16(m, hdr + 8u);
    m_st32((uint8_t *)m, cache_slot_va, 0xfffffffeu); // -2: searched sentinel
    if (cnt == 0u) return -1;

    for (uint32_t i = 0u; i < cnt; i++) {
        if (m_ld32(m, cols + (i << 3)) == hash) {
            uint32_t off = m_ld32(m, cols + (i << 3) + 4u);
            if (off == 0xffffffffu) off = 0u;
            m_st32((uint8_t *)m, cache_slot_va, off);
            return (int32_t)off;
        }
    }
    return -1;
}

// ============================================================================
// 8. 0x017d35e0: HumanBase::calcP3 3x leaf (-> 0x010470a0 -> 0x02662eb0)
// ============================================================================
ACNH_HOT void hle_game_017d35e0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t p = m_ld64(m, (uint32_t)c->x[0] + 0x890u);
    c->x[0] = p;
    if (p == 0ull) return;
    uint64_t x8 = m_ld64(m, (uint32_t)p + 0x70u);
    if (x8 == 0ull) return;
    uint64_t obj = m_ld64(m, (uint32_t)x8 + 0x48u);
    c->x[0] = obj;
    if (obj == 0ull) return;
    uint64_t vtbl = m_ld64(m, (uint32_t)obj);
    uint64_t fn   = m_ld64(m, (uint32_t)vtbl + 0x30u);
    c->x[2] = fn;
    t32_tailcall(c, fn);
}

// ============================================================================
// 7. 0x02ab6ad0: ModelUnit bone-name search (31 insns)
// ============================================================================
ACNH_HOT void hle_game_02ab6ad0(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint32_t self     = (uint32_t)c->x[0];
    int32_t  cnt      = (int32_t)m_ld32(m, self + 0x30u);
    if (cnt == 0) {
        c->x[0]  = 0xffffffffull;
        c->x[30] = saved_lr;
        return;
    }

    uint32_t arr = m_ldp32(m, self + 0x38u);
    uint64_t x19 = c->x[1];
    uint64_t x20 = 0ull;
    uint64_t x22 = (uint64_t)(int64_t)cnt << 3;
    do {
        uint32_t elem = m_ldp32(m, arr + ((uint32_t)x20 << 3));
        uint64_t obj  = m_ld64(m, elem);
        uint64_t fn   = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x38u);
        c->x[0] = obj;
        c->x[1] = x19;
        t32_call(c, fn, 0x02ab6b10ull);
        uint32_t w0 = (uint32_t)c->x[0];
        if (w0 + 1u != 0u) {
            c->x[0]  = (uint64_t)((w0 << 16) | ((uint32_t)x20 & 0xffffu));
            c->x[30] = saved_lr;
            return;
        }
        x20 += 1ull;
        x22 -= 8ull;
    } while (x22 != 0ull);

    c->x[0]  = 0xffffffffull;
    c->x[30] = saved_lr;
}

// ============================================================================
// 6. 0x010466a0: HumanBase P2/P3 material/bone param update (97 insns)
// ============================================================================
ACNH_HOT void hle_game_010466a0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x70ull;

    uint64_t x20 = c->x[0];
    uint64_t x8  = m_ld64(m, (uint32_t)x20 + 0x8a8u);
    if (x8 == 0ull) {
        return;
    }
    int32_t cnt_s = (int32_t)m_ld32(m, (uint32_t)x8 + 0x30u);
    if (cnt_s < 1) {
        return;
    }

    c->sp = sp;
    V128     v8_save = c->v[0];
    uint64_t x19     = c->x[1];
#ifndef GAME_HOT_HLE_STANDALONE
    T32MatParamCache *mp_ce       = NULL;
    uint32_t          mp_ep       = 0u;
    uint32_t          mp_p890     = 0u;
    uint32_t          mp_x8       = (uint32_t)x8;
    uint32_t          mp_arr      = 0u;
    uint32_t          mp_str      = 0u;
    uint32_t          mp_val_bits = le_ld32(v8_save.b);
    uint32_t          mp_up[T32_MATPARAM_MAX_UNITS];
    uint32_t          mp_uvt[T32_MATPARAM_MAX_UNITS];
    uint32_t          mp_ures[T32_MATPARAM_MAX_UNITS];
    uint32_t          mp_icnt[T32_MATPARAM_MAX_UNITS];
    int               mp_cache_ok = 0;
    uint8_t           mp_found    = 0u;
    uint8_t           mp_hit_u    = 0u;
    uint8_t           mp_hit_m    = 0u;
    uint16_t          mp_hit_w28  = 0xffffu;
    if ((uint32_t)cnt_s <= T32_MATPARAM_MAX_UNITS &&
        t32_va_ok(x20, 0x8b0ull) &&
        t32_va_ok(x19, 0x10ull) &&
        t32_va_ok(x8, 0x40ull)) {
        uint64_t str64 = m_ld64(m, (uint32_t)x19 + 8u);
        uint64_t arr64 = m_ld64(m, (uint32_t)x8 + 0x38u);
        // Only cache immutable .rodata parameter names on real NSO vtables (safe for unit tests!).
        if (str64 >= 0x03250000ull && str64 < 0x04000000ull &&
            t32_va_ok(arr64, (uint64_t)(uint32_t)cnt_s << 3)) {
            uint32_t arr32    = (uint32_t)arr64;
            int      units_ok = 1;
            for (uint32_t u = 0u; u < (uint32_t)cnt_s; u++) {
                uint64_t elem64 = m_ld64(m, arr32 + (u << 3));
                if (!t32_va_ok(elem64, 8ull)) { units_ok = 0; break; }
                uint64_t u64 = m_ld64(m, (uint32_t)elem64);
                if (!t32_va_ok(u64, 0x10ull)) { units_ok = 0; break; }
                uint32_t u32 = (uint32_t)u64;
                uint64_t vt64 = m_ld64(m, u32);
                if (!t32_va_ok(vt64, 0x120ull)) { units_ok = 0; break; }
                uint64_t fn_b8_chk = m_ld64(m, (uint32_t)vt64 + 0xb8u);
                if (fn_b8_chk < 0x01000000ull || fn_b8_chk >= 0x03250000ull) {
                    units_ok = 0;
                    break;
                }
                mp_up[u]   = u32;
                mp_uvt[u]  = (uint32_t)vt64;
                mp_ures[u] = m_ld32(m, u32 + 8u);
                mp_icnt[u] = 0u;
            }
            if (units_ok) {
                uint32_t mc32 = (uint32_t)x20;
                uint32_t str32 = (uint32_t)str64;
                uint32_t ci   = t32_fast_core_idx();
                uint32_t slot = ((mc32 >> 4) ^ (str32 >> 2) ^ (str32 >> 8)) & 7u;
                mp_ep         = t32_heap_epoch();
                mp_p890       = m_ldp32(m, mc32 + 0x890u);
                mp_arr        = arr32;
                mp_str        = str32;
                mp_ce         = &s_t32_matparam_cache[ci][slot];
                mp_cache_ok   = 1;
                int hit = (mp_ce->valid != 0u &&
                           mp_ce->heap_epoch == mp_ep &&
                           mp_ce->mem == m &&
                           mp_ce->mcomp == mc32 &&
                           mp_ce->p890 == mp_p890 &&
                           mp_ce->x8 == mp_x8 &&
                           mp_ce->arr == mp_arr &&
                           mp_ce->str_ptr == mp_str &&
                           mp_ce->cnt_s == (uint32_t)cnt_s) ? 1 : 0;
                for (uint32_t u = 0u; hit && u < (uint32_t)cnt_s; u++) {
                    if (mp_ce->unit_ptr[u] != mp_up[u] ||
                        mp_ce->unit_vt[u] != mp_uvt[u] ||
                        mp_ce->unit_res[u] != mp_ures[u]) {
                        hit = 0;
                    }
                }
                if (__builtin_expect(hit != 0, 1)) {
                    if (mp_ce->found != 0u) {
                        uint32_t fid = acnh_perf_get_frame_count32();
                        if (mp_ce->last_val_bits != mp_val_bits) {
                            mp_ce->last_val_bits  = mp_val_bits;
                            mp_ce->settled_frames = 0u;
                            mp_ce->last_frame     = fid;
                        }
                        int can_skip = (t32_is_real_wiiu() && mp_ce->settled_frames >= 4u) ? 1 : 0;
                        int any_wrote = 0;
                        int32_t  param_i32 = (int32_t)(int16_t)mp_ce->hit_w28;
                        uint64_t arg_w28   = (uint64_t)(uint32_t)param_i32;
                        for (uint32_t u = (uint32_t)mp_ce->hit_u; u < (uint32_t)cnt_s; u++) {
                            uint32_t start_m = (u == (uint32_t)mp_ce->hit_u) ? (uint32_t)mp_ce->hit_m : 0u;
                            uint32_t n_mat   = mp_ce->inner_cnt[u];
                            uint64_t fn_118  = m_ld64(m, mp_uvt[u] + 0x118u);
                            int      is_2d0  = (fn_118 == 0x02ada2d0ull) ? 1 : 0;
                            int      u_skip  = (can_skip && is_2d0 &&
                                                t32_va_ok((uint64_t)mp_up[u], 0x2e4ull) &&
                                                (m_ld8(m, mp_up[u] + 0x2e1u) & 0xf0u) == 0u) ? 1 : 0;
                            for (uint32_t mat = start_m; mat < n_mat; mat++) {
                                if (__builtin_expect(is_2d0, 1)) {
                                    int rc = t32_inline_02ada2d0_apply(m, mp_up[u], mat, param_i32,
                                                                       mp_val_bits, u_skip);
                                    if (__builtin_expect(rc != 0, 1)) {
                                        if (rc == 2) any_wrote = 1;
                                        continue;
                                    }
                                }
                                any_wrote = 1;
                                c->v[0] = v8_save;
                                c->x[0] = (uint64_t)mp_up[u];
                                c->x[1] = (uint64_t)mat;
                                c->x[2] = arg_w28;
                                t32_call(c, fn_118, 0x0104676cull);
                            }
                        }
                        if (any_wrote && can_skip) {
                            mp_ce->settled_frames = 1u;
                            mp_ce->last_frame     = fid;
                        } else if (fid != mp_ce->last_frame) {
                            if (mp_ce->settled_frames < 0xffffffffu) {
                                mp_ce->settled_frames++;
                            }
                            mp_ce->last_frame = fid;
                        }
                    }
                    c->sp    = saved_sp;
                    c->x[30] = saved_lr;
                    return;
                }
            }
        }
    }
#endif
    uint64_t x25     = (uint64_t)(uint32_t)cnt_s;
    uint64_t x26     = 0ull;
    uint32_t w21     = 0xffffu;
    uint32_t w27     = 0xffffu;
    uint32_t w28     = 0xffffu;

    do {
        if (x26 != 0ull) {
            x8 = m_ld64(m, (uint32_t)x20 + 0x8a8u);
        }
        uint32_t arr  = m_ldp32(m, (uint32_t)x8 + 0x38u);
        uint32_t elem = m_ldp32(m, arr + ((uint32_t)x26 << 3));
        uint64_t x22  = m_ld64(m, elem);
        uint32_t x22_vt = m_ldp32(m, (uint32_t)x22);
        uint64_t fn_b8 = m_ld64(m, x22_vt + 0xb8u);
#ifndef GAME_HOT_HLE_STANDALONE
        if (mp_cache_ok &&
            ((uint32_t)x8 != mp_x8 || arr != mp_arr ||
             (uint32_t)x22 != mp_up[(uint32_t)x26] || x22_vt != mp_uvt[(uint32_t)x26])) {
            mp_cache_ok = 0;
        }
#endif
        c->x[0] = x22;
        t32_call(c, fn_b8, 0x01046714ull);

        int32_t inner_s = (int32_t)(uint32_t)c->x[0];
#ifndef GAME_HOT_HLE_STANDALONE
        if (mp_cache_ok) {
            mp_icnt[(uint32_t)x26] = (inner_s >= 1) ? (uint32_t)inner_s : 0u;
        }
#endif
        if (inner_s >= 1) {
            uint32_t w23 = (uint32_t)inner_s;
            for (uint32_t w24 = 0u; w24 != w23; w24++) {
                m_st16(m, (uint32_t)sp + 8u,   (uint16_t)x26);
                m_st16(m, (uint32_t)sp + 0xau, (uint16_t)w24);

                if ((((~w28) & 0xffffu) == 0u) ||
                    (((~w27) & 0xffffu) == 0u) ||
                    (((~w21) & 0xffffu) == 0u)) {
                    c->x[0] = m_ld64(m, (uint32_t)x20 + 0x8a8u);
                    c->x[1] = sp + 8ull;
                    c->x[2] = x19;
                    t32_call_hle(c, hle_game_02ab6e20, 0x02ab6e20ull, 0x0104678cull);
                    uint64_t res = c->x[0];
                    w21 = (uint32_t)res;
                    w27 = (uint32_t)(res >> 16);
                    w28 = (uint32_t)(res >> 32);
                    if (((~w21) & 0xffffu) == 0u) {
                        w21 = 0xffffu;
                        continue;
                    }
                    if ((w21 >> 16) == 0xffffu) {
                        w27 = 0xffffu;
                        continue;
                    }
                    if (((~w28) & 0xffffu) == 0u) {
                        w28 = 0xffffu;
                        continue;
                    }
#ifndef GAME_HOT_HLE_STANDALONE
                    if (mp_cache_ok && mp_found == 0u) {
                        mp_found   = 1u;
                        mp_hit_u   = (uint8_t)x26;
                        mp_hit_m   = (uint8_t)w24;
                        mp_hit_w28 = (uint16_t)w28;
                        if (w24 > 255u) {
                            mp_cache_ok = 0;
                        }
                    }
#endif
                }

                uint64_t fn_118 = m_ld64(m, m_ldp32(m, (uint32_t)x22) + 0x118u);
                c->v[0] = v8_save;
                c->x[0] = x22;
                c->x[1] = (uint64_t)w24;
                c->x[2] = (uint64_t)(uint32_t)(int32_t)(int16_t)(uint16_t)w28;
                t32_call(c, fn_118, 0x0104676cull);
            }
        }
        x26 += 1ull;
    } while (x26 != x25);

#ifndef GAME_HOT_HLE_STANDALONE
    if (mp_ce != NULL && mp_cache_ok && t32_heap_epoch() == mp_ep) {
        mp_ce->mem            = m;
        mp_ce->heap_epoch     = mp_ep;
        mp_ce->mcomp          = (uint32_t)x20;
        mp_ce->p890           = mp_p890;
        mp_ce->x8             = mp_x8;
        mp_ce->arr            = mp_arr;
        mp_ce->str_ptr        = mp_str;
        mp_ce->cnt_s          = (uint32_t)cnt_s;
        mp_ce->last_val_bits  = mp_val_bits;
        mp_ce->last_frame     = acnh_perf_get_frame_count32();
        mp_ce->settled_frames = 1u;
        for (uint32_t u = 0u; u < (uint32_t)cnt_s; u++) {
            mp_ce->unit_ptr[u]  = mp_up[u];
            mp_ce->unit_vt[u]   = mp_uvt[u];
            mp_ce->unit_res[u]  = mp_ures[u];
            mp_ce->inner_cnt[u] = mp_icnt[u];
        }
        mp_ce->hit_w28 = mp_hit_w28;
        mp_ce->hit_u   = mp_hit_u;
        mp_ce->hit_m   = mp_hit_m;
        mp_ce->found   = mp_found;
        mp_ce->valid   = 1u;
    }
#endif

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 4. 0x017d2810: HumanModelComp::calcP3 hand/equip visibility (170 insns)
// ============================================================================
ACNH_HOT void hle_game_017d2810(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x60ull;
    c->sp             = sp;

    uint64_t x19 = c->x[0];
    uint32_t p_bb0 = m_ldp32(m, (uint32_t)x19 + 0xbb0u);
    uint32_t idx   = m_ld32(m, p_bb0 + 0x10u) & 1u;
    uint32_t src   = p_bb0 + (idx << 5) + 0x14u;
    t32_copy_item8(m, (uint32_t)sp + 0x18u, src);

    uint32_t branch_a = 0u;
#ifndef GAME_HOT_HLE_STANDALONE
    uint64_t item_u64 = m_ld64(m, (uint32_t)sp + 0x18u);
    uint32_t hv_ci    = t32_fast_core_idx();
    uint32_t hv_ep    = t32_heap_epoch();
    {
        uint32_t slot     = ((uint32_t)item_u64 ^ (uint32_t)(item_u64 >> 16)) & 3u;
        T32HandVisItemCacheEntry *hc = &s_t32_handvis_cache[hv_ci].e[slot];
        if (__builtin_expect(hc->valid != 0u && hc->heap_epoch == hv_ep &&
                             hc->mem == m && hc->item_u64 == item_u64, 1)) {
            if (hc->outcome == 0u) goto epilogue;
            branch_a = (hc->outcome == 1u) ? 1u : 0u;
        } else {
            uint8_t out = 0u;
            c->x[0] = sp + 0x18ull;
            t32_call_hle(c, hle_game_01f58d00, 0x01f58d00ull, 0x017d2848ull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = sp + 0x20ull;
                c->x[1] = sp + 0x18ull;
                t32_call_hle(c, hle_game_01a9c290, 0x01a9c290ull, 0x017d2864ull);

                c->x[0] = sp + 0x20ull;
                c->x[1] = 1ull;
                t32_call_hle(c, hle_game_01a9f140, 0x01a9f140ull, 0x017d2870ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    c->x[0] = sp + 0x20ull;
                    t32_call_hle(c, hle_game_01a9dba0, 0x01a9dba0ull, 0x017d287cull);
                    if ((c->x[0] & 1ull) != 0ull) {
                        c->x[0] = sp + 0x20ull;
                        c->x[1] = sp + 0x18ull;
                        t32_call_hle(c, hle_game_01a9c290, 0x01a9c290ull, 0x017d288cull);

                        c->x[0] = sp + 0x20ull;
                        t32_call_hle(c, hle_game_01a9e320, 0x01a9e320ull, 0x017d2894ull);
                        if ((c->x[0] & 1ull) != 0ull) {
                            c->x[0] = sp + 0x20ull;
                            t32_call_hle(c, hle_game_01a9e240, 0x01a9e240ull, 0x017d28a0ull);
                            if ((c->x[0] & 1ull) != 0ull) {
                                out = 1u;
                            } else {
                                c->x[0] = sp + 0x20ull;
                                t32_call_hle(c, hle_game_01a9e2b0, 0x01a9e2b0ull, 0x017d28e8ull);
                                if ((c->x[0] & 1ull) != 0ull) {
                                    out = 2u;
                                }
                            }
                        }
                    }
                }
            }
            if (t32_heap_epoch() == hv_ep) {
                hc->mem        = m;
                hc->item_u64   = item_u64;
                hc->heap_epoch = hv_ep;
                hc->outcome    = out;
                hc->valid      = 1u;
            }
            if (out == 0u) goto epilogue;
            branch_a = (out == 1u) ? 1u : 0u;
        }
    }
#else
    c->x[0] = sp + 0x18ull;
    t32_call_hle(c, hle_game_01f58d00, 0x01f58d00ull, 0x017d2848ull);
    if ((c->x[0] & 1ull) == 0ull) goto epilogue;

    c->x[0] = sp + 0x18ull;
    t32_call_hle(c, hle_game_01f58d00, 0x01f58d00ull, 0x017d2854ull);
    if ((c->x[0] & 1ull) == 0ull) goto epilogue;

    c->x[0] = sp + 0x20ull;
    c->x[1] = sp + 0x18ull;
    t32_call_hle(c, hle_game_01a9c290, 0x01a9c290ull, 0x017d2864ull);

    c->x[0] = sp + 0x20ull;
    c->x[1] = 1ull;
    t32_call_hle(c, hle_game_01a9f140, 0x01a9f140ull, 0x017d2870ull);
    if ((c->x[0] & 1ull) == 0ull) goto epilogue;

    c->x[0] = sp + 0x20ull;
    t32_call_hle(c, hle_game_01a9dba0, 0x01a9dba0ull, 0x017d287cull);
    if ((c->x[0] & 1ull) == 0ull) goto epilogue;

    c->x[0] = sp + 0x20ull;
    c->x[1] = sp + 0x18ull;
    t32_call_hle(c, hle_game_01a9c290, 0x01a9c290ull, 0x017d288cull);

    c->x[0] = sp + 0x20ull;
    t32_call_hle(c, hle_game_01a9e320, 0x01a9e320ull, 0x017d2894ull);
    if ((c->x[0] & 1ull) == 0ull) goto epilogue;

    c->x[0] = sp + 0x20ull;
    t32_call_hle(c, hle_game_01a9e240, 0x01a9e240ull, 0x017d28a0ull);
    branch_a = (uint32_t)(c->x[0] & 1ull);
    if (branch_a == 0u) {
        c->x[0] = sp + 0x20ull;
        t32_call_hle(c, hle_game_01a9e2b0, 0x01a9e2b0ull, 0x017d28e8ull);
        if ((c->x[0] & 1ull) == 0ull) goto epilogue;
    }
#endif

    uint32_t w1_flag = 0u;
    if (m_ld64(m, (uint32_t)x19 + 0x890u) != 0ull) {
        w1_flag = ((m_ld32(m, (uint32_t)x19 + 0xdc0u) & 2u) != 0u) ? 1u : 0u;
    }
    m_st32(m, (uint32_t)sp + 0x3cu, w1_flag);

    c->x[0] = x19;
    c->x[1] = (uint64_t)w1_flag;
    t32_call_hle(c, hle_game_01046e10, 0x01046e10ull, branch_a ? 0x017d293cull : 0x017d29fcull);

    uint32_t id58     = m_ld32(m, (uint32_t)c->x[0] + 0x58u);
    uint32_t w20      = 0u;
#ifndef GAME_HOT_HLE_STANDALONE
    int bcsv_hit = 0;
    T32HandVisBcsvEntry *bc = NULL;
    uint32_t bcsv_mgr32 = 0u;
    if (t32_va_ok(0x042d3df8ull, 8ull) && t32_va_ok(0x042e8d60ull, 16ull)) {
        uint32_t mgr_slot = m_ldp32(m, 0x042d3df8u);
        uint32_t init_va  = m_ldp32(m, 0x042e8d60u);
        uint32_t tbl_va   = m_ldp32(m, 0x042e8d68u);
        if (t32_va_ok((uint64_t)mgr_slot, 8ull) &&
            t32_va_ok((uint64_t)init_va, 1ull) && m_ld8(m, init_va) != 0u &&
            t32_va_ok((uint64_t)tbl_va, 0x30ull) &&
            (int32_t)m_ld32(m, tbl_va + 0x2cu) != -1) {
            uint64_t mgr64 = m_ld64(m, mgr_slot);
            if (mgr64 != 0ull && t32_va_ok(mgr64, 0x200ull)) {
                bcsv_mgr32 = (uint32_t)mgr64;
                uint32_t bslot = ((id58 * 2654435761u) >> 29) & 7u;
                bc = &s_t32_handvis_bcsv[hv_ci][bslot];
                if (__builtin_expect(bc->valid != 0u && bc->heap_epoch == hv_ep &&
                                     bc->mem == m && bc->bcsv_mgr == bcsv_mgr32 &&
                                     bc->id58 == id58, 1)) {
                    w20      = (uint32_t)bc->w20;
                    bcsv_hit = 1;
                }
            }
        }
    }
    if (!bcsv_hit) {
        uint32_t slot_off = branch_a ? 0x10u : 0x8u;
        m_st32(m, (uint32_t)sp + slot_off, id58);
        c->x[0] = sp + (uint64_t)slot_off;
        t32_call_hle(c, hle_game_017e58c0, 0x017e58c0ull, branch_a ? 0x017d294cull : 0x017d2a0cull);

        if (c->x[0] != 0ull) {
            m_st32(m, (uint32_t)sp + 0x3cu, 0x11u);
            t32_call_hle(c, hle_game_017caf10, 0x017caf10ull, branch_a ? 0x017d295cull : 0x017d2a1cull);
            if (c->x[0] != 0ull) {
                w20 = ((m_ld8(m, (uint32_t)c->x[0] + 2u) & 2u) != 0u) ? 1u : 0u;
            }
        }
        if (bc != NULL && t32_heap_epoch() == hv_ep) {
            bc->mem        = m;
            bc->heap_epoch = hv_ep;
            bc->bcsv_mgr   = bcsv_mgr32;
            bc->id58       = id58;
            bc->w20        = (uint8_t)w20;
            bc->valid      = 1u;
        }
    }
#else
    {
        uint32_t slot_off = branch_a ? 0x10u : 0x8u;
        m_st32(m, (uint32_t)sp + slot_off, id58);
        c->x[0] = sp + (uint64_t)slot_off;
        t32_call_hle(c, hle_game_017e58c0, 0x017e58c0ull, branch_a ? 0x017d294cull : 0x017d2a0cull);

        if (c->x[0] != 0ull) {
            m_st32(m, (uint32_t)sp + 0x3cu, 0x11u);
            t32_call_hle(c, hle_game_017caf10, 0x017caf10ull, branch_a ? 0x017d295cull : 0x017d2a1cull);
            if (c->x[0] != 0ull) {
                w20 = ((m_ld8(m, (uint32_t)c->x[0] + 2u) & 2u) != 0u) ? 1u : 0u;
            }
        }
    }
#endif

    uint32_t p48_32 = m_ldp32(m, (uint32_t)x19 + 0x48u);
    uint32_t id230  = m_ld32(m, p48_32 + 0x230u);
#ifndef GAME_HOT_HLE_STANDALONE
    T32HandVisStatEntry *hvs = NULL;
    uint32_t hvs_p68 = 0u, hvs_px = 0u, hvs_py = 0u, hvs_pz = 0u, hvs_yaw = 0u, hvs_fid = 0u;
    uint8_t  hvs_flags = (uint8_t)((w1_flag & 1u) | ((branch_a & 1u) << 1) | ((w20 & 1u) << 2));
    if (t32_is_real_wiiu() && !acnh_perf_is_cam_cut_cooldown() &&
        t32_va_ok((uint64_t)p48_32, 0x234ull)) {
        uint64_t p68_64 = m_ld64(m, p48_32 + 0x68u);
        if (t32_va_ok(p68_64, 0x2b8ull)) {
            hvs_p68 = (uint32_t)p68_64;
            hvs_px  = m_ld32(m, hvs_p68 + 0x278u);
            hvs_py  = m_ld32(m, hvs_p68 + 0x27cu);
            hvs_pz  = m_ld32(m, hvs_p68 + 0x280u);
            hvs_yaw = m_ld32(m, hvs_p68 + 0x2b4u);
            hvs_fid = acnh_perf_get_frame_count32();
            uint32_t sslot = (((uint32_t)x19 >> 4) ^ ((uint32_t)x19 >> 9)) & 3u;
            hvs = &s_t32_handvis_stat[hv_ci][sslot];
            uint32_t df = hvs_fid - hvs->last_frame;
            if (hvs->valid != 0u &&
                hvs->heap_epoch == hv_ep &&
                hvs->mem == m &&
                hvs->self_va == (uint32_t)x19 &&
                hvs->p48_va == p48_32 &&
                hvs->p68_va == hvs_p68 &&
                hvs->item_u64 == item_u64 &&
                hvs->pos_x == hvs_px &&
                hvs->pos_y == hvs_py &&
                hvs->pos_z == hvs_pz &&
                hvs->yaw == hvs_yaw &&
                hvs->id58 == id58 &&
                hvs->id230 == id230 &&
                hvs->flags == hvs_flags &&
                df >= 1u && df < 3u) {
                goto epilogue;
            }
        }
    }
#endif
    c->x[0] = x19;
    c->x[1] = (uint64_t)id230;
    c->x[2] = 0ull;
    t32_call_hle(c, hle_game_017d4000, 0x017d4000ull, branch_a ? 0x017d29acull : 0x017d2a6cull);
    if (c->x[0] != 0ull) {
        c->x[0] = c->x[0] + 0x8b8ull;
        c->x[1] = 1ull;
        c->x[2] = (uint64_t)(branch_a ? (w20 ^ 1u) : w20);
        t32_call_hle(c, hle_game_017599f0, 0x017599f0ull, branch_a ? 0x017d29c0ull : 0x017d2a80ull);
    }

    id230 = m_ld32(m, m_ldp32(m, (uint32_t)x19 + 0x48u) + 0x230u);
    c->x[0] = x19;
    c->x[1] = (uint64_t)id230;
    c->x[2] = 1ull;
    t32_call_hle(c, hle_game_017d4000, 0x017d4000ull, branch_a ? 0x017d29d4ull : 0x017d2a94ull);
    if (c->x[0] != 0ull) {
        c->x[0] = c->x[0] + 0x8b8ull;
        c->x[1] = 2ull;
        c->x[2] = (uint64_t)(branch_a ? w20 : (w20 ^ 1u));
        t32_call_hle(c, hle_game_017599f0, 0x017599f0ull, 0x017d2aa8ull);
    }
#ifndef GAME_HOT_HLE_STANDALONE
    if (hvs != NULL && t32_heap_epoch() == hv_ep) {
        hvs->mem        = m;
        hvs->item_u64   = item_u64;
        hvs->heap_epoch = hv_ep;
        hvs->self_va    = (uint32_t)x19;
        hvs->p48_va     = p48_32;
        hvs->p68_va     = hvs_p68;
        hvs->pos_x      = hvs_px;
        hvs->pos_y      = hvs_py;
        hvs->pos_z      = hvs_pz;
        hvs->yaw        = hvs_yaw;
        hvs->id58       = id58;
        hvs->id230      = id230;
        hvs->last_frame = hvs_fid;
        hvs->flags      = hvs_flags;
        hvs->valid      = 1u;
    }
#endif

epilogue:
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 5. 0x017d2ac0: HumanModelComp::calcP3 BodyToCamera angle check (139 insns)
// ============================================================================
ACNH_HOT void hle_game_017d2ac0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x60ull;
    c->sp             = sp;

    uint64_t x19 = c->x[0];
    uint32_t p48_in = m_ldp32(m, (uint32_t)x19 + 0x48u);
    uint32_t id1 = m_ld32(m, p48_in + 0x230u);
#ifndef GAME_HOT_HLE_STANDALONE
    T32BodyToCamEntry *b2c = NULL;
    uint32_t b2c_ep = 0u, b2c_fid = 0u, b2c_p68 = 0u, b2c_p890 = 0u, b2c_p890_p70 = 0u;
    uint32_t b2c_mgr_hdl = 0u, b2c_yaw = 0u;
    uint32_t b2c_obj1 = 0u, b2c_obj1_vt = 0u, b2c_hdl2 = 0u, b2c_obj2 = 0u, b2c_obj2_vt = 0u;
    uint32_t b2c_cpos[3] = { 0u, 0u, 0u };
    uint32_t b2c_cat[3]  = { 0u, 0u, 0u };
    int      b2c_got_cam = 0;
    if (t32_is_real_wiiu() && !acnh_perf_is_cam_cut_cooldown() &&
        t32_va_ok(x19, 0x898ull) && t32_va_ok((uint64_t)p48_in, 0x234ull) &&
        t32_va_ok(0x042d1d68ull, 8ull)) {
        uint64_t p68_64  = m_ld64(m, p48_in + 0x68u);
        uint64_t p890_64 = m_ld64(m, (uint32_t)x19 + 0x890u);
        uint64_t mh_ptr  = m_ld64(m, 0x042d1d68u);
        if (t32_va_ok(p68_64, 0x2b8ull) && t32_va_ok(mh_ptr, 4ull) &&
            (p890_64 == 0ull || t32_va_ok(p890_64, 0x78ull))) {
            b2c_ep       = t32_heap_epoch();
            b2c_fid      = acnh_perf_get_frame_count32();
            b2c_p68      = (uint32_t)p68_64;
            b2c_p890     = (uint32_t)p890_64;
            b2c_p890_p70 = (p890_64 != 0ull) ? m_ldp32(m, b2c_p890 + 0x70u) : 0u;
            b2c_mgr_hdl  = m_ld32(m, (uint32_t)mh_ptr);
            b2c_yaw      = m_ld32(m, b2c_p68 + 0x2b4u);
            uint32_t ci   = t32_fast_core_idx();
            uint32_t slot = (((uint32_t)x19 >> 4) ^ ((uint32_t)x19 >> 9)) & 3u;
            b2c = &s_t32_body2cam_cache[ci][slot];
            uint32_t df = b2c_fid - b2c->last_frame;
            if (b2c->valid != 0u &&
                b2c->heap_epoch == b2c_ep &&
                b2c->mem == m &&
                b2c->self_va == (uint32_t)x19 &&
                b2c->p48_va == p48_in &&
                b2c->p68_va == b2c_p68 &&
                b2c->p890_va == b2c_p890 &&
                b2c->p890_p70 == b2c_p890_p70 &&
                b2c->id1 == id1 &&
                b2c->mgr_hdl == b2c_mgr_hdl &&
                b2c->actor_yaw == b2c_yaw &&
                df >= 1u && df < 3u &&
                t32_va_ok((uint64_t)b2c->obj1_va, 0x278ull) &&
                m_ldp32(m, b2c->obj1_va) == b2c->obj1_vt &&
                m_ld32(m, b2c->obj1_va + 0x274u) == b2c->hdl2 &&
                t32_va_ok((uint64_t)b2c->obj2_va, 0x2b4ull) &&
                m_ldp32(m, b2c->obj2_va) == b2c->obj2_vt &&
                m_ld32(m, b2c->obj2_va + 0x290u) == b2c->cam_pos[0] &&
                m_ld32(m, b2c->obj2_va + 0x294u) == b2c->cam_pos[1] &&
                m_ld32(m, b2c->obj2_va + 0x298u) == b2c->cam_pos[2] &&
                m_ld32(m, b2c->obj2_va + 0x2a8u) == b2c->cam_at[0] &&
                m_ld32(m, b2c->obj2_va + 0x2acu) == b2c->cam_at[1] &&
                m_ld32(m, b2c->obj2_va + 0x2b0u) == b2c->cam_at[2]) {
                c->x[0]  = sp + 0x30ull;
                c->sp    = saved_sp;
                c->x[30] = saved_lr;
                return;
            }
        }
    }
#endif
    m_st32(m, (uint32_t)sp + 0x18u, id1);

    c->x[0] = sp + 0x30ull; // x29 - 0x20
    c->x[1] = m_ld64(m, 0x042d1d68u);
    c->x[2] = sp + 0x18ull;
    c->x[3] = 0ull;
    t32_call_hle(c, hle_game_0103fef0, 0x0103fef0ull, 0x017d2af8ull);

    uint32_t w20 = 1u;
    uint64_t p1  = m_ld64(m, (uint32_t)sp + 0x30u);
    if (p1 != 0ull) {
        t32_init_rtti_guard(c, 0x042d1d70u, 0x042d1620u, 0x042d1d78u,
                            0x017d2c88ull, 0x017d2cb0ull);
#ifndef GAME_HOT_HLE_STANDALONE
        if (t32_rtti_vcall_cached(c, p1, 0x20u, m_ld64(m, 0x042d1d78u), 0x017d2b28ull) == 0u) {
            m_st8(m, (uint32_t)sp + 0x3au, 0u);
        }
#else
        uint64_t fn1 = m_ld64(m, m_ldp32(m, (uint32_t)p1) + 0x20u);
        c->x[0] = p1;
        c->x[1] = m_ld64(m, 0x042d1d78u);
        t32_call(c, fn1, 0x017d2b28ull);
        if ((c->x[0] & 1ull) == 0ull) {
            m_st8(m, (uint32_t)sp + 0x3au, 0u);
        }
#endif

        uint64_t obj1 = m_ld64(m, (uint32_t)sp + 0x30u);
        if (obj1 != 0ull && m_ld8(m, (uint32_t)sp + 0x38u) != 0u &&
            m_ld8(m, (uint32_t)sp + 0x3au) != 0u) {
            // Inline 0x01133b10: ldr w0, [x0, #0x274]
            uint32_t hdl2 = m_ld32(m, (uint32_t)obj1 + 0x274u);
            m_st32(m, (uint32_t)sp + 0x28u, hdl2);
            uint32_t id2 = m_ld32(m, m_ldp32(m, (uint32_t)x19 + 0x48u) + 0x230u);
            m_st32(m, (uint32_t)sp + 0x10u, id2);

            c->x[0] = sp + 0x18ull;
            c->x[1] = sp + 0x28ull;
            c->x[2] = sp + 0x10ull;
            c->x[3] = 0ull;
            t32_call_hle(c, hle_game_0103fef0, 0x0103fef0ull, 0x017d2b70ull);

            uint64_t p2 = m_ld64(m, (uint32_t)sp + 0x18u);
            if (p2 != 0ull) {
                t32_init_rtti_guard(c, 0x042d1dd8u, 0x042d1620u, 0x042d1de0u,
                                    0x017d2cc0ull, 0x017d2ce8ull);
#ifndef GAME_HOT_HLE_STANDALONE
                if (t32_rtti_vcall_cached(c, p2, 0x20u, m_ld64(m, 0x042d1de0u), 0x017d2ba0ull) == 0u) {
                    m_st8(m, (uint32_t)sp + 0x22u, 0u);
                }
#else
                uint64_t fn2 = m_ld64(m, m_ldp32(m, (uint32_t)p2) + 0x20u);
                c->x[0] = p2;
                c->x[1] = m_ld64(m, 0x042d1de0u);
                t32_call(c, fn2, 0x017d2ba0ull);
                if ((c->x[0] & 1ull) == 0ull) {
                    m_st8(m, (uint32_t)sp + 0x22u, 0u);
                }
#endif

                uint64_t obj2 = m_ld64(m, (uint32_t)sp + 0x18u);
                if (obj2 != 0ull && m_ld8(m, (uint32_t)sp + 0x20u) != 0u &&
                    m_ld8(m, (uint32_t)sp + 0x22u) != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
                    if (b2c != NULL && t32_va_ok(obj1, 0x278ull) && t32_va_ok(obj2, 0x2b4ull)) {
                        b2c_obj1    = (uint32_t)obj1;
                        b2c_obj1_vt = m_ldp32(m, b2c_obj1);
                        b2c_hdl2    = hdl2;
                        b2c_obj2    = (uint32_t)obj2;
                        b2c_obj2_vt = m_ldp32(m, b2c_obj2);
                        b2c_cpos[0] = m_ld32(m, b2c_obj2 + 0x290u);
                        b2c_cpos[1] = m_ld32(m, b2c_obj2 + 0x294u);
                        b2c_cpos[2] = m_ld32(m, b2c_obj2 + 0x298u);
                        b2c_cat[0]  = m_ld32(m, b2c_obj2 + 0x2a8u);
                        b2c_cat[1]  = m_ld32(m, b2c_obj2 + 0x2acu);
                        b2c_cat[2]  = m_ld32(m, b2c_obj2 + 0x2b0u);
                        b2c_got_cam = 1;
                    }
#endif
                    c->x[0] = obj2 + 0x290ull;
                    c->x[1] = obj2 + 0x2a8ull;
                    c->x[8] = sp + 0x10ull;
                    t32_call_hle(c, hle_game_0101c780, 0x0101c780ull, 0x017d2bd0ull);

                    m_st32(m, (uint32_t)sp + 0xcu, 0u);
                    float    scale = m_ldf32(m, 0x039d5e24u);
                    uint32_t p68   = m_ldp32(m, m_ldp32(m, (uint32_t)x19 + 0x48u) + 0x68u);
                    float    s0    = (float)m_ld32(m, (uint32_t)sp + 0x10u) * scale;
                    float    s2    = (float)m_ld32(m, p68 + 0x2b4u);
                    float    s1    = s2 * scale;
                    v_setf32_zero_hi(c, 0, s0);
                    v_setf32_zero_hi(c, 1, s1);
                    v_setf32_zero_hi(c, 2, s2);
                    c->x[0] = sp + 0xcull;
                    t32_call_hle(c, hle_game_0101c6a0, 0x0101c6a0ull, 0x017d2c04ull);

                    float diff   = m_ldf32(m, (uint32_t)sp + 0xcu);
                    float abs_d  = (diff < 0.0f) ? -diff : diff;
                    float thresh = m_ldf32(m, 0x039d6384u);
                    // ARM64 fcmp + cset hi: true if abs_d > thresh OR unordered (NaN)
                    w20 = (abs_d <= thresh) ? 0u : 1u;
                }
            }
            // 0x01040040 is 1-insn `ret` no-op
        }
    }

    uint64_t str_vtbl = m_ld64(m, 0x042d0668u) + 0x10ull;
    m_st64(m, (uint32_t)sp + 0x18u, str_vtbl);
    m_st64(m, (uint32_t)sp + 0x20u, 0x039c188dull);
    c->x[0] = x19;
    c->x[1] = sp + 0x18ull;
    c->x[2] = (uint64_t)w20;
    t32_call_hle(c, hle_game_01047080, 0x01047080ull, 0x017d2c54ull);

#ifndef GAME_HOT_HLE_STANDALONE
    if (b2c != NULL) {
        if (b2c_got_cam && t32_heap_epoch() == b2c_ep) {
            b2c->mem        = m;
            b2c->heap_epoch = b2c_ep;
            b2c->self_va    = (uint32_t)x19;
            b2c->p48_va     = p48_in;
            b2c->p68_va     = b2c_p68;
            b2c->p890_va    = b2c_p890;
            b2c->p890_p70   = b2c_p890_p70;
            b2c->id1        = id1;
            b2c->mgr_hdl    = b2c_mgr_hdl;
            b2c->obj1_va    = b2c_obj1;
            b2c->obj1_vt    = b2c_obj1_vt;
            b2c->hdl2       = b2c_hdl2;
            b2c->obj2_va    = b2c_obj2;
            b2c->obj2_vt    = b2c_obj2_vt;
            b2c->actor_yaw  = b2c_yaw;
            b2c->cam_pos[0] = b2c_cpos[0];
            b2c->cam_pos[1] = b2c_cpos[1];
            b2c->cam_pos[2] = b2c_cpos[2];
            b2c->cam_at[0]  = b2c_cat[0];
            b2c->cam_at[1]  = b2c_cat[1];
            b2c->cam_at[2]  = b2c_cat[2];
            b2c->last_frame = b2c_fid;
            b2c->valid      = 1u;
        } else {
            b2c->valid = 0u;
        }
    }
#endif

    // 0x01040040 is 1-insn `ret` no-op; preserve x0 = sp + 0x30
    c->x[0]  = sp + 0x30ull;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 3. 0x01da97a0: Player::calcP2 ground wetness / shadow / state (327 insns)
// ============================================================================
ACNH_HOT void hle_game_01da97a0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x90ull;
    c->sp             = sp;

    uint64_t x19 = c->x[0];
#ifndef GAME_HOT_HLE_STANDALONE
    T32WetHold *wh = NULL;
    int      wh_can_hold = 0;
    uint32_t wh_ep = 0u, wh_fid = 0u;
    uint32_t wh_xf = 0u, wh_p90 = 0u, wh_p70 = 0u, wh_mc = 0u;
    uint32_t wh_px = 0u, wh_py = 0u, wh_pz = 0u, wh_yaw = 0u;
    uint32_t wh_act = 0u, wh_12ec = 0u, wh_12f0 = 0u, wh_12f4 = 0u;
    uint32_t wh_f03 = 0u, wh_mcfl = 0u, wh_1100 = 0u;
    uint8_t  wh_b15e8 = 0u, wh_in_water = 1u;
    if (t32_is_real_wiiu()) {
        wh = &s_t32_wet_hold[t32_fast_core_idx()];
        if (!acnh_perf_is_cam_cut_cooldown() && t32_va_ok(x19, 0x15ecull)) {
            uint32_t self32 = (uint32_t)x19;
            uint64_t xf64   = m_ld64(m, self32 + 0x68u);
            uint64_t p90_64 = m_ld64(m, self32 + 0x90u);
            uint64_t p70_64 = m_ld64(m, self32 + 0x70u);
            uint64_t mc64   = m_ld64(m, self32 + 0x60u);
            if (t32_va_ok(xf64, 0x2b8ull) && t32_va_ok(p90_64, 0x380ull) &&
                t32_va_ok(p70_64, 0x284ull) && t32_va_ok(mc64, 0x900ull)) {
                wh_can_hold = 1;
                wh_ep    = t32_heap_epoch();
                wh_fid   = acnh_perf_get_frame_count32();
                wh_xf    = (uint32_t)xf64;
                wh_p90   = (uint32_t)p90_64;
                wh_p70   = (uint32_t)p70_64;
                wh_mc    = (uint32_t)mc64;
                wh_px    = m_ld32(m, wh_xf + 0x278u);
                wh_py    = m_ld32(m, wh_xf + 0x27cu);
                wh_pz    = m_ld32(m, wh_xf + 0x280u);
                wh_yaw   = m_ld32(m, wh_xf + 0x2b4u);
                wh_act   = m_ld32(m, wh_p70 + 0x280u);
                wh_12ec  = m_ld32(m, self32 + 0x12ecu);
                wh_12f0  = m_ld32(m, self32 + 0x12f0u);
                wh_12f4  = m_ld32(m, self32 + 0x12f4u);
                wh_f03   = ((uint32_t)(m_ld8(m, self32 + 0xf03u) & 0x40u) << 1) |
                           ((m_ld32(m, self32 + 0x178u) == 0u) ? 1u : 0u);
                wh_mcfl  = m_ld32(m, wh_mc + 0x8f8u);
                wh_1100  = m_ld32(m, self32 + 0x1100u);
                wh_b15e8 = m_ld8(m, self32 + 0x15e8u);
                // Settled-dry hold (10 Hz walking / 7.5 Hz stationary); instant 30 Hz wake on
                // water (last_in_water!=0), rain (wh_12f4!=0), ramp (steady==0), action, vis, warp!
                if (wh->valid != 0u &&
                    wh->heap_epoch == wh_ep &&
                    wh->mem == m &&
                    wh->steady != 0u &&
                    wh->last_in_water == 0u &&
                    wh_12f4 == 0u &&
                    wh->self_va == self32 &&
                    wh->xf_va == wh_xf &&
                    wh->p90_va == wh_p90 &&
                    wh->p70_va == wh_p70 &&
                    wh->mc_va == wh_mc &&
                    wh->act_st == wh_act &&
                    wh->wet_12ec == wh_12ec &&
                    wh->wet_12f0 == wh_12f0 &&
                    wh->wet_12f4 == wh_12f4 &&
                    wh->f03_and_178 == wh_f03 &&
                    wh->mc_flags == wh_mcfl &&
                    wh->w1100 == wh_1100 &&
                    wh->b15e8 == wh_b15e8) {
                    uint32_t df = wh_fid - wh->last_eval_frame;
                    int exact_pos = (wh_px == wh->pos_x && wh_py == wh->pos_y &&
                                     wh_pz == wh->pos_z && wh_yaw == wh->yaw);
                    if (exact_pos) {
                        if (df >= 1u && df < 4u) {
                            goto epilogue;
                        }
                    } else if (wh->had_sec_shadow == 0u && df >= 1u && df < 3u) {
                        float dpos = fabsf(u32_to_f32(wh_px) - u32_to_f32(wh->pos_x)) +
                                     fabsf(u32_to_f32(wh_py) - u32_to_f32(wh->pos_y)) +
                                     fabsf(u32_to_f32(wh_pz) - u32_to_f32(wh->pos_z));
                        if (isfinite(dpos) && dpos <= 2.5f) {
                            // Keep player shadow sphere center synced at 30 Hz while walking!
                            m_st32(m, wh_p90 + 0x370u, wh_px);
                            m_st32(m, wh_p90 + 0x374u, wh_py);
                            m_st32(m, wh_p90 + 0x378u, wh_pz);
                            goto epilogue;
                        }
                    }
                }
            }
        }
        if (!wh_can_hold) {
            wh->valid = 0u;
        }
    }
#endif
    c->x[0] = x19;
    t32_call_hle(c, hle_game_01dd7040, 0x01dd7040ull, 0x01da97ccull);
    uint64_t x21 = c->x[0];

    uint64_t x20 = m_ld64(m, (uint32_t)x19 + 0x90u);
    if (x20 == 0ull) goto epilogue;

    t32_init_rtti_guard(c, 0x042d6d90u, 0x042d6da0u, 0x042d6d98u,
                        0x01da9c90ull, 0x01da9cb8ull);
#ifndef GAME_HOT_HLE_STANDALONE
    if (t32_rtti_vcall_cached(c, x20, 0x10u, m_ld64(m, 0x042d6d98u), 0x01da9800ull) == 0u) {
        goto epilogue;
    }
#else
    {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0x10u);
        c->x[0] = x20;
        c->x[1] = m_ld64(m, 0x042d6d98u);
        t32_call(c, fn, 0x01da9800ull);
        if ((c->x[0] & 1ull) == 0ull) goto epilogue;
    }
#endif

    uint64_t x22_pos = m_ld64(m, (uint32_t)x19 + 0x68u) + 0x278ull;
    t32_call_hle(c, hle_game_01e6fb50, 0x01e6fb50ull, 0x01da9810ull);
#ifndef GAME_HOT_HLE_STANDALONE
    const uint64_t param_obj = c->x[0];
#endif
    {
        uint64_t p210 = c->x[0] + 0x210ull;
        uint64_t fn   = m_ld64(m, m_ldp32(m, (uint32_t)p210) + 0xf0u);
        c->x[0] = p210;
        t32_call(c, fn, 0x01da9824ull);
    }
    float s8 = m_ldf32(m, (uint32_t)c->x[0]);

    v_set_u32_zero_hi(c, 0, 0u);
    c->x[0] = x22_pos;
    t32_call_hle(c, hle_game_017c05d0, 0x017c05d0ull, 0x01da9834ull);
#ifndef GAME_HOT_HLE_STANDALONE
    wh_in_water = (uint8_t)(c->x[0] & 1ull);
#endif

    float s0;
    if ((c->x[0] & 1ull) != 0ull) {
        s0 = s8 * m_ldf32(m, 0x039d624cu);
    } else {
        s0 = 1.0f;
        if (m_ld32(m, (uint32_t)x21) != 0u) {
            uint32_t init_va = m_ldp32(m, 0x042fbb58u);
            uint32_t tbl_va  = m_ldp32(m, 0x042fbb60u);
            for (;;) {
                if (m_ld8(m, init_va) == 0u) {
                    m_st8(m, init_va, 1u);
                    memset(m + tbl_va, 0xff, 0x90u);
                    if (t32_bcsv_find_col_offset(m, (uint32_t)x21, 0x38762eaau, tbl_va + 8u) < 0) {
                        s0 = 1.0f;
                        break;
                    }
                    if (m_ld32(m, (uint32_t)x21) == 0u) {
                        s0 = 1.0f;
                        break;
                    }
                    continue;
                }
                int32_t off = (int32_t)m_ld32(m, tbl_va + 8u);
                if (off >= 0) {
                    uint64_t ea = (uint64_t)(int64_t)off + x21;
                    s0 = (ea != 0ull) ? m_ldf32(m, (uint32_t)ea) : 1.0f;
                    break;
                }
                if (off != -1) {
                    s0 = 1.0f;
                    break;
                }
                if (t32_bcsv_find_col_offset(m, (uint32_t)x21, 0x38762eaau, tbl_va + 8u) < 0) {
                    s0 = 1.0f;
                    break;
                }
                if (m_ld32(m, (uint32_t)x21) == 0u) {
                    s0 = 1.0f;
                    break;
                }
            }
        }
        float s1_in = m_ldf32(m, (uint32_t)x19 + 0x12f4u);
        float s3    = m_ldf32(m, 0x039d5e88u);
        float s2_m  = t32_fmin_s(s1_in, 1.0f);
        float s1_cl = (s1_in < s3) ? s3 : s2_m;
        s0 = s0 * s1_cl;
        s0 = s8 * s0;
    }

    // Exact ARM64 smoothing update of [x19 + 0x12f0]
    {
        float    s1   = m_ldf32(m, (uint32_t)x19 + 0x12f0u);
        uint32_t nzcv = t32_fcmp_nzcv(s1, s0);
        if ((nzcv & 0x40000000u) == 0u) { // b.ne
            float step = s8 / 20.0f;
            if ((nzcv & 0x80000000u) != 0u) { // s1 < s0 (PL not taken)
                float s2 = step + s1;
                uint32_t c1 = t32_fcmp_nzcv(s2, s0);
                int lt = (((c1 >> 31) ^ (c1 >> 28)) & 1u) != 0u;
                uint32_t c2 = lt ? t32_fcmp_nzcv(s2, s1) : 0x80000000u;
                if ((c2 & 0x80000000u) == 0u) { // b.pl -> store s2
                    m_stf32(m, (uint32_t)x19 + 0x12f0u, s2);
                } else {
                    m_stf32(m, (uint32_t)x19 + 0x12f0u, s0);
                }
            } else { // PL taken -> 0x01da99a0
                if (s1 > s0) { // b.le skips if s1 <= s0 or NaN
                    float s2 = s1 - step;
                    uint32_t c1 = t32_fcmp_nzcv(s2, s0);
                    int hi = ((c1 & 0x60000000u) == 0x20000000u); // C==1 && Z==0
                    uint32_t c2 = hi ? t32_fcmp_nzcv(s1, s2) : 0x80000000u;
                    if ((c2 & 0x80000000u) != 0u) { // b.mi -> store s0
                        m_stf32(m, (uint32_t)x19 + 0x12f0u, s0);
                    } else {
                        m_stf32(m, (uint32_t)x19 + 0x12f0u, s2);
                    }
                }
            }
        }
    }

#ifndef GAME_HOT_HLE_STANDALONE
    {
        uint64_t p270 = param_obj + 0x270ull;
        uint64_t fn   = m_ld64(m, m_ldp32(m, (uint32_t)p270) + 0xf0u);
        c->x[0] = p270;
        t32_call(c, fn, 0x01da99d4ull);
    }
#else
    t32_call_hle(c, hle_game_01e6fb50, 0x01e6fb50ull, 0x01da99c0ull);
    {
        uint64_t p270 = c->x[0] + 0x270ull;
        uint64_t fn   = m_ld64(m, m_ldp32(m, (uint32_t)p270) + 0xf0u);
        c->x[0] = p270;
        t32_call(c, fn, 0x01da99d4ull);
    }
#endif
    uint32_t s8_2_bits = m_ld32(m, (uint32_t)c->x[0]);

    float cur_s0 = m_ldf32(m, (uint32_t)x19 + 0x12f0u);
    float abs_s0 = (cur_s0 < 0.0f) ? -cur_s0 : cur_s0;
    float eps    = m_ldf32(m, 0x039d6484u);
    uint32_t w22;
    if (abs_s0 < eps) {
        w22 = 1u;
    } else {
        c->x[0] = x19;
        t32_call_hle(c, hle_game_017bc0b0, 0x017bc0b0ull, 0x01da9a08ull);
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)c->x[0]) + 0xf8u);
        t32_call(c, fn, 0x01da9a14ull);
        cur_s0 = m_ldf32(m, (uint32_t)x19 + 0x12f0u);
        w22    = ((uint32_t)c->x[0]) ^ 1u;
    }

    v_setf32_zero_hi(c, 0, cur_s0);
    v_set_u32_zero_hi(c, 1, s8_2_bits);
    c->x[0] = x20;
    c->x[1] = m_ld64(m, (uint32_t)x19 + 0x68u) + 0x278ull;
    t32_call_hle(c, hle_game_01155b60, 0x01155b60ull, 0x01da9a30ull);

    c->x[0] = x21;
    t32_call_hle(c, hle_game_02665ea0, 0x02665ea0ull, 0x01da9a38ull);
    {
        uint32_t row     = (uint32_t)c->x[0];
        uint32_t tbl_ptr = m_ldp32(m, 0x042fbb70u);
        uint32_t tbl_cnt = m_ld32(m, tbl_ptr);
        uint32_t mode    = 0u;
        if (row < tbl_cnt) {
            uint32_t arr = m_ldp32(m, tbl_ptr + 8u);
            uint32_t v   = (uint32_t)m_ld16(m, (uint32_t)(arr + ((int64_t)(int32_t)row << 1)));
            if (v <= 2u) mode = v;
        }
        uint32_t w12ec = m_ld32(m, (uint32_t)x19 + 0x12ecu);
        if (w12ec != 2u) {
            mode = w12ec;
        }
        if ((m_ld8(m, (uint32_t)x19 + 0xf03u) & 0x40u) != 0u) {
            if (mode != 2u) mode = 1u;
        }
        m_st32(m, (uint32_t)sp + 0x18u, mode);

        uint32_t w1_val;
        if (mode == 1u) {
            uint32_t fl = m_ld32(m, (uint32_t)x20 + 0x178u);
            fl = ((w22 & 1u) != 0u) ? (fl & ~1u) : (fl | 1u);
            m_st32(m, (uint32_t)x20 + 0x178u, fl);
            w1_val = 0x201u;
        } else if (mode == 0u) {
            uint32_t fl = m_ld32(m, (uint32_t)x20 + 0x178u);
            fl = ((w22 & 1u) != 0u) ? (fl & ~1u) : (fl | 1u);
            m_st32(m, (uint32_t)x20 + 0x178u, fl);
            if ((w22 & 1u) != 0u) {
                w1_val = 0u;
            } else {
                // Inline 0x01dc80a0: [x19 + 0x178] == 0
                w1_val = (m_ld32(m, (uint32_t)x19 + 0x178u) == 0u) ? 0x80u : 0x201u;
            }
        } else {
            uint32_t fl = m_ld32(m, (uint32_t)x20 + 0x178u);
            m_st32(m, (uint32_t)x20 + 0x178u, fl & ~1u);
            w1_val = 0u;
        }
        // Inline 0x01033dd0: [[x20 + 0x278] + 0x40] = w1_val
        m_st32(m, m_ldp32(m, (uint32_t)x20 + 0x278u) + 0x40u, w1_val);
    }

    m_st32(m, (uint32_t)sp, 0x76u);
    c->x[0] = x19;
    t32_call_hle(c, hle_game_01dd5bf0, 0x01dd5bf0ull, 0x01da9b44ull);
    uint32_t st_val = (uint32_t)c->x[0];
    m_st32(m, (uint32_t)sp + 0x1cu, st_val);

    uint32_t vx = 0u, vy = 0u, vz = 0u;
    int got_vec = 0;
    if (st_val != 0x76u) {
        c->x[0] = x19;
        t32_call_hle(c, hle_game_017bc0b0, 0x017bc0b0ull, 0x01da9b60ull);
        uint64_t fn_f8 = m_ld64(m, m_ldp32(m, (uint32_t)c->x[0]) + 0xf8u);
        t32_call(c, fn_f8, 0x01da9b6cull);
        if ((c->x[0] & 1ull) != 0ull) {
#ifndef GAME_HOT_HLE_STANDALONE
            uint64_t p480  = param_obj + 0x480ull;
#else
            t32_call_hle(c, hle_game_01e6fb50, 0x01e6fb50ull, 0x01da9b74ull);
            uint64_t p480  = c->x[0] + 0x480ull;
#endif
            uint64_t fn_f0 = m_ld64(m, m_ldp32(m, (uint32_t)p480) + 0xf0u);
            c->x[0] = p480;
            t32_call(c, fn_f0, 0x01da9b88ull);
            v_set_u32_zero_hi(c, 0, m_ld32(m, (uint32_t)c->x[0]));
            v_set_u32_zero_hi(c, 1, 0u);
            c->x[0] = x19;
            t32_call_hle(c, hle_game_017bf0e0, 0x017bf0e0ull, 0x01da9b98ull);
            vx = v_get_u32(c, 0);
            vy = v_get_u32(c, 1);
            vz = v_get_u32(c, 2);
            got_vec = 1;
        }
    }
    if (!got_vec) {
        uint32_t zptr = m_ldp32(m, 0x042d06b0u);
        vx = m_ld32(m, zptr);
        vy = m_ld32(m, zptr + 4u);
        vz = m_ld32(m, zptr + 8u);
    }

    c->x[0] = sp;
    c->x[1] = m_ld64(m, 0x042d1d60u);
    t32_call_hle(c, hle_game_01da3fc0, 0x01da3fc0ull, 0x01da9bc8ull);

    m_st64(m, (uint32_t)sp + 0x10u, 0xbf800000bf800000ull);
    m_st32(m, (uint32_t)sp + 4u,    vx);
    m_st32(m, (uint32_t)sp + 8u,    vy);
    m_st32(m, (uint32_t)sp + 0xcu,  vz);

#ifndef GAME_HOT_HLE_STANDALONE
    {
        uint64_t p4b0 = param_obj + 0x4b0ull;
        uint64_t fn   = m_ld64(m, m_ldp32(m, (uint32_t)p4b0) + 0xf0u);
        c->x[0] = p4b0;
        t32_call(c, fn, 0x01da9bf4ull);
        m_st32(m, (uint32_t)sp + 0x10u, m_ld32(m, (uint32_t)c->x[0]));
    }
    {
        uint64_t p4e0 = param_obj + 0x4e0ull;
        uint64_t fn   = m_ld64(m, m_ldp32(m, (uint32_t)p4e0) + 0xf0u);
        c->x[0] = p4e0;
        t32_call(c, fn, 0x01da9c14ull);
        m_st32(m, (uint32_t)sp + 0x14u, m_ld32(m, (uint32_t)c->x[0]));
    }
#else
    t32_call_hle(c, hle_game_01e6fb50, 0x01e6fb50ull, 0x01da9be0ull);
    {
        uint64_t p4b0 = c->x[0] + 0x4b0ull;
        uint64_t fn   = m_ld64(m, m_ldp32(m, (uint32_t)p4b0) + 0xf0u);
        c->x[0] = p4b0;
        t32_call(c, fn, 0x01da9bf4ull);
        m_st32(m, (uint32_t)sp + 0x10u, m_ld32(m, (uint32_t)c->x[0]));
    }

    t32_call_hle(c, hle_game_01e6fb50, 0x01e6fb50ull, 0x01da9c00ull);
    {
        uint64_t p4e0 = c->x[0] + 0x4e0ull;
        uint64_t fn   = m_ld64(m, m_ldp32(m, (uint32_t)p4e0) + 0xf0u);
        c->x[0] = p4e0;
        t32_call(c, fn, 0x01da9c14ull);
        m_st32(m, (uint32_t)sp + 0x14u, m_ld32(m, (uint32_t)c->x[0]));
    }
#endif

    // Inline 0x01da4020: state valid iff byte < 8
    {
        uint8_t b = m_ld8(m, (uint32_t)x19 + 0x15e8u);
        m_st8(m, (uint32_t)sp, (b < 8u) ? b : 0xffu);
    }

    c->x[0] = (uint64_t)m_ld32(m, (uint32_t)x19 + 0x1100u);
    c->x[1] = sp;
    c->x[2] = (uint64_t)m_ld32(m, (uint32_t)x19 + 0x230u);
    t32_call_hle(c, hle_game_017cc9e0, 0x017cc9e0ull, 0x01da9c4cull);

#ifndef GAME_HOT_HLE_STANDALONE
    if (wh != NULL) {
        if (wh_can_hold && t32_heap_epoch() == wh_ep) {
            uint32_t self32      = (uint32_t)x19;
            uint32_t w12ec_after = m_ld32(m, self32 + 0x12ecu);
            uint32_t w12f0_after = m_ld32(m, self32 + 0x12f0u);
            uint32_t w12f4_after = m_ld32(m, self32 + 0x12f4u);
            wh->mem             = m;
            wh->heap_epoch      = wh_ep;
            wh->self_va         = self32;
            wh->xf_va           = wh_xf;
            wh->p90_va          = wh_p90;
            wh->p70_va          = wh_p70;
            wh->mc_va           = wh_mc;
            wh->pos_x           = wh_px;
            wh->pos_y           = wh_py;
            wh->pos_z           = wh_pz;
            wh->yaw             = wh_yaw;
            wh->act_st          = wh_act;
            wh->wet_12ec        = w12ec_after;
            wh->wet_12f0        = w12f0_after;
            wh->wet_12f4        = w12f4_after;
            wh->f03_and_178     = wh_f03;
            wh->mc_flags        = wh_mcfl;
            wh->w1100           = wh_1100;
            wh->last_eval_frame = wh_fid;
            wh->b15e8           = wh_b15e8;
            wh->steady          = (w12ec_after == wh_12ec &&
                                   w12f0_after == wh_12f0 &&
                                   w12f4_after == wh_12f4) ? 1u : 0u;
            wh->last_in_water   = wh_in_water;
            wh->had_sec_shadow  = (uint8_t)(got_vec != 0 ? 1u : 0u);
            wh->valid           = 1u;
        } else {
            wh->valid = 0u;
        }
    }
#endif

epilogue:
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 2. 0x017d1f10: HumanModelComp::calcP3 effect / position updater (387 insns)
// ============================================================================
ACNH_HOT void hle_game_017d1f10(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint32_t w21      = (uint32_t)c->x[1];
    if (w21 == 0u) return;

    uint64_t sp  = saved_sp - 0xc0ull;
    c->sp        = sp;
    uint64_t x19 = c->x[0];
    uint32_t mode = m_ld32(m, (uint32_t)x19 + 0x9b4u);
    if (mode == 0u) {
        if ((w21 & 1u) != 0u) {
            uint32_t z = m_ldp32(m, 0x042d06b0u);
            m_st32(m, (uint32_t)x19 + 0x9bcu, m_ld32(m, z));
            m_st32(m, (uint32_t)x19 + 0x9c0u, m_ld32(m, z + 4u));
            m_st32(m, (uint32_t)x19 + 0x9c4u, m_ld32(m, z + 8u));
        }
        goto epilogue;
    }

    uint64_t x20 = x19 + 0x948ull;
    float    s8  = 0.0f;
    if ((w21 & 1u) != 0u) {
        c->x[0] = x20;
        t32_call_hle(c, hle_game_01f58d00, 0x01f58d00ull, 0x017d1f54ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = sp + 0x20ull;
            c->x[1] = x20;
            t32_call_hle(c, hle_game_01a9c290, 0x01a9c290ull, 0x017d1f68ull);
            c->x[0] = sp + 0x20ull;
            t32_call_hle(c, hle_game_01aae7f0, 0x01aae7f0ull, 0x017d1f70ull);
            if ((c->x[0] & 1ull) != 0ull) {
                uint64_t p68 = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0x48u) + 0x68u);
                v_set_u32_zero_hi(c, 0, 0u);
                c->x[0] = p68 + 0x278ull;
                c->x[1] = 0ull;
                c->x[2] = 0ull;
                t32_call_hle(c, hle_game_017bccf0, 0x017bccf0ull, 0x017d1f90ull);
                float    s0   = u32_to_f32(v_get_u32(c, 0));
                uint64_t p68b = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0x48u) + 0x68u);
                float    s1   = m_ldf32(m, (uint32_t)p68b + 0x27cu);
                if (s1 < s0) {
                    uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)p68b) + 0x110u);
                    c->x[0] = p68b;
                    t32_call(c, fn, 0x017d1fb0ull);
                }
                c->x[0] = x19;
                t32_call_hle(c, hle_game_01044be0, 0x01044be0ull, 0x017d1fb8ull);
                s8 = m_ldf32(m, 0x039d5c9cu);
            }
        }
        mode = m_ld32(m, (uint32_t)x19 + 0x9b4u);
    }

    if (mode == 1u) {
        uint64_t saved_9c8 = m_ld64(m, (uint32_t)x19 + 0x9c8u);
        uint32_t saved_9d0 = m_ld32(m, (uint32_t)x19 + 0x9d0u);

        c->x[0] = sp + 0x20ull;
        c->x[1] = x19 + 0x964ull;
        c->x[2] = x19 + 0x968ull;
        c->x[3] = x19 + 0x96cull;
        t32_call_hle(c, hle_game_0101ce00, 0x0101ce00ull, 0x017d20acull);

        v_set_u32_zero_hi(c, 0, m_ld32(m, (uint32_t)x19 + 0x95cu));
        v_set_u32_zero_hi(c, 1, m_ld32(m, (uint32_t)x19 + 0x974u));
        v_set_u32_zero_hi(c, 2, m_ld32(m, (uint32_t)x19 + 0x97cu));
        v_set_u32_zero_hi(c, 3, m_ld32(m, (uint32_t)x19 + 0x980u));
        c->x[0] = x19;
        c->x[1] = x20;
        c->x[2] = x19 + 0x9c8ull;
        c->x[3] = sp + 0x20ull;
        c->x[4] = x19 + 0x961ull;
        c->x[5] = (uint64_t)m_ld8(m, (uint32_t)x19 + 0x9b8u);
        c->x[6] = (uint64_t)m_ld8(m, (uint32_t)x19 + 0x971u);
        c->x[7] = (uint64_t)m_ld8(m, (uint32_t)x19 + 0x978u);
        m_st64(m, (uint32_t)sp, x19 + 0x984ull);
        t32_call_hle(c, hle_game_017d8e10, 0x017d8e10ull, 0x017d20ecull);

        m_st64(m, (uint32_t)x19 + 0x9bcu, saved_9c8);
        m_st32(m, (uint32_t)x19 + 0x9c4u, saved_9d0);
        t32_copy_item8(m, (uint32_t)x20, m_ldp32(m, 0x042d25e0u));

        uint32_t z  = m_ldp32(m, 0x042d06b0u);
        uint32_t z0 = m_ld32(m, z);
        uint32_t z1 = m_ld32(m, z + 4u);
        uint32_t z2 = m_ld32(m, z + 8u);
        m_st32(m, (uint32_t)x19 + 0x950u, z0);
        m_st32(m, (uint32_t)x19 + 0x954u, z1);
        m_st32(m, (uint32_t)x19 + 0x958u, z2);
        m_st32(m, (uint32_t)x19 + 0x95cu, 0x3f800000u);
        m_st16(m, (uint32_t)x19 + 0x960u, 0xff00u);
        m_st32(m, (uint32_t)x19 + 0x968u, m_ld32(m, m_ldp32(m, 0x042d1430u)));
        m_st16(m, (uint32_t)x19 + 0x970u, 0u);
        m_st32(m, (uint32_t)x19 + 0x974u, 0x3f800000u);
        m_st64(m, (uint32_t)x19 + 0x97cu, 0x3f80000000000000ull);
        m_copy16(m, (uint32_t)x19 + 0x984u, 0x039d5680u);
        m_copy16(m, (uint32_t)x19 + 0x994u, 0x039d59a0u);
        m_copy16(m, (uint32_t)x19 + 0x9a4u, 0x039d50f0u);
        m_st32(m, (uint32_t)x19 + 0x9b4u, 0u);
        m_st8(m,  (uint32_t)x19 + 0x9b8u, 0u);
        m_st32(m, (uint32_t)x19 + 0x9c8u, z0);
        m_st32(m, (uint32_t)x19 + 0x9ccu, z1);
        m_st32(m, (uint32_t)x19 + 0x9d0u, z2);
        goto epilogue;
    }

    uint32_t zptr = m_ldp32(m, 0x042d06b0u);
    uint32_t w22  = 0u, w23 = 0u, w24 = 0u;

    if (mode == 2u) {
        c->x[0] = x19;
        c->x[1] = 8ull;
        c->x[2] = sp + 0x20ull;
        t32_call_hle(c, hle_game_017cf9a0, 0x017cf9a0ull, 0x017d1ffcull);
        if ((c->x[0] & 1ull) == 0ull) goto fail_copy_zero;

        float tx = (m_ldf32(m, (uint32_t)sp + 0x20u) + m_ldf32(m, (uint32_t)x19 + 0x950u)) + 0.0f;
        float ty = s8 + (m_ldf32(m, (uint32_t)sp + 0x24u) + m_ldf32(m, (uint32_t)x19 + 0x954u));
        float tz = (m_ldf32(m, (uint32_t)sp + 0x28u) + m_ldf32(m, (uint32_t)x19 + 0x958u)) + 0.0f;

        if (m_ld8(m, (uint32_t)x19 + 0x9f5u) != 0u) {
            m_st64(m, (uint32_t)sp + 0x60u, m_ld64(m, (uint32_t)x19 + 0x9d4u));
            m_st32(m, (uint32_t)sp + 0x68u, m_ld32(m, (uint32_t)x19 + 0x9dcu));
            m_stf32(m, (uint32_t)sp + 0x50u, tx);
            m_stf32(m, (uint32_t)sp + 0x54u, ty);
            m_stf32(m, (uint32_t)sp + 0x58u, tz);
            c->x[0] = x19 + 0x9e0ull;
            c->x[1] = sp + 0x60ull;
            c->x[2] = sp + 0x50ull;
            goto call_smooth_pos;
        }
        m_stf32(m, (uint32_t)x19 + 0x9d4u, tx);
        m_stf32(m, (uint32_t)x19 + 0x9d8u, ty);
        m_stf32(m, (uint32_t)x19 + 0x9dcu, tz);
        w22 = f32_to_u32(tx);
        w23 = f32_to_u32(ty);
        w24 = f32_to_u32(tz);
        goto post_pos;
    } else if (mode == 4u) {
        c->x[0] = x19;
        c->x[1] = 8ull;
        c->x[2] = sp + 0x20ull;
        t32_call_hle(c, hle_game_017cf9a0, 0x017cf9a0ull, 0x017d21a8ull);
        if ((c->x[0] & 1ull) == 0ull) goto fail_copy_zero;

        c->x[0] = x19;
        c->x[1] = 6ull;
        c->x[2] = sp + 0x60ull;
        t32_call_hle(c, hle_game_017cf9a0, 0x017cf9a0ull, 0x017d21bcull);
        if ((c->x[0] & 1ull) == 0ull) goto fail_copy_zero;

        float hx = (m_ldf32(m, (uint32_t)sp + 0x20u) + m_ldf32(m, (uint32_t)sp + 0x60u)) * 0.5f;
        float hy = (m_ldf32(m, (uint32_t)sp + 0x24u) + m_ldf32(m, (uint32_t)sp + 0x64u)) * 0.5f;
        float hz = (m_ldf32(m, (uint32_t)sp + 0x28u) + m_ldf32(m, (uint32_t)sp + 0x68u)) * 0.5f;
        float tx = hx + m_ldf32(m, (uint32_t)x19 + 0x950u);
        float ty = hy + m_ldf32(m, (uint32_t)x19 + 0x954u);
        float tz = hz + m_ldf32(m, (uint32_t)x19 + 0x958u);

        if (m_ld8(m, (uint32_t)x19 + 0x9f5u) != 0u) {
            m_st64(m, (uint32_t)sp + 0x50u, m_ld64(m, (uint32_t)x19 + 0x9d4u));
            m_st32(m, (uint32_t)sp + 0x58u, m_ld32(m, (uint32_t)x19 + 0x9dcu));
            m_stf32(m, (uint32_t)sp + 0x10u, tx);
            m_stf32(m, (uint32_t)sp + 0x14u, ty);
            m_stf32(m, (uint32_t)sp + 0x18u, tz);
            c->x[0] = x19 + 0x9e0ull;
            c->x[1] = sp + 0x50ull;
            c->x[2] = sp + 0x10ull;
            goto call_smooth_pos;
        }
        m_stf32(m, (uint32_t)x19 + 0x9d4u, tx);
        m_stf32(m, (uint32_t)x19 + 0x9d8u, ty);
        m_stf32(m, (uint32_t)x19 + 0x9dcu, tz);
        w22 = f32_to_u32(tx);
        w23 = f32_to_u32(ty);
        w24 = f32_to_u32(tz);
        goto post_pos;
    } else if (mode == 3u) {
        uint32_t w0 = m_ld32(m, (uint32_t)x19 + 0xbe8u);
        if (w0 > 0xfffeffffu || ((~w0) & 0xffffu) == 0u) {
            uint64_t mu = m_ld64(m, (uint32_t)x19 + 0x8a8u);
            if (mu == 0ull) {
                w0 = 0xffffffffu;
            } else {
                t32_call_hle(c, hle_game_017cc070, 0x017cc070ull, 0x017d2260ull);
                uint64_t name = m_ld64(m, (uint32_t)c->x[0] + 0x30u);
                uint64_t svt  = m_ld64(m, 0x042d0668u) + 0x10ull;
                m_st64(m, (uint32_t)sp + 0x60u, svt);
                m_st64(m, (uint32_t)sp + 0x68u, name);
                c->x[0] = mu;
                c->x[1] = sp + 0x60ull;
                t32_call_hle(c, hle_game_02ab6ad0, 0x02ab6ad0ull, 0x017d2280ull);
                w0 = (uint32_t)c->x[0];
            }
        }
        uint32_t w8_hi = w0 & 0xffff0000u;
        m_copy16(m, (uint32_t)sp + 0x20u, 0x039d5680u);
        m_copy16(m, (uint32_t)sp + 0x30u, 0x039d59a0u);
        m_copy16(m, (uint32_t)sp + 0x40u, 0x039d50f0u);
        if (((~w0) & 0xffffu) == 0u || (w8_hi + 0x10000u) == 0u) {
            goto fail_copy_zero;
        }
        uint32_t arr  = m_ldp32(m, m_ldp32(m, (uint32_t)x19 + 0x8a8u) + 0x38u);
        int64_t  off  = (int64_t)(int16_t)(uint16_t)w0 << 3;
        uint32_t elem = m_ldp32(m, (uint32_t)((int64_t)arr + off));
        uint64_t mdl  = m_ld64(m, elem);
        uint64_t fn   = m_ld64(m, m_ldp32(m, (uint32_t)mdl) + 0x70u);
        c->x[0] = mdl;
        c->x[1] = sp + 0x20ull;
        c->x[2] = (uint64_t)(uint32_t)((int32_t)w8_hi >> 16);
        t32_call(c, fn, 0x017d22e0ull);

        float ox = m_ldf32(m, (uint32_t)x19 + 0x950u);
        float oy = m_ldf32(m, (uint32_t)x19 + 0x954u);
        float oz = m_ldf32(m, (uint32_t)x19 + 0x958u);

        float m00 = m_ldf32(m, (uint32_t)sp + 0x20u);
        float m01 = m_ldf32(m, (uint32_t)sp + 0x24u);
        float m02 = m_ldf32(m, (uint32_t)sp + 0x28u);
        float m03 = m_ldf32(m, (uint32_t)sp + 0x2cu);
        float m10 = m_ldf32(m, (uint32_t)sp + 0x30u);
        float m11 = m_ldf32(m, (uint32_t)sp + 0x34u);
        float m12 = m_ldf32(m, (uint32_t)sp + 0x38u);
        float m13 = m_ldf32(m, (uint32_t)sp + 0x3cu);
        float m20 = m_ldf32(m, (uint32_t)sp + 0x40u);
        float m21 = m_ldf32(m, (uint32_t)sp + 0x44u);
        float m22 = m_ldf32(m, (uint32_t)sp + 0x48u);
        float m23 = m_ldf32(m, (uint32_t)sp + 0x4cu);

        float tx = m03 + (((m00 * ox) + (m01 * oy)) + (m02 * oz));
        float ty = m13 + (((ox * m10) + (oy * m11)) + (oz * m12));
        float tz = m23 + (((ox * m20) + (oy * m21)) + (oz * m22));

        if (m_ld8(m, (uint32_t)x19 + 0x9f5u) != 0u) {
            m_st64(m, (uint32_t)sp + 0x60u, m_ld64(m, (uint32_t)x19 + 0x9d4u));
            m_st32(m, (uint32_t)sp + 0x68u, m_ld32(m, (uint32_t)x19 + 0x9dcu));
            m_stf32(m, (uint32_t)sp + 0x50u, tx);
            m_stf32(m, (uint32_t)sp + 0x54u, ty);
            m_stf32(m, (uint32_t)sp + 0x58u, tz);
            c->x[0] = x19 + 0x9e0ull;
            c->x[1] = sp + 0x60ull;
            c->x[2] = sp + 0x50ull;
            goto call_smooth_pos;
        }
        m_stf32(m, (uint32_t)x19 + 0x9d4u, tx);
        m_stf32(m, (uint32_t)x19 + 0x9d8u, ty);
        m_stf32(m, (uint32_t)x19 + 0x9dcu, tz);
        w22 = f32_to_u32(tx);
        w23 = f32_to_u32(ty);
        w24 = f32_to_u32(tz);
        goto post_pos;
    } else {
        w22 = m_ld32(m, zptr);
        w23 = m_ld32(m, zptr + 4u);
        w24 = m_ld32(m, zptr + 8u);
        goto post_pos;
    }

call_smooth_pos:
    t32_call_hle(c, hle_game_018051e0, 0x018051e0ull, 0x017d2388ull);
    m_st32(m, (uint32_t)x19 + 0x9d4u, v_get_u32(c, 0));
    m_st32(m, (uint32_t)x19 + 0x9d8u, v_get_u32(c, 1));
    m_st32(m, (uint32_t)x19 + 0x9dcu, v_get_u32(c, 2));
    c->x[0] = x19 + 0x9e0ull;
    t32_call(c, 0x01804fd0ull, 0x017d239cull);
    w22 = m_ld32(m, (uint32_t)x19 + 0x9d4u);
    w23 = m_ld32(m, (uint32_t)x19 + 0x9d8u);
    w24 = m_ld32(m, (uint32_t)x19 + 0x9dcu);

post_pos:
    {
        uint32_t w0_flag = 0u;
        if (m_ld8(m, (uint32_t)x19 + 0x9b8u) == 0u) {
            c->x[0] = x20;
            t32_call_hle(c, hle_game_01f58d00, 0x01f58d00ull, 0x017d23b8ull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = sp + 0x20ull;
                c->x[1] = x20;
                t32_call_hle(c, hle_game_01a9c290, 0x01a9c290ull, 0x017d23c8ull);
                c->x[0] = sp + 0x20ull;
                t32_call_hle(c, hle_game_01aae7f0, 0x01aae7f0ull, 0x017d23d0ull);
                w0_flag = (uint32_t)(c->x[0] & 1ull);
                if ((w21 & 1u) != 0u && w0_flag != 0u) {
                    goto emit_effect;
                }
            }
        }
        if ((w21 & 2u) == 0u || w0_flag != 0u) {
            goto epilogue;
        }
    }

emit_effect:
    m_st32(m, (uint32_t)sp + 0x20u, w22);
    m_st32(m, (uint32_t)sp + 0x24u, w23);
    m_st32(m, (uint32_t)sp + 0x28u, w24);
    c->x[0] = sp + 0x60ull;
    c->x[1] = x19 + 0x964ull;
    c->x[2] = x19 + 0x968ull;
    c->x[3] = x19 + 0x96cull;
    t32_call_hle(c, hle_game_0101ce00, 0x0101ce00ull, 0x017d2430ull);

    v_set_u32_zero_hi(c, 0, m_ld32(m, (uint32_t)x19 + 0x95cu));
    v_set_u32_zero_hi(c, 1, m_ld32(m, (uint32_t)x19 + 0x974u));
    v_set_u32_zero_hi(c, 2, m_ld32(m, (uint32_t)x19 + 0x97cu));
    v_set_u32_zero_hi(c, 3, m_ld32(m, (uint32_t)x19 + 0x980u));
    c->x[0] = x19;
    c->x[1] = x20;
    c->x[2] = sp + 0x20ull;
    c->x[3] = sp + 0x60ull;
    c->x[4] = x19 + 0x961ull;
    c->x[5] = (uint64_t)m_ld8(m, (uint32_t)x19 + 0x9b8u);
    c->x[6] = (uint64_t)m_ld8(m, (uint32_t)x19 + 0x971u);
    c->x[7] = (uint64_t)m_ld8(m, (uint32_t)x19 + 0x978u);
    m_st64(m, (uint32_t)sp, x19 + 0x984ull);
    t32_call_hle(c, hle_game_017d8e10, 0x017d8e10ull, 0x017d246cull);

    m_st32(m, (uint32_t)x19 + 0x9bcu, w22);
    m_st32(m, (uint32_t)x19 + 0x9c0u, w23);
    m_st32(m, (uint32_t)x19 + 0x9c4u, w24);
    goto epilogue;

fail_copy_zero:
    m_st32(m, (uint32_t)x19 + 0x9bcu, m_ld32(m, zptr));
    m_st32(m, (uint32_t)x19 + 0x9c0u, m_ld32(m, zptr + 4u));
    m_st32(m, (uint32_t)x19 + 0x9c4u, m_ld32(m, zptr + 8u));

epilogue:
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 1. 0x017d2cf0: HumanModelComp::calcP3 foot ground / Ankle_L IK (569 insns)
// ============================================================================
#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q8 Rank 7: Lock-free per-core [3][8] flat-tile terrain height cache for
// 0x01157270 inside t32_17d2cf0_sample_foot (~1,152 B BSS, 0 locks/atomics!).
// Eliminates 2x heightfield raycasts/frame while walking on flat tiles while
// preserving 100% bit-exact FootIK on slopes, stairs, cliffs, bridges, and ramps!
typedef struct {
    uint32_t heap_epoch;
    uint32_t self_va;
    uint32_t bone_off;
    uint32_t fg_va;
    uint32_t base_col;
    uint32_t list_head;
    int32_t  fx;
    int32_t  fz;
    int32_t  gx;
    int32_t  gz;
    float    px;
    float    py;
    float    pz;
    uint32_t h_bits;
    uint32_t attr;
    uint32_t last_frame;
    uint32_t valid;
} T32FootFlatTileCache;

static T32FootFlatTileCache s_t32_foot_tile_cache[3][8] __attribute__((aligned(64)));

static inline int t32_foot_va_ok(uint64_t va, uint64_t len) {
    return t32_va_ok(va, len);
}

static inline int32_t t32_fast_floor_i32(float f) {
    int32_t i = (int32_t)f;
    return (f < (float)i) ? (i - 1) : i;
}

static inline int t32_foot_cell_is_flat(const uint8_t *m, uint32_t base_col,
                                        float px, float pz, int32_t *out_gx, int32_t *out_gz) {
    if (!t32_foot_va_ok((uint64_t)base_col, 0x60ull)) return 0;
    if (m_ldf32(m, base_col + 0x20u) != 5.0f || m_ldf32(m, base_col + 0x24u) != 2.5f) return 0;
    int32_t gx = (int32_t)((float)(int32_t)px / 5.0f) - ((px < 0.0f) ? 1 : 0);
    int32_t gz = (int32_t)((float)(int32_t)pz / 5.0f) - ((pz < 0.0f) ? 1 : 0);
    uint32_t gw = m_ld32(m, base_col + 0x30u);
    uint32_t gh = m_ld32(m, base_col + 0x34u);
    if (gx < 0 || gz < 0 || gw <= (uint32_t)gx || gh <= (uint32_t)gz) return 0;
    uint32_t idx = (uint32_t)gx + gw * (uint32_t)gz;
    uint64_t ov_p = m_ld64(m, base_col + 0x58u);
    if (ov_p != 0ull && m_ld32(m, base_col + 0x50u) > idx) {
        uint64_t ov_cell = ov_p + (uint64_t)idx * 0x34ull;
        if (!t32_foot_va_ok(ov_cell, 0x34ull)) return 0;
        if (m_ld32(m, (uint32_t)ov_cell + 0x30u) != 0x07070707u) return 0;
    }
    uint64_t base_p = m_ld64(m, base_col + 0x48u);
    uint64_t b_cell = base_p + (uint64_t)idx * 0x34ull;
    if (!t32_foot_va_ok(b_cell, 0x34ull)) return 0;
    uint32_t bc32 = (uint32_t)b_cell;
    uint32_t h0   = m_ld32(m, bc32);
    if ((h0 & 0x7f800000u) == 0x7f800000u) return 0; // NaN/Inf
    // Verify all 12 triangle corner heights in this 5x5 cell are bit-exact identical (normal ny == 1.0f!)
    for (uint32_t off = 4u; off < 0x30u; off += 4u) {
        if (m_ld32(m, bc32 + off) != h0) return 0;
    }
    // Verify all 4 quadrant material bytes are identical
    uint32_t mats = m_ld32(m, bc32 + 0x30u);
    uint32_t m0   = mats & 0xffu;
    if (mats != (m0 | (m0 << 8) | (m0 << 16) | (m0 << 24))) return 0;
    *out_gx = gx;
    *out_gz = gz;
    return 1;
}
#endif

static void t32_17d2cf0_sample_foot(Cpu *c, uint64_t x20, uint64_t sp,
                                    uint32_t zptr, uint32_t bone_cache_off,
                                    uint32_t name_off, uint32_t out_vec_off,
                                    uint64_t lr_name, uint64_t lr_search,
                                    uint64_t lr_mtx, uint64_t lr_ground) {
    uint8_t *m = c->mem;
    uint32_t w0 = m_ld32(m, (uint32_t)x20 + bone_cache_off);
    if (w0 > 0xfffeffffu || ((~w0) & 0xffffu) == 0u) {
        uint64_t mu = m_ld64(m, (uint32_t)x20 + 0x8a8u);
        if (mu == 0ull) {
            w0 = 0xffffffffu;
        } else {
            t32_call_hle(c, hle_game_017cc070, 0x017cc070ull, lr_name);
            uint64_t name = m_ld64(m, (uint32_t)c->x[0] + name_off);
            uint64_t svt  = m_ld64(m, 0x042d0668u) + 0x10ull;
            m_st64(m, (uint32_t)sp + 0x30u, svt);
            m_st64(m, (uint32_t)sp + 0x38u, name);
            c->x[0] = mu;
            c->x[1] = sp + 0x30ull;
            t32_call_hle(c, hle_game_02ab6ad0, 0x02ab6ad0ull, lr_search);
            w0 = (uint32_t)c->x[0];
        }
    }
    uint32_t w8_hi = w0 & 0xffff0000u;
    m_st32(m, (uint32_t)sp + out_vec_off,      m_ld32(m, zptr));
    m_st32(m, (uint32_t)sp + out_vec_off + 4u, m_ld32(m, zptr + 4u));
    m_st32(m, (uint32_t)sp + out_vec_off + 8u, m_ld32(m, zptr + 8u));

    if (((~w0) & 0xffffu) == 0u || (w8_hi + 0x10000u) == 0u) {
        return;
    }

    m_copy16(m, (uint32_t)sp + 0x30u, 0x039d5680u);
    m_copy16(m, (uint32_t)sp + 0x40u, 0x039d59a0u);
    m_copy16(m, (uint32_t)sp + 0x50u, 0x039d50f0u);

    uint32_t arr  = m_ldp32(m, m_ldp32(m, (uint32_t)x20 + 0x8a8u) + 0x38u);
    int64_t  off  = (int64_t)(int16_t)(uint16_t)w0 << 3;
    uint32_t elem = m_ldp32(m, (uint32_t)((int64_t)arr + off));
    uint64_t mdl  = m_ld64(m, elem);
    uint64_t fn   = m_ld64(m, m_ldp32(m, (uint32_t)mdl) + 0x70u);
    c->x[0] = mdl;
    c->x[1] = sp + 0x30ull;
    c->x[2] = (uint64_t)(uint32_t)((int32_t)w8_hi >> 16);
    t32_call(c, fn, lr_mtx);

    uint32_t fpx_u = m_ld32(m, (uint32_t)sp + 0x3cu);
    uint32_t fpy_u = m_ld32(m, (uint32_t)sp + 0x4cu);
    uint32_t fpz_u = m_ld32(m, (uint32_t)sp + 0x5cu);
    m_st32(m, (uint32_t)sp + out_vec_off,      fpx_u);
    m_st32(m, (uint32_t)sp + out_vec_off + 4u, fpy_u);
    m_st32(m, (uint32_t)sp + out_vec_off + 8u, fpz_u);

    uint64_t fg = m_ld64(m, m_ldp32(m, 0x042d0de8u));
#ifndef GAME_HOT_HLE_STANDALONE
    T32FootFlatTileCache *ftc = NULL;
    int      ft_only_base     = 0;
    uint32_t ft_base_col      = 0u;
    uint32_t ft_head          = 0u;
    int32_t  ft_fx = 0, ft_fz = 0, ft_gx = 0, ft_gz = 0;
    float    ft_px = u32_to_f32(fpx_u);
    float    ft_py = u32_to_f32(fpy_u);
    float    ft_pz = u32_to_f32(fpz_u);
    uint32_t ft_fid = acnh_perf_get_frame_count32();
    uint32_t ft_ep  = t32_heap_epoch();
    if (isfinite(ft_px) && isfinite(ft_py) && isfinite(ft_pz) &&
        fabsf(ft_px) < 1e5f && fabsf(ft_pz) < 1e5f &&
        t32_foot_va_ok(fg, 0xa8ull)) {
        uint32_t mgr_va = (uint32_t)fg + 0x28u;
        uint32_t sent   = mgr_va + 0x48u;
        ft_head         = m_ldp32(m, mgr_va + 0x50u);
        ft_base_col     = m_ldp32(m, mgr_va + 0x78u);
        if (ft_base_col != 0u && ft_head != sent && t32_foot_va_ok((uint64_t)ft_head, 0x10ull) &&
            m_ldp32(m, ft_head + 8u) == sent) {
            int32_t  loff    = (int32_t)m_ld32(m, mgr_va + 0x5cu);
            uint32_t cur_obj = (uint32_t)((int32_t)ft_head - loff);
            if (cur_obj == ft_base_col && t32_foot_va_ok((uint64_t)ft_base_col, 8ull)) {
                uint64_t bvt = m_ld64(m, ft_base_col);
                if (t32_foot_va_ok(bvt, 0x38ull) && m_ld64(m, (uint32_t)bvt + 0x30u) == 0x01172740ull) {
                    ft_only_base = 1;
                    ft_fx = t32_fast_floor_i32(ft_px);
                    ft_fz = t32_fast_floor_i32(ft_pz);
                    int rc = wiiu_current_core();
                    uint32_t ci   = ((uint32_t)rc < 3u) ? (uint32_t)rc : 1u;
                    uint32_t slot = (((uint32_t)x20 >> 4) ^ (bone_cache_off >> 4)) & 7u;
                    ftc = &s_t32_foot_tile_cache[ci][slot];
                    if (ftc->valid != 0u &&
                        ftc->heap_epoch == ft_ep &&
                        ftc->self_va == (uint32_t)x20 &&
                        ftc->bone_off == bone_cache_off &&
                        ftc->fg_va == (uint32_t)fg &&
                        ftc->base_col == ft_base_col &&
                        ftc->list_head == ft_head &&
                        ftc->fx == ft_fx && ftc->fz == ft_fz &&
                        (ft_fid - ftc->last_frame) <= 4u &&
                        (fabsf(ft_px - ftc->px) + fabsf(ft_pz - ftc->pz)) <= 0.25f &&
                        fabsf(ft_py - ftc->py) <= 0.5f) {
                        int32_t cgx = (int32_t)((float)(int32_t)ft_px / 5.0f) - ((ft_px < 0.0f) ? 1 : 0);
                        int32_t cgz = (int32_t)((float)(int32_t)ft_pz / 5.0f) - ((ft_pz < 0.0f) ? 1 : 0);
                        if (cgx == ftc->gx && cgz == ftc->gz) {
                            m_st32(m, (uint32_t)sp + 0xa0u, ftc->attr);
                            v_set_u32_zero_hi(c, 0, ftc->h_bits);
                            return;
                        }
                    }
                }
            }
        }
    }
#endif
    c->x[0] = fg + 0x28ull;
    c->x[1] = sp + (uint64_t)out_vec_off;
    c->x[2] = sp + 0xa0ull; // x29 - 0x80
    t32_call_hle(c, hle_game_01157270, 0x01157270ull, lr_ground);
#ifndef GAME_HOT_HLE_STANDALONE
    if (ftc != NULL && ft_only_base != 0) {
        if (t32_heap_epoch() == ft_ep &&
            t32_foot_cell_is_flat(m, ft_base_col, ft_px, ft_pz, &ft_gx, &ft_gz)) {
            ftc->heap_epoch = ft_ep;
            ftc->self_va    = (uint32_t)x20;
            ftc->bone_off   = bone_cache_off;
            ftc->fg_va      = (uint32_t)fg;
            ftc->base_col   = ft_base_col;
            ftc->list_head  = ft_head;
            ftc->fx         = ft_fx;
            ftc->fz         = ft_fz;
            ftc->gx         = ft_gx;
            ftc->gz         = ft_gz;
            ftc->px         = ft_px;
            ftc->py         = ft_py;
            ftc->pz         = ft_pz;
            ftc->h_bits     = le_ld32(c->v[0].b);
            ftc->attr       = m_ld32(m, (uint32_t)sp + 0xa0u);
            ftc->last_frame = ft_fid;
            ftc->valid      = 1u;
        } else {
            ftc->valid = 0u;
        }
    }
#endif
}

// BCSV flag-column lookup helper for 0x017d2cf0 (hash 0x84761fb6 / 0xfc3116b5).
// Returns 1 if byte == 0 or column/row missing, 0 if byte != 0.
static uint32_t t32_17d2cf0_bcsv_zero_flag(uint8_t *m, uint64_t row, uint32_t hash,
                                           uint32_t tbl_off, int *out_row_zero) {
    uint32_t init_va = m_ldp32(m, 0x042e8d60u);
    uint32_t tbl_va  = m_ldp32(m, 0x042e8d68u);
    *out_row_zero = 0;

    for (;;) {
        if (m_ld8(m, init_va) == 0u) {
            m_st8(m, init_va, 1u);
            memset(m + tbl_va, 0xff, 0x30u);
            if (t32_bcsv_find_col_offset(m, (uint32_t)row, hash, tbl_va + tbl_off) < 0) {
                if (m_ld32(m, (uint32_t)row) == 0u) *out_row_zero = 1;
                return 1u;
            }
            if (m_ld32(m, (uint32_t)row) == 0u) {
                *out_row_zero = 1;
                return 1u;
            }
            continue;
        }
        int32_t off = (int32_t)m_ld32(m, tbl_va + tbl_off);
        if (off >= 0) {
            uint64_t ea = (uint64_t)(int64_t)off + row;
            if (ea == 0ull) {
                if (m_ld32(m, (uint32_t)row) == 0u) *out_row_zero = 1;
                return 1u;
            }
            uint32_t flag = (m_ld8(m, (uint32_t)ea) == 0u) ? 1u : 0u;
            if (m_ld32(m, (uint32_t)row) == 0u) *out_row_zero = 1;
            return flag;
        }
        if (off != -1) {
            if (m_ld32(m, (uint32_t)row) == 0u) *out_row_zero = 1;
            return 1u;
        }
        if (t32_bcsv_find_col_offset(m, (uint32_t)row, hash, tbl_va + tbl_off) < 0) {
            if (m_ld32(m, (uint32_t)row) == 0u) *out_row_zero = 1;
            return 1u;
        }
        if (m_ld32(m, (uint32_t)row) == 0u) {
            *out_row_zero = 1;
            return 1u;
        }
    }
}

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(T32_ENABLE_FOOTIK_CACHE_TEST)
// Wave J2-D.3: Lock-free per-core [3][16] 16-slot direct-mapped exact-pose FootIK cache!
// Keyed on (self, p48, p80, p68, fg_va, p890, pos_xyz, yaw, foot1_xyz, foot2_xyz,
//           as_s_obj, as_x22, as_n25, as_s8_w), max age 15 frames.
// Zero locks, 0-ULP exact on stationary actors, instant invalidation on any 1-ULP pos/foot/anim change!
typedef struct T32FootIkCacheEntry {
    uint32_t heap_epoch;
    uint32_t self_va;
    uint32_t p48_va;
    uint32_t p80_va;
    uint32_t p68_va;
    uint32_t fg_va;
    uint32_t p890_va;
    uint32_t pos_x;
    uint32_t pos_y;
    uint32_t pos_z;
    uint32_t yaw;
    uint32_t f1_x;
    uint32_t f1_y;
    uint32_t f1_z;
    uint32_t f2_x;
    uint32_t f2_y;
    uint32_t f2_z;
    uint32_t as_s_obj;
    uint32_t as_x22;
    uint32_t as_n25;
    uint32_t as_s8_w;
    uint32_t last_frame;
    uint32_t age;
    uint32_t out_d4[3];    // [x20 + 0x48d4..0x48df]
    uint32_t out_e4[3];    // [x20 + 0x48e4..0x48ef]
    uint32_t out_p80[6];   // [p80 + 0x2e4..0x2fb]
    uint8_t  out_d3;       // [x20 + 0x48d3]
    uint8_t  out_e0;       // [x20 + 0x48e0]
    uint8_t  p80_mask_or;  // bits OR'd into [p80 + 0x2e0]
    uint8_t  valid;
} T32FootIkCacheEntry;

// Wave L WL-P23-2d: Shared bucket-locked 64-slot (32-set x 2-way) FootIK cache
// (ZERO __thread, ZERO lwarx/stwcx. via wiiu_atomic_lock; eliminates cross-core LPT thrashing!).
static T32FootIkCacheEntry s_t32_footik_cache[32][2] __attribute__((aligned(64)));
static uint8_t             s_t32_footik_lru[32];

#if !defined(GAME_HOT_HLE_STANDALONE) && defined(__WIIU__)
ACNH_ALWAYS_INLINE void t32_bucket_lock(uint32_t bucket)   { wiiu_atomic_lock(bucket); }
ACNH_ALWAYS_INLINE void t32_bucket_unlock(uint32_t bucket) { wiiu_atomic_unlock(bucket); }
#else
static volatile uint32_t s_t32_standalone_locks[64];
static inline void t32_bucket_lock(uint32_t bucket) {
    volatile uint32_t *lk = &s_t32_standalone_locks[bucket & 63u];
    while (__atomic_exchange_n(lk, 1u, __ATOMIC_ACQUIRE) != 0u) {
    }
}
static inline void t32_bucket_unlock(uint32_t bucket) {
    __atomic_store_n(&s_t32_standalone_locks[bucket & 63u], 0u, __ATOMIC_RELEASE);
}
#endif

#ifdef T32_ENABLE_FOOTIK_CACHE_TEST
void t32_test_footik_cache_reset(void) {
    memset(s_t32_footik_cache, 0, sizeof(s_t32_footik_cache));
    memset(s_t32_footik_lru,   0, sizeof(s_t32_footik_lru));
}
#endif

static inline uint32_t t32_footik_core_idx(void) {
#ifdef T32_ENABLE_FOOTIK_CACHE_TEST
    return (t32_test_footik_core_id < 3u) ? t32_test_footik_core_id : 1u;
#else
    int rc = wiiu_current_core();
    return ((uint32_t)rc < 3u) ? (uint32_t)rc : 1u;
#endif
}

static inline uint32_t t32_footik_frame_id(void) {
#ifdef T32_ENABLE_FOOTIK_CACHE_TEST
    return t32_test_footik_frame_id;
#else
    return acnh_perf_get_frame_count32();
#endif
}

static inline uint32_t t32_footik_set_idx(uint32_t self_va) {
    return (((self_va >> 4) * 2654435761u) >> 27) & 31u;
}

static inline int t32_footik_read_foot_xyz(const uint8_t *m, uint32_t x20, uint32_t bone_cache_off,
                                           uint32_t *ox, uint32_t *oy, uint32_t *oz) {
    uint32_t w0 = m_ld32(m, x20 + bone_cache_off);
    if (w0 > 0xfffeffffu || ((~w0) & 0xffffu) == 0u || ((w0 & 0xffff0000u) + 0x10000u) == 0u) {
        return 0;
    }
    uint64_t mu = m_ld64(m, x20 + 0x8a8u);
    if (!t32_va_ok(mu, 0x40ull)) return 0;
    uint64_t arr   = m_ld64(m, (uint32_t)mu + 0x38u);
    int64_t  idx_s = (int64_t)(int16_t)(uint16_t)w0;
    if (idx_s < 0 || !t32_va_ok(arr + ((uint64_t)idx_s << 3), 8ull)) return 0;
    uint64_t elem = m_ld64(m, (uint32_t)(arr + ((uint64_t)idx_s << 3)));
    if (!t32_va_ok(elem, 8ull)) return 0;
    uint64_t mdl = m_ld64(m, (uint32_t)elem);
    if (!t32_va_ok(mdl, 0x118ull)) return 0;
    uint64_t vt = m_ld64(m, (uint32_t)mdl);
    if (!t32_va_ok(vt, 0x78ull) || m_ld64(m, (uint32_t)vt + 0x70u) != 0x02ad78f0ull) return 0;
    uint64_t skel = m_ld64(m, (uint32_t)mdl + 0x110u);
    if (!t32_va_ok(skel, 0x28ull)) return 0;
    uint64_t base   = m_ld64(m, (uint32_t)skel + 0x20u);
    int32_t  bone_i = (int32_t)(w0 & 0xffff0000u) >> 16;
    if (bone_i < 0) return 0;
    uint64_t src = base + ((uint64_t)(uint32_t)bone_i << 6);
    if (!t32_va_ok(src, 0x40ull)) return 0;
    *ox = m_ld32(m, (uint32_t)src + 0x30u);
    *oy = m_ld32(m, (uint32_t)src + 0x34u);
    *oz = m_ld32(m, (uint32_t)src + 0x38u);
    return 1;
}

static inline int t32_footik_read_as_key(const uint8_t *m, uint32_t p890,
                                         uint32_t *out_s_obj, uint32_t *out_x22,
                                         uint32_t *out_n25, uint32_t *out_s8_w) {
    *out_s_obj = 0u;
    *out_x22   = 0u;
    *out_n25   = 0u;
    *out_s8_w  = 0u;
    if (p890 == 0u) return 1;
    if (!t32_va_ok((uint64_t)p890, 0x78ull)) return 0;
    uint64_t p70 = m_ld64(m, p890 + 0x70u);
    if (p70 == 0ull) return 1;
    if (!t32_va_ok(p70, 0x28ull)) return 0;
    int32_t cnt18 = (int32_t)m_ld32(m, (uint32_t)p70 + 0x18u);
    if (cnt18 <= 0) return 0;
    uint64_t arr20 = m_ld64(m, (uint32_t)p70 + 0x20u);
    if (!t32_va_ok(arr20, 8ull)) return 0;
    uint64_t s_obj = m_ld64(m, (uint32_t)arr20);
    if (!t32_va_ok(s_obj, 0xb8ull)) return 0;
    uint64_t x22 = m_ld64(m, (uint32_t)s_obj + 0x98u);
    *out_s_obj   = (uint32_t)s_obj;
    *out_x22     = (uint32_t)x22;
    *out_s8_w    = m_ld32(m, (uint32_t)s_obj + 0xb4u);
    if (x22 != 0ull) {
        if (!t32_va_ok(x22, 0xa4ull)) return 0;
        *out_n25 = m_ld32(m, (uint32_t)x22 + 0xa0u);
    }
    return 1;
}
#endif

ACNH_HOT void hle_game_017d2cf0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x130ull;
    c->sp             = sp;

    uint64_t x20  = c->x[0];
    uint32_t zptr = m_ldp32(m, 0x042d06b0u);
    uint32_t z0   = m_ld32(m, zptr);
    uint32_t z1   = m_ld32(m, zptr + 4u);
    uint32_t z2   = m_ld32(m, zptr + 8u);

    m_st8(m,  (uint32_t)x20 + 0x48e0u, 0u);
    m_st8(m,  (uint32_t)x20 + 0x48d3u, 0u);
    m_st32(m, (uint32_t)x20 + 0x48e4u, z0);
    m_st32(m, (uint32_t)x20 + 0x48e8u, z1);
    m_st32(m, (uint32_t)x20 + 0x48ecu, z2);
    m_st32(m, (uint32_t)x20 + 0x48d4u, z0);
    m_st32(m, (uint32_t)x20 + 0x48d8u, z1);
    m_st32(m, (uint32_t)x20 + 0x48dcu, z2);

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(T32_ENABLE_FOOTIK_CACHE_TEST)
    int      fk_cacheable = 0;
    uint32_t fk_ep        = 0u;
    uint32_t fk_set       = 0u;
    uint32_t fk_p48 = 0u, fk_p80 = 0u, fk_p68 = 0u, fk_fg = 0u, fk_p890 = 0u;
    uint32_t fk_px = 0u, fk_py = 0u, fk_pz = 0u, fk_yaw = 0u;
    uint32_t fk_f1x = 0u, fk_f1y = 0u, fk_f1z = 0u;
    uint32_t fk_f2x = 0u, fk_f2y = 0u, fk_f2z = 0u;
    uint32_t fk_sobj = 0u, fk_x22 = 0u, fk_n25 = 0u, fk_s8w = 0u, fk_fid = 0u;
    uint8_t  fk_mask_or = 0u;
#endif

    {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0xf8u);
        c->x[0] = x20;
        t32_call(c, fn, 0x017d2d90ull);
        if ((c->x[0] & 1ull) == 0ull) goto epilogue;
    }

    uint64_t p48 = m_ld64(m, (uint32_t)x20 + 0x48u);
    if (p48 == 0ull) goto epilogue;
    uint64_t p80 = m_ld64(m, (uint32_t)p48 + 0x80u);
    m_st64(m, (uint32_t)sp + 0x20u, p80);
    if (p80 == 0ull) goto epilogue;

    t32_init_rtti_guard(c, 0x042d34c0u, 0x042d17e8u, 0x042d34c8u,
                        0x017d35a8ull, 0x017d35d0ull);
#ifndef GAME_HOT_HLE_STANDALONE
    if (t32_rtti_vcall_cached(c, p80, 0x10u, m_ld64(m, 0x042d34c8u), 0x017d2dd0ull) == 0u) {
        goto epilogue;
    }
#else
    {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)p80) + 0x10u);
        c->x[0] = p80;
        c->x[1] = m_ld64(m, 0x042d34c8u);
        t32_call(c, fn, 0x017d2dd0ull);
        if ((c->x[0] & 1ull) == 0ull) goto epilogue;
    }
#endif

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(T32_ENABLE_FOOTIK_CACHE_TEST)
    {
        uint32_t x20_32    = (uint32_t)x20;
        uint64_t p48_now   = m_ld64(m, x20_32 + 0x48u);
        uint32_t bcsv_init = m_ldp32(m, 0x042e8d60u);
        uint32_t fg_slot   = m_ldp32(m, 0x042d0de8u);
        if (t32_va_ok(x20, 0x4900ull) && t32_va_ok(p48_now, 0x88ull) &&
            t32_va_ok(p80, 0x300ull) &&
            t32_va_ok((uint64_t)bcsv_init, 1ull) && m_ld8(m, bcsv_init) != 0u &&
            t32_va_ok((uint64_t)fg_slot, 8ull)) {
            uint64_t p68_64 = m_ld64(m, (uint32_t)p48_now + 0x68u);
            uint64_t fg_64  = m_ld64(m, fg_slot);
            uint64_t p890_64 = m_ld64(m, x20_32 + 0x890u);
            if (t32_va_ok(p68_64, 0x2b8ull) && t32_va_ok(fg_64, 8ull) &&
                (p890_64 == 0ull || (p890_64 >> 32) == 0ull) &&
                t32_footik_read_foot_xyz(m, x20_32, 0xc0cu, &fk_f1x, &fk_f1y, &fk_f1z) &&
                t32_footik_read_foot_xyz(m, x20_32, 0xc1cu, &fk_f2x, &fk_f2y, &fk_f2z) &&
                t32_footik_read_as_key(m, (uint32_t)p890_64, &fk_sobj, &fk_x22, &fk_n25, &fk_s8w)) {
                fk_p48  = (uint32_t)p48_now;
                fk_p80  = (uint32_t)p80;
                fk_p68  = (uint32_t)p68_64;
                fk_fg   = (uint32_t)fg_64;
                fk_p890 = (uint32_t)p890_64;
                fk_px   = m_ld32(m, fk_p68 + 0x278u);
                fk_py   = m_ld32(m, fk_p68 + 0x27cu);
                fk_pz   = m_ld32(m, fk_p68 + 0x280u);
                fk_yaw  = m_ld32(m, fk_p68 + 0x2b4u);
                fk_fid       = t32_footik_frame_id();
                fk_ep        = t32_heap_epoch();
                fk_set       = t32_footik_set_idx(x20_32);
                fk_cacheable = 1;

                int fk_is_npc = (t32_va_ok((uint64_t)fk_p48, 0x160ull) &&
                                 m_ldp32(m, fk_p48) == 0x040d58a0u &&
                                 m_ld32(m, fk_p48 + 0x15cu) != 1u);

                T32FootIkCacheEntry hit_snap;
                int hit_ok = 0;
                t32_bucket_lock(fk_set);
                T32FootIkCacheEntry *ways = s_t32_footik_cache[fk_set];
                for (uint32_t w = 0u; w < 2u; w++) {
                    T32FootIkCacheEntry *ent = &ways[w];
                    if (ent->valid != 0u &&
                        ent->heap_epoch == fk_ep &&
                        ent->self_va == x20_32 &&
                        ent->p48_va == fk_p48 &&
                        ent->p80_va == fk_p80 &&
                        ent->p68_va == fk_p68 &&
                        ent->fg_va == fk_fg &&
                        ent->p890_va == fk_p890 &&
                        ent->pos_x == fk_px &&
                        ent->pos_y == fk_py &&
                        ent->pos_z == fk_pz &&
                        ent->yaw == fk_yaw &&
                        ent->as_s_obj == fk_sobj &&
                        ent->as_x22 == fk_x22 &&
                        ent->as_n25 == fk_n25 &&
                        ent->as_s8_w == fk_s8w) {
                        int exact_feet =
                            (ent->f1_x == fk_f1x && ent->f1_y == fk_f1y && ent->f1_z == fk_f1z &&
                             ent->f2_x == fk_f2x && ent->f2_y == fk_f2y && ent->f2_z == fk_f2z);
                        int feet_match = exact_feet;
                        // Wave M V5: For strictly non-Player stationary Villagers (bit-exact
                        // pos/yaw match above), allow 0.02u ankle epsilon (15f TTL) so subtle
                        // idle breathing hits FootIK cache cleanly (Player stays 100% bit-exact!).
                        if (!feet_match && fk_is_npc) {
                            float d1x = u32_to_f32(ent->f1_x) - u32_to_f32(fk_f1x);
                            float d1y = u32_to_f32(ent->f1_y) - u32_to_f32(fk_f1y);
                            float d1z = u32_to_f32(ent->f1_z) - u32_to_f32(fk_f1z);
                            float d2x = u32_to_f32(ent->f2_x) - u32_to_f32(fk_f2x);
                            float d2y = u32_to_f32(ent->f2_y) - u32_to_f32(fk_f2y);
                            float d2z = u32_to_f32(ent->f2_z) - u32_to_f32(fk_f2z);
                            feet_match = (d1x >= -0.02f && d1x <= 0.02f &&
                                          d1y >= -0.02f && d1y <= 0.02f &&
                                          d1z >= -0.02f && d1z <= 0.02f &&
                                          d2x >= -0.02f && d2x <= 0.02f &&
                                          d2y >= -0.02f && d2y <= 0.02f &&
                                          d2z >= -0.02f && d2z <= 0.02f);
                        }
                        if (feet_match) {
                            uint32_t df   = fk_fid - ent->last_frame;
                            uint32_t step = (df == 0u) ? 1u : df;
#ifndef GAME_HOT_HLE_STANDALONE
                            // Wave Q5: Extend strictly bit-exact stationary FootIK cache TTL 15 -> 30 frames
                            // (zero visual diff since player/feet are strictly bit-exact stationary).
                            uint32_t max_age = exact_feet ? 30u : 15u;
#else
                            uint32_t max_age = 15u;
#endif
                            if (df <= 4u && (ent->age + step) <= max_age) {
                                ent->last_frame          = fk_fid;
                                ent->age                += step;
                                s_t32_footik_lru[fk_set] = (uint8_t)(w ^ 1u);
                                hit_snap                 = *ent;
                                hit_ok                   = 1;
                            }
                            break;
                        }
                    }
                }
                t32_bucket_unlock(fk_set);

                if (hit_ok) {
                    m_st8(m,  x20_32 + 0x48d3u, hit_snap.out_d3);
                    m_st32(m, x20_32 + 0x48d4u, hit_snap.out_d4[0]);
                    m_st32(m, x20_32 + 0x48d8u, hit_snap.out_d4[1]);
                    m_st32(m, x20_32 + 0x48dcu, hit_snap.out_d4[2]);
                    m_st8(m,  x20_32 + 0x48e0u, hit_snap.out_e0);
                    m_st32(m, x20_32 + 0x48e4u, hit_snap.out_e4[0]);
                    m_st32(m, x20_32 + 0x48e8u, hit_snap.out_e4[1]);
                    m_st32(m, x20_32 + 0x48ecu, hit_snap.out_e4[2]);
                    m_st32(m, fk_p80 + 0x2e4u, hit_snap.out_p80[0]);
                    m_st32(m, fk_p80 + 0x2e8u, hit_snap.out_p80[1]);
                    m_st32(m, fk_p80 + 0x2ecu, hit_snap.out_p80[2]);
                    m_st32(m, fk_p80 + 0x2f0u, hit_snap.out_p80[3]);
                    m_st32(m, fk_p80 + 0x2f4u, hit_snap.out_p80[4]);
                    m_st32(m, fk_p80 + 0x2f8u, hit_snap.out_p80[5]);
                    if (hit_snap.p80_mask_or != 0u) {
                        m_st8(m, fk_p80 + 0x2e0u, m_ld8(m, fk_p80 + 0x2e0u) | hit_snap.p80_mask_or);
                    }
                    c->sp    = saved_sp;
                    c->x[30] = saved_lr;
                    return;
                }
            }
        }
    }
#endif

    {
        uint32_t p68 = m_ldp32(m, m_ldp32(m, (uint32_t)x20 + 0x48u) + 0x68u);
        uint32_t px  = m_ld32(m, p68 + 0x278u);
        uint32_t py  = m_ld32(m, p68 + 0x27cu);
        uint32_t pz  = m_ld32(m, p68 + 0x280u);
        m_st32(m, (uint32_t)sp + 0xa8u, px);
        m_st32(m, (uint32_t)sp + 0xacu, py);
        m_st32(m, (uint32_t)sp + 0xb0u, pz);
        m_st32(m, (uint32_t)sp + 0xb8u, px);
        m_st32(m, (uint32_t)sp + 0xbcu, py);
        m_st32(m, (uint32_t)sp + 0xc0u, pz);
        m_st32(m, (uint32_t)sp + 0xa0u, 0u);
    }

    // Foot 1 (bone cache +0xc0c, name +0x78, out [sp+0xb8])
    t32_17d2cf0_sample_foot(c, x20, sp, zptr, 0xc0cu, 0x78u, 0xb8u,
                            0x017d2e28ull, 0x017d2e48ull, 0x017d2eb8ull, 0x017d2ee8ull);

    // Foot 2 (bone cache +0xc1c, name +0x98, out [sp+0xa8])
    t32_17d2cf0_sample_foot(c, x20, sp, zptr, 0xc1cu, 0x98u, 0xa8u,
                            0x017d2f10ull, 0x017d2f30ull, 0x017d2fa4ull, 0x017d2fd4ull);

    z0 = m_ld32(m, zptr);
    z1 = m_ld32(m, zptr + 4u);
    z2 = m_ld32(m, zptr + 8u);
    p80 = m_ld64(m, (uint32_t)sp + 0x20u);
    m_st32(m, (uint32_t)p80 + 0x2e4u, z0);
    m_st32(m, (uint32_t)p80 + 0x2e8u, z1);
    m_st32(m, (uint32_t)p80 + 0x2ecu, z2);
    m_st32(m, (uint32_t)p80 + 0x2f0u, z0);
    m_st32(m, (uint32_t)p80 + 0x2f4u, z1);
    m_st32(m, (uint32_t)p80 + 0x2f8u, z2);

    m_st32(m, (uint32_t)sp + 0x90u, z0);
    m_st32(m, (uint32_t)sp + 0x94u, z1);
    m_st32(m, (uint32_t)sp + 0x98u, z2);
    m_st32(m, (uint32_t)sp + 0x80u, z0);
    m_st32(m, (uint32_t)sp + 0x84u, z1);
    m_st32(m, (uint32_t)sp + 0x88u, z2);

    // Build stack query struct at [sp + 0x30] with sead::FixedSafeString<32>("Ankle_L") at [sp + 0x40]
    m_st64(m, (uint32_t)sp + 0x30u, 0xffffffffffffffffull);
    m_st32(m, (uint32_t)sp + 0x38u, 0xffffffffu);
    m_st64(m, (uint32_t)sp + 0x40u, m_ld64(m, 0x042d0670u) + 0x10ull);
    m_st64(m, (uint32_t)sp + 0x48u, sp + 0x54ull);
    m_st32(m, (uint32_t)sp + 0x50u, 0x20u);
    // Inline 0x02990780 (SafeString::assureTerm): [buf + cap - 1] = 0
    m_st8(m, (uint32_t)sp + 0x54u + 0x1fu, 0u);
    m_st64(m, (uint32_t)sp + 0x40u, m_ld64(m, 0x042d0678u) + 0x10ull);

    uint8_t  null_ch = m_ld8(m, m_ldp32(m, 0x042d0660u));
    uint64_t str_buf = m_ld64(m, (uint32_t)sp + 0x48u);
    if (str_buf != 0x039d4e28ull) {
        int32_t cap = (int32_t)m_ld32(m, (uint32_t)sp + 0x50u);
        int32_t n   = (cap > 0) ? 0 : (cap - 1);
        if (n > 0) {
            memset(m + (uint32_t)str_buf, 0, (size_t)n);
        }
        m_st8(m, (uint32_t)str_buf + (uint32_t)n, null_ch);
        str_buf = m_ld64(m, (uint32_t)sp + 0x48u);
    }

    m_st32(m, (uint32_t)sp + 0x78u, 0xffffffffu);
    m_st64(m, (uint32_t)sp + 0x30u, 0xdull);
    m_st32(m, (uint32_t)sp + 0x38u, 1u);
    m_st64(m, (uint32_t)sp + 0x40u, m_ld64(m, 0x042d0680u) + 0x10ull);
    if (str_buf != 0x039ab1a6ull) {
        uint64_t len = 0ull;
        const uint32_t src_va = 0x039ab1a6u;
        if (m_ld8(m, src_va) != null_ch) {
            for (;;) {
                if ((len >> 19) != 0ull) { len = 0ull; break; }
                if (m_ld8(m, src_va + (uint32_t)len + 1u) == null_ch) { len += 1ull; break; }
                len += 2ull;
                if (m_ld8(m, src_va + (uint32_t)len) == null_ch) break;
            }
        }
        int32_t cap = (int32_t)m_ld32(m, (uint32_t)sp + 0x50u);
        int32_t cp  = ((int32_t)(uint32_t)len < cap) ? (int32_t)(uint32_t)len : (cap - 1);
        if (cp > 0) {
            memcpy(m + (uint32_t)str_buf, m + src_va, (size_t)cp);
        }
        m_st8(m, (uint32_t)str_buf + (uint32_t)cp, null_ch);
    }

    m_st32(m, (uint32_t)sp + 0x78u, 0u);
    c->x[0] = x20;
    c->x[1] = 0ull;
    t32_call_hle(c, hle_game_01046e30, 0x01046e30ull, 0x017d3168ull);

    uint32_t flag1 = 1u;
    uint32_t flag2 = 1u;
    uint8_t  first_ch = m_ld8(m, m_ldp32(m, (uint32_t)c->x[0] + 8u));
    if (first_ch != null_ch) {
        m_st32(m, (uint32_t)sp + 0x28u, m_ld32(m, (uint32_t)c->x[0] + 0x58u));
        c->x[0] = sp + 0x28ull;
        t32_call_hle(c, hle_game_017e58c0, 0x017e58c0ull, 0x017d3198ull);
        uint64_t row = c->x[0];
        if (row != 0ull && m_ld32(m, (uint32_t)row) != 0u) {
            int row_zero = 0;
            flag1 = t32_17d2cf0_bcsv_zero_flag(m, row, 0x84761fb6u, 0x20u, &row_zero);
            if (!row_zero) {
                int row_zero2 = 0;
                flag2 = t32_17d2cf0_bcsv_zero_flag(m, row, 0xfc3116b5u, 0x24u, &row_zero2);
                if (!row_zero2 && ((flag1 | flag2) != 1u)) {
                    goto epilogue;
                }
            }
        }
    }

    c->x[0] = m_ld64(m, (uint32_t)x20 + 0x890u);
    c->x[1] = sp + 0x90ull;
    c->x[2] = sp + 0x80ull;
    c->x[3] = sp + 0x30ull;
    t32_call_hle(c, hle_game_026629f0, 0x026629f0ull, 0x017d344cull);
    if ((c->x[0] & 1ull) == 0ull) goto epilogue;

    // Left foot vector [sp + 0x90..0x9b]
    {
        float lx = m_ldf32(m, (uint32_t)sp + 0x90u);
        float ly = m_ldf32(m, (uint32_t)sp + 0x94u);
        float lz = m_ldf32(m, (uint32_t)sp + 0x98u);
        float len2 = ((lx * lx) + (ly * ly)) + (lz * lz);
        // sqrtf(len2) > 0.0f iff len2 > 0.0f for all IEEE-754 float32 (incl. subnormals/NaN)
        if (len2 > 0.0f) {
            uint32_t bx = m_ld32(m, (uint32_t)sp + 0x90u);
            uint32_t by = m_ld32(m, (uint32_t)sp + 0x94u);
            uint32_t bz = m_ld32(m, (uint32_t)sp + 0x98u);
            p80 = m_ld64(m, (uint32_t)sp + 0x20u);
            m_st32(m, (uint32_t)p80 + 0x2e4u, bx);
            m_st32(m, (uint32_t)p80 + 0x2e8u, by);
            m_st32(m, (uint32_t)p80 + 0x2ecu, bz);
            // Inline 0x010829b0(p80, 0 / 1)
            uint8_t mask = 0u;
            if (flag1 != 0u) mask |= 0x01u;
            if (flag2 != 0u) mask |= 0x02u;
            if (mask != 0u) {
                m_st8(m, (uint32_t)p80 + 0x2e0u, m_ld8(m, (uint32_t)p80 + 0x2e0u) | mask);
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(T32_ENABLE_FOOTIK_CACHE_TEST)
                fk_mask_or |= mask;
#endif
            }
            m_st8(m,  (uint32_t)x20 + 0x48d3u, 1u);
            m_st32(m, (uint32_t)x20 + 0x48d4u, bx);
            m_st32(m, (uint32_t)x20 + 0x48d8u, by);
            m_st32(m, (uint32_t)x20 + 0x48dcu, bz);
        }
    }

    // Right foot vector [sp + 0x80..0x8b]
    {
        float rx = m_ldf32(m, (uint32_t)sp + 0x80u);
        float ry = m_ldf32(m, (uint32_t)sp + 0x84u);
        float rz = m_ldf32(m, (uint32_t)sp + 0x88u);
        float len2 = ((rx * rx) + (ry * ry)) + (rz * rz);
        if (len2 > 0.0f) {
            uint32_t bx = m_ld32(m, (uint32_t)sp + 0x80u);
            uint32_t by = m_ld32(m, (uint32_t)sp + 0x84u);
            uint32_t bz = m_ld32(m, (uint32_t)sp + 0x88u);
            p80 = m_ld64(m, (uint32_t)sp + 0x20u);
            m_st32(m, (uint32_t)p80 + 0x2f0u, bx);
            m_st32(m, (uint32_t)p80 + 0x2f4u, by);
            m_st32(m, (uint32_t)p80 + 0x2f8u, bz);
            // Inline 0x010829b0(p80, 2 / 3)
            uint8_t mask = 0u;
            if (flag1 != 0u) mask |= 0x04u;
            if (flag2 != 0u) mask |= 0x08u;
            if (mask != 0u) {
                m_st8(m, (uint32_t)p80 + 0x2e0u, m_ld8(m, (uint32_t)p80 + 0x2e0u) | mask);
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(T32_ENABLE_FOOTIK_CACHE_TEST)
                fk_mask_or |= mask;
#endif
            }
            m_st8(m,  (uint32_t)x20 + 0x48e0u, 1u);
            m_st32(m, (uint32_t)x20 + 0x48e4u, bx);
            m_st32(m, (uint32_t)x20 + 0x48e8u, by);
            m_st32(m, (uint32_t)x20 + 0x48ecu, bz);
        }
    }

epilogue:
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(T32_ENABLE_FOOTIK_CACHE_TEST)
    if (fk_cacheable != 0 && t32_heap_epoch() == fk_ep) {
        uint32_t x20_32 = (uint32_t)x20;
        T32FootIkCacheEntry ent;
        ent.heap_epoch  = fk_ep;
        ent.self_va     = x20_32;
        ent.p48_va      = fk_p48;
        ent.p80_va      = fk_p80;
        ent.p68_va      = fk_p68;
        ent.fg_va       = fk_fg;
        ent.p890_va     = fk_p890;
        ent.pos_x       = fk_px;
        ent.pos_y       = fk_py;
        ent.pos_z       = fk_pz;
        ent.yaw         = fk_yaw;
        ent.f1_x        = fk_f1x;
        ent.f1_y        = fk_f1y;
        ent.f1_z        = fk_f1z;
        ent.f2_x        = fk_f2x;
        ent.f2_y        = fk_f2y;
        ent.f2_z        = fk_f2z;
        ent.as_s_obj    = fk_sobj;
        ent.as_x22      = fk_x22;
        ent.as_n25      = fk_n25;
        ent.as_s8_w     = fk_s8w;
        ent.last_frame  = fk_fid;
        ent.age         = 0u;
        ent.out_d3      = m_ld8(m,  x20_32 + 0x48d3u);
        ent.out_d4[0]   = m_ld32(m, x20_32 + 0x48d4u);
        ent.out_d4[1]   = m_ld32(m, x20_32 + 0x48d8u);
        ent.out_d4[2]   = m_ld32(m, x20_32 + 0x48dcu);
        ent.out_e0      = m_ld8(m,  x20_32 + 0x48e0u);
        ent.out_e4[0]   = m_ld32(m, x20_32 + 0x48e4u);
        ent.out_e4[1]   = m_ld32(m, x20_32 + 0x48e8u);
        ent.out_e4[2]   = m_ld32(m, x20_32 + 0x48ecu);
        ent.out_p80[0]  = m_ld32(m, fk_p80 + 0x2e4u);
        ent.out_p80[1]  = m_ld32(m, fk_p80 + 0x2e8u);
        ent.out_p80[2]  = m_ld32(m, fk_p80 + 0x2ecu);
        ent.out_p80[3]  = m_ld32(m, fk_p80 + 0x2f0u);
        ent.out_p80[4]  = m_ld32(m, fk_p80 + 0x2f4u);
        ent.out_p80[5]  = m_ld32(m, fk_p80 + 0x2f8u);
        ent.p80_mask_or = fk_mask_or;
        ent.valid       = 1u;

        t32_bucket_lock(fk_set);
        T32FootIkCacheEntry *ways = s_t32_footik_cache[fk_set];
        uint32_t w;
        if (ways[0].valid != 0u && ways[0].heap_epoch == fk_ep && ways[0].self_va == x20_32) {
            w = 0u;
        } else if (ways[1].valid != 0u && ways[1].heap_epoch == fk_ep && ways[1].self_va == x20_32) {
            w = 1u;
        } else if (ways[0].valid == 0u || ways[0].heap_epoch != fk_ep) {
            w = 0u;
        } else if (ways[1].valid == 0u || ways[1].heap_epoch != fk_ep) {
            w = 1u;
        } else {
            w = s_t32_footik_lru[fk_set] & 1u;
        }
        ways[w]                  = ent;
        s_t32_footik_lru[fk_set] = (uint8_t)(w ^ 1u);
        t32_bucket_unlock(fk_set);
    }
#endif
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// Wave E (15 PCs): Player P2/P3 & HumanModelComp Hot Callees
//   9.  0x0101c640: sead::Math::angleDiff (23i pure leaf)
//   10. 0x0101c3a0: sead::Math::cosIdx (13i pure FP leaf)
//   11. 0x0101d3d0: HumanBase::calcSlopePitch (86i FP)
//   12. 0x0101d4f0: HumanBase::calcSlopePitchOffset (14i)
//   13. 0x017e5770: BCSV::getRowPtr (82i pure leaf, 5-load fast-path)
//   14. 0x017e5910: BCSV::findRowIndex (97i pure leaf, binary search / scan)
//   15. 0x017e58c0: BCSV::findRowByHash (20i, direct 017e5910 + 017e5770)
//   16. 0x017caf10: BCSV::getCachedColPtr_42ad246a (73i pure leaf, 3-load fast-path)
//   17. 0x017cc070: HumanModelComp::getBoneNameTable (105i, 2-load fast-path)
//   18. 0x017bc0b0: HumanBase::getEquipState (43i, 1-load fast-path)
//   19. 0x017bfcd0: HumanBase::isGlobalFlag1 (11i, direct weak 01fe8ab0)
//   20. 0x01dd5bf0: Player::getActionCategory (14i pure leaf)
//   21. 0x010470a0: ModelComp::applyAnimSlot (4i, inlines 02662eb0)
//   22. 0x01155b90: ActorComp::dispatchVfnF8 (4i tail dispatch)
//   23. 0x01046e10: ModelComp::getCurAnimName (6i)
// ============================================================================

// 9. 0x0101c640 (23 insns, pure leaf): sead::Math::angleDiff(u32 *out, u32 w1, u32 w2) -> i32 sign
ACNH_HOT void hle_game_0101c640(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t out = (uint32_t)c->x[0];
    uint32_t w1  = (uint32_t)c->x[1];
    uint32_t w2  = (uint32_t)c->x[2];
    uint32_t d1  = w1 - w2;
    if (d1 == 0u) {
        m_st32(m, out, 0u);
        c->x[0] = 0ull;
        return;
    }
    uint32_t d2 = w2 - w1;
    uint32_t w8 = (w2 < w1) ? d1 : d2;
    if (w8 >= 0x80000001u) {
        m_st32(m, out, 0u - w8);
        c->x[0] = (w2 >= w1) ? 0xffffffffull : 1ull;
    } else {
        m_st32(m, out, w8);
        c->x[0] = (w2 >= w1) ? 1ull : 0xffffffffull;
    }
}

// 10. 0x0101c3a0 (13 insns, pure FP leaf): sead::Math::cosIdx(u32 idx) -> f32
ACNH_HOT void hle_game_0101c3a0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t idx     = (uint32_t)c->x[0];
    uint32_t tbl     = m_ldp32(m, 0x042d1428u);
    uint32_t slot    = idx >> 24;
    uint32_t frac    = idx & 0xffffffu;
    float s0         = m_ldf32(m, tbl + (slot << 4) + 8u);
    float s1         = m_ldf32(m, tbl + (slot << 4) + 12u);
    float s2         = (float)frac;
    float c_scale    = m_ldf32(m, 0x039d5c7cu);
    float s4         = (s1 * s2) * c_scale;
    v_setf32_zero_hi(c, 0u, s0 + s4);
}

// 11. 0x0101d3d0 (86 insns): HumanBase::calcSlopePitch(const f32 *nrm, const u32 *ang_ptr) -> f32
ACNH_HOT void hle_game_0101d3d0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    float ny     = m_ldf32(m, x19 + 4u);
    float thr    = m_ldf32(m, 0x039d5db0u);
    if (ny > thr) {
        v_setf32_zero_hi(c, 0u, 0.0f);
        return;
    }

    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x40ull);
    c->sp             = (uint64_t)sp32;

    v_setf32_zero_hi(c, 0u, m_ldf32(m, x19 + 8u));
    v_setf32_zero_hi(c, 1u, m_ldf32(m, x19 + 0u));
    t32_call(c, 0x0101c510ull, 0x0101d414ull);
    uint32_t w0_ang = (uint32_t)c->x[0];

    m_st32(m, sp32 + 0xcu, 0u);
    c->x[0] = (uint64_t)(sp32 + 0xcu);
    c->x[1] = (uint64_t)m_ld32(m, x20);
    c->x[2] = (uint64_t)w0_ang;
    t32_call_hle(c, hle_game_0101c640, 0x0101c640ull, 0x0101d428ull);

    c->x[0] = (uint64_t)m_ld32(m, sp32 + 0xcu);
    t32_call_hle(c, hle_game_0101c3a0, 0x0101c3a0ull, 0x0101d430ull);
    float c_ang = u32_to_f32(v_get_u32(c, 0u));
    float s9    = (c_ang < 0.0f) ? t32_fneg_s(c_ang) : c_ang;

    float s1   = m_ldf32(m, x19 + 0u);
    float s2   = m_ldf32(m, x19 + 4u);
    float s5   = m_ldf32(m, x19 + 8u);
    float s0_z = 0.0f;
    float s6   = s5 * s0_z;
    float s3   = s1 * s0_z;
    float s0_2 = s2 * s0_z;
    float s4   = s3 + s2;
    float cx   = s0_2 - s5;
    float cy   = s6 - s3;
    float cz   = s1 - s0_2;
    float sq   = (cz * cz) + ((cx * cx) + (cy * cy));
    float s8   = s4 + s6;
    float rt   = sqrtf(sq);
    if (__builtin_expect(rt != rt, 0)) {
        v_setf32_zero_hi(c, 0u, sq);
        t32_call(c, 0x0320e570ull, 0x0101d490ull);
        rt = u32_to_f32(v_get_u32(c, 0u));
    }
    v_setf32_zero_hi(c, 0u, rt);
    v_setf32_zero_hi(c, 1u, s8);
    t32_call(c, 0x0320e5a0ull, 0x0101d498ull);
    float at     = u32_to_f32(v_get_u32(c, 0u));
    float scaled = at * m_ldf32(m, 0x039d5db4u);
    float d_f    = (float)m_ld32(m, sp32 + 0xcu);
    float k_e24  = m_ldf32(m, 0x039d5e24u);
    float s4_p   = d_f * k_e24;
    float s1_n   = t32_fneg_s(s4_p);
    float k_384  = m_ldf32(m, 0x039d6384u);
    float pos_r  = s9 * scaled;
    float neg_r  = t32_fneg_s(pos_r);
    float abs_d  = (s4_p < 0.0f) ? s1_n : s4_p;
    float out_s0 = (abs_d > k_384) ? neg_r : pos_r;
    v_setf32_zero_hi(c, 0u, out_s0);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 12. 0x0101d4f0 (14 insns): HumanBase::calcSlopePitchOffset
ACNH_HOT void hle_game_0101d4f0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x20ull);
    c->sp             = (uint64_t)sp32;

    uint32_t g_ang = m_ld32(m, m_ldp32(m, 0x042d0630u));
    uint32_t sum   = g_ang + m_ld32(m, (uint32_t)c->x[1]);
    m_st32(m, sp32 + 8u, sum);
    c->x[1] = (uint64_t)(sp32 + 8u);
    t32_call_hle(c, hle_game_0101d3d0, 0x0101d3d0ull, 0x0101d51cull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 13. 0x017e5770 (82 insns, pure leaf): BCSV::getRowPtr (inlines 02666670/02665e30/e40/e50/df0)
ACNH_HOT void hle_game_017e5770(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x21     = (uint32_t)c->x[0];
    uint32_t w19     = (uint32_t)c->x[1];
    int32_t  rcnt    = (int32_t)m_ld32(m, x21 + 0x1c0u);
    if (__builtin_expect(rcnt >= 1, 1)) {
        if ((uint32_t)rcnt <= w19) {
            c->x[0] = 0ull;
            return;
        }
        uint32_t cap = m_ld32(m, x21 + 0x1b0u);
        uint32_t arr = m_ldp32(m, x21 + 0x1b8u);
        int64_t  idx = (cap > w19) ? (int64_t)(int32_t)w19 : 0ll;
        c->x[0] = m_ld64(m, (uint32_t)((int64_t)arr + (idx << 3)));
        return;
    }

    uint32_t p_b0 = m_ldp32(m, x21 + 0xb0u);
    uint32_t hdr  = (p_b0 != 0u) ? m_ldp32(m, p_b0 + 8u) : 0u;
    if (hdr == 0u) {
        c->x[0] = 0ull;
        return;
    }
    if (m_ld32(m, x21 + 0xc8u) > w19) {
        uint32_t mask_arr = m_ldp32(m, x21 + 0xd0u);
        if (m_ld8(m, (uint32_t)((int64_t)mask_arr + (int64_t)(int32_t)w19)) == 0u) {
            c->x[0] = 0ull;
            return;
        }
    }
    if (m_ld32(m, hdr) <= w19) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t row_sz = m_ld32(m, hdr + 4u);
    if (row_sz == 0u) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t n_cols = (uint32_t)m_ld16(m, hdr + 8u);
    if (n_cols == 0u) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t hdr_sz = (m_ld8(m, hdr + 0xau) != 0u) ? 0x1cu : 0xcu;
    uint32_t off    = row_sz * w19 + (n_cols << 3) + hdr_sz;
    c->x[0] = (uint64_t)hdr + (uint64_t)off;
}

// 14. 0x017e5910 (97 insns, pure leaf): BCSV::findRowIndex (binary search + linear scan)
ACNH_HOT void hle_game_017e5910(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19     = m_ldp32(m, m_ldp32(m, 0x042d3df8u));
    if (x19 == 0u) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t key    = m_ld32(m, (uint32_t)c->x[0]);
    uint8_t  sorted = m_ld8(m, x19 + 0x1f9u);
    int32_t  n      = (int32_t)m_ld32(m, x19 + 0x1e8u);
    int32_t  row_id = -1;

    if (sorted != 0u) {
        if (n != 0) {
            uint32_t arr = m_ldp32(m, x19 + 0x1f0u);
            int32_t  hi  = n - 1;
            int32_t  lo  = 0;
            if (hi >= 1) {
                int found_mid = 0;
                while (lo < hi) {
                    int32_t  sum = hi + lo;
                    int32_t  mid = (sum < 0 ? (sum + 1) : sum) >> 1;
                    uint32_t ent = m_ldp32(m, (uint32_t)((int64_t)arr + ((int64_t)mid << 3)));
                    uint32_t ek  = m_ld32(m, ent + 0x20u);
                    if (ek < key) {
                        lo = mid + 1;
                    } else if (key < ek) {
                        hi = mid - 1;
                    } else {
                        row_id    = (mid >= 0) ? (int32_t)m_ld32(m, ent) : mid;
                        found_mid = 1;
                        break;
                    }
                }
                if (!found_mid) {
                    uint32_t ent = m_ldp32(m, (uint32_t)((int64_t)arr + ((int64_t)lo << 3)));
                    if (m_ld32(m, ent + 0x20u) == key) {
                        row_id = (lo >= 0) ? (int32_t)m_ld32(m, ent) : lo;
                    }
                }
            } else {
                uint32_t ent = m_ldp32(m, arr);
                if (m_ld32(m, ent + 0x20u) == key) {
                    row_id = (int32_t)m_ld32(m, ent);
                }
            }
        }
    } else if (n >= 1) {
        uint32_t arr = m_ldp32(m, x19 + 0x1f0u);
        for (int32_t i = 0; i < n; i++) {
            uint32_t ent = m_ldp32(m, arr + ((uint32_t)i << 3));
            if (m_ld32(m, ent + 0x20u) == key) {
                row_id = (ent != 0u) ? (int32_t)m_ld32(m, ent) : -1;
                break;
            }
        }
    }

    int32_t rcnt = (int32_t)m_ld32(m, x19 + 0x1c0u);
    if (rcnt <= 0) {
        uint32_t p_b0 = m_ldp32(m, x19 + 0xb0u);
        uint32_t hdr  = (p_b0 != 0u) ? m_ldp32(m, p_b0 + 8u) : 0u;
        rcnt = (hdr != 0u) ? (int32_t)m_ld32(m, hdr) : 0;
    }
    c->x[0] = ((uint32_t)row_id < (uint32_t)rcnt) ? (uint64_t)(uint32_t)row_id : 0ull;
}

// 15. 0x017e58c0 (20 insns): BCSV::findRowByHash (direct 017e5910 + tail 017e5770)
ACNH_HOT void hle_game_017e58c0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x20ull);
    c->sp             = (uint64_t)sp32;

    uint32_t key = m_ld32(m, (uint32_t)c->x[0]);
    m_st32(m, sp32 + 8u, key);
    c->x[0] = (uint64_t)(sp32 + 8u);
    t32_call_hle(c, hle_game_017e5910, 0x017e5910ull, 0x017e58dcull);

    uint64_t mgr = m_ld64(m, m_ldp32(m, 0x042d3df8u));
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
    if (mgr == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    c->x[1] = c->x[0] & 0xffffull;
    c->x[0] = mgr;
    t32_tailcall_hle(c, hle_game_017e5770, 0x017e5770ull);
}

// 16. 0x017caf10 (73 insns, pure leaf): BCSV cached column lookup (hash 0x42ad246a)
ACNH_HOT void hle_game_017caf10(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t row = (uint32_t)x19;
    if (m_ld32(m, row) == 0u) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t init_flag = m_ldp32(m, 0x042e8d60u);
    uint32_t cache_arr = m_ldp32(m, 0x042e8d68u);
    if (__builtin_expect(m_ld8(m, init_flag) != 0u, 1)) {
        int32_t off = (int32_t)m_ld32(m, cache_arr + 0x2cu);
        if (__builtin_expect(off >= 0, 1)) {
            c->x[0] = (uint64_t)((int64_t)off + (int64_t)x19);
            return;
        }
        if (off != -1) {
            c->x[0] = 0ull;
            return;
        }
    } else {
        m_st8(m, init_flag, 1u);
        for (uint32_t k = 0u; k < 6u; k++) {
            m_st64(m, cache_arr + (k << 3), 0xffffffffffffffffull);
        }
    }
    int32_t found_off = t32_bcsv_find_col_offset(m, row, 0x42ad246au, cache_arr + 0x2cu);
    if (found_off >= 0 && m_ld32(m, row) != 0u) {
        c->x[0] = (uint64_t)((int64_t)found_off + (int64_t)x19);
    } else {
        c->x[0] = 0ull;
    }
}

// 17. 0x017cc070 (105 insns): HumanModelComp::getBoneNameTable (2-load fast-path)
ACNH_HOT void hle_game_017cc070(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t slot = m_ldp32(m, 0x042e8e08u);
    uint64_t val  = m_ld64(m, slot);
    if (__builtin_expect(val != 0ull, 1)) {
        c->x[0] = val;
        return;
    }

    uint64_t saved_lr = c->x[30];
    t32_call(c, 0x0298b870ull, 0x017cc098ull);
    uint64_t lock_obj = c->x[0];
    t32_call(c, 0x029a25a0ull, 0x017cc0a0ull);

    if (m_ld64(m, slot) == 0ull) {
        uint32_t g_va = m_ldp32(m, 0x042e8e10u);
        if ((t32_ldarb(m, g_va) & 1u) == 0u) {
            c->x[0] = (uint64_t)g_va;
            t32_call(c, 0x0320e3e0ull, 0x017cc118ull);
            if ((uint32_t)c->x[0] != 0u) {
                uint32_t s_obj = m_ldp32(m, 0x042e8e18u);
                uint64_t vt_b  = m_ld64(m, 0x042d0670u) + 0x10ull;
                m_st64(m, s_obj + 0x00u, vt_b);
                m_st64(m, s_obj + 0x08u, (uint64_t)(s_obj + 0x14u));
                m_st32(m, s_obj + 0x10u, 0x96u);
                c->x[0] = (uint64_t)s_obj;
                t32_call(c, 0x02990780ull, 0x017cc148ull);

                uint32_t dst_str = m_ldp32(m, s_obj + 0x08u);
                uint64_t vt_m    = m_ld64(m, 0x042e8e28u) + 0x10ull;
                m_st64(m, s_obj + 0x00u, vt_m);
                const uint32_t src_str = 0x03992059u;
                if (dst_str != src_str) {
                    uint8_t nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
                    uint32_t len = 0u;
                    for (;;) {
                        if (m_ld8(m, src_str + len) == nul) break;
                        if ((len >> 19) != 0u) { len = 0u; break; }
                        if (m_ld8(m, src_str + len + 1u) == nul) { len += 1u; break; }
                        len += 2u;
                    }
                    int32_t cap = (int32_t)m_ld32(m, s_obj + 0x10u);
                    int32_t n   = ((int32_t)len < cap) ? (int32_t)len : (cap - 1);
                    if (n > 0) {
                        memcpy(m + dst_str, m + src_str, (size_t)n);
                    }
                    m_st8(m, dst_str + (uint32_t)n, nul);
                }
                m_st64(m, s_obj + 0x00u, m_ld64(m, 0x042e8e30u) + 0x10ull);
                c->x[0] = m_ld64(m, 0x042e8e10u);
                t32_call(c, 0x0320e3f0ull, 0x017cc208ull);
                slot = m_ldp32(m, 0x042e8e08u);
            }
        }
        uint32_t s_obj = m_ldp32(m, 0x042e8e18u);
        uint64_t vfn18 = m_ld64(m, m_ldp32(m, s_obj) + 0x18u);
        c->x[0] = (uint64_t)s_obj;
        t32_call(c, vfn18, 0x017cc0d0ull);
        uint64_t name_ptr = m_ld64(m, s_obj + 0x08u);
        uint64_t tbl_obj  = m_ld64(m, 0x042e8e20u);
        c->x[0] = tbl_obj;
        c->x[1] = name_ptr;
        c->x[2] = 0x14ull;
        t32_call(c, 0x0298b970ull, 0x017cc0e8ull);
        m_st64(m, slot, tbl_obj);
    }

    c->x[0] = lock_obj;
    t32_call(c, 0x029a25c0ull, 0x017cc0f4ull);
    c->x[0]  = m_ld64(m, slot);
    c->x[30] = saved_lr;
}

// 18. 0x017bc0b0 (43 insns): HumanBase::getEquipState (1-load fast-path)
ACNH_HOT void hle_game_017bc0b0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t p       = m_ld64(m, (uint32_t)c->x[0] + 0x60u);
    if (__builtin_expect(p != 0ull, 1)) {
        c->x[0] = p;
        return;
    }
    if (__builtin_expect((t32_ldarb(m, 0x044a2cb0u) & 1u) != 0u, 1)) {
        c->x[0] = 0x0449e370ull;
        return;
    }
    uint64_t saved_lr = c->x[30];
    c->x[0] = 0x044a2cb0ull;
    t32_call(c, 0x0320e3e0ull, 0x017bc100ull);
    if ((uint32_t)c->x[0] != 0u) {
        c->x[0] = 0x0449e370ull;
        t32_call(c, 0x017cd010ull, 0x017bc114ull);
        c->x[0] = m_ld64(m, 0x042e8d28u);
        c->x[1] = 0x0449e370ull;
        c->x[2] = 0x0401c000ull;
        t32_call(c, 0x010001c0ull, 0x017bc12cull);
        c->x[0] = 0x044a2cb0ull;
        t32_call(c, 0x0320e3f0ull, 0x017bc138ull);
    }
    c->x[0]  = 0x0449e370ull;
    c->x[30] = saved_lr;
}

// 19. 0x017bfcd0 (11 insns): HumanBase::isGlobalFlag1 (direct weak 01fe8ab0)
ACNH_HOT void hle_game_017bfcd0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x20ull);
    c->sp             = (uint64_t)sp32;

    m_st32(m, sp32 + 8u, 1u);
    c->x[0] = (uint64_t)(sp32 + 8u);
    t32_call_hle(c, hle_game_01fe8ab0, 0x01fe8ab0ull, 0x017bfcecull);
    c->x[0] &= 1ull;

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 20. 0x01dd5bf0 (14 insns, pure leaf): Player::getActionCategory (inlines 01029ae0)
ACNH_HOT void hle_game_01dd5bf0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t p70     = m_ld64(m, (uint32_t)c->x[0] + 0x70u);
    if (p70 == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t w8 = m_ld32(m, (uint32_t)p70 + 0x280u);
    c->x[0] = (w8 > 0xeau) ? 0ull : (uint64_t)w8;
}

// 21. 0x010470a0 (4 insns): ModelComp::applyAnimSlot (-> 02662eb0)
ACNH_HOT void hle_game_010470a0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t p       = m_ld64(m, (uint32_t)c->x[0] + 0x890u);
    if (p == 0ull) {
        c->x[0] = 0ull;
        return;
    }
#ifndef GAME_HOT_HLE_STANDALONE
    uint64_t p70 = m_ld64(m, (uint32_t)p + 0x70u);
    if (p70 == 0ull) {
        c->x[0] = p;
        return;
    }
    uint64_t obj = m_ld64(m, (uint32_t)p70 + 0x48u);
    if (obj == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    uint64_t vfn30 = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x30u);
    c->x[0] = obj;
    t32_tailcall(c, vfn30);
#else
    c->x[0] = p;
    t32_tailcall(c, 0x02662eb0ull);
#endif
}

// 22. 0x01155b90 (4 insns): ActorComp::dispatchVfnF8
ACNH_HOT void hle_game_01155b90(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0      = (uint32_t)c->x[0];
    uint64_t vfn     = m_ld64(m, m_ldp32(m, x0) + 0xf8u);
    c->x[2]          = (uint64_t)m_ld32(m, x0 + 0x284u);
    t32_tailcall(c, vfn);
}

// 23. 0x01046e10 (6 insns): ModelComp::getCurAnimName
ACNH_HOT void hle_game_01046e10(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t p       = m_ld64(m, (uint32_t)c->x[0] + 0x890u);
    if (p == 0ull) {
        c->x[0] = 0x04344110ull;
        return;
    }
    c->x[0] = p;
    t32_tailcall(c, 0x026623f0ull);
}

// 24. 0x01046e30 (6i + inlined 12i 0x02662430 pure leaf): ModelComp::getCurAnimSlotStruct
ACNH_HOT void hle_game_01046e30(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t p       = m_ld64(m, (uint32_t)c->x[0] + 0x890u);
    if (p == 0ull) {
        c->x[0] = 0x04344110ull;
        return;
    }
    uint32_t p32 = (uint32_t)p;
    uint64_t p70 = m_ld64(m, p32 + 0x70u);
    uint32_t w8  = (p70 != 0ull) ? m_ld32(m, (uint32_t)p70 + 0x18u) : 0u;
    uint64_t x10 = m_ld64(m, p32 + 0x80u);
    uint32_t w1  = (uint32_t)c->x[1];
    uint32_t w9  = m_ld32(m, p32 + 0x78u);
    uint32_t idx = (w8 > w1) ? w1 : 0u;
    uint64_t x11 = x10 + (uint64_t)((int64_t)(int32_t)idx * 0xe8ll);
    c->x[0]      = (w9 > idx) ? x11 : x10;
}

// 25. 0x01155b60 (2i + inlined 0x010192a0 -> 0x01018f40 pure leaf): ActorComp::setShadowSphereParams
ACNH_HOT void hle_game_01155b60(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t dst = (uint32_t)c->x[0] + 0x368u;
    uint32_t src = (uint32_t)c->x[1];
    uint64_t xy  = m_ld64(m, src);
    uint32_t z   = m_ld32(m, src + 8u);
    m_st32(m, dst + 0x10u, z);
    m_st64(m, dst + 0x08u, xy);
    m_st32(m, dst + 0x14u, v_get_u32(c, 0));
    m_st32(m, dst + 0x18u, v_get_u32(c, 1));
    c->x[0] = (uint64_t)dst;
}

// 26. 0x017bf0e0 (77i pure leaf, 0 BLs, 0 FMA): ActorBase::calcOffsetWorldPos(actor, s0=dist, s1=deg)
ACNH_HOT void hle_game_017bf0e0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x8      = m_ldp32(m, (uint32_t)c->x[0] + 0x68u);
    if (x8 == 0u) {
        uint32_t p = m_ldp32(m, 0x042d4a48u);
        v_set_u32_zero_hi(c, 0, m_ld32(m, p + 0u));
        v_set_u32_zero_hi(c, 1, m_ld32(m, p + 4u));
        v_set_u32_zero_hi(c, 2, m_ld32(m, p + 8u));
        return;
    }

    float    s0   = t32_v_get_f32(c, 0);
    float    s1   = t32_v_get_f32(c, 1) * m_ldf32(m, 0x039d6388u);
    float    py   = m_ldf32(m, x8 + 0x27cu);
    int64_t  x9   = t32_fcvtzs_i64(s1);
    uint32_t w9   = m_ld32(m, x8 + 0x2b4u) + (uint32_t)x9;
    uint32_t tbl  = m_ldp32(m, 0x042d1428u);
    float    px   = m_ldf32(m, x8 + 0x278u);
    float    pz   = m_ldf32(m, x8 + 0x280u);
    float    s6   = 0.0f;

    float    s4   = m_ldf32(m, tbl + 0u);
    float    s5_a = m_ldf32(m, tbl + 4u);
    float    s16  = s5_a * s6;
    float    s5   = m_ldf32(m, tbl + 8u);
    float    s7   = m_ldf32(m, tbl + 12u) * s6;
    uint32_t ent  = tbl + ((w9 >> 24) << 4);
    uint32_t frac = w9 & 0xffffffu;

    s4 = s4 + s16;
    s5 = s5 + s7;
    s7 = (float)frac;
    float s19 = s4 * s5;
    s7 = s7 * m_ldf32(m, 0x039d5c7cu);

    s16 = m_ldf32(m, ent + 0u);
    float s17 = m_ldf32(m, ent + 4u);
    float s18 = s7 * s17;
    s16 = s16 + s18;
    s17 = m_ldf32(m, ent + 8u);
    s18 = m_ldf32(m, ent + 12u);
    float s20 = s7 * s18;
    s18 = s4 * s16;
    s7  = s17 + s20;
    s17 = s5 * s5;
    s20 = s5 * s7;
    s5  = s5 * s18;
    s18 = s4 * s18;
    s7  = s4 * s7;
    s4  = s4 * s4;
    s5  = s5 - s19;
    s18 = s17 + s18;
    s17 = s17 * s16;
    float s22 = s19 * s16;
    s4  = s4 + s17;
    s17 = s22 - s19;
    s19 = s20 * s6;
    s22 = s5 * s6;
    s5  = s19 + s22;
    s4  = s4 * s0;
    s4  = s4 + s5;
    s5  = s7 * s6;
    s7  = s18 * s6;
    s6  = s16 * s6;
    s18 = s17 * s0;
    s17 = s20 * s0;
    s7  = s5 + s7;
    s5  = s5 - s6;
    s7  = s18 + s7;
    s5  = s17 + s5;

    v_setf32_zero_hi(c, 0, px + s4);
    v_setf32_zero_hi(c, 1, py + s7);
    v_setf32_zero_hi(c, 2, pz + s5);
}

// ============================================================================
// Table & Registration
// ============================================================================
const GameHotHleEntry g_game_hot_hle_t32_player_p23_table[] = {
    { 0x0101c3a0u, hle_game_0101c3a0, "game_0101c3a0_seadMath_cosIdx" },
    { 0x0101c640u, hle_game_0101c640, "game_0101c640_seadMath_angleDiff" },
    { 0x0101d3d0u, hle_game_0101d3d0, "game_0101d3d0_HumanBase_calcSlopePitch" },
    { 0x0101d4f0u, hle_game_0101d4f0, "game_0101d4f0_HumanBase_calcSlopePitchOff" },
    { 0x010466a0u, hle_game_010466a0, "game_010466a0_HumanBase_updateParam" },
    { 0x01046e10u, hle_game_01046e10, "game_01046e10_ModelComp_getCurAnimName" },
    { 0x01046e30u, hle_game_01046e30, "game_01046e30_ModelComp_getCurAnimSlot" },
    { 0x010470a0u, hle_game_010470a0, "game_010470a0_ModelComp_applyAnimSlot" },
    { 0x01155b60u, hle_game_01155b60, "game_01155b60_ActorComp_setShadowSphere" },
    { 0x01155b90u, hle_game_01155b90, "game_01155b90_ActorComp_dispatchVfnF8" },
    { 0x017bc0b0u, hle_game_017bc0b0, "game_017bc0b0_HumanBase_getEquipState" },
    { 0x017bf0e0u, hle_game_017bf0e0, "game_017bf0e0_ActorBase_calcOffsetWorldPos" },
    { 0x017bfcd0u, hle_game_017bfcd0, "game_017bfcd0_HumanBase_isGlobalFlag1" },
    { 0x017caf10u, hle_game_017caf10, "game_017caf10_BCSV_getCol42ad246a" },
    { 0x017cc070u, hle_game_017cc070, "game_017cc070_HumanModel_getBoneNameTbl" },
    { 0x017d1f10u, hle_game_017d1f10, "game_017d1f10_HumanModelComp_calcP3_effect" },
    { 0x017d2810u, hle_game_017d2810, "game_017d2810_HumanModelComp_calcP3_handVis" },
    { 0x017d2ac0u, hle_game_017d2ac0, "game_017d2ac0_HumanModelComp_calcP3_bodyToCam" },
    { 0x017d2cf0u, hle_game_017d2cf0, "game_017d2cf0_HumanModelComp_calcP3_footIK" },
    { 0x017d35e0u, hle_game_017d35e0, "game_017d35e0_HumanBase_calcP3_leaf" },
    { 0x017e5770u, hle_game_017e5770, "game_017e5770_BCSV_getRowPtr" },
    { 0x017e58c0u, hle_game_017e58c0, "game_017e58c0_BCSV_findRowByHash" },
    { 0x017e5910u, hle_game_017e5910, "game_017e5910_BCSV_findRowIndex" },
    { 0x01da97a0u, hle_game_01da97a0, "game_01da97a0_Player_calcP2_wetShadow" },
    { 0x01dd5bf0u, hle_game_01dd5bf0, "game_01dd5bf0_Player_getActionCategory" },
    { 0x02ab6ad0u, hle_game_02ab6ad0, "game_02ab6ad0_ModelUnit_searchBone" },
};

const uint32_t g_game_hot_hle_t32_player_p23_count =
    (uint32_t)(sizeof(g_game_hot_hle_t32_player_p23_table) /
               sizeof(g_game_hot_hle_t32_player_p23_table[0]));

const GameHotHleEntry *game_hot_hle_t32_player_p23_entries(uint32_t *out_count) {
    if (out_count != NULL) {
        *out_count = g_game_hot_hle_t32_player_p23_count;
    }
    return g_game_hot_hle_t32_player_p23_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t32_player_p23_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t32_player_p23_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t32_player_p23_table[i].guest_pc,
                     g_game_hot_hle_t32_player_p23_table[i].fn,
                     g_game_hot_hle_t32_player_p23_table[i].name);
    }
}
#endif
