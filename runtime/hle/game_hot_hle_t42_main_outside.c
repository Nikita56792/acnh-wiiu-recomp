// Native C HLE implementations of Tier-42 (Wave H Eng 6):
//   Non-AMC MainScene::calc + `outside` Monsters + PLT/Leaf Micro-HLEs (92 PCs):
//   - Section A: Priority 1 — PLT & Micro-Leaf Sweep (6 PCs)
//   - Section B: Priority 2 — `outside` #1 Monster 0x02c5cdb0 Family (14 dispatchers)
//                + All 7 Active vfn_40 Listeners + 0x02a9c560/0x02a9c600/0x01667160 (24 PCs)
//   - Section C: Priority 3 — `outside` Monsters 0x02c75710/65c0/5800/6600/6e20,
//                0x02efe540/6c0 + projection chain, and 0x02b4c7c0's 5 COLD callees (17 PCs)
//   - Section D: Priority 4 — Step 16e Monster Chain 0x01b262a0..0x02ef2e40 (7 PCs)
//   - Section E: Priority 5 — Top MainScene::calc COLD Callees + List Leaves (38 PCs)
//
// Real Wii U (Espresso PPC32) safety contracts (NON-NEGOTIABLE):
// - Endian-safe Little-Endian memory helpers (100% Big-Endian PPC32 safe).
// - Compact 32-bit guest VAs (upper32 == 0 per rt.h) minimize register pressure on PPC32.
// - ZERO lwarx/stwcx. in this TU (atomic RMW in 0x02a9c600/0x01667160 delegates out-of-line
//   to cpu_atomics.c ldx32/stx32 with rA == 0).
// - ZERO 64-bit atomics, ZERO __thread/TLS, ZERO eieio/dcbi.
// - -ffp-contract=off + pragma FP_CONTRACT OFF (ZERO fused FP instructions).
// - ZERO undefined weak relocations (every cross-TU weak import has a weak fallback body).
// - ZERO m_ld32 reads below GUEST_LO = 0x03200000 (all 1-insn ret skips use static PC tables).
// - All callee-saved guest registers (x[19]..x[29], x[30], d[8]..d[15], sp) strictly preserved.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "acnh_perf_hooks.h"
#include "kernel.h"
#include "rt.h"
#ifndef __WIIU__
__attribute__((weak)) uint32_t          acnh_perf_cpu_gov_level(void)            { return 0u; }
__attribute__((weak)) bool              acnh_perf_is_cam_cut_cooldown(void)      { return false; }
__attribute__((weak)) volatile uint32_t g_acnh_perf_flags                        = 0u;
__attribute__((weak)) bool              acnh_perf_opaque_2d_overlay_active(void) { return false; }
#endif
// Wave Q9 weak fallbacks (strong defs in acnh_perf_hooks.c; 0 undef weak relocs!)
__attribute__((weak)) uint32_t acnh_perf_prop_gov_level(void)      { return 0u; }
__attribute__((weak)) bool     acnh_perf_dense_island_active(void) { return false; }
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
#ifndef ACNH_COLD
#define ACNH_COLD
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Common endian-safe memory, float, guard, atomic, and dispatch helpers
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

ACNH_ALWAYS_INLINE uint32_t t42_f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof(u));
    return u;
}

ACNH_ALWAYS_INLINE float t42_u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

ACNH_ALWAYS_INLINE float t42_fneg_s(float x) {
    return t42_u32_to_f32(t42_f32_to_u32(x) ^ 0x80000000u);
}

ACNH_ALWAYS_INLINE float t42_v_get_f32(const Cpu *c, unsigned reg) {
    return t42_u32_to_f32(le_ld32(c->v[reg].b));
}

ACNH_ALWAYS_INLINE void t42_v_set_u32_zero_hi(Cpu *c, unsigned reg, uint32_t bits) {
    uint8_t *dst = c->v[reg].b;
    le_st32(dst, bits);
    *(acnh_u32u *)(dst + 4) = 0u;
    *(acnh_u64u *)(dst + 8) = 0ull;
}

ACNH_ALWAYS_INLINE void t42_v_setf32_zero_hi(Cpu *c, unsigned reg, float val) {
    t42_v_set_u32_zero_hi(c, reg, t42_f32_to_u32(val));
}

// Exact ARM64 `fcvtzu w, s` (NaN or <= 0 -> 0, >= 2^32 -> UINT32_MAX).
ACNH_ALWAYS_INLINE uint32_t t42_fcvtzu_u32(float x) {
    if (!(x > 0.0f)) return 0u;
    if (x >= 4294967296.0f) return 0xffffffffu;
    return (uint32_t)x;
}

// Exact ARM64 `sdiv w, w, w` (div-by-0 -> 0, INT32_MIN / -1 -> INT32_MIN).
ACNH_ALWAYS_INLINE int32_t t42_sdiv32(int32_t a, int32_t b) {
    if (b == 0) return 0;
    if (a == INT32_MIN && b == -1) return INT32_MIN;
    return a / b;
}

// Portable 64x64->hi64 signed multiply (matches ARM64 `smulh` with ZERO __int128).
ACNH_ALWAYS_INLINE int64_t t42_smulh64(int64_t a, int64_t b) {
    uint64_t ua = (uint64_t)a;
    uint64_t ub = (uint64_t)b;
    uint64_t a_lo = (uint32_t)ua;
    uint64_t a_hi = ua >> 32;
    uint64_t b_lo = (uint32_t)ub;
    uint64_t b_hi = ub >> 32;

    uint64_t p00 = a_lo * b_lo;
    uint64_t p01 = a_lo * b_hi;
    uint64_t p10 = a_hi * b_lo;
    uint64_t p11 = a_hi * b_hi;

    uint64_t mid = (p00 >> 32) + (uint32_t)p01 + (uint32_t)p10;
    uint64_t hi  = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
    if (a < 0) hi -= ub;
    if (b < 0) hi -= ua;
    return (int64_t)hi;
}

// Exact ARM64 `ldarb` acquire-load byte without lwarx/stwcx.
ACNH_ALWAYS_INLINE uint8_t t42_ldarb(const uint8_t *m, uint32_t a) {
    uint8_t v = m_ld8(m, a);
#if defined(__PPC__) && !defined(__PPC64__)
    __asm__ volatile("isync" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
    return v;
}

// Out-of-line exclusive 32-bit RMW helpers (delegates to cpu_atomics.c on Wii U -> 0 lwarx in this TU).
ACNH_ALWAYS_INLINE uint32_t t42_excl_or32(Cpu *c, uint32_t addr, uint32_t mask_and, uint32_t mask_or) {
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t old_v;
    do {
        old_v = (uint32_t)ldx32(c, (uint64_t)addr);
    } while (stx32(c, (uint64_t)addr, (uint64_t)((old_v & mask_and) | mask_or)) != 0u);
    return old_v;
#else
    uint32_t old_v = m_ld32(c->mem, addr);
    m_st32(c->mem, addr, (old_v & mask_and) | mask_or);
    return old_v;
#endif
}

ACNH_ALWAYS_INLINE void t42_excl_store32(Cpu *c, uint32_t addr, uint32_t val) {
#ifndef GAME_HOT_HLE_STANDALONE
    do {
        (void)ldx32(c, (uint64_t)addr);
    } while (stx32(c, (uint64_t)addr, (uint64_t)val) != 0u);
#else
    m_st32(c->mem, addr, val);
#endif
}

ACNH_ALWAYS_INLINE uint32_t t42_excl_inc32(Cpu *c, uint32_t addr) {
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t old_v;
    do {
        old_v = (uint32_t)ldx32(c, (uint64_t)addr);
    } while (stx32(c, (uint64_t)addr, (uint64_t)(old_v + 1u)) != 0u);
    return old_v;
#else
    uint32_t old_v = m_ld32(c->mem, addr);
    m_st32(c->mem, addr, old_v + 1u);
    return old_v;
#endif
}

ACNH_ALWAYS_INLINE void t42_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    guest_call(c, target);
    c->x[30] = saved_lr;
}

ACNH_ALWAYS_INLINE void t42_tailcall(Cpu *c, uint64_t target) {
    guest_call(c, target);
}

// ============================================================================
// Weak fallback definitions for cross-TU HLE direct calls (0 undef weak relocs!)
// Overridden automatically at link time by strong definitions in kernel.c / sibling TUs.
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE

#define T42_WEAK_FALLBACK(sym, pc_u64) \
    __attribute__((weak)) void sym(Cpu *c) { \
        c->pc = (pc_u64); \
        rt_dispatch(c); \
    }

T42_WEAK_FALLBACK(hle_sead_cs_lock,                  0x029a25a0ull)
T42_WEAK_FALLBACK(hle_sead_cs_unlock,                0x029a25c0ull)
T42_WEAK_FALLBACK(hle_nn_os_get_current_core_number, 0x050cd3f0ull)
T42_WEAK_FALLBACK(hle_game_014db9d0,                0x014db9d0ull)
T42_WEAK_FALLBACK(hle_game_01bc5af0,                0x01bc5af0ull)
T42_WEAK_FALLBACK(hle_game_01bc82f0,                0x01bc82f0ull)
T42_WEAK_FALLBACK(hle_game_01e66950,                0x01e66950ull)
T42_WEAK_FALLBACK(hle_game_01fe8ab0,                0x01fe8ab0ull)
T42_WEAK_FALLBACK(hle_game_026500d0,                0x026500d0ull)
T42_WEAK_FALLBACK(hle_game_029a2a80,                0x029a2a80ull)
T42_WEAK_FALLBACK(hle_game_029a2a90,                0x029a2a90ull)
T42_WEAK_FALLBACK(hle_game_029a6380,                0x029a6380ull)
T42_WEAK_FALLBACK(hle_game_029a9960,                0x029a9960ull)
T42_WEAK_FALLBACK(hle_game_029aa0e0,                0x029aa0e0ull)
T42_WEAK_FALLBACK(hle_game_02adea80,                0x02adea80ull)
T42_WEAK_FALLBACK(hle_game_02ae3d90,                0x02ae3d90ull)
T42_WEAK_FALLBACK(hle_game_02f068d0,                0x02f068d0ull)
T42_WEAK_FALLBACK(hle_game_02f06900,                0x02f06900ull)
T42_WEAK_FALLBACK(hle_game_03200b70,                0x03200b70ull)
T42_WEAK_FALLBACK(hle_game_03201820,                0x03201820ull)
// Wave L6 direct weak call into t48_wave_l_nonamc.c
T42_WEAK_FALLBACK(hle_game_01b27880,                0x01b27880ull)
#undef T42_WEAK_FALLBACK

ACNH_ALWAYS_INLINE void t42_call_hle(Cpu *c, void (*fn)(Cpu *), uint64_t pc, uint64_t ret_lr) {
    (void)pc;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}

ACNH_ALWAYS_INLINE void t42_tailcall_hle(Cpu *c, void (*fn)(Cpu *), uint64_t pc) {
    (void)pc;
    fn(c);
}

static inline int t42_va_ok(uint64_t va, uint64_t len) {
#if defined(GUEST_LO) && defined(GUEST_HI)
    return (va >= GUEST_LO && len <= GUEST_HI && va <= GUEST_HI - len &&
            (g_guest_arena_size == 0u || (va - GUEST_LO) + len <= (uint64_t)g_guest_arena_size));
#else
    return (va >= 0x03200000ull && len <= 0x37800000ull && va <= 0x37800000ull - len);
#endif
}

static inline int t42_ev_active(const uint8_t *m) {
    if (!t42_va_ok(0x042d3d98ull, 8ull)) return 0;
    uint64_t efm_slot = m_ld64(m, 0x042d3d98u);
    if (!t42_va_ok(efm_slot, 8ull)) return 0;
    uint64_t efm = m_ld64(m, (uint32_t)efm_slot);
    if (!t42_va_ok(efm, 0x1da8ull)) return 0;
    return (m_ld64(m, (uint32_t)efm + 0x1da0u) != 0ull) ? 1 : 0;
}

#else

__attribute__((weak)) void hle_nn_os_get_current_core_number(Cpu *c) {
    c->x[0] = 0ull;
}

#define t42_call_hle(c, fn, pc, ret_lr) t42_call((c), (pc), (ret_lr))
#define t42_tailcall_hle(c, fn, pc)     t42_tailcall((c), (pc))

#endif

// Forward declarations for intra-TU direct calls
void hle_game_01665440(Cpu *c);
void hle_game_01711980(Cpu *c);
void hle_game_01723de0(Cpu *c);
void hle_game_0173bc60(Cpu *c);
void hle_game_01765eb0(Cpu *c);
void hle_game_0178dce0(Cpu *c);
void hle_game_0179fab0(Cpu *c);
void hle_game_02a9c600(Cpu *c);
void hle_game_01667160(Cpu *c);
void hle_game_02c75710(Cpu *c);
void hle_game_02c765c0(Cpu *c);
void hle_game_02c76600(Cpu *c);
void hle_game_02efe540(Cpu *c);
void hle_game_029a4eb0(Cpu *c);
void hle_game_029a6d50(Cpu *c);
void hle_game_029a9e20(Cpu *c);
void hle_game_02a25050(Cpu *c);
void hle_game_02a25090(Cpu *c);
void hle_game_01b2c9d0(Cpu *c);
void hle_game_02685ec0(Cpu *c);
void hle_game_02dcb3d0(Cpu *c);
void hle_game_02dcb290(Cpu *c);
void hle_game_02ef2e40(Cpu *c);
void hle_game_01ee9640(Cpu *c);
void hle_game_01565070(Cpu *c);
void hle_game_0154f3b0(Cpu *c);
void hle_game_01b2a650(Cpu *c);
void hle_game_01b2bd60(Cpu *c);
void hle_game_01b2b400(Cpu *c);
void hle_game_01b2fa00(Cpu *c);
void hle_game_01af8650(Cpu *c);
void hle_game_01575070(Cpu *c);
void hle_game_01573350(Cpu *c);
void hle_game_02967c40(Cpu *c);
void hle_game_02967c60(Cpu *c);
// Wave N Arch 1 E3 (7 PCs): Step #16e 0x01b25900 leaves (STRICTLY Core-1-only)
void hle_game_01e7a130(Cpu *c);
void hle_game_01b27900(Cpu *c);
void hle_game_01b2c3e0(Cpu *c);
void hle_game_01af2fd0(Cpu *c);
void hle_game_01b2b2c0(Cpu *c);
void hle_game_01af2fc0(Cpu *c);
void hle_game_01af30f0(Cpu *c);

// ============================================================================
// Section A — Priority 1: PLT & Micro-Leaf Sweep (6 PCs)
// ============================================================================

// 1. 0x031fe290 (2i, 0.75% PC): add x0, x0, #0x80; b 0x029a25c0 (sead::CS::unlock)
ACNH_HOT void hle_game_031fe290(Cpu *c) {
    c->x[0] += 0x80ull;
    t42_tailcall_hle(c, hle_sead_cs_unlock, 0x029a25c0ull);
}

// 2. 0x031fe280 (2i): add x0, x0, #0x80; b 0x029a25a0 (sead::CS::lock)
ACNH_HOT void hle_game_031fe280(Cpu *c) {
    c->x[0] += 0x80ull;
    t42_tailcall_hle(c, hle_sead_cs_lock, 0x029a25a0ull);
}

// 3. 0x029b9890 (3i, 0.70% PC): ldrb w8, [x0, #0x17c]; and w0, w8, #1; ret
ACNH_HOT void hle_game_029b9890(Cpu *c) {
    c->x[0] = (uint64_t)(m_ld8(c->mem, (uint32_t)c->x[0] + 0x17cu) & 1u);
}

// 4. 0x02c40b30 (9i, 0.28% PC): Handle::isValid
ACNH_HOT void hle_game_02c40b30(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint64_t obj  = m_ld64(m, self + 0xa8u);
    if (obj == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t gen_a = m_ld32(m, self + 0xb0u);
    uint32_t gen_b = m_ld32(m, (uint32_t)obj + 0x34u);
    c->x[0] = (gen_a == gen_b) ? 1ull : 0ull;
}

// 5. 0x0320e5c0 (4i PLT, 1.09% PC): nn::os::GetTlsValue (exact kernel.c:2592 inline!)
ACNH_HOT void hle_game_0320e5c0(Cpu *c) {
    const uint8_t *m = c->mem;
#ifndef GAME_HOT_HLE_STANDALONE
    const KThread *kt = (const KThread *)c->thread;
    uint32_t ttype    = (kt && kt->nn_ttype_ga)
                            ? (uint32_t)kt->nn_ttype_ga
                            : m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u);
#else
    uint32_t ttype = m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u);
#endif
    c->x[0] = m_ld64(m, ttype + 0x80u + ((uint32_t)c->x[0] << 3));
}

// 6. 0x0320e5e0 (4i PLT): nn::os::GetCurrentCoreNumber
ACNH_HOT void hle_game_0320e5e0(Cpu *c) {
    hle_nn_os_get_current_core_number(c);
}

// ============================================================================
// Section B — Priority 2: `outside` #1 Monster 0x02c5cdb0 Family (14 dispatchers)
//             + All 7 Active vfn_40 Listeners + 0x02a9c560/0x02a9c600/0x01667160 (24 PCs)
// ============================================================================

// Verified 1-insn `ret` (0xd65f03c0) PCs per RenderPass listener vtable slot.
// NEVER reads m_ld32 below GUEST_LO = 0x03200000 (100% Real Wii U safe!).
ACNH_ALWAYS_INLINE int t42_is_rp_v40_noop(uint64_t fn) {
    return fn == 0x01712270ull || fn == 0x01663430ull || fn == 0x01736df0ull ||
           fn == 0x01748b90ull || fn == 0x01763200ull || fn == 0x01791070ull ||
           fn == 0x01797560ull || fn == 0x0179ce90ull;
}

ACNH_ALWAYS_INLINE int t42_is_rp_v48_noop(uint64_t fn) {
    return fn == 0x01660db0ull || fn == 0x0178df20ull || fn == 0x01791640ull ||
           fn == 0x01797c30ull || fn == 0x0179cf20ull || fn == 0x017a20b0ull;
}

ACNH_ALWAYS_INLINE int t42_is_rp_v50_noop(uint64_t fn) {
    return fn == 0x01660dc0ull || fn == 0x016633a0ull || fn == 0x01666040ull ||
           fn == 0x01711720ull;
}

ACNH_ALWAYS_INLINE int t42_is_rp_v58_noop(uint64_t fn) {
    return fn == 0x01660dd0ull || fn == 0x01666030ull || fn == 0x01711970ull ||
           fn == 0x01737110ull || fn == 0x01748ba0ull || fn == 0x017636c0ull ||
           fn == 0x0178df10ull || fn == 0x01791630ull || fn == 0x01797c20ull ||
           fn == 0x017a0c60ull || fn == 0x017a20a0ull;
}

ACNH_ALWAYS_INLINE int t42_is_rp_v70_noop(uint64_t fn) {
    return fn == 0x01660e00ull || fn == 0x01663450ull || fn == 0x01666110ull ||
           fn == 0x01711a10ull || fn == 0x01738210ull || fn == 0x0173c040ull ||
           fn == 0x01757c00ull || fn == 0x01764210ull || fn == 0x01791dc0ull ||
           fn == 0x01797f50ull || fn == 0x0179dd10ull || fn == 0x017a0cf0ull;
}

// 7. 0x02c5cb60 (23i): RenderPass::notify_v10(x1, x2)
ACNH_HOT void hle_game_02c5cb60(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t self = c->x[0];
    uint64_t head = self + 0x10ull;
    uint64_t cur  = m_ld64(m, (uint32_t)self + 0x18u);
    if (cur == head) return;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;
    uint64_t a1 = c->x[1];
    uint64_t a2 = c->x[2];
    do {
        uint64_t obj = m_ld64(m, (uint32_t)cur + 0x10u);
        uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x10u);
        if (fn != 0x01660d70ull) {
            c->x[0] = obj;
            c->x[1] = a1;
            c->x[2] = a2;
            t42_call(c, fn, 0x02c5cba0ull);
        }
        cur = m_ld64(m, (uint32_t)cur + 8u);
    } while (cur != head);
    c->sp = saved_sp;
}

// 8. 0x02c5cbc0 (23i): RenderPass::notify_v18(x1, x2)
ACNH_HOT void hle_game_02c5cbc0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t self = c->x[0];
    uint64_t head = self + 0x10ull;
    uint64_t cur  = m_ld64(m, (uint32_t)self + 0x18u);
    if (cur == head) return;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;
    uint64_t a1 = c->x[1];
    uint64_t a2 = c->x[2];
    do {
        uint64_t obj = m_ld64(m, (uint32_t)cur + 0x10u);
        uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x18u);
        if (fn != 0x01660d80ull) {
            c->x[0] = obj;
            c->x[1] = a1;
            c->x[2] = a2;
            t42_call(c, fn, 0x02c5cc00ull);
        }
        cur = m_ld64(m, (uint32_t)cur + 8u);
    } while (cur != head);
    c->sp = saved_sp;
}

// 9. 0x02c5cc20 (23i): RenderPass::notify_v20(x1, x2)
ACNH_HOT void hle_game_02c5cc20(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t self = c->x[0];
    uint64_t head = self + 0x10ull;
    uint64_t cur  = m_ld64(m, (uint32_t)self + 0x18u);
    if (cur == head) return;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;
    uint64_t a1 = c->x[1];
    uint64_t a2 = c->x[2];
    do {
        uint64_t obj = m_ld64(m, (uint32_t)cur + 0x10u);
        uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x20u);
        if (fn != 0x01660d90ull) {
            c->x[0] = obj;
            c->x[1] = a1;
            c->x[2] = a2;
            t42_call(c, fn, 0x02c5cc60ull);
        }
        cur = m_ld64(m, (uint32_t)cur + 8u);
    } while (cur != head);
    c->sp = saved_sp;
}

// 10. 0x02c5cc80 (23i): RenderPass::notify_v28(x1, w2 & 1)
ACNH_HOT void hle_game_02c5cc80(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t self = c->x[0];
    uint64_t head = self + 0x10ull;
    uint64_t cur  = m_ld64(m, (uint32_t)self + 0x18u);
    if (cur == head) return;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;
    uint64_t a1 = c->x[1];
    uint64_t a2 = c->x[2] & 1ull;
    do {
        uint64_t obj = m_ld64(m, (uint32_t)cur + 0x10u);
        uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x28u);
        if (fn != 0x01660da0ull) {
            c->x[0] = obj;
            c->x[1] = a1;
            c->x[2] = a2;
            t42_call(c, fn, 0x02c5ccc0ull);
        }
        cur = m_ld64(m, (uint32_t)cur + 8u);
    } while (cur != head);
    c->sp = saved_sp;
}

// 11. 0x02c5cce0 (23i): RenderPass::notify_v30(w1, x2)
ACNH_HOT void hle_game_02c5cce0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t self = c->x[0];
    uint64_t head = self + 0x10ull;
    uint64_t cur  = m_ld64(m, (uint32_t)self + 0x18u);
    if (cur == head) return;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;
    uint64_t a1 = (uint64_t)(uint32_t)c->x[1];
    uint64_t a2 = c->x[2];
    do {
        uint64_t obj = m_ld64(m, (uint32_t)cur + 0x10u);
        uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x30u);
        if (fn != 0x01663650ull) {
            c->x[0] = obj;
            c->x[1] = a1;
            c->x[2] = a2;
            t42_call(c, fn, 0x02c5cd20ull);
        }
        cur = m_ld64(m, (uint32_t)cur + 8u);
    } while (cur != head);
    c->sp = saved_sp;
}

// 12. 0x02c5cd40 (27i): RenderPass::notify_v38(w1, x2, x3)
ACNH_HOT void hle_game_02c5cd40(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t self = c->x[0];
    uint64_t head = self + 0x10ull;
    uint64_t cur  = m_ld64(m, (uint32_t)self + 0x18u);
    if (cur == head) return;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;
    uint64_t a1 = (uint64_t)(uint32_t)c->x[1];
    uint64_t a2 = c->x[2];
    uint64_t a3 = c->x[3];
    do {
        uint64_t obj = m_ld64(m, (uint32_t)cur + 0x10u);
        uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x38u);
        if (fn != 0x01663660ull) {
            c->x[0] = obj;
            c->x[1] = a1;
            c->x[2] = a2;
            c->x[3] = a3;
            t42_call(c, fn, 0x02c5cd8cull);
        }
        cur = m_ld64(m, (uint32_t)cur + 8u);
    } while (cur != head);
    c->sp = saved_sp;
}

// 13. 0x02c5cdb0 (29i, 2.56% INCL = #1 outside monster!): RenderPass::notify_v40(x1, w2, x3, x4)
//     Skips all 8 verified 1-insn `ret` listeners in 2 cycles and direct-calls all 7 active listeners!
ACNH_HOT void hle_game_02c5cdb0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t self = c->x[0];
    uint64_t head = self + 0x10ull;
    uint64_t cur  = m_ld64(m, (uint32_t)self + 0x18u);
    if (cur == head) return;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;
    uint64_t a1 = c->x[1];
    uint64_t a2 = (uint64_t)(uint32_t)c->x[2];
    uint64_t a3 = c->x[3];
    uint64_t a4 = c->x[4];
    do {
        uint64_t obj = m_ld64(m, (uint32_t)cur + 0x10u);
        uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x40u);
        if (!t42_is_rp_v40_noop(fn)) {
            c->x[0] = obj;
            c->x[1] = a1;
            c->x[2] = a2;
            c->x[3] = a3;
            c->x[4] = a4;
#ifndef GAME_HOT_HLE_STANDALONE
            switch ((uint32_t)fn) {
                case 0x01665440u: t42_call_hle(c, hle_game_01665440, fn, 0x02c5ce04ull); break;
                case 0x01711980u: t42_call_hle(c, hle_game_01711980, fn, 0x02c5ce04ull); break;
                case 0x01723de0u: t42_call_hle(c, hle_game_01723de0, fn, 0x02c5ce04ull); break;
                case 0x0173bc60u: t42_call_hle(c, hle_game_0173bc60, fn, 0x02c5ce04ull); break;
                case 0x01765eb0u: t42_call_hle(c, hle_game_01765eb0, fn, 0x02c5ce04ull); break;
                case 0x0178dce0u: t42_call_hle(c, hle_game_0178dce0, fn, 0x02c5ce04ull); break;
                case 0x0179fab0u: t42_call_hle(c, hle_game_0179fab0, fn, 0x02c5ce04ull); break;
                default:          t42_call(c, fn, 0x02c5ce04ull); break;
            }
#else
            t42_call(c, fn, 0x02c5ce04ull);
#endif
        }
        cur = m_ld64(m, (uint32_t)cur + 8u);
    } while (cur != head);
    c->sp = saved_sp;
}

// 14. 0x02c5ce30 (29i): RenderPass::notify_v48(x1, w2, x3, x4)
ACNH_HOT void hle_game_02c5ce30(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t self = c->x[0];
    uint64_t head = self + 0x10ull;
    uint64_t cur  = m_ld64(m, (uint32_t)self + 0x18u);
    if (cur == head) return;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;
    uint64_t a1 = c->x[1];
    uint64_t a2 = (uint64_t)(uint32_t)c->x[2];
    uint64_t a3 = c->x[3];
    uint64_t a4 = c->x[4];
    do {
        uint64_t obj = m_ld64(m, (uint32_t)cur + 0x10u);
        uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x48u);
        if (!t42_is_rp_v48_noop(fn)) {
            c->x[0] = obj;
            c->x[1] = a1;
            c->x[2] = a2;
            c->x[3] = a3;
            c->x[4] = a4;
            t42_call(c, fn, 0x02c5ce84ull);
        }
        cur = m_ld64(m, (uint32_t)cur + 8u);
    } while (cur != head);
    c->sp = saved_sp;
}

// 15. 0x02c5ceb0 (29i): RenderPass::notify_v50(x1, w2, x3, x4)
ACNH_HOT void hle_game_02c5ceb0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t self = c->x[0];
    uint64_t head = self + 0x10ull;
    uint64_t cur  = m_ld64(m, (uint32_t)self + 0x18u);
    if (cur == head) return;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;
    uint64_t a1 = c->x[1];
    uint64_t a2 = (uint64_t)(uint32_t)c->x[2];
    uint64_t a3 = c->x[3];
    uint64_t a4 = c->x[4];
    do {
        uint64_t obj = m_ld64(m, (uint32_t)cur + 0x10u);
        uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x50u);
        if (!t42_is_rp_v50_noop(fn)) {
            c->x[0] = obj;
            c->x[1] = a1;
            c->x[2] = a2;
            c->x[3] = a3;
            c->x[4] = a4;
            t42_call(c, fn, 0x02c5cf04ull);
        }
        cur = m_ld64(m, (uint32_t)cur + 8u);
    } while (cur != head);
    c->sp = saved_sp;
}

// 16. 0x02c5cf30 (29i): RenderPass::notify_v58(x1, w2, x3, x4)
ACNH_HOT void hle_game_02c5cf30(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t self = c->x[0];
    uint64_t head = self + 0x10ull;
    uint64_t cur  = m_ld64(m, (uint32_t)self + 0x18u);
    if (cur == head) return;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;
    uint64_t a1 = c->x[1];
    uint64_t a2 = (uint64_t)(uint32_t)c->x[2];
    uint64_t a3 = c->x[3];
    uint64_t a4 = c->x[4];
    do {
        uint64_t obj = m_ld64(m, (uint32_t)cur + 0x10u);
        uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x58u);
        if (!t42_is_rp_v58_noop(fn)) {
            c->x[0] = obj;
            c->x[1] = a1;
            c->x[2] = a2;
            c->x[3] = a3;
            c->x[4] = a4;
            t42_call(c, fn, 0x02c5cf84ull);
        }
        cur = m_ld64(m, (uint32_t)cur + 8u);
    } while (cur != head);
    c->sp = saved_sp;
}

// 17. 0x02c5cfb0 (29i): RenderPass::notify_v60(x1, w2, x3, x4)
ACNH_HOT void hle_game_02c5cfb0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t self = c->x[0];
    uint64_t head = self + 0x10ull;
    uint64_t cur  = m_ld64(m, (uint32_t)self + 0x18u);
    if (cur == head) return;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;
    uint64_t a1 = c->x[1];
    uint64_t a2 = (uint64_t)(uint32_t)c->x[2];
    uint64_t a3 = c->x[3];
    uint64_t a4 = c->x[4];
    do {
        uint64_t obj = m_ld64(m, (uint32_t)cur + 0x10u);
        uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x60u);
        if (fn != 0x01660de0ull && fn != 0x01797c40ull) {
            c->x[0] = obj;
            c->x[1] = a1;
            c->x[2] = a2;
            c->x[3] = a3;
            c->x[4] = a4;
            t42_call(c, fn, 0x02c5d004ull);
        }
        cur = m_ld64(m, (uint32_t)cur + 8u);
    } while (cur != head);
    c->sp = saved_sp;
}

// 18. 0x02c5d030 (21i): RenderPass::notify_v68(x1)
ACNH_HOT void hle_game_02c5d030(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t self = c->x[0];
    uint64_t head = self + 0x10ull;
    uint64_t cur  = m_ld64(m, (uint32_t)self + 0x18u);
    if (cur == head) return;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;
    uint64_t a1 = c->x[1];
    do {
        uint64_t obj = m_ld64(m, (uint32_t)cur + 0x10u);
        uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x68u);
        if (fn != 0x01660df0ull && fn != 0x0178e2f0ull) {
            c->x[0] = obj;
            c->x[1] = a1;
            t42_call(c, fn, 0x02c5d068ull);
        }
        cur = m_ld64(m, (uint32_t)cur + 8u);
    } while (cur != head);
    c->sp = saved_sp;
}

// 19. 0x02c5d090 (23i): RenderPass::notify_v70(x1, x2)
ACNH_HOT void hle_game_02c5d090(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t self = c->x[0];
    uint64_t head = self + 0x10ull;
    uint64_t cur  = m_ld64(m, (uint32_t)self + 0x18u);
    if (cur == head) return;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;
    uint64_t a1 = c->x[1];
    uint64_t a2 = c->x[2];
    do {
        uint64_t obj = m_ld64(m, (uint32_t)cur + 0x10u);
        uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x70u);
        if (!t42_is_rp_v70_noop(fn)) {
            c->x[0] = obj;
            c->x[1] = a1;
            c->x[2] = a2;
            t42_call(c, fn, 0x02c5d0d0ull);
        }
        cur = m_ld64(m, (uint32_t)cur + 8u);
    } while (cur != head);
    c->sp = saved_sp;
}

// 20. 0x02c5d0f0 (21i): RenderPass::notify_v78(x1)
ACNH_HOT void hle_game_02c5d0f0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t self = c->x[0];
    uint64_t head = self + 0x10ull;
    uint64_t cur  = m_ld64(m, (uint32_t)self + 0x18u);
    if (cur == head) return;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;
    uint64_t a1 = c->x[1];
    do {
        uint64_t obj = m_ld64(m, (uint32_t)cur + 0x10u);
        uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x78u);
        if (fn != 0x01660e10ull) {
            c->x[0] = obj;
            c->x[1] = a1;
            t42_call(c, fn, 0x02c5d128ull);
        }
        cur = m_ld64(m, (uint32_t)cur + 8u);
    } while (cur != head);
    c->sp = saved_sp;
}

