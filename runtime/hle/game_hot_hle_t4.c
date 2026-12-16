// Native C HLE implementations of Tier-4 ACNH v1.0.0 gameplay & worker hotspots.
// All guest memory accesses use c->mem + Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// FP contraction is disabled so separate ARM64 fmul+fadd/fsub stay 0-ULP bit-exact;
// ARM64 fmla instructions explicitly use fmaf().
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle_t4.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "rt.h"
#include "game_hot_hle_t9.h"
#include "game_hot_hle_t14_wait.h"
extern void hle_sead_cs_lock(Cpu *c);
extern void hle_sead_cs_unlock(Cpu *c);
#else
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Common endian-safe & ARM64-exact scalar helpers (32-bit compact guest VA)
// ============================================================================

static inline uint8_t  m_ld8(const uint8_t *m, uint32_t a)  { return le_ld8(m + a); }
static inline uint16_t m_ld16(const uint8_t *m, uint32_t a) { return le_ld16(m + a); }
static inline uint32_t m_ld32(const uint8_t *m, uint32_t a) { return le_ld32(m + a); }
static inline uint64_t m_ld64(const uint8_t *m, uint32_t a) { return le_ld64(m + a); }
static inline uint32_t m_ldp32(const uint8_t *m, uint32_t a){ return le_ld32(m + a); }
static inline float    m_ldf32(const uint8_t *m, uint32_t a){ return le_ldf32(m + a); }
static inline double   m_ldf64(const uint8_t *m, uint32_t a){ return le_ldf64(m + a); }

static inline void m_st8(uint8_t *m, uint32_t a, uint8_t v)   { le_st8(m + a, v); }
static inline void m_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32(m + a, v); }
static inline void m_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64(m + a, v); }
static inline void m_stf32(uint8_t *m, uint32_t a, float v)   { le_stf32(m + a, v); }

static inline uint32_t f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

static inline float u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

__attribute__((noinline))
static float hle_sinf_exact(float x) {
    return sinf(x);
}

__attribute__((noinline))
static float hle_cosf_exact(float x) {
    return cosf(x);
}

static inline float arm_sqrtf_fallback(Cpu *c, float x) {
    float r = sqrtf(x);
    if (isnan(r)) {
        v_set32(&c->v[0], f32_to_u32(x));
        guest_call(c, 0x0320e570ull); // sqrtf PLT
        r = v_getf32(&c->v[0], 0);
    }
    return r;
}

static inline void list_unlink_node(uint8_t *m, uint32_t node) {
    uint64_t next = m_ld64(m, node);
    if (next != 0ull) {
        m_st64(m, (uint32_t)next + 8u, m_ld64(m, node + 8u));
    }
    uint64_t prev = m_ld64(m, node + 8u);
    if (prev != 0ull) {
        m_st64(m, (uint32_t)prev, m_ld64(m, node));
    }
    m_st64(m, node, 0ull);
    m_st64(m, node + 8u, 0ull);
}

static inline void list_insert_after(uint8_t *m, uint32_t head, uint32_t node) {
    uint64_t old_next = m_ld64(m, head);
    m_st64(m, head, (uint64_t)node);
    m_st64(m, node, old_next);
    m_st64(m, node + 8u, (uint64_t)head);
    if (old_next != 0ull) {
        m_st64(m, (uint32_t)old_next + 8u, (uint64_t)node);
    }
}

// ============================================================================
// Cluster 1: Ultra-hot tiny leaf getters & per-core TLS slot setter
//   0x029c4870, 0x02904810, 0x029dad00, 0x02ce2d80, 0x010019c0, 0x02b41700
// ============================================================================

// 0x029c4870 (11 insns + inlined 0x029da180 5 insns, pure leaf): UniformBlock format/size lookup
void hle_game_029c4870(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t w1 = (uint32_t)c->x[1];
    uint32_t w8 = m_ld32(m, x0 + 0x78u);
    if (w8 == 1u) {
        c->x[0] = (uint64_t)m_ld8(m, 0x0394e19eu + w1);
    } else if (w8 == 0u) {
        c->x[0] = (uint64_t)m_ld8(m, 0x03a57180u + (w1 << 2) + 2u);
    } else {
        c->x[0] = 0ull;
    }
}

// 0x02904810 (2 insns, pure leaf): font/glyph uint32 field getter
void hle_game_02904810(Cpu *c) {
    c->x[0] = (uint64_t)m_ld32(c->mem, (uint32_t)c->x[0] + 0x28u);
}

// 0x029dad00 (2 insns, pure leaf): UniformBlock alignment constant getter (0x100)
void hle_game_029dad00(Cpu *c) {
    c->x[0] = 0x100ull;
}

// 0x02ce2d80 (2 insns, pure leaf): ui2d Pane unaligned pointer getter (+0xc9)
void hle_game_02ce2d80(Cpu *c) {
    c->x[0] = m_ld64(c->mem, (uint32_t)c->x[0] + 0xc9u);
}

// 0x010019c0 (1 insn, pure leaf): no-op virtual stub
void hle_game_010019c0(Cpu *c) {
    (void)c;
}

// 0x02b41700 (29 insns, 2 PLT calls): per-core TLS render buffer slot setter
void hle_game_02b41700(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x22 = (uint32_t)c->x[0];
    uint32_t w21 = (uint32_t)c->x[1];
    uint64_t x20 = c->x[2];
    uint64_t x19 = c->x[3];

    uint32_t tls_slot_ptr = m_ldp32(m, 0x042d2198u);
    c->x[0] = (uint64_t)m_ld32(m, tls_slot_ptr);
    guest_call(c, 0x0320e5c0ull); // nn::os::GetTlsValue

    uint32_t core_u;
    if (c->x[0] != 0ull) {
        core_u = (uint32_t)c->x[0] - 1u;
    } else {
        guest_call(c, 0x0320e5e0ull); // nn::os::GetCurrentCoreNumber
        core_u = (uint32_t)c->x[0];
    }

    int32_t  core = (int32_t)core_u;
    uint32_t base = m_ldp32(m, x22 + 0x1708u) + (uint32_t)(core << 6) + (w21 << 3);
    m_st64(m, base,         x20);
    m_st64(m, base + 0x20u, x19);
}

// ============================================================================
// Cluster 2: 3D Frustum, AABB/OBB, and world curvature FP math
//   0x02aa3e80, 0x02a39990, 0x0173ca90, 0x0173f7b0
// ============================================================================

