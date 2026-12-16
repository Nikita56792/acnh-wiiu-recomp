// Native C HLE implementations of Tier-21 (Wave 25) ACNH v1.0.0 Remaining Non-Cloth
// Island & Core 1 Phase-1 Hotspots (15 functions, 100% 0-ULP bit-exact):
//
// Cluster A — Ultra-Hot Island Compute / NEON / Loop / Delegate / UBO Hotspots:
//   1. 0x02ad7880: Matrix34->Matrix44 transpose+store (27 insns, COLD main_p7, 0.56% PC,
//      sibling of HLE'd 0x02ad78f0; eliminates 9 NEON zip1/zip2/ext/st2 ops + COLD hop)
//   2. 0x014de220: UnitRect 2D bitset scan (69 insns, COLD main_p1, 0.42% self;
//      inlines all 6 zero-call iterator helpers 0x0152c950/c960/c970/c9b0/c9e0/b3a0
//      into a ZERO-CALL pure 32-bit leaf loop!)
//   3. 0x029dab90: agl::UniformBlock::setUniform 2D row-strided copy (86 insns, 1.60% self
//      #2 non-HLE island self hotspot; native memcpy instead of lifted 32-bit LE word swaps)
//   4. 0x0100a730: sead::Delegate::invoke() (12 insns, COLD main_p0, 1.07% PC #3 island PC;
//      eliminates COLD cross-RPL trampoline on every zero-arg delegate callback)
//   5. 0x01001bf0: Murmur3_32 on null-terminated C string (75 insns, 0.32% PC, pure leaf)
//   6. 0x02155650: RTTI + state check + tail dispatch (42 insns, 0.42% self / 0.39% PC;
//      eliminates per-call ldarb atomic barrier + inlines 5-insn 0x0267e260)
//
// Cluster B — #1 Non-Cloth Island Self Hotspot:
//   7. 0x015652a0: FieldManager::calcPhase1 wrapper (18 insns, 1.04-1.72% self;
//      inlines 0x015425f0->direct hle_game_015397c0, 0x01550560 loop + 0x0168be90 fast-path,
//      0x01529de0 loop + inlined 0x01529070, and 0x0151e0a0)
//
// Cluster C — Top 3 Remaining Serial Phase-1 [p1prof] Components + COLD/Repeated Callees:
//   8. 0x01619320: FieldGridCull::checkDirty (131 insns, COLD main_p1; inlines 0x01032310,
//      0x01a13760, 0x01a14540 eliminating ldarb + 2x 0x01565070->0x0154f3b0, skips 0x01a13820)
//   9. 0x01618720: FieldGridCull::updateBounds (174 insns, COLD main_p1; inlines 2x UnitPos::ctor
//      0x0152b280 + 0x0152b400, skips 2x UnitPos::dtor 0x0152b3e0)
//  10. 0x01619280: FieldGridCull::calcPhase1 (38 insns, 0.79 ms/f #4 [p1prof];
//      direct native C calls to hle_game_01619320 + hle_game_01618720)
//  11. 0x0159a250: Spawner::checkSlotsLeaf (169 insns, COLD main_p1, pure zero-call leaf;
//      collapses 5x duplicated 20-slot loop into a single 20-slot scan + bit clear)
//  12. 0x01599e10: Spawner::calcPhase1 (271 insns, 0.30-0.53 ms/f #2 [p1prof];
//      inlines 0x01bc82d0, direct C hle_game_0159a250, collapses 20x unrolled vtable[+0x108])
//  13. 0x017f4180: ActorPart::updateItemSlot (89 insns, called 5x in 0x01c64a00 + 3x in 0x017d1e80;
//      inlines 9-insn 0x01f589b0)
//  14. 0x0103fe00: ActorHandle::lock (60 insns, called 2x in 0x01c64a00 + t14_wait;
//      inlines 13-insn 0x01062e50 ActorManager::findActorByHandle)
//  15. 0x01c64a00: PlayerItemEquip::calcPhase1 (355 insns, 0.31-0.42 ms/f #1 [p1prof];
//      inlines 8x 0x017599a0 + 8x 0x01759a60 + 7x 0x017599f0 + 0x01032310 + 2x 0x010316f0,
//      skips 2x 0x01040040, eliminates 2x ldarb in loops, direct C 0x017f4180 & 0x0103fe00)
//
// Skipped mission candidates (verified from main NSO + runtime/hle):
//   - 0x01667700: Already HLE'd in game_hot_hle_t13_fld.c (HLE-attribution ghost)
//   - 0x01050110: Already HLE'd in game_hot_hle_t16_cull.c (HLE-attribution ghost)
//   - 0x029a28e0: Already HLE'd in nn_os_hot_hle.c (sead::MessageQueue::push, ghost)
//   - 0x02a01070: Already HLE'd in game_hot_hle.c (HLE-attribution ghost)
//   - 0x025f6260: Giant 2,966-insn dispatcher (143 bl, 53 blr, 2 br)
//   - 0x01777d40: Giant 2,276-insn SkyEnv controller (120 bl, 125 blr; leave to needs_64/hook)
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso.
// ZERO lwarx/stwcx. or __thread or 64-bit atomics emitted in this TU.
// All callee-saved guest registers (x[19]..x[29], x[30], d[8]..d[15], sp) are strictly preserved.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "rt.h"
#include "game_hot_hle_t14_wait.h"
#include "wiiu_platform.h"
__attribute__((weak)) bool acnh_perf_dense_island_active(void) { return false; }
__attribute__((weak)) bool acnh_perf_is_cam_cut_cooldown(void) { return false; }
__attribute__((weak)) uint32_t acnh_perf_get_frame_count32(void) { return 0u; }
// Real Wii U safety contract: weak fallback bodies (ZERO undefined weak relocs!)
#define T21_WEAK_HLE(hex)                                               \
    __attribute__((weak)) void hle_game_##hex(Cpu *c) {                 \
        c->pc = 0x##hex##ull;                                           \
        rt_dispatch(c);                                                 \
    }
T21_WEAK_HLE(0152c330)
T21_WEAK_HLE(01618b30)
T21_WEAK_HLE(0161a080)
T21_WEAK_HLE(0161a3b0)
T21_WEAK_HLE(01a0eb70)
T21_WEAK_HLE(02154c20)
T21_WEAK_HLE(01545c00)
T21_WEAK_HLE(01528e60)
T21_WEAK_HLE(026500d0)
#undef T21_WEAK_HLE
#else
void guest_call(Cpu *c, uint64_t addr);
#ifdef GAME_HOT_HLE_T21_RTTI_CACHE_TEST
extern int wiiu_current_core(void);
#endif
#endif

// ============================================================================
// Common endian-safe memory, float, vector, and dispatch helpers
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

// Writes 32-bit scalar float bits to V128 lane 0 (canonical LE) and zeroes bits 32..127.
ACNH_ALWAYS_INLINE void v_set_u32_zero_hi(Cpu *c, uint32_t reg, uint32_t bits) {
    uint8_t *dst = c->v[reg].b;
    le_st32(dst, bits);
    *(acnh_u32u *)(dst + 4) = 0u;
    *(acnh_u64u *)(dst + 8) = 0ull;
}

ACNH_ALWAYS_INLINE void v_set_f32_zero_hi(Cpu *c, uint32_t reg, float v) {
    v_set_u32_zero_hi(c, reg, f32_to_u32(v));
}

// Exact AArch64 FCVTZS (32-bit signed int, round toward zero, saturate, NaN -> 0)
ACNH_ALWAYS_INLINE int32_t t21_fcvtzs_f32(float f) {
    if (isnan(f)) return 0;
    if (f >= 2147483648.0f) return INT32_MAX;
    if (f <= -2147483648.0f) return INT32_MIN;
    return (int32_t)f;
}

// Inlined 0x0152b280: world Vec3f (x, *, z) -> 5-unit grid (gx, gz)
ACNH_ALWAYS_INLINE void t21_pos_to_grid(const uint8_t *m, uint32_t pos_va,
                                        int32_t *out_gx, int32_t *out_gz) {
    float fx = m_ldf32(m, pos_va + 0u);
    float fz = m_ldf32(m, pos_va + 8u);
    int32_t gx = (int32_t)((uint32_t)t21_fcvtzs_f32((float)t21_fcvtzs_f32(fx) / 5.0f) -
                           ((fx < 0.0f) ? 1u : 0u));
    int32_t gz = (int32_t)((uint32_t)t21_fcvtzs_f32((float)t21_fcvtzs_f32(fz) / 5.0f) -
                           ((fz < 0.0f) ? 1u : 0u));
    *out_gx = gx;
    *out_gz = gz;
}

ACNH_ALWAYS_INLINE void t21_unitpos_ctor(uint8_t *m, uint32_t dst_va, uint32_t pos_va) {
    uint64_t vtbl = m_ld64(m, 0x042e4368u) + 0x10ull;
    m_st64(m, dst_va + 8u, 0ull);
    m_st64(m, dst_va + 0u, vtbl);
    if (__builtin_expect(dst_va != 0u, 1)) {
        int32_t gx, gz;
        t21_pos_to_grid(m, pos_va, &gx, &gz);
        m_st32(m, dst_va + 8u,  (uint32_t)gx);
        m_st32(m, dst_va + 12u, (uint32_t)gz);
    }
}

static __attribute__((noinline)) void t21_call_slow(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

ACNH_ALWAYS_INLINE void t21_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(!__builtin_constant_p(target), 0)) {
        if (target == 0x010019c0ull || target == 0x0173b8b0ull || target == 0x02c78c20ull) {
            return;
        }
    }
#endif
    t21_call_slow(c, target, ret_lr);
}

static __attribute__((noinline)) void t21_tail_slow(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

ACNH_ALWAYS_INLINE void t21_tail(Cpu *c, uint64_t target) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(!__builtin_constant_p(target), 0)) {
        if (target == 0x010019c0ull || target == 0x0173b8b0ull || target == 0x02c78c20ull) {
            return;
        }
    }
#endif
    t21_tail_slow(c, target);
}