// 21. 0x01665440 (44i): Active RenderPass vfn_40 listener #1
ACNH_HOT void hle_game_01665440(Cpu *c) {
    uint8_t *m = c->mem;
    if ((uint32_t)c->x[2] != 0u) return;
    uint64_t x19 = c->x[0];
    if (m_ld8(m, (uint32_t)x19 + 0x38u) == 0u) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0xd0ull);
    c->sp             = (uint64_t)sp32;
    uint64_t x22 = c->x[1];
    uint64_t x21 = c->x[3];
    uint64_t x20 = c->x[4];

    uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0xc0u);
    c->x[0] = x19;
    t42_call(c, vfn, 0x01665494ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = x19;
        c->x[1] = x22;
        c->x[2] = x21;
        c->x[3] = x20;
        t42_call(c, 0x016654f0ull, 0x016654acull);
        m_st64(m, (uint32_t)x20 + 0xd8u, x19 + 0x338ull);
        int32_t cnt = (int32_t)m_ld32(m, (uint32_t)x19 + 0x790u);
        if (cnt >= 1) {
            int32_t i = 0;
            do {
                c->x[0] = (uint64_t)(sp32 + 8u);
                c->x[1] = 0x03955fb2ull;
                c->x[2] = (uint64_t)(uint32_t)i;
                t42_call(c, 0x010568c0ull, 0x016654dcull);
                cnt = (int32_t)m_ld32(m, (uint32_t)x19 + 0x790u);
                i++;
            } while (i < cnt);
        }
    }
    c->sp = saved_sp;
}

// 22. 0x01711980 (26i): Active RenderPass vfn_40 listener #2
ACNH_HOT void hle_game_01711980(Cpu *c) {
    const uint8_t *m = c->mem;
    if ((uint32_t)c->x[2] != 0u) return;
    uint64_t x21 = c->x[0];
    if (m_ld8(m, (uint32_t)x21 + 0x38u) == 0u) return;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;
    uint64_t x20 = c->x[1];
    uint64_t x19 = c->x[4];

    uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)x21) + 0xc0u);
    c->x[0] = x21;
    t42_call(c, vfn, 0x017119c8ull);
    c->sp = saved_sp;
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = x21;
        c->x[1] = x20;
        c->x[3] = x19;
        t42_tailcall(c, 0x01711730ull);
    }
}

// 23. 0x01723de0 (34i): Active RenderPass vfn_40 listener #3
ACNH_HOT void hle_game_01723de0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    if (m_ld8(m, (uint32_t)x19 + 0x38u) == 0u) return;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;
    uint64_t x20 = c->x[1];
    uint32_t w21 = (uint32_t)c->x[2];

    uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0xc0u);
    c->x[0] = x19;
    t42_call(c, vfn, 0x01723e10ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0c48u));
        t42_call(c, 0x02c75140ull, 0x01723e24ull);
        if (w21 == 0u && (c->x[0] & 1ull) != 0ull) {
            c->x[0] = x19; c->x[1] = x20;
            t42_call(c, 0x01723e70ull, 0x01723e38ull);
            c->x[0] = x19; c->x[1] = x20;
            t42_call(c, 0x01724000ull, 0x01723e44ull);
            c->x[0] = x19; c->x[1] = x20;
            t42_call(c, 0x01724550ull, 0x01723e50ull);
            m_st16(m, (uint32_t)x19 + 0xe08u, 0x0101u);
        }
    }
    c->sp = saved_sp;
}

// 24. 0x0173bc60 (29i, pure leaf): Active RenderPass vfn_40 listener #4
ACNH_HOT void hle_game_0173bc60(Cpu *c) {
    uint8_t *m = c->mem;
    if ((uint32_t)c->x[2] != 0u) return;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t x3   = (uint32_t)c->x[3];
    uint32_t x4   = (uint32_t)c->x[4];

    m_st64(m, self + 0x800u, 0ull);
    m_st64(m, self + 0x7f8u, 0ull);
    m_st64(m, self + 0x7f0u, 0ull);
    m_st64(m, self + 0x7e8u, 0ull);
    m_st64(m, self + 0x7e0u, 0ull);
    m_st64(m, self + 0x7d8u, 0ull);

    uint32_t x8 = m_ldp32(m, x3 + 0x3468u);
    uint32_t idx1 = m_ld8(m, x4 + 8u);
    uint32_t base1 = m_ldp32(m, x8 + 0x10u);
    uint32_t lim1  = m_ld32(m, x8 + 8u);
    uint32_t elem1 = (lim1 > idx1) ? (base1 + idx1 * 0x2558u) : base1;
    m_st32(m, elem1 + 4u, m_ld32(m, elem1 + 4u) | 0x1000u);

    uint32_t idx2 = m_ld8(m, x4 + 8u);
    uint32_t lim2  = m_ld32(m, x8 + 8u);
    uint32_t base2 = m_ldp32(m, x8 + 0x10u);
    uint32_t elem2 = (lim2 > idx2) ? (base2 + idx2 * 0x2558u) : base2;
    m_st32(m, elem2 + 4u, m_ld32(m, elem2 + 4u) | 0x800u);
}

// 25. 0x01765eb0 (59i): Active RenderPass vfn_40 listener #5
ACNH_HOT void hle_game_01765eb0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t w2  = (uint32_t)c->x[2];
    if (w2 != 0u && w2 != 1u) return;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    if (w2 == 0u) {
        if (m_ld8(m, (uint32_t)x19 + 0x38u) != 0u) {
            uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0xc0u);
            c->x[0] = x19;
            t42_call(c, vfn, 0x01765ee8ull);
            if ((c->x[0] & 1ull) != 0ull) {
                uint32_t wmgr_slot = m_ldp32(m, 0x042d0780u);
                uint32_t wmgr = m_ldp32(m, wmgr_slot);
                if ((int32_t)m_ld32(m, wmgr + 0x140u) >= 2) {
                    c->x[0] = x19;
                    t42_call(c, 0x0176bf10ull, 0x01765f0cull);
                    if ((uint32_t)c->x[0] == 0u) {
                        c->x[0] = m_ld64(m, wmgr_slot);
                        c->x[1] = 0ull;
                        t42_call(c, 0x01794f30ull, 0x01765f1cull);
                        uint32_t dst = m_ldp32(m, (uint32_t)c->x[0] + 0x4b10u);
                        m_st64(m, dst + 0xe48u, x19 + 0x2b0ull);
                    }
                }
            }
        }
    } else {
        uint64_t x21 = c->x[1];
        uint64_t x20 = c->x[4];
        c->x[0] = x19 + 0x680ull;
        t42_call(c, 0x017998e0ull, 0x01765f48ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = x19;
            c->x[1] = x21;
            c->x[3] = x20;
            t42_call(c, 0x01765fa0ull, 0x01765f5cull);
        }
        if (m_ld8(m, (uint32_t)x19 + 0x38u) != 0u) {
            uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0xc0u);
            c->x[0] = x19;
            t42_call(c, vfn, 0x01765f74ull);
            if ((c->x[0] & 1ull) != 0ull) {
                uint64_t p2b0 = x19 + 0x2b0ull;
                c->x[0] = p2b0;
                c->x[1] = m_ld64(m, (uint32_t)x19 + 0x2a8u);
                t42_call(c, 0x029d9c00ull, 0x01765f88ull);
                m_st64(m, (uint32_t)x20 + 0xc8u, p2b0);
            }
        }
    }
    c->sp = saved_sp;
}

// 26. 0x0178dce0 (13i): Active RenderPass vfn_40 listener #6
ACNH_HOT void hle_game_0178dce0(Cpu *c) {
    uint8_t *m = c->mem;
    if ((uint32_t)c->x[2] != 0u) return;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;
    uint64_t x20 = c->x[0];
    uint64_t x19 = c->x[4];
    t42_call(c, 0x0178dd20ull, 0x0178dd00ull);
    m_st64(m, (uint32_t)x19 + 0x40u, x20 + 0x348ull);
    c->sp = saved_sp;
}

// 27. 0x0179fab0 (40i): Active RenderPass vfn_40 listener #7
ACNH_HOT void hle_game_0179fab0(Cpu *c) {
    uint8_t *m = c->mem;
    if ((uint32_t)c->x[2] != 0u) return;
    uint64_t x20 = c->x[0];
    if (m_ld8(m, (uint32_t)x20 + 0x38u) == 0u) return;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;
    uint64_t x21 = c->x[1];
    uint64_t x19 = c->x[4];

    uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0xc0u);
    c->x[0] = x20;
    t42_call(c, vfn, 0x0179faf8ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0780u));
        c->x[1] = 0ull;
        t42_call(c, 0x01794f30ull, 0x0179fb10ull);
        if (c->x[0] != 0ull) {
            uint64_t p = m_ld64(m, (uint32_t)c->x[0] + 0x4f30u);
            if (p != 0ull) {
                uint8_t bit3 = (uint8_t)((m_ld32(m, (uint32_t)p + 0x10u) >> 3) & 1u);
                m_st8(m, (uint32_t)x20 + 0x5e0u, bit3);
            }
        }
        c->x[0] = x20;
        c->x[1] = x21;
        c->x[3] = x19;
#ifndef GAME_HOT_HLE_STANDALONE
        if (!(m_ld8(m, (uint32_t)x19 + 8u) == 0u && acnh_perf_opaque_2d_overlay_active()))
#endif
        {
            t42_call(c, 0x0179fb50ull, 0x0179fb38ull);
        }
        m_st64(m, (uint32_t)x19 + 0xe8u, x20 + 0x340ull);
    }
    c->sp = saved_sp;
}

// 28. 0x02a9c560 (37i): agl::fx/DepthShadow::draw
ACNH_HOT void hle_game_02a9c560(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x23 = c->x[0];
    if (m_ld8(m, (uint32_t)x23 + 0x48u) == 0u) return;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;
    uint64_t x22 = c->x[1];
    uint32_t w21 = (uint32_t)c->x[2];
    uint64_t x20 = c->x[3];
    uint64_t x19 = c->x[4];

    uint64_t base = m_ld64(m, (uint32_t)x23 + 0x188u);
    uint32_t cnt  = m_ld32(m, (uint32_t)x23 + 0x180u);
    uint64_t x24  = (cnt > w21) ? (base + (uint64_t)((int64_t)(int32_t)w21 * 0xdd0ll)) : base;

    t42_call_hle(c, hle_game_02a9c600, 0x02a9c600ull, 0x02a9c5acull);

    c->x[0] = x23;
    c->x[1] = x22;
    c->x[2] = (uint64_t)w21;
    c->x[4] = x24 + 0xa08ull;
    t42_call(c, 0x02a9c9c0ull, 0x02a9c5c0ull);

    c->x[0] = x23;
    c->x[1] = x22;
    c->x[2] = (uint64_t)w21;
    c->x[3] = x20;
    c->x[4] = x19;
    t42_call(c, 0x02a9ce90ull, 0x02a9c5d8ull);

    m_st8(m, (uint32_t)x24 + 0xdc8u, 1u);
    c->sp = saved_sp;
}

// 29. 0x01667160 (77i): RenderTargetColor/Depth::copyAndSetDirty
ACNH_HOT void hle_game_01667160(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint64_t x22 = c->x[1];
    uint32_t w20 = (uint32_t)c->x[2];
    uint32_t w21 = (uint32_t)c->x[3];
    uint32_t d32 = (uint32_t)x19;
    uint32_t s32 = (uint32_t)x22;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x50ull;

    // Exact copy [x1 + 0x00 .. 0x4e] -> [x0 + 0x08 .. 0x56] (0x4f bytes)
    memcpy(m + d32 + 8u, m + s32, 0x4fu);

    uint64_t x23 = x19 + 0x58ull;
    uint64_t x24 = x22 + 0x50ull;
    c->x[0] = x23;
    t42_call(c, 0x029cc190ull, 0x016671f4ull);
    c->x[0] = x23;
    c->x[1] = x24;
    t42_call(c, 0x029cc200ull, 0x01667200ull);

    m_st64(m, d32 + 0x98u, m_ld64(m, s32 + 0x90u));
    m_st32(m, d32 + 0xa0u, m_ld32(m, s32 + 0x98u));

    uint32_t flg_va = d32 + 0xd0u;
    (void)t42_excl_or32(c, flg_va, 0xfffffffbu, 4u);

    if ((uint32_t)m_ld16(m, d32 + 0xd4u) != w21) {
        (void)t42_excl_or32(c, flg_va, 0xfffffffdu, 2u);
        m_st16(m, d32 + 0xd4u, (uint16_t)w21);
    }
    if ((uint32_t)m_ld8(m, d32 + 0xd6u) != w20) {
        (void)t42_excl_or32(c, flg_va, 0xffffffffu, 1u);
        m_st8(m, d32 + 0xd6u, (uint8_t)w20);
    }

    uint64_t tail_fn = m_ld64(m, m_ldp32(m, d32) + 0x10u);
    c->x[0] = x19;
    c->sp = saved_sp;
    t42_tailcall(c, tail_fn);
}

// Helper for 0x02a9c600: acquire & release shader compile spinlock at [x24 + 0x14]
static void t42_shader_lock_sync(Cpu *c, uint64_t x24, uint64_t lr_compile, uint64_t lr_sleep) {
    uint8_t *m = c->mem;
    uint32_t lk_va = (uint32_t)x24 + 0x14u;
    uint32_t prev  = t42_excl_or32(c, lk_va, 0xffffffffu, 0x80000000u);
    if ((prev & 0x7fffffffu) != 0u) {
        if ((prev & 0x80000000u) == 0u) {
            c->x[0] = x24;
            t42_call(c, 0x029d5320ull, lr_compile);
        } else if ((m_ld32(m, lk_va) & 0x80000000u) != 0u) {
            int64_t freq = (int64_t)m_ld64(m, m_ldp32(m, 0x042d1150u));
            int64_t hi   = t42_smulh64(freq, (int64_t)0x431bde82d7b634dbull);
            uint64_t us  = (uint64_t)((hi >> 18) + (int64_t)((uint64_t)hi >> 63));
            do {
                c->x[0] = us;
                t42_call(c, 0x029a2f90ull, lr_sleep);
            } while ((m_ld32(m, lk_va) & 0x80000000u) != 0u);
        }
    }
    t42_excl_store32(c, lk_va, 0u);
}

// 30. 0x02a9c600 (237i): agl::fx/DepthShadow::drawPass1
ACNH_HOT void hle_game_02a9c600(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x21 = c->x[0];
    if (m_ld8(m, (uint32_t)x21 + 0x48u) == 0u) return;
    if ((m_ld8(m, (uint32_t)x21 + 0x380u) & 4u) != 0u) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0xf0ull);
    c->sp             = (uint64_t)sp32;
    uint32_t x29_32   = sp32 + 0xe0u;

    uint64_t x19 = c->x[1];
    uint32_t w27 = (uint32_t)c->x[2];
    uint64_t x26 = c->x[3];
    uint64_t x25 = c->x[4];

    uint64_t base = m_ld64(m, (uint32_t)x21 + 0x188u);
    uint32_t cnt  = m_ld32(m, (uint32_t)x21 + 0x180u);
    m_st64(m, x29_32 - 0x60u, 0ull);
    m_st64(m, x29_32 - 0x58u, 0x3f80000000000000ull);
    uint64_t x20 = (cnt > w27) ? (base + (uint64_t)((int64_t)(int32_t)w27 * 0xdd0ll)) : base;
    uint32_t x20_32 = (uint32_t)x20;

    uint64_t x23 = x20 + 0x8a8ull;
    uint64_t x22 = x20 + 0xa08ull;
    c->x[0] = x23;
    c->x[1] = x22;
    c->x[2] = (uint64_t)m_ld8(m, x20_32 + 0x97eu);
    c->x[3] = (uint64_t)m_ld16(m, x20_32 + 0x97cu);
    t42_call_hle(c, hle_game_01667160, 0x01667160ull, 0x02a9c680ull);

    int32_t w8 = (int32_t)m_ld32(m, x20_32 + 0x7c0u);
    int32_t w9 = (int32_t)m_ld32(m, x20_32 + 0x7c4u);
    int32_t m8 = w8 >> 31;
    int32_t m9 = w9 >> 31;
    m_stf32(m, x20_32 + 0x9a8u, (float)w8);
    m_stf32(m, x20_32 + 0x9acu, (float)w9);
    m_stf32(m, x20_32 + 0x9b0u, (float)(w8 & m8));
    m_stf32(m, x20_32 + 0x9b4u, (float)(w9 & m9));
    m_stf32(m, x20_32 + 0x9b8u, (float)(w8 & ~m8));
    m_stf32(m, x20_32 + 0x9bcu, (float)(w9 & ~m9));
    m_st64(m, x20_32 + 0x9c0u, x23);
    m_st64(m, x20_32 + 0xa00u, 0ull);

    uint64_t x24_rb = x20 + 0x9a0ull;
    c->x[0] = x24_rb;
    c->x[1] = x19;
    t42_call(c, 0x029a6140ull, 0x02a9c6e8ull);

    c->x[0] = (uint64_t)(sp32 + 8u);
    c->x[1] = x24_rb;
    t42_call(c, 0x029a9880ull, 0x02a9c6f4ull);

    c->x[0] = (uint64_t)(sp32 + 8u);
    c->x[1] = x19;
    c->x[2] = x24_rb;
    t42_call_hle(c, hle_game_029a9960, 0x029a9960ull, 0x02a9c704ull);

    c->x[0] = x23;
    c->x[1] = x19;
    t42_call(c, 0x029d1360ull, 0x02a9c710ull);

    t42_v_setf32_zero_hi(c, 0u, 1.0f);
    c->x[0] = x24_rb;
    c->x[1] = x19;
    c->x[2] = 1ull;
    c->x[3] = (uint64_t)(x29_32 - 0x60u);
    c->x[4] = 0ull;
    t42_call(c, 0x029d0a20ull, 0x02a9c72cull);

    c->x[0] = (uint64_t)(sp32 + 8u);
    t42_call(c, 0x029a62e0ull, 0x02a9c734ull);

    m_st32(m, sp32 + 0x0cu, m_ld32(m, sp32 + 0x0cu) | 1u);
    m_st32(m, sp32 + 0x30u, 0x02020505u);
    m_st16(m, sp32 + 0x08u, 0u);
    m_st16(m, sp32 + 0x34u, 0x0101u);
    c->x[0] = (uint64_t)(sp32 + 8u);
    c->x[1] = x19;
    t42_call(c, 0x029a6380ull, 0x02a9c764ull);

    uint32_t p0 = m_ldp32(m, m_ldp32(m, 0x042e8c28u));
    uint32_t p1 = m_ldp32(m, p0 + 0x10u);
    uint32_t p2 = m_ldp32(m, p1 + 0x458u);
    uint32_t p3 = m_ldp32(m, p2 + 8u);
    uint32_t bit5 = (m_ld32(m, (uint32_t)x21 + 0x380u) >> 5) & 1u;
    uint32_t sh_lim  = m_ld32(m, p3 + 0x20u);
    uint64_t sh_base = m_ld64(m, p3 + 0x28u);
    uint64_t x24_sh  = (sh_lim > bit5) ? (sh_base + (uint64_t)bit5 * 0x190ull) : sh_base;

    c->x[0] = x24_sh;
    c->x[1] = x19;
    t42_call(c, 0x029d4d90ull, 0x02a9c7a8ull);

    c->x[0] = x21;
    c->x[1] = x19;
    c->x[2] = (uint64_t)w27;
    c->x[3] = x24_sh;
    t42_call(c, 0x02a9c1f0ull, 0x02a9c7bcull);

    uint64_t tex_src = (x25 == 0ull) ? (m_ld64(m, (uint32_t)x26 + 0x20u) + 8ull) : x25;
    c->x[0] = x20;
    c->x[1] = tex_src;
    t42_call(c, 0x029d9c00ull, 0x02a9c7d4ull);

    t42_shader_lock_sync(c, x24_sh, 0x02a9c7fcull, 0x02a9c838ull);
    c->x[0] = x20;
    c->x[1] = x19;
    c->x[2] = m_ld64(m, (uint32_t)x24_sh + 0x68u);
    c->x[3] = 0xffffffffull;
    c->x[4] = 0ull;
    t42_call(c, 0x029d9dc0ull, 0x02a9c864ull);

    int64_t idx_dc0 = (int64_t)(int32_t)m_ld32(m, x20_32 + 0xdc0u);
    uint64_t x25_slot = x20 + (uint64_t)(idx_dc0 * 0x300ll) + 0x1c8ull;
    t42_shader_lock_sync(c, x24_sh, 0x02a9c898ull, 0x02a9c8d4ull);
    uint32_t sh_n   = m_ld32(m, (uint32_t)x24_sh + 0x60u);
    uint64_t sh_arr = m_ld64(m, (uint32_t)x24_sh + 0x68u);
    c->x[0] = x25_slot;
    c->x[1] = x19;
    c->x[2] = (sh_n > 1u) ? (sh_arr + 0x18ull) : sh_arr;
    c->x[3] = 0xffffffffull;
    c->x[4] = 0ull;
    t42_call(c, 0x029d9dc0ull, 0x02a9c910ull);

    t42_v_setf32_zero_hi(c, 0u, 1.0f);
    c->x[0] = m_ld64(m, m_ldp32(m, 0x0430dda0u));
    c->x[1] = x19;
    t42_call(c, 0x029ca970ull, 0x02a9c928ull);

    c->x[0] = x21 + 0x5c8ull;
    c->x[1] = x19;
    t42_call(c, 0x029db560ull, 0x02a9c934ull);

    uint32_t w24 = m_ld32(m, (uint32_t)x21 + 0x960u);
    if (w24 != 0u) {
        uint32_t w25_arg = m_ld32(m, (uint32_t)x21 + 0x944u);
        uint64_t x26_cb  = m_ld64(m, (uint32_t)x19 + 0xc0u);
        uint64_t fn1     = m_ld64(m, m_ldp32(m, 0x042e7890u));
        c->x[0] = x21 + 0x968ull;
        t42_call(c, fn1, 0x02a9c958ull);
        uint64_t fn2     = m_ld64(m, m_ldp32(m, 0x042e7898u));
        c->x[4] = c->x[0];
        c->x[0] = x26_cb;
        c->x[1] = (uint64_t)w25_arg;
        c->x[2] = (uint64_t)m_ld32(m, (uint32_t)x21 + 0x940u);
        c->x[3] = (uint64_t)w24;
        t42_call(c, fn2, 0x02a9c97cull);
    }

    c->x[0] = x23;
    c->x[1] = x19;
    t42_call(c, 0x029d1360ull, 0x02a9c988ull);

    c->x[0] = x20 + 0x7c8ull;
    c->x[1] = x22;
    t42_call(c, 0x029d9c00ull, 0x02a9c994ull);

    c->sp = saved_sp;
}

// ============================================================================
// Section C — Priority 3: `outside` Monsters 0x02c75710/65c0/5800/6600/6e20,
//             0x02efe540/6c0 Projection Chain, and 0x02b4c7c0's 5 COLD Callees (17 PCs)
// ============================================================================

// Helper for 0x02c765c0 (pure leaf: zero [x0..x0+0x8f], duplicate [[0x042d1748]] into +0x90/+0x98)
ACNH_ALWAYS_INLINE void t42_ctrl_state_clear(uint8_t *m, uint32_t dst) {
    memset(m + dst, 0, 0x90u);
    uint32_t src = m_ldp32(m, 0x042d1748u);
    uint64_t v   = m_ld64(m, src);
    m_st64(m, dst + 0x98u, v);
    m_st64(m, dst + 0x90u, v);
}

// 31. 0x02c75710 (18i, 0.93% SELF): Controller::clear (inlines pure-leaf 0x02c765c0 twice)
ACNH_HOT void hle_game_02c75710(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    t42_ctrl_state_clear(m, x19 + 8u);
    t42_ctrl_state_clear(m, x19 + 0xa8u);
    m_st32(m, x19 + 0x150u, 0u);
    m_st64(m, x19 + 0x148u, 0ull);
    m_st32(m, x19 + 0xbd4u, 0u);
    m_st16(m, x19 + 0xbd8u, 0u);
    m_st64(m, x19 + 0xc28u, 0x000000060000000cull);
}

// 32. 0x02c765c0 (15i, pure leaf): ControllerState::clear
ACNH_HOT void hle_game_02c765c0(Cpu *c) {
    t42_ctrl_state_clear(c->mem, (uint32_t)c->x[0]);
}

// 33. 0x02c75800 (34i): Controller::calcImpl (per-frame vtable[+0x38] called by 0x02c75760)
ACNH_HOT void hle_game_02c75800(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t s32 = (uint32_t)x19;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    uint64_t dev = m_ld64(m, s32 + 0xc20u);
    int connected = 0;
    if (dev != 0ull) {
        uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)dev) + 0x30u);
        c->x[0] = dev;
        t42_call(c, vfn, 0x02c75824ull);
        connected = (int)(c->x[0] & 1ull);
    }
    if (!connected) {
        c->x[0] = x19 + 8ull;
        t42_call_hle(c, hle_game_02c765c0, 0x02c765c0ull, 0x02c75830ull);
    }
    dev = m_ld64(m, s32 + 0xc20u);
    if (dev != 0ull) {
        uint32_t d32 = (uint32_t)dev;
        m_st32(m, s32 + 0x08u, m_ld32(m, d32 + 0x114u));
        m_st32(m, s32 + 0x98u, m_ld32(m, d32 + 0x120u));
        m_st32(m, s32 + 0x9cu, m_ld32(m, d32 + 0x124u));
        m_st32(m, s32 + 0xa0u, m_ld32(m, d32 + 0x128u));
        m_st32(m, s32 + 0xa4u, m_ld32(m, d32 + 0x12cu));
    }
    uint64_t p8 = x19 + 8ull;
    c->x[0] = p8;
    c->x[1] = p8;
    c->x[2] = x19 + 0x98ull;
    c->x[3] = x19 + 0xa0ull;
    c->x[4] = (uint64_t)m_ld32(m, s32 + 0xc28u);
    c->x[5] = (uint64_t)m_ld32(m, s32 + 0xc2cu);
    c->x[6] = x19 + 0xa8ull;
    c->sp = saved_sp;
    t42_tailcall_hle(c, hle_game_02c76600, 0x02c76600ull);
}

// 34. 0x02c76600 (180i, pure leaf): ControllerState::updateHoldAndRepeat
ACNH_HOT void hle_game_02c76600(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t dst  = (uint32_t)c->x[0];
    uint32_t x1   = (uint32_t)c->x[1];
    uint32_t x2   = (uint32_t)c->x[2];
    uint32_t x3   = (uint32_t)c->x[3];
    uint32_t w4   = (uint32_t)c->x[4];
    int32_t  w5   = (int32_t)(uint32_t)c->x[5];
    uint32_t x6   = (uint32_t)c->x[6];

    uint32_t hold = m_ld32(m, x1);
    m_st32(m, dst, hold);
    m_st32(m, dst + 0x90u, m_ld32(m, x2));
    m_st32(m, dst + 0x94u, m_ld32(m, x2 + 4u));
    m_st32(m, dst + 0x98u, m_ld32(m, x3));
    m_st32(m, dst + 0x9cu, m_ld32(m, x3 + 4u));

    uint32_t prev = m_ld32(m, x6);
    m_st32(m, dst + 0x84u, hold & ~prev);
    prev = m_ld32(m, x6);
    m_st32(m, dst + 0x88u, prev & ~hold);

    if (__builtin_expect((int32_t)w4 > 0, 1)) {
        if (__builtin_expect(hold == 0u, 1)) {
#ifndef GAME_HOT_HLE_STANDALONE
            if (prev != 0u) {
                memset(m + dst + 4u, 0, 128u);
            }
#else
            memset(m + dst + 4u, 0, 128u);
#endif
            m_st32(m, dst + 0x8cu, 0u);
            return;
        }

#ifndef GAME_HOT_HLE_STANDALONE
        uint32_t clr = prev & ~hold;
#else
        uint32_t clr = ~hold;
#endif
        while (clr != 0u) {
            uint32_t bit = (uint32_t)__builtin_ctz(clr);
            clr &= clr - 1u;
            m_st32(m, dst + 4u + (bit << 2), 0u);
        }

        uint32_t rep = 0u;
        uint32_t h   = hold;
        while (h != 0u) {
            uint32_t bit = (uint32_t)__builtin_ctz(h);
            h &= h - 1u;
            uint32_t off = dst + 4u + (bit << 2);
            uint32_t cnt = m_ld32(m, off) + 1u;
            m_st32(m, off, cnt);
            int set_bit;
            if (cnt == 1u || cnt == w4) {
                set_bit = 1;
            } else if ((int32_t)cnt <= (int32_t)w4) {
                set_bit = 0;
            } else {
                int32_t diff = (int32_t)(cnt - w4);
                int32_t q    = t42_sdiv32(diff, w5);
                int32_t rem  = diff - q * w5;
                set_bit = (rem == 0);
            }
            if (set_bit) {
                rep |= (1u << bit);
            }
        }
        m_st32(m, dst + 0x8cu, rep);
        return;
    }

    for (uint32_t bit = 0u; bit < 32u; bit++) {
        uint32_t off = dst + 4u + (bit << 2);
        uint32_t cnt = m_ld32(m, off);
        uint32_t next = ((hold >> bit) & 1u) ? (cnt + 1u) : 0u;
        m_st32(m, off, next);
    }

    uint32_t rep = m_ld32(m, dst + 0x8cu);
    for (uint32_t bit = 0u; bit < 32u; bit++) {
        uint32_t cnt = m_ld32(m, dst + 4u + (bit << 2));
        int set_bit;
        if (cnt == 1u || cnt == w4) {
            set_bit = 1;
        } else if ((int32_t)cnt <= (int32_t)w4) {
            set_bit = 0;
        } else {
            int32_t diff = (int32_t)(cnt - w4);
            int32_t q    = t42_sdiv32(diff, w5);
            int32_t rem  = diff - q * w5;
            set_bit = (rem == 0);
        }
        uint32_t mask = 1u << bit;
        rep = set_bit ? (rep | mask) : (rep & ~mask);
        m_st32(m, dst + 0x8cu, rep);
    }
}