// 0x02aa3e80 (121 insns, pure leaf): 8-corner OBB * 3x4 matrix + min/max corner indices
void hle_game_02aa3e80(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];

    m_st64(m, x0 + 0x130u, 0xffffffffffffffffull);
    m_st32(m, x0 + 0x138u, 0xffffffffu);
    m_st64(m, x0 + 0x140u, 0xffffffffffffffffull);
    m_st32(m, x0 + 0x148u, 0xffffffffu);

    uint32_t ext_va = m_ldp32(m, 0x042d17a8u);
    float e0  = m_ldf32(m, ext_va + 0u);
    float e1  = m_ldf32(m, ext_va + 4u);
    float e2  = m_ldf32(m, ext_va + 8u);
    float ne0 = -e0;
    float ne1 = -e1;
    float ne2 = -e2;

    const float corners[8][3] = {
        { ne0, ne1, ne2 },
        {  e0, ne1, ne2 },
        {  e0, ne1,  e2 },
        { ne0, ne1,  e2 },
        { ne0,  e1, ne2 },
        {  e0,  e1, ne2 },
        {  e0,  e1,  e2 },
        { ne0,  e1,  e2 },
    };

    float m00 = m_ldf32(m, x0 + 0x150u), m01 = m_ldf32(m, x0 + 0x154u), m02 = m_ldf32(m, x0 + 0x158u), m03 = m_ldf32(m, x0 + 0x15cu);
    float m10 = m_ldf32(m, x0 + 0x160u), m11 = m_ldf32(m, x0 + 0x164u), m12 = m_ldf32(m, x0 + 0x168u), m13 = m_ldf32(m, x0 + 0x16cu);
    float m20 = m_ldf32(m, x0 + 0x170u), m21 = m_ldf32(m, x0 + 0x174u), m22 = m_ldf32(m, x0 + 0x178u), m23 = m_ldf32(m, x0 + 0x17cu);

    uint32_t min_x = 0x7f7fffffu, min_y = 0x7f7fffffu, min_z = 0x7f7fffffu;
    uint32_t max_x = 0xff7fffffu, max_y = 0xff7fffffu, max_z = 0xff7fffffu;

    for (uint32_t i = 0u; i < 8u; i++) {
        float cx = corners[i][0];
        float cy = corners[i][1];
        float cz = corners[i][2];

        float vx = m03 + (((cx * m00) + (cy * m01)) + (cz * m02));
        float vy = m13 + (((cx * m10) + (cy * m11)) + (cz * m12));
        float vz = m23 + (((cx * m20) + (cy * m21)) + (cz * m22));

        uint32_t bx = f32_to_u32(vx);
        uint32_t by = f32_to_u32(vy);
        uint32_t bz = f32_to_u32(vz);

        if (vx < u32_to_f32(min_x)) min_x = bx;
        if (vy < u32_to_f32(min_y)) min_y = by;
        if (vz < u32_to_f32(min_z)) min_z = bz;
        if (vx > u32_to_f32(max_x)) max_x = bx;
        if (vy > u32_to_f32(max_y)) max_y = by;
        if (vz > u32_to_f32(max_z)) max_z = bz;

        if (vx == u32_to_f32(min_x)) m_st32(m, x0 + 0x130u, i);
        if (vy == u32_to_f32(min_y)) m_st32(m, x0 + 0x134u, i);
        if (vz == u32_to_f32(min_z)) m_st32(m, x0 + 0x138u, i);
        if (vx == u32_to_f32(max_x)) m_st32(m, x0 + 0x140u, i);
        if (vy == u32_to_f32(max_y)) m_st32(m, x0 + 0x144u, i);
        if (vz == u32_to_f32(max_z)) m_st32(m, x0 + 0x148u, i);
    }
}

__attribute__((noinline))
static void frustum_normalize3(Cpu *c, float v[3]) {
    float len2 = ((v[0] * v[0]) + (v[1] * v[1])) + (v[2] * v[2]);
    float len  = arm_sqrtf_fallback(c, len2);
    if (len > 0.0f) {
        float inv = 1.0f / len;
        v[0] = inv * v[0];
        v[1] = inv * v[1];
        v[2] = inv * v[2];
    }
}

__attribute__((noinline))
static void frustum_store_checked_normal(Cpu *c, uint32_t dst_va, uint32_t fallback_va,
                                         const float n[3], float eps_hi, float eps_lo) {
    uint8_t *m = c->mem;
    float len2 = ((n[0] * n[0]) + (n[1] * n[1])) + (n[2] * n[2]);
    float len  = arm_sqrtf_fallback(c, len2);
    float diff = len + (-1.0f);
    uint32_t w0, w1, w2;
    if ((diff <= eps_hi) && (diff >= eps_lo)) {
        w0 = f32_to_u32(n[0]);
        w1 = f32_to_u32(n[1]);
        w2 = f32_to_u32(n[2]);
    } else {
        w0 = m_ld32(m, fallback_va + 0u);
        w1 = m_ld32(m, fallback_va + 4u);
        w2 = m_ld32(m, fallback_va + 8u);
    }
    m_st32(m, dst_va + 0u, w0);
    m_st32(m, dst_va + 4u, w1);
    m_st32(m, dst_va + 8u, w2);
}

// 0x02a39990 (626 insns, pure FP leaf + sqrtf NaN fallback):
// Transform 8 frustum corners by 3x4 matrix -> world AABB + 6 normalized frustum planes
void hle_game_02a39990(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    m_st64(m, x19 + 0x21cu, 0x7f7fffff7f7fffffull);
    m_st64(m, x19 + 0x224u, 0xff7fffff7f7fffffull);
    m_st64(m, x19 + 0x22cu, 0xff7fffffff7fffffull);

    float min_x = m_ldf32(m, 0x039d60c8u);
    float min_y = min_x;
    float min_z = min_x;
    float max_x = m_ldf32(m, 0x039d6394u);
    float max_y = max_x;
    float max_z = max_x;

    float m00 = m_ldf32(m, x19 + 0x30u), m01 = m_ldf32(m, x19 + 0x34u), m02 = m_ldf32(m, x19 + 0x38u), m03 = m_ldf32(m, x19 + 0x3cu);
    float m10 = m_ldf32(m, x19 + 0x40u), m11 = m_ldf32(m, x19 + 0x44u), m12 = m_ldf32(m, x19 + 0x48u), m13 = m_ldf32(m, x19 + 0x4cu);
    float m20 = m_ldf32(m, x19 + 0x50u), m21 = m_ldf32(m, x19 + 0x54u), m22 = m_ldf32(m, x19 + 0x58u), m23 = m_ldf32(m, x19 + 0x5cu);

    float corners[8][3];
    for (uint32_t k = 0u; k < 8u; k++) {
        uint32_t src = x19 + 0x144u + k * 12u;
        float px = m_ldf32(m, src + 0u);
        float py = m_ldf32(m, src + 4u);
        float pz = m_ldf32(m, src + 8u);

        float tx = m03 + (((px * m00) + (py * m01)) + (pz * m02));
        float ty = m13 + (((px * m10) + (py * m11)) + (pz * m12));
        float tz = m23 + (((px * m20) + (py * m21)) + (pz * m22));

        corners[k][0] = tx;
        corners[k][1] = ty;
        corners[k][2] = tz;

        if (min_x > tx) { min_x = tx; m_stf32(m, x19 + 0x21cu, tx); }
        if (min_y > ty) { min_y = ty; m_stf32(m, x19 + 0x220u, ty); }
        if (min_z > tz) { min_z = tz; m_stf32(m, x19 + 0x224u, tz); }
        if (max_x < tx) { max_x = tx; m_stf32(m, x19 + 0x228u, tx); }
        if (max_y < ty) { max_y = ty; m_stf32(m, x19 + 0x22cu, ty); }
        if (max_z < tz) { max_z = tz; m_stf32(m, x19 + 0x230u, tz); }
    }

    uint32_t x20 = m_ldp32(m, 0x042d4a50u);
    float n[6][3];

    // n[0] from x19 + 0x104
    {
        float vx = m_ldf32(m, x19 + 0x104u), vy = m_ldf32(m, x19 + 0x108u), vz = m_ldf32(m, x19 + 0x10cu);
        n[0][0] = ((vx * m00) + (vy * m01)) + (vz * m02);
        n[0][1] = ((vx * m10) + (vy * m11)) + (vz * m12);
        n[0][2] = ((vx * m20) + (vy * m21)) + (vz * m22);
    }

    // n[2] and n[3] from x20 (+d and -d with exact fsub sequence)
    {
        float dx = m_ldf32(m, x20 + 0u), dy = m_ldf32(m, x20 + 4u), dz = m_ldf32(m, x20 + 8u);
        float ndx = -dx;
        float m01_dy = m01 * dy, m11_dy = m11 * dy, m21_dy = m21 * dy;
        float m02_dz = m02 * dz, m12_dz = m12 * dz, m22_dz = m22 * dz;

        n[2][0] = ((m00 * dx)  + m01_dy) + m02_dz;
        n[2][1] = ((m10 * dx)  + m11_dy) + m12_dz;
        n[2][2] = ((m20 * dx)  + m21_dy) + m22_dz;
        n[3][0] = ((m00 * ndx) - m01_dy) - m02_dz;
        n[3][1] = ((m10 * ndx) - m11_dy) - m12_dz;
        n[3][2] = ((m20 * ndx) - m21_dy) - m22_dz;
    }

    // n[1] from x19 + 0x110, n[4] from x19 + 0x11c, n[5] from x19 + 0x128
    {
        const uint32_t offs[3] = { 0x110u, 0x11cu, 0x128u };
        const uint32_t idxs[3] = { 1u, 4u, 5u };
        for (uint32_t j = 0u; j < 3u; j++) {
            float vx = m_ldf32(m, x19 + offs[j] + 0u);
            float vy = m_ldf32(m, x19 + offs[j] + 4u);
            float vz = m_ldf32(m, x19 + offs[j] + 8u);
            uint32_t idx = idxs[j];
            n[idx][0] = ((m00 * vx) + (m01 * vy)) + (m02 * vz);
            n[idx][1] = ((m10 * vx) + (m11 * vy)) + (m12 * vz);
            n[idx][2] = ((m20 * vx) + (m21 * vy)) + (m22 * vz);
        }
    }

    for (uint32_t k = 0u; k < 6u; k++) {
        frustum_normalize3(c, n[k]);
    }

    // Plane d = -dot(corner[ci], n[k])
    const uint32_t corner_idx[6] = { 0u, 2u, 0u, 4u, 1u, 3u };
    for (uint32_t k = 0u; k < 6u; k++) {
        uint32_t ci = corner_idx[k];
        float dot = ((corners[ci][0] * n[k][0]) + (corners[ci][1] * n[k][1])) + (corners[ci][2] * n[k][2]);
        m_stf32(m, x19 + 0x1b0u + k * 0x10u, -dot);
    }

    float eps_hi = m_ldf32(m, 0x039d5b54u); // +1e-4f
    float eps_lo = m_ldf32(m, 0x039d6270u); // -1e-4f
    for (uint32_t k = 0u; k < 6u; k++) {
        frustum_store_checked_normal(c, x19 + 0x1a4u + k * 0x10u, x20, n[k], eps_hi, eps_lo);
    }
}

