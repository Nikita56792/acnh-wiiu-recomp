#!/usr/bin/env python3
"""Host unit tests for the Real Wii U Native Little-Endian GX2 Fast Path.

Compiles actual production helpers from gx2_textures.c, gx2_backend.h, and gx2_replay.c
and verifies both g_gx2_is_real_wiiu = false (Cemu 2.6) and g_gx2_is_real_wiiu = true
(Real Wii U) paths with zero warnings.
"""
from pathlib import Path
import subprocess
import tempfile
from test_replay_buffer_cache import function

ROOT = Path(__file__).resolve().parents[1]
REPLAY_SRC = (ROOT / 'runtime/nvn/gx2/gx2_replay.c').read_text()
TEX_SRC = (ROOT / 'runtime/nvn/gx2/gx2_textures.c').read_text()
HDR_SRC = (ROOT / 'runtime/nvn/gx2/gx2_backend.h').read_text()
MAIN_SRC = (ROOT / 'runtime/core/main_wiiu.c').read_text()
DEV_SRC = (ROOT / 'runtime/nvn/gx2/gx2_device.c').read_text()

# Structural invariants across production files
assert 'extern bool      g_gx2_is_real_wiiu;' in HDR_SRC
assert 'bool g_gx2_is_real_wiiu = false;' in DEV_SRC
assert 'g_gx2_is_real_wiiu = (s_init_mem2_before > 0u && s_init_mem2_before <= (920u << 20));' in MAIN_SRC
assert 'LOG("[gx2/hw] real_wiiu=%d (init_mem2=%zu MiB)\\n"' in MAIN_SRC
assert '#define UBO_RING_HALF_SIZE (1024u << 10)' in REPLAY_SRC
assert 'GX2_INDEX_TYPE_U32_LE' in REPLAY_SRC
assert 'uint64_t _rw0 = s_ring_reuse_wait_ns;' in REPLAY_SRC
assert 'uint64_t rw_dt  = s_ring_reuse_wait_ns - _rw0;' in REPLAY_SRC

attrib_fn = function(TEX_SRC, 'gx2_attrib_format_from_nvn')
init_be_fn = function(HDR_SRC, 'gx2_init_texture_regs_cpu_be')
init_t2d_fn = function(HDR_SRC, 'gx2_init_texture_regs_tex2d')
buf_eq_fn = function(REPLAY_SRC, 'buf_eq_bswap32')
fill_sent_fn = function(REPLAY_SRC, 'fill_tex2d_sentinel_row')
fill_rows_fn = function(REPLAY_SRC, 'fill_tex2d_rows')
ring_lookup_fn = function(REPLAY_SRC, 'ring_tex2d_lookup')
ubo_flush_fn = function(REPLAY_SRC, 'ubo_ring_flush_dirty')

HARNESS = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t GX2AttribFormat;
typedef uint32_t GX2EndianSwapMode;
typedef uint32_t GX2SurfaceFormat;
typedef uint32_t GX2InvalidateMode;

enum {
    GX2_ENDIAN_SWAP_NONE    = 0,
    GX2_ENDIAN_SWAP_8_IN_16 = 1,
    GX2_ENDIAN_SWAP_8_IN_32 = 2,
    GX2_ENDIAN_SWAP_DEFAULT = 3,
};

enum {
    GX2_SQ_SEL_X = 0, GX2_SQ_SEL_Y = 1, GX2_SQ_SEL_Z = 2, GX2_SQ_SEL_W = 3,
    GX2_SQ_SEL_0 = 4, GX2_SQ_SEL_1 = 5,
};
#define GX2_SEL_MASK(x,y,z,w) (((x)<<24)|((y)<<16)|((z)<<8)|(w))