// 35. 0x02c76e20 (492i): ControllerMgr::init
ACNH_HOT void hle_game_02c76e20(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint64_t x24 = c->x[1];
    uint32_t s19 = (uint32_t)x19;
    uint32_t s24 = (uint32_t)x24;

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x90ull);
    c->sp             = (uint64_t)sp32;

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d08a8u));
    t42_call(c, 0x02989270ull, 0x02c76e5cull);
    uint64_t x21_heap = c->x[0];

    // Device 1: 0x50
    c->x[0] = 0x50ull;
    t42_call(c, 0x029674b0ull, 0x02c76e68ull);
    uint64_t d1 = c->x[0];
    c->x[1] = x24;
    t42_call(c, 0x029b8bd0ull, 0x02c76e74ull);
    {
        uint64_t list = x24 + 0x170ull;
        int64_t  off  = (int64_t)(int32_t)m_ld32(m, s24 + 0x184u);
        c->x[0] = list;
        c->x[1] = d1 + (uint64_t)off;
        t42_call_hle(c, hle_game_02967c40, 0x02967c40ull, 0x02c76e88ull);
        m_st32(m, s24 + 0x180u, m_ld32(m, s24 + 0x180u) + 1u);
    }

    // Device 2: 0x8650
    c->x[0] = 0x8650ull;
    t42_call(c, 0x029674b0ull, 0x02c76e9cull);
    uint64_t d2 = c->x[0];
    c->x[1] = x24;
    c->x[2] = x21_heap;
    t42_call(c, 0x02968840ull, 0x02c76eacull);
    {
        uint64_t list = x24 + 0x170ull;
        int64_t  off  = (int64_t)(int32_t)m_ld32(m, s24 + 0x184u);
        c->x[0] = list;
        c->x[1] = d2 + (uint64_t)off;
        t42_call_hle(c, hle_game_02967c40, 0x02967c40ull, 0x02c76ebcull);
        m_st32(m, s24 + 0x180u, m_ld32(m, s24 + 0x180u) + 1u);
    }

    // Device 3: 0x1d0 (touch screen)
    {
        uint64_t disp = m_ld64(m, m_ldp32(m, 0x042d06b8u));
        uint64_t vfn  = m_ld64(m, m_ldp32(m, (uint32_t)disp) + 0x38u);
        c->x[0] = disp;
        t42_call(c, vfn, 0x02c76ee0ull);
        uint32_t sz_va = (uint32_t)c->x[0];
        float s8 = (float)(int32_t)m_ld32(m, sz_va);
        float s9 = (float)(int32_t)m_ld32(m, sz_va + 4u);
        c->x[0] = 0x1d0ull;
        t42_call(c, 0x029674b0ull, 0x02c76ef4ull);
        uint64_t d3 = c->x[0];
        c->x[1] = x24;
        c->x[2] = x21_heap;
        c->x[3] = (uint64_t)t42_fcvtzu_u32(s8);
        c->x[4] = (uint64_t)t42_fcvtzu_u32(s9);
        t42_call(c, 0x029b8dc0ull, 0x02c76f0cull);
        uint64_t list = x24 + 0x170ull;
        int64_t  off  = (int64_t)(int32_t)m_ld32(m, s24 + 0x184u);
        c->x[0] = list;
        c->x[1] = d3 + (uint64_t)off;
        t42_call_hle(c, hle_game_02967c40, 0x02967c40ull, 0x02c76f1cull);
        m_st32(m, s24 + 0x180u, m_ld32(m, s24 + 0x180u) + 1u);
    }

    // 9 Npad controllers
    uint64_t rtti1_vt = m_ld64(m, 0x042d4f70u) + 0x10ull;
    m_st64(m, sp32 + 0x10u, x19 + 0x388ull);
    m_st64(m, sp32 + 0x18u, x24);
    m_st64(m, sp32 + 0x08u, rtti1_vt);

    for (uint32_t idx = 0u; idx < 9u; idx++) {
        c->x[0] = 0x188ull;
        t42_call(c, 0x029674b0ull, 0x02c76f90ull);
        uint64_t x27 = c->x[0];
        c->x[1] = m_ld64(m, sp32 + 0x18u);
        c->x[2] = (uint64_t)idx;
        t42_call(c, 0x029b9830ull, 0x02c76fa0ull);

        uint32_t g1 = m_ldp32(m, 0x042d4f80u);
        if ((t42_ldarb(m, g1) & 1u) == 0u) {
            c->x[0] = (uint64_t)g1;
            t42_call(c, 0x0320e3e0ull, 0x02c76f60ull);
            if ((uint32_t)c->x[0] != 0u) {
                m_st64(m, m_ldp32(m, 0x042d4f88u), m_ld64(m, sp32 + 8u));
                c->x[0] = (uint64_t)g1;
                t42_call(c, 0x0320e3f0ull, 0x02c76f80ull);
            }
        }
        uint64_t rtti_fn = m_ld64(m, m_ldp32(m, (uint32_t)x27));
        c->x[0] = x27;
        c->x[1] = m_ld64(m, 0x042d4f88u);
        t42_call(c, rtti_fn, 0x02c76fc8ull);
        uint64_t x25 = ((c->x[0] & 1ull) != 0ull) ? x27 : 0ull;

        c->x[0] = 0x4b8ull;
        t42_call(c, 0x029674b0ull, 0x02c76fd8ull);
        uint64_t x28 = c->x[0];
        c->x[1] = x27;
        c->x[2] = 1ull;
        t42_call(c, 0x029ba9c0ull, 0x02c76fe8ull);

        c->x[0] = 0x4b8ull;
        t42_call(c, 0x029674b0ull, 0x02c76ff0ull);
        uint64_t x21 = c->x[0];
        c->x[1] = x27;
        c->x[2] = 0ull;
        t42_call(c, 0x029ba9c0ull, 0x02c77000ull);

        m_st8(m, (uint32_t)x28 + 0x4b6u, 1u);
        m_st8(m, (uint32_t)x21 + 0x4b6u, 1u);

        uint32_t x25_32 = (uint32_t)x25;
        uint64_t list2  = x25 + 0x148ull;
        {
            int64_t off = (int64_t)(int32_t)m_ld32(m, x25_32 + 0x15cu);
            c->x[0] = list2;
            c->x[1] = x28 + (uint64_t)off;
            t42_call_hle(c, hle_game_02967c40, 0x02967c40ull, 0x02c77020ull);
            m_st32(m, x25_32 + 0x158u, m_ld32(m, x25_32 + 0x158u) + 1u);
        }
        {
            int64_t off = (int64_t)(int32_t)m_ld32(m, x25_32 + 0x15cu);
            c->x[0] = list2;
            c->x[1] = x21 + (uint64_t)off;
            t42_call_hle(c, hle_game_02967c40, 0x02967c40ull, 0x02c7703cull);
            m_st32(m, x25_32 + 0x158u, m_ld32(m, x25_32 + 0x158u) + 1u);
        }

        uint32_t arr388 = m_ldp32(m, sp32 + 0x10u);
        m_st64(m, arr388 + (idx << 3), x27);

        c->x[0] = 0xc30ull;
        t42_call(c, 0x029674b0ull, 0x02c77058ull);
        uint64_t ctrl = c->x[0];
        c->x[1] = 0ull;
        c->x[2] = (uint64_t)idx;
        c->x[3] = x27;
        t42_call(c, 0x02c75520ull, 0x02c7706cull);

        uint32_t cap  = m_ld32(m, s19 + 0x330u);
        uint32_t base = m_ldp32(m, s19 + 0x338u);
        uint32_t dst  = (idx < cap) ? (base + (idx << 3)) : base;
        m_st64(m, dst, ctrl);
    }

    // Combined/debug controllers
    c->x[0] = 0x180ull;
    t42_call(c, 0x029674b0ull, 0x02c77098ull);
    uint64_t x21_dbg = c->x[0];
    c->x[1] = m_ld64(m, sp32 + 0x18u);
    t42_call(c, 0x029b92b0ull, 0x02c770a4ull);

    c->x[0] = 0xc30ull;
    t42_call(c, 0x029674b0ull, 0x02c770b0ull);
    uint64_t c1 = c->x[0];
    c->x[1] = 1ull; c->x[2] = 0ull; c->x[3] = x21_dbg;
    t42_call(c, 0x02c75520ull, 0x02c770c4ull);
    m_st64(m, m_ldp32(m, s19 + 0x348u), c1);

    c->x[0] = 0xc38ull;
    t42_call(c, 0x029674b0ull, 0x02c770d8ull);
    uint64_t c2 = c->x[0];
    c->x[1] = 2ull; c->x[2] = 0ull; c->x[3] = x21_dbg;
    t42_call(c, 0x02c75520ull, 0x02c770ecull);
    uint64_t vt24 = m_ld64(m, 0x0431d318u) + 0x10ull;
    m_st32(m, (uint32_t)c2 + 0xc30u, 0u);
    m_st64(m, (uint32_t)c2, vt24);
    m_st64(m, m_ldp32(m, s19 + 0x358u), c2);

    c->x[0] = 0xc38ull;
    t42_call(c, 0x029674b0ull, 0x02c77110ull);
    uint64_t c3 = c->x[0];
    c->x[1] = 3ull; c->x[2] = 0ull; c->x[3] = x21_dbg;
    t42_call(c, 0x02c75520ull, 0x02c77124ull);
    m_st64(m, (uint32_t)c3, vt24);
    m_st32(m, (uint32_t)c3 + 0xc30u, 0u);
    m_st64(m, m_ldp32(m, s19 + 0x368u), c3);

    c->x[0] = 0xc30ull;
    t42_call(c, 0x029674b0ull, 0x02c7713cull);
    uint64_t c4 = c->x[0];
    c->x[1] = 4ull; c->x[2] = 0ull; c->x[3] = 0ull;
    t42_call(c, 0x02c75520ull, 0x02c77150ull);
    m_st64(m, m_ldp32(m, s19 + 0x378u), c4);

    // RTTI check on [x19 + 0x368][0]
    {
        uint64_t x20 = m_ld64(m, m_ldp32(m, s19 + 0x368u));
        uint32_t g2  = m_ldp32(m, 0x0431d320u);
        if ((t42_ldarb(m, g2) & 1u) == 0u) {
            c->x[0] = (uint64_t)g2;
            t42_call(c, 0x0320e3e0ull, 0x02c775a4ull);
            if ((uint32_t)c->x[0] != 0u) {
                m_st64(m, m_ldp32(m, 0x0431d328u), m_ld64(m, 0x042d7900u) + 0x10ull);
                c->x[0] = (uint64_t)g2;
                t42_call(c, 0x0320e3f0ull, 0x02c775ccull);
            }
        }
        uint64_t rtti_fn = m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0x10u);
        c->x[0] = x20;
        c->x[1] = m_ld64(m, 0x0431d328u);
        t42_call(c, rtti_fn, 0x02c77188ull);
        uint32_t dst = ((c->x[0] & 1ull) != 0ull) ? (uint32_t)x20 : 0u;
        m_st32(m, dst + 0xc30u, 0xffffffffu);
    }

    // Clear all 5 controller arrays via 0x02c75710
    static const uint32_t k_arr_offs[5] = { 0x330u, 0x340u, 0x350u, 0x360u, 0x370u };
    static const uint64_t k_arr_lrs[5]  = {
        0x02c771c0ull, 0x02c771fcull, 0x02c77238ull, 0x02c77274ull, 0x02c772b0ull
    };
    for (uint32_t a = 0u; a < 5u; a++) {
        uint32_t off = k_arr_offs[a];
        int32_t n = (int32_t)m_ld32(m, s19 + off);
        for (int32_t i = 0; i < n; ) {
            uint32_t base = m_ldp32(m, s19 + off + 8u);
            uint32_t elem_off = ((uint32_t)i < (uint32_t)n) ? ((uint32_t)i << 3) : 0u;
            c->x[0] = m_ld64(m, base + elem_off);
            t42_call_hle(c, hle_game_02c75710, 0x02c75710ull, k_arr_lrs[a]);
            n = (int32_t)m_ld32(m, s19 + off);
            i++;
        }
    }

    // Register up to 10 controller devices into [0x04319810]
    {
        uint32_t reg_obj = m_ldp32(m, m_ldp32(m, 0x04319810u));
        m_st32(m, reg_obj + 0x188u, 0u);
        int32_t cnt = 0;
        int32_t cap = (int32_t)m_ld32(m, reg_obj + 0x18cu);
        for (uint32_t k = 0u; k < 9u; k++) {
            if (cnt >= cap) break;
            uint32_t arr  = m_ldp32(m, s19 + 0x338u);
            uint32_t slot = (k == 0u || m_ld32(m, s19 + 0x330u) > k) ? (arr + (k << 3)) : arr;
            uint64_t dev  = m_ld64(m, m_ldp32(m, slot) + 0xc20u);
            uint32_t dst  = m_ldp32(m, reg_obj + 0x190u);
            m_st64(m, dst + ((uint32_t)cnt << 3), dev);
            cnt = (int32_t)m_ld32(m, reg_obj + 0x188u) + 1;
            m_st32(m, reg_obj + 0x188u, (uint32_t)cnt);
            cap = (int32_t)m_ld32(m, reg_obj + 0x18cu);
        }
        if (cnt < cap) {
            uint32_t arr = m_ldp32(m, s19 + 0x348u);
            uint64_t dev = m_ld64(m, m_ldp32(m, arr) + 0xc20u);
            uint32_t dst = m_ldp32(m, reg_obj + 0x190u);
            m_st64(m, dst + ((uint32_t)cnt << 3), dev);
            cnt = (int32_t)m_ld32(m, reg_obj + 0x188u) + 1;
            m_st32(m, reg_obj + 0x188u, (uint32_t)cnt);
        }
    }

    c->x[0] = 0x9a0ull;
    t42_call(c, 0x029674b0ull, 0x02c773acull);
    uint64_t x20_sub = c->x[0];
    t42_call(c, 0x02c781c0ull, 0x02c773b4ull);
    m_st64(m, s19 + 0x380u, x20_sub);

    c->x[0] = 1ull;
    t42_call(c, 0x032102f0ull, 0x02c773c0ull);

    c->sp = saved_sp;
    t42_tailcall(c, 0x0320f050ull);
}

// 36. 0x029a4eb0 (30i, pure FP leaf): sead::Camera::worldPosToCameraPosByMatrix (un-fused!)
ACNH_HOT void hle_game_029a4eb0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t mtx = (uint32_t)c->x[0];
    uint32_t dst = (uint32_t)c->x[1];
    uint32_t src = (uint32_t)c->x[2];

    float s0 = m_ldf32(m, src);
    float s1 = m_ldf32(m, src + 4u);
    float s2 = m_ldf32(m, src + 8u);

    float m00 = m_ldf32(m, mtx + 0x08u);
    float m01 = m_ldf32(m, mtx + 0x0cu);
    float m02 = m_ldf32(m, mtx + 0x10u);
    float m03 = m_ldf32(m, mtx + 0x14u);
    float rx  = m03 + (((s0 * m00) + (s1 * m01)) + (s2 * m02));
    m_stf32(m, dst, rx);

    float m10 = m_ldf32(m, mtx + 0x18u);
    float m11 = m_ldf32(m, mtx + 0x1cu);
    float m12 = m_ldf32(m, mtx + 0x20u);
    float m13 = m_ldf32(m, mtx + 0x24u);
    float ry  = m13 + (((s0 * m10) + (s1 * m11)) + (s2 * m12));
    m_stf32(m, dst + 4u, ry);

    float m20 = m_ldf32(m, mtx + 0x28u);
    float m21 = m_ldf32(m, mtx + 0x2cu);
    float m22 = m_ldf32(m, mtx + 0x30u);
    float m23 = m_ldf32(m, mtx + 0x34u);
    float rz  = m23 + (((s0 * m20) + (s1 * m21)) + (s2 * m22));
    m_stf32(m, dst + 8u, rz);
}

// 37. 0x029a6d50 (73i, 0.36% PC!): sead::Projection::projectByMatrix (un-fused!)
ACNH_HOT void hle_game_029a6d50(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x20 = c->x[0];
    uint32_t s20 = (uint32_t)x20;
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t x21 = (uint32_t)c->x[2];

    uint8_t dirty0 = m_ld8(m, s20 + 8u);
    if (dirty0 != 0u || m_ld8(m, s20 + 9u) != 0u) {
        uint64_t saved_sp = c->sp;
        c->sp = saved_sp - 0x30ull;
        if (dirty0 != 0u) {
            uint64_t fn58 = m_ld64(m, m_ldp32(m, s20) + 0x58u);
            c->x[0] = x20;
            c->x[1] = x20 + 0x0cull;
            t42_call(c, fn58, 0x029a6d88ull);
            m_st16(m, s20 + 8u, 0x0100u);
        }
        uint64_t fn60 = m_ld64(m, m_ldp32(m, s20) + 0x60u);
        c->x[0] = x20;
        c->x[1] = x20 + 0x4cull;
        c->x[2] = x20 + 0x0cull;
        c->x[3] = (uint64_t)m_ld32(m, s20 + 0x8cu);
        t42_call(c, fn60, 0x029a6db8ull);
        m_st8(m, s20 + 9u, 0u);
        c->sp = saved_sp;
    }

    float s0 = m_ldf32(m, x21);
    float s1 = m_ldf32(m, x21 + 4u);
    float s2 = m_ldf32(m, x21 + 8u);

    float m30 = m_ldf32(m, s20 + 0x3cu);
    float m31 = m_ldf32(m, s20 + 0x40u);
    float m32 = m_ldf32(m, s20 + 0x44u);
    float m33 = m_ldf32(m, s20 + 0x48u);
    float inv_w = 1.0f / (m33 + (((s0 * m30) + (s1 * m31)) + (s2 * m32)));

    float m00 = m_ldf32(m, s20 + 0x0cu);
    float m01 = m_ldf32(m, s20 + 0x10u);
    float m02 = m_ldf32(m, s20 + 0x14u);
    float m03 = m_ldf32(m, s20 + 0x18u);
    float rx  = inv_w * (m03 + (((s0 * m00) + (s1 * m01)) + (s2 * m02)));
    m_stf32(m, x19, rx);

    float m10 = m_ldf32(m, s20 + 0x1cu);
    float m11 = m_ldf32(m, s20 + 0x20u);
    float m12 = m_ldf32(m, s20 + 0x24u);
    float m13 = m_ldf32(m, s20 + 0x28u);
    float ry  = inv_w * (m13 + (((s0 * m10) + (s1 * m11)) + (s2 * m12)));
    m_stf32(m, x19 + 4u, ry);

    float m20 = m_ldf32(m, s20 + 0x2cu);
    float m21 = m_ldf32(m, s20 + 0x30u);
    float m22 = m_ldf32(m, s20 + 0x34u);
    float m23 = m_ldf32(m, s20 + 0x38u);
    float rz  = inv_w * (m23 + (((s0 * m20) + (s1 * m21)) + (s2 * m22)));
    m_stf32(m, x19 + 8u, rz);
}

// 38. 0x029a9e20 (16i, pure FP leaf): sead::Viewport::project (un-fused!)
ACNH_HOT void hle_game_029a9e20(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t vp  = (uint32_t)c->x[0];
    uint32_t dst = (uint32_t)c->x[1];
    uint32_t src = (uint32_t)c->x[2];

    float hw = (m_ldf32(m, vp + 0x10u) - m_ldf32(m, vp + 0x08u)) * 0.5f;
    m_stf32(m, dst, m_ldf32(m, src) * hw);

    float hh = (m_ldf32(m, vp + 0x14u) - m_ldf32(m, vp + 0x0cu)) * 0.5f;
    m_stf32(m, dst + 4u, m_ldf32(m, src + 4u) * hh);
}

// 39. 0x02a25050 (15i, pure leaf): agl::lyr::Layer::getCamera
ACNH_HOT void hle_game_02a25050(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint16_t flg  = m_ld16(m, self + 0x8au);
    if ((flg & 2u) != 0u && (flg & 0x21u) != 0u) {
        uint64_t p = m_ld64(m, self + 0x1f8u);
        if (p != 0ull) {
            c->x[0] = p + 8ull;
            return;
        }
    }
    uint64_t cam = m_ld64(m, self + 0x78u);
    c->x[0] = (cam != 0ull) ? cam : m_ld64(m, 0x0431a0c0u);
}

// 40. 0x02a25090 (15i, pure leaf): agl::lyr::Layer::getProjection
ACNH_HOT void hle_game_02a25090(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint16_t flg  = m_ld16(m, self + 0x8au);
    if ((flg & 2u) != 0u && (flg & 0x21u) != 0u) {
        uint64_t p = m_ld64(m, self + 0x1f8u);
        if (p != 0ull) {
            c->x[0] = m_ld64(m, (uint32_t)p + 0x100u);
            return;
        }
    }
    uint64_t proj = m_ld64(m, self + 0x80u);
    c->x[0] = (proj != 0ull) ? proj : m_ld64(m, 0x0431a0c8u);
}

// 41. 0x02efe540 (93i, 0.72% SELF): worldToScreen (calls 0x029a4eb0/0x029a6d50/0x029a9e20 directly!)
ACNH_HOT void hle_game_02efe540(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x21 = c->x[0];
    uint64_t x8  = c->x[1];
    uint64_t x2  = c->x[2];
    uint64_t x19 = c->x[3];
    uint64_t x20 = c->x[4];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x50ull);
    c->sp             = (uint64_t)sp32;

    c->x[0] = x2;
    c->x[1] = (uint64_t)(sp32 + 0x10u);
    c->x[2] = x8;
    t42_call_hle(c, hle_game_029a4eb0, 0x029a4eb0ull, 0x02efe578ull);

    c->x[0] = x19;
    c->x[1] = (uint64_t)sp32;
    c->x[2] = (uint64_t)(sp32 + 0x10u);
    t42_call_hle(c, hle_game_029a6d50, 0x029a6d50ull, 0x02efe588ull);

    c->x[0] = x20;
    c->x[1] = x21;
    c->x[2] = (uint64_t)sp32;
    t42_call_hle(c, hle_game_029a9e20, 0x029a9e20ull, 0x02efe598ull);

    // Guard #1: 0x042e8ad8
    {
        uint32_t g1 = m_ldp32(m, 0x042e8ad8u);
        if ((t42_ldarb(m, g1) & 1u) == 0u) {
            c->x[0] = (uint64_t)g1;
            t42_call(c, 0x0320e3e0ull, 0x02efe644ull);
            if ((uint32_t)c->x[0] != 0u) {
                m_st64(m, m_ldp32(m, 0x042e8ae0u), m_ld64(m, 0x042e8ae8u) + 0x10ull);
                c->x[0] = (uint64_t)g1;
                t42_call(c, 0x0320e3f0ull, 0x02efe66cull);
            }
        }
    }

    float s8_near = 0.0f;
    int call_v20  = 0;
    if (x19 != 0ull) {
        uint64_t rtti1 = m_ld64(m, m_ldp32(m, (uint32_t)x19));
        c->x[0] = x19;
        c->x[1] = m_ld64(m, 0x042e8ae0u);
        t42_call(c, rtti1, 0x02efe5c4ull);
        if ((c->x[0] & 1ull) != 0ull) {
            call_v20 = 1;
        }
    }
    if (!call_v20) {
        uint32_t g2 = m_ldp32(m, 0x043198a0u);
        if ((t42_ldarb(m, g2) & 1u) == 0u) {
            c->x[0] = (uint64_t)g2;
            t42_call(c, 0x0320e3e0ull, 0x02efe680ull);
            if ((uint32_t)c->x[0] != 0u) {
                m_st64(m, m_ldp32(m, 0x043198a8u), m_ld64(m, 0x042e8ae8u) + 0x10ull);
                c->x[0] = (uint64_t)g2;
                t42_call(c, 0x0320e3f0ull, 0x02efe6a8ull);
            }
        }
        if (x19 != 0ull) {
            uint64_t rtti2 = m_ld64(m, m_ldp32(m, (uint32_t)x19));
            c->x[0] = x19;
            c->x[1] = m_ld64(m, 0x043198a8u);
            t42_call(c, rtti2, 0x02efe5f8ull);
            if ((c->x[0] & 1ull) != 0ull) {
                call_v20 = 1;
            }
        }
    }
    if (call_v20) {
        uint64_t v20 = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x20u);
        c->x[0] = x19;
        t42_call(c, v20, 0x02efe60cull);
        s8_near = t42_v_get_f32(c, 0u);
    }

    float z_cam = m_ldf32(m, sp32 + 0x18u);
    float neg_n = t42_fneg_s(s8_near);
    // Exact ARM64 `fcmp s0, s1; cset w0, le` (LE is Z==1 || N!=V -> TRUE for <= AND NaN -> !(s0 > s1))
    c->x[0] = (!(z_cam > neg_n)) ? 1ull : 0ull;
    c->sp = saved_sp;
}

// 42. 0x02efe6c0 (23i): worldToScreenByLayer
ACNH_HOT void hle_game_02efe6c0(Cpu *c) {
    uint64_t x21 = c->x[0];
    uint64_t x19 = c->x[1];
    uint64_t x20 = c->x[2];
    uint64_t x22 = c->x[3];

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    if (x22 == 0ull) {
        c->x[0] = x20;
        t42_call_hle(c, hle_game_02a25050, 0x02a25050ull, 0x02efe6ecull);
        x22 = c->x[0];
    }
    c->x[0] = x20;
    t42_call_hle(c, hle_game_02a25090, 0x02a25090ull, 0x02efe6f8ull);
    uint64_t proj = c->x[0];

    c->x[0] = x21;
    c->x[1] = x19;
    c->x[2] = x22;
    c->x[3] = proj;
    c->x[4] = x20 + 0x50ull;
    c->sp = saved_sp;
    t42_tailcall_hle(c, hle_game_02efe540, 0x02efe540ull);
}

// 43. 0x02b447c0 (52i, pure leaf): 0x02b4c7c0 callee #1 (DebugProfiler::commitTags)
ACNH_HOT void hle_game_02b447c0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    if (m_ld32(m, self + 0x90u) == 1u) return;
    if (m_ld8(m, self + 0x95u) != 0u) {
        m_st32(m, self + 0x6cu, 0u);
        int32_t n = (int32_t)m_ld32(m, self + 0x68u);
        if (n >= 1) {
            uint32_t w10 = 0u;
            for (int32_t i = 0; i < n; i++) {
                if (i != 0) w10 = m_ld32(m, self + 0x6cu);
                uint32_t a50 = m_ldp32(m, self + 0x50u);
                uint32_t c48 = m_ld32(m, self + 0x48u);
                uint32_t p11 = ((uint32_t)i < c48) ? (a50 + ((uint32_t)i << 3)) : a50;
                uint64_t tag = m_ld64(m, p11);

                int dup = 0;
                if ((int32_t)w10 >= 1) {
                    uint32_t a60 = m_ldp32(m, self + 0x60u);
                    uint32_t c58 = m_ld32(m, self + 0x58u);
                    for (int32_t j = 0; j < (int32_t)w10; j++) {
                        uint32_t p17 = ((uint32_t)j < c58) ? (a60 + ((uint32_t)j << 3)) : a60;
                        if (tag == m_ld64(m, p17)) {
                            dup = 1;
                            break;
                        }
                    }
                }
                if (!dup && tag != 0ull && m_ld8(m, (uint32_t)tag) != 0u) {
                    uint32_t a60 = m_ldp32(m, self + 0x60u);
                    m_st32(m, self + 0x6cu, w10 + 1u);
                    uint32_t c58 = m_ld32(m, self + 0x58u);
                    uint32_t dst = (c58 > w10) ? (a60 + (uint32_t)((int64_t)(int32_t)w10 << 3)) : a60;
                    m_st64(m, dst, tag);
                }
            }
        }
        m_st8(m, self + 0x95u, 0u);
    }
    m_st32(m, self + 0x68u, 0u);
}

// 44. 0x02a08200 (31i): 0x02b4c7c0 callee #2 (DynamicBufferAllocator::commit)
ACNH_HOT void hle_game_02a08200(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    m_st32(m, self + 8u, m_ld32(m, self + 8u) | 0x1000u);
    if (m_ld16(m, self + 0xb20u) == 0u) return;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    c->x[0] = m_ld64(m, m_ldp32(m, 0x0430dda0u));
    t42_call(c, 0x029ca8a0ull, 0x02a08238ull);

    uint32_t cnt = m_ld16(m, self + 0xb20u);
    uint32_t cap = m_ld32(m, self + 0xb10u);
    uint32_t n   = (cap < cnt) ? cap : cnt;
    if (n != 0u) {
        uint64_t ptr = m_ld64(m, self + 0xb18u);
        do {
            c->x[0] = ptr;
            t42_call(c, 0x029c3a00ull, 0x02a0825cull);
            ptr += 0x18ull;
            n--;
        } while (n != 0u);
    }
    m_st16(m, self + 0xb20u, 0u);
    c->sp = saved_sp;
}

// 45. 0x02ad0410 (134i): 0x02b4c7c0 callee #3 (ModelMgr::commitRender)
ACNH_HOT void hle_game_02ad0410(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t s19 = (uint32_t)x19;
    uint32_t w20_arg = (uint32_t)c->x[1] & 1u;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x50ull;

    int32_t n10 = (int32_t)m_ld32(m, s19 + 0x10u);
    if (n10 != 0) {
        uint64_t arr = m_ld64(m, s19 + 0x18u);
        uint64_t rem = (uint64_t)(int64_t)n10 << 3;
        do {
            c->x[0] = m_ld64(m, (uint32_t)arr);
            c->x[1] = (uint64_t)w20_arg;
            c->x[2] = 1ull;
            arr += 8ull;
            t42_call(c, 0x02aeee40ull, 0x02ad0450ull);
            rem -= 8ull;
        } while (rem != 0ull);
    }

    // Lock CS #1 at x19 + 0x1c0
    uint64_t cs1 = x19 + 0x1c0ull;
    c->x[0] = cs1;
    t42_call_hle(c, hle_sead_cs_lock, 0x029a25a0ull, 0x02ad0464ull);

    {
        uint32_t w23 = m_ld32(m, s19 + 0x220u);
        uint32_t g24 = m_ldp32(m, 0x04319b70u);
        uint64_t x21 = x19 + 0x220ull;
        while (w23 != 0u) {
            uint32_t w9 = m_ld32(m, m_ldp32(m, g24) + 0x0cu) + 1u;
            uint32_t arr = m_ldp32(m, s19 + 0x228u);
            uint64_t rem = (uint64_t)(int64_t)(int32_t)w23 << 3;
            uint32_t idx = 0u;
            uint64_t hit = 0ull;
            int found    = 0;
            do {
                uint64_t e = m_ld64(m, arr + (idx << 3));
                if (m_ld32(m, (uint32_t)e + 4u) < w9) {
                    hit   = e;
                    found = 1;
                    break;
                }
                idx++;
                rem -= 8ull;
            } while (rem != 0ull);

            if (!found) break;

            uint32_t kind = m_ld32(m, (uint32_t)hit);
            if (kind == 0u) {
                c->x[0] = m_ld64(m, (uint32_t)hit + 8u);
                t42_call(c, 0x02ab5f40ull, 0x02ad04e0ull);
            } else if (kind == 1u) {
                uint64_t obj = m_ld64(m, (uint32_t)hit + 8u);
                if (obj != 0ull) {
                    uint64_t fn8 = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 8u);
                    c->x[0] = obj;
                    t42_call(c, fn8, 0x02ad0508ull);
                }
            }
            int32_t cur_n = (int32_t)m_ld32(m, s19 + 0x210u);
            int32_t cap_n = (int32_t)m_ld32(m, s19 + 0x214u);
            if (cur_n < cap_n) {
                uint32_t dst_arr = m_ldp32(m, s19 + 0x218u);
                m_st64(m, dst_arr + (uint32_t)((int64_t)cur_n << 3), hit);
                m_st32(m, s19 + 0x210u, m_ld32(m, s19 + 0x210u) + 1u);
            }
            c->x[0] = x21;
            c->x[1] = (uint64_t)idx;
            c->x[2] = 1ull;
            t42_call(c, 0x02968180ull, 0x02ad053cull);
            uint32_t w8 = m_ld32(m, s19 + 0x220u);
            if (w8 == w23) break;
            w23 = w8;
        }
    }

    c->x[0] = cs1;
    t42_call_hle(c, hle_sead_cs_unlock, 0x029a25c0ull, 0x02ad0554ull);

    // Lock CS #2 at x19 + 0x118
    uint64_t cs2 = x19 + 0x118ull;
    c->x[0] = cs2;
    t42_call_hle(c, hle_sead_cs_lock, 0x029a25a0ull, 0x02ad0560ull);

    uint64_t head1 = x19 + 0x170ull;
    uint64_t node1 = m_ld64(m, s19 + 0x178u);
    if (node1 != head1) {
        int64_t  off_init = (int64_t)(int32_t)m_ld32(m, s19 + 0x184u);
        uint64_t obj      = node1 - (uint64_t)off_init;
        uint64_t x23      = node1;
        for (;;) {
            x23 = m_ld64(m, (uint32_t)x23 + 8u);
            c->x[0] = obj;
            t42_call(c, 0x02ab5f40ull, 0x02ad0588ull);
            int64_t cur_off = (int64_t)(int32_t)m_ld32(m, s19 + 0x184u);
            obj = x23 - (uint64_t)off_init;
            if (obj == head1 - (uint64_t)cur_off) break;
        }
    }

    uint64_t head2 = x19 + 0x188ull;
    uint64_t node2 = m_ld64(m, s19 + 0x190u);
    if (node2 != head2) {
        int64_t  off_init = (int64_t)(int32_t)m_ld32(m, s19 + 0x19cu);
        int64_t  w8_off   = off_init;
        uint64_t x25      = node2 - (uint64_t)off_init;
        uint64_t x24      = node2;
        for (;;) {
            x24 = m_ld64(m, (uint32_t)x24 + 8u);
            c->x[0] = x25 + (uint64_t)w8_off;
            t42_call_hle(c, hle_game_02967c60, 0x02967c60ull, 0x02ad05ccull);
            m_st32(m, s19 + 0x198u, m_ld32(m, s19 + 0x198u) - 1u);

            int64_t off184 = (int64_t)(int32_t)m_ld32(m, s19 + 0x184u);
            c->x[0] = head1;
            c->x[1] = x25 + (uint64_t)off184;
            t42_call_hle(c, hle_game_02967c40, 0x02967c40ull, 0x02ad05e8ull);
            m_st32(m, s19 + 0x180u, m_ld32(m, s19 + 0x180u) + 1u);

            w8_off = (int64_t)(int32_t)m_ld32(m, s19 + 0x19cu);
            x25 = x24 - (uint64_t)off_init;
            if (x25 == head2 - (uint64_t)w8_off) break;
        }
    }

    m_st64(m, s19 + 0x1a0u, head1);
    c->x[0] = cs2;
    c->sp = saved_sp;
    t42_tailcall_hle(c, hle_sead_cs_unlock, 0x029a25c0ull);
}

// 46. 0x02aeb550 (47i): 0x02b4c7c0 callee #4 (ModelResourceMgr::commit)
ACNH_HOT void hle_game_02aeb550(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint64_t x20 = c->x[1];
    uint32_t s19 = (uint32_t)x19;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    t42_call(c, 0x02aeb610ull, 0x02aeb568ull);

    uint16_t flg = m_ld16(m, s19 + 8u);
    if ((flg & 0x80u) != 0u) {
        c->x[0] = m_ld64(m, m_ldp32(m, 0x042e8aa0u));
        t42_call(c, 0x02ad1030ull, 0x02aeb594ull);
        flg = (uint16_t)(m_ld16(m, s19 + 8u) & 0xff7fu);
        m_st16(m, s19 + 8u, flg);
    }
    if ((flg & 4u) != 0u) {
        c->x[0] = x19; c->x[1] = 1ull; c->x[2] = x20;
        t42_call(c, 0x02aebe20ull, 0x02aeb5b4ull);
        c->x[0] = m_ld64(m, m_ldp32(m, 0x042e8aa0u));
        t42_call(c, 0x02ad0f30ull, 0x02aeb5c4ull);
        flg = (uint16_t)(m_ld16(m, s19 + 8u) & 0xfffbu);
        m_st16(m, s19 + 8u, flg);
    }
    if ((flg & 2u) != 0u) {
        c->x[0] = x19; c->x[1] = 0ull; c->x[2] = x20;
        t42_call(c, 0x02aebe20ull, 0x02aeb5e4ull);
        c->x[0] = m_ld64(m, m_ldp32(m, 0x042e8aa0u));
        t42_call(c, 0x02ad0f30ull, 0x02aeb5f4ull);
        flg = (uint16_t)(m_ld16(m, s19 + 8u) & 0xfffdu);
        m_st16(m, s19 + 8u, flg);
    }
    c->sp = saved_sp;
}

