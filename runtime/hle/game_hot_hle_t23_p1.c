// Native C HLE implementations of Tier-23 ACNH v1.0.0 DAY1_FREE_ROAM
// Actor-Component Dispatch Wrappers & Phase-1 Workhorse Callees:
//
// Cluster A — Actor Component Dispatch Wrappers (p23 + grp, 12-13% incl):
//   1. 0x010317f0: ClothComponent::calcCloth (149 insns)
//      - Eliminates 2x ldarb atomic barriers, skips 1-insn no-op 0x01040040,
//        fast-paths RTTI (0x010582a0 / 0x01dd28f0), preserves 0x02f5fb80 hook path
//   2. 0x01030fe0: ClothComponent::calcPhase2 (198 insns)
//      - Inlines 0x01032300 (4i), 0x01204b00 (10i), 0x01204b30 (15i), 0x01fe8ab0 (31i),
//        0x02968060 (6i), 0x01205ac0 (19i), and direct-calls hle_game_010317f0
//   3. 0x017cbe60: AttachModelComponent::syncTransform (77 insns, 5.0% incl)
//      - Inlines 0x010345a0 (68i, skipping 0x01040040 no-op), exact FMA 3x4 matmul,
//        and inlines 0x02ab78e0 (43i)
//   4. 0x01044020: ModelComponent::calcPhase2 (13 insns, 5.0% incl)
//      - Fast-paths vtable[+0x1b8] == 0x01044c70 (35i, 13/13 vtables),
//        vtable[+0x1c0] == 0x017cbe60 / 0x010595e0 (preserving 0x01044d00 perf hook),
//        direct-calls hle_game_02ab7f90 (gsys::Model::calc), and fast-paths
//        vtable[+0x1d0] == 0x010455a0 (hle_game_010455a0, 11/13) / 0x01059310 (2/13)
//
// Cluster B — Phase-1 Serial Workhorse Callees (p1 = 9.22 ms in DAY1_FREE_ROAM):
//   5. 0x017bde90: ActorBase::calcPhase1Common (224 insns, called by 0x01bec1f0 & 0x01da93c0)
//      - Eliminates 5x ldarb lazy-init barriers, inlines 0x017be210 (70i x2),
//        0x01fe8ab0 (31i), 0x017d4ff0 (21i), 0x017d3fd0->0x01047040 (16i),
//        0x017f15e0 (13i -> hle_game_0152b280, skips 0x0152b3e0 no-op), 0x017f1470 (5i);
//        direct-calls hle_game_01e6fb50, hle_game_017bccf0, hle_game_017bd740
//   6. 0x01ca4290: ActorArray::findById (22 insns, 0 BLs, pure leaf; called by 0x01bec1f0)
//   7. 0x01da9420: PlayerBase::calcPhase1Sub (107 insns, called by 0x01da93c0)
//      - Inlines 0x01f589b0 (9i), 0x01f589e0 (9i), 0x01804fd0 (31i x3),
//        0x01805050 (9i), and 0x01804f80 (4i)
//   8. 0x01e8be40: PlayerBase::setSlotVec3 (34 insns -> 0 BLs pure leaf; called by 0x01da93c0)
//      - Inlines 0x01da4020 (11i x2)
//   9. 0x018e0fd0: FieldComponent::calcPhase1 (95 insns, 0.26 ms/f in [p1prof])
//      - Direct-calls hle_game_02f06900, inlines 0x01ca4370 (20i) and 0x0119da30 (4i),
//        skips 0x0103fcc0 no-op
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
extern void hle_game_010455a0(Cpu *c);
extern void hle_game_010582a0(Cpu *c);
extern void hle_game_0152b280(Cpu *c);
extern void hle_game_017bccf0(Cpu *c);
extern void hle_game_017bd740(Cpu *c);
extern void hle_game_01dd28f0(Cpu *c);
extern void hle_game_01e6fb50(Cpu *c);
extern void hle_game_02ab7f90(Cpu *c);
extern void hle_game_02f06900(Cpu *c);
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// Forward declarations for cross-references inside this TU
void hle_game_010317f0(Cpu *c);
void hle_game_017cbe60(Cpu *c);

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

ACNH_ALWAYS_INLINE int32_t t23_fcvtzs_f32(float f) {
    uint32_t bits = f32_to_u32(f);
    if ((bits & 0x7fffffffu) > 0x7f800000u) return 0; // NaN
    if (f >= 2147483648.0f) return INT32_MAX;
    if (f <= -2147483648.0f) return INT32_MIN;
    return (int32_t)f;
}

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

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t23_call_rtti(Cpu *c, uint64_t fn, uint64_t ret_lr) {
    if (fn == 0x010582a0ull) {
        hle_game_010582a0(c);
    } else if (fn == 0x01dd28f0ull) {
        hle_game_01dd28f0(c);
    } else {
        t23_call(c, fn, ret_lr);
    }
}
ACNH_ALWAYS_INLINE void t23_call_010317f0(Cpu *c, uint64_t ret_lr) { (void)ret_lr; hle_game_010317f0(c); }
ACNH_ALWAYS_INLINE void t23_call_010455a0(Cpu *c, uint64_t ret_lr) { (void)ret_lr; hle_game_010455a0(c); }
ACNH_ALWAYS_INLINE void t23_call_0152b280(Cpu *c, uint64_t ret_lr) { (void)ret_lr; hle_game_0152b280(c); }
ACNH_ALWAYS_INLINE void t23_call_017bccf0(Cpu *c, uint64_t ret_lr) { (void)ret_lr; hle_game_017bccf0(c); }
ACNH_ALWAYS_INLINE void t23_call_017bd740(Cpu *c, uint64_t ret_lr) { (void)ret_lr; hle_game_017bd740(c); }
ACNH_ALWAYS_INLINE void t23_call_017cbe60(Cpu *c, uint64_t ret_lr) { (void)ret_lr; hle_game_017cbe60(c); }
ACNH_ALWAYS_INLINE void t23_call_01e6fb50(Cpu *c, uint64_t ret_lr) { (void)ret_lr; hle_game_01e6fb50(c); }
ACNH_ALWAYS_INLINE void t23_call_02ab7f90(Cpu *c, uint64_t ret_lr) { (void)ret_lr; hle_game_02ab7f90(c); }
ACNH_ALWAYS_INLINE void t23_call_02f06900(Cpu *c, uint64_t ret_lr) { (void)ret_lr; hle_game_02f06900(c); }
#else
ACNH_ALWAYS_INLINE void t23_call_rtti(Cpu *c, uint64_t fn, uint64_t ret_lr) { t23_call(c, fn, ret_lr); }
ACNH_ALWAYS_INLINE void t23_call_010317f0(Cpu *c, uint64_t ret_lr) { t23_call(c, 0x010317f0ull, ret_lr); }
ACNH_ALWAYS_INLINE void t23_call_010455a0(Cpu *c, uint64_t ret_lr) { t23_call(c, 0x010455a0ull, ret_lr); }
ACNH_ALWAYS_INLINE void t23_call_0152b280(Cpu *c, uint64_t ret_lr) { t23_call(c, 0x0152b280ull, ret_lr); }
ACNH_ALWAYS_INLINE void t23_call_017bccf0(Cpu *c, uint64_t ret_lr) { t23_call(c, 0x017bccf0ull, ret_lr); }
ACNH_ALWAYS_INLINE void t23_call_017bd740(Cpu *c, uint64_t ret_lr) { t23_call(c, 0x017bd740ull, ret_lr); }
ACNH_ALWAYS_INLINE void t23_call_017cbe60(Cpu *c, uint64_t ret_lr) { t23_call(c, 0x017cbe60ull, ret_lr); }
ACNH_ALWAYS_INLINE void t23_call_01e6fb50(Cpu *c, uint64_t ret_lr) { t23_call(c, 0x01e6fb50ull, ret_lr); }
ACNH_ALWAYS_INLINE void t23_call_02ab7f90(Cpu *c, uint64_t ret_lr) { t23_call(c, 0x02ab7f90ull, ret_lr); }
ACNH_ALWAYS_INLINE void t23_call_02f06900(Cpu *c, uint64_t ret_lr) { t23_call(c, 0x02f06900ull, ret_lr); }
#endif

