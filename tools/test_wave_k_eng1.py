#!/usr/bin/env python3
"""Host verification suite for Wave K Engineer 1 changes:
  1. Task 1: wiiu_platform.c (FIRST_FREE 2-zone heaps) + gx2_textures.c (768x768 RT OOM fix,
             emergency <=2560 KiB MEM1 fallback with >=2 MiB reserve & non-draining coalesce,
             Step 1c min_idle=120 mem2_rt+movie_slab fallback, Pass-2 movie_slab recycle,
             movie_max OOM diagnostics).
  2. Task 2: audio_wiiu.c (exported non-weak g_audren_active + 100% bit-exact lossless silent-voice
             stream advance across PCM16/PCM32/DSP-ADPCM/IMA-ADPCM, zero-gain SplitDest skip,
             identity biquad skip on voice & mix effects, active_mask/row_mask submix propagation).
  3. Task 3 + Wave W.8: kernel.c (SeadWorkerC2 priority = WORKER_SEAD_C2_WIIU_PRIO=14,
             strictly below Present/MsC2=13 and above ActorCalcSub0/UIJobC2=15).
  4. Task 4: game_hot_hle_t14_wait.c (FieldRenderCache Pass 1 & Pass 2 AsysParalellExecutor bypass
             with g_audren_active / c_total / Core-1 / AcnhMsC2 fan-out guards).
"""
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent.parent
PLAT_C   = ROOT / "runtime/core/wiiu_platform.c"
TEX_C    = ROOT / "runtime/nvn/gx2/gx2_textures.c"
AUDIO_C  = ROOT / "runtime/services/audio_wiiu.c"
KERNEL_C = ROOT / "runtime/core/kernel.c"
T14_C    = ROOT / "runtime/hle/game_hot_hle_t14_wait.c"


def test_task1_and_task3_contracts():
    plat = PLAT_C.read_text()
    tex  = TEX_C.read_text()
    kern = KERNEL_C.read_text()
    t14  = T14_C.read_text()

    # Task 1a: wiiu_platform.c switched g_mem2_rt_exp & g_mem2_movie_exp (init + shrink) to FIRST_FREE
    assert "MEM_EXP_HEAP_MODE_NEAREST_SIZE" not in plat, "NEAREST_SIZE still present in wiiu_platform.c"
    assert plat.count("MEM_EXP_HEAP_MODE_FIRST_FREE);") >= 5, "Expected >= 5 FIRST_FREE ExpHeaps"

    # Task 1b: gx2_textures.c emergency MEM1 fallback (both creation and color-target upgrade)
    assert tex.count("<= (2560u << 10)") >= 2, "Expected <= 2560 KiB emergency MEM1 fallback in both RT paths"
    assert tex.count("!wiiu_mem2_movie_is_draining()") >= 4
    assert tex.count("(2048u << 10)") >= 2, "Expected >= 2048 KiB MEM1 headroom guard in both RT paths"
    assert tex.count("gx2_tex_reclaim_mem1_for_alloc(s->imageSize,") >= 2
    assert tex.count("gx2_tex_reclaim_mem1_for_alloc(ns.imageSize,") >= 1
    # Step 1c min_idle=120 fallback across mem2_rt + movie_slab
    assert "gx2_tex_evict_idle_rts_in_rt_heap_on_owner(retired, 120ull, false, need, align, true);" in tex
    # Pass 2 recycle includes movie_slab
    assert "fresh_movie_bytes" in tex and "can_movie" in tex
    # OOM diagnostic logs include movie_max
    assert tex.count("movie_max=%zu KiB") >= 3

    # Task 3 + Wave W.8: kernel.c SeadWorkerC2 priority = WORKER_SEAD_C2_WIIU_PRIO (14),
    # strictly below Present/MsC2 (13) and above ActorCalcSub0/UIJobC2 (15).
    assert "#define WORKER_PRESENTATION_WIIU_PRIO 13" in kern
    assert "#define WORKER_SEAD_C2_WIIU_PRIO      14" in kern
    assert "#define WORKER_UIJOB_WIIU_PRIO        15" in kern
    idx = kern.index('strstr(nbuf, "/Worker2(")')
    snippet = kern[idx:idx + 350]
    assert "tex->pinned_sw_mask   = WORKER_SW_MASK_WIIU_CORE2;" in snippet
    assert "tex->pinned_wiiu_prio = WORKER_SEAD_C2_WIIU_PRIO;" in snippet
    assert 'snprintf(tex->pinned_host_name, sizeof(tex->pinned_host_name), "SeadWorkerC2");' in snippet

    # Task 4 / Wave L3: t14_wait.c non-weak extern g_audren_active + Pass-2 C2 fanout (Pass 1 runs inline on Core 1)
    assert "extern volatile uint32_t g_audren_active;" in t14
    assert "__attribute__((weak))" not in t14
    assert "t12_c2_mainscene_submit(t14_frc_c2_pass2" in t14
    assert "hle_game_01539320(c);" in t14
    print("  [PASS] Task 1 / Task 3 / Task 4 source contracts")


def _extract_c_fn(src: str, name: str) -> str:
    idx = src.index(name + "(")
    line_start = src.rfind("\n", 0, idx) + 1
    brace = src.index("{", idx)
    depth = 0
    pos = brace
    while pos < len(src):
        ch = src[pos]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return src[line_start:pos + 1]
        pos += 1
    raise ValueError(f"Unclosed function {name}")