// 47. 0x02ac1100 (15i): 0x02b4c7c0 callee #5 (ldarb-free guard no-op)
ACNH_HOT void hle_game_02ac1100(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t g = m_ldp32(m, 0x0431a798u);
    if (__builtin_expect((t42_ldarb(m, g) & 1u) != 0u, 1)) return;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x10ull;
    c->x[0] = (uint64_t)g;
    t42_call(c, 0x0320e3e0ull, 0x02ac1128ull);
    c->sp = saved_sp;
    if ((uint32_t)c->x[0] != 0u) {
        c->x[0] = (uint64_t)m_ldp32(m, 0x0431a798u);
        t42_tailcall(c, 0x0320e3f0ull);
    }
}

// ============================================================================
// Section D — Priority 4: Step 16e Monster Chain 0x01b262a0..0x02ef2e40 (7 PCs)
// ============================================================================

// 48. 0x01b262a0 (31i): Step 16e orchestrator (wired directly from t28 hle_game_01b12d30!)
ACNH_HOT void hle_game_01b262a0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t s19 = (uint32_t)x19;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    c->x[0] = x19 + 0x40ull;
    t42_call_hle(c, hle_game_02f06900, 0x02f06900ull, 0x01b262b8ull);

    c->x[0] = m_ld64(m, s19 + 0x38u);
    t42_call_hle(c, hle_game_01b2a650, 0x01b2a650ull, 0x01b262c0ull);

    m_st16(m, s19 + 0x244cu, 0u);
    int32_t w9 = (int32_t)m_ld32(m, s19 + 0x2408u);
    if (w9 >= -0x270f) {
        m_st32(m, s19 + 0x2408u, (uint32_t)(w9 - 1));
    }

    uint32_t idx  = m_ld32(m, s19 + 0x2448u);
    uint32_t ent  = 0x040ce868u + (idx << 4);
    uint64_t fn   = m_ld64(m, ent);
    int64_t  adj  = (int64_t)m_ld64(m, ent + 8u);
    c->x[0] = (x19 + 0x2400ull) + (uint64_t)(adj >> 1);
#ifndef GAME_HOT_HLE_STANDALONE
    if (fn != 0x01b23f10ull) // NSO-verified 1-insn `ret` idle state
#endif
    {
        t42_call(c, fn, 0x01b26304ull);
    }

    c->x[0] = m_ld64(m, s19 + 0x20u);
    t42_call_hle(c, hle_game_01b2bd60, 0x01b2bd60ull, 0x01b2630cull);

    c->x[0] = m_ld64(m, s19);
    c->sp = saved_sp;
    t42_tailcall_hle(c, hle_game_01b2b400, 0x01b2b400ull);
}

// Wave N Arch 1 E3: Step #16e 0x01b25900 leaf HLEs (STRICTLY Core-1-only!)

// 0x01e7a130 (24i): get active player/actor info entry
ACNH_HOT void hle_game_01e7a130(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x20ull);
    c->sp             = (uint64_t)sp32;

    c->x[8] = (uint64_t)(sp32 + 8u);
    t42_call(c, 0x01e712f0ull, 0x01e7a144ull);

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d4f90u));
    c->x[1] = (uint64_t)(sp32 + 8u);
    t42_call(c, 0x01eab6a0ull, 0x01e7a158ull);

    int32_t w0 = (int32_t)(uint32_t)c->x[0];
    if (w0 < 0) {
        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }

    uint64_t mgr = m_ld64(m, m_ldp32(m, 0x042d2910u));
    if (mgr != 0ull) {
#ifndef GAME_HOT_HLE_STANDALONE
        // Inlined 0x011b1680 (8i pure leaf): [mgr + 0x4f098 + (idx<4 ? idx*8 : 0)]
        uint32_t base = (uint32_t)mgr + 0x4f098u;
        uint32_t addr = ((uint32_t)w0 < 4u) ? (base + ((uint32_t)w0 << 3)) : base;
        c->x[0] = m_ld64(m, addr);
#else
        c->x[0] = mgr;
        c->x[1] = (uint64_t)(uint32_t)w0;
        t42_call(c, 0x011b1680ull, 0x01e7a174ull);
#endif
    } else {
        c->x[0] = 0ull;
    }
    c->sp = saved_sp;
}

// 0x01b27900 (2i pure leaf): add x0, x0, #0x6f8; ret
ACNH_HOT void hle_game_01b27900(Cpu *c) {
    c->x[0] += 0x6f8ull;
}

// 0x01b2c3e0 (20i): active mode sub-object getter -> tail vfn[+0x220]
ACNH_HOT void hle_game_01b2c3e0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t self    = (uint32_t)c->x[0];
    uint64_t x8      = m_ld64(m, self + 0x20u);
    if (x8 == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t mode = m_ld32(m, self + 0x2cu);
    uint64_t obj  = 0ull;
    if (mode == 0u) {
        obj = m_ld64(m, (uint32_t)x8 + 0x218u);
    } else if (mode == 1u) {
        obj = m_ld64(m, (uint32_t)x8 + 0x220u);
    } else if (mode == 2u) {
        obj = m_ld64(m, (uint32_t)x8 + 0x228u);
    }
    if (obj == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x220u);
    c->x[0] = obj;
    c->x[1] = fn;
    t42_tailcall(c, fn);
}

// 0x01af2fd0 (36i): Step #16e state-1 check & frame counter tick (fast-path when [x0] != 1)
ACNH_HOT void hle_game_01af2fd0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t st  = m_ld32(m, x19);
    if (__builtin_expect(st == 1u, 0)) {
        uint64_t x21      = c->x[1];
        uint64_t x20      = c->x[2];
        uint64_t saved_sp = c->sp;
        uint32_t sp32     = (uint32_t)(saved_sp - 0x460ull);
        c->sp             = (uint64_t)sp32;

        c->x[0] = (uint64_t)sp32;
        c->x[1] = m_ld64(m, 0x042f4890u);
        t42_call(c, 0x01aee8a0ull, 0x01af300cull);

        c->x[0] = (uint64_t)sp32;
        c->x[1] = x21;
        c->x[2] = x20;
        t42_call(c, 0x01aeea60ull, 0x01af301cull);

        c->x[0] = (uint64_t)sp32;
        t42_call(c, 0x01aeead0ull, 0x01af3024ull);
        if ((c->x[0] & 1ull) != 0ull) {
            m_st32(m, x19, 2u);
        }

        c->x[0] = (uint64_t)sp32;
        t42_call(c, 0x01aee9d0ull, 0x01af3038ull);

        st = m_ld32(m, x19);
        c->sp = saved_sp;
    }
    if (st != 0u) {
        m_st32(m, x19 + 4u, m_ld32(m, x19 + 4u) + 1u);
    }
}

// 0x01b2b2c0 (5i pure leaf): ([x0+8] & ~1) == 2
ACNH_HOT void hle_game_01b2b2c0(Cpu *c) {
    c->x[0] = ((m_ld32(c->mem, (uint32_t)c->x[0] + 8u) & 0xfffffffeu) == 2u) ? 1ull : 0ull;
}

// 0x01af2fc0 (4i pure leaf): [x0] == 2
ACNH_HOT void hle_game_01af2fc0(Cpu *c) {
    c->x[0] = (m_ld32(c->mem, (uint32_t)c->x[0]) == 2u) ? 1ull : 0ull;
}

// 0x01af30f0 (2i pure leaf): ldr w0, [x0, #4]; ret
ACNH_HOT void hle_game_01af30f0(Cpu *c) {
    c->x[0] = (uint64_t)m_ld32(c->mem, (uint32_t)c->x[0] + 4u);
}

// 49. 0x01b25900 (149i, 1.64% INCL!): Step 16e state machine calc (STRICTLY Core-1-only!)
ACNH_HOT void hle_game_01b25900(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t s19 = (uint32_t)x19;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    t42_call_hle(c, hle_game_01e7a130, 0x01e7a130ull, 0x01b2591cull);
    if (c->x[0] != 0ull && (m_ld16(m, (uint32_t)c->x[0] + 8u) & 0x6002u) != 0u) {
        c->x[0] = m_ld64(m, s19 + 0x28u);
        c->x[1] = 1ull;
        t42_call(c, 0x01b27b00ull, 0x01b2593cull);
    }

    c->x[0] = m_ld64(m, s19 + 0x28u);
    t42_call_hle(c, hle_game_01b27900, 0x01b27900ull, 0x01b25944ull);
    uint64_t x20 = c->x[0];

    c->x[0] = m_ld64(m, s19 + 0x20u);
    t42_call_hle(c, hle_game_01b2c3e0, 0x01b2c3e0ull, 0x01b25950ull);
    uint64_t a1 = (c->x[0] != 0ull) ? m_ld64(m, (uint32_t)c->x[0] + 0x48u) : 0ull;

    c->x[0] = m_ld64(m, s19 + 0x18u);
    c->x[1] = a1;
    c->x[2] = x20;
    t42_call_hle(c, hle_game_01af2fd0, 0x01af2fd0ull, 0x01b2596cull);

    uint32_t st = m_ld32(m, s19 + 0x2450u);
    if (st == 0u) {
        int32_t t = (int32_t)m_ld32(m, s19 + 0x2454u);
        int32_t lim = (int32_t)m_ld32(m, s19 + 0x245cu);
        if (t < lim) {
            m_st32(m, s19 + 0x2454u, (uint32_t)(t + 1));
            c->sp = saved_sp;
            return;
        }
        uint8_t b = m_ld8(m, s19 + 0x2460u);
        m_st32(m, s19 + 0x2454u, 0u);
        st = (b != 0u) ? 2u : 1u;
        m_st32(m, s19 + 0x2450u, st);
    }
    if (st == 1u) {
        int32_t t = (int32_t)m_ld32(m, s19 + 0x2454u);
        if (t <= 2) {
            m_st32(m, s19 + 0x2454u, (uint32_t)(t + 1));
            c->sp = saved_sp;
            return;
        }
        m_st64(m, s19 + 0x2450u, 2ull); // exact `str x8, [x19, #0x2450]` zeroes +0x2454!
        st = 2u;
    }

    int entered_st3 = 0;
    if (st == 2u) {
        c->x[0] = m_ld64(m, s19);
        t42_call_hle(c, hle_game_01b2b2c0, 0x01b2b2c0ull, 0x01b259d8ull);
        uint32_t w21 = (uint32_t)c->x[0];
        c->x[0] = m_ld64(m, s19 + 0x18u);
        t42_call_hle(c, hle_game_01af2fc0, 0x01af2fc0ull, 0x01b259e4ull);
        uint32_t w20_f = (uint32_t)c->x[0];
        c->x[0] = m_ld64(m, s19 + 0x18u);
        t42_call_hle(c, hle_game_01af30f0, 0x01af30f0ull, 0x01b259f0ull);
        uint32_t gt59 = ((int32_t)(uint32_t)c->x[0] > 0x3b) ? 1u : 0u;
        if ((w21 & 1u) != 0u && ((w20_f | gt59) & 1u) != 0u) {
            st = 3u;
            m_st32(m, s19 + 0x2450u, 3u);
            entered_st3 = 1;
        } else {
            st = m_ld32(m, s19 + 0x2450u);
        }
    }

    if (entered_st3 || st == 3u) {
        uint64_t b8 = m_ld64(m, s19 + 0xb8u);
        if (b8 != 0ull) {
            c->x[0] = b8;
            t42_call(c, 0x01b29090ull, 0x01b25a30ull);
        }
        c->x[0] = m_ld64(m, s19 + 0x28u);
        t42_call_hle(c, hle_game_01b27880, 0x01b27880ull, 0x01b25a38ull);
        uint32_t w20_b = (uint32_t)c->x[0];

        c->x[0] = m_ld64(m, s19 + 0x28u);
        t42_call(c, 0x01b27b10ull, 0x01b25a44ull);
        V128 v8_saved = c->v[0];

        uint64_t x21_p = m_ld64(m, s19 + 0x20u);
        c->x[0] = m_ld64(m, s19 + 0x28u);
        t42_call(c, 0x01b278f0ull, 0x01b25a50ull);

        c->v[0] = v8_saved;
        c->x[1] = c->x[0];
        c->x[0] = x21_p;
        t42_call_hle(c, hle_game_01b2c9d0, 0x01b2c9d0ull, 0x01b25a60ull);

        c->x[0] = m_ld64(m, s19 + 0x28u);
        t42_call(c, 0x01b27af0ull, 0x01b25a68ull);
        if ((w20_b & 1u) != 0u || (c->x[0] & 1ull) != 0ull) {
            m_st32(m, s19 + 0x2450u, 4u);
            int32_t t = (int32_t)m_ld32(m, s19 + 0x2454u);
            if (t < 0) {
                m_st32(m, s19 + 0x2454u, (uint32_t)(t + 1));
                c->sp = saved_sp;
                return;
            }
            m_st64(m, s19 + 0x2450u, 5ull); // exact `str x8, [x19, #0x2450]`
            st = 5u;
        } else {
            st = m_ld32(m, s19 + 0x2450u);
        }
    }

    if (st == 4u) {
        int32_t t = (int32_t)m_ld32(m, s19 + 0x2454u);
        if (t < 0) {
            m_st32(m, s19 + 0x2454u, (uint32_t)(t + 1));
            c->sp = saved_sp;
            return;
        }
        m_st64(m, s19 + 0x2450u, 5ull); // exact `str x8, [x19, #0x2450]`
        st = 5u;
    }

    if (st == 5u) {
        c->x[0] = m_ld64(m, s19 + 0x20u);
        t42_call(c, 0x01b2c340ull, 0x01b25a9cull);
        if ((c->x[0] & 1ull) == 0ull) { c->sp = saved_sp; return; }

        c->x[0] = m_ld64(m, s19 + 0x20u);
        t42_call(c, 0x01b2cd70ull, 0x01b25aa8ull);
        if ((c->x[0] & 1ull) == 0ull) { c->sp = saved_sp; return; }

        c->x[0] = m_ld64(m, s19 + 0x38u);
        t42_call(c, 0x01b2a610ull, 0x01b25ab4ull);
        uint32_t next_state = 5u;
        if ((c->x[0] & 1ull) == 0ull) {
            c->x[0] = m_ld64(m, s19 + 0x38u);
            t42_call(c, 0x01b2a620ull, 0x01b25af8ull);
            if ((c->x[0] & 1ull) == 0ull) {
                next_state = 4u;
            } else {
                c->x[0] = m_ld64(m, s19 + 0x28u);
                t42_call(c, 0x01b27ae0ull, 0x01b25b04ull);
                uint32_t w20_c = (uint32_t)c->x[0];
                c->x[0] = x19 + 0x2540ull;
                t42_call(c, 0x01b0e780ull, 0x01b25b14ull);
                if ((c->x[0] & 1ull) == 0ull && (w20_c & 1u) != 0u &&
                    m_ld8(m, s19 + 0xacu) == 0u && m_ld8(m, s19 + 0x246du) == 0u) {
                    c->x[0] = m_ld64(m, s19 + 0x38u);
                    t42_call(c, 0x01b2a630ull, 0x01b25b38ull);
                    next_state = 4u;
                }
            }
        }
        c->x[0] = x19 + 0x40ull;
        c->x[1] = (uint64_t)next_state;
        c->sp = saved_sp;
        t42_tailcall(c, 0x02f067b0ull);
        return;
    }

    c->sp = saved_sp;
}

// 50. 0x01b2c9d0 (76i, 0.69% INCL): Step 16e audio/bgm sync
ACNH_HOT void hle_game_01b2c9d0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t s0  = (uint32_t)c->x[0];
    uint64_t x8  = m_ld64(m, s0 + 0x20u);
    if (x8 == 0ull) return;

    uint32_t mode = m_ld32(m, s0 + 0x2cu);
    uint64_t sub;
    if (mode == 0u) {
        sub = m_ld64(m, (uint32_t)x8 + 0x218u);
    } else if (mode == 1u) {
        sub = m_ld64(m, (uint32_t)x8 + 0x220u);
    } else if (mode == 2u) {
        sub = m_ld64(m, (uint32_t)x8 + 0x228u);
    } else {
        return;
    }
    if (sub == 0ull) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x50ull);
    c->sp             = (uint64_t)sp32;
    uint64_t x19      = c->x[1];
    float    s8_in    = t42_v_get_f32(c, 0u);

    uint64_t v220 = m_ld64(m, m_ldp32(m, (uint32_t)sub) + 0x220u);
    c->x[0] = sub;
    t42_call(c, v220, 0x01b2ca28ull);
    uint64_t x20 = c->x[0];
    if (x20 == 0ull) {
        c->sp = saved_sp;
        return;
    }

    uint64_t x21 = m_ld64(m, (uint32_t)x20 + 0x48u);
    if (x21 != 0ull) {
        float s8_scaled = s8_in * m_ldf32(m, 0x039d6108u); // 60.0f
        m_st64(m, sp32,      m_ld64(m, 0x042f51d8u) + 0x10ull);
        m_st32(m, sp32 + 8u, 0x41u);
        uint64_t fn18 = m_ld64(m, m_ldp32(m, (uint32_t)x21) + 0x18u);
        c->x[0] = x21;
        c->x[1] = (uint64_t)sp32;
        t42_call(c, fn18, 0x01b2ca70ull);

        uint64_t fn428 = m_ld64(m, m_ldp32(m, (uint32_t)x21 + 0x18u) + 0x428u);
        c->x[0] = m_ld64(m, (uint32_t)x21 + 8u);
        c->x[1] = 1ull;
        t42_v_setf32_zero_hi(c, 0u, s8_scaled);
        t42_call(c, fn428, 0x01b2ca88ull);
    }

    c->x[0] = x19; t42_call(c, 0x010233a0ull, 0x01b2ca90ull); uint64_t a1 = c->x[0];
    c->x[0] = x19; t42_call(c, 0x01023350ull, 0x01b2ca9cull); uint32_t a2 = (uint32_t)c->x[0];
    c->x[0] = x19; t42_call(c, 0x01023520ull, 0x01b2caa8ull); uint64_t a3 = c->x[0];
    c->x[0] = x19; t42_call(c, 0x01023530ull, 0x01b2cab4ull); uint64_t a4 = c->x[0];

    c->x[0] = x20;
    c->x[1] = a1;
    c->x[2] = (uint64_t)a2;
    c->x[3] = a3;
    c->x[4] = a4;
    t42_call_hle(c, hle_game_02685ec0, 0x02685ec0ull, 0x01b2caccull);
    c->sp = saved_sp;
}

// 51. 0x02685ec0 (3i): null-guarded tail-call -> 0x02dcb3d0
ACNH_HOT void hle_game_02685ec0(Cpu *c) {
    if (c->x[0] != 0ull) {
        t42_tailcall_hle(c, hle_game_02dcb3d0, 0x02dcb3d0ull);
    }
}

// 52. 0x02dcb3d0 (38i, 0.92% INCL!): AudioParam::applyAndNotify
ACNH_HOT void hle_game_02dcb3d0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint64_t x22 = m_ld64(m, (uint32_t)x19 + 0x48u);
    if (m_ld64(m, (uint32_t)x22 + 8u) == 0ull) {
        c->x[0] = 0ull;
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x40ull);
    c->sp             = (uint64_t)sp32;
    uint64_t x21 = c->x[1];
    uint32_t w20 = (uint32_t)c->x[2];

    m_st64(m, sp32,      m_ld64(m, 0x042f4898u) + 0x10ull);
    m_st32(m, sp32 + 8u, 9u);
    uint64_t fn18 = m_ld64(m, m_ldp32(m, (uint32_t)x22) + 0x18u);
    c->x[0] = x22;
    c->x[1] = (uint64_t)sp32;
    t42_call(c, fn18, 0x02dcb428ull);

    uint64_t fn5c0 = m_ld64(m, m_ldp32(m, (uint32_t)x22 + 0x18u) + 0x5c0u);
    c->x[0] = m_ld64(m, (uint32_t)x22 + 8u);
    c->x[1] = x21;
    c->x[2] = (uint64_t)w20;
    t42_call(c, fn5c0, 0x02dcb440ull);

    c->x[0] = x19;
    t42_call_hle(c, hle_game_02dcb290, 0x02dcb290ull, 0x02dcb448ull);

    c->x[0] = 1ull;
    c->sp = saved_sp;
}

// 53. 0x02dcb290 (77i): AudioParam::commitDirtyBits
ACNH_HOT void hle_game_02dcb290(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t s19 = (uint32_t)x19;
    uint64_t x8  = m_ld64(m, s19 + 0x48u);
    if (m_ld64(m, (uint32_t)x8 + 8u) == 0ull) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x30ull);
    c->sp             = (uint64_t)sp32;

    uint64_t fn20 = m_ld64(m, m_ldp32(m, s19) + 0x20u);
    c->x[0] = x19;
    t42_call(c, fn20, 0x02dcb2bcull);

    uint16_t flg = m_ld16(m, s19 + 0x58u);
    if ((flg & 1u) != 0u) {
        uint64_t x20 = m_ld64(m, s19 + 0x48u);
        m_st64(m, sp32,      m_ld64(m, 0x042f4898u) + 0x10ull);
        m_st32(m, sp32 + 8u, 2u);
        uint64_t fn18 = m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0x18u);
        c->x[0] = x20; c->x[1] = (uint64_t)sp32;
        t42_call(c, fn18, 0x02dcb318ull);

        uint64_t fn588 = m_ld64(m, m_ldp32(m, (uint32_t)x20 + 0x18u) + 0x588u);
        c->x[0] = m_ld64(m, (uint32_t)x20 + 8u);
        t42_call(c, fn588, 0x02dcb328ull);
        flg = m_ld16(m, s19 + 0x58u);
    }
    if ((flg & 2u) != 0u) {
        uint64_t x20 = m_ld64(m, s19 + 0x48u);
        m_st64(m, sp32,      m_ld64(m, 0x042f4898u) + 0x10ull);
        m_st32(m, sp32 + 8u, 3u);
        uint64_t fn18 = m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0x18u);
        c->x[0] = x20; c->x[1] = (uint64_t)sp32;
        t42_call(c, fn18, 0x02dcb360ull);

        uint64_t fn590 = m_ld64(m, m_ldp32(m, (uint32_t)x20 + 0x18u) + 0x590u);
        c->x[0] = m_ld64(m, (uint32_t)x20 + 8u);
        t42_call(c, fn590, 0x02dcb370ull);
        flg = m_ld16(m, s19 + 0x58u);
    }
    if ((flg & 4u) != 0u) {
        uint64_t x20 = m_ld64(m, s19 + 0x48u);
        m_st64(m, sp32,      m_ld64(m, 0x042f4898u) + 0x10ull);
        m_st32(m, sp32 + 8u, 1u);
        uint64_t fn18 = m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0x18u);
        c->x[0] = x20; c->x[1] = (uint64_t)sp32;
        t42_call(c, fn18, 0x02dcb3a8ull);

        uint64_t fn580 = m_ld64(m, m_ldp32(m, (uint32_t)x20 + 0x18u) + 0x580u);
        c->x[0] = m_ld64(m, (uint32_t)x20 + 8u);
        t42_call(c, fn580, 0x02dcb3b8ull);
    }

    uint64_t p50 = m_ld64(m, s19 + 0x50u);
    if (p50 != 0ull) {
        c->x[0] = p50;
        t42_call_hle(c, hle_game_02ef2e40, 0x02ef2e40ull, 0x02dcb2d8ull);
    }
    c->sp = saved_sp;
}

// 54. 0x02ef2e40 (22i): AudioParam::enqueueIfUnlinked (inlines 0x02ef3930!)
ACNH_HOT void hle_game_02ef2e40(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x1  = c->x[0];
    uint32_t s1  = (uint32_t)x1;
    if (m_ld64(m, s1 + 0x18u) != 0ull || m_ld64(m, s1 + 0x10u) != 0ull) return;

    uint64_t x19 = m_ld64(m, s1 + 0x38u);
    uint32_t s19 = (uint32_t)x19;
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    int64_t off = (int64_t)(int32_t)m_ld32(m, s19 + 0x54u);
    c->x[0] = x19 + 0x40ull;
    c->x[1] = x1 + (uint64_t)off;
    t42_call_hle(c, hle_game_02967c40, 0x02967c40ull, 0x02ef3950ull);

    m_st32(m, s19 + 0x50u, m_ld32(m, s19 + 0x50u) + 1u);
    c->sp = saved_sp;
}

// ============================================================================
// Section E — Priority 5: Top MainScene::calc COLD Callees + List Leaves (38 PCs)
// ============================================================================

// --- Step 11 (0x011978b0) callees ---

// 55. 0x0118d860 (1i `ret`): no-op leaf
ACNH_HOT void hle_game_0118d860(Cpu *c) {
    (void)c;
}

// 56. 0x01157120 (45i): Step 11 cleanup helper
ACNH_HOT void hle_game_01157120(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t s19 = (uint32_t)x19;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    uint64_t x21 = m_ld64(m, s19 + 0x78u);
    if (x21 != 0ull && (m_ld64(m, (uint32_t)x21 + 0x10u) != 0ull || m_ld64(m, (uint32_t)x21 + 8u) != 0ull)) {
        uint64_t cs = x19 + 8ull;
        c->x[0] = cs;
        t42_call_hle(c, hle_game_029a2a80, 0x029a2a80ull, 0x01157158ull);

        int64_t off = (int64_t)(int32_t)m_ld32(m, s19 + 0x5cu);
        c->x[0] = x21 + (uint64_t)off;
        t42_call_hle(c, hle_game_02967c60, 0x02967c60ull, 0x01157164ull);

        m_st32(m, s19 + 0x58u, m_ld32(m, s19 + 0x58u) - 1u);
        c->x[0] = cs;
        t42_call_hle(c, hle_game_029a2a90, 0x029a2a90ull, 0x01157178ull);
    }

    uint64_t p70 = m_ld64(m, s19 + 0x70u);
    m_st64(m, s19 + 0x78u, 0ull);
    if (p70 != 0ull) {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)p70) + 0x18u);
        c->x[0] = p70;
        t42_call(c, fn, 0x01157190ull);
        m_st64(m, s19 + 0x70u, 0ull);
    }

    uint64_t p68 = m_ld64(m, s19 + 0x68u);
    if (p68 != 0ull) {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)p68) + 0x18u);
        c->x[0] = p68;
        t42_call(c, fn, 0x011571a8ull);
        m_st64(m, s19 + 0x68u, 0ull);
    }

    uint64_t p90 = m_ld64(m, s19 + 0x90u);
    if (p90 != 0ull) {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)p90) + 0x20u);
        c->x[0] = p90;
        t42_call(c, fn, 0x011571c0ull);
        m_st64(m, s19 + 0x90u, 0ull);
    }

    c->sp = saved_sp;
}

// 57. 0x01157260 (1i `ret`): no-op leaf
ACNH_HOT void hle_game_01157260(Cpu *c) {
    (void)c;
}

// --- Step 22 (0x0152fef0) callees ---

// 58. 0x01ee9640 (64i): isNormalGameplayState (Wave N: inlined 0x029a3cf0 isMainThread,
//     0x02f027b0, 0x01f1db40, 0x01bc8b20 -> 0x01b99610!)
ACNH_HOT void hle_game_01ee9640(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x30ull);
    c->sp             = (uint64_t)sp32;

    uint32_t w19 = 1u;
    uint64_t p0  = m_ld64(m, m_ldp32(m, 0x042d1f90u));
    if (p0 != 0ull) {
#ifndef GAME_HOT_HLE_STANDALONE
        // Inlined 0x029a3cf0 (sead::ThreadMgr::isMainThread, 12i)
        const KThread *kt = (const KThread *)c->thread;
        uint32_t ttype    = (kt && kt->nn_ttype_ga)
                                ? (uint32_t)kt->nn_ttype_ga
                                : m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u);
        uint32_t slot     = m_ld32(m, (uint32_t)p0 + 0x68u);
        uint64_t cur_thr  = m_ld64(m, ttype + 0x80u + (slot << 3));
        if (m_ld64(m, (uint32_t)p0 + 0x60u) == cur_thr) {
            // Inlined 0x02f027b0 (8i): [[0x042d0c88]]->+0x330
            uint32_t sm = m_ldp32(m, m_ldp32(m, 0x042d0c88u));
            uint64_t sc = (sm != 0u) ? m_ld64(m, sm + 0x330u) : 0ull;
            if (sc != 0ull && (int32_t)m_ld32(m, (uint32_t)sc + 8u) < 2) {
                c->x[0] = 0ull;
                c->sp   = saved_sp;
                return;
            }
            w19 = 0u;
        }
#else
        c->x[0] = p0;
        t42_call(c, 0x029a3cf0ull, 0x01ee9664ull);
        if ((c->x[0] & 1ull) != 0ull) {
            t42_call(c, 0x02f027b0ull, 0x01ee966cull);
            if (c->x[0] != 0ull && (int32_t)m_ld32(m, (uint32_t)c->x[0] + 8u) < 2) {
                c->x[0] = 0ull;
                c->sp   = saved_sp;
                return;
            }
            w19 = 0u;
        }
#endif
    }

    m_st32(m, sp32 + 0x18u, 0x0cu);
    c->x[0] = (uint64_t)(sp32 + 0x18u);
    t42_call_hle(c, hle_game_01fe8ab0, 0x01fe8ab0ull, 0x01ee96acull);
    if ((c->x[0] & 1ull) != 0ull) {
        m_st32(m, sp32 + 8u, 0x0fu);
        c->x[0] = (uint64_t)(sp32 + 8u);
        t42_call_hle(c, hle_game_01fe8ab0, 0x01fe8ab0ull, 0x01ee96c0ull);
        if ((c->x[0] & 1ull) == 0ull) {
            c->x[0] = 0ull;
            c->sp   = saved_sp;
            return;
        }
#ifndef GAME_HOT_HLE_STANDALONE
        // Inlined 0x01f1db40 (11i pure leaf): [[0x042d3d30]] -> bit 2 at +0x4fa3d1
        uint32_t fobj = m_ldp32(m, m_ldp32(m, 0x042d3d30u));
        uint32_t b_f  = (fobj != 0u) ? (((uint32_t)m_ld8(m, fobj + 0x4fa3d1u) >> 2) & 1u) : 0u;
        if (((w19 | ~b_f) & 1u) != 0u) {
#else
        t42_call(c, 0x01f1db40ull, 0x01ee96c8ull);
        if (((w19 | ~(uint32_t)c->x[0]) & 1u) != 0u) {
#endif
            c->x[0] = 0ull;
            c->sp   = saved_sp;
            return;
        }
    }

    uint64_t mgr = m_ld64(m, m_ldp32(m, 0x042d0df0u));
    if (mgr != 0ull) {
#ifndef GAME_HOT_HLE_STANDALONE
        // Inlined 0x01bc8b20 (2i) -> 0x01b99610 (2i): [[mgr+0x10]+0x6cb] & 1
        uint32_t sub = m_ldp32(m, (uint32_t)mgr + 0x10u);
        if ((m_ld8(m, sub + 0x6cbu) & 1u) != 0u) {
#else
        c->x[0] = mgr;
        t42_call(c, 0x01bc8b20ull, 0x01ee96f8ull);
        if ((c->x[0] & 1ull) != 0ull) {
#endif
            c->x[0] = 0ull;
            c->sp   = saved_sp;
            return;
        }
    }

    c->x[0] = 1ull;
    c->sp   = saved_sp;
}

// 59. 0x01565070 (3i): FieldMgr::getLayerByIndex thunk -> 0x0154f3b0
ACNH_HOT void hle_game_01565070(Cpu *c) {
    c->x[0] += 0x28ull;
    c->x[1] = (uint64_t)(uint32_t)c->x[1];
    t42_tailcall_hle(c, hle_game_0154f3b0, 0x0154f3b0ull);
}

// 60. 0x0154f3b0 (16i, pure leaf): FieldLayerTable::getLayer
ACNH_HOT void hle_game_0154f3b0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t idx  = (uint32_t)c->x[1];
    if (idx == 0u) {
        c->x[0] = m_ld64(m, self + 0x198u);
        return;
    }
    uint32_t base = self + 8u;
    uint32_t addr = (idx < 0x32u) ? (base + (uint32_t)((int64_t)(int32_t)idx << 3)) : base;
    c->x[0] = m_ld64(m, addr);
}

