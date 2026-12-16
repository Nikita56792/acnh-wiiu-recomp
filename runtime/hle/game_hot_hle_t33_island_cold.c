// Native C HLE implementations of Tier-33 (Wave C+) ACNH v1.0.0 Island COLD
// `p23` / `p1` / `other` Hotspot Pack — 18 registered PCs + 3 exported
// `acnh_perf_hooks` `orig` functions (NOT in table; wired by Coordinator):
//
//  Registered in g_game_hot_hle_t33_island_cold_table[] (18 PCs):
//    1. 0x0104b9d0: ModelBindLightComponent::calcPhase3      ( 59i COLD main_p0_004)
//    2. 0x01759810: ModelBindLight handle lookup             ( 25i pure leaf, inner loop of 0104b9d0)
//    3. 0x015fcab0: PutItem/FieldItem::calcPhase1            ( 12i p1 6/f wrapper -> 02f06900 + vtbl[0x100])
//    4. 0x015fcae0: PutItem/FieldItem::calcPhase2            ( 56i COLD main_p1)
//    5. 0x01653e60: PutItem/FieldItem surface-child updater  (243i COLD main_p1, active vtbl[0x100] of 015fcab0)
//    6. 0x017f1220: HumanModelComp::calcPhase2 EyeWink       ( 63i COLD main_p2_001, 30 Hz Player+5 Villagers)
//    7. 0x017f91c0: HumanModelComp::calcPhase2 TalkMouth     (129i COLD main_p2_001, 30 Hz Player+5 Villagers)
//    8. 0x017d4130: HumanBase anim-event query (01047060)    ( 27i COLD main_p2, 3x/actor from 017f1220/017f91c0)
//    9. 0x017d57f0: HumanBase anim-event check (01047060)    ( 12i COLD main_p2, called by 017f1220 & t12_sys)
//   10. 0x017d14f0: HumanBase anim-slot name -> 01046e10     (  5i COLD main_p2, called by 017f1220)
//   11. 0x017d04a0: HumanBase anim-param thunk -> 01047080   (  1i COLD main_p2, called by 017f91c0 & t12_sys)
//   12. 0x0207f8b0: p1 2/f trigger dispatcher                ( 17i COLD main_p4_012 -> 0207ea20 + 0207f900)
//   13. 0x0207ea20: p1 2/f actor ref checker                 ( 16i COLD main_p4_012 -> 01da4020 + 011ef650)
//   14. 0x0207f900: p1 2/f rotated-AABB trigger check        ( 78i COLD main_p4_012)
//   15. 0x017d3f60: HumanBase anim-event query (01047040)    ( 27i COLD main_p2_000, Player::calcPhase2)
//   16. 0x01047080: ModelComponent anim-param -> 02662e60    (  4i COLD main_p0_004, HumanModelComp::calcPhase3)
//   17. 0x02662e60: ModelComponent anim-param vtable call    (  8i COLD, tailcall target of 01047080)
//   18. 0x01110dd0: CameraActor::calcPhase2 name/mode parser (582i COLD main_p0_015, 0.60 ms/f)
//
//  Exported non-static acnh_perf_hooks `orig` functions (NOT in table!):
//   A. hle_game_0166b970: FieldUnitModelMgr::calc / mProcGrass (381i hot_0_t2_022, 30 Hz other ~1.6-2.2 ms)
//   B. hle_game_01044e20: ModelComponent::calcCulling          (312i hot_0_t1_011, per-model every frame)
//   C. hle_game_02055e70: SoundMgr::calc                       (446i COLD main_p4_011, 30 Hz audio update)
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso.
// Pure replacement HLEs ONLY (ZERO own-PC dispatch_lookup fallbacks).
// ZERO FMA (-ffp-contract=off + pragma FP_CONTRACT OFF) for 0-ULP IEEE single-precision parity.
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
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "rt.h"
// Sibling HLE weak fallback bodies (ZERO undefined weak relocations in RPX!)
#define T33_WEAK_FALLBACK(sym, pc_u64) \
    __attribute__((weak)) void sym(Cpu *c) { \
        c->pc = (pc_u64); \
        rt_dispatch(c); \
    }

T33_WEAK_FALLBACK(hle_game_0103fe00, 0x0103fe00ull)
T33_WEAK_FALLBACK(hle_game_0103fef0, 0x0103fef0ull)
T33_WEAK_FALLBACK(hle_game_01045300, 0x01045300ull)
T33_WEAK_FALLBACK(hle_game_01047660, 0x01047660ull)
T33_WEAK_FALLBACK(hle_game_010d1e00, 0x010d1e00ull)
T33_WEAK_FALLBACK(hle_game_0171d710, 0x0171d710ull)
T33_WEAK_FALLBACK(hle_game_0173ca90, 0x0173ca90ull)
T33_WEAK_FALLBACK(hle_game_0173cbd0, 0x0173cbd0ull)
T33_WEAK_FALLBACK(hle_game_01da4020, 0x01da4020ull)
T33_WEAK_FALLBACK(hle_game_02ab81e0, 0x02ab81e0ull)
T33_WEAK_FALLBACK(hle_game_02f06900, 0x02f06900ull)
T33_WEAK_FALLBACK(hle_game_03200b70, 0x03200b70ull)
#undef T33_WEAK_FALLBACK

__attribute__((weak)) uint32_t acnh_perf_get_frame_count32(void) { return 0u; }
__attribute__((weak)) bool     acnh_perf_is_cam_cut_cooldown(void) { return false; }
__attribute__((weak)) uint32_t acnh_perf_get_scene_epoch(void) { return 0u; }
__attribute__((weak)) bool     acnh_perf_dense_island_active(void) { return false; }
__attribute__((weak)) uint32_t acnh_perf_cpu_gov_level(void) { return 0u; }
__attribute__((weak)) uint32_t acnh_perf_prop_gov_level(void) { return 0u; }
__attribute__((weak)) bool     acnh_perf_depth_shadow_clean_off_active(void) { return false; }
__attribute__((weak)) bool     acnh_perf_is_worldao_skipped(void) { return false; }
__attribute__((weak)) bool     acnh_perf_model_has_bind_light(uint32_t mdl_va) { (void)mdl_va; return false; }
__attribute__((weak)) bool     acnh_perf_outdoor_dialogue_ev_active(void) { return false; }
__attribute__((weak)) bool     acnh_perf_should_cull_offscreen_shadow(const uint8_t *mem, uint32_t frustum_va,
                                                                      float cx, float cy, float cz, float spr) {
    (void)mem; (void)frustum_va; (void)cx; (void)cy; (void)cz; (void)spr;
    return false;
}
__attribute__((weak)) bool     acnh_perf_should_cull_small_shadow(const uint8_t *mem, uint32_t frustum_va,
                                                                  float cx, float cy, float cz, float spr) {
    (void)mem; (void)frustum_va; (void)cx; (void)cy; (void)cz; (void)spr;
    return false;
}
__attribute__((weak)) bool     acnh_perf_should_cull_far_horizon_shadow(const uint8_t *mem, uint32_t frustum_va,
                                                                        float cx, float cy, float cz, float spr) {
    (void)mem; (void)frustum_va; (void)cx; (void)cy; (void)cz; (void)spr;
    return false;
}
__attribute__((weak)) bool     acnh_perf_is_offscreen_main_cosmetic_skip(const uint8_t *mem, uint64_t actor_va,
                                                                         uint32_t mc_flags) {
    (void)mem; (void)actor_va; (void)mc_flags;
    return false;
}
__attribute__((weak)) bool     acnh_perf_is_distant_onscreen_villager(const uint8_t *mem, uint64_t actor_va,
                                                                      float min_dist) {
    (void)mem; (void)actor_va; (void)min_dist;
    return false;
}
__attribute__((weak)) bool     acnh_perf_should_throttle_onscreen_npc_secondary(uint64_t actor_va, uint32_t cadence) {
    (void)actor_va; (void)cadence;
    return false;
}

static inline bool t33_va_ok(uint64_t va, uint32_t len) {
#ifdef ACNH_RT_HAS_GUEST_VA_OK
    return guest_va_ok(va, len) != 0;
#else
    uint64_t hi = (g_guest_arena_size > 0u)
                      ? ((uint64_t)GUEST_LO + (uint64_t)g_guest_arena_size)
                      : (uint64_t)GUEST_HI;
    if (hi > (uint64_t)GUEST_HI) hi = (uint64_t)GUEST_HI;
    return va >= (uint64_t)GUEST_LO && (uint64_t)len <= hi && va <= hi - (uint64_t)len;
#endif
}

static inline bool t33_in_event_cutscene(const uint8_t *m) {
    uint32_t slot = le_ld32(m + 0x042d3d98u);
    if (!t33_va_ok((uint64_t)slot, 8u)) return false;
    uint32_t efm = le_ld32(m + slot);
    if (!t33_va_ok((uint64_t)efm, 0x1da8u)) return false;
    return le_ld64_off(m, efm + 0x1da0u) != 0ull;
}

// Wave W.6 Rank #4: Safe off-screen (mc_flags & 0x200 == 0, decoupled from 0x400 shadow bit!)
// and distant (> 35.0u) sub-pixel facial micro-cosmetic throttle for EyeWink & TalkMouth.
// 100% shields Player, PlayerParts, non-NpcActors, UI previews (mc+0x8b0!=0), active emotions
// (mc+0xdc0 & 0xc2), active reaction queues, and active dialogue/talk states!
static bool t33_npc_facial_throttle_skip(const uint8_t *m, uint64_t x19) {
    if (x19 == 0ull || !t33_va_ok(x19, 0xdc4u)) return false;
    uint32_t mc32 = (uint32_t)x19;
    if (le_ld32(m + mc32 + 0x8b0u) != 0u) return false;
    if ((le_ld32(m + mc32 + 0xdc0u) & 0xc2u) != 0u) return false;
    uint64_t act = le_ld64(m + mc32 + 0x48u);
    if (act == 0ull || !t33_va_ok(act, 0x318u)) return false;
    uint32_t a32 = (uint32_t)act;
    uint64_t avt = le_ld64(m + a32);
    uint32_t pid = le_ld32(m + a32 + 0x15cu);
    if (avt != 0x040d58a0ull || (pid != 5u && pid != 6u && pid != 25u)) {
        return false;
    }
    uint64_t react_va = le_ld64(m + a32 + 0x310u);
    if (react_va != 0ull && (!t33_va_ok(react_va, 0xcu) || le_ld32(m + (uint32_t)react_va + 8u) != 0u)) {
        return false;
    }
    uint64_t nst_va = le_ld64(m + a32 + 0x300u);
    if (nst_va != 0ull) {
        if (!t33_va_ok(nst_va, 0x298u)) return false;
        uint32_t nst_st = le_ld32(m + (uint32_t)nst_va + 0x294u);
        if (nst_st == 3u || nst_st == 4u) return false;
    }
    uint32_t mc_flags = le_ld32(m + mc32 + 0x8f8u);
    if ((mc_flags & 0x200u) == 0u &&
        acnh_perf_is_offscreen_main_cosmetic_skip(m, act, mc_flags)) {
        return true;
    }
    if (acnh_perf_cpu_gov_level() >= 2u &&
        acnh_perf_dense_island_active() &&
        acnh_perf_is_distant_onscreen_villager(m, act, 35.0f) &&
        acnh_perf_should_throttle_onscreen_npc_secondary(act, 3u)) {
        return true;
    }
    return false;
}
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// Forward declarations for intra-TU direct HLE calls and table export
void hle_game_0104b9d0(Cpu *c);
void hle_game_01759810(Cpu *c);
void hle_game_015fcab0(Cpu *c);
void hle_game_015fcae0(Cpu *c);
void hle_game_01653e60(Cpu *c);
void hle_game_017f1220(Cpu *c);
void hle_game_017f91c0(Cpu *c);
void hle_game_017d4130(Cpu *c);
void hle_game_017d57f0(Cpu *c);
void hle_game_017d14f0(Cpu *c);
void hle_game_017d04a0(Cpu *c);
void hle_game_0207f8b0(Cpu *c);
void hle_game_0207ea20(Cpu *c);
void hle_game_0207f900(Cpu *c);
void hle_game_017d3f60(Cpu *c);
void hle_game_01047080(Cpu *c);
void hle_game_02662e60(Cpu *c);
void hle_game_01110dd0(Cpu *c);

// Exported acnh_perf_hooks `orig` functions (NOT in table!)
void hle_game_0166b970(Cpu *c);
void hle_game_01044e20(Cpu *c);
void hle_game_02055e70(Cpu *c);

const GameHotHleEntry *game_hot_hle_t33_island_cold_entries(uint32_t *out_count);
#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t33_island_cold_register(void);
#endif

// ============================================================================
// Common endian-safe memory, float, guard, SafeString, and dispatch helpers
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

ACNH_ALWAYS_INLINE void v_set_u32_zero_hi(Cpu *c, uint32_t reg, uint32_t bits) {
    uint8_t *dst = c->v[reg].b;
    le_st32(dst, bits);
    *(acnh_u32u *)(dst + 4) = 0u;
    *(acnh_u64u *)(dst + 8) = 0ull;
}

ACNH_ALWAYS_INLINE void v_setf32_zero_hi(Cpu *c, uint32_t reg, float f) {
    v_set_u32_zero_hi(c, reg, f32_to_u32(f));
}

ACNH_ALWAYS_INLINE uint32_t v_get_u32(const Cpu *c, uint32_t reg) {
    return le_ld32(c->v[reg].b);
}

ACNH_ALWAYS_INLINE uint8_t t33_ldarb(const uint8_t *m, uint32_t a) {
    uint8_t v = m_ld8(m, a);
#if defined(__PPC__) && !defined(__PPC64__)
    __asm__ volatile("isync" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
    return v;
}

ACNH_ALWAYS_INLINE void t33_call(Cpu *c, uint64_t addr, uint64_t ret_lr) {
    c->x[30] = ret_lr;
    guest_call(c, addr);
}

ACNH_ALWAYS_INLINE void t33_tailcall(Cpu *c, uint64_t addr) {
    guest_call(c, addr);
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t33_call_hle(Cpu *c, void (*fn)(Cpu *), uint64_t addr, uint64_t ret_lr) {
    (void)addr;
    c->x[30] = ret_lr;
    fn(c);
}

ACNH_ALWAYS_INLINE void t33_tailcall_hle(Cpu *c, void (*fn)(Cpu *), uint64_t addr) {
    (void)addr;
    fn(c);
}

// Wave Q12: Inline verified 2-insn `add x0, x0, #0x24; ret` agl::utl::Parameter<T>::ptr()
// virtual calls (vt[+0xf0]) in FieldUnitModelMgr::calc (hle_game_0166b970).
// Exact ARM64 stubs verified from NSO:
//   0x01050110 (bool), 0x01050d90 (Color4f), 0x01068a60 (Vec4f),
//   0x01666db0 (Vec2f), 0x01208920 (u32), 0x01608ca0 (Vec2i).
// Any non-standard override falls back cleanly to t33_call!
ACNH_ALWAYS_INLINE uint32_t t33_param_ptr(Cpu *c, uint64_t param_va, uint64_t ret_lr) {
    uint8_t *m  = c->mem;
    uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)param_va) + 0xf0u);
    if (__builtin_expect(fn == 0x01050d90ull || fn == 0x01068a60ull ||
                         fn == 0x01666db0ull || fn == 0x01208920ull ||
                         fn == 0x01608ca0ull || fn == 0x01050110ull, 1)) {
        uint64_t res = param_va + 0x24ull;
        c->x[0] = res;
        return (uint32_t)res;
    }
    c->x[0] = param_va;
    t33_call(c, fn, ret_lr);
    return (uint32_t)c->x[0];
}
#else
#define t33_call_hle(c, fn, addr, ret_lr) t33_call((c), (addr), (ret_lr))
#define t33_tailcall_hle(c, fn, addr)     t33_tailcall((c), (addr))
#endif

// Exact C++ static RTTI guard init helper
static void t33_init_rtti_guard(Cpu *c, uint32_t guard_got, uint64_t val_to_store,
                                uint32_t dst_got, uint64_t acq_lr, uint64_t rel_lr) {
    uint8_t *m        = c->mem;
    uint32_t guard_va = m_ldp32(m, guard_got);
    if (__builtin_expect((t33_ldarb(m, guard_va) & 1u) != 0u, 1)) {
        return;
    }
    c->x[0] = (uint64_t)guard_va;
    t33_call(c, 0x0320e3e0ull, acq_lr);
    if ((uint32_t)c->x[0] != 0u) {
        m_st64(m, m_ldp32(m, dst_got), val_to_store);
        c->x[0] = m_ld64(m, guard_got);
        t33_call(c, 0x0320e3f0ull, rel_lr);
    }
}

// Exact sead::SafeString::calcLength unrolled-by-3 scan (limit 0x80000)
static uint32_t t33_sead_strlen3(const uint8_t *m, uint32_t s, uint8_t nul_ch) {
    uint32_t i = 0u;
    for (;;) {
        if (m_ld8(m, s + i) == nul_ch) return i;
        if (m_ld8(m, s + i + 1u) == nul_ch) return i + 1u;
        if (m_ld8(m, s + i + 2u) == nul_ch) return i + 2u;
        uint32_t chk = i + 2u;
        i += 3u;
        if ((chk >> 19) != 0u) return 0u;
    }
}

// Exact sead::SafeString::calcLength unrolled-by-2 scan (0x011114f0..0x01111544)
static uint32_t t33_sead_strlen2(const uint8_t *m, uint32_t s, uint8_t nul_ch) {
    uint32_t i = 0u;
    if (m_ld8(m, s) == nul_ch) return 0u;
    for (;;) {
        if ((i >> 19) != 0u) return 0u;
        if (m_ld8(m, s + i + 1u) == nul_ch) return i + 1u;
        i += 2u;
        if (m_ld8(m, s + i) == nul_ch) return i;
    }
}

// Exact sead::SafeString equality compare (limit 0x80001)
static int t33_sead_streq(const uint8_t *m, uint64_t a, uint64_t b, uint8_t nul_ch) {
    if (a == b) return 1;
    uint32_t pa = (uint32_t)a;
    uint32_t pb = (uint32_t)b;
    for (uint32_t i = 0u; i < 0x80001u; i++) {
        uint8_t ca = m_ld8(m, pa + i);
        uint8_t cb = m_ld8(m, pb + i);
        if (ca != cb) return 0;
        if (ca == nul_ch) return 1;
    }
    return 0;
}