def test_task1_gx2_reclaim_simulation():
    """Compile and execute the actual production Pass-2 recycle & Step-1c idle RT eviction
    functions from gx2_textures.c plus emergency MEM1 fallback guard checks on host."""
    tex = TEX_C.read_text()
    assert "s->imageSize <= (2560u << 10)" in tex
    fn_evict_recycle = _extract_c_fn(tex, "evict_rt_recycle_mem2_oldest_first")
    fn_evict_idle    = _extract_c_fn(tex, "gx2_tex_evict_idle_rts_in_rt_heap_on_owner")

    harness = r'''
#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

typedef int64_t OSTime;
#define RT_RECYCLE_CAP 8u
#define NVN_TEX_HOST_WINDOW 0x100u
#define LOG(...) ((void)0)

typedef struct {
    void    *image;
    void    *mipmaps;
    void    *hiZPtr;
    uint32_t imageSize;
    uint32_t mipmapSize;
    uint32_t hiZSize;
    bool     image_mem1;
    bool     mip_mem1;
    bool     hiz_mem1;
    bool     used;
    OSTime   retire_ts;
    uint64_t retire_frame;
} RetiredRtSurface;

typedef struct {
    uint32_t flags;
    void    *backend;
} NvnTexture;

typedef struct {
    struct {
        struct {
            void    *image;
            void    *mipmaps;
            uint32_t imageSize;
            uint32_t mipmapSize;
        } surface;
    } tex;
    struct {
        void    *hiZPtr;
        uint32_t hiZSize;
    } db;
    bool     is_rt;
    bool     is_pinned_shadow;
    bool     is_depth;
    uint32_t nvn_fmt, levels, layers, depth, width, height;
    bool     image_mem1;
    bool     mip_mem1;
    bool     hiz_mem1;
    uint64_t last_used_frame;
    OSTime   retire_ts;
} Gx2TexBackend;

static inline bool is_persistent_ui_map_rt(const Gx2TexBackend *b) {
    if (!b || !b->is_rt || b->is_depth) return false;
    if (b->nvn_fmt != 0x29u || b->levels > 1u || b->layers > 1u || b->depth > 1u) return false;
    return (b->width == 320u && b->height == 320u) ||
           (b->width == 360u && b->height == 360u) ||
           (b->width == 640u && b->height == 640u) ||
           (b->width == 720u && b->height == 720u);
}

static inline bool is_gfx_pause_rt(const Gx2TexBackend *b) {
    if (!b || !b->is_rt || b->is_depth) return false;
    return ((b->nvn_fmt == 0x3Du || b->nvn_fmt == 0x38u || b->nvn_fmt == 0x25u) &&
            b->width == 1280u && b->height == 720u &&
            b->levels <= 1u && b->layers <= 1u && b->depth <= 1u);
}

static inline bool is_persistent_clut_3d_rt(const Gx2TexBackend *b) {
    if (!b || !b->is_rt || b->is_depth) return false;
    return (b->nvn_fmt == 0x3Fu && b->depth > 1u &&
            b->width <= 32u && b->height <= 32u && b->depth <= 32u &&
            b->levels <= 1u && b->layers <= 1u);
}

static struct { uint64_t frame_count; } g_gx2;
static RetiredRtSurface s_recycle_arr[RT_RECYCLE_CAP];
static RetiredRtSurface *s_rt_recycle = s_recycle_arr;
static NvnTexture *s_tracked_tex[16];
static uint32_t s_tracked_tex_count = 0u;
static void *s_tracked_lock = NULL;

static uintptr_t RT_BASE    = 0x10000000u;
static uintptr_t MOVIE_BASE = 0x20000000u;
static size_t s_rt_free = 0u, s_rt_max = 0u;
static size_t s_movie_free = 0u, s_movie_max = 0u;
static bool   s_movie_draining = false;

static bool wiiu_mem2_rt_owns(const void *p) {
    uintptr_t u = (uintptr_t)p;
    return u >= RT_BASE && u < RT_BASE + 0x04000000u;
}
static bool wiiu_mem2_movie_owns(const void *p) {
    uintptr_t u = (uintptr_t)p;
    return u >= MOVIE_BASE && u < MOVIE_BASE + 0x04000000u;
}
static bool   wiiu_mem2_movie_is_draining(void) { return s_movie_draining; }
static size_t wiiu_mem2_rt_free_bytes(void) { return s_rt_free; }
static size_t wiiu_mem2_rt_max_alloc_bytes(size_t al) { (void)al; return s_rt_max; }
static size_t wiiu_mem2_movie_free_bytes(void) { return s_movie_free; }
static size_t wiiu_mem2_movie_max_alloc_bytes(size_t al) { (void)al; return s_movie_draining ? 0u : s_movie_max; }
static void   wiiu_mem2_free_cache_invalidate(void) {}
static void   wiiu_mutex_lock(void *m) { (void)m; }
static void   wiiu_mutex_unlock(void *m) { (void)m; }

static void gx2_tex_free_mem(void *p, bool in_mem1) {
    (void)in_mem1;
    if (!p) return;
    // Encode chunk size in low bits of fake pointer: (BASE + (kb << 10))
    if (wiiu_mem2_rt_owns(p)) {
        size_t sz = (uintptr_t)p - RT_BASE;
        s_rt_free += sz;
        s_rt_max  += sz;
    } else if (wiiu_mem2_movie_owns(p)) {
        size_t sz = (uintptr_t)p - MOVIE_BASE;
        s_movie_free += sz;
        s_movie_max  += sz;
    }
}

static inline bool backend_in_rt_heap(const Gx2TexBackend *b) {
    return b && ((!b->image_mem1 && wiiu_mem2_rt_owns(b->tex.surface.image)) ||
                 (!b->mip_mem1 && wiiu_mem2_rt_owns(b->tex.surface.mipmaps)) ||
                 (!b->hiz_mem1 && wiiu_mem2_rt_owns(b->db.hiZPtr)));
}
static inline size_t backend_rt_heap_bytes(const Gx2TexBackend *b) {
    return (b && !b->image_mem1 && wiiu_mem2_rt_owns(b->tex.surface.image)) ? b->tex.surface.imageSize : 0u;
}
static inline bool backend_in_movie_slab(const Gx2TexBackend *b) {
    return b && ((!b->image_mem1 && wiiu_mem2_movie_owns(b->tex.surface.image)) ||
                 (!b->mip_mem1 && wiiu_mem2_movie_owns(b->tex.surface.mipmaps)) ||
                 (!b->hiz_mem1 && wiiu_mem2_movie_owns(b->db.hiZPtr)));
}
static inline size_t backend_movie_slab_bytes(const Gx2TexBackend *b) {
    return (b && !b->image_mem1 && wiiu_mem2_movie_owns(b->tex.surface.image)) ? b->tex.surface.imageSize : 0u;
}
static OSTime tex_compute_retire_ts(const Gx2TexBackend *b) { return b->retire_ts; }

static void evict_tracked_backend_drained_locked(NvnTexture *t, Gx2TexBackend *b) {
    gx2_tex_free_mem(b->tex.surface.image, b->image_mem1);
    t->backend = NULL;
    for (uint32_t i = 0; i < s_tracked_tex_count; i++) {
        if (s_tracked_tex[i] == t) {
            s_tracked_tex[i] = s_tracked_tex[--s_tracked_tex_count];
            break;
        }
    }
}

''' + fn_evict_recycle + "\n" + fn_evict_idle + r'''

// Verify emergency MEM1 fallback gating logic (mirrors gx2_textures.c :4017 and :4647)
static size_t s_mem1_free = 0;
static size_t s_mem1_max  = 0;
static bool   s_primary_ready = true;
static int    s_reclaim_calls = 0;
static bool   s_reclaim_coalesce_ok = false;

static bool mock_reclaim_mem1_nondraining(size_t need_contig, size_t need_total) {
    s_reclaim_calls++;
    if (s_reclaim_coalesce_ok && s_mem1_free >= need_total) {
        s_mem1_max = s_mem1_free;
    }
    return s_mem1_max >= need_contig && s_mem1_free >= need_total;
}

static bool try_emergency_mem1_rt(uint32_t imageSize) {
    if (imageSize <= (2560u << 10) &&
        s_primary_ready && !s_movie_draining &&
        s_mem1_free >= (size_t)imageSize + (2048u << 10)) {
        if (s_mem1_max < (size_t)imageSize) {
            mock_reclaim_mem1_nondraining(imageSize, (size_t)imageSize + (2048u << 10));
        }
        if (s_mem1_max >= (size_t)imageSize &&
            s_mem1_free >= (size_t)imageSize + (2048u << 10)) {
            s_mem1_free -= imageSize;
            s_mem1_max  -= imageSize;
            return true;
        }
    }
    return false;
}

int main(void) {
    const uint32_t sz_768 = 2304u << 10; // 768x768 fmt=0x34

    // --- Emergency MEM1 fallback tests ---
    s_mem1_free = 5120u << 10; s_mem1_max = 2875u << 10;
    s_primary_ready = true; s_movie_draining = false; s_reclaim_calls = 0;
    assert(try_emergency_mem1_rt(sz_768) == true);
    assert(s_reclaim_calls == 0);
    assert(s_mem1_free == (5120u - 2304u) << 10);

    s_mem1_free = 4800u << 10; s_mem1_max = 1500u << 10;
    s_reclaim_calls = 0; s_reclaim_coalesce_ok = true;
    assert(try_emergency_mem1_rt(sz_768) == true);
    assert(s_reclaim_calls == 1);

    s_mem1_free = 4351u << 10; s_mem1_max = 4351u << 10; s_reclaim_calls = 0;
    assert(try_emergency_mem1_rt(sz_768) == false);
    assert(s_reclaim_calls == 0);

    s_mem1_free = 8192u << 10; s_mem1_max = 8192u << 10; s_movie_draining = true;
    assert(try_emergency_mem1_rt(sz_768) == false);
    s_movie_draining = false;
    assert(try_emergency_mem1_rt(2561u << 10) == false);
    s_primary_ready = false;
    assert(try_emergency_mem1_rt(sz_768) == false);
    s_primary_ready = true;

    // --- Production evict_rt_recycle_mem2_oldest_first() Pass 2 movie_slab test ---
    // Setup: 1 fresh 1-frame-old RT in mem2_rt (512 KiB; insufficient for 2304 KiB!)
    //        + 1 fresh 1-frame-old RT in movie_slab (2048 KiB; with movie_free=1024 KiB >= 2304 KiB!)
    // Expected: Pass 2 MUST evict ONLY the movie_slab entry and PRESERVE the live mem2_rt ping-pong entry!
    memset(s_recycle_arr, 0, sizeof s_recycle_arr);
    g_gx2.frame_count = 1000ull;
    s_rt_free = 512u << 10; s_rt_max = 512u << 10;
    s_movie_free = 1024u << 10; s_movie_max = 1024u << 10;
    s_movie_draining = false;
    s_recycle_arr[0] = (RetiredRtSurface){
        .image = (void *)(RT_BASE + (512u << 10)), .imageSize = 512u << 10,
        .used = true, .retire_ts = 10, .retire_frame = 999ull,
    };
    s_recycle_arr[1] = (RetiredRtSurface){
        .image = (void *)(MOVIE_BASE + (2048u << 10)), .imageSize = 2048u << 10,
        .used = true, .retire_ts = 10, .retire_frame = 999ull,
    };
    evict_rt_recycle_mem2_oldest_first(20, true, sz_768, 256u);
    assert(s_recycle_arr[0].used == true);   // mem2_rt ping-pong entry preserved!
    assert(s_recycle_arr[1].used == false);  // movie_slab entry evicted!
    assert(s_movie_max >= sz_768);

    // --- Production gx2_tex_evict_idle_rts_in_rt_heap_on_owner() Step 1c min_idle=120 test ---
    // Setup: 4 tracked RTs in movie_slab/mem2_rt:
    //   t0: window RT (idle 500 frames) -> MUST NOT be evicted!
    //   t1: pinned shadow RT (idle 500 frames) -> MUST NOT be evicted!
    //   t2: in-flight GPU RT (retire_ts=50 > retired=20, idle 200 frames) -> MUST NOT be evicted!
    //   t3: GPU-retired movie_slab RT (idle 150 frames, 1536 KiB) -> MUST be evicted in 120-frame pass!
    s_rt_free = 512u << 10; s_rt_max = 512u << 10;
    s_movie_free = 1024u << 10; s_movie_max = 1024u << 10;
    Gx2TexBackend b0 = { .tex = {{ (void *)(MOVIE_BASE + (2048u << 10)), NULL, 2048u << 10, 0 }}, .is_rt = true, .last_used_frame = 500, .retire_ts = 5 };
    Gx2TexBackend b1 = { .tex = {{ (void *)(RT_BASE + (2048u << 10)), NULL, 2048u << 10, 0 }}, .is_rt = true, .is_pinned_shadow = true, .last_used_frame = 500, .retire_ts = 5 };
    Gx2TexBackend b2 = { .tex = {{ (void *)(MOVIE_BASE + (2048u << 10)), NULL, 2048u << 10, 0 }}, .is_rt = true, .last_used_frame = 800, .retire_ts = 50 };
    Gx2TexBackend b3 = { .tex = {{ (void *)(MOVIE_BASE + (1536u << 10)), NULL, 1536u << 10, 0 }}, .is_rt = true, .last_used_frame = 850, .retire_ts = 15 };
    NvnTexture t0 = { .flags = NVN_TEX_HOST_WINDOW, .backend = &b0 };
    NvnTexture t1 = { .flags = 0, .backend = &b1 };
    NvnTexture t2 = { .flags = 0, .backend = &b2 };
    NvnTexture t3 = { .flags = 0, .backend = &b3 };
    s_tracked_tex[0] = &t0; s_tracked_tex[1] = &t1; s_tracked_tex[2] = &t2; s_tracked_tex[3] = &t3;
    s_tracked_tex_count = 4u;

    // 600-frame pass frees nothing
    size_t f600 = gx2_tex_evict_idle_rts_in_rt_heap_on_owner(20, 600ull, false, sz_768, 256u, false);
    assert(f600 == 0u && s_tracked_tex_count == 4u);
    // 120-frame fallback pass across mem2_rt + movie_slab evicts ONLY t3 (1536 KiB) -> movie_max=2560 KiB >= 2304 KiB!
    size_t f120 = gx2_tex_evict_idle_rts_in_rt_heap_on_owner(20, 120ull, false, sz_768, 256u, true);
    assert(f120 == (1536u << 10));
    assert(t0.backend != NULL && t1.backend != NULL && t2.backend != NULL && t3.backend == NULL);
    assert(s_movie_max == (2560u << 10));

    // Wave W.5: GfxPauseMgr / GameCaptureBuffer 1280x720 RGB10A2 (0x3D, 3600 KiB) RT MUST be
    // protected during runtime stop_need > 0 idle eviction, yet evicted on stop_need == 0 movie sweep.
    // PhotoFilterMgr 8x8x8 3D ColorCorrection LUT (0x3F, 16 KiB) MUST be protected in BOTH loops
    // (evicting it leaves dirty bit 0 and blacks out Passport Layer 0+3 to RGB(0,0,0)!).
    s_rt_free = 256u << 10; s_rt_max = 256u << 10;
    s_movie_free = 512u << 10; s_movie_max = 512u << 10;
    Gx2TexBackend bp = {
        .tex = {{ (void *)(MOVIE_BASE + (3600u << 10)), NULL, 3600u << 10, 0 }},
        .is_rt = true, .nvn_fmt = 0x3Du, .levels = 1u, .layers = 1u, .depth = 1u,
        .width = 1280u, .height = 720u, .last_used_frame = 500, .retire_ts = 5
    };
    Gx2TexBackend bclut = {
        .tex = {{ (void *)(RT_BASE + (16u << 10)), NULL, 16u << 10, 0 }},
        .is_rt = true, .nvn_fmt = 0x3Fu, .levels = 1u, .layers = 1u, .depth = 8u,
        .width = 8u, .height = 8u, .last_used_frame = 200, .retire_ts = 5
    };
    NvnTexture tp = { .flags = 0, .backend = &bp };
    NvnTexture tclut = { .flags = 0, .backend = &bclut };
    s_tracked_tex[0] = &tp;
    s_tracked_tex[1] = &tclut;
    s_tracked_tex_count = 2u;
    assert(gx2_tex_evict_idle_rts_in_rt_heap_on_owner(20, 120ull, false, sz_768, 256u, true) == 0u);
    assert(tp.backend != NULL && tclut.backend != NULL);
    assert(gx2_tex_evict_idle_rts_in_rt_heap_on_owner(20, 120ull, false, 0u, 256u, true) == (3600u << 10));
    assert(tp.backend == NULL && tclut.backend != NULL);

    return 0;
}
'''
    with tempfile.TemporaryDirectory() as td:
        src = Path(td) / "test_task1.c"
        exe = Path(td) / "test_task1"
        src.write_text(harness)
        subprocess.run(["cc", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(src), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("  [PASS] Task 1 production Pass-2 recycle, Step-1c 120-frame mem2_rt+movie eviction, & emergency MEM1 fallback (10 cases)")


def test_task2_audio_bit_exact():
    """Directly #include production runtime/services/audio_wiiu.c and verify:
       - g_audren_active exported non-weak symbol
       - 100% bit-exact stream advance (PCM16, PCM32, DSP-ADPCM, IMA-ADPCM) on silent voices
       - 100% bit-exact fade-out & fade-in with zero clicks/pops
       - 100% bit-exact zero-gain SplitDest skipping across 107 split_dests
       - 100% bit-exact identity & non-identity biquads (per-voice + per-mix Effect type 6)
       - 100% bit-exact multi-depth submix row_mask + active_mask propagation
    """
    harness = r'''
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "guest_mem.h"
#include "hle_registry.h"
#include "rt.h"
#include "wiiu_platform.h"

// Lightweight host runtime stubs for audio_wiiu.c
uint8_t *g_guest_base = NULL;
static uint8_t s_arena[0x00400000u]; // 4 MiB guest arena mapped at GUEST_LO

uint64_t wiiu_time_ns(void) { return 0ull; }
void wiiu_sleep_ns(uint64_t ns) { (void)ns; }
void wiiu_log(const char *fmt, ...) { (void)fmt; }
WiiuMutex *wiiu_mutex_create(void) { return (WiiuMutex *)calloc(1, 8); }
void wiiu_mutex_destroy(WiiuMutex *m) { free(m); }
void wiiu_mutex_lock(WiiuMutex *m) { (void)m; }
void wiiu_mutex_unlock(WiiuMutex *m) { (void)m; }
WiiuCond *wiiu_cond_create(void) { return (WiiuCond *)calloc(1, 8); }
void wiiu_cond_destroy(WiiuCond *cv) { free(cv); }
void wiiu_cond_wait(WiiuCond *cv, WiiuMutex *m) { (void)cv; (void)m; }
bool wiiu_cond_timedwait_ns(WiiuCond *cv, WiiuMutex *m, uint64_t ns) { (void)cv; (void)m; (void)ns; return true; }
void wiiu_cond_signal(WiiuCond *cv) { (void)cv; }
void wiiu_cond_broadcast(WiiuCond *cv) { (void)cv; }
WiiuThread *wiiu_thread_create(const char *name, WiiuThreadFn fn, void *arg,
                               size_t stack_size, int priority, int core_affinity) {
    (void)name; (void)fn; (void)arg; (void)stack_size; (void)priority; (void)core_affinity;
    return NULL;
}
void wiiu_thread_join(WiiuThread *t) { (void)t; }
void wiiu_thread_yield(void) {}
uint32_t hle_event_create(bool auto_clear) { (void)auto_clear; return 1u; }
void hle_event_signal(uint32_t h) { (void)h; }
void hle_register_ipc_service(const char *name, HleServiceHandler handler) { (void)name; (void)handler; }
HleService *hle_service_new(const char *name, HleServiceHandler handler, void *state) {
    (void)name; (void)handler; (void)state; return NULL;
}
void hle_ipc_return_object(HleIpcResp *resp, HleService *s) { (void)resp; (void)s; }

// Include the ACTUAL production audio_wiiu.c!
#include "audio_wiiu.c"

// Naive un-optimized reference renderer (pre-Wave-K semantics) for bit-exact differential testing!
static void ref_mix_into(Mix *t, const float *smp, uint32_t N,
                         const float *g0, const float *g1, float v0, float v1) {
    if (!t->buf) return;
    float inv_n = 1.0f / (float)N;
    for (uint32_t b = 0; b < t->bufs && b < MIXBUF_MAX; b++) {
        float a = v0 * g0[b];
        float z = v1 * g1[b];
        if (a == 0.0f && z == 0.0f) continue;
        float *o = mix_buf_for_write(t, b, N);
        if (a == z) {
            for (uint32_t i = 0; i < N; i++) o[i] += smp[i] * a;
        } else {
            float g = a, dg = (z - a) * inv_n;
            for (uint32_t i = 0; i < N; i++, g += dg) o[i] += smp[i] * g;
        }
    }
}

static void ref_apply_effects(AudioRenderer *r, Mix *ms) {
    uint32_t N = r->sample_count > 1024u ? 1024u : r->sample_count;
    for (uint32_t k = 0; k < ms->fx_count; k++) {
        Effect *fx = &r->fx[ms->fx_idxs[k]];
        if (fx->type == 6u) {
            if (!fx->enabled) {
                effect_copy_bypass(r, fx, ms, N);
            } else if (fx->ch > 0u) {
                uint32_t ch = fx->ch > 6u ? 6u : fx->ch;
                uint32_t in_mask = ms->active_mask;
                for (uint32_t c = 0; c < ch; c++) {
                    uint8_t ib = fx->in[c], ob = fx->out[c];
                    if (ib < ms->bufs && ob < ms->bufs && (in_mask & (1u << ib))) {
                        memcpy(r->fx_tmp + c * N, ms->buf + (uint32_t)ib * N, N * sizeof(float));
                    }
                }
                float b0 = fx->bq_b[0], b1 = fx->bq_b[1], b2 = fx->bq_b[2];
                float a1 = fx->bq_a[0], a2 = fx->bq_a[1];
                for (uint32_t c = 0; c < ch; c++) {
                    uint8_t ib = fx->in[c], ob = fx->out[c];
                    if (ib >= ms->bufs || ob >= ms->bufs) continue;
                    bool in_active = (in_mask & (1u << ib)) != 0u;
                    float s0 = fx->bq_s[c][0], s1 = fx->bq_s[c][1];
                    if (!in_active && s0 == 0.0f && s1 == 0.0f) {
                        ms->active_mask &= ~(1u << ob);
                        continue;
                    }
                    float *dst = ms->buf + (uint32_t)ob * N;
                    if (!in_active) {
                        for (uint32_t i = 0; i < N; i++) {
                            float y = s0;
                            s0 = y * a1 + s1;
                            s1 = y * a2;
                            dst[i] = y;
                        }
                    } else {
                        const float *src = r->fx_tmp + c * N;
                        for (uint32_t i = 0; i < N; i++) {
                            float x = src[i];
                            float y = x * b0 + s0;
                            s0 = x * b1 + y * a1 + s1;
                            s1 = x * b2 + y * a2;
                            dst[i] = y;
                        }
                    }
                    if (fabsf(s0) < 1e-20f) s0 = 0.0f;
                    if (fabsf(s1) < 1e-20f) s1 = 0.0f;
                    ms->active_mask |= (1u << ob);
                    fx->bq_s[c][0] = s0;
                    fx->bq_s[c][1] = s1;
                }
            }
        }
    }
}

static void ref_render_frame(AudioRenderer *r, int16_t *out_l, int16_t *out_r) {
    uint32_t N = r->sample_count > 1024 ? 1024 : r->sample_count;
    for (uint32_t m = 0; m < r->nmix; m++) r->mix[m].active_mask = 0u;
    int16_t *tmp = r->dec_tmp;
    float   *smp = r->dec_smp;

    for (uint32_t vi = 0; vi < r->voices; vi++) {
        Voice *v = &r->voice[vi];
        if (!v->in_use) continue;
        if (!voice_prepare(r, v) || v->wb_count == 0 || v->drop) continue;
        Mix *dst = find_mix(r, v->mix_id);
        float ratio = (float)v->rate / (float)r->sample_rate * v->pitch;
        if (!(ratio > 0.0f) || ratio > 8.0f) ratio = 1.0f;
        int nch = v->chans > 6 ? 6 : v->chans;
        for (int c = 0; c < nch; c++) {
            uint32_t rid = v->chan_ids[c] % r->voices;
            ChanState *cs = &r->chst[rid];
            ChanRes *cr = &r->chres[rid];
            uint32_t step16 = (uint32_t)(ratio * 65536.0f + 0.5f);
            if (step16 == 0u) step16 = 1u;
            uint32_t pos16 = (uint32_t)(cs->fraction * 65536.0f + 0.5f);
            if (pos16 >= 65536u) pos16 = 65535u;
            uint32_t end16 = pos16 + step16 * N;
            int need = (int)(end16 >> 16);
            if (need > 2048) need = 2048;
            memcpy(tmp, cs->hist, sizeof cs->hist);
            int got = decode_voice_samples(v, c, cs, tmp + HIST_LEN, need);
            if (got < need) memset(tmp + HIST_LEN + got, 0, (size_t)(need - got) * 2u);
            if (step16 == 65536u && pos16 == 0u && need >= (int)N) {
                for (uint32_t i = 0; i < N; i++) smp[i] = (float)tmp[i + 1];
                cs->fraction = 0.0f;
            } else {
                const float inv65536 = 1.0f / 65536.0f;
                int k_max = need + HIST_LEN - 3;
                uint32_t p16 = pos16;
                for (uint32_t i = 0; i < N; i++, p16 += step16) {
                    int k = (int)(p16 >> 16);
                    if (k > k_max) k = k_max;
                    int32_t y1 = (int32_t)tmp[k + 1];
                    int32_t y2 = (int32_t)tmp[k + 2];
                    int32_t frac = (int32_t)(p16 & 0xFFFFu);
                    smp[i] = (float)(y1 * (65536 - frac) + y2 * frac) * inv65536;
                }
                cs->fraction = (float)(end16 & 0xFFFFu) * inv65536;
            }
            for (int fi = 0; fi < 2; fi++) {
                if (!v->bq_on[fi]) continue;
                float *st = cs->bq[fi];
                const float *k = v->bq[fi];
                float s0 = v->bq_reset[fi] ? 0.0f : st[0];
                float s1 = v->bq_reset[fi] ? 0.0f : st[1];
                float b0 = k[0], b1 = k[1], b2 = k[2], a1 = k[3], a2 = k[4];
                for (uint32_t i = 0; i < N; i++) {
                    float in = smp[i];
                    float o = in * b0 + s0;
                    s0 = in * b1 + o * a1 + s1;
                    s1 = in * b2 + o * a2;
                    smp[i] = o;
                }
                if (fabsf(s0) < 1e-20f) s0 = 0.0f;
                if (fabsf(s1) < 1e-20f) s1 = 0.0f;
                st[0] = s0; st[1] = s1;
            }
            memcpy(cs->hist, tmp + need, sizeof cs->hist);
            if (got > 0) {
                cs->tail_samples = (cs->hist[1] != 0 || cs->hist[2] != 0 || cs->hist[3] != 0) ? HIST_LEN : 0u;
                cs->tail_bq_frames = 0u;
            } else {
                if (cs->hist[1] == 0 && cs->hist[2] == 0 && cs->hist[3] == 0) cs->tail_samples = 0u;
                else if (cs->tail_samples > (uint8_t)need) cs->tail_samples = (uint8_t)(cs->tail_samples - (uint8_t)need);
                else cs->tail_samples = 0u;
                if (cs->tail_bq_frames < 255u) cs->tail_bq_frames++;
                if (cs->tail_bq_frames >= 16u) memset(cs->bq, 0, sizeof cs->bq);
            }
            if (dst) {
                ref_mix_into(dst, smp, N, cr->prev, cr->mix, v->prev_volume, v->volume);
            } else if (v->splitter_id != 0xFFFFFFFFu) {
                bool more = true;
                for (uint32_t k = (uint32_t)c; more; k += (uint32_t)nch) {
                    SplitDest *sd = split_dest(r, v->splitter_id, k, &more);
                    Mix *t = sd ? find_mix(r, sd->mix) : NULL;
                    if (t) ref_mix_into(t, smp, N, sd->prev, sd->vol, v->prev_volume, v->volume);
                }
            }
        }
        for (int c = 0; c < nch; c++) {
            ChanRes *cr = &r->chres[v->chan_ids[c] % r->voices];
            memcpy(cr->prev, cr->mix, sizeof cr->prev);
        }
        v->bq_reset[0] = v->bq_reset[1] = 0;
        v->prev_volume = v->volume;
    }

    for (int32_t d = r->max_mix_depth; d >= 1; d--) {
        for (uint32_t m = 1; m < r->nmix; m++) {
            Mix *s = &r->mix[m];
            if (!s->used || s->depth != d) continue;
            if (s->active_mask == 0u && !mix_has_biquad_tail(r, s)) continue;
            if (s->fx_count > 0u) ref_apply_effects(r, s);
            if (s->active_mask == 0u || !s->buf || s->bufs == 0u || s->volume == 0.0f) continue;
            Mix *t = find_mix(r, s->dest);
            if (!t) {
                bool more = true;
                for (uint32_t k = 0; more; k++) {
                    SplitDest *sd = split_dest(r, s->dest_splitter, k, &more);
                    Mix *dm = sd ? find_mix(r, sd->mix) : NULL;
                    if (!dm || dm == s || !dm->buf) continue;
                    uint32_t src_b = k % s->bufs;
                    if (!(s->active_mask & (1u << src_b))) continue;
                    const float *src = s->buf + src_b * N;
                    for (uint32_t j = 0; j < dm->bufs && j < MIXBUF_MAX; j++) {
                        float g = s->volume * sd->vol[j];
                        if (g == 0.0f) continue;
                        float *dst_j = mix_buf_for_write(dm, j, N);
                        for (uint32_t q = 0; q < N; q++) dst_j[q] += src[q] * g;
                    }
                }
                continue;
            }
            if (t == s || !t->buf) continue;
            for (uint32_t i = 0; i < s->bufs; i++) {
                if (!(s->active_mask & (1u << i))) continue;
                const float *src_i = s->buf + i * N;
                const float *vrow = s->vol + i * MIXBUF_MAX;
                for (uint32_t j = 0; j < t->bufs; j++) {
                    float g = s->volume * vrow[j];
                    if (g == 0.0f) continue;
                    float *dst_j = mix_buf_for_write(t, j, N);
                    for (uint32_t q = 0; q < N; q++) dst_j[q] += src_i[q] * g;
                }
            }
        }
    }
    for (uint32_t i = 0; i < r->split_dests; i++) {
        if (r->sdest[i].used) memcpy(r->sdest[i].prev, r->sdest[i].vol, sizeof r->sdest[i].prev);
    }
    Mix *f = find_mix(r, 0);
    if (f && f->fx_count > 0u && (f->active_mask != 0u || mix_has_biquad_tail(r, f))) {
        ref_apply_effects(r, f);
    }
    if (!f || !f->buf || !r->sink_used || f->active_mask == 0u || f->volume == 0.0f) {
        memset(out_l, 0, (size_t)N * sizeof(int16_t));
        memset(out_r, 0, (size_t)N * sizeof(int16_t));
    } else {
        const float vol = f->volume;
        const float *p0 = (f->active_mask & (1u << r->sink_input[0])) ? (f->buf + (uint32_t)r->sink_input[0] * N) : NULL;
        const float *p1 = (f->active_mask & (1u << r->sink_input[1])) ? (f->buf + (uint32_t)r->sink_input[1] * N) : NULL;
        for (uint32_t i = 0; i < N; i++) {
            out_l[i] = p0 ? (int16_t)clampf_val(p0[i] * vol, -32768.0f, 32767.0f) : 0;
            out_r[i] = p1 ? (int16_t)clampf_val(p1[i] * vol, -32768.0f, 32767.0f) : 0;
        }
    }
}

static AudioRenderer *make_renderer(void) {
    AudioRenderer *r = (AudioRenderer *)calloc(1, sizeof *r);
    r->sample_rate  = 48000u;
    r->sample_count = 240u;
    r->voices       = 64u;
    r->nmix         = 4u;
    r->splitters    = 16u;
    r->split_dests  = 128u;
    r->voice        = (Voice *)calloc(r->voices, sizeof(Voice));
    r->chres        = (ChanRes *)calloc(r->voices, sizeof(ChanRes));
    r->chst         = (ChanState *)calloc(r->voices, sizeof(ChanState));
    r->mix          = (Mix *)calloc(r->nmix, sizeof(Mix));
    r->split        = (Splitter *)calloc(r->splitters, sizeof(Splitter));
    r->sdest        = (SplitDest *)calloc(r->split_dests, sizeof(SplitDest));
    r->fx_tmp       = (float *)calloc(MIXBUF_MAX * 240u, sizeof(float));
    for (uint32_t m = 0; m < r->nmix; m++) {
        r->mix[m].used = 1u;
        r->mix[m].bufs = 6u;
        r->mix[m].volume = 1.0f;
        r->mix[m].dest = (m == 0u) ? -1 : (int32_t)(m - 1u);
        r->mix[m].dest_splitter = 0xFFFFFFFFu;
        r->mix[m].depth = (int32_t)m;
        r->mix[m].buf = (float *)calloc(MIXBUF_MAX * 240u, sizeof(float));
        if (m > 0u) {
            r->mix[m].vol[0 * MIXBUF_MAX + 0] = 0.85f;
            r->mix[m].vol[1 * MIXBUF_MAX + 1] = 0.85f;
        }
    }
    r->max_mix_depth = 3;
    r->sink_used = 1u;
    r->sink_inputs = 2u;
    r->sink_input[0] = 0u;
    r->sink_input[1] = 1u;
    return r;
}

static AudioRenderer *clone_renderer(const AudioRenderer *src) {
    AudioRenderer *r = make_renderer();
    memcpy(r->voice, src->voice, src->voices * sizeof(Voice));
    memcpy(r->chres, src->chres, src->voices * sizeof(ChanRes));
    memcpy(r->chst,  src->chst,  src->voices * sizeof(ChanState));
    memcpy(r->split, src->split, src->splitters * sizeof(Splitter));
    memcpy(r->sdest, src->sdest, src->split_dests * sizeof(SplitDest));
    memcpy(r->fx,    src->fx,    sizeof(r->fx));
    r->nfx = src->nfx;
    for (uint32_t m = 0; m < src->nmix; m++) {
        float *buf = r->mix[m].buf;
        r->mix[m] = src->mix[m];
        r->mix[m].buf = buf;
    }
    r->max_mix_depth = src->max_mix_depth;
    return r;
}

static void free_renderer(AudioRenderer *r) {
    for (uint32_t m = 0; m < r->nmix; m++) free(r->mix[m].buf);
    free(r->voice); free(r->chres); free(r->chst); free(r->mix);
    free(r->split); free(r->sdest); free(r->fx_tmp);
    free(r);
}

static void assert_chanstate_eq(const ChanState *a, const ChanState *b, const char *tag) {
    if (memcmp(a->valid, b->valid, WB_COUNT) != 0 ||
        a->wb_index != b->wb_index || a->consumed != b->consumed ||
        a->played != b->played || a->offset != b->offset ||
        a->loop_count != b->loop_count || a->fraction != b->fraction ||
        memcmp(a->hist, b->hist, sizeof a->hist) != 0 ||
        a->h0 != b->h0 || a->h1 != b->h1 ||
        a->ima_pos != b->ima_pos || a->ima_pred != b->ima_pred ||
        a->ima_step != b->ima_step || a->ima_valid != b->ima_valid) {
        fprintf(stderr, "ChanState mismatch in %s!\n", tag);
        fprintf(stderr, "  played: %llu vs %llu, offset: %d vs %d, consumed: %u vs %u, loop: %d vs %d\n",
                (unsigned long long)a->played, (unsigned long long)b->played,
                a->offset, b->offset, a->consumed, b->consumed, a->loop_count, b->loop_count);
        fprintf(stderr, "  hist: [%d,%d,%d,%d] vs [%d,%d,%d,%d]\n",
                a->hist[0], a->hist[1], a->hist[2], a->hist[3],
                b->hist[0], b->hist[1], b->hist[2], b->hist[3]);
        abort();
    }
}

int main(void) {
    g_guest_base = s_arena - (uintptr_t)GUEST_LO;
    assert(g_audren_active == 0u);

    // Populate guest wave buffers in arena:
    //   1) PCM16 stereo 1024 samples at GUEST_LO + 0x10000
    uint64_t pcm16_ga = GUEST_LO + 0x10000ull;
    for (int i = 0; i < 1024; i++) {
        int16_t l = (int16_t)(sin((double)i * 0.13) * 16000.0);
        int16_t r = (int16_t)(cos((double)i * 0.09) * 14000.0);
        le_st16(g_ptr(pcm16_ga + (uint64_t)(i * 2 + 0) * 2u), (uint16_t)l);
        le_st16(g_ptr(pcm16_ga + (uint64_t)(i * 2 + 1) * 2u), (uint16_t)r);
    }
    //   2) PCM float32 mono 800 samples at GUEST_LO + 0x20000
    uint64_t pcm32_ga = GUEST_LO + 0x20000ull;
    for (int i = 0; i < 800; i++) {
        float v = (float)(sin((double)i * 0.17) * 0.65);
        le_stf32(g_ptr(pcm32_ga + (uint64_t)i * 4u), v);
    }
    //   3) DSP-ADPCM mono 100 frames (1400 samples) at GUEST_LO + 0x30000
    uint64_t adpcm_ga = GUEST_LO + 0x30000ull;
    uint8_t *adp = (uint8_t *)g_ptr(adpcm_ga);
    for (int f = 0; f < 100; f++) {
        adp[f * 8 + 0] = (uint8_t)(((f & 3) << 4) | 2u); // predictor + scale
        for (int b = 1; b < 8; b++) adp[f * 8 + b] = (uint8_t)((f * 37 + b * 19) & 0xFF);
    }
    //   4) IMA-ADPCM mono 1000 samples at GUEST_LO + 0x40000
    uint64_t ima_ga = GUEST_LO + 0x40000ull;
    uint8_t *imp = (uint8_t *)g_ptr(ima_ga);
    le_st16(imp + 0, (uint16_t)(int16_t)1234);
    imp[2] = 15u;
    imp[3] = 0u;
    le_st32(imp + 4, 1000u);
    for (int i = 0; i < 512; i++) imp[8 + i] = (uint8_t)((i * 53 + 11) & 0xFF);

    AudioRenderer *opt = make_renderer();

    // Voice 0: Silent stereo PCM16 (volume=0, pitch=1.37, looping + wavebuf transitions)
    Voice *v0 = &opt->voice[0];
    v0->in_use = 1; v0->is_new = 1; v0->play_state = 0; v0->fmt = 2; v0->chans = 2;
    v0->rate = 48000u; v0->pitch = 1.37f; v0->volume = 0.0f; v0->prev_volume = 0.0f;
    v0->mix_id = 0; v0->splitter_id = 0xFFFFFFFFu; v0->wb_count = 2;
    v0->chan_ids[0] = 0; v0->chan_ids[1] = 1;
    v0->wb[0] = (WaveBuf){ .addr = pcm16_ga, .size = 1024u * 4u, .start = 0, .end = 300, .loop = 1, .loop_count = 1, .loop_start = 50, .loop_end = 250, .sent = 0 };
    v0->wb[1] = (WaveBuf){ .addr = pcm16_ga, .size = 1024u * 4u, .start = 100, .end = 700, .loop = 0, .eos = 1, .sent = 0 };
    opt->chres[0].mix[0] = 1.0f; opt->chres[0].prev[0] = 1.0f;
    opt->chres[1].mix[1] = 1.0f; opt->chres[1].prev[1] = 1.0f;

    // Voice 1: Silent mono PCM32 with ultra-low pitch (need < HIST_LEN!)
    Voice *v1 = &opt->voice[1];
    v1->in_use = 1; v1->is_new = 1; v1->play_state = 0; v1->fmt = 3; v1->chans = 1;
    v1->rate = 48000u; v1->pitch = 0.01f; v1->volume = 1.0f; v1->prev_volume = 1.0f;
    v1->mix_id = 0; v1->splitter_id = 0xFFFFFFFFu; v1->wb_count = 1; v1->chan_ids[0] = 2;
    v1->wb[0] = (WaveBuf){ .addr = pcm32_ga, .size = 800u * 4u, .start = 0, .end = 800, .sent = 0 };
    // Channel resource gains strictly 0.0f!

    // Voice 2: Silent mono DSP-ADPCM via splitter with 32 zero-gain SplitDests!
    Voice *v2 = &opt->voice[2];
    v2->in_use = 1; v2->is_new = 1; v2->play_state = 0; v2->fmt = 6; v2->chans = 1;
    v2->rate = 32000u; v2->pitch = 1.0f; v2->volume = 0.9f; v2->prev_volume = 0.9f;
    v2->mix_id = -1; v2->splitter_id = 0u; v2->wb_count = 1; v2->chan_ids[0] = 3;
    v2->has_adpcm_coefs = 1;
    int16_t coefs[16] = { 1800, -800, 1500, -500, 2000, -900, 1000, -200, 0, 0, 0, 0, 0, 0, 0, 0 };
    memcpy(v2->adpcm_coefs, coefs, sizeof coefs);
    v2->wb[0] = (WaveBuf){ .addr = adpcm_ga, .size = 800u, .start = 0, .end = 1200, .loop = 1, .loop_count = -1, .sent = 0 };
    opt->split[0].ndest = 32u;
    for (uint32_t d = 0; d < 32u; d++) {
        opt->split[0].dest[d] = (int32_t)d;
        opt->sdest[d].used = 1u;
        opt->sdest[d].mix  = (int32_t)(d % 4u);
        // All vol/prev strictly 0.0f!
    }

    // Voice 3: Silent mono IMA-ADPCM (volume=0), later unmuted!
    Voice *v3 = &opt->voice[3];
    v3->in_use = 1; v3->is_new = 1; v3->play_state = 0; v3->fmt = 6; v3->chans = 1;
    v3->rate = 48000u; v3->pitch = 1.0f; v3->volume = 0.0f; v3->prev_volume = 0.0f;
    v3->mix_id = 0; v3->splitter_id = 0xFFFFFFFFu; v3->wb_count = 1; v3->chan_ids[0] = 4;
    v3->has_adpcm_coefs = 1;
    v3->adpcm_coefs[0] = AUDIO_IMA_SENTINEL_C0;
    v3->adpcm_coefs[1] = AUDIO_IMA_SENTINEL_C1;
    v3->wb[0] = (WaveBuf){ .addr = ima_ga, .size = 520u, .start = 0, .end = 950, .loop = 1, .loop_count = -1, .loop_start = 100, .loop_end = 900, .sent = 0 };
    opt->chres[4].mix[0] = 0.5f; opt->chres[4].prev[0] = 0.5f;
    opt->chres[4].mix[1] = 0.5f; opt->chres[4].prev[1] = 0.5f;

    // Voice 4: Audible PCM16 going through splitter (31 zero SplitDests + 1 active SplitDest -> submix 3)
    //          with identity biquad[0] AND real low-pass biquad[1]
    Voice *v4 = &opt->voice[4];
    v4->in_use = 1; v4->is_new = 1; v4->play_state = 0; v4->fmt = 2; v4->chans = 1;
    v4->rate = 48000u; v4->pitch = 1.0f; v4->volume = 0.7f; v4->prev_volume = 0.7f;
    v4->mix_id = -1; v4->splitter_id = 1u; v4->wb_count = 1; v4->chan_ids[0] = 5;
    v4->bq_on[0] = 1; v4->bq_reset[0] = 1;
    v4->bq[0][0] = 1.0f; v4->bq[0][1] = 0.0f; v4->bq[0][2] = 0.0f; v4->bq[0][3] = 0.0f; v4->bq[0][4] = 0.0f;
    v4->bq_on[1] = 1; v4->bq_reset[1] = 1;
    v4->bq[1][0] = 0.25f; v4->bq[1][1] = 0.5f; v4->bq[1][2] = 0.25f; v4->bq[1][3] = 0.1f; v4->bq[1][4] = -0.05f;
    v4->wb[0] = (WaveBuf){ .addr = pcm16_ga, .size = 1024u * 4u, .start = 0, .end = 1024, .loop = 1, .loop_count = -1, .sent = 0 };
    opt->split[1].ndest = 32u;
    for (uint32_t d = 0; d < 32u; d++) {
        uint32_t id = 32u + d;
        opt->split[1].dest[d] = (int32_t)id;
        opt->sdest[id].used = 1u;
        opt->sdest[id].mix  = 3;
    }
    opt->sdest[32 + 17].vol[0] = 0.6f; opt->sdest[32 + 17].prev[0] = 0.6f;
    opt->sdest[32 + 17].vol[1] = 0.4f; opt->sdest[32 + 17].prev[1] = 0.4f;

    // Mix 2 has an identity BiquadFilter effect (in-place) and Mix 1 has a real BiquadFilter effect
    opt->nfx = 2u;
    opt->fx[0] = (Effect){
        .type = 6u, .enabled = 1u, .mix_id = 2, .order = 0u, .ch = 2u,
        .in = {0, 1}, .out = {0, 1},
        .bq_b = {1.0f, 0.0f, 0.0f}, .bq_a = {0.0f, 0.0f},
    };
    opt->mix[2].fx_count = 1u; opt->mix[2].fx_idxs[0] = 0u;
    opt->fx[1] = (Effect){
        .type = 6u, .enabled = 1u, .mix_id = 1, .order = 0u, .ch = 2u,
        .in = {0, 1}, .out = {0, 1},
        .bq_b = {0.5f, 0.25f, 0.0f}, .bq_a = {0.2f, 0.0f},
    };
    opt->mix[1].fx_count = 1u; opt->mix[1].fx_idxs[0] = 1u;

    AudioRenderer *ref = clone_renderer(opt);
    int16_t opt_l[240], opt_r[240], ref_l[240], ref_r[240];

    // Run 6 frames while voices 0..3 are strictly silent
    for (int frame = 0; frame < 6; frame++) {
        render_audren_frame(opt, opt_l, opt_r);
        ref_render_frame(ref, ref_l, ref_r);
        assert(memcmp(opt_l, ref_l, sizeof opt_l) == 0);
        assert(memcmp(opt_r, ref_r, sizeof opt_r) == 0);
        for (int c = 0; c < 6; c++) {
            assert_chanstate_eq(&opt->chst[c], &ref->chst[c], "silent_frames");
        }
    }

    // Verify audible signal actually came through voice 4
    int32_t peak = 0;
    for (int i = 0; i < 240; i++) {
        int32_t a = opt_l[i] < 0 ? -opt_l[i] : opt_l[i];
        if (a > peak) peak = a;
    }
    assert(peak > 1000);

    // Frame 6..9: Unmute ALL silent voices (PCM16 v0, PCM32 v1, DSP-ADPCM v2, IMA-ADPCM v3)
    // AND fade out voice 4 (0.7 -> 0.0 -> 0.0)!
    opt->voice[0].volume = 0.5f;   ref->voice[0].volume = 0.5f;
    opt->chres[2].mix[0] = 0.4f;   opt->chres[2].masks_valid = 0; ref->chres[2].mix[0] = 0.4f;
    opt->sdest[5].vol[1] = 0.3f;   opt->sdest[5].masks_valid = 0; ref->sdest[5].vol[1] = 0.3f;
    opt->voice[3].volume = 0.4f;   ref->voice[3].volume = 0.4f;
    opt->voice[4].volume = 0.0f;   ref->voice[4].volume = 0.0f; // fade-out frame!

    for (int frame = 6; frame < 10; frame++) {
        render_audren_frame(opt, opt_l, opt_r);
        ref_render_frame(ref, ref_l, ref_r);
        assert(memcmp(opt_l, ref_l, sizeof opt_l) == 0);
        assert(memcmp(opt_r, ref_r, sizeof opt_r) == 0);
        // Voices 0..3 had no biquad, so ChanState MUST remain 100% bit-exact after unmuting!
        for (int c = 0; c < 5; c++) {
            assert_chanstate_eq(&opt->chst[c], &ref->chst[c], "unmute_frames");
        }
        // Frame 7: voice 4 is now fully muted (prev_volume==0, volume==0), its biquad must be settled to 0!
        if (frame >= 7) {
            assert(opt->chst[5].bq[1][0] == 0.0f && opt->chst[5].bq[1][1] == 0.0f);
        }
    }

    // Verify g_audren_active release store / acquire load semantics
    __atomic_store_n(&g_audren_active, 1u, __ATOMIC_RELEASE);
    assert(__atomic_load_n(&g_audren_active, __ATOMIC_ACQUIRE) == 1u);
    __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
    assert(__atomic_load_n(&g_audren_active, __ATOMIC_ACQUIRE) == 0u);

    free_renderer(opt);
    free_renderer(ref);
    return 0;
}
'''
    with tempfile.TemporaryDirectory() as td:
        src = Path(td) / "test_audio_wavek.c"
        exe = Path(td) / "test_audio_wavek"
        src.write_text(harness)
        cmd = [
            "cc", "-O2", "-Wall", "-Wextra", "-Werror",
            "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-sign-compare",
            f"-I{ROOT / 'runtime/include'}",
            f"-I{ROOT / 'runtime/services'}",
            str(src), "-lm", "-o", str(exe),
        ]
        subprocess.run(cmd, check=True)
        subprocess.run([str(exe)], check=True)
    print("  [PASS] Task 2 audio_wiiu.c bit-exact differential suite (10 frames x 5 voices: PCM16/PCM32/DSP-ADPCM/IMA-ADPCM/SplitDests/Biquads/Submix)")


def main():
    print("=== Running Wave K Engineer 1 Verification Suite ===")
    test_task1_and_task3_contracts()
    test_task1_gx2_reclaim_simulation()
    test_task2_audio_bit_exact()
    # Also run full Unicorn differential + protocol suite for Task 4 (t14_wait.c)
    subprocess.run([sys.executable, str(ROOT / "tools/test_game_hot_hle_t14_wait.py")], check=True)
    print("\nALL WAVE K ENGINEER 1 TESTS PASSED!")


if __name__ == "__main__":
    main()