// 61. 0x010d1e00 (65i): JobQueue/Task submit helper
ACNH_HOT void hle_game_010d1e00(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x20 = c->x[0];
    uint64_t x19 = c->x[1];
    uint32_t s20 = (uint32_t)x20;
    uint32_t s19 = (uint32_t)x19;

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0xa0ull);
    c->sp             = (uint64_t)sp32;

    uint64_t x21 = (uint64_t)(sp32 + 0x20u);
    m_st16(m, sp32 + 0x28u, 0x0100u);
    m_st64(m, sp32 + 0x20u, m_ld64(m, 0x042d5158u) + 0x10ull);
    m_st8(m,  sp32 + 0x2au, 0u);
    m_st64(m, sp32 + 0x30u, 0ull);
    m_st64(m, sp32 + 0x38u, 0ull);
    m_st64(m, sp32 + 0x40u, 0ull);
    m_st64(m, sp32 + 0x48u, 0ull);
    m_st64(m, sp32 + 0x50u, 0ull);
    m_st64(m, sp32 + 0x58u, m_ld64(m, s19 + 0x18u));
    m_st64(m, sp32 + 0x60u, m_ld64(m, 0x042d0668u) + 0x10ull);
    m_st64(m, sp32 + 0x68u, m_ld64(m, 0x042d0660u));

    c->x[0] = x21 + 0x40ull;
    c->x[1] = x19 + 0x38ull;
    t42_call(c, 0x029904f0ull, 0x010d1e70ull);

    m_st64(m, sp32 + 0x48u, m_ld64(m, s19 + 0x10u));
    m_st64(m, sp32 + 0x40u, m_ld64(m, s19 + 8u));
    m_st16(m, sp32 + 0x28u, 1u);
    m_st8(m,  sp32 + 0x2au, m_ld8(m, s19 + 1u));
    m_st64(m, sp32 + 0x38u, m_ld64(m, s20 + 8u));

    uint64_t p28 = m_ld64(m, s19 + 0x28u);
    if (p28 != 0ull) {
        c->x[0] = p28;
        c->x[1] = x21;
        t42_call_hle(c, hle_game_03200b70, 0x03200b70ull, 0x010d1ea8ull);
        c->x[0] = 1ull;
    } else {
        m_st64(m, sp32 + 0x10u, x21);
        m_st64(m, sp32 + 0x18u, m_ld64(m, s19 + 0x20u));
        m_st64(m, sp32 + 0x08u, 0ull);
        uint64_t q = m_ld64(m, s19 + 0x30u);
        if (q == 0ull) q = m_ld64(m, s20);
        c->x[0] = q;
        c->x[1] = (uint64_t)(sp32 + 8u);
        if (m_ld8(m, s19) != 0u) {
            t42_call(c, 0x03201b60ull, 0x010d1ed4ull);
            c->x[0] &= 1ull;
        } else {
            t42_call_hle(c, hle_game_03201820, 0x03201820ull, 0x010d1f00ull);
            c->x[0] = 1ull;
        }
    }
    c->sp = saved_sp;
}

// --- Step 9/21 (0x015652a0 / 0x015652f0) callees ---

// 62. 0x01550560 (17i): FieldSub::calcArray
ACNH_HOT void hle_game_01550560(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t cnt  = m_ld32(m, self + 8u);
    if (cnt == 0u) return;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;
    uint64_t ptr = m_ld64(m, self + 0x10u);
    do {
        if ((int32_t)m_ld32(m, (uint32_t)ptr + 0x2cu) >= 1) {
            c->x[0] = ptr;
            t42_call(c, 0x0168be90ull, 0x0155058cull);
        }
        ptr += 0x30ull;
        cnt--;
    } while (cnt != 0u);
    c->sp = saved_sp;
}

// 63. 0x01529de0 (26i): FieldSave::checkDirtyAndFlush
ACNH_HOT void hle_game_01529de0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t s19 = (uint32_t)x19;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t hobj = m_ldp32(m, 0x042ffe30u);
    if (m_ld32(m, hobj + 0x38u) == 0x85721acfu && (m_ld8(m, s19 + 8u) & 1u) != 0u) {
#else
    c->x[0] = 0x85721acfull;
    t42_call(c, 0x01fed4e0ull, 0x01529dfcull);
    if ((c->x[0] & 1ull) != 0ull && (m_ld8(m, s19 + 8u) & 1u) != 0u) {
#endif
        uint32_t cnt = m_ld32(m, s19 + 0x10u);
        if (cnt != 0u) {
            uint64_t ptr = m_ld64(m, s19 + 0x18u);
            do {
                c->x[0] = m_ld64(m, (uint32_t)ptr);
                t42_call(c, 0x01529070ull, 0x01529e1cull);
                if ((c->x[0] & 1ull) == 0ull) {
                    c->x[0] = m_ld64(m, (uint32_t)ptr);
                    c->sp   = saved_sp;
                    t42_tailcall(c, 0x01528e60ull);
                    return;
                }
                ptr += 8ull;
                cnt--;
            } while (cnt != 0u);
        }
    }
    c->sp = saved_sp;
}

// 64. 0x0151e0a0 (19i): FieldXLink::calcStep
ACNH_HOT void hle_game_0151e0a0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x0  = c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x40ull);
    c->sp             = (uint64_t)sp32;

    m_st64(m, sp32,        0ull);
    m_st64(m, sp32 + 0x08u, (uint64_t)(sp32 + 0x10u));
    m_st64(m, sp32 + 0x10u, m_ld64(m, 0x042e4128u) + 0x10ull);
    m_st8(m,  sp32 + 0x18u, 0u);
    m_st64(m, sp32 + 0x20u, 0ull);
    m_st8(m,  sp32 + 0x28u, 1u);

    c->x[0] = x0 + 8ull;
    c->x[1] = (uint64_t)sp32;
    t42_call_hle(c, hle_game_026500d0, 0x026500d0ull, 0x0151e0e0ull);
    c->sp = saved_sp;
}

// 65. 0x0154f1b0 (14i, pure leaf): FieldLayerTable::clearFrameFlags (wired from t28 0x015652f0!)
ACNH_HOT void hle_game_0154f1b0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    for (uint32_t i = 0u; i < 0x32u; i++) {
        uint64_t p = m_ld64(m, self + 8u + (i << 3));
        if (p != 0ull) {
            m_st32(m, (uint32_t)p + 0x184u, 0u);
        }
    }
    uint64_t p198 = m_ld64(m, self + 0x198u);
    if (p198 != 0ull) {
        m_st32(m, (uint32_t)p198 + 0x184u, 0u);
    }
}

// 66. 0x015301d0 (4i): null-guarded tail-call -> 0x03200f30
ACNH_HOT void hle_game_015301d0(Cpu *c) {
    uint64_t p = m_ld64(c->mem, (uint32_t)c->x[0] + 8u);
    c->x[0] = p;
    if (p != 0ull) {
        t42_tailcall(c, 0x03200f30ull);
    }
}

// 67. 0x015300a0 (62i): FieldLayerCache::flushPending50
ACNH_HOT void hle_game_015300a0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t s19 = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x60ull);
    c->sp             = (uint64_t)sp32;
    uint32_t fld_slot = m_ldp32(m, 0x042d1ba8u);

    for (uint32_t i = 0u; i < 0x32u; i++) {
        m_st32(m, sp32 + 0x0cu, i);
        if (m_ld32(m, s19 + 0x7d8u + (i << 2)) == 1u) {
            c->x[0] = m_ld64(m, fld_slot);
            c->x[1] = (uint64_t)i;
            t42_call_hle(c, hle_game_01565070, 0x01565070ull, 0x0153010cull);
            uint64_t x20 = c->x[0];
            if (x20 != 0ull && (i != 0u || (m_ld8(m, (uint32_t)x20 + 8u) & 1u) == 0u)) {
                int32_t idx = (int32_t)m_ld32(m, sp32 + 0x0cu);
                uint32_t p_addr = ((uint32_t)idx < 0x32u) ? (s19 + 8u + (uint32_t)((int64_t)idx << 3)) : (s19 + 8u);
                uint64_t job = m_ld64(m, p_addr);
                if (job != 0ull && m_ld32(m, (uint32_t)job + 0x40u) != 6u) {
                    c->x[0] = job;
                    t42_call(c, 0x03200f50ull, 0x0153014cull);
                }
                c->x[0] = x20;
                t42_call_hle(c, hle_game_014db9d0, 0x014db9d0ull, 0x01530154ull);
                idx = (int32_t)m_ld32(m, sp32 + 0x0cu);
                uint32_t f_addr = ((uint32_t)idx < 0x32u) ? (s19 + 0x7d8u + (uint32_t)((int64_t)idx << 2)) : (s19 + 0x7d8u);
                m_st32(m, f_addr, 0u);
            }
        }
    }
    c->sp = saved_sp;
}

// 68. 0x01542650 (6i, pure leaf): inlines 0x01545d20
ACNH_HOT void hle_game_01542650(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t p = m_ld64(m, (uint32_t)c->x[0] + 0x138u);
    if (p != 0ull) {
        m_st64(m, (uint32_t)p + 0x90u, 0ull);
    }
}

// 69. 0x01542660 (23i): inlines 0x01545bb0
ACNH_HOT void hle_game_01542660(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    c->x[0] = x19 + 0x10ull;
    t42_call(c, 0x015397b0ull, 0x01542678ull);

    uint64_t sub = x19 + 0x128ull;
    c->x[0] = sub + 0x28ull;
    t42_call(c, 0x0156c710ull, 0x01545bc8ull);

    c->x[0] = sub + 0x60ull;
    t42_call(c, 0x0266a070ull, 0x01545bd0ull);

    m_st32(m, (uint32_t)sub + 8u, 0u);
    m_st64(m, (uint32_t)sub + 0x18u, 0ull);
    c->sp = saved_sp;
}

// 70. 0x0154f1f0 (4i): null-guarded tail-call -> 0x014db940
ACNH_HOT void hle_game_0154f1f0(Cpu *c) {
    uint64_t p = m_ld64(c->mem, (uint32_t)c->x[0] + 0x198u);
    c->x[0] = p;
    if (p != 0ull) {
        t42_tailcall(c, 0x014db940ull);
    }
}

// 71. 0x0154f200 (29i): FieldLayerTable::cleanupSpecialLayer
ACNH_HOT void hle_game_0154f200(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t s19 = (uint32_t)x19;
    uint64_t p   = m_ld64(m, s19 + 0x198u);
    if (p == 0ull) return;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    if ((m_ld8(m, (uint32_t)p + 8u) & 1u) != 0u) {
        m_st64(m, s19 + 0x198u, 0ull);
        c->sp = saved_sp;
        return;
    }

    t42_call(c, 0x01fef380ull, 0x0154f22cull);
    int keep = 0;
    if (m_ld32(m, (uint32_t)c->x[0] + 0x38u) == 0x565b4abau) {
        t42_call(c, 0x01fef420ull, 0x0154f23cull);
        if (m_ld32(m, (uint32_t)c->x[0] + 0x38u) == 0x565b4abau) {
            keep = 1;
        }
    }
    if (!keep) {
        c->x[0] = m_ld64(m, s19 + 0x198u);
        t42_call(c, 0x014db490ull, 0x0154f250ull);
        uint64_t p2 = m_ld64(m, s19 + 0x198u);
        if (p2 != 0ull) {
            uint64_t fn8 = m_ld64(m, m_ldp32(m, (uint32_t)p2) + 8u);
            c->x[0] = p2;
            t42_call(c, fn8, 0x0154f264ull);
        }
        m_st64(m, s19 + 0x198u, 0ull);
    }
    c->sp = saved_sp;
}

// 72. 0x0154f280 (76i): FieldLayerTable::createMissingLayers
ACNH_HOT void hle_game_0154f280(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t s19 = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x70ull);
    c->sp             = (uint64_t)sp32;

    uint64_t x20 = m_ld64(m, m_ldp32(m, m_ldp32(m, 0x042d1ba8u)) + 0x18u);
    uint32_t x25 = m_ldp32(m, 0x042e40c8u) + 8u;

    for (uint32_t i = 0u; i < 0x32u; i++) {
        m_st32(m, sp32, i);
        if (i == 0u) continue;
        if (m_ld64(m, s19 + 8u + (i << 3)) != 0ull) continue;

        uint32_t id = m_ld32(m, x25 + (i << 2));
        m_st32(m, sp32 + 0x1cu, id);
        c->x[0] = (uint64_t)(sp32 + 8u);
        c->x[1] = (uint64_t)(sp32 + 0x1cu);
        t42_call(c, 0x014e27d0ull, 0x0154f328ull);

        uint64_t x21_res = 0ull;
        if (m_ld64(m, sp32 + 0x10u) != 0ull) {
            c->x[0] = (uint64_t)(sp32 + 8u);
            t42_call(c, 0x014e2d20ull, 0x0154f338ull);
            m_st32(m, sp32 + 4u, (uint32_t)c->x[0]);
            uint32_t k = m_ld32(m, sp32 + 4u);
            uint32_t k_clamped = (k < 7u) ? k : 0u;
            c->x[0] = m_ld64(m, 0x04064930u + (k_clamped << 3));
            c->x[1] = x20;
            c->x[2] = (uint64_t)(sp32 + 8u);
            t42_call(c, 0x0151e8b0ull, 0x0154f358ull);
            x21_res = c->x[0];
        }
        c->x[0] = (uint64_t)(sp32 + 8u);
        t42_call(c, 0x014e2b30ull, 0x0154f36cull);

        int32_t idx = (int32_t)m_ld32(m, sp32);
        uint32_t dst = ((uint32_t)idx < 0x32u) ? (s19 + 8u + (uint32_t)((int64_t)idx << 3)) : (s19 + 8u);
        m_st64(m, dst, x21_res);
    }
    c->sp = saved_sp;
}

// 73. 0x015505b0 (23i): FieldSub::notifyWorldMgr
ACNH_HOT void hle_game_015505b0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t cnt  = m_ld32(m, self + 8u);
    if (cnt == 0u) return;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;
    uint32_t wmgr_slot = m_ldp32(m, 0x042d0780u);
    uint64_t ptr = m_ld64(m, self + 0x10u);
    do {
        if ((m_ld8(m, (uint32_t)ptr + 0x10u) & 2u) != 0u) {
            uint64_t tgt = m_ld64(m, m_ldp32(m, wmgr_slot) + 0x100u);
            if (tgt != 0ull) {
                c->x[0] = tgt;
                c->x[1] = ptr;
                t42_call(c, 0x01690170ull, 0x015505f0ull);
            }
        }
        ptr += 0x30ull;
        cnt--;
    } while (cnt != 0u);
    c->sp = saved_sp;
}

// 74. 0x01529e50 (89i): FieldSave::commitActiveSlot (inlines 0x01529ea0!)
ACNH_HOT void hle_game_01529e50(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t s19 = (uint32_t)x19;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t hobj = m_ldp32(m, 0x042ffe30u);
    if (m_ld32(m, hobj + 0x38u) != 0x85721acfu || (m_ld8(m, s19 + 8u) & 1u) == 0u) {
#else
    c->x[0] = 0x85721acfull;
    t42_call(c, 0x01fed4e0ull, 0x01529e6cull);
    if ((c->x[0] & 1ull) == 0ull || (m_ld8(m, s19 + 8u) & 1u) == 0u) {
#endif
        c->sp = saved_sp;
        return;
    }

    uint32_t slot = m_ld32(m, s19 + 0x20u);
    uint32_t sp32 = (uint32_t)(saved_sp - 0x50ull);
    c->sp         = (uint64_t)sp32;
    m_st32(m, sp32 + 0x2cu, slot);

    uint32_t cap = m_ld32(m, s19 + 0x10u);
    if (cap <= slot) {
        c->sp = saved_sp;
        return;
    }
    uint32_t arr = m_ldp32(m, s19 + 0x18u);
    uint64_t x21 = m_ld64(m, arr + (slot << 3));

    t42_call(c, 0x01eecf20ull, 0x01529ee0ull);
    uint64_t sv = c->x[0];
    if (sv == 0ull) {
        c->sp = saved_sp;
        return;
    }

    c->x[0] = (uint64_t)(sp32 + 8u);
    c->x[1] = sv + 0x1575e8ull;
    c->x[2] = 0ull;
    t42_call(c, 0x01ee9350ull, 0x01529f00ull);
    m_st64(m, sp32 + 8u, m_ld64(m, 0x042e1ce0u) + 0x10ull);
    c->x[0] = (uint64_t)(sp32 + 8u);
    t42_call(c, 0x01ee9490ull, 0x01529f18ull);
    uint64_t x20 = m_ld64(m, sp32 + 0x10u);
    c->x[0] = x20;
    c->x[1] = 0x0da2acull;
    t42_call(c, 0x01ee94f0ull, 0x01529f2cull);
    uint64_t dst1 = m_ld64(m, (uint32_t)x20 + 8u) + m_ld64(m, (uint32_t)x20 + 0x10u);
    m_st16(m, (uint32_t)(dst1 + 0x0cfa2aull), m_ld16(m, (uint32_t)x21 + 0x0cu));
    c->x[0] = (uint64_t)(sp32 + 8u);
    t42_call(c, 0x01ee93d0ull, 0x01529f4cull);

    c->x[0] = (uint64_t)(sp32 + 8u);
    c->x[1] = sv + 0x17c4c0ull;
    c->x[2] = 0ull;
    t42_call(c, 0x01ee9350ull, 0x01529f64ull);
    m_st64(m, sp32 + 8u, m_ld64(m, 0x042e4220u) + 0x10ull);
    c->x[0] = (uint64_t)(sp32 + 8u);
    t42_call(c, 0x01ee9490ull, 0x01529f7cull);
    uint64_t x19_b = m_ld64(m, sp32 + 0x10u);
    c->x[0] = x19_b;
    c->x[1] = 0x92ull;
    t42_call(c, 0x01ee94f0ull, 0x01529f8cull);
    uint64_t dst2 = m_ld64(m, (uint32_t)x19_b + 8u) + m_ld64(m, (uint32_t)x19_b + 0x10u);
    c->x[0] = dst2;
    c->x[1] = x21 + 0x10ull;
    c->x[2] = (uint64_t)m_ld16(m, (uint32_t)x21 + 0x0eu);
    t42_call(c, 0x01f8f2a0ull, 0x01529fa0ull);
    c->x[0] = (uint64_t)(sp32 + 8u);
    t42_call(c, 0x01ee93d0ull, 0x01529fa8ull);

    c->sp = saved_sp;
}

// 75. 0x01529fc0 (31i): FieldSave::clearPendingList
ACNH_HOT void hle_game_01529fc0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t s19 = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    c->x[0] = 0x85721acfull;
    t42_call(c, 0x01fed4e0ull, 0x01529fe0ull);
    if ((c->x[0] & 1ull) != 0ull) {
        uint32_t flg = m_ld32(m, s19 + 8u);
        if ((flg & 1u) != 0u) {
            m_st32(m, s19 + 8u, flg & 0xfffffffeu);
        }
    }
    uint64_t arr = m_ld64(m, s19 + 0x18u);
    if (arr != 0ull) {
        uint32_t cnt = m_ld32(m, s19 + 0x10u);
        if (cnt != 0u) {
            uint64_t ptr = arr;
            do {
                c->x[0] = m_ld64(m, (uint32_t)ptr);
                ptr += 8ull;
                t42_call(c, 0x01528dd0ull, 0x0152a00cull);
                cnt--;
            } while (cnt != 0u);
            arr = m_ld64(m, s19 + 0x18u);
        }
        if (arr != 0ull) {
            c->x[0] = arr;
            t42_call(c, 0x02967a20ull, 0x0152a024ull);
            m_st64(m, s19 + 0x18u, 0ull);
            m_st32(m, s19 + 0x10u, 0u);
        }
    }
    c->sp = saved_sp;
}

// 76. 0x0152aac0 (4i, pure leaf): FieldSave::resetHeader
ACNH_HOT void hle_game_0152aac0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    m_st32(m, self + 0x08u, 0u);
    m_st64(m, self + 0x10u, 0ull);
    m_st32(m, self + 0x18u, 0u);
}

// 77. 0x02c6fad0 (36i): TaskList16::removeEntry
ACNH_HOT void hle_game_02c6fad0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x0  = c->x[0];
    uint64_t x1  = c->x[1];
    uint32_t s0  = (uint32_t)x0;

    for (uint32_t b = 0u; b < 0x10u; b++) {
        uint64_t head = x0 + 0x108ull + (uint64_t)(b * 0x18u);
        uint32_t h32  = (uint32_t)head;
        uint64_t cur  = m_ld64(m, h32 + 8u);
        if (cur == head) continue;
        int64_t  off  = (int64_t)(int32_t)m_ld32(m, h32 + 0x14u);
        uint64_t sent = head - (uint64_t)off;
        uint64_t obj  = cur - (uint64_t)off;
        for (;;) {
            if (obj == x1) {
                uint64_t saved_sp = c->sp;
                c->sp = saved_sp - 0x20ull;
                c->x[0] = x1 + (uint64_t)off;
                t42_call_hle(c, hle_game_02967c60, 0x02967c60ull, 0x02c6fb48ull);
                m_st32(m, h32 + 0x10u, m_ld32(m, h32 + 0x10u) - 1u);
                c->sp = saved_sp;
                return;
            }
            cur = m_ld64(m, (uint32_t)(obj + (uint64_t)off) + 8u);
            obj = cur - (uint64_t)off;
            if (obj == sent) break;
        }
    }
    (void)s0;
}

// --- Step 16d (0x01ca3460) callees ---

// 78. 0x01ca3500 (149i): NpcTalkMgr::updateActivePlayers
ACNH_HOT void hle_game_01ca3500(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t s19 = (uint32_t)x19;
    uint64_t x20 = x19 + 0x15638ull;
    uint32_t s20 = (uint32_t)x20;

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x70ull);
    c->sp             = (uint64_t)sp32;

    // 1. Tick timers down; unlink entries whose timer goes < 0
    if ((int32_t)m_ld32(m, s20) >= 1) {
        int64_t idx = 0;
        do {
            uint64_t arr = m_ld64(m, s20 + 8u);
            uint64_t ent = m_ld64(m, (uint32_t)arr + (uint32_t)(idx << 3));
            uint32_t t   = m_ld32(m, (uint32_t)ent + 4u) - 1u;
            m_st32(m, (uint32_t)ent + 4u, t);

            arr = m_ld64(m, s20 + 8u);
            ent = m_ld64(m, (uint32_t)arr + (uint32_t)(idx << 3));
            if ((int32_t)m_ld32(m, (uint32_t)ent + 4u) < 0) {
                if (idx < (int64_t)(int32_t)m_ld32(m, s20)) {
                    m_st64(m, (uint32_t)ent, m_ld64(m, s20 + 0x10u));
                    m_st64(m, s20 + 0x10u, ent);
                }
                c->x[0] = x20;
                c->x[1] = (uint64_t)(uint32_t)idx;
                c->x[2] = 1ull;
                t42_call(c, 0x02968180ull, 0x01ca3588ull);
            } else {
                idx++;
            }
        } while (idx < (int64_t)(int32_t)m_ld32(m, s20));
    }

    // 2. Scan active players via PlayerIdIter
    c->x[8] = (uint64_t)sp32;
    t42_call(c, 0x01e669c0ull, 0x01ca35b0ull);
    c->x[8] = (uint64_t)(sp32 + 0x20u);
    t42_call(c, 0x01e669e0ull, 0x01ca35b8ull);
    c->x[0] = (uint64_t)sp32;
    c->x[1] = (uint64_t)(sp32 + 0x20u);
    t42_call_hle(c, hle_game_01e66950, 0x01e66950ull, 0x01ca35c4ull);

    if ((c->x[0] & 1ull) != 0ull) {
        float eps_hi = m_ldf32(m, 0x039d6484u);
        float eps_lo = m_ldf32(m, 0x039d6400u);
        for (;;) {
            c->x[0] = (uint64_t)sp32;
            c->x[1] = 0ull;
            t42_call(c, 0x01e66720ull, 0x01ca35ecull);
            float spd = t42_v_get_f32(c, 0u);

            // Exact ARM64: `fcmp s0, s8; b.hi` is `!(spd <= eps_hi)`; `fcmp s0, s9; b.lt` is `!(spd >= eps_lo)`
            int active = (!(spd <= eps_hi)) || (!(spd >= eps_lo));
            if (!active) {
                c->x[0] = (uint64_t)sp32;
                t42_call(c, 0x01e788d0ull, 0x01ca3604ull);
                active = (int)(c->x[0] & 1ull);
            }
            if (active) {
                c->x[0] = (uint64_t)sp32;
                t42_call(c, 0x01e666f0ull, 0x01ca3610ull);
                uint32_t pid = (uint32_t)c->x[0];
                int32_t cnt  = (int32_t)m_ld32(m, s20);
                int found    = 0;
                if (cnt != 0) {
                    uint32_t arr = m_ldp32(m, s20 + 8u);
                    uint64_t rem = (uint64_t)(int64_t)cnt << 3;
                    do {
                        uint64_t ent = m_ld64(m, arr);
                        arr += 8u;
                        if (m_ld32(m, (uint32_t)ent) == pid) {
                            m_st32(m, (uint32_t)ent + 4u, 0x96u);
                            found = 1;
                            break;
                        }
                        rem -= 8ull;
                    } while (rem != 0ull);
                }
                if (!found && cnt <= 0x17) {
                    int32_t cap = (int32_t)m_ld32(m, s20 + 4u);
                    if (cnt < cap) {
                        uint64_t node = m_ld64(m, s20 + 0x10u);
                        if (node != 0ull) {
                            m_st64(m, s20 + 0x10u, m_ld64(m, (uint32_t)node));
                        }
                        m_st64(m, (uint32_t)node, (uint64_t)pid | 0x0000009600000000ull);
                        int32_t n2 = (int32_t)m_ld32(m, s20);
                        int32_t c2 = (int32_t)m_ld32(m, s20 + 4u);
                        if (n2 < c2) {
                            uint32_t arr2 = m_ldp32(m, s20 + 8u);
                            m_st64(m, arr2 + (uint32_t)((int64_t)n2 << 3), node);
                            m_st32(m, s20, m_ld32(m, s20) + 1u);
                        }
                    }
                }
            }
            c->x[0] = (uint64_t)sp32;
            t42_call(c, 0x01e66810ull, 0x01ca36d0ull);
            c->x[8] = (uint64_t)(sp32 + 0x20u);
            t42_call(c, 0x01e669e0ull, 0x01ca36d8ull);
            c->x[0] = (uint64_t)sp32;
            c->x[1] = (uint64_t)(sp32 + 0x20u);
            t42_call_hle(c, hle_game_01e66950, 0x01e66950ull, 0x01ca36e4ull);
            if ((c->x[0] & 1ull) == 0ull) break;
        }
    }

    // 3. Dispatch visitor callbacks over [x19 + 0xb70]
    m_st64(m, sp32,      0x040dc5a0ull);
    m_st64(m, sp32 + 8u, x19);
    int32_t w20 = (int32_t)m_ld32(m, s19 + 0xb70u);
    if (w20 != 0) {
        uint64_t arr = m_ld64(m, s19 + 0xb78u);
        c->x[0] = (uint64_t)sp32;
        c->x[1] = m_ld64(m, (uint32_t)arr);
        t42_call(c, 0x01cb2590ull, 0x01ca370cull);
        if (w20 != 1) {
            uint64_t rem = ((uint64_t)(int64_t)w20 << 3) - 8ull;
            arr += 8ull;
            do {
                uint64_t fn = m_ld64(m, m_ldp32(m, sp32));
                c->x[0] = (uint64_t)sp32;
                c->x[1] = m_ld64(m, (uint32_t)arr);
                arr += 8ull;
                t42_call(c, fn, 0x01ca3734ull);
                rem -= 8ull;
            } while (rem != 0ull);
        }
    }

    c->sp = saved_sp;
}

// 79. 0x010e4d50 (1i `ret`): no-op leaf
ACNH_HOT void hle_game_010e4d50(Cpu *c) {
    (void)c;
}

// Helper for 0x01d26b70: query flag byte [x19 + v*0x9f8 + idx + 0x748]
static int t42_d26b70_check_flag(Cpu *c, uint32_t s19, uint32_t v_off, uint32_t x28_32,
                                 uint32_t sp_slot, uint64_t ss_vt, uint64_t str_va, uint64_t ret_lr) {
    uint8_t *m = c->mem;
    m_st64(m, sp_slot,      ss_vt);
    m_st64(m, sp_slot + 8u, str_va);
    c->x[1] = (uint64_t)sp_slot;
    t42_call(c, 0x01d1c3e0ull, ret_lr);
    int32_t idx = (int32_t)(uint32_t)c->x[0];
    if (idx < 0) return 0;
    uint32_t base = ((uint32_t)idx < 0x40u) ? (s19 + v_off + (uint32_t)idx) : x28_32;
    return (m_ld8(m, base + 0x748u) != 0u) ? 1 : 0;
}

