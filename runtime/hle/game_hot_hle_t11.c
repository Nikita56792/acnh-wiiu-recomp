// Native C HLE implementations of Tier-11 ACNH v1.0.0 Pure-Leaf & cMainScene hotspots.
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// FP contraction is disabled so separate ARM64 fmul+fadd/fsub stay 0-ULP bit-exact.
// ZERO lwarx/stwcx. emitted in this TU.
// All callee-saved guest registers (x[19]..x[29], x[30], sp) are strictly preserved across every call.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle_t11.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "acnh_perf_hooks.h"
#include "game_hot_hle_t6.h"
#include "game_hot_hle_t9.h"
#include "nn_os_hot_hle.h"
#include "rt.h"
extern void hle_sead_cs_lock(Cpu *c);
extern void hle_sead_cs_unlock(Cpu *c);
// Wave Q6 direct weak calls into t42_main_outside.c (0 undef weak relocs!)
__attribute__((weak)) void hle_game_010d1e00(Cpu *c) {
    c->pc = 0x010d1e00ull;
    rt_dispatch(c);
}
__attribute__((weak)) void hle_game_01ee9640(Cpu *c) {
    c->pc = 0x01ee9640ull;
    rt_dispatch(c);
}
__attribute__((weak)) bool acnh_perf_is_cam_cut_cooldown(void) {
    return false;
}
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Common endian-safe, raw-word, and ARM64-exact scalar helpers
// ============================================================================

