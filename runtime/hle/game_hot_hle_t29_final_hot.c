// Native C HLE implementations of Tier-29 (W30) ACNH v1.0.0 Final Outdoor Island
// Hotspot HLE Pack — 14 registered PCs:
//
//    1. 0x02af14d0: gsys::ModelScene::drawView (101i, 6.65% incl = 2.9 ms/f)
//    2. 0x02affd70: gsys::ModelScene::isShadowDepthReady (23i, pure 0-call leaf)
//    3. 0x02b193c0: gsys::ModelScene::drawVfxOrPost (11i)
//    4. 0x02b1d9e0: gsys::ModelScene::drawShadowDepth (40i)
//    5. 0x02b1ea30: gsys::ModelScene::drawEnvPost (55i)
//    6. 0x02b1afb0: gsys::ModelScene::drawBatch (88i)
//    7. 0x02b25fe0: gsys::ModelScene::drawShadowCaster (90i)
//    8. 0x010d6e30: Actor::syncParentVisFlag (49i, P3 grp #4 singleton)
//    9. 0x01045ad0: ModelComponent::setPartBit40All (64i, pure 0-call leaf)
//   10. 0x01da7ef0: Player::updateAction (251i, 2.80% incl)
//   11. 0x01dabc30: Player::tryStartInteraction (284i, 2.69% incl)
//   12. 0x01e13cc0: Player::tryStartClimbOrJump (196i, 2.00% incl)
//   13. 0x017493b0: WorldField::updateEnvUBO (443i, 0.39% self Island)
//   14. 0x02b23f30: gsys::ModelSceneShadow::calcView (494i, 0.30% self)
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso.
// Pure replacement HLEs ONLY (ZERO own-PC dispatch_lookup fallbacks).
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
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle.h"
#include "game_hot_hle_t29_final_hot.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "rt.h"
__attribute__((weak)) extern void hle_game_029a6380(Cpu *c);
__attribute__((weak)) extern void hle_game_0103fef0(Cpu *c);
__attribute__((weak)) extern void hle_game_01da3fc0(Cpu *c);
__attribute__((weak)) extern void hle_game_01da4020(Cpu *c);
__attribute__((weak)) extern void hle_game_01058f00(Cpu *c);
__attribute__((weak)) extern void hle_game_029a6c70(Cpu *c);
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Common endian-safe memory, exact ARM64 float, and dispatch helpers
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

ACNH_ALWAYS_INLINE float t29_fneg_f32(float x) {
    return u32_to_f32(f32_to_u32(x) ^ 0x80000000u);
}

ACNH_ALWAYS_INLINE void t29_call(Cpu *c, uint64_t addr, uint64_t ret_lr) {
    c->x[30] = ret_lr;
    guest_call(c, addr);
}

ACNH_ALWAYS_INLINE void t29_tailcall(Cpu *c, uint64_t addr) {
    guest_call(c, addr);
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t29_call_hle(Cpu *c, void (*fn)(Cpu *), uint64_t addr, uint64_t ret_lr) {
    c->x[30] = ret_lr;
    if (fn != NULL) {
        fn(c);
    } else {
        guest_call(c, addr);
    }
}
#else
#define t29_call_hle(c, fn, addr, ret_lr) t29_call((c), (addr), (ret_lr))
#endif

// Exact AArch64 `fsqrt s0, s1; fcmp s0, s0; b.vc ok; mov v0.16b, v1.16b; bl 0x0320e570`
ACNH_ALWAYS_INLINE float t29_fsqrt_f32(Cpu *c, float x, uint64_t ret_lr) {
    float r = sqrtf(x);
    if (__builtin_expect(!(r == r), 0)) {
        v_set_f32_zero_hi(c, 0u, x);
        t29_call(c, 0x0320e570ull, ret_lr);
        return v_get_f32(c, 0u);
    }
    return r;
}

// ============================================================================
// 2. 0x02affd70: gsys::ModelScene::isShadowDepthReady (23 insns)
//    Inlines 0x02b08c20 (16 insns) -> pure 0-call, 0-stack leaf!
// ============================================================================
ACNH_HOT void hle_game_02affd70(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t x1 = (uint32_t)c->x[1];

    uint32_t x8 = m_ldp32(m, x0 + 8u);
    if (m_ld8(m, x8 + 0x6d0u) == 0u) {
        c->x[0] = 0ull;
        return;
    }
    if ((int32_t)m_ld32(m, x0 + 0x14c8u) < 1) {
        c->x[0] = 0ull;
        return;
    }
    // Inlined 0x02b08c20(x1, 1, &0x800)
    uint64_t arr = m_ld64(m, x1 + 0x3e8u);
    if (arr == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t elem = (uint32_t)arr + 0x40u;
    if ((int32_t)m_ld32(m, elem + 0x3cu) < 1) {
        c->x[0] = 0ull;
        return;
    }
    c->x[0] = ((m_ld32(m, elem + 0x1cu) & 0x800u) != 0u) ? 1ull : 0ull;
}

// ============================================================================
// 3. 0x02b193c0: gsys::ModelScene::drawVfxOrPost (11 insns)
// ============================================================================
ACNH_HOT void hle_game_02b193c0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x8 = (uint32_t)c->x[0];
    uint64_t p  = m_ld64(m, x8 + 0x2a8u);
    if (p == 0ull) {
        return;
    }
    uint32_t cfg = m_ldp32(m, x8 + 8u);
    if (m_ld8(m, cfg + 0x14a0u) == 0u) {
        return;
    }
    if (m_ld8(m, cfg + 0x610u) == 0u) {
        return;
    }
    c->x[0] = p;
    t29_tailcall(c, 0x02a7a290ull);
}

// ============================================================================
// 4. 0x02b1d9e0: gsys::ModelScene::drawShadowDepth (40 insns)
// ============================================================================
ACNH_HOT void hle_game_02b1d9e0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x21  = c->x[0];
    uint64_t p448 = m_ld64(m, (uint32_t)x21 + 0x448u);
    if (p448 == 0ull) {
        return;
    }
    uint32_t cfg = m_ldp32(m, (uint32_t)x21 + 8u);
    if (m_ld8(m, cfg + 0x470u) == 0u) {
        return;
    }
    uint64_t saved_lr = c->x[30];
    uint64_t x20      = c->x[1];
    uint64_t x19      = c->x[2];

    c->x[0] = p448;
    c->x[1] = x20;
    c->x[2] = (uint64_t)m_ld8(m, (uint32_t)x19 + 8u);
    c->x[3] = (uint64_t)((m_ld8(m, (uint32_t)x19 + 0x3c8u) >> 2) & 1u);
    t29_call(c, 0x02a53740ull, 0x02b1da24ull);

    if ((m_ld8(m, (uint32_t)x19 + 0x3c8u) & 4u) != 0u &&
        (int32_t)m_ld32(m, (uint32_t)x21 + 0x660u) >= 1) {
        c->x[0] = x20;
        t29_call(c, 0x02a4ab90ull, 0x02b1da40ull);

        uint32_t x22 = m_ldp32(m, (uint32_t)x21 + 0x668u);
        int32_t  cnt = (int32_t)m_ld32(m, (uint32_t)x21 + 0x660u);
        if (cnt != 0) {
            uint64_t rem = (uint64_t)(int64_t)cnt << 3;
            do {
                uint64_t item = m_ld64(m, x22);
                x22 += 8u;
                c->x[0] = item;
                c->x[1] = x20;
                c->x[2] = m_ld64(m, (uint32_t)x21 + 0x448u);
                c->x[3] = (uint64_t)m_ld8(m, (uint32_t)x19 + 8u);
                t29_call(c, 0x02a4abe0ull, 0x02b1da64ull);
                rem -= 8ull;
            } while (rem != 0ull);
        }
    }
    c->x[30] = saved_lr;
}

// ============================================================================
// 5. 0x02b1ea30: gsys::ModelScene::drawEnvPost (55 insns)
//    Eliminates ldarb atomic barrier on static RTTI guard in common path.
// ============================================================================
ACNH_HOT void hle_game_02b1ea30(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x21 = c->x[0];
    if (m_ld64(m, (uint32_t)x21 + 0x418u) == 0ull) {
        return;
    }
    uint32_t cfg = m_ldp32(m, (uint32_t)x21 + 8u);
    if (m_ld8(m, cfg + 0x530u) == 0u) {
        return;
    }
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[1];
    uint64_t x20      = c->x[2];

    c->x[0] = m_ld64(m, (uint32_t)x20 + 0x3d0u);
    t29_call(c, 0x02a25050ull, 0x02b1ea68ull);
    uint64_t x22 = c->x[0];

    uint32_t g_ptr = m_ldp32(m, 0x042e8ac0u);
    if (__builtin_expect((m_ld8(m, g_ptr) & 1u) == 0u, 0)) {
        c->x[0] = (uint64_t)g_ptr;
        t29_call(c, 0x0320e3e0ull, 0x02b1eac0ull);
        if ((uint32_t)c->x[0] != 0u) {
            uint64_t vtbl = m_ld64(m, 0x042e8ad0u) + 0x10ull;
            m_st64(m, m_ldp32(m, 0x042e8ac8u), vtbl);
            c->x[0] = (uint64_t)m_ldp32(m, 0x042e8ac0u);
            t29_call(c, 0x0320e3f0ull, 0x02b1eae8ull);
        }
    }

    uint64_t x3 = 0ull;
    if (x22 != 0ull) {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x22));
        c->x[0] = x22;
        c->x[1] = m_ld64(m, 0x042e8ac8u);
        t29_call(c, fn, 0x02b1ea98ull);
        x3 = ((c->x[0] & 1ull) != 0ull) ? x22 : 0ull;
    }

    c->x[0]  = m_ld64(m, (uint32_t)x21 + 0x418u);
    c->x[1]  = x19;
    c->x[2]  = (uint64_t)m_ld8(m, (uint32_t)x20 + 8u);
    c->x[3]  = x3;
    c->x[30] = saved_lr;
    t29_tailcall(c, 0x02b205a0ull);
}

