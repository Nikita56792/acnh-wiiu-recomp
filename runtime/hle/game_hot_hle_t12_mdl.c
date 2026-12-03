// Native C HLE implementations of Tier-12 ACNH v1.0.0 gsys::ModelUnit::calc,
// unified tbl2[0..3] draw-submission, 4x4->3x4 bone transpose, and gsys::Model::calc.
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// FP contraction is disabled so separate ARM64 fmul+fadd stay 0-ULP bit-exact.
// All guest atomics use out-of-line ldx32/stx32 -> ZERO lwarx/stwcx. emitted in this TU.
// All callee-saved guest registers (x[19]..x[29], x[30], sp) are strictly preserved across every call.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle_t12_mdl.h"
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
// Common endian-safe, raw-word, atomic, and dispatch helpers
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

// Raw host-endian 32-bit word copy (zero endian swaps on Big-Endian PPC32 for opaque 32-bit lanes).
ACNH_ALWAYS_INLINE uint32_t m_ldraw32(const uint8_t *m, uint32_t a) {
    return *(const acnh_u32u *)(m + a);
}
ACNH_ALWAYS_INLINE void m_straw32(uint8_t *m, uint32_t a, uint32_t v) {
    *(acnh_u32u *)(m + a) = v;
}

ACNH_ALWAYS_INLINE uint32_t f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

// Out-of-line exclusive 32-bit fetch-add (LDXR/STXR -> zero inline lwarx/stwcx. in this TU).
static inline uint32_t m_atomic_fetch_add32(Cpu *c, uint32_t a, uint32_t delta) {
#ifdef GAME_HOT_HLE_STANDALONE
    uint32_t old = m_ld32(c->mem, a);
    m_st32(c->mem, a, old + delta);
    return old;
#else
    uint32_t old;
    do {
        old = (uint32_t)ldx32(c, (uint64_t)a);
    } while (stx32(c, (uint64_t)a, (uint64_t)(old + delta)) != 0u);
    return old;
#endif
}

// Fast guest call preserving caller's LR (c->x[30]) while setting the exact AArch64 return address.
ACNH_ALWAYS_INLINE void mdl_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

// ============================================================================
// Unified tbl2[0..3] helper (0x02b30310, 0x02b30720, 0x02b30b60, 0x02b30fc0)
//   has_bit5_hook    = 0 for tbl2[0]/tbl2[2], 1 for tbl2[1]/tbl2[3] (calls 0x02b34f80 when mask&0x20)
//   has_vtable60_cull = 0 for tbl2[0]/tbl2[1], 1 for tbl2[2]/tbl2[3] (calls shape->vtable[+0x60])
// ============================================================================