// Exact sead::SafeString::copy helper (clamped to cap - 1, calls memcpy in standalone)
static void t33_sead_copy(Cpu *c, uint64_t dst, uint64_t src, uint32_t len,
                          uint32_t cap, uint8_t nul_ch, uint64_t memcpy_lr) {
    uint8_t *m = c->mem;
    int32_t  n = ((int32_t)len < (int32_t)cap) ? (int32_t)len : ((int32_t)cap - 1);
    int64_t  n64 = (int64_t)n;
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = dst;
    c->x[1] = src;
    c->x[2] = (uint64_t)n64;
    t33_call(c, 0x0320e430ull, memcpy_lr);
#else
    (void)memcpy_lr;
    if (n > 0) {
        memcpy(m + (uint32_t)dst, m + (uint32_t)src, (size_t)n);
    }
#endif
    m_st8(m, (uint32_t)(dst + (uint64_t)n64), nul_ch);
}

// Exact sead::SafeString::tokenIterator advance helper used twice in 0x01110dd0
static void t33_cam_token_advance(Cpu *c, uint64_t sp, uint8_t nul_ch,
                                  uint64_t lr_assure, uint64_t lr_delim) {
    uint8_t *m      = c->mem;
    uint64_t tok_ss = m_ld64(m, (uint32_t)sp + 0x58u);
    int32_t  pos    = (int32_t)m_ld32(m, (uint32_t)sp + 0x60u);
    {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)tok_ss) + 0x18u);
        c->x[0]     = tok_ss;
        t33_call(c, fn, lr_assure);
    }
    uint32_t len = t33_sead_strlen3(m, m_ldp32(m, (uint32_t)tok_ss + 8u), nul_ch);
    if (pos < 0 || pos > (int32_t)len) {
        return;
    }
    int64_t cur = (int64_t)pos;
    for (;;) {
        uint64_t base = m_ld64(m, m_ldp32(m, (uint32_t)sp + 0x58u) + 8u);
        uint8_t  ch   = m_ld8(m, (uint32_t)(base + (uint64_t)cur));
        if (ch == nul_ch) {
            break;
        }
        uint64_t delim_ss = m_ld64(m, (uint32_t)sp);
        uint64_t fn       = m_ld64(m, m_ldp32(m, (uint32_t)delim_ss) + 0x18u);
        c->x[0]           = delim_ss;
        t33_call(c, fn, lr_delim);

        uint32_t dstr = m_ldp32(m, (uint32_t)sp + 0x70u);
        uint8_t  curc = m_ld8(m, (uint32_t)(base + (uint64_t)cur));
        int      hit  = 0;
        for (uint32_t j = 0u; j < 0x80001u; j += 3u) {
            uint8_t d0 = m_ld8(m, dstr + j);
            if (d0 == nul_ch) break;
            if (d0 == curc) { hit = 1; break; }
            uint8_t d1 = m_ld8(m, dstr + j + 1u);
            if (d1 == nul_ch) break;
            if (d1 == curc) { hit = 1; break; }
            uint8_t d2 = m_ld8(m, dstr + j + 2u);
            if (d2 == nul_ch) break;
            if (d2 == curc) { hit = 1; break; }
        }
        if (hit) {
            pos = (int32_t)cur;
            break;
        }
        cur += 1;
        // Re-read base+cur check at loop top (mirrors 0111102c..01111044)
        base = m_ld64(m, m_ldp32(m, (uint32_t)sp + 0x58u) + 8u);
        if (m_ld8(m, (uint32_t)(base + (uint64_t)cur)) == nul_ch) {
            pos = (int32_t)cur;
            break;
        }
    }
    m_st32(m, (uint32_t)sp + 0x60u, (uint32_t)(pos + 1));
}

// ============================================================================
// 2. 0x01759810: ModelBindLight handle lookup (25 insns, pure leaf)
// ============================================================================
void hle_game_01759810(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t       x0 = (uint32_t)c->x[0];
    uint64_t       x8 = m_ld64(m, x0 + 0x20u);
    if (x8 == 0ull || m_ld64(m, x0) == 0ull) {
        c->x[0] = 0x0000ffffffffffffull;
        return;
    }
    uint32_t w9  = m_ld32(m, x0 + 0x18u);
    uint32_t w1  = (uint32_t)c->x[1];
    uint64_t ptr = (w9 > w1) ? (x8 + (uint64_t)((int64_t)(int32_t)w1 << 3)) : x8;
    c->x[0]      = m_ld64(m, (uint32_t)ptr);
}

// ============================================================================
// 1. 0x0104b9d0: ModelBindLightComponent::calcPhase3 (59 insns, COLD main_p0_004)
// ============================================================================
void hle_game_0104b9d0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint64_t x0 = c->x[0];

    uint64_t actor = m_ld64(m, (uint32_t)x0 + 0x48u);
    uint64_t mcomp = m_ld64(m, (uint32_t)actor + 0x60u);
    if (mcomp == 0ull) return;

    uint32_t cnt = m_ld32(m, (uint32_t)x0 + 0x278u);
    if (cnt == 0u) return;

    uint64_t x22 = m_ld64(m, (uint32_t)mcomp + 0x8a8u);
    if (x22 == 0ull) return;

    uint64_t saved_lr = c->x[30];
    uint64_t x19      = m_ld64(m, (uint32_t)x0 + 0x280u) + 0x18ull;

    do {
        if (m_ld64(m, (uint32_t)(x19 - 8ull)) != 0ull) {
            c->x[0] = x19;
            c->x[1] = 0ull;
            t33_call_hle(c, hle_game_01759810, 0x01759810ull, 0x0104ba1cull);

            uint64_t h   = c->x[0];
            uint16_t lo  = (uint16_t)(h & 0xffffu);
            uint16_t mid = (uint16_t)((h >> 16) & 0xffffu);
            uint16_t hi  = (uint16_t)((h >> 32) & 0xffffu);
            if (hi != 0xffffu && lo != 0xffffu && mid != 0xffffu) {
                int64_t  idx_off = (int64_t)(int16_t)lo << 3;
                uint64_t arr     = m_ld64(m, (uint32_t)x22 + 0x38u);
                uint64_t slot    = m_ld64(m, (uint32_t)(arr + (uint64_t)idx_off));
                uint64_t obj     = m_ld64(m, (uint32_t)slot);
                uint64_t fn      = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x150u);
                c->x[0]          = obj;
                c->x[1]          = (uint64_t)(uint32_t)(int32_t)(int16_t)mid;
                c->x[2]          = (uint64_t)(uint32_t)(int32_t)(int16_t)hi;
                t33_call(c, fn, 0x0104ba6cull);

                uint64_t x20 = c->x[0];
                uint64_t p8  = m_ld64(m, (uint32_t)(x19 - 8ull));
                uint64_t x23 = m_ld64(m, (uint32_t)p8 + 0x10u);
                uint64_t fn2 = m_ld64(m, m_ldp32(m, (uint32_t)x23 + 0x210u) + 0xf0u);
                c->x[0]      = x23 + 0x210ull;
                t33_call(c, fn2, 0x0104ba88ull);

                uint64_t dst = c->x[0];
                m_st64(m, (uint32_t)dst,      m_ld64(m, (uint32_t)x20));
                m_st64(m, (uint32_t)dst + 8u, m_ld64(m, (uint32_t)x20 + 8u));
                m_st32(m, (uint32_t)x23 + 0x230u, m_ld32(m, (uint32_t)x23 + 0x230u) | 0x01000000u);
            }
        }
        x19 += 0x50ull;
        cnt -= 1u;
    } while (cnt != 0u);

    c->x[30] = saved_lr;
}

// ============================================================================
// 3. 0x015fcab0: PutItem/FieldItem::calcPhase1 (12 insns, p1 6/f wrapper)
// ============================================================================
void hle_game_015fcab0(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];

    c->x[0] = x19 + 0x8e0ull;
    t33_call_hle(c, hle_game_02f06900, 0x02f06900ull, 0x015fcac8ull);

    uint64_t obj = m_ld64(m, (uint32_t)x19 + 0xa10u);
    uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x100u);
    c->x[0]      = obj;
    c->x[1]      = fn;
    c->x[30]     = saved_lr;
#ifndef GAME_HOT_HLE_STANDALONE
    if (fn == 0x01652900ull || fn == 0x01652cc0ull || fn == 0x01654f10ull) {
        return; // Pure 1-insn `ret` no-ops
    }
    if (fn == 0x01653e60ull) {
        hle_game_01653e60(c);
        return;
    }
#endif
    t33_tailcall(c, fn);
}

// ============================================================================
// 4. 0x015fcae0: PutItem/FieldItem::calcPhase2 (56 insns, COLD main_p1)
// ============================================================================
void hle_game_015fcae0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x20ull;
    c->sp             = sp;

    uint64_t x19 = c->x[0];
    {
        uint64_t p68 = m_ld64(m, (uint32_t)x19 + 0x68u);
        uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)p68) + 0xf8u);
        c->x[0]      = p68;
        t33_call(c, fn, 0x015fcb00ull);
    }
    m_st64(m, (uint32_t)x19 + 0x980u, c->x[0]);

    c->x[0] = x19;
    t33_call(c, 0x0161cd10ull, 0x015fcb0cull);
    m_st32(m, (uint32_t)x19 + 0x990u, (uint32_t)c->x[0]);

    c->x[0] = x19;
    t33_call(c, 0x015fcbc0ull, 0x015fcb18ull);
    m_st32(m, (uint32_t)x19 + 0x9b0u, v_get_u32(c, 0u));
    m_st32(m, (uint32_t)x19 + 0x9b4u, v_get_u32(c, 1u));
    m_st32(m, (uint32_t)x19 + 0x9b8u, v_get_u32(c, 2u));
    m_st32(m, (uint32_t)x19 + 0x9bcu, v_get_u32(c, 3u));

    c->x[0] = x19;
    t33_call(c, 0x0161cbf0ull, 0x015fcb30ull);
    int is_56 = ((uint32_t)c->x[0] == 5u);
    if (!is_56) {
        c->x[0] = x19;
        t33_call(c, 0x0161cbf0ull, 0x015fcb40ull);
        is_56 = ((uint32_t)c->x[0] == 6u);
    }

    uint64_t p68;
    float    s0, s1;
    if (is_56) {
        p68 = m_ld64(m, (uint32_t)x19 + 0x68u);
        s0  = m_ldf32(m, (uint32_t)x19 + 0x8b0u) - m_ldf32(m, (uint32_t)p68 + 0x278u);
        s1  = m_ldf32(m, (uint32_t)x19 + 0x8b8u) - m_ldf32(m, (uint32_t)p68 + 0x280u);
    } else {
        uint32_t z = m_ldp32(m, 0x042d1748u);
        s0         = m_ldf32(m, z);
        s1         = m_ldf32(m, z + 4u);
        p68        = m_ld64(m, (uint32_t)x19 + 0x68u);
    }
    m_stf32(m, (uint32_t)x19 + 0x9c0u, s0);
    m_stf32(m, (uint32_t)x19 + 0x9c4u, s1);

    m_st32(m, (uint32_t)x19 + 0x9d4u, m_ld32(m, (uint32_t)p68 + 0x2a0u));
    m_st32(m, (uint32_t)x19 + 0x9d8u, m_ld32(m, (uint32_t)p68 + 0x2a4u));
    m_st32(m, (uint32_t)x19 + 0x9dcu, m_ld32(m, (uint32_t)p68 + 0x2a8u));

    m_st32(m, (uint32_t)sp + 8u, m_ld32(m, (uint32_t)p68 + 0x2b4u));
    c->x[0] = sp + 8ull;
    t33_call(c, 0x0101cee0ull, 0x015fcba8ull);
    m_st32(m, (uint32_t)x19 + 0x9e8u, (uint32_t)c->x[0]);

    c->x[0] = x19;
    t33_call(c, 0x015fccf0ull, 0x015fcbb4ull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 5. 0x01653e60: PutItem/FieldItem surface-child updater (243 insns, COLD main_p1)
// ============================================================================
void hle_game_01653e60(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint64_t x8  = m_ld64(m, (uint32_t)x19 + 0x290u);
    if (x8 == 0ull) return;

    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x150ull;
    c->sp             = sp;
    uint32_t sp32     = (uint32_t)sp;

    if ((m_ld32(m, (uint32_t)x8 + 0x248u) & 8u) != 0u &&
        m_ld32(m, (uint32_t)x8 + 0x2d0u) == 1u) {
        c->x[0] = sp + 0x38ull;
        t33_call(c, 0x01a13760ull, 0x01653ea8ull);

        x8      = m_ld64(m, (uint32_t)x19 + 0x290u);
        c->x[0] = sp + 0x38ull;
        c->x[1] = 0ull;
        c->x[2] = x8 + 0x2c0ull;
        c->x[3] = 0ull;
        c->x[8] = sp + 0x20ull;
        t33_call(c, 0x01a13fe0ull, 0x01653ec4ull);

        c->x[0] = sp + 0x20ull;
        t33_call(c, 0x01f59470ull, 0x01653eccull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = sp + 0xd0ull;
            c->x[1] = sp + 0x20ull;
            t33_call(c, 0x01a9c290ull, 0x01653edcull);

            uint64_t p68 = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0x290u) + 0x68u);
            uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)p68) + 0xf8u);
            c->x[0]      = p68;
            t33_call(c, fn, 0x01653ef0ull);
            uint64_t x20 = c->x[0];

            c->x[0] = sp + 0xd0ull;
            t33_call(c, 0x01aa94b0ull, 0x01653efcull);
            m_st32(m, (uint32_t)x20 + 4u, v_get_u32(c, 0u));
        }

        c->x[0] = sp + 0x38ull;
        t33_call(c, 0x01a13820ull, 0x01653f08ull);
        x8 = m_ld64(m, (uint32_t)x19 + 0x290u);
    }

    if (m_ld32(m, (uint32_t)x8 + 0x300u) == 0u) {
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    uint64_t x21     = sp + 0x40ull;
    uint64_t x24     = sp + 0x6cull;
    uint64_t x25     = sp + 0x84ull;
    uint64_t x22     = sp + 0x9cull;
    uint64_t x28     = sp + 0xb4ull;
    uint64_t x23     = m_ld64(m, 0x042e6408u) + 0x10ull;
    uint64_t rtti_v  = m_ld64(m, 0x042d1dd0u) + 0x10ull;
    uint32_t w20     = 0u;

    for (;;) {
        // Init fixed list at [sp + 0x38]
        m_st64(m, sp32 + 0x38u, x23);
        m_st64(m, sp32 + 0x40u, x21);
        m_st64(m, sp32 + 0x48u, x21);
        m_st32(m, sp32 + 0x50u, 0u);
        m_st64(m, sp32 + 0x58u, x24);
        m_st64(m, sp32 + 0x60u, x24);
        m_st32(m, sp32 + 0x68u, 4u);
        m_st64(m, sp32 + 0x6cu, x25);
        m_st64(m, sp32 + 0x84u, x22);
        m_st64(m, sp32 + 0x9cu, x28);
        m_st64(m, sp32 + 0xb4u, 0ull);

        c->x[0] = x21;
        c->x[1] = x8 + 0x2f0ull;
        t33_call(c, 0x01603600ull, 0x01653fa0ull);

        uint32_t cnt = m_ld32(m, sp32 + 0x50u);
        m_st64(m, sp32 + 0x38u, x23);
        if (w20 >= cnt) {
            break;
        }

        x8           = m_ld64(m, (uint32_t)x19 + 0x290u);
        uint64_t x26 = m_ld64(m, 0x042e6408u) + 0x10ull;
        m_st64(m, sp32 + 0x38u, x26);
        m_st64(m, sp32 + 0x40u, x21);
        m_st64(m, sp32 + 0x48u, x21);
        m_st32(m, sp32 + 0x50u, 0u);
        m_st64(m, sp32 + 0x58u, x24);
        m_st64(m, sp32 + 0x60u, x24);
        m_st32(m, sp32 + 0x68u, 4u);
        m_st64(m, sp32 + 0x6cu, x25);
        m_st64(m, sp32 + 0x84u, x22);
        m_st64(m, sp32 + 0x9cu, x28);
        m_st64(m, sp32 + 0xb4u, 0ull);

        c->x[0] = x21;
        c->x[1] = x8 + 0x2f0ull;
        t33_call(c, 0x01603600ull, 0x01654008ull);

        c->x[0] = x21;
        c->x[1] = (uint64_t)w20;
        t33_call(c, 0x02967d30ull, 0x01654014ull);

        uint64_t elem = (c->x[0] != 0ull) ? (c->x[0] - 8ull) : 0ull;
        m_st32(m, sp32 + 0x30u, m_ld32(m, (uint32_t)elem));
        m_st64(m, sp32 + 0x38u, x26);

        c->x[0] = sp + 0xd0ull;
        c->x[1] = sp + 0x30ull;
        c->x[2] = 0ull;
        t33_call(c, 0x0103fa40ull, 0x01654050ull);

        uint64_t actor = m_ld64(m, sp32 + 0xd0u);
        if (actor != 0ull) {
            t33_init_rtti_guard(c, 0x042d6e08u, rtti_v, 0x042d6e10u,
                                0x016541dcull, 0x01654204ull);
            uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)actor) + 0x20u);
            c->x[0]     = actor;
            c->x[1]     = m_ld64(m, 0x042d6e10u);
            t33_call(c, fn, 0x0165407cull);
            if ((c->x[0] & 1ull) == 0ull) {
                m_st8(m, sp32 + 0xd9u, 0u);
            }
        }

        if (m_ld8(m, sp32 + 0xd9u) != 0u && m_ld64(m, sp32 + 0xd0u) != 0ull) {
            uint64_t act    = m_ld64(m, sp32 + 0xd0u);
            uint32_t id_mtx = m_ldp32(m, 0x042d17b0u);
            memcpy(m + sp32 + 0x38u, m + id_mtx, 0x30u);

            uint64_t sub   = m_ld64(m, (uint32_t)act + 0xa10u);
            uint64_t fn    = m_ld64(m, m_ldp32(m, (uint32_t)sub) + 0x108u);
            uint64_t zero3 = m_ld64(m, 0x042d06b0u);
            c->x[0]        = sub;
            c->x[1]        = sp + 0x38ull;
            c->x[2]        = zero3;
            c->x[3]        = m_ld64(m, 0x042d1430u);
            c->x[4]        = 1ull;
            t33_call(c, fn, 0x016540e8ull);

            // Copy zero3 vec3 into [sp + 0x20..0x2b] and transform by 3x4 at [sp + 0x38..0x67]
            m_st64(m, sp32 + 0x20u, m_ld64(m, (uint32_t)zero3));
            m_st32(m, sp32 + 0x28u, m_ld32(m, (uint32_t)zero3 + 8u));

            float vx = m_ldf32(m, sp32 + 0x20u);
            float vy = m_ldf32(m, sp32 + 0x24u);
            float vz = m_ldf32(m, sp32 + 0x28u);

            float rx = m_ldf32(m, sp32 + 0x44u) +
                       (((vx * m_ldf32(m, sp32 + 0x38u)) + (vy * m_ldf32(m, sp32 + 0x3cu))) +
                        (vz * m_ldf32(m, sp32 + 0x40u)));
            float ry = m_ldf32(m, sp32 + 0x54u) +
                       (((vx * m_ldf32(m, sp32 + 0x48u)) + (vy * m_ldf32(m, sp32 + 0x4cu))) +
                        (vz * m_ldf32(m, sp32 + 0x50u)));
            float rz = m_ldf32(m, sp32 + 0x64u) +
                       (((vx * m_ldf32(m, sp32 + 0x58u)) + (vy * m_ldf32(m, sp32 + 0x5cu))) +
                        (vz * m_ldf32(m, sp32 + 0x60u)));

            m_stf32(m, sp32 + 0x20u, rx);
            m_stf32(m, sp32 + 0x24u, ry);
            m_stf32(m, sp32 + 0x28u, rz);

            {
                uint64_t a2  = m_ld64(m, sp32 + 0xd0u);
                uint64_t p68 = m_ld64(m, (uint32_t)a2 + 0x68u);
                uint64_t fn2 = m_ld64(m, m_ldp32(m, (uint32_t)p68) + 0x100u);
                c->x[0]      = p68;
                c->x[1]      = sp + 0x20ull;
                t33_call(c, fn2, 0x01654184ull);
            }

            uint64_t p68_2 = m_ld64(m, m_ldp32(m, sp32 + 0xd0u) + 0x68u);
            c->x[0]        = m_ld64(m, (uint32_t)x19 + 0x290u);
            t33_call(c, 0x015fdd20ull, 0x01654194ull);
            uint64_t rot_a = c->x[0];

            c->x[0] = m_ld64(m, sp32 + 0xd0u);
            t33_call(c, 0x016027e0ull, 0x016541a0ull);
            uint64_t rot_b = c->x[0];

            m_st32(m, sp32 + 0x18u, m_ld32(m, (uint32_t)rot_b) + m_ld32(m, (uint32_t)rot_a));
            {
                uint64_t fn3 = m_ld64(m, m_ldp32(m, (uint32_t)p68_2) + 0x158u);
                c->x[0]      = p68_2;
                c->x[1]      = sp + 0x18ull;
                t33_call(c, fn3, 0x016541c8ull);
            }
        }

