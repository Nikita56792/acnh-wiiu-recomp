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
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "rt.h"
#include "wiiu_platform.h"
extern void hle_game_010455a0(Cpu *c);
extern void hle_game_010582a0(Cpu *c);
extern void hle_game_0152b280(Cpu *c);
extern void hle_game_017bccf0(Cpu *c);
extern void hle_game_017bd740(Cpu *c);
extern void hle_game_01dd28f0(Cpu *c);
extern void hle_game_01e6fb50(Cpu *c);
extern void hle_game_02ab7f90(Cpu *c);
extern void hle_game_02f06900(Cpu *c);
__attribute__((weak)) void hle_game_0103fa40(Cpu *c) { guest_call(c, 0x0103fa40ull); }
__attribute__((weak)) void hle_game_01bc8790(Cpu *c) { guest_call(c, 0x01bc8790ull); }
__attribute__((weak)) void hle_game_0103fef0(Cpu *c) { guest_call(c, 0x0103fef0ull); }
__attribute__((weak)) void hle_game_017cc070(Cpu *c) { guest_call(c, 0x017cc070ull); }
__attribute__((weak)) void hle_game_02ab6ad0(Cpu *c) { guest_call(c, 0x02ab6ad0ull); }
__attribute__((weak)) void hle_game_02ab7990(Cpu *c) { guest_call(c, 0x02ab7990ull); }
// Wave K T46 weak fallbacks (ZERO undefined weak relocs on Wii U!)
#define T23_WEAK_HLE(hex)                                               \
    __attribute__((weak)) void hle_game_##hex(Cpu *c) {                 \
        c->pc = 0x##hex##ull;                                           \
        rt_dispatch(c);                                                 \
    }
T23_WEAK_HLE(017be3e0)
T23_WEAK_HLE(017f60c0)
T23_WEAK_HLE(01da5a90)
T23_WEAK_HLE(01daaad0)
T23_WEAK_HLE(01daabe0)
T23_WEAK_HLE(01daadf0)
T23_WEAK_HLE(01dab080)
T23_WEAK_HLE(01dab4d0)
// Wave L WL-P23-2b PhiveCloth inner callees (strong defs in t23_phive.c / t20_cloth2.c)
T23_WEAK_HLE(02f5edb0)
T23_WEAK_HLE(02f5f360)
T23_WEAK_HLE(02f5f500)
T23_WEAK_HLE(02f5fa00)
// Wave Q8 Rank 6: 0x0101cbd0 (Vec3f rotateY) weak fallback for inlined 0x01ffd260 inside 0x01fefcb0
T23_WEAK_HLE(0101cbd0)
#undef T23_WEAK_HLE
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
static inline bool acnh_perf_model_forbids_skel_stagger(
    const uint8_t *m, uint64_t model, uint64_t mc_hint) {
    (void)m; (void)model; (void)mc_hint;
    return false;
}
static inline void acnh_perf_skel_stagger_inhibit_push(void) {}
static inline void acnh_perf_skel_stagger_inhibit_pop(void) {}
#endif

// Wave I W1 + W4 + Wave J J2-E.3 weak fallbacks (strong definitions in acnh_perf_hooks.c;
// zero undefined weak relocations on Wii U!).
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_I_HOOKS) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
__attribute__((weak)) bool acnh_perf_last_msync_was_t1_static(uint32_t mc_va) {
    (void)mc_va;
    return false;
}
__attribute__((weak)) bool acnh_perf_try_t1_static_mc_fast(Cpu *c, uint64_t self) {
    (void)c;
    (void)self;
    return false;
}
__attribute__((weak)) bool acnh_perf_should_throttle_attach_model(
    const uint8_t *mem, uint32_t mc_va, uint32_t parent_mc_va) {
    (void)mem;
    (void)mc_va;
    (void)parent_mc_va;
    return false;
}
__attribute__((weak)) void acnh_perf_mark_attach_model_static(uint32_t mc_va) {
    (void)mc_va;
}
__attribute__((weak)) bool acnh_perf_will_skip_phive_cloth(
    const uint8_t *mem, uint64_t cloth_obj, uint64_t mc_obj) {
    (void)mem;
    (void)cloth_obj;
    (void)mc_obj;
    return false;
}
__attribute__((weak)) void acnh_perf_set_phive_cloth_mc_hint(uint32_t mc_va) {
    (void)mc_va;
}
__attribute__((weak)) int acnh_perf_was_mc_skipped_this_frame(uint32_t mc_va) {
    (void)mc_va;
    return 0;
}
__attribute__((weak)) bool acnh_perf_try_skip_phive_cloth_fast(
    const uint8_t *mem, uint64_t cloth_obj, uint64_t mc_obj, float dt) {
    (void)mem;
    (void)cloth_obj;
    (void)mc_obj;
    (void)dt;
    return false;
}
__attribute__((weak)) bool acnh_perf_try_skip_phive_cloth_fast_cpu(
    Cpu *c, uint64_t cloth_obj, uint64_t mc_obj, float dt,
    uint64_t parent_cloth, bool parent_known) {
    (void)c;
    (void)cloth_obj;
    (void)mc_obj;
    (void)dt;
    (void)parent_cloth;
    (void)parent_known;
    return false;
}
__attribute__((weak)) bool acnh_perf_should_skip_static_offscreen_cull(
    const uint8_t *mem, uint32_t mc_va) {
    (void)mem;
    (void)mc_va;
    return false;
}
__attribute__((weak)) bool acnh_perf_should_skip_culled_static_cull_15hz(
    const uint8_t *mem, uint32_t mc_va) {
    (void)mem;
    (void)mc_va;
    return false;
}
__attribute__((weak)) uint32_t acnh_perf_get_frame_count32(void) {
    return 0u;
}
__attribute__((weak)) bool acnh_perf_villager_bg_15hz_skip(
    const uint8_t *mem, uint64_t actor_va, uint32_t mc_flags, bool allow_moving) {
    (void)mem;
    (void)actor_va;
    (void)mc_flags;
    (void)allow_moving;
    return false;
}
__attribute__((weak)) void acnh_perf_record_mc_skipped(uint32_t mc_va) {
    (void)mc_va;
}
#ifndef GAME_HOT_HLE_STANDALONE
__attribute__((weak)) bool acnh_perf_model_forbids_skel_stagger(
    const uint8_t *m, uint64_t model, uint64_t mc_hint) {
    (void)m; (void)model; (void)mc_hint;
    return false;
}
__attribute__((weak)) void acnh_perf_skel_stagger_inhibit_push(void) {}
__attribute__((weak)) void acnh_perf_skel_stagger_inhibit_pop(void) {}
#endif

#if !defined(GAME_HOT_HLE_STANDALONE) && defined(__WIIU__)
ACNH_ALWAYS_INLINE void t23_bucket_lock(uint32_t bucket)   { wiiu_atomic_lock(bucket); }
ACNH_ALWAYS_INLINE void t23_bucket_unlock(uint32_t bucket) { wiiu_atomic_unlock(bucket); }
#else
static volatile uint32_t s_t23_standalone_locks[64];
static inline void t23_bucket_lock(uint32_t bucket) {
    volatile uint32_t *lk = &s_t23_standalone_locks[bucket & 63u];
    while (__atomic_exchange_n(lk, 1u, __ATOMIC_ACQUIRE) != 0u) {
    }
}
static inline void t23_bucket_unlock(uint32_t bucket) {
    __atomic_store_n(&s_t23_standalone_locks[bucket & 63u], 0u, __ATOMIC_RELEASE);
}
#endif

ACNH_ALWAYS_INLINE uint32_t t23_core_idx(void) {
#if !defined(GAME_HOT_HLE_STANDALONE) && defined(__WIIU__)
    return (uint32_t)(wiiu_current_core() & 3u);
#else
    return 0u;
#endif
}

ACNH_ALWAYS_INLINE int t23_va_ok(uint64_t va, uint64_t len) {
#if !defined(GAME_HOT_HLE_STANDALONE) && defined(ACNH_RT_HAS_GUEST_VA_OK)
    return (len <= 0xFFFFFFFFull) ? guest_va_ok(va, (uint32_t)len) : 0;
#elif !defined(GAME_HOT_HLE_STANDALONE) && defined(GUEST_LO) && defined(GUEST_HI)
    return (va >= GUEST_LO && len <= GUEST_HI && va <= GUEST_HI - len &&
            (g_guest_arena_size == 0u || (va - GUEST_LO) + len <= (uint64_t)g_guest_arena_size));
#else
    return (va >= 0x03200000ull && len <= 0x37800000ull && va <= 0x37800000ull - len);
#endif
}

ACNH_ALWAYS_INLINE uint32_t t23_heap_epoch(void) {
#if !defined(GAME_HOT_HLE_STANDALONE) && defined(ACNH_RT_HAS_HEAP_EPOCH)
    return rt_heap_destroy_epoch();
#else
    return 1u;
#endif
}

ACNH_ALWAYS_INLINE bool t23_dispatch_valid(uint64_t fn) {
#if !defined(GAME_HOT_HLE_STANDALONE) && defined(ACNH_RT_HAS_HEAP_EPOCH)
    return (fn != 0ull && dispatch_lookup(fn) != NULL);
#else
    return (fn != 0ull);
#endif
}
#endif

void hle_game_017cbcc0(Cpu *c);

// Forward declarations for cross-references inside this TU
void hle_game_010317f0(Cpu *c);
void hle_game_017cbe60(Cpu *c);
void hle_game_010b2730(Cpu *c);
void hle_game_02f5ec70(Cpu *c);
void hle_game_026681b0(Cpu *c);
// Wave Q8 Rank 6 Player P1 COLD sub-callees (7 PCs)
void hle_game_01e25d00(Cpu *c);
void hle_game_01e869d0(Cpu *c);
void hle_game_01e6f3f0(Cpu *c);
void hle_game_01e70e10(Cpu *c);
void hle_game_01e254a0(Cpu *c);
void hle_game_01e25980(Cpu *c);
void hle_game_01fefcb0(Cpu *c);

// ============================================================================
// Common endian-safe memory, float, and dispatch helpers
// ============================================================================

