// Native C HLE implementations of Tier-43 (Wave I Eng 5) ACNH v1.0.0:
//   Group A — ASController Core Engine Callees & Leaves (30 PCs):
//     0x02f3e380, 0x02f37800, 0x02f35f90, 0x02f40ea0, 0x02f40d80, 0x02f3ecc0,
//     0x02f246a0, 0x02f25630, 0x02f32f50, 0x02f236a0, 0x02f37c50,
//     0x02f34b80, 0x02f38790,
//     0x02f38730, 0x02f38760, 0x02f38770, 0x02f38780,
//     0x02f38880, 0x02f24480, 0x02f23620, 0x02f24560, 0x02f37ed0,
//     0x02f2de90, 0x02f2a7e0, 0x02f38490, 0x02f26620, 0x02f26690,
//     0x02f2de00, 0x02f2de30, 0x02f2b530
//   Group B1 — Hot Un-HLE'd Player/NPC Leaves (7 PCs):
//     0x01bc8610, 0x01bc85b0, 0x01b8b1a0, 0x01bc82f0, 0x01bc8790,
//     0x01bc5af0, 0x01c5f400
//   Group B2 — 0x01bec4b0 (Villager P2/P3) Hot Callees (13 PCs):
//     0x01e669c0, 0x01e669e0, 0x01e669b0, 0x01e66810, 0x01e665e0,
//     0x01e664a0, 0x01c1e950, 0x01cc1b00, 0x01bc5b00, 0x01e76cd0,
//     0x01e6f120, 0x01c8ccb0, 0x01da3fb0
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso.
// ZERO unintended FMA (-ffp-contract=off + pragma FP_CONTRACT OFF); explicit fmaf() used ONLY
// in 0x01c5f400 matching ARM64 fused fmla for 0-ULP IEEE single-precision parity.
// ZERO lwarx/stwcx. or 64-bit atomics emitted in this TU.
// ZERO __thread / TLS variables.
// ZERO eieio / dcbt / dcbtst / dcbi instructions.
// ZERO undefined weak relocations (every weak external import carries a fallback body).
// All callee-saved guest registers (x[19]..x[29], x[30], d[8]..d[15], sp) are strictly preserved.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <math.h>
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
// Forward declarations for exported T43 HLE functions & registration
// ============================================================================
// Group A — ASController Core Engine Callees & Leaves (30 PCs)
void hle_game_02f3e380(Cpu *c);
void hle_game_02f37800(Cpu *c);
void hle_game_02f35f90(Cpu *c);
void hle_game_02f40ea0(Cpu *c);
void hle_game_02f40d80(Cpu *c);
void hle_game_02f3ecc0(Cpu *c);
void hle_game_02f246a0(Cpu *c);
void hle_game_02f25630(Cpu *c);
void hle_game_02f32f50(Cpu *c);
void hle_game_02f236a0(Cpu *c);
void hle_game_02f37c50(Cpu *c);
void hle_game_02f34b80(Cpu *c);
void hle_game_02f38790(Cpu *c);
void hle_game_02f38730(Cpu *c);
void hle_game_02f38760(Cpu *c);
void hle_game_02f38770(Cpu *c);
void hle_game_02f38780(Cpu *c);
void hle_game_02f38880(Cpu *c);
void hle_game_02f24480(Cpu *c);
void hle_game_02f23620(Cpu *c);
void hle_game_02f24560(Cpu *c);
void hle_game_02f37ed0(Cpu *c);
void hle_game_02f2de90(Cpu *c);
void hle_game_02f2a7e0(Cpu *c);
void hle_game_02f38490(Cpu *c);
void hle_game_02f26620(Cpu *c);
void hle_game_02f26690(Cpu *c);
void hle_game_02f2de00(Cpu *c);
void hle_game_02f2de30(Cpu *c);
void hle_game_02f2b530(Cpu *c);
// Group B1 — Hot Player/NPC Leaves (7 PCs)
void hle_game_01bc8610(Cpu *c);
void hle_game_01bc85b0(Cpu *c);
void hle_game_01b8b1a0(Cpu *c);
void hle_game_01bc82f0(Cpu *c);
void hle_game_01bc8790(Cpu *c);
void hle_game_01bc5af0(Cpu *c);
void hle_game_01c5f400(Cpu *c);
// Group B2 — 0x01bec4b0 Hot Callees (13 PCs)
void hle_game_01e669c0(Cpu *c);
void hle_game_01e669e0(Cpu *c);
void hle_game_01e669b0(Cpu *c);
void hle_game_01e66810(Cpu *c);
void hle_game_01e665e0(Cpu *c);
void hle_game_01e664a0(Cpu *c);
void hle_game_01c1e950(Cpu *c);
void hle_game_01cc1b00(Cpu *c);
void hle_game_01bc5b00(Cpu *c);
void hle_game_01e76cd0(Cpu *c);
void hle_game_01e6f120(Cpu *c);
void hle_game_01c8ccb0(Cpu *c);
void hle_game_01da3fb0(Cpu *c);

const GameHotHleEntry *game_hot_hle_t43_as_npc_hot_entries(uint32_t *out_count);
#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t43_as_npc_hot_register(void);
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
    memcpy(&u, &f, sizeof(u));
    return u;
}
ACNH_ALWAYS_INLINE float u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

// Exact ARM64 FMIN Sd, Sn, Sm (propagates quieted NaN, -0.0 < +0.0)
ACNH_ALWAYS_INLINE float arm_fmin_f32(float a, float b) {
    if (a != a) return u32_to_f32(f32_to_u32(a) | 0x00400000u);
    if (b != b) return u32_to_f32(f32_to_u32(b) | 0x00400000u);
    if (a == 0.0f && b == 0.0f) {
        return ((f32_to_u32(a) | f32_to_u32(b)) & 0x80000000u) ? -0.0f : 0.0f;
    }
    return (a < b) ? a : b;
}

// Exact ARM64 FMAX Sd, Sn, Sm (propagates quieted NaN, +0.0 > -0.0)
ACNH_ALWAYS_INLINE float arm_fmax_f32(float a, float b) {
    if (a != a) return u32_to_f32(f32_to_u32(a) | 0x00400000u);
    if (b != b) return u32_to_f32(f32_to_u32(b) | 0x00400000u);
    if (a == 0.0f && b == 0.0f) {
        return ((f32_to_u32(a) & f32_to_u32(b)) & 0x80000000u) ? -0.0f : 0.0f;
    }
    return (a > b) ? a : b;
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

ACNH_ALWAYS_INLINE float v_get_f32(const Cpu *c, uint32_t reg) {
    return u32_to_f32(le_ld32(c->v[reg].b));
}

static __attribute__((noinline)) void t43_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

static __attribute__((noinline)) void t43_tailcall(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

// Weak fallback definitions for cross-TU HLEs (ZERO undefined weak relocations on Wii U!)
#ifndef GAME_HOT_HLE_STANDALONE
#define T43_WEAK_EXT(hex, addr)                                         \
    __attribute__((weak)) void hle_game_##hex(Cpu *c) {                 \
        t43_call(c, (addr), c->x[30]);                                  \
    }
T43_WEAK_EXT(02f34220, 0x02f34220ull)
T43_WEAK_EXT(02f25930, 0x02f25930ull)
T43_WEAK_EXT(02f41180, 0x02f41180ull)
T43_WEAK_EXT(0102e580, 0x0102e580ull)
#undef T43_WEAK_EXT

ACNH_ALWAYS_INLINE void t43_call_ext(Cpu *c, void (*fn)(Cpu *), uint64_t addr, uint64_t ret_lr) {
    (void)addr;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}

ACNH_ALWAYS_INLINE void t43_call_sib(Cpu *c, void (*fn)(Cpu *), uint64_t addr, uint64_t ret_lr) {
    (void)addr;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}

ACNH_ALWAYS_INLINE void t43_tail_sib(Cpu *c, void (*fn)(Cpu *), uint64_t addr) {
    (void)addr;
    fn(c);
}
#else
#define t43_call_ext(c, fn, addr, ret_lr) t43_call((c), (addr), (ret_lr))
#define t43_call_sib(c, fn, addr, ret_lr) t43_call((c), (addr), (ret_lr))
#define t43_tail_sib(c, fn, addr)         t43_tailcall((c), (addr))
#endif

// ============================================================================
// Group A — ASController Core Engine Leaves (13 tiny leaves)
// ============================================================================

// A.13: 0x02f38880 (8i): ASNodeCtx::getChildCtx
ACNH_ALWAYS_INLINE uint64_t t43_get_child_ctx_02f38880(uint8_t *m, uint32_t ctx,
                                                       uint32_t layer, uint32_t slot) {
    uint32_t base = ctx + 0x28u;
    uint32_t ea   = (slot < 4u) ? (uint32_t)((int64_t)base + ((int64_t)(int32_t)slot << 3)) : base;
    uint64_t ch   = m_ld64(m, ea);
    m_st32(m, (uint32_t)ch + 0x7cu, m_ld32(m, layer + 0x78u));
    return ch;
}

ACNH_HOT void hle_game_02f38880(Cpu *c) {
    c->x[0] = t43_get_child_ctx_02f38880(c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2]);
}

// A.14: 0x02f24480 (7i): ASLayer::getClipState
ACNH_ALWAYS_INLINE uint64_t t43_get_clip_state_02f24480(const uint8_t *m, uint32_t layer, int32_t idx) {
    uint64_t arr = m_ld64(m, layer + 0x60u);
    uint32_t cap = m_ld32(m, layer + 0x58u);
    if (cap > (uint32_t)idx) {
        return arr + (uint64_t)((int64_t)idx * 0x34ll);
    }
    return arr;
}

ACNH_HOT void hle_game_02f24480(Cpu *c) {
    c->x[0] = t43_get_clip_state_02f24480(c->mem, (uint32_t)c->x[0], (int32_t)(uint32_t)c->x[1]);
}

// A.15: 0x02f23620 (32i): ASLayer::evalIntParam
ACNH_HOT void hle_game_02f23620(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x1  = (uint32_t)c->x[1];
    uint32_t tag = m_ld32(m, x1 - 4u);
    if ((tag & 0x80000000u) == 0u) {
        c->x[0] = (uint64_t)m_ld32(m, x1);
        return;
    }
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x2  = (uint32_t)c->x[2];
    uint32_t x19 = (uint32_t)c->x[3];

    uint32_t res = m_ldp32(m, x20 + 0x18u);
    c->x[0] = (uint64_t)res;
    c->x[1] = m_ld64(m, x2 + 0x10u);
    c->x[2] = (uint64_t)(tag & 0xffffu);
    t43_call(c, m_ld64(m, m_ldp32(m, res) + 0x118u), 0x02f23660ull);
    uint32_t w21 = (uint32_t)c->x[0];

    if (x19 != 0u) {
        uint32_t bb = m_ldp32(m, x20 + 0x20u);
        c->x[0] = (uint64_t)bb;
        c->x[1] = (uint64_t)w21;
        t43_call(c, m_ld64(m, m_ldp32(m, bb) + 0x158u), 0x02f2367cull);
        m_st64(m, x19, c->x[0]);
    }
    uint32_t bb2 = m_ldp32(m, x20 + 0x20u);
    c->x[0] = (uint64_t)bb2;
    c->x[1] = (uint64_t)w21;
    t43_tailcall(c, m_ld64(m, m_ldp32(m, bb2) + 0x128u));
}

// A.16: 0x02f24560 (34i): ASLayer::evalBoolParam
ACNH_HOT void hle_game_02f24560(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x1  = (uint32_t)c->x[1];
    uint32_t tag = m_ld32(m, x1 - 4u);
    if ((tag & 0x80000000u) == 0u) {
        c->x[0] = (m_ld32(m, x1) != 0u) ? 1ull : 0ull;
        return;
    }
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x2  = (uint32_t)c->x[2];
    uint32_t x19 = (uint32_t)c->x[3];

    uint32_t res = m_ldp32(m, x20 + 0x18u);
    c->x[0] = (uint64_t)res;
    c->x[1] = m_ld64(m, x2 + 0x10u);
    c->x[2] = (uint64_t)(tag & 0xffffu);
    t43_call(c, m_ld64(m, m_ldp32(m, res) + 0x128u), 0x02f245a8ull);
    uint32_t w21 = (uint32_t)c->x[0];

    if (x19 != 0u) {
        uint32_t bb = m_ldp32(m, x20 + 0x20u);
        c->x[0] = (uint64_t)bb;
        c->x[1] = (uint64_t)w21;
        t43_call(c, m_ld64(m, m_ldp32(m, bb) + 0x168u), 0x02f245c4ull);
        m_st64(m, x19, c->x[0]);
    }
    uint32_t bb2 = m_ldp32(m, x20 + 0x20u);
    c->x[0] = (uint64_t)bb2;
    c->x[1] = (uint64_t)w21;
    t43_tailcall(c, m_ld64(m, m_ldp32(m, bb2) + 0x138u));
}

// A.18: 0x02f2de90 (6i): ASRes::getNodeTagOffset
ACNH_ALWAYS_INLINE uint32_t t43_get_node_tag_off_02f2de90(const uint8_t *m, uint32_t res, uint32_t node_id) {
    uint32_t tbl = m_ldp32(m, res + 0x18u);
    return m_ld32(m, tbl + (node_id & 0xffffu) * 0x24u + 4u);
}

ACNH_HOT void hle_game_02f2de90(Cpu *c) {
    c->x[0] = (uint64_t)t43_get_node_tag_off_02f2de90(c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1]);
}

// A.17: 0x02f37ed0 (4i): ASNode::getUserTagOffset
ACNH_HOT void hle_game_02f37ed0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t node = (uint32_t)c->x[0];
    uint32_t res  = m_ldp32(m, node + 0x10u);
    uint32_t nid  = (uint32_t)m_ld16(m, node + 0x0au);
    c->x[0] = (uint64_t)t43_get_node_tag_off_02f2de90(m, res, nid);
}

