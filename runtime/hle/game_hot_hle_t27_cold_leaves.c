// Native C HLE implementations of Tier-27 (W28) ACNH v1.0.0 Cold-RPL Monsters
// & Top Pure Leaf HLE Pack — 24 registered PCs:
//
// Group A — Top Pure Micro-Leaves, Wrapper & Havok Leaves (12 functions):
//   1. 0x02abd160: gsys::ModelAnimation::calcSkeletalBlend flag wrapper (4i -> direct tail-call hle_game_02abd170)
//   2. 0x02990780: sead::BufferedSafeStringBase::assureTerminationImpl_ (5i, pure leaf)
//   3. 0x0298b400: sead::Mathf::atanIdx LUT (15i, pure leaf)
//   4. 0x029da180: agl::TextureFormat pixel-size table lookup (5i, pure leaf)
//   5. 0x01f59280: ItemId check thunk (1i -> inlined 0x014d7bf0 -> 0x01f58a10 -> 0x01ab4420, ZERO calls)
//   6. 0x02c4cda0: sead/App table entry lookup (13i, pure leaf)
//   7. 0x0173cbd0: World curvature cylinder unbend (79i, pure FP math + native atan2f/cosf)
//   8. 0x01f2c420: Lock/unlock guard helper (36i, inlines 0x01f41b60 fast-path)
//   9. 0x0118f700: BCSV/FieldParam bit lookup (83i, inlines 0x0118f070 + 7 leaf getters -> ZERO calls)
//  10. 0x03084330: hclClothState::updateAabb (91i, direct HLE monitor calls + pure SIMD AABB loop)
//  11. 0x030b59a0: hclStretchLinkConstraintSet::solve (72i, exact ARM64 frsqrte/frsqrts + direct HLE monitor calls)
//  12. 0x030a31b0: hclTransformSet::applyToParticles (96i, direct HLE monitor calls + pure SIMD transform loop)
//
// Group B — COLD RPL Monsters (`main_p0..8`, 12 functions):
//  13. 0x01794d20: WorldMgr::calcAllSubsystems (17i, main_p1, 4.60% incl = 2.2 ms Island)
//  14. 0x01055e20: StateMachine/Action cleanup loop (109i, main_p0, inlines 0x02967c60 + memcpy)
//  15. 0x011743b0: FieldCol::queryEdgeWall (179i, main_p0, inlines 0x0152b4c0/0x01186c60, direct hle_game_01176b10)
//  16. 0x011758e0: FieldCol::queryCornerNW (289i, main_p0, inlines 0x0152b4c0/0x01186ba0/0x01186c60, direct 0x01176b10)
//  17. 0x01175d70: FieldCol::queryCornerSW (290i, main_p0, inlines 0x0152b4c0/0x01186ba0/0x01186c60, direct 0x01176b10)
//  18. 0x01176200: FieldCol::queryCornerSE (288i, main_p0, inlines 0x0152b4c0/0x01186ba0/0x01186c60, direct 0x01176b10)
//  19. 0x01176680: FieldCol::queryCornerNE (289i, main_p0, inlines 0x0152b4c0/0x01186ba0/0x01186c60, direct 0x01176b10)
//  20. 0x02f5e6d0: phive::ClothComponent::setup (358i, main_p8, direct hle_game_0311cc80, inlines 0x030840c0/0x02f6bb90)
//  21. 0x02b4c7c0: gsys::ModelScene::commitRenderState (451i, main_p7, ldarb-free, inlines 0x0297b560, fast-paths)
//  22. 0x02b4e5b0: gsys::ModelScene empty callback leaf (1i `ret`)
//  23. 0x0149aab0: FieldObj::submitDraw (200i, ldarb-free, skips 1i ret no-ops)
//  24. 0x02ae7b10: gsys::Model::applyShaderAndDraw (223i, direct hle_game_02adc4e0, inlines 5 leaf getters)
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso.
// Pure replacement HLEs ONLY (ZERO own-PC dispatch_lookup fallbacks).
// ZERO lwarx/stwcx. or 64-bit atomics emitted in this TU.
// ZERO __thread / TLS variables.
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
#include "game_hot_hle_t27_cold_leaves.h"
#include "guest_mem.h"

#ifndef ACNH_HOT_O3
#if defined(__GNUC__) && !defined(__clang__)
#define ACNH_HOT_O3 __attribute__((optimize("O3", "fp-contract=off", "no-jump-tables")))
#else
#define ACNH_HOT_O3
#endif
#endif

#ifndef GAME_HOT_HLE_STANDALONE
#include "nvn.h"
#include "rt.h"
extern void hle_game_02abd170(Cpu *c);
extern void hle_game_01176b10(Cpu *c);
extern void hle_game_02adc4e0(Cpu *c);
extern void hle_game_02f86e40(Cpu *c);
extern void hle_game_02fb7d70(Cpu *c);
extern void hle_game_02fb7de0(Cpu *c);
extern void hle_game_0311cc80(Cpu *c);
// Wave M: Weak fallback cross-TU HLE imports (0 undefined weak relocs on Wii U!)
#define T27_WEAK_EXT(hex)                                               \
    __attribute__((weak)) void hle_game_##hex(Cpu *c) {                 \
        c->pc = 0x##hex##ull;                                           \
        rt_dispatch(c);                                                 \
    }
T27_WEAK_EXT(01178050)
T27_WEAK_EXT(01178cd0)
T27_WEAK_EXT(01179310)
T27_WEAK_EXT(01179950)
T27_WEAK_EXT(01179f90)
T27_WEAK_EXT(0117a5c0)
T27_WEAK_EXT(0117abf0)
T27_WEAK_EXT(02c5ceb0)
// Wave Q5 + Wave Q8: Direct weak calls for already-HLE'd callees in 0x0149aab0 (0 undef weak relocs!)
T27_WEAK_EXT(01059400)
T27_WEAK_EXT(0103fef0)
T27_WEAK_EXT(01a13760)
T27_WEAK_EXT(017b0230)
#undef T27_WEAK_EXT
#ifndef __WIIU__
// Weak fallbacks when cmdbuf.c is not linked in standalone host tests; strongly overridden by cmdbuf.c.
__attribute__((weak)) NvnCmdBufEx *nvn_resolve_cbx(const uint8_t *mem, uint32_t cmdbuf_va) {
    (void)mem;
    (void)cmdbuf_va;
    return NULL;
}
__attribute__((weak)) void nvn_cbx_call_cmd1(NvnCmdBufEx *cbx, uint64_t handle) {
    (void)cbx;
    (void)handle;
}
#endif
#else
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Common endian-safe memory, exact ARM64 float/SIMD, and dispatch helpers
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

ACNH_ALWAYS_INLINE uint32_t f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

ACNH_ALWAYS_INLINE float u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

ACNH_ALWAYS_INLINE double u64_to_f64(uint64_t u) {
    double d;
    memcpy(&d, &u, sizeof d);
    return d;
}

ACNH_ALWAYS_INLINE float v_get_f32(const Cpu *c, uint32_t reg) {
    return u32_to_f32(le_ld32(c->v[reg].b));
}

ACNH_ALWAYS_INLINE void v_set_f32_zero_hi(Cpu *c, uint32_t reg, float f) {
    uint8_t *dst = c->v[reg].b;
    le_st32(dst, f32_to_u32(f));
    *(acnh_u32u *)(dst + 4) = 0u;
    *(acnh_u64u *)(dst + 8) = 0ull;
}

ACNH_ALWAYS_INLINE float t27_fneg_f32(float x) {
    return u32_to_f32(f32_to_u32(x) ^ 0x80000000u);
}

// Exact ARM64 `fmin` semantics: NaN-propagating (quieted), -0.0 < +0.0.
ACNH_ALWAYS_INLINE float t27_fmin_f32(float a, float b) {
    uint32_t ua = f32_to_u32(a);
    uint32_t ub = f32_to_u32(b);
    if ((ua & 0x7fffffffu) > 0x7f800000u) return u32_to_f32(ua | 0x00400000u);
    if ((ub & 0x7fffffffu) > 0x7f800000u) return u32_to_f32(ub | 0x00400000u);
    if (((ua | ub) & 0x7fffffffu) == 0u) return u32_to_f32(ua | ub);
    return (a < b) ? a : b;
}

// Exact ARM64 `fmax` semantics: NaN-propagating (quieted), +0.0 > -0.0.
ACNH_ALWAYS_INLINE float t27_fmax_f32(float a, float b) {
    uint32_t ua = f32_to_u32(a);
    uint32_t ub = f32_to_u32(b);
    if ((ua & 0x7fffffffu) > 0x7f800000u) return u32_to_f32(ua | 0x00400000u);
    if ((ub & 0x7fffffffu) > 0x7f800000u) return u32_to_f32(ub | 0x00400000u);
    if (((ua | ub) & 0x7fffffffu) == 0u) return u32_to_f32(ua & ub);
    return (a > b) ? a : b;
}

// Exact ARM64 `fcvtzs w, s` (round toward zero, saturate, NaN -> 0).
ACNH_ALWAYS_INLINE int32_t t27_fcvtzs_i32(float x) {
    uint32_t u = f32_to_u32(x);
    if ((u & 0x7fffffffu) > 0x7f800000u) return 0;
    if (x >= 2147483648.0f) return (int32_t)0x7fffffff;
    if (x <= -2147483648.0f) return (int32_t)0x80000000u;
    return (int32_t)x;
}

// Exact ARM64 `fcvtzs w, s, #7` (exact * 128.0 in double, then saturate i32, NaN -> 0).
ACNH_ALWAYS_INLINE int32_t t27_fcvtzs_fbits7_i32(float x) {
    uint32_t u = f32_to_u32(x);
    if ((u & 0x7fffffffu) > 0x7f800000u) return 0;
    double d = (double)x * 128.0;
    if (d >= 2147483648.0) return (int32_t)0x7fffffff;
    if (d <= -2147483648.0) return (int32_t)0x80000000u;
    return (int32_t)d;
}

// Exact ARM64 `fcvtzu w, s` (round toward zero, saturate, <= 0 or NaN -> 0).
ACNH_ALWAYS_INLINE uint32_t t27_fcvtzu_u32(float x) {
    uint32_t u = f32_to_u32(x);
    if ((u & 0x7fffffffu) > 0x7f800000u) return 0u;
    if (x <= 0.0f) return 0u;
    if (x >= 4294967296.0f) return 0xffffffffu;
    return (uint32_t)x;
}

// Exact AArch64 FRSQRTE / FRSQRTS (float32, RN default) for 0x030b59a0
static const uint8_t t27_rsqrt_tab[384] = {
    255, 253, 251, 249, 247, 245, 243, 242, 240, 238, 236, 234, 233, 231, 229, 228,
    226, 224, 223, 221, 219, 218, 216, 215, 213, 212, 210, 209, 207, 206, 204, 203,
    201, 200, 198, 197, 196, 194, 193, 192, 190, 189, 188, 186, 185, 184, 183, 181,
    180, 179, 178, 176, 175, 174, 173, 172, 170, 169, 168, 167, 166, 165, 164, 163,
    162, 160, 159, 158, 157, 156, 155, 154, 153, 152, 151, 150, 149, 148, 147, 146,
    145, 144, 143, 142, 141, 140, 140, 139, 138, 137, 136, 135, 134, 133, 132, 131,
    131, 130, 129, 128, 127, 126, 126, 125, 124, 123, 122, 121, 121, 120, 119, 118,
    118, 117, 116, 115, 114, 114, 113, 112, 111, 111, 110, 109, 109, 108, 107, 106,
    105, 105, 104, 104, 103, 103, 101, 101, 100, 100,  99,  99,  97,  97,  96,  96,
     95,  95,  93,  93,  92,  92,  91,  91,  90,  90,  88,  88,  87,  87,  86,  86,
     85,  85,  84,  84,  82,  82,  81,  81,  80,  80,  79,  79,  78,  78,  77,  77,
     76,  76,  75,  75,  74,  74,  72,  72,  71,  71,  70,  70,  69,  69,  68,  68,
     67,  67,  66,  66,  65,  65,  64,  64,  63,  63,  62,  62,  61,  61,  60,  60,
     60,  60,  59,  59,  58,  58,  57,  57,  56,  56,  55,  55,  54,  54,  53,  53,
     52,  52,  51,  51,  51,  51,  50,  50,  49,  49,  48,  48,  47,  47,  46,  46,
     46,  46,  45,  45,  44,  44,  43,  43,  42,  42,  42,  42,  41,  41,  40,  40,
     39,  39,  38,  38,  38,  38,  37,  37,  36,  36,  35,  35,  35,  35,  34,  34,
     33,  33,  33,  33,  32,  32,  31,  31,  30,  30,  30,  30,  29,  29,  28,  28,
     28,  28,  27,  27,  26,  26,  26,  26,  25,  25,  24,  24,  24,  24,  23,  23,
     22,  22,  22,  22,  21,  21,  20,  20,  20,  20,  19,  19,  19,  19,  18,  18,
     17,  17,  17,  17,  16,  16,  16,  16,  15,  15,  14,  14,  14,  14,  13,  13,
     13,  13,  12,  12,  11,  11,  11,  11,  10,  10,  10,  10,   9,   9,   9,   9,
      8,   8,   8,   8,   7,   7,   6,   6,   6,   6,   5,   5,   5,   5,   4,   4,
      4,   4,   3,   3,   3,   3,   2,   2,   2,   2,   1,   1,   1,   1,   0,   0,
};

ACNH_ALWAYS_INLINE float t27_arm_frsqrte_f32(float a) {
    uint32_t x   = f32_to_u32(a);
    uint32_t s   = x & 0x80000000u;
    uint32_t mag = x & 0x7fffffffu;
    if (mag > 0x7f800000u) return u32_to_f32(x | 0x00400000u);
    if (mag == 0u)         return u32_to_f32(s | 0x7f800000u);
    if (s)                 return u32_to_f32(0x7fc00000u);
    if (mag == 0x7f800000u) return 0.0f;
    int32_t  e    = (int32_t)(x >> 23);
    uint32_t frac = x & 0x7fffffu;
    if (e == 0) {
        while (!(frac >> 22)) { frac <<= 1; e--; }
        frac = (frac << 1) & 0x7fffffu;
    }
    int      scaled = (e & 1) ? (128 | (int)(frac >> 16)) : (256 | (int)(frac >> 15));
    int32_t  re     = (380 - e) / 2;
    uint32_t est    = (uint32_t)t27_rsqrt_tab[scaled - 128];
    return u32_to_f32(((uint32_t)re << 23) | (est << 15));
}

ACNH_ALWAYS_INLINE float t27_arm_frsqrts_f32(float a, float b) {
    uint32_t ua = f32_to_u32(a) & 0x7fffffffu;
    uint32_t ub = f32_to_u32(b) & 0x7fffffffu;
    if ((ua == 0x7f800000u && ub == 0u) || (ua == 0u && ub == 0x7f800000u)) {
        return 1.5f;
    }
    if (ua >= 0x01000000u) return fmaf(t27_fneg_f32(a) * 0.5f, b, 1.5f);
    if (ub >= 0x01000000u) return fmaf(t27_fneg_f32(a), b * 0.5f, 1.5f);
    return fmaf(t27_fneg_f32(a), b, 3.0f) * 0.5f;
}

// Single Newton-Raphson step matching ARM64:
//   frsqrte r, d; fmul r2, r, r; frsqrts s, d, r2; fcmle mask, d, #0.0; fmul r, r, s; bic r, r, mask
ACNH_ALWAYS_INLINE float t27_arm_rsqrt1_safe_f32(float d) {
    float r = t27_arm_frsqrte_f32(d);
    float s = t27_arm_frsqrts_f32(d, r * r);
    float out = r * s;
    if (d <= 0.0f) return 0.0f;
    return out;
}

static __attribute__((noinline)) void t27_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

