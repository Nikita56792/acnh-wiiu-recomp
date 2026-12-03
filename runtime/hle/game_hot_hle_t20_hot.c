// Native C HLE implementations of Tier-20 (Wave 25) ACNH v1.0.0 Complementary
// Non-Cloth Island Compute Leaves from w24_island_prof (strictly complementary
// to loader.c, t1..t19, t20_cloth*, t21_island, t21_world, and t21_world2 —
// ZERO duplicate symbols and ZERO duplicate guest PCs across all runtime/!):
//
//   1. 0x029da6e0: agl::UniformBlock::copy (100 insns, 8 direct hot_0 callers)
//      - Fast-paths 4x vtable[+0x20] == 0x029dad00 (0x100) + native memmove
//   2. 0x02ae3d90: gsys::DrawList::heapSortAndGatherFlags (0.75% top-20 PC, 569 insns, 0 BLs)
//      - All 5 HeapSort comparator modes in native C + exact post-sort flag gather loop
//   3. 0x02b59150: gsys::ModelFadeUpdate (1.43% top-20 self, 58 insns)
//      - Inlines 0x0293cb70 (2i) and 0x0293cd40 (35i pure FP leaf) — 0 direct BLs!
//   4. 0x03201820: mc::JobPool::runOrQueueJob (1.15% top-20 self, 101 insns)
//      - Eliminates ldarb atomic acquire, inlines 0x03200730 fast-path & 0x02967c40 push,
//        direct-calls hle_game_03200b70, hle_sead_cs_lock/unlock, hle_sead_event_set_signal
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso.
// ZERO lwarx/stwcx. or 64-bit atomics emitted in this TU.
// All callee-saved guest registers (x[19]..x[29], x[30], d[8]..d[15], sp) are strictly preserved.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "rt.h"
extern void hle_sead_cs_lock(Cpu *c);
extern void hle_sead_cs_unlock(Cpu *c);
extern void hle_sead_event_set_signal(Cpu *c);
extern void hle_game_010582a0(Cpu *c);
extern void hle_game_01dd28f0(Cpu *c);
extern void hle_game_03200b70(Cpu *c);
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Common endian-safe memory, float, and dispatch helpers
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

ACNH_ALWAYS_INLINE float v_get_f32(const Cpu *c, uint32_t reg) {
    return u32_to_f32(le_ld32(c->v[reg].b));
}

ACNH_ALWAYS_INLINE void v_set_f32_zero_hi(Cpu *c, uint32_t reg, float f) {
    uint8_t *dst = c->v[reg].b;
    le_st32(dst, f32_to_u32(f));
    *(acnh_u32u *)(dst + 4) = 0u;
    *(acnh_u64u *)(dst + 8) = 0ull;
}

static __attribute__((noinline)) void t20_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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
ACNH_ALWAYS_INLINE void t20_call_03200b70(Cpu *c, uint64_t ret_lr) {
    (void)ret_lr;
    hle_game_03200b70(c);
}
ACNH_ALWAYS_INLINE void t20_call_cs_lock(Cpu *c, uint64_t ret_lr) {
    (void)ret_lr;
    hle_sead_cs_lock(c);
}
ACNH_ALWAYS_INLINE void t20_call_cs_unlock(Cpu *c, uint64_t ret_lr) {
    (void)ret_lr;
    hle_sead_cs_unlock(c);
}
ACNH_ALWAYS_INLINE void t20_call_event_signal(Cpu *c, uint64_t ret_lr) {
    (void)ret_lr;
    hle_sead_event_set_signal(c);
}
ACNH_ALWAYS_INLINE void t20_call_rtti(Cpu *c, uint64_t fn, uint64_t ret_lr) {
    if (fn == 0x010582a0ull) {
        hle_game_010582a0(c);
    } else if (fn == 0x01dd28f0ull) {
        hle_game_01dd28f0(c);
    } else {
        t20_call(c, fn, ret_lr);
    }
}
#else
ACNH_ALWAYS_INLINE void t20_call_03200b70(Cpu *c, uint64_t ret_lr) {
    t20_call(c, 0x03200b70ull, ret_lr);
}
ACNH_ALWAYS_INLINE void t20_call_cs_lock(Cpu *c, uint64_t ret_lr) {
    t20_call(c, 0x029a25a0ull, ret_lr);
}
ACNH_ALWAYS_INLINE void t20_call_cs_unlock(Cpu *c, uint64_t ret_lr) {
    t20_call(c, 0x029a25c0ull, ret_lr);
}
ACNH_ALWAYS_INLINE void t20_call_event_signal(Cpu *c, uint64_t ret_lr) {
    t20_call(c, 0x029a2810ull, ret_lr);
}
ACNH_ALWAYS_INLINE void t20_call_rtti(Cpu *c, uint64_t fn, uint64_t ret_lr) {
    t20_call(c, fn, ret_lr);
}
#endif