// A.19: 0x02f2a7e0 (25i): ASClipState::getNormFrame
ACNH_ALWAYS_INLINE float t43_get_norm_frame_02f2a7e0(const uint8_t *m, uint32_t clip, uint32_t use_alt) {
    float s1;
    if ((use_alt & 1u) != 0u) {
        float alt = m_ldf32(m, clip + 0x28u);
        s1 = (alt >= 0.0f) ? alt : m_ldf32(m, clip + 0x14u);
    } else {
        s1 = m_ldf32(m, clip + 0x14u);
    }
    float s0 = m_ldf32(m, clip + 0x20u);
    float den = s1 - s0;
    if (!(den > 0.0f)) {
        return 0.0f;
    }
    float s2;
    if ((use_alt & 1u) != 0u && m_ldf32(m, clip + 0x28u) >= 0.0f) {
        s2 = m_ldf32(m, clip + 0x24u);
    } else {
        s2 = m_ldf32(m, clip + 0x04u);
    }
    return (s2 - s0) / den;
}

ACNH_HOT void hle_game_02f2a7e0(Cpu *c) {
    float r = t43_get_norm_frame_02f2a7e0(c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1]);
    v_setf32_zero_hi(c, 0u, r);
}

// A.20: 0x02f38490 (20i): ASNode::shouldEmitEvents
ACNH_ALWAYS_INLINE uint32_t t43_should_emit_events_02f38490(const uint8_t *m, uint32_t ctx, uint32_t layer) {
    if (m_ld32(m, layer + 0xfcu) != 0u)  return 1u;
    if (m_ld32(m, layer + 0x100u) != 0u) return 1u;
    if (m_ld32(m, layer + 0x104u) != 0u) return 1u;
    if (m_ld32(m, layer + 0x108u) != 0u) return 1u;
    return ((m_ld8(m, ctx + 0x7au) & 8u) == 0u) ? 1u : 0u;
}

ACNH_HOT void hle_game_02f38490(Cpu *c) {
    c->x[0] = (uint64_t)t43_should_emit_events_02f38490(c->mem, (uint32_t)c->x[1], (uint32_t)c->x[2]);
}

// A.21: 0x02f26620 (26i): ASBlendTimer::start
ACNH_ALWAYS_INLINE void t43_blend_timer_start_02f26620(uint8_t *m, uint32_t tmr, float dur) {
    if (dur < 0.0f) {
        m_st64(m, tmr + 0x00u, 0x3f8000003f800000ull);
        m_st32(m, tmr + 0x0cu, 0x3f800000u);
    }
    float eps = m_ldf32(m, 0x039d62f0u); // 0.01f
    if (dur < eps) {
        m_st32(m, tmr + 0x00u, 0x3f800000u);
        m_stf32(m, tmr + 0x04u, 1.0f);
        m_stf32(m, tmr + 0x0cu, 1.0f);
        return;
    }
    m_stf32(m, tmr + 0x08u, 1.0f / dur);
    m_st32(m, tmr + 0x00u, 0u);
    m_st8(m,  tmr + 0x10u, 1u);
    m_stf32(m, tmr + 0x04u, 0.0f);
    m_stf32(m, tmr + 0x0cu, 0.0f);
}

ACNH_HOT void hle_game_02f26620(Cpu *c) {
    t43_blend_timer_start_02f26620(c->mem, (uint32_t)c->x[0], v_get_f32(c, 0u));
}

// A.22: 0x02f26690 (41i): ASBlendTimer::step
ACNH_ALWAYS_INLINE void t43_blend_timer_step_02f26690(uint8_t *m, uint32_t tmr, float dt) {
    float s2 = m_ldf32(m, tmr + 0x0cu);
    if (s2 >= 1.0f) {
        return;
    }
    float s0 = m_ldf32(m, tmr + 0x00u) + (m_ldf32(m, tmr + 0x08u) * dt);
    m_stf32(m, tmr + 0x00u, s0);
    if (s0 >= 1.0f) {
        m_st64(m, tmr + 0x00u, 0x3f8000003f800000ull);
        m_st32(m, tmr + 0x0cu, 0x3f800000u);
        return;
    }
    if (m_ld8(m, tmr + 0x11u) == 0u) {
        if (s0 < 0.5f) {
            float d = s0 + s0;
            s0 = (d * d) * 0.5f;
        } else {
            float d = 1.0f - s0;
            d = d + d;
            s0 = ((d * d) * -0.5f) + 1.0f;
        }
    }
    float s3 = m_ldf32(m, tmr + 0x04u);
    float s1 = 1.0f - ((1.0f - s0) / (1.0f - s3));
    m_st8(m,  tmr + 0x10u, 1u);
    m_stf32(m, tmr + 0x0cu, s1);
    m_stf32(m, tmr + 0x04u, s0);
}

ACNH_HOT void hle_game_02f26690(Cpu *c) {
    t43_blend_timer_step_02f26690(c->mem, (uint32_t)c->x[0], v_get_f32(c, 0u));
}

// A.23: 0x02f2de00 (11i): ASRes::getNodeTagCount
ACNH_ALWAYS_INLINE uint32_t t43_get_node_tag_cnt_02f2de00(const uint8_t *m, uint32_t res, uint32_t nid) {
    uint32_t tbl = m_ldp32(m, res + 0x18u);
    int32_t  off = (int32_t)m_ld32(m, tbl + (nid & 0xffffu) * 0x24u + 4u);
    if (off == 0) return 0u;
    uint32_t hdr = m_ldp32(m, res + 8u);
    return m_ld32(m, (uint32_t)((int64_t)hdr + (int64_t)off));
}

ACNH_HOT void hle_game_02f2de00(Cpu *c) {
    c->x[0] = (uint64_t)t43_get_node_tag_cnt_02f2de00(c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1]);
}

// A.24: 0x02f2de30 (21i): ASRes::getNodeTag
ACNH_ALWAYS_INLINE uint64_t t43_get_node_tag_02f2de30(const uint8_t *m, uint32_t res, uint32_t nid, int32_t idx) {
    uint32_t tbl = m_ldp32(m, res + 0x18u);
    int32_t  off = (int32_t)m_ld32(m, tbl + (nid & 0xffffu) * 0x24u + 4u);
    if (off == 0) return 0ull;
    uint64_t hdr = m_ld64(m, res + 8u);
    uint32_t list = (uint32_t)((int64_t)hdr + (int64_t)off);
    int32_t  cnt  = (int32_t)m_ld32(m, list);
    if (cnt <= idx) return 0ull;
    int64_t str_base = (int64_t)(int32_t)m_ld32(m, (uint32_t)hdr + 0x24u);
    int64_t str_off  = (int64_t)(int32_t)m_ld32(m, (uint32_t)((int64_t)list + ((int64_t)idx << 2) + 4ll));
    return (uint64_t)((int64_t)hdr + str_base + str_off);
}

ACNH_HOT void hle_game_02f2de30(Cpu *c) {
    c->x[0] = t43_get_node_tag_02f2de30(c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1], (int32_t)(uint32_t)c->x[2]);
}

// A.25: 0x02f2b530 (14i): ASLayerEvent::notifyBlendDone
ACNH_HOT void hle_game_02f2b530(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x8  = (uint32_t)c->x[0];
    uint32_t w1  = (uint32_t)c->x[1];
    uint32_t w2  = (uint32_t)c->x[2];
    uint64_t obj = m_ld64(m, x8 + 0x18u);
    if (obj == 0ull) return;
    if ((w1 & 1u) != 0u) {
        m_st8(m, x8 + 0x25u, 1u);
        m_st8(m, x8 + 0x24u, (uint8_t)(w2 & 1u));
        if ((w2 & 1u) != 0u) return;
    }
    c->x[0] = obj;
    c->x[1] = (uint64_t)(x8 + 8u);
    t43_tailcall(c, m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x30u));
}

// A.26: 0x02f38730 (3i): ASNode::evalThunk -> tail-calls vtable[+0xc0]
ACNH_HOT void hle_game_02f38730(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t node = (uint32_t)c->x[0];
    uint64_t vfn = m_ld64(m, m_ldp32(m, node) + 0xc0u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(vfn == 0x02f37800ull, 1)) {
        hle_game_02f37800(c);
        return;
    }
    if (vfn == 0x02f40ea0ull) {
        hle_game_02f40ea0(c);
        return;
    }
#endif
    t43_tailcall(c, vfn);
}

// A.27: 0x02f38760 (1i): ASNode::updateNop
ACNH_HOT void hle_game_02f38760(Cpu *c) {
    (void)c;
}

// A.28: 0x02f38770 (1i): ASNode::deactivateNop
ACNH_HOT void hle_game_02f38770(Cpu *c) {
    (void)c;
}

// A.29: 0x02f38780 (2i): ASNode::getDefaultNeg1
ACNH_HOT void hle_game_02f38780(Cpu *c) {
    c->x[0] = 0xffffffffull;
}

// A.30: 0x02f40d80 (72i): ASClipNode::update
ACNH_HOT void hle_game_02f40d80(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];

    int32_t clip_idx = (int32_t)(int8_t)m_ld8(m, x19 + 0x78u);
    if (clip_idx < 0) {
        return;
    }

    c->x[0] = m_ld64(m, x20 + 8u);
    c->x[1] = (uint64_t)(uint32_t)clip_idx;
    t43_call_sib(c, hle_game_02f24480, 0x02f24480ull, 0x02f40db4ull);
    uint32_t x22 = (uint32_t)c->x[0];

    uint64_t x23 = m_ld64(m, x19 + 0x68u);
    int skip_353d0 = 0;
    if (x23 == 0ull) {
        m_st32(m, x22 + 0x18u, 0u);
    } else {
        uint32_t p23 = (uint32_t)x23;
        c->x[0] = m_ld64(m, x20 + 8u);
        c->x[1] = (uint64_t)(p23 + 4u);
        c->x[2] = m_ld64(m, x19 + 0x70u);
        c->x[3] = 1ull;
        c->x[4] = 0ull;
        c->x[5] = 0ull;
        t43_call(c, 0x02f23960ull, 0x02f40ddcull);
        float s8 = v_get_f32(c, 0u);

        c->x[0] = m_ld64(m, x20 + 8u);
        c->x[1] = (uint64_t)(p23 + 0x0cu);
        c->x[2] = m_ld64(m, x19 + 0x70u);
        c->x[3] = 1ull;
        c->x[4] = 0ull;
        c->x[5] = 0ull;
        t43_call(c, 0x02f23960ull, 0x02f40dfcull);
        float s0 = v_get_f32(c, 0u);

        if (!(s8 >= 0.0f)) {
            if (s0 >= 0.0f) {
                v_setf32_zero_hi(c, 0u, s0);
                c->x[0] = (uint64_t)x22;
                c->x[1] = 0ull;
                t43_call(c, 0x02f2a850ull, 0x02f40e28ull);
                s8 = v_get_f32(c, 0u);
            } else {
                s8 = 0.0f;
            }
        }
        m_stf32(m, x22 + 0x18u, s8);

        c->x[0] = m_ld64(m, x20 + 8u);
        c->x[1] = (uint64_t)(p23 + 0x14u);
        c->x[2] = m_ld64(m, x19 + 0x70u);
        c->x[3] = 0ull;
        t43_call_sib(c, hle_game_02f23620, 0x02f23620ull, 0x02f40e44ull);
        if ((uint32_t)c->x[0] != 0u && (m_ld8(m, x19 + 0x7au) & 8u) != 0u) {
            skip_353d0 = 1;
        }
    }

    if (!skip_353d0) {
        c->x[0] = (uint64_t)x21;
        c->x[1] = (uint64_t)x22;
        c->x[2] = (uint64_t)x20;
        c->x[3] = (uint64_t)x19;
        c->x[4] = m_ld64(m, x21 + 0x18u) + 0x28ull;
        c->x[5] = 0ull;
        t43_call(c, 0x02f353d0ull, 0x02f40e70ull);
    }

    c->x[0] = (uint64_t)x22;
    t43_call(c, 0x02f2a620ull, 0x02f40e78ull);
    if ((c->x[0] & 1ull) != 0ull) {
        m_st16(m, x19 + 0x7au, m_ld16(m, x19 + 0x7au) | 1u);
    }
}

// ============================================================================
// Group A — ASController Core Engine Callees (12 core PCs)
// ============================================================================

// A.12: 0x02f38790 (40i): ASNodeCtx::reset
ACNH_HOT void hle_game_02f38790(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint64_t x1  = c->x[1];
    uint64_t x2  = c->x[2];

    m_st64(m, x0 + 0x70u, x1);
    m_st32(m, x0 + 0x7cu, 0u);
    m_st8(m,  x0 + 0x78u, 0xffu);
    m_st16(m, x0 + 0x7au, 0u);

    if (x2 != 0ull) {
        uint32_t p2 = (uint32_t)x2;
        uint16_t f2 = m_ld16(m, p2 + 0x7au);
        if ((f2 & 8u) != 0u) {
            m_st16(m, x0 + 0x7au, 8u);
            f2 = m_ld16(m, p2 + 0x7au);
            if ((f2 & 0x80u) != 0u) {
                m_st16(m, x0 + 0x7au, 0x88u);
            }
        } else if ((f2 & 0x80u) != 0u) {
            m_st16(m, x0 + 0x7au, 0x80u);
        }
    }

    m_st16(m, x0 + 0x5cu, 0u);
    m_st64(m, x0 + 0x80u, 0x00000000bf800000ull);
    m_st64(m, x0 + 0x88u, 0xbf800000bf800000ull);
    m_st64(m, x0 + 0x20u, 0xffffffffffffffffull);
    m_st64(m, x0 + 0x4cu, 0ull);
    m_st32(m, x0 + 0x48u, 0u);
    m_st64(m, x0 + 0x54u, 0ull);
    m_st64(m, x0 + 0x90u, 0ull);
    m_st64(m, x0 + 0x10u, 0ull);
    m_st64(m, x0 + 0x18u, 0ull);
    m_st64(m, x0 + 0x00u, 0ull);
    m_st64(m, x0 + 0x08u, 0ull);
    m_st64(m, x0 + 0x38u, 0ull);
    m_st64(m, x0 + 0x40u, 0ull);
    m_st64(m, x0 + 0x28u, 0ull);
    m_st64(m, x0 + 0x30u, 0ull);
    m_st64(m, x0 + 0x60u, 0x00000000ffffffffull);
    m_st64(m, x0 + 0x68u, 0ull);
}

