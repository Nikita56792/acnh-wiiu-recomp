// Native C HLE implementations of Tier-13 (Wave 18) ACNH v1.0.0 Field Ground4,
// Env UBO Uploader, Procedural Model Submit, Field Draw-List Wrapper, and NPC Ground Query.
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// FP contraction is disabled so separate ARM64 fmul+fadd stay 0-ULP bit-exact.
// ZERO lwarx/stwcx. instructions emitted in this TU.
// All callee-saved guest registers (x[19]..x[29], x[30], sp) are strictly preserved across every call.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle_t13_fld.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "game_hot_hle_t12_nvn.h"
#include "nvn.h"
#include "rt.h"
#ifdef __WIIU__
extern int t12_0166d670_draw_3lists(Cpu *c, uint64_t self_u, uint32_t arg,
                                    uint32_t list0, uint32_t list1, uint32_t list2,
                                    uint32_t mat_mgr, uint32_t last_sp);
#else
__attribute__((weak)) int t12_0166d670_draw_3lists(Cpu *c, uint64_t self_u, uint32_t arg,
                                                   uint32_t list0, uint32_t list1, uint32_t list2,
                                                   uint32_t mat_mgr, uint32_t last_sp) {
    (void)c; (void)self_u; (void)arg; (void)list0; (void)list1; (void)list2; (void)mat_mgr; (void)last_sp;
    return 0;
}
#endif
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Common endian-safe, raw-word, and dispatch helpers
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

// Raw host-endian 32-bit word copy (zero endian swaps on Big-Endian PPC32 for opaque LE guest lanes).
ACNH_ALWAYS_INLINE uint32_t m_ldraw32(const uint8_t *m, uint32_t a) {
    return *(const acnh_u32u *)(m + a);
}
ACNH_ALWAYS_INLINE void m_straw32(uint8_t *m, uint32_t a, uint32_t v) {
    *(acnh_u32u *)(m + a) = v;
}

ACNH_ALWAYS_INLINE void m_copy_words(uint8_t *dst, const uint8_t *src, uint32_t n_words) {
    if (n_words == 1u) {
        *(acnh_u32u *)dst = *(const acnh_u32u *)src;
    } else if (n_words == 4u) {
        *(acnh_u32u *)(dst + 0u)  = *(const acnh_u32u *)(src + 0u);
        *(acnh_u32u *)(dst + 4u)  = *(const acnh_u32u *)(src + 4u);
        *(acnh_u32u *)(dst + 8u)  = *(const acnh_u32u *)(src + 8u);
        *(acnh_u32u *)(dst + 12u) = *(const acnh_u32u *)(src + 12u);
    } else if (n_words == 3u) {
        *(acnh_u32u *)(dst + 0u) = *(const acnh_u32u *)(src + 0u);
        *(acnh_u32u *)(dst + 4u) = *(const acnh_u32u *)(src + 4u);
        *(acnh_u32u *)(dst + 8u) = *(const acnh_u32u *)(src + 8u);
    } else if (n_words == 2u) {
        *(acnh_u32u *)(dst + 0u) = *(const acnh_u32u *)(src + 0u);
        *(acnh_u32u *)(dst + 4u) = *(const acnh_u32u *)(src + 4u);
    } else if (n_words != 0u) {
        memcpy(dst, src, (size_t)n_words << 2);
    }
}

// Fast guest call preserving caller's LR (c->x[30]) while setting the exact AArch64 return address.
ACNH_ALWAYS_INLINE void fld_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

ACNH_ALWAYS_INLINE void fld_tailcall(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

// Direct C call into already-HLE'd Tier-12/21/24/39 functions when linked into acnh.rpx;
// falls back to guest_call(c, target) under GAME_HOT_HLE_STANDALONE for Unicorn diff testing.
#ifndef GAME_HOT_HLE_STANDALONE
#define FLD_WEAK_FALLBACK(sym, pc_u64) \
    __attribute__((weak)) void sym(Cpu *c) { \
        c->pc = (pc_u64); \
        rt_dispatch(c); \
    }

FLD_WEAK_FALLBACK(hle_game_029daa30, 0x029daa30ull)
FLD_WEAK_FALLBACK(hle_game_029dab90, 0x029dab90ull)
FLD_WEAK_FALLBACK(hle_game_029c3a70, 0x029c3a70ull)
FLD_WEAK_FALLBACK(hle_game_028fa680, 0x028fa680ull)
FLD_WEAK_FALLBACK(hle_game_02adcdf0, 0x02adcdf0ull)
FLD_WEAK_FALLBACK(hle_game_02a2cf90, 0x02a2cf90ull)
FLD_WEAK_FALLBACK(hle_game_02ac3670, 0x02ac3670ull)
FLD_WEAK_FALLBACK(hle_game_02ae76c0, 0x02ae76c0ull)
FLD_WEAK_FALLBACK(hle_game_02addf10, 0x02addf10ull)
#undef FLD_WEAK_FALLBACK

#define FLD_CALL_HLE(c, direct_fn, target_va, ret_lr) \
    do {                                              \
        uint64_t _saved_lr = (c)->x[30];              \
        (c)->x[30] = (ret_lr);                        \
        direct_fn((c));                               \
        (c)->x[30] = _saved_lr;                       \
    } while (0)

#define FLD_TAILCALL_HLE(c, direct_fn, target_va) \
    do {                                          \
        (void)(target_va);                        \
        direct_fn((c));                           \
    } while (0)

static uint32_t s_va_nvnCommandBufferCallCommands = 0u;
static uint32_t s_va_nvnCommandBufferBindUniformBuffer = 0u;
#ifdef __WIIU__
static uint32_t s_got_042d0780 = 0u;
static uint32_t s_got_042d1b78 = 0u;
#endif

#ifndef __WIIU__
// Weak fallbacks when cmdbuf.c is not linked in standalone host tests; strongly overridden by cmdbuf.c in full runtime.
__attribute__((weak)) NvnCmdBufEx *nvn_resolve_cbx(const uint8_t *mem, uint32_t cmdbuf_va) {
    (void)mem;
    (void)cmdbuf_va;
    return NULL;
}
__attribute__((weak)) void nvn_cbx_bind_ubo4(NvnCmdBufEx *cbx, uint32_t slot,
                                             uint64_t gpu_addr, uint64_t size) {
    (void)cbx; (void)slot; (void)gpu_addr; (void)size;
}
__attribute__((weak)) void nvn_cbx_call_cmd1(NvnCmdBufEx *cbx, uint64_t handle) {
    (void)cbx; (void)handle;
}
__attribute__((weak)) int nvn_pool_is_cpu_cached(const uint8_t *mem, uint32_t pool_va) {
    (void)mem; (void)pool_va;
    return -1;
}
#endif

ACNH_ALWAYS_INLINE void fld_call_nvn_call_commands(Cpu *c, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t slot_va = m_ldp32(m, 0x042e71c8u);
    uint64_t fn_va   = m_ld64(m, slot_va);
    if (__builtin_expect(fn_va == (uint64_t)s_va_nvnCommandBufferCallCommands &&
                         s_va_nvnCommandBufferCallCommands != 0u, 1)) {
        if (__builtin_expect(c->x[1] == 1ull, 1)) {
            NvnCmdBufEx *cbx = nvn_resolve_cbx(m, (uint32_t)c->x[0]);
            if (__builtin_expect(cbx != NULL, 1)) {
                nvn_cbx_call_cmd1(cbx, m_ld64(m, (uint32_t)c->x[2]));
                return;
            }
        }
        hle_nvnCommandBufferCallCommands(c);
        return;
    }
    fld_call(c, fn_va, ret_lr);
}

// Wave N: Direct-C fast path for 1-handle CallCommands (avoids c->x[0..2] stores/reloads on hot path)
ACNH_ALWAYS_INLINE void fld_call_nvn_call_cmd1(Cpu *c, uint32_t cmdbuf,
                                               uint32_t handle_va, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t slot_va = m_ldp32(m, 0x042e71c8u);
    uint64_t fn_va   = m_ld64(m, slot_va);
    if (__builtin_expect(fn_va == (uint64_t)s_va_nvnCommandBufferCallCommands &&
                         s_va_nvnCommandBufferCallCommands != 0u, 1)) {
        NvnCmdBufEx *cbx = nvn_resolve_cbx(m, cmdbuf);
        if (__builtin_expect(cbx != NULL, 1)) {
            nvn_cbx_call_cmd1(cbx, m_ld64(m, handle_va));
            return;
        }
        c->x[0] = (uint64_t)cmdbuf;
        c->x[1] = 1ull;
        c->x[2] = (uint64_t)handle_va;
        hle_nvnCommandBufferCallCommands(c);
        return;
    }
    c->x[0] = (uint64_t)cmdbuf;
    c->x[1] = 1ull;
    c->x[2] = (uint64_t)handle_va;
    fld_call(c, fn_va, ret_lr);
}
#else
#define FLD_CALL_HLE(c, direct_fn, target_va, ret_lr) \
    fld_call((c), (target_va), (ret_lr))

#define FLD_TAILCALL_HLE(c, direct_fn, target_va) \
    fld_tailcall((c), (target_va))

ACNH_ALWAYS_INLINE void fld_call_nvn_call_commands(Cpu *c, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t slot_va = m_ldp32(m, 0x042e71c8u);
    uint64_t fn_va   = m_ld64(m, slot_va);
    fld_call(c, fn_va, ret_lr);
}

ACNH_ALWAYS_INLINE void fld_call_nvn_call_cmd1(Cpu *c, uint32_t cmdbuf,
                                               uint32_t handle_va, uint64_t ret_lr) {
    c->x[0] = (uint64_t)cmdbuf;
    c->x[1] = 1ull;
    c->x[2] = (uint64_t)handle_va;
    fld_call_nvn_call_commands(c, ret_lr);
}
#endif

// Forward declarations for intra-TU Wave J direct HLEs (P2.1 & P2.2)
void hle_game_02951f30(Cpu *c);
void hle_game_02adf390(Cpu *c);
void hle_game_02adcbf0(Cpu *c);
void hle_game_02adf3e0(Cpu *c);

// ============================================================================
// Shared inlined ground-attribute helpers (0x01880740, 0x0118b570, 0x01181cd0)
// ============================================================================

// Inlined 0x01880740 (13 insns)
ACNH_ALWAYS_INLINE uint32_t fld_helper_01880740(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t g = m_ldp32(m, m_ldp32(m, 0x042d71a0u));
    if (g == 0u) return 0u;
    fld_call(c, 0x01fef6b0ull, 0x0188075cull);
    return ((uint32_t)c->x[0] != 0u) ? 1u : 0u;
}

// Inlined 0x0118b570 (28 insns): ground-attribute overlay lookup
ACNH_ALWAYS_INLINE uint32_t fld_helper_0118b570(Cpu *c, uint32_t pos_va) {
    if (fld_helper_01880740(c) == 0u) return 7u;
    const uint8_t *m = c->mem;
    uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d0de8u));
    if (mgr != 0u && m_ld64(m, mgr + 0xa0u) != 0ull && m_ld8(m, mgr + 0xf60u) == 0u) {
        c->x[0] = (uint64_t)(mgr + 0x28u);
        c->x[1] = (uint64_t)pos_va;
        fld_call(c, 0x01157ab0ull, 0x0118b5dcull);
        return (uint32_t)c->x[0];
    }
    return 7u;
}