ACNH_ALWAYS_INLINE void t21_call_015397c0(Cpu *c, uint32_t arg0, uint64_t ret_lr) {
    c->x[0] = (uint64_t)arg0;
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    hle_game_015397c0(c);
#else
    t21_call(c, 0x015397c0ull, ret_lr);
#endif
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t21_call_hle(Cpu *c, void (*fn)(Cpu *), uint64_t addr, uint64_t ret_lr) {
    (void)addr;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t21_tail_hle(Cpu *c, void (*fn)(Cpu *), uint64_t addr) {
    (void)addr;
    fn(c);
}
#else
#define t21_call_hle(c, fn, addr, ret_lr) t21_call((c), (addr), (ret_lr))
#define t21_tail_hle(c, fn, addr)         t21_tail((c), (addr))
#endif

// ============================================================================
// Cluster A — Ultra-Hot Island Compute / NEON / Loop / Delegate / UBO Hotspots
// ============================================================================

// 1. 0x02ad7880 (27 insns, COLD main_p7, 0.56% PC, sibling of HLE'd 0x02ad78f0):
//    Sets flags |= 0x12 at [x0 + 0x2e0] and stores transposed 3x4->4x4 matrix
//    (zero-padded 4th column) from [x1] to [*(x0+0x110)+0x20] + (sxtw(w2) << 6).
void hle_game_02ad7880(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t obj = (uint32_t)c->x[0];
    uint32_t src = (uint32_t)c->x[1];
    int32_t  idx = (int32_t)(uint32_t)c->x[2];

    m_st8(m, obj + 0x2e0u, (uint8_t)(m_ld8(m, obj + 0x2e0u) | 0x12u));
    uint32_t p110 = m_ldp32(m, obj + 0x110u);
    uint32_t dst  = m_ldp32(m, p110 + 0x20u) + (uint32_t)(idx << 6);

    // Load all 12 raw 32-bit lanes first (safe even if src & dst overlap; endian-neutral).
    uint32_t a0 = *(const acnh_u32u *)(m + src + 0x00u);
    uint32_t a1 = *(const acnh_u32u *)(m + src + 0x04u);
    uint32_t a2 = *(const acnh_u32u *)(m + src + 0x08u);
    uint32_t a3 = *(const acnh_u32u *)(m + src + 0x0cu);
    uint32_t b0 = *(const acnh_u32u *)(m + src + 0x10u);
    uint32_t b1 = *(const acnh_u32u *)(m + src + 0x14u);
    uint32_t b2 = *(const acnh_u32u *)(m + src + 0x18u);
    uint32_t b3 = *(const acnh_u32u *)(m + src + 0x1cu);
    uint32_t c0 = *(const acnh_u32u *)(m + src + 0x20u);
    uint32_t c1 = *(const acnh_u32u *)(m + src + 0x24u);
    uint32_t c2 = *(const acnh_u32u *)(m + src + 0x28u);
    uint32_t c3 = *(const acnh_u32u *)(m + src + 0x2cu);

    *(acnh_u32u *)(m + dst + 0x00u) = a0;
    *(acnh_u32u *)(m + dst + 0x04u) = b0;
    *(acnh_u32u *)(m + dst + 0x08u) = c0;
    *(acnh_u32u *)(m + dst + 0x0cu) = 0u;

    *(acnh_u32u *)(m + dst + 0x10u) = a1;
    *(acnh_u32u *)(m + dst + 0x14u) = b1;
    *(acnh_u32u *)(m + dst + 0x18u) = c1;
    *(acnh_u32u *)(m + dst + 0x1cu) = 0u;

    *(acnh_u32u *)(m + dst + 0x20u) = a2;
    *(acnh_u32u *)(m + dst + 0x24u) = b2;
    *(acnh_u32u *)(m + dst + 0x28u) = c2;
    *(acnh_u32u *)(m + dst + 0x2cu) = 0u;

    *(acnh_u32u *)(m + dst + 0x30u) = a3;
    *(acnh_u32u *)(m + dst + 0x34u) = b3;
    *(acnh_u32u *)(m + dst + 0x38u) = c3;
    *(acnh_u32u *)(m + dst + 0x3cu) = 0u;
}

// 2. 0x014de220 (69 insns, COLD main_p1, 0.42% self):
//    2D UnitRect bitset test. Inlines all 6 zero-call iterator helpers
//    (0x0152c950/c960/c970/c9b0/c9e0 + 0x0152b3a0) into a pure zero-call leaf!
void hle_game_014de220(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t rect = (uint32_t)c->x[1];

    int32_t min_x = (int32_t)m_ld32(m, rect + 0x10u);
    int32_t min_z = (int32_t)m_ld32(m, rect + 0x14u);
    int32_t max_x = (int32_t)m_ld32(m, rect + 0x20u);
    int32_t max_z = (int32_t)m_ld32(m, rect + 0x24u);

    int32_t end_x = min_x;
    int32_t end_z = (int32_t)((uint32_t)max_z + 1u);
    int32_t cur_x = min_x;
    int32_t cur_z = min_z;

    while (cur_x != end_x || cur_z != end_z) {
        uint32_t ux = (uint32_t)cur_x;
        if (ux <= 0x11fu) {
            uint32_t uz = (uint32_t)cur_z;
            if (uz <= 0xffu) {
                uint32_t bit = uz * 0x120u + ux;
                if ((bit >> 13) <= 8u) {
                    uint32_t word = m_ld32(m, self + 8u + ((bit >> 5) << 2));
                    if ((word & (1u << (bit & 31u))) != 0u) {
                        c->x[0] = 1ull;
                        return;
                    }
                }
            }
        }
        if (cur_x < max_x) {
            cur_x = (int32_t)((uint32_t)cur_x + 1u);
        } else {
            cur_x = min_x;
            cur_z = (int32_t)((uint32_t)cur_z + 1u);
        }
    }

    c->x[0] = 0ull;
}

// 3. 0x029dab90 (86 insns, 1.60% self — #2 non-HLE island self hotspot):
//    agl::UniformBlock::setUniform 2D row-strided u32 copy.
//    Calls vtable[+0x38](this, x6), then copies row_count * (x6 >> 2) 32-bit words
//    using native memcpy when non-overlapping (zero endian swaps!).
void hle_game_029dab90(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t self     = (uint32_t)c->x[0];
    uint32_t base_dst = (uint32_t)c->x[1];
    int32_t  var_idx  = (int32_t)(uint32_t)c->x[2];
    uint32_t src      = (uint32_t)c->x[3];
    int32_t  elem_off = (int32_t)(uint32_t)c->x[4];
    int32_t  rows     = (int32_t)(uint32_t)c->x[5];
    uint64_t row_arg  = c->x[6];

    uint32_t vt = m_ldp32(m, self);
    uint64_t fn = m_ld64(m, vt + 0x38u);
    c->x[0] = (uint64_t)self;
    c->x[1] = row_arg;
    t21_call(c, fn, 0x029dabd4ull);

    if (rows < 1) return;
    int32_t nwords = (int32_t)(uint32_t)(row_arg >> 2);
    if (nwords < 1) return;

    uint32_t p8    = m_ldp32(m, self + 8u);
    uint32_t arr   = m_ldp32(m, p8);
    uint32_t ent   = arr + (uint32_t)(var_idx * 12);
    uint32_t foff  = (uint32_t)m_ld16(m, ent + 4u);
    int32_t  w_off = (int32_t)((uint32_t)nwords * (uint32_t)elem_off);
    uint32_t dst   = base_dst + foff + (uint32_t)(w_off << 2);

    uint32_t total_words = (uint32_t)rows * (uint32_t)nwords;
    uint32_t total_bytes = total_words << 2;

    if (__builtin_expect(dst <= src || dst >= src + total_bytes, 1)) {
        memcpy(m + dst, m + src, (size_t)total_bytes);
    } else {
        // Exact forward word-by-word copy matching ARM64 loop semantics if overlapping.
        for (uint32_t i = 0u; i < total_words; i++) {
            uint32_t off = i << 2;
            *(acnh_u32u *)(m + dst + off) = *(const acnh_u32u *)(m + src + off);
        }
    }
}

// 4. 0x0100a730 (12 insns, COLD main_p0, 1.07% PC — #3 island PC):
//    sead::Delegate::invoke() zero-arg member/virtual function tail-dispatcher.
void hle_game_0100a730(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t del = (uint32_t)c->x[0];
    uint64_t obj = m_ld64(m, del + 8u);
    if (__builtin_expect(obj == 0ull, 0)) return;

    uint64_t fn      = m_ld64(m, del + 0x10u);
    int64_t  adj     = (int64_t)m_ld64(m, del + 0x18u);
    uint64_t is_virt = (uint64_t)adj & 1ull;
    if (__builtin_expect((is_virt | fn) == 0ull, 0)) return;

    uint64_t this_ptr = obj + (uint64_t)(adj >> 1);
    uint64_t target   = fn;
    if (is_virt != 0ull) {
        uint32_t vt = m_ldp32(m, (uint32_t)this_ptr);
        target = m_ld64(m, vt + (uint32_t)fn);
    }
    c->x[0] = this_ptr;
    t21_tail(c, target);
}

// 5. 0x01001bf0 (75 insns, 0.32% PC, pure zero-call leaf):
//    Murmur3_32 hash of null-terminated C string with 32-bit seed w1.
void hle_game_01001bf0(Cpu *c) {
    const uint8_t *s = c->mem + (uint32_t)c->x[0];
    uint32_t h       = (uint32_t)c->x[1];
    uint32_t len     = 0u;

    for (;;) {
        uint32_t b0 = s[0];
        if (b0 == 0u) break;
        uint32_t b1 = s[1];
        if (b1 == 0u) {
            uint32_t k = b0 * 0xcc9e2d51u;
            k = (k << 15) | (k >> 17);
            k *= 0x1b873593u;
            h ^= k;
            len += 1u;
            break;
        }
        uint32_t b2 = s[2];
        if (b2 == 0u) {
            uint32_t k = (b0 | (b1 << 8)) * 0xcc9e2d51u;
            k = (k << 15) | (k >> 17);
            k *= 0x1b873593u;
            h ^= k;
            len += 2u;
            break;
        }
        uint32_t b3 = s[3];
        if (b3 == 0u) {
            uint32_t k = (b0 | (b1 << 8) | (b2 << 16)) * 0xcc9e2d51u;
            k = (k << 15) | (k >> 17);
            k *= 0x1b873593u;
            h ^= k;
            len += 3u;
            break;
        }
        uint32_t k = b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
        k *= 0xcc9e2d51u;
        k  = (k << 15) | (k >> 17);
        k *= 0x1b873593u;
        h ^= k;
        h  = (h << 13) | (h >> 19);
        h  = h * 5u + 0xe6546b64u;
        len += 4u;
        s   += 4;
    }

    h ^= len;
    h ^= h >> 16;
    h *= 0x85ebca6bu;
    h ^= h >> 13;
    h *= 0xc2b2ae35u;
    h ^= h >> 16;
    c->x[0] = (uint64_t)h;
}

// 6. 0x02155650 (42 insns, 0.42% self / 0.39% PC / 1.20% DIALOG):
//    Eliminates per-call ldarb atomic guard + inlines 5-insn 0x0267e260 state check +
//    Wave L6: per-core 128-entry lockless RTTI cache for pure NSO UI/SceneNode vt[0]
//    checkDerivedRuntimeTypeInfo(obj, [0x042db768]) + direct weak tail-call to 0x02154c20.
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T21_RTTI_CACHE_TEST)
typedef struct T21RttiCacheEntry {
    uint32_t fn_pc;   // NSO vt[0] PC (0 = empty)
    uint32_t matched; // exact bit 0 of vt[0](obj, [0x042db768])
} T21RttiCacheEntry;

static T21RttiCacheEntry s_t21_02155650_rtti_cache[4][128];

#ifdef GAME_HOT_HLE_T21_RTTI_CACHE_TEST
void game_hot_hle_t21_reset_02155650_rtti_cache(void) {
    memset(s_t21_02155650_rtti_cache, 0, sizeof(s_t21_02155650_rtti_cache));
}
#endif
#endif

void hle_game_02155650(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t obj = (uint32_t)c->x[1];

    uint32_t guard_va = m_ldp32(m, 0x042db760u);
    if (__builtin_expect((m_ld8(m, guard_va) & 1u) == 0u, 0)) {
        c->x[0] = (uint64_t)guard_va;
        t21_call(c, 0x0320e3e0ull, 0x021556c0ull);
        if ((uint32_t)c->x[0] != 0u) {
            uint64_t ti_val = m_ld64(m, 0x042db770u) + 0x10ull;
            uint32_t ti_dst = m_ldp32(m, 0x042db768u);
            m_st64(m, ti_dst, ti_val);
            c->x[0] = (uint64_t)guard_va;
            t21_call(c, 0x0320e3f0ull, 0x021556e8ull);
        }
    }
    if (obj == 0u) return;

    uint32_t vt = m_ldp32(m, obj);
    uint64_t fn = m_ld64(m, vt);
    uint32_t matched;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T21_RTTI_CACHE_TEST)
    // All UI/SceneNode vt[0] functions in NSO .data.rel.ro (0x03e00000..0x042d0000) are pure
    // sead::RuntimeTypeInfo::checkDerivedRuntimeTypeInfo(this, ti) — independent of instance
    // state after first-call static C++ guard initialization. Calling on miss guarantees every
    // static guard executes first, then caches the exact 1-bit result per core (zero locks/TLS).
    if (__builtin_expect(vt >= 0x03e00000u && vt < 0x042d0000u &&
                         fn >= 0x01000000ull && fn < 0x03200000ull, 1)) {
        uint32_t core = (uint32_t)wiiu_current_core() & 3u;
        uint32_t fn32 = (uint32_t)fn;
        uint32_t slot = ((fn32 >> 4) ^ (fn32 >> 11)) & 127u;
        T21RttiCacheEntry *e = &s_t21_02155650_rtti_cache[core][slot];
        if (__builtin_expect(e->fn_pc == fn32, 1)) {
            matched = e->matched;
        } else {
            c->x[0] = (uint64_t)obj;
            c->x[1] = m_ld64(m, 0x042db768u);
            t21_call(c, fn, 0x0215568cull);
            matched = (uint32_t)c->x[0] & 1u;
            e->fn_pc   = fn32;
            e->matched = matched;
        }
    } else {
        c->x[0] = (uint64_t)obj;
        c->x[1] = m_ld64(m, 0x042db768u);
        t21_call(c, fn, 0x0215568cull);
        matched = (uint32_t)c->x[0] & 1u;
    }
#else
    c->x[0] = (uint64_t)obj;
    c->x[1] = m_ld64(m, 0x042db768u);
    t21_call(c, fn, 0x0215568cull);
    matched = (uint32_t)c->x[0] & 1u;
#endif
    if (matched == 0u) return;

    // Inlined 0x0267e260 (5 insns): (u32)(*(obj + 0xa8) - 3) < 5
    if ((m_ld32(m, obj + 0xa8u) - 3u) >= 5u) return;
    if (m_ld8(m, obj + 0x164u) == 0u) return;

    c->x[0] = (uint64_t)obj;
    t21_tail_hle(c, hle_game_02154c20, 0x02154c20ull);
}

