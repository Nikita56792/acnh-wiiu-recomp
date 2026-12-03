// Native C HLE implementations of Tier-20 (Wave 25) ACNH v1.0.0 Havok / Phive Cloth Leaves:
//   1. 0x03124910 (0.93% self, 203 insns): Havok cloth constraint + collision solver loop
//      - Direct TLS + monitor check (elides 2x rt_dispatch when monitor stream is NULL)
//      - Inlines 0x0311e6d0, 0x0311e6e0, 0x03085de0 (jump-table dispatch), 0x03124e70 (timer loop)
//   2. 0x02f5fa00 (0.57% self,  86 insns): PhiveCloth per-cloth-instance update loop
//      - Direct-calls HLE 0x02f61700 on Wii U (via t20s_call in standalone Unicorn tests)
//   3. 0x02f61700 (0.56% self, 1616 insns): PhiveCloth bone transform writeback & skinning
//      - 723 FP + 86 SIMD ops in native -O3 C with exact fmaf() for ARM64 fmla
//      - Inlines 0x02a01070 (unit scale) and 0x02ab6bb0 (10-insn bone-set vtable trampoline)
//      - Uses native sqrtf/__ieee754_sqrtf, sinf, cosf
//   4. 0x02f49e80 (0.44% self, 199 insns): Phive skeleton bone driver quat->mat33 cache builder
//      - Direct-calls HLE 0x02f577f0 / 0x02f57ac0 on Wii U
//   5. 0x02f69ee0 (0.35% self, 329 insns): Phive cloth wind force applicator
//      - Inlines 0x02f5df70 (26 insns), 0x02f63730 (43 insns), 0x02a01070 (4 insns)
//      - Inlines hot path (debug==0) of per-particle 0x02f6ac50 (151 insns) with native sinf()
//        so the per-particle loop makes ZERO rt_dispatch calls!
//   6. 0x031877e0 (0.34% self, 273 insns): Havok cloth Verlet particle integrator
//      - Elides no-op nn::util::ReferSymbol PLT, direct TLS + monitor check, inlines 0x030840c0
//      - Inlines Havok temp-stack bump alloc/free fast path + memset + Verlet integration loop
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on PPC32.
// FP contraction is disabled so separate ARM64 fmul+fadd/fsub stay 0-ULP bit-exact;
// ARM64 fmla instructions use explicit fmaf().
// ZERO lwarx/stwcx., ZERO __thread, ZERO compiler warnings under powerpc-eabi-gcc -O3 -Wall -Wextra.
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
extern void hle_game_02fb7d70(Cpu *c);
extern void hle_game_02fb7de0(Cpu *c);
extern void hle_game_02f577f0(Cpu *c);
extern void hle_game_02f57ac0(Cpu *c);
extern void hle_game_01058f00(Cpu *c);
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

#ifdef __WIIU__
extern float __ieee754_sqrtf(float);
static inline float t20s_sqrtf(float x) { return __ieee754_sqrtf(x); }
#else
static inline float t20s_sqrtf(float x) { return sqrtf(x); }
#endif

// ============================================================================
// Common endian-safe memory, FP bitcast, and dispatch helpers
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

ACNH_ALWAYS_INLINE uint32_t m_ldraw32(const uint8_t *m, uint32_t a) {
    return *(const acnh_u32u *)(m + a);
}
ACNH_ALWAYS_INLINE void m_straw32(uint8_t *m, uint32_t a, uint32_t v) {
    *(acnh_u32u *)(m + a) = v;
}

ACNH_ALWAYS_INLINE void t20s_copy_u32s(uint8_t *m, uint32_t dst, uint32_t src, uint32_t n) {
    for (uint32_t i = 0u; i < n; i++) {
        m_straw32(m, dst + (i << 2), m_ldraw32(m, src + (i << 2)));
    }
}

ACNH_ALWAYS_INLINE uint32_t t20s_f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

ACNH_ALWAYS_INLINE float t20s_u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

ACNH_ALWAYS_INLINE float t20s_fneg(float f) {
    return t20s_u32_to_f32(t20s_f32_to_u32(f) ^ 0x80000000u);
}

ACNH_ALWAYS_INLINE float t20s_fnmul(float a, float b) {
    return t20s_fneg(a * b);
}

ACNH_ALWAYS_INLINE int t20s_isnan_f32(float f) {
    return (t20s_f32_to_u32(f) & 0x7fffffffu) > 0x7f800000u;
}

ACNH_ALWAYS_INLINE int32_t t20s_fcvtzs_i32(float f) {
    if (f != f) return 0;
    if (f >= 2147483648.0f) return INT32_MAX;
    if (f <= -2147483648.0f) return INT32_MIN;
    return (int32_t)f;
}

ACNH_ALWAYS_INLINE float t20s_get_s0(const Cpu *c) {
    return v_getf32(&c->v[0], 0);
}

ACNH_ALWAYS_INLINE void t20s_set_s0(Cpu *c, float f) {
    v_set32(&c->v[0], t20s_f32_to_u32(f));
}

ACNH_ALWAYS_INLINE void t20s_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

// Havok TLS lookup: direct guest TLS read on Wii U, calls 0x02f86e40(key) in standalone tests.
ACNH_ALWAYS_INLINE uint64_t t20s_tls_get(Cpu *c, uint16_t key, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = (uint64_t)key;
    t20s_call(c, 0x02f86e40ull, ret_lr);
    return c->x[0];
#else
    (void)ret_lr;
    const uint8_t *m = c->mem;
    uint32_t tp  = (uint32_t)le_ld64(m + (uint32_t)c->tpidrro + 0x1f8u);
    uint32_t arr = (uint32_t)le_ld64(m + tp + 0x80u + (le_ld32(m + 0x04aa4094u) << 3));
    return le_ld64(m + arr + (((uint32_t)key & 0xffffu) << 3));
#endif
}

static __attribute__((noinline)) void t20s_monitor_begin(Cpu *c, uint64_t ms, uint64_t name, uint64_t ret_lr) {
    c->x[0] = ms;
    c->x[1] = name;
#ifdef GAME_HOT_HLE_STANDALONE
    t20s_call(c, 0x02fb7d70ull, ret_lr);
#else
    (void)ret_lr;
    hle_game_02fb7d70(c);
#endif
}

static __attribute__((noinline)) void t20s_monitor_end(Cpu *c, uint64_t ms, uint64_t name, uint64_t ret_lr) {
    c->x[0] = ms;
    c->x[1] = name;
#ifdef GAME_HOT_HLE_STANDALONE
    t20s_call(c, 0x02fb7de0ull, ret_lr);
#else
    (void)ret_lr;
    hle_game_02fb7de0(c);
#endif
}

// Inlined 0x02a01070: sead unit scale (fmul s0, *(f32*)0x041a9980, val)
ACNH_ALWAYS_INLINE float t20s_scale_02a01070(const uint8_t *m, float val) {
    return m_ldf32(m, 0x041a9980u) * val;
}

// ============================================================================
// 1. 0x03124910: Havok Cloth Constraint + Collision Solver Loop (203 insns)
// ============================================================================
// Signature: void (void *op, void *arg1, void *sim_data, uint32_t step, float dt)
// Inlines: 0x0311e6d0 (2 insns), 0x0311e6e0 (11 insns), 0x03085de0 (7 insns),
//          0x03124e70 (45 insns), direct Havok TLS + monitor checks.

static void t20s_inline_03124e70(uint8_t *m, uint32_t state_obj, float dt) {
    uint32_t hdr = m_ldp32(m, state_obj + 0x48u);
    int32_t cnt = (int32_t)m_ld32(m, hdr + 0x30u);
    if (cnt < 1) return;
    int64_t idx = 0;
    for (;;) {
        uint32_t st_arr = m_ldp32(m, state_obj + 0x38u);
        uint8_t st = m_ld8(m, st_arr + (uint32_t)idx);
        if (st == 3u) {
            uint32_t off = (uint32_t)idx << 2;
            uint32_t t_arr = m_ldp32(m, state_obj + 0x28u);
            float t = m_ldf32(m, t_arr + off) + dt;
            m_stf32(m, t_arr + off, t);
            t_arr = m_ldp32(m, state_obj + 0x28u);
            float cur_t = m_ldf32(m, t_arr + off);
            float lim = m_ldf32(m, m_ldp32(m, state_obj + 0x48u) + 0x3cu);
            if (cur_t > lim) {
                m_st8(m, m_ldp32(m, state_obj + 0x38u) + (uint32_t)idx, 0u);
            }
        } else if (st == 2u) {
            uint32_t off = (uint32_t)idx << 2;
            uint32_t t_arr = m_ldp32(m, state_obj + 0x28u);
            float t = m_ldf32(m, t_arr + off) + dt;
            m_stf32(m, t_arr + off, t);
            t_arr = m_ldp32(m, state_obj + 0x28u);
            float cur_t = m_ldf32(m, t_arr + off);
            float lim = m_ldf32(m, m_ldp32(m, state_obj + 0x48u) + 0x38u);
            if (cur_t > lim) {
                m_st8(m, m_ldp32(m, state_obj + 0x38u) + (uint32_t)idx, 1u);
            }
        }
        int32_t cur_cnt = (int32_t)m_ld32(m, m_ldp32(m, state_obj + 0x48u) + 0x30u);
        idx++;
        if (idx >= (int64_t)cur_cnt) break;
    }
}