// 0x0173ca90 (78 insns, calls cosf/sinf): world curvature cylinder-bend position transform
void hle_game_0173ca90(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];

    float s8  = m_ldf32(m, x0 + 0u);
    float s10 = m_ldf32(m, x0 + 4u);
    float s9  = m_ldf32(m, x0 + 8u);

    uint32_t x19 = m_ldp32(m, 0x042d0780u);
    uint32_t x8  = m_ldp32(m, m_ldp32(m, x19) + 0x78u);
    if (x8 != 0u) {
        float s2  = m_ldf32(m, x8 + 0x38u);
        float s0  = m_ldf32(m, x8 + 0x40u);
        float s3  = m_ldf32(m, 0x039d5bb4u);
        float s1  = m_ldf32(m, 0x039d5eccu);
        double d12 = m_ldf64(m, 0x039d4fa8u);
        double d2  = m_ldf64(m, 0x039d4eb0u);

        float ang = (s0 * s1) * ((s9 + s2) / s3);
        float s13 = (float)((d2 / ((double)s0 * d12)) + (double)s10);

        float cs = hle_cosf_exact(ang);
        if (cs == 0.0f) {
            cs = m_ldf32(m, 0x039d6404u);
        }
        float s14 = cs * s13;
        float sn  = hle_sinf_exact(ang);

        x8 = m_ldp32(m, m_ldp32(m, x19) + 0x78u);
        float blend = m_ldf32(m, x8 + 0x3cu);
        float curv  = m_ldf32(m, x8 + 0x40u);
        double d6   = m_ldf64(m, 0x039d50b0u);

        float inv_b = 1.0f - blend;
        float s5    = s10 * inv_b;
        float s1_z  = s9  * inv_b;
        double d3   = (double)s14 + (d6 / ((double)curv * d12));

        s9  = ((sn * s13) * blend) + s1_z;
        s10 = (float)((d3 * (double)blend) + (double)s5);
    }

    v_set32(&c->v[0], f32_to_u32(s8));
    v_set32(&c->v[1], f32_to_u32(s10));
    v_set32(&c->v[2], f32_to_u32(s9));
}

static inline uint32_t vcall_get_f0(Cpu *c, uint32_t obj) {
    const uint8_t *m = c->mem;
    uint32_t vtbl = m_ldp32(m, obj);
    c->x[0] = (uint64_t)obj;
    guest_call(c, m_ld64(m, vtbl + 0xf0u));
    return (uint32_t)c->x[0];
}

#ifndef GAME_HOT_HLE_STANDALONE
typedef struct T4GridAabbCache {
    uint32_t x19;
    uint32_t s8_min_bits;
    uint32_t by_bits;
    uint32_t s10_mn_bits;
    uint32_t dx_bits;
    uint32_t dy_bits;
    uint32_t dz_bits;
    int32_t  nx;
    int32_t  ny;
    int32_t  nz;
    uint32_t first_cell_va;
    uint32_t hits;
    uint8_t  valid;
} T4GridAabbCache;

static T4GridAabbCache s_t4_grid_aabb_cache;
#endif

// 0x0173f7b0 (201 insns): 3D spatial grid AABB rebuild triple-loop
void hle_game_0173f7b0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x22 = x19 + 0x7a129cu;
    uint32_t x23 = m_ldp32(m, m_ldp32(m, x19 + 8u) + 8u);

    uint32_t g70 = m_ldp32(m, m_ldp32(m, m_ldp32(m, 0x042d0780u)) + 0x70u);
    uint8_t  w20 = m_ld8(m, g70 + 0xc8u);

    c->x[0] = (uint64_t)(g70 + 0x108u);
    guest_call(c, 0x0173cbd0ull);

    uint32_t x24 = x19 + 0x7a1290u;
    uint32_t x25 = x19 + 0x7a1294u;
    uint32_t x26 = x19 + 0x7a1298u;
    m_stf32(m, x24, v_getf32(&c->v[0], 0));
    m_stf32(m, x25, v_getf32(&c->v[1], 0));
    m_stf32(m, x26, v_getf32(&c->v[2], 0));

    uint32_t x20 = x23 + 0x190u;
    uint32_t x21 = x23 + 0x158u;

#ifndef GAME_HOT_HLE_STANDALONE
    // Hoist all 9 pure invariant agl::utl::Parameter::ptr() vtable[+0xf0] calls to 2 calls!
    uint32_t p20 = vcall_get_f0(c, x20);
    uint32_t p21 = vcall_get_f0(c, x21);

    if (w20 != 0u) {
        m_stf32(m, x25, -1.0f);
    } else {
        float s8 = m_ldf32(m, p20 + 4u);
        float s0 = (float)(int32_t)m_ld32(m, p21 + 4u);
        float s3 = (s8 * s0) * (-0.5f);
        m_stf32(m, x25, m_ldf32(m, x25) + s3);
    }

    float s8_a = m_ldf32(m, p20 + 0u);
    float s0_a = (float)(int32_t)m_ld32(m, p21 + 0u);
    float s11  = (s8_a * s0_a) * 0.5f;

    float s9_a = m_ldf32(m, p20 + 8u);
    float s0_b = (float)(int32_t)m_ld32(m, p21 + 8u);
    float half_z = (s9_a * s0_b) * 0.5f;

    float bx = m_ldf32(m, x24);
    float by = m_ldf32(m, x25);
    float bz = m_ldf32(m, x26);

    float s13    = by + 0.0f;
    float s8_min = bx - s11;
    float s10_mn = bz - half_z;
    float s11_mx = s11 + bx;
    float s14_mx = bz + half_z;

    float s15    = m_ldf32(m, p20 + 4u);
    float s0_cnt = (float)(int32_t)m_ld32(m, p21 + 4u);

    m_stf32(m, x19 + 0x7a1278u, s8_min);
    m_stf32(m, x19 + 0x7a127cu, by);
    m_stf32(m, x19 + 0x7a1280u, s10_mn);
    m_stf32(m, x19 + 0x7a1284u, s11_mx + 0.0f);
    m_stf32(m, x19 + 0x7a1288u, s13 + (s15 * s0_cnt));
    m_stf32(m, x19 + 0x7a128cu, s14_mx + 0.0f);

    uint32_t step_p = p20;