ACNH_ALWAYS_INLINE uint8_t  m_ld8(const uint8_t *m, uint32_t a)   { return le_ld8(m + a); }
ACNH_ALWAYS_INLINE uint16_t m_ld16(const uint8_t *m, uint32_t a)  { return le_ld16(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ld32(const uint8_t *m, uint32_t a)  { return le_ld32_off(m, a); }
ACNH_ALWAYS_INLINE uint64_t m_ld64(const uint8_t *m, uint32_t a)  { return le_ld64_off(m, a); }
ACNH_ALWAYS_INLINE uint32_t m_ldp32(const uint8_t *m, uint32_t a) { return le_ld32_off(m, a); }
ACNH_ALWAYS_INLINE float    m_ldf32(const uint8_t *m, uint32_t a) { return le_ldf32(m + a); }

ACNH_ALWAYS_INLINE void m_st8(uint8_t *m, uint32_t a, uint8_t v)   { le_st8(m + a, v); }
ACNH_ALWAYS_INLINE void m_st16(uint8_t *m, uint32_t a, uint16_t v) { le_st16(m + a, v); }
ACNH_ALWAYS_INLINE void m_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32_off(m, a, v); }
ACNH_ALWAYS_INLINE void m_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64_off(m, a, v); }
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
ACNH_ALWAYS_INLINE void t23_call_0103fa40(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_0103fa40(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t23_call_01bc8790(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_01bc8790(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t23_call_017cbcc0(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_017cbcc0(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t23_call_0103fef0(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_0103fef0(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t23_call_017cc070(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_017cc070(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t23_call_02ab6ad0(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_02ab6ad0(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t23_call_02ab7990(Cpu *c, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_02ab7990(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t23_call_hle(Cpu *c, void (*fn)(Cpu *), uint64_t addr, uint64_t ret_lr) {
    (void)addr;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}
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
ACNH_ALWAYS_INLINE void t23_call_0103fa40(Cpu *c, uint64_t ret_lr) { t23_call(c, 0x0103fa40ull, ret_lr); }
ACNH_ALWAYS_INLINE void t23_call_01bc8790(Cpu *c, uint64_t ret_lr) { t23_call(c, 0x01bc8790ull, ret_lr); }
ACNH_ALWAYS_INLINE void t23_call_017cbcc0(Cpu *c, uint64_t ret_lr) { t23_call(c, 0x017cbcc0ull, ret_lr); }
ACNH_ALWAYS_INLINE void t23_call_0103fef0(Cpu *c, uint64_t ret_lr) { t23_call(c, 0x0103fef0ull, ret_lr); }
ACNH_ALWAYS_INLINE void t23_call_017cc070(Cpu *c, uint64_t ret_lr) { t23_call(c, 0x017cc070ull, ret_lr); }
ACNH_ALWAYS_INLINE void t23_call_02ab6ad0(Cpu *c, uint64_t ret_lr) { t23_call(c, 0x02ab6ad0ull, ret_lr); }
ACNH_ALWAYS_INLINE void t23_call_02ab7990(Cpu *c, uint64_t ret_lr) { t23_call(c, 0x02ab7990ull, ret_lr); }
#define t23_call_hle(c, fn, addr, ret_lr) t23_call((c), (addr), (ret_lr))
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

#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q4 R1 + Wave Q14.2 Cut #3: Per-core seqlock-protected validated ClothComponent
// target-actor + RTTI component cache. Keyed by (x19, w9_id, owner_230); skips per-frame
// 0x0103fef0 + target RTTI + component-list RTTI walk even across worker-core migration!
typedef struct {
    uint32_t seq;
    uint32_t heap_epoch;
    uint32_t x19;
    uint32_t w9_id;
    uint32_t owner_230;
    uint32_t target_actor;
    uint32_t target_vt;
    uint32_t comp60_va;
    uint32_t comp60_vt;
    uint32_t list_first;
    uint32_t matched_comp;
    uint32_t matched_comp_vt;
    uint32_t mgr_270;
    uint32_t mgr_5d0;
    uint32_t valid;
} T23ClothTargetCacheEnt;

static T23ClothTargetCacheEnt s_t23_cloth_target_cache[4][64];

static inline bool t23_cloth_target_ent_valid(const uint8_t *m, const T23ClothTargetCacheEnt *e,
                                              uint32_t cur_epoch, uint32_t x19, uint32_t w9_id,
                                              uint32_t owner_230, uint32_t actor_mgr,
                                              uint32_t cur_m270) {
    if (e->valid == 0u || e->heap_epoch != cur_epoch ||
        e->x19 != x19 || e->w9_id != w9_id || e->owner_230 != owner_230) {
        return false;
    }
    if (!(cur_m270 <= 3u || cur_m270 == 0xffffffffu) || !t23_va_ok(actor_mgr, 0x5e0u)) {
        return false;
    }
    if (m_ld32(m, actor_mgr + 0x5d0u) != e->mgr_5d0 ||
        !t23_va_ok(e->target_actor, 0x250u) ||
        (m_ld32(m, e->target_actor + 0x248u) & 2u) != 0u ||
        m_ld32(m, e->target_actor + 0x230u) != w9_id ||
        m_ld32(m, e->target_actor + 0x150u) != 1u ||
        m_ldp32(m, e->target_actor) != e->target_vt ||
        m_ldp32(m, e->target_actor + 0xb0u) != e->list_first) {
        return false;
    }
    if (e->comp60_va == 0u ||
        m_ldp32(m, e->target_actor + 0x60u) != e->comp60_va ||
        !t23_va_ok(e->comp60_va, 8u) ||
        m_ldp32(m, e->comp60_va) != e->comp60_vt ||
        !t23_va_ok(e->comp60_vt, 0x168u)) {
        return false;
    }
    uint32_t mc = e->matched_comp;
    if (mc != 0u && (!t23_va_ok(mc, 0x290u) || m_ldp32(m, mc) != e->matched_comp_vt)) {
        return false;
    }
    return true;
}

static inline bool t23_cloth_target_cache_lookup(const uint8_t *m, uint32_t x19, uint32_t w9_id,
                                                 uint32_t owner_230, uint32_t core, uint32_t cidx,
                                                 uint32_t actor_mgr, uint32_t cur_m270,
                                                 T23ClothTargetCacheEnt *out) {
    uint32_t cur_epoch = t23_heap_epoch();
    const T23ClothTargetCacheEnt *local = &s_t23_cloth_target_cache[core][cidx];
    if (t23_cloth_target_ent_valid(m, local, cur_epoch, x19, w9_id, owner_230, actor_mgr, cur_m270)) {
        *out = *local;
        return true;
    }
    // Cross-core tear-free seqlock scan across sibling worker cores (0..2) so core migration
    // between sim and reproject frames NEVER drops coupled PlayerParts/NpcParts parent_cloth!
    for (uint32_t oc = 0u; oc < 3u; oc++) {
        if (oc == core) continue;
        const T23ClothTargetCacheEnt *cand = &s_t23_cloth_target_cache[oc][cidx];
        uint32_t s0 = __atomic_load_n(&cand->seq, __ATOMIC_ACQUIRE);
        if (s0 == 0u || (s0 & 1u) != 0u) continue;
        T23ClothTargetCacheEnt snap = *cand;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&cand->seq, __ATOMIC_ACQUIRE) != s0) continue;
        if (t23_cloth_target_ent_valid(m, &snap, cur_epoch, x19, w9_id, owner_230, actor_mgr, cur_m270)) {
            *out = snap;
            return true;
        }
    }
    return false;
}

// Wave Q14.2 Cut #3: Strictly proven-exact negative lookup against ActorMap (matching 0x0103fef0
// allow_dead=0). Returns true ONLY when 0x0103fef0 + component walk is mathematically guaranteed
// to yield parent_cloth == 0 (never guesses when target_actor could carry a ClothComponent!).
static inline bool t23_cloth_target_proven_no_parent(const uint8_t *m, uint32_t actor_mgr,
                                                     uint32_t cur_m270, uint32_t w9_id,
                                                     uint32_t owner_230) {
    if (!t23_va_ok(actor_mgr, 0x5e0u)) return false;
    uint32_t map_va = m_ldp32(m, actor_mgr + 0x1c0u);
    if (!t23_va_ok(map_va, 16u)) return false;
    uint32_t arr = m_ldp32(m, map_va + 8u);
    uint32_t slot = (w9_id >> 20) & 0xfffu;
    if (!t23_va_ok(arr + (slot << 3), 8u)) return false;
    uint64_t tgt64 = m_ld64(m, arr + (slot << 3));
    if (tgt64 == 0ull) return true;
    if (!t23_va_ok(tgt64, 0x250u)) return false;
    uint32_t tgt = (uint32_t)tgt64;
    if ((m_ld32(m, tgt + 0x248u) & 2u) != 0u || m_ld32(m, tgt + 0x230u) != w9_id) {
        return true; // 0x0103fef0 returns target_actor == 0
    }
    if (m_ld32(m, tgt + 0x150u) != 1u) {
        return true; // 0x0103fef0 sets sp+0x18 = 0
    }
    if (m_ldp32(m, tgt + 0xb0u) == tgt + 0xa8u) {
        return true; // Empty component list -> x20_arg3 == 0
    }
    if (cur_m270 != 0xffffffffu && cur_m270 != 1u && w9_id != owner_230) {
        if (owner_230 == 0u) return true;
        uint32_t cslot = (owner_230 >> 20) & 0xfffu;
        if (!t23_va_ok(arr + (cslot << 3), 8u)) return false;
        uint64_t cal64 = m_ld64(m, arr + (cslot << 3));
        if (cal64 == 0ull) return true;
        if (!t23_va_ok(cal64, 0x250u)) return false;
        uint32_t cal = (uint32_t)cal64;
        if ((m_ld32(m, cal + 0x248u) & 2u) != 0u ||
            m_ld32(m, cal + 0x230u) != owner_230 ||
            m_ld32(m, cal + 0x24cu) == m_ld32(m, tgt + 0x24cu)) {
            return true; // 0x0103fef0 sets sp+0x1a = 0
        }
    }
    return false;
}
#endif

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

    // Wave M V2 + Wave Q14 Rank 1 + Wave Q14.2 Cut #3: Pre-skip 0x02f5fb80 (and run exact 30 Hz
    // 0x02f5fa00 flag_w2=1 rigid root-bone reprojection when player_reproject_15hz /
    // npc_rigid_reproject / npc_far_160!) BEFORE 0x0103fef0 + RTTI + component-list walk + vfn+0x160
    // when count == 1! Cross-core seqlock cache + proven-exact ActorMap negative proof resolve
    // fast_parent_cloth cleanly without ever guessing coupled hair/shirt parent_cloth!
#ifndef GAME_HOT_HLE_STANDALONE
    if (m_ld8(m, x19 + 0x33bu) == 0u && m_ld8(m, x19 + 0x33cu) == 0u) {
        float    fast_dt           = m_ldf32(m, 0x039d4f84u);
        uint32_t fast_w9_id        = m_ld32(m, x19 + 0x2f8u);
        uint64_t fast_parent_cloth = 0ull;
        bool     fast_parent_known = (fast_w9_id == 0u);
        if (!fast_parent_known) {
            uint32_t owner_230 = m_ld32(m, actor_owner + 0x230u);
            uint32_t core      = t23_core_idx();
            uint32_t cidx      = ((x19 >> 5) ^ (x19 >> 11) ^ fast_w9_id) & 63u;
            uint32_t mgr_slot  = m_ldp32(m, 0x042d0de0u);
            uint32_t actor_mgr = (t23_va_ok(mgr_slot, 8u)) ? m_ldp32(m, mgr_slot) : 0u;
            uint32_t cur_m270  = (t23_va_ok(actor_mgr, 0x5e0u)) ? m_ld32(m, actor_mgr + 0x270u) : 0xdeadbeefu;
            T23ClothTargetCacheEnt hit;
            if (t23_cloth_target_cache_lookup(m, x19, fast_w9_id, owner_230, core, cidx,
                                              actor_mgr, cur_m270, &hit)) {
                fast_parent_cloth = (hit.matched_comp != 0u) ? m_ld64(m, hit.matched_comp + 0x288u) : 0ull;
                fast_parent_known = true;
            } else if (t23_cloth_target_proven_no_parent(m, actor_mgr, cur_m270, fast_w9_id, owner_230)) {
                fast_parent_cloth = 0ull;
                fast_parent_known = true;
            }
        }
        if (acnh_perf_try_skip_phive_cloth_fast_cpu(c, (uint64_t)cloth, (uint64_t)x23, fast_dt,
                                                    fast_parent_cloth, fast_parent_known)) {
            m_st16(m, x19 + 0x33bu, 0u);
            return;
        }
    }
#endif

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x90ull);
    c->sp = (uint64_t)sp;

    uint32_t w24_idx = (m_ld8(m, x19 + 0x33bu) == 0u) ? 1u : 0u;
    uint32_t w9_id   = m_ld32(m, x19 + 0x2f8u);

    uint64_t x21_arg2 = 0ull;
    uint64_t x20_arg3 = 0ull;

    if (w9_id != 0u) {
        uint32_t owner_230 = m_ld32(m, actor_owner + 0x230u);
#ifndef GAME_HOT_HLE_STANDALONE
        uint32_t core = t23_core_idx();
        uint32_t cidx = ((x19 >> 5) ^ (x19 >> 11) ^ w9_id) & 63u;
        T23ClothTargetCacheEnt *cent = &s_t23_cloth_target_cache[core][cidx];
        uint32_t mgr_slot = m_ldp32(m, 0x042d0de0u);
        uint32_t actor_mgr = (t23_va_ok(mgr_slot, 8u)) ? m_ldp32(m, mgr_slot) : 0u;
        uint32_t cur_m270 = (t23_va_ok(actor_mgr, 0x5e0u)) ? m_ld32(m, actor_mgr + 0x270u) : 0xdeadbeefu;
        // Wave Q8 Rank 8 + Wave Q14.2 Cut #3: Accept any valid phase state (<=3 or -1) and scan
        // sibling worker cores via lock-free seqlock so core migration never thrashes target lookup!
        T23ClothTargetCacheEnt hit2;
        if (t23_cloth_target_cache_lookup(m, x19, w9_id, owner_230, core, cidx,
                                          actor_mgr, cur_m270, &hit2)) {
            uint32_t comp60 = m_ldp32(m, hit2.target_actor + 0x60u);
            if (__builtin_expect(comp60 == hit2.comp60_va && t23_va_ok(comp60, 8u), 1)) {
                uint32_t c_vt = m_ldp32(m, comp60);
                if (__builtin_expect(c_vt == hit2.comp60_vt && t23_va_ok(c_vt, 0x168u), 1)) {
                    uint64_t c_fn = m_ld64(m, c_vt + 0x160u);
                    if (__builtin_expect(t23_dispatch_valid(c_fn), 1)) {
                        if (hit2.matched_comp != 0u) {
                            x20_arg3 = m_ld64(m, hit2.matched_comp + 0x288u);
                        }
                        x21_arg2 = (uint64_t)(x19 + 0x2fcu);
                        c->x[0] = (uint64_t)comp60;
                        c->x[1] = x21_arg2;
                        t23_call(c, c_fn, 0x0103199cull);
                        goto t23_cloth_target_done;
                    }
                }
            }
            cent->valid = 0u;
        }
#endif
        m_st32(m, sp + 0x28u, owner_230);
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
#ifndef GAME_HOT_HLE_STANDALONE
                uint32_t found_comp    = 0u;
                uint32_t found_comp_vt = 0u;
#endif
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
#ifndef GAME_HOT_HLE_STANDALONE
                            found_comp    = cur;
                            found_comp_vt = cur_vt;
#endif
                            break;
                        }
                        uint32_t next_node = m_ldp32(m, (uint32_t)((int32_t)cur + off_bc) + 8u);
                        cur = (uint32_t)((int32_t)next_node - off_bc);
                    } while (cur != end_obj);
                }

                uint32_t actor2 = m_ldp32(m, sp + 0x10u);
                uint32_t comp60 = m_ldp32(m, actor2 + 0x60u);
#ifndef GAME_HOT_HLE_STANDALONE
                if (actor2 == actor &&
                    t23_va_ok(actor_mgr, 0x5e0u) &&
                    t23_va_ok(actor2, 0x250u) &&
                    (m_ld32(m, actor2 + 0x248u) & 2u) == 0u &&
                    m_ld32(m, actor2 + 0x230u) == w9_id &&
                    m_ld32(m, actor2 + 0x150u) == 1u &&
                    comp60 != 0u && t23_va_ok(comp60, 8u)) {
                    uint32_t c_vt_chk = m_ldp32(m, comp60);
                    uint32_t m270 = m_ld32(m, actor_mgr + 0x270u);
                    if (t23_va_ok(c_vt_chk, 0x168u) &&
                        (m270 <= 3u || m270 == 0xffffffffu)) {
                        uint32_t fill_epoch = t23_heap_epoch();
                        uint32_t seq_v = cent->seq;
                        __atomic_store_n(&cent->seq, seq_v + 1u, __ATOMIC_RELEASE);
                        __atomic_thread_fence(__ATOMIC_RELEASE);
                        cent->heap_epoch      = fill_epoch;
                        cent->x19             = x19;
                        cent->w9_id           = w9_id;
                        cent->owner_230       = owner_230;
                        cent->target_actor    = actor2;
                        cent->target_vt       = m_ldp32(m, actor2);
                        cent->comp60_va       = comp60;
                        cent->comp60_vt       = c_vt_chk;
                        cent->list_first      = node;
                        cent->matched_comp    = found_comp;
                        cent->matched_comp_vt = found_comp_vt;
                        cent->mgr_270         = m270;
                        cent->mgr_5d0         = m_ld32(m, actor_mgr + 0x5d0u);
                        cent->valid           = 1u;
                        uint32_t next_seq     = seq_v + 2u;
                        if (next_seq == 0u) next_seq = 2u;
                        __atomic_store_n(&cent->seq, next_seq, __ATOMIC_RELEASE);
                    }
                }
                if (t23_va_ok(comp60, 8u)) {
                    uint32_t c_vt = m_ldp32(m, comp60);
                    if (t23_va_ok(c_vt, 0x168u)) {
                        uint64_t c_fn = m_ld64(m, c_vt + 0x160u);
                        if (t23_dispatch_valid(c_fn)) {
                            x21_arg2 = (uint64_t)(x19 + 0x2fcu);
                            c->x[0] = (uint64_t)comp60;
                            c->x[1] = x21_arg2;
                            t23_call(c, c_fn, 0x0103199cull);
                        }
                    }
                }
#else
                uint32_t c_vt   = m_ldp32(m, comp60);
                uint64_t c_fn   = m_ld64(m, c_vt + 0x160u);
                x21_arg2 = (uint64_t)(x19 + 0x2fcu);
                c->x[0] = (uint64_t)comp60;
                c->x[1] = x21_arg2;
                t23_call(c, c_fn, 0x0103199cull);
#endif
            }
        }
        // 0x01040040 is 1-insn `ret` no-op (skipped)
#ifndef GAME_HOT_HLE_STANDALONE
t23_cloth_target_done:;
#endif
    }

    float    dt    = m_ldf32(m, 0x039d4f80u + (w24_idx << 2));
    uint32_t count = (m_ld8(m, x19 + 0x33cu) != 0u) ? 10u : 1u;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
    acnh_perf_set_phive_cloth_mc_hint(x23);
#endif
    for (uint32_t i = 0u; i < count; i++) {
        c->x[0] = m_ld64(m, x19 + 0x288u);
        c->x[1] = m_ld64(m, x23 + 0x8a8u);
        v_set_f32_zero_hi(c, 0u, dt);
        c->x[2] = x21_arg2;
        c->x[3] = x20_arg3;
        // Must go through t23_call so acnh_perf_hooks::hle_perf_phive_cloth_calc runs!
        t23_call(c, 0x02f5fb80ull, 0x010319d4ull);
    }
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
    acnh_perf_set_phive_cloth_mc_hint(0u);
#endif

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

    bool skip_wind = false;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
    // Wave L WL-P23-2b: When the upcoming 0x02f5fb80 PhiveCloth::calc call will skip
    // (and wind config binding [cloth+0xc0] == [x19+0x298] is unchanged & not a settle loop),
    // skip building the 16-entry FreeList + calling 0x010b2730 + 0x02f5fb90.
    // Still calls 0x010317f0 -> 0x02f5fb80 so cadence/banked-dt/skip stats stay 100% exact!
    if (t23_va_ok((uint64_t)x19, 0x340u) &&
        t23_va_ok((uint64_t)cloth, 0xc8u) &&
        m_ld8(m, x19 + 0x33bu) == 0u &&
        m_ld8(m, x19 + 0x33cu) == 0u &&
        m_ld64(m, cloth + 0xc0u) == m_ld64(m, x19 + 0x298u) &&
        t23_va_ok((uint64_t)actor0, 0x68u)) {
        uint64_t mc_obj = m_ld64(m, actor0 + 0x60u);
        if (mc_obj != 0ull && acnh_perf_will_skip_phive_cloth(m, (uint64_t)cloth, mc_obj)) {
            skip_wind = true;
        }
    }
#endif

    if (!skip_wind && m_ldp32(m, x19 + 0x298u) != 0u) {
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
#ifndef GAME_HOT_HLE_STANDALONE
            // Wave Q8 Rank 8: Fast-path zero active local wind volumes (wind_mgr + 8 == 0) —
            // 0x010b2730 -> 0x010b2780 returns 0 immediately at 0x010b27d0! Skip 16-node FreeList
            // stack init + sphere query dispatch completely!
            uint32_t wind_mgr_q = m_ldp32(m, m_ldp32(m, 0x042d1a40u));
            int      has_wind_q = (wind_mgr_q != 0u && t23_va_ok((uint64_t)wind_mgr_q, 0x10u) &&
                                   m_ld32(m, wind_mgr_q + 8u) != 0u) ? 1 : 0;
            if (comp60 != 0u && has_wind_q) {
#else
            if (comp60 != 0u) {
#endif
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
                t23_call_hle(c, hle_game_010b2730, 0x010b2730ull, 0x01031254ull);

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

#ifndef GAME_HOT_HLE_STANDALONE
// Wave M M4: Per-core 16-entry (handle, caller_id, frame, mgr_ph_st) cache for 0x0103fef0
// inside 0x010345a0 (zero locks, live-verifies actor handle & state==1 on every hit!).
typedef struct {
    uint32_t heap_epoch;
    uint32_t handle;
    uint32_t caller_id;
    uint32_t frame;
    uint32_t mgr_ph_st;
    uint32_t actor_va;
    uint32_t actor_vtbl;
    uint32_t owner_vtbl;
    uint8_t  sp8;
    uint8_t  sp10;
    uint16_t pad;
} T23AttachActorCache;

static T23AttachActorCache s_t23_attach_actor_cache[4][16];

ACNH_ALWAYS_INLINE bool t23_xf_has_pure_setters(const uint8_t *m, uint32_t xf) {
    if (!t23_va_ok((uint64_t)xf, 0x2c0u)) return false;
    uint64_t vt = m_ld64(m, xf);
    if (!t23_va_ok(vt, 0x150u)) return false;
    uint32_t vt32 = (uint32_t)vt;
    uint64_t fn100 = m_ld64(m, vt32 + 0x100u);
    uint64_t fn148 = m_ld64(m, vt32 + 0x148u);
    if (fn148 != 0x01026260ull) return false;
    if (fn100 != 0x0102ea50ull && fn100 != 0x01db4f70ull) return false;
    uint64_t f108 = m_ld64(m, vt32 + 0x108u);
    uint64_t f110 = m_ld64(m, vt32 + 0x110u);
    uint64_t f118 = m_ld64(m, vt32 + 0x118u);
    return ((f108 == 0x0102eab0ull || f108 == 0x01db4f80ull) &&
            (f110 == 0x0102eac0ull || f110 == 0x01db4f90ull) &&
            (f118 == 0x0102ead0ull || f118 == 0x01db4fa0ull));
}
#endif

// Inlined 0x010345a0(self) (68 insns)
static void t23_helper_010345a0(Cpu *c, uint32_t x19) {
    uint8_t *m = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)sp;

    uint32_t p48 = m_ldp32(m, x19 + 0x48u);
    uint32_t tgt_id = m_ld32(m, x19 + 0x948u);
    if (tgt_id == 0u) {
        tgt_id = m_ld32(m, p48 + 0x234u);
        m_st32(m, x19 + 0x948u, tgt_id);
    }
    uint32_t caller_id = m_ld32(m, p48 + 0x230u);
    m_st32(m, sp + 0x18u, caller_id);

    uint32_t actor = 0u;
    uint8_t  sp8   = 0u;
    uint8_t  sp10  = 0u;

#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t cur_epoch  = t23_heap_epoch();
    uint32_t owner_vtbl = t23_va_ok((uint64_t)p48, 8u) ? m_ldp32(m, p48) : 0u;
    uint32_t cur_frame  = acnh_perf_get_frame_count32();
    uint32_t mgr_ph_st  = 0xffffffffu;
    bool     cache_ok   = false;
    if (cur_frame != 0u && tgt_id != 0u && owner_vtbl != 0u) {
        uint64_t mgr_pp = m_ld64(m, 0x042d0de0u);
        if (t23_va_ok(mgr_pp, 8u)) {
            uint64_t mgr = m_ld64(m, (uint32_t)mgr_pp);
            if (t23_va_ok(mgr, 0x5d4u)) {
                uint32_t ph = m_ld32(m, (uint32_t)mgr + 0x270u);
                uint32_t st = m_ld32(m, (uint32_t)mgr + 0x5d0u);
                mgr_ph_st = ((ph & 0xffffu) << 16) | (st & 0xffffu);
                cache_ok = true;
            }
        }
    }
    bool cache_hit = false;
    T23AttachActorCache *ce = NULL;
    if (cache_ok) {
        uint32_t core = t23_core_idx();
        uint32_t slot = ((tgt_id * 0x9e3779b1u) ^ caller_id) & 15u;
        ce = &s_t23_attach_actor_cache[core][slot];
        if (ce->heap_epoch == cur_epoch &&
            ce->frame == cur_frame && ce->handle == tgt_id &&
            ce->caller_id == caller_id && ce->mgr_ph_st == mgr_ph_st &&
            ce->owner_vtbl == owner_vtbl &&
            ce->actor_va != 0u && t23_va_ok((uint64_t)ce->actor_va, 0x250u) &&
            (m_ld32(m, ce->actor_va + 0x248u) & 2u) == 0u &&
            m_ldp32(m, ce->actor_va) == ce->actor_vtbl &&
            m_ld32(m, ce->actor_va + 0x230u) == tgt_id &&
            ((m_ld32(m, ce->actor_va + 0x150u) == 1u) ? 1u : 0u) == ce->sp8) {
            actor = ce->actor_va;
            sp8   = ce->sp8;
            sp10  = ce->sp10;
            cache_hit = true;
        }
    }
    if (!cache_hit)
#endif
    {
        c->x[0] = (uint64_t)sp;
        c->x[1] = (uint64_t)(x19 + 0x948u);
        c->x[2] = (uint64_t)(sp + 0x18u);
        c->x[3] = 0ull;
        t23_call_0103fef0(c, 0x010345f0ull);

        actor = m_ldp32(m, sp);
        sp8   = m_ld8(m, sp + 8u);
        sp10  = m_ld8(m, sp + 0xau);
#ifndef GAME_HOT_HLE_STANDALONE
        if (ce != NULL && actor != 0u &&
            t23_heap_epoch() == cur_epoch &&
            t23_va_ok((uint64_t)actor, 0x250u) &&
            (m_ld32(m, actor + 0x248u) & 2u) == 0u) {
            ce->heap_epoch = cur_epoch;
            ce->handle     = tgt_id;
            ce->caller_id  = caller_id;
            ce->frame      = cur_frame;
            ce->mgr_ph_st  = mgr_ph_st;
            ce->actor_va   = actor;
            ce->actor_vtbl = m_ldp32(m, actor);
            ce->owner_vtbl = owner_vtbl;
            ce->sp8        = sp8;
            ce->sp10       = sp10;
        }
#endif
    }

    if (actor != 0u && sp8 != 0u && sp10 != 0u) {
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

#ifndef GAME_HOT_HLE_STANDALONE
                                if (__builtin_expect(t23_xf_has_pure_setters(m, x22), 1)) {
                                    m_st32(m, x22 + 0x278u, m_ld32(m, x23 + 0x278u));
                                    m_st32(m, x22 + 0x27cu, m_ld32(m, x23 + 0x27cu));
                                    m_st32(m, x22 + 0x280u, m_ld32(m, x23 + 0x280u));
                                    m_st32(m, x22 + 0x2b0u, m_ld32(m, x23 + 0x2b0u));
                                    m_st32(m, x22 + 0x2b4u, m_ld32(m, x23 + 0x2b4u));
                                    m_st32(m, x22 + 0x2b8u, m_ld32(m, x23 + 0x2b8u));
                                } else
#endif
                                {
                                    uint64_t fn100 = m_ld64(m, m_ldp32(m, x22) + 0x100u);
                                    c->x[0] = (uint64_t)x22;
                                    c->x[1] = (uint64_t)(x23 + 0x278u);
                                    t23_call(c, fn100, 0x0103465cull);

                                    uint64_t fn148 = m_ld64(m, m_ldp32(m, x22) + 0x148u);
                                    c->x[0] = (uint64_t)x22;
                                    c->x[1] = (uint64_t)(x23 + 0x2b0u);
                                    t23_call(c, fn148, 0x01034670ull);
                                }

                                m_st64(m, x22 + 0x2a0u, x24);
                                m_st32(m, x22 + 0x2a8u, w25);
                            }
                            bool inhibit_stagger = acnh_perf_model_forbids_skel_stagger(
                                m, (uint64_t)x21, (uint64_t)s60);
                            if (inhibit_stagger) {
                                acnh_perf_skel_stagger_inhibit_push();
                            }
                            c->x[0] = (uint64_t)(x19 + 0x950u);
                            c->x[1] = (uint64_t)x20;
                            c->x[2] = (uint64_t)x21;
                            c->x[3] = (uint64_t)m_ld8(m, x19 + 0xdb0u);
                            t23_call_hle(c, hle_game_026681b0, 0x026681b0ull, 0x0103468cull);
                            if (inhibit_stagger) {
                                acnh_perf_skel_stagger_inhibit_pop();
                            }
                        }
                    }
                }
            }
        }
    }
    // 0x01040040 is 1-insn `ret` no-op (skipped)
    c->sp = saved_sp;
}

// ============================================================================
// 3b. 0x017cbcc0 (102 insns): AttachModelComponent::ensureBoneBinding
//     Ultra-hot 2-insn fast-path when [self + 0xdd0] != 0 (already bound)!
// ============================================================================
ACNH_HOT void hle_game_017cbcc0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    if (__builtin_expect(m_ld8(m, x19 + 0xdd0u) != 0u, 1)) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x40ull);
    c->sp             = (uint64_t)sp;

    if (m_ld64(m, x19 + 0xdc0u) == 0ull) {
        uint32_t p48 = m_ldp32(m, x19 + 0x48u);
        m_st32(m, sp + 0x18u, m_ld32(m, p48 + 0x230u));
        c->x[0] = (uint64_t)sp;
        c->x[1] = (uint64_t)(x19 + 0x948u);
        c->x[2] = (uint64_t)(sp + 0x18u);
        c->x[3] = 0ull;
        t23_call_0103fef0(c, 0x017cbd48ull);

        uint32_t actor = m_ldp32(m, sp);
        if (actor != 0u && m_ld8(m, sp + 8u) != 0u && m_ld8(m, sp + 0xau) != 0u) {
            uint32_t a60 = m_ldp32(m, actor + 0x60u);
            if (a60 != 0u) {
                m_st64(m, x19 + 0xdc0u, m_ld64(m, a60 + 0x8a8u));
            }
        }
        // 0x01040040(sp) is 1-insn `ret` no-op (skipped)
    }

    uint64_t mdl8 = m_ld64(m, x19 + 0xdc8u);
    if (mdl8 == 0ull) {
        uint32_t p48 = m_ldp32(m, x19 + 0x48u);
        uint32_t p60 = m_ldp32(m, p48 + 0x60u);
        if (p60 != 0u) {
            mdl8 = m_ld64(m, p60 + 0x8a8u);
            m_st64(m, x19 + 0xdc8u, mdl8);
        }
    }

    uint64_t x20 = m_ld64(m, x19 + 0xdc0u);
    if (x20 == 0ull) {
        m_st8(m, x19 + 0xdd0u, 0u);
        c->sp = saved_sp;
        return;
    }

    m_st8(m, x19 + 0xdd0u, (mdl8 != 0ull) ? 1u : 0u);
    if (mdl8 == 0ull) {
        c->sp = saved_sp;
        return;
    }

    uint64_t vt_ss = m_ld64(m, 0x042d0668u) + 0x10ull;

    // 1st bone lookup -> [x19 + 0xdb8]
    t23_call_017cc070(c, 0x017cbd9cull);
    uint64_t s1 = m_ld64(m, (uint32_t)c->x[0] + 0x10u);
    m_st64(m, sp + 0u, vt_ss);
    m_st64(m, sp + 8u, s1);
    c->x[0] = x20;
    c->x[1] = (uint64_t)sp;
    t23_call_02ab6ad0(c, 0x017cbdbcull);
    m_st32(m, x19 + 0xdb8u, (uint32_t)c->x[0]);

    // 2nd bone lookup -> [x19 + 0xdb4]
    x20 = m_ld64(m, x19 + 0xdc0u);
    t23_call_017cc070(c, 0x017cbdc8ull);
    uint64_t s2 = m_ld64(m, (uint32_t)c->x[0] + 8u);
    m_st64(m, sp + 0u, vt_ss);
    m_st64(m, sp + 8u, s2);
    c->x[0] = x20;
    c->x[1] = (uint64_t)sp;
    t23_call_02ab6ad0(c, 0x017cbddcull);
    m_st32(m, x19 + 0xdb4u, (uint32_t)c->x[0]);

    // 3rd bone lookup -> [x19 + 0xdbc]
    x20 = m_ld64(m, x19 + 0xdc8u);
    t23_call_017cc070(c, 0x017cbde8ull);
    uint64_t s3 = m_ld64(m, (uint32_t)c->x[0] + 0x10u);
    m_st64(m, sp + 0u, vt_ss);
    m_st64(m, sp + 8u, s3);
    c->x[0] = x20;
    c->x[1] = (uint64_t)sp;
    t23_call_02ab6ad0(c, 0x017cbdfcull);
    uint32_t w0 = (uint32_t)c->x[0];
    m_st32(m, x19 + 0xdbcu, w0);

    uint8_t valid = 0u;
    if ((int16_t)m_ld16(m, x19 + 0xdb8u) != -1 &&
        (int16_t)m_ld16(m, x19 + 0xdbau) != -1 &&
        (int16_t)m_ld16(m, x19 + 0xdb4u) != -1 &&
        (int16_t)m_ld16(m, x19 + 0xdb6u) != -1 &&
        ((~w0) & 0xffffu) != 0u &&
        w0 < 0xffff0000u) {
        valid = 1u;
    }
    m_st8(m, x19 + 0xdd1u, valid);
    c->sp = saved_sp;
}

