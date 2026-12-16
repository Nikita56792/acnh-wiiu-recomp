// Native C HLE implementations of Tier-24 ACNH v1.0.0 DAY1_FREE_ROAM
// Phase-1 Workhorses, Island Wait/Field Collision & Core Hotspots:
//
// Cluster A — Island Wait / Field Collision & Core Hotspots (other + cpuprof/pc):
//   1. 0x0115f290: FieldCol::playerGroundSolve (146 insns, 3.3% of ALL island wait samples,
//                  direct callee of 0x011549b0 in t23_world.c)
//                  - Direct-calls hle_game_0115e120 and hle_game_0118b470 (2x)
//   2. 0x029daa30: sead::GfxBuffer::copyStridedRows (88 insns, 0.6% cpuprof/pc)
//                  - Replaces unrolled word-by-word guest copy with native memcpy per row
//   3. 0x02990780: sead::BufferedSafeString::assureTerm (5 insns, 1.0% cpuprof/pc, pure leaf)
//   4. 0x01fe8ab0: BitFlag::testGlobal (31 insns, 0.5% cpuprof/pc, pure leaf)
//   5. 0x0152b260: FieldPos::ctorDefault (5 insns, 0.5% cpuprof/pc, pure leaf)
//
// Cluster B — DAY1_FREE_ROAM Phase-1 Workhorses & 0x01bec1f0 / 0x017bde90 Callees:
//   6. 0x01c1e2e0: NpcAct::calcPhase1 (156 insns, direct callee of 0x01bec1f0 #2 [p1prof])
//                  - Inlines 0x01da4020 (11i) and direct-calls hle_game_02f06900
//   7. 0x017bdaa0: ActorBase::calcFieldTouch (136 insns, 0.4% self, direct callee of 0x017bde90)
//                  - Eliminates ldarb atomic barrier, direct-calls hle_game_01e6fb50 (2x) and
//                    hle_game_0152b280 (2x), skips 2x 1-insn no-op 0x0152b3e0
//   8. 0x01c79240: Npc::calcSoundSensor (50 insns, direct callee of 0x01bec1f0 #2 [p1prof])
//                  - Fast-paths [x0+0x50]==0, direct-calls hle_game_01da3fc0 (2x) & hle_game_02f06900
//   9. 0x01be9480: Npc::calcTalkState (66 insns, direct callee of 0x01bec1f0 #2 [p1prof])
//  10. 0x0101c360: Math::sinIdx (13 insns, pure leaf; called by 0x0149a6e0)
//  11. 0x0149a6e0: FieldObj::calcWindSway (76 insns, 0.4% self)
//                  - Direct-calls hle_game_0101c360
//  12. 0x0148f1a0: FieldObj::calcPhase1Fade (102 insns, 0.11 ms/f top-16 [p1prof])
//                  - Skips 3x 1-insn no-op 0x0152b3e0
//  13. 0x011a5770: PlantMgr::calcPhase1 (166 insns, 0.13 ms/f top-16 [p1prof])
//                  - Compact 8-slot loop over 0x011a6990 + tail call 0x01958d80
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso.
// ZERO lwarx/stwcx. or 64-bit atomics emitted in this TU.
// ZERO __thread / TLS variables.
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
#ifdef __WIIU__
extern WiiuMutex *g_t12_npc_p1_ai_mtx;
#else
__attribute__((weak)) WiiuMutex *g_t12_npc_p1_ai_mtx = NULL;
#endif
extern void hle_game_0115e120(Cpu *c);
extern void hle_game_0118b470(Cpu *c);
extern void hle_game_0152b280(Cpu *c);
extern void hle_game_01da3fc0(Cpu *c);
extern void hle_game_01e6fb50(Cpu *c);
extern void hle_game_02f06900(Cpu *c);
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// Forward declaration for intra-TU direct call
void hle_game_0101c360(Cpu *c);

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

ACNH_ALWAYS_INLINE int64_t t24_fcvtzs_f32_i64(float f) {
    uint32_t bits = f32_to_u32(f);
    if ((bits & 0x7fffffffu) > 0x7f800000u) return 0; // NaN
    if (f >= 9223372036854775808.0f) return INT64_MAX;
    if (f <= -9223372036854775808.0f) return INT64_MIN;
    return (int64_t)f;
}

ACNH_ALWAYS_INLINE float t24_fsqrt_f32(float x) {
    uint32_t bits = f32_to_u32(x);
    if ((bits & 0x7fffffffu) == 0u) return x; // preserve -0.0f / +0.0f
    if (bits > 0x80000000u && (bits & 0x7fffffffu) <= 0x7f800000u) {
        return u32_to_f32(0x7fc00000u);
    }
    if ((bits & 0x7fffffffu) > 0x7f800000u) {
        return u32_to_f32(bits | 0x00400000u);
    }
    return sqrtf(x);
}

static __attribute__((noinline)) void t24_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