// Inlined 0x01181cd0 (63 insns, pure leaf): read 4 corner bytes from PBC cell + overlay
ACNH_ALWAYS_INLINE uint32_t fld_helper_01181cd0(uint8_t *m, uint32_t pbc, uint32_t tile_va,
                                                uint32_t out0, uint32_t out1, uint32_t out2, uint32_t out3) {
    int32_t tx = (int32_t)m_ld32(m, tile_va + 8u);
    if (tx < 0) return 0u;
    int32_t ty = (int32_t)m_ld32(m, tile_va + 0xcu);
    if (ty < 0) return 0u;
    uint32_t w = m_ld32(m, pbc + 0x30u);
    if (w <= (uint32_t)tx) return 0u;
    uint32_t h = m_ld32(m, pbc + 0x34u);
    if (h <= (uint32_t)ty) return 0u;

    int32_t  idx    = (int32_t)(w * (uint32_t)ty + (uint32_t)tx);
    uint32_t ov_arr = m_ldp32(m, pbc + 0x58u);
    uint32_t ov_ptr = 0u;
    if (ov_arr != 0u && m_ld32(m, pbc + 0x50u) > (uint32_t)idx) {
        ov_ptr = ov_arr + (uint32_t)((int64_t)idx * 0x34ll);
    }
    uint32_t base_ptr = 0u;
    if (m_ld32(m, pbc + 0x40u) > (uint32_t)idx) {
        base_ptr = m_ldp32(m, pbc + 0x48u) + (uint32_t)((int64_t)idx * 0x34ll);
    }

    uint32_t b0, b1, b2, b3;
    if (ov_ptr != 0u) {
        uint8_t c0 = m_ld8(m, ov_ptr + 0x30u);
        uint8_t c1 = m_ld8(m, ov_ptr + 0x31u);
        uint8_t c2 = m_ld8(m, ov_ptr + 0x32u);
        uint8_t c3 = m_ld8(m, ov_ptr + 0x33u);
        b0 = (c0 == 7u) ? m_ld8(m, base_ptr + 0x30u) : c0;
        b1 = (c1 == 7u) ? m_ld8(m, base_ptr + 0x31u) : c1;
        b2 = (c2 == 7u) ? m_ld8(m, base_ptr + 0x32u) : c2;
        b3 = (c3 == 7u) ? m_ld8(m, base_ptr + 0x33u) : c3;
    } else {
        b0 = m_ld8(m, base_ptr + 0x30u);
        b1 = m_ld8(m, base_ptr + 0x31u);
        b2 = m_ld8(m, base_ptr + 0x32u);
        b3 = m_ld8(m, base_ptr + 0x33u);
    }

    m_st32(m, out0, b0);
    m_st32(m, out1, b1);
    m_st32(m, out2, b2);
    m_st32(m, out3, b3);
    return 1u;
}

// ============================================================================
// 1. 0x01162dc0: 4-Point Ground-Attribute Sampler (81 insns)
//    Inlines 0x01181cd0, 0x0152b5a0, and 4x 0x0118b570 at (cx, cz-1.25),
//    (cx-1.25, cz), (cx, cz+1.25), (cx+1.25, cz).
// ============================================================================

static ACNH_HOT uint32_t fld_helper_01162dc0(Cpu *c, uint32_t self, uint32_t tile_va,
                                             uint32_t out0, uint32_t out1, uint32_t out2, uint32_t out3) {
    uint8_t *m   = c->mem;
    uint32_t pbc = m_ldp32(m, self + 0x78u);
    uint32_t w20 = fld_helper_01181cd0(m, pbc, tile_va, out0, out1, out2, out3);

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x80ull);
    c->sp = (uint64_t)sp_va;

    // Inlined 0x0152b5a0(tile_va, sp + 0x20): separate fmul + fadd (FP_CONTRACT OFF -> 0 ULP)
    float cx = ((float)(int32_t)m_ld32(m, tile_va + 8u) * 5.0f) + 2.5f;
    float cz = ((float)(int32_t)m_ld32(m, tile_va + 0xcu) * 5.0f) + 2.5f;
    uint32_t y_raw = m_ldraw32(m, sp_va + 0x24u);

    uint32_t pos_va = sp_va + 0x10u;
    float px = cx;
    float pz = cz + (-1.25f);
    m_stf32(m,   pos_va + 0u, px);
    m_straw32(m, pos_va + 4u, y_raw);
    m_stf32(m,   pos_va + 8u, pz);

    // Point 0: (cx, cz - 1.25) -> out0
    uint32_t v = fld_helper_0118b570(c, pos_va);
    if (v != 7u) m_st32(m, out0, v);

    // Point 1: (px - 1.25, pz + 1.25) -> out1
    pz = m_ldf32(m, pos_va + 8u) + 1.25f;
    px = m_ldf32(m, pos_va + 0u) + (-1.25f);
    m_stf32(m, pos_va + 8u, pz);
    m_stf32(m, pos_va + 0u, px);
    v = fld_helper_0118b570(c, pos_va);
    if (v != 7u) m_st32(m, out1, v);

    // Point 2: (px + 1.25, pz + 1.25) -> out2
    px = m_ldf32(m, pos_va + 0u) + 1.25f;
    pz = m_ldf32(m, pos_va + 8u) + 1.25f;
    m_stf32(m, pos_va + 0u, px);
    m_stf32(m, pos_va + 8u, pz);
    v = fld_helper_0118b570(c, pos_va);
    if (v != 7u) m_st32(m, out2, v);

    // Point 3: (px + 1.25, pz - 1.25) -> out3
    pz = m_ldf32(m, pos_va + 8u) + (-1.25f);
    px = m_ldf32(m, pos_va + 0u) + 1.25f;
    m_stf32(m, pos_va + 8u, pz);
    m_stf32(m, pos_va + 0u, px);
    v = fld_helper_0118b570(c, pos_va);
    if (v != 7u) m_st32(m, out3, v);

    c->sp = saved_sp;
    return w20 & 1u;
}

ACNH_HOT void hle_game_01162dc0(Cpu *c) {
    uint32_t ret = fld_helper_01162dc0(
        c,
        (uint32_t)c->x[0], (uint32_t)c->x[1],
        (uint32_t)c->x[2], (uint32_t)c->x[3],
        (uint32_t)c->x[4], (uint32_t)c->x[5]);
    c->x[0] = (uint64_t)ret;
}

// ============================================================================
// 2. 0x0176d7e0: Env UBO Uploader (1760 insns, 198 blr, 98x setUniform)
//    Fast path (vt[+0x20] == 0x029dad00 && vt[+0x18] == 0x029da180):
//      Hoists UBO dst_base, member table arr, and 0x03a57180 type table;
//      eliminates all 198 indirect blr + 98 setUniform dispatches; copies all
//      98 uniforms via native raw32/memcpy and inlines 0x029c3a70 flush.
//    Fallback path (custom vtable):
//      Executes exact 2x vt[+0x20] + 0x029daa30 per uniform + 2x vt[+0x20] + 0x029c3a70.
// ============================================================================

typedef struct {
    uint16_t src_off; // byte offset from self (0 for GLOBAL_042E71A8)
    uint8_t  cnt;     // element count (1, 3, or 4)
    uint8_t  kind;    // 0=PTR, 1=SCALAR, 2=VEC3_DUP_Z(midx 17), 3=VEC3_ONE(midx 28), 4=GLOBAL_042E71A8(midx 60,61)
} EnvUboDesc;

static const EnvUboDesc k_env_ubo_descs[98] = {
    {0x290u,4u,0u}, {0x2d0u,1u,1u}, {0x2d4u,1u,1u}, {0x2d8u,1u,0u}, // 0..3
    {0x2e8u,1u,1u}, {0x2ecu,1u,1u}, {0x2f0u,1u,1u}, {0x2f4u,1u,1u}, // 4..7
    {0x2f8u,1u,1u}, {0x2fcu,1u,1u}, {0x300u,1u,0u}, {0x30cu,1u,0u}, // 8..11
    {0x318u,1u,0u}, {0x324u,1u,0u}, {0x330u,1u,0u}, {0x33cu,1u,0u}, // 12..15
    {0x348u,1u,0u}, {0x354u,1u,2u}, {0x360u,1u,0u}, {0x36cu,1u,1u}, // 16..19
    {0x370u,1u,1u}, {0x374u,1u,1u}, {0x378u,1u,1u}, {0x37cu,1u,1u}, // 20..23
    {0x380u,1u,1u}, {0x384u,1u,1u}, {0x388u,1u,1u}, {0x38cu,1u,1u}, // 24..27
    {0x390u,1u,3u}, {0x39cu,1u,1u}, {0x3a0u,1u,1u}, {0x3a4u,1u,1u}, // 28..31
    {0x3a8u,1u,0u}, {0x3b4u,1u,1u}, {0x3b8u,1u,1u}, {0x3bcu,1u,0u}, // 32..35
    {0x3c8u,1u,1u}, {0x3ccu,1u,1u}, {0x3d0u,1u,1u}, {0x3d4u,1u,1u}, // 36..39
    {0x3d8u,1u,1u}, {0x3dcu,4u,0u}, {0x41cu,4u,0u}, {0x45cu,4u,0u}, // 40..43
    {0x49cu,1u,1u}, {0x4a0u,1u,0u}, {0x4b0u,1u,0u}, {0x4c0u,3u,0u}, // 44..47
    {0x4f0u,1u,1u}, {0x4f4u,1u,0u}, {0x504u,1u,0u}, {0x514u,1u,1u}, // 48..51
    {0x518u,1u,1u}, {0x51cu,1u,1u}, {0x520u,1u,0u}, {0x530u,1u,0u}, // 52..55
    {0x540u,1u,0u}, {0x550u,1u,0u}, {0x560u,1u,0u}, {0x570u,1u,1u}, // 56..59
    {0x000u,1u,4u}, {0x000u,1u,4u}, {0x594u,1u,1u}, {0x598u,1u,1u}, // 60..63
    {0x59cu,4u,0u}, {0x5dcu,1u,0u}, {0x5ecu,1u,0u}, {0x5fcu,1u,0u}, // 64..67
    {0x60cu,1u,0u}, {0x61cu,1u,0u}, {0x62cu,1u,0u}, {0x63cu,1u,1u}, // 68..71
    {0x640u,1u,1u}, {0x644u,1u,1u}, {0x648u,1u,0u}, {0x658u,1u,0u}, // 72..75
    {0x668u,1u,1u}, {0x66cu,1u,0u}, {0x674u,1u,0u}, {0x67cu,1u,0u}, // 76..79
    {0x684u,1u,0u}, {0x68cu,1u,1u}, {0x690u,1u,1u}, {0x694u,1u,0u}, // 80..83
    {0x6a4u,1u,0u}, {0x6b4u,1u,0u}, {0x6bcu,1u,0u}, {0x6c8u,1u,0u}, // 84..87
    {0x6d8u,1u,0u}, {0x6e8u,1u,1u}, {0x6ecu,1u,0u}, {0x6f8u,1u,0u}, // 88..91
    {0x704u,1u,1u}, {0x708u,1u,1u}, {0x70cu,1u,1u}, {0x710u,1u,0u}, // 92..95
    {0x720u,3u,0u}, {0x750u,1u,1u}, // 96..97
};

// Inlined 0x029c3a70: NVN memory pool flush when pool != NULL and CPU_CACHED (bit 2)
static inline void fld_flush_mem_pool(Cpu *c, uint64_t mem_pool, uint32_t pool_off, uint32_t flush_sz) {
    if (mem_pool == 0ull) return;
    const uint8_t *m = c->mem;
    uint64_t fn_get_flags = m_ld64(m, m_ldp32(m, 0x04317b00u));
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(fn_get_flags >= HLE_BASE, 1)) {
        int cached = nvn_pool_is_cpu_cached(m, (uint32_t)mem_pool);
        if (__builtin_expect(cached >= 0, 1)) {
            if (cached != 0) {
                uint64_t fn_flush = m_ld64(m, m_ldp32(m, 0x04317fc8u));
                c->x[0] = mem_pool;
                c->x[1] = (uint64_t)pool_off;
                c->x[2] = (uint64_t)flush_sz;
                fld_call(c, fn_flush, 0x0176f34cull);
            }
            return;
        }
    }
#endif
    c->x[0] = mem_pool;
    fld_call(c, fn_get_flags, 0x029c3a9cull);
    if (((uint32_t)c->x[0] & 4u) != 0u) {
        uint64_t fn_flush = m_ld64(m, m_ldp32(m, 0x04317fc8u));
        c->x[0] = mem_pool;
        c->x[1] = (uint64_t)pool_off;
        c->x[2] = (uint64_t)flush_sz;
        fld_call(c, fn_flush, 0x0176f34cull);
    }
}