// Fast-path inline of gsys::ModelNW::vfn_60 (0x02ad7820, 23 insns, pure bitwise transpose + scale copy)
ACNH_ALWAYS_INLINE void t23_fast_vfn60_02ad7820(uint8_t *m, uint32_t unit,
                                                uint32_t dst_mtx34, uint32_t dst_scale,
                                                int32_t bone_idx) {
    uint32_t skel = m_ldp32(m, unit + 0x110u);
    uint32_t arr  = m_ldp32(m, skel + 0x18u);
    uint32_t bp   = (uint32_t)((int64_t)arr + (int64_t)bone_idx * 0x60LL);
    for (uint32_t col = 0u; col < 4u; col++) {
        uint32_t cbase = bp + 0x20u + (col << 4);
        m_st32(m, dst_mtx34 + 0x00u + (col << 2), m_ld32(m, cbase + 0u));
        m_st32(m, dst_mtx34 + 0x10u + (col << 2), m_ld32(m, cbase + 4u));
        m_st32(m, dst_mtx34 + 0x20u + (col << 2), m_ld32(m, cbase + 8u));
    }
    m_st32(m, dst_scale + 0u, m_ld32(m, bp + 0x10u));
    m_st32(m, dst_scale + 4u, m_ld32(m, bp + 0x14u));
    m_st32(m, dst_scale + 8u, m_ld32(m, bp + 0x18u));
}