#else
    if (w20 != 0u) {
        m_stf32(m, x25, -1.0f);
    } else {
        float s8 = m_ldf32(m, vcall_get_f0(c, x20) + 4u);
        float s0 = (float)(int32_t)m_ld32(m, vcall_get_f0(c, x21) + 4u);
        float s3 = (s8 * s0) * (-0.5f);
        m_stf32(m, x25, m_ldf32(m, x25) + s3);
    }

    float s8_a = m_ldf32(m, vcall_get_f0(c, x20) + 0u);
    float s0_a = (float)(int32_t)m_ld32(m, vcall_get_f0(c, x21) + 0u);
    float s11  = (s8_a * s0_a) * 0.5f;

    float s9_a = m_ldf32(m, vcall_get_f0(c, x20) + 8u);
    float s0_b = (float)(int32_t)m_ld32(m, vcall_get_f0(c, x21) + 8u);
    float half_z = (s9_a * s0_b) * 0.5f;

    float bx = m_ldf32(m, x24);
    float by = m_ldf32(m, x25);
    float bz = m_ldf32(m, x26);

    float s13    = by + 0.0f;
    float s8_min = bx - s11;
    float s10_mn = bz - half_z;
    float s11_mx = s11 + bx;
    float s14_mx = bz + half_z;

    float s15    = m_ldf32(m, vcall_get_f0(c, x20) + 4u);
    float s0_cnt = (float)(int32_t)m_ld32(m, vcall_get_f0(c, x21) + 4u);

    m_stf32(m, x19 + 0x7a1278u, s8_min);
    m_stf32(m, x19 + 0x7a127cu, by);
    m_stf32(m, x19 + 0x7a1280u, s10_mn);
    m_stf32(m, x19 + 0x7a1284u, s11_mx + 0.0f);
    m_stf32(m, x19 + 0x7a1288u, s13 + (s15 * s0_cnt));
    m_stf32(m, x19 + 0x7a128cu, s14_mx + 0.0f);

    uint32_t step_p = vcall_get_f0(c, x20);
#endif
    int32_t nx = (int32_t)m_ld32(m, x22);
    if (nx < 1) return;

    float dx = m_ldf32(m, step_p + 0u);
    float dy = m_ldf32(m, step_p + 4u);
    float dz = m_ldf32(m, step_p + 8u);
    uint32_t base = x19 + 0x78u;

#ifndef GAME_HOT_HLE_STANDALONE
    int32_t ny0 = (int32_t)m_ld32(m, x22 + 4u);
    int32_t nz0 = (int32_t)m_ld32(m, x22 + 8u);
    if (ny0 < 1 || nz0 < 1) return;

    uint32_t first_cell_va = m_ldp32(m, base);
    uint32_t b_s8_min = f32_to_u32(s8_min);
    uint32_t b_by     = f32_to_u32(by);
    uint32_t b_s10_mn = f32_to_u32(s10_mn);
    uint32_t b_dx     = f32_to_u32(dx);
    uint32_t b_dy     = f32_to_u32(dy);
    uint32_t b_dz     = f32_to_u32(dz);

    if (s_t4_grid_aabb_cache.valid != 0u &&
        s_t4_grid_aabb_cache.hits < 29u &&
        s_t4_grid_aabb_cache.x19 == x19 &&
        s_t4_grid_aabb_cache.s8_min_bits == b_s8_min &&
        s_t4_grid_aabb_cache.by_bits == b_by &&
        s_t4_grid_aabb_cache.s10_mn_bits == b_s10_mn &&
        s_t4_grid_aabb_cache.dx_bits == b_dx &&
        s_t4_grid_aabb_cache.dy_bits == b_dy &&
        s_t4_grid_aabb_cache.dz_bits == b_dz &&
        s_t4_grid_aabb_cache.nx == nx &&
        s_t4_grid_aabb_cache.ny == ny0 &&
        s_t4_grid_aabb_cache.nz == nz0 &&
        s_t4_grid_aabb_cache.first_cell_va == first_cell_va &&
        first_cell_va != 0u &&
        m_ld32(m, first_cell_va + 0u) == b_s8_min &&
        m_ld32(m, first_cell_va + 4u) == b_by &&
        m_ld32(m, first_cell_va + 8u) == b_s10_mn) {
        s_t4_grid_aabb_cache.hits++;
        return;
    }
#endif

    for (int64_t ix = 0; ; ) {
        int32_t ny = (int32_t)m_ld32(m, x22 + 4u);
        if (ny >= 1) {
            float cx = s8_min + (dx * (float)(int32_t)ix);
            uint32_t x_slot = ((uint64_t)ix < 0x64ull) ? (base + (uint32_t)ix * 0x13880u) : base;
            for (int64_t iy = 0; ; ) {
                int32_t nz = (int32_t)m_ld32(m, x22 + 8u);
                if (nz >= 1) {
                    float cy = by + (dy * (float)(int32_t)iy);
                    uint32_t y_slot = ((uint64_t)iy < 0x64ull) ? (x_slot + (uint32_t)iy * 0x320u) : x_slot;
                    for (int64_t iz = 0; ; ) {
                        float cz = s10_mn + (dz * (float)(int32_t)iz);
                        uint32_t z_slot = ((uint64_t)iz < 0x64ull) ? (y_slot + (uint32_t)iz * 8u) : y_slot;
                        uint32_t cell = m_ldp32(m, z_slot);
                        m_stf32(m, cell + 0u, cx);
                        m_stf32(m, cell + 4u, cy);
                        m_stf32(m, cell + 8u, cz);
                        cell = m_ldp32(m, z_slot);
                        m_stf32(m, cell + 0x0cu, dx + m_ldf32(m, cell + 0u));
                        m_stf32(m, cell + 0x10u, dy + m_ldf32(m, cell + 4u));
                        m_stf32(m, cell + 0x14u, dz + m_ldf32(m, cell + 8u));
                        iz++;
                        if (iz >= (int64_t)(int32_t)m_ld32(m, x22 + 8u)) break;
                    }
                }
                iy++;
                if (iy >= (int64_t)(int32_t)m_ld32(m, x22 + 4u)) break;
            }
        }
        ix++;
        if (ix >= (int64_t)(int32_t)m_ld32(m, x22)) break;
    }

#ifndef GAME_HOT_HLE_STANDALONE
    s_t4_grid_aabb_cache.x19           = x19;
    s_t4_grid_aabb_cache.s8_min_bits   = b_s8_min;
    s_t4_grid_aabb_cache.by_bits       = b_by;
    s_t4_grid_aabb_cache.s10_mn_bits   = b_s10_mn;
    s_t4_grid_aabb_cache.dx_bits       = b_dx;
    s_t4_grid_aabb_cache.dy_bits       = b_dy;
    s_t4_grid_aabb_cache.dz_bits       = b_dz;
    s_t4_grid_aabb_cache.nx            = nx;
    s_t4_grid_aabb_cache.ny            = ny0;
    s_t4_grid_aabb_cache.nz            = nz0;
    s_t4_grid_aabb_cache.first_cell_va = first_cell_va;
    s_t4_grid_aabb_cache.hits          = 0u;
    s_t4_grid_aabb_cache.valid         = 1u;
#endif
}

// ============================================================================
// Cluster 3: Occlusion clipper & UI2D world matrix accumulation
//   0x02aa6f60, 0x02d5cf30
// ============================================================================