static void hle_game_0176d7e0_slow(Cpu *c, uint32_t self) {
    uint8_t *m   = c->mem;
    uint32_t ubo = self + 0x758u;
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sp_va;

    uint64_t g_const60 = 0ull;

    for (uint32_t midx = 0u; midx < 98u; midx++) {
        const EnvUboDesc *d = &k_env_ubo_descs[midx];
        uint32_t scalar_val = 0u;
        uint32_t dst_base   = 0u;

        if (d->kind == 1u) {
            scalar_val = m_ldraw32(m, self + d->src_off);
            dst_base   = m_ldp32(m, self + 0x768u);
        } else if (d->kind == 2u) {
            m_straw32(m, sp_va + 0x08u, m_ldraw32(m, self + 0x354u));
            m_straw32(m, sp_va + 0x0cu, m_ldraw32(m, self + 0x358u));
            uint32_t w2_raw = m_ldraw32(m, self + 0x35cu);
            m_straw32(m, sp_va + 0x10u, w2_raw);
            m_straw32(m, sp_va + 0x14u, w2_raw);
            dst_base = m_ldp32(m, self + 0x768u);
        } else if (d->kind == 3u) {
            m_straw32(m, sp_va + 0x08u, m_ldraw32(m, self + 0x390u));
            m_straw32(m, sp_va + 0x0cu, m_ldraw32(m, self + 0x394u));
            m_straw32(m, sp_va + 0x10u, m_ldraw32(m, self + 0x398u));
            m_st32(m,    sp_va + 0x14u, 0x3f800000u);
            dst_base = m_ldp32(m, self + 0x768u);
        } else {
            dst_base = m_ldp32(m, self + 0x768u);
        }

        // 2x vt[+0x20](ubo)
        uint64_t fn1 = m_ld64(m, m_ldp32(m, ubo) + 0x20u);
        c->x[0] = (uint64_t)ubo;
        fld_call(c, fn1, 0x0176d81cull);
        uint64_t fn2 = m_ld64(m, m_ldp32(m, ubo) + 0x20u);
        c->x[0] = (uint64_t)ubo;
        fld_call(c, fn2, 0x0176d82cull);

        uint64_t src_va;
        if (d->kind == 0u) {
            src_va = (uint64_t)(self + d->src_off);
        } else if (d->kind == 1u) {
            m_straw32(m, sp_va + 8u, scalar_val);
            src_va = (uint64_t)(sp_va + 8u);
        } else if (d->kind == 2u || d->kind == 3u) {
            src_va = (uint64_t)(sp_va + 8u);
        } else {
            if (midx == 60u) {
                g_const60 = m_ld64(m, 0x042e71a8u);
            }
            src_va = g_const60;
        }

        c->x[0] = (uint64_t)ubo;
        c->x[1] = (uint64_t)dst_base;
        c->x[2] = (uint64_t)midx;
        c->x[3] = src_va;
        c->x[4] = 0ull;
        c->x[5] = (uint64_t)d->cnt;
        fld_call(c, 0x029daa30ull, 0x0176d848ull);
    }

    uint32_t w21    = (uint32_t)m_ld16(m, self + 0x792u) * (uint32_t)m_ld8(m, self + 0x791u);
    uint32_t blk_sz = m_ld32(m, self + 0x788u);

    uint64_t fn_a1 = m_ld64(m, m_ldp32(m, ubo) + 0x20u);
    c->x[0] = (uint64_t)ubo;
    fld_call(c, fn_a1, 0x0176f304ull);
    uint32_t a1 = (uint32_t)c->x[0];

    uint64_t fn_a2 = m_ld64(m, m_ldp32(m, ubo) + 0x20u);
    c->x[0] = (uint64_t)ubo;
    fld_call(c, fn_a2, 0x0176f31cull);
    uint32_t a2 = (uint32_t)c->x[0];

    uint32_t aligned  = (blk_sz + a1 - 1u) & (0u - a2);
    uint32_t pool_off = w21 * aligned + m_ld32(m, self + 0x770u);
    uint32_t flush_sz = m_ld32(m, self + 0x788u);
    uint64_t mem_pool = m_ld64(m, self + 0x778u);

    fld_flush_mem_pool(c, mem_pool, pool_off, flush_sz);
    c->sp = saved_sp;
}

ACNH_HOT void hle_game_0176d7e0(Cpu *c) {
    if ((uint32_t)c->x[1] != 0xdu) return;

    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t ubo  = self + 0x758u;
    uint32_t vt   = m_ldp32(m, ubo);

    uint64_t align_fn  = m_ld64(m, vt + 0x20u);
    uint64_t stride_fn = m_ld64(m, vt + 0x18u);
    if (__builtin_expect(align_fn != 0x029dad00ull || stride_fn != 0x029da180ull, 0)) {
        hle_game_0176d7e0_slow(c, self);
        return;
    }

    uint8_t *dst_base_ptr = m + m_ldp32(m, self + 0x768u);
    uint32_t arr          = m_ldp32(m, m_ldp32(m, ubo + 8u));
    const uint8_t *type_tbl = m + 0x03a57180u;
    const uint8_t *g_const  = m + m_ldp32(m, 0x042e71a8u);

    uint8_t tmp16[16];
    uint32_t m_off = arr;
    for (uint32_t midx = 0u; midx < 98u; midx++, m_off += 12u) {
        const EnvUboDesc *d = &k_env_ubo_descs[midx];
        uint32_t byte_off = m_ld16(m, m_off + 4u);
        uint32_t u_type   = m[m_off + 8u];
        const uint8_t *te = type_tbl + (u_type << 2);
        uint32_t words    = te[0];

        const uint8_t *src;
        if (__builtin_expect(d->kind <= 1u, 1)) {
            src = m + self + d->src_off;
        } else if (d->kind == 4u) {
            src = g_const;
        } else if (d->kind == 2u) {
            *(acnh_u32u *)(tmp16 + 0u)  = m_ldraw32(m, self + 0x354u);
            *(acnh_u32u *)(tmp16 + 4u)  = m_ldraw32(m, self + 0x358u);
            uint32_t w2_raw             = m_ldraw32(m, self + 0x35cu);
            *(acnh_u32u *)(tmp16 + 8u)  = w2_raw;
            *(acnh_u32u *)(tmp16 + 12u) = w2_raw;
            src = tmp16;
        } else {
            *(acnh_u32u *)(tmp16 + 0u) = m_ldraw32(m, self + 0x390u);
            *(acnh_u32u *)(tmp16 + 4u) = m_ldraw32(m, self + 0x394u);
            *(acnh_u32u *)(tmp16 + 8u) = m_ldraw32(m, self + 0x398u);
            le_st32(tmp16 + 12u, 0x3f800000u);
            src = tmp16;
        }

        uint8_t *dst = dst_base_ptr + byte_off;
        uint32_t cnt = d->cnt;
        if (__builtin_expect(cnt == 1u, 1)) {
            m_copy_words(dst, src, words);
        } else {
            uint32_t stride_w = te[2];
            uint32_t elem_b   = words << 2;
            uint32_t stride_b = stride_w << 2;
            if (elem_b == stride_b) {
                memcpy(dst, src, (size_t)elem_b * (size_t)cnt);
            } else {
                for (uint32_t j = 0u; j < cnt; j++) {
                    m_copy_words(dst, src, words);
                    dst += stride_b;
                    src += elem_b;
                }
            }
        }
    }

    // Final GPU memory pool flush (inlined 0x029c3a70, align == 0x100 from 0x029dad00)
#if !defined(GAME_HOT_HLE_STANDALONE) && defined(ACNH_W22_ENV_DIAG)
    // W22 diagnostic: scan the uploaded env UBO half for NaN/Inf/huge words (rate-limited).
    {
        static uint32_t s_w22_calls = 0u, s_w22_bad = 0u;
        s_w22_calls++;
        uint32_t blk = m_ld32(m, self + 0x788u);
        if (blk > 0x4000u) blk = 0x4000u;
        uint32_t bad_off = 0xffffffffu, bad_val = 0u, n_bad = 0u;
        for (uint32_t o = 0u; o + 4u <= blk; o += 4u) {
            uint32_t v = le_ld32(dst_base_ptr + o);
            uint32_t e = (v >> 23) & 0xffu;
            if (e == 0xffu || e >= 0xa0u /* |x| >= 2^33 */) {
                if (bad_off == 0xffffffffu) { bad_off = o; bad_val = v; }
                n_bad++;
            }
        }
        if ((n_bad != 0u && s_w22_bad < 40u) || (s_w22_calls % 900u) == 1u ||
            (s_w22_calls >= 3000u && s_w22_calls < 3016u)) {
            if (n_bad) s_w22_bad++;
            LOG("[w22-env] call=%u self=%08x dst=%08x par=%u cnt=%u blk=%u bad=%u first_off=0x%x val=%08x t=%g ph=(%g,%g,%g) tw=(%g,%g) gw=%g lr=%08x\n",
                (unsigned)s_w22_calls, self, m_ldp32(m, self + 0x768u), (unsigned)m_ld8(m, self + 0x791u),
                (unsigned)m_ld16(m, self + 0x792u),
                (unsigned)blk, (unsigned)n_bad, bad_off, bad_val,
                (double)m_ldf32(m, self + 0x4f0u), (double)m_ldf32(m, self + 0x60cu),
                (double)m_ldf32(m, self + 0x610u), (double)m_ldf32(m, self + 0x614u),
                (double)m_ldf32(m, self + 0x684u), (double)m_ldf32(m, self + 0x688u),
                (double)m_ldf32(m, self + 0x4f4u), (uint32_t)c->x[30]);
        }
    }
#endif
    uint64_t mem_pool = m_ld64(m, self + 0x778u);
    if (mem_pool != 0ull) {
        uint64_t saved_sp = c->sp;
        c->sp = saved_sp - 0x50ull;
        uint32_t w21      = (uint32_t)m_ld16(m, self + 0x792u) * (uint32_t)m_ld8(m, self + 0x791u);
        uint32_t blk_sz   = m_ld32(m, self + 0x788u);
        uint32_t aligned  = (blk_sz + 0xffu) & ~0xffu;
        uint32_t pool_off = w21 * aligned + m_ld32(m, self + 0x770u);
        fld_flush_mem_pool(c, mem_pool, pool_off, blk_sz);
        c->sp = saved_sp;
    }
}

// ============================================================================
// 3. 0x02adc4e0: gsys::IModelProcedural draw/bind (452 insns)
//    - Direct C calls to hle_game_029d9dc0, hle_game_01661000, hle_game_029a6380
//    - Direct C call to hle_nvnCommandBufferCallCommands (via cached HLE_BASE VA)
//    - Inlines 0x02ae7030 (6-insn leaf) + hoists constant UBO alignment 0x029dad00
// ============================================================================

// Inlined 0x02ae7030 (6 insns, pure leaf)
ACNH_ALWAYS_INLINE uint32_t fld_helper_02ae7030(const uint8_t *m, uint32_t draw_ctx) {
    uint32_t p8   = m_ldp32(m, draw_ctx + 8u);
    uint32_t base = m_ldp32(m, p8 + 0x118u);
    uint32_t idx  = m_ld16(m, draw_ctx + 0x14u);
    return base + idx * 0x70u;
}

// Compute UBO GPU address at sp_va+8 and invoke 0x01661000 (direct C hle_game_01661000 in RPX)
ACNH_ALWAYS_INLINE void fld_bind_ubo_01661000(Cpu *c, uint32_t ubo, uint64_t cmd_ctx,
                                              uint32_t sp8_va, uint32_t loc_ptr,
                                              uint64_t align1_lr, uint64_t align2_lr, uint64_t bind_lr) {
    uint8_t *m       = c->mem;
    uint64_t base70  = m_ld64(m, ubo + 0x70u);
    uint32_t sz30    = m_ld32(m, ubo + 0x30u);
    uint64_t idx25   = (uint64_t)m_ld16(m, ubo + 0x3au) * (uint64_t)m_ld8(m, ubo + 0x39u);
    uint64_t align_fn = m_ld64(m, m_ldp32(m, ubo) + 0x20u);

    uint32_t aligned_sz;
    if (__builtin_expect(align_fn == 0x029dad00ull, 1)) {
        aligned_sz = (sz30 + 0xffu) & ~0xffu;
    } else if (align_fn == 0x029c4910ull) {
        uint32_t a = m_ld32(m, ubo + 0x7cu);
        aligned_sz = (sz30 + a - 1u) & (0u - a);
    } else {
        c->x[0] = (uint64_t)ubo;
        fld_call(c, align_fn, align1_lr);
        uint32_t a1 = (uint32_t)c->x[0];

        uint64_t align_fn2 = m_ld64(m, m_ldp32(m, ubo) + 0x20u);
        c->x[0] = (uint64_t)ubo;
        fld_call(c, align_fn2, align2_lr);
        uint32_t a2 = (uint32_t)c->x[0];
        aligned_sz = (sz30 + a1 - 1u) & (0u - a2);
    }

    uint64_t gpu_addr = base70 + idx25 * (uint64_t)aligned_sz;
    uint32_t sz_arg   = m_ld32(m, ubo + 0x30u);

#ifndef GAME_HOT_HLE_STANDALONE
    {
        uint32_t loc32 = m_ld32(m, loc_ptr);
        if (__builtin_expect(loc32 == 0xffffffffu, 0)) {
            m_st64(m, sp8_va, gpu_addr);
            return;
        }
        uint32_t vt = m_ldp32(m, ubo);
        if (__builtin_expect(m_ld64(m, vt + 0x40u) == 0x029dad40ull &&
                             s_va_nvnCommandBufferBindUniformBuffer != 0u, 1)) {
            uint32_t slot_va = m_ldp32(m, 0x04317c90u);
            if (__builtin_expect(m_ld64(m, slot_va) == (uint64_t)s_va_nvnCommandBufferBindUniformBuffer, 1)) {
                NvnCmdBufEx *cbx = nvn_resolve_cbx(m, m_ldp32(m, (uint32_t)cmd_ctx + 0xc0u));
                if (__builtin_expect(cbx != NULL, 1)) {
                    nvn_cbx_bind_ubo4(cbx, loc32, gpu_addr, (uint64_t)sz_arg);
                    return;
                }
            }
        }
    }
#endif

    m_st64(m, sp8_va, gpu_addr);
    c->x[0] = (uint64_t)ubo;
    c->x[1] = cmd_ctx;
    c->x[2] = (uint64_t)sp8_va;
    c->x[3] = (uint64_t)loc_ptr;
    c->x[4] = 0ull;
    c->x[5] = (uint64_t)sz_arg;
    FLD_CALL_HLE(c, hle_game_01661000, 0x01661000ull, bind_lr);
}