static ACNH_HOT void hle_tbl2_unified(Cpu *c, uint32_t this_p, uint32_t entry_va,
                                      uint32_t scene_p, uint32_t core_id,
                                      int has_bit5_hook, int has_vtable60_cull) {
    uint8_t *m = c->mem;

    uint32_t view_va = m_ldp32(m, entry_va + 0x20u);
    if (view_va == 0u) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x20ull);
    c->sp = (uint64_t)sp_va;

    const float    k_1e_4     = m_ldf32(m, 0x039d5b54u); // 0x38d1b717 (~1e-4f)
    const uint32_t scene_15f8 = scene_p + 0x15f8u;
    uint16_t       n_shapes   = m_ld16(m, this_p + 0xb6u);

    do {
        if (n_shapes != 0u) {
            uint16_t view_idx      = m_ld16(m, view_va + 0u);
            uint32_t entry_mask_0c = m_ld32(m, entry_va + 0x0cu);
            uint32_t bit_af        = 1u << m_ld8(m, this_p + 0xafu);
            uint32_t pass_cond     = has_vtable60_cull
                                   ? (bit_af & entry_mask_0c)
                                   : ((bit_af | 8u) & entry_mask_0c);
            uint32_t view_slot_p   = m_ldp32(m, this_p + 0x48u) + (uint32_t)view_idx * 0x58u;
            uint32_t q294_cnt_va   = view_va + 0x294u;

            uint32_t si = 0u;
            do {
                uint32_t vtbl_this  = m_ldp32(m, this_p + 0u);
                uint32_t shapes_arr = m_ldp32(m, this_p + 8u);
                uint32_t shape      = m_ldp32(m, shapes_arr + (si << 3));
                uint32_t shape_10   = m_ld32(m, shape + 0x10u);
                uint16_t shape_16   = m_ld16(m, shape + 0x16u);
                uint32_t flags_arr  = m_ldp32(m, this_p + 0x40u);

                c->x[0] = (uint64_t)this_p;
                mdl_call(c, m_ld64(m, vtbl_this + 0x218u), 0x02b303c8ull);
                uint32_t w0_218 = (uint32_t)c->x[0];

                uint32_t slot_arr       = m_ldp32(m, view_slot_p);
                uint16_t shape_14       = m_ld16(m, shape + 0x14u);
                uint32_t draw_item_base = slot_arr + (uint32_t)shape_14 * 0x48u;
                int32_t  flag_idx       = (int32_t)(w0_218 * (uint32_t)shape_16 + (uint32_t)view_idx);
                uint32_t flag_ent       = flags_arr + (uint32_t)((int64_t)flag_idx * 0xcLL);

                float    base_dist     = m_ldf32(m, entry_va + 0u);
                float    sort_key      = ((float)(int32_t)si * k_1e_4) + base_dist;
                uint32_t sort_key_bits = f32_to_u32(sort_key);
                if (has_vtable60_cull) {
                    m_st32(m, sp_va + 4u, sort_key_bits);
                }

                // ---- Pass A: Depth / Shadow / Aux queue (view + 0x288 / counter view + 0x294) ----
                uint8_t b4 = m_ld8(m, flag_ent + 4u);
                if (b4 != 0u) {
                    uint32_t mask_a = (uint32_t)m_ld8(m, entry_va + 8u) & (uint32_t)b4;
                    if (has_bit5_hook) {
                        m_st32(m, sp_va + 0u, mask_a);
                        if ((mask_a & 0x20u) != 0u) {
                            c->x[0] = (uint64_t)view_idx;
                            c->x[1] = (uint64_t)shape;
                            c->x[2] = (uint64_t)scene_15f8;
                            c->x[3] = (uint64_t)(sp_va + 0u);
                            c->x[4] = (uint64_t)core_id;
                            mdl_call(c, 0x02b34f80ull, 0x02b3085cull);
                            mask_a = (uint32_t)c->x[0];
                            m_st32(m, sp_va + 0u, mask_a);
                        }
                    }
                    if (mask_a != 0u) {
                        uint32_t item_a = draw_item_base + 0x18u;
                        uint32_t e18    = m_ld32(m, entry_va + 0x18u);
                        m_st64(m, item_a + 0x00u, (uint64_t)shape);
                        m_st32(m, item_a + 0x08u, mask_a);
                        m_st16(m, item_a + 0x16u, 0xffffu);
                        m_st8(m,  item_a + 0x14u, m_ld8(m, shape + 0x18u));

                        uint32_t svt = m_ldp32(m, shape);
                        c->x[0] = (uint64_t)shape;
                        mdl_call(c, m_ld64(m, svt + 0x18u), 0x02b30458ull);
                        uint32_t w0_18 = (uint32_t)c->x[0];

                        m_st8(m,  item_a + 0x15u, (uint8_t)((w0_18 << 2) | (e18 << 4)));
                        m_st32(m, item_a + 0x0cu, shape_10);
                        m_st32(m, item_a + 0x10u, sort_key_bits);

                        uint32_t q_arr = m_ldp32(m, view_va + 0x288u);
                        int32_t  slot  = (int32_t)m_atomic_fetch_add32(c, q294_cnt_va, 1u);
                        m_st64(m, q_arr + (uint32_t)((int64_t)slot << 3), (uint64_t)item_a);
                    }
                }

                // ---- Pass B: Main / Secondary / Special draw queues ----
                uint16_t f0    = m_ld16(m, flag_ent + 0u);
                uint32_t q_idx = ((f0 & 8u) == 0u) ? 1u : 0u;

                if ((f0 & 5u) != 0u) {
                    int do_enqueue = 1;
                    if (has_vtable60_cull) {
                        uint32_t view_cur = m_ldp32(m, entry_va + 0x20u);
                        uint8_t  af_byte  = m_ld8(m, this_p + 0xafu);
                        uint32_t vt_ent   = view_cur + ((uint32_t)af_byte << 3);
                        uint32_t svt      = m_ldp32(m, shape);

                        c->x[0] = (uint64_t)shape;
                        c->x[1] = (uint64_t)view_idx;
                        c->x[2] = (uint64_t)af_byte;
                        c->x[3] = (uint64_t)m_ld32(m, entry_va + 0x18u);
                        c->x[4] = m_ld64(m, vt_ent + 0x18u);
                        c->x[5] = m_ld64(m, vt_ent + 0xf8u);
                        c->x[6] = (uint64_t)(sp_va + 4u);
                        c->x[7] = m_ld64(m, scene_p + 0x5618u);
                        mdl_call(c, m_ld64(m, svt + 0x60u), 0x02b30d50ull);

                        sort_key_bits = m_ld32(m, sp_va + 4u);
                        if ((entry_mask_0c & 8u) == 0u) {
                            uint32_t cond_bit = (pass_cond != 0u) ? 1u : 0u;
                            if ((cond_bit & (uint32_t)c->x[0]) == 0u) {
                                do_enqueue = 0;
                            }
                        }
                        if (do_enqueue) {
                            f0 = m_ld16(m, flag_ent + 0u);
                        }
                    } else {
                        if (pass_cond == 0u) {
                            do_enqueue = 0;
                        }
                    }

                    if (do_enqueue) {
                        uint32_t mask_b = m_ld32(m, flag_ent + 8u) & m_ld32(m, entry_va + 0x1cu);

                        // Sub-pass B1: main queue (view + q_idx*0x40 + 0x208 / 0x214)
                        if ((f0 & 1u) != 0u) {
                            uint32_t e14     = m_ld32(m, entry_va + 0x14u);
                            uint32_t e18     = m_ld32(m, entry_va + 0x18u);
                            uint32_t item_b1 = draw_item_base;
                            m_st64(m, item_b1 + 0x00u, (uint64_t)shape);
                            m_st32(m, item_b1 + 0x08u, mask_b);
                            m_st16(m, item_b1 + 0x16u, 0xffffu);
                            m_st8(m,  item_b1 + 0x14u, m_ld8(m, shape + 0x18u));

                            uint32_t svt = m_ldp32(m, shape);
                            c->x[0] = (uint64_t)shape;
                            mdl_call(c, m_ld64(m, svt + 0x18u), 0x02b30528ull);
                            uint32_t w0_18 = (uint32_t)c->x[0];

                            m_st8(m,  item_b1 + 0x15u, (uint8_t)((w0_18 << 2) | (e18 << 4)));
                            m_st32(m, item_b1 + 0x0cu, e14 | shape_10);
                            m_st32(m, item_b1 + 0x10u, sort_key_bits);

                            uint32_t q_hdr = view_va + (q_idx << 6);
                            uint32_t q_arr = m_ldp32(m, q_hdr + 0x208u);
                            int32_t  slot  = (int32_t)m_atomic_fetch_add32(c, q_hdr + 0x214u, 1u);
                            m_st64(m, q_arr + (uint32_t)((int64_t)slot << 3), (uint64_t)item_b1);

                            f0 = m_ld16(m, flag_ent + 0u);
                        }

                        // Sub-pass B2: secondary queue (view_cur + q_idx*0x40 + 0x350 / 0x35c)
                        if ((f0 & 4u) != 0u || m_ld8(m, entry_va + 0x28u) != 0u) {
                            uint16_t s16     = m_ld16(m, shape + 0x16u);
                            uint32_t m50     = m_ld32(m, m_ldp32(m, this_p + 0x50u) + (uint32_t)s16 * 0xcu);
                            uint32_t mask_b2 = ((m50 & 0x400000u) == 0u)
                                             ? (mask_b | 0x20000000u)
                                             : ((mask_b & 0xdfffffffu) | 0x200000u);
                            uint32_t e14     = m_ld32(m, entry_va + 0x14u);
                            uint32_t e18     = m_ld32(m, entry_va + 0x18u);
                            uint32_t item_b2 = draw_item_base + 0x30u;

                            m_st64(m, item_b2 + 0x00u, (uint64_t)shape);
                            m_st32(m, item_b2 + 0x08u, mask_b2);
                            m_st16(m, item_b2 + 0x16u, 0xffffu);
                            m_st8(m,  item_b2 + 0x14u, m_ld8(m, shape + 0x18u));

                            uint32_t svt = m_ldp32(m, shape);
                            c->x[0] = (uint64_t)shape;
                            mdl_call(c, m_ld64(m, svt + 0x18u), 0x02b305f4ull);
                            uint32_t w0_18 = (uint32_t)c->x[0];

                            m_st8(m,  item_b2 + 0x15u, (uint8_t)((w0_18 << 2) | (e18 << 4)));
                            m_st32(m, item_b2 + 0x0cu, e14 | shape_10);
                            m_st32(m, item_b2 + 0x10u, sort_key_bits);

                            uint32_t view_cur = m_ldp32(m, entry_va + 0x20u);
                            uint32_t q_hdr    = view_cur + (q_idx << 6);
                            uint32_t q_arr    = m_ldp32(m, q_hdr + 0x350u);
                            int32_t  slot     = (int32_t)m_atomic_fetch_add32(c, q_hdr + 0x35cu, 1u);
                            m_st64(m, q_arr + (uint32_t)((int64_t)slot << 3), (uint64_t)item_b2);
                        }
                    }
                } else if ((f0 & 2u) != 0u) {
                    // Branch 2: special queue (view + (bit3 ? 0xc0 : 0x100) + 0x208 / 0x214)
                    uint32_t item_b3 = draw_item_base;
                    m_st64(m, item_b3 + 0x00u, (uint64_t)shape);
                    m_st32(m, item_b3 + 0x08u, 0x20000000u);
                    m_st16(m, item_b3 + 0x16u, 0xffffu);
                    m_st8(m,  item_b3 + 0x14u, m_ld8(m, shape + 0x18u));

                    uint32_t svt = m_ldp32(m, shape);
                    c->x[0] = (uint64_t)shape;
                    mdl_call(c, m_ld64(m, svt + 0x18u), 0x02b30674ull);
                    uint32_t w0_18 = (uint32_t)c->x[0];

                    m_st8(m,  item_b3 + 0x15u, (uint8_t)(w0_18 << 2));
                    m_st32(m, item_b3 + 0x0cu, shape_10);
                    m_st32(m, item_b3 + 0x10u, 0u);

                    uint32_t off   = ((f0 & 8u) != 0u) ? 0xc0u : 0x100u;
                    uint32_t q_hdr = view_va + off;
                    uint32_t q_arr = m_ldp32(m, q_hdr + 0x208u);
                    int32_t  slot  = (int32_t)m_atomic_fetch_add32(c, q_hdr + 0x214u, 1u);
                    m_st64(m, q_arr + (uint32_t)((int64_t)slot << 3), (uint64_t)item_b3);
                }

                n_shapes = m_ld16(m, this_p + 0xb6u);
                si++;
            } while (si < (uint32_t)n_shapes);
        }

        entry_va += 0x30u;
        view_va   = m_ldp32(m, entry_va + 0x20u);
    } while (view_va != 0u);

    c->sp = saved_sp;
}