// 0x02aa6f60 (125 insns): double-buffered occlusion polygon clipper loop
void hle_game_02aa6f60(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t x20 = c->x[1];
    uint32_t x24 = x19 + 0x18u;

    int32_t cur_buf = (int32_t)m_ld32(m, x19 + 0x48u);
    m_st32(m, x19 + 0x10u, 0u);
    uint32_t cur_arr = ((uint32_t)cur_buf < 2u) ? (x24 + (uint32_t)cur_buf * 0x18u) : x24;

    if ((int32_t)m_ld32(m, cur_arr + 0x10u) >= 1) {
        for (int64_t idx = 0; ; ) {
            uint32_t other    = (~(uint32_t)cur_buf) & 1u;
            uint32_t x22_cnt  = x19 + other * 0x18u + 0x28u;
            int32_t  oc       = (int32_t)m_ld32(m, x22_cnt);
            uint64_t x21      = 0ull;

            if (oc <= 0xf) {
                uint32_t oarr  = x19 + other * 0x18u;
                uint32_t ocap  = m_ld32(m, oarr + 0x18u);
                uint32_t optr  = m_ldp32(m, oarr + 0x20u);
                int64_t  oslot = (ocap > (uint32_t)oc) ? (int64_t)oc : 0;
                x21 = m_ld64(m, optr + (uint32_t)(oslot << 3));
                uint32_t n   = m_ld32(m, (uint32_t)x21);
                uint32_t buf = m_ldp32(m, (uint32_t)x21 + 8u);
                uint32_t nb  = (n + (n << 1)) << 2;
                if (nb != 0u) memset(m + buf, 0, nb);
                m_st32(m, (uint32_t)x21 + 0x10u, 0u);
                m_st32(m, x22_cnt, m_ld32(m, x22_cnt) + 1u);
            }

            int32_t c10 = (int32_t)m_ld32(m, x19 + 0x10u);
            if (c10 > 0xf) break;

            uint32_t cap0  = m_ld32(m, x19);
            uint32_t ptr0  = m_ldp32(m, x19 + 8u);
            int64_t  slot0 = (cap0 > (uint32_t)c10) ? (int64_t)c10 : 0;
            uint64_t x22_p = m_ld64(m, ptr0 + (uint32_t)(slot0 << 3));
            uint32_t n2    = m_ld32(m, (uint32_t)x22_p);
            uint32_t buf2  = m_ldp32(m, (uint32_t)x22_p + 8u);
            uint32_t nb2   = (n2 + (n2 << 1)) << 2;
            if (nb2 != 0u) memset(m + buf2, 0, nb2);
            m_st32(m, (uint32_t)x22_p + 0x10u, 0u);
            m_st32(m, x19 + 0x10u, m_ld32(m, x19 + 0x10u) + 1u);

            if (x21 == 0ull || x22_p == 0ull) break;

            cur_buf = (int32_t)m_ld32(m, x19 + 0x48u);
            uint32_t ca     = ((uint32_t)cur_buf < 2u) ? (x24 + (uint32_t)cur_buf * 0x18u) : x24;
            uint32_t ca_cap = m_ld32(m, ca);
            uint32_t ca_ptr = m_ldp32(m, ca + 8u);
            uint32_t e_off  = ((uint64_t)idx < (uint64_t)ca_cap) ? (uint32_t)(idx << 3) : 0u;
            uint64_t x3     = m_ld64(m, ca_ptr + e_off);

            c->x[0] = (uint64_t)buf2;
            c->x[1] = x21;
            c->x[2] = x22_p;
            c->x[3] = x3;
            c->x[4] = x20;
            guest_call(c, 0x02aa72f0ull);

            if (m_ld32(m, (uint32_t)x21 + 0x10u) == 0u) {
                uint32_t o2 = (~m_ld32(m, x19 + 0x48u)) & 1u;
                uint32_t p2 = x19 + o2 * 0x18u + 0x28u;
                m_st32(m, p2, m_ld32(m, p2) - 1u);
                m_st32(m, x19 + 0x10u, m_ld32(m, x19 + 0x10u) - 1u);
            }

            cur_buf = (int32_t)m_ld32(m, x19 + 0x48u);
            uint32_t ca2 = ((uint32_t)cur_buf < 2u) ? (x24 + (uint32_t)cur_buf * 0x18u) : x24;
            int64_t lim  = (int64_t)(int32_t)m_ld32(m, ca2 + 0x10u);
            idx++;
            if (idx >= lim) break;
        }
    }

    uint32_t w8 = m_ld32(m, x19 + 0x48u);
    uint32_t o  = (~w8) & 1u;
    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)(x19 + o * 0x18u + 0x18u);
    guest_call(c, 0x02aa7610ull);

    uint32_t cur = m_ld32(m, x19 + 0x48u);
    uint32_t w9  = cur & 1u;
    uint32_t nxt = w9 ^ 1u;
    if ((c->x[0] & 1ull) != 0ull) {
        m_st32(m, x19 + 0x48u, nxt);
        nxt = w9;
    }
    m_st32(m, x19 + nxt * 0x18u + 0x28u, 0u);
}

static inline void mat34_mul_row_major_exact(uint8_t *m, uint32_t dst,
                                             const float A[3][4], const float B[3][4]) {
    for (uint32_t r = 0u; r < 3u; r++) {
        float a0 = A[r][0], a1 = A[r][1], a2 = A[r][2], a3 = A[r][3];
        for (uint32_t j = 0u; j < 4u; j++) {
            float acc = fmaf(B[2][j], a2, fmaf(B[1][j], a1, B[0][j] * a0));
            float res = ((j == 3u) ? a3 : 0.0f) + acc;
            m_stf32(m, dst + (r << 4) + (j << 2), res);
        }
    }
}

// 0x02d5cf30 (237 insns): UI2D Pane world matrix parent-chain accumulator
void hle_game_02d5cf30(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];

    // Store identity 3x4 from rodata
    for (uint32_t i = 0u; i < 4u; i++) {
        m_st32(m, x19 + 0x00u + (i << 2), m_ld32(m, 0x039d5680u + (i << 2)));
        m_st32(m, x19 + 0x10u + (i << 2), m_ld32(m, 0x039d59a0u + (i << 2)));
        m_st32(m, x19 + 0x20u + (i << 2), m_ld32(m, 0x039d50f0u + (i << 2)));
    }
    if (x20 == 0u) return;

    // Inlined 0x02ce2d80
    uint32_t layout_ptr = m_ldp32(m, x20 + 0xc9u);
    uint32_t x21        = m_ldp32(m, layout_ptr + 8u);
    uint32_t x22        = m_ldp32(m, m_ldp32(m, x21 + 0x28u) + 0x28u);
    float    deg2rad    = m_ldf32(m, 0x039d5eccu);

    uint32_t x23 = x20;
    while (x23 != 0u) {
        uint8_t flags = m_ld8(m, x23 + 0x58u);
        if ((flags & 0x40u) != 0u) {
            uint32_t cam_id = m_ld32(m, m_ldp32(m, m_ldp32(m, x21 + 8u) + 0x50u) + 0x218u);
            c->x[0] = (uint64_t)cam_id;
            guest_call(c, 0x02efde80ull);
            uint64_t cam_arg = c->x[0];

            uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d0a60u));
            c->x[0] = (uint64_t)mgr;
            c->x[1] = cam_arg;
            guest_call(c, m_ld64(m, m_ldp32(m, mgr) + 0x110u));

            uint64_t saved_sp = c->sp;
            uint32_t sp_va    = (uint32_t)(saved_sp - 0x110ull);
            c->sp             = (uint64_t)sp_va;
            c->x[1] = c->x[0];
            c->x[0] = (uint64_t)(sp_va + 0x60u);
            guest_call(c, 0x01058f00ull);
            c->sp = saved_sp;

            float A[3][4], B[3][4];
            for (uint32_t r = 0u; r < 3u; r++) {
                for (uint32_t j = 0u; j < 4u; j++) {
                    A[r][j] = m_ldf32(m, sp_va + 0x60u + (r << 4) + (j << 2));
                    B[r][j] = m_ldf32(m, x20   + 0x70u + (r << 4) + (j << 2));
                }
            }
            mat34_mul_row_major_exact(m, x19, A, B);
            return;
        }

        float L[3][4];
        if ((flags & 0x20u) != 0u) {
            uint32_t src = m_ldp32(m, x23 + 0xa0u);
            for (uint32_t r = 0u; r < 3u; r++) {
                for (uint32_t j = 0u; j < 4u; j++) {
                    L[r][j] = m_ldf32(m, src + (r << 4) + (j << 2));
                }
            }
        } else {
            float sx = m_ldf32(m, x23 + 0x48u);
            float sy = m_ldf32(m, x23 + 0x4cu);
            if ((flags & 4u) != 0u && (m_ld8(m, x22 + 0x18eu) & 1u) != 0u) {
                sy = sy * m_ldf32(m, x22 + 0xb4u);
                sx = sx * m_ldf32(m, x22 + 0xb0u);
            }

            float tx = m_ldf32(m, x23 + 0x30u);
            float ty = m_ldf32(m, x23 + 0x34u);
            float tz = m_ldf32(m, x23 + 0x38u);

            uint32_t par = m_ldp32(m, x23 + 0x18u);
            if (par != 0u) {
                uint8_t  b5b = m_ld8(m, x23 + 0x5bu);
                uint32_t ha  = (b5b >> 4) & 3u;
                if (ha == 2u) {
                    tx = tx + (m_ldf32(m, par + 0x50u) * 0.5f);
                } else if (ha == 1u) {
                    tx = tx + (m_ldf32(m, par + 0x50u) * (-0.5f));
                }
                uint32_t va = (uint32_t)(b5b >> 6);
                if (va == 2u) {
                    ty = ty + (m_ldf32(m, par + 0x54u) * (-0.5f));
                } else if (va == 1u) {
                    ty = ty + (m_ldf32(m, par + 0x54u) * 0.5f);
                }
            }

            float rx = m_ldf32(m, x23 + 0x3cu);
            float ry = m_ldf32(m, x23 + 0x40u);
            if (rx == 0.0f && ry == 0.0f && m_ldf32(m, x23 + 0x44u) == 0.0f) {
                L[0][0] = sx;   L[0][1] = 0.0f; L[0][2] = 0.0f; L[0][3] = tx;
                L[1][0] = 0.0f; L[1][1] = sy;   L[1][2] = 0.0f; L[1][3] = ty;
                L[2][0] = 0.0f; L[2][1] = 0.0f; L[2][2] = 1.0f; L[2][3] = tz;
            } else {
                float rz  = m_ldf32(m, x23 + 0x44u);
                float arx = rx * deg2rad;
                float ary = ry * deg2rad;
                float arz = rz * deg2rad;

                float s_x = hle_sinf_exact(arx), s_y = hle_sinf_exact(ary), s_z = hle_sinf_exact(arz);
                float c_x = hle_cosf_exact(arx), c_y = hle_cosf_exact(ary), c_z = hle_cosf_exact(arz);

                float cy_cz  = c_y * c_z;
                float sx_sy  = s_x * s_y;
                float sz_cx  = s_z * c_x;
                float t_s18  = sx_sy * s_z;
                float t_s7   = sx_sy * c_z;
                float cx_cz  = c_x * c_z;

                L[0][0] = sx * cy_cz;
                L[0][1] = sy * (t_s7 - sz_cx);
                L[0][2] = (s_x * s_z) + (s_y * cx_cz);
                L[0][3] = tx;

                L[1][0] = sx * (s_z * c_y);
                L[1][1] = sy * (t_s18 + cx_cz);
                L[1][2] = (s_y * sz_cx) - (s_x * c_z);
                L[1][3] = ty;

                L[2][0] = -(sx * s_y);
                L[2][1] = sy * (s_x * c_y);
                L[2][2] = c_x * c_y;
                L[2][3] = tz;
            }
        }

        float M[3][4];
        for (uint32_t r = 0u; r < 3u; r++) {
            for (uint32_t j = 0u; j < 4u; j++) {
                M[r][j] = m_ldf32(m, x19 + (r << 4) + (j << 2));
            }
        }
        mat34_mul_row_major_exact(m, x19, L, M);
        x23 = m_ldp32(m, x23 + 0x18u);
    }
}