// ============================================================================
// Shared inlined leaf helpers
// ============================================================================

// Inlined 0x01fe8ab0(val) (pure 31-insn leaf): scene flag test
ACNH_ALWAYS_INLINE uint32_t t23_helper_01fe8ab0(const uint8_t *m, uint32_t flag_idx) {
    int32_t scene = (int32_t)(int16_t)m_ld16(m, m_ldp32(m, 0x042d7b20u));
    if (scene == -1) return 0u;
    if (flag_idx > 0x18u) return 0u;
    uint32_t tbl = m_ldp32(m, 0x042ffd10u);
    uint32_t ent = (((uint32_t)scene & 0xffffu) < 0xb4u)
                 ? (uint32_t)((int64_t)tbl + ((int64_t)scene << 2))
                 : tbl;
    int32_t  word_off = ((int32_t)flag_idx >> 5);
    uint32_t bits     = m_ld32(m, (uint32_t)((int64_t)ent + ((int64_t)word_off << 2)));
    return ((bits & (1u << (flag_idx & 31u))) != 0u) ? 1u : 0u;
}

// Inlined 0x01205ac0(s0) (pure 19-insn leaf): piecewise-linear table interp at 0x039ef320
ACNH_ALWAYS_INLINE float t23_helper_01205ac0(const uint8_t *m, float s_in) {
    int32_t idx = t23_fcvtzs_f32(s_in);
    if (idx >= 8) idx = 8;
    if (idx < 0)  idx = 0;
    float v0 = m_ldf32(m, 0x039ef320u + ((uint32_t)idx << 2));
    if (idx <= 7) {
        float v1 = m_ldf32(m, 0x039ef320u + (((uint32_t)idx + 1u) << 2));
        float frac = s_in - (float)idx;
        float diff = v1 - v0;
        return v0 + (frac * diff);
    }
    return v0;
}

// ============================================================================
// 1. 0x010317f0: ClothComponent::calcCloth (149 insns)
// ============================================================================
ACNH_HOT void hle_game_010317f0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint32_t cloth = m_ldp32(m, x19 + 0x288u);
    if (cloth == 0u) {
        m_st16(m, x19 + 0x33bu, 0u);
        return;
    }
    uint32_t actor_owner = m_ldp32(m, x19 + 0x48u);
    if (actor_owner == 0u) {
        m_st16(m, x19 + 0x33bu, 0u);
        return;
    }
    uint32_t x23 = m_ldp32(m, actor_owner + 0x60u);
    if (x23 == 0u) {
        m_st16(m, x19 + 0x33bu, 0u);
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x90ull);
    c->sp = (uint64_t)sp;

    uint32_t w24_idx = (m_ld8(m, x19 + 0x33bu) == 0u) ? 1u : 0u;
    uint32_t w9_id   = m_ld32(m, x19 + 0x2f8u);

    uint64_t x21_arg2 = 0ull;
    uint64_t x20_arg3 = 0ull;

    if (w9_id != 0u) {
        m_st32(m, sp + 0x28u, m_ld32(m, actor_owner + 0x230u));
        c->x[0] = (uint64_t)(sp + 0x10u);
        c->x[1] = (uint64_t)(x19 + 0x2f8u);
        c->x[2] = (uint64_t)(sp + 0x28u);
        c->x[3] = 0ull;
        t23_call(c, 0x0103fef0ull, 0x01031868ull);

        uint32_t target_actor = m_ldp32(m, sp + 0x10u);
        if (target_actor != 0u) {
            uint32_t guard1 = m_ldp32(m, 0x042d1610u);
            if ((m_ld8(m, guard1) & 1u) == 0u) {
                c->x[0] = (uint64_t)guard1;
                t23_call(c, 0x0320e3e0ull, 0x01031a18ull);
                if ((uint32_t)c->x[0] != 0u) {
                    uint64_t ti_v = m_ld64(m, 0x042d0520u) + 0x10ull;
                    m_st64(m, m_ldp32(m, 0x042d1618u), ti_v);
                    c->x[0] = (uint64_t)guard1;
                    t23_call(c, 0x0320e3f0ull, 0x01031a40ull);
                }
            }

            uint32_t vt1 = m_ldp32(m, target_actor);
            uint64_t fn1 = m_ld64(m, vt1 + 0x20u);
            c->x[0] = (uint64_t)target_actor;
            c->x[1] = m_ld64(m, 0x042d1618u);
            t23_call_rtti(c, fn1, 0x01031898ull);
            if (((uint32_t)c->x[0] & 1u) == 0u) {
                m_st8(m, sp + 0x1au, 0u);
            }

            uint32_t actor = m_ldp32(m, sp + 0x10u);
            if (actor != 0u && m_ld8(m, sp + 0x18u) != 0u && m_ld8(m, sp + 0x1au) != 0u) {
                uint32_t node = m_ldp32(m, actor + 0xb0u);
                uint32_t head = actor + 0xa8u;
                if (node != head) {
                    uint32_t guard2   = m_ldp32(m, 0x042d1a48u);
                    int32_t  off_bc   = (int32_t)m_ld32(m, actor + 0xbcu);
                    uint64_t ti2_val  = m_ld64(m, 0x042d15f0u) + 0x10ull;
                    uint32_t ti2_slot = m_ldp32(m, 0x042d1a50u);
                    uint32_t end_obj  = (uint32_t)((int32_t)head - off_bc);
                    uint32_t cur      = (uint32_t)((int32_t)node - off_bc);
                    do {
                        if ((m_ld8(m, guard2) & 1u) == 0u) {
                            c->x[0] = (uint64_t)guard2;
                            t23_call(c, 0x0320e3e0ull, 0x0103193cull);
                            if ((uint32_t)c->x[0] != 0u) {
                                m_st64(m, ti2_slot, ti2_val);
                                c->x[0] = (uint64_t)guard2;
                                t23_call(c, 0x0320e3f0ull, 0x01031950ull);
                            }
                        }
                        uint32_t cur_vt = m_ldp32(m, cur);
                        uint64_t cur_fn = m_ld64(m, cur_vt + 0x10u);
                        c->x[0] = (uint64_t)cur;
                        c->x[1] = (uint64_t)ti2_slot;
                        t23_call_rtti(c, cur_fn, 0x01031914ull);
                        if (cur != 0u && ((uint32_t)c->x[0] & 1u) != 0u) {
                            x20_arg3 = m_ld64(m, cur + 0x288u);
                            break;
                        }
                        uint32_t next_node = m_ldp32(m, (uint32_t)((int32_t)cur + off_bc) + 8u);
                        cur = (uint32_t)((int32_t)next_node - off_bc);
                    } while (cur != end_obj);
                }

                uint32_t actor2 = m_ldp32(m, sp + 0x10u);
                uint32_t comp60 = m_ldp32(m, actor2 + 0x60u);
                uint32_t c_vt   = m_ldp32(m, comp60);
                uint64_t c_fn   = m_ld64(m, c_vt + 0x160u);
                x21_arg2 = (uint64_t)(x19 + 0x2fcu);
                c->x[0] = (uint64_t)comp60;
                c->x[1] = x21_arg2;
                t23_call(c, c_fn, 0x0103199cull);
            }
        }
        // 0x01040040 is 1-insn `ret` no-op (skipped)
    }

    float    dt    = m_ldf32(m, 0x039d4f80u + (w24_idx << 2));
    uint32_t count = (m_ld8(m, x19 + 0x33cu) != 0u) ? 10u : 1u;
    for (uint32_t i = 0u; i < count; i++) {
        c->x[0] = m_ld64(m, x19 + 0x288u);
        c->x[1] = m_ld64(m, x23 + 0x8a8u);
        v_set_f32_zero_hi(c, 0u, dt);
        c->x[2] = x21_arg2;
        c->x[3] = x20_arg3;
        // Must go through t23_call so acnh_perf_hooks::hle_perf_phive_cloth_calc runs!
        t23_call(c, 0x02f5fb80ull, 0x010319d4ull);
    }

    m_st16(m, x19 + 0x33bu, 0u);
    c->sp = saved_sp;
}

