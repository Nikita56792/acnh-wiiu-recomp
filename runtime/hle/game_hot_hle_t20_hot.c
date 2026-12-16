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
#include "wiiu_platform.h"
extern void hle_sead_cs_lock(Cpu *c);
extern void hle_sead_cs_unlock(Cpu *c);
extern void hle_sead_event_set_signal(Cpu *c);
extern void hle_game_010582a0(Cpu *c);
extern void hle_game_01dd28f0(Cpu *c);
extern void hle_game_03200b70(Cpu *c);
__attribute__((weak)) uint32_t fontll_hle_get_epoch(void) {
    return 2u;
}
// Weak fallback body (0 undefined weak relocs; overridden by strong def in t16_misc.c / fontll_hle.c)
__attribute__((weak)) void hle_game_02b59f70(Cpu *c) {
    c->pc = 0x02b59f70ull;
    rt_dispatch(c);
}
__attribute__((weak)) void hle_font_scalable_get_char_width(Cpu *c) {
    c->pc = 0x029048e0ull;
    rt_dispatch(c);
}
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#ifdef GAME_HOT_HLE_T20_MEMO_TEST
extern uint32_t fontll_hle_get_epoch(void);
extern int      wiiu_current_core(void);
#endif
#endif

static inline uint32_t t20_heap_epoch(void) {
#ifndef GAME_HOT_HLE_STANDALONE
    return rt_heap_destroy_epoch();
#else
    return 1u;
#endif
}

#ifndef GAME_HOT_HLE_STANDALONE
static inline int t20_va_ok(uint32_t va, uint32_t len) {
    uint32_t sz = (g_guest_arena_size != 0u && g_guest_arena_size < (size_t)(GUEST_HI - GUEST_LO))
        ? (uint32_t)g_guest_arena_size
        : (uint32_t)(GUEST_HI - GUEST_LO);
    uint32_t off = va - (uint32_t)GUEST_LO;
    return (va >= (uint32_t)GUEST_LO && len <= sz && off <= sz - len) ? 1 : 0;
}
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
// 4. 0x02b59150: eui::TextBox::AdjustFontSize (58 insns, 1.43% top-20 self)
//    Inlines 0x0293cb70 (2 insns), 0x0293cd40 (35-insn pure FP leaf),
//    0x02b59240 ("TextScaleOn" ext-user-data lookup), 0x02b5ae10 (ratio leaf),
//    and per-core 32-entry direct-mapped memoization of 0x02b59f70 width calc!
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

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T20_MEMO_TEST)
// Exact inlined 0x02b59240 -> 0x02930000(tb, "TextScaleOn"):
// returns 1 and writes *out_val (+ *out_val_va if non-NULL) if found, 0 if absent, -1 to fall back to guest.
static inline int t20_inlined_02b59240(const uint8_t *m, uint32_t tb, uint32_t *out_val,
                                       uint32_t *out_val_va) {
    uint64_t ext = m_ld64(m, tb + 0xa8u);
    if (ext == 0ull) {
        return 0;
    }
    uint32_t ext32 = (uint32_t)ext;
    uint32_t f60   = m_ld32(m, tb + 0x60u);
    uint32_t raw_n = (uint32_t)m_ld16(m, ext32 + 8u);
    uint32_t cur;
    uint32_t cnt;
    if (f60 != 0u) {
        if (raw_n == 1u) {
            return 0;
        }
        cur = ext32 + 0x18u;
        cnt = (raw_n - 1u) & 0xffffu;
    } else {
        cur = ext32 + 0x0cu;
        cnt = raw_n & 0xffffu;
    }
    if (cnt == 0u) {
        return 0;
    }
    for (uint32_t i = 0u; i < cnt; i++) {
        uint32_t name_off = m_ld32(m, cur);
        if (name_off == 0u) {
            return -1;
        }
        const char *name = (const char *)(m + cur + name_off);
        if (name[0] == 'T' && name[1] == 'e' && name[2] == 'x' && name[3] == 't' &&
            strcmp(name + 4, "ScaleOn") == 0) {
            uint32_t val_off = m_ld32(m, cur + 4u);
            uint32_t val_va  = cur + val_off;
            *out_val = m_ld32(m, val_va);
            if (out_val_va != NULL) {
                *out_val_va = val_va;
            }
            return 1;
        }
        cur += 0x0cu;
    }
    return 0;
}

static inline int t20_is_noop_tp_fn(uint64_t va) {
    return va == 0x02905a40ull || va == 0x02905a50ull ||
           va == 0x02905a60ull || va == 0x02905a70ull ||
           va == 0x02905a80ull || va == 0x02905a90ull ||
           va == 0x02905aa0ull || va == 0x02905ab0ull;
}

// Wave K: Proven pure/deterministic 0x000e/0x000f tag handlers in CalcStringRect (x3 != NULL)
// from complete disassembly of 0x02b5b290 across all 10 ACNH TagProcessor vtables:
//   - NEVER whitelist (grp=0, id=1) Font (0x02b5ba30: mutates [ctrl+0x18] & reads [ctrl+0x40]),
//     (grp=0, id=0x81) Icon/SubFont (0x02b5bc10: mutates [ctrl+0x20..0x28]),
//     (grp=0, id=2) on DialogTP (0x01b1c770: mutates [ctrl+0x74]/[ctrl+0x18] & reads FontMgr),
//     or ANY grp >= 2 (dynamic MSBT variable/player/villager/item/bell/icon substitution tags!).
#define T20_TAG_ALLOW_G0_RUBY    (1u << 0) // (grp=0, id=0)    0x02b5b470 (0x000e & 0x000f)
#define T20_TAG_ALLOW_G0_SIZE    (1u << 1) // (grp=0, id=2)    0x02b5baa0 LayoutTP only (0x000e, param_bytes>=2)
#define T20_TAG_ALLOW_G0_COLOR   (1u << 2) // (grp=0, id=3)    0x02b5bae0 (0x000e & 0x000f)
#define T20_TAG_ALLOW_G0_PAGE    (1u << 3) // (grp=0, id=4)    0x02b5bb50 (0x000e & 0x000f)
#define T20_TAG_ALLOW_G0_ALPHA   (1u << 4) // (grp=0, id=0x80) 0x02b5bb60 (0x000e & 0x000f)
#define T20_TAG_ALLOW_G0_SKIP    (1u << 5) // (grp=0, id=0x82) 0x02b5bd60 (0x000e, param_bytes>=2)
#define T20_TAG_ALLOW_G0_SQUEEZE (1u << 6) // (grp=0, id=0x83) 0x02b5bdf0 (0x000e, param_bytes>=4)
#define T20_TAG_ALLOW_G0_END     (1u << 7) // (grp=0, id=0x84) 0x02b5bf10 (0x000e & 0x000f)
#define T20_TAG_ALLOW_G1_NOOP    (1u << 8) // (grp=1, any id)  0x02b5b450 (0x000e & 0x000f)
// Wave L6: Verified pure/noop grp >= 2 handlers from NSO disassembly of 0x02b5b290 + all 11 TP vtables:
//   - LayoutTP: +0xd8=0x02b5b460 (3i noop ret 0) OR +0xd8=0x02da27c0 -> +0x180=0x02da2230 (3i noop ret 1)
//   - DialogTP: +0xd8=0x02da27c0 -> +0x180=0x01b1c8d0:
//       * grp != 0xc7: tail-calls 0x02da2230 (3i noop ret 1; covers wait/pause/voice/anim/expression tags!)
//       * grp == 0xc7: tid 0,1(ruby 0x01b1cac0),2,3,4,5,6 and >8 are pure noops when x3!=NULL (CalcStringRect)
//       * grp == 0xc7: tid 7 (0x01b1ca14) & tid 8 (0x01b1ca70) mutate font scale -> STRICTLY REJECTED!
#define T20_TAG_ALLOW_G2_NOOP    (1u << 9)  // LayoutTP grp>=2 (0x02b5b460 / 0x02da2230)
#define T20_TAG_ALLOW_G2_DIALOG  (1u << 10) // DialogTP grp>=2 (0x01b1c8d0, excluding grp=0xc7 tid 7/8)

#define T20_TB_MEMO_SETS  256u
#define T20_TB_MEMO_WAYS  4u
#define T20_TB_MEMO_SLOTS (T20_TB_MEMO_SETS * T20_TB_MEMO_WAYS) // 1,024 entries per core
#define T20_TB_MEMO_MASK  (T20_TB_MEMO_SETS - 1u)