static __attribute__((noinline)) void t27_tailcall(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

// Direct C HLE subcalls under normal runtime (saving/setting/restoring x[30]);
// routed through guest_call under GAME_HOT_HLE_STANDALONE.
#ifndef GAME_HOT_HLE_STANDALONE
#define T27_WEAK_FALLBACK(sym, pc_u64)                        \
    __attribute__((weak)) void sym(Cpu *c) {                  \
        c->pc = (pc_u64);                                     \
        rt_dispatch(c);                                       \
    }
T27_WEAK_FALLBACK(hle_game_02b447c0, 0x02b447c0ull)
T27_WEAK_FALLBACK(hle_game_02a08200, 0x02a08200ull)
T27_WEAK_FALLBACK(hle_game_02ad0410, 0x02ad0410ull)
T27_WEAK_FALLBACK(hle_game_02aeb550, 0x02aeb550ull)
T27_WEAK_FALLBACK(hle_game_02ac1100, 0x02ac1100ull)
T27_WEAK_FALLBACK(hle_game_01661000, 0x01661000ull)
T27_WEAK_FALLBACK(hle_game_02963cf0, 0x02963cf0ull)
T27_WEAK_FALLBACK(hle_game_02965ca0, 0x02965ca0ull)

void hle_game_029ca9b0(Cpu *c);
void hle_game_02ae8410(Cpu *c);
void hle_game_02ae82f0(Cpu *c);

ACNH_ALWAYS_INLINE void t27_call_01661000(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_01661000(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t27_call_029ca9b0(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_029ca9b0(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t27_tailcall_029ca9b0(Cpu *c) { hle_game_029ca9b0(c); }
ACNH_ALWAYS_INLINE void t27_call_02ae8410(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_02ae8410(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t27_call_02ae82f0(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_02ae82f0(c);
    c->x[30] = saved_lr;
}

ACNH_ALWAYS_INLINE void t27_call_02b447c0(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_02b447c0(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t27_call_02a08200(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_02a08200(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t27_call_02ad0410(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_02ad0410(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t27_call_02aeb550(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_02aeb550(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t27_call_02ac1100(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_02ac1100(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t27_call_01176b10(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_01176b10(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t27_call_02adc4e0(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_02adc4e0(c);
    c->x[30] = saved_lr;
}

#define T27_NVN_PROCS(X) \
    X(nvnBufferGetAddress) \
    X(nvnCommandBufferBindVertexBuffer) \
    X(nvnCommandBufferDrawElementsInstanced) \
    X(nvnCommandBufferCallCommands)

#define T27_NVN_LOOKUP_PROCS(X) \
    X(nvnCommandBufferDrawElementsIndirect) \
    X(nvnCommandBufferSetPrimitiveRestart)

#define T27_DECL_VA(name) static uint32_t s_va_##name = 0u;
T27_NVN_PROCS(T27_DECL_VA)
#undef T27_DECL_VA

#define T27_DECL_LOOKUP(name) static HostFn s_fn_##name = NULL; static uint32_t s_va_##name = 0u;
T27_NVN_LOOKUP_PROCS(T27_DECL_LOOKUP)
#undef T27_DECL_LOOKUP

ACNH_ALWAYS_INLINE void t27_call_nvn_direct(Cpu *c, uint32_t got_va, uint32_t expected_va,
                                            HostFn direct_fn, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t slot_va = m_ldp32(m, got_va);
    uint64_t fn_va   = m_ld64(m, slot_va);
    if (__builtin_expect(fn_va == (uint64_t)expected_va && expected_va != 0u && direct_fn != NULL, 1)) {
        direct_fn(c);
        return;
    }
    t27_call(c, fn_va, ret_lr);
}

ACNH_ALWAYS_INLINE void t27_tail_nvn_direct(Cpu *c, uint32_t got_va, uint32_t expected_va,
                                            HostFn direct_fn) {
    const uint8_t *m = c->mem;
    uint32_t slot_va = m_ldp32(m, got_va);
    uint64_t fn_va   = m_ld64(m, slot_va);
    c->x[3] = fn_va;
    if (__builtin_expect(fn_va == (uint64_t)expected_va && expected_va != 0u && direct_fn != NULL, 1)) {
        direct_fn(c);
        return;
    }
    t27_tailcall(c, fn_va);
}

#define T27_CALL_NVN(c, got_va, proc_name, ret_lr) \
    t27_call_nvn_direct((c), (got_va), s_va_##proc_name, hle_##proc_name, (ret_lr))
#define T27_CALL_NVN_LOOKUP(c, got_va, proc_name, ret_lr) \
    t27_call_nvn_direct((c), (got_va), s_va_##proc_name, s_fn_##proc_name, (ret_lr))
#define T27_TAIL_NVN_LOOKUP(c, got_va, proc_name) \
    t27_tail_nvn_direct((c), (got_va), s_va_##proc_name, s_fn_##proc_name)

// Wave N: Direct-C fast path for 1-handle nvnCommandBufferCallCommands (bypasses Cpu* x[0..2] & hle wrapper)
ACNH_ALWAYS_INLINE void t27_call_nvn_call_cmd1(Cpu *c, uint64_t cmdbuf,
                                               uint32_t handle_va, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t slot_va = m_ldp32(m, 0x042e71c8u);
    uint64_t fn_va   = m_ld64(m, slot_va);
    if (__builtin_expect(fn_va == (uint64_t)s_va_nvnCommandBufferCallCommands &&
                         s_va_nvnCommandBufferCallCommands != 0u, 1)) {
        NvnCmdBufEx *cbx = nvn_resolve_cbx(m, (uint32_t)cmdbuf);
        if (__builtin_expect(cbx != NULL, 1)) {
            nvn_cbx_call_cmd1(cbx, m_ld64(m, handle_va));
            return;
        }
        c->x[0] = cmdbuf;
        c->x[1] = 1ull;
        c->x[2] = (uint64_t)handle_va;
        hle_nvnCommandBufferCallCommands(c);
        return;
    }
    c->x[0] = cmdbuf;
    c->x[1] = 1ull;
    c->x[2] = (uint64_t)handle_va;
    t27_call(c, fn_va, ret_lr);
}

// Direct-C NVN fast path for 0x028fa0e0 (nn::gfx::Buffer::GetGpuAddress)
ACNH_ALWAYS_INLINE void t27_call_028fa0e0(Cpu *c, uint64_t ret_lr) {
    (void)ret_lr;
    uint8_t *m       = c->mem;
    uint32_t buf_obj = (uint32_t)c->x[0];
    uint32_t out_va  = (uint32_t)c->x[1];
    c->x[0] = m_ld64(m, buf_obj + 8u);
    T27_CALL_NVN(c, 0x042e7890u, nvnBufferGetAddress, 0x028fa104ull);
    m_st64(m, out_va + 0u, c->x[0]);
    m_st64(m, out_va + 8u, 0ull);
}

// Direct-C NVN fast path for 0x028fa790 (nn::gfx::CommandBuffer::SetVertexBuffer)
ACNH_ALWAYS_INLINE void t27_call_028fa790(Cpu *c, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t cmd_ctx = (uint32_t)c->x[0];
    uint32_t slot    = (uint32_t)c->x[1];
    uint32_t addr_va = (uint32_t)c->x[2];
    uint64_t size    = c->x[4];
    c->x[0] = m_ld64(m, cmd_ctx + 0xb8u);
    c->x[1] = (uint64_t)slot;
    c->x[2] = m_ld64(m, addr_va);
    c->x[3] = size;
    T27_CALL_NVN(c, 0x04317be0u, nvnCommandBufferBindVertexBuffer, ret_lr);
}

// Direct-C NVN fast path for 0x02953320 (nn::g3d::ResMesh::DrawSubMesh -> DrawElementsInstanced)
ACNH_ALWAYS_INLINE void t27_call_02953320(Cpu *c, uint64_t ret_lr) {
    const uint8_t *m   = c->mem;
    uint32_t mesh      = (uint32_t)c->x[0];
    uint32_t cmd_ctx   = (uint32_t)c->x[1];
    uint32_t first_sm  = (uint32_t)c->x[2];
    uint32_t cnt_sm    = (uint32_t)c->x[3];
    uint32_t inst_cnt  = (uint32_t)c->x[4];

    uint32_t sub_arr   = m_ldp32(m, mesh + 0x00u);
    int32_t  last_idx  = (int32_t)(first_sm + cnt_sm - 1u);
    uint32_t first_off = m_ld32(m, (uint32_t)((int64_t)sub_arr + (int64_t)(int32_t)first_sm * 8ll));
    uint32_t last_ent  = (uint32_t)((int64_t)sub_arr + (int64_t)last_idx * 8ll);
    uint32_t last_off  = m_ld32(m, last_ent + 0u);
    uint32_t last_cnt  = m_ld32(m, last_ent + 4u);
    uint32_t shift     = m_ld32(m, mesh + 0x28u);
    int64_t  delta     = (int64_t)((uint64_t)last_off - (uint64_t)first_off);
    uint32_t total_cnt = last_cnt + (uint32_t)(delta >> (shift & 63u));

    uint32_t ibuf_obj  = m_ldp32(m, mesh + 0x10u);
    c->x[0] = m_ld64(m, ibuf_obj + 8u);
    T27_CALL_NVN(c, 0x042e7890u, nvnBufferGetAddress, 0x02953380ull);
    uint64_t idx_gpu   = c->x[0] + (uint64_t)first_off;

    uint32_t prim_raw  = m_ld32(m, mesh + 0x24u);
    uint32_t idx_fmt   = m_ld32(m, mesh + 0x28u);
    uint32_t base_vtx  = m_ld32(m, mesh + 0x30u);
    uint32_t prim_nvn  = m_ld32(m, 0x03a37830u + (prim_raw << 2));
    uint32_t type_nvn  = m_ld32(m, 0x03a37884u + (idx_fmt << 2));

    c->x[0] = m_ld64(m, cmd_ctx + 0xb8u);
    c->x[1] = (uint64_t)prim_nvn;
    c->x[2] = (uint64_t)type_nvn;
    c->x[3] = (uint64_t)total_cnt;
    c->x[4] = idx_gpu;
    c->x[5] = (uint64_t)base_vtx;
    c->x[6] = 0ull;
    c->x[7] = (uint64_t)inst_cnt;
    T27_CALL_NVN(c, 0x04317b50u, nvnCommandBufferDrawElementsInstanced, ret_lr);
}
ACNH_ALWAYS_INLINE void t27_call_02f86e40(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_02f86e40(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t27_call_02fb7d70(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_02fb7d70(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t27_call_02fb7de0(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_02fb7de0(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t27_call_0311cc80(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_0311cc80(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t27_call_02963cf0(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_02963cf0(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t27_call_02965ca0(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_02965ca0(c);
    c->x[30] = saved_lr;
}
#else
ACNH_ALWAYS_INLINE void t27_call_nvn_standalone(Cpu *c, uint32_t got_va, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t slot_va = m_ldp32(m, got_va);
    uint64_t fn_va   = m_ld64(m, slot_va);
    t27_call(c, fn_va, ret_lr);
}
#define T27_CALL_NVN(c, got_va, proc_name, ret_lr) \
    t27_call_nvn_standalone((c), (got_va), (ret_lr))
#define T27_CALL_NVN_LOOKUP(c, got_va, proc_name, ret_lr) \
    t27_call_nvn_standalone((c), (got_va), (ret_lr))
ACNH_ALWAYS_INLINE void t27_call_nvn_call_cmd1(Cpu *c, uint64_t cmdbuf,
                                               uint32_t handle_va, uint64_t ret_lr) {
    c->x[0] = cmdbuf;
    c->x[1] = 1ull;
    c->x[2] = (uint64_t)handle_va;
    t27_call_nvn_standalone(c, 0x042e71c8u, ret_lr);
}
ACNH_ALWAYS_INLINE void t27_tail_nvn_standalone(Cpu *c, uint32_t got_va) {
    const uint8_t *m = c->mem;
    uint32_t slot_va = m_ldp32(m, got_va);
    uint64_t fn_va   = m_ld64(m, slot_va);
    c->x[3] = fn_va;
    t27_tailcall(c, fn_va);
}
#define T27_TAIL_NVN_LOOKUP(c, got_va, proc_name) \
    t27_tail_nvn_standalone((c), (got_va))
ACNH_ALWAYS_INLINE void t27_call_01661000(Cpu *c, uint64_t ret_lr) { t27_call(c, 0x01661000ull, ret_lr); }
ACNH_ALWAYS_INLINE void t27_call_029ca9b0(Cpu *c, uint64_t ret_lr) { t27_call(c, 0x029ca9b0ull, ret_lr); }
ACNH_ALWAYS_INLINE void t27_tailcall_029ca9b0(Cpu *c) { t27_tailcall(c, 0x029ca9b0ull); }
ACNH_ALWAYS_INLINE void t27_call_02ae8410(Cpu *c, uint64_t ret_lr) { t27_call(c, 0x02ae8410ull, ret_lr); }
ACNH_ALWAYS_INLINE void t27_call_02ae82f0(Cpu *c, uint64_t ret_lr) { t27_call(c, 0x02ae82f0ull, ret_lr); }
ACNH_ALWAYS_INLINE void t27_call_028fa0e0(Cpu *c, uint64_t ret_lr) { t27_call(c, 0x028fa0e0ull, ret_lr); }
ACNH_ALWAYS_INLINE void t27_call_028fa790(Cpu *c, uint64_t ret_lr) { t27_call(c, 0x028fa790ull, ret_lr); }
ACNH_ALWAYS_INLINE void t27_call_02953320(Cpu *c, uint64_t ret_lr) { t27_call(c, 0x02953320ull, ret_lr); }
ACNH_ALWAYS_INLINE void t27_call_01176b10(Cpu *c, uint64_t ret_lr) { t27_call(c, 0x01176b10ull, ret_lr); }
ACNH_ALWAYS_INLINE void t27_call_02adc4e0(Cpu *c, uint64_t ret_lr) { t27_call(c, 0x02adc4e0ull, ret_lr); }
ACNH_ALWAYS_INLINE void t27_call_02f86e40(Cpu *c, uint64_t ret_lr) { t27_call(c, 0x02f86e40ull, ret_lr); }
ACNH_ALWAYS_INLINE void t27_call_02fb7d70(Cpu *c, uint64_t ret_lr) { t27_call(c, 0x02fb7d70ull, ret_lr); }
ACNH_ALWAYS_INLINE void t27_call_02fb7de0(Cpu *c, uint64_t ret_lr) { t27_call(c, 0x02fb7de0ull, ret_lr); }
ACNH_ALWAYS_INLINE void t27_call_0311cc80(Cpu *c, uint64_t ret_lr) { t27_call(c, 0x0311cc80ull, ret_lr); }
ACNH_ALWAYS_INLINE void t27_call_02b447c0(Cpu *c, uint64_t ret_lr) { t27_call(c, 0x02b447c0ull, ret_lr); }
ACNH_ALWAYS_INLINE void t27_call_02a08200(Cpu *c, uint64_t ret_lr) { t27_call(c, 0x02a08200ull, ret_lr); }
ACNH_ALWAYS_INLINE void t27_call_02ad0410(Cpu *c, uint64_t ret_lr) { t27_call(c, 0x02ad0410ull, ret_lr); }
ACNH_ALWAYS_INLINE void t27_call_02aeb550(Cpu *c, uint64_t ret_lr) { t27_call(c, 0x02aeb550ull, ret_lr); }
ACNH_ALWAYS_INLINE void t27_call_02ac1100(Cpu *c, uint64_t ret_lr) { t27_call(c, 0x02ac1100ull, ret_lr); }
ACNH_ALWAYS_INLINE void t27_call_02963cf0(Cpu *c, uint64_t ret_lr) { t27_call(c, 0x02963cf0ull, ret_lr); }
ACNH_ALWAYS_INLINE void t27_call_02965ca0(Cpu *c, uint64_t ret_lr) { t27_call(c, 0x02965ca0ull, ret_lr); }
#endif

// Native libm helpers under runtime; routed via PLT stub in standalone Unicorn test
ACNH_ALWAYS_INLINE float t27_atan2f(Cpu *c, float y, float x, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    v_set_f32_zero_hi(c, 0u, y);
    v_set_f32_zero_hi(c, 1u, x);
    t27_call(c, 0x0320e5a0ull, ret_lr);
    return v_get_f32(c, 0u);
#else
    (void)c;
    (void)ret_lr;
    return atan2f(y, x);
#endif
}

ACNH_ALWAYS_INLINE float t27_cosf(Cpu *c, float x, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    v_set_f32_zero_hi(c, 0u, x);
    t27_call(c, 0x0320e590ull, ret_lr);
    return v_get_f32(c, 0u);
#else
    (void)c;
    (void)ret_lr;
    return cosf(x);
#endif
}

// ============================================================================
// Group A — Top Pure Micro-Leaves, Wrapper & Havok Leaves (12 functions)
// ============================================================================

// 1. 0x02abd160 (4 insns):
//    ldrb w8, [x2, #0x2e0]; orr w8, w8, #0x20; strb w8, [x2, #0x2e0]; b 0x02abd170
void hle_game_02abd160(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x2 = (uint32_t)c->x[2];
    m_st8(m, x2 + 0x2e0u, (uint8_t)(m_ld8(m, x2 + 0x2e0u) | 0x20u));
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_02abd170(c);
#else
    t27_tailcall(c, 0x02abd170ull);
#endif
}

// 2. 0x02990780 (5 insns, pure leaf, 1.57% Island / 1.49% Title):
//    sead::BufferedSafeStringBase::assureTerminationImpl_
//    Named hle_game_t27_02990780 to avoid symbol collision with unregistered t3 helper.
ACNH_HOT_O3 void hle_game_t27_02990780(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t ptr = m_ldp32(m, x0 + 8u);
    int32_t cap = (int32_t)m_ld32(m, x0 + 0x10u);
    m_st8(m, (uint32_t)(ptr + (uint32_t)cap - 1u), 0u);
}

// 3. 0x0298b400 (15 insns, pure leaf, 1.08% Island):
//    sead::Mathf::atanIdx LUT
void hle_game_0298b400(Cpu *c) {
    const uint8_t *m = c->mem;
    float s0 = v_get_f32(c, 0u);
    int32_t w9 = t27_fcvtzs_fbits7_i32(s0);
    uint32_t tbl = m_ldp32(m, 0x04319678u);
    uint32_t ent = tbl + (uint32_t)(w9 * 8);
    float s1_lut = m_ldf32(m, ent + 4u);
    uint32_t w8_lut = m_ld32(m, ent);
    float s0_scaled = s0 * 128.0f;
    float s2 = (float)w9;
    float s3 = (s0_scaled - s2) * s1_lut;
    uint32_t w9_u = t27_fcvtzu_u32(s3);
    c->x[0] = (uint64_t)(uint32_t)(w8_lut + w9_u);
}

// 4. 0x029da180 (5 insns, pure leaf, 0.87% Island / 1.38% Title):
//    agl::TextureFormat pixel-size lookup: *(u8*)(0x03a57180 + (w1 << 2) + 2)
void hle_game_029da180(Cpu *c) {
    uint32_t w1 = (uint32_t)c->x[1];
    c->x[0] = (uint64_t)m_ld8(c->mem, 0x03a57180u + (w1 << 2) + 2u);
}

// 5. 0x01f59280 (1 insn thunk -> 0x014d7bf0 11i -> 0x01f58a10 31i -> 0x01ab4420 10i):
//    Fully inlined ZERO-call pure leaf! Checks if item id == 0xea79.
void hle_game_01f59280(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t w8 = (uint32_t)m_ld8(m, x0 + 3u);
    uint32_t w9 = (uint32_t)m_ld16(m, x0);
    uint32_t kind = w8 & 3u;
    uint32_t id;
    if (kind == 0u) {
        id = w9;
    } else if (w9 == 0x16a1u) {
        id = 0x16a1u;
    } else if (kind == 3u) {
        id = 0x1225u;
    } else if (kind == 2u) {
        id = 0x1180u;
    } else {
        // kind == 1: inlined 0x01ab4420((w8 >> 2) & 0xf)
        uint32_t idx = (w8 >> 2) & 0xfu;
        id = m_ld32(m, 0x039f859cu + (idx << 2));
    }
    c->x[0] = (id == 0xea79u) ? 1ull : 0ull;
}

// 6. 0x02c4cda0 (13 insns, pure leaf, 0.52% Island / 0.67% Title):
void hle_game_02c4cda0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t x1 = (uint32_t)c->x[1];
    uint32_t x8 = m_ldp32(m, x0 + 0x10u);
    int32_t w9_idx = (int32_t)m_ld32(m, x8 + 0x10u);
    uint32_t base = x8 + 0x18u;
    uint32_t slot = ((uint32_t)w9_idx < 2u) ? (base + (uint32_t)(w9_idx * 8)) : base;
    uint32_t key = m_ld32(m, x1) & 0x00ffffffu;
    uint32_t p1 = m_ldp32(m, slot);
    uint32_t p2 = m_ldp32(m, p1);
    uint32_t tbl = m_ldp32(m, p2 + 0x48u);
    c->x[0] = (uint64_t)m_ld32(m, tbl + (key << 2));
}

// 7. 0x0173cbd0 (79 insns, pure FP math + atan2f/cosf):
//    World curvature cylinder unbend (inverse of 0x0173ca90).
void hle_game_0173cbd0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    float s8  = m_ldf32(m, x0);
    float s10 = m_ldf32(m, x0 + 4u);
    float s9  = m_ldf32(m, x0 + 8u);

    uint32_t x19 = m_ldp32(m, 0x042d0780u);
    uint32_t mgr = m_ldp32(m, x19);
    uint32_t cfg = m_ldp32(m, mgr + 0x78u);
    if (cfg != 0u) {
        uint64_t saved_sp = c->sp;
        c->sp = saved_sp - 0x50ull;

        float s1_curv = m_ldf32(m, cfg + 0x40u);
        double d13 = u64_to_f64(0x401921fb60000000ull); // 6.2831854820251465
        double d2  = u64_to_f64(0x40ec200000000000ull); // 57600.0
        double d1  = d2 / ((double)s1_curv * d13);
        float s11  = (float)(d1 + (double)s10);

        float ang_raw = t27_atan2f(c, s11, s9, 0x0173cc3cull);
        float s12 = u32_to_f32(0x3fc90fdbu) - ang_raw; // pi/2 - atan2f(s11, s9)

        float cs = t27_cosf(c, s12, 0x0173cc50ull);
        if (cs == 0.0f) {
            cs = u32_to_f32(0x3a83126fu); // 0.001f
        }

        // Reload cfg (matches guest ldr [x19]; ldr [x8, #0x78])
        mgr = m_ldp32(m, x19);
        cfg = m_ldp32(m, mgr + 0x78u);
        float s4_blend = m_ldf32(m, cfg + 0x3cu);
        float s1_curv2 = m_ldf32(m, cfg + 0x40u);
        float s3_off   = m_ldf32(m, cfg + 0x38u);

        float s2_a = (s12 / (s1_curv2 * u32_to_f32(0x3c8efa35u))) * u32_to_f32(0x43200000u) - s3_off;
        double d6  = u64_to_f64(0xc0ec200000000000ull); // -57600.0
        double d1_b = d6 / ((double)s1_curv2 * d13);
        float s3_inv = 1.0f - s4_blend;
        double d5 = (double)(s10 * s3_inv);
        double d0 = ((double)(s11 / cs) + d1_b) * (double)s4_blend + d5;
        s10 = (float)d0;
        s9  = (s9 * s3_inv) + (s4_blend * s2_a);

        c->sp = saved_sp;
    }

    v_set_f32_zero_hi(c, 0u, s8);
    v_set_f32_zero_hi(c, 1u, s10);
    v_set_f32_zero_hi(c, 2u, s9);
}

// 8. 0x01f2c420 (36 insns, 0.70% Island):
//    Inlines 0x01f41b60 (8i pure leaf) -> fast-path exit in 3 cycles when unlocked!
void hle_game_01f2c420(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = x20 + 0x710u;
    uint32_t w21 = m_ld32(m, x20 + 0x26a40u);
    uint32_t w22 = m_ld8(m, x20 + 0x26a44u);

    // Inlined 0x01f41b60(x19): (x19[0] != 0 && x19[8] != 0)
    if (m_ld64(m, x19) == 0ull || m_ld64(m, x19 + 8u) == 0ull) {
        return;
    }

    if (w22 != 0u) {
        uint64_t saved_sp = c->sp;
        c->sp = saved_sp - 0x30ull;
        c->x[0] = (uint64_t)(x20 + 0x720u);
        t27_call(c, 0x029a25c0ull, 0x01f2c468ull);
        c->sp = saved_sp;
    }

    if (w21 == 2u) {
        c->x[0] = (uint64_t)x19;
        t27_tailcall(c, 0x01f41c00ull);
    } else if (w21 == 1u) {
        c->x[0] = (uint64_t)x19;
        t27_tailcall(c, 0x01f41b80ull);
    }
}

// 9. 0x0118f700 (83 insns, 0.50% Island / 0.75% Title):
//    BCSV/FieldParam bit lookup — fully inlines 0x0118f070 (82i) + 7 leaf getters -> ZERO calls!
ACNH_HOT_O3 void hle_game_0118f700(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x21_tbl = (uint32_t)c->x[0] + 8u;
    uint32_t w19_idx = (uint32_t)c->x[1];

    // Inlined 0x0118f070(x21_tbl, w19_idx) -> x19_row
    uint32_t x19_row = 0u;
    int32_t cnt_cached = (int32_t)m_ld32(m, x21_tbl + 0x1c0u);
    if (cnt_cached >= 1) {
        if ((uint32_t)cnt_cached > w19_idx) {
            uint32_t cap = m_ld32(m, x21_tbl + 0x1b0u);
            uint32_t arr = m_ldp32(m, x21_tbl + 0x1b8u);
            uint32_t slot = (cap > w19_idx) ? (uint32_t)((int32_t)w19_idx * 8) : 0u;
            x19_row = m_ldp32(m, arr + slot);
        }
    } else {
        // Inlined 0x02666670(x21_tbl)
        uint32_t b_ptr = m_ldp32(m, x21_tbl + 0xb0u);
        uint32_t x20_hdr = (b_ptr != 0u) ? m_ldp32(m, b_ptr + 8u) : 0u;
        if (x20_hdr != 0u) {
            uint32_t valid_cnt = m_ld32(m, x21_tbl + 0xc8u);
            int valid = 1;
            if (valid_cnt > w19_idx) {
                uint32_t flags_arr = m_ldp32(m, x21_tbl + 0xd0u);
                if (m_ld8(m, flags_arr + (uint32_t)(int32_t)w19_idx) == 0u) {
                    valid = 0;
                }
            }
            if (valid) {
                uint32_t n_rows = m_ld32(m, x20_hdr);
                if (n_rows > w19_idx) {
                    uint32_t stride = m_ld32(m, x20_hdr + 4u);
                    if (stride != 0u) {
                        uint32_t n_fields = (uint32_t)m_ld16(m, x20_hdr + 8u);
                        if (n_fields != 0u) {
                            uint32_t hdr_sz = (m_ld8(m, x20_hdr + 0xau) != 0u) ? 0x1cu : 0xcu;
                            uint32_t off = stride * w19_idx + (n_fields << 3) + hdr_sz;
                            x19_row = x20_hdr + off;
                        }
                    }
                }
            }
        }
    }

    if (x19_row == 0u || m_ld32(m, x19_row) == 0u) {
        c->x[0] = 0ull;
        return;
    }

    uint32_t x22_init = m_ldp32(m, 0x042d7210u);
    uint32_t x24_cache = m_ldp32(m, 0x042d7220u);

    for (;;) {
        if (m_ld8(m, x22_init) == 0u) {
            m_st8(m, x22_init, 1u);
            m_st64(m, x24_cache + 0x00u, ~0ull);
            m_st64(m, x24_cache + 0x08u, ~0ull);
            m_st64(m, x24_cache + 0x10u, ~0ull);
            m_st64(m, x24_cache + 0x18u, ~0ull);
            m_st64(m, x24_cache + 0x20u, ~0ull);
            m_st64(m, x24_cache + 0x28u, ~0ull);
            m_st64(m, x24_cache + 0x30u, ~0ull);
        } else {
            int32_t field_off = (int32_t)m_ld32(m, x24_cache + 0x24u);
            if (field_off >= 0) {
                uint64_t addr64 = (uint64_t)x19_row + (uint64_t)(int64_t)field_off;
                if (addr64 == 0ull || m_ld8(m, (uint32_t)addr64) == 0u) {
                    c->x[0] = 0ull;
                } else {
                    c->x[0] = 1ull;
                }
                return;
            }
            if (field_off != -1) {
                c->x[0] = 0ull;
                return;
            }
        }

        // Field lookup: inlined 0x02665e80 / 0x02665e60 / 0x02665e50
        uint32_t delta = m_ld32(m, x19_row);
        if (delta == 0u) {
            c->x[0] = 0ull;
            return;
        }
        uint32_t x21_hdr = x19_row - delta;
        uint32_t x20_fields = x21_hdr + ((m_ld8(m, x21_hdr + 0xau) == 0u) ? 0xcu : 0x1cu);
        uint32_t nf = (uint32_t)m_ld16(m, x21_hdr + 8u);
        m_st32(m, x24_cache + 0x24u, 0xfffffffeu); // -2
        if (nf == 0u) {
            c->x[0] = 0ull;
            return;
        }
        int found = 0;
        for (uint32_t k = 0u; k < nf; k++) {
            if (m_ld32(m, x20_fields + (k << 3)) == 0x5baf48a0u) {
                uint32_t val = m_ld32(m, x20_fields + (k << 3) + 4u);
                if (val == 0xffffffffu) val = 0u;
                m_st32(m, x24_cache + 0x24u, val);
                found = 1;
                break;
            }
        }
        if (!found || m_ld32(m, x19_row) == 0u) {
            c->x[0] = 0ull;
            return;
        }
    }
}

// 10. 0x03084330 (91 insns, 0.50% PC):
//     hclClothState::updateAabb — direct HLE monitor calls + pure SIMD AABB loop.
void hle_game_03084330(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    uint32_t tls_key_ptr = m_ldp32(m, 0x0432a848u);
    c->x[0] = (uint64_t)m_ld16(m, tls_key_ptr);
    t27_call_02f86e40(c, 0x03084354ull);
    uint64_t x20_mon = c->x[0];
    if (x20_mon != 0ull) {
        c->x[0] = x20_mon;
        c->x[1] = 0x0399113eull;
        t27_call_02fb7d70(c, 0x0308436cull);
    }

    uint32_t const_base = m_ldp32(m, 0x043275e0u);
    float v1[4], v0[4], v2[4], v3[4], v4[4], v5[4];
    for (int k = 0; k < 4; k++) {
        v1[k] = m_ldf32(m, const_base + 0x240u + (uint32_t)(k << 2));
        v0[k] = t27_fneg_f32(v1[k]);
        v2[k] = v1[k];
        v3[k] = v1[k];
        v4[k] = v0[k];
        v5[k] = v0[k];
    }

    int32_t w9_cnt = (int32_t)m_ld32(m, x19 + 0x28u);
    uint32_t x8_state = m_ldp32(m, x19 + 0x18u);
    if (w9_cnt >= 1) {
        uint32_t x13_inv = m_ldp32(m, x8_state + 0x40u) + 4u;
        uint32_t x10_flg = m_ldp32(m, x8_state + 0xe8u);
        uint32_t x11_prv = m_ldp32(m, x19 + 0x30u);
        uint32_t x12_pos = m_ldp32(m, x19 + 0x20u);

        for (int32_t i = 0; i < w9_cnt; i++) {
            float q16[4];
            q16[0] = m_ldf32(m, x12_pos + 0u);
            q16[1] = m_ldf32(m, x12_pos + 4u);
            q16[2] = m_ldf32(m, x12_pos + 8u);
            q16[3] = m_ldf32(m, x12_pos + 12u);
            uint32_t w14 = m_ld32(m, x10_flg);

            int do_ext = (w14 != 0u);
            if (!do_ext) {
                float s17 = m_ldf32(m, x13_inv);
                // fcmp s17, #0.0; b.eq skip -> skip iff s17 == 0.0f (false on NaN)
                if (!(s17 == 0.0f)) do_ext = 1;
            }
            if (do_ext) {
                for (int k = 0; k < 4; k++) {
                    float q18k = m_ldf32(m, x11_prv + (uint32_t)(k << 2));
                    float diff = q16[k] - q18k;
                    float p05 = q18k + diff * 0.5f;
                    float p15 = q18k + diff * 1.5f;
                    v2[k] = t27_fmin_f32(t27_fmin_f32(v2[k], p05), p15);
                    v5[k] = t27_fmax_f32(t27_fmax_f32(v5[k], p05), p15);
                    if ((w14 & 0x80000000u) != 0u) {
                        v3[k] = t27_fmin_f32(t27_fmin_f32(v3[k], p05), p15);
                        v4[k] = t27_fmax_f32(t27_fmax_f32(v4[k], p05), p15);
                    }
                }
            }
            for (int k = 0; k < 4; k++) {
                v1[k] = t27_fmin_f32(v1[k], q16[k]);
                v0[k] = t27_fmax_f32(v0[k], q16[k]);
            }
            x12_pos += 0x10u;
            x11_prv += 0x10u;
            x10_flg += 4u;
            x13_inv += 0x10u;
        }
    }

    uint32_t x9_ov = m_ldp32(m, x19 + 0x258u);
    uint32_t pad_obj = (x9_ov == 0u) ? (x8_state + 0x140u) : x9_ov;
    float pad = m_ldf32(m, pad_obj + 0x14u);

    for (int k = 0; k < 4; k++) {
        uint32_t off = (uint32_t)(k << 2);
        m_stf32(m, x19 + 0x60u + off, v1[k]);
        m_stf32(m, x19 + 0x70u + off, v0[k]);
        m_stf32(m, x19 + 0xb0u + off, v3[k] - pad);
        m_stf32(m, x19 + 0xc0u + off, v4[k] + pad);
        m_stf32(m, x19 + 0x80u + off, v2[k] - pad);
        m_stf32(m, x19 + 0x90u + off, v5[k] + pad);
    }

    if (x20_mon != 0ull) {
        c->x[0] = x20_mon;
        c->x[1] = 0x0396dc87ull;
        t27_call_02fb7de0(c, 0x0308448cull);
    }

    c->sp = saved_sp;
}

// 11. 0x030b59a0 (72 insns, 0.38% PC):
//     hclStretchLinkConstraintSet::solve — exact ARM64 frsqrte/frsqrts + direct HLE monitor calls.
void hle_game_030b59a0(Cpu *c) {
    float s0_stiff_scale = v_get_f32(c, 0u);
    if (s0_stiff_scale <= 0.0f) {
        return;
    }

    uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x21_pos = m_ldp32(m, (uint32_t)c->x[1] + 0x20u);
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;

    uint32_t tls_key_ptr = m_ldp32(m, 0x0432a848u);
    c->x[0] = (uint64_t)m_ld16(m, tls_key_ptr);
    t27_call_02f86e40(c, 0x030b59d8ull);
    uint64_t x19_mon = c->x[0];
    if (x19_mon != 0ull) {
        c->x[0] = x19_mon;
        c->x[1] = 0x03955332ull;
        t27_call_02fb7d70(c, 0x030b59f0ull);
    }

    int32_t cnt = (int32_t)m_ld32(m, x20 + 0x30u);
    if (cnt >= 1) {
        uint32_t x9 = m_ldp32(m, x20 + 0x28u);
        for (int32_t i = 0; i < cnt; i++) {
            uint32_t idx0 = (uint32_t)m_ld16(m, x9);
            uint32_t idx1 = (uint32_t)m_ld16(m, x9 + 2u);
            float rest_len = m_ldf32(m, x9 + 4u);
            float stiff = m_ldf32(m, x9 + 8u);

            uint32_t p0 = x21_pos + (idx0 << 4);
            uint32_t p1 = x21_pos + (idx1 << 4);

            float a0 = m_ldf32(m, p0 + 0u);
            float a1 = m_ldf32(m, p0 + 4u);
            float a2 = m_ldf32(m, p0 + 8u);
            float a3 = m_ldf32(m, p0 + 12u);

            float b0 = m_ldf32(m, p1 + 0u);
            float b1 = m_ldf32(m, p1 + 4u);
            float b2 = m_ldf32(m, p1 + 8u);
            float b3 = m_ldf32(m, p1 + 12u);

            float d0 = b0 - a0;
            float d1 = b1 - a1;
            float d2 = b2 - a2;
            float d3 = b3 - a3;

            float dist_sq = (d0 * d0 + d1 * d1) + d2 * d2;
            float inv_len = t27_arm_rsqrt1_safe_f32(dist_sq);
            float len = dist_sq * inv_len;
            float diff = t27_fmin_f32(rest_len - len, 0.0f);
            float scale = s0_stiff_scale * (diff * stiff);

            m_stf32(m, p1 + 0u,  b0 + scale * (d0 * inv_len));
            m_stf32(m, p1 + 4u,  b1 + scale * (d1 * inv_len));
            m_stf32(m, p1 + 8u,  b2 + scale * (d2 * inv_len));
            m_stf32(m, p1 + 12u, b3 + scale * (d3 * inv_len));

            x9 += 0xcu;
        }
    }

    if (x19_mon != 0ull) {
        c->x[0] = x19_mon;
        c->x[1] = 0x0396dc87ull;
        t27_call_02fb7de0(c, 0x030b5aacull);
    }

    c->sp = saved_sp;
}

// 12. 0x030a31b0 (96 insns, 0.33% PC):
//     hclTransformSet::applyToParticles — direct HLE monitor calls + pure SIMD transform loop.
void hle_game_030a31b0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    uint32_t x22_tls = m_ldp32(m, 0x0432a848u);
    c->x[0] = (uint64_t)m_ld16(m, x22_tls);
    t27_call_02f86e40(c, 0x030a31dcull);
    if (c->x[0] != 0ull) {
        c->x[1] = 0x0394f8beull;
        t27_call_02fb7d70(c, 0x030a31ecull);
    }

    uint32_t st = m_ldp32(m, x20 + 0x18u);
    uint32_t has_prev = m_ld32(m, st + 0x58u);
    int32_t cnt = (int32_t)m_ld32(m, x21 + 0x50u);

    if (cnt >= 1) {
        if (has_prev != 0u) {
            int64_t idx = 0;
            uint32_t off = 0u;
            do {
                uint32_t pairs = m_ldp32(m, x21 + 0x48u) + off;
                uint32_t stride = (uint32_t)m_ld8(m, x19 + 0x24u);
                float c0[4], c1[4], c2[4], c3[4];
                for (int k = 0; k < 4; k++) {
                    uint32_t ko = (uint32_t)(k << 2);
                    c0[k] = m_ldf32(m, x19 + 0x90u + ko);
                    c1[k] = m_ldf32(m, x19 + 0xa0u + ko);
                    c2[k] = m_ldf32(m, x19 + 0xb0u + ko);
                    c3[k] = m_ldf32(m, x19 + 0xc0u + ko);
                }
                uint32_t src_base = m_ldp32(m, x19 + 0x18u);
                uint32_t i0 = (uint32_t)m_ld16(m, pairs);
                uint32_t i1 = (uint32_t)m_ld16(m, pairs + 2u);
                uint32_t src_va = src_base + stride * i0;
                float vx = m_ldf32(m, src_va + 0u);
                float vy = m_ldf32(m, src_va + 4u);
                float vz = m_ldf32(m, src_va + 8u);

                uint32_t pos_arr = m_ldp32(m, x20 + 0x20u);
                uint32_t prv_arr = m_ldp32(m, x20 + 0x30u);
                uint32_t boff = i1 << 4;
                m_st64(m, prv_arr + boff,      m_ld64(m, pos_arr + boff));
                m_st64(m, prv_arr + boff + 8u, m_ld64(m, pos_arr + boff + 8u));

                uint32_t i1_b = (uint32_t)m_ld16(m, pairs + 2u);
                uint32_t pos_arr2 = m_ldp32(m, x20 + 0x20u);
                uint32_t dst_va = pos_arr2 + (i1_b << 4);
                for (int k = 0; k < 4; k++) {
                    float res = ((c3[k] + c0[k] * vx) + c1[k] * vy) + c2[k] * vz;
                    m_stf32(m, dst_va + (uint32_t)(k << 2), res);
                }

                idx++;
                off += 4u;
            } while (idx < (int64_t)(int32_t)m_ld32(m, x21 + 0x50u));
        } else {
            int64_t idx = 0;
            uint32_t off = 0u;
            do {
                uint32_t pairs = m_ldp32(m, x21 + 0x48u) + off;
                float c0[4], c1[4], c2[4], c3[4];
                for (int k = 0; k < 4; k++) {
                    uint32_t ko = (uint32_t)(k << 2);
                    c0[k] = m_ldf32(m, x19 + 0x90u + ko);
                    c1[k] = m_ldf32(m, x19 + 0xa0u + ko);
                    c2[k] = m_ldf32(m, x19 + 0xb0u + ko);
                    c3[k] = m_ldf32(m, x19 + 0xc0u + ko);
                }
                uint32_t i0 = (uint32_t)m_ld16(m, pairs);
                uint32_t stride = (uint32_t)m_ld8(m, x19 + 0x24u);
                uint32_t src_base = m_ldp32(m, x19 + 0x18u);
                uint32_t src_va = src_base + stride * i0;
                float vx = m_ldf32(m, src_va + 0u);
                float vy = m_ldf32(m, src_va + 4u);
                float vz = m_ldf32(m, src_va + 8u);

                uint32_t prv_arr = m_ldp32(m, x20 + 0x30u);
                uint32_t i1 = (uint32_t)m_ld16(m, pairs + 2u);
                float out[4];
                for (int k = 0; k < 4; k++) {
                    out[k] = ((c3[k] + c0[k] * vx) + c1[k] * vy) + c2[k] * vz;
                    m_stf32(m, prv_arr + (i1 << 4) + (uint32_t)(k << 2), out[k]);
                }

                uint32_t i1_b = (uint32_t)m_ld16(m, pairs + 2u);
                uint32_t pos_arr = m_ldp32(m, x20 + 0x20u);
                for (int k = 0; k < 4; k++) {
                    m_stf32(m, pos_arr + (i1_b << 4) + (uint32_t)(k << 2), out[k]);
                }

                idx++;
                off += 4u;
            } while (idx < (int64_t)(int32_t)m_ld32(m, x21 + 0x50u));
        }
    }

    c->x[0] = (uint64_t)m_ld16(m, x22_tls);
    t27_call_02f86e40(c, 0x030a3304ull);
    c->sp = saved_sp;
    if (c->x[0] != 0ull) {
        c->x[1] = 0x0396dc87ull;
#ifndef GAME_HOT_HLE_STANDALONE
        hle_game_02fb7de0(c);
#else
        t27_tailcall(c, 0x02fb7de0ull);
#endif
    }
}

// ============================================================================
// Group B — COLD RPL Monsters (`main_p0..8`, 12 functions)
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t27_call_ext(Cpu *c, void (*fn)(Cpu *), uint64_t addr, uint64_t ret_lr) {
    (void)addr;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}
#else
#define t27_call_ext(c, fn, addr, ret_lr) t27_call((c), (addr), (ret_lr))
#endif

// Static PC-table of verified 1-insn `ret` (0xd65f03c0) vtable[+0x48] slots across
// WorldMgr subsystem vtables (NEVER reads guest memory below GUEST_LO = 0x03200000!).
ACNH_ALWAYS_INLINE int t27_is_worldmgr_v48_noop(uint64_t fn) {
    if ((fn >> 32) != 0ull) return 0;
    uint32_t p = (uint32_t)fn;
    if (p == 0x01661b70u) return 1; // 26 WorldMgr subsystems (hottest!)
    switch (p) {
    case 0x01660db0u:
    case 0x0173b880u:
    case 0x0175e2f0u:
    case 0x0178df20u:
    case 0x01791640u:
    case 0x01797c30u:
    case 0x0179cf20u:
    case 0x017a20b0u:
        return 1;
    default:
        return 0;
    }
}

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
// Wave M M3.2: Exact inlined 0x0175b510 -> 0x01794ea0(worldMgr, 1/4/2, 0) -> 0x02a250f0 fast-path
ACNH_ALWAYS_INLINE void t27_inline_01794ea0_zero(
    Cpu *c, uint32_t world_mgr, uint32_t idx, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    if (world_mgr == 0u || m_ld64(m, world_mgr + 0x58u) == 0ull) return;
    uint32_t arr = m_ldp32(m, m_ldp32(m, 0x042e8158u));
    uint32_t cnt = m_ld32(m, arr + 0x20u);
    uint32_t buf = m_ldp32(m, arr + 0x28u);
    uint32_t k   = (cnt > idx) ? idx : 0u;
    uint32_t sub = m_ldp32(m, buf + (k << 3));
    if (sub == 0u) return;
    if (__builtin_expect((m_ld8(m, sub + 0x88u) & 2u) == 0u, 1)) return;
    c->x[0] = (uint64_t)sub;
    c->x[1] = 0ull;
    t27_call(c, 0x02a250f0ull, ret_lr);
}

static void t27_inline_0175b510(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t slot = m_ldp32(m, 0x042d0780u);
    t27_inline_01794ea0_zero(c, m_ldp32(m, slot), 1u, 0x0175b534ull);
    t27_inline_01794ea0_zero(c, m_ldp32(m, slot), 4u, 0x0175b544ull);
    t27_inline_01794ea0_zero(c, m_ldp32(m, slot), 2u, 0x0175b558ull);
}
#endif

// 13. 0x01794d20 (17 insns, main_p1, 4.60% incl = 2.2 ms Island):
//     WorldMgr::calcAllSubsystems — clears [x0+0x140], dispatches up to 32 vtable[+0x48] slots.
void hle_game_01794d20(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    m_st32(m, self + 0x140u, 0u);
    uint32_t arr = self + 0x40u;
    for (uint32_t off = 0u; off < 0x100u; off += 8u) {
        uint64_t obj64 = m_ld64(m, arr + off);
        if (obj64 != 0ull) {
            uint32_t vt = m_ldp32(m, (uint32_t)obj64);
            uint64_t fn = m_ld64(m, vt + 0x48u);
            c->x[0] = obj64;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
            if (__builtin_expect((fn >> 32) == 0ull, 1)) {
                switch ((uint32_t)fn) {
                case 0x01661b70u:
                case 0x01660db0u:
                case 0x0173b880u:
                case 0x0175e2f0u:
                case 0x0178df20u:
                case 0x01791640u:
                case 0x01797c30u:
                case 0x0179cf20u:
                case 0x017a20b0u:
                    break;
                case 0x0175b510u:
                    t27_inline_0175b510(c);
                    break;
                case 0x02c5ceb0u:
                    t27_call_ext(c, hle_game_02c5ceb0, 0x02c5ceb0ull, 0x01794d4cull);
                    break;
                default:
                    t27_call(c, fn, 0x01794d4cull);
                    break;
                }
            } else {
                t27_call(c, fn, 0x01794d4cull);
            }
#else
            if (!t27_is_worldmgr_v48_noop(fn)) {
                t27_call(c, fn, 0x01794d4cull);
            }
#endif
        }
    }

    c->sp = saved_sp;
}

// 14. 0x01055e20 (109 insns, main_p0, 0.64% Island / 0.80% Title):
//     StateMachine/Action cleanup loop — inlines 0x02967c60 (list unlink) & memcpy.
void hle_game_01055e20(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x23 = m_ldp32(m, x19 + 0x298u);
    if (x23 == 0u) return;
    uint32_t w24 = m_ld32(m, x19 + 0x290u);
    if (w24 == 0u) return;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x60ull;

    uint8_t term = m_ld8(m, m_ldp32(m, 0x042d0660u));
    const uint32_t x20_src = 0x0392964bu;

    for (uint32_t i = 0u; i < w24; i++) {
        uint32_t x28 = x23 + i * 0x108u;
        uint32_t x22 = x28 + 0x10u;
        if (m_ld64(m, x22) == 0ull && m_ld64(m, x28 + 8u) == 0ull) {
            continue;
        }
        uint32_t x21 = x28 + 0x18u;
        c->x[0] = (uint64_t)x21;
        t27_call(c, 0x010c6870ull, 0x01055e98ull);

        uint8_t st = m_ld8(m, x28);
        int8_t st_s = (int8_t)st;
        if (st_s < 1) {
            continue;
        }
        if (st == 1u) {
            m_st8(m, x28, 2u);
            continue;
        }
        if (st != 2u) {
            continue;
        }
        if (m_ld64(m, x22) == 0ull && m_ld64(m, x28 + 8u) == 0ull) {
            continue;
        }

        // Inlined 0x02967c60(x28 + (int32_t)*(x19 + 0x28c)): doubly-linked list unlink
        {
            int32_t node_off = (int32_t)m_ld32(m, x19 + 0x28cu);
            uint32_t node = x28 + (uint32_t)node_off;
            uint64_t prev = m_ld64(m, node);
            uint64_t next = m_ld64(m, node + 8u);
            if (prev != 0ull) {
                m_st64(m, (uint32_t)prev + 8u, next);
            }
            next = m_ld64(m, node + 8u);
            if (next != 0ull) {
                m_st64(m, (uint32_t)next, m_ld64(m, node));
            }
            m_st64(m, node, 0ull);
            m_st64(m, node + 8u, 0ull);
        }

        m_st32(m, x19 + 0x288u, m_ld32(m, x19 + 0x288u) - 1u);

        uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d05f8u));
        c->x[0] = (uint64_t)mgr;
        c->x[1] = (uint64_t)x21;
        c->x[2] = 0ull;
        t27_call(c, 0x010c7b90ull, 0x01055f14ull);

        uint32_t dst_str = m_ldp32(m, x28 + 0x68u);
        if (dst_str != x20_src) {
            uint32_t len = 0u;
            for (;;) {
                if (m_ld8(m, x20_src + len) == term) break;
                if (m_ld8(m, x20_src + len + 1u) == term) { len += 1u; break; }
                if (m_ld8(m, x20_src + len + 2u) == term) { len += 2u; break; }
                uint32_t chk = len + 2u;
                len += 3u;
                if ((chk >> 19) != 0u) {
                    len = 0u;
                    break;
                }
            }
            int32_t cap = (int32_t)m_ld32(m, x28 + 0x70u);
            int32_t copy_len = ((int32_t)len < cap) ? (int32_t)len : (cap - 1);
            if (copy_len > 0) {
                memcpy(m + dst_str, m + x20_src, (size_t)(uint32_t)copy_len);
            }
            m_st8(m, dst_str + (uint32_t)copy_len, term);
        }

        m_st32(m, x28 + 0xf8u, 0u);
        m_st8(m, x28, 0u);
    }

    c->sp = saved_sp;
}

// ============================================================================
// Shared pure-leaf helpers for the 5 COLD FieldCol `main_p0` functions
// ============================================================================

// Exact inlined 0x0152b4c0(grid_pos, out_x, out_z):
//   if (grid_pos) { *out_x = (float)i32[+8] * 5.0f; *out_z = (float)i32[+12] * 5.0f; }
ACNH_ALWAYS_INLINE void t27_grid_to_xz(const uint8_t *m, uint32_t grid_pos, float *out_x, float *out_z) {
    *out_x = (float)(int32_t)m_ld32(m, grid_pos + 8u) * 5.0f;
    *out_z = (float)(int32_t)m_ld32(m, grid_pos + 12u) * 5.0f;
}

// Exact inlined 0x01186c60: (val == 8 || val == 0x1c) ? 1 : 0
ACNH_ALWAYS_INLINE uint32_t t27_is_attr_8_or_1c(uint32_t val) {
    return (val == 8u || val == 0x1cu) ? 1u : 0u;
}

// Exact inlined 0x01186ba0: (val != 0x1c && val != 8) ? 1 : 0
ACNH_ALWAYS_INLINE uint32_t t27_is_attr_not_8_1c(uint32_t val) {
    return (val != 0x1cu && val != 8u) ? 1u : 0u;
}

// Helper to invoke 0x01176b10 (hle_game_01176b10) with 4 Vec3s on guest stack.
ACNH_ALWAYS_INLINE void t27_fieldcol_call_quad(
    Cpu *c, uint8_t *m, uint32_t sp,
    uint32_t x19_col, uint32_t v0_off, uint32_t v1_off, uint32_t v2_off, uint32_t v3_off,
    uint32_t flags_w5, uint8_t flag_sp8, uint64_t ret_lr)
{
    uint32_t g_ptr = m_ldp32(m, 0x042d1c88u);
    uint32_t w6_val = m_ld32(m, g_ptr);
    m_st8(m, sp, 0u);
    m_st8(m, sp + 8u, flag_sp8);
    c->x[0] = (uint64_t)x19_col;
    c->x[1] = (uint64_t)(sp + v0_off);
    c->x[2] = (uint64_t)(sp + v1_off);
    c->x[3] = (uint64_t)(sp + v2_off);
    c->x[4] = (uint64_t)(sp + v3_off);
    c->x[5] = (uint64_t)flags_w5;
    c->x[6] = (uint64_t)w6_val;
    c->x[7] = 0ull;
    t27_call_01176b10(c, ret_lr);
}

// 15. 0x011743b0 (179 insns, main_p0):
//     FieldCol::queryEdgeWall — direct-calls hle_game_01176b10, inlines 0x0152b4c0 & 0x01186c60.
void hle_game_011743b0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t x20 = (uint32_t)c->x[2];
    uint32_t x22 = (uint32_t)c->x[3];
    uint32_t x4  = (uint32_t)c->x[4];
    uint32_t w5  = (uint32_t)c->x[5];
    uint32_t w6  = (uint32_t)c->x[6];

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0xa0ull);
    c->sp = (uint64_t)sp;

    uint32_t w8_sw = w5 - 1u;
    uint32_t w23_mode = 0u;
    int do_mode_quad = 0;
    int do_slope_quad = 0;

    if (w8_sw <= 3u) {
        // Jump table at 0x039ee41c: [25->0x1174468(mode=3), 24->0x1174464(mode=2), 0->0x1174404(mode=5), 2->0x117440c]
        if (w8_sw == 0u) {
            w23_mode = 3u;
            do_mode_quad = 1;
        } else if (w8_sw == 1u) {
            w23_mode = 2u;
            do_mode_quad = 1;
        } else if (w8_sw == 2u) {
            w23_mode = 5u;
            do_mode_quad = 1;
        } else {
            // w8_sw == 3 -> 0x0117440c
            float s2 = m_ldf32(m, x20 + 4u);
            float s3 = m_ldf32(m, x20 + 8u);
            float s1 = m_ldf32(m, x22 + 4u);
            float s0 = m_ldf32(m, x22 + 8u);
            float d0 = s0 - s2;
            float d1 = s1 - s3;
            if (d0 > 1.25f || d1 > 1.25f) {
                do_slope_quad = 1;
            } else {
                float s4 = m_ldf32(m, x20);
                float mn = (s4 < s2) ? ((s4 < s3) ? s4 : s3) : ((s2 < s3) ? s2 : s3);
                float mx = (s4 > s2) ? ((s4 > s3) ? s4 : s3) : ((s2 > s3) ? s2 : s3);
                float thr = m_ldf32(m, x21 + 0x28u);
                if ((mx - mn) < thr) {
                    // 0x0117462c: fcmp d1, -1.25; fccmp d0, -1.25, #8, pl; cinc w23, #1, pl
                    w23_mode = (!(d1 < -1.25f) && !(d0 < -1.25f)) ? 2u : 1u;
                } else {
                    w23_mode = 2u;
                }
                do_mode_quad = 1;
            }
        }
    } else {
        // 0x011744fc
        float s4 = m_ldf32(m, x20 + 4u);
        float s5 = m_ldf32(m, x20 + 8u);
        float s0 = m_ldf32(m, x22 + 4u);
        float s1 = m_ldf32(m, x22 + 8u);
        float d3 = s1 - s4;
        float d2 = s0 - s5;
        if (d3 > 1.25f || d2 > 1.25f) {
            do_slope_quad = 1;
        } else {
            float s6 = m_ldf32(m, x20);
            float mn = (s6 < s4) ? ((s6 < s5) ? s6 : s5) : ((s4 < s5) ? s4 : s5);
            float mx = (s6 > s4) ? ((s6 > s5) ? s6 : s5) : ((s4 > s5) ? s4 : s5);
            float thr = m_ldf32(m, x21 + 0x28u);
            if ((mx - mn) < thr) {
                if (d3 < -1.25f || d2 < -1.25f) {
                    w23_mode = 1u;
                    do_mode_quad = 1;
                } else {
                    // 0x01174644
                    float s2_b = m_ldf32(m, x22);
                    float mn2 = (s2_b < s0) ? ((s2_b < s1) ? s2_b : s1) : ((s0 < s1) ? s0 : s1);
                    float mx2 = (s2_b > s0) ? ((s2_b > s1) ? s2_b : s1) : ((s0 > s1) ? s0 : s1);
                    if (!((mx2 - mn2) < thr)) {
                        w23_mode = 2u;
                        do_mode_quad = 1;
                    }
                }
            }
        }
    }

    if (do_mode_quad) {
        float gx, gz;
        t27_grid_to_xz(m, x4, &gx, &gz);
        uint32_t w10_x = f32_to_u32(gx);
        uint32_t w9_z  = f32_to_u32(gz);
        float gx2 = m_ldf32(m, x21 + 0x20u) + gx;
        uint32_t y_hi = m_ld32(m, x20 + 8u);
        uint32_t y_lo = m_ld32(m, x20 + 4u);

        m_st32(m, sp + 0x40u, w10_x); m_st32(m, sp + 0x44u, y_hi); m_st32(m, sp + 0x48u, w9_z);
        m_stf32(m, sp + 0x30u, gx2);  m_st32(m, sp + 0x34u, y_lo); m_st32(m, sp + 0x38u, w9_z);
        m_stf32(m, sp + 0x20u, gx2);  m_st32(m, sp + 0x24u, y_lo); m_st32(m, sp + 0x28u, w9_z);
        m_st32(m, sp + 0x10u, w10_x); m_st32(m, sp + 0x14u, y_hi); m_st32(m, sp + 0x18u, w9_z);

        uint32_t flags_w5 = (w23_mode == 3u) ? 0x10u : ((w23_mode == 5u) ? 0x400u : 8u);
        t27_fieldcol_call_quad(c, m, sp, x19, 0x40u, 0x30u, 0x20u, 0x10u, flags_w5, 0u, 0x01174614ull);
    } else if (do_slope_quad) {
        float gx, gz;
        t27_grid_to_xz(m, x4, &gx, &gz);
        uint32_t w9_x = f32_to_u32(gx);
        uint32_t w8_z = f32_to_u32(gz);
        float gx2 = m_ldf32(m, x21 + 0x20u) + gx;

        m_st32(m, sp + 0x40u, w9_x); m_st32(m, sp + 0x44u, m_ld32(m, x20 + 8u)); m_st32(m, sp + 0x48u, w8_z);
        m_stf32(m, sp + 0x30u, gx2); m_st32(m, sp + 0x34u, m_ld32(m, x20 + 4u)); m_st32(m, sp + 0x38u, w8_z);
        m_stf32(m, sp + 0x20u, gx2); m_st32(m, sp + 0x24u, m_ld32(m, x22 + 8u)); m_st32(m, sp + 0x28u, w8_z);
        m_st32(m, sp + 0x10u, w9_x); m_st32(m, sp + 0x14u, m_ld32(m, x22 + 4u)); m_st32(m, sp + 0x18u, w8_z);

        uint8_t sp8 = (m_ld8(m, x19 + 0x4c99u) != 0u) ? (uint8_t)t27_is_attr_8_or_1c(w6) : 0u;
        t27_fieldcol_call_quad(c, m, sp, x19, 0x40u, 0x30u, 0x20u, 0x10u, 4u, sp8, 0x01174614ull);
    }

    c->sp = saved_sp;
}

// 16. 0x011758e0 (289 insns, main_p0): FieldCol::queryCornerNW
void hle_game_011758e0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t x20 = (uint32_t)c->x[2];
    uint32_t x22 = (uint32_t)c->x[3];
    uint32_t w4  = (uint32_t)c->x[4];
    uint32_t w5  = (uint32_t)c->x[5];

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0xc0ull);
    c->sp = (uint64_t)sp;

    float h00 = m_ldf32(m, x20 + 0x00u);
    float h08 = m_ldf32(m, x20 + 0x08u);
    float h0c = m_ldf32(m, x20 + 0x0cu);
    float h10 = m_ldf32(m, x20 + 0x10u);
    float d0 = h0c - h00;
    float d1 = h10 - h08;

    if (d0 > 1.25f || d1 > 1.25f) {
        float gx, gz;
        t27_grid_to_xz(m, x22, &gx, &gz);
        float half = m_ldf32(m, x21 + 0x24u);
        float x_hi = gx + half;
        float z_hi = half + gz;
        float x_lo = x_hi - half;
        float z_lo = z_hi - half;

        m_stf32(m, sp + 0x50u, x_hi); m_st32(m, sp + 0x54u, m_ld32(m, x20 + 0x00u)); m_stf32(m, sp + 0x58u, z_hi);
        m_stf32(m, sp + 0x40u, x_lo); m_st32(m, sp + 0x44u, m_ld32(m, x20 + 0x08u)); m_stf32(m, sp + 0x48u, z_lo);
        m_stf32(m, sp + 0x30u, x_lo); m_st32(m, sp + 0x34u, m_ld32(m, x20 + 0x10u)); m_stf32(m, sp + 0x38u, z_lo);
        m_stf32(m, sp + 0x20u, x_hi); m_st32(m, sp + 0x24u, m_ld32(m, x20 + 0x0cu)); m_stf32(m, sp + 0x28u, z_hi);

        uint32_t attr = w5 & 0xffu;
        uint8_t sp8 = (m_ld8(m, x19 + 0x4c99u) != 0u) ? (uint8_t)t27_is_attr_8_or_1c(attr) : 0u;
        t27_fieldcol_call_quad(c, m, sp, x19, 0x50u, 0x40u, 0x30u, 0x20u, 4u, sp8, 0x01175b60ull);

        if (t27_is_attr_not_8_1c(attr)) {
            float rx = m_ldf32(m, sp + 0x40u);
            float rz = m_ldf32(m, sp + 0x48u);
            float h2 = m_ldf32(m, x21 + 0x24u);
            float rx2 = h2 + rx;
            float rz2 = h2 + rz;
            uint32_t y10 = m_ld32(m, x20 + 0x10u);
            uint32_t y0c = m_ld32(m, x20 + 0x0cu);

            m_stf32(m, sp + 0x50u, rx);  m_st32(m, sp + 0x54u, y10); m_stf32(m, sp + 0x58u, rz);
            m_stf32(m, sp + 0x40u, rx2); m_st32(m, sp + 0x44u, y0c); m_stf32(m, sp + 0x48u, rz2);
            m_stf32(m, sp + 0x30u, rx2); m_st32(m, sp + 0x34u, y0c); m_stf32(m, sp + 0x38u, rz2);
            m_stf32(m, sp + 0x20u, rx);  m_st32(m, sp + 0x24u, y10); m_stf32(m, sp + 0x28u, rz);

            t27_fieldcol_call_quad(c, m, sp, x19, 0x50u, 0x40u, 0x30u, 0x20u, 8u, 0u, 0x01175d48ull);
        }
    } else if (d0 < -1.25f || d1 < -1.25f) {
        float gx, gz;
        t27_grid_to_xz(m, x22, &gx, &gz);
        uint32_t attr = w4 & 0xffu;
        float half = m_ldf32(m, x21 + 0x24u);
        float x_hi = gx + half;
        float z_hi = half + gz;
        float s8 = x_hi - half;
        float s9 = z_hi - half;
        uint32_t y00 = m_ld32(m, x20 + 0x00u);
        uint32_t y08 = m_ld32(m, x20 + 0x08u);

        m_stf32(m, sp + 0x50u, x_hi); m_st32(m, sp + 0x54u, y00); m_stf32(m, sp + 0x58u, z_hi);
        m_stf32(m, sp + 0x40u, s8);   m_st32(m, sp + 0x44u, y08); m_stf32(m, sp + 0x48u, s9);
        m_stf32(m, sp + 0x30u, s8);   m_st32(m, sp + 0x34u, y08); m_stf32(m, sp + 0x38u, s9);
        m_stf32(m, sp + 0x20u, x_hi); m_st32(m, sp + 0x24u, y00); m_stf32(m, sp + 0x28u, z_hi);

        if (t27_is_attr_not_8_1c(attr)) {
            t27_fieldcol_call_quad(c, m, sp, x19, 0x50u, 0x40u, 0x30u, 0x20u, 8u, 0u, 0x01175a80ull);
            s8 = m_ldf32(m, sp + 0x40u);
            s9 = m_ldf32(m, sp + 0x48u);
        }

        float h2 = m_ldf32(m, x21 + 0x24u);
        float x2 = s8 + h2;
        float z2 = h2 + s9;
        m_stf32(m, sp + 0x50u, s8); m_st32(m, sp + 0x54u, m_ld32(m, x20 + 0x10u)); m_stf32(m, sp + 0x58u, s9);
        m_stf32(m, sp + 0x40u, x2); m_st32(m, sp + 0x44u, m_ld32(m, x20 + 0x0cu)); m_stf32(m, sp + 0x48u, z2);
        m_stf32(m, sp + 0x30u, x2); m_st32(m, sp + 0x34u, m_ld32(m, x20 + 0x00u)); m_stf32(m, sp + 0x38u, z2);
        m_stf32(m, sp + 0x20u, s8); m_st32(m, sp + 0x24u, m_ld32(m, x20 + 0x08u)); m_stf32(m, sp + 0x28u, s9);

        uint8_t sp8 = (m_ld8(m, x19 + 0x4c99u) != 0u) ? (uint8_t)t27_is_attr_8_or_1c(attr) : 0u;
        t27_fieldcol_call_quad(c, m, sp, x19, 0x50u, 0x40u, 0x30u, 0x20u, 4u, sp8, 0x01175d48ull);
    } else {
        c->x[0] = (uint64_t)x21;
        c->x[1] = (uint64_t)x22;
        t27_call(c, 0x01178690ull, 0x01175aa0ull);
        uint32_t kind = (uint32_t)c->x[0];
        if (kind != 0u) {
            float gx, gz;
            t27_grid_to_xz(m, x22, &gx, &gz);
            float h2 = m_ldf32(m, x21 + 0x24u);
            float x2 = h2 + gx;
            float z2 = h2 + gz;
            uint32_t y10 = m_ld32(m, x20 + 0x10u);
            uint32_t y0c = m_ld32(m, x20 + 0x0cu);

            m_stf32(m, sp + 0x50u, gx); m_st32(m, sp + 0x54u, y10); m_stf32(m, sp + 0x58u, gz);
            m_stf32(m, sp + 0x40u, x2); m_st32(m, sp + 0x44u, y0c); m_stf32(m, sp + 0x48u, z2);
            m_stf32(m, sp + 0x30u, x2); m_st32(m, sp + 0x34u, y0c); m_stf32(m, sp + 0x38u, z2);
            m_stf32(m, sp + 0x20u, gx); m_st32(m, sp + 0x24u, y10); m_stf32(m, sp + 0x28u, gz);

            uint32_t fw5 = (kind == 1u) ? 0x10u : 8u;
            t27_fieldcol_call_quad(c, m, sp, x19, 0x50u, 0x40u, 0x30u, 0x20u, fw5, 0u, 0x01175d48ull);
        } else {
            c->x[0] = (uint64_t)x21;
            c->x[1] = (uint64_t)x22;
            t27_call_ext(c, hle_game_01178050, 0x01178050ull, 0x01175c5cull);
            uint32_t kind2 = (uint32_t)c->x[0];
            if (kind2 != 0u) {
                float gx, gz;
                t27_grid_to_xz(m, x22, &gx, &gz);
                float h2 = m_ldf32(m, x21 + 0x24u);
                float x_hi = gx + h2;
                float z_hi = h2 + gz;
                float x_lo = x_hi - h2;
                float z_lo = z_hi - h2;
                uint32_t y00 = m_ld32(m, x20 + 0x00u);
                uint32_t y08 = m_ld32(m, x20 + 0x08u);

                m_stf32(m, sp + 0x50u, x_hi); m_st32(m, sp + 0x54u, y00); m_stf32(m, sp + 0x58u, z_hi);
                m_stf32(m, sp + 0x40u, x_lo); m_st32(m, sp + 0x44u, y08); m_stf32(m, sp + 0x48u, z_lo);
                m_stf32(m, sp + 0x30u, x_lo); m_st32(m, sp + 0x34u, y08); m_stf32(m, sp + 0x38u, z_lo);
                m_stf32(m, sp + 0x20u, x_hi); m_st32(m, sp + 0x24u, y00); m_stf32(m, sp + 0x28u, z_hi);

                uint32_t fw5 = (kind2 == 1u) ? 0x10u : 8u;
                t27_fieldcol_call_quad(c, m, sp, x19, 0x50u, 0x40u, 0x30u, 0x20u, fw5, 0u, 0x01175d48ull);
            }
        }
    }

    c->sp = saved_sp;
}

// 17. 0x01175d70 (290 insns, main_p0): FieldCol::queryCornerSW
void hle_game_01175d70(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t x20 = (uint32_t)c->x[2];
    uint32_t x22 = (uint32_t)c->x[3];
    uint32_t w4  = (uint32_t)c->x[4];
    uint32_t w5  = (uint32_t)c->x[5];

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0xc0ull);
    c->sp = (uint64_t)sp;

    float h0c = m_ldf32(m, x20 + 0x0cu);
    float h14 = m_ldf32(m, x20 + 0x14u);
    float h18 = m_ldf32(m, x20 + 0x18u);
    float h1c = m_ldf32(m, x20 + 0x1cu);
    float d0 = h18 - h0c;
    float d1 = h1c - h14;

    if (d0 > 1.25f || d1 > 1.25f) {
        float gx, gz;
        t27_grid_to_xz(m, x22, &gx, &gz);
        float half = m_ldf32(m, x21 + 0x24u);
        float x_hi = gx + half;
        float z_mid = half + gz;
        float x_lo = x_hi - half;
        float z_hi = half + z_mid;

        m_stf32(m, sp + 0x50u, x_hi); m_st32(m, sp + 0x54u, m_ld32(m, x20 + 0x0cu)); m_stf32(m, sp + 0x58u, z_mid);
        m_stf32(m, sp + 0x40u, x_lo); m_st32(m, sp + 0x44u, m_ld32(m, x20 + 0x14u)); m_stf32(m, sp + 0x48u, z_hi);
        m_stf32(m, sp + 0x30u, x_lo); m_st32(m, sp + 0x34u, m_ld32(m, x20 + 0x1cu)); m_stf32(m, sp + 0x38u, z_hi);
        m_stf32(m, sp + 0x20u, x_hi); m_st32(m, sp + 0x24u, m_ld32(m, x20 + 0x18u)); m_stf32(m, sp + 0x28u, z_mid);

        uint32_t attr = w5 & 0xffu;
        uint8_t sp8 = (m_ld8(m, x19 + 0x4c99u) != 0u) ? (uint8_t)t27_is_attr_8_or_1c(attr) : 0u;
        t27_fieldcol_call_quad(c, m, sp, x19, 0x50u, 0x40u, 0x30u, 0x20u, 4u, sp8, 0x01175ff4ull);

        if (t27_is_attr_not_8_1c(attr)) {
            float rx = m_ldf32(m, sp + 0x40u);
            float rz = m_ldf32(m, sp + 0x48u);
            float h2 = m_ldf32(m, x21 + 0x24u);
            float rx2 = h2 + rx;
            float rz2 = rz - h2;
            uint32_t y1c = m_ld32(m, x20 + 0x1cu);
            uint32_t y18 = m_ld32(m, x20 + 0x18u);

            m_stf32(m, sp + 0x50u, rx);  m_st32(m, sp + 0x54u, y1c); m_stf32(m, sp + 0x58u, rz);
            m_stf32(m, sp + 0x40u, rx2); m_st32(m, sp + 0x44u, y18); m_stf32(m, sp + 0x48u, rz2);
            m_stf32(m, sp + 0x30u, rx2); m_st32(m, sp + 0x34u, y18); m_stf32(m, sp + 0x38u, rz2);
            m_stf32(m, sp + 0x20u, rx);  m_st32(m, sp + 0x24u, y1c); m_stf32(m, sp + 0x28u, rz);

            t27_fieldcol_call_quad(c, m, sp, x19, 0x50u, 0x40u, 0x30u, 0x20u, 8u, 0u, 0x011761dcull);
        }
    } else if (d0 < -1.25f || d1 < -1.25f) {
        float gx, gz;
        t27_grid_to_xz(m, x22, &gx, &gz);
        uint32_t attr = w4 & 0xffu;
        float half = m_ldf32(m, x21 + 0x24u);
        float x_hi = gx + half;
        float z_mid = half + gz;
        float s8 = x_hi - half;
        float s9 = half + z_mid;
        uint32_t y0c = m_ld32(m, x20 + 0x0cu);
        uint32_t y14 = m_ld32(m, x20 + 0x14u);

        m_stf32(m, sp + 0x50u, x_hi); m_st32(m, sp + 0x54u, y0c); m_stf32(m, sp + 0x58u, z_mid);
        m_stf32(m, sp + 0x40u, s8);   m_st32(m, sp + 0x44u, y14); m_stf32(m, sp + 0x48u, s9);
        m_stf32(m, sp + 0x30u, s8);   m_st32(m, sp + 0x34u, y14); m_stf32(m, sp + 0x38u, s9);
        m_stf32(m, sp + 0x20u, x_hi); m_st32(m, sp + 0x24u, y0c); m_stf32(m, sp + 0x28u, z_mid);

        if (t27_is_attr_not_8_1c(attr)) {
            t27_fieldcol_call_quad(c, m, sp, x19, 0x50u, 0x40u, 0x30u, 0x20u, 8u, 0u, 0x01175f10ull);
            s8 = m_ldf32(m, sp + 0x40u);
            s9 = m_ldf32(m, sp + 0x48u);
        }

        float h2 = m_ldf32(m, x21 + 0x24u);
        float x2 = s8 + h2;
        float z2 = s9 - h2;
        m_stf32(m, sp + 0x50u, s8); m_st32(m, sp + 0x54u, m_ld32(m, x20 + 0x1cu)); m_stf32(m, sp + 0x58u, s9);
        m_stf32(m, sp + 0x40u, x2); m_st32(m, sp + 0x44u, m_ld32(m, x20 + 0x18u)); m_stf32(m, sp + 0x48u, z2);
        m_stf32(m, sp + 0x30u, x2); m_st32(m, sp + 0x34u, m_ld32(m, x20 + 0x0cu)); m_stf32(m, sp + 0x38u, z2);
        m_stf32(m, sp + 0x20u, s8); m_st32(m, sp + 0x24u, m_ld32(m, x20 + 0x14u)); m_stf32(m, sp + 0x28u, s9);

        uint8_t sp8 = (m_ld8(m, x19 + 0x4c99u) != 0u) ? (uint8_t)t27_is_attr_8_or_1c(attr) : 0u;
        t27_fieldcol_call_quad(c, m, sp, x19, 0x50u, 0x40u, 0x30u, 0x20u, 4u, sp8, 0x011761dcull);
    } else {
        c->x[0] = (uint64_t)x21;
        c->x[1] = (uint64_t)x22;
        t27_call_ext(c, hle_game_01179310, 0x01179310ull, 0x01175f30ull);
        uint32_t kind = (uint32_t)c->x[0];
        if (kind != 0u) {
            float gx, gz;
            t27_grid_to_xz(m, x22, &gx, &gz);
            float z_top = gz + m_ldf32(m, x21 + 0x20u);
            float h2 = m_ldf32(m, x21 + 0x24u);
            float x2 = h2 + gx;
            float z2 = z_top - h2;
            uint32_t y1c = m_ld32(m, x20 + 0x1cu);
            uint32_t y18 = m_ld32(m, x20 + 0x18u);

            m_stf32(m, sp + 0x50u, gx); m_st32(m, sp + 0x54u, y1c); m_stf32(m, sp + 0x58u, z_top);
            m_stf32(m, sp + 0x40u, x2); m_st32(m, sp + 0x44u, y18); m_stf32(m, sp + 0x48u, z2);
            m_stf32(m, sp + 0x30u, x2); m_st32(m, sp + 0x34u, y18); m_stf32(m, sp + 0x38u, z2);
            m_stf32(m, sp + 0x20u, gx); m_st32(m, sp + 0x24u, y1c); m_stf32(m, sp + 0x28u, z_top);

            uint32_t fw5 = (kind == 1u) ? 0x10u : 8u;
            t27_fieldcol_call_quad(c, m, sp, x19, 0x50u, 0x40u, 0x30u, 0x20u, fw5, 0u, 0x011761dcull);
        } else {
            c->x[0] = (uint64_t)x21;
            c->x[1] = (uint64_t)x22;
            t27_call_ext(c, hle_game_01178cd0, 0x01178cd0ull, 0x011760f0ull);
            uint32_t kind2 = (uint32_t)c->x[0];
            if (kind2 != 0u) {
                float gx, gz;
                t27_grid_to_xz(m, x22, &gx, &gz);
                float h2 = m_ldf32(m, x21 + 0x24u);
                float x_hi = gx + h2;
                float z_mid = h2 + gz;
                float x_lo = x_hi - h2;
                float z_hi = h2 + z_mid;
                uint32_t y0c = m_ld32(m, x20 + 0x0cu);
                uint32_t y14 = m_ld32(m, x20 + 0x14u);

                m_stf32(m, sp + 0x50u, x_hi); m_st32(m, sp + 0x54u, y0c); m_stf32(m, sp + 0x58u, z_mid);
                m_stf32(m, sp + 0x40u, x_lo); m_st32(m, sp + 0x44u, y14); m_stf32(m, sp + 0x48u, z_hi);
                m_stf32(m, sp + 0x30u, x_lo); m_st32(m, sp + 0x34u, y14); m_stf32(m, sp + 0x38u, z_hi);
                m_stf32(m, sp + 0x20u, x_hi); m_st32(m, sp + 0x24u, y0c); m_stf32(m, sp + 0x28u, z_mid);

                uint32_t fw5 = (kind2 == 1u) ? 0x10u : 8u;
                t27_fieldcol_call_quad(c, m, sp, x19, 0x50u, 0x40u, 0x30u, 0x20u, fw5, 0u, 0x011761dcull);
            }
        }
    }

    c->sp = saved_sp;
}

// 18. 0x01176200 (288 insns, main_p0): FieldCol::queryCornerSE
void hle_game_01176200(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t x20 = (uint32_t)c->x[2];
    uint32_t x22 = (uint32_t)c->x[3];
    uint32_t w4  = (uint32_t)c->x[4];
    uint32_t w5  = (uint32_t)c->x[5];

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0xc0ull);
    c->sp = (uint64_t)sp;

    float h18 = m_ldf32(m, x20 + 0x18u);
    float h20 = m_ldf32(m, x20 + 0x20u);
    float h24 = m_ldf32(m, x20 + 0x24u);
    float h28 = m_ldf32(m, x20 + 0x28u);
    float d0 = h24 - h18;
    float d1 = h28 - h20;

    if (d0 > 1.25f || d1 > 1.25f) {
        float gx, gz;
        t27_grid_to_xz(m, x22, &gx, &gz);
        float half = m_ldf32(m, x21 + 0x24u);
        float x_mid = gx + half;
        float z_mid = half + gz;
        float x_hi = half + x_mid;
        float z_hi = half + z_mid;

        m_stf32(m, sp + 0x50u, x_mid); m_st32(m, sp + 0x54u, m_ld32(m, x20 + 0x18u)); m_stf32(m, sp + 0x58u, z_mid);
        m_stf32(m, sp + 0x40u, x_hi);  m_st32(m, sp + 0x44u, m_ld32(m, x20 + 0x20u)); m_stf32(m, sp + 0x48u, z_hi);
        m_stf32(m, sp + 0x30u, x_hi);  m_st32(m, sp + 0x34u, m_ld32(m, x20 + 0x28u)); m_stf32(m, sp + 0x38u, z_hi);
        m_stf32(m, sp + 0x20u, x_mid); m_st32(m, sp + 0x24u, m_ld32(m, x20 + 0x24u)); m_stf32(m, sp + 0x28u, z_mid);

        uint32_t attr = w5 & 0xffu;
        uint8_t sp8 = (m_ld8(m, x19 + 0x4c99u) != 0u) ? (uint8_t)t27_is_attr_8_or_1c(attr) : 0u;
        t27_fieldcol_call_quad(c, m, sp, x19, 0x50u, 0x40u, 0x30u, 0x20u, 4u, sp8, 0x0117647cull);

        if (t27_is_attr_not_8_1c(attr)) {
            float rx = m_ldf32(m, sp + 0x40u);
            float rz = m_ldf32(m, sp + 0x48u);
            float h2 = m_ldf32(m, x21 + 0x24u);
            float rx2 = rx - h2;
            float rz2 = rz - h2;
            uint32_t y28 = m_ld32(m, x20 + 0x28u);
            uint32_t y24 = m_ld32(m, x20 + 0x24u);

            m_stf32(m, sp + 0x50u, rx);  m_st32(m, sp + 0x54u, y28); m_stf32(m, sp + 0x58u, rz);
            m_stf32(m, sp + 0x40u, rx2); m_st32(m, sp + 0x44u, y24); m_stf32(m, sp + 0x48u, rz2);
            m_stf32(m, sp + 0x30u, rx2); m_st32(m, sp + 0x34u, y24); m_stf32(m, sp + 0x38u, rz2);
            m_stf32(m, sp + 0x20u, rx);  m_st32(m, sp + 0x24u, y28); m_stf32(m, sp + 0x28u, rz);

            t27_fieldcol_call_quad(c, m, sp, x19, 0x50u, 0x40u, 0x30u, 0x20u, 8u, 0u, 0x01176664ull);
        }
    } else if (d0 < -1.25f || d1 < -1.25f) {
        float gx, gz;
        t27_grid_to_xz(m, x22, &gx, &gz);
        uint32_t attr = w4 & 0xffu;
        float half = m_ldf32(m, x21 + 0x24u);
        float x_mid = gx + half;
        float z_mid = half + gz;
        float s8 = half + x_mid;
        float s9 = half + z_mid;
        uint32_t y18 = m_ld32(m, x20 + 0x18u);
        uint32_t y20 = m_ld32(m, x20 + 0x20u);

        m_stf32(m, sp + 0x50u, x_mid); m_st32(m, sp + 0x54u, y18); m_stf32(m, sp + 0x58u, z_mid);
        m_stf32(m, sp + 0x40u, s8);    m_st32(m, sp + 0x44u, y20); m_stf32(m, sp + 0x48u, s9);
        m_stf32(m, sp + 0x30u, s8);    m_st32(m, sp + 0x34u, y20); m_stf32(m, sp + 0x38u, s9);
        m_stf32(m, sp + 0x20u, x_mid); m_st32(m, sp + 0x24u, y18); m_stf32(m, sp + 0x28u, z_mid);

        if (t27_is_attr_not_8_1c(attr)) {
            t27_fieldcol_call_quad(c, m, sp, x19, 0x50u, 0x40u, 0x30u, 0x20u, 8u, 0u, 0x011763a0ull);
            s8 = m_ldf32(m, sp + 0x40u);
            s9 = m_ldf32(m, sp + 0x48u);
        }

        float h2 = m_ldf32(m, x21 + 0x24u);
        float x2 = s8 - h2;
        float z2 = s9 - h2;
        m_stf32(m, sp + 0x50u, s8); m_st32(m, sp + 0x54u, m_ld32(m, x20 + 0x28u)); m_stf32(m, sp + 0x58u, s9);
        m_stf32(m, sp + 0x40u, x2); m_st32(m, sp + 0x44u, m_ld32(m, x20 + 0x24u)); m_stf32(m, sp + 0x48u, z2);
        m_stf32(m, sp + 0x30u, x2); m_st32(m, sp + 0x34u, m_ld32(m, x20 + 0x18u)); m_stf32(m, sp + 0x38u, z2);
        m_stf32(m, sp + 0x20u, s8); m_st32(m, sp + 0x24u, m_ld32(m, x20 + 0x20u)); m_stf32(m, sp + 0x28u, s9);

        uint8_t sp8 = (m_ld8(m, x19 + 0x4c99u) != 0u) ? (uint8_t)t27_is_attr_8_or_1c(attr) : 0u;
        t27_fieldcol_call_quad(c, m, sp, x19, 0x50u, 0x40u, 0x30u, 0x20u, 4u, sp8, 0x01176664ull);
    } else {
        c->x[0] = (uint64_t)x21;
        c->x[1] = (uint64_t)x22;
        t27_call_ext(c, hle_game_01179f90, 0x01179f90ull, 0x011763c0ull);
        uint32_t kind = (uint32_t)c->x[0];
        if (kind != 0u) {
            float gx, gz;
            t27_grid_to_xz(m, x22, &gx, &gz);
            float full = m_ldf32(m, x21 + 0x20u);
            float x_top = gx + full;
            float z_top = full + gz;
            float h2 = m_ldf32(m, x21 + 0x24u);
            float x2 = x_top - h2;
            float z2 = z_top - h2;
            uint32_t y24 = m_ld32(m, x20 + 0x24u);
            uint32_t y28 = m_ld32(m, x20 + 0x28u);

            m_stf32(m, sp + 0x50u, x_top); m_st32(m, sp + 0x54u, y28); m_stf32(m, sp + 0x58u, z_top);
            m_stf32(m, sp + 0x40u, x2);    m_st32(m, sp + 0x44u, y24); m_stf32(m, sp + 0x48u, z2);
            m_stf32(m, sp + 0x30u, x2);    m_st32(m, sp + 0x34u, y24); m_stf32(m, sp + 0x38u, z2);
            m_stf32(m, sp + 0x20u, x_top); m_st32(m, sp + 0x24u, y28); m_stf32(m, sp + 0x28u, z_top);

            uint32_t fw5 = (kind == 1u) ? 0x10u : 8u;
            t27_fieldcol_call_quad(c, m, sp, x19, 0x50u, 0x40u, 0x30u, 0x20u, fw5, 0u, 0x01176664ull);
        } else {
            c->x[0] = (uint64_t)x21;
            c->x[1] = (uint64_t)x22;
            t27_call_ext(c, hle_game_01179950, 0x01179950ull, 0x01176578ull);
            uint32_t kind2 = (uint32_t)c->x[0];
            if (kind2 != 0u) {
                float gx, gz;
                t27_grid_to_xz(m, x22, &gx, &gz);
                float h2 = m_ldf32(m, x21 + 0x24u);
                float x_mid = gx + h2;
                float z_mid = h2 + gz;
                float x_hi = h2 + x_mid;
                float z_hi = h2 + z_mid;
                uint32_t y18 = m_ld32(m, x20 + 0x18u);
                uint32_t y20 = m_ld32(m, x20 + 0x20u);

                m_stf32(m, sp + 0x50u, x_mid); m_st32(m, sp + 0x54u, y18); m_stf32(m, sp + 0x58u, z_mid);
                m_stf32(m, sp + 0x40u, x_hi);  m_st32(m, sp + 0x44u, y20); m_stf32(m, sp + 0x48u, z_hi);
                m_stf32(m, sp + 0x30u, x_hi);  m_st32(m, sp + 0x34u, y20); m_stf32(m, sp + 0x38u, z_hi);
                m_stf32(m, sp + 0x20u, x_mid); m_st32(m, sp + 0x24u, y18); m_stf32(m, sp + 0x28u, z_mid);

                uint32_t fw5 = (kind2 == 1u) ? 0x10u : 8u;
                t27_fieldcol_call_quad(c, m, sp, x19, 0x50u, 0x40u, 0x30u, 0x20u, fw5, 0u, 0x01176664ull);
            }
        }
    }

    c->sp = saved_sp;
}

// 19. 0x01176680 (289 insns, main_p0): FieldCol::queryCornerNE
void hle_game_01176680(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t x20 = (uint32_t)c->x[2];
    uint32_t x22 = (uint32_t)c->x[3];
    uint32_t w4  = (uint32_t)c->x[4];
    uint32_t w5  = (uint32_t)c->x[5];

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0xc0ull);
    c->sp = (uint64_t)sp;

    float h24 = m_ldf32(m, x20 + 0x24u);
    float h00 = m_ldf32(m, x20 + 0x00u);
    float h04 = m_ldf32(m, x20 + 0x04u);
    float h2c = m_ldf32(m, x20 + 0x2cu);
    float d0 = h00 - h24;
    float d1 = h04 - h2c;

    if (d0 > 1.25f || d1 > 1.25f) {
        float gx, gz;
        t27_grid_to_xz(m, x22, &gx, &gz);
        float half = m_ldf32(m, x21 + 0x24u);
        float x_mid = gx + half;
        float z_hi = half + gz;
        float x_hi = half + x_mid;
        float z_lo = z_hi - half;

        m_stf32(m, sp + 0x50u, x_mid); m_st32(m, sp + 0x54u, m_ld32(m, x20 + 0x24u)); m_stf32(m, sp + 0x58u, z_hi);
        m_stf32(m, sp + 0x40u, x_hi);  m_st32(m, sp + 0x44u, m_ld32(m, x20 + 0x2cu)); m_stf32(m, sp + 0x48u, z_lo);
        m_stf32(m, sp + 0x30u, x_hi);  m_st32(m, sp + 0x34u, m_ld32(m, x20 + 0x04u)); m_stf32(m, sp + 0x38u, z_lo);
        m_stf32(m, sp + 0x20u, x_mid); m_st32(m, sp + 0x24u, m_ld32(m, x20 + 0x00u)); m_stf32(m, sp + 0x28u, z_hi);

        uint32_t attr = w5 & 0xffu;
        uint8_t sp8 = (m_ld8(m, x19 + 0x4c99u) != 0u) ? (uint8_t)t27_is_attr_8_or_1c(attr) : 0u;
        t27_fieldcol_call_quad(c, m, sp, x19, 0x50u, 0x40u, 0x30u, 0x20u, 4u, sp8, 0x01176900ull);

        if (t27_is_attr_not_8_1c(attr)) {
            float rx = m_ldf32(m, sp + 0x40u);
            float rz = m_ldf32(m, sp + 0x48u);
            float h2 = m_ldf32(m, x21 + 0x24u);
            float rx2 = rx - h2;
            float rz2 = h2 + rz;
            uint32_t y04 = m_ld32(m, x20 + 0x04u);
            uint32_t y00 = m_ld32(m, x20 + 0x00u);

            m_stf32(m, sp + 0x50u, rx);  m_st32(m, sp + 0x54u, y04); m_stf32(m, sp + 0x58u, rz);
            m_stf32(m, sp + 0x40u, rx2); m_st32(m, sp + 0x44u, y00); m_stf32(m, sp + 0x48u, rz2);
            m_stf32(m, sp + 0x30u, rx2); m_st32(m, sp + 0x34u, y00); m_stf32(m, sp + 0x38u, rz2);
            m_stf32(m, sp + 0x20u, rx);  m_st32(m, sp + 0x24u, y04); m_stf32(m, sp + 0x28u, rz);

            t27_fieldcol_call_quad(c, m, sp, x19, 0x50u, 0x40u, 0x30u, 0x20u, 8u, 0u, 0x01176ae8ull);
        }
    } else if (d0 < -1.25f || d1 < -1.25f) {
        float gx, gz;
        t27_grid_to_xz(m, x22, &gx, &gz);
        uint32_t attr = w4 & 0xffu;
        float half = m_ldf32(m, x21 + 0x24u);
        float x_mid = gx + half;
        float z_hi = half + gz;
        float s8 = half + x_mid;
        float s9 = z_hi - half;
        uint32_t y24 = m_ld32(m, x20 + 0x24u);
        uint32_t y2c = m_ld32(m, x20 + 0x2cu);

        m_stf32(m, sp + 0x50u, x_mid); m_st32(m, sp + 0x54u, y24); m_stf32(m, sp + 0x58u, z_hi);
        m_stf32(m, sp + 0x40u, s8);    m_st32(m, sp + 0x44u, y2c); m_stf32(m, sp + 0x48u, s9);
        m_stf32(m, sp + 0x30u, s8);    m_st32(m, sp + 0x34u, y2c); m_stf32(m, sp + 0x38u, s9);
        m_stf32(m, sp + 0x20u, x_mid); m_st32(m, sp + 0x24u, y24); m_stf32(m, sp + 0x28u, z_hi);

        if (t27_is_attr_not_8_1c(attr)) {
            t27_fieldcol_call_quad(c, m, sp, x19, 0x50u, 0x40u, 0x30u, 0x20u, 8u, 0u, 0x01176820ull);
            s8 = m_ldf32(m, sp + 0x40u);
            s9 = m_ldf32(m, sp + 0x48u);
        }

        float h2 = m_ldf32(m, x21 + 0x24u);
        float x2 = s8 - h2;
        float z2 = h2 + s9;
        m_stf32(m, sp + 0x50u, s8); m_st32(m, sp + 0x54u, m_ld32(m, x20 + 0x04u)); m_stf32(m, sp + 0x58u, s9);
        m_stf32(m, sp + 0x40u, x2); m_st32(m, sp + 0x44u, m_ld32(m, x20 + 0x00u)); m_stf32(m, sp + 0x48u, z2);
        m_stf32(m, sp + 0x30u, x2); m_st32(m, sp + 0x34u, m_ld32(m, x20 + 0x24u)); m_stf32(m, sp + 0x38u, z2);
        m_stf32(m, sp + 0x20u, s8); m_st32(m, sp + 0x24u, m_ld32(m, x20 + 0x2cu)); m_stf32(m, sp + 0x28u, s9);

        uint8_t sp8 = (m_ld8(m, x19 + 0x4c99u) != 0u) ? (uint8_t)t27_is_attr_8_or_1c(attr) : 0u;
        t27_fieldcol_call_quad(c, m, sp, x19, 0x50u, 0x40u, 0x30u, 0x20u, 4u, sp8, 0x01176ae8ull);
    } else {
        c->x[0] = (uint64_t)x21;
        c->x[1] = (uint64_t)x22;
        t27_call_ext(c, hle_game_0117abf0, 0x0117abf0ull, 0x01176840ull);
        uint32_t kind = (uint32_t)c->x[0];
        if (kind != 0u) {
            float gx, gz;
            t27_grid_to_xz(m, x22, &gx, &gz);
            float x_top = gx + m_ldf32(m, x21 + 0x20u);
            float h2 = m_ldf32(m, x21 + 0x24u);
            float x2 = x_top - h2;
            float z2 = h2 + gz;
            uint32_t y00 = m_ld32(m, x20 + 0x00u);
            uint32_t y04 = m_ld32(m, x20 + 0x04u);

            m_stf32(m, sp + 0x50u, x_top); m_st32(m, sp + 0x54u, y04); m_stf32(m, sp + 0x58u, gz);
            m_stf32(m, sp + 0x40u, x2);    m_st32(m, sp + 0x44u, y00); m_stf32(m, sp + 0x48u, z2);
            m_stf32(m, sp + 0x30u, x2);    m_st32(m, sp + 0x34u, y00); m_stf32(m, sp + 0x38u, z2);
            m_stf32(m, sp + 0x20u, x_top); m_st32(m, sp + 0x24u, y04); m_stf32(m, sp + 0x28u, gz);

            uint32_t fw5 = (kind == 1u) ? 0x10u : 8u;
            t27_fieldcol_call_quad(c, m, sp, x19, 0x50u, 0x40u, 0x30u, 0x20u, fw5, 0u, 0x01176ae8ull);
        } else {
            c->x[0] = (uint64_t)x21;
            c->x[1] = (uint64_t)x22;
            t27_call_ext(c, hle_game_0117a5c0, 0x0117a5c0ull, 0x011769fcull);
            uint32_t kind2 = (uint32_t)c->x[0];
            if (kind2 != 0u) {
                float gx, gz;
                t27_grid_to_xz(m, x22, &gx, &gz);
                float h2 = m_ldf32(m, x21 + 0x24u);
                float x_mid = gx + h2;
                float z_hi = h2 + gz;
                float x_hi = h2 + x_mid;
                float z_lo = z_hi - h2;
                uint32_t y24 = m_ld32(m, x20 + 0x24u);
                uint32_t y2c = m_ld32(m, x20 + 0x2cu);

                m_stf32(m, sp + 0x50u, x_mid); m_st32(m, sp + 0x54u, y24); m_stf32(m, sp + 0x58u, z_hi);
                m_stf32(m, sp + 0x40u, x_hi);  m_st32(m, sp + 0x44u, y2c); m_stf32(m, sp + 0x48u, z_lo);
                m_stf32(m, sp + 0x30u, x_hi);  m_st32(m, sp + 0x34u, y2c); m_stf32(m, sp + 0x38u, z_lo);
                m_stf32(m, sp + 0x20u, x_mid); m_st32(m, sp + 0x24u, y24); m_stf32(m, sp + 0x28u, z_hi);

                uint32_t fw5 = (kind2 == 1u) ? 0x10u : 8u;
                t27_fieldcol_call_quad(c, m, sp, x19, 0x50u, 0x40u, 0x30u, 0x20u, fw5, 0u, 0x01176ae8ull);
            }
        }
    }

    c->sp = saved_sp;
}

// Helper for 0x02f5e6d0: element addr of x20->entries[w19] (stride 0x48, clamped to 0 if OOB)
ACNH_ALWAYS_INLINE uint32_t t27_cloth_entry(const uint8_t *m, uint32_t x20, uint32_t w19) {
    uint32_t n = m_ld32(m, x20 + 0x10u);
    uint32_t arr = m_ldp32(m, x20 + 0x18u);
    return (n > w19) ? (arr + (uint32_t)((int32_t)w19 * 0x48)) : arr;
}

// Helper for 0x02f5e6d0: sub-element addr of entry->arr[idx] (stride 0x20, clamped to 0 if OOB)
ACNH_ALWAYS_INLINE uint32_t t27_cloth_sub(const uint8_t *m, uint32_t entry, uint32_t idx) {
    uint32_t n = m_ld32(m, entry + 8u);
    uint32_t arr = m_ldp32(m, entry + 0x10u);
    return (idx < n) ? (arr + (idx << 5)) : arr;
}

// 20. 0x02f5e6d0 (358 insns, main_p8):
//     phive::ClothComponent::setup — direct-calls hle_game_0311cc80, inlines 0x030840c0 & 0x02f6bb90.
void hle_game_02f5e6d0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t w19 = (uint32_t)c->x[1];
    uint64_t x23_alloc = c->x[2];
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x160ull);
    c->sp = (uint64_t)sp;

    c->x[0] = m_ld64(m, x20 + 8u);
    t27_call(c, 0x02f65820ull, 0x02f5e704ull);
    uint32_t x28_res = (uint32_t)c->x[0];

    c->x[0] = (uint64_t)(sp + 0xa0u);
    t27_call(c, 0x0305c020ull, 0x02f5e714ull);

    c->x[0] = (uint64_t)x28_res;
    c->x[1] = (uint64_t)(sp + 0xa0u);
    t27_call(c, 0x0305c070ull, 0x02f5e720ull);
    uint32_t cloth_inst = (uint32_t)c->x[0];
    if (cloth_inst == 0u) {
        // Skip 1-insn `ret` 0x02f83340
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }

    c->x[0] = m_ld64(m, x20 + 8u);
    c->x[1] = (uint64_t)w19;
    t27_call(c, 0x02f66520ull, 0x02f5e734ull);
    if ((c->x[0] & 1ull) != 0ull) {
        uint32_t ent = t27_cloth_entry(m, x20, w19);
        m_st32(m, ent + 0x18u, m_ld32(m, ent + 0x18u) | 0x80000u);
    }

    int32_t w21_n = (int32_t)m_ld32(m, cloth_inst + 0x48u);
    uint32_t x22_ent = t27_cloth_entry(m, x20, w19);

    if (w21_n >= 1) {
        uint64_t alloc_sz = (uint64_t)(int64_t)w21_n << 5;
        c->x[0] = alloc_sz;
        c->x[1] = x23_alloc;
        c->x[2] = 8ull;
        c->x[3] = m_ld64(m, 0x042d1060u);
        t27_call(c, 0x02967940ull, 0x02f5e7c4ull);
        uint32_t buf = (uint32_t)c->x[0];
        if (buf != 0u) {
            for (int32_t i = 0; i < w21_n; i++) {
                uint32_t p = buf + ((uint32_t)i << 5);
                m_st32(m, p + 0x00u, 0xffffffffu);
                m_st64(m, p + 0x08u, 0ull);
                m_st64(m, p + 0x10u, 0ull);
                m_st32(m, p + 0x18u, 0u);
            }
            m_st32(m, x22_ent + 8u, (uint32_t)w21_n);
            m_st64(m, x22_ent + 0x10u, (uint64_t)buf);
        }

        for (int32_t x25 = 0; x25 < w21_n; x25++) {
            uint32_t arr_c = m_ldp32(m, cloth_inst + 0x40u);
            uint32_t x23_c = m_ldp32(m, arr_c + ((uint32_t)x25 << 3));
            uint32_t x21_d = m_ldp32(m, x23_c + 0x18u);
            int32_t w22_ops = (int32_t)m_ld32(m, x21_d + 0x90u);
            if (w22_ops < 1) {
                c->x[0] = 0ull;
                c->sp = saved_sp;
                return;
            }
            uint32_t w28_sim_cnt = 0u;
            for (int32_t x26 = 0; x26 < w22_ops; x26++) {
                uint32_t ops_arr = m_ldp32(m, x21_d + 0x88u);
                uint32_t op = m_ldp32(m, ops_arr + ((uint32_t)x26 << 3));
                uint32_t op_type = m_ld32(m, op + 0x24u);
                if (op_type == 5u) {
                    uint32_t ent = t27_cloth_entry(m, x20, w19);
                    uint32_t sub = t27_cloth_sub(m, ent, (uint32_t)x25);
                    uint32_t mask = 1u << ((uint32_t)x26 & 31u);
                    m_st32(m, sub, m_ld32(m, sub) & ~mask);
                } else if (op_type == 8u) {
                    int32_t map_cnt = (int32_t)m_ld32(m, x23_c + 0x160u);
                    uint64_t found_ptr = 0ull;
                    if (map_cnt >= 1) {
                        uint32_t map_arr = m_ldp32(m, x23_c + 0x158u);
                        for (int32_t k = 0; k < map_cnt; k++) {
                            uint32_t item = map_arr + ((uint32_t)k << 4);
                            if ((uint64_t)(uint32_t)x26 == (uint64_t)m_ld32(m, item)) {
                                found_ptr = m_ld64(m, item + 8u);
                                break;
                            }
                        }
                    }
                    uint32_t ent = t27_cloth_entry(m, x20, w19);
                    uint32_t sub = t27_cloth_sub(m, ent, (uint32_t)x25);
                    m_st64(m, sub + 8u, found_ptr);

                    uint32_t ent2 = t27_cloth_entry(m, x20, w19);
                    uint32_t sub2 = t27_cloth_sub(m, ent2, (uint32_t)x25);
                    c->x[0] = m_ld64(m, sub2 + 8u);
                    t27_call(c, 0x03098840ull, 0x02f5e9b0ull);
                    w28_sim_cnt++;
                }
            }
            if (w28_sim_cnt != 1u) {
                c->x[0] = 0ull;
                c->sp = saved_sp;
                return;
            }
            uint32_t ent3 = t27_cloth_entry(m, x20, w19);
            uint32_t sub3 = t27_cloth_sub(m, ent3, (uint32_t)x25);
            m_st64(m, sub3 + 0x10u, (uint64_t)(x21_d + 0xa8u));

            // Inlined 0x030840c0(x23_c)
            uint32_t state_ptr = m_ldp32(m, x23_c + 0x240u);
            if (state_ptr == 0u) {
                state_ptr = m_ldp32(m, x23_c + 0x18u) + 0x20u;
            }
            uint32_t ent4 = t27_cloth_entry(m, x20, w19);
            uint32_t sub4 = t27_cloth_sub(m, ent4, (uint32_t)x25);
            m_st32(m, sub4 + 0x18u, m_ld32(m, state_ptr + 0x10u));
        }
    }

    // Inlined 0x02f6bb90(sp + 0x60, sp + 0x90, sp + 0x88)
    m_st64(m, sp + 0x90u, (uint64_t)cloth_inst);
    m_st64(m, sp + 0x98u, 0ull);
    {
        uint64_t vt = m_ld64(m, 0x043276d8u) + 0x10ull;
        m_st64(m, sp + 0x60u, vt);
        m_st64(m, sp + 0x68u, 0x00000000ffffffffull);
        m_st64(m, sp + 0x70u, 1ull);
        m_st64(m, sp + 0x78u, (uint64_t)(sp + 0x90u));
        m_st64(m, sp + 0x80u, (uint64_t)(sp + 0x88u));
    }

    c->x[0] = (uint64_t)(sp + 0x60u);
    t27_call(c, 0x0311d710ull, 0x02f5ea68ull);

    int32_t w27_tsets = (int32_t)m_ld32(m, x28_res + 0x48u);
    if (w27_tsets >= 1) {
        uint32_t x24_hkmem = m_ldp32(m, m_ldp32(m, 0x043275e8u));
        uint32_t id_base   = m_ldp32(m, 0x043275e0u) + 0x200u;
        uint64_t x21_vt    = m_ld64(m, 0x043275f0u) + 0x10ull;
        uint64_t id_q[8];
        for (int k = 0; k < 8; k++) {
            id_q[k] = m_ld64(m, id_base + (uint32_t)(k << 3));
        }

        for (int32_t x23 = 0; x23 < w27_tsets; x23++) {
            uint32_t tset_def = m_ldp32(m, m_ldp32(m, x28_res + 0x40u) + ((uint32_t)x23 << 3));
            int32_t w26_n = (int32_t)m_ld32(m, tset_def + 0x24u);

            c->x[0] = 0x38ull;
            t27_call(c, 0x02f83570ull, 0x02f5ead0ull);
            uint32_t x25_ts = (uint32_t)c->x[0];

            m_st64(m, x25_ts + 0x00u, x21_vt);
            m_st64(m, x25_ts + 0x08u, 0x00000000ffffffffull);
            m_st64(m, x25_ts + 0x10u, 1ull);
            m_st64(m, x25_ts + 0x18u, 0ull);
            m_st64(m, x25_ts + 0x20u, 0x8000000000000000ull);
            m_st64(m, x25_ts + 0x28u, 0ull);
            m_st64(m, x25_ts + 0x30u, 0x8000000000000000ull);

            int32_t cur_sz = 0;
            if (w26_n >= 1) {
                c->x[0] = (uint64_t)x24_hkmem;
                c->x[1] = (uint64_t)(uint32_t)w26_n;
                c->x[2] = 0x40ull;
                c->x[3] = 0ull;
                c->x[4] = 0ull;
                c->x[5] = (uint64_t)(x25_ts + 0x24u);
                t27_call(c, 0x02f6c750ull, 0x02f5eb10ull);
                cur_sz = (int32_t)m_ld32(m, x25_ts + 0x20u);
                m_st64(m, x25_ts + 0x18u, c->x[0]);
            }
            if (cur_sz != w26_n) {
                m_st32(m, x25_ts + 0x20u, (uint32_t)w26_n);
            }
            int32_t cap2 = (int32_t)(m_ld32(m, x25_ts + 0x34u) & 0x3fffffffu);
            if (cap2 < w26_n) {
                c->x[0] = (uint64_t)x24_hkmem;
                c->x[1] = (uint64_t)(uint32_t)w26_n;
                c->x[2] = 0x40ull;
                c->x[3] = m_ld64(m, x25_ts + 0x28u);
                c->x[4] = (uint64_t)m_ld32(m, x25_ts + 0x30u);
                c->x[5] = (uint64_t)(x25_ts + 0x34u);
                t27_call(c, 0x02f6c750ull, 0x02f5eb5cull);
                m_st64(m, x25_ts + 0x28u, c->x[0]);
            }
            if ((int32_t)m_ld32(m, x25_ts + 0x30u) != w26_n) {
                m_st32(m, x25_ts + 0x30u, (uint32_t)w26_n);
            }
            if (w26_n >= 1) {
                for (int32_t j = 0; j < w26_n; j++) {
                    uint32_t off = (uint32_t)j << 6;
                    uint32_t dst1 = m_ldp32(m, x25_ts + 0x18u) + off;
                    uint32_t dst2 = m_ldp32(m, x25_ts + 0x28u) + off;
                    for (int k = 0; k < 8; k++) {
                        m_st64(m, dst1 + (uint32_t)(k << 3), id_q[k]);
                        m_st64(m, dst2 + (uint32_t)(k << 3), id_q[k]);
                    }
                }
            }

            c->x[0] = (uint64_t)x25_ts;
            t27_call_0311cc80(c, 0x02f5ebe4ull);

            c->x[0] = (uint64_t)cloth_inst;
            c->x[1] = (uint64_t)(uint32_t)x23;
            c->x[2] = (uint64_t)x25_ts;
            t27_call(c, 0x0305cc40ull, 0x02f5ebf4ull);

            c->x[0] = (uint64_t)x25_ts;
            t27_call(c, 0x02f8d970ull, 0x02f5ebfcull);
        }
    }

    {
        uint32_t ent = t27_cloth_entry(m, x20, w19);
        m_st64(m, ent, (uint64_t)cloth_inst);
    }

    // Skip 1-insn `ret` 0x02f83340
    c->x[0] = 1ull;
    c->sp = saved_sp;
}

// 21. 0x02b4c7c0 (451 insns, main_p7, 1.41% self / 3.92% incl Title, 0.82% self / 2.17% incl Island):
//     gsys::ModelScene::commitRenderState — ldarb-free, inlines 0x0297b560, fast-paths disabled debug hooks.
void hle_game_02b4c7c0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x80ull);
    c->sp = (uint64_t)sp;

    // 0x02b4c7e0..0x02b4c810: inlined profiler push 0x02b44a80 (fast-path skip when disabled)
    uint32_t prof_slot = m_ldp32(m, 0x0431a6e8u);
    uint32_t prof_obj = m_ldp32(m, prof_slot);
    if (prof_obj != 0u && m_ld8(m, prof_obj + 0x94u) != 0u && m_ld32(m, prof_obj + 0x90u) != 0u) {
        uint64_t ss_vt = m_ld64(m, 0x042d0668u) + 0x10ull;
        m_st64(m, sp + 0x10u, ss_vt);
        m_st64(m, sp + 0x18u, 0x0393d076ull);
        uint8_t tog = m_ld8(m, prof_obj + 0x78u);
        m_st8(m, prof_obj + 0x78u, (uint8_t)(1u - tog));
        uint32_t col_va = 0x041b5a08u + (3u << 5) + ((uint32_t)tog << 4);
        uint32_t sub_sp = sp - 0x20u;
        c->sp = (uint64_t)sub_sp;
        m_st64(m, sub_sp,      m_ld64(m, col_va));
        m_st64(m, sub_sp + 8u, m_ld64(m, col_va + 8u));
        if (m_ld64(m, prof_obj + 0x70u) != 0ull) {
            m_st32(m, sub_sp + 0xcu, 0u);
        }
        uint32_t inner = m_ldp32(m, prof_obj + 0x98u);
        uint32_t vt = m_ldp32(m, inner);
        uint64_t fn = m_ld64(m, vt + 0x10u);
        c->x[0] = (uint64_t)inner;
        c->x[1] = (uint64_t)(sp + 0x10u);
        c->x[2] = (uint64_t)sub_sp;
        t27_call(c, fn, 0x02b44ae8ull);
        c->sp = (uint64_t)sp;
    }

    uint32_t x26 = m_ldp32(m, m_ldp32(m, 0x042e8158u));

    prof_obj = m_ldp32(m, prof_slot);
    if (prof_obj != 0u) {
        c->x[0] = (uint64_t)prof_obj;
        t27_call_02b447c0(c, 0x02b4c82cull);
    }

    uint32_t dyn_alloc = m_ldp32(m, m_ldp32(m, 0x042e70c0u));
    if (dyn_alloc != 0u) {
        c->x[0] = (uint64_t)dyn_alloc;
        t27_call_02a08200(c, 0x02b4c840ull);
    }

    {
        uint32_t flg = (m_ld32(m, x19 + 0x46cu) & 0xfffff3ffu) | 0x1cu;
        m_st32(m, x19 + 0x46cu, flg);
    }

    // Inlined 0x0297b560(x19): *(ptr*)(*(ptr*)(x19 + 0xb0) + 0x40)
    uint32_t x20_ctx = m_ldp32(m, m_ldp32(m, x19 + 0xb0u) + 0x40u);

    // ldarb-free guard check #1 (0x043192f0)
    {
        uint32_t g1 = m_ldp32(m, 0x043192f0u);
        if ((m_ld8(m, g1) & 1u) == 0u) {
            c->x[0] = (uint64_t)g1;
            t27_call(c, 0x0320e3e0ull, 0x02b4ce9cull);
            if ((uint32_t)c->x[0] != 0u) {
                uint64_t vt = m_ld64(m, 0x04319320u) + 0x10ull;
                m_st64(m, m_ldp32(m, 0x043192f8u), vt);
                c->x[0] = (uint64_t)g1;
                t27_call(c, 0x0320e3f0ull, 0x02b4cec4ull);
            }
        }
    }

    if (x20_ctx != 0u) {
        uint32_t vt = m_ldp32(m, x20_ctx);
        uint64_t rtti_fn = m_ld64(m, vt);
        c->x[0] = (uint64_t)x20_ctx;
        c->x[1] = m_ld64(m, 0x043192f8u);
        t27_call(c, rtti_fn, 0x02b4c888ull);
        if ((c->x[0] & 1ull) != 0ull) {
            uint8_t b242 = m_ld8(m, x20_ctx + 0x242u);
            if ((b242 & 1u) == 0u) {
                uint32_t f468 = m_ld32(m, x19 + 0x468u);
                b242 = (f468 & 1u) ? (uint8_t)(b242 | 1u) : (uint8_t)(b242 & 0xfeu);
                m_st8(m, x20_ctx + 0x242u, b242);
            } else {
                uint32_t f46c = m_ld32(m, x19 + 0x46cu) | 0x400u;
                m_st32(m, x19 + 0x46cu, f46c);
                b242 = m_ld8(m, x20_ctx + 0x242u);
                if ((b242 & 2u) == 0u) {
                    m_st32(m, x19 + 0x46cu, f46c & ~8u);
                    uint32_t f468 = m_ld32(m, x19 + 0x468u);
                    b242 = m_ld8(m, x20_ctx + 0x242u);
                    b242 = (f468 & 1u) ? (uint8_t)(b242 | 1u) : (uint8_t)(b242 & 0xfeu);
                    m_st8(m, x20_ctx + 0x242u, b242);
                } else {
                    m_st32(m, x19 + 0x46cu, f46c & ~4u);
                }
            }
            uint32_t f468_a = m_ld32(m, x19 + 0x468u);
            uint64_t cb_ctx = (f468_a & 2u) ? m_ld64(m, 0x0431afd0u) : 0ull;
            m_st64(m, x20_ctx + 0x160u, cb_ctx);
            uint32_t f468_b = m_ld32(m, x19 + 0x468u);
            uint64_t cb_fn = (f468_b & 2u) ? 0x02b4e5b0ull : 0ull;
            m_st64(m, x20_ctx + 0x168u, cb_fn);
        }
    }

    // Viewport / dynamic resolution update (bit 0 of [x19 + 0x46b])
    if ((m_ld8(m, x19 + 0x46bu) & 1u) != 0u) {
        float s2 = (float)(int32_t)m_ld32(m, x19 + 0x3a8u);
        float s3 = (float)(int32_t)m_ld32(m, x19 + 0x3acu);
        int32_t w8_w = (int32_t)m_ld32(m, x19 + 0x5d0u);
        int32_t w9_h = (int32_t)m_ld32(m, x19 + 0x5d4u);
        float s0 = (float)w8_w / s2;
        float s1 = (float)w9_h / s3;
        m_stf32(m, x19 + 0x4c8u, s0);
        m_stf32(m, x19 + 0x4ccu, s1);

        uint32_t x10_tgt;
        uint32_t out_h;
        if (m_ld8(m, x19 + 0x465u) != 0u) {
            m_st32(m, x19 + 0x368u, (uint32_t)w8_w);
            m_st32(m, x19 + 0x36cu, (uint32_t)w9_h);
            x10_tgt = m_ldp32(m, m_ldp32(m, x26 + 0x18u));
            m_st32(m, x10_tgt + 0x6c0u, (uint32_t)w8_w);
            out_h = m_ld32(m, x19 + 0x5d4u);
        } else {
            uint32_t bw = m_ld32(m, x19 + 0x368u);
            uint32_t out_w;
            if (s0 < s1) {
                out_w = bw;
                float bh_f = (float)(int32_t)m_ld32(m, x19 + 0x36cu);
                out_h = (uint32_t)t27_fcvtzs_i32((s1 / s0) * bh_f);
            } else {
                float bw_f = (float)(int32_t)bw;
                out_w = (uint32_t)t27_fcvtzs_i32((s0 / s1) * bw_f);
                out_h = m_ld32(m, x19 + 0x36cu);
            }
            x10_tgt = m_ldp32(m, m_ldp32(m, x26 + 0x18u));
            m_st32(m, x10_tgt + 0x6c0u, out_w);
        }
        m_st32(m, x10_tgt + 0x6c4u, out_h);
        m_st32(m, x10_tgt + 0x710u, m_ld32(m, x10_tgt + 0x710u) | 0x200u);
        m_st32(m, x19 + 0x468u, m_ld32(m, x19 + 0x468u) & 0xfeffffffu);
    }

    // sp + 0x10 holds int32_t[2] = {-1, -1}
    m_st64(m, sp + 0x10u, ~0ull);

    uint32_t w8_mode = m_ld32(m, x19 + 0x480u);
    uint32_t w9_prev = m_ld32(m, x19 + 0x484u);
    if (w8_mode != w9_prev) {
        m_st32(m, x19 + 0x488u, 0u);
        if (w8_mode == 0u || w8_mode == 2u) {
            int32_t n_views = (int32_t)m_ld32(m, x26 + 0x10u);
            for (int32_t i = 0; i < n_views; ) {
                uint32_t slot_va = x19 + 0x340u + ((uint32_t)i << 3);
                uint32_t view_obj = m_ldp32(m, slot_va);
                if (view_obj != 0u) {
                    m_st16(m, view_obj + 0xaa4u, (uint16_t)(m_ld16(m, view_obj + 0xaa4u) | 8u));
                    m_st64(m, slot_va, 0ull);
                    n_views = (int32_t)m_ld32(m, x26 + 0x10u);
                }
                i++;
            }
        } else if (w8_mode == 1u) {
            if ((m_ld8(m, x19 + 0x470u) & 0x10u) == 0u) {
                int32_t n_views = (int32_t)m_ld32(m, x26 + 0x10u);
                if (n_views >= 1) {
                    uint32_t ptr_va = x19 + 0x338u;
                    int32_t i = 0;
                    do {
                        uint64_t obj = m_ld64(m, ptr_va);
                        if (obj != 0ull) {
                            m_st16(m, (uint32_t)obj + 0xaa4u, (uint16_t)(m_ld16(m, (uint32_t)obj + 0xaa4u) | 4u));
                            obj = m_ld64(m, ptr_va);
                        }
                        ptr_va += 8u;
                        m_st64(m, ptr_va, obj);
                        i++;
                    } while (i < (int32_t)m_ld32(m, x26 + 0x10u));
                }
            }
        }
        w8_mode = m_ld32(m, x19 + 0x480u);
        m_st32(m, x19 + 0x484u, w8_mode);
        m_st32(m, x19 + 0x46cu, m_ld32(m, x19 + 0x46cu) & 0xffffffdfu);
    }

    int skip_second_flag_clear = 0;
    if (w8_mode == 2u) {
        if (m_ld8(m, x19 + 0x48cu) != 0u) {
            m_st32(m, x19 + 0x490u, m_ld32(m, x19 + 0x490u) & 0xfffffffeu);
        }
        m_st32(m, x19 + 0x46cu, m_ld32(m, x19 + 0x46cu) & 0xffffffefu);
    } else if (w8_mode == 1u) {
        if ((m_ld8(m, x19 + 0x470u) & 0x10u) == 0u) {
            uint32_t f46c = m_ld32(m, x19 + 0x46cu);
            if ((f46c & 0x20u) != 0u) {
                int32_t n_layers = (int32_t)m_ld32(m, x26 + 0x20u);
                if (n_layers >= 1) {
                    uint32_t g2 = m_ldp32(m, 0x042e8160u);
                    uint32_t rtti2 = m_ldp32(m, 0x042e8168u);
                    uint64_t rtti2_vt = m_ld64(m, 0x042e8170u) + 0x10ull;
                    int32_t cur_n = n_layers;
                    int32_t idx = 0;
                    do {
                        uint32_t layers = m_ldp32(m, x26 + 0x28u);
                        uint32_t loff = ((uint32_t)idx < (uint32_t)cur_n) ? ((uint32_t)idx << 3) : 0u;
                        uint32_t layer = m_ldp32(m, layers + loff);

                        if ((m_ld8(m, g2) & 1u) == 0u) {
                            c->x[0] = (uint64_t)g2;
                            t27_call(c, 0x0320e3e0ull, 0x02b4cb4cull);
                            if ((uint32_t)c->x[0] != 0u) {
                                m_st64(m, rtti2, rtti2_vt);
                                c->x[0] = (uint64_t)g2;
                                t27_call(c, 0x0320e3f0ull, 0x02b4cb5cull);
                            }
                        }

                        if (layer != 0u) {
                            uint32_t vt = m_ldp32(m, layer);
                            uint64_t fn = m_ld64(m, vt + 0x10u);
                            c->x[0] = (uint64_t)layer;
                            c->x[1] = (uint64_t)rtti2;
                            t27_call(c, fn, 0x02b4cb94ull);
                            if ((c->x[0] & 1ull) != 0ull) {
                                uint8_t b91 = m_ld8(m, layer + 0x91u);
                                int32_t v_idx = (b91 == 0xffu) ? (int32_t)(int8_t)m_ld8(m, layer + 0x90u)
                                                               : (int32_t)(int8_t)b91;
                                if ((int32_t)m_ld32(m, x26 + 0x10u) > v_idx) {
                                    uint32_t expected = m_ldp32(m, x19 + 0x340u + (uint32_t)(v_idx * 8));
                                    if (expected == layer) {
                                        m_st32(m, sp + 0x10u + (uint32_t)(v_idx * 4), (uint32_t)idx);
                                    }
                                }
                            }
                        }

                        cur_n = (int32_t)m_ld32(m, x26 + 0x20u);
                        idx++;
                    } while (idx < cur_n);
                }
                f46c = m_ld32(m, x19 + 0x46cu);
            }
            if ((f46c & 4u) != 0u) {
                m_st32(m, x19 + 0x46cu, f46c | 0x20u);
            }
        }
        if ((m_ld8(m, x19 + 0x46au) & 0x10u) == 0u) {
            m_st32(m, x19 + 0x46cu, m_ld32(m, x19 + 0x46cu) & 0xffffffefu);
        }
    } else if (w8_mode == 0u) {
        if (m_ld8(m, x19 + 0x48cu) != 0u) {
            m_st32(m, x19 + 0x490u, m_ld32(m, x19 + 0x490u) | 1u);
            m_st8(m, x19 + 0x48cu, 0u);
        }
        skip_second_flag_clear = 1;
    }
    (void)skip_second_flag_clear;

    // Second pass over layers [x26 + 0x20]
    {
        int32_t cur_n = (int32_t)m_ld32(m, x26 + 0x20u);
        if (cur_n >= 1) {
            uint32_t g2 = m_ldp32(m, 0x042e8160u);
            uint32_t rtti2 = m_ldp32(m, 0x042e8168u);
            uint64_t rtti2_vt = m_ld64(m, 0x042e8170u) + 0x10ull;
            uint32_t g3 = m_ldp32(m, 0x042e8230u);
            uint32_t rtti3 = m_ldp32(m, 0x042e8238u);
            uint64_t rtti3_vt = m_ld64(m, 0x042e8248u) + 0x10ull;

            int32_t idx = 0;
            do {
                uint32_t layers = m_ldp32(m, x26 + 0x28u);
                uint32_t loff = ((uint32_t)idx < (uint32_t)cur_n) ? ((uint32_t)idx << 3) : 0u;
                uint32_t layer = m_ldp32(m, layers + loff);

                if ((m_ld8(m, g2) & 1u) == 0u) {
                    c->x[0] = (uint64_t)g2;
                    t27_call(c, 0x0320e3e0ull, 0x02b4cc78ull);
                    if ((uint32_t)c->x[0] != 0u) {
                        m_st64(m, rtti2, rtti2_vt);
                        c->x[0] = (uint64_t)g2;
                        t27_call(c, 0x0320e3f0ull, 0x02b4cc8cull);
                    }
                }

                if (layer != 0u) {
                    uint32_t vt = m_ldp32(m, layer);
                    uint64_t fn = m_ld64(m, vt + 0x10u);
                    c->x[0] = (uint64_t)layer;
                    c->x[1] = (uint64_t)rtti2;
                    t27_call(c, fn, 0x02b4cce4ull);
                    if ((c->x[0] & 1ull) != 0ull) {
                        uint16_t lf = m_ld16(m, layer + 0xaa4u);
                        if ((lf & 0x40u) != 0u) {
                            uint16_t lf_no0 = (uint16_t)(lf & 0xfffeu);
                            m_st16(m, layer + 0xaa4u, lf_no0);
                            uint32_t f470 = m_ld32(m, x19 + 0x470u);
                            uint16_t lf_new = (f470 & 0x400u) ? (uint16_t)(lf_no0 | 0x20u)
                                                              : (uint16_t)(lf & 0xffdeu);
                            m_st16(m, layer + 0xaa4u, lf_new);

                            uint8_t b91 = m_ld8(m, layer + 0x91u);
                            int32_t v_idx = (b91 == 0xffu) ? (int32_t)(int8_t)m_ld8(m, layer + 0x90u)
                                                           : (int32_t)(int8_t)b91;
                            int32_t cutoff = (int32_t)m_ld32(m, sp + 0x10u + (uint32_t)(v_idx * 4));
                            if (cutoff != -1 && idx < cutoff) {
                                lf_new = (uint16_t)(lf_new | 1u);
                                m_st16(m, layer + 0xaa4u, lf_new);
                            }

                            if ((m_ld8(m, g3) & 1u) == 0u) {
                                c->x[0] = (uint64_t)g3;
                                t27_call(c, 0x0320e3e0ull, 0x02b4cc9cull);
                                if ((uint32_t)c->x[0] != 0u) {
                                    m_st64(m, rtti3, rtti3_vt);
                                    c->x[0] = (uint64_t)g3;
                                    t27_call(c, 0x0320e3f0ull, 0x02b4ccb0ull);
                                }
                            }

                            uint32_t vt2 = m_ldp32(m, layer);
                            uint64_t fn2 = m_ld64(m, vt2 + 0x10u);
                            c->x[0] = (uint64_t)layer;
                            c->x[1] = (uint64_t)rtti3;
                            t27_call(c, fn2, 0x02b4cd5cull);
                            if ((c->x[0] & 1ull) == 0ull) {
                                uint32_t vt3 = m_ldp32(m, layer);
                                uint64_t fn3 = m_ld64(m, vt3 + 0x88u);
                                c->x[0] = (uint64_t)layer;
                                t27_call(c, fn3, 0x02b4cd70ull);
                                uint16_t lf2 = m_ld16(m, layer + 0xaa4u);
                                if ((c->x[0] & 1ull) != 0ull) {
                                    lf2 = (uint16_t)(lf2 | 1u);
                                } else {
                                    if ((m_ld8(m, x19 + 0x468u) & 0x40u) != 0u) {
                                        lf2 = (uint16_t)(lf2 & 0xfffeu);
                                    } else {
                                        lf2 = (uint16_t)(lf2 | 1u);
                                    }
                                }
                                m_st16(m, layer + 0xaa4u, lf2);
                            }
                        }
                    }
                }

                cur_n = (int32_t)m_ld32(m, x26 + 0x20u);
                idx++;
            } while (idx < cur_n);
        }
    }

    // Post-loop commit steps
    m_st32(m, x19 + 0x488u, m_ld32(m, x19 + 0x488u) + 1u);

    {
        uint32_t obj = m_ldp32(m, m_ldp32(m, 0x042e8aa0u));
        if (obj != 0u) {
            c->x[0] = (uint64_t)obj;
            c->x[1] = (m_ld32(m, x19 + 0x484u) != 0u) ? 1ull : 0ull;
            t27_call_02ad0410(c, 0x02b4cdd8ull);
        }
    }
    {
        uint32_t obj = m_ldp32(m, m_ldp32(m, 0x0431a768u));
        if (obj != 0u) {
            uint32_t g = m_ldp32(m, m_ldp32(m, 0x042d4d60u));
            c->x[0] = (uint64_t)obj;
            c->x[1] = m_ld64(m, g + 0x58u);
            t27_call_02aeb550(c, 0x02b4cdfcull);
        }
    }

    m_st32(m, x19 + 0x490u, m_ld32(m, x19 + 0x490u) & 0xfffffffdu);
    m_st32(m, x26 + 0x190u, m_ld32(m, x26 + 0x190u) | 4u);
    if (m_ld32(m, x26 + 0x518u) == 1u) {
        m_st32(m, x19 + 0x490u, m_ld32(m, x19 + 0x490u) | 2u);
    }

    // 0x02b4ce3c: 0x02a00d30 is a 1-insn `ret` no-op -> skipped!

    // 0x02b4ce40..0x02b4ce50: inlined 0x02b48e80 null-check
    {
        uint32_t obj = m_ldp32(m, m_ldp32(m, 0x0431af48u));
        if (obj != 0u) {
            uint32_t inner = m_ldp32(m, m_ldp32(m, 0x0431a790u));
            if (inner != 0u) {
                c->x[0] = (uint64_t)inner;
                t27_call_02ac1100(c, 0x02b4ce54ull);
            }
        }
    }

    m_st32(m, x19 + 0x46cu, m_ld32(m, x19 + 0x46cu) | 1u);

    // 0x02b4ce60..0x02b4ce6c: profiler pop 0x02b44b00 (fast-path skip when disabled)
    {
        uint32_t p = m_ldp32(m, prof_slot);
        if (p != 0u && m_ld8(m, p + 0x94u) != 0u && m_ld32(m, p + 0x90u) != 0u) {
            uint32_t inner = m_ldp32(m, p + 0x98u);
            uint32_t vt = m_ldp32(m, inner);
            uint64_t fn = m_ld64(m, vt + 0x18u);
            c->x[0] = (uint64_t)inner;
            t27_call(c, fn, 0x02b4ce70ull);
        }
    }

    c->sp = saved_sp;
}

// 22. 0x02b4e5b0 (1 insn `ret`): empty callback leaf
void hle_game_02b4e5b0(Cpu *c) {
    (void)c;
}

// 23. 0x0149aab0 (200 insns, 0.67% Island / 0.94% Title):
//     FieldObj::submitDraw — ldarb-free, skips 1-insn `ret` no-ops 0x01040040 & 0x01a13820.
ACNH_HOT_O3 void hle_game_0149aab0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t w2  = (uint32_t)c->x[2];
    uint64_t x21 = c->x[3];
    float s8_in  = v_get_f32(c, 0u);

    uint64_t flg64 = m_ld64(m, x20 + 0xd0u);
    if (((uint32_t)flg64 & 0x100u) != 0u && (w2 & 1u) == 0u) {
        c->x[0] = 0ull;
        return;
    }

    if ((flg64 & 0x40000000ull) == 0ull) {
        m_st64(m, x20 + 0xd0u, flg64 | 0x40000000ull);
    }
    if ((flg64 & 0x80008ull) != 0ull) {
        c->x[0] = 0ull;
        return;
    }

    // Wave Q8 Rank 2.4: Fast-path inactive non-flag-4 entries BEFORE setting up guest stack frame!
    uint32_t kind_pre = m_ld32(m, x20 + 0xc4u);
    if (((uint32_t)flg64 & 4u) == 0u) {
        if (kind_pre > 3u) {
            c->x[0] = 0ull;
            return;
        }
        if (kind_pre == 0u &&
            (m_ld8(m, x20 + 0xd2u) & 2u) == 0u &&
            (int8_t)m_ld8(m, x20 + 0xe0u) < 0 &&
            m_ld32(m, x20 + 0xc8u) == 0x19u) {
            c->x[0] = 0ull;
            return;
        }
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)sp;

    if (((uint32_t)flg64 & 4u) != 0u) {
        c->x[0] = (uint64_t)(sp + 0x18u);
#ifndef GAME_HOT_HLE_STANDALONE
        {
            uint64_t saved_lr = c->x[30];
            c->x[30] = 0x0149ab64ull;
            hle_game_01a13760(c);
            c->x[30] = saved_lr;
        }
#else
        t27_call(c, 0x01a13760ull, 0x0149ab64ull);
#endif

        uint64_t vt = m_ld64(m, 0x042e2100u) + 0x10ull;
        m_st64(m, sp + 0x18u, vt);
        c->x[0] = (uint64_t)(sp + 0x18u);
        c->x[1] = 0ull;
        c->x[2] = (uint64_t)(x20 + 0x70u);
        t27_call(c, 0x0163cc00ull, 0x0149ab84ull);

        uint32_t w8_id = m_ld32(m, (uint32_t)c->x[0]);
        m_st32(m, sp + 0x10u, w8_id);
        uint32_t w21_reject = 1u;
        if (w8_id != 0u) {
            c->x[0] = (uint64_t)sp;
            c->x[1] = (uint64_t)(sp + 0x10u);
            c->x[2] = x21;
            c->x[3] = 0ull;
#ifndef GAME_HOT_HLE_STANDALONE
            {
                uint64_t saved_lr = c->x[30];
                c->x[30] = 0x0149aba4ull;
                hle_game_0103fef0(c);
                c->x[30] = saved_lr;
            }
#else
            t27_call(c, 0x0103fef0ull, 0x0149aba4ull);
#endif

            uint32_t actor = m_ldp32(m, sp);
            if (actor != 0u) {
                uint32_t g = m_ldp32(m, 0x042d1610u);
                if ((m_ld8(m, g) & 1u) == 0u) {
                    c->x[0] = (uint64_t)g;
                    t27_call(c, 0x0320e3e0ull, 0x0149ada4ull);
                    if ((uint32_t)c->x[0] != 0u) {
                        uint64_t rvt = m_ld64(m, 0x042d0520u) + 0x10ull;
                        m_st64(m, m_ldp32(m, 0x042d1618u), rvt);
                        c->x[0] = (uint64_t)g;
                        t27_call(c, 0x0320e3f0ull, 0x0149adccull);
                    }
                }
                uint32_t avt = m_ldp32(m, actor);
#ifndef GAME_HOT_HLE_STANDALONE
                // Wave Q12: Inline verified PutItem / FtrActor / FieldItem / Grid RTTI checks
                // against [0x042d1618] (guard [0x042d1610] already initialized above).
                // Each fast-path was verified from ARM64 NSO disassembly to return 1 with 0 side
                // effects once its static typeinfo guards have bit 0 set!
                int rtti_ok = -1;
                if (__builtin_expect(avt == 0x04073948u, 1)) {
                    // PutItem (rfn=0x016032e0): guards [0x042d6e08], [0x042d1dc0]
                    if (((m_ld8(m, m_ldp32(m, 0x042d6e08u)) &
                          m_ld8(m, m_ldp32(m, 0x042d1dc0u))) & 1u) != 0u) {
                        rtti_ok = 1;
                    }
                } else if (avt == 0x0406dc68u) {
                    // FtrActor (rfn=0x015e0af0): guards [0x042e4f70], [0x042d7710]
                    if (((m_ld8(m, m_ldp32(m, 0x042e4f70u)) &
                          m_ld8(m, m_ldp32(m, 0x042d7710u))) & 1u) != 0u) {
                        rtti_ok = 1;
                    }
                } else if (avt == 0x04074da0u) {
                    // PutItem sub (rfn=0x0162a260): guards [0x042e6ca0], [0x042d1dc0]
                    if (((m_ld8(m, m_ldp32(m, 0x042e6ca0u)) &
                          m_ld8(m, m_ldp32(m, 0x042d1dc0u))) & 1u) != 0u) {
                        rtti_ok = 1;
                    }
                } else if (avt == 0x04075f28u) {
                    // FieldItem sub (rfn=0x0165e460): guards [0x042e6f48], [0x042d1dc0]
                    if (((m_ld8(m, m_ldp32(m, 0x042e6f48u)) &
                          m_ld8(m, m_ldp32(m, 0x042d1dc0u))) & 1u) != 0u) {
                        rtti_ok = 1;
                    }
                } else if (avt == 0x04026908u) {
                    // FieldGrid actor (rfn=0x01070d40): guard [0x042d2b78]
                    if ((m_ld8(m, m_ldp32(m, 0x042d2b78u)) & 1u) != 0u) {
                        rtti_ok = 1;
                    }
                }
                if (__builtin_expect(rtti_ok < 0, 0)) {
                    uint64_t rfn = m_ld64(m, avt + 0x20u);
                    c->x[0] = (uint64_t)actor;
                    c->x[1] = m_ld64(m, 0x042d1618u);
                    t27_call(c, rfn, 0x0149abd4ull);
                    rtti_ok = (int)(c->x[0] & 1ull);
                }
                if (rtti_ok == 0) {
                    m_st8(m, sp + 0xau, 0u);
                }
#else
                uint64_t rfn = m_ld64(m, avt + 0x20u);
                c->x[0] = (uint64_t)actor;
                c->x[1] = m_ld64(m, 0x042d1618u);
                t27_call(c, rfn, 0x0149abd4ull);
                if ((c->x[0] & 1ull) == 0ull) {
                    m_st8(m, sp + 0xau, 0u);
                }
#endif

                uint32_t a2 = m_ldp32(m, sp);
                if (a2 != 0u && m_ld8(m, sp + 8u) != 0u && m_ld8(m, sp + 0xau) != 0u) {
                    uint32_t comp = m_ldp32(m, a2 + 0x60u);
                    if (comp != 0u) {
                        w21_reject = 1u & ~(m_ld32(m, comp + 0x8f8u) >> 9);
                    }
                }
            }
            // Skip 1-insn `ret` 0x01040040
        }
        // Skip 1-insn `ret` 0x01a13820
        if (w21_reject != 0u) {
            c->x[0] = 0ull;
            c->sp = saved_sp;
            return;
        }
    }

    uint32_t kind = m_ld32(m, x20 + 0xc4u);
    if (kind > 3u) {
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }

    // Jump table 0x039f5dce: [63->0x149ac3c (case 0), 0->0x149ab40 (case 1), 116->0x149ad10 (case 2), 0->0x149ab40 (case 3)]
    if (kind == 0u) {
        m_st64(m, sp + 0x18u, m_ld64(m, x20 + 0xa4u));
        m_st64(m, sp + 0x20u, m_ld64(m, x20 + 0xacu));

        if ((m_ld8(m, x20 + 0xd2u) & 2u) != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
            // Wave Q8 Rank 2.4: Inline 0x014a43c0 (`~0x017b0230(*[0x042e23c0], x20+0x70, 0) & 1`)
            // directly via hle_game_017b0230 and reuse pure result instead of querying twice!
            uint32_t qres;
            {
                uint64_t saved_lr = c->x[30];
                c->x[0] = m_ld64(m, 0x042e23c0u);
                c->x[1] = (uint64_t)(x20 + 0x70u);
                c->x[2] = 0ull;
                c->x[30] = 0x014a43dcull;
                hle_game_017b0230(c);
                c->x[30] = saved_lr;
                qres = ((uint32_t)~c->x[0]) & 1u;
            }
            uint64_t f = m_ld64(m, x20 + 0xd0u);
            if (((qres ^ (uint32_t)(f >> 18)) & 1u) != 0u) {
                m_st8(m, x20 + 0xdcu, 0x28u);
                f = (qres != 0u) ? (f | 0x40000ull) : (f & ~0x40000ull);
                m_st64(m, x20 + 0xd0u, f);
            }
#else
            c->x[0] = (uint64_t)(x20 + 0x70u);
            t27_call(c, 0x014a43c0ull, 0x0149ac5cull);
            uint64_t f = m_ld64(m, x20 + 0xd0u);
            if ((((uint32_t)c->x[0] ^ (uint32_t)(f >> 18)) & 1u) != 0u) {
                m_st8(m, x20 + 0xdcu, 0x28u);
                c->x[0] = (uint64_t)(x20 + 0x70u);
                t27_call(c, 0x014a43c0ull, 0x0149ac78ull);
                f = m_ld64(m, x20 + 0xd0u);
                f = ((c->x[0] & 1ull) != 0ull) ? (f | 0x40000ull) : (f & ~0x40000ull);
                m_st64(m, x20 + 0xd0u, f);
            }
#endif
            float target_a = ((f & 0x40000ull) == 0ull) ? 1.0f : s8_in;
            uint8_t cnt = m_ld8(m, x20 + 0xdcu);
            if (cnt != 0u) {
                uint8_t next_cnt = (uint8_t)(cnt - 1u);
                m_st8(m, x20 + 0xdcu, next_cnt);
                float cur_a = m_ldf32(m, x20 + 0xb8u);
                float denom = (float)((int32_t)((uint32_t)next_cnt + 1u));
                target_a = cur_a - ((cur_a - target_a) / denom);
                m_stf32(m, x20 + 0xb8u, target_a);
            }
            m_stf32(m, sp + 0x1cu, target_a);
        }

        int8_t slot_s = (int8_t)m_ld8(m, x20 + 0xe0u);
        if (slot_s < 0) {
            if (m_ld32(m, x20 + 0xc8u) == 0x19u) {
                c->x[0] = 0ull;
                c->sp = saved_sp;
                return;
            }
            uint32_t col = m_ld32(m, x20 + 0xb4u);
            m_st32(m, sp + 0x00u, col);
            m_st32(m, sp + 0x04u, col);
            m_st32(m, sp + 0x08u, col);
        } else {
            uint32_t tbl = m_ldp32(m, 0x042e22d0u);
            uint32_t idx_u = (uint32_t)(uint8_t)slot_s;
            uint32_t ent = (idx_u < 0x78u) ? (tbl + (uint32_t)((int32_t)slot_s * 0x28)) : tbl;
            m_st64(m, sp + 0x00u, m_ld64(m, ent + 0x10u));
            m_st32(m, sp + 0x08u, m_ld32(m, ent + 0x18u));
        }

        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(x20 + 0x38u);
        c->x[2] = (uint64_t)(x20 + 8u);
        c->x[3] = (uint64_t)sp;
        c->x[4] = (uint64_t)(sp + 0x18u);
        c->x[5] = 1ull;
#ifndef GAME_HOT_HLE_STANDALONE
        {
            uint64_t saved_lr = c->x[30];
            c->x[30] = 0x0149ad94ull;
            hle_game_01059400(c);
            c->x[30] = saved_lr;
        }
#else
        t27_call(c, 0x01059400ull, 0x0149ad94ull);
#endif
        c->x[0] = c->x[0] & 1ull;
    } else {
        // kind == 1, 2, or 3
        if (kind == 2u) {
            int8_t slot_s = (int8_t)m_ld8(m, x20 + 0xe0u);
            if (slot_s >= 0) {
                uint32_t tbl = m_ldp32(m, 0x042e22d0u);
                uint32_t idx_u = (uint32_t)(uint8_t)slot_s;
                uint32_t ent = (idx_u < 0x78u) ? (tbl + (uint32_t)((int32_t)slot_s * 0x28)) : tbl;
                m_st64(m, sp + 0x18u, m_ld64(m, ent + 0x10u));
                m_st32(m, sp + 0x20u, m_ld32(m, ent + 0x18u));
            } else {
                uint32_t col = m_ld32(m, x20 + 0xb4u);
                m_st32(m, sp + 0x18u, col);
                m_st32(m, sp + 0x1cu, col);
                m_st32(m, sp + 0x20u, col);
            }
        } else {
            uint32_t col = m_ld32(m, x20 + 0xb4u);
            m_st32(m, sp + 0x18u, col);
            m_st32(m, sp + 0x1cu, col);
            m_st32(m, sp + 0x20u, col);
        }

        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(x20 + 0x38u);
        c->x[2] = (uint64_t)(x20 + 8u);
        c->x[3] = (uint64_t)(sp + 0x18u);
        c->x[4] = (uint64_t)(x20 + 0xa4u);
        c->x[5] = 0ull;
#ifndef GAME_HOT_HLE_STANDALONE
        {
            uint64_t saved_lr = c->x[30];
            c->x[30] = 0x0149ad94ull;
            hle_game_01059400(c);
            c->x[30] = saved_lr;
        }
#else
        t27_call(c, 0x01059400ull, 0x0149ad94ull);
#endif
        c->x[0] = c->x[0] & 1ull;
    }

    c->sp = saved_sp;
}

// 24. 0x02ae7b10 (223 insns, 0.49% Island / 0.65% Title):
//     gsys::Model::applyShaderAndDraw — direct-calls hle_game_02adc4e0, inlines 5 leaf getters.
void hle_game_02ae7b10(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    int32_t  w20 = (int32_t)c->x[2];
    uint32_t w23 = (uint32_t)c->x[3];

    if ((int32_t)(uint32_t)m_ld8(m, x21 + 0x25bu) <= w20) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x90ull);
    c->sp = (uint64_t)sp;

    uint32_t x22 = m_ldp32(m, x19 + 0x18u);

    // Direct C call to hle_game_02adc4e0(x19, x21, w20, w23)
    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)x21;
    c->x[2] = (uint64_t)(uint32_t)w20;
    c->x[3] = (uint64_t)w23;
    t27_call_02adc4e0(c, 0x02ae7b5cull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->sp = saved_sp;
        return;
    }

    uint8_t b25a = m_ld8(m, x21 + 0x25au);
    if (((w23 & (uint32_t)b25a) & 4u) != 0u) {
        c->x[0] = m_ld64(m, x21 + 0x250u);
        c->x[1] = (uint64_t)x22;
        c->x[2] = (uint64_t)m_ld8(m, x19 + 0x20u);
        c->x[3] = 0ull;
        t27_call_02ae8410(c, 0x02ae7b80ull);
        if ((c->x[0] & 1ull) == 0ull) {
            c->sp = saved_sp;
            return;
        }
        b25a = m_ld8(m, x21 + 0x25au);
    }

    uint32_t x13 = m_ldp32(m, x19 + 0x1c0u);
    if ((b25a & 0x10u) != 0u) {
        uint32_t x9_mdl = m_ldp32(m, x21 + 8u);
        uint32_t w10_mi = (uint32_t)m_ld16(m, x21 + 0x14u);
        uint32_t x24_mat = m_ldp32(m, x9_mdl + 0x118u) + w10_mi * 0x70u;
        if ((~m_ld32(m, x24_mat + 8u) & 0xeu) == 0u) {
            uint32_t w8_slot = (uint32_t)m_ld8(m, x19 + 0x21u);
            uint32_t word = m_ld32(m, x21 + 0x230u + ((w8_slot >> 1) & 0x7cu));
            uint32_t bits = (word >> ((w8_slot & 7u) << 1)) & 3u;
            uint32_t idx  = (w8_slot << 2) | bits;
            uint32_t x25_tbl = m_ldp32(m, x13 + idx * 0x38u + 0x28u);
            uint32_t w28_cnt = (uint32_t)m_ld8(m, x25_tbl);
            if (w28_cnt != 0u) {
                uint32_t w27_buf = (uint32_t)(m_ld8(m, x9_mdl + 0x2e5u) & 3u);
                uint32_t cmd_ctx = x22 + 8u;
                for (uint32_t k = 0u; k < w28_cnt; k++) {
                    // Inlined 0x02a2c960(x25_tbl, k)
                    uint32_t ubo_idx = (uint32_t)m_ld8(m, x25_tbl + (uint32_t)((int32_t)k * 0x18) + 0x18u);
                    // Inlined 0x02965c70(x24_mat, ubo_idx, w27_buf)
                    uint32_t ubo_arr = m_ldp32(m, x24_mat + 0x48u);
                    uint32_t ubo_obj = 0u;
                    if (ubo_arr != 0u) {
                        uint32_t sub = m_ldp32(m, ubo_arr + (uint32_t)((int32_t)ubo_idx * 8));
                        if (sub != 0u) {
                            ubo_obj = sub + (uint32_t)((int32_t)w27_buf * 0x48);
                        }
                    }
                    if (ubo_obj != 0u) {
                        m_st64(m, sp + 0x18u, 0ull);
                        m_st64(m, sp + 0x20u, 0ull);
                        c->x[0] = (uint64_t)ubo_obj;
                        c->x[1] = (uint64_t)(sp + 0x18u);
                        t27_call_028fa0e0(c, 0x02ae7c34ull);

                        // Inlined 0x02a2c940 & 0x02a2c950
                        uint32_t ent_va = x25_tbl + (uint32_t)((int32_t)k * 0x18);
                        uint32_t loc3 = m_ld32(m, ent_va + 0x10u);
                        uint32_t loc4 = m_ld32(m, ent_va + 0x14u);

                        c->x[0] = (uint64_t)cmd_ctx;
                        c->x[1] = (uint64_t)k;
                        c->x[2] = (uint64_t)(sp + 0x18u);
                        c->x[3] = (uint64_t)loc3;
                        c->x[4] = (uint64_t)loc4;
                        t27_call_028fa790(c, 0x02ae7c68ull);
                    }
                }
            }
            m_st16(m, x19 + 0x36u, (uint16_t)(m_ld16(m, x19 + 0x36u) | 0x200u));
            b25a = m_ld8(m, x21 + 0x25au);
        }
    }

    uint32_t masked = w23 & (uint32_t)b25a;
    if ((masked & 8u) != 0u) {
        c->x[0] = m_ld64(m, x21 + 0x250u);
        c->x[1] = (uint64_t)x22;
        c->x[2] = (uint64_t)m_ld8(m, x19 + 0x20u);
        t27_call_02ae82f0(c, 0x02ae7ca0ull);
        c->sp = saved_sp;
        return;
    }

    if ((masked & 1u) != 0u) {
        uint32_t x9_pass = m_ldp32(m, x19 + 0x10u);
        uint32_t w8_idx  = (uint32_t)m_ld8(m, x19 + 0x39u);
        int32_t  w10_cur = (int32_t)(int8_t)m_ld8(m, x9_pass + 0xcu);
        uint32_t x23_shp = m_ldp32(m, x13 + 8u);

        int use_fast = 0;
        if ((int32_t)w8_idx == w10_cur) {
            uint32_t x10_sub = m_ldp32(m, x21 + 0x248u);
            uint32_t w11_si  = (uint32_t)m_ld8(m, x19 + 0x20u);
            if ((int32_t)(int8_t)m_ld8(m, x10_sub + w11_si * 0x18u + 0x10u) == w20) {
                use_fast = 1;
                uint32_t slot_va = x10_sub + w11_si * 0x18u;
                uint32_t sub_ptr = m_ldp32(m, slot_va);
                uint64_t extra   = m_ld64(m, slot_va + 8u);
                if (extra != 0ull) {
                    uint32_t mesh_arr = m_ldp32(m, x23_shp + 0x18u);
                    uint32_t mesh = mesh_arr + (uint32_t)(w20 * 0x38);
                    // Inlined 0x02ad5a00(b5b, h34)
                    int32_t a0 = (int32_t)(uint32_t)m_ld8(m, x23_shp + 0x5bu);
                    int32_t a1 = (int32_t)(uint32_t)m_ld16(m, mesh + 0x34u);
                    int32_t tmp = a1 + 1;
                    if (tmp < 0) tmp += 1;
                    tmp = (tmp >> 1) + 1;
                    int32_t n_ranges = (a0 <= 1) ? tmp : (a1 + 1);
                    uint64_t needed = (uint64_t)((int64_t)n_ranges * 6ll);
                    if (needed <= (uint64_t)m_ld32(m, x19 + 0x260u)) {
                        uint32_t dst_buf = m_ldp32(m, x19 + 0x258u);
                        c->x[0] = (uint64_t)dst_buf;
                        c->x[1] = (uint64_t)sub_ptr;
                        c->x[2] = m_ld64(m, slot_va + 8u);
                        t27_call_02963cf0(c, 0x02ae7d50ull);
                        sub_ptr = dst_buf;
                    }
                }
                uint32_t cnt16 = (uint32_t)m_ld16(m, sub_ptr + 2u);
                if (cnt16 != 0u) {
                    uint32_t p = sub_ptr + 8u;
                    do {
                        uint32_t m_idx = (uint32_t)m_ld16(m, p - 4u);
                        uint32_t first = (uint32_t)m_ld16(m, p - 8u);
                        uint32_t mesh = m_ldp32(m, x23_shp + 0x18u) + m_idx * 0x38u;
                        uint32_t cmd = m_ldp32(m, x19 + 0x18u) + 8u;
                        c->x[0] = (uint64_t)mesh;
                        c->x[1] = (uint64_t)cmd;
                        c->x[2] = (uint64_t)first;
                        c->x[3] = (uint64_t)cnt16;
                        c->x[4] = 1ull;
                        t27_call_02953320(c, 0x02ae7d88ull);
                        cnt16 = (uint32_t)m_ld16(m, p);
                        p += 6u;
                    } while (cnt16 != 0u);
                }
            }
        }

        if (!use_fast) {
            uint32_t frust = m_ldp32(m, x9_pass + 0x18u) + w8_idx * 0x410u + 0x2a0u;
            uint32_t x21_mat = m_ldp32(m, m_ldp32(m, x21 + 8u) + 0x118u)
                             + (uint32_t)m_ld16(m, x21 + 0x14u) * 0x70u;
            m_st64(m, sp + 0x18u, 0xffffffff00000000ull);
            m_st64(m, sp + 0x20u, 0ull);
            m_st32(m, sp + 0x28u, 0u);

            for (;;) {
                c->x[0] = (uint64_t)x21_mat;
                c->x[1] = (uint64_t)(sp + 0x18u);
                c->x[2] = (uint64_t)frust;
                c->x[3] = (uint64_t)(uint32_t)w20;
                t27_call_02965ca0(c, 0x02ae7dd8ull);
                if ((c->x[0] & 1ull) == 0ull) break;

                uint32_t mesh = m_ldp32(m, x23_shp + 0x18u) + (uint32_t)(w20 * 0x38);
                uint32_t cmd  = m_ldp32(m, x19 + 0x18u) + 8u;
                c->x[0] = (uint64_t)mesh;
                c->x[1] = (uint64_t)cmd;
                c->x[2] = (uint64_t)m_ld32(m, sp + 0x20u);
                c->x[3] = (uint64_t)m_ld32(m, sp + 0x24u);
                c->x[4] = 1ull;
                t27_call_02953320(c, 0x02ae7e00ull);
            }
        }
    } else {
        uint32_t lod_arr = m_ldp32(m, x13 + 0xe10u);
        uint32_t lod_ent = lod_arr + (uint32_t)(w20 * 0x260);
        if (m_ld8(m, lod_ent + 0x258u) != 0u && (m_ld8(m, x19 + 0x36u) & 0x20u) != 0u) {
            t27_call_nvn_call_cmd1(c, m_ld64(m, x22 + 0xc0u), lod_ent + 0x250u, 0x02ae7e88ull);
        } else {
            uint32_t shp = m_ldp32(m, x13 + 8u);
            uint32_t mesh = m_ldp32(m, shp + 0x18u) + (uint32_t)(w20 * 0x38);
            c->x[0] = (uint64_t)mesh;
            c->x[1] = (uint64_t)(x22 + 8u);
            c->x[2] = 0ull;
            c->x[3] = (uint64_t)m_ld16(m, mesh + 0x34u);
            c->x[4] = 1ull;
            t27_call_02953320(c, 0x02ae7e60ull);
        }
    }

    c->sp = saved_sp;
}

// ============================================================================
// Wave J — Direct-Call Instance UBO & Indirect Draw Callees of 0x02ae7b10 (3 PCs)
// ============================================================================

// 25. 0x029ca9b0 (7 insns): agl::driver::NVN::setPrimitiveRestart -> direct NVN C call
void hle_game_029ca9b0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x1 = (uint32_t)c->x[1];
    uint32_t w2 = (uint32_t)c->x[2];
    c->x[0] = m_ld64(m, x1 + 0xc0u);
    c->x[1] = (w2 != 0u) ? 1ull : 0ull;
    T27_TAIL_NVN_LOOKUP(c, 0x04318798u, nvnCommandBufferSetPrimitiveRestart);
}

// 26. 0x02ae8410 (26 insns): gsys::ModelInstance::bindUniformBlock -> direct hle_game_01661000
void hle_game_02ae8410(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x0_64 = c->x[0];
    uint32_t x0 = (uint32_t)x0_64;
    uint32_t w2 = (uint32_t)c->x[2];
    uint32_t w8 = (uint32_t)c->x[3];

    if (m_ld32(m, x0 + 0x2cu) == 0xffffffffu) {
        c->x[0] = 0ull;
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x20ull);
    c->sp = (uint64_t)sp;

    uint32_t arr = m_ldp32(m, x0 + 0x10u);
    uint32_t cnt = m_ld32(m, x0 + 8u);
    uint32_t ent = (cnt > w2) ? (uint32_t)((int64_t)arr + ((int64_t)(int32_t)w2 << 5)) : arr;

    uint64_t ubo_ptr = m_ld64(m, ent);
    uint32_t off0    = m_ld32(m, ent + 8u);
    uint64_t sz      = m_ld64(m, ent + 0x10u);
    uint32_t w4      = (uint32_t)sz * w8 + off0;
    uint64_t gpu_va  = m_ld64(m, (uint32_t)ubo_ptr + 0x70u);
    m_st64(m, sp + 8u, gpu_va);

    c->x[0] = ubo_ptr;
    // c->x[1] unchanged (cmd_ctx)
    c->x[2] = (uint64_t)(sp + 8u);
    c->x[3] = x0_64 + 0x2cull;
    c->x[4] = (uint64_t)w4;
    c->x[5] = sz;
    t27_call_01661000(c, 0x02ae8468ull);

    c->x[0] = 1ull;
    c->sp = saved_sp;
}

// 27. 0x02ae82f0 (32 insns): gsys::ModelInstance::drawIndirect -> direct NVN DrawElementsIndirect
void hle_game_02ae82f0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint64_t x20_64 = c->x[1];
    uint32_t x20 = (uint32_t)x20_64;
    uint32_t w19 = (uint32_t)c->x[2];

    uint32_t drv_slot = m_ldp32(m, 0x0430dda0u);
    c->x[0] = m_ld64(m, drv_slot);
    c->x[1] = x20_64;
    c->x[2] = (uint64_t)m_ld32(m, x21 + 0x30u);
    t27_call_029ca9b0(c, 0x02ae8320ull);

    uint32_t arr = m_ldp32(m, x21 + 0x10u);
    uint32_t cnt = m_ld32(m, x21 + 8u);
    uint32_t ent = (cnt > w19) ? (uint32_t)((int64_t)arr + ((int64_t)(int32_t)w19 << 5)) : arr;
    uint32_t buf = m_ldp32(m, ent);
    uint64_t off = m_ld64(m, ent + 8u);
    uint64_t ind_gpu = off + m_ld64(m, buf + 0x70u);

    c->x[0] = m_ld64(m, x20 + 0xc0u);
    c->x[1] = 4ull;
    c->x[2] = (uint64_t)m_ld32(m, x21 + 0x28u);
    c->x[3] = ind_gpu + 0x14ull;
    c->x[4] = ind_gpu;
    T27_CALL_NVN_LOOKUP(c, 0x043187d0u, nvnCommandBufferDrawElementsIndirect, 0x02ae8364ull);

    c->x[0] = m_ld64(m, drv_slot);
    c->x[1] = x20_64;
    c->x[2] = 0ull;
    t27_tailcall_029ca9b0(c);
}

// ============================================================================
// Tier-27 Cold-RPL Monsters & Top Pure Leaf HLE Registration Table (27 PCs)
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t27_cold_leaves_table[] = {
    // Group A — Micro-Leaves, Wrapper & Havok Leaves (12 PCs)
    { 0x02abd160u, hle_game_02abd160,     "game_02abd160_gsysModelAnim_blendWrap" },
    { 0x02990780u, hle_game_t27_02990780, "game_02990780_SafeString_assureTerm" },
    { 0x0298b400u, hle_game_0298b400,     "game_0298b400_seadMathf_atanIdx" },
    { 0x029da180u, hle_game_029da180,     "game_029da180_aglTexFmt_pixelBytes" },
    { 0x01f59280u, hle_game_01f59280,     "game_01f59280_ItemId_isSpecialEA79" },
    { 0x02c4cda0u, hle_game_02c4cda0,     "game_02c4cda0_TableLookupLeaf" },
    { 0x0173cbd0u, hle_game_0173cbd0,     "game_0173cbd0_WorldCurvature_unbend" },
    { 0x01f2c420u, hle_game_01f2c420,     "game_01f2c420_LockGuardRelease" },
    { 0x0118f700u, hle_game_0118f700,     "game_0118f700_FieldParam_getBit" },
    { 0x03084330u, hle_game_03084330,     "game_03084330_hclClothState_updateAabb" },
    { 0x030b59a0u, hle_game_030b59a0,     "game_030b59a0_hclStretchLink_solve" },
    { 0x030a31b0u, hle_game_030a31b0,     "game_030a31b0_hclTransformSet_apply" },

    // Group B — COLD RPL Monsters (12 PCs)
    { 0x01794d20u, hle_game_01794d20,     "game_01794d20_WorldMgr_calcAllSubsystems" },
    { 0x01055e20u, hle_game_01055e20,     "game_01055e20_StateMachine_cleanup" },
    { 0x011743b0u, hle_game_011743b0,     "game_011743b0_FieldCol_queryEdgeWall" },
    { 0x011758e0u, hle_game_011758e0,     "game_011758e0_FieldCol_queryCornerNW" },
    { 0x01175d70u, hle_game_01175d70,     "game_01175d70_FieldCol_queryCornerSW" },
    { 0x01176200u, hle_game_01176200,     "game_01176200_FieldCol_queryCornerSE" },
    { 0x01176680u, hle_game_01176680,     "game_01176680_FieldCol_queryCornerNE" },
    { 0x02f5e6d0u, hle_game_02f5e6d0,     "game_02f5e6d0_phiveCloth_setup" },
    { 0x02b4c7c0u, hle_game_02b4c7c0,     "game_02b4c7c0_gsysModelScene_commit" },
    { 0x02b4e5b0u, hle_game_02b4e5b0,     "game_02b4e5b0_gsysModelScene_noopCb" },
    { 0x0149aab0u, hle_game_0149aab0,     "game_0149aab0_FieldObj_submitDraw" },
    { 0x02ae7b10u, hle_game_02ae7b10,     "game_02ae7b10_gsysModel_applyShaderDraw" },

    // Wave J — Direct-Call Instance UBO & Indirect Draw Callees (3 PCs)
    { 0x029ca9b0u, hle_game_029ca9b0,     "game_029ca9b0_aglNVN_setPrimRestart" },
    { 0x02ae8410u, hle_game_02ae8410,     "game_02ae8410_ModelInst_bindUBO" },
    { 0x02ae82f0u, hle_game_02ae82f0,     "game_02ae82f0_ModelInst_drawIndirect" },
};

const uint32_t g_game_hot_hle_t27_cold_leaves_count =
    (uint32_t)(sizeof(g_game_hot_hle_t27_cold_leaves_table) /
               sizeof(g_game_hot_hle_t27_cold_leaves_table[0]));

const GameHotHleEntry *game_hot_hle_t27_cold_leaves_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = g_game_hot_hle_t27_cold_leaves_count;
    }
    return g_game_hot_hle_t27_cold_leaves_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t27_cold_leaves_register(void) {
#define T27_CACHE_VA(name) s_va_##name = (uint32_t)hle_register(#name, hle_##name);
    T27_NVN_PROCS(T27_CACHE_VA)
#undef T27_CACHE_VA

#define T27_CACHE_LOOKUP(name) do {                                   \
        HostFn _fn = nvn_lookup_proc(#name);                          \
        if (_fn) {                                                    \
            s_fn_##name = _fn;                                        \
            s_va_##name = (uint32_t)hle_register(#name, _fn);         \
        }                                                             \
    } while (0);
    T27_NVN_LOOKUP_PROCS(T27_CACHE_LOOKUP)
#undef T27_CACHE_LOOKUP

    for (uint32_t i = 0u; i < g_game_hot_hle_t27_cold_leaves_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t27_cold_leaves_table[i].guest_pc,
                     g_game_hot_hle_t27_cold_leaves_table[i].fn,
                     g_game_hot_hle_t27_cold_leaves_table[i].name);
    }
}
#endif