// 80. 0x01d26b70 (486i): Step 16d villager thought-bubble selector & decay
ACNH_HOT void hle_game_01d26b70(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t s19 = (uint32_t)x19;

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x170ull);
    uint32_t x29_32   = sp32 + 0x160u;
    c->sp             = (uint64_t)sp32;

    m_st32(m, x29_32 - 0xa0u, 3u);
    c->x[0] = (uint64_t)(x29_32 - 0xa0u);
    t42_call_hle(c, hle_game_01fe8ab0, 0x01fe8ab0ull, 0x01d26ba4ull);
    if ((c->x[0] & 1ull) == 0ull) { c->sp = saved_sp; return; }

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0df0u));
    t42_call(c, 0x01bc7ee0ull, 0x01d26bb8ull);
    if ((c->x[0] & 1ull) != 0ull) { c->sp = saved_sp; return; }

    uint32_t x24_32 = s19 + 0x2c620u;
    int32_t  sel    = (int32_t)m_ld32(m, x24_32);
    if ((uint32_t)sel < 10u) {
        uint32_t slot = s19 + (uint32_t)(sel * 0x9f8);
        int keep = 0;
        if (m_ld8(m, slot + 0x9edu) != 0u && m_ld8(m, slot + 0x4c8u) > 0x1fu) {
            c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3e50u));
            c->x[1] = (uint64_t)(uint32_t)sel;
            c->x[2] = 0ull;
            t42_call(c, 0x01cc1ea0ull, 0x01d26cb0ull);
            c->x[1] = (uint64_t)m_ld16(m, m_ldp32(m, 0x042d7b20u));
            t42_call(c, 0x01cc18c0ull, 0x01d26cc0ull);
            if ((c->x[0] & 1ull) != 0ull) keep = 1;
        }
        if (!keep) {
            m_st32(m, x24_32, 0xffffffffu);
        }
    } else {
        c->x[8] = (uint64_t)(x29_32 - 0x60u);
        t42_call(c, 0x01e712f0ull, 0x01d26bdcull);
        c->x[0] = (uint64_t)(x29_32 - 0x70u);
        t42_call(c, 0x029a9fe0ull, 0x01d26be4ull);
        t42_call(c, 0x01ef0f00ull, 0x01d26be8ull);

        uint64_t x8_val = 0xffffffffull;
        uint64_t x9_val = 0xffffffffull;
        uint64_t x20_sv = c->x[0];
        if (x20_sv != 0ull) {
            c->x[0] = (uint64_t)(x29_32 - 0xa0u);
            c->x[1] = x20_sv;
            c->x[2] = 1ull;
            t42_call(c, 0x01ee9350ull, 0x01d26c04ull);
            uint64_t vt21 = m_ld64(m, 0x042d97d8u) + 0x10ull;
            uint32_t h1   = m_ldp32(m, x29_32 - 0x98u);
            m_st64(m, x29_32 - 0xa0u, vt21);
            uint64_t b1   = m_ld64(m, h1 + 8u) + m_ld64(m, h1 + 0x10u);
            int32_t  v22  = (int32_t)(int8_t)m_ld8(m, (uint32_t)(b1 + 0x1d6d3dull));
            c->x[0] = (uint64_t)(x29_32 - 0xa0u);
            t42_call(c, 0x01ee93d0ull, 0x01d26c34ull);

            c->x[0] = (uint64_t)(x29_32 - 0xa0u);
            c->x[1] = x20_sv;
            c->x[2] = 1ull;
            t42_call(c, 0x01ee9350ull, 0x01d26c44ull);
            uint32_t h2   = m_ldp32(m, x29_32 - 0x98u);
            m_st64(m, x29_32 - 0xa0u, vt21);
            uint64_t b2   = m_ld64(m, h2 + 8u) + m_ld64(m, h2 + 0x10u);
            int32_t  v20  = (int32_t)(int8_t)m_ld8(m, (uint32_t)(b2 + 0x1d6d42ull));
            c->x[0] = (uint64_t)(x29_32 - 0xa0u);
            t42_call(c, 0x01ee93d0ull, 0x01d26c68ull);

            x8_val = (uint64_t)(uint32_t)v20;
            x9_val = (uint64_t)(uint32_t)v22;
        }

        uint64_t x8_off  = x8_val * 0x9f8ull;
        uint64_t x9_off  = x9_val * 0x9f8ull;
        uint64_t x21_off = (uint64_t)m_ld32(m, 0x0458a8d4u) * 0x9f8ull;
        m_st32(m, sp32 + 0x34u, 0u);
        m_st64(m, sp32 + 0x38u, x8_off);
        m_st32(m, x29_32 - 0x78u, 0u);
        m_st64(m, sp32 + 0x20u, m_ld64(m, 0x042d95e8u) + 0x10ull);
        m_st64(m, sp32 + 0x28u, x9_off);
        m_st64(m, sp32 + 0x10u, m_ld64(m, 0x042d2640u) + 0x10ull);
        m_st64(m, sp32 + 0x18u, m_ld64(m, 0x042d0668u) + 0x10ull);
        uint64_t x25_vt     = m_ld64(m, 0x042d8f20u) + 0x10ull;
        uint32_t w20_inited = 0u;

        for (uint32_t v = 0u; v < 10u; v++) {
            uint64_t x26    = (uint64_t)v * 0x9f8ull;
            uint32_t x28_32 = s19 + (uint32_t)x26;
            if (m_ld8(m, x28_32 + 0x9edu) == 0u) continue;
            if (x21_off == x26) continue;
            if (m_ld8(m, x28_32 + 0x4e1u) == 0u) continue;
            if ((m_ld32(m, x28_32 + 0x4e8u) - 2u) < 3u) continue;

            c->x[0] = (uint64_t)v;
            c->x[1] = (uint64_t)(x29_32 - 0x60u);
            t42_call(c, 0x01ef2620ull, 0x01d26dc8ull);
            uint64_t x23_d = c->x[0];
            if (x23_d == 0ull) continue;

            m_st32(m, x29_32 - 0x80u, v);
            m_st64(m, x29_32 - 0x88u, 0ull);
            m_st64(m, x29_32 - 0x90u, m_ld64(m, 0x042d8f18u));
            m_st64(m, x29_32 - 0xa0u, x25_vt);
            m_st64(m, x29_32 - 0x98u, (uint64_t)(x29_32 - 0x80u));
            c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3e18u));
            c->x[1] = (uint64_t)(x29_32 - 0xa0u);
            t42_call(c, 0x01c9d350ull, 0x01d26e00ull);
            m_st32(m, x29_32 - 0xa8u, (uint32_t)c->x[0]);

            c->x[0] = (uint64_t)(sp32 + 0xa8u);
            c->x[1] = (uint64_t)(x29_32 - 0xa8u);
            c->x[2] = 0ull;
            t42_call(c, 0x0103fa40ull, 0x01d26e14ull);

            uint64_t p_act = m_ld64(m, sp32 + 0xa8u);
            if (p_act != 0ull) {
                uint32_t g = m_ldp32(m, 0x042d2630u);
                if ((t42_ldarb(m, g) & 1u) == 0u) {
                    m_st64(m, sp32 + 8u, p_act);
                    c->x[0] = (uint64_t)g;
                    t42_call(c, 0x0320e3e0ull, 0x01d26d5cull);
                    uint32_t ok = (uint32_t)c->x[0];
                    p_act = m_ld64(m, sp32 + 8u);
                    if (ok != 0u) {
                        m_st64(m, m_ldp32(m, 0x042d2638u), m_ld64(m, sp32 + 0x10u));
                        c->x[0] = (uint64_t)g;
                        t42_call(c, 0x0320e3f0ull, 0x01d26d84ull);
                        p_act = m_ld64(m, sp32 + 8u);
                    }
                }
                uint64_t v20 = m_ld64(m, m_ldp32(m, (uint32_t)p_act) + 0x20u);
                c->x[0] = p_act;
                c->x[1] = m_ld64(m, 0x042d2638u);
                t42_call(c, v20, 0x01d26e40ull);
                if ((c->x[0] & 1ull) == 0ull) {
                    m_st8(m, sp32 + 0xb1u, 0u);
                }
            }

            uint64_t p_chk = m_ld64(m, sp32 + 0xa8u);
            if (p_chk != 0ull && m_ld8(m, sp32 + 0xb0u) != 0u &&
                m_ld8(m, sp32 + 0xb1u) != 0u && m_ld32(m, (uint32_t)p_chk + 0x5f0u) == 0u) {
                c->x[0] = (uint64_t)(sp32 + 0x90u);
                c->x[1] = x23_d;
                c->x[2] = 1ull;
                t42_call(c, 0x01ee9350ull, 0x01d26e78ull);
                m_st64(m, sp32 + 0x90u, m_ld64(m, sp32 + 0x20u));

                uint32_t w23_fl = 0u;
                if (m_ld64(m, sp32 + 0x28u) == x26 && m_ld64(m, sp32 + 0x38u) != x26) {
                    uint32_t h   = m_ldp32(m, sp32 + 0x98u);
                    uint64_t buf = m_ld64(m, h + 8u) + m_ld64(m, h + 0x10u);
                    m_st64(m, sp32 + 0x80u, m_ld64(m, 0x042d0668u) + 0x10ull);
                    m_st64(m, sp32 + 0x88u, 0x0392a9d0ull);
                    c->x[0] = buf;
                    c->x[1] = (uint64_t)(sp32 + 0x80u);
                    t42_call(c, 0x01f486c0ull, 0x01d26f28ull);
                    w23_fl = ((uint32_t)c->x[0] == 0u) ? 1u : 0u;
                } else if (m_ld64(m, sp32 + 0x38u) == x26) {
                    uint32_t h   = m_ldp32(m, sp32 + 0x98u);
                    uint64_t buf = m_ld64(m, h + 8u) + m_ld64(m, h + 0x10u);
                    m_st64(m, sp32 + 0x80u, m_ld64(m, sp32 + 0x18u));
                    m_st64(m, sp32 + 0x88u, 0x0392a9d0ull);
                    c->x[0] = buf;
                    c->x[1] = (uint64_t)(sp32 + 0x80u);
                    t42_call(c, 0x01f486c0ull, 0x01d26ef8ull);
                    if ((uint32_t)c->x[0] != 0u) {
                        uint32_t h2   = m_ldp32(m, sp32 + 0x98u);
                        uint64_t buf2 = m_ld64(m, h2 + 8u) + m_ld64(m, h2 + 0x10u);
                        m_st64(m, sp32 + 0x70u, m_ld64(m, 0x042d0668u) + 0x10ull);
                        m_st64(m, sp32 + 0x78u, 0x0392a9e0ull);
                        c->x[0] = buf2;
                        c->x[1] = (uint64_t)(sp32 + 0x70u);
                        t42_call(c, 0x01f486c0ull, 0x01d26f28ull);
                        w23_fl = ((uint32_t)c->x[0] == 0u) ? 1u : 0u;
                    }
                }

                c->x[0] = (uint64_t)v;
                c->x[1] = (uint64_t)(x29_32 - 0x60u);
                t42_call(c, 0x01d34c20ull, 0x01d26f44ull);
                uint32_t score = (uint32_t)c->x[0] & 0xffffu;

                int eligible   = 0;
                int check_7070 = 0;
                if (score <= 0x27u) {
                    if ((w23_fl & 1u) != 0u) {
                        eligible = 1;
                    } else {
                        uint64_t vt = m_ld64(m, 0x042d0668u) + 0x10ull;
                        if (t42_d26b70_check_flag(c, s19, (uint32_t)x26, x28_32, sp32 + 0x80u, vt, 0x0393b023ull, 0x01d26f74ull) ||
                            t42_d26b70_check_flag(c, s19, (uint32_t)x26, x28_32, sp32 + 0x70u, vt, 0x0397bed2ull, 0x01d26fa4ull) ||
                            t42_d26b70_check_flag(c, s19, (uint32_t)x26, x28_32, sp32 + 0x60u, m_ld64(m, 0x042d0668u) + 0x10ull, 0x03965813ull, 0x01d26fe0ull) ||
                            t42_d26b70_check_flag(c, s19, (uint32_t)x26, x28_32, sp32 + 0x50u, m_ld64(m, 0x042d0668u) + 0x10ull, 0x0394c3a9ull, 0x01d27010ull) ||
                            t42_d26b70_check_flag(c, s19, (uint32_t)x26, x28_32, sp32 + 0x40u, m_ld64(m, 0x042d0668u) + 0x10ull, 0x03992e57ull, 0x01d2704cull)) {
                            check_7070 = 1;
                        }
                    }
                } else {
                    if ((w23_fl & 1u) != 0u) {
                        eligible = 1;
                    } else {
                        check_7070 = 1;
                    }
                }

                if (check_7070) {
                    uint64_t vt = m_ld64(m, 0x042d0668u) + 0x10ull;
                    if (t42_d26b70_check_flag(c, s19, (uint32_t)x26, x28_32, sp32 + 0x80u, vt, 0x03965813ull, 0x01d27090ull) ||
                        t42_d26b70_check_flag(c, s19, (uint32_t)x26, x28_32, sp32 + 0x70u, vt, 0x0393b023ull, 0x01d270c0ull) ||
                        !t42_d26b70_check_flag(c, s19, (uint32_t)x26, x28_32, sp32 + 0x60u, m_ld64(m, 0x042d0668u) + 0x10ull, 0x0397bed2ull, 0x01d270fcull)) {
                        eligible = 1;
                    } else {
                        m_st64(m, sp32 + 0x80u, m_ld64(m, 0x042d0668u) + 0x10ull);
                        m_st64(m, sp32 + 0x88u, 0x0396f5e1ull);
                        c->x[0] = (uint64_t)(x29_32 - 0x60u);
                        c->x[1] = (uint64_t)(sp32 + 0x80u);
                        t42_call(c, 0x01f4a810ull, 0x01d27148ull);
                        if ((uint64_t)(uint32_t)c->x[0] != (uint64_t)(v + 1u)) {
                            eligible = 1;
                        } else {
                            c->x[0] = x19;
                            c->x[1] = (uint64_t)(x29_32 - 0x60u);
                            c->x[2] = (uint64_t)v;
                            t42_call(c, 0x01d268b0ull, 0x01d27160ull);
                            if ((c->x[0] & 1ull) == 0ull) eligible = 1;
                        }
                    }
                }

                if (eligible) {
                    if ((w20_inited & 1u) == 0u) {
                        m_st32(m, x29_32 - 0x78u, 0xffffffffu);
                        c->x[0] = (uint64_t)(x29_32 - 0x78u);
                        c->x[1] = 0ull;
                        t42_call(c, 0x01d3d430ull, 0x01d2717cull);
                    }
                    uint32_t mask = m_ld32(m, x29_32 - 0x78u);
                    w20_inited = 1u;
                    if ((mask & (1u << v)) != 0u) {
                        uint32_t n_cand = m_ld32(m, sp32 + 0x34u) + 1u;
                        c->x[0] = (uint64_t)(x29_32 - 0x70u);
                        t42_call_hle(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x01d271a0ull);
                        uint32_t r = (uint32_t)(((uint64_t)(uint32_t)c->x[0] * (uint64_t)n_cand) >> 32);
                        m_st32(m, sp32 + 0x34u, n_cand);
                        if (r == 0u) {
                            m_st32(m, x24_32, v);
                        }
                    }
                }

                c->x[0] = (uint64_t)(sp32 + 0x90u);
                t42_call(c, 0x01ee93d0ull, 0x01d271c0ull);
            }
            // 0x0103fcc0 is a verified 1-insn `ret` no-op -> skipped!
        }

        int32_t chosen = (int32_t)m_ld32(m, x24_32);
        if ((uint32_t)chosen < 10u) {
            uint32_t s_a = s19 + (uint32_t)(chosen * 0x9f8);
            m_st8(m, s_a + 0x4c8u, 0x20u);
            int32_t chosen2 = (int32_t)m_ld32(m, x24_32);
            uint32_t s_b = ((uint32_t)chosen2 < 10u) ? (s19 + (uint32_t)(chosen2 * 0x9f8)) : s19;
            m_st8(m, s_b + 0x4e1u, 0u);
        }
    }

    // Post-loop decay across all 10 villagers (0x01d27208..0x01d272e4)
    uint64_t ss_vt = m_ld64(m, 0x042d0668u) + 0x10ull;
    for (uint32_t i = 0u; i < 10u; i++) {
        uint32_t base = s19 + i * 0x9f8u;
        if (m_ld32(m, x24_32) == i) continue;
        if (m_ld8(m, base + 0x9edu) == 0u) continue;
        if (m_ld8(m, base + 0x4e1u) == 0u) continue;

        m_st8(m, base + 0x4c8u, 0x20u);
        m_st8(m, base + 0x4e1u, 0u);
        m_st64(m, x29_32 - 0xa0u, ss_vt);
        m_st64(m, x29_32 - 0x98u, 0x0393b023ull);
        c->x[1] = (uint64_t)(x29_32 - 0xa0u);
        t42_call(c, 0x01d1c3e0ull, 0x01d27264ull);
        int32_t idx = (int32_t)(uint32_t)c->x[0];
        int has_flag = 0;
        if (idx >= 0) {
            uint32_t f_va = ((uint32_t)idx < 0x40u) ? (base + 0x748u + (uint32_t)idx) : (base + 0x748u);
            has_flag = (m_ld8(m, f_va) != 0u);
        }
        if (has_flag) {
            uint32_t v   = m_ld8(m, base + 0x4c8u);
            int32_t  sub = (int32_t)(v - (v >> 2));
            if (sub < 0) {
                m_st8(m, base + 0x4c8u, 0u);
                m_st8(m, base + 0x4e1u, 0u);
            } else {
                uint8_t nv = (sub < 0x1f) ? (uint8_t)sub : 0x1fu;
                uint8_t nf = (sub > 0x1f) ? 1u : 0u;
                m_st8(m, base + 0x4c8u, nv);
                m_st8(m, base + 0x4e1u, nf);
            }
        } else {
            uint32_t v  = m_ld8(m, base + 0x4c8u);
            uint8_t  nf = (v > 0x3fu) ? 1u : 0u;
            uint8_t  nv = (v > 0x3fu) ? 0x1fu : (uint8_t)(v >> 1);
            m_st8(m, base + 0x4c8u, nv);
            m_st8(m, base + 0x4e1u, nf);
        }
        m_st32(m, base + 0x4ccu, 0u);
    }

    c->sp = saved_sp;
}

// 81. 0x01d23660 (110i): Step 16d villager tick loop
ACNH_HOT void hle_game_01d23660(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x20 = c->x[0];
    uint32_t s20 = (uint32_t)x20;
    uint32_t w19 = (uint32_t)c->x[1];
    uint32_t w22 = (uint32_t)c->x[2];
    uint32_t w21 = (uint32_t)c->x[3];

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    if ((w21 & 1u) == 0u) {
        t42_call_hle(c, hle_game_01ee9640, 0x01ee9640ull, 0x01d23688ull);
        if ((c->x[0] & 1ull) == 0ull) { c->sp = saved_sp; return; }
        t42_call(c, 0x01d46320ull, 0x01d23690ull);
        if ((c->x[0] & 1ull) != 0ull) { c->sp = saved_sp; return; }
    }

    uint64_t mgr = m_ld64(m, m_ldp32(m, 0x042d0df0u));
    if (mgr != 0ull) {
        c->x[0] = mgr;
        t42_call(c, 0x01bc7ee0ull, 0x01d236a8ull);
    }

    uint32_t a2 = w19 & 1u;
    uint32_t a3 = (w22 & w21) & 1u;
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q6: During !ev roam (normal 0/0/0 per-frame tick), stagger the 10-villager
    // ambient chat/relationship loop (0x01d1fd00 taking SaveMgr rwlock!) to 2 villagers/frame
    // ((i % 5) == (frame % 5) = 6 Hz per villager), with instant 30 Hz when ev=1 or forced!
    static uint32_t s_d23660_frame    = 0u;
    static uint32_t s_d23660_last_s20 = 0u;
    if (s20 != s_d23660_last_s20) {
        s_d23660_last_s20 = s20;
        s_d23660_frame    = 0u;
    }
    const uint32_t stagger_phase = s_d23660_frame % 5u;
    const int do_stagger = ((w19 & 1u) == 0u) && ((w21 & 1u) == 0u) &&
                           (s_d23660_frame >= 10u) &&
                           (!t42_ev_active(m) ||
                            ((acnh_perf_fast_flags() & ACNH_PF_OUTDOOR_DLG_EV) != 0u));
    s_d23660_frame++;
#endif
    for (uint32_t i = 0u; i < 10u; i++) {
#ifndef GAME_HOT_HLE_STANDALONE
        if (do_stagger && (i % 5u) != stagger_phase) {
            continue;
        }
#endif
        if (m_ld8(m, s20 + 0x9edu + i * 0x9f8u) != 0u) {
            c->x[0] = x20;
            c->x[1] = (uint64_t)i;
            c->x[2] = (uint64_t)a2;
            c->x[3] = (uint64_t)a3;
            t42_call(c, 0x01d1fd00ull, 0x01d236c8ull + (uint64_t)i * 0x20ull);
        }
    }

    c->sp = saved_sp;
    if ((w19 & 1u) != 0u) {
        c->x[0] = 0x04584520ull;
        c->x[1] = 0ull;
        c->x[2] = 0ull;
        t42_tailcall(c, 0x01d23820ull);
    }
}

// 82. 0x01bdb290 (82i): Step 16d event/npc scheduler check
ACNH_HOT void hle_game_01bdb290(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t s19 = (uint32_t)x19;

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q6: Hoist the internal 30-frame (1 Hz) counter [s19+0x368] < 0x1e increment+early-out
    // during !ev roam (skipping 0x01bc8740 + 5x 0x01fe8ab0 + 0x01ee9640 on 30 of 31 frames!).
    // When cnt reaches 0x1e, falls through to run ALL original preconditions before resetting cnt.
    if (!t42_ev_active(m) || ((acnh_perf_fast_flags() & ACNH_PF_OUTDOOR_DLG_EV) != 0u)) {
        int32_t cnt = (int32_t)m_ld32(m, s19 + 0x368u);
        if (cnt < 0x1e) {
            m_st32(m, s19 + 0x368u, (uint32_t)(cnt + 1));
            return;
        }
    }
#endif

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x50ull);
    c->sp             = (uint64_t)sp32;
    uint32_t x20_slot = m_ldp32(m, 0x042d0df0u);

    c->x[0] = m_ld64(m, x20_slot);
    t42_call(c, 0x01bc8740ull, 0x01bdb2b4ull);
    if ((c->x[0] & 1ull) == 0ull) goto out_bdb290;

    static const uint32_t k_flags[5] = { 5u, 0x11u, 0x15u, 0x14u, 0x17u };
    static const uint32_t k_offs[5]  = { 0x28u, 0x20u, 0x18u, 0x10u, 0x08u };
    static const uint64_t k_lrs[5]   = {
        0x01bdb2c8ull, 0x01bdb2dcull, 0x01bdb2f0ull, 0x01bdb304ull, 0x01bdb318ull
    };
    for (uint32_t i = 0u; i < 5u; i++) {
        m_st32(m, sp32 + k_offs[i], k_flags[i]);
        c->x[0] = (uint64_t)(sp32 + k_offs[i]);
        t42_call_hle(c, hle_game_01fe8ab0, 0x01fe8ab0ull, k_lrs[i]);
        if ((c->x[0] & 1ull) != 0ull) goto out_bdb290;
    }

    t42_call_hle(c, hle_game_01ee9640, 0x01ee9640ull, 0x01bdb320ull);
    if ((c->x[0] & 1ull) == 0ull) goto out_bdb290;

    {
        int32_t cnt = (int32_t)m_ld32(m, s19 + 0x368u);
        if (cnt < 0x1e) {
            m_st32(m, s19 + 0x368u, (uint32_t)(cnt + 1));
            goto out_bdb290;
        }
    }
    m_st32(m, s19 + 0x368u, 0u);
    m_st32(m, sp32 + 0x28u, 0x0eu);
    c->x[0] = (uint64_t)(sp32 + 0x28u);
    t42_call_hle(c, hle_game_01fe8ab0, 0x01fe8ab0ull, 0x01bdb344ull);
    if ((c->x[0] & 1ull) != 0ull) goto out_bdb290;

    c->x[0] = m_ld64(m, x20_slot);
    t42_call(c, 0x01bc82d0ull, 0x01bdb350ull);
    if ((uint32_t)c->x[0] <= 1u) {
        uint32_t st = m_ld32(m, s19 + 0x20cu);
        if ((st - 1u) < 2u) {
            c->x[0] = x19;
            t42_call(c, 0x01be2ab0ull, 0x01bdb370ull);
            if ((c->x[0] & 1ull) != 0ull) {
                m_st32(m, sp32 + 0x28u, 2u);
                c->x[0] = x19;
                c->x[1] = (uint64_t)(sp32 + 0x28u);
                t42_call(c, 0x01be2ec0ull, 0x01bdb388ull);
            } else {
                c->x[0] = x19;
                t42_call(c, 0x01be3450ull, 0x01bdb3c0ull);
            }
        } else if (st == 0u) {
            c->x[0] = x19;
            c->x[1] = 0ull;
            t42_call(c, 0x01be09d0ull, 0x01bdb3b4ull);
        }
    }

    c->x[0] = x19;
    t42_call(c, 0x01bdb3e0ull, 0x01bdb3c8ull);

out_bdb290:
    c->sp = saved_sp;
}

// 83. 0x01cc2ae0 (78i): Step 16d tail-callee (dirty bitset 0..80 flush; fast 3-word zero check!)
ACNH_HOT void hle_game_01cc2ae0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t s19 = (uint32_t)x19;

    if ((m_ld32(m, s19 + 0x138cu) | m_ld32(m, s19 + 0x1390u) | m_ld32(m, s19 + 0x1394u)) == 0u) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x90ull);
    c->sp             = (uint64_t)sp32;
    uint64_t ss_vt    = m_ld64(m, 0x042d0668u) + 0x10ull;

    for (uint32_t i = 0u; i < 0x51u; i++) {
        uint32_t w_va = s19 + 0x138cu + ((i >> 5) << 2);
        uint32_t bits = m_ld32(m, w_va);
        uint32_t mask = 1u << (i & 31u);
        if ((bits & mask) == 0u) continue;

        uint32_t e21 = s19 + i * 0x14u;
        if ((m_ld8(m, e21 + 7u) & 0x30u) != 0x20u) continue;

        uint32_t e22 = s19 + i * 0x28u;
        if (m_ld8(m, e22 + 0x684u) != 0u) continue;

        m_st32(m, w_va, bits & ~mask);
        m_st64(m, sp32 + 0x18u, ss_vt);
        m_st64(m, sp32 + 0x20u, 0x03955662ull);
        m_st64(m, sp32 + 0x08u, ss_vt);
        m_st64(m, sp32 + 0x10u, 0x0395a32dull);

        c->x[0] = (uint64_t)(sp32 + 0x28u);
        c->x[1] = m_ld64(m, e22 + 0x688u);
        c->x[2] = (uint64_t)(sp32 + 0x18u);
        c->x[3] = (uint64_t)(sp32 + 0x08u);
        c->x[4] = 1ull;
        t42_call(c, 0x032009a0ull, 0x01cc2bb4ull);

        uint32_t dst = e22 + 0x670u;
        c->x[0] = (uint64_t)dst;
        c->x[1] = (uint64_t)e21;
        c->x[2] = 0x14ull;
        t42_call(c, 0x0320e5b0ull, 0x01cc2bc8ull);
        if ((uint32_t)c->x[0] != 0u) {
            memcpy(m + dst, m + e21, 0x14u);
        }
        c->x[0] = (uint64_t)(sp32 + 0x28u);
        t42_call(c, 0x032009b0ull, 0x01cc2be4ull);
    }

    c->sp = saved_sp;
}

// --- Step 14/15/17 callees ---

// 84. 0x010f69a0 (1i `ret`): no-op leaf
ACNH_HOT void hle_game_010f69a0(Cpu *c) {
    (void)c;
}

// 85. 0x011f3d40 (227i): Step 14 MainScene::vfn_98 callee (cocktail sort + list prune)
ACNH_HOT void hle_game_011f3d40(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t s19 = (uint32_t)x19;

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x40ull);
    c->sp             = (uint64_t)sp32;

    t42_call(c, 0x011f96f0ull, 0x011f3d5cull);
    uint32_t st = (uint32_t)c->x[0] & 0xffu;
    if (st == 1u) {
        c->x[0] = x19;
        t42_call(c, 0x011f2640ull, 0x011f3d78ull);
        if ((c->x[0] & 1ull) != 0ull) {
            t42_call(c, 0x011f9730ull, 0x011f3d80ull);
        }
    } else if (st == 3u) {
        c->x[0] = x19;
        t42_call(c, 0x011f2df0ull, 0x011f3d98ull);
        if ((c->x[0] & 1ull) != 0ull) {
            t42_call(c, 0x011f9710ull, 0x011f3da0ull);
        }
    }

    // Exact stable cocktail-shaker sort on [x19+0x418][0..n-1] by u8 [elem+0x18]
    int32_t n = (int32_t)m_ld32(m, s19 + 0x410u);
    if (n >= 2) {
        uint32_t arr = m_ldp32(m, s19 + 0x418u);
        int32_t lo = 0;
        int32_t hi = n - 1;
        while (lo < hi) {
            int32_t last_hi = lo;
            for (int32_t i = lo; i < hi; i++) {
                uint64_t a = m_ld64(m, arr + ((uint32_t)i << 3));
                uint64_t b = m_ld64(m, arr + (((uint32_t)i + 1u) << 3));
                if (m_ld8(m, (uint32_t)a + 0x18u) > m_ld8(m, (uint32_t)b + 0x18u)) {
                    m_st64(m, arr + ((uint32_t)i << 3), b);
                    m_st64(m, arr + (((uint32_t)i + 1u) << 3), a);
                    last_hi = i;
                }
            }
            hi = last_hi;
            if (hi <= lo) break;
            int32_t last_lo = hi;
            for (int32_t i = hi; i > lo; i--) {
                uint64_t b = m_ld64(m, arr + ((uint32_t)i << 3));
                uint64_t a = m_ld64(m, arr + (((uint32_t)i - 1u) << 3));
                if (m_ld8(m, (uint32_t)b + 0x18u) < m_ld8(m, (uint32_t)a + 0x18u)) {
                    m_st64(m, arr + (((uint32_t)i - 1u) << 3), b);
                    m_st64(m, arr + ((uint32_t)i << 3), a);
                    last_lo = i;
                }
            }
            lo = last_lo;
        }
    }

    c->x[0] = x19; t42_call(c, 0x011f2f30ull, 0x011f3f8cull);
    c->x[0] = x19; t42_call(c, 0x011f31b0ull, 0x011f3f94ull);

    if ((m_ld8(m, s19 + 0x780u) & 0x20u) != 0u) {
        c->x[8] = (uint64_t)(sp32 + 8u);
        t42_call(c, 0x01e712f0ull, 0x011f3fa4ull);
        c->x[0] = (uint64_t)(sp32 + 8u); c->x[1] = 0ull;
        t42_call(c, 0x01e887f0ull, 0x011f3fb0ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)(sp32 + 8u); c->x[1] = 0ull;
            t42_call(c, 0x01e88990ull, 0x011f3fc0ull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = x19;
                c->x[1] = (uint64_t)(sp32 + 8u);
                c->x[2] = ~0ull;
                c->x[3] = 0x10ull;
                t42_call(c, 0x011f1060ull, 0x011f3fd8ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    m_st8(m, s19 + 0x780u, (uint8_t)(m_ld8(m, s19 + 0x780u) & 0xdfu));
                }
            }
        }
    }

    c->x[0] = x19; t42_call(c, 0x011f3870ull, 0x011f3ff0ull);
    c->x[0] = x19; t42_call(c, 0x011f3b90ull, 0x011f3ff8ull);

    int32_t cnt = (int32_t)m_ld32(m, s19 + 0x410u);
    if (cnt >= 1) {
        uint64_t x20 = x19 + 0x410ull;
        for (int64_t idx = (int64_t)cnt - 1; idx >= 0; idx--) {
            uint32_t cur_n = m_ld32(m, s19 + 0x410u);
            uint64_t elem  = ((uint64_t)idx < (uint64_t)cur_n)
                                 ? m_ld64(m, m_ldp32(m, s19 + 0x418u) + (uint32_t)(idx << 3))
                                 : 0ull;
            if (m_ld32(m, (uint32_t)elem + 0x10u) != 8u) {
                uint64_t e2 = m_ld64(m, m_ldp32(m, s19 + 0x418u) + (uint32_t)(idx << 3));
                uint32_t st2 = m_ld32(m, (uint32_t)e2 + 0x10u);
                if (!(st2 == 2u && m_ld8(m, (uint32_t)e2 + 0x18u) == 3u)) {
                    m_st64(m, (uint32_t)e2 + 0x10u, 0x11ull); // exact `str x22, [x8, #0x10]`
                    c->x[0] = x20;
                    c->x[1] = (uint64_t)(uint32_t)idx;
                    c->x[2] = 1ull;
                    t42_call(c, 0x02968180ull, 0x011f4088ull);
                }
            }
        }
    }

    uint8_t b = m_ld8(m, 0x04397af4u);
    if (b > 0x0au) {
        m_st8(m, 0x04397af4u, 9u);
    } else if (b != 0u) {
        m_st8(m, 0x04397af4u, (uint8_t)(b - 1u));
    }

    t42_call(c, 0x011f96c0ull, 0x011f40b8ull);
    c->sp = saved_sp;
}

// 86. 0x015726b0 (26i): Step 15 callee (2D array tick; wired from t28 0x0156feb0!)
ACNH_HOT void hle_game_015726b0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t outer = m_ld32(m, self + 8u);
    if (outer == 0u) return;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;
    uint32_t arr = m_ldp32(m, self + 0x10u);
    for (uint32_t i = 0u; i < outer; i++) {
        uint32_t row = arr + (i << 4);
        uint32_t inner = m_ld32(m, row);
        if (inner != 0u) {
            uint64_t ptr = m_ld64(m, row + 8u);
            do {
                c->x[0] = ptr;
                t42_call_hle(c, hle_game_01573350, 0x01573350ull, 0x015726ecull);
                ptr += 0x4f0ull;
                inner--;
            } while (inner != 0u);
        }
    }
    c->sp = saved_sp;
}

// 87. 0x0147c1d0 (1i `ret`): no-op leaf
ACNH_HOT void hle_game_0147c1d0(Cpu *c) {
    (void)c;
}

// 88. 0x02089140 (1i tail -> 0x020d8590 -> add x0, #0xb0; inlined 16i 0x01544640 -> 0x02f06900)
ACNH_HOT void hle_game_02089140(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0] + 0xb0ull;
    uint32_t s19 = (uint32_t)x19;
    uint32_t w8  = m_ld32(m, s19 + 0x50u);
    if ((w8 & 0x80000000u) == 0u) {
        uint64_t saved_sp = c->sp;
        uint32_t sp32     = (uint32_t)(saved_sp - 0x20ull);
        c->sp             = (uint64_t)sp32;
        m_st32(m, sp32 + 0x0cu, w8);
        c->x[0] = x19 + 8ull;
        c->x[1] = (uint64_t)w8;
        t42_call_hle(c, hle_game_02f068d0, 0x02f068d0ull, 0x01544668ull);
        m_st32(m, s19 + 0x50u, 0xffffffffu);
        c->sp = saved_sp;
    }
    c->x[0] = x19 + 8ull;
    t42_tailcall_hle(c, hle_game_02f06900, 0x02f06900ull);
}

// 89. 0x02082c90 (14i): Step 17 tail-callee (wired from t28 0x021014c0!)
ACNH_HOT void hle_game_02082c90(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x20ull);
    c->sp             = (uint64_t)sp32;

    m_st32(m, sp32 + 8u, 3u);
    c->x[0] = (uint64_t)(sp32 + 8u);
    t42_call_hle(c, hle_game_01fe8ab0, 0x01fe8ab0ull, 0x02082cb0ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = x19 + 0x180ull;
        t42_call(c, 0x02080ee0ull, 0x02082cbcull);
    }
    c->sp = saved_sp;
}

// 90. 0x02082cd0 (22i): Step 17 sibling calc
ACNH_HOT void hle_game_02082cd0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t s19 = (uint32_t)x19;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    c->x[0] = x19 + 8ull;
    t42_call(c, 0x02082230ull, 0x02082cecull);

    c->x[0] = x19 + 0x180ull;
    t42_call(c, 0x02080e80ull, 0x02082cf4ull);

    uint32_t cnt = m_ld32(m, s19 + 0x3b8u);
    if (cnt != 0u) {
        uint64_t ptr = m_ld64(m, s19 + 0x3c0u);
        do {
            c->x[0] = ptr;
            t42_call(c, 0x02081c90ull, 0x02082d08ull);
            ptr += 0x10ull;
            cnt--;
        } while (cnt != 0u);
    }

    c->x[0] = x19 + 0x3c8ull;
    c->sp   = saved_sp;
    t42_tailcall(c, 0x02081e10ull);
}

// --- Bonus pure list micro-leaves (called across Sections C, D, E & entire engine) ---

// 91. 0x02967c40 (6i, pure leaf): sead::ListNode::insertBack
ACNH_HOT void hle_game_02967c40(Cpu *c) {
    uint8_t *m  = c->mem;
    uint64_t x0 = c->x[0];
    uint64_t x1 = c->x[1];
    uint64_t x8 = m_ld64(m, (uint32_t)x0);
    m_st64(m, (uint32_t)x0, x1);
    m_st64(m, (uint32_t)x1, x8);
    m_st64(m, (uint32_t)x1 + 8u, x0);
    if (x8 != 0ull) {
        m_st64(m, (uint32_t)x8 + 8u, x1);
    }
}

