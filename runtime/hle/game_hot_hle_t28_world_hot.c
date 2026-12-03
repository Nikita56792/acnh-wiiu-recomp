// Native C HLE implementations of Tier-28 (W29) ACNH v1.0.0 World/Island
// Hotspot HLE Pack — 12 registered PCs:
//
//   1. 0x01fe5dc0: Scene::calc orchestrator (101i, 5.56% self / 7.34% incl)
//   2. 0x02ae7b00: gsys::Model::setFlag258 (2i pure leaf, 0.68% self)
//   3. 0x010317d0: ClothComponent::getParam10 (6i pure leaf, 0.89% self)
//   4. 0x01044c70: ModelComponent::vfn_1b8 (35i, 4.41% incl)
//   5. 0x01f41b80: LockGuard::unlockPair (16i, 0.65% PC)
//   6. 0x01047660: Frustum::isSphereInside (94i pure FP leaf, 0.35% PC)
//   7. 0x0149a930: FieldObj::updateTimerAndDrift (94i, 0.74% self)
//   8. 0x011889b0: FieldGrid::queryRegion (72i, 0.30% self)
//   9. 0x01175600: FieldCol::queryEdgeWall2 (184i, 0.57% self)
//  10. 0x01172c60: FieldCol::getGroundHeight (257i, 0.43% self)
//  11. 0x01760550: WorldField::bindAndDraw (200i, 0.40% self / 0.59% PC)
//  12. 0x01748120: WorldField::stageUniformBlocks (301i, 0.44% Island / 0.85% Title)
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
#include "game_hot_hle_t28_world_hot.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "rt.h"
__attribute__((weak)) extern void hle_game_02f06900(Cpu *c);
__attribute__((weak)) extern void hle_game_01794d70(Cpu *c);
__attribute__((weak)) extern void hle_game_0104a1d0(Cpu *c);
__attribute__((weak)) extern void hle_game_015652a0(Cpu *c);
__attribute__((weak)) extern void hle_game_01794dc0(Cpu *c);
__attribute__((weak)) extern void hle_game_0152fef0(Cpu *c);
__attribute__((weak)) extern void hle_game_02ab7f90(Cpu *c);
__attribute__((weak)) extern void hle_game_015685d0(Cpu *c);
__attribute__((weak)) extern void hle_game_01176b10(Cpu *c);
__attribute__((weak)) extern void hle_game_0152b280(Cpu *c);
__attribute__((weak)) extern void hle_game_01172b00(Cpu *c);
__attribute__((weak)) extern void hle_game_0101adc0(Cpu *c);
__attribute__((weak)) extern void hle_game_01661000(Cpu *c);
__attribute__((weak)) extern void hle_game_029dab90(Cpu *c);
__attribute__((weak)) extern void hle_game_029daa30(Cpu *c);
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

ACNH_ALWAYS_INLINE float t28_fneg_f32(float x) {
    return u32_to_f32(f32_to_u32(x) ^ 0x80000000u);
}

// Exact ARM64 `fcvtzs x, s` (64-bit signed, round toward zero, saturate, NaN -> 0).
ACNH_ALWAYS_INLINE int64_t t28_fcvtzs_i64(float x) {
    uint32_t u = f32_to_u32(x);
    if ((u & 0x7fffffffu) > 0x7f800000u) return 0ll;
    if (x >= 9223372036854775808.0f) return (int64_t)0x7fffffffffffffffll;
    if (x <= -9223372036854775808.0f) return (int64_t)0x8000000000000000ull;
    return (int64_t)x;
}

ACNH_ALWAYS_INLINE void t28_call(Cpu *c, uint64_t addr, uint64_t ret_lr) {
    c->x[30] = ret_lr;
    guest_call(c, addr);
}

ACNH_ALWAYS_INLINE void t28_tailcall(Cpu *c, uint64_t addr) {
    guest_call(c, addr);
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t28_call_hle(Cpu *c, void (*fn)(Cpu *), uint64_t addr, uint64_t ret_lr) {
    c->x[30] = ret_lr;
    if (fn != NULL) {
        fn(c);
    } else {
        guest_call(c, addr);
    }
}

ACNH_ALWAYS_INLINE void t28_tailcall_hle(Cpu *c, void (*fn)(Cpu *), uint64_t addr) {
    if (fn != NULL) {
        fn(c);
    } else {
        guest_call(c, addr);
    }
}
#else
#define t28_call_hle(c, fn, addr, ret_lr) t28_call((c), (addr), (ret_lr))
#define t28_tailcall_hle(c, fn, addr)     t28_tailcall((c), (addr))
#endif

// ============================================================================
// 1. 0x01fe5dc0: Scene::calc orchestrator (101 insns, 5.56% self / 7.34% incl)
//    Direct C calls to already-HLE'd callees with clean x[30] save/set/restore
//    and weak standalone fallbacks; 0x0109be90 stays via guest_call so
//    acnh_perf_gate_weather_bb continues to hook it.
// ============================================================================
ACNH_HOT void hle_game_01fe5dc0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];

    uint32_t act_slot = m_ldp32(m, 0x042d0de0u);
    uint64_t x20_act  = m_ld64(m, act_slot);
    uint32_t w22      = m_ld32(m, (uint32_t)x20_act + 0x5d0u) - 3u;

    // 1. 0x02f06900 (StateMachine::execute — direct HLE)
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042f5de8u));
    t28_call_hle(c, hle_game_02f06900, 0x02f06900ull, 0x01fe5df8ull);

    // 2. 0x01794d70 (SceneMgr::preTick32 — direct HLE)
    uint32_t x21_scene = m_ldp32(m, 0x042d0780u);
    c->x[0] = m_ld64(m, x21_scene);
    t28_call_hle(c, hle_game_01794d70, 0x01794d70ull, 0x01fe5e08ull);

    // 3..5. 0x02665d20, 0x0109be90 (perf-hooked!), 0x01ff1bf0
    t28_call(c, 0x02665d20ull, 0x01fe5e0cull);
    t28_call(c, 0x0109be90ull, 0x01fe5e10ull);
    t28_call(c, 0x01ff1bf0ull, 0x01fe5e14ull);

    // 6. 0x017f6710
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3df0u));
    t28_call(c, 0x017f6710ull, 0x01fe5e24ull);

    // 7. 0x01e8b500
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3e00u));
    t28_call(c, 0x01e8b500ull, 0x01fe5e34ull);

    // 8. 0x0104a1d0 (ActorMgr::calc — direct HLE)
    c->x[0] = x20_act;
    t28_call_hle(c, hle_game_0104a1d0, 0x0104a1d0ull, 0x01fe5e3cull);

    // 9. 0x015652a0 (FieldMgr::calcPhase1 — direct HLE)
    uint32_t x20_fld = m_ldp32(m, 0x042d1ba8u);
    c->x[0] = m_ld64(m, x20_fld);
    t28_call_hle(c, hle_game_015652a0, 0x015652a0ull, 0x01fe5e4cull);

    // 10. 0x016415f0
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d4c98u));
    t28_call(c, 0x016415f0ull, 0x01fe5e5cull);

    // 11. [[0x042d0de8]]->vtable[+0x40]()
    {
        uint64_t obj = m_ld64(m, m_ldp32(m, 0x042d0de8u));
        uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x40u);
        c->x[0] = obj;
        t28_call(c, fn, 0x01fe5e74ull);
    }

    // 12. 0x010b2540
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d1a40u));
    t28_call(c, 0x010b2540ull, 0x01fe5e84ull);

    // 13. 0x0148c520
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d6f98u));
    t28_call(c, 0x0148c520ull, 0x01fe5e94ull);

    // 14. x19->vtable[+0x98](x19)
    {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x98u);
        c->x[0] = x19;
        t28_call(c, fn, 0x01fe5ea4ull);
    }

    // 15. 0x0156feb0
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042e43f0u));
    t28_call(c, 0x0156feb0ull, 0x01fe5eb4ull);

    // 16. Conditional block when (uint32_t)([act+0x5d0] - 3) >= 2
    if (w22 >= 2u) {
        t28_call(c, 0x01f1dae0ull, 0x01fe5ec0ull);
        c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3d98u));
        t28_call(c, 0x014616d0ull, 0x01fe5ed0ull);
        t28_call(c, 0x01f1db10ull, 0x01fe5ed4ull);
        c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3e18u));
        t28_call(c, 0x01ca3460ull, 0x01fe5ee4ull);
        c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0f28u));
        t28_call(c, 0x01b12d30ull, 0x01fe5ef4ull);
    }

    // 17. 0x021014c0
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d5028u));
    t28_call(c, 0x021014c0ull, 0x01fe5f04ull);

    // 18. 0x010cf220
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d2a60u));
    t28_call(c, 0x010cf220ull, 0x01fe5f14ull);

    // 19. Optional 0x01851d00
    {
        uint64_t opt = m_ld64(m, m_ldp32(m, 0x042d71a0u));
        if (opt != 0ull) {
            c->x[0] = opt;
            t28_call(c, 0x01851d00ull, 0x01fe5f28ull);
        }
    }

    // 20. 0x01794dc0 (SceneMgr::postTick32 — direct HLE)
    c->x[0] = m_ld64(m, x21_scene);
    t28_call_hle(c, hle_game_01794dc0, 0x01794dc0ull, 0x01fe5f30ull);

    // 21. 0x015652f0
    c->x[0] = m_ld64(m, x20_fld);
    t28_call(c, 0x015652f0ull, 0x01fe5f38ull);

    // 22. Tail-call 0x0152fef0(fld + 0x3d18) — direct HLE
    c->x[0]  = m_ld64(m, x20_fld) + 0x3d18ull;
    c->x[30] = saved_lr;
    t28_tailcall_hle(c, hle_game_0152fef0, 0x0152fef0ull);
}