// A.11: 0x02f34b80 (76i): ASNode::deactivateTree
ACNH_HOT void hle_game_02f34b80(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint64_t x19 = c->x[1];
    uint32_t x20 = (uint32_t)c->x[2];

    // vtable[+0xb0](node, calc_ctx, node_ctx)
    uint64_t vfn = m_ld64(m, m_ldp32(m, x0) + 0xb0u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (vfn != 0x02f38770ull) {
        t43_call(c, vfn, 0x02f34ba4ull);
    }
#else
    t43_call(c, vfn, 0x02f34ba4ull);
#endif

    static const uint64_t k_lr_8880[4] = { 0x02f34bbcul, 0x02f34bf8ul, 0x02f34c34ul, 0x02f34c70ul };
    static const uint64_t k_lr_4b80[4] = { 0x02f34bd0ul, 0x02f34c0cul, 0x02f34c48ul, 0x02f34c84ul };
    static const uint64_t k_lr_8790[3] = { 0x02f34be0ul, 0x02f34c1cul, 0x02f34c58ul };

    for (uint32_t slot = 0u; slot < 4u; slot++) {
        uint64_t ch_node = m_ld64(m, x20 + (slot << 3));
        if (ch_node == 0ull) continue;
        c->x[0] = (uint64_t)x20;
        c->x[1] = m_ld64(m, (uint32_t)x19 + 8u);
        c->x[2] = (uint64_t)slot;
        t43_call_sib(c, hle_game_02f38880, 0x02f38880ull, k_lr_8880[slot]);
        uint64_t ch_ctx = c->x[0];

        c->x[0] = ch_node;
        c->x[1] = x19;
        c->x[2] = ch_ctx;
        t43_call_sib(c, hle_game_02f34b80, 0x02f34b80ull, k_lr_4b80[slot]);

        c->x[0] = ch_ctx;
        c->x[1] = 0ull;
        c->x[2] = 0ull;
        if (slot < 3u) {
            t43_call_sib(c, hle_game_02f38790, 0x02f38790ull, k_lr_8790[slot]);
        } else {
            t43_tail_sib(c, hle_game_02f38790, 0x02f38790ull);
        }
    }
}

// Helper for 0x02f35f90 slot search (exact match to 0x02f36070..0x02f36108 + 0x02f36750)
static inline int32_t t43_find_child_slot(const uint8_t *m, uint32_t x19, int32_t target_id,
                                          int *out_found) {
    int32_t first_free = -1;
    for (int32_t i = 0; i < 4; i++) {
        int32_t sid = (int32_t)(int16_t)m_ld16(m, x19 + 0x20u + ((uint32_t)i << 1));
        if (sid == target_id) {
            *out_found = 1;
            return i;
        }
        if (first_free < 0 && sid < 0) {
            first_free = i;
        }
    }
    *out_found = 0;
    return first_free;
}

// A.3: 0x02f35f90 (931i): ASStateNode::switchChildWeights
ACNH_HOT void hle_game_02f35f90(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t x25  = (uint32_t)c->x[0];
    uint32_t x20  = (uint32_t)c->x[1];
    uint32_t x19  = (uint32_t)c->x[2];
    int32_t  w27  = (int32_t)(uint32_t)c->x[3];
    int32_t  w22  = (int32_t)(uint32_t)c->x[4];
    uint32_t w5   = (uint32_t)c->x[5];
    uint32_t w26f = (uint32_t)c->x[6];
    float    s8_in = v_get_f32(c, 0u);

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0xd0ull);
    c->sp             = (uint64_t)sp_va;

    float s9 = m_ldf32(m, x19 + 0x84u);
    if ((w5 & 1u) != 0u) {
        float s0 = m_ldf32(m, x19 + 0x80u);
        m_stf32(m, x19 + 0x88u, s9);
        if (s0 < 0.0f) {
            m_st64(m, sp_va + 0x20u, 0xbf80000000000000ull);
            c->x[0] = (uint64_t)x25;
            c->x[1] = (uint64_t)x20;
            c->x[2] = (uint64_t)x19;
            c->x[3] = (uint64_t)(sp_va + 0x20u);
            t43_call(c, m_ld64(m, m_ldp32(m, x25) + 0xb8u), 0x02f36014ull);
            float r1 = m_ldf32(m, sp_va + 0x20u);
            float r0 = m_ldf32(m, sp_va + 0x24u);
            s0 = (r0 > 0.0f) ? r0 : s9;
            if (r1 > 0.0f) {
                float dt = m_ldf32(m, x20 + 0x10u);
                float rate = m_ldf32(m, m_ldp32(m, x20 + 8u) + 0xa0u);
                s0 = s0 + ((r1 * dt) * rate);
            }
        }
        s9 = s0;
        m_stf32(m, x19 + 0x84u, s0);
    }

    float s11 = 1.0f - s8_in;
    float target_w[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    uint64_t ctx_arr[4] = { 0ull, 0ull, 0ull, 0ull };

    m_st16(m, x19 + 0x5au, 0xffffu);

    uint64_t node0 = 0ull, ctx0 = 0ull;
    uint32_t need_primary = 1u;

    // 1) Resolve first child slot (w27, weight s11)
    if (w27 >= 0) {
        int found = 0;
        int32_t slot = t43_find_child_slot(m, x19, w27, &found);
        int reuse = found;
        if (reuse && (w26f & 1u) != 0u) {
            uint32_t existing_ctx = m_ldp32(m, x19 + 0x28u + ((uint32_t)slot << 3));
            if ((m_ld8(m, existing_ctx + 0x7au) & 8u) != 0u) {
                reuse = 0;
            }
        }
        if (reuse) {
            c->x[0] = (uint64_t)x19;
            c->x[1] = m_ld64(m, x20 + 8u);
            c->x[2] = (uint64_t)(uint32_t)slot;
            t43_call_sib(c, hle_game_02f38880, 0x02f38880ull, 0x02f3611cull);
            ctx0 = c->x[0];
            m_stf32(m, (uint32_t)ctx0 + 0x50u, s11);
            target_w[slot] = 1.0f;
            m_st16(m, x19 + 0x5au, (uint16_t)slot);
            node0 = m_ld64(m, x19 + ((uint32_t)slot << 3));
            need_primary = 0u;
        } else if (s11 > 0.0f && slot >= 0) {
            uint16_t f = m_ld16(m, x19 + 0x7au);
            f = (uint16_t)((w5 & 1u) ? (f | 0x80u) : (f & ~0x80u));
            m_st16(m, x19 + 0x7au, f);

            uint32_t res = m_ldp32(m, x25 + 0x10u);
            c->x[0] = (uint64_t)x25;
            c->x[1] = (uint64_t)(uint32_t)w27;
            t43_call(c, m_ld64(m, m_ldp32(m, x25) + 0xc8u), 0x02f367a8ull);
            uint32_t idx = (uint32_t)c->x[0];
            uint64_t child_res = (m_ld32(m, res + 0x38u) > idx)
                                     ? m_ld64(m, m_ldp32(m, res + 0x40u) + (uint32_t)((int64_t)(int32_t)idx << 3))
                                     : 0ull;
            c->x[0] = (uint64_t)x25;
            c->x[1] = (uint64_t)x20;
            c->x[2] = (uint64_t)x19;
            c->x[3] = child_res;
            c->x[4] = (uint64_t)(uint32_t)w27;
            c->x[5] = (uint64_t)(uint32_t)slot;
            t43_call(c, 0x02f34cb0ull, 0x02f367d8ull);
            ctx0 = c->x[0];
            m_stf32(m, (uint32_t)ctx0 + 0x50u, s11);
            target_w[slot] = 1.0f;
            m_st16(m, x19 + 0x5au, (uint16_t)slot);
            node0 = m_ld64(m, x19 + (((uint32_t)slot < 4u) ? ((uint32_t)slot << 3) : 0u));
            need_primary = 0u;
        }
    }

    // 2) Resolve second child slot (w22, weight s8_in)
    uint64_t node1 = 0ull, ctx1 = 0ull;
    if (w22 >= 0) {
        int found = 0;
        int32_t slot = t43_find_child_slot(m, x19, w22, &found);
        int reuse = found;
        if (reuse && (w26f & 1u) != 0u) {
            uint32_t existing_ctx = m_ldp32(m, x19 + 0x28u + ((uint32_t)slot << 3));
            if ((m_ld8(m, existing_ctx + 0x7au) & 8u) != 0u) {
                reuse = 0;
            }
        }
        if (reuse) {
            c->x[0] = (uint64_t)x19;
            c->x[1] = m_ld64(m, x20 + 8u);
            c->x[2] = (uint64_t)(uint32_t)slot;
            t43_call_sib(c, hle_game_02f38880, 0x02f38880ull, 0x02f36228ull);
            ctx1 = c->x[0];
            m_stf32(m, (uint32_t)ctx1 + 0x50u, s8_in);
            target_w[slot] = 1.0f;
            if (need_primary != 0u) {
                m_st16(m, x19 + 0x5au, (uint16_t)slot);
            }
            node1 = m_ld64(m, x19 + ((uint32_t)slot << 3));
        } else if (s8_in > 0.0f && slot >= 0) {
            uint16_t f = m_ld16(m, x19 + 0x7au);
            f = (uint16_t)((w5 & 1u) ? (f | 0x80u) : (f & ~0x80u));
            m_st16(m, x19 + 0x7au, f);

            uint32_t res = m_ldp32(m, x25 + 0x10u);
            c->x[0] = (uint64_t)x25;
            c->x[1] = (uint64_t)(uint32_t)w22;
            t43_call(c, m_ld64(m, m_ldp32(m, x25) + 0xc8u), 0x02f361b0ull);
            uint32_t idx = (uint32_t)c->x[0];
            uint64_t child_res = (m_ld32(m, res + 0x38u) > idx)
                                     ? m_ld64(m, m_ldp32(m, res + 0x40u) + (uint32_t)((int64_t)(int32_t)idx << 3))
                                     : 0ull;
            c->x[0] = (uint64_t)x25;
            c->x[1] = (uint64_t)x20;
            c->x[2] = (uint64_t)x19;
            c->x[3] = child_res;
            c->x[4] = (uint64_t)(uint32_t)w22;
            c->x[5] = (uint64_t)(uint32_t)slot;
            t43_call(c, 0x02f34cb0ull, 0x02f362a0ull);
            ctx1 = c->x[0];
            m_stf32(m, (uint32_t)ctx1 + 0x50u, s8_in);
            target_w[slot] = 1.0f;
            if (need_primary != 0u) {
                m_st16(m, x19 + 0x5au, (uint16_t)slot);
            }
            node1 = m_ld64(m, x19 + (((uint32_t)slot < 4u) ? ((uint32_t)slot << 3) : 0u));
        }
    }

    // 3) Collect all active slot contexts and check if any weight differs from target_w
    static const uint64_t k_lr_scan[4] = { 0x02f36260ull, 0x02f362f0ull, 0x02f36324ull, 0x02f36358ull };
    uint32_t any_diff = 0u;
    for (uint32_t i = 0u; i < 4u; i++) {
        if (m_ld64(m, x19 + (i << 3)) != 0ull) {
            c->x[0] = (uint64_t)x19;
            c->x[1] = m_ld64(m, x20 + 8u);
            c->x[2] = (uint64_t)i;
            t43_call_sib(c, hle_game_02f38880, 0x02f38880ull, k_lr_scan[i]);
            ctx_arr[i] = c->x[0];
            if (ctx_arr[i] != 0ull && target_w[i] != m_ldf32(m, (uint32_t)ctx_arr[i] + 0x4cu)) {
                any_diff = 1u;
            }
        }
    }

    // 4) Query transition duration & interpolation mode if any weight changed
    uint32_t use_linear = 0u;
    float step = 0.0f;
    if (any_diff != 0u) {
        uint64_t p0 = m_ld64(m, x20 + 0u);
        uint64_t p1 = m_ld64(m, x20 + 8u);
        m_st64(m, sp_va + 0x10u, p0);
        m_st64(m, sp_va + 0x18u, p1);

        float dur_sum = 0.0f;
        uint16_t f7a = m_ld16(m, x19 + 0x7au);
        if (w22 >= 0) {
            if ((f7a & 0x10u) == 0u && ctx0 != 0ull && node0 != 0ull) {
                v_setf32_zero_hi(c, 0u, m_ldf32(m, (uint32_t)p1 + 0xa8u));
                c->x[0] = node0;
                c->x[1] = (uint64_t)(sp_va + 0x10u);
                c->x[2] = ctx0;
                t43_call(c, m_ld64(m, m_ldp32(m, (uint32_t)node0) + 0x78u), 0x02f363c4ull);
                float d0 = u32_to_f32((uint32_t)c->x[0]);
                dur_sum = (s11 * d0) + 0.0f;
                use_linear = (uint32_t)(c->x[0] >> 32);
                f7a = m_ld16(m, x19 + 0x7au);
            }
            if ((f7a & 0x10u) == 0u && ctx1 != 0ull && node1 != 0ull) {
                uint32_t lay = m_ldp32(m, x20 + 8u);
                v_setf32_zero_hi(c, 0u, m_ldf32(m, lay + 0xa8u));
                c->x[0] = node1;
                c->x[1] = (uint64_t)(sp_va + 0x10u);
                c->x[2] = ctx1;
                t43_call(c, m_ld64(m, m_ldp32(m, (uint32_t)node1) + 0x78u), 0x02f3640cull);
                float d1 = u32_to_f32((uint32_t)c->x[0]);
                dur_sum = dur_sum + (d1 * s8_in);
            }
        } else {
            if ((f7a & 0x10u) == 0u && ctx0 != 0ull && node0 != 0ull) {
                v_setf32_zero_hi(c, 0u, m_ldf32(m, (uint32_t)p1 + 0xa8u));
                c->x[0] = node0;
                c->x[1] = (uint64_t)(sp_va + 0x10u);
                c->x[2] = ctx0;
                t43_call(c, m_ld64(m, m_ldp32(m, (uint32_t)node0) + 0x78u), 0x02f36450ull);
                float d0 = u32_to_f32((uint32_t)c->x[0]);
                dur_sum = (s11 * d0) + 0.0f;
                use_linear = (uint32_t)(c->x[0] >> 32);
            }
        }
        float inv = (!(dur_sum < 1.0f)) ? (1.0f / dur_sum) : 1.0f;
        step = inv * m_ldf32(m, x20 + 0x10u);
    }

    // 5) Advance blend weights across slots 0..3
    float w_sum = 0.0f;
    for (uint32_t i = 0u; i < 4u; i++) {
        if (m_ld64(m, x19 + (i << 3)) == 0ull || ctx_arr[i] == 0ull) continue;
        uint32_t ch = (uint32_t)ctx_arr[i];
        float cur = m_ldf32(m, ch + 0x4cu);
        float tgt = target_w[i];
        float w_eval;
        if (tgt == cur) {
            if (tgt == 0.0f) {
                m_st16(m, ch + 0x7au, m_ld16(m, ch + 0x7au) | 8u);
            } else if ((m_ld8(m, x19 + 0x7au) & 8u) == 0u) {
                m_st16(m, ch + 0x7au, m_ld16(m, ch + 0x7au) & (uint16_t)~8u);
            }
            w_eval = cur;
        } else {
            if (tgt == 0.0f) {
                cur = arm_fmax_f32(cur - step, 0.0f);
                m_st16(m, ch + 0x7au, m_ld16(m, ch + 0x7au) | 8u);
            } else {
                cur = arm_fmin_f32(step + cur, 1.0f);
                if ((m_ld8(m, x19 + 0x7au) & 8u) == 0u) {
                    m_st16(m, ch + 0x7au, m_ld16(m, ch + 0x7au) & (uint16_t)~8u);
                }
            }
            m_stf32(m, ch + 0x4cu, cur);
            if (use_linear == 0u) {
                float sq = cur * cur;
                w_eval = sq * (3.0f - (cur + cur));
            } else {
                w_eval = cur;
            }
        }
        float w_out = w_eval * m_ldf32(m, ch + 0x50u);
        if (i == 0u) {
            w_sum = w_out + 0.0f;
        } else {
            w_sum = w_sum + w_out;
        }
        m_stf32(m, ch + 0x48u, w_out);
    }

    // 6) Normalize active child weights & deactivate zero-weight children
    static const uint64_t k_lr_deact_a[4] = { 0x02f36accull, 0x02f36b10ull, 0x02f36b50ull, 0x02f36ce8ull };
    static const uint64_t k_lr_reset_a[4] = { 0x02f36adcull, 0x02f36b20ull, 0x02f36b60ull, 0x02f36cf8ull };
    static const uint64_t k_lr_deact_b[4] = { 0x02f36b98ull, 0x02f36bdcull, 0x02f36c1cull, 0x02f36ce8ull };
    static const uint64_t k_lr_reset_b[4] = { 0x02f36ba8ull, 0x02f36becull, 0x02f36c2cull, 0x02f36cf8ull };

    int32_t last_alive = -1;
    for (uint32_t i = 0u; i < 4u; i++) {
        if (ctx_arr[i] == 0ull) continue;
        uint32_t ch = (uint32_t)ctx_arr[i];
        float w = m_ldf32(m, ch + 0x48u);
        if (w == 0.0f) {
            c->x[0] = m_ld64(m, x19 + (i << 3));
            c->x[1] = (uint64_t)x20;
            c->x[2] = ctx_arr[i];
            t43_call_sib(c, hle_game_02f34b80, 0x02f34b80ull, (w5 & 1u) ? k_lr_deact_a[i] : k_lr_deact_b[i]);
            c->x[0] = ctx_arr[i];
            c->x[1] = 0ull;
            c->x[2] = 0ull;
            t43_call_sib(c, hle_game_02f38790, 0x02f38790ull, (w5 & 1u) ? k_lr_reset_a[i] : k_lr_reset_b[i]);
            m_st16(m, x19 + 0x20u + (i << 1), 0xffffu);
            m_st64(m, x19 + (i << 3), 0ull);
        } else {
            m_stf32(m, ch + 0x48u, w / w_sum);
            if ((w5 & 1u) != 0u) {
                m_stf32(m, ch + 0x80u, s9);
                m_st32(m, ch + 0x88u, m_ld32(m, x19 + 0x88u));
            }
            last_alive = (int32_t)i;
        }
    }

    if (last_alive >= 0) {
        int32_t cur_5a = (int32_t)(int16_t)m_ld16(m, x19 + 0x5au);
        if (cur_5a >= 0) {
            uint32_t idx = ((uint32_t)(cur_5a & 0xffff) < 4u) ? (uint32_t)cur_5a : 0u;
            if (m_ld64(m, x19 + (idx << 3)) == 0ull) {
                m_st16(m, x19 + 0x5au, (uint16_t)last_alive);
            }
        }
    }

    c->sp = saved_sp;
}

// A.1: 0x02f3e380 (55i): ASStateNode::update
ACNH_HOT void hle_game_02f3e380(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];

    c->x[0] = (uint64_t)x21;
    c->x[1] = (uint64_t)x20;
    c->x[2] = (uint64_t)x19;
    c->x[3] = 0ull;
    c->x[4] = 0ull;
    t43_call_ext(c, hle_game_02f34220, 0x02f34220ull, 0x02f3e3acull);

    int32_t slot = (int32_t)(int16_t)m_ld16(m, x19 + 0x5au);
    if (slot >= 0) {
        uint32_t idx = ((uint32_t)(slot & 0xffff) < 4u) ? (uint32_t)slot : 0u;
        uint64_t x22 = m_ld64(m, x19 + (idx << 3));
        if (x22 != 0ull) {
            uint32_t w23 = (x22 != m_ld64(m, x19 + 0x90u)) ? 1u : 0u;
            c->x[0] = (uint64_t)x19;
            c->x[1] = m_ld64(m, x20 + 8u);
            c->x[2] = (uint64_t)(int64_t)slot;
            t43_call_sib(c, hle_game_02f38880, 0x02f38880ull, 0x02f3e3e0ull);
            uint64_t ch_ctx = c->x[0];

            c->x[0] = m_ld64(m, (uint32_t)x22 + 0x10u);
            c->x[1] = x22;
            c->x[2] = m_ld64(m, x20 + 8u);
            c->x[3] = ch_ctx;
            c->x[4] = (uint64_t)w23;
            c->x[5] = m_ld64(m, x19 + 0x90u);
            t43_call(c, 0x02f2c7d0ull, 0x02f3e3fcull);
            uint64_t next_node = (c->x[0] != 0ull) ? c->x[0] : x22;

            v_setf32_zero_hi(c, 0u, 0.0f);
            c->x[0] = (uint64_t)x21;
            c->x[1] = (uint64_t)x20;
            c->x[2] = (uint64_t)x19;
            c->x[3] = (uint64_t)m_ld16(m, (uint32_t)next_node + 0x0au);
            c->x[4] = 0xffffffffull;
            c->x[5] = 0ull;
            c->x[6] = 0ull;
            t43_call_sib(c, hle_game_02f35f90, 0x02f35f90ull, 0x02f3e428ull);
        }
    }

    m_st32(m, x19 + 0x54u, m_ld32(m, m_ldp32(m, x20 + 8u) + 0xa4u));
    c->x[0] = (uint64_t)x21;
    c->x[1] = (uint64_t)x20;
    c->x[2] = (uint64_t)x19;
    uint64_t vfn88 = m_ld64(m, m_ldp32(m, x21) + 0x88u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(vfn88 == 0x02f38730ull, 1)) {
        hle_game_02f38730(c);
        return;
    }
    if (vfn88 == 0x02f37800ull) {
        hle_game_02f37800(c);
        return;
    }
#endif
    t43_tailcall(c, vfn88);
}

