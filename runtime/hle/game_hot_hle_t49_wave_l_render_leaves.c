// Native C HLE implementations of Tier-49 (Wave L Eng 6) ACNH v1.0.0 Render Leaves:
//   Group 1 — Per-Shape Draw Leaves inside hle_game_02adc4e0 (4 PCs):
//     0x02adcdf0  gsys::ModelMaterial::setRenderState (65i pure leaf)
//     0x02a2cf90  agl::UniformBlock::bind (79i, direct NVN BufferGetAddress + BindUniformBuffer)
//     0x02ac3670  gsys::ModelShape::bindVertexAndUBO (50i, inlined 02a2c850/02a2c870/02ac5870 + direct 02a2cf90)
//     0x02ae76c0  gsys::ModelMaterial::bindUBOs (89i, 3x direct 02a2cf90)
//   Group 2 — Fog UBO & TextureSampler Descriptor-Pool Leaves (3 PCs):
//     0x02addf10  gsys::ModelSceneEnv::writeFogLayerUBO (308i, skips dead vfn+0x20 + direct 029daa30)
//     0x029cc2d0  agl::TextureSampler::updateDescriptor (123i, inlined 029c8460/029c83a0/029c3a40 + direct 029cb730)
//     0x029cb730  agl::driver::NVNtexture::registerTexture (130i, direct NVN + hle_game_029c3a70 + sead CS)
//   Group 3 — Stage-8 Post-FX, DisplayList, Stage-2 Sort & Stage-0 Leaves (8 PCs):
//     0x029fa3d0  agl::fx::Bloom::drawBlur (784i, direct HLEs + inlined 029d1e10/029a62e0/029d7880/029d0290)
//     0x02a697f0  agl::fx::DepthOfField::draw (985i, direct 02a6a8a0 + inlined 02a6a770/029a62e0/029a9880/029a9be0)
//     0x02a6a8a0  agl::fx::DepthOfField::drawCoc (734i, inlined 029d1e10/02a6a770/029a62e0/029a9880/029d7880)
//     0x02a28bd0  agl::RenderDisplay::executeDisplayLists (128i, direct NVN CallCommands)
//     0x02afa160  gsys::ModelScene::sortAndDispatchStage2 (23i, 100% direct-call HLEs 02a09530/029b6380/02af9410)
//     0x02a08b00  agl::RenderBuffer::allocFBWrapper (29i, direct-call hle_game_02a08370)
//     0x029d7540  agl::TextureData::initialize (69i, inlined 029c3a40)
//     0x016636f0  agl::RenderTargetColor::applyTextureData (77i, out-of-line ldx32/stx32 atomics)
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) minimize register pressure on Espresso PPC32.
// FP contraction is strictly disabled (#pragma STDC FP_CONTRACT OFF + GCC optimize fp-contract=off).
// All guest atomics delegate to out-of-line ldx32/stx32 in cpu_atomics.c -> ZERO inline lwarx/stwcx.
// ZERO 64-bit atomics on PPC32, ZERO __thread / TLS variables, ZERO undefined weak relocations.
// All callee-saved guest registers (x[19]..x[29], x[30], d[8]..d[15], sp) are strictly preserved.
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
#include "nvn.h"
#include "rt.h"
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
#ifndef ACNH_COLD
#define ACNH_COLD
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

#ifdef __WIIU__
extern float __ieee754_sqrtf(float);
static inline float t49_sqrtf(float x) { return __ieee754_sqrtf(x); }
#else
static inline float t49_sqrtf(float x) { return sqrtf(x); }
#endif

// ============================================================================
// Forward declarations for all 15 exported T49 HLE functions & registration
// ============================================================================
// Group 1 — Per-Shape Draw Leaves (5 PCs)
void hle_game_02adcdf0(Cpu *c);
void hle_game_02a2cf90(Cpu *c);
void hle_game_02a2ce50(Cpu *c);
void hle_game_02ac3670(Cpu *c);
void hle_game_02ae76c0(Cpu *c);
// Group 2 — Fog UBO & TextureSampler Leaves (3 PCs)
void hle_game_02addf10(Cpu *c);
void hle_game_029cc2d0(Cpu *c);
void hle_game_029cb730(Cpu *c);
// Group 3 — Stage-8 Post-FX, DisplayList, Stage-2 Sort & Stage-0 Leaves (8 PCs)
void hle_game_029fa3d0(Cpu *c);
void hle_game_02a697f0(Cpu *c);
void hle_game_02a6a8a0(Cpu *c);
void hle_game_02a28bd0(Cpu *c);
void hle_game_02afa160(Cpu *c);
void hle_game_02a08b00(Cpu *c);
void hle_game_029d7540(Cpu *c);
void hle_game_016636f0(Cpu *c);

const GameHotHleEntry *game_hot_hle_t49_entries(uint32_t *out_count);
const GameHotHleEntry *game_hot_hle_t49_wave_l_render_leaves_entries(uint32_t *out_count);
#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t49_register(void);
void register_game_hot_hle_t49(void);
#endif

// ============================================================================
// Common endian-safe memory, float, atomic, and dispatch helpers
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

// Raw host-endian 32-bit/64-bit opaque byte copy (ZERO endian swaps on Big-Endian PPC32).
ACNH_ALWAYS_INLINE void m_copy_raw16(uint8_t *m, uint32_t dst, uint32_t src) {
    *(acnh_u32u *)(m + dst + 0u)  = *(const acnh_u32u *)(m + src + 0u);
    *(acnh_u32u *)(m + dst + 4u)  = *(const acnh_u32u *)(m + src + 4u);
    *(acnh_u32u *)(m + dst + 8u)  = *(const acnh_u32u *)(m + src + 8u);
    *(acnh_u32u *)(m + dst + 12u) = *(const acnh_u32u *)(m + src + 12u);
}

ACNH_ALWAYS_INLINE uint32_t t49_f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof(u));
    return u;
}

ACNH_ALWAYS_INLINE float t49_u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

ACNH_ALWAYS_INLINE float t49_fneg_f32(float f) {
    return t49_u32_to_f32(t49_f32_to_u32(f) ^ 0x80000000u);
}

// Exact ARM64 FMIN Sd, Sn, Sm (propagates quieted NaN, -0.0 < +0.0)
ACNH_ALWAYS_INLINE float t49_fmin_f32(float a, float b) {
    if (a != a) return t49_u32_to_f32(t49_f32_to_u32(a) | 0x00400000u);
    if (b != b) return t49_u32_to_f32(t49_f32_to_u32(b) | 0x00400000u);
    if (a == 0.0f && b == 0.0f) {
        return ((t49_f32_to_u32(a) | t49_f32_to_u32(b)) & 0x80000000u) ? -0.0f : 0.0f;
    }
    return (a < b) ? a : b;
}

// Exact ARM64 FMAXNM Sd, Sn, Sm (returns non-NaN operand if one is NaN; +0.0 > -0.0)
ACNH_ALWAYS_INLINE float t49_fmaxnm_f32(float a, float b) {
    if (a != a) {
        if (b != b) return t49_u32_to_f32(t49_f32_to_u32(a) | 0x00400000u);
        return b;
    }
    if (b != b) return a;
    if (a == 0.0f && b == 0.0f) {
        return ((t49_f32_to_u32(a) & t49_f32_to_u32(b)) & 0x80000000u) ? -0.0f : 0.0f;
    }
    return (a > b) ? a : b;
}

// Exact ARM64 FCVTZS Wd, Sn (saturating signed int32 conversion; NaN -> 0)
ACNH_ALWAYS_INLINE int32_t t49_fcvtzs_f32(float x) {
    if (x != x) return 0;
    if (x >= 2147483648.0f) return 0x7fffffff;
    if (x <= -2147483648.0f) return (int32_t)0x80000000u;
    return (int32_t)x;
}

// Exact ARM64 FCVTZU Wd, Sn (saturating unsigned int32 conversion; NaN / <=0 -> 0)
ACNH_ALWAYS_INLINE uint32_t t49_fcvtzu_f32(float x) {
    if (x != x || x <= 0.0f) return 0u;
    if (x >= 4294967296.0f) return 0xffffffffu;
    return (uint32_t)x;
}

ACNH_ALWAYS_INLINE void t49_v_set_u32_zero_hi(Cpu *c, unsigned reg, uint32_t bits) {
    uint8_t *dst = c->v[reg].b;
    le_st32(dst, bits);
    memset(dst + 4, 0, 12);
}

ACNH_ALWAYS_INLINE void t49_v_setf32_zero_hi(Cpu *c, unsigned reg, float val) {
    t49_v_set_u32_zero_hi(c, reg, t49_f32_to_u32(val));
}

ACNH_ALWAYS_INLINE float t49_v_get_f32(const Cpu *c, unsigned reg) {
    return t49_u32_to_f32(le_ld32(c->v[reg].b));
}

// Wave W.6: Acquire-load helper for lockless zero-dirty fast-path check in t49_shader_prog_sync
// (0u is byte-order invariant on BE PPC32 & LE host; compiles to lwz + barrier, zero lwarx/stwcx.).
ACNH_ALWAYS_INLINE uint32_t t49_load_acq_raw32(const uint8_t *m, uint32_t a) {
    const uint8_t *p = m + a;
    if (__builtin_expect(((uintptr_t)p & 3u) == 0u, 1)) {
        return __atomic_load_n((const volatile uint32_t *)p, __ATOMIC_ACQUIRE);
    }
    uint32_t v = m_ld32(m, a);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return v;
}

// Out-of-line atomic RMW helpers (ZERO inline lwarx/stwcx. on PPC32)
ACNH_ALWAYS_INLINE uint32_t t49_atomic_fetch_add32(Cpu *c, uint32_t a, uint32_t add) {
#ifdef GAME_HOT_HLE_STANDALONE
    uint32_t old = m_ld32(c->mem, a);
    m_st32(c->mem, a, old + add);
    return old;
#else
    uint32_t old;
    do {
        old = (uint32_t)ldx32(c, (uint64_t)a);
    } while (stx32(c, (uint64_t)a, (uint64_t)(old + add)) != 0u);
    return old;
#endif
}

ACNH_ALWAYS_INLINE uint32_t t49_atomic_fetch_sub32(Cpu *c, uint32_t a, uint32_t sub) {
    return t49_atomic_fetch_add32(c, a, 0u - sub);
}

ACNH_ALWAYS_INLINE uint32_t t49_atomic_fetch_or32(Cpu *c, uint32_t a, uint32_t bits) {
#ifdef GAME_HOT_HLE_STANDALONE
    uint32_t old = m_ld32(c->mem, a);
    m_st32(c->mem, a, old | bits);
    return old;
#else
    uint32_t old;
    do {
        old = (uint32_t)ldx32(c, (uint64_t)a);
    } while (stx32(c, (uint64_t)a, (uint64_t)(old | bits)) != 0u);
    return old;
#endif
}

ACNH_ALWAYS_INLINE void t49_atomic_store32(Cpu *c, uint32_t a, uint32_t val) {
#ifdef GAME_HOT_HLE_STANDALONE
    m_st32(c->mem, a, val);
#else
    do {
        (void)ldx32(c, (uint64_t)a);
    } while (stx32(c, (uint64_t)a, (uint64_t)val) != 0u);
#endif
}

ACNH_ALWAYS_INLINE void t49_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