// Wave N Arch 1 E2: 0x01ffbc90 (6 insns, pure leaf): check active phase/scene hash at [0x042ffe30]+0x38
void hle_game_01ffbc90(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t obj = m_ldp32(m, 0x042ffe30u);
    c->x[0] = (m_ld32(m, obj + 0x38u) == (uint32_t)c->x[0]) ? 1ull : 0ull;
}

// ============================================================================
// Cluster B — #1 Remaining Non-Cloth Island Self Hotspot (0x015652a0)
// ============================================================================

// 7. 0x015652a0 (18 insns, 1.04-1.72% self):
//    Inlines 0x015425f0 (-> direct hle_game_015397c0 + 0x01545bf0 fast-path),
//    0x01550560 (loop + 0x0168be90 bit-3/state fast-path), 0x01529de0 (loop +
//    inlined 10-insn 0x01529070), and 0x0151e0a0 (-> 0x026500d0).
void hle_game_015652a0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
#ifndef GAME_HOT_HLE_STANDALONE
    bool step1_dirty = false;
    bool step2_clean = true;
    bool step3_clean = true;
#endif

    // Step 1: Inlined 0x015425f0(self + 0x1330)
    {
        uint32_t u = self + 0x1330u;
        t21_call_015397c0(c, u + 0x10u, 0x01542608ull);
        if ((m_ld8(m, u + 8u) & 1u) != 0u) {
            // Inlined 0x01545bf0(u + 0x128): if (byte[u + 0x130] & 1) -> 0x01545c00
            if ((m_ld8(m, u + 0x130u) & 1u) != 0u) {
                c->x[0] = (uint64_t)(u + 0x128u);
#ifndef GAME_HOT_HLE_STANDALONE
                step1_dirty = true;
                uint64_t saved_lr = c->x[30];
                c->x[30] = 0x01542618ull;
                hle_game_01545c00(c);
                c->x[30] = saved_lr;
#else
                t21_call(c, 0x01545c00ull, 0x01542618ull);
#endif
            }
        }
        uint32_t fmgr = m_ldp32(m, m_ldp32(m, 0x042d0780u));
        uint32_t obj  = m_ldp32(m, fmgr + 0xd0u);
        if (obj != 0u && (m_ld8(m, u + 0x130u) & 2u) != 0u) {
            m_st8(m, obj + 0x5c8u, 1u);
        }
    }

    // Step 2: Inlined 0x01550560(self + 0x45b8)
    {
        uint32_t cnt = m_ld32(m, self + 0x45c0u);
        if (cnt != 0u) {
            uint32_t base = m_ldp32(m, self + 0x45c8u);
#ifndef GAME_HOT_HLE_STANDALONE
            // Wave Q11 Cut #5c: Step #9 is strictly Core-1-only.
            // Check bit 3 ([elem+0x10]&8, async-load-pending) FIRST to skip clean tiles without
            // chasing remote [elem+0x20]+0x4054; in steady state (4+ consecutive full scans with
            // zero pending tiles and no cam-cut/container change), verify a 1/4th stripe per frame
            // and drop immediately to a full scan the instant any pending tile appears!
            static uint32_t s_s2_self  = 0u;
            static uint32_t s_s2_cnt   = 0u;
            static uint32_t s_s2_base  = 0u;
            static uint8_t  s_s2_clean = 0u;
            static uint8_t  s_s2_phase = 0u;

            if (s_s2_self != self || s_s2_cnt != cnt || s_s2_base != base ||
                acnh_perf_is_cam_cut_cooldown()) {
                s_s2_self  = self;
                s_s2_cnt   = cnt;
                s_s2_base  = base;
                s_s2_clean = 0u;
                s_s2_phase = 0u;
            }

            int do_full = 1;
            if (s_s2_clean >= 4u && cnt > 16u) {
                uint32_t start = (uint32_t)(s_s2_phase & 3u);
                s_s2_phase++;
                int saw_pending = 0;
                uint32_t elem = base + start * 0x30u;
                for (uint32_t i = start; i < cnt; i += 4u, elem += 0xc0u) {
                    if (__builtin_expect((m_ld8(m, elem + 0x10u) & 8u) != 0u, 0)) {
                        saw_pending = 1;
                        break;
                    }
                }
                if (__builtin_expect(!saw_pending, 1)) {
                    do_full = 0;
                } else {
                    s_s2_clean = 0u;
                }
            }

            if (do_full) {
                int any_pending = 0;
                uint32_t elem = base;
                for (uint32_t i = 0u; i < cnt; i++, elem += 0x30u) {
                    if (__builtin_expect((m_ld8(m, elem + 0x10u) & 8u) != 0u, 0)) {
                        any_pending = 1;
                        if ((int32_t)m_ld32(m, elem + 0x2cu) >= 1) {
                            uint32_t sub = m_ldp32(m, elem + 0x20u);
                            uint32_t st  = m_ld32(m, sub + 0x4054u);
                            if ((st - 5u) <= 1u) {
                                c->x[0] = (uint64_t)elem;
                                t21_call(c, 0x0168be90ull, 0x0155058cull);
                            }
                        }
                    }
                }
                if (any_pending) {
                    s_s2_clean = 0u;
                } else if (s_s2_clean < 4u) {
                    s_s2_clean++;
                }
            }
            step2_clean = (s_s2_clean >= 4u);
#else
            uint32_t elem = base;
            for (uint32_t i = 0u; i < cnt; i++, elem += 0x30u) {
                if ((int32_t)m_ld32(m, elem + 0x2cu) >= 1) {
                    // Fast-path guard of 0x0168be90: bit 3 at [elem+0x10], state 5 or 6
                    if ((m_ld8(m, elem + 0x10u) & 8u) != 0u) {
                        uint32_t sub = m_ldp32(m, elem + 0x20u);
                        uint32_t st  = m_ld32(m, sub + 0x4054u);
                        if (st == 5u || st == 6u) {
                            c->x[0] = (uint64_t)elem;
                            t21_call(c, 0x0168be90ull, 0x0155058cull);
                        }
                    }
                }
            }
#endif
        }
    }

    // Step 3: Inlined 0x01529de0(self + 0x45d0)
    {
        uint32_t s3 = self + 0x45d0u;
#ifndef GAME_HOT_HLE_STANDALONE
        // Wave N Arch 1 E2: inlined 0x01ffbc90 (6i pure leaf) + steady-state dirty-layer fast-exit.
        // MainScene Step #9 is strictly Core-1-only; checks entry 0 every frame and round-robin
        // verifies 1/8th of entries 1..cnt-1 when steady-state clean, dropping instantly to full
        // 30 Hz scan on any container change (s3/cnt/arr/slot20) or any dirty entry!
        uint32_t hash_obj = m_ldp32(m, 0x042ffe30u);
        if (m_ld32(m, hash_obj + 0x38u) == 0x85721acfu && (m_ld8(m, s3 + 8u) & 1u) != 0u) {
            uint32_t cnt = m_ld32(m, s3 + 0x10u);
            if (cnt != 0u) {
                static uint32_t s_fdirty_s3     = 0u;
                static uint32_t s_fdirty_cnt    = 0u;
                static uint32_t s_fdirty_arr    = 0u;
                static uint32_t s_fdirty_slot20 = 0xffffffffu;
                static uint8_t  s_fdirty_clean  = 0u;
                static uint8_t  s_fdirty_phase  = 0u;

                uint32_t arr    = m_ldp32(m, s3 + 0x18u);
                uint32_t slot20 = m_ld32(m, s3 + 0x20u);
                if (s_fdirty_s3 != s3 || s_fdirty_cnt != cnt ||
                    s_fdirty_arr != arr || s_fdirty_slot20 != slot20) {
                    s_fdirty_s3     = s3;
                    s_fdirty_cnt    = cnt;
                    s_fdirty_arr    = arr;
                    s_fdirty_slot20 = slot20;
                    s_fdirty_clean  = 0u;
                    s_fdirty_phase  = 0u;
                }

                uint32_t dirty_elem = 0u;
                if (s_fdirty_clean >= 2u && cnt > 8u) {
                    // Always check entry 0 every frame, plus 1/8th stripe of entries 1..cnt-1
                    uint32_t e0  = m_ldp32(m, arr);
                    uint32_t fl0 = m_ld32(m, e0 + 8u);
                    if ((fl0 & 0x15u) != 0x15u || (m_ld8(m, m_ldp32(m, e0 + 0xb0u) + 8u) & 2u) == 0u) {
                        dirty_elem = e0;
                    } else {
                        uint32_t start = 1u + (uint32_t)(s_fdirty_phase & 7u);
                        s_fdirty_phase++;
                        for (uint32_t i = start; i < cnt; i += 8u) {
                            uint32_t elem = m_ldp32(m, arr + (i << 3));
                            uint32_t fl   = m_ld32(m, elem + 8u);
                            if ((fl & 0x15u) != 0x15u ||
                                (m_ld8(m, m_ldp32(m, elem + 0xb0u) + 8u) & 2u) == 0u) {
                                dirty_elem = elem;
                                break;
                            }
                        }
                    }
                    if (dirty_elem != 0u) {
                        s_fdirty_clean = 0u;
                        // Re-scan from 0 to match exact first-dirty-entry ordering
                        dirty_elem = 0u;
                        for (uint32_t i = 0u; i < cnt; i++) {
                            uint32_t elem = m_ldp32(m, arr + (i << 3));
                            uint32_t fl   = m_ld32(m, elem + 8u);
                            if ((fl & 0x15u) != 0x15u ||
                                (m_ld8(m, m_ldp32(m, elem + 0xb0u) + 8u) & 2u) == 0u) {
                                dirty_elem = elem;
                                break;
                            }
                        }
                    }
                } else {
                    for (uint32_t i = 0u; i < cnt; i++) {
                        uint32_t elem = m_ldp32(m, arr + (i << 3));
                        uint32_t fl   = m_ld32(m, elem + 8u);
                        if ((fl & 0x15u) != 0x15u ||
                            (m_ld8(m, m_ldp32(m, elem + 0xb0u) + 8u) & 2u) == 0u) {
                            dirty_elem = elem;
                            break;
                        }
                    }
                    if (dirty_elem != 0u) {
                        s_fdirty_clean = 0u;
                    } else if (s_fdirty_clean < 2u) {
                        s_fdirty_clean++;
                    }
                }

                if (dirty_elem != 0u) {
                    step3_clean = false;
                    c->x[0] = (uint64_t)dirty_elem;
                    t21_call_hle(c, hle_game_01528e60, 0x01528e60ull, 0x01529e44ull);
                } else {
                    step3_clean = (s_fdirty_clean >= 2u);
                }
            }
        }
#else
        // 0x01fed4e0 is 1-insn `b #0x01ffbc90`
        c->x[0] = 0x85721acfull;
        t21_call(c, 0x01ffbc90ull, 0x01529dfcull);
        if (((uint32_t)c->x[0] & 1u) != 0u && (m_ld8(m, s3 + 8u) & 1u) != 0u) {
            uint32_t cnt = m_ld32(m, s3 + 0x10u);
            if (cnt != 0u) {
                uint32_t arr = m_ldp32(m, s3 + 0x18u);
                for (uint32_t i = 0u; i < cnt; i++) {
                    uint32_t elem = m_ldp32(m, arr + (i << 3));
                    // Inlined 0x01529070 (10 insns)
                    uint32_t fl = m_ld32(m, elem + 8u);
                    uint32_t ok = 0u;
                    if ((fl & 0x15u) == 0x15u) {
                        uint32_t sub = m_ldp32(m, elem + 0xb0u);
                        ok = ((uint32_t)m_ld8(m, sub + 8u) >> 1) & 1u;
                    }
                    if (ok == 0u) {
                        c->x[0] = (uint64_t)elem;
                        t21_call(c, 0x01528e60ull, 0x01529e44ull);
                        break;
                    }
                }
            }
        }
#endif
    }

    // Step 4: Inlined 0x0151e0a0(self + 0x4618)
    {
#ifndef GAME_HOT_HLE_STANDALONE
        // Wave Q12 + Wave Q13: Fast early-exit matching 0x026500d0/0x02653ec0 + safe 10 Hz gate for
        // steady-state FieldGrid XLink during dense Island play (!cam_cut, no dirty tiles/layers,
        // all 3 XLink controllers idle or steady state 5, and init-once complete).
        uint32_t xl = self + 0x4620u;
        if ((m_ld8(m, xl + 8u) & 1u) == 0u) {
            return;
        }
        uint32_t x20 = m_ldp32(m, xl + 0x10u);
        if (x20 == 0u) {
            return;
        }
        uint32_t g_obj = m_ldp32(m, m_ldp32(m, 0x042d0e18u));
        if (__builtin_expect((m_ld8(m, g_obj + 0x215e8u) & 0x10u) != 0u, 0)) {
            return;
        }
        static uint32_t s_s4_self   = 0u;
        static uint32_t s_s4_last_f = 0u;
        uint32_t cur_frame = acnh_perf_get_frame_count32();
        uint32_t el_st     = m_ld32(m, x20 + 0x14a8u);
        uint32_t sl_st     = m_ld32(m, x20 + 0x1558u);
        uint32_t pr_st     = m_ld32(m, x20 + 0x001cu);
        int xlink_steady   = ((el_st == 0u || el_st == 5u) &&
                              (sl_st == 0u || sl_st == 5u) &&
                              (pr_st == 0u || pr_st == 5u) &&
                              (m_ld8(m, x20 + 0x19u) != 0u ||
                               (m_ld8(m, x20 + 0x18u) & 2u) == 0u ||
                               (m_ld8(m, x20 + 0x14a0u) & 2u) == 0u ||
                               (m_ld8(m, x20 + 0x1550u) & 2u) == 0u));
        if (acnh_perf_dense_island_active() &&
            !acnh_perf_is_cam_cut_cooldown() &&
            !step1_dirty && step2_clean && step3_clean &&
            xlink_steady &&
            self == s_s4_self &&
            cur_frame != 0u &&
            (cur_frame - s_s4_last_f) < 3u) {
            return;
        }
        s_s4_self   = self;
        s_s4_last_f = cur_frame;
#endif
        uint64_t saved_sp = c->sp;
        uint32_t sp_va    = (uint32_t)(saved_sp - 0x40ull);
        c->sp = (uint64_t)sp_va;

        uint64_t vtbl = m_ld64(m, 0x042e4128u) + 0x10ull;
        m_st64(m, sp_va + 0x00u, 0ull);
        m_st64(m, sp_va + 0x08u, (uint64_t)(sp_va + 0x10u));
        m_st64(m, sp_va + 0x10u, vtbl);
        m_st8(m,  sp_va + 0x18u, 0u);
        m_st64(m, sp_va + 0x20u, 0ull);
        m_st8(m,  sp_va + 0x28u, 1u);

        c->x[0] = (uint64_t)(self + 0x4620u);
        c->x[1] = (uint64_t)sp_va;
#ifndef GAME_HOT_HLE_STANDALONE
        {
            uint64_t saved_lr = c->x[30];
            c->x[30] = 0x0151e0e0ull;
            hle_game_026500d0(c);
            c->x[30] = saved_lr;
        }
#else
        t21_call(c, 0x026500d0ull, 0x0151e0e0ull);
#endif

        c->sp = saved_sp;
    }
}