// A.2: 0x02f37800 (139i): ASBlendNode::updateWeights
ACNH_HOT void hle_game_02f37800(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];

    static const uint64_t k_lr_8880[4] = { 0x02f37838ull, 0x02f378c4ull, 0x02f37938ull, 0x02f379acull };
    static const uint64_t k_lr_v88[4]  = { 0x02f37878ull, 0x02f37904ull, 0x02f37978ull, 0x02f379ecull };

    float s8 = 0.0f;
    float s9 = 0.0f;

    for (uint32_t slot = 0u; slot < 4u; slot++) {
        uint64_t ch_node = m_ld64(m, x19 + (slot << 3));
        if (ch_node == 0ull) continue;

        c->x[0] = (uint64_t)x19;
        c->x[1] = m_ld64(m, x20 + 8u);
        c->x[2] = (uint64_t)slot;
        t43_call_sib(c, hle_game_02f38880, 0x02f38880ull, k_lr_8880[slot]);
        uint32_t ch_ctx = (uint32_t)c->x[0];

        if ((m_ld8(m, x19 + 0x7au) & 8u) != 0u) {
            m_st16(m, ch_ctx + 0x7au, m_ld16(m, ch_ctx + 0x7au) | 8u);
        }
        float w = m_ldf32(m, x19 + 0x54u) * m_ldf32(m, ch_ctx + 0x48u);
        m_stf32(m, ch_ctx + 0x54u, w);

        uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)ch_node) + 0x88u);
        c->x[0] = ch_node;
        c->x[1] = (uint64_t)x20;
        c->x[2] = (uint64_t)ch_ctx;
#ifndef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect(vfn == 0x02f38730ull, 1)) {
            t43_call_sib(c, hle_game_02f38730, 0x02f38730ull, k_lr_v88[slot]);
        } else if (vfn == 0x02f40ea0ull) {
            t43_call_sib(c, hle_game_02f40ea0, 0x02f40ea0ull, k_lr_v88[slot]);
        } else if (vfn == 0x02f37800ull) {
            t43_call_sib(c, hle_game_02f37800, 0x02f37800ull, k_lr_v88[slot]);
        } else {
            t43_call(c, vfn, k_lr_v88[slot]);
        }
#else
        t43_call(c, vfn, k_lr_v88[slot]);
#endif

        float f84 = m_ldf32(m, ch_ctx + 0x84u);
        if (f84 > 0.0f) {
            float w48 = m_ldf32(m, ch_ctx + 0x48u);
            if (slot == 0u) {
                s9 = (f84 * w48) + 0.0f;
                s8 = w48 + 0.0f;
            } else {
                s9 = s9 + (f84 * w48);
                s8 = s8 + w48;
            }
        }
    }

    if (s8 > 0.0f) {
        s9 = s9 / s8;
    }
    m_stf32(m, x19 + 0x84u, s9);
}

// A.4: 0x02f40ea0 (183i): ASClipNode::evalClip
ACNH_HOT void hle_game_02f40ea0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x22 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t x20 = (uint32_t)c->x[2];

    int32_t clip_idx = (int32_t)(int8_t)m_ld8(m, x20 + 0x78u);
    if (clip_idx < 0) {
        m_st32(m, x20 + 0x84u, m_ld32(m, x20 + 0x80u));
        return;
    }

    c->x[0] = m_ld64(m, x19 + 8u);
    c->x[1] = (uint64_t)(uint32_t)clip_idx;
    t43_call_sib(c, hle_game_02f24480, 0x02f24480ull, 0x02f40edcull);
    uint32_t x21 = (uint32_t)c->x[0];

    uint32_t cflags = m_ld32(m, x21);
    float s8;
    if ((cflags & 4u) != 0u) {
        s8 = (m_ldf32(m, x21 + 0x14u) - m_ldf32(m, x21 + 0x04u)) + m_ldf32(m, x21 + 0x20u);
    } else {
        s8 = m_ldf32(m, x21 + 0x04u);
    }
    uint32_t w23 = 3u;
    if ((cflags & 2u) != 0u && m_ldf32(m, x21 + 0x28u) < 0.0f) {
        w23 = 7u;
    }

    c->x[0] = m_ld64(m, x19 + 8u);
    c->x[1] = m_ld64(m, x22 + 0x18u) + 0x0cull;
    c->x[2] = m_ld64(m, x20 + 0x70u);
    c->x[3] = 0ull;
    t43_call_sib(c, hle_game_02f23620, 0x02f23620ull, 0x02f40f44ull);
    if ((uint32_t)c->x[0] == 1u) {
        w23 |= 8u;
    }

    c->x[0] = m_ld64(m, x19 + 8u);
    c->x[1] = m_ld64(m, x22 + 0x18u) + 0x14ull;
    c->x[2] = m_ld64(m, x20 + 0x70u);
    c->x[3] = 0ull;
    t43_call_sib(c, hle_game_02f23620, 0x02f23620ull, 0x02f40f68ull);
    uint32_t r2 = (uint32_t)c->x[0];
    if (r2 == 1u) w23 |= 0x80u;
    if (r2 == 2u) w23 |= 0x100u;

    c->x[0] = m_ld64(m, x19 + 8u);
    c->x[1] = m_ld64(m, x22 + 0x18u) + 0x1cull;
    c->x[2] = m_ld64(m, x20 + 0x70u);
    c->x[3] = 0ull;
    t43_call_sib(c, hle_game_02f24560, 0x02f24560ull, 0x02f40f9cull);
    if ((c->x[0] & 1ull) != 0ull) {
        w23 |= 0x10u;
        c->x[0] = m_ld64(m, x19 + 8u);
        c->x[1] = m_ld64(m, x22 + 0x18u) + 0x24ull;
        c->x[2] = m_ld64(m, x20 + 0x70u);
        c->x[3] = 1ull;
        c->x[4] = 0ull;
        c->x[5] = 0ull;
        t43_call(c, 0x02f23960ull, 0x02f40fc4ull);
        s8 = s8 + v_get_f32(c, 0u);
        cflags = m_ld32(m, x21);
        if ((cflags & 2u) != 0u && m_ldf32(m, x21 + 0x28u) < 0.0f) {
            float lim = m_ldf32(m, x21 + 0x14u);
            if (!(s8 < lim)) {
                s8 = s8 - lim;
            }
        }
    } else {
        cflags = m_ld32(m, x21);
    }

    uint32_t w24 = ((cflags << 8) & 0x400u) | w23;

    uint32_t bld = m_ldp32(m, m_ldp32(m, x19 + 8u) + 0x30u);
    c->x[0] = (uint64_t)bld;
    c->x[1] = 0ull;
    c->x[2] = (uint64_t)m_ld16(m, x21 + 0x30u);
    t43_call(c, m_ld64(m, m_ldp32(m, bld) + 0x20u), 0x02f4101cull);
    float s9 = s8 / v_get_f32(c, 0u);

    uint32_t x25 = m_ldp32(m, x19 + 0x18u);
    uint16_t h26 = m_ld16(m, x21 + 0x30u);
    uint32_t w27 = m_ld32(m, x20 + 0x54u);

    c->x[0] = (uint64_t)x22;
    t43_call_sib(c, hle_game_02f37ed0, 0x02f37ed0ull, 0x02f41034ull);
    uint32_t tag_off = (uint32_t)c->x[0];

    c->x[0] = (uint64_t)x21;
    c->x[1] = 0ull;
    t43_call_sib(c, hle_game_02f2a7e0, 0x02f2a7e0ull, 0x02f41044ull);
    float norm0 = v_get_f32(c, 0u);

    int32_t  cnt = (int32_t)m_ld32(m, x25 + 0x18u);
    uint32_t arr = m_ldp32(m, x25 + 0x10u);
    uint32_t cap = m_ld32(m, x25 + 8u);
    m_st32(m, x25 + 0x18u, (uint32_t)(cnt + 1));
    uint32_t dst = (cap > (uint32_t)cnt) ? (arr + (uint32_t)((int64_t)cnt * 0x30ll)) : arr;

    m_st16(m, dst + 0x18u, h26);
    m_stf32(m, dst + 0x00u, s9);
    m_stf32(m, dst + 0x04u, s8);
    m_st32(m, dst + 0x1cu, w27);
    m_st32(m, dst + 0x08u, tag_off);
    m_stf32(m, dst + 0x20u, norm0);
    m_st16(m, dst + 0x26u, m_ld16(m, x20 + 0x5cu));
    m_st32(m, dst + 0x2cu, m_ld32(m, x21 + 0x14u));
    m_st64(m, dst + 0x10u, (uint64_t)x20);
    m_st16(m, dst + 0x28u, m_ld16(m, x25 + 0x50u));

    uint32_t dflags = ((m_ld32(m, x25 + 0xb0u) & 2u) != 0u) ? (w24 | 0x20u) : (w24 & ~0x20u);
    dflags = (m_ld8(m, x25 + 0x58u) != 0u) ? (dflags | 0x40u) : (dflags & 0xffbfu);
    m_st16(m, dst + 0x24u, (uint16_t)dflags);

    c->x[0] = (uint64_t)x22;
    c->x[1] = (uint64_t)x20;
    c->x[2] = m_ld64(m, x19 + 8u);
    t43_call_sib(c, hle_game_02f38490, 0x02f38490ull, 0x02f410e0ull);
    uint32_t emit = (uint32_t)c->x[0];
    uint16_t f7a  = m_ld16(m, x20 + 0x7au);

    c->x[0] = (uint64_t)x22;
    c->x[1] = (uint64_t)x19;
    c->x[2] = (uint64_t)x20;
    c->x[3] = (uint64_t)x21;
    c->x[4] = m_ld64(m, x22 + 0x18u) + 0x28ull;
    c->x[5] = (uint64_t)(emit & 1u);
    c->x[6] = 0ull;
    t43_call(c, 0x02f34dc0ull, 0x02f4110cull);

    if ((emit & 1u) != 0u) {
        c->x[0] = (uint64_t)x22;
        c->x[1] = (uint64_t)x19;
        c->x[2] = (uint64_t)x20;
        c->x[3] = (uint64_t)x21;
        c->x[4] = ((f7a & 2u) == 0u) ? 1ull : 0ull;
        t43_call_ext(c, hle_game_02f41180, 0x02f41180ull, 0x02f4112cull);
    }

    c->x[0] = (uint64_t)x21;
    c->x[1] = 1ull;
    t43_call_sib(c, hle_game_02f2a7e0, 0x02f2a7e0ull, 0x02f41138ull);
    m_stf32(m, x20 + 0x84u, v_get_f32(c, 0u));
    m_st8(m, x21 + 0x32u, 0u);

    if ((m_ld8(m, x20 + 0x7au) & 8u) == 0u) {
        m_stf32(m, m_ldp32(m, x19 + 8u) + 0x118u, s9);
    }
}