static ACNH_HOT void t20s_hle_03124910(Cpu *c) {
    uint8_t *m = c->mem;
    const uint32_t op       = (uint32_t)c->x[0];
    const uint32_t arg1     = (uint32_t)c->x[1];
    const uint32_t sim_data = (uint32_t)c->x[2];
    const uint32_t step_w3  = (uint32_t)c->x[3];
    const float    dt       = t20s_get_s0(c);

    const uint32_t mon_key_va = m_ldp32(m, 0x0432a848u);
    uint64_t ms = t20s_tls_get(c, m_ld16(m, mon_key_va), 0x03124954ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t20s_monitor_begin(c, ms, 0x0398cd45ull, 0x03124964ull);
    }

    const uint32_t sim_270 = m_ldp32(m, sim_data + 0x270u);
    const int32_t  n1      = (int32_t)m_ld32(m, sim_270 + 0x90u);
    const uint32_t x28     = m_ldp32(m, sim_data + 0x18u);

    uint32_t map_obj = 0u;
    if (n1 >= 1) {
        const uint32_t key1 = m_ld32(m, sim_270 + 0x134u);
        const uint32_t arr1 = m_ldp32(m, sim_270 + 0x88u);
        for (int32_t i = 0; i < n1; i++) {
            uint32_t entry = arr1 + ((uint32_t)i << 4);
            if (m_ld32(m, entry) == key1) {
                map_obj = m_ldp32(m, entry + 8u);
                break;
            }
        }
    }

    uint32_t x23 = 0u;
    const uint32_t op_key = m_ld32(m, op + 0x20u);
    if (op_key != 0x7fffffffu) {
        const int32_t n2 = (int32_t)m_ld32(m, map_obj + 0x28u);
        if (n2 >= 1) {
            const uint32_t arr2 = m_ldp32(m, map_obj + 0x20u);
            for (int32_t i = 0; i < n2; i++) {
                uint32_t entry = arr2 + ((uint32_t)i << 4);
                if (m_ld32(m, entry) == op_key) {
                    x23 = m_ldp32(m, entry + 8u);
                    break;
                }
            }
        }
    }

    // Inlined 0x0311e6d0(x23)
    const int32_t cfg_idx = (int32_t)m_ld32(m, x23 + 0x24u);
    const uint32_t cfg_base = m_ldp32(m, op + 0x50u);

    // Inlined 0x0311e6e0(x23)
    uint32_t w23 = m_ld32(m, x23 + 0x28u);
    if (w23 == 0u) {
        uint32_t x23_18 = m_ldp32(m, x23 + 0x18u);
        int32_t  x23_24 = (int32_t)m_ld32(m, x23 + 0x24u);
        uint32_t arr50  = m_ldp32(m, x23_18 + 0x50u);
        w23 = (uint32_t)m_ld8(m, arr50 + (uint32_t)(x23_24 * 0x30) + 0x28u);
    }

    const uint32_t cfg_entry = cfg_base + (uint32_t)(cfg_idx * 0x30);
    uint32_t w24 = m_ld32(m, sim_data + 0x140u);
    float s1 = m_ldf32(m, sim_data + 0x144u);
    float s0_f = m_ldf32(m, sim_data + 0x148u);
    uint32_t w25;
    if (w24 == 1u) {
        if (m_ld8(m, cfg_entry + 0x2bu) == 0u) {
            w25 = 0u;
            w24 = 1u;
        } else {
            w24 = 2u;
            w25 = (uint32_t)((w23 != 1u) | (s1 != 1.0f) | (s0_f != 1.0f));
        }
    } else {
        w25 = (uint32_t)((w23 != 1u) | (s1 != 1.0f) | (s0_f != 1.0f));
    }

    const uint32_t iters_va = cfg_entry + 0x29u;
    uint8_t num_iters = m_ld8(m, iters_va);
    if (num_iters != 0u) {
        const uint32_t cnt_va  = cfg_entry + 0x10u;
        const uint32_t list_va = cfg_entry + 0x08u;
        uint32_t iter = 0u;
        int32_t list_cnt = (int32_t)m_ld32(m, cnt_va);
        do {
            if (list_cnt >= 1) {
                int64_t idx = 0;
                for (;;) {
                    uint32_t arr = m_ldp32(m, list_va);
                    int32_t c_idx = (int32_t)m_ld32(m, arr + (uint32_t)(idx << 2));
                    if (c_idx == -1) {
                        c->x[0] = (uint64_t)op;
                        c->x[1] = (uint64_t)arg1;
                        c->x[2] = (uint64_t)sim_data;
                        t20s_set_s0(c, dt);
                        t20s_call(c, 0x03126070ull, 0x03124b0cull);
                    } else {
                        uint32_t csets = m_ldp32(m, x28 + 0x88u);
                        uint32_t cset  = m_ldp32(m, csets + (uint32_t)(c_idx << 3));
                        // Inlined 0x03085de0(sim_data->0x278, sim_data, w24, cset, step_w3, w23)
                        uint32_t disp_obj = m_ldp32(m, sim_data + 0x278u);
                        uint32_t disp_tbl = m_ldp32(m, disp_obj + 0x18u);
                        uint64_t disp_fn  = m_ld64(m, disp_tbl + (uint32_t)((int32_t)w24 << 3));
                        c->x[0] = (uint64_t)sim_data;
                        c->x[1] = (uint64_t)cset;
                        c->x[2] = (uint64_t)step_w3;
                        c->x[3] = (uint64_t)w23;
                        t20s_call(c, disp_fn, 0x03124ad0ull);
                        // Virtual call (*(cset->vtable + 0x38))(cset, sim_data, w25)
                        uint32_t vt = m_ldp32(m, cset);
                        uint64_t vfn = m_ld64(m, vt + 0x38u);
                        c->x[0] = (uint64_t)cset;
                        c->x[1] = (uint64_t)sim_data;
                        c->x[2] = (uint64_t)w25;
                        t20s_call(c, vfn, 0x03124ae8ull);
                    }
                    list_cnt = (int32_t)m_ld32(m, cnt_va);
                    idx++;
                    if (idx >= (int64_t)list_cnt) break;
                }
                num_iters = m_ld8(m, iters_va);
            }
            iter++;
        } while (iter < (uint32_t)num_iters);
    }

    if (m_ld8(m, sim_data + 0x269u) != 0u) {
        uint32_t sd18 = m_ldp32(m, sim_data + 0x18u);
        int32_t cnt = (int32_t)m_ld32(m, sd18 + 0xa0u);
        if (cnt >= 1) {
            int64_t i = 0;
            for (;;) {
                uint32_t arr98 = m_ldp32(m, sd18 + 0x98u);
                uint32_t item = m_ldp32(m, arr98 + (uint32_t)(i << 3));
                if (m_ld32(m, item + 0x24u) == 0x13u) {
                    int32_t mcnt = (int32_t)m_ld32(m, sim_data + 0x208u);
                    uint32_t state_obj = 0u;
                    if (mcnt >= 1) {
                        uint32_t marr = m_ldp32(m, sim_data + 0x200u);
                        uint32_t key  = m_ld32(m, item + 0x20u);
                        for (int32_t j = 0; j < mcnt; j++) {
                            uint32_t ent = marr + ((uint32_t)j << 4);
                            if (m_ld32(m, ent) == key) {
                                state_obj = m_ldp32(m, ent + 8u);
                                break;
                            }
                        }
                    }
                    t20s_inline_03124e70(m, state_obj, dt);
                    sd18 = m_ldp32(m, sim_data + 0x18u);
                }
                int32_t cur_cnt = (int32_t)m_ld32(m, sd18 + 0xa0u);
                i++;
                if (i >= (int64_t)cur_cnt) break;
            }
        }
    }

    ms = t20s_tls_get(c, m_ld16(m, m_ldp32(m, 0x0432a848u)), 0x03124bd0ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t20s_monitor_end(c, ms, 0x0396dc87ull, c->x[30]);
    }
}

// ============================================================================
// 3. 0x02f61700: PhiveCloth Bone Transform Writeback & Skinning (1616 insns)
// ============================================================================
// Signature: bool (void *self, int32_t idx, Mat34 *mat, void *x3_ref, void *x4_err, uint32_t w5, float s0_dt)
// Defined before 0x02f5fa00 so 0x02f5fa00 can direct-call it on Wii U.

ACNH_ALWAYS_INLINE uint32_t t20s_cloth_entry(const uint8_t *m, uint32_t self, int32_t idx) {
    uint32_t cnt = m_ld32(m, self + 0x10u);
    uint32_t arr = m_ldp32(m, self + 0x18u);
    return (cnt > (uint32_t)idx) ? (arr + (uint32_t)(idx * 0x48)) : arr;
}

ACNH_ALWAYS_INLINE void t20s_mul_mat34_34(
    const float *a, const float *b, float *out)
{
    // Exact ARM64 fmul + fmla + fmla + fadd([0,0,0,a_row[3]]) ordering
    for (int r = 0; r < 3; r++) {
        float ar0 = a[r * 4 + 0];
        float ar1 = a[r * 4 + 1];
        float ar2 = a[r * 4 + 2];
        float ar3 = a[r * 4 + 3];
        for (int k = 0; k < 4; k++) {
            float t = b[0 * 4 + k] * ar0;
            t = fmaf(b[1 * 4 + k], ar1, t);
            t = fmaf(b[2 * 4 + k], ar2, t);
            out[r * 4 + k] = (k == 3 ? ar3 : 0.0f) + t;
        }
    }
}