// ============================================================================
// Cluster 4: Worker thread hotspots
//   0x0201e810, 0x031fff60, 0x05149d30
// ============================================================================

// 0x0201e810 (218 insns, Worker #3): audio PCM int16->float32 unpack & queue push
void hle_game_0201e810(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x22 = (uint32_t)c->x[1];
    uint32_t x19 = x20 + 0x38u;

    c->x[0] = (uint64_t)x19;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_sead_cs_lock(c);
#else
    guest_call(c, 0x029a25a0ull); // sead::CriticalSection::lock
#endif

    int32_t w8 = (int32_t)m_ld32(m, x20 + 0x2a0u);
    if (w8 == 0) {
        uint64_t tail0 = ((int32_t)m_ld32(m, x20 + 0x90u) >= 1) ? m_ld64(m, x20 + 0x88u) : 0ull;
        uint32_t x23   = (tail0 != 0ull) ? ((uint32_t)tail0 - 8u) : 0u;
        uint64_t elem  = m_ld64(m, x23);
        list_unlink_node(m, x23 + 8u);
        m_st32(m, x20 + 0x90u, m_ld32(m, x20 + 0x90u) - 1u);
        m_st64(m, x23, m_ld64(m, x20 + 0x98u));
        w8 = (int32_t)m_ld32(m, x20 + 0x2a0u);
        int32_t w9 = (int32_t)m_ld32(m, x20 + 0x2b8u);
        m_st64(m, x20 + 0x98u, (uint64_t)x23);
        if (w8 < w9) {
            uint32_t node = m_ldp32(m, x20 + 0x2a8u);
            if (node != 0u) {
                m_st64(m, x20 + 0x2a8u, m_ld64(m, node));
            }
            m_st64(m, node, elem);
            m_st64(m, node + 0x10u, 0ull);
            m_st64(m, node + 0x08u, 0ull);
            list_insert_after(m, x20 + 0x290u, node + 8u);
            w8 = (int32_t)(m_ld32(m, x20 + 0x2a0u) + 1u);
            m_st32(m, x20 + 0x2a0u, (uint32_t)w8);
        }
    }

    uint64_t tail1 = (w8 >= 1) ? m_ld64(m, x20 + 0x298u) : 0ull;
    uint32_t x23_2 = (tail1 != 0ull) ? ((uint32_t)tail1 - 8u) : 0u;
    uint64_t x21_64 = m_ld64(m, x23_2);
    uint32_t x21    = (uint32_t)x21_64;
    list_unlink_node(m, x23_2 + 8u);
    m_st32(m, x20 + 0x2a0u, m_ld32(m, x20 + 0x2a0u) - 1u);
    m_st64(m, x23_2, m_ld64(m, x20 + 0x2a8u));
    m_st64(m, x20 + 0x2a8u, (uint64_t)x23_2);

    c->x[0] = (uint64_t)x19;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_sead_cs_unlock(c);
#else
    guest_call(c, 0x029a25c0ull); // sead::CriticalSection::unlock
#endif

    uint64_t byte_len = m_ld64(m, x22 + 0x10u);
    int32_t  n_samp   = (int32_t)(uint32_t)(byte_len >> 1);
    if (n_samp >= 1) {
        int64_t  lim      = (int64_t)n_samp;
        uint32_t dst_base = x21 + 0x30u;
        uint32_t dst_cur  = dst_base;
        for (int64_t i = 0; i < lim; i += 4, dst_cur += 0x10u) {
            uint32_t src_cap = m_ld32(m, x22 + 0x18u);
            uint32_t src_ptr = m_ldp32(m, x22 + 0x20u);

            uint32_t p0 = ((uint64_t)i < (uint64_t)src_cap) ? (src_ptr + (uint32_t)(i << 1)) : src_ptr;
            float f0 = (float)(int32_t)(int16_t)m_ld16(m, p0);

            float f1 = 0.0f;
            if (i + 1 < lim) {
                uint32_t p1 = ((uint64_t)(i + 1) < (uint64_t)src_cap) ? (src_ptr + (uint32_t)((i + 1) << 1)) : src_ptr;
                f1 = (float)(int32_t)(int16_t)m_ld16(m, p1);
            }

            float f2 = 0.0f;
            if (i + 2 < lim) {
                uint32_t p2 = ((uint64_t)(i + 2) < (uint64_t)src_cap) ? (src_ptr + (uint32_t)((i + 2) << 1)) : src_ptr;
                f2 = (float)(int32_t)(int16_t)m_ld16(m, p2);
            }

            float f3 = 0.0f;
            if (i + 3 < lim) {
                uint32_t p3 = ((uint64_t)(i + 3) < (uint64_t)src_cap) ? (src_ptr + (uint32_t)((i + 3) << 1)) : src_ptr;
                f3 = (float)(int32_t)(int16_t)m_ld16(m, p3);
            }

            uint32_t out_p = (((uint64_t)i >> 7) < 0x4bull) ? dst_cur : dst_base;
            m_stf32(m, out_p + 0u,  f0);
            m_stf32(m, out_p + 4u,  f1);
            m_stf32(m, out_p + 8u,  f2);
            m_stf32(m, out_p + 12u, f3);
        }
        byte_len = m_ld64(m, x22 + 0x10u);
    }

    m_st64(m, x21 + 0x20u, byte_len);
    m_st8(m,  x21 + 1u,    0u);
    m_st8(m,  x21 + 3u,    m_ld8(m, x22 + 2u));
    m_st8(m,  x21 + 4u,    0u);
    m_st32(m, x21 + 8u,    m_ld32(m, x22 + 4u));
    m_st8(m,  x21 + 0u,    m_ld8(m, x22 + 0u));
    m_st8(m,  x21 + 2u,    m_ld8(m, x22 + 1u));
    m_st64(m, x21 + 0x18u, m_ld64(m, x22 + 8u));

    uint32_t x25     = x22 + 0x28u;
    uint64_t x23_dst = m_ld64(m, x21 + 0x9638u);
    c->x[0] = (uint64_t)x25;
    guest_call(c, m_ld64(m, m_ldp32(m, x25) + 0x18u));
    uint64_t x24_src = m_ld64(m, x25 + 8u);

    if (x23_dst != x24_src) {
        c->x[0] = (uint64_t)x25;
        guest_call(c, m_ld64(m, m_ldp32(m, x22 + 0x28u) + 0x18u));
        uint32_t str_p  = m_ldp32(m, x22 + 0x30u);
        uint8_t  nul_ch = m_ld8(m, m_ldp32(m, 0x042d0660u));
        uint32_t slen   = 0u;
        for (uint32_t k = 0u; ; k += 3u) {
            if (m_ld8(m, str_p + k)      == nul_ch) { slen = k;      break; }
            if (m_ld8(m, str_p + k + 1u) == nul_ch) { slen = k + 1u; break; }
            if (m_ld8(m, str_p + k + 2u) == nul_ch) { slen = k + 2u; break; }
            if (((k + 2u) >> 19) != 0u)             { slen = 0u;     break; }
        }
        int32_t cap_s  = (int32_t)m_ld32(m, x21 + 0x9640u);
        int32_t copy_n = ((int32_t)slen < cap_s) ? (int32_t)slen : (cap_s - 1);
        if (copy_n > 0) {
            memcpy(m + (uint32_t)x23_dst, m + (uint32_t)x24_src, (size_t)copy_n);
        }
        m_st8(m, (uint32_t)x23_dst + (uint32_t)copy_n, nul_ch);
    }

    c->x[0] = (uint64_t)x19;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_sead_cs_lock(c);
#else
    guest_call(c, 0x029a25a0ull); // sead::CriticalSection::lock
#endif
    if ((int32_t)m_ld32(m, x20 + 0x90u) < (int32_t)m_ld32(m, x20 + 0xa8u)) {
        uint32_t node = m_ldp32(m, x20 + 0x98u);
        if (node != 0u) {
            m_st64(m, x20 + 0x98u, m_ld64(m, node));
        }
        m_st64(m, node, x21_64);
        m_st64(m, node + 0x10u, 0ull);
        m_st64(m, node + 0x08u, 0ull);
        list_insert_after(m, x20 + 0x80u, node + 8u);
        m_st32(m, x20 + 0x90u, m_ld32(m, x20 + 0x90u) + 1u);
    }
    c->x[0] = (uint64_t)x19;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_sead_cs_unlock(c);
#else
    guest_call(c, 0x029a25c0ull); // sead::CriticalSection::unlock
#endif

    c->x[0] = x21_64;
}

