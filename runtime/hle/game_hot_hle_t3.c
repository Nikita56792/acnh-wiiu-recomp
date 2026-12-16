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
#ifndef __WIIU__
__attribute__((weak)) size_t g_guest_arena_size = 0;
#endif
#include "acnh_perf_hooks.h"
#include "kernel.h"
#include "../nvn/nvn.h"
#include "rt.h"
extern bool acnh_perf_is_shadow_skipped(void);
__attribute__((weak)) bool acnh_perf_shadow_preeval_will_skip(void) { return false; }
__attribute__((weak)) bool acnh_perf_depth_shadow_clean_off_active(void) { return false; }
__attribute__((weak)) bool acnh_perf_should_cull_small_prop_wf(const uint8_t *mem, uint32_t frustum_va,
                                                               float cx, float cy, float cz, float spr) {
    (void)mem; (void)frustum_va; (void)cx; (void)cy; (void)cz; (void)spr;
    return false;
}
__attribute__((weak)) bool acnh_perf_should_cull_offscreen_shadow(const uint8_t *mem, uint32_t frustum_va,
                                                                  float cx, float cy, float cz, float spr) {
    (void)mem; (void)frustum_va; (void)cx; (void)cy; (void)cz; (void)spr;
    return false;
}
__attribute__((weak)) bool acnh_perf_should_cull_far_horizon_shadow(const uint8_t *mem, uint32_t frustum_va,
                                                                    float cx, float cy, float cz, float spr) {
    (void)mem; (void)frustum_va; (void)cx; (void)cy; (void)cz; (void)spr;
    return false;
}
__attribute__((weak)) bool acnh_perf_should_skip_flat_terrain_shadow(float wy, float local_y, float spr,
                                                                     bool main_vis, float nz) {
    (void)wy; (void)local_y; (void)spr; (void)main_vis; (void)nz;
    return false;
}
#ifndef __WIIU__
__attribute__((weak)) volatile uint32_t g_acnh_perf_flags = 0u;
#endif
static inline uint32_t t3_perf_flags(void) {
#ifdef __WIIU__
    return acnh_perf_fast_flags();
#else
    uint32_t pf = acnh_perf_fast_flags();
    if (pf != 0u) return pf;
    if (acnh_perf_is_shadow_skipped())             pf |= ACNH_PF_SHADOW_SKIPPED;
    if (acnh_perf_shadow_preeval_will_skip())      pf |= ACNH_PF_SHD_PREEVAL_SKIP;
    if (acnh_perf_depth_shadow_clean_off_active()) pf |= ACNH_PF_CLEAN_SHD_OFF;
    if (acnh_perf_shadow_small_caster_enabled())   pf |= ACNH_PF_SHD_SMALL_CASTER;
    return pf;
#endif
}
// Wave M NAMC-1 weak fallback (overridden by strong def in cmdbuf.c; 0 undef weak relocs!)
__attribute__((weak)) int nvn_pool_is_cpu_cached(const uint8_t *mem, uint32_t pool_va) {
    (void)mem;
    (void)pool_va;
    return -1;
}
// Wave Q5 NVN direct-call weak fallbacks (strong defs in objects.c / hle.c; 0 undef weak relocs!)
__attribute__((weak)) HostFn nvn_lookup_proc(const char *name) {
    (void)name;
    return NULL;
}
__attribute__((weak)) uint64_t hle_register(const char *name, HostFn fn) {
    (void)name;
    (void)fn;
    return 0ull;
}
#define T3_NVN_PROCS(X) \
    X(nvnMemoryPoolGetFlags) \
    X(nvnMemoryPoolFlushMappedRange)

#define T3_DECL_NVN(name) \
    static HostFn   s_t3_fn_##name   = NULL; \
    static uint32_t s_t3_va_##name   = 0u; \
    static uint32_t s_t3_slot_##name = 0u;
T3_NVN_PROCS(T3_DECL_NVN)
#undef T3_DECL_NVN