static ACNH_HOT void t20s_hle_02f61700(Cpu *c) {
    uint8_t *m = c->mem;
    const uint32_t self     = (uint32_t)c->x[0];
    const int32_t  c_idx    = (int32_t)(uint32_t)c->x[1];
    const uint32_t mat_in   = (uint32_t)c->x[2];
    const uint32_t x3_ref   = (uint32_t)c->x[3];
    const uint32_t x4_err   = (uint32_t)c->x[4];
    const uint32_t w5_flag  = (uint32_t)c->x[5];
    const float    dt_s12   = t20s_get_s0(c);

    const uint32_t x22 = m_ldp32(m, self + 0x50u);
    if (!x22) { c->x[0] = 0ull; return; }
    uint32_t x22_28 = m_ldp32(m, x22 + 0x28u);
    if (!x22_28) { c->x[0] = 0ull; return; }

    const uint32_t entry0 = t20s_cloth_entry(m, self, c_idx);
    const uint32_t root   = m_ldp32(m, entry0);
    if (!root) { c->x[0] = 0ull; return; }

    float blend_s14;
    if (w5_flag & 1u) {
        blend_s14 = 1.0f;
    } else {
        blend_s14 = m_ldf32(m, entry0 + 0x1cu);
        if (blend_s14 == 0.0f) {
            c->x[0] = 1ull;
            return;
        }
    }

    // Reserve scratch stack buffers (mat_d0: 48B, mat_140: 48B, mat_170: 48B)
    const uint64_t saved_sp = c->sp;
    const uint32_t frame_sp = (uint32_t)(saved_sp - 0xa0ull);
    const uint32_t mat_d0   = frame_sp + 0x00u; // 48B (corresponds to x29 - 0xd0)
    const uint32_t mat_140  = frame_sp + 0x30u; // 48B (corresponds to sp + 0x140)
    const uint32_t mat_170  = frame_sp + 0x60u; // 48B (corresponds to sp + 0x170)
    c->sp = (uint64_t)frame_sp;

    float off_x, off_y, off_z; // sp+0xa4, sp+0xa0, sp+0x9c
    if ((m_ld8(m, entry0 + 0x1bu) & 0x10u) == 0u) {
        uint32_t g = m_ldp32(m, 0x042d06b0u);
        off_x = m_ldf32(m, g + 0u);
        off_y = m_ldf32(m, g + 4u);
        off_z = m_ldf32(m, g + 8u);
    } else {
        uint32_t tgt28 = x22_28;
        if (x3_ref != 0u) {
            uint32_t r50 = m_ldp32(m, x3_ref + 0x50u);
            tgt28 = r50 ? m_ldp32(m, r50 + 0x28u) : 0u;
        }
        if (tgt28 != 0u) {
            uint32_t arr38 = m_ldp32(m, tgt28 + 0x38u);
            uint32_t obj = m_ldp32(m, m_ldp32(m, arr38));
            uint64_t vfn = m_ld64(m, m_ldp32(m, obj) + 0x70u);
            c->x[0] = (uint64_t)obj;
            c->x[1] = (uint64_t)mat_d0;
            c->x[2] = 0ull;
            t20s_call(c, vfn, 0x02f617f4ull);
            off_x = m_ldf32(m, mat_d0 + 0x0cu);
            off_y = m_ldf32(m, mat_d0 + 0x1cu);
            off_z = m_ldf32(m, mat_d0 + 0x2cu);
        } else {
            off_x = 0.0f;
            off_y = 0.0f;
            off_z = 0.0f;
        }
    }

    const int32_t mesh_cnt = (int32_t)m_ld32(m, root + 0x38u);
    if (mesh_cnt < 1) {
        c->sp = saved_sp;
        c->x[0] = 1ull;
        return;
    }

    // Persistent Cramer inverse scratch slots (match ARM64 stack layout if det == 0)
    float inv_00 = 0.0f, inv_04 = 0.0f, inv_08 = 0.0f, inv_0c = 0.0f;
    float inv_10 = 0.0f, inv_14 = 0.0f, inv_18 = 0.0f, inv_1c = 0.0f;
    float inv_5c = 0.0f;

    for (int32_t mesh_idx = 0; mesh_idx < mesh_cnt; mesh_idx++) {
        uint32_t mesh_arr = m_ldp32(m, root + 0x30u);
        uint32_t mesh = m_ldp32(m, mesh_arr + ((uint32_t)mesh_idx << 3));
        if (!mesh) continue;
        int32_t bone_cnt = (int32_t)m_ld32(m, mesh + 0x20u);
        if (bone_cnt < 1) continue;

        for (int32_t bone_idx = 0; bone_idx < bone_cnt; bone_idx++) {
            // 3-level bounds-clamped lookup of bone_cfg (x27)
            uint32_t a1_cnt = m_ld32(m, x22 + 8u);
            uint32_t a1_ptr = m_ldp32(m, x22 + 0x10u);
            uint32_t lvl1   = (a1_cnt > (uint32_t)c_idx) ? (a1_ptr + ((uint32_t)c_idx << 4)) : a1_ptr;

            uint32_t a2_cnt = m_ld32(m, lvl1);
            uint32_t a2_ptr = m_ldp32(m, lvl1 + 8u);
            uint32_t lvl2   = ((uint32_t)mesh_idx < a2_cnt) ? (a2_ptr + ((uint32_t)mesh_idx << 4)) : a2_ptr;

            uint32_t a3_cnt = m_ld32(m, lvl2);
            uint32_t a3_ptr = m_ldp32(m, lvl2 + 8u);
            uint32_t bone_cfg = ((uint32_t)bone_idx < a3_cnt) ? (a3_ptr + (uint32_t)bone_idx * 0xa8u) : a3_ptr;

            int16_t b0 = (int16_t)m_ld16(m, bone_cfg + 0x70u);
            if (b0 == -1) continue;
            int16_t b1 = (int16_t)m_ld16(m, bone_cfg + 0x72u);
            uint32_t bflags = m_ld32(m, bone_cfg + 0x84u);
            if (b1 == -1 || (bflags & 1u) == 0u) continue;

            // Load 4x vec4 transform from mesh->0x18 + bone_idx * 0x40
            uint32_t bsrc = m_ldp32(m, mesh + 0x18u) + ((uint32_t)bone_idx << 6);
            float c0x = m_ldf32(m, bsrc + 0x00u);
            float c0y = m_ldf32(m, bsrc + 0x04u);
            float c0z = m_ldf32(m, bsrc + 0x08u);
            float c1x = m_ldf32(m, bsrc + 0x10u);
            float c1y = m_ldf32(m, bsrc + 0x14u);
            float c1z = m_ldf32(m, bsrc + 0x18u);
            float c2x = m_ldf32(m, bsrc + 0x20u);
            float c2y = m_ldf32(m, bsrc + 0x24u);
            float c2z = m_ldf32(m, bsrc + 0x28u);
            float px  = m_ldf32(m, bsrc + 0x30u);
            float py  = m_ldf32(m, bsrc + 0x34u);
            float pz  = m_ldf32(m, bsrc + 0x38u);

            uint32_t cur_entry = t20s_cloth_entry(m, self, c_idx);
            if (m_ld8(m, cur_entry + 0x19u) & 0x20u) {
                c->sp = saved_sp;
                c->x[0] = 0ull;
                return;
            }

            // NaN check on all 12 floats
            if (__builtin_expect(
                    t20s_isnan_f32(c0z) || t20s_isnan_f32(c0x) || t20s_isnan_f32(c0y) ||
                    t20s_isnan_f32(c1x) || t20s_isnan_f32(c1y) || t20s_isnan_f32(c1z) ||
                    t20s_isnan_f32(c2x) || t20s_isnan_f32(c2y) || t20s_isnan_f32(pz)  ||
                    t20s_isnan_f32(py)  || t20s_isnan_f32(px)  || t20s_isnan_f32(c2z), 0)) {
                if (x4_err != 0u) {
                    uint64_t r18_18 = m_ld64(m, m_ldp32(m, root + 0x18u) + 0x18u);
                    uint64_t name_ptr = r18_18 & ~1ull;
                    c->x[0] = (uint64_t)x22;
                    c->x[1] = (uint64_t)(uint32_t)c_idx;
                    c->x[2] = (uint64_t)(uint32_t)mesh_idx;
                    c->x[3] = (uint64_t)(uint32_t)bone_idx;
                    c->x[8] = (uint64_t)mat_d0;
                    t20s_call(c, 0x02f64280ull, 0x02f62fb4ull);
                    uint64_t vfn = m_ld64(m, m_ldp32(m, mat_d0) + 0x18u);
                    c->x[0] = (uint64_t)mat_d0;
                    t20s_call(c, vfn, 0x02f62fc4ull);
                    c->x[0] = (uint64_t)x4_err;
                    c->x[1] = 0x03953f25ull;
                    c->x[2] = name_ptr;
                    c->x[3] = (uint64_t)(uint32_t)bone_idx;
                    c->x[4] = m_ld64(m, mat_d0 + 8u);
                    t20s_call(c, 0x02990820ull, 0x02f62fe0ull);
                }
                uint32_t ee = t20s_cloth_entry(m, self, c_idx);
                m_st32(m, ee + 0x18u, m_ld32(m, ee + 0x18u) | 0x2000u);
                c->sp = saved_sp;
                c->x[0] = 0ull;
                return;
            }

            // Normalize col0 (s26=c0x, s27=c0y, s15=c0z)
            {
                float nsq = (c0z * c0z) + (c0x * c0x + c0y * c0y);
                float len = t20s_sqrtf(nsq);
                if (len > 0.0f) {
                    float inv = 1.0f / len;
                    c0x = c0x * inv;
                    c0y = c0y * inv;
                    c0z = c0z * inv;
                }
            }
            // Normalize col1 (x29-0xe0: c1x, c1y, c1z)
            {
                float nsq = (c1x * c1x + c1y * c1y) + (c1z * c1z);
                float len = t20s_sqrtf(nsq);
                if (len > 0.0f) {
                    float inv = 1.0f / len;
                    c1x = inv * c1x;
                    c1y = inv * c1y;
                    c1z = inv * c1z;
                }
            }
            // Normalize col2 (x29-0xf0: c2x, c2y, c2z)
            {
                float nsq = (c2x * c2x + c2y * c2y) + (c2z * c2z);
                float len = t20s_sqrtf(nsq);
                if (len > 0.0f) {
                    float inv = 1.0f / len;
                    c2x = inv * c2x;
                    c2y = inv * c2y;
                    c2z = inv * c2z;
                }
            }

            // Optional parent-aim alignment (entry[0x19] & 8 && bone_cfg->0x78 >= 0)
            cur_entry = t20s_cloth_entry(m, self, c_idx);
            int32_t parent_idx = (int32_t)m_ld32(m, bone_cfg + 0x78u);
            if ((m_ld8(m, cur_entry + 0x19u) & 8u) && parent_idx >= 0) {
                uint32_t psrc = m_ldp32(m, mesh + 0x18u) + ((uint32_t)parent_idx << 6) + 0x30u;
                float ax = m_ldf32(m, psrc + 0u) - px;
                float ay = m_ldf32(m, psrc + 4u) - py;
                float az = m_ldf32(m, psrc + 8u) - pz;
                {
                    float nsq = (az * az) + (ax * ax + ay * ay);
                    float len = t20s_sqrtf(nsq);
                    if (len > 0.0f) {
                        float inv = 1.0f / len;
                        ax = inv * ax;
                        ay = inv * ay;
                        az = inv * az;
                    }
                }
                uint32_t bf = m_ld32(m, bone_cfg + 0x84u);
                if (bf & 2u) {
                    if (bf & 4u) {
                        c0x = t20s_fneg(ax);
                        c0y = t20s_fneg(ay);
                        c0z = t20s_fneg(az);
                    } else {
                        c0x = ax;
                        c0y = ay;
                        c0z = az;
                    }
                } else {
                    // Cramer's rule 3x3 inverse of [c0, c1, c2] (02f61914..02f61a4c)
                    float s6_t = (c1y * c2z) - (c1z * c2y);
                    float s16_t = c0z * c2y;
                    float s17_t = c0y * c2z;
                    float s18_t = s16_t - s17_t;
                    float det = (c0x * s6_t) + (c1x * s18_t);
                    float s7_t = (c0y * c1z) - (c0z * c1y);
                    det = (c2x * s7_t) + det;
                    float s19_v = inv_5c;
                    if (det != 0.0f) {
                        float inv_det = 1.0f / det;
                        float t19 = (c1x * c2z) - (c1z * c2x);
                        float t16 = s17_t - s16_t;
                        float t20 = (c1x * c2y) - (c1y * c2x);
                        inv_08 = s6_t * inv_det;
                        inv_14 = t20s_fnmul(t19, inv_det);
                        s19_v  = t20s_fnmul(t16, inv_det);
                        inv_18 = t20 * inv_det;
                        inv_1c = s19_v;
                        float t6 = (c0x * c2z) - (c0z * c2x);
                        s19_v = t6 * inv_det;
                        float t6b = (c0x * c2y) - (c0y * c2x);
                        inv_0c = t20s_fnmul(t6b, inv_det);
                        inv_10 = s7_t * inv_det;
                        float t6c = (c0x * c1z) - (c0z * c1x);
                        inv_04 = t20s_fnmul(t6c, inv_det);
                        float t6d = (c0x * c1y) - (c0y * c1x);
                        inv_00 = t6d * inv_det;
                    }
                    inv_5c = s19_v;
                    // Transform aim into local frame: lx=s6, ly=s7, lz=s16
                    float lx = ((inv_08 * ax) + (inv_14 * ay)) + (az * inv_18);
                    float ly = ((inv_1c * ax) + (s19_v * ay)) + (az * inv_0c);
                    float lz = ((inv_10 * ax) + (inv_04 * ay)) + (az * inv_00);

                    // Quaternion rotate (lx, ly, lz) by bone_cfg->0x88 (q0=x, q1=y, q2=z, q3=w)
                    float qx = m_ldf32(m, bone_cfg + 0x88u);
                    float qy = m_ldf32(m, bone_cfg + 0x8cu);
                    float qz = m_ldf32(m, bone_cfg + 0x90u);
                    float qw = m_ldf32(m, bone_cfg + 0x94u);
                    float rx, ry, rz, rw;
                    if ((bf & 4u) == 0u) {
                        rx = ((lz * qy) - (ly * qz)) + (lx * qw);
                        ry = (ly * qw) + ((lx * qz) - (lz * qx));
                        rz = (lz * qw) + ((ly * qx) - (lx * qy));
                        rw = (t20s_fnmul(lx, qx) - (ly * qy)) - (lz * qz);
                    } else {
                        rx = ((qz * ly) - (qy * lz)) - (qw * lx);
                        ry = ((qx * lz) - (qz * lx)) - (qw * ly);
                        rz = ((qy * lx) - (qx * ly)) - (qw * lz);
                        rw = ((qy * ly) + (qx * lx)) + (qz * lz);
                    }
                    float ux = ((qy * rz) + ((qw * rx) - (qz * ry))) - (qx * rw);
                    float uy = (((qz * rx) + (qw * ry)) - (qx * rz)) - (qy * rw);
                    float uz = ((qw * rz) + ((qx * ry) - (qy * rx))) - (qz * rw);

                    // Map back to world frame & overwrite selected axis
                    int32_t mode34 = (int32_t)m_ld32(m, t20s_cloth_entry(m, self, c_idx) + 0x34u);
                    int32_t axis = mode34 / 2;
                    if (axis == 0) {
                        float nx = ((c0x * ux) + (c1x * uy)) + (c2x * uz);
                        float ny = ((c0y * ux) + (c1y * uy)) + (c2y * uz);
                        float nz = ((c0z * ux) + (c1z * uy)) + (c2z * uz);
                        c0x = nx; c0y = ny; c0z = nz;
                    } else if (axis == 2) {
                        float nx = ((c0x * ux) + (c1x * uy)) + (c2x * uz);
                        float ny = ((c0y * ux) + (c1y * uy)) + (c2y * uz);
                        float nz = ((c0z * ux) + (c1z * uy)) + (c2z * uz);
                        c2x = nx; c2y = ny; c2z = nz;
                    } else if (axis == 1) {
                        float nx = ((c0x * ux) + (c1x * uy)) + (c2x * uz);
                        float ny = ((c0y * ux) + (c1y * uy)) + (c2y * uz);
                        float nz = ((c0z * ux) + (c1z * uy)) + (c2z * uz);
                        c1x = nx; c1y = ny; c1z = nz;
                    }
                }

                // Orthonormalize basis according to mode34 (02f61c94..02f621c0)
                int32_t mode34 = (int32_t)m_ld32(m, t20s_cloth_entry(m, self, c_idx) + 0x34u);
                int32_t axis = mode34 / 2;
                if (axis == 0) {
                    if ((mode34 & 1) == 0) {
                        // c1 = normalize(c2 x c0), c2 = c0 x c1
                        float tx = (c0z * c2y) - (c0y * c2z);
                        float ty = (c0x * c2z) - (c0z * c2x);
                        float tz = (c0y * c2x) - (c0x * c2y);
                        c1x = tx; c1y = ty; c1z = tz;
                        float len = t20s_sqrtf((tz * tz) + (tx * tx + ty * ty));
                        if (len > 0.0f) {
                            float inv = 1.0f / len;
                            c1x = inv * c1x; c1y = inv * c1y; c1z = inv * c1z;
                        }
                        float nx = (c0y * c1z) - (c0z * c1y);
                        float ny = (c0z * c1x) - (c0x * c1z);
                        float nz = (c0x * c1y) - (c0y * c1x);
                        c2x = nx; c2y = ny; c2z = nz;
                    } else {
                        // c2 = normalize(c0 x c1), c1 = c2 x c0
                        float tx = (c0y * c1z) - (c0z * c1y);
                        float ty = (c0z * c1x) - (c0x * c1z);
                        float tz = (c0x * c1y) - (c0y * c1x);
                        c2x = tx; c2y = ty; c2z = tz;
                        float len = t20s_sqrtf((tz * tz) + (tx * tx + ty * ty));
                        if (len > 0.0f) {
                            float inv = 1.0f / len;
                            c2x = inv * c2x; c2y = inv * c2y; c2z = inv * c2z;
                        }
                        float nx = (c0z * c2y) - (c0y * c2z);
                        float ny = (c0x * c2z) - (c0z * c2x);
                        float nz = (c0y * c2x) - (c0x * c2y);
                        c1x = nx; c1y = ny; c1z = nz;
                    }
                } else if (axis == 2) {
                    if ((mode34 & 1) == 0) {
                        // c0 = normalize(c1 x c2), c1 = c2 x c0
                        c0x = (c1y * c2z) - (c1z * c2y);
                        c0y = (c1z * c2x) - (c2z * c1x);
                        c0z = (c2y * c1x) - (c1y * c2x);
                        float len = t20s_sqrtf((c0z * c0z) + (c0x * c0x + c0y * c0y));
                        if (len > 0.0f) {
                            float inv = 1.0f / len;
                            c0x = c0x * inv; c0y = inv * c0y; c0z = inv * c0z;
                        }
                        float nx = (c0z * c2y) - (c0y * c2z);
                        float ny = (c0x * c2z) - (c0z * c2x);
                        float nz = (c0y * c2x) - (c0x * c2y);
                        c1x = nx; c1y = ny; c1z = nz;
                    } else {
                        // c1 = normalize(c2 x c0), c0 = c1 x c2
                        float tx = (c0z * c2y) - (c0y * c2z);
                        float ty = (c0x * c2z) - (c0z * c2x);
                        float tz = (c0y * c2x) - (c0x * c2y);
                        c1x = tx; c1y = ty; c1z = tz;
                        float len = t20s_sqrtf((tz * tz) + (tx * tx + ty * ty));
                        if (len > 0.0f) {
                            float inv = 1.0f / len;
                            c1x = inv * c1x; c1y = inv * c1y; c1z = inv * c1z;
                        }
                        c0x = (c1y * c2z) - (c1z * c2y);
                        c0y = (c1z * c2x) - (c2z * c1x);
                        c0z = (c2y * c1x) - (c1y * c2x);
                    }
                } else if (axis == 1) {
                    if ((mode34 & 1) == 0) {
                        // c0 = normalize(c1 x c2), c2 = c0 x c1
                        c0x = (c1y * c2z) - (c1z * c2y);
                        c0y = (c1z * c2x) - (c2z * c1x);
                        c0z = (c2y * c1x) - (c1y * c2x);
                        float len = t20s_sqrtf((c0z * c0z) + (c0x * c0x + c0y * c0y));
                        if (len > 0.0f) {
                            float inv = 1.0f / len;
                            c0x = c0x * inv; c0y = inv * c0y; c0z = inv * c0z;
                        }
                        float nx = (c0y * c1z) - (c0z * c1y);
                        float ny = (c0z * c1x) - (c0x * c1z);
                        float nz = (c0x * c1y) - (c0y * c1x);
                        c2x = nx; c2y = ny; c2z = nz;
                    } else {
                        // c2 = normalize(c0 x c1), c0 = c1 x c2
                        float tx = (c0y * c1z) - (c0z * c1y);
                        float ty = (c0z * c1x) - (c0x * c1z);
                        float tz = (c0x * c1y) - (c0y * c1x);
                        c2x = tx; c2y = ty; c2z = tz;
                        float len = t20s_sqrtf((tz * tz) + (tx * tx + ty * ty));
                        if (len > 0.0f) {
                            float inv = 1.0f / len;
                            c2x = inv * c2x; c2y = inv * c2y; c2z = inv * c2z;
                        }
                        c0x = (c1y * c2z) - (c1z * c2y);
                        c0y = (c1z * c2x) - (c2z * c1x);
                        c0z = (c2y * c1x) - (c1y * c2x);
                    }
                }
            }

            // Add offset_pos to pos (02f6250c..02f62528)
            float tx = off_x + px;
            float ty = off_y + py;
            float tz = off_z + pz;

            // Optional world-space transform (*mat_in) * M when bit 17 of self->0x48 && !(w5 & 1)
            if ((m_ld32(m, self + 0x48u) & (1u << 17)) && ((w5_flag & 1u) == 0u)) {
                float a[12], b[12], r[12];
                for (int k = 0; k < 12; k++) a[k] = m_ldf32(m, mat_in + ((uint32_t)k << 2));
                b[0] = c0x; b[1] = c1x; b[2]  = c2x; b[3]  = tx;
                b[4] = c0y; b[5] = c1y; b[6]  = c2y; b[7]  = ty;
                b[8] = c0z; b[9] = c1z; b[10] = c2z; b[11] = tz;
                t20s_mul_mat34_34(a, b, r);
                c0x = r[0]; c1x = r[1]; c2x = r[2];  tx = r[3];
                c0y = r[4]; c1y = r[5]; c2y = r[6];  ty = r[7];
                c0z = r[8]; c1z = r[9]; c2z = r[10]; tz = r[11];
            }

            // Optional secondary velocity-driven roll/tilt (entry[0x1b] & 8) (02f62628..02f629c8)
            cur_entry = t20s_cloth_entry(m, self, c_idx);
            if (m_ld8(m, cur_entry + 0x1bu) & 8u) {
                uint32_t s_cnt = m_ld32(m, x22 + 0x18u);
                uint32_t s_ptr = m_ldp32(m, x22 + 0x20u);
                uint32_t s_ent = (s_cnt > (uint32_t)c_idx) ? (s_ptr + (uint32_t)c_idx * 0x38u) : s_ptr;
                int32_t si0 = (int32_t)m_ld32(m, s_ent + 0x30u);
                int32_t si1 = (int32_t)m_ld32(m, s_ent + 0x34u);

                uint32_t l1_cnt = m_ld32(m, x22 + 8u);
                uint32_t l1_ptr = m_ldp32(m, x22 + 0x10u);
                uint32_t l1 = (l1_cnt > (uint32_t)c_idx) ? (l1_ptr + ((uint32_t)c_idx << 4)) : l1_ptr;
                uint32_t l2_cnt = m_ld32(m, l1);
                uint32_t l2_ptr = m_ldp32(m, l1 + 8u);
                uint32_t l2 = (l2_cnt > (uint32_t)si0) ? (l2_ptr + ((uint32_t)si0 << 4)) : l2_ptr;
                uint32_t l3_cnt = m_ld32(m, l2);
                uint32_t l3_ptr = m_ldp32(m, l2 + 8u);
                uint32_t sb = (l3_cnt > (uint32_t)si1) ? (l3_ptr + (uint32_t)si1 * 0xa8u) : l3_ptr;

                int16_t sb0 = (int16_t)m_ld16(m, sb + 0x70u);
                int16_t sb1 = (int16_t)m_ld16(m, sb + 0x72u);
                uint32_t arr38 = m_ldp32(m, m_ldp32(m, x22 + 0x28u) + 0x38u);
                uint32_t obj = m_ldp32(m, m_ldp32(m, arr38 + (uint32_t)((int32_t)sb0 << 3)));
                uint64_t vfn = m_ld64(m, m_ldp32(m, obj) + 0x70u);
                c->x[0] = (uint64_t)obj;
                c->x[1] = (uint64_t)mat_d0;
                c->x[2] = (uint64_t)(uint32_t)(int32_t)sb1;
                t20s_call(c, vfn, 0x02f626d0ull);

                // Invert mat_d0 into mat_170 via 0x01058f00
                c->x[0] = (uint64_t)mat_170;
                c->x[1] = (uint64_t)mat_d0;
#ifdef GAME_HOT_HLE_STANDALONE
                t20s_call(c, 0x01058f00ull, 0x02f626dcull);
#else
                hle_game_01058f00(c);
#endif
                float i00 = m_ldf32(m, mat_170 + 0x00u);
                float i01 = m_ldf32(m, mat_170 + 0x04u);
                float i02 = m_ldf32(m, mat_170 + 0x08u);
                float i03 = m_ldf32(m, mat_170 + 0x0cu);
                float i10 = m_ldf32(m, mat_170 + 0x10u);
                float i11 = m_ldf32(m, mat_170 + 0x14u);
                float i12 = m_ldf32(m, mat_170 + 0x18u);
                float i13 = m_ldf32(m, mat_170 + 0x1cu);
                float i20 = m_ldf32(m, mat_170 + 0x20u);
                float i21 = m_ldf32(m, mat_170 + 0x24u);
                float i22 = m_ldf32(m, mat_170 + 0x28u);
                float i23 = m_ldf32(m, mat_170 + 0x2cu);

                float lx = i03 + (((i00 * tx) + (i01 * ty)) + (i02 * tz));
                float ly = i13 + (((i10 * tx) + (i11 * ty)) + (i12 * tz));
                float lz = i23 + (((i20 * tx) + (i21 * ty)) + (i22 * tz));

                float prev_lx = m_ldf32(m, bone_cfg + 0x98u);
                float prev_ly = m_ldf32(m, bone_cfg + 0x9cu);
                uint32_t g0 = m_ldp32(m, 0x042d06b0u);
                float dx, dy, dz;
                if (prev_lx == m_ldf32(m, g0 + 0u) &&
                    prev_ly == m_ldf32(m, g0 + 4u) &&
                    m_ldf32(m, bone_cfg + 0xa0u) == m_ldf32(m, g0 + 8u)) {
                    dx = m_ldf32(m, g0 + 0u);
                    dy = m_ldf32(m, g0 + 4u);
                    dz = m_ldf32(m, g0 + 8u);
                } else {
                    float prev_lz = m_ldf32(m, bone_cfg + 0xa0u);
                    dx = lx - prev_lx;
                    dy = ly - prev_ly;
                    dz = lz - prev_lz;
                }
                m_stf32(m, bone_cfg + 0x98u, lx);
                m_stf32(m, bone_cfg + 0x9cu, ly);
                m_stf32(m, bone_cfg + 0xa0u, lz);

                uint32_t te = t20s_cloth_entry(m, self, c_idx);
                uint32_t ax_sel = m_ld32(m, te + 0x40u);
                float vx = (ax_sel == 1u) ? c2x : c1x;
                float vy = (ax_sel == 1u) ? c2y : c1y;
                float vz = (ax_sel == 1u) ? c2z : c1z;

                float mx = ((i00 * vx) + (i01 * vy)) + (i02 * vz);
                float my = ((i10 * vx) + (i11 * vy)) + (i12 * vz);
                float mz = ((i20 * vx) + (i21 * vy)) + (i22 * vz);

                float dot = (dz * mz) + ((dx * mx) + (dy * my));
                float gain = m_ldf32(m, te + 0x38u);
                float lim  = m_ldf32(m, te + 0x3cu);
                float neg_lim = t20s_fneg(lim);
                float scaled = (gain * dot) * m_ldf32(m, 0x039d6280u);
                float unit_s = t20s_scale_02a01070(m, 1.0f);
                float deg = ((scaled / unit_s) / dt_s12) / m_ldf32(m, 0x039d6108u);
                float clamped = (deg > lim) ? lim : deg;
                clamped = (deg < neg_lim) ? neg_lim : clamped;
                float prev_deg = m_ldf32(m, bone_cfg + 0xa4u);
                float smooth = prev_deg + ((clamped - prev_deg) * 0.5f);
                m_stf32(m, bone_cfg + 0xa4u, smooth);

                float rad = smooth * m_ldf32(m, 0x039d5eccu);
                float sn = sinf(rad);
                float cs = cosf(rad);
                float z0 = 0.0f;
                float s1_t = sn * z0;
                float s2_t = cs * z0;
                float s4_t = s2_t * z0;
                float s3_t = s1_t * z0;
                float r22 = s1_t - s2_t;
                float r1  = s1_t + s2_t;
                float r2  = cs + s3_t;
                float r3  = s4_t - sn;

                float nc0x = ((c1x * z0) + c0x) - (c2x * z0);
                float nc0y = ((c1y * z0) + c0y) - (c2y * z0);
                float nc0z = ((c1z * z0) + c0z) - (c2z * z0);

                float nc1x = ((r22 * c0x) + (c1x * r2)) + (sn * c2x);
                float nc1y = ((r22 * c0y) + (r2 * c1y)) + (sn * c2y);
                float nc1z = ((r22 * c0z) + (r2 * c1z)) + (sn * c2z);

                float nc2x = ((r1 * c0x) + (c1x * r3)) + (cs * c2x);
                float nc2y = ((r1 * c0y) + (c1y * r3)) + (cs * c2y);
                float nc2z = ((r1 * c0z) + (r3 * c1z)) + (cs * c2z);

                c0x = nc0x; c0y = nc0y; c0z = nc0z;
                c1x = nc1x; c1y = nc1y; c1z = nc1z;
                c2x = nc2x; c2y = nc2y; c2z = nc2z;
            }

            // Optional animation blend (blend_s14 != 1.0f) (02f629cc..02f62d44)
            if (blend_s14 != 1.0f) {
                int16_t bb0 = (int16_t)m_ld16(m, bone_cfg + 0x70u);
                int16_t bb1 = (int16_t)m_ld16(m, bone_cfg + 0x72u);
                uint32_t arr38 = m_ldp32(m, m_ldp32(m, x22 + 0x28u) + 0x38u);
                uint32_t obj = m_ldp32(m, m_ldp32(m, arr38 + (uint32_t)((int32_t)bb0 << 3)));
                uint64_t vfn = m_ld64(m, m_ldp32(m, obj) + 0x70u);
                c->x[0] = (uint64_t)obj;
                c->x[1] = (uint64_t)mat_d0;
                c->x[2] = (uint64_t)(uint32_t)(int32_t)bb1;
                t20s_call(c, vfn, 0x02f629fcull);

                float a00 = m_ldf32(m, mat_d0 + 0x00u);
                float a01 = m_ldf32(m, mat_d0 + 0x04u);
                float a02 = m_ldf32(m, mat_d0 + 0x08u);
                float a03 = m_ldf32(m, mat_d0 + 0x0cu);
                float a10 = m_ldf32(m, mat_d0 + 0x10u);
                float a11 = m_ldf32(m, mat_d0 + 0x14u);
                float a12 = m_ldf32(m, mat_d0 + 0x18u);
                float a13 = m_ldf32(m, mat_d0 + 0x1cu);
                float a20 = m_ldf32(m, mat_d0 + 0x20u);
                float a21 = m_ldf32(m, mat_d0 + 0x24u);
                float a22 = m_ldf32(m, mat_d0 + 0x28u);
                float a23 = m_ldf32(m, mat_d0 + 0x2cu);

                float b0x = a00 + blend_s14 * (c0x - a00);
                float b0y = a10 + blend_s14 * (c0y - a10);
                float b0z = a20 + blend_s14 * (c0z - a20);
                c1x = a01 + blend_s14 * (c1x - a01);
                c1y = a11 + blend_s14 * (c1y - a11);
                c1z = a21 + blend_s14 * (c1z - a21);
                c2x = a02 + blend_s14 * (c2x - a02);
                c2y = a12 + blend_s14 * (c2y - a12);
                c2z = a22 + blend_s14 * (c2z - a22);

                float len0 = t20s_sqrtf((b0x * b0x + b0y * b0y) + b0z * b0z);
                if (len0 > 0.0f) {
                    float inv = 1.0f / len0;
                    b0x = b0x * inv; b0y = b0y * inv; b0z = b0z * inv;
                }
                float sc0 = m_ldf32(m, bone_cfg + 0x30u);
                b0x = b0x * sc0; b0y = b0y * sc0; b0z = b0z * sc0;

                float dtx = tx - a03;
                float dty = ty - a13;
                float dtz = tz - a23;

                // c2 = normalize(b0 x c1) * sc2
                c2x = (b0y * c1z) - (b0z * c1y);
                c2y = (b0z * c1x) - (c1z * b0x);
                c2z = (b0x * c1y) - (b0y * c1x);
                float len2 = t20s_sqrtf((c2z * c2z) + (c2x * c2x + c2y * c2y));
                if (len2 > 0.0f) {
                    float inv = 1.0f / len2;
                    c2x = inv * c2x; c2y = inv * c2y; c2z = inv * c2z;
                }
                tx = a03 + blend_s14 * dtx;
                ty = a13 + blend_s14 * dty;
                tz = a23 + blend_s14 * dtz;

                float sc2 = m_ldf32(m, bone_cfg + 0x38u);
                c2x = sc2 * c2x; c2y = sc2 * c2y; c2z = sc2 * c2z;

                // c1 = normalize(c2 x b0) * sc1
                c1x = (b0z * c2y) - (b0y * c2z);
                c1y = (b0x * c2z) - (b0z * c2x);
                c1z = (b0y * c2x) - (b0x * c2y);
                float len1 = t20s_sqrtf((c1z * c1z) + (c1x * c1x + c1y * c1y));
                if (len1 > 0.0f) {
                    float inv = 1.0f / len1;
                    c1x = inv * c1x; c1y = inv * c1y; c1z = inv * c1z;
                }
                float sc1 = m_ldf32(m, bone_cfg + 0x34u);
                c1x = sc1 * c1x; c1y = sc1 * c1y; c1z = sc1 * c1z;
                c0x = b0x; c0y = b0y; c0z = b0z;
            }

            // Pack 3x4 matrix to mat_d0 (02f62d48..02f62d70)
            m_stf32(m, mat_d0 + 0x00u, c0x);
            m_stf32(m, mat_d0 + 0x04u, c1x);
            m_stf32(m, mat_d0 + 0x08u, c2x);
            m_stf32(m, mat_d0 + 0x0cu, tx);
            m_stf32(m, mat_d0 + 0x10u, c0y);
            m_stf32(m, mat_d0 + 0x14u, c1y);
            m_stf32(m, mat_d0 + 0x18u, c2y);
            m_stf32(m, mat_d0 + 0x1cu, ty);
            m_stf32(m, mat_d0 + 0x20u, c0z);
            m_stf32(m, mat_d0 + 0x24u, c1z);
            m_stf32(m, mat_d0 + 0x28u, c2z);
            m_stf32(m, mat_d0 + 0x2cu, tz);

            // Optional relative-transform rebase when (w5_flag & 1) (02f62d74..02f62edc)
            if (w5_flag & 1u) {
                uint32_t s_cnt = m_ld32(m, x22 + 0x18u);
                uint32_t s_ptr = m_ldp32(m, x22 + 0x20u);
                uint32_t s_ent = (s_cnt > (uint32_t)c_idx) ? (s_ptr + (uint32_t)c_idx * 0x38u) : s_ptr;
                int32_t si0 = (int32_t)m_ld32(m, s_ent + 0x30u);
                int32_t si1 = (int32_t)m_ld32(m, s_ent + 0x34u);

                uint32_t l1_cnt = m_ld32(m, x22 + 8u);
                uint32_t l1_ptr = m_ldp32(m, x22 + 0x10u);
                uint32_t l1 = (l1_cnt > (uint32_t)c_idx) ? (l1_ptr + ((uint32_t)c_idx << 4)) : l1_ptr;
                uint32_t l2_cnt = m_ld32(m, l1);
                uint32_t l2_ptr = m_ldp32(m, l1 + 8u);
                uint32_t l2 = (l2_cnt > (uint32_t)si0) ? (l2_ptr + ((uint32_t)si0 << 4)) : l2_ptr;
                uint32_t l3_cnt = m_ld32(m, l2);
                uint32_t l3_ptr = m_ldp32(m, l2 + 8u);
                uint32_t sb = (l3_cnt > (uint32_t)si1) ? (l3_ptr + (uint32_t)si1 * 0xa8u) : l3_ptr;

                int16_t sb0 = (int16_t)m_ld16(m, sb + 0x70u);
                int16_t sb1 = (int16_t)m_ld16(m, sb + 0x72u);
                uint32_t arr38 = m_ldp32(m, m_ldp32(m, x22 + 0x28u) + 0x38u);
                uint32_t obj = m_ldp32(m, m_ldp32(m, arr38 + (uint32_t)((int32_t)sb0 << 3)));
                uint64_t vfn = m_ld64(m, m_ldp32(m, obj) + 0x70u);
                c->x[0] = (uint64_t)obj;
                c->x[1] = (uint64_t)mat_170;
                c->x[2] = (uint64_t)(uint32_t)(int32_t)sb1;
                t20s_call(c, vfn, 0x02f62df8ull);

                uint32_t s_cnt2 = m_ld32(m, x22 + 0x18u);
                uint32_t s_ptr2 = m_ldp32(m, x22 + 0x20u);
                uint32_t s_ent2 = (s_cnt2 > (uint32_t)c_idx) ? (s_ptr2 + (uint32_t)c_idx * 0x38u) : s_ptr2;
                c->x[0] = (uint64_t)mat_140;
                c->x[1] = (uint64_t)s_ent2;
#ifdef GAME_HOT_HLE_STANDALONE
                t20s_call(c, 0x01058f00ull, 0x02f62e14ull);
#else
                hle_game_01058f00(c);
#endif
                float m170[12], m140[12], md0[12], tmp[12], res[12];
                for (int k = 0; k < 12; k++) {
                    m170[k] = m_ldf32(m, mat_170 + ((uint32_t)k << 2));
                    m140[k] = m_ldf32(m, mat_140 + ((uint32_t)k << 2));
                    md0[k]  = m_ldf32(m, mat_d0  + ((uint32_t)k << 2));
                }
                // tmp = m170 * m140; res = tmp * md0 (02f62e14..02f62edc)
                t20s_mul_mat34_34(m170, m140, tmp);
                t20s_mul_mat34_34(tmp, md0, res);
                for (int k = 0; k < 12; k++) {
                    m_stf32(m, mat_d0 + ((uint32_t)k << 2), res[k]);
                }
            }

            // Inlined 0x02ab6bb0(x22->0x28, bone_cfg + 0x70, mat_d0): write final bone matrix
            {
                uint32_t x22_28_cur = m_ldp32(m, x22 + 0x28u);
                int16_t wb0 = (int16_t)m_ld16(m, bone_cfg + 0x70u);
                int16_t wb1 = (int16_t)m_ld16(m, bone_cfg + 0x72u);
                uint32_t arr38 = m_ldp32(m, x22_28_cur + 0x38u);
                uint32_t obj = m_ldp32(m, m_ldp32(m, arr38 + (uint32_t)((int32_t)wb0 << 3)));
                uint64_t vfn = m_ld64(m, m_ldp32(m, obj) + 0x68u);
                c->x[0] = (uint64_t)obj;
                c->x[1] = (uint64_t)mat_d0;
                c->x[2] = (uint64_t)(uint32_t)(int32_t)wb1;
                t20s_call(c, vfn, 0x02f62ef0ull);
            }

            // Optional debug draw (entry[0x18] & 0x20)
            cur_entry = t20s_cloth_entry(m, self, c_idx);
            if (__builtin_expect((m_ld8(m, cur_entry + 0x18u) & 0x20u) != 0u, 0)) {
                uint32_t d50 = m_ldp32(m, self + 0x50u);
                if (d50) {
                    uint32_t d28 = m_ldp32(m, d50 + 0x28u);
                    if (d28) {
                        uint32_t obj = m_ldp32(m, m_ldp32(m, m_ldp32(m, d28 + 0x38u)));
                        c->x[0] = (uint64_t)obj;
                        c->x[1] = (uint64_t)mat_d0;
                        c->x[2] = 0ull;
                        t20s_call(c, 0x02b2c160ull, 0x02f62f40ull);
                    }
                }
                (void)t20s_scale_02a01070(m, m_ldf32(m, 0x039d5e88u));
            }
        }
    }

    c->sp = saved_sp;
    c->x[0] = 1ull;
}