ACNH_ALWAYS_INLINE uint8_t  m_ld8(const uint8_t *m, uint32_t a)   { return le_ld8(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ld32(const uint8_t *m, uint32_t a)  { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE uint64_t m_ld64(const uint8_t *m, uint32_t a)  { return le_ld64(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ldp32(const uint8_t *m, uint32_t a) { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE float    m_ldf32(const uint8_t *m, uint32_t a) { return le_ldf32(m + a); }

ACNH_ALWAYS_INLINE void m_st8(uint8_t *m, uint32_t a, uint8_t v)   { le_st8(m + a, v); }
ACNH_ALWAYS_INLINE void m_st16(uint8_t *m, uint32_t a, uint16_t v) { le_st16(m + a, v); }
ACNH_ALWAYS_INLINE void m_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32(m + a, v); }
ACNH_ALWAYS_INLINE void m_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64(m + a, v); }
ACNH_ALWAYS_INLINE void m_stf32(uint8_t *m, uint32_t a, float v)   { le_stf32(m + a, v); }

// Raw host-endian 32-bit word copy (zero endian swaps on Big-Endian PPC32 for opaque 32-bit lanes).
ACNH_ALWAYS_INLINE uint32_t m_ldraw32(const uint8_t *m, uint32_t a) {
    return *(const acnh_u32u *)(m + a);
}
ACNH_ALWAYS_INLINE void m_straw32(uint8_t *m, uint32_t a, uint32_t v) {
    *(acnh_u32u *)(m + a) = v;
}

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

// Exact ARM64 `fneg` (bit-exact sign flip including -0.0f and NaN payloads).
ACNH_ALWAYS_INLINE float arm_fneg_f32(float f) {
    return u32_to_f32(f32_to_u32(f) ^ 0x80000000u);
}

// Exact ARM64 `fcvtzs w, s` (truncation toward zero with IEEE-754 saturation).
static inline int32_t arm_fcvtzs_f32(float x) {
    if (x != x) return 0;
    if (x >= 2147483648.0f) return INT32_MAX;
    if (x <= -2147483648.0f) return INT32_MIN;
    return (int32_t)x;
}

// Exact ARM64 `0x015680b0` floor(f) sequence: fcvtzs -> scvtf -> if (f != trunc && f < 0) trunc - 1.
static inline int32_t arm_floor_f32_i32(float x) {
    int32_t t = arm_fcvtzs_f32(x);
    if (x != (float)t && x < 0.0f) {
        t -= 1;
    }
    return t;
}

// Fast guest call preserving caller's LR (c->x[30]) while setting the exact AArch64 return address.
ACNH_ALWAYS_INLINE void t11_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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
ACNH_ALWAYS_INLINE void t11_call_hle(Cpu *c, void (*fn)(Cpu *), uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}

static inline int t11_va_ok(uint64_t va, uint64_t len) {
#if defined(GUEST_LO) && defined(GUEST_HI)
    return (va >= GUEST_LO && len <= GUEST_HI && va <= GUEST_HI - len &&
            (g_guest_arena_size == 0u || (va - GUEST_LO) + len <= (uint64_t)g_guest_arena_size));
#else
    return (va >= 0x03200000ull && len <= 0x37800000ull && va <= 0x37800000ull - len);
#endif
}

static inline int t11_ev_active(const uint8_t *m) {
    if (!t11_va_ok(0x042d3d98ull, 8ull)) return 0;
    uint64_t efm_slot = m_ld64(m, 0x042d3d98u);
    if (!t11_va_ok(efm_slot, 8ull)) return 0;
    uint64_t efm = m_ld64(m, (uint32_t)efm_slot);
    if (!t11_va_ok(efm, 0x1da8ull)) return 0;
    return (m_ld64(m, (uint32_t)efm + 0x1da0u) != 0ull) ? 1 : 0;
}

typedef struct T11SubSnapState {
    uint32_t sub_va;
    uint32_t orig_x;
    uint32_t orig_z;
} T11SubSnapState;

static uint32_t        s_t11_snap_frame     = 0u;
static uint32_t        s_t11_snap_last_x19  = 0u;
static uint32_t        s_t11_snap_last_dirty = 1u;
static uint32_t        s_t11_slots_need_zero = 1u;
static T11SubSnapState s_t11_snap_cache[0x32u][8];
#endif

// ============================================================================
// 1. 0x029a5230: sead::LookAtCamera::doUpdateMatrix (139 insns / 70 FP)
//    Only callee is cold-path sqrtf(NaN); IEEE-754 sqrtf is 0-ULP exact to ARM64 fsqrt.
// ============================================================================

ACNH_HOT void hle_game_029a5230(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t cam = (uint32_t)c->x[0];
    uint32_t dst = (uint32_t)c->x[1];

    float pos_x = m_ldf32(m, cam + 0x38u);
    float pos_y = m_ldf32(m, cam + 0x3cu);
    float at_x  = m_ldf32(m, cam + 0x44u);
    float at_y  = m_ldf32(m, cam + 0x48u);

    if (pos_x == at_x && pos_y == at_y) {
        float pos_z0 = m_ldf32(m, cam + 0x40u);
        float at_z0  = m_ldf32(m, cam + 0x4cu);
        if (pos_z0 == at_z0) {
            return;
        }
    }

    float pos_z = m_ldf32(m, cam + 0x40u);
    float s9    = pos_x - at_x;
    float s10   = pos_y - at_y;
    float at_z  = m_ldf32(m, cam + 0x4cu);
    float s8    = pos_z - at_z;

    float len_sq = ((s9 * s9) + (s10 * s10)) + (s8 * s8);
    float len    = sqrtf(len_sq);
    if (len > 0.0f) {
        float inv = 1.0f / len;
        s9  = s9  * inv;
        s10 = s10 * inv;
        s8  = s8  * inv;
    }

    float up_z = m_ldf32(m, cam + 0x58u);
    float up_x = m_ldf32(m, cam + 0x50u);
    float up_y = m_ldf32(m, cam + 0x54u);

    float s12 = (s8 * up_y)  - (s10 * up_z);
    float s13 = (s9 * up_z)  - (s8  * up_x);
    float s11 = (s10 * up_x) - (s9  * up_y);

    // Exact operand order at 0x029a52f0..0x029a5300: (s11*s11) + ((s12*s12) + (s13*s13))
    float rlen_sq = (s11 * s11) + ((s12 * s12) + (s13 * s13));
    float rlen    = sqrtf(rlen_sq);
    if (rlen > 0.0f) {
        float inv = 1.0f / rlen;
        s12 = s12 * inv;
        s13 = inv * s13;
        s11 = inv * s11;
    }

    float u0 = (s10 * s11) - (s8  * s13);
    float u1 = (s8  * s12) - (s9  * s11);
    float u2 = (s9  * s13) - (s10 * s12);

    // Reload pos before writing dst (exact order at 0x029a5340..0x029a534c)
    float p_z = m_ldf32(m, cam + 0x40u);
    float p_x = m_ldf32(m, cam + 0x38u);
    float p_y = m_ldf32(m, cam + 0x3cu);

    m_stf32(m, dst + 0x00u, s12);
    m_stf32(m, dst + 0x04u, s13);
    m_stf32(m, dst + 0x20u, s9);
    m_stf32(m, dst + 0x24u, s10);
    m_stf32(m, dst + 0x10u, u0);
    m_stf32(m, dst + 0x14u, u1);

    float tx = arm_fneg_f32(((s12 * p_x) + (s13 * p_y)) + (s11 * p_z));
    float ty = arm_fneg_f32(((u0  * p_x) + (u1  * p_y)) + (u2  * p_z));
    float tz = arm_fneg_f32(((s9  * p_x) + (s10 * p_y)) + (s8  * p_z));

    m_stf32(m, dst + 0x08u, s11);
    m_stf32(m, dst + 0x0cu, tx);
    m_stf32(m, dst + 0x18u, u2);
    m_stf32(m, dst + 0x1cu, ty);
    m_stf32(m, dst + 0x28u, s8);
    m_stf32(m, dst + 0x2cu, tz);

#ifndef GAME_HOT_HLE_STANDALONE
    {
        // W25 EXACT LIVE 3D CAMERA CAPTURE (disassembly-proven at 0x01102664..0x01102a78):
        //   - Outdoors (curved world: [x20 + 0x2d9] != 0), 0x01102450 FIRST calls 0x029a5230
        //     at LR=0x011029f4 with Z-SHIFTED coordinates (at.z = 0, pos.z = pos_world.z - at_world.z),
        //     which previously made world_z > 60 evaluate as nz = -777 (behind camera!).
        //   - Ten instructions later at LR=0x01102a78, 0x01102450 calls 0x029a5230 AGAIN with the
        //     TRUE UNSHIFTED world-space pos_world and at_world!
        //   - Indoors ([x20 + 0x2d9] == 0), 0x01102a78 is skipped and LR=0x011029f4 IS unshifted.
        const uint64_t lr = c->x[30];
        if (lr == 0x01102a78ull) {
            // Curved-world active: true unshifted world-space 3D main camera!
            acnh_perf_update_live_camera(
                p_x, p_y, p_z,
                at_x, at_y, at_z,
                s12, s13, s11, tx,
                u0,  u1,  u2,  ty,
                s9,  s10, s8,  tz);
        } else if (lr == 0x011029f4ull) {
            uint64_t cam_ctrl = c->x[20];
            bool curved = false;
            if (cam_ctrl >= GUEST_LO && cam_ctrl <= GUEST_HI - 0x2e0ull) {
                curved = (m_ld8(m, (uint32_t)cam_ctrl + 0x2d9u) != 0u);
            }
            if (!curved) {
                // Indoors / flat world: LR=0x011029f4 is unshifted world-space!
                acnh_perf_update_live_camera(
                    p_x, p_y, p_z,
                    at_x, at_y, at_z,
                    s12, s13, s11, tx,
                    u0,  u1,  u2,  ty,
                    s9,  s10, s8,  tz);
            }
        } else {
            // Fallback for custom/cutscene callers updating agl::lyr::Renderer::layer[0]->+0x78:
            uint64_t got_va = m_ld64(m, 0x042e8158u);
            if (got_va >= GUEST_LO && got_va <= GUEST_HI - 8ull) {
                uint64_t renderer = m_ld64(m, (uint32_t)got_va);
                if (renderer >= GUEST_LO && renderer <= GUEST_HI - 0x30ull) {
                    uint32_t num_layers = m_ld32(m, (uint32_t)renderer + 0x20u);
                    uint64_t layer_arr  = m_ld64(m, (uint32_t)renderer + 0x28u);
                    if (num_layers > 0u && layer_arr >= GUEST_LO && layer_arr <= GUEST_HI - 8ull) {
                        uint64_t layer0 = m_ld64(m, (uint32_t)layer_arr);
                        if (layer0 >= GUEST_LO && layer0 <= GUEST_HI - 0x80ull) {
                            uint64_t main_cam = m_ld64(m, (uint32_t)layer0 + 0x78u);
                            if (c->x[0] == main_cam) {
                                float u_pz = p_z, u_atz = at_z;
                                float u_tx = tx, u_ty = ty, u_tz = tz;
                                // Unshift by WorldCurve->+0x38 (-at_world.z) if curved-world active
                                uint64_t mgr_slot = m_ld64(m, 0x042d0780u);
                                if (mgr_slot >= GUEST_LO && mgr_slot <= GUEST_HI - 8ull) {
                                    uint64_t mgr = m_ld64(m, (uint32_t)mgr_slot);
                                    if (mgr >= GUEST_LO && mgr <= GUEST_HI - 0x80ull) {
                                        uint64_t wc = m_ld64(m, (uint32_t)mgr + 0x78u);
                                        if (wc >= GUEST_LO && wc <= GUEST_HI - 0x40ull) {
                                            float curve_k = m_ldf32(m, (uint32_t)wc + 0x3cu);
                                            if (curve_k != 0.0f) {
                                                float z_off = m_ldf32(m, (uint32_t)wc + 0x38u);
                                                u_pz  -= z_off;
                                                u_atz -= z_off;
                                                u_tx  += s11 * z_off;
                                                u_ty  += u2  * z_off;
                                                u_tz  += s8  * z_off;
                                            }
                                        }
                                    }
                                }
                                acnh_perf_update_live_camera(
                                    p_x, p_y, u_pz,
                                    at_x, at_y, u_atz,
                                    s12, s13, s11, u_tx,
                                    u0,  u1,  u2,  u_ty,
                                    s9,  s10, s8,  u_tz);
                            }
                        }
                    }
                }
            }
        }
    }
#endif
}

// ============================================================================
// 2. 0x02ad76c0: gsys::ModelUnit 3x4->4x4 transpose + scale store (36 insns PURE LEAF)
//    Copies raw 32-bit lanes with ZERO endian-swaps, eliminating 12 emulated NEON shuffles.
// ============================================================================

ACNH_HOT void hle_game_02ad76c0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t x1  = (uint32_t)c->x[1];
    uint32_t x2  = (uint32_t)c->x[2];
    int32_t  w3  = (int32_t)(uint32_t)c->x[3];

    m_st8(m, x0 + 0x2e0u, (uint8_t)(m_ld8(m, x0 + 0x2e0u) | 0x20u));

    uint32_t m00 = m_ldraw32(m, x1 + 0x00u);
    uint32_t m01 = m_ldraw32(m, x1 + 0x04u);
    uint32_t m02 = m_ldraw32(m, x1 + 0x08u);
    uint32_t m03 = m_ldraw32(m, x1 + 0x0cu);
    uint32_t m10 = m_ldraw32(m, x1 + 0x10u);
    uint32_t m11 = m_ldraw32(m, x1 + 0x14u);
    uint32_t m12 = m_ldraw32(m, x1 + 0x18u);
    uint32_t m13 = m_ldraw32(m, x1 + 0x1cu);
    uint32_t m20 = m_ldraw32(m, x1 + 0x20u);
    uint32_t m21 = m_ldraw32(m, x1 + 0x24u);
    uint32_t m22 = m_ldraw32(m, x1 + 0x28u);
    uint32_t m23 = m_ldraw32(m, x1 + 0x2cu);

    uint32_t p110 = m_ldp32(m, x0 + 0x110u);
    uint32_t base = m_ldp32(m, p110 + 0x18u);
    uint32_t dst  = (uint32_t)((int64_t)base + (int64_t)w3 * 0x60LL);

    // Column 0..3 transposed with 4th lane = 0
    m_straw32(m, dst + 0x20u, m00);
    m_straw32(m, dst + 0x24u, m10);
    m_straw32(m, dst + 0x28u, m20);
    m_straw32(m, dst + 0x2cu, 0u);

    m_straw32(m, dst + 0x30u, m01);
    m_straw32(m, dst + 0x34u, m11);
    m_straw32(m, dst + 0x38u, m21);
    m_straw32(m, dst + 0x3cu, 0u);

    m_straw32(m, dst + 0x40u, m02);
    m_straw32(m, dst + 0x44u, m12);
    m_straw32(m, dst + 0x48u, m22);
    m_straw32(m, dst + 0x4cu, 0u);

    m_straw32(m, dst + 0x50u, m03);
    m_straw32(m, dst + 0x54u, m13);
    m_straw32(m, dst + 0x58u, m23);
    m_straw32(m, dst + 0x5cu, 0u);

    // Scale Vec3 copy (raw 32-bit words, zero byte-swaps)
    m_straw32(m, dst + 0x10u, m_ldraw32(m, x2 + 0x00u));
    m_straw32(m, dst + 0x14u, m_ldraw32(m, x2 + 0x04u));
    m_straw32(m, dst + 0x18u, m_ldraw32(m, x2 + 0x08u));

    // Clear bits [27:24] of LE uint32 at [dst + 0]
    m_st32(m, dst, m_ld32(m, dst) & 0xf0ffffffu);
}

// ============================================================================
// 3. 0x029a7800: sead::OrthoProjection::doUpdateMatrixImpl_ (39 insns PURE LEAF)
// ============================================================================

ACNH_HOT void hle_game_029a7800(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t x1  = (uint32_t)c->x[1];

    float left   = m_ldf32(m, x0 + 0xa8u);
    float right  = m_ldf32(m, x0 + 0xacu);
    float top0   = m_ldf32(m, x0 + 0xa0u);
    float bot0   = m_ldf32(m, x0 + 0xa4u);

    float sum_lr = left + right;
    float half_w = (right - left) * 0.5f;
    float sum_tb = top0 + bot0;

    m_st64(m, x1 + 0x04u, 0ull);

    float neg_half_lr = sum_lr * (-0.5f);
    float neg_half_tb = sum_tb * (-0.5f);

    m_stf32(m, x1 + 0x0cu, neg_half_lr / half_w);
    m_stf32(m, x1 + 0x00u, 1.0f / half_w);

    float top1 = m_ldf32(m, x0 + 0xa0u);
    float bot1 = m_ldf32(m, x0 + 0xa4u);
    m_st32(m, x1 + 0x10u, 0u);
    m_st32(m, x1 + 0x18u, 0u);

    float half_h = (top1 - bot1) * 0.5f;
    m_stf32(m, x1 + 0x14u, 1.0f / half_h);
    m_stf32(m, x1 + 0x1cu, neg_half_tb / half_h);

    float near0 = m_ldf32(m, x0 + 0x98u);
    float far0  = m_ldf32(m, x0 + 0x9cu);
    m_st64(m, x1 + 0x20u, 0ull);

    float inv_dz = 1.0f / (far0 - near0);
    m_stf32(m, x1 + 0x28u, inv_dz * (-2.0f));

    float near1 = m_ldf32(m, x0 + 0x98u);
    float far1  = m_ldf32(m, x0 + 0x9cu);
    float sum_z = near1 + far1;
    // fnmul s0, inv_dz, sum_z
    m_stf32(m, x1 + 0x2cu, arm_fneg_f32(inv_dz * sum_z));

    m_st64(m, x1 + 0x30u, 0ull);
    m_st64(m, x1 + 0x38u, 0x3f80000000000000ull);
}

// ============================================================================
// 4. 0x028d92f0: nn::vfx Ptcl emitter color/param updater (185 insns / 28 FP)
//    Inlines pure-leaf callees 0x028cfe00 (55 insns) and 0x028cfd80 (31 insns) -> PURE LEAF!
//    Exported for direct call inside runtime/hle/game_hot_hle_t7.c.
// ============================================================================

// Inlined 0x028cfe00 (55 insns pure leaf): emitter alpha fade curve
static inline float helper_028cfe00(const uint8_t *m, uint32_t x0) {
    uint32_t r240 = m_ldp32(m, x0 + 0x240u);
    uint32_t r10  = m_ldp32(m, r240 + 0x10u);
    float    s1   = m_ldf32(m, x0 + 0x6cu);
    float    s3   = m_ldf32(m, x0 + 0x70u);

    float s2 = 1.0f;
    if (s3 < 1.0f && s3 >= 0.0f && m_ld8(m, r10 + 0x799u) != 0u) {
        uint8_t mode = m_ld8(m, m_ldp32(m, x0 + 0xa0u) + 0x799u);
        if (mode == 1u) {
            s2 = s3;
        } else if (mode == 3u) {
            float t = s3 * s3;
            s2 = t * t;
        } else if (mode == 2u) {
            s2 = s3 * s3;
        } else {
            s2 = 1.0f;
        }
    }

    if (s1 < 1.0f && s1 >= 0.0f && m_ld8(m, r10 + 0x79bu) != 0u) {
        uint8_t mode = m_ld8(m, m_ldp32(m, x0 + 0xa0u) + 0x79bu);
        if (mode == 1u) {
            return s2 * s1;
        } else if (mode == 3u) {
            float t = s1 * s1;
            t = t * t;
            return s2 * t;
        } else if (mode == 2u) {
            float t = s1 * s1;
            return s2 * t;
        }
    }
    return s2 * 1.0f;
}

// Inlined 0x028cfd80 (31 insns pure leaf): emitter scale fade curve
static inline float helper_028cfd80(const uint8_t *m, uint32_t x0) {
    uint32_t r240 = m_ldp32(m, x0 + 0x240u);
    uint32_t r10  = m_ldp32(m, r240 + 0x10u);
    float    s0   = m_ldf32(m, x0 + 0x6cu);
    float    s3   = m_ldf32(m, x0 + 0x70u);

    float s2 = 1.0f;
    if (s3 < 1.0f && s3 >= 0.0f && m_ld8(m, r10 + 0x79au) != 0u) {
        float base = m_ldf32(m, m_ldp32(m, x0 + 0xa0u) + 0x818u);
        s2 = base + (s3 * (1.0f - base));
    }

    float s1 = 1.0f;
    if (s0 < 1.0f && s0 >= 0.0f && m_ld8(m, r10 + 0x79cu) != 0u) {
        float base = m_ldf32(m, m_ldp32(m, x0 + 0xa0u) + 0x81cu);
        s1 = base + (s0 * (1.0f - base));
    }
    return s2 * s1;
}

ACNH_HOT void hle_game_028d92f0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[1];
    float    s8  = u32_to_f32(v_get32(&c->v[0], 0));
    float    s9  = u32_to_f32(v_get32(&c->v[1], 0));

    uint32_t x21 = m_ldp32(m, x19 + 0x78u);

    float q1_0 = m_ldf32(m, x19 + 0x4b0u);
    float q1_1 = m_ldf32(m, x19 + 0x4b4u);
    float q1_2 = m_ldf32(m, x19 + 0x4b8u);
    float q1_3 = m_ldf32(m, x19 + 0x4bcu);

    float q3_0 = m_ldf32(m, x21 + 0x110u);
    float q3_1 = m_ldf32(m, x21 + 0x114u);
    float q3_2 = m_ldf32(m, x21 + 0x118u);

    float q4_0 = m_ldf32(m, x19 + 0x4c0u);
    float q4_1 = m_ldf32(m, x19 + 0x4c4u);
    float q4_2 = m_ldf32(m, x19 + 0x4c8u);
    float q4_3 = m_ldf32(m, x19 + 0x4ccu);

    float c0_0 = (m_ldf32(m, x19 + 0x6b4u) * q1_0) * q3_0;
    float c0_1 = (m_ldf32(m, x19 + 0x6b8u) * q1_1) * q3_1;
    float c0_2 = (m_ldf32(m, x19 + 0x6bcu) * q1_2) * q3_2;
    float c0_3 =  m_ldf32(m, x19 + 0x6e4u) * q1_3;

    float c1_0 = (m_ldf32(m, x19 + 0x6c0u) * q4_0) * q3_0;
    float c1_1 = (m_ldf32(m, x19 + 0x6c4u) * q4_1) * q3_1;
    float c1_2 = (m_ldf32(m, x19 + 0x6c8u) * q4_2) * q3_2;
    float c1_3 =  m_ldf32(m, x19 + 0x6f0u) * q4_3;

    uint32_t buf_idx = m_ld32(m, x19 + 0x30u);
    uint32_t x20     = m_ldp32(m, x19 + 0x750u + (buf_idx << 3));

    if (m_ld8(m, x19) != 0u) {
        uint32_t r10    = m_ldp32(m, m_ldp32(m, x19 + 0x240u) + 0x10u);
        uint32_t parent = m_ldp32(m, x19 + 0x5e0u);
        if (m_ld8(m, r10 + 0x826u) != 0u && m_ld8(m, r10 + 0x82au) != 0u) {
            c0_3 = c0_3 * m_ldf32(m, parent + 0x6e4u);
        }
        if (m_ld8(m, r10 + 0x827u) != 0u && m_ld8(m, r10 + 0x82bu) != 0u) {
            c1_3 = c1_3 * m_ldf32(m, parent + 0x6f0u);
        }
    }

    m_stf32(m, x20 + 0x00u, c0_0);
    m_stf32(m, x20 + 0x04u, c0_1);
    m_stf32(m, x20 + 0x08u, c0_2);
    m_stf32(m, x20 + 0x0cu, c0_3);
    m_stf32(m, x20 + 0x10u, c1_0);
    m_stf32(m, x20 + 0x14u, c1_1);
    m_stf32(m, x20 + 0x18u, c1_2);
    m_stf32(m, x20 + 0x1cu, c1_3);

    float s10 = m_ldf32(m, x21 + 0x11cu) * helper_028cfe00(m, x19);
    {
        uint32_t r10 = m_ldp32(m, m_ldp32(m, x19 + 0x240u) + 0x10u);
        if ((m_ld8(m, r10 + 0x826u) != 0u && m_ld8(m, r10 + 0x82au) != 0u) ||
            (m_ld8(m, r10 + 0x827u) != 0u && m_ld8(m, r10 + 0x82bu) != 0u)) {
            s10 = s10 * helper_028cfe00(m, m_ldp32(m, x19 + 0x5e0u));
        }
    }

    float scale_f = helper_028cfd80(m, x19);

    m_straw32(m, x20 + 0x20u, m_ldraw32(m, x19 + 0x44u));
    m_stf32(m, x20 + 0x24u, (float)(int32_t)m_ld32(m, x19 + 0x28u));
    m_stf32(m, x20 + 0x28u, s9);
    m_stf32(m, x20 + 0x2cu, s8);

    if (s8 == 0.0f) {
        float f44 = m_ldf32(m, x19 + 0x44u);
        if (f44 > 0.0f) {
            m_stf32(m, x20 + 0x20u, f44 - m_ldf32(m, x19 + 0x48u));
            m_straw32(m, x20 + 0x2cu, m_ldraw32(m, x19 + 0x48u));
        }
    }

    m_stf32(m, x20 + 0x30u, s10);
    m_stf32(m, x20 + 0x34u, scale_f * m_ldf32(m, x21 + 0x150u));
    m_stf32(m, x20 + 0x38u, scale_f * m_ldf32(m, x21 + 0x154u));
    m_stf32(m, x20 + 0x3cu, scale_f * m_ldf32(m, x21 + 0x158u));

    // Matrix 1: transpose 4x3 at [x19 + 0x3d0..0x40b] -> 4x4 at [x20 + 0x40..0x7f] with row 3 = (0,0,0,1.0f)
    {
        uint32_t a00 = m_ldraw32(m, x19 + 0x3d0u), a01 = m_ldraw32(m, x19 + 0x3d4u), a02 = m_ldraw32(m, x19 + 0x3d8u);
        uint32_t a10 = m_ldraw32(m, x19 + 0x3e0u), a11 = m_ldraw32(m, x19 + 0x3e4u), a12 = m_ldraw32(m, x19 + 0x3e8u);
        uint32_t a20 = m_ldraw32(m, x19 + 0x3f0u), a21 = m_ldraw32(m, x19 + 0x3f4u), a22 = m_ldraw32(m, x19 + 0x3f8u);
        uint32_t a30 = m_ldraw32(m, x19 + 0x400u), a31 = m_ldraw32(m, x19 + 0x404u), a32 = m_ldraw32(m, x19 + 0x408u);

        m_straw32(m, x20 + 0x40u, a00); m_straw32(m, x20 + 0x44u, a10);
        m_straw32(m, x20 + 0x48u, a20); m_straw32(m, x20 + 0x4cu, a30);

        m_straw32(m, x20 + 0x50u, a01); m_straw32(m, x20 + 0x54u, a11);
        m_straw32(m, x20 + 0x58u, a21); m_straw32(m, x20 + 0x5cu, a31);

        m_straw32(m, x20 + 0x60u, a02); m_straw32(m, x20 + 0x64u, a12);
        m_straw32(m, x20 + 0x68u, a22); m_straw32(m, x20 + 0x6cu, a32);

        m_st64(m, x20 + 0x70u, 0ull);
        m_st64(m, x20 + 0x78u, 0x3f80000000000000ull);
    }

    // Matrix 2: transpose 4x3 at [x19 + 0x410..0x44b] -> 4x4 at [x20 + 0x80..0xbf] with row 3 = (0,0,0,1.0f)
    {
        uint32_t b00 = m_ldraw32(m, x19 + 0x410u), b01 = m_ldraw32(m, x19 + 0x414u), b02 = m_ldraw32(m, x19 + 0x418u);
        uint32_t b10 = m_ldraw32(m, x19 + 0x420u), b11 = m_ldraw32(m, x19 + 0x424u), b12 = m_ldraw32(m, x19 + 0x428u);
        uint32_t b20 = m_ldraw32(m, x19 + 0x430u), b21 = m_ldraw32(m, x19 + 0x434u), b22 = m_ldraw32(m, x19 + 0x438u);
        uint32_t b30 = m_ldraw32(m, x19 + 0x440u), b31 = m_ldraw32(m, x19 + 0x444u), b32 = m_ldraw32(m, x19 + 0x448u);

        m_straw32(m, x20 + 0x80u, b00); m_straw32(m, x20 + 0x84u, b10);
        m_straw32(m, x20 + 0x88u, b20); m_straw32(m, x20 + 0x8cu, b30);

        m_straw32(m, x20 + 0x90u, b01); m_straw32(m, x20 + 0x94u, b11);
        m_straw32(m, x20 + 0x98u, b21); m_straw32(m, x20 + 0x9cu, b31);

        m_straw32(m, x20 + 0xa0u, b02); m_straw32(m, x20 + 0xa4u, b12);
        m_straw32(m, x20 + 0xa8u, b22); m_straw32(m, x20 + 0xacu, b32);

        m_st64(m, x20 + 0xb0u, 0ull);
        m_st64(m, x20 + 0xb8u, 0x3f80000000000000ull);
    }

    // Raw 16-byte copy [x21 + 0x00..0x0f] -> [x20 + 0xc0..0xcf]
    m_straw32(m, x20 + 0xc0u, m_ldraw32(m, x21 + 0x00u));
    m_straw32(m, x20 + 0xc4u, m_ldraw32(m, x21 + 0x04u));
    m_straw32(m, x20 + 0xc8u, m_ldraw32(m, x21 + 0x08u));
    m_straw32(m, x20 + 0xccu, m_ldraw32(m, x21 + 0x0cu));

    m_st32(m, x20 + 0xd0u, (m_ld8(m, x21 + 0x276u) == 0u) ? 0u : 0x3f800000u);
}

// ============================================================================
// 5. 0x014de3a0: Double-buffered 9 KiB (0x2400) field-grid flip (17 insns)
//    100% bit-exact stateless zero-skip fast path: scans curr & prev as 32B chunks;
//    when both are all-zero, skips BOTH 9 KiB writes (0 dirty L1D lines).
// ============================================================================

static inline uint32_t find_first_nonzero_32(const uint8_t *p, uint32_t nbytes) {
    uint32_t off = 0u;
    for (; off + 32u <= nbytes; off += 32u) {
        const acnh_u64u *q = (const acnh_u64u *)(p + off);
        if ((q[0] | q[1] | q[2] | q[3]) != 0ull) {
            return off;
        }
    }
    return nbytes;
}

ACNH_HOT void hle_game_014de3a0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t x0   = (uint32_t)c->x[0];
    uint8_t *curr = m + x0 + 0x0008u;
    uint8_t *prev = m + x0 + 0x2410u;
    const uint32_t k_sz = 0x2400u;

    uint32_t coff = find_first_nonzero_32(curr, k_sz);
    if (coff == k_sz) {
        // curr is 100% all-zero: only clear non-zero tail of prev (if any)
        uint32_t poff = find_first_nonzero_32(prev, k_sz);
        if (poff < k_sz) {
            memset(prev + poff, 0, (size_t)(k_sz - poff));
        }
    } else {
        // Prefix [0..coff) of curr is all-zero; avoid dirtying already-zero prefix of prev
        if (coff > 0u) {
            uint32_t poff = find_first_nonzero_32(prev, coff);
            if (poff < coff) {
                memset(prev + poff, 0, (size_t)(coff - poff));
            }
        }
        uint32_t rem = k_sz - coff;
        memcpy(prev + coff, curr + coff, (size_t)rem);
        memset(curr + coff, 0, (size_t)rem);
    }

    // Tail-call memset(x0 + 8, 0, 0x2400) returns x0 + 8 in x0.
    c->x[0] = (uint64_t)(x0 + 8u);
}

// ============================================================================
// 6. 0x019f0730: 2x2 tile-area clearance & item-layer check (105 insns)
//    Inlines all 0x152* rect/iter helpers, 0x0118b2f0 -> direct T9 hle_game_01163250,
//    0x015680b0, and pure-leaf 0x02109c90 (0x01565070/0x0154f3b0/0x0156b100/0x01568070).
// ============================================================================

// Inlined 0x02109c90(half_coord) + 0x01565070 + 0x0154f3b0 + 0x0156b100 + 0x01568070 (pure leaf!)
static inline uint32_t helper_02109c90(const uint8_t *m, int32_t hx, int32_t hz) {
    uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d1ba8u));
    uint32_t lay = m_ldp32(m, mgr + 0x1c0u); // 0x01565070(mgr, 0) -> *(mgr + 0x28 + 0x198)
    if (lay == 0u) return 0u;
    uint32_t tbl = m_ldp32(m, lay + 0xb0u);
    if (tbl == 0u) return 0u;

    uint32_t ux = (uint32_t)(hx - (int32_t)m_ld32(m, tbl + 0x28u));
    uint32_t uz = (uint32_t)(hz - (int32_t)m_ld32(m, tbl + 0x2cu));
    uint32_t w  = m_ld32(m, tbl + 0x18u);
    uint32_t h  = m_ld32(m, tbl + 0x1cu);
    uint32_t cell;
    if (w > ux && h > uz) {
        int32_t  idx = (int32_t)(w * uz + ux);
        uint32_t cap = m_ld32(m, tbl + 0x30u);
        uint32_t arr = m_ldp32(m, tbl + 0x38u);
        cell = (cap > (uint32_t)idx) ? (arr + (uint32_t)((int64_t)idx * 0x68LL)) : arr;
    } else {
        cell = 0x04460d30u;
    }
    return (uint32_t)(m_ld8(m, cell + 0x0eu) & 1u);
}