#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = sp + 0xd0ull;
        t33_call(c, 0x0103fcc0ull, 0x01653f64ull);
#endif
        x8   = m_ld64(m, (uint32_t)x19 + 0x290u);
        w20 += 1u;
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 8. 0x017d4130: HumanBase anim-event query -> 0x01047060 (27 insns, COLD main_p2)
// ============================================================================
void hle_game_017d4130(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x20ull;
    c->sp             = sp;

    uint64_t x0 = c->x[0];
    uint32_t w1 = (uint32_t)c->x[1];
    uint32_t w8 = 0u;
    if (m_ld64(m, (uint32_t)x0 + 0x890u) != 0ull) {
        m_st32(m, (uint32_t)sp, 1u);
        w8 = ((m_ld32(m, (uint32_t)x0 + 0xdc0u) & 2u) != 0u) ? 1u : 0u;
    }
    m_st32(m, (uint32_t)sp + 4u, w8);
    m_st32(m, (uint32_t)sp + 8u, w1);

    c->x[1] = sp + 8ull;
    c->x[3] = (uint64_t)w8;
    t33_call(c, 0x01047060ull, 0x017d418cull);

    c->x[0]  = c->x[0] & 1ull;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 9. 0x017d57f0: HumanBase anim-event check -> 0x01047060 (12 insns, COLD main_p2)
// ============================================================================
void hle_game_017d57f0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x20ull;
    c->sp             = sp;

    uint32_t w1 = (uint32_t)c->x[1];
    uint32_t w2 = (uint32_t)c->x[2];
    m_st32(m, (uint32_t)sp + 4u, w2);
    m_st32(m, (uint32_t)sp + 8u, w1);

    c->x[1] = sp + 8ull;
    c->x[2] = 0ull;
    c->x[3] = (uint64_t)w2;
    t33_call(c, 0x01047060ull, 0x017d5810ull);

    c->x[0]  = c->x[0] & 1ull;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 10. 0x017d14f0: HumanBase anim-slot name -> 0x01046e10 (5 insns, COLD main_p2)
// ============================================================================
void hle_game_017d14f0(Cpu *c) {
    c->x[1] = (uint64_t)(uint32_t)c->x[1];
    t33_tailcall(c, 0x01046e10ull);
}

// ============================================================================
// 17. 0x02662e60: ModelComponent anim-param vtable call (8 insns, COLD)
// ============================================================================
void hle_game_02662e60(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x8      = m_ld64(m, (uint32_t)c->x[0] + 0x70u);
    if (x8 == 0ull) return;
    uint64_t obj = m_ld64(m, (uint32_t)x8 + 0x48u);
    c->x[0]      = obj;
    if (obj == 0ull) return;
    uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x28u);
    c->x[3]     = fn;
    t33_tailcall(c, fn);
}

// ============================================================================
// 16. 0x01047080: ModelComponent anim-param -> 0x02662e60 (4 insns, COLD main_p0_004)
// ============================================================================
void hle_game_01047080(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t p       = m_ld64(m, (uint32_t)c->x[0] + 0x890u);
    c->x[0]          = p;
    if (p == 0ull) return;
    t33_tailcall_hle(c, hle_game_02662e60, 0x02662e60ull);
}

// ============================================================================
// 11. 0x017d04a0: HumanBase anim-param thunk -> 0x01047080 (1 insn)
// ============================================================================
void hle_game_017d04a0(Cpu *c) {
    t33_tailcall_hle(c, hle_game_01047080, 0x01047080ull);
}

// ============================================================================
// 15. 0x017d3f60: HumanBase anim-event query -> 0x01047040 (27 insns, COLD main_p2_000)
// ============================================================================
void hle_game_017d3f60(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x20ull;
    c->sp             = sp;

    uint64_t x0 = c->x[0];
    uint32_t w1 = (uint32_t)c->x[1];
    uint32_t w8 = 0u;
    if (m_ld64(m, (uint32_t)x0 + 0x890u) != 0ull) {
        m_st32(m, (uint32_t)sp, 1u);
        w8 = ((m_ld32(m, (uint32_t)x0 + 0xdc0u) & 2u) != 0u) ? 1u : 0u;
    }
    m_st32(m, (uint32_t)sp + 4u, w8);
    m_st32(m, (uint32_t)sp + 8u, w1);

    c->x[1] = sp + 8ull;
    c->x[3] = (uint64_t)w8;
    t33_call(c, 0x01047040ull, 0x017d3fbcull);

    c->x[0]  = c->x[0] & 1ull;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 6. 0x017f1220: HumanModelComp::calcPhase2 EyeWink (63 insns, COLD main_p2_001)
// ============================================================================
void hle_game_017f1220(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x20 = c->x[0];
    uint64_t x19 = m_ld64(m, (uint32_t)x20);
    uint8_t  w21 = m_ld8(m, (uint32_t)x20 + 0x14u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (w21 == 0u && t33_npc_facial_throttle_skip(m, x19)) {
        c->x[0] = 0ull;
        return;
    }
#endif
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x60ull;
    c->sp             = sp;
    uint32_t sp32     = (uint32_t)sp;

    m_st64(m, sp32 + 0x10u, 0ull);
    m_st64(m, sp32 + 0x18u, 0ull);
    m_st64(m, sp32 + 0x20u, 0ull);
    m_st64(m, sp32 + 0x28u, 0ull);

    c->x[0] = x19;
    c->x[1] = 7ull;
    c->x[2] = sp + 0x10ull;
    t33_call_hle(c, hle_game_017d4130, 0x017d4130ull, 0x017f1258ull);

    int stop_wink = ((c->x[0] & 1ull) != 0ull);
    if (!stop_wink) {
        c->x[0] = x19;
        c->x[1] = 7ull;
        c->x[2] = 6ull;
        t33_call_hle(c, hle_game_017d57f0, 0x017d57f0ull, 0x017f12b8ull);
        stop_wink = (w21 == 1u) || ((c->x[0] & 1ull) != 0ull);
    }

    if (stop_wink) {
        if (m_ld32(m, (uint32_t)x20 + 0x10u) == 1u) {
            m_st32(m, (uint32_t)x20 + 0x10u, 0u);
        }
        c->x[0] = x19;
        c->x[1] = 5ull;
        t33_call_hle(c, hle_game_017d14f0, 0x017d14f0ull, 0x017f1278ull);

        uint8_t c_name = m_ld8(m, m_ldp32(m, (uint32_t)c->x[0] + 8u));
        uint8_t c_nul  = m_ld8(m, m_ldp32(m, 0x042d0660u));
        if (c_name != c_nul) {
            c->x[0] = x19;
            c->x[1] = 0ull;
            c->x[2] = 5ull;
            t33_call(c, 0x017d1580ull, 0x017f12a4ull);
        }
    } else if (m_ld32(m, (uint32_t)x20 + 0x10u) == 0u) {
        m_st32(m, (uint32_t)x20 + 0x10u, 1u);
        m_st64(m, sp32 + 0x00u, m_ld64(m, 0x042d0668u) + 0x10ull);
        m_st64(m, sp32 + 0x08u, 0x0394704eull); // "EyeWink"
        c->x[0] = x19;
        c->x[1] = sp;
        c->x[2] = 0ull;
        c->x[3] = 5ull;
        c->x[4] = 0ull;
        t33_call(c, 0x017d1510ull, 0x017f1304ull);
    }

    c->x[0]  = 0ull;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 7. 0x017f91c0: HumanModelComp::calcPhase2 TalkMouth (129 insns, COLD main_p2_001)
// ============================================================================
void hle_game_017f91c0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x20 = c->x[0];
    if (m_ld8(m, (uint32_t)x20 + 0x30u) != 0u) {
        c->x[0] = 0ull;
        return;
    }
#ifndef GAME_HOT_HLE_STANDALONE
    // Shield active lip-sync request (+0x24 != 0) AND currently open TalkMouth (+0x28 != 0)!
    if (m_ld32(m, (uint32_t)x20 + 0x24u) == 0u &&
        m_ld32(m, (uint32_t)x20 + 0x28u) == 0u &&
        t33_npc_facial_throttle_skip(m, m_ld64(m, (uint32_t)x20))) {
        c->x[0] = 0ull;
        return;
    }
#endif

    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x90ull;
    c->sp             = sp;
    uint32_t sp32     = (uint32_t)sp;

    m_st64(m, sp32 + 0x30u, 0ull);
    m_st64(m, sp32 + 0x38u, 0ull);
    m_st64(m, sp32 + 0x40u, 0ull);
    m_st64(m, sp32 + 0x48u, 0ull);

    uint64_t x19 = m_ld64(m, (uint32_t)x20);
    c->x[0]      = x19;
    c->x[1]      = 0x26ull;
    c->x[2]      = sp + 0x30ull;
    t33_call_hle(c, hle_game_017d4130, 0x017d4130ull, 0x017f9220ull);

    uint32_t w22 = 0u;
    if ((c->x[0] & 1ull) != 0ull) {
        uint64_t p48 = m_ld64(m, sp32 + 0x48u);
        if (p48 != 0ull) {
            c->x[0] = m_ld64(m, sp32 + 0x40u);
            c->x[1] = p48;
            c->x[2] = 0ull;
            t33_call(c, 0x02f29d90ull, 0x017f9238ull);
            w22 = (uint32_t)c->x[0];
        } else {
            w22 = 1u;
        }
    }

    uint32_t ret = 0u;
    if (m_ld32(m, (uint32_t)x20 + 0x24u) != 0u) {
        uint64_t ss_vt = m_ld64(m, 0x042d0668u) + 0x10ull;
        m_st32(m, (uint32_t)x20 + 0x24u, 0u);
        m_st64(m, sp32 + 0x10u, ss_vt);
        m_st64(m, sp32 + 0x18u, 0x03991576ull); // "TalkMouthType"
        c->x[0] = x19;
        c->x[1] = sp + 0x10ull;
        c->x[2] = (uint64_t)w22;
        t33_call_hle(c, hle_game_017d04a0, 0x017d04a0ull, 0x017f92b0ull);

        if (w22 != 3u) {
            if (m_ld32(m, (uint32_t)x20 + 0x28u) == 0u) {
                m_st32(m, (uint32_t)x20 + 0x28u, 1u);
                m_st64(m, sp32 + 0x10u, ss_vt);
                m_st64(m, sp32 + 0x18u, 0x039341aeull); // "TalkMouth"
                c->x[0] = x19;
                c->x[1] = sp + 0x10ull;
                c->x[2] = 0ull;
                c->x[3] = 7ull;
                c->x[4] = 0ull;
                t33_call(c, 0x017d1510ull, 0x017f9368ull);
                ret = 1u;
            } else {
                c->x[0] = x19;
                c->x[1] = 7ull;
                t33_call(c, 0x017d6900ull, 0x017f92d0ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    m_st64(m, sp32 + 0x10u, ss_vt);
                    m_st64(m, sp32 + 0x18u, 0x039341aeull); // "TalkMouth"
                    c->x[0] = x19;
                    c->x[1] = sp + 0x10ull;
                    c->x[2] = 0ull;
                    c->x[3] = 7ull;
                    c->x[4] = 0ull;
                    t33_call(c, 0x017d1510ull, 0x017f92fcull);
                }
                ret = 1u;
            }
        }
    } else {
        m_st64(m, sp32 + 0x10u, 0ull);
        m_st64(m, sp32 + 0x18u, 0ull);
        m_st64(m, sp32 + 0x20u, 0ull);
        m_st64(m, sp32 + 0x28u, 0ull);
        c->x[0] = x19;
        c->x[1] = 0xbull;
        c->x[2] = sp + 0x10ull;
        t33_call_hle(c, hle_game_017d4130, 0x017d4130ull, 0x017f925cull);

        if ((c->x[0] & 1ull) != 0ull) {
            uint64_t str_val = 0ull;
            uint64_t p28     = m_ld64(m, sp32 + 0x28u);
            if (p28 != 0ull) {
                c->x[0] = m_ld64(m, sp32 + 0x20u);
                c->x[1] = p28;
                c->x[2] = 0ull;
                t33_call(c, 0x02f29c70ull, 0x017f9274ull);
                str_val = c->x[0];
            }
            m_st64(m, sp32 + 0x00u, m_ld64(m, 0x042d0668u) + 0x10ull);
            m_st64(m, sp32 + 0x08u, str_val);
            c->x[0] = x19;
            c->x[1] = sp;
            c->x[2] = 0ull;
            c->x[3] = 7ull;
            c->x[4] = 0ull;
            t33_call(c, 0x017d4f50ull, 0x017f9398ull);
        } else {
            uint32_t st28 = m_ld32(m, (uint32_t)x20 + 0x28u);
            if (st28 == 0u) {
                c->x[0] = x19;
                c->x[1] = 0ull;
                c->x[2] = 7ull;
                t33_call(c, 0x017d1580ull, 0x017f9334ull);
            } else if (st28 == 1u) {
                c->x[0] = x19;
                c->x[1] = 7ull;
                t33_call(c, 0x017d6900ull, 0x017f93a8ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    c->x[0] = x19;
                    c->x[1] = 0ull;
                    c->x[2] = 7ull;
                    t33_call(c, 0x017d1580ull, 0x017f93bcull);
                    m_st32(m, (uint32_t)x20 + 0x28u, 0u);
                }
            }
        }
    }

    c->x[0]  = (uint64_t)ret;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 13. 0x0207ea20: p1 2/f actor ref checker (16 insns, COLD main_p4_012)
// ============================================================================
void hle_game_0207ea20(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x20      = c->x[0];
    uint64_t x19      = x20 + 0x288ull;

    c->x[0] = x19;
    t33_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x0207ea3cull);

    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0]  = m_ld64(m, (uint32_t)x20 + 0x48u);
        c->x[1]  = x19;
        c->x[30] = saved_lr;
        t33_tailcall(c, 0x011ef650ull);
        return;
    }
    c->x[30] = saved_lr;
}