ACNH_ALWAYS_INLINE void t49_tailcall(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

ACNH_ALWAYS_INLINE void t49_call_self(Cpu *c, void (*fn)(Cpu *), uint64_t pc, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    (void)pc;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
#else
    (void)fn;
    t49_call(c, pc, ret_lr);
#endif
}

ACNH_ALWAYS_INLINE void t49_tail_self(Cpu *c, void (*fn)(Cpu *), uint64_t pc) {
#ifndef GAME_HOT_HLE_STANDALONE
    (void)pc;
    fn(c);
#else
    (void)fn;
    t49_tailcall(c, pc);
#endif
}

// Sibling HLE weak fallbacks (ZERO undefined weak relocations in RPX!)
#ifndef GAME_HOT_HLE_STANDALONE
extern void hle_sead_cs_lock(Cpu *c);
extern void hle_sead_cs_unlock(Cpu *c);

#define T49_WEAK_FALLBACK(sym, pc_u64) \
    __attribute__((weak)) void sym(Cpu *c) { \
        c->pc = (pc_u64); \
        rt_dispatch(c); \
    }

T49_WEAK_FALLBACK(hle_game_01667160, 0x01667160ull)
T49_WEAK_FALLBACK(hle_game_028fa0e0, 0x028fa0e0ull)
T49_WEAK_FALLBACK(hle_game_028fa620, 0x028fa620ull)
T49_WEAK_FALLBACK(hle_game_028fa790, 0x028fa790ull)
T49_WEAK_FALLBACK(hle_game_029a6380, 0x029a6380ull)
T49_WEAK_FALLBACK(hle_game_029a9960, 0x029a9960ull)
T49_WEAK_FALLBACK(hle_game_029b6380, 0x029b6380ull)
T49_WEAK_FALLBACK(hle_game_029c3a70, 0x029c3a70ull)
T49_WEAK_FALLBACK(hle_game_029ca700, 0x029ca700ull)
T49_WEAK_FALLBACK(hle_game_029d9dc0, 0x029d9dc0ull)
T49_WEAK_FALLBACK(hle_game_029daa30, 0x029daa30ull)
T49_WEAK_FALLBACK(hle_game_02a09530, 0x02a09530ull)
T49_WEAK_FALLBACK(hle_game_02a6b420, 0x02a6b420ull)
T49_WEAK_FALLBACK(hle_game_02af9410, 0x02af9410ull)
#undef T49_WEAK_FALLBACK

__attribute__((weak)) bool acnh_perf_should_skip_bloom(void) { return false; }
__attribute__((weak)) bool acnh_perf_should_trim_bloom_tail(void) { return false; }

// Wave W.6 direct VBO bind helper (exported by cmdbuf.c / nvn.h)
extern void nvn_cbx_bind_vbo(NvnCmdBufEx *cbx, uint32_t idx, uint64_t gpu_addr, uint64_t size);
#ifndef __WIIU__
// Weak fallbacks so standalone non-cmdbuf host link tests (test_wave_l_t49.py) link cleanly;
// strongly overridden by runtime/nvn/cmdbuf.c in full runtime builds.
__attribute__((weak)) NvnCmdBufEx *nvn_resolve_cbx(const uint8_t *mem, uint32_t cmdbuf_va) {
    (void)mem;
    (void)cmdbuf_va;
    return NULL;
}
__attribute__((weak)) void nvn_cbx_bind_ubo4(NvnCmdBufEx *cbx, uint32_t slot,
                                             uint64_t gpu_addr, uint64_t size) {
    (void)cbx; (void)slot; (void)gpu_addr; (void)size;
}
__attribute__((weak)) void nvn_cbx_bind_tex(NvnCmdBufEx *cbx, uint32_t stage,
                                            uint32_t slot, uint64_t handle) {
    (void)cbx; (void)stage; (void)slot; (void)handle;
}
__attribute__((weak)) void nvn_cbx_bind_vbo(NvnCmdBufEx *cbx, uint32_t idx,
                                            uint64_t gpu_addr, uint64_t size) {
    (void)cbx; (void)idx; (void)gpu_addr; (void)size;
}
#endif

ACNH_ALWAYS_INLINE void t49_call_weak(Cpu *c, void (*fn)(Cpu *), uint64_t pc, uint64_t ret_lr) {
    (void)pc;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}

ACNH_ALWAYS_INLINE void t49_tail_weak(Cpu *c, void (*fn)(Cpu *), uint64_t pc) {
    (void)pc;
    fn(c);
}
#else
#define t49_call_weak(c, fn, pc, ret_lr) t49_call((c), (pc), (ret_lr))
#define t49_tail_weak(c, fn, pc)         t49_tailcall((c), (pc))
#endif

ACNH_ALWAYS_INLINE void t49_cs_lock(Cpu *c, uint32_t cs_va, uint64_t ret_lr) {
    c->x[0] = (uint64_t)cs_va;
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    hle_sead_cs_lock(c);
#else
    t49_call(c, 0x029a25a0ull, ret_lr);
#endif
}

ACNH_ALWAYS_INLINE void t49_cs_unlock(Cpu *c, uint32_t cs_va, uint64_t ret_lr) {
    c->x[0] = (uint64_t)cs_va;
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    hle_sead_cs_unlock(c);
#else
    t49_call(c, 0x029a25c0ull, ret_lr);
#endif
}

// ============================================================================
// Direct NVN C bridge dispatch (10 NVN procs cached at registration)
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE

#define T49_NVN_PROCS(X) \
    X(nvnBufferGetAddress) \
    X(nvnCommandBufferBarrier) \
    X(nvnCommandBufferBindTexture) \
    X(nvnCommandBufferBindUniformBuffer) \
    X(nvnCommandBufferBindVertexBuffer) \
    X(nvnCommandBufferCallCommands) \
    X(nvnCommandBufferDrawElements) \
    X(nvnCommandBufferUpdateUniformBuffer) \
    X(nvnDeviceGetTextureHandle) \
    X(nvnMemoryPoolMap) \
    X(nvnTextureBuilderGetStorageSize) \
    X(nvnTextureBuilderSetStorage) \
    X(nvnTextureInitialize) \
    X(nvnTextureSetDebugLabel)

#define T49_DECL_NVN(name) \
    static HostFn   s_t49_fn_##name   = NULL; \
    static uint32_t s_t49_va_##name   = 0u; \
    static uint32_t s_t49_slot_##name = 0u;
T49_NVN_PROCS(T49_DECL_NVN)
#undef T49_DECL_NVN

ACNH_ALWAYS_INLINE uint32_t t49_ld32_relaxed(const uint32_t *p) {
#ifdef __WIIU__
    return *p;
#else
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#endif
}

ACNH_ALWAYS_INLINE void t49_st32_relaxed(uint32_t *p, uint32_t v) {
#ifdef __WIIU__
    *p = v;
#else
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
#endif
}

ACNH_ALWAYS_INLINE uint32_t t49_nvn_resolve_slot(const uint8_t *m, uint32_t got_va,
                                                 uint32_t *slot_cache) {
    uint32_t slot = t49_ld32_relaxed(slot_cache);
    if (__builtin_expect(slot == 0u, 0)) {
        slot = m_ldp32(m, got_va);
        t49_st32_relaxed(slot_cache, slot);
    }
    return slot;
}

ACNH_ALWAYS_INLINE int t49_nvn_is_direct(const uint8_t *m, uint32_t got_va,
                                         uint32_t *slot_cache, uint32_t expected_va,
                                         HostFn direct_fn) {
    if (__builtin_expect(direct_fn == NULL || expected_va == 0u, 0)) return 0;
    uint32_t slot = t49_nvn_resolve_slot(m, got_va, slot_cache);
    uint32_t lo   = m_ld32(m, slot);
    uint32_t hi   = m_ld32(m, slot + 4u);
    return (lo == expected_va && hi == 0u);
}

ACNH_ALWAYS_INLINE void t49_call_nvn_direct(Cpu *c, uint32_t got_va, uint32_t *slot_cache,
                                            uint32_t expected_va, HostFn direct_fn,
                                            uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t slot = t49_nvn_resolve_slot(m, got_va, slot_cache);
    uint32_t lo   = m_ld32(m, slot);
    uint32_t hi   = m_ld32(m, slot + 4u);
    if (__builtin_expect(direct_fn != NULL && expected_va != 0u &&
                         lo == expected_va && hi == 0u, 1)) {
        direct_fn(c);
        return;
    }
    t49_call(c, ((uint64_t)hi << 32) | (uint64_t)lo, ret_lr);
}

#define T49_NVN_IS_DIRECT(m, got_va, proc_name) \
    t49_nvn_is_direct((m), (got_va), &s_t49_slot_##proc_name, s_t49_va_##proc_name, s_t49_fn_##proc_name)

#define T49_CALL_NVN(c, got_va, proc_name, ret_lr) \
    t49_call_nvn_direct((c), (got_va), &s_t49_slot_##proc_name, s_t49_va_##proc_name, s_t49_fn_##proc_name, (ret_lr))

#define T49_TAIL_NVN(c, got_va, proc_name) \
    t49_call_nvn_direct((c), (got_va), &s_t49_slot_##proc_name, s_t49_va_##proc_name, s_t49_fn_##proc_name, (c)->x[30])

#else

#define T49_NVN_IS_DIRECT(m, got_va, proc_name) (0)

#define T49_CALL_NVN(c, got_va, proc_name, ret_lr) \
    do { \
        uint32_t _sl = m_ldp32((c)->mem, (got_va)); \
        t49_call((c), m_ld64((c)->mem, _sl), (ret_lr)); \
    } while (0)

#define T49_TAIL_NVN(c, got_va, proc_name) \
    do { \
        uint32_t _sl = m_ldp32((c)->mem, (got_va)); \
        t49_tailcall((c), m_ld64((c)->mem, _sl)); \
    } while (0)

#endif

// ============================================================================
// Pure inlined leaf helpers shared across Groups 1-3
// ============================================================================

// Inlined 0x029c83a0 (3 insns): zero 32 bytes
ACNH_ALWAYS_INLINE void t49_zero32(uint8_t *m, uint32_t dst) {
    m_st64(m, dst + 0x10u, 0ull);
    m_st64(m, dst + 0x18u, 0ull);
    m_st64(m, dst + 0x00u, 0ull);
    m_st64(m, dst + 0x08u, 0ull);
}

// Inlined 0x029c3a40 (3 insns): clear offset 0 (u32) and offsets 8..0x17 (16B); leaves +4 untouched
ACNH_ALWAYS_INLINE void t49_clear_gpu_addr(uint8_t *m, uint32_t dst) {
    m_st32(m, dst + 0x00u, 0u);
    m_st64(m, dst + 0x08u, 0ull);
    m_st64(m, dst + 0x10u, 0ull);
}

// Inlined 0x029d0290 (5 insns): zero 64 bytes at [dst+0x20..dst+0x5f]
ACNH_ALWAYS_INLINE void t49_zero_rt_targets(uint8_t *m, uint32_t dst) {
    m_st64(m, dst + 0x50u, 0ull);
    m_st64(m, dst + 0x58u, 0ull);
    m_st64(m, dst + 0x40u, 0ull);
    m_st64(m, dst + 0x48u, 0ull);
    m_st64(m, dst + 0x30u, 0ull);
    m_st64(m, dst + 0x38u, 0ull);
    m_st64(m, dst + 0x20u, 0ull);
    m_st64(m, dst + 0x28u, 0ull);
}

// Inlined 0x029d7880 (7 insns): agl::TextureData::getDepth
ACNH_ALWAYS_INLINE uint32_t t49_tex_get_depth(const uint8_t *m, uint32_t tex) {
    return (m_ld16(m, tex + 0x3au) == 3u) ? (uint32_t)m_ld16(m, tex + 0x32u) : 1u;
}

// Inlined 0x029c8460 (71 insns): agl::TextureData::operator== (compares [0..11] and [0x1a..0x1e])
ACNH_ALWAYS_INLINE int t49_tex_view_eq(const uint8_t *m, uint32_t a, uint32_t b) {
    if (*(const acnh_u32u *)(m + a + 0u) != *(const acnh_u32u *)(m + b + 0u)) return 0;
    if (*(const acnh_u32u *)(m + a + 4u) != *(const acnh_u32u *)(m + b + 4u)) return 0;
    if (*(const acnh_u32u *)(m + a + 8u) != *(const acnh_u32u *)(m + b + 8u)) return 0;
    if (m_ld8(m, a + 0x1eu) != m_ld8(m, b + 0x1eu)) return 0;
    return *(const acnh_u32u *)(m + a + 0x1au) == *(const acnh_u32u *)(m + b + 0x1au);
}

// Inlined 0x029a62e0 (39 insns): sead::GraphicsContext::GraphicsContext()
static void t49_gfx_ctx_init(uint8_t *m, uint32_t dst) {
    m_st32(m, dst + 0x00u, 0x00000101u);
    m_st64(m, dst + 0x04u, 0x3f800000000000ffull);
    m_st64(m, dst + 0x0cu, 0x3f8000003f800000ull);
    m_st64(m, dst + 0x14u, 0x000000003f800000ull);
    m_st32(m, dst + 0x1cu, 0xffffffffu);
    const uint64_t x9  = 0x0505010106060505ull;
    const uint64_t x10 = 0x0101060605050101ull;
    const uint64_t x8  = 0x0606050501010606ull;
    m_st64(m, dst + 0x20u, 0xffffffff00000000ull);
    m_st64(m, dst + 0x28u, x9);
    m_st64(m, dst + 0x30u, x8);
    m_st64(m, dst + 0x38u, x10);
    m_st64(m, dst + 0x40u, x9);
    m_st64(m, dst + 0x48u, x8);
    m_st64(m, dst + 0x50u, x10);
    m_st64(m, dst + 0x58u, 0ull);
    m_st32(m, dst + 0x60u, 0u);
    m_st16(m, dst + 0x64u, 0x0204u);
    m_st8(m,  dst + 0x66u, 5u);
    m_st32(m, dst + 0x67u, 0x01010101u);
    m_st16(m, dst + 0x6bu, 0x0202u);
    m_st8(m,  dst + 0x6du, 0u);
    m_st8(m,  dst + 0x6eu, 0u);
    m_st32(m, dst + 0x70u, 0xffffffffu);
}

// Inlined 0x029a9880 (33 insns): sead::Viewport::Viewport(const LogicalFrameBuffer&)
static void t49_viewport_from_fb(uint8_t *m, uint32_t dst, uint32_t fb) {
    uint64_t vt = m_ld64(m, 0x043198e0u) + 0x10ull;
    m_st64(m, dst + 0x00u, vt);
    m_st64(m, dst + 0x08u, 0x7f7fffff7f7fffffull);
    m_st64(m, dst + 0x10u, 0xff7fffffff7fffffull);
    uint32_t dev_ori = m_ld32(m, m_ldp32(m, 0x04319870u));
    m_st32(m, dst + 0x18u, dev_ori);
    m_st64(m, dst + 0x1cu, 0x3f80000000000000ull);
    if (dev_ori <= 5u) {
        float s0, s1;
        if (((1u << dev_ori) & 0x39u) != 0u) {
            s0 = m_ldf32(m, fb + 0x08u);
            s1 = m_ldf32(m, fb + 0x0cu);
        } else {
            s1 = m_ldf32(m, fb + 0x08u);
            s0 = m_ldf32(m, fb + 0x0cu);
        }
        float z = 0.0f;
        m_stf32(m, dst + 0x08u, t49_fmin_f32(s0, z));
        m_stf32(m, dst + 0x0cu, t49_fmin_f32(s1, z));
        m_stf32(m, dst + 0x10u, t49_fmaxnm_f32(s0, z));
        m_stf32(m, dst + 0x14u, t49_fmaxnm_f32(s1, z));
    }
}

// Inlined 0x029a9be0 (31 insns): sead::Viewport::getOnFrameBufferSize
static void t49_viewport_get_fb_size(uint8_t *m, uint32_t vp, uint32_t out_v2, uint32_t fb) {
    float s0 = m_ldf32(m, vp + 0x10u);
    float s2 = m_ldf32(m, vp + 0x14u);
    float s1 = m_ldf32(m, vp + 0x08u);
    float s3 = m_ldf32(m, vp + 0x0cu);
    float dx = s0 - s1;
    float dy = s2 - s3;
    m_stf32(m, out_v2 + 0u, dx);
    m_stf32(m, out_v2 + 4u, dy);
    uint32_t ori = m_ld32(m, vp + 0x18u);
    float vx, vy;
    if ((uint32_t)(ori - 1u) <= 1u) {
        vx = dy;
        vy = dx;
        m_stf32(m, out_v2 + 0u, dy);
        m_stf32(m, out_v2 + 4u, dx);
    } else {
        vx = dx;
        vy = dy;
    }
    vx = vx / m_ldf32(m, fb + 0x08u);
    m_stf32(m, out_v2 + 0u, vx);
    vy = vy / m_ldf32(m, fb + 0x0cu);
    m_stf32(m, out_v2 + 4u, vy);
    float fb_w = m_ldf32(m, fb + 0x18u) - m_ldf32(m, fb + 0x10u);
    vx = vx * fb_w;
    m_stf32(m, out_v2 + 0u, vx);
    float fb_h = m_ldf32(m, fb + 0x1cu) - m_ldf32(m, fb + 0x14u);
    vy = vy * fb_h;
    m_stf32(m, out_v2 + 4u, vy);
}

// Inlined 0x029d1e10 (16 insns): agl::ShaderProgram::setUniform -> nvnCommandBufferUpdateUniformBuffer
static void t49_update_uniform_029d1e10(Cpu *c, uint32_t loc_va, uint32_t draw_ctx,
                                        uint32_t n_words, uint32_t data_va, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t ubo_mgr = m_ldp32(m, m_ldp32(m, 0x04319bc8u));
    c->x[0] = m_ld64(m, draw_ctx + 0xc0u);
    c->x[1] = m_ld64(m, ubo_mgr + 0x70u);
    c->x[2] = m_ld64(m, ubo_mgr + 0x18u);
    c->x[3] = (uint64_t)(int64_t)(int32_t)m_ld32(m, loc_va);
    c->x[4] = (uint64_t)n_words << 2;
    c->x[5] = (uint64_t)data_va;
    T49_CALL_NVN(c, 0x04318898u, nvnCommandBufferUpdateUniformBuffer, ret_lr);
}

// Shared agl::ShaderProgram lock/sync at [prog + 0x14] (with precomputed or lazy sleep_ticks)
static void t49_shader_prog_sync(Cpu *c, uint32_t prog, uint64_t precomp_ticks, int use_precomp,
                                 uint64_t lr_5320, uint64_t lr_2f90) {
    uint32_t lock_va = prog + 0x14u;
    // Wave W.6: Lockless acquire-load zero-dirty fast path (exact same SMP proof as 029d9dc0
    // in t12_nvn.c:804 — [lock_va] clears monotonically via release stx32 after 0x029d5320).
    if (__builtin_expect(t49_load_acq_raw32(c->mem, lock_va) == 0u, 1)) {
        return;
    }
    uint32_t old = t49_atomic_fetch_or32(c, lock_va, 0x80000000u);
    if (__builtin_expect((old & 0x7fffffffu) != 0u, 0)) {
        if ((old & 0x80000000u) == 0u) {
            c->x[0] = (uint64_t)prog;
            c->x[1] = (uint64_t)old;
            t49_call(c, 0x029d5320ull, lr_5320);
        } else if ((m_ld32(c->mem, lock_va) & 0x80000000u) != 0u) {
            uint64_t ticks = precomp_ticks;
            if (!use_precomp) {
                int64_t freq = (int64_t)m_ld64(c->mem, m_ldp32(c->mem, 0x042d1150u));
                ticks = (uint64_t)(freq / 1000000ll);
            }
            while ((m_ld32(c->mem, lock_va) & 0x80000000u) != 0u) {
                c->x[0] = ticks;
                t49_call(c, 0x029a2f90ull, lr_2f90);
            }
        }
    }
    t49_atomic_store32(c, lock_va, 0u);
}

// Inlined 0x02a6a770 (74 insns): agl::fx::DepthOfField quad texture bind + drawElements
static void t49_dof_draw_quad_02a6a770(Cpu *c, uint32_t draw_ctx, uint32_t prog, uint32_t sampler) {
    const uint8_t *m = c->mem;
    t49_shader_prog_sync(c, prog, 0ull, 0, 0x02a6a7b8ull, 0x02a6a7f4ull);

    c->x[0] = (uint64_t)sampler;
    c->x[1] = (uint64_t)draw_ctx;
    c->x[2] = m_ld64(m, prog + 0x68u);
    c->x[3] = 0xffffffffull;
    c->x[4] = 0ull;
    t49_call_weak(c, hle_game_029d9dc0, 0x029d9dc0ull, 0x02a6a820ull);

    uint32_t quad_mgr = m_ldp32(m, m_ldp32(m, 0x042e8368u));
    uint32_t count    = m_ld32(m, quad_mgr + 0x480u);
    if (count == 0u) return;

    uint32_t prim   = m_ld32(m, quad_mgr + 0x464u);
    uint64_t cmdbuf = m_ld64(m, draw_ctx + 0xc0u);
    uint64_t ib_gpu;
    if (T49_NVN_IS_DIRECT(m, 0x042e7890u, nvnBufferGetAddress)) {
        ib_gpu = m_ld64(m, quad_mgr + 0x488u);
    } else {
        c->x[0] = (uint64_t)(quad_mgr + 0x488u);
        T49_CALL_NVN(c, 0x042e7890u, nvnBufferGetAddress, 0x02a6a850ull);
        ib_gpu = c->x[0];
    }

    uint32_t idx_type = m_ld32(m, quad_mgr + 0x460u);
    c->x[0] = cmdbuf;
    c->x[1] = (uint64_t)prim;
    c->x[2] = (uint64_t)idx_type;
    c->x[3] = (uint64_t)count;
    c->x[4] = ib_gpu;
    T49_CALL_NVN(c, 0x042e7898u, nvnCommandBufferDrawElements, 0x02a6a884ull);
}

// ============================================================================
// GROUP 1: Per-Shape Draw Leaves inside hle_game_02adc4e0 (4 PCs)
// ============================================================================

// 1. 0x02adcdf0 (65i pure leaf): gsys::ModelMaterial::setRenderState
ACNH_HOT void hle_game_02adcdf0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t x1 = (uint32_t)c->x[1];

    uint32_t mode = (uint32_t)m_ld8(m, x1 + 9u) & 7u;
    if (mode != 5u && mode != 2u) return;

    if (m_ld32(m, x1 + 0x18u) == 0u) {
        m_st32(m, x0 + 0x1e4u, 0u);
    } else {
        m_st32(m, x0 + 0x1e4u, (uint32_t)m_ld8(m, x0 + 0x35u));
        // Raw LE 16-byte copy: [x1+0x1c..0x2b] -> [x0+0x1e8..0x1f7]
        m_copy_raw16(m, x0 + 0x1e8u, x1 + 0x1cu);
        // Raw LE 48-byte copy: [x1+0x3c..0x6b] -> [x0+0x208..0x237]
        m_copy_raw16(m, x0 + 0x208u, x1 + 0x3cu);
        m_copy_raw16(m, x0 + 0x218u, x1 + 0x4cu);
        m_copy_raw16(m, x0 + 0x228u, x1 + 0x5cu);
    }

    if (((uint32_t)m_ld8(m, x1 + 9u) & 7u) == 5u &&
        (m_ld8(m, x0 + 0x36u) & 0x10u) != 0u) {
        m_st16(m, x0 + 0x1e0u, m_ld16(m, x1 + 0x14u));
        m_st8(m,  x0 + 0x244u, m_ld8(m,  x1 + 0x78u));
    }
}

// 2. 0x02a2cf90 (79i): agl::UniformBlock::bind
ACNH_HOT void hle_game_02a2cf90(Cpu *c) {
    if (c->x[3] == 0ull) return;

    const uint8_t *m = c->mem;
    uint32_t x22 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t x2  = (uint32_t)c->x[2];
    uint64_t x21 = (uint64_t)(uint32_t)c->x[3];

#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(T49_NVN_IS_DIRECT(m, 0x042e7890u, nvnBufferGetAddress) &&
                         T49_NVN_IS_DIRECT(m, 0x04317c90u, nvnCommandBufferBindUniformBuffer), 1)) {
        uint32_t loc32 = m_ld32(m, x19);
        if (loc32 == 0xffffffffu) return;
        uint64_t gpu_addr = m_ld64(m, m_ldp32(m, x2 + 8u));
        uint64_t cmdbuf   = m_ld64(m, x22 + 0xc0u);
        NvnCmdBufEx *cbx  = nvn_resolve_cbx(m, (uint32_t)cmdbuf);
        if (__builtin_expect(cbx != NULL, 1)) {
            nvn_cbx_bind_ubo4(cbx, loc32, gpu_addr, x21);
            return;
        }
        static const uint32_t k_nvn_stage[4] = { 0u, 1u, 2u, 5u };
        for (uint32_t i = 0u; i < 4u; i++) {
            uint8_t raw = (uint8_t)(loc32 >> (i << 3));
            if (raw == 0xffu) continue;
            c->x[0] = cmdbuf;
            c->x[1] = (uint64_t)k_nvn_stage[i];
            c->x[2] = (uint64_t)(uint32_t)(int32_t)(int8_t)raw;
            c->x[3] = gpu_addr;
            c->x[4] = x21;
            hle_nvnCommandBufferBindUniformBuffer(c);
        }
        return;
    }
#endif

    c->x[0] = m_ld64(m, x2 + 8u);
    T49_CALL_NVN(c, 0x042e7890u, nvnBufferGetAddress, 0x02a2cfc4ull);
    uint64_t gpu_addr = c->x[0];
    uint64_t cmdbuf   = m_ld64(m, x22 + 0xc0u);

    static const uint64_t k_ret_lrs[3] = {
        0x02a2d008ull, 0x02a2d040ull, 0x02a2d078ull
    };
    for (uint32_t i = 0u; i < 4u; i++) {
        uint8_t raw = m_ld8(m, x19 + i);
        if (raw == 0xffu) continue;
        // Inlined 4-insn 0x029ca890: *(u32*)(0x039d5490 + i*4) == k_nvn_stage[i]
        uint32_t stage = m_ld32(m, 0x039d5490u + (i << 2));
        c->x[0] = cmdbuf;
        c->x[1] = (uint64_t)stage;
        c->x[2] = (uint64_t)(uint32_t)(int32_t)(int8_t)raw;
        c->x[3] = gpu_addr;
        c->x[4] = x21;
        if (i < 3u) {
            T49_CALL_NVN(c, 0x04317c90u, nvnCommandBufferBindUniformBuffer, k_ret_lrs[i]);
        } else {
            T49_TAIL_NVN(c, 0x04317c90u, nvnCommandBufferBindUniformBuffer);
        }
    }
}

// 3. 0x02ac3670 (50i): gsys::ModelShape::bindVertexAndUBO
//    Inlines 0x02a2c850 (7i), 0x02a2c870 (32i), 0x02ac5870 (14i) and direct-calls 0x02a2cf90.
ACNH_HOT void hle_game_02ac3670(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t x21 = (uint32_t)c->x[2];
    uint32_t w20 = (uint32_t)c->x[3];
    uint32_t w4  = (uint32_t)c->x[4];

    int32_t  w8  = (int32_t)(w4 + (w20 << 2));
    uint32_t x23 = (uint32_t)((int64_t)x0 + (int64_t)w8 * 0x38ll);
    uint64_t x22 = m_ld64(m, x23 + 0x20u);
    if (x22 == 0ull) return;

    uint64_t saved_sp = c->sp;
    uint32_t frame_sp = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)frame_sp;

    // Inlined 0x02a2c850([x23 + 0x28], x19): bind vertex state via hle_game_028fa620
    uint32_t vtx = m_ldp32(m, x23 + 0x28u);
    if (m_ld8(m, vtx + 0x229u) != 0u) {
        c->x[0] = (uint64_t)(x19 + 8u);
        c->x[1] = (uint64_t)(vtx + 0x188u);
        t49_call_weak(c, hle_game_028fa620, 0x028fa620ull, 0x02ac36b8ull);
    }

    // Inlined 0x02a2c870([x23 + 0x28], x19): bind vertex buffers
    vtx = m_ldp32(m, x23 + 0x28u);
    if (m_ld8(m, vtx + 0x229u) != 0u && m_ld8(m, vtx) != 0u) {
        int did_direct_vbo = 0;
#ifndef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect(T49_NVN_IS_DIRECT(m, 0x042e7890u, nvnBufferGetAddress) &&
                             T49_NVN_IS_DIRECT(m, 0x04317be0u, nvnCommandBufferBindVertexBuffer), 1)) {
            uint64_t cmdbuf  = m_ld64(m, x19 + 0xc0u);
            NvnCmdBufEx *cbx = nvn_resolve_cbx(m, (uint32_t)cmdbuf);
            if (__builtin_expect(cbx != NULL, 1)) {
                uint32_t n_vb = (uint32_t)m_ld8(m, vtx);
                uint32_t cur  = vtx + 0x14u;
                for (uint32_t idx = 0u; idx < n_vb; idx++, cur += 0x18u) {
                    uint32_t buf_p    = m_ldp32(m, cur - 0xcu);
                    uint64_t gpu_addr = m_ld64(m, m_ldp32(m, buf_p + 8u));
                    uint64_t size     = (uint64_t)m_ld32(m, cur + 0u);
                    nvn_cbx_bind_vbo(cbx, idx, gpu_addr, size);
                }
                did_direct_vbo = 1;
            }
        }
#endif
        if (__builtin_expect(!did_direct_vbo, 0)) {
            uint32_t sub_sp = frame_sp - 0x40u;
            c->sp = (uint64_t)sub_sp;
            uint32_t idx = 0u;
            uint32_t cur = vtx + 0x14u;
            do {
                m_st64(m, sub_sp + 0u, 0ull);
                m_st64(m, sub_sp + 8u, 0ull);
                c->x[0] = m_ld64(m, cur - 0xcu);
                c->x[1] = (uint64_t)sub_sp;
                t49_call_weak(c, hle_game_028fa0e0, 0x028fa0e0ull, 0x02a2c8b4ull);

                uint32_t stride = m_ld32(m, cur - 4u);
                uint32_t size   = m_ld32(m, cur + 0u);
                c->x[0] = (uint64_t)(x19 + 8u);
                c->x[1] = (uint64_t)idx;
                c->x[2] = (uint64_t)sub_sp;
                c->x[3] = (uint64_t)stride;
                c->x[4] = (uint64_t)size;
                t49_call_weak(c, hle_game_028fa790, 0x028fa790ull, 0x02a2c8c8ull);

                idx++;
                cur += 0x18u;
            } while (idx < (uint32_t)m_ld8(m, vtx));
            c->sp = (uint64_t)frame_sp;
        }
    }

    // Inlined 0x02ac5870(x21, w20, (s8)[x23 + 0x43])
    int32_t  w2_idx = (int32_t)(int8_t)m_ld8(m, x23 + 0x43u);
    uint32_t arr20  = m_ldp32(m, x21 + 0x20u);
    uint64_t elem   = m_ld64(m, (uint32_t)((int64_t)arr20 + ((int64_t)w2_idx << 3)));
    uint32_t mask   = m_ld32(m, (uint32_t)elem + 0xc0u);
    uint64_t res    = 0ull;
    if ((mask & (1u << (w20 & 31u))) != 0u) {
        uint32_t cnt18 = m_ld32(m, x21 + 0x18u);
        uint64_t base  = (cnt18 > (uint32_t)w2_idx) ? elem : 0ull;
        res = base + 8ull;
    }

    c->sp = saved_sp;
    if (res == 0ull || (m_ld8(m, (uint32_t)res + 8u) & 1u) == 0u) return;

    uint32_t p0   = m_ldp32(m, (uint32_t)res);
    uint64_t arg2 = m_ld64(m, (uint32_t)res + 0x40u);
    int64_t  idx9 = (int64_t)(int8_t)m_ld8(m, p0 + 0xf3u);
    uint64_t arg3 = 0ull;
    if (idx9 >= 0) {
        uint32_t p58 = m_ldp32(m, p0 + 0x58u);
        arg3 = (uint64_t)m_ld16(m, (uint32_t)((int64_t)p58 + (idx9 << 5) + 0x1all));
    }

    c->x[0] = (uint64_t)x19;
    c->x[1] = x22 + 0xb4ull;
    c->x[2] = arg2;
    c->x[3] = arg3;
    c->x[4] = 0ull;
    t49_tail_self(c, hle_game_02a2cf90, 0x02a2cf90ull);
}

#if !defined(GAME_HOT_HLE_STANDALONE) && defined(__WIIU__)
static __attribute__((noinline, cold)) void t49_log_bad_02a2ce50(
    const uint8_t *m, uint32_t lim, int bad, uint32_t p8, uint32_t x21, uint32_t idx16,
    uint32_t mat32, uint32_t x19_32, int32_t cnt, int bad_k, uint32_t bad_w1,
    uint64_t arr, uint64_t bad_val) {
    static uint32_t s_bad_log_cnt = 0u;
    uint32_t seq = __atomic_fetch_add(&s_bad_log_cnt, 1u, __ATOMIC_RELAXED);
    if (seq >= 16u) return;
    char mname[48]; mname[0] = '\0';
    uint32_t p8_ae = 0u, p8_2e1 = 0u, p8_2e5 = 0u;
    if (p8 >= 0x03200000u && p8 + 0x2f0u < lim) {
        uint32_t res_mdl = m_ldp32(m, p8 + 0xd8u);
        if (res_mdl >= 0x03200000u && res_mdl + 0x10u < lim) {
            uint32_t pn = m_ldp32(m, res_mdl + 0x08u);
            if (pn >= 0x03200000u && pn + 0x30u < lim) {
                uint32_t nl = (uint32_t)m_ld16(m, pn);
                if (nl > 47u) nl = 47u;
                for (uint32_t j = 0u; j < nl; j++) mname[j] = (char)m_ld8(m, pn + 2u + j);
                mname[nl] = '\0';
            }
        }
        p8_ae  = (uint32_t)m_ld8(m, p8 + 0xaeu);
        p8_2e1 = (uint32_t)m_ld8(m, p8 + 0x2e1u);
        p8_2e5 = (uint32_t)m_ld8(m, p8 + 0x2e5u);
    }
    char matname[48]; matname[0] = '\0';
    uint32_t res_mat = (mat32 >= 0x03200000u && mat32 + 0x64u < lim) ? m_ldp32(m, mat32 + 0x00u) : 0u;
    if (res_mat >= 0x03200000u && res_mat + 0x20u < lim) {
        uint32_t pn = m_ldp32(m, res_mat + 0x08u);
        if (pn >= 0x03200000u && pn + 0x30u < lim) {
            uint32_t nl = (uint32_t)m_ld16(m, pn);
            if (nl > 47u) nl = 47u;
            for (uint32_t j = 0u; j < nl; j++) matname[j] = (char)m_ld8(m, pn + 2u + j);
            matname[nl] = '\0';
        }
    }
    uint32_t mat_tex_cnt = (res_mat >= 0x03200000u && res_mat + 0x70u < lim)
                         ? (uint32_t)m_ld8(m, res_mat + 0x62u) : 0xffu;
    int mat_ok = (mat32 >= 0x03200000u && mat32 + 0x64u < lim);
    LOG("[diag-02a2ce50 #%u] bad=%d p8=0x%08x('%s') x21=0x%08x idx16=%u mat=0x%08x('%s' rmat=0x%08x) x19=0x%08x cnt=%d k=%d w1=%u arr=0x%08llx val=0x%016llx | mat+00=%08x +08=%08x +40=%08x +48=%08x +50=%08x +58=%08x +60=%08x | p8:ae=%02x 2e1=%02x 2e5=%02x rmat62=%u\n",
        (unsigned)seq, bad, p8, mname, x21, (unsigned)idx16, mat32, matname, res_mat,
        x19_32, cnt, bad_k, (unsigned)bad_w1, (unsigned long long)arr, (unsigned long long)bad_val,
        mat_ok ? m_ld32(m, mat32 + 0x00u) : 0u, mat_ok ? m_ld32(m, mat32 + 0x08u) : 0u,
        mat_ok ? m_ld32(m, mat32 + 0x40u) : 0u, mat_ok ? m_ld32(m, mat32 + 0x48u) : 0u,
        mat_ok ? m_ld32(m, mat32 + 0x50u) : 0u, mat_ok ? m_ld32(m, mat32 + 0x58u) : 0u,
        mat_ok ? m_ld32(m, mat32 + 0x60u) : 0u, (unsigned)p8_ae,
        (unsigned)p8_2e1, (unsigned)p8_2e5, (unsigned)mat_tex_cnt);
}
#endif