// Weak fallback bodies for cross-TU UI HLEs (ZERO undefined weak relocations!)
__attribute__((weak)) void hle_game_0292f060(Cpu *c) { c->pc = 0x0292f060ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_02935620(Cpu *c) { c->pc = 0x02935620ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_0294b020(Cpu *c) { c->pc = 0x0294b020ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_02b57f30(Cpu *c) { c->pc = 0x02b57f30ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_0293bc60(Cpu *c) { c->pc = 0x0293bc60ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_029235f0(Cpu *c) { c->pc = 0x029235f0ull; rt_dispatch(c); }
// Wave H Eng 3: PaneCaptureEffect + 8 cross-TU Pane subclass vfn_98 overrides
__attribute__((weak)) void hle_game_02931f70(Cpu *c) { c->pc = 0x02931f70ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_02cd6480(Cpu *c) { c->pc = 0x02cd6480ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_02b61410(Cpu *c) { c->pc = 0x02b61410ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_02b62470(Cpu *c) { c->pc = 0x02b62470ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_02b67fd0(Cpu *c) { c->pc = 0x02b67fd0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_02b79630(Cpu *c) { c->pc = 0x02b79630ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_02920500(Cpu *c) { c->pc = 0x02920500ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_0249bd80(Cpu *c) { c->pc = 0x0249bd80ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_024c2740(Cpu *c) { c->pc = 0x024c2740ull; rt_dispatch(c); }
// Wave Q5: Picture::GetMaterial (0x02935020, strong def in t53_wave_q4.c; 0 undef weak relocs!)
__attribute__((weak)) void hle_game_02935020(Cpu *c) { c->pc = 0x02935020ull; rt_dispatch(c); }
// Wave Q12: gsys::ModelAnimation::calcSkeletalBlend (0x02abd170, strong def in t26_island_hot.c; 0 undef weak relocs!)
__attribute__((weak)) void hle_game_02abd170(Cpu *c) { c->pc = 0x02abd170ull; rt_dispatch(c); }
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#ifdef GAME_HOT_HLE_T3_SHADOW_CASCADE_TEST
__attribute__((weak)) bool acnh_perf_depth_shadow_clean_off_active(void) { return false; }
#endif
#ifdef GAME_HOT_HLE_T3_UI_DISPATCH_TEST
__attribute__((weak)) void hle_game_0292f060(Cpu *c) { guest_call(c, 0x0292f060ull); }
__attribute__((weak)) void hle_game_02935620(Cpu *c) { guest_call(c, 0x02935620ull); }
__attribute__((weak)) void hle_game_0294b020(Cpu *c) { guest_call(c, 0x0294b020ull); }
__attribute__((weak)) void hle_game_02b57f30(Cpu *c) { guest_call(c, 0x02b57f30ull); }
__attribute__((weak)) void hle_game_0293bc60(Cpu *c) { guest_call(c, 0x0293bc60ull); }
__attribute__((weak)) void hle_game_029235f0(Cpu *c) { guest_call(c, 0x029235f0ull); }
__attribute__((weak)) void hle_game_02931f70(Cpu *c) { guest_call(c, 0x02931f70ull); }
__attribute__((weak)) void hle_game_02cd6480(Cpu *c) { guest_call(c, 0x02cd6480ull); }
__attribute__((weak)) void hle_game_02b61410(Cpu *c) { guest_call(c, 0x02b61410ull); }
__attribute__((weak)) void hle_game_02b62470(Cpu *c) { guest_call(c, 0x02b62470ull); }
__attribute__((weak)) void hle_game_02b67fd0(Cpu *c) { guest_call(c, 0x02b67fd0ull); }
__attribute__((weak)) void hle_game_02b79630(Cpu *c) { guest_call(c, 0x02b79630ull); }
__attribute__((weak)) void hle_game_02920500(Cpu *c) { guest_call(c, 0x02920500ull); }
__attribute__((weak)) void hle_game_0249bd80(Cpu *c) { guest_call(c, 0x0249bd80ull); }
__attribute__((weak)) void hle_game_024c2740(Cpu *c) { guest_call(c, 0x024c2740ull); }
#endif
#endif

void hle_game_02b62880(Cpu *c);
void hle_game_02b5d440(Cpu *c);
void hle_game_02b63320(Cpu *c);
void hle_game_02b64e00(Cpu *c);
void hle_game_02b64b30(Cpu *c);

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
__attribute__((unused)) static inline void m_st16(uint8_t *m, uint32_t a, uint16_t v) { le_st16(m + a, v); }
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
__attribute__((unused)) static inline int32_t arm_asr32(int32_t v, uint32_t sh) {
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

#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q5 Arch B/C: Direct NVN call helper with NVN pointer parity guard (matches t28/t39)
static inline uint32_t t3_nvn_resolve_slot(const uint8_t *m, uint32_t got_va,
                                           uint32_t *slot_cache) {
    uint32_t slot = *slot_cache;
    if (__builtin_expect(slot == 0u, 0)) {
        slot = m_ldp32(m, got_va);
        *slot_cache = slot;
    }
    return slot;
}

static inline void t3_call_nvn_direct(Cpu *c, uint32_t got_va, uint32_t *slot_cache,
                                      uint32_t expected_va, HostFn direct_fn) {
    const uint8_t *m = c->mem;
    uint32_t slot = t3_nvn_resolve_slot(m, got_va, slot_cache);
    uint32_t lo   = m_ld32(m, slot);
    uint32_t hi   = m_ld32(m, slot + 4u);
    if (__builtin_expect(direct_fn != NULL && expected_va != 0u &&
                         lo == expected_va && hi == 0u, 1)) {
        direct_fn(c);
        return;
    }
    guest_call(c, ((uint64_t)hi << 32) | (uint64_t)lo);
}

#define T3_CALL_NVN(c, got, proc) \
    t3_call_nvn_direct((c), (got), &s_t3_slot_##proc, s_t3_va_##proc, s_t3_fn_##proc)

// Wave Q5 Cut E2b: Inline 0x02d9f220 (eui::getCurrentCoreSlot), 0x02c78c20 (ret),
// 0x02935010 (Parts::HasLayout / Picture::GetMaterialNum), 0x01050110 (x0 += 0x24),
// and direct-call 0x02935020 (Picture::GetMaterial) at hot indirect callers in t3.c.
static inline void t3_inline_02d9f220(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t slot_ptr = m_ldp32(m, 0x042d2198u);
    uint32_t slot     = m_ld32(m, slot_ptr);
    const KThread *kt = (const KThread *)c->thread;
    uint32_t ttype    = (kt && kt->nn_ttype_ga)
                            ? (uint32_t)kt->nn_ttype_ga
                            : m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u);
    uint64_t tls_val  = m_ld64(m, ttype + 0x80u + (slot << 3));
    uint32_t cid      = (tls_val != 0ull)
                            ? ((uint32_t)tls_val - 1u)
                            : (kt ? (uint32_t)kt->core : 0u);
    uint32_t tbl      = m_ldp32(m, 0x04321de8u);
    uint32_t idx      = (cid < 3u) ? cid : 0u;
    c->x[0]           = (uint64_t)m_ld32(m, tbl + (idx << 2));
}

static inline void t3_call_indirect(Cpu *c, uint64_t fn) {
    if (fn == 0x02d9f220ull) {
        t3_inline_02d9f220(c);
        return;
    }
    if (fn == 0x02c78c20ull) {
        return;
    }
    if (fn == 0x02935010ull) {
        c->x[0] = (m_ld64(c->mem, (uint32_t)c->x[0] + 0xd8u) != 0ull) ? 1ull : 0ull;
        return;
    }
    if (fn == 0x02935020ull) {
        hle_game_02935020(c);
        return;
    }
    if (fn == 0x01050110ull) {
        c->x[0] += 0x24ull;
        return;
    }
    guest_call(c, fn);
}
#else
static inline void t3_call_indirect(Cpu *c, uint64_t fn) {
    guest_call(c, fn);
}
#endif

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

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q12: Inline 2-insn 0x0295f880 + 18-insn 0x02963030 (g3d::SkeletonObj::CalculateWorld)
    // to direct-call same-TU hle_game_02960c30 (mode==2, no callback) with 0 rt_dispatch hops!
    {
        uint32_t skel   = m_ldp32(m, x19 + 0xd8u + 0x38u);
        uint32_t mode   = (uint32_t)(m_ld8(m, skel + 9u) & 3u);
        uint64_t cb_w   = m_ld64(m, skel + 0x58u);
        int      has_cb = (cb_w != 0ull && (int16_t)m_ld16(m, skel + 0x52u) != -1);
        uint32_t tbl    = m_ldp32(m, has_cb ? 0x04318fc8u : 0x04318fd0u);
        uint64_t fn     = m_ld64(m, tbl + (mode << 4));
        int64_t  adj    = (int64_t)m_ld64(m, tbl + (mode << 4) + 8u) >> 1;
        c->x[0] = (uint64_t)((int64_t)skel + adj);
        c->x[1] = (uint64_t)sp_va;
        if (__builtin_expect(fn == 0x02960c30ull, 1)) {
            hle_game_02960c30(c);
        } else {
            guest_call(c, fn);
        }
    }
#else
    c->x[0] = (uint64_t)(x19 + 0xd8u);
    c->x[1] = (uint64_t)sp_va;
    guest_call(c, 0x0295f880ull);
#endif
    c->sp = saved_sp;

    m_st8(m, x19 + 0x2e0u, (uint8_t)(m_ld8(m, x19 + 0x2e0u) | 0x12u));
}

#ifdef __WIIU__
// Wave W-D #3: 0-ULP Espresso PPC750CL Paired-Singles SIMD for 0x0295a1d0 (inlined 0x0295a910).
// HARD INVARIANTS: GQR0 = 0 (never touched), ps1 strictly inside self-contained __asm__ blocks,
// <=12 early-clobber "=&f" FPRs, aligned(16) native-BE stack buffers, STRICTLY UNFUSED
// ps_mul/ps_muls0/ps_muls1 + ps_add/ps_sub matching AArch64 fmul + fadd/fsub (ZERO ps_madd*!).
typedef union __attribute__((aligned(16))) {
    float    f[4];
    uint32_t u[4];
} T3PsVec4;

static inline void t3_ps_stage_in4(const uint8_t *m, uint32_t va, T3PsVec4 *dst) {
    const uint8_t *p = m + va;
    dst->u[0] = le_ld32(p + 0u);
    dst->u[1] = le_ld32(p + 4u);
    dst->u[2] = le_ld32(p + 8u);
    dst->u[3] = le_ld32(p + 12u);
}

static inline void t3_ps_stage_out4(uint8_t *m, uint32_t va, const T3PsVec4 *src) {
    uint8_t *p = m + va;
    le_st32(p + 0u,  src->u[0]);
    le_st32(p + 4u,  src->u[1]);
    le_st32(p + 8u,  src->u[2]);
    le_st32(p + 12u, src->u[3]);
}

// Compute LUT (sin,cos) linear interps for 3 axes (base + frac * delta, STRICTLY UNFUSED)
// and Euler rotation basis vectors out_v[0] = {v7_0, v7_1, v7_2, 0.0f},
// out_v[1] = {v1_0, v1_1, v1_2, 0.0f} (11 early-clobber FPRs, ZERO ps_madd*!).
static inline void t3_ps_euler_basis(T3PsVec4 out_v[2], const T3PsVec4 lut[3], const T3PsVec4 *fr) {
    double r0, r1, r2, a0, a1, a2, t0, t1, t2, t3, t4;
    __asm__ volatile(
        // Load fractions: a0 = (f0, f1), a1 = (f2, 0.0f)
        "psq_l     %[a0],   0(%[fr]),  0, 0\n\t"
        "psq_l     %[a1],   8(%[fr]),  0, 0\n\t"
        // LUT (sin, cos) linear interps: base + delta * frac (UNFUSED)
        "psq_l     %[r0],   0(%[lut]), 0, 0\n\t"
        "psq_l     %[t0],   8(%[lut]), 0, 0\n\t"
        "psq_l     %[r1],  16(%[lut]), 0, 0\n\t"
        "psq_l     %[t1],  24(%[lut]), 0, 0\n\t"
        "psq_l     %[r2],  32(%[lut]), 0, 0\n\t"
        "psq_l     %[t2],  40(%[lut]), 0, 0\n\t"
        "ps_muls0  %[t0],  %[t0], %[a0]\n\t"
        "ps_muls1  %[t1],  %[t1], %[a0]\n\t"
        "ps_muls0  %[t2],  %[t2], %[a1]\n\t"
        "ps_add    %[r0],  %[r0], %[t0]\n\t"
        "ps_add    %[r1],  %[r1], %[t1]\n\t"
        "ps_add    %[r2],  %[r2], %[t2]\n\t"
        // r0=(sx,cx), r1=(sy,cy), r2=(sz,cz), a1.ps1=0.0f
        "ps_mul    %[t0],  %[r0], %[r1]\n\t"       // t0 = (sx*sy, s5=cx*cy)
        "ps_muls0  %[t1],  %[r2], %[r0]\n\t"       // t1 = (s3_t=sz*sx, s0_t=cz*sx)
        "ps_muls0  %[t2],  %[r2], %[r1]\n\t"       // t2 = (v7_0=sz*sy, v1_0=cz*sy)
        "ps_muls1  %[t3],  %[r2], %[r0]\n\t"       // t3 = (cx*sz, cx*cz)
        "ps_muls1  %[t4],  %[r2], %[t0]\n\t"       // t4 = (s5*sz, cz*s5)
        "ps_muls1  %[a0],  %[t1], %[r1]\n\t"       // a0 = (cy*s3_t, cy*s0_t)
        "ps_merge10 %[a2], %[t1], %[t1]\n\t"       // a2 = (s0_t, s3_t)
        "ps_sub    %[t0],  %[t4], %[a2]\n\t"       // t0.ps0 = v7_1 = (s5*sz) - s0_t
        "ps_add    %[t4],  %[t4], %[a2]\n\t"       // t4.ps1 = v1_1 = (cz*s5) + s3_t
        "ps_merge10 %[a2], %[t3], %[t3]\n\t"       // a2 = (cx*cz, cx*sz)
        "ps_add    %[t1],  %[a2], %[a0]\n\t"       // t1.ps0 = v7_2 = (cx*cz) + (cy*s3_t)
        "ps_sub    %[t3],  %[a0], %[a2]\n\t"       // t3.ps1 = v1_2 = (cy*s0_t) - (cx*sz)
        // Pack out_v[0]=(v7_0,v7_1,v7_2,0.0f) and out_v[1]=(v1_0,v1_1,v1_2,0.0f)
        "ps_merge00 %[r0], %[t2], %[t0]\n\t"
        "ps_merge01 %[r1], %[t1], %[a1]\n\t"
        "ps_merge11 %[r2], %[t2], %[t4]\n\t"
        "ps_merge11 %[t0], %[t3], %[a1]\n\t"
        "psq_st    %[r0],   0(%[out]), 0, 0\n\t"
        "psq_st    %[r1],   8(%[out]), 0, 0\n\t"
        "psq_st    %[r2],  16(%[out]), 0, 0\n\t"
        "psq_st    %[t0],  24(%[out]), 0, 0"
        : [r0] "=&f"(r0), [r1] "=&f"(r1), [r2] "=&f"(r2),
          [a0] "=&f"(a0), [a1] "=&f"(a1), [a2] "=&f"(a2),
          [t0] "=&f"(t0), [t1] "=&f"(t1), [t2] "=&f"(t2),
          [t3] "=&f"(t3), [t4] "=&f"(t4),
          "=m"(*(T3PsVec4 (*)[2])out_v)
        : [lut] "b"(lut), [fr] "b"(fr), [out] "b"(out_v),
          "m"(*(const T3PsVec4 (*)[3])lut), "m"(*fr));
}

// 4x f32x4 weighted accumulate: dst[k] += src[k] * w (9 early-clobber FPRs,
// STRICTLY UNFUSED ps_muls0 + ps_add, ZERO ps_madd*!).
static inline void t3_ps_blend_bone4(T3PsVec4 dst[4], const T3PsVec4 src[4], const T3PsVec4 *wv) {
    double fw, s0, s1, s2, s3, d0, d1, d2, d3;
    __asm__ volatile(
        "psq_l     %[fw],   0(%[wv]),  1, 0\n\t"
        // Vec 0 & Vec 1
        "psq_l     %[s0],   0(%[src]), 0, 0\n\t"
        "psq_l     %[s1],   8(%[src]), 0, 0\n\t"
        "psq_l     %[s2],  16(%[src]), 0, 0\n\t"
        "psq_l     %[s3],  24(%[src]), 0, 0\n\t"
        "ps_muls0  %[s0],  %[s0], %[fw]\n\t"
        "ps_muls0  %[s1],  %[s1], %[fw]\n\t"
        "ps_muls0  %[s2],  %[s2], %[fw]\n\t"
        "ps_muls0  %[s3],  %[s3], %[fw]\n\t"
        "psq_l     %[d0],   0(%[dst]), 0, 0\n\t"
        "psq_l     %[d1],   8(%[dst]), 0, 0\n\t"
        "psq_l     %[d2],  16(%[dst]), 0, 0\n\t"
        "psq_l     %[d3],  24(%[dst]), 0, 0\n\t"
        "ps_add    %[d0],  %[d0], %[s0]\n\t"
        "ps_add    %[d1],  %[d1], %[s1]\n\t"
        "ps_add    %[d2],  %[d2], %[s2]\n\t"
        "ps_add    %[d3],  %[d3], %[s3]\n\t"
        "psq_st    %[d0],   0(%[dst]), 0, 0\n\t"
        "psq_st    %[d1],   8(%[dst]), 0, 0\n\t"
        "psq_st    %[d2],  16(%[dst]), 0, 0\n\t"
        "psq_st    %[d3],  24(%[dst]), 0, 0\n\t"
        // Vec 2 & Vec 3
        "psq_l     %[s0],  32(%[src]), 0, 0\n\t"
        "psq_l     %[s1],  40(%[src]), 0, 0\n\t"
        "psq_l     %[s2],  48(%[src]), 0, 0\n\t"
        "psq_l     %[s3],  56(%[src]), 0, 0\n\t"
        "ps_muls0  %[s0],  %[s0], %[fw]\n\t"
        "ps_muls0  %[s1],  %[s1], %[fw]\n\t"
        "ps_muls0  %[s2],  %[s2], %[fw]\n\t"
        "ps_muls0  %[s3],  %[s3], %[fw]\n\t"
        "psq_l     %[d0],  32(%[dst]), 0, 0\n\t"
        "psq_l     %[d1],  40(%[dst]), 0, 0\n\t"
        "psq_l     %[d2],  48(%[dst]), 0, 0\n\t"
        "psq_l     %[d3],  56(%[dst]), 0, 0\n\t"
        "ps_add    %[d0],  %[d0], %[s0]\n\t"
        "ps_add    %[d1],  %[d1], %[s1]\n\t"
        "ps_add    %[d2],  %[d2], %[s2]\n\t"
        "ps_add    %[d3],  %[d3], %[s3]\n\t"
        "psq_st    %[d0],  32(%[dst]), 0, 0\n\t"
        "psq_st    %[d1],  40(%[dst]), 0, 0\n\t"
        "psq_st    %[d2],  48(%[dst]), 0, 0\n\t"
        "psq_st    %[d3],  56(%[dst]), 0, 0"
        : [fw] "=&f"(fw),
          [s0] "=&f"(s0), [s1] "=&f"(s1), [s2] "=&f"(s2), [s3] "=&f"(s3),
          [d0] "=&f"(d0), [d1] "=&f"(d1), [d2] "=&f"(d2), [d3] "=&f"(d3),
          "+m"(*(T3PsVec4 (*)[4])dst)
        : [dst] "b"(dst), [src] "b"(src), [wv] "b"(wv),
          "m"(*(const T3PsVec4 (*)[4])src), "m"(*wv));
}
#endif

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
#ifdef __WIIU__
    T3PsVec4 wv;
    wv.f[0] = w;
    wv.u[1] = 0u;
    wv.u[2] = 0u;
    wv.u[3] = 0u;
#endif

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

                    float fa1 = ay * scale;
                    int64_t ix1 = isnan(fa1) ? 0 : (fa1 >= 9223372036854775808.0f ? INT64_MAX : (fa1 <= -9223372036854775808.0f ? INT64_MIN : (int64_t)fa1));
                    uint32_t e1 = tbl + (((uint32_t)((uint64_t)ix1 >> 24) & 0xffu) << 4);
                    float    f1 = (float)((uint32_t)ix1 & 0xffffffu) * k_frac;

                    float fa2 = az * scale;
                    int64_t ix2 = isnan(fa2) ? 0 : (fa2 >= 9223372036854775808.0f ? INT64_MAX : (fa2 <= -9223372036854775808.0f ? INT64_MIN : (int64_t)fa2));
                    uint32_t e2 = tbl + (((uint32_t)((uint64_t)ix2 >> 24) & 0xffu) << 4);
                    float    f2 = (float)((uint32_t)ix2 & 0xffffffu) * k_frac;

                    uint32_t dst = dst_base + w3 * 0x50u;
#ifdef __WIIU__
                    T3PsVec4 lut[3];
                    T3PsVec4 fr;
                    T3PsVec4 src_v[4];
                    T3PsVec4 dst_v[4];

                    t3_ps_stage_in4(m, e0, &lut[0]);
                    t3_ps_stage_in4(m, e1, &lut[1]);
                    t3_ps_stage_in4(m, e2, &lut[2]);
                    fr.f[0] = f0;
                    fr.f[1] = f1;
                    fr.f[2] = f2;
                    fr.f[3] = 0.0f;

                    src_v[0].u[0] = m_ld32(m, x21 + 0x04u);
                    src_v[0].u[1] = m_ld32(m, x21 + 0x08u);
                    src_v[0].u[2] = m_ld32(m, x21 + 0x0cu);
                    src_v[0].u[3] = 0u;
                    src_v[1].u[0] = m_ld32(m, x21 + 0x10u);
                    src_v[1].u[1] = m_ld32(m, x21 + 0x14u);
                    src_v[1].u[2] = m_ld32(m, x21 + 0x18u);
                    src_v[1].u[3] = 0u;

                    t3_ps_euler_basis(&src_v[2], lut, &fr);

                    t3_ps_stage_in4(m, dst + 0x00u, &dst_v[0]);
                    t3_ps_stage_in4(m, dst + 0x10u, &dst_v[1]);
                    t3_ps_stage_in4(m, dst + 0x20u, &dst_v[2]);
                    t3_ps_stage_in4(m, dst + 0x30u, &dst_v[3]);

                    t3_ps_blend_bone4(dst_v, src_v, &wv);

                    t3_ps_stage_out4(m, dst + 0x00u, &dst_v[0]);
                    t3_ps_stage_out4(m, dst + 0x10u, &dst_v[1]);
                    t3_ps_stage_out4(m, dst + 0x20u, &dst_v[2]);
                    t3_ps_stage_out4(m, dst + 0x30u, &dst_v[3]);
#else
                    float sx = m_ldf32(m, e0 + 0x0u) + (f0 * m_ldf32(m, e0 + 0x8u));
                    float cx = m_ldf32(m, e0 + 0x4u) + (m_ldf32(m, e0 + 0xcu) * f0);
                    float sy = m_ldf32(m, e1 + 0x0u) + (f1 * m_ldf32(m, e1 + 0x8u));
                    float cy = m_ldf32(m, e1 + 0x4u) + (m_ldf32(m, e1 + 0xcu) * f1);
                    float sz = m_ldf32(m, e2 + 0x0u) + (f2 * m_ldf32(m, e2 + 0x8u));
                    float cz = m_ldf32(m, e2 + 0x4u) + (m_ldf32(m, e2 + 0xcu) * f2);

                    float s5   = cx * cy;
                    float s3_t = sx * sz;
                    float s0_t = cz * sx;
                    float v7_0 = sy * sz;
                    float v7_1 = (s5 * sz) - s0_t;
                    float v7_2 = (cx * cz) + (cy * s3_t);
                    float v1_0 = cz * sy;
                    float v1_1 = (cz * s5) + s3_t;
                    float v1_2 = (cy * s0_t) - (cx * sz);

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
#endif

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
#ifndef GAME_HOT_HLE_STANDALONE
        // Wave Q12: Fast-path ModelUnitNW RTTI (0x02ad9910) — guard [0x042e8440] was just checked
        // above and x1 == [0x042e8448], so 0x02ad9910 returns 1 with 0 side effects!
        // Also fast-path non-NW ModelUnit RTTI (0x02b31a50 / 0x02adb210) when guards initialized.
        if (__builtin_expect(vfn != 0x02ad9910ull, 0)) {
            if (vfn == 0x02b31a50ull &&
                (m_ld8(m, m_ldp32(m, 0x042e7030u)) & 1u) != 0u &&
                (uint64_t)x23 != m_ld64(m, 0x042e7038u)) {
                continue;
            }
            if (vfn == 0x02adb210ull &&
                ((m_ld8(m, m_ldp32(m, 0x0431a9a8u)) &
                  m_ld8(m, m_ldp32(m, 0x042e7030u))) & 1u) != 0u &&
                (uint64_t)x23 != m_ld64(m, 0x0431a9b0u) &&
                (uint64_t)x23 != m_ld64(m, 0x042e7038u)) {
                continue;
            }
            c->x[0] = x24_64;
            c->x[1] = (uint64_t)x23;
            guest_call(c, vfn);
            if ((c->x[0] & 1ull) == 0ull) continue;
        }
        m_st8(m, x24 + 0x2e0u, (uint8_t)(m_ld8(m, x24 + 0x2e0u) | 0x20u));
        c->x[0] = (uint64_t)x20;
        c->x[1] = (uint64_t)i;
        c->x[2] = x24_64;
        {
            uint64_t saved_lr = c->x[30];
            c->x[30] = 0x02abd128ull;
            hle_game_02abd170(c);
            c->x[30] = saved_lr;
        }
#else
        c->x[0] = x24_64;
        c->x[1] = (uint64_t)x23;
        guest_call(c, vfn);
        if ((c->x[0] & 1ull) == 0ull) continue;
        m_st8(m, x24 + 0x2e0u, (uint8_t)(m_ld8(m, x24 + 0x2e0u) | 0x20u));
        c->x[0] = (uint64_t)x20;
        c->x[1] = (uint64_t)i;
        c->x[2] = x24_64;
        guest_call(c, 0x02abd170ull);
#endif
    }
}

// ============================================================================
// Cluster 3: g3d Skeleton world matrix & skeletal anim Euler->Mat34 (pure leaf)
//   0x02960c30, 0x02959320
// ============================================================================

typedef uint32_t __attribute__((may_alias)) t3_u32a;

static inline void load_f16(const uint8_t *m, uint32_t va, float out[16]) {
    const uint8_t *src = m + va;
    t3_u32a *du = (t3_u32a *)out;
    for (uint32_t i = 0u; i < 16u; i++) {
        du[i] = le_ld32(src + (i << 2));
    }
}

#ifdef __WIIU__
static inline void store_f16(uint8_t *m, uint32_t va, const float in[16]) {
    uint8_t *dst = m + va;
    const t3_u32a *su = (const t3_u32a *)in;
    for (uint32_t i = 0u; i < 16u; i++) {
        le_st32(dst + (i << 2), su[i]);
    }
}
#endif

__attribute__((noinline))
static void g3d_affine_mul_4x4(uint8_t *m, uint32_t dst,
                               const float p[16], const float l[16]) {
#ifdef __WIIU__
    float __attribute__((aligned(16))) out[16];
    double p0a, p0b, p1a, p1b, p2a, p2b, l01, l2, oa, ob;
    __asm__ volatile(
        // Load columns 0..2 of parent matrix p (6 paired-single registers)
        "psq_l      %[p0a],  0(%[p]), 0, 0\n\t"
        "psq_l      %[p0b],  8(%[p]), 0, 0\n\t"
        "psq_l      %[p1a], 16(%[p]), 0, 0\n\t"
        "psq_l      %[p1b], 24(%[p]), 0, 0\n\t"
        "psq_l      %[p2a], 32(%[p]), 0, 0\n\t"
        "psq_l      %[p2b], 40(%[p]), 0, 0\n\t"
        // Col 0: fmaf(p[8+r], lz, fmaf(p[4+r], ly, p[r]*lx))
        "psq_l      %[l01],  0(%[l]), 0, 0\n\t"
        "psq_l      %[l2],   8(%[l]), 1, 0\n\t"
        "ps_muls0   %[oa],  %[p0a], %[l01]\n\t"
        "ps_muls0   %[ob],  %[p0b], %[l01]\n\t"
        "ps_madds1  %[oa],  %[p1a], %[l01], %[oa]\n\t"
        "ps_madds1  %[ob],  %[p1b], %[l01], %[ob]\n\t"
        "ps_madds0  %[oa],  %[p2a], %[l2],  %[oa]\n\t"
        "ps_madds0  %[ob],  %[p2b], %[l2],  %[ob]\n\t"
        "psq_st     %[oa],   0(%[o]), 0, 0\n\t"
        "psq_st     %[ob],   8(%[o]), 0, 0\n\t"
        // Col 1
        "psq_l      %[l01], 16(%[l]), 0, 0\n\t"
        "psq_l      %[l2],  24(%[l]), 1, 0\n\t"
        "ps_muls0   %[oa],  %[p0a], %[l01]\n\t"
        "ps_muls0   %[ob],  %[p0b], %[l01]\n\t"
        "ps_madds1  %[oa],  %[p1a], %[l01], %[oa]\n\t"
        "ps_madds1  %[ob],  %[p1b], %[l01], %[ob]\n\t"
        "ps_madds0  %[oa],  %[p2a], %[l2],  %[oa]\n\t"
        "ps_madds0  %[ob],  %[p2b], %[l2],  %[ob]\n\t"
        "psq_st     %[oa],  16(%[o]), 0, 0\n\t"
        "psq_st     %[ob],  24(%[o]), 0, 0\n\t"
        // Col 2
        "psq_l      %[l01], 32(%[l]), 0, 0\n\t"
        "psq_l      %[l2],  40(%[l]), 1, 0\n\t"
        "ps_muls0   %[oa],  %[p0a], %[l01]\n\t"
        "ps_muls0   %[ob],  %[p0b], %[l01]\n\t"
        "ps_madds1  %[oa],  %[p1a], %[l01], %[oa]\n\t"
        "ps_madds1  %[ob],  %[p1b], %[l01], %[ob]\n\t"
        "ps_madds0  %[oa],  %[p2a], %[l2],  %[oa]\n\t"
        "ps_madds0  %[ob],  %[p2b], %[l2],  %[ob]\n\t"
        "psq_st     %[oa],  32(%[o]), 0, 0\n\t"
        "psq_st     %[ob],  40(%[o]), 0, 0\n\t"
        // Col 3: p[12+r] + fmaf(p[8+r], tz, fmaf(p[4+r], ty, p[r]*tx))
        "psq_l      %[l01], 48(%[l]), 0, 0\n\t"
        "psq_l      %[l2],  56(%[l]), 1, 0\n\t"
        "ps_muls0   %[oa],  %[p0a], %[l01]\n\t"
        "ps_muls0   %[ob],  %[p0b], %[l01]\n\t"
        "ps_madds1  %[oa],  %[p1a], %[l01], %[oa]\n\t"
        "ps_madds1  %[ob],  %[p1b], %[l01], %[ob]\n\t"
        "ps_madds0  %[oa],  %[p2a], %[l2],  %[oa]\n\t"
        "ps_madds0  %[ob],  %[p2b], %[l2],  %[ob]\n\t"
        "psq_l      %[l01], 48(%[p]), 0, 0\n\t"
        "psq_l      %[l2],  56(%[p]), 0, 0\n\t"
        "ps_add     %[oa],  %[l01], %[oa]\n\t"
        "ps_add     %[ob],  %[l2],  %[ob]\n\t"
        "psq_st     %[oa],  48(%[o]), 0, 0\n\t"
        "psq_st     %[ob],  56(%[o]), 0, 0\n\t"
        : [p0a] "=&f"(p0a), [p0b] "=&f"(p0b), [p1a] "=&f"(p1a), [p1b] "=&f"(p1b),
          [p2a] "=&f"(p2a), [p2b] "=&f"(p2b), [l01] "=&f"(l01), [l2] "=&f"(l2),
          [oa] "=&f"(oa), [ob] "=&f"(ob),
          "=m"(out)
        : [p] "b"(p), [l] "b"(l), [o] "b"(out),
          "m"(*(const float (*)[16])p), "m"(*(const float (*)[16])l)
    );
    store_f16(m, dst, out);
#else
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
#endif
}

#ifdef __WIIU__
static inline void g3d_scale_cols_inplace_ps(float p[16], float sx, float sy, float sz) {
    double a0, a1, b0, b1, c0, c1;
    __asm__ volatile(
        "psq_l    %[a0],  0(%[p]), 0, 0\n\t"
        "psq_l    %[a1],  8(%[p]), 0, 0\n\t"
        "psq_l    %[b0], 16(%[p]), 0, 0\n\t"
        "psq_l    %[b1], 24(%[p]), 0, 0\n\t"
        "psq_l    %[c0], 32(%[p]), 0, 0\n\t"
        "psq_l    %[c1], 40(%[p]), 0, 0\n\t"
        "ps_muls0 %[a0], %[a0], %[sx]\n\t"
        "ps_muls0 %[a1], %[a1], %[sx]\n\t"
        "ps_muls0 %[b0], %[b0], %[sy]\n\t"
        "ps_muls0 %[b1], %[b1], %[sy]\n\t"
        "ps_muls0 %[c0], %[c0], %[sz]\n\t"
        "ps_muls0 %[c1], %[c1], %[sz]\n\t"
        "psq_st   %[a0],  0(%[p]), 0, 0\n\t"
        "psq_st   %[a1],  8(%[p]), 0, 0\n\t"
        "psq_st   %[b0], 16(%[p]), 0, 0\n\t"
        "psq_st   %[b1], 24(%[p]), 0, 0\n\t"
        "psq_st   %[c0], 32(%[p]), 0, 0\n\t"
        "psq_st   %[c1], 40(%[p]), 0, 0\n\t"
        : [a0] "=&f"(a0), [a1] "=&f"(a1), [b0] "=&f"(b0),
          [b1] "=&f"(b1), [c0] "=&f"(c0), [c1] "=&f"(c1),
          "+m"(*(float (*)[16])p)
        : [p] "b"(p), [sx] "f"(sx), [sy] "f"(sy), [sz] "f"(sz)
    );
}
#endif

#ifndef GAME_HOT_HLE_STANDALONE
typedef struct SkelPrevX1Entry {
    uint32_t heap_epoch;
    uint32_t skel_va;
    uint32_t seen_runs;
    float    px, py, pz;
    float    rx, ry, rz;
} SkelPrevX1Entry;

typedef struct __attribute__((aligned(32))) SkelPrevX1CoreBank {
    SkelPrevX1Entry entries[256];
} SkelPrevX1CoreBank;

static SkelPrevX1CoreBank s_skel_prev_x1[3] __attribute__((aligned(32)));

static inline uint32_t t3_core_idx3(void) {
#ifdef __WIIU__
    uint32_t cid = (uint32_t)wiiu_current_core();
    return (cid < 3u) ? cid : 0u;
#else
    return 0u;
#endif
}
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
            uint32_t cur_epoch = rt_heap_destroy_epoch();
            SkelPrevX1Entry *e = &s_skel_prev_x1[t3_core_idx3()].entries[((x0 >> 6) ^ (x0 >> 14)) & 255u];
            if (e->skel_va != x0 || e->heap_epoch != cur_epoch) {
                e->heap_epoch = cur_epoch;
                e->skel_va    = x0;
                e->seen_runs  = 1u;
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
        float p[16] __attribute__((aligned(16)));
        float l[16] __attribute__((aligned(16)));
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
        float p[16] __attribute__((aligned(16)));
        float l[16] __attribute__((aligned(16)));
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
                    load_f16(m, p_wld, p);
#ifdef __WIIU__
                    g3d_scale_cols_inplace_ps(p, sx, sy, sz);
                    store_f16(m, c_wld, p);
#else
                    for (uint32_t r = 0u; r < 4u; r++) {
                        m_stf32(m, c_wld + 0x00u + (r << 2), p[0u  + r] * sx);
                        m_stf32(m, c_wld + 0x10u + (r << 2), p[4u  + r] * sy);
                        m_stf32(m, c_wld + 0x20u + (r << 2), p[8u  + r] * sz);
                        m_stf32(m, c_wld + 0x30u + (r << 2), p[12u + r]);
                    }
#endif
                }
            } else if ((~pf2 & 0x03000000u) == 0u) {
                load_f16(m, p_wld, p);
                load_f16(m, c_loc + 0x20u, l);
                g3d_affine_mul_4x4(m, c_wld, p, l);
            } else if ((cf & 0x00800000u) == 0u) {
                float sx = m_ldf32(m, p_loc + 0x10u);
                float sy = m_ldf32(m, p_loc + 0x14u);
                float sz = m_ldf32(m, p_loc + 0x18u);
                load_f16(m, p_wld, p);
#ifdef __WIIU__
                g3d_scale_cols_inplace_ps(p, sx, sy, sz);
#else
                for (uint32_t r = 0u; r < 4u; r++) {
                    p[0u + r] *= sx;
                    p[4u + r] *= sy;
                    p[8u + r] *= sz;
                }
#endif
                load_f16(m, c_loc + 0x20u, l);
                g3d_affine_mul_4x4(m, c_wld, p, l);
            } else {
                // Segment scale compensate: scale child local translation by parent scale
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
#ifdef __WIIU__
            float wm[16] __attribute__((aligned(16)));
            const uint8_t *wsrc = m + wld;
            t3_u32a *wu = (t3_u32a *)wm;
            for (uint32_t j = 0u; j < 12u; j++) wu[j] = le_ld32(wsrc + (j << 2));
            g3d_scale_cols_inplace_ps(wm, sx, sy, sz);
            uint8_t *wdst = m + wld;
            for (uint32_t j = 0u; j < 12u; j++) le_st32(wdst + (j << 2), wu[j]);
#else
            for (uint32_t r = 0u; r < 4u; r++) {
                m_stf32(m, wld + 0x00u + (r << 2), m_ldf32(m, wld + 0x00u + (r << 2)) * sx);
                m_stf32(m, wld + 0x10u + (r << 2), m_ldf32(m, wld + 0x10u + (r << 2)) * sy);
                m_stf32(m, wld + 0x20u + (r << 2), m_ldf32(m, wld + 0x20u + (r << 2)) * sz);
            }
#endif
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

#ifdef __WIIU__
    float __attribute__((aligned(16))) poly_c[22] = {
        s_c0, s_c0, s_c1, s_c1, s_c2, s_c2, s_c3, s_c3, s_c4, s_c4,
        c_c0, c_c0, c_c1, c_c1, c_c2, c_c2, c_c3, c_c3, c_c4, c_c4,
        1.0f, 1.0f
    };
#endif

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
#ifdef __WIIU__
        float __attribute__((aligned(16))) ang[4];
        float __attribute__((aligned(16))) r2_v[4];
        float __attribute__((aligned(16))) sgn_v[4];
        float __attribute__((aligned(16))) sn[4];
        float __attribute__((aligned(16))) cs[4];
        {
            t3_u32a *au = (t3_u32a *)ang;
            const uint8_t *asrc = m + src + 0x20u;
            au[0] = le_ld32(asrc + 0u);
            au[1] = le_ld32(asrc + 4u);
            au[2] = le_ld32(asrc + 8u);
            au[3] = 0u;
        }
        for (uint32_t k = 0u; k < 3u; k++) {
            float a  = ang[k];
            float t  = a * c_inv2pi;
            float h  = (t >= 0.0f) ? 0.5f : -0.5f;
            float n  = (float)arm_fcvtzs_f32(t + h);
            float r  = fmaf(-n, c_2pi, a);
            int   gt = (r > c_halfpi);
            float r1 = gt ? (c_pi - r) : r;
            int   lt = (neg_hpi > r1);
            r2_v[k]  = lt ? (neg_pi - r1) : r1;
            sgn_v[k] = (gt || lt) ? -1.0f : 1.0f;
        }
        r2_v[3]  = 0.0f;
        sgn_v[3] = 1.0f;
        {
            double rA, rB, sqA, sqB, pA, pB, c0, c1, c2, c3, c4, v1;
            __asm__ volatile(
                "psq_l   %[rA],  0(%[rp]), 0, 0\n\t"
                "psq_l   %[rB],  8(%[rp]), 0, 0\n\t"
                "ps_mul  %[sqA], %[rA], %[rA]\n\t"
                "ps_mul  %[sqB], %[rB], %[rB]\n\t"
                "psq_l   %[c0],  0(%[cp]), 0, 0\n\t"
                "psq_l   %[c1],  8(%[cp]), 0, 0\n\t"
                "psq_l   %[c2], 16(%[cp]), 0, 0\n\t"
                "psq_l   %[c3], 24(%[cp]), 0, 0\n\t"
                "psq_l   %[c4], 32(%[cp]), 0, 0\n\t"
                "psq_l   %[v1], 80(%[cp]), 0, 0\n\t"
                // Interleaved 3-angle sin Horner FMA
                "ps_madd %[pA], %[sqA], %[c0], %[c1]\n\t"
                "ps_madd %[pB], %[sqB], %[c0], %[c1]\n\t"
                "ps_madd %[pA], %[sqA], %[pA], %[c2]\n\t"
                "ps_madd %[pB], %[sqB], %[pB], %[c2]\n\t"
                "ps_madd %[pA], %[sqA], %[pA], %[c3]\n\t"
                "ps_madd %[pB], %[sqB], %[pB], %[c3]\n\t"
                "ps_madd %[pA], %[sqA], %[pA], %[c4]\n\t"
                "ps_madd %[pB], %[sqB], %[pB], %[c4]\n\t"
                "ps_madd %[pA], %[sqA], %[pA], %[v1]\n\t"
                "ps_madd %[pB], %[sqB], %[pB], %[v1]\n\t"
                "ps_mul  %[pA], %[rA],  %[pA]\n\t"
                "ps_mul  %[pB], %[rB],  %[pB]\n\t"
                "psq_st  %[pA],  0(%[snp]), 0, 0\n\t"
                "psq_st  %[pB],  8(%[snp]), 0, 0\n\t"
                // Interleaved 3-angle cos Horner FMA
                "psq_l   %[rA],  0(%[gp]), 0, 0\n\t"
                "psq_l   %[rB],  8(%[gp]), 0, 0\n\t"
                "psq_l   %[c0], 40(%[cp]), 0, 0\n\t"
                "psq_l   %[c1], 48(%[cp]), 0, 0\n\t"
                "psq_l   %[c2], 56(%[cp]), 0, 0\n\t"
                "psq_l   %[c3], 64(%[cp]), 0, 0\n\t"
                "psq_l   %[c4], 72(%[cp]), 0, 0\n\t"
                "ps_madd %[pA], %[sqA], %[c0], %[c1]\n\t"
                "ps_madd %[pB], %[sqB], %[c0], %[c1]\n\t"
                "ps_madd %[pA], %[sqA], %[pA], %[c2]\n\t"
                "ps_madd %[pB], %[sqB], %[pB], %[c2]\n\t"
                "ps_madd %[pA], %[sqA], %[pA], %[c3]\n\t"
                "ps_madd %[pB], %[sqB], %[pB], %[c3]\n\t"
                "ps_madd %[pA], %[sqA], %[pA], %[c4]\n\t"
                "ps_madd %[pB], %[sqB], %[pB], %[c4]\n\t"
                "ps_madd %[pA], %[sqA], %[pA], %[v1]\n\t"
                "ps_madd %[pB], %[sqB], %[pB], %[v1]\n\t"
                "ps_mul  %[pA], %[rA],  %[pA]\n\t"
                "ps_mul  %[pB], %[rB],  %[pB]\n\t"
                "psq_st  %[pA],  0(%[csp]), 0, 0\n\t"
                "psq_st  %[pB],  8(%[csp]), 0, 0\n\t"
                : [rA] "=&f"(rA), [rB] "=&f"(rB), [sqA] "=&f"(sqA), [sqB] "=&f"(sqB),
                  [pA] "=&f"(pA), [pB] "=&f"(pB), [c0] "=&f"(c0), [c1] "=&f"(c1),
                  [c2] "=&f"(c2), [c3] "=&f"(c3), [c4] "=&f"(c4), [v1] "=&f"(v1),
                  "=m"(sn), "=m"(cs)
                : [rp] "b"(r2_v), [gp] "b"(sgn_v), [cp] "b"(poly_c),
                  [snp] "b"(sn), [csp] "b"(cs),
                  "m"(r2_v), "m"(sgn_v), "m"(poly_c)
            );
        }

        float sx = sn[0], sy = sn[1], sz = sn[2];
        float cx = cs[0], cy = cs[1], cz = cs[2];

        float __attribute__((aligned(16))) mat[12];
        static const float __attribute__((aligned(8))) k_n1_p1[2] = { -1.0f,  1.0f };
        static const float __attribute__((aligned(8))) k_p1_n1[2] = {  1.0f, -1.0f };
        float __attribute__((aligned(8))) czsz[2] = { cz, sz };
        {
            double v_czsz, v_szcz, v11, t0, t1, sgn1, sgn2;
            __asm__ volatile(
                "psq_l      %[v_czsz], 0(%[czp]), 0, 0\n\t"
                "ps_merge10 %[v_szcz], %[v_czsz], %[v_czsz]\n\t"
                "psq_l      %[sgn1],   0(%[np]), 0, 0\n\t"
                "psq_l      %[sgn2],   0(%[pn]), 0, 0\n\t"
                // Col 0 rows 0..1: (cz*cy, sz*cy)
                "ps_muls0   %[t0],     %[v_czsz], %[cy]\n\t"
                "psq_st     %[t0],     0(%[mp]), 0, 0\n\t"
                // v11 rows 0..1: (cz*sy, sz*sy)
                "ps_muls0   %[v11],    %[v_czsz], %[sy]\n\t"
                // Col 1 rows 0..1: ((sz*cx)*(-1), (cz*cx)*1) + v11*sx
                "ps_muls0   %[t0],     %[v_szcz], %[cx]\n\t"
                "ps_mul     %[t0],     %[t0],     %[sgn1]\n\t"
                "ps_muls0   %[t1],     %[v11],    %[sx]\n\t"
                "ps_add     %[t0],     %[t0],     %[t1]\n\t"
                "psq_st     %[t0],     16(%[mp]), 0, 0\n\t"
                // Col 2 rows 0..1: ((sz*sx)*1, (cz*sx)*(-1)) + v11*cx
                "ps_muls0   %[t0],     %[v_szcz], %[sx]\n\t"
                "ps_mul     %[t0],     %[t0],     %[sgn2]\n\t"
                "ps_muls0   %[t1],     %[v11],    %[cx]\n\t"
                "ps_add     %[t0],     %[t0],     %[t1]\n\t"
                "psq_st     %[t0],     32(%[mp]), 0, 0\n\t"
                : [v_czsz] "=&f"(v_czsz), [v_szcz] "=&f"(v_szcz), [v11] "=&f"(v11),
                  [t0] "=&f"(t0), [t1] "=&f"(t1), [sgn1] "=&f"(sgn1), [sgn2] "=&f"(sgn2),
                  "=m"(mat)
                : [czp] "b"(czsz), [np] "b"(k_n1_p1), [pn] "b"(k_p1_n1), [mp] "b"(mat),
                  [sx] "f"(sx), [sy] "f"(sy), [cx] "f"(cx), [cy] "f"(cy),
                  "m"(czsz), "m"(k_n1_p1), "m"(k_p1_n1)
            );
        }
        float v11_2 = cy * 1.0f;
        float v11_3 = 0.0f * 0.0f;
        mat[2]  = sy * (-1.0f);
        mat[3]  = 0.0f * 0.0f;
        mat[6]  = ((0.0f * cx) * 0.0f) + (v11_2 * sx);
        mat[7]  = ((0.0f * cx) * 0.0f) + (v11_3 * sx);
        mat[10] = ((0.0f * sx) * 0.0f) + (v11_2 * cx);
        mat[11] = ((0.0f * sx) * 0.0f) + (v11_3 * cx);
        {
            uint8_t *mdst = m + dst + 0x20u;
            const t3_u32a *mu = (const t3_u32a *)mat;
            for (uint32_t j = 0u; j < 12u; j++) {
                le_st32(mdst + (j << 2), mu[j]);
            }
        }
#else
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
#endif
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

#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q14 Rank 5 Win #1: Mathematically lossless view-frustum side-plane AABB projection for
// provably flat, horizontal, unscaled, axis-aligned Level-0 10x10x1 FieldUnit tiles (hx=5.0,
// hy=0.5, hz=5.0, spr in [6.8, 7.20]). Transforms each of the 4 view-space side plane normals
// (fr+0x104..0x140) back into curved-world space via R^T (fr+0x00..0x28) and projects onto the
// curved tile's local Jacobian basis (e_x=(1,0,0), e_y=(0,ey_y,ey_z), e_z=(0,ez_y,ez_z)):
//   eff_r = 5.0f * (|nx| + |nz|) + 0.5f * |ny| + 0.25f  (capped <= rad).
// +0.25f margin exceeds max cylinder sagitta (~0.05u) by >4x -> ZERO mathematically visible tile
// is EVER culled (100% strictly off-screen edge slivers only!). Near/far stay exact sphere test.
static inline uint32_t helper_01047660_flat_tile(const uint8_t *m, uint32_t fr,
                                                 float px, float py, float pz, float rad,
                                                 float ey_y, float ey_z,
                                                 float ez_y, float ez_z) {
    float r20 = m_ldf32(m, fr + 0x20u);
    float r21 = m_ldf32(m, fr + 0x24u);
    float r22 = m_ldf32(m, fr + 0x28u);
    float z = m_ldf32(m, fr + 0x2cu) + (((r20 * px) + (r21 * py)) + (r22 * pz));
    float nz = -z;
    if ((m_ldf32(m, fr + 0xe0u) - rad) > nz) return 0u;
    if (m_ldf32(m, fr + 0xe4u) < (nz - rad)) return 0u;

    float r00 = m_ldf32(m, fr + 0x00u);
    float r01 = m_ldf32(m, fr + 0x04u);
    float r02 = m_ldf32(m, fr + 0x08u);
    float r10 = m_ldf32(m, fr + 0x10u);
    float r11 = m_ldf32(m, fr + 0x14u);
    float r12 = m_ldf32(m, fr + 0x18u);
    float x = m_ldf32(m, fr + 0x0cu) + (((px * r00) + (py * r01)) + (pz * r02));
    float y = m_ldf32(m, fr + 0x1cu) + (((px * r10) + (py * r11)) + (pz * r12));

    for (uint32_t k = 0u; k < 4u; k++) {
        float vnx = m_ldf32(m, fr + 0x104u + k * 12u);
        float vny = m_ldf32(m, fr + 0x108u + k * 12u);
        float vnz = m_ldf32(m, fr + 0x10cu + k * 12u);
        float d   = (((x * vnx) + (y * vny)) + (z * vnz)) -
                    m_ldf32(m, fr + 0x134u + (k << 2));
        if (!(d < rad)) return 0u;
        if (d > 0.0f) {
            float wnx  = (r00 * vnx) + (r10 * vny) + (r20 * vnz);
            float wny  = (r01 * vnx) + (r11 * vny) + (r21 * vnz);
            float wnz  = (r02 * vnx) + (r12 * vny) + (r22 * vnz);
            float nx   = wnx;
            float ny   = (wny * ey_y) + (wnz * ey_z);
            float nz_p = (wny * ez_y) + (wnz * ez_z);
            float eff_r = 5.0f * (fabsf(nx) + fabsf(nz_p)) + 0.5f * fabsf(ny) + 0.25f;
            if (!isfinite(eff_r) || eff_r > rad) eff_r = rad;
            if (!(d < eff_r)) return 0u;
        }
    }
    return 1u;
}
#endif

// 0x0173ca00: horizon/curve plane-sphere visibility test
__attribute__((noinline))
static uint32_t helper_0173ca00(const uint8_t *m, uint32_t obj,
                                float sx, float sy, float sz, float sr) {
    if (__builtin_expect(obj == 0u, 0)) return 1u;
    if (!(m_ldf32(m, obj + 0x3cu) > 0.0f)) return 1u;
    if (!(sz < m_ldf32(m, obj + 0x58u))) return 1u;
    float d = (((m_ldf32(m, obj + 0x60u) * sx) + (m_ldf32(m, obj + 0x64u) * sy)) +
               (sz * m_ldf32(m, obj + 0x68u))) - m_ldf32(m, obj + 0x6cu);
    if (!(d < 0.0f)) return 1u;
    if (!(sr < -d)) return 1u;
    return 0u;
}

#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q10 D10-1: Mathematically lossless horizon-plane visibility test for provably flat,
// horizontal, unscaled, axis-aligned Level-0 10x10x1 FldUnitBase tiles (hx=5.0, hy=0.5, hz=5.0).
// Replaces the oversized 7.071u sphere diagonal with the exact projected AABB half-extent
// 5.0f * (|nx| + |nz|) + 0.5f * |ny| + 0.25f (strictly positive safety margin across all ACNH
// curve radii & pitches; capped <= sr so it can never expand visibility beyond helper_0173ca00).
static inline uint32_t helper_0173ca00_flat_tile(const uint8_t *m, uint32_t obj,
                                                 float sx, float sy, float sz, float sr) {
    if (__builtin_expect(obj == 0u, 0)) return 1u;
    if (!(m_ldf32(m, obj + 0x3cu) > 0.0f)) return 1u;
    if (!(sz < m_ldf32(m, obj + 0x58u))) return 1u;
    float nx = m_ldf32(m, obj + 0x60u);
    float ny = m_ldf32(m, obj + 0x64u);
    float nz = m_ldf32(m, obj + 0x68u);
    float d  = (((nx * sx) + (ny * sy)) + (sz * nz)) - m_ldf32(m, obj + 0x6cu);
    if (!(d < 0.0f)) return 1u;
    float ext = 5.0f * (fabsf(nx) + fabsf(nz)) + 0.5f * fabsf(ny) + 0.25f;
    if (!isfinite(ext) || ext > sr) ext = sr;
    if (!(ext < -d)) return 1u;
    return 0u;
}
#endif

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_INLINE_TEST)
static inline uint32_t t3_f32_bits(float v) {
    uint32_t u;
    memcpy(&u, &v, 4);
    return u;
}

static inline uint32_t t3_curv_core_idx3(void) {
#if !defined(GAME_HOT_HLE_STANDALONE) && defined(__WIIU__)
    return t3_core_idx3();
#else
    return 0u;
#endif
}

// Wave W.8.2: Per-core (32B cacheline-aligned, zero false sharing, zero locks) 3-tier
// 100% 0-ULP bit-exact curved-world cache for 0x0173ca90:
//   - Slots 0..2: 0x0166cf30 indexed by guaranteed-unique lock-free core_idx (w20 < 3 ? w20 : 0)
//   - Slots 3..5: 0x01761420 indexed by 3 + physical core t3_curv_core_idx3()
//   Tier 1 (s0_bits):                 caches r_cyl = d2/((double)s0*d12), neg_r_cyl = -r_cyl, s4 = s0*s1
//   Tier 2 (spz,s2,s0,blend bits):    caches cosf(ang), sinf(ang), inv_b, s1_z, blend*cs/sn, axes_base_mode
//   Tier 3 (2-slot spy_bits):         caches (cy, cz) & optional flat-tile tangent basis (ez_y, ez_z)
//                                     with 2 slots to avoid B2 (y=0.0) <-> B3 (y=+0.05) row ping-pong!
typedef struct __attribute__((aligned(32))) T3CurvRowCache {
#ifdef GAME_HOT_HLE_STANDALONE
    const uint8_t *mem_base;
#endif
    uint32_t s0_bits;
    uint8_t  r_valid;
    uint8_t  row_valid;
    uint8_t  axes_base_mode; // 0 = false, 1 = identity (blend == 0), 2 = curved (needs y_scale)
    uint8_t  spy_rr;
    double   r_cyl;
    double   neg_r_cyl;
    float    s4;
    uint32_t spz_bits;
    uint32_t s2_bits;
    uint32_t blend_bits;
    float    cs;
    float    sn;
    float    inv_b;
    float    s1_z;
    float    blend_cs;
    float    blend_sn;
    float    neg_blend_sn;
    float    ey_y_val;
    uint32_t spy_bits[2];
    float    s13[2];
    float    cy[2];
    float    cz[2];
    float    ez_y[2];
    float    ez_z[2];
    uint8_t  full_valid[2];
    uint8_t  axes_valid[2];
} T3CurvRowCache;

static T3CurvRowCache s_t3_curv_cache[6] __attribute__((aligned(32)));

static __attribute__((noinline)) void helper_0173ca90_row_miss(
        const uint8_t *m, T3CurvRowCache *e,
        float s9, float s2, float s0, float blend,
        uint32_t spz_bits, uint32_t s2_bits, uint32_t s0_bits, uint32_t blend_bits) {
    double r_cyl, neg_r_cyl;
    float  s4;
    bool   update_r = false;
    if (__builtin_expect(e->r_valid != 0u && s0_bits == e->s0_bits, 1)) {
        r_cyl     = e->r_cyl;
        neg_r_cyl = e->neg_r_cyl;
        s4        = e->s4;
    } else {
        float  s1  = m_ldf32(m, 0x039d5eccu); // pi / 180
        double d12 = m_ldf64(m, 0x039d4fa8u); // 2 * pi (f64)
        double d2  = m_ldf64(m, 0x039d4eb0u); // 57600.0
        double d6  = m_ldf64(m, 0x039d50b0u); // -57600.0
        double den = (double)s0 * d12;
        r_cyl      = d2 / den;
        // Fix 1a: IEEE-754 (-d2)/den == -(d2/den) is 0-ULP bit-exact (eliminates duplicate 64-bit fdiv!)
        neg_r_cyl  = (__builtin_expect(d6 == -d2, 1)) ? -r_cyl : (d6 / den);
        s4         = s0 * s1;
        update_r   = true;
    }

    float s3     = m_ldf32(m, 0x039d5bb4u); // 160.0f
    float s2_div = (s9 + s2) / s3;
    float ang    = s4 * s2_div;
    float cs     = cosf(ang);
    if (cs == 0.0f) {
        cs = m_ldf32(m, 0x039d6404u); // 0.001f
    }
    float sn    = sinf(ang);
    float inv_b = 1.0f - blend;
    float s1_z  = s9 * inv_b;

    float blend_cs     = blend * cs;
    float blend_sn     = blend * sn;
    float neg_blend_sn = (-blend) * sn;
    float ey_y_val     = blend_cs + inv_b;

    uint8_t axes_base_mode;
    if (blend == 0.0f) {
        axes_base_mode = 1u;
    } else if (isfinite(blend) && isfinite(cs) && isfinite(sn) &&
               isfinite(r_cyl) && r_cyl > 60.0 &&
               blend > 0.0f && blend <= 1.0f) {
        axes_base_mode = 2u;
    } else {
        axes_base_mode = 0u;
    }

    e->row_valid = 0u;
    __asm__ __volatile__("" ::: "memory");
    if (__builtin_expect(update_r, 0)) {
        e->r_valid   = 0u;
        __asm__ __volatile__("" ::: "memory");
        e->s0_bits   = s0_bits;
        e->r_cyl     = r_cyl;
        e->neg_r_cyl = neg_r_cyl;
        e->s4        = s4;
        __asm__ __volatile__("" ::: "memory");
        e->r_valid   = 1u;
    }
    e->spz_bits       = spz_bits;
    e->s2_bits        = s2_bits;
    e->blend_bits     = blend_bits;
    e->cs             = cs;
    e->sn             = sn;
    e->inv_b          = inv_b;
    e->s1_z           = s1_z;
    e->blend_cs       = blend_cs;
    e->blend_sn       = blend_sn;
    e->neg_blend_sn   = neg_blend_sn;
    e->ey_y_val       = ey_y_val;
    e->axes_base_mode = axes_base_mode;
    e->full_valid[0]  = 0u;
    e->full_valid[1]  = 0u;
    e->axes_valid[0]  = 0u;
    e->axes_valid[1]  = 0u;
    e->spy_rr         = 0u;
    __asm__ __volatile__("" ::: "memory");
    e->row_valid      = 1u;
}

// 0x0173ca90 inlined with per-core 3-tier 0-ULP row cache & single r_cyl fdiv
// Optional out_ey/ez params return the exact curved-world Y/Z tangent basis (e_y, e_z) with zero extra trig.
static inline void helper_0173ca90_inline_ex(const uint8_t *m, uint32_t curv_slot,
                                             float s8, float s10, float s9,
                                             float *out_x, float *out_y, float *out_z,
                                             float *out_ey_y, float *out_ey_z,
                                             float *out_ez_y, float *out_ez_z,
                                             bool *out_axes_ok) {
    uint32_t x19 = m_ldp32(m, 0x042d0780u);
    uint32_t x8  = m_ldp32(m, m_ldp32(m, x19) + 0x78u);
    float ey_y = 1.0f, ey_z = 0.0f;
    float ez_y = 0.0f, ez_z = 1.0f;
    bool  axes_ok = true;
    if (x8 != 0u) {
        float s2    = m_ldf32(m, x8 + 0x38u);
        float blend = m_ldf32(m, x8 + 0x3cu);
        float s0    = m_ldf32(m, x8 + 0x40u);

        uint32_t spz_bits   = t3_f32_bits(s9);
        uint32_t spy_bits   = t3_f32_bits(s10);
        uint32_t s2_bits    = t3_f32_bits(s2);
        uint32_t blend_bits = t3_f32_bits(blend);
        uint32_t s0_bits    = t3_f32_bits(s0);

        T3CurvRowCache *e = &s_t3_curv_cache[curv_slot];
#ifdef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect(e->mem_base != m, 0)) {
            e->r_valid   = 0u;
            e->row_valid = 0u;
            e->mem_base  = m;
        }
#endif
        if (__builtin_expect(
                e->row_valid == 0u ||
                (((spz_bits ^ e->spz_bits) |
                  (s0_bits  ^ e->s0_bits)  |
                  (s2_bits  ^ e->s2_bits)  |
                  (blend_bits ^ e->blend_bits)) != 0u), 0)) {
            helper_0173ca90_row_miss(m, e, s9, s2, s0, blend,
                                     spz_bits, s2_bits, s0_bits, blend_bits);
        }

        uint32_t si;
        if (__builtin_expect(e->full_valid[0] != 0u && spy_bits == e->spy_bits[0], 1)) {
            si = 0u;
        } else if (__builtin_expect(e->full_valid[1] != 0u && spy_bits == e->spy_bits[1], 1)) {
            si = 1u;
        } else {
            si = e->spy_rr & 1u;
            e->spy_rr = (uint8_t)(si ^ 1u);
            float  s13 = (float)(e->r_cyl + (double)s10);
            float  s14 = e->cs * s13;
            float  s5  = s10 * e->inv_b;
            double d3  = (double)s14 + e->neg_r_cyl;
            e->spy_bits[si]   = spy_bits;
            e->s13[si]        = s13;
            e->cz[si]         = ((e->sn * s13) * blend) + e->s1_z;
            e->cy[si]         = (float)((d3 * (double)blend) + (double)s5);
            e->full_valid[si] = 1u;
            e->axes_valid[si] = 0u;
        }

        s9  = e->cz[si];
        s10 = e->cy[si];

        if (out_axes_ok != NULL) {
            uint8_t mode = e->axes_base_mode;
            if (mode == 2u) {
                ey_y = e->ey_y_val;
                ey_z = e->blend_sn;
                if (__builtin_expect(e->axes_valid[si] != 0u, 1)) {
                    ez_y = e->ez_y[si];
                    ez_z = e->ez_z[si];
                } else {
                    float y_scale = (float)((double)e->s13[si] / e->r_cyl);
                    if (!isfinite(y_scale) || y_scale < 1.0f) y_scale = 1.0f;
                    ez_y = e->neg_blend_sn * y_scale;
                    ez_z = (e->blend_cs * y_scale) + e->inv_b;
                    e->ez_y[si]       = ez_y;
                    e->ez_z[si]       = ez_z;
                    e->axes_valid[si] = 1u;
                }
            } else if (mode == 0u) {
                axes_ok = false;
            }
        }
    }
    *out_x = s8;
    *out_y = s10;
    *out_z = s9;
    if (out_axes_ok != NULL) {
        *out_ey_y    = ey_y;
        *out_ey_z    = ey_z;
        *out_ez_y    = ez_y;
        *out_ez_z    = ez_z;
        *out_axes_ok = axes_ok;
    }
}

static inline void helper_0173ca90_inline(const uint8_t *m, uint32_t curv_slot,
                                          float s8, float s10, float s9,
                                          float *out_x, float *out_y, float *out_z) {
    helper_0173ca90_inline_ex(m, curv_slot, s8, s10, s9, out_x, out_y, out_z,
                              NULL, NULL, NULL, NULL, NULL);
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
    // Wave W5.10: Never alias element 0 on slot overflow (double-pushing element 0 creates a
    // permanent OffsetList cycle locking Core 1 Opaque & Core 2 DepthShadow at 100% PPC spin!).
    if (arr_ptr64 == 0ull || idx >= arr_cap) return 1;
    uint64_t x27_64 = arr_ptr64 + (uint64_t)((int64_t)(int32_t)idx * 0x38LL);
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

#ifndef GAME_HOT_HLE_STANDALONE
        int pool_cached = nvn_pool_is_cpu_cached(c->mem, (uint32_t)mem_pool);
        if (__builtin_expect(pool_cached < 0, 0)) {
            c->x[0] = mem_pool;
            T3_CALL_NVN(c, 0x04317b00u, nvnMemoryPoolGetFlags);
            pool_cached = ((c->x[0] & 4ull) != 0ull) ? 1 : 0;
        }
        if (__builtin_expect(pool_cached != 0, 0)) {
            c->x[0] = mem_pool;
            c->x[1] = (uint64_t)pool_off;
            c->x[2] = (uint64_t)blk_sz2;
            T3_CALL_NVN(c, 0x04317fc8u, nvnMemoryPoolFlushMappedRange);
        }
#else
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
#endif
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
    uint64_t hi = (g_guest_arena_size > 0u &&
                   (uint64_t)GUEST_LO + (uint64_t)g_guest_arena_size < (uint64_t)GUEST_HI)
                      ? ((uint64_t)GUEST_LO + (uint64_t)g_guest_arena_size)
                      : (uint64_t)GUEST_HI;
    uint64_t va64  = (uint64_t)va;
    uint64_t len64 = (uint64_t)len;
    return va64 >= (uint64_t)GUEST_LO && len64 <= hi && va64 <= hi - len64;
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
#ifndef GAME_HOT_HLE_STANDALONE
// Wave B2 L1: Exact verified shadow map resolution from agl::DepthShadow RT header:
//   - [elem + 0x380 + 0x68] = [elem + 0x3e8]: shadow RT width  (verified in 0x02a6df18)
//   - [elem + 0x380 + 0x88] = [elem + 0x408]: shadow RT height (verified in 0x02a6df28)
//   - [elem + 0x2f8]                        : resolution divisor (verified in 0x02aa24c0)
// Falls back to 384.0f if header is unpopulated; conservatively picks max(rw, rh) -> smaller texel_sz.
static inline float t3_shadow_map_res(const uint8_t *m, uint32_t elem) {
    if (!t3_shadow_va_ok(elem, 0x410u)) {
        return 384.0f;
    }
    int32_t raw_w = (int32_t)m_ld32(m, elem + 0x3e8u);
    int32_t raw_h = (int32_t)m_ld32(m, elem + 0x408u);
    int32_t div   = (int32_t)m_ld32(m, elem + 0x2f8u);
    if (div < 1 || div > 8) div = 1;
    int32_t rw  = (raw_w >= 64 && raw_w <= 4096) ? (raw_w / div) : 384;
    int32_t rh  = (raw_h >= 64 && raw_h <= 4096) ? (raw_h / div) : rw;
    int32_t res = (rw > rh) ? rw : rh;
    // Wii U GX2 caps physical DepthShadow D16 render targets at 768x768 (Wave V3.2) even though guest
    // Switch headers report 2048x2048; clamp to 768 so Wave B2 L1 computes true physical texels.
    if (res > 768) res = 768;
    return (float)((res >= 64) ? res : 768);
}
#endif

// Wave B2 L1 + Wave K Fix: Exact verified cascade world width for cascade `casc` (stride 0x5d0):
//   1. Stabilized CSM mode-2 frustum diagonal [casc + 0x124] when [casc + 0x5bc] != 0 && mode == 2.
//   2. Live directional pure-ortho P_light ([casc + 0x2a0] = 2/W_x, [casc + 0x2b4] = 2/W_y,
//      bottom row [casc + 0x2d0..0x2dc] == {0,0,0,1}) WITHOUT requiring [casc + 0x5bc] != 0
//      (Outdoor Island UniformMtx w2=1 leaves [casc + 0x5bc] == 0!).
//   3. Unconditional frustum diagonal [casc + 0x124] (written by hle_game_02aa8250 for all modes,
//      including Outdoor Island LiSPSM w2=0 where [casc + 0x5bc] == 0 and P_light is perspective!).
//   4. Exact opposing parallel slab planes in [casc + 0x43c]: for outward unit normals with
//      dot(n_a, n_b) < -0.99f (inside: n*p <= d), exact slab width is d_a + d_b.
// Returns 0.0f if width cannot be verified (conservatively prevents L1 culling).
static float t3_shadow_cascade_width(const uint8_t *m, uint32_t casc, int32_t nplanes) {
    if (m_ld8(m, casc + 0x5bcu) != 0u && m_ld32(m, casc + 0x68u) == 2u) {
        float diag = m_ldf32(m, casc + 0x124u);
        if (isfinite(diag) && diag > 1.0f && diag < 10000.0f) {
            return diag;
        }
    }
    if (m_ldf32(m, casc + 0x2dcu) == 1.0f &&
        m_ldf32(m, casc + 0x2d0u) == 0.0f &&
        m_ldf32(m, casc + 0x2d4u) == 0.0f &&
        m_ldf32(m, casc + 0x2d8u) == 0.0f) {
        float p00 = fabsf(m_ldf32(m, casc + 0x2a0u));
        float p11 = fabsf(m_ldf32(m, casc + 0x2b4u));
        if (isfinite(p00) && isfinite(p11) && p00 > 1e-5f && p11 > 1e-5f) {
            float wx = 2.0f / p00;
            float wy = 2.0f / p11;
            float w  = (wx < wy) ? wx : wy;
            if (isfinite(w) && w > 1.0f && w < 10000.0f) {
                return w;
            }
        }
    }
    {
        float diag = m_ldf32(m, casc + 0x124u);
        if (isfinite(diag) && diag > 1.0f && diag < 10000.0f) {
            return diag;
        }
    }
    int32_t np = (nplanes > 12) ? 12 : nplanes;
    uint32_t pbase = casc + 0x43cu;
    float best_w = 0.0f;
    for (int32_t a = 0; a < np; a++) {
        uint32_t pa = pbase + ((uint32_t)a << 4);
        float ax = m_ldf32(m, pa + 0u);
        float ay = m_ldf32(m, pa + 4u);
        float az = m_ldf32(m, pa + 8u);
        float ad = m_ldf32(m, pa + 12u);
        for (int32_t b = a + 1; b < np; b++) {
            uint32_t pb = pbase + ((uint32_t)b << 4);
            float dot = ((ax * m_ldf32(m, pb + 0u)) + (ay * m_ldf32(m, pb + 4u))) +
                        (az * m_ldf32(m, pb + 8u));
            if (dot < -0.99f) {
                float w = ad + m_ldf32(m, pb + 12u);
                if (isfinite(w) && w > 1.0f && w < 10000.0f &&
                    (best_w == 0.0f || w < best_w)) {
                    best_w = w;
                }
            }
        }
    }
    return best_w;
}

#ifdef GAME_HOT_HLE_T3_SHADOW_CASCADE_TEST
float game_hot_hle_t3_test_shadow_cascade_width(const uint8_t *m, uint32_t casc, int32_t nplanes) {
    return t3_shadow_cascade_width(m, casc, nplanes);
}
#endif

// Wave 24 + Wave B2 L1: Lossless union-of-cascades shadow frustum test for main-camera-visible objects,
// plus (under !GAME_HOT_HLE_STANDALONE & allow_small_cull=true from 0x01761420 ONLY) 30 Hz zero-twitch
// projected-texel small-caster culling on the 512x512 shadow map (hard-shielded spr < 5.5f so
// PlayerBody=5.827, FldUnit=7.071, Villagers/Trees/Houses>=8.0 are NEVER culled).
__attribute__((noinline))
static uint32_t helper_shadow_in_any_cascade(Cpu *c, uint32_t mgr_slot_va,
                                             float spx, float spy, float spz, float spr,
                                             bool allow_small_cull) {
    // Wave Q17: Short-circuit redundant DepthShadow cascade frustum tests when DepthShadow is cleanly OFF
    // (returns 0 ONLY for DepthShadow culling — Main Color visibility w25/w26 is 100% untouched!).
#ifndef GAME_HOT_HLE_STANDALONE
    const uint32_t pf = t3_perf_flags();
    if ((pf & ACNH_PF_CLEAN_SHD_OFF) != 0u) {
        return 0u;
    }
#else
    if (acnh_perf_depth_shadow_clean_off_active()) {
        return 0u;
    }
    (void)allow_small_cull;
#endif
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

#ifndef GAME_HOT_HLE_STANDALONE
    bool l1_active = allow_small_cull && (spr > 0.01f) && (spr < 5.5f) &&
                     ((pf & ACNH_PF_SHD_SMALL_CASTER) != 0u);
    float map_res  = l1_active ? t3_shadow_map_res(m, elem) : 384.0f;
    bool intersected_any = false;
#endif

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
#ifndef GAME_HOT_HLE_STANDALONE
            if (l1_active) {
                intersected_any = true;
                float casc_w = t3_shadow_cascade_width(m, casc, nplanes);
                if (acnh_perf_should_cull_shadow_texel(spr, casc_w, map_res, (uint32_t)ci)) {
                    continue; // Sub-texel in cascade ci; check remaining cascades before dropping
                }
            }
#endif
            return 1u; // Intersects active cascade ci with significant texel footprint -> keep shadow!
        }
    }
#ifndef GAME_HOT_HLE_STANDALONE
    if (intersected_any) {
        acnh_perf_note_shadow_l1_texel_culled();
    }
#endif
    return 0u; // Strictly outside EVERY active cascade (or sub-texel L1 small caster in all intersected cascades)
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
        helper_0173ca90_inline(m, 3u + t3_curv_core_idx3(), spx, spy, spz, &cx, &cy, &cz);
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
        if (main_in) {
            // Wave W-E #3: Run 4-FMUL horizon check (helper_0173ca00) BEFORE
            // acnh_perf_should_cull_small_prop_wf so behind-horizon WorldField props
            // skip the camera seqlock + sqrtf cleanly!
            uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d0780u));
            uint32_t hv  = helper_0173ca00(m, m_ldp32(m, mgr + 0x78u), cx, cy, cz, spr);
            w25 = hv;
            w27 = (int32_t)(hv & 1u);
#ifndef GAME_HOT_HLE_STANDALONE
            if ((hv & 1u) != 0u && acnh_perf_should_cull_small_prop_wf(m, x25, cx, cy, cz, spr)) {
                small_prop_culled = true;
            }
#endif
        } else {
            w25 = 0u;
            w27 = -1;
        }
        if (small_prop_culled) {
            // Already culled tiny distant prop: IMMEDIATELY drop shadow too (skip helper_shadow_cull
            // & 0x01761840 so zero phantom shadow draws are emitted!).
            w25 = 0u;
            w8_vis = 0u;
#ifndef GAME_HOT_HLE_STANDALONE
            acnh_perf_note_shadow_prop_culled();
#endif
        } else {
#ifndef GAME_HOT_HLE_STANDALONE
            const uint32_t pf = t3_perf_flags();
#endif
            uint32_t cond = w26 & ((w27 != 0) ? 1u : 0u);
            if (cond == 1u && (w25 & 1u) == 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
                // Upstream shadow-skip cull: DepthShadow::draw is skipped this frame, so drop
                // shadow-only behind-camera submissions (main_vis == 0) before helper_shadow_cull
                // & 0x01761840 — 100% ZERO visual diff!
                if ((pf & (ACNH_PF_SHADOW_SKIPPED | ACNH_PF_CLEAN_SHD_OFF)) != 0u ||
                    acnh_perf_should_cull_small_shadow(m, x25, cx, cy, cz, spr) ||
                    acnh_perf_should_cull_offscreen_shadow(m, x25, cx, cy, cz, spr)) {
                    w8_vis = 0u;
                } else
#endif
                w8_vis = helper_shadow_cull(c, m_ldp32(m, 0x042d0780u),
                                            spx, spy, spz, spr, cx, cy, cz, spr, w27);
#ifndef GAME_HOT_HLE_STANDALONE
                // Wave B2 L1: Also apply projected-texel small-caster cull to behind-cam props
                // (never FieldUnit terrain; spr < 5.5f shields Player/Villagers/Trees/Houses!).
                if ((w8_vis & 1u) != 0u && spr > 0.01f && spr < 5.5f &&
                    (pf & ACNH_PF_SHD_SMALL_CASTER) != 0u &&
                    helper_shadow_in_any_cascade(c, m_ldp32(m, 0x042d0780u), spx, spy, spz, spr, true) == 0u) {
                    w8_vis = 0u;
                }
#endif
            } else {
                w8_vis = w25;
#ifndef GAME_HOT_HLE_STANDALONE
                // Main-pass visible object on shadow-skipped frame, tiny distant flower/weed,
                // or Wave Q9 R1-D6 + Wave Q10 D10-2 far-horizon shadow cutoff (nz > 45u for
                // spr <= 8.5f, nz > 50u for spr <= 24.0f beyond C1 fade on 384x384):
                // drop shadow flag ONLY while keeping main-pass draw 100% visible!
                if ((w8_vis & 1u) != 0u &&
                    ((pf & (ACNH_PF_SHADOW_SKIPPED | ACNH_PF_CLEAN_SHD_OFF)) != 0u ||
                     (spr < 7.5f && acnh_perf_should_cull_small_shadow(m, x25, cx, cy, cz, spr)) ||
                     (spr <= 24.0f && acnh_perf_should_cull_far_horizon_shadow(m, x25, cx, cy, cz, spr)))) {
                    w8_vis = 0u;
                }
#endif
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_SHADOW_CASCADE_TEST)
                // Wave 24 + Wave B2 L1: Lossless union-of-cascades shadow frustum cull + projected-texel
                // small-caster cull (30 Hz, 0 twitch, spr < 5.5f) for main-visible non-terrain objects.
                // Clears shadow bit ONLY (keeps main-pass draw w25 100% untouched!).
                if ((w8_vis & 1u) != 0u &&
                    helper_shadow_in_any_cascade(c, m_ldp32(m, 0x042d0780u), spx, spy, spz, spr, true) == 0u) {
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

    uint32_t s8    = m_ldp32(m, m_ldp32(m, x21 + 8u) + 8u);
    uint32_t sub   = s8 + 0x158u;
    uint64_t fn_f0 = m_ld64(m, m_ldp32(m, sub) + 0xf0u);
    uint32_t param_ptr;
    // Wave W-E #3: Inline #1 [cpuprof/pc] leaf 0x01050110 (`add x0, x0, #0x24; ret`) — 0 guest_call!
    if (__builtin_expect(fn_f0 == 0x01050110ull, 1)) {
        param_ptr = sub + 0x24u;
        c->x[0]   = (uint64_t)param_ptr;
    } else {
        c->x[0] = (uint64_t)sub;
        guest_call(c, fn_f0);
        param_ptr = (uint32_t)c->x[0];
    }

    if (x23_64 == 0ull || m_ld8(m, param_ptr) == 0u) return;

    uint32_t x23 = (uint32_t)x23_64;
    uint32_t w26 = 1u;
    uint32_t w0_vis = 1u;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0xa0ull);

    if (x25_64 != 0ull) {
        uint32_t x25    = (uint32_t)x25_64;
        uint32_t sp_src = m_ldp32(m, m_ldp32(m, x23 + 0x18u) + 0x38u);
        float wy        = m_ldf32(m, x22 + 0x1cu);
        float local_y   = m_ldf32(m, sp_src + 0x4u);
        float spx = m_ldf32(m, x22 + 0x0cu) + m_ldf32(m, sp_src + 0x0u);
        float spy = wy + local_y;
        float spz = m_ldf32(m, x22 + 0x2cu) + m_ldf32(m, sp_src + 0x8u);
        float spr = m_ldf32(m, sp_src + 0xcu);

        uint32_t mgr_slot = m_ldp32(m, 0x042d0780u);
        uint32_t mgr      = m_ldp32(m, mgr_slot);
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_INLINE_TEST)
        // Wave W-E #3: Hoist pure 0-ULP AABB containment test (uncurved spx,spy,spz)
        // BEFORE helper_0173ca90_inline_ex (cosf/sinf) to skip trig on AABB-culled tiles!
        if (helper_017956e0(m, mgr, 0u, spx, spy, spz) == 0u) {
            w26 = 0u;
            w0_vis = 0u;
        } else {
            float cx, cy, cz;
            uint32_t curv_slot = (w20 < 3u) ? w20 : 0u;
#ifndef GAME_HOT_HLE_STANDALONE
            // Hoist provably flat, horizontal, unscaled, axis-aligned Level-0 FldUnitBase tile check
            // BEFORE helper_0173ca90_inline_ex so non-flat tiles skip tangent-basis y_scale fdiv!
            float m11 = m_ldf32(m, x22 + 0x14u);
            float m10 = m_ldf32(m, x22 + 0x10u);
            float m12 = m_ldf32(m, x22 + 0x18u);
            bool  is_flat_horiz = (m11 >= 0.999f && m11 <= 1.001f &&
                                   fabsf(m10) <= 0.001f && fabsf(m12) <= 0.001f);
            bool  is_flat_tile_base =
                is_flat_horiz &&
                wy >= -20.0f && wy <= 0.5f &&
                fabsf(local_y) <= 0.25f &&
                (fabsf(m_ldf32(m, x22 + 0x00u)) + fabsf(m_ldf32(m, x22 + 0x08u))) <= 1.005f &&
                (fabsf(m_ldf32(m, x22 + 0x20u)) + fabsf(m_ldf32(m, x22 + 0x28u))) <= 1.005f;
            float ey_y = 1.0f, ey_z = 0.0f, ez_y = 0.0f, ez_z = 1.0f;
            bool  axes_ok = false;
            bool  need_axes = (is_flat_tile_base && spr >= 6.8f && spr <= 7.20f);
            helper_0173ca90_inline_ex(m, curv_slot, spx, spy, spz, &cx, &cy, &cz,
                                      &ey_y, &ey_z, &ez_y, &ez_z,
                                      need_axes ? &axes_ok : NULL);
#else
            helper_0173ca90_inline(m, curv_slot, spx, spy, spz, &cx, &cy, &cz);
#endif
#else
        float cx, cy, cz;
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
        if (helper_017956e0(m, mgr, 0u, spx, spy, spz) == 0u) {
            w26 = 0u;
            w0_vis = 0u;
        } else {
#endif
#ifndef GAME_HOT_HLE_STANDALONE
            const uint32_t pf = t3_perf_flags();
#endif
            if (
#ifndef GAME_HOT_HLE_STANDALONE
                ((axes_ok && need_axes)
                    ? helper_01047660_flat_tile(m, x25, cx, cy, cz, spr, ey_y, ey_z, ez_y, ez_z)
                    : helper_01047660(m, x25, cx, cy, cz, spr)) == 0u
#else
                helper_01047660(m, x25, cx, cy, cz, spr) == 0u
#endif
            ) {
                w26 = 0u;
#ifndef GAME_HOT_HLE_STANDALONE
                // Upstream shadow-skip cull: skip helper_shadow_cull on skipped DepthShadow frames,
                // flat horizontal level-0 FieldUnit tiles, or down-sun/far off-screen casters.
                if ((pf & (ACNH_PF_SHADOW_SKIPPED | ACNH_PF_SHD_PREEVAL_SKIP | ACNH_PF_CLEAN_SHD_OFF)) != 0u ||
                    (m11 == 1.0f && m10 == 0.0f && m12 == 0.0f &&
                     acnh_perf_should_skip_flat_terrain_shadow(wy, local_y, spr, false, 0.0f)) ||
                    acnh_perf_should_cull_offscreen_shadow(m, x25, cx, cy, cz, spr)) {
                    w0_vis = 0u;
                } else
#endif
                w0_vis = helper_shadow_cull(c, mgr_slot, spx, spy, spz, spr, cx, cy, cz, spr, -1);
            } else {
                // Visual Fix #3: FieldUnitModelMgr only holds terrain FldUnit* and FldProcGrass* —
                // NEVER small-prop cull procedural grass in the main pass! Shadow-only culling stays intact below.
                uint32_t h_obj = m_ldp32(m, m_ldp32(m, mgr_slot) + 0x78u);
                uint32_t hv;
#ifndef GAME_HOT_HLE_STANDALONE
                // Wave Q10 D10-1: Test provably flat Level-0 FldUnitBase tiles against curved horizon
                // plane using exact projected AABB half-extent instead of 7.071f sphere diagonal!
                if (is_flat_tile_base && spr > 5.5f && spr <= 7.20f) {
                    hv = helper_0173ca00_flat_tile(m, h_obj, cx, cy, cz, spr);
                } else
#endif
                {
                    hv = helper_0173ca00(m, h_obj, cx, cy, cz, spr);
                }
                w26 = hv & 1u;
                w0_vis = hv;
#ifndef GAME_HOT_HLE_STANDALONE
                // Wave Q2 + Wave Q6 G1 + Wave Q10 D10-2: Provably flat horizontal level-0 FieldUnit
                // ground/beach/road/riverbed, recessed FldUnitRiver bank slabs, far/offscreen Level 1-3
                // flat plateau tiles, and far-horizon shadow-only casters (nz > 50u for spr <= 24.0f);
                // clear ONLY w0_vis (NEVER w26!).
                if ((w0_vis & 1u) != 0u) {
                    bool skip_shd = (pf & (ACNH_PF_SHADOW_SKIPPED | ACNH_PF_SHD_PREEVAL_SKIP |
                                           ACNH_PF_CLEAN_SHD_OFF)) != 0u;
                    if (!skip_shd &&
                        m11 == 1.0f && m10 == 0.0f && m12 == 0.0f) {
                        float flat_nz = (w26 != 0u && wy >= 14.5f)
                            ? -(m_ldf32(m, x25 + 0x2cu) +
                                (((m_ldf32(m, x25 + 0x20u) * cx) + (m_ldf32(m, x25 + 0x24u) * cy)) +
                                 (m_ldf32(m, x25 + 0x28u) * cz)))
                            : 0.0f;
                        skip_shd = acnh_perf_should_skip_flat_terrain_shadow(wy, local_y, spr, w26 != 0u, flat_nz);
                    }
                    if (!skip_shd && spr <= 24.0f) {
                        skip_shd = acnh_perf_should_cull_far_horizon_shadow(m, x25, cx, cy, cz, spr);
                    }
                    if (skip_shd) {
                        w0_vis = 0u;
                    }
                }
#endif
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_SHADOW_CASCADE_TEST)
                // Wave 24: Lossless union-of-cascades shadow frustum cull for main-visible FieldUnit meshes.
                // allow_small_cull=false: NEVER small-caster cull FieldUnit terrain/cliff/grass tiles!
                // Clears shadow bit ONLY when strictly outside EVERY active DepthShadow cascade
                // (keeps main-pass draw w26 100% untouched!).
                if ((w0_vis & 1u) != 0u &&
                    helper_shadow_in_any_cascade(c, mgr_slot, spx, spy, spz, spr, false) == 0u) {
                    w0_vis = 0u;
                }
#endif
                // Notice: if hv&1 != 0, w28 != 0 and tbnz w0,#0 jumps to 0x166d050 directly;
                // if hv&1 == 0, w28 == 0 so it ALSO jumps to 0x166d050!
            }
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

// Fast-path helpers for 0x0152d260 standard ItemLayer grid vtable slots (0-ULP bit-exact):
//   - x21->vtable[+0x00]: 0x015222c0 (SaveMain grid thunk -> 0x01566770/790/7b0/7d0)
//   - obj->vtable[+0x18]: constant grid width  (0x40/0x60/0x14/0xe0/0x70/0x30)
//   - obj->vtable[+0x20]: constant grid height (0x40/0x60/0x14/0xc0/0x60/0x30)
//   - obj->vtable[+0x28](obj, 0, 0): returns *(uint64_t*)(obj + 0x10)
static inline uint32_t t3_item_layer_get_grid(Cpu *c, uint32_t x21) {
    const uint8_t *m = c->mem;
    uint64_t vfn0 = m_ld64(m, m_ldp32(m, x21));
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(vfn0 == 0x015222c0ull, 1)) {
        uint64_t fn = m_ld64(m, x21 + 8u);
        if (fn == 0ull) {
            return 0u;
        }
        uint32_t off = 0u;
        if (fn == 0x01566770ull) {
            off = 0x157658u;
        } else if (fn == 0x01566790ull) {
            off = 0x1576c8u;
        } else if (fn == 0x015667b0ull) {
            off = 0x17c418u;
        } else if (fn == 0x015667d0ull) {
            off = 0x17c5a0u;
        }
        if (off != 0u) {
            uint32_t save_mgr = m_ldp32(m, m_ldp32(m, 0x042d3d78u));
            if (save_mgr == 0u) {
                return off;
            }
            if (__builtin_expect((m_ld8(m, save_mgr + 0x26b2bu) & 1u) == 0u, 1)) {
                uint64_t p    = m_ld64(m, save_mgr + 0xc0u);
                uint64_t base = (p == 0ull) ? 0ull : (p + 0x70ull);
                return (uint32_t)(base + (uint64_t)off);
            }
        }
        c->x[0] = fn;
        guest_call(c, fn);
        return (uint32_t)c->x[0];
    }
#endif
    c->x[0] = (uint64_t)x21;
    guest_call(c, vfn0);
    return (uint32_t)c->x[0];
}

static inline uint32_t t3_item_grid_width(Cpu *c, uint32_t obj) {
    uint64_t fn = m_ld64(c->mem, m_ldp32(c->mem, obj) + 0x18u);
    switch ((uint32_t)fn) {
        case 0x01f36af0u: return 0xe0u;
        case 0x01520230u: return 0x40u;
        case 0x01523f80u: return 0x60u;
        case 0x01525900u: return 0x14u;
        case 0x01521420u: return 0x70u;
        case 0x01524960u: return 0x30u;
        case 0x01f36c50u: return 0x70u;
        default:
            c->x[0] = (uint64_t)obj;
            guest_call(c, fn);
            return (uint32_t)c->x[0];
    }
}

static inline uint32_t t3_item_grid_height(Cpu *c, uint32_t obj) {
    uint64_t fn = m_ld64(c->mem, m_ldp32(c->mem, obj) + 0x20u);
    switch ((uint32_t)fn) {
        case 0x01f36b00u: return 0xc0u;
        case 0x01520240u: return 0x40u;
        case 0x01523f90u: return 0x60u;
        case 0x01525910u: return 0x14u;
        case 0x01521430u: return 0x60u;
        case 0x01524970u: return 0x30u;
        case 0x01f36c60u: return 0x60u;
        default:
            c->x[0] = (uint64_t)obj;
            guest_call(c, fn);
            return (uint32_t)c->x[0];
    }
}

static inline uint64_t t3_item_grid_offset00(Cpu *c, uint32_t obj) {
    const uint8_t *m = c->mem;
    uint64_t fn = m_ld64(m, m_ldp32(m, obj) + 0x28u);
    switch ((uint32_t)fn) {
        case 0x01f36b10u:
        case 0x01520250u:
        case 0x01523fa0u:
        case 0x01525920u:
        case 0x01521440u:
        case 0x01524980u:
        case 0x01f36c70u:
            return m_ld64(m, obj + 0x10u);
        default:
            c->x[0] = (uint64_t)obj;
            c->x[1] = 0ull;
            c->x[2] = 0ull;
            guest_call(c, fn);
            return c->x[0];
    }
}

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
    uint32_t r0  = t3_item_layer_get_grid(c, x21);
    if (w22 != t3_item_grid_width(c, r0)) { c->x[0] = 0ull; return; }

    w22 = m_ld32(m, x19 + 0xcu);
    uint32_t r1 = t3_item_layer_get_grid(c, x21);
    if (w22 != t3_item_grid_height(c, r1)) { c->x[0] = 0ull; return; }

    uint32_t dst_buf = m_ldp32(m, x19 + 0x18u);
    uint32_t obj     = t3_item_layer_get_grid(c, x21);

    // Inlined 0x01ee92a0(obj): lock
    uint32_t lp = m_ldp32(m, obj + 0x28u);
    if (lp) {
        uint64_t lq = m_ld64(m, lp);
        if (lq) {
            c->x[0] = lq;
            guest_call(c, m_ld64(m, m_ldp32(m, (uint32_t)lq)));
        }
    }

    int32_t  bw     = (int32_t)t3_item_grid_width(c, obj);
    int32_t  bh     = (int32_t)t3_item_grid_height(c, obj);
    uint64_t nbytes = (uint64_t)((int64_t)bw * (int64_t)bh) << 3;

    uint32_t src_buf = m_ldp32(m, obj + 8u) + (uint32_t)t3_item_grid_offset00(c, obj);
    if (nbytes != 0ull && dst_buf != src_buf) {
        // Cache-line (32-byte) diff-copy: bit-for-bit identical to memcpy(dst_buf, src_buf, nbytes)
        // for both single- and double-buffered (f_152e960) layers, while leaving unchanged 32-byte
        // lines clean in L2 (zero dirty writebacks / coherency snoops on Espresso PPC32!).
        uint8_t       *dp = m + dst_buf;
        const uint8_t *sp = m + src_buf;
        size_t         nb = (size_t)nbytes;
        if (__builtin_expect((((uintptr_t)dp | (uintptr_t)sp) & 3u) == 0u, 1)) {
            typedef uint32_t __attribute__((may_alias)) u32_a;
            u32_a       *d32 = (u32_a *)dp;
            const u32_a *s32 = (const u32_a *)sp;
            size_t       n32 = nb >> 2;
            size_t       idx = 0u;
            for (; idx + 8u <= n32; idx += 8u) {
                uint32_t s0 = s32[idx + 0u]; uint32_t diff = s0 ^ d32[idx + 0u];
                uint32_t s1 = s32[idx + 1u]; diff |= s1 ^ d32[idx + 1u];
                uint32_t s2 = s32[idx + 2u]; diff |= s2 ^ d32[idx + 2u];
                uint32_t s3 = s32[idx + 3u]; diff |= s3 ^ d32[idx + 3u];
                uint32_t s4 = s32[idx + 4u]; diff |= s4 ^ d32[idx + 4u];
                uint32_t s5 = s32[idx + 5u]; diff |= s5 ^ d32[idx + 5u];
                uint32_t s6 = s32[idx + 6u]; diff |= s6 ^ d32[idx + 6u];
                uint32_t s7 = s32[idx + 7u]; diff |= s7 ^ d32[idx + 7u];
                if (__builtin_expect(diff != 0u, 0)) {
                    d32[idx + 0u] = s0; d32[idx + 1u] = s1;
                    d32[idx + 2u] = s2; d32[idx + 3u] = s3;
                    d32[idx + 4u] = s4; d32[idx + 5u] = s5;
                    d32[idx + 6u] = s6; d32[idx + 7u] = s7;
                }
            }
            for (; idx < n32; idx++) {
                uint32_t sv = s32[idx];
                if (__builtin_expect(d32[idx] != sv, 0)) {
                    d32[idx] = sv;
                }
            }
            size_t rem_off = n32 << 2;
            if (rem_off < nb) {
                memcpy(dp + rem_off, sp + rem_off, nb - rem_off);
            }
        } else {
            memcpy(dp, sp, nb);
        }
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

    // Single-pass 32-bit word scan with __builtin_ctz (replaces both 0x0266a2c0 empty check
    // and O(w*h) bit-by-bit scan; visits set bits in exact ascending (gy, gx) order!).
    uint64_t bs_words64 = m_ld64(m, x20 + 0x1b8u);
    if (bs_words64 == 0ull) { c->x[0] = 1ull; return; }
    int32_t  bit_cap = (int32_t)m_ld32(m, x20 + 0x1c0u);
    uint32_t gw      = m_ld32(m, x20 + 0x1c8u);
    uint32_t gh      = m_ld32(m, x20 + 0x1ccu);
    if (gw == 0u || gh == 0u || bit_cap <= 0) { c->x[0] = 1ull; return; }

    uint32_t bs_words = (uint32_t)bs_words64;
    uint64_t total64  = (uint64_t)gw * (uint64_t)gh;
    if (__builtin_expect(total64 <= 0x7fffffffull, 1)) {
        uint32_t max_bits  = ((uint64_t)(uint32_t)bit_cap < total64)
                             ? (uint32_t)bit_cap : (uint32_t)total64;
        uint32_t nwords    = (max_bits + 31u) >> 5;
        uint32_t tail_bits = max_bits & 31u;
        uint32_t tail_mask = (tail_bits != 0u) ? ((1u << tail_bits) - 1u) : 0xffffffffu;
        uint32_t loaded    = 0u;
        uint64_t def_raw   = 0ull;
        uint32_t stride    = 0u;
        uint32_t cap       = 0u;
        uint32_t base      = 0u;

        for (uint32_t wi = 0u; wi < nwords; wi++) {
            uint32_t wval = m_ld32(m, bs_words + (wi << 2));
            if (wi + 1u == nwords) {
                wval &= tail_mask;
            }
            if (__builtin_expect(wval == 0u, 1)) {
                continue;
            }
            if (__builtin_expect(!loaded, 0)) {
                uint32_t def_tile_va = m_ldp32(m, 0x042d25e0u);
                memcpy(&def_raw, m + def_tile_va, 8u);
                stride = m_ld32(m, x19 + 0x0cu);
                cap    = m_ld32(m, x19 + 0x10u);
                base   = m_ldp32(m, x19 + 0x18u);
                loaded = 1u;
            }
            uint32_t bit_base = wi << 5;
            while (wval != 0u) {
                uint32_t tz   = (uint32_t)__builtin_ctz(wval);
                wval &= wval - 1u;
                uint32_t bit  = bit_base + tz;
                uint32_t gy   = bit / gw;
                uint32_t gx   = bit - gy * gw;
                uint32_t tidx = stride * gx + gy;
                uint32_t dst  = (cap > tidx) ? (base + (uint32_t)((int32_t)tidx << 3)) : base;
                memcpy(m + dst, &def_raw, 8u);
            }
        }
    } else {
        uint32_t def_tile_va = m_ldp32(m, 0x042d25e0u);
        uint64_t def_raw     = 0ull;
        memcpy(&def_raw, m + def_tile_va, 8u);
        uint32_t stride = m_ld32(m, x19 + 0x0cu);
        uint32_t cap    = m_ld32(m, x19 + 0x10u);
        uint32_t base   = m_ldp32(m, x19 + 0x18u);
        for (uint32_t gy = 0u; gy < gh; gy++) {
            for (uint32_t gx = 0u; gx < gw; gx++) {
                int32_t bit = (int32_t)(gw * gy + gx);
                if (bit >= 0 && bit_cap > bit) {
                    uint32_t wval = m_ld32(m, bs_words + (((uint32_t)bit >> 5) << 2));
                    if ((wval & (1u << ((uint32_t)bit & 31u))) != 0u) {
                        uint32_t tidx = stride * gx + gy;
                        uint32_t dst  = (cap > tidx) ? (base + (uint32_t)((int32_t)tidx << 3)) : base;
                        memcpy(m + dst, &def_raw, 8u);
                    }
                }
            }
        }
    }

    c->x[0] = 1ull;
}

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_UI_DISPATCH_TEST)
static inline void t3_pane_calc_child(Cpu *c, uint8_t *m, uint32_t child,
                                      uint64_t x20, uint32_t x21, uint32_t w22,
                                      uint64_t ret_lr) {
    uint64_t vfn = m_ld64(m, m_ldp32(m, child) + 0x98u);

#if !defined(GAME_HOT_HLE_STANDALONE) && !defined(GAME_HOT_HLE_T3_UI_DISPATCH_TEST)
    // Wave M EUI-2: Hidden-child AND IsInfluencedAlpha zero-effective-alpha early-out:
    // ONLY fires when ctx->force_calc_hidden ([x21+0x1d]) == 0 and either:
    //   (a) child is invisible ((cfl & 1u) == 0u), OR
    //   (b) child has IsInfluencedAlpha ((cfl & 2u) != 0u), ctx->force_calc_zero_alpha
    //       ([x21+0x1e]) == 0, (child+0x62 & 2) == 0, and effective_alpha == 0.
    // Also covers TextBox (0x02b57f30) and TextBoxEx (0x02cd6480) when (child+0x62 & 2) == 0!
    {
        uint8_t cfl = m_ld8(m, child + 0x58u);
        if (m_ld8(m, x21 + 0x1du) == 0u) {
            int hidden_child = ((cfl & 1u) == 0u);
            int zero_alpha_child = 0;
            if (!hidden_child &&
                (cfl & 2u) != 0u &&
                m_ld8(m, x21 + 0x1eu) == 0u &&
                (m_ld8(m, child + 0x62u) & 2u) == 0u) {
                uint8_t local_a = m_ld8(m, child + 0x59u);
                uint8_t eff_a;
                if (local_a == 0u) {
                    eff_a = 0u;
                } else if (m_ld8(m, x21 + 0x1fu) != 0u && m_ld64(m, child + 0x18u) != 0ull) {
                    float a = m_ldf32(m, x21 + 0x18u) * (float)local_a;
                    eff_a = (uint8_t)arm_fcvtzs_f32(a);
                } else {
                    eff_a = local_a;
                }
                if (eff_a == 0u) {
                    zero_alpha_child = 1;
                }
            }

            if (hidden_child || zero_alpha_child) {
                if (vfn == 0x0292edc0ull || vfn == 0x02b63320ull) {
                    if (zero_alpha_child) m_st8(m, child + 0x5au, 0u);
                    if ((w22 & 1u) != 0u) cfl |= 0x10u;
                    m_st8(m, child + 0x58u, (uint8_t)(cfl & 0x7fu));
                    return;
                }
                if (hidden_child && (vfn == 0x02b61410ull || vfn == 0x02b62470ull)) {
                    return;
                }
                if ((m_ld8(m, child + 0x62u) & 2u) == 0u) {
                    if (vfn == 0x02935620ull ||
                        (vfn == 0x02b64e00ull && m_ld64(m, child + 0x100u) == 0ull)) {
                        if (zero_alpha_child) m_st8(m, child + 0x5au, 0u);
                        if ((w22 & 1u) != 0u) cfl |= 0x10u;
                        cfl &= 0x7fu;
                        m_st8(m, child + 0x58u, cfl);
                        if (m_ld64(m, child + 0xd8u) != 0ull && ((cfl & 2u) == 0u || zero_alpha_child)) {
                            m_st8(m, child + 0x5cu, (uint8_t)(m_ld8(m, child + 0x5cu) & 0xefu));
                        }
                        return;
                    }
                    if (vfn == 0x0294b020ull ||
                        (vfn == 0x02b64b30ull && m_ld64(m, child + 0x130u) == 0ull)) {
                        if (zero_alpha_child) m_st8(m, child + 0x5au, 0u);
                        if ((w22 & 1u) != 0u) cfl |= 0x10u;
                        cfl &= 0x7fu;
                        m_st8(m, child + 0x58u, cfl);
                        if ((cfl & 2u) == 0u || zero_alpha_child) {
                            m_st8(m, child + 0x5cu, (uint8_t)(m_ld8(m, child + 0x5cu) & 0xefu));
                        }
                        return;
                    }
                    if (vfn == 0x0293bc60ull) {
                        if (zero_alpha_child) m_st8(m, child + 0x5au, 0u);
                        if ((w22 & 1u) != 0u) cfl |= 0x10u;
                        cfl &= 0x7fu;
                        m_st8(m, child + 0x58u, cfl);
                        if ((cfl & 2u) == 0u || zero_alpha_child || m_ld16(m, child + 0x112u) == 0u ||
                            m_ld64(m, child + 0xf0u) == 0ull || m_ld64(m, child + 0x140u) == 0ull) {
                            m_st8(m, child + 0x5cu, (uint8_t)(m_ld8(m, child + 0x5cu) & 0xefu));
                        }
                        return;
                    }
                    if (vfn == 0x02b57f30ull || vfn == 0x02cd6480ull) {
                        if (zero_alpha_child) m_st8(m, child + 0x5au, 0u);
                        if ((w22 & 1u) != 0u) cfl |= 0x10u;
                        m_st8(m, child + 0x58u, (uint8_t)(cfl & 0x7fu));
                        m_st8(m, child + 0x5cu, (uint8_t)(m_ld8(m, child + 0x5cu) & 0xefu));
                        return;
                    }
                }
            }
        }
    }
#endif

    c->x[0] = (uint64_t)child;
    c->x[1] = x20;
    c->x[2] = (uint64_t)x21;
    c->x[3] = (uint64_t)w22;
    c->x[30] = ret_lr;

    if (vfn == 0x0292edc0ull) {
        hle_game_0292edc0(c);
    } else if (vfn == 0x02b63320ull) {
        // Inline 0x02b63320 (2i COLD): and w3, w3, #1; b 0x0292edc0
        c->x[3] = (uint64_t)(w22 & 1u);
        hle_game_0292edc0(c);
    } else if (vfn == 0x02935620ull) {
        hle_game_02935620(c);
    } else if (vfn == 0x0294b020ull) {
        hle_game_0294b020(c);
    } else if (vfn == 0x02b57f30ull) {
        hle_game_02b57f30(c);
    } else if (vfn == 0x0293bc60ull) {
        hle_game_0293bc60(c);
    } else if (vfn == 0x029235f0ull) {
        hle_game_029235f0(c);
    } else if (vfn == 0x02b64e00ull) {
        // Inline 0x02b64e00 (23i COLD eui::PictureEx::Calculate) -> Picture::Calculate (0x02935620)
        uint64_t p100 = m_ld64(m, child + 0x100u);
        if (p100 != 0ull) {
            c->x[0]  = p100;
            c->x[1]  = (uint64_t)child;
            c->x[2]  = m_ld64(m, x21 + 0x20u) + 0x28ull;
            c->x[3]  = (uint64_t)m_ld8(m, child + 0x108u);
            c->x[30] = 0x02b64e3cull;
#ifndef GAME_HOT_HLE_STANDALONE
            hle_game_02b62880(c);
#else
            guest_call(c, 0x02b62880ull);
#endif
        }
        c->x[0]  = (uint64_t)child;
        c->x[1]  = x20;
        c->x[2]  = (uint64_t)x21;
        c->x[3]  = (uint64_t)(w22 & 1u);
        c->x[30] = ret_lr;
        hle_game_02935620(c);
    } else if (vfn == 0x02b64b30ull) {
        // Inline 0x02b64b30 (23i COLD eui::WindowEx::Calculate) -> Window::Calculate (0x0294b020)
        uint64_t p130 = m_ld64(m, child + 0x130u);
        if (p130 != 0ull) {
            c->x[0]  = p130;
            c->x[1]  = (uint64_t)child;
            c->x[2]  = m_ld64(m, x21 + 0x20u) + 0x28ull;
            c->x[3]  = (uint64_t)m_ld8(m, child + 0x138u);
            c->x[30] = 0x02b64b6cull;
#ifndef GAME_HOT_HLE_STANDALONE
            hle_game_02b62880(c);
#else
            guest_call(c, 0x02b62880ull);
#endif
        }
        c->x[0]  = (uint64_t)child;
        c->x[1]  = x20;
        c->x[2]  = (uint64_t)x21;
        c->x[3]  = (uint64_t)(w22 & 1u);
        c->x[30] = ret_lr;
        hle_game_0294b020(c);
    } else if (vfn == 0x02cd6480ull) {
        hle_game_02cd6480(c);
    } else if (vfn == 0x02b61410ull) {
        hle_game_02b61410(c);
    } else if (vfn == 0x02b62470ull) {
        hle_game_02b62470(c);
    } else if (vfn == 0x02b67fd0ull) {
        hle_game_02b67fd0(c);
    } else if (vfn == 0x02b79630ull) {
        hle_game_02b79630(c);
    } else if (vfn == 0x02920500ull) {
        hle_game_02920500(c);
    } else if (vfn == 0x0249bd80ull) {
        hle_game_0249bd80(c);
    } else if (vfn == 0x024c2740ull) {
        hle_game_024c2740(c);
    } else {
        t3_call_indirect(c, vfn);
    }
}
#endif

// 0x0292edc0 (166 insns, Worker #5 hotspot): ui2d::Pane::CalculateMtx
// Wave N A4: Iterative plain-container walk for 0x0292edc0 / 0x02b63320 (eliminates
// recursive C stack frames across container hierarchies; 0-ULP bit-exact!).
void hle_game_0292edc0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t x20 = c->x[1];
    uint32_t x21 = (uint32_t)c->x[2];
    uint32_t w3  = (uint32_t)c->x[3];
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_UI_DISPATCH_TEST)
    uint64_t saved_lr = c->x[30];
    typedef struct {
        uint32_t pane;
        uint32_t child;
        uint32_t w22;
        float    saved_alpha;
        uint8_t  saved_flag;
        uint8_t  did_push_alpha;
    } T3PaneWalkFrame;
    T3PaneWalkFrame walk[32];
    uint32_t depth = 0u;
#endif

    uint32_t w22 = 0u;
    uint8_t  did_push_alpha = 0u;
    float    saved_alpha    = 0.0f;
    uint8_t  saved_flag     = 0u;
    uint32_t cur            = 0u;

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_UI_DISPATCH_TEST)
enter_node:;
#endif
    uint8_t w9 = m_ld8(m, x19 + 0x58u);
    if ((w9 & 1u) == 0u && m_ld8(m, x21 + 0x1du) == 0u) {
        if (w3 & 1u) { w9 |= 0x10u; m_st8(m, x19 + 0x58u, w9); }
        m_st8(m, x19 + 0x58u, (uint8_t)(w9 & 0x7fu));
        goto pop_or_done;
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
        goto pop_or_done;
    }

    uint32_t w8_b1 = w9 & 2u;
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
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_UI_DISPATCH_TEST)
        c->x[30] = 0x0292ee80ull;
        hle_game_0292f060(c);
#else
        guest_call(c, 0x0292f060ull);
#endif
        w8_b1 = m_ld8(m, x19 + 0x58u) & 2u;
        w22 = 1u;
    } else {
        w22 = 0u;
    }

    did_push_alpha = 0u;
    uint8_t a59;
    if (w8_b1 != 0u && (a59 = m_ld8(m, x19 + 0x59u)) != 0xffu) {
        did_push_alpha = 1u;
        saved_alpha    = m_ldf32(m, x21 + 0x18u);
        saved_flag     = m_ld8(m, x21 + 0x1fu);
        m_st8(m, x21 + 0x1fu, 1u);
        float inv255 = m_ldf32(m, 0x039d5bd8u);
        m_stf32(m, x21 + 0x18u, (saved_alpha * (float)a59) * inv255);
    }

    cur = m_ldp32(m, x19 + 0x28u);
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_UI_DISPATCH_TEST)
resume_children:;
#endif
    uint32_t head = x19 + 0x20u;
    while (cur != head) {
        uint32_t child = cur - 8u;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_UI_DISPATCH_TEST)
        uint64_t vfn = m_ld64(m, m_ldp32(m, child) + 0x98u);
        if ((vfn == 0x0292edc0ull || vfn == 0x02b63320ull) && depth < 32u) {
            uint8_t cfl = m_ld8(m, child + 0x58u);
            if ((cfl & 1u) == 0u && m_ld8(m, x21 + 0x1du) == 0u) {
                if ((w22 & 1u) != 0u) cfl |= 0x10u;
                m_st8(m, child + 0x58u, (uint8_t)(cfl & 0x7fu));
                cur = m_ldp32(m, child + 0x10u);
                continue;
            }
            walk[depth].pane           = x19;
            walk[depth].child          = child;
            walk[depth].w22            = w22;
            walk[depth].saved_alpha    = saved_alpha;
            walk[depth].saved_flag     = saved_flag;
            walk[depth].did_push_alpha = did_push_alpha;
            depth++;
            x19 = child;
            w3  = w22 & 1u;
            goto enter_node;
        }
        t3_pane_calc_child(c, m, child, x20, x21, w22,
                           did_push_alpha ? 0x0292eef0ull : 0x0292efc8ull);
#else
        c->x[0] = (uint64_t)child;
        c->x[1] = x20;
        c->x[2] = (uint64_t)x21;
        c->x[3] = (uint64_t)w22;
        guest_call(c, m_ld64(m, m_ldp32(m, child) + 0x98u));
#endif
        cur = m_ldp32(m, child + 0x10u);
    }

    if (did_push_alpha) {
        m_stf32(m, x21 + 0x18u, saved_alpha);
        m_st8(m, x21 + 0x1fu, saved_flag);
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
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_UI_DISPATCH_TEST)
        c->x[30] = 0x0292f018ull;
        hle_game_02931f70(c);
#else
        guest_call(c, 0x02931f70ull);
#endif
    }

    m_st8(m, x19 + 0x58u, (uint8_t)(m_ld8(m, x19 + 0x58u) | 0x80u));
    m_st8(m, x19 + 0x5cu, (uint8_t)(m_ld8(m, x19 + 0x5cu) | 0x10u));