// A.5: 0x02f3ecc0 (71i): ASSelectorNode::update
ACNH_HOT void hle_game_02f3ecc0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];

    m_st16(m, x19 + 0x7au, m_ld16(m, x19 + 0x7au) | 0x100u);

    c->x[0] = (uint64_t)x21;
    t43_call(c, m_ld64(m, m_ldp32(m, x21) + 0xe0u), 0x02f3ecf8ull);
    uint32_t mode = (uint32_t)c->x[0];
    uint16_t prev_sel = m_ld16(m, x19 + 0x60u);
    uint32_t cur_sel  = (uint32_t)prev_sel;

    if (mode == 1u || (mode == 2u && (m_ld8(m, x19 + 0x7au) & 8u) == 0u)) {
        c->x[0] = (uint64_t)x21;
        c->x[1] = (uint64_t)x20;
        c->x[2] = (uint64_t)x19;
        t43_call(c, m_ld64(m, m_ldp32(m, x21) + 0xd0u), 0x02f3ed38ull);
        cur_sel = (uint32_t)c->x[0];
        m_st16(m, x19 + 0x60u, (uint16_t)cur_sel);
    }

    int32_t sel_s16 = (int32_t)(int16_t)(uint16_t)cur_sel;

    c->x[0] = (uint64_t)x21;
    c->x[1] = (uint64_t)x20;
    c->x[2] = (uint64_t)x19;
    t43_call(c, m_ld64(m, m_ldp32(m, x21) + 0xd8u), 0x02f3ed64ull);
    uint32_t sync_f = ((uint32_t)c->x[0] | ((uint32_t)m_ld16(m, x19 + 0x7au) >> 7)) & 1u;
    uint32_t chg_f  = (prev_sel != m_ld16(m, x19 + 0x60u)) ? 1u : 0u;

    v_setf32_zero_hi(c, 0u, 0.0f);
    c->x[0] = (uint64_t)x21;
    c->x[1] = (uint64_t)x20;
    c->x[2] = (uint64_t)x19;
    c->x[3] = (uint64_t)(uint32_t)sel_s16;
    c->x[4] = 0xffffffffull;
    c->x[5] = (uint64_t)sync_f;
    c->x[6] = (uint64_t)chg_f;
    t43_call_sib(c, hle_game_02f35f90, 0x02f35f90ull, 0x02f3ed98ull);

    c->x[0] = (uint64_t)x21;
    c->x[1] = (uint64_t)x20;
    c->x[2] = (uint64_t)x19;
    c->x[3] = 0ull;
    c->x[4] = 0ull;
    t43_call_ext(c, hle_game_02f34220, 0x02f34220ull, 0x02f3edb0ull);

    if (c->x[0] == 0ull || (m_ld8(m, (uint32_t)c->x[0] + 0x7au) & 1u) != 0u) {
        m_st16(m, x19 + 0x7au, m_ld16(m, x19 + 0x7au) | 1u);
    }
}

// A.6: 0x02f246a0 (153i, pure leaf): ASClipList::collectFromResult
ACNH_HOT void hle_game_02f246a0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t x1 = (uint32_t)c->x[1];
    uint8_t  lid = (uint8_t)c->x[2];

    // 1) Skeletal clips
    int32_t n_skl = (int32_t)m_ld32(m, x1 + 0x18u);
    if (n_skl >= 1) {
        uint64_t prev_node = 0ull;
        for (int64_t i = 0; i < (int64_t)n_skl; i++) {
            uint32_t cap = m_ld32(m, x1 + 8u);
            uint32_t arr = m_ldp32(m, x1 + 0x10u);
            uint32_t src = ((uint64_t)i < (uint64_t)cap) ? (arr + (uint32_t)i * 0x30u) : arr;

            uint64_t node = 0ull;
            int32_t p_cnt = (int32_t)m_ld32(m, x0 + 0u);
            int32_t p_cap = (int32_t)m_ld32(m, x0 + 4u);
            if (p_cnt < p_cap) {
                node = m_ld64(m, x0 + 0x10u);
                if (node != 0ull) {
                    m_st64(m, x0 + 0x10u, m_ld64(m, (uint32_t)node));
                }
                m_st64(m, (uint32_t)node + 0x10u, 0ull);
                m_st64(m, (uint32_t)node + 0x18u, 0ull);
                m_st64(m, (uint32_t)node + 0x00u, 0ull);
                m_st64(m, (uint32_t)node + 0x08u, 0ull);
                int32_t c2 = (int32_t)m_ld32(m, x0 + 0u);
                int32_t k2 = (int32_t)m_ld32(m, x0 + 4u);
                if (c2 < k2) {
                    uint32_t parr = m_ldp32(m, x0 + 8u);
                    m_st64(m, parr + (uint32_t)((int64_t)c2 << 3), node);
                    m_st32(m, x0 + 0u, (uint32_t)(m_ld32(m, x0 + 0u) + 1u));
                }
            }
            uint32_t n32 = (uint32_t)node;
            uint16_t seq = m_ld16(m, x0 + 0x1c60u);
            m_st16(m, n32 + 6u, seq);
            m_st16(m, x0 + 0x1c60u, (uint16_t)(seq + 1u));
            m_st8(m,  n32 + 0x1au, 0u);
            m_st8(m,  n32 + 0u, lid);
            m_st16(m, n32 + 2u, m_ld16(m, src + 0x18u));
            m_st32(m, n32 + 0x10u, m_ld32(m, src + 4u));
            m_st32(m, n32 + 0x14u, m_ld32(m, src + 0x1cu));
            uint32_t sctx = m_ldp32(m, src + 0x10u);
            m_st8(m,  n32 + 1u, (uint8_t)((m_ld16(m, sctx + 0x7au) >> 3) & 1u));
            uint16_t sfl = m_ld16(m, src + 0x24u);
            m_st8(m,  n32 + 0x18u, (uint8_t)((sfl >> 4) & 1u));
            m_st16(m, n32 + 4u, m_ld16(m, src + 0x28u));
            m_st8(m,  n32 + 0x19u, (uint8_t)((sfl >> 5) & 1u));
            if ((sfl & 0x40u) == 0u) {
                if (prev_node != 0ull) {
                    m_st64(m, (uint32_t)prev_node + 8u, node);
                    m_st8(m,  (uint32_t)prev_node + 0x1au, 1u);
                    m_st8(m,  n32 + 0x1au, 1u);
                }
                prev_node = 0ull;
            } else {
                prev_node = node;
            }
        }
    }

    // 2) Visibility/param clips
    int32_t n_vis = (int32_t)m_ld32(m, x1 + 0x30u);
    if (n_vis >= 1) {
        for (int64_t i = 0; i < (int64_t)n_vis; i++) {
            uint32_t cap = m_ld32(m, x1 + 0x20u);
            uint32_t arr = m_ldp32(m, x1 + 0x28u);
            uint32_t src = ((uint64_t)i < (uint64_t)cap) ? (arr + (uint32_t)i * 0x28u) : arr;

            uint64_t node = 0ull;
            int32_t p_cnt = (int32_t)m_ld32(m, x0 + 0x1420u);
            int32_t p_cap = (int32_t)m_ld32(m, x0 + 0x1424u);
            if (p_cnt < p_cap) {
                node = m_ld64(m, x0 + 0x1430u);
                if (node != 0ull) {
                    m_st64(m, x0 + 0x1430u, m_ld64(m, (uint32_t)node));
                }
                m_st64(m, (uint32_t)node, 0ull);
                int32_t c2 = (int32_t)m_ld32(m, x0 + 0x1420u);
                int32_t k2 = (int32_t)m_ld32(m, x0 + 0x1424u);
                if (c2 < k2) {
                    uint32_t parr = m_ldp32(m, x0 + 0x1428u);
                    m_st64(m, parr + (uint32_t)((int64_t)c2 << 3), node);
                    m_st32(m, x0 + 0x1420u, (uint32_t)(m_ld32(m, x0 + 0x1420u) + 1u));
                }
            }
            uint32_t n32 = (uint32_t)node;
            m_st8(m,  n32 + 0u, lid);
            m_st8(m,  n32 + 1u, (uint8_t)m_ld32(m, src + 0x18u));
            m_st16(m, n32 + 2u, m_ld16(m, src + 0x1cu));
            m_st32(m, n32 + 4u, m_ld32(m, src + 4u));
        }
    }

    // 3) Material clips
    int32_t n_mat = (int32_t)m_ld32(m, x1 + 0x48u);
    if (n_mat >= 1) {
        for (int64_t i = 0; i < (int64_t)n_mat; i++) {
            uint32_t cap = m_ld32(m, x1 + 0x38u);
            uint32_t arr = m_ldp32(m, x1 + 0x40u);
            uint32_t src = ((uint64_t)i < (uint64_t)cap) ? (arr + (uint32_t)i * 0x28u) : arr;

            uint64_t node = 0ull;
            int32_t p_cnt = (int32_t)m_ld32(m, x0 + 0x1840u);
            int32_t p_cap = (int32_t)m_ld32(m, x0 + 0x1844u);
            if (p_cnt < p_cap) {
                node = m_ld64(m, x0 + 0x1850u);
                if (node != 0ull) {
                    m_st64(m, x0 + 0x1850u, m_ld64(m, (uint32_t)node));
                }
                m_st32(m, (uint32_t)node + 0x10u, 0u);
                m_st64(m, (uint32_t)node + 0x00u, 0ull);
                m_st64(m, (uint32_t)node + 0x08u, 0ull);
                int32_t c2 = (int32_t)m_ld32(m, x0 + 0x1840u);
                int32_t k2 = (int32_t)m_ld32(m, x0 + 0x1844u);
                if (c2 < k2) {
                    uint32_t parr = m_ldp32(m, x0 + 0x1848u);
                    m_st64(m, parr + (uint32_t)((int64_t)c2 << 3), node);
                    m_st32(m, x0 + 0x1840u, (uint32_t)(m_ld32(m, x0 + 0x1840u) + 1u));
                }
            }
            uint32_t n32 = (uint32_t)node;
            m_st8(m,  n32 + 0u, lid);
            m_st16(m, n32 + 2u, m_ld16(m, src + 0x18u));
            m_st32(m, n32 + 8u, m_ld32(m, src + 4u));
            m_st32(m, n32 + 0x0cu, m_ld32(m, src + 0x1cu));
        }
    }
}

