// Native C HLE implementations of Tier-17 Havok Cloth, Phive IK & Sensor hotspots:
//   - 0x03139f40: hclCapsuleShape::collideParticles (batch-16 + remainder, native-buffer fast path)
//   - 0x0311eda0: hclSimulateOperator::operate      (native-endian stack scratch buffer + direct-C chain)
//   - 0x030c35e0: hclStandardLinkConstraintSet::solve (native-buffer fast path)
//   - 0x03097330: hclWorld::step                    (direct-C operator & mutex dispatch)
//
// Also defines ClothNativeBuf: a stack-allocated, thread-safe (zero TLS / zero globals)
// native-endian particle scratch buffer shared between t17_cloth.c and t20_cloth2.c so
// all cloth substeps, Verlet integration, link/local-range constraints, and capsule
// collisions operate on native PPC32 floats without per-access lwbrx/stwbrx stalls.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"
#include "guest_mem.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CLOTH_NBUF_MAX 256u

typedef struct __attribute__((aligned(16))) {
    float x, y, z, w;
} ClothVec4;

typedef struct __attribute__((aligned(16))) {
    float mass, inv_mass, rad, fric;
} ClothPData;

typedef struct __attribute__((aligned(16))) {
    uint32_t   sim_data;    // guest VA of hclSimClothInstance
    uint32_t   setup_data;  // guest VA of hclSimClothData
    uint32_t   pos_base;    // guest VA of currentPositions (sim_data + 0x20)
    uint32_t   prev_base;   // guest VA of previousPositions (sim_data + 0x30)
    uint32_t   pdata_base;  // guest VA of particleDatas (setup_data + 0x40)
    uint32_t   num_parts;   // particle count (1 .. CLOTH_NBUF_MAX)
    uint8_t    pos_dirty;   // 1 if pos[] has unflushed writes
    uint8_t    prev_dirty;  // 1 if prev[] has unflushed writes
    uint8_t    valid;       // 1 if pos[] & prev[] are synced with guest RAM
    uint8_t    _pad;
    uint32_t   _pad2;       // pads header to +0x20 so pos/prev/pdata are 16-byte aligned
    ClothVec4  pos[CLOTH_NBUF_MAX];
    ClothVec4  prev[CLOTH_NBUF_MAX];
    ClothPData pdata[CLOTH_NBUF_MAX];
} ClothNativeBuf;

#if defined(__cplusplus)
static_assert((offsetof(ClothNativeBuf, pos) % 16u) == 0u,
              "ClothNativeBuf.pos must be 16-byte aligned");
static_assert((offsetof(ClothNativeBuf, prev) % 16u) == 0u,
              "ClothNativeBuf.prev must be 16-byte aligned");
static_assert((offsetof(ClothNativeBuf, pdata) % 16u) == 0u,
              "ClothNativeBuf.pdata must be 16-byte aligned");
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert((offsetof(ClothNativeBuf, pos) % 16u) == 0u,
               "ClothNativeBuf.pos must be 16-byte aligned");
_Static_assert((offsetof(ClothNativeBuf, prev) % 16u) == 0u,
               "ClothNativeBuf.prev must be 16-byte aligned");
_Static_assert((offsetof(ClothNativeBuf, pdata) % 16u) == 0u,
               "ClothNativeBuf.pdata must be 16-byte aligned");
#endif

ACNH_ALWAYS_INLINE void cloth_nbuf_load_pos_prev(const uint8_t *m, ClothNativeBuf *nb) {
    uint32_t n = nb->num_parts;
    uint32_t pa = nb->pos_base;
    uint32_t qa = nb->prev_base;
    for (uint32_t i = 0u; i < n; i++, pa += 16u, qa += 16u) {
        nb->pos[i].x  = le_ldf32(m + pa);
        nb->pos[i].y  = le_ldf32(m + pa + 4u);
        nb->pos[i].z  = le_ldf32(m + pa + 8u);
        nb->pos[i].w  = le_ldf32(m + pa + 12u);
        nb->prev[i].x = le_ldf32(m + qa);
        nb->prev[i].y = le_ldf32(m + qa + 4u);
        nb->prev[i].z = le_ldf32(m + qa + 8u);
        nb->prev[i].w = le_ldf32(m + qa + 12u);
    }
    nb->pos_dirty  = 0u;
    nb->prev_dirty = 0u;
    nb->valid      = 1u;
}