// ============================================================================
// 14. 0x0207f900: p1 2/f rotated-AABB trigger check (78 insns, COLD main_p4_012)
// ============================================================================
void hle_game_0207f900(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x19     = c->x[0];
    if (m_ld8(m, (uint32_t)x19 + 0x380u) == 0u) return;

    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x50ull;
    c->sp             = sp;

    c->x[8] = sp + 8ull;
    t33_call(c, 0x01e712f0ull, 0x0207f930ull);

    c->x[0] = sp + 8ull;
    c->x[1] = 0ull;
    t33_call(c, 0x01e6f860ull, 0x0207f93cull);
    if (c->x[0] == 0ull) {
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    uint32_t p   = (uint32_t)c->x[0];
    float    cx  = m_ldf32(m, (uint32_t)x19 + 0x3acu);
    float    cy  = m_ldf32(m, (uint32_t)x19 + 0x3b0u);
    float    cz  = m_ldf32(m, (uint32_t)x19 + 0x3b4u);
    float    s10 = m_ldf32(m, p)      - cx;
    float    s11 = m_ldf32(m, p + 4u) - cy;
    float    s12 = m_ldf32(m, p + 8u) - cz;

    float s9 = (float)m_ld32(m, (uint32_t)x19 + 0x3b8u) * u32_to_f32(0xb0c90fdbu);
    float s8, s0;
#ifdef GAME_HOT_HLE_STANDALONE
    v_setf32_zero_hi(c, 0u, s9);
    t33_call(c, 0x0320e580ull, 0x0207f97cull);
    s8 = u32_to_f32(v_get_u32(c, 0u));

    v_setf32_zero_hi(c, 0u, s9);
    t33_call(c, 0x0320e590ull, 0x0207f988ull);
    s0 = u32_to_f32(v_get_u32(c, 0u));
#else
    s8 = sinf(s9);
    s0 = cosf(s9);
#endif

    float z0  = 0.0f;
    float rx  = m_ldf32(m, (uint32_t)x19 + 0x3acu) +
                ((s12 * (s8 + z0)) + ((s10 * s0) + (s11 * (s8 * z0))));
    // ARM64 `fcmp a, b; b.hi`: taken iff !(a <= b)
    if (!(m_ldf32(m, (uint32_t)x19 + 0x384u) <= rx) ||
        !(rx <= m_ldf32(m, (uint32_t)x19 + 0x38cu))) {
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    float rz = m_ldf32(m, (uint32_t)x19 + 0x3b4u) +
               ((s12 * s0) + ((s11 * (s0 * z0)) - (s10 * s8)));
    if (!(m_ldf32(m, (uint32_t)x19 + 0x388u) <= rz) ||
        !(rz <= m_ldf32(m, (uint32_t)x19 + 0x390u))) {
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    c->x[0] = x19;
    c->x[1] = sp + 8ull;
    t33_call(c, 0x02080080ull, 0x0207fa0cull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = x19;
        c->x[1] = sp + 8ull;
        t33_call(c, 0x0207ea10ull, 0x0207fa1cull);
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 12. 0x0207f8b0: p1 2/f trigger dispatcher (17 insns, COLD main_p4_012)
// ============================================================================
void hle_game_0207f8b0(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];

    if ((m_ld32(m, (uint32_t)x19 + 0x2a0u) | 2u) == 6u) {
        c->x[0] = x19;
        t33_call_hle(c, hle_game_0207ea20, 0x0207ea20ull, 0x0207f8dcull);
        c->x[0] = x19 + 0x298ull;
        t33_call(c, 0x014654e0ull, 0x0207f8e4ull);
    }

    c->x[0]  = x19;
    c->x[30] = saved_lr;
    t33_tailcall_hle(c, hle_game_0207f900, 0x0207f900ull);
}

// ============================================================================
// 18. 0x01110dd0: CameraActor::calcPhase2 name/mode parser (582 insns, COLD main_p0_015)
// ============================================================================
void hle_game_01110dd0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x150ull;
    c->sp             = sp;
    uint32_t sp32     = (uint32_t)sp;

    uint64_t self_va = c->x[0];
    uint64_t arg1_va = c->x[1];
    m_st64(m, sp32 + 8u, self_va);

    uint64_t x27_vt = m_ld64(m, 0x042d0670u);
    uint64_t x19_vt = x27_vt + 0x10ull;
    uint64_t x25_vt = m_ld64(m, 0x042d0680u);
    uint64_t x22_vt = x25_vt + 0x10ull;
    uint64_t x26_vt = m_ld64(m, 0x042d0668u);

    // Init FixedSafeString<32> #1 at [sp + 0xb0] ([x29, #-0x90])
    m_st64(m, sp32 + 0xb0u, x19_vt);
    m_st64(m, sp32 + 0xb8u, sp + 0xc4ull);
    m_st32(m, sp32 + 0xc0u, 0x20u);
    c->x[0] = sp + 0xb0ull;
    t33_call(c, 0x02990780ull, 0x01110e28ull);

    uint8_t nul_ch = m_ld8(m, m_ldp32(m, 0x042d0660u));
    m_st8(m, m_ldp32(m, sp32 + 0xb8u), nul_ch);
    m_st64(m, sp32 + 0xb0u, x22_vt);

    // Init FixedSafeString<32> #2 at [sp + 0x78]
    m_st64(m, sp32 + 0x78u, x19_vt);
    m_st64(m, sp32 + 0x80u, sp + 0x8cull);
    m_st32(m, sp32 + 0x88u, 0x20u);
    c->x[0] = sp + 0x78ull;
    t33_call(c, 0x02990780ull, 0x01110e64ull);

    m_st8(m, m_ldp32(m, sp32 + 0x80u), nul_ch);
    m_st64(m, sp32 + 0x78u, x22_vt);

    // TokenIterator at [sp + 0x58]
    m_st64(m, sp32 + 0x58u, arg1_va);
    m_st32(m, sp32 + 0x60u, 0u);
    m_st64(m, sp32 + 0x68u, x26_vt + 0x10ull);
    m_st64(m, sp32 + 0x70u, 0x039cac52ull); // ":"

    {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)arg1_va) + 0x18u);
        c->x[0]     = arg1_va;
        t33_call(c, fn, 0x01110ea0ull);
    }

    uint32_t len0 = t33_sead_strlen3(m, m_ldp32(m, (uint32_t)arg1_va + 8u), nul_ch);
    uint32_t w28  = len0 + 1u;
    if (w28 != 0u) {
        m_st64(m, sp32, sp + 0x68ull);
        c->x[0] = sp + 0x58ull;
        c->x[1] = sp + 0xb0ull;
        t33_call(c, 0x01117470ull, 0x01110f40ull);

        t33_cam_token_advance(c, sp, nul_ch, 0x01110f5cull, 0x01110fd4ull);

        if (!(m_ld32(m, sp32 + 0x60u) == w28 && m_ld64(m, sp32 + 0x58u) == arg1_va)) {
            c->x[0] = sp + 0x58ull;
            c->x[1] = sp + 0x78ull;
            t33_call(c, 0x01117470ull, 0x0111109cull);

            t33_cam_token_advance(c, sp, nul_ch, 0x011110b8ull, 0x01111130ull);
        }
    }

    // Compare token #1 ([sp + 0xb0]) against "Talk"
    uint64_t ss_vt = x26_vt + 0x10ull;
    m_st64(m, sp32 + 0x20u, ss_vt);
    m_st64(m, sp32 + 0x28u, 0x03979fadull); // "Talk"
    {
        uint64_t fn = m_ld64(m, m_ldp32(m, sp32 + 0xb0u) + 0x18u);
        c->x[0]     = sp + 0xb0ull;
        t33_call(c, fn, 0x011111dcull);
    }
    {
        uint64_t fn = m_ld64(m, m_ldp32(m, sp32 + 0xb0u) + 0x18u);
        c->x[0]     = sp + 0xb0ull;
        t33_call(c, fn, 0x011111ecull);
    }
    uint64_t s1_ptr = m_ld64(m, sp32 + 0xb8u);
    {
        uint64_t fn = m_ld64(m, m_ldp32(m, sp32 + 0x20u) + 0x18u);
        c->x[0]     = sp + 0x20ull;
        t33_call(c, fn, 0x01111204ull);
    }

    if (t33_sead_streq(m, s1_ptr, m_ld64(m, sp32 + 0x28u), nul_ch)) {
        // "Talk" branch (0x011112d4)
        m_st64(m, sp32 + 0x10u, ss_vt);
        m_st64(m, sp32 + 0x18u, 0x039d4e28ull);
        m_st64(m, sp32 + 0x20u, x19_vt);
        m_st64(m, sp32 + 0x28u, sp + 0x34ull);
        m_st32(m, sp32 + 0x30u, 0x20u);
        c->x[0] = sp + 0x20ull;
        t33_call(c, 0x02990780ull, 0x011112fcull);

        uint64_t dst20 = m_ld64(m, sp32 + 0x28u);
        m_st64(m, sp32 + 0x20u, m_ld64(m, 0x042d0678u) + 0x10ull);
        {
            uint64_t fn = m_ld64(m, m_ldp32(m, sp32 + 0x10u) + 0x18u);
            c->x[0]     = sp + 0x10ull;
            t33_call(c, fn, 0x01111320ull);
        }
        uint64_t src21 = m_ld64(m, sp32 + 0x18u);
        if (dst20 != src21) {
            uint64_t fn = m_ld64(m, m_ldp32(m, sp32 + 0x10u) + 0x18u);
            c->x[0]     = sp + 0x10ull;
            t33_call(c, fn, 0x0111133cull);
            uint32_t l = t33_sead_strlen3(m, m_ldp32(m, sp32 + 0x18u), nul_ch);
            t33_sead_copy(c, dst20, src21, l, m_ld32(m, sp32 + 0x30u), nul_ch, 0x01111420ull);
        }
        m_st64(m, sp32 + 0x20u, x22_vt);

        // Compare token #2 ([sp + 0x78]) against "AmiiboCall"
        {
            uint64_t fn = m_ld64(m, m_ldp32(m, sp32 + 0x78u) + 0x18u);
            c->x[0]     = sp + 0x78ull;
            t33_call(c, fn, 0x0111143cull);
        }
        {
            uint64_t fn = m_ld64(m, m_ldp32(m, sp32 + 0x78u) + 0x18u);
            c->x[0]     = sp + 0x78ull;
            t33_call(c, fn, 0x0111144cull);
        }

        uint32_t w20_id;
        uint8_t  w19_flag;
        if (t33_sead_streq(m, m_ld64(m, sp32 + 0x80u), 0x0394aecfull, nul_ch)) {
            uint64_t mgr = m_ld64(m, m_ldp32(m, 0x042d0de0u));
            c->x[0]      = mgr;
            c->x[1]      = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d6168u));
            c->x[2]      = m_ld64(m, m_ldp32(m, (uint32_t)mgr + 0x1c0u) + 8u);
            t33_call(c, 0x0104aa60ull, 0x011114d8ull);
            w20_id = (uint32_t)c->x[0];

            uint64_t dst21 = m_ld64(m, sp32 + 0x28u);
            if (dst21 != 0x039af96eull) {
                uint32_t l = t33_sead_strlen2(m, 0x039af96eu, nul_ch);
                t33_sead_copy(c, dst21, 0x039af96eull, l, m_ld32(m, sp32 + 0x30u), nul_ch, 0x0111156cull);
            }
            w19_flag = 1u;
        } else {
            c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3e18u));
            c->x[1] = sp + 0x78ull;
            c->x[2] = m_ld64(m, 0x042d1c88u);
            c->x[3] = 1ull;
            t33_call(c, 0x01c9c920ull, 0x011114a8ull);
            w20_id   = (uint32_t)c->x[0];
            w19_flag = 0u;
        }

        c->x[8] = sp + 0x10ull;
        t33_call(c, 0x01e712f0ull, 0x0111157cull);
        c->x[0] = sp + 0x10ull;
        t33_call(c, 0x01e6f120ull, 0x01111584ull);
        uint32_t pl_id = (uint32_t)c->x[0];

        if (w20_id == 0u || pl_id == 0u) {
            c->x[0]  = 0ull;
            c->sp    = saved_sp;
            c->x[30] = saved_lr;
            return;
        }

        uint64_t self2 = m_ld64(m, sp32 + 8u);
        c->x[0]        = self2;
        c->x[1]        = (uint64_t)pl_id;
        c->x[2]        = (uint64_t)w20_id;
        c->x[3]        = 0ull;
        t33_call(c, 0x01117740ull, 0x011115b0ull);

        m_st8(m, (uint32_t)self2 + 0x1de92u, w19_flag);
        if (w19_flag != 0u) {
            uint64_t dst_str = m_ld64(m, (uint32_t)self2 + 0x1deb0u);
            {
                uint64_t fn = m_ld64(m, m_ldp32(m, sp32 + 0x20u) + 0x18u);
                c->x[0]     = sp + 0x20ull;
                t33_call(c, fn, 0x011115dcull);
            }
            uint64_t src_str = m_ld64(m, sp32 + 0x28u);
            if (dst_str != src_str) {
                uint64_t fn = m_ld64(m, m_ldp32(m, sp32 + 0x20u) + 0x18u);
                c->x[0]     = sp + 0x20ull;
                t33_call(c, fn, 0x011115f8ull);
                uint32_t l   = t33_sead_strlen3(m, m_ldp32(m, sp32 + 0x28u), nul_ch);
                uint32_t cap = m_ld32(m, m_ldp32(m, sp32 + 8u) + 0x1deb8u);
                t33_sead_copy(c, dst_str, src_str, l, cap, nul_ch, 0x011116c0ull);
            }
        }
        c->x[0]  = 1ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    // Not "Talk": compare token #1 against "Normal" (0x01111270)
    {
        uint64_t fn = m_ld64(m, m_ldp32(m, sp32 + 0xb0u) + 0x18u);
        c->x[0]     = sp + 0xb0ull;
        t33_call(c, fn, 0x01111280ull);
    }
    {
        uint64_t fn = m_ld64(m, m_ldp32(m, sp32 + 0xb0u) + 0x18u);
        c->x[0]     = sp + 0xb0ull;
        t33_call(c, fn, 0x01111290ull);
    }
    uint64_t self3 = m_ld64(m, sp32 + 8u);
    if (t33_sead_streq(m, m_ld64(m, sp32 + 0xb8u), 0x039d01d3ull, nul_ch) &&
        m_ld32(m, (uint32_t)self3 + 0x408u) == 0u) {
        {
            uint64_t fn = m_ld64(m, m_ldp32(m, sp32 + 0x78u) + 0x18u);
            c->x[0]     = sp + 0x78ull;
            t33_call(c, fn, 0x0111139cull);
        }
        {
            uint64_t fn = m_ld64(m, m_ldp32(m, sp32 + 0x78u) + 0x18u);
            c->x[0]     = sp + 0x78ull;
            t33_call(c, fn, 0x011113acull);
        }
        if (t33_sead_streq(m, m_ld64(m, sp32 + 0x80u), 0x0394624full, nul_ch)) {
            m_st64(m, sp32 + 0x20u, ss_vt);
            m_st64(m, sp32 + 0x28u, 0x039d048bull); // "cBirdView"
            m_st64(m, sp32 + 0x10u, ss_vt);
            m_st64(m, sp32 + 0x18u, 0x03929863ull); // "cDefault"
            c->x[0] = self3;
            c->x[1] = sp + 0x20ull;
            c->x[2] = sp + 0x10ull;
            c->x[3] = m_ld64(m, 0x042d1c88u);
            c->x[4] = 0ull;
            c->x[5] = 0ull;
            c->x[6] = 0ull;
            t33_call(c, 0x011116f0ull, 0x01111680ull);
            c->x[0]  = 1ull;
            c->sp    = saved_sp;
            c->x[30] = saved_lr;
            return;
        }
    }

    c->x[0]  = 0ull;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// Exported acnh_perf_hooks `orig` A: 0x0166b970 (FieldUnitModelMgr::calc, 381 insns)
// NOT registered in table! Coordinator wires acnh_perf_hooks.c to call directly.
// ============================================================================
void hle_game_0166b970(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0xc0ull;
    c->sp             = sp;
    uint32_t sp32     = (uint32_t)sp;

    uint64_t x19 = c->x[0];
    c->x[0]      = x19 + 0x678ull;
    t33_call(c, 0x029eeaf0ull, 0x0166b99cull);

    uint8_t  old521 = m_ld8(m, (uint32_t)x19 + 0x521u);
    m_st8(m, (uint32_t)x19 + 0x521u, (old521 == 0u) ? 1u : 0u);
    uint32_t w21 = (old521 == 0u) ? (uint32_t)m_ld16(m, (uint32_t)x19 + 0x522u) : 0u;
    uint32_t w22 = m_ld32(m, (uint32_t)x19 + 0x518u);
    uint64_t x20 = x19 + 0x4e8ull;
    {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0x4e8u) + 0x20u);
        c->x[0]     = x20;
        t33_call(c, fn, 0x0166b9ccull);
    }
    w22 = w22 + (uint32_t)c->x[0] - 1u;
    {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0x4e8u) + 0x20u);
        c->x[0]     = x20;
        t33_call(c, fn, 0x0166b9e4ull);
    }
    uint32_t align = (uint32_t)c->x[0];
    uint32_t w20   = (w22 & (0u - align)) * w21 + m_ld32(m, (uint32_t)x19 + 0x500u);
    uint64_t p508  = m_ld64(m, (uint32_t)x19 + 0x508u);
    if (p508 != 0ull) {
        uint64_t fn = m_ld64(m, m_ldp32(m, 0x042e7060u));
        c->x[0]     = p508;
        t33_call(c, fn, 0x0166ba0cull);
        p508 = c->x[0];
    }
    m_st64(m, (uint32_t)x19 + 0x4f8u, p508 + (uint64_t)w20);

    uint64_t p8_8 = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 8u) + 8u);
    if (p8_8 != 0ull) {
#ifndef GAME_HOT_HLE_STANDALONE
        uint32_t s158 = t33_param_ptr(c, p8_8 + 0x158ull, 0x0166ba30ull);
#else
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)p8_8 + 0x158u) + 0xf0u);
        c->x[0]     = p8_8 + 0x158ull;
        t33_call(c, fn, 0x0166ba30ull);
        uint32_t s158 = (uint32_t)c->x[0];