// ============================================================================
// 6. 0x02b1afb0: gsys::ModelScene::drawBatch (88 insns)
//    Direct weak C call to already-HLE'd hle_game_029a6380.
// ============================================================================
ACNH_HOT void hle_game_02b1afb0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t v_i = m_ld8(m, (uint32_t)c->x[2] + 8u);
    uint32_t cnt = m_ld32(m, x0 + 0x248u);
    uint64_t arr = m_ld64(m, x0 + 0x250u);
    uint64_t x20 = (cnt > v_i) ? (arr + (uint64_t)v_i * 0x88ull) : arr;

    if (((~m_ld8(m, x0 + 0x324u)) & 3u) != 0u) {
        return;
    }
    if (m_ld32(m, (uint32_t)x20 + 0x80u) == 0u) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint32_t sp       = (uint32_t)(saved_sp - 0xb0ull);
    c->sp             = (uint64_t)sp;

    uint64_t x19 = c->x[1];
    uint32_t w21 = (uint32_t)m_ld16(m, (uint32_t)x20 + 0x3au) *
                   (uint32_t)m_ld8(m, (uint32_t)x20 + 0x39u);
    uint32_t w22 = m_ld32(m, (uint32_t)x20 + 0x30u);

    c->x[0] = x20;
    t29_call(c, m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0x20u), 0x02b1b01cull);
    w22 = w22 + (uint32_t)c->x[0] - 1u;

    c->x[0] = x20;
    t29_call(c, m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0x20u), 0x02b1b034ull);
    uint32_t neg_w0 = 0u - (uint32_t)c->x[0];
    uint32_t w9     = m_ld32(m, (uint32_t)x20 + 0x18u);
    uint32_t w10    = m_ld32(m, (uint32_t)x20 + 0x1cu);
    uint32_t w8     = w21 * (w22 & neg_w0) + w9;

    m_st32(m, sp + 8u, w8);
    m_st32(m, sp + 0xcu, w10);
    m_st64(m, sp + 0x10u, m_ld64(m, (uint32_t)x20 + 0x20u));
    m_st64(m, sp + 0x18u, m_ld64(m, (uint32_t)x20 + 0x28u));

    c->x[0] = (uint64_t)(sp + 8u);
    c->x[1] = (uint64_t)m_ld32(m, (uint32_t)x20 + 0x30u);
    t29_call(c, 0x029c3a70ull, 0x02b1b05cull);

    c->x[0] = (uint64_t)(sp + 8u);
    t29_call(c, 0x029a62e0ull, 0x02b1b064ull);

    m_st16(m, sp + 8u, 0u);
    m_st32(m, sp + 0x24u, 0u);
    m_st32(m, sp + 0xcu, 0u);

    c->x[0] = (uint64_t)(sp + 8u);
    c->x[1] = x19;
    t29_call_hle(c, hle_game_029a6380, 0x029a6380ull, 0x02b1b07cull);

    uint32_t g   = m_ldp32(m, m_ldp32(m, 0x0431a8b0u));
    uint64_t x21 = (m_ld32(m, g + 0x38u) >= 0xcu)
                       ? (m_ld64(m, g + 0x40u) + 0x1130ull)
                       : 0ull;

    c->x[0] = x21;
    c->x[1] = x19;
    t29_call(c, 0x029d4d90ull, 0x02b1b0b4ull);

    c->x[0] = x21;
    c->x[1] = x19;
    c->x[2] = 0ull;
    c->x[3] = x20;
    c->x[4] = 0ull;
    t29_call(c, 0x02a76ef0ull, 0x02b1b0ccull);

    uint32_t w3 = m_ld32(m, (uint32_t)x20 + 0x80u);
    if (w3 != 0u) {
        uint64_t fn = m_ld64(m, m_ldp32(m, 0x04317b38u));
        c->x[0] = m_ld64(m, (uint32_t)x19 + 0xc0u);
        c->x[1] = 0ull;
        c->x[2] = 0ull;
        c->x[3] = (uint64_t)w3;
        t29_call(c, fn, 0x02b1b0f0ull);
    }

    c->x[0] = x19;
    c->x[1] = 1ull;
    t29_call(c, 0x029c3660ull, 0x02b1b0fcull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 7. 0x02b25fe0: gsys::ModelScene::drawShadowCaster (90 insns)
// ============================================================================
ACNH_HOT void hle_game_02b25fe0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t x20      = c->x[0];
    uint64_t x21      = c->x[1];
    uint64_t x19      = c->x[2];

    if ((m_ld8(m, (uint32_t)x19 + 0x3c8u) & 4u) != 0u &&
        (m_ld8(m, (uint32_t)x20 + 0x43cu) & 1u) != 0u &&
        m_ld8(m, m_ldp32(m, (uint32_t)x20 + 8u) + 0x510u) != 0u) {
        uint32_t x8 = m_ldp32(m, (uint32_t)x19 + 0x3e8u);
        if (m_ld8(m, (uint32_t)x20 + 0x7c0u) != 0u ||
            m_ld8(m, (uint32_t)x20 + 0x10e0u) != 0u) {
            if (!(m_ldf32(m, (uint32_t)x20 + 0x1340u) > m_ldf32(m, (uint32_t)x20 + 0x134cu)) &&
                !(m_ldf32(m, (uint32_t)x20 + 0x1344u) > m_ldf32(m, (uint32_t)x20 + 0x1350u)) &&
                !(m_ldf32(m, (uint32_t)x20 + 0x1348u) > m_ldf32(m, (uint32_t)x20 + 0x1354u)) &&
                (int32_t)m_ld32(m, x8 + 0xbcu) >= 1 &&
                (m_ld8(m, x8 + 0x9cu) & 0x10u) != 0u) {
                uint32_t sp = (uint32_t)(saved_sp - 0x60ull);
                c->sp = (uint64_t)sp;

                uint64_t x22 = x20 + 0x7b8ull;
                c->x[0] = x22;
                c->x[1] = x21;
                t29_call(c, 0x02aae3e0ull, 0x02b26088ull);

                m_st64(m, sp + 0x20u, m_ld64(m, 0x042d0668u) + 0x10ull);
                m_st64(m, sp + 0x28u, 0x03927decull);
                m_st32(m, sp + 0x18u, 0x10u);
                m_st32(m, sp + 0u, 0x20u);
                m_st32(m, sp + 8u, 0xffffu);

                c->x[0] = x19;
                c->x[1] = x21;
                c->x[2] = (uint64_t)(sp + 0x20u);
                c->x[3] = 2ull;
                c->x[4] = (uint64_t)(sp + 0x18u);
                c->x[5] = 0ull;
                c->x[6] = 9ull;
                c->x[7] = 9ull;
                t29_call(c, 0x02b08c70ull, 0x02b260dcull);

                c->x[0] = x22;
                c->x[1] = x21;
                t29_call(c, 0x02aaec50ull, 0x02b260e8ull);

                c->sp = saved_sp;
            }
        }
    }

    if ((m_ld8(m, (uint32_t)x20 + 0x43cu) & 1u) != 0u &&
        m_ld8(m, m_ldp32(m, (uint32_t)x20 + 8u) + 0x510u) != 0u &&
        !(m_ldf32(m, (uint32_t)x20 + 0x1340u) > m_ldf32(m, (uint32_t)x20 + 0x134cu)) &&
        !(m_ldf32(m, (uint32_t)x20 + 0x1344u) > m_ldf32(m, (uint32_t)x20 + 0x1350u)) &&
        !(m_ldf32(m, (uint32_t)x20 + 0x1348u) > m_ldf32(m, (uint32_t)x20 + 0x1354u))) {
        m_st64(m, (uint32_t)x19 + 0x40u, m_ld64(m, (uint32_t)x20 + 0x1330u));
    }

    c->x[30] = saved_lr;
}

// ============================================================================
// 1. 0x02af14d0: gsys::ModelScene::drawView (101 insns, 6.65% incl = 2.9 ms/f)
//    Inlines 0x02ade800 (5i) & 0x02ade820 (9i); direct native calls to all 6
//    clean sub-callees above.
// ============================================================================
ACNH_HOT void hle_game_02af14d0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint64_t x0 = c->x[0];
    uint64_t x1 = c->x[1];
    uint32_t w2 = (uint32_t)c->x[2];

    uint64_t x9  = m_ld64(m, (uint32_t)x0 + 0x110u);
    uint32_t w8  = m_ld32(m, (uint32_t)x0 + 0x108u);
    uint64_t x10 = x9 + (uint64_t)((int64_t)(int32_t)w2 * 0x430ll);
    uint64_t x21 = (w8 > w2) ? x10 : x9;

    if ((m_ld8(m, (uint32_t)x21 + 0x3c8u) & 1u) == 0u) {
        return;
    }

    uint64_t saved_lr = c->x[30];
    uint64_t x19      = x0;
    uint64_t x20      = x1;

    uint64_t hook = m_ld64(m, (uint32_t)x19 + 0x55d8u);
    if (hook != 0ull) {
        uint32_t idx = m_ld8(m, (uint32_t)x21 + 8u);
        uint64_t x11 = x9 + (uint64_t)idx * 0x430ull;
        uint64_t x4  = (w8 > idx) ? x11 : x9;
        uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)hook) + 0x38u);
        c->x[0] = hook;
        c->x[1] = x20;
        c->x[2] = 0ull;
        c->x[3] = x19;
        c->x[4] = x4;
        t29_call(c, fn, 0x02af153cull);
    }

    uint64_t x22 = x19 + 0x46f8ull;
    c->x[0] = x22;
    c->x[1] = x20;
    c->x[2] = x21;
    t29_call_hle(c, hle_game_02b1d9e0, 0x02b1d9e0ull, 0x02af1554ull);

    c->x[0] = x19 + 0x3220ull;
    c->x[1] = x21;
    t29_call_hle(c, hle_game_02affd70, 0x02affd70ull, 0x02af1564ull);

    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = x19 + 0x15f8ull;
        c->x[1] = x20;
        c->x[2] = x21;
        t29_call_hle(c, hle_game_02b25fe0, 0x02b25fe0ull, 0x02af157cull);
    }

    if (m_ld8(m, m_ldp32(m, (uint32_t)x19 + 0x118u) + 0x610u) != 0u) {
        c->x[0] = x19 + 0x2f30ull;
        c->x[1] = x20;
        c->x[2] = x21;
        t29_call_hle(c, hle_game_02b193c0, 0x02b193c0ull, 0x02af159cull);
    }

    c->x[0] = m_ld64(m, (uint32_t)x19 + 0x5618u);
    c->x[1] = x20;
    c->x[2] = x21;
    t29_call_hle(c, hle_game_02b1afb0, 0x02b1afb0ull, 0x02af15acull);

    if ((m_ld8(m, (uint32_t)x21 + 0x3c8u) & 4u) != 0u) {
        c->x[0] = x22;
        c->x[1] = x20;
        c->x[2] = x21;
        t29_call_hle(c, hle_game_02b1ea30, 0x02b1ea30ull, 0x02af15c4ull);

        if (m_ld64(m, (uint32_t)x19 + 0x5608u) != 0ull &&
            m_ld8(m, m_ldp32(m, (uint32_t)x19 + 0x118u) + 0x4b0u) != 0u) {
            // Inlined 0x02ade800(x21, 0x15, [x19+0x518])
            uint32_t slot = (uint32_t)x21 + (0x15u << 3);
            uint64_t prev = m_ld64(m, slot + 0x20u);
            m_st64(m, slot + 0x20u, m_ld64(m, (uint32_t)x19 + 0x518u));
            m_st64(m, slot + 0x178u, prev);

            c->x[0] = m_ld64(m, (uint32_t)x19 + 0x5608u);
            c->x[1] = x20;
            c->x[2] = x21;
            t29_call(c, 0x02b49d60ull, 0x02af15fcull);

            // Inlined 0x02ade820(x21, 0x15)
            uint64_t saved = m_ld64(m, slot + 0x178u);
            if (saved != 0ull) {
                m_st64(m, slot + 0x20u, saved);
                m_st64(m, slot + 0x178u, 0ull);
            }
        }
    }

    uint64_t hook2 = m_ld64(m, (uint32_t)x19 + 0x55d8u);
    c->x[30] = saved_lr;
    if (hook2 != 0ull) {
        uint32_t idx  = m_ld8(m, (uint32_t)x21 + 8u);
        uint32_t w9   = m_ld32(m, (uint32_t)x19 + 0x108u);
        uint64_t arr  = m_ld64(m, (uint32_t)x19 + 0x110u);
        uint64_t elem = arr + (uint64_t)idx * 0x430ull;
        uint64_t x4   = (w9 > idx) ? elem : arr;
        uint64_t fn   = m_ld64(m, m_ldp32(m, (uint32_t)hook2) + 0x38u);
        c->x[0] = hook2;
        c->x[1] = x20;
        c->x[2] = 1ull;
        c->x[3] = x19;
        c->x[4] = x4;
        t29_tailcall(c, fn);
    }
}