// ============================================================================
// 2. 0x02f5fa00: PhiveCloth Per-Instance Update Loop (86 insns)
// ============================================================================
// Signature: bool (void *self, void *x1_err, uint32_t w2_flag, void *x3_ref, float s0_dt)

static ACNH_HOT void t20s_hle_02f5fa00(Cpu *c) {
    uint8_t *m = c->mem;
    const uint32_t self   = (uint32_t)c->x[0];
    const uint32_t x1_err = (uint32_t)c->x[1];
    const uint32_t w2_flg = (uint32_t)c->x[2];
    const uint32_t x3_ref = (uint32_t)c->x[3];
    const float    dt     = t20s_get_s0(c);

    const uint32_t x22 = m_ldp32(m, self + 0x50u);
    if (!x22 || !m_ldp32(m, x22 + 0x28u)) {
        c->x[0] = 0ull;
        return;
    }

    const uint64_t saved_sp = c->sp;
    const uint32_t sp_mat   = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp_mat;

    // Copy 48-byte identity matrix from global *(ptr*)0x042d17b0
    const uint32_t id_va = m_ldp32(m, 0x042d17b0u);
    t20s_copy_u32s(m, sp_mat, id_va, 12u);

    if (m_ld8(m, self + 0x4au) & 2u) {
        c->x[0] = (uint64_t)self;
        c->x[1] = (uint64_t)sp_mat;
        c->x[2] = (uint64_t)x3_ref;
        t20s_call(c, 0x02f614b0ull, 0x02f5fa7cull);
    }

    const int32_t init_cnt = (int32_t)m_ld32(m, self + 0x10u);
    if (init_cnt < 1) {
        c->sp = saved_sp;
        c->x[0] = 1ull;
        return;
    }

    const uint32_t w24 = w2_flg & 1u;
    uint32_t cur_cnt = (uint32_t)init_cnt;
    for (int64_t i = 0; i < (int64_t)init_cnt; i++) {
        if (i != 0) {
            cur_cnt = m_ld32(m, self + 0x10u);
        }
        uint32_t arr = m_ldp32(m, self + 0x18u);
        uint32_t elem = ((uint64_t)i < (uint64_t)cur_cnt) ? (arr + (uint32_t)(i * 0x48)) : arr;
        uint32_t flags = m_ld32(m, elem + 0x18u);
        if (flags & 8u) continue;
        if ((flags & 3u) == 0u) {
            if ((flags & 0x1000u) == 0u) {
                c->x[0] = (uint64_t)x22;
                c->x[1] = (uint64_t)(uint32_t)i;
                t20s_call(c, 0x02f645e0ull, 0x02f5fb40ull);
            }
            continue;
        }
        if (m_ld32(m, elem + 0x20u) == 0u) continue;
        if ((flags & 0x400u) == 0u) {
            c->x[0] = (uint64_t)self;
            c->x[1] = (uint64_t)(uint32_t)i;
            c->x[2] = (uint64_t)sp_mat;
            c->x[3] = (uint64_t)x3_ref;
            c->x[4] = (uint64_t)x1_err;
            c->x[5] = (uint64_t)w24;
            t20s_set_s0(c, dt);
#ifdef GAME_HOT_HLE_STANDALONE
            t20s_call(c, 0x02f61700ull, 0x02f5faf4ull);
#else
            t20s_hle_02f61700(c);
#endif
            if ((c->x[0] & 1ull) == 0ull) {
                c->sp = saved_sp;
                c->x[0] = 0ull;
                return;
            }
            cur_cnt = m_ld32(m, self + 0x10u);
            arr     = m_ldp32(m, self + 0x18u);
        }
        uint32_t elem2 = ((uint64_t)cur_cnt > (uint64_t)i) ? (arr + (uint32_t)(i * 0x48)) : arr;
        if (m_ld8(m, elem2 + 0x19u) & 0x10u) {
            c->x[0] = (uint64_t)x22;
            c->x[1] = (uint64_t)(uint32_t)i;
            t20s_call(c, 0x02f64320ull, 0x02f5fb20ull);
        }
    }

    c->sp = saved_sp;
    c->x[0] = 1ull;
}