static __attribute__((noinline)) void t24_tailcall(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t24_call_0101c360(Cpu *c, uint64_t ret_lr) { (void)ret_lr; hle_game_0101c360(c); }
ACNH_ALWAYS_INLINE void t24_call_0115e120(Cpu *c, uint64_t ret_lr) { (void)ret_lr; hle_game_0115e120(c); }
ACNH_ALWAYS_INLINE void t24_call_0118b470(Cpu *c, uint64_t ret_lr) { (void)ret_lr; hle_game_0118b470(c); }
ACNH_ALWAYS_INLINE void t24_call_0152b280(Cpu *c, uint64_t ret_lr) { (void)ret_lr; hle_game_0152b280(c); }
ACNH_ALWAYS_INLINE void t24_call_01da3fc0(Cpu *c, uint64_t ret_lr) { (void)ret_lr; hle_game_01da3fc0(c); }
ACNH_ALWAYS_INLINE void t24_call_01e6fb50(Cpu *c, uint64_t ret_lr) { (void)ret_lr; hle_game_01e6fb50(c); }
ACNH_ALWAYS_INLINE void t24_call_02f06900(Cpu *c, uint64_t ret_lr) { (void)ret_lr; hle_game_02f06900(c); }
#else
ACNH_ALWAYS_INLINE void t24_call_0101c360(Cpu *c, uint64_t ret_lr) { (void)ret_lr; hle_game_0101c360(c); }
ACNH_ALWAYS_INLINE void t24_call_0115e120(Cpu *c, uint64_t ret_lr) { t24_call(c, 0x0115e120ull, ret_lr); }
ACNH_ALWAYS_INLINE void t24_call_0118b470(Cpu *c, uint64_t ret_lr) { t24_call(c, 0x0118b470ull, ret_lr); }
ACNH_ALWAYS_INLINE void t24_call_0152b280(Cpu *c, uint64_t ret_lr) { t24_call(c, 0x0152b280ull, ret_lr); }
ACNH_ALWAYS_INLINE void t24_call_01da3fc0(Cpu *c, uint64_t ret_lr) { t24_call(c, 0x01da3fc0ull, ret_lr); }
ACNH_ALWAYS_INLINE void t24_call_01e6fb50(Cpu *c, uint64_t ret_lr) { t24_call(c, 0x01e6fb50ull, ret_lr); }
ACNH_ALWAYS_INLINE void t24_call_02f06900(Cpu *c, uint64_t ret_lr) { t24_call(c, 0x02f06900ull, ret_lr); }
#endif

// ============================================================================
// 1. 0x0115f290: FieldCol::playerGroundSolve (146 insns, 3.3% island wait)
// ============================================================================
ACNH_HOT void hle_game_0115f290(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x20_mgr = (uint32_t)c->x[0];
    uint32_t x19_ctx = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)sp;

    // 0x0115f2b8: bl 0x115e120(x0, x1)
    t24_call_0115e120(c, 0x0115f2bcull);

    float s9 = m_ldf32(m, x19_ctx + 0xd8u);
    float s8 = m_ldf32(m, x19_ctx + 0xe0u);
    float sum_sq = (s9 * s9) + (s8 * s8);
    float len = t24_fsqrt_f32(sum_sq);

    m_stf32(m, sp + 0x18u, s9);
    m_stf32(m, sp + 0x1cu, s8);

    // 0x0115f2d4: fcmp s0, s0; b.vc 0x115f2e8 -> if NaN, call 0x320e570(sum_sq)
    if (len != len) {
        v_set_f32_zero_hi(c, 0u, sum_sq);
        t24_call(c, 0x0320e570ull, 0x0115f2e8ull);
        len = v_get_f32(c, 0u);
    }

    uint32_t x22 = x19_ctx + 0x4c98u;
    const float eps_pos = u32_to_f32(0x34000000u); // 1.1920928955078125e-07f
    const float eps_neg = u32_to_f32(0xb4000000u); // -1.1920928955078125e-07f

    // 0x0115f2f0..0x0115f308: enter 0x115f30c iff !(len <= eps_pos) || !(len >= eps_neg)
    if (!(len <= eps_pos) || !(len >= eps_neg)) {
        int32_t count = (int32_t)m_ld32(m, x19_ctx + 0xe4u);
        if (count > 1) {
            uint32_t count_m1 = (uint32_t)count - 1u;
            float inv = 1.0f / len;
            float nx = s9 * inv;
            float nz = s8 * inv;
            m_stf32(m, sp + 0x18u, nx);
            m_stf32(m, sp + 0x1cu, nz);
            c->x[0] = (uint64_t)x20_mgr;
            c->x[1] = (uint64_t)x19_ctx;
            c->x[2] = (uint64_t)(sp + 0x18u);
            c->x[3] = 0ull;
            c->x[4] = (uint64_t)count_m1;
            t24_call(c, 0x0115e200ull, 0x0115f340ull);
        }
    }

    uint32_t pos_ptr = x19_ctx + 8u;
    float orig_x = m_ldf32(m, pos_ptr);
    float orig_z = m_ldf32(m, pos_ptr + 8u);
    int32_t n = (int32_t)m_ld32(m, pos_ptr + 0xdcu);
    uint32_t orig_y_bits = m_ld32(m, pos_ptr + 4u);

    float cur_x = orig_x;
    float cur_z = orig_z;

    if (n >= 1) {
        uint32_t arr_base = x19_ctx + 0xe8u;
        uint32_t cur_elem = arr_base;
        for (int64_t i = 0; i < (int64_t)n; i++) {
            uint32_t elem = ((uint64_t)i < 0x40ull) ? cur_elem : arr_base;
            if (m_ld8(m, x22) != 0u || (m_ld8(m, elem + 0x54u) & 0x08u) == 0u) {
                if (m_ld8(m, x22 + 2u) != 0u || (m_ld8(m, elem + 0x54u) & 0x10u) == 0u) {
                    c->x[1] = (uint64_t)x19_ctx;
                    c->x[2] = 0ull;
                    c->x[3] = (uint64_t)(uint32_t)i;
                    t24_call(c, 0x0115eb20ull, 0x0115f3b0ull);
                    n = (int32_t)m_ld32(m, x19_ctx + 0xe4u);
                }
            }
            cur_elem += 0x90u;
        }
        cur_x = m_ldf32(m, x19_ctx + 8u);
        cur_z = m_ldf32(m, x19_ctx + 0x10u);
    }

    {
        float c_c0 = m_ldf32(m, x19_ctx + 0xc0u);
        float c_c8 = m_ldf32(m, x19_ctx + 0xc8u);
        float c_cc = m_ldf32(m, x19_ctx + 0xccu);
        float c_d4 = m_ldf32(m, x19_ctx + 0xd4u);
        float new_x = cur_x + (c_cc + c_c0);
        float new_z = cur_z + (c_d4 + c_c8);
        m_stf32(m, x19_ctx + 8u, new_x);
        m_stf32(m, x19_ctx + 0x10u, new_z);
        c->x[0] = (uint64_t)pos_ptr;
        c->x[1] = 0ull;
        t24_call_0118b470(c, 0x0115f3fcull);
        float h = v_get_f32(c, 0u);
        float lim = m_ldf32(m, x22 + 0x24u);
        // 0x0115f400: fcmp s1, s0; b.pl skip -> store iff lim < h
        if (lim < h) {
            m_stf32(m, x19_ctx + 0xcu, h);
        }
    }

    n = (int32_t)m_ld32(m, x19_ctx + 0xe4u);
    if (n >= 1) {
        uint32_t arr_base = x19_ctx + 0xe8u;
        uint32_t cur_elem = arr_base;
        for (int64_t i = 0; i < (int64_t)n; i++) {
            uint32_t elem = ((uint64_t)i < 0x40ull) ? cur_elem : arr_base;
            if (m_ld8(m, x22) != 0u || (m_ld8(m, elem + 0x54u) & 0x08u) == 0u) {
                if (m_ld8(m, x22 + 2u) != 0u || (m_ld8(m, elem + 0x54u) & 0x10u) == 0u) {
                    c->x[1] = (uint64_t)x19_ctx;
                    c->x[2] = 1ull;
                    c->x[3] = (uint64_t)(uint32_t)i;
                    t24_call(c, 0x0115eb20ull, 0x0115f464ull);
                    n = (int32_t)m_ld32(m, x19_ctx + 0xe4u);
                }
            }
            cur_elem += 0x90u;
        }
    }

    {
        float c_c8 = m_ldf32(m, x19_ctx + 0xc8u);
        float c_cc = m_ldf32(m, x19_ctx + 0xccu);
        float c_c0 = m_ldf32(m, x19_ctx + 0xc0u);
        float c_d4 = m_ldf32(m, x19_ctx + 0xd4u);
        float dz = c_d4 + c_c8;
        float dx = c_cc + c_c0;
        float fin_x = orig_x + dx;
        float fin_z = orig_z + dz;
        m_stf32(m, x19_ctx + 8u, fin_x);
        m_st32(m, x19_ctx + 0xcu, orig_y_bits);
        m_stf32(m, x19_ctx + 0x10u, fin_z);
        c->x[0] = (uint64_t)pos_ptr;
        c->x[1] = 0ull;
        t24_call_0118b470(c, 0x0115f4acull);
        float h = v_get_f32(c, 0u);
        float lim = m_ldf32(m, x22 + 0x24u);
        if (lim < h) {
            m_stf32(m, x19_ctx + 0xcu, h);
        }
    }

    c->sp = saved_sp;
}