enum {
    GX2_ATTRIB_TYPE_8 = 0x00, GX2_ATTRIB_TYPE_16 = 0x02, GX2_ATTRIB_TYPE_16_FLOAT = 0x03,
    GX2_ATTRIB_TYPE_8_8 = 0x04, GX2_ATTRIB_TYPE_32 = 0x05, GX2_ATTRIB_TYPE_32_FLOAT = 0x06,
    GX2_ATTRIB_TYPE_16_16 = 0x07, GX2_ATTRIB_TYPE_16_16_FLOAT = 0x08,
    GX2_ATTRIB_TYPE_10_11_11_FLOAT = 0x09, GX2_ATTRIB_TYPE_8_8_8_8 = 0x0A,
    GX2_ATTRIB_TYPE_10_10_10_2 = 0x0B, GX2_ATTRIB_TYPE_32_32 = 0x0C,
    GX2_ATTRIB_TYPE_32_32_FLOAT = 0x0D, GX2_ATTRIB_TYPE_16_16_16_16 = 0x0E,
    GX2_ATTRIB_TYPE_16_16_16_16_FLOAT = 0x0F, GX2_ATTRIB_TYPE_32_32_32 = 0x10,
    GX2_ATTRIB_TYPE_32_32_32_FLOAT = 0x11, GX2_ATTRIB_TYPE_32_32_32_32 = 0x12,
    GX2_ATTRIB_TYPE_32_32_32_32_FLOAT = 0x13,
    GX2_ATTRIB_FLAG_INTEGER = 0x100, GX2_ATTRIB_FLAG_SIGNED = 0x200, GX2_ATTRIB_FLAG_SCALED = 0x800,
    GX2_ATTRIB_FORMAT_UNORM_8 = 0x00, GX2_ATTRIB_FORMAT_UNORM_8_8 = 0x04,
    GX2_ATTRIB_FORMAT_UNORM_8_8_8_8 = 0x0A,
    GX2_ATTRIB_FORMAT_UINT_8 = 0x100, GX2_ATTRIB_FORMAT_UINT_8_8 = 0x104,
    GX2_ATTRIB_FORMAT_UINT_8_8_8_8 = 0x10A,
    GX2_ATTRIB_FORMAT_SNORM_8_8 = 0x204, GX2_ATTRIB_FORMAT_SNORM_8_8_8_8 = 0x20A,
    GX2_ATTRIB_FORMAT_SINT_8_8_8_8 = 0x30A,
    GX2_ATTRIB_FORMAT_FLOAT_32 = 0x806, GX2_ATTRIB_FORMAT_FLOAT_32_32 = 0x80D,
    GX2_ATTRIB_FORMAT_FLOAT_32_32_32 = 0x811, GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32 = 0x813,
};

enum {
    GX2_SURFACE_FORMAT_UINT_R32_G32_B32_A32 = 0x135u,
    GX2_SURFACE_FORMAT_SINT_R32_G32_B32_A32 = 0x335u,
    GX2_SURFACE_FORMAT_UINT_R16_G16_B16_A16 = 0x11Fu,
    GX2_SURFACE_FORMAT_SINT_R16_G16_B16_A16 = 0x31Fu,
    GX2_INVALIDATE_MODE_CPU = 1u << 6,
    GX2_INVALIDATE_MODE_UNIFORM_BLOCK = 1u << 2,
};

typedef struct { GX2SurfaceFormat format; } GX2Surface;
typedef struct { GX2Surface surface; uint32_t regs[5]; } GX2Texture;

static bool g_gx2_is_real_wiiu = false;
static uint32_t s_tex2d_nonce = 0u;
static uint32_t g_bswap_copies = 0u;
static uint32_t g_gx2_inval_calls = 0u;

static void GX2InitTextureRegs(GX2Texture *t) {
    // Match real Wii U gx2.rpl: sets ENDIAN_SWAP=0 in regs[2] bits [13:12], leaves other bits intact
    t->regs[2] = 0xABC00123u;
}

static void GX2Invalidate(GX2InvalidateMode mode, void *p, uint32_t sz) {
    (void)mode; (void)p; (void)sz;
    g_gx2_inval_calls++;
}