// ============================================================================
// 4. 0x02f49e80: Phive Skeleton Bone Driver Cache Update (199 insns)
// ============================================================================
// Signature: void (void *self, int32_t idx)

ACNH_ALWAYS_INLINE uint32_t t20s_get_local_xf_02f577f0(Cpu *c, uint32_t skel, int32_t bone_idx, uint64_t ret_lr) {
    c->x[0] = (uint64_t)skel;
    c->x[1] = (uint64_t)(uint32_t)bone_idx;
#ifdef GAME_HOT_HLE_STANDALONE
    t20s_call(c, 0x02f577f0ull, ret_lr);
#else
    (void)ret_lr;
    hle_game_02f577f0(c);
#endif
    return (uint32_t)c->x[0];
}

ACNH_ALWAYS_INLINE uint32_t t20s_get_model_xf_02f57ac0(Cpu *c, uint32_t skel, int32_t bone_idx, uint64_t ret_lr) {
    c->x[0] = (uint64_t)skel;
    c->x[1] = (uint64_t)(uint32_t)bone_idx;
#ifdef GAME_HOT_HLE_STANDALONE
    t20s_call(c, 0x02f57ac0ull, ret_lr);
#else
    (void)ret_lr;
    hle_game_02f57ac0(c);
#endif
    return (uint32_t)c->x[0];
}