// ============================================================================
// 2. 0x029daa30: sead::GfxBuffer::copyStridedRows (88 insns, 0.6% cpuprof/pc)
//    Wave Q4: Inline vt+0x18 == 0x029da180, bulk memcpy for packed rows, and
//    direct raw uint32_t word copies (zero BE byte-swaps) for 4/8/12/16B rows!
// ============================================================================
ACNH_HOT void hle_game_029daa30(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x0_self = (uint32_t)c->x[0];
    uint32_t x21_dst_base = (uint32_t)c->x[1];
    int32_t  w23_field_idx = (int32_t)(uint32_t)c->x[2];
    uint32_t x20_src = (uint32_t)c->x[3];
    uint32_t w22_start_row = (uint32_t)c->x[4];
    int32_t  w19_row_count = (int32_t)(uint32_t)c->x[5];

    uint32_t vtbl = m_ldp32(m, x0_self);
    uint32_t desc_holder = m_ldp32(m, x0_self + 8u);
    uint32_t x25_descs = m_ldp32(m, desc_holder);
    uint32_t entry_ptr = (uint32_t)((int64_t)x25_descs + (int64_t)w23_field_idx * 12);
    uint32_t w24_type = (uint32_t)m_ld8(m, entry_ptr + 8u);
    uint64_t fn = m_ld64(m, vtbl + 0x18u);

    uint32_t stride_words;
    if (__builtin_expect(fn == 0x029da180ull, 1)) {
        // Inline 0x029da180 (5-insn pure leaf): *(u8*)(0x03a57180 + (w24_type << 2) + 2)
        stride_words = (uint32_t)m_ld8(m, 0x03a57180u + (w24_type << 2) + 2u);
    } else {
        uint64_t saved_sp = c->sp;
        c->sp = saved_sp - 0x50ull;
        c->x[0] = (uint64_t)x0_self;
        c->x[1] = (uint64_t)w24_type;
        t24_call(c, fn, 0x029daa7cull);
        stride_words = (uint32_t)c->x[0] & 0xffu;
        c->sp = saved_sp;
    }

    if (w19_row_count >= 1) {
        uint32_t n_words = (uint32_t)m_ld8(m, 0x03a57180u + (w24_type << 2));
        if (n_words > 0u) {
            uint32_t field_off = (uint32_t)m_ld16(m, entry_ptr + 4u);
            int32_t  start_words = (int32_t)(stride_words * w22_start_row);
            uint32_t dst = (uint32_t)(x21_dst_base + field_off + (uint32_t)(start_words * 4));
            uint32_t src = x20_src;
            uint32_t row_stride_bytes = stride_words << 2;
            uint32_t copy_bytes = n_words << 2;

            // Wave W.6: Fast-path single-row uniform copy (w19_row_count == 1: scalar/vec2/vec3/vec4/mat34/mat44).
            // Bypasses 64-bit overlap math and out-of-line memcpy PLT calls while staying 100% overlap-safe!
            if (__builtin_expect(w19_row_count == 1, 1)) {
                uint8_t *dp = m + dst;
                const uint8_t *sp = m + src;
                if (n_words == 1u) {
                    *(acnh_u32u *)dp = *(const acnh_u32u *)sp;
                    return;
                }
                uint32_t diff = dst - src;
                if (__builtin_expect(diff >= copy_bytes && (uint32_t)(0u - diff) >= copy_bytes, 1)) {
                    if (n_words == 4u) {
                        uint32_t w0 = *(const acnh_u32u *)(sp + 0u);
                        uint32_t w1 = *(const acnh_u32u *)(sp + 4u);
                        uint32_t w2 = *(const acnh_u32u *)(sp + 8u);
                        uint32_t w3 = *(const acnh_u32u *)(sp + 12u);
                        *(acnh_u32u *)(dp + 0u)  = w0;
                        *(acnh_u32u *)(dp + 4u)  = w1;
                        *(acnh_u32u *)(dp + 8u)  = w2;
                        *(acnh_u32u *)(dp + 12u) = w3;
                        return;
                    }
                    if (n_words == 2u) {
                        uint32_t w0 = *(const acnh_u32u *)(sp + 0u);
                        uint32_t w1 = *(const acnh_u32u *)(sp + 4u);
                        *(acnh_u32u *)(dp + 0u) = w0;
                        *(acnh_u32u *)(dp + 4u) = w1;
                        return;
                    }
                    if (n_words == 3u) {
                        uint32_t w0 = *(const acnh_u32u *)(sp + 0u);
                        uint32_t w1 = *(const acnh_u32u *)(sp + 4u);
                        uint32_t w2 = *(const acnh_u32u *)(sp + 8u);
                        *(acnh_u32u *)(dp + 0u) = w0;
                        *(acnh_u32u *)(dp + 4u) = w1;
                        *(acnh_u32u *)(dp + 8u) = w2;
                        return;
                    }
                    if (n_words == 12u) {
                        for (uint32_t o = 0u; o < 48u; o += 16u) {
                            uint32_t w0 = *(const acnh_u32u *)(sp + o + 0u);
                            uint32_t w1 = *(const acnh_u32u *)(sp + o + 4u);
                            uint32_t w2 = *(const acnh_u32u *)(sp + o + 8u);
                            uint32_t w3 = *(const acnh_u32u *)(sp + o + 12u);
                            *(acnh_u32u *)(dp + o + 0u)  = w0;
                            *(acnh_u32u *)(dp + o + 4u)  = w1;
                            *(acnh_u32u *)(dp + o + 8u)  = w2;
                            *(acnh_u32u *)(dp + o + 12u) = w3;
                        }
                        return;
                    }
                    if (n_words == 16u) {
                        for (uint32_t o = 0u; o < 64u; o += 16u) {
                            uint32_t w0 = *(const acnh_u32u *)(sp + o + 0u);
                            uint32_t w1 = *(const acnh_u32u *)(sp + o + 4u);
                            uint32_t w2 = *(const acnh_u32u *)(sp + o + 8u);
                            uint32_t w3 = *(const acnh_u32u *)(sp + o + 12u);
                            *(acnh_u32u *)(dp + o + 0u)  = w0;
                            *(acnh_u32u *)(dp + o + 4u)  = w1;
                            *(acnh_u32u *)(dp + o + 8u)  = w2;
                            *(acnh_u32u *)(dp + o + 12u) = w3;
                        }
                        return;
                    }
                    uint32_t k = 0u;
                    for (; k + 4u <= n_words; k += 4u) {
                        uint32_t o = k << 2;
                        uint32_t w0 = *(const acnh_u32u *)(sp + o + 0u);
                        uint32_t w1 = *(const acnh_u32u *)(sp + o + 4u);
                        uint32_t w2 = *(const acnh_u32u *)(sp + o + 8u);
                        uint32_t w3 = *(const acnh_u32u *)(sp + o + 12u);
                        *(acnh_u32u *)(dp + o + 0u)  = w0;
                        *(acnh_u32u *)(dp + o + 4u)  = w1;
                        *(acnh_u32u *)(dp + o + 8u)  = w2;
                        *(acnh_u32u *)(dp + o + 12u) = w3;
                    }
                    for (; k < n_words; k++) {
                        *(acnh_u32u *)(dp + (k << 2)) = *(const acnh_u32u *)(sp + (k << 2));
                    }
                    return;
                }
                for (uint32_t k = 0u; k < n_words; k++) {
                    *(acnh_u32u *)(dp + (k << 2)) = *(const acnh_u32u *)(sp + (k << 2));
                }
                return;
            }

            uint64_t src_end = (uint64_t)src + (uint64_t)(uint32_t)w19_row_count * (uint64_t)copy_bytes;
            uint64_t dst_end = (uint64_t)dst +
                               (uint64_t)(uint32_t)(w19_row_count - 1) * (uint64_t)row_stride_bytes +
                               (uint64_t)copy_bytes;
            int no_overlap = (dst_end <= (uint64_t)src || src_end <= (uint64_t)dst);

            if (stride_words == n_words) {
                if (__builtin_expect(no_overlap, 1)) {
                    memcpy(m + dst, m + src, (size_t)((uint32_t)w19_row_count * copy_bytes));
                } else {
                    uint32_t total_words = (uint32_t)w19_row_count * n_words;
                    uint8_t *dp = m + dst;
                    const uint8_t *sp = m + src;
                    for (uint32_t k = 0u; k < total_words; k++) {
                        *(acnh_u32u *)(dp + (k << 2)) = *(const acnh_u32u *)(sp + (k << 2));
                    }
                }
            } else if (__builtin_expect(no_overlap, 1)) {
                uint8_t *dp = m + dst;
                const uint8_t *sp = m + src;
                if (n_words == 1u) {
                    for (int32_t r = 0; r < w19_row_count; r++) {
                        *(acnh_u32u *)dp = *(const acnh_u32u *)sp;
                        sp += 4u;
                        dp += row_stride_bytes;
                    }
                } else if (n_words == 2u) {
                    for (int32_t r = 0; r < w19_row_count; r++) {
                        uint32_t w0 = *(const acnh_u32u *)(sp + 0u);
                        uint32_t w1 = *(const acnh_u32u *)(sp + 4u);
                        *(acnh_u32u *)(dp + 0u) = w0;
                        *(acnh_u32u *)(dp + 4u) = w1;
                        sp += 8u;
                        dp += row_stride_bytes;
                    }
                } else if (n_words == 3u) {
                    for (int32_t r = 0; r < w19_row_count; r++) {
                        uint32_t w0 = *(const acnh_u32u *)(sp + 0u);
                        uint32_t w1 = *(const acnh_u32u *)(sp + 4u);
                        uint32_t w2 = *(const acnh_u32u *)(sp + 8u);
                        *(acnh_u32u *)(dp + 0u) = w0;
                        *(acnh_u32u *)(dp + 4u) = w1;
                        *(acnh_u32u *)(dp + 8u) = w2;
                        sp += 12u;
                        dp += row_stride_bytes;
                    }
                } else if (n_words == 4u) {
                    for (int32_t r = 0; r < w19_row_count; r++) {
                        uint32_t w0 = *(const acnh_u32u *)(sp + 0u);
                        uint32_t w1 = *(const acnh_u32u *)(sp + 4u);
                        uint32_t w2 = *(const acnh_u32u *)(sp + 8u);
                        uint32_t w3 = *(const acnh_u32u *)(sp + 12u);
                        *(acnh_u32u *)(dp + 0u)  = w0;
                        *(acnh_u32u *)(dp + 4u)  = w1;
                        *(acnh_u32u *)(dp + 8u)  = w2;
                        *(acnh_u32u *)(dp + 12u) = w3;
                        sp += 16u;
                        dp += row_stride_bytes;
                    }
                } else {
                    for (int32_t r = 0; r < w19_row_count; r++) {
                        memcpy(dp, sp, copy_bytes);
                        sp += copy_bytes;
                        dp += row_stride_bytes;
                    }
                }
            } else {
                for (int32_t r = 0; r < w19_row_count; r++) {
                    if (dst + copy_bytes <= src || src + copy_bytes <= dst) {
                        memcpy(m + dst, m + src, copy_bytes);
                    } else {
                        for (uint32_t k = 0u; k < n_words; k++) {
                            *(acnh_u32u *)(m + dst + (k << 2)) = *(const acnh_u32u *)(m + src + (k << 2));
                        }
                    }
                    src += copy_bytes;
                    dst += row_stride_bytes;
                }
            }
        }
    }
}