#endif
        if (m_ld8(m, s158) != 0u) {
            m_st32(m, (uint32_t)x19 + 0x9f0u, 0u);
            uint64_t mgr = m_ld64(m, m_ldp32(m, 0x042d3d68u));
            if (mgr != 0ull) {
                c->x[0] = mgr; c->x[1] = 0ull;
                t33_call(c, 0x010c29b0ull, 0x0166ba58ull);
                c->x[0] = mgr; c->x[1] = x19 + 0x990ull;
                t33_call(c, 0x010c2a10ull, 0x0166ba64ull);
                c->x[0] = mgr; c->x[1] = x19 + 0x9b0ull;
                t33_call(c, 0x010c2a10ull, 0x0166ba70ull);
                c->x[0] = mgr; c->x[1] = x19 + 0x9d0ull;
                t33_call(c, 0x010c2a10ull, 0x0166ba7cull);
                c->x[0] = mgr;
                t33_call(c, 0x010c2a90ull, 0x0166ba84ull);
            }
            m_st32(m, (uint32_t)x19 + 0x4e0u, 0u);
            m_st32(m, (uint32_t)x19 + 0x1994u, 0u);
        }
    }

    uint32_t x23  = m_ldp32(m, 0x042d0780u);
    uint64_t x0_g = m_ld64(m, x23);
    uint64_t x8_70 = m_ld64(m, (uint32_t)x0_g + 0x70u);
    if (m_ld8(m, (uint32_t)x8_70 + 0xc8u) == 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
        // Wave Q13: Split-gate ONLY the RiverFlowSakura/RiverFlowMist & grass fog height
        // (+0x68c/+0x690) calculation block (lines 1522-1645), keeping UBO parity/cursor resets
        // (1457-1516) and tree-wave/wind UBO scroll (1648-1810) strictly 100% 30 Hz (ZERO flicker!).
        // On steady-state dense Island (gov >= 3, warmup == 0 via dense_island_active, same obj
        // already ran once, !cam_cut), run at 6 Hz (every 5th frame) OR immediately whenever the
        // player moves > 10.0u (1 tile) or cam-cut/scene change occurs!
        static uint32_t s_pg_last_obj   = 0u;
        static uint32_t s_pg_last_frame = 0u;
        static uint32_t s_pg_last_epoch = 0xffffffffu;
        static float    s_pg_last_px    = 0.0f;
        static float    s_pg_last_py    = 0.0f;
        static float    s_pg_last_pz    = 0.0f;
        static uint8_t  s_pg_has_run    = 0u;

        uint32_t obj32     = (uint32_t)x19;
        uint32_t cur_frame = acnh_perf_get_frame_count32();
        uint32_t cur_epoch = acnh_perf_get_scene_epoch();
        float    cur_px = 0.0f, cur_py = 0.0f, cur_pz = 0.0f;
        int      pos_ok = 0;
        {
            uint32_t wc = m_ldp32(m, (uint32_t)x0_g + 0x78u);
            if (wc >= (uint32_t)GUEST_LO && wc + 0x60u <= (uint32_t)GUEST_HI) {
                cur_px = m_ldf32(m, wc + 0x50u);
                cur_py = m_ldf32(m, wc + 0x54u);
                float z_raw = m_ldf32(m, wc + 0x58u);
                float z_off = (m_ldf32(m, wc + 0x3cu) != 0.0f) ? m_ldf32(m, wc + 0x38u) : 0.0f;
                cur_pz = z_raw - z_off;
                if (isfinite(cur_px) && isfinite(cur_py) && isfinite(cur_pz)) {
                    pos_ok = 1;
                }
            }
        }
        int run_river_fog = 1;
        if (s_pg_has_run != 0u &&
            obj32 == s_pg_last_obj &&
            cur_epoch == s_pg_last_epoch &&
            acnh_perf_dense_island_active() &&
            (acnh_perf_cpu_gov_level() >= 3u || acnh_perf_prop_gov_level() >= 3u) &&
            !acnh_perf_is_cam_cut_cooldown() &&
            cur_frame != 0u &&
            (cur_frame - s_pg_last_frame) < 5u &&
            pos_ok) {
            float dx = cur_px - s_pg_last_px;
            float dy = cur_py - s_pg_last_py;
            float dz = cur_pz - s_pg_last_pz;
            float d2 = (dx * dx + dy * dy) + (dz * dz);
            if (isfinite(d2) && d2 <= 100.0f) { // <= 10.0u (1 tile)
                run_river_fog = 0;
            }
        }
        if (run_river_fog)
#endif
        {
        uint8_t w21_f = m_ld8(m, (uint32_t)x8_70 + 0xcfu);
        c->x[0]       = sp + 0x50ull;
        c->x[1]       = m_ld64(m, 0x042d1d68u);
        c->x[2]       = 0ull;
        t33_call_hle(c, hle_game_0103fe00, 0x0103fe00ull, 0x0166babcull);

        uint64_t act = m_ld64(m, sp32 + 0x50u);
        if (act != 0ull) {
            t33_init_rtti_guard(c, 0x042d1d70u, m_ld64(m, 0x042d1620u) + 0x10ull,
                                0x042d1d78u, 0x0166bf38ull, 0x0166bf60ull);
            uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)act) + 0x20u);
            c->x[0]     = act;
            c->x[1]     = m_ld64(m, 0x042d1d78u);
            t33_call(c, fn, 0x0166baecull);
            if ((c->x[0] & 1ull) == 0ull) {
                m_st8(m, sp32 + 0x5au, 0u);
            }
        }

        c->x[0] = m_ld64(m, m_ldp32(m, 0x042d1ba8u));
        c->x[1] = 0ull;
        t33_call(c, 0x01565070ull, 0x0166bb08ull);

        if (m_ld8(m, sp32 + 0x5au) != 0u && c->x[0] != 0ull && m_ld64(m, sp32 + 0x50u) != 0ull) {
            c->x[0] = c->x[0] + 0x10ull;
            t33_call(c, 0x0152c270ull, 0x0166bb24ull);

            uint32_t wc = m_ldp32(m, m_ldp32(m, x23) + 0x78u);
            m_st64(m, sp32 + 0x18u, m_ld64(m, wc + 0x50u));
            m_st32(m, sp32 + 0x20u, m_ld32(m, wc + 0x58u));
            c->x[0] = sp + 0x18ull;
            t33_call_hle(c, hle_game_0173cbd0, 0x0173cbd0ull, 0x0166bb44ull);

            m_st32(m, sp32 + 0x40u, v_get_u32(c, 0u));
            m_st32(m, sp32 + 0x44u, v_get_u32(c, 1u));
            m_st32(m, sp32 + 0x48u, v_get_u32(c, 2u));

            c->x[0] = m_ld64(m, sp32 + 0x50u);
            t33_call(c, 0x01133c80ull, 0x0166bb54ull);
            uint64_t x20_ctx = c->x[0];

            c->x[0] = sp + 0x18ull;
            c->x[1] = sp + 0x40ull;
            c->x[2] = 0x24ull;
            c->x[3] = 0xcull;
            t33_call(c, 0x0152bd40ull, 0x0166bb6cull);

            m_st64(m, sp32 + 0x08u, m_ld64(m, 0x042d1598u) + 0x10ull);
            m_st64(m, sp32 + 0x10u, 0xfffffffe00000000ull);
            c->x[0] = sp + 0x18ull;
            c->x[1] = sp + 8ull;
            t33_call(c, 0x0152c400ull, 0x0166bb8cull);

            c->x[0] = x19 + 0x19a0ull;
            c->x[1] = sp + 0x18ull;
            t33_call(c, 0x0156bed0ull, 0x0166bb9cull);

            c->x[0] = sp + 0x18ull;
            t33_call(c, 0x0152c0e0ull, 0x0166bba4ull);

            t33_call(c, 0x0152b420ull, 0x0166bba8ull);
            float s8_val = u32_to_f32(v_get_u32(c, 0u));

            c->x[0] = sp + 0x40ull;
            t33_call(c, 0x0173cd10ull, 0x0166bbb4ull);
            float s9_val = u32_to_f32(v_get_u32(c, 2u));

            c->x[0] = m_ld64(m, x23);
            c->x[1] = 0ull;
            t33_call(c, 0x01795ae0ull, 0x0166bbc4ull);
            if (c->x[0] != 0ull) {
                uint32_t env_p = (uint32_t)c->x[0];
                float    v     = (s8_val * 4.0f) + s9_val;
                m_stf32(m, env_p + 0x68cu, v);
                m_stf32(m, env_p + 0x690u, v + (-6.0f));
            }

            if (w21_f == 0u) {
                uint32_t x22_w  = m_ldp32(m, 0x042d1a38u);
                uint64_t x21_w  = m_ld64(m, x22_w);
                c->x[0]         = m_ld64(m, m_ldp32(m, 0x042d1cd0u));
                t33_call(c, 0x011fd800ull, 0x0166bc04ull);
                m_st64(m, sp32 + 0x18u, c->x[0]);

                c->x[0] = x21_w;
                c->x[1] = sp + 0x18ull;
                t33_call(c, 0x01203820ull, 0x0166bc14ull);
                uint32_t s8_sak_u = v_get_u32(c, 0u);
                float    s8_sak   = u32_to_f32(s8_sak_u);

                c->x[0] = m_ld64(m, x22_w);
                t33_call(c, 0x01206a30ull, 0x0166bc20ull);
                uint32_t s0_mist_u = v_get_u32(c, 0u);
                float    s0_mist   = u32_to_f32(s0_mist_u);

                if (s8_sak > 0.0f) {
                    v_set_u32_zero_hi(c, 0u, s8_sak_u);
                    m_st64(m, sp32 + 0x18u, m_ld64(m, 0x042d0668u) + 0x10ull);
                    m_st64(m, sp32 + 0x20u, 0x0395aba0ull); // "RiverFlowSakura"
                    c->x[0] = x19;
                    c->x[1] = x20_ctx;
                    c->x[2] = sp + 0x18ull;
                    t33_call(c, 0x0166bf70ull, 0x0166bc54ull);
                } else if (s0_mist > 0.0f) {
                    v_set_u32_zero_hi(c, 0u, s0_mist_u);
                    m_st64(m, sp32 + 0x18u, m_ld64(m, 0x042d0668u) + 0x10ull);
                    m_st64(m, sp32 + 0x20u, 0x03964ec4ull); // "RiverFlowMist"
                    c->x[0] = x19;
                    c->x[1] = x20_ctx;
                    c->x[2] = sp + 0x18ull;
                    t33_call(c, 0x0166bf70ull, 0x0166bc88ull);
                } else {
                    c->x[0] = x19;
                    c->x[1] = x20_ctx;
                    t33_call(c, 0x0166c110ull, 0x0166bc98ull);
                }
            }
        }

#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = sp + 0x50ull;
        t33_call(c, 0x01040040ull, 0x0166bca0ull);
#endif
        x0_g = m_ld64(m, x23);
#ifndef GAME_HOT_HLE_STANDALONE
        s_pg_last_obj   = obj32;
        s_pg_last_frame = cur_frame;
        s_pg_last_epoch = cur_epoch;
        if (pos_ok) {
            s_pg_last_px = cur_px;
            s_pg_last_py = cur_py;
            s_pg_last_pz = cur_pz;
        }
        s_pg_has_run = 1u;