// ============================================================================
// 2. 0x02ae7b00: gsys::Model::setFlag258 (2 insns, pure leaf, 0.68% self)
// ============================================================================
ACNH_HOT void hle_game_02ae7b00(Cpu *c) {
    m_st8(c->mem, (uint32_t)c->x[0] + 0x258u, (uint8_t)c->x[1]);
}

// ============================================================================
// 3. 0x010317d0: ClothComponent::getParam10 (6 insns, pure leaf, 0.89% self)
// ============================================================================
ACNH_HOT void hle_game_010317d0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t p = m_ld64(m, (uint32_t)c->x[0] + 0x288u);
    c->x[0] = (p != 0ull) ? (uint64_t)m_ld32(m, (uint32_t)p + 0x10u) : 0ull;
}

// ============================================================================
// 4. 0x01044c70: ModelComponent::vfn_1b8 (35 insns, 4.41% incl)
//    vtable[+0x1c0] goes via guest_call so acnh_perf_hooks (0x01044d00)
//    continues to intercept ModelComponent::syncTransform; tail-calls
//    hle_game_02ab7f90 directly!
// ============================================================================
ACNH_HOT void hle_game_01044c70(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint32_t x19_32   = (uint32_t)x19;

    uint64_t owner = m_ld64(m, x19_32 + 0x48u);
    uint64_t x20   = m_ld64(m, (uint32_t)owner + 0x68u);
    if (x20 != 0ull && m_ld32(m, x19_32 + 0x170u) != 0xffffffffu) {
        uint64_t fn_e0 = m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0xe0u);
        c->x[0] = x20;
        t28_call(c, fn_e0, 0x01044ca8ull);
        if ((uint32_t)c->x[0] != 1u) {
            uint64_t fn_e8 = m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0xe8u);
            c->x[0] = x20;
            c->x[1] = (uint64_t)m_ld32(m, x19_32 + 0x170u);
            t28_call(c, fn_e8, 0x01044cc4ull);
            x20 = c->x[0];
        }
    }

    uint64_t fn_1c0 = m_ld64(m, m_ldp32(m, x19_32) + 0x1c0u);
    c->x[0] = x19;
    c->x[1] = x20;
    t28_call(c, fn_1c0, 0x01044cdcull);

    uint64_t mdl = m_ld64(m, x19_32 + 0x8a8u);
    c->x[0]  = mdl;
    c->x[30] = saved_lr;
    if (mdl != 0ull) {
        t28_tailcall_hle(c, hle_game_02ab7f90, 0x02ab7f90ull);
    }
}

// ============================================================================
// 5. 0x01f41b80: LockGuard::unlockPair (16 insns, 0.65% PC)
// ============================================================================
ACNH_HOT void hle_game_01f41b80(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint32_t x19_32   = (uint32_t)x19;

    if (m_ld64(m, x19_32) != 0ull) {
        uint64_t second = m_ld64(m, x19_32 + 8u);
        c->x[0] = second;
        if (second != 0ull) {
            t28_call(c, 0x02669bd0ull, 0x01f41ba4ull);
            c->x[0]  = m_ld64(m, x19_32);
            c->x[30] = saved_lr;
            t28_tailcall(c, 0x02669bd0ull);
            return;
        }
    }
    c->x[30] = saved_lr;
}

// ============================================================================
// 6. 0x01047660: Frustum::isSphereInside (94 insns, pure FP leaf, 0.35% PC)
//    Exact ARM64 FP evaluation order & NaN branch semantics.
// ============================================================================
ACNH_HOT void hle_game_01047660(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t fr  = (uint32_t)c->x[0];
    uint32_t pos = (uint32_t)c->x[1];
    float s0 = v_get_f32(c, 0);

    float s4 = m_ldf32(m, pos + 0u);
    float s5 = m_ldf32(m, pos + 4u);
    float s3 = m_ldf32(m, pos + 8u);

    // View-space Z
    float s1 = m_ldf32(m, fr + 0x20u) * s4;
    float s2 = m_ldf32(m, fr + 0x24u) * s5;
    s1 = s1 + s2;
    s2 = m_ldf32(m, fr + 0x28u) * s3;
    s1 = s1 + s2;
    s1 = m_ldf32(m, fr + 0x2cu) + s1;

    // Near plane: fcmp (near - r), -vz; b.le next -> returns 0 iff (near - r) > -vz
    float s6 = m_ldf32(m, fr + 0xe0u) - s0;
    s2 = t28_fneg_f32(s1);
    if (s6 > s2) {
        c->x[0] = 0ull;
        return;
    }

    // Far plane: fcmp far, (-vz - r); b.pl next -> returns 0 iff far < (-vz - r)
    s6 = m_ldf32(m, fr + 0xe4u);
    s2 = s2 - s0;
    if (s6 < s2) {
        c->x[0] = 0ull;
        return;
    }

    // View-space X
    float vx = m_ldf32(m, fr + 0x00u) * s4 + m_ldf32(m, fr + 0x04u) * s5;
    vx = vx + m_ldf32(m, fr + 0x08u) * s3;
    vx = m_ldf32(m, fr + 0x0cu) + vx;

    // View-space Y
    float vy = m_ldf32(m, fr + 0x10u) * s4 + m_ldf32(m, fr + 0x14u) * s5;
    vy = vy + m_ldf32(m, fr + 0x18u) * s3;
    vy = m_ldf32(m, fr + 0x1cu) + vy;

    // Plane 0: b.pl ret0 -> returns 0 iff !(d < s0)
    float d0 = ((vx * m_ldf32(m, fr + 0x104u)) + (vy * m_ldf32(m, fr + 0x108u)))
               + (s1 * m_ldf32(m, fr + 0x10cu));
    d0 = d0 - m_ldf32(m, fr + 0x134u);
    if (!(d0 < s0)) {
        c->x[0] = 0ull;
        return;
    }

    // Plane 1
    float d1 = ((vx * m_ldf32(m, fr + 0x110u)) + (vy * m_ldf32(m, fr + 0x114u)))
               + (s1 * m_ldf32(m, fr + 0x118u));
    d1 = d1 - m_ldf32(m, fr + 0x138u);
    if (!(d1 < s0)) {
        c->x[0] = 0ull;
        return;
    }

    // Plane 2
    float d2 = ((vx * m_ldf32(m, fr + 0x11cu)) + (vy * m_ldf32(m, fr + 0x120u)))
               + (s1 * m_ldf32(m, fr + 0x124u));
    d2 = d2 - m_ldf32(m, fr + 0x13cu);
    if (!(d2 < s0)) {
        c->x[0] = 0ull;
        return;
    }

    // Plane 3: cset w0, mi -> 1 iff d3 < s0
    float d3 = ((vx * m_ldf32(m, fr + 0x128u)) + (vy * m_ldf32(m, fr + 0x12cu)))
               + (s1 * m_ldf32(m, fr + 0x130u));
    d3 = d3 - m_ldf32(m, fr + 0x140u);
    c->x[0] = (d3 < s0) ? 1ull : 0ull;
}