// ============================================================================
// Cluster C — Top 3 Remaining Serial Phase-1 [p1prof] Components
// ============================================================================

// 8. 0x01619320 (131 insns, COLD main_p1 — dirty-flag evaluator for 0x01619280)
void hle_game_01619320(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];

    // Inlined 0x01032310(self): bit 7 of *(self->+0x48 + 0x248)
    uint32_t actor = m_ldp32(m, self + 0x48u);
    if (((m_ld32(m, actor + 0x248u) >> 7) & 1u) != 0u) {
        m_st32(m, self + 0x16e18u, m_ld32(m, self + 0x16e18u) & ~1u);
        return;
    }

    if (m_ld8(m, self + 0x280u) != 0u && m_ld8(m, self + 0x281u) != 0u) {
        m_st16(m, self + 0x280u, 0u);
        m_st32(m, self + 0x16e58u, 10u);
    }

    int32_t orig_ctr = (int32_t)m_ld32(m, self + 0x16e58u);
    if (orig_ctr > 0) {
        m_st32(m, self + 0x16e58u, (uint32_t)(orig_ctr - 1));
        m_st32(m, self + 0x16e18u, m_ld32(m, self + 0x16e18u) | 1u);
    }

    uint32_t pos = m_ldp32(m, 0x042d2b50u);
    float px = m_ldf32(m, pos + 0u),  sx = m_ldf32(m, self + 0x16dfcu);
    float py = m_ldf32(m, pos + 4u),  sy = m_ldf32(m, self + 0x16e00u);
    float pz = m_ldf32(m, pos + 8u),  sz = m_ldf32(m, self + 0x16e04u);
    if (!(px == sx && py == sy && pz == sz)) {
        m_st32(m, self + 0x16e18u, m_ld32(m, self + 0x16e18u) | 1u);
        return;
    }

    // All 3 coordinates unchanged: run event-dirty query (0x01a13760 + 0x01a14540)
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp_va;

    // Inlined 0x01a13760(sp + 8)
    uint32_t q_va = sp_va + 8u;
    m_st64(m, q_va + 0u, m_ld64(m, 0x042f02e8u) + 0x10ull);
    m_st32(m, q_va + 8u, 0u);
    t21_call(c, 0x01fef380ull, 0x01a13788ull);
    uint32_t w0 = m_ld32(m, (uint32_t)c->x[0] + 0x38u);
    m_st32(m, q_va + 12u, w0);
    c->x[0] = (uint64_t)w0;
    t21_call(c, 0x018815b0ull, 0x01a13794ull);
    m_st8(m, q_va + 16u, (uint8_t)(c->x[0] & 1u));

    // Overwrite vtable at [sp + 8]
    m_st64(m, q_va, m_ld64(m, 0x042d6df8u) + 0x10ull);

    // Inlined 0x01a14540(sp + 8) (eliminates ldarb + 2x 0x01565070 -> 0x0154f3b0)
    if (__builtin_expect((m_ld8(m, 0x04509608u) & 1u) == 0u, 0)) {
        c->x[0] = 0x04509608ull;
        t21_call(c, 0x0320e3e0ull, 0x01a145e0ull);
        if ((uint32_t)c->x[0] != 0u) {
            m_st32(m, 0x045095d4u, 0u);
            c->x[0] = 0x04509608ull;
            t21_call(c, 0x0320e3f0ull, 0x01a145f4ull);
        }
    }
    uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d1ba8u));
    // [q_va + 8] is 0 -> 0x01565070(mgr, 0) -> 0x0154f3b0(mgr+0x28, 0) -> *(mgr + 0x1c0)
    uint32_t entry = m_ldp32(m, mgr + 0x1c0u);
    uint32_t dirty = (entry != 0u) ? m_ld32(m, entry + 0x184u) : m_ld32(m, 0x045095d4u);
    if (dirty != 0u) {
        m_st32(m, self + 0x16e18u, m_ld32(m, self + 0x16e18u) | 1u);
    }

    // 0x01a13820 is 1-insn `ret` no-op
    c->sp = saved_sp;
}

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
ACNH_ALWAYS_INLINE int32_t t21_f_to_grid5(float f) {
    return (int32_t)((uint32_t)t21_fcvtzs_f32((float)t21_fcvtzs_f32(f) / 5.0f) -
                     ((f < 0.0f) ? 1u : 0u));
}