// A.7: 0x02f25630 (192i): ASRootMotion::accumulate
ACNH_HOT void hle_game_02f25630(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x22 = (uint32_t)c->x[0];
    uint64_t x21 = c->x[1];
    uint32_t x20 = (uint32_t)c->x[2];
    uint32_t x19 = (uint32_t)c->x[3];

    uint32_t zv = m_ldp32(m, 0x042d06b0u);
    uint32_t z0 = m_ld32(m, zv + 0u);
    uint32_t z1 = m_ld32(m, zv + 4u);
    uint32_t z2 = m_ld32(m, zv + 8u);
    m_st32(m, x22 + 0x18u, z0);
    m_st32(m, x22 + 0x1cu, z1);
    m_st32(m, x22 + 0x20u, z2);
    m_st32(m, x22 + 0x0cu, z0);
    m_st32(m, x22 + 0x10u, z1);
    m_st32(m, x22 + 0x14u, z2);

    int32_t n = (int32_t)m_ld32(m, x20 + 0x18u);
    if (n < 1) return;

    uint32_t arr = m_ldp32(m, x20 + 0x10u);
    uint32_t cap = m_ld32(m, x20 + 8u);
    float w_sum = 0.0f;
    uint32_t has_bit3 = 0u;
    for (int64_t i = 0; i < (int64_t)n; i++) {
        uint32_t ent = ((uint64_t)i < (uint64_t)cap) ? (arr + (uint32_t)i * 0x30u) : arr;
        uint16_t fl  = m_ld16(m, ent + 0x24u);
        if (fl == 0u) continue;
        if ((fl & 0x20u) != 0u && m_ld16(m, ent + 0x28u) != 0xffffu) continue;
        uint32_t sctx = m_ldp32(m, ent + 0x10u);
        if ((m_ld8(m, sctx + 0x7au) & 8u) != 0u) continue;
        w_sum = w_sum + m_ldf32(m, ent + 0x1cu);
        has_bit3 |= (uint32_t)((fl & 8u) >> 3);
    }
    if (w_sum == 0.0f) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x70ull);
    c->sp             = (uint64_t)sp_va;

    float s8 = 1.0f / w_sum;
    float s9 = ((has_bit3 & 1u) != 0u) ? s8 : 1.0f;

    for (int64_t i = 0; i < (int64_t)n; i++) {
        uint32_t cur_arr = m_ldp32(m, x20 + 0x10u);
        uint32_t cur_cap = m_ld32(m, x20 + 8u);
        uint32_t ent     = ((uint64_t)i < (uint64_t)cur_cap) ? (cur_arr + (uint32_t)i * 0x30u) : cur_arr;
        uint16_t fl      = m_ld16(m, ent + 0x24u);
        if (fl == 0u) continue;
        uint8_t ctx_f = m_ld8(m, m_ldp32(m, ent + 0x10u) + 0x7au);
        uint32_t pass_fl;
        if ((has_bit3 & 1u) != 0u) {
            if ((ctx_f & 8u) != 0u) continue;
            pass_fl = (uint32_t)fl;
        } else {
            pass_fl = ((ctx_f & 8u) != 0u) ? ((uint32_t)fl & ~2u) : (uint32_t)fl;
        }

        // Lookup previous clip entry by key [ent + 0x26] in x19
        uint64_t prev_ent = 0ull;
        int32_t prev_cnt = (int32_t)m_ld32(m, x19 + 0x10u);
        if (prev_cnt > 0) {
            uint32_t p_arr = m_ldp32(m, x19 + 8u);
            uint32_t p_cap = m_ld32(m, x19 + 0u);
            uint16_t key   = m_ld16(m, ent + 0x26u);
            for (int64_t j = 0; j < (int64_t)prev_cnt; j++) {
                uint32_t pe = ((uint64_t)j < (uint64_t)p_cap) ? (p_arr + (uint32_t)j * 0x20u) : p_arr;
                if (m_ld16(m, pe + 0x18u) == key) {
                    prev_ent = (uint64_t)pe;
                    break;
                }
            }
        }

        v_setf32_zero_hi(c, 0u, s9);
        v_setf32_zero_hi(c, 1u, s8);
        c->x[0] = (uint64_t)x22;
        c->x[1] = x21;
        c->x[2] = (uint64_t)ent;
        c->x[3] = prev_ent;
        c->x[4] = (uint64_t)(sp_va + 0x10u);
        c->x[5] = (uint64_t)sp_va;
        c->x[6] = (uint64_t)(pass_fl & 0xffffu);
        t43_call_ext(c, hle_game_02f25930, 0x02f25930ull,
                     (has_bit3 & 1u) ? 0x02f257c8ull : 0x02f258c8ull);

        m_stf32(m, x22 + 0x0cu, m_ldf32(m, x22 + 0x0cu) + m_ldf32(m, sp_va + 0x10u));
        m_stf32(m, x22 + 0x10u, m_ldf32(m, x22 + 0x10u) + m_ldf32(m, sp_va + 0x14u));
        m_stf32(m, x22 + 0x14u, m_ldf32(m, x22 + 0x14u) + m_ldf32(m, sp_va + 0x18u));
        m_stf32(m, x22 + 0x18u, m_ldf32(m, x22 + 0x18u) + m_ldf32(m, sp_va + 0x00u));
        m_stf32(m, x22 + 0x1cu, m_ldf32(m, x22 + 0x1cu) + m_ldf32(m, sp_va + 0x04u));
        m_stf32(m, x22 + 0x20u, m_ldf32(m, x22 + 0x20u) + m_ldf32(m, sp_va + 0x08u));

        n = (int32_t)m_ld32(m, x20 + 0x18u);
    }

    c->sp = saved_sp;
}

// A.8: 0x02f32f50 (96i, pure leaf): ASPrevResult::copyFromResult
ACNH_HOT void hle_game_02f32f50(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t x1 = (uint32_t)c->x[1];

    int32_t n0 = (int32_t)m_ld32(m, x1 + 0x18u);
    m_st32(m, x0 + 0x10u, (uint32_t)n0);
    if (n0 >= 1) {
        for (int64_t i = 0; i < (int64_t)n0; ) {
            uint32_t s_cap = m_ld32(m, x1 + 8u);
            uint32_t s_arr = m_ldp32(m, x1 + 0x10u);
            uint32_t src   = ((uint64_t)i < (uint64_t)s_cap) ? (s_arr + (uint32_t)i * 0x30u) : s_arr;
            uint32_t d_cap = m_ld32(m, x0 + 0u);
            uint32_t d_arr = m_ldp32(m, x0 + 8u);
            uint32_t dst   = ((uint64_t)i < (uint64_t)d_cap) ? (d_arr + (uint32_t)i * 0x20u) : d_arr;
            uint64_t p14   = m_ld64(m, m_ldp32(m, m_ldp32(m, src + 0x10u) + 0x70u) + 0x10u);
            m_st64(m, dst + 0x00u, m_ld64(m, src + 0x00u));
            m_st32(m, dst + 0x08u, m_ld32(m, src + 0x08u));
            m_st64(m, dst + 0x10u, p14);
            m_st16(m, dst + 0x18u, m_ld16(m, src + 0x26u));
            n0 = (int32_t)m_ld32(m, x0 + 0x10u);
            i++;
        }
    }

    int32_t n1 = (int32_t)m_ld32(m, x1 + 0x30u);
    m_st32(m, x0 + 0x28u, (uint32_t)n1);
    if (n1 >= 1) {
        for (int64_t i = 0; i < (int64_t)n1; ) {
            uint32_t s_cap = m_ld32(m, x1 + 0x20u);
            uint32_t s_arr = m_ldp32(m, x1 + 0x28u);
            uint32_t src   = ((uint64_t)i < (uint64_t)s_cap) ? (s_arr + (uint32_t)i * 0x28u) : s_arr;
            uint32_t d_cap = m_ld32(m, x0 + 0x18u);
            uint32_t d_arr = m_ldp32(m, x0 + 0x20u);
            uint32_t dst   = ((uint64_t)i < (uint64_t)d_cap) ? (d_arr + (uint32_t)i * 0x18u) : d_arr;
            uint64_t p11   = m_ld64(m, m_ldp32(m, m_ldp32(m, src + 0x10u) + 0x70u) + 0x10u);
            m_st64(m, dst + 0x00u, m_ld64(m, src + 0x00u));
            m_st32(m, dst + 0x08u, m_ld32(m, src + 0x08u));
            m_st64(m, dst + 0x10u, p11);
            n1 = (int32_t)m_ld32(m, x0 + 0x28u);
            i++;
        }
    }

    int32_t n2 = (int32_t)m_ld32(m, x1 + 0x48u);
    m_st32(m, x0 + 0x40u, (uint32_t)n2);
    if (n2 >= 1) {
        for (int64_t i = 0; i < (int64_t)n2; ) {
            uint32_t s_cap = m_ld32(m, x1 + 0x38u);
            uint32_t s_arr = m_ldp32(m, x1 + 0x40u);
            uint32_t src   = ((uint64_t)i < (uint64_t)s_cap) ? (s_arr + (uint32_t)i * 0x28u) : s_arr;
            uint32_t d_cap = m_ld32(m, x0 + 0x30u);
            uint32_t d_arr = m_ldp32(m, x0 + 0x38u);
            uint32_t dst   = ((uint64_t)i < (uint64_t)d_cap) ? (d_arr + (uint32_t)i * 0x18u) : d_arr;
            uint64_t p11   = m_ld64(m, m_ldp32(m, m_ldp32(m, src + 0x10u) + 0x70u) + 0x10u);
            m_st64(m, dst + 0x00u, m_ld64(m, src + 0x00u));
            m_st32(m, dst + 0x08u, m_ld32(m, src + 0x08u));
            m_st64(m, dst + 0x10u, p11);
            n2 = (int32_t)m_ld32(m, x0 + 0x40u);
            i++;
        }
    }
}

// A.9: 0x02f236a0 (88i): ASLayer::updateBlend
ACNH_HOT void hle_game_02f236a0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    float    dt  = v_get_f32(c, 0u);

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x40ull);
    c->sp             = (uint64_t)sp_va;

    m_st64(m, sp_va + 0x00u, m_ld64(m, x19 + 0x18u));
    m_st64(m, sp_va + 0x08u, (uint64_t)x19);

    float s0 = m_ldf32(m, x20 + 0x4cu);
    int32_t n = (int32_t)m_ld32(m, x20 + 0xa0u);
    if (n >= 1) {
        float s1 = m_ldf32(m, x19 + 0xa8u);
        for (int64_t i = 0; i < (int64_t)n; i++) {
            // Exact ARM64: fcmp s1, s0; fcsel s0, s0, s1, le
            if (s1 > s0) s0 = s1;
        }
    }

    uint32_t p90 = m_ldp32(m, x19 + 0x90u);
    if (m_ld8(m, p90 + 0x25u) != 0u) {
        uint32_t p70  = m_ldp32(m, x19 + 0x70u);
        int32_t  slot = (int32_t)(int16_t)m_ld16(m, p70 + 0x5au);
        uint32_t idx  = ((uint32_t)(slot & 0xffff) < 4u) ? (uint32_t)slot : 0u;
        uint64_t node = (slot >= 0) ? m_ld64(m, p70 + (idx << 3)) : 0ull;
        if (node != 0ull) {
            c->x[0] = (uint64_t)p70;
            c->x[1] = (uint64_t)x19;
            c->x[2] = (uint64_t)(int64_t)slot;
            t43_call_sib(c, hle_game_02f38880, 0x02f38880ull, 0x02f23748ull);
            uint64_t ch_ctx = c->x[0];

            uint32_t p70_2 = m_ldp32(m, x19 + 0x70u);
            int32_t  s2    = (int32_t)(int16_t)m_ld16(m, p70_2 + 0x5au);
            uint32_t idx2  = ((uint32_t)(s2 & 0xffff) < 4u) ? (uint32_t)s2 : 0u;
            uint64_t nd2   = m_ld64(m, p70_2 + (idx2 << 3));

            v_setf32_zero_hi(c, 0u, m_ldf32(m, x19 + 0xa8u));
            c->x[0] = nd2;
            c->x[1] = (uint64_t)sp_va;
            c->x[2] = ch_ctx;
            t43_call(c, m_ld64(m, m_ldp32(m, (uint32_t)nd2) + 0x78u), 0x02f23778ull);
            p90 = m_ldp32(m, x19 + 0x90u);
            s0  = u32_to_f32((uint32_t)c->x[0]);
        } else {
            s0 = m_ldf32(m, x19 + 0xa8u);
        }
        m_st8(m, p90 + 0x25u, 0u);
    }

    if (s0 > 0.0f) {
        v_setf32_zero_hi(c, 0u, s0);
        c->x[0] = (uint64_t)(x19 + 0x7cu);
        t43_call_sib(c, hle_game_02f26620, 0x02f26620ull, 0x02f2379cull);
        if (m_ldf32(m, x19 + 0x88u) < 1.0f) {
            m_st32(m, x20 + 0xb0u, m_ld32(m, x20 + 0xb0u) | 1u);
        }
    }

    v_setf32_zero_hi(c, 0u, dt);
    c->x[0] = (uint64_t)(x19 + 0x7cu);
    t43_call_sib(c, hle_game_02f26690, 0x02f26690ull, 0x02f237c4ull);

    if (m_ldf32(m, x19 + 0x88u) >= 1.0f) {
        uint32_t ev = m_ldp32(m, x19 + 0x90u);
        if (m_ld8(m, ev + 0x24u) != 0u) {
            c->x[0] = (uint64_t)ev;
            c->x[1] = 0ull;
            c->x[2] = 1ull;
            t43_call_sib(c, hle_game_02f2b530, 0x02f2b530ull, 0x02f237ecull);
        }
    }

    c->sp = saved_sp;
}

// Helper for SafeString assureTerminationImpl_ virtual call (skips 1-insn no-op 0x010019c0)
ACNH_ALWAYS_INLINE void t43_ss_term(Cpu *c, uint32_t ss_va, uint64_t ret_lr) {
    uint64_t fn = m_ld64(c->mem, m_ldp32(c->mem, ss_va) + 0x18u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(fn == 0x010019c0ull, 1)) return;
#endif
    c->x[0] = (uint64_t)ss_va;
    t43_call(c, fn, ret_lr);
}