#ifdef GAME_HOT_HLE_STANDALONE
// ============================================================================
// 9. 0x01045ad0: ModelComponent::setPartBit40All (64 insns)
//    Inlines 0x0175e230 (6 insns) -> pure 0-call, 0-stack leaf!
//    (In full builds, provided by game_hot_hle_t12_sys.c.)
// ============================================================================
ACNH_HOT void hle_game_01045ad0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w1  = (uint32_t)c->x[1];

    uint64_t x8 = m_ld64(m, x19 + 0x8a8u);
    if (x8 == 0ull) {
        return;
    }
    int32_t w20 = (int32_t)m_ld32(m, (uint32_t)x8 + 0x30u);
    if (w20 < 1) {
        return;
    }

    uint32_t cnt     = (uint32_t)w20;
    uint32_t set_bit = w1 & 1u;
    for (uint32_t i = 0u; i < cnt; i++) {
        if (i != 0u) {
            x8 = m_ld64(m, x19 + 0x8a8u);
        }
        if (x8 == 0ull) {
            continue;
        }
        uint32_t arr   = m_ldp32(m, (uint32_t)x8 + 0x38u);
        uint32_t entry = m_ldp32(m, arr + (i << 3));
        uint64_t inner = m_ld64(m, entry);
        // Inlined 0x0175e230(inner)
        uint64_t obj = (inner != 0ull) ? m_ld64(m, (uint32_t)inner + 0x70u) : 0ull;
        if (obj == 0ull) {
            continue;
        }
        if ((int32_t)m_ld32(m, (uint32_t)obj + 8u) < 1) {
            continue;
        }
        int64_t j = 0;
        do {
            uint32_t flags_arr = m_ldp32(m, (uint32_t)obj + 0x10u);
            uint32_t off       = (uint32_t)(j << 2);
            uint32_t v         = m_ld32(m, flags_arr + off);
            m_st32(m, flags_arr + off, set_bit ? (v | 0x40u) : (v & ~0x40u));
            j++;
        } while (j < (int64_t)(int32_t)m_ld32(m, (uint32_t)obj + 8u));
    }
}

// ============================================================================
// 8. 0x010d6e30: Actor::syncParentVisFlag (49 insns, P3 grp #4 singleton)
//    Direct weak C calls to hle_game_0103fef0, skips 2x 1i `ret` no-op
//    0x01040040, direct native call to hle_game_01045ad0.
//    (In full builds, provided by game_hot_hle_t12_sys.c.)
// ============================================================================
ACNH_HOT void hle_game_010d6e30(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint32_t sp       = (uint32_t)(saved_sp - 0x50ull);
    c->sp             = (uint64_t)sp;

    uint32_t x19 = (uint32_t)c->x[0];

    m_st32(m, sp + 0x10u, m_ld32(m, x19 + 0x234u));
    m_st32(m, sp + 0x38u, m_ld32(m, x19 + 0x230u));
    c->x[0] = (uint64_t)(sp + 0x20u);
    c->x[1] = (uint64_t)(sp + 0x10u);
    c->x[2] = (uint64_t)(sp + 0x38u);
    c->x[3] = 0ull;
    t29_call_hle(c, hle_game_0103fef0, 0x0103fef0ull, 0x010d6e68ull);

    uint64_t x8 = m_ld64(m, sp + 0x20u);
    if (x8 != 0ull && m_ld8(m, sp + 0x28u) != 0u && m_ld8(m, sp + 0x2au) != 0u) {
        m_st32(m, sp + 0x38u, m_ld32(m, (uint32_t)x8 + 0x234u));
        m_st32(m, sp + 8u, m_ld32(m, x19 + 0x234u));
        c->x[0] = (uint64_t)(sp + 0x10u);
        c->x[1] = (uint64_t)(sp + 0x38u);
        c->x[2] = (uint64_t)(sp + 8u);
        c->x[3] = 0ull;
        t29_call_hle(c, hle_game_0103fef0, 0x0103fef0ull, 0x010d6ea4ull);

        uint64_t p = m_ld64(m, sp + 0x10u);
        if (p != 0ull && m_ld8(m, sp + 0x18u) != 0u && m_ld8(m, sp + 0x1au) != 0u) {
            uint64_t comp = m_ld64(m, (uint32_t)p + 0x60u);
            if (comp != 0ull) {
                uint32_t bit = (m_ld32(m, (uint32_t)comp + 0x8f8u) >> 9) & 1u;
                c->x[0] = m_ld64(m, x19 + 0x60u);
                c->x[1] = (uint64_t)bit;
                t29_call_hle(c, hle_game_01045ad0, 0x01045ad0ull, 0x010d6ed4ull);
            }
        }
        // 0x01040040 is 1-insn `ret` no-op (skipped)
    }
    // 0x01040040 is 1-insn `ret` no-op (skipped)

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}
#endif