// ============================================================================
// 3. 0x02990780 is already provided by game_hot_hle_t3.c (skipped here to avoid duplicate symbol).

// ============================================================================
// 5. 0x01fe8ab0: BitFlag::testGlobal (31 insns, 0.5% cpuprof/pc, pure leaf)
// ============================================================================
ACNH_HOT void hle_game_01fe8ab0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t slot_ptr = m_ldp32(m, 0x042d7b20u);
    int16_t slot = (int16_t)m_ld16(m, slot_ptr);
    if (slot == -1) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t bit = m_ld32(m, (uint32_t)c->x[0]);
    if (bit > 0x18u) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t tbl = m_ldp32(m, 0x042ffd10u);
    uint32_t slot_u16 = (uint32_t)(uint16_t)slot;
    uint32_t addr = (slot_u16 < 0xb4u) ? (tbl + (uint32_t)((int32_t)slot * 4)) : tbl;
    int32_t word_idx = (int32_t)bit >> 5;
    uint32_t word = m_ld32(m, addr + (uint32_t)(word_idx * 4));
    uint32_t mask = 1u << (bit & 31u);
    c->x[0] = ((word & mask) != 0u) ? 1ull : 0ull;
}

// ============================================================================
// 6. 0x0152b260: FieldPos::ctorDefault (5 insns, 0.5% cpuprof/pc, pure leaf)
// ============================================================================
ACNH_HOT void hle_game_0152b260(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint64_t vt = m_ld64(m, 0x042e4368u) + 0x10ull;
    m_st64(m, x0, vt);
    m_st64(m, x0 + 8u, 0ull);
}

// ============================================================================
// 7. 0x01c1e2e0: NpcAct::calcPhase1 (156 insns, direct callee of 0x01bec1f0)
// ============================================================================
ACNH_ALWAYS_INLINE uint32_t t24_inline_01da4020(const uint8_t *m, uint32_t addr) {
    uint32_t w8 = (uint32_t)m_ld8(m, addr) + 1u;
    if ((w8 & 0xffu) > 8u) return 0u;
    return (0x1feu >> w8) & 1u;
}