// A.10: 0x02f37c50 (159i): ASNode::collectTags
ACNH_HOT void hle_game_02f37c50(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];

    uint32_t res = m_ldp32(m, x20 + 0x10u);
    uint32_t nid = (uint32_t)m_ld16(m, x20 + 0x0au);
    int32_t  w8  = (int32_t)(m_ld32(m, res + 0x38u) - 1u);
    int32_t  w9  = (int32_t)m_ld32(m, m_ldp32(m, res + 8u) + 0x10u);
    if (w8 > w9 && (uint32_t)(w9 + 1) == nid) {
        return;
    }

    c->x[0] = (uint64_t)res;
    c->x[1] = (uint64_t)nid;
    t43_call_sib(c, hle_game_02f2de00, 0x02f2de00ull, 0x02f37ca4ull);
    if ((int32_t)(uint32_t)c->x[0] < 1) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x1b0ull);
    c->sp             = (uint64_t)sp_va;
    // x29 = sp_va + 0x1a0; x29 - 0x68 = sp_va + 0x138
    uint32_t ss_tag   = sp_va + 0x138u;
    uint32_t ss_cur   = sp_va + 0x20u;

    uint8_t  nul_ch = m_ld8(m, m_ldp32(m, 0x042d0660u));
    uint64_t vt_ss  = m_ld64(m, 0x042d0668u) + 0x10ull;
    uint64_t vt_buf = m_ld64(m, 0x042d0670u) + 0x10ull;
    uint64_t vt_f   = m_ld64(m, 0x042d07a0u) + 0x10ull;

    for (int32_t w21 = 0; ; ) {
        c->x[0] = m_ld64(m, x20 + 0x10u);
        c->x[1] = (uint64_t)m_ld16(m, x20 + 0x0au);
        c->x[2] = (uint64_t)(uint32_t)w21;
        t43_call_sib(c, hle_game_02f2de30, 0x02f2de30ull, 0x02f37d04ull);
        uint64_t tag_p = c->x[0];
        if (tag_p == 0ull) break;

        m_st64(m, ss_tag + 0u, vt_ss);
        m_st64(m, ss_tag + 8u, tag_p);

        int32_t  cnt = (int32_t)m_ld32(m, x19);
        uint32_t dup = 0u;
        if (cnt >= 1) {
            for (int64_t i = 0; i < (int64_t)cnt; ) {
                uint64_t ent_p = ((uint64_t)i < (uint64_t)(uint32_t)cnt)
                                     ? m_ld64(m, m_ldp32(m, x19 + 8u) + ((uint32_t)i << 3))
                                     : 0ull;
                m_st64(m, ss_cur + 0u, vt_ss);
                m_st64(m, ss_cur + 8u, ent_p);

                t43_ss_term(c, ss_tag, 0x02f37d54ull);
                t43_ss_term(c, ss_tag, 0x02f37d64ull);
                uint64_t p_a = m_ld64(m, ss_tag + 8u);
                t43_ss_term(c, ss_cur, 0x02f37d78ull);
                uint64_t p_b = m_ld64(m, ss_cur + 8u);

                if (p_a == p_b) {
                    dup = 1u;
                } else {
                    const uint8_t *sa = m + (uint32_t)m_ld64(m, ss_tag + 8u);
                    const uint8_t *sb = m + (uint32_t)p_b;
                    uint32_t k = 0u;
                    for (;;) {
                        uint8_t ca = sa[k], cb = sb[k];
                        if (ca != cb) break;
                        if (ca == nul_ch) { dup = 1u; break; }
                        ca = sa[k + 1u]; cb = sb[k + 1u];
                        if (ca != cb) break;
                        if (ca == nul_ch) { dup = 1u; break; }
                        ca = sa[k + 2u]; cb = sb[k + 2u];
                        if (ca != cb) break;
                        if (ca == nul_ch) { dup = 1u; break; }
                        k += 3u;
                        if (k > 0x80000u) break;
                    }
                }
                cnt = (int32_t)m_ld32(m, x19);
                i++;
            }
        }

        if (dup == 0u) {
            int32_t cap = (int32_t)m_ld32(m, x19 + 4u);
            if (cnt < cap) {
                m_st64(m, m_ldp32(m, x19 + 8u) + (uint32_t)((int64_t)cnt << 3), tag_p);
                m_st32(m, x19, m_ld32(m, x19) + 1u);
            } else {
                // Cold overflow warning format
                uint32_t sbuf = ss_cur + 0x14u;
                m_st64(m, ss_cur + 0x00u, vt_buf);
                m_st64(m, ss_cur + 0x08u, (uint64_t)sbuf);
                m_st32(m, ss_cur + 0x10u, 0x100u);
                c->x[0] = (uint64_t)ss_cur;
                t43_call(c, 0x02990780ull, 0x02f37e5cull);
                m_st8(m, m_ldp32(m, ss_cur + 8u), nul_ch);
                m_st64(m, ss_cur + 0x00u, vt_f);
                uint32_t hdr = m_ldp32(m, m_ldp32(m, x20 + 0x10u) + 8u);
                int64_t name_va = (int64_t)hdr + (int64_t)(int32_t)m_ld32(m, hdr + 0x24u)
                                               + (int64_t)(int32_t)m_ld32(m, hdr + 8u);
                c->x[0] = (uint64_t)ss_cur;
                c->x[1] = 0x039b23d4ull;
                c->x[2] = (uint64_t)name_va;
                t43_call(c, 0x02990820ull, 0x02f37e94ull);
            }
        }

        w21++;
        c->x[0] = m_ld64(m, x20 + 0x10u);
        c->x[1] = (uint64_t)m_ld16(m, x20 + 0x0au);
        t43_call_sib(c, hle_game_02f2de00, 0x02f2de00ull, 0x02f37ea4ull);
        if (w21 >= (int32_t)(uint32_t)c->x[0]) break;
    }

    c->sp = saved_sp;
}

// ============================================================================
// Group B1 — Hot Un-HLE'd Player/NPC Leaves (7 PCs)
// ============================================================================

// B1.6: 0x01bc5af0 (3i): NetId::copy
ACNH_HOT void hle_game_01bc5af0(Cpu *c) {
    uint8_t *m = c->mem;
    m_st8(m, (uint32_t)c->x[0], m_ld8(m, (uint32_t)c->x[1]));
}

// B1.3: 0x01b8b1a0 (39i, pure leaf — zero stack touch!): ActivePlayer::isActiveFlag
ACNH_ALWAYS_INLINE uint32_t t43_is_active_flag_01b8b1a0(const uint8_t *m, uint32_t x19) {
    uint8_t b = m_ld8(m, x19 + 0x46bu);
    if (b == 0xffu) return 0u;
    int8_t sb = (int8_t)b;
    if (sb == -1) return 0u;
    uint32_t base = x19 + 0x40u;
    uint32_t ea   = (b < 8u) ? (base + ((uint32_t)b << 7)) : base;
    return (uint32_t)((m_ld8(m, ea) >> 3) & 1u);
}

ACNH_HOT void hle_game_01b8b1a0(Cpu *c) {
    c->x[0] = (uint64_t)t43_is_active_flag_01b8b1a0(c->mem, (uint32_t)c->x[0]);
}

// Inlined 0x01da3fc0 (5i): PlayerId::copyValid
ACNH_ALWAYS_INLINE void t43_copy_player_id_01da3fc0(uint8_t *m, uint32_t dst, uint32_t src) {
    uint8_t b = m_ld8(m, src);
    m_st8(m, dst, (b < 8u) ? b : 0xffu);
}

// B1.1: 0x01bc8610 (21i): ActivePlayer::getPlayerId (inlines 0x01b8b1a0 + 0x01da3fc0)
ACNH_HOT void hle_game_01bc8610(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[8];
    uint32_t obj = m_ldp32(m, x20);
    if (t43_is_active_flag_01b8b1a0(m, obj + 8u) != 0u) {
        t43_copy_player_id_01da3fc0(m, x19, m_ldp32(m, x20) + 0x471u);
    } else {
        t43_copy_player_id_01da3fc0(m, x19, m_ldp32(m, 0x042e4e28u));
    }
}

// B1.2: 0x01bc85b0 (21i): ActivePlayer::getNetId (inlines 0x01b8b1a0 + 0x01bc5af0)
ACNH_HOT void hle_game_01bc85b0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[8];
    uint32_t obj = m_ldp32(m, x20);
    if (t43_is_active_flag_01b8b1a0(m, obj + 8u) != 0u) {
        m_st8(m, x19, m_ld8(m, m_ldp32(m, x20) + 0x472u));
    } else {
        m_st8(m, x19, m_ld8(m, m_ldp32(m, 0x042f6348u)));
    }
}

// B1.4: 0x01bc82f0 (21i): ActivePlayer::getNetIdx (called by 0x01cc1b00)
ACNH_HOT void hle_game_01bc82f0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[8];
    uint32_t obj = m_ldp32(m, x20);
    if (t43_is_active_flag_01b8b1a0(m, obj + 8u) != 0u) {
        m_st8(m, x19, m_ld8(m, m_ldp32(m, x20) + 0x473u));
    } else {
        m_st8(m, x19, m_ld8(m, m_ldp32(m, 0x042f6348u)));
    }
}

// B1.5: 0x01bc8790 (16i): ActivePlayer::checkRemote (called by 0x01cc1b00)
ACNH_HOT void hle_game_01bc8790(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t obj = m_ldp32(m, x19);
    if (t43_is_active_flag_01b8b1a0(m, obj + 8u) != 0u) {
        c->x[0] = m_ld64(m, x19 + 0x10u);
        t43_tailcall(c, 0x01bab740ull);
        return;
    }
    c->x[0] = 1ull;
}

// B1.7: 0x01c5f400 (50i): NpcModel::calcOffsetMtx (direct 0x0102e580 + 0-ULP scalar fmaf 3x4)
ACNH_HOT void hle_game_01c5f400(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[8];

    t43_call_ext(c, hle_game_0102e580, 0x0102e580ull, 0x01c5f418ull);

    float tx = m_ldf32(m, x20 + 0x2e4u);
    float ty = m_ldf32(m, x20 + 0x2e8u);
    float tz = m_ldf32(m, x20 + 0x2ecu);

    // Exact ARM64 NEON fmul + fmla + fmla + fadd(bias) across all 3 rows x 4 lanes
    for (uint32_t r = 0u; r < 3u; r++) {
        uint32_t off = x19 + (r << 4);
        float a0 = m_ldf32(m, off + 0u);
        float a1 = m_ldf32(m, off + 4u);
        float a2 = m_ldf32(m, off + 8u);
        float a3 = m_ldf32(m, off + 12u);

        float r0 = 0.0f + fmaf(0.0f, a2, fmaf(0.0f, a1, 1.0f * a0));
        float r1 = 0.0f + fmaf(0.0f, a2, fmaf(1.0f, a1, 0.0f * a0));
        float r2 = 0.0f + fmaf(1.0f, a2, fmaf(0.0f, a1, 0.0f * a0));
        float r3 = a3   + fmaf(tz,   a2, fmaf(ty,   a1, tx   * a0));

        m_stf32(m, off + 0u,  r0);
        m_stf32(m, off + 4u,  r1);
        m_stf32(m, off + 8u,  r2);
        m_stf32(m, off + 12u, r3);
    }
}

// ============================================================================
// Group B2 — 0x01bec4b0 (Villager P2/P3) Hot Callees (13 PCs)
// ============================================================================

// Inlined 0x01da4020 (11i): PlayerId::isValid (b <= 7)
ACNH_ALWAYS_INLINE uint32_t t43_is_valid_player_id_01da4020(const uint8_t *m, uint32_t addr) {
    uint8_t b = m_ld8(m, addr);
    return (b <= 7u) ? 1u : 0u;
}

// B2.13: 0x01da3fb0 (3i): PlayerId::initInvalid
ACNH_HOT void hle_game_01da3fb0(Cpu *c) {
    m_st8(c->mem, (uint32_t)c->x[0], 0xffu);
}

// B2.9: 0x01bc5b00 (2i): NetId::set
ACNH_HOT void hle_game_01bc5b00(Cpu *c) {
    m_st8(c->mem, (uint32_t)c->x[0], (uint8_t)c->x[1]);
}

// B2.11: 0x01e6f120 (37i, pure leaf): PlayerMgr::getActorId
ACNH_HOT void hle_game_01e6f120(Cpu *c) {
    const uint8_t *m = c->mem;
    uint8_t b = m_ld8(m, (uint32_t)c->x[0]);
    uint32_t p_res = m_ldp32(m, 0x042d1c88u);
    if (b <= 7u) {
        uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d3e00u));
        if (mgr != 0u) {
            p_res = mgr + 0xc64u + ((uint32_t)b << 2);
        }
    }
    c->x[0] = (uint64_t)m_ld32(m, p_res);
}

// B2.6: 0x01e664a0 (78i): PlayerIter::matchSlot
ACNH_HOT void hle_game_01e664a0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];

    t43_call(c, 0x01eab820ull, 0x01e664b8ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)x19;
        t43_call(c, 0x01e25e00ull, 0x01e664c4ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = 0ull;
            return;
        }
    }

    uint32_t mask = m_ld32(m, x20 + 4u);
    int matched = 0;
    if ((mask & 7u) == 7u) {
        c->x[0] = (uint64_t)x19;
        c->x[1] = 2ull;
        t43_call(c, 0x01eaac40ull, 0x01e664f4ull);
        if ((c->x[0] & 1ull) == 0ull) {
            c->x[0] = 0ull;
            return;
        }
        matched = 1;
    } else {
        if ((mask & 1u) != 0u) {
            c->x[0] = (uint64_t)x19;
            t43_call(c, 0x01eaace0ull, 0x01e66514ull);
            if ((c->x[0] & 1ull) != 0ull) {
                matched = 1;
            } else {
                mask = m_ld32(m, x20 + 4u);
            }
        }
        if (!matched && (mask & 2u) != 0u) {
            c->x[0] = (uint64_t)x19;
            t43_call(c, 0x01eaaeb0ull, 0x01e66528ull);
            if ((c->x[0] & 1ull) != 0ull) {
                matched = 1;
            } else {
                mask = m_ld32(m, x20 + 4u);
            }
        }
        if (!matched) {
            if ((mask & 4u) == 0u) {
                c->x[0] = 0ull;
                return;
            }
            c->x[0] = (uint64_t)x19;
            t43_call(c, 0x01eaae10ull, 0x01e6654cull);
            if ((c->x[0] & 1ull) == 0ull) {
                c->x[0] = 0ull;
                return;
            }
        }
    }

    if (m_ld8(m, x20 + 8u) == 0u) {
        c->x[0] = 1ull;
        return;
    }

    c->x[0] = (uint64_t)x19;
    t43_call_sib(c, hle_game_01e6f120, 0x01e6f120ull, 0x01e66560ull);
    if ((uint32_t)c->x[0] == 0u) {
        c->x[0] = 0ull;
        return;
    }

    if ((m_ld8(m, x20 + 4u) & 2u) == 0u) {
        c->x[0] = 1ull;
        return;
    }

    c->x[0] = (uint64_t)x19;
    t43_call(c, 0x01eaaeb0ull, 0x01e66594ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = 1ull;
        return;
    }

    c->x[0] = (uint64_t)x19;
    t43_call(c, 0x01e71e00ull, 0x01e665a0ull);
    c->x[0] = (m_ld16(m, (uint32_t)c->x[0] + 3u) != 0u) ? 1ull : 0ull;
}