// Per-core (wiiu_current_core() & 3u, zero TLS, zero locks) 1,024-entry 4-way set-associative
// memo table (3-bit tree-PLRU) for TextBox::CalculateStringSize (0x02b59f70) inside AdjustFontSize.
typedef struct T20TextBoxMemoEntry {
    uint32_t seq;            // 32-bit even/odd seqlock for lockless cross-core read-only probing
    uint32_t heap_epoch;
    uint32_t tb_va;
    uint64_t str_hash;       // 64-bit FNV-1a over all UTF-16 code units + full tag payloads (0 = invalid)
    uint32_t str_va;
    uint32_t str_len;
    uint32_t font_va;
    uint32_t font_epoch;
    uint32_t font_size_x;    // [tb + 0xf8]
    uint32_t font_size_y;    // [tb + 0xfc]
    uint32_t box_w;          // [tb + 0x50]
    uint32_t box_h;          // [tb + 0x54]
    uint32_t line_space;     // [tb + 0x100]
    uint32_t char_space;     // [tb + 0x104]
    uint32_t align_flags;    // [tb + 0x114] | ([tb + 0x116] << 16) | (p138_null << 24)
    uint32_t ctrl_va;        // [tb + 0x108]
    uint32_t tp_orig_sy;     // [ctrl + 0x30]
    uint32_t font_props;     // FNV32 of ScalableFont metrics/tc/alt/flags
    uint32_t out_dist_bits;  // exact f32 return value of 0x02b59f70
    uint32_t out_tp_2c;      // [ctrl + 0x2c] written by LayoutTP::BeginCalculateRectWhole
    uint32_t out_tp_30;      // [ctrl + 0x30] written by LayoutTP::BeginCalculateRectWhole
    uint8_t  ctrl_flags;     // bit0 = DialogTP (+0x74=100), bit1 = LayoutTP BeginWhole, bit2 = depth!=0
    uint8_t  valid;
    uint16_t tag_mask;       // verified TagProcessor pure-tag allow mask
} T20TextBoxMemoEntry;

static T20TextBoxMemoEntry s_t20_tb_memo[4][T20_TB_MEMO_SETS][T20_TB_MEMO_WAYS];
static uint8_t             s_t20_tb_memo_lru[4][T20_TB_MEMO_SETS];

// 3-bit tree-PLRU update for 4-way set associativity (bit0=root, bit1=left{0,1}, bit2=right{2,3}).
static inline void t20_tb_memo_touch_lru(uint32_t core_idx, uint32_t set_idx, uint32_t way) {
    uint8_t plru = s_t20_tb_memo_lru[core_idx][set_idx];
    if (way < 2u) {
        plru = (uint8_t)((plru & ~3u) | 1u | ((way == 0u) ? 2u : 0u));
    } else {
        plru = (uint8_t)((plru & ~5u) | ((way == 2u) ? 4u : 0u));
    }
    s_t20_tb_memo_lru[core_idx][set_idx] = plru;
}

static inline uint32_t t20_tb_memo_pick_victim(uint32_t core_idx, uint32_t set_idx) {
    for (uint32_t w = 0u; w < T20_TB_MEMO_WAYS; w++) {
        if (s_t20_tb_memo[core_idx][set_idx][w].valid == 0u) {
            return w;
        }
    }
    uint8_t plru = s_t20_tb_memo_lru[core_idx][set_idx];
    if ((plru & 1u) == 0u) {
        return (uint32_t)((plru >> 1) & 1u);
    }
    return 2u + (uint32_t)((plru >> 2) & 1u);
}