static ACNH_HOT void t20s_hle_02f49e80(Cpu *c) {
    uint8_t *m = c->mem;
    const uint32_t self = (uint32_t)c->x[0];
    const int32_t  idx  = (int32_t)(uint32_t)c->x[1];

    const uint32_t obj10 = m_ldp32(m, self + 0x10u);
    const uint32_t cnt   = m_ld32(m, obj10 + 0x268u);
    const uint32_t arr   = m_ldp32(m, obj10 + 0x270u);
    const uint32_t x21   = (cnt > (uint32_t)idx) ? (arr + (uint32_t)(idx * 0x130)) : arr;

    const uint32_t map_cnt = m_ld32(m, self + 0x20u);
    const uint32_t map_arr = m_ldp32(m, self + 0x28u);
    const int32_t  b_slot  = (int32_t)m_ld32(m, x21 + 0x48u);
    const uint32_t x22     = (map_cnt > (uint32_t)b_slot) ? (map_arr + (uint32_t)(b_slot << 2)) : map_arr;

    if ((int16_t)m_ld16(m, x22) == -1) return;
    const int16_t b1 = (int16_t)m_ld16(m, x22 + 2u);
    if (b1 == -1) return;

    const int32_t ref_slot = (int32_t)m_ld32(m, x21 + 0x108u);
    float s0, s2, s3, s1; // qx, qy, qz, qw entering 0x02f49f20
    if (ref_slot == -2) {
        uint32_t xf = t20s_get_local_xf_02f577f0(c, m_ldp32(m, self + 8u), (int32_t)b1, 0x02f49f0cull);
        s0 = m_ldf32(m, xf + 0u);
        s2 = m_ldf32(m, xf + 4u);
        s3 = m_ldf32(m, xf + 8u);
        s1 = m_ldf32(m, xf + 12u);
    } else if (ref_slot == -1) {
        uint32_t xf = t20s_get_model_xf_02f57ac0(c, m_ldp32(m, self + 8u), (int32_t)b1, 0x02f49f18ull);
        s0 = m_ldf32(m, xf + 0u);
        s2 = m_ldf32(m, xf + 4u);
        s3 = m_ldf32(m, xf + 8u);
        s1 = m_ldf32(m, xf + 12u);
    } else {
        uint32_t ref_ent = (map_cnt > (uint32_t)ref_slot) ? (map_arr + (uint32_t)(ref_slot << 2)) : map_arr;
        if ((int16_t)m_ld16(m, ref_ent) == -1) return;
        int16_t rb1 = (int16_t)m_ld16(m, ref_ent + 2u);
        if (rb1 == -1) return;

        uint32_t rxf = t20s_get_model_xf_02f57ac0(c, m_ldp32(m, self + 8u), (int32_t)rb1, 0x02f4a0c4ull);
        float s10 = m_ldf32(m, rxf + 0u);
        float s9  = m_ldf32(m, rxf + 4u);
        float s8  = m_ldf32(m, rxf + 8u);
        float s11 = m_ldf32(m, rxf + 12u);

        float n2 = (((s11 * s11) + (s10 * s10)) + (s9 * s9)) + (s8 * s8);
        if (n2 > m_ldf32(m, 0x039d6484u)) {
            float inv = 1.0f / n2;
            s11 = s11 * inv;
            s10 = s10 * inv;
            s9  = s9  * inv;
            s8  = s8  * inv;
        }

        int16_t b1_cur = (int16_t)m_ld16(m, x22 + 2u);
        uint32_t bxf = t20s_get_model_xf_02f57ac0(c, m_ldp32(m, self + 8u), (int32_t)b1_cur, 0x02f4a11cull);
        float b5 = m_ldf32(m, bxf + 0u);
        float b6 = m_ldf32(m, bxf + 4u);
        float b3 = m_ldf32(m, bxf + 8u);
        float b4 = m_ldf32(m, bxf + 12u);

        // Exact conjugate-mul ordering (02f4a11c..02f4a190)
        float t0 = ((s11 * b4) + (b5 * s10)) + (b6 * s9);
        float t1 = (s11 * b5) - (b4 * s10);
        float t2 = t1 - (b3 * s9);
        s1 = t0 + (b3 * s8);
        s0 = t2 + (b6 * s8);
        float u2 = ((s11 * b6) + (b3 * s10)) - (b4 * s9);
        s2 = u2 - (b5 * s8);
        float u3 = ((s11 * b3) - (b6 * s10)) + (b5 * s9);
        s3 = u3 - (b4 * s8);
    }

    // Multiply by offset quat at x21 + 0x110 (02f49f20..02f49fa4)
    const float q4 = m_ldf32(m, x21 + 0x11cu);
    const float q5 = m_ldf32(m, x21 + 0x110u);
    const float q6 = m_ldf32(m, x21 + 0x114u);
    const float q7 = m_ldf32(m, x21 + 0x118u);

    float m17 = s0 * q5;
    float m16 = s1 * q4;
    float m18 = s3 * q7;
    float m19 = s0 * q4;
    float m20 = s1 * q5;
    float m21 = s3 * q6;
    float m22 = s2 * q7;
    float m23 = s2 * q4;
    float m24 = s3 * q5;
    float m3  = s3 * q4;
    float m4  = s2 * q6;
    float m2  = s2 * q5;
    float m5  = s1 * q6;
    float m6  = s0 * q6;
    float m25 = s0 * q7;
    float m1  = s1 * q7;

    float rx = ((m19 + m20) + m21) - m22;             // s3
    float ry = m25 + (m5 + (m23 - m24));              // s0
    float rz = m1 + ((m3 + m2) - m6);                 // s1
    float rw = ((m16 - m17) - m4) - m18;              // s4

    // Quat -> 3x4 rotation matrix on guest stack (02f49fa8..02f4a024)
    float dx = rx + rx;
    float dy = ry + ry;
    float dz = rz + rz;
    float dw = rw + rw;

    float yy = ry * dy;
    float zz = rz * dz;
    float xx = rx * dx;
    float xy = ry * dx;
    float xz = rz * dx;
    float yz = rz * dy;
    float wz = rz * dw;
    float wx = rx * dw;
    float wy = ry * dw;

    const uint64_t saved_sp = c->sp;
    const uint32_t sp_mat   = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp_mat;

    m_stf32(m, sp_mat + 0x00u, (1.0f - yy) - zz);
    m_stf32(m, sp_mat + 0x04u, xy - wz);
    m_stf32(m, sp_mat + 0x08u, xz + wy);
    m_st32 (m, sp_mat + 0x0cu, 0u);
    m_stf32(m, sp_mat + 0x10u, xy + wz);
    m_stf32(m, sp_mat + 0x14u, (1.0f - xx) - zz);
    m_stf32(m, sp_mat + 0x18u, yz - wx);
    m_st32 (m, sp_mat + 0x1cu, 0u);
    m_stf32(m, sp_mat + 0x20u, xz - wy);
    m_stf32(m, sp_mat + 0x24u, yz + wx);
    m_stf32(m, sp_mat + 0x28u, (1.0f - xx) - yy);
    m_st32 (m, sp_mat + 0x2cu, 0u);

    const uint32_t out_arr = m_ldp32(m, self + 0x48u);
    const uint32_t out_cnt = m_ld32(m, self + 0x40u);
    const uint32_t out_ptr = (out_cnt > (uint32_t)idx) ? (out_arr + (uint32_t)(idx * 0x1c)) : out_arr;

    c->x[0] = (uint64_t)out_ptr;
    c->x[1] = (uint64_t)sp_mat;
    c->x[2] = (uint64_t)(x21 + 0xb8u);
    c->x[3] = (uint64_t)(x21 + 0xe0u);
    c->x[4] = (uint64_t)(x21 + 0x120u);
    t20s_call(c, 0x02f4a330ull, 0x02f4a058ull);

    c->sp = saved_sp;

    const uint32_t f_cnt = m_ld32(m, self + 0x50u);
    const uint32_t f_arr = m_ldp32(m, self + 0x58u);
    const uint32_t f_ptr = (f_cnt > (uint32_t)idx) ? (f_arr + (uint32_t)idx) : f_arr;
    m_st8(m, f_ptr, (uint8_t)(m_ld8(m, f_ptr) | 1u));
}