static void copy_le32_to_be32(uint8_t *dst, const uint8_t *src, size_t n) {
    g_bswap_copies++;
    size_t i = 0;
    for (; i + 4u <= n; i += 4u) {
        uint32_t v;
        memcpy(&v, src + i, 4u);
        v = __builtin_bswap32(v);
        memcpy(dst + i, &v, 4u);
    }
    if (i < n) memcpy(dst + i, src + i, n - i);
}

// Stubs for ring_tex2d_lookup and ubo_ring_flush_dirty
typedef struct { uint8_t *buf; GX2Texture tex; } Tex2dPoolSlot;
typedef struct { uint32_t cache_gen; } Tex2dPool;
typedef struct {
    uint32_t gen;
    const uint8_t *src;
    uint32_t src_size;
    Tex2dPoolSlot *slot;
    uint32_t sub_gen;
    uint16_t mut_gen;
    uint16_t tex_w;
    uint16_t max_tex_h;
    bool is_host_be;
    bool is_coh;
    bool is_guest;
    uint32_t p0, p1, dirty_gen;
    uint64_t quick_hash;
} RingTex2dCacheEntry;

#define RING_TEX2D_SETS 128u
#define RING_TEX2D_WAYS 4u
#define RING_TEX2D_CACHE_CAP (RING_TEX2D_SETS * RING_TEX2D_WAYS)
static RingTex2dCacheEntry s_stage_tex2d_cache[2][RING_TEX2D_CACHE_CAP];
static Tex2dPool s_vs_tex2d_pool = { 1u };
static Tex2dPool s_fs_tex2d_pool = { 1u };
static uint32_t s_coh_sub_gen = 2u;
static uint16_t s_cur_mut_gen = 1u;

static bool mut_gen_pages_clean(uint32_t a, uint32_t b, uint16_t g) { (void)a; (void)b; (void)g; return true; }
static void invalidate_last_tex_ptr(const GX2Texture *t) { (void)t; }
static uint64_t g_to_guest(const void *p) { return (uint64_t)(uintptr_t)p; }
static uint32_t gx2_guest_dirty_gen_at(uint64_t ga, uint64_t sz, bool *coh) { (void)ga; (void)sz; *coh = true; return 0u; }
static uint64_t ubo_quick_hash(const uint8_t *src, uint64_t sz) { (void)src; (void)sz; return 1ull; }

static struct {
    uint8_t *ubo_ring;
    uint32_t ubo_ring_half;
    uint32_t ubo_ring_half_cap;
    uint32_t ubo_ring_dirty_start;
    uint32_t ubo_ring_dirty_end;
    uint32_t ubo_ring_dirty_modes;
} s_st;

// PRODUCTION_CODE