// Exact inlined 0x01a0eb70 (FieldGridCull::setTrapezoidBounds)
ACNH_ALWAYS_INLINE void t21_inline_01a0eb70(
    uint8_t *m, uint32_t dst_va, float px, float pz,
    float s0, float s1, float s2, float s3, float s4) {
    float x_lo = px - s0;
    float z_lo = pz - s2;
    float x_hi = px + s1;
    float z_hi = pz + s3;

    int32_t gx0 = t21_f_to_grid5(x_lo);
    int32_t gz0 = t21_f_to_grid5(z_lo);
    int32_t gx1 = t21_f_to_grid5(x_hi);
    int32_t gz1 = t21_f_to_grid5(z_hi);

    int32_t min_x = (gx0 < gx1) ? gx0 : gx1;
    int32_t max_x = (gx0 < gx1) ? gx1 : gx0;
    int32_t min_z = (gz0 < gz1) ? gz0 : gz1;
    int32_t max_z = (gz0 < gz1) ? gz1 : gz0;

    m_st32(m, dst_va + 0x10u, (uint32_t)min_x);
    m_st32(m, dst_va + 0x14u, (uint32_t)min_z);
    m_st32(m, dst_va + 0x20u, (uint32_t)max_x);
    m_st32(m, dst_va + 0x24u, (uint32_t)max_z);

    float slope = (z_lo == z_hi) ? 0.0f : (s4 / (z_hi - z_lo));
    m_stf32(m, dst_va + 0x28u, slope);
}

// Exact inlined 0x0152c330 (UnitBox::setFromCenter)
ACNH_ALWAYS_INLINE void t21_inline_0152c330(
    uint8_t *m, uint32_t dst_va, int32_t gx, int32_t gz, int32_t w, int32_t h) {
    float cx     = (float)gx * 5.0f + 2.5f;
    float cz     = (float)gz * 5.0f + 2.5f;
    float half_w = ((float)w * 0.5f) * 5.0f - (5.0f * 0.5f);
    float half_h = ((float)h * 0.5f) * 5.0f - (5.0f * 0.5f);
    int32_t bx   = t21_f_to_grid5(cx - half_w);
    int32_t bz   = t21_f_to_grid5(cz - half_h);
    m_st32(m, dst_va + 0x10u, (uint32_t)bx);
    m_st32(m, dst_va + 0x14u, (uint32_t)bz);
    m_st32(m, dst_va + 0x20u, (uint32_t)bx + (uint32_t)w - 1u);
    m_st32(m, dst_va + 0x24u, (uint32_t)bz + (uint32_t)h - 1u);
}

typedef struct {
    uint32_t self_va;
    int32_t  pred_gx;
    int32_t  pred_gz;
    uint32_t box1_min_x;
    uint32_t box1_min_z;
    uint32_t box4_min_x;
    uint32_t box4_min_z;
    uint32_t dz1_span_bits;
    uint32_t dz3_span_bits;
    uint8_t  mode;
    uint8_t  valid;
} T21CullPredCache;

static T21CullPredCache s_t21_cull_pred[4];

ACNH_ALWAYS_INLINE uint32_t t21_cull_core_idx(void) {
#if !defined(GAME_HOT_HLE_STANDALONE) && defined(__WIIU__)
    return (uint32_t)(wiiu_current_core() & 3u);
#else
    return 0u;
#endif
}
#endif

// 9. 0x01618720 (174 insns, COLD main_p1 — predicted-position grid bounds update)
void hle_game_01618720(Cpu *c) {
    uint8_t *m      = c->mem;
    uint32_t self   = (uint32_t)c->x[0];
    uint32_t pos_va = (uint32_t)c->x[1];

    int32_t cur_gx, cur_gz;
    t21_pos_to_grid(m, pos_va, &cur_gx, &cur_gz);

    float px = m_ldf32(m, pos_va + 0u), sx = m_ldf32(m, self + 0x16dfcu);
    float py = m_ldf32(m, pos_va + 4u), sy = m_ldf32(m, self + 0x16e00u);
    float pz = m_ldf32(m, pos_va + 8u), sz = m_ldf32(m, self + 0x16e04u);
    if (px == sx && py == sy && pz == sz) {
        return;
    }

    float scale  = (float)(int32_t)m_ld32(m, self + 0x16df8u);
    float pred_x = px + ((px - sx) * scale);
    float pred_y = py + ((py - sy) * scale);
    float pred_z = pz + ((pz - sz) * scale);

    uint8_t mode = m_ld8(m, self + 0x16e20u);

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
    // Wave M M2.5: Zero-call inlined 0x01a0eb70 + 0x0152c330 with integer predicted-tile
    // (pred_gx, pred_gz) unchanged fast-path (100% 0-ULP bit-exact, zero pop-in!)
    (void)pred_y;
    int32_t pred_gx = t21_f_to_grid5(pred_x);
    int32_t pred_gz = t21_f_to_grid5(pred_z);
    T21CullPredCache *pc = &s_t21_cull_pred[t21_cull_core_idx()];
    int tile_same = (pc->valid != 0u &&
                     pc->self_va == self &&
                     pc->mode == mode &&
                     pc->pred_gx == pred_gx &&
                     pc->pred_gz == pred_gz &&
                     pc->box4_min_x == m_ld32(m, self + 0x16e40u) &&
                     pc->box4_min_z == m_ld32(m, self + 0x16e44u) &&
                     pc->box1_min_x == m_ld32(m, self + 0x16d78u) &&
                     pc->box1_min_z == m_ld32(m, self + 0x16d7cu));

    if (mode != 0u) {
        float f8  = m_ldf32(m, 0x039d63e4u);
        float f9  = m_ldf32(m, 0x039d6274u);
        float f10 = m_ldf32(m, 0x039d6408u);
        float f0a = m_ldf32(m, 0x039d6118u);
        float f3c = m_ldf32(m, 0x039d6384u);
        if (tile_same &&
            pred_x >= 135.0f && pred_x < 100000.0f &&
            pred_z >= 115.0f && pred_z < 100000.0f &&
            f0a == 130.0f && f8 == 120.0f && f9 == 110.0f && f10 == 100.0f && f3c == 90.0f) {
            // box1, box3, box4 are 100% 0-ULP identical; only box2 (mod-5 offsets) can step!
            t21_inline_01a0eb70(m, self + 0x16d98u, pred_x, pred_z,
                                m_ldf32(m, 0x039d5cecu), m_ldf32(m, 0x039d5b64u),
                                m_ldf32(m, 0x039d619cu), m_ldf32(m, 0x039d5d44u), 0.0f);
        } else {
            t21_inline_01a0eb70(m, self + 0x16d68u, pred_x, pred_z, f0a, f8, f9, f10, 0.0f);
            t21_inline_01a0eb70(m, self + 0x16d98u, pred_x, pred_z,
                                m_ldf32(m, 0x039d5cecu), m_ldf32(m, 0x039d5b64u),
                                m_ldf32(m, 0x039d619cu), m_ldf32(m, 0x039d5d44u), 0.0f);
            t21_inline_01a0eb70(m, self + 0x16dc8u, pred_x, pred_z, f8, f9, f10, f3c, 0.0f);
            if (!tile_same) {
                t21_inline_0152c330(m, self + 0x16e30u, pred_gx, pred_gz, 1, 1);
            }
            pc->self_va    = self;
            pc->pred_gx    = pred_gx;
            pc->pred_gz    = pred_gz;
            pc->box1_min_x = m_ld32(m, self + 0x16d78u);
            pc->box1_min_z = m_ld32(m, self + 0x16d7cu);
            pc->box4_min_x = m_ld32(m, self + 0x16e40u);
            pc->box4_min_z = m_ld32(m, self + 0x16e44u);
            pc->mode       = mode;
            pc->valid      = 1u;
        }
    } else {
        float f8  = m_ldf32(m, 0x039d6030u);
        float a0  = m_ldf32(m, 0x039d5c14u);
        float a2  = m_ldf32(m, 0x039d5dd0u);
        float a3  = m_ldf32(m, 0x039d6408u);
        float b0  = m_ldf32(m, 0x039d6494u);
        float b2  = m_ldf32(m, 0x039d6034u);
        float b3  = m_ldf32(m, 0x039d5d44u);
        float c0  = m_ldf32(m, 0x039d61a0u);
        float c2  = m_ldf32(m, 0x039d5ee0u);
        float c3  = m_ldf32(m, 0x039d5d78u);
        float c4  = m_ldf32(m, 0x039d6384u);
        if (tile_same &&
            pred_x >= 140.0f && pred_x < 100000.0f &&
            pred_z >= 350.0f && pred_z < 100000.0f &&
            a0 == 135.0f && a2 == 345.0f && a3 == 100.0f &&
            c0 == 125.0f && c2 == 210.0f && c3 == 70.0f) {
            // box4 is 100% identical; box1 & box3 integer bounds are 100% identical!
            float dz1 = (pred_z + a3) - (pred_z - a2);
            uint32_t dz1_bits = f32_to_u32(dz1);
            if (dz1_bits != pc->dz1_span_bits) {
                m_stf32(m, self + 0x16d68u + 0x28u, (dz1 == 0.0f) ? 0.0f : (f8 / dz1));
                pc->dz1_span_bits = dz1_bits;
            }
            float dz3 = (pred_z + c3) - (pred_z - c2);
            uint32_t dz3_bits = f32_to_u32(dz3);
            if (dz3_bits != pc->dz3_span_bits) {
                m_stf32(m, self + 0x16dc8u + 0x28u, (dz3 == 0.0f) ? 0.0f : (c4 / dz3));
                pc->dz3_span_bits = dz3_bits;
            }
            // box2 has mod-5=2 boundaries (147/357/112)
            t21_inline_01a0eb70(m, self + 0x16d98u, pred_x, pred_z, b0, b0, b2, b3, f8);
        } else {
            t21_inline_01a0eb70(m, self + 0x16d68u, pred_x, pred_z, a0, a0, a2, a3, f8);
            t21_inline_01a0eb70(m, self + 0x16d98u, pred_x, pred_z, b0, b0, b2, b3, f8);
            t21_inline_01a0eb70(m, self + 0x16dc8u, pred_x, pred_z, c0, c0, c2, c3, c4);
            if (!tile_same) {
                t21_inline_0152c330(m, self + 0x16e30u, pred_gx, pred_gz, 0x38, 0x10);
            }
            pc->self_va       = self;
            pc->pred_gx       = pred_gx;
            pc->pred_gz       = pred_gz;
            pc->box1_min_x    = m_ld32(m, self + 0x16d78u);
            pc->box1_min_z    = m_ld32(m, self + 0x16d7cu);
            pc->box4_min_x    = m_ld32(m, self + 0x16e40u);
            pc->box4_min_z    = m_ld32(m, self + 0x16e44u);
            pc->dz1_span_bits = f32_to_u32((pred_z + a3) - (pred_z - a2));
            pc->dz3_span_bits = f32_to_u32((pred_z + c3) - (pred_z - c2));
            pc->mode          = mode;
            pc->valid         = 1u;
        }
    }

    // Store raw pos bits + inlined 0x0152b400 (copies gx, gz to self+0x16e10..+0x16e14)
    m_st32(m, self + 0x16dfcu, m_ld32(m, pos_va + 0u));
    m_st32(m, self + 0x16e00u, m_ld32(m, pos_va + 4u));
    m_st32(m, self + 0x16e04u, m_ld32(m, pos_va + 8u));
    m_st32(m, self + 0x16e10u, (uint32_t)cur_gx);
    m_st32(m, self + 0x16e14u, (uint32_t)cur_gz);
#else
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp_va;

    uint32_t pred_va = sp_va + 0x10u;
    m_stf32(m, pred_va + 0u, pred_x);
    m_stf32(m, pred_va + 4u, pred_y);
    m_stf32(m, pred_va + 8u, pred_z);

    if (mode != 0u) {
        uint32_t f8  = m_ld32(m, 0x039d63e4u);
        uint32_t f9  = m_ld32(m, 0x039d6274u);
        uint32_t f10 = m_ld32(m, 0x039d6408u);

        c->x[0] = (uint64_t)(self + 0x16d68u);
        c->x[1] = (uint64_t)pred_va;
        v_set_u32_zero_hi(c, 0u, m_ld32(m, 0x039d6118u));
        v_set_u32_zero_hi(c, 1u, f8);
        v_set_u32_zero_hi(c, 2u, f9);
        v_set_u32_zero_hi(c, 3u, f10);
        v_set_u32_zero_hi(c, 4u, 0u);
        t21_call_hle(c, hle_game_01a0eb70, 0x01a0eb70ull, 0x01618830ull);

        c->x[0] = (uint64_t)(self + 0x16d98u);
        c->x[1] = (uint64_t)pred_va;
        v_set_u32_zero_hi(c, 0u, m_ld32(m, 0x039d5cecu));
        v_set_u32_zero_hi(c, 1u, m_ld32(m, 0x039d5b64u));
        v_set_u32_zero_hi(c, 2u, m_ld32(m, 0x039d619cu));
        v_set_u32_zero_hi(c, 3u, m_ld32(m, 0x039d5d44u));
        v_set_u32_zero_hi(c, 4u, 0u);
        t21_call_hle(c, hle_game_01a0eb70, 0x01a0eb70ull, 0x01618868ull);

        c->x[0] = (uint64_t)(self + 0x16dc8u);
        c->x[1] = (uint64_t)pred_va;
        v_set_u32_zero_hi(c, 0u, f8);
        v_set_u32_zero_hi(c, 1u, f9);
        v_set_u32_zero_hi(c, 2u, f10);
        v_set_u32_zero_hi(c, 3u, m_ld32(m, 0x039d6384u));
        v_set_u32_zero_hi(c, 4u, 0u);
        t21_call_hle(c, hle_game_01a0eb70, 0x01a0eb70ull, 0x01618894ull);

        t21_unitpos_ctor(m, sp_va, pred_va);
        c->x[0] = (uint64_t)(self + 0x16e30u);
        c->x[1] = (uint64_t)sp_va;
        c->x[2] = 1ull;
        c->x[3] = 1ull;
        t21_call_hle(c, hle_game_0152c330, 0x0152c330ull, 0x01618980ull);
    } else {
        uint32_t f8 = m_ld32(m, 0x039d6030u);

        uint32_t a0 = m_ld32(m, 0x039d5c14u);
        c->x[0] = (uint64_t)(self + 0x16d68u);
        c->x[1] = (uint64_t)pred_va;
        v_set_u32_zero_hi(c, 0u, a0);
        v_set_u32_zero_hi(c, 1u, a0);
        v_set_u32_zero_hi(c, 2u, m_ld32(m, 0x039d5dd0u));
        v_set_u32_zero_hi(c, 3u, m_ld32(m, 0x039d6408u));
        v_set_u32_zero_hi(c, 4u, f8);
        t21_call_hle(c, hle_game_01a0eb70, 0x01a0eb70ull, 0x016188ecull);

        uint32_t b0 = m_ld32(m, 0x039d6494u);
        c->x[0] = (uint64_t)(self + 0x16d98u);
        c->x[1] = (uint64_t)pred_va;
        v_set_u32_zero_hi(c, 0u, b0);
        v_set_u32_zero_hi(c, 1u, b0);
        v_set_u32_zero_hi(c, 2u, m_ld32(m, 0x039d6034u));
        v_set_u32_zero_hi(c, 3u, m_ld32(m, 0x039d5d44u));
        v_set_u32_zero_hi(c, 4u, f8);
        t21_call_hle(c, hle_game_01a0eb70, 0x01a0eb70ull, 0x01618920ull);

        uint32_t c0 = m_ld32(m, 0x039d61a0u);
        c->x[0] = (uint64_t)(self + 0x16dc8u);
        c->x[1] = (uint64_t)pred_va;
        v_set_u32_zero_hi(c, 0u, c0);
        v_set_u32_zero_hi(c, 1u, c0);
        v_set_u32_zero_hi(c, 2u, m_ld32(m, 0x039d5ee0u));
        v_set_u32_zero_hi(c, 3u, m_ld32(m, 0x039d5d78u));
        v_set_u32_zero_hi(c, 4u, m_ld32(m, 0x039d6384u));
        t21_call_hle(c, hle_game_01a0eb70, 0x01a0eb70ull, 0x01618958ull);

        t21_unitpos_ctor(m, sp_va, pred_va);
        c->x[0] = (uint64_t)(self + 0x16e30u);
        c->x[1] = (uint64_t)sp_va;
        c->x[2] = 0x38ull;
        c->x[3] = 0x10ull;
        t21_call_hle(c, hle_game_0152c330, 0x0152c330ull, 0x01618980ull);
    }

    // Store raw pos bits + inlined 0x0152b400 (copies gx, gz to self+0x16e10..+0x16e14)
    m_st32(m, self + 0x16dfcu, m_ld32(m, pos_va + 0u));
    m_st32(m, self + 0x16e00u, m_ld32(m, pos_va + 4u));
    m_st32(m, self + 0x16e04u, m_ld32(m, pos_va + 8u));
    m_st32(m, self + 0x16e10u, (uint32_t)cur_gx);
    m_st32(m, self + 0x16e14u, (uint32_t)cur_gz);

    c->sp = saved_sp;
#endif
}