// ============================================================================
// 2. 0x01030fe0: ClothComponent::calcPhase2 (198 insns)
// ============================================================================
ACNH_HOT void hle_game_01030fe0(Cpu *c) {
    uint8_t *m = c->mem;
    if (c->x[1] == 0ull) {
        return;
    }
    uint32_t x19 = (uint32_t)c->x[0];

    // Inlined 0x01032300(x19): (actor->flags248 >> 4) & 1
    uint32_t actor0 = m_ldp32(m, x19 + 0x48u);
    if (((m_ld32(m, actor0 + 0x248u) >> 4) & 1u) == 0u) {
        return;
    }

    uint32_t cloth = m_ldp32(m, x19 + 0x288u);
    if (cloth == 0u) {
        return;
    }

    // Unity scale check on comp68 + 0x2a0..0x2a8
    uint32_t comp68 = m_ldp32(m, actor0 + 0x68u);
    float d0 = 1.0f - m_ldf32(m, comp68 + 0x2a0u);
    float d2 = 1.0f - m_ldf32(m, comp68 + 0x2a4u);
    float d1 = 1.0f - m_ldf32(m, comp68 + 0x2a8u);
    float eps_hi = m_ldf32(m, 0x039d5b54u); // +1e-4f
    float eps_lo = m_ldf32(m, 0x039d6270u); // -1e-4f

    // Exact match to 6-instruction fcmp/fccmp chain (NaN -> non-unity -> sets bit 17)
    uint32_t is_unity =
        (d1 <= eps_hi && d1 >= eps_lo) &&
        (d2 <= eps_hi && d2 >= eps_lo) &&
        (d0 <= eps_hi && d0 >= eps_lo);
    uint32_t flags48 = m_ld32(m, cloth + 0x48u);
    if (is_unity) {
        flags48 &= ~0x20000u;
    } else {
        flags48 |= 0x20000u;
    }
    m_st32(m, cloth + 0x48u, flags48);

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x3b0ull);
    c->sp = (uint64_t)sp;

    if (m_ldp32(m, x19 + 0x298u) != 0u) {
        uint32_t weather_slot = m_ldp32(m, 0x042d1a38u);
        uint32_t weather      = m_ldp32(m, weather_slot);

        // Inlined 0x01204b00(weather): wind direction
        float wx = m_ldf32(m, weather + 0x653c0u);
        float wy = m_ldf32(m, weather + 0x653c4u);
        float wz = m_ldf32(m, weather + 0x653c8u);

        // Inlined 0x01204b30(weather, 1): wind strength
        float wstr = (m_ld8(m, weather + 0x653ecu) != 0u)
                   ? m_ldf32(m, weather + 0x653e0u)
                   : 0.0f;

        // Inlined 0x01fe8ab0(&1)
        float base_x, base_y, base_z;
        if ((t23_helper_01fe8ab0(m, 1u) & 1u) != 0u) {
            base_x = wx * wstr;
            base_y = wy * wstr;
            base_z = wz * wstr;
        } else {
            uint32_t zv = m_ldp32(m, 0x042d06b0u);
            base_x = m_ldf32(m, zv + 0u);
            base_y = m_ldf32(m, zv + 4u);
            base_z = m_ldf32(m, zv + 8u);
        }

        float add_x = 0.0f;
        float add_y = 0.0f;
        float add_z = 0.0f;

        uint32_t actor1 = m_ldp32(m, x19 + 0x48u);
        if (actor1 != 0u) {
            uint32_t comp60 = m_ldp32(m, actor1 + 0x60u);
            if (comp60 != 0u) {
                uint32_t c68 = m_ldp32(m, actor1 + 0x68u);
                float px = m_ldf32(m, c68 + 0x278u) + m_ldf32(m, x19 + 0x32cu);
                float py = m_ldf32(m, c68 + 0x27cu) + m_ldf32(m, x19 + 0x330u);
                float pz = m_ldf32(m, c68 + 0x280u) + m_ldf32(m, x19 + 0x334u);

                // x29 - 0x60 == sp + 0x340
                uint32_t pos_va = sp + 0x340u;
                m_stf32(m, pos_va + 0u, px);
                m_stf32(m, pos_va + 4u, py);
                m_stf32(m, pos_va + 8u, pz);

                float rx = (m_ldf32(m, comp60 + 0x928u) - m_ldf32(m, comp60 + 0x91cu)) * 0.5f;
                float ry = (m_ldf32(m, comp60 + 0x92cu) - m_ldf32(m, comp60 + 0x920u)) * 0.5f;
                float rz = (m_ldf32(m, comp60 + 0x930u) - m_ldf32(m, comp60 + 0x924u)) * 0.5f;
                float r  = (rx > ry) ? rx : ry;
                r        = (r  > rz) ? r  : rz;

                // Build FixedObjArray/FreeList struct at x21 = sp + 8
                uint32_t x21 = sp + 8u;
                // Inlined 0x02968060(sp+8, 0x10, x21+0x2a0)
                m_st32(m, sp + 0x08u, 0u);
                m_st32(m, sp + 0x0cu, 0x10u);
                m_st64(m, sp + 0x10u, (uint64_t)(x21 + 0x2a0u));
                m_st64(m, sp + 0x18u, (uint64_t)(x21 + 0x20u));
                m_st64(m, sp + 0x20u, (uint64_t)(x21 + 0x20u));
                for (uint32_t k = 0u; k < 15u; k++) {
                    m_st64(m, sp + 0x28u + k * 0x28u, (uint64_t)(x21 + 0x48u + k * 0x28u));
                }
                m_st64(m, sp + 0x280u, 0ull);

                uint32_t zv = m_ldp32(m, 0x042d06b0u);
                m_st64(m, sp + 0x328u, m_ld64(m, zv));
                m_st32(m, sp + 0x330u, m_ld32(m, zv + 8u));
                m_st64(m, x21 + 0x32cu, 0ull); // sp + 0x334

                c->x[0] = m_ld64(m, m_ldp32(m, 0x042d1a40u));
                v_set_f32_zero_hi(c, 0u, r);
                c->x[1] = (uint64_t)pos_va;
                c->x[2] = (uint64_t)x21;
                t23_call(c, 0x010b2730ull, 0x01031254ull);

                if (((uint32_t)c->x[0] & 1u) != 0u) {
                    // Inlined 0x01205ac0(sp[0x338])
                    float scale = t23_helper_01205ac0(m, m_ldf32(m, sp + 0x338u));
                    add_x = scale * m_ldf32(m, sp + 0x328u);
                    add_y = scale * m_ldf32(m, sp + 0x32cu);
                    add_z = scale * m_ldf32(m, sp + 0x330u);
                }
            }
        }

        if (m_ld8(m, x19 + 0x338u) != 0u) {
            m_stf32(m, sp + 0x08u, base_x + add_x);
            m_stf32(m, sp + 0x0cu, base_y + add_y);
            m_stf32(m, sp + 0x10u, base_z + add_z);
        } else {
            uint32_t zv = m_ldp32(m, 0x042d06b0u);
            m_st64(m, sp + 0x08u, m_ld64(m, zv));
            m_st32(m, sp + 0x10u, m_ld32(m, zv + 8u));
        }

        c->x[0] = m_ld64(m, x19 + 0x288u);
        c->x[1] = (uint64_t)(sp + 0x08u);
        c->x[2] = m_ld64(m, x19 + 0x298u);
        t23_call(c, 0x02f5fb90ull, 0x010312d0ull);
    }

    c->x[0] = (uint64_t)x19;
    t23_call_010317f0(c, 0x010312d8ull);

    c->sp = saved_sp;
}