// 0x031fff60 (149 insns, Worker #4): worker thread task dispatch loop
void hle_game_031fff60(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t x1  = c->x[1];

    uint8_t b = m_ld8(m, x19 + 0x104u);
    if ((b & 8u) != 0u) {
        if (x1 != 3ull) return;
        m_st8(m, x19 + 0x104u, (uint8_t)(b & 0xf7u));
        c->x[0] = (uint64_t)(x19 + 0x120u);
        guest_call(c, 0x029a2810ull);
    } else if (x1 == 2ull) {
        c->x[0] = (uint64_t)(x19 + 0x120u);
        guest_call(c, 0x029a2810ull);
        m_st8(m, x19 + 0x104u, (uint8_t)(m_ld8(m, x19 + 0x104u) | 8u));
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x60ull);
    c->sp             = (uint64_t)sp_va;

    int32_t w110 = (int32_t)m_ld32(m, x19 + 0x110u);
    if (w110 >= 1) {
        m_st32(m, x19 + 0x114u, (uint32_t)w110);
    }

    c->x[0] = (uint64_t)(sp_va + 0x10u);
    guest_call(c, 0x031ff9d0ull);
    c->x[0] = m_ld64(m, x19 + 0x180u);
    c->x[1] = (uint64_t)(sp_va + 0x10u);
    guest_call(c, 0x031fef90ull);

    uint32_t x20 = x19 + 0x30u;
    c->x[0] = (uint64_t)x20;
    c->x[1] = 1ull;
    guest_call(c, 0x029a2950ull);
    uint64_t msg = c->x[0];

    if (msg != m_ld64(m, x19 + 0xc0u)) {
        uint64_t x24 = m_ld64(m, 0x043321b0u) + 0x10ull;
        uint32_t x21 = x19 + 0x108u;
        uint32_t x22 = x19 + 0x150u;

        for (;;) {
            uint8_t fl = m_ld8(m, x19 + 0x104u);
            if (msg == 2ull) {
                m_st8(m, x19 + 0x104u, (uint8_t)(fl & 0x9fu));
                c->x[0] = (uint64_t)(sp_va + 0x10u);
                guest_call(c, 0x031ff9f0ull);
                m_st8(m, x19 + 0x104u, (uint8_t)(m_ld8(m, x19 + 0x104u) & 0x9fu));
                c->sp = saved_sp;
                return;
            }

            m_st8(m, x19 + 0x104u, (uint8_t)(fl | 0x60u));
            c->x[0] = m_ld64(m, x19 + 0x180u);
            c->x[1] = (uint64_t)x21;
#ifndef GAME_HOT_HLE_STANDALONE
            hle_game_031ff560(c);
#else
            guest_call(c, 0x031ff560ull);
#endif

            fl = m_ld8(m, x19 + 0x104u);
            uint64_t job = m_ld64(m, x19 + 0x108u);
            uint8_t  fl_nb = (uint8_t)(fl & 0xbfu);
            m_st8(m, x19 + 0x104u, fl_nb);

            if (job == 0ull) {
                m_st8(m, x19 + 0x104u, (uint8_t)(fl & 0x9fu));
                c->x[0] = m_ld64(m, x19 + 0x180u);
#ifndef GAME_HOT_HLE_STANDALONE
                hle_game_031fedf0(c);
#else
                guest_call(c, 0x031fedf0ull);
#endif
                c->x[0] = (uint64_t)(sp_va + 0x10u);
                guest_call(c, 0x031ff9f0ull);
                m_st8(m, x19 + 0x104u, (uint8_t)(m_ld8(m, x19 + 0x104u) & 0x9fu));
                c->sp = saved_sp;
                return;
            }

            m_st8(m, x19 + 0x104u, (uint8_t)(fl_nb | 0x80u));
            c->x[0] = job;
            c->x[1] = (uint64_t)x19;
            guest_call(c, 0x03200fc0ull);

            c->x[0] = (uint64_t)(sp_va + 0x10u);
            guest_call(c, 0x031ff9f0ull);

            {
                uint64_t job_exec = m_ld64(m, x19 + 0x108u);
                c->x[0] = job_exec;
#ifndef GAME_HOT_HLE_STANDALONE
                uint64_t vfn30 = m_ld64(m, m_ldp32(m, (uint32_t)job_exec) + 0x30u);
                if (__builtin_expect(vfn30 == 0x03201100ull, 1)) {
                    hle_game_03201100(c);
                } else {
                    guest_call(c, vfn30);
                }
                m_st32(m, (uint32_t)job_exec + 0x40u, 5u);
#else
                guest_call(c, 0x03200fd0ull);
#endif
            }

            c->x[0] = (uint64_t)(sp_va + 0x10u);
            guest_call(c, 0x031ff9d0ull);
            c->x[0] = m_ld64(m, x19 + 0x180u);
            c->x[1] = (uint64_t)(sp_va + 0x10u);
            guest_call(c, 0x031fef90ull);

            c->x[0] = m_ld64(m, x19 + 0x108u);
            guest_call(c, 0x03201000ull);

            uint64_t x23 = m_ld64(m, x19 + 0x108u);
            m_st64(m, x19 + 0x108u, 0ull);
            c->x[0] = (uint64_t)(sp_va + 0x10u);
            guest_call(c, 0x031ff9f0ull);

            if (x23 != 0ull) {
                m_st64(m, sp_va + 0x10u, x24);
                m_st8(m,  sp_va + 0x18u, 0u);
                c->x[0] = x23;
                c->x[1] = (uint64_t)(sp_va + 0x10u);
                guest_call(c, 0x03201010ull);

                c->x[0] = (uint64_t)sp_va;
                guest_call(c, 0x031ff9d0ull);
                c->x[0] = m_ld64(m, x19 + 0x180u);
                c->x[1] = (uint64_t)sp_va;
                guest_call(c, 0x031fef90ull);

                if (m_ld8(m, sp_va + 0x18u) == 0u) {
                    c->x[0] = x23;
                    guest_call(c, 0x03201080ull);
                }

                m_st8(m, x19 + 0x104u, (uint8_t)(m_ld8(m, x19 + 0x104u) & 0x7fu));
                c->x[0] = (uint64_t)x22;
                guest_call(c, 0x029a2810ull);
                c->x[0] = m_ld64(m, x19 + 0x180u);
#ifndef GAME_HOT_HLE_STANDALONE
                hle_game_031fedf0(c);
#else
                guest_call(c, 0x031fedf0ull);
#endif
                c->x[0] = m_ld64(m, x19 + 0x180u);
                guest_call(c, 0x031fe860ull);

                fl = m_ld8(m, x19 + 0x104u);
                if ((uint32_t)c->x[0] == 0u) {
                    m_st8(m, x19 + 0x104u, (uint8_t)(fl & 0xdfu));
                    c->x[0] = (uint64_t)sp_va;
                    guest_call(c, 0x031ff9f0ull);
                    m_st8(m, x19 + 0x104u, (uint8_t)(m_ld8(m, x19 + 0x104u) & 0x9fu));
                    c->sp = saved_sp;
                    return;
                }
                m_st8(m, x19 + 0x104u, (uint8_t)(fl | 0x40u));
                c->x[0] = (uint64_t)sp_va;
                guest_call(c, 0x031ff9f0ull);
            }

            if ((int32_t)m_ld32(m, x19 + 0x110u) >= 1) {
                uint32_t rem = m_ld32(m, x19 + 0x114u) - 1u;
                m_st32(m, x19 + 0x114u, rem);
                if (rem == 0u) {
                    guest_call(c, 0x029a2fb0ull);
                    m_st32(m, x19 + 0x114u, m_ld32(m, x19 + 0x110u));
                }
            }

            c->x[0] = (uint64_t)(sp_va + 0x10u);
            guest_call(c, 0x031ff9d0ull);
            c->x[0] = m_ld64(m, x19 + 0x180u);
            c->x[1] = (uint64_t)(sp_va + 0x10u);
            guest_call(c, 0x031fef90ull);
            c->x[0] = (uint64_t)x20;
            c->x[1] = 1ull;
            guest_call(c, 0x029a2950ull);
            msg = c->x[0];
            if (msg == m_ld64(m, x19 + 0xc0u)) break;
        }
    }

    m_st8(m, x19 + 0x104u, (uint8_t)(m_ld8(m, x19 + 0x104u) & 0x9fu));
    c->x[0] = (uint64_t)(sp_va + 0x10u);
    guest_call(c, 0x031ff9f0ull);
    m_st8(m, x19 + 0x104u, (uint8_t)(m_ld8(m, x19 + 0x104u) & 0x9fu));
    c->sp = saved_sp;
}