ACNH_HOT void hle_game_02adc4e0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0]; // x19
    uint32_t ctx  = (uint32_t)c->x[1]; // x20
    uint64_t x21  = m_ld64(m, ctx + 0x20u);

    int32_t  w22  = (int32_t)(int8_t)m_ld8(m, self + 0x38u);
    uint32_t pass = m_ld8(m, self + 0x21u);
    if (w22 == -1) {
        uint32_t idx_off = (pass >> 1) & 0x7cu;
        uint32_t word    = m_ld32(m, ctx + idx_off + 0x230u);
        uint32_t shift   = (pass & 7u) << 1;
        w22 = (int32_t)((word >> shift) & 3u);
    }

    int32_t  slot_idx = w22 + (int32_t)(pass << 2);
    uint32_t x23      = m_ldp32(m, (uint32_t)((int64_t)ctx + ((int64_t)slot_idx << 3) + 0x30ll));
    if (m_ld64(m, x23) == 0ull) {
        c->x[0] = 0ull;
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x60ull);
    uint32_t sp8_va   = sp_va + 8u;
    c->sp = (uint64_t)sp_va;

    // ---- 1. Shader program / material switch ----
    uint64_t x8_prog = m_ld64(m, x23 + 8u);
    uint64_t x9_cur  = m_ld64(m, self + 0x1c8u);
    uint16_t flags36;
    uint64_t cur_1c0;
    if (x8_prog != x9_cur) {
        c->x[0] = (uint64_t)self;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)x23;
        FLD_CALL_HLE(c, hle_game_02adcbf0, 0x02adcbf0ull, 0x02adc570ull);
        cur_1c0 = 0ull;
        m_st64(m, self + 0x1c0u, 0ull);
        flags36 = m_ld16(m, self + 0x36u);
    } else {
        cur_1c0 = m_ld64(m, self + 0x1c0u);
        flags36 = m_ld16(m, self + 0x36u);
    }

    if (cur_1c0 != x21 || (flags36 & 0x200u) != 0u) {
        uint16_t new_flags = (uint16_t)(flags36 & ~0x200u);
        m_st64(m, self + 0x1c0u, x21);
        m_st16(m, self + 0x36u, new_flags);

        if ((flags36 & 2u) != 0u) {
            uint64_t x24 = m_ld64(m, ctx + 0x28u) + 0x68ull;
            if (x24 != m_ld64(m, self + 0x1d0u)) {
                c->x[0] = (uint64_t)self;
                c->x[1] = x24;
                FLD_CALL_HLE(c, hle_game_02adcdf0, 0x02adcdf0ull, 0x02adc5d4ull);
                new_flags = (uint16_t)(m_ld16(m, self + 0x36u) | 0x80u);
                m_st64(m, self + 0x1d0u, x24);
                m_st16(m, self + 0x36u, new_flags);
            }
        }

        if ((new_flags & 0x20u) != 0u && (m_ld8(m, x23 + 0x18u) & 1u) != 0u) {
            if ((m_ld8(m, x23 + 0x18u) & 2u) != 0u) {
                uint32_t cmdbuf = m_ldp32(m, m_ldp32(m, self + 0x18u) + 0xc0u);
                fld_call_nvn_call_cmd1(c, cmdbuf, x23 + 0x10u, 0x02adc6e0ull);
            }
        } else {
            c->x[0] = x21;
            c->x[1] = m_ld64(m, self + 0x18u);
            c->x[2] = m_ld64(m, ctx + 0x28u);
            c->x[3] = (uint64_t)m_ld8(m, self + 0x21u);
            c->x[4] = (uint64_t)(uint32_t)w22;
            FLD_CALL_HLE(c, hle_game_02ac3670, 0x02ac3670ull, 0x02adc608ull);
        }
    }

    // ---- 2. Texture sampler activation (direct C hle_game_029d9dc0) ----
    if (m_ld8(m, ctx + 0x261u) != 0u) {
        uint32_t idx24;
        if (m_ld32(m, self + 0x188u) != 0xffffffffu) {
            uint64_t tex0 = m_ld64(m, ctx + 0x238u);
            if (tex0 != 0ull && tex0 != m_ld64(m, self + 0x190u)) {
                m_st64(m, self + 0x190u, tex0);
                c->x[0] = tex0;
                c->x[1] = m_ld64(m, self + 0x18u);
                c->x[2] = (uint64_t)(self + 0x188u);
                c->x[3] = 0ull;
                c->x[4] = 1ull;
                FLD_CALL_HLE(c, hle_game_029d9dc0, 0x029d9dc0ull, 0x02adc64cull);
            }
            idx24 = 1u;
        } else {
            idx24 = 0u;
        }

        if (m_ld32(m, self + 0x18cu) != 0xffffffffu) {
            uint64_t tex1 = m_ld64(m, ctx + (idx24 << 3) + 0x238u);
            if (tex1 != 0ull && tex1 != m_ld64(m, self + (idx24 << 3) + 0x190u)) {
                m_st64(m, self + (idx24 << 3) + 0x190u, tex1);
                c->x[0] = tex1;
                c->x[1] = m_ld64(m, self + 0x18u);
                c->x[2] = (uint64_t)(self + 0x18cu);
                c->x[3] = 0ull;
                c->x[4] = 1ull;
                FLD_CALL_HLE(c, hle_game_029d9dc0, 0x029d9dc0ull, 0x02adc6a4ull);
            }
        }
    }

    // ---- 3. Command-list or dynamic material bind ----
    uint32_t x24_sub = m_ld8(m, m_ldp32(m, ctx + 8u) + 0x2e5u) & 3u;
    int used_cmdlist = 0;
    if ((m_ld8(m, self + 0x36u) & 0x20u) != 0u) {
        uint32_t cmd_entry = x23 + x24_sub * 0x260u;
        uint8_t  cmd_fl    = m_ld8(m, cmd_entry + 0x278u);
        if ((cmd_fl & 2u) != 0u) {
            used_cmdlist = 1;
            if ((cmd_fl & 1u) != 0u) {
                uint32_t cmdbuf = m_ldp32(m, m_ldp32(m, self + 0x18u) + 0xc0u);
                fld_call_nvn_call_cmd1(c, cmdbuf, cmd_entry + 0x270u, 0x02adc7c8ull);

                if (m_ld8(m, self + 0x20u) != 0u && (m_ld8(m, ctx + 0x25au) & 2u) != 0u) {
                    uint64_t p21 = m_ld64(m, self + 0x18u);
                    uint64_t p22 = m_ld64(m, self + 0x1c8u) + 0xa0ull;
                    uint32_t res = fld_helper_02ae7030(m, ctx);
                    uint64_t arg2 = 0ull;
                    if ((m_ld8(m, res + 8u) & 1u) != 0u) {
                        uint8_t  has_sub = m_ld8(m, res + 0xdu);
                        uint64_t arr20   = m_ld64(m, res + 0x20u);
                        if (arr20 != 0ull) {
                            if (has_sub != 0u) {
                                uint64_t idx = (uint64_t)m_ld8(m, res + 0xfu) *
                                               (uint64_t)m_ld8(m, self + 0x20u) +
                                               (uint64_t)x24_sub;
                                arg2 = arr20 + idx * 0x48ull;
                            } else {
                                arg2 = arr20 + (uint64_t)x24_sub * 0x48ull;
                            }
                        }
                    }
                    c->x[0] = p21;
                    c->x[1] = p22;
                    c->x[2] = arg2;
                    c->x[3] = 0x100ull;
                    c->x[4] = (uint64_t)x24_sub;
                    FLD_CALL_HLE(c, hle_game_02a2cf90, 0x02a2cf90ull, 0x02adcbdcull);
                }
            }
        }
    }

    if (!used_cmdlist) {
        int32_t  w8_idx  = w22 + ((int32_t)m_ld8(m, self + 0x21u) << 2);
        uint64_t entry56 = x21 + (uint64_t)((int64_t)w8_idx * 0x38ll);
        c->x[0] = (uint64_t)ctx;
        c->x[1] = m_ld64(m, self + 0x18u);
        c->x[2] = entry56 + 0x18ull;
        c->x[3] = m_ld64(m, (uint32_t)entry56 + 0x30u);
        c->x[4] = (uint64_t)m_ld8(m, self + 0x20u);
        c->x[5] = (uint64_t)x24_sub;
        FLD_CALL_HLE(c, hle_game_02ae76c0, 0x02ae76c0ull, 0x02adc738ull);
    }

    // ---- 4. Cull / polygon / depth dirty state ----
    uint8_t st258 = m_ld8(m, ctx + 0x258u);
    if (st258 != m_ld8(m, self + 0x31u)) {
        m_st8(m, self + 0x31u, st258);
        uint32_t comb = (uint32_t)m_ld8(m, self + 0x22u) | (uint32_t)m_ld8(m, ctx + 0x258u);
        uint8_t  b24d = m_ld8(m, self + 0x24du);
        b24d = (comb & 4u) ? (uint8_t)(b24d | 1u) : (uint8_t)(b24d & ~1u);
        m_st8(m, self + 0x24du, b24d);

        uint32_t low2 = comb & 3u;
        uint8_t  val245;
        if (low2 == 0u) {
            val245 = (comb & 8u) ? 2u : 1u;
        } else if (low2 == 1u) {
            val245 = (comb & 8u) ? 1u : 2u;
        } else if (low2 == 2u) {
            val245 = 0u;
        } else {
            val245 = 3u;
        }
        m_st8(m, self + 0x245u, val245);

        uint8_t v24bc = (uint8_t)(0x02000102u >> (((comb >> 4) & 3u) << 3));
        m_st8(m, self + 0x24bu, v24bc);
        m_st8(m, self + 0x24cu, v24bc);
        m_st16(m, self + 0x36u, (uint16_t)(m_ld16(m, self + 0x36u) | 0x80u));
    }

    // ---- 5. 3-bit UBO bind flags (ctx+0x260) -> direct C hle_game_01661000 ----
    uint8_t ubo_bits = m_ld8(m, ctx + 0x260u);
    if (ubo_bits != 0u) {
        if ((ubo_bits & 1u) != 0u) {
            uint32_t ubo      = m_ldp32(m, m_ldp32(m, ctx + 8u) + 0x58u);
            uint32_t loc_base = m_ldp32(m, self + 0x1c8u) + 0xbcu;
            uint32_t loc_ptr  = (m_ld32(m, loc_base) == 0xffffffffu) ? (loc_base + 0x20u) : loc_base;
            uint64_t cmd_ctx  = m_ld64(m, self + 0x18u);
            fld_bind_ubo_01661000(c, ubo, cmd_ctx, sp8_va, loc_ptr,
                                  0x02adca3cull, 0x02adca54ull, 0x02adca80ull);
            ubo_bits = m_ld8(m, ctx + 0x260u);
        }
        if ((ubo_bits & 2u) != 0u) {
            uint32_t ubo      = m_ldp32(m, m_ldp32(m, ctx + 8u) + 0x60u);
            uint32_t loc_base = m_ldp32(m, self + 0x1c8u) + 0xc0u;
            uint32_t loc_ptr  = (m_ld32(m, loc_base) == 0xffffffffu) ? (loc_base + 0x20u) : loc_base;
            uint64_t cmd_ctx  = m_ld64(m, self + 0x18u);
            fld_bind_ubo_01661000(c, ubo, cmd_ctx, sp8_va, loc_ptr,
                                  0x02adcaccull, 0x02adcae4ull, 0x02adcb10ull);
            ubo_bits = m_ld8(m, ctx + 0x260u);
        }
        if ((ubo_bits & 4u) != 0u) {
            uint32_t ubo      = m_ldp32(m, m_ldp32(m, ctx + 8u) + 0x68u);
            uint32_t loc_base = m_ldp32(m, self + 0x1c8u) + 0xc4u;
            uint32_t loc_ptr  = (m_ld32(m, loc_base) == 0xffffffffu) ? (loc_base + 0x20u) : loc_base;
            uint64_t cmd_ctx  = m_ld64(m, self + 0x18u);
            fld_bind_ubo_01661000(c, ubo, cmd_ctx, sp8_va, loc_ptr,
                                  0x02adc890ull, 0x02adc8a8ull, 0x02adc8d4ull);
        }
    }

    // ---- 6. 4th UBO bind when ctx+0x259 != self+0x34 ----
    uint8_t b259 = m_ld8(m, ctx + 0x259u);
    if (b259 != m_ld8(m, self + 0x34u) && m_ld32(m, self + 0x164u) != 0xffffffffu) {
        uint32_t obj10 = m_ldp32(m, self + 0x10u);
        if (m_ld64(m, obj10 + 0x310u) != 0ull) {
            c->x[0] = (uint64_t)obj10;
            c->x[1] = (uint64_t)(uint32_t)(int32_t)(int8_t)b259;
            FLD_CALL_HLE(c, hle_game_02adf3e0, 0x02adf3e0ull, 0x02adc908ull);
            uint32_t ubo     = (uint32_t)c->x[0];
            uint64_t cmd_ctx = m_ld64(m, self + 0x18u);
            fld_bind_ubo_01661000(c, ubo, cmd_ctx, sp8_va, self + 0x164u,
                                  0x02adc930ull, 0x02adc948ull, 0x02adc974ull);
            m_st8(m, self + 0x34u, m_ld8(m, ctx + 0x259u));
        }
    }

    // ---- 7. Shadow / env-map texture binds when (self+2 & 0x20) != 0 ----
    if ((m_ld8(m, self + 2u) & 0x20u) != 0u) {
        uint32_t p8  = m_ldp32(m, ctx + 8u);
        uint32_t w21 = m_ld8(m, p8 + 0x2e3u);
        uint32_t p110 = m_ldp32(m, p8 + 0x110u);
        uint64_t x10 = m_ld64(m, p110 + 0x40u);
        uint64_t x3  = m_ld64(m, p110 + 0x48u);
        uint64_t x2  = (x10 == 0ull) ? 0ull : (x10 + (uint64_t)w21 * 0x48ull);
        c->x[0] = m_ld64(m, self + 0x18u);
        c->x[1] = (uint64_t)(self + 0x158u);
        c->x[2] = x2;
        c->x[3] = x3;
        c->x[4] = (uint64_t)w21;
        FLD_CALL_HLE(c, hle_game_02a2cf90, 0x02a2cf90ull, 0x02adc9b4ull);

        uint64_t p22  = m_ld64(m, self + 0x18u);
        uint64_t p23  = (uint64_t)(self + 0x160u);
        uint32_t res  = fld_helper_02ae7030(m, ctx);
        uint64_t arg2 = 0ull;
        if ((m_ld8(m, res + 8u) & 1u) != 0u) {
            uint8_t  has_sub = m_ld8(m, res + 0xdu);
            uint64_t arr20   = m_ld64(m, res + 0x20u);
            if (arr20 != 0ull) {
                if (has_sub != 0u) {
                    uint64_t idx = (uint64_t)m_ld8(m, res + 0xfu) *
                                   (uint64_t)m_ld8(m, self + 0x20u) +
                                   (uint64_t)w21;
                    arg2 = arr20 + idx * 0x48ull;
                } else {
                    arg2 = arr20 + (uint64_t)w21 * 0x48ull;
                }
            }
        }
        c->x[0] = p22;
        c->x[1] = p23;
        c->x[2] = arg2;
        c->x[3] = 0x100ull;
        c->x[4] = (uint64_t)w21;
        FLD_CALL_HLE(c, hle_game_02a2cf90, 0x02a2cf90ull, 0x02adcb48ull);
    }

    // ---- 8. sead::GraphicsContext::apply when bit 7 of self+0x36 is set ----
    uint16_t fl = m_ld16(m, self + 0x36u);
    if ((fl & 0x80u) != 0u) {
        if ((m_ld8(m, self + 2u) & 1u) == 0u) {
            c->x[0] = (uint64_t)(self + 0x1e0u);
            c->x[1] = m_ld64(m, self + 0x18u);
            FLD_CALL_HLE(c, hle_game_029a6380, 0x029a6380ull, 0x02adcb64ull);
            fl = m_ld16(m, self + 0x36u);
        }
        m_st16(m, self + 0x36u, (uint16_t)(fl & ~0x80u));
    }

    c->sp   = saved_sp;
    c->x[0] = 1ull;
}