pop_or_done:;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_UI_DISPATCH_TEST)
    if (depth != 0u) {
        depth--;
        x19            = walk[depth].pane;
        uint32_t done_child = walk[depth].child;
        w22            = walk[depth].w22;
        saved_alpha    = walk[depth].saved_alpha;
        saved_flag     = walk[depth].saved_flag;
        did_push_alpha = walk[depth].did_push_alpha;
        cur            = m_ldp32(m, done_child + 0x10u);
        goto resume_children;
    }
    c->x[30] = saved_lr;
#endif
}

// ============================================================================
// Wave G Eng 3: 0x02b62880 (CaptureTexture::UpdateSizeAndBind) &
//               0x02b5d440 (Pane::SetTextureToAllMaterials)
// ============================================================================

ACNH_HOT void hle_game_02b5d440(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x21      = c->x[0];
    uint64_t x20      = c->x[1];
    int32_t  w19      = (int32_t)(uint32_t)c->x[2];

    c->x[0]  = x21;
    c->x[30] = 0x02b5d46cull;
    t3_call_indirect(c, m_ld64(m, m_ldp32(m, (uint32_t)x21) + 0x50u));
    uint32_t cnt = (uint32_t)(c->x[0] & 0xffu);
    for (uint32_t i = 0u; i < cnt; i++) {
        c->x[0]  = x21;
        c->x[1]  = (uint64_t)i;
        c->x[30] = 0x02b5d490ull;
        t3_call_indirect(c, m_ld64(m, m_ldp32(m, (uint32_t)x21) + 0x58u));
        uint64_t mat = c->x[0];
        if ((int32_t)(m_ld32(m, (uint32_t)mat + 0x14u) & 3u) > w19) {
            uint64_t arr = m_ld64(m, (uint32_t)mat + 0x18u);
            m_st64(m, (uint32_t)(arr + (uint64_t)((int64_t)w19 << 4)) + 8u, x20);
        }
    }

    c->x[30] = saved_lr;
}