// Wave W.6: Shared 0x02a2ce50 (gsys::ModelMaterial::bindSamplers) implementation.
// Eliminates per-sampler cold -Os main_p6 bounces (0x029cd7b0 & 0x02a2d0d0 -> rt_tail(0x029ca700))
// and the duplicate Wii U pre-scan loop, resolving cbx + driver + dirty_bits ONCE per material.
#ifndef GAME_HOT_HLE_STANDALONE
static void t49_bind_samplers_02a2ce50_fallback(Cpu *c, uint32_t self, uint32_t draw_ctx, uint32_t mat) {
    uint8_t *m = c->mem;
    int32_t cnt = (int32_t)m_ld32(m, self + 0x408u);
    if (cnt < 1) return;

    uint64_t saved_sp = c->sp;
    uint32_t sub_sp   = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sub_sp;

    uint32_t cur = self + 0x20u;
    for (int32_t k = 0; k < cnt; k++, cur += 0x20u) {
        uint32_t idx = (uint32_t)m_ld8(m, cur);
        uint32_t arr = m_ldp32(m, mat + 0x50u);
        uint64_t tv  = m_ld64(m, arr + (idx << 3));
        if (tv == 0ull) continue;
        uint64_t tex_obj = m_ld64(m, (uint32_t)tv + 0x40u);
        if (tex_obj == 0ull) continue;

        uint32_t tex_id  = m_ld32(m, (uint32_t)tex_obj + 0x90u);
        uint32_t smp_arr = m_ldp32(m, m_ldp32(m, self) + 0x88u);
        uint16_t smp_id  = m_ld16(m, smp_arr + (idx << 3));
        m_st16(m, sub_sp + 0x18u, smp_id);
        m_st32(m, sub_sp + 0x08u, tex_id);

        uint32_t driver = m_ldp32(m, m_ldp32(m, 0x0430dda0u));
        c->x[0] = (uint64_t)driver;
        c->x[1] = (uint64_t)draw_ctx;
        c->x[2] = (uint64_t)(cur - 0x18u);
        c->x[3] = (uint64_t)(sub_sp + 0x08u);
        c->x[4] = (uint64_t)(sub_sp + 0x18u);
        t49_call_weak(c, hle_game_029ca700, 0x029ca700ull, 0x02a2cec8ull);
        cnt = (int32_t)m_ld32(m, self + 0x408u);
    }
    c->sp = saved_sp;
}

ACNH_ALWAYS_INLINE void t49_bind_samplers_02a2ce50_direct(
    Cpu *c, uint32_t self, uint32_t draw_ctx, uint32_t mat,
    NvnCmdBufEx *cbx, uint32_t diag_p8, uint32_t diag_x21, uint32_t diag_idx16) {
    uint8_t *m = c->mem;
    int32_t cnt = (int32_t)m_ld32(m, self + 0x408u);
    if (__builtin_expect(cnt < 1, 0)) return;

    uint64_t arr64 = m_ld64(m, mat + 0x50u);
#ifdef __WIIU__
    uint32_t lim = (g_guest_arena_size != 0u) ? (0x03200000u + (uint32_t)g_guest_arena_size) : 0x32a00000u;
    uint32_t arena_span = lim - 0x03200000u;
    if (__builtin_expect((arr64 >> 32) != 0ull || ((uint32_t)arr64 - 0x03200000u) > arena_span - 8u, 0)) {
        t49_log_bad_02a2ce50(m, lim, 1, diag_p8, diag_x21, diag_idx16, mat, self,
                             cnt, -1, 0u, arr64, arr64);
        return;
    }
#else
    (void)diag_p8; (void)diag_x21; (void)diag_idx16;
#endif
    uint32_t arr32 = (uint32_t)arr64;

    uint32_t driver = m_ldp32(m, m_ldp32(m, 0x0430dda0u));
    uint64_t dirty_bits = ((m_ld8(m, driver + 0x5c8u) & 8u) == 0u)
                        ? m_ld64(m, draw_ctx + 0x108u) : 0ull;

    uint32_t smp_arr = 0u;
    uint32_t cur = self + 0x20u;
    for (int32_t k = 0; k < cnt; k++, cur += 0x20u) {
        uint32_t idx = (uint32_t)m_ld8(m, cur);
        uint32_t slot_va = arr32 + (idx << 3);
#ifdef __WIIU__
        if (__builtin_expect((slot_va - 0x03200000u) > arena_span - 8u, 0)) {
            t49_log_bad_02a2ce50(m, lim, 2, diag_p8, diag_x21, diag_idx16, mat, self,
                                 cnt, k, idx, arr64, (uint64_t)slot_va);
            return;
        }
#endif
        uint64_t tv = m_ld64(m, slot_va);
        if (tv == 0ull) continue;
#ifdef __WIIU__
        if (__builtin_expect((tv >> 32) != 0ull || ((uint32_t)tv - 0x03200000u) > arena_span - 0x48u, 0)) {
            t49_log_bad_02a2ce50(m, lim, 3, diag_p8, diag_x21, diag_idx16, mat, self,
                                 cnt, k, idx, arr64, tv);
            return;
        }
#endif
        uint64_t tex_obj = m_ld64(m, (uint32_t)tv + 0x40u);
        if (tex_obj == 0ull) continue;
#ifdef __WIIU__
        if (__builtin_expect((tex_obj >> 32) != 0ull || ((uint32_t)tex_obj - 0x03200000u) > arena_span - 0x94u, 0)) {
            t49_log_bad_02a2ce50(m, lim, 4, diag_p8, diag_x21, diag_idx16, mat, self,
                                 cnt, k, idx, arr64, tex_obj);
            return;
        }
#endif
        uint32_t tex_id = m_ld32(m, (uint32_t)tex_obj + 0x90u);
        if (__builtin_expect(tex_id == 0xffffffffu, 0)) continue;

        if (__builtin_expect(smp_arr == 0u, 0)) {
            smp_arr = m_ldp32(m, m_ldp32(m, self) + 0x88u);
        }
        int32_t smp_id_s = (int32_t)(int16_t)m_ld16(m, smp_arr + (idx << 3));
        if (__builtin_expect(smp_id_s == -1, 0)) continue;

        uint32_t loc32 = m_ld32(m, cur - 0x18u);
        if (__builtin_expect(loc32 == 0xffffffffu, 0)) continue;

        uint64_t handle = (uint64_t)(tex_id & 0xFFFFFu) |
                          (((uint64_t)((uint32_t)smp_id_s & 0xFFFu)) << 20);
        uint32_t stage_mask = 0u;
        int32_t s0 = (int32_t)(int8_t)(loc32 & 0xffu);
        if (s0 != -1) {
            nvn_cbx_bind_tex(cbx, 0u, (uint32_t)s0, handle);
            stage_mask = 1u;
        }
        int32_t s1 = (int32_t)(int8_t)((loc32 >> 8) & 0xffu);
        if (s1 != -1) {
            nvn_cbx_bind_tex(cbx, 1u, (uint32_t)s1, handle);
            stage_mask |= 2u;
        }
        if (__builtin_expect((loc32 >> 16) != 0xffffu, 0)) {
            int32_t s2 = (int32_t)(int8_t)((loc32 >> 16) & 0xffu);
            if (s2 != -1) {
                nvn_cbx_bind_tex(cbx, 2u, (uint32_t)s2, handle);
                stage_mask |= 4u;
            }
            int32_t s3 = (int32_t)(int8_t)(loc32 >> 24);
            if (s3 != -1) {
                nvn_cbx_bind_tex(cbx, 5u, (uint32_t)s3, handle);
                stage_mask |= 8u;
            }
        }
        if (__builtin_expect(dirty_bits != 0ull && stage_mask != 0u, 0)) {
            if ((dirty_bits & (1ull << (tex_id & 63u))) != 0ull) {
                uint32_t w8 = ((stage_mask & 5u) != 0u ? 1u : 0u) | (stage_mask & 2u);
                uint32_t w9 = (stage_mask >> 1) & 4u;
                if ((w8 | w9) != 0u) {
                    uint32_t w21     = w8 | (w9 << 1);
                    uint32_t b_extra = (m_ld8(m, driver + 0x320u) & 2u) ? 0x110u : 0x10u;
                    c->x[0] = m_ld64(m, draw_ctx + 0xc0u);
                    c->x[1] = (uint64_t)(w21 | b_extra);
                    T49_CALL_NVN(c, 0x04317c78u, nvnCommandBufferBarrier, 0x029c3648ull);
                    m_st64(m, draw_ctx + 0x108u, 0ull);
                    dirty_bits = 0ull;
                }
            }
        }
    }
}
#endif

// 4a. 0x02a2ce50 (35i + cold main_p6 029cd7b0/02a2d0d0): gsys::ModelMaterial::bindSamplers
ACNH_HOT void hle_game_02a2ce50(Cpu *c) {
    uint32_t self     = (uint32_t)c->x[0];
    uint32_t draw_ctx = (uint32_t)c->x[1];
    uint32_t mat      = (uint32_t)c->x[2];
#ifndef GAME_HOT_HLE_STANDALONE
    const uint8_t *m = c->mem;
    if (__builtin_expect(T49_NVN_IS_DIRECT(m, 0x04317c80u, nvnDeviceGetTextureHandle) &&
                         T49_NVN_IS_DIRECT(m, 0x04317c88u, nvnCommandBufferBindTexture), 1)) {
        uint64_t cmdbuf  = m_ld64(m, draw_ctx + 0xc0u);
        NvnCmdBufEx *cbx = nvn_resolve_cbx(m, (uint32_t)cmdbuf);
        if (__builtin_expect(cbx != NULL, 1)) {
            t49_bind_samplers_02a2ce50_direct(c, self, draw_ctx, mat, cbx, 0u, 0u, 0u);
            return;
        }
    }
    t49_bind_samplers_02a2ce50_fallback(c, self, draw_ctx, mat);
#else
    uint8_t *m = c->mem;
    int32_t cnt = (int32_t)m_ld32(m, self + 0x408u);
    if (cnt < 1) return;
    uint64_t saved_sp = c->sp;
    uint32_t sub_sp   = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sub_sp;
    uint32_t cur = self + 0x20u;
    for (int32_t k = 0; k < cnt; k++, cur += 0x20u) {
        uint32_t idx = (uint32_t)m_ld8(m, cur);
        uint32_t arr = m_ldp32(m, mat + 0x50u);
        uint64_t tv  = m_ld64(m, arr + (idx << 3));
        if (tv == 0ull) continue;
        uint64_t tex_obj = m_ld64(m, (uint32_t)tv + 0x40u);
        if (tex_obj == 0ull) continue;
        uint32_t tex_id  = m_ld32(m, (uint32_t)tex_obj + 0x90u);
        uint32_t smp_arr = m_ldp32(m, m_ldp32(m, self) + 0x88u);
        uint16_t smp_id  = m_ld16(m, smp_arr + (idx << 3));
        m_st16(m, sub_sp + 0x18u, smp_id);
        m_st32(m, sub_sp + 0x08u, tex_id);
        uint32_t driver = m_ldp32(m, m_ldp32(m, 0x0430dda0u));
        c->x[0] = (uint64_t)driver;
        c->x[1] = (uint64_t)draw_ctx;
        c->x[2] = (uint64_t)(cur - 0x18u);
        c->x[3] = (uint64_t)(sub_sp + 0x08u);
        c->x[4] = (uint64_t)(sub_sp + 0x18u);
        t49_call(c, 0x029ca700ull, 0x02a2cec8ull);
        cnt = (int32_t)m_ld32(m, self + 0x408u);
    }
    c->sp = saved_sp;
#endif
}

// 4. 0x02ae76c0 (89i): gsys::ModelMaterial::bindUBOs (fused direct cbx UBO4 + inlined 0x02a2ce50)
ACNH_HOT void hle_game_02ae76c0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint64_t x20 = c->x[1];
    uint32_t x2  = (uint32_t)c->x[2];
    uint64_t x19 = c->x[3];
    uint32_t w23 = (uint32_t)c->x[4];
    uint32_t w22 = (uint32_t)c->x[5];

    uint64_t x24 = m_ld64(m, x2 + 8u);
    if (x24 == 0ull) return;

#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(T49_NVN_IS_DIRECT(m, 0x042e7890u, nvnBufferGetAddress) &&
                         T49_NVN_IS_DIRECT(m, 0x04317c90u, nvnCommandBufferBindUniformBuffer), 1)) {
        uint64_t cmdbuf  = m_ld64(m, (uint32_t)x20 + 0xc0u);
        NvnCmdBufEx *cbx = nvn_resolve_cbx(m, (uint32_t)cmdbuf);
        if (__builtin_expect(cbx != NULL, 1)) {
            uint32_t p8    = m_ldp32(m, x21 + 8u);
            uint32_t idx16 = (uint32_t)m_ld16(m, x21 + 0x16u);
            uint32_t mat   = m_ldp32(m, p8 + 0x120u) + (idx16 << 7);

            // 1) Material UBO at [p8+0x120] + idx16 * 0x80 -> loc x24+0xb0
            {
                uint64_t sz1 = m_ld64(m, mat + 0x60u);
                if (sz1 != 0ull) {
                    uint32_t loc1 = m_ld32(m, (uint32_t)x24 + 0xb0u);
                    if (loc1 != 0xffffffffu) {
                        uint32_t arg2 = 0u;
                        if ((m_ld8(m, mat + 8u) & 1u) != 0u) {
                            uint32_t p40 = m_ldp32(m, mat + 0x40u);
                            if (p40 != 0u) {
                                arg2 = (uint32_t)((int64_t)p40 + (int64_t)(int32_t)w22 * 0x48ll);
                            }
                        }
                        uint64_t gpu1 = m_ld64(m, m_ldp32(m, arg2 + 8u));
                        nvn_cbx_bind_ubo4(cbx, loc1, gpu1, (uint64_t)(uint32_t)sz1);
                    }
                }
            }

            // 2) Shape/Skeleton UBO at [p8+0x118] + idx14 * 0x70 -> loc x24+0xa0
            {
                uint32_t loc2 = m_ld32(m, (uint32_t)x24 + 0xa0u);
                if (loc2 != 0xffffffffu) {
                    uint32_t idx14 = (uint32_t)m_ld16(m, x21 + 0x14u);
                    uint32_t ent   = m_ldp32(m, p8 + 0x118u) + idx14 * 0x70u;
                    uint32_t arg2  = 0u;
                    if ((m_ld8(m, ent + 8u) & 1u) != 0u) {
                        uint8_t  b_d = m_ld8(m, ent + 0xdu);
                        uint32_t p20 = m_ldp32(m, ent + 0x20u);
                        if (p20 != 0u) {
                            if (b_d != 0u) {
                                int32_t idx = (int32_t)((uint32_t)m_ld8(m, ent + 0xfu) * w23 + w22);
                                arg2 = (uint32_t)((int64_t)p20 + (int64_t)idx * 0x48ll);
                            } else {
                                arg2 = (uint32_t)((int64_t)p20 + (int64_t)(int32_t)w22 * 0x48ll);
                            }
                        }
                    }
                    uint64_t gpu2 = m_ld64(m, m_ldp32(m, arg2 + 8u));
                    nvn_cbx_bind_ubo4(cbx, loc2, gpu2, 0x100ull);
                }
            }

            // 3) Model UBO at [p8+0x110] -> loc x24+0x98
            {
                uint32_t loc3 = m_ld32(m, (uint32_t)x24 + 0x98u);
                if (loc3 != 0xffffffffu) {
                    uint32_t p110 = m_ldp32(m, p8 + 0x110u);
                    uint64_t sz48 = m_ld64(m, p110 + 0x48u);
                    if (sz48 != 0ull) {
                        uint32_t p40  = m_ldp32(m, p110 + 0x40u);
                        uint32_t arg2 = (p40 != 0u)
                                      ? (uint32_t)((int64_t)p40 + (int64_t)(int32_t)w22 * 0x48ll)
                                      : 0u;
                        uint64_t gpu3 = m_ld64(m, m_ldp32(m, arg2 + 8u));
                        nvn_cbx_bind_ubo4(cbx, loc3, gpu3, (uint64_t)(uint32_t)sz48);
                    }
                }
            }

            // 4) Optional material sampler/option bind (inlined 0x02a2ce50 sharing cbx)
            if (x19 != 0ull) {
                if (__builtin_expect(T49_NVN_IS_DIRECT(m, 0x04317c80u, nvnDeviceGetTextureHandle) &&
                                     T49_NVN_IS_DIRECT(m, 0x04317c88u, nvnCommandBufferBindTexture), 1)) {
                    t49_bind_samplers_02a2ce50_direct(c, (uint32_t)x19, (uint32_t)x20, mat,
                                                      cbx, p8, x21, idx16);
                } else {
                    t49_bind_samplers_02a2ce50_fallback(c, (uint32_t)x19, (uint32_t)x20, mat);
                }
            }
            return;
        }
    }
#endif

    // 1) Material UBO at [p8+0x120] + idx16 * 0x80 -> loc x24+0xb0
    {
        uint32_t p8    = m_ldp32(m, x21 + 8u);
        uint32_t idx16 = (uint32_t)m_ld16(m, x21 + 0x16u);
        uint32_t ent   = m_ldp32(m, p8 + 0x120u) + (idx16 << 7);
        uint64_t arg2  = 0ull;
        if ((m_ld8(m, ent + 8u) & 1u) != 0u) {
            uint64_t p40 = m_ld64(m, ent + 0x40u);
            if (p40 != 0ull) {
                arg2 = p40 + (uint64_t)((int64_t)(int32_t)w22 * 0x48ll);
            }
        }
        c->x[0] = x20;
        c->x[1] = x24 + 0xb0ull;
        c->x[2] = arg2;
        c->x[3] = m_ld64(m, ent + 0x60u);
        c->x[4] = (uint64_t)w22;
        t49_call_self(c, hle_game_02a2cf90, 0x02a2cf90ull, 0x02ae7738ull);
    }

    // 2) Shape/Skeleton UBO at [p8+0x118] + idx14 * 0x70 -> loc x24+0xa0
    {
        uint32_t p8    = m_ldp32(m, x21 + 8u);
        uint32_t idx14 = (uint32_t)m_ld16(m, x21 + 0x14u);
        uint32_t ent   = m_ldp32(m, p8 + 0x118u) + idx14 * 0x70u;
        uint64_t arg2  = 0ull;
        if ((m_ld8(m, ent + 8u) & 1u) != 0u) {
            uint8_t  b_d = m_ld8(m, ent + 0xdu);
            uint64_t p20 = m_ld64(m, ent + 0x20u);
            if (p20 != 0ull) {
                if (b_d != 0u) {
                    int32_t idx = (int32_t)((uint32_t)m_ld8(m, ent + 0xfu) * w23 + w22);
                    arg2 = p20 + (uint64_t)((int64_t)idx * 0x48ll);
                } else {
                    arg2 = p20 + (uint64_t)((int64_t)(int32_t)w22 * 0x48ll);
                }
            }
        }
        c->x[0] = x20;
        c->x[1] = x24 + 0xa0ull;
        c->x[2] = arg2;
        c->x[3] = 0x100ull;
        c->x[4] = (uint64_t)w22;
        t49_call_self(c, hle_game_02a2cf90, 0x02a2cf90ull, 0x02ae77b4ull);
    }

    // 3) Model UBO at [p8+0x110] -> loc x24+0x98
    {
        uint32_t p110 = m_ldp32(m, m_ldp32(m, x21 + 8u) + 0x110u);
        uint64_t p40  = m_ld64(m, p110 + 0x40u);
        uint64_t sz48 = m_ld64(m, p110 + 0x48u);
        uint64_t arg2 = (p40 != 0ull)
                      ? (p40 + (uint64_t)((int64_t)(int32_t)w22 * 0x48ll))
                      : 0ull;
        c->x[0] = x20;
        c->x[1] = x24 + 0x98ull;
        c->x[2] = arg2;
        c->x[3] = sz48;
        c->x[4] = (uint64_t)w22;
        t49_call_self(c, hle_game_02a2cf90, 0x02a2cf90ull, 0x02ae77e0ull);
    }

    // 4) Optional material sampler/option bind via 0x02a2ce50
    if (x19 != 0ull) {
        uint32_t p8    = m_ldp32(m, x21 + 8u);
        uint32_t idx16 = (uint32_t)m_ld16(m, x21 + 0x16u);
        uint64_t mat64 = m_ld64(m, p8 + 0x120u) + ((uint64_t)idx16 << 7);
        c->x[0] = x19;
        c->x[1] = x20;
        c->x[2] = mat64;
        t49_tail_self(c, hle_game_02a2ce50, 0x02a2ce50ull);
    }
}

// ============================================================================
// GROUP 2: Fog UBO & TextureSampler Descriptor-Pool Leaves (3 PCs)
// ============================================================================

static void t49_fog_ubo_set(Cpu *c, uint32_t ubo, uint32_t slot, uint64_t src_va,
                            int skip_v20, uint64_t lr1, uint64_t lr2, uint64_t lr3) {
    const uint8_t *m = c->mem;
    uint64_t ubo_buf = m_ld64(m, ubo + 0x10u);
    if (__builtin_expect(!skip_v20, 0)) {
        uint64_t vfn1 = m_ld64(m, m_ldp32(m, ubo) + 0x20u);
        c->x[0] = (uint64_t)ubo;
        t49_call(c, vfn1, lr1);
        uint64_t vfn2 = m_ld64(m, m_ldp32(m, ubo) + 0x20u);
        c->x[0] = (uint64_t)ubo;
        t49_call(c, vfn2, lr2);
    }
    c->x[0] = (uint64_t)ubo;
    c->x[1] = ubo_buf;
    c->x[2] = (uint64_t)slot;
    c->x[3] = src_va;
    c->x[4] = 0ull;
    c->x[5] = 1ull;
    t49_call_weak(c, hle_game_029daa30, 0x029daa30ull, lr3);
}