// ============================================================================
// 7. 0x0149a930: FieldObj::updateTimerAndDrift (94 insns, 0.74% self)
// ============================================================================
ACNH_HOT void hle_game_0149a930(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint32_t x19_32   = (uint32_t)x19;

    int32_t cnt = (int32_t)(int8_t)m_ld8(m, x19_32 + 0xdau) - 1;
    if (cnt >= 0) {
        m_st8(m, x19_32 + 0xdau, (uint8_t)cnt);
        if (m_ld8(m, x19_32 + 0xdbu) != 0u) {
            uint32_t x20_slot = m_ldp32(m, 0x042d3e60u);
            uint32_t mgr      = m_ldp32(m, x20_slot);
            uint64_t fn0      = m_ld64(m, m_ldp32(m, mgr + 0x1b8u) + 0xf0u);
            c->x[0] = (uint64_t)(mgr + 0x1b8u);
            t28_call(c, fn0, 0x0149a978ull);

            float s8 = u32_to_f32(0x4b360b61u); // 11930465.0f (0x039d6388)
            float s0 = m_ldf32(m, (uint32_t)c->x[0]);
            uint32_t r98 = m_ld32(m, x19_32 + 0x98u);
            uint32_t d98 = (uint32_t)(uint64_t)t28_fcvtzs_i64(s0 * s8);
            m_st32(m, x19_32 + 0x98u, r98 + d98);

            mgr = m_ldp32(m, x20_slot);
            uint64_t fn1 = m_ld64(m, m_ldp32(m, mgr + 0x1e8u) + 0xf0u);
            c->x[0] = (uint64_t)(mgr + 0x1e8u);
            t28_call(c, fn1, 0x0149a9acull);

            s0 = m_ldf32(m, (uint32_t)c->x[0]);
            float s1 = m_ldf32(m, x19_32 + 0x88u);
            float s2 = m_ldf32(m, x19_32 + 0x8cu);
            float s3 = m_ldf32(m, x19_32 + 0x90u);
            float s4 = m_ldf32(m, x19_32 + 0x94u);
            float s7 = s0 * s8;
            s1 = s1 + s4;
            float bc  = m_ldf32(m, x19_32 + 0xbcu);
            float p80 = m_ldf32(m, x19_32 + 0x80u);
            float p84 = m_ldf32(m, x19_32 + 0x84u);
            uint32_t da0 = (uint32_t)(uint64_t)t28_fcvtzs_i64(s7);
            if (s2 > 0.0f) {
                da0 = 0u - da0;
            }
            m_stf32(m, x19_32 + 0x80u, s2 + p80);
            m_stf32(m, x19_32 + 0x90u, s3 - bc);
            m_stf32(m, x19_32 + 0x84u, p84 + s3);
            m_stf32(m, x19_32 + 0x88u, s1);
            m_st32(m, x19_32 + 0xa0u, m_ld32(m, x19_32 + 0xa0u) + da0);

            c->x[0]  = x19;
            c->x[30] = saved_lr;
            t28_tailcall(c, 0x01494960ull);
            return;
        }
        c->x[30] = saved_lr;
        return;
    }

    if (m_ld8(m, x19_32 + 0xdbu) != 0u) {
        uint64_t fl = m_ld64(m, x19_32 + 0xd0u);
        m_st64(m, x19_32 + 0xd0u, fl | 0x2028ull);
        if ((fl & 0x10ull) != 0ull) {
            c->x[0] = (uint64_t)m_ld32(m, x19_32 + 0xccu);
            c->x[1] = (uint64_t)m_ld8(m, x19_32 + 0xdeu);
            c->x[2] = 0xffffffffull;
            t28_call(c, 0x01d8ae30ull, 0x0149aa38ull);
            m_st64(m, x19_32 + 0xd0u, m_ld64(m, x19_32 + 0xd0u) & ~0x10ull);
        }
        uint32_t g = m_ld32(m, m_ldp32(m, 0x042d1430u));
        m_st32(m, x19_32 + 0x98u, g);
        m_st32(m, x19_32 + 0x9cu, g);
    } else {
        m_st8(m, x19_32 + 0xdbu, 1u);
        uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d3e60u));
        uint64_t fn  = m_ld64(m, m_ldp32(m, mgr + 0xf8u) + 0xf0u);
        c->x[0] = (uint64_t)(mgr + 0xf8u);
        t28_call(c, fn, 0x0149aa84ull);
        m_st8(m, x19_32 + 0xdau, (uint8_t)m_ld32(m, (uint32_t)c->x[0]));
        m_st64(m, x19_32 + 0xd0u, m_ld64(m, x19_32 + 0xd0u) | 0x4000ull);
    }
    c->x[30] = saved_lr;
}

// ============================================================================
// 8. 0x011889b0: FieldGrid::queryRegion (72 insns, 0.30% self)
//    Direct C call to hle_game_015685d0; inlines all 8 iterator/ctor/dtor
//    leaves (0x0152ba70, 0x0152b260, 0x0152c950, 0x0152b3a0, 0x0152c960,
//    0x0152c970, 0x0152c9b0, 0x0152c9e0, 0x0152c0e0)!
// ============================================================================
ACNH_HOT void hle_game_011889b0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t x20      = c->x[0];
    uint64_t x19      = c->x[1];

    uint32_t sp = (uint32_t)(saved_sp - 0xc0ull);
    c->sp = (uint64_t)sp;

    uint64_t vtbl_378 = m_ld64(m, 0x042e4378u) + 0x10ull;
    uint64_t vtbl_368 = m_ld64(m, 0x042e4368u) + 0x10ull;

    // Inlined 0x0152ba70(sp + 0x48) -> 2x 0x0152b260
    uint32_t range_va = sp + 0x48u;
    uint32_t min_va   = sp + 0x50u;
    uint32_t max_va   = sp + 0x60u;
    m_st64(m, range_va,     vtbl_378);
    m_st64(m, min_va,       vtbl_368);
    m_st64(m, min_va + 8u,  0ull);
    m_st64(m, max_va,       vtbl_368);
    m_st64(m, max_va + 8u,  0ull);

    // 0x015685d0(x20, sp + 0x48) — direct HLE
    c->x[0] = x20;
    c->x[1] = (uint64_t)range_va;
    t28_call_hle(c, hle_game_015685d0, 0x015685d0ull, 0x011889e4ull);

    int32_t min_x = (int32_t)m_ld32(m, min_va + 8u);
    int32_t min_z = (int32_t)m_ld32(m, min_va + 0xcu);
    int32_t max_x = (int32_t)m_ld32(m, max_va + 8u);
    int32_t max_z = (int32_t)m_ld32(m, max_va + 0xcu);

    // Inlined 0x0152c950(sp+0x28, min, max, min) & 0x0152c950(sp+0x70, min, max, max) + 0x0152c970
    uint32_t it_va = sp + 0x28u;
    m_st64(m, it_va + 0x00u, (uint64_t)min_va);
    m_st64(m, it_va + 0x08u, (uint64_t)max_va);
    m_st64(m, it_va + 0x10u, vtbl_368);

    int32_t cur_x = min_x;
    int32_t cur_z = min_z;
    // end = advance(max) -> since max_x >= max_x, end = (min_x, max_z + 1)
    int32_t end_x = min_x;
    int32_t end_z = (int32_t)((uint32_t)max_z + 1u);

    uint32_t acc = 0u;
    uint32_t mgr_slot = m_ldp32(m, 0x042d0de8u);
    while (cur_x != end_x || cur_z != end_z) {
        m_st32(m, it_va + 0x18u, (uint32_t)cur_x);
        m_st32(m, it_va + 0x1cu, (uint32_t)cur_z);
        uint64_t mgr = m_ld64(m, mgr_slot);
        if (mgr != 0ull && m_ld64(m, (uint32_t)mgr + 0xa0u) != 0ull) {
            c->x[0] = mgr + 0x28ull;
            c->x[1] = (uint64_t)(it_va + 0x10u);
            c->x[2] = x19;
            t28_call(c, 0x01163370ull, 0x01188a84ull);
            acc |= (uint32_t)c->x[0];
        }
        // Re-read in case 0x01163370 modified cur_x/cur_z (purely read-only in practice, safe either way)
        cur_x = (int32_t)m_ld32(m, it_va + 0x18u);
        cur_z = (int32_t)m_ld32(m, it_va + 0x1cu);
        if (cur_x < max_x) {
            cur_x = (int32_t)((uint32_t)cur_x + 1u);
        } else {
            cur_x = min_x;
            cur_z = (int32_t)((uint32_t)cur_z + 1u);
        }
    }

    c->x[0]  = (uint64_t)(acc & 1u);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 9. 0x01175600: FieldCol::queryEdgeWall2 (184 insns, 0.57% self)