ACNH_HOT void hle_game_01c1e2e0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x22 = x19 + 0x7768u;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    // 0x01c1e2fc..0x01c1e310: owner = [x19+8]; w21 = [owner+0x5ac]; w20 = owner->vt[+0x170]()
    uint32_t owner = m_ldp32(m, x19 + 8u);
    uint32_t owner_vt = m_ldp32(m, owner);
    uint64_t fn_170 = m_ld64(m, owner_vt + 0x170u);
    uint32_t w21 = m_ld32(m, owner + 0x5acu);
    c->x[0] = (uint64_t)owner;
    t24_call(c, fn_170, 0x01c1e310ull);
    uint32_t w20 = (uint32_t)c->x[0];

    // 0x01c1e314..0x01c1e344
    if ((w21 & 0x8u) == 0u && (w20 & 1u) != 0u) {
        uint64_t flags = m_ld64(m, x19 + 0xab40u) | 0x200000000ull;
        m_st64(m, x19 + 0xab40u, flags);
        uint32_t vt = m_ldp32(m, x19);
        uint64_t fn_68 = m_ld64(m, vt + 0x68u);
        c->x[0] = (uint64_t)x19;
        t24_call(c, fn_68, 0x01c1e33cull);
        flags = m_ld64(m, x19 + 0xab40u) & 0xfffffffdffffffffull;
        m_st64(m, x19 + 0xab40u, flags);
    }

    // 0x01c1e348..0x01c1e354: subs w8, w8, #1; b.lt skip -> store iff (int32_t)orig >= 1
    {
        int32_t orig_timer = (int32_t)m_ld32(m, x22 + 0x3480u);
        if (orig_timer >= 1) {
            m_st32(m, x22 + 0x3480u, (uint32_t)orig_timer - 1u);
        }
    }

    // 0x01c1e358..0x01c1e36c
    if ((uint32_t)(m_ld32(m, x22) - 3u) >= 5u) {
        c->x[0] = m_ld64(m, x19 + 0x18u);
        t24_call(c, 0x01c8ef90ull, 0x01c1e370ull);
    }

    // 0x01c1e370: tbz w20, #0, #0x1c1e520
    if ((w20 & 1u) == 0u) {
        c->x[0] = (uint64_t)x19;
        t24_call(c, 0x01c1e560ull, 0x01c1e528ull);
        c->x[0] = (uint64_t)x19;
        c->sp = saved_sp;
        t24_tailcall(c, 0x01c1e670ull);
        return;
    }

    // 0x01c1e374..0x01c1e3e4
    if ((m_ld8(m, x22 + 0x33dau) & 0x20u) != 0u) {
        uint32_t sub = x19 + 0x7ea0u;
        uint32_t sub_vt = m_ldp32(m, sub);
        uint64_t fn_10 = m_ld64(m, sub_vt + 0x10u);
        c->x[0] = (uint64_t)sub;
        t24_call(c, fn_10, 0x01c1e398ull);
        if ((c->x[0] & 1ull) != 0ull) {
            sub_vt = m_ldp32(m, sub);
            uint64_t fn_0 = m_ld64(m, sub_vt);
            uint32_t dst_slot = x22 + 0x5aau;
            c->x[0] = (uint64_t)sub;
            c->x[1] = (uint64_t)dst_slot;
            t24_call(c, fn_0, 0x01c1e3b4ull);
            if ((c->x[0] & 1ull) == 0ull) {
                c->sp = saved_sp;
                return;
            }
            c->x[0] = m_ld64(m, x19 + 8u);
            c->x[1] = (uint64_t)dst_slot;
            t24_call(c, 0x011ef650ull, 0x01c1e3c4ull);
            uint32_t g_ptr = m_ldp32(m, 0x042d1d60u);
            uint32_t ok = t24_inline_01da4020(m, g_ptr);
            uint8_t val = (ok & 1u) ? m_ld8(m, g_ptr) : 0xffu;
            m_st8(m, dst_slot, val);
        }
    }

    // 0x01c1e3e4..0x01c1e458
    if ((m_ld8(m, x22 + 0x33d9u) & 0x8u) != 0u) {
        uint32_t own = m_ldp32(m, x19 + 8u);
        c->x[0] = (uint64_t)m_ld32(m, own + 0x448u);
        c->x[1] = 1ull;
        t24_call(c, 0x01d1cb80ull, 0x01c1e404ull);
        uint64_t obj = c->x[0];
        if (obj != 0ull) {
            t24_call(c, 0x01d1f870ull, 0x01c1e410ull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = (uint64_t)x19;
                t24_call(c, 0x01c1c380ull, 0x01c1e41cull);
                c->x[0] = obj;
                t24_call(c, 0x01d1f880ull, 0x01c1e424ull);
                if ((uint32_t)(m_ld32(m, x22) - 3u) >= 5u) {
                    uint64_t g_a = m_ld64(m, 0x042d07a8u);
                    uint64_t g_b = m_ld64(m, 0x042d1d60u);
                    c->x[0] = (uint64_t)x19;
                    c->x[1] = g_a;
                    c->x[2] = g_a;
                    c->x[3] = 1ull;
                    c->x[4] = 1ull;
                    c->x[5] = g_b;
                    t24_call(c, 0x01c1ef60ull, 0x01c1e458ull);
                }
            }
        }
    }

    // 0x01c1e458..0x01c1e478
    uint32_t x20_sub = x19 + 0x7760u;
    c->x[0] = (uint64_t)x19;
    t24_call(c, 0x01c1e670ull, 0x01c1e464ull);
    t24_call(c, 0x017bfcd0ull, 0x01c1e468ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)(x19 + 0xab18u);
        t24_call(c, 0x01d49cc0ull, 0x01c1e478ull);
    }

    // 0x01c1e478..0x01c1e4a8: Wave R2 A5 — 0x01ceb1f0 (768-fn callgraph, 0 refs to 0x042f9000) and
    // vt[+0x250] (0x01c20df0 -> 0x01cfa8d0 across all 14 NpcAct vtables; 1,220-fn callgraph, 0 refs
    // to 0x042f9000) are 100% disjoint from global navgrid *(0x042f9000) and run lock-free across Core 0/1/2!
    {
        uint64_t f = m_ld64(m, x22 + 0x33d8u) | 0x2000000ull;
        m_st64(m, x22 + 0x33d8u, f);
        c->x[0] = (uint64_t)(x19 + 0xa8f0u);
        t24_call(c, 0x01ceb1f0ull, 0x01c1e490ull);
        f = m_ld64(m, x22 + 0x33d8u) & 0xfffffffffdffffffull;
        m_st64(m, x22 + 0x33d8u, f);
        uint32_t vt = m_ldp32(m, x19);
        uint64_t fn_250 = m_ld64(m, vt + 0x250u);
        c->x[0] = (uint64_t)x19;
        t24_call(c, fn_250, 0x01c1e4acull);
    }

    // 0x01c1e4ac..0x01c1e4dc: evaluate do_step (incl. pure 2-insn read leaf 0x01c774a0) lock-free!
    int do_step = 1;
    if ((uint32_t)(m_ld32(m, x22) - 3u) <= 4u) {
        uint64_t f = m_ld64(m, x22 + 0x33d8u);
        if (((f >> 0x2c) & 1ull) == 0ull) {
            if (((f >> 0x29) & 1ull) == 0ull) {
                do_step = 0;
            } else {
                c->x[0] = (uint64_t)(x19 + 0x7c10u);
                t24_call(c, 0x01c774a0ull, 0x01c1e4d4ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    do_step = 0;
                }
            }
        }
    }

    // 0x01c1e4dc..0x01c1e50c: Wave Q17.4 + Wave R2 A5 — narrow g_t12_npc_p1_ai_mtx strictly around
    // vt[+0x88] (NpcAct AI selector -> 0x01c451f0/0x01bfc930 -> 0x01c5c200 -> 0x01d3c120 -> 0x025bf840
    // -> 0x025bf150) and 0x02f06900 (StateMachine -> 0x01c5e...), which mutate the unsynchronized
    // singleton global navgrid *(0x042f9000) = 0x04574a28. Zero early returns in this block.
#ifndef GAME_HOT_HLE_STANDALONE
    WiiuMutex *npc_ai_mtx = g_t12_npc_p1_ai_mtx;
    if (npc_ai_mtx) {
        wiiu_mutex_lock(npc_ai_mtx);
    }
#endif

    if (do_step) {
        uint32_t cnt = m_ld32(m, x22 + 0x3544u);
        if (cnt != 0u) {
            m_st32(m, x22 + 0x3544u, cnt - 1u);
        }
        uint32_t vt = m_ldp32(m, x19);
        uint64_t fn_88 = m_ld64(m, vt + 0x88u);
        c->x[0] = (uint64_t)x19;
        t24_call(c, fn_88, 0x01c1e4f8ull);
        uint64_t f = m_ld64(m, x22 + 0x33d8u) & 0xfffffdffffffffffull;
        m_st64(m, x22 + 0x33d8u, f);
    }

    // 0x01c1e504..0x01c1e51c
    c->x[0] = (uint64_t)x20_sub;
    t24_call_02f06900(c, 0x01c1e50cull);

#ifndef GAME_HOT_HLE_STANDALONE
    if (npc_ai_mtx) {
        wiiu_mutex_unlock(npc_ai_mtx);
    }
#endif

    c->x[0] = (uint64_t)x19;
    c->sp = saved_sp;
    t24_tailcall(c, 0x01c1e010ull);
}