// 5. 0x02addf10 (308i): gsys::ModelSceneEnv::writeFogLayerUBO
//    Eliminates 10x dead vfn+0x20 indirect calls + inlines 0x029a60a0/0x029a5f60 + direct 0x029daa30.
ACNH_HOT void hle_game_02addf10(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x0  = c->x[0];
    uint64_t x21 = c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];
    uint32_t w20 = (uint32_t)c->x[3];
    float    s0_in = t49_v_get_f32(c, 0);
    float    s8    = t49_v_get_f32(c, 1);

    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0xb0ull);
    c->sp = (uint64_t)sp;

    uint32_t def_ptr = m_ldp32(m, 0x042d4a50u);
    uint32_t w10 = m_ld32(m, def_ptr + 0u);
    uint32_t w8  = m_ld32(m, def_ptr + 4u);
    uint32_t w9  = m_ld32(m, def_ptr + 8u);
    float s13 = t49_u32_to_f32(w10);
    float s14 = t49_u32_to_f32(w8);
    float s15 = t49_u32_to_f32(w9);
    float s12 = 0.0f;
    float s11 = 0.0f;
    float s10 = 1.0f;
    float s9  = 0.0f;

    m_st32(m, sp + 0x10u, w10);
    m_st32(m, sp + 0x14u, w8);
    m_st32(m, sp + 0x18u, w9);
    m_st64(m, sp + 0x20u, 0ull);
    m_st64(m, sp + 0x28u, 0ull);

    int w23 = 1;
    int do_b = 0;

    if (x0 != 0ull && m_ld8(m, (uint32_t)x0 + 0x58u) != 0u) {
        uint32_t x22 = (uint32_t)x0;
        int b_en = (x21 != 0ull && m_ld8(m, (uint32_t)x21 + 0x58u) != 0u);
        s9  = b_en ? s0_in : 0.0f;
        s10 = 1.0f - s9;

        // Inlined 0x029a60a0(x22 + 0x188, s10)
        m_stf32(m, sp + 0x20u, m_ldf32(m, x22 + 0x188u) * s10);
        m_stf32(m, sp + 0x24u, m_ldf32(m, x22 + 0x18cu) * s10);
        m_stf32(m, sp + 0x28u, m_ldf32(m, x22 + 0x190u) * s10);
        m_stf32(m, sp + 0x2cu, m_ldf32(m, x22 + 0x194u) * s10);

        s13 = s10 * m_ldf32(m, x22 + 0x1b0u);
        s14 = s10 * m_ldf32(m, x22 + 0x1b4u);
        s15 = s10 * m_ldf32(m, x22 + 0x1b8u);
        m_stf32(m, sp + 0x10u, s13);
        m_stf32(m, sp + 0x14u, s14);
        m_stf32(m, sp + 0x18u, s15);

        s11 = s10 * m_ldf32(m, x22 + 0x128u);
        s12 = s10 * m_ldf32(m, x22 + 0x148u);
        s10 = s10 * m_ldf32(m, x22 + 0x168u);
        w23 = 0;
        do_b = b_en;
    } else {
        w23 = 1;
        s11 = 0.0f;
        s9  = 1.0f;
        do_b = (x21 != 0ull && m_ld8(m, (uint32_t)x21 + 0x58u) != 0u);
    }

    if (do_b) {
        uint32_t xb = (uint32_t)x21;
        // Inlined 0x029a60a0(xb + 0x188, s9) + 0x029a5f60(sp + 0x20, sp)
        float c0 = m_ldf32(m, xb + 0x188u) * s9;
        float c1 = m_ldf32(m, xb + 0x18cu) * s9;
        float c2 = m_ldf32(m, xb + 0x190u) * s9;
        float c3 = m_ldf32(m, xb + 0x194u) * s9;
        m_stf32(m, sp + 0x00u, c0);
        m_stf32(m, sp + 0x04u, c1);
        m_stf32(m, sp + 0x08u, c2);
        m_stf32(m, sp + 0x0cu, c3);
        m_stf32(m, sp + 0x20u, c0 + m_ldf32(m, sp + 0x20u));
        m_stf32(m, sp + 0x24u, c1 + m_ldf32(m, sp + 0x24u));
        m_stf32(m, sp + 0x28u, c2 + m_ldf32(m, sp + 0x28u));
        m_stf32(m, sp + 0x2cu, c3 + m_ldf32(m, sp + 0x2cu));

        s13 = (s9 * m_ldf32(m, xb + 0x1b0u)) + m_ldf32(m, sp + 0x10u);
        s14 = (s9 * m_ldf32(m, xb + 0x1b4u)) + m_ldf32(m, sp + 0x14u);
        s15 = (s9 * m_ldf32(m, xb + 0x1b8u)) + m_ldf32(m, sp + 0x18u);
        m_stf32(m, sp + 0x10u, s13);
        m_stf32(m, sp + 0x14u, s14);
        m_stf32(m, sp + 0x18u, s15);

        s11 = s11 + (s9 * m_ldf32(m, xb + 0x128u));
        s12 = s12 + (s9 * m_ldf32(m, xb + 0x148u));
        s10 = s10 + (s9 * m_ldf32(m, xb + 0x168u));
        w23 = 0;
    }

    float len2 = ((s13 * s13) + (s14 * s14)) + (s15 * s15);
    float len  = t49_sqrtf(len2);
    if (__builtin_expect(len != len, 0)) {
        t49_v_setf32_zero_hi(c, 0, len2);
        t49_call(c, 0x0320e570ull, 0x02ade214ull);
        len = t49_v_get_f32(c, 0);
    }
    if (len > 0.0f) {
        float inv = 1.0f / len;
        m_stf32(m, sp + 0x10u, inv * s13);
        m_stf32(m, sp + 0x14u, inv * s14);
        m_stf32(m, sp + 0x18u, inv * s15);
    }

    // Single upfront check for dead side-effect-free vfn+0x20 (0x029c4910 or 0x029dad00)
    uint64_t vt20    = m_ld64(m, m_ldp32(m, x19) + 0x20u);
    int      skip_v20 = (vt20 == 0x029c4910ull || vt20 == 0x029dad00ull);

    if (w23 != 0) {
        m_st64(m, sp + 0u, 0ull);
        m_st64(m, sp + 8u, 0ull);
        t49_fog_ubo_set(c, x19, w20, (uint64_t)sp, skip_v20,
                        0x02ade0d4ull, 0x02ade0e4ull, 0x02ade100ull);
        t49_fog_ubo_set(c, x19, w20 + 1u, m_ld64(m, 0x042d06b0u), skip_v20,
                        0x02ade118ull, 0x02ade128ull, 0x02ade148ull);
        m_stf32(m, sp, s8);
        t49_fog_ubo_set(c, x19, w20 + 2u, (uint64_t)sp, skip_v20,
                        0x02ade160ull, 0x02ade170ull, 0x02ade190ull);
        m_st32(m, sp, 0u);
        t49_fog_ubo_set(c, x19, w20 + 3u, (uint64_t)sp, skip_v20,
                        0x02ade1a8ull, 0x02ade1b8ull, 0x02ade1d8ull);
        m_st32(m, sp, 0x3f800000u);
        t49_fog_ubo_set(c, x19, w20 + 4u, (uint64_t)sp, skip_v20,
                        0x02ade1f0ull, 0x02ade200ull, 0x02ade3b8ull);
    } else {
        float diff = s12 - s11;
        float inv  = (diff != 0.0f) ? (1.0f / diff) : 1.0f;
        t49_fog_ubo_set(c, x19, w20, (uint64_t)(sp + 0x20u), skip_v20,
                        0x02ade26cull, 0x02ade27cull, 0x02ade298ull);
        t49_fog_ubo_set(c, x19, w20 + 1u, (uint64_t)(sp + 0x10u), skip_v20,
                        0x02ade2b0ull, 0x02ade2c0ull, 0x02ade2dcull);
        float neg_start = t49_fneg_f32(s11 * inv);
        m_stf32(m, sp, neg_start);
        t49_fog_ubo_set(c, x19, w20 + 2u, (uint64_t)sp, skip_v20,
                        0x02ade2f8ull, 0x02ade308ull, 0x02ade328ull);
        m_stf32(m, sp, inv);
        t49_fog_ubo_set(c, x19, w20 + 3u, (uint64_t)sp, skip_v20,
                        0x02ade340ull, 0x02ade350ull, 0x02ade370ull);
        m_stf32(m, sp, s10);
        t49_fog_ubo_set(c, x19, w20 + 4u, (uint64_t)sp, skip_v20,
                        0x02ade388ull, 0x02ade398ull, 0x02ade3b8ull);
    }

    c->sp = saved_sp;
}

// 6. 0x029cc2d0 (123i): agl::TextureSampler::updateDescriptor
ACNH_HOT void hle_game_029cc2d0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x22 = (uint32_t)c->x[1];
    uint32_t x20 = (uint32_t)c->x[2];
    uint64_t x23 = c->x[3];
    uint64_t x21 = c->x[4];
    uint32_t w25 = (uint32_t)c->x[5];
    uint32_t w24 = (uint32_t)c->x[6];

    uint64_t x8 = m_ld64(m, x22 + 8u);
    uint32_t w9 = m_ld32(m, x19);

    // Null GPU buffer -> release old descriptor if valid and return 1
    if (x8 == 0ull) {
        if (w9 != 0xffffffffu) {
            uint64_t saved_sp = c->sp;
            c->sp = saved_sp - 0x70ull;
            c->x[0] = m_ld64(m, m_ldp32(m, 0x0430dda0u));
            c->x[1] = (uint64_t)x19;
            t49_call(c, 0x029cbd10ull, 0x029cc3bcull);
            m_st32(m, x19, 0xffffffffu);
            t49_zero32(m, x19 + 0x20u);
            t49_clear_gpu_addr(m, x19 + 8u);
            c->sp = saved_sp;
        }
        c->x[0] = 1ull;
        return;
    }

    // Fast-path descriptor cache hit check (inlined 0x029c8460)
    if (w9 != 0xffffffffu &&
        x8 == m_ld64(m, x19 + 0x10u) &&
        m_ld32(m, x22 + 0u) == m_ld32(m, x19 + 8u) &&
        m_ld32(m, x22 + 4u) == m_ld32(m, x19 + 0xcu)) {
        int eq = t49_tex_view_eq(m, x20, x19 + 0x20u);
        if (((w25 & w24) & 1u) == 0u && eq != 0) {
            if (x23 == 0ull) {
                c->x[0] = 0ull;
                return;
            }
            uint64_t saved_sp = c->sp;
            uint32_t sp       = (uint32_t)(saved_sp - 0x70ull);
            c->sp = (uint64_t)sp;
            m_st32(m, sp + 0x28u, m_ld32(m, x19));
            uint32_t drv_slot = m_ldp32(m, 0x0430dda0u);
            c->x[0] = m_ld64(m, drv_slot);
            c->x[1] = (uint64_t)(sp + 0x28u);
            c->x[2] = x23;
            c->x[3] = x21;
            c->x[4] = (uint64_t)(w24 & 1u);
            t49_call(c, 0x029cbb90ull, 0x029cc38cull);
            m_st32(m, x19, (uint32_t)c->x[0]);
            c->x[0] = m_ld64(m, drv_slot);
            c->x[1] = (uint64_t)(sp + 0x28u);
            t49_call(c, 0x029cbd10ull, 0x029cc39cull);
            c->sp   = saved_sp;
            c->x[0] = 1ull;
            return;
        }
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x70ull);
    c->sp = (uint64_t)sp;

    if (m_ld32(m, x19) != 0xffffffffu) {
        c->x[0] = m_ld64(m, m_ldp32(m, 0x0430dda0u));
        c->x[1] = (uint64_t)x19;
        t49_call(c, 0x029cbd10ull, 0x029cc3f8ull);
        m_st32(m, x19, 0xffffffffu);
        t49_zero32(m, x19 + 0x20u);
        t49_clear_gpu_addr(m, x19 + 8u);
    }

    m_st32(m, sp + 0x08u, m_ld32(m, x22 + 0x00u));
    m_st32(m, sp + 0x0cu, m_ld32(m, x22 + 0x04u));
    m_st64(m, sp + 0x10u, m_ld64(m, x22 + 0x08u));
    m_st64(m, sp + 0x18u, m_ld64(m, x22 + 0x10u));

    c->x[0] = m_ld64(m, m_ldp32(m, 0x0430dda0u));
    c->x[1] = (uint64_t)(sp + 0x08u);
    c->x[2] = (uint64_t)x20;
    c->x[3] = x23;
    c->x[4] = x21;
    c->x[5] = (uint64_t)(w24 & 1u);
    t49_call_self(c, hle_game_029cb730, 0x029cb730ull, 0x029cc458ull);

    m_st32(m, x19 + 0x00u, (uint32_t)c->x[0]);
    m_st32(m, x19 + 0x08u, m_ld32(m, x22 + 0x00u));
    m_st32(m, x19 + 0x0cu, m_ld32(m, x22 + 0x04u));
    m_st64(m, x19 + 0x10u, m_ld64(m, x22 + 0x08u));
    m_st64(m, x19 + 0x18u, m_ld64(m, x22 + 0x10u));

    // Exact 31-byte copy [x20+0x00..0x1e] -> [x19+0x20..0x3e] (leaves x19+0x3f untouched)
    uint64_t t0 = m_ld64(m, x20 + 0x00u);
    uint64_t t1 = m_ld64(m, x20 + 0x08u);
    uint64_t t2 = m_ld64(m, x20 + 0x10u);
    uint64_t t3 = m_ld64(m, x20 + 0x17u);
    m_st64(m, x19 + 0x37u, t3);
    m_st64(m, x19 + 0x20u, t0);
    m_st64(m, x19 + 0x28u, t1);
    m_st64(m, x19 + 0x30u, t2);

    c->sp   = saved_sp;
    c->x[0] = 1ull;
}

// 7. 0x029cb730 (130i): agl::driver::NVNtexture::registerTexture
ACNH_HOT void hle_game_029cb730(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x25 = (uint32_t)c->x[1];
    uint32_t x24 = (uint32_t)c->x[2];
    uint64_t x23 = c->x[3];
    uint64_t x22 = c->x[4];
    uint32_t w21 = (uint32_t)c->x[5];

    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0xf0ull);
    uint32_t id_slot  = sp + 0xa8u; // x29 - 0x38
    c->sp = (uint64_t)sp;

    m_st32(m, id_slot, 0xffffffffu);
    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)id_slot;
    t49_call(c, 0x029cb570ull, 0x029cb774ull);
    uint32_t x20 = (uint32_t)c->x[0];

    c->x[0] = (uint64_t)x24;
    c->x[1] = (uint64_t)(sp + 0x20u);
    t49_call(c, 0x029c8620ull, 0x029cb784ull);

    c->x[0] = (uint64_t)(sp + 0x20u);
    c->x[1] = m_ld64(m, x25 + 8u);
    c->x[2] = (uint64_t)m_ld32(m, x25 + 0u);
    T49_CALL_NVN(c, 0x04318138u, nvnTextureBuilderSetStorage, 0x029cb7a0ull);

    c->x[0] = (uint64_t)(sp + 0x20u);
    T49_CALL_NVN(c, 0x04318128u, nvnTextureBuilderGetStorageSize, 0x029cb7b4ull);

    c->x[0] = m_ld64(m, x20);
    c->x[1] = (uint64_t)(sp + 0x20u);
    T49_CALL_NVN(c, 0x04318250u, nvnTextureInitialize, 0x029cb7ccull);

    c->x[0] = m_ld64(m, x20);
    c->x[1] = x22;
    T49_CALL_NVN(c, 0x04318268u, nvnTextureSetDebugLabel, 0x029cb7e4ull);

    c->x[0] = (uint64_t)x19;
    c->x[1] = m_ld64(m, x20);
    c->x[2] = x23;
    c->x[3] = x22;
    c->x[4] = (uint64_t)(w21 & 1u);
    t49_call(c, 0x029cb940ull, 0x029cb7fcull);
    uint32_t res_id = (uint32_t)c->x[0];
    m_st32(m, id_slot, res_id);

    if (res_id != 0xffffffffu) {
        int64_t  idx    = (int64_t)(int32_t)res_id - (int64_t)(uint64_t)m_ld16(m, x19 + 0x3dau);
        uint32_t arr370 = m_ldp32(m, x19 + 0x370u);
        uint32_t cnt368 = m_ld32(m, x19 + 0x368u);
        uint32_t entry  = (cnt368 > (uint32_t)idx)
                        ? (uint32_t)((int64_t)arr370 + (idx << 5))
                        : arr370;
        m_st64(m, entry + 0x10u, (uint64_t)x20);

        uint64_t off_c4 = (uint64_t)m_ld16(m, m_ldp32(m, x20) + 0xc4u) << 5;
        c->x[0] = (uint64_t)(sp + 8u);
        c->x[1] = (uint64_t)(x19 + 0x5d0u);
        c->x[2] = off_c4;
        t49_call(c, 0x029c3940ull, 0x029cb848ull);

        c->x[0] = (uint64_t)(sp + 8u);
        c->x[1] = 0x10ull;
        t49_call(c, 0x029c3ad0ull, 0x029cb854ull);

        c->x[0] = m_ld64(m, sp + 0x10u);
        T49_CALL_NVN(c, 0x042e7060u, nvnMemoryPoolMap, 0x029cb868ull);
        uint64_t mapped = c->x[0];
        uint32_t off8   = m_ld32(m, sp + 8u);
        m_st64(m, (uint32_t)(mapped + (uint64_t)off8), 1ull);

        c->x[0] = (uint64_t)(sp + 8u);
        c->x[1] = 0x10ull;
        t49_call_weak(c, hle_game_029c3a70, 0x029c3a70ull, 0x029cb880ull);
    } else {
        uint32_t cs_va = x19 + 0x328u;
        t49_cs_lock(c, cs_va, 0x029cb890ull);
        uint32_t tex_ptr = m_ldp32(m, x20);
        uint32_t old_ref = t49_atomic_fetch_sub32(c, tex_ptr + 0xc0u, 1u);
        if (old_ref == 1u) {
            c->x[0] = m_ld64(m, m_ldp32(m, 0x0430dda0u));
            c->x[1] = (uint64_t)tex_ptr;
            t49_call(c, 0x029cca60ull, 0x029cb8c0ull);

            int32_t cnt_c8 = (int32_t)m_ld32(m, x19 + 0x3c8u);
            int32_t cap_cc = (int32_t)m_ld32(m, x19 + 0x3ccu);
            if (cnt_c8 < cap_cc) {
                uint32_t arr_d0 = m_ldp32(m, x19 + 0x3d0u);
                m_st64(m, (uint32_t)((int64_t)arr_d0 + ((int64_t)cnt_c8 << 3)), m_ld64(m, x20));
                m_st32(m, x19 + 0x3c8u, (uint32_t)(cnt_c8 + 1));
            }
        }
        m_st64(m, x20, 0ull);
        int32_t cnt_a8 = (int32_t)m_ld32(m, x19 + 0x3a8u);
        int32_t cap_ac = (int32_t)m_ld32(m, x19 + 0x3acu);
        if (cnt_a8 < cap_ac) {
            uint32_t arr_b0 = m_ldp32(m, x19 + 0x3b0u);
            m_st64(m, (uint32_t)((int64_t)arr_b0 + ((int64_t)cnt_a8 << 3)), (uint64_t)x20);
            m_st32(m, x19 + 0x3a8u, (uint32_t)(cnt_a8 + 1));
        }
        t49_cs_unlock(c, cs_va, 0x029cb918ull);
    }

    c->sp   = saved_sp;
    c->x[0] = (uint64_t)res_id;
}

// ============================================================================
// GROUP 3: Stage-8 Post-FX, DisplayList, Stage-2 Sort & Stage-0 Leaves (8 PCs)
// ============================================================================

// Shared Bloom flag predicate (exact ARM64 fcvtzs+scvtf floor check)
ACNH_ALWAYS_INLINE int t49_bloom_flag_check(const uint8_t *m, uint32_t p10) {
    if (m_ld8(m, p10 + 0x118u) == 0u) return 0;
    if (m_ld64(m, p10 + 0x548u) == 0ull) return 0;
    if (m_ld8(m, p10 + 0x38u) == 0u) return 0;
    float   s0  = m_ldf32(m, p10 + 0x238u);
    int32_t w9  = t49_fcvtzs_f32(s0);
    // ARM64 `fcmp s0, #0.0; cset w11, lt` is true for both s0 < 0.0f and NaN (`!(s0 >= 0.0f)`).
    int32_t w10 = (s0 != (float)w9 && !(s0 >= 0.0f)) ? -1 : 0;
    if (((uint32_t)w9 + (uint32_t)w10) == 0u) return 1;
    return (m_ld8(m, p10 + 0x198u) != 0u) ? 1 : 0;
}