//    Inlines 0x0152b4c0 (grid->world * 5.0f) & 0x01186c60 (==8 || ==0x1c);
//    direct C call to hle_game_01176b10.
// ============================================================================
ACNH_HOT void hle_game_01175600(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];

    uint32_t x21 = (uint32_t)c->x[0];
    uint64_t x19 = c->x[1];
    uint32_t x20 = (uint32_t)c->x[2];
    uint32_t x22 = (uint32_t)c->x[3];
    uint32_t x4  = (uint32_t)c->x[4];
    uint32_t w5  = (uint32_t)c->x[5];
    uint32_t w6  = (uint32_t)c->x[6];

    uint32_t sp = (uint32_t)(saved_sp - 0xa0ull);
    c->sp = (uint64_t)sp;

    // 0x01175618..0x01175658: switch on w5 (1..4 via jtbl @0x039ee428, default -> 0x01175754)
    uint32_t w23 = 3u;
    int do_branch_774 = 0;
    int do_branch_6b8 = 0;

    if (w5 == 1u) {
        w23 = 3u;
        do_branch_6b8 = 1;
    } else if (w5 == 2u) {
        w23 = 2u;
        do_branch_6b8 = 1;
    } else if (w5 == 3u) {
        w23 = 5u;
        do_branch_6b8 = 1;
    } else if (w5 == 4u) {
        // 0x0117565c..0x011756b4
        float s2 = m_ldf32(m, x20 + 4u);
        float s3 = m_ldf32(m, x20 + 8u);
        float s1 = m_ldf32(m, x22 + 4u);
        float s0 = m_ldf32(m, x22 + 8u);
        s0 = s0 - s2;
        s1 = s1 - s3;
        // fcmp s0, 1.25; fccmp s1, 1.25, #0, le; b.gt 0x1175774
        // Taken iff (s0 > 1.25f) || (!(s0 > 1.25f) && (s1 > 1.25f))
        // Note: on NaN for s0: fcmp sets Z=0,N=0,C=1,V=1 -> le (Z==1||N!=V) is TRUE -> checks s1 > 1.25f!
        if ((s0 > 1.25f) || (s1 > 1.25f)) {
            do_branch_774 = 1;
        } else {
            float s4 = m_ldf32(m, x20 + 0u);
            float mn1 = (s4 < s3) ? s4 : s3;
            float mx1 = (s4 > s3) ? s4 : s3;
            float mn2 = (s2 < s3) ? s2 : s3;
            float mx2 = (s2 > s3) ? s2 : s3;
            float mn  = (s4 < s2) ? mn1 : mn2;
            float mx  = (s4 > s2) ? mx1 : mx2;
            float diff = mx - mn;
            float lim  = m_ldf32(m, x21 + 0x28u);
            // fcmp diff, lim; b.mi 0x1175890
            if (diff < lim) {
                // 0x01175890: fcmp s1, -1.25; fccmp s0, -1.25, #8(N=1), pl; cinc w23, #1, pl
                // If s1 < -1.25 -> N=1 -> pl FALSE -> w23 = 1
                // Else (s1 >= -1.25 or NaN) -> compares s0 with -1.25 -> if s0 < -1.25 -> pl FALSE -> w23 = 1, else w23 = 2
                if ((s1 < -1.25f) || (s0 < -1.25f)) {
                    w23 = 1u;
                } else {
                    w23 = 2u;
                }
            } else {
                w23 = 2u;
            }
            do_branch_6b8 = 1;
        }
    } else {
        // 0x01175754..0x011758dc
        float s4 = m_ldf32(m, x20 + 4u);
        float s5 = m_ldf32(m, x20 + 8u);
        float s0 = m_ldf32(m, x22 + 4u);
        float s1 = m_ldf32(m, x22 + 8u);
        float s3 = s1 - s4;
        float s2 = s0 - s5;
        // fcmp s3, 1.25; fccmp s2, 1.25, #0, le; b.le 0x11757ec
        // Fall through to 0x1175774 iff (s3 > 1.25f) || (s2 > 1.25f)
        if ((s3 > 1.25f) || (s2 > 1.25f)) {
            do_branch_774 = 1;
        } else {
            float s6  = m_ldf32(m, x20 + 0u);
            float mn1 = (s6 < s5) ? s6 : s5;
            float mx1 = (s6 > s5) ? s6 : s5;
            float mn2 = (s4 < s5) ? s4 : s5;
            float mx2 = (s4 > s5) ? s4 : s5;
            float mn  = (s6 < s4) ? mn1 : mn2;
            float mx  = (s6 > s4) ? mx1 : mx2;
            float d0  = mx - mn;
            float lim = m_ldf32(m, x21 + 0x28u);
            // fcmp d0, lim; b.pl ret -> returns iff !(d0 < lim)
            if (!(d0 < lim)) {
                c->sp    = saved_sp;
                c->x[30] = saved_lr;
                return;
            }
            // fcmp s3, -1.25; fccmp s2, -1.25, #8, pl; b.pl 0x11758a8
            if ((s3 < -1.25f) || (s2 < -1.25f)) {
                w23 = 1u;
                do_branch_6b8 = 1;
            } else {
                // 0x011758a8
                float c2   = m_ldf32(m, x22 + 0u);
                float cmn1 = (c2 < s1) ? c2 : s1;
                float cmx1 = (c2 > s1) ? c2 : s1;
                float cmn2 = (s0 < s1) ? s0 : s1;
                float cmx2 = (s0 > s1) ? s0 : s1;
                float cmn  = (c2 < s0) ? cmn1 : cmn2;
                float cmx  = (c2 > s0) ? cmx1 : cmx2;
                float d1   = cmx - cmn;
                if (d1 < lim) {
                    c->sp    = saved_sp;
                    c->x[30] = saved_lr;
                    return;
                }
                w23 = 2u;
                do_branch_6b8 = 1;
            }
        }
    }

    // Inlined 0x0152b4c0(x4, out): world_x = (float)(int32_t)[x4+8] * 5.0f, world_z = (float)(int32_t)[x4+0xc] * 5.0f
    float wx = (float)(int32_t)m_ld32(m, x4 + 8u) * 5.0f;
    float wz = (float)(int32_t)m_ld32(m, x4 + 0xcu) * 5.0f;
    float cell = m_ldf32(m, x21 + 0x20u);

    if (do_branch_6b8) {
        // 0x011756b8..0x01175750 -> 0x01175870
        uint64_t flag5 = (w23 == 3u) ? 0x10ull : ((w23 == 5u) ? 0x400ull : 0x8ull);
        float px = wx + cell;
        float pz = cell + wz;
        uint32_t pz_raw = f32_to_u32(wz);
        uint32_t y4 = m_ld32(m, x20 + 4u);
        uint32_t y8 = m_ld32(m, x20 + 8u);

        m_stf32(m, sp + 0x40u, px);
        m_st32(m,  sp + 0x44u, y8);
        m_st32(m,  sp + 0x48u, pz_raw);

        m_stf32(m, sp + 0x30u, px);
        m_st32(m,  sp + 0x34u, y4);
        m_stf32(m, sp + 0x38u, pz);

        m_stf32(m, sp + 0x20u, px);
        m_st32(m,  sp + 0x24u, y4);
        m_stf32(m, sp + 0x28u, pz);

        m_stf32(m, sp + 0x10u, px);
        m_st32(m,  sp + 0x14u, y8);
        m_st32(m,  sp + 0x18u, pz_raw);

        m_st8(m, sp + 0x00u, 0u);
        m_st8(m, sp + 0x08u, 0u);

        c->x[0] = x19;
        c->x[1] = (uint64_t)(sp + 0x40u);
        c->x[2] = (uint64_t)(sp + 0x30u);
        c->x[3] = (uint64_t)(sp + 0x20u);
        c->x[4] = (uint64_t)(sp + 0x10u);
        c->x[5] = flag5;
        c->x[6] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d1c88u));
        c->x[7] = 0ull;
        t28_call_hle(c, hle_game_01176b10, 0x01176b10ull, 0x01175878ull);
    } else if (do_branch_774) {
        // 0x01175774..0x01175874
        float px = wx + cell;
        float pz = cell + wz;
        uint32_t pz_raw = f32_to_u32(wz);

        m_stf32(m, sp + 0x40u, px);
        m_st32(m,  sp + 0x44u, m_ld32(m, x20 + 8u));
        m_st32(m,  sp + 0x48u, pz_raw);

        m_stf32(m, sp + 0x30u, px);
        m_st32(m,  sp + 0x34u, m_ld32(m, x20 + 4u));
        m_stf32(m, sp + 0x38u, pz);

        m_stf32(m, sp + 0x20u, px);
        m_st32(m,  sp + 0x24u, m_ld32(m, x22 + 8u));
        m_stf32(m, sp + 0x28u, pz);

        m_stf32(m, sp + 0x10u, px);
        m_st32(m,  sp + 0x14u, m_ld32(m, x22 + 4u));
        m_st32(m,  sp + 0x18u, pz_raw);

        uint8_t sp8_flag = 0u;
        if (m_ld8(m, (uint32_t)x19 + 0x4c99u) != 0u) {
            // Inlined 0x01186c60(&w6): w6 == 8 || w6 == 0x1c
            sp8_flag = (w6 == 8u || w6 == 0x1cu) ? 1u : 0u;
        }
        m_st8(m, sp + 0x00u, 0u);
        m_st8(m, sp + 0x08u, sp8_flag);

        c->x[0] = x19;
        c->x[1] = (uint64_t)(sp + 0x40u);
        c->x[2] = (uint64_t)(sp + 0x30u);
        c->x[3] = (uint64_t)(sp + 0x20u);
        c->x[4] = (uint64_t)(sp + 0x10u);
        c->x[5] = 4ull;
        c->x[6] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d1c88u));
        c->x[7] = 0ull;
        t28_call_hle(c, hle_game_01176b10, 0x01176b10ull, 0x01175878ull);
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 10. 0x01172c60: FieldCol::getGroundHeight (257 insns, 0.43% self)
//     Direct C calls to hle_game_0152b280 / hle_game_01172b00 / hle_game_0101adc0;
//     inlines 0x0152b4c0, 0x0118ba40, 0x0101a480, 0x0101aee0, 0x0152b400;
//     skips 1-insn no-op 0x0152b3e0!
// ============================================================================
static float t28_inline_0101a480(const uint8_t *m, uint32_t plane_va, float px, float pz) {
    // Exact 0x0101a480..0x0101a50c
    float eps_p = u32_to_f32(0x34000000u); //  1.1920929e-7f
    float eps_n = u32_to_f32(0xb4000000u); // -1.1920929e-7f
    float nx = m_ldf32(m, plane_va + 0x08u);
    float nz = m_ldf32(m, plane_va + 0x10u);
    // fcmp nx, eps_p; b.hi 0x101a4c4 (hi = C==1 && Z==0 -> nx > eps_p || NaN)
    // fcmp nx, eps_n; b.lt 0x101a4c4 (lt = N!=V -> nx < eps_n || NaN)
    if (nx <= eps_p && nx >= eps_n && nz <= eps_p && nz >= eps_n) {
        return t28_fneg_f32(m_ldf32(m, plane_va + 0x14u));
    }
    float ny = m_ldf32(m, plane_va + 0x0cu);
    if (ny <= eps_p && ny >= eps_n) {
        return 0.0f;
    }
    float d = m_ldf32(m, plane_va + 0x14u);
    float num = d + (nx * px + nz * pz);
    return t28_fneg_f32(num / ny);
}