// ============================================================================
// 8. 0x017bdaa0: ActorBase::calcFieldTouch (136 insns, 0.4% self, 0x017bde90 callee)
// ============================================================================
ACNH_HOT void hle_game_017bdaa0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t w19 = (uint32_t)c->x[1];
    uint32_t x22 = m_ldp32(m, x20 + 0x68u);
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0xc0ull);
    c->sp = (uint64_t)sp;

    // 0x017bdac8..0x017bdae0
    t24_call_01e6fb50(c, 0x017bdaccull);
    uint32_t cfg = (uint32_t)c->x[0];
    uint32_t p_2a0 = cfg + 0x2a0u;
    uint64_t fn_f0 = m_ld64(m, m_ldp32(m, p_2a0) + 0xf0u);
    c->x[0] = (uint64_t)p_2a0;
    t24_call(c, fn_f0, 0x017bdae0ull);
    float s8_radius = m_ldf32(m, (uint32_t)c->x[0]);

    // 0x017bdae4..0x017bdb14: x21 = [x20+0x60] or static singleton at 0x0449e370
    uint32_t x21 = m_ldp32(m, x20 + 0x60u);
    if (x21 == 0u) {
        if ((m_ld8(m, 0x044a2cb0u) & 1u) == 0u) {
            c->x[0] = 0x044a2cb0ull;
            t24_call(c, 0x0320e3e0ull, 0x017bdc84ull);
            x21 = 0x0449e370u;
            if ((uint32_t)c->x[0] != 0u) {
                c->x[0] = (uint64_t)x21;
                t24_call(c, 0x017cd010ull, 0x017bdc98ull);
                c->x[0] = m_ld64(m, 0x042e8d28u);
                c->x[1] = (uint64_t)x21;
                c->x[2] = 0x0401c000ull;
                t24_call(c, 0x010001c0ull, 0x017bdcb0ull);
                c->x[0] = 0x044a2cb0ull;
                t24_call(c, 0x0320e3f0ull, 0x017bdcbcull);
            }
        } else {
            x21 = 0x0449e370u;
        }
    }

    uint64_t fn_f8 = m_ld64(m, m_ldp32(m, x21) + 0xf8u);
    c->x[0] = (uint64_t)x21;
    t24_call(c, fn_f8, 0x017bdb14ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->sp = saved_sp;
        return;
    }

    // 0x017bdb18..0x017bdb74
    float s9 = s8_radius * u32_to_f32(0x3f733333u); // 0.95f
    float s8_spd = m_ldf32(m, m_ldp32(m, x20 + 0x68u) + 0x2dcu);
    uint32_t pos_ptr = x22 + 0x278u;

    t24_call_01e6fb50(c, 0x017bdb34ull);
    cfg = (uint32_t)c->x[0];
    uint32_t p_750 = cfg + 0x750u;
    fn_f0 = m_ld64(m, m_ldp32(m, p_750) + 0xf0u);
    c->x[0] = (uint64_t)p_750;
    t24_call(c, fn_f0, 0x017bdb48ull);

    float s0_val = m_ldf32(m, (uint32_t)c->x[0]);
    s9 = s9 * u32_to_f32(0x3f7851ecu); // 0.97f
    // 0x017bdb60..0x017bdb68: fneg s1, s0; fcmp s0, #0.0; fcsel s0, s1, s0, lt
    float abs_s0 = !(s0_val >= 0.0f) ? u32_to_f32(f32_to_u32(s0_val) ^ 0x80000000u) : s0_val;
    float s10_thresh = abs_s0 * u32_to_f32(0x3c23d70au); // 0.01f

    // 0x017bdb70..0x017bdb98: min box corner at [sp+0x60], FieldPos at [sp+0x50]
    {
        float px = m_ldf32(m, x22 + 0x278u);
        uint32_t py_bits = m_ld32(m, x22 + 0x27cu);
        float pz = m_ldf32(m, x22 + 0x280u);
        m_stf32(m, sp + 0x60u, px - s9);
        m_st32(m, sp + 0x64u, py_bits);
        m_stf32(m, sp + 0x68u, pz - s9);
        c->x[0] = (uint64_t)(sp + 0x50u);
        c->x[1] = (uint64_t)(sp + 0x60u);
        t24_call_0152b280(c, 0x017bdb9cull);
    }

    // 0x017bdb9c..0x017bdbc4: max box corner at [sp+0x40], FieldPos at [sp+0x30]
    {
        float px = m_ldf32(m, x22 + 0x278u);
        uint32_t py_bits = m_ld32(m, x22 + 0x27cu);
        float pz = m_ldf32(m, x22 + 0x280u);
        m_stf32(m, sp + 0x40u, s9 + px);
        m_st32(m, sp + 0x44u, py_bits);
        m_stf32(m, sp + 0x48u, s9 + pz);
        c->x[0] = (uint64_t)(sp + 0x30u);
        c->x[1] = (uint64_t)(sp + 0x40u);
        t24_call_0152b280(c, 0x017bdbc8ull);
    }

    // 0x017bdbc8..0x017bdbe4: FieldBox ctor at [sp+8] (skips 2x 1-insn no-op 0x0152b3e0)
    c->x[0] = (uint64_t)(sp + 8u);
    c->x[1] = (uint64_t)(sp + 0x50u);
    c->x[2] = (uint64_t)(sp + 0x30u);
    t24_call(c, 0x0152bc00ull, 0x017bdbd8ull);

    // 0x017bdbe8..0x017bdbf4: fcmp s8, s10; b.lt skip -> call iff s8 >= s10
    if (s8_spd >= s10_thresh) {
        c->x[0] = (uint64_t)(sp + 8u);
        t24_call(c, 0x017f1490ull, 0x017bdbf8ull);
    }

    // 0x017bdbf8..0x017bdc50
    {
        uint64_t fn_180 = m_ld64(m, m_ldp32(m, x20) + 0x180u);
        c->x[0] = (uint64_t)x20;
        c->x[1] = 0ull;
        t24_call(c, fn_180, 0x017bdc0cull);
        uint32_t w22_flag = (uint32_t)c->x[0];

        c->x[0] = (uint64_t)(sp + 8u);
        t24_call(c, 0x017f14b0ull, 0x017bdc18ull);
        if ((w22_flag & 1u) != 0u) {
            c->x[1] = (uint64_t)pos_ptr;
            c->x[2] = (uint64_t)(w19 & 1u);
            t24_call(c, 0x017bdd80ull, 0x017bdc28ull);
        }

        uint64_t fn_170 = m_ld64(m, m_ldp32(m, x20) + 0x170u);
        c->x[0] = (uint64_t)x20;
        t24_call(c, fn_170, 0x017bdc38ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)(sp + 8u);
            t24_call(c, 0x017f14f0ull, 0x017bdc44ull);
            if ((w22_flag & 1u) != 0u) {
                c->x[1] = (uint64_t)pos_ptr;
                c->x[2] = (uint64_t)(w19 & 1u);
                t24_call(c, 0x017bdd80ull, 0x017bdc54ull);
            }
        }
    }

    // 0x017bdc54..0x017bdc58
    c->x[0] = (uint64_t)(sp + 8u);
    t24_call(c, 0x0152c0e0ull, 0x017bdc5cull);

    c->sp = saved_sp;
}

// ============================================================================
// 9. 0x01c79240: Npc::calcSoundSensor (50 insns, direct callee of 0x01bec1f0)
// ============================================================================
ACNH_HOT void hle_game_01c79240(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sp;

    if (m_ld32(m, x19 + 0x50u) != 0u) {
        c->x[8] = (uint64_t)(sp + 0x20u);
        t24_call(c, 0x01e66a20ull, 0x01c79264ull);

        c->x[8] = (uint64_t)(sp + 0x10u);
        t24_call(c, 0x01e66a40ull, 0x01c7926cull);

        m_st32(m, x19 + 0x148u, 0u);
        c->x[0] = (uint64_t)sp;
        c->x[1] = (uint64_t)(sp + 0x20u);
        t24_call_01da3fc0(c, 0x01c7927cull);

        m_st8(m, sp + 8u, m_ld8(m, sp + 0x28u));
        m_st32(m, sp + 4u, m_ld32(m, sp + 0x24u));

        c->x[0] = (uint64_t)sp;
        c->x[1] = (uint64_t)(sp + 0x10u);
        t24_call(c, 0x01e66950ull, 0x01c79298ull);

        while ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)sp;
            t24_call(c, 0x01e669b0ull, 0x01c792c0ull);

            uint64_t item = c->x[0];
            c->x[0] = (uint64_t)(sp + 0x38u); // x29 - 8 == sp + 0x38
            c->x[1] = item;
            t24_call_01da3fc0(c, 0x01c792ccull);

            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)(sp + 0x38u);
            t24_call(c, 0x01c79090ull, 0x01c792d8ull);

            float val = v_get_f32(c, 0u);
            float cur = m_ldf32(m, x19 + 0x148u);
            // 0x01c792dc: fcmp s0, s1; b.le next -> store iff val > cur
            if (val > cur) {
                m_stf32(m, x19 + 0x148u, val);
            }

            c->x[0] = (uint64_t)sp;
            t24_call(c, 0x01e66810ull, 0x01c792a8ull);

            c->x[0] = (uint64_t)sp;
            c->x[1] = (uint64_t)(sp + 0x10u);
            t24_call(c, 0x01e66950ull, 0x01c792b4ull);
        }
    }

    c->x[0] = (uint64_t)x19;
    t24_call_02f06900(c, 0x01c792f4ull);
    m_st16(m, x19 + 0x14eu, 0u);

    c->sp = saved_sp;
}