// B2.5: 0x01e665e0 (66i): PlayerIter::ctor
ACNH_HOT void hle_game_01e665e0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w21 = (uint32_t)c->x[1];
    uint32_t w20 = (uint32_t)c->x[2];
    uint8_t  w22 = (uint8_t)(c->x[3] & 1ull);

    m_st32(m, x19 + 4u, w21);
    m_st8(m,  x19 + 8u, w22);
    m_st8(m,  x19 + 0u, 0xffu);

    if ((w20 & 1u) == 0u) return;

    static const uint64_t k_lr_match[8] = {
        0x01e6662cull, 0x01e66644ull, 0x01e66658ull, 0x01e6666cull,
        0x01e66680ull, 0x01e66694ull, 0x01e666a8ull, 0x01e666bcull
    };
    uint32_t tbl = m_ldp32(m, 0x042e4e28u);
    for (uint32_t i = 0u; i < 8u; i++) {
        uint32_t slot = tbl + i;
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)slot;
        t43_call_sib(c, hle_game_01e664a0, 0x01e664a0ull, k_lr_match[i]);
        if ((c->x[0] & 1ull) != 0ull) {
            uint8_t v = (t43_is_valid_player_id_01da4020(m, slot) != 0u) ? m_ld8(m, slot) : 0xffu;
            m_st8(m, x19, v);
            return;
        }
    }
}

// B2.1: 0x01e669c0 (5i): PlayerIter::begin
ACNH_HOT void hle_game_01e669c0(Cpu *c) {
    c->x[0] = c->x[8];
    c->x[1] = 7ull;
    c->x[2] = 1ull;
    c->x[3] = 1ull;
    t43_tail_sib(c, hle_game_01e665e0, 0x01e665e0ull);
}

// B2.2: 0x01e669e0 (15i, pure leaf): PlayerIter::end
ACNH_HOT void hle_game_01e669e0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[8];
    m_st32(m, x19 + 4u, 7u);
    m_st8(m,  x19 + 8u, 1u);
    m_st8(m,  x19 + 0u, 0xffu);
}

// B2.3: 0x01e669b0 (1i, pure leaf): PlayerIter::deref
ACNH_HOT void hle_game_01e669b0(Cpu *c) {
    (void)c;
}

// B2.4: 0x01e66810 (53i): PlayerIter::next
ACNH_HOT void hle_game_01e66810(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    if (t43_is_valid_player_id_01da4020(m, x19) == 0u) {
        c->x[0] = (uint64_t)x19;
        return;
    }

    uint32_t cur = (uint32_t)m_ld8(m, x19);
    // Since cur <= 7 here (valid), next = cur + 1
    uint32_t next = cur + 1u;
    if (next == 8u) {
        m_st8(m, x19, 0xffu);
        c->x[0] = (uint64_t)x19;
        return;
    }

    uint32_t tbl = m_ldp32(m, 0x042e4e28u);
    for (uint32_t i = next; i < 8u; i++) {
        uint32_t slot = tbl + i;
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)slot;
        t43_call_sib(c, hle_game_01e664a0, 0x01e664a0ull, 0x01e668a0ull);
        if ((c->x[0] & 1ull) != 0ull) {
            uint8_t v = (t43_is_valid_player_id_01da4020(m, slot) != 0u) ? m_ld8(m, slot) : 0xffu;
            m_st8(m, x19, v);
            c->x[0] = (uint64_t)x19;
            return;
        }
    }

    m_st8(m, x19, 0xffu);
    c->x[0] = (uint64_t)x19;
}

// B2.7: 0x01c1e950 (23i): NpcAct::checkState
ACNH_HOT void hle_game_01c1e950(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t p08 = m_ldp32(m, x19 + 8u);
    c->x[0] = (uint64_t)p08;
    t43_call(c, m_ld64(m, m_ldp32(m, p08) + 0x170u), 0x01c1e970ull);
    if ((c->x[0] & 1ull) == 0u) return;
    uint32_t st = m_ld32(m, x19 + 0x7768u) - 3u;
    if (st < 5u) return;
    c->x[0] = (uint64_t)x19;
    t43_tailcall(c, m_ld64(m, m_ldp32(m, x19) + 0x90u));
}

// B2.8: 0x01cc1b00 (45i): NpcTalk::isTargetLocal
ACNH_HOT void hle_game_01cc1b00(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = m_ldp32(m, m_ldp32(m, 0x042d0df0u));

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x30ull);
    c->sp             = (uint64_t)sp_va;

    c->x[0] = (uint64_t)x19;
    c->x[8] = (uint64_t)(sp_va + 8u);
    t43_call_sib(c, hle_game_01bc82f0, 0x01bc82f0ull, 0x01cc1b2cull);

    uint32_t b5 = m_ld8(m, x20 + 5u);
    uint32_t b6 = m_ld8(m, x20 + 6u);
    uint32_t w1 = (b5 >> 2) | (b6 << 6);
    c->x[0] = (uint64_t)sp_va;
    c->x[1] = (uint64_t)w1;
    t43_call_sib(c, hle_game_01bc5b00, 0x01bc5b00ull, 0x01cc1b44ull);

    uint8_t b7 = m_ld8(m, x20 + 7u);
    uint32_t kind = ((uint32_t)(b7 >> 4) & 3u) - 1u;
    uint32_t res;
    if (kind < 3u) {
        res = ((b7 & 0x10u) == 0u) ? 1u : 0u;
    } else {
        uint8_t v0 = m_ld8(m, sp_va);
        uint8_t v8 = m_ld8(m, sp_va + 8u);
        if (v0 == v8) {
            res = 1u;
        } else if (v0 == m_ld8(m, m_ldp32(m, 0x042d5038u))) {
            c->x[0] = (uint64_t)x19;
            t43_call_sib(c, hle_game_01bc8790, 0x01bc8790ull, 0x01cc1b98ull);
            res = (uint32_t)c->x[0] & 1u;
        } else {
            res = 0u;
        }
    }

    c->x[0] = (uint64_t)(res & 1u);
    c->sp   = saved_sp;
}

// B2.10: 0x01e76cd0 (2i): PlayerNet::getSlotPtr
ACNH_HOT void hle_game_01e76cd0(Cpu *c) {
    c->x[1] = 1ull;
    t43_tailcall(c, 0x01eaa590ull);
}

// B2.12: 0x01c8ccb0 (6i): NpcState::requestTalk
ACNH_HOT void hle_game_01c8ccb0(Cpu *c) {
    c->x[1] = (uint64_t)(uint32_t)c->x[1];
    c->x[2] = (uint64_t)(uint32_t)c->x[2];
    c->x[3] = m_ld64(c->mem, 0x042d9328u);
    c->x[4] = 0ull;
    t43_tailcall(c, 0x01c8c920ull);
}

// ============================================================================
// Registration table (50 PCs across Group A + Group B1 + Group B2)
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t43_as_npc_hot_table[] = {
    // Group A — ASController Core Engine Callees & Leaves (30 PCs)
    { 0x02f3e380u, hle_game_02f3e380, "game_02f3e380_ASStateNode_update" },
    { 0x02f37800u, hle_game_02f37800, "game_02f37800_ASBlendNode_updateWeights" },
    { 0x02f35f90u, hle_game_02f35f90, "game_02f35f90_ASStateNode_switchChildWeights" },
    { 0x02f40ea0u, hle_game_02f40ea0, "game_02f40ea0_ASClipNode_evalClip" },
    { 0x02f40d80u, hle_game_02f40d80, "game_02f40d80_ASClipNode_update" },
    { 0x02f3ecc0u, hle_game_02f3ecc0, "game_02f3ecc0_ASSelectorNode_update" },
    { 0x02f246a0u, hle_game_02f246a0, "game_02f246a0_ASClipList_collectFromResult" },
    { 0x02f25630u, hle_game_02f25630, "game_02f25630_ASRootMotion_accumulate" },
    { 0x02f32f50u, hle_game_02f32f50, "game_02f32f50_ASPrevResult_copyFromResult" },
    { 0x02f236a0u, hle_game_02f236a0, "game_02f236a0_ASLayer_updateBlend" },
    { 0x02f37c50u, hle_game_02f37c50, "game_02f37c50_ASNode_collectTags" },
    { 0x02f34b80u, hle_game_02f34b80, "game_02f34b80_ASNode_deactivateTree" },
    { 0x02f38790u, hle_game_02f38790, "game_02f38790_ASNodeCtx_reset" },
    { 0x02f38730u, hle_game_02f38730, "game_02f38730_ASNode_evalThunk" },
    { 0x02f38760u, hle_game_02f38760, "game_02f38760_ASNode_updateNop" },
    { 0x02f38770u, hle_game_02f38770, "game_02f38770_ASNode_deactivateNop" },
    { 0x02f38780u, hle_game_02f38780, "game_02f38780_ASNode_getDefaultNeg1" },
    { 0x02f38880u, hle_game_02f38880, "game_02f38880_ASNodeCtx_getChildCtx" },
    { 0x02f24480u, hle_game_02f24480, "game_02f24480_ASLayer_getClipState" },
    { 0x02f23620u, hle_game_02f23620, "game_02f23620_ASLayer_evalIntParam" },
    { 0x02f24560u, hle_game_02f24560, "game_02f24560_ASLayer_evalBoolParam" },
    { 0x02f37ed0u, hle_game_02f37ed0, "game_02f37ed0_ASNode_getUserTagOffset" },
    { 0x02f2de90u, hle_game_02f2de90, "game_02f2de90_ASRes_getNodeTagOffset" },
    { 0x02f2a7e0u, hle_game_02f2a7e0, "game_02f2a7e0_ASClipState_getNormFrame" },
    { 0x02f38490u, hle_game_02f38490, "game_02f38490_ASNode_shouldEmitEvents" },
    { 0x02f26620u, hle_game_02f26620, "game_02f26620_ASBlendTimer_start" },
    { 0x02f26690u, hle_game_02f26690, "game_02f26690_ASBlendTimer_step" },
    { 0x02f2de00u, hle_game_02f2de00, "game_02f2de00_ASRes_getNodeTagCount" },
    { 0x02f2de30u, hle_game_02f2de30, "game_02f2de30_ASRes_getNodeTag" },
    { 0x02f2b530u, hle_game_02f2b530, "game_02f2b530_ASLayerEvent_notifyBlendDone" },
    // Group B1 — Hot Player/NPC Leaves (7 PCs)
    { 0x01bc8610u, hle_game_01bc8610, "game_01bc8610_ActivePlayer_getPlayerId" },
    { 0x01bc85b0u, hle_game_01bc85b0, "game_01bc85b0_ActivePlayer_getNetId" },
    { 0x01b8b1a0u, hle_game_01b8b1a0, "game_01b8b1a0_ActivePlayer_isActiveFlag" },
    { 0x01bc82f0u, hle_game_01bc82f0, "game_01bc82f0_ActivePlayer_getNetIdx" },
    { 0x01bc8790u, hle_game_01bc8790, "game_01bc8790_ActivePlayer_checkRemote" },
    { 0x01bc5af0u, hle_game_01bc5af0, "game_01bc5af0_NetId_copy" },
    { 0x01c5f400u, hle_game_01c5f400, "game_01c5f400_NpcModel_calcOffsetMtx" },
    // Group B2 — 0x01bec4b0 Hot Callees (13 PCs)
    { 0x01e669c0u, hle_game_01e669c0, "game_01e669c0_PlayerIter_begin" },
    { 0x01e669e0u, hle_game_01e669e0, "game_01e669e0_PlayerIter_end" },
    { 0x01e669b0u, hle_game_01e669b0, "game_01e669b0_PlayerIter_deref" },
    { 0x01e66810u, hle_game_01e66810, "game_01e66810_PlayerIter_next" },
    { 0x01e665e0u, hle_game_01e665e0, "game_01e665e0_PlayerIter_ctor" },
    { 0x01e664a0u, hle_game_01e664a0, "game_01e664a0_PlayerIter_matchSlot" },
    { 0x01c1e950u, hle_game_01c1e950, "game_01c1e950_NpcAct_checkState" },
    { 0x01cc1b00u, hle_game_01cc1b00, "game_01cc1b00_NpcTalk_isTargetLocal" },
    { 0x01bc5b00u, hle_game_01bc5b00, "game_01bc5b00_NetId_set" },
    { 0x01e76cd0u, hle_game_01e76cd0, "game_01e76cd0_PlayerNet_getSlotPtr" },
    { 0x01e6f120u, hle_game_01e6f120, "game_01e6f120_PlayerMgr_getActorId" },
    { 0x01c8ccb0u, hle_game_01c8ccb0, "game_01c8ccb0_NpcState_requestTalk" },
    { 0x01da3fb0u, hle_game_01da3fb0, "game_01da3fb0_PlayerId_initInvalid" },
};

const uint32_t g_game_hot_hle_t43_as_npc_hot_count = (uint32_t)(
    sizeof(g_game_hot_hle_t43_as_npc_hot_table) /
    sizeof(g_game_hot_hle_t43_as_npc_hot_table[0]));

const GameHotHleEntry *game_hot_hle_t43_as_npc_hot_entries(uint32_t *out_count) {
    if (out_count != NULL) {
        *out_count = g_game_hot_hle_t43_as_npc_hot_count;
    }
    return g_game_hot_hle_t43_as_npc_hot_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t43_as_npc_hot_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t43_as_npc_hot_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t43_as_npc_hot_table[i].guest_pc,
                     g_game_hot_hle_t43_as_npc_hot_table[i].fn,
                     g_game_hot_hle_t43_as_npc_hot_table[i].name);
    }
}
#endif