static void t28_inline_0101aee0(Cpu *c, uint32_t dst_va,
                                uint32_t p0_va, uint32_t p1_va, uint32_t p2_va) {
    // Exact 0x0101aee0..0x0101b000
    uint8_t *m = c->mem;
    uint64_t a0 = m_ld64(m, p0_va);
    uint32_t b0 = m_ld32(m, p0_va + 8u);
    m_st64(m, dst_va + 0x08u, a0);
    m_st32(m, dst_va + 0x10u, b0);

    uint64_t a1 = m_ld64(m, p1_va);
    uint32_t b1 = m_ld32(m, p1_va + 8u);
    m_st64(m, dst_va + 0x14u, a1);
    m_st32(m, dst_va + 0x1cu, b1);

    uint64_t a2 = m_ld64(m, p2_va);
    uint32_t b2 = m_ld32(m, p2_va + 8u);
    m_st64(m, dst_va + 0x20u, a2);
    m_st32(m, dst_va + 0x28u, b2);

    float s2 = m_ldf32(m, dst_va + 0x08u);
    float s3 = m_ldf32(m, dst_va + 0x0cu);
    float s5_0 = m_ldf32(m, dst_va + 0x10u);

    float s0 = m_ldf32(m, dst_va + 0x14u);
    float s1 = m_ldf32(m, dst_va + 0x18u);
    float s4 = m_ldf32(m, dst_va + 0x1cu);

    float s6_a = m_ldf32(m, dst_va + 0x20u);
    float s7   = m_ldf32(m, dst_va + 0x24u);
    float s6_b = m_ldf32(m, dst_va + 0x28u);

    s0 = s0 - s2;
    s1 = s1 - s3;
    s2 = s6_a - s2;
    s4 = s4 - s5_0;
    s3 = s7 - s3;
    float s5 = s6_b - s5_0;

    float t7 = s4 * s3;
    float t4 = s4 * s2;
    float t6 = s1 * s5;
    float t5 = s0 * s5;
    float t0 = s0 * s3;
    float s9 = t4 - t5;
    float s8 = t6 - t7;
    float t1 = s1 * s2;
    float s10 = t0 - t1;

    float len_sq = (s10 * s10) + ((s8 * s8) + (s9 * s9));
    float len = sqrtf(len_sq);
    if (!(len == len)) {
        // b.vs 0x101aff0: calls sqrtf(len_sq) — already NaN, fcmp > 0 false
        len = sqrtf(len_sq);
    }
    if (len > 0.0f) {
        float inv = 1.0f / len;
        s8  = inv * s8;
        s9  = inv * s9;
        s10 = inv * s10;
    }
    float d = ((s8 * m_ldf32(m, dst_va + 0x08u)) + (s9 * m_ldf32(m, dst_va + 0x0cu)))
              + (s10 * m_ldf32(m, dst_va + 0x10u));
    d = t28_fneg_f32(d);
    m_stf32(m, dst_va + 0x38u, s8);
    m_stf32(m, dst_va + 0x3cu, s9);
    m_stf32(m, dst_va + 0x40u, s10);
    m_stf32(m, dst_va + 0x44u, d);
}