// ============================================================================
// Shared agl::UniformBlock inline helper (for 0x029da6e0)
// ============================================================================

// Fast-path for agl::UniformBlock::vtable[+0x20] (getAlignment):
// 0x029dad00 is `mov w0, #0x100; ret` (pure constant, 0 side effects).
ACNH_ALWAYS_INLINE uint32_t t20_ub_align20(Cpu *c, uint32_t ub, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t vt = m_ldp32(m, ub);
    uint64_t fn = m_ld64(m, vt + 0x20u);
    if (fn == 0x029dad00ull) {
        return 0x100u;
    }
    c->x[0] = (uint64_t)ub;
    t20_call(c, fn, ret_lr);
    return (uint32_t)c->x[0];
}

// ============================================================================
// 1. 0x029da6e0: agl::UniformBlock::copy (100 insns)
//    Fast-paths 4x vtable[+0x20] == 0x029dad00 (0x100) + native memmove!
// ============================================================================

ACNH_HOT void hle_game_029da6e0(Cpu *c) {
    uint8_t *m         = c->mem;
    uint32_t src_ub    = (uint32_t)c->x[0];
    uint32_t dst_ub    = (uint32_t)c->x[1];
    int32_t  src_start = (int32_t)(uint32_t)c->x[2];
    int32_t  src_end   = (int32_t)(uint32_t)c->x[3];
    int32_t  dst_start = (int32_t)(uint32_t)c->x[4];
    uint32_t buf_idx   = (uint32_t)c->x[6];
    uint32_t arr_idx   = (uint32_t)c->x[7];

    // Source pointer & byte length
    uint32_t s_bi   = (buf_idx == 0xffffffffu) ? (uint32_t)m_ld8(m, src_ub + 0x39u) : buf_idx;
    uint32_t s_slot = s_bi * (uint32_t)m_ld16(m, src_ub + 0x3au) + arr_idx;
    uint32_t s_a1   = t20_ub_align20(c, src_ub, 0x029da744ull);
    uint32_t s_tmp  = m_ld32(m, src_ub + 0x30u) + s_a1 - 1u;
    uint32_t s_a2   = t20_ub_align20(c, src_ub, 0x029da75cull);
    uint32_t s_al   = s_tmp & (uint32_t)(-(int32_t)s_a2);
    uint32_t s_off  = s_al * s_slot + m_ld32(m, src_ub + 0x18u);
    uint32_t s_pool = m_ldp32(m, src_ub + 0x20u);
    uint32_t s_base = 0u;
    if (s_pool != 0u) {
        uint64_t map_fn = m_ld64(m, m_ldp32(m, 0x042e7060u));
        c->x[0] = (uint64_t)s_pool;
        t20_call(c, map_fn, 0x029da784ull);
        s_base = (uint32_t)c->x[0];
    }
    uint32_t s_desc      = m_ldp32(m, m_ldp32(m, src_ub + 8u));
    uint32_t s_start_off = m_ld16(m, s_desc + (uint32_t)(src_start * 12) + 4u);
    uint32_t s_end_ent   = s_desc + (uint32_t)(src_end * 12);
    uint32_t s_end_off   = m_ld16(m, s_end_ent + 4u);
    uint32_t s_end_sz    = ((uint32_t)m_ld16(m, s_end_ent + 6u) * m_ld32(m, s_end_ent)) << 2;
    uint32_t s_ptr       = s_base + s_off + s_start_off;
    uint32_t copy_len    = (s_end_off + s_end_sz) - s_start_off;

    // Destination pointer
    uint32_t d_bi   = (buf_idx == 0xffffffffu) ? (uint32_t)m_ld8(m, dst_ub + 0x39u) : buf_idx;
    uint32_t d_slot = d_bi * (uint32_t)m_ld16(m, dst_ub + 0x3au) + arr_idx;
    uint32_t d_a1   = t20_ub_align20(c, dst_ub, 0x029da7ecull);
    uint32_t d_tmp  = m_ld32(m, dst_ub + 0x30u) + d_a1 - 1u;
    uint32_t d_a2   = t20_ub_align20(c, dst_ub, 0x029da804ull);
    uint32_t d_al   = d_tmp & (uint32_t)(-(int32_t)d_a2);
    uint32_t d_off  = d_al * d_slot + m_ld32(m, dst_ub + 0x18u);
    uint32_t d_pool = m_ldp32(m, dst_ub + 0x20u);
    uint32_t d_base = 0u;
    if (d_pool != 0u) {
        uint64_t map_fn = m_ld64(m, m_ldp32(m, 0x042e7060u));
        c->x[0] = (uint64_t)d_pool;
        t20_call(c, map_fn, 0x029da82cull);
        d_base = (uint32_t)c->x[0];
    }
    uint32_t d_desc      = m_ldp32(m, m_ldp32(m, dst_ub + 8u));
    uint32_t d_start_off = m_ld16(m, d_desc + (uint32_t)(dst_start * 12) + 4u);
    uint32_t d_ptr       = d_base + d_off + d_start_off;

    if ((int32_t)copy_len > 0) {
        memmove(m + d_ptr, m + s_ptr, (size_t)(uint32_t)copy_len);
    }
    c->x[0] = (uint64_t)d_ptr;
}