// ============================================================================
// 12. 0x01e13cc0: Player::tryStartClimbOrJump (196 insns, 2.00% incl)
//     Direct weak C calls to hle_game_01da3fc0 & hle_game_01da4020.
// ============================================================================
ACNH_HOT void hle_game_01e13cc0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint32_t sp       = (uint32_t)(saved_sp - 0xd0ull);
    c->sp             = (uint64_t)sp;

    uint64_t x19 = c->x[0];
    uint32_t w21 = (uint32_t)c->x[1];

    uint64_t x9  = m_ld64(m, 0x042fbb78u);
    uint64_t x10 = x19 + 0xc54ull;
    c->x[0] = (m_ld8(m, (uint32_t)x19 + 0xcb0u) == 0u) ? x9 : x10;
    t29_call(c, 0x01e9ec80ull, 0x01e13d00ull);

    if (v_get_f32(c, 0u) < m_ldf32(m, 0x039d5ed0u)) {
        c->x[0]  = 0ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    uint64_t x22 = x19 + 0xc30ull;
    c->x[0] = x22;
    t29_call(c, 0x01e9e4b0ull, 0x01e13d1cull);

    float s0 = v_get_f32(c, 0u);
    if (s0 < 0.0f) s0 = t29_fneg_f32(s0);
    if (s0 < 0.0f) s0 = t29_fneg_f32(s0);
    float s8 = m_ldf32(m, 0x039d61f8u);
    if (s0 > s8) {
        c->x[0]  = 0ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    uint32_t x23 = m_ldp32(m, 0x042d06b0u);
    m_st32(m, sp + 0x78u, m_ld32(m, x23 + 8u));
    m_st32(m, sp + 0x7cu, 0u);
    m_st64(m, sp + 0x70u, m_ld64(m, x23));

    uint32_t p68 = m_ldp32(m, (uint32_t)x19 + 0x68u);
    m_st32(m, sp + 0x60u, m_ld32(m, p68 + 0x278u));
    m_st32(m, sp + 0x64u, m_ld32(m, p68 + 0x27cu));
    m_st32(m, sp + 0x68u, m_ld32(m, p68 + 0x280u));
    m_st32(m, sp + 0x6cu, m_ld32(m, p68 + 0x2b4u));

    c->x[0] = (uint64_t)(sp + 0x60u);
    t29_call(c, 0x017c6a90ull, 0x01e13d88ull);
    if ((uint32_t)c->x[0] == 0u) {
        c->x[0]  = 0ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    uint64_t x20 = (uint64_t)(sp + 0x70u);
    c->x[0] = m_ld64(m, (uint32_t)x19 + 0x68u) + 0x278ull;
    c->x[1] = x20;
    c->x[8] = (uint64_t)(sp + 0x98u);
    t29_call(c, 0x0101c780ull, 0x01e13dacull);

    c->x[0] = x22;
    c->x[1] = (uint64_t)(sp + 0x98u);
    t29_call(c, 0x01e9ef70ull, 0x01e13db8ull);

    s0 = v_get_f32(c, 0u);
    if (s0 < 0.0f) s0 = t29_fneg_f32(s0);
    if (s0 < 0.0f) s0 = t29_fneg_f32(s0);
    if (s0 > s8) {
        c->x[0]  = 0ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    c->x[0] = x19;
    t29_call(c, 0x01da7b10ull, 0x01e13e04ull);
    x22 = c->x[0];

    t29_call(c, 0x01da7550ull, 0x01e13e0cull);
    {
        uint32_t base = (uint32_t)c->x[0];
        uint64_t fn   = m_ld64(m, m_ldp32(m, base + 0x2a0u) + 0xf0u);
        c->x[0] = (uint64_t)(base + 0x2a0u);
        t29_call(c, fn, 0x01e13e20ull);
        s8 = m_ldf32(m, (uint32_t)c->x[0]);
    }

    t29_call(c, 0x01da7550ull, 0x01e13e28ull);
    {
        uint32_t base = (uint32_t)c->x[0];
        uint64_t fn   = m_ld64(m, m_ldp32(m, base + 0x210u) + 0xf0u);
        c->x[0] = (uint64_t)(base + 0x210u);
        t29_call(c, fn, 0x01e13e3cull);
    }

    float s9 = m_ldf32(m, (uint32_t)c->x[0]) * m_ldf32(m, 0x039d61fcu);
    m_st32(m, sp + 0x40u, m_ld32(m, x23 + 8u));
    m_st32(m, sp + 0x44u, 0x3f800000u);
    m_st64(m, sp + 0x38u, m_ld64(m, x23));

    c->x[0] = (uint64_t)(sp + 0x48u);
    c->x[1] = m_ld64(m, 0x042d1d60u);
    t29_call_hle(c, hle_game_01da3fc0, 0x01da3fc0ull, 0x01e13e74ull);

    m_st64(m, sp + 0x38u, m_ld64(m, sp + 0x70u));
    m_st64(m, sp + 0x4cu, 0x0000001f00000000ull);
    m_st32(m, sp + 0x5cu, 0u);
    m_st32(m, sp + 0x54u, 0xbf800000u);
    m_st16(m, sp + 0x58u, 0x100u);
    m_stf32(m, sp + 0x44u, s9);
    m_st32(m, sp + 0x40u, m_ld32(m, sp + 0x78u));

    c->x[0] = x22;
    t29_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x01e13eacull);

    uint8_t b48 = ((c->x[0] & 1ull) != 0ull) ? m_ld8(m, (uint32_t)x22) : 0xffu;
    m_st8(m, sp + 0x48u, b48);
    m_st32(m, sp + 0x4cu, m_ld32(m, (uint32_t)x19 + 0x230u));
    m_st32(m, sp + 0x50u, 0x1du);

    c->x[0] = (uint64_t)(sp + 0x38u);
    c->x[1] = 0ull;
    t29_call(c, 0x01e715b0ull, 0x01e13ed4ull);

    if ((c->x[0] & 1ull) != 0ull || (w21 & 1u) != 0u) {
        c->x[0]  = ((uint32_t)c->x[0] ^ 1u) & 1u;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    s8 = s8 * m_ldf32(m, 0x039d5fb8u);
    c->x[0] = x22;
    t29_call(c, 0x01eaa510ull, 0x01e13ef0ull);

    uint64_t x21p = c->x[0];
    m_st64(m, (uint32_t)x21p + 0x420u, 0x0000000100000000ull);
    m_st32(m, (uint32_t)x21p + 0x4c0u, 0u);

    v_set_f32_zero_hi(c, 0u, s8);
    c->x[0] = x20;
    c->x[8] = (uint64_t)(sp + 0x38u);
    t29_call(c, 0x017bdcc0ull, 0x01e13f10ull);

    x21p += 0x4c8ull;
    c->x[0] = (uint64_t)(sp + 0x30u);
    c->x[1] = x22;
    t29_call_hle(c, hle_game_01da3fc0, 0x01da3fc0ull, 0x01e13f20ull);

    c->x[0] = (uint64_t)(sp + 8u);
    c->x[1] = (uint64_t)(sp + 0x38u);
    t29_call(c, 0x0152c090ull, 0x01e13f2cull);

    c->x[0] = x21p;
    c->x[1] = (uint64_t)(sp + 0x30u);
    c->x[2] = (uint64_t)(sp + 8u);
    t29_call(c, 0x01da3440ull, 0x01e13f3cull);
    uint32_t ok = (uint32_t)c->x[0];

    c->x[0] = (uint64_t)(sp + 8u);
    t29_call(c, 0x0152c0e0ull, 0x01e13f48ull);

    uint32_t ret_val = 0u;
    if ((ok & 1u) != 0u) {
        t29_call(c, 0x01dc7eb0ull, 0x01e13f50ull);
        uint32_t w22_flag = (uint32_t)c->x[0];

        c->x[0] = x19;
        t29_call(c, 0x01dd7c40ull, 0x01e13f5cull);
        uint64_t act = c->x[0];

        c->x[0] = act + 0x1cull;
        c->x[1] = m_ld64(m, (uint32_t)x19 + 0x68u) + 0x278ull;
        t29_call(c, 0x01e99550ull, 0x01e13f70ull);

        c->x[0] = act + 0x26ull;
        c->x[1] = x20;
        t29_call(c, 0x01e99550ull, 0x01e13f7cull);

        c->x[0] = x19;
        c->x[1] = ((w22_flag & 1u) != 0u) ? 0xb4ull : 0xb5ull;
        c->x[2] = act;
        t29_call(c, 0x01dd5c40ull, 0x01e13fb8ull);
        ret_val = 1u;
    }

    c->x[0] = (uint64_t)(sp + 0x38u);
    t29_call(c, 0x0152c0e0ull, ret_val ? 0x01e13fc8ull : 0x01e13fa0ull);

    c->x[0]  = (uint64_t)ret_val;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 11. 0x01dabc30: Player::tryStartInteraction (284 insns, 2.69% incl)
//     Direct native calls to hle_game_01e13cc0; 0-stack pure control flow.
// ============================================================================
ACNH_HOT void hle_game_01dabc30(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    if (m_ld8(m, (uint32_t)x19 + 0xcb0u) == 0u) {
        c->x[0] = 0ull;
        return;
    }

    uint64_t saved_lr = c->x[30];
    uint32_t w21 = 0u;
    uint32_t w22 = 0u;
    uint32_t w23 = 0u;

    t29_call(c, 0x017bfee0ull, 0x01dabc54ull);
    if ((c->x[0] & 1ull) != 0ull) {
        goto clear_188c_ret0;
    }

    c->x[0] = x19;
    t29_call(c, 0x01dd5bf0ull, 0x01dabc68ull);
    if ((uint32_t)c->x[0] == 0x53u) {
        goto clear_188c_ret0;
    }

    c->x[0] = x19;
    t29_call(c, 0x01dd5bf0ull, 0x01dabc8cull);
    if ((uint32_t)c->x[0] == 0x54u) {
        goto clear_188c_ret0;
    }

    uint64_t x20 = x19 + 0x15e8ull;
    c->x[0] = x20;
    c->x[1] = (uint64_t)m_ld32(m, (uint32_t)x19 + 0x230u);
    c->x[2] = 0ull;
    t29_call(c, 0x01e87ff0ull, 0x01dabcc8ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = x19;
        t29_call(c, 0x01dae320ull, 0x01dabcd4ull);
        if ((c->x[0] & 1ull) != 0ull) {
            goto ret1;
        }
    }

    t29_call(c, 0x01e8b1d0ull, 0x01dabcdcull);
    if ((c->x[0] & 1ull) != 0ull) {
        w22 = 1u;
    } else {
        t29_call(c, 0x01e6f3f0ull, 0x01dabcf4ull);
        w22 = ((m_ld32(m, (uint32_t)c->x[0]) & 4u) != 0u) ? 1u : 0u;
    }

    if ((m_ld8(m, (uint32_t)x19 + 0xeffu) & 8u) != 0u) {
        c->x[0] = x19;
        t29_call(c, 0x01dd2b20ull, 0x01dabd44ull);
        c->x[0] = x19;
        t29_call(c, 0x01e25980ull, 0x01dabd4cull);
        if ((w22 & (uint32_t)c->x[0]) == 1u) {
            c->x[0] = x19;
            t29_call(c, 0x01dae4f0ull, 0x01dabd60ull);
        }
    }

    c->x[0] = m_ld64(m, 0x042d1c88u);
    t29_call(c, 0x017c97b0ull, 0x01dabd6cull);
    w21 = (uint32_t)c->x[0];

    c->x[0] = x19;
    c->x[1] = 0ull;
    t29_call(c, 0x01dae5c0ull, 0x01dabd7cull);
    if ((c->x[0] & 1ull) != 0ull) {
        goto ret1;
    }

    c->x[0] = x19;
    c->x[1] = 0ull;
    t29_call(c, 0x01dae1f0ull, 0x01dabd94ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = x19;
        t29_call(c, 0x01dd2c10ull, 0x01dabda0ull);
        if ((c->x[0] & 1ull) != 0ull) {
            w21 = 0u;
            w23 = 1u;
            goto check_111d;
        }
        if (m_ld32(m, (uint32_t)x19 + 0xf40u) == 1u) {
            c->x[0] = x19;
            t29_call(c, 0x01dd5bf0ull, 0x01dabdc0ull);
            if ((uint32_t)c->x[0] != 0xcu) {
                c->x[0] = x20;
                c->x[1] = (uint64_t)m_ld32(m, (uint32_t)x19 + 0x230u);
                c->x[2] = 0ull;
                c->x[3] = 1ull;
                t29_call(c, 0x01e7a090ull, 0x01dabde8ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    c->x[0] = x19;
                    t29_call(c, 0x01e25750ull, 0x01dabdf4ull);
                    if ((c->x[0] & 1ull) != 0ull) {
                        goto ret1;
                    }
                    w21 = 1u;
                    if ((m_ld32(m, (uint32_t)x19 + 0xc40u) & 2u) != 0u) {
                        c->x[0] = x20;
                        t29_call(c, 0x011f55d0ull, 0x01dabe34ull);
                        if ((c->x[0] & 1ull) != 0ull) {
                            goto ret1;
                        }
                    }
                    w23 = 0u;
                    goto check_111d;
                }
            }
        }
        // 0x01dabeb0
        if (m_ld32(m, (uint32_t)x19 + 0xf40u) != 1u) {
            goto clear_188c_ret0;
        }
        c->x[0] = x19;
        t29_call(c, 0x01dd5bf0ull, 0x01dabeccull);
        if ((uint32_t)c->x[0] == 0xcu) {
            goto clear_188c_ret0;
        }
        c->x[0] = x20;
        c->x[1] = (uint64_t)m_ld32(m, (uint32_t)x19 + 0x230u);
        c->x[2] = 0ull;
        c->x[3] = 0ull;
        t29_call(c, 0x01e7a090ull, 0x01dabef4ull);
        if ((c->x[0] & 1ull) == 0ull) {
            goto clear_188c_ret0;
        }
        t29_call(c, 0x017bfee0ull, 0x01dabefcull);
        if ((c->x[0] & 1ull) != 0ull) {
            goto clear_188c_ret0;
        }
        c->x[0] = x19;
        c->x[1] = 0ull;
        t29_call_hle(c, hle_game_01e13cc0, 0x01e13cc0ull, 0x01dabf0cull);
        if ((c->x[0] & 1ull) != 0ull) {
            goto ret1;
        }
        t29_call(c, 0x017bfcd0ull, 0x01dabf14ull);
        if ((c->x[0] & 1ull) == 0ull) {
            goto clear_188c_ret0;
        }
        c->x[0] = x19;
        c->x[1] = 0ull;
        t29_call(c, 0x01e234a0ull, 0x01dabf24ull);
        if ((c->x[0] & 1ull) == 0ull) {
            goto clear_188c_ret0;
        }
        goto ret1;
    }

    // 0x01dabe40
    if ((w21 & 1u) != 0u) {
        c->x[0] = x19;
        t29_call(c, 0x01dd2c10ull, 0x01dabe4cull);
        if ((c->x[0] & 1ull) != 0ull) {
            w21 = 0u;
            w23 = 1u;
            goto check_111d;
        }
    }
    if (m_ld32(m, (uint32_t)x19 + 0xf40u) == 1u) {
        c->x[0] = x19;
        t29_call(c, 0x01dd5bf0ull, 0x01dabe84ull);
        if ((uint32_t)c->x[0] != 0xcu) {
            c->x[0] = x20;
            c->x[1] = (uint64_t)m_ld32(m, (uint32_t)x19 + 0x230u);
            c->x[2] = 0ull;
            c->x[3] = 1ull;
            t29_call(c, 0x01e7a090ull, 0x01dabf40ull);
            w21 = (uint32_t)c->x[0];
            w23 = 0u;
            goto check_111d;
        }
    }
    w21 = 0u;
    w23 = 0u;

check_111d:
    if (m_ld8(m, (uint32_t)x19 + 0x111du) != 0u) {
        c->x[0] = x19 + 0x1108ull;
        t29_call(c, 0x01805050ull, 0x01dabf60ull);
        if ((c->x[0] & 1ull) == 0ull) {
            goto clear_188c_ret0;
        }
    }
    if (w23 != 0u || (w21 & 1u) == 0u) {
        goto clear_188c_ret0;
    }

    c->x[0] = x19;
    t29_call(c, 0x01dc80a0ull, 0x01dabf74ull);
    if ((c->x[0] & 1ull) != 0ull) {
        v_set_f32_zero_hi(c, 0u, 0.0f);
        c->x[0] = x19;
        t29_call(c, 0x01e2ce20ull, 0x01dabf84ull);
    }

    c->x[0] = x19;
    t29_call(c, 0x01e25750ull, 0x01dabf8cull);
    if ((c->x[0] & 1ull) != 0ull) {
        goto ret1;
    }

    c->x[0] = x19;
    t29_call(c, 0x01e25980ull, 0x01dabf98ull);
    if ((c->x[0] & 1ull) != 0ull) {
        t29_call(c, 0x02574c80ull, 0x01dabfa0ull);
        if ((c->x[0] & 1ull) != 0ull) {
            goto clear_188c_ret0;
        }
    }

    c->x[0] = x19;
    t29_call(c, 0x01e25980ull, 0x01dabfacull);
    if ((w22 & (uint32_t)c->x[0]) == 1u) {
        goto clear_188c_ret0;
    }

    t29_call(c, 0x017bfee0ull, 0x01dabfbcull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = x19;
        c->x[1] = 0ull;
        t29_call_hle(c, hle_game_01e13cc0, 0x01e13cc0ull, 0x01dac024ull);
        if ((c->x[0] & 1ull) != 0ull) {
            goto ret1;
        }
        t29_call(c, 0x017bfcd0ull, 0x01dac02cull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = x19;
            c->x[1] = 0ull;
            t29_call(c, 0x01e234a0ull, 0x01dac03cull);
            if ((c->x[0] & 1ull) != 0ull) {
                goto ret1;
            }
        }
    }

    c->x[0] = x19;
    c->x[1] = 0ull;
    t29_call(c, 0x01dae8c0ull, 0x01dabfccull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = x20;
        t29_call(c, 0x01e70590ull, 0x01dabfd8ull);
        uint32_t bits_va = (uint32_t)c->x[0];
        m_st32(m, bits_va, m_ld32(m, bits_va) & ~(1u << 13));
        goto ret1;
    }

    c->x[0] = x19;
    t29_call(c, 0x01e254a0ull, 0x01dac04cull);
    if ((c->x[0] & 1ull) == 0ull) {
        t29_call(c, 0x01e5abb0ull, 0x01dac054ull);
        if ((c->x[0] & 1ull) == 0ull) {
            c->x[0]  = 0ull;
            c->x[30] = saved_lr;
            return;
        }
    }

    c->x[0] = x19;
    c->x[1] = 0ull;
    t29_call(c, 0x01daea20ull, 0x01dac064ull);
    if ((c->x[0] & 1ull) != 0ull) {
        goto ret1;
    }

    t29_call(c, 0x017bfcd0ull, 0x01dac06cull);
    c->x[0]  = 0ull;
    c->x[30] = saved_lr;
    return;

clear_188c_ret0:
    m_st8(m, (uint32_t)x19 + 0x188cu, 0u);
    c->x[0]  = 0ull;
    c->x[30] = saved_lr;
    return;

ret1:
    c->x[0]  = 1ull;
    c->x[30] = saved_lr;
}

// ============================================================================
// 10. 0x01da7ef0: Player::updateAction (251 insns, 2.80% incl)
//     Direct native call to hle_game_01dabc30.
// ============================================================================
static void t29_copy_safe_str(uint8_t *m, uint32_t buf_va, uint32_t src_va) {
    uint64_t dst = m_ld64(m, buf_va);
    if (dst == (uint64_t)src_va) {
        return;
    }
    uint8_t nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
    uint32_t len = 0u;
    if (m_ld8(m, src_va) != nul) {
        uint64_t x8 = 0ull;
        for (;;) {
            if ((x8 >> 19) != 0ull) {
                len = 0u;
                break;
            }
            if (m_ld8(m, src_va + (uint32_t)x8 + 1u) == nul) {
                len = (uint32_t)x8 + 1u;
                break;
            }
            x8 += 2ull;
            if (m_ld8(m, src_va + (uint32_t)x8) == nul) {
                len = (uint32_t)x8;
                break;
            }
        }
    }
    int32_t cap = (int32_t)m_ld32(m, buf_va + 8u);
    int32_t n   = ((int32_t)len < cap) ? (int32_t)len : (cap - 1);
    if (n > 0) {
        memcpy(m + (uint32_t)dst, m + src_va, (size_t)n);
    }
    m_st8(m, (uint32_t)dst + (uint32_t)n, nul);
}

ACNH_HOT void hle_game_01da7ef0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint32_t sp       = (uint32_t)(saved_sp - 0x1a0ull);
    c->sp             = (uint64_t)sp;

    uint64_t x20 = c->x[0];
    c->x[0] = m_ld64(m, (uint32_t)x20 + 0x60u);
    t29_call(c, 0x01047130ull, 0x01da7f14ull);
    if ((c->x[0] & 1ull) != 0ull) {
        goto done;
    }

    c->x[0] = x20;
    t29_call(c, 0x01dc80a0ull, 0x01da7f20ull);
    if ((c->x[0] & 1ull) != 0ull) {
        m_st32(m, (uint32_t)x20 + 0x12fcu, 0x3f800000u);
        c->x[0] = x20;
        t29_call(c, 0x01dab940ull, 0x01da7f34ull);
        c->x[0] = x20;
        t29_call_hle(c, hle_game_01dabc30, 0x01dabc30ull, 0x01da7f3cull);
        if ((c->x[0] & 1ull) != 0ull) {
            m_st16(m, (uint32_t)x20 + 0x580u, 0u);
        }
    } else {
        c->x[0] = x20;
        t29_call(c, 0x01dc80a0ull, 0x01da7f50ull);
        uint32_t flg = m_ld32(m, (uint32_t)x20 + 0xefcu);
        if ((c->x[0] & 1ull) == 0ull && (flg & 8u) != 0u) {
            flg |= 0x800000u;
        } else {
            flg &= ~0x800000u;
        }
        m_st32(m, (uint32_t)x20 + 0xefcu, flg);
    }

    c->x[0] = x20;
    t29_call(c, 0x01e2c510ull, 0x01da7f7cull);

    uint64_t x19 = x20 + 0x1688ull;
    c->x[0] = x19;
    t29_call(c, 0x01805050ull, 0x01da7f8cull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = x19;
        t29_call(c, 0x01804f80ull, 0x01da7f98ull);
    }
    c->x[0] = x19;
    t29_call(c, 0x01804fd0ull, 0x01da7fa0ull);

    x19 = x20 + 0x15e8ull;
    c->x[0] = x19;
    t29_call(c, 0x01e70590ull, 0x01da7fb0ull);
    if ((m_ld32(m, (uint32_t)c->x[0]) & (1u << 10)) == 0u) {
        goto done;
    }

    c->x[0] = x20;
    t29_call(c, 0x017bc0b0ull, 0x01da7fe8ull);
    {
        uint64_t obj = c->x[0];
        uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0xf8u);
        c->x[0] = obj;
        t29_call(c, fn, 0x01da7ff4ull);
    }
    if ((c->x[0] & 1ull) == 0ull) {
        goto clear_bit10;
    }

    c->x[0] = x19;
    t29_call(c, 0x011f2800ull, 0x01da8000ull);
    if ((uint32_t)c->x[0] != 0x11u) {
        c->x[0] = x19;
        t29_call(c, 0x011f2800ull, 0x01da8018ull);
        if ((uint32_t)c->x[0] != 8u) {
            c->x[0] = x19;
            t29_call(c, 0x011f5c70ull, 0x01da80bcull);
            if ((uint32_t)c->x[0] != 0u) {
                goto clear_bit10;
            }
            c->x[0] = x19;
            t29_call(c, 0x011f5cb0ull, 0x01da80c8ull);
            if ((uint32_t)c->x[0] != 0u) {
                goto clear_bit10;
            }
        }
    }

    c->x[0] = x19;
    c->x[1] = (uint64_t)m_ld32(m, (uint32_t)x20 + 0x230u);
    c->x[2] = 0ull;
    c->x[3] = 1ull;
    t29_call(c, 0x01e7a090ull, 0x01da8034ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = x20;
        t29_call(c, 0x01dd5bf0ull, 0x01da8040ull);
        if ((uint32_t)c->x[0] != 0x44u) {
            goto done;
        }
    }

    c->x[0] = (uint64_t)(sp + 8u);
    t29_call(c, 0x01ea5b50ull, 0x01da8050ull);

    t29_copy_safe_str(m, sp + 0xc0u, 0x03929b35u); // "PlayerComplete"
    t29_copy_safe_str(m, sp + 0x10u, 0x039a1d6bu); // "Player_InsectDemo"
    t29_copy_safe_str(m, sp + 0x68u, 0x03976414u); // "CockroachCleanup"

    m_st8(m, sp + 0x110u, 1u);
    m_st8(m, sp + 0x13cu, 1u);
    m_st32(m, sp + 0x140u, 9u);
    m_st32(m, sp + 0x14cu, 0x3cu);

    c->x[0] = x19;
    c->x[1] = (uint64_t)(sp + 8u);
    c->x[2] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d1c88u));
    t29_call(c, 0x01e89c10ull, 0x01da829cull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = x19;
        t29_call(c, 0x01e70590ull, 0x01da82a8ull);
        uint32_t bits_va = (uint32_t)c->x[0];
        m_st32(m, bits_va, m_ld32(m, bits_va) & ~(1u << 10));
    }
    goto done;

clear_bit10:
    c->x[0] = x19;
    t29_call(c, 0x01e70590ull, 0x01da80d4ull);
    {
        uint32_t bits_va = (uint32_t)c->x[0];
        m_st32(m, bits_va, m_ld32(m, bits_va) & ~(1u << 10));
    }

done:
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 13. 0x017493b0: WorldField::updateEnvUBO (443 insns, 0.39% self Island)
//     Eliminates 4x ldarb atomic barriers; exact 0-ULP FP & UBO staging.
// ============================================================================
ACNH_HOT void hle_game_017493b0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint32_t sp       = (uint32_t)(saved_sp - 0xb0ull);
    c->sp             = (uint64_t)sp;

    uint64_t x19 = c->x[0];
    uint32_t p8  = m_ldp32(m, (uint32_t)x19 + 8u);
    uint64_t x2  = m_ld64(m, p8 + 0x4a0u);
    if (x2 != 0ull) {
        uint32_t p240 = m_ldp32(m, p8 + 0x240u);
        uint64_t p308 = m_ld64(m, p240 + 0x308u);
        c->x[0] = x19;
        c->x[1] = p308 + 8ull;
        c->x[2] = x2;
        t29_call(c, 0x02b4f9c0ull, 0x017493fcull);
    }

    if (m_ld8(m, (uint32_t)x19 + 0x20u) != 0u) {
        c->x[0]  = 1ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    uint64_t x21 = m_ld64(m, (uint32_t)x19 + 0x18u);
    if (x21 == 0ull) {
        c->x[0]  = 0ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    uint64_t x20 = m_ld64(m, (uint32_t)x21 + 0xc8u);
    uint64_t x24 = m_ld64(m, (uint32_t)x21 + 0xa8u);
    uint64_t x26 = m_ld64(m, (uint32_t)x20 + 0x10u);

    c->x[0] = x19;
    t29_call(c, 0x028cd660ull, 0x01749428ull);
    uint64_t x25 = c->x[0];

    uint64_t x22 = m_ld64(m, (uint32_t)x19 + 8u);
    uint64_t x23 = m_ld64(m, m_ldp32(m, (uint32_t)x22 + 0x78u) + 0x1d0u);
    uint32_t w28 = m_ld32(m, (uint32_t)x20 + 0x88u);

    c->x[0] = x19;
    t29_call(c, 0x028cd680ull, 0x01749444ull);

    m_st64(m, sp + 0x20u, 0ull);
    m_st64(m, sp + 0x28u, 0ull);
    c->x[0] = x25;
    c->x[1] = (uint64_t)(sp + 0x18u);
    c->x[2] = 0x140ull;
    t29_call(c, 0x02b41670ull, 0x01749458ull);

    uint64_t x27 = m_ld64(m, sp + 0x18u);
    if (x27 == 0ull) {
        c->x[0]  = 0ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    uint32_t p10      = m_ldp32(m, m_ldp32(m, (uint32_t)x22 + 0x240u) + 0x10u);
    uint64_t x25_flag = m_ld64(m, p10 + 0x968u);
    uint64_t x20_flag = m_ld64(m, p10 + 0x970u);

    if (x26 != 0ull && (x20_flag & 0x200ull) != 0ull) {
        c->x[0] = x26 + 0x15f8ull;
        t29_call(c, 0x02b26e90ull, 0x01749488ull);
        if ((c->x[0] & 1ull) != 0ull) {
            uint32_t src = m_ldp32(m, m_ldp32(m, (uint32_t)x26 + 0x1a78u) + 0x378u);
            memcpy(m + (uint32_t)x27 + 0x50u, m + src + 0x2e0u, 0x40u);

            uint64_t p18 = m_ld64(m, (uint32_t)x20 + 0x18u);
            c->x[0] = x24;
            c->x[1] = x25;
            c->x[2] = 0x23ull;
            c->x[3] = m_ld64(m, (uint32_t)p18 + 0x20u);
            t29_call(c, 0x02b41500ull, 0x017494e4ull);

            c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0780u));
            c->x[1] = (w28 != 0u) ? 1ull : 0ull;
            t29_call(c, 0x01795ae0ull, 0x01749508ull);
            m_st32(m, (uint32_t)x27, m_ld32(m, (uint32_t)c->x[0] + 0x37cu));
        }
    }

    if (x26 != 0ull) {
        if ((x20_flag & 2ull) != 0ull) {
            uint64_t low2 = x25_flag & 3ull;
            uint64_t bit16_inv = (uint64_t)((~((uint32_t)x25_flag >> 16)) & 1u);
            if ((bit16_inv | low2) != 0ull) {
                uint64_t is_nz = (w28 != 0u) ? 1ull : 0ull;
                c->x[0] = m_ld64(m, m_ldp32(m, m_ldp32(m, 0x042d0780u)) + 0x70u);
                c->x[1] = is_nz;
                t29_call(c, 0x0177a0e0ull, 0x01749558ull);

                uint32_t vptr = (uint32_t)c->x[0];
                float vx = m_ldf32(m, vptr);
                float vy = m_ldf32(m, vptr + 4u);
                float vz = m_ldf32(m, vptr + 8u);
                float len_sq = (vx * vx + vy * vy) + vz * vz;
                float len = t29_fsqrt_f32(c, len_sq, 0x0174958cull);

                uint32_t ox = 0u;
                uint32_t oy = 0u;
                uint32_t oz = 0u;
                if (len > 0.0f) {
                    float inv = 1.0f / len;
                    ox = f32_to_u32(inv * m_ldf32(m, vptr));
                    oy = f32_to_u32(inv * m_ldf32(m, vptr + 4u));
                    oz = f32_to_u32(inv * m_ldf32(m, vptr + 8u));
                }
                m_st32(m, (uint32_t)x27 + 0x40u, ox);
                m_st32(m, (uint32_t)x27 + 0x44u, oy);
                m_st32(m, (uint32_t)x27 + 0x48u, oz);
                m_st32(m, (uint32_t)x27 + 0x4cu, 0u);

                c->x[0] = m_ld64(m, m_ldp32(m, m_ldp32(m, 0x042d0780u)) + 0x70u);
                c->x[1] = is_nz;
                t29_call(c, 0x0177aa90ull, 0x017495e8ull);
                m_stf32(m, (uint32_t)x27 + 0x30u, v_get_f32(c, 0u));
                m_stf32(m, (uint32_t)x27 + 0x34u, v_get_f32(c, 1u));
                m_stf32(m, (uint32_t)x27 + 0x38u, v_get_f32(c, 2u));
                m_st32(m, (uint32_t)x27 + 0x3cu, 0x3f800000u);
            }

            if (low2 != 0ull) {
                uint32_t slot_780 = m_ldp32(m, 0x042d0780u);
                c->x[0] = m_ld64(m, m_ldp32(m, slot_780) + 0x70u);
                t29_call(c, 0x0177bc30ull, 0x0174961cull);
                uint64_t lobj = c->x[0];

                if (w28 == 0u && lobj != 0ull &&
                    m_ld8(m, m_ldp32(m, m_ldp32(m, slot_780) + 0x70u) + 0xc8u) != 0u) {
                    {
                        uint32_t base = m_ldp32(m, (uint32_t)lobj + 0x10u);
                        uint64_t fn   = m_ld64(m, m_ldp32(m, base + 0x280u) + 0xf0u);
                        c->x[0] = (uint64_t)(base + 0x280u);
                        t29_call(c, fn, 0x0174964cull);
                        uint32_t r = (uint32_t)c->x[0];
                        m_st64(m, (uint32_t)x27 + 0xb0u, m_ld64(m, r));
                        m_st32(m, (uint32_t)x27 + 0xb8u, m_ld32(m, r + 8u));
                        m_st32(m, (uint32_t)x27 + 0xbcu, 0x3f800000u);
                    }
                    float c0, c1, c2;
                    uint32_t c3;
                    {
                        uint32_t base = m_ldp32(m, (uint32_t)lobj + 0x10u);
                        uint64_t fn   = m_ld64(m, m_ldp32(m, base + 0x210u) + 0xf0u);
                        c->x[0] = (uint64_t)(base + 0x210u);
                        t29_call(c, fn, 0x01749674ull);
                        uint32_t r = (uint32_t)c->x[0];
                        c0 = m_ldf32(m, r);
                        c1 = m_ldf32(m, r + 4u);
                        c2 = m_ldf32(m, r + 8u);
                        c3 = m_ld32(m, r + 0xcu);
                    }
                    {
                        uint32_t base = m_ldp32(m, (uint32_t)lobj + 0x10u);
                        uint64_t fn   = m_ld64(m, m_ldp32(m, base + 0x250u) + 0xf0u);
                        c->x[0] = (uint64_t)(base + 0x250u);
                        t29_call(c, fn, 0x01749694ull);
                        float scale = m_ldf32(m, (uint32_t)c->x[0]);
                        m_st32(m, (uint32_t)x27 + 0xccu, c3);
                        m_stf32(m, (uint32_t)x27 + 0xc0u, c0 * scale);
                        m_stf32(m, (uint32_t)x27 + 0xc4u, c1 * scale);
                        m_stf32(m, (uint32_t)x27 + 0xc8u, c2 * scale);
                    }
                    {
                        uint32_t base = m_ldp32(m, (uint32_t)lobj + 0x10u);
                        uint64_t fn   = m_ld64(m, m_ldp32(m, base + 0x5a8u) + 0xf0u);
                        c->x[0] = (uint64_t)(base + 0x5a8u);
                        t29_call(c, fn, 0x017496c4ull);
                        m_stf32(m, (uint32_t)x27 + 0xd0u, 1.0f / m_ldf32(m, (uint32_t)c->x[0]));
                    }
                    {
                        uint32_t base = m_ldp32(m, (uint32_t)lobj + 0x10u);
                        uint64_t fn   = m_ld64(m, m_ldp32(m, base + 0x2b8u) + 0xf0u);
                        c->x[0] = (uint64_t)(base + 0x2b8u);
                        t29_call(c, fn, 0x017496e8ull);
                        m_st32(m, (uint32_t)x27 + 0xd4u, m_ld32(m, (uint32_t)c->x[0]));
                    }
                } else {
                    uint32_t def = m_ldp32(m, 0x042e71a8u);
                    uint32_t d0 = m_ld32(m, def);
                    uint32_t d1 = m_ld32(m, def + 4u);
                    uint32_t d2 = m_ld32(m, def + 8u);
                    uint32_t d3 = m_ld32(m, def + 0xcu);
                    m_st32(m, (uint32_t)x27 + 0xb0u, d0);
                    m_st32(m, (uint32_t)x27 + 0xb4u, d1);
                    m_st32(m, (uint32_t)x27 + 0xb8u, d2);
                    m_st32(m, (uint32_t)x27 + 0xbcu, d3);
                    m_st32(m, (uint32_t)x27 + 0xc0u, d0);
                    m_st32(m, (uint32_t)x27 + 0xc4u, d1);
                    m_st32(m, (uint32_t)x27 + 0xc8u, d2);
                    m_st32(m, (uint32_t)x27 + 0xccu, d3);
                    m_st64(m, (uint32_t)x27 + 0xd0u, 0ull);
                }

                // First env lookup (0x042e7dc0 / guard 0x042e7dc8 / rtti 0x042e7dd0)
                uint32_t idx_ptr = m_ldp32(m, m_ldp32(m, 0x042e7dc0u));
                int64_t  idx16   = (int64_t)(int16_t)m_ld16(m, idx_ptr);
                uint32_t cnt_f   = m_ld32(m, (uint32_t)x26 + 0x4f68u);
                uint64_t arr_f   = m_ld64(m, (uint32_t)x26 + 0x4f70u);
                uint32_t slot_f  = (cnt_f > (uint32_t)(int32_t)idx16)
                                       ? (uint32_t)(arr_f + (uint64_t)(idx16 << 2))
                                       : (uint32_t)arr_f;
                uint64_t env1 = 0ull;
                if (m_ld16(m, slot_f + 2u) != 0u) {
                    uint32_t h_idx = m_ld16(m, slot_f);
                    env1 = m_ld64(m, m_ldp32(m, (uint32_t)x26 + 0x4f80u) + (h_idx << 3));
                }

                uint32_t g1 = m_ldp32(m, 0x042e7dc8u);
                if (__builtin_expect((m_ld8(m, g1) & 1u) == 0u, 0)) {
                    c->x[0] = (uint64_t)g1;
                    t29_call(c, 0x0320e3e0ull, 0x017497f0ull);
                    if ((uint32_t)c->x[0] != 0u) {
                        m_st64(m, m_ldp32(m, 0x042e7dd0u), m_ld64(m, 0x042e7dd8u) + 0x10ull);
                        c->x[0] = (uint64_t)m_ldp32(m, 0x042e7dc8u);
                        t29_call(c, 0x0320e3f0ull, 0x01749818ull);
                    }
                }

                int wrote_hemi = 0;
                if (env1 != 0ull) {
                    uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)env1) + 0x48u);
                    c->x[0] = env1;
                    c->x[1] = m_ld64(m, 0x042e7dd0u);
                    t29_call(c, fn, 0x0174979cull);
                    if ((c->x[0] & 1ull) != 0ull && m_ld8(m, (uint32_t)env1 + 0x58u) != 0u) {
                        v_set_f32_zero_hi(c, 0u, m_ldf32(m, (uint32_t)env1 + 0x178u));
                        c->x[0] = env1 + 0x128ull;
                        t29_call(c, 0x029a60a0ull, 0x017497b4ull);
                        float h0 = v_get_f32(c, 0u);
                        float h1 = v_get_f32(c, 1u);
                        float h2 = v_get_f32(c, 2u);
                        float h3 = v_get_f32(c, 3u);

                        v_set_f32_zero_hi(c, 0u, m_ldf32(m, (uint32_t)env1 + 0x178u));
                        c->x[0] = env1 + 0x150ull;
                        t29_call(c, 0x029a60a0ull, 0x017497d0ull);
                        m_stf32(m, (uint32_t)x27 + 0x10u, h0);
                        m_stf32(m, (uint32_t)x27 + 0x14u, h1);
                        m_stf32(m, (uint32_t)x27 + 0x18u, h2);
                        m_stf32(m, (uint32_t)x27 + 0x1cu, h3);
                        m_stf32(m, (uint32_t)x27 + 0x20u, v_get_f32(c, 0u));
                        m_stf32(m, (uint32_t)x27 + 0x24u, v_get_f32(c, 1u));
                        m_stf32(m, (uint32_t)x27 + 0x28u, v_get_f32(c, 2u));
                        m_stf32(m, (uint32_t)x27 + 0x2cu, v_get_f32(c, 3u));
                        wrote_hemi = 1;
                    }
                }
                if (!wrote_hemi) {
                    m_st64(m, (uint32_t)x27 + 0x10u, 0ull);
                    m_st64(m, (uint32_t)x27 + 0x18u, 0x3f80000000000000ull);
                    m_st64(m, (uint32_t)x27 + 0x20u, 0ull);
                    m_st64(m, (uint32_t)x27 + 0x28u, 0x3f80000000000000ull);
                }

                c->x[0] = x24;
                c->x[1] = x25;
                c->x[2] = 0x18ull;
                c->x[3] = m_ld64(m, m_ldp32(m, (uint32_t)x20 + 0x18u) + 0xc8u);
                t29_call(c, 0x02b41500ull, 0x01749844ull);
            }

            // Second env lookup (0x042e7de0 / guard 0x042e7de8 / rtti 0x042e7df0)
            uint32_t idx2_ptr = m_ldp32(m, m_ldp32(m, 0x042e7de0u));
            int64_t  idx2_16  = (int64_t)(int16_t)m_ld16(m, idx2_ptr);
            uint32_t cnt_f2   = m_ld32(m, (uint32_t)x26 + 0x4f68u);
            uint64_t arr_f2   = m_ld64(m, (uint32_t)x26 + 0x4f70u);
            uint32_t slot_f2  = (cnt_f2 > (uint32_t)(int32_t)idx2_16)
                                    ? (uint32_t)(arr_f2 + (uint64_t)(idx2_16 << 2))
                                    : (uint32_t)arr_f2;
            uint64_t env2 = 0ull;
            if (m_ld16(m, slot_f2 + 2u) != 0u) {
                uint32_t h_idx = m_ld16(m, slot_f2);
                env2 = m_ld64(m, m_ldp32(m, (uint32_t)x26 + 0x4f80u) + (h_idx << 3));
            }

            uint32_t g2 = m_ldp32(m, 0x042e7de8u);
            if (__builtin_expect((m_ld8(m, g2) & 1u) == 0u, 0)) {
                c->x[0] = (uint64_t)g2;
                t29_call(c, 0x0320e3e0ull, 0x01749a6cull);
                if ((uint32_t)c->x[0] != 0u) {
                    m_st64(m, m_ldp32(m, 0x042e7df0u), m_ld64(m, 0x042e7dd8u) + 0x10ull);
                    c->x[0] = (uint64_t)m_ldp32(m, 0x042e7de8u);
                    t29_call(c, 0x0320e3f0ull, 0x01749a94ull);
                }
            }

            if (env2 != 0ull) {
                uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)env2) + 0x48u);
                c->x[0] = env2;
                c->x[1] = m_ld64(m, 0x042e7df0u);
                t29_call(c, fn, 0x017498c4ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    m_st64(m, (uint32_t)x27 + 0x90u, m_ld64(m, (uint32_t)env2 + 0x188u));
                    m_st32(m, (uint32_t)x27 + 0x98u, m_ld32(m, (uint32_t)env2 + 0x190u));
                    m_st32(m, (uint32_t)x27 + 0x9cu, m_ld32(m, (uint32_t)env2 + 0x194u));

                    float s1 = m_ldf32(m, (uint32_t)env2 + 0x148u);
                    float s0 = m_ldf32(m, (uint32_t)env2 + 0x128u);
                    float diff = s1 - s0;
                    float inv  = (diff != 0.0f) ? (1.0f / diff) : 1.0f;
                    float negp = t29_fneg_f32(s0 * inv);
                    m_stf32(m, (uint32_t)x27 + 0xa0u, negp);
                    m_stf32(m, (uint32_t)x27 + 0xa4u, inv);
                }
            }

            uint32_t slot_780 = m_ldp32(m, 0x042d0780u);
            uint64_t is_nz    = (w28 != 0u) ? 1ull : 0ull;
            c->x[0] = m_ld64(m, slot_780);
            c->x[1] = is_nz;
            t29_call(c, 0x01795ae0ull, 0x01749924ull);
            {
                uint32_t r = (uint32_t)c->x[0];
                m_st32(m, (uint32_t)x27 + 0xf0u, m_ld32(m, r + 0x3a0u));
                m_st32(m, (uint32_t)x27 + 0xf4u, m_ld32(m, r + 0x3a4u));
                m_st32(m, (uint32_t)x27 + 0xf8u, m_ld32(m, r + 0x3b4u));
                m_st32(m, (uint32_t)x27 + 0xfcu, m_ld32(m, r + 0x3b8u));
                m_st64(m, (uint32_t)x27 + 0xe0u, m_ld64(m, r + 0x3a8u));
                m_st32(m, (uint32_t)x27 + 0xe8u, m_ld32(m, r + 0x3b0u));
                m_st32(m, (uint32_t)x27 + 0xecu, m_ld32(m, r + 0x3c0u));
            }

            c->x[0] = m_ld64(m, slot_780);
            c->x[1] = is_nz;
            t29_call(c, 0x01795ae0ull, 0x01749964ull);
            m_st32(m, (uint32_t)x27 + 0x104u, m_ld32(m, (uint32_t)c->x[0] + 0x750u));
        }

        // 0x01749970
        uint32_t scn = m_ldp32(m, m_ldp32(m, 0x042d0780u));
        uint32_t p70 = m_ldp32(m, scn + 0x70u);
        float s0 = m_ldf32(m, p70 + 0x26cu);
        float s1 = m_ldf32(m, p70 + 0x270u);
        float s3 = m_ldf32(m, p70 + 0x274u);
        float s2 = m_ldf32(m, p70 + 0x27cu);

        m_st64(m, (uint32_t)x27 + 0x110u, m_ld64(m, p70 + 0x24cu));
        m_st32(m, (uint32_t)x27 + 0x118u, m_ld32(m, p70 + 0x254u));
        m_st32(m, (uint32_t)x27 + 0x11cu, m_ld32(m, p70 + 0x258u));
        m_stf32(m, (uint32_t)x27 + 0x120u, s0 * s2);
        m_stf32(m, (uint32_t)x27 + 0x124u, s1 * s2);
        m_stf32(m, (uint32_t)x27 + 0x128u, s3 * s2);
        m_st32(m, (uint32_t)x27 + 0x12cu, m_ld32(m, p70 + 0x278u));
        m_st32(m, (uint32_t)x27 + 0x130u, m_ld32(m, p70 + 0x25cu));
        m_st64(m, (uint32_t)x27 + 0x134u, m_ld64(m, p70 + 0x260u));
        m_st32(m, (uint32_t)x27 + 0x13cu, m_ld32(m, p70 + 0x268u));

        if (x23 != 0ull) {
            m_st32(m, (uint32_t)x27 + 0x100u, m_ld32(m, (uint32_t)x23));
        } else {
            c->x[0] = (uint64_t)p70;
            t29_call(c, 0x0177aba0ull, 0x01749a00ull);
            m_stf32(m, (uint32_t)x27 + 0x100u, v_get_f32(c, 0u));
        }
    }

    // 0x01749a04
    c->x[0] = x22;
    c->x[1] = x21;
    t29_call(c, 0x01749aa0ull, 0x01749a10ull);

    c->x[0] = x19;
    t29_call(c, 0x028cd630ull, 0x01749a18ull);

    c->x[1] = c->x[0];
    c->x[0] = x24;
    c->x[2] = (uint64_t)(sp + 0x18u);
    c->x[3] = 1ull;
    c->x[4] = 0x140ull;
    t29_call(c, 0x02b416e0ull, 0x01749a34ull);

    c->x[0]  = 1ull;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 14. 0x02b23f30: gsys::ModelSceneShadow::calcView (494 insns, 0.30% self)