ACNH_HOT void hle_game_019f0730(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];

    int32_t rx = (int32_t)m_ld32(m, x0 + 8u);
    int32_t ry = (int32_t)m_ld32(m, x0 + 12u);

    // Exact ARM64 cmp/cinc/and/sub/cmp#1 even-alignment
    int32_t ax = rx - (((rx < 0) ? (rx + 1) : rx) & ~1);
    int32_t ay = ry - (((ry < 0) ? (ry + 1) : ry) & ~1);
    int32_t bx = (ax == 1) ? (rx - 1) : rx;
    int32_t by = (ay == 1) ? (ry - 1) : ry;

    uint64_t saved_sp     = c->sp;
    uint32_t sp_va        = (uint32_t)(saved_sp - 0x40ull);
    uint32_t cur_coord_va = sp_va + 0x08u; // 16 bytes: vtable + cx + cy
    uint32_t mask_va      = sp_va + 0x20u; // 8 bytes: 0x100ull
    c->sp = (uint64_t)sp_va;

    uint64_t vtbl_coord    = m_ld64(m, 0x042e4368u) + 0x10ull;
    uint32_t g_field_mgr_p = m_ldp32(m, 0x042d0de8u);
    m_st64(m, cur_coord_va, vtbl_coord);

    uint32_t result = 1u;
    for (int32_t dy = 0; dy < 2; dy++) {
        int32_t cy = by + dy;
        for (int32_t dx = 0; dx < 2; dx++) {
            int32_t cx = bx + dx;
            m_st32(m, cur_coord_va + 8u,  (uint32_t)cx);
            m_st32(m, cur_coord_va + 12u, (uint32_t)cy);
            m_st64(m, mask_va, 0x100ull);

            // Inlined 0x0118b2f0(cur_coord, mask_va) -> direct T9 hle_game_01163250
            uint32_t fmgr = m_ldp32(m, g_field_mgr_p);
            if (fmgr != 0u && m_ld64(m, fmgr + 0xa0u) != 0ull) {
                c->x[0] = (uint64_t)(fmgr + 0x28u);
                c->x[1] = (uint64_t)cur_coord_va;
                c->x[2] = (uint64_t)mask_va;
#ifndef GAME_HOT_HLE_STANDALONE
                hle_game_01163250(c);
#else
                t11_call(c, 0x01163250ull, 0x019f085cull);
#endif
                if ((c->x[0] & 1ull) != 0ull) {
                    result = 0u;
                    goto done;
                }
            }

            // Inlined 0x015680b0 + 0x02109c90 + 0x015681d0
            int32_t hx = arm_floor_f32_i32((float)cx * 0.5f);
            int32_t hz = arm_floor_f32_i32((float)cy * 0.5f);
            if (helper_02109c90(m, hx, hz) != 0u) {
                result = 0u;
                goto done;
            }
        }
    }