// ============================================================================
// 4. 0x01667700: Field draw list wrapper (83 insns)
//    Inlines 0x0175e250 (6-insn leaf) + calls hle_game_0166d670 directly.
// ============================================================================

ACNH_HOT void hle_game_01667700(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0]; // x20
    uint32_t arg  = (uint32_t)c->x[1]; // x19

    uint32_t p8   = m_ldp32(m, arg + 8u);
    uint32_t obj  = m_ldp32(m, p8 + 8u);
    // Inlined 0x0175e250(obj): return obj ? *(obj + 0x70) : 0
    uint32_t res  = (obj != 0u) ? m_ldp32(m, obj + 0x70u) : 0u;
    if (res == 0u) return;

    int32_t  w22    = (int32_t)m_ld32(m, res + 4u);
    uint32_t cnt488 = m_ld32(m, self + 0x488u);
    uint32_t arr490 = m_ldp32(m, self + 0x490u);
    uint32_t x21    = (cnt488 > (uint32_t)w22)
                    ? (arr490 + (uint32_t)((int64_t)w22 * 0x4a8ll))
                    : arr490;

    uint32_t pass  = m_ld8(m, m_ldp32(m, arg) + 0x21u);
    uint32_t w23_b = (pass - 0xdu) & 0xffu;

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q11 (Cut #4b): Fast empty-list early-out BEFORE stack adjust, global GOT chases,
    // or cross-TU call into t12_0166d670_draw_3lists / hle_game_0166d670; also skips empty
    // individual buckets in fallback and redundant self+0x488/+0x490 reload when !do_first3!
    uint32_t l0 = x21 + 0x20u;
    uint32_t l1 = x21 + 0x38u;
    uint32_t l2 = x21 + 0x50u;
    int do_first3 = 0;
    int ne0 = 0, ne1 = 0, ne2 = 0;

    if (__builtin_expect(w23_b >= 2u, 1)) {
        ne0 = (m_ld64(m, l0 + 8u) != (uint64_t)l0);
        ne1 = (m_ld64(m, l1 + 8u) != (uint64_t)l1);
        ne2 = (m_ld64(m, l2 + 8u) != (uint64_t)l2);
        if ((ne0 | ne1 | ne2) == 0) {
            return;
        }
        do_first3 = 1;
    } else if (w23_b == 1u) {
        uint32_t l3 = x21 + 0x68u;
        if (m_ld64(m, l3 + 8u) == (uint64_t)l3) {
            return;
        }
    } else {
        uint32_t l3 = x21 + 0x68u;
        ne0 = (m_ld64(m, l0 + 8u) != (uint64_t)l0);
        ne1 = (m_ld64(m, l1 + 8u) != (uint64_t)l1);
        ne2 = (m_ld64(m, l2 + 8u) != (uint64_t)l2);
        int ne3 = (m_ld64(m, l3 + 8u) != (uint64_t)l3);
        if ((ne0 | ne1 | ne2) != 0) {
#ifdef __WIIU__
            uint32_t g0780 = s_got_042d0780;
            if (__builtin_expect(g0780 == 0u, 0)) {
                g0780 = m_ldp32(m, 0x042d0780u);
                s_got_042d0780 = g0780;
            }
            int32_t g140 = (int32_t)m_ld32(m, m_ldp32(m, g0780) + 0x140u);
#else
            int32_t g140 = (int32_t)m_ld32(m, m_ldp32(m, m_ldp32(m, 0x042d0780u)) + 0x140u);
#endif
            do_first3 = (g140 < 2);
        }
        if (!do_first3 && !ne3) {
            return;
        }
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x40ull);
    uint32_t sp8_va   = sp_va + 8u;
    c->sp = (uint64_t)sp_va;

#ifdef __WIIU__
    uint32_t g1b78 = s_got_042d1b78;
    if (__builtin_expect(g1b78 == 0u, 0)) {
        g1b78 = m_ldp32(m, 0x042d1b78u);
        s_got_042d1b78 = g1b78;
    }
    uint64_t ctx58 = m_ld64(m, m_ldp32(m, g1b78) + 0x58u);
#else
    uint64_t ctx58 = m_ld64(m, m_ldp32(m, m_ldp32(m, 0x042d1b78u)) + 0x58u);
#endif
    m_st64(m, sp8_va, ctx58);

    if (do_first3) {
        // Wave O (Cut O2): Merge the 3 per-core buckets into ONE active_nodes[512] scan ->
        // unblocks t22_try_active_list_smp (3-way in Wave Q11!) & emits CMD_CALL_UBO_BATCH!
        int merged_done = t12_0166d670_draw_3lists(c, (uint64_t)self, arg,
                                                   l0, l1, l2, x21, sp8_va);
        if (!merged_done) {
            if (ne0) {
                c->x[0] = (uint64_t)self;
                c->x[1] = (uint64_t)arg;
                c->x[2] = (uint64_t)l0;
                c->x[3] = (uint64_t)x21;
                c->x[4] = (uint64_t)sp8_va;
                FLD_CALL_HLE(c, hle_game_0166d670, 0x0166d670ull, 0x016677ccull);
            }
            if (ne1) {
                c->x[0] = (uint64_t)self;
                c->x[1] = (uint64_t)arg;
                c->x[2] = (uint64_t)l1;
                c->x[3] = (uint64_t)x21;
                c->x[4] = (uint64_t)sp8_va;
                FLD_CALL_HLE(c, hle_game_0166d670, 0x0166d670ull, 0x016677e4ull);
            }
            if (ne2) {
                c->x[0] = (uint64_t)self;
                c->x[1] = (uint64_t)arg;
                c->x[2] = (uint64_t)l2;
                c->x[3] = (uint64_t)x21;
                c->x[4] = (uint64_t)sp8_va;
                FLD_CALL_HLE(c, hle_game_0166d670, 0x0166d670ull, 0x016677fcull);
            }
        }
    }

    if (w23_b <= 1u) {
        uint32_t elem = x21;
        if (do_first3) {
            uint32_t cnt2 = m_ld32(m, self + 0x488u);
            uint32_t arr2 = m_ldp32(m, self + 0x490u);
            elem = (cnt2 > (uint32_t)w22)
                 ? (arr2 + (uint32_t)((int64_t)w22 * 0x4a8ll))
                 : arr2;
        }
        uint32_t l3 = elem + 0x68u;
        if (m_ld64(m, l3 + 8u) != (uint64_t)l3) {
            c->x[0] = (uint64_t)self;
            c->x[1] = (uint64_t)arg;
            c->x[2] = (uint64_t)l3;
            c->x[3] = (uint64_t)x21;
            c->x[4] = (uint64_t)sp8_va;
            FLD_CALL_HLE(c, hle_game_0166d670, 0x0166d670ull, 0x01667838ull);
        }
    }

    c->sp = saved_sp;
#else
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x40ull);
    uint32_t sp8_va   = sp_va + 8u;
    c->sp = (uint64_t)sp_va;

    int do_first3;
    if (pass == 0xdu) {
        int32_t g140 = (int32_t)m_ld32(m, m_ldp32(m, m_ldp32(m, 0x042d0780u)) + 0x140u);
        uint64_t ctx58 = m_ld64(m, m_ldp32(m, m_ldp32(m, 0x042d1b78u)) + 0x58u);
        m_st64(m, sp8_va, ctx58);
        do_first3 = (g140 < 2);
    } else {
        uint64_t ctx58 = m_ld64(m, m_ldp32(m, m_ldp32(m, 0x042d1b78u)) + 0x58u);
        m_st64(m, sp8_va, ctx58);
        do_first3 = (w23_b >= 2u);
    }

    if (do_first3) {
        c->x[0] = (uint64_t)self;
        c->x[1] = (uint64_t)arg;
        c->x[2] = (uint64_t)(x21 + 0x20u);
        c->x[3] = (uint64_t)x21;
        c->x[4] = (uint64_t)sp8_va;
        FLD_CALL_HLE(c, hle_game_0166d670, 0x0166d670ull, 0x016677ccull);

        c->x[0] = (uint64_t)self;
        c->x[1] = (uint64_t)arg;
        c->x[2] = (uint64_t)(x21 + 0x38u);
        c->x[3] = (uint64_t)x21;
        c->x[4] = (uint64_t)sp8_va;
        FLD_CALL_HLE(c, hle_game_0166d670, 0x0166d670ull, 0x016677e4ull);

        c->x[0] = (uint64_t)self;
        c->x[1] = (uint64_t)arg;
        c->x[2] = (uint64_t)(x21 + 0x50u);
        c->x[3] = (uint64_t)x21;
        c->x[4] = (uint64_t)sp8_va;
        FLD_CALL_HLE(c, hle_game_0166d670, 0x0166d670ull, 0x016677fcull);
    }

    if (w23_b <= 1u) {
        uint32_t cnt2 = m_ld32(m, self + 0x488u);
        uint32_t arr2 = m_ldp32(m, self + 0x490u);
        uint32_t elem = (cnt2 > (uint32_t)w22)
                      ? (arr2 + (uint32_t)((int64_t)w22 * 0x4a8ll))
                      : arr2;
        c->x[0] = (uint64_t)self;
        c->x[1] = (uint64_t)arg;
        c->x[2] = (uint64_t)(elem + 0x68u);
        c->x[3] = (uint64_t)x21;
        c->x[4] = (uint64_t)sp8_va;
        FLD_CALL_HLE(c, hle_game_0166d670, 0x0166d670ull, 0x01667838ull);
    }

    c->sp = saved_sp;