// 0x05149d30 (sdk, 55 insns + inlined MemoryPoolInfo::Store & GetState):
// nn::audio::MemoryPoolManager::UpdateOutStatus(void*)
void hle_game_05149d30(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];

    c->x[0] = (uint64_t)x19;
    guest_call(c, 0x050cc4c0ull); // nn::os::LockMutex

    int32_t  count  = (int32_t)m_ld32(m, x19 + 0x20u);
    uint64_t offset = 0ull;
    if (count >= 1) {
        for (int64_t idx = 0; ; ) {
            uint32_t bits_arr = m_ldp32(m, x19 + 0x38u);
            uint32_t word_idx = (uint32_t)(((uint64_t)idx >> 5) & 0x07ffffffull);
            uint32_t mask     = 1u << ((uint32_t)idx & 31u);

            if ((m_ld32(m, bits_arr + (word_idx << 2)) & mask) != 0u) {
                uint32_t info   = m_ldp32(m, x19 + 0x28u) + (uint32_t)idx * 0x18u;
                uint32_t st_ptr = x20 + (uint32_t)offset;

                // Inlined nn::audio::MemoryPoolInfo::Store (0x05149900)
                uint32_t cur_st = m_ld32(m, info + 0x10u);
                if (cur_st >= 1u && cur_st <= 6u) {
                    uint32_t in_st = m_ld32(m, st_ptr);
                    if (cur_st == 1u || cur_st == 3u) {
                        if ((in_st | 2u) == 6u) m_st32(m, info + 0x10u, in_st);
                    } else if (cur_st == 2u) {
                        if (in_st == 3u)      m_st32(m, info + 0x10u, 3u);
                        else if (in_st == 4u) m_st32(m, info + 0x10u, 5u);
                    } else if (cur_st == 4u) {
                        if (in_st == 5u)      m_st32(m, info + 0x10u, 5u);
                        else if (in_st == 2u) m_st32(m, info + 0x10u, 3u);
                    } else if (cur_st == 5u) {
                        if (in_st == 2u)      m_st32(m, info + 0x10u, 2u);
                    } else { // cur_st == 6u
                        if (in_st == 1u)      m_st32(m, info + 0x10u, 1u);
                    }
                }
                offset += 0x10ull;

                // Inlined nn::audio::MemoryPoolInfo::GetState (0x051498d0)
                info = m_ldp32(m, x19 + 0x28u) + (uint32_t)idx * 0x18u;
                if (m_ld32(m, info + 0x10u) == 6u) {
                    uint32_t ba2 = m_ldp32(m, x19 + 0x38u);
                    uint32_t off = word_idx << 2;
                    m_st32(m, ba2 + off, m_ld32(m, ba2 + off) & ~mask);
                }
            } else {
                offset += 0x10ull;
            }

            idx++;
            if (idx >= (int64_t)(int32_t)m_ld32(m, x19 + 0x20u)) break;
        }
    }

    c->x[0] = (uint64_t)x19;
    guest_call(c, 0x050cc5a0ull); // nn::os::UnlockMutex
    c->x[0] = offset;
}

// ============================================================================
// Registration table
// ============================================================================

static const GameHotHleEntry g_game_hot_hle_t4_table[] = {
    // High-ROI compute-heavy Tier-4 native C HLEs (tiny 1-11 insn leaves & high-guest_call
    // dispatch loops stay in acnh_hot_0.rpl where gen.py inlines/direct-calls them in 1-3 cycles!)
    { 0x02b41700u, hle_game_02b41700, "game_02b41700" },
    { 0x02aa3e80u, hle_game_02aa3e80, "game_02aa3e80" },
    { 0x02a39990u, hle_game_02a39990, "game_02a39990" },
    { 0x0173ca90u, hle_game_0173ca90, "game_0173ca90" },
    { 0x0173f7b0u, hle_game_0173f7b0, "game_0173f7b0" },
    { 0x02aa6f60u, hle_game_02aa6f60, "game_02aa6f60" },
    { 0x02d5cf30u, hle_game_02d5cf30, "game_02d5cf30" },
    { 0x0201e810u, hle_game_0201e810, "game_0201e810" },
    { 0x05149d30u, hle_game_05149d30, "sdk_05149d30" },
};

const GameHotHleEntry *game_hot_hle_t4_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t4_table) / sizeof(g_game_hot_hle_t4_table[0]));
    }
    return g_game_hot_hle_t4_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t4_register(void) {
    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t4_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