// 8. 0x029fa3d0 (784i): agl::pfx::DepthOfField::drawBlur (2-MRT DoF blur; Wave Q5 C1 cuts gameplay DoF
//    atomically at top-level 0x029f9720 hle_perf_dof_draw in acnh_perf_hooks.c so HDR color stays crisp!)
ACNH_HOT void hle_game_029fa3d0(Cpu *c) {
    uint8_t *m     = c->mem;
    uint32_t x0_in = (uint32_t)c->x[0];
    uint32_t draw  = (uint32_t)c->x[1];
    uint32_t x19   = (uint32_t)c->x[2];

    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x240ull);
    uint32_t x29      = sp + 0x230u;
    c->sp = (uint64_t)sp;

    m_st64(m, sp + 0x28u, (uint64_t)x0_in);
    m_st64(m, sp + 0x30u, (uint64_t)draw);

    uint32_t p10_init = m_ldp32(m, x19 + 0x10u);
    uint32_t fl_init  = (uint32_t)t49_bloom_flag_check(m, p10_init);
    m_st32(m, sp + 0x0cu, fl_init);

    uint32_t x20_saved = m_ldp32(m, x19 + 8u);
    uint32_t x21_samp  = x20_saved + 0x328u;
    uint32_t x22_rb    = x20_saved + 0x1c0u;
    uint32_t x24_rt    = x20_saved + 0x228u;

    // sead::GraphicsContext init + apply
    uint32_t gctx = x29 - 0xf0u;
    t49_gfx_ctx_init(m, gctx);
    m_st32(m, x29 - 0xecu, 0u);
    m_st16(m, gctx, 0u);
    uint32_t w9_c = m_ld32(m, x29 - 0xd4u) & 0xfffffff0u;
    uint32_t w8_c = (uint32_t)m_ld8(m, x0_in + 0x188u);
    m_st32(m, x29 - 0xd4u, w9_c | (w8_c << 3) | 7u);
    c->x[0] = (uint64_t)gctx;
    c->x[1] = (uint64_t)draw;
    t49_call_weak(c, hle_game_029a6380, 0x029a6380ull, 0x029fa4acull);

    // Clear render buffer targets + attach color target 0
    m_st64(m, sp + 0x10u, (uint64_t)x22_rb);
    t49_zero_rt_targets(m, x22_rb);
    m_st64(m, x20_saved + 0x220u, 0ull);
    m_st64(m, sp + 0x18u, (uint64_t)x21_samp);
    m_st64(m, sp + 0x20u, (uint64_t)x20_saved);
    m_st64(m, x20_saved + 0x1e0u, (uint64_t)x24_rt);

    c->x[0] = (uint64_t)x24_rt;
    c->x[1] = (uint64_t)x21_samp;
    c->x[2] = 0ull;
    c->x[3] = 0ull;
    t49_call_weak(c, hle_game_01667160, 0x01667160ull, 0x029fa4d8ull);

    // Local secondary RenderTargetColor at sp + 0x48
    uint32_t local_rt = sp + 0x48u;
    c->x[0] = (uint64_t)local_rt;
    t49_call(c, 0x029d1000ull, 0x029fa4e0ull);

    uint32_t p10 = m_ldp32(m, x19 + 0x10u);
    if (m_ld8(m, p10 + 0x580u) != 0u && !t49_bloom_flag_check(m, p10)) {
        uint32_t p8 = m_ldp32(m, x19 + 8u);
        c->x[0] = (uint64_t)local_rt;
        c->x[1] = m_ld64(m, p8 + 0x408u);
        c->x[2] = (uint64_t)m_ld8(m, sp + 0x11eu);
        c->x[3] = (uint64_t)m_ld16(m, sp + 0x11cu);
        t49_call_weak(c, hle_game_01667160, 0x01667160ull, 0x029fa554ull);
        m_st64(m, x20_saved + 0x1e8u, (uint64_t)local_rt);
        p10 = m_ldp32(m, x19 + 0x10u);
    }

    uint32_t x24_prog = m_ldp32(m, p10 + 0x4d8u);
    c->x[0] = (uint64_t)x24_prog;
    c->x[1] = (uint64_t)draw;
    t49_call(c, 0x029d4d90ull, 0x029fa574ull);

    m_st16(m, x20_saved + 0x3ecu, 0x0101u);
    m_st8(m,  x20_saved + 0x3eeu, 1u);
    t49_atomic_fetch_or32(c, x20_saved + 0x3fcu, 4u);

    uint32_t p8_cur = m_ldp32(m, x19 + 8u);
    m_st16(m, p8_cur + 0x4d4u, 0x0101u);
    m_st8(m,  p8_cur + 0x4d6u, 1u);
    t49_atomic_fetch_or32(c, p8_cur + 0x4e4u, 4u);

    uint32_t loop_cnt = (uint32_t)m_ld8(m, x20_saved + 0x361u);
    m_st32(m, x29 - 0x68u, loop_cnt);

    if (loop_cnt != 0u) {
        int64_t  freq        = (int64_t)m_ld64(m, m_ldp32(m, 0x042d1150u));
        uint64_t sleep_ticks = (uint64_t)(freq / 1000000ll);
        m_st64(m, sp + 0u, (uint64_t)(x19 + 0x20u));

        for (uint32_t w25 = 0u; w25 != loop_cnt; w25++) {
            if (w25 == 0u) {
                if (m_ld32(m, sp + 0x0cu) != 0u) {
                    c->x[1] = (uint64_t)draw;
                    c->x[2] = (uint64_t)x22_rb;
                    c->x[3] = 0ull;
                    c->x[4] = 0ull;
                    t49_call(c, 0x029f9be0ull, 0x029fa6f4ull);

                    uint32_t p8 = m_ldp32(m, x19 + 8u);
                    m_st16(m, p8 + 0xc4u, 0x0101u);
                    m_st8(m,  p8 + 0xc6u, 0u);
                    t49_atomic_fetch_or32(c, p8 + 0xd4u, 4u);

                    c->x[0] = (uint64_t)draw;
                    c->x[1] = m_ld64(m, x19 + 8u);
                    t49_call(c, 0x02a09be0ull, 0x029fa72cull);

                    uint32_t p8b = m_ldp32(m, x19 + 8u);
                    c->x[0] = m_ld64(m, p8b + 0x1e0u);
                    c->x[1] = (uint64_t)draw;
                    t49_call(c, 0x029d1360ull, 0x029fa73cull);

                    c->x[0] = (uint64_t)x24_prog;
                    c->x[1] = (uint64_t)draw;
                    t49_call(c, 0x029d4d90ull, 0x029fa748ull);
                    loop_cnt = m_ld32(m, x29 - 0x68u);
                    continue;
                }

                // w25 == 0 and fl_init == 0
                uint32_t p10b = m_ldp32(m, x19 + 0x10u);
                if (m_ld8(m, p10b + 0x580u) != 0u && !t49_bloom_flag_check(m, p10b)) {
                    // 0x029fab54 path
                    uint32_t off9 = (m_ld8(m, x19 + 0x30u) == 0u) ? 8u : 0x10u;
                    m_st32(m, x19 + 4u, 0u);
                    x24_prog = m_ldp32(m, p10b + off9 + 0x4d8u);
                    c->x[0] = (uint64_t)x24_prog;
                    c->x[1] = (uint64_t)draw;
                    t49_call(c, 0x029d4d90ull, 0x029fab80ull);

                    uint32_t p8 = m_ldp32(m, x19 + 8u);
                    m_st16(m, p8 + 0xc4u, 0u);
                    m_st8(m,  p8 + 0xc6u, 0u);
                    t49_atomic_fetch_or32(c, p8 + 0xd4u, 4u);

                    p8 = m_ldp32(m, x19 + 8u);
                    m_st16(m, p8 + 0x1a4u, 0u);
                    m_st8(m,  p8 + 0x1a6u, 0u);
                    t49_atomic_fetch_or32(c, p8 + 0x1b4u, 4u);

                    p8 = m_ldp32(m, x19 + 8u);
                    t49_shader_prog_sync(c, x24_prog, sleep_ticks, 1, 0x029fabf8ull, 0x029fac04ull);
                    {
                        uint32_t cnt60 = m_ld32(m, x24_prog + 0x60u);
                        uint32_t arr68 = m_ldp32(m, x24_prog + 0x68u);
                        c->x[0] = (uint64_t)(p8 + 0xe0u);
                        c->x[1] = (uint64_t)draw;
                        c->x[2] = (uint64_t)((cnt60 > 1u) ? (arr68 + 0x18u) : arr68);
                        c->x[3] = 0xffffffffull;
                        c->x[4] = 0ull;
                        t49_call_weak(c, hle_game_029d9dc0, 0x029d9dc0ull, 0x029fac40ull);
                    }

                    uint32_t p10c = m_ldp32(m, x19 + 0x10u);
                    if (m_ld8(m, p10c + 0x18u) != 0u &&
                        m_ld8(m, p10c + 0x58u) != 0u &&
                        m_ldf32(m, p10c + 0x238u) > 0.0f) {
                        uint32_t p8d = m_ldp32(m, x19 + 8u);
                        float    mip = (float)(uint32_t)((uint32_t)m_ld8(m, p8d + 0x531u) - 1u);
                        m_stf32(m, p8d + 0x5b0u, mip);
                        m_stf32(m, p8d + 0x5b4u, mip);
                        m_st32(m,  p8d + 0x5b8u, 0u);
                        t49_atomic_fetch_or32(c, p8d + 0x5ccu, 8u);

                        p8d = m_ldp32(m, x19 + 8u);
                        t49_shader_prog_sync(c, x24_prog, sleep_ticks, 1, 0x029facc4ull, 0x029facd0ull);
                        uint32_t cnt60 = m_ld32(m, x24_prog + 0x60u);
                        uint32_t arr68 = m_ldp32(m, x24_prog + 0x68u);
                        c->x[0] = (uint64_t)(p8d + 0x4f8u);
                        c->x[1] = (uint64_t)draw;
                        c->x[2] = (uint64_t)((cnt60 > 3u) ? (arr68 + 0x48u) : arr68);
                        c->x[3] = 0xffffffffull;
                        c->x[4] = 0ull;
                        t49_call_weak(c, hle_game_029d9dc0, 0x029d9dc0ull, 0x029fad0cull);
                        p10c = m_ldp32(m, x19 + 0x10u);
                    }

                    // Uniform slot 6
                    {
                        float s0 = m_ldf32(m, x19 + 0x20u);
                        float s1 = m_ldf32(m, x19 + 0x24u);
                        float s3 = (1.0f - (s0 / s1)) / s0;
                        m_stf32(m, x29 - 0x64u, s3);
                        float s2      = 1.0f / s0;
                        float s0_diff = s1 - s0;
                        uint8_t b30   = m_ld8(m, x19 + 0x30u);
                        float out0    = (b30 == 0u) ? s2 : s0_diff;
                        uint32_t out1 = (b30 == 0u) ? m_ld32(m, x29 - 0x64u) : m_ld32(m, x19 + 0x20u);
                        float a1 = m_ldf32(m, p10c + 0x1b8u), a2 = m_ldf32(m, p10c + 0x1d8u);
                        float out2 = (a1 < a2) ? a1 : a2;
                        float b1 = m_ldf32(m, p10c + 0x1f8u), b2 = m_ldf32(m, p10c + 0x218u);
                        float out3 = (b1 > b2) ? b1 : b2;
                        m_stf32(m, sp + 0x38u, out0);
                        m_st32(m,  sp + 0x3cu, out1);
                        m_stf32(m, sp + 0x40u, out2);
                        m_stf32(m, sp + 0x44u, out3);

                        t49_shader_prog_sync(c, x24_prog, sleep_ticks, 1, 0x029fad98ull, 0x029fada4ull);
                        uint32_t cnt30 = m_ld32(m, x24_prog + 0x30u);
                        uint32_t arr38 = m_ldp32(m, x24_prog + 0x38u);
                        uint32_t loc   = (cnt30 > 6u) ? (arr38 + 0x90u) : arr38;
                        if (m_ld32(m, loc) != 0xffffffffu) {
                            t49_update_uniform_029d1e10(c, loc, draw, 4u, sp + 0x38u, 0x029fade8ull);
                        }
                    }

                    // Uniform slot 7
                    {
                        uint32_t p8e = m_ldp32(m, x19 + 8u);
                        uint32_t tw  = (uint32_t)m_ld16(m, p8e + 0x30u);
                        if (tw <= 1u) tw = 1u;
                        float    fw  = (float)tw;
                        uint32_t d0  = t49_tex_get_depth(m, p8e);
                        uint32_t th  = (uint32_t)m_ld16(m, p8e + 0x32u);
                        uint32_t hm  = ((int32_t)d0 > (int32_t)th) ? d0 : th;
                        float    fh  = (float)hm;
                        m_stf32(m, sp + 0x38u, 1.0f / fw);
                        m_stf32(m, sp + 0x3cu, 1.0f / fh);
                        m_stf32(m, sp + 0x40u, fw);
                        m_stf32(m, sp + 0x44u, fh);

                        t49_shader_prog_sync(c, x24_prog, sleep_ticks, 1, 0x029fae48ull, 0x029fae54ull);
                        uint32_t cnt30 = m_ld32(m, x24_prog + 0x30u);
                        uint32_t arr38 = m_ldp32(m, x24_prog + 0x38u);
                        uint32_t loc   = (cnt30 > 7u) ? (arr38 + 0xa8u) : arr38;
                        if (m_ld32(m, loc) != 0xffffffffu) {
                            t49_update_uniform_029d1e10(c, loc, draw, 4u, sp + 0x38u, 0x029fae98ull);
                        }
                    }

                    if (m_ld8(m, m_ldp32(m, x19 + 0x10u) + 0x98u) != 0u) {
                        c->x[1] = (uint64_t)draw;
                        c->x[2] = (uint64_t)x19;
                        c->x[3] = (uint64_t)x24_prog;
                        t49_call(c, 0x029fb510ull, 0x029faeb4ull);
                    }
                } else {
                    // 0x029faa88 path
                    uint32_t p8e = m_ldp32(m, x19 + 8u);
                    uint32_t tw  = (uint32_t)m_ld16(m, p8e + 0x30u);
                    if (tw <= 1u) tw = 1u;
                    float    inv_w = 1.0f / (float)tw;
                    uint32_t d0  = t49_tex_get_depth(m, p8e);
                    uint32_t th  = (uint32_t)m_ld16(m, p8e + 0x32u);
                    uint32_t hm  = ((int32_t)d0 > (int32_t)th) ? d0 : th;
                    float    inv_h = 1.0f / (float)hm;
                    float    s0_c  = m_ldf32(m, x0_in + 0x8c4u);
                    float    z_c   = s0_c * 0.0f;
                    m_stf32(m, sp + 0x38u, s0_c * inv_w);
                    m_stf32(m, sp + 0x3cu, s0_c * inv_h);
                    m_stf32(m, sp + 0x40u, z_c);
                    m_stf32(m, sp + 0x44u, z_c);

                    t49_shader_prog_sync(c, x24_prog, sleep_ticks, 1, 0x029fab00ull, 0x029fab0cull);
                    uint32_t cnt30 = m_ld32(m, x24_prog + 0x30u);
                    uint32_t arr38 = m_ldp32(m, x24_prog + 0x38u);
                    uint32_t loc   = (cnt30 > 7u) ? (arr38 + 0xa8u) : arr38;
                    if (m_ld32(m, loc) != 0xffffffffu) {
                        t49_update_uniform_029d1e10(c, loc, draw, 4u, sp + 0x38u, 0x029fab50ull);
                    }
                }

                // Common 0x029faeb4: bind sampler 0
                {
                    uint32_t p8f = m_ldp32(m, x19 + 8u);
                    t49_shader_prog_sync(c, x24_prog, sleep_ticks, 1, 0x029faee0ull, 0x029faeecull);
                    c->x[0] = (uint64_t)p8f;
                    c->x[1] = (uint64_t)draw;
                    c->x[2] = m_ld64(m, x24_prog + 0x68u);
                    c->x[3] = 0xffffffffull;
                    c->x[4] = 0ull;
                    t49_call_weak(c, hle_game_029d9dc0, 0x029d9dc0ull, 0x029faf18ull);
                }

                uint32_t p10d = m_ldp32(m, x19 + 0x10u);
                if (m_ld8(m, p10d + 0x580u) != 0u && !t49_bloom_flag_check(m, p10d)) {
                    if ((uint32_t)m_ld8(m, sp + 0x11eu) != w25) {
                        t49_atomic_fetch_or32(c, sp + 0x118u, 1u);
                        m_st8(m, sp + 0x11eu, (uint8_t)w25);
                    }
                }
            } else {
                // w25 >= 1
                uint32_t p10b = m_ldp32(m, x19 + 0x10u);
                if (w25 == 1u && m_ld8(m, p10b + 0x580u) != 0u && !t49_bloom_flag_check(m, p10b)) {
                    m_st32(m, x19 + 4u, 1u);
                    x24_prog = m_ldp32(m, p10b + 0x4d8u);
                    c->x[0] = (uint64_t)x24_prog;
                    c->x[1] = (uint64_t)draw;
                    t49_call(c, 0x029d4d90ull, 0x029fa6a4ull);

                    uint32_t p8 = m_ldp32(m, x19 + 8u);
                    uint32_t p10x = m_ldp32(m, x19 + 0x10u);
                    uint32_t v258 = m_ld32(m, p10x + 0x258u);
                    m_st32(m, p8 + 0x5b0u, v258);
                    m_st32(m, p8 + 0x5b4u, v258);
                    m_st32(m, p8 + 0x5b8u, 0u);
                    t49_atomic_fetch_or32(c, p8 + 0x5ccu, 8u);
                }

                uint32_t w20_prev = w25 - 1u;
                float    s10      = (float)w20_prev;
                m_st32(m,  x20_saved + 0x3e8u, 0u);
                m_stf32(m, x20_saved + 0x3e0u, s10);
                m_stf32(m, x20_saved + 0x3e4u, s10);
                t49_atomic_fetch_or32(c, x20_saved + 0x3fcu, 8u);

                t49_shader_prog_sync(c, x24_prog, sleep_ticks, 1, 0x029fa7c0ull, 0x029fa7ccull);
                c->x[0] = (uint64_t)x21_samp;
                c->x[1] = (uint64_t)draw;
                c->x[2] = m_ld64(m, x24_prog + 0x68u);
                c->x[3] = 0xffffffffull;
                c->x[4] = 0ull;
                t49_call_weak(c, hle_game_029d9dc0, 0x029d9dc0ull, 0x029fa7f8ull);

                uint32_t p10c = m_ldp32(m, x19 + 0x10u);
                if (m_ld8(m, p10c + 0x580u) != 0u && !t49_bloom_flag_check(m, p10c)) {
                    uint32_t p8 = m_ldp32(m, x19 + 8u);
                    m_stf32(m, p8 + 0x4c8u, s10);
                    m_stf32(m, p8 + 0x4ccu, s10);
                    m_st32(m,  p8 + 0x4d0u, 0u);
                    t49_atomic_fetch_or32(c, p8 + 0x4e4u, 8u);

                    p8 = m_ldp32(m, x19 + 8u);
                    t49_shader_prog_sync(c, x24_prog, sleep_ticks, 1, 0x029fa8a4ull, 0x029fa8b0ull);
                    uint32_t cnt60 = m_ld32(m, x24_prog + 0x60u);
                    uint32_t arr68 = m_ldp32(m, x24_prog + 0x68u);
                    c->x[0] = (uint64_t)(p8 + 0x410u);
                    c->x[1] = (uint64_t)draw;
                    c->x[2] = (uint64_t)((cnt60 > 1u) ? (arr68 + 0x18u) : arr68);
                    c->x[3] = 0xffffffffull;
                    c->x[4] = 0ull;
                    t49_call_weak(c, hle_game_029d9dc0, 0x029d9dc0ull, 0x029fa8ecull);
                }

                // Uniform slot 7
                {
                    uint32_t tw = ((uint32_t)m_ld16(m, x20_saved + 0x358u)) >> (w20_prev & 31u);
                    if ((int32_t)tw <= 1) tw = 1u;
                    float    inv_w = 1.0f / (float)tw;
                    uint32_t d0 = t49_tex_get_depth(m, x21_samp);
                    uint32_t th = ((uint32_t)m_ld16(m, x20_saved + 0x35au)) >> (w20_prev & 31u);
                    uint32_t hm = ((int32_t)d0 > (int32_t)th) ? d0 : th;
                    float    inv_h = 1.0f / (float)hm;
                    float    s0_c  = m_ldf32(m, x0_in + 0x8c4u);
                    float    z_c   = s0_c * 0.0f;
                    m_stf32(m, sp + 0x38u, s0_c * inv_w);
                    m_stf32(m, sp + 0x3cu, s0_c * inv_h);
                    m_stf32(m, sp + 0x40u, z_c);
                    m_stf32(m, sp + 0x44u, z_c);

                    t49_shader_prog_sync(c, x24_prog, sleep_ticks, 1, 0x029fa964ull, 0x029fa970ull);
                    uint32_t cnt30 = m_ld32(m, x24_prog + 0x30u);
                    uint32_t arr38 = m_ldp32(m, x24_prog + 0x38u);
                    uint32_t loc   = (cnt30 > 7u) ? (arr38 + 0xa8u) : arr38;
                    if (m_ld32(m, loc) != 0xffffffffu) {
                        t49_update_uniform_029d1e10(c, loc, draw, 4u, sp + 0x38u, 0x029fa9b4ull);
                    }
                }

                uint32_t p10d = m_ldp32(m, x19 + 0x10u);
                if (m_ld8(m, p10d + 0x580u) != 0u && !t49_bloom_flag_check(m, p10d)) {
                    if ((uint32_t)m_ld8(m, sp + 0x11eu) != w25) {
                        t49_atomic_fetch_or32(c, sp + 0x118u, 1u);
                        m_st8(m, sp + 0x11eu, (uint8_t)w25);
                    }
                }
            }

            // Common iteration tail 0x029faf24
            c->x[1] = (uint64_t)draw;
            c->x[2] = (uint64_t)x22_rb;
            c->x[3] = (uint64_t)w25;
            c->x[4] = 0ull;
            t49_call(c, 0x029f9be0ull, 0x029faf3cull);

            c->x[0] = (uint64_t)x0_in;
            c->x[1] = (uint64_t)draw;
            c->x[2] = (uint64_t)x19;
            t49_call(c, 0x029fb9b0ull, 0x029faf4cull);

            uint32_t p8t = m_ldp32(m, x19 + 8u);
            c->x[0] = m_ld64(m, p8t + 0x1e0u);
            c->x[1] = (uint64_t)draw;
            t49_call(c, 0x029d1360ull, 0x029faf5cull);

            loop_cnt = m_ld32(m, x29 - 0x68u);
        }
    }

    // Post-loop cleanup & local_rt destructor
    m_st16(m, x20_saved + 0x3ecu, 0x0101u);
    m_st8(m,  x20_saved + 0x3eeu, 2u);
    t49_atomic_fetch_or32(c, x20_saved + 0x3fcu, 4u);

    float max_lod = (float)(uint32_t)m_ld8(m, x20_saved + 0x361u) + (-1.0f);
    m_st32(m,  x20_saved + 0x3e0u, 0u);
    m_st32(m,  x20_saved + 0x3e8u, 0u);
    m_stf32(m, x20_saved + 0x3e4u, max_lod);
    t49_atomic_fetch_or32(c, x20_saved + 0x3fcu, 8u);

    m_st64(m, local_rt, m_ld64(m, 0x042e70d0u) + 0x10ull);
    c->x[0] = (uint64_t)(local_rt + 0x58u);
    t49_call(c, 0x029cc130ull, 0x029fafe8ull);

    c->sp = saved_sp;
}

// Helper for 0x02a6a8a0: variation table lookup at hdr+0x38[idx]
ACNH_ALWAYS_INLINE uint32_t t49_dof_var_bit(const uint8_t *m, uint32_t x8_sh, uint32_t idx) {
    uint32_t hdr = m_ldp32(m, x8_sh + 8u);
    uint32_t cnt = m_ld32(m, hdr + 0x30u);
    uint32_t arr = m_ldp32(m, hdr + 0x38u);
    uint32_t ent = (cnt > idx) ? (arr + idx * 0x38u) : arr;
    return (uint32_t)m_ld16(m, ent + 0x30u);
}