// ============================================================================
// 3. 0x017cbe60: AttachModelComponent::syncTransform (77 insns, 5.0% incl)
// ============================================================================

// Inlined 0x010345a0(self) (68 insns)
static void t23_helper_010345a0(Cpu *c, uint32_t x19) {
    uint8_t *m = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)sp;

    uint32_t p48 = m_ldp32(m, x19 + 0x48u);
    if (m_ld32(m, x19 + 0x948u) == 0u) {
        m_st32(m, x19 + 0x948u, m_ld32(m, p48 + 0x234u));
    }
    m_st32(m, sp + 0x18u, m_ld32(m, p48 + 0x230u));

    c->x[0] = (uint64_t)sp;
    c->x[1] = (uint64_t)(x19 + 0x948u);
    c->x[2] = (uint64_t)(sp + 0x18u);
    c->x[3] = 0ull;
    t23_call(c, 0x0103fef0ull, 0x010345f0ull);

    uint32_t actor = m_ldp32(m, sp);
    if (actor != 0u && m_ld8(m, sp + 8u) != 0u && m_ld8(m, sp + 0xau) != 0u) {
        uint32_t a60 = m_ldp32(m, actor + 0x60u);
        if (a60 != 0u) {
            uint32_t x20 = m_ldp32(m, a60 + 0x8a8u);
            if (x20 != 0u) {
                uint32_t s48 = m_ldp32(m, x19 + 0x48u);
                if (s48 != 0u) {
                    uint32_t s60 = m_ldp32(m, s48 + 0x60u);
                    if (s60 != 0u) {
                        uint32_t x21 = m_ldp32(m, s60 + 0x8a8u);
                        if (x21 != 0u) {
                            uint32_t x22 = m_ldp32(m, s48 + 0x68u);
                            uint32_t x23 = m_ldp32(m, actor + 0x68u);
                            if (x22 != 0u && x23 != 0u) {
                                uint64_t x24 = m_ld64(m, x23 + 0x2a0u);
                                uint32_t w25 = m_ld32(m, x23 + 0x2a8u);

                                uint64_t fn100 = m_ld64(m, m_ldp32(m, x22) + 0x100u);
                                c->x[0] = (uint64_t)x22;
                                c->x[1] = (uint64_t)(x23 + 0x278u);
                                t23_call(c, fn100, 0x0103465cull);

                                uint64_t fn148 = m_ld64(m, m_ldp32(m, x22) + 0x148u);
                                c->x[0] = (uint64_t)x22;
                                c->x[1] = (uint64_t)(x23 + 0x2b0u);
                                t23_call(c, fn148, 0x01034670ull);

                                m_st64(m, x22 + 0x2a0u, x24);
                                m_st32(m, x22 + 0x2a8u, w25);
                            }
                            c->x[0] = (uint64_t)(x19 + 0x950u);
                            c->x[1] = (uint64_t)x20;
                            c->x[2] = (uint64_t)x21;
                            c->x[3] = (uint64_t)m_ld8(m, x19 + 0xdb0u);
                            t23_call(c, 0x026681b0ull, 0x0103468cull);
                        }
                    }
                }
            }
        }
    }
    // 0x01040040 is 1-insn `ret` no-op (skipped)
    c->sp = saved_sp;
}

// Inlined 0x02ab78e0(mdl) (43 insns): gsys::Model::updateWorldMatrix
static void t23_helper_02ab78e0(Cpu *c, uint32_t x19) {
    uint8_t *m = c->mem;
    uint32_t x20 = m_ldp32(m, x19 + 0x58u);
    if (x20 != 0u) {
        uint64_t fn_pre = m_ld64(m, m_ldp32(m, x20) + 8u);
        c->x[0] = (uint64_t)x20;
        c->x[1] = (uint64_t)x19;
        t23_call(c, fn_pre, 0x02ab7910ull);

        int32_t cnt = (int32_t)m_ld32(m, x19 + 0x40u);
        if (cnt != 0) {
            uint32_t ptrs = m_ldp32(m, x19 + 0x48u);
            for (uint32_t i = 0u; i < (uint32_t)cnt; i++) {
                c->x[0] = (uint64_t)x19;
                c->x[1] = m_ld64(m, ptrs + (i << 3));
                t23_call(c, 0x02ab7990ull, 0x02ab792cull);
            }
        }

        uint64_t fn_post = m_ld64(m, m_ldp32(m, x20) + 0x10u);
        c->x[0] = (uint64_t)x20;
        c->x[1] = (uint64_t)x19;
        t23_call(c, fn_post, 0x02ab7948ull);
    } else {
        int32_t cnt = (int32_t)m_ld32(m, x19 + 0x40u);
        if (cnt != 0) {
            uint32_t ptrs = m_ldp32(m, x19 + 0x48u);
            for (uint32_t i = 0u; i < (uint32_t)cnt; i++) {
                c->x[0] = (uint64_t)x19;
                c->x[1] = m_ld64(m, ptrs + (i << 3));
                t23_call(c, 0x02ab7990ull, 0x02ab7968ull);
            }
        }
    }
    m_st8(m, x19 + 0x280u, (uint8_t)(m_ld8(m, x19 + 0x280u) & 0xfeu));
}