// ============================================================================
// 10. 0x01be9480: Npc::calcTalkState (66 insns, direct callee of 0x01bec1f0)
// ============================================================================
ACNH_HOT void hle_game_01be9480(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = m_ldp32(m, x19 + 0x5a0u);
    if (x20 == 0u) {
        return;
    }

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    // 0x01be9494..0x01be94ac
    {
        uint32_t mgr_ptr = m_ldp32(m, 0x042d3e50u);
        c->x[0] = m_ld64(m, mgr_ptr);
        c->x[1] = (uint64_t)m_ld32(m, x19 + 0x5a8u);
        c->x[2] = 0ull;
        t24_call(c, 0x01cc1ed0ull, 0x01be94b0ull);
    }

    // 0x01be94b0..0x01be94fc
    if (((~((uint32_t)m_ld8(m, x20 + 7u))) & 0x30u) == 0u) {
        uint32_t g_ptr = m_ldp32(m, 0x042d0df0u);
        c->x[0] = m_ld64(m, g_ptr);
        t24_call(c, 0x01bc8790ull, 0x01be94d0ull);
        if ((c->x[0] & 1ull) != 0ull) {
            uint32_t b7 = (uint32_t)m_ld8(m, x20 + 7u);
            uint32_t b8 = (uint32_t)m_ld8(m, x20 + 8u);
            uint32_t w9 = ((b7 >> 6) | ((b8 & 0xffu) << 2)) + 1u;
            uint32_t new_b7 = (b7 & 0x0fu) | ((w9 & 0x3u) << 6);
            uint32_t new_b8 = (b8 & 0xc0u) | ((w9 >> 2) & 0x3fu);
            m_st8(m, x20 + 7u, (uint8_t)new_b7);
            m_st8(m, x20 + 8u, (uint8_t)new_b8);
        }
    }

    // 0x01be94fc..0x01be9514
    m_st32(m, x19 + 0x5f0u, (uint32_t)m_ld8(m, x20 + 0xbu) >> 6);
    if ((m_ld8(m, x20 + 7u) & 0x30u) == 0x20u) {
        c->x[0] = (uint64_t)x19;
        c->sp = saved_sp;
        t24_tailcall(c, 0x01be7c20ull);
        return;
    }

    // 0x01be9528..0x01be957c
    {
        uint32_t sub = m_ldp32(m, x19 + 0x2f8u);
        uint32_t g_ptr = m_ldp32(m, 0x042d0df0u);
        c->x[0] = m_ld64(m, g_ptr);
        t24_call(c, 0x01bc7ee0ull, 0x01be953cull);
        if ((c->x[0] & 1ull) != 0ull && (m_ld8(m, x19 + 0x5adu) & 0x20u) != 0u) {
            c->x[0] = (uint64_t)(sub + 0x7c10u);
            t24_call(c, 0x01c774a0ull, 0x01be9554ull);
            if ((c->x[0] & 1ull) == 0ull) {
                c->x[0] = (uint64_t)x19;
                c->x[1] = m_ld64(m, x19 + 0x5e8u);
                t24_call(c, 0x011efd60ull, 0x01be9564ull);
                m_st32(m, x19 + 0x5acu, m_ld32(m, x19 + 0x5acu) & 0xffffdfffu);
                m_st8(m, x19 + 0x286u, (uint8_t)(m_ld8(m, x19 + 0x286u) | 4u));
            }
        }
    }

    c->sp = saved_sp;
}

// ============================================================================
// 10. 0x0101c360: Math::sinIdx (13 insns, pure leaf; called by 0x0149a6e0)
// ============================================================================
ACNH_HOT void hle_game_0101c360(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t w0 = (uint32_t)c->x[0];
    uint32_t tbl = m_ldp32(m, 0x042d1428u);
    uint32_t frac_u = w0 & 0x00ffffffu;
    uint32_t idx = w0 >> 24;
    uint32_t entry = tbl + (idx << 4);
    float s0 = m_ldf32(m, entry);
    float s1 = m_ldf32(m, entry + 4u);
    float s2 = (float)frac_u;
    float s4 = (s1 * s2) * u32_to_f32(0x33800000u); // 2^-24
    v_set_f32_zero_hi(c, 0u, s0 + s4);
}

// ============================================================================
// 14. 0x0149a6e0: FieldObj::calcWindSway (76 insns, 0.4% self)
// ============================================================================
ACNH_HOT void hle_game_0149a6e0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t g_enable_ptr = m_ldp32(m, 0x042d1a38u);
    if (m_ld64(m, g_enable_ptr) == 0ull) {
        return;
    }

    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    uint32_t g_env_ptr = m_ldp32(m, 0x042d0780u);
    uint32_t env = m_ldp32(m, g_env_ptr);
    c->x[0] = m_ld64(m, env + 0x70u);
    t24_call(c, 0x0177abe0ull, 0x0149a718ull);

    float s0_in = v_get_f32(c, 0u);
    float s1_zero = 0.0f;
    float s4 = m_ldf32(m, x19 + 0x8cu);
    float s3 = m_ldf32(m, x19 + 0x90u);

    float s2 = (s0_in * s1_zero) * u32_to_f32(0x3d4ccccdu); // 0.05f
    s2 = (s3 * u32_to_f32(0x3f733333u)) + s2;               // 0.95f
    s3 = s0_in + s1_zero;
    float s0_step = s3 * 6.0f;
    m_stf32(m, x19 + 0x90u, s2);

    float phase = s0_step + s4;
    m_stf32(m, x19 + 0x8cu, phase);
    if (phase >= 360.0f) {
        do {
            phase = phase + (-360.0f);
        } while (phase >= 360.0f);
        m_stf32(m, x19 + 0x8cu, phase);
    }

    float s4_94 = m_ldf32(m, x19 + 0x94u) * u32_to_f32(0x3f666666u); // 0.9f
    float s3_94 = ((s3 * 0.5f) * u32_to_f32(0x3dcccccdu)) + s4_94;   // 0.1f
    m_stf32(m, x19 + 0x94u, s3_94);

    float deg_to_idx = u32_to_f32(0x4b360b61u); // 11930465.0f
    int64_t angle_idx = t24_fcvtzs_f32_i64(phase * deg_to_idx);
    c->x[0] = (uint64_t)angle_idx;
    t24_call_0101c360(c, 0x0149a7e0ull);

    float sin_v = v_get_f32(c, 0u);
    float f90 = m_ldf32(m, x19 + 0x90u);
    float f94 = m_ldf32(m, x19 + 0x94u);
    float out_deg = (sin_v * f94) + f90;
    int64_t out_idx = t24_fcvtzs_f32_i64(out_deg * deg_to_idx);
    m_st32(m, x19 + 0x9cu, (uint32_t)(uint64_t)out_idx);

    c->x[0] = (uint64_t)x19;
    c->sp = saved_sp;
    t24_tailcall(c, 0x01494960ull);
}