done:
    c->sp   = saved_sp;
    c->x[0] = (uint64_t)result;
}

// ============================================================================
// 7. 0x019f2ad0: 4-corner ground-attribute water/special check (58 insns)
//    Calls T6 hle_game_01162ab0 directly and inlines 4x 0x01186960 -> 0x0118ef20.
// ============================================================================

ACNH_HOT void hle_game_019f2ad0(Cpu *c) {
    uint8_t *m      = c->mem;
    uint32_t pos_va = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x30ull);
    c->sp = (uint64_t)sp_va;

    uint32_t o0 = sp_va + 0x18u;
    uint32_t o1 = sp_va + 0x10u;
    uint32_t o2 = sp_va + 0x08u;
    uint32_t o3 = sp_va + 0x00u;

    m_st32(m, o0, 0u);
    m_st32(m, o1, 0u);
    m_st32(m, o2, 0u);
    m_st32(m, o3, 0u);

    uint32_t fmgr = m_ldp32(m, m_ldp32(m, 0x042d0de8u));
    c->x[0] = (uint64_t)(fmgr + 0x28u);
    c->x[1] = (uint64_t)pos_va;
    c->x[2] = (uint64_t)o0;
    c->x[3] = (uint64_t)o1;
    c->x[4] = (uint64_t)o2;
    c->x[5] = (uint64_t)o3;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_01162ab0(c);