ACNH_HOT void hle_game_017cbe60(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0xd0ull);
    c->sp = (uint64_t)sp;

    t23_helper_010345a0(c, x19);

    c->x[0] = (uint64_t)x19;
    t23_call(c, 0x017cbcc0ull, 0x017cbe80ull);

    if (m_ld8(m, x19 + 0xdd1u) != 0u) {
        // First bone query -> mat B at sp+0x80 (x29-0x40), vec at sp+0x70 (x29-0x50)
        int32_t  idx1  = (int32_t)(int16_t)m_ld16(m, x19 + 0xdb4u);
        int32_t  bone1 = (int32_t)(int16_t)m_ld16(m, x19 + 0xdb6u);
        uint32_t arr1  = m_ldp32(m, m_ldp32(m, x19 + 0xdc0u) + 0x38u);
        uint32_t unit1 = m_ldp32(m, m_ldp32(m, (uint32_t)((int32_t)arr1 + (idx1 << 3))));
        uint64_t fn1   = m_ld64(m, m_ldp32(m, unit1) + 0x60u);
        c->x[0] = (uint64_t)unit1;
        c->x[1] = (uint64_t)(sp + 0x80u);
        c->x[2] = (uint64_t)(sp + 0x70u);
        c->x[3] = (uint64_t)(uint32_t)bone1;
        t23_call(c, fn1, 0x017cbeb4ull);

        // Second bone query -> mat A at sp+0x40, vec at sp+0x30
        int32_t  idx2  = (int32_t)(int16_t)m_ld16(m, x19 + 0xdb8u);
        int32_t  bone2 = (int32_t)(int16_t)m_ld16(m, x19 + 0xdbau);
        uint32_t arr2  = m_ldp32(m, m_ldp32(m, x19 + 0xdc0u) + 0x38u);
        uint32_t unit2 = m_ldp32(m, m_ldp32(m, (uint32_t)((int32_t)arr2 + (idx2 << 3))));
        uint64_t fn2   = m_ld64(m, m_ldp32(m, unit2) + 0x60u);
        c->x[0] = (uint64_t)unit2;
        c->x[1] = (uint64_t)(sp + 0x40u);
        c->x[2] = (uint64_t)(sp + 0x30u);
        c->x[3] = (uint64_t)(uint32_t)bone2;
        t23_call(c, fn2, 0x017cbee0ull);

        // Exact ARM64 fmul + fmla + fmla + fadd({0,0,0,a[3]}) 3x4 affine matmul
        float b0[4], b1[4], b2[4];
        for (uint32_t k = 0u; k < 4u; k++) {
            b0[k] = m_ldf32(m, sp + 0x80u + (k << 2));
            b1[k] = m_ldf32(m, sp + 0x90u + (k << 2));
            b2[k] = m_ldf32(m, sp + 0xa0u + (k << 2));
        }
        for (uint32_t row = 0u; row < 3u; row++) {
            uint32_t a_off = sp + 0x40u + (row << 4);
            float a0 = m_ldf32(m, a_off + 0u);
            float a1 = m_ldf32(m, a_off + 4u);
            float a2 = m_ldf32(m, a_off + 8u);
            float a3 = m_ldf32(m, a_off + 12u);
            uint32_t out_off = sp + (row << 4);
            for (uint32_t k = 0u; k < 4u; k++) {
                float t = b0[k] * a0;
                t = fmaf(b1[k], a1, t);
                t = fmaf(b2[k], a2, t);
                float bias = (k == 3u) ? a3 : 0.0f;
                m_stf32(m, out_off + (k << 2), bias + t);
            }
        }

        // Write combined matrix via vtable[+0x48]
        int32_t  idx3  = (int32_t)(int16_t)m_ld16(m, x19 + 0xdbcu);
        int32_t  bone3 = (int32_t)(int16_t)m_ld16(m, x19 + 0xdbeu);
        uint32_t arr3  = m_ldp32(m, m_ldp32(m, x19 + 0xdc8u) + 0x38u);
        uint32_t unit3 = m_ldp32(m, m_ldp32(m, (uint32_t)((int32_t)arr3 + (idx3 << 3))));
        uint64_t fn3   = m_ld64(m, m_ldp32(m, unit3) + 0x48u);
        c->x[0] = (uint64_t)unit3;
        c->x[1] = (uint64_t)sp;
        c->x[2] = (uint64_t)(sp + 0x30u);
        c->x[3] = (uint64_t)(uint32_t)bone3;
        t23_call(c, fn3, 0x017cbf78ull);
    }

    uint32_t mdl = m_ldp32(m, x19 + 0xdc8u);
    if (mdl != 0u) {
        t23_helper_02ab78e0(c, mdl);
    }

    c->sp = saved_sp;
}

// ============================================================================
// 4. 0x01044020: ModelComponent::calcPhase2 (13 insns + inlined 0x01044c70, 5.0% incl)
// ============================================================================
ACNH_HOT void hle_game_01044020(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];

    uint64_t fn1b8 = m_ld64(m, m_ldp32(m, self) + 0x1b8u);
    if (fn1b8 == 0x01044c70ull) {
        // Inlined 0x01044c70 (13/13 ModelComponent vtables, 35 insns)
        uint32_t comp68 = m_ldp32(m, m_ldp32(m, self + 0x48u) + 0x68u);
        if (comp68 != 0u) {
            uint32_t slot170 = m_ld32(m, self + 0x170u);
            if (slot170 != 0xffffffffu) {
                uint64_t fn_e0 = m_ld64(m, m_ldp32(m, comp68) + 0xe0u);
                c->x[0] = (uint64_t)comp68;
                t23_call(c, fn_e0, 0x01044ca8ull);
                if ((uint32_t)c->x[0] != 1u) {
                    uint64_t fn_e8 = m_ld64(m, m_ldp32(m, comp68) + 0xe8u);
                    c->x[0] = (uint64_t)comp68;
                    c->x[1] = (uint64_t)m_ld32(m, self + 0x170u);
                    t23_call(c, fn_e8, 0x01044cc4ull);
                    comp68 = (uint32_t)c->x[0];
                }
            }
        }
        uint64_t fn1c0 = m_ld64(m, m_ldp32(m, self) + 0x1c0u);
        c->x[0] = (uint64_t)self;
        c->x[1] = (uint64_t)comp68;
        if (fn1c0 == 0x017cbe60ull) {
            t23_call_017cbe60(c, 0x01044cdcull);
        } else if (fn1c0 == 0x010595e0ull) {
            // Inlined 0x010595e0 (6 insns)
            uint32_t m8a8 = m_ldp32(m, self + 0x8a8u);
            if (m8a8 != 0u) {
                c->x[0] = (uint64_t)m8a8;
                c->x[1] = (uint64_t)m8a8;
                c->x[2] = 7ull;
                t23_call(c, 0x02ab77a0ull, 0x01044cdcull);
            }
        } else {
            // Preserves rt_dispatch for 0x01044d00 -> hle_perf_model_sync_transform!
            t23_call(c, fn1c0, 0x01044cdcull);
        }

        uint32_t mdl = m_ldp32(m, self + 0x8a8u);
        if (mdl != 0u) {
            c->x[0] = (uint64_t)mdl;
            t23_call_02ab7f90(c, 0x0104403cull);
        }
    } else {
        c->x[0] = (uint64_t)self;
        t23_call(c, fn1b8, 0x0104403cull);
    }

    // Tail-call vtable[+0x1d0]
    uint64_t fn1d0 = m_ld64(m, m_ldp32(m, self) + 0x1d0u);
    if (fn1d0 == 0x010455a0ull) {
        c->x[0] = (uint64_t)self;
        t23_call_010455a0(c, c->x[30]);
    } else if (fn1d0 == 0x01059310ull) {
        // Inlined 0x01059310 (2/13 ModelComponent vtables, 20 insns)
        m_st32(m, self + 0x8f8u, m_ld32(m, self + 0x8f8u) & ~2u);
        if (m_ldp32(m, self + 0x8a8u) != 0u) {
            uint64_t fn_f8 = m_ld64(m, m_ldp32(m, self) + 0xf8u);
            c->x[0] = (uint64_t)self;
            t23_call(c, fn_f8, 0x01059340ull);
            if (((uint32_t)c->x[0] & 1u) != 0u) {
                c->x[0] = (uint64_t)(self + 0x948u);
                t23_call(c, 0x017612d0ull, c->x[30]);
            }
        }
    } else {
        c->x[0] = (uint64_t)self;
        t23_call(c, fn1d0, c->x[30]);
    }
}

// ============================================================================
// 5. 0x017bde90: ActorBase::calcPhase1Common (224 insns + inlined 0x017be210)
// ============================================================================

static uint32_t t23_get_actor_p60_or_default(Cpu *c, uint32_t self, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t p60 = m_ldp32(m, self + 0x60u);
    if (p60 != 0u) {
        return p60;
    }
    if ((m_ld8(m, 0x044a2cb0u) & 1u) == 0u) {
        c->x[0] = 0x044a2cb0ull;
        t23_call(c, 0x0320e3e0ull, ret_lr);
        if ((uint32_t)c->x[0] != 0u) {
            c->x[0] = 0x0449e370ull;
            t23_call(c, 0x017cd010ull, ret_lr);
            c->x[0] = m_ld64(m, 0x042e8d28u);
            c->x[1] = 0x0449e370ull;
            c->x[2] = 0x0401c000ull;
            t23_call(c, 0x010001c0ull, ret_lr);
            c->x[0] = 0x044a2cb0ull;
            t23_call(c, 0x0320e3f0ull, ret_lr);
        }
    }
    return 0x0449e370u;
}