ACNH_ALWAYS_INLINE void cloth_nbuf_load_all(
    const uint8_t *m,
    ClothNativeBuf *nb,
    uint32_t sim_data,
    uint32_t setup_data,
    uint32_t pos_base,
    uint32_t prev_base,
    uint32_t pdata_base,
    uint32_t num_parts)
{
    nb->sim_data   = sim_data;
    nb->setup_data = setup_data;
    nb->pos_base   = pos_base;
    nb->prev_base  = prev_base;
    nb->pdata_base = pdata_base;
    nb->num_parts  = num_parts;
    cloth_nbuf_load_pos_prev(m, nb);
    uint32_t da = pdata_base;
    for (uint32_t i = 0u; i < num_parts; i++, da += 16u) {
        nb->pdata[i].mass     = le_ldf32(m + da);
        nb->pdata[i].inv_mass = le_ldf32(m + da + 4u);
        nb->pdata[i].rad      = le_ldf32(m + da + 8u);
        nb->pdata[i].fric     = le_ldf32(m + da + 12u);
    }
}

ACNH_ALWAYS_INLINE void cloth_nbuf_ensure_valid(const uint8_t *m, ClothNativeBuf *nb) {
    if (__builtin_expect(nb->valid == 0u, 0)) {
        cloth_nbuf_load_pos_prev(m, nb);
    }
}

ACNH_ALWAYS_INLINE void cloth_nbuf_flush(uint8_t *m, ClothNativeBuf *nb) {
    if (nb == NULL) return;
    uint32_t n = nb->num_parts;
    if (nb->pos_dirty) {
        uint32_t pa = nb->pos_base;
        for (uint32_t i = 0u; i < n; i++, pa += 16u) {
            le_stf32(m + pa,       nb->pos[i].x);
            le_stf32(m + pa + 4u,  nb->pos[i].y);
            le_stf32(m + pa + 8u,  nb->pos[i].z);
            le_stf32(m + pa + 12u, nb->pos[i].w);
        }
        nb->pos_dirty = 0u;
    }
    if (nb->prev_dirty) {
        uint32_t qa = nb->prev_base;
        for (uint32_t i = 0u; i < n; i++, qa += 16u) {
            le_stf32(m + qa,       nb->prev[i].x);
            le_stf32(m + qa + 4u,  nb->prev[i].y);
            le_stf32(m + qa + 8u,  nb->prev[i].z);
            le_stf32(m + qa + 12u, nb->prev[i].w);
        }
        nb->prev_dirty = 0u;
    }
}

ACNH_ALWAYS_INLINE int cloth_nbuf_matches(
    const uint8_t *m, const ClothNativeBuf *nb, uint32_t sim_data)
{
    if (nb == NULL || nb->sim_data != sim_data) return 0;
    if (le_ld32(m + sim_data + 0x20u) != nb->pos_base)   return 0;
    if (le_ld32(m + sim_data + 0x30u) != nb->prev_base)  return 0;
    if (le_ld32(m + sim_data + 0x18u) != nb->setup_data) return 0;
    if (le_ld32(m + nb->setup_data + 0x40u) != nb->pdata_base) return 0;
    if (le_ld32(m + sim_data + 0x28u) != nb->num_parts)  return 0;
    return 1;
}

const GameHotHleEntry *game_hot_hle_t17_cloth_entries(uint32_t *out_count);
void game_hot_hle_t17_cloth_register(void);

void hle_game_03139f40(Cpu *c);
void hle_game_03139f40_direct_nb(
    const uint8_t *m,
    uint32_t collider,
    const uint16_t *pidx_list,
    uint32_t num_particles,
    ClothNativeBuf *nb,
    float dt);

void hle_game_030c35e0(Cpu *c);
void hle_game_030c35e0_nb(Cpu *c, ClothNativeBuf *nb);

void hle_game_0311eda0(Cpu *c);
void hle_game_03097330(Cpu *c);

#ifdef __cplusplus
}
#endif