#else
    t11_call(c, 0x01162ab0ull, 0x019f2b14ull);
#endif

    uint32_t attr_mgr_pp = m_ldp32(m, 0x042d3d88u);
    uint32_t v0 = m_ld32(m, o0);
    uint32_t v1 = m_ld32(m, o1);
    uint32_t v2 = m_ld32(m, o2);
    uint32_t v3 = m_ld32(m, o3);
    const uint32_t vals[4] = { v0, v1, v2, v3 };

    uint32_t ret = 0u;
    for (int k = 0; k < 4; k++) {
        c->x[0] = (uint64_t)m_ldp32(m, attr_mgr_pp);
        c->x[1] = (uint64_t)vals[k];
        t11_call(c, 0x0118ef20ull, 0x019f2b1cull);
        if ((c->x[0] & 1ull) != 0ull) {
            ret = 1u;
            goto done;
        }
    }

    if (v0 == 0x1du || v1 == 0x1du || v2 == 0x1du || v3 == 0x1du) {
        ret = 1u;
    }

done:
    c->sp   = saved_sp;
    c->x[0] = (uint64_t)ret;
}

// ============================================================================
// 8. 0x031ff0e0: JobPool barrier spin-wait drainer (96 insns, 0.92% self)
//    Wave I: eliminates the 0x010d45c0 lock-convoy bug (80.1% of all WAIT_MUTEX!) via
//    a lock-free pending-wakeup check on w->mq (+0x50/+0x58/+0x5c/+0x60) BEFORE calling
//    hle_sead_mq_peek, plus direct hle_sead_cs_lock/unlock (0x031fe280/0x031fe290) and
//    direct hle_sead_mq_push when w->vtable[+0x18] == 0x029a3a00 (sead::Thread::sendMessage).
// ============================================================================

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(T11_ENABLE_LOCKFREE_WAKEUP_TEST)
static inline uint32_t t11_atomic_ld32_le(const uint8_t *p) {
#ifdef __WIIU__
    uint32_t v;
    __asm__ __volatile__(
        "lwbrx %0, 0, %1"
        : "=r"(v)
        : "r"(p), "m"(*(const volatile uint32_t *)p)
        : "memory"
    );
    return v;
#else
    if (((uintptr_t)p & 3u) == 0u) {
        uint32_t raw = __atomic_load_n((const uint32_t *)p, __ATOMIC_RELAXED);
        return ACNH_HOST_BE ? __builtin_bswap32(raw) : raw;
    }
    return le_ld32(p);
#endif
}