// ============================================================================
// 3. 0x02ae3d90: gsys::DrawList::heapSortAndGatherFlags (569 insns, 0 BLs)
//    5-mode 1-based binary HeapSort + post-sort flag gather loop!
// ============================================================================

ACNH_ALWAYS_INLINE int t20_sort_less(const uint8_t *m, uint32_t mode, uint32_t a, uint32_t b) {
    switch (mode) {
    case 0u: {
        uint32_t ka = m_ld32(m, a + 0xcu);
        uint32_t kb = m_ld32(m, b + 0xcu);
        if (ka != kb) return ka < kb;
        return m_ldf32(m, a + 0x10u) > m_ldf32(m, b + 0x10u);
    }
    case 1u: {
        uint32_t ka = m_ld32(m, a + 0xcu);
        uint32_t kb = m_ld32(m, b + 0xcu);
        if (ka != kb) return ka < kb;
        return m_ldf32(m, a + 0x10u) < m_ldf32(m, b + 0x10u);
    }
    case 2u:
        return m_ldf32(m, a + 0x10u) > m_ldf32(m, b + 0x10u);
    case 3u:
        return m_ldf32(m, a + 0x10u) < m_ldf32(m, b + 0x10u);
    default: // mode 4
        return m_ld32(m, a + 0xcu) < m_ld32(m, b + 0xcu);
    }
}

static void t20_heapsort_drawlist(uint8_t *m, uint32_t arr, int32_t n, uint32_t mode) {
    // Phase 1: Build max-heap (1-based indices: parent k = n/2 down to 1)
    for (int32_t k = n >> 1; k >= 1; k--) {
        uint64_t val = m_ld64(m, arr + ((uint32_t)(k - 1) << 3));
        int32_t parent = k;
        int32_t child  = parent << 1;
        while (child <= n) {
            if (child < n) {
                uint32_t left_p  = m_ldp32(m, arr + ((uint32_t)(child - 1) << 3));
                uint32_t right_p = m_ldp32(m, arr + ((uint32_t)child << 3));
                if (t20_sort_less(m, mode, left_p, right_p)) {
                    child |= 1;
                }
            }
            uint64_t cval = m_ld64(m, arr + ((uint32_t)(child - 1) << 3));
            if (!t20_sort_less(m, mode, (uint32_t)val, (uint32_t)cval)) {
                break;
            }
            m_st64(m, arr + ((uint32_t)(parent - 1) << 3), cval);
            parent = child;
            child  = parent << 1;
        }
        m_st64(m, arr + ((uint32_t)(parent - 1) << 3), val);
    }

    // Phase 2: Extract max elements (end = n down to 2)
    for (int32_t end = n; end >= 2; end--) {
        uint32_t last_off = (uint32_t)(end - 1) << 3;
        uint64_t top = m_ld64(m, arr);
        uint64_t val = m_ld64(m, arr + last_off);
        m_st64(m, arr + last_off, top);

        int32_t limit  = end - 1;
        int32_t parent = 1;
        int32_t child  = 2;
        while (child <= limit) {
            if (child < limit) {
                uint32_t left_p  = m_ldp32(m, arr + ((uint32_t)(child - 1) << 3));
                uint32_t right_p = m_ldp32(m, arr + ((uint32_t)child << 3));
                if (t20_sort_less(m, mode, left_p, right_p)) {
                    child |= 1;
                }
            }
            uint64_t cval = m_ld64(m, arr + ((uint32_t)(child - 1) << 3));
            if (!t20_sort_less(m, mode, (uint32_t)val, (uint32_t)cval)) {
                break;
            }
            m_st64(m, arr + ((uint32_t)(parent - 1) << 3), cval);
            parent = child;
            child  = parent << 1;
        }
        m_st64(m, arr + ((uint32_t)(parent - 1) << 3), val);
    }
}