// ============================================================================
// 5. 0x02f69ee0: Phive Cloth Wind Force Applicator (329 + 151 inlined insns)
// ============================================================================
// Signature: void (void *self, void *sim_data, void *forces, float s0_dt)

// Inlined 0x02f5df70(obj, dst_mat34) (26 insns)
static void t20s_inline_02f5df70(Cpu *c, uint32_t obj, uint32_t dst_mat) {
    uint8_t *m = c->mem;
    uint32_t p50 = m_ldp32(m, obj + 0x50u);
    if (p50) {
        uint32_t p28 = m_ldp32(m, p50 + 0x28u);
        if (p28) {
            uint32_t vobj = m_ldp32(m, m_ldp32(m, m_ldp32(m, p28 + 0x38u)));
            uint64_t vfn  = m_ld64(m, m_ldp32(m, vobj) + 0x70u);
            c->x[0] = (uint64_t)vobj;
            c->x[1] = (uint64_t)dst_mat;
            c->x[2] = 0ull;
            t20s_call(c, vfn, 0x02f5dfa4ull);
            return;
        }
    }
    t20s_copy_u32s(m, dst_mat + 0x00u, 0x039d5680u, 4u);
    t20s_copy_u32s(m, dst_mat + 0x10u, 0x039d59a0u, 4u);
    t20s_copy_u32s(m, dst_mat + 0x20u, 0x039d50f0u, 4u);
}

// Inlined 0x02f63730(obj, dst_vec3) (43 insns)
static void t20s_inline_02f63730(Cpu *c, uint32_t obj, uint32_t dst_vec3, uint32_t tmp_mat) {
    uint8_t *m = c->mem;
    uint32_t p50 = m_ldp32(m, obj + 0x50u);
    if (p50) {
        uint32_t p28 = m_ldp32(m, p50 + 0x28u);
        if (p28) {
            uint32_t vobj = m_ldp32(m, m_ldp32(m, m_ldp32(m, p28 + 0x38u)));
            uint64_t vfn  = m_ld64(m, m_ldp32(m, vobj) + 0x70u);
            c->x[0] = (uint64_t)vobj;
            c->x[1] = (uint64_t)tmp_mat;
            c->x[2] = 0ull;
            t20s_call(c, vfn, 0x02f63774ull);
            m_straw32(m, dst_vec3 + 0u, m_ldraw32(m, tmp_mat + 0x0cu));
            m_straw32(m, dst_vec3 + 4u, m_ldraw32(m, tmp_mat + 0x1cu));
            m_straw32(m, dst_vec3 + 8u, m_ldraw32(m, tmp_mat + 0x2cu));
            return;
        }
    }
    m_st64(m, dst_vec3 + 0u, 0ull);
    m_st32(m, dst_vec3 + 8u, 0u);
}

static ACNH_HOT void t20s_hle_02f69ee0(Cpu *c) {
    uint8_t *m = c->mem;
    const uint32_t self     = (uint32_t)c->x[0];
    const uint32_t sim_data = (uint32_t)c->x[1];
    uint32_t       forces   = (uint32_t)c->x[2];
    const float    dt       = t20s_get_s0(c);

    if (m_ld8(m, self + 0x10u) == 0u) return;
    if (dt == 0.0f) return;

    const float s9_scale = m_ldf32(m, m_ldp32(m, sim_data + 0x18u) + 0x108u);
    if (s9_scale == 0.0f) return;

    uint32_t cfg = m_ldp32(m, self + 0x58u);
    if (!cfg) return;

    if (m_ldf32(m, self + 0x34u) == 0.0f &&
        m_ldf32(m, self + 0x38u) == 0.0f &&
        m_ldf32(m, self + 0x3cu) == 0.0f) {
        return;
    }

    const float s11_drag = m_ldf32(m, cfg + 0xc0u);
    const float s10_div5 = m_ldf32(m, self + 0x40u) / 5.0f;

    const uint64_t saved_sp = c->sp;
    const uint32_t frame_sp = (uint32_t)(saved_sp - 0xb0ull);
    const uint32_t sp_v10   = frame_sp + 0x00u; // 16B
    const uint32_t sp_v20   = frame_sp + 0x10u; // 16B
    const uint32_t sp_v30   = frame_sp + 0x20u; // 16B (origin vec4)
    const uint32_t sp_v40   = frame_sp + 0x30u; // 16B (origin vec3)
    const uint32_t sp_v50   = frame_sp + 0x40u; // 16B (wind dir vec4)
    const uint32_t sp_v60   = frame_sp + 0x50u; // 16B (turb vec3)
    const uint32_t sp_mat70 = frame_sp + 0x60u; // 48B (world mat34)
    c->sp = (uint64_t)frame_sp;

    t20s_copy_u32s(m, sp_mat70, m_ldp32(m, 0x042d17b0u), 12u);
    const uint32_t s50 = m_ldp32(m, self + 0x50u);
    if (s50) {
        t20s_inline_02f5df70(c, s50, sp_mat70);
        cfg = m_ldp32(m, self + 0x58u);
    }

    // sp_v60 = s10_div5 * (mat70_3x3 * cfg->0x140[0..2])
    const float c0 = m_ldf32(m, cfg + 0x140u);
    const float c1 = m_ldf32(m, cfg + 0x144u);
    const float c2 = m_ldf32(m, cfg + 0x148u);
    const float t0 = ((c0 * m_ldf32(m, sp_mat70 + 0x00u)) + (c1 * m_ldf32(m, sp_mat70 + 0x04u))) + (c2 * m_ldf32(m, sp_mat70 + 0x08u));
    const float t1 = ((c0 * m_ldf32(m, sp_mat70 + 0x10u)) + (c1 * m_ldf32(m, sp_mat70 + 0x14u))) + (c2 * m_ldf32(m, sp_mat70 + 0x18u));
    const float t2 = ((c0 * m_ldf32(m, sp_mat70 + 0x20u)) + (c1 * m_ldf32(m, sp_mat70 + 0x24u))) + (c2 * m_ldf32(m, sp_mat70 + 0x28u));
    const float v60_x = s10_div5 * t0;
    const float v60_y = s10_div5 * t1;
    const float v60_z = s10_div5 * t2;
    m_stf32(m, sp_v60 + 0u, v60_x);
    m_stf32(m, sp_v60 + 4u, v60_y);
    m_stf32(m, sp_v60 + 8u, v60_z);

    // Advance wind phase at self + 0x60
    const float new_phase = m_ldf32(m, self + 0x60u) + (m_ldf32(m, cfg + 0x218u) * dt);
    m_stf32(m, self + 0x60u, new_phase);

    uint32_t prev_ptr = m_ldp32(m, sim_data + 0x30u);
    uint32_t sd18     = m_ldp32(m, sim_data + 0x18u);
    uint32_t pos_ptr  = m_ldp32(m, sim_data + 0x20u);
    int32_t  count    = (int32_t)m_ld32(m, sim_data + 0x28u);
    uint32_t pdata    = m_ldp32(m, sd18 + 0x40u);

    // Call 0x02f6a410(self) -> returns q0 (v50)
    c->x[0] = (uint64_t)self;
    t20s_call(c, 0x02f6a410ull, 0x02f6a04cull);
    const float v50_0 = v_getf32(&c->v[0], 0);
    const float v50_1 = v_getf32(&c->v[0], 1);
    const float v50_2 = v_getf32(&c->v[0], 2);
    const float v50_3 = v_getf32(&c->v[0], 3);
    m_stf32(m, sp_v50 + 0x0u, v50_0);
    m_stf32(m, sp_v50 + 0x4u, v50_1);
    m_stf32(m, sp_v50 + 0x8u, v50_2);
    m_stf32(m, sp_v50 + 0xcu, v50_3);

    // Load origin sp_v40 -> sp_v30
    const uint32_t g0 = m_ldp32(m, 0x042d06b0u);
    t20s_copy_u32s(m, sp_v40, g0, 3u);
    const uint32_t s50_2 = m_ldp32(m, self + 0x50u);
    if (s50_2) {
        t20s_inline_02f63730(c, s50_2, sp_v40, sp_mat70);
    }
    const float v30_0 = m_ldf32(m, sp_v40 + 0u);
    const float v30_1 = m_ldf32(m, sp_v40 + 4u);
    const float v30_2 = m_ldf32(m, sp_v40 + 8u);
    m_stf32(m, sp_v30 + 0x0u, v30_0);
    m_stf32(m, sp_v30 + 0x4u, v30_1);
    m_stf32(m, sp_v30 + 0x8u, v30_2);
    m_st32 (m, sp_v30 + 0xcu, 0u);

    if (count >= 1) {
        const float s10_eff    = s11_drag * s10_div5;
        const float neg_inv_dt = -1.0f / dt;
        const float inv_scale  = 1.0f / s9_scale;
        const float two_pi     = m_ldf32(m, 0x039d5db8u);

        for (int32_t i = 0; i < count; i++) {
            float w = m_ldf32(m, pdata);
            if (w != 0.0f) {
                float s9_w = inv_scale * w;
                uint32_t dbg;
                if (m_ld8(m, self + 0x11u) != 0u) {
                    dbg = 1u;
                } else {
                    dbg = (uint32_t)((m_ld8(m, m_ldp32(m, self + 0x58u) + 0x222u) >> 5) & 1u);
                }

                float wx, wy, wz;
                if (__builtin_expect(dbg == 0u, 1)) {
                    // Inlined hot path of 0x02f6ac50 (w6 == 0): ZERO rt_dispatch calls!
                    float px = m_ldf32(m, pos_ptr + 0x0u);
                    float py = m_ldf32(m, pos_ptr + 0x4u);
                    float pz = m_ldf32(m, pos_ptr + 0x8u);
                    float d0 = v50_0 * (px - v30_0);
                    float d1 = v50_1 * (py - v30_1);
                    float d2 = v50_2 * (pz - v30_2);
                    // Exact ext #8 + faddp + fadd lane 0 = (d0 + d1) + d2
                    float s8_p = t20s_fneg((d0 + d1) + d2);
                    uint32_t c58 = m_ldp32(m, self + 0x58u);
                    float wl = m_ldf32(m, c58 + 0x1f8u);
                    if (wl != 0.0f) {
                        s8_p = s8_p / t20s_scale_02a01070(m, wl);
                    }
                    float ph = s8_p + m_ldf32(m, self + 0x60u);
                    int32_t fi = t20s_fcvtzs_i32(ph);
                    float ff = (float)fi;
                    if (ph < 0.0f && ph != ff) {
                        fi -= 1;
                    }
                    float frac = ph - (float)fi;
                    float sv = sinf(frac * two_pi);
                    float s9_t = (sv * 0.5f) + 0.5f;
                    c58 = m_ldp32(m, self + 0x58u);
                    float lo = m_ldf32(m, c58 + 0x100u);
                    float hi = m_ldf32(m, c58 + 0x120u);
                    float amp = lo + (s9_t * (hi - lo));
                    float b_x = m_ldf32(m, self + 0x34u) * amp;
                    float b_y = m_ldf32(m, self + 0x38u) * amp;
                    float b_z = m_ldf32(m, self + 0x3cu) * amp;
                    wx = (s9_t * v60_x) + b_x;
                    wy = (s9_t * v60_y) + b_y;
                    wz = (s9_t * v60_z) + b_z;
                } else {
                    c->x[0] = (uint64_t)self;
                    c->x[1] = (uint64_t)sp_v10;
                    c->x[2] = (uint64_t)pos_ptr;
                    c->x[3] = (uint64_t)sp_v50;
                    c->x[4] = (uint64_t)sp_v30;
                    c->x[5] = (uint64_t)sp_v60;
                    c->x[6] = 1ull;
                    t20s_call(c, 0x02f6ac50ull, 0x02f6a108ull);
                    wx = m_ldf32(m, sp_v10 + 0u);
                    wy = m_ldf32(m, sp_v10 + 4u);
                    wz = m_ldf32(m, sp_v10 + 8u);
                }

                const float coeff = s10_eff * s9_w;
                const float wv[4] = { wx, wy, wz, 0.0f };
                for (uint32_t k = 0u; k < 4u; k++) {
                    uint32_t off = k << 2;
                    float cur_p = m_ldf32(m, pos_ptr + off);
                    float prv_p = m_ldf32(m, prev_ptr + off);
                    float rel = wv[k] + (neg_inv_dt * (cur_p - prv_p));
                    float f_old = m_ldf32(m, forces + off);
                    m_stf32(m, forces + off, f_old + (rel * coeff));
                }
            }
            forces   += 0x10u;
            prev_ptr += 0x10u;
            pos_ptr  += 0x10u;
            pdata    += 0x10u;
        }
    }

    // Rare debug grid visualization path (cfg[0x222] & 0x40) (02f6a164..02f6a3d4)
    if (__builtin_expect((m_ld8(m, m_ldp32(m, self + 0x58u) + 0x222u) & 0x40u) != 0u, 0)) {
        for (int32_t gx = -3; gx < 4; gx++) {
            float fx = (float)gx;
            for (int32_t gy = 7; gy < 10; gy++) {
                float fy = (float)gy;
                for (int32_t gz = -3; gz <= 3; gz++) {
                    float step = t20s_scale_02a01070(m, 0.25f);
                    float ox = step * fx;
                    float oy = step * fy;
                    float oz;
                    if (gz == -3)      oz = step * -3.0f;
                    else if (gz == -2) oz = step * -2.0f;
                    else if (gz == -1) oz = t20s_fneg(step);
                    else if (gz == 0)  oz = step * 0.0f;
                    else if (gz == 1)  oz = step;
                    else if (gz == 2)  oz = step + step;
                    else               oz = step * 3.0f;
                    m_stf32(m, sp_v10 + 0x0u, v30_0 + ox);
                    m_stf32(m, sp_v10 + 0x4u, v30_1 + oy);
                    m_stf32(m, sp_v10 + 0x8u, v30_2 + oz);
                    m_stf32(m, sp_v10 + 0xcu, 0.0f + 0.0f);
                    c->x[0] = (uint64_t)self;
                    c->x[1] = (uint64_t)sp_v20;
                    c->x[2] = (uint64_t)sp_v10;
                    c->x[3] = (uint64_t)sp_v50;
                    c->x[4] = (uint64_t)sp_v30;
                    c->x[5] = (uint64_t)sp_v60;
                    c->x[6] = 1ull;
                    t20s_call(c, 0x02f6ac50ull, 0x02f6a1e4ull);
                }
            }
        }
    }

    c->sp = saved_sp;
}