#endif
}

// ============================================================================
// 5. 0x025c0760: NPC/Field ground-attribute query (86 insns)
//    Calls our fld_helper_01162dc0 directly; inlines 0x0152b340 (tile ctor),
//    skips 0x0152b3e0 (1-insn ret), inlines 0x01186960->0x0118ef20,
//    0x01186a00->0x0118f700, and 0x01186a20 (*p == 0x1c).
// ============================================================================

ACNH_HOT void hle_game_025c0760(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t tx   = (uint32_t)c->x[0];
    uint32_t ty   = (uint32_t)c->x[1];
    uint32_t ctx  = (uint32_t)c->x[2];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sp_va;

    // Inlined 0x0152b340(sp + 0x10, tx, ty)
    uint32_t tile_va = sp_va + 0x10u;
    uint64_t vt_tile = m_ld64(m, 0x042e4368u) + 0x10ull;
    m_st64(m, tile_va + 0u, vt_tile);
    m_st32(m, tile_va + 8u, tx);
    m_st32(m, tile_va + 0xcu, ty);

    // Zero 4 corner output slots [sp + 0..0xf]
    m_st64(m, sp_va + 0u, 0ull);
    m_st64(m, sp_va + 8u, 0ull);

    uint32_t out0 = sp_va;
    uint32_t out1 = sp_va | 4u;
    uint32_t out2 = sp_va + 8u;
    uint32_t out3 = sp_va + 0xcu;

    uint32_t self = m_ldp32(m, ctx + 8u);
    uint32_t ok   = fld_helper_01162dc0(c, self, tile_va, out0, out1, out2, out3);

    uint32_t ret = 1u;
    if ((ok & 1u) != 0u) {
        uint32_t a[4];
        a[0] = m_ld32(m, out0);
        a[1] = m_ld32(m, out1);
        a[2] = m_ld32(m, out2);
        a[3] = m_ld32(m, out3);

        if (((a[0] | 2u) != 0xau) && ((a[1] | 2u) != 0xau) &&
            ((a[2] | 2u) != 0xau) && ((a[3] | 2u) != 0xau)) {
            int blocked = 0;

            // 4x inlined 0x01186960(out_k) -> 0x0118ef20(*(0x042d3d88), *out_k)
            static const uint64_t k_lr_ef20[4] = {
                0x025c0828ull, 0x025c0834ull, 0x025c0840ull, 0x025c084cull
            };
            for (int i = 0; i < 4; i++) {
                uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d3d88u));
                c->x[0] = (uint64_t)mgr;
                c->x[1] = (uint64_t)m_ld32(m, (i == 1) ? out1 : (sp_va + (uint32_t)(i * 4)));
                fld_call(c, 0x0118ef20ull, k_lr_ef20[i]);
                if (((uint32_t)c->x[0] & 1u) != 0u) {
                    blocked = 1;
                    break;
                }
            }

            // 4x inlined 0x01186a00(out_k) -> 0x0118f700(*(0x042d3d88), *out_k)
            if (!blocked) {
                static const uint64_t k_lr_f700[4] = {
                    0x025c0858ull, 0x025c0864ull, 0x025c0870ull, 0x025c087cull
                };
                for (int i = 0; i < 4; i++) {
                    uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d3d88u));
                    c->x[0] = (uint64_t)mgr;
                    c->x[1] = (uint64_t)m_ld32(m, (i == 1) ? out1 : (sp_va + (uint32_t)(i * 4)));
                    fld_call(c, 0x0118f700ull, k_lr_f700[i]);
                    if (((uint32_t)c->x[0] & 1u) != 0u) {
                        blocked = 1;
                        break;
                    }
                }
            }

            // 4x inlined 0x01186a20(out_k): *out_k == 0x1c
            if (!blocked) {
                if (m_ld32(m, out0) == 0x1cu || m_ld32(m, out1) == 0x1cu ||
                    m_ld32(m, out2) == 0x1cu || m_ld32(m, out3) == 0x1cu) {
                    blocked = 1;
                }
            }

            if (!blocked) {
                ret = 0u;
            }
        }
    }

    // 0x0152b3e0 is a 1-instruction `ret` no-op destructor
    c->sp   = saved_sp;
    c->x[0] = (uint64_t)ret;
}

// ============================================================================
// 6. 0x02951f30 (18 insns, Wave J P2.2): nn::g3d::ShaderProgram::Load
//    Tail-calls 0x028fa680(cmd_ctx, shader_obj, 0x3f) when bits 2/4/3 of +0x34 set.
// ============================================================================

ACNH_HOT void hle_game_02951f30(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint64_t cmd  = c->x[1];
    uint16_t flg  = m_ld16(m, self + 0x34u);
    uint32_t idx;
    if ((flg & 4u) != 0u) {
        idx = 0u;
    } else if ((flg & 0x10u) != 0u) {
        idx = 1u;
    } else if ((flg & 8u) != 0u) {
        idx = 2u;
    } else {
        return;
    }
    uint32_t tbl   = m_ldp32(m, 0x04318ad0u);
    uint32_t base  = m_ldp32(m, self + 0x20u);
    uint64_t off   = m_ld64(m, tbl + (idx << 3));
    uint32_t entry = m_ldp32(m, (uint32_t)((uint64_t)base + off));
    uint64_t prog  = m_ld64(m, entry + 0x68u);
    c->x[0] = cmd;
    c->x[1] = prog;
    c->x[2] = 0x3full;
    FLD_TAILCALL_HLE(c, hle_game_028fa680, 0x028fa680ull);
}

// ============================================================================
// 7. 0x02adf390 (20 insns, Wave J P2.2): gsys::ModelSceneEnv::bindTexture
//    Tail-calls 0x02a2cf90 when [self+0x380] != 0.
// ============================================================================

ACNH_HOT void hle_game_02adf390(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint64_t x1   = c->x[1];
    uint64_t x2   = c->x[2];
    uint64_t p380 = m_ld64(m, self + 0x380u);
    if (p380 == 0ull) return;
    uint32_t x8   = (uint32_t)p380;
    uint32_t x9   = m_ldp32(m, x8 + 0x120u);
    uint64_t x4   = (uint64_t)(m_ld8(m, x8 + 0x2e5u) & 3u);
    uint64_t arg2 = 0ull;
    if ((m_ld8(m, x9 + 8u) & 1u) != 0u) {
        uint64_t p40 = m_ld64(m, x9 + 0x40u);
        if (p40 != 0ull) {
            arg2 = p40 + x4 * 0x48ull;
        }
    }
    c->x[0] = x1;
    c->x[1] = x2;
    c->x[2] = arg2;
    c->x[3] = m_ld64(m, x9 + 0x60u);
    c->x[4] = x4;
    FLD_TAILCALL_HLE(c, hle_game_02a2cf90, 0x02a2cf90ull);
}

// ============================================================================
// 8. 0x02adcbf0 (118 insns, Wave J P2.2): gsys::ModelMaterial::apply
//    Direct-calls hle_game_02951f30, hle_game_02adf390, hle_game_01661000,
//    hle_game_029d9dc0, and inlines UBO alignment vfn+0x20 (0x029dad00 / 0x029c4910).
// ============================================================================

ACNH_HOT void hle_game_02adcbf0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t x2   = (uint32_t)c->x[2];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)sp_va;

    uint64_t x24_64 = m_ld64(m, x2 + 8u);
    uint32_t x24    = (uint32_t)x24_64;
    m_st64(m, self + 0x1c8u, x24_64);

    c->x[0] = m_ld64(m, x2);
    c->x[1] = m_ld64(m, self + 0x18u) + 8ull;
    FLD_CALL_HLE(c, hle_game_02951f30, 0x02951f30ull, 0x02adcc28ull);

    uint32_t id0 = m_ld32(m, x24);
    if (id0 != m_ld32(m, self + 0x148u)) {
        m_st32(m, self + 0x148u, id0);
        m_st32(m, self + 0x158u, m_ld32(m, x24 + 0x9cu));
        m_st32(m, self + 0x160u, m_ld32(m, x24 + 0xa4u));

        uint32_t loc94_va = x24 + 0x94u;
        uint32_t locb8_va = x24 + 0xb8u;
        uint32_t loc94    = m_ld32(m, loc94_va);
        if (m_ld32(m, self + 0x150u) != loc94) {
            uint32_t ubo     = m_ldp32(m, self + 0x28u);
            uint64_t cmd_ctx = m_ld64(m, self + 0x18u);
            m_st32(m, self + 0x150u, loc94);
            fld_bind_ubo_01661000(c, ubo, cmd_ctx, sp_va + 8u, loc94_va,
                                  0x02adcd70ull, 0x02adcd88ull, 0x02adcdb4ull);
        }

        uint32_t locb8 = m_ld32(m, locb8_va);
        if (m_ld32(m, self + 0x174u) != locb8) {
            c->x[0] = m_ld64(m, self + 0x10u);
            c->x[1] = m_ld64(m, self + 0x18u);
            c->x[2] = (uint64_t)locb8_va;
            m_st32(m, self + 0x174u, locb8);
            FLD_CALL_HLE(c, hle_game_02adf390, 0x02adf390ull, 0x02adcdd4ull);
        }

        uint32_t loca8 = m_ld32(m, x24 + 0xa8u);
        if (m_ld32(m, self + 0x164u) != loca8) {
            m_st32(m, self + 0x164u, loca8);
            m_st8(m, self + 0x34u, 0xffu);
        }
    }

    uint32_t id4 = m_ld32(m, x24 + 4u);
    if (id4 != m_ld32(m, self + 0x40u)) {
        m_st32(m, self + 0x40u, id4);
        uint32_t mask = m_ld32(m, x24 + 0xcu) & 0x1fffffffu;
        while (mask != 0u) {
            uint32_t i = (uint32_t)__builtin_ctz(mask);
            mask &= mask - 1u;
            c->x[0] = m_ld64(m, self + 0x48u + (i << 3));
            c->x[1] = m_ld64(m, self + 0x18u);
            c->x[2] = (uint64_t)(x24 + 0x10u + (i << 2));
            c->x[3] = 0ull;
            c->x[4] = 1ull;
            FLD_CALL_HLE(c, hle_game_029d9dc0, 0x029d9dc0ull, 0x02adcce4ull);
        }

        uint32_t loc88 = m_ld32(m, x24 + 0x88u);
        if (m_ld32(m, self + 0x188u) != loc88) {
            m_st32(m, self + 0x188u, loc88);
            m_st64(m, self + 0x190u, 0ull);
        }

        uint32_t loc8c = m_ld32(m, x24 + 0x8cu);
        if (m_ld32(m, self + 0x18cu) != loc8c) {
            m_st32(m, self + 0x18cu, loc8c);
            m_st64(m, self + 0x198u, 0ull);
        }
    }

    c->sp = saved_sp;
}