// Single-writer (local core bank only) seqlock publish so cross-core readers never observe torn entries.
// ZERO 64-bit atomics, ZERO lwarx/stwcx. (plain 32-bit stores + lwsync fences on PPC32!).
static inline void t20_tb_memo_publish(uint32_t core_idx, uint32_t set_idx,
                                       const T20TextBoxMemoEntry *src) {
    uint32_t victim = t20_tb_memo_pick_victim(core_idx, set_idx);
    T20TextBoxMemoEntry *e = &s_t20_tb_memo[core_idx][set_idx][victim];
    uint32_t s_odd = (e->seq + 1u) | 1u;
    __atomic_store_n(&e->seq, s_odd, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    e->valid         = 0u;
    e->heap_epoch    = src->heap_epoch;
    e->str_hash      = src->str_hash;
    e->tb_va         = src->tb_va;
    e->str_va        = src->str_va;
    e->str_len       = src->str_len;
    e->font_va       = src->font_va;
    e->font_epoch    = src->font_epoch;
    e->font_size_x   = src->font_size_x;
    e->font_size_y   = src->font_size_y;
    e->box_w         = src->box_w;
    e->box_h         = src->box_h;
    e->line_space    = src->line_space;
    e->char_space    = src->char_space;
    e->align_flags   = src->align_flags;
    e->ctrl_va       = src->ctrl_va;
    e->tp_orig_sy    = src->tp_orig_sy;
    e->font_props    = src->font_props;
    e->out_dist_bits = src->out_dist_bits;
    e->out_tp_2c     = src->out_tp_2c;
    e->out_tp_30     = src->out_tp_30;
    e->ctrl_flags    = src->ctrl_flags;
    e->tag_mask      = src->tag_mask;
    e->valid         = 1u;
    __atomic_store_n(&e->seq, s_odd + 1u, __ATOMIC_RELEASE);
    t20_tb_memo_touch_lru(core_idx, set_idx, victim);
}

static inline int t20_tb_memo_matches(const T20TextBoxMemoEntry *e, uint32_t heap_epoch,
                                      uint64_t str_hash, uint32_t tb_va, uint32_t str_va,
                                      uint32_t str_len, uint32_t font_va, uint32_t font_epoch,
                                      uint32_t fs_x, uint32_t fs_y, uint32_t box_w, uint32_t box_h,
                                      uint32_t line_sp, uint32_t char_sp, uint32_t align_fl,
                                      uint32_t ctrl_va, uint32_t tp_orig_sy, uint32_t font_props,
                                      uint8_t ctrl_fl, uint16_t tag_allow_mask) {
    return (e->valid == 1u &&
            e->heap_epoch == heap_epoch &&
            e->str_hash == str_hash &&
            e->tb_va == tb_va &&
            e->str_va == str_va &&
            e->str_len == str_len &&
            e->font_va == font_va &&
            e->font_epoch == font_epoch &&
            e->font_size_x == fs_x &&
            e->font_size_y == fs_y &&
            e->box_w == box_w &&
            e->box_h == box_h &&
            e->line_space == line_sp &&
            e->char_space == char_sp &&
            e->align_flags == align_fl &&
            e->ctrl_va == ctrl_va &&
            e->tp_orig_sy == tp_orig_sy &&
            e->font_props == font_props &&
            e->ctrl_flags == ctrl_fl &&
            e->tag_mask == tag_allow_mask);
}

#ifdef GAME_HOT_HLE_T20_MEMO_TEST
void game_hot_hle_t20_reset_tb_memo(void) {
    memset(s_t20_tb_memo, 0, sizeof(s_t20_tb_memo));
    memset(s_t20_tb_memo_lru, 0, sizeof(s_t20_tb_memo_lru));
}
#endif

static inline uint32_t t20_ld_u16_le(const uint8_t *p, uint32_t idx) {
    return (uint32_t)p[idx * 2u] | ((uint32_t)p[idx * 2u + 1u] << 8);
}

// Single-pass FNV-1a over UTF-16 code units:
//   - Allows '\n' (0x0a) unconditionally.
//   - Allows ONLY proven pure/deterministic 0x000e (open) and 0x000f (close) tags permitted by
//     `tag_allow_mask`, hashing EVERY header + payload code unit so any color/size/ruby/param
//     mutation invalidates the hash!
//   - Rejects (returns 0ull) any unsafe/dynamic tag (grp >= 2, Font id=1, Icon id=0x81, DialogTP
//     Size id=2, unknown tag_id, odd/OOB param_bytes, or any other control code <= 0x1f).
static inline uint64_t t20_hash_utf16_safe_tags(const uint8_t *m, uint32_t str_va,
                                                uint32_t len, uint16_t tag_allow_mask) {
    uint64_t h = 0xcbf29ce484222325ull;
    const uint8_t *p = m + str_va;
    uint32_t i = 0u;
    while (i < len) {
        uint32_t ch = t20_ld_u16_le(p, i);
        if (__builtin_expect(ch <= 0x1fu, 0)) {
            if (ch == 0x0au || ch == 0x09u) {
                h ^= (uint64_t)ch;
                h *= 0x100000001b3ull;
                i++;
                continue;
            }
            if (ch == 0x0eu && tag_allow_mask != 0u) {
                if (len - i < 4u) {
                    return 0ull;
                }
                uint32_t grp         = t20_ld_u16_le(p, i + 1u);
                uint32_t tid         = t20_ld_u16_le(p, i + 2u);
                uint32_t param_bytes = t20_ld_u16_le(p, i + 3u);
                if ((param_bytes & 1u) != 0u) {
                    return 0ull;
                }
                uint32_t tag_u16s = 4u + (param_bytes >> 1);
                if (tag_u16s > len - i) {
                    return 0ull;
                }
                uint32_t rem_after = (len - i) - tag_u16s;
                int ok = 0;
                if (grp == 0u) {
                    switch (tid) {
                    case 0x00u:
                        ok = ((tag_allow_mask & T20_TAG_ALLOW_G0_RUBY) != 0u);
                        break;
                    case 0x02u:
                        ok = ((tag_allow_mask & T20_TAG_ALLOW_G0_SIZE) != 0u) && (param_bytes >= 2u);
                        break;
                    case 0x03u:
                        ok = ((tag_allow_mask & T20_TAG_ALLOW_G0_COLOR) != 0u);
                        break;
                    case 0x04u:
                        ok = ((tag_allow_mask & T20_TAG_ALLOW_G0_PAGE) != 0u);
                        break;
                    case 0x80u:
                        ok = ((tag_allow_mask & T20_TAG_ALLOW_G0_ALPHA) != 0u);
                        break;
                    case 0x82u:
                        ok = ((tag_allow_mask & T20_TAG_ALLOW_G0_SKIP) != 0u) &&
                             (param_bytes >= 2u) &&
                             (t20_ld_u16_le(p, i + 4u) <= rem_after);
                        break;
                    case 0x83u:
                        ok = ((tag_allow_mask & T20_TAG_ALLOW_G0_SQUEEZE) != 0u) &&
                             (param_bytes >= 4u) &&
                             (t20_ld_u16_le(p, i + 4u) <= rem_after);
                        break;
                    case 0x84u:
                        ok = ((tag_allow_mask & T20_TAG_ALLOW_G0_END) != 0u);
                        break;
                    default:
                        ok = 0;
                        break;
                    }
                } else if (grp == 1u) {
                    ok = ((tag_allow_mask & T20_TAG_ALLOW_G1_NOOP) != 0u);
                } else {
                    if ((tag_allow_mask & T20_TAG_ALLOW_G2_NOOP) != 0u) {
                        ok = 1;
                    } else if ((tag_allow_mask & T20_TAG_ALLOW_G2_DIALOG) != 0u) {
                        ok = (grp != 0xc7u) || (tid <= 6u) || (tid > 8u);
                    }
                }
                if (!ok) {
                    return 0ull;
                }
                for (uint32_t k = 0u; k < tag_u16s; k++) {
                    h ^= (uint64_t)t20_ld_u16_le(p, i + k);
                    h *= 0x100000001b3ull;
                }
                i += tag_u16s;
                continue;
            }
            if (ch == 0x0fu && tag_allow_mask != 0u) {
                if (len - i < 3u) {
                    return 0ull;
                }
                uint32_t grp = t20_ld_u16_le(p, i + 1u);
                uint32_t tid = t20_ld_u16_le(p, i + 2u);
                int ok = 0;
                if (grp == 0u) {
                    switch (tid) {
                    case 0x00u: ok = ((tag_allow_mask & T20_TAG_ALLOW_G0_RUBY)  != 0u); break;
                    case 0x03u: ok = ((tag_allow_mask & T20_TAG_ALLOW_G0_COLOR) != 0u); break;
                    case 0x04u: ok = ((tag_allow_mask & T20_TAG_ALLOW_G0_PAGE)  != 0u); break;
                    case 0x80u: ok = ((tag_allow_mask & T20_TAG_ALLOW_G0_ALPHA) != 0u); break;
                    case 0x84u: ok = ((tag_allow_mask & T20_TAG_ALLOW_G0_END)   != 0u); break;
                    default:    ok = 0; break;
                    }
                } else if (grp == 1u) {
                    ok = ((tag_allow_mask & T20_TAG_ALLOW_G1_NOOP) != 0u);
                } else {
                    if ((tag_allow_mask & T20_TAG_ALLOW_G2_NOOP) != 0u) {
                        ok = 1;
                    } else if ((tag_allow_mask & T20_TAG_ALLOW_G2_DIALOG) != 0u) {
                        ok = (grp != 0xc7u) || (tid <= 6u) || (tid > 8u);
                    }
                }
                if (!ok) {
                    return 0ull;
                }
                for (uint32_t k = 0u; k < 3u; k++) {
                    h ^= (uint64_t)t20_ld_u16_le(p, i + k);
                    h *= 0x100000001b3ull;
                }
                i += 3u;
                continue;
            }
            return 0ull;
        }
        h ^= (uint64_t)ch;
        h *= 0x100000001b3ull;
        i++;
    }
    return (h == 0ull) ? 1ull : h;
}
#endif

#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q8 Rank 4.2 + Wave Q9 Eng 6 (Cut Q9-4A): Per-core ([3][128], ZERO __thread!)
// TextBox::AdjustFontSize (0x02b59150) unchanged-string skip cache with 32-bit even/odd
// seqlock cross-core probing (zero tearing).
//   - valid == 2u: TextBox has no "TextScaleOn" ExtUserData for (tb_va, ext_va, f60) -> O(1) return!
//   - valid == 1u: Caches full output state (out_f8_lo/hi, out_f158, out_f118, out_f134,
//     out_changed, ctrl outputs) AND min_scale_va (1 load skips ExtUserData strcmp walk!).
//   - Drops irrelevant fl58/alpha/vtx_col fields and masks f114 bit 2 so moving/fading
//     dialogue panes AND repeated SetString(same_text) calls ALL hit at ~100%!
#define T20_STATIC_TB_SLOTS 128u
#define T20_STATIC_TB_MASK  (T20_STATIC_TB_SLOTS - 1u)

typedef struct T20StaticTbCacheEnt {
    uint64_t str_hash;
    uint32_t seq;            // even = quiescent, odd = write in progress (lock-free seqlock)
    uint32_t heap_epoch;
    uint32_t tb_va;
    uint32_t tb_vt;
    uint32_t ext_va;
    uint32_t f60;
    uint32_t min_scale_va;
    uint32_t min_scale_bits;
    uint32_t font_va;
    uint32_t font_epoch;
    uint32_t str_va;
    uint16_t str_len;
    uint16_t f114_clean;     // orig_f114 & ~4u
    uint32_t fs_x;
    uint32_t fs_y;
    uint32_t f158;
    uint32_t f118;
    uint32_t f134;
    uint32_t box_w;
    uint32_t box_h;
    uint32_t line_space;
    uint32_t char_space;
    uint32_t ctrl_va;
    uint32_t tp_orig_sy;
    uint32_t out_f8_lo;
    uint32_t out_f8_hi;
    uint32_t out_f158;
    uint32_t out_f118;
    uint32_t out_f134;
    uint32_t out_tp_2c;
    uint32_t out_tp_30;
    uint8_t  b116;
    uint8_t  p138_null;
    uint8_t  ctrl_flags;
    uint8_t  x20_nz;
    uint8_t  out_changed;
    uint8_t  valid;          // 0 = empty, 1 = full entry, 2 = no TextScaleOn fast-exit
    uint8_t  pad[2];
} T20StaticTbCacheEnt;

static T20StaticTbCacheEnt s_t20_static_tb_cache[3][T20_STATIC_TB_SLOTS];

static inline uint32_t t20_core_idx3(void) {
#if defined(__WIIU__)
    uint32_t c = (uint32_t)wiiu_current_core();
    return (c < 3u) ? c : 0u;
#else
    return 0u;
#endif
}

static inline uint64_t t20_fnv1a_utf16_fast(const uint8_t *m, uint32_t str_va, uint32_t len) {
    uint64_t h = 0xcbf29ce484222325ull;
    const uint8_t *p = m + str_va;
    for (uint32_t i = 0u; i < len; i++) {
        uint32_t ch = (uint32_t)p[i * 2u] | ((uint32_t)p[i * 2u + 1u] << 8);
        h ^= (uint64_t)ch;
        h *= 0x100000001b3ull;
    }
    return (h == 0ull) ? 1ull : h;
}

static inline int t20_static_tb_scalar_match(const uint8_t *m, const T20StaticTbCacheEnt *se,
                                             uint32_t heap_epoch,
                                             uint32_t tb_va, uint32_t tb_vt,
                                             uint32_t ext_va, uint32_t f60,
                                             uint32_t font_va, uint32_t f_ep,
                                             uint32_t str_p, uint32_t str_len,
                                             uint16_t f114_clean, uint8_t b116, uint8_t p138_null,
                                             uint8_t x20_nz,
                                             uint32_t fs_x, uint32_t fs_y, uint32_t f158,
                                             uint32_t f118, uint32_t f134,
                                             uint32_t box_w, uint32_t box_h,
                                             uint32_t ls, uint32_t cs,
                                             uint32_t ctrl_p, uint32_t tp_orig_sy) {
    return (se->valid == 1u &&
            se->heap_epoch == heap_epoch &&
            se->tb_va == tb_va &&
            se->tb_vt == tb_vt &&
            se->ext_va == ext_va &&
            se->f60 == f60 &&
            se->font_va == font_va &&
            se->font_epoch == f_ep &&
            se->str_va == str_p &&
            se->str_len == (uint16_t)str_len &&
            se->f114_clean == f114_clean &&
            se->b116 == b116 &&
            se->p138_null == p138_null &&
            se->x20_nz == x20_nz &&
            se->fs_x == fs_x &&
            se->fs_y == fs_y &&
            se->f158 == f158 &&
            se->f118 == f118 &&
            se->f134 == f134 &&
            se->box_w == box_w &&
            se->box_h == box_h &&
            se->line_space == ls &&
            se->char_space == cs &&
            se->ctrl_va == ctrl_p &&
            se->tp_orig_sy == tp_orig_sy &&
            t20_va_ok(se->min_scale_va, 4u) &&
            m_ld32(m, se->min_scale_va) == se->min_scale_bits);
}

static inline void t20_static_tb_apply_hit(uint8_t *m, uint32_t x19, uint64_t font_va64,
                                           uint16_t orig_f114, uint32_t ctrl_p,
                                           const T20StaticTbCacheEnt *se) {
    if (se->out_changed != 0u) {
        m_st32(m, x19 + 0xf8u,  se->out_f8_lo);
        m_st32(m, x19 + 0xfcu,  se->out_f8_hi);
        m_st32(m, x19 + 0x158u, se->out_f158);
        m_st32(m, x19 + 0x118u, se->out_f118);
        m_st32(m, x19 + 0x134u, se->out_f134);
        m_st16(m, x19 + 0x114u, (uint16_t)(orig_f114 | 4u));
    }
    if ((se->ctrl_flags & 2u) != 0u && ctrl_p != 0u) {
        if (m_ld32(m, ctrl_p + 0x34u) == 0u) {
            m_st64(m, ctrl_p + 0x10u, font_va64);
            m_st32(m, ctrl_p + 0x2cu, se->out_tp_2c);
            m_st32(m, ctrl_p + 0x30u, se->out_tp_30);
        }
        m_st64(m, ctrl_p + 0x18u, font_va64);
    }
    if ((se->ctrl_flags & 1u) != 0u && ctrl_p != 0u) {
        m_st32(m, ctrl_p + 0x74u, 100u);
    }
}

static inline void t20_static_tb_publish(uint32_t core, uint32_t slot,
                                         const T20StaticTbCacheEnt *src) {
    T20StaticTbCacheEnt *e = &s_t20_static_tb_cache[core][slot];
    uint32_t s_odd = (e->seq + 1u) | 1u;
    __atomic_store_n(&e->seq, s_odd, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    e->valid          = 0u;
    e->heap_epoch     = src->heap_epoch;
    e->str_hash       = src->str_hash;
    e->tb_va          = src->tb_va;
    e->tb_vt          = src->tb_vt;
    e->ext_va         = src->ext_va;
    e->f60            = src->f60;
    e->min_scale_va   = src->min_scale_va;
    e->min_scale_bits = src->min_scale_bits;
    e->font_va        = src->font_va;
    e->font_epoch     = src->font_epoch;
    e->str_va         = src->str_va;
    e->str_len        = src->str_len;
    e->f114_clean     = src->f114_clean;
    e->fs_x           = src->fs_x;
    e->fs_y           = src->fs_y;
    e->f158           = src->f158;
    e->f118           = src->f118;
    e->f134           = src->f134;
    e->box_w          = src->box_w;
    e->box_h          = src->box_h;
    e->line_space     = src->line_space;
    e->char_space     = src->char_space;
    e->ctrl_va        = src->ctrl_va;
    e->tp_orig_sy     = src->tp_orig_sy;
    e->out_f8_lo      = src->out_f8_lo;
    e->out_f8_hi      = src->out_f8_hi;
    e->out_f158       = src->out_f158;
    e->out_f118       = src->out_f118;
    e->out_f134       = src->out_f134;
    e->out_tp_2c      = src->out_tp_2c;
    e->out_tp_30      = src->out_tp_30;
    e->b116           = src->b116;
    e->p138_null      = src->p138_null;
    e->ctrl_flags     = src->ctrl_flags;
    e->x20_nz         = src->x20_nz;
    e->out_changed    = src->out_changed;
    e->valid          = src->valid;
    __atomic_store_n(&e->seq, s_odd + 1u, __ATOMIC_RELEASE);
}
#endif

ACNH_HOT void hle_game_02b59150(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];

    uint32_t str_len = (uint32_t)m_ld16(m, x19 + 0x112u);
    if (str_len == 0u) {
        return;
    }
    // Inlined 0x0293cb70(x19): *(u64*)(x19 + 0xf0)
    uint64_t font_va64 = m_ld64(m, x19 + 0xf0u);
    if (font_va64 == 0ull) {
        return;
    }

    uint32_t saved_sp = (uint32_t)c->sp;
    uint32_t frame    = saved_sp - 0x40u;
    uint32_t min_scale_bits = 0u;
    uint32_t orig_tb_vt = m_ldp32(m, x19);
    uint64_t fn170 = m_ld64(m, orig_tb_vt + 0x170u);

#ifndef GAME_HOT_HLE_STANDALONE
    uint16_t orig_f114   = m_ld16(m, x19 + 0x114u);
    uint16_t f114_clean  = (uint16_t)(orig_f114 & 0xfffbu);
    uint8_t  orig_b116   = m_ld8(m, x19 + 0x116u);
    uint8_t  orig_p138_z = (m_ld64(m, x19 + 0x138u) == 0ull) ? 1u : 0u;
    uint32_t orig_ext_va = m_ldp32(m, x19 + 0xa8u);
    uint32_t orig_f60    = m_ld32(m, x19 + 0x60u);
    uint32_t orig_f8_lo  = m_ld32(m, x19 + 0xf8u);
    uint32_t orig_f8_hi  = m_ld32(m, x19 + 0xfcu);
    uint32_t orig_f158   = m_ld32(m, x19 + 0x158u);
    uint32_t orig_f118   = m_ld32(m, x19 + 0x118u);
    uint32_t orig_f134   = m_ld32(m, x19 + 0x134u);
    uint32_t orig_ls     = m_ld32(m, x19 + 0x100u);
    uint32_t orig_cs     = m_ld32(m, x19 + 0x104u);
    uint32_t static_slot = ((x19 >> 5) ^ (x19 >> 11)) & T20_STATIC_TB_MASK;
    uint32_t static_core = t20_core_idx3();
    uint32_t st_heap_ep  = rt_heap_destroy_epoch();
    uint8_t  x20_nz      = (x20 != 0u) ? 1u : 0u;
    uint32_t min_scale_va = 0u;
    int      static_elig = (__builtin_expect(fn170 == 0x02b59240ull, 1) && str_len <= 512u);

    if (static_elig) {
        const T20StaticTbCacheEnt *se = &s_t20_static_tb_cache[static_core][static_slot];
        // Fast-exit for TextBoxes known to lack "TextScaleOn" ExtUserData (skips strcmp walk!)
        if (se->valid == 2u && se->heap_epoch == st_heap_ep &&
            se->tb_va == x19 && se->tb_vt == orig_tb_vt &&
            se->ext_va == orig_ext_va && se->f60 == orig_f60) {
            return;
        }
        uint32_t f_ep   = fontll_hle_get_epoch();
        uint32_t str_p  = m_ldp32(m, x19 + 0xd8u);
        uint32_t ctrl_p = m_ldp32(m, x19 + 0x108u);
        uint32_t box_w0 = m_ld32(m, x19 + 0x50u);
        uint32_t box_h0 = m_ld32(m, x19 + 0x54u);
        if ((f_ep & 1u) == 0u && str_p != 0u) {
            uint32_t orig_tp_sy = (ctrl_p != 0u && m_ld32(m, ctrl_p + 0x34u) != 0u)
                                      ? m_ld32(m, ctrl_p + 0x30u)
                                      : 0u;
            uint64_t cached_sh = 0ull;
            if (t20_static_tb_scalar_match(m, se, st_heap_ep, x19, orig_tb_vt, orig_ext_va, orig_f60,
                                           (uint32_t)font_va64, f_ep, str_p, str_len,
                                           f114_clean, orig_b116, orig_p138_z, x20_nz,
                                           orig_f8_lo, orig_f8_hi, orig_f158, orig_f118, orig_f134,
                                           box_w0, box_h0, orig_ls, orig_cs, ctrl_p, orig_tp_sy)) {
                cached_sh = t20_fnv1a_utf16_fast(m, str_p, str_len);
                if (cached_sh == se->str_hash) {
                    t20_static_tb_apply_hit(m, x19, font_va64, orig_f114, ctrl_p, se);
                    return;
                }
            }
            // Lock-free seqlock cross-core probe across the other 2 EUI cores (0% tearing!)
            for (uint32_t other = 0u; other < 3u; other++) {
                if (other == static_core) {
                    continue;
                }
                const T20StaticTbCacheEnt *src = &s_t20_static_tb_cache[other][static_slot];
                uint32_t s0 = __atomic_load_n(&src->seq, __ATOMIC_ACQUIRE);
                if (s0 == 0u || (s0 & 1u) != 0u) {
                    continue;
                }
                T20StaticTbCacheEnt snap;
                memcpy(&snap, src, sizeof(snap));
                __atomic_thread_fence(__ATOMIC_ACQUIRE);
                uint32_t s1 = __atomic_load_n(&src->seq, __ATOMIC_RELAXED);
                if (s1 != s0) {
                    continue;
                }
                if (snap.valid == 2u && snap.heap_epoch == st_heap_ep &&
                    snap.tb_va == x19 && snap.tb_vt == orig_tb_vt &&
                    snap.ext_va == orig_ext_va && snap.f60 == orig_f60) {
                    t20_static_tb_publish(static_core, static_slot, &snap);
                    return;
                }
                if (t20_static_tb_scalar_match(m, &snap, st_heap_ep, x19, orig_tb_vt, orig_ext_va, orig_f60,
                                               (uint32_t)font_va64, f_ep, str_p, str_len,
                                               f114_clean, orig_b116, orig_p138_z, x20_nz,
                                               orig_f8_lo, orig_f8_hi, orig_f158, orig_f118, orig_f134,
                                               box_w0, box_h0, orig_ls, orig_cs, ctrl_p, orig_tp_sy)) {
                    if (cached_sh == 0ull) {
                        cached_sh = t20_fnv1a_utf16_fast(m, str_p, str_len);
                    }
                    if (cached_sh == snap.str_hash) {
                        t20_static_tb_publish(static_core, static_slot, &snap);
                        t20_static_tb_apply_hit(m, x19, font_va64, orig_f114, ctrl_p, &snap);
                        return;
                    }
                }
            }
        }
    }
    int      st_can_save  = 0;
    uint32_t st_font_ep   = 0u;
    uint32_t st_str_va    = 0u;
    uint32_t st_ctrl_va   = 0u;
    uint32_t st_tp_orig_sy = 0u;
    uint8_t  st_ctrl_fl   = 0u;
#endif

    {
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T20_MEMO_TEST)
        if (__builtin_expect(fn170 == 0x02b59240ull, 1)) {
#ifndef GAME_HOT_HLE_STANDALONE
            int found = t20_inlined_02b59240(m, x19, &min_scale_bits, &min_scale_va);
#else
            int found = t20_inlined_02b59240(m, x19, &min_scale_bits, NULL);
#endif
            if (found == 0) {
#ifndef GAME_HOT_HLE_STANDALONE
                if (static_elig && orig_ext_va != 0u && rt_heap_destroy_epoch() == st_heap_ep) {
                    T20StaticTbCacheEnt rec;
                    memset(&rec, 0, sizeof(rec));
                    rec.heap_epoch = st_heap_ep;
                    rec.tb_va      = x19;
                    rec.tb_vt      = orig_tb_vt;
                    rec.ext_va     = orig_ext_va;
                    rec.f60        = orig_f60;
                    rec.valid      = 2u;
                    t20_static_tb_publish(static_core, static_slot, &rec);
                }
#endif
                return;
            }
            if (found < 0) {
                c->sp = (uint64_t)frame;
                m_st32(m, frame + 0x1cu, 0u);
                c->x[0] = (uint64_t)x19;
                c->x[1] = (uint64_t)(frame + 0x1cu);
                t20_call(c, fn170, 0x02b59194ull);
                if ((c->x[0] & 1ull) == 0u) {
                    c->sp = (uint64_t)saved_sp;
                    return;
                }
                min_scale_bits = m_ld32(m, frame + 0x1cu);
            } else {
                c->sp = (uint64_t)frame;
                m_st32(m, frame + 0x1cu, min_scale_bits);
            }
        } else
#endif
        {
            c->sp = (uint64_t)frame;
            m_st32(m, frame + 0x1cu, 0u);
            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)(frame + 0x1cu);
            t20_call(c, fn170, 0x02b59194ull);
            if ((c->x[0] & 1ull) == 0u) {
                c->sp = (uint64_t)saved_sp;
                return;
            }
            min_scale_bits = m_ld32(m, frame + 0x1cu);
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
        uint32_t tb_vt = m_ldp32(m, x19);
        uint64_t fn148 = m_ld64(m, tb_vt + 0x148u);
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T20_MEMO_TEST)
        int      memo_hit   = 0;
        int      can_memo   = 0;
        uint32_t core_idx   = 0u;
        uint32_t set_idx    = 0u;
        uint64_t str_hash   = 0ull;
        uint32_t str_va     = 0u;
        uint32_t font_va    = (uint32_t)font_va64;
        uint32_t font_epoch = 0u;
        uint32_t memo_heap_ep = t20_heap_epoch();
        uint32_t fs_x = 0u, fs_y = 0u, box_w = 0u, box_h = 0u;
        uint32_t line_sp = 0u, char_sp = 0u, align_fl = 0u;
        uint32_t ctrl_va = 0u, tp_orig_sy = 0u, font_props = 0u;
        uint8_t  ctrl_fl = 0u;
        uint16_t tag_allow_mask = 0u;

        if (__builtin_expect(fn148 == 0x02b59f70ull &&
                             m_ld64(m, tb_vt + 0x128u) == 0x0293cdf0ull &&
                             str_len <= 512u, 1)) {
            uint64_t str64  = m_ld64(m, x19 + 0xd8u);
            uint64_t ctrl64 = m_ld64(m, x19 + 0x108u);
            font_epoch      = fontll_hle_get_epoch();
            if (str64 != 0ull && ctrl64 != 0ull && (font_epoch & 1u) == 0u) {
                uint32_t f_vt = m_ldp32(m, font_va);
                uint32_t c_vt = m_ldp32(m, (uint32_t)ctrl64);
                int is_scalable_font = (m_ld64(m, f_vt + 0xb8u) == 0x02904d60ull &&
                                        m_ld64(m, f_vt + 0x28u) == 0x029047b0ull &&
                                        m_ld64(m, f_vt + 0x80u) == 0x029048e0ull &&
                                        m_ld64(m, f_vt + 0xb0u) == 0x02904d00ull &&
                                        m_ld64(m, f_vt + 0x58u) == 0x02904810ull);
                // Wave Q4: Also allow deterministic nn::font::ResFont / ResFontBase (HUD bitmap fonts!)
                int is_res_font = (!is_scalable_font &&
                                   m_ld64(m, f_vt + 0xb8u) == 0x0290e460ull &&
                                   m_ld64(m, f_vt + 0x28u) == 0x0290dda0ull &&
                                   m_ld64(m, f_vt + 0x80u) == 0x0290e050ull &&
                                   m_ld64(m, f_vt + 0x88u) == 0x0290e070ull &&
                                   m_ld64(m, f_vt + 0xb0u) == 0x0290e2d0ull &&
                                   m_ld64(m, f_vt + 0x58u) == 0x0290de80ull &&
                                   m_ldp32(m, font_va + 0x20u) != 0u);
                if ((is_scalable_font || is_res_font) &&
                    m_ld64(m, 0x04318b00u) == 0x029052c0ull) {
                    uint64_t fn_bw  = m_ld64(m, c_vt + 0x60u);
                    uint64_t fn_ew  = m_ld64(m, c_vt + 0x68u);
                    uint64_t fn_bg  = m_ld64(m, c_vt + 0x40u);
                    uint64_t fn_en  = m_ld64(m, c_vt + 0x48u);
                    uint64_t fn_cr  = m_ld64(m, c_vt + 0x20u);
                    uint64_t fn_ln  = m_ld64(m, c_vt + 0x28u);
                    int bw_layout   = (fn_bw == 0x02b5a7d0ull && fn_ew == 0x02b5a810ull);
                    int bw_noop     = (fn_bw == 0x02905aa0ull && fn_ew == 0x02905ab0ull);
                    int bg_dialog   = (fn_bg == 0x01b1c8c0ull);
                    int bg_ok       = (bg_dialog || t20_is_noop_tp_fn(fn_bg)) && t20_is_noop_tp_fn(fn_en);
                    int cr_ok       = (fn_cr == 0x02905870ull || fn_cr == 0x0290c790ull) ||
                                      (fn_cr == 0x02b5a710ull && m_ld64(m, c_vt + 0xc8u) == 0x02b5b290ull);
                    int ln_ok       = (fn_ln == 0x02905a30ull || fn_ln == 0x02b5a820ull ||
                                       fn_ln == 0x01b1c560ull);
                    if ((bw_layout || bw_noop) && bg_ok && cr_ok && ln_ok) {
                        str_va  = (uint32_t)str64;
                        ctrl_va = (uint32_t)ctrl64;
                        uint32_t tp_depth = m_ld32(m, ctrl_va + 0x34u);
                        if (fn_cr == 0x02b5a710ull) {
                            if (m_ld64(m, c_vt + 0xe0u)  == 0x02b5b470ull) tag_allow_mask |= T20_TAG_ALLOW_G0_RUBY;
                            if (m_ld64(m, c_vt + 0xf8u)  == 0x02b5baa0ull && bw_layout && tp_depth == 0u) {
                                tag_allow_mask |= T20_TAG_ALLOW_G0_SIZE;
                            }
                            if (m_ld64(m, c_vt + 0x100u) == 0x02b5bae0ull) tag_allow_mask |= T20_TAG_ALLOW_G0_COLOR;
                            if (m_ld64(m, c_vt + 0x108u) == 0x02b5bb50ull) tag_allow_mask |= T20_TAG_ALLOW_G0_PAGE;
                            if (m_ld64(m, c_vt + 0x110u) == 0x02b5bb60ull) tag_allow_mask |= T20_TAG_ALLOW_G0_ALPHA;
                            if (m_ld64(m, c_vt + 0x120u) == 0x02b5bd60ull) tag_allow_mask |= T20_TAG_ALLOW_G0_SKIP;
                            if (m_ld64(m, c_vt + 0x128u) == 0x02b5bdf0ull) tag_allow_mask |= T20_TAG_ALLOW_G0_SQUEEZE;
                            if (m_ld64(m, c_vt + 0x130u) == 0x02b5bf10ull) tag_allow_mask |= T20_TAG_ALLOW_G0_END;
                            if (m_ld64(m, c_vt + 0xd0u)  == 0x02b5b450ull) tag_allow_mask |= T20_TAG_ALLOW_G1_NOOP;
                            uint64_t fn_d8 = m_ld64(m, c_vt + 0xd8u);
                            if (fn_d8 == 0x02b5b460ull) {
                                tag_allow_mask |= T20_TAG_ALLOW_G2_NOOP;
                            } else if (fn_d8 == 0x02da27c0ull) {
                                uint64_t fn_180 = m_ld64(m, c_vt + 0x180u);
                                if (fn_180 == 0x02da2230ull) {
                                    tag_allow_mask |= T20_TAG_ALLOW_G2_NOOP;
                                } else if (fn_180 == 0x01b1c8d0ull) {
                                    tag_allow_mask |= T20_TAG_ALLOW_G2_DIALOG;
                                }
                            }
                        }
                        str_hash = t20_hash_utf16_safe_tags(m, str_va, str_len, tag_allow_mask);
                        if (str_hash != 0ull) {
                            uint32_t fl114 = (uint32_t)m_ld16(m, x19 + 0x114u);
                            uint32_t fl116 = (uint32_t)m_ld8(m, x19 + 0x116u);
                            uint32_t p138z = (m_ld64(m, x19 + 0x138u) == 0ull) ? 1u : 0u;
                            fs_x       = m_ld32(m, x19 + 0xf8u);
                            fs_y       = m_ld32(m, x19 + 0xfcu);
                            box_w      = m_ld32(m, x19 + 0x50u);
                            box_h      = m_ld32(m, x19 + 0x54u);
                            line_sp    = m_ld32(m, x19 + 0x100u);
                            char_sp    = m_ld32(m, x19 + 0x104u);
                            align_fl   = fl114 | (fl116 << 16) | (p138z << 24);
                            tp_orig_sy = (bw_layout && tp_depth == 0u) ? 0u : m_ld32(m, ctrl_va + 0x30u);
                            ctrl_fl    = (uint8_t)((bg_dialog ? 1u : 0u) |
                                                   (bw_layout ? 2u : 0u) |
                                                   ((tp_depth != 0u) ? 4u : 0u) |
                                                   (is_res_font ? 8u : 0u));

                            uint32_t fp;
                            if (is_scalable_font) {
                                fp = 2166136261u;
                                fp = (fp ^ m_ld32(m, font_va + 0x10u)) * 16777619u;
                                fp = (fp ^ m_ld32(m, font_va + 0x18u)) * 16777619u;
                                fp = (fp ^ m_ld32(m, font_va + 0x1cu)) * 16777619u;
                                fp = (fp ^ m_ld32(m, font_va + 0x28u)) * 16777619u;
                                fp = (fp ^ m_ld32(m, font_va + 0x34u)) * 16777619u;
                                fp = (fp ^ ((uint32_t)m_ld8(m, font_va + 0x08u) |
                                            ((uint32_t)m_ld8(m, font_va + 0x2fu) << 8) |
                                            ((uint32_t)m_ld8(m, font_va + 0x30u) << 16))) * 16777619u;
                                fp = (fp ^ (uint32_t)m_ld16(m, font_va + 0x32u)) * 16777619u;
                            } else {
                                uint32_t res_info = m_ldp32(m, font_va + 0x20u);
                                fp = 2166136261u ^ 0x52455346u;
                                fp = (fp ^ m_ld32(m, font_va + 0x18u)) * 16777619u;
                                fp = (fp ^ res_info) * 16777619u;
                                fp = (fp ^ m_ld32(m, font_va + 0x60u)) * 16777619u;
                                fp = (fp ^ m_ld32(m, font_va + 0x80u)) * 16777619u;
                                fp = (fp ^ ((uint32_t)m_ld8(m, font_va + 0x08u) |
                                            ((uint32_t)m_ld8(m, res_info + 0x01u) << 8) |
                                            ((uint32_t)m_ld8(m, res_info + 0x0bu) << 16))) * 16777619u;
                                fp = (fp ^ (uint32_t)m_ld16(m, res_info + 0x04u)) * 16777619u;
                            }
                            font_props = fp;

                            can_memo = 1;
                            core_idx = (uint32_t)wiiu_current_core() & 3u;
                            set_idx  = ((x19 >> 4) ^ (str_va >> 3) ^
                                        (uint32_t)str_hash ^ (uint32_t)(str_hash >> 8)) & T20_TB_MEMO_MASK;
                            for (uint32_t way = 0u; way < T20_TB_MEMO_WAYS; way++) {
                                const T20TextBoxMemoEntry *e = &s_t20_tb_memo[core_idx][set_idx][way];
                                if (t20_tb_memo_matches(e, memo_heap_ep, str_hash, x19, str_va, str_len, font_va,
                                                        font_epoch, fs_x, fs_y, box_w, box_h,
                                                        line_sp, char_sp, align_fl, ctrl_va,
                                                        tp_orig_sy, font_props, ctrl_fl,
                                                        tag_allow_mask)) {
                                    if ((ctrl_fl & 2u) != 0u) {
                                        if (m_ld32(m, ctrl_va + 0x34u) == 0u) {
                                            m_st64(m, ctrl_va + 0x10u, font_va64);
                                            m_st32(m, ctrl_va + 0x2cu, e->out_tp_2c);
                                            m_st32(m, ctrl_va + 0x30u, e->out_tp_30);
                                        }
                                        m_st64(m, ctrl_va + 0x18u, font_va64);
                                    }
                                    if ((ctrl_fl & 1u) != 0u) {
                                        m_st32(m, ctrl_va + 0x74u, 100u);
                                    }
                                    t20_tb_memo_touch_lru(core_idx, set_idx, way);
                                    dist     = u32_to_f32(e->out_dist_bits);
                                    memo_hit = 1;
                                    break;
                                }
                            }
                            // Wave O Arch 4 Cut C2 Fix 3: on local bank miss, probe the other 2
                            // Espresso core banks read-only under the 32-bit even/odd seqlock
                            // (zero tearing!) and copy any valid hit into core_idx's local bank!
                            if (!memo_hit) {
                                for (uint32_t other = 0u; other < 3u && !memo_hit; other++) {
                                    if (other == core_idx) {
                                        continue;
                                    }
                                    for (uint32_t way = 0u; way < T20_TB_MEMO_WAYS; way++) {
                                        const T20TextBoxMemoEntry *src = &s_t20_tb_memo[other][set_idx][way];
                                        uint32_t s0 = __atomic_load_n(&src->seq, __ATOMIC_ACQUIRE);
                                        if (s0 == 0u || (s0 & 1u) != 0u) {
                                            continue;
                                        }
                                        T20TextBoxMemoEntry snap;
                                        memcpy(&snap, src, sizeof(snap));
                                        __atomic_thread_fence(__ATOMIC_ACQUIRE);
                                        uint32_t s1 = __atomic_load_n(&src->seq, __ATOMIC_RELAXED);
                                        if (s1 != s0) {
                                            continue;
                                        }
                                        if (t20_tb_memo_matches(&snap, memo_heap_ep, str_hash, x19, str_va, str_len,
                                                                font_va, font_epoch, fs_x, fs_y, box_w,
                                                                box_h, line_sp, char_sp, align_fl,
                                                                ctrl_va, tp_orig_sy, font_props,
                                                                ctrl_fl, tag_allow_mask)) {
                                            t20_tb_memo_publish(core_idx, set_idx, &snap);
                                            if ((ctrl_fl & 2u) != 0u) {
                                                if (m_ld32(m, ctrl_va + 0x34u) == 0u) {
                                                    m_st64(m, ctrl_va + 0x10u, font_va64);
                                                    m_st32(m, ctrl_va + 0x2cu, snap.out_tp_2c);
                                                    m_st32(m, ctrl_va + 0x30u, snap.out_tp_30);
                                                }
                                                m_st64(m, ctrl_va + 0x18u, font_va64);
                                            }
                                            if ((ctrl_fl & 1u) != 0u) {
                                                m_st32(m, ctrl_va + 0x74u, 100u);
                                            }
                                            dist     = u32_to_f32(snap.out_dist_bits);
                                            memo_hit = 1;
                                            break;
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        if (!memo_hit) {
            c->x[0] = (uint64_t)x19;
#ifndef GAME_HOT_HLE_STANDALONE
            if (__builtin_expect(fn148 == 0x02b59f70ull, 1)) {
                uint64_t saved_lr = c->x[30];
                c->x[30] = 0x02b591d0ull;
                hle_game_02b59f70(c);
                c->x[30] = saved_lr;
            } else {
                t20_call(c, fn148, 0x02b591d0ull);
            }
#else
            t20_call(c, fn148, 0x02b591d0ull);
#endif
            dist = v_get_f32(c, 0u);
            if (can_memo && fontll_hle_get_epoch() == font_epoch &&
                t20_heap_epoch() == memo_heap_ep) {
                T20TextBoxMemoEntry rec;
                rec.seq           = 0u;
                rec.heap_epoch    = memo_heap_ep;
                rec.str_hash      = str_hash;
                rec.tb_va         = x19;
                rec.str_va        = str_va;
                rec.str_len       = str_len;
                rec.font_va       = font_va;
                rec.font_epoch    = font_epoch;
                rec.font_size_x   = fs_x;
                rec.font_size_y   = fs_y;
                rec.box_w         = box_w;
                rec.box_h         = box_h;
                rec.line_space    = line_sp;
                rec.char_space    = char_sp;
                rec.align_flags   = align_fl;
                rec.ctrl_va       = ctrl_va;
                rec.tp_orig_sy    = tp_orig_sy;
                rec.font_props    = font_props;
                rec.out_dist_bits = f32_to_u32(dist);
                rec.out_tp_2c     = m_ld32(m, ctrl_va + 0x2cu);
                rec.out_tp_30     = m_ld32(m, ctrl_va + 0x30u);
                rec.ctrl_flags    = ctrl_fl;
                rec.valid         = 1u;
                rec.tag_mask      = tag_allow_mask;
                t20_tb_memo_publish(core_idx, set_idx, &rec);
            }
        }
#ifndef GAME_HOT_HLE_STANDALONE
        if (static_elig && min_scale_va != 0u && can_memo && fontll_hle_get_epoch() == font_epoch) {
            st_can_save   = 1;
            st_font_ep    = font_epoch;
            st_str_va     = str_va;
            st_ctrl_va    = ctrl_va;
            st_tp_orig_sy = (m_ld32(m, ctrl_va + 0x34u) != 0u) ? tp_orig_sy : 0u;
            st_ctrl_fl    = ctrl_fl;
        }
#endif
#else
        c->x[0] = (uint64_t)x19;
        t20_call(c, fn148, 0x02b591d0ull);
        dist = v_get_f32(c, 0u);
#endif
    }

    float thresh = m_ldf32(m, x19 + 0x50u);
    if (!(dist > thresh)) {
#ifndef GAME_HOT_HLE_STANDALONE
        if (st_can_save && rt_heap_destroy_epoch() == st_heap_ep) {
            uint32_t fin_f8_lo = m_ld32(m, x19 + 0xf8u);
            uint32_t fin_f8_hi = m_ld32(m, x19 + 0xfcu);
            uint32_t fin_f158  = m_ld32(m, x19 + 0x158u);
            uint32_t fin_f118  = m_ld32(m, x19 + 0x118u);
            uint32_t fin_f134  = m_ld32(m, x19 + 0x134u);
            uint8_t  changed   = (fin_f8_lo != orig_f8_lo || fin_f8_hi != orig_f8_hi ||
                                  fin_f158 != orig_f158 || fin_f118 != orig_f118 ||
                                  fin_f134 != orig_f134) ? 1u : 0u;
            if (changed == 0u && (orig_f114 & 4u) == 0u) {
                m_st16(m, x19 + 0x114u, orig_f114);
            }
            T20StaticTbCacheEnt rec;
            memset(&rec, 0, sizeof(rec));
            rec.heap_epoch     = st_heap_ep;
            rec.str_hash       = t20_fnv1a_utf16_fast(m, st_str_va, str_len);
            rec.tb_va          = x19;
            rec.tb_vt          = orig_tb_vt;
            rec.ext_va         = orig_ext_va;
            rec.f60            = orig_f60;
            rec.min_scale_va   = min_scale_va;
            rec.min_scale_bits = min_scale_bits;
            rec.font_va        = (uint32_t)font_va64;
            rec.font_epoch     = st_font_ep;
            rec.str_va         = st_str_va;
            rec.str_len        = (uint16_t)str_len;
            rec.f114_clean     = f114_clean;
            rec.fs_x           = orig_f8_lo;
            rec.fs_y           = orig_f8_hi;
            rec.f158           = orig_f158;
            rec.f118           = orig_f118;
            rec.f134           = orig_f134;
            rec.box_w          = m_ld32(m, x19 + 0x50u);
            rec.box_h          = m_ld32(m, x19 + 0x54u);
            rec.line_space     = orig_ls;
            rec.char_space     = orig_cs;
            rec.ctrl_va        = st_ctrl_va;
            rec.tp_orig_sy     = st_tp_orig_sy;
            rec.out_f8_lo      = fin_f8_lo;
            rec.out_f8_hi      = fin_f8_hi;
            rec.out_f158       = fin_f158;
            rec.out_f118       = fin_f118;
            rec.out_f134       = fin_f134;
            rec.out_tp_2c      = m_ld32(m, st_ctrl_va + 0x2cu);
            rec.out_tp_30      = m_ld32(m, st_ctrl_va + 0x30u);
            rec.b116           = orig_b116;
            rec.p138_null      = orig_p138_z;
            rec.ctrl_flags     = st_ctrl_fl;
            rec.x20_nz         = x20_nz;
            rec.out_changed    = changed;
            rec.valid          = 1u;
            t20_static_tb_publish(static_core, static_slot, &rec);
        }
#endif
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
    float ratio;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T20_MEMO_TEST)
    if (__builtin_expect(fn80 == 0x02b5ae10ull, 1)) {
        // Exact inlined 0x02b5ae10 (5 insns): max([x19+0x50] / dist, min_scale)
        float r0 = m_ldf32(m, x19 + 0x50u) / dist;
        float r1 = u32_to_f32(min_scale_bits);
        ratio = (r0 > r1) ? r0 : r1;
    } else
#endif
    {
        c->x[0] = (uint64_t)ctrl;
        c->x[1] = (uint64_t)x19;
        v_set_f32_zero_hi(c, 0u, dist);
        v_set_f32_zero_hi(c, 1u, u32_to_f32(min_scale_bits));
        t20_call(c, fn80, 0x02b59210ull);
        ratio = v_get_f32(c, 0u);
    }

    float scale = ratio * s8;
    t20_inlined_0293cd40(m, x19, f32_to_u32(scale), f8_hi);
#ifndef GAME_HOT_HLE_STANDALONE
    if (st_can_save && fn80 == 0x02b5ae10ull && rt_heap_destroy_epoch() == st_heap_ep) {
        uint32_t fin_f8_lo = m_ld32(m, x19 + 0xf8u);
        uint32_t fin_f8_hi = m_ld32(m, x19 + 0xfcu);
        uint32_t fin_f158  = m_ld32(m, x19 + 0x158u);
        uint32_t fin_f118  = m_ld32(m, x19 + 0x118u);
        uint32_t fin_f134  = m_ld32(m, x19 + 0x134u);
        uint8_t  changed   = (fin_f8_lo != orig_f8_lo || fin_f8_hi != orig_f8_hi ||
                              fin_f158 != orig_f158 || fin_f118 != orig_f118 ||
                              fin_f134 != orig_f134) ? 1u : 0u;
        if (changed == 0u && (orig_f114 & 4u) == 0u) {
            // Net font size did not change (temporary reset at L1034 restored identically) ->
            // clear spurious bit 2 dirty flag so TextBox::Calculate skips 0x0290b7b0!
            m_st16(m, x19 + 0x114u, orig_f114);
        }
        T20StaticTbCacheEnt rec;
        memset(&rec, 0, sizeof(rec));
        rec.heap_epoch     = st_heap_ep;
        rec.str_hash       = t20_fnv1a_utf16_fast(m, st_str_va, str_len);
        rec.tb_va          = x19;
        rec.tb_vt          = orig_tb_vt;
        rec.ext_va         = orig_ext_va;
        rec.f60            = orig_f60;
        rec.min_scale_va   = min_scale_va;
        rec.min_scale_bits = min_scale_bits;
        rec.font_va        = (uint32_t)font_va64;
        rec.font_epoch     = st_font_ep;
        rec.str_va         = st_str_va;
        rec.str_len        = (uint16_t)str_len;
        rec.f114_clean     = f114_clean;
        rec.fs_x           = orig_f8_lo;
        rec.fs_y           = orig_f8_hi;
        rec.f158           = orig_f158;
        rec.f118           = orig_f118;
        rec.f134           = orig_f134;
        rec.box_w          = m_ld32(m, x19 + 0x50u);
        rec.box_h          = m_ld32(m, x19 + 0x54u);
        rec.line_space     = orig_ls;
        rec.char_space     = orig_cs;
        rec.ctrl_va        = st_ctrl_va;
        rec.tp_orig_sy     = st_tp_orig_sy;
        rec.out_f8_lo      = fin_f8_lo;
        rec.out_f8_hi      = fin_f8_hi;
        rec.out_f158       = fin_f158;
        rec.out_f118       = fin_f118;
        rec.out_f134       = fin_f134;
        rec.out_tp_2c      = m_ld32(m, st_ctrl_va + 0x2cu);
        rec.out_tp_30      = m_ld32(m, st_ctrl_va + 0x30u);
        rec.b116           = orig_b116;
        rec.p138_null      = orig_p138_z;
        rec.ctrl_flags     = st_ctrl_fl;
        rec.x20_nz         = x20_nz;
        rec.out_changed    = changed;
        rec.valid          = 1u;
        t20_static_tb_publish(static_core, static_slot, &rec);
    }
#endif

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
// 6. 0x0293d5e0: nn::ui2d::TextBox::CalcPerCharTransformFactor (138 insns, COLD main_p6)
//    Wave Q8 Rank 4.2: 2.6-2.8% PC CharaMake/Airport, 1.4% PC Island!
//    100% bit-exact native C port with direct hle_font_scalable_get_char_width fast-path.
// ============================================================================

ACNH_HOT void hle_game_0293d5e0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t sp       = saved_sp - 0x60ull;
    c->sp             = sp;

    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint32_t x21 = (uint32_t)c->x[2];

    uint32_t disp = m_ldp32(m, x19 + 0x148u);
    uint32_t w24  = m_ld32(m, disp + 0x9cu);
    m_st32(m, x20, 0u);

    uint32_t w8 = (uint32_t)m_ld16(m, x19 + 0x114u);
    float    res = 0.0f;

    if ((0x9000u & ~w8) == 0u) {
        uint64_t font = m_ld64(m, x19 + 0xf0u);
        float    s8   = m_ldf32(m, x19 + 0xf8u);
        uint64_t fn20 = m_ld64(m, m_ldp32(m, (uint32_t)font) + 0x20u);
        uint64_t x22  = m_ld64(m, x19 + 0xd8u);
        c->x[0] = font;
        t20_call(c, fn20, 0x0293d640ull);

        if (w24 != 0u) {
            float s0 = (float)(int32_t)(uint32_t)c->x[0];
            s8 = s8 / s0;
            uint32_t w25 = 0u;
            for (;;) {
                uint64_t fn70 = m_ld64(m, m_ldp32(m, x21) + 0x70u);
                c->x[0] = (uint64_t)x21;
                c->x[1] = sp + 8ull;
                c->x[2] = x22;
                t20_call(c, fn70, 0x0293d668ull);
                uint32_t ok  = (uint32_t)m_ld8(m, (uint32_t)sp + 8u);
                uint64_t x23 = c->x[0];
                if (ok == 0u) {
                    if (x23 <= x22) {
                        break;
                    }
                    uint64_t end_p = m_ld64(m, x19 + 0xd8u) +
                                     ((uint64_t)m_ld16(m, x19 + 0x112u) << 1);
                    x22 = x23;
                    if (end_p >= x23) {
                        continue;
                    }
                    break;
                }
                if (x23 == 0ull) {
                    break;
                }
                uint64_t f_cur = m_ld64(m, x19 + 0xf0u);
                uint64_t fn80  = m_ld64(m, m_ldp32(m, (uint32_t)f_cur) + 0x80u);
                uint32_t ch    = (uint32_t)m_ld16(m, (uint32_t)x22);
                c->x[0] = f_cur;
                c->x[1] = (uint64_t)ch;
#ifndef GAME_HOT_HLE_STANDALONE
                if (__builtin_expect(fn80 == 0x029048e0ull, 1)) {
                    uint64_t saved_lr = c->x[30];
                    c->x[30] = 0x0293d6b4ull;
                    hle_font_scalable_get_char_width(c);
                    c->x[30] = saved_lr;
                } else {
                    t20_call(c, fn80, 0x0293d6b4ull);
                }
#else
                t20_call(c, fn80, 0x0293d6b4ull);
#endif
                float cw  = (float)(int32_t)(uint32_t)c->x[0];
                float cs  = m_ldf32(m, x19 + 0x104u);
                float acc = m_ldf32(m, x20);
                float sum = cs + cw;
                float mul = s8 * sum;
                acc       = acc + mul;
                w25 += 1u;
                x22  = x23;
                m_stf32(m, x20, acc);
                if (w25 >= w24) {
                    break;
                }
            }
        }
        float bw = m_ldf32(m, x19 + 0x50u);
        if (bw == 0.0f) {
            res = 0.0f;
        } else {
            uint32_t p150 = m_ldp32(m, x19 + 0x150u);
            res = m_ldf32(m, p150 + 4u) / bw;
        }
    } else if ((~w8 & 0x3000u) == 0u) {
        uint32_t p150 = m_ldp32(m, x19 + 0x150u);
        res = m_ldf32(m, p150 + 0x18u);
    } else if ((w8 & (1u << 9)) == 0u) {
        uint32_t cnt_m1 = w24 - 1u;
        if (cnt_m1 == 0u) {
            res = 0.0f;
        } else {
            uint32_t p150 = m_ldp32(m, x19 + 0x150u);
            res = m_ldf32(m, p150 + 4u) / (float)cnt_m1;
        }
    } else {
        if (w24 != 0u) {
            uint64_t x23 = m_ld64(m, x19 + 0xd8u);
            uint32_t w25 = 0u;
            for (;;) {
                uint64_t fn70 = m_ld64(m, m_ldp32(m, x21) + 0x70u);
                c->x[0] = (uint64_t)x21;
                c->x[1] = sp + 0xcull;
                c->x[2] = x23;
                t20_call(c, fn70, 0x0293d758ull);
                uint32_t ok  = (uint32_t)m_ld8(m, (uint32_t)sp + 0xcu);
                uint64_t x22 = c->x[0];
                if (ok == 0u) {
                    if (x22 <= x23) {
                        break;
                    }
                    uint64_t end_p = m_ld64(m, x19 + 0xd8u) +
                                     ((uint64_t)m_ld16(m, x19 + 0x112u) << 1);
                    x23 = x22;
                    if (end_p >= x22) {
                        continue;
                    }
                    break;
                }
                if (x22 == 0ull) {
                    break;
                }
                uint32_t ch   = (uint32_t)m_ld16(m, (uint32_t)x23);
                uint8_t  b115 = m_ld8(m, x19 + 0x115u);
                if ((b115 & 0x10u) != 0u || w25 != 0u) {
                    uint64_t f_cur = m_ld64(m, x19 + 0xf0u);
                    uint64_t fn80  = m_ld64(m, m_ldp32(m, (uint32_t)f_cur) + 0x80u);
                    c->x[0] = f_cur;
                    c->x[1] = (uint64_t)ch;
#ifndef GAME_HOT_HLE_STANDALONE
                    if (__builtin_expect(fn80 == 0x029048e0ull, 1)) {
                        uint64_t saved_lr = c->x[30];
                        c->x[30] = 0x0293d7b0ull;
                        hle_font_scalable_get_char_width(c);
                        c->x[30] = saved_lr;
                    } else {
                        t20_call(c, fn80, 0x0293d7b0ull);
                    }
#else
                    t20_call(c, fn80, 0x0293d7b0ull);
#endif
                    float cw  = (float)(int32_t)(uint32_t)c->x[0];
                    float cs  = m_ldf32(m, x19 + 0x104u);
                    float acc = m_ldf32(m, x20);
                    float sum = cs + cw;
                    acc       = acc + sum;
                    m_stf32(m, x20, acc);
                }
                w25 += 1u;
                x23  = x22;
                if (w25 >= w24) {
                    break;
                }
            }
        }
        float total = m_ldf32(m, x20);
        if (total != 0.0f) {
            uint32_t p150 = m_ldp32(m, x19 + 0x150u);
            res = m_ldf32(m, p150 + 4u) / total;
        } else {
            res = 0.0f;
        }
    }

    v_set_f32_zero_hi(c, 0u, res);
    c->sp = saved_sp;
}

// ============================================================================
// Registration table
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t20_hot_table[] = {
    { 0x029da6e0u, hle_game_029da6e0, "game_029da6e0_agl_UBO_copy" },
    { 0x02ae3d90u, hle_game_02ae3d90, "game_02ae3d90_gsys_DrawList_heapSort" },
    { 0x02b59150u, hle_game_02b59150, "game_02b59150_gsys_ModelFadeUpdate" },
    { 0x03201820u, hle_game_03201820, "game_03201820_mc_JobPool_runOrQueue" },
    { 0x0293d5e0u, hle_game_0293d5e0, "game_0293d5e0_nn_ui2d_TextBox_CalcPerCharFactor" },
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