// Inlined 0x017be210(self) (70 insns)
static uint32_t t23_helper_017be210(Cpu *c, uint32_t self) {
    const uint8_t *m = c->mem;
    if ((t23_helper_01fe8ab0(m, 1u) & 1u) == 0u) {
        return 0u;
    }
    uint64_t fn248 = m_ld64(m, m_ldp32(m, self) + 0x248u);
    c->x[0] = (uint64_t)self;
    t23_call(c, fn248, 0x017be248ull);
    if (((uint32_t)c->x[0] & 1u) == 0u) {
        return 0u;
    }
    c->x[0] = (uint64_t)self;
    t23_call(c, 0x017c80d0ull, 0x017be254ull);
    if ((uint32_t)c->x[0] != 0xbu) {
        return 1u;
    }
    uint32_t p60 = t23_get_actor_p60_or_default(c, self, 0x017be2ecull);
    return ((m_ld32(m, p60 + 0xd1cu) & 8u) != 0u) ? 1u : 0u;
}

// Inlined 0x017d3fd0 -> 0x01047040 -> 0x02662620
ACNH_ALWAYS_INLINE uint32_t t23_helper_017d3fd0(Cpu *c, uint32_t obj, uint32_t slot_val,
                                              uint32_t out_va, uint32_t flag, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t p890 = m_ldp32(m, obj + 0x890u);
    if (p890 == 0u) {
        return 0u;
    }
    c->x[0] = (uint64_t)p890;
    c->x[1] = (uint64_t)slot_val;
    c->x[2] = (uint64_t)out_va;
    c->x[3] = (uint64_t)flag;
    t23_call(c, 0x02662620ull, ret_lr);
    return (uint32_t)c->x[0] & 1u;
}

// Inlined 0x017f15e0(vec_va) (13 insns -> hle_game_0152b280 + 0x014c1290, skips 0x0152b3e0 no-op)
static void t23_helper_017f15e0(Cpu *c, uint32_t vec_va) {
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x20ull);
    c->sp = (uint64_t)sp;

    c->x[0] = (uint64_t)sp;
    c->x[1] = (uint64_t)vec_va;
    t23_call_0152b280(c, 0x017f15f8ull);

    c->x[0] = (uint64_t)sp;
    t23_call(c, 0x014c1290ull, 0x017f1600ull);

    // 0x0152b3e0 is 1-insn `ret` no-op (skipped)
    c->sp = saved_sp;
}

ACNH_HOT void hle_game_017bde90(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)sp;

    uint32_t r1 = t23_helper_017be210(c, x19);
    m_st8(m, x19 + 0x2e1u, (uint8_t)(r1 & 1u));

    if ((m_ld32(m, x19 + 0x248u) & (1u << 7)) != 0u) {
        if ((t23_helper_017be210(c, x19) & 1u) != 0u) {
            m_st32(m, x19 + 0x2e4u, 0x3f800000u);
        }
    }

    t23_call_01e6fb50(c, 0x017bded4ull);
    uint32_t ph     = (uint32_t)c->x[0];
    uint32_t sub2a0 = ph + 0x2a0u;
    uint64_t fn_f0  = m_ld64(m, m_ldp32(m, sub2a0) + 0xf0u);
    c->x[0] = (uint64_t)sub2a0;
    t23_call(c, fn_f0, 0x017bdee8ull);

    c->x[0] = (uint64_t)x19;
    c->x[1] = 0ull;
    t23_call(c, 0x017bdaa0ull, 0x017bdef4ull);

    uint32_t p60_a = t23_get_actor_p60_or_default(c, x19, 0x017be0ecull);
    // Inlined 0x017d4ff0(p60_a) (21 insns): bit 1 of [p60_a + 0xdc0] if [p60_a + 0x890] != 0
    uint32_t w20 = 0u;
    if (m_ldp32(m, p60_a + 0x890u) != 0u) {
        w20 = ((m_ld32(m, p60_a + 0xdc0u) & 2u) != 0u) ? 1u : 0u;
    }

    m_st64(m, sp + 0x10u, 0ull);
    m_st64(m, sp + 0x18u, 0ull);
    m_st64(m, sp + 0x20u, 0ull);
    m_st64(m, sp + 0x28u, 0ull);

    uint32_t p60_b = t23_get_actor_p60_or_default(c, x19, 0x017be138ull);
    uint32_t hit = 0u;
    if (w20 != 0u) {
        hit = t23_helper_017d3fd0(c, p60_b, 5u, sp + 0x10u, w20, 0x017bdf60ull);
        if (hit == 0u) {
            uint32_t p60_c = t23_get_actor_p60_or_default(c, x19, 0x017be1d0ull);
            hit = t23_helper_017d3fd0(c, p60_c, 5u, sp + 0x10u, 0u, 0x017bdf94ull);
        }
    } else {
        hit = t23_helper_017d3fd0(c, p60_b, 5u, sp + 0x10u, 0u, 0x017bdf94ull);
    }

    if (hit != 0u) {
        uint32_t comp68 = m_ldp32(m, x19 + 0x68u);
        m_st64(m, sp + 0u, m_ld64(m, comp68 + 0x278u));
        m_st32(m, sp + 8u, m_ld32(m, comp68 + 0x280u));

        uint64_t x1_28 = m_ld64(m, sp + 0x28u);
        if (x1_28 != 0ull) {
            c->x[0] = m_ld64(m, sp + 0x20u);
            c->x[1] = x1_28;
            c->x[2] = 2ull;
            t23_call(c, 0x02f29b60ull, 0x017bdfc0ull);
            if (((uint32_t)c->x[0] & 1u) != 0u) {
                t23_helper_017f15e0(c, sp);
            }
            x1_28 = m_ld64(m, sp + 0x28u);
            if (x1_28 != 0ull) {
                c->x[0] = m_ld64(m, sp + 0x20u);
                c->x[1] = x1_28;
                c->x[2] = 3ull;
                t23_call(c, 0x02f29b60ull, 0x017bdfe0ull);
                if (((uint32_t)c->x[0] & 1u) != 0u) {
                    // Inlined 0x017f1470(sp, 2.5f) -> tail 0x014de080
                    c->x[0] = m_ld64(m, 0x042d7420u);
                    c->x[1] = (uint64_t)sp;
                    c->x[2] = 0ull;
                    v_set_f32_zero_hi(c, 0u, 2.5f);
                    t23_call(c, 0x014de080ull, 0x017bdff0ull);
                }
            }
        }

        m_st32(m, sp + 0u, m_ld32(m, x19 + 0x2b0u));
        m_st32(m, sp + 4u, m_ld32(m, x19 + 0x2b4u));
        m_st32(m, sp + 8u, m_ld32(m, x19 + 0x2b8u));
        c->x[0] = (uint64_t)sp;
        c->x[1] = 0ull;
        c->x[2] = 0ull;
        v_set_f32_zero_hi(c, 0u, 0.0f);
        t23_call_017bccf0(c, 0x017be01cull);

        float gh = v_get_f32(c, 0u);
        float dy = m_ldf32(m, m_ldp32(m, x19 + 0x68u) + 0x27cu) - gh;
        // Exact match to `fcmp dy, #0.0; fcsel s0, -dy, dy, lt`
        float abs_dy = (!(dy >= 0.0f)) ? (-dy) : dy;
        // Exact match to `fcmp abs_dy, #7.0; b.pl skip` (entered only when ordered < 7.0f)
        if (abs_dy < 7.0f) {
            x1_28 = m_ld64(m, sp + 0x28u);
            if (x1_28 != 0ull) {
                c->x[0] = m_ld64(m, sp + 0x20u);
                c->x[1] = x1_28;
                c->x[2] = 0ull;
                t23_call(c, 0x02f29b60ull, 0x017be054ull);
                if (((uint32_t)c->x[0] & 1u) != 0u) {
                    t23_helper_017f15e0(c, sp);
                }
                x1_28 = m_ld64(m, sp + 0x28u);
                if (x1_28 != 0ull) {
                    c->x[0] = m_ld64(m, sp + 0x20u);
                    c->x[1] = x1_28;
                    c->x[2] = 1ull;
                    t23_call(c, 0x02f29b60ull, 0x017be074ull);
                    if (((uint32_t)c->x[0] & 1u) != 0u) {
                        c->x[0] = (uint64_t)sp;
                        t23_call_017bd740(c, 0x017be080ull);
                        m_stf32(m, sp + 0u, v_get_f32(c, 0u));
                        m_stf32(m, sp + 4u, v_get_f32(c, 1u));
                        m_stf32(m, sp + 8u, v_get_f32(c, 2u));
                        // Inlined 0x017f1470(sp, 4.75f) -> tail 0x014de080
                        c->x[0] = m_ld64(m, 0x042d7420u);
                        c->x[1] = (uint64_t)sp;
                        c->x[2] = 0ull;
                        v_set_f32_zero_hi(c, 0u, 4.75f);
                        t23_call(c, 0x014de080ull, 0x017be094ull);
                    }
                }
            }
        }
    }

    uint32_t p60_d = t23_get_actor_p60_or_default(c, x19, 0x017be190ull);
    c->x[0] = (uint64_t)(p60_d + 0x46c0u);
    t23_call(c, 0x017f60c0ull, 0x017be0c0ull);

    c->x[0] = (uint64_t)x19;
    c->x[1] = 0ull;
    t23_call(c, 0x017be3e0ull, 0x017be0ccull);

    c->sp = saved_sp;
}