// ============================================================================
// 9. 0x02adf3e0 (1,086L Tier-1, Wave J P2.1): gsys::ModelSceneEnv::updateFogUBO
//    - Replaces >40 dead vfn+0x20 (0x029c4910/0x029dad00) indirect calls with one upfront check.
//    - Inlines 9-insn Color4f scale leaf 0x029a60a0 (0-ULP FP_CONTRACT OFF).
//    - Direct-calls hle_game_029daa30, hle_game_029dab90, and hle_game_029c3a70.
// ============================================================================

ACNH_ALWAYS_INLINE void fld_scale_color4f(uint8_t *m, uint32_t dst_va, uint32_t src_va, float s) {
    m_stf32(m, dst_va + 0u,  m_ldf32(m, src_va + 0u)  * s);
    m_stf32(m, dst_va + 4u,  m_ldf32(m, src_va + 4u)  * s);
    m_stf32(m, dst_va + 8u,  m_ldf32(m, src_va + 8u)  * s);
    m_stf32(m, dst_va + 12u, m_ldf32(m, src_va + 12u) * s);
}

ACNH_ALWAYS_INLINE void fld_store_default_color(uint8_t *m, uint32_t dst_va) {
    m_st64(m, dst_va + 0u, 0ull);
    m_st64(m, dst_va + 8u, 0x3f80000000000000ull);
}

static void fld_ensure_rtti_guard(Cpu *c, uint32_t guard_got, uint32_t ti_got,
                                  uint64_t lr_acq, uint64_t lr_rel) {
    uint8_t *m = c->mem;
    uint32_t guard_va = m_ldp32(m, guard_got);
    if (__builtin_expect((m_ld8(m, guard_va) & 1u) != 0u, 1)) {
        return;
    }
    c->x[0] = (uint64_t)guard_va;
    fld_call(c, 0x0320e3e0ull, lr_acq);
    if ((uint32_t)c->x[0] != 0u) {
        uint64_t vt = (uint64_t)m_ldp32(m, 0x042e7dd8u) + 0x10ull;
        m_st64(m, m_ldp32(m, ti_got), vt);
        c->x[0] = (uint64_t)guard_va;
        fld_call(c, 0x0320e3f0ull, lr_rel);
    }
}

static uint64_t fld_env_lookup_rtti(Cpu *c, uint64_t grp, uint32_t type_got,
                                    uint32_t elem_idx, uint32_t guard_got, uint32_t ti_got,
                                    uint64_t lr_acq, uint64_t lr_rel, uint64_t lr_rtti) {
    const uint8_t *m = c->mem;
    int64_t  ti   = (int64_t)(int16_t)m_ld16(m, m_ldp32(m, m_ldp32(m, type_got)));
    uint64_t tbl  = m_ld64(m, (uint32_t)grp + 0x20u);
    uint32_t cnt  = m_ld32(m, (uint32_t)grp + 0x18u);
    uint64_t ent  = (cnt > (uint32_t)ti) ? (tbl + ((uint64_t)ti << 2)) : tbl;
    uint32_t num  = m_ld16(m, (uint32_t)ent + 2u);
    uint64_t obj  = 0ull;
    if (num > elem_idx) {
        uint32_t base = m_ld16(m, (uint32_t)ent);
        uint64_t ptrs = m_ld64(m, (uint32_t)grp + 0x30u);
        obj = m_ld64(m, (uint32_t)(ptrs + (((uint64_t)base + (uint64_t)elem_idx) << 3)));
    }
    fld_ensure_rtti_guard(c, guard_got, ti_got, lr_acq, lr_rel);
    if (obj != 0ull) {
        uint64_t vfn48 = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x48u);
        c->x[0] = obj;
        c->x[1] = (uint64_t)m_ldp32(m, ti_got);
        fld_call(c, vfn48, lr_rtti);
        if ((c->x[0] & 1ull) == 0ull) {
            obj = 0ull;
        }
    }
    return obj;
}

static void fld_fog_ubo_write(Cpu *c, uint32_t x19, uint32_t slot, uint64_t src_va,
                              int skip_v20, uint64_t lr1, uint64_t lr2, uint64_t lr3) {
    const uint8_t *m = c->mem;
    uint64_t ubo_buf = m_ld64(m, x19 + 0x10u);
    if (__builtin_expect(!skip_v20, 0)) {
        uint64_t vfn1 = m_ld64(m, m_ldp32(m, x19) + 0x20u);
        c->x[0] = (uint64_t)x19;
        fld_call(c, vfn1, lr1);
        uint64_t vfn2 = m_ld64(m, m_ldp32(m, x19) + 0x20u);
        c->x[0] = (uint64_t)x19;
        fld_call(c, vfn2, lr2);
    }
    c->x[0] = (uint64_t)x19;
    c->x[1] = ubo_buf;
    c->x[2] = (uint64_t)slot;
    c->x[3] = src_va;
    c->x[4] = 0ull;
    c->x[5] = 1ull;
    FLD_CALL_HLE(c, hle_game_029daa30, 0x029daa30ull, lr3);
}

ACNH_ALWAYS_INLINE uint64_t fld_dir_vec3_addr(const uint8_t *m, uint32_t self, uint32_t obj,
                                              uint32_t cnt_off, uint32_t ptr_off) {
    uint32_t b8  = (uint32_t)m_ld8(m, self + 8u);
    uint32_t cnt = m_ld32(m, obj + cnt_off);
    uint64_t arr = m_ld64(m, obj + ptr_off);
    return (cnt > b8) ? (arr + (uint64_t)b8 * 12ull) : arr;
}