ACNH_HOT void hle_game_01172c60(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];

    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];
    uint32_t w22 = (uint32_t)c->x[3];

    uint32_t sp = (uint32_t)(saved_sp - 0x100ull);
    c->sp = (uint64_t)sp;
    // x29 = sp + 0xf0 -> [x29 - 0x50] = sp + 0xa0
    uint32_t upos_va = sp + 0xa0u;

    // 0x0152b280(upos_va, x20) — direct HLE
    c->x[0] = (uint64_t)upos_va;
    c->x[1] = (uint64_t)x20;
    t28_call_hle(c, hle_game_0152b280, 0x0152b280ull, 0x01172c94ull);

    int32_t gx = (int32_t)m_ld32(m, upos_va + 8u);
    int32_t gz = (int32_t)m_ld32(m, upos_va + 0xcu);
    uint32_t gw = m_ld32(m, x21 + 0x30u);
    uint32_t gh = m_ld32(m, x21 + 0x34u);

    if (gx < 0 || gz < 0 || (uint32_t)gx >= gw || (uint32_t)gz >= gh) {
        // Out of bounds: inlined 0x0118ba40()
        uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d0de8u));
        uint32_t flag = 0u;
        if (mgr != 0u && m_ld64(m, mgr + 0xa0u) != 0ull) {
            flag = (m_ld8(m, mgr + 0xf10u) != 0u) ? 1u : 0u;
        }
        float fallback = (flag != 0u) ? 0.0f : m_ldf32(m, m_ldp32(m, 0x042d7198u));
        // 0x0152b3e0 is 1-insn `ret` no-op -> skipped!
        v_set_f32_zero_hi(c, 0, fallback);
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    // Inlined 0x0152b4c0(upos_va, sp+0x90)
    float tx = (float)gx * 5.0f;
    float tz = (float)gz * 5.0f;
    float px = m_ldf32(m, x20 + 0u);
    float pz = m_ldf32(m, x20 + 8u);
    float s9 = px - tx;
    float s8 = pz - tz;
    float cell = m_ldf32(m, x21 + 0x20u);
    float s1 = (s9 + s8) - cell;
    float s2 = s8 - s9;

    // Determine quadrant:
    //   q = 0: s2 < 0 && s1 < 0  (attr +0x30, tri +0x00)
    //   q = 1: s2 >= 0 && s1 < 0 (attr +0x31, tri +0x0c)
    //   q = 2: s2 < 0 && s1 >= 0 (attr +0x33, tri +0x24)
    //   q = 3: s2 >= 0 && s1 >= 0(attr +0x32, tri +0x18)
    uint32_t q;
    if (s2 < 0.0f) {
        q = (s1 < 0.0f) ? 0u : 2u;
    } else {
        q = (s1 < 0.0f) ? 1u : 3u;
    }

    static const uint32_t k_attr_off[4] = { 0x30u, 0x31u, 0x33u, 0x32u };
    static const uint32_t k_tri_off[4]  = { 0x00u, 0x0cu, 0x24u, 0x18u };

    uint32_t idx = gw * (uint32_t)gz + (uint32_t)gx;
    uint32_t attr_off = k_attr_off[q];
    uint32_t tri_off  = k_tri_off[q];

    uint32_t w23;
    uint32_t h_ptr;
    uint64_t ovr = m_ld64(m, x21 + 0x58u);
    int use_ovr = 0;
    if (ovr != 0ull && idx < m_ld32(m, x21 + 0x50u)) {
        uint32_t ovr_elem = (uint32_t)ovr + idx * 0x34u;
        w23 = (uint32_t)m_ld8(m, ovr_elem + attr_off);
        if (w23 != 7u && (w22 & 1u) == 0u) {
            h_ptr = ovr_elem + tri_off;
            use_ovr = 1;
        }
    }
    if (!use_ovr) {
        uint32_t base_elem = m_ldp32(m, x21 + 0x48u) + idx * 0x34u;
        w23   = (uint32_t)m_ld8(m, base_elem + attr_off);
        h_ptr = base_elem + tri_off;
    }

    uint32_t half_bits = m_ld32(m, x21 + 0x24u);
    uint32_t cell_bits = f32_to_u32(cell);
    uint32_t h0 = m_ld32(m, h_ptr + 0u);
    uint32_t h1 = m_ld32(m, h_ptr + 4u);
    uint32_t h2 = m_ld32(m, h_ptr + 8u);

    // v0 at [x29 - 0x70] = sp + 0x80
    uint32_t v0_va = sp + 0x80u;
    uint32_t v1_va = sp + 0x70u;
    uint32_t v2_va = sp + 0x60u;

    m_st32(m, v0_va + 0u, half_bits);
    m_st32(m, v0_va + 4u, h0);
    m_st32(m, v0_va + 8u, half_bits);

    if (q == 0u) {
        m_st32(m, v1_va + 0u, cell_bits); m_st32(m, v1_va + 4u, h1); m_st32(m, v1_va + 8u, 0u);
        m_st32(m, v2_va + 0u, 0u);        m_st32(m, v2_va + 4u, h2); m_st32(m, v2_va + 8u, 0u);
    } else if (q == 1u) {
        m_st32(m, v1_va + 0u, 0u);        m_st32(m, v1_va + 4u, h1); m_st32(m, v1_va + 8u, 0u);
        m_st32(m, v2_va + 0u, 0u);        m_st32(m, v2_va + 4u, h2); m_st32(m, v2_va + 8u, cell_bits);
    } else if (q == 2u) {
        m_st32(m, v1_va + 0u, cell_bits); m_st32(m, v1_va + 4u, h1); m_st32(m, v1_va + 8u, cell_bits);
        m_st32(m, v2_va + 0u, cell_bits); m_st32(m, v2_va + 4u, h2); m_st32(m, v2_va + 8u, 0u);
    } else {
        m_st32(m, v1_va + 0u, 0u);        m_st32(m, v1_va + 4u, h1); m_st32(m, v1_va + 8u, cell_bits);
        m_st32(m, v2_va + 0u, cell_bits); m_st32(m, v2_va + 4u, h2); m_st32(m, v2_va + 8u, cell_bits);
    }

    // 0x01172b00(sp + 0x18, v0, v1, v2) — direct HLE
    uint32_t tri_va = sp + 0x18u;
    c->x[0] = (uint64_t)tri_va;
    c->x[1] = (uint64_t)v0_va;
    c->x[2] = (uint64_t)v1_va;
    c->x[3] = (uint64_t)v2_va;
    t28_call_hle(c, hle_game_01172b00, 0x01172b00ull, 0x01172ff0ull);

    // Inlined 0x0101a480(tri_va + 0x30, (s9, 0, s8))
    float out_h = t28_inline_0101a480(m, tri_va + 0x30u, s9, s8);

    uint32_t pos_x_bits = m_ld32(m, x20 + 0u);
    uint32_t pos_z_bits = m_ld32(m, x20 + 8u);

    // Inlined 0x0101aee0(x19, v0, v1, v2)
    t28_inline_0101aee0(c, x19, v0_va, v1_va, v2_va);

    // Populate output struct [x19 + 0x48..0x73]
    uint32_t fl4c = m_ld32(m, x19 + 0x4cu) | 0x20u;
    m_st32(m, x19 + 0x48u, w23);
    m_st32(m, x19 + 0x4cu, fl4c);
    uint32_t g_c88 = m_ld32(m, m_ldp32(m, 0x042d1c88u));
    m_st32(m, x19 + 0x50u, g_c88);
    m_st32(m, x19 + 0x54u, pos_x_bits);
    m_stf32(m, x19 + 0x58u, out_h);
    m_st32(m, x19 + 0x5cu, pos_z_bits);

    // Inlined 0x0152b400(x19 + 0x68, upos_va)
    m_st32(m, x19 + 0x70u, m_ld32(m, upos_va + 8u));
    m_st32(m, x19 + 0x74u, m_ld32(m, upos_va + 0xcu));

    // 0x0101adc0(tri_va) — direct HLE
    c->x[0] = (uint64_t)tri_va;
    t28_call_hle(c, hle_game_0101adc0, 0x0101adc0ull, 0x01173060ull);

    // 0x0152b3e0 is 1-insn `ret` no-op -> skipped!
    v_set_f32_zero_hi(c, 0, out_h);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 11. 0x01760550: WorldField::bindAndDraw (200 insns, 0.40% self / 0.59% PC)