//     Direct weak C calls to hle_game_01058f00 & hle_game_029a6c70, skips
//     1-insn `ret` no-op 0x029a6c50, eliminates ldarb barrier, compacts 4x
//     unrolled clip-plane normalize loop into a single tight C loop.
// ============================================================================
ACNH_HOT void hle_game_02b23f30(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint64_t x23 = c->x[1];

    uint32_t cfg0 = m_ldp32(m, (uint32_t)x19 + 8u);
    if (m_ld8(m, cfg0 + 0xa10u) == 0u ||
        m_ld8(m, cfg0 + 0x4d0u) == 0u ||
        m_ld8(m, cfg0 + 0x1660u) != 0u) {
        return;
    }
    uint32_t v_idx = m_ld8(m, (uint32_t)x23 + 8u);
    if ((m_ld32(m, (uint32_t)x19 + 0x550u) & (1u << (v_idx & 31u))) == 0u) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint32_t sp       = (uint32_t)(saved_sp - 0x160ull);
    c->sp             = (uint64_t)sp;

    uint64_t x22 = m_ld64(m, (uint32_t)x23 + 0x3d0u);
    uint64_t cam = 0ull;
    if ((m_ld8(m, (uint32_t)x19 + 0x43cu) & 8u) != 0u) {
        uint64_t p78 = m_ld64(m, (uint32_t)x22 + 0x78u);
        cam = (p78 != 0ull) ? p78 : m_ld64(m, 0x0431a0c0u);
    } else {
        c->x[0] = x22;
        t29_call(c, 0x02a25050ull, 0x02b23fa8ull);
        cam = c->x[0];
    }
    uint64_t x21 = cam + 8ull;

    c->x[0] = x22;
    t29_call(c, 0x02a25090ull, 0x02b23fccull);
    t29_call_hle(c, hle_game_029a6c70, 0x029a6c70ull, 0x02b23fd0ull);
    uint64_t x24 = c->x[0];

    v_idx = m_ld8(m, (uint32_t)x23 + 8u);
    uint32_t cnt478 = m_ld32(m, (uint32_t)x19 + 0x478u);
    uint64_t arr480 = m_ld64(m, (uint32_t)x19 + 0x480u);
    uint64_t x20    = (cnt478 > v_idx) ? (arr480 + (uint64_t)v_idx * 0x1010ull) : arr480;

    c->x[0] = x20;
    t29_call(c, 0x02aa11b0ull, 0x02b23ff8ull);

    {
        uint32_t cfg1  = m_ldp32(m, (uint32_t)x19 + 8u);
        uint32_t bit   = 1u << (m_ld8(m, (uint32_t)x23 + 8u) & 31u);
        uint32_t m554  = m_ld32(m, (uint32_t)x19 + 0x554u);
        if (m_ld8(m, cfg1 + 0x1800u) != 0u) {
            m_st32(m, (uint32_t)x19 + 0x554u, m554 | bit);
        } else {
            m_st32(m, (uint32_t)x19 + 0x554u, m554 & ~bit);
        }
    }

    if ((m_ld8(m, (uint32_t)x19 + 0x558u) & 1u) != 0u &&
        m_ld64(m, (uint32_t)x19 + 0x560u) != 0ull &&
        m_ld64(m, (uint32_t)x19 + 0x568u) != 0ull) {
        uint32_t w25 = m_ld8(m, (uint32_t)x23 + 8u);
        int32_t  w26 = (int32_t)(int8_t)m_ld8(m, (uint32_t)x19 + 0x559u);
        int32_t  w27 = (int32_t)(int8_t)m_ld8(m, (uint32_t)x19 + 0x55au);
        if ((int32_t)w25 == w26) {
            m_st8(m, (uint32_t)x20 + 0x488u, 1u);
            uint32_t p3d0 = m_ldp32(m, (uint32_t)x23 + 0x3d0u);
            if ((m_ld8(m, p3d0 + 0xd49u) & 8u) == 0u) {
                c->x[0] = x20;
                c->x[1] = 0ull;
                t29_call(c, 0x02aa11d0ull, 0x02b24084ull);
            }
        }
        if ((int32_t)w25 == w27) {
            uint32_t bit  = 1u << (m_ld8(m, (uint32_t)x23 + 8u) & 31u);
            uint32_t m554 = m_ld32(m, (uint32_t)x19 + 0x554u);
            m_st32(m, (uint32_t)x19 + 0x554u, m554 & ~bit);
            x21 = x19 + 0x570ull;
            x24 = x19 + 0x5d0ull;
        } else if ((int32_t)w25 == w26) {
            x21 = x19 + 0x570ull;
            x24 = x19 + 0x5d0ull;
        }
    }

    // Default light direction: -[0x042e5f18] stored at x29-0x88 = sp+0xc8
    {
        uint32_t dir_p = m_ldp32(m, 0x042e5f18u);
        m_stf32(m, sp + 0xc8u, t29_fneg_f32(m_ldf32(m, dir_p)));
        m_stf32(m, sp + 0xccu, t29_fneg_f32(m_ldf32(m, dir_p + 4u)));
        m_stf32(m, sp + 0xd0u, t29_fneg_f32(m_ldf32(m, dir_p + 8u)));
    }

    uint64_t x25 = m_ld64(m, (uint32_t)x19 + 0x548u);
    if (x25 != 0ull) {
        uint32_t g_ptr = m_ldp32(m, 0x042e8528u);
        if (__builtin_expect((m_ld8(m, g_ptr) & 1u) == 0u, 0)) {
            c->x[0] = (uint64_t)g_ptr;
            t29_call(c, 0x0320e3e0ull, 0x02b246bcull);
            if ((uint32_t)c->x[0] != 0u) {
                m_st64(m, m_ldp32(m, 0x042e8530u), m_ld64(m, 0x042e7dd8u) + 0x10ull);
                c->x[0] = (uint64_t)m_ldp32(m, 0x042e8528u);
                t29_call(c, 0x0320e3f0ull, 0x02b246e4ull);
            }
        }
        {
            uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x25) + 0x48u);
            c->x[0] = x25;
            c->x[1] = m_ld64(m, 0x042e8530u);
            t29_call(c, fn, 0x02b2410cull);
        }
        if ((c->x[0] & 1ull) == 0ull) {
            x25 = 0ull;
        }
        memcpy(m + sp, m + (uint32_t)x21, 0x30u);
        c->x[0] = (uint64_t)(sp + 0x30u);
        c->x[1] = x21;
        t29_call_hle(c, hle_game_01058f00, 0x01058f00ull, 0x02b2413cull);

        memcpy(m + sp + 0x60u, m + (uint32_t)x24, 0x40u);
        {
            uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x25) + 0x68u);
            c->x[0] = x25;
            c->x[1] = (uint64_t)sp;
            c->x[2] = (uint64_t)m_ld8(m, (uint32_t)x23 + 8u);
            t29_call(c, fn, 0x02b24174ull);
        }

        uint32_t vi   = m_ld8(m, (uint32_t)x23 + 8u);
        uint32_t cnt2 = m_ld32(m, (uint32_t)x25 + 0x200u);
        uint64_t arr2 = m_ld64(m, (uint32_t)x25 + 0x208u);
        uint32_t dp   = (cnt2 > vi) ? (uint32_t)(arr2 + (uint64_t)vi * 0xcull) : (uint32_t)arr2;

        float dx = m_ldf32(m, dp);
        float dy = m_ldf32(m, dp + 4u);
        float dz = m_ldf32(m, dp + 8u);
        m_stf32(m, sp + 0xc8u, dx);
        m_stf32(m, sp + 0xccu, dy);
        m_stf32(m, sp + 0xd0u, dz);

        float len_sq = (dz * dz) + (dx * dx + dy * dy);
        float len    = t29_fsqrt_f32(c, len_sq, 0x02b241d4ull);
        if (len > 0.0f) {
            float inv = 1.0f / len;
            m_stf32(m, sp + 0xc8u, inv * m_ldf32(m, sp + 0xc8u));
            m_stf32(m, sp + 0xccu, inv * m_ldf32(m, sp + 0xccu));
            m_stf32(m, sp + 0xd0u, inv * m_ldf32(m, sp + 0xd0u));
        }

        m_st8(m, (uint32_t)x20 + 0xf68u, 1u);
        c->x[0] = x20 + 0xf6cull;
        c->x[1] = (uint64_t)(sp + 0xc8u);
        t29_call(c, 0x02aa2630ull, 0x02b24214ull);
    }

    // Shadow config entry x23_cfg = [x19+8] + 0x1968
    uint32_t x23_cfg = m_ldp32(m, (uint32_t)x19 + 8u) + 0x1968u;
    if ((m_ld8(m, (uint32_t)x19 + 0x43cu) & 2u) == 0u) {
        int32_t w12 = (int32_t)m_ld32(m, (uint32_t)x20 + 0x238u);
        if (w12 >= 1) {
            for (uint32_t i = 0u; i < (uint32_t)w12; i++) {
                uint32_t src = (i < 4u) ? (x23_cfg + 0x40u + (i << 5)) : (x23_cfg + 0x40u);
                uint32_t dst = m_ldp32(m, (uint32_t)x20 + 0x318u);
                m_st32(m, dst + (i << 2), m_ld32(m, src + 0x18u));
            }
            w12 = (int32_t)m_ld32(m, (uint32_t)x20 + 0x238u);
        }
        uint32_t dst = m_ldp32(m, (uint32_t)x20 + 0x318u);
        m_st32(m, dst + (uint32_t)((int64_t)w12 << 2), m_ld32(m, x23_cfg + 0xd8u));
    }

    memmove(m + sp, m + (uint32_t)x21, 0x30u);
    c->x[0] = (uint64_t)(sp + 0xd8u);
    c->x[1] = (uint64_t)sp;
    t29_call(c, 0x02a9fca0ull, 0x02b24318ull);

    {
        float a0  = m_ldf32(m, sp + 0xd8u);
        float a1  = m_ldf32(m, sp + 0xdcu);
        float a2  = m_ldf32(m, sp + 0xe0u);
        float b0  = m_ldf32(m, sp + 0xc8u);
        float b1  = m_ldf32(m, sp + 0xccu);
        float b2  = m_ldf32(m, sp + 0xd0u);
        float dot = (a0 * b0 + a1 * b1) + a2 * b2;
        if (dot < 0.0f) {
            dot = t29_fneg_f32(dot);
        }
        float s1_cfg = m_ldf32(m, x23_cfg + 0xf8u);
        float s3_cfg = m_ldf32(m, x23_cfg + 0x118u);
        float out1, out0;
        if ((m_ld16(m, (uint32_t)x19 + 0x43cu) & 0x40u) != 0u) {
            out1 = s1_cfg;
            out0 = s3_cfg;
        } else {
            out1 = s1_cfg * (1.0f - dot);
            out0 = s3_cfg * dot;
        }
        m_stf32(m, (uint32_t)x20 + 0x2b8u, out1);
        m_stf32(m, (uint32_t)x20 + 0x2d8u, out0);
    }

    c->x[0] = x22;
    t29_call(c, 0x02a25090ull, 0x02b24380ull);
    x22 = c->x[0];

    memcpy(m + sp + 8u, m + (uint32_t)x22 + 8u, 0x90u);
    m_st64(m, sp, m_ld64(m, 0x042e8198u) + 0x10ull);
    m_st64(m, sp + 0x98u, m_ld64(m, (uint32_t)x22 + 0x98u));
    m_st64(m, sp + 0xa0u, m_ld64(m, (uint32_t)x22 + 0xa0u));
    m_st64(m, sp + 0xa8u, m_ld64(m, (uint32_t)x22 + 0xa8u));
    m_st64(m, sp + 0xb0u, m_ld64(m, (uint32_t)x22 + 0xb0u));
    m_st32(m, sp + 0xb8u, m_ld32(m, (uint32_t)x22 + 0xb8u));

    c->x[0] = (uint64_t)sp;
    t29_call(c, 0x029a7390ull, 0x02b243ccull);

    {
        float fov = v_get_f32(c, 0u) + m_ldf32(m, (uint32_t)x19 + 0x1648u) * m_ldf32(m, 0x039d5eccu);
        v_set_f32_zero_hi(c, 0u, fov);
        c->x[0] = (uint64_t)sp;
        t29_call(c, 0x029a71c0ull, 0x02b243e8ull);
    }

    c->x[0] = (uint64_t)sp;
    t29_call_hle(c, hle_game_029a6c70, 0x029a6c70ull, 0x02b243f0ull);

    c->x[2] = c->x[0];
    c->x[0] = x20;
    c->x[1] = x21;
    t29_call(c, 0x02aa1380ull, 0x02b24400ull);
    // 0x029a6c50 is 1-insn `ret` no-op (skipped)

    // 4 clip planes controlled by bits 0..3 of [[x19+8] + 0x16c0]
    static const uint32_t k_sqrt_lr[4] = { 0x02b24470u, 0x02b244f4u, 0x02b24578u, 0x02b245fcu };
    static const uint32_t k_push_lr[4] = { 0x02b244a8u, 0x02b2452cu, 0x02b245b0u, 0x02b24634u };
    for (uint32_t bit = 0u; bit < 4u; bit++) {
        uint32_t cfg = m_ldp32(m, (uint32_t)x19 + 8u);
        if (((m_ld32(m, cfg + 0x16c0u) >> bit) & 1u) != 0u) {
            uint32_t off = 0x1700u + bit * 0x28u;
            float    px  = m_ldf32(m, cfg + off);
            float    py  = m_ldf32(m, cfg + off + 4u);
            float    pz  = m_ldf32(m, cfg + off + 8u);
            uint32_t pw  = m_ld32(m, cfg + off + 0xcu);
            m_stf32(m, sp, px);
            m_stf32(m, sp + 4u, py);
            m_stf32(m, sp + 8u, pz);

            float len_sq = (px * px + py * py) + pz * pz;
            float len    = t29_fsqrt_f32(c, len_sq, (uint64_t)k_sqrt_lr[bit]);
            if (len > 0.0f) {
                float inv = 1.0f / len;
                m_stf32(m, sp, inv * m_ldf32(m, sp));
                m_stf32(m, sp + 4u, inv * m_ldf32(m, sp + 4u));
                m_stf32(m, sp + 8u, inv * m_ldf32(m, sp + 8u));
            }
            m_st32(m, sp + 0xcu, pw);
            c->x[0] = x20;
            c->x[1] = (uint64_t)sp;
            t29_call(c, 0x02aa23d0ull, (uint64_t)k_push_lr[bit]);
        }
    }

    int32_t extra_cnt = (int32_t)m_ld32(m, (uint32_t)x19 + 0x1638u);
    if (extra_cnt > 0) {
        uint64_t last = (uint64_t)(uint32_t)extra_cnt - 1ull;
        uint64_t idx  = 0ull;
        uint64_t off  = 0ull;
        for (;;) {
            uint32_t cur_cnt = (idx == 0ull) ? (uint32_t)extra_cnt
                                             : m_ld32(m, (uint32_t)x19 + 0x1638u);
            uint64_t arr     = m_ld64(m, (uint32_t)x19 + 0x1640u);
            uint64_t elem    = (idx < (uint64_t)cur_cnt) ? (arr + off) : arr;
            if (m_ld8(m, (uint32_t)elem + 0x10u) != 0u) {
                c->x[0] = x20;
                c->x[1] = elem;
                t29_call(c, 0x02aa23d0ull, 0x02b2467cull);
            }
            if (idx == last) {
                break;
            }
            idx++;
            off += 0x14ull;
        }
    }

    c->x[0] = x20;
    t29_call(c, 0x02aa1310ull, 0x02b2468cull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// Table & Registration
// ============================================================================
const GameHotHleEntry g_game_hot_hle_t29_final_hot_table[] = {
    { 0x02af14d0u, hle_game_02af14d0, "game_02af14d0_gsys_ModelScene_drawView" },
    { 0x02affd70u, hle_game_02affd70, "game_02affd70_gsys_ModelScene_isShadowDepthReady" },
    { 0x02b193c0u, hle_game_02b193c0, "game_02b193c0_gsys_ModelScene_drawVfxOrPost" },
    { 0x02b1d9e0u, hle_game_02b1d9e0, "game_02b1d9e0_gsys_ModelScene_drawShadowDepth" },
    { 0x02b1ea30u, hle_game_02b1ea30, "game_02b1ea30_gsys_ModelScene_drawEnvPost" },
    { 0x02b1afb0u, hle_game_02b1afb0, "game_02b1afb0_gsys_ModelScene_drawBatch" },
    { 0x02b25fe0u, hle_game_02b25fe0, "game_02b25fe0_gsys_ModelScene_drawShadowCaster" },
#ifdef GAME_HOT_HLE_STANDALONE
    { 0x010d6e30u, hle_game_010d6e30, "game_010d6e30_Actor_syncParentVisFlag" },
    { 0x01045ad0u, hle_game_01045ad0, "game_01045ad0_ModelComp_setPartBit40All" },
#endif
    { 0x01da7ef0u, hle_game_01da7ef0, "game_01da7ef0_Player_updateAction" },
    { 0x01dabc30u, hle_game_01dabc30, "game_01dabc30_Player_tryStartInteraction" },
    { 0x01e13cc0u, hle_game_01e13cc0, "game_01e13cc0_Player_tryStartClimbOrJump" },
    { 0x017493b0u, hle_game_017493b0, "game_017493b0_WorldField_updateEnvUBO" },
    { 0x02b23f30u, hle_game_02b23f30, "game_02b23f30_gsys_ModelSceneShadow_calcView" },
};

const uint32_t g_game_hot_hle_t29_final_hot_count =
    (uint32_t)(sizeof(g_game_hot_hle_t29_final_hot_table) /
               sizeof(g_game_hot_hle_t29_final_hot_table[0]));

const GameHotHleEntry *game_hot_hle_t29_final_hot_entries(uint32_t *out_count) {
    if (out_count != NULL) {
        *out_count = g_game_hot_hle_t29_final_hot_count;
    }
    return g_game_hot_hle_t29_final_hot_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t29_final_hot_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t29_final_hot_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t29_final_hot_table[i].guest_pc,
                     g_game_hot_hle_t29_final_hot_table[i].fn,
                     g_game_hot_hle_t29_final_hot_table[i].name);
    }
}
#endif