#endif
        }
    }

    uint64_t x24 = m_ld64(m, (uint32_t)x19 + 0x40u);
    c->x[0]      = x0_g;
    c->x[1]      = 0ull;
    t33_call(c, 0x01795ae0ull, 0x0166bcb0ull);
    uint64_t dst = c->x[0];

    if (x24 != 0ull && dst != 0ull) {
        uint32_t d32 = (uint32_t)dst;
#ifndef GAME_HOT_HLE_STANDALONE
        // Wave Q12: Inline all 18 agl::utl::Parameter<T>::ptr() (vt[+0xf0] -> param + 0x24)
        // calls via t33_param_ptr (verified 2-insn `add x0, x0, #0x24; ret` stubs from NSO;
        // any non-standard override falls back cleanly to t33_call!).
        // 0x2d8 -> temp [sp+0x18] -> [dst+0x504..0x513]
        {
            uint32_t s = t33_param_ptr(c, x24 + 0x2d8ull, 0x0166bcccull);
            m_st64(m, sp32 + 0x18u, m_ld64(m, s));
            m_st64(m, sp32 + 0x20u, m_ld64(m, s + 8u));
        }
        // 0x158 -> [dst+0x4f4..0x503]
        {
            uint32_t s = t33_param_ptr(c, x24 + 0x158ull, 0x0166bce4ull);
            m_st64(m, d32 + 0x4fcu, m_ld64(m, s + 8u));
            m_st64(m, d32 + 0x4f4u, m_ld64(m, s));
        }
        // 0x198 -> [dst+0x61c..0x62b]
        {
            uint32_t s = t33_param_ptr(c, x24 + 0x198ull, 0x0166bd08ull);
            m_st64(m, d32 + 0x624u, m_ld64(m, s + 8u));
            m_st64(m, d32 + 0x61cu, m_ld64(m, s));
        }
        m_st64(m, d32 + 0x50cu, m_ld64(m, sp32 + 0x20u));
        m_st64(m, d32 + 0x504u, m_ld64(m, sp32 + 0x18u));

        // 0x318 -> [dst+0x540..0x54f]
        {
            uint32_t s = t33_param_ptr(c, x24 + 0x318ull, 0x0166bd40ull);
            m_st32(m, d32 + 0x540u, m_ld32(m, s));
            m_st32(m, d32 + 0x544u, m_ld32(m, s + 4u));
            m_st32(m, d32 + 0x548u, m_ld32(m, s + 8u));
            m_st32(m, d32 + 0x54cu, m_ld32(m, s + 0xcu));
        }
        // 0x358 -> [dst+0x550..0x55f]
        {
            uint32_t s = t33_param_ptr(c, x24 + 0x358ull, 0x0166bd70ull);
            m_st32(m, d32 + 0x550u, m_ld32(m, s));
            m_st32(m, d32 + 0x554u, m_ld32(m, s + 4u));
            m_st32(m, d32 + 0x558u, m_ld32(m, s + 8u));
            m_st32(m, d32 + 0x55cu, m_ld32(m, s + 0xcu));
        }
        // 0x508 -> [dst+0x684..0x68b]
        {
            uint32_t s = t33_param_ptr(c, x24 + 0x508ull, 0x0166bda0ull);
            m_st32(m, d32 + 0x684u, m_ld32(m, s));
            m_st32(m, d32 + 0x688u, m_ld32(m, s + 4u));
        }
        // 0x398 -> [dst+0x6b4..0x6bb]
        {
            uint32_t s = t33_param_ptr(c, x24 + 0x398ull, 0x0166bdc0ull);
            m_st32(m, d32 + 0x6b4u, m_ld32(m, s));
            m_st32(m, d32 + 0x6b8u, m_ld32(m, s + 4u));
        }

        // Period product: [0x3d0] * [0x400] * [0x430]
        uint32_t p0 = m_ld32(m, t33_param_ptr(c, x24 + 0x3d0ull, 0x0166bde4ull));
        uint32_t p1 = m_ld32(m, t33_param_ptr(c, x24 + 0x400ull, 0x0166bdfcull));
        uint32_t p2 = m_ld32(m, t33_param_ptr(c, x24 + 0x430ull, 0x0166be18ull));
        uint32_t frame_num = m_ld32(m, m_ldp32(m, x23) + 0x140u);
        uint32_t period    = (p1 * p0) * p2;
        uint32_t quot      = (period != 0u) ? (frame_num / period) : 0u;
        float    s8_t      = (float)(frame_num - quot * period);

        // Layer 0 UV scroll: 0x3d0 + 0x460 -> [dst+0x66c..0x673]
        {
            float    ratio = s8_t / (float)m_ld32(m, t33_param_ptr(c, x24 + 0x3d0ull, 0x0166be44ull));
            uint32_t sp_v  = t33_param_ptr(c, x24 + 0x460ull, 0x0166be60ull);
            float    vx    = ratio * (float)(int32_t)m_ld32(m, sp_v);
            float    vy    = ratio * (float)(int32_t)m_ld32(m, sp_v + 4u);
            m_stf32(m, d32 + 0x670u, vy);
            m_stf32(m, d32 + 0x66cu, vx);
        }
        // Layer 1 UV scroll: 0x400 + 0x498 -> [dst+0x674..0x67b]
        {
            float    ratio = s8_t / (float)m_ld32(m, t33_param_ptr(c, x24 + 0x400ull, 0x0166be8cull));
            uint32_t sp_v  = t33_param_ptr(c, x24 + 0x498ull, 0x0166bea8ull);
            float    vx    = ratio * (float)(int32_t)m_ld32(m, sp_v);
            float    vy    = ratio * (float)(int32_t)m_ld32(m, sp_v + 4u);
            m_stf32(m, d32 + 0x678u, vy);
            m_stf32(m, d32 + 0x674u, vx);
        }
        // Layer 2 UV scroll: 0x430 + 0x4d0 -> [dst+0x67c..0x683]
        {
            float    ratio = s8_t / (float)m_ld32(m, t33_param_ptr(c, x24 + 0x430ull, 0x0166bed4ull));
            uint32_t sp_v  = t33_param_ptr(c, x24 + 0x4d0ull, 0x0166bef0ull);
            float    vx    = ratio * (float)(int32_t)m_ld32(m, sp_v);
            float    vy    = ratio * (float)(int32_t)m_ld32(m, sp_v + 4u);
            m_stf32(m, d32 + 0x680u, vy);
            m_stf32(m, d32 + 0x67cu, vx);
        }
#else
        uint32_t p24 = (uint32_t)x24;

        // 0x2d8 -> temp [sp+0x18] -> [dst+0x504..0x513]
        {
            uint64_t fn = m_ld64(m, m_ldp32(m, p24 + 0x2d8u) + 0xf0u);
            c->x[0]     = x24 + 0x2d8ull;
            t33_call(c, fn, 0x0166bcccull);
            m_st64(m, sp32 + 0x18u, m_ld64(m, (uint32_t)c->x[0]));
            m_st64(m, sp32 + 0x20u, m_ld64(m, (uint32_t)c->x[0] + 8u));
        }
        // 0x158 -> [dst+0x4f4..0x503]
        {
            uint64_t fn = m_ld64(m, m_ldp32(m, p24 + 0x158u) + 0xf0u);
            c->x[0]     = x24 + 0x158ull;
            t33_call(c, fn, 0x0166bce4ull);
            m_st64(m, d32 + 0x4fcu, m_ld64(m, (uint32_t)c->x[0] + 8u));
            m_st64(m, d32 + 0x4f4u, m_ld64(m, (uint32_t)c->x[0]));
        }
        // 0x198 -> [dst+0x61c..0x62b]
        {
            uint64_t fn = m_ld64(m, m_ldp32(m, p24 + 0x198u) + 0xf0u);
            c->x[0]     = x24 + 0x198ull;
            t33_call(c, fn, 0x0166bd08ull);
            m_st64(m, d32 + 0x624u, m_ld64(m, (uint32_t)c->x[0] + 8u));
            m_st64(m, d32 + 0x61cu, m_ld64(m, (uint32_t)c->x[0]));
        }
        m_st64(m, d32 + 0x50cu, m_ld64(m, sp32 + 0x20u));
        m_st64(m, d32 + 0x504u, m_ld64(m, sp32 + 0x18u));

        // 0x318 -> [dst+0x540..0x54f]
        {
            uint64_t fn = m_ld64(m, m_ldp32(m, p24 + 0x318u) + 0xf0u);
            c->x[0]     = x24 + 0x318ull;
            t33_call(c, fn, 0x0166bd40ull);
            uint32_t s  = (uint32_t)c->x[0];
            m_st32(m, d32 + 0x540u, m_ld32(m, s));
            m_st32(m, d32 + 0x544u, m_ld32(m, s + 4u));
            m_st32(m, d32 + 0x548u, m_ld32(m, s + 8u));
            m_st32(m, d32 + 0x54cu, m_ld32(m, s + 0xcu));
        }
        // 0x358 -> [dst+0x550..0x55f]
        {
            uint64_t fn = m_ld64(m, m_ldp32(m, p24 + 0x358u) + 0xf0u);
            c->x[0]     = x24 + 0x358ull;
            t33_call(c, fn, 0x0166bd70ull);
            uint32_t s  = (uint32_t)c->x[0];
            m_st32(m, d32 + 0x550u, m_ld32(m, s));
            m_st32(m, d32 + 0x554u, m_ld32(m, s + 4u));
            m_st32(m, d32 + 0x558u, m_ld32(m, s + 8u));
            m_st32(m, d32 + 0x55cu, m_ld32(m, s + 0xcu));
        }
        // 0x508 -> [dst+0x684..0x68b]
        {
            uint64_t fn = m_ld64(m, m_ldp32(m, p24 + 0x508u) + 0xf0u);
            c->x[0]     = x24 + 0x508ull;
            t33_call(c, fn, 0x0166bda0ull);
            uint32_t s  = (uint32_t)c->x[0];
            m_st32(m, d32 + 0x684u, m_ld32(m, s));
            m_st32(m, d32 + 0x688u, m_ld32(m, s + 4u));
        }
        // 0x398 -> [dst+0x6b4..0x6bb]
        {
            uint64_t fn = m_ld64(m, m_ldp32(m, p24 + 0x398u) + 0xf0u);
            c->x[0]     = x24 + 0x398ull;
            t33_call(c, fn, 0x0166bdc0ull);
            uint32_t s  = (uint32_t)c->x[0];
            m_st32(m, d32 + 0x6b4u, m_ld32(m, s));
            m_st32(m, d32 + 0x6b8u, m_ld32(m, s + 4u));
        }

        // Period product: [0x3d0] * [0x400] * [0x430]
        uint32_t p0, p1, p2;
        {
            uint64_t fn = m_ld64(m, m_ldp32(m, p24 + 0x3d0u) + 0xf0u);
            c->x[0]     = x24 + 0x3d0ull;
            t33_call(c, fn, 0x0166bde4ull);
            p0 = m_ld32(m, (uint32_t)c->x[0]);
        }
        {
            uint64_t fn = m_ld64(m, m_ldp32(m, p24 + 0x400u) + 0xf0u);
            c->x[0]     = x24 + 0x400ull;
            t33_call(c, fn, 0x0166bdfcull);
            p1 = m_ld32(m, (uint32_t)c->x[0]);
        }
        {
            uint64_t fn = m_ld64(m, m_ldp32(m, p24 + 0x430u) + 0xf0u);
            c->x[0]     = x24 + 0x430ull;
            t33_call(c, fn, 0x0166be18ull);
            p2 = m_ld32(m, (uint32_t)c->x[0]);
        }
        uint32_t frame_num = m_ld32(m, m_ldp32(m, x23) + 0x140u);
        uint32_t period    = (p1 * p0) * p2;
        uint32_t quot      = (period != 0u) ? (frame_num / period) : 0u;
        float    s8_t      = (float)(frame_num - quot * period);

        // Layer 0 UV scroll: 0x3d0 + 0x460 -> [dst+0x66c..0x673]
        {
            uint64_t fn = m_ld64(m, m_ldp32(m, p24 + 0x3d0u) + 0xf0u);
            c->x[0]     = x24 + 0x3d0ull;
            t33_call(c, fn, 0x0166be44ull);
            float ratio = s8_t / (float)m_ld32(m, (uint32_t)c->x[0]);

            fn      = m_ld64(m, m_ldp32(m, p24 + 0x460u) + 0xf0u);
            c->x[0] = x24 + 0x460ull;
            t33_call(c, fn, 0x0166be60ull);
            uint32_t sp_v = (uint32_t)c->x[0];
            float    vx   = ratio * (float)(int32_t)m_ld32(m, sp_v);
            float    vy   = ratio * (float)(int32_t)m_ld32(m, sp_v + 4u);
            m_stf32(m, d32 + 0x670u, vy);
            m_stf32(m, d32 + 0x66cu, vx);
        }
        // Layer 1 UV scroll: 0x400 + 0x498 -> [dst+0x674..0x67b]
        {
            uint64_t fn = m_ld64(m, m_ldp32(m, p24 + 0x400u) + 0xf0u);
            c->x[0]     = x24 + 0x400ull;
            t33_call(c, fn, 0x0166be8cull);
            float ratio = s8_t / (float)m_ld32(m, (uint32_t)c->x[0]);

            fn      = m_ld64(m, m_ldp32(m, p24 + 0x498u) + 0xf0u);
            c->x[0] = x24 + 0x498ull;
            t33_call(c, fn, 0x0166bea8ull);
            uint32_t sp_v = (uint32_t)c->x[0];
            float    vx   = ratio * (float)(int32_t)m_ld32(m, sp_v);
            float    vy   = ratio * (float)(int32_t)m_ld32(m, sp_v + 4u);
            m_stf32(m, d32 + 0x678u, vy);
            m_stf32(m, d32 + 0x674u, vx);
        }
        // Layer 2 UV scroll: 0x430 + 0x4d0 -> [dst+0x67c..0x683]
        {
            uint64_t fn = m_ld64(m, m_ldp32(m, p24 + 0x430u) + 0xf0u);
            c->x[0]     = x24 + 0x430ull;
            t33_call(c, fn, 0x0166bed4ull);
            float ratio = s8_t / (float)m_ld32(m, (uint32_t)c->x[0]);

            fn      = m_ld64(m, m_ldp32(m, p24 + 0x4d0u) + 0xf0u);
            c->x[0] = x24 + 0x4d0ull;
            t33_call(c, fn, 0x0166bef0ull);
            uint32_t sp_v = (uint32_t)c->x[0];
            float    vx   = ratio * (float)(int32_t)m_ld32(m, sp_v);
            float    vy   = ratio * (float)(int32_t)m_ld32(m, sp_v + 4u);
            m_stf32(m, d32 + 0x680u, vy);
            m_stf32(m, d32 + 0x67cu, vx);
        }
#endif
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

#ifndef GAME_HOT_HLE_STANDALONE
// Wave W-E #3: 0-ULP inline helpers for tiny culling leaves called inside hle_game_01044e20.
// Exact ARM64 0x01795640(mgr, idx): return p58 ? (p58 + 0x138 + ((idx < 6) ? idx * 0x238 : 0)) : 0
static inline uint64_t t33_inline_01795640(const uint8_t *m, uint32_t mgr, uint32_t idx) {
    uint64_t p58 = m_ld64(m, mgr + 0x58u);
    if (p58 == 0ull) return 0ull;
    uint64_t base = p58 + 0x138ull;
    return (idx < 6u) ? (base + (uint64_t)idx * 0x238ull) : base;
}

// Exact ARM64 0x017956e0 -> 0x0175c4c0: 3D AABB containment test (ordered <= including NaN)
static inline uint32_t t33_inline_017956e0(const uint8_t *m, uint32_t mgr,
                                           uint32_t idx, uint32_t pos_va) {
    uint32_t p58 = m_ldp32(m, mgr + 0x58u);
    if (!p58) return 1u;
    uint32_t slot = (idx < 6u) ? (p58 + 0xea8u + (idx << 3)) : (p58 + 0xea8u);
    uint32_t box  = m_ldp32(m, slot);
    if (!box) return 1u;
    float px = m_ldf32(m, pos_va + 0x0u);
    if (!(m_ldf32(m, box + 0x00u) <= px)) return 0u;
    if (!(px <= m_ldf32(m, box + 0x0cu))) return 0u;
    float py = m_ldf32(m, pos_va + 0x4u);
    if (!(m_ldf32(m, box + 0x04u) <= py)) return 0u;
    if (!(py <= m_ldf32(m, box + 0x10u))) return 0u;
    float pz = m_ldf32(m, pos_va + 0x8u);
    if (!(m_ldf32(m, box + 0x08u) <= pz)) return 0u;
    return (pz <= m_ldf32(m, box + 0x14u)) ? 1u : 0u;
}

// Exact ARM64 0x0173ca00: horizon/curve plane-sphere visibility test
static inline uint32_t t33_inline_0173ca00(const uint8_t *m, uint32_t obj, uint32_t sph_va) {
    if (__builtin_expect(obj == 0u, 0)) return 1u;
    if (!(m_ldf32(m, obj + 0x3cu) > 0.0f)) return 1u;
    float sz = m_ldf32(m, sph_va + 8u);
    if (!(sz < m_ldf32(m, obj + 0x58u))) return 1u;
    float sx = m_ldf32(m, sph_va + 0u);
    float sy = m_ldf32(m, sph_va + 4u);
    float d  = (((m_ldf32(m, obj + 0x60u) * sx) + (m_ldf32(m, obj + 0x64u) * sy)) +
                (sz * m_ldf32(m, obj + 0x68u))) -
               m_ldf32(m, obj + 0x6cu);
    if (!(d < 0.0f)) return 1u;
    if (!(m_ldf32(m, sph_va + 0xcu) < -d)) return 1u;
    return 0u;
}

// Exact ARM64 0x0173cd10: shadow Z-lerp (unfused IEEE f32) copied from src_va to dst_va
static inline void t33_inline_0173cd10_to(uint8_t *m, uint32_t x23,
                                          uint32_t src_va, uint32_t dst_va) {
    m_st64(m, dst_va,      m_ld64(m, src_va));
    m_st64(m, dst_va + 8u, m_ld64(m, src_va + 8u));
    uint32_t h78 = m_ldp32(m, m_ldp32(m, x23) + 0x78u);
    if (h78 != 0u) {
        float sz  = m_ldf32(m, src_va + 8u);
        float off = m_ldf32(m, h78 + 0x38u);
        float t   = m_ldf32(m, h78 + 0x3cu);
        sz = (sz * (1.0f - t)) + (t * (sz + off));
        m_stf32(m, dst_va + 8u, sz);
    }
}
#endif

// ============================================================================
// Exported acnh_perf_hooks `orig` B: 0x01044e20 (ModelComponent::calcCulling, 312 insns)
// NOT registered in table! Coordinator wires acnh_perf_hooks.c to call directly.
// ============================================================================
void hle_game_01044e20(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0xb0ull;
    c->sp             = sp;
    uint32_t sp32     = (uint32_t)sp;

    uint64_t x19 = c->x[0];
    uint32_t w24 = m_ld32(m, (uint32_t)x19 + 0x8b0u);
    uint32_t x23 = m_ldp32(m, 0x042d0780u);
    uint64_t x20 = (w24 != 0u) ? 2ull : 0ull;

#ifndef GAME_HOT_HLE_STANDALONE
    uint64_t x21 = t33_inline_01795640(m, m_ldp32(m, x23), (uint32_t)x20);
#else
    c->x[0] = m_ld64(m, x23);
    c->x[1] = x20;
    t33_call(c, 0x01795640ull, 0x01044e68ull);
    uint64_t x21 = c->x[0];
#endif

    {
        uint32_t z = m_ldp32(m, 0x042d06b0u);
        m_st64(m, sp32 + 0x40u, m_ld64(m, z));
        m_st32(m, sp32 + 0x48u, m_ld32(m, z + 8u));
        m_st32(m, sp32 + 0x4cu, 0u);
    }

    uint64_t p8a8 = m_ld64(m, (uint32_t)x19 + 0x8a8u);
    if (p8a8 != 0ull) {
        c->x[0] = p8a8;
        c->x[1] = sp + 0x40ull;
        t33_call_hle(c, hle_game_02ab81e0, 0x02ab81e0ull, 0x01044e94ull);
    }

    // Parent visibility inherit path ([x19+0x8f9] & 0x10)
    if ((m_ld8(m, (uint32_t)x19 + 0x8f9u) & 0x10u) != 0u) {
        uint32_t act = m_ldp32(m, (uint32_t)x19 + 0x48u);
        uint32_t pid = m_ld32(m, act + 0x234u);
        m_st32(m, sp32 + 0x30u, pid);
        if (pid != 0u) {
            m_st32(m, sp32 + 0x20u, m_ld32(m, act + 0x230u));
            c->x[0] = sp + 8ull;
            c->x[1] = sp + 0x30ull;
            c->x[2] = sp + 0x20ull;
            c->x[3] = 0ull;
            t33_call_hle(c, hle_game_0103fef0, 0x0103fef0ull, 0x01044ec8ull);

            uint64_t p_act = m_ld64(m, sp32 + 8u);
            uint32_t w22   = 0u;
            int      found = 0;
            if (p_act != 0ull && m_ld8(m, sp32 + 0x10u) != 0u && m_ld8(m, sp32 + 0x12u) != 0u) {
                uint64_t p_mc = m_ld64(m, (uint32_t)p_act + 0x60u);
                if (p_mc != 0ull) {
                    w22   = (uint32_t)((m_ld8(m, (uint32_t)p_mc + 0x8f9u) >> 1) & 1u);
                    found = 1;
                }
            }
#ifdef GAME_HOT_HLE_STANDALONE
            c->x[0] = sp + 8ull;
            t33_call(c, 0x01040040ull, found ? 0x01044efcull : 0x01044f28ull);
#endif
            if (found) {
                c->x[0] = x19;
                c->x[1] = (uint64_t)w22;
                c->x[2] = (uint64_t)w22;
                c->x[3] = (uint64_t)w22;
                t33_call_hle(c, hle_game_01045300, 0x01045300ull, 0x01044f14ull);
                c->x[0]  = (uint64_t)(w22 & 1u);
                c->sp    = saved_sp;
                c->x[30] = saved_lr;
                return;
            }
        }
    }

    uint32_t w25 = 0u;
    uint32_t w22 = 0u;
    int      pass_custom = 1;
    uint64_t culler      = m_ld64(m, (uint32_t)x19 + 0x938u);
    if (culler != 0ull) {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)culler));
        c->x[0]     = culler;
        c->x[1]     = x19;
        c->x[2]     = sp + 0x40ull;
        t33_call(c, fn, 0x01044f48ull);
        pass_custom = ((c->x[0] & 1ull) != 0ull);
    }

    if (pass_custom) {
#ifndef GAME_HOT_HLE_STANDALONE
        uint32_t aabb_ok = t33_inline_017956e0(m, m_ldp32(m, x23), (uint32_t)x20, sp32 + 0x40u);
#else
        c->x[0] = m_ld64(m, x23);
        c->x[1] = x20;
        c->x[2] = sp + 0x40ull;
        t33_call(c, 0x017956e0ull, 0x01044f5cull);
        uint32_t aabb_ok = (uint32_t)(c->x[0] & 1ull);
#endif
        if (aabb_ok != 0u) {
            uint32_t fl8f8 = m_ld32(m, (uint32_t)x19 + 0x8f8u);
            w25 = 1u;
            w22 = 1u;
            if ((fl8f8 & 8u) != 0u &&
                m_ld8(m, m_ldp32(m, 0x042d2098u)) != 0u &&
                w24 == 0u) {
                uint32_t act   = m_ldp32(m, (uint32_t)x19 + 0x48u);
                uint32_t pid   = m_ld32(m, act + 0x234u);
                m_st32(m, sp32 + 0x30u, pid);
                int got_parent = 0;
                if (pid != 0u) {
                    m_st32(m, sp32 + 0x20u, m_ld32(m, act + 0x230u));
                    c->x[0] = sp + 8ull;
                    c->x[1] = sp + 0x30ull;
                    c->x[2] = sp + 0x20ull;
                    c->x[3] = 0ull;
                    t33_call_hle(c, hle_game_0103fef0, 0x0103fef0ull, 0x01045068ull);

                    uint64_t p_act = m_ld64(m, sp32 + 8u);
                    if (p_act != 0ull && m_ld8(m, sp32 + 0x10u) != 0u && m_ld8(m, sp32 + 0x12u) != 0u) {
                        uint64_t p_mc = m_ld64(m, (uint32_t)p_act + 0x60u);
                        if (p_mc != 0ull) {
                            w22        = (uint32_t)((m_ld8(m, (uint32_t)p_mc + 0x8f9u) >> 1) & 1u);
                            got_parent = 1;
                        }
                    }
#ifdef GAME_HOT_HLE_STANDALONE
                    c->x[0] = sp + 8ull;
                    t33_call(c, 0x01040040ull, got_parent ? 0x0104509cull : 0x01045278ull);
#endif
                    if (!got_parent) {
                        fl8f8 = m_ld32(m, (uint32_t)x19 + 0x8f8u);
                    }
                }
                if (!got_parent) {
                    uint32_t pl = m_ldp32(m, 0x042d20a0u);
                    float    s8 = (((m_ldf32(m, pl) * m_ldf32(m, sp32 + 0x40u)) +
                                    (m_ldf32(m, pl + 4u) * m_ldf32(m, sp32 + 0x44u))) +
                                   (m_ldf32(m, pl + 8u) * m_ldf32(m, sp32 + 0x48u))) -
                                  m_ldf32(m, pl + 0xcu);
                    float s9 = 0.0f;
                    if ((fl8f8 & 0x200u) == 0u) {
                        c->x[0] = x19;
                        t33_call(c, 0x01032310ull, 0x010452bcull);
                        float d = m_ldf32(m, m_ldp32(m, 0x042d20a8u));
                        s9      = ((c->x[0] & 1ull) != 0ull) ? 0.0f : d;
                    }
                    t33_call(c, 0x011037a0ull, 0x010452e0ull);
                    float thr = s9 + u32_to_f32(v_get_u32(c, 0u));
                    // ARM64 `fcmp s8, thr; cset w22, pl`: N==0 iff !(s8 < thr)
                    w22 = !(s8 < thr) ? 1u : 0u;
                }
            }
        }
    }

    // Copy sphere [sp+0x40..0x4f] -> [sp+0x30..0x3f] and curve-warp if w24 == 0.
    // Wave W-E #3: [sp+0x30..0x3f] is ONLY read when (w22 & 1u) != 0u || w25 != 0u!
#ifndef GAME_HOT_HLE_STANDALONE
    if ((w22 & 1u) != 0u || w25 != 0u)