// Fast-path inline of gsys::ModelNW::vfn_48 (0x02ad76c0, 35 insns, pure bitwise transpose + dirty bit 0x20)
ACNH_ALWAYS_INLINE void t23_fast_vfn48_02ad76c0(uint8_t *m, uint32_t unit,
                                                uint32_t src_mtx34, uint32_t src_scale,
                                                int32_t bone_idx) {
    m_st8(m, unit + 0x2e0u, (uint8_t)(m_ld8(m, unit + 0x2e0u) | 0x20u));
    uint32_t skel = m_ldp32(m, unit + 0x110u);
    uint32_t arr  = m_ldp32(m, skel + 0x18u);
    uint32_t bp   = (uint32_t)((int64_t)arr + (int64_t)bone_idx * 0x60LL);
    for (uint32_t col = 0u; col < 4u; col++) {
        uint32_t cbase = bp + 0x20u + (col << 4);
        m_st32(m, cbase + 0u,  m_ld32(m, src_mtx34 + 0x00u + (col << 2)));
        m_st32(m, cbase + 4u,  m_ld32(m, src_mtx34 + 0x10u + (col << 2)));
        m_st32(m, cbase + 8u,  m_ld32(m, src_mtx34 + 0x20u + (col << 2)));
        m_st32(m, cbase + 12u, 0u);
    }
    m_st32(m, bp + 0x10u, m_ld32(m, src_scale + 0u));
    m_st32(m, bp + 0x14u, m_ld32(m, src_scale + 4u));
    m_st32(m, bp + 0x18u, m_ld32(m, src_scale + 8u));
    m_st32(m, bp + 0x00u, m_ld32(m, bp + 0x00u) & 0xf0ffffffu);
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
                t23_call_02ab7990(c, 0x02ab792cull);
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
                t23_call_02ab7990(c, 0x02ab7968ull);
            }
        }
    }
    m_st8(m, x19 + 0x280u, (uint8_t)(m_ld8(m, x19 + 0x280u) & 0xfeu));
}

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
// Wave N N3b: Relax AttachModel cb == 0 guard for PlayerPartsHair (040e6488),
// PlayerPartsTops (040e6920), and NpcPartsTops (040dd428) when cb is a standard
// ModelCalcCallback whose ONLY active post-skeleton slot is ClothComponent::calcPhase2
// (0x01030fe0 at slot 3 = cb+0x118) AND acnh_perf_will_skip_phive_cloth returns true!
// Caller MUST commit acnh_perf_try_skip_phive_cloth_fast(m, cloth_obj, mc_va, 1/30)
// before skipping so cloth pending_dt is 100% conserved!
static bool t23_attach_cb_idle_or_cloth_skip(const uint8_t *m, uint32_t m32, uint32_t mc_va,
                                             uint64_t *out_cloth_obj, uint32_t *out_cb32) {
    *out_cloth_obj = 0ull;
    *out_cb32      = 0u;
    uint64_t cb    = m_ld64(m, m32 + 0x58u);
    if (cb == 0ull) {
        return true;
    }
    if (!t23_va_ok(cb, 0x180u)) {
        return false;
    }
    uint32_t cb32    = (uint32_t)cb;
    uint64_t cb_vtbl = m_ld64(m, cb32);
    if (cb_vtbl != 0x0415a640ull && cb_vtbl != 0x0415a4a0ull && cb_vtbl != 0x040225f0ull) {
        return false;
    }
    // calcMid (0x026692a0) must be completely idle
    if (m_ld8(m, cb32 + 0x171u) != 0u) {
        return false;
    }
    if (m_ld8(m, cb32 + 0x172u) != 0u) {
        if (m_ld8(m, cb32 + 0x170u) == 0u) {
            return false;
        }
        for (uint32_t k = 0u; k < 4u; k++) {
            if (m_ld8(m, cb32 + 0x178u + k) != 0u &&
                m_ld64(m, cb32 + 0x38u + (k << 5)) != 0x0415a510ull) {
                return false;
            }
        }
    }
    if (cb_vtbl == 0x0415a4a0ull || cb_vtbl == 0x040225f0ull) {
        if (cb < 0xb8ull || !t23_va_ok(cb - 0xb8ull, 0x2bcu)) {
            return false;
        }
        if (m_ld8(m, cb32 - 0xb8u + 0xa4u) != 0u ||
            m_ld64(m, cb32 + 0x78u) != 0x0415a510ull) {
            return false;
        }
        for (uint32_t k = 0u; k < 4u; k++) {
            if (m_ld8(m, cb32 + 0x178u + k) != 0u &&
                m_ld64(m, cb32 + 0x180u + (k << 5)) != 0x0415a510ull) {
                return false;
            }
        }
    }
    // calcPost (0x026693b0): slots 0, 1, 2 must be unbound
    for (uint32_t k = 0u; k < 3u; k++) {
        if (m_ld8(m, cb32 + 0x178u + k) != 0u &&
            m_ld64(m, cb32 + 0xb8u + (k << 5)) != 0x0415a510ull) {
            return false;
        }
    }
    // Slot 3 (cb + 0x118): either unbound OR ClothComponent::calcPhase2 (0x01030fe0) that will skip!
    uint32_t dlg3 = cb32 + 0x118u;
    if (m_ld8(m, cb32 + 0x17bu) == 0u || m_ld64(m, dlg3) == 0x0415a510ull) {
        *out_cb32 = cb32;
        return true;
    }
    if (m_ld64(m, dlg3 + 0x10u) != 0x01030fe0ull || m_ld64(m, dlg3 + 0x18u) != 0ull) {
        return false;
    }
    uint64_t cc = m_ld64(m, dlg3 + 0x08u);
    if (!t23_va_ok(cc, 0x340u)) {
        return false;
    }
    uint32_t cc32 = (uint32_t)cc;
    // Never skip active settle loops!
    if (m_ld8(m, cc32 + 0x33bu) != 0u || m_ld8(m, cc32 + 0x33cu) != 0u) {
        return false;
    }
    uint64_t cloth_obj = m_ld64(m, cc32 + 0x288u);
    if (cloth_obj == 0ull) {
        *out_cb32 = cb32;
        return true;
    }
    if (!t23_va_ok(cloth_obj, 0xc8u)) {
        return false;
    }
    if (m_ld64(m, (uint32_t)cloth_obj + 0xc0u) != m_ld64(m, cc32 + 0x298u)) {
        return false;
    }
    if (!acnh_perf_will_skip_phive_cloth(m, cloth_obj, (uint64_t)mc_va)) {
        return false;
    }
    *out_cloth_obj = cloth_obj;
    *out_cb32      = cb32;
    return true;
}
#endif

ACNH_HOT void hle_game_017cbe60(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_I_HOOKS) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
    // Clear per-core static latch on entry so stale state from a previous model never leaks!
    acnh_perf_mark_attach_model_static(0u);
#endif

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_I_HOOKS)
    // Wave I W4 + Wave M M4: Close 0x017cbe60 AttachModelComponent::syncTransform msync bypass.
    // Only throttle once bone binding has completed ([x19+0xdd0] != 0).
    // Resolve parent_mc_va cleanly via [x19+0xdc0] (parent gsys::Model*) ->
    // anim_mgr ([+0x50]) -> mc_cb ([+0xc0], vtbl 0x04022558) -> parent_mc ([+0x08],
    // verified [parent_mc+0x8a8] == parent_mdl).
    uint32_t parent_mc_va = 0u;
    if (t23_va_ok((uint64_t)x19, 0xdd4u) && m_ld8(m, x19 + 0xdd0u) != 0u) {
        uint64_t parent_mdl = m_ld64(m, x19 + 0xdc0u);
        if (t23_va_ok(parent_mdl, 0x58u)) {
            uint64_t anim_mgr = m_ld64(m, (uint32_t)parent_mdl + 0x50u);
            if (t23_va_ok(anim_mgr, 0xc8u)) {
                uint64_t mc_cb = m_ld64(m, (uint32_t)anim_mgr + 0xc0u);
                if (t23_va_ok(mc_cb, 0x10u) && m_ld64(m, (uint32_t)mc_cb) == 0x04022558ull) {
                    uint64_t pmc = m_ld64(m, (uint32_t)mc_cb + 0x08u);
                    if (t23_va_ok(pmc, 0x900u) && m_ld64(m, (uint32_t)pmc + 0x8a8u) == parent_mdl) {
                        parent_mc_va = (uint32_t)pmc;
                    }
                }
            }
        }
#ifndef GAME_HOT_HLE_STANDALONE
        // Wave M M4: Strict lockstep to parent mc_va skip frame (zero detached hats/glasses/clothes!).
        if (parent_mc_va != 0u && m_ld8(m, x19 + 0xdd1u) != 0u &&
            acnh_perf_was_mc_skipped_this_frame(parent_mc_va)) {
            acnh_perf_mark_attach_model_static(x19);
            return;
        }
#endif
        if (acnh_perf_should_throttle_attach_model(m, x19, parent_mc_va)) {
            acnh_perf_mark_attach_model_static(x19);
            return;
        }
    }
#endif

    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0xd0ull);
    c->sp = (uint64_t)sp;

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
    // Wave J J2-E.3: Snapshot pre-sync mdl world matrix & dirty flag BEFORE 0x010345a0
    // (because 0x026681b0 inside 0x010345a0 unconditionally ORs [mdl+0x280]|=1 even when unchanged!).
    uint32_t pre_mdl = 0u;
    uint32_t pre_m238[15];
    uint64_t can_static_cloth_obj = 0ull;
    uint32_t can_static_cb32      = 0u;
    bool can_static = false;
    if (t23_va_ok((uint64_t)x19, 0xdd4u) &&
        m_ld8(m, x19 + 0xdd0u) != 0u &&
        m_ld8(m, x19 + 0xdd1u) != 0u) {
        uint64_t m64 = m_ld64(m, x19 + 0xdc8u);
        if (t23_va_ok(m64, 0x284u) &&
            m64 == m_ld64(m, x19 + 0x8a8u) &&
            (m_ld8(m, (uint32_t)m64 + 0x280u) & 1u) == 0u &&
            m_ld32(m, (uint32_t)m64 + 0x40u) == 1u &&
            t23_attach_cb_idle_or_cloth_skip(m, (uint32_t)m64, x19,
                                             &can_static_cloth_obj, &can_static_cb32)) {
            pre_mdl = (uint32_t)m64;
            for (uint32_t i = 0u; i < 15u; i++) {
                pre_m238[i] = m_ld32(m, pre_mdl + 0x238u + (i << 2));
            }
            can_static = true;
        }
    }