// 92. 0x02967c60 (10i, pure leaf): sead::ListNode::erase
ACNH_HOT void hle_game_02967c60(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint64_t prv = m_ld64(m, x0);
    if (prv != 0ull) {
        m_st64(m, (uint32_t)prv + 8u, m_ld64(m, x0 + 8u));
    }
    uint64_t nxt = m_ld64(m, x0 + 8u);
    if (nxt != 0ull) {
        m_st64(m, (uint32_t)nxt, m_ld64(m, x0));
    }
    m_st64(m, x0, 0ull);
    m_st64(m, x0 + 8u, 0ull);
}

// ============================================================================
// Section F — Wave J (J1-C.2): Non-AMC Cold Callees
//   - 0x01662e90 (WaterDepth sampler/target setup, 324i)
//   - Window A #16e cold callees (7 PCs: 01af3200, 01b02870, 01b2fa00, 01af8650,
//     01b2a650, 01b2bd60, 01b2b400)
//   - Window B cold callees (2 registered: 01573350, 01575070 + 1 exported-only
//     s_orig: 01573380, wrapped by acnh_perf_hooks.c:6858)
// ============================================================================

// 93. 0x01662e90 (324i): WaterDepth sampler/target setup + model filter pass
//     Inlines 0x029d7880, 0x02ae3d80, 0x0175e250; direct-calls hle_game_029a9960,
//     hle_game_029a6380, hle_game_02adea80, hle_game_02ae3d90; keeps 0x02a08280
//     via t42_call so loader.c MEM1 dynamic-texture scaling remains active!
ACNH_HOT void hle_game_01662e90(Cpu *c) {
    uint8_t *m    = c->mem;
    uint64_t x23_64 = c->x[0];
    uint32_t x23    = (uint32_t)x23_64;
    uint64_t x19    = c->x[1];
    uint64_t x2_in  = c->x[2];
    uint64_t x20_64 = c->x[3];
    uint32_t x20    = (uint32_t)x20_64;

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave O (Cut O3a) + Wave Q9 CUT R1-D5 + Wave Q14 Rank 8 + Wave T:
    //   - Rank 8 (Dry-Plaza no-water WaterDepth skip): Under dense outdoor Island gov >= 3 on
    //     main camera (x20 = gsys::ModelRenderView, view_idx == 0), when ((view + 0x401u) & 0x20u) == 0u
    //     (engine's own "water visible in frustum" flag used by 0x02b1eb10), early-return (0 draws!).
    //     Forces immediate 100% refresh on the very first frame any river/ocean/pond enters view!
    //   - Wave T: Restrict decimation STRICTLY to stationary frames (d2 < 0.15^2 && dl2 < 0.0001f):
    //     cadence-2 (15 Hz) at gov=2, cadence-3 (10 Hz) at gov>=3. Moving camera, first frame, and
    //     camera cuts ALWAYS run WaterDepth::setupAndDraw at full 30 Hz so newly entered river
    //     tiles never sample stale depth (eliminating transient dark rectangular river chunks).
    {
        static uint64_t s_wd_decim_tex  = 0ull;
        static uint32_t s_wd_decim_skip = 0u;
        static float    s_wd_last_cx    = 0.0f, s_wd_last_cy = 0.0f, s_wd_last_cz = 0.0f;
        static float    s_wd_last_lx    = 0.0f, s_wd_last_ly = 0.0f, s_wd_last_lz = 0.0f;
        uint32_t gov  = acnh_perf_cpu_gov_level();
        uint32_t pgov = acnh_perf_prop_gov_level();
        if (pgov > gov) gov = pgov;
        bool dense_island  = acnh_perf_dense_island_active();
        bool dense_outdoor = (gov >= 2u || dense_island);
        if ((dense_island || pgov >= 2u) && gov >= 3u &&
            t42_va_ok(x20_64, 0x430ull) &&
            m_ld8(m, x20 + 8u) == 0u &&
            (m_ld8(m, x20 + 0x401u) & 0x20u) == 0u) {
            // Dry-Plaza no-water fast skip; force 100% immediate refresh on first water frame!
            s_wd_decim_tex  = 0ull;
            s_wd_decim_skip = 2u;
            return;
        }
        uint64_t col_tex0 = m_ld64(m, x23 + 0x290u);
        uint32_t cam_va   = m_ldp32(m, x20 + 0x18u);
        bool     cam_ok   = (cam_va >= 0x03200000u);
        float    cx = 0.0f, cy = 0.0f, cz = 0.0f;
        float    lx = 0.0f, ly = 0.0f, lz = 0.0f;
        if (cam_ok) {
            float r00 = m_ldf32(m, cam_va + 0x00u), r01 = m_ldf32(m, cam_va + 0x04u),
                  r02 = m_ldf32(m, cam_va + 0x08u), t0  = m_ldf32(m, cam_va + 0x0cu);
            float r10 = m_ldf32(m, cam_va + 0x10u), r11 = m_ldf32(m, cam_va + 0x14u),
                  r12 = m_ldf32(m, cam_va + 0x18u), t1  = m_ldf32(m, cam_va + 0x1cu);
            float r20 = m_ldf32(m, cam_va + 0x20u), r21 = m_ldf32(m, cam_va + 0x24u),
                  r22 = m_ldf32(m, cam_va + 0x28u), t2  = m_ldf32(m, cam_va + 0x2cu);
            cx = -(r00 * t0) - (r10 * t1) - (r20 * t2);
            cy = -(t0 * r01) - (t1 * r11) - (t2 * r21);
            cz = -(t0 * r02) - (t1 * r12) - (t2 * r22);
            lx = r20; ly = r21; lz = r22;
        }
        bool cam_cd = acnh_perf_is_cam_cut_cooldown();
        if (dense_outdoor && cam_ok && col_tex0 != 0ull && col_tex0 == s_wd_decim_tex && !cam_cd) {
            float dx = cx - s_wd_last_cx, dy = cy - s_wd_last_cy, dz = cz - s_wd_last_cz;
            float dlx = lx - s_wd_last_lx, dly = ly - s_wd_last_ly, dlz = lz - s_wd_last_lz;
            float d2  = dx * dx + dy * dy + dz * dz;
            float dl2 = dlx * dlx + dly * dly + dlz * dlz;
            if (d2 < (0.15f * 0.15f) && dl2 < 0.0001f) {
                uint32_t max_skip = (gov >= 3u) ? 2u : 1u;
                if (s_wd_decim_skip < max_skip) {
                    s_wd_decim_skip++;
                    return;
                }
            }
        }
        s_wd_decim_tex  = (cam_ok && !cam_cd) ? col_tex0 : 0ull;
        s_wd_decim_skip = 0u;
        s_wd_last_cx = cx; s_wd_last_cy = cy; s_wd_last_cz = cz;
        s_wd_last_lx = lx; s_wd_last_ly = ly; s_wd_last_lz = lz;
    }
#endif

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x430ull);
    c->sp = (uint64_t)sp;
    m_st64(m, sp + 0x38u, x2_in);

    uint32_t x22_tex = m_ldp32(m, x23 + 0x290u);
    uint32_t w8 = (uint32_t)m_ld16(m, x22_tex + 0x30u);
    w8 = (w8 > 1u) ? w8 : 1u;
    float s8 = (float)w8;

    // Inlined 0x029d7880(x22_tex)
    uint32_t h0 = (m_ld16(m, x22_tex + 0x3au) == 3u) ? (uint32_t)m_ld16(m, x22_tex + 0x32u) : 1u;
    uint32_t h1 = (uint32_t)m_ld16(m, x22_tex + 0x32u);
    uint32_t wh = ((int32_t)h0 > (int32_t)h1) ? h0 : h1;
    float s9 = (float)wh;

    uint32_t w4 = t42_fcvtzu_u32(s8);
    uint32_t w5 = t42_fcvtzu_u32(s9);
    uint64_t x28 = m_ld64(m, 0x042d0668u) + 0x10ull;
    uint32_t x27 = m_ldp32(m, 0x042d1748u);
    uint64_t vt_d    = m_ld64(m, 0x042e70c8u) + 0x10ull;
    uint64_t p_d58   = (uint64_t)(sp + 0xf8u + 0x58u);
    uint64_t x21_vt  = m_ld64(m, 0x042e70d0u) + 0x10ull;
    uint64_t x25_c58 = (uint64_t)(sp + 0x1f0u + 0x58u);
    m_st64(m, sp + 0x20u, p_d58);
    m_st64(m, sp + 0x28u, vt_d);

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave O (Cut O3a): Exact Pass 1 zero-model check (dl_idx=1, mask=0x400u) + hoisted fx1a check!
    int wd_has_p1 = 0;
    {
        uint64_t x24_base = m_ld64(m, x20 + 0x3e8u);
        if (x24_base != 0ull) {
            uint32_t ent1 = (uint32_t)(x24_base + 0x40ull);
            if ((int32_t)m_ld32(m, ent1 + 0x3cu) >= 1 && (m_ld32(m, ent1 + 0x1cu) & 0x400u) != 0u) {
                wd_has_p1 = 1;
            }
        }
    }
    int wd_fx1a_active = 0;
    if ((m_ld8(m, x20 + 0x3c9u) & 3u) == 3u) {
        uint32_t db8 = m_ldp32(m, m_ldp32(m, 0x042e7db8u));
        if (db8 != 0u) {
            uint32_t fx9 = m_ldp32(m, db8 + 0x18u);
            int32_t  nc  = (fx9 != 0u) ? (int32_t)m_ld32(m, fx9 + 0x1b0u) : 0;
            if (nc >= 1) {
                uint32_t base  = m_ldp32(m, fx9 + 0x1b8u);
                uint32_t x8_vw = m_ldp32(m, x20 + 0x3e0u);
                int32_t  ng    = (int32_t)m_ld32(m, x8_vw + 0x108u);
                uint32_t garr  = x8_vw + 0x88u;
                const uint32_t bit1a = 1u << 0x1au;
                for (int32_t gi = 0; gi < ng && !wd_fx1a_active; gi++) {
                    int32_t  gidx = (int32_t)m_ld32(m, garr + ((uint32_t)gi << 2));
                    uint32_t p    = (uint32_t)((int64_t)base + ((int64_t)gidx << 2));
                    for (int32_t j = 0; j < nc; j++, p += 0x300u) {
                        if ((m_ld32(m, p) & bit1a) != 0u) {
                            wd_fx1a_active = 1;
                            break;
                        }
                    }
                }
                if (!wd_fx1a_active) {
                    uint32_t p2 = base + 0xfcu;
                    for (int32_t j = 0; j < nc; j++, p2 += 0x300u) {
                        if ((m_ld32(m, p2) & bit1a) != 0u) {
                            wd_fx1a_active = 1;
                            break;
                        }
                    }
                }
            }
        }
    }
    if (!wd_has_p1 && !wd_fx1a_active) {
        m_st64(m, sp + 0x30u, 0ull);
    } else
#endif
    {
        m_st64(m, sp + 0x1f0u, x28);
        m_st64(m, sp + 0x1f8u, 0x0394b66eull);
        m_st32(m, sp + 0x00u, 0u);
        m_st8(m, sp + 0x08u, 1u);
        m_st8(m, sp + 0x10u, 0u);

        // Must use t42_call for 0x02a08280 (loader.c MEM1 dynamic-texture scaling wrapper!)
        c->x[0] = m_ld64(m, m_ldp32(m, 0x042e70c0u));
        c->x[1] = x19;
        c->x[2] = (uint64_t)(sp + 0x1f0u);
        c->x[3] = 0x5aull;
        c->x[4] = (uint64_t)w4;
        c->x[5] = (uint64_t)w5;
        c->x[6] = 1ull;
        c->x[7] = 0ull;
        t42_call(c, 0x02a08280ull, 0x01662f48ull);
        uint64_t x21 = c->x[0];
        m_st64(m, sp + 0x30u, x21);

        c->x[0] = (uint64_t)(sp + 0x2e8u);
        t42_call(c, 0x029d01d0ull, 0x01662f54ull);

        c->x[0] = (uint64_t)(sp + 0x1f0u);
        c->x[1] = m_ld64(m, x23 + 0x290u);
        c->x[2] = 0ull;
        c->x[3] = 0ull;
        t42_call(c, 0x029d1060ull, 0x01662f68ull);

        c->x[0] = (uint64_t)(sp + 0xf8u);
        c->x[1] = x21;
        c->x[2] = 0ull;
        c->x[3] = 0ull;
        t42_call(c, 0x029d11f0ull, 0x01662f84ull);

        m_st64(m, sp + 0x348u, (uint64_t)(sp + 0xf8u));
        m_st64(m, sp + 0x308u, (uint64_t)(sp + 0x1f0u));
        uint32_t p318_1 = m_ldp32(m, x20 + 0x318u);
        m_st32(m, sp + 0x2f0u, m_ld32(m, p318_1 + 8u));
        m_st32(m, sp + 0x2f4u, m_ld32(m, p318_1 + 0xcu));
        m_st32(m, sp + 0x2f8u, m_ld32(m, x27));
        m_st32(m, sp + 0x2fcu, m_ld32(m, x27 + 4u));
        m_stf32(m, sp + 0x300u, s8);
        m_stf32(m, sp + 0x304u, s9);

        uint64_t x24_list = m_ld64(m, x20 + 0x3e8u) + 0x40ull;

        c->x[0] = (uint64_t)(sp + 0xd0u);
        c->x[1] = (uint64_t)(sp + 0x2e8u);
        t42_call(c, 0x029a9880ull, 0x01662fd0ull);

        c->x[0] = (uint64_t)(sp + 0x2e8u);
        c->x[1] = x19;
        t42_call(c, 0x029a6140ull, 0x01662fdcull);

        m_st64(m, sp + 0x350u, 0ull);
        m_st64(m, sp + 0x358u, 0ull);
        c->x[0] = (uint64_t)(sp + 0x58u);
        c->x[1] = (uint64_t)(sp + 0x2e8u);
        t42_call(c, 0x029a9880ull, 0x01662fecull);

        t42_v_setf32_zero_hi(c, 0u, 1.0f);
        c->x[0] = (uint64_t)(sp + 0x2e8u);
        c->x[1] = x19;
        c->x[2] = 0ull;
        c->x[3] = 2ull;
        c->x[4] = (uint64_t)(sp + 0x350u);
        c->x[5] = 0ull;
        c->x[6] = (uint64_t)(sp + 0x58u);
        c->x[7] = 1ull;
        t42_call(c, 0x029d0c00ull, 0x01663014ull);

#ifndef GAME_HOT_HLE_STANDALONE
        if (wd_has_p1)
#endif
        {
            c->x[0] = (uint64_t)(sp + 0xd0u);
            c->x[1] = x19;
            c->x[2] = (uint64_t)(sp + 0x2e8u);
            t42_call_hle(c, hle_game_029a9960, 0x029a9960ull, 0x01663024ull);

            c->x[0] = (uint64_t)(sp + 0x58u);
            t42_call(c, 0x029a62e0ull, 0x0166302cull);

            m_st16(m, sp + 0x58u, 0x101u);
            m_st32(m, sp + 0x5cu, m_ld32(m, sp + 0x5cu) & 0xfffffffeu);
            m_st32(m, sp + 0x74u, m_ld32(m, sp + 0x74u) & 0xfffffff0u);
            c->x[0] = (uint64_t)(sp + 0x58u);
            c->x[1] = x19;
            t42_call_hle(c, hle_game_029a6380, 0x029a6380ull, 0x01663058ull);

            m_st64(m, sp + 0x48u, x28);
            m_st64(m, sp + 0x50u, 0x039a64b1ull);
            m_st32(m, sp + 0x40u, 0x400u);
            m_st32(m, sp + 0x00u, 0xffffu);
            c->x[0] = (uint64_t)(sp + 0x350u);
            c->x[1] = (uint64_t)(sp + 0x48u);
            c->x[2] = x24_list;
            c->x[3] = (uint64_t)(sp + 0x40u);
            c->x[4] = 0ull;
            c->x[5] = 2ull;
            c->x[6] = 0ull;
            c->x[7] = 0x10000ull;
            t42_call(c, 0x02adcf00ull, 0x01663098ull);

            c->x[0] = x20_64;
            c->x[1] = x19;
            c->x[2] = (uint64_t)(sp + 0x350u);
            t42_call_hle(c, hle_game_02adea80, 0x02adea80ull, 0x016630a8ull);
        }

        m_st64(m, sp + 0xf8u, vt_d);
        c->x[0] = p_d58;
        t42_call(c, 0x029cc130ull, 0x016630c4ull);

        m_st64(m, sp + 0x1f0u, x21_vt);
        c->x[0] = x25_c58;
        t42_call(c, 0x029cc130ull, 0x016630e4ull);

        c->x[0] = (uint64_t)(sp + 0x2e8u);
        t42_call(c, 0x029d0250ull, 0x016630ecull);
    }

    // ---- Pass 2: WaterDepth masked model pass ----
    uint32_t p318;
    uint64_t x26_mgr = m_ld64(m, m_ldp32(m, 0x042d0780u));
    c->x[0] = x23_64;
    t42_call(c, 0x0176bf10ull, 0x01663100ull);
    c->x[1] = (uint64_t)(uint32_t)c->x[0];
    c->x[0] = x26_mgr;
    t42_call(c, 0x01795aa0ull, 0x0166310cull);
    uint64_t x26_tex = m_ld64(m, (uint32_t)c->x[0] + 0x7e0u);

    c->x[0] = (uint64_t)(sp + 0x2e8u);
    t42_call(c, 0x029d01d0ull, 0x01663118ull);

    c->x[0] = (uint64_t)(sp + 0x1f0u);
    c->x[1] = m_ld64(m, x23 + 0x290u);
    c->x[2] = 0ull;
    c->x[3] = 0ull;
    t42_call(c, 0x029d1060ull, 0x0166312cull);

    c->x[0] = (uint64_t)(sp + 0xf8u);
    c->x[1] = x26_tex;
    c->x[2] = 0ull;
    c->x[3] = 0ull;
    t42_call(c, 0x029d11f0ull, 0x01663140ull);

    m_st64(m, sp + 0x348u, (uint64_t)(sp + 0xf8u));
    m_st64(m, sp + 0x308u, (uint64_t)(sp + 0x1f0u));
    p318 = m_ldp32(m, x20 + 0x318u);
    m_st32(m, sp + 0x2f0u, m_ld32(m, p318 + 8u));
    m_st32(m, sp + 0x2f4u, m_ld32(m, p318 + 0xcu));
    m_st32(m, sp + 0x2f8u, m_ld32(m, x27));
    m_st32(m, sp + 0x2fcu, m_ld32(m, x27 + 4u));
    m_stf32(m, sp + 0x300u, s8);
    m_stf32(m, sp + 0x304u, s9);

    // Inlined 0x02ae3d80(x23->0x378)
    uint32_t dl0 = m_ldp32(m, x23 + 0x378u);
    m_st32(m, dl0 + 0x3cu, 0u);
    m_st64(m, dl0 + 0x1cu, 0ull);

    uint32_t src_dl = m_ldp32(m, x20 + 0x3e8u);
    int32_t  m_cnt  = (int32_t)m_ld32(m, src_dl + 0x3cu);
    if (m_cnt >= 1) {
        for (uint32_t i = 0u; i < (uint32_t)m_cnt; i++) {
            uint32_t arr = m_ldp32(m, src_dl + 0x28u);
            uint64_t item64 = m_ld64(m, arr + (i << 3));
            uint32_t item = (uint32_t)item64;
            uint32_t hdr = m_ldp32(m, item);
            uint64_t p8 = m_ld64(m, hdr + 8u);
            // Inlined 0x0175e250(p8)
            uint64_t info = (p8 != 0ull) ? m_ld64(m, (uint32_t)p8 + 0x70u) : 0ull;
            if (info != 0ull) {
                uint32_t hdr2 = m_ldp32(m, item);
                uint32_t idx16 = (uint32_t)m_ld16(m, hdr2 + 0x16u);
                uint32_t fl_arr = m_ldp32(m, (uint32_t)info + 0x10u);
                if ((m_ld32(m, fl_arr + (idx16 << 2)) & (1u << 14)) != 0u) {
                    uint32_t dst_dl = m_ldp32(m, x23 + 0x378u);
                    uint32_t dst_arr = m_ldp32(m, dst_dl + 0x30u);
                    uint32_t old_n = t42_excl_inc32(c, dst_dl + 0x3cu);
                    int64_t  off_s = (int64_t)(int32_t)old_n << 3;
                    m_st64(m, (uint32_t)((int64_t)dst_arr + off_s), item64);
                }
            }
        }
    }

    c->x[0] = m_ld64(m, x23 + 0x378u);
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave M (M3.5): Safe WaterDepth Pass 2 skip when masked-model count == 0!
    // Always preserves 0x02a08b80(x22_tmp) free, all 3 stack destructors, and first-empty-frame
    // + cadence-16 color clear to {0,0,0,0} on x23->0x290.
    {
        uint32_t wd_cnt = m_ld32(m, (uint32_t)c->x[0] + 0x3cu);
        int fx1a_active = wd_fx1a_active;

        static uint64_t s_wd_clean_tex    = 0ull;
        static uint32_t s_wd_clean_frames = 0u;
        uint64_t x22_tmp = m_ld64(m, sp + 0x30u);

        if (wd_cnt == 0u && !fx1a_active) {
            uint64_t col_tex = m_ld64(m, x23 + 0x290u);
            if (col_tex != 0ull && col_tex == s_wd_clean_tex && s_wd_clean_frames < 15u) {
                s_wd_clean_frames++;
                goto wd_pass2_cleanup;
            }
            // First empty frame (or cadence-16 safety refresh): clear color target to {0,0,0,0} + flush
            c->x[0] = (uint64_t)(sp + 0xd0u);
            c->x[1] = (uint64_t)(sp + 0x2e8u);
            t42_call(c, 0x029a9880ull, 0x016631f8ull);

            c->x[0] = (uint64_t)(sp + 0x2e8u);
            c->x[1] = x19;
            t42_call(c, 0x029a6140ull, 0x01663204ull);

            m_st64(m, sp + 0x350u, 0ull);
            m_st64(m, sp + 0x358u, 0ull);
            c->x[0] = (uint64_t)(sp + 0x58u);
            c->x[1] = (uint64_t)(sp + 0x2e8u);
            t42_call(c, 0x029a9880ull, 0x01663214ull);

            t42_v_setf32_zero_hi(c, 0u, 1.0f);
            c->x[0] = (uint64_t)(sp + 0x2e8u);
            c->x[1] = x19;
            c->x[2] = 0ull;
            c->x[3] = 1ull;
            c->x[4] = (uint64_t)(sp + 0x350u);
            c->x[5] = 0ull;
            c->x[6] = (uint64_t)(sp + 0x58u);
            c->x[7] = 1ull;
            t42_call(c, 0x029d0c00ull, 0x0166323cull);

            c->x[0] = m_ld64(m, sp + 0x308u);
            c->x[1] = x19;
            t42_call(c, 0x029d1360ull, 0x01663348ull);

            s_wd_clean_tex    = col_tex;
            s_wd_clean_frames = 0u;
            goto wd_pass2_cleanup;
        }

        s_wd_clean_tex    = 0ull;
        s_wd_clean_frames = 0u;
        if (wd_cnt != 0u) {
            t42_call_hle(c, hle_game_02ae3d90, 0x02ae3d90ull, 0x016631ecull);
        }

        c->x[0] = (uint64_t)(sp + 0xd0u);
        c->x[1] = (uint64_t)(sp + 0x2e8u);
        t42_call(c, 0x029a9880ull, 0x016631f8ull);

        c->x[0] = (uint64_t)(sp + 0x2e8u);
        c->x[1] = x19;
        t42_call(c, 0x029a6140ull, 0x01663204ull);

        m_st64(m, sp + 0x350u, 0ull);
        m_st64(m, sp + 0x358u, 0ull);
        c->x[0] = (uint64_t)(sp + 0x58u);
        c->x[1] = (uint64_t)(sp + 0x2e8u);
        t42_call(c, 0x029a9880ull, 0x01663214ull);

        t42_v_setf32_zero_hi(c, 0u, 1.0f);
        c->x[0] = (uint64_t)(sp + 0x2e8u);
        c->x[1] = x19;
        c->x[2] = 0ull;
        c->x[3] = 1ull;
        c->x[4] = (uint64_t)(sp + 0x350u);
        c->x[5] = 0ull;
        c->x[6] = (uint64_t)(sp + 0x58u);
        c->x[7] = 1ull;
        t42_call(c, 0x029d0c00ull, 0x0166323cull);

        c->x[0] = (uint64_t)(sp + 0xd0u);
        c->x[1] = x19;
        c->x[2] = (uint64_t)(sp + 0x2e8u);
        t42_call_hle(c, hle_game_029a9960, 0x029a9960ull, 0x0166324cull);

        if (wd_cnt != 0u) {
            c->x[0] = (uint64_t)(sp + 0x58u);
            t42_call(c, 0x029a62e0ull, 0x01663254ull);

            m_st16(m, sp + 0x58u, 1u);
            m_st32(m, sp + 0x5cu, m_ld32(m, sp + 0x5cu) & 0xfffffffeu);
            m_st32(m, sp + 0x74u, (m_ld32(m, sp + 0x74u) & 0xfffffff0u) | 1u);
            m_st64(m, sp + 0xb0u, 0xbdcccccdbf800000ull);
            m_st32(m, sp + 0xb8u, 0u);
            m_st8(m, sp + 0xc5u, m_ld8(m, sp + 0xc5u) | 1u);
            c->x[0] = (uint64_t)(sp + 0x58u);
            c->x[1] = x19;
            t42_call_hle(c, hle_game_029a6380, 0x029a6380ull, 0x016632a4ull);

            m_st64(m, sp + 0x48u, x28);
            m_st64(m, sp + 0x50u, 0x039ba5caull);
            m_st32(m, sp + 0x40u, 0x20000000u);
            m_st32(m, sp + 0x00u, 0xffffu);
            c->x[0] = (uint64_t)(sp + 0x350u);
            c->x[1] = (uint64_t)(sp + 0x48u);
            c->x[2] = m_ld64(m, x23 + 0x378u);
            c->x[3] = (uint64_t)(sp + 0x40u);
            c->x[4] = 0ull;
            c->x[5] = 2ull;
            c->x[6] = 0ull;
            c->x[7] = 0x10000ull;
            t42_call(c, 0x02adcf00ull, 0x016632e4ull);

            c->x[0] = x20_64;
            c->x[1] = x19;
            c->x[2] = (uint64_t)(sp + 0x350u);
            t42_call_hle(c, hle_game_02adea80, 0x02adea80ull, 0x016632f4ull);
        }

        if (fx1a_active) {
            c->x[0] = (uint64_t)(sp + 0xf8u);
            c->x[1] = x22_tmp;
            c->x[2] = (uint64_t)m_ld8(m, sp + 0x1ceu);
            c->x[3] = (uint64_t)m_ld16(m, sp + 0x1ccu);
            t42_call(c, 0x016636f0ull, 0x0166330cull);

            c->x[0] = (uint64_t)(sp + 0x2e8u);
            c->x[1] = x19;
            t42_call(c, 0x029a6140ull, 0x01663318ull);

            uint32_t p38 = m_ldp32(m, sp + 0x38u);
            c->x[0] = x20_64;
            c->x[1] = x19;
            c->x[2] = m_ld64(m, p38 + 0x3468u);
            c->x[3] = 0x1aull;
            c->x[4] = 0ull;
            c->x[5] = 0ull;
            c->x[6] = 0ull;
            t42_call(c, 0x02b08d40ull, 0x0166333cull);
        }

        c->x[0] = m_ld64(m, sp + 0x308u);
        c->x[1] = x19;
        t42_call(c, 0x029d1360ull, 0x01663348ull);

    wd_pass2_cleanup:;
        if (x22_tmp != 0ull) {
            c->x[0] = m_ld64(m, m_ldp32(m, 0x042e70c0u));
            c->x[1] = x22_tmp;
            t42_call(c, 0x02a08b80ull, 0x0166335cull);
        }
    }
#else
    t42_call_hle(c, hle_game_02ae3d90, 0x02ae3d90ull, 0x016631ecull);

    c->x[0] = (uint64_t)(sp + 0xd0u);
    c->x[1] = (uint64_t)(sp + 0x2e8u);
    t42_call(c, 0x029a9880ull, 0x016631f8ull);

    c->x[0] = (uint64_t)(sp + 0x2e8u);
    c->x[1] = x19;
    t42_call(c, 0x029a6140ull, 0x01663204ull);

    m_st64(m, sp + 0x350u, 0ull);
    m_st64(m, sp + 0x358u, 0ull);
    c->x[0] = (uint64_t)(sp + 0x58u);
    c->x[1] = (uint64_t)(sp + 0x2e8u);
    t42_call(c, 0x029a9880ull, 0x01663214ull);

    t42_v_setf32_zero_hi(c, 0u, 1.0f);
    c->x[0] = (uint64_t)(sp + 0x2e8u);
    c->x[1] = x19;
    c->x[2] = 0ull;
    c->x[3] = 1ull;
    c->x[4] = (uint64_t)(sp + 0x350u);
    c->x[5] = 0ull;
    c->x[6] = (uint64_t)(sp + 0x58u);
    c->x[7] = 1ull;
    t42_call(c, 0x029d0c00ull, 0x0166323cull);

    c->x[0] = (uint64_t)(sp + 0xd0u);
    c->x[1] = x19;
    c->x[2] = (uint64_t)(sp + 0x2e8u);
    t42_call_hle(c, hle_game_029a9960, 0x029a9960ull, 0x0166324cull);

    c->x[0] = (uint64_t)(sp + 0x58u);
    t42_call(c, 0x029a62e0ull, 0x01663254ull);

    m_st16(m, sp + 0x58u, 1u);
    m_st32(m, sp + 0x5cu, m_ld32(m, sp + 0x5cu) & 0xfffffffeu);
    m_st32(m, sp + 0x74u, (m_ld32(m, sp + 0x74u) & 0xfffffff0u) | 1u);
    m_st64(m, sp + 0xb0u, 0xbdcccccdbf800000ull);
    m_st32(m, sp + 0xb8u, 0u);
    m_st8(m, sp + 0xc5u, m_ld8(m, sp + 0xc5u) | 1u);
    c->x[0] = (uint64_t)(sp + 0x58u);
    c->x[1] = x19;
    t42_call_hle(c, hle_game_029a6380, 0x029a6380ull, 0x016632a4ull);

    m_st64(m, sp + 0x48u, x28);
    m_st64(m, sp + 0x50u, 0x039ba5caull);
    m_st32(m, sp + 0x40u, 0x20000000u);
    m_st32(m, sp + 0x00u, 0xffffu);
    c->x[0] = (uint64_t)(sp + 0x350u);
    c->x[1] = (uint64_t)(sp + 0x48u);
    c->x[2] = m_ld64(m, x23 + 0x378u);
    c->x[3] = (uint64_t)(sp + 0x40u);
    c->x[4] = 0ull;
    c->x[5] = 2ull;
    c->x[6] = 0ull;
    c->x[7] = 0x10000ull;
    t42_call(c, 0x02adcf00ull, 0x016632e4ull);

    c->x[0] = x20_64;
    c->x[1] = x19;
    c->x[2] = (uint64_t)(sp + 0x350u);
    t42_call_hle(c, hle_game_02adea80, 0x02adea80ull, 0x016632f4ull);

    uint64_t x22_tmp = m_ld64(m, sp + 0x30u);
    c->x[0] = (uint64_t)(sp + 0xf8u);
    c->x[1] = x22_tmp;
    c->x[2] = (uint64_t)m_ld8(m, sp + 0x1ceu);
    c->x[3] = (uint64_t)m_ld16(m, sp + 0x1ccu);
    t42_call(c, 0x016636f0ull, 0x0166330cull);

    c->x[0] = (uint64_t)(sp + 0x2e8u);
    c->x[1] = x19;
    t42_call(c, 0x029a6140ull, 0x01663318ull);

    uint32_t p38 = m_ldp32(m, sp + 0x38u);
    c->x[0] = x20_64;
    c->x[1] = x19;
    c->x[2] = m_ld64(m, p38 + 0x3468u);
    c->x[3] = 0x1aull;
    c->x[4] = 0ull;
    c->x[5] = 0ull;
    c->x[6] = 0ull;
    t42_call(c, 0x02b08d40ull, 0x0166333cull);

    c->x[0] = m_ld64(m, sp + 0x308u);
    c->x[1] = x19;
    t42_call(c, 0x029d1360ull, 0x01663348ull);

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042e70c0u));
    c->x[1] = x22_tmp;
    t42_call(c, 0x02a08b80ull, 0x0166335cull);
#endif

    uint64_t p_c1  = m_ld64(m, sp + 0x20u);
    uint64_t vt_c1 = m_ld64(m, sp + 0x28u);
    m_st64(m, sp + 0xf8u, vt_c1);
    c->x[0] = p_c1;
    t42_call(c, 0x029cc130ull, 0x01663368ull);

    m_st64(m, sp + 0x1f0u, x21_vt);
    c->x[0] = x25_c58;
    t42_call(c, 0x029cc130ull, 0x01663374ull);

    c->x[0] = (uint64_t)(sp + 0x2e8u);
    t42_call(c, 0x029d0250ull, 0x0166337cull);

    c->sp = saved_sp;
}