ACNH_HOT void hle_game_02adf3e0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t w21  = (uint32_t)c->x[1];

    if (w21 == 0xffffffffu) {
        c->x[0] = m_ld64(m, self + 0x390u);
        return;
    }

    uint64_t arr390 = m_ld64(m, self + 0x390u);
    uint32_t cnt388 = m_ld32(m, self + 0x388u);
    uint64_t x19_64 = (cnt388 > w21)
                    ? (arr390 + (uint64_t)((int64_t)(int32_t)w21 * 0xb8ll))
                    : arr390;
    uint32_t x19    = (uint32_t)x19_64;
    uint8_t  flg    = m_ld8(m, x19 + 0xb0u);
    if ((flg & 1u) == 0u) {
        c->x[0] = x19_64;
        return;
    }
    m_st8(m, x19 + 0xb0u, (uint8_t)(flg & 0xfeu));

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0xa0ull);
    c->sp = (uint64_t)sp32;

    uint32_t env_mgr = m_ldp32(m, self + 0x310u);
    uint64_t x25     = 0ull;
    if (m_ld32(m, env_mgr + 0x1e8u) > w21) {
        uint64_t arr = m_ld64(m, env_mgr + 0x1f0u);
        x25 = m_ld64(m, (uint32_t)(arr + ((uint64_t)(int64_t)(int32_t)w21 << 3)));
    }

    // Single upfront check for dead side-effect-free vfn+0x20 (0x029c4910 or 0x029dad00)
    uint64_t vt20    = m_ld64(m, m_ldp32(m, x19) + 0x20u);
    int      skip_v20 = (vt20 == 0x029c4910ull || vt20 == 0x029dad00ull);

    // ---- Section A: DirectionalLight[0] (slots 4, 0x20, 5, 6, 7) ----
    uint64_t dl0 = fld_env_lookup_rtti(c, x25, 0x042e8520u, 0u, 0x042e8528u, 0x042e8530u,
                                       0x02adf69cull, 0x02adf6c4ull, 0x02adf4e4ull);
    if (dl0 != 0ull && m_ld8(m, (uint32_t)dl0 + 0x58u) != 0u) {
        uint32_t o  = (uint32_t)dl0;
        float    s8 = m_ldf32(m, o + 0x1a0u);
        fld_scale_color4f(m, sp32 + 0x18u, o + 0x128u, s8);
        fld_scale_color4f(m, sp32 + 0x08u, o + 0x150u, s8);

        fld_fog_ubo_write(c, x19, 4u, fld_dir_vec3_addr(m, self, o, 0x1f0u, 0x1f8u),
                          skip_v20, 0x02adf558ull, 0x02adf568ull, 0x02adf584ull);
        fld_fog_ubo_write(c, x19, 0x20u, fld_dir_vec3_addr(m, self, o, 0x200u, 0x208u),
                          skip_v20, 0x02adf5b0ull, 0x02adf5c0ull, 0x02adf5dcull);
        m_st32(m, sp32 + 0x3cu, m_ld32(m, o + 0x1a0u));
        fld_fog_ubo_write(c, x19, 5u, (uint64_t)(sp32 + 0x3cu),
                          skip_v20, 0x02adf5f4ull, 0x02adf604ull, 0x02adf624ull);
        fld_fog_ubo_write(c, x19, 6u, (uint64_t)(sp32 + 0x18u),
                          skip_v20, 0x02adf638ull, 0x02adf648ull, 0x02adf664ull);
        fld_fog_ubo_write(c, x19, 7u, (uint64_t)(sp32 + 0x08u),
                          skip_v20, 0x02adf678ull, 0x02adf688ull, 0x02adf754ull);
    } else {
        fld_store_default_color(m, sp32 + 0x18u);
        fld_fog_ubo_write(c, x19, 6u, (uint64_t)(sp32 + 0x18u),
                          skip_v20, 0x02adf6e4ull, 0x02adf6f4ull, 0x02adf710ull);
        fld_store_default_color(m, sp32 + 0x18u);
        fld_fog_ubo_write(c, x19, 7u, (uint64_t)(sp32 + 0x18u),
                          skip_v20, 0x02adf728ull, 0x02adf738ull, 0x02adf754ull);
    }

    // ---- Section B: DirectionalLight[1] (slots 8, 0x21, 9, 0xa) ----
    uint64_t dl1 = fld_env_lookup_rtti(c, x25, 0x042e8520u, 1u, 0x042e8528u, 0x042e8530u,
                                       0x02adf940ull, 0x02adf968ull, 0x02adf7c0ull);
    if (dl1 != 0ull && m_ld8(m, (uint32_t)dl1 + 0x58u) != 0u) {
        uint32_t o  = (uint32_t)dl1;
        float    s8 = m_ldf32(m, o + 0x1a0u);
        fld_scale_color4f(m, sp32 + 0x18u, o + 0x128u, s8);
        fld_scale_color4f(m, sp32 + 0x08u, o + 0x150u, s8);

        fld_fog_ubo_write(c, x19, 8u, fld_dir_vec3_addr(m, self, o, 0x1f0u, 0x1f8u),
                          skip_v20, 0x02adf840ull, 0x02adf850ull, 0x02adf86cull);
        fld_fog_ubo_write(c, x19, 0x21u, fld_dir_vec3_addr(m, self, o, 0x200u, 0x208u),
                          skip_v20, 0x02adf898ull, 0x02adf8a8ull, 0x02adf8c4ull);
        fld_fog_ubo_write(c, x19, 9u, (uint64_t)(sp32 + 0x18u),
                          skip_v20, 0x02adf8d8ull, 0x02adf8e8ull, 0x02adf904ull);
        fld_fog_ubo_write(c, x19, 0xau, (uint64_t)(sp32 + 0x08u),
                          skip_v20, 0x02adf918ull, 0x02adf928ull, 0x02adf9f8ull);
    } else {
        fld_store_default_color(m, sp32 + 0x18u);
        fld_fog_ubo_write(c, x19, 9u, (uint64_t)(sp32 + 0x18u),
                          skip_v20, 0x02adf988ull, 0x02adf998ull, 0x02adf9b4ull);
        fld_store_default_color(m, sp32 + 0x18u);
        fld_fog_ubo_write(c, x19, 0xau, (uint64_t)(sp32 + 0x18u),
                          skip_v20, 0x02adf9ccull, 0x02adf9dcull, 0x02adf9f8ull);
    }

    // ---- Section C: AmbientLight[0] (slot 0) ----
    uint64_t amb = fld_env_lookup_rtti(c, x25, 0x04319e18u, 0u, 0x04319e08u, 0x04319e10u,
                                       0x02adfaacull, 0x02adfad4ull, 0x02adfa74ull);
    if (amb != 0ull && m_ld8(m, (uint32_t)amb + 0x58u) != 0u) {
        uint32_t o = (uint32_t)amb;
        fld_scale_color4f(m, sp32 + 0x18u, o + 0x128u, m_ldf32(m, o + 0x150u));
    } else {
        fld_store_default_color(m, sp32 + 0x18u);
    }
    fld_fog_ubo_write(c, x19, 0u, (uint64_t)(sp32 + 0x18u),
                      skip_v20, 0x02adfaf4ull, 0x02adfb04ull, 0x02adfb20ull);

    // ---- Section D: HemisphereLight[0] (slots 1, 2, 3, 0x1f) ----
    uint64_t hemi = fld_env_lookup_rtti(c, x25, 0x042e7dc0u, 0u, 0x042e7dc8u, 0x042e7dd0u,
                                        0x02adfd04ull, 0x02adfd2cull, 0x02adfb9cull);
    if (hemi != 0ull && m_ld8(m, (uint32_t)hemi + 0x58u) != 0u) {
        uint32_t o  = (uint32_t)hemi;
        float    s8 = m_ldf32(m, o + 0x178u);
        fld_scale_color4f(m, sp32 + 0x18u, o + 0x128u, s8);
        fld_scale_color4f(m, sp32 + 0x08u, o + 0x150u, s8);

        fld_fog_ubo_write(c, x19, 1u, (uint64_t)(sp32 + 0x18u),
                          skip_v20, 0x02adfbf4ull, 0x02adfc04ull, 0x02adfc20ull);
        fld_fog_ubo_write(c, x19, 2u, (uint64_t)(sp32 + 0x08u),
                          skip_v20, 0x02adfc34ull, 0x02adfc44ull, 0x02adfc60ull);
        fld_fog_ubo_write(c, x19, 3u, fld_dir_vec3_addr(m, self, o, 0x1a8u, 0x1b0u),
                          skip_v20, 0x02adfc90ull, 0x02adfca0ull, 0x02adfcbcull);
        fld_fog_ubo_write(c, x19, 0x1fu, hemi + 0x198ull,
                          skip_v20, 0x02adfcd4ull, 0x02adfce4ull, 0x02adfdbcull);
    } else {
        fld_store_default_color(m, sp32 + 0x18u);
        fld_fog_ubo_write(c, x19, 1u, (uint64_t)(sp32 + 0x18u),
                          skip_v20, 0x02adfd4cull, 0x02adfd5cull, 0x02adfd78ull);
        fld_store_default_color(m, sp32 + 0x18u);
        fld_fog_ubo_write(c, x19, 2u, (uint64_t)(sp32 + 0x18u),
                          skip_v20, 0x02adfd90ull, 0x02adfda0ull, 0x02adfdbcull);
    }

    // ---- Section E: 4 Fog layers (0x0b, 0x10, 0x15, 0x1a) via 0x02addf10 ----
    int32_t  i78     = (int32_t)(int16_t)m_ld16(m, x19 + 0x78u);
    uint32_t s8_bits = 0u;
    uint64_t x24_env = x25;
    if (i78 != -1) {
        int32_t i7a = (int32_t)(int16_t)m_ld16(m, x19 + 0x7au);
        if (i7a != -1) {
            uint32_t mgr = m_ldp32(m, self + 0x310u);
            uint32_t cnt = m_ld32(m, mgr + 0x1e8u);
            if (cnt > (uint32_t)i78) {
                uint64_t arr = m_ld64(m, mgr + 0x1f0u);
                x25 = m_ld64(m, (uint32_t)(arr + ((uint64_t)(int64_t)i78 << 3)));
            } else {
                x25 = 0ull;
            }
            if (cnt > (uint32_t)i7a) {
                uint64_t arr = m_ld64(m, mgr + 0x1f0u);
                x24_env = m_ld64(m, (uint32_t)(arr + ((uint64_t)(int64_t)i7a << 3)));
            } else {
                x24_env = 0ull;
            }
            s8_bits = m_ld32(m, x19 + 0x7cu);
        }
    }

    static const uint32_t k_fog_slots[4] = { 0x0bu, 0x10u, 0x15u, 0x1au };
    static const uint32_t k_fog_s1[4]    = { 0u, 0u, 0x3f800000u, 0u };
    static const uint64_t k_fog_lr[4][7] = {
        { 0x02adff24ull, 0x02adff4cull, 0x02adfea0ull, 0x02adff60ull, 0x02adff88ull, 0x02adff0cull, 0x02adffa8ull },
        { 0x02ae00a0ull, 0x02ae00c8ull, 0x02ae0014ull, 0x02ae00dcull, 0x02ae0104ull, 0x02ae0088ull, 0x02ae0124ull },
        { 0x02ae021cull, 0x02ae0244ull, 0x02ae0190ull, 0x02ae0258ull, 0x02ae0280ull, 0x02ae0204ull, 0x02ae02a0ull },
        { 0x02ae0398ull, 0x02ae03c0ull, 0x02ae030cull, 0x02ae03d4ull, 0x02ae03fcull, 0x02ae0380ull, 0x02ae041cull },
    };

    for (uint32_t k = 0u; k < 4u; k++) {
        uint64_t fog_a = fld_env_lookup_rtti(c, x25, 0x042e7de0u, k, 0x042e7de8u, 0x042e7df0u,
                                             k_fog_lr[k][0], k_fog_lr[k][1], k_fog_lr[k][2]);
        uint64_t fog_b = fld_env_lookup_rtti(c, x24_env, 0x042e7de0u, k, 0x042e7de8u, 0x042e7df0u,
                                             k_fog_lr[k][3], k_fog_lr[k][4], k_fog_lr[k][5]);
        memset(c->v[0].b, 0, 16);
        le_st32(c->v[0].b, s8_bits);
        memset(c->v[1].b, 0, 16);
        le_st32(c->v[1].b, k_fog_s1[k]);
        c->x[0] = fog_a;
        c->x[1] = fog_b;
        c->x[2] = x19_64;
        c->x[3] = (uint64_t)k_fog_slots[k];
        FLD_CALL_HLE(c, hle_game_02addf10, 0x02addf10ull, k_fog_lr[k][6]);
    }

    // ---- Section F: Custom callback + slot 0x22 via hle_game_029dab90 ----
    uint64_t cb_buf = m_ld64(m, x19 + 0x80u);
    if (cb_buf != 0ull) {
        m_st32(m, sp32 + 0x18u, (uint32_t)m_ld8(m, self + 8u));
        m_st32(m, sp32 + 0x1cu, w21);
        m_st64(m, sp32 + 0x20u, cb_buf);
        m_st64(m, sp32 + 0x28u, m_ld64(m, self + 0x310u));

        uint32_t cb_this = x19 + 0x90u;
        uint64_t cb_fn   = m_ld64(m, m_ldp32(m, cb_this));
        c->x[0] = (uint64_t)cb_this;
        c->x[1] = (uint64_t)(sp32 + 0x18u);
        fld_call(c, cb_fn, 0x02ae0448ull);

        uint64_t src80   = m_ld64(m, x19 + 0x80u);
        uint32_t sz88    = m_ld32(m, x19 + 0x88u);
        uint64_t ubo_buf = m_ld64(m, x19 + 0x10u);
        if (__builtin_expect(!skip_v20, 0)) {
            uint64_t vfn1 = m_ld64(m, m_ldp32(m, x19) + 0x20u);
            c->x[0] = x19_64;
            fld_call(c, vfn1, 0x02ae0464ull);
            uint64_t vfn2 = m_ld64(m, m_ldp32(m, x19) + 0x20u);
            c->x[0] = x19_64;
            fld_call(c, vfn2, 0x02ae0474ull);
        }
        c->x[0] = x19_64;
        c->x[1] = ubo_buf;
        c->x[2] = 0x22ull;
        c->x[3] = src80;
        c->x[4] = 0ull;
        c->x[5] = 1ull;
        c->x[6] = (uint64_t)sz88;
        FLD_CALL_HLE(c, hle_game_029dab90, 0x029dab90ull, 0x02ae0494ull);
    }

    // ---- Section G: Final GPU memory pool cache flush via hle_game_029c3a70 ----
    uint32_t w20_idx = (uint32_t)m_ld16(m, x19 + 0x3au) * (uint32_t)m_ld8(m, x19 + 0x39u);
    uint32_t sz30    = m_ld32(m, x19 + 0x30u);
    uint64_t vfn_al  = m_ld64(m, m_ldp32(m, x19) + 0x20u);
    uint32_t aligned;
    if (__builtin_expect(vfn_al == 0x029c4910ull, 1)) {
        uint32_t a = m_ld32(m, x19 + 0x7cu);
        aligned = (sz30 + a - 1u) & (0u - a);
    } else if (vfn_al == 0x029dad00ull) {
        aligned = (sz30 + 0xffu) & ~0xffu;
    } else {
        c->x[0] = x19_64;
        fld_call(c, vfn_al, 0x02ae04b4ull);
        uint32_t a1 = (uint32_t)c->x[0];
        uint64_t vfn_al2 = m_ld64(m, m_ldp32(m, x19) + 0x20u);
        c->x[0] = x19_64;
        fld_call(c, vfn_al2, 0x02ae04ccull);
        uint32_t a2 = (uint32_t)c->x[0];
        aligned = (sz30 + a1 - 1u) & (0u - a2);
    }

    uint32_t off18 = m_ld32(m, x19 + 0x18u) + w20_idx * aligned;
    uint32_t hi1c  = m_ld32(m, x19 + 0x1cu);
    uint64_t p20   = m_ld64(m, x19 + 0x20u);
    uint64_t p28   = m_ld64(m, x19 + 0x28u);
    m_st32(m, sp32 + 0x18u, off18);
    m_st32(m, sp32 + 0x1cu, hi1c);
    m_st64(m, sp32 + 0x20u, p20);
    m_st64(m, sp32 + 0x28u, p28);
    c->x[0] = (uint64_t)(sp32 + 0x18u);
    c->x[1] = (uint64_t)m_ld32(m, x19 + 0x30u);
    FLD_CALL_HLE(c, hle_game_029c3a70, 0x029c3a70ull, 0x02ae04f4ull);

    c->sp   = saved_sp;
    c->x[0] = x19_64;
}

// ============================================================================
// Registration table
// ============================================================================

static const GameHotHleEntry g_game_hot_hle_t13_fld_table[] = {
    { 0x01162dc0u, hle_game_01162dc0, "game_01162dc0_field_ground4_sampler" },
    { 0x0176d7e0u, hle_game_0176d7e0, "game_0176d7e0_env_ubo_uploader" },
    { 0x02adc4e0u, hle_game_02adc4e0, "game_02adc4e0_gsys_IModelProcedural_draw" },
    { 0x01667700u, hle_game_01667700, "game_01667700_field_draw_list_wrapper" },
    { 0x025c0760u, hle_game_025c0760, "game_025c0760_npc_field_ground_query" },
    { 0x02951f30u, hle_game_02951f30, "game_02951f30_g3d_ShaderProgram_load" },
    { 0x02adf390u, hle_game_02adf390, "game_02adf390_ModelSceneEnv_bindTex" },
    { 0x02adcbf0u, hle_game_02adcbf0, "game_02adcbf0_gsys_ModelMaterial_apply" },
    { 0x02adf3e0u, hle_game_02adf3e0, "game_02adf3e0_ModelSceneEnv_updateFogUBO" },
};

const GameHotHleEntry *game_hot_hle_t13_fld_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t13_fld_table) /
                                sizeof(g_game_hot_hle_t13_fld_table[0]));
    }
    return g_game_hot_hle_t13_fld_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t13_fld_register(void) {
    s_va_nvnCommandBufferCallCommands = (uint32_t)hle_register(
        "nvnCommandBufferCallCommands", hle_nvnCommandBufferCallCommands);
    s_va_nvnCommandBufferBindUniformBuffer = (uint32_t)hle_register(
        "nvnCommandBufferBindUniformBuffer", hle_nvnCommandBufferBindUniformBuffer);
#ifdef __WIIU__
    s_got_042d0780 = 0u;
    s_got_042d1b78 = 0u;
#endif

    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t13_fld_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