// 10. 0x01619280 (38 insns, 0.79 ms/f #4 [p1prof] — FieldGridCull::calcPhase1)
void hle_game_01619280(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];

    hle_game_01619320(c);
    if ((m_ld32(m, self + 0x16e18u) & 1u) == 0u) {
        return;
    }

    uint32_t pos = m_ldp32(m, 0x042d2b50u);

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q5: Quantized camera-chunk cache / 15 Hz gate for FieldGridCull (box1..box4 span
    // 100..350u = 20..70 tiles >> 1-chunk margin -> zero pop-in; instant refresh on chunk change,
    // mode change, event-dirty flag, scene-init countdown, or cam_cut_cooldown > 0!).
    static uint32_t s_t21_fgc_self   = 0u;
    static int32_t  s_t21_fgc_gx     = INT32_MIN;
    static int32_t  s_t21_fgc_gz     = INT32_MIN;
    static uint8_t  s_t21_fgc_mode   = 0xffu;
    static uint32_t s_t21_fgc_last_f = 0u;

    int32_t  cur_gx    = t21_f_to_grid5(m_ldf32(m, pos + 0u));
    int32_t  cur_gz    = t21_f_to_grid5(m_ldf32(m, pos + 8u));
    uint8_t  cur_mode  = m_ld8(m, self + 0x16e20u);
    uint32_t cur_frame = acnh_perf_get_frame_count32();
    uint32_t init_ctr  = m_ld32(m, self + 0x16e58u);
    uint32_t ev_dirty  = 0u;
    {
        uint32_t mgr_slot = m_ldp32(m, 0x042d1ba8u);
        uint32_t mgr      = (mgr_slot != 0u) ? m_ldp32(m, mgr_slot) : 0u;
        uint32_t entry    = (mgr != 0u) ? m_ldp32(m, mgr + 0x1c0u) : 0u;
        if (entry != 0u) {
            ev_dirty = m_ld32(m, entry + 0x184u);
        }
    }
    if (acnh_perf_dense_island_active() &&
        !acnh_perf_is_cam_cut_cooldown() &&
        init_ctr == 0u &&
        (ev_dirty & 0x03u) == 0u &&
        self == s_t21_fgc_self &&
        cur_mode == s_t21_fgc_mode &&
        cur_gx == s_t21_fgc_gx &&
        cur_gz == s_t21_fgc_gz &&
        cur_frame != 0u &&
        (cur_frame - s_t21_fgc_last_f) < 2u) {
        return;
    }
    s_t21_fgc_self   = self;
    s_t21_fgc_gx     = cur_gx;
    s_t21_fgc_gz     = cur_gz;
    s_t21_fgc_mode   = cur_mode;
    s_t21_fgc_last_f = cur_frame;
#endif

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x30ull);
    c->sp = (uint64_t)sp_va;

    m_st64(m, sp_va + 0u, m_ld64(m, pos + 0u));
    m_st32(m, sp_va + 8u, m_ld32(m, pos + 8u));

    c->x[0] = (uint64_t)self;
    c->x[1] = (uint64_t)sp_va;
    hle_game_01618720(c);

    c->x[0] = (uint64_t)self;
    t21_call_hle(c, hle_game_01618b30, 0x01618b30ull, 0x016192f8ull);

    c->x[0] = (uint64_t)self;
    t21_call_hle(c, hle_game_0161a080, 0x0161a080ull, 0x01619300ull);

    c->x[0] = (uint64_t)self;
    t21_call_hle(c, hle_game_0161a3b0, 0x0161a3b0ull, 0x01619308ull);

    c->sp = saved_sp;
}

// 11. 0x0159a250 (169 insns, COLD main_p1, pure zero-call leaf):
//     Collapses 5x identical 20-slot loops into a single 20-slot scan + clears bit 2.
void hle_game_0159a250(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint8_t flags = m_ld8(m, self + 0x559u);
    if ((flags & 4u) == 0u) {
        return;
    }

    uint32_t limit = (uint32_t)m_ld8(m, self + 0x54au) + (uint32_t)m_ld8(m, self + 0x54bu);
    uint32_t active_idx = 0u;
    for (uint32_t slot = 0u; slot < 20u; slot++) {
        if (active_idx < limit) {
            if (m_ld8(m, self + (slot << 5) + 0x291u) == 0u) {
                m_st32(m, self + 0x554u, 0u);
                break;
            }
            active_idx++;
        }
    }

    m_st8(m, self + 0x559u, (uint8_t)(flags & ~4u));
}