ACNH_HOT void hle_game_02b62880(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x0  = c->x[0];
    uint64_t x8  = c->x[1];
    uint64_t x2  = c->x[2];
    uint32_t w3  = (uint32_t)c->x[3];

    float s0, s1;
    uint64_t x9 = m_ld64(m, m_ldp32(m, 0x042e8158u));
    if (x9 != 0ull) {
        uint64_t p18  = m_ld64(m, (uint32_t)x9 + 0x18u);
        uint64_t p6e0 = m_ld64(m, m_ldp32(m, (uint32_t)p18) + 0x6e0u);
        float d0 = m_ldf32(m, (uint32_t)p6e0 + 0x18u) - m_ldf32(m, (uint32_t)p6e0 + 0x10u);
        float d1 = m_ldf32(m, (uint32_t)p6e0 + 0x1cu) - m_ldf32(m, (uint32_t)p6e0 + 0x14u);
        float w  = m_ldf32(m, (uint32_t)x0 + 0x50u);
        float h  = m_ldf32(m, (uint32_t)x0 + 0x54u);
        s0 = (d0 * w) / m_ldf32(m, (uint32_t)x2);
        s1 = (d1 * h) / m_ldf32(m, (uint32_t)x2 + 4u);
    } else {
        s0 = m_ldf32(m, (uint32_t)x0 + 0x50u);
        s1 = m_ldf32(m, (uint32_t)x0 + 0x54u);
    }

    int32_t w10 = arm_fcvtzs_f32(s0);
    int32_t w9  = arm_fcvtzs_f32(s1);
    m_st64(m, (uint32_t)x0 + 0x108u, 0xffffffffffffffffull);
    m_st16(m, (uint32_t)x0 + 0x110u, (uint16_t)(uint32_t)w10);
    m_st16(m, (uint32_t)x0 + 0x112u, (uint16_t)(uint32_t)w9);

    c->x[0] = x8;
    c->x[1] = x0 + 0x100ull;
    c->x[2] = (uint64_t)w3;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_02b5d440(c);
#else
    guest_call(c, 0x02b5d440ull);
#endif
}