// ============================================================================
// 6. 0x01ca4290: ActorArray::findById (22 insns, 0 BLs, pure leaf)
// ============================================================================
ACNH_HOT void hle_game_01ca4290(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t target = m_ld32(m, (uint32_t)c->x[1]);
    if (target == 0u) {
        c->x[0] = 0xffffffffull;
        return;
    }
    uint32_t self  = (uint32_t)c->x[0];
    int32_t  count = (int32_t)m_ld32(m, self + 0xb70u);
    if (count == 0) {
        c->x[0] = 0xffffffffull;
        return;
    }
    uint32_t arr = m_ldp32(m, self + 0xb78u);
    uint32_t n   = (uint32_t)count;
    for (uint32_t i = 0u; i < n; i++) {
        uint32_t elem = m_ldp32(m, arr + (i << 3));
        if (m_ld32(m, elem) == target) {
            c->x[0] = (uint64_t)i;
            return;
        }
    }
    c->x[0] = 0xffffffffull;
}

// ============================================================================
// 7. 0x01da9420: PlayerBase::calcPhase1Sub (107 insns)
// ============================================================================

// Inlined 0x01804fd0(timer) (31 insns)
static uint32_t t23_helper_01804fd0(Cpu *c, uint32_t timer) {
    uint8_t *m = c->mem;
    if (m_ld8(m, timer + 0x15u) == 0u) {
        return 0u;
    }
    uint32_t vt = m_ldp32(m, timer);
    uint64_t fn = m_ld64(m, vt + ((m_ld8(m, timer + 0x14u) != 0u) ? 8u : 0u));
    c->x[0] = (uint64_t)timer;
    t23_call(c, fn, 0x01805018ull);
    int32_t val = (int32_t)(uint32_t)c->x[0];
    m_st32(m, timer + 8u, (uint32_t)val);
    if (m_ld8(m, timer + 0x15u) == 0u) {
        return 0u;
    }
    return (val >= (int32_t)m_ld32(m, timer + 0x10u)) ? 1u : 0u;
}

ACNH_HOT void hle_game_01da9420(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x110ull);
    c->sp = (uint64_t)sp;

    // Reset [x19 + 0x1590..0x15b4] (inlines 0x01f589b0 & 0x01f589e0 8-byte copies)
    uint32_t zv   = m_ldp32(m, 0x042d06b0u);
    uint64_t z01  = m_ld64(m, zv);
    uint32_t z2   = m_ld32(m, zv + 8u);
    uint64_t s5e0 = m_ld64(m, m_ldp32(m, 0x042d25e0u));

    m_st64(m, x19 + 0x1590u, z01);
    m_st32(m, x19 + 0x1598u, z2);
    m_st32(m, x19 + 0x159cu, 0u);
    m_st64(m, x19 + 0x15a0u, s5e0);
    m_st64(m, x19 + 0x15a8u, z01);
    m_st32(m, x19 + 0x15b0u, z2);
    m_st8(m,  x19 + 0x15b4u, 0u);

    c->x[0] = (uint64_t)(x19 + 0x15e8u);
    t23_call(c, 0x01da5a90ull, 0x01da94dcull);

    c->x[0] = (uint64_t)x19;
    t23_call(c, 0x01daaad0ull, 0x01da94e4ull);

    c->x[0] = (uint64_t)x19;
    c->x[1] = 0ull;
    t23_call(c, 0x01da7b20ull, 0x01da94f0ull);

    uint32_t f00 = m_ld32(m, x19 + 0xf00u);
    if ((f00 & 0x00800000u) != 0u) {
        m_st32(m, x19 + 0xf00u, f00 & ~1u);
        c->x[0] = (uint64_t)sp;
        t23_call(c, 0x01da72e0ull, 0x01da9508ull);
        m_st8(m,  sp + 0xc8u, 1u);
        m_st32(m, sp + 0xccu, 0xbu);
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)sp;
        t23_call(c, 0x01db1070ull, 0x01da9524ull);
        m_st32(m, x19 + 0xf00u, m_ld32(m, x19 + 0xf00u) & ~0x00800000u);
    }

    m_st32(m, x19 + 0xf08u, 0u);
    c->x[0] = (uint64_t)x19;
    t23_call(c, 0x01daabe0ull, 0x01da953cull);

    c->x[0] = (uint64_t)x19;
    t23_call(c, 0x01daadf0ull, 0x01da9544ull);

    m_st32(m, x19 + 0xf00u, m_ld32(m, x19 + 0xf00u) & ~0x1000u);
    c->x[0] = (uint64_t)x19;
    t23_call(c, 0x01dab080ull, 0x01da9558ull);

    (void)t23_helper_01804fd0(c, x19 + 0x1108u);
    (void)t23_helper_01804fd0(c, x19 + 0x488u);

    uint32_t cnt1890 = m_ld32(m, x19 + 0x1890u);
    if (cnt1890 != 0u) {
        m_st32(m, x19 + 0x1890u, cnt1890 - 1u);
    }

    if (m_ld8(m, x19 + 0x16bdu) != 0u) {
        uint32_t t3 = x19 + 0x16a8u;
        (void)t23_helper_01804fd0(c, t3);
        // Inlined 0x01805050(t3) + 0x01804f80(t3)
        if (m_ld8(m, t3 + 0x15u) != 0u &&
            (int32_t)m_ld32(m, t3 + 8u) >= (int32_t)m_ld32(m, t3 + 0x10u)) {
            m_st32(m, t3 + 8u, m_ld32(m, t3 + 0xcu));
            m_st8(m, t3 + 0x15u, 0u);
        }
    }

    c->x[0] = (uint64_t)x19;
    c->x[1] = 0ull;
    t23_call(c, 0x01dab4d0ull, 0x01da95b8ull);

    c->sp = saved_sp;
}