//     Inlines 0x0175e250; direct C call to hle_game_01661000.
// ============================================================================
ACNH_HOT void hle_game_01760550(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];

    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];

    uint32_t sp = (uint32_t)(saved_sp - 0x90ull);
    c->sp = (uint64_t)sp;

    // Inlined 0x0175e250([[x19+8]+8])
    uint32_t sub = m_ldp32(m, x19 + 8u);
    uint32_t obj = m_ldp32(m, sub + 8u);
    uint32_t info = (obj != 0u) ? m_ldp32(m, obj + 0x70u) : 0u;

    int32_t idx  = (int32_t)m_ld32(m, info + 4u);
    uint32_t cnt = m_ld32(m, x20 + 0x10u);
    uint32_t arr = m_ldp32(m, x20 + 0x18u);
    uint32_t slot = ((uint32_t)idx < cnt) ? (arr + (uint32_t)idx * 0x78u) : arr;

    uint32_t head = slot + 0x20u;
    uint32_t node = m_ldp32(m, slot + 0x28u);
    if (node == head) {
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    int32_t link_off = (int32_t)m_ld32(m, slot + 0x34u);
    uint32_t end_elem = head - (uint32_t)link_off;
    uint32_t cur_elem = node - (uint32_t)link_off;
    uint32_t ubo_va   = x20 + 0xa8u;
    uint32_t w21      = (uint32_t)m_ld8(m, m_ldp32(m, x19) + 0x21u);

    // Exact ret_lr values per half (w21 != 0 vs w21 == 0)
    const uint64_t lr_align0 = (w21 != 0u) ? 0x01760644ull : 0x01760774ull;
    const uint64_t lr_align1 = (w21 != 0u) ? 0x0176065cull : 0x0176078cull;
    const uint64_t lr_bind   = (w21 != 0u) ? 0x01760688ull : 0x017607b8ull;
    const uint64_t lr_draw   = (w21 != 0u) ? 0x017606d8ull : 0x01760808ull;
    const uint64_t lr_nvn    = (w21 != 0u) ? 0x01760704ull : 0x01760834ull;

    do {
        uint8_t flags = m_ld8(m, cur_elem + 0x28u);
        int do_draw;
        if (w21 == 0u) {
            do_draw = ((flags & 0x40u) != 0u);
        } else if (w21 < 3u) {
            do_draw = ((flags & 0x40u) != 0u);
        } else if (w21 == 9u) {
            do_draw = ((flags & 0x80u) != 0u);
        } else {
            do_draw = 1;
        }

        if (do_draw) {
            uint32_t x23 = m_ldp32(m, m_ldp32(m, x19 + 0x10u) + 8u) + 0xa0u;
            uint32_t x22 = m_ldp32(m, m_ldp32(m, x19) + 0x18u);
            int64_t  e0  = (int64_t)(int32_t)m_ld32(m, cur_elem);
            uint64_t e1  = (uint64_t)m_ld8(m, x20 + 0xe1u);
            uint64_t e2  = (uint64_t)m_ld16(m, x20 + 0xe2u);
            uint64_t x26 = e2 * e1 + (uint64_t)e0;
            uint64_t x25 = m_ld64(m, x20 + 0x118u);
            uint32_t d8  = m_ld32(m, x20 + 0xd8u);

            uint64_t fn0 = m_ld64(m, m_ldp32(m, ubo_va) + 0x20u);
            c->x[0] = (uint64_t)ubo_va;
            t28_call(c, fn0, lr_align0);
            uint32_t tmp = d8 + (uint32_t)c->x[0] - 1u;

            uint64_t fn1 = m_ld64(m, m_ldp32(m, ubo_va) + 0x20u);
            c->x[0] = (uint64_t)ubo_va;
            t28_call(c, fn1, lr_align1);
            uint32_t aligned = tmp & (0u - (uint32_t)c->x[0]);

            uint64_t gpu_addr = x25 + (uint64_t)aligned * x26;
            m_st64(m, sp + 0x28u, gpu_addr);

            // 0x01661000(ubo_va, x22, sp+0x28, x23, 0, [x20+0xd8]) — direct HLE
            c->x[0] = (uint64_t)ubo_va;
            c->x[1] = (uint64_t)x22;
            c->x[2] = (uint64_t)(sp + 0x28u);
            c->x[3] = (uint64_t)x23;
            c->x[4] = 0ull;
            c->x[5] = (uint64_t)m_ld32(m, x20 + 0xd8u);
            t28_call_hle(c, hle_game_01661000, 0x01661000ull, lr_bind);

            uint32_t p9  = m_ldp32(m, x19 + 0u);
            uint32_t p8  = m_ldp32(m, x19 + 8u);
            uint32_t p10 = m_ldp32(m, p8 + 0x20u);
            int32_t  s8  = (int32_t)m_ld32(m, x19 + 0x18u);
            uint8_t  b36 = m_ld8(m, p9 + 0x36u);

            int use_nvn = 0;
            uint32_t e10 = 0u;
            if ((b36 & 0x20u) != 0u) {
                e10 = m_ldp32(m, p10 + 0xe10u);
                if (m_ld8(m, e10 + (uint32_t)s8 * 0x260u + 0x258u) != 0u) {
                    use_nvn = 1;
                }
            }

            if (use_nvn) {
                uint32_t cmd = m_ldp32(m, p9 + 0x18u);
                c->x[0] = m_ld64(m, cmd + 0xc0u);
                c->x[1] = 1ull;
                c->x[2] = (uint64_t)(e10 + (uint32_t)s8 * 0x260u + 0x250u);
                uint64_t nvn_fn = m_ld64(m, m_ldp32(m, 0x042e71c8u));
                t28_call(c, nvn_fn, lr_nvn);
            } else {
                uint32_t shape_arr = m_ldp32(m, m_ldp32(m, p10 + 8u) + 0x18u);
                uint32_t shape     = shape_arr + (uint32_t)s8 * 0x38u;
                uint32_t cmd       = m_ldp32(m, p9 + 0x18u);
                c->x[0] = (uint64_t)shape;
                c->x[1] = (uint64_t)(cmd + 8u);
                c->x[2] = 0ull;
                c->x[3] = (uint64_t)m_ld16(m, shape + 0x34u);
                c->x[4] = 1ull;
                t28_call(c, 0x02953320ull, lr_draw);
            }
        }

        uint32_t next_node = m_ldp32(m, cur_elem + (uint32_t)link_off + 8u);
        cur_elem = next_node - (uint32_t)link_off;
    } while (cur_elem != end_elem);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 12. 0x01748120: WorldField::stageUniformBlocks (301 insns, 0.44% Isl / 0.85% Tit)
//     Two identical staging blocks (+0x2b8 and +0x330); direct C calls to
//     hle_game_029dab90 (2x) and hle_game_029daa30 (8x)!
// ============================================================================
static void t28_stage_ubo_half(Cpu *c, uint32_t x19, uint32_t base_off,
                               uint32_t sp, const uint64_t lr[16]) {
    uint8_t *m      = c->mem;
    uint32_t ubo_va = x19 + base_off;
    uint32_t w24    = (uint32_t)m_ld8(m, ubo_va + 0x39u);

    // Block 0: 0x029dab90 (direct HLE)
    {
        uint64_t x21 = m_ld64(m, x19 + 0x290u);
        uint32_t w22 = m_ld32(m, x19 + 0x3b0u);
        uint64_t x23 = m_ld64(m, ubo_va + 0x10u);

        uint64_t fn = m_ld64(m, m_ldp32(m, ubo_va) + 0x20u);
        c->x[0] = (uint64_t)ubo_va;
        t28_call(c, fn, lr[0]);

        fn = m_ld64(m, m_ldp32(m, ubo_va) + 0x20u);
        c->x[0] = (uint64_t)ubo_va;
        t28_call(c, fn, lr[1]);

        c->x[0] = (uint64_t)ubo_va;
        c->x[1] = x23;
        c->x[2] = 0ull;
        c->x[3] = x21;
        c->x[4] = 0ull;
        c->x[5] = (uint64_t)w22;
        c->x[6] = 0x20ull;
        t28_call_hle(c, hle_game_029dab90, 0x029dab90ull, lr[2]);
    }

    // Blocks 1..4: 4x 0x029daa30 (direct HLE)
    for (uint32_t k = 1u; k <= 4u; k++) {
        uint64_t x21 = m_ld64(m, x19 + 0x290u + (k << 3));
        uint64_t x22 = m_ld64(m, ubo_va + 0x10u);
        uint32_t li  = 3u + (k - 1u) * 3u;

        uint64_t fn = m_ld64(m, m_ldp32(m, ubo_va) + 0x20u);
        c->x[0] = (uint64_t)ubo_va;
        t28_call(c, fn, lr[li + 0u]);

        fn = m_ld64(m, m_ldp32(m, ubo_va) + 0x20u);
        c->x[0] = (uint64_t)ubo_va;
        t28_call(c, fn, lr[li + 1u]);

        c->x[0] = (uint64_t)ubo_va;
        c->x[1] = x22;
        c->x[2] = (uint64_t)k;
        c->x[3] = x21;
        c->x[4] = 0ull;
        c->x[5] = 0x200ull;
        t28_call_hle(c, hle_game_029daa30, 0x029daa30ull, lr[li + 2u]);
    }

    // Flush range via 0x029c3a70
    {
        uint32_t w21 = (uint32_t)m_ld16(m, ubo_va + 0x3au) * (uint32_t)m_ld8(m, ubo_va + 0x39u);
        uint32_t w22 = m_ld32(m, ubo_va + 0x30u);

        uint64_t fn = m_ld64(m, m_ldp32(m, ubo_va) + 0x20u);
        c->x[0] = (uint64_t)ubo_va;
        t28_call(c, fn, lr[15]);
        w22 = w22 + (uint32_t)c->x[0] - 1u;

        fn = m_ld64(m, m_ldp32(m, ubo_va) + 0x20u);
        c->x[0] = (uint64_t)ubo_va;
        t28_call(c, fn, lr[15] + 0x18ull);

        uint32_t aligned = w22 & (0u - (uint32_t)c->x[0]);
        uint32_t off0    = m_ld32(m, ubo_va + 0x18u) + w21 * aligned;
        uint32_t w9      = m_ld32(m, ubo_va + 0x1cu);
        uint64_t q10     = m_ld64(m, ubo_va + 0x20u);
        uint64_t q11     = m_ld64(m, ubo_va + 0x28u);

        m_st32(m, sp + 0x08u, off0);
        m_st32(m, sp + 0x0cu, w9);
        m_st64(m, sp + 0x10u, q10);
        m_st64(m, sp + 0x18u, q11);

        c->x[0] = (uint64_t)(sp + 0x08u);
        c->x[1] = (uint64_t)m_ld32(m, ubo_va + 0x30u);
        t28_call(c, 0x029c3a70ull, lr[15] + 0x48ull);
    }

    // Flip ping-pong byte & compute next mapped address
    {
        uint32_t flipped = (w24 == 0u) ? 1u : 0u;
        m_st8(m, ubo_va + 0x39u, (uint8_t)flipped);
        uint32_t w21 = (w24 == 0u) ? (uint32_t)m_ld16(m, ubo_va + 0x3au) : 0u;
        uint32_t w22 = m_ld32(m, ubo_va + 0x30u);

        uint64_t fn = m_ld64(m, m_ldp32(m, ubo_va) + 0x20u);
        c->x[0] = (uint64_t)ubo_va;
        t28_call(c, fn, lr[15] + 0x70ull);
        w22 = w22 + (uint32_t)c->x[0] - 1u;

        fn = m_ld64(m, m_ldp32(m, ubo_va) + 0x20u);
        c->x[0] = (uint64_t)ubo_va;
        t28_call(c, fn, lr[15] + 0x88ull);

        uint32_t aligned = w22 & (0u - (uint32_t)c->x[0]);
        uint32_t delta   = m_ld32(m, ubo_va + 0x18u) + aligned * w21;
        uint64_t buf     = m_ld64(m, ubo_va + 0x20u);
        c->x[0] = buf;
        if (buf != 0ull) {
            uint64_t get_addr = m_ld64(m, m_ldp32(m, 0x042e7060u));
            t28_call(c, get_addr, lr[15] + 0xb0ull);
        }
        m_st64(m, ubo_va + 0x10u, c->x[0] + (uint64_t)delta);
    }
}

ACNH_HOT void hle_game_01748120(Cpu *c) {
    if ((uint32_t)c->x[1] != 0xdu) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint32_t x19      = (uint32_t)c->x[0];
    uint32_t sp       = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)sp;

    static const uint64_t k_lr_half0[16] = {
        0x01748168ull, 0x01748178ull, 0x01748198ull,
        0x017481b0ull, 0x017481c0ull, 0x017481dcull,
        0x017481f4ull, 0x01748204ull, 0x01748220ull,
        0x01748238ull, 0x01748248ull, 0x01748264ull,
        0x0174827cull, 0x0174828cull, 0x017482a8ull,
        0x017482c8ull,
    };
    static const uint64_t k_lr_half1[16] = {
        0x017483a4ull, 0x017483b4ull, 0x017483d4ull,
        0x017483ecull, 0x017483fcull, 0x01748418ull,
        0x01748430ull, 0x01748440ull, 0x0174845cull,
        0x01748474ull, 0x01748484ull, 0x017484a0ull,
        0x017484b8ull, 0x017484c8ull, 0x017484e4ull,
        0x01748504ull,
    };

    t28_stage_ubo_half(c, x19, 0x2b8u, sp, k_lr_half0);
    t28_stage_ubo_half(c, x19, 0x330u, sp, k_lr_half1);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// Registration table
// ============================================================================
const GameHotHleEntry g_game_hot_hle_t28_world_hot_table[] = {
    { 0x01fe5dc0u, hle_game_01fe5dc0, "game_01fe5dc0_Scene_calc" },
    { 0x02ae7b00u, hle_game_02ae7b00, "game_02ae7b00_gsysModel_setFlag258" },
    { 0x010317d0u, hle_game_010317d0, "game_010317d0_ClothComp_getParam10" },
    { 0x01044c70u, hle_game_01044c70, "game_01044c70_ModelComp_vfn1b8" },
    { 0x01f41b80u, hle_game_01f41b80, "game_01f41b80_LockGuard_unlockPair" },
    { 0x01047660u, hle_game_01047660, "game_01047660_Frustum_isSphereInside" },
    { 0x0149a930u, hle_game_0149a930, "game_0149a930_FieldObj_updateTimerDrift" },
    { 0x011889b0u, hle_game_011889b0, "game_011889b0_FieldGrid_queryRegion" },
    { 0x01175600u, hle_game_01175600, "game_01175600_FieldCol_queryEdgeWall2" },
    { 0x01172c60u, hle_game_01172c60, "game_01172c60_FieldCol_getGroundHeight" },
    { 0x01760550u, hle_game_01760550, "game_01760550_WorldField_bindAndDraw" },
    { 0x01748120u, hle_game_01748120, "game_01748120_WorldField_stageUBO" },
};

const uint32_t g_game_hot_hle_t28_world_hot_count =
    (uint32_t)(sizeof(g_game_hot_hle_t28_world_hot_table) /
               sizeof(g_game_hot_hle_t28_world_hot_table[0]));

const GameHotHleEntry *game_hot_hle_t28_world_hot_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = g_game_hot_hle_t28_world_hot_count;
    }
    return g_game_hot_hle_t28_world_hot_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t28_world_hot_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t28_world_hot_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t28_world_hot_table[i].guest_pc,
                     g_game_hot_hle_t28_world_hot_table[i].fn,
                     g_game_hot_hle_t28_world_hot_table[i].name);
    }
}
#endif