#endif
    {
        m_st64(m, sp32 + 0x30u, m_ld64(m, sp32 + 0x40u));
        m_st64(m, sp32 + 0x38u, m_ld64(m, sp32 + 0x48u));
        if (w24 == 0u) {
            c->x[0] = sp + 0x40ull;
            t33_call_hle(c, hle_game_0173ca90, 0x0173ca90ull, 0x01044f9cull);
            m_st32(m, sp32 + 0x30u, v_get_u32(c, 0u));
            m_st32(m, sp32 + 0x34u, v_get_u32(c, 1u));
            m_st32(m, sp32 + 0x38u, v_get_u32(c, 2u));
        }
    }

    if (x21 != 0ull && (w22 & 1u) != 0u) {
        v_set_u32_zero_hi(c, 0u, m_ld32(m, sp32 + 0x3cu));
        c->x[0] = x21;
        c->x[1] = sp + 0x30ull;
        t33_call_hle(c, hle_game_01047660, 0x01047660ull, 0x01044fc8ull);
        w22 = (uint32_t)c->x[0];
    }

    if ((m_ld32(m, (uint32_t)x19 + 0x8f8u) & 0x4000u) != 0u && (w22 & 1u) != 0u) {
        c->x[0] = m_ld64(m, x23);
        c->x[1] = x20;
        t33_call(c, 0x01795700ull, 0x01044fe4ull);
        if (c->x[0] != 0ull) {
            uint64_t sph = c->x[0];
            if ((m_ld8(m, (uint32_t)x19 + 0x8f9u) & 2u) == 0u) {
                float r10 = m_ldf32(m, (uint32_t)sph + 0xcu) + 10.0f;
                m_st64(m, sp32 + 0x08u, m_ld64(m, (uint32_t)sph));
                m_st32(m, sp32 + 0x10u, m_ld32(m, (uint32_t)sph + 8u));
                m_stf32(m, sp32 + 0x14u, r10);
                c->x[1] = sp + 8ull;
            } else {
                c->x[1] = sph;
            }
            c->x[0] = sp + 0x30ull;
            t33_call(c, 0x029aaa00ull, 0x010450acull);
            w22 = ((uint32_t)c->x[0]) ^ 1u;
        }
    }

    int32_t w21_in = -1;
    if (w24 == 0u && (w22 & 1u) != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
        w22 = t33_inline_0173ca00(m, m_ldp32(m, m_ldp32(m, x23) + 0x78u), sp32 + 0x30u);
#else
        c->x[0] = m_ld64(m, m_ldp32(m, x23) + 0x78u);
        c->x[1] = sp + 0x30ull;
        t33_call(c, 0x0173ca00ull, 0x010450ccull);
        w22    = (uint32_t)c->x[0];
#endif
        w21_in = (int32_t)(w22 & 1u);
    }

#ifndef GAME_HOT_HLE_STANDALONE
    bool       clean_shd_off = acnh_perf_depth_shadow_clean_off_active();
    const bool wao_skip      = acnh_perf_is_worldao_skipped();
    // Wave W.4 Tent Light Fix 2B + Wave W.6 Rank #1: Shield active ModelBindLight owners
    // (e.g. lit tents/houses/lamps) from both clean_shd_off and off-screen shadow pre-cull!
    const bool has_mbl       = (p8a8 != 0ull && (p8a8 >> 32) == 0ull) &&
                               acnh_perf_model_has_bind_light((uint32_t)p8a8);
    if (has_mbl) {
        clean_shd_off = false;
    }
#else
    const bool clean_shd_off = false;
    const bool wao_skip      = false;
    const bool has_mbl       = false;
#endif

    uint32_t shadow_vis = 0u;
    uint32_t ao_vis     = 0u;

    // Wave W.6 Rank #1: Break the 0x400u shadow-only bit cascade!
    // STRICTLY inside the off-screen ((w22 & 1u) == 0u) + wao_skip branch (NEVER touching main_vis == 1!),
    // test the EXACT already-active downstream shadow-cull predicates (offscreen_shadow / small_shadow /
    // far_horizon_shadow, shielding ModelBindLight & Player/PlayerParts) BEFORE calling 0x01794f30/0x01795740
    // and stamping mc+0x8f8 |= 0x400u. Keeps 30 Hz shadows 100% identical while unlocking Path-B mcull & all
    // off-screen actor/cosmetic/cloth/xlink throttles!
    bool off_shd_precull = false;
#ifndef GAME_HOT_HLE_STANDALONE
    if ((w22 & 1u) == 0u && wao_skip && !clean_shd_off && !has_mbl &&
        w24 == 0u && x21 != 0ull && w25 != 0u && w21_in != 0) {
        float scx = m_ldf32(m, sp32 + 0x30u);
        float scy = m_ldf32(m, sp32 + 0x34u);
        float scz = m_ldf32(m, sp32 + 0x38u);
        float srad = m_ldf32(m, sp32 + 0x3cu);
        if (srad > 0.01f && isfinite(srad)) {
            bool is_player_or_parts = false;
            bool is_npc_actor       = false;
            uint64_t act_va = m_ld64(m, (uint32_t)x19 + 0x48u);
            if (act_va != 0ull && t33_va_ok(act_va, 0x160u)) {
                uint32_t a32 = (uint32_t)act_va;
                uint64_t avt = m_ld64(m, a32);
                uint32_t pid = m_ld32(m, a32 + 0x15cu);
                is_player_or_parts = (pid == 1u || avt == 0x040e3578ull ||
                                      (pid >= 101u && pid <= 125u) ||
                                      avt == 0x040e6488ull || avt == 0x040e6920ull);
                is_npc_actor = (avt == 0x040d58a0ull || pid == 5u || pid == 6u || pid == 25u ||
                                (pid >= 126u && pid <= 130u) || avt == 0x040dd428ull);
            }
            if (!is_player_or_parts) {
                bool  ev_dlg = acnh_perf_outdoor_dialogue_ev_active();
                float off_cap = ev_dlg ? 32.0f : 24.0f;
                float far_cap = ev_dlg ? 24.0f : 16.5f;
                uint32_t fr32 = (uint32_t)x21;
                if (srad <= off_cap &&
                    acnh_perf_should_cull_offscreen_shadow(m, fr32, scx, scy, scz, srad)) {
                    off_shd_precull = true;
                } else if (!is_npc_actor && srad <= 7.5f &&
                           acnh_perf_should_cull_small_shadow(m, fr32, scx, scy, scz, srad)) {
                    off_shd_precull = true;
                } else if (!is_npc_actor && srad <= far_cap &&
                           acnh_perf_should_cull_far_horizon_shadow(m, fr32, scx, scy, scz, srad)) {
                    off_shd_precull = true;
                }
            }
        }
    }
#else
    (void)has_mbl;
#endif

    if ((w22 & 1u) == 0u && wao_skip && (clean_shd_off || off_shd_precull || w25 == 0u || w21_in == 0)) {
        // Wave W-E #1 + Wave W.6 Rank #1: Behind camera + shadow provably culled + WorldAO skipped ->
        // skip 0x0173cd10, entire shadow frustum test, and 0x029aa980;
        // pass ao_vis = 2u sentinel so hle_game_01045300 preserves cached WorldAO bit!
        shadow_vis = 0u;
        ao_vis     = 2u;
    } else if ((w22 & 1u) != 0u && wao_skip) {
        // Wave W-E #1 + Wave W.3 Bug A fix: Main visible + WorldAO skipped ->
        // skip 0x0173cd10 and 0x029aa980; ALWAYS keep shadow_vis = 1u when main_vis == 1
        // so gsys_dynamic_depth_shadow_only materials (e.g. PltTreeOak4SnowNode shadow
        // proxies) keep flag_ent+2 bit 1 set and never leak into Main Color/GBuffer
        // (DepthShadow Pass A is already skipped by t12_mdl.c when clean_shd_off is true);
        // pass ao_vis = 2u sentinel so hle_game_01045300 preserves cached WorldAO bit!
        shadow_vis = 1u;
        ao_vis     = 2u;
    } else {
#ifndef GAME_HOT_HLE_STANDALONE
        t33_inline_0173cd10_to(m, x23, sp32 + 0x40u, sp32 + 0x20u);
#else
        m_st64(m, sp32 + 0x20u, m_ld64(m, sp32 + 0x40u));
        m_st64(m, sp32 + 0x28u, m_ld64(m, sp32 + 0x48u));
        c->x[0] = sp + 0x40ull;
        t33_call(c, 0x0173cd10ull, 0x010450e4ull);
        m_st32(m, sp32 + 0x20u, v_get_u32(c, 0u));
        m_st32(m, sp32 + 0x24u, v_get_u32(c, 1u));
        m_st32(m, sp32 + 0x28u, v_get_u32(c, 2u));
#endif
        int do_ao = 0;

        if (w25 != 0u && w21_in != 0 && (w22 & 1u) == 0u) {
            c->x[0] = m_ld64(m, x23);
            c->x[1] = (uint64_t)m_ld32(m, (uint32_t)x19 + 0x8b0u);
            t33_call(c, 0x01794f30ull, 0x01045110ull);
            uint64_t sh_mgr = c->x[0];

            c->x[0] = m_ld64(m, x23);
            c->x[1] = 0ull;
            t33_call(c, 0x01795740ull, 0x01045120ull);
            uint32_t c_idx = (uint32_t)c->x[0];

            uint64_t arr   = m_ld64(m, (uint32_t)sh_mgr + 0x1a78u);
            uint32_t cap   = m_ld32(m, (uint32_t)sh_mgr + 0x1a70u);
            uint64_t casc  = (cap > c_idx)
                                 ? (arr + (uint64_t)((int64_t)(int32_t)c_idx * 0x1010ll))
                                 : arr;
            float rad = m_ldf32(m, sp32 + 0x2cu);
            // `fcmp s0, #0.0; b.ls`: taken iff rad <= 0.0f
            if (!(rad <= 0.0f)) {
                uint64_t frust = m_ld64(m, (uint32_t)casc + 0x378u);
                int32_t  n_pl  = (int32_t)m_ld32(m, (uint32_t)frust + 0x438u);
                int      in_sh = 1;
                if (n_pl >= 1) {
                    float    sx   = m_ldf32(m, sp32 + 0x20u);
                    float    sy   = m_ldf32(m, sp32 + 0x24u);
                    float    sz   = m_ldf32(m, sp32 + 0x28u);
                    uint32_t base = (uint32_t)frust + 0x43cu;
                    for (int32_t i = 0; i < n_pl; i++) {
                        uint32_t p_va = ((uint32_t)i < 0x18u) ? (base + ((uint32_t)i << 4)) : base;
                        float    d    = (((sx * m_ldf32(m, p_va)) + (sy * m_ldf32(m, p_va + 4u))) +
                                         (sz * m_ldf32(m, p_va + 8u))) -
                                        m_ldf32(m, p_va + 0xcu);
                        // `fcmp s0, d; b.mi`: taken iff ordered rad < d
                        if (rad < d) {
                            in_sh = 0;
                            break;
                        }
                    }
                }
                if (in_sh) {
                    if (w21_in < 0) {
#ifndef GAME_HOT_HLE_STANDALONE
                        w21_in = (int32_t)(t33_inline_0173ca00(
                            m, m_ldp32(m, m_ldp32(m, x23) + 0x78u), sp32 + 0x30u) & 1u);
#else
                        c->x[0] = m_ld64(m, m_ldp32(m, x23) + 0x78u);
                        c->x[1] = sp + 0x30ull;
                        t33_call(c, 0x0173ca00ull, 0x0104525cull);
                        w21_in = (int32_t)(c->x[0] & 1ull);
#endif
                    }
                    if (w21_in != 0) {
                        do_ao = 1;
                    }
                }
            }
        } else if ((w22 & 1u) != 0u) {
            do_ao = 1;
        }

        if (do_ao) {
            // Wave W.3 Bug A fix: only clear shadow_vis for off-screen (main_vis == 0)
            // objects when Clean DepthShadow OFF is active; never pass (main_vis=1, shadow_vis=0).
            shadow_vis = ((w22 & 1u) == 0u && clean_shd_off) ? 0u : 1u;
            if (wao_skip) {
                ao_vis = 2u;
            } else {
                uint32_t g50   = m_ldp32(m, m_ldp32(m, x23) + 0x50u);
                int32_t  sidx  = (int32_t)m_ld32(m, (uint32_t)x19 + 0x8b0u);
                uint32_t sbase = g50 + 0x38u;
                uint32_t sent  = ((uint32_t)sidx < 2u) ? (sbase + (uint32_t)(sidx * 0x348)) : sbase;
                uint64_t wao   = m_ld64(m, sent + 0x70u);
                if (wao != 0ull) {
                    m_st64(m, sp32 + 0x08u, m_ld64(m, (uint32_t)wao + 0x740u));
                    m_st64(m, sp32 + 0x10u, m_ld64(m, (uint32_t)wao + 0x748u));
                    m_st64(m, sp32 + 0x18u, m_ld64(m, (uint32_t)wao + 0x750u));
                    c->x[0] = sp + 0x20ull;
                    c->x[1] = sp + 8ull;
                    t33_call(c, 0x029aa980ull, 0x010451f8ull);
                    ao_vis = (uint32_t)(c->x[0] & 1ull);
                }
            }
        } else if (wao_skip) {
            ao_vis = 2u;
        }
    }

    c->x[0] = x19;
    c->x[1] = (uint64_t)(w22 & 1u);
    c->x[2] = (uint64_t)shadow_vis;
    c->x[3] = (uint64_t)ao_vis;
    t33_call_hle(c, hle_game_01045300, 0x01045300ull, 0x01045224ull);

    c->x[0]  = c->x[0] & 1ull;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// Exported acnh_perf_hooks `orig` C: 0x02055e70 (SoundMgr::calc, 446 insns, COLD main_p4_011)