// ============================================================================
// 8. 0x01e8be40: PlayerBase::setSlotVec3 (34 insns -> 0 BLs pure leaf)
// ============================================================================
ACNH_HOT void hle_game_01e8be40(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x21 = (uint32_t)c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];

    // Inlined 0x01da4020(x21): returns 1 iff byte in 0..7
    uint32_t b = (uint32_t)m_ld8(m, x21);
    if (b > 7u) {
        return;
    }
    uint32_t dst = x20 + 0xc04u + b * 12u;
    m_st32(m, dst + 0u, m_ld32(m, x19 + 0u));
    m_st32(m, dst + 4u, m_ld32(m, x19 + 4u));
    m_st32(m, dst + 8u, m_ld32(m, x19 + 8u));
}

// ============================================================================
// 9. 0x018e0fd0: FieldComponent::calcPhase1 (95 insns, 0.26 ms/f in [p1prof])
// ============================================================================
ACNH_HOT void hle_game_018e0fd0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)sp;

    m_st32(m, x19 + 0x298u, m_ld32(m, x19 + 0x298u) + 1u);

    c->x[0] = (uint64_t)(x19 + 0x7c0u);
    t23_call_02f06900(c, 0x018e0ffcull);

    uint32_t g_eb8 = m_ldp32(m, m_ldp32(m, 0x042d3eb8u));
    uint32_t is_nan_flag = 0u;
    if (m_ld8(m, g_eb8 + 0x674u) != 0u) {
        uint32_t bits = m_ld32(m, g_eb8 + 0x678u);
        is_nan_flag = ((bits & 0x7fffffffu) > 0x7f800000u) ? 1u : 0u;
    }

    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)is_nan_flag;
    t23_call(c, 0x018e0400ull, 0x018e102cull);

    c->x[0] = (uint64_t)x19;
    t23_call(c, 0x018e1150ull, 0x018e1034ull);

    uint32_t arr_obj = m_ldp32(m, m_ldp32(m, 0x042d3e18u));
    if (arr_obj != 0u) {
        uint32_t cnt_va = sp + 0x2cu; // x29 - 0x24
        m_st32(m, cnt_va, 0u);
        m_st64(m, sp + 0x08u, 0x04098d48ull);
        m_st64(m, sp + 0x10u, (uint64_t)x19);
        m_st64(m, sp + 0x18u, (uint64_t)cnt_va);

        // Inlined 0x01ca4370(arr_obj, sp + 8)
        int32_t n = (int32_t)m_ld32(m, arr_obj + 0xb70u);
        if (n != 0) {
            uint32_t ptrs = m_ldp32(m, arr_obj + 0xb78u);
            for (uint32_t i = 0u; i < (uint32_t)n; i++) {
                uint64_t fn = m_ld64(m, m_ldp32(m, sp + 0x08u));
                c->x[0] = (uint64_t)(sp + 0x08u);
                c->x[1] = m_ld64(m, ptrs + (i << 3));
                t23_call(c, fn, 0x01ca43a8ull);
            }
        }

        uint32_t w8 = m_ld32(m, cnt_va);
        uint32_t w9 = m_ld32(m, x19 + 0x740u);
        while (w8 < w9) {
            uint32_t base748 = m_ldp32(m, x19 + 0x748u);
            int64_t  off     = (int64_t)(int32_t)w8 * 0x38ll;
            m_st8(m, (uint32_t)((int64_t)base748 + off) + 0x34u, 0u);
            w8 += 1u;
            w9 = m_ld32(m, x19 + 0x740u);
        }
    }

    if (m_ld8(m, x19 + 0x760u) != 0u) {
        uint32_t p290 = m_ldp32(m, x19 + 0x290u);
        uint32_t w22  = m_ld32(m, p290 + 0x10u);
        if (w22 != 0u) {
            uint32_t x21 = m_ldp32(m, p290 + 0x18u);
            uint32_t x20 = x19 + 0x768u;
            for (uint32_t rem = w22; rem != 0u; rem--, x21 += 4u) {
                c->x[0] = (uint64_t)(sp + 0x08u);
                c->x[1] = (uint64_t)x21;
                c->x[2] = 0ull;
                t23_call(c, 0x0103fa40ull, 0x018e10c0ull);

                uint32_t actor = m_ldp32(m, sp + 0x08u);
                if (actor != 0u && m_ld8(m, sp + 0x10u) != 0u && m_ld8(m, sp + 0x11u) != 0u) {
                    uint32_t comp68 = m_ldp32(m, actor + 0x68u);
                    c->x[0] = (uint64_t)x20;
                    c->x[1] = (uint64_t)(comp68 + 0x278u);
                    t23_call(c, 0x0152c7d0ull, 0x018e10e8ull);
                    if (((uint32_t)c->x[0] & 1u) != 0u) {
                        c->x[0] = m_ld64(m, sp + 0x08u);
                        t23_call(c, 0x010295b0ull, 0x018e10f4ull);
                    }
                }
                // 0x0103fcc0 is 1-insn `ret` no-op (skipped)
            }
        }
        m_st32(m, x19 + 0x708u, m_ld32(m, x19 + 0x27cu));
        m_st8(m, x19 + 0x760u, 0u);
    }

    uint32_t take_380 = 1u;
    if (m_ldp32(m, x19 + 0x758u) != 0u) {
        // Inlined 0x0119da30 -> tail 0x01bc8790(*(*(0x042d0df0)))
        c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0df0u));
        t23_call(c, 0x01bc8790ull, 0x018e1120ull);
        take_380 = (uint32_t)c->x[0] & 1u;
    }

    c->x[0] = (uint64_t)x19;
    if (take_380 != 0u) {
        t23_call(c, 0x018dd380ull, 0x018e112cull);
    } else {
        t23_call(c, 0x018dd960ull, 0x018e1138ull);
    }

    c->sp = saved_sp;
}

// ============================================================================
// Registration table
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t23_p1_table[] = {
    { 0x010317f0u, hle_game_010317f0, "game_010317f0_ClothComp_calcCloth" },
    { 0x01030fe0u, hle_game_01030fe0, "game_01030fe0_ClothComp_calcPhase2" },
    { 0x017cbe60u, hle_game_017cbe60, "game_017cbe60_AttachModelComp_syncTransform" },
    { 0x01044020u, hle_game_01044020, "game_01044020_ModelComp_calcPhase2" },
    { 0x017bde90u, hle_game_017bde90, "game_017bde90_ActorBase_calcPhase1Common" },
    { 0x01ca4290u, hle_game_01ca4290, "game_01ca4290_ActorArray_findById" },
    { 0x01da9420u, hle_game_01da9420, "game_01da9420_PlayerBase_calcPhase1Sub" },
    { 0x01e8be40u, hle_game_01e8be40, "game_01e8be40_PlayerBase_setSlotVec3" },
    { 0x018e0fd0u, hle_game_018e0fd0, "game_018e0fd0_FieldComp_calcPhase1" },
};

const uint32_t g_game_hot_hle_t23_p1_count = (uint32_t)(
    sizeof(g_game_hot_hle_t23_p1_table) / sizeof(g_game_hot_hle_t23_p1_table[0]));

const GameHotHleEntry *game_hot_hle_t23_p1_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = g_game_hot_hle_t23_p1_count;
    }
    return g_game_hot_hle_t23_p1_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t23_p1_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t23_p1_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t23_p1_table[i].guest_pc,
                     g_game_hot_hle_t23_p1_table[i].fn,
                     g_game_hot_hle_t23_p1_table[i].name);
    }
}
#endif