// 9. 0x02a6a8a0 (734i): agl::fx::DepthOfField::drawCoc
ACNH_HOT void hle_game_02a6a8a0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x23 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t w2  = (uint32_t)c->x[2];
    uint32_t w21 = (uint32_t)c->x[3];

    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x160ull);
    c->sp = (uint64_t)sp;

    uint32_t w8_m  = m_ld32(m, x23 + 0x18u) & w2;
    uint32_t cnt5d = m_ld32(m, x23 + 0x5d0u);
    int64_t  idx5d = (cnt5d > w8_m) ? (int64_t)(int32_t)w8_m : 0ll;
    uint32_t x27   = m_ldp32(m, (uint32_t)((int64_t)m_ldp32(m, x23 + 0x5d8u) + (idx5d << 3)));

    uint32_t cnt5c = m_ld32(m, x23 + 0x5c0u);
    uint32_t arr5c = m_ldp32(m, x23 + 0x5c8u);
    uint32_t x26   = (cnt5c > w2)
                   ? (uint32_t)((int64_t)arr5c + (int64_t)(int32_t)w2 * 0x838ll)
                   : arr5c;

    uint32_t x20 = x26 + 0x1c0u;
    uint32_t w24 = (uint32_t)m_ld16(m, x26 + 0x1f0u);
    if (w24 <= 1u) w24 = 1u;
    uint32_t d0  = t49_tex_get_depth(m, x20);
    uint32_t th  = (uint32_t)m_ld16(m, x26 + 0x1f2u);
    uint32_t w25 = ((int32_t)d0 > (int32_t)th) ? d0 : th;

    // sead::GraphicsContext init + apply
    t49_gfx_ctx_init(m, sp + 0x60u);
    m_st16(m, sp + 0x60u, 0u);
    m_st32(m, sp + 0x64u, 0u);
    m_st32(m, sp + 0x7cu, (m_ld32(m, x27 + 0x450u) == 0u) ? 0xfu : 0xffu);
    c->x[0] = (uint64_t)(sp + 0x60u);
    c->x[1] = (uint64_t)x19;
    t49_call_weak(c, hle_game_029a6380, 0x029a6380ull, 0x02a6a964ull);

    // Shader variation resolution
    uint32_t sh_mgr = m_ldp32(m, m_ldp32(m, 0x042e8c28u));
    uint32_t x8_sh  = 0u;
    if (m_ld32(m, sh_mgr + 8u) >= 0x3fu) {
        x8_sh = m_ldp32(m, m_ldp32(m, sh_mgr + 0x10u) + 0x1f0u);
    }
    uint32_t var_idx = 0u;
    if (m_ld8(m, x27 + 0x490u) != 0u) {
        uint32_t hdr0 = m_ldp32(m, x8_sh + 8u);
        var_idx = (uint32_t)m_ld16(m, m_ldp32(m, hdr0 + 0x38u) + 0x30u);
    }
    if ((w21 & 1u) != 0u)             var_idx += t49_dof_var_bit(m, x8_sh, 3u);
    if (m_ld32(m, x27 + 0x450u) != 0u) var_idx += t49_dof_var_bit(m, x8_sh, 4u);
    if (m_ld8(m,  x27 + 0x2a8u) != 0u) var_idx += t49_dof_var_bit(m, x8_sh, 5u);
    if (m_ld8(m,  x23 + 0x4e0u) != 0u) var_idx += t49_dof_var_bit(m, x8_sh, 6u);
    if (m_ld8(m,  x23 + 0x500u) != 0u) var_idx += t49_dof_var_bit(m, x8_sh, 7u);
    if (m_ld8(m,  x27 + 0x168u) != 0u && m_ldf32(m, x27 + 0x1c8u) > 0.0f) {
        var_idx += t49_dof_var_bit(m, x8_sh, 1u);
    }
    if (m_ld8(m,  x27 + 0x208u) != 0u && m_ldf32(m, x27 + 0x268u) > 0.0f) {
        var_idx += t49_dof_var_bit(m, x8_sh, 2u);
    }

    uint32_t hdr = m_ldp32(m, x8_sh + 8u);
    uint32_t prog;
    if ((int32_t)var_idx > 0) {
        uint32_t idx   = var_idx - 1u;
        uint32_t cnt20 = m_ld32(m, hdr + 0x20u);
        uint32_t arr28 = m_ldp32(m, hdr + 0x28u);
        prog = (cnt20 > idx)
             ? (uint32_t)((int64_t)arr28 + (int64_t)(int32_t)idx * 0x190ll)
             : arr28;
    } else {
        prog = m_ldp32(m, hdr + 0x18u);
    }

    float s9_w  = (float)w24;
    float s10_h = (float)w25;

    c->x[0] = (uint64_t)prog;
    c->x[1] = (uint64_t)x19;
    t49_call(c, 0x029d4d90ull, 0x02a6ab68ull);

    // Block 1: uniform slots 1 & 0
    {
        float s1_7fc = m_ldf32(m, x26 + 0x7fcu);
        float s0     = s1_7fc * m_ldf32(m, x27 + 0x18u);
        float s1     = s1_7fc * m_ldf32(m, x27 + 0x38u);
        s1 = (s1 > 0.0f) ? (1.0f / s1) : 0.0f;

        m_stf32(m, sp + 0x08u, s1 * m_ldf32(m, x23 + 0x5a0u));
        m_st32(m,  sp + 0x0cu, 0u);
        m_st32(m,  sp + 0x10u, m_ld32(m, x27 + 0x58u));
        m_st32(m,  sp + 0x14u, 0x461c4000u);

        m_stf32(m, sp + 0x50u, s1 * m_ldf32(m, x23 + 0x5b0u));
        m_stf32(m, sp + 0x54u, s1 * m_ldf32(m, x23 + 0x5b4u));
        m_stf32(m, sp + 0x58u, s1 * m_ldf32(m, x23 + 0x5b8u));
        m_stf32(m, sp + 0x5cu, t49_fneg_f32(s0 * s1));

        s9_w  = 1.0f / s9_w;
        s10_h = 1.0f / s10_h;

        t49_shader_prog_sync(c, prog, 0ull, 0, 0x02a6ac00ull, 0x02a6ac3cull);
        uint32_t cnt30 = m_ld32(m, prog + 0x30u);
        uint32_t arr38 = m_ldp32(m, prog + 0x38u);
        uint32_t loc1  = (cnt30 > 1u) ? (arr38 + 0x18u) : arr38;
        if (m_ld32(m, loc1) != 0xffffffffu) {
            t49_update_uniform_029d1e10(c, loc1, x19, 4u, sp + 0x08u, 0x02a6ac80ull);
        }

        t49_shader_prog_sync(c, prog, 0ull, 0, 0x02a6aca4ull, 0x02a6ace0ull);
        uint32_t loc0 = m_ldp32(m, prog + 0x38u);
        if (m_ld32(m, loc0) != 0xffffffffu) {
            t49_update_uniform_029d1e10(c, loc0, x19, 4u, sp + 0x50u, 0x02a6ad14ull);
        }
    }

    // Block 2: uniform slot 8 & sampler slot 2
    {
        float s1_7fc = m_ldf32(m, x26 + 0x7fcu);
        float s0     = s1_7fc * m_ldf32(m, x27 + 0xc0u);
        float s1     = s1_7fc * m_ldf32(m, x27 + 0xe0u);
        s1 = (s1 > 0.0f) ? (1.0f / s1) : 0.0f;

        m_stf32(m, sp + 0x08u, s1);
        m_st32(m,  sp + 0x0cu, 0u);
        m_st32(m,  sp + 0x10u, m_ld32(m, x27 + 0x100u));
        m_st32(m,  sp + 0x14u, 0x461c4000u);

        m_stf32(m, sp + 0x50u, s1 * m_ldf32(m, x23 + 0x5b0u));
        m_stf32(m, sp + 0x54u, s1 * m_ldf32(m, x23 + 0x5b4u));
        m_stf32(m, sp + 0x58u, s1 * m_ldf32(m, x23 + 0x5b8u));
        m_stf32(m, sp + 0x5cu, t49_fneg_f32(s0 * s1));

        t49_shader_prog_sync(c, prog, 0ull, 0, 0x02a6ad98ull, 0x02a6add4ull);
        uint32_t cnt30 = m_ld32(m, prog + 0x30u);
        uint32_t arr38 = m_ldp32(m, prog + 0x38u);
        uint32_t loc8  = (cnt30 > 8u) ? (arr38 + 0xc0u) : arr38;
        if (m_ld32(m, loc8) != 0xffffffffu) {
            t49_update_uniform_029d1e10(c, loc8, x19, 4u, sp + 0x08u, 0x02a6ae18ull);
        }

        t49_shader_prog_sync(c, prog, 0ull, 0, 0x02a6ae40ull, 0x02a6ae7cull);
        uint32_t cnt60 = m_ld32(m, prog + 0x60u);
        uint32_t arr68 = m_ldp32(m, prog + 0x68u);
        c->x[0] = (uint64_t)(x26 + 0x2a0u);
        c->x[1] = (uint64_t)x19;
        c->x[2] = (uint64_t)((cnt60 > 2u) ? (arr68 + 0x30u) : arr68);
        c->x[3] = 0xffffffffull;
        c->x[4] = 0ull;
        t49_call_weak(c, hle_game_029d9dc0, 0x029d9dc0ull, 0x02a6aeb8ull);
    }

    // Block 3: uniform slot 7 & sampler slot 1
    {
        float s0 = m_ldf32(m, x23 + 0x560u);
        m_stf32(m, sp + 0x08u, s0 + s0);
        m_st64(m,  sp + 0x0cu, 0ull);
        m_st32(m,  sp + 0x14u, 0u);

        t49_shader_prog_sync(c, prog, 0ull, 0, 0x02a6aef0ull, 0x02a6af2cull);
        uint32_t cnt30 = m_ld32(m, prog + 0x30u);
        uint32_t arr38 = m_ldp32(m, prog + 0x38u);
        uint32_t loc7  = (cnt30 > 7u) ? (arr38 + 0xa8u) : arr38;
        if (m_ld32(m, loc7) != 0xffffffffu) {
            t49_update_uniform_029d1e10(c, loc7, x19, 4u, sp + 0x08u, 0x02a6af70ull);
        }

        t49_shader_prog_sync(c, prog, 0ull, 0, 0x02a6af98ull, 0x02a6afd4ull);
        uint32_t cnt60 = m_ld32(m, prog + 0x60u);
        uint32_t arr68 = m_ldp32(m, prog + 0x68u);
        c->x[0] = (uint64_t)(x26 + 0xe0u);
        c->x[1] = (uint64_t)x19;
        c->x[2] = (uint64_t)((cnt60 > 1u) ? (arr68 + 0x18u) : arr68);
        c->x[3] = 0xffffffffull;
        c->x[4] = 0ull;
        t49_call_weak(c, hle_game_029d9dc0, 0x029d9dc0ull, 0x02a6b010ull);
    }

    // Block 4: uniform slots 2, 3, 4, 9
    {
        float s0  = m_ldf32(m, x26 + 0x804u);
        float s1  = m_ldf32(m, x26 + 0x800u);
        float s6  = s0 - s1;
        float s2  = m_ldf32(m, x27 + 0x1a8u);
        float s3  = m_ldf32(m, x27 + 0x188u);
        float s4  = m_ldf32(m, x27 + 0x248u);
        float s5  = m_ldf32(m, x27 + 0x228u);
        s2 = s2 - s3;
        s4 = s4 - s5;
        s2 = s6 / s2;
        float s18 = s2 * s3;
        float s7  = 1.0f / s6;
        s3 = t49_fneg_f32(s7 * s18);
        float s16 = m_ldf32(m, x27 + 0x2e8u);
        float s17 = m_ldf32(m, x27 + 0x2c8u);
        s16 = s16 - s17;
        m_stf32(m, sp + 0x08u, s2);
        m_stf32(m, sp + 0x0cu, s3);

        s4  = s6 / s4;
        s18 = s4 * s5;
        s5  = t49_fneg_f32(s7 * s18);
        m_stf32(m, sp + 0x10u, s4);
        m_stf32(m, sp + 0x14u, s5);

        m_st32(m, sp + 0x50u, m_ld32(m, x27 + 0x1e8u));
        m_st32(m, sp + 0x54u, m_ld32(m, x27 + 0x1c8u));
        m_st32(m, sp + 0x58u, m_ld32(m, x27 + 0x268u));
        m_st32(m, sp + 0x5cu, 0u);

        m_stf32(m, sp + 0x48u, s9_w);
        m_stf32(m, sp + 0x4cu, s10_h);
        m_stf32(m, sp + 0x40u, 1.0f - (s1 / s0));
        m_stf32(m, sp + 0x44u, s7 * s1);

        m_st32(m, sp + 0x38u, m_ld32(m, x27 + 0x328u));
        m_st32(m, sp + 0x3cu, m_ld32(m, x27 + 0x308u));

        float t0 = s6 / s16;
        float t2 = t0 * s17;
        float t1 = t49_fneg_f32(s7 * t2);
        m_stf32(m, sp + 0x30u, t0);
        m_stf32(m, sp + 0x34u, t1);

        static const uint32_t k_idx[4]  = { 2u, 3u, 4u, 9u };
        static const uint32_t k_off[4]  = { 0x30u, 0x48u, 0x60u, 0xd8u };
        static const uint32_t k_src[4]  = { 0x08u, 0x50u, 0x40u, 0x30u };
        static const uint64_t k_lr5[4]  = { 0x02a6b0ccull, 0x02a6b170ull, 0x02a6b214ull, 0x02a6b2b8ull };
        static const uint64_t k_lr2[4]  = { 0x02a6b108ull, 0x02a6b1acull, 0x02a6b250ull, 0x02a6b2f4ull };
        static const uint64_t k_lre[4]  = { 0x02a6b14cull, 0x02a6b1f0ull, 0x02a6b294ull, 0x02a6b338ull };
        for (uint32_t j = 0u; j < 4u; j++) {
            t49_shader_prog_sync(c, prog, 0ull, 0, k_lr5[j], k_lr2[j]);
            uint32_t cnt30 = m_ld32(m, prog + 0x30u);
            uint32_t arr38 = m_ldp32(m, prog + 0x38u);
            uint32_t loc   = (cnt30 > k_idx[j]) ? (arr38 + k_off[j]) : arr38;
            if (m_ld32(m, loc) != 0xffffffffu) {
                t49_update_uniform_029d1e10(c, loc, x19, 4u, sp + k_src[j], k_lre[j]);
            }
        }
    }

    // Bind render buffer + viewport + draw quad + invalidate color targets
    {
        uint32_t tw = (uint32_t)m_ld16(m, x26 + 0x528u);
        if (tw <= 1u) tw = 1u;
        float    fw = (float)tw;
        uint32_t d1 = t49_tex_get_depth(m, x26 + 0x4f8u);
        uint32_t th1 = (uint32_t)m_ld16(m, x26 + 0x52au);
        float    fh = (float)(((int32_t)d1 > (int32_t)th1) ? d1 : th1);

        uint32_t rb = x26 + 0x380u;
        m_stf32(m, x26 + 0x388u, fw);
        m_st64(m,  x26 + 0x390u, 0ull);
        m_stf32(m, x26 + 0x38cu, fh);
        m_stf32(m, x26 + 0x398u, fw);
        m_stf32(m, x26 + 0x39cu, fh);

        // Inlined 0x029a6140: vtable[+0x38](rb, x19)
        uint64_t vfn38 = m_ld64(m, m_ldp32(m, rb) + 0x38u);
        c->x[0] = (uint64_t)rb;
        c->x[1] = (uint64_t)x19;
        t49_call(c, vfn38, 0x02a6b388ull);

        t49_viewport_from_fb(m, sp + 0x08u, rb);
        c->x[0] = (uint64_t)(sp + 0x08u);
        c->x[1] = (uint64_t)x19;
        c->x[2] = (uint64_t)rb;
        t49_call_weak(c, hle_game_029a9960, 0x029a9960ull, 0x02a6b3a4ull);

        // 0x029cff30 is a 1-insn `ret` no-op
        t49_dof_draw_quad_02a6a770(c, x19, prog, x20);

        c->x[0] = (uint64_t)(x26 + 0x4f0u);
        c->x[1] = (uint64_t)x19;
        t49_call(c, 0x029d1360ull, 0x02a6b3e4ull);

        c->x[0] = (uint64_t)(x26 + 0x6f0u);
        c->x[1] = (uint64_t)x19;
        t49_call(c, 0x029d1360ull, 0x02a6b3f0ull);
    }

    c->sp = saved_sp;
}

// Helper for 0x02a697f0 debug overlay calls (0x02a048d0)
static void t49_dof_debug_overlay(Cpu *c, uint32_t sp, uint32_t x20, uint32_t x26_draw,
                                  uint32_t w21, uint32_t x23_arg, uint32_t flag_off,
                                  uint32_t v0_off, uint32_t v1_off, uint64_t ret_lr) {
    uint8_t *m = c->mem;
    uint32_t cnt5c = m_ld32(m, x20 + 0x5c0u);
    uint32_t arr5c = m_ldp32(m, x20 + 0x5c8u);
    uint32_t r9    = (cnt5c > w21)
                   ? (uint32_t)((int64_t)arr5c + (int64_t)(int32_t)w21 * 0x838ll)
                   : arr5c;
    uint32_t w10   = m_ld32(m, x20 + 0x18u) & w21;
    uint32_t cnt5d = m_ld32(m, x20 + 0x5d0u);
    int64_t  idx5d = (cnt5d > w10) ? (int64_t)(int32_t)w10 : 0ll;
    uint32_t r10   = m_ldp32(m, (uint32_t)((int64_t)m_ldp32(m, x20 + 0x5d8u) + (idx5d << 3)));
    if (m_ld8(m, r10 + flag_off) == 0u) return;

    m_st32(m, sp + 0xb8u, m_ld32(m, r10 + v0_off));
    m_st32(m, sp + 0xbcu, m_ld32(m, r10 + v1_off));
    m_st64(m, sp + 0xe0u, m_ld64(m, 0x039ef760u));
    m_st64(m, sp + 0xe8u, m_ld64(m, 0x039ef768u));
    m_st64(m, sp + 0xf0u, m_ld64(m, 0x039ef770u));
    m_st64(m, sp + 0xf8u, m_ld64(m, 0x039ef778u));

    t49_v_set_u32_zero_hi(c, 0, m_ld32(m, r9 + 0x800u));
    t49_v_set_u32_zero_hi(c, 1, m_ld32(m, r9 + 0x804u));
    c->x[0] = (uint64_t)x26_draw;
    c->x[1] = m_ld64(m, x23_arg);
    c->x[2] = 2ull;
    c->x[3] = (uint64_t)(sp + 0xb8u);
    c->x[4] = (uint64_t)(sp + 0xe0u);
    t49_call(c, 0x02a048d0ull, ret_lr);
}

// 10. 0x02a697f0 (985i): agl::fx::DepthOfField::draw
ACNH_HOT void hle_game_02a697f0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t w21 = (uint32_t)c->x[2];
    uint32_t x24 = (uint32_t)c->x[3];
    uint32_t w27 = (uint32_t)c->x[4];

    if (m_ld8(m, x20 + 0x7d8u) == 0u) return;

    uint32_t w8_m  = m_ld32(m, x20 + 0x18u) & w21;
    uint32_t cnt5d = m_ld32(m, x20 + 0x5d0u);
    int64_t  idx5d = (cnt5d > w8_m) ? (int64_t)(int32_t)w8_m : 0ll;
    uint32_t x22   = m_ldp32(m, (uint32_t)((int64_t)m_ldp32(m, x20 + 0x5d8u) + (idx5d << 3)));

    if (w21 == 0xffffffffu) {
        if (m_ld32(m, x20 + 8u) == 0u) return;
    } else {
        if ((m_ld32(m, x20 + 8u) & (1u << (w21 & 31u))) == 0u) return;
    }

    uint32_t cnt5c = m_ld32(m, x20 + 0x5c0u);
    uint32_t arr5c = m_ldp32(m, x20 + 0x5c8u);
    uint32_t x25   = (cnt5c > w21)
                   ? (uint32_t)((int64_t)arr5c + (int64_t)(int32_t)w21 * 0x838ll)
                   : arr5c;

    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x1e0ull);
    uint32_t x29      = sp + 0x1d0u;
    c->sp = (uint64_t)sp;

    uint32_t pool_va = x25 + 0x808u;
    m_st64(m, sp + 0x98u, (uint64_t)pool_va);
    c->x[0] = (uint64_t)pool_va;
    t49_call(c, 0x02a485b0ull, 0x02a698a0ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->sp = saved_sp;
        return;
    }

    // Inlined 0x029a9be0([x24+8], x29-0x68, [x24+0])
    uint32_t sz_va = x29 - 0x68u;
    t49_viewport_get_fb_size(m, m_ldp32(m, x24 + 8u), sz_va, m_ldp32(m, x24));
    float lim64 = m_ldf32(m, 0x039d62c8u); // 64.0f
#ifndef GAME_HOT_HLE_STANDALONE
    bool skip_bloom = acnh_perf_should_skip_bloom();
#else
    bool skip_bloom = false;