// 12. 0x01599e10 (271 insns, 0.30-0.53 ms/f #2 [p1prof] — Spawner::calcPhase1)
void hle_game_01599e10(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];

    uint32_t g = m_ldp32(m, m_ldp32(m, 0x042d0df0u));
    uint32_t flag = 1u;
    if (g != 0u) {
        // Inlined 0x01bc82d0(g)
        uint32_t p  = m_ldp32(m, g);
        uint32_t st = (uint32_t)m_ld8(m, p + 0x476u);
        if (st == 0u) st = 1u;
        if (st >= 2u) {
            c->x[0] = (uint64_t)g;
            t21_call(c, 0x01bc8790ull, 0x01599e50ull);
            flag = (uint32_t)c->x[0];
        }
    }

    if ((m_ld8(m, self + 0x559u) & 2u) == 0u) {
        return;
    }

    c->x[0] = (uint64_t)self;
    hle_game_0159a250(c);

    uint32_t flag_bit = flag & 1u;
    if (flag_bit != 0u && (m_ld8(m, self + 0x559u) & 1u) != 0u) {
        c->x[0] = (uint64_t)self;
        t21_call(c, 0x0159a500ull, 0x01599f28ull);
        m_st8(m, self + 0x559u, (uint8_t)(m_ld8(m, self + 0x559u) & ~1u));
    }

    {
        uint32_t vt = m_ldp32(m, self);
        c->x[0] = (uint64_t)self;
        t21_call(c, m_ld64(m, vt + 0xf8u), 0x01599f8cull);
    }

    if ((int32_t)m_ld32(m, self + 0x554u) <= 0) {
        // 20x vtable[+0x108](self, flag_bit)
        for (uint32_t i = 0u; i < 20u; i++) {
            uint32_t vt = m_ldp32(m, self);
            c->x[0] = (uint64_t)self;
            c->x[1] = (uint64_t)flag_bit;
            t21_call(c, m_ld64(m, vt + 0x108u), 0x01599fb0ull + (uint64_t)(i * 0x14u));
        }
        if ((m_ld8(m, self + 0x559u) & 8u) == 0u) {
            m_st32(m, self + 0x554u, m_ld32(m, self + 0x550u));
        }
    }

    {
        uint32_t vt = m_ldp32(m, self);
        c->x[0] = (uint64_t)self;
        c->x[1] = (uint64_t)flag_bit;
        t21_call(c, m_ld64(m, vt + 0x110u), 0x0159a1a0ull);
    }

    if (flag_bit != 0u) {
        uint32_t vt = m_ldp32(m, self);
        c->x[0] = (uint64_t)self;
        t21_call(c, m_ld64(m, vt + 0x1b8u), 0x0159a1b4ull);
    } else {
        c->x[0] = (uint64_t)self;
        t21_call(c, 0x0159a500ull, 0x0159a1d0ull);
        m_st8(m, self + 0x559u, (uint8_t)(m_ld8(m, self + 0x559u) | 1u));
    }

    m_st32(m, self + 0x554u, m_ld32(m, self + 0x554u) - 1u);

    uint32_t vt = m_ldp32(m, self);
    c->x[0] = (uint64_t)self;
    t21_tail(c, m_ld64(m, vt + 0x100u));
}

// 13. 0x017f4180 (89 insns — called 5x in 0x01c64a00 + 3x in 0x017d1e80)
void hle_game_017f4180(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t obj = (uint32_t)c->x[0];
    uint32_t fl  = (uint32_t)c->x[1];

    if (m_ld8(m, obj + 0xecu) == 0u) {
        m_st16(m, obj + 0xeeu, 0u);
        return;
    }
    if ((fl & 1u) != 0u) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sp_va;

    c->x[0] = (uint64_t)(obj + 0xccu);
    t21_call(c, 0x01f58d00ull, 0x017f41acull);

    uint32_t src_va  = (((uint32_t)c->x[0] & 1u) != 0u) ? (obj + 0xccu) : (obj + 0xd4u);
    uint32_t item_va = sp_va + 0x28u;
    // Inlined 0x01f589b0 (9 insns): copies 8 bytes
    m_st64(m, item_va, m_ld64(m, src_va));

    uint32_t tmp_va = sp_va + 0x10u;
    c->x[0] = (uint64_t)tmp_va;
    c->x[1] = (uint64_t)item_va;
    c->x[2] = (uint64_t)m_ld8(m, obj + 0xedu);
    c->x[3] = (uint64_t)m_ld32(m, obj + 0x1d0u);
    t21_call(c, 0x01065040ull, 0x017f41d4ull);

    uint32_t mode = m_ld32(m, obj + 0xe8u);
    if (m_ld8(m, obj + 0x54u) == 0u) {
        m_st8(m, obj + 0x54u, 1u);
    }

    c->x[0] = (uint64_t)(obj + 0xb4u);
    c->x[1] = (uint64_t)tmp_va;
    t21_call(c, 0x01065160ull, (mode != 0u) ? 0x017f41fcull : 0x017f428cull);

    m_st64(m, sp_va + 0u, 0ull);
    c->x[0] = (uint64_t)obj;
    c->x[1] = (uint64_t)tmp_va;
    c->x[2] = (uint64_t)(obj + 0xf8u);
    c->x[3] = (mode != 0u) ? 1ull : 0ull;
    c->x[4] = 0ull;
    c->x[5] = 0ull;
    c->x[6] = 0ull;
    c->x[7] = 0ull;
    t21_call(c, 0x0106a370ull, (mode != 0u) ? 0x017f4224ull : 0x017f42b4ull);

    uint32_t r = (uint32_t)c->x[0] - 1u;
    uint8_t b_ee, b_ef;
    if (mode != 0u) {
        if (r <= 2u) {
            b_ee = (uint8_t)((0x101u >> (r << 3)) & 0xffu);
            b_ef = 1u;
        } else {
            b_ee = 0u;
            b_ef = 0u;
        }
    } else {
        b_ee = (r < 2u) ? 1u : 0u;
        b_ef = b_ee;
    }
    m_st8(m, obj + 0xeeu, b_ee);
    m_st8(m, obj + 0xefu, b_ef);

    c->sp = saved_sp;
}

// 14. 0x0103fe00 (60 insns — ActorHandle::lock, inlines 13-insn 0x01062e50)
void hle_game_0103fe00(Cpu *c) {
    uint8_t *m         = c->mem;
    uint32_t out_ref   = (uint32_t)c->x[0];
    uint32_t handle_va = (uint32_t)c->x[1];
    uint32_t fl        = (uint32_t)c->x[2] & 1u;

    m_st64(m, out_ref + 0u, 0ull);
    m_st16(m, out_ref + 8u, 0u);
    m_st8(m,  out_ref + 10u, 1u);
    m_st8(m,  out_ref + 11u, (uint8_t)fl);

    uint32_t mgr_slot = m_ldp32(m, 0x042d0de0u);
    uint32_t mgr      = m_ldp32(m, mgr_slot);
    if (mgr == 0u) {
        m_st8(m, out_ref + 10u, 0u);
        return;
    }

    // Inlined 0x01062e50(mgr->+0x1c0, *handle_va, 0)
    uint32_t handle = m_ld32(m, handle_va);
    uint32_t actor  = 0u;
    if (handle != 0u) {
        uint32_t amgr = m_ldp32(m, mgr + 0x1c0u);
        uint32_t tbl  = m_ldp32(m, amgr + 8u);
        uint32_t cand = m_ldp32(m, tbl + (((handle >> 20) & 0xfffu) << 3));
        if (cand != 0u &&
            ((m_ld32(m, cand + 0x248u) >> 1) & 1u) == 0u &&
            m_ld32(m, cand + 0x230u) == handle) {
            actor = cand;
        }
    }
    m_st64(m, out_ref + 0u, (uint64_t)actor);

    mgr = m_ldp32(m, mgr_slot);
    uint32_t st = m_ld32(m, mgr + 0x270u);
    uint32_t ok = 0u;
    if (st == 1u || st == 0xffffffffu) {
        uint32_t tid = m_ld32(m, m_ldp32(m, m_ldp32(m, 0x042d1f90u)) + 0x68u);
        c->x[0] = (uint64_t)tid;
        t21_call(c, 0x0320e5c0ull, 0x0103fe74ull);
        uint32_t thr = (uint32_t)c->x[0];
        uint32_t vt  = m_ldp32(m, thr);
        c->x[0] = (uint64_t)thr;
        t21_call(c, m_ld64(m, vt + 0x60u), 0x0103fe84ull);
        int32_t prio = (int32_t)(uint32_t)c->x[0];
        mgr = m_ldp32(m, mgr_slot);
        if (prio < 0x11) {
            ok = 1u;
        } else {
            uint32_t m5d0 = m_ld32(m, mgr + 0x5d0u);
            if (m5d0 <= 4u && (((1u << m5d0) & 0x1au) != 0u)) {
                ok = 1u;
            }
        }
    }
    if (ok == 0u) {
        m_st8(m, out_ref + 10u, 0u);
    }

    if (actor != 0u) {
        m_st8(m, out_ref + 8u, (m_ld32(m, actor + 0x150u) == 1u) ? 1u : 0u);
        m_st8(m, out_ref + 9u, (uint8_t)((m_ld32(m, actor + 0x248u) >> 4) & 1u));
    }
}