// ============================================================================
// Wave H Eng 3: 0x02b63320 (PaneEx::Calculate 2i thunk),
//               0x02b64e00 (PictureEx::Calculate 23i),
//               0x02b64b30 (WindowEx::Calculate 23i)
// ============================================================================

ACNH_HOT void hle_game_02b63320(Cpu *c) {
    c->x[3] = (uint64_t)((uint32_t)c->x[3] & 1u);
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_0292edc0(c);
#else
    guest_call(c, 0x0292edc0ull);
#endif
}

ACNH_HOT void hle_game_02b64e00(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x22      = c->x[0];
    uint64_t x20      = c->x[1];
    uint64_t x19      = c->x[2];
    uint32_t w21      = (uint32_t)c->x[3];

    uint64_t p100 = m_ld64(m, (uint32_t)x22 + 0x100u);
    if (p100 != 0ull) {
        c->x[0]  = p100;
        c->x[1]  = x22;
        c->x[2]  = m_ld64(m, (uint32_t)x19 + 0x20u) + 0x28ull;
        c->x[3]  = (uint64_t)m_ld8(m, (uint32_t)x22 + 0x108u);
        c->x[30] = 0x02b64e3cull;
#ifndef GAME_HOT_HLE_STANDALONE
        hle_game_02b62880(c);
#else
        guest_call(c, 0x02b62880ull);
#endif
    }

    c->x[0]  = x22;
    c->x[1]  = x20;
    c->x[2]  = x19;
    c->x[3]  = (uint64_t)(w21 & 1u);
    c->x[30] = saved_lr;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_UI_DISPATCH_TEST)
    hle_game_02935620(c);