ACNH_HOT void hle_game_02ae3d90(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];

    int32_t n = (int32_t)m_ld32(m, self + 0x3cu);
    if (n < 1) {
        return;
    }

    uint32_t mode = m_ld32(m, self + 0x18u);
    if (mode <= 4u && n > 1) {
        uint32_t arr = m_ldp32(m, self + 0x30u);
        t20_heapsort_drawlist(m, arr, n, mode);
    }

    // Post-sort flag gather loop (0x02ae461c..0x02ae4660)
    uint32_t list_ptr = m_ldp32(m, self + 0x28u);
    int32_t  cnt      = (int32_t)m_ld32(m, self + 0x3cu);
    if (cnt < 1) {
        return;
    }
    for (int32_t i = 0; i < cnt; i++) {
        uint32_t entry = m_ldp32(m, list_ptr);
        list_ptr += 8u;
        uint32_t f1c = m_ld32(m, self + 0x1cu) | m_ld32(m, entry + 8u);
        m_st32(m, self + 0x1cu, f1c);

        uint32_t inner = m_ldp32(m, entry);
        uint64_t fn50  = m_ld64(m, m_ldp32(m, inner) + 0x50u);
        c->x[0] = (uint64_t)inner;
        t20_call(c, fn50, 0x02ae4650ull);

        uint32_t f20 = m_ld32(m, self + 0x20u) | (uint32_t)c->x[0];
        m_st32(m, self + 0x20u, f20);
    }
}

// ============================================================================
// 4. 0x02b59150: gsys::ModelFadeUpdate (58 insns, 1.43% top-20 self)
//    Inlines 0x0293cb70 (2 insns) and 0x0293cd40 (35-insn pure FP leaf)!
// ============================================================================

ACNH_ALWAYS_INLINE void t20_inlined_0293cd40(uint8_t *m, uint32_t obj,
                                             uint32_t new_lo_bits, uint32_t new_hi_bits) {
    float old0 = m_ldf32(m, obj + 0xf8u);
    float new0 = u32_to_f32(new_lo_bits);
    uint32_t changed = 1u;
    if (old0 == new0) {
        float old1 = m_ldf32(m, obj + 0xfcu);
        float new1 = u32_to_f32(new_hi_bits);
        changed = (old1 == new1) ? 0u : 1u;
    }
    uint16_t fl = m_ld16(m, obj + 0x114u);
    uint32_t bit2 = ((fl >> 2) & 1u) | changed;
    fl = (uint16_t)((fl & 0xfffbu) | (bit2 << 2));
    m_st16(m, obj + 0x114u, fl);
    if (changed == 0u) {
        return;
    }
    float old1 = m_ldf32(m, obj + 0xfcu);
    if (old1 == 0.0f) {
        m_st32(m, obj + 0xf8u, new_lo_bits);
        m_st32(m, obj + 0xfcu, new_hi_bits);
        return;
    }
    float ratio_old = old0 / old1;
    float s1 = m_ldf32(m, obj + 0x118u);
    float s2 = m_ldf32(m, obj + 0x134u);
    m_st32(m, obj + 0xf8u, new_lo_bits);
    m_st32(m, obj + 0xfcu, new_hi_bits);
    float p1 = ratio_old * s1;
    float p0 = ratio_old * s2;
    float ratio_new = u32_to_f32(new_hi_bits) / new0;
    m_stf32(m, obj + 0x118u, p1 * ratio_new);
    m_stf32(m, obj + 0x134u, p0 * ratio_new);
}