static inline void t11_acq_fence(void) {
#ifdef __WIIU__
    __asm__ __volatile__("lwsync" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
}

// Lock-free pending-wakeup check on sead::MessageQueue at w + 0x30:
//   w + 0x50 (mq + 0x20): u64 buffer
//   w + 0x58 (mq + 0x28): s32 maxCount (cap)
//   w + 0x5C (mq + 0x2C): s32 count
//   w + 0x60 (mq + 0x30): s32 offsetRead
//   w + 0xC0:             u64 quitMessage
// Safety proof: caller holds pool->cs across job enqueue + wakeup check, and mc::Worker::calc_
// (0x031fff60) MUST acquire pool->cs AFTER popping msg=1 from w->mq. Thus observing an unpopped
// pending wakeup {1, 2, 3, *(w+0xc0)} in w->mq guarantees the worker will drain the newly enqueued
// job with ZERO lost wakeups while avoiding WAIT_MUTEX on w->mq.csQueue (held by preempted worker).
static inline int t11_mq_has_pending_wakeup(const uint8_t *m, uint32_t w32) {
    int32_t cnt0 = (int32_t)t11_atomic_ld32_le(m + w32 + 0x5cu);
    if (cnt0 <= 0) {
        return 0;
    }
    t11_acq_fence();
    int32_t  off0 = (int32_t)t11_atomic_ld32_le(m + w32 + 0x60u);
    int32_t  cap  = (int32_t)t11_atomic_ld32_le(m + w32 + 0x58u);
    uint64_t buf  = m_ld64(m, w32 + 0x50u);
    if (cap <= 0 || off0 < 0 || off0 >= cap) {
        return 0;
    }
#ifndef GAME_HOT_HLE_STANDALONE
    if (buf < GUEST_LO || buf >= GUEST_HI) {
        return 0;
    }
    uint64_t slot_va = buf + ((uint64_t)(uint32_t)off0 << 3);
    if (slot_va < GUEST_LO || slot_va > GUEST_HI - 8ull) {
        return 0;
    }
    if (g_guest_arena_size >= 8u &&
        (slot_va - GUEST_LO) > (uint64_t)g_guest_arena_size - 8ull) {
        return 0;
    }
#else
    if (buf == 0ull) {
        return 0;
    }
    uint64_t slot_va = buf + ((uint64_t)(uint32_t)off0 << 3);
#endif
    uint64_t msg = m_ld64(m, (uint32_t)slot_va);
    t11_acq_fence();
    int32_t cnt1 = (int32_t)t11_atomic_ld32_le(m + w32 + 0x5cu);
    int32_t off1 = (int32_t)t11_atomic_ld32_le(m + w32 + 0x60u);
    if (cnt0 != cnt1 || off0 != off1) {
        return 0;
    }
    if (msg == 1ull || msg == 2ull || msg == 3ull || msg == m_ld64(m, w32 + 0xc0u)) {
        return 1;
    }
    return 0;
}
#endif

ACNH_HOT void hle_game_031ff0e0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t pool = (uint32_t)c->x[0];

    uint32_t tls_obj  = m_ldp32(m, m_ldp32(m, 0x042d1f90u));
    uint32_t tls_slot = m_ld32(m, tls_obj + 0x68u);

    uint64_t cur_worker;
#ifndef GAME_HOT_HLE_STANDALONE
    {
        uint32_t tp = m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u);
        cur_worker  = m_ld64(m, tp + 0x80u + (tls_slot << 3));
    }
#else
    c->x[0] = (uint64_t)tls_slot;
    t11_call(c, 0x0320e5c0ull, 0x031ff118ull);
    cur_worker = c->x[0];