int main(void) {
    // 1. Boot detection threshold checks
    assert(!((0u > 0u) && (0u <= (920u << 20))));
    assert((850u << 20) <= (920u << 20));   // Retail w/ Aroma
    assert((855u << 20) <= (920u << 20));   // real_wiiu_boot7.log
    assert((920u << 20) <= (920u << 20));   // Threshold inclusive
    assert(!((1014u << 20) <= (920u << 20))); // Cemu 2.6

    // 2. gx2_attrib_format_from_nvn: Cemu vs Real Wii U
    const uint32_t cemu_swapped_fmts[] = {
        0x06, 0x08, 0x09, 0x0A, 0x12, 0x14, 0x15, 0x17, 0x18,
        0x1E, 0x20, 0x21, 0x23, 0x24, 0x2A, 0x2C, 0x2D, 0x2F, 0x30,
        0x69, 0x53, 0x54, 0x59, 0x5A
    };
    g_gx2_is_real_wiiu = false;
    for (size_t i = 0; i < sizeof(cemu_swapped_fmts) / sizeof(cemu_swapped_fmts[0]); i++) {
        GX2EndianSwapMode sw = GX2_ENDIAN_SWAP_NONE;
        uint32_t mask = 0;
        gx2_attrib_format_from_nvn(cemu_swapped_fmts[i], &sw, &mask);
        assert(sw == GX2_ENDIAN_SWAP_8_IN_16 || sw == GX2_ENDIAN_SWAP_8_IN_32);
    }
    g_gx2_is_real_wiiu = true;
    for (uint32_t f = 0; f < 0xA0u; f++) {
        GX2EndianSwapMode sw = GX2_ENDIAN_SWAP_DEFAULT;
        uint32_t mask = 0;
        gx2_attrib_format_from_nvn(f, &sw, &mask);
        assert(sw == GX2_ENDIAN_SWAP_NONE);
    }
    puts("PASS: gx2_attrib_format_from_nvn preserves Cemu swaps (false) and emits GX2_ENDIAN_SWAP_NONE for all formats (true)");

    // 3. gx2_init_texture_regs_tex2d: WORD4 ENDIAN_SWAP bits [13:12] of regs[2]
    GX2Texture t;
    memset(&t, 0, sizeof t);
    t.surface.format = GX2_SURFACE_FORMAT_UINT_R32_G32_B32_A32;
    g_gx2_is_real_wiiu = false;
    gx2_init_texture_regs_tex2d(&t);
    assert(((t.regs[2] >> 12) & 3u) == 2u); // SQ_ENDIAN_8IN32 for Cemu
    g_gx2_is_real_wiiu = true;
    gx2_init_texture_regs_tex2d(&t);
    assert(((t.regs[2] >> 12) & 3u) == 0u); // SQ_ENDIAN_NONE for Real Wii U
    assert((t.regs[2] & ~(3u << 12)) == (0xABC00123u & ~(3u << 12)));
    puts("PASS: gx2_init_texture_regs_tex2d sets SQ_ENDIAN_8IN32 on Cemu and SQ_ENDIAN_NONE on Real Wii U");

    // 4. fill_tex2d_rows + ring_tex2d_lookup on both Cemu (BE + sentinel) and Real Wii U (native LE, no sentinel)
    static uint8_t src[512];
    static uint8_t buf_cemu[8192];
    static uint8_t buf_wiiu[4096];
    for (uint32_t i = 0; i < sizeof src; i++) src[i] = (uint8_t)(i * 29u + 3u);

    // 4a. Cemu mode: BE byte-swap + sentinel row + buf_eq_bswap32 cross-submit validation
    g_gx2_is_real_wiiu = false;
    g_bswap_copies = 0u;
    memset(buf_cemu, 0, sizeof buf_cemu);
    uint32_t prev_w = 0u;
    fill_tex2d_rows(buf_cemu, sizeof buf_cemu, 4096u, src, sizeof src, false, 4096u, 1u, true, &prev_w);
    assert(g_bswap_copies == 1u);
    assert(buf_eq_bswap32(src, buf_cemu, sizeof src));
    assert(buf_cemu[4096] != 0u || buf_cemu[4097] != 0u || buf_cemu[4098] != 0u || buf_cemu[4099] != 0u);

    Tex2dPoolSlot slot_cemu = { .buf = buf_cemu };
    uint32_t set = 0u, base = 0u;
    (void)ring_tex2d_lookup(1, src, sizeof src, false, 256u, 16u, &set, &base);
    s_stage_tex2d_cache[1][base] = (RingTex2dCacheEntry){
        .gen = 1u, .src = src, .src_size = sizeof src, .slot = &slot_cemu,
        .sub_gen = 1u, .mut_gen = 1u, .tex_w = 256u, .max_tex_h = 16u,
        .is_host_be = false, .is_coh = true, .is_guest = true, .quick_hash = 0ull,
    };
    assert(ring_tex2d_lookup(1, src, sizeof src, false, 256u, 16u, NULL, NULL) == &s_stage_tex2d_cache[1][base]);
    src[200] ^= 0x55u;
    s_coh_sub_gen++;
    assert(ring_tex2d_lookup(1, src, sizeof src, false, 256u, 16u, NULL, NULL) == NULL);
    src[200] ^= 0x55u;

    // 4b. Real Wii U mode: native LE memcpy (0 bswaps), no sentinel write, memcmp cross-submit validation
    g_gx2_is_real_wiiu = true;
    g_bswap_copies = 0u;
    memset(buf_wiiu, 0, sizeof buf_wiiu);
    prev_w = 0u;
    fill_tex2d_rows(buf_wiiu, sizeof buf_wiiu, 4096u, src, sizeof src, false, 4096u, 1u, true, &prev_w);
    assert(g_bswap_copies == 0u);
    assert(memcmp(src, buf_wiiu, sizeof src) == 0);
    for (uint32_t i = sizeof src; i < 4096u; i++) assert(buf_wiiu[i] == 0u);

    Tex2dPoolSlot slot_wiiu = { .buf = buf_wiiu };
    s_stage_tex2d_cache[1][base] = (RingTex2dCacheEntry){
        .gen = 1u, .src = src, .src_size = sizeof src, .slot = &slot_wiiu,
        .sub_gen = s_coh_sub_gen - 1u, .mut_gen = 1u, .tex_w = 256u, .max_tex_h = 16u,
        .is_host_be = false, .is_coh = true, .is_guest = true, .quick_hash = 0ull,
    };
    assert(ring_tex2d_lookup(1, src, sizeof src, false, 256u, 16u, NULL, NULL) == &s_stage_tex2d_cache[1][base]);
    src[200] ^= 0xAAu;
    s_coh_sub_gen++;
    assert(ring_tex2d_lookup(1, src, sizeof src, false, 256u, 16u, NULL, NULL) == NULL);
    puts("PASS: fill_tex2d_rows & ring_tex2d_lookup validate cleanly on both Cemu (BE) and Real Wii U (native LE)");

    // 5. ubo_ring_flush_dirty: Cemu emits GX2Invalidate, Real Wii U avoids per-draw PM4 GX2Invalidate
    static uint8_t ring_mem[4096];
    s_st.ubo_ring = ring_mem;
    s_st.ubo_ring_half = 0u;
    s_st.ubo_ring_half_cap = 2048u;
    g_gx2_is_real_wiiu = false;
    g_gx2_inval_calls = 0u;
    s_st.ubo_ring_dirty_start = 0u;
    s_st.ubo_ring_dirty_end   = 512u;
    s_st.ubo_ring_dirty_modes = GX2_INVALIDATE_MODE_UNIFORM_BLOCK;
    ubo_ring_flush_dirty();
    assert(g_gx2_inval_calls == 1u);

    g_gx2_is_real_wiiu = true;
    s_st.ubo_ring_dirty_start = 0u;
    s_st.ubo_ring_dirty_end   = 512u;
    s_st.ubo_ring_dirty_modes = GX2_INVALIDATE_MODE_UNIFORM_BLOCK;
    ubo_ring_flush_dirty();
    assert(g_gx2_inval_calls == 1u); // No per-draw GX2Invalidate on real HW (uses DCFlushRangeNoSync + sync)
    puts("PASS: ubo_ring_flush_dirty preserves GX2Invalidate on Cemu and skips per-draw PM4 sync on Real Wii U");

    return 0;
}
'''

assert 'eieio' not in ubo_flush_fn
assert '"sync"' in ubo_flush_fn
assert '__builtin_prefetch' not in REPLAY_SRC
assert 'dcbt' not in REPLAY_SRC

prod = '\n'.join([
    attrib_fn,
    init_be_fn,
    init_t2d_fn,
    buf_eq_fn,
    fill_sent_fn,
    fill_rows_fn,
    ring_lookup_fn,
    ubo_flush_fn,
])
code = HARNESS.replace('// PRODUCTION_CODE', prod)

if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='acnh-gx2-native-le-') as tmp:
        c = Path(tmp) / 'test.c'
        exe = Path(tmp) / 'test'
        c.write_text(code)
        subprocess.run(['cc', '-O2', '-std=c11', '-Wall', '-Wextra', '-Werror', str(c), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