// ============================================================================
// 6. 0x031877e0: Havok Cloth Verlet Particle Integrator (273 insns)
// ============================================================================
// Signature: void (void *op, void *sim_data, float s0_dt)

static ACNH_HOT void t20s_hle_031877e0(Cpu *c) {
    uint8_t *m = c->mem;
    const uint32_t sim_data = (uint32_t)c->x[1];
    const float    dt       = t20s_get_s0(c);

    // 0x03187810: nn::util::ReferSymbol("SDK MW+Microsoft+Havok_Cloth-2019_1") is a pure no-op.
    const uint32_t mon_key_va = m_ldp32(m, 0x0432a848u);
    uint64_t ms = t20s_tls_get(c, m_ld16(m, mon_key_va), 0x03187824ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t20s_monitor_begin(c, ms, 0x039c5f06ull, 0x03187834ull);
    }

    const uint32_t sd18 = m_ldp32(m, sim_data + 0x18u);
    // Inlined 0x030840c0(sim_data): gravity vector ptr
    uint32_t grav_ptr = m_ldp32(m, sim_data + 0x240u);
    if (!grav_ptr) {
        grav_ptr = sd18 + 0x20u;
    }

    const float   damp  = m_ldf32(m, sim_data + 0x54u);
    const int32_t count = (int32_t)m_ld32(m, sim_data + 0x28u);

    uint32_t fbuf = 0u;
    if (count != 0) {
        const uint16_t akey = m_ld16(m, m_ldp32(m, 0x043276f8u));
        uint64_t alloc = t20s_tls_get(c, akey, 0x03187868ull);
        if (!alloc) {
            alloc = m_ld64(m, m_ldp32(m, 0x04329f00u));
        }
        const uint32_t alloc32 = (uint32_t)alloc;
        const int64_t sz = (int64_t)(int32_t)((((uint32_t)count << 4) + 0x7fu) & 0xffffff80u);
        const uint64_t lim = m_ld64(m, alloc32 + 0x10u);
        const uint64_t cur = m_ld64(m, alloc32 + 0x18u);
        const uint64_t end = m_ld64(m, alloc32 + 0x20u);
        if (__builtin_expect(lim >= (uint64_t)sz && end >= cur + (uint64_t)sz, 1)) {
            fbuf = (uint32_t)cur;
            m_st64(m, alloc32 + 0x18u, cur + (uint64_t)sz);
        } else {
            c->x[0] = alloc;
            c->x[1] = (uint64_t)sz;
            t20s_call(c, 0x02f84270ull, 0x031878acull);
            fbuf = (uint32_t)c->x[0];
        }
        if (count >= 1) {
            memset(m + fbuf, 0, (size_t)((uint32_t)count << 4));
        }
    }

    ms = t20s_tls_get(c, m_ld16(m, mon_key_va), 0x031878d4ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t20s_monitor_begin(c, ms, 0x039aa5f6ull, 0x031878e4ull);
    }

    const float dt2 = dt * dt;
    int32_t act_cnt = (int32_t)m_ld32(m, sim_data + 0xf0u);
    if (act_cnt >= 1) {
        int64_t i = 0;
        for (;;) {
            uint32_t act_arr = m_ldp32(m, sim_data + 0xe8u);
            uint32_t act = m_ldp32(m, act_arr + (uint32_t)(i << 3));
            if (act != 0u) {
                uint64_t vfn = m_ld64(m, m_ldp32(m, act) + 0x20u);
                c->x[0] = (uint64_t)act;
                c->x[1] = (uint64_t)sim_data;
                c->x[2] = (uint64_t)fbuf;
                t20s_set_s0(c, dt);
                t20s_call(c, vfn, 0x03187920ull);
                act_cnt = (int32_t)m_ld32(m, sim_data + 0xf0u);
            }
            i++;
            if (i >= (int64_t)act_cnt) break;
        }
    }

    ms = t20s_tls_get(c, m_ld16(m, mon_key_va), 0x03187938ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t20s_monitor_end(c, ms, 0x0396dc87ull, 0x03187948ull);
    }

    // Verlet integration loop (03187948..03187b3c)
    if (count > 0) {
        uint32_t pdata_ptr = m_ldp32(m, sd18 + 0x40u);
        uint32_t pos_ptr   = m_ldp32(m, sim_data + 0x20u);
        uint32_t prev_ptr  = m_ldp32(m, sim_data + 0x30u);
        uint32_t force_ptr = fbuf;

        for (int32_t i = 0; i < count; i++) {
            float g_scale  = m_ldf32(m, pdata_ptr + 0u);
            float inv_mass = m_ldf32(m, pdata_ptr + 4u);
            float gx = m_ldf32(m, grav_ptr + 0x0u);
            float gy = m_ldf32(m, grav_ptr + 0x4u);
            float gz = m_ldf32(m, grav_ptr + 0x8u);
            float gw = m_ldf32(m, grav_ptr + 0xcu);

            float cx = m_ldf32(m, pos_ptr + 0x0u);
            float cy = m_ldf32(m, pos_ptr + 0x4u);
            float cz = m_ldf32(m, pos_ptr + 0x8u);
            float cw = m_ldf32(m, pos_ptr + 0xcu);

            float px = m_ldf32(m, prev_ptr + 0x0u);
            float py = m_ldf32(m, prev_ptr + 0x4u);
            float pz = m_ldf32(m, prev_ptr + 0x8u);
            float pw = m_ldf32(m, prev_ptr + 0xcu);

            float fx = m_ldf32(m, force_ptr + 0x0u);
            float fy = m_ldf32(m, force_ptr + 0x4u);
            float fz = m_ldf32(m, force_ptr + 0x8u);
            float fw = m_ldf32(m, force_ptr + 0xcu);

            float nx = (cx + (damp * (cx - px))) + (dt2 * ((fx + (g_scale * gx)) * inv_mass));
            float ny = (cy + (damp * (cy - py))) + (dt2 * ((fy + (g_scale * gy)) * inv_mass));
            float nz = (cz + (damp * (cz - pz))) + (dt2 * ((fz + (g_scale * gz)) * inv_mass));
            float nw = (cw + (damp * (cw - pw))) + (dt2 * ((fw + (g_scale * gw)) * inv_mass));

            m_stf32(m, pos_ptr + 0x0u, nx);
            m_stf32(m, pos_ptr + 0x4u, ny);
            m_stf32(m, pos_ptr + 0x8u, nz);
            m_stf32(m, pos_ptr + 0xcu, nw);

            m_stf32(m, prev_ptr + 0x0u, cx);
            m_stf32(m, prev_ptr + 0x4u, cy);
            m_stf32(m, prev_ptr + 0x8u, cz);
            m_stf32(m, prev_ptr + 0xcu, cw);

            pdata_ptr += 0x10u;
            pos_ptr   += 0x10u;
            prev_ptr  += 0x10u;
            force_ptr += 0x10u;
        }
    }

    ms = t20s_tls_get(c, m_ld16(m, mon_key_va), 0x03187b48ull);
    if (__builtin_expect(ms != 0ull, 0)) {
        t20s_monitor_end(c, ms, 0x0396dc87ull, 0x03187b58ull);
    }

    // Havok temp-stack buffer free (03187b58..03187c10)
    const uint16_t fkey = m_ld16(m, m_ldp32(m, 0x043276f8u));
    uint64_t alloc = t20s_tls_get(c, fkey, 0x03187b68ull);
    if (!alloc) {
        alloc = m_ld64(m, m_ldp32(m, 0x04329f00u));
    }
    const uint32_t alloc32 = (uint32_t)alloc;
    const int64_t sz = (int64_t)(int32_t)((((uint32_t)count << 4) + 0x7fu) & 0xffffff80u);
    const uint64_t lim  = m_ld64(m, alloc32 + 0x10u);
    const uint64_t cur  = m_ld64(m, alloc32 + 0x18u);
    const uint64_t base = m_ld64(m, alloc32 + 0x28u);
    if (__builtin_expect(lim >= (uint64_t)sz && cur == (uint64_t)fbuf + (uint64_t)sz && base != (uint64_t)fbuf, 1)) {
        m_st64(m, alloc32 + 0x18u, (uint64_t)fbuf);
    } else {
        c->x[0] = alloc;
        c->x[1] = (uint64_t)fbuf;
        c->x[2] = (uint64_t)sz;
        t20s_call(c, 0x02f846e0ull, c->x[30]);
    }
}

// ============================================================================
// Registration table
// ============================================================================

static const GameHotHleEntry g_game_hot_hle_t20_cloth_sub_table[] = {
    { 0x03124910u, t20s_hle_03124910, "game_03124910_hcl_solve_constraints" },
    { 0x02f5fa00u, t20s_hle_02f5fa00, "game_02f5fa00_phive_cloth_update_loop" },
    { 0x02f61700u, t20s_hle_02f61700, "game_02f61700_phive_cloth_bone_writeback" },
    { 0x02f49e80u, t20s_hle_02f49e80, "game_02f49e80_phive_bone_driver_cache" },
    { 0x02f69ee0u, t20s_hle_02f69ee0, "game_02f69ee0_phive_cloth_wind_force" },
    { 0x031877e0u, t20s_hle_031877e0, "game_031877e0_hcl_verlet_integrate" },
};

const GameHotHleEntry *game_hot_hle_t20_cloth_sub_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t20_cloth_sub_table) /
                                sizeof(g_game_hot_hle_t20_cloth_sub_table[0]));
    }
    return g_game_hot_hle_t20_cloth_sub_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t20_cloth_sub_register(void) {
    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t20_cloth_sub_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