ACNH_HOT void hle_game_02b30310(Cpu *c) {
    hle_tbl2_unified(c, (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2], (uint32_t)c->x[3], 0, 0);
}

ACNH_HOT void hle_game_02b30720(Cpu *c) {
    hle_tbl2_unified(c, (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2], (uint32_t)c->x[3], 1, 0);
}

ACNH_HOT void hle_game_02b30b60(Cpu *c) {
    hle_tbl2_unified(c, (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2], (uint32_t)c->x[3], 0, 1);
}

ACNH_HOT void hle_game_02b30fc0(Cpu *c) {
    hle_tbl2_unified(c, (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2], (uint32_t)c->x[3], 1, 1);
}

// ============================================================================
// 1. 0x02b31460: gsys::ModelUnit::calc (362 insns -> compact loop + direct tbl2[0..3])
// ============================================================================

ACNH_HOT void hle_game_02b31460(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x22 = (uint32_t)c->x[0];
    if (m_ld32(m, x22 + 0xa4u) == 0u) return;

    uint32_t w1  = (uint32_t)c->x[1];
    uint32_t x21 = (uint32_t)c->x[2];
    uint32_t w19 = (uint32_t)c->x[3];
    uint32_t x20 = (uint32_t)c->x[4];
    uint32_t x26 = (uint32_t)c->x[5];
    uint32_t w23 = (uint32_t)c->x[6];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x6c0ull);
    c->sp = (uint64_t)sp_va;

    // 1. Optional pre-calc callback at *(x22 + 0x80) when bit 2 of [x22 + 0xae] is set
    if ((m_ld8(m, x22 + 0xaeu) & 4u) != 0u) {
        uint32_t cb_obj = x22 + 0x80u;
        uint32_t vt     = m_ldp32(m, cb_obj);
        c->x[0] = (uint64_t)cb_obj;
        mdl_call(c, m_ld64(m, vt + 0x10u), 0x02b314c4ull);
        if ((c->x[0] & 1ull) != 0ull) {
            m_st32(m, sp_va + 0x18u, 0u);
            m_st64(m, sp_va + 0x20u, (uint64_t)x22);
            m_st64(m, sp_va + 0x28u, 0ull);
            m_st64(m, sp_va + 0x30u, 0ull);
            m_st32(m, sp_va + 0x38u, 0xffffffffu);
            uint32_t vt2 = m_ldp32(m, x22 + 0x80u);
            c->x[0] = (uint64_t)cb_obj;
            c->x[1] = (uint64_t)(sp_va + 0x18u);
            mdl_call(c, m_ld64(m, vt2), 0x02b314f0ull);
        }
    }

    uint32_t w25 = m_ld32(m, x22 + 0xa4u) & m_ld32(m, x20 + 0x55f4u);
    uint32_t w24 = (uint32_t)m_ld16(m, x22 + 0xacu) & w1;

    // 2. Optional intrusive updater list x26
    if (x26 != 0u && (int32_t)m_ld32(m, x26 + 0x10u) >= 1) {
        uint32_t first = m_ldp32(m, x26 + 8u);
        if (first != x26) {
            uint32_t s8_bits  = m_ld32(m, x20 + 0x51d8u);
            int32_t  node_off = (int32_t)m_ld32(m, x26 + 0x14u);
            uint32_t end_obj  = (uint32_t)((int32_t)x26 - node_off);
            uint32_t cur_obj  = (uint32_t)((int32_t)first - node_off);
            do {
                uint32_t vt = m_ldp32(m, cur_obj);
                c->x[0] = (uint64_t)cur_obj;
                c->x[1] = (uint64_t)x22;
                c->x[2] = (uint64_t)w25;
                v_set32(&c->v[0], s8_bits);
                mdl_call(c, m_ld64(m, vt), 0x02b3155cull);

                uint32_t next_node = m_ldp32(m, (uint32_t)((int32_t)cur_obj + node_off) + 8u);
                cur_obj = (uint32_t)((int32_t)next_node - node_off);
            } while (cur_obj != end_obj);
        }
    }

    // 3. Optional dirty-refresh call 0x02b2bd00 when bit 0 of [x22 + 0xae] is set
    if ((m_ld8(m, x22 + 0xaeu) & 1u) != 0u) {
        c->x[0] = (uint64_t)x22;
        mdl_call(c, 0x02b2bd00ull, 0x02b31580ull);
        m_st8(m, x22 + 0xaeu, (uint8_t)(m_ld8(m, x22 + 0xaeu) & 0xfeu));
    }

    // 4. Virtual hook vtable[+0x290]
    {
        uint32_t vt    = m_ldp32(m, x22);
        uint64_t fn290 = m_ld64(m, vt + 0x290u);
        if (fn290 != 0x010019c0ull) {
            c->x[0] = (uint64_t)x22;
            c->x[1] = (uint64_t)x20;
            c->x[2] = (uint64_t)w24;
            c->x[3] = (uint64_t)w25;
            c->x[4] = (uint64_t)x21;
            c->x[5] = (uint64_t)w19;
            mdl_call(c, fn290, 0x02b315b8ull);
        }
    }

    // 5. Clear *(uint16_t*)(*(x22 + 0x18) + 0xa) if non-null
    {
        uint32_t p18 = m_ldp32(m, x22 + 0x18u);
        if (p18 != 0u) {
            m_st16(m, p18 + 0xau, 0u);
        }
    }

    // 6. Initialize 33 ViewEntry stack slots (replaces ~150 unrolled ARM64 zero-stores!)
    for (uint32_t i = 0u; i < 33u; i++) {
        uint32_t e = sp_va + 0x18u + i * 0x30u;
        m_st8(m,  e + 0x08u, 0u);
        m_st64(m, e + 0x0cu, 0ull);
        m_st32(m, e + 0x1cu, 0u);
    }

    // 7. Build 4 flag bytes at sp+0x10..0x13 and dispatch tbl1[0..15]
    uint32_t w26 = w24 & 2u;
    uint32_t f11 = w26 >> 1;
    uint32_t f10 = 0u;
    if ((w24 & 8u) != 0u && w26 != 0u) {
        f10 = (m_ld64(m, x22 + 0x10u) == 0ull) ? 1u : 0u;
    }
    uint32_t f12 = (w26 != 0u) ? (uint32_t)m_ld8(m, x21 + 0x3d0u) : 0u;
    uint32_t f13 = w24 & 1u;

    m_st8(m, sp_va + 0x10u, (uint8_t)f10);
    m_st8(m, sp_va + 0x11u, (uint8_t)f11);
    m_st8(m, sp_va + 0x12u, (uint8_t)f12);
    m_st8(m, sp_va + 0x13u, (uint8_t)f13);

    uint32_t tbl1_idx = f13 | ((f12 != 0u ? 1u : 0u) << 1) | (f11 << 2) | (f10 << 3);
    {
        uint32_t tbl1  = m_ldp32(m, 0x0431ade0u);
        uint32_t ent1  = tbl1 + (tbl1_idx << 4);
        uint64_t fn1   = m_ld64(m, ent1 + 0u);
        int64_t  adj1  = (int64_t)m_ld64(m, ent1 + 8u);
        uint64_t this1 = (uint64_t)((int64_t)(uint64_t)x22 + (adj1 >> 1));

        m_st64(m, sp_va, (uint64_t)(sp_va + 0x10u));
        c->x[0] = this1;
        c->x[1] = (uint64_t)x21;
        c->x[2] = (uint64_t)w19;
        c->x[3] = (uint64_t)(sp_va + 0x18u);
        c->x[4] = (uint64_t)x20;
        c->x[5] = (uint64_t)w25;
        c->x[6] = (uint64_t)w24;
        c->x[7] = (uint64_t)w23;
        mdl_call(c, fn1, 0x02b31860ull);
    }
    uint32_t w25_res = (uint32_t)c->x[0];

    // 8. Post-tbl1 visibility / LOD / custom hooks (inlined 0x02b1b130)
    uint32_t w26_res = 0u;
    if ((m_ld8(m, x22 + 0xbau) & 0x10u) != 0u) {
        uint32_t sub_46f8 = x20 + 0x46f8u;
        if (m_ld64(m, sub_46f8 + 0x418u) != 0ull) {
            uint32_t sub_p8 = m_ldp32(m, sub_46f8 + 8u);
            if (m_ld8(m, sub_p8 + 0x530u) != 0u) {
                c->x[0] = m_ld64(m, x20 + 0x4b10u);
                c->x[1] = (uint64_t)x22;
                c->x[2] = (w26 != 0u) ? 1ull : 0ull;
                mdl_call(c, 0x02b20340ull, 0x02b31890ull);
                w26_res = (uint32_t)c->x[0];
            }
        }
    }
    if (m_ld16(m, x22 + 0xb8u) != 0u) {
        uint32_t p78 = m_ldp32(m, x22 + 0x78u);
        if (p78 != 0u) {
            uint32_t vt78 = m_ldp32(m, p78);
            c->x[0] = (uint64_t)p78;
            c->x[1] = (uint64_t)x22;
            mdl_call(c, m_ld64(m, vt78), 0x02b318b4ull);
            w26_res |= (uint32_t)c->x[0];
        }
    }
    m_st32(m, x22 + 0xa8u, w25_res);

    // 9. Draw-queue submission (direct unified tbl2[0..3] + atomic queue push)
    if (w25_res != 0u) {
        m_st32(m, x22 + 0xa0u, m_ld32(m, x20 + 0x57b0u));

        uint8_t  b10      = m_ld8(m, sp_va + 0x10u);
        uint8_t  b11      = m_ld8(m, sp_va + 0x11u);
        uint8_t  b12      = m_ld8(m, sp_va + 0x12u);
        uint32_t tbl2_idx = (b10 != 0u && b11 != 0u)
                          ? ((uint32_t)b12 | 2u)
                          : ((w24 >> 4) & 2u);

        uint32_t tbl2  = m_ldp32(m, 0x0431ade8u);
        uint32_t ent2  = tbl2 + (tbl2_idx << 4);
        uint64_t fn2   = m_ld64(m, ent2 + 0u);
        int64_t  adj2  = (int64_t)m_ld64(m, ent2 + 8u);
        uint32_t this2 = (uint32_t)((int64_t)(uint64_t)x22 + (adj2 >> 1));

        switch (fn2) {
            case 0x02b30310ull:
                hle_tbl2_unified(c, this2, sp_va + 0x18u, x20, w23, 0, 0);
                break;
            case 0x02b30720ull:
                hle_tbl2_unified(c, this2, sp_va + 0x18u, x20, w23, 1, 0);
                break;
            case 0x02b30b60ull:
                hle_tbl2_unified(c, this2, sp_va + 0x18u, x20, w23, 0, 1);
                break;
            case 0x02b30fc0ull:
                hle_tbl2_unified(c, this2, sp_va + 0x18u, x20, w23, 1, 1);
                break;
            default:
                c->x[0] = (uint64_t)this2;
                c->x[1] = (uint64_t)(sp_va + 0x18u);
                c->x[2] = (uint64_t)x20;
                c->x[3] = (uint64_t)w23;
                mdl_call(c, fn2, 0x02b3192cull);
                break;
        }

        // Post-tbl2 atomic push to *(x20 + 0x5610) (inlined 0x02b35ab0)
        uint32_t p18_2 = m_ldp32(m, x22 + 0x18u);
        if (p18_2 != 0u && m_ld16(m, p18_2 + 0xau) != 0u) {
            uint32_t q5610 = m_ldp32(m, x20 + 0x5610u);
            uint32_t p10   = m_ldp32(m, x22 + 0x10u);
            if (p10 == 0u) {
                int32_t  slot  = (int32_t)m_atomic_fetch_add32(c, q5610 + 8u, 1u);
                uint32_t q_arr = m_ldp32(m, q5610 + 0x10u);
                m_st64(m, q_arr + (uint32_t)((int64_t)slot << 3), (uint64_t)p18_2);
            } else {
                uint32_t sub_arr = m_ldp32(m, p10 + 0x10u);
                int32_t  n_sub   = (int32_t)m_ld32(m, p10 + 0x1cu);
                if (n_sub >= 1) {
                    for (uint32_t i = 0u; i < (uint32_t)n_sub; i++) {
                        uint32_t sub = m_ldp32(m, sub_arr + (i << 3));
                        if (m_ld16(m, sub + 0x2au) != 0u) {
                            int32_t  slot  = (int32_t)m_atomic_fetch_add32(c, q5610 + 8u, 1u);
                            uint32_t q_arr = m_ldp32(m, q5610 + 0x10u);
                            m_st64(m, q_arr + (uint32_t)((int64_t)slot << 3), (uint64_t)(sub + 0x20u));
                        }
                    }
                }
            }
        }
    } else if ((w26_res & 1u) == 0u) {
        c->sp = saved_sp;
        return;
    }

    // 10. Virtual hook vtable[+0x298]
    {
        uint32_t vt    = m_ldp32(m, x22);
        uint64_t fn298 = m_ld64(m, vt + 0x298u);
        if (fn298 != 0x010019c0ull) {
            c->x[0] = (uint64_t)x22;
            c->x[1] = (uint64_t)x20;
            c->x[2] = (uint64_t)x21;
            c->x[3] = (uint64_t)w19;
            mdl_call(c, fn298, 0x02b319e4ull);
        }
    }

    c->sp = saved_sp;
}