// 94. 0x01af3200 (8i): Window A #16e state member-fn tail-dispatcher
ACNH_HOT void hle_game_01af3200(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x0_64 = c->x[0];
    uint32_t idx = m_ld32(m, (uint32_t)x0_64 + 0x38u);
    uint32_t ent = 0x040cb318u + (idx << 4);
    uint64_t fn = m_ld64(m, ent);
    uint64_t adj_u = m_ld64(m, ent + 8u);
    uint64_t adj_s = (adj_u >> 1) | (adj_u & 0x8000000000000000ull);
    c->x[0] = (x0_64 + adj_s) + 0x28ull;
    c->x[1] = fn;
#ifndef GAME_HOT_HLE_STANDALONE
    if (fn == 0x01af27b0ull) return; // NSO-verified 1-insn `ret` idle state
#endif
    t42_tailcall(c, fn);
}

// 95. 0x01b2fa00 (68i): Window A #16e async resource holder update (ldarb-free fast path)
ACNH_HOT void hle_game_01b2fa00(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x19_64 = c->x[0];
    uint32_t x19 = (uint32_t)x19_64;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    uint32_t st = m_ld32(m, x19);
    if (st == 1u) {
        c->x[0] = x19_64;
        t42_call(c, 0x01b2fb10ull, 0x01b2fa24ull);
        st = m_ld32(m, x19);
    }

    if (st == 2u) {
        uint64_t sub = x19_64 + 8ull;
        c->x[0] = sub;
        c->x[1] = 0ull;
        t42_call(c, 0x031ed810ull, 0x01b2fa40ull);
        if ((c->x[0] & 1ull) == 0ull) {
            if (m_ld32(m, x19) == 0u) {
                c->sp = saved_sp;
                return;
            }
            m_st32(m, x19 + 0x48u, m_ld32(m, x19 + 0x48u) + 1u);
            c->sp = saved_sp;
            return;
        }
        c->x[0] = sub;
        t42_call(c, 0x031ed3c0ull, 0x01b2fa4cull);
        if ((c->x[0] & 1ull) == 0ull) {
            m_st32(m, x19, 4u);
            m_st32(m, x19 + 0x48u, m_ld32(m, x19 + 0x48u) + 1u);
            c->sp = saved_sp;
            return;
        }
        c->x[0] = sub;
        t42_call(c, 0x031ed300ull, 0x01b2fa58ull);
        uint64_t x20 = c->x[0];

        uint32_t g = m_ldp32(m, 0x042f5220u);
        if ((t42_ldarb(m, g) & 1u) == 0u) {
            c->x[0] = (uint64_t)g;
            t42_call(c, 0x0320e3e0ull, 0x01b2fac0ull);
            if ((uint32_t)c->x[0] != 0u) {
                uint64_t rtti = m_ld64(m, 0x042d4b48u) + 0x10ull;
                m_st64(m, m_ldp32(m, 0x042f5228u), rtti);
                c->x[0] = (uint64_t)m_ldp32(m, 0x042f5220u);
                t42_call(c, 0x0320e3f0ull, 0x01b2fae8ull);
            }
        }

        if (x20 != 0ull) {
            uint32_t vt = m_ldp32(m, (uint32_t)x20);
            uint64_t fn = m_ld64(m, vt);
            c->x[0] = x20;
            c->x[1] = m_ld64(m, 0x042f5228u);
            t42_call(c, fn, 0x01b2fa88ull);
            if ((c->x[0] & 1ull) != 0ull) {
                m_st64(m, x19 + 0x40u, x20);
                m_st32(m, x19, 3u);
                m_st32(m, x19 + 0x48u, m_ld32(m, x19 + 0x48u) + 1u);
                c->sp = saved_sp;
                return;
            }
        }
        m_st64(m, x19 + 0x40u, 0ull);
        m_st32(m, x19, 4u);
    } else if (st == 0u) {
        c->sp = saved_sp;
        return;
    }

    m_st32(m, x19 + 0x48u, m_ld32(m, x19 + 0x48u) + 1u);
    c->sp = saved_sp;
}

// 96. 0x01af8650 (31i): Window A #16e 66-slot async load table tick (direct hle_game_01b2fa00)
ACNH_HOT void hle_game_01af8650(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    if (m_ld32(m, x19) != 1u) {
        return;
    }

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;

    uint32_t all_done = 1u;
    for (uint32_t off = 0x128u; off <= 0x4c50u; off += 0x128u) {
        uint64_t p = m_ld64(m, x19 + off);
        if (p != 0ull) {
            c->x[0] = p;
            t42_call_hle(c, hle_game_01b2fa00, 0x01b2fa00ull, 0x01af8690ull);
            p = m_ld64(m, x19 + off);
            if (p != 0ull) {
                c->x[0] = p;
                t42_call(c, 0x01b2fc10ull, 0x01af869cull);
                if ((c->x[0] & 1ull) == 0ull) {
                    all_done = 0u;
                }
            }
        }
    }
    if (all_done != 0u) {
        m_st32(m, x19, 2u);
    }
    c->sp = saved_sp;
}

// 97. 0x01b02870 (48i): Window A #16e nested offset-list tick (direct 0x01b2fa00 + 0x01af8650)
ACNH_HOT void hle_game_01b02870(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x19_64 = c->x[0];
    uint32_t x19 = (uint32_t)x19_64;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;

    if ((int32_t)m_ld32(m, x19 + 0x58u) >= 1) {
        uint64_t head = m_ld64(m, x19 + 0x50u);
        if (head != 0ull) {
            int64_t off_out = (int64_t)(int32_t)m_ld32(m, x19 + 0x5cu);
            uint64_t x21 = head - (uint64_t)off_out;
            uint64_t x20 = x19_64 + 0x48ull;
            while (x21 != 0ull) {
                if ((int32_t)m_ld32(m, (uint32_t)x21 + 0x28u) >= 1) {
                    uint64_t in_head = m_ld64(m, (uint32_t)x21 + 0x20u);
                    if (in_head != 0ull) {
                        int32_t in_off = (int32_t)m_ld32(m, (uint32_t)x21 + 0x2cu);
                        uint64_t x23 = in_head - (uint64_t)(int64_t)in_off;
                        uint64_t x22 = x21 + 0x18ull;
                        while (x23 != 0ull) {
                            uint64_t obj = m_ld64(m, (uint32_t)x23 + 0x28u);
                            if (obj != 0ull) {
                                c->x[0] = obj;
                                t42_call_hle(c, hle_game_01b2fa00, 0x01b2fa00ull, 0x01b028dcull);
                                in_off = (int32_t)m_ld32(m, (uint32_t)x21 + 0x2cu);
                            }
                            uint64_t nxt = m_ld64(m, (uint32_t)((int64_t)x23 + (int64_t)in_off) + 8u);
                            if (nxt == x22) break;
                            int32_t neg_off = (int32_t)(0u - (uint32_t)in_off);
                            x23 = nxt + (uint64_t)(int64_t)neg_off;
                        }
                    }
                }
                off_out = (int64_t)(int32_t)m_ld32(m, x19 + 0x5cu);
                uint64_t nxt_out = m_ld64(m, (uint32_t)((int64_t)x21 + off_out) + 8u);
                if (nxt_out == x20) break;
                x21 = nxt_out - (uint64_t)off_out;
            }
        }
    }

    c->x[0] = x19_64 + 0x60ull;
    c->sp = saved_sp;
    t42_tailcall_hle(c, hle_game_01af8650, 0x01af8650ull);
}

// 98. 0x01b2a650 (8i): Window A #16e orchestrator sub-state tail-dispatcher
ACNH_HOT void hle_game_01b2a650(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x0_64 = c->x[0];
    uint32_t idx = m_ld32(m, (uint32_t)x0_64);
    uint32_t ent = 0x040cecd0u + (idx << 4);
    uint64_t fn = m_ld64(m, ent);
    uint64_t adj_u = m_ld64(m, ent + 8u);
    uint64_t adj_s = (adj_u >> 1) | (adj_u & 0x8000000000000000ull);
    c->x[0] = x0_64 + adj_s;
    c->x[1] = fn;
#ifndef GAME_HOT_HLE_STANDALONE
    if (fn == 0x01b2a670ull || fn == 0x01b2a680ull) return; // NSO-verified 1-insn `ret` idle states
#endif
    t42_tailcall(c, fn);
}

// 99. 0x01b2bd60 (55i): Window A #16e orchestrator slot-0x20 state calc
ACNH_HOT void hle_game_01b2bd60(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    uint32_t st = m_ld32(m, x19 + 0x28u);
    if (st == 3u) {
        uint64_t obj = m_ld64(m, x19 + 0x20u);
        uint32_t vt = m_ldp32(m, (uint32_t)obj);
        uint64_t fn = m_ld64(m, vt + 0xe8u);
        c->x[0] = obj;
        t42_call(c, fn, 0x01b2bdc4ull);
        if ((c->x[0] & 1ull) != 0ull) {
            m_st32(m, x19 + 0x28u, 0u);
        }
    } else if (st == 1u) {
        uint64_t obj = m_ld64(m, x19 + 0x20u);
        uint32_t vt = m_ldp32(m, (uint32_t)obj);
        uint64_t fn = m_ld64(m, vt + 0xe0u);
        c->x[0] = obj;
        t42_call(c, fn, 0x01b2bd94ull);
        if ((c->x[0] & 1ull) != 0ull) {
            m_st32(m, x19 + 0x28u, 2u);
        }
    }

    uint64_t p8 = m_ld64(m, x19 + 8u);
    uint32_t s8 = m_ld32(m, (uint32_t)p8 + 8u);
    if (s8 == 1u) {
        uint32_t ent = 0x040cee28u + (s8 << 4);
        uint64_t fn = m_ld64(m, ent);
        uint64_t adj_u = m_ld64(m, ent + 8u);
        uint64_t adj_s = (adj_u >> 1) | (adj_u & 0x8000000000000000ull);
        c->x[0] = p8 + adj_s;
        t42_call(c, fn, 0x01b2bdf4ull);
    }

    // Inlined 3-insn 0x01aeaca0 (`ldr x8, [x0]; ldr x1, [x8, #0x20]; br x1`)
    {
        uint64_t p10  = m_ld64(m, x19 + 0x10u);
        uint64_t fn10 = m_ld64(m, m_ldp32(m, (uint32_t)p10) + 0x20u);
        c->x[0] = p10;
        c->x[1] = fn10;
        t42_call(c, fn10, 0x01b2bdfcull);
    }

    uint64_t p18 = m_ld64(m, x19 + 0x18u);
    uint32_t s18 = m_ld32(m, (uint32_t)p18 + 8u);
    if ((s18 | 2u) == 3u) {
        uint32_t ent = 0x040cee88u + (s18 << 4);
        uint64_t fn = m_ld64(m, ent);
        uint64_t adj_u = m_ld64(m, ent + 8u);
        uint64_t adj_s = (adj_u >> 1) | (adj_u & 0x8000000000000000ull);
        c->x[0] = p18 + adj_s;
        c->x[1] = fn;
        c->sp = saved_sp;
        t42_tailcall(c, fn);
        return;
    }

    c->sp = saved_sp;
}

// 100. 0x01b2b400 (55i): Window A #16e orchestrator tail calc (direct hle_game_026500d0)
ACNH_HOT void hle_game_01b2b400(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x19_64 = c->x[0];
    uint32_t x19 = (uint32_t)x19_64;

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)sp;

    uint32_t idx = m_ld32(m, x19 + 8u);
    uint32_t ent = 0x040ced88u + (idx << 4);
    uint64_t fn = m_ld64(m, ent);
    uint64_t adj_u = m_ld64(m, ent + 8u);
    uint64_t adj_s = (adj_u >> 1) | (adj_u & 0x8000000000000000ull);
    c->x[0] = x19_64 + adj_s;
#ifndef GAME_HOT_HLE_STANDALONE
    if (fn != 0x01b2b4e0ull && fn != 0x01b2b6e0ull && fn != 0x01b2b6f0ull) // NSO-verified 1-insn `ret`s
#endif
    {
        t42_call(c, fn, 0x01b2b430ull);
    }

    c->x[0] = m_ld64(m, x19);
    t42_call(c, 0x01b24b20ull, 0x01b2b438ull);
    uint64_t x20 = x19_64 + 0x20ull;
    if (c->x[0] != 0ull && m_ld8(m, (uint32_t)c->x[0] + 0x1a0u) != 0u) {
        x20 = c->x[0] + 0x168ull;
    }

    c->x[0] = m_ld64(m, x19);
    t42_call(c, 0x01b24b20ull, 0x01b2b458ull);
    uint64_t r0 = c->x[0];
    if (r0 != 0ull) {
        c->x[0] = r0;
        c->x[1] = (uint64_t)(sp + 0x30u);
        t42_call(c, 0x01b28f30ull, 0x01b2b464ull);
        r0 = c->x[0];
    }

    m_st8(m, sp + 0x18u, 0u);
    m_st64(m, sp + 0x20u, ((r0 & 1ull) != 0ull) ? (uint64_t)(sp + 0x30u) : 0ull);
    m_st16(m, sp + 0x28u, 1u);
    m_st32(m, sp + 0x2cu, 0u);
    m_st64(m, sp + 0x10u, m_ld64(m, 0x042f51a8u) + 0x10ull);

    c->x[0] = m_ld64(m, x19);
    t42_call(c, 0x01b24c30ull, 0x01b2b49cull);
    m_st8(m, sp + 0x29u, (uint8_t)(c->x[0] & 1ull));
    m_st32(m, sp + 0x2cu, m_ld32(m, x19 + 0x1cu));
    m_st64(m, sp + 0x00u, 0ull);
    m_st64(m, sp + 0x08u, (uint64_t)(sp + 0x10u));

    c->x[0] = x20;
    c->x[1] = (uint64_t)sp;
    t42_call_hle(c, hle_game_026500d0, 0x026500d0ull, 0x01b2b4c0ull);

    if (m_ld32(m, x19 + 8u) != 0u) {
        m_st32(m, x19 + 0x1cu, 0u);
    }
    c->sp = saved_sp;
}

// 101. 0x01575070 (22i): Window B Step-15 state-machine tick (direct 0x02f068d0 + 0x02f06900)
ACNH_HOT void hle_game_01575070(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x19_64 = c->x[0];
    uint32_t x19 = (uint32_t)x19_64;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    uint32_t f48 = m_ld32(m, x19 + 0x48u);
    int32_t  w1  = (int32_t)m_ld32(m, x19 + 0x4cu);
    m_st32(m, x19 + 0x48u, f48 & 0xfffffffeu);
    if (w1 >= 0) {
        c->x[0] = x19_64;
        c->x[1] = (uint64_t)(uint32_t)w1;
        t42_call_hle(c, hle_game_02f068d0, 0x02f068d0ull, 0x01575098ull);
        m_st32(m, x19 + 0x4cu, 0xffffffffu);
        uint32_t f2 = m_ld32(m, x19 + 0x48u);
        m_st32(m, x19 + 0x48u, ((c->x[0] & 1ull) != 0ull) ? (f2 | 1u) : (f2 & 0xfffffffeu));
    }

    c->x[0] = x19_64;
    c->sp = saved_sp;
    t42_tailcall_hle(c, hle_game_02f06900, 0x02f06900ull);
}

// 102. 0x01573350 (10i): Window B Step-15 grid cell tick (direct 0x01575070; keeps 0x01573380 perf gate!)
ACNH_HOT void hle_game_01573350(Cpu *c) {
    uint64_t x19_64 = c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    c->x[0] = x19_64 + 0xb8ull;
    t42_call_hle(c, hle_game_01575070, 0x01575070ull, 0x01573368ull);

    c->x[0] = x19_64;
    c->sp = saved_sp;
    // Must dispatch 0x01573380 through guest_call so acnh_perf_gate_field_outside stays active!
    t42_tailcall(c, 0x01573380ull);
}

// Exported-only s_orig HLE (NOT registered in table — wrapped by acnh_perf_hooks.c:6858!):
// 0x01573380 (77i): Window B Step-15 field outside cell sync (direct hle_game_01bc5af0 + 01bc82f0)
ACNH_HOT void hle_game_01573380(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x20_64 = c->x[0];
    uint32_t x20 = (uint32_t)x20_64;

    uint64_t x19 = m_ld64(m, x20 + 0x90u);
    if (x19 == 0ull || m_ld8(m, (uint32_t)x19 + 8u) == 0u) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x90ull);
    c->sp = (uint64_t)sp;

    uint64_t x22 = x20_64 + 0x30ull;
    c->x[0] = x22;
    t42_call(c, 0x015708f0ull, 0x015733b8ull);
    uint64_t x23 = c->x[0];
    if (x23 == 0ull) {
        c->sp = saved_sp;
        return;
    }

    uint64_t x24 = m_ld64(m, 0x042e4bb0u) + 0x10ull;
    uint64_t x21 = (uint64_t)(sp + 8u);
    m_st64(m, sp + 0x00u, x24);
    c->x[0] = x21;
    t42_call(c, 0x0156e040ull, 0x015733e0ull);

    m_st16(m, sp + 0x20u, 0xffffu);
    m_st8(m, sp + 0x38u, 0u);
    m_st64(m, sp + 0x28u, 0ull);
    m_st64(m, sp + 0x30u, 0ull);
    m_st32(m, sp + 0x10u, m_ld32(m, x20 + 0x10u));
    m_st64(m, sp + 0x14u, m_ld64(m, x20 + 0x14u));
    m_st16(m, sp + 0x20u, m_ld16(m, (uint32_t)x23 + 0x14u));

    c->x[0] = x22;
    t42_call(c, 0x01570940ull, 0x01573410ull);
    m_st64(m, sp + 0x28u, c->x[0]);

    c->x[0] = x22;
    t42_call(c, 0x015708f0ull, 0x0157341cull);
    uint64_t r0 = c->x[0];
    uint8_t flag38 = 0u;
    if (r0 != 0ull) {
        c->x[0] = (uint64_t)(sp + 0x48u);
        c->x[1] = r0 + 0x16ull;
        t42_call_hle(c, hle_game_01bc5af0, 0x01bc5af0ull, 0x0157342cull);

        c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0df0u));
        c->x[8] = (uint64_t)(sp + 0x40u);
        t42_call_hle(c, hle_game_01bc82f0, 0x01bc82f0ull, 0x01573440ull);

        uint32_t eq1 = (m_ld8(m, sp + 0x40u) == m_ld8(m, sp + 0x48u)) ? 1u : 0u;
        c->x[0] = m_ld64(m, m_ldp32(m, 0x042e43f0u));
        c->x[1] = (uint64_t)m_ld32(m, x20 + 0x10u);
        c->x[2] = (uint64_t)m_ld32(m, x20 + 0x14u);
        t42_call(c, 0x015701f0ull, 0x01573464ull);

        uint32_t eq2 = (m_ld32(m, (uint32_t)c->x[0] + 0xcu) == m_ld32(m, x20 + 0x14u)) ? 1u : 0u;
        flag38 = (uint8_t)(eq1 & eq2);
    }

    m_st8(m, sp + 0x38u, flag38);
    c->x[0] = x19;
    c->x[1] = (uint64_t)sp;
    t42_call(c, 0x0156e240ull, 0x01573490ull);

    m_st64(m, sp + 0x00u, x24);
    c->x[0] = x21;
    t42_call(c, 0x0156e060ull, 0x0157349cull);

    c->sp = saved_sp;
}

// ============================================================================
// Registration table & exports (102 newly registered PCs, ZERO duplicates)
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t42_main_outside_table[] = {
    // Section A: Priority 1 — PLT & Micro-Leaf Sweep (6 PCs)
    { 0x031fe290u, hle_game_031fe290, "game_031fe290_seadCS_unlockThunk80" },
    { 0x031fe280u, hle_game_031fe280, "game_031fe280_seadCS_lockThunk80" },
    { 0x029b9890u, hle_game_029b9890, "game_029b9890_Controller_isConnectedBit0" },
    { 0x02c40b30u, hle_game_02c40b30, "game_02c40b30_Handle_isValid" },
    { 0x0320e5c0u, hle_game_0320e5c0, "game_0320e5c0_PLT_nnOsGetTlsValue" },
    { 0x0320e5e0u, hle_game_0320e5e0, "game_0320e5e0_PLT_nnOsGetCurrentCoreNumber" },

    // Section B: Priority 2 — 0x02c5cdb0 Family + 7 Active vfn_40 Listeners + DepthShadow (24 PCs)
    { 0x02c5cb60u, hle_game_02c5cb60, "game_02c5cb60_RenderPass_notifyV10" },
    { 0x02c5cbc0u, hle_game_02c5cbc0, "game_02c5cbc0_RenderPass_notifyV18" },
    { 0x02c5cc20u, hle_game_02c5cc20, "game_02c5cc20_RenderPass_notifyV20" },
    { 0x02c5cc80u, hle_game_02c5cc80, "game_02c5cc80_RenderPass_notifyV28" },
    { 0x02c5cce0u, hle_game_02c5cce0, "game_02c5cce0_RenderPass_notifyV30" },
    { 0x02c5cd40u, hle_game_02c5cd40, "game_02c5cd40_RenderPass_notifyV38" },
    { 0x02c5cdb0u, hle_game_02c5cdb0, "game_02c5cdb0_RenderPass_notifyV40" },
    { 0x02c5ce30u, hle_game_02c5ce30, "game_02c5ce30_RenderPass_notifyV48" },
    { 0x02c5ceb0u, hle_game_02c5ceb0, "game_02c5ceb0_RenderPass_notifyV50" },
    { 0x02c5cf30u, hle_game_02c5cf30, "game_02c5cf30_RenderPass_notifyV58" },
    { 0x02c5cfb0u, hle_game_02c5cfb0, "game_02c5cfb0_RenderPass_notifyV60" },
    { 0x02c5d030u, hle_game_02c5d030, "game_02c5d030_RenderPass_notifyV68" },
    { 0x02c5d090u, hle_game_02c5d090, "game_02c5d090_RenderPass_notifyV70" },
    { 0x02c5d0f0u, hle_game_02c5d0f0, "game_02c5d0f0_RenderPass_notifyV78" },
    { 0x01665440u, hle_game_01665440, "game_01665440_RenderPass_v40_listener1" },
    { 0x01711980u, hle_game_01711980, "game_01711980_RenderPass_v40_listener2" },
    { 0x01723de0u, hle_game_01723de0, "game_01723de0_RenderPass_v40_listener3" },
    { 0x0173bc60u, hle_game_0173bc60, "game_0173bc60_RenderPass_v40_listener4" },
    { 0x01765eb0u, hle_game_01765eb0, "game_01765eb0_RenderPass_v40_listener5" },
    { 0x0178dce0u, hle_game_0178dce0, "game_0178dce0_RenderPass_v40_listener6" },
    { 0x0179fab0u, hle_game_0179fab0, "game_0179fab0_RenderPass_v40_listener7" },
    { 0x02a9c560u, hle_game_02a9c560, "game_02a9c560_DepthShadow_draw" },
    { 0x02a9c600u, hle_game_02a9c600, "game_02a9c600_DepthShadow_drawPass1" },
    { 0x01667160u, hle_game_01667160, "game_01667160_RenderTarget_copyAndDirty" },

    // Section C: Priority 3 — outside Monsters + Projection Chain + 0x02b4c7c0 Callees (17 PCs)
    { 0x02c75710u, hle_game_02c75710, "game_02c75710_Controller_clear" },
    { 0x02c765c0u, hle_game_02c765c0, "game_02c765c0_ControllerState_clear" },
    { 0x02c75800u, hle_game_02c75800, "game_02c75800_Controller_calcImpl" },
    { 0x02c76600u, hle_game_02c76600, "game_02c76600_ControllerState_updateHoldRepeat" },
    { 0x02c76e20u, hle_game_02c76e20, "game_02c76e20_ControllerMgr_init" },
    { 0x029a4eb0u, hle_game_029a4eb0, "game_029a4eb0_Camera_worldToCamPos" },
    { 0x029a6d50u, hle_game_029a6d50, "game_029a6d50_Projection_projectByMatrix" },
    { 0x029a9e20u, hle_game_029a9e20, "game_029a9e20_Viewport_project" },
    { 0x02a25050u, hle_game_02a25050, "game_02a25050_Layer_getCamera" },
    { 0x02a25090u, hle_game_02a25090, "game_02a25090_Layer_getProjection" },
    { 0x02efe540u, hle_game_02efe540, "game_02efe540_worldToScreen" },
    { 0x02efe6c0u, hle_game_02efe6c0, "game_02efe6c0_worldToScreenByLayer" },
    { 0x02b447c0u, hle_game_02b447c0, "game_02b447c0_DebugProfiler_commitTags" },
    { 0x02a08200u, hle_game_02a08200, "game_02a08200_DynBufAlloc_commit" },
    { 0x02ad0410u, hle_game_02ad0410, "game_02ad0410_ModelMgr_commitRender" },
    { 0x02aeb550u, hle_game_02aeb550, "game_02aeb550_ModelResMgr_commit" },
    { 0x02ac1100u, hle_game_02ac1100, "game_02ac1100_ModelScene_guardNoop" },

    // Section D: Priority 4 — Step 16e Monster Chain (7 PCs)
    { 0x01b262a0u, hle_game_01b262a0, "game_01b262a0_Step16e_orchestrator" },
    { 0x01b25900u, hle_game_01b25900, "game_01b25900_Step16e_stateCalc" },
    { 0x01b2c9d0u, hle_game_01b2c9d0, "game_01b2c9d0_Step16e_audioSync" },
    { 0x02685ec0u, hle_game_02685ec0, "game_02685ec0_AudioParam_nullThunk" },
    { 0x02dcb3d0u, hle_game_02dcb3d0, "game_02dcb3d0_AudioParam_applyAndNotify" },
    { 0x02dcb290u, hle_game_02dcb290, "game_02dcb290_AudioParam_commitDirty" },
    { 0x02ef2e40u, hle_game_02ef2e40, "game_02ef2e40_AudioParam_enqueue" },

    // Section E: Priority 5 — Top MainScene::calc COLD Callees + List Leaves (38 PCs)
    { 0x0118d860u, hle_game_0118d860, "game_0118d860_Step11_noopRet" },
    { 0x01157120u, hle_game_01157120, "game_01157120_Step11_cleanup" },
    { 0x01157260u, hle_game_01157260, "game_01157260_Step11_noopRet2" },
    { 0x01ee9640u, hle_game_01ee9640, "game_01ee9640_isNormalGameplayState" },
    { 0x01565070u, hle_game_01565070, "game_01565070_FieldMgr_getLayerThunk" },
    { 0x0154f3b0u, hle_game_0154f3b0, "game_0154f3b0_FieldLayerTable_getLayer" },
    { 0x010d1e00u, hle_game_010d1e00, "game_010d1e00_JobQueue_submitTask" },
    { 0x01550560u, hle_game_01550560, "game_01550560_FieldSub_calcArray" },
    { 0x01529de0u, hle_game_01529de0, "game_01529de0_FieldSave_checkDirty" },
    { 0x0151e0a0u, hle_game_0151e0a0, "game_0151e0a0_FieldXLink_calcStep" },
    { 0x0154f1b0u, hle_game_0154f1b0, "game_0154f1b0_FieldLayerTable_clearFlags" },
    { 0x015301d0u, hle_game_015301d0, "game_015301d0_FieldJob_nullThunk" },
    { 0x015300a0u, hle_game_015300a0, "game_015300a0_FieldLayerCache_flush50" },
    { 0x01542650u, hle_game_01542650, "game_01542650_FieldSub_clearPtr90" },
    { 0x01542660u, hle_game_01542660, "game_01542660_FieldSub_calcPair" },
    { 0x0154f1f0u, hle_game_0154f1f0, "game_0154f1f0_FieldLayerTable_specialThunk" },
    { 0x0154f200u, hle_game_0154f200, "game_0154f200_FieldLayerTable_cleanupSpecial" },
    { 0x0154f280u, hle_game_0154f280, "game_0154f280_FieldLayerTable_createMissing" },
    { 0x015505b0u, hle_game_015505b0, "game_015505b0_FieldSub_notifyWorldMgr" },
    { 0x01529e50u, hle_game_01529e50, "game_01529e50_FieldSave_commitActiveSlot" },
    { 0x01529fc0u, hle_game_01529fc0, "game_01529fc0_FieldSave_clearPendingList" },
    { 0x0152aac0u, hle_game_0152aac0, "game_0152aac0_FieldSave_resetHeader" },
    { 0x02c6fad0u, hle_game_02c6fad0, "game_02c6fad0_TaskList16_removeEntry" },
    { 0x01ca3500u, hle_game_01ca3500, "game_01ca3500_NpcTalkMgr_updateActive" },
    { 0x010e4d50u, hle_game_010e4d50, "game_010e4d50_Step16d_noopRet" },
    { 0x01d26b70u, hle_game_01d26b70, "game_01d26b70_Step16d_villagerThoughtCalc" },
    { 0x01d23660u, hle_game_01d23660, "game_01d23660_Step16d_villagerTickLoop" },
    { 0x01bdb290u, hle_game_01bdb290, "game_01bdb290_Step16d_eventSchedCheck" },
    { 0x01cc2ae0u, hle_game_01cc2ae0, "game_01cc2ae0_Step16d_dirtyBitsetFlush" },
    { 0x010f69a0u, hle_game_010f69a0, "game_010f69a0_Step14_noopRet" },
    { 0x011f3d40u, hle_game_011f3d40, "game_011f3d40_Step14_sortAndPruneList" },
    { 0x015726b0u, hle_game_015726b0, "game_015726b0_Step15_gridTick2D" },
    { 0x0147c1d0u, hle_game_0147c1d0, "game_0147c1d0_Step15_noopRet" },
    { 0x02089140u, hle_game_02089140, "game_02089140_Step17_tailThunk" },
    { 0x02082c90u, hle_game_02082c90, "game_02082c90_Step17_tailCheck" },
    { 0x02082cd0u, hle_game_02082cd0, "game_02082cd0_Step17_siblingCalc" },
    { 0x02967c40u, hle_game_02967c40, "game_02967c40_seadListNode_insertBack" },
    { 0x02967c60u, hle_game_02967c60, "game_02967c60_seadListNode_erase" },

    // Section F: Wave J (J1-C.2) — WaterDepth + Window A #16e + Window B Cold Callees (10 PCs)
    { 0x01662e90u, hle_game_01662e90, "game_01662e90_WaterDepth_setupAndDraw" },
    { 0x01af3200u, hle_game_01af3200, "game_01af3200_WinA_stateMemberDispatch" },
    { 0x01b02870u, hle_game_01b02870, "game_01b02870_WinA_nestedOffsetListTick" },
    { 0x01b2fa00u, hle_game_01b2fa00, "game_01b2fa00_WinA_asyncResHolderTick" },
    { 0x01af8650u, hle_game_01af8650, "game_01af8650_WinA_asyncLoadTable66Tick" },
    { 0x01b2a650u, hle_game_01b2a650, "game_01b2a650_WinA_subStateDispatch" },
    { 0x01b2bd60u, hle_game_01b2bd60, "game_01b2bd60_WinA_slot20StateCalc" },
    { 0x01b2b400u, hle_game_01b2b400, "game_01b2b400_WinA_orchTailCalc" },
    { 0x01573350u, hle_game_01573350, "game_01573350_WinB_gridCellTick" },
    { 0x01575070u, hle_game_01575070, "game_01575070_WinB_gridCellSMTick" },
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_N)
    // Wave N Arch 1 E3: Step #16e 0x01b25900 leaves (7 PCs, STRICTLY Core-1-only)
    { 0x01e7a130u, hle_game_01e7a130, "game_01e7a130_Step16e_getActiveActorInfo" },
    { 0x01b27900u, hle_game_01b27900, "game_01b27900_Step16e_getSub6f8" },
    { 0x01b2c3e0u, hle_game_01b2c3e0, "game_01b2c3e0_Step16e_getModeSubObj" },
    { 0x01af2fd0u, hle_game_01af2fd0, "game_01af2fd0_Step16e_stateTickLeaf" },
    { 0x01b2b2c0u, hle_game_01b2b2c0, "game_01b2b2c0_Step16e_isState2Or3" },
    { 0x01af2fc0u, hle_game_01af2fc0, "game_01af2fc0_Step16e_isState2" },
    { 0x01af30f0u, hle_game_01af30f0, "game_01af30f0_Step16e_getCounter4" },
#endif
};

const uint32_t g_game_hot_hle_t42_main_outside_count =
    (uint32_t)(sizeof(g_game_hot_hle_t42_main_outside_table) /
               sizeof(g_game_hot_hle_t42_main_outside_table[0]));

const GameHotHleEntry *game_hot_hle_t42_main_outside_entries(uint32_t *out_count) {
    if (out_count) *out_count = g_game_hot_hle_t42_main_outside_count;
    return g_game_hot_hle_t42_main_outside_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t42_main_outside_register(void) {
    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t42_main_outside_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