#endif
    if (skip_bloom || m_ldf32(m, sz_va + 0u) < lim64 || m_ldf32(m, sz_va + 4u) < lim64) {
        uint32_t p_glob = m_ldp32(m, m_ldp32(m, 0x042d1b78u));
        c->x[0] = (uint64_t)x25;
        c->x[1] = m_ld64(m, p_glob + 0x18u);
        t49_call(c, 0x029d9c00ull, 0x02a698e8ull);
        c->sp = saved_sp;
        return;
    }

    float s8 = m_ldf32(m, x25 + 0x7f0u);
    float s9 = m_ldf32(m, x25 + 0x7f4u);
    m_st64(m, sp + 0x38u, (uint64_t)x22);
    m_st64(m, sp + 0xa0u, (uint64_t)x19);

    c->x[0] = m_ld64(m, m_ldp32(m, x24) + 0x20u);
    c->x[1] = (uint64_t)x19;
    t49_call(c, 0x029d1360ull, 0x02a6990cull);

    uint32_t x26_samp = x25 + 0x1c0u;
    uint64_t color_tex = m_ld64(m, x24 + 0x10u);
    if (color_tex == 0ull) {
        color_tex = m_ld64(m, m_ldp32(m, x24) + 0x20u) + 8ull;
    }
    c->x[0] = (uint64_t)x26_samp;
    c->x[1] = color_tex;
    t49_call(c, 0x029d9c00ull, 0x02a6992cull);

    uint32_t b20 = (uint32_t)m_ld8(m, x24 + 0x20u);
    uint64_t depth_tex = m_ld64(m, x24 + 0x18u);
    uint32_t flag_1c;
    if (depth_tex != 0ull && (m_ld8(m, x20 + 0x7e0u) & 2u) == 0u) {
        c->x[0] = (uint64_t)(x25 + 0xe0u);
        c->x[1] = depth_tex;
        t49_call(c, 0x029d9c00ull, 0x02a69948ull);
        flag_1c = (b20 != 0u) ? 1u : 0u;
    } else {
        uint64_t fb_depth = m_ld64(m, m_ldp32(m, x24) + 0x60u);
        if (fb_depth != 0ull) {
            c->x[0] = (uint64_t)(x25 + 0xe0u);
            c->x[1] = fb_depth + 8ull;
            t49_call(c, 0x029d9c00ull, 0x02a69984ull);
            flag_1c = 0u;
        } else {
            flag_1c = (b20 != 0u) ? 1u : 0u;
        }
    }
    m_st32(m, sp + 0x1cu, flag_1c);
    s8 = s8 * s9;

    uint64_t extra_tex = m_ld64(m, x24 + 0x28u);
    if (extra_tex != 0ull) {
        c->x[0] = (uint64_t)(x25 + 0x2a0u);
        c->x[1] = extra_tex;
        t49_call(c, 0x029d9c00ull, 0x02a6999cull);
    }

    float    fb_sx = m_ldf32(m, sz_va + 0u);
    float    fb_sy = m_ldf32(m, sz_va + 4u);
    uint32_t w23   = t49_fcvtzu_f32(s8 * fb_sx);
    uint32_t w22_h = t49_fcvtzu_f32(s8 * fb_sy);

    c->x[0] = (uint64_t)(m_ldp32(m, m_ldp32(m, 0x042e8360u)) + 0xf08u);
    c->x[1] = (uint64_t)x19;
    t49_call(c, 0x029db560ull, 0x02a699c8ull);

    m_st64(m, sp + 0x90u, (uint64_t)x20);
    m_st64(m, sp + 0x28u, (uint64_t)x24);

    // Optional pre-reduce pass
    uint64_t reduce_tex = 0ull;
    if ((m_ld16(m, x20 + 0x7e0u) & 0x80u) != 0u &&
        m_ld64(m, x24 + 0x10u) == 0ull &&
        m_ld32(m, x22 + 0x510u) == 0u) {
        float rw = (float)w23 + (float)w23;
        float rh = (float)w22_h + (float)w22_h;
        uint32_t rw_u = t49_fcvtzu_f32(rw);
        uint32_t rh_u = t49_fcvtzu_f32(rh);
        uint64_t str_vt = m_ld64(m, 0x042d0668u) + 0x10ull;
        m_st64(m, sp + 0xe0u, str_vt);
        m_st64(m, sp + 0xe8u, 0x0394936aull); // "reduce"
        m_st32(m, sp + 0x00u, 0u);
        m_st8(m,  sp + 0x08u, 1u);
        c->x[0] = (uint64_t)pool_va;
        c->x[1] = (uint64_t)x19;
        c->x[2] = (uint64_t)(sp + 0xe0u);
        c->x[3] = 0x1aull;
        c->x[4] = (uint64_t)rw_u;
        c->x[5] = (uint64_t)rh_u;
        c->x[6] = 1ull;
        c->x[7] = 0ull;
        t49_call(c, 0x02a48800ull, 0x02a69a64ull);
        reduce_tex = c->x[0];

        float z = 0.0f;
        uint32_t rb = x25 + 0x380u;
        uint32_t rt = x25 + 0x4f0u;
        m_stf32(m, x25 + 0x388u, rw);
        m_stf32(m, x25 + 0x38cu, rh);
        m_stf32(m, x25 + 0x390u, t49_fmin_f32(rw, z));
        m_stf32(m, x25 + 0x394u, t49_fmin_f32(rh, z));
        m_stf32(m, x25 + 0x398u, t49_fmaxnm_f32(rw, z));
        m_stf32(m, x25 + 0x39cu, t49_fmaxnm_f32(rh, z));

        if (m_ld8(m, x25 + 0x5c6u) != 0u) {
            t49_atomic_fetch_or32(c, x25 + 0x5c0u, 1u);
            m_st8(m, x25 + 0x5c6u, 0u);
        }

        c->x[0] = (uint64_t)rt;
        c->x[1] = reduce_tex;
        c->x[2] = 0ull;
        c->x[3] = (uint64_t)m_ld16(m, x25 + 0x5c4u);
        t49_call_weak(c, hle_game_01667160, 0x01667160ull, 0x02a69ad4ull);

        m_st64(m, x25 + 0x3a0u, (uint64_t)rt);
        t49_gfx_ctx_init(m, sp + 0xe0u);
        m_st16(m, sp + 0xe0u, 0u);
        m_st32(m, sp + 0xe4u, m_ld32(m, sp + 0xe4u) & 0xfffffffeu);
        c->x[0] = (uint64_t)(sp + 0xe0u);
        c->x[1] = (uint64_t)x19;
        t49_call_weak(c, hle_game_029a6380, 0x029a6380ull, 0x02a69b00ull);

        t49_viewport_from_fb(m, sp + 0xb8u, rb);
        c->x[0] = (uint64_t)(sp + 0xb8u);
        c->x[1] = (uint64_t)x19;
        c->x[2] = (uint64_t)rb;
        t49_call_weak(c, hle_game_029a9960, 0x029a9960ull, 0x02a69b1cull);

        uint64_t vfn38 = m_ld64(m, m_ldp32(m, rb) + 0x38u);
        c->x[0] = (uint64_t)rb;
        c->x[1] = (uint64_t)x19;
        t49_call(c, vfn38, 0x02a69b28ull);

        // 0x029cff40 is a 1-insn `ret` no-op
        uint32_t sh_mgr = m_ldp32(m, m_ldp32(m, 0x042e8c28u));
        uint32_t rprog  = 0u;
        if (m_ld32(m, sh_mgr + 8u) >= 0x42u) {
            rprog = m_ldp32(m, m_ldp32(m, sh_mgr + 0x10u) + 0x208u);
        }
        c->x[0] = (uint64_t)rprog;
        c->x[1] = (uint64_t)x19;
        t49_call(c, 0x029d4d90ull, 0x02a69b78ull);

        t49_dof_draw_quad_02a6a770(c, x19, rprog, x26_samp);

        c->x[0] = (uint64_t)rt;
        c->x[1] = (uint64_t)x19;
        t49_call(c, 0x029d1360ull, 0x02a69b94ull);

        c->x[0] = (uint64_t)x26_samp;
        c->x[1] = reduce_tex;
        t49_call(c, 0x029d9c00ull, 0x02a69ba0ull);
    }

    // Allocate detect0 & detect1 mip chains
    uint32_t w_al = (w23 + 3u) & 0xfffffffcu;
    uint32_t h_al = (w22_h + 3u) & 0xfffffffcu;
    uint64_t str_vt = m_ld64(m, 0x042d0668u) + 0x10ull;

    for (uint32_t i = 0u; i < 2u; i++) {
        uint64_t name_va = (i == 0u) ? 0x03927a35ull : 0x0397808aull; // "detect0" / "detect1"
        uint32_t base_i  = x25 + (i << 9);

        if ((m_ld8(m, x20 + 0x7e0u) & 0x40u) == 0u) {
            static const uint64_t k_alloc_lr[5] = {
                0x02a69c9cull, 0x02a69cd0ull, 0x02a69d00ull, 0x02a69d30ull, 0x02a69d78ull
            };
            for (uint32_t m_lv = 0u; m_lv < 5u; m_lv++) {
                m_st64(m, sp + 0xe0u, str_vt);
                m_st64(m, sp + 0xe8u, name_va);
                m_st32(m, sp + 0x00u, 0u);
                m_st8(m,  sp + 0x08u, 1u);
                c->x[0] = (uint64_t)pool_va;
                c->x[1] = (uint64_t)x19;
                c->x[2] = (uint64_t)(sp + 0xe0u);
                c->x[3] = 0x1aull;
                c->x[4] = (uint64_t)(w_al >> m_lv);
                c->x[5] = (uint64_t)(h_al >> m_lv);
                c->x[6] = 1ull;
                c->x[7] = 0ull;
                t49_call(c, 0x02a48800ull, k_alloc_lr[m_lv]);
                m_st64(m, base_i + 0x3e8u + (m_lv << 3), c->x[0]);
            }
        } else {
            m_st64(m, sp + 0xe0u, str_vt);
            m_st64(m, sp + 0xe8u, name_va);
            m_st32(m, sp + 0x00u, 0u);
            m_st8(m,  sp + 0x08u, 1u);
            c->x[0] = (uint64_t)pool_va;
            c->x[1] = (uint64_t)x19;
            c->x[2] = (uint64_t)(sp + 0xe0u);
            c->x[3] = 0x1aull;
            c->x[4] = (uint64_t)w_al;
            c->x[5] = (uint64_t)h_al;
            c->x[6] = (i == 0u) ? 5ull : 1ull;
            c->x[7] = 0ull;
            t49_call(c, 0x02a48800ull, 0x02a69dc8ull);
            m_st64(m, base_i + 0x3e8u, c->x[0]);

            if (m_ld8(m, base_i + 0x5c6u) != 0u) {
                t49_atomic_fetch_or32(c, base_i + 0x5c0u, 1u);
                m_st8(m, base_i + 0x5c6u, 0u);
            }
            m_st64(m, base_i + 0x4c8u, 0ull);
            m_st32(m, base_i + 0x4d0u, 0u);
            t49_atomic_fetch_or32(c, base_i + 0x4e4u, 8u);
        }

        uint32_t rt_i = base_i + 0x4f0u;
        c->x[0] = (uint64_t)rt_i;
        c->x[1] = m_ld64(m, base_i + 0x3e8u);
        c->x[2] = (uint64_t)m_ld8(m, base_i + 0x5c6u);
        c->x[3] = (uint64_t)m_ld16(m, base_i + 0x5c4u);
        t49_call_weak(c, hle_game_01667160, 0x01667160ull, 0x02a69e40ull);

        c->x[0] = (uint64_t)(base_i + 0x410u);
        c->x[1] = (uint64_t)(base_i + 0x4f8u);
        t49_call(c, 0x029d9c00ull, 0x02a69e4cull);

        m_st64(m, x25 + 0x3a0u + (i << 3), (uint64_t)rt_i);
    }

    // Direct call to our own hle_game_02a6a8a0 (CoC pass)
    c->x[0] = (uint64_t)x20;
    c->x[1] = (uint64_t)x19;
    c->x[2] = (uint64_t)w21;
    c->x[3] = (uint64_t)flag_1c;
    t49_call_self(c, hle_game_02a6a8a0, 0x02a6a8a0ull, 0x02a69e80ull);

    m_st64(m, x25 + 0x3a8u, 0ull);
    if (reduce_tex != 0ull) {
        c->x[0] = (uint64_t)pool_va;
        c->x[1] = reduce_tex;
        t49_call(c, 0x02a488b0ull, 0x02a69e94ull);
    }

    uint32_t rb27 = x25 + 0x380u;
    uint16_t f7e0 = m_ld16(m, x20 + 0x7e0u);
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q2 + Wave Q5 C1: Trim bottom Bloom mip tiers in real agl::pfx::Bloom::draw (0x02a697f0,
    // verified via .rodata 'reduce'/'detect0'/'detect1'/'blur'; 0x029fa3d0 is DepthOfField::drawBlur).
    //   - Wave Q5 default (gate_bloom_tail=1): clamps downscale/blur chain to 128x72 (lv=0 ONLY),
    //     skipping lv=1 (64x36) + lv=2 (32x18) + lv=3 (16x9) and renormalizing weights cleanly so
    //     bloom intensity stays identical while saving 3 more RenderPasses + temp blur RT alloc!
    //   - Rollback (gate_bloom_tail=0): keeps Wave Q2 128x72 + 64x36 (blur_lv_end=2).
    const bool trim_bloom_micro = ((f7e0 & 8u) == 0u);
    const bool trim_bloom_tail  = trim_bloom_micro && acnh_perf_should_trim_bloom_tail();
    const uint32_t blur_lv_end  = trim_bloom_tail ? 1u : (trim_bloom_micro ? 2u : 4u);
#else
    const bool trim_bloom_micro = false;
    const bool trim_bloom_tail  = false;
    const uint32_t blur_lv_end  = 4u;
#endif
    if ((f7e0 & 8u) == 0u) {
        static const uint64_t k_blur_lr[4] = {
            0x02a69ebcull, 0x02a69ed4ull, 0x02a69eecull, 0x02a69f04ull
        };
        for (uint32_t lv = 0u; lv < blur_lv_end; lv++) {
            t49_v_setf32_zero_hi(c, 0, 1.0f);
            c->x[0] = (uint64_t)x20;
            c->x[1] = (uint64_t)x19;
            c->x[2] = (uint64_t)w21;
            c->x[3] = (uint64_t)lv;
            t49_call_weak(c, hle_game_02a6b420, 0x02a6b420ull, k_blur_lr[lv]);
        }
        f7e0 = m_ld16(m, x20 + 0x7e0u);
    }

    if ((f7e0 & 0x10u) == 0u) {
        for (uint32_t k = 0u; k < 4u; k++) {
            m_st64(m, sp + 0xe0u + (k << 4), 0ull);
            m_st64(m, sp + 0xe8u + (k << 4), 0x3f80000000000000ull);
        }
        uint32_t mode418 = m_ld32(m, x20 + 0x418u);
        if (mode418 == 0u) {
            m_st64(m, sp + 0xe0u, m_ld64(m, x22 + 0x348u));
            m_st64(m, sp + 0xe8u, m_ld64(m, x22 + 0x350u));
            m_st64(m, sp + 0xf0u, m_ld64(m, x22 + 0x370u));
            m_st64(m, sp + 0xf8u, m_ld64(m, x22 + 0x378u));
            m_st64(m, sp + 0x100u, m_ld64(m, x22 + 0x398u));
            m_st64(m, sp + 0x108u, m_ld64(m, x22 + 0x3a0u));
            m_st64(m, sp + 0x110u, m_ld64(m, x22 + 0x3c0u));
            m_st64(m, sp + 0x118u, m_ld64(m, x22 + 0x3c8u));
            if (trim_bloom_tail) {
                // Fold 64x36 tier weight w[1] (sp+0xf0) into w[0] (sp+0xe0) so single-tier 128x72
                // conserves exact bloom energy: w0_eff.rgb * w0_eff.a == w0.rgb * w0.a + w1.rgb * w1.a.
                float a0    = m_ldf32(m, sp + 0xecu);
                float a1    = m_ldf32(m, sp + 0xfcu);
                float a_sum = a0 + a1;
                if (isfinite(a_sum) && a_sum > 1e-6f) {
                    float inv_a = 1.0f / a_sum;
                    for (uint32_t ch = 0u; ch < 3u; ch++) {
                        float c0 = m_ldf32(m, sp + 0xe0u + (ch << 2));
                        float c1 = m_ldf32(m, sp + 0xf0u + (ch << 2));
                        m_stf32(m, sp + 0xe0u + (ch << 2), (c0 * a0 + c1 * a1) * inv_a);
                    }
                    m_stf32(m, sp + 0xecu, a_sum);
                }
            }
        } else if (mode418 == 1u) {
            float s0   = m_ldf32(m, x22 + 0xa0u);
            float thr  = m_ldf32(m, 0x039d5d4cu); // 1/3f
            float s1_m = s0 * 3.0f;
            float s0_a = s1_m + (-1.0f);
            int   lt   = (s0 < thr);
            float w1   = lt ? s1_m : 1.0f;
            float w0   = lt ? 0.0f : s0_a;
            float sum  = trim_bloom_tail ? 1.0f : (trim_bloom_micro ? (w1 + 1.0f) : (((w1 + 1.0f) + w0) + 0.0f));
            float inv  = 1.0f / sum;
            m_st64(m, sp + 0xe0u,  0x3f8000003f800000ull);
            m_st32(m, sp + 0xe8u,  0x3f800000u);
            m_stf32(m, sp + 0xecu, inv);
            m_st64(m, sp + 0xf0u,  0x3f8000003f800000ull);
            m_st32(m, sp + 0xf8u,  0x3f800000u);
            m_stf32(m, sp + 0xfcu, inv * w1);
            m_st64(m, sp + 0x100u, 0x3f8000003f800000ull);
            m_st32(m, sp + 0x108u, 0x3f800000u);
            m_stf32(m, sp + 0x10cu, inv * w0);
            m_st64(m, sp + 0x110u, 0x3f8000003f800000ull);
            m_st32(m, sp + 0x118u, 0x3f800000u);
            m_stf32(m, sp + 0x11cu, inv * 0.0f);
        }

        uint32_t rt0 = x25 + 0x4f0u;
        const uint32_t up_lv_start = trim_bloom_micro ? 1u : 3u;
        for (uint32_t lv = up_lv_start; lv >= 1u; lv--) {
            uint32_t tex0 = m_ldp32(m, x25 + 0x3e8u);
            uint32_t tw   = (uint32_t)m_ld16(m, tex0 + 0x30u);
            if (tw <= 1u) tw = 1u;
            float    fw   = (float)(tw >> lv);
            uint32_t d0   = t49_tex_get_depth(m, tex0);
            uint32_t th   = (uint32_t)m_ld16(m, tex0 + 0x32u);
            uint32_t hm   = ((int32_t)d0 > (int32_t)th) ? d0 : th;
            float    fh   = (float)(hm >> lv);

            if ((m_ld8(m, x20 + 0x7e0u) & 0x40u) == 0u) {
                c->x[0] = (uint64_t)rt0;
                c->x[1] = m_ld64(m, x25 + 0x3e8u + (lv << 3));
                c->x[2] = (uint64_t)m_ld8(m, x25 + 0x5c6u);
                c->x[3] = (uint64_t)m_ld16(m, x25 + 0x5c4u);
                t49_call_weak(c, hle_game_01667160, 0x01667160ull, 0x02a6a11cull);

                // When trim_bloom_tail skips detect0[2] (64x36), bind freshly-rendered finite detect0[0]
                // with a3={0,0,0,0} so 0x02a6b9d0 never samples uninitialized RT memory (avoids 0*NaN=NaN!).
                c->x[0] = (uint64_t)(x25 + 0x410u);
                c->x[1] = trim_bloom_tail ? m_ld64(m, x25 + 0x3e8u)
                                          : m_ld64(m, x25 + 0x3f0u + (lv << 3));
                t49_call(c, 0x029d9c00ull, 0x02a6a128ull);
            } else {
                if ((uint32_t)m_ld8(m, x25 + 0x5c6u) != lv) {
                    t49_atomic_fetch_or32(c, x25 + 0x5c0u, 1u);
                    m_st8(m, x25 + 0x5c6u, (uint8_t)lv);
                }
                float f_lod = trim_bloom_tail ? 0.0f : ((float)(int32_t)lv + 1.0f);
                m_stf32(m, x25 + 0x4c8u, f_lod);
                m_stf32(m, x25 + 0x4ccu, f_lod);
                m_st32(m,  x25 + 0x4d0u, 0u);
                t49_atomic_fetch_or32(c, x25 + 0x4e4u, 8u);
            }

            m_stf32(m, x25 + 0x388u, fw);
            m_stf32(m, x25 + 0x38cu, fh);
            m_st64(m,  x25 + 0x390u, 0ull);
            m_stf32(m, x25 + 0x398u, fw);
            m_stf32(m, x25 + 0x39cu, fh);

            uint64_t vfn38 = m_ld64(m, m_ldp32(m, rb27) + 0x38u);
            c->x[0] = (uint64_t)rb27;
            c->x[1] = (uint64_t)x19;
            t49_call(c, vfn38, 0x02a6a198ull);

            t49_viewport_from_fb(m, sp + 0xb8u, rb27);
            c->x[0] = (uint64_t)(sp + 0xb8u);
            c->x[1] = (uint64_t)x19;
            c->x[2] = (uint64_t)rb27;
            t49_call_weak(c, hle_game_029a9960, 0x029a9960ull, 0x02a6a1b4ull);

            uint32_t prev = lv - 1u;
            uint32_t a4   = sp + 0xe0u + (prev << 4);
            int do_call   = 1;
            uint32_t a3   = 0u;
            if (prev == 0u) {
                if ((m_ld8(m, x20 + 0x7e0u) & 0x20u) != 0u) {
                    do_call = 0;
                } else {
                    uint32_t c_src = x22 + 0x78u;
                    // Inlined 0x029a6070(c_src, a4)
                    m_stf32(m, sp + 0xa8u, m_ldf32(m, c_src + 0u)  * m_ldf32(m, a4 + 0u));
                    m_stf32(m, sp + 0xacu, m_ldf32(m, c_src + 4u)  * m_ldf32(m, a4 + 4u));
                    m_stf32(m, sp + 0xb0u, m_ldf32(m, c_src + 8u)  * m_ldf32(m, a4 + 8u));
                    m_stf32(m, sp + 0xb4u, m_ldf32(m, c_src + 12u) * m_ldf32(m, a4 + 12u));
                    if (trim_bloom_tail) {
                        // lv=1 (64x36) blur was skipped and its weight was folded into w[0] (a4);
                        // pass a3={0,0,0,0} with finite detect0[0] sampler so detect0[1] receives exact a4 tint!
                        m_st64(m, sp + 0x100u, 0ull);
                        m_st64(m, sp + 0x108u, 0ull);
                        a3 = sp + 0x100u;
                    } else if (trim_bloom_micro) {
                        // Since lv=2 upsample was skipped, detect0[2] (64x36) was not pre-multiplied
                        // by w[1] (sp+0xf0); fold w[1] into a3 = c_src * w[1] in unused slot sp+0x100.
                        uint32_t w1_va = sp + 0xf0u;
                        m_stf32(m, sp + 0x100u, m_ldf32(m, c_src + 0u)  * m_ldf32(m, w1_va + 0u));
                        m_stf32(m, sp + 0x104u, m_ldf32(m, c_src + 4u)  * m_ldf32(m, w1_va + 4u));
                        m_stf32(m, sp + 0x108u, m_ldf32(m, c_src + 8u)  * m_ldf32(m, w1_va + 8u));
                        m_stf32(m, sp + 0x10cu, m_ldf32(m, c_src + 12u) * m_ldf32(m, w1_va + 12u));
                        a3 = sp + 0x100u;
                    } else {
                        a3 = c_src;
                    }
                    a4 = sp + 0xa8u;
                }
            } else {
                if (m_ld8(m, x20 + 0x520u) != 0u) {
                    a3 = sp + 0xe0u + (lv << 4);
                } else if (lv == 2u) {
                    m_st64(m, sp + 0xa8u, 0x3f8000003f800000ull);
                    m_st64(m, sp + 0xb0u, 0x3f8000003f800000ull);
                    a3 = sp + 0xa8u;
                } else if (lv == 3u) {
                    a3 = sp + 0x110u;
                } else {
                    do_call = 0;
                }
            }

            if (do_call) {
                c->x[1] = (uint64_t)x19;
                c->x[2] = (uint64_t)(x25 + 0x410u);
                c->x[3] = (uint64_t)a3;
                c->x[4] = (uint64_t)a4;
                t49_call(c, 0x02a6b9d0ull, 0x02a6a234ull);
            }

            c->x[0] = (uint64_t)rt0;
            c->x[1] = (uint64_t)x19;
            t49_call(c, 0x029d1360ull, 0x02a6a240ull);
        }
        f7e0 = m_ld16(m, x20 + 0x7e0u);
    }

    // Rebind base mips for final blur pass
    if ((f7e0 & 0x40u) == 0u) {
        c->x[0] = (uint64_t)(x25 + 0x410u);
        c->x[1] = m_ld64(m, x25 + 0x3e8u);
        t49_call(c, 0x029d9c00ull, 0x02a69f1cull);

        c->x[0] = (uint64_t)(x25 + 0x4f0u);
        c->x[1] = m_ld64(m, x25 + 0x3e8u);
        c->x[2] = (uint64_t)m_ld8(m, x25 + 0x5c6u);
        c->x[3] = (uint64_t)m_ld16(m, x25 + 0x5c4u);
        t49_call_weak(c, hle_game_01667160, 0x01667160ull, 0x02a69f30ull);
    } else {
        m_st64(m, x25 + 0x4c8u, 0ull);
        m_st32(m, x25 + 0x4d0u, 0u);
        t49_atomic_fetch_or32(c, x25 + 0x4e4u, 8u);
        if (m_ld8(m, x25 + 0x5c6u) != 0u) {
            t49_atomic_fetch_or32(c, x25 + 0x5c0u, 1u);
            m_st8(m, x25 + 0x5c6u, 0u);
        }
    }

    if ((m_ld8(m, x20 + 0x7e0u) & 0x40u) == 0u) {
        c->x[0] = (uint64_t)(x25 + 0x610u);
        c->x[1] = m_ld64(m, x25 + 0x5e8u);
        t49_call(c, 0x029d9c00ull, 0x02a6a2a4ull);

        c->x[0] = (uint64_t)(x25 + 0x6f0u);
        c->x[1] = m_ld64(m, x25 + 0x5e8u);
        c->x[2] = (uint64_t)m_ld8(m, x25 + 0x7c6u);
        c->x[3] = (uint64_t)m_ld16(m, x25 + 0x7c4u);
        t49_call_weak(c, hle_game_01667160, 0x01667160ull, 0x02a6a2b8ull);
    } else {
        m_st64(m, x25 + 0x6c8u, 0ull);
        m_st32(m, x25 + 0x6d0u, 0u);
        t49_atomic_fetch_or32(c, x25 + 0x6e4u, 8u);
        if (m_ld8(m, x25 + 0x7c6u) != 0u) {
            t49_atomic_fetch_or32(c, x25 + 0x7c0u, 1u);
            m_st8(m, x25 + 0x7c6u, 0u);
        }
    }

    c->x[0] = (uint64_t)x20;
    c->x[1] = (uint64_t)x19;
    c->x[2] = (uint64_t)w21;
    t49_call(c, 0x02a6bb50ull, 0x02a6a2c8ull);

    c->x[0] = (uint64_t)(x25 + 0x5e8u);
    c->x[1] = (uint64_t)pool_va;
    t49_call(c, 0x02a6c130ull, 0x02a6a2d4ull);

    if ((m_ld8(m, x20 + 0x7e0u) & 0x40u) == 0u) {
        c->x[0] = (uint64_t)x25;
        c->x[1] = m_ld64(m, x25 + 0x3f0u);
        t49_call(c, 0x029d9c00ull, 0x02a6a2e8ull);
    } else {
        c->x[0] = (uint64_t)x25;
        c->x[1] = m_ld64(m, x25 + 0x3e8u);
        t49_call(c, 0x029d9c00ull, 0x02a6a300ull);
        m_st64(m, x25 + 0xb8u, 0x3f8000003f800000ull);
        m_st32(m, x25 + 0xc0u, 0u);
        t49_atomic_fetch_or32(c, x25 + 0xd4u, 8u);
    }

    // Optional copy into external target [x25 + 0x7e8]
    uint64_t ext_tex = m_ld64(m, x25 + 0x7e8u);
    if (ext_tex != 0ull) {
        uint32_t et  = (uint32_t)ext_tex;
        uint32_t tw  = (uint32_t)m_ld16(m, et + 0x30u);
        if (tw <= 1u) tw = 1u;
        float    fw  = (float)tw;
        uint32_t d0  = t49_tex_get_depth(m, et);
        uint32_t th  = (uint32_t)m_ld16(m, et + 0x32u);
        float    fh  = (float)(((int32_t)d0 > (int32_t)th) ? d0 : th);

        uint32_t rt0 = x25 + 0x4f0u;
        c->x[0] = (uint64_t)rt0;
        c->x[1] = m_ld64(m, x25 + 0x7e8u);
        c->x[2] = (uint64_t)m_ld8(m, x25 + 0x5c6u);
        c->x[3] = (uint64_t)m_ld16(m, x25 + 0x5c4u);
        t49_call_weak(c, hle_game_01667160, 0x01667160ull, 0x02a6a36cull);

        m_st64(m,  x25 + 0x3a0u, (uint64_t)rt0);
        m_stf32(m, x25 + 0x388u, fw);
        m_stf32(m, x25 + 0x38cu, fh);
        m_st64(m,  x25 + 0x390u, 0ull);
        m_stf32(m, x25 + 0x398u, fw);
        m_stf32(m, x25 + 0x39cu, fh);

        uint64_t vfn38 = m_ld64(m, m_ldp32(m, rb27) + 0x38u);
        c->x[0] = (uint64_t)rb27;
        c->x[1] = (uint64_t)x19;
        t49_call(c, vfn38, 0x02a6a390ull);

        t49_viewport_from_fb(m, sp + 0xb8u, rb27);
        c->x[0] = (uint64_t)(sp + 0xb8u);
        c->x[1] = (uint64_t)x19;
        c->x[2] = (uint64_t)rb27;
        t49_call_weak(c, hle_game_029a9960, 0x029a9960ull, 0x02a6a3acull);

        t49_gfx_ctx_init(m, sp + 0xe0u);
        m_st16(m, sp + 0xe0u, 0u);
        m_st32(m, sp + 0xe4u, m_ld32(m, sp + 0xe4u) | 1u);
        m_st32(m, sp + 0x108u, 0x02020202u);
        c->x[0] = (uint64_t)(sp + 0xe0u);
        c->x[1] = (uint64_t)x19;
        t49_call_weak(c, hle_game_029a6380, 0x029a6380ull, 0x02a6a3d8ull);

        uint32_t sh_p = m_ldp32(m, m_ldp32(m, m_ldp32(m, m_ldp32(m, m_ldp32(m, 0x042e8c28u)) + 0x10u) + 0x200u) + 8u);
        uint32_t prog = m_ldp32(m, sh_p + 0x28u);
        c->x[0] = (uint64_t)prog;
        c->x[1] = (uint64_t)x19;
        t49_call(c, 0x029d4d90ull, 0x02a6a400ull);

        t49_dof_draw_quad_02a6a770(c, x19, prog, x25);

        c->x[0] = (uint64_t)x25;
        c->x[1] = m_ld64(m, x25 + 0x7e8u);
        t49_call(c, 0x029d9c00ull, 0x02a6a41cull);

        m_st64(m, x25 + 0xb8u, 0ull);
        m_st32(m, x25 + 0xc0u, 0u);
        t49_atomic_fetch_or32(c, x25 + 0xd4u, 8u);
    }

    // Restore original framebuffer & viewport
    {
        uint32_t fb_orig = m_ldp32(m, x24);
        uint64_t vfn38   = m_ld64(m, m_ldp32(m, fb_orig) + 0x38u);
        c->x[0] = (uint64_t)fb_orig;
        c->x[1] = (uint64_t)x19;
        t49_call(c, vfn38, 0x02a6a44cull);

        c->x[0] = m_ld64(m, x24 + 8u);
        c->x[1] = (uint64_t)x19;
        c->x[2] = m_ld64(m, x24 + 0u);
        t49_call_weak(c, hle_game_029a9960, 0x029a9960ull, 0x02a6a458ull);
    }

    // Composite DoF onto main framebuffer
    if ((w27 & 1u) == 0u && (m_ld8(m, x20 + 0x7e0u) & 1u) == 0u) {
        uint32_t sh_p = m_ldp32(m, m_ldp32(m, m_ldp32(m, m_ldp32(m, m_ldp32(m, 0x042e8c28u)) + 0x10u) + 0x200u) + 8u);
        uint32_t prog = m_ldp32(m, sh_p + 0x28u);

        t49_gfx_ctx_init(m, sp + 0xe0u);
        uint32_t w10_fc = (m_ld32(m, sp + 0xfcu) & 0xfffffff0u) | 7u;
        uint32_t w9_e4  = m_ld32(m, sp + 0xe4u);
        uint32_t w8_e4  = w9_e4 & 0xfffffffeu;
        m_st16(m, sp + 0xe0u, 0u);
        m_st32(m, sp + 0xe4u, w8_e4);
        m_st32(m, sp + 0xfcu, w10_fc);

        if ((m_ld8(m, x20 + 0x7e0u) & 4u) == 0u) {
            uint32_t bmode = m_ld32(m, x22 + 0x408u);
            if (bmode == 2u) {
                m_st32(m, sp + 0x108u, 0x02020a0au);
                m_st32(m, sp + 0xe4u,  w9_e4 | 1u);
            } else if (bmode == 1u) {
                m_st32(m, sp + 0x108u, 0x02020202u);
                m_st32(m, sp + 0xe4u,  w9_e4 | 1u);
            } else if (bmode == 0u) {
                m_st32(m, sp + 0xe4u,  w8_e4);
            }
        } else {
            m_st32(m, sp + 0xe4u, w8_e4);
        }

        c->x[0] = (uint64_t)(sp + 0xe0u);
        c->x[1] = (uint64_t)x19;
        t49_call_weak(c, hle_game_029a6380, 0x029a6380ull, 0x02a6a500ull);

        c->x[0] = (uint64_t)prog;
        c->x[1] = (uint64_t)x19;
        t49_call(c, 0x029d4d90ull, 0x02a6a50cull);

        t49_dof_draw_quad_02a6a770(c, x19, prog, x25);
    }

    // Optional debug overlays
    if ((m_ld16(m, x20 + 0x5acu) & 0x10u) != 0u) {
        t49_dof_debug_overlay(c, sp, x20, x19, w21, x24, 0x168u, 0x188u, 0x1a8u, 0x02a6a5bcull);
    }
    if ((m_ld16(m, x20 + 0x5acu) & 0x20u) != 0u) {
        t49_dof_debug_overlay(c, sp, x20, x19, w21, x24, 0x208u, 0x228u, 0x248u, 0x02a6a64cull);
    }
    if ((m_ld16(m, x20 + 0x5acu) & 0x40u) != 0u) {
        t49_dof_debug_overlay(c, sp, x20, x19, w21, x24, 0x2a8u, 0x2c8u, 0x2e8u, 0x02a6a6d8ull);
    }

    c->x[0] = (uint64_t)(x25 + 0x3e8u);
    c->x[1] = (uint64_t)x19;
    c->x[2] = (uint64_t)w21;
    c->x[3] = (uint64_t)(x20 + 0x7e8u);
    t49_call(c, 0x02a6c1c0ull, 0x02a6a6ecull);

    if ((w27 & 1u) == 0u) {
        uint32_t c5c = m_ld32(m, x20 + 0x5c0u);
        uint32_t a5c = m_ldp32(m, x20 + 0x5c8u);
        uint32_t ent = (c5c > w21)
                     ? (uint32_t)((int64_t)a5c + (int64_t)(int32_t)w21 * 0x838ll)
                     : a5c;
        uint32_t p_va = ent + 0x808u;
        c->x[0] = (uint64_t)(ent + 0x3e8u);
        c->x[1] = (uint64_t)p_va;
        t49_call(c, 0x02a6c130ull, 0x02a6a718ull);

        c->x[0] = (uint64_t)(ent + 0x5e8u);
        c->x[1] = (uint64_t)p_va;
        t49_call(c, 0x02a6c130ull, 0x02a6a724ull);
    }

    c->x[0] = (uint64_t)pool_va;
    t49_call(c, 0x02a48630ull, 0x02a6a72cull);

    c->sp = saved_sp;
}