ACNH_HOT void hle_game_02b59150(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];

    if (m_ld16(m, x19 + 0x112u) == 0u) {
        return;
    }
    // Inlined 0x0293cb70(x19): *(u64*)(x19 + 0xf0)
    if (m_ld64(m, x19 + 0xf0u) == 0ull) {
        return;
    }

    uint32_t saved_sp = (uint32_t)c->sp;
    uint32_t frame    = saved_sp - 0x40u;
    c->sp = (uint64_t)frame;

    // [x29 - 0x14] = [frame + 0x1c] = 0
    m_st32(m, frame + 0x1cu, 0u);
    {
        uint64_t fn170 = m_ld64(m, m_ldp32(m, x19) + 0x170u);
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(frame + 0x1cu);
        t20_call(c, fn170, 0x02b59194ull);
        if ((c->x[0] & 1ull) == 0u) {
            c->sp = (uint64_t)saved_sp;
            return;
        }
    }

    if (x20 == 0u) {
        float s0 = m_ldf32(m, x19 + 0x158u);
        if (s0 > 0.0f) {
            uint32_t hi_bits = m_ld32(m, x19 + 0xfcu);
            t20_inlined_0293cd40(m, x19, f32_to_u32(s0), hi_bits);
        }
    }

    float dist;
    {
        uint64_t fn148 = m_ld64(m, m_ldp32(m, x19) + 0x148u);
        c->x[0] = (uint64_t)x19;
        t20_call(c, fn148, 0x02b591d0ull);
        dist = v_get_f32(c, 0u);
    }

    float thresh = m_ldf32(m, x19 + 0x50u);
    if (!(dist > thresh)) {
        c->sp = (uint64_t)saved_sp;
        return;
    }

    uint32_t f8_lo = m_ld32(m, x19 + 0xf8u);
    uint32_t f8_hi = m_ld32(m, x19 + 0xfcu);
    float s8 = u32_to_f32(f8_lo);
    if (m_ldf32(m, x19 + 0x158u) == 0.0f) {
        m_st32(m, x19 + 0x158u, f8_lo);
    }

    uint32_t ctrl = m_ldp32(m, x19 + 0x108u);
    uint64_t fn80 = m_ld64(m, m_ldp32(m, ctrl) + 0x80u);
    c->x[0] = (uint64_t)ctrl;
    c->x[1] = (uint64_t)x19;
    v_set_f32_zero_hi(c, 0u, dist);
    v_set_f32_zero_hi(c, 1u, m_ldf32(m, frame + 0x1cu));
    t20_call(c, fn80, 0x02b59210ull);

    float scale = v_get_f32(c, 0u) * s8;
    t20_inlined_0293cd40(m, x19, f32_to_u32(scale), f8_hi);

    c->sp = (uint64_t)saved_sp;
}

// ============================================================================
// 5. 0x03201820: mc::JobPool::runOrQueueJob (101 insns, 1.15% top-20 self)
//    Eliminates ldarb atomic barrier on initialized path, inlines 0x03200730
//    fast-path & 0x02967c40 list push, direct-calls hle_game_03200b70,
//    hle_sead_cs_lock/unlock, hle_sead_event_set_signal, and RTTI HLEs!
// ============================================================================