#endif

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave M M4: Pre-0x010345a0 0-ULP bit-exact stationary fast-path when [x19+0xd54] == 1
    // (zero shared bone copies in 0x026681b0): verify parent world matrix (+0x238..+0x268),
    // parent/child pos+rot+scale, and combined unit1*unit2 bone matrix vs unit3 are ALL bit-exact
    // unchanged -> skip 100% of 0x010345a0 (including 0x0103fef0) + 0x017cbcc0 + vfn48 + 0x02ab78e0!
    if (can_static && parent_mc_va != 0u &&
        m_ld32(m, x19 + 0x948u) != 0u &&
        m_ld32(m, x19 + 0xd54u) == 1u) {
        uint64_t p_mdl64 = m_ld64(m, x19 + 0xdc0u);
        uint64_t p_act64 = m_ld64(m, parent_mc_va + 0x48u);
        uint64_t s_act64 = m_ld64(m, x19 + 0x48u);
        if (t23_va_ok(p_mdl64, 0x270u) &&
            t23_va_ok(p_act64, 0x240u) &&
            t23_va_ok(s_act64, 0x70u) &&
            m_ld32(m, (uint32_t)p_act64 + 0x230u) == m_ld32(m, x19 + 0x948u) &&
            m_ld32(m, (uint32_t)p_act64 + 0x150u) == 1u) {
            uint32_t p_mdl = (uint32_t)p_mdl64;
            bool wmtx_same = true;
            for (uint32_t i = 0u; i < 12u; i++) {
                if (m_ld32(m, p_mdl + 0x238u + (i << 2)) != pre_m238[i]) {
                    wmtx_same = false;
                    break;
                }
            }
            if (wmtx_same) {
                uint64_t x22_64 = m_ld64(m, (uint32_t)s_act64 + 0x68u);
                uint64_t x23_64 = m_ld64(m, (uint32_t)p_act64 + 0x68u);
                bool xf_same = false;
                if (x22_64 == 0ull || x23_64 == 0ull) {
                    xf_same = true;
                } else if (t23_va_ok(x22_64, 0x2c0u) && t23_va_ok(x23_64, 0x2c0u) &&
                           t23_xf_has_pure_setters(m, (uint32_t)x22_64)) {
                    uint32_t x22 = (uint32_t)x22_64;
                    uint32_t x23 = (uint32_t)x23_64;
                    xf_same =
                        (m_ld32(m, x22 + 0x278u) == m_ld32(m, x23 + 0x278u)) &&
                        (m_ld32(m, x22 + 0x27cu) == m_ld32(m, x23 + 0x27cu)) &&
                        (m_ld32(m, x22 + 0x280u) == m_ld32(m, x23 + 0x280u)) &&
                        (m_ld32(m, x22 + 0x2b0u) == m_ld32(m, x23 + 0x2b0u)) &&
                        (m_ld32(m, x22 + 0x2b4u) == m_ld32(m, x23 + 0x2b4u)) &&
                        (m_ld32(m, x22 + 0x2b8u) == m_ld32(m, x23 + 0x2b8u)) &&
                        (m_ld32(m, x22 + 0x2a0u) == m_ld32(m, x23 + 0x2a0u)) &&
                        (m_ld32(m, x22 + 0x2a4u) == m_ld32(m, x23 + 0x2a4u)) &&
                        (m_ld32(m, x22 + 0x2a8u) == m_ld32(m, x23 + 0x2a8u));
                }
                if (xf_same) {
                    int32_t idx1  = (int32_t)(int16_t)m_ld16(m, x19 + 0xdb4u);
                    int32_t bone1 = (int32_t)(int16_t)m_ld16(m, x19 + 0xdb6u);
                    int32_t idx2  = (int32_t)(int16_t)m_ld16(m, x19 + 0xdb8u);
                    int32_t bone2 = (int32_t)(int16_t)m_ld16(m, x19 + 0xdbau);
                    int32_t idx3  = (int32_t)(int16_t)m_ld16(m, x19 + 0xdbcu);
                    int32_t bone3 = (int32_t)(int16_t)m_ld16(m, x19 + 0xdbeu);
                    uint64_t arr12 = m_ld64(m, p_mdl + 0x38u);
                    uint64_t arr3  = m_ld64(m, pre_mdl + 0x38u);
                    uint64_t u_ptrs = m_ld64(m, pre_mdl + 0x48u);
                    if (idx1 >= 0 && idx2 >= 0 && idx3 >= 0 && bone1 >= 0 && bone2 >= 0 && bone3 >= 0 &&
                        t23_va_ok(arr12 + (uint64_t)(uint32_t)(idx1 << 3), 8u) &&
                        t23_va_ok(arr12 + (uint64_t)(uint32_t)(idx2 << 3), 8u) &&
                        t23_va_ok(arr3  + (uint64_t)(uint32_t)(idx3 << 3), 8u) &&
                        t23_va_ok(u_ptrs, 8u)) {
                        uint64_t e1 = m_ld64(m, (uint32_t)arr12 + (uint32_t)(idx1 << 3));
                        uint64_t e2 = m_ld64(m, (uint32_t)arr12 + (uint32_t)(idx2 << 3));
                        uint64_t e3 = m_ld64(m, (uint32_t)arr3  + (uint32_t)(idx3 << 3));
                        uint64_t ue = m_ld64(m, (uint32_t)u_ptrs);
                        if (t23_va_ok(e1, 8u) && t23_va_ok(e2, 8u) && t23_va_ok(e3, 8u) && t23_va_ok(ue, 8u)) {
                            uint64_t u1_64 = m_ld64(m, (uint32_t)e1);
                            uint64_t u2_64 = m_ld64(m, (uint32_t)e2);
                            uint64_t u3_64 = m_ld64(m, (uint32_t)e3);
                            if (t23_va_ok(u1_64, 0x118u) && t23_va_ok(u2_64, 0x118u) &&
                                t23_va_ok(u3_64, 0x2e4u) && m_ld64(m, (uint32_t)ue) == u3_64 &&
                                (m_ld8(m, (uint32_t)u3_64 + 0x2e0u) & 0x22u) == 0x02u) {
                                uint32_t u1 = (uint32_t)u1_64;
                                uint32_t u2 = (uint32_t)u2_64;
                                uint32_t u3 = (uint32_t)u3_64;
                                uint64_t vt1 = m_ld64(m, u1);
                                uint64_t vt2 = m_ld64(m, u2);
                                uint64_t vt3 = m_ld64(m, u3);
                                if (t23_va_ok(vt1, 0x68u) && t23_va_ok(vt2, 0x68u) && t23_va_ok(vt3, 0x50u) &&
                                    m_ld64(m, (uint32_t)vt1 + 0x60u) == 0x02ad7820ull &&
                                    m_ld64(m, (uint32_t)vt2 + 0x60u) == 0x02ad7820ull &&
                                    m_ld64(m, (uint32_t)vt3 + 0x48u) == 0x02ad76c0ull) {
                                    uint64_t sk1 = m_ld64(m, u1 + 0x110u);
                                    uint64_t sk2 = m_ld64(m, u2 + 0x110u);
                                    uint64_t sk3 = m_ld64(m, u3 + 0x110u);
                                    if (t23_va_ok(sk1, 0x20u) && t23_va_ok(sk2, 0x20u) && t23_va_ok(sk3, 0x20u)) {
                                        uint64_t ba1 = m_ld64(m, (uint32_t)sk1 + 0x18u) + (uint64_t)bone1 * 0x60ull;
                                        uint64_t ba2 = m_ld64(m, (uint32_t)sk2 + 0x18u) + (uint64_t)bone2 * 0x60ull;
                                        uint64_t ba3 = m_ld64(m, (uint32_t)sk3 + 0x18u) + (uint64_t)bone3 * 0x60ull;
                                        if (t23_va_ok(ba1, 0x60u) && t23_va_ok(ba2, 0x60u) && t23_va_ok(ba3, 0x60u)) {
                                            t23_fast_vfn60_02ad7820(m, u1, sp + 0x80u, sp + 0x70u, bone1);
                                            t23_fast_vfn60_02ad7820(m, u2, sp + 0x40u, sp + 0x30u, bone2);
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
                                            uint32_t bp = (uint32_t)ba3;
                                            bool bone_exact = ((m_ld32(m, bp + 0x00u) & 0x0f000000u) == 0u) &&
                                                              (m_ld32(m, bp + 0x10u) == m_ld32(m, sp + 0x30u)) &&
                                                              (m_ld32(m, bp + 0x14u) == m_ld32(m, sp + 0x34u)) &&
                                                              (m_ld32(m, bp + 0x18u) == m_ld32(m, sp + 0x38u));
                                            for (uint32_t col = 0u; col < 4u && bone_exact; col++) {
                                                uint32_t cb = bp + 0x20u + (col << 4);
                                                if (m_ld32(m, cb + 0u)  != m_ld32(m, sp + 0x00u + (col << 2)) ||
                                                    m_ld32(m, cb + 4u)  != m_ld32(m, sp + 0x10u + (col << 2)) ||
                                                    m_ld32(m, cb + 8u)  != m_ld32(m, sp + 0x20u + (col << 2)) ||
                                                    m_ld32(m, cb + 12u) != 0u) {
                                                    bone_exact = false;
                                                }
                                            }
                                            if (bone_exact) {
                                                bool cloth_ok = (can_static_cloth_obj == 0ull) ||
                                                                acnh_perf_try_skip_phive_cloth_fast(
                                                                    m, can_static_cloth_obj, (uint64_t)x19,
                                                                    1.0f / 30.0f);
                                                if (cloth_ok) {
                                                    if (can_static_cb32 != 0u) {
                                                        m_st32(m, can_static_cb32 + 0x174u, 0u);
                                                    }
                                                    acnh_perf_mark_attach_model_static(x19);
                                                    c->sp = saved_sp;
                                                    return;
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
#endif

    t23_helper_010345a0(c, x19);

    c->x[0] = (uint64_t)x19;
    t23_call_017cbcc0(c, 0x017cbe80ull);

    bool static_skip_done = false;
    if (m_ld8(m, x19 + 0xdd1u) != 0u) {
        // First bone query -> mat B at sp+0x80 (x29-0x40), vec at sp+0x70 (x29-0x50)
        int32_t  idx1  = (int32_t)(int16_t)m_ld16(m, x19 + 0xdb4u);
        int32_t  bone1 = (int32_t)(int16_t)m_ld16(m, x19 + 0xdb6u);
        uint32_t arr1  = m_ldp32(m, m_ldp32(m, x19 + 0xdc0u) + 0x38u);
        uint32_t unit1 = m_ldp32(m, m_ldp32(m, (uint32_t)((int32_t)arr1 + (idx1 << 3))));
        uint64_t fn1   = m_ld64(m, m_ldp32(m, unit1) + 0x60u);
        if (__builtin_expect(fn1 == 0x02ad7820ull, 1)) {
            t23_fast_vfn60_02ad7820(m, unit1, sp + 0x80u, sp + 0x70u, bone1);
        } else {
            c->x[0] = (uint64_t)unit1;
            c->x[1] = (uint64_t)(sp + 0x80u);
            c->x[2] = (uint64_t)(sp + 0x70u);
            c->x[3] = (uint64_t)(uint32_t)bone1;
            t23_call(c, fn1, 0x017cbeb4ull);
        }

        // Second bone query -> mat A at sp+0x40, vec at sp+0x30
        int32_t  idx2  = (int32_t)(int16_t)m_ld16(m, x19 + 0xdb8u);
        int32_t  bone2 = (int32_t)(int16_t)m_ld16(m, x19 + 0xdbau);
        uint32_t arr2  = m_ldp32(m, m_ldp32(m, x19 + 0xdc0u) + 0x38u);
        uint32_t unit2 = m_ldp32(m, m_ldp32(m, (uint32_t)((int32_t)arr2 + (idx2 << 3))));
        uint64_t fn2   = m_ld64(m, m_ldp32(m, unit2) + 0x60u);
        if (__builtin_expect(fn2 == 0x02ad7820ull, 1)) {
            t23_fast_vfn60_02ad7820(m, unit2, sp + 0x40u, sp + 0x30u, bone2);
        } else {
            c->x[0] = (uint64_t)unit2;
            c->x[1] = (uint64_t)(sp + 0x40u);
            c->x[2] = (uint64_t)(sp + 0x30u);
            c->x[3] = (uint64_t)(uint32_t)bone2;
            t23_call(c, fn2, 0x017cbee0ull);
        }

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

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
        // Wave J J2-E.3: 0-ULP bit-exact stationary check!
        // When newly computed 48B 3x4 matrix + 12B scale are bit-exact identical to unit3's
        // existing bone matrix at bp, unit3 was already synced on an earlier frame (flags_2e0:
        // bit 0x02==1 && bit 0x20==0), mdl world matrix/scale (+0x238..+0x270) is bit-exact
        // unchanged, and 0x026681b0 copied zero shared bones: skip vfn_48 + 0x02ab78e0 AND
        // mark static via acnh_perf_mark_attach_model_static(x19) so 0x01044020 skips 0x02ab7f90!
        if (can_static && fn3 == 0x02ad76c0ull &&
            m_ldp32(m, x19 + 0xdc8u) == pre_mdl &&
            (m_ld32(m, x19 + 0xd54u) == 1u || m_ld32(m, x19 + 0xd50u) == 0u) &&
            t23_va_ok((uint64_t)unit3, 0x2e4u) &&
            (m_ld8(m, unit3 + 0x2e0u) & 0x22u) == 0x02u) {
            bool mdl_same = true;
            for (uint32_t i = 0u; i < 15u; i++) {
                if (m_ld32(m, pre_mdl + 0x238u + (i << 2)) != pre_m238[i]) {
                    mdl_same = false;
                    break;
                }
            }
            if (mdl_same) {
                // Verify unit3 is the sole unit of pre_mdl
                uint64_t u_ptrs = m_ld64(m, pre_mdl + 0x48u);
                if (t23_va_ok(u_ptrs, 8u)) {
                    uint64_t u_ent = m_ld64(m, (uint32_t)u_ptrs);
                    if (t23_va_ok(u_ent, 8u) && m_ldp32(m, (uint32_t)u_ent) == unit3) {
                        uint64_t skel = m_ld64(m, unit3 + 0x110u);
                        if (t23_va_ok(skel, 0x20u)) {
                            uint64_t barr = m_ld64(m, (uint32_t)skel + 0x18u);
                            int64_t  boff = (int64_t)bone3 * 0x60LL;
                            if (boff >= 0 && t23_va_ok(barr + (uint64_t)boff, 0x60u)) {
                                uint32_t bp = (uint32_t)(barr + (uint64_t)boff);
                                bool bone_exact = ((m_ld32(m, bp + 0x00u) & 0x0f000000u) == 0u) &&
                                                  (m_ld32(m, bp + 0x10u) == m_ld32(m, sp + 0x30u)) &&
                                                  (m_ld32(m, bp + 0x14u) == m_ld32(m, sp + 0x34u)) &&
                                                  (m_ld32(m, bp + 0x18u) == m_ld32(m, sp + 0x38u));
                                for (uint32_t col = 0u; col < 4u && bone_exact; col++) {
                                    uint32_t cb = bp + 0x20u + (col << 4);
                                    if (m_ld32(m, cb + 0u)  != m_ld32(m, sp + 0x00u + (col << 2)) ||
                                        m_ld32(m, cb + 4u)  != m_ld32(m, sp + 0x10u + (col << 2)) ||
                                        m_ld32(m, cb + 8u)  != m_ld32(m, sp + 0x20u + (col << 2)) ||
                                        m_ld32(m, cb + 12u) != 0u) {
                                        bone_exact = false;
                                    }
                                }
                                if (bone_exact) {
                                    bool cloth_ok = (can_static_cloth_obj == 0ull) ||
                                                    acnh_perf_try_skip_phive_cloth_fast(
                                                        m, can_static_cloth_obj, (uint64_t)x19,
                                                        1.0f / 30.0f);
                                    if (cloth_ok) {
                                        // Preserve 0x026692a0 + 0x02ab78e0 final dirty-bit clear & mark static!
                                        if (can_static_cb32 != 0u) {
                                            m_st32(m, can_static_cb32 + 0x174u, 0u);
                                        }
                                        m_st8(m, pre_mdl + 0x280u, (uint8_t)(m_ld8(m, pre_mdl + 0x280u) & 0xfeu));
                                        acnh_perf_mark_attach_model_static(x19);
                                        static_skip_done = true;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
#endif

        if (!static_skip_done) {
            if (__builtin_expect(fn3 == 0x02ad76c0ull, 1)) {
                t23_fast_vfn48_02ad76c0(m, unit3, sp, sp + 0x30u, bone3);
            } else {
                c->x[0] = (uint64_t)unit3;
                c->x[1] = (uint64_t)sp;
                c->x[2] = (uint64_t)(sp + 0x30u);
                c->x[3] = (uint64_t)(uint32_t)bone3;
                t23_call(c, fn3, 0x017cbf78ull);
            }
        }
    }

    if (!static_skip_done) {
        uint32_t mdl = m_ldp32(m, x19 + 0xdc8u);
        if (mdl != 0u) {
            bool inhibit_stagger = acnh_perf_model_forbids_skel_stagger(
                m, (uint64_t)mdl, (uint64_t)x19);
            if (inhibit_stagger) {
                acnh_perf_skel_stagger_inhibit_push();
            }
            t23_helper_02ab78e0(c, mdl);
            if (inhibit_stagger) {
                acnh_perf_skel_stagger_inhibit_pop();
            }
        }
    }

    c->sp = saved_sp;
}

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_I_HOOKS)
// Wave N N2 Mode A: Small 64-slot bucket-locked rotation snapshot for stationary background Villagers
// so in-place yaw turns NEVER lag when 0x01044020 skips msync+calcMtx+0x02ab7f90 in lockstep.
typedef struct {
    uint32_t heap_epoch;
    uint32_t mc_va;
    uint32_t rx, ry, rz;
} T23NpcRotSnap;
static T23NpcRotSnap s_t23_npc_rot[64];
#endif

// ============================================================================
// 4. 0x01044020: ModelComponent::calcPhase2 (13 insns + inlined 0x01044c70, 5.0% incl)
// ============================================================================
ACNH_HOT void hle_game_01044020(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q5 + Wave Q12 + Wave Q14 Rank 7: Fast lock-free 512-entry per-core T1-static bypass!
    // Validates (mdl+0x280 & 1)==0, xf pos/rot/scale/pure_kind, anim_idle, cb_static_idle,
    // p890_st_hash, mc_flags, and scene/cam_cut_epoch -> bypasses 0x01044c70 + 0x01044d00 +
    // 0x02ab7f90 (calcBounding), jumping straight to 0x010455a0 (or skipping 0x010455a0 at 6 Hz /
    // 15 Hz when proven-static culled 0x04061de8/0x040f4030 actor & cam < 4u on dense gov >= 3!).
    if (acnh_perf_try_t1_static_mc_fast(c, (uint64_t)self)) {
        if (!acnh_perf_should_skip_static_offscreen_cull(m, self) &&
            !acnh_perf_should_skip_culled_static_cull_15hz(m, self)) {
            c->x[0] = (uint64_t)self;
            t23_call_010455a0(c, c->x[30]);
        }
        return;
    }
#endif

    int  skip_calc_bounding = 0;
    bool mode_a_skip        = false;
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
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_I_HOOKS) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
            // Wave J J2-E.3: When 0x017cbe60 hit the bit-exact static attach path,
            // transform & skeleton are proven unchanged -> skip 0x02ab7f90 calcBounding (0-ULP exact!).
            if (acnh_perf_last_msync_was_t1_static(self)) {
                skip_calc_bounding = 1;
            }
#endif
        } else if (fn1c0 == 0x010595e0ull) {
            // Inlined 0x010595e0 (6 insns)
            uint32_t m8a8 = m_ldp32(m, self + 0x8a8u);
            if (m8a8 != 0u) {
                bool inhibit_stagger = acnh_perf_model_forbids_skel_stagger(
                    m, (uint64_t)m8a8, (uint64_t)self);
                if (inhibit_stagger) {
                    acnh_perf_skel_stagger_inhibit_push();
                }
                c->x[0] = (uint64_t)m8a8;
                c->x[1] = (uint64_t)m8a8;
                c->x[2] = 7ull;
                t23_call(c, 0x02ab77a0ull, 0x01044cdcull);
                if (inhibit_stagger) {
                    acnh_perf_skel_stagger_inhibit_pop();
                }
            }
        } else {
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_I_HOOKS)
            // Wave N N2 Mode A: Stationary background Villager msync+calcMtx+0x02ab7f90
            // 15 Hz lockstep! Calls acnh_perf_record_mc_skipped(self) so NpcPartsTops (040dd428)
            // skips in 100% exact lockstep! Walking Villagers NEVER skip root world matrix!
            uint32_t npc_rot_slot = 0u;
            uint32_t npc_rx = 0u, npc_ry = 0u, npc_rz = 0u;
            bool     is_npc_msync = false;
            if (fn1c0 == 0x01044d00ull &&
                comp68 != 0u &&
                t23_va_ok((uint64_t)self, 0x900u) &&
                t23_va_ok((uint64_t)comp68, 0x2d0u)) {
                uint64_t act_va = m_ld64(m, self + 0x48u);
                uint64_t mdl_va = m_ld64(m, self + 0x8a8u);
                if (t23_va_ok(act_va, 0x160u) &&
                    t23_va_ok(mdl_va, 0x284u) &&
                    m_ldp32(m, (uint32_t)act_va) == 0x040d58a0u &&
                    m_ld32(m, (uint32_t)act_va + 0x15cu) != 1u &&
                    m_ld64(m, (uint32_t)act_va + 0x68u) == (uint64_t)comp68) {
                    is_npc_msync = true;
                    npc_rot_slot = ((self >> 6) ^ (self >> 12)) & 63u;
                    npc_rx       = m_ld32(m, comp68 + 0x2b0u);
                    npc_ry       = m_ld32(m, comp68 + 0x2b4u);
                    npc_rz       = m_ld32(m, comp68 + 0x2b8u);
                    uint32_t mdl32 = (uint32_t)mdl_va;
                    uint64_t cb    = m_ld64(m, mdl32 + 0x58u);
                    bool cb_std = (cb == 0ull);
                    if (!cb_std && t23_va_ok(cb, 8u)) {
                        uint64_t cvt = m_ld64(m, (uint32_t)cb);
                        cb_std = (cvt == 0x0415a640ull || cvt == 0x0415a4a0ull || cvt == 0x040225f0ull);
                    }
                    if (cb_std &&
                        (m_ld8(m, mdl32 + 0x280u) & 1u) == 0u &&
                        m_ldf32(m, comp68 + 0x290u) == 0.0f &&
                        m_ld8(m, comp68 + 0x2c8u) == 0u &&
                        (m_ld32(m, comp68 + 0x2bcu) | m_ld32(m, comp68 + 0x2c0u) | m_ld32(m, comp68 + 0x2c4u)) == 0u &&
                        m_ld32(m, comp68 + 0x278u) == m_ld32(m, comp68 + 0x284u) &&
                        m_ld32(m, comp68 + 0x27cu) == m_ld32(m, comp68 + 0x288u) &&
                        m_ld32(m, comp68 + 0x280u) == m_ld32(m, comp68 + 0x28cu) &&
                        m_ld32(m, comp68 + 0x278u) == m_ld32(m, mdl32 + 0x244u) &&
                        m_ld32(m, comp68 + 0x27cu) == m_ld32(m, mdl32 + 0x254u) &&
                        m_ld32(m, comp68 + 0x280u) == m_ld32(m, mdl32 + 0x264u) &&
                        memcmp(m + comp68 + 0x2a0u, m + mdl32 + 0x268u, 12u) == 0) {
                        bool rot_same = false;
                        uint32_t rot_ep = t23_heap_epoch();
                        t23_bucket_lock(npc_rot_slot);
                        T23NpcRotSnap *rs = &s_t23_npc_rot[npc_rot_slot];
                        if (rs->heap_epoch == rot_ep && rs->mc_va == self &&
                            rs->rx == npc_rx && rs->ry == npc_ry && rs->rz == npc_rz) {
                            rot_same = true;
                        }
                        t23_bucket_unlock(npc_rot_slot);
                        if (rot_same) {
                            uint32_t mc_flags = m_ld32(m, self + 0x8f8u);
                            // Wave O (Cut 3): Zero-artifact on-screen & off-screen stationary Mode A skip!
                            // SkeletonObj::CalculateMtxBlock (0x02963080) ALWAYS uploads single-buffered
                            // [skel+0x20] into the flipped GPU UBO slot [unit+0x2e5] during Render, so
                            // skipping 0x01044d00 (calcMtx) + 0x02ab7f90 (calcBounding) is 100% artifact-free
                            // as long as 0x010455a0 (calcCull -> gsys::Model::submitDraw) STILL RUNS on-screen!
                            if (acnh_perf_villager_bg_15hz_skip(m, act_va, mc_flags, false)) {
                                mode_a_skip        = true;
                                skip_calc_bounding = 1;
                                acnh_perf_record_mc_skipped(self);
                            }
                        }
                    }
                }
            }
#endif
            if (!mode_a_skip) {
                // Preserves rt_dispatch for 0x01044d00 -> hle_perf_model_sync_transform!
                // Also shields custom syncTransform overrides (e.g. BoneCopyModelComponent 0x010345a0
                // for PlayerPartsTops/Bottoms) even when child gsys::Model has anim_mgr == NULL!
                bool inhibit_stagger = (fn1c0 != 0x01044d00ull) &&
                    acnh_perf_model_forbids_skel_stagger(m, 0ull, (uint64_t)self);
                if (inhibit_stagger) {
                    acnh_perf_skel_stagger_inhibit_push();
                }
                t23_call(c, fn1c0, 0x01044cdcull);
                if (inhibit_stagger) {
                    acnh_perf_skel_stagger_inhibit_pop();
                }
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_I_HOOKS)
                if (is_npc_msync) {
                    uint32_t rot_ep = t23_heap_epoch();
                    t23_bucket_lock(npc_rot_slot);
                    s_t23_npc_rot[npc_rot_slot].heap_epoch = rot_ep;
                    s_t23_npc_rot[npc_rot_slot].mc_va      = self;
                    s_t23_npc_rot[npc_rot_slot].rx         = npc_rx;
                    s_t23_npc_rot[npc_rot_slot].ry         = npc_ry;
                    s_t23_npc_rot[npc_rot_slot].rz         = npc_rz;
                    t23_bucket_unlock(npc_rot_slot);
                }
                // Wave I W1 + Wave Q5: When syncTransform hit the T1 bit-exact static msync path,
                // transform and animation are proven unchanged -> skip 0x02ab7f90 calcBounding (0-ULP exact!).
                if (acnh_perf_last_msync_was_t1_static(self)) {
                    skip_calc_bounding = 1;
                }
#endif
            }
        }

        if (!skip_calc_bounding) {
            uint32_t mdl = m_ldp32(m, self + 0x8a8u);
            if (mdl != 0u) {
                c->x[0] = (uint64_t)mdl;
                t23_call_02ab7f90(c, 0x0104403cull);
            }
        }
    } else {
        c->x[0] = (uint64_t)self;
        t23_call(c, fn1b8, 0x0104403cull);
    }

    // Tail-call vtable[+0x1d0]
    uint64_t fn1d0 = m_ld64(m, m_ldp32(m, self) + 0x1d0u);
    if (fn1d0 == 0x010455a0ull) {
#ifndef GAME_HOT_HLE_STANDALONE
        // Wave M M4 + Wave O Cut 3: Static offscreen field props decimate calcCull (0x010455a0);
        // Mode A Villagers ALWAYS run 0x010455a0 (submitDraw) when on-screen ((mc_flags & 0x600) != 0)
        // and skip 0x010455a0 only when strictly off-screen!
        if (!(skip_calc_bounding && acnh_perf_should_skip_static_offscreen_cull(m, self)) &&
            !(mode_a_skip && (m_ld32(m, self + 0x8f8u) & 0x600u) == 0u))
#endif
        {
            c->x[0] = (uint64_t)self;
            t23_call_010455a0(c, c->x[30]);
        }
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
    t23_call_hle(c, hle_game_017f60c0, 0x017f60c0ull, 0x017be0c0ull);

    c->x[0] = (uint64_t)x19;
    c->x[1] = 0ull;
    t23_call_hle(c, hle_game_017be3e0, 0x017be3e0ull, 0x017be0ccull);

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
    t23_call_hle(c, hle_game_01da5a90, 0x01da5a90ull, 0x01da94dcull);

    c->x[0] = (uint64_t)x19;
    t23_call_hle(c, hle_game_01daaad0, 0x01daaad0ull, 0x01da94e4ull);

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
    t23_call_hle(c, hle_game_01daabe0, 0x01daabe0ull, 0x01da953cull);

    c->x[0] = (uint64_t)x19;
    t23_call_hle(c, hle_game_01daadf0, 0x01daadf0ull, 0x01da9544ull);

    m_st32(m, x19 + 0xf00u, m_ld32(m, x19 + 0xf00u) & ~0x1000u);
    c->x[0] = (uint64_t)x19;
    t23_call_hle(c, hle_game_01dab080, 0x01dab080ull, 0x01da9558ull);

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
    t23_call_hle(c, hle_game_01dab4d0, 0x01dab4d0ull, 0x01da95b8ull);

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
                t23_call_0103fa40(c, 0x018e10c0ull);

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
        t23_call_01bc8790(c, 0x018e1120ull);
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
// Wave L WL-P23-2b Native HLEs (3 PCs):
//   10. 0x010b2730 (23 insns): LocalWindMgr::querySphere
//   11. 0x02f5ec70 (81 insns): PhiveCloth::calcInner (direct C -> t23_phive / t20_cloth2)
//   12. 0x026681b0 (78 insns): BoneCopyHelper::copyAndSync (fast 026682f0 + vfn60/vfn48 + 02ab78e0)
// ============================================================================

// 10. 0x010b2730 (23 insns): LocalWindMgr::querySphere(mgr, pos_vec3, out_list, s0=radius) -> bool
ACNH_HOT void hle_game_010b2730(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x30ull);
    c->sp             = (uint64_t)sp;

    uint64_t vt   = m_ld64(m, 0x042d4b00u) + 0x10ull;
    uint32_t pos  = (uint32_t)c->x[1];
    m_st64(m, sp + 0x08u, vt);
    m_st64(m, sp + 0x10u, m_ld64(m, pos));
    m_st32(m, sp + 0x18u, m_ld32(m, pos + 8u));
    m_st32(m, sp + 0x1cu, le_ld32(c->v[0].b));

    c->x[1] = (uint64_t)(sp + 0x08u);
    t23_call(c, 0x010b2780ull, 0x010b2768ull);

    c->x[0] = (uint64_t)((uint32_t)c->x[0] & 1u);
    c->sp   = saved_sp;
}

#ifdef GAME_HOT_HLE_STANDALONE
// 11. 0x02f5ec70 (81 insns): PhiveCloth::calcInner(cloth, unused, parent_cloth, s0=dt)
// Note: in full acnh.rpx, game_hot_hle_t23_phive.c provides the strong definition & registration.
ACNH_HOT void hle_game_02f5ec70(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x450ull);
    c->sp             = (uint64_t)sp;

    uint64_t x19 = c->x[0];
    uint64_t x20 = c->x[2];
    V128     v8  = c->v[0];

    c->x[0] = x19;
    c->x[1] = 0ull;
    t23_call_hle(c, hle_game_02f5edb0, 0x02f5edb0ull, 0x02f5ec9cull);

    if (x20 != 0ull) {
        c->x[0] = x19;
        c->x[1] = x20;
        t23_call_hle(c, hle_game_02f5f360, 0x02f5f360ull, 0x02f5ecacull);
    }

    c->v[0] = v8;
    c->x[0] = x19;
    c->x[1] = 0ull;
    c->x[2] = x20;
    t23_call_hle(c, hle_game_02f5f500, 0x02f5f500ull, (x20 != 0ull) ? 0x02f5ecc0ull : 0x02f5ed34ull);

    // Build sead::FixedSafeString<1024> at sp + 0x08 (buf = sp + 0x1c, cap = 0x400)
    // Inlines 0x02990780 (SafeString::assureTerm): [buf + cap - 1] = 0
    uint32_t buf_va  = sp + 0x1cu;
    uint64_t vt_f1k  = m_ld64(m, 0x042d1740u) + 0x10ull;
    uint8_t  nul_ch  = m_ld8(m, m_ldp32(m, 0x042d0660u));
    m_st64(m, sp + 0x08u, vt_f1k);
    m_st64(m, sp + 0x10u, (uint64_t)buf_va);
    m_st32(m, sp + 0x18u, 0x400u);
    m_st8 (m, buf_va + 0x3ffu, 0u);
    m_st8 (m, buf_va, nul_ch);

    c->v[0] = v8;
    c->x[0] = x19;
    c->x[1] = (uint64_t)(sp + 0x08u);
    c->x[2] = 0ull;
    c->x[3] = x20;
    t23_call_hle(c, hle_game_02f5fa00, 0x02f5fa00ull, 0x02f5ed98ull);

    c->sp = saved_sp;
}
#endif

// 12. 0x026681b0 (78 insns): BoneCopyHelper::copyAndSync(self, src_mdl, dst_mdl, update_world)
ACNH_HOT void hle_game_026681b0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x22 = (uint32_t)c->x[0];
    uint32_t x21 = (uint32_t)c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];
    uint32_t w20 = (uint32_t)c->x[3];

    m_st8(m, x19 + 0x280u, (uint8_t)(m_ld8(m, x19 + 0x280u) | 1u));
    memcpy(m + x19 + 0x238u, m + x21 + 0x238u, 48u);

    // Fast-path 0x026682f0: [x22+0x404] == 1 returns 0 (nothing to copy); == 2 returns 1 (ready)!
    uint32_t st404 = m_ld32(m, x22 + 0x404u);
    if (__builtin_expect(st404 == 1u, 1)) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x90ull);
    c->sp             = (uint64_t)sp;

    if (st404 != 2u) {
        c->x[0] = (uint64_t)x22;
        c->x[1] = (uint64_t)x21;
        c->x[2] = (uint64_t)x19;
        t23_call(c, 0x026682f0ull, 0x0266821cull);
        if (((uint32_t)c->x[0] & 1u) == 0u) {
            c->sp = saved_sp;
            return;
        }
    }

    int32_t cnt = (int32_t)m_ld32(m, x22 + 0x400u);
    if (cnt >= 1) {
        uint64_t idx = 0ull;
        do {
            uint32_t x26 = (idx < 0x80ull) ? (uint32_t)(x22 + (uint32_t)(idx << 3)) : x22;
            int32_t  s_u = (int32_t)(int16_t)m_ld16(m, x26 + 0u);
            int32_t  s_b = (int32_t)(int16_t)m_ld16(m, x26 + 2u);
            int32_t  d_u = (int32_t)(int16_t)m_ld16(m, x26 + 4u);
            int32_t  d_b = (int32_t)(int16_t)m_ld16(m, x26 + 6u);

            uint32_t dst_arr  = m_ldp32(m, x19 + 0x38u);
            uint32_t dst_unit = m_ldp32(m, m_ldp32(m, (uint32_t)((int32_t)dst_arr + (d_u << 3))));
            uint32_t src_arr  = m_ldp32(m, x21 + 0x38u);
            uint32_t src_unit = m_ldp32(m, m_ldp32(m, (uint32_t)((int32_t)src_arr + (s_u << 3))));

            uint64_t fn60 = m_ld64(m, m_ldp32(m, src_unit) + 0x60u);
            if (__builtin_expect(fn60 == 0x02ad7820ull, 1)) {
                t23_fast_vfn60_02ad7820(m, src_unit, sp + 0x10u, sp, s_b);
            } else {
                c->x[0] = (uint64_t)src_unit;
                c->x[1] = (uint64_t)(sp + 0x10u);
                c->x[2] = (uint64_t)sp;
                c->x[3] = (uint64_t)(uint32_t)s_b;
                t23_call(c, fn60, 0x02668274ull);
            }

            uint64_t fn48 = m_ld64(m, m_ldp32(m, dst_unit) + 0x48u);
            if (__builtin_expect(fn48 == 0x02ad76c0ull, 1)) {
                t23_fast_vfn48_02ad76c0(m, dst_unit, sp + 0x10u, sp, d_b);
            } else {
                c->x[0] = (uint64_t)dst_unit;
                c->x[1] = (uint64_t)(sp + 0x10u);
                c->x[2] = (uint64_t)sp;
                c->x[3] = (uint64_t)(uint32_t)d_b;
                t23_call(c, fn48, 0x02668290ull);
            }

            idx++;
        } while ((int64_t)idx < (int64_t)(int32_t)m_ld32(m, x22 + 0x400u));
    }

    m_st8(m, x19 + 0x280u, (uint8_t)(m_ld8(m, x19 + 0x280u) | 1u));
    m_st32(m, x19 + 0x268u, m_ld32(m, x21 + 0x268u));
    m_st32(m, x19 + 0x26cu, m_ld32(m, x21 + 0x26cu));
    m_st32(m, x19 + 0x270u, m_ld32(m, x21 + 0x270u));

    if ((w20 & 1u) != 0u) {
        bool inhibit_stagger = acnh_perf_model_forbids_skel_stagger(m, (uint64_t)x19, 0ull);
        if (inhibit_stagger) {
            acnh_perf_skel_stagger_inhibit_push();
        }
        t23_helper_02ab78e0(c, x19);
        if (inhibit_stagger) {
            acnh_perf_skel_stagger_inhibit_pop();
        }
    }

    c->sp = saved_sp;
}

// ============================================================================
// Wave Q8 Rank 6: Player P1 COLD Sub-Callees (7 PCs) + Static DemoArea Probe Cache
//   13. 0x01e25d00 (10i):  PlayerMgr::hasActiveLocalPlayer
//   14. 0x01e869d0 (25i):  PlayerSession::isFlag0Set
//   15. 0x01e6f3f0 (25i):  PlayerSession::getFlagsPtr
//   16. 0x01e70e10 (30i):  PlayerSession::getPlayerAttr
//   17. 0x01e254a0 (36i):  Player::isLocalPlayer
//   18. 0x01e25980 (36i):  Player::isRemotePlayer
//   19. 0x01fefcb0 (58i):  DemoAreaMgr::findAreaAtPos (inlined 0x01ffd260 + static probe cache)
// ============================================================================

ACNH_ALWAYS_INLINE uint8_t t23_ldarb(const uint8_t *m, uint32_t a) {
    uint8_t v = m_ld8(m, a);
#if defined(__PPC__) && !defined(__PPC64__)
    __asm__ volatile("isync" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
    return v;
}

ACNH_ALWAYS_INLINE int64_t t23_fcvtzs_i64(float f) {
    if (f != f) return 0ll;
    if (f >= 9223372036854775808.0f) return INT64_MAX;
    if (f <= -9223372036854775808.0f) return INT64_MIN;
    return (int64_t)f;
}

ACNH_ALWAYS_INLINE float t23_fneg_f32(float f) {
    return u32_to_f32(f32_to_u32(f) ^ 0x80000000u);
}

// 13. 0x01e25d00 (10i): PlayerMgr::hasActiveLocalPlayer() -> bool
ACNH_HOT void hle_game_01e25d00(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t p8 = m_ldp32(m, m_ldp32(m, 0x042d2a60u));
    c->x[0] = (p8 != 0u && m_ld32(m, p8 + 0x15cu) != 0u) ? 1ull : 0ull;
}

// Shared helper for 0x01e6f3f0 / 0x01e869d0: resolve [*(0x042d3e00)] + 0x200 or cxa_guard static 0x045cc9f4
static inline uint32_t t23_get_player_session_flags_ptr(Cpu *c, uint64_t lr_acq, uint64_t lr_rel) {
    uint8_t *m  = c->mem;
    uint32_t p8 = m_ldp32(m, m_ldp32(m, 0x042d3e00u));
    if (__builtin_expect(p8 != 0u, 1)) {
        return p8 + 0x200u;
    }
    const uint32_t static_va = 0x045cc9f4u;
    const uint32_t guard_va  = static_va + 0x44u;
    if ((t23_ldarb(m, guard_va) & 1u) == 0u) {
        c->x[0] = (uint64_t)guard_va;
        t23_call(c, 0x0320e3e0ull, lr_acq);
        if ((uint32_t)c->x[0] != 0u) {
            m_st32(m, static_va, 0u);
            c->x[0] = (uint64_t)guard_va;
            t23_call(c, 0x0320e3f0ull, lr_rel);
        }
    }
    return static_va;
}

// 14. 0x01e869d0 (25i): PlayerSession::isFlag0Set() -> bool
ACNH_HOT void hle_game_01e869d0(Cpu *c) {
    uint32_t ptr = t23_get_player_session_flags_ptr(c, 0x01e86a48ull, 0x01e86a58ull);
    c->x[0] = (uint64_t)(m_ld32(c->mem, ptr) & 1u);
}

// 15. 0x01e6f3f0 (25i): PlayerSession::getFlagsPtr() -> uint32_t*
ACNH_HOT void hle_game_01e6f3f0(Cpu *c) {
    uint32_t ptr = t23_get_player_session_flags_ptr(c, 0x01e6f444ull, 0x01e6f460ull);
    c->x[0] = (uint64_t)ptr;
}

// 16. 0x01e70e10 (30i): PlayerSession::getPlayerAttr(id_ptr) -> u32
ACNH_HOT void hle_game_01e70e10(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x20 = m_ldp32(m, m_ldp32(m, 0x042d3e00u));
    if (__builtin_expect(x20 == 0u, 0)) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t id_va = (uint32_t)c->x[0];
    uint32_t b     = (uint32_t)m_ld8(m, id_va);
    if (__builtin_expect(b > 7u, 0)) {
        c->x[0] = 0ull;
        return;
    }
    c->x[0] = (uint64_t)m_ld32(m, x20 + 0xcecu + (b << 3));
}

// 17. 0x01e254a0 (36i): Player::isLocalPlayer(player) -> bool
ACNH_HOT void hle_game_01e254a0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0] + 0x15e8u;
    uint32_t p8  = m_ldp32(m, m_ldp32(m, 0x042d2a60u));
    if (__builtin_expect(p8 == 0u || m_ld32(m, p8 + 0x15cu) == 0u, 0)) {
        c->x[0] = 1ull;
        return;
    }
    uint32_t b20 = (uint32_t)m_ld8(m, p8 + 0x158u);
    uint32_t b19 = (uint32_t)m_ld8(m, x19);
    if (b20 >= 8u) b20 = 0xffu;
    if (b19 >= 8u) b19 = 0xffu;
    c->x[0] = (b20 == b19) ? 1ull : 0ull;
}

// 18. 0x01e25980 (36i): Player::isRemotePlayer(player) -> bool
ACNH_HOT void hle_game_01e25980(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0] + 0x15e8u;
    uint32_t p8  = m_ldp32(m, m_ldp32(m, 0x042d2a60u));
    if (__builtin_expect(p8 == 0u || m_ld32(m, p8 + 0x15cu) == 0u, 0)) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t b20 = (uint32_t)m_ld8(m, p8 + 0x158u);
    uint32_t b19 = (uint32_t)m_ld8(m, x19);
    if (b20 >= 8u) b20 = 0xffu;
    if (b19 >= 8u) b19 = 0xffu;
    c->x[0] = (b20 != b19) ? 1ull : 0ull;
}

#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q8 Rank 6: Compact static interaction-grid / DemoArea probe cache for 0x01fefcb0 (~64 B BSS).
// Keyed on bit-exact (mem, pos_x, pos_y, pos_z, flag_w1, c88_p, scene_va, scene_id, d8_obj, list_head, list_tail, boxes_sig).
typedef struct {
    const uint8_t *mem;
    uint32_t       heap_epoch;
    uint32_t       c88_p;
    uint32_t       scene_va;
    uint32_t       scene_id;
    uint32_t       d8_obj;
    uint32_t       list_head;
    uint32_t       list_tail;
    uint32_t       pos_x;
    uint32_t       pos_y;
    uint32_t       pos_z;
    uint32_t       flag_w1;
    uint32_t       boxes_sig;
    uint32_t       res;
    uint8_t        is_main_scene;
    uint8_t        scene_valid;
    uint8_t        probe_valid;
    uint8_t        _pad;
} T23DemoAreaCache;

static T23DemoAreaCache s_t23_demo_area_cache;
#endif

// 19. 0x01fefcb0 (58i): DemoAreaMgr::findAreaAtPos(pos_vec3, include_disabled) -> int32_t (-1 if none)
ACNH_HOT void hle_game_01fefcb0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w20 = (uint32_t)c->x[1] & 1u;

    uint32_t p_c88 = m_ldp32(m, m_ldp32(m, 0x042d0c88u));
    if (__builtin_expect(p_c88 == 0u, 0)) {
        c->x[0] = 0xffffffffull;
        return;
    }
    uint32_t scene0 = m_ldp32(m, p_c88 + 0x330u);
    if (__builtin_expect(scene0 == 0u, 0)) {
        c->x[0] = 0xffffffffull;
        return;
    }

    int is_target_scene = 0;
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t cur_heap_ep = t23_heap_epoch();
    uint32_t scene_id = m_ld32(m, p_c88 + 0x338u);
    uint32_t d8_obj   = m_ldp32(m, m_ldp32(m, 0x042d08d8u));
    int      use_cache = (t23_core_idx() == 1u) ? 1 : 0;
    if (use_cache && s_t23_demo_area_cache.scene_valid != 0u &&
        s_t23_demo_area_cache.heap_epoch == cur_heap_ep &&
        s_t23_demo_area_cache.mem == m &&
        s_t23_demo_area_cache.c88_p == p_c88 &&
        s_t23_demo_area_cache.scene_va == scene0 &&
        s_t23_demo_area_cache.scene_id == scene_id &&
        s_t23_demo_area_cache.d8_obj == d8_obj) {
        is_target_scene = (int)s_t23_demo_area_cache.is_main_scene;
    } else
#endif
    {
        c->x[0] = (uint64_t)scene0;
        t23_call(c, 0x02f02870ull, 0x01fefcd8ull);
        c->x[1] = 0ull;
        t23_call(c, 0x01001bf0ull, 0x01fefce0ull);
        is_target_scene = ((uint32_t)c->x[0] == 0x758f7eafu) ? 1 : 0;
#ifndef GAME_HOT_HLE_STANDALONE
        if (use_cache && t23_heap_epoch() == cur_heap_ep) {
            s_t23_demo_area_cache.mem           = m;
            s_t23_demo_area_cache.heap_epoch    = cur_heap_ep;
            s_t23_demo_area_cache.c88_p         = p_c88;
            s_t23_demo_area_cache.scene_va      = scene0;
            s_t23_demo_area_cache.scene_id      = scene_id;
            s_t23_demo_area_cache.d8_obj        = d8_obj;
            s_t23_demo_area_cache.is_main_scene = (uint8_t)is_target_scene;
            s_t23_demo_area_cache.scene_valid   = 1u;
            s_t23_demo_area_cache.probe_valid   = 0u;
        }
#endif
    }

    if (!is_target_scene) {
        c->x[0] = 0xffffffffull;
        return;
    }

    uint32_t p_c88_2 = m_ldp32(m, m_ldp32(m, 0x042d0c88u));
    uint32_t scene   = (p_c88_2 != 0u) ? m_ldp32(m, p_c88_2 + 0x330u) : 0u;
    if (__builtin_expect(scene == 0u, 0)) {
        c->x[0] = 0xffffffffull;
        return;
    }

    uint32_t sent = scene + 0x250u;
    uint32_t node = m_ldp32(m, scene + 0x258u);
    if (node == sent) {
        c->x[0] = 0xffffffffull;
        return;
    }

#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t tail  = m_ldp32(m, scene + 0x250u);
    uint32_t px_u  = m_ld32(m, x19 + 0u);
    uint32_t py_u  = m_ld32(m, x19 + 4u);
    uint32_t pz_u  = m_ld32(m, x19 + 8u);
    uint32_t bsig  = 0x811c9dc5u;
    uint32_t bcnt  = 0u;
    uint32_t sn    = node;
    while (sn != sent && bcnt < 16u) {
        uint32_t bva = sn - 0x40u;
        if (!t23_va_ok((uint64_t)bva, 0x50u)) {
            bcnt = 17u;
            break;
        }
        bsig = (bsig ^ bva) * 16777619u;
        bsig = (bsig ^ (uint32_t)m_ld8(m, bva + 0x3cu)) * 16777619u;
        bsig = (bsig ^ m_ld32(m, bva + 0x0cu) ^ m_ld32(m, bva + 0x10u) ^ m_ld32(m, bva + 0x14u)) * 16777619u;
        bsig = (bsig ^ m_ld32(m, bva + 0x18u) ^ m_ld32(m, bva + 0x1cu) ^ m_ld32(m, bva + 0x20u)) * 16777619u;
        sn = m_ldp32(m, sn + 8u);
        bcnt++;
    }
    if (use_cache && sn == sent && bcnt <= 16u &&
        s_t23_demo_area_cache.probe_valid != 0u &&
        s_t23_demo_area_cache.heap_epoch == cur_heap_ep &&
        s_t23_demo_area_cache.mem == m &&
        s_t23_demo_area_cache.scene_va == scene &&
        s_t23_demo_area_cache.list_head == node &&
        s_t23_demo_area_cache.list_tail == tail &&
        s_t23_demo_area_cache.pos_x == px_u &&
        s_t23_demo_area_cache.pos_y == py_u &&
        s_t23_demo_area_cache.pos_z == pz_u &&
        s_t23_demo_area_cache.flag_w1 == w20 &&
        s_t23_demo_area_cache.boxes_sig == bsig) {
        c->x[0] = (uint64_t)s_t23_demo_area_cache.res;
        return;
    }
#endif

    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x30ull);
    c->sp             = (uint64_t)sp;

    uint32_t end_obj = scene + 0x210u;
    uint32_t cur     = node - 0x40u;
    uint32_t idx     = 0u;
    uint32_t res     = 0xffffffffu;
    float    px      = m_ldf32(m, x19 + 0u);
    float    py      = m_ldf32(m, x19 + 4u);
    float    pz      = m_ldf32(m, x19 + 8u);
    float    c360    = m_ldf32(m, 0x039d5e80u);
    float    d2u     = m_ldf32(m, 0x039d6388u);

    do {
        if (w20 != 0u || m_ld8(m, cur + 0x3cu) == 0u) {
            // Inlined 0x01ffd260(cur, x19): 2D rotated box containment test
            m_stf32(m, sp + 0x00u, px - m_ldf32(m, cur + 0x0cu));
            m_stf32(m, sp + 0x04u, py - m_ldf32(m, cur + 0x10u));
            m_stf32(m, sp + 0x08u, pz - m_ldf32(m, cur + 0x14u));
            float    ang = (c360 - (float)m_ld32(m, cur + 0x20u)) * d2u;
            uint32_t rot = (uint32_t)t23_fcvtzs_i64(ang);
            m_st32(m, sp + 0x18u, rot);
            c->x[0] = (uint64_t)(sp + 0x18u);
            c->x[1] = (uint64_t)sp;
            t23_call_hle(c, hle_game_0101cbd0, 0x0101cbd0ull, 0x01ffd2ccull);

            float rx = m_ldf32(m, sp + 0x00u);
            float ax = (rx < 0.0f) ? t23_fneg_f32(rx) : rx;
            float hx = m_ldf32(m, cur + 0x18u) * 0.5f;
            if (ax < hx) {
                float rz = m_ldf32(m, sp + 0x08u);
                float az = (rz < 0.0f) ? t23_fneg_f32(rz) : rz;
                float hz = m_ldf32(m, cur + 0x1cu) * 0.5f;
                if (az < hz) {
                    res = idx;
                    break;
                }
            }
        }
        node = m_ldp32(m, node + 8u);
        cur  = node - 0x40u;
        idx++;
    } while (cur != end_obj);

#ifndef GAME_HOT_HLE_STANDALONE
    if (use_cache && sn == sent && bcnt <= 16u && scene == scene0 &&
        t23_heap_epoch() == cur_heap_ep) {
        s_t23_demo_area_cache.heap_epoch  = cur_heap_ep;
        s_t23_demo_area_cache.list_head   = m_ldp32(m, scene + 0x258u);
        s_t23_demo_area_cache.list_tail   = tail;
        s_t23_demo_area_cache.pos_x       = px_u;
        s_t23_demo_area_cache.pos_y       = py_u;
        s_t23_demo_area_cache.pos_z       = pz_u;
        s_t23_demo_area_cache.flag_w1     = w20;
        s_t23_demo_area_cache.boxes_sig   = bsig;
        s_t23_demo_area_cache.res         = res;
        s_t23_demo_area_cache.probe_valid = 1u;
    }
#endif

    c->x[0] = (uint64_t)res;
    c->sp   = saved_sp;
}

// ============================================================================
// Registration table
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t23_p1_table[] = {
    { 0x010317f0u, hle_game_010317f0, "game_010317f0_ClothComp_calcCloth" },
    { 0x01030fe0u, hle_game_01030fe0, "game_01030fe0_ClothComp_calcPhase2" },
    { 0x017cbe60u, hle_game_017cbe60, "game_017cbe60_AttachModelComp_syncTransform" },
    { 0x017cbcc0u, hle_game_017cbcc0, "game_017cbcc0_AttachModelComp_ensureBoneBinding" },
    { 0x01044020u, hle_game_01044020, "game_01044020_ModelComp_calcPhase2" },
    { 0x017bde90u, hle_game_017bde90, "game_017bde90_ActorBase_calcPhase1Common" },
    { 0x01ca4290u, hle_game_01ca4290, "game_01ca4290_ActorArray_findById" },
    { 0x01da9420u, hle_game_01da9420, "game_01da9420_PlayerBase_calcPhase1Sub" },
    { 0x01e8be40u, hle_game_01e8be40, "game_01e8be40_PlayerBase_setSlotVec3" },
    { 0x018e0fd0u, hle_game_018e0fd0, "game_018e0fd0_FieldComp_calcPhase1" },
    { 0x010b2730u, hle_game_010b2730, "game_010b2730_LocalWindMgr_querySphere" },
#ifdef GAME_HOT_HLE_STANDALONE
    { 0x02f5ec70u, hle_game_02f5ec70, "game_02f5ec70_PhiveCloth_calcInner" },
#endif
    { 0x026681b0u, hle_game_026681b0, "game_026681b0_BoneCopyHelper_copyAndSync" },
    { 0x01e25d00u, hle_game_01e25d00, "game_01e25d00_PlayerMgr_hasActiveLocalPlayer" },
    { 0x01e869d0u, hle_game_01e869d0, "game_01e869d0_PlayerSession_isFlag0Set" },
    { 0x01e6f3f0u, hle_game_01e6f3f0, "game_01e6f3f0_PlayerSession_getFlagsPtr" },
    { 0x01e70e10u, hle_game_01e70e10, "game_01e70e10_PlayerSession_getPlayerAttr" },
    { 0x01e254a0u, hle_game_01e254a0, "game_01e254a0_Player_isLocalPlayer" },
    { 0x01e25980u, hle_game_01e25980, "game_01e25980_Player_isRemotePlayer" },
    { 0x01fefcb0u, hle_game_01fefcb0, "game_01fefcb0_DemoAreaMgr_findAreaAtPos" },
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