// 11. 0x02a28bd0 (128i): agl::RenderDisplay::executeDisplayLists
ACNH_HOT void hle_game_02a28bd0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint32_t w2  = (uint32_t)c->x[2];

    if ((w2 & 1u) != 0u) {
        t49_atomic_store32(c, x19 + 0xc48u, 0u);
        int32_t cnt = (int32_t)m_ld32(m, x19 + 0xc28u);
        if (cnt != 0) {
            uint32_t ptr = m_ldp32(m, x19 + 0xc30u);
            uint32_t end = ptr + (uint32_t)((int64_t)cnt << 3);
            while (ptr != end) {
                uint32_t dl = m_ldp32(m, ptr);
                if ((m_ld8(m, dl + 0x258u) & 1u) != 0u) {
                    int32_t  idx   = (int32_t)m_ld32(m, x19 + 0xc48u);
                    uint32_t arr40 = m_ldp32(m, x19 + 0xc40u);
                    uint32_t cap38 = m_ld32(m, x19 + 0xc38u);
                    uint32_t dst   = (cap38 > (uint32_t)idx)
                                   ? (uint32_t)((int64_t)arr40 + (int64_t)idx * 0x398ll)
                                   : arr40;
                    c->x[0] = (uint64_t)dl;
                    c->x[1] = (uint64_t)dst;
                    t49_call(c, 0x02a29350ull, 0x02a28c44ull);

                    uint32_t old = t49_atomic_fetch_add32(c, x19 + 0xc48u, 1u);
                    uint32_t out_arr = m_ldp32(m, x19 + 0xc50u);
                    m_st64(m, (uint32_t)((int64_t)out_arr + ((int64_t)(int32_t)old << 3)), (uint64_t)dst);
                }
                ptr += 8u;
            }
        }
    }

    uint8_t  flg  = m_ld8(m, m_ldp32(m, x19 + 0x6d8u) + 0x112u);
    uint32_t list = m_ldp32(m, x19 + 0xc50u);
    int32_t  cnt  = (int32_t)m_ld32(m, x19 + 0xc48u);

    if (cnt != 0) {
        uint64_t rem = (uint64_t)(int64_t)cnt << 3;
        if ((flg & 4u) == 0u) {
            do {
                uint64_t dl_obj = m_ld64(m, list);
                c->x[0] = m_ld64(m, x20 + 0xc0u);
                c->x[1] = 1ull;
                c->x[2] = dl_obj + 0x250ull;
                T49_CALL_NVN(c, 0x042e71c8u, nvnCommandBufferCallCommands, 0x02a28cb0ull);

                if ((m_ld8(m, x19 + 0x711u) & 0x20u) != 0u) {
                    c->x[0] = m_ld64(m, m_ldp32(m, 0x0430dda0u));
                    c->x[1] = (uint64_t)x20;
                    t49_call(c, 0x029ca150ull, 0x02a28cc4ull);
                }
                list += 8u;
                rem  -= 8ull;
            } while (rem != 0ull);
        } else {
            do {
                c->x[0] = m_ld64(m, list);
                c->x[1] = (uint64_t)x20;
                t49_call(c, 0x029ce0f0ull, 0x02a28cf0ull);

                if ((m_ld8(m, x19 + 0x711u) & 0x20u) != 0u) {
                    c->x[0] = m_ld64(m, m_ldp32(m, 0x0430dda0u));
                    c->x[1] = (uint64_t)x20;
                    t49_call(c, 0x029ca150ull, 0x02a28d04ull);
                }
                list += 8u;
                rem  -= 8ull;
            } while (rem != 0ull);
        }
    }

    if ((m_ld8(m, x19 + 0x711u) & 0x40u) != 0u) {
        c->x[0] = m_ld64(m, m_ldp32(m, 0x0430dda0u));
        c->x[1] = (uint64_t)x20;
        t49_call(c, 0x029ca150ull, 0x02a28d2cull);
    }

    m_st64(m, x19 + 0x758u, 0ull);
    uint32_t arr = m_ldp32(m, x19 + 0xc50u);
    int32_t  n   = (int32_t)m_ld32(m, x19 + 0xc48u);
    if (n != 0) {
        uint64_t count = ((((uint64_t)(int64_t)n << 3) - 8ull) >> 3) + 1ull;
        uint64_t total = 0ull;
        for (uint64_t i = 0ull; i < count; i++) {
            uint32_t dl = m_ldp32(m, arr + (uint32_t)(i << 3));
            total += (uint64_t)m_ld32(m, dl + 0x24u);
        }
        m_st64(m, x19 + 0x758u, total);
        if (m_ld64(m, x19 + 0x760u) < total) {
            m_st64(m, x19 + 0x760u, total);
        }
    }
}

// 12. 0x02afa160 (23i): gsys::ModelScene::sortAndDispatchStage2
//     100% direct-call chain: hle_game_02a09530 -> hle_game_029b6380 -> hle_game_02af9410.
ACNH_HOT void hle_game_02afa160(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint64_t x19 = c->x[1];

    if ((m_ld8(m, x20 + 0xf4u) & 0x10u) != 0u) {
        c->x[0] = (uint64_t)(x20 + 0x130u);
        c->x[1] = 0x02afa1c0ull;
        t49_call_weak(c, hle_game_02a09530, 0x02a09530ull, 0x02afa18cull);
    }

    c->x[0] = (uint64_t)(x20 + 8u);
    t49_call_weak(c, hle_game_029b6380, 0x029b6380ull, 0x02afa194ull);

    m_st32(m, x20 + 0xd0u, 0u);
    c->x[0] = (uint64_t)x20;
    c->x[1] = x19;
    c->x[2] = (uint64_t)m_ld8(m, x20 + 0x146u);
    c->x[3] = 1ull;
    c->x[4] = (uint64_t)m_ld32(m, x20 + 0x130u);
    c->x[5] = (uint64_t)m_ld16(m, x20 + 0xeau);
    t49_tail_weak(c, hle_game_02af9410, 0x02af9410ull);
}

// 13. 0x02a08b00 (29i): agl::RenderBuffer::allocFBWrapper (direct-calls hle_game_02a08370)
ACNH_HOT void hle_game_02a08b00(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x0 = c->x[0];
    uint64_t x1 = c->x[1];
    uint64_t x2 = c->x[2];
    uint32_t w3 = (uint32_t)c->x[3];
    uint32_t w4 = (uint32_t)c->x[4];
    uint32_t w5 = (uint32_t)c->x[5];
    uint32_t w6 = (uint32_t)c->x[6];
    uint64_t x7 = c->x[7];

    uint64_t saved_sp = c->sp;
    uint32_t orig_sp  = (uint32_t)saved_sp;
    uint32_t w10      = m_ld32(m, orig_sp + 0x00u);
    uint8_t  b11      = m_ld8(m,  orig_sp + 0x10u) & 1u;

    uint32_t sp = orig_sp - 0x50u;
    c->sp = (uint64_t)sp;

    m_st32(m, sp + 0x00u, 1u);
    m_st32(m, sp + 0x08u, w6);
    m_st32(m, sp + 0x10u, 1u);
    m_st64(m, sp + 0x18u, x7);
    m_st8(m,  sp + 0x20u, 0u);
    m_st32(m, sp + 0x28u, w10);
    m_st8(m,  sp + 0x30u, 0u);
    m_st8(m,  sp + 0x38u, b11);

    c->x[0] = x0;
    c->x[1] = x1;
    c->x[2] = x0 + 0x7c0ull;
    c->x[3] = x2;
    c->x[4] = (uint64_t)w3;
    c->x[5] = (w6 != 0u) ? 5ull : 1ull;
    c->x[6] = (uint64_t)w4;
    c->x[7] = (uint64_t)w5;
    t49_call(c, 0x02a08370ull, 0x02a08b68ull);

    c->sp = saved_sp;
}

// 14. 0x029d7540 (69i): agl::TextureData::initialize (inlines 2x 0x029c3a40)
ACNH_HOT void hle_game_029d7540(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w27 = (uint32_t)c->x[1];
    uint32_t w26 = (uint32_t)c->x[2];
    uint32_t w25 = (uint32_t)c->x[3];
    uint32_t w24 = (uint32_t)c->x[4];
    uint32_t w23 = (uint32_t)c->x[5];
    uint32_t w20 = (uint32_t)c->x[6];
    uint32_t w22 = (uint32_t)c->x[7];

    uint64_t saved_sp = c->sp;
    uint32_t orig_sp  = (uint32_t)saved_sp;
    uint32_t w28      = m_ld32(m, orig_sp + 0x00u);
    uint32_t flag_b   = (uint32_t)m_ld8(m, orig_sp + 0x08u);

    uint32_t sp = orig_sp - 0x70u;
    c->sp = (uint64_t)sp;

    t49_clear_gpu_addr(m, x19);
    t49_clear_gpu_addr(m, x19 + 0x18u);

    uint32_t x21 = x19 + 0x30u;
    m_st16(m, x19 + 0x98u, (uint16_t)w26);

    c->x[0] = (uint64_t)x21;
    c->x[1] = (uint64_t)w27;
    c->x[2] = (uint64_t)w26;
    c->x[3] = (uint64_t)w20;
    c->x[4] = (uint64_t)w22;
    c->x[5] = (uint64_t)w28;
    t49_call(c, 0x029c83b0ull, 0x029d75bcull);

    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)w25;
    c->x[2] = (uint64_t)w24;
    c->x[3] = (uint64_t)w23;
    t49_call(c, 0x029d7660ull, 0x029d75d0ull);

    uint32_t fmt3a = (uint32_t)m_ld16(m, x19 + 0x3au);
    uint8_t  mip;
    if ((uint32_t)(fmt3a - 5u) < 2u) {
        mip = 1u;
    } else {
        int32_t max_m = (int32_t)(uint32_t)m_ld8(m, x19 + 0x9au);
        int32_t req_m = (int32_t)w20;
        int32_t sel   = (max_m < req_m) ? max_m : req_m;
        mip = (req_m >= 1) ? (uint8_t)sel : 1u;
    }
    m_st8(m, x19 + 0x39u, mip);

    c->sp = saved_sp;
    if ((flag_b & 1u) != 0u) {
        c->x[0] = (uint64_t)x21;
        t49_tailcall(c, 0x029c8580ull);
    }
}

// 15. 0x016636f0 (77i): agl::RenderTargetColor::applyTextureData
ACNH_HOT void hle_game_016636f0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x22 = (uint32_t)c->x[1];
    uint32_t w20 = (uint32_t)c->x[2];
    uint32_t w21 = (uint32_t)c->x[3];

    // Exact 79-byte copy [x22+0x00..0x4e] -> [x19+0x08..0x56] (leaves x19+0x57 untouched)
    m_copy_raw16(m, x19 + 0x08u, x22 + 0x00u);
    m_copy_raw16(m, x19 + 0x18u, x22 + 0x10u);
    m_copy_raw16(m, x19 + 0x28u, x22 + 0x20u);
    uint64_t t0 = m_ld64(m, x22 + 0x30u);
    uint64_t t1 = m_ld64(m, x22 + 0x38u);
    uint64_t t2 = m_ld64(m, x22 + 0x40u);
    uint64_t t3 = m_ld64(m, x22 + 0x47u);
    m_st64(m, x19 + 0x4fu, t3);
    m_st64(m, x19 + 0x38u, t0);
    m_st64(m, x19 + 0x40u, t1);
    m_st64(m, x19 + 0x48u, t2);

    uint32_t x23 = x19 + 0x58u;
    uint32_t x24 = x22 + 0x50u;
    c->x[0] = (uint64_t)x23;
    t49_call(c, 0x029cc190ull, 0x01663784ull);

    c->x[0] = (uint64_t)x23;
    c->x[1] = (uint64_t)x24;
    t49_call(c, 0x029cc200ull, 0x01663790ull);

    m_st64(m, x19 + 0x98u, m_ld64(m, x22 + 0x90u));
    m_st32(m, x19 + 0xa0u, m_ld32(m, x22 + 0x98u));

    uint32_t fl_va = x19 + 0xd0u;
    t49_atomic_fetch_or32(c, fl_va, 4u);

    if ((uint32_t)m_ld16(m, x19 + 0xd4u) != w21) {
        t49_atomic_fetch_or32(c, fl_va, 2u);
        m_st16(m, x19 + 0xd4u, (uint16_t)w21);
    }
    if ((uint32_t)m_ld8(m, x19 + 0xd6u) != w20) {
        t49_atomic_fetch_or32(c, fl_va, 1u);
        m_st8(m, x19 + 0xd6u, (uint8_t)w20);
    }

    uint64_t vfn10 = m_ld64(m, m_ldp32(m, x19) + 0x10u);
    c->x[0] = (uint64_t)x19;
    t49_tailcall(c, vfn10);
}

// ============================================================================
// Registration table & entrypoints (15 newly registered PCs, ZERO duplicates)
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t49_table[] = {
    // Group 1 — Per-Shape Draw Leaves inside hle_game_02adc4e0 (4 PCs)
    { 0x02adcdf0u, hle_game_02adcdf0, "game_02adcdf0_gsys_ModelMat_setRenderState" },
    { 0x02a2cf90u, hle_game_02a2cf90, "game_02a2cf90_agl_UniformBlock_bind" },
    { 0x02ac3670u, hle_game_02ac3670, "game_02ac3670_gsys_ModelShape_bindVtxAndUBO" },
    { 0x02ae76c0u, hle_game_02ae76c0, "game_02ae76c0_gsys_ModelMat_bindUBOs" },

    // Group 2 — Fog UBO & TextureSampler Descriptor-Pool Leaves (3 PCs)
    { 0x02addf10u, hle_game_02addf10, "game_02addf10_ModelSceneEnv_writeFogUBO" },
    { 0x029cc2d0u, hle_game_029cc2d0, "game_029cc2d0_agl_TexSampler_updateDesc" },
    { 0x029cb730u, hle_game_029cb730, "game_029cb730_agl_NVNtex_registerTexture" },

    // Group 3 — Stage-8 Post-FX, DisplayList, Stage-2 Sort & Stage-0 Leaves (8 PCs)
    { 0x029fa3d0u, hle_game_029fa3d0, "game_029fa3d0_agl_fx_Bloom_drawBlur" },
    { 0x02a697f0u, hle_game_02a697f0, "game_02a697f0_agl_fx_DepthOfField_draw" },
    { 0x02a6a8a0u, hle_game_02a6a8a0, "game_02a6a8a0_agl_fx_DepthOfField_drawCoc" },
    { 0x02a28bd0u, hle_game_02a28bd0, "game_02a28bd0_agl_RenderDisplay_execDLs" },
    { 0x02afa160u, hle_game_02afa160, "game_02afa160_gsys_ModelScene_sortStage2" },
    { 0x02a08b00u, hle_game_02a08b00, "game_02a08b00_agl_RenderBuf_allocFBWrap" },
#ifdef GAME_HOT_HLE_STANDALONE
    // In acnh.rpx, loader.c:hle_texdata_init_wrap owns hle_override(0x029d7540) and
    // calls hle_game_029d7540(c) directly after Wii U texture dimension scaling.
    { 0x029d7540u, hle_game_029d7540, "game_029d7540_agl_TextureData_initialize" },
#else
    { 0x02a2ce50u, hle_game_02a2ce50, "gsys::ModelMaterial::bindSamplers" },
#endif
    { 0x016636f0u, hle_game_016636f0, "game_016636f0_agl_RenderTargetColor_applyTex" },
};

const uint32_t g_game_hot_hle_t49_count =
    (uint32_t)(sizeof(g_game_hot_hle_t49_table) /
               sizeof(g_game_hot_hle_t49_table[0]));

const GameHotHleEntry *game_hot_hle_t49_entries(uint32_t *out_count) {
    if (out_count) *out_count = g_game_hot_hle_t49_count;
    return g_game_hot_hle_t49_table;
}

const GameHotHleEntry *game_hot_hle_t49_wave_l_render_leaves_entries(uint32_t *out_count) {
    return game_hot_hle_t49_entries(out_count);
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t49_register(void) {
#define T49_CACHE_NVN(name) \
    s_t49_fn_##name   = nvn_lookup_proc(#name); \
    s_t49_va_##name   = (s_t49_fn_##name != NULL) ? (uint32_t)hle_register(#name, s_t49_fn_##name) : 0u; \
    s_t49_slot_##name = 0u;
    T49_NVN_PROCS(T49_CACHE_NVN)
#undef T49_CACHE_NVN

    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t49_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}

void register_game_hot_hle_t49(void) {
    game_hot_hle_t49_register();
}
#endif