// ============================================================================
// 6. 0x02ad78f0: gsys::ModelUnit 4x4->3x4 bone matrix transpose (17 insns pure leaf)
//    12 raw host-endian 32-bit lane copies (zero endian swaps, zero NEON emulation).
// ============================================================================

ACNH_HOT void hle_game_02ad78f0_t12(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t dst = (uint32_t)c->x[1];
    int32_t  w2  = (int32_t)(uint32_t)c->x[2];

    uint32_t base = m_ldp32(m, m_ldp32(m, x0 + 0x110u) + 0x20u);
    uint32_t src  = base + (uint32_t)((int64_t)w2 << 6);

    // Load all 12 lanes first so dst overlapping src remains 100% bit-exact.
    uint32_t c0r0 = m_ldraw32(m, src + 0x00u), c0r1 = m_ldraw32(m, src + 0x04u), c0r2 = m_ldraw32(m, src + 0x08u);
    uint32_t c1r0 = m_ldraw32(m, src + 0x10u), c1r1 = m_ldraw32(m, src + 0x14u), c1r2 = m_ldraw32(m, src + 0x18u);
    uint32_t c2r0 = m_ldraw32(m, src + 0x20u), c2r1 = m_ldraw32(m, src + 0x24u), c2r2 = m_ldraw32(m, src + 0x28u);
    uint32_t c3r0 = m_ldraw32(m, src + 0x30u), c3r1 = m_ldraw32(m, src + 0x34u), c3r2 = m_ldraw32(m, src + 0x38u);

    m_straw32(m, dst + 0x00u, c0r0); m_straw32(m, dst + 0x04u, c1r0);
    m_straw32(m, dst + 0x08u, c2r0); m_straw32(m, dst + 0x0cu, c3r0);
    m_straw32(m, dst + 0x10u, c0r1); m_straw32(m, dst + 0x14u, c1r1);
    m_straw32(m, dst + 0x18u, c2r1); m_straw32(m, dst + 0x1cu, c3r1);
    m_straw32(m, dst + 0x20u, c0r2); m_straw32(m, dst + 0x24u, c1r2);
    m_straw32(m, dst + 0x28u, c2r2); m_straw32(m, dst + 0x2cu, c3r2);
}