#else
    guest_call(c, 0x02935620ull);
#endif
}

ACNH_HOT void hle_game_02b64b30(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x22      = c->x[0];
    uint64_t x20      = c->x[1];
    uint64_t x19      = c->x[2];
    uint32_t w21      = (uint32_t)c->x[3];

    uint64_t p130 = m_ld64(m, (uint32_t)x22 + 0x130u);
    if (p130 != 0ull) {
        c->x[0]  = p130;
        c->x[1]  = x22;
        c->x[2]  = m_ld64(m, (uint32_t)x19 + 0x20u) + 0x28ull;
        c->x[3]  = (uint64_t)m_ld8(m, (uint32_t)x22 + 0x138u);
        c->x[30] = 0x02b64b6cull;
#ifndef GAME_HOT_HLE_STANDALONE
        hle_game_02b62880(c);
#else
        guest_call(c, 0x02b62880ull);
#endif
    }

    c->x[0]  = x22;
    c->x[1]  = x20;
    c->x[2]  = x19;
    c->x[3]  = (uint64_t)(w21 & 1u);
    c->x[30] = saved_lr;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T3_UI_DISPATCH_TEST)
    hle_game_0294b020(c);
#else
    guest_call(c, 0x0294b020ull);
#endif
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
    // Wave G Eng 3: CaptureTexture update & material texture bind
    { 0x02b62880u, hle_game_02b62880, "game_02b62880" },
    { 0x02b5d440u, hle_game_02b5d440, "game_02b5d440" },
    // Wave H Eng 3: PaneEx / PictureEx / WindowEx vfn_98 overrides
    { 0x02b63320u, hle_game_02b63320, "game_02b63320" },
    { 0x02b64e00u, hle_game_02b64e00, "game_02b64e00" },
    { 0x02b64b30u, hle_game_02b64b30, "game_02b64b30" },
};

const GameHotHleEntry *game_hot_hle_t3_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t3_table) / sizeof(g_game_hot_hle_t3_table[0]));
    }
    return g_game_hot_hle_t3_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t3_register(void) {
#define T3_CACHE_NVN(name) \
    s_t3_fn_##name   = nvn_lookup_proc(#name); \
    s_t3_va_##name   = (s_t3_fn_##name != NULL) ? (uint32_t)hle_register(#name, s_t3_fn_##name) : 0u; \
    s_t3_slot_##name = 0u;
    T3_NVN_PROCS(T3_CACHE_NVN)
#undef T3_CACHE_NVN

    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t3_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