ACNH_HOT void hle_game_03201820(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];

    uint32_t x21 = m_ldp32(m, x19);
    uint32_t w22 = 0u;
    if (x21 == 0u) {
        w22 = 1u;
        c->x[0] = (uint64_t)x20;
        c->x[1] = (uint64_t)x19;
        c->x[2] = 1ull;
        t20_call(c, 0x032019c0ull, 0x03201868ull);
        x21 = m_ldp32(m, x19);
        if (x21 == 0u) {
            return;
        }
    }

    uint32_t arg1 = m_ldp32(m, x19 + 0x10u);
    uint64_t arg2 = 0ull;
    if (arg1 != 0u) {
        uint32_t p8 = m_ldp32(m, x19 + 8u);
        arg2 = m_ld64(m, p8 + 0x18u);
        if (arg2 == 0ull) {
            uint32_t p10 = m_ldp32(m, p8 + 0x10u);
            if (p10 != 0u) {
                arg2 = m_ld64(m, p10 + 0x180u);
            }
        }
    }

    // Inlined 0x03200730(x21, arg1, arg2) fast-path:
    // If *(u64*)(x21 + 0xa8) != 0 -> immediate return; else if arg1 == 0 -> already 0.
    if (m_ld64(m, x21 + 0xa8u) == 0ull && arg1 != 0u) {
        c->x[0] = (uint64_t)x21;
        c->x[1] = (uint64_t)arg1;
        c->x[2] = arg2;
        t20_call(c, 0x03200730ull, 0x032018a4ull);
    }

    // 0x03200b70(x21, *(u64*)(x19 + 8)) -> hle_game_03200b70
    c->x[0] = (uint64_t)x21;
    c->x[1] = m_ld64(m, x19 + 8u);
    t20_call_03200b70(c, 0x032018b0ull);
    if ((c->x[0] & 1ull) != 0u) {
        if (w22 != 0u) {
            m_st64(m, x19, 0ull);
        }
        return;
    }

    x21 = m_ldp32(m, x19);
    uint32_t guard_va = m_ldp32(m, 0x04313320u);
    if ((m_ld8(m, guard_va) & 1u) == 0u) {
        c->x[0] = (uint64_t)guard_va;
        t20_call(c, 0x0320e3e0ull, 0x0320196cull);
        if ((uint32_t)c->x[0] != 0u) {
            uint64_t vt = m_ld64(m, 0x04313330u) + 0x10ull;
            m_st64(m, m_ldp32(m, 0x04313328u), vt);
            c->x[0] = (uint64_t)m_ldp32(m, 0x04313320u);
            t20_call(c, 0x0320e3f0ull, 0x03201994ull);
        }
    }

    if (x21 != 0u) {
        uint64_t fn0 = m_ld64(m, m_ldp32(m, x21));
        c->x[0] = (uint64_t)x21;
        c->x[1] = m_ld64(m, 0x04313328u);
        t20_call_rtti(c, fn0, 0x032018ecull);
        if ((c->x[0] & 1ull) != 0u) {
            // Note: 0x03200730(x21, 0, 0) is a pure no-op (if [x21+0xa8]!=0 returns;
            // if ==0 writes 0 back to [x21+0xa8]).
            if (w22 == 0u) {
                return;
            }
            uint32_t cs = x20 + 0x58u;
            c->x[0] = (uint64_t)cs;
            t20_call_cs_lock(c, 0x03201910ull);

            uint32_t idx   = (~(uint32_t)m_ld8(m, x20 + 9u)) & 1u;
            uint32_t x23   = x20 + idx * 0x18u;
            int32_t  noff  = (int32_t)m_ld32(m, x23 + 0x10cu);
            uint32_t list  = x23 + 0xf8u;
            uint32_t node  = x21 + (uint32_t)noff;
            // Inlined 0x02967c40(list, node): doubly-linked list push-front
            uint32_t head = m_ldp32(m, list);
            m_st64(m, list, (uint64_t)node);
            m_st64(m, node, (uint64_t)head);
            m_st64(m, node + 8u, (uint64_t)list);
            if (head != 0u) {
                m_st64(m, head + 8u, (uint64_t)node);
            }
            m_st32(m, x23 + 0x108u, m_ld32(m, x23 + 0x108u) + 1u);

            c->x[0] = (uint64_t)(x20 + 0x98u);
            t20_call_event_signal(c, 0x03201948ull);

            c->x[0] = (uint64_t)cs;
            t20_call_cs_unlock(c, 0x03201950ull);

            m_st64(m, x19, 0ull);
            return;
        }
    }

    if (w22 != 0u) {
        m_st64(m, x19, 0ull);
    }
}

// ============================================================================
// Registration table
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t20_hot_table[] = {
    { 0x029da6e0u, hle_game_029da6e0, "game_029da6e0_agl_UBO_copy" },
    { 0x02ae3d90u, hle_game_02ae3d90, "game_02ae3d90_gsys_DrawList_heapSort" },
    { 0x02b59150u, hle_game_02b59150, "game_02b59150_gsys_ModelFadeUpdate" },
    { 0x03201820u, hle_game_03201820, "game_03201820_mc_JobPool_runOrQueue" },
};

const uint32_t g_game_hot_hle_t20_hot_count = (uint32_t)(
    sizeof(g_game_hot_hle_t20_hot_table) / sizeof(g_game_hot_hle_t20_hot_table[0]));

const GameHotHleEntry *game_hot_hle_t20_hot_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = g_game_hot_hle_t20_hot_count;
    }
    return g_game_hot_hle_t20_hot_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t20_hot_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t20_hot_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t20_hot_table[i].guest_pc,
                     g_game_hot_hle_t20_hot_table[i].fn,
                     g_game_hot_hle_t20_hot_table[i].name);
    }
}
#endif