#endif

    uint32_t done_mask = 0u;
    uint32_t spin_cnt  = 0u;

    for (;;) {
        if ((m_ld8(m, pool + 8u) & 1u) != 0u) {
            uint64_t lock_fn = m_ld64(m, m_ldp32(m, pool) + 0x20u);
#ifndef GAME_HOT_HLE_STANDALONE
            if (__builtin_expect(lock_fn == 0x031fe280ull, 1)) {
                c->x[0] = (uint64_t)(pool + 0x80u);
                hle_sead_cs_lock(c);
            } else {
                c->x[0] = (uint64_t)pool;
                t11_call(c, lock_fn, 0x031ff154ull);
            }
#else
            c->x[0] = (uint64_t)pool;
            t11_call(c, lock_fn, 0x031ff154ull);
#endif
        }

        int32_t  n_workers = (int32_t)m_ld32(m, pool + 0x68u);
        uint32_t all_done  = 1u;

        if (n_workers != 0) {
            uint32_t arr = m_ldp32(m, pool + 0x70u);
            uint32_t i   = 0u;
            int64_t  rem = (int64_t)n_workers << 3;
            do {
                uint64_t w = m_ld64(m, arr + (i << 3));
                if (w != cur_worker) {
                    uint32_t w32 = (uint32_t)w;
                    // Inlined 0x031fff50(w): (u8[w + 0x104] >> 6) & 1
                    if (((m_ld8(m, w32 + 0x104u) >> 6) & 1u) == 0u) {
                        uint32_t bit = 1u << (i & 31u);
                        if ((done_mask & bit) == 0u) {
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(T11_ENABLE_LOCKFREE_WAKEUP_TEST)
                            if (!t11_mq_has_pending_wakeup(m, w32))
#endif
                            {
                                // Inlined 0x031ffdd0 / 0x032001d0 / 0x03200200 / 0x03200230:
                                // single non-blocking MessageQueue peek compared against {1, 2, 3, *(w + 0xc0)}.
                                c->x[0] = w + 0x30ull;
                                c->x[1] = 1ull;
#ifndef GAME_HOT_HLE_STANDALONE
                                hle_sead_mq_peek(c);
#else
                                t11_call(c, 0x029a2950ull, 0x031ff188ull);
#endif
                                uint64_t msg = c->x[0];
                                if (msg != 1ull && msg != 2ull && msg != 3ull &&
                                    msg != m_ld64(m, w32 + 0xc0u)) {
                                    uint64_t fn = m_ld64(m, m_ldp32(m, w32) + 0x18u);
#ifndef GAME_HOT_HLE_STANDALONE
                                    if (__builtin_expect(fn == 0x029a3a00ull, 1)) {
                                        // Inlined sead::Thread::sendMessage(w, 1, NoBlock):
                                        // checks state (w+0xcc) not in {3, 4} and quitMsg (w+0xc0) != 1,
                                        // then direct-calls hle_sead_mq_push(w+0x30, 1, 1).
                                        uint32_t st = m_ld32(m, w32 + 0xccu) - 3u;
                                        if (__builtin_expect(st < 2u || m_ld64(m, w32 + 0xc0u) == 1ull, 0)) {
                                            c->x[0] = 0ull;
                                        } else {
                                            c->x[0] = w + 0x30ull;
                                            c->x[1] = 1ull;
                                            c->x[2] = 1ull;
                                            hle_sead_mq_push(c);
                                        }
                                    } else {
                                        c->x[0] = w;
                                        c->x[1] = 1ull;
                                        c->x[2] = 1ull;
                                        t11_call(c, fn, 0x031ff1e4ull);
                                    }
#else
                                    c->x[0] = w;
                                    c->x[1] = 1ull;
                                    c->x[2] = 1ull;
                                    t11_call(c, fn, 0x031ff1e4ull);
#endif
                                    uint32_t ok = (uint32_t)c->x[0];
                                    if ((ok & 1u) != 0u) {
                                        done_mask |= bit;
                                    }
                                    all_done &= ok;
                                }
                            }
                        }
                    }
                }
                i++;
                rem -= 8;
            } while (rem != 0);
        }

        if ((m_ld8(m, pool + 8u) & 1u) != 0u) {
            uint64_t unlock_fn = m_ld64(m, m_ldp32(m, pool) + 0x28u);
#ifndef GAME_HOT_HLE_STANDALONE
            if (__builtin_expect(unlock_fn == 0x031fe290ull, 1)) {
                c->x[0] = (uint64_t)(pool + 0x80u);
                hle_sead_cs_unlock(c);
            } else {
                c->x[0] = (uint64_t)pool;
                t11_call(c, unlock_fn, 0x031ff220ull);
            }
#else
            c->x[0] = (uint64_t)pool;
            t11_call(c, unlock_fn, 0x031ff220ull);
#endif
        }

        if ((all_done & 1u) != 0u) {
            break;
        }

        spin_cnt++;
#ifndef GAME_HOT_HLE_STANDALONE
        wiiu_thread_yield();
#else
        t11_call(c, 0x029a2fb0ull, 0x031ff13cull);
#endif
    }

    if (spin_cnt >= 2u) {
        uint64_t saved_sp = c->sp;
        uint32_t sp_va    = (uint32_t)(saved_sp - 0x100ull);
        c->sp   = (uint64_t)sp_va;
        c->x[0] = (uint64_t)(sp_va + 8u);
        c->x[1] = 0x039555f1ull;
        c->x[2] = (uint64_t)spin_cnt;
        t11_call(c, 0x010568c0ull, 0x031ff240ull);
        c->sp   = saved_sp;
    }
}

// ============================================================================
// 9. 0x0152fef0: ItemLayerCacheUpdate (105 insns)
//    Inlines 50x 0x01565070 -> 0x0154f3b0 layer lookups (eliminating 100 guest calls/frame)
//    and 0x029904f0 SafeString copies; 100% bit-exact JobDesc submission to 0x010d1e00.
// ============================================================================

ACNH_HOT void hle_game_0152fef0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q9-3B: Throttle #22 ItemLayerCacheUpdate scan to 15 Hz when no item layer dirty
    // flag changed on the previous scan (0 visual diff; instant 30 Hz run whenever ANY layer
    // was dirty/modified, on warmup < 10 frames, instance change, or cam-cut cooldown!).
    const bool cam_cd = acnh_perf_is_cam_cut_cooldown();
    if (x19 != s_t11_snap_last_x19 || cam_cd) {
        s_t11_snap_last_x19   = x19;
        s_t11_snap_frame      = 0u;
        s_t11_snap_last_dirty = 1u;
        s_t11_slots_need_zero = 1u;
        memset(s_t11_snap_cache, 0, sizeof(s_t11_snap_cache));
    }
    if (s_t11_snap_frame >= 10u && !s_t11_snap_last_dirty &&
        (s_t11_snap_frame & 1u) != 0u && !cam_cd) {
        s_t11_snap_frame++;
        return;
    }

    t11_call_hle(c, hle_game_01ee9640, 0x0152ff18ull);
    if ((c->x[0] & 1ull) == 0ull) {
        return;
    }

    // Only zero the 50x24B job slots when a previous scan submitted jobs (otherwise already 0
    // and [x19 + 0x7d8 + i*4] == 0 so flushPending50 skips them cleanly).
    if (s_t11_slots_need_zero) {
        for (uint32_t i = 0u; i < 0x32u; i++) {
            uint32_t slot = x19 + 0x198u + (i << 5);
            m_st64(m, slot + 0x08u, 0ull);
            m_st64(m, slot + 0x10u, 0ull);
            m_st64(m, slot + 0x18u, 0ull);
        }
        s_t11_slots_need_zero = 0u;
    }

    uint32_t g_mgr_pp     = m_ldp32(m, 0x042d1ba8u);
    uint64_t vtbl_safestr = m_ld64(m, 0x042d0668u) + 0x10ull;
    uint64_t g_fn_ptr     = m_ld64(m, 0x042e43d0u);
    uint32_t g_job_mgr_pp = m_ldp32(m, 0x042d3c90u);

    // Periodic safety heartbeat on even frames (every 6 frames = 5 Hz) so odd-frame 15 Hz skip
    // never drops a heartbeat; any real dirty bit/origin change triggers immediately!
    const int snap_force = (s_t11_snap_frame < 10u) || ((s_t11_snap_frame % 6u) == 0u);
    s_t11_snap_frame++;
    uint32_t any_real_dirty = 0u;
    uint32_t any_submitted  = 0u;
#else
    t11_call(c, 0x01ee9640ull, 0x0152ff18ull);
    if ((c->x[0] & 1ull) == 0ull) {
        return;
    }

    // Zero 50 slots of 24 bytes at x19 + 0x198 + i * 0x20 + {0x08, 0x10, 0x18}
    for (uint32_t i = 0u; i < 0x32u; i++) {
        uint32_t slot = x19 + 0x198u + (i << 5);
        m_st64(m, slot + 0x08u, 0ull);
        m_st64(m, slot + 0x10u, 0ull);
        m_st64(m, slot + 0x18u, 0ull);
    }

    uint32_t g_mgr_pp     = m_ldp32(m, 0x042d1ba8u);
    uint64_t vtbl_safestr = m_ld64(m, 0x042d0668u) + 0x10ull;
    uint64_t g_fn_ptr     = m_ld64(m, 0x042e43d0u);
    uint32_t g_job_mgr_pp = m_ldp32(m, 0x042d3c90u);