// ============================================================================
// 7. 0x02ab7f90: gsys::Model::calc (17 insns)
//    Dispatches vtable[+0x260] over [x0 + 0x40] entries, skipping 0x010019c0 no-ops.
// ============================================================================

ACNH_HOT void hle_game_02ab7f90(Cpu *c) {
    const uint8_t *m   = c->mem;
    uint32_t       x0  = (uint32_t)c->x[0];
    uint32_t       cnt = m_ld32(m, x0 + 0x40u);
    if (cnt == 0u) return;

    uint32_t arr = m_ldp32(m, x0 + 0x48u);
    for (uint32_t i = 0u; i < cnt; i++) {
        uint32_t slot = m_ldp32(m, arr + (i << 3));
        uint32_t obj  = m_ldp32(m, slot);
        uint32_t vtbl = m_ldp32(m, obj);
        uint64_t fn   = m_ld64(m, vtbl + 0x260u);
        if (fn != 0x010019c0ull) {
            c->x[0] = (uint64_t)obj;
            mdl_call(c, fn, 0x02ab7fc0ull);
        }
    }
}

// ============================================================================
// Registration table
// ============================================================================

static const GameHotHleEntry g_game_hot_hle_t12_mdl_table[] = {
    { 0x02b31460u, hle_game_02b31460, "game_02b31460" }, // gsys::ModelUnit::calc (direct unified tbl2[0..3])
    { 0x02b30310u, hle_game_02b30310, "game_02b30310" }, // gsys::ModelUnit tbl2[0]
    { 0x02b30720u, hle_game_02b30720, "game_02b30720" }, // gsys::ModelUnit tbl2[1] (+ bit-5 hook)
    { 0x02b30b60u, hle_game_02b30b60, "game_02b30b60" }, // gsys::ModelUnit tbl2[2] (+ vtable[+0x60] cull)
    { 0x02b30fc0u, hle_game_02b30fc0, "game_02b30fc0" }, // gsys::ModelUnit tbl2[3] (+ bit-5 hook + cull)
    { 0x02ad78f0u, hle_game_02ad78f0_t12, "game_02ad78f0" }, // gsys::ModelUnit 4x4->3x4 bone matrix transpose
    { 0x02ab7f90u, hle_game_02ab7f90, "game_02ab7f90" }, // gsys::Model::calc (skip 0x010019c0 no-ops)
};

const GameHotHleEntry *game_hot_hle_t12_mdl_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t12_mdl_table) / sizeof(g_game_hot_hle_t12_mdl_table[0]));
    }
    return g_game_hot_hle_t12_mdl_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t12_mdl_register(void) {
    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t12_mdl_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