// ============================================================================
// 15. 0x0148f1a0: FieldObj::calcPhase1Fade (102 insns, 0.11 ms/f [p1prof])
// ============================================================================
ACNH_HOT void hle_game_0148f1a0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp;

    uint8_t flags = m_ld8(m, x19 + 0x29bu);
    if ((flags & 0x08u) != 0u) {
        m_st32(m, sp + 0x10u, m_ld32(m, x19 + 0x230u));
        c->x[0] = (uint64_t)(sp + 0x10u);
        t24_call(c, 0x014a9070ull, 0x0148f218ull);
        if ((c->x[0] & 1ull) != 0ull) {
            uint64_t mdl = m_ld64(m, x19 + 0x60u);
            if (mdl != 0ull) {
                uint64_t vt = m_ld64(m, 0x042d0668u) + 0x10ull;
                m_st64(m, sp + 0x10u, vt);
                m_st64(m, sp + 0x18u, 0x03924be4ull);
                c->x[0] = mdl;
                c->x[1] = (uint64_t)(sp + 0x10u);
                c->x[2] = 0ull;
                c->x[3] = 0ull;
                c->x[4] = 0ull;
                t24_call(c, 0x01046aa0ull, 0x0148f250ull);
            }
            c->x[0] = (uint64_t)m_ld32(m, x19 + 0x174u);
            c->x[8] = (uint64_t)(sp + 0x10u);
            t24_call(c, 0x014c0cb0ull, 0x0148f25cull);

            c->x[0] = (uint64_t)(sp + 0x10u);
            c->x[1] = 2ull;
            t24_call(c, 0x014c1390ull, 0x0148f268ull);

            // Skips 1-insn no-op 0x0152b3e0
            m_st8(m, x19 + 0x29bu, (uint8_t)(m_ld8(m, x19 + 0x29bu) & 0xf7u));
        }
    } else if ((flags & 0x01u) != 0u) {
        m_st8(m, x19 + 0x29bu, (uint8_t)(flags & 0xfeu));
        c->x[0] = (uint64_t)x19;
        t24_call(c, 0x0148f340ull, 0x0148f298ull);
        if ((c->x[0] & 1ull) != 0ull) {
            m_st32(m, x19 + 0x278u, 0u);
        }
    } else {
        c->x[0] = (uint64_t)x19;
        t24_call(c, 0x0148f630ull, 0x0148f1ccull);
        if ((c->x[0] & 1ull) == 0ull) {
            float fade = m_ldf32(m, x19 + 0x278u);
            // 0x0148f1d8: fcmp s1, 1.0f; b.pl skip -> enter iff fade < 1.0f
            if (fade < 1.0f) {
                fade = fade + 0.25f;
                m_stf32(m, x19 + 0x278u, fade);
                if (fade > 1.0f) {
                    m_st32(m, x19 + 0x278u, 0x3f800000u);
                }
            }
        }
    }

    uint64_t mdl = m_ld64(m, x19 + 0x60u);
    if (mdl != 0ull) {
        c->x[0] = mdl;
        c->x[1] = (uint64_t)(x19 + 0x274u);
        c->x[2] = 0ull;
        t24_call(c, 0x01045fd0ull, 0x0148f2b4ull);

        m_st32(m, sp + 8u, m_ld32(m, x19 + 0x230u));
        c->x[0] = (uint64_t)m_ld32(m, x19 + 0x174u);
        c->x[8] = (uint64_t)(sp + 0x10u);
        t24_call(c, 0x014c0cb0ull, 0x0148f2c8ull);

        c->x[0] = (uint64_t)(sp + 8u);
        c->x[1] = (uint64_t)(sp + 0x10u);
        t24_call(c, 0x014a3af0ull, 0x0148f2d4ull);
        uint32_t w20 = (uint32_t)c->x[0];

        // Skips 1-insn no-op 0x0152b3e0
        uint32_t mdl_p = m_ldp32(m, x19 + 0x60u);
        uint32_t w9 = m_ld32(m, mdl_p + 0x8f8u);
        w9 = (w20 & 1u) ? (w9 & 0xfffffffeu) : (w9 | 1u);
        m_st32(m, mdl_p + 0x8f8u, w9);

        if ((w20 & 1u) == 0u) {
            mdl_p = m_ldp32(m, x19 + 0x60u);
            if ((m_ld8(m, mdl_p + 0x8f9u) & 2u) != 0u) {
                c->x[0] = (uint64_t)m_ld32(m, x19 + 0x174u);
                c->x[8] = (uint64_t)(sp + 0x10u);
                t24_call(c, 0x014c0cb0ull, 0x0148f318ull);

                c->x[0] = (uint64_t)(sp + 0x10u);
                t24_call(c, 0x01492b40ull, 0x0148f320ull);
                // Skips 1-insn no-op 0x0152b3e0
            }
        }
    }

    c->sp = saved_sp;
}

// ============================================================================
// 16. 0x011a5770: PlantMgr::calcPhase1 (166 insns, 0.13 ms/f [p1prof])
// ============================================================================
ACNH_HOT void hle_game_011a5770(Cpu *c) {
    static const uint32_t k_ret_lrs[8] = {
        0x011a57ccu, 0x011a5818u, 0x011a5864u, 0x011a58b0u,
        0x011a58fcu, 0x011a5948u, 0x011a5994u, 0x011a59e0u,
    };
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x30ull);
    c->sp = (uint64_t)sp;

    uint32_t slot = 0x278u;
    for (uint32_t i = 0u; i < 8u; i++) {
        if (m_ld8(m, x19 + slot + 0x124u) == 0u) {
            m_st8(m, x19 + slot + 0x124u, 1u);
        }
        m_st32(m, x19 + slot + 0x178u, m_ld32(m, x19 + slot));
        m_st32(m, x19 + slot + 0x17cu, m_ld32(m, x19 + slot + 4u));
        m_st64(m, sp, 0ull);
        c->x[0] = (uint64_t)(x19 + slot + 0xe8u);
        c->x[1] = (uint64_t)(x19 + slot);
        c->x[2] = (uint64_t)(x19 + slot + 0x10u);
        c->x[3] = 0ull;
        c->x[4] = 0ull;
        c->x[5] = 0ull;
        c->x[6] = 0ull;
        c->x[7] = 0ull;
        t24_call(c, 0x011a6990ull, (uint64_t)k_ret_lrs[i]);
        m_st8(m, x19 + slot + 0x18au, 0u);
        slot += 0x190u;
    }

    uint8_t tail_flag = m_ld8(m, x19 + 0xef8u);
    if (tail_flag != 0u) {
        uint32_t g_ptr = m_ldp32(m, 0x042d3eb8u);
        c->x[0] = m_ld64(m, g_ptr);
        c->sp = saved_sp;
        t24_tailcall(c, 0x01958d80ull);
        return;
    }

    c->sp = saved_sp;
}

// ============================================================================
// Registration table
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t24_p1_hot_table[] = {
    { 0x0115f290u, hle_game_0115f290, "game_0115f290_FieldCol_playerGroundSolve" },
    { 0x029daa30u, hle_game_029daa30, "game_029daa30_seadGfxBuf_copyStrided" },
    { 0x01fe8ab0u, hle_game_01fe8ab0, "game_01fe8ab0_BitFlag_testGlobal" },
    { 0x0152b260u, hle_game_0152b260, "game_0152b260_FieldPos_ctorDefault" },
    { 0x01c1e2e0u, hle_game_01c1e2e0, "game_01c1e2e0_NpcAct_calcPhase1" },
    { 0x017bdaa0u, hle_game_017bdaa0, "game_017bdaa0_ActorBase_calcFieldTouch" },
    { 0x01c79240u, hle_game_01c79240, "game_01c79240_Npc_calcSoundSensor" },
    { 0x01be9480u, hle_game_01be9480, "game_01be9480_Npc_calcTalkState" },
    { 0x0101c360u, hle_game_0101c360, "game_0101c360_Math_sinIdx" },
    { 0x0149a6e0u, hle_game_0149a6e0, "game_0149a6e0_FieldObj_calcWindSway" },
    { 0x0148f1a0u, hle_game_0148f1a0, "game_0148f1a0_FieldObj_calcPhase1Fade" },
    { 0x011a5770u, hle_game_011a5770, "game_011a5770_PlantMgr_calcPhase1" },
};

const uint32_t g_game_hot_hle_t24_p1_hot_count = (uint32_t)(
    sizeof(g_game_hot_hle_t24_p1_hot_table) / sizeof(g_game_hot_hle_t24_p1_hot_table[0]));

const GameHotHleEntry *game_hot_hle_t24_p1_hot_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = g_game_hot_hle_t24_p1_hot_count;
    }
    return g_game_hot_hle_t24_p1_hot_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t24_p1_hot_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t24_p1_hot_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t24_p1_hot_table[i].guest_pc,
                     g_game_hot_hle_t24_p1_hot_table[i].fn,
                     g_game_hot_hle_t24_p1_hot_table[i].name);
    }
}
#endif