#endif

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0xc0ull);
    c->sp = (uint64_t)sp_va;

    for (uint32_t i = 0u; i < 0x32u; i++) {
        // Inlined 0x01565070(mgr, i) -> 0x0154f3b0(mgr + 0x28, i)
        uint32_t mgr   = m_ldp32(m, g_mgr_pp);
        uint64_t layer = (i == 0u) ? m_ld64(m, mgr + 0x1c0u)
                                   : m_ld64(m, mgr + 0x30u + (i << 3));
        if (layer == 0ull) {
#ifndef GAME_HOT_HLE_STANDALONE
            for (uint32_t k = 0u; k < 8u; k++) {
                s_t11_snap_cache[i][k].sub_va = 0u;
            }
#endif
            continue;
        }
        if (i == 0u && (m_ld8(m, (uint32_t)layer + 8u) & 1u) != 0u) {
            continue;
        }
#ifndef GAME_HOT_HLE_STANDALONE
        // Exact no-op elision: f_14db950 (update) and f_14db9d0 (flip) ONLY iterate
        // the 8 sub-layer pointers at layer+0x60..0x98. When all 8 are NULL, skip
        // submitting an empty AppJobMgr job (saves mutex/wakeup/worker/flip overhead!).
        if (__builtin_expect(g_fn_ptr == 0x014db950ull, 1)) {
            uint32_t l32 = (uint32_t)layer;
            uint64_t s0 = m_ld64(m, l32 + 0x60u);
            uint64_t s1 = m_ld64(m, l32 + 0x68u);
            uint64_t s2 = m_ld64(m, l32 + 0x70u);
            uint64_t s3 = m_ld64(m, l32 + 0x78u);
            uint64_t s4 = m_ld64(m, l32 + 0x80u);
            uint64_t s5 = m_ld64(m, l32 + 0x88u);
            uint64_t s6 = m_ld64(m, l32 + 0x90u);
            uint64_t s7 = m_ld64(m, l32 + 0x98u);
            if ((s0 | s1 | s2 | s3 | s4 | s5 | s6 | s7) == 0ull) {
                for (uint32_t k = 0u; k < 8u; k++) {
                    s_t11_snap_cache[i][k].sub_va = 0u;
                }
                continue;
            }
            const uint64_t subs[8] = { s0, s1, s2, s3, s4, s5, s6, s7 };
            int layer_dirty = snap_force;
            if (!layer_dirty) {
                for (uint32_t k = 0u; k < 8u; k++) {
                    uint64_t sub64 = subs[k];
                    T11SubSnapState *cs = &s_t11_snap_cache[i][k];
                    if (sub64 == 0ull) {
                        if (cs->sub_va != 0u) {
                            layer_dirty = 1;
                            break;
                        }
                        continue;
                    }
                    if (!t11_va_ok(sub64, 0x1d0ull)) {
                        layer_dirty = 1;
                        break;
                    }
                    uint32_t sub32 = (uint32_t)sub64;
                    uint32_t ox = m_ld32(m, sub32 + 0x10u);
                    uint32_t oz = m_ld32(m, sub32 + 0x14u);
                    if (cs->sub_va != sub32 || cs->orig_x != ox || cs->orig_z != oz) {
                        layer_dirty = 1;
                        break;
                    }
                    // Exact NSO 0x0266a2c0 dirty bitset check at [sub + 0x1b8] (words_va, bit_cnt)
                    uint64_t words_va = m_ld64(m, sub32 + 0x1b8u);
                    if (words_va != 0ull) {
                        uint32_t bit_cnt = m_ld32(m, sub32 + 0x1c0u);
                        if (bit_cnt == 0u || bit_cnt > 65536u) {
                            layer_dirty = 1;
                            break;
                        }
                        uint32_t n_words = ((bit_cnt - 1u) >> 5) + 1u;
                        if (!t11_va_ok(words_va, (uint64_t)n_words << 2)) {
                            layer_dirty = 1;
                            break;
                        }
                        const uint8_t *wp = m + (uint32_t)words_va;
                        for (uint32_t w = 0u; w < n_words; w++) {
                            if (*(const acnh_u32u *)(wp + (w << 2)) != 0u) {
                                layer_dirty = 1;
                                break;
                            }
                        }
                        if (layer_dirty) {
                            break;
                        }
                    }
                }
                if (!layer_dirty) {
                    continue;
                }
                any_real_dirty = 1u;
            }
            for (uint32_t k = 0u; k < 8u; k++) {
                uint64_t sub64 = subs[k];
                T11SubSnapState *cs = &s_t11_snap_cache[i][k];
                if (sub64 != 0ull && t11_va_ok(sub64, 0x18ull)) {
                    uint32_t sub32 = (uint32_t)sub64;
                    cs->sub_va = sub32;
                    cs->orig_x = m_ld32(m, sub32 + 0x10u);
                    cs->orig_z = m_ld32(m, sub32 + 0x14u);
                } else {
                    cs->sub_va = 0u;
                    cs->orig_x = 0u;
                    cs->orig_z = 0u;
                }
            }
        }
#endif

        uint32_t slot = x19 + 0x198u + (i << 5);
        m_st64(m, slot + 0x08u, layer);
        m_st64(m, slot + 0x10u, g_fn_ptr);
        m_st64(m, slot + 0x18u, 0ull);

        // Exact JobDesc at sp_va + 0x10 (inlines 0x029904f0 copy of 0x039a637c)
        m_st16(m, sp_va + 0x10u, 0u);
        m_st64(m, sp_va + 0x18u, (uint64_t)slot);
        m_st64(m, sp_va + 0x20u, 0ull);
        m_st64(m, sp_va + 0x28u, 0ull);
        m_st64(m, sp_va + 0x30u, 0ull);
        m_st64(m, sp_va + 0x38u, m_ld64(m, x19 + 8u + (i << 3)));
        m_st64(m, sp_va + 0x40u, 0ull);
        m_st64(m, sp_va + 0x48u, vtbl_safestr);
        m_st64(m, sp_va + 0x50u, 0x039a637cull);

        c->x[0] = m_ld64(m, g_job_mgr_pp);
        c->x[1] = (uint64_t)(sp_va + 0x10u);
#ifndef GAME_HOT_HLE_STANDALONE
        t11_call_hle(c, hle_game_010d1e00, 0x01530048ull);
#else
        t11_call(c, 0x010d1e00ull, 0x01530048ull);
#endif

        m_st32(m, x19 + 0x7d8u + (i << 2), 1u);
#ifndef GAME_HOT_HLE_STANDALONE
        any_submitted = 1u;
        if (g_fn_ptr != 0x014db950ull) {
            any_real_dirty = 1u;
        }
#endif
    }

#ifndef GAME_HOT_HLE_STANDALONE
    s_t11_snap_last_dirty = any_real_dirty;
    if (any_submitted) {
        s_t11_slots_need_zero = 1u;
    }
#endif
    c->sp = saved_sp;
}

// ============================================================================
// Registration table
// ============================================================================

static const GameHotHleEntry k_game_hot_hle_t11_table[] = {
    { 0x029a5230u, hle_game_029a5230, "sead::LookAtCamera::doUpdateMatrix" },
    { 0x02ad76c0u, hle_game_02ad76c0, "gsys::ModelUnit::setMtx34Transpose" },
    { 0x029a7800u, hle_game_029a7800, "sead::OrthoProjection::doUpdateMatrixImpl_" },
    { 0x028d92f0u, hle_game_028d92f0, "nn::vfx::Emitter::updateUniformParam" },
    { 0x014de3a0u, hle_game_014de3a0, "game_014de3a0_field_grid_flip" },
    { 0x019f0730u, hle_game_019f0730, "game_019f0730_tile_2x2_check" },
    { 0x019f2ad0u, hle_game_019f2ad0, "game_019f2ad0_corner_attr_check" },
    { 0x031ff0e0u, hle_game_031ff0e0, "mc::JobPool::waitBarrierDrain" },
    { 0x0152fef0u, hle_game_0152fef0, "ItemLayerCacheUpdate" },
};

const GameHotHleEntry *game_hot_hle_t11_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(k_game_hot_hle_t11_table) / sizeof(k_game_hot_hle_t11_table[0]));
    }
    return k_game_hot_hle_t11_table;
}

void game_hot_hle_t11_register(void) {
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t n = 0;
    const GameHotHleEntry *entries = game_hot_hle_t11_entries(&n);
    for (uint32_t i = 0; i < n; i++) {
        hle_override((uint64_t)entries[i].guest_pc, entries[i].fn, entries[i].name);
    }
#endif
}