// NOT registered in table! Coordinator wires acnh_perf_hooks.c to call directly.
// ============================================================================
void hle_game_02055e70(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0xe0ull;
    c->sp             = sp;
    uint32_t sp32     = (uint32_t)sp;

    uint64_t x19 = c->x[0];
    uint64_t x22 = c->x[1];
    uint32_t s32 = (uint32_t)x19;

    uint8_t  b0   = m_ld8(m, (uint32_t)x22);
    uint8_t  b1   = m_ld8(m, (uint32_t)x22 + 1u);
    uint8_t  w28  = m_ld8(m, s32 + 0x215e8u);
    uint32_t w20  = ((b0 != 0u) && (b1 != 0u)) ? 1u : 0u;
    uint32_t w24  = ((w28 & 2u) == 0u) ? 1u : 0u;
    m_st8(m, s32 + 0x215e8u, (w20 != 0u) ? (uint8_t)(w28 | 2u) : (uint8_t)(w28 & 0xfdu));

    uint8_t  w25  = m_ld8(m, s32 + 0x215eau);
    uint32_t w27  = w20 ^ 1u;
    uint32_t w10  = (uint32_t)(w25 & 2u);
    uint32_t w11  = ((w10 == 0u) ? 1u : 0u) | w27;
    uint32_t w12  = (w11 != 0u) ? 0xfffffffeu : 0xfffffffcu;
    if ((w25 & 0x11u) != 0u || (w11 & 1u) == 0u) {
        uint32_t nv = (uint32_t)w25 & w12;
        if ((w25 & 0x10u) != 0u) {
            nv &= 0xeeu;
        }
        m_st8(m, s32 + 0x215eau, (uint8_t)nv);
    }

    uint64_t x21 = x19 + 0x220f0ull;
    uint32_t w26 = w20 & (w10 >> 1);
    c->x[0]      = x21;
    t33_call(c, 0x029a25a0ull, 0x02055f5cull);

    if ((w25 & 1u) != 0u) {
        m_st8(m, s32 + 0x215ebu, m_ld8(m, s32 + 0x215ebu) | 1u);
    }
    if (w26 != 0u) {
        m_st8(m, s32 + 0x215ebu, m_ld8(m, s32 + 0x215ebu) | 2u);
    }

    uint8_t fl_eb = m_ld8(m, s32 + 0x215ebu);
    if (m_ld8(m, (uint32_t)x22) == 0u) {
        fl_eb |= 4u;
        m_st8(m, s32 + 0x215ebu, fl_eb);
        if (m_ld8(m, (uint32_t)x22) != 0u) {
            fl_eb |= 8u;
            m_st8(m, s32 + 0x215ebu, fl_eb);
        }
    } else {
        fl_eb |= 8u;
        m_st8(m, s32 + 0x215ebu, fl_eb);
    }
    if ((w25 & 0x10u) != 0u) {
        fl_eb |= 0x10u;
        m_st8(m, s32 + 0x215ebu, fl_eb);
    }
    fl_eb |= (m_ld8(m, (uint32_t)x22 + 1u) == 0u) ? 0x40u : 0x20u;
    m_st8(m, s32 + 0x215ebu, fl_eb);

    uint32_t w25_edge = w20 & w24;
    c->x[0]           = x21;
    t33_call(c, 0x029a25c0ull, 0x02055fd0ull);

    uint32_t w25_val;
    uint32_t w22_flag;
    uint16_t cur_h8;
    if (w20 != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
        // Wave Q6: Cache the 3 SaveMgr story-flag string lookups at 2 Hz (every 15 frames)
        // with instant invalidation on ev=1, stage-ID change, cam-cut, or scene/epoch change!
        static uint8_t  s_t33_sm_valid         = 0u;
        static uint8_t  s_t33_sm_f0            = 0u;
        static uint8_t  s_t33_sm_f1            = 0u;
        static uint32_t s_t33_sm_cnt           = 0u;
        static uint32_t s_t33_sm_hits          = 0u;
        static uint32_t s_t33_sm_last_frame    = 0u;
        static uint32_t s_t33_sm_last_s32      = 0u;
        static uint32_t s_t33_sm_last_ep       = 0u;
        static uint32_t s_t33_sm_last_sc_ptr   = 0u;
        static uint32_t s_t33_sm_last_sc_id    = 0xffffffffu;
        static uint16_t s_t33_sm_last_stage_id = 0xffffu;

        bool     ev_now      = t33_in_event_cutscene(m);
        uint32_t cur_frame   = acnh_perf_get_frame_count32();
        uint32_t cur_ep      = acnh_perf_get_scene_epoch();
        uint32_t stg_slot    = m_ldp32(m, 0x042ffd60u);
        uint16_t pre_w23_id  = (stg_slot >= (uint32_t)GUEST_LO && stg_slot + 2u <= (uint32_t)GUEST_HI)
                                   ? m_ld16(m, stg_slot)
                                   : 0xffffu;
        uint16_t pre_h8      = (w25_edge != 0u) ? 0xffffu : m_ld16(m, s32 + 0x221bcu);
        uint32_t c88_slot    = m_ldp32(m, 0x042d0c88u);
        uint32_t c88_obj     = (c88_slot >= (uint32_t)GUEST_LO && c88_slot + 8u <= (uint32_t)GUEST_HI)
                                   ? m_ldp32(m, c88_slot)
                                   : 0u;
        uint32_t cur_sc_ptr  = (c88_obj >= (uint32_t)GUEST_LO && c88_obj + 0x348u <= (uint32_t)GUEST_HI)
                                   ? m_ldp32(m, c88_obj + 0x330u)
                                   : 0u;
        uint32_t cur_sc_id   = (c88_obj >= (uint32_t)GUEST_LO && c88_obj + 0x348u <= (uint32_t)GUEST_HI)
                                   ? m_ld32(m, c88_obj + 0x33cu)
                                   : 0xffffffffu;

        bool story_hit = (s_t33_sm_valid != 0u &&
                          !ev_now &&
                          w25_edge == 0u &&
                          !acnh_perf_is_cam_cut_cooldown() &&
                          pre_w23_id != 0xffffu &&
                          pre_w23_id == pre_h8 &&
                          pre_w23_id == s_t33_sm_last_stage_id &&
                          s32 == s_t33_sm_last_s32 &&
                          cur_ep == s_t33_sm_last_ep &&
                          cur_sc_ptr == s_t33_sm_last_sc_ptr &&
                          cur_sc_id == s_t33_sm_last_sc_id &&
                          (uint32_t)(cur_frame - s_t33_sm_last_frame) < 15u &&
                          s_t33_sm_hits < 14u);
        if (story_hit) {
            m_st8(m,  s32 + 0x1a9818u, s_t33_sm_f0);
            m_st8(m,  s32 + 0x1a9819u, s_t33_sm_f1);
            m_st32(m, s32 + 0x1a981cu, s_t33_sm_cnt);
            s_t33_sm_hits++;
        } else {
            uint64_t ss_vt = m_ld64(m, 0x042d0668u) + 0x10ull;

            m_st64(m, sp32 + 0x30u, ss_vt);
            m_st64(m, sp32 + 0x38u, 0x0392448dull); // "SzaTaled1stTimeAnyPlayer"
            c->x[0] = sp + 0x30ull;
            t33_call(c, 0x01f44d90ull, 0x02055ff8ull);
            uint8_t f0 = (uint8_t)(c->x[0] & 1ull);
            m_st8(m, s32 + 0x1a9818u, f0);

            m_st64(m, sp32 + 0x30u, ss_vt);
            m_st64(m, sp32 + 0x38u, 0x0397fad6ull); // "ValidateVillageSave"
            c->x[0] = sp + 0x30ull;
            t33_call(c, 0x01f44d90ull, 0x0205601cull);
            uint8_t f1 = (uint8_t)(c->x[0] & 1ull);
            m_st8(m, s32 + 0x1a9819u, f1);

            m_st64(m, sp32 + 0x30u, ss_vt);
            m_st64(m, sp32 + 0x38u, 0x039bd9a3ull); // "OpeningSeqBGMChangeCounter"
            c->x[0] = sp + 0x30ull;
            t33_call(c, 0x01f44ad0ull, 0x02056040ull);
            uint32_t cnt = (uint32_t)c->x[0];
            m_st32(m, s32 + 0x1a981cu, cnt);

            s_t33_sm_f0            = f0;
            s_t33_sm_f1            = f1;
            s_t33_sm_cnt           = cnt;
            s_t33_sm_hits          = 0u;
            s_t33_sm_last_frame    = cur_frame;
            s_t33_sm_last_s32      = s32;
            s_t33_sm_last_ep       = cur_ep;
            s_t33_sm_last_sc_ptr   = cur_sc_ptr;
            s_t33_sm_last_sc_id    = cur_sc_id;
            s_t33_sm_last_stage_id = pre_w23_id;
            s_t33_sm_valid         = ev_now ? 0u : 1u;
        }
#else
        uint64_t ss_vt = m_ld64(m, 0x042d0668u) + 0x10ull;

        m_st64(m, sp32 + 0x30u, ss_vt);
        m_st64(m, sp32 + 0x38u, 0x0392448dull); // "SzaTaled1stTimeAnyPlayer"
        c->x[0] = sp + 0x30ull;
        t33_call(c, 0x01f44d90ull, 0x02055ff8ull);
        m_st8(m, s32 + 0x1a9818u, (uint8_t)(c->x[0] & 1ull));

        m_st64(m, sp32 + 0x30u, ss_vt);
        m_st64(m, sp32 + 0x38u, 0x0397fad6ull); // "ValidateVillageSave"
        c->x[0] = sp + 0x30ull;
        t33_call(c, 0x01f44d90ull, 0x0205601cull);
        m_st8(m, s32 + 0x1a9819u, (uint8_t)(c->x[0] & 1ull));

        m_st64(m, sp32 + 0x30u, ss_vt);
        m_st64(m, sp32 + 0x38u, 0x039bd9a3ull); // "OpeningSeqBGMChangeCounter"
        c->x[0] = sp + 0x30ull;
        t33_call(c, 0x01f44ad0ull, 0x02056040ull);
        m_st32(m, s32 + 0x1a981cu, (uint32_t)c->x[0]);
#endif

        if (w25_edge != 0u) {
            w22_flag = 0u;
            cur_h8   = 0xffffu;
            w25_val  = 3u;
            m_st16(m, s32 + 0x221bcu, 0xffffu);
        } else {
            w25_val  = m_ld32(m, s32 + 0x221b4u);
            cur_h8   = m_ld16(m, s32 + 0x221bcu);
            w22_flag = m_ld8(m, s32 + 0x221b0u);
        }
    } else {
        w25_val  = m_ld32(m, s32 + 0x221b4u);
        cur_h8   = m_ld16(m, s32 + 0x221bcu);
        w22_flag = m_ld8(m, s32 + 0x221b0u);
    }

    uint16_t w23_id = m_ld16(m, m_ldp32(m, 0x042ffd60u));
    if (w23_id != 0xffffu && w23_id != cur_h8) {
        t33_call(c, 0x01ee9640ull, 0x0205610cull);
        if ((c->x[0] & 1ull) != 0ull) {
            m_st32(m, sp32 + 0x20u, 3u);
            t33_call(c, 0x01fef420ull, 0x0205611cull);
            uint64_t x22_s = c->x[0];

            m_st64(m, sp32 + 0x30u, m_ld64(m, 0x042d0670u) + 0x10ull);
            m_st64(m, sp32 + 0x38u, sp + 0x44ull);
            m_st32(m, sp32 + 0x40u, 0x20u);
            c->x[0] = sp + 0x30ull;
            t33_call(c, 0x02990780ull, 0x02056148ull);

            uint64_t dst24 = m_ld64(m, sp32 + 0x38u);
            m_st64(m, sp32 + 0x30u, m_ld64(m, 0x042d0678u) + 0x10ull);
            {
                uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x22_s) + 0x18u);
                c->x[0]     = x22_s;
                t33_call(c, fn, 0x0205616cull);
            }
            uint64_t src25 = m_ld64(m, (uint32_t)x22_s + 8u);
            if (dst24 != src25) {
                uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x22_s) + 0x18u);
                c->x[0]     = x22_s;
                t33_call(c, fn, 0x0205618cull);
                uint8_t  nul_ch = m_ld8(m, m_ldp32(m, 0x042d0660u));
                uint32_t l      = t33_sead_strlen3(m, m_ldp32(m, (uint32_t)x22_s + 8u), nul_ch);
                t33_sead_copy(c, dst24, src25, l, m_ld32(m, sp32 + 0x40u), nul_ch, 0x02056210ull);
            }
            m_st64(m, sp32 + 0x30u, m_ld64(m, 0x042d0680u) + 0x10ull);
            uint32_t v38 = m_ld32(m, (uint32_t)x22_s + 0x38u);
            m_st32(m, sp32 + 0x68u, v38);
            c->x[0] = sp + 0x20ull;
            c->x[1] = (uint64_t)v38;
            t33_call(c, 0x02109510ull, 0x02056238ull);
            w25_val  = m_ld32(m, sp32 + 0x20u);
            w22_flag = (uint32_t)(c->x[0] & 1ull);
            m_st16(m, s32 + 0x221bcu, w23_id);
        }
    }

    uint64_t g_c88 = m_ld64(m, m_ldp32(m, 0x042d0c88u));
    int32_t  w26_s = (m_ld8(m, (uint32_t)g_c88 + 0x344u) != 0u)
                         ? (int32_t)m_ld32(m, (uint32_t)g_c88 + 0x33cu)
                         : -1;
    uint32_t w23_fall = w27 & ((uint32_t)w28 >> 1);
    uint32_t w27_out  = w27;
    int      hit_3    = 0;
    if (w20 != 0u) {
        t33_call(c, 0x0257a6a0ull, 0x0205626cull);
        if ((c->x[0] & 1ull) != 0ull) {
            w27_out = 3u;
            hit_3   = 1;
        }
    }
    if (!hit_3 && w26_s < 0) {
        w27_out = (w20 != 0u) ? 2u : 1u;
    }

    c->x[0] = x21;
    t33_call(c, 0x029a25a0ull, 0x0205629cull);
    m_st8(m,  s32 + 0x221b0u, (uint8_t)w22_flag);
    m_st32(m, s32 + 0x221b4u, w25_val);
    m_st32(m, s32 + 0x221b8u, w27_out);
    c->x[0] = x21;
    t33_call(c, 0x029a25c0ull, 0x020562bcull);

    c->x[0] = x19;
    t33_call(c, 0x02056570ull, 0x020562c4ull);

    t33_call_hle(c, hle_game_0171d710, 0x0171d710ull, 0x020562c8ull);
    m_st8(m, s32 + 0x221beu, (uint8_t)((~(uint32_t)c->x[0]) & 1u));

    c->x[0] = x19 + 0x154930ull;
    t33_call(c, 0x0203ca40ull, 0x020562ecull);

    c->x[0] = x19;
    c->x[1] = (uint64_t)w20;
    t33_call(c, 0x02056a10ull, 0x020562f8ull);

    if (w23_fall != 0u) {
        c->x[0] = x19 + 0x22220ull;
        t33_call(c, 0x0201d4d0ull, 0x0205630cull);

        uint64_t g388 = m_ld64(m, m_ldp32(m, 0x04300388u));
        if (g388 != 0ull) {
            uint64_t p50 = m_ld64(m, (uint32_t)g388 + 0x50u);
            if (p50 != 0ull) {
                c->x[0] = 0xfull;
                t33_call(c, 0x029a3d20ull, 0x0205632cull);
                uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)p50) + 0x58u);
                c->x[1]     = (uint64_t)(uint32_t)c->x[0];
                c->x[0]     = p50;
                t33_call(c, fn, 0x02056340ull);
            }
        }

        m_st8(m, s32 + 0x215e8u, m_ld8(m, s32 + 0x215e8u) | 0x10u);
        m_st32(m, s32 + 0x1a96d4u, 1u);

        uint64_t ss_vt = m_ld64(m, 0x042d0668u) + 0x10ull;
        m_st64(m, sp32 + 0x30u, m_ld64(m, 0x042d5158u) + 0x10ull);
        m_st16(m, sp32 + 0x38u, 1u);
        m_st8(m,  sp32 + 0x3au, 0u);
        m_st64(m, sp32 + 0x40u, 0ull);
        m_st64(m, sp32 + 0x48u, m_ld64(m, s32 + 0x1a9718u));
        m_st64(m, sp32 + 0x50u, x19 + 0x1a97d8ull);
        m_st64(m, sp32 + 0x58u, 0ull);
        m_st64(m, sp32 + 0x60u, 0ull);
        m_st64(m, sp32 + 0x68u, x19 + 0x1a97f8ull);
        m_st64(m, sp32 + 0x70u, ss_vt);
        m_st64(m, sp32 + 0x78u, m_ld64(m, 0x042d0660u));
        m_st64(m, sp32 + 0x20u, ss_vt);
        m_st64(m, sp32 + 0x28u, 0x0399333cull); // "SoundUpdateLPT"

        c->x[0] = sp + 0x70ull;
        c->x[1] = sp + 0x20ull;
        t33_call(c, 0x029904f0ull, 0x020563e8ull);

        c->x[0] = x19 + 0x1a9720ull;
        c->x[1] = sp + 0x30ull;
        t33_call_hle(c, hle_game_03200b70, 0x03200b70ull, 0x020563fcull);
    } else if (w25_edge != 0u) {
        m_st32(m, s32 + 0x1a96d4u, 0u);
        m_st8(m,  s32 + 0x1a96d0u, 1u);

        uint64_t g388 = m_ld64(m, m_ldp32(m, 0x04300388u));
        if (g388 != 0ull) {
            uint64_t p50 = m_ld64(m, (uint32_t)g388 + 0x50u);
            if (p50 != 0ull) {
                uint32_t prio = m_ld32(m, m_ldp32(m, 0x04300d30u)) + 1u;
                c->x[0]       = (uint64_t)prio;
                t33_call(c, 0x029a3d20ull, 0x02056454ull);
                uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)p50) + 0x58u);
                c->x[1]     = (uint64_t)(uint32_t)c->x[0];
                c->x[0]     = p50;
                t33_call(c, fn, 0x02056468ull);
            }
        }
        c->x[0] = x19 + 0x22220ull;
        t33_call(c, 0x0201d510ull, 0x02056478ull);
    }

    if (w20 != 0u &&
        m_ld32(m, s32 + 0x1a96d4u) == 0u &&
        m_ld32(m, s32 + 0x1a96d8u) == 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
        // Wave Q6: Skip redundant 0x03200f50 (mc::Job::wait -> sead::Event::wait(job+0x58) ->
        // nn::os::WaitLightEvent(job+0x78)) when ManualClear LightEvent is ALREADY signaled (==2)
        // AND mc::Job state (+0x40) is done/idle (6 or <=1), e.g., already waited by
        // game_hot_hle_t14_sync_deferred_sound! Never skips a live unwaited job.
        uint32_t job32 = s32 + 0x1a9720u;
        uint32_t ev_st = m_ld32(m, job32 + 0x78u);
        uint8_t  ev_am = m_ld8(m, job32 + 0x7cu);
#if defined(__PPC__) && !defined(__PPC64__)
        __asm__ __volatile__("lwsync" ::: "memory");
#else
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
        uint32_t jst = m_ld32(m, job32 + 0x40u);
        if (!(ev_am == 0u && ev_st == 2u && (jst == 6u || jst <= 1u))) {
            c->x[0] = x19 + 0x1a9720ull;
            t33_call(c, 0x03200f50ull, 0x020564bcull);
        }
#else
        c->x[0] = x19 + 0x1a9720ull;
        t33_call(c, 0x03200f50ull, 0x020564bcull);
#endif
        if (m_ld8(m, s32 + 0x1a96d0u) != 0u) {
            m_st8(m, s32 + 0x1a96d0u, 0u);
        }

        uint64_t ss_vt = m_ld64(m, 0x042d0668u) + 0x10ull;
        m_st16(m, sp32 + 0x30u, 0u);
        m_st64(m, sp32 + 0x38u, x19 + 0x1a97b8ull);
        m_st64(m, sp32 + 0x40u, 0ull);
        m_st64(m, sp32 + 0x48u, 0ull);
        m_st64(m, sp32 + 0x50u, 0ull);
        m_st64(m, sp32 + 0x58u, x19 + 0x1a9720ull);
        m_st64(m, sp32 + 0x60u, 0ull);
        m_st64(m, sp32 + 0x68u, ss_vt);
        m_st64(m, sp32 + 0x70u, m_ld64(m, 0x042d0660u));
        m_st64(m, sp32 + 0x20u, ss_vt);
        m_st64(m, sp32 + 0x28u, 0x039c7a08ull); // "SoundUpdate"

        c->x[0] = sp + 0x68ull;
        c->x[1] = sp + 0x20ull;
        t33_call(c, 0x029904f0ull, 0x02056518ull);

        c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3c90u));
        c->x[1] = sp + 0x30ull;
        t33_call_hle(c, hle_game_010d1e00, 0x010d1e00ull, 0x0205652cull);

        m_st8(m, s32 + 0x215e8u, m_ld8(m, s32 + 0x215e8u) & 0xefu);
    }

    m_st32(m, s32 + 0x1a96d8u, 0u);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// Table & Registration (18 PCs; excludes acnh_perf_hooks-wrapped 0166b970/01044e20/02055e70!)
// ============================================================================
const GameHotHleEntry g_game_hot_hle_t33_island_cold_table[] = {
    { 0x0104b9d0u, hle_game_0104b9d0, "game_0104b9d0_ModelBindLight_calcP3" },
    { 0x01759810u, hle_game_01759810, "game_01759810_ModelBindLight_getHandle" },
    { 0x015fcab0u, hle_game_015fcab0, "game_015fcab0_PutItem_calcP1" },
    { 0x015fcae0u, hle_game_015fcae0, "game_015fcae0_PutItem_calcP2" },
    { 0x01653e60u, hle_game_01653e60, "game_01653e60_PutItem_updateSurfaceChildren" },
    { 0x017f1220u, hle_game_017f1220, "game_017f1220_HumanModelComp_calcP2_EyeWink" },
    { 0x017f91c0u, hle_game_017f91c0, "game_017f91c0_HumanModelComp_calcP2_TalkMouth" },
    { 0x017d4130u, hle_game_017d4130, "game_017d4130_HumanBase_queryAnimEvent" },
    { 0x017d57f0u, hle_game_017d57f0, "game_017d57f0_HumanBase_checkAnimEvent" },
    { 0x017d14f0u, hle_game_017d14f0, "game_017d14f0_HumanBase_getAnimName" },
    { 0x017d04a0u, hle_game_017d04a0, "game_017d04a0_HumanBase_setAnimParam_thunk" },
    { 0x0207f8b0u, hle_game_0207f8b0, "game_0207f8b0_p1_trigger_dispatch" },
    { 0x0207ea20u, hle_game_0207ea20, "game_0207ea20_p1_trigger_actorRef" },
    { 0x0207f900u, hle_game_0207f900, "game_0207f900_p1_trigger_rotAabb" },
    { 0x017d3f60u, hle_game_017d3f60, "game_017d3f60_Player_calcP2_queryAnim" },
    { 0x01047080u, hle_game_01047080, "game_01047080_ModelComp_setAnimParam" },
    { 0x02662e60u, hle_game_02662e60, "game_02662e60_ModelComp_setAnimParam_vtbl" },
    { 0x01110dd0u, hle_game_01110dd0, "game_01110dd0_CameraActor_calcP2_parseMode" },
};

const uint32_t g_game_hot_hle_t33_island_cold_count =
    (uint32_t)(sizeof(g_game_hot_hle_t33_island_cold_table) /
               sizeof(g_game_hot_hle_t33_island_cold_table[0]));

const GameHotHleEntry *game_hot_hle_t33_island_cold_entries(uint32_t *out_count) {
    if (out_count != NULL) {
        *out_count = g_game_hot_hle_t33_island_cold_count;
    }
    return g_game_hot_hle_t33_island_cold_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t33_island_cold_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t33_island_cold_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t33_island_cold_table[i].guest_pc,
                     g_game_hot_hle_t33_island_cold_table[i].fn,
                     g_game_hot_hle_t33_island_cold_table[i].name);
    }
}
#endif