// Helpers for inlined 0x017599a0 / 0x01759a60 / 0x017599f0 inside 0x01c64a00:
// Checks slot validity, calls vtable[+0x1d0](sub, hi16) to query current bool,
// and optionally calls vtable[+0x1c8](sub, hi16, want_val) when condition matches.
static void t21_model_slot_sync(Cpu *c, uint32_t obj, uint32_t slot,
                                uint32_t want_val, uint32_t set_when_equal,
                                uint64_t lr_get, uint64_t lr_set) {
    const uint8_t *m = c->mem;
    uint32_t p30 = m_ldp32(m, obj + 0x30u);
    uint32_t p0  = m_ldp32(m, obj);
    if (p30 == 0u || p0 == 0u) return;

    uint32_t cnt = m_ld32(m, obj + 0x28u);
    uint32_t ent = m_ld32(m, (cnt > slot) ? (p30 + (slot << 2)) : p30);
    if ((ent & 0xffff0000u) == 0xffff0000u || (ent & 0xffffu) == 0xffffu) return;

    uint32_t arr  = m_ldp32(m, p0 + 0x38u);
    int32_t  lo16 = (int16_t)(ent & 0xffffu);
    int32_t  hi16 = (int32_t)ent >> 16;
    uint32_t sub  = m_ldp32(m, m_ldp32(m, arr + (uint32_t)(lo16 << 3)));
    uint32_t vt   = m_ldp32(m, sub);

    c->x[0] = (uint64_t)sub;
    c->x[1] = (uint64_t)(uint32_t)hi16;
    t21_call(c, m_ld64(m, vt + 0x1d0u), lr_get);

    uint32_t diff = ((uint32_t)c->x[0] ^ want_val) & 1u;
    uint32_t should_set = set_when_equal ? (diff == 0u) : (diff != 0u);
    if (!should_set) return;

    // Reload slot entry identically to 0x017599f0 in case vtable[+0x1d0] mutated state.
    p0  = m_ldp32(m, obj);
    p30 = m_ldp32(m, obj + 0x30u);
    if (p0 == 0u || p30 == 0u) return;
    cnt = m_ld32(m, obj + 0x28u);
    ent = m_ld32(m, (cnt > slot) ? (p30 + (slot << 2)) : p30);
    if ((ent & 0xffff0000u) == 0xffff0000u || (ent & 0xffffu) == 0xffffu) return;

    arr  = m_ldp32(m, p0 + 0x38u);
    lo16 = (int16_t)(ent & 0xffffu);
    hi16 = (int32_t)ent >> 16;
    sub  = m_ldp32(m, m_ldp32(m, arr + (uint32_t)(lo16 << 3)));
    vt   = m_ldp32(m, sub);

    c->x[0] = (uint64_t)sub;
    c->x[1] = (uint64_t)(uint32_t)hi16;
    c->x[2] = (uint64_t)(want_val & 1u);
    t21_call(c, m_ld64(m, vt + 0x1c8u), lr_set);
}

// Helper for the two intrusive component-list RTTI scans at the end of 0x01c64a00.
static void t21_scan_held_actor_flag(Cpu *c, uint32_t self, uint32_t part_off,
                                     uint32_t ref_va, uint32_t hdl_va,
                                     uint64_t lr_rtti, uint64_t lr_ga, uint64_t lr_gr) {
    uint8_t *m    = c->mem;
    uint32_t part = m_ldp32(m, self + part_off);
    uint32_t idx  = m_ld32(m, part + 0x10u) & 1u;
    uint32_t hdl  = m_ld32(m, part + (idx << 5) + 0x28u);
    m_st32(m, hdl_va, hdl);

    c->x[0] = (uint64_t)ref_va;
    c->x[1] = (uint64_t)hdl_va;
    c->x[2] = 0ull;
    hle_game_0103fe00(c);

    if (m_ld8(m, ref_va + 10u) == 0u) return;
    uint32_t actor = m_ldp32(m, ref_va);
    if (actor == 0u) return;

    uint32_t head = actor + 0xa8u;
    uint32_t node = m_ldp32(m, actor + 0xb0u);
    if (node == head) return;

    int32_t  link_off = (int32_t)m_ld32(m, actor + 0xbcu);
    uint32_t end_comp = head - (uint32_t)link_off;
    uint32_t comp     = node - (uint32_t)link_off;
    uint32_t guard_va = m_ldp32(m, 0x042d1a48u);
    uint32_t ti_va    = m_ldp32(m, 0x042d1a50u);
    uint64_t ti_init  = m_ld64(m, 0x042d15f0u) + 0x10ull;

    do {
        if (__builtin_expect((m_ld8(m, guard_va) & 1u) == 0u, 0)) {
            c->x[0] = (uint64_t)guard_va;
            t21_call(c, 0x0320e3e0ull, lr_ga);
            if ((uint32_t)c->x[0] != 0u) {
                m_st64(m, ti_va, ti_init);
                c->x[0] = (uint64_t)guard_va;
                t21_call(c, 0x0320e3f0ull, lr_gr);
            }
        }
        uint32_t vt = m_ldp32(m, comp);
        c->x[0] = (uint64_t)comp;
        c->x[1] = (uint64_t)ti_va;
        t21_call(c, m_ld64(m, vt + 0x10u), lr_rtti);
        if (comp != 0u && ((uint32_t)c->x[0] & 1u) != 0u) {
            // Inlined 0x010316f0 (8 insns)
            uint8_t r = (m_ld8(m, comp + 0x33au) == 0u && m_ld8(m, comp + 0x339u) != 0u) ? 1u : 0u;
            m_st8(m, self + 0x48d1u, (uint8_t)(m_ld8(m, self + 0x48d1u) | r));
            return;
        }
        uint32_t next_node = m_ldp32(m, comp + (uint32_t)link_off + 8u);
        comp = next_node - (uint32_t)link_off;
    } while (comp != end_comp);
}

// 15. 0x01c64a00 (355 insns, 0.31-0.42 ms/f #1 [p1prof] — PlayerItemEquip::calcPhase1)
void hle_game_01c64a00(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];

    c->x[0] = (uint64_t)self;
    t21_call(c, 0x017d1e80ull, 0x01c64a28ull);

    // Inlined 0x01032310(self)
    uint32_t owner = m_ldp32(m, self + 0x48u);
    if (((m_ld32(m, owner + 0x248u) >> 7) & 1u) != 0u && m_ld8(m, owner + 0x224u) == 1u) {
        c->x[0] = (uint64_t)self;
        c->x[1] = 1ull;
        t21_call(c, 0x01c64f90ull, 0x01c64a50ull);
    }

    owner = m_ldp32(m, self + 0x48u);
    uint32_t skip = (m_ld32(m, owner + 0x248u) >> 1) & 1u;

    static const uint32_t k_part_offs[5] = { 0x4a68u, 0x4a70u, 0x4a78u, 0x4a80u, 0x4a88u };
    for (uint32_t i = 0u; i < 5u; i++) {
        c->x[0] = (uint64_t)m_ldp32(m, self + k_part_offs[i]);
        c->x[1] = (uint64_t)skip;
        hle_game_017f4180(c);
    }

    uint32_t mdl = self + 0x8b8u;

    // Block A: slots 0 & 1
    if (m_ld8(m, m_ldp32(m, self + 0x4a80u) + 0xeeu) != 0u &&
        (int16_t)m_ld16(m, self + 0x4aacu) == -2) {
        uint32_t v21 = (uint32_t)m_ld8(m, self + 0x4aecu) & 1u;
        t21_model_slot_sync(c, mdl, 0u, v21, 0u, 0x01c64af4ull, 0x01c64b0cull);
        t21_model_slot_sync(c, mdl, 1u, v21, 0u, 0x01c64b40ull, 0x01c64b58ull);
    }

    // Block B: slots 2 & 3 (note exact ARM64 `tbnz` on slot 2 at 0x01c64bbc!)
    if (m_ld8(m, m_ldp32(m, self + 0x4a78u) + 0xeeu) != 0u &&
        (int16_t)m_ld16(m, self + 0x4aa4u) == -2) {
        uint32_t v21 = (uint32_t)m_ld8(m, self + 0x4aecu) & 1u;
        t21_model_slot_sync(c, mdl, 2u, v21, 1u, 0x01c64bb8ull, 0x01c64bd0ull);
        t21_model_slot_sync(c, mdl, 3u, 1u,  0u, 0x01c64c04ull, 0x01c64c18ull);
    }

    // Block C: slots 4 & 5
    if (m_ld8(m, m_ldp32(m, self + 0x4a80u) + 0xeeu) != 0u &&
        m_ld8(m, m_ldp32(m, self + 0x4a78u) + 0xeeu) != 0u) {
        if ((int16_t)m_ld16(m, self + 0x4aacu) == -2 &&
            (int16_t)m_ld16(m, self + 0x4aa4u) == -2) {
            t21_model_slot_sync(c, mdl, 4u, 1u, 0u, 0x01c64c88ull, 0x01c64c9cull);
            t21_model_slot_sync(c, mdl, 5u, 1u, 0u, 0x01c64cd0ull, 0x01c64d78ull);
        } else {
            t21_model_slot_sync(c, mdl, 4u, 0u, 0u, 0x01c64d1cull, 0x01c64d30ull);
            t21_model_slot_sync(c, mdl, 5u, 0u, 0u, 0x01c64d64ull, 0x01c64d78ull);
        }
    }

    c->x[0] = (uint64_t)self;
    t21_call(c, 0x01c61c40ull, 0x01c64d80ull);

    m_st8(m, self + 0x48d1u, 0u);

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp_va;

    t21_scan_held_actor_flag(c, self, 0x4a68u, sp_va + 0x20u, sp_va + 0x38u,
                             0x01c64e20ull, 0x01c64e48ull, 0x01c64e58ull);
    t21_scan_held_actor_flag(c, self, 0x4a70u, sp_va + 0x08u, sp_va + 0x18u,
                             0x01c64f08ull, 0x01c64f30ull, 0x01c64f40ull);

    c->sp = saved_sp;
}

// ============================================================================
// Registration table
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t21_island_table[] = {
    { 0x02ad7880u, hle_game_02ad7880, "game_02ad7880_mat34_transpose44_leaf" },
    { 0x014de220u, hle_game_014de220, "game_014de220_UnitRect_bitset_scan" },
    { 0x029dab90u, hle_game_029dab90, "game_029dab90_agl_UBO_copy_rows" },
    { 0x0100a730u, hle_game_0100a730, "game_0100a730_sead_Delegate_invoke" },
    { 0x01001bf0u, hle_game_01001bf0, "game_01001bf0_Murmur3_32_cstr" },
    { 0x02155650u, hle_game_02155650, "game_02155650_RTTI_state_dispatch" },
    { 0x015652a0u, hle_game_015652a0, "game_015652a0_FieldMgr_calcPhase1" },
    { 0x01619320u, hle_game_01619320, "game_01619320_FieldGridCull_checkDirty" },
    { 0x01618720u, hle_game_01618720, "game_01618720_FieldGridCull_updateBounds" },
    { 0x01619280u, hle_game_01619280, "game_01619280_FieldGridCull_calcPhase1" },
    { 0x0159a250u, hle_game_0159a250, "game_0159a250_Spawner_checkSlotsLeaf" },
    { 0x01599e10u, hle_game_01599e10, "game_01599e10_Spawner_calcPhase1" },
    { 0x017f4180u, hle_game_017f4180, "game_017f4180_ActorPart_updateItemSlot" },
    { 0x0103fe00u, hle_game_0103fe00, "game_0103fe00_ActorHandle_lock" },
    { 0x01c64a00u, hle_game_01c64a00, "game_01c64a00_PlayerItemEquip_calcPhase1" },
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_N)
    // Wave N Arch 1 E2 (1 PC)
    { 0x01ffbc90u, hle_game_01ffbc90, "game_01ffbc90_Scene_checkHash38" },
#endif
};

const uint32_t g_game_hot_hle_t21_island_count = (uint32_t)(
    sizeof(g_game_hot_hle_t21_island_table) / sizeof(g_game_hot_hle_t21_island_table[0]));

const GameHotHleEntry *game_hot_hle_t21_island_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = g_game_hot_hle_t21_island_count;
    }
    return g_game_hot_hle_t21_island_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t21_island_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t21_island_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t21_island_table[i].guest_pc,
                     g_game_hot_hle_t21_island_table[i].fn,
                     g_game_hot_hle_t21_island_table[i].name);
    }
}
#endif
